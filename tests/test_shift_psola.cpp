// Stand-alone test and measurement program for the PSOLA shifter. Exit code 0 = every hard requirement held.
// Usage: test_shift_psola            all checks
//        test_shift_psola wav DIR    additionally writes input/output pairs as 32-bit float WAV
#include "Sanitized.h"
#include "../dsp/shift_psola/PsolaShifter.h"
#include <chrono>
#include <complex>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <new>
#include <string>
#include <vector>

static std::atomic<long> gAllocs { 0 };
#if ! defined(__SANITIZE_ADDRESS__) && ! defined(OVT_NO_NEW_HOOK)
#if defined(__GNUC__)
#define OVT_NOINLINE __attribute__ ((noinline))      // keeps g++ from pairing the inlined malloc with delete
#else
#define OVT_NOINLINE
#endif
OVT_NOINLINE void* operator new (std::size_t n) { ++gAllocs; if (void* p = std::malloc (n ? n : 1)) return p; throw std::bad_alloc(); }
OVT_NOINLINE void operator delete (void* p) noexcept { std::free (p); }
OVT_NOINLINE void operator delete (void* p, std::size_t) noexcept { std::free (p); }
#endif

namespace
{
using namespace ovt;
using cd = std::complex<double>;
constexpr double kPi = 3.14159265358979323846;
using Vec = std::vector<float>;
int failures = 0;

void check (bool ok, const char* what, double value, double limit)
{
    if (! ok) { ++failures; std::printf ("  FAIL  %s: %.3f (limit %.3f)\n", what, value, limit); }
}

struct Rng
{
    uint32_t s = 12345;
    double uni()  { s = s * 1664525u + 1013904223u; return double (s >> 8) / 16777216.0; }
    double gauss() { double a = 0; for (int i = 0; i < 12; ++i) a += uni(); return a - 6.0; }
};

//====================================================================== synthetic voice
struct Vowel { double f[5], b[5]; };
const Vowel vA { { 730, 1090, 2440, 3400, 4500 }, { 80, 90, 120, 160, 220 } };
const Vowel vI { { 290, 2250, 2950, 3500, 4600 }, { 60, 90, 130, 170, 220 } };
const Vowel vU { { 320,  800, 2240, 3300, 4400 }, { 60, 80, 120, 170, 220 } };

// Minimum-phase voice spectrum: glottal tilt, five formants, gentle floor for the upper range.
cd voiceSpectrum (const Vowel& v, double f)
{
    const cd j (0, 1);
    cd h = 1.0 / (1.0 + j * f / 250.0);
    for (int i = 0; i < 5; ++i)
        h *= v.f[i] * v.f[i] / (v.f[i] * v.f[i] - f * f + j * f * v.b[i]);
    cd floor = 0.02 / (1.0 + j * f / 9000.0);          // keeps 5..16 kHz alive like a real close-miked voice
    return h + floor * std::exp (-j * f * 1.0e-5);
}

struct Synth
{
    double sr = 48000, seconds = 1.5;
    const Vowel* vowel = &vA;
    std::function<double (double)> f0 = [] (double) { return 200.0; };  // 0 = unvoiced
    double jitterPct = 0, shimmerPct = 0, noiseDb = -200, formantScale = 1.0, level = 0.2;
    uint32_t seed = 1;
    mutable double gain = 0;      // fixed by the first make(), so that copies share the input's scale

    // Harmonic sum with exact phase; `ratio(t)` scales the pitch, giving the ideal shifter output.
    Vec make (std::function<double (double)> ratio = [] (double) { return 1.0; }) const
    {
        const int n = int (seconds * sr);
        Vec y (size_t (n), 0.0f);
        Rng r; r.s = seed * 7919u + 17u;
        double phase = 0, jit = 1, shim = 1, jitN = 1, shimN = 1, env = 0;
        std::vector<cd> amp;
        for (int i = 0; i < n; ++i)
        {
            const double t = i / sr, base = f0 (t);
            env += ((base > 0 ? 1.0 : 0.0) - env) * (1.0 - std::exp (-1.0 / (0.006 * sr)));
            const double f = (base > 0 ? base : 200.0) * ratio (t);
            if (i % 32 == 0)
            {
                amp.clear();
                for (int m = 1; m * f < std::min (0.46 * sr, 19000.0); ++m)
                    amp.push_back (voiceSpectrum (*vowel, m * f / formantScale) * std::sqrt (f / 200.0));
            }
            const double w = phase - std::floor (phase);
            const double fj = f * (jit + (jitN - jit) * w), a = shim + (shimN - shim) * w;
            if (env > 1e-4)
            {
                double s = 0;
                const cd rot = std::polar (1.0, 2 * kPi * phase); cd z = rot;
                for (auto& h : amp) { s += (h * z).real(); z *= rot; }
                y[size_t (i)] = float (s * env * a);
            }
            const double before = std::floor (phase);
            phase += fj / sr;
            if (std::floor (phase) != before)
            {
                jit = jitN; shim = shimN;
                jitN = 1 + 0.01 * jitterPct * r.gauss(); shimN = 1 + 0.01 * shimmerPct * r.gauss();
            }
        }
        double e = 0; for (float v : y) e += double (v) * double (v);
        if (gain <= 0) gain = level / std::sqrt (e / n + 1e-20);
        for (auto& v : y) v = float (v * gain);
        if (noiseDb > -150)
        {
            double lp = 0; const double gn = level * std::pow (10.0, noiseDb / 20);
            for (auto& v : y) { const double w = r.gauss(); lp += 0.25 * (w - lp); v += float (gn * (0.4 * w + 1.2 * (w - lp)) * 0.7); }
        }
        return y;
    }
};

//====================================================================== driving a shifter
struct Run
{
    double sr = 48000;
    VoiceType voice = VoiceType::altoTenor;
    QualityMode quality = QualityMode::highQuality;
    int lag = 480, block = 256;
    std::function<double (double)> f0, ratio = [] (double) { return 1.0; }, formant = [] (double) { return 1.0; };
    int latency = 0;

