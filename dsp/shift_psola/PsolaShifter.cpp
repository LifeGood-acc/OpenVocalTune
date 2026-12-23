/*  Pitch-synchronous overlap-add pitch shifter working on the whitened voice.

    1. Input marks m[k] are laid one per glottal cycle. Each mark is chained to its predecessor by a cross-correlation
       search guided by the supplied f0 and is gently pulled towards the energy centre of the cycle.
    2. The marks define an input phase (one unit per cycle). The output phase advances by `ratio` per input cycle, and an
       output grain is emitted whenever it has advanced by one. A grain is a two-period Hann window around an input mark,
       read with a band-limited interpolator.
    3. The grains are cut from the output of a whitening lattice whose model follows the vocal tract envelope (read once
       per harmonic). The inverse lattice, optionally with the envelope stretched by formantRatio, follows the overlap-add.
       Windows and pitch change therefore act on short flat pulses and leave the formants alone.

    Unvoiced material uses the same machinery with grains that are read at their own position: neighbouring windows add up
    to one and the two lattices cancel, so the path collapses to a pure delay. The same happens at ratio == formantRatio
    == 1, because the output marks then coincide with the input marks. There is no dry/wet switch that could comb.

    Time base: everything is held in input time (samples). Output stream index n is input time t = n - latency; input is
    available up to n. All decisions are taken per absolute sample, so the result does not depend on the block size.
*/
#include "PsolaShifter.h"
#include <vector>

namespace ovt
{
namespace
{
constexpr double kPi = 3.14159265358979323846;
constexpr int kHalfTaps   = 16;                  // interpolator zero crossings per side
constexpr int kTaps       = 2 * kHalfTaps;
constexpr int kTableRes   = 512;                 // table points per zero crossing
constexpr int kMaxGrains  = 32;
constexpr int kMarkRing   = 256;                 // power of two
constexpr int kOrder      = 48;                  // envelope model order, spans 0 .. ~24 kHz
constexpr int kFrameRing  = 64;                  // power of two
constexpr int kSubBlock   = 16;                  // the model is held for this many samples between interpolation steps (at 48 kHz)
constexpr int kFftSize    = 2048;
constexpr int kModelGrid  = 1024;                // spectral grid the envelope model is fitted on
constexpr int kMaxBands   = 300;
constexpr double kLowestHz = 25.0, kHighestHz = 2500.0;
constexpr double kMinRatio = 0.2, kMaxRatio = 5.0;
constexpr double kModelPeriods = 2.0;            // half width of the model's analysis window, in periods
constexpr double kBandReach    = 0.5;            // half width of the band read around each harmonic, in f0
constexpr double kModelFloor   = 1.0e-5;
constexpr double kCentreShift  = -0.13;          // window centre relative to the energy centre: best measured formant match, in periods
constexpr double kMinFormant = 0.25, kMaxFormant = 4.0;

double besselI0 (double x)
{
    double sum = 1.0, term = 1.0;
    for (int k = 1; k < 60; ++k)
    {
        term *= (x / (2.0 * k)) * (x / (2.0 * k));
        sum += term;
        if (term < 1e-14 * sum) break;
    }
    return sum;
}

// Dot product written with independent accumulators so that compilers can vectorise it without relaxed maths.
inline float dot32 (const float* a, const float* b) noexcept
{
    float acc[8] = {};
    for (int i = 0; i < kTaps; i += 8)
        for (int j = 0; j < 8; ++j)
            acc[j] += a[i + j] * b[i + j];
    return ((acc[0] + acc[4]) + (acc[1] + acc[5])) + ((acc[2] + acc[6]) + (acc[3] + acc[7]));
}

inline float finiteOrZero (float x) noexcept
{
    return (x > -1.0e6f && x < 1.0e6f) ? x : 0.0f;   // false for NaN
}

class PsolaShifter final : public IPitchShifter
{
public:
    PsolaShifter() { buildTable(); latency = latencyFor (voice, quality); }

    void prepare (double sampleRate, int /*maxBlock*/, int numChannels) override
    {
        sr = sampleRate;
        channels = std::clamp (numChannels, 1, 2);
        int need = int (sr * (0.12 + 7.0 / kLowestHz));
        ringSize = 1;
        while (ringSize < need) ringSize <<= 1;
        ringMask = ringSize - 1;
        for (size_t c = 0; c < 2; ++c)
            for (auto* v : { &audio[c], &focus[c], &excitation[c] })
                v->assign (size_t (int (c) < channels ? 2 * ringSize : 0), 0.0f);
        ctl.assign (size_t (ringSize), Control {});
        rateFold = sr < 72000.0 ? 1 : sr < 144000.0 ? 2 : kMaxFold;      // powers of two
        subBlock = kSubBlock * rateFold;
        frameHop = subBlock * 16;
        focusCoef  = float (std::exp (-2.0 * kPi * 700.0 / sr));
        smoothCoef = float (1.0 - std::exp (-2.0 * kPi * 5000.0 / sr));
        latency = latencyFor (voice, quality);
        reset();
    }

    void reset() noexcept override
    {
        for (size_t c = 0; c < 2; ++c)
        {
            std::fill (audio[c].begin(), audio[c].end(), 0.0f);
            std::fill (focus[c].begin(), focus[c].end(), 0.0f);
            std::fill (excitation[c].begin(), excitation[c].end(), 0.0f);
            lastIn[c] = smooth[c] = 0.0f;
        }
        whiten.fill ({}); shape.fill ({});
        for (auto& f : frames) f = Frame {};
        for (auto& f : shapeFrames) f = Frame {};
        whitening = true; modelReady = false;
        modelVoiced = latencyMoved = false; whitenNow = shapeNow = Frame {};
        excEnd = -whitenDelay() - 1;
        std::fill (ctl.begin(), ctl.end(), Control {});
        for (auto& g : grains) g.active = false;
        now = 0;
        haveMarks = false;
        lastK = 0;
        lastP = sr * 0.005;
        f0Held = 0.0f; f0Pending = 0.0f; pendingSamples = 0;
        startFresh();
    }

    void setVoiceType (VoiceType v) noexcept override  { voice = v;   changeLatency(); }
    void setQuality (QualityMode q) noexcept override  { quality = q; changeLatency(); }
    void setControlLag (int samples) noexcept override { controlLag = std::clamp (samples, 0, 1 << 20); }
    int  latencySamples() const noexcept override      { return latency; }
    const char* name() const noexcept override         { return "PSOLA"; }

