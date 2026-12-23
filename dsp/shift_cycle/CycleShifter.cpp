#include "CycleShifter.h"
#include "CycleFormant.h"
#include "CycleMath.h"
#include <algorithm>
#include <cmath>
#include <iterator>
#include <vector>
#ifdef OVT_TUNE
 #include <cstdlib>
 #include <string>
#endif

/*  Principle
    A read head runs through a delay line at the pitch ratio. Its offset e from the nominal delay grows (ratio > 1) or
    shrinks (ratio < 1); once per |ratio - 1|^-1 periods it is moved by a whole period with a short crossfade. The place of
    the splice inside the cycle is where the two cycles differ least, the length of the jump comes from a normalised
    correlation with sub-sample resolution. Resampling moves the formants too; a minimum-phase FIR, designed every few
    milliseconds from the harmonic amplitudes, puts them where formantRatio wants them. At ratio == formantRatio the
    filter is an exact unit impulse and at ratio == 1 the head reads whole samples, so unity is a plain delay.
*/
namespace ovt
{
namespace cycle
{
constexpr int kTaps = 32, kPhases = 128, kTables = 17, kHalf = kTaps / 2;

class Interpolator
{
public:
    void prepare()
    {
        data.assign (static_cast<size_t> (kTables * (kPhases + 1) * kTaps), 0.0f);
        const double beta = 6.5, norm = bessel (beta), pi = 3.14159265358979323846;
        for (int j = 0; j < kTables; ++j)
        {
            const double cut = std::exp2 (-j / 8.0);
            for (int p = 0; p <= kPhases; ++p)
            {
                double sum = 0.0, h[kTaps];
                for (int i = 0; i < kTaps; ++i)
                {
                    const double x = (i - (kHalf - 1)) - static_cast<double> (p) / kPhases;
                    const double u = x / kHalf;
                    const double w = std::abs (u) >= 1.0 ? 0.0 : bessel (beta * std::sqrt (1.0 - u * u)) / norm;
                    h[i] = w * (std::abs (x) < 1.0e-9 ? cut : std::sin (pi * cut * x) / (pi * x));
                    sum += h[i];
                }
                for (int i = 0; i < kTaps; ++i)
                    row (j, p)[i] = static_cast<float> (h[i] / sum);
            }
        }
    }
    static int tableFor (double ratio) noexcept
    {
        if (ratio <= 1.03)
            return 0;
        return std::min (kTables - 1, std::max (1, static_cast<int> (std::ceil (8.0 * std::log2 (ratio) - 0.35))));
    }
    // weights for reading at floor + frac; the first tap sits kHalf - 1 samples before floor
    void weights (int table, float frac, float* w) const noexcept
    {
        const float x = frac * static_cast<float> (kPhases);
        const int p = std::min (kPhases - 1, static_cast<int> (x));
        const V4 t = V4::set (x - static_cast<float> (p));
        const float* a = row (table, p);
        const float* b = a + kTaps;
        for (int i = 0; i < kTaps; i += 4)
        {
            const V4 va = V4::load (a + i);
            (va + t * (V4::load (b + i) - va)).store (w + i);
        }
    }

private:
    static double bessel (double x) noexcept
    {
        double s = 1.0, t = 1.0;
        for (int k = 1; k < 40; ++k)
        {
            t *= (x / (2.0 * k)) * (x / (2.0 * k));
            s += t;
        }
        return s;
    }
    float* row (int j, int p) noexcept              { return data.data() + (j * (kPhases + 1) + p) * kTaps; }
    const float* row (int j, int p) const noexcept  { return data.data() + (j * (kPhases + 1) + p) * kTaps; }
    std::vector<float> data;
};

// Ring whose last `size` samples can be read as one contiguous block.
class MirrorRing
{
public:
    void prepare (int sizePow2)
    {
        mask = sizePow2 - 1;
        data.assign (static_cast<size_t> (2 * sizePow2), 0.0f);
    }
    void clear() noexcept                                   { std::fill (data.begin(), data.end(), 0.0f); }
    void clear (int64_t from, int64_t count) noexcept       // positions [from, from + count), count <= size
    {
        const int64_t size = mask + 1, start = from & mask, first = std::min (count, size - start);
        for (const int64_t half : { int64_t { 0 }, size })
        {
            std::fill_n (data.begin() + half + start, first, 0.0f);
            std::fill_n (data.begin() + half, count - first, 0.0f);
        }
    }
    void write (int64_t n, float x) noexcept
    {
        const auto i = static_cast<size_t> (n & mask);
        data[i] = x;
        data[i + static_cast<size_t> (mask) + 1] = x;
    }
    const float* at (int64_t n) const noexcept              { return data.data() + static_cast<size_t> (n & mask); }

private:
    int64_t mask = 0;
    std::vector<float> data;
};

class CycleShifter final : public IPitchShifter
{
public:
    explicit CycleShifter (bool liveMode = false) : live (liveMode) {}

