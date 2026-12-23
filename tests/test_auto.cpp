// Tests for ovt::AutoSetup: synthetic singers with known facts, life cycle, real-time behaviour, rules. No framework, exit code 1 on failure.
// Real singing: bench/validate_auto.py, which uses the --measure and --styles modes of this program.
#include "../dsp/auto/AutoSetup.h"
#include "../dsp/auto/VoiceChoice.h"
#include "../dsp/pitch/PitchDetector.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <new>
#include <random>
#include <thread>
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
    std::printf ("  %-4s %-70s %10.3f   (%s)\n", ok ? "ok" : "FAIL", what, measured, limit);
}
void below (const char* what, double v, double limit)   { char b[64]; std::snprintf (b, sizeof b, "<= %g", limit); check (v <= limit, what, v, b); }
void above (const char* what, double v, double limit)   { char b[64]; std::snprintf (b, sizeof b, ">= %g", limit); check (v >= limit, what, v, b); }
void within (const char* what, double v, double lo, double hi) { char b[64]; std::snprintf (b, sizeof b, "%g .. %g", lo, hi); check (v >= lo && v <= hi, what, v, b); }
void section (const char* s)   { std::printf ("\n%s\n", s); }

constexpr double pi = 3.14159265358979323846;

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

struct Song
{
    std::vector<double> notes;               // midi; < 0 = rest
    double noteSec = 0.35, vibratoCents = 0, vibratoRate = 5.5, vibratoDelay = 0.15, breath = 0.01, offsetCents = 0, scatterCents = 8, seconds = 16;
    unsigned seed = 1;
};

// Glottal pulse train with jitter and shimmer, plus breath noise, through three formants; short gap between the notes, glides at note starts.
std::vector<float> sing (const Song& s, double rate)
{
    std::mt19937 g (s.seed); Normal n;
    std::vector<float> out (static_cast<size_t> (s.seconds * rate));
    struct Formant { double b0, a1, a2, y1 = 0, y2 = 0; } f[3];
    const double freq[3] { 650, 1150, 2700 }, width[3] { 90, 110, 160 }, gain[3] { 1.0, 0.6, 0.3 };
    for (int k = 0; k < 3; ++k)
    {
        const double r = std::exp (-pi * width[k] / rate);
        f[k] = { (1 - r) * gain[k], 2 * r * std::cos (2 * pi * freq[k] / rate), -r * r };
    }
    double phase = 0, pitch = 60, jitter = 0, smooth = 0, last = 0;
    size_t index = 0; long inNote = 0; double centre = -1, from = -1;
    const auto length = static_cast<long> (s.noteSec * rate), gap = static_cast<long> (0.04 * rate);
    for (auto& y : out)
    {
        if (inNote == 0)
        {
            const double note = s.notes[index++ % s.notes.size()];
            from = centre;
            centre = note < 0 ? -1 : note + 0.01 * s.offsetCents + 0.01 * s.scatterCents * n (g);
        }
        const double t = static_cast<double> (inNote) / rate;
        double source = 0;
        if (centre > 0)
        {
            const double glide = from > 0 ? (from - centre) * std::exp (-t / 0.02) : 0.0;
            const double env = std::clamp ((t - s.vibratoDelay) / 0.1, 0.0, 1.0);
            pitch = centre + glide + env * 0.01 * s.vibratoCents * std::sin (2 * pi * s.vibratoRate * (t - s.vibratoDelay));
            const double inc = 440 * std::exp2 ((pitch - 69) / 12) / rate * (1 + jitter);
            phase += inc;
            if (phase >= 1) { phase -= 1; jitter = 0.004 * n (g); }
            // Rosenberg-like flow, differentiated below
            const double flow = phase < 0.4 ? 0.5 - 0.5 * std::cos (pi * phase / 0.4) : phase < 0.56 ? std::cos (0.5 * pi * (phase - 0.4) / 0.16) : 0.0;
            const double level = inNote < length - gap ? 1.0 : 0.0;
            smooth += (level - smooth) * (1 - std::exp (-1 / (0.006 * rate)));
            source = smooth * ((flow - last) * rate / 3000.0 + s.breath * n (g) * std::sqrt (rate / 44100.0));
            last = flow;
        }
        double sum = 0;
        for (auto& q : f) { const double v = q.b0 * source + q.a1 * q.y1 + q.a2 * q.y2; q.y2 = q.y1; q.y1 = v; sum += v; }
        y = static_cast<float> (2.0 * sum);
        if (++inNote >= length) inNote = 0;
    }
    return out;
}

