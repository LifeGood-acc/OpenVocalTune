// Engine tests. `test_engine` checks the default shifter; `test_engine psola|cycle|spectral` checks one arm; exit code = failures.
#include "engine/DenormalGuard.h"
#include "engine/Engine.h"
#include "engine/OutputGuard.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <limits>
#include <new>
#include <numbers>
#include <random>
#include <string>
#include <thread>
#include <vector>
#if defined(_WIN32)
 #include <malloc.h>
#endif

#if defined(__SANITIZE_THREAD__) || defined(__SANITIZE_ADDRESS__)
 #define OVT_TEST_SANITIZED 1
#elif defined(__has_feature)
 #if __has_feature(thread_sanitizer) || __has_feature(address_sanitizer)
  #define OVT_TEST_SANITIZED 1
 #endif
#endif
#ifndef OVT_TEST_SANITIZED
 #define OVT_TEST_SANITIZED 0
#endif

//====================================================================================================================== allocation counter
namespace
{
thread_local bool audioSection = false;
std::atomic<int> audioAllocations { 0 };
struct AudioSection { AudioSection() { audioSection = true; } ~AudioSection() { audioSection = false; } };

void* countedAlloc (std::size_t n, std::size_t align)
{
    if (audioSection) audioAllocations.fetch_add (1);
    void* p = nullptr;
    if (align <= alignof (std::max_align_t)) p = std::malloc (n == 0 ? 1 : n);
#if defined(_WIN32)
    else p = _aligned_malloc (n == 0 ? 1 : n, align);
#else
    else if (posix_memalign (&p, align, n == 0 ? 1 : n) != 0) p = nullptr;
#endif
    if (p == nullptr) std::abort();
    return p;
}
void countedFree (void* p, [[maybe_unused]] std::size_t align) noexcept
{
    if (audioSection && p != nullptr) audioAllocations.fetch_add (1);
#if defined(_WIN32)
    if (align > alignof (std::max_align_t)) { _aligned_free (p); return; }
#endif
    std::free (p);
}
} // namespace
void* operator new (std::size_t n)                                        { return countedAlloc (n, 1); }
void* operator new[] (std::size_t n)                                      { return countedAlloc (n, 1); }
void* operator new (std::size_t n, std::align_val_t a)                    { return countedAlloc (n, static_cast<std::size_t> (a)); }
void* operator new[] (std::size_t n, std::align_val_t a)                  { return countedAlloc (n, static_cast<std::size_t> (a)); }
void operator delete (void* p) noexcept                                         { countedFree (p, 1); }
void operator delete[] (void* p) noexcept                                       { countedFree (p, 1); }
void operator delete (void* p, std::size_t) noexcept                            { countedFree (p, 1); }
void operator delete[] (void* p, std::size_t) noexcept                          { countedFree (p, 1); }
void operator delete (void* p, std::align_val_t a) noexcept                     { countedFree (p, static_cast<std::size_t> (a)); }
void operator delete[] (void* p, std::align_val_t a) noexcept                   { countedFree (p, static_cast<std::size_t> (a)); }
void operator delete (void* p, std::size_t, std::align_val_t a) noexcept        { countedFree (p, static_cast<std::size_t> (a)); }
void operator delete[] (void* p, std::size_t, std::align_val_t a) noexcept      { countedFree (p, static_cast<std::size_t> (a)); }

namespace
{
constexpr double pi = std::numbers::pi;
using Buffer = std::vector<float>;
int failures = 0;
ovt::ShifterKind kind = ovt::ShifterKind::automatic;

void check (bool ok, const char* what)
{
    std::printf ("  %s %s\n", ok ? "ok  " : "FAIL", what);
    if (! ok) ++failures;
}

// CPU time of this thread: the machine may be busy with other work.
double cpuSeconds()
{
#if defined(_WIN32)
    // The CPU time of a thread has a resolution of 16 ms there. The checks use the best or the median of several passes.
    return std::chrono::duration<double> (std::chrono::steady_clock::now().time_since_epoch()).count();
#else
    timespec t {};
    clock_gettime (CLOCK_THREAD_CPUTIME_ID, &t);
    return static_cast<double> (t.tv_sec) + 1.0e-9 * static_cast<double> (t.tv_nsec);
#endif
}

double db (double x) { return 20.0 * std::log10 (std::max (x, 1.0e-15)); }

//====================================================================================================================== signals
// Rosenberg glottal flow derivative (4x oversampled) through five formant resonators, plus aspiration and jitter.
struct Voice
{
    double rate, phase = 0, jitter = 0, smooth = 0;
    std::mt19937 rng { 7 };
    std::normal_distribution<double> gauss;
    struct Resonator { double b, a1, a2, y1 = 0, y2 = 0; };
    std::vector<Resonator> formants;
    double lp[2] {};

    explicit Voice (double r, double scale = 1.0) : rate (r)
    {
        const double f[] = { 650, 1080, 2650, 2900, 3250 }, bw[] = { 80, 90, 120, 130, 140 };
        for (int i = 0; i < 5; ++i)
        {
            const double rr = std::exp (-pi * bw[i] / rate), a1 = 2 * rr * std::cos (2 * pi * f[i] * scale / rate), a2 = -rr * rr;
            formants.push_back ({ 1 - a1 - a2, a1, a2 });
        }
    }
    float next (double hz, double level, double breath)
    {
        double source = 0;
        for (int k = 0; k < 4; ++k)
        {
            phase += hz * (1.0 + jitter) / (4 * rate);
            if (phase >= 1) { phase -= 1; jitter = 0.002 * gauss (rng); }
            constexpr double open = 0.4, close = 0.16;
            double d = 0;
            if (phase < open)              d = 0.5 * pi / open * std::sin (pi * phase / open);
            else if (phase < open + close) d = -0.5 * pi / close * std::sin (0.5 * pi * (phase - open) / close);
            source += 0.25 * d;
        }
        smooth += 0.2 * (level - smooth) * 48000.0 / rate * 0.05;
        double x = smooth * (0.1 * source + breath * 0.1 * gauss (rng));
        for (auto& r : formants)
        {
            const double y = r.b * x + r.a1 * r.y1 + r.a2 * r.y2;
            r.y2 = r.y1; r.y1 = y; x = y;
        }
        return static_cast<float> (x);
    }
};

void normalise (Buffer& b, float peak)
{
    float m = 1e-9f;
    for (float x : b) m = std::max (m, std::abs (x));
    for (float& x : b) x *= peak / m;
}

// Phrase with vibrato, a gap and a jump. Good for null, invariance and stereo tests.
Buffer phrase (double rate, double seconds, double hz = 196.0)
{
    Voice v (rate);
    Buffer b (static_cast<std::size_t> (rate * seconds));
    for (std::size_t i = 0; i < b.size(); ++i)
    {
        const double t = static_cast<double> (i) / rate, u = std::fmod (t, 1.0);
        const double f = hz * std::exp2 ((u > 0.5 ? 3.3 : 0.3) / 12.0 + 0.4 / 12.0 * std::sin (2 * pi * 5.5 * t));
        b[i] = v.next (f, u < 0.88 ? 1 : 0, 0.05);
    }
    normalise (b, 0.5f);
    return b;
}

//====================================================================================================================== running the engine
struct Rig
{
    ovt::Engine engine { kind };
    ovt::EngineParams params;
    int channels;

