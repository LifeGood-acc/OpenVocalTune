// Live mode of the delay-line shifter: announced latency, unity transparency, pitch accuracy, block independence,
// robustness, and the routing of QualityMode::live through createShifter() and the engine.
// Plain executable: non-zero exit on failure, prints measured numbers.
#include "../dsp/engine/Engine.h"
#include "../dsp/shift_cycle/CycleShifter.h"
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <vector>

using namespace ovt;

namespace
{
constexpr double kPi = 3.14159265358979323846;
int failures = 0;

void check (bool ok, const char* what, double value, double limit)
{
    std::printf ("%s %-58s %10.4g  (limit %g)\n", ok ? "ok  " : "FAIL", what, value, limit);
    if (! ok) ++failures;
}

// Glottal pulse train through three formant resonators, with vibrato, jitter and breath noise.
struct Voice
{
    std::vector<float> x, f0;
    Voice (double sr, double hz, double seconds, bool vibrato, std::uint32_t seed)
    {
        const auto n = static_cast<size_t> (sr * seconds);
        x.resize (n); f0.resize (n);
        std::uint32_t rng = seed;
        const auto rnd = [&rng] { rng = rng * 1664525u + 1013904223u; return static_cast<double> (rng >> 8) / static_cast<double> (1u << 24) - 0.5; };
        const double fc[3] = { 650.0, 1150.0, 2600.0 }, bw[3] = { 80.0, 100.0, 140.0 }, gain[3] = { 1.0, 0.6, 0.3 };
        double y1[3] = {}, y2[3] = {}, ph = 0.0, jit = 0.0, peak = 1.0e-9;
        for (size_t i = 0; i < n; ++i)
        {
            const double t = static_cast<double> (i) / sr;
            if (ph == 0.0 || ph + hz / sr >= 1.0) jit = vibrato ? 0.004 * rnd() : 0.0;
            const double f = hz * std::exp2 ((vibrato ? 0.4 * std::sin (2 * kPi * 5.5 * t) : 0.0) / 12.0) * (1.0 + jit);
            f0[i] = static_cast<float> (f);
            ph += f / sr; if (ph >= 1.0) ph -= 1.0;
            const double g = (ph < 0.4 ? std::sin (kPi * ph / 0.4) : (ph < 0.5 ? -1.6 * std::sin (kPi * (ph - 0.4) / 0.1) : 0.0)) + 0.02 * rnd();
            double out = 0.0;
            for (int k = 0; k < 3; ++k)
            {
                const double r = std::exp (-kPi * bw[k] / sr), w = 2 * kPi * fc[k] / sr;
                const double y = g + 2 * r * std::cos (w) * y1[k] - r * r * y2[k];
                y2[k] = y1[k]; y1[k] = y; out += gain[k] * y;
            }
            const double fade = std::min (1.0, std::min (t, seconds - t) / 0.02);
            x[i] = static_cast<float> (out * fade);
            peak = std::max (peak, std::abs (out));
        }
        for (auto& v : x) v *= static_cast<float> (0.5 / peak);
    }
};

std::vector<float> render (IPitchShifter& s, const std::vector<float>& x, const std::vector<ShiftFrame>& fr, int block, std::uint32_t wild = 0)
{
    std::vector<float> y (x.size());
    std::uint32_t rng = wild;
    for (size_t p = 0; p < x.size();)
    {
        int m = block;
        if (wild != 0) { rng = rng * 1664525u + 1013904223u; m = 1 + static_cast<int> ((rng >> 10) % 300u); }
        m = static_cast<int> (std::min<size_t> (static_cast<size_t> (m), x.size() - p));
        const float* in[1] = { x.data() + p }; float* out[1] = { y.data() + p };
        s.process (in, out, 1, m, fr.data() + p);
        p += static_cast<size_t> (m);
    }
    return y;
}

// Mean frequency of a steady tone in [a, b): the autocorrelation peak near ten expected periods, parabola through three lags.
double meanHz (const std::vector<float>& y, size_t a, size_t b, double sr, double roughHz)
{
    const double centre = 10.0 * sr / roughHz;
    const int lo = static_cast<int> (centre * 0.985), hi = static_cast<int> (centre * 1.015) + 1;
    std::vector<double> c (static_cast<size_t> (hi - lo + 3));
    for (int lag = lo - 1; lag <= hi + 1; ++lag)
    {
        double xy = 0, xx = 1e-12, yy = 1e-12;
        for (size_t i = a + static_cast<size_t> (lag); i < b; ++i)
        {
            const double u = y[i], v = y[i - static_cast<size_t> (lag)];
            xy += u * v; xx += u * u; yy += v * v;
        }
        c[static_cast<size_t> (lag - lo + 1)] = xy / std::sqrt (xx * yy);
    }
    size_t best = 1;
    for (size_t i = 1; i + 1 < c.size(); ++i) if (c[i] > c[best]) best = i;
    const double den = c[best - 1] - 2.0 * c[best] + c[best + 1];
    const double off = den < -1e-12 ? 0.5 * (c[best - 1] - c[best + 1]) / den : 0.0;
    return 10.0 * sr / (static_cast<double> (lo) - 1.0 + static_cast<double> (best) + off);
}

// Vowels and hissing consonants in turn (180 ms and 90 ms, 6 ms crossfade). f0 is 0 in the consonants.
struct Phrase
{
    std::vector<float> x, f0;
    std::vector<size_t> on, off;                             // where the consonants begin and end
    Phrase (double sr, double hz, double seconds)
    {
        Voice vo (sr, hz, seconds, true, 11);
        x = vo.x; f0 = vo.f0;
        const auto vowel = static_cast<size_t> (0.18 * sr), hiss = static_cast<size_t> (0.09 * sr);
        const double edge = 0.006 * sr;
        std::uint32_t rng = 4;
        double n1 = 0.0, n2 = 0.0;
        for (size_t i = 0; i < x.size(); ++i)
        {
            rng = rng * 1664525u + 1013904223u;
            const double n = static_cast<double> (rng >> 8) / static_cast<double> (1u << 24) - 0.5;
            const double h = 0.05 * (n - 2.0 * n1 + n2);     // rises towards the top
            n2 = n1; n1 = n;
            const size_t at = i % (vowel + hiss);
            const double in = static_cast<double> (at) - static_cast<double> (vowel), left = static_cast<double> (vowel + hiss - at);
            const double w = at < vowel ? 0.0 : std::min (1.0, std::min (in, left) / edge);
            if (at == vowel) on.push_back (i);
            if (at == 0 && i > 0) off.push_back (i);
            if (at >= vowel) f0[i] = 0.0f;
            x[i] = static_cast<float> ((1.0 - w) * x[i] + w * h);
        }
    }
};

// Level of the band above 5 kHz (4th order), one rms value per millisecond over 3 ms.
std::vector<double> topLevel (const std::vector<float>& x, double sr)
{
    std::vector<double> v (x.begin(), x.end());
    const double w = std::tan (kPi * 5000.0 / sr);
    for (const double q : { 1.84775907, 0.76536686 })
    {
        const double k = 1.0 / (1.0 + q * w + w * w), a1 = 2.0 * (w * w - 1.0) * k, a2 = (1.0 - q * w + w * w) * k;
        double z1 = 0.0, z2 = 0.0;
        for (auto& s : v)
        {
            const double o = k * s + z1;
            z1 = -2.0 * k * s - a1 * o + z2; z2 = k * s - a2 * o;
            s = o;
        }
    }
    const auto n = static_cast<size_t> (0.001 * sr);
    std::vector<double> p (v.size() / n);
    for (size_t i = 0; i < p.size() * n; ++i) p[i / n] += v[i] * v[i] / static_cast<double> (n);
    std::vector<double> r (p.size());
    for (size_t i = 1; i + 1 < p.size(); ++i) r[i] = std::sqrt ((p[i - 1] + p[i] + p[i + 1]) / 3.0);
    return r;
}
} // namespace