    void prepare (double sampleRate, int, int numChannels) override
    {
        sr = std::min (384000.0, std::max (8000.0, sampleRate));
        channels = std::min (2, std::max (1, numChannels));
        const int scale = sr <= 50000.0 ? 1 : sr <= 100000.0 ? 2 : sr <= 200000.0 ? 4 : 8;
        baseFft = 2048 * scale;
        layout.decimation = 4 * scale;
        layout.lowpass = 64 * scale;
        layout.overlap = 96 * scale;
        layout.head = scale == 1 ? 384 : 256 * scale;
        layout.tail = (1536 * scale - layout.head) / layout.decimation;
        int ring = 1024;
        while (ring < static_cast<int> (0.36 * sr))
            ring *= 2;
        ringSize = ring;
        for (int c = 0; c < 2; ++c)
        {
            hist[c].prepare (ring);
            emph[c].prepare (ring);
            mid[c].prepare (2048 * scale);
        }
        control.assign (static_cast<size_t> (ring), {});
        for (int i = 0; i < 3; ++i)
        {
            heads[i].assign (static_cast<size_t> (layout.head), 0.0f);
            tails[i].assign (static_cast<size_t> (layout.tail), 0.0f);
        }
        for (int c = 0; c < 2; ++c)
        {
            lowIn[c].prepare (1024);
            lowOut[c].prepare (64);
        }
        makeLowpass();
        interp.prepare();
        designer.prepare (sr, 2 * baseFft, layout);
        hop = 192 * scale;
        stride = std::max (1, static_cast<int> (std::lround (sr / 16000.0)));
        const double wc = std::tan (3.14159265358979 * 3500.0 / sr), k = 1.0 / (1.0 + 1.41421356 * wc + wc * wc);
        hb0 = static_cast<float> (k);
        ha1 = static_cast<float> (2.0 * (wc * wc - 1.0) * k);
        ha2 = static_cast<float> ((1.0 - 1.41421356 * wc + wc * wc) * k);
        const double wt = std::tan (3.14159265358979 * std::min (5000.0, 0.4 * sr) / sr);
        for (int i = 0; i < 2; ++i)                          // 4th order Butterworth in two sections
        {
            const double q = i == 0 ? 1.84775907 : 0.76536686, kt = 1.0 / (1.0 + q * wt + wt * wt);
            topB0[i] = static_cast<float> (kt);
            topA1[i] = static_cast<float> (2.0 * (wt * wt - 1.0) * kt);
            topA2[i] = static_cast<float> ((1.0 - q * wt + wt * wt) * kt);
        }
        slotLen = std::max (1, static_cast<int> (0.0005 * sr));
        trustFall = static_cast<float> (std::exp (-1.0 / (0.0005 * sr)));
        trustRise = static_cast<float> (1.0 - std::exp (-1.0 / (0.02 * sr)));
        holdFall = static_cast<float> (std::exp (-1.0 / (0.005 * sr)));
        shareStep = static_cast<float> (1.0 - std::exp (-1.0 / (0.0001 * sr)));
        headDelay = static_cast<int> (0.0014 * sr);
        gateRise = static_cast<float> (1.0 - std::exp (-1.0 / (0.002 * sr)));
        guardDecay = static_cast<float> (std::exp (-1.0 / (0.1 * sr)));
        prepared = true;
        configure (true);
        reset();
    }

    void reset() noexcept override
    {
        for (int c = 0; c < 2; ++c)
        {
            mid[c].clear (0, layout.head + layout.lowpass);
            lowIn[c].clear();
            lowOut[c].clear();
            prevIn[c] = guard[c] = 0.0f;
            hs1[c] = hs2[c] = 0.0f;
        }
        now = cleared = 0;
        clearPast();
        for (int c = 0; c < 2; ++c)
            for (int k = 0; k < 2; ++k)
                topIn[c][k] = topOut[c][k] = topPlain[c][k] = Biquad {};
        std::fill (std::begin (slots), std::end (slots), 0.0f);
        std::fill (std::begin (fullSlots), std::end (fullSlots), 0.0f);
        hissLeft = 0;
        hiss = false;
        slotPeak = slotFull = topRef = fullRef = fullHold = 0.0f;
        trust = gate = share = 1.0f;
        head = Head {};
        old = Head {};
        fadeLen = 0;
        planned = false;
        hopPos = 0;
        kindA = kindB = Fir::unit;
        curA = 0;
        curB = 1;
        blend = 0;
        mix.start (hop, false);
        cycleLen = hop;
        quick = false;
        headLag = 0;
        jobRatio = ratioA = ratioB = 1.0f;
        tailLeft = 0;
        designer.forget();
        jobActive = false;
        lastF0 = 0.0f;
        hintPeriod = 0.01 * sr;
        period = 0.0;
        unvoicedCount = 0;
        postponed = 0;
        held = 0;
        wait = 0.0;
        rate = 1.0;
        table = 0;
    }

    void setVoiceType (VoiceType v) noexcept override       { if (v != voice) { voice = v; configure (false); } }
    void setQuality (QualityMode q) noexcept override       { if (q != quality) { quality = q; configure (false); } }
    void setControlLag (int samples) noexcept override      { controlLag = std::max (0, samples); updateControlDelay(); }
    int  latencySamples() const noexcept override           { return latency; }
    const char* name() const noexcept override              { return live ? "Live" : "Cycle"; }

    void process (const float* const* in, float* const* out, int numChannels, int numSamples, const ShiftFrame* frames) noexcept override
    {
        const int nc = std::min (channels, numChannels);
        if (! prepared || nc < 1)
            return;
        for (int i = 0; i < numSamples; ++i)
        {
            float x[2] = { 0.0f, 0.0f }, y[2];
            for (int c = 0; c < nc; ++c)
                x[c] = in[c][i];
            tick (x, frames[i], y, nc);
            for (int c = 0; c < nc; ++c)
                out[c][i] = y[c];
        }
    }

private:
    struct Head { double e = 0.0; };                         // offset of the read position from the nominal delay
    enum class Fir { unit, filter };
    struct Biquad                                            // high-pass section
    {
        float z1 = 0.0f, z2 = 0.0f;
        float high (float v, float b0, float a1, float a2) noexcept
        {
            const float o = b0 * v + z1;
            z1 = -2.0f * b0 * v - a1 * o + z2;
            z2 = b0 * v - a2 * o;
            if (std::abs (z1) + std::abs (z2) < 1.0e-15f)
                z1 = z2 = 0.0f;
            return o;
        }
    };