AutoResult listen (AutoSetup& a, const std::vector<float>& x, size_t block = 256, double* seconds = nullptr, double rate = 48000)
{
    a.start();
    size_t i = 0;
    for (; i < x.size() && a.listening(); i += block) a.process (x.data() + i, static_cast<int> (std::min (block, x.size() - i)));
    if (seconds) *seconds = static_cast<double> (i) / rate;
    return a.result();
}
AutoResult listen (const Song& s, double rate = 48000, double* seconds = nullptr)
{
    AutoSetup a; a.prepare (rate);
    return listen (a, sing (s, rate), 256, seconds, rate);
}

std::vector<double> melody (int key, bool minor, double base)       // tonic triad stressed
{
    const int majorSteps[] { 0, 4, 7, 5, 4, 2, 0, 9, 7, 11, 12, 7, 4, 5, 2, 0 }, minorSteps[] { 0, 3, 7, 5, 3, 2, 0, 8, 7, 10, 12, 7, 3, 5, 2, 0 };
    std::vector<double> r;
    for (int i = 0; i < 16; ++i) r.push_back (base + key + (minor ? minorSteps[i] : majorSteps[i]));
    return r;
}

//======================================================================================================================
void testFacts()
{
    section ("Synthetic singers: measured against true facts");
    struct Case { const char* name; double base; VoiceType type; };
    for (const Case& k : { Case { "bass 40..52", 40, VoiceType::lowMale }, { "baritone 45..57", 45, VoiceType::lowMale }, { "tenor 50..62", 50, VoiceType::altoTenor },
                           { "alto 54..66", 54, VoiceType::altoTenor }, { "soprano 60..72", 60, VoiceType::soprano }, { "high soprano 70..82", 70, VoiceType::soprano } })
    {
        Song s; s.notes = melody (0, false, k.base);
        double t = 0; const auto r = listen (s, 48000, &t);
        std::printf ("  -- %s: ready after %.1f s, range %.1f..%.1f, %.1f notes/s, key %d %s %.2f\n", k.name, t, r.voice.lowMidi, r.voice.highMidi, r.voice.notesPerSecond,
                     r.keyFromVoice.key, r.keyFromVoice.scale == Scale::major ? "major" : "minor", r.keyFromVoice.confidence);
        check (r.ready, "ready", r.ready, "1");
        below ("low end of the range, error [st]", std::abs (r.voice.lowMidi - k.base), 0.6);
        below ("high end of the range, error [st]", std::abs (r.voice.highMidi - k.base - 12), 1.3);
        check (r.voiceType == k.type, "voice type", static_cast<double> (static_cast<int> (r.voiceType)), "expected type");
        within ("notes per second of voice, true 3.2", r.voice.notesPerSecond, 2.6, 3.9);
        check (r.keyFromVoice.key == static_cast<int> (k.base) % 12 && r.keyFromVoice.scale == Scale::major, "key", r.keyFromVoice.key, "true key");
        above ("key confidence", r.keyFromVoice.confidence, 0.5);
        below ("no vibrato sung, reported [cent]", r.voice.vibratoCents, 0);
    }

    section ("Vibrato");
    for (double cents : { 30.0, 60.0, 90.0 })
        for (double hz : { 4.5, 5.5, 6.5 })
        {
            Song s; s.notes = melody (0, false, 55); s.noteSec = 1.1; s.vibratoCents = cents; s.vibratoRate = hz;
            const auto r = listen (s);
            char b[90]; std::snprintf (b, sizeof b, "+-%g cent at %g Hz: depth [cent]", cents, hz);
            within (b, r.voice.vibratoCents, cents * 0.8, cents * 1.1);
            within ("  rate [Hz]", r.voice.vibratoRateHz, hz - 0.3, hz + 0.3);
            within ("  notes per second of voice, true 0.94", r.voice.notesPerSecond, 0.8, 1.2);
        }

    section ("All 24 keys, notes +-8 cent, singer 0 / +20 cent off concert pitch");
    int right = 0, sure = 0;
    for (int k = 0; k < 24; ++k)
    {
        Song s; s.notes = melody (k % 12, k >= 12, 50); s.offsetCents = k % 2 ? 20 : 0; s.seed = static_cast<unsigned> (k + 1);
        const auto r = listen (s);
        right += r.keyFromVoice.key == (k + 2) % 12 && r.keyFromVoice.scale == (k >= 12 ? Scale::naturalMinor : Scale::major);
        sure  += r.keyFromVoice.confidence >= 0.5f;
    }
    above ("right keys of 24", right, 24);
    above ("confidence >= 0.5", sure, 24);
    int wronglySure = 0;
    for (unsigned seed = 1; seed <= 12; ++seed)
    {
        std::mt19937 g (seed); Song s; s.seed = seed;
        for (int i = 0; i < 60; ++i) s.notes.push_back (52 + static_cast<double> (g() % 13));
        wronglySure += listen (s).keyFromVoice.confidence >= 0.5f;
    }
    below ("random chromatic notes, 12 singers: confidence >= 0.5", wronglySure, 1);
    // Off-key singing is still recognised.
    for (double cents : { 20.0, 35.0 })
    {
        int known = 0, wrong = 0;
        const int takes = cents < 30 ? 24 : 48;
        for (unsigned seed = 1; seed <= static_cast<unsigned> (takes); ++seed)
        {
            Song s; s.seed = seed; s.scatterCents = cents; s.vibratoCents = 25; s.seconds = 20; s.notes = melody (0, seed % 2 == 0, 60);
            const auto x = sing (s, 48000);
            PitchDetector d; d.prepare (48000);
            KeyFinder finder;
            for (const float v : x)
                if (d.pushSample (v) && d.latest().voiced && d.latest().confidence > 0.5f)
                    finder.add (hzToMidi (d.latest().hz), static_cast<float> (d.hopSamples()) / 48000.0f);
            const auto e = finder.estimate();
            const bool sure2 = e.confidence >= 0.5f;
            known += sure2;
            wrong += sure2 && scaleMask (e.scale, e.key) != scaleMask (seed % 2 == 0 ? Scale::naturalMinor : Scale::major, 0);
        }
        char b[90]; std::snprintf (b, sizeof b, "C major / minor for 20 s, notes off by %g cent (sd): known in %d", cents, takes);
        above (b, known, cents < 30 ? takes : takes * 2 / 3);
        // What confidence 0.5 promises: right in at least 4 of 5 cases. (320 other takes: none wrong at 20 cent, 3 of 113 at 35 cent.)
        above ("  share of these with the right scale", 1.0 - static_cast<double> (wrong) / std::max (1, known), 0.8);
    }
    // KeyFinder hears the same voice through one detector and says the same: same notes in the scale, both sure or both not.
    int differ = 0, onlyOne = 0; double apart = 0;
    for (int k = 0; k < 24; ++k)
    {
        Song s; s.seed = static_cast<unsigned> (k + 1);
        if (k < 12) s.notes = melody (k, k % 2 == 1, 50);
        else { std::mt19937 g (s.seed); for (int i = 0; i < 60; ++i) s.notes.push_back (52 + static_cast<double> (g() % 13)); }
        const auto x = sing (s, 48000);
        double listened = 0;
        AutoSetup a; a.prepare (48000);
        const auto one = listen (a, x, 256, &listened).keyFromVoice;
        PitchDetector d; d.prepare (48000);
        KeyFinder finder;
        for (size_t i = 0; i < static_cast<size_t> (listened * 48000) && i < x.size(); ++i)
            if (d.pushSample (x[i]) && d.latest().voiced && d.latest().confidence > 0.5f)
                finder.add (hzToMidi (d.latest().hz), static_cast<float> (d.hopSamples()) / 48000.0f);
        const auto two = finder.estimate();
        const bool sure1 = one.confidence >= 0.5f, sure2 = two.confidence >= 0.5f;
        differ  += (sure1 || sure2) && scaleMask (one.scale, one.key) != scaleMask (two.scale, two.key);
        onlyOne += sure1 != sure2;
        apart = std::max (apart, std::abs (static_cast<double> (one.confidence) - static_cast<double> (two.confidence)));
    }
    below ("Auto and KeyFinder, 12 melodies + 12 random: different scale although sure", differ, 0);
    below ("  only one of them sure", onlyOne, 1);
    std::printf ("       largest difference of the confidence %.2f\n", apart);
    Song one; one.notes = { 57 };
    below ("a single note: key confidence", listen (one).keyFromVoice.confidence, 0.0);

    section ("Voice type from a single held note: the user's own stays");
    int outside = 0, replaced = 0, kept = 0, wrongPitch = 0;
    for (int note = 38; note <= 81; note += note < 60 ? 1 : 3)
        for (double vibrato : { 0.0, 40.0 })
        {
            Song s; s.notes = { static_cast<double> (note) }; s.noteSec = 3; s.scatterCents = 0; s.vibratoCents = vibrato;
            const auto r = AutoSetup::propose (listen (s), AutoStyle::modern, 0, Scale::chromatic);
            const double hz = 440 * std::exp2 ((note - 69) / 12.0);
            const auto holds = [hz] (VoiceType t) { return hz >= static_cast<double> (rangeFor (t).minHz) && hz <= static_cast<double> (rangeFor (t).maxHz); };
            wrongPitch += ! r.ready || std::abs (r.voice.lowMidi - static_cast<float> (note)) > 1;
            outside += ! holds (r.voiceType);
            for (VoiceType current : { VoiceType::soprano, VoiceType::altoTenor, VoiceType::lowMale, VoiceType::instrument, VoiceType::bassInstrument })
            {
                const auto t = chooseVoiceType (r, current);
                outside += ! holds (t);
                const bool clear = holds (current) && hz > 1.05 * static_cast<double> (rangeFor (current).minHz) && hz < 0.95 * static_cast<double> (rangeFor (current).maxHz);
                kept += clear && t == current; replaced += clear && t != current;
            }
        }
    below ("held notes from D2 to A5: octave or other pitch errors", wrongPitch, 0);
    below ("  type whose range does not contain the note", outside, 0);
    below ("  user's type replaced although it contains the note", replaced, 0);
    above ("  user's type kept", kept, 100);
    Song phrase; phrase.notes = melody (0, false, 60);
    const auto sung = AutoSetup::propose (listen (phrase), AutoStyle::modern, 0, Scale::chromatic);
    check (chooseVoiceType (sung, VoiceType::lowMale) == VoiceType::soprano, "a phrase over an octave does set the type", sung.voice.highMidi - sung.voice.lowMidi, "soprano");
    check (chooseVoiceType (AutoResult {}, VoiceType::lowMale) == VoiceType::lowMale, "nothing heard: the user's type stays", 0, "low male");

    section ("Breath, tempo, tuning");
    double lastBreath = -1; bool rising = true;
    for (double b : { 0.0, 0.1, 0.2, 0.4 })
    {
        Song s; s.notes = melody (0, false, 55); s.breath = b; s.seconds = 25;
        const auto r = listen (s);
        std::printf ("  -- breath noise %.2f: breathiness %.2f, tracking %.2f, ready %d\n", b, r.voice.breathiness, r.tracking, r.ready);
        rising = rising && r.voice.breathiness >= lastBreath; lastBreath = r.voice.breathiness;
    }
    check (rising && lastBreath > 0.3, "breathiness follows the noise, highest", lastBreath, "rising, > 0.3");
    for (double d : { 0.13, 0.2, 0.35, 0.8 })
    {
        Song s; s.notes = melody (0, false, 55); s.noteSec = d; s.seconds = 20;
        const auto r = listen (s);
        char b[90]; std::snprintf (b, sizeof b, "notes of %g s: measured / true notes per second of voice", d);
        // Voice per note: 40 ms pause, less the 19 ms in which the 6 ms decay of the generator falls by 28 dB, the level that counts as voice.
        within (b, r.voice.notesPerSecond * (d - 0.021), 0.8, 1.2);
    }
    Song flat; flat.notes = melody (0, false, 55); flat.offsetCents = -30; flat.scatterCents = 3;
    within ("singer 30 cent flat: drift [cent]", listen (flat).voice.driftCents, 25, 35);
}