int main()
{
    // 1. announced latency: 2.5 ms at every rate, voice type and quality
    double worst = 0.0;
    for (double sr : { 44100.0, 48000.0, 88200.0, 96000.0, 192000.0 })
        for (int v = 0; v < 5; ++v)
            for (int q = 0; q < 3; ++q)
            {
                auto s = makeLiveShifter();
                s->prepare (sr, 512, 2);
                s->setVoiceType (static_cast<VoiceType> (v)); s->setQuality (static_cast<QualityMode> (q));
                worst = std::max (worst, std::abs (1000.0 * s->latencySamples() / sr - 2.5));
            }
    check (worst < 0.03, "latency: largest distance from 2.5 ms, all rates/voices", worst, 0.03);

    const double sr = 48000.0;
    // 2. unity is a plain delay
    {
        Voice vo (sr, 196.0, 1.0, true, 5);
        std::vector<ShiftFrame> fr (vo.x.size());
        for (size_t i = 0; i < fr.size(); ++i) fr[i] = { vo.f0[i], 1.0f, 1.0f };
        auto s = makeLiveShifter(); s->prepare (sr, 512, 1); s->setVoiceType (VoiceType::altoTenor); s->reset();
        const int L = s->latencySamples();
        const auto y = render (*s, vo.x, fr, 64);
        double err = 0.0;
        for (size_t i = static_cast<size_t> (L); i < y.size(); ++i) err = std::max (err, static_cast<double> (std::abs (y[i] - vo.x[i - static_cast<size_t> (L)])));
        check (err < 1.0e-6, "unity: largest difference to the delayed input", err, 1.0e-6);
    }
    // 3. pitch accuracy and level on voices of three ranges, with the control arriving late (lag 9.3 ms > latency)
    struct Case { VoiceType v; double hz; double st; };
    for (const Case c : { Case { VoiceType::soprano, 523.0, 1.0 }, Case { VoiceType::soprano, 392.0, -2.0 }, Case { VoiceType::altoTenor, 196.0, 2.0 },
                          Case { VoiceType::altoTenor, 147.0, -1.0 }, Case { VoiceType::lowMale, 98.0, 1.0 }, Case { VoiceType::lowMale, 82.4, -3.0 } })
    {
        Voice vo (sr, c.hz, 1.5, false, 9);
        const int lag = static_cast<int> (0.0093 * sr);
        const float ratio = static_cast<float> (std::exp2 (c.st / 12.0));
        std::vector<ShiftFrame> fr (vo.x.size());
        for (size_t i = 0; i < fr.size(); ++i) fr[i] = { vo.f0[i >= static_cast<size_t> (lag) ? i - static_cast<size_t> (lag) : 0], ratio, 1.0f };
        auto s = makeLiveShifter(); s->prepare (sr, 512, 1); s->setVoiceType (c.v); s->setControlLag (lag); s->reset();
        const auto y = render (*s, vo.x, fr, 32);
        const auto a = static_cast<size_t> (0.3 * sr), b = static_cast<size_t> (1.3 * sr);
        const double cents = 1200.0 * std::log2 (meanHz (y, a, b, sr, c.hz * ratio) / (c.hz * ratio));
        double ex = 0, ey = 0;
        for (size_t i = a; i < b; ++i) { ex += vo.x[i] * vo.x[i]; ey += y[i] * y[i]; }
        char name[96];
        std::snprintf (name, sizeof name, "%.0f Hz %+.0f st: mean pitch error, cents", c.hz, c.st);
        check (std::abs (cents) < 3.0, name, cents, 3.0);
        std::snprintf (name, sizeof name, "%.0f Hz %+.0f st: level change, dB", c.hz, c.st);
        const double db = 10.0 * std::log10 (ey / ex);
        check (std::abs (db) < 1.5, name, db, 1.5);
    }
    // 4. block partitioning does not change the output; NaN-free and bounded on hostile input
    {
        Voice vo (sr, 220.0, 1.0, true, 3);
        std::vector<ShiftFrame> fr (vo.x.size());
        for (size_t i = 0; i < fr.size(); ++i) fr[i] = { vo.f0[i], static_cast<float> (std::exp2 (0.2 * std::sin (2 * kPi * 1.3 * static_cast<double> (i) / sr))), 1.0f };
        auto a = makeLiveShifter(); a->prepare (sr, 512, 1); a->reset();
        auto b = makeLiveShifter(); b->prepare (sr, 512, 1); b->reset();
        const auto ya = render (*a, vo.x, fr, 64), yb = render (*b, vo.x, fr, 0, 77);
        double d = 0.0;
        for (size_t i = 0; i < ya.size(); ++i) d = std::max (d, static_cast<double> (std::abs (ya[i] - yb[i])));
        check (d < 1.0e-5, "block partitioning: largest difference", d, 1.0e-5);

        std::vector<float> noise (static_cast<size_t> (sr * 0.5));
        std::uint32_t rng = 1;
        std::vector<ShiftFrame> wild (noise.size());
        ShiftFrame cur;
        for (size_t i = 0; i < noise.size(); ++i)
        {
            rng = rng * 1664525u + 1013904223u;
            noise[i] = (rng >> 31) != 0u ? 1.0f : -1.0f;
            if ((rng >> 8) % 500u == 0u) cur = { (rng & 3u) == 0u ? 0.0f : 60.0f + static_cast<float> ((rng >> 12) % 900u), 0.5f + static_cast<float> ((rng >> 4) % 1500u) / 1000.0f, 1.0f };
            if (i % 7919 == 0) noise[i] = std::nanf ("");
            wild[i] = cur;
        }
        auto s = makeLiveShifter(); s->prepare (sr, 512, 1); s->reset();
        const auto y = render (*s, noise, wild, 0, 5);
        double peak = 0.0; int bad = 0;
        for (float v : y) { if (! std::isfinite (v)) ++bad; else peak = std::max (peak, static_cast<double> (std::abs (v))); }
        check (bad == 0, "hostile input: non-finite output samples", bad, 0);
        check (peak < 4.0, "hostile input: output peak", peak, 4.0);
    }
    // 5. routing: createShifter() and the engine give 2.5 ms for QualityMode::live and leave the other modes alone
    {
        auto plain = createShifter (ShifterKind::automatic);
        plain->prepare (sr, 512, 2);
        plain->setQuality (QualityMode::lowLatency);  const int low = plain->latencySamples();
        plain->setQuality (QualityMode::highQuality); const int high = plain->latencySamples();
        plain->setQuality (QualityMode::live);        const int live = plain->latencySamples();
        std::printf ("     createShifter(automatic): low %.2f ms, high %.2f ms, live %.2f ms (%s)\n", low / 48.0, high / 48.0, live / 48.0, plain->name());
        check (live == 120, "factory: live latency in samples at 48 kHz", live, 120);
        check (low > live && high > low, "factory: low latency and high quality keep their own arms", low, live);

        Engine e;
        e.prepare (sr, 256, 2);
        EngineParams p; p.quality = QualityMode::live; p.voice = VoiceType::altoTenor;
        e.setParams (p);
        check (e.latencyFor (VoiceType::altoTenor, QualityMode::live) == 120, "engine: latencyFor (altoTenor, live)", e.latencyFor (VoiceType::altoTenor, QualityMode::live), 120);
        Voice vo (sr, 200.0, 1.0, true, 2);
        std::vector<float> l = vo.x, r = vo.x;
        int bad = 0; double peak = 0.0;
        for (size_t pos = 0; pos + 256 <= l.size(); pos += 256)
        {
            float* io[2] = { l.data() + pos, r.data() + pos };
            e.setParams (p);
            e.process (io, io, 2, 256);
        }
        for (float v : l) { if (! std::isfinite (v)) ++bad; peak = std::max (peak, static_cast<double> (std::abs (v))); }
        check (bad == 0 && peak > 0.05 && peak < 2.0, "engine in live mode: output peak", peak, 2.0);
    }
    // 6. consonants after transposed vowels, formants kept, control late: no burst above 5 kHz, no peak above the vowels
    for (const double hz : { 330.0, 165.0 })
    {
        Phrase ph (sr, hz, 2.16);
        const int lag = static_cast<int> (0.0093 * sr);
        const auto in = topLevel (ph.x, sr);
        double inPeak = 0.0;
        for (float v : ph.x) inPeak = std::max (inPeak, static_cast<double> (std::abs (v)));
        for (const double st : { -12.0, -7.0, -5.0, -3.0, 3.0, 7.0, 12.0 })
        {
            const float ratio = static_cast<float> (std::exp2 (st / 12.0));
            std::vector<ShiftFrame> fr (ph.x.size());
            for (size_t i = 0; i < fr.size(); ++i)
            {
                const float f = ph.f0[i >= static_cast<size_t> (lag) ? i - static_cast<size_t> (lag) : 0];
                fr[i] = { f, f > 0.0f ? ratio : 1.0f, 1.0f };
            }
            auto s = makeLiveShifter(); s->prepare (sr, 512, 1); s->setVoiceType (VoiceType::altoTenor); s->setControlLag (lag); s->reset();
            const auto y = render (*s, ph.x, fr, 64);
            const auto out = topLevel (y, sr);
            // against the loudest input within 20 ms (at least 50 dB below its peak), from 5 ms before a consonant to 25 ms after its end
            double gain = -99.0, outPeak = 0.0;
            for (size_t k = 0; k < ph.off.size(); ++k)
                for (size_t i = ph.on[k] / 48 - 5; i < std::min (out.size(), ph.off[k] / 48 + 25); ++i)
                {
                    double local = 0.003 * inPeak;
                    for (size_t j = i - 20; j <= std::min (i + 20, in.size() - 1); ++j) local = std::max (local, in[j]);
                    gain = std::max (gain, 20.0 * std::log10 (std::max (1.0e-9, out[i]) / local));
                }
            for (float v : y) outPeak = std::max (outPeak, static_cast<double> (std::abs (v)));
            char name[96];
            std::snprintf (name, sizeof name, "%.0f Hz %+.0f st: gain above 5 kHz at consonants, dB", hz, st);
            check (gain < 3.0, name, gain, 3.0);
            std::snprintf (name, sizeof name, "%.0f Hz %+.0f st: output peak over input peak, dB", hz, st);
            const double over = 20.0 * std::log10 (outPeak / inPeak);
            check (over < 6.0, name, over, 6.0);
        }
    }
    // 7. the limit on the consonants does not dull the vowels: level above 5 kHz of a steady one, formants kept.
    // `was` is what the shifter gave before it had that limit; downwards this very dark voice loses some of its top anyway.
    struct Top { double st, was; };
    for (const Top c : { Top { -7.0, -5.59 }, Top { -3.0, -3.30 }, Top { 3.0, 0.05 }, Top { 7.0, 0.71 } })
    {
        const double st = c.st;
        Voice vo (sr, 220.0, 1.5, false, 21);
        std::vector<ShiftFrame> fr (vo.x.size());
        for (size_t i = 0; i < fr.size(); ++i) fr[i] = { 220.0f, static_cast<float> (std::exp2 (st / 12.0)), 1.0f };
        auto s = makeLiveShifter(); s->prepare (sr, 512, 1); s->setControlLag (446); s->reset();
        const auto a = topLevel (vo.x, sr), b = topLevel (render (*s, vo.x, fr, 64), sr);
        double ea = 0.0, eb = 0.0;
        for (size_t i = 300; i < 1300; ++i) { ea += a[i] * a[i]; eb += b[i] * b[i]; }
        char name[96];
        const double db = 10.0 * std::log10 (eb / ea);
        std::snprintf (name, sizeof name, "220 Hz %+.0f st: level above 5 kHz of a vowel %+.2f dB, change", st, db);
        check (std::abs (db - c.was) < 0.5, name, db - c.was, 0.5);
    }
    // 8. after reset() nothing of the past is left, also when the voice type changes later
    for (const double rate : { 48000.0, 192000.0 })
    {
        Voice loud (rate, 110.0, 0.8, false, 31), next (rate, 200.0, 0.4, true, 32);
        std::vector<ShiftFrame> fa (loud.x.size()), fb (next.x.size());
        for (size_t i = 0; i < fa.size(); ++i) fa[i] = { loud.f0[i], 0.6f, 1.0f };
        for (size_t i = 0; i < fb.size(); ++i) fb[i] = { next.f0[i], i % 40000 < 20000 ? 0.5f : 1.8f, 1.0f };
        double diff = 0.0, slowest = 0.0;
        for (const auto v : { VoiceType::soprano, VoiceType::altoTenor, VoiceType::lowMale, VoiceType::bassInstrument })
            for (const bool live : { true, false })
            {
                auto used = live ? makeLiveShifter() : makeCycleShifter(), fresh = live ? makeLiveShifter() : makeCycleShifter();
                for (auto* s : { used.get(), fresh.get() }) { s->prepare (rate, 512, 1); s->setVoiceType (v); }
                render (*used, loud.x, fa, 256);
                const auto t0 = std::chrono::steady_clock::now();
                used->reset();
                slowest = std::max (slowest, std::chrono::duration<double, std::milli> (std::chrono::steady_clock::now() - t0).count());
                fresh->reset();
                auto run = [&] (IPitchShifter& s)
                {
                    const std::vector<float> x1 (next.x.begin(), next.x.begin() + 3000), x2 (next.x.begin() + 3000, next.x.end());
                    const std::vector<ShiftFrame> f1 (fb.begin(), fb.begin() + 3000), f2 (fb.begin() + 3000, fb.end());
                    auto y = render (s, x1, f1, 256);
                    s.setVoiceType (VoiceType::bassInstrument);
                    const auto y2 = render (s, x2, f2, 256);
                    y.insert (y.end(), y2.begin(), y2.end());
                    return y;
                };
                const auto ya = run (*used), yb = run (*fresh);
                for (size_t i = 0; i < ya.size(); ++i) diff = std::max (diff, static_cast<double> (std::abs (ya[i] - yb[i])));
            }
        char name[96];
        std::snprintf (name, sizeof name, "%.0f kHz: reset against a fresh instance, largest difference", rate / 1000.0);
        check (diff == 0.0, name, diff, 0.0);
        std::printf ("     %.0f kHz: slowest reset %.3f ms\n", rate / 1000.0, slowest);
    }
    // 9. steps of the ratio, formants kept: the filter has to come and go with the pitch. Largest third difference around the step
    // over that of the steady notes on both sides; mean over the place of the step in the cycle of the voice.
    // With the filter on its fixed grid it was 13.8, 23.5, 3.8, 21.2, 11.5 and 19.0 dB. The last two, the start of a shift, did not gain
    // on this very dark voice: the limits there only say "no worse". What is heard is some 45 dB below the peak.
    struct Step { double from, to, limit; };                 // semitones, dB
    for (const Step c : { Step { 5, 0, 4 }, Step { -5, 0, 9 }, Step { 7, 3, 3 }, Step { -4, 3, 12 }, Step { 0, 5, 13 }, Step { 0, -5, 20 } })
    {
        double sum = 0.0, most = -99.0;
        int count = 0;
        for (const double hz : { 208.0, 330.0 })
        {
            Voice vo (sr, hz, 0.8, false, 21);
            for (size_t k = 0; k < 10; ++k)
            {
                const size_t at = 19200 + k * 53;
                std::vector<ShiftFrame> fr (vo.x.size());
                for (size_t i = 0; i < fr.size(); ++i)
                {
                    const double x = std::min (1.0, std::max (0.0, (static_cast<double> (i) - static_cast<double> (at)) / 96.0));     // 2 ms
                    fr[i] = { static_cast<float> (hz), static_cast<float> (std::exp2 ((c.from + (c.to - c.from) * x) / 12.0)), 1.0f };
                }
                auto s = makeLiveShifter(); s->prepare (sr, 512, 1); s->setVoiceType (VoiceType::altoTenor); s->setControlLag (446); s->reset();
                const auto y = render (*s, vo.x, fr, 64);
                const auto bend = [&y] (size_t a, size_t b)
                {
                    double m = 1.0e-9;
                    for (size_t i = a; i < b; ++i) m = std::max (m, std::abs (static_cast<double> (y[i]) - 3.0 * y[i - 1] + 3.0 * y[i - 2] - y[i - 3]));
                    return m;
                };
                const double db = 20.0 * std::log10 (bend (at - 200, at + 1400) / std::max (bend (at - 3000, at - 300), bend (at + 1500, at + 5000)));
                sum += db; most = std::max (most, db); ++count;
            }
        }
        char name[96];
        std::snprintf (name, sizeof name, "step %+.0f to %+.0f st: bend, dB, worst %+.1f, mean", c.from, c.to, most);
        check (sum / count < c.limit, name, sum / count, c.limit);
    }
    std::printf ("\n%s (%d failed)\n", failures == 0 ? "PASSED" : "FAILED", failures);
    return failures == 0 ? 0 : 1;
}