    void configure (bool first) noexcept
    {
        const auto r = rangeFor (voice);
        const double longest = sr / static_cast<double> (r.minHz);
        const int oldLatency = latency;
        latency = static_cast<int> (std::ceil (quality == QualityMode::lowLatency ? 0.7 * longest + 0.0006 * sr
                                                                                 : 1.6 * longest + 0.0020 * sr));
        // Live: the nominal delay only has to cover the interpolator and the control hop. The read head then lives in the
        // period before the newest sample, so the content is up to one period of the sung note older than announced.
        if (live)
            latency = static_cast<int> (std::ceil (liveSeconds * sr));
        downMargin = live ? 0.1 : 0.45;
       #ifdef OVT_TUNE
        {
            const std::string base = std::string ("OVT_C_") + (quality == QualityMode::lowLatency ? "LL_" : "HQ_");
            const bool ll = quality == QualityMode::lowLatency;
            const auto get = [&] (const char* n, double d) { const char* v = std::getenv ((base + n).c_str()); return v ? std::atof (v) : d; };
            latency = static_cast<int> (std::ceil (get ("A", ll ? 0.7 : 1.6) * longest + get ("B", ll ? 0.0006 : 0.002) * sr));
            if (live) latency = static_cast<int> (std::ceil (get ("LIVE_MS", 1000.0 * liveSeconds) * 0.001 * sr));
            downMargin = get ("DOWN", downMargin);
        }
       #endif
        maxPeriod = longest * 1.35;
        minPeriod = sr / static_cast<double> (r.maxHz) * 0.7;
        eMax = latency - (kHalf + 2);
        if (prepared)
            designer.setFftSize (longest > 0.0145 * sr ? (longest > 0.029 * sr ? 2 * baseFft : baseFft) : baseFft);
        if (! first)
        {
            head.e += latency - oldLatency;                  // keep reading where we are, the splicer brings it home
            old.e += latency - oldLatency;
            planned = false;
            jobActive = false;
        }
        updateControlDelay();
        if (! first)
            clearPast();
    }
    void updateControlDelay() noexcept   { controlDelay = std::min (ringSize - 1, std::max (0, latency - controlLag)); }

    // The rings are long. After a reset only that part before position 0 is cleared which the current settings can read:
    // delay, a few of the longest periods, the analysis window. Settings that reach further back clear the rest later.
    void clearPast() noexcept
    {
        if (! prepared)
            return;
        const double reach = std::max (latency, static_cast<int> (0.05 * sr)) + 7.0 * maxPeriod + designer.fftSize() + 64.0;
        const int64_t wanted = std::min (static_cast<int64_t> (reach), ringSize - now);      // what has been written since stays
        if (wanted <= cleared)
            return;
        for (int c = 0; c < channels; ++c)
        {
            hist[c].clear (-wanted, wanted - cleared);
            emph[c].clear (-wanted, wanted - cleared);
        }
        for (int64_t n = -wanted; n < -cleared; ++n)
            control[static_cast<size_t> (n & (ringSize - 1))] = ShiftFrame {};
        cleared = wanted;
    }

    static bool finite (float v) noexcept   { return v > -1.0e6f && v < 1.0e6f; }      // false for NaN as well

    static ShiftFrame clean (const ShiftFrame& f) noexcept
    {
        ShiftFrame r;
        r.f0Hz = finite (f.f0Hz) && f.f0Hz > 1.0f ? f.f0Hz : 0.0f;
        r.ratio = finite (f.ratio) ? std::min (4.0f, std::max (0.25f, f.ratio)) : 1.0f;
        r.formantRatio = finite (f.formantRatio) ? std::min (4.0f, std::max (0.25f, f.formantRatio)) : 1.0f;
        return r;
    }

    // ---------------------------------------------------------------- similarity
    // normalised correlation of [start, start + len) with the same block `lag` samples earlier
    float similarity (int64_t start, int lag, int len, int step) const noexcept
    {
        float ab = 0.0f, aa = 1.0e-12f, bb = 1.0e-12f;
        for (int c = 0; c < channels; ++c)
        {
            const float* a = emph[c].at (start);
            const float* b = emph[c].at (start - lag);
            if (step == 1)
            {
                ab += dot (a, b, len);
                aa += dot (a, a, len);
                bb += dot (b, b, len);
            }
            else
                for (int i = 0; i < len; i += step)
                {
                    ab += a[i] * b[i];
                    aa += a[i] * a[i];
                    bb += b[i] * b[i];
                }
        }
        return ab / std::sqrt (aa * bb);
    }

    struct Match { double lag = 0.0; float score = -1.0f; };

    Match searchRange (int64_t start, int len, double lo, double hi, int lagStep, int step) const noexcept
    {
        Match m;
        const int a = std::max (4, static_cast<int> (lo)), b = std::min (static_cast<int> (hi + 1.0), ringSize / 3);
        for (int l = a; l <= b; l += lagStep)
        {
            const float s = similarity (start, l, len, step);
            if (s > m.score)
                m = { static_cast<double> (l), s };
        }
        return m;
    }

    Match refine (int64_t start, int len, double lag, int radius) const noexcept
    {
        Match m = searchRange (start, len, lag - radius, lag + radius - 1.0, 1, 1);
        const int l = static_cast<int> (m.lag);
        m.lag += vertex (similarity (start, l - 1, len, 1), m.score, similarity (start, l + 1, len, 1));
        // the parabola over whole samples is biased towards the grid: once more with interpolated samples
        const double quarter = 0.25;
        const float s1 = similarityAt (start, m.lag, len);
        m.lag += quarter * vertex (similarityAt (start, m.lag - quarter, len), s1, similarityAt (start, m.lag + quarter, len));
        m.score = std::max (m.score, s1);
        return m;
    }

    // offset of the maximum of a parabola through three equidistant values, in steps
    static double vertex (float s0, float s1, float s2) noexcept
    {
        const float den = s0 - 2.0f * s1 + s2;
        return den < -1.0e-9f ? static_cast<double> (std::min (1.0f, std::max (-1.0f, 0.5f * (s0 - s2) / den))) : 0.0;
    }

    float similarityAt (int64_t start, double lag, int len) const noexcept
    {
        const double pos = -lag, whole = std::floor (pos);
        float w[kTaps];
        interp.weights (0, static_cast<float> (pos - whole), w);
        float ab = 0.0f, aa = 1.0e-12f, bb = 1.0e-12f;
        for (int c = 0; c < channels; ++c)
        {
            const float* a = emph[c].at (start);
            const float* b = emph[c].at (start + static_cast<int64_t> (whole) - (kHalf - 1));
            for (int i = 0; i < len; ++i)
            {
                const float v = dot (b + i, w, kTaps);
                ab += a[i] * v;
                aa += a[i] * a[i];
                bb += v * v;
            }
        }
        return ab / std::sqrt (aa * bb);
    }

