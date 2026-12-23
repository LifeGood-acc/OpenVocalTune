// Notes edited by hand, as the engine plays them, and the recording they are made from. Exit code = number of failures.
//   test_note_playback [part]      parts: silent, border, pitch, clicks, host, record, threads
#include "engine/Engine.h"

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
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
void* operator new (std::size_t n, const std::nothrow_t&) noexcept        { return countedAlloc (n, 1); }
void* operator new[] (std::size_t n, const std::nothrow_t&) noexcept      { return countedAlloc (n, 1); }
void operator delete (void* p, const std::nothrow_t&) noexcept                  { countedFree (p, 1); }
void operator delete[] (void* p, const std::nothrow_t&) noexcept                { countedFree (p, 1); }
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
using namespace ovt;
constexpr double pi = std::numbers::pi;
constexpr double stopped = std::numeric_limits<double>::quiet_NaN();
using Buffer = std::vector<float>;
int failures = 0;

void check (bool ok, const char* what)
{
    std::printf ("  %s %s\n", ok ? "ok  " : "FAIL", what);
    if (! ok) ++failures;
}
void limit (const char* what, double value, double most)
{
    std::printf ("  %s %-86s %9.3f  (<= %g)\n", value <= most ? "ok  " : "FAIL", what, value, most);
    if (! (value <= most)) ++failures;
}
double hertz (double midi)   { return 440.0 * std::exp2 ((midi - 69.0) / 12.0); }
double midiOf (double hz)    { return 69.0 + 12.0 * std::log2 (hz / 440.0); }

constexpr VoiceType voices[] = { VoiceType::soprano, VoiceType::altoTenor, VoiceType::lowMale, VoiceType::instrument, VoiceType::bassInstrument };
const char* const voiceNames[] = { "soprano", "altoTenor", "lowMale", "instrument", "bass" };
constexpr int usualPitch[] = { 64, 55, 47, 55, 37 };
constexpr QualityMode modes[] = { QualityMode::lowLatency, QualityMode::highQuality, QualityMode::live };
const char* const modeNames[] = { "low", "high", "live" };

//====================================================================================================================== signals
// Glottal flow derivative through five formants, with aspiration and jitter.
struct Voice
{
    double rate, phase = 0, jitter = 0;
    std::uint32_t seed = 7;
    struct Resonator { double b, a1, a2, y1 = 0, y2 = 0; };
    std::vector<Resonator> formants;

    explicit Voice (double r) : rate (r)
    {
        const double f[] = { 650, 1080, 2650, 2900, 3250 }, bw[] = { 80, 90, 120, 130, 140 };
        for (int i = 0; i < 5; ++i)
        {
            const double rr = std::exp (-pi * bw[i] / rate), a1 = 2 * rr * std::cos (2 * pi * f[i] / rate), a2 = -rr * rr;
            formants.push_back ({ 1 - a1 - a2, a1, a2 });
        }
    }
    double noise()       // -1.7 .. 1.7, the same on every platform
    {
        seed = seed * 1664525u + 1013904223u;
        return (static_cast<double> (seed >> 8) / 8388608.0 - 1.0) * 1.7;
    }
    float next (double midi, double level = 1.0, double breath = 0.02)
    {
        double source = 0;
        const double hz = hertz (midi);
        for (int k = 0; k < 4; ++k)
        {
            phase += hz * (1.0 + jitter) / (4 * rate);
            if (phase >= 1) { phase -= 1; jitter = 0.002 * noise(); }
            constexpr double open = 0.4, close = 0.16;
            double d = 0;
            if (phase < open)              d = 0.5 * pi / open * std::sin (pi * phase / open);
            else if (phase < open + close) d = -0.5 * pi / close * std::sin (0.5 * pi * (phase - open) / close);
            source += 0.25 * d;
        }
        double x = level * (0.1 * source + breath * 0.1 * noise());
        for (auto& r : formants)
        {
            const double y = r.b * x + r.a1 * r.y1 + r.a2 * r.y2;
            r.y2 = r.y1; r.y1 = y; x = y;
        }
        return static_cast<float> (x);
    }
};

// Peak 0.5. pitch (seconds) in MIDI, < 0 = silence.
Buffer sing (double rate, double seconds, const std::function<double (double)>& pitch)
{
    Voice v (rate);
    Buffer b (static_cast<std::size_t> (rate * seconds));
    double level = 0, held = 60, peak = 1e-9;
    for (std::size_t i = 0; i < b.size(); ++i)
    {
        const double m = pitch (static_cast<double> (i) / rate);
        if (m >= 0) held = m;
        level += std::clamp ((m >= 0 ? 1.0 : 0.0) - level, -250.0 / rate, 250.0 / rate);
        b[i] = v.next (held, level);
        peak = std::max (peak, static_cast<double> (std::abs (b[i])));
    }
    for (auto& x : b) x = static_cast<float> (0.5 * x / peak);
    return b;
}

