// Self-test and metric table for the spectral shifter (race arm C). Plain executable: exit code 0 = all limits held.
// Every quality metric compares with an "ideal" signal: the same synthetic voice sung at f0 * ratio through formants * formantRatio.
#include "../dsp/shift_spectral/SpectralShifter.h"
#include <complex>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <functional>
#include <new>
#include <random>
#include <string>
#include <vector>

#if defined(__GNUC__) || defined(__clang__)
 #define OVT_NOINLINE __attribute__ ((noinline))
#else
 #define OVT_NOINLINE
#endif
static std::atomic<long> gAllocs { 0 };
OVT_NOINLINE void* operator new (std::size_t n) { ++gAllocs; if (void* p = std::malloc (n ? n : 1)) return p; throw std::bad_alloc(); }
OVT_NOINLINE void* operator new[] (std::size_t n) { ++gAllocs; if (void* p = std::malloc (n ? n : 1)) return p; throw std::bad_alloc(); }
OVT_NOINLINE void operator delete (void* p) noexcept { std::free (p); }
OVT_NOINLINE void operator delete[] (void* p) noexcept { std::free (p); }
OVT_NOINLINE void operator delete (void* p, std::size_t) noexcept { std::free (p); }
OVT_NOINLINE void operator delete[] (void* p, std::size_t) noexcept { std::free (p); }

