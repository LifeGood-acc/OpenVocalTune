// Numeric test of ovt::PitchDetector on synthetic voices with an exactly known f0(t).
// Every missed target is printed. A miss listed in knownShortfall() is reported as SHORTFALL with its number and only turns into a
// failure (exit code != 0) if it gets worse than the bound given there; any other miss is a FAIL.
// Arguments: [section] = accuracy | lag | jumps | voicing | robustness | cpu. Environment: OVT_VERBOSE=1 prints single notes.
#include "Sanitized.h"
#include "../dsp/pitch/PitchDetector.h"
#include <chrono>
#include <complex>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <limits>
#include <new>
#include <string>
#include <vector>

using namespace ovt;
static std::atomic<long> allocations { 0 };
[[gnu::noinline]] void* operator new (std::size_t n) { ++allocations; if (void* p = std::malloc (n ? n : 1)) return p; throw std::bad_alloc(); }
[[gnu::noinline]] void operator delete (void* p) noexcept { std::free (p); }
[[gnu::noinline]] void operator delete (void* p, std::size_t) noexcept { std::free (p); }

namespace
{
constexpr double kPi = 3.14159265358979323846;
int failures = 0, shortfalls = 0;
void check (bool ok, const std::string& what) { if (! ok) { ++failures; std::printf ("  FAIL: %s\n", what.c_str()); } }
struct Shortfall { const char *voice, *condition, *metric; double bound; };
double knownShortfall (const char* voice, const char* condition, const char* metric)
{
    static const Shortfall list[] = {   // lowest note of the range: fewer than 13 (bass: 6) periods per vibrato cycle
        { "lowMale",    "vibrato 6Hz +-80c",   "median",   2.4 },  { "lowMale",    "vibrato 6Hz +-80c", "p95", 8.5 },
        { "instrument", "vibrato 6Hz +-80c",   "median",   1.6 },
        { "bassInstr",  "vibrato 6Hz +-80c",   "median",  14.0 },  { "bassInstr",  "vibrato 6Hz +-80c", "p95", 60.0 },
        { "bassInstr",  "vibrato 6Hz +-80c",   "gross",    2.0 },  { "bassInstr",  "breath 20dB vib",   "gross", 2.0 },
        { "bassInstr",  "weak H1 (-20dB) vib", "gross",    1.5 },  { "bassInstr",  "jitter1%+shimmer",  "gross", 1.2 },
        { "bassInstr",  "pulse model, vib",    "gross",   10.0 },  { "bassInstr",  "pulse model, vib",  "unvoiced", 22.0 },
        // all disturbances at once
        { "bassInstr",  "all of the above",    "gross",    5.0 },  { "lowMale",    "all of the above",  "gross", 0.8 },
        { "instrument", "all of the above",    "gross",    1.0 },
        { "bassInstr",  "breathy 6dB SNR",     "untracked", 5.0 }, { "instrument", "breathy 6dB SNR",   "untracked", 5.0 } };
    for (const auto& s : list) if (! std::strcmp (s.voice, voice) && ! std::strcmp (s.condition, condition) && ! std::strcmp (s.metric, metric)) return s.bound;
    return 0;
}
void target (double value, double limit, const char* voice, const char* condition, const char* metric, double fs)
{
    if (value <= limit) return;
    const bool known = value <= knownShortfall (voice, condition, metric);
    ++(known ? shortfalls : failures);
    std::printf ("  %s: %s, %s @%.0f: %s %.2f, target %.2f\n", known ? "SHORTFALL" : "FAIL", voice, condition, fs, metric, value, limit);
}
std::string fmt (const char* f, double a, double b = 0) { char s[200]; std::snprintf (s, sizeof s, f, a, b); return s; }

struct Rng
{
    uint64_t s = 0x9E3779B97F4A7C15ull;
    explicit Rng (uint64_t seed) : s (seed * 0x9E3779B97F4A7C15ull + 0x1234567ull) {}
    double uni() { s ^= s << 13; s ^= s >> 7; s ^= s << 17; return static_cast<double> (s >> 11) * (1.0 / 9007199254740992.0); }
    double gauss() { return std::sqrt (-2 * std::log (uni() + 1e-300)) * std::cos (2 * kPi * uni()); }
};

struct Signal { double fs = 48000; std::vector<float> x; std::vector<double> f0; };   // f0 = 0 where there is no voice

struct Synth
{
    double fs = 48000, seconds = 1.5;
    std::function<double (double)> f0 = [] (double) { return 220.0; };     // 0 = silent
    std::array<double, 4> formant { 650, 1150, 2600, 3400 }, bandwidth { 90, 110, 160, 220 };
    double jitter = 0, shimmer = 0;          // relative standard deviation per cycle
    double breathSnrDb = 200;                // aspiration noise through the same formants
    double h1Db = 0, h2Db = 0;               // extra gain of H1 / H2
    double level = 0.2, attackMs = 3;
    uint64_t seed = 1;
};

double formantGain (const Synth& s, double f)
{
    double g = 0;
    for (size_t i = 0; i < 4; ++i)
    {
        const std::complex<double> d (s.formant[i] * s.formant[i] - f * f, f * s.bandwidth[i]);
        g += (i == 0 ? 1.0 : 0.6 / static_cast<double> (i)) * s.formant[i] * s.bandwidth[i] * 1.6 / std::abs (d);
    }
    return g + 0.03;
}

// Harmonic synthesis of a filtered glottal source: exactly band-limited, harmonic phases do not depend on f0, so the truth is exact.
Signal synthVoice (const Synth& s)
{
    Signal o; o.fs = s.fs;
    const int n = static_cast<int> (s.seconds * s.fs);
    o.x.resize (static_cast<size_t> (n)); o.f0.resize (static_cast<size_t> (n));
    Rng rng (s.seed);
    constexpr int kMaxH = 200, kSeg = 64;
    std::vector<std::complex<double>> rot (kMaxH);
    for (int k = 0; k < kMaxH; ++k) rot[static_cast<size_t> (k)] = std::polar (1.0, 0.35 * std::sqrt (static_cast<double> (k + 1)) * 2.0);
    std::vector<double> g0 (kMaxH, 0.0), g1 (kMaxH, 0.0);
    const auto gains = [&] (double f, std::vector<double>& g)
    {
        double p = 0;
        for (int k = 1; k <= kMaxH; ++k)
        {
            const double fk = k * f; double a = 0;
            if (f > 0 && fk < std::min (0.46 * s.fs, 11000.0))
            {
                a = std::pow (k, -1.0) * formantGain (s, fk);
                if (fk > 9000) a *= (11000.0 - fk) / 2000.0;
            }
            if (k > 1) p += a * a;
            g[static_cast<size_t> (k - 1)] = a;
        }
        const double rest = std::sqrt (p);
        if (s.h1Db != 0) g[0] = rest * std::pow (10.0, s.h1Db / 20);                 // H1 relative to all others
        if (s.h2Db != 0) g[1] *= std::pow (10.0, s.h2Db / 20);
        p = 0; for (double a : g) p += 0.5 * a * a;
        if (p > 0) for (double& a : g) a *= s.level / std::sqrt (p);
    };
    double phase = 0, jit = 1, shim = 1, env = 0; bool first = true;
    // aspiration filter: parallel two-pole resonators
    std::array<double, 4> y1 {}, y2 {};
    std::vector<double> noise (static_cast<size_t> (n)); double np = 0;
    if (s.breathSnrDb < 100)
        for (int i = 0; i < n; ++i)
        {
            const double w = rng.gauss(); double v = 0.05 * w;
            for (size_t q = 0; q < 4; ++q)
            {
                const double r = std::exp (-kPi * 2 * s.bandwidth[q] / s.fs), y = (1 - r) * w + 2 * r * std::cos (2 * kPi * s.formant[q] / s.fs) * y1[q] - r * r * y2[q];
                y2[q] = y1[q]; y1[q] = y; v += y;
            }
            noise[static_cast<size_t> (i)] = v; np += v * v;
        }
    const double ng = np > 0 ? s.level * std::pow (10.0, -s.breathSnrDb / 20) / std::sqrt (np / n) : 0;
    for (int i = 0; i < n; ++i)
    {
        const double t = i / s.fs, f = s.f0 (t);
        if (i % kSeg == 0) { if (first) gains (f, g1); first = false; g0 = g1; gains (s.f0 ((i + kSeg) / s.fs), g1); }
        const double u = static_cast<double> (i % kSeg) / kSeg;
        o.f0[static_cast<size_t> (i)] = f;
        const double att = 1.0 / (std::max (0.1, s.attackMs) * 0.001 * s.fs);
        env = f > 0 ? std::min (1.0, env + att) : std::max (0.0, env - att);
        double v = 0;
        if (env > 0)
        {
            phase += f / s.fs * jit;
            if (phase >= 1) { phase -= 1; jit = 1 + s.jitter * rng.gauss(); shim = 1 + s.shimmer * rng.gauss(); }
            const std::complex<double> z = std::polar (1.0, 2 * kPi * phase); std::complex<double> p (1, 0);
            for (size_t k = 0; k < kMaxH; ++k)
            {
                const double a = g0[k] + u * (g1[k] - g0[k]);
                if (a == 0 && k > 1) break;
                p *= z; v += a * (p.real() * rot[k].imag() + p.imag() * rot[k].real());
            }
            v *= shim * env;
        }
        o.x[static_cast<size_t> (i)] = static_cast<float> (v + ng * env * noise[static_cast<size_t> (i)]);
    }
    return o;
}

// Second, independent model: Rosenberg pulses with per-cycle jitter/shimmer through ringing formant resonators, made at a high rate.
Signal synthPulses (const Synth& s)
{
    const int over = std::max (1, static_cast<int> (std::lround (192000.0 / s.fs)));
    const double fh = s.fs * over;
    const int n = static_cast<int> (s.seconds * s.fs);
    Signal o; o.fs = s.fs; o.x.resize (static_cast<size_t> (n)); o.f0.resize (static_cast<size_t> (n));
    Rng rng (s.seed); double phase = 0, jit = 1, shim = 1, last = 0; std::array<double, 4> y1 {}, y2 {}; double lp1 = 0, lp2 = 0, lp3 = 0;
    std::vector<double> y (static_cast<size_t> (n)); double pw = 0;
    const double a = 1 - std::exp (-2 * kPi * 0.3 * s.fs / fh);
    for (int i = 0; i < n; ++i)
    {
        const double f = s.f0 (i / s.fs); o.f0[static_cast<size_t> (i)] = f;
        for (int q = 0; q < over; ++q)
        {
            phase += f / fh * jit;
            if (phase >= 1) { phase -= 1; jit = 1 + s.jitter * rng.gauss(); shim = 1 + s.shimmer * rng.gauss(); }
            double g = phase < 0.4 ? 0.5 * (1 - std::cos (kPi * phase / 0.4)) : (phase < 0.56 ? std::cos (0.5 * kPi * (phase - 0.4) / 0.16) : 0);
            g *= shim * (f > 0 ? 1 : 0);
            const double open = phase < 0.56 ? 1.0 : 0.3;
            const double d = (g - last) * fh / 4000 + (s.breathSnrDb < 100 ? open * rng.gauss() * std::sqrt (over) * 0.5 * std::pow (10.0, -s.breathSnrDb / 20) : 0); last = g;
            double v = 0.05 * d;
            for (size_t k = 0; k < 4; ++k)
            {
                const double r = std::exp (-kPi * s.bandwidth[k] / fh), z = (1 - r) * d + 2 * r * std::cos (2 * kPi * s.formant[k] / fh) * y1[k] - r * r * y2[k];
                y2[k] = y1[k]; y1[k] = z; v += z * (k == 0 ? 1.0 : 0.6);
            }
            lp1 += a * (v - lp1); lp2 += a * (lp1 - lp2); lp3 += a * (lp2 - lp3);
        }
        y[static_cast<size_t> (i)] = lp3; pw += lp3 * lp3;
    }
    const double g = s.level / std::sqrt (pw / n + 1e-30);
    for (int i = 0; i < n; ++i) o.x[static_cast<size_t> (i)] = static_cast<float> (g * y[static_cast<size_t> (i)]);
    return o;
}

struct Hop { int n; PitchEstimate e; };
std::vector<Hop> run (PitchDetector& d, const std::vector<float>& x)
{
    std::vector<Hop> h;
    for (size_t i = 0; i < x.size(); ++i) if (d.pushSample (x[i])) h.push_back ({ static_cast<int> (i), d.latest() });
    return h;
}

struct Stats { double med = 0, p95 = 0, gross = 0, octave = 0, unvoiced = 0, bias = 0; int n = 0; };
// Compares every hop with the truth `lag` samples earlier; hops closer than guardMs to a voicing edge or note jump are left out.
Stats compare (const Signal& s, const std::vector<Hop>& hops, int lag, double guardMs)
{
    const int guard = static_cast<int> (guardMs * 0.001 * s.fs), N = static_cast<int> (s.f0.size());
    std::vector<int> bad (static_cast<size_t> (N) + 1, 0);
    for (int i = 1; i < N; ++i)
    {
        const double a = s.f0[static_cast<size_t> (i - 1)], b = s.f0[static_cast<size_t> (i)];
        if ((a > 0) != (b > 0) || (a > 0 && std::abs (b / a - 1) > 0.01))
            for (int k = std::max (0, i - guard); k < std::min (N, i + guard); ++k) bad[static_cast<size_t> (k)] = 1;
    }
    for (int k = 0; k < std::min (N, guard); ++k) bad[static_cast<size_t> (k)] = 1;
    std::vector<double> err; Stats r; int gross = 0, oct = 0, unv = 0; double sum = 0;
    for (const auto& h : hops)
    {
        const int i = h.n - lag;
        if (i < 0 || bad[static_cast<size_t> (i)] || s.f0[static_cast<size_t> (i)] <= 0) continue;
        ++r.n;
        if (! h.e.voiced) { ++unv; continue; }
        const double c = 1200 * std::log2 (static_cast<double> (h.e.hz) / s.f0[static_cast<size_t> (i)]);
        if (std::abs (c) > 50) { ++gross; if (std::abs (c) > 500) ++oct; }
        err.push_back (std::abs (c)); sum += c;
    }
    if (err.empty()) { r.med = r.p95 = 999; r.gross = r.unvoiced = 100; return r; }
    std::sort (err.begin(), err.end());
    r.med = err[err.size() / 2]; r.p95 = err[static_cast<size_t> (0.95 * static_cast<double> (err.size() - 1))];
    r.gross = 100.0 * gross / static_cast<double> (err.size()); r.octave = 100.0 * oct / static_cast<double> (err.size());
    r.unvoiced = 100.0 * unv / r.n; r.bias = sum / static_cast<double> (err.size());
    return r;
}
void add (Stats& a, const Stats& b)   // n-weighted for rates, worst case for the accuracy figures
{
    const double w = a.n + b.n > 0 ? static_cast<double> (b.n) / (a.n + b.n) : 0;
    a.med = std::max (a.med, b.med); a.p95 = std::max (a.p95, b.p95);
    a.gross += w * (b.gross - a.gross); a.octave += w * (b.octave - a.octave); a.unvoiced += w * (b.unvoiced - a.unvoiced); a.n += b.n;
}

const char* voiceName (VoiceType v)
{
    static const char* const n[] = { "soprano", "altoTenor", "lowMale", "instrument", "bassInstr" }; return n[static_cast<int> (v)];
}
const std::array<VoiceType, 5> kVoices { VoiceType::soprano, VoiceType::altoTenor, VoiceType::lowMale, VoiceType::instrument, VoiceType::bassInstrument };
std::vector<double> notesFor (VoiceType v)   // from close to the lowest to close to the highest note
{
    const auto r = rangeFor (v); std::vector<double> f;
    const double lo = r.minHz * 1.06, hi = r.maxHz / 1.08;
    for (int i = 0; i < 5; ++i) f.push_back (lo * std::pow (hi / lo, i / 4.0));
    return f;
}
double vib (double f, double t) { return f * std::exp2 (80.0 / 1200 * std::sin (2 * kPi * 6 * t)); }

void testAccuracy()
{
    std::printf ("\n== Accuracy: error in cents against the exact f0 at the instant given by lagSamples(), worst note of 5 over the range\n");
    std::printf ("%-7s %-10s %-22s %7s %7s %8s %8s %8s\n", "SR", "voice", "condition", "median", "p95", "gross%", "octave%", "unvoic%");
    struct Cond { const char* name; int kind; };
    const Cond conds[] = { { "steady", 0 }, { "vibrato 6Hz +-80c", 1 }, { "jitter1%+shimmer", 2 }, { "breath 20dB vib", 3 }, { "strong H2 (+20dB) vib", 4 },
                           { "weak H1 (-20dB) vib", 5 }, { "all of the above", 6 }, { "pulse model, vib", 7 }, { "breath 10dB vib", 8 } };
    for (double fs : { 48000.0, 44100.0, 96000.0, 192000.0 })
        for (VoiceType v : kVoices)
        {
            PitchDetector d; d.prepare (fs); d.setVoiceType (v);
            for (const auto& c : conds)
            {
                if (fs != 48000.0 && c.kind != 0 && c.kind != 1 && c.kind != 6) continue;
                if (fs > 100000.0 && v != VoiceType::altoTenor && v != VoiceType::soprano) continue;
                Stats all;
                uint64_t seed = 1;
                for (double f : notesFor (v))
                {
                    Synth s; s.fs = fs; s.seconds = fs > 50000 ? 0.7 : 1.2; s.seed = ++seed;
                    const bool vibr = c.kind != 0 && c.kind != 2;
                    s.f0 = [f, vibr] (double t) { return vibr ? vib (f, t) : f; };
                    if (c.kind == 2 || c.kind == 6 || c.kind == 7) { s.jitter = 0.01; s.shimmer = 0.05; }
                    if (c.kind == 3 || c.kind == 6 || c.kind == 7) s.breathSnrDb = 20;
                    if (c.kind == 8) s.breathSnrDb = 10;
                    if (c.kind == 4) s.h2Db = 20;
                    if (c.kind == 5 || c.kind == 6) s.h1Db = -20;
                    if (c.kind == 6) { s.formant[0] = std::max (300.0, 2 * f); s.bandwidth[0] = 80; }
                    const Signal sig = c.kind == 7 ? synthPulses (s) : synthVoice (s);
                    d.reset();
                    const Stats one = compare (sig, run (d, sig.x), d.lagSamples(), 40.0);
                    if (std::getenv ("OVT_VERBOSE")) std::printf ("      %7.1f Hz med %.2f p95 %.2f gross %.2f oct %.2f unv %.2f bias %.2f\n", f, one.med, one.p95, one.gross, one.octave, one.unvoiced, one.bias);
                    add (all, one);
                }
                std::printf ("%-7.0f %-10s %-22s %7.2f %7.2f %8.2f %8.2f %8.2f\n", fs, voiceName (v), c.name, all.med, all.p95, all.gross, all.octave, all.unvoiced);
                const auto goal = [&] (double value, double limit, const char* metric) { target (value, limit, voiceName (v), c.name, metric, fs); };
                if (c.kind <= 1) { goal (all.med, 1.0, "median"); goal (all.p95, 6.0, "p95"); }
                if (c.kind != 8) { goal (all.gross, 0.4999, "gross"); goal (all.unvoiced, 1.0, "unvoiced"); }
            }
        }
}

void testLag()
{
    std::printf ("\n== Lag: claimed vs measured on glides (best time shift for +-1 octave/s glides, all notes)\n");
    std::printf ("%-7s %-10s %8s %8s %12s %12s %9s\n", "SR", "voice", "claimed", "ms", "x lowest T", "measured ms", "hop ms");
    for (double fs : { 44100.0, 48000.0, 96000.0, 192000.0 })
        for (VoiceType v : kVoices)
        {
            PitchDetector d; d.prepare (fs); d.setVoiceType (v);
            const auto r = rangeFor (v);
            double sum = 0, worst = 0; int cnt = 0;
            for (int dir = -1; dir <= 1; dir += 2)
                for (int k = 0; k < 3; ++k)
                {
                    const double centre = r.minHz * 1.5 * std::pow (r.maxHz / r.minHz / 2.25, k / 2.0);
                    Synth s; s.fs = fs; s.seconds = 0.7; s.f0 = [centre, dir] (double t) { return centre * std::exp2 (dir * (t - 0.35)); };
                    const Signal sig = synthVoice (s); d.reset();
                    const auto h = run (d, sig.x);
                    double e = 0; int m = 0;                                       // mean signed error / slope = extra delay
                    for (const auto& q : h)
                    {
                        const int i = q.n - d.lagSamples();
                        if (i < 0.1 * fs || ! q.e.voiced) continue;
                        const double c = std::log2 (static_cast<double> (q.e.hz) / sig.f0[static_cast<size_t> (i)]);
                        if (std::abs (c) < 0.2) { e += c; ++m; }
                    }
                    const double extra = m ? -dir * e / m : 1.0; sum += extra; ++cnt; worst = std::max (worst, std::abs (extra));
                }
            const double ms = 1000.0 * d.lagSamples() / fs, hop = 1000.0 * d.hopSamples() / fs;
            std::printf ("%-7.0f %-10s %8d %8.2f %12.2f %12.2f %9.2f\n", fs, voiceName (v), d.lagSamples(), ms, ms * 0.001 * r.minHz, ms + 1000 * sum / cnt, hop);
            check (worst < 0.0005, std::string (voiceName (v)) + fmt (": lag off by %.2f ms", worst * 1000));
            check (ms * 0.001 * r.minHz <= 1.2, std::string (voiceName (v)) + ": lag > 1.2 periods");
            check (hop <= 1.5, "hop > 1.5 ms");
        }
}

void testJumps()
{
    std::printf ("\n== Note jumps (legato, no gap) and onsets. Time from the event until the estimate stays within 50 cents, in ms\n");
    std::printf ("%-10s %8s %8s %8s %10s\n", "voice", "from", "to", "time", "allowed");
    const double fs = 48000;
    for (VoiceType v : kVoices)
    {
        PitchDetector d; d.prepare (fs); d.setVoiceType (v);
        const auto r = rangeFor (v);
        const double base = r.minHz * 1.3, mid = std::sqrt (r.minHz * r.maxHz);
        for (auto [a, b] : { std::pair { base, base * 2 }, { base * 2, base }, { mid, mid * 1.4983 }, { mid * 1.4983, mid }, { mid, mid * 2 * 0.99 }, { mid * 2 * 0.99, mid }, { mid, mid * 1.0595 } })
        {
            double worst = 0;
            for (int rep = 0; rep < 4; ++rep)
            {
                const double tj = 0.25 + rep * 0.00137;
                Synth s; s.fs = fs; s.seconds = 0.45; s.seed = static_cast<uint64_t> (rep + 3); s.breathSnrDb = 30; s.jitter = 0.003;
                s.f0 = [from = a, to = b, tj] (double t) { return t < tj ? from : to; };
                const Signal sig = synthVoice (s); d.reset();
                double last = tj;
                for (const auto& h : run (d, sig.x))
                {
                    const double t = h.n / fs;
                    if (t > tj && (! h.e.voiced || std::abs (1200 * std::log2 (h.e.hz / b)) > 50)) last = t + d.hopSamples() / fs;
                }
                worst = std::max (worst, last - tj);
            }
            const double allowed = 2 / std::min (a, b) + 0.010;
            std::printf ("%-10s %8.1f %8.1f %8.1f %10.1f\n", voiceName (v), a, b, worst * 1000, allowed * 1000);
            check (worst <= allowed, std::string (voiceName (v)) + fmt (" jump %.0f -> %.0f Hz too slow", a, b));
        }
    }
    std::printf ("%-10s %8s %14s %10s %10s\n", "voice", "note", "first voiced", "periods", "first ok");
    for (VoiceType v : kVoices)
    {
        PitchDetector d; d.prepare (fs); d.setVoiceType (v);
        for (double f : notesFor (v))
        {
            double worstV = 0, worstOk = 0;
            for (int rep = 0; rep < 4; ++rep)
            {
                const double t0 = 0.1 + rep * 0.00137;
                Synth s; s.fs = fs; s.seconds = 0.35; s.breathSnrDb = 30; s.seed = static_cast<uint64_t> (rep + 7); s.f0 = [f, t0] (double t) { return t < t0 ? 0.0 : f; };
                const Signal sig = synthVoice (s); d.reset();
                double firstV = 1, ok = t0;
                for (const auto& h : run (d, sig.x))
                {
                    const double t = h.n / fs;
                    if (h.e.voiced && firstV > 0.99) firstV = t;
                    if (t > t0 && (! h.e.voiced || std::abs (1200 * std::log2 (h.e.hz / f)) > 50)) ok = t + d.hopSamples() / fs;
                }
                worstV = std::max (worstV, firstV - t0); worstOk = std::max (worstOk, ok - t0);
            }
            std::printf ("%-10s %8.1f %11.1f ms %10.1f %7.1f ms\n", voiceName (v), f, worstV * 1000, worstV * f, worstOk * 1000);
            check (worstV <= 3.0 / f + 0.005, std::string (voiceName (v)) + fmt (" onset at %.0f Hz late (%.1f periods)", f, worstV * f));
        }
    }
}

std::vector<float> noiseSignal (double fs, double seconds, int kind, uint64_t seed)
{
    Rng r (seed); std::vector<float> x (static_cast<size_t> (fs * seconds)); double y1 = 0, y2 = 0, p1 = 0;
    for (auto& v : x)
    {
        const double w = r.gauss();
        if (kind == 0) v = static_cast<float> (0.2 * w);                                       // white
        else if (kind == 1)                                                                    // sibilant: resonance at 6.5 kHz
        {
            const double q = std::exp (-kPi * 2500 / fs), y = (1 - q) * w + 2 * q * std::cos (2 * kPi * 6500 / fs) * y1 - q * q * y2; y2 = y1; y1 = y; v = static_cast<float> (0.5 * y);
        }
        else if (kind == 2) { p1 += 0.05 * (w - p1); v = static_cast<float> (0.5 * p1); }      // low-passed breath / rumble
        else if (kind == 3) v = static_cast<float> (1e-5 * w);                                 // dither-level noise
        else v = 0;
    }
    return x;
}

void testVoicing()
{
    std::printf ("\n== Voicing: %% of hops called voiced, tracking 0 / 0.5 / 1\n%-7s %-10s %-22s %8s %8s %8s\n", "SR", "voice", "signal", "0", "0.5", "1");
    for (double fs : { 44100.0, 48000.0, 96000.0 })
        for (VoiceType v : kVoices)
        {
            const char* const names[] = { "white noise", "sibilant", "low-passed noise", "noise floor -100 dB", "silence", "breathy 6dB SNR", "breathy 0dB SNR" };
            for (int kind = 0; kind < 7; ++kind)
            {
                if (fs != 48000.0 && kind > 1) continue;
                std::vector<float> x;
                if (kind < 5) x = noiseSignal (fs, 5.0, kind, 11 + static_cast<uint64_t> (kind));
                else
                {
                    Synth s; s.fs = fs; s.seconds = 3; s.breathSnrDb = kind == 5 ? 6 : 0; s.jitter = 0.01;
                    const double f = notesFor (v)[1]; s.f0 = [f] (double t) { return vib (f, t); }; x = synthVoice (s).x;
                }
                double pct[3];
                for (int t = 0; t < 3; ++t)
                {
                    PitchDetector d; d.prepare (fs); d.setVoiceType (v); d.setTracking (0.5f * static_cast<float> (t));
                    int voiced = 0; const auto h = run (d, x); for (const auto& q : h) voiced += q.e.voiced;
                    pct[t] = 100.0 * voiced / static_cast<double> (h.size());
                }
                std::printf ("%-7.0f %-10s %-22s %8.2f %8.2f %8.2f\n", fs, voiceName (v), names[kind], pct[0], pct[1], pct[2]);
                const std::string id = std::string (voiceName (v)) + " " + names[kind];
                if (kind < 5) check (pct[1] == 0.0, id + fmt (": false voicing %.2f %% at tracking 0.5", pct[1]));
                if (kind < 2 || kind == 3) check (pct[2] < 0.5, id + fmt (": false voicing %.2f %% at tracking 1", pct[2]));
                if (kind == 5) target (100 - pct[2], 3.0, voiceName (v), names[kind], "untracked", fs);
                check (pct[0] <= pct[1] && pct[1] <= pct[2], id + ": tracking not monotonic");
            }
        }
    // Phrase with a sibilant and a pause between vowels, room hum below.
    PitchDetector d; d.prepare (48000);
    Synth s; s.seconds = 1.6; s.f0 = [] (double t) { return t < 0.1 || (t > 0.6 && t < 1.0) ? 0.0 : vib (t < 0.6 ? 220 : 294, t); };
    Signal sig = synthVoice (s); const auto sib = noiseSignal (48000, 0.15, 1, 5); Rng r (9);
    for (size_t i = 0; i < sib.size(); ++i) sig.x[static_cast<size_t> (0.62 * 48000) + i] += 0.5f * sib[i];
    for (size_t i = 0; i < sig.x.size(); ++i) sig.x[i] += static_cast<float> (0.0004 * std::sin (2 * kPi * 100 * static_cast<double> (i) / 48000) + 0.0002 * r.gauss());
    int fv = 0, fu = 0, nu = 0, nv = 0; const int g = 960;
    for (const auto& h : run (d, sig.x))
    {
        const int i = h.n - d.lagSamples(); if (i < g || i + g >= static_cast<int> (sig.f0.size())) continue;
        const auto at = [&] (int k) { return sig.f0[static_cast<size_t> (k)] > 0; };
        if (at (i - g) != at (i + g) || at (i) != at (i + g)) continue;
        if (at (i)) { ++nv; fu += ! h.e.voiced; } else { ++nu; fv += h.e.voiced; }
    }
    std::printf ("phrase with sibilant, pause and hum: false voiced %.2f %%, false unvoiced %.2f %% (20 ms edges left out)\n", 100.0 * fv / nu, 100.0 * fu / nv);
    check (fv == 0 && fu == 0, "phrase voicing errors");
}

void testRobustness()
{
    std::printf ("\n== Robustness\n");
    PitchDetector d; Rng r (3); bool finite = true, range = true;
    for (double fs : { 44100.0, 192000.0 })
    {
        d.prepare (fs);
        const long before = allocations;
        for (int i = 0; i < 400000; ++i)
        {
            float x = static_cast<float> (r.gauss());
            const int m = (i / 5000) % 8;
            if (m == 1) x = 0; else if (m == 2) x = 1; else if (m == 3 && i % 7 == 0) x = std::numeric_limits<float>::quiet_NaN();
            else if (m == 4 && i % 11 == 0) x = std::numeric_limits<float>::infinity(); else if (m == 5) x = 1e-39f * x; else if (m == 6) x *= 1e30f;
            else if (m == 7) x = (i / 100) % 2 ? 1.0f : -1.0f;
            if (i % 9973 == 0) d.setVoiceType (kVoices[static_cast<size_t> (i / 9973 % 5)]);
            if (i % 777 == 0) d.setTracking (static_cast<float> (r.uni() * 3 - 1));
            d.pushSample (x); const auto& e = d.latest();
            finite = finite && std::isfinite (e.hz) && std::isfinite (e.confidence);
            range = range && e.confidence >= 0 && e.confidence <= 1 && (e.voiced ? e.hz > 20 && e.hz < 2000 : e.hz == 0);
        }
        d.reset();
        const long made = allocations - before;
        check (made == 0, "allocation after prepare()");
    }
    check (finite, "non-finite output"); check (range, "output out of range");
    // recovery and determinism
    Synth s; s.f0 = [] (double t) { return vib (200, t); }; const Signal sig = synthVoice (s);
    PitchDetector a, b; a.prepare (48000); b.prepare (48000); b.setVoiceType (VoiceType::soprano); run (b, noiseSignal (48000, 0.3, 0, 4)); b.setVoiceType (VoiceType::altoTenor); b.reset();
    const auto ha = run (a, sig.x), hb = run (b, sig.x); bool same = ha.size() == hb.size();
    for (size_t i = 0; same && i < ha.size(); ++i) same = std::memcmp (&ha[i].e.hz, &hb[i].e.hz, 4) == 0 && ha[i].e.voiced == hb[i].e.voiced;
    check (same, "not deterministic after reset");
    std::printf ("finite %d, in range %d, bit-identical after reset %d\n", finite, range, same);
    // level: same notes from -50 dBFS to full scale
    for (double lv : { 0.004, 0.03, 0.7 })
    {
        s.level = lv; const Signal q = synthVoice (s); a.reset(); const Stats st = compare (q, run (a, q.x), a.lagSamples(), 40);
        std::printf ("level %5.1f dBFS: median %.2f p95 %.2f gross %.2f unvoiced %.2f\n", 20 * std::log10 (lv), st.med, st.p95, st.gross, st.unvoiced);
        check (st.unvoiced == 0 && st.p95 <= 6, "level dependence");
    }
}

void testCpu()
{
    std::printf ("\n== CPU (one core, mono)\n%-7s %-10s %10s %14s %14s\n", "SR", "voice", "load %", "median hop us", "p99.9 sample us");
    using Clock = std::chrono::steady_clock;
    for (double fs : { 48000.0, 192000.0 })
        for (VoiceType v : kVoices)
        {
            PitchDetector d; d.prepare (fs); d.setVoiceType (v);
            Synth s; s.fs = fs; s.seconds = 1; const double f = notesFor (v)[2]; s.f0 = [f] (double t) { return vib (f, t); }; s.breathSnrDb = 20;
            const Signal sig = synthVoice (s);
            double best = 1e9;
            for (int rep = 0; rep < 5; ++rep)
            {
                const auto t0 = Clock::now(); for (float x : sig.x) d.pushSample (x);
                best = std::min (best, std::chrono::duration<double> (Clock::now() - t0).count());
            }
            std::vector<double> hop, all;
            for (float x : sig.x)
            {
                const auto t0 = Clock::now(); const bool h = d.pushSample (x);
                const double us = std::chrono::duration<double, std::micro> (Clock::now() - t0).count(); all.push_back (us); if (h) hop.push_back (us);
            }
            std::sort (hop.begin(), hop.end()); std::sort (all.begin(), all.end());
            const double load = 100 * best / s.seconds;
            std::printf ("%-7.0f %-10s %10.2f %14.2f %14.2f\n", fs, voiceName (v), load, hop[hop.size() / 2], all[static_cast<size_t> (0.999 * static_cast<double> (all.size()))]);
#if defined(__OPTIMIZE__) && ! defined(__SANITIZE_ADDRESS__)
            // About 1.3 % on an idle cloud core; the limit leaves room for a busy build machine.
            if (fs < 50000 && ! kSanitized) check (load < 4.0, std::string (voiceName (v)) + fmt (": CPU %.2f %%", load));
#endif
        }
}

void testEarly()
{
    std::printf ("\n== Early pitch for live: vibrato ahead of the centre, leaps left to the centre\n");
    const double fs = 48000.0;
    for (VoiceType v : { VoiceType::soprano, VoiceType::altoTenor, VoiceType::lowMale, VoiceType::instrument })
    {
        PitchDetector d; d.prepare (fs); d.setVoiceType (v);
        const double a = rangeFor (v).minHz * 1.45, b = a * std::exp2 (4.0 / 12.0), t0 = 0.30;
        Synth s; s.fs = fs; s.seconds = 0.55; s.breathSnrDb = 35; s.f0 = [=] (double t) { return t < t0 ? a : b; };
        const Signal sig = synthVoice (s);
        d.reset();
        int stolen = 0;
        for (size_t i = 0; i < sig.x.size(); ++i)
        {
            if (! d.pushSample (sig.x[i])) continue;
            const double t = static_cast<double> (i) / fs;
            if (t < t0) continue;
            const auto& slow = d.latest();
            const auto& fast = d.early();
            if (! slow.voiced || ! fast.voiced) continue;
            const double apart = std::abs (1200.0 * std::log2 (static_cast<double> (fast.hz) / slow.hz));
            if (apart > 110.0) ++stolen;
        }
        std::printf ("%-10s third: hops where early left the centre by >110 cents: %d\n", voiceName (v), stolen);
        check (stolen == 0, std::string (voiceName (v)) + ": early followed a compromise period away from the centre");
    }
    for (VoiceType v : { VoiceType::altoTenor, VoiceType::lowMale, VoiceType::bassInstrument })
    {
        PitchDetector d; d.prepare (fs); d.setVoiceType (v);
        const double a = rangeFor (v).minHz * 1.5, b = a * 2.0, t0 = 0.30;
        Synth s; s.fs = fs; s.seconds = 0.55; s.breathSnrDb = 35; s.f0 = [=] (double t) { return t < t0 ? a : b; };
        const Signal sig = synthVoice (s);
        d.reset();
        bool stolen = false;
        for (size_t i = 0; i < sig.x.size(); ++i)
        {
            if (! d.pushSample (sig.x[i])) continue;
            const double t = static_cast<double> (i) / fs;
            if (t < t0) continue;
            const auto& slow = d.latest();
            const auto& fast = d.early();
            const bool centreOld = slow.voiced && std::abs (1200.0 * std::log2 (static_cast<double> (slow.hz) / a)) < 50.0;
            const bool edgeNew = fast.voiced && std::abs (1200.0 * std::log2 (static_cast<double> (fast.hz) / b)) < 50.0;
            if (centreOld && edgeNew) stolen = true;
        }
        check (! stolen, std::string (voiceName (v)) + ": early took an octave while the centre still held the old note");
    }
    {
        PitchDetector d; d.prepare (fs); d.setVoiceType (VoiceType::altoTenor);
        Synth s; s.fs = fs; s.seconds = 0.6; s.breathSnrDb = 40; const double f = 196.0;
        s.f0 = [f] (double t) { return f * std::exp2 (0.4 / 12.0 * std::sin (2 * kPi * 5.5 * t)); };
        const Signal sig = synthVoice (s);
        d.reset();
        std::vector<double> err; int voiced = 0, hops = 0, newer = 0;
        for (size_t i = 0; i < sig.x.size(); ++i)
        {
            if (! d.pushSample (sig.x[i])) continue;
            ++hops;
            const auto& e = d.early();
            if (! e.voiced) continue;
            if (d.earlyLagSamples() + 8 < d.lagSamples()) ++newer;
            const int at = static_cast<int> (i) - d.earlyLagSamples();
            if (at < static_cast<int> (0.08 * fs)) continue;
            ++voiced;
            err.push_back (std::abs (1200.0 * std::log2 (static_cast<double> (e.hz) / sig.f0[static_cast<size_t> (at)])));
        }
        std::sort (err.begin(), err.end());
        const double med = err.empty() ? 999.0 : err[err.size() / 2];
        std::printf ("alto vibrato, early median %.2f cents, voiced %.0f %%, newer than centre %.0f %%\n", med, 100.0 * voiced / std::max (1, hops), 100.0 * newer / std::max (1, hops));
        check (med < 8.0, fmt ("early vibrato median %.2f cents", med));
        check (voiced > hops / 2, "early vibrato stayed voiced");
        check (newer > hops / 2, "early vibrato is newer than the centre lag");
    }
    {
        PitchDetector d; d.prepare (fs); d.setVoiceType (VoiceType::altoTenor); d.reset();
        int voiced = 0;
        Rng rng (1);
        for (int i = 0; i < static_cast<int> (fs); ++i)
        {
            if (! d.pushSample (static_cast<float> (0.2 * rng.gauss()))) continue;
            if (d.early().voiced) ++voiced;
        }
        check (voiced == 0, fmt ("early on noise: %.0f voiced hops", static_cast<double> (voiced)));
    }
}
} // namespace

int main (int argc, char** argv)
{
    const std::string only = argc > 1 ? argv[1] : "";     // optional: run one section
    const auto want = [&] (const char* n) { return only.empty() || only == n; };
    if (want ("accuracy"))   testAccuracy();
    if (want ("lag"))        testLag();
    if (want ("jumps"))      testJumps();
    if (want ("voicing"))    testVoicing();
    if (want ("robustness")) testRobustness();
    if (want ("cpu"))        testCpu();
    if (want ("early"))      testEarly();
    std::printf ("\n%s (%d failed checks, %d known shortfalls)\n", failures ? "FAILED" : "PASSED", failures, shortfalls);
    return failures ? 1 : 0;
}