    // Local period near `hint`, robust against octave errors of the hint.
    Match findPeriod (int64_t start, int len, double hint, bool wantShortest) const noexcept
    {
        const int lagStep = std::max (1, std::min (stride, static_cast<int> (hint / 80.0)));
        const int step = std::max (1, std::min (stride, len / 48));
        auto around = [&] (double t) noexcept
        {
            if (t < minPeriod || t > maxPeriod)
                return Match {};
            return searchRange (start, len, t * 0.93, t * 1.07, lagStep, step);
        };
        Match best = around (hint);
        if (best.score < 0.8f)
        {
            for (const double f : { 2.0, 0.5, 3.0 })
            {
                const Match m = around (hint * f);
                if (m.score > best.score + 0.1f)
                    best = m;
            }
            if (best.score < 0.5f)
            {
                const Match m = searchRange (start, len, minPeriod, maxPeriod, std::max (1, stride / 2 + 1), stride);
                if (m.score > best.score + 0.15f)
                    best = m;
            }
        }
        if (wantShortest && best.score > 0.5f)
            for (const double f : { 1.0 / 3.0, 0.5 })
            {
                const Match m = around (best.lag * f);
                if (m.score > 0.94f * best.score)
                {
                    best = m;
                    break;
                }
            }
        if (best.score < 0.0f)
            return { std::min (maxPeriod, std::max (minPeriod, hint)), 0.0f };
        return best;
    }

    // ---------------------------------------------------------------- splicing
    int64_t position (double e, double* frac = nullptr) const noexcept
    {
        const double f = std::floor (e);
        if (frac != nullptr)
            *frac = e - f;
        return now - latency + static_cast<int64_t> (f);
    }

    void plan() noexcept
    {
        const double r = rate;
        const bool up = r > 1.0;
        const int64_t p = position (head.e);
        const int avail = static_cast<int> (now - p) + 1;    // samples from p up to the newest one
        const double hint = std::min (maxPeriod, std::max (minPeriod, sr / static_cast<double> (std::max (10.0f, lastF0))));
        const int len = static_cast<int> (std::min (0.9 * hint, 0.012 * sr));
        // period: compare the newest useful block with its past
        const int64_t start = p + std::min (avail - len, up ? static_cast<int> (0.5 * hint) : static_cast<int> (1.5 * hint));
        const Match m = findPeriod (start, len, hint, true);
        period = m.lag;

        // best phase inside the cycle: smallest difference between the two cycles under the crossfade
        const int cyc = static_cast<int> (period), jump = cyc;
        const int fadeIn = std::max (8, static_cast<int> (fadeSpan * period));
        const int st = std::max (1, std::min (stride, cyc / 48));
        const int64_t base = up ? p : p + jump;              // later one of the two blocks
        const int known = static_cast<int> (now - base) + 1;
        double sum = 0.0, best = 1.0e30;
        int bestAt = 0, count = 0;
        auto diff = [&] (int i) noexcept
        {
            while (i >= known)
                i -= cyc;                                    // the future is taken from the cycle before
            float d2 = 0.0f;
            for (int c = 0; c < channels; ++c)
            {
                const float d = *emph[c].at (base + i) - *emph[c].at (base + i - jump);
                d2 += d * d;
            }
            return static_cast<double> (d2);
        };
        for (int i = 0; i < cyc + fadeIn; i += st)
        {
            sum += diff (i);
            if (++count * st > fadeIn)
            {
                sum -= diff (i - (count - 1) * st);
                --count;
                const int at = i - fadeIn;
                if (sum < best && at >= 0)
                {
                    best = sum;
                    bestAt = at;
                }
            }
        }
        travel = static_cast<double> (bestAt);
        planned = true;
        planUp = up;
    }

    void commit() noexcept
    {
        planned = false;
        const bool up = planUp;
        const double r = rate;
        double count = 1.0;
        if (std::abs (head.e) > 1.5 * period && up == (head.e > 0.0))
            count = std::max (1.0, std::floor (std::abs (head.e) / period + 0.5));
        double jump = count * period;
        if (! up)
            while (count > 1.0 && head.e + jump > eMax - 2.0)
                jump = (count -= 1.0) * period;

        const int64_t p = position (head.e);
        const int span = std::max (8, static_cast<int> (fadeSpan * period));
        const int64_t base = up ? p : p + static_cast<int64_t> (jump);
        const int known = static_cast<int> (now - base) + 1;
        const int radius = std::max (3, static_cast<int> (0.025 * jump));
        const int len = std::max (24, static_cast<int> (0.8 * period));
        const int64_t start = base + std::min (known - len - (up ? 0 : radius), (span - len) / 2);
        const Match m = refine (start, len, jump, radius);
        // the cycles do not match (note change, wrong f0): wait for a better moment while there is room
        const double drift = std::abs (r - 1.0) * period / r;
        const bool room = up ? head.e + 1.4 * drift < eMax : head.e > -2.5 * period;
        if (m.score < 0.75f && room && postponed < 4)
        {
            ++postponed;
            wait = 0.5 * period;
            return;
        }
        postponed = 0;
        jump = m.lag;

        const int64_t fadeStart = base + std::min (0, known - span);
        rhoLow = std::max (-0.3f, std::min (1.0f, m.score));
        rhoHigh = highSimilarity (fadeStart, jump, span);

        // a poor match needs a longer crossfade than a good one
        const double stretch = m.score < 0.75f ? 2.0 : 1.0;
        startFade (up ? head.e - jump : head.e + jump, stretch * static_cast<double> (span) / r);
    }

    float highSimilarity (int64_t start, double lag, int len) const noexcept
    {
        const int l0 = static_cast<int> (lag);
        const float t = static_cast<float> (lag - l0);
        float ab = 0.0f, aa = 1.0e-12f, bb = 1.0e-12f;
        for (int c = 0; c < channels; ++c)
        {
            const float* a = emph[c].at (start);
            const float* b = emph[c].at (start - l0 - 2);
            for (int i = 1; i < len; ++i)
            {
                const float da = a[i] - a[i - 1];
                const float d1 = b[i + 2] - b[i + 1], d0 = b[i + 1] - b[i];
                const float db = d1 + t * (d0 - d1);
                ab += da * db;
                aa += da * da;
                bb += db * db;
            }
        }
        return std::max (-0.3f, std::min (1.0f, ab / std::sqrt (aa * bb)));
    }

    void startFade (double newE, double lengthOut) noexcept
    {
        old = head;
        head.e = std::min (newE, eMax);
        double len = std::max (16.0, lengthOut);
        const double climb = rate - 1.0;
        if (climb > 0.0)
            len = std::max (8.0, std::min (len, (eMax - old.e) / climb));
        fadeLen = static_cast<int> (len);
        fadePos = 0;
    }