void testRates()
{
    section ("Sample rates, block sizes, levels");
    Song s; s.notes = melody (2, true, 48); s.vibratoCents = 40; s.noteSec = 0.7;
    const auto ref = listen (s);
    for (double rate : { 44100.0, 88200.0, 96000.0, 192000.0 })
    {
        const auto r = listen (s, rate);
        char b[90]; std::snprintf (b, sizeof b, "%g Hz: range / vibrato difference to 48 kHz [st]", rate);
        below (b, std::abs (r.voice.lowMidi - ref.voice.lowMidi) + std::abs (r.voice.highMidi - ref.voice.highMidi) + 0.01 * std::abs (r.voice.vibratoCents - ref.voice.vibratoCents), 0.4);
        check (r.ready && r.voiceType == ref.voiceType && r.keyFromVoice.key == ref.keyFromVoice.key, "  same voice type and key", r.keyFromVoice.key, "same");
    }
    const auto x = sing (s, 48000);
    AutoSetup a; a.prepare (48000);
    const auto r1 = listen (a, x, 1), r2 = listen (a, x, 64), r3 = listen (a, x, 4096);
    below ("block 1 / 64 / 4096: difference of the facts", std::abs (r1.voice.lowMidi - r2.voice.lowMidi) + std::abs (r1.voice.lowMidi - r3.voice.lowMidi) + std::abs (r1.voice.vibratoCents - r3.voice.vibratoCents)
                                                          + std::abs (r1.voice.driftCents - r2.voice.driftCents) + std::abs (r1.retuneMs - r3.retuneMs), 0);
    for (double db : { -30.0, 6.0 })
    {
        auto y = x; for (auto& v : y) v *= static_cast<float> (std::pow (10.0, db / 20));
        const auto r = listen (a, y);
        char b[60]; std::snprintf (b, sizeof b, "level %+g dB: range difference [st]", db);
        below (b, r.ready ? std::abs (r.voice.lowMidi - r1.voice.lowMidi) + std::abs (r.voice.highMidi - r1.voice.highMidi) : 99.0, 0.3);
    }
    // Mains hum in the pauses
    Song p; p.notes = { 60, 62, 64, -1, -1, 65, 67, 64, -1, -1 };  p.seconds = 25;
    auto y = sing (p, 48000);
    for (size_t i = 0; i < y.size(); ++i) y[i] += static_cast<float> (0.002 * std::sin (2 * pi * 100 * static_cast<double> (i) / 48000) + 0.001 * std::sin (2 * pi * 50 * static_cast<double> (i) / 48000));
    const auto r = listen (a, y);
    above ("mains hum in the pauses: low end stays at the voice [midi]", r.voice.lowMidi, 59.0);
}