    void process (const float* const* in, float* const* out, int numChannels, int numSamples,
                  const ShiftFrame* controls) noexcept override
    {
        const int nch = std::min (numChannels, channels);
        for (int i = 0; i < numSamples; ++i)
        {
            for (int c = 0; c < channels; ++c)
                pushAudio (c, finiteOrZero (in[std::min (c, nch - 1)][i]));
            pushControl (controls[i]);

            whitenUpTo (now - whitenDelay());

            const int64_t t = now - latency;
            if (t >= nextCheck) schedule (t);

            if ((t & (subBlock - 1)) == 0 || latencyMoved) { updateShape (t); latencyMoved = false; }
            float acc[2] = { 0.0f, 0.0f };
            for (int gi = 0; gi < numGrains; )
            {
                if (renderGrain (grains[size_t (gi)], t, acc)) { ++gi; continue; }
                grains[size_t (gi)] = grains[size_t (--numGrains)];       // finished: compact
            }
            shapeOutput (t, acc);
            for (int c = 0; c < nch; ++c) out[c][i] = acc[c];
            ++now;
        }
    }

private:
    struct Control { float f0 = 0.0f, ratio = 1.0f, formant = 1.0f; };

    struct Grain
    {
        bool   active = false, voiced = false, rightSet = false, plain = false;
        double ts = 0, ta = 0;                    // output centre, input centre
        double beta = 1;                          // input samples per output sample
        double wl = 1, wr = 1;                    // window half widths, output samples
        int64_t ka = 0;                           // input mark index (voiced)
        int64_t shift = 0;                        // integer part of ta - ts for beta == 1
        float  gain = 1;
        uint32_t serial = 0;
        double cosv = 0, sinv = 0, rotc = 1, rots = 0;  // window oscillator
        float  kernel[kTaps] = {};
    };

    //================================================================== set-up
    void buildTable()
    {
        const double beta = 7.2, norm = 1.0 / besselI0 (beta);
        table.resize (size_t (kHalfTaps * kTableRes + 3), 0.0f);
        for (int i = 0; i <= kHalfTaps * kTableRes; ++i)
        {
            const double u = double (i) / kTableRes, x = u / kHalfTaps;
            const double s = i == 0 ? 1.0 : std::sin (kPi * u) / (kPi * u);
            table[size_t (i)] = float (s * besselI0 (beta * std::sqrt (std::max (0.0, 1.0 - x * x))) * norm);
        }
    }

    inline float kernelAt (double u) const noexcept
    {
        const double a = std::abs (u) * kTableRes;
        const int i = int (a);
        if (i >= kHalfTaps * kTableRes) return 0.0f;
        const float f = float (a - i);
        return table[size_t (i)] + f * (table[size_t (i + 1)] - table[size_t (i)]);
    }

    int latencyFor (VoiceType v, QualityMode q) const noexcept
    {
        const double pMax = 1.0 / double (rangeFor (v).minHz);
        double sec;
        if (q == QualityMode::lowLatency) sec = std::max (0.004, 0.8 * pMax);
        else                              sec = std::min (2.0 * pMax + 0.0015, std::max (0.040, 1.5 * pMax + 0.003));
        return int (std::lround (sec * sr));
    }

    void changeLatency() noexcept
    {
        const int next = latencyFor (voice, quality);
        if (next == latency || ringSize == 0) { latency = next; return; }
        // Running grains keep their place in the output stream and in the source; only the names of the times change.
        const double d = double (latency - next);
        for (int i = 0; i < numGrains; ++i)
        {
            auto& g = grains[size_t (i)];
            g.ts += d;
            g.shift -= int64_t (latency - next);
        }
        curTs += d;
        curVoiced = false;
        latency = next;
        latencyMoved = true;
        nextCheck = now - latency;
    }

    void startFresh() noexcept
    {
        numGrains = 0;
        curTs = double (now - latency) - 1.0;
        curVoiced = false;
        curSerial = 0; serialCounter = 0;
        nextCheck = now - latency;
        curPhase = 0.0; curKa = 0;
    }

    //================================================================== input side
    void pushAudio (int c, float x) noexcept
    {
        const auto cc = size_t (c);
        const auto i = size_t (now & ringMask), j = i + size_t (ringSize);
        audio[cc][i] = audio[cc][j] = x;
        // Analysis signal: gentle high-pass (keeps rumble out, sharpens the correlation peak) and low-pass (keeps hiss out).
        const float hp = x - focusCoef * lastIn[cc];
        lastIn[cc] = x;
        smooth[cc] += smoothCoef * (hp - smooth[cc]);
        if (std::abs (smooth[cc]) < 1.0e-15f) smooth[cc] = 0.0f;
        focus[cc][i] = focus[cc][j] = smooth[cc];
    }

    // Pointer such that p[0] is input sample `idx`; readable up to one ring length onwards from there.
    const float* at (const std::vector<float>& v, int64_t idx) const noexcept { return v.data() + (idx & ringMask); }

    // Normalised correlation of focus[a .. a+len) with the same stretch `lag` earlier, summed over channels.
    double correlate (int64_t a, int len, int lag, int stride) const noexcept
    {
        double xy = 0, xx = 1e-12, yy = 1e-12;
        for (int c = 0; c < channels; ++c)
        {
            const float* p = at (focus[size_t (c)], a);
            const float* q = at (focus[size_t (c)], a - lag);
            float sxy[4] = {}, sxx[4] = {}, syy[4] = {};
            const int n4 = (len / stride) & ~3;
            for (int i = 0; i < n4; i += 4)
                for (int j = 0; j < 4; ++j)
                {
                    const float x = p[(i + j) * stride], y = q[(i + j) * stride];
                    sxy[j] += x * y; sxx[j] += x * x; syy[j] += y * y;
                }
            for (int j = 0; j < 4; ++j) { xy += double (sxy[j]); xx += double (sxx[j]); yy += double (syy[j]); }
        }
        return xy / std::sqrt (xx * yy);
    }

    double periodicityAt (double period, int len, int64_t end) const noexcept
    {
        const int lag = int (std::lround (period));
        const int st = std::max (1, lag / 200);
        double best = 0;                                       // three neighbouring lags: tolerate a slightly wrong f0
        for (int d = -1; d <= 1; ++d)
        {
            const int l = lag + d * std::max (1, lag / 80);
            best = std::max (best, correlate (end - len + 1, len, l, st));
        }
        return best;
    }