Note makeNote (std::uint32_t id, double start, double end, double sung, double target, NoteMode mode = NoteMode::fixed)
{
    Note n;
    n.id = id; n.start = start; n.end = end; n.mode = mode;
    n.sung = static_cast<float> (sung); n.target = static_cast<float> (target);
    return n;
}

//====================================================================================================================== running the engine
struct Setup
{
    double rate = 48000;
    int    block = 256;
    EngineParams params;
    const NoteMap* notes = nullptr;
    bool   record = false;
    std::function<double (std::size_t)> host;              // place of a sample on the timeline
    std::function<void (Engine&, std::size_t)> eachBlock;  // before a block
    std::function<void (EngineParams&, std::size_t)> automate;

    Setup (double r, int b, VoiceType v = VoiceType::altoTenor, QualityMode q = QualityMode::highQuality, float retune = 20) : rate (r), block (b)
    {
        params.voice = v; params.quality = q; params.corrector.retuneMs = retune;
        host = [r] (std::size_t i) { return static_cast<double> (i) / r; };
    }
};

struct Result { Buffer out; std::vector<SungPoint> sung; double latency = 0; };      // latency in seconds

Result play (const Setup& s, const Buffer& in)
{
    auto engine = std::make_unique<Engine>();
    engine->setParams (s.params);
    engine->prepare (s.rate, std::min (s.block, 1024), 1);
    engine->setRecording (s.record);
    Result r;
    r.out.resize (in.size());
    r.latency = engine->latencySamples() / s.rate;
    std::vector<SungPoint> points (512);
    auto params = s.params;
    for (std::size_t p = 0; p < in.size(); p += static_cast<std::size_t> (s.block))
    {
        if (s.automate) s.automate (params, p);
        const float* i = in.data() + p;
        float* o = r.out.data() + p;
        {
            const AudioSection section;
            engine->setParams (params);
            engine->setNotes (s.notes);
            if (s.eachBlock) s.eachBlock (*engine, p);
            engine->process (&i, &o, 1, static_cast<int> (std::min (static_cast<std::size_t> (s.block), in.size() - p)), s.host (p));
        }
        for (int n; (n = engine->popRecording (points.data(), static_cast<int> (points.size()))) > 0;) r.sung.insert (r.sung.end(), points.begin(), points.begin() + n);
    }
    return r;
}

bool same (const Buffer& a, const Buffer& b)   { return a.size() == b.size() && std::memcmp (a.data(), b.data(), a.size() * sizeof (float)) == 0; }

//====================================================================================================================== measurements
double similarity (const Buffer& x, double centre, int lag, int window)
{
    const auto a = static_cast<std::ptrdiff_t> (std::lround (centre - 0.5 * (window + lag)));
    if (a < 0 || a + window + lag >= static_cast<std::ptrdiff_t> (x.size())) return 0;
    double xy = 0, xx = 1e-12, yy = 1e-12;
    for (int i = 0; i < window; ++i)
    {
        const double p = x[static_cast<std::size_t> (a + i)], q = x[static_cast<std::size_t> (a + i + lag)];
        xy += p * q; xx += p * p; yy += q * q;
    }
    return xy / std::sqrt (xx * yy);
}

// When the signal stops repeating with one pitch and starts with the other. Symmetric in time, so without a bias of its own.
double borderTime (const Buffer& y, double rate, double from, double to, double around)
{
    const int window = static_cast<int> (0.8 * rate / hertz (std::min (from, to)));
    const auto fits = [&] (double t, double midi)
    {
        const int lag = static_cast<int> (std::lround (rate / hertz (midi))), step = std::max (1, lag / 200);
        double best = 0;
        for (int k = -3; k <= 3; ++k) best = std::max (best, similarity (y, t * rate, lag + k * step, window));
        return best;
    };
    double last = 0;
    bool   started = false;
    for (double t = around - 0.03; t < around + 0.06; t += 0.0005)
    {
        const double d = fits (t, from) - fits (t, to);
        if (started && last > 0 && d <= 0) return t;
        last = d;
        started = true;
    }
    return 1e3;
}