void testLifeCycle()
{
    section ("Life cycle");
    Song s; s.notes = melody (0, false, 55);
    const auto x = sing (s, 48000);
    AutoSetup a;
    check (! a.listening() && ! a.result().ready, "fresh object: idle, nothing ready", 0, "0");
    a.start(); a.process (x.data(), 512);
    check (a.listening() && ! a.result().ready, "process before prepare is harmless", 0, "0");
    a.cancel(); a.prepare (48000);
    a.process (x.data(), 48000);
    check (! a.listening() && a.result().progress == 0.0f, "not started: input ignored", a.result().progress, "0");

    a.start();
    check (a.listening(), "listening right after start", 1, "1");
    float last = 0; bool monotonic = true, early = false; size_t i = 0;
    for (; i < x.size() && a.listening(); i += 480)
    {
        a.process (x.data() + i, 480);
        const auto r = a.result();
        monotonic = monotonic && r.progress >= last; last = r.progress; early = early || (r.ready && a.listening());
    }
    check (monotonic && ! early && last == 1.0f && a.result().ready && ! a.listening(), "progress rises to 1, then ready and no longer listening", last, "1");
    within ("  ready after [s], fluent singing", static_cast<double> (i) / 48000, 6.5, 10.5);
    const auto before = a.result();
    a.process (x.data(), 48000);
    check (a.result().voice.lowMidi == before.voice.lowMidi && a.result().ready, "result stays when input goes on", 0, "same");
    a.prepare (96000); a.prepare (48000);
    check (a.result().ready && a.result().voice.lowMidi == before.voice.lowMidi, "result survives another prepare", 0, "same");

    a.start(); a.process (x.data(), 96000);
    const float half = a.result().progress;
    check (! a.result().ready && half > 0.1f && half < 0.4f, "second pass starts over; progress after 2 s", half, "0.1 .. 0.4");
    a.start(); a.process (x.data(), 480);
    below ("start while listening: begins again, progress", a.result().progress, 0.01);
    a.cancel(); a.process (x.data(), 48000);
    check (! a.listening() && ! a.result().ready && a.result().progress == 0.0f, "cancel: idle, nothing ready", 0, "0");

    std::vector<float> silence (48000 * 30, 0.0f), noise (48000 * 30);
    std::mt19937 g (1); Normal n; for (auto& v : noise) v = static_cast<float> (0.1 * n (g));
    a.start(); a.process (silence.data(), static_cast<int> (silence.size()));
    check (a.listening() && a.result().progress == 0.0f, "30 s silence: progress", a.result().progress, "0, still listening");
    a.process (noise.data(), static_cast<int> (noise.size()));
    below ("30 s white noise: progress", a.result().progress, 0.03);
    const auto rest = [&] { for (size_t k = 0; k < x.size() && a.listening(); k += 480) a.process (x.data() + k, 480); };
    rest();
    check (a.result().ready && std::abs (a.result().voice.lowMidi - before.voice.lowMidi) < 0.5f, "then singing: measured normally", a.result().voice.lowMidi, "as before");

    auto bad = x;
    for (size_t k = 0; k < bad.size(); k += 997) bad[k] = k % 3 == 0 ? std::numeric_limits<float>::quiet_NaN() : k % 3 == 1 ? std::numeric_limits<float>::infinity() : -1e30f;
    a.start(); for (size_t k = 0; k < bad.size() && a.listening(); k += 480) a.process (bad.data() + k, 480);
    const auto r = a.result();
    check (std::isfinite (r.progress) && std::isfinite (r.voice.lowMidi) && std::isfinite (r.confidence), "NaN and Inf in the input: results finite", r.progress, "finite");

    // Very sparse singing never ends in an overflow
    a.start();
    for (int k = 0; k < 400 && a.listening(); ++k) { a.process (x.data() + 4800, 4800); a.process (silence.data(), 24000); }
    check (std::isfinite (a.result().progress), "short words with long pauses: progress", a.result().progress, "finite");
}