    /*  Cleans the incoming f0: short dropouts and implausible jumps are bridged while the waveform itself still
        clearly repeats with the previous period. */
    void pushControl (const ShiftFrame& f) noexcept
    {
        Control c;
        c.ratio   = (f.ratio > 0.0f && f.ratio < 1.0e6f) ? std::clamp (f.ratio, float (kMinRatio), float (kMaxRatio)) : 1.0f;
        c.formant = (f.formantRatio > 0.0f && f.formantRatio < 1.0e6f)
                        ? std::clamp (f.formantRatio, float (kMinFormant), float (kMaxFormant)) : 1.0f;
        float f0 = (f.f0Hz > 0.0f && f.f0Hz < 1.0e6f) ? std::clamp (f.f0Hz, float (kLowestHz), float (kHighestHz)) : 0.0f;

        const bool odd = f0Held > 0.0f && (f0 <= 0.0f || std::abs (f0 / f0Held - 1.0f) > 0.07f);
        if (! odd)
        {
            f0Held = f0;
            pendingSamples = 0;
        }
        else
        {
            if (pendingSamples == 0 || std::abs (f0 - f0Pending) > 0.07f * f0Pending || (pendingSamples & 31) == 0)
            {
                if (acceptJump (f0) || pendingSamples > int (0.06 * sr)) { f0Held = f0; pendingSamples = 0; }
                else ++pendingSamples;
                f0Pending = f0;
            }
            else ++pendingSamples;
            f0 = f0Held;
        }
        c.f0 = f0;
        ctl[size_t (now & ringMask)] = c;
    }

    bool acceptJump (float f0) noexcept
    {
        const double pOld = sr / double (f0Held);
        const int64_t end = std::min (now, now - controlLag + int64_t (pOld));
        const double pNew = f0 > 0.0f ? sr / double (f0) : pOld;
        const int len = int (std::max ({ pOld, pNew, 64.0 }));   // both hypotheses are judged on the same stretch of signal
        const double old = periodicityAt (pOld, len, end);
        if (f0 <= 0.0f) return old < 0.8;
        const double fresh = periodicityAt (pNew, len, end);
        const double q = double (f0Held / f0);
        const bool multiple = q > 1.5 && std::abs (q - std::round (q)) < 0.05 * q;    // the old period also fits the claimed one
        return multiple ? fresh > old + 0.05 || old < 0.6 : fresh >= old - 0.05;
    }

    const Control& controlAt (double inputTime) const noexcept
    {
        int64_t idx = int64_t (std::floor (inputTime)) + controlLag;
        idx = std::clamp (idx, std::max<int64_t> (0, now - ringSize + 1), now);
        return ctl[size_t (idx & ringMask)];
    }

    //================================================================== spectral envelope
    /*  The grains are cut from a whitened signal: a lattice predictor removes the vocal tract envelope before the
        overlap-add and the inverse lattice restores it afterwards. The windows then act on short, flat pulses and no
        longer smear the formants. Analysis and synthesis use the same coefficients at the same sample index, so the pair
        cancels exactly whenever the grains are read in place, whatever the coefficients are. Reflection coefficients
        below one keep the synthesis stable under any interpolation. At high sample rates the unit delays become
        rateFold-sample delays (the model is periodic in 48 kHz), which keeps its resolution where the formants are. */
    static constexpr int kMaxFold = 4;
    struct Frame   { std::array<double, kOrder> k {}; double gain = 1.0; };
    struct Lattice { double b[kOrder + 1][2] = {}; };           // both channels side by side: they share the coefficients

    // Samples the whitening stage lags behind the input: lets the model look at both sides where latency allows it.
    int whitenDelay() const noexcept
    {
        const double pMax = sr / double (rangeFor (voice).minHz);
        return std::max (0, latency - int (0.6 * pMax + 0.0015 * sr));
    }

    static int64_t floorDiv (int64_t a, int64_t b) noexcept { return a >= 0 ? a / b : -((-a + b - 1) / b); }

    void blend (const std::array<Frame, kFrameRing>& ring, int64_t index, Frame& dst) const noexcept
    {
        const int64_t j = floorDiv (index, frameHop);
        const auto& a = ring[size_t (j & (kFrameRing - 1))];
        const auto& b = ring[size_t ((j + 1) & (kFrameRing - 1))];
        const double f = double (index - j * frameHop) / double (frameHop);
        for (size_t i = 0; i < size_t (kOrder); ++i) dst.k[i] = a.k[i] + f * (b.k[i] - a.k[i]);
        dst.gain = a.gain + f * (b.gain - a.gain);
    }

    void whitenUpTo (int64_t end) noexcept
    {
        while (excEnd < end)
        {
            const int64_t i = ++excEnd;
            if ((i & (frameHop - 1)) == 0 || ! modelReady) { modelReady = true; fitModel (floorDiv (i, frameHop) + 1); }
            if ((i & (subBlock - 1)) == 0) blend (frames, i, whitenNow);
            const auto slot = size_t (i & (rateFold - 1));
            auto& b = whiten[slot].b;
            double f[2] = { double (*at (audio[0], i)), channels > 1 ? double (*at (audio[1], i)) : 0.0 };
            double carry[2] = { f[0], f[1] };
            for (size_t m = 0; m < size_t (kOrder); ++m)
            {
                const double k = whitenNow.k[m];
                for (int c = 0; c < 2; ++c)
                {
                    const double old = b[m][c];
                    b[m][c] = carry[c];
                    carry[c] = old - k * f[c];
                    f[c] -= k * old;
                }
            }
            const auto w = size_t (i & ringMask);
            for (size_t c = 0; c < size_t (channels); ++c)
                excitation[c][w] = excitation[c][w + size_t (ringSize)] = float (f[c]);
        }
    }

