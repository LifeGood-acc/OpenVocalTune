// OVT race arm C: f0-informed spectral pitch shifter.
//
// Method (one frame, centre tc):
//  1. The input around tc is resampled along the f0 track so that the fundamental is constant and one period is exactly P samples
//     (P 5-smooth). Vibrato and glides are thereby removed before any spectrum is taken: harmonic k sits exactly on bin k*q of an M = q*P FFT.
//  2. Deterministic part: weighted least-squares periodic fit = pitch-synchronous harmonic spectrum A[k] (FFT of size P).
//  3. Residual (breath, jitter, amplitude changes) = signal - fit, windowed, FFT of size M.
//  4. Harmonic lobe k is moved rigidly by k*(ratio-1)*f0 and rotated by k*Phi, Phi = integral of (ratio-1)*f0. Phi is common to all
//     harmonics, so their mutual phase relation (the pulse shape) is untouched: no phasiness, no pulse detection needed.
//     For the fit this is evaluated exactly (one cycle read at the output phase); for the residual in the M-point spectrum.
//  5. Formants: spectral envelope through the harmonics (log domain, order given by f0), each lobe gets E(k*ratio/formantRatio)/E(k)
//     including the minimum-phase difference.
//  6. The frame is read back along the output f0 track and overlap-added. ratio 1, formant 1, Phi 0 and unvoiced frames are plain copies.
#include "SpectralShifter.h"
#include "SpectralFft.h"
#include <bit>
#include <complex>
#include <cstring>
#include <mutex>
#ifdef OVT_TUNE
 #include <cstdlib>
 #include <string>
#endif

namespace ovt
{
namespace
{
using namespace spectral;

constexpr double kPi = 3.14159265358979323846;
constexpr int kMaxCh = 2;
constexpr int kTaps = 16;          // interpolation taps at the base rate (~48 kHz)
constexpr int kPhases = 256;
constexpr int kLobeTaps = 6, kLobePhases = 128;
constexpr double kLowestHz = 28.0, kHighestHz = 2000.0;

double besselI0 (double x)
{
    double s = 1.0, t = 1.0;
    for (int k = 1; k < 40; ++k) { t *= (x / (2.0 * k)) * (x / (2.0 * k)); s += t; }
    return s;
}
double sinc (double x) { return std::abs (x) < 1e-9 ? 1.0 : std::sin (kPi * x) / (kPi * x); }

std::shared_ptr<const FftBank> sharedBank (int maxSize)
{
    static std::mutex lock;
    static std::weak_ptr<const FftBank> cache;
    const std::lock_guard<std::mutex> guard (lock);
    auto bank = cache.lock();
    if (bank == nullptr || bank->maxSize < maxSize) { bank = std::make_shared<const FftBank> (maxSize); cache = bank; }
    return bank;
}

// Windowed-sinc fractional reader; cutoff 1 / decim of Nyquist.
struct Interpolator
{
    int taps = kTaps;
    std::vector<float> table;

    void design (int decim)
    {
        taps = kTaps * decim;
        table.assign ((size_t) ((kPhases + 1) * taps), 0.0f);
        const double beta = 8.0, norm = besselI0 (beta), half = 0.5 * taps;
        for (int p = 0; p <= kPhases; ++p)
        {
            double sum = 0.0;
            std::vector<double> row ((size_t) taps);
            for (int i = 0; i < taps; ++i)
            {
                const double x = (double) (i - taps / 2 + 1) - (double) p / kPhases;
                const double u = x / half;
                row[(size_t) i] = std::abs (u) >= 1.0 ? 0.0 : sinc (x / decim) / decim * besselI0 (beta * std::sqrt (1.0 - u * u)) / norm;
                sum += row[(size_t) i];
            }
            for (int i = 0; i < taps; ++i) table[(size_t) (p * taps + i)] = (float) (row[(size_t) i] / sum);
        }
    }

    // x points at the sample with integer position 0; frac in [0, 1)
    void read (const float* const* x, int nch, float frac, float* dst) const noexcept
    {
        const float pos = frac * (float) kPhases;
        const int p = std::min (kPhases - 1, (int) pos);
        const float a = pos - (float) p;
        const float* h0 = table.data() + p * taps;
        const float* h1 = h0 + taps;
        const F4 va = F4::all (a);
        F4 acc[kMaxCh] = { F4::zero(), F4::zero() };
        for (int i = 0; i < taps; i += 4)
        {
            const F4 u = F4::load (h0 + i), h = u + va * (F4::load (h1 + i) - u);
            for (int c = 0; c < nch; ++c) acc[c] = acc[c] + h * F4::load (x[c] - taps / 2 + 1 + i);
        }
        for (int c = 0; c < nch; ++c) dst[c] = acc[c].sum();
    }
};

// Fast approximations (relative error below 1e-4), plain C++ so that the compiler can vectorise the loops.
inline float fastLog (float x) noexcept                        // x > 0, normal
{
    const auto bits = std::bit_cast<std::uint32_t> (x);
    const auto e = (std::int32_t) (bits - 0x3f3504f3u) >> 23;
    const float m = std::bit_cast<float> (bits - ((std::uint32_t) e << 23)) - 1.0f;      // [sqrt(1/2), sqrt(2)) - 1
    const float s = m / (2.0f + m), z = s * s;
    return (float) e * 0.69314718f + s * (2.0f + z * (0.66666667f + z * (0.4f + z * 0.28571429f)));
}
inline float fastExp (float x) noexcept                        // |x| < 80
{
    const float t = x * 1.44269504f;
    const auto n = (std::int32_t) (t + (t < 0.0f ? -0.5f : 0.5f));
    const float r = (t - (float) n) * 0.69314718f;
    const float p = 1.0f + r * (1.0f + r * (0.5f + r * (0.16666667f + r * (0.041666667f + r * 0.0083333333f))));
    return p * std::bit_cast<float> ((std::uint32_t) (n + 127) << 23);
}

struct Config
{
    int hop = 0, half = 0, future = 0, spread = 0, latency = 0;
    double pastPeriods = 0, futurePeriods = 0, fitPast = 0, fitFuture = 0;
};

class SpectralShifter final : public IPitchShifter
{
public:
    const char* name() const noexcept override { return "Spectral"; }
    int latencySamples() const noexcept override { return cfg.latency; }

