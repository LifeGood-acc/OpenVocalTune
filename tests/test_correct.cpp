// Numeric tests for ovt::PitchCorrector, scale tables and ovt::KeyFinder. No framework: prints measurements, exit code 1 on any failure.
#include "../dsp/correct/PitchCorrector.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <limits>
#include <new>
#include <random>
#include <string>
#include <vector>

static std::atomic<long> allocations { 0 };
#if defined (__GNUC__)
 #define OVT_NOINLINE __attribute__ ((noinline))      // keeps g++ from reporting the malloc / free pair as mismatched
#else
 #define OVT_NOINLINE
#endif
OVT_NOINLINE void* operator new (std::size_t n)
{
    ++allocations;
    if (void* p = std::malloc (n ? n : 1)) return p;
    throw std::bad_alloc();
}
OVT_NOINLINE void operator delete (void* p) noexcept               { std::free (p); }
OVT_NOINLINE void operator delete (void* p, std::size_t) noexcept  { std::free (p); }

namespace
{
using namespace ovt;

int failures = 0, checks = 0;
void check (bool ok, const char* what, double measured, const char* limit)
{
    ++checks;
    if (! ok) ++failures;
    std::printf ("  %-4s %-66s %11.4f   (%s)\n", ok ? "ok" : "FAIL", what, measured, limit);
}
void below (const char* what, double v, double limit)   { char b[64]; std::snprintf (b, sizeof b, "<= %g", limit); check (v <= limit, what, v, b); }
void above (const char* what, double v, double limit)   { char b[64]; std::snprintf (b, sizeof b, ">= %g", limit); check (v >= limit, what, v, b); }
void within (const char* what, double v, double lo, double hi) { char b[64]; std::snprintf (b, sizeof b, "%g .. %g", lo, hi); check (v >= lo && v <= hi, what, v, b); }
void section (const char* s)   { std::printf ("\n%s\n", s); }

constexpr double pi = 3.14159265358979323846;
constexpr double kRate = 48000.0;
constexpr int kHop = 32;

struct Point { double t; float in; CorrectorOutput out; };
using Contour = std::function<double (double)>;          // seconds -> midi, < 0 = unvoiced

PitchEstimate est (double midi, float conf = 0.95f)
{
    if (midi < 0) return {};
    return { midiToHz (static_cast<float> (midi)), conf, true };
}

std::vector<Point> run (PitchCorrector& c, const Contour& f, double t0, double t1, int hop = kHop)
{
    std::vector<Point> r;
    const auto n0 = static_cast<long> (std::ceil (t0 * kRate / hop - 1e-9)), n1 = static_cast<long> (std::ceil (t1 * kRate / hop - 1e-9));
    for (long n = n0; n < n1; ++n)
    {
        const double t = static_cast<double> (n) * hop / kRate, m = f (t);
        r.push_back ({ t, static_cast<float> (m), c.process (est (m), hop) });
    }
    return r;
}
std::vector<Point> run (const CorrectorParams& p, const Contour& f, double t1, int hop = kHop)
{
    PitchCorrector c;
    c.prepare (kRate);
    c.setParams (p);
    return run (c, f, 0.0, t1, hop);
}

double st (const Point& p)   { return ratioToSemitones (p.out.ratio); }
double realOut (const Point& p)   { return p.in + st (p); }       // what a perfect shifter would produce

// Amplitude of the component at `hz` in g over whole cycles inside [a, b).
double amplitudeAt (const std::vector<Point>& r, double hz, double a, double b, const std::function<double (const Point&)>& g)
{
    b = a + std::floor ((b - a) * hz) / hz;
    double mean = 0, re = 0, im = 0; long n = 0;
    for (auto& p : r) if (p.t >= a && p.t < b) { mean += g (p); ++n; }
    mean /= static_cast<double> (n);
    for (auto& p : r) if (p.t >= a && p.t < b) { re += (g (p) - mean) * std::cos (2 * pi * hz * p.t); im += (g (p) - mean) * std::sin (2 * pi * hz * p.t); }
    return 2.0 * std::sqrt (re * re + im * im) / static_cast<double> (n);
}
double meanOf (const std::vector<Point>& r, double a, double b, const std::function<double (const Point&)>& g)
{
    double s = 0; long n = 0;
    for (auto& p : r) if (p.t >= a && p.t < b) { s += g (p); ++n; }
    return s / static_cast<double> (n);
}
double peakOf (const std::vector<Point>& r, double a, double b, const std::function<double (const Point&)>& g)
{
    double m = 0;
    for (auto& p : r) if (p.t >= a && p.t < b) m = std::max (m, std::abs (g (p)));
    return m;
}
int flips (const std::vector<Point>& r, double a = 0, double b = 1e9)
{
    int n = 0; float last = -1;
    for (auto& p : r) if (p.t >= a && p.t < b) { if (last >= 0 && p.out.targetMidi != last) ++n; last = p.out.targetMidi; }
    return n;
}
double maxStep (const std::vector<Point>& r)            // largest ratio change from hop to hop, in semitones
{
    double m = 0;
    for (size_t i = 1; i < r.size(); ++i) m = std::max (m, std::abs (st (r[i]) - st (r[i - 1])));
    return m;
}
double firstTime (const std::vector<Point>& r, double from, const std::function<bool (const Point&)>& f)
{
    for (auto& p : r) if (p.t >= from && f (p)) return p.t - from;
    return 1e9;
}

CorrectorParams params (float retune, Scale s = Scale::chromatic, int key = 0)
{
    CorrectorParams p;
    p.retuneMs = retune; p.scale = s; p.key = key;
    return p;
}

// Normal and uniform numbers that are the same with every standard library; the std:: distributions are not.
double uniform (std::mt19937& g) noexcept   { return (static_cast<double> (g()) + 0.5) / 4294967296.0; }
struct Normal
{
    double spare = 0;
    bool   hasSpare = false;
    double operator() (std::mt19937& g) noexcept
    {
        if (hasSpare) { hasSpare = false; return spare; }
        const double r = std::sqrt (-2.0 * std::log (uniform (g))), a = 2.0 * pi * uniform (g);
        spare = r * std::sin (a);
        hasSpare = true;
        return r * std::cos (a);
    }
};

// Sung-line model: slow drift + jitter + vibrato that sets in late, deterministic per seed.
struct Singer
{
    std::vector<double> noise;
    double centre, drift, vibrato, rate, vibratoStart, jitter;
    Singer (unsigned seed, double c, double d, double v, double r, double vs, double j) : centre (c), drift (d), vibrato (v), rate (r), vibratoStart (vs), jitter (j)
    {
        std::mt19937 g (seed); Normal n;
        double lp = 0;
        for (int i = 0; i < 40000; ++i) { lp += 0.12 * (n (g) - lp); noise.push_back (lp * 4.0); }     // unit variance, a few ms correlation
    }
    double operator() (double t) const
    {
        const double env = std::clamp ((t - vibratoStart) / 0.4, 0.0, 1.0);
        return centre + drift * std::sin (2 * pi * 0.4 * t + 0.7) + env * vibrato * std::sin (2 * pi * rate * (t - vibratoStart))
             + jitter * noise[static_cast<size_t> (t * 1500.0) % noise.size()];
    }
};

//======================================================================================================================
void testScales()
{
    section ("Scales");
    const char* degrees[] = { "101011010101", "101101011010", "101101011001", "101101010101", "111111111111", "101010010100", "100101010010",
                              "100101110010", "101101010110", "110101011010", "101010110101", "101011010110", "110101101010", "101010101010", "111111111111" };
    int wrong = 0, wrongTargets = 0;
    for (int s = 0; s < static_cast<int> (Scale::count); ++s)
        for (int key = 0; key < 12; ++key)
        {
            const uint16_t m = scaleMask (static_cast<Scale> (s), key);
            for (int d = 0; d < 12; ++d)
                if (((m >> ((d + key) % 12)) & 1) != (degrees[s][d] - '0')) ++wrong;
            if (m > 0xFFF) ++wrong;
            // Every pitch must land on the nearest allowed note, from a cold start.
            PitchCorrector c; c.prepare (kRate); c.setParams (params (0, static_cast<Scale> (s), key));
            for (double pitch = 40.03; pitch < 88; pitch += 0.37)
            {
                c.reset();
                const auto o = c.process (est (pitch), kHop);
                double best = 1e9;
                for (int n = 20; n < 110; ++n) if ((m >> (n % 12)) & 1) best = std::min (best, std::abs (pitch - n));
                const int tn = static_cast<int> (o.targetMidi);
                if (! ((m >> (tn % 12)) & 1) || std::abs (std::abs (pitch - tn) - best) > 1e-3) ++wrongTargets;
            }
        }
    below ("wrong mask bits, 15 scales x 12 keys x 12 degrees", wrong, 0);
    below ("targets that are not the nearest allowed note (23400 pitches)", wrongTargets, 0);
    int badNames = 0;
    for (int s = 0; s < static_cast<int> (Scale::count); ++s) badNames += std::strlen (scaleName (static_cast<Scale> (s))) == 0;
    below ("scales without a name", badNames, 0);
    below ("out-of-range arguments mishandled", (scaleMask (Scale::major, -12) != scaleMask (Scale::major, 0)) + (scaleMask (Scale::major, 14) != scaleMask (Scale::major, 2))
                                               + (scaleName (Scale::count) == nullptr), 0);
}

void testHardTune()
{
    section ("Retune 0: hard quantised");
    const Singer s (1, 60.12, 0.15, 0.22, 5.8, 0.3, 0.02);
    auto r = run (params (0), std::cref (s), 3.0);
    below ("max deviation from the note from the first hop on [cent]", 100 * peakOf (r, 0, 3, [] (const Point& p) { return realOut (p) - 60.0; }), 0.05);

    for (double leap : { 1.0, 2.0, 5.0, 7.0, 12.0, -12.0, -3.0 })
    {
        r = run (params (0), [=] (double t) { return t < 0.5 ? 60.1 : 60.1 + leap; }, 1.0);
        const double d = 1000 * firstTime (r, 0.5, [=] (const Point& p) { return std::abs (p.out.outputMidi - (60 + leap)) < 0.001 && p.out.targetMidi == static_cast<float> (60 + leap); });
        char b[80]; std::snprintf (b, sizeof b, "sung step of %+g st: new note active after [ms]", leap);
        below (b, d, 5.0);
    }
    r = run (params (0), [] (double t) { return t < 0.5 ? 60.0 : 62.0; }, 1.0);
    int between = 0;
    for (auto& p : r) between += std::abs (p.out.outputMidi - 60) > 0.001 && std::abs (p.out.outputMidi - 62) > 0.001;
    below ("hops between the two notes (instant step)", between, 0);

    // Glides: when does the target follow, relative to the midpoint of the glide?
    for (const auto& glide : { std::pair { 1.0, 60.0 }, { 2.0, 80.0 }, { 2.0, 40.0 }, { 5.0, 100.0 } })
    {
        const double size = glide.first, ms = glide.second;
        r = run (params (0), [=] (double t) { const double u = std::clamp ((t - 0.5) / (ms * 0.001), 0.0, 1.0); return 60 + size * 0.5 * (1 - std::cos (pi * u)); }, 1.2);
        const double d = 1000 * firstTime (r, 0.5, [=] (const Point& p) { return p.out.targetMidi == static_cast<float> (60 + size); });
        char b[90]; std::snprintf (b, sizeof b, "glide of %g st in %g ms: final note active after start [ms]", size, ms);
        below (b, d, ms + 15.0);
    }
    // A detector smears a step over its window: 12 ms ramp.
    for (double size : { 1.0, 2.0, 7.0 })
    {
        r = run (params (0), [=] (double t) { return 60 + size * std::clamp ((t - 0.5) / 0.012, 0.0, 1.0); }, 1.0);
        char b[90]; std::snprintf (b, sizeof b, "step of %g st smeared over 12 ms: final note active after its end [ms]", size);
        below (b, 1000 * firstTime (r, 0.5, [=] (const Point& p) { return p.out.targetMidi == static_cast<float> (60 + size); }) - 12, 5.0);
    }
    // Leaving a sustained vibrato note, for every phase of the vibrato.
    for (double size : { 1.0, 2.0, 5.0 })
    {
        double worst = 0, mean = 0;
        for (int k = 0; k < 20; ++k)
        {
            const double start = 1.5 + k * 0.01;
            r = run (params (0), [=] (double t) { const double u = std::clamp ((t - start) / 0.07, 0.0, 1.0); return 60 + 0.4 * std::sin (2 * pi * 5.5 * t) * (1 - u) + size * 0.5 * (1 - std::cos (pi * u)); }, 2.2);
            double last = 0;            // last moment on a wrong note
            for (auto& p : r) if (p.t > start && p.out.targetMidi != static_cast<float> (60 + size)) last = p.t - start;
            worst = std::max (worst, 1000 * last); mean += 1000 * last / 20;
        }
        char b[90]; std::snprintf (b, sizeof b, "+-40 cent vibrato, then 70 ms glide of %g st: new note after start, mean [ms]", size);
        below (b, mean, 95.0);
        below ("  worst of 20 vibrato phases [ms]", worst, 110.0);
    }
}

void testRetune()
{
    section ("Retune time");
    for (float ms : { 5.0f, 20.0f, 50.0f, 100.0f, 400.0f })
    {
        auto r = run (params (ms), [] (double) { return 60.4; }, 4.0);
        const double t63 = 1000 * firstTime (r, 0, [] (const Point& p) { return -st (p) >= 0.4 * (1 - std::exp (-1.0)); });
        char b[80]; std::snprintf (b, sizeof b, "retune %g ms: time to 63 %% [ms]", static_cast<double> (ms));
        within (b, t63, ms * 0.95 - 0.7, ms * 1.05 + 0.7);
        below ("  remaining error at the end [cent]", 100 * std::abs (realOut (r.back()) - 60), 0.1);
    }
    for (float ms : { 1.0f, 20.0f, 100.0f })
    {
        auto r = run (params (ms), [] (double t) { return t < 0.5 ? 60.3 : 63.3; }, 1.0);
        char b[80]; std::snprintf (b, sizeof b, "retune %g ms, sung step +3 st: largest ratio step [cent]", static_cast<double> (ms));
        below (b, 100 * maxStep (r), 30.0 * (1 - std::exp (-0.6667 / static_cast<double> (ms))) + 0.5);
    }

    // Target changes under a constant voice: glide from the current output, no jump.
    PitchCorrector c; c.prepare (kRate);
    auto p = params (50); p.midiMode = MidiMode::targetNotes;
    c.setParams (p); c.noteOn (60);
    auto r = run (c, [] (double) { return 60.2; }, 0, 1);
    c.noteOn (65);
    auto r2 = run (c, [] (double) { return 60.2; }, 1, 2);
    below ("note change 60 -> 65 at 50 ms: first step [cent]", 100 * std::abs (st (r2.front()) - st (r.back())), 500 * (1 - std::exp (-0.6667 / 50)) + 0.5);
    within ("  time to 63 % [ms]", 1000 * firstTime (r2, 1.0, [] (const Point& q) { return realOut (q) >= 60 + 5 * (1 - std::exp (-1.0)); }), 47, 53);

    section ("Vibrato through the retune (6 Hz, +-50 cent; theory: wt / sqrt (1 + wt^2))");
    for (float ms : { 5.0f, 10.0f, 20.0f, 50.0f, 100.0f, 400.0f })
    {
        auto v = run (params (ms), [] (double t) { return 60 + 0.5 * std::sin (2 * pi * 6 * t); }, 5.0);
        const double g = amplitudeAt (v, 6, 2, 5, realOut) / 0.5, wt = 2 * pi * 6 * static_cast<double> (ms) * 0.001, theory = wt / std::sqrt (1 + wt * wt);
        char b[80]; std::snprintf (b, sizeof b, "retune %g ms: gain (theory %.3f)", static_cast<double> (ms), theory);
        within (b, g, theory - 0.02, theory + 0.02);
    }
}

void testTransition()
{
    section ("Transition time (glide from note to note)");
    const auto with = [] (float retune, float transition, Scale scale = Scale::chromatic) { auto p = params (retune, scale); p.transitionMs = transition; return p; };
    const Singer singer (7, 57.0, 0.35, 0.25, 5.5, 0.2, 0.03);
    const Contour melody = [&] (double t) { return singer (t) + (t > 1.0 ? 2.0 : 0.0) + (t > 2.0 ? 3.0 : 0.0); };
    for (float ms : { 0.0f, 3.0f, 20.0f, 100.0f })
    {
        auto a = run (with (ms, 0), melody, 3), b = run (with (ms, ms), melody, 3);
        int differ = 0;
        for (size_t i = 0; i < a.size(); ++i) differ += a[i].out.ratio != b[i].out.ratio;
        char t[90]; std::snprintf (t, sizeof t, "retune %g, transition not longer: results that differ from transition 0", static_cast<double> (ms));
        below (t, differ, 0);
    }

    // Constant voice, moving target: the pure glide.
    for (float retune : { 0.0f, 3.0f, 20.0f })
        for (float ms : { 30.0f, 55.0f, 200.0f, 400.0f })
        {
            PitchCorrector c; c.prepare (kRate);
            auto p = with (retune, ms); p.midiMode = MidiMode::targetNotes;
            c.setParams (p); c.noteOn (60);
            const Contour voice = [] (double) { return 60.2; };
            const auto held = run (c, voice, 0, 1);
            c.noteOn (65);
            const auto r = run (c, voice, 1, 2);
            const double glide = std::max (1.0, static_cast<double> (ms - retune)), fastest = 5 * 1.5 / glide * 1000 / 1500;
            double step = std::abs (realOut (r[0]) - realOut (held.back())), back = 0, bend = 0, over = 0;
            for (size_t i = 1; i < r.size(); ++i)
            {
                step = std::max (step, std::abs (realOut (r[i]) - realOut (r[i - 1]))); back = std::max (back, realOut (r[i - 1]) - realOut (r[i])); over = std::max (over, realOut (r[i]) - 65);
                if (i > 1) bend = std::max (bend, std::abs (realOut (r[i]) - 2 * realOut (r[i - 1]) + realOut (r[i - 2])));
            }
            // Ideal: an S curve that takes the transition time less the retune time, seen through a low-pass with the retune time.
            double ideal = 0, low = 0;
            for (; low < 0.9; ideal += 0.01)
            {
                const double u = std::min (1.0, ideal / glide);
                low += retune > 0 ? (u * u * (3 - 2 * u) - low) * 0.01 / static_cast<double> (retune) : u * u * (3 - 2 * u) - low;
            }
            char t[90]; std::snprintf (t, sizeof t, "note 60 -> 65, retune %g, transition %g: 90 %% after [ms]", static_cast<double> (retune), static_cast<double> (ms));
            within (t, 1000 * firstTime (r, 1, [] (const Point& q) { return realOut (q) >= 64.5; }), ideal - 1.0, ideal + 1.0);
            below ("  largest step against the ideal S curve", step / fastest, 1.05);
            below ("  overshoot and way back [cent]", 100 * std::max (back, over), 0.01);
            // An S curve bends by 6 D (dt / T)^2 per hop at its ends. Twice that would be a kink.
            below ("  sharpest bend against the ideal S curve", bend / (6 * 5 * std::pow (1000 / 1500.0 / glide, 2)), 1.3);
        }

    {
        PitchCorrector c; c.prepare (kRate);
        auto p = with (3, 200); p.midiMode = MidiMode::targetNotes;
        c.setParams (p); c.noteOn (60);
        const Contour voice = [] (double) { return 60.2; };
        run (c, voice, 0, 1);
        c.noteOn (67);
        const auto a = run (c, voice, 1, 1.1);
        c.noteOn (62);
        const auto b = run (c, voice, 1.1, 1.5);
        above ("new note half way through a glide: the output was on its way, distance from the old note [st]", realOut (a.back()) - 60, 2.0);
        below ("  step at the change [cent]", 100 * std::abs (realOut (b.front()) - realOut (a.back())), 100 * 7 * 1.5 / 197 * 1000 / 1500 * 1.05);
        below ("  error at the end [cent]", 100 * std::abs (realOut (b.back()) - 62), 0.05);
    }

    for (bool midi : { false, true })
    {
        // The phrase ends while the output is still on its way, the next one starts on the same note.
        PitchCorrector c; c.prepare (kRate);
        auto p = with (3, 200, Scale::major); if (midi) p.midiMode = MidiMode::targetNotes;
        c.setParams (p); c.noteOn (64);
        run (c, [] (double) { return 64.0; }, 0, 0.5);
        c.noteOn (60);
        const auto a = run (c, [] (double t) { return std::max (60.1, 64.0 - 4 * (t - 0.5) / 0.05); }, 0.5, 0.58);
        run (c, [] (double) { return -1.0; }, 0.58, 1.5);
        const auto b = run (c, [] (double) { return 60.1; }, 1.5, 1.8);
        above (midi ? "rest during a glide, MIDI: the output was still on its way [st]" : "rest during a glide: the output was still on its way [st]", realOut (a.back()) - 60, 0.5);
        below ("  next phrase on the same note: error after 15 ms [cent]", 100 * peakOf (b, 1.515, 1.8, [] (const Point& q) { return realOut (q) - 60; }), 0.5);
    }

    // Fast lines: a glide must leave something of the note.
    for (double perSecond : { 2.0, 4.0, 6.0, 8.0 })
    {
        const double notes[] { 60, 62, 64, 65, 67, 65, 64, 62 };
        double pitch = 60; int hit = 0, all = 0;
        const auto line = [&] (double t) { pitch += (notes[static_cast<size_t> (t * perSecond) % 8] + 0.2 - pitch) * (1 - std::exp (-kHop / kRate / 0.012)); return pitch; };
        for (auto& q : run (with (3, 80, Scale::major), line, 8))
            if (q.t > 1.5) { ++all; hit += std::abs (realOut (q) - notes[static_cast<size_t> (q.t * perSecond) % 8]) < 0.25; }
        char t[90]; std::snprintf (t, sizeof t, "line of %g notes/s at 3 / 80: share of the time on the sung note [%%]", perSecond);
        above (t, 100.0 * hit / all, perSecond < 3 ? 75 : perSecond < 5 ? 55 : perSecond < 7 ? 37 : 26);
    }

    // The voice leaps, drifts and trembles; what is held is as firm as without a transition.
    auto r = run (with (3, 55, Scale::major), [] (double t) { return t < 0.5 ? 60.3 : 62.3; }, 1);
    within ("sung step C-D with a glide at transition 55: the new note is reached to 5 cent after [ms]", 1000 * firstTime (r, 0.5, [] (const Point& q) { return q.out.targetMidi == 62 && std::abs (realOut (q) - 62) < 0.05; }), 1, 60);
    r = run (with (3, 55), [] (double) { return 60.4; }, 0.2);
    below ("first note after a rest: 63 % after [ms], as retune 3", 1000 * firstTime (r, 0, [] (const Point& p) { return -st (p) >= 0.4 * (1 - std::exp (-1.0)); }), 4.0);
    const Contour unsteady = [] (double t) { return 60 + 0.25 * std::sin (2 * pi * 1.3 * t) + 0.15 * std::sin (2 * pi * 3.1 * t + 1); };
    const auto wobble = [&] (const CorrectorParams& p) { return peakOf (run (p, unsteady, 4), 0.5, 4, [] (const Point& q) { return realOut (q) - 60; }) * 100; };
    const double old = wobble (params (15)), firm = wobble (with (3, 55));
    above ("drifting voice of +-40 cent on a held note: peak error at retune 15 [cent]", old, 5);
    below ("  at retune 3, transition 55", firm, old / 3);
    below ("  against retune 3 alone", std::abs (firm - wobble (params (3))), 0.01);

    const auto a = run (with (3, 55), melody, 3, 32), b = run (with (3, 55), melody, 3, 64);
    std::vector<double> d;
    for (size_t i = 0; i < b.size() && 2 * i < a.size(); ++i) d.push_back (100 * std::abs (realOut (a[2 * i]) - realOut (b[i])));
    std::sort (d.begin(), d.end());
    below ("hop 32 against 64: 95th percentile of the difference [cent]", d[d.size() * 95 / 100], 2.0);
}

void testHysteresis()
{
    section ("Target stability");
    // Hovering around the boundary between two notes with jitter, 10 s. A plain nearest-note rule is the reference.
    int worst = 0, naive = 0;
    for (unsigned seed = 1; seed <= 10; ++seed)
    {
        const Singer s (seed, 60.5, 0.03, 0.0, 5, 0, 0.04);
        auto r = run (params (0), std::cref (s), 10.0);
        worst = std::max (worst, flips (r));
        int n = 0; double last = 0;
        for (auto& p : r) { const double q = std::round (static_cast<double> (p.in)); if (last > 0 && q != last) ++n; last = q; }
        naive = std::max (naive, n);
    }
    std::printf ("       (plain rounding flips up to %d times)\n", naive);
    below ("hovering on the boundary, +-3 cent drift + 4 cent rms jitter: flips in 10 s", worst, 1);

    for (float retune : { 0.0f, 40.0f })
        for (double cents : { 50.0, 80.0, 100.0 })
        {
            int early = 0, late = 0;
            for (double rate : { 4.5, 5.5, 6.0, 7.0 })
                for (double centre : { 60.0, 60.1, 59.9 })
                {
                    auto r = run (params (retune), [=] (double t) { return centre + cents * 0.01 * std::sin (2 * pi * rate * t); }, 5.0);
                    early = std::max (early, flips (r, 0, 0.7));
                    late += flips (r, 0.7, 5);
                }
            char b[96]; std::snprintf (b, sizeof b, "chromatic, vibrato +-%g cent, retune %g: flips after 0.7 s (12 cases)", cents, static_cast<double> (retune));
            below (b, late, 0);
            std::snprintf (b, sizeof b, "  worst flips in the first 0.7 s, vibrato from the very start");
            // The goal is 0. A full-width vibrato from the first cycle cannot be told from a semitone move without delaying
            // every sung semitone, so the limits for 80 and 100 cent only pin the current behaviour.
            below (b, early, cents < 75 ? 0 : cents < 90 ? 2 : 3);
        }
    // The same with a natural vibrato that develops during the note.
    int total = 0;
    for (unsigned seed = 1; seed <= 20; ++seed)
    {
        const Singer s (seed, 60.05, 0.08, 0.75, 4.8 + 0.1 * seed, 0.25, 0.02);
        total += flips (run (params (0), std::cref (s), 4.0));
    }
    below ("20 sung notes, late vibrato up to +-75 cent, drift, jitter: total flips", total, 0);
    total = 0;
    for (unsigned seed = 1; seed <= 20; ++seed)
        total += flips (run (params (0), Singer (seed, 59.95, 0.08, 0.75, 4.8 + 0.1 * seed, 0.25, 0.05), 4.0));
    below ("the same with 5 cent rms jitter: total flips", total, 0);
    total = 0;
    for (unsigned seed = 1; seed <= 20; ++seed)
        total += flips (run (params (0), Singer (seed, 60.0, 0.05, 1.0, 4.8 + 0.1 * seed, 0.25, 0.02), 4.0));
    below ("the same with +-100 cent vibrato fading in over 0.4 s: total flips", total, 0);
    total = 0;
    for (double centre : { 60.7, 60.8, 60.9, 61.1, 61.2 })
        total += flips (run (params (0, Scale::major), [=] (double t) { return centre + 0.6 * std::sin (2 * pi * 5.5 * t); }, 5.0), 0.7);
    below ("C major, +-60 cent vibrato centred near the C/D boundary: flips after 0.7 s", total, 0);
}

// Points found on real recordings and in review.
void testRealSinging()
{
    section ("Fast glides, short bits, repeated notes");
    // A fast glide crosses several notes: only where it starts and ends counts. A speaking voice does this all the time.
    for (const auto& glide : { std::pair { 7.0, 90.0 }, { -7.0, 90.0 }, { 5.0, 60.0 }, { -4.0, 50.0 }, { 12.0, 150.0 } })
    {
        const double size = glide.first, ms = glide.second;
        const auto r = run (params (0), [=] (double t) { return 60 + size * std::clamp ((t - 0.5) / (ms * 0.001), 0.0, 1.0); }, 1.2);
        int shortOnes = 0; double since = 0; float last = -1;
        for (auto& p : r) if (p.out.targetMidi != last) { if (last >= 0 && p.t - since < 0.040) ++shortOnes; since = p.t; last = p.out.targetMidi; }
        char b[100]; std::snprintf (b, sizeof b, "glide of %+g st in %g ms: targets shorter than 40 ms", size, ms);
        below (b, shortOnes, 0);
        below ("  final note active after its end [ms]", 1000 * firstTime (r, 0.5, [=] (const Point& p) { return p.out.targetMidi == static_cast<float> (60 + size); }) - ms, 15.0);
    }

    // After a rest: doubtful bits of a few ms are consonants or noise. A sure pitch is a note at once, a doubtful one after 6 ms.
    const auto onset = [] (float confidence, double length)
    {
        PitchCorrector c; c.prepare (kRate); c.setParams (params (0));
        double first = 1e9;
        for (int i = 0; i < 300; ++i)
        {
            const double t = i * kHop / kRate;
            const auto o = c.process (t < length ? est (60.3, confidence) : est (-1), kHop);
            if (o.targetMidi >= 0 && first > 1e8) first = 1000 * t;
        }
        return first;
    };
    above ("doubtful bit of 5 ms after a rest gets no note (1e9 = none) [ms]", onset (0.75f, 0.005), 1e9);
    below ("  a sure onset has its note after [ms]", onset (0.95f, 0.2), 0);
    below ("  a doubtful onset has its note after [ms]", onset (0.75f, 0.2), 6.0);

    // The same note again after a consonant: as tight as the first time.
    auto p = params (10); p.humanize = 1;
    for (double gap : { 0.030, 0.050, 0.120 })
    {
        const auto r = run (p, [=] (double t) { return t < 1.5 ? 60.0 : t < 1.5 + gap ? -1.0 : 60.35; }, 3.0);
        char b[90]; std::snprintf (b, sizeof b, "humanize 1, note repeated after %g ms: within 5 cent after [ms]", gap * 1000);
        below (b, 1000 * firstTime (r, 1.5 + gap, [] (const Point& q) { return std::abs (q.out.outputMidi - 60) < 0.05; }), 45.0);
    }

    // The first hop after a rest does not depend on what was sung before the rest.
    double worst = 0;
    for (float retune : { 0.5f, 2.0f, 5.0f })
    {
        auto q = params (retune); q.midiMode = MidiMode::targetNotes;
        PitchCorrector used, fresh;
        for (auto* c : { &used, &fresh }) { c->prepare (kRate); c->setParams (q); }
        used.noteOn (67);
        for (int i = 0; i < 600; ++i) used.process (est (60), kHop);
        for (int i = 0; i < 3000; ++i) used.process (est (-1), kHop);
        used.noteOff (67);
        for (auto* c : { &used, &fresh }) c->noteOn (62);
        for (int i = 0; i < 20; ++i)
            worst = std::max (worst, std::abs (ratioToSemitones (used.process (est (60), kHop).ratio) - ratioToSemitones (fresh.process (est (60), kHop).ratio)) * 100.0);
    }
    below ("note after a rest against a fresh start, retune 0.5 .. 5 ms: difference [cent]", worst, 0.05);

    section ("Limits of the shift");
    for (float t : { 23.0f, -23.0f })
        for (double in : { 59.6, 60.4 })
        {
            auto q = params (0); q.transposeSt = t;
            const auto r = run (q, [=] (double) { return in; }, 0.3);
            char b[90]; std::snprintf (b, sizeof b, "transpose %+g, sung %g: error [cent]", static_cast<double> (t), in);
            below (b, 100 * std::abs (static_cast<double> (r.back().out.outputMidi) - 60 - static_cast<double> (t)), 0.05);
        }
    for (float t : { 24.0f, -24.0f })               // 1/4 .. 4 is all the shifter can do: half of the corrections is lost, the other half works
        for (double in : { 59.6, 60.4 })
        {
            auto q = params (0); q.transposeSt = t;
            const auto r = run (q, [=] (double) { return in; }, 0.3);
            const bool fits = (in > 60) == (t > 0);
            char b[90]; std::snprintf (b, sizeof b, "transpose %+g, sung %g: error [cent]%s", static_cast<double> (t), in, fits ? "" : " (no room left)");
            below (b, 100 * std::abs (static_cast<double> (r.back().out.outputMidi) - 60 - static_cast<double> (t)), fits ? 0.05 : 40.05);
        }
}

void testRobustness()
{
    section ("Detector errors and gaps");
    for (int len : { 1, 2, 3 })
        for (double err : { 12.0, -12.0, 19.0 })
        {
            auto r = run (params (0), [=] (double t) { const auto h = static_cast<long> (t * kRate / kHop + 0.5) % 150; return 60.2 + (h >= 150 - len ? err : 0.0); }, 2.0);
            double worst = 0;
            for (auto& p : r) worst = std::max (worst, std::abs (st (p) + 0.2));
            char b[90]; std::snprintf (b, sizeof b, "%d-hop error of %+g st: ratio deviation [cent]", len, err);
            below (b, 100 * worst, 0.05);
        }
    auto r1 = run (params (0), [=] (double t) { const auto h = static_cast<long> (t * kRate / kHop + 0.5) % 150; return 60.2 + (h == 77 ? 5.3 : 0.0); }, 2.0);
    below ("1-hop error of +5.3 st: ratio deviation [cent]", 100 * peakOf (r1, 0, 2, [] (const Point& p) { return st (p) + 0.2; }), 0.05);

    // Gap handling
    for (double gapMs : { 1.0, 20.0, 55.0 })
    {
        auto p = params (80);
        auto r = run (p, [=] (double t) { return t > 0.5 && t < 0.5 + gapMs * 0.001 ? -1.0 : 60.45; }, 1.0);
        char b[90]; std::snprintf (b, sizeof b, "gap of %g ms: ratio change over the gap [cent]", gapMs);
        const double before = st (r[static_cast<size_t> (0.499 * kRate / kHop)]), after = st (r[static_cast<size_t> ((0.502 + gapMs * 0.001) * kRate / kHop)]);
        below (b, 100 * std::abs (after - before), 0.5);
        below ("  target changes", flips (r), 0);
    }
    auto p = params (0); p.transposeSt = 3; p.detuneCents = 20;
    auto r = run (p, [] (double t) { return t < 0.5 ? 60.45 : -1.0; }, 1.0);
    below ("long gap: ratio error against transpose + detune at the end [cent]", 100 * std::abs (st (r.back()) - 3.2), 0.05);
    below ("  largest step while unvoiced [cent]", 100 * maxStep ({ r.begin() + 760, r.end() }), 2.0);
    within ("  glide starts at 60 ms, 63 % done at [ms]", 1000 * firstTime (r, 0.5, [] (const Point& q) { return st (q) > 3.2 - 0.45 * std::exp (-1.0); }), 75, 85);
    below ("  detectedMidi / outputMidi reported while unvoiced", r.back().out.detectedMidi + r.back().out.outputMidi + 2.0, 0);

    // Creaky voice: the pitch drops by an octave and comes back. For the correction nothing has happened.
    {
        auto sung = params (0, Scale::major); sung.humanize = 0.5f;
        const auto creak = [] (double t) { return 60.3 + 0.77 * std::clamp ((t - 0.5) / 0.3, 0.0, 1.0) + (t > 1 && std::fmod (t, 0.1) < 0.04 ? -12.0 : 0.0) + (t > 1 && std::fmod (t, 0.23) < 0.01 ? 0.02 : 0.0); };
        auto q = run (sung, creak, 2);
        below ("creaky voice, 10 octave slips a second: largest ratio step [cent]", 100 * maxStep ({ q.begin() + 1470, q.end() }), 2.5);
        q = run (params (0, Scale::major), [] (double t) { return t < 0.5 ? 60.3 : 71.8; }, 1);
        below ("  a real leap of nearly an octave to another side of the note is corrected after [ms]", 1000 * firstTime (q, 0.5, [] (const Point& x) { return std::abs (realOut (x) - 72) < 0.01; }), 5);
    }

    // Low confidence: noisy estimates move the ratio less.
    std::mt19937 g (3); Normal n;
    double rms[2] {};
    for (int k = 0; k < 2; ++k)
    {
        PitchCorrector c; c.prepare (kRate); c.setParams (params (0));
        double sum = 0;
        for (int i = 0; i < 6000; ++i)
        {
            const auto o = c.process (est (60.1 + 0.1 * n (g), k == 0 ? 0.95f : 0.15f), kHop);
            if (i > 500) sum += std::pow (ratioToSemitones (o.ratio) + 0.1, 2.0);
        }
        rms[k] = 100 * std::sqrt (sum / 5500);
    }
    within ("10 cent rms estimate noise, confidence 0.95: ratio noise [cent rms]", rms[0], 8, 11);
    below ("  confidence 0.15: ratio noise [cent rms]", rms[1], 3.0);
}

void testHumanizeFlexAmount()
{
    section ("Humanize");
    const Contour sung = [] (double t) { return 60 - 0.3 + 0.3 * std::sin (2 * pi * 5.5 * t); };
    auto p = params (5);
    const double dry = amplitudeAt (run (p, sung, 5), 5.5, 2, 5, realOut);
    p.humanize = 1;
    auto r = run (p, sung, 5);
    const double wet = amplitudeAt (r, 5.5, 2, 5, realOut);
    below ("vibrato gain on a sustained note, humanize 0", dry / 0.3, 0.2);
    above ("vibrato gain on a sustained note, humanize 1", wet / 0.3, 0.95);
    below ("  slow average of the output against the note [cent]", 100 * std::abs (meanOf (r, 2, 2 + 16 / 5.5, realOut) - 60), 1.0);
    p.humanize = 0.5;
    within ("vibrato gain on a sustained note, humanize 0.5", amplitudeAt (run (p, sung, 5), 5.5, 2, 5, realOut) / 0.3, dry / 0.3, wet / 0.3);
    p.humanize = 1;
    r = run (p, [] (double) { return 60.4; }, 0.1);
    below ("short note (first 100 ms), retune 5, humanize 1: error at 25 ms [cent]", 100 * std::abs (realOut (r[38]) - 60), 0.5);
    p.retuneMs = 0;
    r = run (p, [] (double t) { return t < 1.5 ? 60.3 : 62.3; }, 2);
    below ("retune 0, humanize 1: note after a sustained one is hit within 5 ms, error [cent]", 100 * std::abs (realOut (r[static_cast<size_t> (1.505 * 1500)]) - 62), 0.1);

    section ("Flex");
    p = params (0); p.flexTune = 1;
    const auto correctionAt = [] (CorrectorParams q, double e) { auto x = run (q, [=] (double) { return 60 + e; }, 1.0, kHop); return -st (x.back()) / e; };
    above ("flex 1: share corrected at 10 cent", correctionAt (p, 0.10), 0.99);
    within ("flex 1: share corrected at 30 cent", correctionAt (p, 0.30), 0.3, 0.7);
    below ("flex 1: share corrected at 47 cent", correctionAt (p, 0.47), 0.001);
    p.flexTune = 0;
    within ("flex 0: share corrected at 47 cent", correctionAt (p, 0.47), 0.999, 1.001);
    double last = 1.0; int notMonotonic = 0; double biggest = 0;
    for (int f = 0; f <= 50; ++f)
    {
        p.flexTune = static_cast<float> (f) / 50;
        const double v = correctionAt (p, 0.40);
        notMonotonic += v > last + 1e-4; biggest = std::max (biggest, last - v); last = v;
    }
    below ("flex 0..1 in 2 % steps at 40 cent: non-monotonic steps", notMonotonic, 0);
    below ("  largest change per 2 % step", biggest, 0.12);
    // A bend from C to D in C major over 600 ms has to pass; with flex 0 it is a staircase.
    for (float f : { 0.0f, 1.0f })
    {
        auto q = params (0, Scale::major); q.flexTune = f;
        auto b = run (q, [] (double t) { return 60 + 2 * std::clamp ((t - 0.3) / 0.6, 0.0, 1.0); }, 1.3);
        if (f > 0)
        {
            below ("bend C-D in 600 ms, flex 1: mean |correction| [cent]", 100 * meanOf (b, 0.3, 0.9, [] (const Point& x) { return std::abs (st (x)); }), 6.0);
            below ("  largest ratio step [cent]", 100 * maxStep (b), 2.0);
        }
        else
            above ("bend C-D in 600 ms, flex 0: mean |correction| [cent]", 100 * meanOf (b, 0.3, 0.9, [] (const Point& x) { return std::abs (st (x)); }), 40.0);
        below ("  end of the bend lands on the note [cent]", 100 * std::abs (realOut (b.back()) - 62), 0.1);
    }

    section ("Amount");
    for (float a : { 0.0f, 0.25f, 0.5f, 1.0f })
    {
        p = params (0); p.amount = a;
        char b[60]; std::snprintf (b, sizeof b, "amount %g: share corrected", static_cast<double> (a));
        within (b, correctionAt (p, 0.4), static_cast<double> (a) - 0.001, static_cast<double> (a) + 0.001);
    }
}

void testNaturalVibrato()
{
    section ("Natural vibrato (gain at the vibrato rate relative to naturalVibrato = 0, retune 100 ms, +-40 cent, settled)");
    for (double rate : { 4.0, 5.0, 6.0, 7.0, 8.0 })
    {
        double amp[3];
        for (int k = 0; k < 3; ++k)
        {
            auto p = params (100); p.naturalVibrato = static_cast<float> (k - 1);
            auto r = run (p, [=] (double t) { return 60 + 0.4 * std::sin (2 * pi * rate * t); }, 5);
            amp[k] = amplitudeAt (r, rate, 2, 5, realOut);
        }
        char b[60]; std::snprintf (b, sizeof b, "%g Hz: -1 leaves", rate);
        below (b, amp[0] / amp[1], 0.03);
        std::snprintf (b, sizeof b, "%g Hz: +1 gives", rate);
        within (b, amp[2] / amp[1], 1.97, 2.03);
    }
    // How long until it acts
    auto p = params (100); p.naturalVibrato = -1;
    auto r = run (p, [] (double t) { return 60 + (t > 0.5 ? 0.4 * std::sin (2 * pi * 6 * (t - 0.5)) : 0.0); }, 3);
    double settled = 0;
    for (double t = 0.5; t < 2.5; t += 0.02) if (peakOf (r, t, t + 0.17, [] (const Point& q) { return realOut (q) - 60; }) > 0.1) settled = t + 0.17 - 0.5;
    below ("-1: vibrato below a quarter, after its start [ms]", 1000 * settled, 600);

    // Realistic: drifting singer, slow drift must not be touched by the vibrato control.
    const Singer s (4, 60.0, 0.2, 0.35, 5.6, 0.3, 0.02);
    p = params (400); p.amount = 0; p.naturalVibrato = -1;
    r = run (p, std::cref (s), 5);
    below ("jittery singer 5.6 Hz, -1: vibrato left", amplitudeAt (r, 5.6, 1.5, 5, realOut) / 0.35, 0.12);
    p.naturalVibrato = 1;
    r = run (p, [] (double t) { return 60 + 0.3 * std::sin (2 * pi * 0.6 * t); }, 6);
    below ("0.6 Hz drift +-30 cent, +1: change of the pitch [cent]", 100 * peakOf (r, 0, 6, st), 3.0);
    r = run (p, [] (double t) { return 60 - 2.0 * std::exp (-t / 0.08); }, 2);
    below ("scoop of 2 st, +1: spurious vibrato [cent]", 100 * peakOf (r, 0, 2, st), 5.0);
    p.naturalVibrato = 1; p.amount = 1; p.retuneMs = 0;
    r = run (p, std::cref (s), 5);
    below ("retune 0 stays hard quantised with +1: deviation [cent]", 100 * peakOf (r, 0, 5, [] (const Point& q) { return realOut (q) - 60; }), 0.05);
}

void testTransposeAndVibrato()
{
    section ("Transpose, detune, concert pitch");
    auto p = params (0); p.transposeSt = -5; p.detuneCents = 30;
    auto r = run (p, [] (double) { return 60.2; }, 0.5);
    below ("transpose -5 st + 30 cent: output error [cent]", 100 * std::abs (realOut (r.back()) - 55.3), 0.05);
    p.transposeSt = 24; p.detuneCents = 100;
    r = run (p, [] (double) { return 60.45; }, 0.5);
    below ("+25 st requested: ratio", static_cast<double> (r.back().out.ratio), 4.0);
    p = params (0); p.concertA = 432;
    PitchCorrector c; c.prepare (kRate); c.setParams (p);
    auto o = c.process ({ 435.0f, 0.9f, true }, kHop);
    below ("concert pitch 432: 435 Hz becomes [Hz off 432]", std::abs (static_cast<double> (435 * o.ratio) - 432), 0.001);
    p.concertA = 440; c.setParams (p);
    for (int i = 0; i < 3; ++i) o = c.process ({ 435.0f, 0.9f, true }, kHop);
    below ("switched to 440 while singing [Hz off 440]", std::abs (static_cast<double> (435 * o.ratio) - 440), 0.001);
    c.prepare (kRate); p = params (0); c.setParams (p);
    run (c, [] (double) { return 60.0; }, 0, 0.1);
    p.transposeSt = 12; c.setParams (p);
    r = run (c, [] (double) { return 60.0; }, 0.1, 0.2);
    below ("transpose switched by an octave: largest step [cent]", 100 * maxStep (r), 110);
    below ("  error after 100 ms [cent]", 100 * std::abs (st (r.back()) - 12), 0.1);

    section ("Synthetic vibrato");
    p = params (0); p.vibratoRateHz = 5; p.vibratoDepthCents = 40; p.vibratoOnsetMs = 200;
    const char* names[] = { "off", "sine", "ramp", "square" };
    for (int s = 0; s < 4; ++s)
    {
        p.vibratoShape = static_cast<VibratoShape> (s);
        r = run (p, [] (double) { return 60.1; }, 3);
        const auto dev = [] (const Point& q) { return realOut (q) - 60; };
        const double peak = 100 * peakOf (r, 1, 3, dev), fund = 100 * amplitudeAt (r, 5, 1, 3, realOut);
        const double expectFund = s == 0 ? 0 : s == 1 ? 40 : s == 2 ? 40 * 2 / pi : 40 * 4 / pi;
        char b[70]; std::snprintf (b, sizeof b, "%s: peak depth [cent]", names[s]);
        within (b, peak, s ? 38 : 0, s ? 40.1 : 0.05);
        std::snprintf (b, sizeof b, "%s: 5 Hz component (theory %.1f) [cent]", names[s], expectFund);
        within (b, fund, expectFund * 0.98 - 0.05, expectFund * 1.02 + 0.05);
        if (s == 1)
        {
            below ("  before the onset delay (0..200 ms) [cent]", 100 * peakOf (r, 0, 0.2, dev), 0.05);
            within ("  half way through the fade-in (250..350 ms) [cent]", 100 * peakOf (r, 0.25, 0.35, dev), 15, 31);
            above ("  after the fade-in (400..600 ms) [cent]", 100 * peakOf (r, 0.4, 0.6, dev), 39.5);
        }
    }
    p.vibratoShape = VibratoShape::sine;
    r = run (p, [] (double t) { return t < 1.03 ? 60.0 : 64.0; }, 2);
    below ("new note: vibrato gone 25 ms .. 200 ms after it [cent]", 100 * peakOf (r, 1.056, 1.229, [] (const Point& q) { return realOut (q) - 64; }), 0.5);
    above ("  and back after onset + fade-in [cent]", 100 * peakOf (r, 1.45, 1.65, [] (const Point& q) { return realOut (q) - 64; }), 39.5);
}

void testMidi()
{
    section ("MIDI target notes");
    PitchCorrector c; c.prepare (kRate);
    auto p = params (0); p.midiMode = MidiMode::targetNotes; p.transposeSt = 2;
    c.setParams (p);
    const Contour voice = [] (double) { return 57.3; };
    double t = 0;
    int wrong = 0;
    const auto expect = [&] (double target)
    {
        auto r = run (c, voice, t, t + 0.2); t += 0.2;
        const double want = target < 0 ? 57.3 + 2 : target + 2;
        const bool ok = std::abs (realOut (r.back()) - want) < 0.001 && std::abs (r.back().out.targetMidi - static_cast<float> (target < 0 ? -1 : target)) < 0.001f
                     && (target < 0 || std::abs (realOut (r.front()) - want) < 0.001);
        if (! ok) { ++wrong; std::printf ("       expected %g, got output %g target %g\n", want, realOut (r.back()), static_cast<double> (r.back().out.targetMidi)); }
    };
    expect (-1);
    c.noteOn (60); expect (60);
    c.noteOn (64); expect (64);
    c.noteOn (67); expect (67);
    c.noteOff (64); expect (67);
    c.noteOff (67); expect (60);
    c.noteOn (45); expect (45);              // exact octave
    c.noteOn (60); expect (60);              // repeated note moves to the top
    c.noteOff (60); expect (45);
    c.noteOff (45); expect (-1);
    c.noteOff (99); expect (-1);
    c.noteOn (200); c.noteOn (-1); expect (-1);
    for (int i = 0; i < 128; ++i) c.noteOn (i);
    for (int i = 0; i < 128; ++i) c.noteOn (i);
    for (int i = 127; i > 62; --i) c.noteOff (i);
    expect (62);
    c.allNotesOff(); expect (-1);
    below ("note stack: wrong states out of 14", wrong, 0);

    c.reset(); c.noteOn (62);
    auto r = run (c, voice, 0, 0.3);
    c.noteOff (62);
    auto r2 = run (c, voice, 0.3, 0.5);
    below ("last note released: largest step [cent]", 100 * std::max (maxStep (r2), std::abs (st (r2.front()) - st (r.back()))), 25.0);
    below ("  error against the transpose after 200 ms [cent]", 100 * std::abs (st (r2.back()) - 2), 0.1);

    // Octave errors would double the ratio here, they are held off for longer.
    c.reset(); c.noteOn (57);
    r = run (c, [] (double x) { return x > 0.2 && x < 0.211 ? 69.3 : 57.3; }, 0, 0.4);
    below ("octave error of 11 ms: ratio deviation [cent]", 100 * peakOf (r, 0, 0.4, [] (const Point& q) { return st (q) + 0.3 - 2; }), 0.05);

    for (float flex : { 0.2f, 0.5f, 1.0f })
        for (double sung : { 60.4, 61.0, 64.0, 53.0 })
        {
            auto q = params (0); q.midiMode = MidiMode::targetNotes; q.flexTune = flex;
            PitchCorrector k; k.prepare (kRate); k.setParams (q); k.noteOn (60);
            const auto held = run (k, [=] (double) { return sung; }, 0, 0.3);
            char b2[90]; std::snprintf (b2, sizeof b2, "flex %g, held note 60, sung %g: error from the first hop [cent]", static_cast<double> (flex), sung);
            below (b2, 100 * peakOf (held, 0, 1, [] (const Point& z) { return static_cast<double> (z.out.outputMidi) - 60; }), 0.05);
        }
}

void testNoCorrection()
{
    section ("Empty custom mask");
    auto p = params (0, Scale::custom); p.customMask = 0; p.transposeSt = 1;
    auto r = run (p, [] (double t) { return 60 + 3 * std::sin (t * 9); }, 1);
    below ("ratio error against the transpose [cent]", 100 * peakOf (r, 0, 1, [] (const Point& q) { return st (q) - 1; }), 0.01);
    below ("target reported", static_cast<double> (r.back().out.targetMidi), -1);
    p.customMask = 1u << 7; p.transposeSt = 0;
    r = run (p, [] (double) { return 62.0; }, 0.2);
    below ("only G allowed: D4 goes to [st off G4]", std::abs (realOut (r.back()) - 67), 0.001);
}

void testHopInvariance()
{
    section ("Hop 32 against 64 samples (same song, output pitch at common times)");
    const Singer s (9, 0, 0.12, 0.35, 5.7, 0.2, 0.0);
    const Contour song = [&] (double t)
    {
        const double starts[] = { 0.0, 0.5, 0.9, 1.6, 1.7, 2.6 }, notes[] = { 60, 62, 67, -1, 64, 65 };
        int i = 5; while (t < starts[i]) --i;
        if (notes[i] < 0) return -1.0;
        const double from = i > 0 && notes[i - 1] > 0 ? notes[i - 1] : notes[i], u = std::clamp ((t - starts[i]) / 0.07, 0.0, 1.0);
        return from + (notes[i] - from) * 0.5 * (1 - std::cos (pi * u)) + s (t - starts[i]);
    };
    struct Case { const char* name; CorrectorParams p; double limit95; };
    std::vector<Case> cases { { "retune 0", params (0, Scale::major), 0.05 }, { "retune 20", params (20, Scale::major), 1.0 }, { "retune 100", params (100, Scale::major), 1.0 } };
    { auto p = params (40, Scale::major); p.humanize = 0.6f; p.flexTune = 0.5f; p.naturalVibrato = 0.7f; p.vibratoShape = VibratoShape::sine; cases.push_back ({ "everything on", p, 1.5 }); }
    for (auto& k : cases)
    {
        auto a = run (k.p, song, 3.2, 32), b = run (k.p, song, 3.2, 64);
        std::vector<double> d;
        int different = 0;
        for (size_t i = 0; i < b.size() && 2 * i < a.size(); ++i)
            if (b[i].in > 0) { d.push_back (100 * std::abs (realOut (a[2 * i]) - realOut (b[i]))); different += a[2 * i].out.targetMidi != b[i].out.targetMidi; }
        std::sort (d.begin(), d.end());
        char t[90]; std::snprintf (t, sizeof t, "%s: 95th percentile of the difference [cent]", k.name);
        below (t, d[d.size() * 95 / 100], k.limit95);
        below ("  time with different targets [ms]", different * 64 / 48.0, 8.0);
        below ("  note changes (32) - note changes (64)", std::abs (flips (a) - flips (b)), 0);
    }
}

void testSampleRates()
{
    section ("Sample rates (hop as a detector would use it, retune 0 and 20)");
    for (auto [rate, hop] : { std::pair { 44100.0, 32 }, { 44100.0, 64 }, { 88200.0, 64 }, { 96000.0, 128 }, { 192000.0, 256 } })
    {
        PitchCorrector c; c.prepare (rate); c.setParams (params (0));
        const double dt = hop / rate;
        for (double t = 0; t < 0.5; t += dt) c.process (est (60.1), hop);
        double act = 0;
        for (; act < 0.1; act += dt) if (c.process (est (62.1), hop).targetMidi == 62.0f) break;
        char b[80]; std::snprintf (b, sizeof b, "%g Hz, hop %d: step of 2 st active after [ms]", rate, hop);
        below (b, 1000 * act, 5.0);
        c.reset(); c.setParams (params (20));
        double t63 = 0;
        for (; t63 < 0.1; t63 += dt) if (-ratioToSemitones (c.process (est (60.4), hop).ratio) >= 0.4 * (1 - std::exp (-1.0))) break;
        within ("  retune 20: time to 63 % [ms]", 1000 * t63, 18.0, 22.0);
    }
}

void testFuzz()
{
    section ("Fuzz: 1e6 hops of garbage");
    std::mt19937 g (12345);
    const auto u = [&] (double a, double b) { return static_cast<float> (a + (b - a) * uniform (g)); };
    const float bad[] = { std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity(), -std::numeric_limits<float>::infinity(),
                          0.0f, -440.0f, 1e-40f, 3e38f, -0.0f, 1e-20f };
    const auto any = [&] (double a, double b) { return g() % 12 == 0 ? bad[g() % 9] : u (a, b); };
    PitchCorrector c; c.prepare (kRate);
    long badOut = 0;
    float hz = 220, lo = 9, hi = 0;
    const long before = allocations.load();
    const auto start = std::chrono::steady_clock::now();
    for (int i = 0; i < 1000000; ++i)
    {
        if (g() % 40 == 0)
        {
            CorrectorParams p;
            p.key = static_cast<int> (g() % 40) - 14; p.scale = static_cast<Scale> (g() % 17); p.customMask = static_cast<uint16_t> (g() % 3 ? g() : 0);
            p.concertA = any (415, 466); p.retuneMs = g() % 3 ? any (0, 400) : 0; p.humanize = any (0, 1); p.flexTune = any (0, 1); p.transitionMs = g() % 2 ? any (0, 400) : 0; p.amount = any (0, 1);
            p.naturalVibrato = any (-1, 1); p.transposeSt = any (-24, 24); p.detuneCents = any (-100, 100);
            p.vibratoShape = static_cast<VibratoShape> (g() % 5); p.vibratoRateHz = any (0, 10); p.vibratoDepthCents = any (0, 200); p.vibratoOnsetMs = any (0, 2000);
            p.midiMode = static_cast<MidiMode> (g() % 2);
            c.setParams (p);
        }
        if (g() % 30 == 0) c.noteOn (static_cast<int> (g() % 300) - 80);
        if (g() % 30 == 0) c.noteOff (static_cast<int> (g() % 300) - 80);
        if (g() % 5000 == 0) c.allNotesOff();
        if (g() % 20000 == 0) c.reset();
        if (g() % 50 == 0) hz = u (30, 1500);
        hz *= 1.0f + u (-0.004, 0.004);
        PitchEstimate e { g() % 25 == 0 ? any (-5000, 50000) : hz, any (0, 1), g() % 10 != 0 };
        const int hops[] = { 32, 32, 64, 1, 512, 0, -7, 1 << 30 };
        const auto o = c.process (e, hops[g() % 64 < 56 ? g() % 3 : g() % 8]);
        badOut += ! std::isfinite (o.ratio) || ! std::isfinite (o.detectedMidi) || ! std::isfinite (o.targetMidi) || ! std::isfinite (o.outputMidi) || o.ratio < 0.25f || o.ratio > 4.0f;
        lo = std::min (lo, o.ratio); hi = std::max (hi, o.ratio);
    }
    const double ns = std::chrono::duration<double, std::nano> (std::chrono::steady_clock::now() - start).count() / 1e6;
    below ("NaN / Inf / ratio outside 1/4 .. 4", static_cast<double> (badOut), 0);
    below ("heap allocations", static_cast<double> (allocations.load() - before), 0);
    std::printf ("       ratio range seen %.3f .. %.3f, %.0f ns per hop incl. the generator\n", static_cast<double> (lo), static_cast<double> (hi), ns);
    c.reset(); c.setParams (params (0));
    below ("works normally afterwards: error [cent]", 100 * std::abs (ratioToSemitones (c.process (est (60.3), kHop).ratio) + 0.3), 0.05);
}

//======================================================================================================================
struct Tune { const char* name; int key; bool minor; const char* notes; };        // "midi:beats ..."
// Traditional melodies (public domain).
const Tune tunes[] = {
    { "Twinkle Twinkle",   0, false, "60:1 60:1 67:1 67:1 69:1 69:1 67:2 65:1 65:1 64:1 64:1 62:1 62:1 60:2" },
    { "Ode to Joy",        0, false, "64:1 64:1 65:1 67:1 67:1 65:1 64:1 62:1 60:1 60:1 62:1 64:1 64:1.5 62:.5 62:2 64:1 64:1 65:1 67:1 67:1 65:1 64:1 62:1 60:1 60:1 62:1 64:1 62:1.5 60:.5 60:2" },
    { "Amazing Grace",     7, false, "62:1 67:2 71:.5 67:.5 71:2 69:1 67:2 64:1 62:2 62:1 67:2 71:.5 67:.5 71:2 69:1 74:5 71:1 74:1.5 71:.5 74:.5 71:.5 67:2 62:1 64:1.5 67:.5 67:.5 64:.5 62:2 62:1 67:2 71:.5 67:.5 71:2 69:1 67:3" },
    { "Joy to the World",  2, false, "74:1 73:.75 71:.25 69:1.5 67:.5 66:1 64:1 62:1.5 69:.5 71:1.5 71:.5 73:1.5 73:.5 74:2" },
    { "Silent Night",      10, false, "65:1.5 67:.5 65:1 62:3 65:1.5 67:.5 65:1 62:3 72:2 72:1 69:3 70:2 70:1 65:3 67:2 67:1 70:1.5 69:.5 67:1 65:1.5 67:.5 65:1 62:3 72:2 72:1 75:1.5 72:.5 69:1 70:3 74:3 70:1.5 65:.5 62:1 65:1.5 63:.5 60:1 58:4" },
    { "Greensleeves",      9, true,  "69:1 72:2 74:1 76:1.5 77:.5 76:1 74:2 71:1 67:1.5 69:.5 71:1 72:2 69:1 69:1.5 68:.5 69:1 71:2 68:1 64:2 69:1 72:2 74:1 76:1.5 77:.5 76:1 74:2 71:1 67:1.5 69:.5 71:1 72:1.5 71:.5 69:1 68:1.5 66:.5 68:1 69:3 69:3" },
    { "God Rest Ye",       4, true,  "64:1 64:1 71:1 71:1 69:1 67:1 66:1 64:1 62:1 64:1 66:1 67:1 69:1 71:3 64:1 64:1 71:1 71:1 69:1 67:1 66:1 64:1 62:1 64:1 66:1 67:1 69:1 71:3 71:1 72:1 69:1 71:1 72:1 74:1 76:1 71:1 69:1 67:1 64:1 66:1 67:1 69:2 67:.5 69:.5 71:2 72:.5 71:.5 71:1 69:1 67:1 66:1 64:3" },
    { "House of Rising Sun", 9, true, "69:1 69:1 71:1 72:1 76:1 74:1 69:3 69:1 81:1 81:1 81:1 79:1 76:4 76:1 81:1 81:1 81:1 79:1 76:1 74:1 72:1 69:3 69:1 69:1 72:1 76:1 74:1 72:1 69:1 69:1 68:1 64:1 68:1 69:4" },
    { "Wayfaring Stranger", 2, true, "62:1 69:1 69:1 69:1 67:1 65:1 67:1 69:3 65:1 62:1 60:1 62:3 62:1 69:1 69:1 69:1 72:1 69:1 67:1 69:4 69:1 72:1 74:2 74:1 72:1 69:1 72:1 69:3 67:1 65:1 67:1 69:1 65:1 62:1 60:1 62:4" },
};

void sing (KeyFinder& k, const Tune& t, int transposed, double tuning, unsigned seed)
{
    std::mt19937 g (seed); Normal n;
    std::string s (t.notes);
    double last = -1;
    for (size_t pos = 0; pos < s.size();)
    {
        const double note = std::strtod (s.c_str() + pos, nullptr);
        pos = s.find (':', pos) + 1;
        const double beats = std::strtod (s.c_str() + pos, nullptr);
        pos = std::min (s.find (' ', pos), s.size() - 1) + 1;
        const double centre = note + transposed + tuning + 0.15 * n (g), from = last < 0 ? centre - 1 : last, len = beats * 0.5;
        for (double x = 0; x < len * 0.92; x += 0.00133)
        {
            const double u = std::min (1.0, x / 0.07);
            k.add (static_cast<float> (from + (centre - from) * u + (x > 0.25 ? 0.4 : 0.0) * std::sin (2 * pi * 5.5 * x) + 0.05 * n (g)), 0.00133f);
        }
        last = centre;
    }
}

void testKeyFinder()
{
    section ("Key finder");
    int right = 0, total = 0;
    double lowest = 1;
    // Synthetic: scale tones, tonic triad stressed, all 24 keys.
    for (int minor = 0; minor < 2; ++minor)
        for (int key = 0; key < 12; ++key)
        {
            const Tune t { "", 0, minor == 1, minor ? "60:2 62:1 63:1.5 65:1 67:2 68:1 70:1 72:2 67:1 63:1 62:1 60:3" : "60:2 62:1 64:1.5 65:1 67:2 69:1 71:1 72:2 67:1 64:1 62:1 60:3" };
            KeyFinder k; sing (k, t, key, 0, 1);
            const auto e = k.estimate();
            right += e.key == key && e.scale == (minor ? Scale::naturalMinor : Scale::major);
            lowest = std::min (lowest, static_cast<double> (e.confidence));
        }
    above ("synthetic melodies, right out of 24 keys", right, 24);
    above ("  lowest confidence", lowest, 0.4);

    right = 0;
    double confRight = 0, confWrong = 0; int sure = 0, sureRight = 0;
    for (auto& t : tunes)
    {
        int r = 0; double conf = 0;
        for (int key = 0; key < 12; ++key)
            for (int take = 0; take < 12; ++take)
            {
                const double tuning = take % 3 == 0 ? 0.0 : take % 3 == 1 ? 0.3 : -0.35;
                KeyFinder k; sing (k, t, key - 6, tuning, static_cast<unsigned> (key + 1 + 12 * (take / 3)));
                const auto e = k.estimate();
                const bool ok = e.key == (t.key + key + 6) % 12 && e.scale == (t.minor ? Scale::naturalMinor : Scale::major);
                r += ok; conf += static_cast<double> (e.confidence) / 144; ++total;
                (ok ? confRight : confWrong) += static_cast<double> (e.confidence);
                if (e.confidence >= 0.5f) { ++sure; sureRight += ok; }
            }
        right += r;
        std::printf ("       %-22s %3d / 144   mean confidence %.2f\n", t.name, r, conf);
    }
    above ("9 tunes x 12 keys x tuning 0/+30/-35 cent x 4, share right", static_cast<double> (right) / total, 0.95);
    if (sure > 0) above ("  share right when confidence >= 0.5", static_cast<double> (sureRight) / sure, 0.99);
    std::printf ("       mean confidence: right %.2f, wrong %.2f; confident in %d of %d\n", confRight / std::max (1, right), total > right ? confWrong / (total - right) : 0.0, sure, total);

    // No key: syllables of a speaking or rapping voice glide, sit anywhere between the notes, and wander.
    for (int kind = 0; kind < 2; ++kind)
    {
        int believed = 0; double highest = 0;
        for (unsigned seed = 1; seed <= 100; ++seed)
        {
            std::mt19937 g (seed); Normal n;
            KeyFinder k; double y = 50;
            for (double t = 0; t < 20;)
            {
                const double len = 0.11 + 0.19 * uniform (g), centre = 50 + 2.2 * n (g), slope = kind == 0 ? 6 * n (g) : uniform (g) < 0.7 ? 0.0 : 3 * n (g);
                for (double x = 0; x < len; x += 0.00133) { y += 0.06 * (centre + slope * (x / len - 0.5) - y); k.add (static_cast<float> (y), 0.00133f); }
                t += len;
            }
            const auto c = static_cast<double> (k.estimate().confidence);
            believed += c >= 0.5; highest = std::max (highest, c);
        }
        below (kind == 0 ? "100 speech-like takes of 20 s: confidence >= 0.5" : "100 rap-like takes of 20 s: confidence >= 0.5", believed, 1);
        below ("  highest confidence", highest, 0.8);
    }

    KeyFinder k;
    below ("confidence with nothing sung", static_cast<double> (k.estimate().confidence), 0);
    for (int i = 0; i < 20000; ++i) k.add (57.1f, 0.0013f);
    below ("confidence after one long note", static_cast<double> (k.estimate().confidence), 0.05);
    k.reset();
    for (int i = 0; i < 24000; ++i) k.add (static_cast<float> (48 + i / 1000), 0.0013f);
    below ("confidence after a chromatic scale", static_cast<double> (k.estimate().confidence), 0.05);
    k.add (std::numeric_limits<float>::quiet_NaN(), 1); k.add (60, std::numeric_limits<float>::infinity()); k.add (-1, 1); k.add (60, -3); k.add (1e30f, 1);
    check (std::isfinite (k.estimate().confidence), "garbage input ignored", static_cast<double> (k.estimate().confidence), "finite");
    k.reset();
    sing (k, tunes[1], 0, 0, 1);
    const float c1 = k.estimate().confidence;
    for (int i = 0; i < 40; ++i) sing (k, tunes[1], 0, 0, 1);
    above ("confidence grows with more material", static_cast<double> (k.estimate().confidence - c1), 0);
}
} // namespace