    /*  The grains sounding now were whitened with the models of the places they were read from. Restoring with the same
        models, weighted by the windows, keeps the pair matched even when the voice changes quickly. */
    void updateShape (int64_t t) noexcept
    {
        double sum = 0; int64_t common = 0; bool same = true;
        for (int i = 0; i < numGrains; ++i)
        {
            const auto& g = grains[size_t (i)];
            const double x = double (t) - g.ts;
            source[size_t (i)] = std::min (excEnd, g.beta == 1.0 ? t + int64_t (std::llround (g.ta - g.ts)) : int64_t (std::llround (g.ta + g.beta * x)));
            const double w = 0.5 + 0.5 * g.cosv;
            weight[size_t (i)] = w > 1.0e-3 ? w : 0.0;
            sum += weight[size_t (i)];
            if (i == 0) common = source[0];
            same = same && source[size_t (i)] == common;
        }
        if (sum < 0.02) return;                                 // gap between grains: let the last model ring
        if (same) { blend (shapeFrames, common, shapeNow); return; }
        shapeNow.k.fill (0.0); shapeNow.gain = 0.0;
        for (int i = 0; i < numGrains; ++i)
        {
            const double w = weight[size_t (i)] / sum;
            if (w <= 0.0) continue;
            blend (shapeFrames, source[size_t (i)], scratch);
            for (size_t m = 0; m < size_t (kOrder); ++m) shapeNow.k[m] += w * scratch.k[m];
            shapeNow.gain += w * scratch.gain;
        }
    }

    void shapeOutput (int64_t t, float* acc) noexcept
    {
        const auto slot = size_t (t & (rateFold - 1));
        auto& b = shape[slot].b;
        double f[2] = { double (acc[0]) * shapeNow.gain, double (acc[1]) * shapeNow.gain };
        for (size_t m = size_t (kOrder); m-- > 0; )
        {
            const double k = shapeNow.k[m];
            for (int c = 0; c < 2; ++c)
            {
                f[c] += k * b[m][c];
                b[m + 1][c] = b[m][c] - k * f[c];
            }
        }
        if (! (std::abs (f[0]) + std::abs (f[1]) < 1.0e6))
        {
            f[0] = f[1] = 0;
            shape[slot] = Lattice {};
        }
        for (int c = 0; c < 2; ++c)
        {
            if (std::abs (f[c]) < 1.0e-18) f[c] = 0;
            b[0][c] = f[c];
            acc[c] = float (f[c]);
        }
    }

    // Levinson-Durbin; returns the remaining prediction error. Falls back to a shorter model when the input is degenerate.
    static double reflection (const double* r, std::array<double, kOrder>& k) noexcept
    {
        std::array<double, kOrder + 1> a {}, tmp {};
        a[0] = 1.0; k.fill (0.0);
        double e = r[0];
        if (! (e > 0.0)) return 1.0;
        for (int i = 1; i <= kOrder; ++i)
        {
            double q = r[i];
            for (int j = 1; j < i; ++j) q -= a[size_t (j)] * r[i - j];
            const double ki = q / e;
            if (! (std::abs (ki) < 0.99995)) break;
            k[size_t (i - 1)] = ki;
            tmp = a;
            for (int j = 1; j < i; ++j) a[size_t (j)] = tmp[size_t (j)] - ki * tmp[size_t (i - j)];
            a[size_t (i)] = ki;
            e *= 1.0 - ki * ki;
        }
        return e;
    }

    // Fits model frame j (centred on input sample j * frameHop) to about two periods of the input.
    void fitModel (int64_t j) noexcept
    {
        const Control& c = controlAt (double (j * frameHop));
        Frame& fr = frames[size_t (j & (kFrameRing - 1))];
        fr = frames[size_t ((j - 1) & (kFrameRing - 1))];         // silence keeps the previous shape
        /*  Formants that simply follow the pitch need no model: plain resampling of the waveform is exact then. The choice
            is made at the start of a voiced stretch only, where the grains are still read in place and the pair cancels. */
        const bool voicedNow = c.f0 > 0.0f;
        if (voicedNow && ! modelVoiced && std::abs (c.ratio - 1.0f) > 0.003f)
            whitening = std::abs (c.formant - c.ratio) > 0.002f * c.ratio;
        modelVoiced = voicedNow;
        if (whitening) fitEnvelope (j, c, fr); else fr.k.fill (0.0);
        shapeModel (fr, shapeFrames[size_t (j & (kFrameRing - 1))], voicedNow && whitening ? double (c.formant) : 1.0);
    }

    void fitEnvelope (int64_t j, const Control& c, Frame& fr) noexcept
    {
        // Two channels travel through one complex transform; the model describes the sum of their power spectra.
        const double f0 = c.f0 > 0.0f ? double (c.f0) : 160.0;
        const double rate = sr / rateFold;                      // the model's own sampling rate
        const int half = int (std::clamp (kModelPeriods * rate / f0, 0.005 * rate, kFftSize / 2 - 1.0));
        const int64_t centre = std::min (j * frameHop, now - int64_t (half + 1) * rateFold);
        const double w = kPi / (half + 1), cs = std::cos (w), sn = std::sin (w);
        double re = std::cos (-w * half), im = std::sin (-w * half);
        const float* x0 = at (audio[0], centre - int64_t (half) * rateFold);
        const float* x1 = channels > 1 ? at (audio[1], centre - int64_t (half) * rateFold) : nullptr;
        fft.clear();
        for (int i = 0; i <= 2 * half; ++i)
        {
            double a = 0, b = 0;
            for (int q = 0; q < rateFold; ++q)
            {
                a += double (x0[i * rateFold + q]);
                if (x1 != nullptr) b += double (x1[i * rateFold + q]);
            }
            fft.re[size_t (i)] = float (a * (0.5 + 0.5 * re)); fft.im[size_t (i)] = float (b * (0.5 + 0.5 * re));
            const double t2 = re * cs - im * sn; im = re * sn + im * cs; re = t2;
        }
        fft.run (kFftSize);
        constexpr int H = kFftSize / 2;
        double total = 0;
        for (int i = 0; i <= H; ++i)
        {
            power[size_t (i)] = fft.power (i, kFftSize); total += power[size_t (i)];
        }
        if (! (total > 1.0e-7)) return;
        const double floorPower = kModelFloor * total;

        // One reading per harmonic (mean power of its band), joined by a smooth curve in the log domain: the model
        // then follows the vocal tract and not the harmonics, which would pin the old pitch into the output.
        const double spacing = std::max (f0, 90.0) / rate * kFftSize;
        const int bands = std::min (int (double (H) / spacing), kMaxBands - 2);
        for (int m = 1; m <= bands; ++m)
        {
            const double lo = (m - kBandReach) * spacing, hi = (m + kBandReach) * spacing;
            const int i0 = int (std::ceil (lo)), i1 = std::min (int (std::floor (hi)), H);
            double e = 0; int n = 0;
            for (int i = i0; i <= i1; ++i, ++n) e += power[size_t (i)];
            band[size_t (m)] = std::log (e / std::max (1, n) + floorPower / spacing);
        }
        band[0] = band[1]; band[size_t (bands + 1)] = band[size_t (bands)];
        constexpr int G = kModelGrid;
        for (int i = 0; i <= G / 2; ++i)
        {
            const double x = std::clamp (double (i) * (kFftSize / G) / spacing, 1.0, double (bands));
            const int q = std::min (int (x), std::max (1, bands - 1));
            const double u = x - q;
            const double y0 = band[size_t (q - 1)], y1 = band[size_t (q)], y2 = band[size_t (q + 1)],
                         y3 = band[size_t (std::min (q + 2, bands + 1))];
            const double y = y1 + 0.5 * u * (y2 - y0 + u * (2 * y0 - 5 * y1 + 4 * y2 - y3 + u * (3 * (y1 - y2) + y3 - y0)));
            power[size_t (i)] = std::exp (std::clamp (y, -60.0, 60.0));
        }
        double r[kOrder + 1];
        autocorrelation (r);
        reflection (r, fr.k);
    }