    void prepare (double sampleRate, int maxBlock, int numChannels) override
    {
        fs = sampleRate;
        (void) maxBlock;
        channels = std::clamp (numChannels, 1, kMaxCh);
        decim = std::clamp ((int) std::lround (fs / 48000.0), 1, 4);
        baseRate = fs / decim;
        inRead.design (decim);
        outRead.design (1);

        maxPeriod = (int) std::ceil (baseRate / kLowestHz * 1.12) + 8;
        bank = sharedBank (maxPeriod * 8 + 16);

        const int need = (int) (fs * (4.5 / kLowestHz + 0.1));
        ringSize = 1; while (ringSize < need) ringSize *= 2;
        for (auto& r : inRing) r.assign ((size_t) (2 * ringSize), 0.0f);
        for (auto& r : outRing) r.assign ((size_t) ringSize, 0.0f);
        usedF.assign ((size_t) ringSize, 0.0f);
        ctl.assign ((size_t) ringSize, ShiftFrame{});
        cumIn.assign ((size_t) ringSize, 0.0);

        const auto big = (size_t) (bank->maxSize + 64);
        for (auto* v : { &xw[0], &xw[1], &wa, &fitSum, &spRe, &spIm, &outRe, &outIm, &tmpRe, &tmpIm }) v->assign (big, 0.0f);
        for (auto* v : { &cyRe, &cyIm, &hiRe, &hiIm, &tabRe, &tabIm, &passRe, &passIm, &ctRe, &ctIm, &logE, &logN, &theta, &gainN, &gainRe, &gainIm }) v->assign ((size_t) (2 * maxPeriod + 256), 0.0f);

        hannTable.resize (kHann + 2);
        for (int i = 0; i < kHann + 2; ++i) hannTable[(size_t) i] = (float) (0.5 + 0.5 * std::cos (kPi * std::min (1.0, (double) i / kHann)));

        levels.assign ((size_t) (fs * 0.02), 0.0f);
        lobeKernel.resize ((size_t) ((kLobePhases + 1) * kLobeTaps));
        for (int p = 0; p <= kLobePhases; ++p)
            for (int i = 0; i < kLobeTaps; ++i)
            {
                const double x = (double) (i - kLobeTaps / 2 + 1) - (double) p / kLobePhases, u = x / (kLobeTaps / 2);
                lobeKernel[(size_t) (p * kLobeTaps + i)] = std::abs (u) >= 1.0 ? 0.0f : (float) (sinc (x) * besselI0 (5.5 * std::sqrt (1.0 - u * u)) / besselI0 (5.5));
            }
        // Transform of the lobe partition: weight with which the cycle s periods away contributes. Its square gives the residual's power.
        cycleGain.resize (kCycleRes * kCycleSpan + 2);
        for (size_t i = 0; i < cycleGain.size(); ++i)
        {
            const double s = (double) i / kCycleRes;
            double acc = 0.0; constexpr int steps = 400;
            for (int j = 0; j < steps; ++j) { const double x = (j + 0.5) / steps; acc += 2.0 * partition (x) * std::cos (2.0 * kPi * x * s) / steps; }
            cycleGain[i] = (float) (acc * acc);
        }
        configure();
        reset();
    }

    void reset() noexcept override
    {
        for (auto& r : inRing) std::fill (r.begin(), r.end(), 0.0f);
        for (auto& r : outRing) std::fill (r.begin(), r.end(), 0.0f);
        std::fill (usedF.begin(), usedF.end(), 0.0f);
        std::fill (ctl.begin(), ctl.end(), ShiftFrame{});
        pushed = 0;
        frameCentre = -cfg.half;
        lastCentre = 0;
        stage = 0;
        clearTracking();
    }

    void setVoiceType (VoiceType v) noexcept override { if (v != voice) { voice = v; reconfigure(); } }
    void setQuality (QualityMode q) noexcept override { if (q != quality) { quality = q; reconfigure(); } }
    void setControlLag (int samples) noexcept override { controlLag = std::clamp (samples, 0, ringSize > 0 ? ringSize / 4 : 1 << 14); }

    void process (const float* const* in, float* const* out, int numChannels, int numSamples, const ShiftFrame* frames) noexcept override
    {
        const int nch = std::min (numChannels, channels);
        const auto mask = (std::int64_t) ringSize - 1;
        int done = 0;
        while (done < numSamples)
        {
            const std::int64_t due = stageTime();
            const int seg = (int) std::min<std::int64_t> (numSamples - done, std::max<std::int64_t> (1, due + 1 - pushed));
            for (int c = 0; c < channels; ++c)
            {
                float* ring = inRing[(size_t) c].data();
                const float* src = nch > 0 ? in[std::min (c, nch - 1)] + done : nullptr;
                for (int i = 0; i < seg; ++i)
                {
                    float v = src != nullptr ? src[i] : 0.0f;
                    if (! (std::abs (v) < 1.0e6f && std::abs (v) > 1.0e-15f)) v = 0.0f;     // NaN, Inf, absurd, denormal
                    const auto k = (size_t) ((pushed + i) & mask);
                    ring[k] = v; ring[k + (size_t) ringSize] = v;
                }
            }
            for (int i = 0; i < seg; ++i)
            {
                ShiftFrame f = frames != nullptr ? frames[done + i] : ShiftFrame{};
                if (! (f.f0Hz >= (float) kLowestHz && f.f0Hz <= (float) kHighestHz)) f.f0Hz = 0.0f;
                if (! (f.ratio > 0.0f && f.ratio < 100.0f)) f.ratio = 1.0f;
                if (! (f.formantRatio > 0.0f && f.formantRatio < 100.0f)) f.formantRatio = 1.0f;
                f.ratio = std::clamp (f.ratio, 0.25f, 4.0f);
                f.formantRatio = std::clamp (f.formantRatio, 0.25f, 4.0f);
                ctl[(size_t) ((pushed + i) & mask)] = f;
            }
            pushed += seg;
            while (stageTime() < pushed) runStage();

            for (int c = 0; c < numChannels; ++c)
            {
                if (c >= channels) { std::copy_n (out[0] + done, seg, out[c] + done); continue; }
                float* ring = outRing[(size_t) c].data();
                for (int i = 0; i < seg; ++i)
                {
                    const auto k = (size_t) ((pushed - seg + i - cfg.latency) & mask);
                    out[c][done + i] = ring[k];
                    ring[k] = 0.0f;
                }
            }
            done += seg;
        }
    }

private:
    static constexpr int kStages = 5, kHann = 4096, kCycleRes = 64, kCycleSpan = 5, kMaxReach = 128;