void testRealTime()
{
    section ("Real-time behaviour");
    Song s; s.notes = melody (0, false, 50);
    const auto x = sing (s, 48000);
    AutoSetup a; a.prepare (48000);
    using clock = std::chrono::steady_clock;
    const auto us = [] (clock::duration d) { return std::chrono::duration<double, std::micro> (d).count(); };
    long before = 0;
    auto t0 = clock::now();
    for (int k = 0; k < 100; ++k) for (size_t i = 0; i + 480 <= 48000; i += 480) a.process (x.data() + i, 480);
    below ("idle: cost per second of audio [us]", us (clock::now() - t0) / 100, 20);
    std::vector<double> costs; costs.reserve (10000);
    before = allocations.load();
    a.start();
    double sum = 0; int blocks = 0;
    for (size_t i = 0; i + 480 <= x.size() && a.listening(); i += 480)
    {
        t0 = clock::now(); a.process (x.data() + i, 480); const double d = us (clock::now() - t0);
        costs.push_back (d); sum += d; ++blocks;
    }
    std::sort (costs.begin(), costs.end());
    std::printf ("       listening: %.1f %% of one core on average, 10 ms block: median %.0f us, 99th percentile %.0f us\n", sum / blocks / 100, costs[costs.size() / 2], costs[costs.size() * 99 / 100]);
    t0 = clock::now(); const auto r = a.result();
    std::printf ("       result(): %.2f ms the first time", us (clock::now() - t0) / 1000);
    t0 = clock::now(); a.result();
    std::printf (", %.2f us afterwards\n", us (clock::now() - t0));
    below ("heap allocations in start, process, result", static_cast<double> (allocations.load() - before), 0);
    check (r.ready, "ready", r.ready, "1");

    std::atomic<bool> stop { false }; std::atomic<int> bad { 0 }, seen { 0 };
    std::thread ui ([&] { while (! stop) { const auto q = a.result(); if (q.ready) { ++seen; if (! (q.voice.lowMidi > 45 && q.voice.lowMidi < 53)) ++bad; } a.listening(); } });
    std::thread other ([&] { while (! stop) { const auto q = a.result(); if (q.ready && ! (q.voice.highMidi > 55 && q.voice.highMidi < 65)) ++bad; } });
    std::thread starter ([&] { for (int k = 0; k < 6; ++k) { a.start(); std::this_thread::sleep_for (std::chrono::milliseconds (150 + 60 * k)); if (k == 2) a.cancel(); } });
    for (int k = 0; k < 5; ++k) for (size_t i = 0; i + 480 <= x.size(); i += 480) a.process (x.data() + i, 480);
    starter.join(); stop = true; ui.join(); other.join();
    below ("start / cancel / result from other threads: inconsistent results", bad, 0);
    std::printf ("       (%d complete results seen meanwhile)\n", seen.load());
}

