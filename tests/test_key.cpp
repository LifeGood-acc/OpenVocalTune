// Key analysis: accuracy on generated beats with known keys, tuning, rejection of non-musical input, real-time safety, CPU, threads.
#include "Sanitized.h"
#include "../bench/key/KeySynth.h"
#include "key/KeyAnalyzer.h"
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <new>
#include <thread>

// ---- allocation counter ------------------------------------------------------------------------------------------------------
namespace { std::atomic<long> gAllocations { 0 }; thread_local bool gCount = false; }
void* operator new (std::size_t n)
{
    if (gCount) ++gAllocations;
    if (void* p = std::malloc (n == 0 ? 1 : n)) return p;
    throw std::bad_alloc();
}
void* operator new[] (std::size_t n)                     { return ::operator new (n); }
#if defined(__GNUC__) && ! defined(__clang__)
 #pragma GCC diagnostic ignored "-Wmismatched-new-delete"      // malloc and free are paired by the two replacements
#endif
void operator delete (void* p) noexcept                  { std::free (p); }
void operator delete[] (void* p) noexcept                { std::free (p); }
void operator delete (void* p, std::size_t) noexcept     { std::free (p); }
void operator delete[] (void* p, std::size_t) noexcept   { std::free (p); }

namespace
{
int failures = 0;
void check (bool ok, const char* what, double value, double limit)
{
    std::printf ("  %-4s %-58s %9.3f  (limit %.3f)\n", ok ? "ok" : "FAIL", what, value, limit);
    if (! ok) ++failures;
}
void atLeast (const char* what, double v, double limit) { check (v >= limit, what, v, limit); }
void atMost  (const char* what, double v, double limit) { check (v <= limit, what, v, limit); }

bool isMinor (const ovt::KeyCandidate& c) { return c.scale == ovt::Scale::naturalMinor; }

// MIREX audio key detection weights: exact 1, fifth 0.5, relative 0.3, parallel 0.2.
double mirex (int key, bool minor, const ovt::KeyCandidate& c)
{
    const int d = (c.key - key + 12) % 12;
    if (minor == isMinor (c)) return d == 0 ? 1.0 : d == 5 || d == 7 ? 0.5 : 0.0;
    if (d == (minor ? 3 : 9)) return 0.3;
    return d == 0 ? 0.2 : 0.0;
}

ovt::KeyResult analyse (const keysynth::Piece& p, double fs)
{
    const float* ch[2] = { p.l.data(), p.r.data() };
    return ovt::KeyAnalyzer::analyse (ch, 2, static_cast<long long> (p.l.size()), fs);
}

bool sane (const ovt::KeyResult& r)
{
    bool ok = std::isfinite (r.confidence) && r.confidence >= 0.0f && r.confidence <= 1.0f && std::isfinite (r.tuningCents) && std::abs (r.tuningCents) <= 50.0f
           && r.concertA > 420.0f && r.concertA < 460.0f && std::isfinite (r.secondsAnalysed) && r.best.key >= 0 && r.best.key < 12;
    for (float c : r.chroma) ok = ok && std::isfinite (c) && c >= 0.0f && c <= 1.0f;
    for (const auto& c : r.ranking) ok = ok && std::isfinite (c.score) && c.key >= 0 && c.key < 12 && (c.scale == ovt::Scale::major || c.scale == ovt::Scale::naturalMinor);
    return ok;
}

bool same (const ovt::KeyResult& a, const ovt::KeyResult& b)
{
    return a.best.key == b.best.key && a.best.scale == b.best.scale && a.confidence == b.confidence && a.tuningCents == b.tuningCents
        && a.secondsAnalysed == b.secondsAnalysed && a.chroma == b.chroma;
}

// ---- 1: generated beats, seeds never used for fitting ------------------------------------------------------------------------------
void accuracy()
{
    std::printf ("Generated beats (seeds from 900000, 24 s each)\n");
    constexpr int pieces = 48;
    int exact = 0, tuned = 0, inTopThree = 0, sound = 0;
    double weighted = 0.0, confidence = 0.0, worstTuning = 0.0;
    for (int i = 0; i < pieces; ++i)
    {
        const auto spec = keysynth::randomSpec (900000u + static_cast<unsigned> (i), 24.0f);
        const auto r = analyse (keysynth::render (spec), 44100.0);
        const double m = mirex (spec.key, spec.minor, r.best);
        exact += m == 1.0; weighted += m; confidence += static_cast<double> (r.confidence);
        for (const auto& c : r.ranking) inTopThree += c.key == spec.key && isMinor (c) == spec.minor;
        const double err = std::abs (static_cast<double> (r.tuningCents - spec.detuneCents));
        worstTuning = std::max (worstTuning, err);
        tuned += err < 6.0;
        sound += sane (r);
        if (m < 1.0)
            std::printf ("       %-8s true %2d %s, found %2d %s, confidence %.2f, detuned %+.0f\n", keysynth::styleName (spec.style), spec.key, spec.minor ? "minor" : "major",
                         r.best.key, isMinor (r.best) ? "minor" : "major", static_cast<double> (r.confidence), static_cast<double> (spec.detuneCents));
    }
    atLeast ("exact key", static_cast<double> (exact) / pieces, 0.85);
    atLeast ("weighted score", weighted / pieces, 0.90);
    atLeast ("true key among the first three", static_cast<double> (inTopThree) / pieces, 0.95);
    atLeast ("tuning within 6 cents", static_cast<double> (tuned) / pieces, 0.95);
    atLeast ("results in range", static_cast<double> (sound) / pieces, 1.0);
    std::printf ("       mean confidence %.2f, worst tuning error %.1f cents\n", confidence / pieces, worstTuning);
}

// ---- 2: every key, transposed copies of one piece --------------------------------------------------------------------------------------
void allKeys()
{
    std::printf ("One minor and one major piece in all twelve keys\n");
    int right = 0;
    for (int k = 0; k < 24; ++k)
    {
        keysynth::Spec s;
        s.seed = k < 12 ? 31 : 32; s.style = k < 12 ? keysynth::Style::lofi : keysynth::Style::acoustic;
        s.key = k % 12; s.minor = k < 12; s.seconds = 16.0f;
        const auto r = analyse (keysynth::render (s), 44100.0);
        right += r.best.key == s.key && isMinor (r.best) == s.minor;
    }
    atLeast ("right keys of 24", right, 22.0);
}

// ---- 3: input without a key ----------------------------------------------------------------------------------------------------------
void nothingMusical()
{
    std::printf ("Silence, noise, drums, garbage\n");
    constexpr double fs = 48000.0;
    keysynth::Piece p;
    p.l.assign (static_cast<size_t> (20 * fs), 0.0f); p.r = p.l;
    auto r = analyse (p, fs);
    atMost ("silence: seconds counted", static_cast<double> (r.secondsAnalysed), 0.0);
    atMost ("silence: confidence", static_cast<double> (r.confidence), 0.0);

    keysynth::Rng rng (5);
    for (size_t i = 0; i < p.l.size(); ++i) { p.l[i] = 0.2f * rng.bi(); p.r[i] = 0.2f * rng.bi(); }
    r = analyse (p, fs);
    atMost ("white noise: confidence", static_cast<double> (r.confidence), 0.35);

    std::fill (p.l.begin(), p.l.end(), 0.0f); p.r = p.l;
    for (int b = 0; b < 40; ++b)
    {
        const float t = 0.5f * static_cast<float> (b);
        if (b % 2 == 0) keysynth::detail::addKick (p, 48000.0f, t, 0.8f, 52.0f, 0.12f);
        else            keysynth::detail::addNoise (p, 48000.0f, t, 0.07f, 0.6f, 900.0f, 9000.0f, 0.0f, rng);
        keysynth::detail::addNoise (p, 48000.0f, t + 0.25f, 0.02f, 0.3f, 6000.0f, 16000.0f, 0.1f, rng);
    }
    r = analyse (p, fs);
    atMost ("drums only: confidence", static_cast<double> (r.confidence), 0.45);

    ovt::KeyAnalyzer a;
    a.prepare (fs);
    std::vector<float> bad (4800, 0.0f);
    for (size_t i = 0; i < bad.size(); ++i) bad[i] = i % 3 == 0 ? std::numeric_limits<float>::quiet_NaN() : i % 3 == 1 ? std::numeric_limits<float>::infinity() : 1.0e30f;
    const float* ch[2] = { bad.data(), bad.data() };
    for (int i = 0; i < 50; ++i) a.process (ch, 2, 4800);
    atLeast ("NaN, infinity: result stays in range", sane (a.result()), 1.0);
    const auto spec = keysynth::randomSpec (31, 16.0f);
    const auto good = keysynth::render (spec);
    const float* g[2] = { good.l.data(), good.r.data() };
    a.prepare (44100.0);
    a.process (nullptr, 2, 100); a.process (g, 0, 100); a.process (g, 2, 0);
    a.process (g, 2, static_cast<int> (good.l.size()));
    atLeast ("works again afterwards", same (a.result(), analyse (good, 44100.0)), 1.0);
    a.reset();
    atMost ("reset() forgets", static_cast<double> (a.result().secondsAnalysed), 0.0);
}

// ---- 4: block sizes, channels, sample rates -----------------------------------------------------------------------------------------------
void formats()
{
    std::printf ("Block sizes, channels, sample rates\n");
    keysynth::Spec s; s.seed = 31; s.style = keysynth::Style::lofi; s.key = 5; s.minor = true; s.seconds = 16.0f;
    const auto p = keysynth::render (s);
    const auto reference = analyse (p, 44100.0);
    bool equal = true;
    for (int block : { 1, 37, 512, 4096 })
    {
        ovt::KeyAnalyzer a;
        a.prepare (44100.0);
        for (size_t i = 0; i < p.l.size(); i += static_cast<size_t> (block))
        {
            const float* ch[2] = { p.l.data() + i, p.r.data() + i };
            a.process (ch, 2, static_cast<int> (std::min (static_cast<size_t> (block), p.l.size() - i)));
        }
        equal = equal && same (a.result(), reference);
    }
    atLeast ("same result for blocks of 1, 37, 512, 4096", equal, 1.0);

    const float* mono[1] = { p.l.data() };
    auto r = ovt::KeyAnalyzer::analyse (mono, 1, static_cast<long long> (p.l.size()), 44100.0);
    atLeast ("mono", r.best.key == 5 && isMinor (r.best), 1.0);
    auto anti = p;
    for (size_t i = 0; i < anti.l.size(); ++i) anti.r[i] = -anti.l[i];
    r = analyse (anti, 44100.0);
    atLeast ("right channel inverted", r.best.key == 5 && isMinor (r.best), 1.0);
    for (float fs : { 22050.0f, 48000.0f, 88200.0f, 96000.0f, 192000.0f })
    {
        s.sampleRate = fs; s.seconds = 12.0f;
        r = analyse (keysynth::render (s), static_cast<double> (fs));
        char name[64];
        std::snprintf (name, sizeof name, "%.0f Hz", static_cast<double> (fs));
        atLeast (name, r.best.key == 5 && isMinor (r.best) && std::abs (r.tuningCents) < 6.0f, 1.0);
    }
}

// ---- 5: progress and cancel -------------------------------------------------------------------------------------------------------------
void offline()
{
    std::printf ("Offline analysis\n");
    keysynth::Spec s; s.seed = 31; s.style = keysynth::Style::lofi; s.key = 2; s.seconds = 30.0f;
    const auto p = keysynth::render (s);
    const float* ch[2] = { p.l.data(), p.r.data() };
    float last = 0.0f; bool rising = true; int calls = 0;
    ovt::KeyAnalyzer::analyse (ch, 2, static_cast<long long> (p.l.size()), 44100.0, [&] (float x) { rising = rising && x >= last && x <= 1.0f; last = x; ++calls; return true; });
    atLeast ("progress rises to 1", rising && last == 1.0f, 1.0);
    int after = 0;
    const auto r = ovt::KeyAnalyzer::analyse (ch, 2, static_cast<long long> (p.l.size()), 44100.0, [&] (float) { return ++after < 3; });
    atLeast ("cancel stops at once and returns no key", after == 3 && r.confidence == 0.0f && r.secondsAnalysed == 0.0f, 1.0);
    atLeast ("empty input", sane (ovt::KeyAnalyzer::analyse (nullptr, 0, 0, 44100.0)), 1.0);
}

// ---- 6: real time -------------------------------------------------------------------------------------------------------------------------
void realTime()
{
    std::printf ("Real time\n");
    const auto p = keysynth::render (keysynth::randomSpec (77, 30.0f));
    for (double fs : { 48000.0, 192000.0 })
    {
        ovt::KeyAnalyzer a;
        a.prepare (fs);
        constexpr int block = 64;
        gAllocations = 0;
        // The work per block is the same in every pass; the fastest of three leaves out what other programs on the machine cost.
        std::vector<double> times (p.l.size() / block, 1.0);
        for (int pass = 0; pass < 3; ++pass)
        {
            gCount = true;
            a.reset();
            for (size_t b = 0; b < times.size(); ++b)
            {
                const float* ch[2] = { p.l.data() + b * block, p.r.data() + b * block };
                const auto t0 = std::chrono::steady_clock::now();
                a.process (ch, 2, block);
                times[b] = std::min (times[b], std::chrono::duration<double> (std::chrono::steady_clock::now() - t0).count());
            }
            gCount = false;
        }
        double sum = 0.0;
        for (double t : times) sum += t;
        const double budget = block / fs;
        std::printf ("     %.0f Hz\n", fs);
        atMost ("allocations on the audio thread", static_cast<double> (gAllocations.load()), 0.0);
        if (! kSanitized) atMost ("CPU, percent of one core", 100.0 * sum / (budget * static_cast<double> (times.size())), 3.0);
        if (! kSanitized) atMost ("slowest 64-sample block, percent of its time", 100.0 * *std::max_element (times.begin(), times.end()) / budget, 15.0);
    }
    // The reading side: called from a timer in the editor.
    ovt::KeyAnalyzer a;
    a.prepare (44100.0);
    const float* ch[2] = { p.l.data(), p.r.data() };
    for (int i = 0; i < 20; ++i) a.process (ch, 2, static_cast<int> (p.l.size()));      // ten minutes
    auto t0 = std::chrono::steady_clock::now();
    (void) a.result();
    std::printf ("       first result() after 10 minutes unread: %.2f ms\n", 1000.0 * std::chrono::duration<double> (std::chrono::steady_clock::now() - t0).count());
    double spent = 0.0;
    for (int i = 0; i < 100; ++i)                                                       // 0.2 s of new audio before every call
    {
        const float* piece[2] = { ch[0] + 8820 * i, ch[1] + 8820 * i };
        a.process (piece, 2, 8820);
        t0 = std::chrono::steady_clock::now();
        (void) a.result();
        spent += std::chrono::duration<double> (std::chrono::steady_clock::now() - t0).count();
    }
    if (! kSanitized) atMost ("result() with new audio, mean ms", 10.0 * spent, 1.0);
}

void threads()
{
    std::printf ("Reading while the audio thread writes\n");
    const auto p = keysynth::render (keysynth::randomSpec (78, 20.0f));
    ovt::KeyAnalyzer a;
    a.prepare (44100.0);
    std::atomic<bool> stop { false };
    std::atomic<long> reads { 0 }, broken { 0 };
    const auto reader = [&] { while (! stop) { broken += ! sane (a.result()); ++reads; } };
    std::thread t1 (reader), t2 (reader);
    for (int round = 0; round < 4; ++round)
    {
        for (size_t i = 0; i + 441 <= p.l.size(); i += 441)
        {
            const float* ch[2] = { p.l.data() + i, p.r.data() + i };
            a.process (ch, 2, 441);
        }
        if (round == 1) a.reset();
    }
    stop = true;
    t1.join(); t2.join();
    std::printf ("       %ld reads\n", reads.load());
    atMost ("results out of range", static_cast<double> (broken.load()), 0.0);
}
} // namespace

int main()
{
    accuracy();
    allKeys();
    nothingMusical();
    formats();
    offline();
    realTime();
    threads();
    std::printf (failures == 0 ? "test_key: all passed\n" : "test_key: %d FAILED\n", failures);
    return failures == 0 ? 0 : 1;
}