    // ---------------------------------------------------------------- setup
   #ifdef OVT_TUNE
    double tune (const char* name, double fallback) const
    {
        const std::string base = std::string ("OVT_") + (quality == QualityMode::lowLatency ? "LL_" : "HQ_") + name;
        if (const char* v = std::getenv ((base + "_V" + std::to_string ((int) voice)).c_str())) return std::atof (v);
        if (const char* v = std::getenv (base.c_str())) return std::atof (v);
        return fallback;
    }
   #endif
    void configure() noexcept
    {
        const auto ms = [this] (double t) { return (int) std::lround (t * 0.001 * fs); };
        const double lowest = rangeFor (voice).minHz;
        if (quality == QualityMode::lowLatency)
        {
            const bool bass = lowest < 50.0;
            cfg.hop = 2 * ms (bass ? 10.0 / 3.0 : lowest < 70.0 ? 1.5 : 4.0 / 3.0);
            cfg.half = cfg.hop * 3 / 2;
            cfg.future = cfg.half + inRead.taps / 2;
            // At 48 kHz all five stages of a frame may run on one sample: about a third of a 32-sample block at worst.
            // At 88.2 kHz and above the same work meets blocks that are two to four times shorter, so it is spread over
            // half a hop there, which costs 1.33 ms of latency.
            cfg.spread = decim >= 2 ? cfg.hop / 2 : 0;
            cfg.pastPeriods = bass ? 2.1 : 2.5; cfg.futurePeriods = 2.0;
            cfg.fitPast = bass ? 2.0 : 2.2; cfg.fitFuture = 2.0;
        }
        else
        {
            // Look-ahead of 1.25 periods of the lowest note: the frame then knows the control up to its centre for a detector
            // lag of that size. More brought nothing measurable: 1.75 periods scored 0.08 of 100 quality points higher for 3-8 ms more.
            const double fut = std::clamp (1.25 / lowest * 1000.0, 8.0, 30.0);
            cfg.hop = 2 * ms (lowest < 50.0 ? 4.0 : 8.0 / 3.0);
            cfg.half = cfg.hop * 3 / 2;
            cfg.future = ms (fut) + inRead.taps / 2;
            cfg.spread = cfg.hop / 2;
            cfg.pastPeriods = 2.0; cfg.futurePeriods = 2.0;
            cfg.fitPast = 2.0; cfg.fitFuture = 2.0;
        }
       #ifdef OVT_TUNE
        {
            const double hopMs = tune ("HOP", 1000.0 * cfg.hop / fs), hf = tune ("HALF", 1.5);
            cfg.hop = 2 * ms (0.5 * hopMs);
            cfg.half = (int) std::lround (cfg.hop * hf);
            const double futMs = tune ("FUT", quality == QualityMode::lowLatency ? -1.0 : 1000.0 * (cfg.future - inRead.taps / 2) / fs);
            cfg.future = (futMs < 0.0 ? cfg.half : ms (futMs)) + inRead.taps / 2;
            cfg.spread = (int) std::lround (cfg.hop * tune ("SPREAD", quality == QualityMode::lowLatency ? 0.0 : 0.5));
            cfg.pastPeriods = tune ("PP", cfg.pastPeriods); cfg.futurePeriods = tune ("FP", cfg.futurePeriods);
            cfg.fitPast = tune ("FITP", cfg.fitPast); cfg.fitFuture = tune ("FITF", cfg.fitFuture);
        }
       #endif
        cfg.future = std::max (cfg.future, cfg.half + inRead.taps / 2);
        cfg.latency = cfg.half + cfg.future + cfg.spread;
    }

    void clearTracking() noexcept
    {
        shiftPhase = 0.0; trim = 1.0; octave = 1.0; heldHz = 0.0; heldFrames = 0; lastVoiced = false; job = Job{}; liftNow = 0.0f;
    }

    // Latency changed while running: rebuild the pending output from plain copies so that the new time line starts without a gap.
    void reconfigure() noexcept
    {
        configure();
        if (ringSize == 0) return;
        clearTracking();
        for (auto& r : outRing) std::fill (r.begin(), r.end(), 0.0f);
        const std::int64_t firstOut = pushed - cfg.latency;
        frameCentre = firstOut - cfg.half;
        stage = 0;
        job.copy = true;
        while (frameCentre + cfg.future + cfg.spread < pushed)
        {
            job.centre = frameCentre;
            overlapCopy();
            frameCentre += cfg.hop;
        }
        // positions before the first output are never read, clear what the copies left there
        for (auto& r : outRing)
            for (int i = 1; i <= 2 * cfg.half + cfg.hop; ++i) r[(size_t) ((firstOut - i) & (ringSize - 1))] = 0.0f;
    }

    std::int64_t stageTime() const noexcept { return frameCentre + cfg.future + (std::int64_t) cfg.spread * stage / (kStages - 1); }

    void runStage() noexcept
    {
        switch (stage)
        {
            case 0: job = Job{}; job.centre = frameCentre; analyse(); break;
            case 1: if (! job.copy) fitAndTransform(); break;
            case 2: if (! job.copy) moveLobes(); break;
            case 3: if (! job.copy) inverse(); break;
            default: if (job.copy) overlapCopy(); else overlapShifted(); break;
        }
        if (++stage == kStages) { stage = 0; frameCentre += cfg.hop; }
    }

    // ---------------------------------------------------------------- helpers
    const ShiftFrame& control (std::int64_t pos) const noexcept
    {
        const std::int64_t lo = std::max<std::int64_t> (0, job.newest - ringSize + 1), hi = std::max (lo, job.newest);   // newest < 0 before any audio
        const std::int64_t i = std::clamp<std::int64_t> (pos + controlLag, lo, hi);
        return ctl[(size_t) (i & (ringSize - 1))];
    }
    const float* input (int ch, std::int64_t pos) const noexcept
    {
        // contiguous access from pos - ringSize/4 to pos + ringSize/4 thanks to the mirrored ring
        auto k = (pos & (ringSize - 1));
        if (k < ringSize / 2) k += ringSize;
        return inRing[(size_t) ch].data() + k;
    }
    float hann (float x) const noexcept      // half Hann, 1 at 0, 0 at |x| >= 1
    {
        x = std::abs (x) * (float) kHann;
        if (x >= (float) kHann) return 0.0f;
        const int i = (int) x;
        const float a = x - (float) i;
        return hannTable[(size_t) i] + a * (hannTable[(size_t) i + 1] - hannTable[(size_t) i]);
    }
    static std::complex<float> unitVector (float a) noexcept     // exp (i a), error below 1e-4
    {
        const float t = a * 0.15915494f, x = 6.2831853f * (t - std::floor (t + 0.5f)) * 0.25f, z = x * x;
        const float s = x * (1.0f - z * (0.16666667f - z * (0.0083333333f - z * 0.0001984127f))), c = 1.0f - z * (0.5f - z * (0.041666667f - z * 0.0013888889f));
        const std::complex<float> u { c * c - s * s, 2.0f * s * c };
        return { u.real() * u.real() - u.imag() * u.imag(), 2.0f * u.real() * u.imag() };
    }
    static double partition (double x) noexcept  // lobe weight at x harmonic spacings from its centre; copies at integers sum to one
    {
        constexpr double t = 0.17;
        x = std::abs (x);
        if (x <= 0.5 - t) return 1.0;
        if (x >= 0.5 + t) return 0.0;
        return 0.5 - 0.5 * std::sin (kPi * (x - 0.5) / (2.0 * t));
    }

    struct Job
    {
        std::int64_t centre = 0, newest = 0;
        bool copy = true, hasFit = false, pass = false;
        double hz = 0, ratio = 1, formant = 1, phase = 0;
        int P = 0, q = 0, M = 0, jLo = 0, jHi = 0, winPast = 0, winFuture = 0, origin = 0, validLo = 0, validHi = 0, top = 0, table = 0;
    };

    double freqAt (std::int64_t pos, bool hold) const noexcept
    {
        if (hold) return heldHz;
        return (double) control (pos).f0Hz * octave * trim;
    }