// Pitch near an expected one, refined over several periods.
double pitchAt (const Buffer& y, double rate, double t, double expected)
{
    const int window = static_cast<int> (0.03 * rate), first = static_cast<int> (rate / hertz (expected + 5)), last = static_cast<int> (rate / hertz (expected - 5));
    double best = -1, period = 0;
    for (int lag = first; lag <= last; ++lag)
        if (const double s = similarity (y, t * rate, lag, window); s > best) { best = s; period = lag; }
    for (int m : { 1, 2, 3 })
    {
        int    l = static_cast<int> (std::lround (period * m));
        double v = similarity (y, t * rate, l, window);
        for (int step : { -1, 1 })
            for (double w; (w = similarity (y, t * rate, l + step, window)) > v;) { l += step; v = w; }
        const double a = similarity (y, t * rate, l - 1, window), b = similarity (y, t * rate, l + 1, window), curve = a - 2 * v + b;
        if (v < 0.6) break;
        period = (l + (curve < 0 ? 0.5 * (a - b) / curve : 0.0)) / m;
    }
    return midiOf (rate / period);
}

double median (std::vector<double> v)
{
    if (v.empty()) return 1e9;
    std::nth_element (v.begin(), v.begin() + static_cast<std::ptrdiff_t> (v.size() / 2), v.end());
    return v[v.size() / 2];
}

// Clicks: the largest third difference (which a smooth voice keeps small) and the largest sample.
struct Edge { double bend = 0, peak = 0; };
Edge edges (const Buffer& x, double rate, double from, double to)
{
    Edge e;
    const auto a = static_cast<std::size_t> (std::max (3.0, from * rate)), b = std::min (x.size(), static_cast<std::size_t> (std::max (0.0, to) * rate));
    for (std::size_t i = a; i < b; ++i)
    {
        e.bend = std::max (e.bend, std::abs (static_cast<double> (x[i]) - 3.0 * x[i - 1] + 3.0 * x[i - 2] - x[i - 3]));
        e.peak = std::max (e.peak, static_cast<double> (std::abs (x[i])));
    }
    return e;
}
double decibels (double x)   { return 20 * std::log10 (std::max (x, 1e-12)); }

//====================================================================================================================== tests
double phrase (double t)
{
    const double u = std::fmod (t, 1.2);
    return (u < 0.3 ? 55.2 : u < 0.6 ? 58.9 : u < 1.0 ? 57.1 : -100.0) + 0.3 * std::sin (2 * pi * 5.5 * t);
}

void testSilent()
{
    std::printf ("No edited note in force: the sound is the same, bit by bit\n");
    bool idle = true, elsewhere = true, notPlaying = true, recording = true, before = true, differs = true;
    const NoteMap nothing { NoteList { makeNote (1, 0.1, 0.2, 55, 60, NoteMode::automatic) } }, far { NoteList { makeNote (1, 50, 60, 55, 60) } },
                  now { NoteList { makeNote (1, 0.7, 1.4, 58, 62) } };
    for (double rate : { 44100.0, 96000.0 })
    {
        const auto in = sing (rate, 1.6, phrase);
        for (auto q : modes)
        {
            Setup s (rate, 333, VoiceType::altoTenor, q);
            s.params.corrector.scale = Scale::major;
            const auto plain = play (s, in).out;
            s.record = true;            recording  = recording && same (plain, play (s, in).out);
            s.record = false;
            s.notes = &nothing;         idle       = idle && same (plain, play (s, in).out);
            s.notes = &far;             elsewhere  = elsewhere && same (plain, play (s, in).out);
            s.notes = &now;
            const auto edited = play (s, in);
            const auto until = static_cast<std::size_t> ((0.7 + edited.latency - 0.012) * rate);
            before  = before && std::memcmp (plain.data(), edited.out.data(), until * sizeof (float)) == 0;
            differs = differs && ! same (plain, edited.out);
            s.host = [] (std::size_t) { return stopped; };
            notPlaying = notPlaying && same (plain, play (s, in).out);
        }
    }
    check (recording, "recording on");
    check (idle, "a map without edits");
    check (elsewhere, "edits elsewhere in the song");
    check (notPlaying, "host stopped or position unknown");
    check (before, "everything up to 12 ms before the note (what the frames of the shifter reach)");
    check (differs, "and the note itself does change something");
}