    void steer (bool voiced) noexcept
    {
        if (fadeLen > 0)
            return;
        if (voiced)
        {
            unvoicedCount = 0;
            const double drift = rate - 1.0;
            if (std::abs (drift) < 1.0e-6)
            {
                planned = false;
                return;
            }
            if (planned && planUp != (drift > 0.0))
                planned = false;
            if (planned)
            {
                travel -= rate;
                if (travel <= 0.0 || (planUp && head.e + drift * fadeSpan * period / rate >= eMax - 1.0))
                    commit();
                return;
            }
            if (wait > 0.0)
            {
                wait -= rate;
                return;
            }
            const double t = std::min (maxPeriod, std::max (minPeriod, hintPeriod));
            const double gain = std::abs (drift) * t / rate;
            if (drift > 0.0)
            {
                const double begin = std::min (0.5 * t - 0.5 * gain, eMax - gain - fadeSpan * t * drift / rate);
                if (head.e >= begin)
                    plan();
            }
            else
            {
                const double begin = std::min (-0.5 * t + 0.5 * gain, eMax - 1.05 * t - downMargin * t);
                if (head.e <= begin)
                    plan();
            }
            return;
        }
        planned = false;
        if (head.e == 0.0)
            return;
        // unvoiced: go back to the nominal delay, but not in the middle of something still periodic
        if ((unvoicedCount++ & 63) != 0)
            return;
        const double t = period > 0.0 ? period : 0.005 * sr;
        const int len = static_cast<int> (std::min (t, 0.01 * sr));
        const int64_t p = position (std::min (0.0, head.e)) - len / 2;
        const int gap = static_cast<int> (std::lround (std::abs (head.e)));
        const float same = gap > 0 ? similarity (p + gap, gap, len, 1) : 1.0f;
        const float self = similarity (p, static_cast<int> (t), len, 1);
        if (same > 0.6f || self < 0.5f || unvoicedCount > static_cast<int> (0.03 * sr))
        {
            rhoLow = rhoHigh = std::max (-0.3f, std::min (1.0f, same));
            startFade (0.0, 0.004 * sr);
        }
    }

    // ---------------------------------------------------------------- formant filter scheduling
    // linear-phase low-pass around 6 kHz, used before decimation and again for the interpolation
    void makeLowpass()
    {
        const int n = layout.lowpass, d = layout.decimation;
        lowpass.assign (static_cast<size_t> (n), 0.0f);
        double sum = 0.0;
        for (int i = 1; i < n; ++i)
        {
            const double x = i - n / 2, w = 0.5 + 0.5 * std::cos (2.0 * 3.14159265358979 * x / n), a = 3.14159265358979 * x / d;
            const double v = w * (i == n / 2 ? 1.0 : std::sin (a) / a);
            lowpass[static_cast<size_t> (i)] = static_cast<float> (v);
            sum += v;
        }
        for (auto& v : lowpass)
            v = static_cast<float> (v / sum);
        const int per = n / d;
        phases.assign (static_cast<size_t> (n), 0.0f);
        for (int ph = 0; ph < d; ++ph)
            for (int j = 0; j < per; ++j)
                phases[static_cast<size_t> (ph * per + j)] = static_cast<float> (d) * lowpass[static_cast<size_t> (ph + j * d)];
    }

    static bool apart (float a, float b) noexcept                    { return a > b * kFar || b > a * kFar; }
    // A filter for a note that was as good as in tune is next to none.
    static bool shaping (Fir kind, float ratio) noexcept             { return kind == Fir::filter && apart (ratio, 1.0f); }

    // Live only: the pitch follows a step of the ratio at once, so the filter must not wait for its next turn and then take its time.
    // Far from the ratio it was made for, it is made anew at once and three times as fast, from the envelope known already.
    // Corrections that move slowly never get here, nor does a voice that was not shifted before: turning the phase from no
    // filter to a filter takes the usual time, or it is a click itself.
    void chaseRatio (const ShiftFrame& f) noexcept
    {
        if (f.f0Hz <= 0.0f || ! shaping (kindA, ratioA) || ! shaping (kindB, ratioB) || ! designer.hasEnvelope())
            return;
        const float wanted = f.ratio / f.formantRatio;
        const auto far = [wanted] (float made) noexcept { return apart (wanted, made); };
        const bool designing = hopPos <= cycleLen / 2;       // or fading to the latest one
        if (! far (designing ? jobRatio : ratioB) || (designing && quick && hopPos > 0))
            return;
        hopPos = 0;
        quick = true;
        cycleLen = hop / kQuick;
        mix.finish (cycleLen / 2);                           // the running blend has to end before the new filter comes
    }

    void runDesigner() noexcept
    {
        const int slot = cycleLen / (2 * FormantDesigner::numSteps);
        if (hopPos % slot == 0)
        {
            const int k = hopPos / slot;
            if (k == 0)
                beginJob();
            else if (k < FormantDesigner::numSteps && jobActive)
                designer.step (k, heads[spare()].data(), tails[spare()].data());
            else if (k == FormantDesigner::numSteps)
            {
                // the running blend has just ended: B becomes A
                const int s = spare();
                curA = curB;
                kindA = kindB;
                curB = s;
                kindB = jobActive ? Fir::filter : Fir::unit;
                ratioA = ratioB;
                ratioB = jobActive ? jobRatio : 1.0f;
                blend = 0;
                mix.start (cycleLen, quick || apart (ratioA, ratioB));
            }
        }
        if (++hopPos >= cycleLen)
        {
            hopPos = 0;
            quick = false;
            cycleLen = hop;
        }
    }
    int spare() const noexcept   { return 3 - curA - curB; }