    // Resamples the neighbourhood of the frame centre to exactly P samples per period of the given track. False if out of range.
    bool warp (bool hold) noexcept
    {
        const double hz = freqAt (job.centre, hold);
        if (! (hz >= kLowestHz * 0.99 && hz <= kHighestHz * 1.05)) return false;
        const int P = bank->smoothUp[(size_t) std::max (24, (int) std::ceil (baseRate / hz * 1.002))];
        if (P > maxPeriod) return false;
        job.hz = hz; job.P = P;
        const double period = fs / hz, invFs = 1.0 / fs;
        const int off = ringSize / 2;
        double* cum = cumIn.data() + off;
        cum[0] = 0.0;

        const int half = inRead.taps / 2;
        const int nf = std::min (cfg.future - half, std::max (cfg.half, (int) (cfg.futurePeriods * period)) + 2);
        const double lo = hz * 0.45, hi = hz * 2.2;
        int brkF = 1 << 28, brkP = -(1 << 28);
        double f = hz;
        bool frozen = false;
        for (int t = 1; t <= nf; ++t)
        {
            double fn = f;
            if (! frozen)
            {
                fn = freqAt (job.centre + t, hold);
                if (fn < lo || fn > hi || std::abs (fn - f) > 0.08 * f) { frozen = true; brkF = t; fn = f; }
            }
            cum[t] = cum[t - 1] + 0.5 * (f + fn) * invFs;
            f = fn;
        }
        const double backCycles = std::max (cfg.pastPeriods, (cfg.half + 2) / period) + 4.0 / P;
        const int limit = ringSize / 4 - 2 * half;
        f = hz; frozen = false;
        int nb = 0;
        // The overlap-add reads the table over the whole output window, however many cycles a falling glide packs into it.
        while ((cum[-nb] > -backCycles || nb < cfg.half) && nb < limit)
        {
            double fn = f;
            const int t = nb + 1;
            if (! frozen)
            {
                const std::int64_t pos = job.centre - t;
                fn = pos <= lastCentre ? (double) usedF[(size_t) (pos & (ringSize - 1))] : freqAt (pos, hold);
                if (fn < lo || fn > hi || std::abs (fn - f) > 0.08 * f) { frozen = true; brkP = -t; fn = f; }
            }
            cum[-t] = cum[-nb] - 0.5 * (f + fn) * invFs;
            f = fn; nb = t;
        }

        const int jLo = -std::min ((int) (backCycles * P), (int) (-cum[-nb] * P) - 1);
        const int jHi = (int) (cum[nf] * P);
        job.jLo = jLo; job.jHi = jHi;
        job.validHi = brkF <= nf ? std::min (jHi, (int) (cum[brkF] * P)) : jHi;
        job.validLo = -brkP <= nb ? std::max (jLo, (int) (cum[brkP] * P)) : jLo;

        const float* src[kMaxCh];
        for (int c = 0; c < channels; ++c) src[c] = input (c, job.centre);
        int t = -nb;
        const double inv = 1.0 / P;
        for (int j = jLo; j <= jHi; ++j)
        {
            const double u = j * inv;
            while (t < nf - 1 && cum[t + 1] <= u) ++t;
            const double step = cum[t + 1] - cum[t];
            const float frac = (float) std::clamp ((u - cum[t]) / step, 0.0, 0.999999);
            const float* s[kMaxCh]; float v[kMaxCh];
            for (int c = 0; c < channels; ++c) s[c] = src[c] + t;
            inRead.read (s, channels, frac, v);
            for (int c = 0; c < channels; ++c) xw[(size_t) c][(size_t) (j - jLo)] = v[c];
        }
        return true;
    }

    // Normalised cross-correlation of the warped signal at a lag, over ~1.5 periods around the centre.
    float periodicity (int lag) const noexcept
    {
        const int span = std::max (job.P * 3 / 4, (int) (0.0015 * baseRate));
        const int b = std::min (job.jHi, span);
        const int a = std::max (job.jLo + lag, b - 2 * span);
        if (b - a < job.P / 2) return 0.0f;
        double xy = 0, xx = 1e-9, yy = 1e-9;
        for (int c = 0; c < channels; ++c)
        {
            const float* x = xw[(size_t) c].data() + (a - job.jLo);
            const float* y = x - lag;
            const int n = b - a;
            F4 sxy = F4::zero(), sxx = F4::zero(), syy = F4::zero();
            for (int i = 0; i + 4 <= n; i += 4)
            {
                const F4 p = F4::load (x + i), r = F4::load (y + i);
                sxy = sxy + p * r; sxx = sxx + p * p; syy = syy + r * r;
            }
            xy += sxy.sum(); xx += sxx.sum(); yy += syy.sum();
        }
        return (float) (xy / std::sqrt (xx * yy));
    }

    // ---------------------------------------------------------------- stage 0: pick the f0 track, warp
    void analyse() noexcept
    {
        job.newest = job.centre + cfg.future;
        const ShiftFrame c = control (job.centre);
        const double previousHz = lastVoiced ? heldHz : 0.0;
        const double maxHold = 0.06 * fs / cfg.hop;
        bool voiced = false, hold = false;

        const auto isUnity = [] (const ShiftFrame& f) { return std::abs (f.ratio - 1.0f) < 1.0e-5f && std::abs (f.formantRatio - 1.0f) < 1.0e-4f; };
        const double wrapped = shiftPhase - std::round (shiftPhase);
        const bool idle = std::abs (wrapped) < 2.0e-5 && isUnity (c)
                          && isUnity (control (job.centre - cfg.half)) && isUnity (control (job.centre + cfg.half));

        if (idle)
        {
            shiftPhase = 0.0; octave = 1.0; heldFrames = 0; liftNow = 0.0f;
            lastVoiced = c.f0Hz > 0.0f; heldHz = c.f0Hz;
            storeTrack (false);
            return;     // plain copy
        }

        float quality1 = 0.0f;
        if (c.f0Hz > 0.0f)
        {
            voiced = warp (false);
            if (voiced)
            {
                quality1 = periodicity (job.P);
                if (octave == 1.0 && quality1 < 0.85f && c.f0Hz > 2.0 * kLowestHz && periodicity (2 * job.P) > quality1 + 0.15f)
                {
                    octave = 0.5;                                       // control reads an octave too high
                    voiced = warp (false);
                    quality1 = voiced ? periodicity (job.P) : 0.0f;
                }
                else if (octave != 1.0 && periodicity (job.P / 2) > quality1 - 0.06f)
                {
                    octave = 1.0;
                    voiced = warp (false);
                    quality1 = voiced ? periodicity (job.P) : 0.0f;
                }
            }
        }
        const double leap = voiced && previousHz > 0.0 ? previousHz / job.hz : 0.0;
        const bool octaveDown = leap > 1.9 && std::abs (leap - std::round (leap)) < 0.04 * leap;   // multiples of the old period fit as well
        if (previousHz > 0.0 && (quality1 < 0.6f || octaveDown) && heldFrames < maxHold
            && (! voiced || std::abs (job.hz / previousHz - 1.0) > 0.03))
        {
            // dropout or wild value: does the previous period still explain the signal better?
            if (warp (true) && periodicity (job.P) > std::max (0.6f, quality1 + (octaveDown ? -0.05f : 0.12f))) { hold = true; voiced = true; ++heldFrames; quality1 = periodicity (job.P); }
            else if (voiced) voiced = warp (false);
        }
        if (! hold) heldFrames = 0;

        if (! voiced)
        {
            shiftPhase = 0.0; octave = 1.0; trim = 1.0; lastVoiced = false; heldHz = 0.0; liftNow = 0.0f;
            storeTrack (false);
            return;
        }

        // advance the common phase
        double adv = 0.0;
        const double invFs = 1.0 / fs;
        if (lastVoiced)
        {
            const double jump = job.hz / previousHz;
            if (std::abs (jump - 1.0) > 0.08)
            {
                // keep the pulse displacement in time; octave slips of the control are then inaudible
                const double up = std::max (jump, 1.0 / jump), n = std::round (up);
                if (std::abs (up - n) > 0.04 * n) shiftPhase -= std::round (shiftPhase);
                shiftPhase *= jump;
            }
            for (int t = 1 - cfg.hop; t <= 0; ++t)
            {
                const double f = freqAt (job.centre + t, hold);
                adv += ((double) control (job.centre + t).ratio - 1.0) * (f > 0.0 && std::abs (f / job.hz - 1.0) < 0.08 ? f : job.hz) * invFs;
            }
        }
        else shiftPhase = 0.0;
        shiftPhase += adv;
        if (std::abs (c.ratio - 1.0f) < 2.0e-4f)
        {
            // practically in tune: slide back to the undisturbed signal, slower than 1.4 cents
            const double w = shiftPhase - std::round (shiftPhase), m = 0.0008 * job.hz * cfg.hop * invFs;
            shiftPhase = std::abs (w) <= m ? 0.0 : w - std::copysign (m, w);
        }

        storeTrack (hold);
        if (! hold && quality1 > 0.8f)
        {
            // fine trim of the control f0 towards the period really found
            const float l = periodicity (job.P - 2), r = periodicity (job.P + 2);
            const float den = l - 2.0f * quality1 + r;
            if (den < -1.0e-6f)
            {
                const double e = std::clamp (0.5 * (double) (l - r) / den, -1.0, 1.0) * 2.0 / job.P;
                trim = std::clamp (trim * (1.0 - 0.25 * e), 0.97, 1.03);
            }
        }
        lastVoiced = true;
        heldHz = job.hz;
        job.copy = false;
        job.phase = shiftPhase - std::round (shiftPhase);
        job.ratio = std::abs (c.ratio - 1.0f) < 1.0e-6f ? 1.0 : (double) c.ratio;
        job.formant = c.formantRatio;
    }