void testBorders()
{
    std::printf ("Borders: when the output changes, compared with the start and end of the note plus the announced latency, ms\n");
    const int blocks[] = { 64, 511, 4096, 37 };
    double worstMean = 0, worstOne = 0, worstBass = 0;
    int    lost = 0, turn = 0;
    const std::vector<double> rates = OVT_TEST_SANITIZED ? std::vector<double> { 48000 } : std::vector<double> { 44100, 48000, 96000, 192000 };
    for (double rate : rates)
        for (std::size_t q = 0; q < 3; ++q)
        {
            std::printf ("    %6.0f %-4s", rate, modeNames[q]);
            for (std::size_t v = 0; v < 5; ++v)
            {
                const double period = 1000.0 / hertz (usualPitch[v]), base = usualPitch[v];
                double sum[2] = {}, most = 0;
                constexpr int tries = OVT_TEST_SANITIZED ? 2 : 4;
                for (int k = 0; k < tries; ++k)
                {
                    // the note itself is sung 3 semitones higher, or not
                    const double t1 = 0.25 + 0.00137 * k, t2 = 0.42 + 0.0021 * k, leap = k & 1 ? 3 : 0, away = 60.0;
                    const auto in = sing (rate, 0.6, [&] (double t) { return base + (t >= t1 && t < t2 ? leap : 0.0); });
                    const NoteMap map { NoteList { makeNote (1, away + t1, away + t2, base + leap, base + leap + 4) } };
                    Setup s (rate, blocks[turn++ & 3], voices[v], modes[q]);
                    s.host = [=] (std::size_t i) { return away + static_cast<double> (i) / rate; };
                    s.notes = &map;
                    const auto r = play (s, in);
                    const double up   = 1000 * (borderTime (r.out, rate, base, base + leap + 4, t1 + r.latency) - t1 - r.latency),
                                 down = 1000 * (borderTime (r.out, rate, base + leap + 4, base, t2 + r.latency) - t2 - r.latency);
                    for (double e : { up, down }) if (e > 500) ++lost;
                    sum[0] += up / tries; sum[1] += down / tries;
                    most = std::max ({ most, std::abs (up) - period, std::abs (down) - period });
                }
                std::printf ("  %s %+.1f %+.1f", voiceNames[v], sum[0], sum[1]);
                const double mean = std::max (std::abs (sum[0]), std::abs (sum[1]));
                if (v == 4) worstBass = std::max (worstBass, mean);
                else        worstMean = std::max (worstMean, mean);
                worstOne = std::max (worstOne, most);
            }
            std::printf ("\n");
        }
    check (lost == 0, "every border found");
    limit ("largest mean error of a voice type and mode, ms", worstMean, 5.0);
    limit ("bass at 69 Hz (one period is 14 ms), ms", worstBass, 7.5);
    limit ("largest single error beyond one period of the voice, ms", worstOne, 5.0);

    // single samples
    const double rate = 48000, t1 = 0.25, t2 = 0.4;
    const auto in = sing (rate, 0.5, [] (double) { return 55.0; });
    const NoteMap map { NoteList { makeNote (1, t1, t2, 55, 60) } };
    Setup s (rate, 1);
    s.notes = &map;
    const auto one = play (s, in).out;
    s.block = 480;
    check (same (one, play (s, in).out), "blocks of 1 and 480 samples: the same output");
}

void testPitch()
{
    std::printf ("Pitch of an edited note, cents from its target\n");
    const double rate = 48000;
    const auto sung = [] (double t) { return t < 0.4 ? 53.1 : t < 1.0 ? 57.2 + 0.25 * std::sin (2 * pi * 5.5 * t) : 54.8; };
    const auto in = sing (rate, 1.4, sung);
    double worst = 0, neighbours = 0;
    for (std::size_t q = 0; q < 3; ++q)
        for (float retune : { 0.0f, 20.0f, 200.0f })
        {
            std::printf ("    %-4s retune %3.0f:", modeNames[q], static_cast<double> (retune));
            Setup s (rate, 256, VoiceType::altoTenor, modes[q], retune);
            s.params.corrector.scale = Scale::minorPentatonic;          // all of this is overruled
            s.params.corrector.flexTune = 1;
            s.params.corrector.amount = 0.3f;
            const auto live = play (s, in);
            for (double move : { -12.0, -5.0, 2.0, 3.37, 7.0, 12.0 })
            {
                const NoteMap map { NoteList { makeNote (1, 0.4, 1.0, 57.2, 57 + move) } };
                s.notes = &map;
                const auto r = play (s, in);
                double m = 0;                                           // over two cycles of the vibrato
                for (int k = 0; k < 8; ++k) m += 100.0 / 8 * (pitchAt (r.out, rate, 0.57 + k / 22.0 + r.latency, 57 + move) - 57 - move);
                std::printf (" %+.0f: %+.1f", move, m);
                worst = std::max (worst, std::abs (m));
                for (double t : { 0.3, 1.08, 1.2 })
                    neighbours = std::max (neighbours, 100 * std::abs (pitchAt (r.out, rate, t + r.latency, sung (t)) - pitchAt (live.out, rate, t + r.latency, sung (t))));
            }
            std::printf ("\n");
            s.notes = nullptr;
        }
    limit ("mean inside the note, worst case, cents", worst, 12);
    limit ("notes before and after it: largest difference to the unedited sound, cents", neighbours, 5);

    Setup s (rate, 256, VoiceType::altoTenor, QualityMode::highQuality, 0);
    s.params.corrector.concertA = 432;
    s.params.corrector.transposeSt = -1;
    const NoteMap tuned { NoteList { makeNote (1, 0.4, 1.0, 57.2, 60) } }, asSung { NoteList { makeNote (1, 0.4, 1.0, 57.2, 0, NoteMode::asSung) } };
    s.notes = &tuned;
    const auto a = play (s, in);
    const double wanted = 59 + 12 * std::log2 (432.0 / 440.0);
    limit ("concert A 432, transposed by -1: cents", 100 * std::abs (pitchAt (a.out, rate, 0.7 + a.latency, wanted) - wanted), 5);
    s.notes = &asSung;
    s.params.corrector.concertA = 440;
    const auto b = play (s, in);
    double most = 0;
    for (double t = 0.45; t < 0.97; t += 0.05) most = std::max (most, 100 * std::abs (pitchAt (b.out, rate, t + b.latency, 56) + 1 - pitchAt (in, rate, t, 57)));
    limit ("as sung, transposed by -1: largest difference to the singer, cents", most, 5);
}