    void beginJob() noexcept
    {
        jobActive = false;
        // the result is fully in force 1.5 hops from now
        const int64_t target = now + hop + hop / 2;
        const ShiftFrame f = control[static_cast<size_t> (std::min (now, target - controlDelay) & (ringSize - 1))];
        jobRatio = f.ratio / f.formantRatio;
        if (f.f0Hz <= 0.0f)
        {
            designer.forget();
            return;
        }
        if (std::abs (f.ratio - f.formantRatio) < 1.0e-5f * f.ratio)
            return;
        const int size = designer.fftSize();
        const double hint = std::min (maxPeriod, std::max (minPeriod, sr / static_cast<double> (f.f0Hz)));
        if (quick)
        {
            FormantDesigner::Job j;
            j.periodSamples = static_cast<float> (hint);
            j.ratio = f.ratio;
            j.formantRatio = f.formantRatio;
            j.reuse = true;
            j.lift = kQuickLift;
            j.topLift = kQuickTopLift;
            designer.begin (j, nullptr, nullptr, 0);
            jobActive = true;
            return;
        }
        const int64_t wanted = target - latency;
        const int probe = static_cast<int> (std::min (1.2 * hint, 0.015 * sr));
        const int64_t centre0 = std::min (wanted, now - static_cast<int64_t> (1.5 * hint));
        const Match m = findPeriod (std::min (now - probe, centre0 + static_cast<int64_t> (0.5 * hint) - probe / 2), probe, hint, true);
        const bool agrees = std::abs (m.lag - hint) < 0.1 * hint;
        const double t = agrees ? (m.score > 0.4f ? m.lag : hint) : (m.score > 0.9f ? m.lag : hint);
        const bool doubtful = ! agrees && m.score <= 0.9f;
        const int len = static_cast<int> (std::lround (3.0 * t <= size ? 3.0 * t : std::min (2.0 * t, static_cast<double> (size))));
        const int64_t first = std::min (wanted - len / 2, now + 1 - len);
        FormantDesigner::Job j;
        j.periodSamples = static_cast<float> (t);
        j.ratio = f.ratio;
        j.formantRatio = f.formantRatio;
        // a window across a note change or with a wrong f0 shows no envelope: keep the last one for a while
        const int edge = std::min (len / 3, probe), step = std::max (1, std::min (stride, edge / 48)), lag = static_cast<int> (t + 0.5);
        const float steady = std::min (similarity (first + lag, lag, edge, step), similarity (first + len - edge, lag, edge, step));
        j.reuse = (steady < 0.6f || doubtful) && designer.hasEnvelope() && held < 10;
        held = j.reuse ? held + 1 : 0;
        designer.begin (j, hist[0].at (first), channels > 1 ? hist[1].at (first) : nullptr, len);
        jobActive = true;
    }

    // ---------------------------------------------------------------- per sample
    void tick (const float* x, const ShiftFrame& frame, float* y, int nc) noexcept
    {
        for (int c = 0; c < channels; ++c)
        {
            const float v = c < nc && finite (x[c]) ? x[c] : 0.0f;
            hist[c].write (now, v);
            emph[c].write (now, v - 0.6f * prevIn[c]);
            prevIn[c] = v;
        }
        control[static_cast<size_t> (now & (ringSize - 1))] = clean (frame);
        const ShiftFrame& f = control[static_cast<size_t> ((now - controlDelay) & (ringSize - 1))];
        const bool voiced = f.f0Hz > 0.0f;
        if (voiced && f.f0Hz != lastF0)
        {
            lastF0 = f.f0Hz;
            hintPeriod = sr / static_cast<double> (f.f0Hz);
        }
        // Live, with a filter at work: the head follows a change of the ratio when the next filter can be there as well.
        if (live)
        {
            if (! shaping (kindA, ratioA) && ! shaping (kindB, ratioB))
                headLag = std::max (0, headLag - 1);
            else if ((now & 1) == 0)
                headLag = std::min (headDelay, headLag + 1);
        }
        const ShiftFrame& g = control[static_cast<size_t> ((now - controlDelay - headLag) & (ringSize - 1))];
        double newRate = voiced ? static_cast<double> (g.f0Hz > 0.0f ? g.ratio : f.ratio) : 1.0;
        // Live, transposed down: the filter lets go first, then the head speeds up. The other way round is a burst.
        if (live && ! voiced && rate < 1.0 && gate > 0.05f && ! (kindA == Fir::unit && kindB == Fir::unit))
            newRate = rate;
        if (newRate != rate)
        {
            rate = newRate;
            table = Interpolator::tableFor (rate);
        }
        steer (voiced);
        if (live)
            chaseRatio (f);
        runDesigner();

        // read
        float s[2] = { 0.0f, 0.0f };
        if (fadeLen > 0)
        {
            const float ph = (static_cast<float> (fadePos) + 0.5f) / static_cast<float> (fadeLen);
            const float w2 = ph * ph * (3.0f - 2.0f * ph), w1 = 1.0f - w2;
            float a[2], b[2];
            read (old.e, a);
            read (head.e, b);
            const float q = w1 * w1 + w2 * w2, cross = 2.0f * w1 * w2;
            const float gLow = 1.0f / std::sqrt (q + cross * rhoLow), gHigh = 1.0f / std::sqrt (q + cross * rhoHigh);
            for (int c = 0; c < channels; ++c)
            {
                const float m = w1 * a[c] + w2 * b[c];
                s[c] = gLow * m + highPass (c, (gHigh - gLow) * m);
            }
            if (++fadePos >= fadeLen)
                fadeLen = 0;
            old.e = std::min (old.e + rate - 1.0, eMax);
        }
        else
        {
            read (head.e, s);
            for (int c = 0; c < channels; ++c)
                if (hs1[c] != 0.0f || hs2[c] != 0.0f)
                    s[c] += highPass (c, 0.0f);
        }
        head.e = std::min (head.e + rate - 1.0, eMax);

        // formants
        const float t = live ? mix.next() : static_cast<float> (blend) / static_cast<float> (hop);
        if (blend < hop)
            ++blend;
        const bool unitA = kindA == Fir::unit, unitB = kindB == Fir::unit;
        const int d = layout.decimation, phase = static_cast<int> (now % d), per = layout.lowpass / d;
        const int64_t slow = now / d;
        const float *ha = heads[curA].data(), *hb = heads[curB].data(), *ta = tails[curA].data(), *tb = tails[curB].data();
        if (! (unitA && unitB))
            tailLeft = per + 1;
        else if (phase == 0 && tailLeft > 0)
            --tailLeft;
        for (int c = 0; c < channels; ++c)
        {
            mid[c].write (-now, s[c]);                       // newest first, so the FIR is a plain dot product
            const float* z = mid[c].at (-now);
            if (phase == 0)
            {
                lowIn[c].write (-slow, dot (z, lowpass.data(), layout.lowpass));
                // the two low-pass filters delay by layout.lowpass samples, taken out of the tail's start
                const float* q = lowIn[c].at (-slow + (layout.head - layout.overlap - layout.lowpass) / d);
                lowOut[c].write (-slow, unitA && unitB ? 0.0f
                                      : unitA ? t * dot (q, tb, layout.tail)
                                      : unitB ? (1.0f - t) * dot (q, ta, layout.tail)
                                              : dotLerp (q, ta, tb, t, layout.tail));
            }
            if (unitA && unitB)
                y[c] = s[c];
            else if (unitA)
                y[c] = (1.0f - t) * s[c] + t * dot (z, hb, layout.head);
            else if (unitB)
                y[c] = (1.0f - t) * dot (z, ha, layout.head) + t * s[c];
            else
                y[c] = dotLerp (z, ha, hb, t, layout.head);
            if (tailLeft > 0)
                y[c] += dot (lowOut[c].at (-slow), phases.data() + phase * per, per);
        }
        if (live)
            tameTop (x, s, y, voiced, ! (unitA && unitB) || tailLeft > 0);
        for (int c = 0; c < channels; ++c)
        {
            // Safety net for wrong f0 on loud noise: never 12 dB above the recent peak of what goes into the filter.
            guard[c] = std::max (std::abs (s[c]), guard[c] * guardDecay + 1.0e-20f);
            if (! (unitA && unitB))
                y[c] = std::min (4.0f * guard[c], std::max (-4.0f * guard[c], y[c]));
        }
        ++now;
    }