    void storeTrack (bool hold) noexcept
    {
        for (int t = 1 - cfg.hop; t <= 0; ++t)
        {
            const double f = freqAt (job.centre + t, hold);
            usedF[(size_t) ((job.centre + t) & (ringSize - 1))] = (float) f;
        }
        lastCentre = job.centre;
    }

    // ---------------------------------------------------------------- stage 1: periodic fit, residual spectrum
    void fitAndTransform() noexcept
    {
        const int P = job.P;
        const double scale = P * job.hz / fs;                     // warped samples per input sample at the centre
        const int halfW = (int) std::ceil (cfg.half * scale);
        job.winPast = std::min (-job.jLo, std::max (halfW, (int) (cfg.pastPeriods * P)));
        job.winFuture = std::min (job.jHi, std::max (halfW, (int) (cfg.futurePeriods * P)));
        job.winFuture = std::max (1, job.winFuture); job.winPast = std::max (1, job.winPast);
        const int fitPast = std::min (-job.validLo, std::max (halfW, (int) (cfg.fitPast * P)));
        const int fitFuture = std::min (job.validHi, std::max (halfW, (int) (cfg.fitFuture * P)));

        // period fit
        for (auto* v : { &fitSum, &cyRe, &cyIm }) std::fill_n (v->begin(), P, 0.0f);
        const float* xl = xw[0].data() - job.jLo;
        const float* xr = xw[(size_t) channels - 1].data() - job.jLo;
        const bool stereo = channels > 1;
        job.hasFit = fitPast + fitFuture >= P;
        if (job.hasFit)
        {
            const float ip = 1.0f / (float) (fitPast + 1), iff = 1.0f / (float) (fitFuture + 1);
            int i = ((-fitPast % P) + P) % P;
            for (int j = -fitPast; j <= fitFuture; ++j)
            {
                const float w = hann ((float) j * (j < 0 ? ip : iff));
                fitSum[(size_t) i] += w;
                cyRe[(size_t) i] += w * xl[j];
                if (stereo) cyIm[(size_t) i] += w * xr[j];
                if (++i == P) i = 0;
            }
            for (int k = 0; k < P; ++k)
            {
                const float g = 1.0f / (fitSum[(size_t) k] + 0.01f);
                cyRe[(size_t) k] *= g; cyIm[(size_t) k] *= g;
            }
        }

        // residual, windowed, support centred on index 0
        int q = 5;
        while (q * P * 10 < 15 * (job.winPast + job.winFuture) || (P & 1 && q & 1)) { ++q; while (! FftPlan::isSmooth (q)) ++q; }
        if (q * P > bank->maxSize) q = bank->maxSize / P;
        while (! FftPlan::isSmooth (q)) --q;
        job.q = q; job.M = q * P;
        job.origin = (job.winFuture - job.winPast) / 2;
        std::fill_n (spRe.begin(), job.M, 0.0f);
        std::fill_n (spIm.begin(), job.M, 0.0f);
        {
            const float ip = 1.0f / (float) job.winPast, iff = 1.0f / (float) job.winFuture;
            int i = ((-job.winPast % P) + P) % P;
            int d = -job.winPast - job.origin; if (d < 0) d += job.M;
            for (int j = -job.winPast; j <= job.winFuture; ++j)
            {
                const float w = hann ((float) j * (j < 0 ? ip : iff));
                wa[(size_t) (j + job.winPast)] = w;
                spRe[(size_t) d] = w * (xl[j] - cyRe[(size_t) i]);
                if (stereo) spIm[(size_t) d] = w * (xr[j] - cyIm[(size_t) i]);
                if (++i == P) i = 0;
                if (++d == job.M) d = 0;
            }
        }
        bank->plan (job.M).forward (spRe.data(), spIm.data(), tmpRe.data(), tmpIm.data());
    }

    float envelopeAt (const std::vector<float>& e, double x) const noexcept
    {
        x = std::clamp (x, 1.0, (double) job.top);
        const int i = std::min (job.top - 1, (int) x);
        if (i < 1) return e[1];
        const float a = (float) (x - i);
        const float y1 = e[(size_t) i], y2 = e[(size_t) i + 1];
        const float y0 = i > 1 ? e[(size_t) i - 1] : y1, y3 = i + 2 <= job.top ? e[(size_t) i + 2] : y2;
        const float c1 = 0.5f * (y2 - y0), c2 = y0 - 2.5f * y1 + 2.0f * y2 - 0.5f * y3, c3 = 0.5f * (y3 - y0) + 1.5f * (y1 - y2);
        return y1 + a * (c1 + a * (c2 + a * c3));
    }