// Everything that starts or ends an edit. Compared with the same output nearby and with the unedited sound.
void testClicks()
{
    std::printf ("Clicks: bend of the waveform and peak in the 30 ms after an event, dB over the surroundings\n");
    const double rate = 48000;
    const auto in = sing (rate, 1.6, [] (double t) { return 55.2 + 0.2 * std::sin (2 * pi * 5 * t); });
    NoteList list { makeNote (1, 0.3, 1.3, 55.2, 60) }, moved { makeNote (1, 0.3, 1.3, 55.2, 50) }, two { makeNote (1, 0.3, 0.8, 55.2, 62), makeNote (2, 0.8, 1.3, 55.2, 50) };
    const NoteMap up (list), down (moved), both (two);
    const auto time = [rate] (std::size_t i) { return static_cast<double> (i) / rate; };
    const auto at8 = static_cast<std::size_t> (0.8 * rate);

    struct Case { const char* name; const NoteMap* notes; std::function<double (std::size_t)> host; std::function<void (Engine&, std::size_t)> act; double when; };
    const Case cases[] = {
        { "start of a note, up",            &up,   time, {}, 0.3 },
        { "end of a note, up",              &up,   time, {}, 1.3 },
        { "start of a note, down",          &down, time, {}, 0.3 },
        { "end of a note, down",            &down, time, {}, 1.3 },
        { "from one edited note to another", &both, time, {}, 0.8 },
        { "transport stops",                &up,   [=] (std::size_t i) { return i < at8 ? time (i) : stopped; }, {}, 0.8 },
        { "transport starts",               &up,   [=] (std::size_t i) { return i >= at8 ? time (i) : stopped; }, {}, 0.8 },
        { "loop jumps out of the note",     &up,   [=] (std::size_t i) { return i < at8 ? time (i) : time (i) + 100; }, {}, 0.8 },
        { "loop jumps into the note",       &up,   [=] (std::size_t i) { return i >= at8 ? time (i) : time (i) + 100; }, {}, 0.8 },
        { "notes switched on",              &up,   time, [&] (Engine& e, std::size_t i) { if (i < at8) e.setNotes (nullptr); }, 0.8 },
        { "notes switched off",             &up,   time, [&] (Engine& e, std::size_t i) { if (i >= at8) e.setNotes (nullptr); }, 0.8 },
        { "the note is moved by 10 semitones", &up, time, [&] (Engine& e, std::size_t i) { if (i >= at8) e.setNotes (&down); }, 0.8 },
    };
    for (std::size_t q = 0; q < 3; ++q)
    {
        double worstBend = -100, worstPeak = -100;
        for (float retune : { 0.0f, 20.0f })
        {
            Setup s (rate, 64, VoiceType::altoTenor, modes[q], retune);
            const auto live = play (s, in);
            for (const auto& c : cases)
            {
                s.notes = c.notes; s.host = c.host; s.eachBlock = c.act;
                const auto r = play (s, in);
                const double t = c.when + r.latency;
                const auto event = edges (r.out, rate, t - 0.012, t + 0.03), left = edges (r.out, rate, t - 0.06, t - 0.012), right = edges (r.out, rate, t + 0.03, t + 0.08),
                           plain = edges (live.out, rate, t - 0.06, t + 0.08);
                const double bend = decibels (event.bend / std::max ({ left.bend, right.bend, plain.bend })), peak = decibels (event.peak / std::max ({ left.peak, right.peak, plain.peak }));
                if (bend > 4 || peak > 2) std::printf ("    %-4s retune %2.0f, %-34s bend %+5.1f, peak %+5.1f\n", modeNames[q], static_cast<double> (retune), c.name, bend, peak);
                worstBend = std::max (worstBend, bend);
                worstPeak = std::max (worstPeak, peak);
            }
        }
        // In live mode the filter that keeps the formants follows a jump of the shift some 6 ms late, as it does with MIDI targets.
        limit ((std::string (modeNames[q]) + ": largest bend, dB").c_str(), worstBend, modes[q] == QualityMode::live ? 12 : 6);
        limit ((std::string (modeNames[q]) + ": largest peak, dB").c_str(), worstPeak, modes[q] == QualityMode::live ? 6 : 3);
    }
}