    // power[0 .. grid/2] -> r[0 .. order]
    void autocorrelation (double* r) noexcept
    {
        constexpr int G = kModelGrid;
        double peak = 1.0e-300;
        for (int i = 0; i <= G / 2; ++i) peak = std::max (peak, power[size_t (i)]);
        fft.clear();
        for (int i = 0; i <= G / 2; ++i) fft.re[size_t (i)] = fft.re[size_t ((G - i) & (G - 1))] = float (power[size_t (i)] / peak);
        fft.run (G);
        for (int i = 0; i <= kOrder; ++i) r[i] = double (fft.re[size_t (i)]) * peak / G;
        r[0] *= 1.0 + 1.0e-9;
    }

    // Model for the output side: the input's, or a copy stretched along frequency by the formant ratio.
    void shapeModel (const Frame& src, Frame& dst, double beta) noexcept
    {
        dst = src;
        if (std::abs (beta - 1.0) < 1.0e-3) return;

        // reflection -> polynomial -> power spectrum -> stretched spectrum -> autocorrelation -> reflection
        std::array<double, kOrder + 1> a {}, tmp {};
        a[0] = 1.0;
        for (int i = 1; i <= kOrder; ++i)
        {
            const double k = src.k[size_t (i - 1)];
            tmp = a;
            for (int m = 1; m < i; ++m) a[size_t (m)] = tmp[size_t (m)] - k * tmp[size_t (i - m)];
            a[size_t (i)] = k;
        }
        fft.clear();
        for (int i = 0; i <= kOrder; ++i) fft.re[size_t (i)] = i == 0 ? 1.0f : float (-a[size_t (i)]);
        fft.run (kModelGrid);
        constexpr int H = kModelGrid / 2;
        std::array<double, H + 1> logPower {};
        for (int i = 0; i <= H; ++i) logPower[size_t (i)] = -std::log (0.5 * fft.power (i, kModelGrid) + 1.0e-12);
        for (int i = 0; i <= H; ++i)
        {
            const double x = std::min (double (i) / beta, double (H));
            const int q = std::min (int (x), H - 1);
            const double p0 = logPower[size_t (q)], p1 = logPower[size_t (q + 1)];
            power[size_t (i)] = std::exp (p0 + (x - q) * (p1 - p0));
        }
        double r[kOrder + 1];
        autocorrelation (r);
        dst.gain = std::sqrt (reflection (r, dst.k) / beta);
    }

    // Small in-place complex transform on separate real / imaginary arrays; the inner loops vectorise.
    struct Fft
    {
        std::array<float, kFftSize> re {}, im {};
        std::array<float, kFftSize> twr {}, twi {};             // stage with half length h starts at index h
        Fft()
        {
            for (int h = 1; h < kFftSize; h *= 2)
                for (int q = 0; q < h; ++q)
                {
                    twr[size_t (h + q)] = float (std::cos (kPi * q / h));
                    twi[size_t (h + q)] = float (-std::sin (kPi * q / h));
                }
        }
        void clear() noexcept { re.fill (0.0f); im.fill (0.0f); }
        double power (int i, int size) const noexcept            // |X(i)|^2 + |X(-i)|^2
        {
            const auto u = size_t (i), v = size_t ((size - i) & (size - 1));
            return double (re[u] * re[u] + im[u] * im[u] + re[v] * re[v] + im[v] * im[v]);
        }
        void run (int size) noexcept                             // any power of two up to kFftSize
        {
            for (int i = 1, j = 0; i < size; ++i)
            {
                int bit = size >> 1;
                for (; j & bit; bit >>= 1) j ^= bit;
                j ^= bit;
                if (i < j) { std::swap (re[size_t (i)], re[size_t (j)]); std::swap (im[size_t (i)], im[size_t (j)]); }
            }
            for (int h = 1; h < size; h *= 2)
            {
                const float* wr = twr.data() + h; const float* wi = twi.data() + h;
                for (int s = 0; s < size; s += 2 * h)
                {
                    float* ar = re.data() + s; float* ai = im.data() + s; float* br = ar + h; float* bi = ai + h;
                    for (int q = 0; q < h; ++q)
                    {
                        const float mr = br[q] * wr[q] - bi[q] * wi[q], mi = br[q] * wi[q] + bi[q] * wr[q];
                        br[q] = ar[q] - mr; bi[q] = ai[q] - mi;
                        ar[q] += mr; ai[q] += mi;
                    }
                }
            }
        }
    };

    //================================================================== marks
    double& markRef (int64_t k) noexcept      { return marks[size_t (k & (kMarkRing - 1))]; }
    double  markAt (int64_t k) const noexcept
    {
        if (k > lastK) return marks[size_t (lastK & (kMarkRing - 1))] + double (k - lastK) * lastP;
        if (k < firstK) return marks[size_t (firstK & (kMarkRing - 1))] - double (firstK - k) * firstP;
        return marks[size_t (k & (kMarkRing - 1))];
    }