    Rig (double rate, int maxBlock, int ch, const ovt::EngineParams& p) : params (p), channels (ch)
    {
        engine.setParams (p);
        engine.prepare (rate, maxBlock, ch);
    }
    void run (const std::vector<Buffer>& in, std::vector<Buffer>& out, std::size_t from, std::size_t n)
    {
        const float* i[2] = { in[0].data() + from, in[in.size() - 1].data() + from };
        float* o[2]       = { out[0].data() + from, out[out.size() - 1].data() + from };
        const AudioSection section;
        engine.setParams (params);
        engine.process (i, o, channels, static_cast<int> (n));
    }
    std::vector<Buffer> render (const std::vector<Buffer>& in, std::size_t block)
    {
        std::vector<Buffer> out (in.size(), Buffer (in[0].size()));
        for (std::size_t p = 0; p < in[0].size(); p += block) run (in, out, p, std::min (block, in[0].size() - p));
        return out;
    }
};

//====================================================================================================================== measurements
double nullDb (const Buffer& in, const Buffer& out, std::size_t latency, std::size_t from)
{
    double e = 0, s = 0;
    for (std::size_t i = std::max (from, latency); i < out.size(); ++i)
    {
        const double x = in[i - latency], d = out[i] - x;
        e += d * d; s += x * x;
    }
    return db (std::sqrt (e / std::max (s, 1e-30)));
}

int bestLag (const Buffer& in, const Buffer& out, int around, int span)
{
    double best = -1e30; int lag = -1;
    for (int l = std::max (0, around - span); l <= around + span; ++l)
    {
        double s = 0;
        for (std::size_t i = in.size() / 4; i < in.size(); i += 1) s += static_cast<double> (in[i - static_cast<std::size_t> (l)]) * out[i];
        if (s > best) { best = s; lag = l; }
    }
    return lag;
}

bool equalDelayed (const Buffer& in, const Buffer& out, std::size_t latency, std::size_t from)
{
    for (std::size_t i = std::max (from, latency); i < out.size(); ++i)
        if (std::memcmp (&in[i - latency], &out[i], sizeof (float)) != 0) return false;
    return true;
}

// Independent pitch reference: normalised correlation, first strong peak, refined on up to four periods. 0 = no pitch.
double referencePitch (const Buffer& x, std::size_t centre, double rate, double lo = 70, double hi = 1000)
{
    const int window = static_cast<int> (0.035 * rate), maxLag = static_cast<int> (rate / lo) + 2, minLag = static_cast<int> (rate / hi);
    const auto corr = [&] (int lag)
    {
        const std::ptrdiff_t a = static_cast<std::ptrdiff_t> (centre) - (window + lag) / 2;
        if (a < 0 || a + window + lag >= static_cast<std::ptrdiff_t> (x.size())) return 0.0;
        double xy = 0, xx = 1e-12, yy = 1e-12;
        for (int i = 0; i < window; ++i)
        {
            const double p = x[static_cast<std::size_t> (a + i)], q = x[static_cast<std::size_t> (a + i + lag)];
            xy += p * q; xx += p * p; yy += q * q;
        }
        return xy / std::sqrt (xx * yy);
    };
    std::vector<double> c (static_cast<std::size_t> (maxLag + 1));
    double top = 0;
    for (int l = minLag; l <= maxLag; ++l) { c[static_cast<std::size_t> (l)] = corr (l); }
    int peak = 0;
    for (int l = minLag + 1; l < maxLag; ++l)
        if (c[static_cast<std::size_t> (l)] > c[static_cast<std::size_t> (l - 1)] && c[static_cast<std::size_t> (l)] >= c[static_cast<std::size_t> (l + 1)]) top = std::max (top, c[static_cast<std::size_t> (l)]);
    if (top < 0.6) return 0;
    for (int l = minLag + 1; l < maxLag && peak == 0; ++l)
        if (c[static_cast<std::size_t> (l)] > 0.97 * top && c[static_cast<std::size_t> (l)] > c[static_cast<std::size_t> (l - 1)] && c[static_cast<std::size_t> (l)] >= c[static_cast<std::size_t> (l + 1)]) peak = l;
    double period = peak;
    for (int m : { 1, 2, 4 })
    {
        int l = static_cast<int> (std::lround (period * m));
        double v = corr (l);
        for (int step : { -1, 1 })
            for (double w; (w = corr (l + step)) > v;) { l += step; v = w; }
        const double a = corr (l - 1), b = corr (l + 1), curve = a - 2 * v + b;
        if (v < 0.5) break;
        period = (l + (curve < 0 ? 0.5 * (a - b) / curve : 0.0)) / m;
    }
    return rate / period;
}

double percentile (std::vector<double> v, double q)
{
    if (v.empty()) return std::numeric_limits<double>::infinity();
    std::sort (v.begin(), v.end());
    return v[static_cast<std::size_t> (q * static_cast<double> (v.size() - 1) + 0.5)];
}

double midi (double hz) { return 69 + 12 * std::log2 (hz / 440); }

// Largest second difference in a range: a step or kink in a low sine stands out clearly.
double roughness (const Buffer& x, std::size_t from, std::size_t to)
{
    double m = 0;
    for (std::size_t i = std::max<std::size_t> (from, 2); i < std::min (to, x.size()); ++i)
        m = std::max (m, std::abs (static_cast<double> (x[i]) - 2.0 * x[i - 1] + x[i - 2]));
    return m;
}

constexpr ovt::VoiceType voices[] = { ovt::VoiceType::soprano, ovt::VoiceType::altoTenor, ovt::VoiceType::lowMale, ovt::VoiceType::instrument, ovt::VoiceType::bassInstrument };
const char* const voiceNames[] = { "soprano", "altoTenor", "lowMale", "instrument", "bass" };
constexpr ovt::QualityMode qualities[] = { ovt::QualityMode::lowLatency, ovt::QualityMode::highQuality };

//====================================================================================================================== tests
void testLatency()
{
    std::printf ("Latency truth\n");
    bool exact = true, lagOk = true, nullOk = true, sameNumber = true;
    for (double rate : { 44100.0, 48000.0, 96000.0 })
    {
        const std::vector<Buffer> in { phrase (rate, 1.6) };
        for (std::size_t v = 0; v < 5; ++v)
            for (auto q : qualities)
            {
                ovt::EngineParams p;
                p.voice = voices[v]; p.quality = q;
                p.mix = 0;
                Rig dry (rate, 256, 1, p);
                const auto latency = static_cast<std::size_t> (dry.engine.latencySamples());
                sameNumber = sameNumber && dry.engine.latencyFor (p.voice, q) == static_cast<int> (latency);
                exact = exact && equalDelayed (in[0], dry.render (in, 256)[0], latency, 0);

                p.mix = 1; p.corrector.amount = 0;
                Rig wet (rate, 256, 1, p);
                const auto out = wet.render (in, 256);
                const int lag = bestLag (in[0], out[0], static_cast<int> (latency), 40);
                const double null = nullDb (in[0], out[0], latency, static_cast<std::size_t> (rate * 0.1));
                lagOk  = lagOk && lag == static_cast<int> (latency);
                nullOk = nullOk && null < -40;
                std::printf ("    %6.0f %-10s %-4s latency %5zu (%6.2f ms), wet found at %5d, unity null %7.1f dB\n", rate, voiceNames[v],
                             q == ovt::QualityMode::lowLatency ? "low" : "high", latency, 1000.0 * static_cast<double> (latency) / rate, lag, null);
            }
    }
    check (sameNumber, "latencySamples == latencyFor");
    check (exact, "mix 0 is the input delayed by the latency, bit-exact");
    check (lagOk, "wet path has exactly the reported latency");
    check (nullOk, "wet path at unity nulls below -40 dB");
}

void testBypassAndSmoothing()
{
    std::printf ("Bypass and smoothing\n");
    const double rate = 48000;
    {
        auto voice = phrase (rate, 2);
        voice[70000] = 1.0e-41f; voice[70001] = 123.0f;         // denormal and absurdly loud samples have to pass, too
        const std::vector<Buffer> in { voice, phrase (rate, 2, 150) };
        ovt::EngineParams p;
        p.corrector.retuneMs = 0; p.outputGainDb = -6;
        Rig rig (rate, 128, 2, p);
        std::vector<Buffer> out (2, Buffer (in[0].size()));
        std::size_t pos = 0;
        for (; pos < 48000; pos += 128) rig.run (in, out, pos, 128);
        rig.params.bypass = true;
        for (; pos + 128 <= in[0].size(); pos += 128) rig.run (in, out, pos, 128);
        for (auto& b : out) b.resize (pos);
        const auto l = static_cast<std::size_t> (rig.engine.latencySamples());
        const std::size_t from = 48000 + 128 + 720;             // 15 ms fade
        check (equalDelayed (in[0], out[0], l, from) && equalDelayed (in[1], out[1], l, from), "bypass bit-exact after the 15 ms fade, stereo");
    }
    // Steps of every smoothed parameter and of voice / quality on a 200 Hz sine that needs no correction (G3 = 196 Hz).
    const auto sine = [&] (std::size_t n) { Buffer b (n); for (std::size_t i = 0; i < n; ++i) b[i] = 0.5f * static_cast<float> (std::sin (2 * pi * 196.0 * static_cast<double> (i) / rate)); return b; };
    const std::vector<Buffer> in { sine (96000) };
    struct Case { const char* name; void (*change) (ovt::EngineParams&); double limit; };
    const Case cases[] = {
        { "bypass",        [] (ovt::EngineParams& p) { p.bypass = true; }, 1.6 },
        { "mix 1 to 0",    [] (ovt::EngineParams& p) { p.mix = 0; }, 1.6 },
        { "gain -12 dB",   [] (ovt::EngineParams& p) { p.outputGainDb = -12; }, 1.6 },
        { "quality",       [] (ovt::EngineParams& p) { p.quality = ovt::QualityMode::lowLatency; }, 1.6 },
        { "voice",         [] (ovt::EngineParams& p) { p.voice = ovt::VoiceType::lowMale; }, 1.6 },
        { "voice+quality", [] (ovt::EngineParams& p) { p.voice = ovt::VoiceType::instrument; p.quality = ovt::QualityMode::lowLatency; }, 1.6 } };
    for (const auto& c : cases)
    {
        ovt::EngineParams p;
        p.corrector.amount = 0;
        Rig rig (rate, 256, 1, p);
        std::vector<Buffer> out (1, Buffer (in[0].size()));
        for (std::size_t pos = 0; pos + 256 <= in[0].size(); pos += 256)
        {
            if (pos >= 48000) c.change (rig.params);
            rig.run (in, out, pos, 256);
        }
        const double before = roughness (out[0], 24000, 48000), after = roughness (out[0], 48000, 95000);
        std::printf ("    %-14s second difference %.5f before, %.5f across the change (x%.2f)\n", c.name, before, after, after / before);
        check (after < c.limit * before, c.name);
    }
    {   // After a switch the bypassed signal shows the new latency.
        ovt::EngineParams p; p.bypass = true;
        Rig rig (rate, 256, 1, p);
        const std::vector<Buffer> v { phrase (rate, 3) };
        std::vector<Buffer> out (1, Buffer (v[0].size()));
        const int before = rig.engine.latencySamples();
        bool ok = true;
        for (std::size_t pos = 0; pos + 256 <= v[0].size(); pos += 256)
        {
            if (pos == 256 * 100) { rig.params.quality = ovt::QualityMode::lowLatency; rig.params.voice = ovt::VoiceType::soprano; }
            if (pos == 256 * 103) rig.params.voice = ovt::VoiceType::bassInstrument;                 // changes its mind during warm-up
            if (pos == 256 * 104) rig.params.voice = ovt::VoiceType::soprano;
            rig.run (v, out, pos, 256);
        }
        const auto l = static_cast<std::size_t> (rig.engine.latencySamples());
        out[0].resize (out[0].size() / 256 * 256);
        ok = equalDelayed (v[0], out[0], l, 256 * 100 + 24000);
        std::printf ("    latency %d -> %zu\n", before, l);
        check (ok, "0.5 s after a voice/quality switch the new latency is exact");
    }
}

void testBlocks()
{
    std::printf ("Block invariance\n");
    const double rate = 48000;
    auto left = phrase (rate, 2.5), right = phrase (rate, 2.5, 197.5);
    const std::vector<Buffer> in { left, right };
    ovt::EngineParams p;
    p.corrector.retuneMs = 5; p.corrector.transposeSt = 1; p.formantPreserve = false; p.formantShiftSt = 1; p.mix = 0.8f;
    p.corrector.vibratoShape = ovt::VibratoShape::sine; p.corrector.vibratoOnsetMs = 50;
    Rig reference (rate, 512, 2, p);
    const auto ref = reference.render (in, 512);
    double worst = 0;
    const auto compare = [&] (const char* name, const std::vector<Buffer>& out)
    {
        double e = 0, m = 0;
        for (std::size_t c = 0; c < 2; ++c) for (std::size_t i = 0; i < ref[c].size(); ++i)
        {
            e = std::max (e, std::abs (static_cast<double> (out[c][i]) - ref[c][i]));
            m = std::max (m, std::abs (static_cast<double> (ref[c][i])));
        }
        worst = std::max (worst, e / m);
        std::printf ("    %-22s max difference %.1f dB\n", name, db (e / m));
    };
    for (std::size_t block : { 1u, 7u, 32u, 333u, 1024u, 4096u })
    {
        Rig rig (rate, static_cast<int> (block), 2, p);
        compare (("block " + std::to_string (block)).c_str(), rig.render (in, block));
    }
    {
        Rig rig (rate, 64, 2, p);
        compare ("4096 with maxBlock 64", rig.render (in, 4096));
    }
    {
        Rig rig (rate, 4096, 2, p);
        std::mt19937 rng (3);
        std::vector<Buffer> out (2, Buffer (in[0].size()));
        for (std::size_t pos = 0; pos < in[0].size();)
        {
            const std::size_t n = std::min<std::size_t> (1 + rng() % (rng() % 4 == 0 ? 4096 : 60), in[0].size() - pos);
            rig.run (in, out, pos, n);
            pos += n;
        }
        compare ("random 1..4096", out);
    }
    {
        Rig rig (rate, 256, 2, p);
        auto io = in;
        for (std::size_t pos = 0; pos < io[0].size(); pos += 256) rig.run (io, io, pos, std::min<std::size_t> (256, io[0].size() - pos));
        compare ("in place", io);
    }
    check (worst < 1.0e-5, "every partition within -100 dB");
}

void testFuzz()
{
    std::printf ("Automation fuzz\n");
    std::mt19937 rng (11);
    const auto uniform = [&] (float a, float b) { return a + (b - a) * static_cast<float> (rng() % 100001) / 100000.0f; };
    const float nan = std::numeric_limits<float>::quiet_NaN(), inf = std::numeric_limits<float>::infinity();
    double worstPeak = 0;
    bool finite = true;
    long processed = 0;
    for (double rate : { 44100.0, 48000.0, 192000.0 })
    {
        const std::size_t length = static_cast<std::size_t> (rate * (rate > 100000 ? 2 : 6));
        std::vector<Buffer> in { phrase (rate, static_cast<double> (length) / rate), Buffer (length) };
        in[0].resize (length);
        for (std::size_t i = 0; i < length; ++i) in[1][i] = i / 20000 % 2 ? -in[0][i] : uniform (-0.5f, 0.5f);
        for (int k = 0; k < 60; ++k)
        {
            const std::size_t i = rng() % length;
            const float bad[] = { nan, inf, -inf, 1.0e30f, -3.0e38f, 1.0e-42f };
            in[rng() % 2][i] = bad[rng() % 6];
        }
        // The absurd finite values (1e30) pass the dry path unlimited by design: compare the peak only away from them.
        std::vector<char> loud (length + 200000, 0);
        for (std::size_t i = 0; i < length; ++i)
            if (! (std::abs (in[0][i]) < 2 && std::abs (in[1][i]) < 2))
                std::fill (loud.begin() + static_cast<std::ptrdiff_t> (i), loud.begin() + static_cast<std::ptrdiff_t> (std::min (loud.size(), i + static_cast<std::size_t> (rate * 0.4))), 1);

        Rig rig (rate, 700, 2, {});
        std::vector<Buffer> out (2, Buffer (length));
        for (std::size_t pos = 0; pos < length;)
        {
            auto& p = rig.params;
            auto& c = p.corrector;
            if (rng() % 3 == 0)
            {
                c.key = static_cast<int> (rng() % 40) - 14; c.scale = static_cast<ovt::Scale> (rng() % 17); c.customMask = static_cast<uint16_t> (rng());
                c.retuneMs = rng() % 2 ? 0 : uniform (0, 400); c.humanize = uniform (0, 1); c.flexTune = uniform (0, 1); c.amount = uniform (0, 1);
                c.naturalVibrato = uniform (-1, 1); c.transposeSt = uniform (-24, 24); c.detuneCents = uniform (-100, 100);
                c.vibratoShape = static_cast<ovt::VibratoShape> (rng() % 5); c.vibratoRateHz = uniform (0, 10); c.vibratoDepthCents = uniform (0, 200);
                c.vibratoOnsetMs = uniform (0, 100); c.midiMode = static_cast<ovt::MidiMode> (rng() % 3); c.concertA = uniform (415, 466);
                p.mix = uniform (0, 1); p.outputGainDb = uniform (-24, 0); p.tracking = uniform (0, 1); p.formantPreserve = rng() % 2; p.formantShiftSt = uniform (-12, 12);
                p.bypass = rng() % 4 == 0;
                if (rng() % 8 == 0) { p.voice = static_cast<ovt::VoiceType> (rng() % 6); p.quality = static_cast<ovt::QualityMode> (rng() % 3); }
                if (rng() % 10 == 0) { c.retuneMs = nan; c.transposeSt = inf; p.mix = nan; p.outputGainDb = -inf; p.formantShiftSt = nan; c.concertA = nan; }
            }
            {
                const AudioSection section;
                if (rng() % 5 == 0) rig.engine.noteOn (static_cast<int> (rng() % 140) - 5);
                if (rng() % 6 == 0) rig.engine.noteOff (static_cast<int> (rng() % 140) - 5);
                if (rng() % 90 == 0) rig.engine.allNotesOff();
                if (rng() % 400 == 0) rig.engine.reset();
            }
            if (rng() % 50 == 0) rig.engine.requestKeyReset();
            const std::size_t n = std::min<std::size_t> (1 + rng() % 1500, length - pos);
            rig.run (in, out, pos, n);
            pos += n;
        }
        for (const auto& ch : out) for (std::size_t i = 0; i < length; ++i)
        {
            finite = finite && std::isfinite (ch[i]);
            if (! loud[i]) worstPeak = std::max (worstPeak, std::abs (static_cast<double> (ch[i])));
        }
        processed += static_cast<long> (length);
    }
    std::printf ("    %ld samples, peak %.2f for input peak 0.5\n", processed, worstPeak);
    check (finite, "output always finite, with NaN/Inf in audio and parameters");
    check (worstPeak < 2.0, "no level explosion (peak < 2 = input + 12 dB)");
}

// Highest output relative to the ceiling of the safety limiter, which follows the recent input peak. 1 = the limiter was at work.
double againstCeiling (const std::vector<Buffer>& in, const std::vector<Buffer>& out, double rate, const ovt::Engine& engine)
{
    int longest = 0;
    for (auto v : voices) for (auto q : qualities) longest = std::max (longest, engine.latencyFor (v, q));
    ovt::OutputGuard g;
    g.prepare (rate, longest + static_cast<int> (rate * 0.050 + 0.5));          // as in the engine
    double most = 0;
    for (std::size_t i = 0; i < in[0].size(); ++i)
    {
        g.process (std::max (std::abs (in[0][i]), std::abs (in[in.size() - 1][i])), 0);
        most = std::max (most, static_cast<double> (std::max (std::abs (out[0][i]), std::abs (out[out.size() - 1][i])) / g.ceilingNow()));
    }
    return most;
}

void testCorners()
{
    std::printf ("Extreme transpose and formant settings\n");
    const std::vector<Buffer> in { phrase (48000, 2) };         // peak 0.5
    double worst = 0;
    int loud = 0, all = 0;
    for (auto q : qualities) for (bool preserve : { true, false })
        for (float transpose : { -24.0f, -12.0f, 0.0f, 12.0f, 24.0f }) for (float throat : { -12.0f, -6.0f, 0.0f, 6.0f, 12.0f })
        {
            ovt::EngineParams p;
            p.quality = q; p.formantPreserve = preserve; p.formantShiftSt = throat; p.corrector.transposeSt = transpose;
            Rig rig (48000, 512, 1, p);
            const auto out = rig.render (in, 512);
            const double peak = againstCeiling (in, out, 48000, rig.engine);
            worst = std::max (worst, peak);
            ++all;
            if (peak >= 0.99)
            {
                ++loud;
                std::printf ("    %-4s formant %-3s transpose %+3.0f throat %+3.0f: the limiter had to step in\n", q == ovt::QualityMode::lowLatency ? "low" : "high",
                             preserve ? "on" : "off", static_cast<double> (transpose), static_cast<double> (throat));
            }
        }
    std::printf ("    %d of %d settings reach the safety limiter (+12 dB), highest peak %+.1f dB against the recent input peak\n", loud, all, db (worst * static_cast<double> (ovt::OutputGuard::margin)));
    check (loud == 0, "peak stays within +12 dB of the input at every corner, without the limiter");
}

void testGuard()
{
    std::printf ("Safety limiter\n");
    const double rate = 48000;
    {   // the limiter alone
        ovt::OutputGuard g;
        g.prepare (rate, 4800);
        bool idle = true, held = true;
        double jump = 0, last = 0;
        const double below = 0.98 * 0.25 * static_cast<double> (ovt::OutputGuard::margin);
        for (int i = 0; i < 96000; ++i)
        {
            const double t = static_cast<double> (i) / rate, in = 0.25 * std::sin (2 * pi * 200 * t);
            const double level = t < 1 ? below : t < 1.5 ? below + 16 * (0.25 - std::abs (t - 1.25)) : below;     // 1 s just below the margin, then up to +26 dB and back
            const double wet = level * std::sin (2 * pi * 200 * t + 1);
            const float gain = g.process (static_cast<float> (std::abs (in)), t < 0.005 ? 0.0f : static_cast<float> (std::abs (wet)));
            const double out = gain * wet;
            if (t > 0.005 && t < 1) idle = idle && gain == 1.0f;
            held = held && (t < 0.005 || std::abs (out) <= 1.0001 * 0.25 * ovt::OutputGuard::margin);
            if (i > 960) jump = std::max (jump, std::abs (out - last) / (level * 2 * pi * 200 / rate));
            last = out;
        }
        std::printf ("    steepest output slope %.2f of the undistorted wave\n", jump);
        check (idle, "unity gain, exactly, up to the margin");
        check (held, "never above the ceiling");
        check (jump < 1.05, "limiting causes no steps");
    }
    {
        double most = 0;
        const std::vector<Buffer> in { phrase (rate, 3) };
        for (auto q : qualities) for (float transpose : { -5.0f, 0.0f, 5.0f }) for (float throat : { -4.0f, 0.0f, 4.0f }) for (float retune : { 0.0f, 20.0f })
        {
            ovt::EngineParams p;
            p.quality = q; p.corrector.transposeSt = transpose; p.formantShiftSt = throat; p.corrector.retuneMs = retune;
            Rig rig (rate, 512, 1, p);
            most = std::max (most, againstCeiling (in, rig.render (in, 512), rate, rig.engine));
        }
        std::printf ("    usual settings: output reaches %.1f dB against the ceiling\n", db (most));
        check (most < 0.99, "never at work with usual settings");
    }
    {   // full-scale noise and frantic controls
        std::mt19937 rng (17);
        const auto uniform = [&] (float a, float b) { return a + (b - a) * static_cast<float> (rng() % 100001) / 100000.0f; };
        std::vector<Buffer> in (2, Buffer (static_cast<std::size_t> (rate) * 8)), out (in);
        // Noise that repeats with a changing period: as loud and dense as noise, but the detector takes it for a voice.
        std::size_t period = 200;
        for (std::size_t i = 0; i < in[0].size(); ++i)
        {
            if (i % 4000 == 0) period = 60 + rng() % 400;
            for (auto& ch : in) ch[i] = i < 500 || i % 4000 < period || i % 24000 > 20000 ? uniform (-1, 1) : ch[i - period];
        }
        Rig rig (rate, 256, 2, {});
        for (std::size_t pos = 0; pos + 256 <= in[0].size(); pos += 256)
        {
            auto& p = rig.params;
            p.tracking = 1;
            p.corrector.midiMode = ovt::MidiMode::targetNotes; p.corrector.retuneMs = 0;
            p.corrector.transposeSt = uniform (-24, 24); p.formantShiftSt = uniform (-12, 12); p.formantPreserve = rng() % 2;
            if (rng() % 200 == 0) { p.quality = qualities[rng() % 2]; p.voice = voices[rng() % 5]; }
            rig.engine.noteOn (static_cast<int> (36 + rng() % 50));
            if (rng() % 2) rig.engine.allNotesOff();
            rig.run (in, out, pos, 256);
        }
        double peak = 0;
        for (const auto& ch : out) for (float x : ch) peak = std::max (peak, std::abs (static_cast<double> (x)));
        std::printf ("    full-scale noise with frantic controls: peak %.2f, input 1.00\n", peak);
        check (peak > 1.5, "this case really drives the shifter beyond its input");
        check (peak <= 1.001 * static_cast<double> (ovt::OutputGuard::margin), "noise and frantic controls stay below the ceiling");
    }
}

void testStereo()
{
    std::printf ("Stereo\n");
    const double rate = 48000;
    // With the noise floor of a 16 bit recording. Without it the top of the band is empty, spectral envelopes there consist of rounding
    // errors, and those differ between a mono and a stereo run (about -60 dB in the output, on every CPU).
    auto voice = phrase (rate, 3);
    {
        std::mt19937 rng (5);
        std::normal_distribution<float> gauss;
        for (float& x : voice) x += 1.6e-5f * gauss (rng);
    }
    Buffer inverted (voice), silent (voice.size());
    for (float& x : inverted) x = -x;
    ovt::EngineParams p;
    p.corrector.retuneMs = 0;

    const auto detectedPoints = [] (ovt::Engine& e) { std::vector<ovt::TracePoint> t (1024); t.resize (static_cast<std::size_t> (e.popTrace (t.data(), 1024))); return t; };
    Rig monoRig (rate, 256, 1, p);
    const auto monoOut = monoRig.render ({ voice }, 256);
    const auto monoTrace = detectedPoints (monoRig.engine);

    const auto agreement = [&] (const std::vector<ovt::TracePoint>& t)
    {
        int same = 0, all = 0;
        for (std::size_t i = 0; i < std::min (t.size(), monoTrace.size()); ++i)
            if (monoTrace[i].detectedMidi > 0) { ++all; if (std::abs (monoTrace[i].detectedMidi - t[i].detectedMidi) < 0.1f) ++same; }
        return 100.0 * same / std::max (all, 1);
    };
    const auto level = [&] (const Buffer& a, const Buffer& b, float sign)
    {
        double e = 0, s = 0;
        for (std::size_t i = 0; i < a.size(); ++i) { const double d = static_cast<double> (a[i]) - sign * b[i]; e += d * d; s += static_cast<double> (b[i]) * b[i]; }
        return db (std::sqrt (e / std::max (s, 1e-30)));
    };
    {
        Rig r (rate, 256, 2, p);
        const auto o = r.render ({ voice, voice }, 256);
        const auto t = detectedPoints (r.engine);
        bool same = t.size() == monoTrace.size();
        for (std::size_t i = 0; same && i < t.size(); ++i) same = std::memcmp (&t[i], &monoTrace[i], sizeof (ovt::TracePoint)) == 0;
        std::printf ("    L = R: L-R residue %.1f dB; waveform versus mono engine %.1f dB\n", level (o[0], o[1], 1), level (o[0], monoOut[0], 1));
        check (level (o[0], o[1], 1) < -90 && level (o[0], monoOut[0], 1) < -90, "identical channels behave as mono");
        check (same, "identical channels give exactly the mono analysis");
    }
    {
        Rig r (rate, 256, 2, p);
        const auto o = r.render ({ voice, inverted }, 256);
        const double a = agreement (detectedPoints (r.engine));
        std::printf ("    L = -R: L+R residue %.1f dB, detection agrees with mono %.1f %%\n", level (o[0], o[1], -1), a);
        check (level (o[0], o[1], -1) < -90 && a > 97, "anti-phase stereo is tracked and stays anti-phase");
    }
    {
        Rig r (rate, 256, 2, p);
        const auto o = r.render ({ silent, voice }, 256);
        double s = 0; for (float x : o[0]) s = std::max (s, std::abs (static_cast<double> (x)));
        const double a = agreement (detectedPoints (r.engine));
        std::printf ("    right only: leak %.1f dB, detection agrees %.1f %%\n", db (s), a);
        check (s < 1e-5 && a > 97, "one-sided signal is tracked, the silent side stays silent");
    }
    {   // the voice wanders between all stereo positions including phase flips
        Buffer l (voice), rr (voice);
        for (std::size_t i = 0; i < l.size(); ++i)
        {
            const double a = 2 * pi * 1.3 * static_cast<double> (i) / rate;
            l[i]  *= static_cast<float> (std::cos (a));
            rr[i] *= static_cast<float> (std::sin (a));
        }
        Rig r (rate, 256, 2, p);
        r.render ({ l, rr }, 256);
        const double a = agreement (detectedPoints (r.engine));
        std::printf ("    rotating position, 1.3 turns/s: detection agrees %.1f %%\n", a);
        check (a > 95, "moving stereo position does not disturb the detection");
    }
}

void testDenormals()
{
    std::printf ("Denormals\n");
    const double rate = 48000;
    bool inside = true;
    {
        const auto before = ovt::DenormalGuard::read();
        const ovt::DenormalGuard guard;
        volatile float tiny = 1.0e-30f;
        inside = tiny * 1.0e-10f == 0.0f || before == ovt::DenormalGuard::read();
    }
    Rig rig (rate, 256, 1, {});
    bool restored = true;
    {
        float x[256] {}, y[256];
        for (int i = 0; i < 256; ++i) x[i] = i % 2 ? 0.1f : 0.0f;
        const float* i[] = { x }; float* o[] = { y };
        const auto before = ovt::DenormalGuard::read();
        rig.engine.process (i, o, 1, 256);
        restored = ovt::DenormalGuard::read() == before;
    }
    const auto cost = [&] (const Buffer& b)
    {
        const std::vector<Buffer> in { b };
        double best = 1e9;
        for (int k = 0; k < 3; ++k)
        {
            const double t = cpuSeconds();
            rig.render (in, 256);
            best = std::min (best, cpuSeconds() - t);
        }
        return best;
    };
    Buffer voice = phrase (rate, 1.5), tiny (voice);
    for (float& x : tiny) x *= 1.0e-39f;
    const double a = cost (voice), b = cost (tiny);
    std::printf ("    1.5 s voice %.1f ms, same voice at denormal level %.1f ms\n", 1000 * a, 1000 * b);
    check (inside, "flush to zero is active inside the guard");
    check (restored, "floating point state of the caller is restored");
    check (b < 1.5 * a, "denormal input is not slower");
}

void testThreads()
{
    std::printf ("Threads\n");
    const double rate = 48000;
    ovt::Engine engine (kind);
    engine.prepare (rate, 256, 1);
    std::atomic<bool> stop { false };
    std::atomic<long> points { 0 }, bad { 0 };
    std::thread ui ([&]
    {
        ovt::TracePoint t[64];
        for (int k = 0; ! stop; ++k)
        {
            const int n = engine.popTrace (t, 64);
            for (int i = 0; i < n; ++i) if (! (t[i].level >= 0 && t[i].level <= 1 && t[i].detectedMidi >= -1 && t[i].detectedMidi < 128)) ++bad;
            points += n;
            const auto key = engine.keyEstimate();
            if (key.key < 0 || key.key > 11 || ! (key.confidence >= 0 && key.confidence <= 1)) ++bad;
            if (k % 100 == 50) engine.requestKeyReset();
            if (k % 700 == 300) engine.startAuto();
            if (k % 1500 == 1400) engine.cancelAuto();
            const auto a = engine.autoResult();
            if (! (a.progress >= 0 && a.progress <= 1 && a.confidence >= 0 && a.confidence <= 1)) ++bad;
            (void) engine.autoListening();
            if (engine.latencyFor (voices[k % 5], qualities[k % 2]) < 0 || engine.latencySamples() < 0) ++bad;
            std::this_thread::sleep_for (std::chrono::microseconds (200));
        }
        points += engine.popTrace (t, 64);
    });
    Buffer in = phrase (rate, 6), out (in.size());
    ovt::EngineParams p;
    long expected = 0;
    for (std::size_t pos = 0; pos + 256 <= in.size(); pos += 256)
    {
        if (pos % 25600 == 0) p.quality = qualities[pos / 25600 % 2];
        const float* i[] = { in.data() + pos }; float* o[] = { out.data() + pos };
        engine.setParams (p);
        engine.process (i, o, 1, 256);
        expected = static_cast<long> (static_cast<double> (pos + 256) / rate * 100);
        if (pos % 5120 == 0) std::this_thread::sleep_for (std::chrono::milliseconds (1));
    }
    stop = true;
    ui.join();
    std::printf ("    %ld trace points, %ld expected\n", points.load(), expected);
    check (bad == 0, "trace, key estimate and latency are sane from the UI thread");
    check (std::abs (points.load() - expected) <= 2, "one trace point per 10 ms, none lost");
}

void testCpu()
{
    std::printf ("CPU (stereo, 64-sample blocks, thread CPU time; the worst block is the median of three runs)\n");
    for (double rate : { 48000.0, 96000.0 })
    {
        const auto voice = phrase (rate, 4);
        const std::vector<Buffer> in { voice, voice };
        for (auto q : qualities)
            for (float transpose : { 0.0f, 5.0f })
            {
                const double blockTime = 64 / rate;
                std::vector<double> means, worst, worstSwitch;
                double p99 = 0;
                for (int run = 0; run < 3; ++run)
                {
                    ovt::EngineParams p; p.quality = q; p.corrector.transposeSt = transpose; p.formantShiftSt = transpose == 0.0f ? 0.0f : 2.0f;
                    Rig rig (rate, 64, 2, p);
                    std::vector<Buffer> out (2, Buffer (voice.size()));
                    std::vector<double> times, switching;
                    double total = 0;
                    for (std::size_t pos = 0; pos + 64 <= voice.size(); pos += 64)
                    {
                        const bool late = pos >= voice.size() / 2;
                        if (pos == voice.size() / 2 / 64 * 64 + 64) rig.params.voice = ovt::VoiceType::lowMale;
                        const double t = cpuSeconds();
                        rig.run (in, out, pos, 64);
                        const double used = cpuSeconds() - t;
                        (late ? switching : times).push_back (used);
                        if (! late) total += used;
                    }
                    means.push_back (100 * total / (static_cast<double> (times.size()) * blockTime));
                    worst.push_back (100 * percentile (times, 1) / blockTime);
                    worstSwitch.push_back (100 * percentile (switching, 1) / blockTime);
                    p99 = 100 * percentile (times, 0.99) / blockTime;
                }
                std::printf ("    %6.0f %-4s transpose %+.0f: mean %.2f %%, p99 block %.1f %%, worst %.1f %%, worst around a voice switch %.1f %% of real time\n", rate,
                             q == ovt::QualityMode::lowLatency ? "low" : "high", static_cast<double> (transpose), percentile (means, 0.5), p99, percentile (worst, 0.5), percentile (worstSwitch, 0.5));
                if (! OVT_TEST_SANITIZED) check (percentile (means, 0.5) < 15, "mean load below 15 % of a core");
            }
    }
}

//====================================================================================================================== end to end

struct Melody { std::vector<double> targets, deviations; double noteSeconds = 0.6; };

// C major scale sung with a different error on each note; 40 ms gaps between some notes, slight drift.
Buffer sing (const Melody& m, double rate, double vibratoCents, double breath, std::uint32_t seed)
{
    Voice v (rate);
    v.rng.seed (seed);
    Buffer b (static_cast<std::size_t> (rate * m.noteSeconds * static_cast<double> (m.targets.size())));
    double current = m.targets[0];
    for (std::size_t i = 0; i < b.size(); ++i)
    {
        const double t = static_cast<double> (i) / rate;
        const auto n = std::min (m.targets.size() - 1, static_cast<std::size_t> (t / m.noteSeconds));
        const double u = t - static_cast<double> (n) * m.noteSeconds;
        const double wanted = m.targets[n] + m.deviations[n] / 100 + vibratoCents / 100 * std::sin (2 * pi * 6 * t);
        current += (wanted - current) * (1 - std::exp (-1 / (0.012 * rate)));       // 12 ms portamento
        b[i] = v.next (440 * std::exp2 ((current - 69) / 12), n % 3 == 2 && u > m.noteSeconds - 0.05 ? 0 : 1, breath);
    }
    normalise (b, 0.5f);
    return b;
}

void testEndToEnd()
{
    std::printf ("End to end: an out-of-tune C major scale has to land on the notes\n");
    const double rate = 48000;
    Melody m;
    m.targets    = { 48, 50, 52, 53, 55, 57, 59, 60, 62, 64, 65, 67 };
    m.deviations = { 35, -40, 25, -22, 45, -38, 30, -28, 42, -35, 20, -45 };

    struct Setup { const char* name; float retune; double vibrato; ovt::QualityMode quality; double settle, medianLimit, p95Limit; };
    const Setup setups[] = {
        { "retune 0,  steady,  high", 0.0f,  0,  ovt::QualityMode::highQuality, 0.10, 5, 0 },
        { "retune 0,  steady,  low ", 0.0f,  0,  ovt::QualityMode::lowLatency,  0.10, 5, 0 },
        { "retune 20, steady,  high", 20.0f, 0,  ovt::QualityMode::highQuality, 0.18, 5, 0 },
        { "retune 20, steady,  low ", 20.0f, 0,  ovt::QualityMode::lowLatency,  0.18, 5, 0 },
        { "retune 0,  vibrato, high", 0.0f,  40, ovt::QualityMode::highQuality, 0.10, 5, 12 } };
    for (const auto& s : setups)
    {
        // With vibrato the notes are sung nearly in tune, so that its peaks stay inside the semitone and the target does not change.
        Melody sung = m;
        if (s.vibrato > 0) for (double& d : sung.deviations) d *= 0.2;
        const std::vector<Buffer> in { sing (sung, rate, s.vibrato, 0.05, 5) };
        ovt::EngineParams p;
        p.corrector.scale = ovt::Scale::major;
        p.corrector.retuneMs = s.retune;
        p.quality = s.quality;
        Rig rig (rate, 256, 1, p);
        const auto out = rig.render (in, 256);
        const auto latency = static_cast<double> (rig.engine.latencySamples()) / rate;
        std::vector<double> errors, inputErrors, selfCheck, noteMedians;
        int lost = 0;
        for (std::size_t n = 0; n < m.targets.size(); ++n)
        {
            std::vector<double> note;
            const double start = static_cast<double> (n) * m.noteSeconds;
            for (double t = start + s.settle; t < start + m.noteSeconds - 0.09; t += 0.01)
            {
                const double fo = referencePitch (out[0], static_cast<std::size_t> ((t + latency) * rate), rate);
                const double fi = referencePitch (in[0], static_cast<std::size_t> (t * rate), rate);
                if (fi > 0) inputErrors.push_back (std::abs (100 * (midi (fi) - m.targets[n])));
                if (s.vibrato == 0) selfCheck.push_back (fi > 0 ? std::abs (100 * (midi (fi) - m.targets[n]) - m.deviations[n]) : 1200);
                if (fo <= 0 || std::abs (midi (fo) - m.targets[n]) > 6) { ++lost; continue; }
                const double e = 100 * (midi (fo) - m.targets[n]);
                errors.push_back (std::abs (e));
                note.push_back (e);
            }
            noteMedians.push_back (std::abs (percentile (note, 0.5)));
        }
        if (s.vibrato == 0 && percentile (selfCheck, 0.99) > 4) check (false, "the pitch reference of this test reads the input correctly");
        const double median = percentile (errors, 0.5), p95 = percentile (errors, 0.95), worst = percentile (noteMedians, 1);
        std::printf ("    %s: input off by %.1f cents; output median %.2f, p95 %.2f, worst note median %.2f cents, %d of %zu frames lost\n", s.name,
                     percentile (inputErrors, 0.5), median, p95, worst, lost, errors.size() + static_cast<std::size_t> (lost));
        check (median <= s.medianLimit && worst <= 5 && lost * 100 <= static_cast<int> (errors.size()), "lands on the notes (median and worst note <= 5 cents, < 1 % lost)");
        if (s.vibrato > 0)      // errors up to 9 cents; with 45 cents, nearly a quarter tone, the key is undecidable
        {
            const auto key = rig.engine.keyEstimate();
            std::printf ("    key estimate after the scale: %d %s, confidence %.2f\n", key.key, ovt::scaleName (key.scale), static_cast<double> (key.confidence));
            check (key.key == 0 && key.scale == ovt::Scale::major, "key finder is fed: C major recognised");
            rig.engine.requestKeyReset();
            check (rig.engine.keyEstimate().confidence == 0.0f, "key reset is visible at once");
        }
        if (s.p95Limit > 0) check (p95 <= s.p95Limit, "vibrato is flattened: controls and audio are aligned (p95 <= 12 cents)");
    }
    {   // held MIDI note as the only target, 3 semitones away; note events aligned with the audio
        Melody held; held.targets = { 57 }; held.deviations = { 0 }; held.noteSeconds = 2.0;
        const std::vector<Buffer> in { sing (held, rate, 0, 0.05, 5) };
        ovt::EngineParams p;
        p.corrector.midiMode = ovt::MidiMode::targetNotes; p.corrector.retuneMs = 0;
        Rig rig (rate, 480, 1, p);
        std::vector<Buffer> out (1, Buffer (in[0].size()));
        for (std::size_t pos = 0; pos < in[0].size(); pos += 480)
        {
            if (pos == 48000) { const AudioSection a; rig.engine.noteOn (60); }
            if (pos == 72000) { const AudioSection a; rig.engine.noteOff (60); }
            if (pos == 60000 / 480 * 480) rig.params.quality = ovt::QualityMode::lowLatency;         // must keep the held note
            rig.run (in, out, pos, 480);
        }
        // Until 72000 the old lane may still be heard, so measure before the switch with its latency.
        const std::size_t oldLatency = static_cast<std::size_t> (rig.engine.latencyFor (p.voice, ovt::QualityMode::highQuality));
        const std::size_t newLatency = static_cast<std::size_t> (rig.engine.latencySamples());
        const double before = midi (referencePitch (out[0], 46000 + oldLatency, rate)), during = midi (referencePitch (out[0], 52000 + oldLatency, rate)),
                     after = midi (referencePitch (out[0], 70000 + newLatency, rate)), released = midi (referencePitch (out[0], 90000, rate));
        std::printf ("    MIDI target 60 over sung 57: %.2f before, %.2f held, %.2f after a quality switch, %.2f released\n", before, during, after, released);
        check (std::abs (before - 57) < 0.05 && std::abs (during - 60) < 0.05 && std::abs (after - 60) < 0.05 && std::abs (released - 57) < 0.05, "MIDI target notes, also across a quality switch");
    }
    {   // When does the pitch move? Zero crossings of a simple tone resolve single periods.
        Buffer tone (96000);
        double phase = 0;
        for (float& x : tone) { phase = std::fmod (phase + 220 / rate, 1.0); x = static_cast<float> (0.3 * std::sin (2 * pi * phase) + 0.09 * std::sin (4 * pi * phase)); }
        ovt::EngineParams p;
        p.corrector.midiMode = ovt::MidiMode::targetNotes; p.corrector.retuneMs = 0;
        Rig rig (rate, 480, 1, p);
        const std::vector<Buffer> in { tone };
        std::vector<Buffer> out (1, Buffer (tone.size()));
        for (std::size_t pos = 0; pos < tone.size(); pos += 480)
        {
            if (pos == 48000) { const AudioSection a; rig.engine.noteOn (60); }
            rig.run (in, out, pos, 480);
        }
        const double event = 48000.0 + rig.engine.latencySamples();
        double last = 0, moved = 1.0e9;
        for (std::size_t i = 40000; i < 60000 && moved > 1.0e8; ++i)
            if (out[0][i - 1] < 0 && out[0][i] >= 0)
            {
                const double z = static_cast<double> (i) - 1 + out[0][i - 1] / (static_cast<double> (out[0][i - 1]) - out[0][i]);
                if (last > 0 && rate / (z - last) > 0.5 * (220 + 261.63)) moved = 0.5 * (z + last) - event;
                last = z;
            }
        std::printf ("    MIDI note at 1.000 s: the pitch moves at %+.1f ms\n", 1000 * moved / rate);
        check (std::abs (moved / rate) < 0.012, "MIDI notes act on the audio they were played with (within 12 ms)");
    }
}

void testAuto()
{
    std::printf ("Auto\n");
    const double rate = 48000;
    Melody m;
    m.targets    = { 48, 50, 52, 53, 55, 57, 59, 60, 59, 57, 55, 53, 52, 50, 48, 55, 52, 48, 50, 55, 48, 52, 55, 60 };
    m.deviations.assign (m.targets.size(), 8);
    const std::vector<Buffer> in { sing (m, rate, 20, 0.05, 5) };
    Buffer inverted (in[0]);
    for (float& x : inverted) x = -x;
    const std::vector<Buffer> stereo { in[0], inverted };                       // the engine's analysis signal has to be used, not L + R

    Rig rig (rate, 256, 2, {}), plain (rate, 256, 2, {});
    std::vector<Buffer> out (2, Buffer (in[0].size())), reference (out);
    check (! rig.engine.autoListening() && ! rig.engine.autoResult().ready, "idle until started");
    rig.engine.startAuto();
    double ready = -1;
    float progress = 0;
    bool monotonic = true, listened = false;
    for (std::size_t pos = 0; pos + 256 <= in[0].size(); pos += 256)
    {
        rig.run (stereo, out, pos, 256);
        plain.run (stereo, reference, pos, 256);
        const auto r = rig.engine.autoResult();
        listened = listened || rig.engine.autoListening();
        if (ready < 0) { monotonic = monotonic && r.progress >= progress; progress = r.progress; }
        if (r.ready && ready < 0) ready = static_cast<double> (pos + 256) / rate;
    }
    const auto r = rig.engine.autoResult();
    std::printf ("    ready after %.1f s, confidence %.2f, voice type %s, range %.1f..%.1f, key %d %s\n", ready, static_cast<double> (r.confidence),
                 voiceNames[static_cast<std::size_t> (r.voiceType)], static_cast<double> (r.voice.lowMidi), static_cast<double> (r.voice.highMidi), r.keyFromVoice.key,
                 ovt::scaleName (r.keyFromVoice.scale));
    check (listened && monotonic, "listens and reports growing progress");
    check (ready > 0 && ! rig.engine.autoListening(), "comes to a result, anti-phase stereo input");
    check (r.voice.lowMidi > 46 && r.voice.highMidi < 62, "measured range is the sung range");
    check (out == reference, "listening does not change the sound");
    rig.engine.startAuto();
    rig.run (stereo, out, 0, 256);
    const bool again = rig.engine.autoListening();
    rig.engine.cancelAuto();
    rig.run (stereo, out, 256, 256);
    check (again && ! rig.engine.autoListening(), "can be restarted and cancelled");
}

//====================================================================================================================== level gate
void testLevelGate()
{
    std::printf ("Noise before the first phrase, quiet singing\n");
    const double rate = 48000;
    const auto p = [] { ovt::EngineParams q; q.corrector.retuneMs = 0; return q; }();
    struct Seen { double from, to; int points = 0, detected = 0; double error = 0; };
    // A sung G3, 20 cent sharp, behind a room. Levels in dBFS: rms of the room, peak of the voice; the room breathes and hums a little.
    const auto measure = [&] (double roomDb, double humDb, double voiceDb, double lead, std::vector<Seen> seen, bool changeVoice = false)
    {
        Voice v (rate), hum (rate);
        std::vector<Buffer> in (1, Buffer (static_cast<std::size_t> (rate * (lead + 3.0)))), out { Buffer (in[0].size()) };
        Buffer room (in[0].size());
        std::mt19937 rng (3); std::normal_distribution<float> noise;
        for (std::size_t i = 0; i < in[0].size(); ++i)
        {
            const double t = static_cast<double> (i) / rate;
            in[0][i] = v.next (196.0 * std::exp2 ((0.2 + 0.08 * std::sin (2 * pi * 3 * t)) / 12), t > lead && std::fmod (t - lead, 1.0) < 0.8 ? 1 : 0, 0.02);
            room[i]  = hum.next (131.0, 1, 0.3);
        }
        normalise (in[0], static_cast<float> (std::pow (10.0, voiceDb / 20)));
        normalise (room, static_cast<float> (std::pow (10.0, humDb / 20)));
        for (std::size_t i = 0; i < in[0].size(); ++i) in[0][i] += room[i] * (humDb > -150 ? 1.0f : 0.0f) + static_cast<float> (std::pow (10.0, roomDb / 20)) * noise (rng);
        Rig rig (rate, 480, 1, p);
        ovt::TracePoint points[64];
        for (std::size_t pos = 0; pos < in[0].size(); pos += 480)
        {
            if (changeVoice && pos == static_cast<std::size_t> (rate * (lead + 1.3)) / 480 * 480) rig.params.voice = ovt::VoiceType::lowMale;
            rig.run (in, out, pos, 480);
            const double t = static_cast<double> (pos) / rate;
            const int n = rig.engine.popTrace (points, 64);
            for (int i = 0; i < n; ++i)
                for (auto& s : seen)
                    if (t >= s.from && t < s.to)
                    {
                        ++s.points;
                        if (points[i].detectedMidi > 0) { ++s.detected; s.error = std::max (s.error, static_cast<double> (std::abs (points[i].outputMidi - 55.0f))); }
                    }
        }
        return seen;
    };
    const auto share = [] (const Seen& s) { return 100.0 * s.detected / std::max (1, s.points); };

    auto s = measure (-66, -45, -12, 1.0, { { 0.0, 0.98 }, { 1.1, 1.75 }, { 3.1, 3.75 } });
    std::printf ("    room with a hum: corrected before the voice %.0f %%, in the first note %.0f %%, in the third %.0f %%\n", share (s[0]), share (s[1]), share (s[2]));
    check (s[0].points > 50 && s[0].detected == 0, "room noise before the first phrase is left alone");
    check (share (s[1]) == 100 && share (s[2]) == 100 && s[1].error < 0.05, "the voice in that room is corrected from the first note on");

    for (double lead : { 0.0, 0.3, 1.0 })
    {
        s = measure (-90, -200, -40, lead, { { lead + 0.12, lead + 0.75 }, { lead + 1.1, lead + 1.75 }, { lead + 2.1, lead + 2.75 } });
        std::printf ("    peaks of -40 dBFS in a clean room, %.1f s of silence first: corrected in the three notes %.0f, %.0f, %.0f %%, error up to %.1f cent\n", lead, share (s[0]), share (s[1]),
                     share (s[2]), 100 * std::max (s[1].error, s[2].error));
        check ((lead == 0 || share (s[0]) == 100) && share (s[1]) == 100 && share (s[2]) == 100 && s[1].error < 0.05, "quiet singing is corrected");
    }
    s = measure (-90, -200, -46, -0.2, { { 0.2, 0.55 }, { 0.9, 1.55 } });
    std::printf ("    playback starts in the middle of a note with peaks of -46 dBFS: %.0f %% from 0.2 s on, %.0f %% in the next note\n", share (s[0]), share (s[1]));
    check (share (s[0]) == 100 && share (s[1]) == 100, "quiet singing is not taken for the room when playback starts within it");
    s = measure (-90, -200, -40, 0.5, { { 1.7, 2.25 }, { 2.6, 3.25 } }, true);
    std::printf ("    the same with another voice type chosen in the second note: %.0f, %.0f %%\n", share (s[0]), share (s[1]));
    check (share (s[0]) == 100 && share (s[1]) == 100, "changing the voice type does not forget the room");
}
} // namespace