void testHost()
{
    std::printf ("What hosts report\n");
    const double rate = 48000;
    const auto in = sing (rate, 1.2, [] (double t) { return t < 1.0 ? 55.1 : -1.0; });
    const NoteMap map { NoteList { makeNote (1, -0.2, 0.2, 55.1, 58), makeNote (2, 0.4, 0.8, 55.1, 60) } };
    Setup s (rate, 64);
    s.notes = &map;
    const auto reference = play (s, in).out;
    const auto time = [rate] (std::size_t i) { return static_cast<double> (i) / rate; };

    s.host = [&] (std::size_t i) { return time (i - i % 1024); };
    check (same (reference, play (s, in).out), "position updated every 16 blocks only: the same output");

    s.host = [&] (std::size_t i) { return time (i) + 0.0004 * std::sin (static_cast<double> (i)); };
    const auto shaky = play (s, in);
    limit ("position off by up to 0.4 ms: error of the border, ms", 1000 * std::abs (borderTime (shaky.out, rate, 55, 60, 0.4 + shaky.latency) - borderTime (reference, rate, 55, 60, 0.4 + shaky.latency)), 1.0);

    s.host = [&] (std::size_t i) { return time (i) * 1.002; };
    const auto drifting = play (s, in);
    limit ("a clock that is 0.2 % fast: error of the border, ms", 1000 * std::abs (borderTime (drifting.out, rate, 55, 60, 0.4 + shaky.latency) - drifting.latency - 0.4 / 1.002), 5.0);

    s.host = [] (std::size_t) { return 0.5; };              // "playing", but standing still
    const auto still = play (s, in);
    s.host = [] (std::size_t) { return stopped; };
    const auto idle = play (s, in);
    limit ("the same position for ever: pitch after half a second, cents from the unedited one",
           100 * std::abs (pitchAt (still.out, rate, 0.7, 55) - pitchAt (idle.out, rate, 0.7, 55)), 2);

    // Nonsense of every kind, with notes and recording on.
    std::mt19937 g (3);
    bool   fine = true;
    double loudest = 0;
    const double odd[] = { stopped, std::numeric_limits<double>::infinity(), -std::numeric_limits<double>::infinity(), 1e300, -1e300, 1e9, -5.0, -0.1, 0.0, 5e-324, 0.5, 0.6 };
    for (auto q : modes)
        for (int block : { 1, 17, 300 })
        {
            Setup w (rate, block, VoiceType::lowMale, q, 0);
            w.notes = &map;
            w.record = true;
            w.host = [&] (std::size_t i) { return g() % 3 == 0 ? time (i) : odd[g() % 12]; };
            const auto r = play (w, block == 1 ? Buffer (in.begin(), in.begin() + 12000) : in);
            for (float x : r.out) { fine = fine && std::isfinite (x); loudest = std::max (loudest, static_cast<double> (std::abs (x))); }
            for (const auto& p : r.sung) fine = fine && std::isfinite (p.time) && std::isfinite (p.midi) && std::isfinite (p.level) && std::abs (p.time) < 2e6;
        }
    {   // voice type and quality change all the time, in the middle of notes and of the recording
        Setup w (rate, 128);
        w.notes = &map;
        w.record = true;
        w.automate = [&] (EngineParams& e, std::size_t i)
        {
            e.voice = voices[(i / 9000) % 5];
            e.quality = modes[(i / 14000) % 3];
        };
        const auto r = play (w, in);
        for (float x : r.out) { fine = fine && std::isfinite (x); loudest = std::max (loudest, static_cast<double> (std::abs (x))); }
        std::vector<double> off;
        for (const auto& p : r.sung) if (p.midi > 0 && p.time < 0.99) off.push_back (std::abs (p.midi - 55.1));
        limit ("recording while voice type and quality change: points", 190 - static_cast<double> (r.sung.size()), 0);
        limit ("recording while voice type and quality change: median error, semitones", median (off), 0.05);
    }
    check (fine, "random positions, NaN, infinite, negative, absurd: output and recording stay finite");
    limit ("largest sample meanwhile, input 0.5", loudest, 1.5);
}