    double phaseToTime (double phase) const noexcept
    {
        const auto k = int64_t (std::floor (phase));
        const double fr = phase - double (k), a = markAt (k);
        return fr == 0.0 ? a : a + fr * (markAt (k + 1) - a);
    }

    // Energy centre of the cycle around `target`, returned as an offset in -P/2 .. P/2. strength: 0..1.
    double cycleCentre (double target, double period, double& strength) const noexcept
    {
        const int half = int (period);
        double centre = target;
        const double latest = double (now - half - 1);
        while (centre > latest) centre -= period;
        const auto c0 = int64_t (std::floor (centre));
        const int st = std::max (1, half / 200);
        const double w = 2.0 * kPi / period, v = 0.5 * w, cs = std::cos (v * st), sn = std::sin (v * st);
        double hr = std::cos (-v * half), hi = std::sin (-v * half), zr = 0, zi = 0, s0 = 1e-20;   // half-rate oscillator
        const float* p0 = at (focus[0], c0 - half);
        const float* p1 = channels > 1 ? at (focus[1], c0 - half) : nullptr;
        for (int i = 0; i <= 2 * half; i += st)
        {
            double e = double (p0[i]) * double (p0[i]);
            if (p1 != nullptr) e += double (p1[i]) * double (p1[i]);
            e *= 1.0 + hr;                                      // Hann over two periods: exact for a periodic signal
            zr += e * (hr * hr - hi * hi); zi += e * 2.0 * hr * hi; s0 += e;
            const double r2 = hr * cs - hi * sn;
            hi = hr * sn + hi * cs; hr = r2;
        }
        strength = std::min (1.0, 2.0 * std::sqrt (zr * zr + zi * zi) / s0);
        double off = double (c0) + std::atan2 (zi, zr) / w - centre + kCentreShift * period;
        off -= period * std::round (off / period);
        return off;
    }

    void acquireMarks (double from, double period) noexcept
    {
        double strength = 0;
        // Read the cycle a little after the onset if the latency allows: the very first cycles are weak and misleading.
        const double probe = from + 2.5 * period;
        double m = probe + cycleCentre (probe, period, strength);
        m -= period * std::floor ((m - from) / period);
        firstK = lastK = 0;
        firstP = lastP = period;
        markRef (0) = m;
        haveMarks = true;
    }

    // Search the repeat distance from the last mark within lo..hi samples.
    double searchPeriod (double from, double lo, double hi, double guess, double& peak) const noexcept
    {
        const double h = 0.75 * guess;
        int64_t end = int64_t (from + guess + h);
        end = std::min (end, now);
        const int len = std::max (int (2.0 * h), 48);
        const int64_t a = end - len + 1;
        const int st = std::max (1, int (guess / 200.0)), stFine = std::max (1, int (guess / 800.0));
        int l0 = std::max (4, int (std::floor (lo))), l1 = std::max (l0 + 2, int (std::ceil (hi)));
        int best = l0; double bestC = -2;
        for (int l = l0; l <= l1; l += st)
        {
            const double c = correlate (a, len, l, st);
            if (c > bestC) { bestC = c; best = l; }
        }
        if (st > 1)
        {
            const int b0 = best - st, b1 = best + st;
            bestC = -2;
            for (int l = b0; l <= b1; ++l)
            {
                const double c = correlate (a, len, l, stFine);
                if (c > bestC) { bestC = c; best = l; }
            }
        }
        const double cm = correlate (a, len, best - 1, stFine), cp = correlate (a, len, best + 1, stFine);
        const double den = cm - 2.0 * bestC + cp;
        const double d = den < -1e-12 ? std::clamp (0.5 * (cm - cp) / den, -1.0, 1.0) : 0.0;
        peak = bestC;
        return double (best) + d;
    }

    void addMark() noexcept
    {
        const double prev = markAt (lastK);
        const float f0 = controlAt (prev + lastP).f0;
        const double pf = f0 > 0.0f ? sr / double (f0) : lastP;
        const bool jump = std::abs (pf / lastP - 1.0) > 0.08;
        double lo = pf, hi = pf;
        if (! jump) { lo = std::min (pf, lastP); hi = std::max (pf, lastP); }
        const double margin = 1.5 + 0.015 * pf;
        double peak = 0;
        double p = searchPeriod (prev, lo - margin, hi + margin, jump ? pf : lastP, peak);
        if (peak < 0.6)                                        // unclear repetition: lean on the supplied f0
            p = pf + (p - pf) * std::clamp ((peak - 0.2) / 0.4, 0.0, 1.0);

        double strength = 0;
        const double off = cycleCentre (prev + p, p, strength);
        // Moving a mark within its cycle detunes the output by move * |1 - 1/ratio|: allow what stays below two cents,
        // and more where the cycles do not match anyway.
        const double sense = std::abs (1.0 - 1.0 / double (controlAt (prev + p).ratio));
        const double free  = std::clamp (1.0 - peak, 0.0, 1.0);
        const double limit = p * (jump ? 0.5 : 0.0012 / (sense + 0.03) + 0.05 * free * free)
                             + p * (lastK - firstK < 3 ? 0.5 : lastK - firstK < 7 ? 0.05 : 0.0);   // settle quickly after an onset
        const double pull = std::clamp (off * strength * (jump ? 1.0 : lastK - firstK < 3 ? 0.5 : 0.15), -limit, limit);
        ++lastK;
        markRef (lastK) = prev + p + pull;
        lastP = std::clamp (p, sr / kHighestHz, sr / kLowestHz);
        if (lastK - firstK > kMarkRing - 8) firstK = lastK - (kMarkRing - 8);
    }

    void needMark (int64_t k) noexcept { for (int guard = 0; lastK < k && guard < 64; ++guard) addMark(); }

    //================================================================== scheduling
    double period (int64_t k) const noexcept { return markAt (k) - markAt (k - 1); }

    struct Plan { double phase, ts, ratio, beta; };

    /*  How fast a grain is read. The model restores the envelope, so this is free to choose: below about half a semitone
        plain resampling is best (no overlap of shifted copies, breath stays untouched), beyond that unstretched grains
        keep the formants more exactly. */
    double grainStretch (double ratio, double formant) const noexcept
    {
        if (whitening)
        {
            const double st = std::abs (12.0 * std::log2 (ratio)), 
                         throat = std::abs (12.0 * std::log2 (formant)),
                         plain = std::clamp ((1.0 - st) / 0.6, 0.0, 1.0) * std::clamp (1.0 - throat, 0.0, 1.0);
            formant = std::clamp (formant, 0.7, 1.6);
            formant *= std::pow (ratio / formant, plain);
        }
        return std::abs (formant - 1.0) < 1.0e-6 ? 1.0 : formant;
    }