namespace
{
using Vec = std::vector<float>;
using Frames = std::vector<ovt::ShiftFrame>;
constexpr double PI = 3.14159265358979323846;
int failures = 0;

void check (bool ok, const char* what, double value, double limit)
{
    if (! ok) { ++failures; std::printf ("  FAIL %-46s %.4g (limit %.4g)\n", what, value, limit); }
}
double cents (double r) { return 1200.0 * std::log2 (r); }
double dB (double p) { return 10.0 * std::log10 (std::max (p, 1e-30)); }

// ------------------------------------------------------------------ synthetic voice
struct Voice
{
    std::array<double, 6> f { 700, 1150, 2700, 3500, 4600, 7600 }, bw { 90, 110, 150, 220, 300, 700 }, gain { 20, 18, 20, 18, 12, 8 }; // Hz, Hz, dB
    double breath = 0.0;      // aspiration, modulated by the glottal cycle
    double jitter = 0.0, shimmer = 0.0;
    double formantScale = 1.0;
    unsigned seed = 1;
};

double tilt (double hz) { return 1.0 / std::pow (1.0 + (hz / 250.0) * (hz / 250.0), 0.65); }

// f0 per sample (0 = silent source). Returns the voice; phase (cycles) optionally reported.
Vec sing (const std::vector<double>& f0, double fs, const Voice& v, std::vector<double>* phaseOut = nullptr)
{
    const auto n = f0.size();
    Vec out (n);
    std::mt19937 rng (v.seed); std::normal_distribution<double> gauss;
    std::vector<double> amp;
    double phase = 0.0, jit = 0.0, shim = 1.0, lastF = -1.0, gate = 0.0;
    std::array<double, 6> z1 {}, z2 {}, a1 {}, a2 {}, b0 {}, b2 {};
    for (size_t i = 0; i < 6; ++i)
    {
        // peaking section: 0 dB far away, gain[i] at the formant, bw[i] = bandwidth of the pole pair
        const double w = 2 * PI * v.f[i] * v.formantScale / fs, al = std::tan (PI * v.bw[i] * v.formantScale / fs), g = std::pow (10.0, v.gain[i] / 20.0);
        a1[i] = -2 * std::cos (w) / (1 + al); a2[i] = (1 - al) / (1 + al); b0[i] = (1 + al * g) / (1 + al); b2[i] = (1 - al * g) / (1 + al);
    }
    double fHold = 0.0;
    if (phaseOut) phaseOut->resize (n);
    for (size_t t = 0; t < n; ++t)
    {
        double x = 0.0;
        if (f0[t] > 0) fHold = f0[t];
        gate += ((f0[t] > 0 ? 1.0 : 0.0) - gate) * 0.004;
        const double f = fHold;
        if (f > 0)
        {
            const double before = phase;
            phase += f / fs * (1.0 + jit);
            if (std::floor (phase) != std::floor (before)) { jit = v.jitter * gauss (rng); shim = 1.0 + v.shimmer * gauss (rng); }
            if (std::abs (f - lastF) > 0.002 * f)
            {
                lastF = f;
                amp.assign ((size_t) (0.45 * fs / f), 0.0);
                for (size_t k = 0; k < amp.size(); ++k)
                {
                    const double hz = (double) (k + 1) * f;
                    amp[k] = tilt (hz / v.formantScale) * std::clamp ((0.45 * fs - hz) / 1500.0, 0.0, 1.0) * std::sqrt (f / 200.0 / v.formantScale) * 0.05;   // power independent of f0 and of the formant scale
                }
            }
            const std::complex<double> z = std::polar (1.0, 2 * PI * phase);
            std::complex<double> p = z;
            for (double a : amp) { x += a * p.real(); p *= z; }
            x *= shim * gate;
            const double c = 0.5 + 0.5 * std::cos (2 * PI * phase);
            x += v.breath * gate * (0.3 + 0.7 * c * c) * gauss (rng);
        }
        for (size_t i = 0; i < 6; ++i)
        {
            const double y = b0[i] * x + z1[i];
            z1[i] = a1[i] * (x - y) + z2[i]; z2[i] = b2[i] * x - a2[i] * y; x = y;
        }
        out[t] = (float) x;
        if (phaseOut) (*phaseOut)[t] = phase;
    }
    return out;
}

// ------------------------------------------------------------------ running the shifter
struct Setup { ovt::QualityMode q = ovt::QualityMode::highQuality; ovt::VoiceType v = ovt::VoiceType::altoTenor; int lag = 0; double fs = 48000; };

// CPU time of this thread in seconds, so that other load on the machine does not count.
#ifdef _WIN32
double cpuNow() { return (double) std::clock() / CLOCKS_PER_SEC; }
#else
double cpuNow() { timespec t {}; clock_gettime (CLOCK_THREAD_CPUTIME_ID, &t); return (double) t.tv_sec + 1e-9 * (double) t.tv_nsec; }
#endif
#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__) || (defined(__GNUC__) && ! defined(__OPTIMIZE__))
constexpr bool judgeCpu = false;     // instrumented or unoptimised build: print only
#else
constexpr bool judgeCpu = true;
#endif

std::vector<Vec> run (const std::vector<Vec>& in, const Frames& fr, const Setup& s, int block = 256, int* latency = nullptr, const std::vector<int>* sizes = nullptr)
{
    auto sh = ovt::makeSpectralShifter();
    sh->setVoiceType (s.v); sh->setQuality (s.q);
    int maxB = block;
    if (sizes) for (int b : *sizes) maxB = std::max (maxB, b);
    sh->prepare (s.fs, maxB, (int) in.size());
    sh->setControlLag (s.lag);
    const int n = (int) in[0].size();
    std::vector<Vec> out (in.size(), Vec ((size_t) n));
    if (latency) *latency = sh->latencySamples();
    size_t turn = 0;
    for (int p = 0; p < n;)
    {
        const int b = std::min (n - p, sizes ? (*sizes)[turn++ % sizes->size()] : block);
        const float* ip[2]; float* op[2];
        for (size_t c = 0; c < in.size(); ++c) { ip[c] = in[c].data() + p; op[c] = out[c].data() + p; }
        sh->process (ip, op, (int) in.size(), b, fr.data() + p);
        p += b;
    }
    return out;
}

// Control stream for lag L: the frame at n describes the input sample n - L.
Frames makeFrames (const std::vector<double>& f0, const std::function<double (size_t)>& ratio, const std::function<double (size_t)>& formant, int lag = 0)
{
    Frames f (f0.size());
    for (size_t n = 0; n < f.size(); ++n)
    {
        const size_t i = n >= (size_t) lag ? n - (size_t) lag : 0;
        f[n] = { (float) f0[i], (float) ratio (i), (float) formant (i) };
    }
    return f;
}
Vec aligned (const Vec& y, const int& latency) { Vec r (y.size(), 0.0f); std::copy (y.begin() + latency, y.end(), r.begin()); return r; }

// ------------------------------------------------------------------ measuring
double readAt (const Vec& y, double pos)
{
    const auto i = (long) std::floor (pos);
    const double f = pos - (double) i;
    double s = 0;
    for (long k = -23; k <= 24; ++k)
    {
        if (i + k < 0 || i + k >= (long) y.size()) continue;
        const double x = (double) k - f, u = x / 24.5;
        s += y[(size_t) (i + k)] * (std::abs (x) < 1e-9 ? 1.0 : std::sin (PI * x) / (PI * x)) * (0.5 + 0.5 * std::cos (PI * u));
    }
    return s;
}

struct Harmonics { std::vector<std::complex<double>> a; double harmonic = 0, rest = 0, harmonicHi = 0, restHi = 0; };

// Period-synchronous high-resolution spectrum: y is warped so that the phase track is linear, then 24 periods are windowed (4-term, -92 dB).
Harmonics analyse (const Vec& y, const std::vector<double>& phase, size_t start, double fs)
{
    constexpr int per = 24;
    const double f = (phase[start + 200] - phase[start]) / 200.0 * fs;
    int P = 2; while (P < fs / f) P *= 2;
    const int N = per * P;
    std::vector<std::complex<double>> x ((size_t) N);
    size_t t = start; double wsum = 0, w2 = 0;
    for (int i = 0; i < N; ++i)
    {
        const double target = phase[start] + (double) i / P;
        while (t + 1 < phase.size() - 1 && phase[t + 1] <= target) ++t;
        const double pos = (double) t + (target - phase[t]) / (phase[t + 1] - phase[t]);
        const double u = 2 * PI * i / N, w = 0.35875 - 0.48829 * std::cos (u) + 0.14128 * std::cos (2 * u) - 0.01168 * std::cos (3 * u);
        x[(size_t) i] = w * readAt (y, pos); wsum += w; w2 += w * w;
    }
    // N = 3 * 2^m: three radix-2 transforms combined
    std::vector<std::complex<double>> X ((size_t) N);
    std::function<void (std::complex<double>*, int, int, std::complex<double>*)> fft = [&] (std::complex<double>* in, int n, int stride, std::complex<double>* o)
    {
        if (n == 1) { o[0] = in[0]; return; }
        const int r = n % 2 == 0 ? 2 : 3, m = n / r;
        for (int j = 0; j < r; ++j) fft (in + j * stride, m, stride * r, o + j * m);
        for (int k = 0; k < m; ++k)
        {
            std::complex<double> v[3];
            for (int j = 0; j < r; ++j) v[j] = o[j * m + k] * std::polar (1.0, -2 * PI * j * k / n);
            for (int q = 0; q < r; ++q) { o[q * m + k] = 0; for (int j = 0; j < r; ++j) o[q * m + k] += v[j] * std::polar (1.0, -2 * PI * j * q / r); }
        }
    };
    fft (x.data(), N, 1, X.data());
    Harmonics h; h.a.push_back (0);
    for (int k = 1; k * f < 18000 && k < P / 2; ++k) h.a.push_back (2.0 * X[(size_t) (k * per)] / wsum);
    for (int b = per / 2; b < N / 2; ++b)
    {
        const double hz = b * f / per, e = std::norm (X[(size_t) b]);
        if (hz > 16000) break;
        const int d = std::abs ((b + per / 2) % per - per / 2);
        (d <= 4 ? h.harmonic : h.rest) += e;
        if (hz > 5000) (d <= 4 ? h.harmonicHi : h.restHi) += e;
    }
    (void) w2;
    return h;
}

struct Quality { double hnr = 0, hnrIdeal = 0, hnrHi = 0, hnrHiIdeal = 0, formant = 0, formantHi = 0, cents = 0, jitterCents = 0, rough = 0, roughIdeal = 0, crest = 0, crestIdeal = 0, phase = 0; };

double periodRoughness (const Vec& y, const std::vector<double>& phase, size_t a, size_t b)
{
    // deviation of the per-period level (two-period frames) from its slow trend, dB rms
    std::vector<double> l;
    size_t s = a;
    for (size_t t = a; t < b; ++t)
        if (std::floor (phase[t]) != std::floor (phase[t - 1]))
        {
            double e = 1e-12; for (size_t i = s; i < t; ++i) e += (double) y[i] * y[i];
            if (s > a) l.push_back (dB (e / (double) (t - s)));
            s = t;
        }
    double acc = 0; int n = 0;
    for (size_t i = 6; i + 6 < l.size(); ++i)
    {
        double m = 0; for (size_t j = i - 6; j <= i + 6; ++j) m += l[j] / 13.0;
        acc += (l[i] - m) * (l[i] - m); ++n;
    }
    return n ? std::sqrt (acc / n) : 0;
}
double crestDb (const Vec& y, size_t a, size_t b)
{
    std::vector<double> c;
    for (size_t s = a; s + 2400 < b; s += 2400)
    {
        double p = 0, e = 0; for (size_t i = s; i < s + 2400; ++i) { p = std::max (p, (double) std::abs (y[i])); e += (double) y[i] * y[i]; }
        c.push_back (dB (p * p / (e / 2400 + 1e-20)));
    }
    std::sort (c.begin(), c.end());
    return c.empty() ? 0 : c[c.size() / 2];
}

Quality compare (const Vec& y, const Vec& ideal, const std::vector<double>& phase, double fs, double from, double to)
{
    Quality q;
    const auto a = (size_t) (from * fs), b = (size_t) (to * fs);
    double h = 0, r = 0, hi = 0, ri = 0, h2 = 0, r2 = 0, hi2 = 0, ri2 = 0, fe = 0, feH = 0; int nf = 0, nh = 0;
    std::vector<double> dev; std::vector<double> prev; double prevPhase = 0; size_t prevStart = 0; (void) prevPhase;
    double ph = 0; int np = 0;
    for (size_t s = a; ; s += (size_t) (0.07 * fs))
    {
        const double f = (phase[s + 200] - phase[s]) / 200.0 * fs;
        if (s + (size_t) (27 * fs / f) > b) break;
        const auto Y = analyse (y, phase, s, fs), I = analyse (ideal, phase, s, fs);
        h += Y.harmonic; r += Y.rest; hi += I.harmonic; ri += I.rest; h2 += Y.harmonicHi; r2 += Y.restHi; hi2 += I.harmonicHi; ri2 += I.restHi;
        double lin = 0;
        for (size_t k = 1; k < std::min (Y.a.size(), I.a.size()); ++k)
        {
            const double hz = (double) k * f, e = 0.5 * dB (std::norm (Y.a[k])) * 2 - dB (std::norm (I.a[k]));
            if (hz >= 100 && hz <= 5000) { fe += std::abs (e); ++nf; } else if (hz > 5000 && hz < 16000) { feH += std::abs (e); ++nh; }
        }
        // phase of the first harmonics relative to the expected track: its slope is the pitch error
        std::vector<double> now;
        for (size_t k = 1; k <= 4; ++k) { now.push_back (std::arg (Y.a[k] / std::polar (1.0, 2 * PI * (double) k * phase[s])) / (2 * PI)); (void) lin; }
        // relative (vertical) phase error against the ideal pulse shape after removing a common delay
        {
            const double d1 = std::arg (Y.a[1] / I.a[1]);
            for (size_t k = 2; k <= 10 && k < Y.a.size(); ++k) { const double e = std::remainder (std::arg (Y.a[k] / I.a[k]) - (double) k * d1, 2 * PI); ph += e * e; ++np; }
        }
        if (! prev.empty())
            for (size_t k = 0; k < 4; ++k)
            {
                const double d = std::remainder (now[k] - prev[k], 1.0) / (double) (k + 1) / ((double) (s - prevStart) / fs);
                dev.push_back (cents (1.0 + d / f));
            }
        prev = now; prevStart = s;
    }
    q.hnr = dB (h / r); q.hnrIdeal = dB (hi / ri); q.hnrHi = dB (h2 / r2); q.hnrHiIdeal = dB (hi2 / ri2);
    q.formant = nf ? fe / nf : 0; q.formantHi = nh ? feH / nh : 0; q.phase = np ? std::sqrt (ph / np) : 0;
    double j = 0; for (double d : dev) j += d * d;
    q.jitterCents = dev.empty() ? 0 : std::sqrt (j / (double) dev.size());
    for (auto& d : dev) d = std::abs (d);
    std::sort (dev.begin(), dev.end());
    q.cents = dev.empty() ? 0 : dev[dev.size() / 2];
    q.rough = periodRoughness (y, phase, a, b); q.roughIdeal = periodRoughness (ideal, phase, a, b);
    q.crest = crestDb (y, a, b); q.crestIdeal = crestDb (ideal, a, b);
    return q;
}

// Largest 1 ms burst above 6 kHz relative to the loudest burst of a reference: > 0 dB means something audible that the reference lacks.
double clickDb (const Vec& y, const Vec& ref, double fs, size_t from, size_t to)
{
    const auto peak = [&] (const Vec& v)
    {
        const double a = std::exp (-2 * PI * 6000 / fs);
        double l1 = 0, l2 = 0, l3 = 0, e = 0, best = 0; const double g = 1.0 - std::exp (-1.0 / (0.0007 * fs));
        for (size_t i = 0; i < to; ++i)
        {
            double x = v[i];
            l1 = (1 - a) * x + a * l1; x -= l1; l2 = (1 - a) * x + a * l2; x -= l2; l3 = (1 - a) * x + a * l3; x -= l3;
            e += g * (x * x - e); if (i >= from) best = std::max (best, e);
        }
        return best;
    };
    return dB (peak (y) / (peak (ref) + 1e-20));
}
double nullDb (const Vec& y, const Vec& x, size_t a, size_t b)
{
    double e = 0, s = 1e-20; for (size_t i = a; i < b; ++i) { const double d = (double) y[i] - x[i]; e += d * d; s += (double) x[i] * x[i]; }
    return dB (e / s);
}
const char* modeName (ovt::QualityMode q) { return q == ovt::QualityMode::lowLatency ? "LL" : "HQ"; }

std::vector<double> track (double seconds, double fs, const std::function<double (double)>& f)
{
    std::vector<double> t ((size_t) (seconds * fs)); for (size_t i = 0; i < t.size(); ++i) t[i] = f ((double) i / fs); return t;
}
} // namespace