void testRecording()
{
    std::printf ("Recording\n");
    const double limits[] = { 3.0, 3.0, 3.0, 3.0, 5.0 };    // ms; bass: one period is 14 ms
    const std::vector<double> rates = OVT_TEST_SANITIZED ? std::vector<double> { 48000 } : std::vector<double> { 44100, 48000, 96000, 192000 };
    double worst = 0, worstPitch = 0;
    bool   grid = true, complete = true;
    for (double rate : rates)
    {
        std::printf ("    %6.0f time of pitch steps, ms late:", rate);
        for (std::size_t v = 0; v < 5; ++v)
        {
            const double base = usualPitch[v] + 0.3;
            double sum = 0;
            int    steps = 0;
            for (double leap : { 2.0, -2.0, 1.0, 4.0 })
            {
                // steps at many places between two points of the grid
                const auto high = [=] (double t) { return static_cast<int> (std::floor (t / 0.1513)) % 2 == 1; };
                const auto in = sing (rate, 1.6, [&] (double t) { return base + (high (t) ? leap : 0.0); });
                Setup s (rate, 700, voices[v], modes[static_cast<std::size_t> (steps) % 3]);
                s.params.corrector.concertA = 432;
                s.record = true;
                const double away = 30.0;
                s.host = [=] (std::size_t i) { return away + static_cast<double> (i) / rate; };
                const auto sung = play (s, in).sung;
                std::vector<double> good;
                for (std::size_t i = 1; i < sung.size(); ++i)
                {
                    const auto &a = sung[i - 1], &b = sung[i];
                    grid = grid && std::abs (b.time / 0.005 - std::round (b.time / 0.005)) < 1e-6;
                    complete = complete && std::abs (b.time - a.time - 0.005) < 1e-9;
                    const double t = b.time - away;
                    if (t < 0.1 || a.midi < 0 || b.midi < 0) continue;
                    const double middle = base + 0.5 * leap;
                    if ((a.midi > middle) != (b.midi > middle))
                    {
                        const double truth = 0.1513 * std::round ((t - 0.0025) / 0.1513);
                        sum += 1000 * (t - 0.0025 - truth);
                        ++steps;
                    }
                    const double phase = std::fmod (t, 0.1513);
                    if (phase > 0.04 && phase < 0.12) good.push_back (100 * std::abs (b.midi - base - (high (t) ? leap : 0.0)));
                }
                worstPitch = std::max (worstPitch, median (good));
            }
            std::printf (" %s %+.1f (%d)", voiceNames[v], sum / steps, steps);
            worst = std::max (worst, std::abs (sum / steps) / limits[v]);
            complete = complete && steps >= 36;
        }
        std::printf ("\n");
    }
    limit ("mean time error of the steps, as a share of what is allowed (3 ms, bass 5 ms)", worst, 1.0);
    limit ("pitch, whatever Concert A is, cents", worstPitch, 3.0);
    check (grid, "all points on the grid of 5 ms");
    check (complete, "no point missing, none twice, every step seen");

    const double rate = 48000;
    {   // slow and fast movement
        double most = 0;
        for (std::size_t v = 0; v < 5; ++v)
        {
            const auto pitch = [&] (double t) { return usualPitch[v] + 0.5 * std::sin (2 * pi * 5.5 * t) + 2 * std::sin (2 * pi * 0.9 * t); };
            Setup s (rate, 256, voices[v]);
            s.record = true;
            const auto sung = play (s, sing (rate, 1.8, pitch)).sung;
            double best = 1e9, late = 0;
            for (double d = -0.008; d <= 0.008; d += 0.0002)
            {
                double error = 0;
                for (const auto& p : sung) if (p.time > 0.2 && p.midi > 0) error += std::pow (p.midi - pitch (p.time - d), 2);
                if (error < best) { best = error; late = d; }
            }
            most = std::max (most, 1000 * std::abs (late));
        }
        limit ("vibrato and slides: largest time error of a voice type, ms", most, 1.5);
    }
    {   // level
        auto in = sing (rate, 1.0, [] (double) { return 55.0; });
        for (std::size_t i = 24000; i < in.size(); ++i) in[i] *= 0.1f;
        Setup s (rate, 256);
        s.record = true;
        const auto sung = play (s, in).sung;
        double most = 0;
        for (const auto& p : sung)
        {
            float peak = 0;
            for (auto i = static_cast<std::ptrdiff_t> (std::ceil ((p.time - 0.0025) * rate - 1e-6)); i < static_cast<std::ptrdiff_t> (std::ceil ((p.time + 0.0025) * rate - 1e-6)); ++i)
                if (i >= 0 && i < static_cast<std::ptrdiff_t> (in.size())) peak = std::max (peak, std::abs (in[static_cast<std::size_t> (i)]));
            most = std::max (most, static_cast<double> (std::abs (peak - p.level)));
        }
        limit ("level: largest difference to the peak of the 5 ms", most, 1e-6);
        check (sung.size() > 185, "a second gives about 200 points (the last ones wait for the detector)");
    }
    {   // a loop, played twice, then stopped, recording switched off and on
        const auto in = sing (rate, 2.0, [] (double t) { return t < 1.0 ? 55.0 : 58.0; });
        Setup s (rate, 100);
        s.record = true;
        s.host = [&] (std::size_t i) { const double t = static_cast<double> (i) / rate; return t < 0.8 ? 10 + t : t < 1.6 ? 9.2 + t : stopped; };
        s.eachBlock = [&] (Engine& e, std::size_t i) { e.setRecording (i < 19200 || i >= 24000); };
        const auto sung = play (s, in).sung;
        int first = 0, second = 0, paused = 0;
        bool inside = true;
        for (const auto& p : sung)
        {
            inside = inside && p.time > 9.99 && p.time < 10.81;
            if (p.midi > 57) ++second; else ++first;
        }
        for (std::size_t i = 1; i < sung.size(); ++i) if (sung[i].time - sung[i - 1].time > 0.09) ++paused;
        check (inside, "loop and stop: only times that were played");
        check (second > 110 && second < 125 && first > 170 && first < 185, "both rounds of the loop are there");
        check (paused == 1, "nothing recorded while switched off");
    }
    {   // nobody reads
        auto engine = std::make_unique<Engine>();
        engine->prepare (rate, 480, 1);
        engine->setRecording (true);
        Buffer quiet (480);
        const float* i = quiet.data();
        float* o = quiet.data();
        for (int k = 0; k < 10000; ++k) engine->process (&i, &o, 1, 480, 0.01 * k);          // 100 s
        std::vector<SungPoint> points (30000);
        const int got = engine->popRecording (points.data(), 30000);
        bool inOrder = got > 0;
        for (int k = 1; k < got; ++k) inOrder = inOrder && std::abs (points[static_cast<std::size_t> (k)].time - points[static_cast<std::size_t> (k - 1)].time - 0.005) < 1e-9;
        check (got >= 12000 && inOrder, "room for a minute, the rest is dropped");
        for (int k = 0; k < 100; ++k) engine->process (&i, &o, 1, 480, 200 + 0.01 * k);
        const int more = engine->popRecording (points.data(), 30000);
        check (more > 180 && points[static_cast<std::size_t> (more - 1)].time > 200.9, "and it goes on after that");
    }
}