    Plan planNext() const noexcept
    {
        Plan p {};
        double r = double (controlAt (curTs).ratio), sum = 0;
        double end = phaseToTime (curPhase + 1.0 / r);
        for (int pass = 0; pass < 2; ++pass)
        {
            sum = 0;
            for (int i = 0; i < 8; ++i) sum += double (controlAt (curTs + (end - curTs) * (i + 0.5) / 8.0).ratio);
            r = sum / 8.0;
            end = phaseToTime (curPhase + 1.0 / r);
        }
        double step = 1.0 / r;
        if (std::abs (r - 1.0) < 2.0e-4)                        // unity: creep back to coincidence, inaudibly slowly (2 cents)
        {
            const double c = curPhase - std::round (curPhase);
            if (std::abs (c) <= 1.1e-3) { p.phase = std::round (curPhase) + 1.0; step = 0; }
            else step = 1.0 - std::copysign (1.1e-3, c);
        }
        if (step > 0) p.phase = curPhase + step;
        p.ts = phaseToTime (p.phase);
        p.ratio = r;
        p.beta = double (controlAt (p.ts).formant);
        p.beta = grainStretch (p.ratio, p.beta);
        return p;
    }

    int64_t chooseMark (const Plan& p) const noexcept
    {
        const double per = lastP, b = p.beta;
        const double half = per / b;
        const double reach = double (latency - whitenDelay()) - kHalfTaps * std::max (1.0, b) - 2.0
                             - 1.1 * half * std::abs (1.0 - b);
        const auto k0 = int64_t (std::llround (p.phase));
        int64_t k = k0;
        const int64_t follow = curKa + 1;                       // hysteresis: keep walking cycle by cycle if possible
        if (std::abs (double (follow) - p.phase) < 0.55) k = follow;
        const double ahead = std::min (0.6 * per, reach);
        for (int guard = 0; guard < 8 && markAt (k) - p.ts > ahead; ++guard) --k;
        return k;
    }

    Grain* newGrain() noexcept
    {
        if (numGrains >= kMaxGrains)                            // cannot happen with the ratio limits; drop the oldest if it does
        {
            int old = 0;
            for (int i = 1; i < numGrains; ++i) if (grains[size_t (i)].ts < grains[size_t (old)].ts) old = i;
            grains[size_t (old)] = grains[size_t (--numGrains)];
        }
        auto& g = grains[size_t (numGrains++)];
        g.active = true; g.rightSet = false;
        g.serial = curSerial = ++serialCounter;
        return &g;
    }

    Grain* current() noexcept
    {
        for (int i = 0; i < numGrains; ++i) if (grains[size_t (i)].serial == curSerial) return &grains[size_t (i)];
        return nullptr;
    }

    void initGrain (Grain& g, int64_t t) noexcept
    {
        const double w = kPi / g.wl, x = w * (double (t) - g.ts);
        g.cosv = std::cos (x); g.sinv = std::sin (x);
        g.rotc = std::cos (w); g.rots = std::sin (w);
        g.plain = false;
        if (g.beta == 1.0)
        {
            const double d = g.ta - g.ts;
            const double fl = std::floor (d);
            const double fr = d - fl;
            g.shift = int64_t (fl);
            g.plain = fr == 0.0;
            if (! g.plain)
            {
                float sum = 0;
                for (int i = 0; i < kTaps; ++i)
                {
                    g.kernel[i] = kernelAt (double (i - (kHalfTaps - 1)) - fr);
                    sum += g.kernel[i];
                }
                const float inv = 1.0f / sum;
                for (auto& k : g.kernel) k *= inv;
            }
        }
    }

    void setRight (Grain& g, double wr, int64_t t) noexcept
    {
        g.wr = wr; g.rightSet = true;
        const double w = kPi / wr, x = w * (double (t) - g.ts);
        g.cosv = std::cos (x); g.sinv = std::sin (x);
        g.rotc = std::cos (w); g.rots = std::sin (w);
    }

    void launchVoiced (const Plan& p, int64_t ka, double wl, int64_t t) noexcept
    {
        Grain& g = *newGrain();
        g.voiced = true;
        g.ts = p.ts; g.ta = markAt (ka); g.ka = ka; g.beta = p.beta;
        g.wl = wl;
        g.gain = float (std::sqrt (p.beta / p.ratio));
        initGrain (g, t);
        curTs = p.ts; curPhase = p.phase; curKa = ka; curVoiced = true;
    }

    void launchPlain (double ts, double wl, int64_t t) noexcept
    {
        Grain& g = *newGrain();
        g.voiced = false;
        g.ts = g.ta = ts; g.beta = 1.0; g.wl = wl; g.gain = 1.0f;
        initGrain (g, t);
        curTs = ts; curVoiced = false;
    }