    float above (Biquad (&f)[2], float v) const noexcept
    {
        return f[1].high (f[0].high (v, topB0[0], topA1[0], topA2[0]), topB0[1], topA1[1], topA2[1]);
    }
    // Live only. The control describes the voice some milliseconds late, so a consonant still meets the filter of the vowel
    // before it; transposed down, that filter lifts the top by up to 40 dB. With formants kept, though, neither the top band
    // nor the whole is louder in the output than in the input around the read position. `gate` closes the filter within a
    // millisecond when the control or the input itself says consonant, `trust` holds it back where it breaks these limits.
    void tameTop (const float* x, const float* s, float* y, bool voiced, bool filtering) noexcept
    {
        // peaks of the input, above 5 kHz and whole, one value per half millisecond
        for (int c = 0; c < channels; ++c)
        {
            const float v = finite (x[c]) ? x[c] : 0.0f;
            slotFull = std::max (slotFull, std::abs (v));
            slotPeak = std::max (slotPeak, std::abs (above (topIn[c], v)));
        }
        if (now % slotLen == 0)
        {
            const int64_t slot = now / slotLen;
            slots[static_cast<size_t> (slot & (kSlots - 1))] = slotPeak;
            fullSlots[static_cast<size_t> (slot & (kSlots - 1))] = slotFull;
            slotPeak = slotFull = 0.0f;
            const double newest = fadeLen > 0 ? std::max (head.e, old.e) : head.e, oldest = fadeLen > 0 ? std::min (head.e, old.e) : head.e;
            const double back = latency - oldest + std::max (0.003 * sr, 1.1 * std::min (maxPeriod, hintPeriod));
            const int from = std::min (kSlots - 1, static_cast<int> (back / slotLen) + 1);
            const int to = std::max (0, static_cast<int> ((latency - newest - 0.001 * sr) / slotLen));
            topRef = fullRef = 0.0f;
            for (int i = std::min (to, from); i <= from; ++i)
            {
                const auto k = static_cast<size_t> ((slot - i) & (kSlots - 1));
                topRef = std::max (topRef, slots[k]);
                fullRef = std::max (fullRef, fullSlots[k]);
            }
            // a hiss in the input is seen here one latency before it is played, long before the control reports it
            float top = 0.0f, whole = 1.0e-4f;
            for (int i = 0; i < 6; ++i)
            {
                const auto k = static_cast<size_t> ((slot - i) & (kSlots - 1));
                top = std::max (top, slots[k]);
                whole = std::max (whole, fullSlots[k]);
            }
            // bright vowels are full of highs too, but they were so one period ago
            const int past = std::min (kSlots - 1, 6 + static_cast<int> (1.1 * std::min (maxPeriod, hintPeriod) / slotLen) + 1);
            float before = 0.0f;
            for (int i = 6; i <= past; ++i)
                before = std::max (before, slots[static_cast<size_t> ((slot - i) & (kSlots - 1))]);
            const bool noisy = top > 0.5f * whole;
            if (noisy && top > 1.5f * before)
                hissLeft = 40;                               // 20 ms, by then the control has caught up
            else if (hissLeft > 0)
                hissLeft = noisy ? hissLeft - 1 : 0;
            hiss = hissLeft > 0;
        }
        const float limit = std::max (1.3f * topRef * std::max (1.0f, designer.topGain()), 0.01f * fullRef) + 1.0e-5f;
        float out = 0.0f, plain = 0.0f, full = 0.0f, fullPlain = 0.0f;
        for (int c = 0; c < channels; ++c)
        {
            out = std::max (out, std::abs (above (topOut[c], y[c])));
            plain = std::max (plain, std::abs (above (topPlain[c], s[c])));
            full = std::max (full, std::abs (y[c]));
            fullPlain = std::max (fullPlain, std::abs (s[c]));
        }
        if (! filtering)
        {
            fullHold = fullRef;
            trust = gate = share = 1.0f;                     // the next filter fades in by itself
            return;
        }
        gate = voiced && ! hiss ? gate + gateRise * (1.0f - gate) : gate * trustFall;
        fullHold = std::max (fullRef, fullHold * holdFall);
        const float fullLimit = 1.5f * fullHold + 1.0e-5f, room = 0.5f * fullHold + 1.0e-5f;
        float fits = 1.0f;                                   // share of the filter that keeps both limits
        if (out > limit && plain < out)
            // A little too much is taken back a little: a bright vowel that touches the limit now and then must not click.
            fits = (limit / out) * (1.0f - 0.5f * std::min (1.0f, 2.0f * (out / limit - 1.0f)));
        if (full > fullLimit && fullPlain < full)
            fits = std::min (fits, (fullLimit / full) * (fullLimit / full));
        trust += (fits < trust ? shareStep : trustRise) * (fits - trust);
        share += shareStep * (gate * trust - share);         // without this the bend at its start would itself be a click
        for (int c = 0; c < channels; ++c)
        {
            y[c] = s[c] + share * (y[c] - s[c]);
            const float over = std::abs (y[c]) - fullLimit;  // what the share was too slow for: bend towards twice the input peak
            if (over > 0.0f)
                y[c] = std::copysign (fullLimit + room * over / (over + room), y[c]);
        }
    }