void testProposals()
{
    section ("Rules");
    const auto facts = [] (double low, double high, double vib, double drift, double nps, double breath)
    {
        AutoResult r; r.ready = true; r.voice = { static_cast<float> (low), static_cast<float> (high), vib > 0 ? 5.5f : 0.0f, static_cast<float> (vib), static_cast<float> (drift), static_cast<float> (nps), static_cast<float> (breath), 7.0f };
        return r;
    };
    const auto natural = [&] (const AutoResult& r) { return AutoSetup::propose (r, AutoStyle::natural, 0, Scale::major); };
    const auto base = facts (50, 62, 20, 20, 3, 0.1);
    above ("wide vibrato -> more humanize in Natural, difference", natural (facts (50, 62, 80, 20, 3, 0.1)).humanize - natural (base).humanize, 0.2);
    above ("fast passages -> faster retune in Natural, difference [ms]", natural (facts (50, 62, 20, 20, 1.5, 0.1)).retuneMs - natural (facts (50, 62, 20, 20, 6, 0.1)).retuneMs, 20);
    above ("breath -> relaxed tracking, difference", natural (facts (50, 62, 20, 20, 3, 0.9)).tracking - natural (base).tracking, 0.15);
    above ("sung in tune -> bends pass, flex difference", natural (facts (50, 62, 20, 10, 3, 0.1)).flexTune - natural (facts (50, 62, 20, 30, 3, 0.1)).flexTune, 0.1);
    above ("rap (many notes per second) -> only what is held is caught, flex", natural (facts (50, 62, 20, 30, 5.6, 0.1)).flexTune, 0.2);
    below ("  but four notes per second are still singing, flex", natural (facts (50, 62, 20, 30, 4, 0.1)).flexTune, 0.001);
    int bad = 0;
    std::mt19937 g (5);
    const auto any = [&] (double lo, double hi) { const float odd[] { std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity(), -std::numeric_limits<float>::infinity(), -1e9f, 1e30f };
                                                  return g() % 8 == 0 ? odd[g() % 5] : static_cast<float> (lo + (hi - lo) * uniform (g)); };
    for (int i = 0; i < 200000; ++i)
    {
        AutoResult r; r.voice = { any (30, 90), any (30, 90), any (0, 9), any (0, 150), any (0, 60), any (0, 12), any (0, 1), any (0, 20) };
        const auto style = static_cast<AutoStyle> (static_cast<int> (g() % 5) - 1);
        const auto p = AutoSetup::propose (r, style, static_cast<int> (g() % 40) - 20, static_cast<Scale> (static_cast<int> (g() % 18) - 1));
        const auto in = [] (float v, float lo, float hi) { return v >= lo && v <= hi; };
        bad += ! (in (p.retuneMs, 0, 400) && in (p.transitionMs, 0, 400) && in (p.humanize, 0, 1) && in (p.flexTune, 0, 1) && in (p.amount, 0, 1) && in (p.naturalVibrato, -1, 1) && in (p.tracking, 0, 1));
        bad += p.voiceType != VoiceType::soprano && p.voiceType != VoiceType::altoTenor && p.voiceType != VoiceType::lowMale;
        if (style == AutoStyle::hard) bad += p.retuneMs != 0.0f || p.transitionMs != 0.0f || p.humanize != 0.0f || p.flexTune != 0.0f || p.amount != 1.0f;
        if (style == AutoStyle::modern) bad += p.retuneMs < 1.0f || p.retuneMs > 6.0f || p.transitionMs < 60.0f || p.transitionMs > 100.0f;
        if (style == AutoStyle::natural) bad += p.retuneMs < 25.0f;
    }
    below ("200000 random or broken measurements: proposals out of range, Hard not retune 0", bad, 0);
    const auto again = AutoSetup::propose (natural (base), AutoStyle::hard, 0, Scale::major), direct = AutoSetup::propose (base, AutoStyle::hard, 0, Scale::major);
    check (again.retuneMs == direct.retuneMs && again.tracking == direct.tracking && again.voice.vibratoCents == base.voice.vibratoCents, "switching the style keeps the facts and gives the same as a direct choice", again.retuneMs, "0");
}