    void schedule (int64_t t) noexcept
    {
        const double td = double (t);
        for (int guard = 0; guard < 8; ++guard)
        {
            if (curVoiced)
            {
                Plan p = planNext();
                if (controlAt (p.ts).f0 > 0.0f)
                {
                    int64_t ka = chooseMark (p);
                    double wl = period (ka) / p.beta;
                    if (p.ts - wl > td)
                    {
                        nextCheck = std::min (int64_t (std::ceil (p.ts - wl)), t + 16);
                        return;
                    }
                    needMark (std::max (ka, int64_t (std::ceil (p.phase))));
                    p = planNext();
                    ka = chooseMark (p);
                    needMark (std::max (ka, int64_t (std::ceil (p.phase))));
                    p.ts = phaseToTime (p.phase);
                    wl = period (ka) / p.beta;
                    if (p.ts - wl < td - 1.0)                   // late (ratio or f0 jumped): shorten the fade-in, never cut it
                    {
                        const double least = std::max (0.35 * period (ka), 0.0008 * sr);
                        if (p.ts < td + least)
                        {
                            const double local = std::max (1.0, markAt (int64_t (std::floor (p.phase)) + 1)
                                                                  - markAt (int64_t (std::floor (p.phase))));
                            p.phase += (td + least - p.ts) / local;
                            needMark (int64_t (std::ceil (p.phase)));
                            p.ts = std::max (phaseToTime (p.phase), td + 0.5 * least);
                            ka = chooseMark (p);
                            needMark (ka);
                        }
                        wl = std::min (wl, p.ts - td);
                    }
                    launchVoiced (p, ka, wl, t);
                    continue;
                }
                if (td < curTs) { nextCheck = std::min (int64_t (std::ceil (curTs)), t + 16); return; }
                const double hop = std::clamp (lastP, 0.003 * sr, 0.012 * sr);
                Grain* g = current();
                double base = curTs;
                if (g != nullptr && ! g->rightSet) setRight (*g, hop, t);
                else base = td;
                launchPlain (base + hop, hop, t);
            }
            else
            {
                if (td < curTs) { nextCheck = int64_t (std::ceil (curTs)); return; }
                Grain* g = current();
                double base = curTs;
                if (g == nullptr || g->rightSet) { base = td; g = nullptr; }
                const double probe = 0.003 * sr;
                const float f0 = controlAt (base + probe).f0;
                if (f0 > 0.0f)
                {
                    const double per = sr / double (f0);
                    if (! haveMarks || markAt (lastK) < base - 2.5 * per || markAt (lastK) > base + 4.0 * per
                        || std::abs (lastP / per - 1.0) > 0.08)
                        acquireMarks (base + 0.5 * per, per);
                    const double least = std::max (0.45 * per, 0.0015 * sr);
                    int64_t k = lastK;
                    while (k > firstK && markAt (k - 1) >= base + least) --k;
                    for (int n = 0; n < 64 && markAt (k) < base + least; ++n) needMark (++k);
                    Plan p {};
                    p.phase = double (k); p.ts = markAt (k);
                    p.ratio = double (controlAt (p.ts).ratio);
                    p.beta  = double (controlAt (p.ts).formant);
                    p.beta = grainStretch (p.ratio, p.beta);
                    curKa = k - 1;
                    const int64_t ka = chooseMark (p);
                    const double hop = p.ts - base;
                    if (g != nullptr) setRight (*g, hop, t);
                    launchVoiced (p, ka, hop, t);
                }
                else
                {
                    const double hop = 0.004 * sr;
                    if (g != nullptr) setRight (*g, hop, t);
                    launchPlain (base + hop, hop, t);
                }
            }
        }
        nextCheck = t + 1;
    }

    //================================================================== output side
    bool renderGrain (Grain& g, int64_t t, float* acc) noexcept
    {
        const double x = double (t) - g.ts;
        if (x >= 0.0)
        {
            if (! g.rightSet)
            {
                double wr = 0.004 * sr;
                if (g.voiced) { needMark (g.ka + 1); wr = period (g.ka + 1) / g.beta; }
                setRight (g, wr, t);
            }
            if (x >= g.wr) { g.active = false; return false; }
        }
        const float w = float (0.5 + 0.5 * g.cosv) * g.gain;
        const double nc = g.cosv * g.rotc - g.sinv * g.rots;
        g.sinv = g.sinv * g.rotc + g.cosv * g.rots; g.cosv = nc;

        if (g.beta == 1.0)
        {
            int64_t idx = t + g.shift;
            if (g.plain)
            {
                idx = std::min (idx, excEnd);
                for (int c = 0; c < channels; ++c) acc[c] += w * *at (excitation[size_t (c)], idx);
            }
            else
            {
                idx = std::min (idx, excEnd - kHalfTaps);
                for (int c = 0; c < channels; ++c)
                    acc[c] += w * dot32 (g.kernel, at (excitation[size_t (c)], idx - (kHalfTaps - 1)));
            }
            return true;
        }

        const double sc = std::min (1.0, 1.0 / g.beta);
        const int half = int (std::ceil (kHalfTaps * std::max (1.0, g.beta)));
        double pos = std::min (g.ta + g.beta * x, double (excEnd - half));
        const auto i0 = int64_t (std::floor (pos));
        const double fr = pos - double (i0);
        const float* p0 = at (excitation[0], i0 - half + 1);
        const float* p1 = channels > 1 ? at (excitation[1], i0 - half + 1) : p0;
        float s0 = 0, s1 = 0;
        for (int i = 0; i < 2 * half; ++i)
        {
            const float k = kernelAt ((double (i - half + 1) - fr) * sc);
            s0 += k * p0[i]; s1 += k * p1[i];
        }
        acc[0] += w * float (sc) * s0;
        if (channels > 1) acc[1] += w * float (sc) * s1;
        return true;
    }

    //================================================================== state
    double sr = 48000.0;
    int channels = 1, latency = 0, controlLag = 0, ringSize = 0;
    int64_t ringMask = 0, now = 0, nextCheck = 0;
    VoiceType voice = VoiceType::altoTenor;
    QualityMode quality = QualityMode::highQuality;

    std::array<std::vector<float>, 2> audio, focus, excitation;
    std::array<double, kFftSize / 2 + 1> power {};
    std::array<double, kMaxBands + 2> band {};
    std::array<Frame, kFrameRing> frames {}, shapeFrames {};
    Frame whitenNow {}, shapeNow {};
    std::array<Lattice, kMaxFold> whiten {}, shape {};
    Fft fft;
    int rateFold = 1, subBlock = 16, frameHop = 256;
    int64_t excEnd = 0;
    bool whitening = true, modelReady = false, modelVoiced = false, latencyMoved = false;
    Frame scratch {};
    std::array<double, kMaxGrains> weight {};
    std::array<int64_t, kMaxGrains> source {};
    std::vector<Control> ctl;
    std::vector<float> table;
    float lastIn[2] = {}, smooth[2] = {}, focusCoef = 0, smoothCoef = 1;

    float f0Held = 0, f0Pending = 0;
    int pendingSamples = 0;

    std::array<double, kMarkRing> marks {};
    int64_t firstK = 0, lastK = 0;
    double firstP = 240, lastP = 240;
    bool haveMarks = false;

    std::array<Grain, kMaxGrains> grains {};
    int numGrains = 0;
    uint32_t curSerial = 0, serialCounter = 0;
    double curTs = 0, curPhase = 0;
    int64_t curKa = 0;
    bool curVoiced = false;
};
} // namespace

std::unique_ptr<IPitchShifter> makePsolaShifter() { return std::make_unique<PsolaShifter>(); }
} // namespace ovt