    // ---------------------------------------------------------------- stage 2: envelope, lobes
    void moveLobes() noexcept
    {
        const int P = job.P, q = job.q, M = job.M;
        const double r = job.ratio, rf = r / job.formant;
        bank->plan (P).forward (cyRe.data(), cyIm.data(), tmpRe.data(), tmpIm.data());
        const float ip = 1.0f / (float) P;
        for (int k = 0; k < P; ++k) { cyRe[(size_t) k] *= ip; cyIm[(size_t) k] *= ip; }

        const double nyquist = 0.5 * baseRate / job.hz;                      // in harmonics
        const int maxK = std::min ((P - 1) / 2, (int) (nyquist * 0.995));
        job.top = std::max (2, std::min (maxK, (int) (nyquist * 0.93)));
        const int top = job.top;

        // partition weights on the bin grid
        const int reach = std::min (q - 1, (int) std::floor (q * 0.67));
        float part[2 * kMaxReach + 8] = {};
        const int rr = std::min (reach, kMaxReach);
        for (int b = -rr; b <= rr; ++b) part[b + rr] = (float) partition ((double) b / q);

        for (int k = 0; k <= maxK; ++k) { gainRe[(size_t) k] = 1.0f; gainIm[(size_t) k] = 0.0f; gainN[(size_t) k] = 1.0f; }
        if (std::abs (rf - 1.0) > 1.0e-5 && top >= 2)
        {
            double w2 = 0.0;
            for (int j = 0; j <= job.winPast + job.winFuture; ++j) w2 += (double) wa[(size_t) j] * wa[(size_t) j];
            const float norm = (float) (1.0 / (w2 * M));
            for (int k = 1; k <= top; ++k)
            {
                float e = 0.0f;
                for (int b = k * q - q / 2; b < k * q - q / 2 + q; ++b)
                {
                    const auto m = (size_t) b, n = (size_t) (M - b);
                    e += spRe[m] * spRe[m] + spIm[m] * spIm[m] + spRe[n] * spRe[n] + spIm[n] * spIm[n];
                }
                const auto a = (size_t) k, n = (size_t) (P - k);
                const float h = cyRe[a] * cyRe[a] + cyIm[a] * cyIm[a] + cyRe[n] * cyRe[n] + cyIm[n] * cyIm[n];
                logE[a] = 0.5f * fastLog (h + e * norm + 1.0e-14f);
                theta[a] = e * norm;
            }
            fillEmptyHarmonics();
            // the residual keeps its own, smooth envelope: breath stays at the level it had at that frequency
            for (int k = 1; k <= top; ++k)
            {
                float e = 0.0f, w = 0.0f;
                for (int d = -2; d <= 2; ++d)
                    if (k + d >= 1 && k + d <= top) { const float a = (float) (3 - std::abs (d)); e += a * theta[(size_t) (k + d)]; w += a; }
                logN[(size_t) k] = 0.5f * fastLog (e / w + 1.0e-14f);
            }
            minimumPhase();
            const float level = (float) std::sqrt (rf);       // same power with more or fewer harmonics
            const float lift = loudnessLift (rf);             // for the harmonics only: breath is not raised
            for (int k = 1; k <= maxK; ++k)
            {
                const double x = k * rf;
                const float g = level * lift * fastExp (std::clamp (envelopeAt (logE, x) - envelopeAt (logE, k), -9.0f, 4.6f));
                const float th = usePhase ? envelopeAt (theta, x) - envelopeAt (theta, k) : 0.0f;
                const float gn = level * fastExp (std::clamp (envelopeAt (logN, x) - envelopeAt (logN, k), -9.0f, 4.6f));
                gainN[(size_t) k] = gn / g;
                const std::complex<float> u = unitVector (th);
                gainRe[(size_t) k] = g * u.real();
                gainIm[(size_t) k] = g * u.imag();
            }
        }

        else liftNow = 0.0f;

        // lobes of the residual
        std::fill_n (outRe.begin(), M, 0.0f);
        std::fill_n (outIm.begin(), M, 0.0f);
        const auto wrapBin = [M] (int b) { return (size_t) (b < 0 ? b + M : b >= M ? b - M : b); };
        for (int b = -rr; b <= rr; ++b)
        {
            outRe[wrapBin (b)] += part[b + rr] * spRe[wrapBin (b)];
            outIm[wrapBin (b)] += part[b + rr] * spIm[wrapBin (b)];
        }
        const double limit = nyquist * 0.97;
        const double passFrom = r < 0.9999 ? std::max (1.0, top * r - 1.0) : (double) top;
        const double offs = job.phase + (r - 1.0) * job.origin / P;
        const std::complex<double> turn = std::polar (1.0, 2.0 * kPi * (offs - std::floor (offs)));
        std::complex<double> rot = 1.0;
        const int width = 2 * rr + 1, width4 = (width + 3) & ~3;
        constexpr int room = 2 * kMaxReach + 8 + kLobeTaps;
        float srcA[room] = {}, srcB[room] = {}, srcC[room] = {}, srcD[room] = {}, acR[room], acI[room], bcR[room], bcI[room];
        for (int k = 1; k <= maxK; ++k)
        {
            // fade near the band edge; beyond it the untouched original fills up
            rot = { rot.real() * turn.real() - rot.imag() * turn.imag(), rot.real() * turn.imag() + rot.imag() * turn.real() };
            float edge = (float) std::clamp (std::min ((limit - k * r) * 0.5 + 1.0, r < 0.9999 ? (double) (top + 1 - k) : 1.0e9), 0.0, 1.0);
            if (r > 0.9999 && r < 1.0001) edge = 1.0f;
            gainRe[(size_t) k] *= edge; gainIm[(size_t) k] *= edge;
            if (edge <= 0.0f) continue;
                        const float cr = gainN[(size_t) k] * (float) rot.real(), ci = gainN[(size_t) k] * (float) rot.imag();
            const float gr = gainRe[(size_t) k] * cr - gainIm[(size_t) k] * ci, gi = gainRe[(size_t) k] * ci + gainIm[(size_t) k] * cr;
            const double sh = k * (r - 1.0) * q;
            const int si = (int) std::floor (sh);
            const float fr = (float) (sh - si) * (float) kLobePhases;
            const int ph = std::min (kLobePhases - 1, (int) fr);
            const float fa = fr - (float) ph;
            float kern[kLobeTaps];
            for (int i = 0; i < kLobeTaps; ++i)
            {
                const float a = lobeKernel[(size_t) (ph * kLobeTaps + i)], b = lobeKernel[(size_t) ((ph + 1) * kLobeTaps + i)];
                kern[i] = a + fa * (b - a);
            }
            const int c0 = k * q - rr;            // always inside (0, M): rr < q and k <= maxK < P / 2
            const float *pr = spRe.data() + c0, *pi = spIm.data() + c0, *nr = spRe.data() + M - c0, *ni = spIm.data() + M - c0;
            for (int b = 0; b < width; ++b)
            {
                const float w = part[b], ar = pr[b], ai = pi[b], br = nr[-b], bi = ni[-b];      // bin and its mirror image
                srcA[b] = w * (ar * gr - ai * gi); srcB[b] = w * (ar * gi + ai * gr);
                srcC[b] = w * (br * gr + bi * gi); srcD[b] = w * (bi * gr - br * gi);
            }
            std::fill_n (acR, width4 + kLobeTaps, 0.0f); std::fill_n (acI, width4 + kLobeTaps, 0.0f);
            std::fill_n (bcR, width4 + kLobeTaps, 0.0f); std::fill_n (bcI, width4 + kLobeTaps, 0.0f);
            for (int i = 0; i < kLobeTaps; ++i)
            {
                const F4 w = F4::all (kern[i]);
                const auto add = [&w] (float* d, const float* x) { (F4::load (d) + w * F4::load (x)).store (d); };
                for (int b = 0; b < width4; b += 4)
                {
                    add (acR + i + b, srcA + b); add (acI + i + b, srcB + b);
                    add (bcR + i + b, srcC + b); add (bcI + i + b, srcD + b);
                }
            }
            const int base = k * q - rr + si - kLobeTaps / 2 + 1;
            if (const int len = 2 * rr + kLobeTaps; base > 0 && base + len < M)
            {
                float *pa = outRe.data() + base, *pb = outIm.data() + base, *pc = outRe.data() + M - base, *pd = outIm.data() + M - base;
                for (int i = 0; i < len; ++i) { pa[i] += acR[i]; pb[i] += acI[i]; pc[-i] += bcR[i]; pd[-i] += bcI[i]; }
            }
            else for (int i = 0; i < len; ++i)
            {
                const auto m = wrapBin (base + i), n = wrapBin (-(base + i));
                outRe[m] += acR[i]; outIm[m] += acI[i];
                outRe[n] += bcR[i]; outIm[n] += bcI[i];
            }
        }
        // untouched top band (only audible for downward shifts)
        job.pass = r < 0.9999;
        std::fill_n (hiRe.begin(), P, 0.0f); std::fill_n (hiIm.begin(), P, 0.0f);
        if (job.pass || r > 0.9999)
        {
            const double from = job.pass ? passFrom : (double) maxK + 0.5;
            const int b0 = std::max (rr + 1, (int) (from * q));
            for (int b = b0; b <= M / 2; ++b)
            {
                float w;
                if (job.pass) w = (float) std::clamp ((double) b / q - from, 0.0, 1.0);
                else w = r < 1.0001 ? (float) (1.0 - partitionBelow (b, maxK)) : 0.0f;
                if (w == 0.0f) continue;
                const auto m = (size_t) b, n = wrapBin (-b);
                outRe[m] += w * spRe[m]; outIm[m] += w * spIm[m];
                if (n != m) { outRe[n] += w * spRe[n]; outIm[n] += w * spIm[n]; }
            }
            if (job.pass)
                for (int k = std::max (1, (int) from); k <= maxK; ++k)
                {
                    const float w = (float) std::clamp (k - from, 0.0, 1.0);
                    const auto a = (size_t) k, n = (size_t) (P - k);
                    hiRe[a] = w * cyRe[a]; hiIm[a] = w * cyIm[a]; hiRe[n] = w * cyRe[n]; hiIm[n] = w * cyIm[n];
                }
        }
        for (int k = 1; k <= maxK; ++k)
        {
            const auto a = (size_t) k, n = (size_t) (P - k);
            const float gr = gainRe[a], gi = gainIm[a];
            const float ar = cyRe[a] * gr - cyIm[a] * gi, ai = cyRe[a] * gi + cyIm[a] * gr;
            const float br = cyRe[n] * gr + cyIm[n] * gi, bi = cyIm[n] * gr - cyRe[n] * gi;
            cyRe[a] = ar; cyIm[a] = ai; cyRe[n] = br; cyIm[n] = bi;
        }
        for (int k = maxK + 1; k < P - maxK; ++k) if (r > 1.0001 || job.pass) { cyRe[(size_t) k] = 0.0f; cyIm[(size_t) k] = 0.0f; }
    }