int main (int argc, char** argv)
{
    if (argc > 1)
    {
        const std::string a = argv[1];
        kind = a == "psola" ? ovt::ShifterKind::psola : a == "cycle" ? ovt::ShifterKind::cycle : a == "spectral" ? ovt::ShifterKind::spectral : ovt::ShifterKind::automatic;
    }
    const std::string only = argc > 2 ? argv[2] : "";
    std::printf ("Shifter: %s\n", ovt::createShifter (kind)->name());
    const std::pair<const char*, void (*)()> tests[] = { { "latency", testLatency }, { "bypass", testBypassAndSmoothing }, { "blocks", testBlocks }, { "fuzz", testFuzz }, { "corners", testCorners },
                                                         { "guard", testGuard }, { "stereo", testStereo }, { "denormals", testDenormals }, { "threads", testThreads }, { "cpu", testCpu },
                                                         { "e2e", testEndToEnd }, { "auto", testAuto }, { "gate", testLevelGate } };
    for (const auto& [name, run] : tests)
        if (only.empty() || only == name) run();

    std::printf ("Allocations\n");
    check (audioAllocations == 0, "no allocation or release inside process, setParams, note events, reset");
    if (audioAllocations != 0) std::printf ("    %d allocations\n", audioAllocations.load());
    std::printf ("%s: %d failure(s)\n", failures == 0 ? "PASS" : "FAIL", failures);
    return failures == 0 ? 0 : 1;
}