// ------------------------------------------------------------------ cases
namespace
{
using ovt::QualityMode; using ovt::VoiceType;
constexpr double FS = 48000;
const QualityMode modes[] = { QualityMode::highQuality, QualityMode::lowLatency };

std::vector<double> integrate (const std::vector<double>& f) { std::vector<double> p (f.size()); double a = 0; for (size_t i = 0; i < f.size(); ++i) p[i] = a += f[i] / FS; return p; }

void vowels()
{
    std::printf ("\n== 1-3, 6, 9: vowels. Out / ideal (same voice sung at the target). kind: 0 clean, 1 jitter 0.4%% + shimmer + breath, 2 vibrato +-40 ct + breath\n");
    std::printf ("mode k   f0    st     g | cents  jit | HNR out  in | HF out  in | form lo  hi dB | rough  id | crest  id\n");
    struct C { int kind; double f0, st, g; };           // g 0 = same as ratio
    std::vector<C> cs;
    for (double f : { 110.0, 220.0, 440.0 }) for (double st : { 0.3, -1.0, 2.0, -2.0 }) cs.push_back ({ 0, f, st, 1 });
    for (double f : { 150.0, 300.0 }) for (double st : { -0.3, 1.0, -2.0, 2.0 }) { cs.push_back ({ 1, f, st, 1 }); cs.push_back ({ 2, f, st, 1 }); }
    for (double st : { -5.0, 5.0, -12.0, 12.0 }) { cs.push_back ({ 0, 180, st, 1 }); cs.push_back ({ 2, 180, st, 1 }); }
    for (double st : { 0.0, 1.0, -2.0 }) for (double g : { 0.8, 1.25 }) cs.push_back ({ 0, 150, st, g });
    for (double st : { -2.0, 2.0, 7.0 }) cs.push_back ({ 0, 150, st, 0 });
    for (auto mode : modes) for (const auto& c : cs)
    {
        Voice v; if (c.kind) { v.breath = 0.01; v.shimmer = 0.03; v.jitter = c.kind == 1 ? 0.004 : 0; }
        const double r = std::exp2 (c.st / 12), g = c.g > 0 ? c.g : r;
        const auto f0 = track (1.0, FS, [&] (double t) { return c.kind == 2 ? c.f0 * std::exp2 (0.4 / 12 * std::sin (2 * PI * 5.5 * t)) : c.f0; });
        auto f1 = f0; for (auto& f : f1) f *= r;
        Voice vi = v; vi.formantScale = g;
        const auto x = sing (f0, FS, v), ideal = sing (f1, FS, vi);
        const auto phase = integrate (f1), phaseIn = integrate (f0);
        Setup s; s.q = mode; int L = 0;
        const auto y = run ({ x }, makeFrames (f0, [&] (size_t) { return r; }, [&] (size_t) { return g; }), s, 256, &L);
        const auto Q = compare (aligned (y[0], L), ideal, phase, FS, 0.25, 0.94);
        const auto I = compare (x, x, phaseIn, FS, 0.25, 0.94);
        std::printf ("%s   %d %4.0f %5.1f  %.2f | %5.2f %4.2f | %5.1f %5.1f | %5.1f %5.1f | %5.2f %5.2f | %4.2f %4.2f | %5.1f %5.1f\n", modeName (mode), c.kind, c.f0, c.st, g,
                     Q.cents, Q.jitterCents, Q.hnr, I.hnr, Q.hnrHi, I.hnrHi, Q.formant, Q.formantHi, Q.rough, Q.roughIdeal, Q.crest, Q.crestIdeal);
        const bool small = std::abs (c.st) <= 2;
        check (Q.cents <= 2.0, "median pitch error, cents", Q.cents, 2.0);
        if (c.kind == 0) check (Q.hnr >= (small ? 60 : 45), "HNR of a clean vowel, dB", Q.hnr, small ? 60 : 45);
        else check (Q.hnr >= I.hnr - (small ? 2 : 6), "HNR against the input, dB", Q.hnr, I.hnr - (small ? 2 : 6));
        if (c.kind == 0 && c.f0 <= 220 && small) check (Q.formant <= 1.5, "formant error 0.1-5 kHz, dB", Q.formant, 1.5);
        check (Q.rough <= Q.roughIdeal + 0.25, "period level roughness, dB", Q.rough, Q.roughIdeal + 0.25);
        check (std::abs (Q.crest - Q.crestIdeal) <= (small ? 2.5 : 5), "crest factor deviation, dB", Q.crest - Q.crestIdeal, small ? 2.5 : 5);
    }
}

void transparency()
{
    std::printf ("\n== 4: transparency (null against the delayed input, dB)\n");
    for (auto mode : modes)
    {
        Voice v; v.breath = 0.01; v.jitter = 0.004;
        const auto f0 = track (2.0, FS, [] (double t) { return t > 1.3 && t < 1.7 ? 0.0 : 180.0 * std::exp2 (0.05 * std::sin (30 * t)); });
        const auto x = sing (f0, FS, v);
        Setup s; s.q = mode; int L = 0;
        const auto one = [] (size_t) { return 1.0; };
        const auto a = aligned (run ({ x }, makeFrames (f0, one, one), s, 256, &L)[0], L);
        const double n1 = nullDb (a, x, 0, 90000);
        std::vector<double> none (f0.size(), 0.0);
        const auto b = aligned (run ({ x }, makeFrames (none, [] (size_t) { return 1.3; }, [] (size_t) { return 0.8; }), s, 256, &L)[0], L);
        const double n2 = nullDb (b, x, 0, 90000);
        // shifted voice up to 0.8 s, then noise (unvoiced) with the ratio still set
        std::mt19937 rng (3); std::normal_distribution<float> ga;
        auto f2 = track (2.0, FS, [] (double t) { return t < 0.8 ? 180.0 : 0.0; });
        auto x2 = sing (f2, FS, v);
        for (size_t i = (size_t) (0.8 * FS); i < x2.size(); ++i) x2[i] += 0.05f * ga (rng);
        const auto c = aligned (run ({ x2 }, makeFrames (f2, [] (size_t) { return 1.06; }, one), s, 256, &L)[0], L);
        const double n3 = nullDb (c, x2, (size_t) (0.9 * FS), 90000);
        // shifted voice up to 0.8 s, afterwards in tune
        const auto f3 = track (7.0, FS, [] (double) { return 180.0; });
        const auto x3 = sing (f3, FS, v);
        const auto d = aligned (run ({ x3 }, makeFrames (f3, [] (size_t i) { return i < (size_t) (0.8 * FS) ? 1.06 : 1.0; }, one), s, 256, &L)[0], L);
        const double n4 = nullDb (d, x3, (size_t) (6.0 * FS), (size_t) (6.8 * FS));
        std::printf ("%s unity %.1f | unvoiced with ratio 1.3, formant 0.8: %.1f | noise after shifted vowel %.1f | unity 5 s after a shift %.1f\n", modeName (mode), n1, n2, n3, n4);
        check (n1 < -100, "unity null, dB", n1, -100); check (n2 < -100, "unvoiced null, dB", n2, -100);
        check (n3 < -100, "noise after vowel null, dB", n3, -100); check (n4 < -40, "return to unity null, dB", n4, -40);
    }
}

void artefacts()
{
    std::printf ("\n== 5: clicks. 1 ms peak above 6 kHz against the ideal signal (0 dB = equal), level dips; HNR of the last steady part where given\n");
    const double T = 1.6;
    struct C { const char* name; std::function<double (double)> f0, control, ratio; double limit; };
    const auto steady = [] (double) { return 200.0; };
    std::vector<C> cs = {
        { "scoop -4 st in 150 ms, corrected flat", [] (double t) { return 200 * std::exp2 (-4.0 / 12 * std::exp (-std::max (0.0, t - 0.5) / 0.05) * (t > 0.5)); }, {}, {}, 3 },
        { "glide 1 oct in 0.6 s, +2 st", [] (double t) { return 160 * std::exp2 (std::clamp ((t - 0.5) / 0.6, 0.0, 1.0)); }, {}, [] (double) { return 1.1225; }, 3 },
        { "glide 1 oct quantised to semitones", [] (double t) { return 160 * std::exp2 (std::clamp ((t - 0.4) / 0.8, 0.0, 1.0)); }, {}, [] (double t) { const double s = 12 * std::clamp ((t - 0.4) / 0.8, 0.0, 1.0); return std::exp2 ((std::round (s) - s) / 12); }, 3 },
        { "note jump 200 -> 300 Hz, -1 st", [] (double t) { return t < 0.8 ? 200.0 : 300.0; }, {}, [] (double) { return 0.9439; }, 6 },
        { "note jump 300 -> 170 Hz, +1 st", [] (double t) { return t < 0.8 ? 300.0 : 170.0; }, {}, [] (double) { return 1.0595; }, 6 },
        { "ratio step +1 -> -1 st", steady, {}, [] (double t) { return t < 0.8 ? 1.0595 : 0.9439; }, 3 },
        { "ratio +-1 st square, 20 Hz", steady, {}, [] (double t) { return std::sin (2 * PI * 20 * t) > 0 ? 1.0595 : 0.9439; }, 3 },
        { "voicing toggles 25 ms / 25 ms, +1 st", steady, [] (double t) { return std::fmod (t, 0.05) < 0.025 ? 200.0 : 0.0; }, [] (double) { return 1.0595; }, 3 },
        { "voicing dropouts of 120 ms, +1 st", steady, [] (double t) { return std::fmod (t, 0.4) < 0.28 ? 200.0 : 0.0; }, [] (double) { return 1.0595; }, 3 },
        { "octave-up errors 15 ms, +1 st", steady, [] (double t) { return std::fmod (t, 0.1) < 0.015 ? 400.0 : 200.0; }, [] (double) { return 1.0595; }, 3 },
        { "octave-down errors 15 ms, +1 st", steady, [] (double t) { return std::fmod (t, 0.1) < 0.015 ? 100.0 : 200.0; }, [] (double) { return 1.0595; }, 3 },
        { "random f0 80..800 Hz for 10 ms, +1 st", steady, [] (double t) { const int k = (int) (t / 0.07); return std::fmod (t, 0.07) < 0.01 ? 80.0 * std::exp2 (3.3 * std::fmod (k * 0.618, 1.0)) : 200.0; }, [] (double) { return 1.0595; }, 3 },
        { "f0 20 cents flat, +2 st", steady, [] (double) { return 200 * std::exp2 (-20.0 / 1200); }, [] (double) { return 1.1225; }, 3 },
        { "f0 noise 15 cents rms, +1 st", steady, [] (double t) { const int k = (int) (t / 0.0015); return 200 * std::exp2 (0.018 * std::sin (k * 12.9898) ); }, [] (double) { return 1.0595; }, 3 },
    };
    for (auto mode : modes) for (const auto& c : cs) for (int lagMs : { 0, 12 })
    {
        if (lagMs && mode == QualityMode::highQuality) continue;
        const auto f0 = track (T, FS, c.f0), ctl = c.control ? track (T, FS, c.control) : f0;
        const auto ratio = [&] (size_t i) { const double t = (double) i / FS; return c.ratio ? c.ratio (t) : 200.0 / f0[i]; };
        auto f1 = f0; for (size_t i = 0; i < f1.size(); ++i) f1[i] *= ratio (i);
        const auto x = sing (f0, FS, {}), ideal = sing (f1, FS, {});
        const auto phase = integrate (f1);
        const int lag = lagMs * 48;
        Setup s; s.q = mode; s.lag = lag; int L = 0;
        const auto y = aligned (run ({ x }, makeFrames (ctl, ratio, [] (size_t) { return 1.0; }, lag), s, 256, &L)[0], L);
        const double click = clickDb (y, ideal, FS, 12000, y.size() - 4000);
        // 20 ms level against the ideal: slow deviations are envelope error, sudden ones (against the median of +-50 ms) are cancellation
        double dip = 0, bump = 0, hole = 0;
        std::vector<double> dev;
        for (size_t a = 12000; a + 5000 < y.size(); a += 240)
        {
            double e = 1e-9, i = 1e-9; for (size_t k = a; k < a + 960; ++k) { e += (double) y[k] * y[k]; i += (double) ideal[k] * ideal[k]; }
            dip = std::min (dip, dB (e / i)); bump = std::max (bump, dB (e / i)); dev.push_back (dB (e / i));
        }
        for (size_t k = 10; k + 10 < dev.size(); ++k)
        {
            std::vector<double> m (dev.begin() + (long) k - 10, dev.begin() + (long) k + 11); std::nth_element (m.begin(), m.begin() + 10, m.end());
            hole = std::min (hole, dev[k] - m[10]);
        }
        const auto Q = compare (y, ideal, phase, FS, 1.15, 1.5);
        std::printf ("%s lag %2d ms  %-40s click %5.1f dB  level %5.1f..%4.1f dB, sudden %5.1f  cents %5.2f  HNR %5.1f\n", modeName (mode), lagMs, c.name, click, dip, bump, hole, Q.cents, Q.hnr);
        check (click <= c.limit, "click, dB", click, c.limit);
        check (hole >= -3, "sudden level dip, dB", hole, -3);
    }
}

void robustness()
{
    std::printf ("\n== robustness\n");
    std::mt19937 rng (5); std::uniform_real_distribution<float> u (-1, 1);
    double worst = 0; bool finite = true;
    for (auto mode : modes) for (double fs : { 44100.0, 48000.0, 96000.0, 192000.0 }) for (int sig = 0; sig < 4; ++sig)
    {
        const auto n = (size_t) (0.5 * fs);
        Vec x (n);
        for (size_t i = 0; i < n; ++i) x[i] = sig == 0 ? u (rng) : sig == 1 ? 1.0f : sig == 2 ? 0.0f : (i % 1000 == 7 ? NAN : i % 1777 == 3 ? INFINITY : u (rng));
        Frames fr (n); float f = 200, r = 1, g = 1;
        for (size_t i = 0; i < n; ++i)
        {
            if (i % 97 == 0) { f = u (rng) < -0.3f ? 0.0f : 1000.0f * std::exp2 (4.0f * u (rng)); r = std::exp2 (u (rng)); g = std::exp2 (0.5f * u (rng)); if (sig == 3 && u (rng) > 0.9f) { f = NAN; r = -1; g = INFINITY; } }
            fr[i] = { f, r, g };
        }
        Setup s; s.q = mode; s.fs = fs; s.v = sig % 2 ? VoiceType::bassInstrument : VoiceType::soprano;
        const auto y = run ({ x }, fr, s, 173);
        double p = 0; for (float a : y[0]) { if (! std::isfinite (a)) finite = false; p = std::max (p, (double) std::abs (a)); }
        if (sig == 2) check (p == 0, "silence stays silent", p, 0);
        worst = std::max (worst, p);
    }
    std::printf ("fuzz: finite %d, peak %.2f for +-1 input\n", finite, worst);
    check (finite, "finite output", 0, 0); check (worst < 12, "fuzz peak", worst, 12);

    for (auto mode : modes)
    {
        Voice v; v.breath = 0.01;
        const auto f0 = track (0.8, FS, [] (double t) { return t > 0.4 && t < 0.45 ? 0.0 : 180.0 * std::exp2 (0.1 * std::sin (30 * t)); });
        const auto x = sing (f0, FS, v);
        const auto fr = makeFrames (f0, [] (size_t i) { return i < 9000 ? 1.0 : 1.08; }, [] (size_t i) { return i < 20000 ? 1.0 : 0.9; });
        Setup s; s.q = mode;
        const auto a = run ({ x }, fr, s, 4096);
        double inv = 0;
        for (const auto& sizes : std::vector<std::vector<int>> { { 1 }, { 64 }, { 1, 7, 512, 33, 1000 } })
        {
            const auto b = run ({ x }, fr, s, 1, nullptr, &sizes);
            for (size_t i = 0; i < x.size(); ++i) inv = std::max (inv, (double) std::abs (a[0][i] - b[0][i]));
        }
        Vec x2 = x; for (auto& q : x2) q *= -0.5f;
        const auto st = run ({ x, x2 }, fr, s, 256);
        double e = 0, p = 1e-20; for (size_t i = 0; i < x.size(); ++i) { e += std::pow (st[1][i] + 0.5 * st[0][i], 2); p += std::pow (st[0][i], 2); }
        // in place
        Vec z = x; { auto sh = ovt::makeSpectralShifter(); sh->setQuality (mode); sh->prepare (FS, 256, 1); for (size_t i = 0; i + 256 <= z.size(); i += 256) { float* q = z.data() + i; sh->process (&q, &q, 1, 256, fr.data() + i); } }
        double al = 0; for (size_t i = 0; i + 256 <= z.size(); ++i) al = std::max (al, (double) std::abs (z[i] - a[0][i]));
        std::printf ("%s block invariance: max diff %.3g | anti-phase stereo mismatch %.1f dB | in place diff %.3g\n", modeName (mode), inv, dB (e / p), al);
        check (inv == 0, "block invariance", inv, 0); check (dB (e / p) < -90, "stereo coherence, dB", dB (e / p), -90); check (al < 1e-7, "in-place", al, 1e-7);
    }
}

// A high note moved far up leaves the formants that carried it. Its loudness has to stay, without pumping and without louder breath.
void loudness()
{
    std::printf ("\n== loudness of large upward shifts, formants kept\n");
    for (auto mode : modes)
        for (double hz : { 330.0, 523.0, 660.0 })
        {
            Voice v; v.breath = 0.003;
            const auto f0 = track (1.2, FS, [hz] (double t) { return hz * std::exp2 (0.3 / 12 * std::sin (2 * PI * 5.5 * t)); });
            const auto x = sing (f0, FS, v);
            const Setup s { mode, VoiceType::soprano, 0, FS };
            std::printf ("%s %.0f Hz:", modeName (mode), hz);
            for (double st : { 5.0, 7.0, 12.0 })
            {
                int L = 0;
                const auto y = run ({ x }, makeFrames (f0, [st] (size_t) { return std::exp2 (st / 12); }, [] (size_t) { return 1.0; }), s, 256, &L)[0];
                double low = 1e9, high = -1e9, ein = 0, eout = 0, pin = 0, pout = 0;
                for (size_t a = 14400; a + 2400 + (size_t) L < y.size(); a += 960)
                {
                    double p = 0, q = 0;
                    for (size_t i = a; i < a + 960; ++i)
                    {
                        const double u = x[i], w = y[i + (size_t) L];
                        p += u * u; q += w * w; pin = std::max (pin, std::abs (u)); pout = std::max (pout, std::abs (w));
                    }
                    ein += p; eout += q;
                    low = std::min (low, dB (q / p)); high = std::max (high, dB (q / p));
                }
                const double level = dB (eout / ein), peak = 2 * dB (pout / pin);
                std::printf ("  %+.0f st: level %+.1f (%+.1f .. %+.1f), peak %+.1f dB", st, level, low, high, peak);
                check (std::abs (level) < 4.0, "level after a large shift, dB", level, 4.0);
                check (high - low < 4.0, "spread of the level over 20 ms pieces, dB", high - low, 4.0);
                check (peak < 5.0, "peak against the input, dB", peak, 5.0);
            }
            std::printf ("\n");
        }
}

void latencyAndCpu()
{
    std::printf ("\n== 7, 8: latency and CPU (stereo 48 kHz, blocks of 64, voice at the lower quarter of the range, +1 st, formants kept)\n");
    const char* names[] = { "soprano", "altoTenor", "lowMale", "instrument", "bassInstr" };
    for (auto mode : modes) for (int vt = 0; vt < 5; ++vt)
    {
        const auto v = (VoiceType) vt; const auto range = ovt::rangeFor (v);
        const double hz = range.minHz * std::pow (range.maxHz / range.minHz, 0.15);
        const auto f0 = track (3.0, FS, [&] (double t) { return hz * std::exp2 (0.02 * std::sin (30 * t)); });
        Voice voice; voice.breath = 0.01; const auto x = sing (f0, FS, voice);
        const auto fr = makeFrames (f0, [] (size_t) { return 1.0595; }, [] (size_t) { return 1.0; });
        auto sh = ovt::makeSpectralShifter(); sh->setVoiceType (v); sh->setQuality (mode); sh->prepare (FS, 64, 2);
        Vec l (64), r (64); const float* in[2]; float* out[2] = { l.data(), r.data() };
        std::vector<double> us;
        const long before = gAllocs.load();
        double total = 0; size_t blocks = 0;
        us.reserve (x.size() / 64 + 1);
        const long reserved = gAllocs.load() - before;
        for (size_t i = 0; i + 64 <= x.size(); i += 64)
        {
            in[0] = x.data() + i; in[1] = x.data() + i;
            const double t0 = cpuNow();
            sh->process (in, out, 2, 64, fr.data() + i);
            const double t = (cpuNow() - t0) * 1e6;
            us.push_back (t); total += t; ++blocks;
        }
        const long allocs = gAllocs.load() - before - reserved;
        std::sort (us.begin(), us.end());
        const double ms = sh->latencySamples() / FS * 1000, avg = total / (double) blocks / (64 / FS * 1e6) * 100, p99 = us[us.size() * 99 / 100] / (64 / FS * 1e6) * 100;
        const double limit = mode == QualityMode::lowLatency ? 1500.0 / range.minHz + 3 : 40 + (vt == 4 ? 20 : 0);
        std::printf ("%s %-10s latency %5.2f ms (limit %.1f)   CPU %4.2f %% of a core, 99th percentile block %4.1f %%   allocations %ld\n", modeName (mode), names[vt], ms, limit, avg, p99, allocs);
        check (ms <= limit, "latency, ms", ms, limit); check (allocs == 0, "allocations in process", (double) allocs, 0);
        // Under 5 % on a Mac. On a shared cloud machine the same program took between 5.8 and 10.8 % within minutes, so the limit only
        // catches a real slowdown.
        if (judgeCpu) check (avg < 16, "CPU, %", avg, 16);
    }
    {   // switching while running: no allocation, no gap, no NaN
        const auto f0 = track (1.0, FS, [] (double) { return 200.0; }); const auto x = sing (f0, FS, {});
        const auto fr = makeFrames (f0, [] (size_t) { return 1.0595; }, [] (size_t) { return 1.0; });
        auto sh = ovt::makeSpectralShifter(); sh->prepare (FS, 64, 1);
        Vec o (x.size()); const long before = gAllocs.load(); int k = 0;
        for (size_t i = 0; i + 64 <= x.size(); i += 64, ++k)
        {
            if (k % 60 == 59) { sh->setQuality (k % 120 == 59 ? QualityMode::lowLatency : QualityMode::highQuality); sh->setVoiceType ((VoiceType) (k / 60 % 5)); }
            const float* in = x.data() + i; float* out = o.data() + i; sh->process (&in, &out, 1, 64, fr.data() + i);
        }
        const long allocs = gAllocs.load() - before;
        double low = 0; for (size_t a = 9600; a + 960 < o.size(); a += 240) { double e = 1e-12, s = 1e-12; for (size_t i = a; i < a + 480; ++i) { e += (double) o[i] * o[i]; s += (double) x[i] * x[i]; } low = std::min (low, dB (e / s)); }
        std::printf ("switching mode / voice every 80 ms: allocations %ld, deepest 10 ms level %.1f dB\n", allocs, low);
        check (allocs == 0, "allocations on switching", (double) allocs, 0); check (low > -5, "level gap on switching, dB", low, -5);
    }
    for (double fs : { 96000.0, 192000.0 })
    {
        const auto f0 = track (1.0, fs, [] (double) { return 130.0; }); const auto x = sing (f0, fs, {});
        const auto fr = makeFrames (f0, [] (size_t) { return 1.0595; }, [] (size_t) { return 1.0; });
        Setup s; s.fs = fs; s.q = QualityMode::lowLatency;
        const double t0 = cpuNow(); int L = 0;
        const auto y = run ({ x, x }, fr, s, 256, &L);
        std::printf ("LL %.0f kHz: CPU %.1f %%, latency %.2f ms\n", fs / 1000, 100 * (cpuNow() - t0), L / fs * 1000);
    }
}
} // namespace

int main (int argc, char** argv)
{
    const auto want = [&] (char c) { return argc < 2 || std::strchr (argv[1], c) != nullptr; };
    if (want ('v')) vowels();
    if (want ('t')) transparency();
    if (want ('a')) artefacts();
    if (want ('r')) robustness();
    if (want ('h')) loudness();
    if (want ('l')) latencyAndCpu();
    std::printf ("\n%s (%d limit(s) missed)\n", failures ? "FAILED" : "all limits held", failures);
    return failures ? 1 : 0;
}