    double partitionBelow (int b, int maxK) const noexcept     // share of bin b already taken by lobes 0..maxK
    {
        const double x = (double) b / job.q - maxK;
        return x <= 0.0 ? 1.0 : partition (x);
    }

    // A high note moved far up has its few harmonics beyond the formants that carried it and gets up to 13 dB softer. That is what a
    // rigid vocal tract does; a singer makes up for it. So give back the loudness that is lost, never more. Nothing up to
    // two semitones, all of it from five on.
    float loudnessLift (double rf) noexcept
    {
        const float st = 12.0f * (float) std::log2 (job.ratio), x = std::clamp ((st - 2.0f) / 3.0f, 0.0f, 1.0f);
        float wanted = 0.0f;
        if (x > 0.0f && rf > 1.0)
        {
            float before = 1.0e-20f, after = 1.0e-20f;
            const auto loudness = [this] (double k, float amplitude) noexcept            // the ear prefers the highs a little
            {
                const auto f = (float) (k * job.hz * (1.0 / 1500.0)), f2 = f * f;
                return amplitude * amplitude * (1.0f + 1.5f * f2 / (1.0f + f2));
            };
            for (int k = 1; k <= job.top && k * job.hz < 6000.0; ++k)
            {
                before += loudness (k, fastExp (logE[(size_t) k]));
                after  += (float) rf * loudness (k * job.ratio, fastExp (envelopeAt (logE, k * rf)));
            }
            wanted = x * x * (3.0f - 2.0f * x) * std::clamp (0.5f * fastLog (before / after), 0.0f, 1.4f);
        }
        const float step = (float) (1.0 - std::exp (-cfg.hop / (0.010 * fs)));
        liftNow += step * (wanted - liftNow);
        if (liftNow < 1.0e-4f) liftNow = 0.0f;
        return liftNow > 0.0f ? fastExp (liftNow) : 1.0f;
    }

    // f0 given an octave too low: every other harmonic is missing and must not be taken for valleys of the envelope.
    void fillEmptyHarmonics() noexcept
    {
        int low = 0, all = 0;
        for (int k = 3; k + 1 <= job.top && k < 24; k += 2)
        {
            const auto i = (size_t) k;
            ++all;
            if (logE[i] < std::min (logE[i - 1], logE[i + 1]) - 1.4f) ++low;
        }
        if (all < 4 || low * 10 < all * 9) return;
        for (int k = 1; k + 1 <= job.top; k += 2)
        {
            const auto i = (size_t) k;
            logE[i] = k == 1 ? logE[2] : 0.5f * (logE[i - 1] + logE[i + 1]);
        }
    }

    // Minimum phase belonging to logE (homomorphic, on the harmonic grid).
    void minimumPhase() noexcept
    {
        if (! usePhase) return;
        const int P = job.P;
        for (int k = 0; k < P; ++k)
        {
            const int h = std::clamp (std::min (k, P - k), 1, job.top);
            ctRe[(size_t) k] = logE[(size_t) h];
            ctIm[(size_t) k] = 0.0f;
        }
        const auto& plan = bank->plan (P);
        plan.forward (ctRe.data(), ctIm.data(), tmpRe.data(), tmpIm.data());
        const float n = 1.0f / (float) P;
        for (int k = 0; k < P; ++k)
        {
            const float w = k == 0 || 2 * k == P ? n : 2 * k < P ? 2.0f * n : 0.0f;
            ctRe[(size_t) k] *= w; ctIm[(size_t) k] = 0.0f;
        }
        plan.forward (ctRe.data(), ctIm.data(), tmpRe.data(), tmpIm.data());
        for (int k = 0; k <= job.top; ++k) theta[(size_t) k] = ctIm[(size_t) k];
    }

    // ---------------------------------------------------------------- stage 3: back to time
    void inverse() noexcept
    {
        bank->plan (job.M).forward (outIm.data(), outRe.data(), tmpIm.data(), tmpRe.data());
        const float n = 1.0f / (float) job.M;
        for (int i = 0; i < job.M; ++i) { outRe[(size_t) i] *= n; outIm[(size_t) i] *= n; }

        job.table = 2 * job.P;
        makeTable (cyRe, cyIm, tabRe, tabIm);
        if (job.pass) makeTable (hiRe, hiIm, passRe, passIm);
    }