// Audio thread against a reader that is not in a hurry.
void testThreads()
{
    std::printf ("Threads\n");
    const double rate = 48000;
    const auto in = sing (rate, 1.0, phrase);
    auto engine = std::make_unique<Engine>();
    engine->prepare (rate, 256, 1);
    std::atomic<bool> done { false };
    std::thread audio ([&]
    {
        Buffer out (256);
        const NoteMap map { NoteList { makeNote (1, 0.2, 0.5, 57, 60), makeNote (2, 3, 3.4, 57, 60) } };
        EngineParams p;
        float* o = out.data();
        for (std::size_t n = 0; n < 1500; ++n)
        {
            const float* i = in.data() + (n * 256) % (in.size() - 256);
            const AudioSection section;
            engine->setParams (p);
            engine->setNotes (&map);
            engine->setRecording (true);
            engine->process (&i, &o, 1, 256, static_cast<double> (n) * 256 / rate);
        }
        done = true;
    });
    std::vector<SungPoint> points (100);
    int    count = 0;
    double last = -1;
    bool   inOrder = true;
    for (bool finished = false;;)
    {
        const int n = engine->popRecording (points.data(), 100);
        for (int i = 0; i < n; ++i) { inOrder = inOrder && points[static_cast<std::size_t> (i)].time > last; last = points[static_cast<std::size_t> (i)].time; }
        count += n;
        if (n == 0 && finished) break;
        finished = done;
        std::this_thread::yield();
    }
    audio.join();
    check (inOrder && count > 1590, "a reader on another thread gets everything in order");
}
} // namespace

int main (int argc, char** argv)
{
    const std::string only = argc > 1 ? argv[1] : "";
    const std::pair<const char*, void (*)()> tests[] = { { "silent", testSilent }, { "border", testBorders }, { "pitch", testPitch }, { "clicks", testClicks },
                                                         { "host", testHost }, { "record", testRecording }, { "threads", testThreads } };
    for (const auto& [name, run] : tests)
        if (only.empty() || only == name) run();

    check (audioAllocations == 0, "no allocation or release on the audio thread");
    std::printf ("%s: %d failure(s)\n", failures == 0 ? "PASS" : "FAIL", failures);
    return failures == 0 ? 0 : 1;
}