    void read (double e, float* dst) const noexcept
    {
        double frac;
        const int64_t p = position (e, &frac);
        if (frac == 0.0 && table == 0)
        {
            for (int c = 0; c < channels; ++c)
                dst[c] = *hist[c].at (p);
            return;
        }
        float w[kTaps];
        interp.weights (table, static_cast<float> (frac), w);
        for (int c = 0; c < channels; ++c)
            dst[c] = dot (hist[c].at (p - (kHalf - 1)), w, kTaps);
    }

    float highPass (int c, float v) noexcept
    {
        const float o = hb0 * v + hs1[c];
        hs1[c] = -2.0f * hb0 * v - ha1 * o + hs2[c];
        hs2[c] = hb0 * v - ha2 * o;
        if (std::abs (hs1[c]) + std::abs (hs2[c]) < 1.0e-12f)
            hs1[c] = hs2[c] = 0.0f;
        return o;
    }

    static constexpr double fadeSpan = 0.35;                 // crossfade length in periods of the input
    static constexpr double liveSeconds = 0.0025;
    const bool live;
    double downMargin = 0.45;                                // periods kept between the head and the newest sample after a forward jump

    double sr = 48000.0;
    int channels = 1, ringSize = 1024, baseFft = 2048, hop = 192, stride = 3;
    bool prepared = false;
    VoiceType voice = VoiceType::altoTenor;
    QualityMode quality = QualityMode::highQuality;
    int latency = 0, controlLag = 0, controlDelay = 0;
    double maxPeriod = 1000.0, minPeriod = 20.0, eMax = 0.0;

    FirLayout layout;
    MirrorRing hist[2], emph[2], mid[2], lowIn[2], lowOut[2];
    std::vector<ShiftFrame> control;
    std::vector<float> heads[3], tails[3], lowpass, phases;
    Interpolator interp;
    FormantDesigner designer;

    int64_t now = 0, cleared = 0;
    Head head, old;
    int fadeLen = 0, fadePos = 0;
    float rhoLow = 1.0f, rhoHigh = 1.0f;
    bool planned = false, planUp = true;
    double travel = 0.0, wait = 0.0, period = 0.0, hintPeriod = 200.0, rate = 1.0;
    int table = 0, unvoicedCount = 0, postponed = 0, held = 0;
    float lastF0 = 0.0f;
    float prevIn[2] {}, guard[2] {}, guardDecay = 0.999f, hs1[2] {}, hs2[2] {};
    float hb0 = 1.0f, ha1 = 0.0f, ha2 = 0.0f;

    static constexpr int kSlots = 256;
    Biquad topIn[2][2], topOut[2][2], topPlain[2][2];
    float slots[kSlots] {}, fullSlots[kSlots] {}, slotPeak = 0.0f, slotFull = 0.0f, topRef = 0.0f, fullRef = 0.0f, fullHold = 0.0f, holdFall = 0.99f, trust = 1.0f, gate = 1.0f, share = 1.0f, gateRise = 0.01f, shareStep = 0.1f, trustFall = 0.9f, trustRise = 0.01f;
    float topB0[2] {}, topA1[2] {}, topA2[2] {};
    int slotLen = 24;
    int hissLeft = 0;
    bool hiss = false;

    int hopPos = 0, blend = 0, curA = 0, curB = 1, tailLeft = 0;
    Fir kindA = Fir::unit, kindB = Fir::unit;
    bool jobActive = false;
    // Share of filter B, 0 to 1. Two filters may differ by half a turn, so a quick change must not have corners.
    struct Mix
    {
        float from = 0.0f, slope = 0.0f, value = 0.0f, last = 0.0f;
        int   pos = 0, length = 1;
        bool  smooth = false;
        void start (int n, bool soft) noexcept   { from = slope = value = last = 0.0f; pos = 0; length = n; smooth = soft; }
        void finish (int n) noexcept
        {
            if (length - pos <= n)
                return;
            from = value;
            slope = std::min ((value - last) * static_cast<float> (n), 3.0f * (1.0f - from));
            pos = 0;
            length = n;
            smooth = true;
        }
        float next() noexcept
        {
            last = value;
            const float x = static_cast<float> (pos) / static_cast<float> (length), left = 1.0f - x;
            value = ! smooth ? x : from + x * left * left * slope + (1.0f - from) * x * x * (3.0f - 2.0f * x);
            pos = std::min (pos + 1, length);
            return value;
        }
    };
    // live: length of the running design cycle, and the ratios the newest filters are made for
    static constexpr float kFar = 1.03f;                     // half a semitone
    static constexpr int kQuick = 3;
    // Transposed down, the filter lifts the top by up to 40 dB. That must not meet what was read at the ratio before: the next
    // regular filter brings it.
    static constexpr float kQuickLift = 1.6f, kQuickTopLift = 0.5f;
    int cycleLen = 192, headDelay = 67, headLag = 0;
    bool quick = false;
    Mix mix;
    float jobRatio = 1.0f, ratioA = 1.0f, ratioB = 1.0f;
};
} // namespace cycle

#ifdef OVT_TUNE
std::unique_ptr<IPitchShifter> makeCycleShifter()   { return std::make_unique<cycle::CycleShifter> (std::getenv ("OVT_C_LIVE") != nullptr); }
#else
std::unique_ptr<IPitchShifter> makeCycleShifter()   { return std::make_unique<cycle::CycleShifter>(); }
#endif
std::unique_ptr<IPitchShifter> makeLiveShifter()    { return std::make_unique<cycle::CycleShifter> (true); }
} // namespace ovt