//======================================================================================================================
// A contour with one edited note from 0.5 to 1.0 s.
Note editedNote (double sung, double target, NoteMode mode = NoteMode::fixed)
{
    Note n;
    n.id = 1; n.start = 0.5; n.end = 1.0; n.mode = mode;
    n.sung = static_cast<float> (sung); n.target = static_cast<float> (target);
    return n;
}
std::vector<Point> runWithNote (const CorrectorParams& p, const Contour& f, const Note& note, double t1 = 1.6, int hop = kHop)
{
    PitchCorrector c;
    c.prepare (kRate);
    std::vector<Point> r;
    for (int n = 0; n * hop / kRate < t1; ++n)
    {
        const double t = n * hop / kRate, m = f (t);
        c.setParams (p);
        r.push_back ({ t, static_cast<float> (m), c.process (est (m), hop, t >= note.start && t < note.end ? &note : nullptr) });
    }
    return r;
}

void testEditedNotes()
{
    section ("Notes edited by hand");
    const Contour phrase = [] (double t) { return t < 0.5 ? 60.2 : t < 1.0 ? 62.15 + 0.3 * std::sin (2 * pi * 5.5 * t) : t < 1.3 ? 59.8 : -1.0; };

    // The user's word counts, not scale, Flex or amount. Any retune time gets there, because the note is moved as a whole.
    for (float retune : { 0.0f, 20.0f, 100.0f, 400.0f })
    {
        double worst = 0;
        for (double target : { 50.0, 59.0, 63.5, 64.25, 69.0, 74.0 })
        {
            auto p = params (retune, Scale::minorPentatonic, 4);
            p.flexTune = 1.0f; p.amount = 0.0f;
            const auto r = runWithNote (p, phrase, editedNote (62.15, target));
            worst = std::max (worst, std::abs (meanOf (r, 0.6, 0.96, realOut) - target));
        }
        below (("distance from the target, semitones, retune " + std::to_string (static_cast<int> (retune))).c_str(), worst, retune > 200 ? 0.1 : 0.03);
    }

    // It arrives at once. The live correction would have to find out first.
    {
        const auto r = runWithNote (params (20), phrase, editedNote (62.15, 69));
        below ("seconds until the note is within half a semitone", firstTime (r, 0.5, [] (const Point& q) { return std::abs (realOut (q) - 69) < 0.5; }), 0.008);
        // The sound after it is the one without the edit.
        const auto live = run (params (20), phrase, 1.6);
        double before = 0, after = 0;
        for (size_t i = 0; i < r.size(); ++i)
        {
            const double d = std::abs (st (r[i]) - st (live[i]));
            if (r[i].t < 0.5 - 1e-6) before = std::max (before, d);
            if (r[i].t > 1.012) after = std::max (after, d);
        }
        below ("difference before the note", before, 0.0);
        below ("difference from 12 ms after it on", after, 0.0);
    }

    // The detector is an octave off: at the start for 30 ms, and in the middle for 100 ms.
    for (double error : { -12.0, 12.0, -19.02, 24.0 })
    {
        const auto wrong = [&] (double t) { return phrase (t) + ((t > 0.5 && t < 0.53) || (t > 0.7 && t < 0.8) ? error : 0.0); };
        const auto r = runWithNote (params (0), wrong, editedNote (62.15, 67));
        double worst = 0;
        for (const auto& q : r) if (q.t > 0.512 && q.t < 0.995) worst = std::max (worst, std::abs (phrase (q.t) + st (q) - 67));
        below (("detector off by " + std::to_string (static_cast<int> (error)) + " semitones: largest error of the output").c_str(), worst, 0.35);
    }
    // But a scoop from an octave below is sung like that, and still gets where it belongs.
    {
        const auto scoop = [] (double t) { return t < 0.5 ? -1.0 : 50.0 + 12.0 * std::clamp ((t - 0.6) / 0.15, 0.0, 1.0); };
        const auto r = runWithNote (params (20), scoop, editedNote (62, 64));
        below ("scoop over an octave: error 60 ms into the note", std::abs (meanOf (r, 0.58, 0.60, realOut) - 64), 6.0);
        below ("scoop over an octave: error in the end", std::abs (meanOf (r, 0.85, 0.98, realOut) - 64), 0.05);
    }

    // The detector still sees the note before for 20 ms (short latency). The shift must be the one of the new note, not of the old pitch.
    {
        const auto late = [&] (double t) { return t >= 0.5 && t < 0.52 ? 60.2 : phrase (t); };
        const auto r = runWithNote (params (0), late, editedNote (62.15, 67));
        double worst = 0;
        for (const auto& q : r) if (q.t > 0.505 && q.t < 0.52) worst = std::max (worst, std::abs (phrase (q.t) + st (q) - 67));
        below ("pitch of the note before for 20 ms: error of the output", worst, 0.35);
    }

    // After a rest there is nothing to glide from, and the ratio is there before the voice is.
    {
        const auto rest = [] (double t) { return t > 0.52 && t < 0.98 ? 61.7 : -1.0; };
        const auto r = runWithNote (params (100), rest, editedNote (61.7, 66));
        double worst = 0;
        for (const auto& q : r) if (q.in >= 0) worst = std::max (worst, std::abs (realOut (q) - 66));
        below ("after a rest: largest error from the first moment on", worst, 0.02);
        below ("back at unity after it", std::abs (st (r.back())), 1e-3);
    }

    // As sung
    {
        const auto r = runWithNote (params (0), phrase, editedNote (62.15, 0, NoteMode::asSung));
        below ("as sung: largest shift", peakOf (r, 0.503, 1.0, st), 1e-6);
        auto p = params (0);
        p.transposeSt = 3; p.detuneCents = 20;
        const auto q = runWithNote (p, phrase, editedNote (62.15, 0, NoteMode::asSung));
        below ("as sung, transposed by 3.2: largest error", peakOf (q, 0.503, 1.0, [] (const Point& x) { return st (x) - 3.2; }), 1e-5);
        const auto v = runWithNote (p, phrase, editedNote (62.15, 65));
        below ("fixed, transposed by 3.2", std::abs (meanOf (v, 0.6, 0.96, realOut) - 68.2), 0.02);
    }

    // Own settings of a note that the scale still decides
    {
        auto n = editedNote (62.15, 0, NoteMode::automatic);
        n.retuneMs = 0;
        const auto r = runWithNote (params (400), phrase, n);
        below ("automatic, retune 0 in this note: distance from the scale note", peakOf (r, 0.55, 0.99, [] (const Point& q) { return realOut (q) - 62; }), 0.001);
        n.retuneMs = -1;
        const auto same = runWithNote (params (30), phrase, n), live = run (params (30), phrase, 1.6);
        double d = 0;
        for (size_t i = 0; i < same.size(); ++i) d = std::max (d, std::abs (st (same[i]) - st (live[i])));
        below ("automatic without own settings: difference to live", d, 1e-6);
    }

    // Vibrato of the note adds to the knob.
    {
        const Contour sung = [] (double t) { return 62 + 0.4 * std::sin (2 * pi * 5.5 * t); };
        double depth[3];
        for (int i = 0; i < 3; ++i)
        {
            auto n = editedNote (62, 64);
            n.start = 0.5; n.end = 3; n.vibrato = static_cast<float> (i - 1);
            depth[i] = amplitudeAt (runWithNote (params (100), sung, n, 3), 5.5, 1.5, 3, realOut);
        }
        within ("vibrato -1: depth left, of 0.39", depth[0], 0.0, 0.06);
        within ("vibrato  0: depth", depth[1], 0.36, 0.41);
        within ("vibrato +1: depth", depth[2], 0.70, 0.82);
        auto n = editedNote (62, 64, NoteMode::asSung);
        n.end = 3; n.vibrato = -1;
        below ("as sung with vibrato -1: depth", amplitudeAt (runWithNote (params (100), sung, n, 3), 5.5, 1.5, 3, realOut), 0.06);
    }

    // Transition: from the note before into the edited one and out of it, without a step.
    {
        auto p = params (10);
        p.transitionMs = 150;
        const Contour held = [] (double t) { return t < 1.5 ? 60.0 : -1.0; };
        const auto r = runWithNote (p, held, editedNote (60, 65));
        within ("transition 150: way covered after 70 ms", meanOf (r, 0.568, 0.572, realOut), 61.5, 63.5);
        within ("transition 150: arrived after 160 ms", meanOf (r, 0.66, 0.95, realOut), 64.97, 65.01);
        below ("transition 150: largest step per hop", maxStep (r), 0.06);
        within ("transition 150: way back after 70 ms", meanOf (r, 1.068, 1.072, realOut), 61.5, 63.5);
    }

    // Concert A is a matter of the target only.
    {
        auto p = params (0);
        p.concertA = 432;
        const double low = 12 * std::log2 (432.0 / 440.0);      // the test counts from 440
        const auto r = runWithNote (p, phrase, editedNote (62.15, 65));
        below ("concert A 432: distance from the target", std::abs (meanOf (r, 0.55, 0.99, realOut) - (65 + low)), 0.001);
    }

    // Edits while the note sounds, and nonsense.
    {
        PitchCorrector c;
        c.prepare (kRate);
        c.setParams (params (20));
        std::mt19937 g (5);
        double worst = 0, last = 0;
        bool sane = true;
        const auto before = allocations.load();
        for (int i = 0; i < 60000; ++i)
        {
            auto n = editedNote (60, 60 + static_cast<int> (g() % 25) - 12, static_cast<NoteMode> (g() % 5));
            n.id = static_cast<std::uint32_t> (g() % 3);
            const float odd[] = { std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity(), -1e30f, 1e30f, 0.0f };
            if (g() % 4 == 0) n.target = odd[g() % 5];
            if (g() % 4 == 0) n.sung = odd[g() % 5];
            if (g() % 4 == 0) n.retuneMs = odd[g() % 5];
            if (g() % 4 == 0) n.vibrato = odd[g() % 5];
            if (g() % 8 == 0) n.end = std::numeric_limits<double>::quiet_NaN();
            const auto o = c.process (est (g() % 5 == 0 ? -1.0 : 60 + 0.001 * static_cast<double> (g() % 1000)), kHop, g() % 3 == 0 ? nullptr : &n);
            sane = sane && o.ratio >= 0.25f && o.ratio <= 4.0f && std::isfinite (o.outputMidi) && std::isfinite (o.targetMidi);
        }
        check (sane, "random notes: ratio 0.25 .. 4, everything finite", sane, "1");
        below ("random notes: allocations", static_cast<double> (allocations.load() - before), 0);

        // dragging the note while it sounds: no step
        c.reset();
        for (int i = 0; i < 1500; ++i)
        {
            const auto n = editedNote (60, 60 + i / 150);
            const double s = ratioToSemitones (c.process (est (60), kHop, &n).ratio);
            if (i > 0) worst = std::max (worst, std::abs (s - last));
            last = s;
        }
        below ("dragging the note: largest step per hop of 0.7 ms, for a semitone", worst, 0.25);
    }
}

int main()
{
    testScales();
    testHardTune();
    testRetune();
    testTransition();
    testHysteresis();
    testRealSinging();
    testRobustness();
    testHumanizeFlexAmount();
    testNaturalVibrato();
    testTransposeAndVibrato();
    testMidi();
    testNoCorrection();
    testHopInvariance();
    testSampleRates();
    testFuzz();
    testKeyFinder();
    testEditedNotes();
    std::printf ("\n%d checks, %d failed\n", checks, failures);
    return failures ? 1 : 0;
}