//======================================================================================================================
// --measure <sampleRate> <excerptSeconds> <stepSeconds> < mono.f32 : one line of facts per excerpt (0 seconds = until ready)
int measure (double rate, double excerpt, double step)
{
    std::vector<float> x, buf (65536);
    for (size_t n; (n = std::fread (buf.data(), 4, buf.size(), stdin)) > 0;) x.insert (x.end(), buf.begin(), buf.begin() + static_cast<long> (n));
    AutoSetup a; a.prepare (rate);
    const auto len = excerpt > 0 ? static_cast<size_t> (excerpt * rate) : x.size();
    for (size_t from = 0; from == 0 || from + len <= x.size(); from += static_cast<size_t> (step * rate))
    {
        a.start();
        size_t i = 0;
        for (; i < x.size() - from && a.listening(); i += 256) a.process (x.data() + from + i, static_cast<int> (std::min<size_t> (256, x.size() - from - i)));
        const auto r = a.result();
        std::printf ("%.2f %.2f %d %.3f %.2f %.2f %.2f %.1f %.1f %.2f %.3f %.2f %d %d %.3f %.3f %d %.2f %.1f %.2f %.2f\n", static_cast<double> (from) / rate, static_cast<double> (i) / rate, r.ready, r.progress, r.voice.lowMidi, r.voice.highMidi,
                     r.voice.vibratoRateHz, r.voice.vibratoCents, r.voice.driftCents, r.voice.notesPerSecond, r.voice.breathiness, r.voice.secondsVoiced, r.keyFromVoice.key, static_cast<int> (r.keyFromVoice.scale),
                     r.keyFromVoice.confidence, r.confidence, static_cast<int> (r.voiceType), r.tracking, r.retuneMs, r.humanize, r.flexTune);
        if (excerpt <= 0) break;
    }
    return 0;
}
// --styles <sampleRate> < mono.f32 : Auto, then the whole signal through detector and corrector with the proposal of every style.
int styles (double rate)
{
    std::vector<float> x, buf (65536);
    for (size_t n; (n = std::fread (buf.data(), 4, buf.size(), stdin)) > 0;) x.insert (x.end(), buf.begin(), buf.begin() + static_cast<long> (n));
    AutoSetup a; a.prepare (rate); a.start();
    for (size_t i = 0; i < x.size() && a.listening(); i += 256) a.process (x.data() + i, static_cast<int> (std::min<size_t> (256, x.size() - i)));
    const auto heard = a.result();
    if (! heard.ready) return 0;
    const bool known = heard.keyFromVoice.confidence >= 0.5f;
    for (int st = 0; st < 3; ++st)
    {
        const auto r = AutoSetup::propose (heard, static_cast<AutoStyle> (st), heard.keyFromVoice.key, known ? heard.keyFromVoice.scale : Scale::chromatic);
        PitchDetector d; d.prepare (rate); d.setVoiceType (r.voiceType); d.setTracking (r.tracking);
        PitchCorrector c; c.prepare (rate);
        CorrectorParams p; p.key = heard.keyFromVoice.key; p.scale = known ? heard.keyFromVoice.scale : Scale::chromatic;
        p.retuneMs = r.retuneMs; p.transitionMs = r.transitionMs; p.humanize = r.humanize; p.flexTune = r.flexTune; p.amount = r.amount; p.naturalVibrato = r.naturalVibrato; c.setParams (p);
        std::vector<double> before, after; double moveIn = 0, moveOut = 0; int notes = 0;
        std::vector<CorrectorOutput> seg;
        const auto close = [&]
        {
            const auto skip = static_cast<size_t> (0.05 * rate / d.hopSamples());
            if (seg.size() > 3 * skip)
            {
                double in = 0, out = 0, vi = 0, vo = 0; const auto n = static_cast<double> (seg.size() - skip);
                for (size_t i = skip; i < seg.size(); ++i) { in += seg[i].detectedMidi / n; out += seg[i].outputMidi / n; }
                for (size_t i = skip; i < seg.size(); ++i) { vi += std::pow (seg[i].detectedMidi - in, 2); vo += std::pow (seg[i].outputMidi - out, 2); }
                before.push_back (std::abs (in - seg[0].targetMidi)); after.push_back (std::abs (out - seg[0].targetMidi)); moveIn += vi; moveOut += vo; ++notes;
            }
            seg.clear();
        };
        for (float v : x) if (d.pushSample (v))
        {
            const auto o = c.process (d.latest(), d.hopSamples());
            if (! seg.empty() && (o.detectedMidi < 0 || o.targetMidi != seg.back().targetMidi)) close();
            if (o.detectedMidi > 0) seg.push_back (o);
        }
        close();
        std::sort (before.begin(), before.end()); std::sort (after.begin(), after.end());
        std::printf ("%d %d %.1f %.1f %.1f %.1f %.2f %.1f %.2f %.2f %.2f\n", st, notes, 100 * before[before.size() / 2], 100 * after[after.size() / 2], 100 * before[before.size() * 9 / 10], 100 * after[after.size() * 9 / 10],
                     std::sqrt (moveOut / moveIn), r.retuneMs, r.humanize, r.flexTune, r.amount);
    }
    return 0;
}
} // namespace

int main (int argc, char** argv)
{
    if (argc == 5 && std::strcmp (argv[1], "--measure") == 0) return measure (std::atof (argv[2]), std::atof (argv[3]), std::atof (argv[4]));
    if (argc == 3 && std::strcmp (argv[1], "--styles") == 0) return styles (std::atof (argv[2]));
    testFacts();
    testRates();
    testLifeCycle();
    testRealTime();
    testProposals();
    std::printf ("\n%d checks, %d failed\n", checks, failures);
    return failures ? 1 : 0;
}