    void makeTable (const std::vector<float>& re, const std::vector<float>& im, std::vector<float>& tr, std::vector<float>& ti) noexcept
    {
        const int P = job.P, T = job.table, half = P / 2;
        float *r = tr.data() + kTaps, *i = ti.data() + kTaps;
        std::fill_n (r, T, 0.0f); std::fill_n (i, T, 0.0f);
        for (int k = 0; k < P; ++k)
        {
            const int d = k <= half ? k : k + P;
            r[d] = re[(size_t) k]; i[d] = im[(size_t) k];
        }
        if ((P & 1) == 0) { r[half] *= 0.5f; i[half] *= 0.5f; r[T - half] = r[half]; i[T - half] = i[half]; }
        bank->plan (T).forward (i, r, tmpIm.data(), tmpRe.data());
        for (int k = 0; k < kTaps; ++k)
        {
            r[k - kTaps] = r[k - kTaps + T]; i[k - kTaps] = i[k - kTaps + T];
            r[T + k] = r[k]; i[T + k] = i[k];
        }
    }

    // ---------------------------------------------------------------- stage 4: overlap-add
    void overlapCopy() noexcept
    {
        const int S = cfg.half;
        const float norm = (float) cfg.hop / (float) S, is = 1.0f / (float) S;
        for (int c = 0; c < channels; ++c)
        {
            const float* x = input (c, job.centre);
            float* o = outRing[(size_t) c].data();
            for (int t = 1 - S; t < S; ++t)
                o[(size_t) ((job.centre + t) & (ringSize - 1))] += norm * hann ((float) t * is) * x[t];
        }
    }

    void overlapShifted() noexcept
    {
        const int S = cfg.half, P = job.P, M = job.M, T = job.table;
        const float norm = (float) cfg.hop / (float) S, is = 1.0f / (float) S;
        const double* cum = cumIn.data() + ringSize / 2;
        const double rc = job.ratio, invRc = 1.0 / rc, warpStep = P * job.hz / fs;
        // linear copy of the part of the residual frame that is needed
        const int lo = -(int) (S * 2.2 * job.hz * P / fs) - kTaps, hi = -lo;
        {
            int d = ((lo - job.origin) % M + M) % M;
            for (int j = lo; j <= hi; ++j)
            {
                tmpRe[(size_t) (j - lo)] = outRe[(size_t) d]; tmpIm[(size_t) (j - lo)] = outIm[(size_t) d];
                if (++d == M) d = 0;
            }
        }
        const float* resid[2] = { tmpRe.data() - lo, tmpIm.data() - lo };
        const float* table[2] = { tabRe.data() + kTaps, tabIm.data() + kTaps };
        const float* passT[2] = { passRe.data() + kTaps, passIm.data() + kTaps };

        // compensation of the residual's level, smooth: every 8th sample is enough
        for (int k = 0; k <= S / 4 + 1; ++k) levels[(size_t) k] = 1.0f / std::max (residualLevel ((8 * k - S) * warpStep), 1.0e-3f);

        for (int dir = -1; dir <= 1; dir += 2)
        {
            double cyc = 0.0;                       // output cycles relative to the centre
            double rPrev = (double) control (job.centre).ratio;
            for (int t = dir < 0 ? -1 : 0; t > -S && t < S; t += dir)
            {
                if (t != 0)
                {
                    const double rNow = (double) control (job.centre + t).ratio;
                    cyc += 0.5 * (rPrev + rNow) * (cum[t] - cum[t - dir]);
                    rPrev = rNow;
                }
                float h[2] = {}, e[2] = {};
                {
                    const double x = job.phase + cyc, pos = (x - std::floor (x)) * T;
                    const int i = std::min (T - 1, (int) pos);
                    const float* s[2] = { table[0] + i, table[1] + i };
                    outRead.read (s, channels, (float) (pos - i), h);
                }
                if (job.pass)
                {
                    const double pos = (cum[t] - std::floor (cum[t])) * T;
                    const int i = std::min (T - 1, (int) pos);
                    const float* s[2] = { passT[0] + i, passT[1] + i };
                    float v[2];
                    outRead.read (s, channels, (float) (pos - i), v);
                    for (int c = 0; c < channels; ++c) h[c] += v[c];
                }
                const double j = std::clamp (cyc * invRc * P, (double) (lo + kTaps), (double) (hi - kTaps));
                const int ji = (int) std::floor (j);
                {
                    const float* s[2] = { resid[0] + ji, resid[1] + ji };
                    outRead.read (s, channels, (float) (j - ji), e);
                }
                const float w = norm * hann ((float) t * is);
                const int knot = (t + S) >> 3;
                const float g = levels[(size_t) knot] + (float) ((t + S) & 7) * 0.125f * (levels[(size_t) knot + 1] - levels[(size_t) knot]);
                const auto d = (size_t) ((job.centre + t) & (ringSize - 1));
                for (int c = 0; c < channels; ++c) outRing[(size_t) c][d] += w * (h[c] + g * e[c]);
            }
        }
    }

    // Expected level of the shifted residual frame at warped position j: the lobe rotation mixes cycles of the window.
    float residualLevel (double j) const noexcept
    {
        const double inv = 1.0 / job.P;
        const double d0 = job.phase + (job.ratio - 1.0) * j * inv;                   // in periods
        const double c = d0 - std::round (d0);
        float acc = 0.0f;
        for (int m = -(kCycleSpan - 1); m < kCycleSpan; ++m)
        {
            const double d = c + m;
            const int i = (int) std::lround (j + d * job.P) + job.winPast;
            if (i < 0 || i > job.winPast + job.winFuture) continue;
            const float w = wa[(size_t) i];
            acc += w * w * cycleGain[(size_t) (std::abs (d) * kCycleRes + 0.5)];
        }
        return std::sqrt (acc);
    }

    // ---------------------------------------------------------------- state
    double fs = 48000.0, baseRate = 48000.0;
    int channels = 1, decim = 1, ringSize = 0, maxPeriod = 0, controlLag = 0;
    VoiceType voice = VoiceType::altoTenor;
    QualityMode quality = QualityMode::highQuality;
    Config cfg;
    bool usePhase = true;
    std::shared_ptr<const FftBank> bank;
    Interpolator inRead, outRead;

    std::int64_t pushed = 0, frameCentre = 0, lastCentre = 0;
    int stage = 0;
    double shiftPhase = 0.0;     // cycles of the fundamental, output minus input
    double trim = 1.0, octave = 1.0, heldHz = 0.0;
    int heldFrames = 0;
    bool lastVoiced = false;
    float liftNow = 0.0f;        // see loudnessLift, natural logarithm
    Job job;

    std::array<std::vector<float>, kMaxCh> inRing, outRing, xw;
    std::vector<float> usedF, wa, fitSum, spRe, spIm, outRe, outIm, tmpRe, tmpIm;
    std::vector<float> cyRe, cyIm, hiRe, hiIm, tabRe, tabIm, passRe, passIm, ctRe, ctIm, logE, logN, theta, gainRe, gainIm, gainN;
    std::vector<float> levels, hannTable, lobeKernel, cycleGain;
    std::vector<double> cumIn;
    std::vector<ShiftFrame> ctl;
};
} // namespace

std::unique_ptr<IPitchShifter> makeSpectralShifter() { return std::make_unique<SpectralShifter>(); }
} // namespace ovt