    // Output is already moved back by the latency: out[i] belongs to in[i].
    std::vector<Vec> go (const std::vector<Vec>& in, const std::vector<int>* blocks = nullptr)
    {
        auto s = makePsolaShifter();
        s->setVoiceType (voice); s->setQuality (quality);
        s->prepare (sr, 4096, int (in.size()));
        s->setControlLag (lag);
        latency = s->latencySamples();
        const int n = int (in[0].size()), total = n + latency;
        std::vector<Vec> x = in, y (in.size(), Vec (size_t (total)));
        for (auto& v : x) v.resize (size_t (total), 0.0f);
        std::vector<ShiftFrame> fr (static_cast<size_t> (total));
        for (int i = 0; i < total; ++i)
        {
            const double t = std::max (0, i - lag) / sr;
            fr[size_t (i)] = { float (f0 (t)), float (ratio (t)), float (formant (t)) };
        }
        size_t bi = 0;
        for (int p = 0; p < total; )
        {
            const int m = std::min (total - p, blocks ? (*blocks)[bi++ % blocks->size()] : block);
            const float* ip[2]; float* op[2];
            for (size_t c = 0; c < in.size(); ++c) { ip[c] = x[c].data() + p; op[c] = y[c].data() + p; }
            const long before = gAllocs.load();
            s->process (ip, op, int (in.size()), m, fr.data() + p);
            if (gAllocs.load() != before) { ++failures; std::printf ("  FAIL  allocation inside process\n"); }
            p += m;
        }
        for (auto& v : y) v.erase (v.begin(), v.begin() + latency);
        return y;
    }
    Vec mono (const Vec& in) { return go ({ in })[0]; }
};

//====================================================================== measurement
double rms (const Vec& x, int a, int b) { double e = 0; for (int i = a; i < b; ++i) e += double (x[size_t (i)]) * double (x[size_t (i)]); return std::sqrt (e / std::max (1, b - a)); }
double dB (double a) { return 20 * std::log10 (std::max (a, 1e-12)); }
double nullDb (const Vec& a, const Vec& b, int from, int to)
{
    Vec d (a.size()); for (size_t i = 0; i < a.size(); ++i) d[i] = a[i] - b[i];
    return dB (rms (d, from, to) / rms (b, from, to));
}
double percentile (std::vector<double> v, double p) { if (v.empty()) return 0; std::sort (v.begin(), v.end()); return v[size_t (p * double (v.size() - 1))]; }

double deviation (const std::vector<double>& v)
{
    double mean = 0, e = 0;
    for (double q : v) mean += q;
    mean /= double (v.size());
    for (double q : v) e += (q - mean) * (q - mean);
    return std::sqrt (e / double (v.size()));
}

struct Track { double centsMedian = 0, centsP95 = 0, residueDb = 0, envDb = 0, roughDb = 0, hfDb = 0, bias = 0; };

/*  Heterodynes the signal with the known target phase. Each harmonic becomes a slowly varying complex amplitude:
    its rotation is the pitch error, its scatter the inharmonic residue, its mean size the spectral envelope. */
Track analyse (const Vec& x, double sr, std::function<double (double)> target, const Vowel& v, double beta, double t0, double t1)
{
    std::vector<double> ph (x.size() + 1);
    for (size_t i = 0; i < x.size(); ++i) ph[i + 1] = ph[i] + target (double (i) / sr) / sr;
    const int hop = int (0.005 * sr);
    std::vector<std::vector<cd>> c;
    std::vector<double> level;
    double fMean = 0; int nh = 0;
    for (int i = int (t0 * sr); i < int (t1 * sr); i += hop, ++nh) fMean += target (i / sr);
    fMean /= nh;
    const int M = std::max (1, int (std::min (5000.0, 0.45 * sr) / fMean));
    for (int i = int (t0 * sr); i < int (t1 * sr); i += hop)
    {
        const double f = target (i / sr);
        const int h = int (2.5 * sr / f);
        std::vector<cd> a (size_t (M), 0.0); double ws = 0, e = 0;
        for (int k = -h; k <= h; ++k)
        {
            const int q = i + k; if (q < 0 || q >= int (x.size())) continue;
            const double w = 0.5 + 0.5 * std::cos (kPi * k / (h + 1.0)), s = double (x[size_t (q)]);
            ws += w; e += w * s * s;
            const cd rot = std::polar (1.0, -2 * kPi * ph[size_t (q)]); cd z = rot;
            for (auto& am : a) { am += w * s * z; z *= rot; }
        }
        for (auto& am : a) am *= 2.0 / ws;
        c.push_back (a); level.push_back (10 * std::log10 (e / ws + 1e-20));
    }
    Track r;
    std::vector<double> cents;
    for (size_t k = 1; k < c.size(); ++k)
    {
        double num = 0, den = 0;
        for (int m = 0; m < M; ++m)
        {
            const cd p = c[k][size_t (m)] * std::conj (c[k - 1][size_t (m)]);
            num += std::abs (p) * (m + 1) * std::arg (p); den += std::abs (p) * (m + 1) * (m + 1);
        }
        const double df = num / (den + 1e-30) / (2 * kPi) * sr / hop;
        cents.push_back (1200 * std::log2 (std::max (0.1, 1 + df / target (t0 + double (k) * hop / sr))));
    }
    std::vector<double> ac = cents; for (auto& q : ac) q = std::abs (q);
    r.bias = percentile (cents, 0.5); r.centsMedian = std::abs (r.bias); r.centsP95 = percentile (ac, 0.95);
    double sig = 0, res = 0; std::vector<double> diff;
    for (int m = 0; m < M; ++m)
    {
        double p = 0, d = 0; const size_t um = size_t (m);
        for (size_t k = 0; k < c.size(); ++k)
        {
            p += std::norm (c[k][um]);
            if (k > 0 && k + 1 < c.size()) d += std::norm (c[k][um] - 0.5 * (c[k - 1][um] + c[k + 1][um])) / 1.5;
        }
        p /= double (c.size()); d /= double (c.size() - 2);
        sig += p; res += d;
        const double fr = (m + 1) * fMean;
        if (fr > 100) diff.push_back (10 * std::log10 (p + 1e-20) - 20 * std::log10 (std::abs (voiceSpectrum (v, fr / beta))));
    }
    r.residueDb = 10 * std::log10 (res / sig + 1e-20);
    r.envDb = deviation (diff);
    r.roughDb = deviation (level);
    return r;
}

double bandDb (const Vec& x, double sr, double f0, double f1, int a, int b)       // mean power in a band, Goertzel-free DFT frames
{
    const int N = 512; double e = 0; int cnt = 0;
    for (int p = a; p + N < b; p += 200)
        for (int k = int (f0 / sr * N); k <= int (f1 / sr * N) && k < N / 2; ++k)
        {
            cd s = 0; const cd rot = std::polar (1.0, -2 * kPi * k / N); cd z = 1;
            for (int i = 0; i < N; ++i) { s += double (x[size_t (p + i)]) * (0.5 - 0.5 * std::cos (2 * kPi * i / N)) * z; z *= rot; }
            e += std::norm (s); ++cnt;
        }
    return 10 * std::log10 (e / std::max (1, cnt) + 1e-20);
}

// Loudest 0.5 ms burst of the third difference: clicks stand out there.
double burst (const Vec& x, double sr, int a, int b, double* when = nullptr)
{
    const int w = std::max (4, int (0.0005 * sr)); double run = 0, best = 0; std::vector<double> d (size_t (b - a));
    for (int i = a; i < b; ++i)
    {
        const auto u = size_t (i);
        const double v = i < 3 ? 0 : double (x[u]) - 3 * double (x[u - 1]) + 3 * double (x[u - 2]) - double (x[u - 3]);
        d[size_t (i - a)] = v * v; run += v * v; if (i - a >= w) run -= d[size_t (i - a - w)];
        if (run > best) { best = run; if (when != nullptr) *when = i / sr; }
    }
    return 10 * std::log10 (best + 1e-20);
}
double crest (const Vec& x, int a, int b) { double p = 0; for (int i = a; i < b; ++i) p = std::max (p, std::abs (double (x[size_t (i)]))); return dB (p / rms (x, a, b)); }

void writeWav (const std::string& path, const std::vector<Vec>& x, double sr)
{
    FILE* f = std::fopen (path.c_str(), "wb"); if (! f) return;
    const uint32_t ch = uint32_t (x.size()), n = uint32_t (x[0].size()), bytes = n * ch * 4;
    auto u32 = [&] (uint32_t v) { std::fwrite (&v, 4, 1, f); }; auto u16 = [&] (uint32_t v) { const uint16_t s = uint16_t (v); std::fwrite (&s, 2, 1, f); };
    std::fwrite ("RIFF", 4, 1, f); u32 (36 + bytes); std::fwrite ("WAVEfmt ", 8, 1, f); u32 (16); u16 (3); u16 (ch);
    u32 (uint32_t (sr)); u32 (uint32_t (sr) * ch * 4); u16 (ch * 4); u16 (32); std::fwrite ("data", 4, 1, f); u32 (bytes);
    for (uint32_t i = 0; i < n; ++i) for (auto& c : x) std::fwrite (&c[i], 4, 1, f);
    std::fclose (f);
}

const char* qn (QualityMode q) { return q == QualityMode::highQuality ? "HQ" : "LL"; }
const char* vn (VoiceType v) { static const char* n[] = { "soprano", "altoTenor", "lowMale", "instrument", "bassInstr" }; return n[int (v)]; }
double st (double s) { return std::exp2 (s / 12.0); }

//====================================================================== sections
struct Case { const char* name; VoiceType voice; double f0; const Vowel* v; double vibCents, jitter, shimmer, noiseDb; };
const Case cases[] = {
    { "tenor a  200 clean",     VoiceType::altoTenor, 200, &vA, 0, 0, 0, -200 },
    { "tenor a  147 vibrato",   VoiceType::altoTenor, 147, &vA, 60, 0, 0, -200 },
    { "alto  i  330 jit+noise", VoiceType::altoTenor, 330, &vI, 40, 0.4, 2, -35 },
    { "alto  a  105 low clean", VoiceType::altoTenor, 105, &vA, 0, 0, 0, -200 },
    { "male  u   82 jit+noise", VoiceType::lowMale,    82, &vU, 20, 0.4, 2, -40 },
    { "sopr  a  700 vibrato",   VoiceType::soprano,   700, &vA, 60, 0, 0, -200 },
};

void quality()
{
    std::printf ("\n== steady / vibrato vowels: pitch error, residue, envelope, roughness (ideal = resynthesis at the target pitch)\n");
    std::printf ("%-24s %-3s %6s %6s | %6s %6s | %7s %7s | %6s %6s | %5s | %6s %6s\n", "case", "q", "shift", "fmt",
                 "med ct", "p95 ct", "resid", "ideal", "env dB", "ideal", "lvl", "rough", "crest");
    struct S { double shift, fmt; bool follow; };
    const S list[] = { { 0.3, 1, false }, { -1, 1, false }, { 1, 1, false }, { 2, 1, false }, { -2, 1, false }, { 5, 1, false }, { -5, 1, false },
                       { 12, 1, false }, { -12, 1, false }, { 2, 0.8, false }, { 2, 1.25, false }, { -2, 1, true }, { 5, 1, true }, { 0, 1.25, false } };
    for (auto q : { QualityMode::highQuality, QualityMode::lowLatency })
        for (auto& c : cases)
            for (auto& s : list)
            {
                const double r = st (s.shift), beta = s.follow ? r : s.fmt;
                auto f0 = [&] (double t) { return c.f0 * std::exp2 (c.vibCents / 1200 * std::sin (2 * kPi * 5.5 * t)); };
                Synth sy; sy.vowel = c.v; sy.f0 = f0; sy.jitterPct = c.jitter; sy.shimmerPct = c.shimmer; sy.noiseDb = c.noiseDb; sy.seconds = 1.3;
                const Vec in = sy.make();
                Synth si = sy; si.formantScale = beta;
                const Vec ideal = si.make ([&] (double) { return r; });
                Run run; run.voice = c.voice; run.quality = q; run.f0 = f0; run.ratio = [&] (double) { return r; }; run.formant = [&] (double) { return beta; };
                const Vec out = run.mono (in);
                auto target = [&] (double t) { return f0 (t) * r; };
                const Track a = analyse (out, 48000, target, *c.v, beta, 0.3, 1.1), b = analyse (ideal, 48000, target, *c.v, beta, 0.3, 1.1);
                const int i0 = 14400, i1 = 52800;
                std::printf ("%-24s %-3s %6.1f %6.2f | %6.2f %6.2f | %7.1f %7.1f | %6.2f %6.2f | %5.1f | %6.2f %+6.1f\n", c.name, qn (q), s.shift, beta,
                             a.centsMedian, a.centsP95, a.residueDb, b.residueDb, a.envDb, b.envDb, dB (rms (out, i0, i1) / rms (ideal, i0, i1)),
                             a.roughDb, crest (out, i0, i1) - crest (ideal, i0, i1));
                check (a.centsMedian <= 2.0, "median pitch error in cents", a.centsMedian, 2.0);
            }
}

void unity()
{
    std::printf ("\n== transparency (null against the delayed input, dB)\n");
    for (auto q : { QualityMode::highQuality, QualityMode::lowLatency })
        for (auto& c : cases)
        {
            Synth sy; sy.vowel = c.v; sy.jitterPct = c.jitter; sy.shimmerPct = c.shimmer; sy.noiseDb = c.noiseDb;
            sy.f0 = [&] (double t) { return t < 0.2 || (t > 0.8 && t < 0.95) ? 0.0 : c.f0 * std::exp2 (c.vibCents / 1200 * std::sin (2 * kPi * 5.5 * t)); };
            const Vec in = sy.make();
            Run run; run.voice = c.voice; run.quality = q; run.f0 = sy.f0;
            const double n1 = nullDb (run.mono (in), in, 0, int (in.size()));
            // a shift that ends: how long until the path is a pure delay again
            run.ratio = [] (double t) { return t < 0.4 ? 1.03 : 1.0; }; sy.f0 = run.f0 = [&] (double) { return c.f0; }; sy.seconds = 3.0;
            const Vec in2 = sy.make();
            const double n2 = nullDb (run.mono (in2), in2, int (2.6 * 48000), int (3.0 * 48000));
            run.ratio = [] (double) { return st (3); };
            Rng r; Vec noise (48000); for (auto& v : noise) v = float (0.1 * r.gauss());
            run.f0 = [] (double) { return 0.0; };
            const double n3 = nullDb (run.mono (noise), noise, 0, 48000);
            std::printf ("%-24s %-3s unity %7.1f   2.2 s after a shift %7.1f   unvoiced noise at +3 st %7.1f\n", c.name, qn (q), n1, n2, n3);
            check (n1 < -40, "unity null", n1, -40); check (n3 < -40, "unvoiced null", n3, -40);
        }
}

void clicks()
{
    std::printf ("\n== clicks: loudest 0.5 ms burst of the 3rd difference, dB relative to the input's own loudest pulse; pitch p95 in brackets: ideal output\n");
    struct K { const char* name; std::function<double (double)> f0, f0Seen, ratio, formant; double limit; };
    auto one = [] (double) { return 1.0; };
    auto steady = [] (double) { return 180.0; };
    auto jump = [] (double t) { return t < 0.5 ? 165.0 : t < 0.9 ? 247.0 : 330.0; };
    auto glide = [] (double t) { return 140 * std::exp2 (std::min (1.0, t / 1.2)); };
    auto toggle = [] (double t) { return std::fmod (t, 0.13) < 0.08 ? 190.0 : 0.0; };
    auto noiseF0 = [] (double t) { Rng r; r.s = uint32_t (t / 0.004) * 2654435761u; for (int i = 0; i < 3; ++i) r.uni();
                                   const double u = r.uni(); return u < 0.06 ? 360.0 : u < 0.12 ? 90.0 : u < 0.16 ? 0.0 : u < 0.2 ? 60 + 700 * r.uni() : 180.0 * (1 + 0.004 * r.gauss()); };
    const K list[] = {
        { "ratio steps 0.5..2 every 60 ms", steady, steady, [] (double t) { return st (double (int (t / 0.06) * 7 % 25) - 12); }, one, 8 },
        { "ratio steps +-1 st every 100 ms", steady, steady, [] (double t) { return st (double (int (t / 0.1) % 3) - 1); }, one, 6 },
        { "note jumps, corrected -40 ct", jump, jump, [] (double) { return st (-0.4); }, one, 6 },
        { "octave glide, stepped target", glide, glide, [glide] (double t) { const double m = 69 + 12 * std::log2 (glide (t) / 440); return st (std::round (m) - m); }, one, 6 },
        { "voicing toggles, +2 st", toggle, toggle, [] (double) { return st (2); }, one, 6 },
        { "corrupted f0, +1 st", steady, noiseF0, [] (double) { return st (1); }, one, 6 },
        { "corrupted f0, unity", steady, noiseF0, one, one, 3 },
        { "formant sweep 0.6..1.6", steady, steady, [] (double) { return st (1); }, [] (double t) { return std::exp2 (0.7 * std::sin (6 * t)); }, 9 },
    };
    for (auto q : { QualityMode::highQuality, QualityMode::lowLatency })
        for (auto& k : list)
        {
            Synth sy; sy.f0 = k.f0; sy.noiseDb = -60;
            const Vec in = sy.make(), ideal = sy.make (k.ratio);
            Run run; run.quality = q; run.f0 = k.f0Seen; run.ratio = k.ratio; run.formant = k.formant;
            const Vec out = run.mono (in);
            const int a = 4800, b = int (in.size()) - 2400;
            double when = 0;
            const double ref = burst (in, 48000, a, b), o = burst (out, 48000, a, b, &when);
            const Track tr = analyse (out, 48000, [&] (double t) { return std::max (80.0, k.f0 (t)) * k.ratio (t); }, vA, 1, 0.2, 1.4);
            const Track ti = analyse (ideal, 48000, [&] (double t) { return std::max (80.0, k.f0 (t)) * k.ratio (t); }, vA, 1, 0.2, 1.4);
            std::printf ("%-34s %-3s burst %+6.1f at %.3f s   pitch med %5.2f p95 %6.2f (%.2f) ct\n", k.name, qn (q), o - ref, when, tr.centsMedian, tr.centsP95, ti.centsP95);
            check (o - ref < k.limit, k.name, o - ref, k.limit);
        }
}

// Conditions closer to a recording: jitter, shimmer, breath, a small room, a detector that is late and noisy.
void adverse()
{
    std::printf ("\n== adverse input: inharmonic residue of the output minus that of the input, dB (and output pitch p95 in cents)\n");
    const char* names[] = { "jitter+shimmer", "breath -20 dB", "small room", "noisy f0, 3 % octave errors" };
    for (int mode = 0; mode < 4; ++mode)
        for (double f : { 120.0, 200.0, 330.0 })
            for (auto q : { QualityMode::highQuality, QualityMode::lowLatency })
            {
                std::printf ("%-28s %3.0f Hz %-3s", names[mode], f, qn (q));
                auto f0 = [&] (double t) { return f * std::exp2 (30.0 / 1200 * std::sin (2 * kPi * 5.5 * t)); };
                Synth sy; sy.f0 = f0; sy.seconds = 1.2; sy.jitterPct = 0.3; sy.shimmerPct = 2; sy.noiseDb = mode == 1 ? -20 : -40;
                Vec in = sy.make();
                if (mode == 2)
                {
                    Vec d = in; const int del[] = { 1433, 2211, 3571, 5003, 7001, 9001 };
                    for (int k = 0; k < 6; ++k)
                        for (size_t i = size_t (del[k]); i < in.size(); ++i) d[i] += float (0.3 * std::pow (0.75, k)) * in[i - size_t (del[k])];
                    in = d;
                }
                const double ref = analyse (in, 48000, f0, vA, 1, 0.4, 1.0).residueDb;
                for (double s : { -5.0, -2.0, -1.0, 0.3, 1.0, 2.0, 5.0 })
                {
                    const double r = st (s);
                    Run run; run.quality = q; run.lag = 600; run.f0 = f0; run.ratio = [&] (double) { return r; };
                    if (mode == 3) run.f0 = [&] (double t) { Rng g; g.s = uint32_t (t / 0.0015) * 2654435761u; g.uni(); g.uni();
                                                             return f0 (t) * (1 + 0.004 * g.gauss()) * (g.uni() < 0.03 ? 2 : 1); };
                    const Track a = analyse (run.mono (in), 48000, [&] (double t) { return f0 (t) * r; }, vA, 1, 0.4, 1.0);
                    std::printf ("  %+.1f st %+5.1f (%4.1f)", s, a.residueDb - ref, a.centsP95);
                    if (std::abs (s) <= 2) check (a.residueDb - ref < 6, "added residue", a.residueDb - ref, 6);
                }
                std::printf ("\n");
            }
}

void highFrequencies()
{
    std::printf ("\n== 5-16 kHz level, output minus ideal, dB (breathy voice, noise at -25 dB)\n");
    for (double s : { -5.0, -2.0, -1.0, 0.3, 1.0, 2.0, 5.0 })
        for (bool breathy : { false, true })
        {
            Synth sy; sy.noiseDb = breathy ? -25 : -200;
            Run run; run.f0 = sy.f0; run.ratio = [&] (double) { return st (s); };
            const Vec in = sy.make(), id = sy.make (run.ratio), out = run.mono (in);
            const double d = bandDb (out, 48000, 5000, 16000, 14400, 60000) - bandDb (id, 48000, 5000, 16000, 14400, 60000);
            std::printf ("  shift %+4.1f  %-8s %+5.2f\n", s, breathy ? "breathy" : "clean", d);
            check (std::abs (d) < 3, "HF level", d, 3);
        }
}

void contract()
{
    std::printf ("\n== contract: latency, block invariance, stereo, aliasing buffers, abuse\n");
    for (double sr : { 44100.0, 48000.0, 96000.0, 192000.0 })
        for (auto v : { VoiceType::soprano, VoiceType::altoTenor, VoiceType::lowMale, VoiceType::instrument, VoiceType::bassInstrument })
        {
            auto s = makePsolaShifter(); s->prepare (sr, 512, 1); s->setVoiceType (v);
            s->setQuality (QualityMode::lowLatency);  const double ll = 1000 * s->latencySamples() / sr;
            s->setQuality (QualityMode::highQuality); const double hq = 1000 * s->latencySamples() / sr;
            if (sr == 48000.0) std::printf ("  latency %-10s low %5.1f ms   high %5.1f ms\n", vn (v), ll, hq);
            const double lim = 1500.0 / double (rangeFor (v).minHz) + 3;
            check (ll <= lim, "low latency", ll, lim);
        }
    // timing: an isolated click in unvoiced material must land exactly at the reported latency
    for (auto q : { QualityMode::highQuality, QualityMode::lowLatency })
    {
        Vec x (9600, 0.0f); x[4000] = 1.0f;
        Run r; r.quality = q; r.f0 = [] (double) { return 0.0; };
        const Vec y = r.mono (x); const auto p = std::max_element (y.begin(), y.end()) - y.begin();
        check (p == 4000, "impulse position", double (p), 4000);
    }
    double worst = -300, stereo = 0;
    for (double sr : { 44100.0, 96000.0 })
        for (auto q : { QualityMode::highQuality, QualityMode::lowLatency })
        {
            Synth sy; sy.sr = sr; sy.seconds = 0.8; sy.noiseDb = -40; sy.f0 = [] (double t) { return std::fmod (t, 0.3) < 0.22 ? 150 + 200 * t : 0.0; };
            const Vec m = sy.make(); Vec inv = m; for (auto& s : inv) s *= -0.5f;
            Run r; r.sr = sr; r.quality = q; r.f0 = sy.f0; r.ratio = [] (double t) { return st (3 * std::sin (9 * t)); };
            r.formant = [] (double t) { return t < 0.4 ? 1.0 : 1.2; };
            r.block = 4096; const auto a = r.go ({ m, inv });
            const std::vector<int> odd { 1, 7, 64, 333, 2, 1024, 15, 4096 };
            const auto b = r.go ({ m, inv }, &odd);
            worst = std::max (worst, nullDb (b[0], a[0], 0, int (m.size())));
            for (size_t i = 0; i < m.size(); ++i) stereo = std::max (stereo, std::abs (double (a[1][i]) + 0.5 * double (a[0][i])));
        }
    std::printf ("  block partitioning: %.1f dB   anti-phase stereo pair, max deviation: %.2g\n", worst, stereo);
    check (worst < -100, "block invariance", worst, -100); check (stereo < 1e-5, "stereo coherence", stereo, 1e-5);

    // switching voice type and quality while a shifted tone is running
    {
        auto s = makePsolaShifter(); s->prepare (48000, 256, 1); s->setControlLag (480);
        Synth sy; sy.f0 = [] (double) { return 190.0; }; sy.seconds = 3;
        const Vec in = sy.make(); Vec out (in.size()); const std::vector<ShiftFrame> fr (256, ShiftFrame { 190, float (st (1)), 1 });
        int k = 0;
        for (size_t p = 0; p + 256 <= in.size(); p += 256, ++k)
        {
            if (k % 40 == 20) s->setVoiceType (VoiceType ((k / 40) % 5));
            if (k % 40 == 39) s->setQuality (k / 40 % 2 ? QualityMode::highQuality : QualityMode::lowLatency);
            const float* ip[] = { in.data() + p }; float* op[] = { out.data() + p };
            s->process (ip, op, 1, 256, fr.data());
        }
        const double b = burst (out, 48000, 9600, 140000) - burst (in, 48000, 9600, 140000);
        std::printf ("  runtime voice/quality switches: burst %+.1f dB\n", b);
        check (b < 3, "switch click", b, 3);
    }

    // abuse: full-scale noise, NaN, infinities, silly controls, runtime mode changes, in-place processing
    auto s = makePsolaShifter(); s->prepare (48000, 256, 2);
    Rng r; Vec l (256), rr (256); std::vector<ShiftFrame> fr (256); double peak = 0; bool finite = true;
    for (int b = 0; b < 6000; ++b)
    {
        for (size_t i = 0; i < 256; ++i)
        {
            l[i] = float (2 * r.uni() - 1); rr[i] = float (2 * r.uni() - 1);
            if (r.uni() < 0.01) fr[i] = { float (r.uni() < 0.3 ? 0 : 20 + 3000 * r.uni()), float (6 * r.uni()), float (5 * r.uni()) };
            else if (i) fr[i] = fr[i - 1];
            if (r.uni() < 0.0002) l[i] = std::nanf ("");
            if (r.uni() < 0.0002) rr[i] = INFINITY;
            if (r.uni() < 0.0002) fr[i] = { std::nanf (""), std::nanf (""), INFINITY };
        }
        if (b % 50 == 0) s->setVoiceType (VoiceType (int (r.uni() * 5)));
        if (b % 70 == 0) s->setQuality (r.uni() < 0.5 ? QualityMode::lowLatency : QualityMode::highQuality);
        if (b % 90 == 0) s->setControlLag (int (3000 * r.uni()));
        if (b % 1000 == 0) s->reset();
        const float* ip[] = { l.data(), rr.data() }; float* op[] = { l.data(), rr.data() };
        s->process (ip, op, 2, 256, fr.data());
        for (size_t i = 0; i < 256; ++i) { finite = finite && std::isfinite (l[i]) && std::isfinite (rr[i]); peak = std::max ({ peak, std::abs (double (l[i])), std::abs (double (rr[i])) }); }
    }
    std::printf ("  abuse: finite %d, peak %.1f\n", finite, peak);
    check (finite, "finite output", 0, 1); check (peak < 24, "bounded output", peak, 24);
}

void speed()
{
    std::printf ("\n== CPU, stereo, blocks of 64, share of one core\n");
    for (double sr : { 48000.0, 192000.0 })
        for (double s : { 0.5, 2.0, 12.0 })
            for (double fm : { 1.0, 0.8 })
            {
                Synth sy; sy.sr = sr; sy.seconds = 1.0; const Vec in = sy.make();
                Run r; auto sh = makePsolaShifter(); sh->prepare (sr, 64, 2); sh->setControlLag (400);
                std::vector<ShiftFrame> fr (64, ShiftFrame { 200, float (st (s)), float (fm) }); Vec o (128);
                // Fastest of several identical passes, block by block: other processes on the machine drop out of the figure.
                const size_t blocks = in.size() / 64; std::vector<double> each (blocks, 1.0);
                for (int rep = 0; rep < 6; ++rep)
                {
                    sh->reset();
                    for (size_t b = 0; b < blocks; ++b)
                    {
                        const float* ip[] = { in.data() + 64 * b, in.data() + 64 * b }; float* op[] = { o.data(), o.data() + 64 };
                        const auto a = std::chrono::steady_clock::now(); sh->process (ip, op, 2, 64, fr.data());
                        each[b] = std::min (each[b], std::chrono::duration<double> (std::chrono::steady_clock::now() - a).count());
                    }
                }
                double total = 0; for (double d : each) total += d;
                std::printf ("  %6.0f Hz  shift %4.1f  formant %.1f : %5.2f %%   dearest block %5.2f %% of its duration\n", sr, s, fm, 100 * total,
                             100 * percentile (each, 1.0) / (64 / sr));
                // 5.2 to 5.8 % were measured on an idle 4-core cloud machine, under 5 % on a Mac. The limit leaves room for slow test machines.
                if (sr == 48000.0 && ! kSanitized) check (total < 0.09, "CPU", 100 * total, 9);
            }
}

void silenceSpeed()     // a voice that stops must not leave denormals behind
{
    Synth sy; sy.seconds = 0.5; Vec in = sy.make(); in.resize (48000 * 4, 0.0f);
    auto sh = makePsolaShifter(); sh->prepare (48000, 64, 2); std::vector<ShiftFrame> fr (64, ShiftFrame { 200, 1.1f, 1.0f }); Vec o (128);
    double worst = 0;
    for (size_t p = 0; p + 64 <= in.size(); p += 64)
    {
        if (p > 24000) fr.assign (64, ShiftFrame { 0, 1.1f, 1.0f });
        const float* ip[] = { in.data() + p, in.data() + p }; float* op[] = { o.data(), o.data() + 64 };
        sh->process (ip, op, 2, 64, fr.data());
        for (float v : o) if (v != 0.0f && std::abs (v) < 1.2e-38f) worst = 1;
    }
    check (worst == 0, "denormal output", worst, 0);
}

void wavs (const std::string& dir)
{
    Synth sy; sy.seconds = 4; sy.jitterPct = 0.4; sy.shimmerPct = 2; sy.noiseDb = -35;
    sy.f0 = [] (double t) { const double n[] = { 0, 2, 4, 5, 7, 5, 4, 0 }; const double p = std::fmod (t, 0.5);
                            return p > 0.44 ? 0.0 : 147 * st (n[int (t / 0.5) % 8] + 0.4 * std::sin (2 * kPi * 5.5 * t) - 0.6 * std::exp (-p / 0.05)); };
    const Vec in = sy.make(); writeWav (dir + "/in.wav", { in }, 48000);
    for (double s : { -5.0, -1.0, 0.3, 1.0, 2.0, 5.0, 12.0 })
    { Run r; r.f0 = sy.f0; r.ratio = [&] (double) { return st (s); }; writeWav (dir + "/out_" + std::to_string (int (s * 10)) + ".wav", { r.mono (in) }, 48000); }
}
} // namespace

int main (int argc, char** argv)
{
    const std::string only = argc > 1 ? argv[1] : "";
    if (only == "wav") { wavs (argc > 2 ? argv[2] : "."); return 0; }
    if (only.empty() || only == "unity")    unity();
    if (only.empty() || only == "quality")  quality();
    if (only.empty() || only == "clicks")   clicks();
    if (only.empty() || only == "adverse")  adverse();
    if (only.empty() || only == "hf")       highFrequencies();
    if (only.empty() || only == "contract") contract();
    if (only.empty() || only == "speed")    { speed(); silenceSpeed(); }
    std::printf ("\n%s (%d failure%s)\n", failures ? "FAILED" : "PASSED", failures, failures == 1 ? "" : "s");
    return failures ? 1 : 0;
}
