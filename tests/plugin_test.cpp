// Tests of the plugin shell with the real engine behind it. Built once per variant (see the root CMakeLists.txt).
// Usage: plugin_test [name of a single test]. Exit code 0 = everything passed.
#include "../plugin/processor/Processor.h"
#include "../plugin/processor/Parameters.h"
#include "../plugin/processor/Presets.h"
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <new>
#include <random>
#include <set>
#include <thread>

#if JUCE_LINUX || JUCE_BSD
namespace juce::detail { extern bool dispatchNextMessageOnSystemQueue (bool returnIfNoPendingMessages); }   // what the VST3 wrapper's thread calls
#endif

//==================================================================================================
// Allocation counter. Armed only on the "audio" thread and only while processing.
namespace
{
thread_local bool armed = false;
thread_local int  allocations = 0;
inline void countAllocation() noexcept   { if (armed) ++allocations; }

struct Armed
{
    Armed()  { armed = true; }
    ~Armed() { armed = false; }
};
}

#if defined (__GLIBC__) && ! defined (__SANITIZE_ADDRESS__) && ! defined (__SANITIZE_THREAD__)
// Catches everything: operator new, juce::HeapBlock, free.
extern "C"
{
    void* __libc_malloc (size_t);
    void* __libc_calloc (size_t, size_t);
    void* __libc_realloc (void*, size_t);
    void  __libc_free (void*);
    void* malloc (size_t n)            { countAllocation(); return __libc_malloc (n); }
    void* calloc (size_t n, size_t s)  { countAllocation(); return __libc_calloc (n, s); }
    void* realloc (void* p, size_t n)  { countAllocation(); return __libc_realloc (p, n); }
    void  free (void* p)               { if (p != nullptr) countAllocation(); __libc_free (p); }
}
constexpr bool countsMalloc = true;
#else
void* operator new (size_t n)                  { countAllocation(); if (auto* p = std::malloc (n)) return p; throw std::bad_alloc(); }
void* operator new (size_t n, const std::nothrow_t&) noexcept   { countAllocation(); return std::malloc (n); }   // the sanitizers bring one of their own
void  operator delete (void* p) noexcept          { if (p != nullptr) countAllocation(); std::free (p); }
void  operator delete (void* p, size_t) noexcept  { if (p != nullptr) countAllocation(); std::free (p); }
constexpr bool countsMalloc = false;
#endif

//==================================================================================================
namespace
{
using Buffer = juce::AudioBuffer<float>;
namespace P = ovt::param;

int failures = 0;

#define CHECK(condition, ...) \
    do { if (! (condition)) { ++failures; std::printf ("  FAIL %s:%d  %s  ", "plugin_test.cpp", __LINE__, #condition); \
         std::printf (__VA_ARGS__); std::printf ("\n"); } } while (false)

// Voice-like: glottal pulses with vibrato and jitter through three formants, breath noise, a rest at the end of each phrase.
std::vector<float> makeVoice (double sr, double seconds, double f0 = 196.0, unsigned seed = 1)
{
    std::mt19937 rng (seed);
    std::normal_distribution<double> gauss;
    struct Resonator { double a1, a2, g, y1 = 0, y2 = 0; };
    std::array<Resonator, 3> formants;
    const double fc[] { 650, 1100, 2700 }, bw[] { 80, 100, 160 }, level[] { 1.0, 0.6, 0.25 };

    for (size_t i = 0; i < 3; ++i)
    {
        const double r = std::exp (-juce::MathConstants<double>::pi * bw[i] / sr);
        const double c = std::cos (juce::MathConstants<double>::twoPi * fc[i] / sr);
        formants[i] = { 2 * r * c, -r * r, level[i] * (1 - r) * 4.0 };
    }

    std::vector<float> out ((size_t) (sr * seconds));
    double phase = 0, jitter = 0, last = 0;

    for (size_t n = 0; n < out.size(); ++n)
    {
        const double t = (double) n / sr;
        const double cents = 40.0 * std::sin (juce::MathConstants<double>::twoPi * 5.3 * t) + 35.0 * std::sin (1.7 * t) + jitter;
        phase += f0 * std::exp2 (cents / 1200.0) / sr;

        if (phase >= 1.0) { phase -= 1.0; jitter = 4.0 * gauss (rng); }

        const double open = phase < 0.6 ? std::sin (juce::MathConstants<double>::pi * phase / 0.6) : 0.0;
        const double glottal = open * open;
        const double gate = std::fmod (t, 1.0) < 0.85 ? 1.0 : 0.0;
        const double x = (glottal - last) * 12.0 * (48000.0 / sr > 1 ? 1 : sr / 48000.0) * gate + 0.01 * gauss (rng);
        last = glottal;

        double y = 0;
        for (auto& f : formants)
        {
            const double v = f.g * x + f.a1 * f.y1 + f.a2 * f.y2;
            f.y2 = f.y1; f.y1 = v;
            y += v;
        }

        out[n] = (float) y;
    }

    float peak = 1.0e-9f;
    for (auto v : out) peak = std::max (peak, std::abs (v));
    for (auto& v : out) v *= 0.5f / peak;
    return out;
}

bool setLayout (ovt::Processor& p, int in, int out)
{
    juce::AudioProcessor::BusesLayout l;
    l.inputBuses.add (juce::AudioChannelSet::canonicalChannelSet (in));
    l.outputBuses.add (juce::AudioChannelSet::canonicalChannelSet (out));
    return p.setBusesLayout (l);
}

void prepare (ovt::Processor& p, double sr, int block, int in = 2, int out = 2)
{
    const bool ok = setLayout (p, in, out);
    CHECK (ok, "%d -> %d", in, out);
    p.setRateAndBufferSizeDetails (sr, block);
    p.prepareToPlay (sr, block);
}

struct Rendered
{
    std::vector<float> left, right;
    int allocations = 0;
    double seconds = 0;
};

// Every channel gets the same signal; `nextBlock` picks the block sizes, `before` runs ahead of each block.
Rendered render (ovt::Processor& p, const std::vector<float>& in, const std::function<int()>& nextBlock,
                 const juce::MidiBuffer& midi = {}, const std::function<void (int)>& before = {}, bool bypassed = false)
{
    const int numIn = p.getTotalNumInputChannels(), channels = juce::jmax (numIn, p.getTotalNumOutputChannels());
    Rendered r;
    r.left.resize (in.size());
    r.right.resize (in.size());
    Buffer storage (channels, 65536);
    juce::MidiBuffer blockMidi;
    blockMidi.ensureSize (4096);

    for (int pos = 0; pos < (int) in.size();)
    {
        if (before) before (pos);
        const int n = juce::jmin (nextBlock(), (int) in.size() - pos);
        Buffer block (storage.getArrayOfWritePointers(), channels, n);

        for (int c = 0; c < channels; ++c)
            for (int i = 0; i < n; ++i)
                block.setSample (c, i, c < numIn ? in[(size_t) (pos + i)] : 123.0f);   // garbage in unused outputs is legal

        blockMidi.clear();
        blockMidi.addEvents (midi, pos, n, -pos);

        const auto t0 = std::chrono::steady_clock::now();
        {
            allocations = 0;
            const Armed a;
            if (bypassed) p.processBlockBypassed (block, blockMidi);
            else          p.processBlock (block, blockMidi);
        }
        r.seconds += std::chrono::duration<double> (std::chrono::steady_clock::now() - t0).count();
        r.allocations += allocations;

        for (int i = 0; i < n; ++i)
        {
            r.left[(size_t) (pos + i)]  = block.getSample (0, i);
            r.right[(size_t) (pos + i)] = block.getSample (channels > 1 ? 1 : 0, i);
        }

        pos += n;
    }

    return r;
}

std::function<int()> fixed (int n)   { return [n] { return n; }; }

float peakOf (const std::vector<float>& v)
{
    float peak = 0;
    for (auto x : v)
    {
        if (! std::isfinite (x)) return std::numeric_limits<float>::infinity();
        peak = std::max (peak, std::abs (x));
    }
    return peak;
}

// Residual of out[n] - in[n - lag] in dB relative to the input, over [from, to).
double nullDepth (const std::vector<float>& in, const std::vector<float>& out, int lag, size_t from, size_t to)
{
    double e = 0, s = 1.0e-30;
    for (size_t n = std::max (from, (size_t) lag); n < to; ++n)
    {
        const double d = (double) out[n] - in[n - (size_t) lag];
        e += d * d;
        s += (double) in[n - (size_t) lag] * in[n - (size_t) lag];
    }
    return 10.0 * std::log10 (e / s + 1.0e-30);
}

// Lag of the highest normalised correlation.
int measureLag (const std::vector<float>& in, const std::vector<float>& out, int maxLag, size_t from, size_t to)
{
    double best = -2;
    int bestLag = -1;
    for (int lag = 0; lag <= maxLag; ++lag)
    {
        double xy = 0, xx = 1.0e-30, yy = 1.0e-30;
        for (size_t n = std::max (from, (size_t) lag); n < to; ++n)
        {
            const double x = in[n - (size_t) lag], y = out[n];
            xy += x * y; xx += x * x; yy += y * y;
        }
        if (const double c = xy / std::sqrt (xx * yy); c > best) { best = c; bestLag = lag; }
    }
    return bestLag;
}

void randomise (ovt::Processor& p, std::mt19937& rng)
{
    std::uniform_real_distribution<float> u (0.0f, 1.0f);
    for (auto* q : p.getParameters())
        q->setValueNotifyingHost (u (rng));
}

std::vector<float> values (const ovt::Processor& p)
{
    std::vector<float> v;
    for (int i = 0; i < P::count; ++i)
        v.push_back (p.parameter (P::idOf (i)));
    return v;
}

// Until every timer with a period of up to 120 ms has fired. A single look after 120 ms is not enough: without a message loop JUCE's
// timer thread waits up to 300 ms for an answer whenever any timer is due, and the others do not advance meanwhile.
void pumpTimers()
{
    struct Probe final : juce::Timer
    {
        void timerCallback() override { stopTimer(); }
    } probe;
    probe.startTimer (120);

    for (int i = 0; i < 2000 && probe.isTimerRunning(); ++i)
    {
        std::this_thread::sleep_for (std::chrono::milliseconds (5));
        juce::Timer::callPendingTimersSynchronously();
    }

    CHECK (! probe.isTimerRunning(), "the timers stand still");
}

//==================================================================================================
void testParameters()
{
    ovt::Processor p;
    CHECK (p.getParameters().size() == P::count, "%d", p.getParameters().size());
    CHECK (p.acceptsMidi() == ovt::Processor::isMidiVariant, "midi");
    CHECK (! p.producesMidi() && ! p.isMidiEffect(), "midi");

    struct Expected { int index; const char* id; float lo, hi, def; const char* unit; };
    const Expected table[] {
        { P::voice, "voice", 0, 4, 1, "" },            { P::quality, "quality", 0, 2, 1, "" },       { P::key, "key", 0, 11, 0, "" },
        { P::scale, "scale", 0, 14, 4, "" },           { P::note0, "note0", 0, 1, 1, "" },           { P::note0 + 11, "note11", 0, 1, 1, "" },
        { P::retune, "retune", 0, 400, 20, "ms" },     { P::humanize, "humanize", 0, 100, 0, "%" },  { P::transition, "transition", 0, 400, 0, "ms" }, { P::flex, "flex", 0, 100, 0, "%" },
        { P::amount, "amount", 0, 100, 100, "%" },     { P::tracking, "tracking", 0, 100, 50, "%" }, { P::natVibrato, "natvibrato", -100, 100, 0, "%" },
        { P::transpose, "transpose", -24, 24, 0, "st" }, { P::detune, "detune", -100, 100, 0, "ct" }, { P::concertA, "concerta", 415, 466, 440, "Hz" },
        { P::formant, "formant", 0, 1, 1, "" },        { P::throat, "throat", -12, 12, 0, "st" },    { P::vibShape, "vibshape", 0, 3, 0, "" },
        { P::vibRate, "vibrate", 0.1f, 10, 5.5f, "Hz" }, { P::vibDepth, "vibdepth", 0, 200, 30, "ct" }, { P::vibOnset, "vibonset", 0, 2000, 300, "ms" },
        { P::midiMode, "midimode", 0, 1, ovt::Processor::isMidiVariant ? 1.0f : 0.0f, "" },      { P::keyLink, "keylink", 0, 1, 1, "" },
        { P::mix, "mix", 0, 100, 100, "%" },          { P::gain, "gain", -24, 12, 0, "dB" },
        { P::bypass, "bypass", 0, 1, 0, "" } };

    for (auto& e : table)
    {
        CHECK (P::idOf (e.index) == e.id, "%s", e.id);
        auto* q = p.apvts.getParameter (e.id);
        CHECK (q != nullptr, "%s", e.id);
        if (q == nullptr) continue;
        const auto range = q->getNormalisableRange();
        CHECK (juce::exactlyEqual (range.start, e.lo) && juce::exactlyEqual (range.end, e.hi), "%s", e.id);
        CHECK (std::abs (p.parameter (e.id) - e.def) < 1.0e-4f, "%s default %g", e.id, (double) p.parameter (e.id));
        CHECK (q->getLabel() == e.unit, "%s unit", e.id);
    }

    std::set<int> hashes;                                    // the AU parameter ID is this hash
    for (int i = 0; i < P::count; ++i)
        hashes.insert (P::idOf (i).hashCode());
    CHECK (hashes.size() == (size_t) P::count, "colliding AU parameter IDs");

    juce::StringArray names;
    std::mt19937 rng (3);
    std::uniform_real_distribution<float> u (0.0f, 1.0f);
    double worst = 0;

    for (int i = 0; i < P::count; ++i)
    {
        auto* q = dynamic_cast<juce::RangedAudioParameter*> (p.getParameters()[i]);
        CHECK (q != nullptr && q->paramID == P::idOf (i) && q->getVersionHint() == 1, "order at %d", i);
        const auto name = q->getName (128);
        CHECK (name.length() <= 16 && ! names.contains (name), "%s", name.toRawUTF8());
        names.add (name);

        for (int k = 0; k < 200; ++k)                       // value -> text -> value, with and without unit
        {
            const auto v = q->convertTo0to1 (q->convertFrom0to1 (k == 0 ? 0.0f : k == 1 ? 1.0f : u (rng)));
            const auto text = q->getText (v, 64);
            const auto range = q->getNormalisableRange();
            const auto a = q->convertFrom0to1 (v), b = q->convertFrom0to1 (q->getValueForText (text + (q->getLabel().isEmpty() ? "" : " " + q->getLabel())));
            const double error = std::abs (a - b) / (range.end - range.start);
            worst = std::max (worst, error);
            CHECK (error <= 0.0011, "%s: %g -> \"%s\" -> %g", name.toRawUTF8(), (double) a, text.toRawUTF8(), (double) b);
        }
    }

    // Exactly the nearest float to the decimal number, on every processor: neutral settings have to be neutral.
    for (auto [name, v] : { std::pair { "gain", 0.0f }, std::pair { "gain", -3.3f }, std::pair { "throat", 0.0f }, std::pair { "throat", 1.23f },
                            std::pair { "detune", 0.0f }, std::pair { "natvibrato", 0.0f }, std::pair { "concerta", 440.0f }, std::pair { "concerta", 442.3f },
                            std::pair { "retune", 20.0f }, std::pair { "retune", 0.1f }, std::pair { "vibrate", 5.5f }, std::pair { "vibonset", 300.0f } })
    {
        p.setParameter (name, juce::exactlyEqual (v, 0.0f) ? 7.0f : v * 0.9f);
        p.setParameter (name, v);
        CHECK (juce::exactlyEqual (p.parameter (name), v), "%s: %.9g, wanted %.9g", name, (double) p.parameter (name), (double) v);
    }

    auto* r = p.apvts.getParameter ("retune");
    CHECK (std::abs (r->convertFrom0to1 (r->getValueForText ("12,5 ms")) - 12.5f) < 1.0e-3f, "decimal comma");
    CHECK (p.apvts.getParameter ("transpose")->getCurrentValueAsText() == "0", "transpose text");
    CHECK (! p.apvts.getParameter ("voice")->isAutomatable() && ! p.apvts.getParameter ("quality")->isAutomatable(), "latency parameters");
    CHECK (! p.apvts.getParameter ("keylink")->isAutomatable(), "keylink");
    CHECK (p.getBypassParameter() == p.apvts.getParameter ("bypass"), "bypass");
    std::printf ("  %d parameters, worst text round trip %.4f %% of the range\n", (int) P::count, worst * 100);
}

void testLayouts()
{
    ovt::Processor p;
    CHECK (setLayout (p, 1, 1) && setLayout (p, 2, 2) && setLayout (p, 1, 2), "supported");
    CHECK (! setLayout (p, 2, 1) && ! setLayout (p, 6, 6) && ! setLayout (p, 0, 2) && ! setLayout (p, 2, 6), "unsupported");

    // The MIDI variant only shifts towards a held note.
    juce::MidiBuffer note;
    note.addEvent (juce::MidiMessage::noteOn (1, 57, (juce::uint8) 100), 0);
    const auto voice = makeVoice (48000, 0.6);
    std::vector<float> mono;

    for (auto [in, out] : { std::pair { 1, 1 }, std::pair { 2, 2 }, std::pair { 1, 2 } })
    {
        prepare (p, 48000, 256, in, out);
        const auto r = render (p, voice, fixed (256), note);
        const auto peak = peakOf (r.left);
        const auto untouched = nullDepth (voice, r.left, p.getLatencySamples(), 9600, voice.size());
        CHECK (untouched > -20.0, "%d -> %d: nothing was shifted, difference from the input %.1f dB", in, out, untouched);
        CHECK (peak > 0.05f && peak < 2.0f, "%d -> %d peak %g", in, out, (double) peak);
        // Equal up to float rounding: a shifter may process both channels in one complex transform.
        float apart = 0;
        for (size_t i = 0; i < r.left.size(); ++i) apart = std::max (apart, std::abs (r.left[i] - r.right[i]));
        const auto apartDb = 20.0 * std::log10 ((double) apart / (double) peak + 1.0e-30);
        CHECK (apartDb < -120.0, "%d -> %d: channels differ by %.1f dB for identical input", in, out, apartDb);
        std::printf ("  %d -> %d: channels differ by %.1f dB of the peak, shifted signal against input %.1f dB\n", in, out, apartDb, untouched);
        CHECK (r.allocations == 0, "%d", r.allocations);
        if (mono.empty()) mono = r.left;
        CHECK (nullDepth (mono, r.left, 0, 0, mono.size()) < -90.0, "%d -> %d differs from mono", in, out);
    }
}

void testRatesAndBlocks()
{
    int runs = 0, allocated = 0;
    double worstLoad = 0;

    for (double sr : { 11025.0, 22050.0, 44100.0, 48000.0, 88200.0, 96000.0, 176400.0, 192000.0 })   // auval starts at 11025
    {
        const auto voice = makeVoice (sr, 0.3);

        for (int block : { 1, 7, 64, 137, 1024, 4096 })
        {
            ovt::Processor p;
            prepare (p, sr, block);
            const auto r = render (p, voice, fixed (block));
            const auto peak = peakOf (r.left);
            CHECK (peak > 0.05f && peak < 2.0f, "%g Hz, block %d: peak %g", sr, block, (double) peak);
            CHECK (p.getLatencySamples() == p.engine().latencyFor (ovt::VoiceType::altoTenor, ovt::QualityMode::highQuality), "latency");
            allocated += r.allocations;
            ++runs;
            if (block >= 64) worstLoad = std::max (worstLoad, r.seconds / 0.3);
        }

        // Host breaks its promise: bigger blocks than announced, empty blocks in between.
        ovt::Processor p;
        prepare (p, sr, 64);
        int k = 0;
        const int sizes[] { 64, 0, 5000, 1, 0, 64, 2049 };
        juce::MidiBuffer none;
        Buffer empty (2, 0), noChannels (0, 64);
        const auto r = render (p, voice, [&] { return juce::jmax (1, sizes[(size_t) (k++ % 7)]); }, {},
                               [&] (int) { p.processBlock (empty, none); p.processBlock (noChannels, none); });
        CHECK (peakOf (r.left) < 2.0f, "oversized");
        allocated += r.allocations;
    }

    CHECK (allocated == 0, "%d allocations", allocated);
    std::printf ("  %d combinations, %d allocations while processing (%s), worst load %.1f %% of one core (blocks >= 64)\n",
                 runs, allocated, countsMalloc ? "malloc level" : "operator new level", worstLoad * 100);
}

void testLatency()
{
    for (double sr : { 44100.0, 48000.0, 96000.0 })
        for (int v = 0; v < 5; ++v)
            for (int q = 0; q < 3; ++q)
            {
                ovt::Processor p;
                p.setParameter ("voice", (float) v);
                p.setParameter ("quality", (float) q);
                prepare (p, sr, 512);
                const int reported = p.getLatencySamples();
                CHECK (reported == p.engine().latencyFor ((ovt::VoiceType) v, (ovt::QualityMode) q), "%d", reported);

                const auto voice = makeVoice (sr, 0.8, v == 4 ? 80.0 : v == 2 ? 110.0 : 220.0);
                const auto from = (size_t) (sr * 0.3), to = (size_t) (sr * 0.7);

                // Dry path: bit-exact null at the reported latency.
                p.setParameter ("mix", 0);
                p.reset();
                const auto dry = render (p, voice, fixed (512));
                const auto dryNull = nullDepth (voice, dry.left, reported, from, to);
                CHECK (dryNull < -120.0, "dry null %.1f dB at %d samples", dryNull, reported);

                // Wet path without correction: best alignment has to be the reported latency.
                p.setParameter ("mix", 100);
                p.setParameter ("amount", 0);
                p.reset();
                const auto wet = render (p, voice, fixed (512));
                const int measured = measureLag (voice, wet.left, reported + (int) (sr * 0.004), from, from + (size_t) (sr * 0.1));
                CHECK (std::abs (measured - reported) <= 1, "voice %d quality %d at %g Hz: reported %d, measured %d", v, q, sr, reported, measured);

                if (juce::exactlyEqual (sr, 48000.0))
                    std::printf ("  voice %d %s: reported %5d samples (%5.1f ms), wet path measured %5d, dry null %.0f dB\n", v, q == 0 ? "low " : "high",
                                 reported, 1000.0 * reported / sr, measured, dryNull);
            }

    // Change while running: reported on the message thread, then true for the audio.
    ovt::Processor p;
    prepare (p, 48000, 256);
    const auto voice = makeVoice (48000, 1.5);
    render (p, voice, fixed (256));
    std::thread ([&] { p.apvts.getParameter ("quality")->setValueNotifyingHost (0.0f); }).join();
    const int before = p.getLatencySamples();
    pumpTimers();
    const int after = p.getLatencySamples();
    CHECK (after == p.engine().latencyFor (ovt::VoiceType::altoTenor, ovt::QualityMode::lowLatency), "%d -> %d", before, after);
    p.setParameter ("mix", 0);
    const auto r = render (p, voice, fixed (256));
    CHECK (nullDepth (voice, r.left, after, 48000, 70000) < -120.0, "latency after a change: null %.1f dB", nullDepth (voice, r.left, after, 48000, 70000));
    std::printf ("  high -> low at run time: %d -> %d samples\n", before, after);
}

void testBypass()
{
    const auto voice = makeVoice (48000, 1.0);

    for (int mode = 0; mode < 2; ++mode)                     // 0: parameter, 1: processBlockBypassed
    {
        ovt::Processor p;
        p.setParameter ("retune", 0);
        p.setParameter ("transpose", 5);
        p.setParameter ("gain", 6);
        prepare (p, 48000, 256, 1, 2);
        if (mode == 0) p.setParameter ("bypass", 1);
        const auto r = render (p, voice, fixed (256), {}, {}, mode == 1);
        const auto depth = nullDepth (voice, r.left, p.getLatencySamples(), 24000, voice.size());
        CHECK (depth < -200.0, "mode %d: %.1f dB", mode, depth);
        CHECK (r.left == r.right, "bypassed mono -> stereo");
        std::printf ("  %s: null against delayed input %.0f dB\n", mode == 0 ? "bypass parameter    " : "processBlockBypassed", depth);
    }
}

void testState()
{
    std::mt19937 rng (17);
    int mismatches = 0;

    for (int k = 0; k < 50; ++k)
    {
        ovt::Processor a, b;
        randomise (a, rng);
        a.setEditorSize (1200, 760);
        const auto expected = values (a);
        juce::MemoryBlock m, again;
        a.getStateInformation (m);
        randomise (b, rng);
        b.setStateInformation (m.getData(), (int) m.getSize());
        if (values (b) != expected) ++mismatches;
        CHECK (b.editorSize() == juce::Point<int> (1200, 760), "editor size");
        b.getStateInformation (again);
        CHECK (m == again, "state is not stable");
    }

    CHECK (mismatches == 0, "%d of 50", mismatches);

    {
        ovt::Processor a;
        juce::MemoryBlock m;
        a.getStateInformation (m);
        const auto xml = juce::AudioProcessor::getXmlFromBinary (m.getData(), (int) m.getSize());
        CHECK (xml != nullptr && xml->getIntAttribute ("version") == 1 && xml->getIntAttribute ("engine") == 1, "version numbers");
    }

    // Damaged data: no crash, always finite and in range.
    ovt::Processor p;
    juce::MemoryBlock good;
    p.getStateInformation (good);
    std::uniform_int_distribution<int> byte (0, 255);
    int survived = 0;

    for (int k = 0; k < 3000; ++k)
    {
        auto bad = good;
        if (k % 3 == 0)
            bad.setSize ((size_t) std::uniform_int_distribution<int> (0, (int) good.getSize()) (rng));
        else
            for (int i = 0; i < (k % 3 == 1 ? 1 : 40); ++i)
                bad[(size_t) std::uniform_int_distribution<int> (0, (int) good.getSize() - 1) (rng)] = (char) byte (rng);

        p.setStateInformation (bad.getData(), (int) bad.getSize());
        bool ok = true;
        for (auto* q : p.getParameters())
            ok = ok && std::isfinite (q->getValue()) && q->getValue() >= 0.0f && q->getValue() <= 1.0f;
        survived += ok ? 1 : 0;
    }

    CHECK (survived == 3000, "%d", survived);
    p.setStateInformation (nullptr, 0);
    p.setStateInformation (good.getData(), -5);

    const auto loadXml = [&] (const juce::String& text)
    {
        juce::MemoryBlock m;
        juce::AudioProcessor::copyXmlToBinary (*juce::parseXML (text), m);
        p.setStateInformation (m.getData(), (int) m.getSize());
    };
    p.setParameter ("retune", 99);
    loadXml ("<SomethingElse retune=\"3\"/>");
    CHECK (juce::exactlyEqual (p.parameter ("retune"), 99.0f), "foreign state changed the sound");
    loadXml ("<OVTState version=\"7\" slot=\"9\" editorWidth=\"-3\" editorHeight=\"99999999\"><Slot index=\"1\"><Parameters retune=\"nan\" gain=\"1e39\""
             " mix=\"-1e9\" amount=\"abc\" key=\"3.7\" throat=\"1e999\" humanize=\"30\" future=\"1\"/></Slot></OVTState>");
    for (auto [name, wanted] : { std::pair { "retune", 20.0f }, std::pair { "gain", 12.0f }, std::pair { "mix", 0.0f }, std::pair { "amount", 100.0f },
                                 std::pair { "key", 4.0f }, std::pair { "throat", 0.0f }, std::pair { "humanize", 30.0f }, std::pair { "detune", 0.0f } })
        CHECK (juce::exactlyEqual (p.parameter (name), wanted), "%s: %.9g, wanted %.9g", name, (double) p.parameter (name), (double) wanted);
    CHECK (p.currentSlot() == 1 && p.editorSize().x == 0, "odd header");

    // Host restores on a worker thread while audio runs.
    prepare (p, 48000, 128);
    std::atomic<bool> stop { false };
    std::thread loader ([&] { while (! stop) { p.setStateInformation (good.getData(), (int) good.getSize()); juce::MemoryBlock m; p.getStateInformation (m); } });
    const auto r = render (p, makeVoice (48000, 1.0), fixed (128));
    stop = true;
    loader.join();
    CHECK (peakOf (r.left) < 2.0f, "restore while playing");
    std::printf ("  50 round trips exact, 3000 damaged states survived, state size %d bytes\n", (int) good.getSize());
}

int presetIndex (const char* name)
{
    for (int i = 0; i < ovt::Processor::numFactoryPresets(); ++i)
        if (ovt::Processor::factoryPresetName (i) == name) return i;
    CHECK (false, "no factory preset %s", name);
    return 0;
}

void testPrograms()
{
    const int hardTune = presetIndex ("Hard Tune");
    ovt::Processor p;
    prepare (p, 48000, 256);
    CHECK (p.getNumPrograms() == 22, "%d", p.getNumPrograms());
    p.setParameter ("key", 7);
    p.setParameter ("scale", 0);
    p.setParameter ("voice", 0);
    juce::StringArray names;
    const auto voice = makeVoice (48000, 0.4);

    for (int i = 0; i < p.getNumPrograms(); ++i)
    {
        p.setCurrentProgram (i);
        const auto& preset = ovt::factoryPresets()[(size_t) i];
        const auto name = p.getProgramName (i);
        CHECK (p.getCurrentProgram() == i && name.isNotEmpty() && ! names.contains (name) && p.currentPresetName() == name, "%d", i);
        names.add (name);
        CHECK (! p.isPresetModified(), "%s modified right after loading", name.toRawUTF8());

        for (auto& s : preset.settings)
            CHECK (std::abs (p.parameter (P::idOf (s.index)) - s.value) < 1.0e-3f, "%s: %s", name.toRawUTF8(), P::idOf (s.index).toRawUTF8());

        CHECK (juce::exactlyEqual (p.parameter ("key"), 7.0f) && juce::exactlyEqual (p.parameter ("scale"), 0.0f), "key and scale belong to the song");
        if (! preset.find (P::voice))
            CHECK (juce::exactlyEqual (p.parameter ("voice"), 0.0f), "%s: the user's voice type was lost", name.toRawUTF8());

        const auto r = render (p, voice, fixed (256));
        CHECK (peakOf (r.left) > 0.02f && peakOf (r.left) < 2.0f, "%s: peak %g", name.toRawUTF8(), (double) peakOf (r.left));
        CHECK (p.getLatencySamples() == p.engine().latencyFor ((ovt::VoiceType) (int) p.parameter ("voice"), (ovt::QualityMode) (int) p.parameter ("quality")), "latency");
    }

    p.setParameter ("humanize", 61);
    CHECK (p.isPresetModified(), "modified");
    p.setCurrentProgram (-1);
    p.setCurrentProgram (999);
    CHECK (p.getCurrentProgram() == p.getNumPrograms() - 1, "out of range");

    std::thread ([&] { p.setCurrentProgram (hardTune); }).join();   // e.g. VST3 program parameter from another thread
    CHECK (p.getCurrentProgram() == hardTune, "visible at once");
    pumpTimers();
    CHECK (juce::exactlyEqual (p.parameter ("retune"), 0.0f) && p.currentPresetName() == "Hard Tune", "deferred program change");

    juce::MemoryBlock m;
    p.setParameter ("retune", 33);
    p.getStateInformation (m);
    ovt::Processor q;
    q.setStateInformation (m.getData(), (int) m.getSize());
    CHECK (q.getCurrentProgram() == hardTune && juce::exactlyEqual (q.parameter ("retune"), 33.0f) && q.isPresetModified(), "session keeps preset and edit");
}

// What the VST3 wrapper sees: one program, no way to load presets or change the latency from the host side.
void testVst3Programs()
{
    juce::AudioProcessor::setTypeOfNextNewPlugin (juce::AudioProcessor::wrapperType_VST3);
    ovt::Processor p;
    juce::AudioProcessor::setTypeOfNextNewPlugin (juce::AudioProcessor::wrapperType_Undefined);
    CHECK (p.wrapperType == juce::AudioProcessor::wrapperType_VST3, "wrapper type");
    CHECK (p.getNumPrograms() == 1 && p.getCurrentProgram() == 0 && p.getProgramName (0).isNotEmpty(), "%d programs", p.getNumPrograms());
    const auto before = values (p);
    p.setCurrentProgram (0);
    p.setCurrentProgram (4);
    CHECK (values (p) == before && ! p.undoManager.canUndo(), "a host program change had an effect");
    CHECK (ovt::Processor::numFactoryPresets() == 22, "factory presets for the editor");
    p.loadFactoryPreset (presetIndex ("Robot Classic"));
    CHECK (p.currentPresetName() == "Robot Classic" && p.getCurrentProgram() == 0 && juce::exactlyEqual (p.parameter ("formant"), 0.0f), "editor access");

    juce::MemoryBlock m;                                     // sessions are shared between the formats
    p.getStateInformation (m);
    ovt::Processor au;
    au.setStateInformation (m.getData(), (int) m.getSize());
    CHECK (au.getCurrentProgram() == presetIndex ("Robot Classic") && values (au) == values (p), "VST3 session in the AU");
}

// Host resets arrive on any thread, also while rendering.
void testReset()
{
    const auto voice = makeVoice (48000, 1.5);

    // AU: "bypass on" sets the parameter and then calls reset(). The dry signal must continue without a hole.
    {
        ovt::Processor p;
        prepare (p, 48000, 256);
        const auto r = render (p, voice, fixed (256), {}, [&] (int pos)
        {
            if (pos == 256 * 94) { p.apvts.getParameter ("bypass")->setValueNotifyingHost (1.0f); p.reset(); }
        });
        const auto depth = nullDepth (voice, r.left, p.getLatencySamples(), 256 * 94 + 960, voice.size());
        CHECK (depth < -200.0, "bypass + reset: %.1f dB", depth);
        int longestGap = 0, gap = 0;
        for (size_t n = 256 * 90; n < 256 * 110; ++n) { gap = std::abs (r.left[n]) < 1.0e-7f ? gap + 1 : 0; longestGap = std::max (longestGap, gap); }
        CHECK (longestGap < 16, "gap of %d samples", longestGap);
        CHECK (r.allocations == 0, "%d", r.allocations);
        std::printf ("  bypass on + reset: null %.0f dB from 20 ms on, longest gap %d samples\n", depth, longestGap);
    }

    // Transport stop / setProcessing (false): nothing old may come out afterwards.
    {
        ovt::Processor p;
        prepare (p, 48000, 256);
        render (p, { voice.begin(), voice.begin() + 24000 }, fixed (256));
        p.reset();
        const auto r = render (p, std::vector<float> (24000), fixed (256));
        CHECK (peakOf (r.left) < 1.0e-6f, "old audio after a reset: %g", (double) peakOf (r.left));
        render (p, { voice.begin(), voice.begin() + 24000 }, fixed (256));
        p.releaseResources();
        CHECK (peakOf (render (p, std::vector<float> (24000), fixed (256)).left) < 1.0e-6f, "old audio after a release");
    }

    // Held notes end with a reset (a VST3 host has no other way to say "all notes off").
    if constexpr (ovt::Processor::isMidiVariant)
    {
        for (int how = 0; how < 3; ++how)
        {
            ovt::Processor p;
            prepare (p, 48000, 256);
            juce::MidiBuffer on;
            on.addEvent (juce::MidiMessage::noteOn (1, 60, (juce::uint8) 100), 0);
            std::vector<ovt::TracePoint> t (4096);
            const auto notes = [&] (const juce::MidiBuffer& midi)
            {
                render (p, voice, fixed (256), midi);
                const int n = p.popTrace (t.data(), (int) t.size());
                int hits = 0;
                for (int i = 0; i < n; ++i) hits += std::abs (t[(size_t) i].targetMidi - 60.0f) < 0.01f ? 1 : 0;
                return hits;
            };
            const int held = notes (on);
            if (how == 0) p.reset(); else if (how == 1) p.releaseResources(); else { p.setParameter ("bypass", 1); p.reset(); }
            const int after = notes ({});
            CHECK (held > 50 && after < 3, "way %d: %d trace points on the note, %d after it", how, held, after);
        }
    }

    // Hammering from another thread while playing.
    ovt::Processor p;
    prepare (p, 48000, 64);
    std::atomic<bool> stop { false };
    std::thread host ([&] { while (! stop) { p.reset(); std::this_thread::yield(); } });
    const auto r = render (p, voice, fixed (64));
    stop = true;
    host.join();
    CHECK (peakOf (r.left) < 2.0f && r.allocations == 0, "reset storm");
}

void testTail()
{
    double tail = -1;
    for (double sr : { 44100.0, 192000.0 })
    {
        ovt::Processor p;
        prepare (p, sr, 256);
        double longest = 0, first = p.getTailLengthSeconds();
        for (int v = 0; v < 5; ++v)
            for (int q = 0; q < 3; ++q)
            {
                p.setParameter ("voice", (float) v);
                p.setParameter ("quality", (float) q);
                longest = std::max (longest, p.getLatencySamples() / sr);
                CHECK (juce::exactlyEqual (p.getTailLengthSeconds(), first), "the tail changes with the settings");
            }
        CHECK (std::abs (first - longest - 0.25) < 1.0e-6, "%.4f s for a latency of %.4f s", first, longest);
        tail = first;
    }
    std::printf ("  tail %.3f s\n", tail);
}

// What a host is told.
struct HostEar final : juce::AudioProcessorListener
{
    HostEar (ovt::Processor& p, int parameterIndex) : processor (p), index (parameterIndex) { p.addListener (this); }
    ~HostEar() override                                                                    { processor.removeListener (this); }
    void audioProcessorParameterChanged (juce::AudioProcessor*, int, float) override {}
    void audioProcessorChanged (juce::AudioProcessor*, const ChangeDetails& d) override    { state += d.nonParameterStateChanged ? 1 : 0; }
    void audioProcessorParameterChangeGestureBegin (juce::AudioProcessor*, int i) override { if (i == index) { ++begins; deepest = juce::jmax (deepest, ++depth); } }
    void audioProcessorParameterChangeGestureEnd (juce::AudioProcessor*, int i) override   { if (i == index) --depth; }

    ovt::Processor& processor;
    const int index;
    int state = 0, begins = 0, depth = 0, deepest = 0;
};

void testUserPresets()
{
    ovt::Processor p;
    const juce::String name = "plugin test 5d1f";
    std::mt19937 rng (5);
    randomise (p, rng);
    p.setParameter ("bypass", 0);
    const auto saved = values (p);
    CHECK (p.saveUserPreset (name).wasOk() && p.userPresetExists (name) && p.userPresetNames().contains (name), "save");
    CHECK (p.currentPresetName() == name && ! p.currentPresetIsFactory() && ! p.isPresetModified(), "label");
    randomise (p, rng);
    p.setParameter ("bypass", 1);
    p.setParameter ("keylink", 0);
    CHECK (p.loadUserPreset (name).wasOk(), "load");
    auto now = values (p);
    CHECK (juce::exactlyEqual (now[P::keyLink], 0.0f), "a preset must not touch the link switch");
    CHECK (juce::exactlyEqual (now[P::bypass], 1.0f), "a preset must not touch the bypass");
    now[P::bypass] = 0;
    now[P::keyLink] = saved[P::keyLink];                     // as little as the link switch
    now[P::midiMode] = saved[P::midiMode];                   // see below
    CHECK (now == saved, "values");

    // The two variants share the preset folder: a preset from the one must not switch the other one's MIDI Mode.
    for (float midi : { 0.0f, 1.0f })
    {
        p.setParameter ("midimode", midi);
        CHECK (p.saveUserPreset (name).wasOk(), "save");
        p.setParameter ("midimode", 1.0f - midi);
        CHECK (! p.isPresetModified(), "MIDI Mode does not belong to the preset");
        CHECK (p.loadUserPreset (name).wasOk() && juce::exactlyEqual (p.parameter ("midimode"), 1.0f - midi) && ! p.isPresetModified(), "a preset switched MIDI Mode");
    }

    p.loadFactoryPreset (0);
    p.stepPreset (-1);
    CHECK (! p.currentPresetIsFactory(), "wraps to the user presets");
    p.stepPreset (1);
    CHECK (p.currentPresetName() == "Init", "wraps to %s", p.currentPresetName().toRawUTF8());

    ovt::Processor::userPresetDirectory().getChildFile (name + ".ovtpreset").replaceWithText ("<broken");
    const auto before = values (p);
    CHECK (p.loadUserPreset (name).failed() && values (p) == before, "damaged file");
    CHECK (p.deleteUserPreset (name).wasOk() && ! p.userPresetExists (name) && p.deleteUserPreset (name).failed(), "delete");

    for (auto* bad : { "", " x", "../evil", "a/b", ".hidden", "a:b", "a\nb", "end." })
        CHECK (! ovt::Processor::isValidPresetName (bad) && p.saveUserPreset (bad).failed(), "\"%s\"", bad);
    CHECK (ovt::Processor::isValidPresetName (juce::String::fromUTF8 ("Männerchor, F# weich")), "umlaut");
}

void testEditing()
{
    ovt::Processor p;
    const auto start = values (p);
    const auto get = [&] (const char* id) { return p.parameter (id); };

    p.setParameter ("retune", 5);
    p.setParameter ("mix", 50);
    CHECK (p.undoManager.undo() && juce::exactlyEqual (get ("mix"), 100.0f) && juce::exactlyEqual (get ("retune"), 5.0f), "single steps");
    CHECK (p.undoManager.redo() && juce::exactlyEqual (get ("mix"), 50.0f), "redo");

    p.apvts.getParameter ("humanize")->setValueNotifyingHost (0.4f);   // automation: not in the history, survives undo
    CHECK (p.undoManager.undo() && p.undoManager.undo() && ! p.undoManager.canUndo(), "history length");
    CHECK (juce::exactlyEqual (get ("humanize"), 40.0f), "automation was undone");
    p.apvts.getParameter ("humanize")->setValueNotifyingHost (0.0f);
    for (int i = 0; i < P::count; ++i)
        CHECK (juce::exactlyEqual (values (p)[(size_t) i], start[(size_t) i]), "%s: %.9g, was %.9g", P::idOf (i).toRawUTF8(), (double) values (p)[(size_t) i], (double) start[(size_t) i]);

    p.performEdit ("Toggle note", [&]
    {
        for (int i = 0; i < 12; ++i) p.setParameter ("note" + juce::String (i), i % 2 == 0 ? 1.0f : 0.0f);
        p.setParameter ("scale", 14);
    });
    CHECK (juce::exactlyEqual (get ("scale"), 14.0f) && juce::exactlyEqual (get ("note1"), 0.0f), "edit");
    CHECK (p.undoManager.undo() && values (p) == start && ! p.undoManager.canUndo(), "one undo step");
    p.performEdit ("Nothing", [] {});
    CHECK (! p.undoManager.canUndo() , "an empty edit is no step");

    // A/B
    p.setParameter ("retune", 7);
    p.selectSlot (1);
    CHECK (p.currentSlot() == 1 && juce::exactlyEqual (get ("retune"), 7.0f), "B starts as a copy");
    p.setParameter ("retune", 300);
    p.loadFactoryPreset (presetIndex ("Robot Classic"));
    p.selectSlot (0);
    CHECK (juce::exactlyEqual (get ("retune"), 7.0f) && p.currentPresetName() == "Init", "A");
    p.setParameter ("bypass", 1);
    p.selectSlot (1);
    CHECK (juce::exactlyEqual (get ("retune"), 0.0f) && p.currentPresetName() == "Robot Classic" && juce::exactlyEqual (get ("bypass"), 1.0f), "B");

    juce::MemoryBlock m;
    p.getStateInformation (m);
    ovt::Processor q;
    q.setStateInformation (m.getData(), (int) m.getSize());
    CHECK (q.currentSlot() == 1 && values (q) == values (p), "slots in the session");
    q.selectSlot (0);
    CHECK (juce::exactlyEqual (q.parameter ("retune"), 7.0f), "other slot in the session");

    CHECK (p.undoManager.undo() && p.currentSlot() == 0 && juce::exactlyEqual (get ("retune"), 7.0f), "undo of the slot change");
    {
        HostEar host (p, P::retune);
        p.copyToOtherSlot();
        CHECK (host.state == 1, "copying to the other slot changes the session: %d calls", host.state);
        p.selectSlot (1);
        p.selectSlot (0);
        CHECK (host.state == 3 && host.begins == 0, "a change of slot, too: %d calls", host.state);
        p.setParameter ("retune", 8);
        p.setParameter ("retune", 7);
        juce::MemoryBlock session;
        p.getStateInformation (session);
        p.setStateInformation (session.getData(), (int) session.getSize());
        CHECK (host.state == 3, "neither parameters nor loading a session: %d calls", host.state);
        p.copyToOtherSlot();
    }
    p.selectSlot (1);
    CHECK (juce::exactlyEqual (get ("retune"), 7.0f), "copy");

    p.undoManager.clearUndoHistory();
    p.loadFactoryPreset (presetIndex ("Hard Tune"));
    p.loadFactoryPreset (presetIndex ("Natural Lead"));
    CHECK (p.undoManager.undo() && p.currentPresetName() == "Hard Tune" && juce::exactlyEqual (get ("retune"), 0.0f), "undo of a preset");
}

// Keys from "OVT Key", here sent by a bare link.
void testKeyLink()
{
    ovt::KeyLink sender;
    ovt::Processor p, off;
    off.setParameter ("keylink", 0);
    for (auto* q : { &p, &off }) q->undoManager.clearUndoHistory();
    p.setParameter ("retune", 33);
    const auto start = values (p), startOff = values (off);

    const auto waitForSerial = [&] (int serial)
    {
        for (int i = 0; i < 300 && p.lastReceivedKey().serial < serial; ++i)
        {
            std::this_thread::sleep_for (std::chrono::milliseconds (10));
            juce::Timer::callPendingTimersSynchronously();
        }
        return p.lastReceivedKey().serial == serial;
    };

    int gestures = 0;
    struct Counter final : juce::AudioProcessorListener
    {
        explicit Counter (int& c) : count (c) {}
        void audioProcessorParameterChanged (juce::AudioProcessor*, int, float) override {}
        void audioProcessorChanged (juce::AudioProcessor*, const ChangeDetails&) override {}
        void audioProcessorParameterChangeGestureBegin (juce::AudioProcessor*, int) override { ++count; }
        void audioProcessorParameterChangeGestureEnd (juce::AudioProcessor*, int) override   { ++count; }
        int& count;
    } counter { gestures };
    p.addListener (&counter);

    ovt::KeyMessage m;
    m.key = 5; m.scale = 1; m.concertA = 443.1f; m.setConcertA = false;
    CHECK (p.lastReceivedKey().serial == 0 && ! p.canUndoReceivedKey(), "start");
    CHECK (sender.send (m) && waitForSerial (1), "no key arrived");
    CHECK (juce::exactlyEqual (p.parameter ("key"), 5.0f) && juce::exactlyEqual (p.parameter ("scale"), 1.0f), "key and scale");
    CHECK (std::abs (p.parameter ("concerta") - 440.0f) < 1.0e-3f, "Concert A was not asked for");
    CHECK (gestures == 4, "%d gesture calls, wanted begin + end for two parameters", gestures);
    CHECK (p.lastReceivedKey().changedSomething && p.canUndoReceivedKey() && p.undoReceivedKey() && values (p) == start, "one undo step");
    CHECK (! p.canUndoReceivedKey() && p.undoManager.canUndo(), "the edit before it is still there");

    m.setConcertA = true;
    CHECK (sender.send (m) && waitForSerial (2) && std::abs (p.parameter ("concerta") - 443.1f) < 0.01f, "with Concert A: %g", (double) p.parameter ("concerta"));
    CHECK (p.isUsingSentKey(), "agrees");
    CHECK (sender.send (m) && waitForSerial (3) && ! p.lastReceivedKey().changedSomething && ! p.canUndoReceivedKey(), "the same key again changes nothing");
    p.removeListener (&counter);

    // Link off: untouched, but the user can take the key over. The same for an instance opened later.
    CHECK (values (off) == startOff && off.lastReceivedKey().serial == 0, "the link was off");
    ovt::KeyMessage known;
    CHECK (off.sentKey (known) && known.key == 5 && ! off.isUsingSentKey(), "offer");
    CHECK (off.useSentKey() && juce::exactlyEqual (off.parameter ("key"), 5.0f) && off.canUndoReceivedKey() && off.undoReceivedKey(), "taken over on request");

    // Nothing may happen by opening a session, whatever was sent before.
    juce::MemoryBlock session;
    ovt::Processor saved;
    saved.setParameter ("key", 2);
    saved.setParameter ("scale", 0);
    saved.getStateInformation (session);
    ovt::Processor late;
    late.setStateInformation (session.getData(), (int) session.getSize());
    const auto restored = values (late);
    for (int i = 0; i < 8; ++i) { std::this_thread::sleep_for (std::chrono::milliseconds (100)); juce::Timer::callPendingTimersSynchronously(); }
    CHECK (values (late) == restored && juce::exactlyEqual (late.parameter ("key"), 2.0f) && late.lastReceivedKey().serial == 0, "session load applied a key");
    CHECK (late.sentKey (known), "offer in the late instance");

    // The switch belongs to the slot: presets and A/B leave it alone, the session keeps it.
    off.loadFactoryPreset (presetIndex ("Hard Tune"));
    CHECK (juce::exactlyEqual (off.parameter ("keylink"), 0.0f) && ! off.isPresetModified(), "factory preset");
    off.selectSlot (1);
    off.setParameter ("keylink", 1);
    off.selectSlot (0);
    CHECK (juce::exactlyEqual (off.parameter ("keylink"), 1.0f), "A/B");
    off.setParameter ("keylink", 0);
    off.getStateInformation (session);
    late.setStateInformation (session.getData(), (int) session.getSize());
    CHECK (juce::exactlyEqual (late.parameter ("keylink"), 0.0f), "session");
}

// "Auto": measures a voice and sets the plug-in up. What it proposes is tested in the DSP tests, here only what the shell makes of it.
void testAuto()
{
    using Style = ovt::AutoStyle;
    using Key = ovt::Processor::AutoKey;
    const std::array<const char*, 10> automatic { "voice", "tracking", "key", "scale", "retune", "transition", "humanize", "flex", "amount", "natvibrato" };

    std::vector<float> song;                                   // A natural minor, low voice
    for (double midi : { 45, 47, 48, 50, 52, 53, 52, 50, 48, 47, 45, 43, 45, 52, 48, 45, 50, 48, 47, 45 })
    {
        const auto note = makeVoice (48000, 0.85, 440.0 * std::exp2 ((midi - 69.0) / 12.0), (unsigned) midi);
        song.insert (song.end(), note.begin(), note.end());
    }

    // Listens until the pass is over; the voice repeats, as long as it takes.
    const auto listen = [&] (ovt::Processor& p)
    {
        int allocated = 0;
        for (int i = 0; i < 5 && p.autoListening(); ++i)
        {
            allocated += render (p, song, fixed (512)).allocations;
            pumpTimers();
        }
        CHECK (allocated == 0, "%d allocations while listening", allocated);
        return ! p.autoListening();
    };
    // The nine parameters are what AutoSetup proposes for the measured voice.
    const auto agrees = [&] (ovt::Processor& p, Style style)
    {
        const auto w = ovt::AutoSetup::propose (p.autoResult(), style, (int) p.parameter ("key"), (ovt::Scale) (int) p.parameter ("scale"));
        const auto near = [&] (const char* name, float v, float step)
        {
            const bool ok = std::abs (p.parameter (name) - v) <= 0.51f * step;
            CHECK (ok, "%s: %g, proposed %g", name, (double) p.parameter (name), (double) v);
            return ok;
        };
        return near ("voice", (float) w.voiceType, 0) && near ("tracking", w.tracking * 100, 0.1f) && near ("retune", w.retuneMs, 0.1f) && near ("humanize", w.humanize * 100, 0.1f)
            && near ("transition", w.transitionMs, 0.1f) && near ("flex", w.flexTune * 100, 0.1f) && near ("amount", w.amount * 100, 0.1f) && near ("natvibrato", w.naturalVibrato * 100, 0.1f);
    };

    ovt::Processor p;
    p.setParameter ("keylink", 0);                             // no beat in this part
    p.setParameter ("key", 3);
    p.setParameter ("transpose", 2);
    p.setParameter ("gain", -3.3f);
    p.setParameter ("retune", 123.4f);
    CHECK (! p.autoInfo().active && ! p.autoInfo().canChangeStyle && ! p.autoListening() && ! p.canUndoAuto(), "start");
    const auto start = values (p);

    CHECK (! p.applyAuto (Style::modern) && p.autoInfo().style == Style::modern && ! p.autoInfo().active && values (p) == start, "a style before the first pass is only remembered");
    p.startAuto();                                             // before the host has prepared
    CHECK (p.autoListening(), "listening");
    p.cancelAuto();
    CHECK (! p.autoListening(), "cancelled");
    p.startAuto();
    prepare (p, 48000, 512);
    render (p, { song.begin(), song.begin() + 96000 }, fixed (512));   // at once: the start must not depend on the message thread
    CHECK (p.autoListening() && ! p.autoResult().ready && p.autoResult().progress > 0.0f && values (p) == start, "2 s are not enough: progress %g", (double) p.autoResult().progress);
    prepare (p, 48000, 512);                                   // the host starts the playback
    pumpTimers();
    CHECK (p.autoListening() && ! p.applyAuto (Style::natural), "style while listening");
    CHECK (listen (p), "the pass does not end");

    const auto applied = values (p);
    const auto heard = p.autoResult();
    std::printf ("  heard %.1f..%.1f, vibrato %.0f ct, %.1f notes/s, key %d scale %d confidence %.2f; confidence %.2f, %.1f s voiced -> voice %g, retune %g, humanize %g\n",
                 (double) heard.voice.lowMidi, (double) heard.voice.highMidi, (double) heard.voice.vibratoCents, (double) heard.voice.notesPerSecond, heard.keyFromVoice.key,
                 (int) heard.keyFromVoice.scale, (double) heard.keyFromVoice.confidence, (double) heard.confidence, (double) heard.voice.secondsVoiced,
                 (double) p.parameter ("voice"), (double) p.parameter ("retune"), (double) p.parameter ("humanize"));
    CHECK (heard.ready && agrees (p, Style::natural), "settings");
    CHECK (p.autoInfo().passes == 1, "%d passes", p.autoInfo().passes);
    CHECK (p.autoInfo().active && ! p.autoInfo().edited && p.autoInfo().style == Style::natural && p.autoInfo().canChangeStyle, "info");
    if (heard.keyFromVoice.confidence >= 0.5f)
        CHECK (p.autoInfo().key == Key::fromVoice && juce::exactlyEqual (p.parameter ("key"), (float) heard.keyFromVoice.key), "key from the voice");
    else
        CHECK (p.autoInfo().key == Key::kept && juce::exactlyEqual (p.parameter ("key"), 3.0f) && juce::exactlyEqual (p.parameter ("scale"), start[P::scale]), "an unclear key must not be used");

    for (int i = 0; i < ovt::Processor::numParameters; ++i)
        if (std::none_of (automatic.begin(), automatic.end(), [&] (const char* a) { return ovt::param::idOf (i) == a; }))
            CHECK (juce::exactlyEqual (applied[(size_t) i], start[(size_t) i]), "%s is not Auto's business", ovt::param::idOf (i).toRawUTF8());

    // One step back and forth
    CHECK (p.canUndoAuto() && p.undoAuto() && values (p) == start && ! p.autoInfo().active, "undo in one step");
    CHECK (p.undoManager.redo() && values (p) == applied && p.autoInfo().active && ! p.autoInfo().edited, "redo");

    // Edited by hand
    p.setParameter ("gain", 1);
    CHECK (! p.autoInfo().edited && ! p.canUndoAuto(), "gain does not belong to Auto");
    p.setParameter ("retune", 77);
    CHECK (p.autoInfo().active && p.autoInfo().edited, "edited");
    p.undoManager.undo();
    CHECK (! p.autoInfo().edited, "edit undone");

    // The same again: nothing to set and nothing to undo, but the editor can tell that the pass is over.
    p.undoManager.clearUndoHistory();
    const auto beforeSecond = values (p);
    p.startAuto();
    CHECK (listen (p) && p.autoInfo().passes == 2 && p.autoInfo().active, "second pass");
    CHECK (p.canUndoAuto() == (values (p) != beforeSecond), "an undo step exactly if something changed");
    std::printf ("  second pass changed %s\n", values (p) == beforeSecond ? "nothing" : "something");
    p.undoManager.clearUndoHistory();

    // Another style, without listening again; what the user corrected about the voice and the song stays.
    CHECK (p.applyAuto (Style::hard) && agrees (p, Style::hard) && juce::exactlyEqual (p.parameter ("retune"), 0.0f) && p.autoInfo().style == Style::hard, "hard");
    CHECK (p.canUndoAuto() && p.undoAuto() && p.autoInfo().style == Style::natural && agrees (p, Style::natural), "undo of a style");
    p.setParameter ("voice", 0);
    p.setParameter ("key", 7);
    p.setParameter ("scale", 5);
    CHECK (p.applyAuto (Style::modern) && juce::exactlyEqual (p.parameter ("voice"), 0.0f) && juce::exactlyEqual (p.parameter ("key"), 7.0f)
           && juce::exactlyEqual (p.parameter ("scale"), 5.0f) && p.autoInfo().key == Key::kept && ! p.autoInfo().edited, "corrections survive a change of style");

    // A style chosen while the user holds one of the controls it sets, as when a pass ends in the middle of a drag
    {
        const float x = p.parameter ("retune");
        HostEar host (p, P::retune);
        p.undoManager.clearUndoHistory();
        auto* knob = p.apvts.getParameter ("retune");
        knob->beginChangeGesture();
        knob->setValueNotifyingHost (knob->convertTo0to1 (200));
        CHECK (p.applyAuto (Style::hard) && juce::exactlyEqual (p.parameter ("retune"), 0.0f), "during a drag");
        knob->setValueNotifyingHost (knob->convertTo0to1 (222));
        knob->endChangeGesture();
        CHECK (host.begins == 1 && host.deepest == 1 && host.depth == 0, "gestures: %d begun, %d deep, %d left open", host.begins, host.deepest, host.depth);
        CHECK (p.undoManager.undo() && juce::exactlyEqual (p.parameter ("retune"), 0.0f), "undo of the drag: %g", (double) p.parameter ("retune"));
        CHECK (p.canUndoAuto() && p.undoAuto() && juce::exactlyEqual (p.parameter ("retune"), x) && ! p.undoManager.canUndo(), "undo of Auto: %g, was %g", (double) p.parameter ("retune"), (double) x);
        CHECK (p.undoManager.redo() && p.undoManager.redo() && std::abs (p.parameter ("retune") - 222.0f) < 0.06f, "redo: %g", (double) p.parameter ("retune"));
        p.undoManager.undo();
        p.undoManager.undo();
        CHECK (p.autoInfo().style == Style::modern && ! p.autoInfo().edited, "as before");
    }

    // An offline bounce: nothing may change within it, whatever Auto has heard. It goes on afterwards.
    {
        ovt::Processor b;
        b.setParameter ("keylink", 0);
        b.startAuto();
        prepare (b, 48000, 512);
        pumpTimers();
        const auto before = values (b);
        const int latency = b.getLatencySamples();
        b.setNonRealtime (true);
        for (int i = 0; i < 2; ++i) { render (b, song, fixed (512)); pumpTimers(); }
        CHECK (values (b) == before && b.getLatencySamples() == latency && b.autoListening() && b.autoInfo().passes == 0, "Auto changed the sound within a bounce");
        prepare (b, 48000, 512);                               // a second bounce
        pumpTimers();
        render (b, song, fixed (512));
        pumpTimers();
        CHECK (values (b) == before && b.autoListening(), "second bounce");
        b.setNonRealtime (false);
        prepare (b, 48000, 512);
        pumpTimers();
        CHECK (listen (b) && b.autoInfo().active && values (b) != before, "Auto after the bounce");
    }

    // The session: remembered, never applied again
    p.setParameter ("humanize", 1);
    juce::MemoryBlock session, again;
    p.getStateInformation (session);
    const auto saved = values (p);
    ovt::Processor q;
    prepare (q, 48000, 512);
    q.startAuto();
    q.setStateInformation (session.getData(), (int) session.getSize());
    CHECK (! q.autoListening() && q.autoInfo().passes == 0, "loading a session ends a running pass");
    render (q, song, fixed (512));
    pumpTimers();
    CHECK (values (q) == saved, "a session load must not set anything");
    CHECK (q.autoInfo().active && q.autoInfo().edited && q.autoInfo().style == Style::modern && q.autoInfo().canChangeStyle, "info from the session");
    CHECK (juce::exactlyEqual (q.autoResult().voice.lowMidi, heard.voice.lowMidi) && q.autoResult().voiceType == heard.voiceType && q.autoResult().keyFromVoice.key == heard.keyFromVoice.key, "voice from the session");
    q.getStateInformation (again);
    CHECK (again == session, "state is not stable");
    q.setParameter ("voice", (float) heard.voiceType);
    CHECK (q.applyAuto (Style::natural) && juce::exactlyEqual (q.parameter ("retune"), applied[P::retune]) && juce::exactlyEqual (q.parameter ("humanize"), applied[P::humanize]), "a style from the session's voice");

    // A session from before there was a transition time
    auto old = juce::AudioProcessor::getXmlFromBinary (session.getData(), (int) session.getSize());
    CHECK (old->getChildByName ("Voice")->hasAttribute ("transition"), "stored");
    old->getChildByName ("Voice")->removeAttribute ("transition");
    juce::AudioProcessor::copyXmlToBinary (*old, again);
    {
        ovt::Processor o;
        o.setStateInformation (again.getData(), (int) again.getSize());
        CHECK (o.autoInfo().canChangeStyle && juce::exactlyEqual (o.autoResult().transitionMs, 0.0f) && juce::exactlyEqual (o.autoResult().voice.lowMidi, heard.voice.lowMidi), "an older measurement was thrown away");
        CHECK (o.applyAuto (Style::hard), "style");
        old->getChildByName ("Voice")->setAttribute ("transition", "nan");
        juce::AudioProcessor::copyXmlToBinary (*old, again);
        o.setStateInformation (again.getData(), (int) again.getSize());
        CHECK (! o.autoInfo().canChangeStyle, "a damaged one is not used");
    }

    auto xml = juce::AudioProcessor::getXmlFromBinary (session.getData(), (int) session.getSize());
    xml->getChildByName ("Voice")->setAttribute ("lowMidi", "nan");
    for (auto* e : xml->getChildWithTagNameIterator ("Slot"))
        if (auto* a = e->getChildByName ("Auto")) { a->setAttribute ("style", 99); a->setAttribute ("keyFrom", -7); a->setAttribute ("retune", "1e999"); }
    juce::AudioProcessor::copyXmlToBinary (*xml, again);
    q.setStateInformation (again.getData(), (int) again.getSize());
    CHECK (values (q) == saved && ! q.autoInfo().canChangeStyle && ! q.applyAuto (Style::hard) && values (q) == saved && (int) q.autoInfo().style < (int) Style::count, "damaged Auto data");

    // Presets end it, A and B have their own
    p.loadFactoryPreset (presetIndex ("Natural Lead"));
    CHECK (! p.autoInfo().active && p.autoInfo().canChangeStyle, "preset");
    CHECK (p.applyAuto (Style::hard) && p.autoInfo().active, "style on top of a preset");
    p.selectSlot (1);
    p.loadFactoryPreset (0);
    p.selectSlot (0);
    CHECK (p.autoInfo().active && p.autoInfo().style == Style::hard && ! p.autoInfo().edited, "A");
    p.selectSlot (1);
    CHECK (! p.autoInfo().active, "B");

    // The key of the beat comes first, and one that arrives later is no edit by hand.
    ovt::KeyLink beat;
    ovt::Processor r;
    prepare (r, 48000, 512);
    ovt::KeyMessage m;
    m.key = 5; m.scale = 1;
    CHECK (beat.send (m), "send");
    for (int i = 0; i < 40 && r.lastReceivedKey().serial == 0; ++i) { std::this_thread::sleep_for (std::chrono::milliseconds (50)); pumpTimers(); }
    r.setParameter ("key", 1);
    r.startAuto();
    CHECK (listen (r) && r.autoInfo().key == Key::fromBeat && juce::exactlyEqual (r.parameter ("key"), 5.0f) && juce::exactlyEqual (r.parameter ("scale"), 1.0f), "key from the beat");
    CHECK (r.canUndoAuto(), "one step");
    m.key = 6;
    CHECK (beat.send (m), "send");
    for (int i = 0; i < 40 && r.lastReceivedKey().serial == 1; ++i) { std::this_thread::sleep_for (std::chrono::milliseconds (50)); pumpTimers(); }
    CHECK (juce::exactlyEqual (r.parameter ("key"), 6.0f) && r.autoInfo().active && ! r.autoInfo().edited && r.autoInfo().key == Key::fromBeat, "a new key from the beat");

    // The key of a song from some hours ago: only on offer, unless this instance has worked with it before.
    CHECK (r.autoKeyMaxAgeMs == 7200000, "2 hours");
    ovt::Processor late;
    prepare (late, 48000, 512);
    late.setParameter ("key", 1);
    late.autoKeyMaxAgeMs = r.autoKeyMaxAgeMs = 1;
    late.startAuto();
    ovt::KeyMessage offered;
    CHECK (listen (late) && late.autoInfo().key != Key::fromBeat && ! juce::exactlyEqual (late.parameter ("key"), 6.0f), "an old key was used");
    CHECK (late.sentKey (offered) && offered.key == 6 && ! late.isUsingSentKey(), "but it is on offer");
    CHECK (late.useSentKey() && juce::exactlyEqual (late.parameter ("key"), 6.0f), "use");
    for (auto* one : { &late, &r })
    {
        one->setParameter ("key", 2);
        one->startAuto();
        CHECK (listen (*one) && one->autoInfo().key == Key::fromBeat && juce::exactlyEqual (one->parameter ("key"), 6.0f), "an old key this instance has used before: listening %d, from %d, key %g",
               one->autoListening(), (int) one->autoInfo().key, (double) one->parameter ("key"));
    }
}

// Random automation, MIDI, block sizes and voice / quality switches. Nothing may allocate, blow up or be denormal-slow.
void testFuzz()
{
    const double sr = 48000, seconds = 12;
    const auto voice = makeVoice (sr, seconds, 180.0, 9);
    juce::MidiBuffer midi;
    std::mt19937 rng (2024);
    const auto pick = [&rng] (int lo, int hi) { return std::uniform_int_distribution<int> (lo, hi) (rng); };

    for (int n = 0; n < (int) voice.size(); n += pick (1, 6000))
    {
        const int kind = pick (0, 9);
        const auto m = kind < 5 ? juce::MidiMessage::noteOn (pick (1, 16), pick (0, 127), (juce::uint8) pick (0, 127))
                     : kind < 7 ? juce::MidiMessage::noteOff (pick (1, 16), pick (0, 127))
                     : kind < 8 ? juce::MidiMessage::allNotesOff (1)
                     : kind < 9 ? juce::MidiMessage::pitchWheel (1, pick (0, 16383))
                                : juce::MidiMessage::createSysExMessage ("abcdefghijklmnopqrstuvwxyz", 26);
        midi.addEvent (m, n);
    }

    ovt::Processor p;
    prepare (p, sr, 512);
    std::uniform_real_distribution<float> u (0.0f, 1.0f);
    int changes = 0;
    const auto r = render (p, voice, [&] { return pick (0, 3) == 0 ? pick (1, 32) : pick (1, 700); }, midi, [&] (int)
    {
        const Armed a;                                       // hosts write parameters on the audio thread, too
        for (int k = pick (0, 3); --k >= 0;)
        {
            const int i = pick (0, P::count - 1);
            if ((i == P::voice || i == P::quality) && pick (0, 5) != 0) continue;
            p.getParameters().getUnchecked (i)->setValueNotifyingHost (u (rng));
            ++changes;
        }
    });

    const auto peak = peakOf (r.left);
    CHECK (std::isfinite (peak) && peak < 8.0f, "peak %g (gain up to +12 dB = 2.0 at unity)", (double) peak);
    CHECK (r.allocations == 0, "%d allocations", r.allocations);
    CHECK (r.seconds < seconds, "slower than real time");
    std::printf ("  %d parameter changes, %d MIDI events: peak %.2f, %d allocations, load %.1f %%\n", changes, midi.getNumEvents(), (double) peak,
                 r.allocations, 100 * r.seconds / seconds);

    // Garbage input must not poison the plugin.
    ovt::Processor g;
    prepare (g, sr, 256);
    auto bad = voice;
    bad.resize ((size_t) sr * 2);
    for (size_t n = 24000; n < 24100; ++n) bad[n] = n % 2 ? std::numeric_limits<float>::quiet_NaN() : std::numeric_limits<float>::infinity();
    const auto b = render (g, bad, fixed (256));
    CHECK (std::isfinite (peakOf (b.left)), "NaN reached the output");
    CHECK (peakOf ({ b.left.begin() + 48000, b.left.end() }) > 0.05f, "silent after NaN input");
}

// Notes have to act at their position in the block: any partitioning gives the same audio.
void testMidiTiming()
{
    if constexpr (! ovt::Processor::isMidiVariant)
    {
        // The effect variant ignores MIDI and the MIDI switch.
        const auto voice = makeVoice (48000, 0.6);
        std::vector<float> results[2];
        for (int k = 0; k < 2; ++k)
        {
            ovt::Processor p;
            p.setParameter ("midimode", (float) k);
            prepare (p, 48000, 256);
            juce::MidiBuffer midi;
            if (k == 1) midi.addEvent (juce::MidiMessage::noteOn (1, 60, (juce::uint8) 100), 5000);
            results[k] = render (p, voice, fixed (256), midi).left;
        }
        CHECK (results[0] == results[1], "MIDI must have no effect here");
        return;
    }

    const auto voice = makeVoice (48000, 2.0);
    juce::MidiBuffer midi;
    midi.addEvent (juce::MidiMessage::noteOn (1, 58, (juce::uint8) 100), 12345);
    midi.addEvent (juce::MidiMessage::noteOff (1, 58), 40001);
    midi.addEvent (juce::MidiMessage::noteOn (1, 53, (juce::uint8) 100), 40001);
    std::vector<std::vector<float>> results;

    for (int block : { 4096, 512, 37 })
    {
        ovt::Processor p;
        p.setParameter ("midimode", 1);
        p.setParameter ("retune", 0);
        prepare (p, 48000, block);
        results.push_back (render (p, voice, fixed (block), midi).left);

        if (block == 512)
        {
            std::vector<ovt::TracePoint> trace (4096);
            const int n = p.popTrace (trace.data(), (int) trace.size());
            int on58 = 0, on53 = 0;
            for (int i = 0; i < n; ++i)
            {
                on58 += std::abs (trace[(size_t) i].targetMidi - 58.0f) < 0.01f ? 1 : 0;
                on53 += std::abs (trace[(size_t) i].targetMidi - 53.0f) < 0.01f ? 1 : 0;
            }
            CHECK (on58 > 20 && on53 > 20, "%d / %d of %d trace points on the played notes", on58, on53, n);
            std::printf ("  trace: %d points, %d on note 58, %d on note 53\n", n, on58, on53);
        }
    }

    for (size_t i = 1; i < results.size(); ++i)
    {
        const auto d = nullDepth (results[0], results[i], 0, 0, voice.size());
        CHECK (d < -90.0, "block partitioning changes the result: %.1f dB", d);
        std::printf ("  partition difference %.0f dB\n", d);
    }
}

void testEditorSide()
{
    ovt::Processor p;
    ovt::TracePoint t[64];
    CHECK (p.popTrace (t, 64) == 0 && juce::exactlyEqual (p.keyEstimate().confidence, 0.0f) && juce::exactlyEqual (p.latencyMs(), 0.0), "before prepare");
    p.requestKeyReset();

    // The editor keeps polling while the host re-prepares and plays.
    std::atomic<bool> stop { false };
    std::atomic<int> points { 0 };
    std::thread ui ([&]
    {
        ovt::TracePoint q[64];
        while (! stop)
        {
            points += p.popTrace (q, 64);
            p.keyEstimate();
            p.latencyMs (ovt::VoiceType::soprano, ovt::QualityMode::lowLatency);
            std::this_thread::sleep_for (std::chrono::microseconds (200));
        }
    });

    for (double sr : { 44100.0, 96000.0, 48000.0 })
    {
        prepare (p, sr, 256);
        render (p, makeVoice (sr, 0.5), fixed (256));
    }

    std::this_thread::sleep_for (std::chrono::milliseconds (5));
    stop = true;
    ui.join();
    CHECK (points > 100, "%d trace points", points.load());
    CHECK (p.latencyMs() > 0.0 && std::abs (p.latencyMs() - 1000.0 * p.getLatencySamples() / 48000.0) < 1.0e-9, "latency in ms");
}

//==================================================================================================
// Notes edited by hand

// A host's timeline, as an AU or VST3 wrapper reports it.
struct Transport final : juce::AudioPlayHead
{
    enum class Kind { samples, seconds, nothing, noTime, garbage };
    juce::Optional<PositionInfo> getPosition() const override
    {
        if (kind == Kind::nothing)
            return {};

        PositionInfo info;
        info.setIsPlaying (playing);
        if (kind == Kind::samples) info.setTimeInSamples (position + origin);
        if (kind == Kind::seconds) info.setTimeInSeconds ((double) (position + origin) / rate);
        if (kind == Kind::garbage) info.setTimeInSeconds (std::numeric_limits<double>::infinity());
        return info;
    }

    Kind kind = Kind::samples;
    bool playing = false;
    juce::int64 position = 0, origin = 0;                    // origin: where the song's first sample lies
    double rate = 48000;
};

// One second per note: 0.85 s sung, then a rest.
std::vector<float> makeSong (double sr, const std::vector<double>& midi)
{
    std::vector<float> song;
    for (size_t i = 0; i < midi.size(); ++i)
    {
        const auto v = makeVoice (sr, 1.0, 440.0 * std::exp2 ((midi[i] - 69.0) / 12.0), (unsigned) i + 1);
        song.insert (song.end(), v.begin(), v.end());
    }
    return song;
}

struct Played
{
    std::vector<float> out;                                  // out[n]: what is heard of song[n], the latency is taken off
    int allocations = 0;
    double seconds = 0;
};

// Plays the song from .. to (seconds). `pump` = seconds of music between two looks at the timers, 0 = never.
Played play (ovt::Processor& p, Transport& host, const std::vector<float>& song, double from, double to, double pump = 0, int blockSize = 256,
             const std::function<void (double)>& before = {})
{
    p.setPlayHead (&host);
    const auto sr = p.getSampleRate();
    host.rate = sr;
    host.playing = true;
    const int first = juce::roundToInt (from * sr), last = juce::jmin ((int) song.size(), juce::roundToInt (to * sr)), latency = p.getLatencySamples();
    Played r;
    r.out.resize (song.size());
    Buffer buffer (p.getTotalNumInputChannels(), blockSize);
    juce::MidiBuffer midi;
    double nextPump = pump;

    const auto run = [&] (int at, int n)
    {
        Buffer block (buffer.getArrayOfWritePointers(), buffer.getNumChannels(), n);
        for (int c = 0; c < block.getNumChannels(); ++c)
            for (int i = 0; i < n; ++i)
                block.setSample (c, i, at + i < last ? song[(size_t) (at + i)] : 0.0f);
        const auto t0 = std::chrono::steady_clock::now();
        {
            allocations = 0;
            const Armed a;
            p.processBlock (block, midi);
        }
        r.seconds += std::chrono::duration<double> (std::chrono::steady_clock::now() - t0).count();
        r.allocations += allocations;
        for (int i = 0; i < n; ++i)
            if (const int k = at + i - latency; k >= first && k < last)
                r.out[(size_t) k] = block.getSample (0, i);
    };

    for (int pos = first; pos < last + latency;)
    {
        const int n = juce::jmin (blockSize, last + latency - pos);
        if (before) before (pos / sr);
        host.position = pos;
        run (pos, n);
        pos += n;

        if (pump > 0 && (pos - first) / sr >= nextPump)
        {
            nextPump += pump;
            pumpTimers();
        }
    }
    return r;
}

// The transport stands, the host goes on calling: silence at a fixed position.
void stop (ovt::Processor& p, Transport& host, bool pump = true)
{
    host.playing = false;
    Buffer block (p.getTotalNumInputChannels(), 256);
    juce::MidiBuffer midi;
    for (int i = 0; i < 40; ++i)
    {
        block.clear();
        p.processBlock (block, midi);
    }
    if (pump)
        for (int i = 0; i < 3; ++i) pumpTimers();            // the pass ends some ticks later
}

// Median pitch by autocorrelation, independent of the plug-in's own detector. NaN = nothing periodic.
double measureMidi (const std::vector<float>& x, double sr, double from, double to)
{
    std::vector<double> found;
    const int window = juce::roundToInt (0.03 * sr), minLag = juce::roundToInt (sr / 900), maxLag = juce::roundToInt (sr / 70);

    for (double t = from; t < to; t += 0.02)
    {
        const int at = juce::roundToInt (t * sr);
        if (at + window + maxLag >= (int) x.size()) break;
        std::vector<double> c ((size_t) maxLag + 2);
        for (int lag = minLag - 1; lag <= maxLag + 1; ++lag)
        {
            double xy = 0, xx = 1.0e-12, yy = 1.0e-12;
            for (int i = 0; i < window; ++i)
            {
                const double a = x[(size_t) (at + i)], b = at + i + lag < (int) x.size() ? x[(size_t) (at + i + lag)] : 0.0;
                xy += a * b; xx += a * a; yy += b * b;
            }
            c[(size_t) lag] = xy / std::sqrt (xx * yy);
        }
        const double top = *std::max_element (c.begin() + minLag, c.end());
        if (top < 0.6) continue;
        for (size_t lag = (size_t) minLag; lag <= (size_t) maxLag; ++lag)
            if (c[lag] > 0.93 * top && c[lag] >= c[lag - 1] && c[lag] >= c[lag + 1])
            {
                const double d = c[lag - 1] - 2 * c[lag] + c[lag + 1];
                found.push_back (69.0 + 12.0 * std::log2 (sr / ((double) lag + (d < 0 ? 0.5 * (c[lag - 1] - c[lag + 1]) / d : 0.0)) / 440.0));
                break;
            }
    }
    if (found.size() < 3) return std::numeric_limits<double>::quiet_NaN();
    std::nth_element (found.begin(), found.begin() + (long) found.size() / 2, found.end());
    return found[found.size() / 2];
}

const ovt::Note* noteAt (const ovt::Processor& p, double time)
{
    for (const auto& n : p.notes())
        if (n.start <= time && time < n.end) return &n;
    return nullptr;
}

bool sameNotes (const ovt::NoteList& a, const ovt::NoteList& b)
{
    return std::equal (a.begin(), a.end(), b.begin(), b.end(), [] (const ovt::Note& x, const ovt::Note& y)
    {
        const auto eq = [] (auto u, auto v) { return juce::exactlyEqual (u, v); };
        return x.id == y.id && x.mode == y.mode && eq (x.start, y.start) && eq (x.end, y.end) && eq (x.sung, y.sung) && eq (x.target, y.target)
            && eq (x.retuneMs, y.retuneMs) && eq (x.vibrato, y.vibrato) && x.byHand == y.byHand;
    });
}

bool sameTakes (const ovt::SungTake& a, const ovt::SungTake& b)   { return a.save() == b.save(); }

int framesIn (const ovt::SungTake& take, double from, double to)
{
    int n = 0;
    take.visit ({ from, to }, [&] (double, ovt::SungTake::Frame) { ++n; });
    return n;
}

// Moves the note at `time` to `target`, as a click in the editor would.
bool moveNote (ovt::Processor& p, double time, float target, const char* name = "Move note")
{
    const auto* n = noteAt (p, time);
    return n != nullptr && p.editNotes (name, [id = n->id, target] (ovt::NoteList& list, std::uint32_t&)
    {
        for (auto& x : list)
            if (x.id == id) { x.mode = ovt::NoteMode::fixed; x.target = target; return true; }
        return false;
    });
}

const std::vector<double> tune { 57, 59, 60, 62, 57, 64, 60, 57 };

void testNotes()
{
    if constexpr (! ovt::Processor::hasNotes)
    {
        ovt::Processor p;
        Transport host;
        prepare (p, 48000, 256);
        p.setNoteRecording (true);
        p.setNotesOn (true);
        play (p, host, makeSong (48000, { 57, 59 }), 0, 2, 1);
        p.beginNoteDrag();
        p.previewNotes ({ {} });
        p.endNoteDrag ("x");
        p.clearNotes();
        p.shiftNotes (1.0);
        p.useNotesAnyway();
        CHECK (p.notesFit() == ovt::Processor::NotesFit::fits && ! p.recordingFull() && juce::exactlyEqual (p.notesShift(), 0.0), "nothing to compare here");
        CHECK (! p.noteRecording() && ! p.notesOn() && ! p.hostGivesTime() && ! p.hostPlaying() && p.hostSeconds() < 0.0 && p.sungTake().empty() && p.notes().empty(), "no notes here");
        CHECK (! p.editNotes ("x", [] (ovt::NoteList& l, std::uint32_t&) { l.push_back ({ 1, 0.0, 1.0 }); return true; }) && ! p.undoManager.canUndo(), "no edits here");
        juce::MemoryBlock m;
        p.getStateInformation (m);
        CHECK (juce::AudioProcessor::getXmlFromBinary (m.getData(), (int) m.getSize())->getChildByName ("Notes") == nullptr, "nothing to store");
        return;
    }

    const double sr = 48000;
    const auto song = makeSong (sr, tune);
    ovt::Processor p;
    Transport host;
    HostEar ear (p, P::retune);
    prepare (p, sr, 256);
    p.setParameter ("retune", 0);
    p.undoManager.clearUndoHistory();
    CHECK (juce::exactlyEqual (p.hostSeconds(), -1.0) && ! p.hostPlaying() && p.notesOn() && ! p.noteRecording(), "before");

    // Not armed: nothing is kept.
    play (p, host, song, 0, 1.5, 0.5);
    stop (p, host);
    CHECK (p.sungTake().empty() && p.notes().empty() && ! p.undoManager.canUndo(), "recorded without being asked");

    // Record. One undo step, however long it takes.
    p.setNoteRecording (true);
    ear.state = 0;
    double worstClock = 0;
    const auto recorded = play (p, host, song, 0, 8, 1, 256, [&] (double t)
    {
        if (p.hostPlaying() && t > 1.0) worstClock = std::max (worstClock, std::abs (p.hostSeconds() - (t - 256 / sr - p.getLatencySamples() / sr)));
    });
    CHECK (p.hostPlaying() && p.hostGivesTime() && worstClock < 1.0e-6, "position of what is heard is %g s off", worstClock);
    CHECK (recorded.allocations == 0, "%d allocations while recording", recorded.allocations);
    CHECK (p.notes().size() >= 7 && ear.state <= 1, "notes appear while recording: %d, host told %d times", (int) p.notes().size(), ear.state);
    stop (p, host);
    CHECK (! p.hostPlaying() && ! p.noteRecording() && ear.state >= 1 && ear.state <= 2, "stop: host told %d times", ear.state);
    CHECK (p.notes().size() == tune.size(), "%d notes, %d were sung", (int) p.notes().size(), (int) tune.size());
    double worst = 0, edge = 0;
    for (size_t i = 0; i < tune.size(); ++i)
    {
        const auto* n = noteAt (p, (double) i + 0.4);
        CHECK (n != nullptr && n->mode == ovt::NoteMode::automatic, "note %d", (int) i);
        if (n == nullptr) return;
        worst = std::max (worst, std::abs (n->sung - tune[i]));
        edge  = std::max ({ edge, std::abs (n->start - (double) i), std::abs (n->end - (double) i - 0.85) });
    }
    CHECK (worst < 0.4 && edge < 0.08, "notes are %.2f st and %.3f s off", worst, edge);
    CHECK (framesIn (p.sungTake(), 0.1, 7.9) >= 1558, "%d of 1560 frames", framesIn (p.sungTake(), 0.1, 7.9));
    CHECK (p.undoManager.getUndoDescription() == "Record notes" && p.undoManager.getUndoDescriptions().size() == 1, "%d undo steps", p.undoManager.getUndoDescriptions().size());
    std::printf ("  recorded: pitch within %.2f st, edges within %.0f ms\n", worst, 1000 * edge);

    const auto cut = p.notes();
    CHECK (p.undoManager.undo() && p.notes().empty() && p.sungTake().empty() && p.undoManager.redo() && sameNotes (p.notes(), cut) && ! p.sungTake().empty(), "undo and redo of a recording");

    // Move two notes and hear it. All others sound as before.
    p.setNoteRecording (false);
    stop (p, host);
    p.reset();
    const auto plain = play (p, host, song, 0, 8);
    stop (p, host);
    CHECK (moveNote (p, 2.4, 65.0f) && moveNote (p, 5.4, 60.5f), "move");
    p.reset();
    const auto edited = play (p, host, song, 0, 8);
    CHECK (edited.allocations == 0, "%d allocations with notes", edited.allocations);
    for (size_t i = 0; i < tune.size(); ++i)
    {
        const double wanted = i == 2 ? 65.0 : i == 5 ? 60.5 : tune[i];
        const double heard = measureMidi (edited.out, sr, (double) i + 0.2, (double) i + 0.7);
        CHECK (std::abs (heard - wanted) < 0.12, "note %d: heard %.2f, wanted %.2f", (int) i, heard, wanted);
    }
    CHECK (std::equal (plain.out.begin(), plain.out.begin() + (long) (1.9 * sr), edited.out.begin()), "the notes before the first edit must not change at all");
    stop (p, host);

    // Off, and stopped although the host goes on calling: as if there were no edits.
    p.setNotesOn (false);
    CHECK (std::abs (measureMidi (play (p, host, song, 2, 3).out, sr, 2.2, 2.7) - tune[2]) < 0.12, "switched off");
    p.setNotesOn (true);
    CHECK (std::abs (measureMidi (play (p, host, song, 2, 3).out, sr, 2.2, 2.7) - 65.0) < 0.12, "switched on");
    stop (p, host);
    {
        Buffer block (2, 256);
        juce::MidiBuffer midi;
        std::vector<float> out (song.size());
        host.playing = false;
        host.position = (int) (2.4 * sr);
        const int latency = p.getLatencySamples();
        for (int pos = (int) (2 * sr); pos + 256 < (int) (3.2 * sr); pos += 256)
        {
            for (int c = 0; c < 2; ++c) block.copyFrom (c, 0, song.data() + pos, 256);
            p.processBlock (block, midi);
            std::copy_n (block.getReadPointer (0), 256, out.begin() + pos - latency);
        }
        CHECK (std::abs (measureMidi (out, sr, 2.2, 2.7) - tune[2]) < 0.12, "live input while the transport stands");
    }

    // A preview is heard at once, in the middle of a note.
    {
        std::vector<ovt::TracePoint> trace (1024);
        p.beginNoteDrag();
        double from = -1, heardAt = -1;
        play (p, host, song, 3, 4, 0, 256, [&] (double t)
        {
            if (from < 0 && t > 3.4)
            {
                auto list = p.notes();
                for (auto& n : list)
                    if (n.start < t && t < n.end) { n.mode = ovt::NoteMode::fixed; n.target = 55.0f; }
                p.previewNotes (list);
                while (p.popTrace (trace.data(), 1024) > 0) {}
                from = t;
            }
            else if (from >= 0 && heardAt < 0)
                for (int i = 0, n = p.popTrace (trace.data(), 1024); i < n; ++i)
                    if (std::abs (trace[(size_t) i].targetMidi - 55.0f) < 0.01f) { heardAt = t; break; }
        });
        CHECK (heardAt > 0 && heardAt - from < 0.06, "a preview is heard after %.0f ms", 1000 * (heardAt - from));
        std::printf ("  a preview reaches the pitch after %.0f ms\n", 1000 * (heardAt - from));
        const int steps = p.undoManager.getUndoDescriptions().size();
        p.endNoteDrag ("Move note", false);
        CHECK (p.undoManager.getUndoDescriptions().size() == steps && noteAt (p, 3.4)->mode == ovt::NoteMode::automatic, "a drag that is given up");
        stop (p, host);
    }

    // What an automatic note is pulled to
    p.setParameter ("key", 0);
    p.setParameter ("scale", 0);
    CHECK (juce::exactlyEqual (p.scaleNote (61.2f), 62.0f) && juce::exactlyEqual (p.scaleNote (60.9f), 60.0f) && juce::exactlyEqual (p.scaleNote (71.9f), 72.0f), "C major");
    p.setParameter ("concerta", 466);
    CHECK (juce::exactlyEqual (p.scaleNote (62.4f), 62.0f) && juce::exactlyEqual (p.scaleNote (61.2f), 60.0f), "a high Concert A: 466 Hz is the A, not the B flat");
}

void testNoteEdits()
{
    if constexpr (! ovt::Processor::hasNotes)
        return;

    const double sr = 48000;
    const auto song = makeSong (sr, tune);
    ovt::Processor p;
    Transport host;
    prepare (p, sr, 512);
    p.setNoteRecording (true);
    play (p, host, song, 0, 8, 0, 512);
    stop (p, host);
    p.setNoteRecording (false);
    p.undoManager.clearUndoHistory();
    const auto start = p.notes();
    HostEar ear (p, P::retune);

    // One history for notes and parameters
    p.setParameter ("retune", 5);
    CHECK (moveNote (p, 1.4, 61), "edit");
    p.setParameter ("retune", 50);
    p.beginNoteDrag();
    for (int i = 0; i < 20; ++i)
    {
        auto list = p.notes();
        list[0].mode = ovt::NoteMode::fixed;
        list[0].target = 50.0f + (float) i * 0.5f;
        p.previewNotes (list);
    }
    CHECK (ear.state == 1, "a preview is no change of the session yet: %d", ear.state);
    p.endNoteDrag ("Drag");
    CHECK (ear.state == 2 && juce::exactlyEqual (p.notes()[0].target, 59.5f), "the end of a drag is");
    CHECK (p.undoManager.getUndoDescriptions() == juce::StringArray ({ "Drag", "Retune Speed", "Move note", "Retune Speed" }), "%s", p.undoManager.getUndoDescriptions().joinIntoString (", ").toRawUTF8());
    const auto end = p.notes();
    CHECK (p.undoManager.undo() && p.notes()[0].mode == ovt::NoteMode::automatic && juce::exactlyEqual (p.parameter ("retune"), 50.0f), "undo 1");
    CHECK (p.undoManager.undo() && juce::exactlyEqual (p.parameter ("retune"), 5.0f) && noteAt (p, 1.4)->mode == ovt::NoteMode::fixed, "undo 2");
    CHECK (p.undoManager.undo() && sameNotes (p.notes(), start) && juce::exactlyEqual (p.parameter ("retune"), 5.0f), "undo 3");
    CHECK (p.undoManager.undo() && juce::exactlyEqual (p.parameter ("retune"), 20.0f) && ! p.undoManager.canUndo(), "undo 4");
    while (p.undoManager.redo()) {}
    CHECK (sameNotes (p.notes(), end) && juce::exactlyEqual (p.parameter ("retune"), 50.0f), "redo");

    // No change, no step
    const int steps = p.undoManager.getUndoDescriptions().size();
    CHECK (! p.editNotes ("x", [] (ovt::NoteList&, std::uint32_t&) { return true; }) && ! p.editNotes ("x", [] (ovt::NoteList& l, std::uint32_t&) { l.clear(); return false; })
           && ! p.editNotes ("x", {}), "nothing done");
    p.beginNoteDrag();
    p.endNoteDrag ("x");
    p.endNoteDrag ("x");
    p.previewNotes ({});
    CHECK (sameNotes (p.notes(), end) && p.undoManager.getUndoDescriptions().size() == steps, "empty drags, and calls without a drag");

    // Nonsense from the caller is repaired.
    CHECK (p.editNotes ("Mess", [] (ovt::NoteList& l, std::uint32_t&)
    {
        ovt::Note n;
        n.start = 1.2; n.end = 3.0; n.target = std::numeric_limits<float>::quiet_NaN(); n.mode = ovt::NoteMode::fixed;
        l.insert (l.begin(), n);
        n.start = 5; n.end = 4;
        l.push_back (n);
        return true;
    }), "mess");
    for (size_t i = 0; i < p.notes().size(); ++i)
        CHECK (p.notes()[i].id != 0 && p.notes()[i].end > p.notes()[i].start && std::isfinite (p.notes()[i].target) && (i == 0 || p.notes()[i].start >= p.notes()[i - 1].end), "note %d", (int) i);
    p.undoManager.undo();
    CHECK (sameNotes (p.notes(), end), "undo of the mess");

    // Undo in the middle of a drag: of the last step. What was dragged so far is gone, and so is the rest of the drag.
    p.beginNoteDrag();
    auto list = p.notes();
    list[3].mode = ovt::NoteMode::asSung;
    p.previewNotes (list);
    p.undoManager.undo();                                    // "Drag"
    CHECK (p.notes()[0].mode == ovt::NoteMode::automatic && p.notes()[3].mode == ovt::NoteMode::automatic, "undo during a drag");
    p.previewNotes (list);
    p.endNoteDrag ("Late");
    CHECK (p.notes()[3].mode == ovt::NoteMode::automatic && p.undoManager.getRedoDescription() == "Drag" && p.undoManager.redo() && sameNotes (p.notes(), end), "the end of that drag");
    p.beginNoteDrag();
    p.previewNotes (list);
    CHECK (p.undoManager.undo(), "undo");
    p.setParameter ("mix", 50);
    p.undoManager.undo();
    CHECK (p.undoManager.redo() && juce::exactlyEqual (p.parameter ("mix"), 50.0f), "parameters after that");
    p.undoManager.undo();

    // Clear, and all of it again
    p.undoManager.clearUndoHistory();
    CHECK (moveNote (p, 4.4, 60), "edit");
    const auto last = p.notes();
    const auto sung = p.sungTake();
    p.clearNotes();
    CHECK (p.notes().empty() && p.sungTake().empty(), "clear");
    p.clearNotes();
    CHECK (p.undoManager.getUndoDescriptions().size() == 2 && p.undoManager.undo() && sameNotes (p.notes(), last) && sameTakes (p.sungTake(), sung), "undo of clear");
    CHECK (p.undoManager.redo() && p.notes().empty() && p.sungTake().empty() && p.undoManager.undo(), "redo of clear");

    // Presets and A/B leave them alone.
    p.loadFactoryPreset (presetIndex ("Hard Tune"));
    p.selectSlot (1);
    p.loadFactoryPreset (0);
    const juce::String name = "plugin test notes 5d1f";
    CHECK (p.saveUserPreset (name).wasOk() && ! ovt::Processor::userPresetDirectory().getChildFile (name + ".ovtpreset").loadFileAsString().contains ("Notes"), "preset file");
    CHECK (p.loadUserPreset (name).wasOk() && p.deleteUserPreset (name).wasOk() && sameNotes (p.notes(), last) && sameTakes (p.sungTake(), sung), "presets and slots");
}

void testNoteRecording()
{
    if constexpr (! ovt::Processor::hasNotes)
        return;

    const double sr = 48000;
    const auto song = makeSong (sr, tune);
    const auto names = [] (ovt::Processor& p) { return p.undoManager.getUndoDescriptions().joinIntoString (","); };

    // The notes must not depend on how often the timer came.
    ovt::Processor once, often;
    Transport hostA, hostB;
    prepare (once, sr, 256);
    prepare (often, sr, 256);
    once.setNoteRecording (true);
    often.setNoteRecording (true);
    play (once, hostA, song, 0, 8);
    stop (once, hostA);
    play (often, hostB, song, 0, 8, 0.23);
    stop (often, hostB);
    CHECK (sameTakes (once.sungTake(), often.sungTake()) && once.notes().size() == often.notes().size(), "%d and %d notes", (int) once.notes().size(), (int) often.notes().size());
    double worst = 0;
    for (size_t i = 0; i < std::min (once.notes().size(), often.notes().size()); ++i)
        worst = std::max ({ worst, std::abs (once.notes()[i].start - often.notes()[i].start), std::abs (once.notes()[i].end - often.notes()[i].end) });
    CHECK (worst < 0.011, "edges differ by %.3f s", worst);

    // Loop: seconds 2 to 5 three times, with a timer in between. The edit made before stays; one step for the whole run.
    auto& p = often;
    Transport& host = hostB;
    CHECK (moveNote (p, 3.4, 66) && moveNote (p, 6.4, 52), "edit");
    p.undoManager.clearUndoHistory();
    CHECK (! p.noteRecording(), "one pass, then Record is off");
    p.setNoteRecording (true);
    for (int round = 0; round < 3; ++round)
    {
        play (p, host, song, 2, 5, 1);
        CHECK (p.noteRecording() == (round == 0), "round %d", round);
    }
    stop (p, host);
    CHECK (p.notes().size() == tune.size() && names (p) == "Record notes", "%d notes, steps: %s", (int) p.notes().size(), names (p).toRawUTF8());
    CHECK (noteAt (p, 3.4)->mode == ovt::NoteMode::fixed && juce::exactlyEqual (noteAt (p, 3.4)->target, 66.0f) && juce::exactlyEqual (noteAt (p, 6.4)->target, 52.0f)
           && noteAt (p, 2.4)->mode == ovt::NoteMode::automatic, "edits survive");
    p.setNoteRecording (false);
    p.setParameter ("retune", 0);
    for (int round = 0; round < 2; ++round)                  // and are heard in every round
    {
        const auto r = play (p, host, song, 2, 5);
        CHECK (std::abs (measureMidi (r.out, sr, 3.2, 3.7) - 66.0) < 0.12 && std::abs (measureMidi (r.out, sr, 4.2, 4.7) - tune[4]) < 0.12, "round %d: %.2f", round, measureMidi (r.out, sr, 3.2, 3.7));
    }
    CHECK (std::abs (measureMidi (play (p, host, song, 3.3, 4).out, sr, 3.42, 3.7) - 66.0) < 0.12, "start in the middle of a note");
    stop (p, host);

    // A piece in the middle again: what is around it stays exactly as it was. Its own place gets the new voice.
    auto other = song;
    const auto higher = makeSong (sr, { 69 });
    std::copy (higher.begin(), higher.end(), other.begin() + (long) (4 * sr));
    const auto old = p.notes();
    p.setNoteRecording (true);
    play (p, host, other, 3.95, 4.93, 0.4);
    stop (p, host);
    CHECK (p.notes().size() == old.size() && noteAt (p, 4.4) != nullptr && std::abs (noteAt (p, 4.4)->sung - 69.0f) < 0.4f, "replaced");
    for (size_t i = 0; i < std::min (old.size(), p.notes().size()); ++i)
        if (i != 4)
            CHECK (sameNotes ({ old[i] }, { p.notes()[i] }), "note %d was touched", (int) i);

    // Two passes and a jump: the second start is a step of its own.
    p.clearNotes();
    p.undoManager.clearUndoHistory();
    p.setNoteRecording (true);
    play (p, host, song, 0, 2, 1);
    play (p, host, song, 5, 7, 1);                            // jump without a stop
    stop (p, host);
    CHECK (p.notes().size() == 4 && names (p) == "Record notes" && ! p.sungTake().recordedAt (3.5) && noteAt (p, 5.4) != nullptr, "jump: %d notes", (int) p.notes().size());
    p.setNoteRecording (true);
    play (p, host, song, 2, 4, 1);
    stop (p, host);
    CHECK (p.notes().size() == 6 && names (p) == "Record notes,Record notes", "%d notes, %s", (int) p.notes().size(), names (p).toRawUTF8());

    // A held note recorded in two halves is one note.
    {
        ovt::Processor h;
        Transport t;
        prepare (h, sr, 256);
        h.setNoteRecording (true);
        play (h, t, song, 0, 1.4);
        stop (h, t);
        CHECK (moveNote (h, 1.2, 63), "edit");
        h.setNoteRecording (true);
        play (h, t, song, 1.4, 3);
        stop (h, t);
        CHECK (h.notes().size() == 3 && noteAt (h, 1.2) != nullptr && noteAt (h, 1.2) == noteAt (h, 1.6) && noteAt (h, 1.6)->mode == ovt::NoteMode::fixed, "%d notes", (int) h.notes().size());
    }

    // An edit ends the recording; what was sung until then is there. A setting does not.
    p.clearNotes();
    p.undoManager.clearUndoHistory();
    p.setNoteRecording (true);
    play (p, host, song, 0, 8, 0.5, 256, [&, k = 0] (double t) mutable
    {
        if (k == 0 && t > 2.7) { ++k; p.setParameter ("retune", 33); CHECK (p.noteRecording(), "a setting is no edit"); }
        if (k == 1 && t > 4.7)
        {
            ++k;
            CHECK (! p.editNotes ("x", [] (ovt::NoteList&, std::uint32_t&) { return false; }) && p.noteRecording(), "neither is nothing");
            const auto id = noteAt (p, 1.4)->id;
            CHECK (moveNote (p, 1.4, 48) && ! p.noteRecording() && noteAt (p, 1.4)->id == id && noteAt (p, 4.4) != nullptr, "edit");
        }
        if (k == 2 && t > 5.2) { ++k; p.setNoteRecording (true); }
        if (k == 3 && t > 7.2) { ++k; p.beginNoteDrag(); CHECK (! p.noteRecording(), "drag"); auto l = p.notes(); l[0].target = 70; l[0].mode = ovt::NoteMode::fixed; p.previewNotes (l); }
        if (k == 4 && t > 7.7) { ++k; p.endNoteDrag ("Drag"); }
    });
    stop (p, host);
    CHECK (names (p) == "Drag,Record notes,Move note,Retune Speed,Record notes", "%s", names (p).toRawUTF8());
    CHECK (p.sungTake().recordedAt (4.6) && ! p.sungTake().recordedAt (5.0) && p.sungTake().recordedAt (6.5) && ! p.sungTake().recordedAt (7.5), "what was recorded");
    const auto complete = p.notes();
    int undone = 0;
    while (p.undoManager.undo()) ++undone;
    CHECK (p.notes().empty() && p.sungTake().empty(), "all undone");
    while (p.undoManager.redo()) {}
    CHECK (sameNotes (p.notes(), complete) && undone == 5, "all done again, %d steps", undone);

    // So does undo, of the recording itself or of a setting, and Clear.
    for (int what = 0; what < 3; ++what)
    {
        p.clearNotes();
        p.undoManager.clearUndoHistory();
        p.setNoteRecording (true);
        play (p, host, song, 0, 4, 0.5, 256, [&, k = 0] (double t) mutable
        {
            if (k++ == 0 || t < 2.95 || ! p.noteRecording()) return;
            if (what == 1) p.setParameter ("retune", 44);
            if (what == 2) p.clearNotes();
            else           CHECK (p.undoManager.undo(), "undo");
        });
        CHECK (! p.noteRecording(), "still recording: %d", what);
        stop (p, host);
        CHECK (what == 1 ? p.notes().size() == 3 : p.notes().empty() && p.sungTake().empty(), "%d: %d notes, %s", what, (int) p.notes().size(), names (p).toRawUTF8());
        if (what == 0) CHECK (p.undoManager.redo() && p.notes().size() == 3 && ! p.noteRecording(), "redo");
    }
    p.clearNotes();
    p.setNoteRecording (true);
    play (p, host, song, 3, 6);
    stop (p, host);

    // Recorded at 48 kHz, played at 96 kHz with other blocks and another mode: times are seconds.
    CHECK (moveNote (p, 5.4, 60), "edit");
    p.setNoteRecording (false);
    p.setParameter ("retune", 0);
    p.setParameter ("quality", 0);
    prepare (p, 96000, 700);
    CHECK (std::abs (measureMidi (play (p, host, makeSong (96000, tune), 5, 6, 0, 700).out, 96000, 5.2, 5.7) - 60.0) < 0.12, "another sample rate");
}

// Recording again must not lose an edit.
void testNotesAgain()
{
    if constexpr (! ovt::Processor::hasNotes)
        return;

    const double sr = 48000;
    const std::vector<double> four { 57, 60, 62, 64 };
    const auto song = makeSong (sr, four);
    const std::vector<float> silent (song.size());
    const auto names = [] (ovt::Processor& p) { return p.undoManager.getUndoDescriptions().joinIntoString (","); };
    const auto state = [] (ovt::Processor& p) { juce::MemoryBlock m; p.getStateInformation (m); return m; };
    const auto record = [&] (ovt::Processor& p, Transport& host, const std::vector<float>& what, double from, double to) { p.setNoteRecording (true); play (p, host, what, from, to, 1); stop (p, host); };

    ovt::Processor p;
    Transport host;
    prepare (p, sr, 256);
    p.setParameter ("retune", 0);
    p.undoManager.clearUndoHistory();
    record (p, host, song, 0, 4);
    CHECK (p.notes().size() == 4 && names (p) == "Record notes", "%d notes", (int) p.notes().size());

    // Record forgotten, two edits while it plays, and then the clip is muted.
    p.setNoteRecording (true);
    play (p, host, song, 0, 4, 0.5, 256, [&, done = false] (double t) mutable { if (t > 3 && ! std::exchange (done, true)) { moveNote (p, 1.4, 65); moveNote (p, 2.4, 55); } });
    stop (p, host);
    const auto edited = p.notes();
    CHECK (noteAt (p, 1.4)->target > 64.9f && noteAt (p, 2.4)->target < 55.1f && names (p).startsWith ("Move note,Move note,Record notes"), "%s", names (p).toRawUTF8());
    CHECK (p.undoManager.undo() && p.undoManager.canRedo(), "undo");
    const auto before = state (p);
    for (int k = 0; k < 2; ++k)
    {
        record (p, host, silent, 0, 4);
        CHECK (state (p) == before && p.undoManager.canRedo() && p.noteRecording(), "a pass without a voice changes nothing, and Record waits for one");
    }
    p.setNoteRecording (false);
    CHECK (p.undoManager.redo() && sameNotes (p.notes(), edited), "not even what can be done again");

    // Undo while it plays: of the last real step.
    p.setNoteRecording (true);
    play (p, host, song, 0, 4, 0.5, 256, [&, k = 0] (double t) mutable
    {
        if (k == 0 && t > 2)   { ++k; moveNote (p, 0.4, 50); CHECK (noteAt (p, 0.4)->mode == ovt::NoteMode::fixed, "moved"); }
        if (k == 1 && t > 2.8) { ++k; CHECK (p.undoManager.getUndoDescription() == "Move note" && p.undoManager.undo() && noteAt (p, 0.4)->mode == ovt::NoteMode::automatic, "undo while playing"); }
    });
    stop (p, host);
    CHECK (noteAt (p, 0.4)->mode == ovt::NoteMode::automatic, "it stays undone");

    // The second half muted: the notes there keep their edit and the recording they were made from. The others are gone if nobody touched them.
    auto half = song;
    std::fill (half.begin() + (long) (1.95 * sr), half.end(), 0.0f);
    record (p, host, half, 0, 4);
    CHECK (p.notes().size() == 3 && sameNotes ({ *noteAt (p, 2.4) }, { edited[2] }) && noteAt (p, 3.4) == nullptr, "%d notes", (int) p.notes().size());
    CHECK (p.sungTake().at (2.4).midi > 61 && ! p.sungTake().recordedAt (3.4), "the recording goes with the notes");
    CHECK (p.undoManager.undo() && p.notes().size() == 4 && p.undoManager.redo() && p.notes().size() == 3 && p.undoManager.undo(), "undo of that");

    // Cut by hand: split with two targets, joined, a border moved, a hole left open.
    auto id = noteAt (p, 1.4)->id;
    p.editNotes ("Split", [&] (ovt::NoteList& l, std::uint32_t& n) { return splitNote (l, id, 1.4, p.sungTake(), n); });
    moveNote (p, 1.2, 60);
    moveNote (p, 1.6, 65);
    const auto a = noteAt (p, 2.4)->id, b = noteAt (p, 3.4)->id;
    p.editNotes ("Join", [&] (ovt::NoteList& l, std::uint32_t&) { return joinNotes (l, a, b, p.sungTake()); });
    id = noteAt (p, 0.4)->id;
    p.editNotes ("Border", [&] (ovt::NoteList& l, std::uint32_t&) { return moveBoundary (l, id, false, 0.5, p.sungTake()); });
    const auto mine = p.notes();
    record (p, host, song, 0, 4);
    CHECK (sameNotes (p.notes(), mine), "the same voice again: %d notes, before %d", (int) p.notes().size(), (int) mine.size());
    p.setNoteRecording (true);
    for (int round = 0; round < 3; ++round) play (p, host, song, 0.9, 3.1, 1);
    stop (p, host);
    CHECK (sameNotes (p.notes(), mine), "a loop over a part of it: %d notes", (int) p.notes().size());
    p.setParameter ("voice", 2);
    record (p, host, song, 0, 4);
    p.setParameter ("voice", 1);
    CHECK (sameNotes (p.notes(), mine), "with another voice type: %d notes", (int) p.notes().size());

    // Another melody in one place: only that is cut anew. The edit goes to the new note.
    record (p, host, makeSong (sr, { 57, 67, 62, 64 }), 0, 4);
    CHECK (p.notes().size() == 3 && sameNotes ({ p.notes()[0], p.notes()[2] }, { mine[0], mine[3] }) && std::abs (p.notes()[1].sung - 67) < 0.4f && p.notes()[1].mode == ovt::NoteMode::fixed
           && ! p.notes()[1].byHand, "only what differs: %d notes", (int) p.notes().size());
    p.undoManager.undo();
    CHECK (sameNotes (p.notes(), mine), "undo");
    {
        ovt::Processor q;
        const auto m = state (p);
        q.setStateInformation (m.getData(), (int) m.getSize());
        CHECK (sameNotes (q.notes(), mine) && ! q.undoManager.canUndo(), "what was cut by hand is stored");

        // A state from before that was: 37 bytes a note
        auto xml = juce::AudioProcessor::getXmlFromBinary (m.getData(), (int) m.getSize());
        juce::MemoryOutputStream full, old;
        juce::Base64::convertFromBase64 (full, xml->getChildByName ("Notes")->getStringAttribute ("list"));
        old.writeInt (37);
        for (size_t i = 4; i + 38 <= full.getDataSize(); i += 38) old.write (static_cast<const char*> (full.getData()) + i, 37);
        xml->getChildByName ("Notes")->setAttribute ("list", juce::Base64::toBase64 (old.getData(), old.getDataSize()));
        juce::MemoryBlock block;
        juce::AudioProcessor::copyXmlToBinary (*xml, block);
        ovt::Processor r;
        r.setStateInformation (block.getData(), (int) block.getSize());
        CHECK (r.notes().size() == mine.size() && ! r.notes()[1].byHand && juce::exactlyEqual (r.notes()[1].target, mine[1].target), "a list without that");
    }

    // A preset of the host replaces the notes: one step back, however many presets were tried.
    {
        const auto sung = p.sungTake();
        ovt::Processor fresh, other;
        other.editNotes ("x", [] (ovt::NoteList& l, std::uint32_t&) { l.push_back ({ 1, 0.0, 1.0 }); return true; });
        const auto empty = state (fresh), foreign = state (other), again = state (p);
        const auto load = [&p] (const juce::MemoryBlock& m) { p.setStateInformation (m.getData(), (int) m.getSize()); };
        load (again);
        CHECK (! p.undoManager.canUndo(), "the same once more is no step");
        load (empty);
        CHECK (p.notes().empty() && names (p) == "Load", "%s", names (p).toRawUTF8());
        load (foreign);
        load (empty);
        std::thread ([&] { load (foreign); }).join();        // and as some hosts do it
        pumpTimers();
        CHECK (p.notes().size() == 1, "loaded elsewhere");
        CHECK (names (p) == "Load" && p.undoManager.undo() && sameNotes (p.notes(), mine) && sameTakes (p.sungTake(), sung), "back to one's own: %s", names (p).toRawUTF8());
        CHECK (p.undoManager.redo() && p.notes().size() == 1 && p.undoManager.undo(), "redo");
        std::thread ([&] { load (empty); }).join();
        p.setNotesOn (true);                                 // the editor takes it over before the timer comes
        CHECK (p.notes().empty(), "taken over by the editor");
        pumpTimers();
        CHECK (names (p) == "Load" && p.undoManager.undo() && sameNotes (p.notes(), mine), "%s", names (p).toRawUTF8());
    }

    // Silence costs no room: one word in 20 seconds, six times.
    {
        ovt::Processor q;
        Transport t;
        prepare (q, sr, 2048);
        q.setNoteRecording (true);
        const auto word = makeSong (sr, { 57 });
        std::vector<float> minute ((size_t) (20 * sr));
        std::copy (word.begin(), word.end(), minute.begin() + (long) (5 * sr));
        for (int i = 0; i < 6; ++i)
        {
            t.origin = (juce::int64) (i * 300 * sr);
            play (q, t, minute, 0, 20, 5, 2048);
        }
        stop (q, t);
        CHECK (q.notes().size() == 6 && q.sungTake().seconds() < 6 * 1.5 && q.sungTake().seconds() > 6 * 1.2 && ! q.recordingFull(), "%d notes, %.1f s kept of 120", (int) q.notes().size(), q.sungTake().seconds());
        CHECK (q.sungTake().recordedAt (4.8) && q.sungTake().recordedAt (6.05) && ! q.sungTake().recordedAt (4.5), "with a margin");
    }

    // 20 minutes used up: nothing is lost, and it says so.
    {
        ovt::SungTake full;
        std::vector<ovt::SungPoint> points;
        for (int i = 0; i < 240000 - 300; ++i) points.push_back ({ 100.0 + i * 0.005, 60.0f, 0.2f });
        full.add (points.data(), (int) points.size());
        ovt::Processor q;
        Transport t;
        prepare (q, sr, 256);
        auto m = state (q);
        auto xml = juce::AudioProcessor::getXmlFromBinary (m.getData(), (int) m.getSize());
        const auto bytes = full.save();
        juce::MemoryOutputStream packed;
        {
            juce::GZIPCompressorOutputStream zip (packed, 6);
            zip.write (bytes.data(), bytes.size());
        }
        auto* e = xml->createNewChildElement ("Notes");
        e->setAttribute ("version", 1);
        e->setAttribute ("take", juce::Base64::toBase64 (packed.getData(), packed.getDataSize()));
        juce::AudioProcessor::copyXmlToBinary (*xml, m);
        q.setStateInformation (m.getData(), (int) m.getSize());
        CHECK (sameTakes (q.sungTake(), full) && ! q.recordingFull(), "almost full");
        q.editNotes ("Notes", [] (ovt::NoteList& l, std::uint32_t&) { l.push_back ({ 1, 3.0, 3.9, 60 }); l.push_back ({ 2, 200.0, 201.0, 60 }); return true; });
        record (q, t, song, 0, 4);
        CHECK (q.recordingFull() && ! q.noteRecording() && noteAt (q, 0.4) != nullptr && noteAt (q, 3.4) != nullptr && noteAt (q, 3.4)->id == 1 && q.sungTake().seconds() <= 1200.0, "full after %.1f s", q.sungTake().seconds());
        q.clearNotes();
        CHECK (! q.recordingFull() && q.undoManager.undo() && q.recordingFull(), "room again, and not");
    }
}

// Edits are paused while something else is sung than what they were made for.
void testNotesFit()
{
    if constexpr (! ovt::Processor::hasNotes)
        return;

    using Fit = ovt::Processor::NotesFit;
    const double sr = 48000;
    const std::vector<double> melody { 57, 60, 62, 64, 59, 57, 65, 60, 62, 55, 57, 60 };
    const auto song = makeSong (sr, melody);
    const auto shifted = [&] (double by) { std::vector<float> s ((size_t) (by * sr)); s.insert (s.end(), song.begin(), song.end()); return s; };
    ovt::Processor p;
    Transport host;
    prepare (p, sr, 256);
    p.setParameter ("retune", 0);
    p.setNoteRecording (true);
    play (p, host, song, 0, 12, 2);
    stop (p, host);
    const auto heard = [&] (const Played& r, double at) { return measureMidi (r.out, sr, at + 0.2, at + 0.7); };
    CHECK (moveNote (p, 1.4, 65) && moveNote (p, 8.4, 50) && moveNote (p, 10.4, 50), "edits");
    const auto mine = p.notes();
    const auto sung = p.sungTake();
    p.undoManager.clearUndoHistory();
    HostEar ear (p, P::retune);

    // The same voice, whatever the settings are, and with a phrase that is new
    for (const auto& [voice, quality] : { std::pair { 1, 0 }, { 1, 1 }, { 1, 2 }, { 0, 1 }, { 2, 1 }, { 3, 0 } })
    {
        p.setParameter ("voice", (float) voice);
        p.setParameter ("quality", (float) quality);
        prepare (p, sr, 256);
        const auto r = play (p, host, song, 0, 5, 1);
        CHECK (p.notesFit() == Fit::fits && r.allocations == 0 && sameTakes (p.sungTake(), sung), "voice type %d, quality %d", voice, quality);
        stop (p, host);
    }
    p.setParameter ("voice", 1);
    p.setParameter ("quality", 1);
    prepare (p, sr, 256);
    auto partly = song;
    const auto fresh = makeSong (sr, { 69, 70, 71 });
    std::copy (fresh.begin(), fresh.end(), partly.begin() + (long) (4 * sr));
    play (p, host, partly, 0, 12, 1, 256, [&] (double) { if (p.notesFit() != Fit::fits) { ++failures; } });
    stop (p, host);
    CHECK (p.notesFit() == Fit::fits, "a new phrase in the middle");

    // A second put in before it
    auto later = shifted (1.0);
    p.undoManager.clearUndoHistory();
    double offAt = 0;
    auto r = play (p, host, later, 0, 13, 1, 256, [&] (double t) { if (offAt <= 0 && p.notesFit() == Fit::off) offAt = t; });
    CHECK (offAt > 3 && offAt < 8, "noticed at %.1f s", offAt);
    CHECK (std::abs (heard (r, 9) - 62.0) < 0.12 && std::abs (heard (r, 11) - 57.0) < 0.12 && std::abs (heard (r, 8) - 60.0) < 0.12, "paused: %.2f %.2f", heard (r, 9), heard (r, 11));
    CHECK (std::abs (p.notesShift() - 1.0) < 0.006, "shift %.3f s", p.notesShift());
    CHECK (sameNotes (p.notes(), mine) && sameTakes (p.sungTake(), sung) && ! p.undoManager.canUndo(), "nothing was changed");
    stop (p, host);
    std::printf ("  moved by 1 s: noticed after %.1f s, shift %.3f s\n", offAt, p.notesShift());

    // A bounce takes the state of the moment: here, and in a copy.
    juce::MemoryBlock paused;
    p.getStateInformation (paused);
    for (int where = 0; where < 2; ++where)
    {
        ovt::Processor copy;
        auto& q = where == 0 ? p : copy;
        if (where == 1) q.setStateInformation (paused.getData(), (int) paused.getSize());
        q.setNonRealtime (true);
        prepare (q, sr, 256);
        const auto off = play (q, host, song, 0, 12, 2);
        CHECK (q.notesFit() == Fit::off && std::abs (heard (off, 1) - 60.0) < 0.12 && std::abs (heard (off, 10) - 57.0) < 0.12, "a bounce decides nothing: %.2f", heard (off, 1));
        stop (q, host);
        q.setNonRealtime (false);
        prepare (q, sr, 256);
    }

    // Fits again by itself, after a while
    r = play (p, host, song, 0, 12, 1);
    CHECK (p.notesFit() == Fit::fits && std::abs (heard (r, 10) - 50.0) < 0.12 && juce::exactlyEqual (p.notesShift(), 0.0), "resumed: %.2f", heard (r, 10));
    stop (p, host);

    // Moved after it: one step, heard at once
    play (p, host, later, 0, 9, 1);
    CHECK (p.notesFit() == Fit::off, "off again");
    stop (p, host);
    ear.state = 0;
    p.shiftNotes (p.notesShift());
    CHECK (p.notesFit() == Fit::fits && ear.state == 1 && p.undoManager.getUndoDescriptions() == juce::StringArray ("Move all notes") && p.notes().size() == mine.size(), "shift");
    CHECK (std::abs (p.notes()[1].start - mine[1].start - 1.0) < 0.006 && p.notes()[1].id == mine[1].id && std::abs (p.sungTake().extent().start - sung.extent().start - 1.0) < 0.006, "take and notes");
    r = play (p, host, later, 0, 13, 1);
    CHECK (std::abs (heard (r, 2) - 65.0) < 0.12 && std::abs (heard (r, 9) - 50.0) < 0.12 && std::abs (heard (r, 1) - 57.0) < 0.12, "the right words: %.2f %.2f", heard (r, 2), heard (r, 9));
    stop (p, host);
    CHECK (p.undoManager.undo() && sameNotes (p.notes(), mine) && sameTakes (p.sungTake(), sung) && p.notesFit() == Fit::off && std::abs (p.notesShift() - 1.0) < 0.006 && p.undoManager.redo() && p.notesFit() == Fit::fits && p.undoManager.undo(), "undo of shift");
    for (double nonsense : { 0.0, 0.001, 1.0e9, std::numeric_limits<double>::quiet_NaN(), -std::numeric_limits<double>::infinity() }) p.shiftNotes (nonsense);
    CHECK (sameNotes (p.notes(), mine) && p.undoManager.canRedo(), "nonsense");

    // Anyway, until there is another take
    p.useNotesAnyway();
    CHECK (p.notesFit() == Fit::fits, "anyway");
    r = play (p, host, later, 0, 13, 1);
    CHECK (p.notesFit() == Fit::fits && std::abs (heard (r, 10) - 50.0) < 0.12, "anyway: %.2f", heard (r, 10));
    stop (p, host);
    {
        juce::MemoryBlock m, n;
        p.getStateInformation (m);
        ovt::Processor q;
        q.setStateInformation (m.getData(), (int) m.getSize());
        q.getStateInformation (n);
        CHECK (m == n, "stored");
    }
    p.setNoteRecording (true);
    play (p, host, song, 0, 4, 0.5);
    stop (p, host);
    play (p, host, later, 0, 9, 1);
    CHECK (p.notesFit() == Fit::off, "a new take is compared again");
    stop (p, host);

    // The preset of another song
    {
        ovt::Processor q;
        const auto other = makeSong (sr, { 57, 57, 57, 57, 57, 57, 57 });
        q.setStateInformation (paused.getData(), (int) paused.getSize());
        q.editNotes ("x", [] (ovt::NoteList& l, std::uint32_t&) { for (auto& n : l) { n.mode = ovt::NoteMode::fixed; n.target = 48; } return true; });
        prepare (q, sr, 256);
        q.useNotesAnyway();
        q.setNotesOn (true);
        const auto m = [&] { juce::MemoryBlock b; q.getStateInformation (b); auto xml = juce::AudioProcessor::getXmlFromBinary (b.getData(), (int) b.getSize()); xml->getChildByName ("Notes")->removeAttribute ("fit"); juce::AudioProcessor::copyXmlToBinary (*xml, b); return b; }();
        q.setStateInformation (m.getData(), (int) m.getSize());
        CHECK (q.notesFit() == Fit::fits, "as loaded");
        r = play (q, host, other, 0, 7, 1);
        CHECK (q.notesFit() == Fit::off && juce::exactlyEqual (q.notesShift(), 0.0) && std::abs (heard (r, 5) - 57.0) < 0.12, "another song: %.2f, shift %.2f", heard (r, 5), q.notesShift());
        stop (q, host);
        q.setPlayHead (nullptr);
    }
    p.setPlayHead (nullptr);
}

// Logic stops calling the plug-in while a track is silent, and never says whether the song goes on meanwhile.
void testNoteGaps()
{
    if constexpr (! ovt::Processor::hasNotes)
        return;

    const double sr = 48000;
    const auto song = makeSong (sr, { 57, 60, 62, 64, 59, 57, 65, 60, 62, 55 });
    const auto gap = [] { for (int i = 0; i < 7; ++i) pumpTimers(); };
    const auto names = [] (ovt::Processor& p) { return p.undoManager.getUndoDescriptions().joinIntoString (","); };
    const auto fresh = [&] (ovt::Processor& p) { prepare (p, sr, 256); p.setParameter ("retune", 0); p.undoManager.clearUndoHistory(); p.setNoteRecording (true); };

    // One pass over several gaps, usable in each of them
    {
        ovt::Processor p;
        Transport host;
        fresh (p);
        play (p, host, song, 0, 3, 1);
        gap();
        CHECK (p.noteRecording() && ! p.hostPlaying() && p.hostSeconds() > 2.8 && p.hostSeconds() < 3.1, "Record %d, line at %.2f", p.noteRecording(), p.hostSeconds());
        CHECK (p.notes().size() == 3 && names (p) == "Record notes", "%d notes in the gap, %s", (int) p.notes().size(), names (p).toRawUTF8());
        juce::MemoryBlock session;
        p.getStateInformation (session);
        ovt::Processor q;
        q.setStateInformation (session.getData(), (int) session.getSize());
        CHECK (sameNotes (p.notes(), q.notes()) && sameTakes (p.sungTake(), q.sungTake()), "saved in the gap");

        play (p, host, song, 5, 7, 1);
        CHECK (p.noteRecording() && p.hostPlaying() && p.hostSeconds() > 6.8, "goes on: line at %.2f", p.hostSeconds());
        gap();
        play (p, host, song, 9, 10, 0.5);
        CHECK (p.noteRecording(), "goes on again");
        stop (p, host);
        CHECK (! p.noteRecording() && p.notes().size() == 6 && names (p) == "Record notes", "%d of 6 notes, %s", (int) p.notes().size(), names (p).toRawUTF8());
        CHECK (p.undoManager.undo() && p.notes().empty() && p.sungTake().empty() && p.undoManager.redo() && p.notes().size() == 6, "one step");
    }

    // Undo and edits in a gap end the pass
    {
        ovt::Processor p;
        Transport host;
        fresh (p);
        play (p, host, song, 0, 3, 1);
        gap();
        CHECK (p.undoManager.undo() && p.notes().empty() && ! p.noteRecording() && p.undoManager.redo() && p.notes().size() == 3, "undo in the gap");
        gap();
        CHECK (p.notes().size() == 3 && ! p.noteRecording(), "stays so");

        p.setNoteRecording (true);
        play (p, host, song, 4, 6, 1);
        gap();
        CHECK (moveNote (p, 4.4, 66) && moveNote (p, 1.4, 55) && ! p.noteRecording() && names (p) == "Move note,Move note,Record notes,Record notes", "edits in the gap: %s", names (p).toRawUTF8());
        const auto r = play (p, host, song, 0, 6, 2);
        CHECK (std::abs (measureMidi (r.out, sr, 4.2, 4.7) - 66.0) < 0.12 && std::abs (measureMidi (r.out, sr, 1.2, 1.7) - 55.0) < 0.12, "and heard: %.2f %.2f", measureMidi (r.out, sr, 4.2, 4.7), measureMidi (r.out, sr, 1.2, 1.7));
        CHECK (p.notes().size() == 5, "%d notes", (int) p.notes().size());
        stop (p, host);
    }

    // The user stopped in the gap, which nobody tells, and plays again: from the recorded place, from before it, or stands when the calls resume.
    for (const char* what : { "back", "before", "stands" })
    {
        ovt::Processor p;
        Transport host;
        fresh (p);
        play (p, host, song, 0, 8, 2);
        stop (p, host);
        CHECK (moveNote (p, 1.4, 55) && moveNote (p, 5.4, 50), "edits");
        p.undoManager.clearUndoHistory();
        const auto before = p.notes();
        p.setNoteRecording (true);
        play (p, host, song, 4, 7, 1);
        gap();
        CHECK (p.noteRecording(), "%s: lit in the gap", what);

        if (juce::String (what) == "back")        play (p, host, song, 5, 6, 0.5);
        else if (juce::String (what) == "before") play (p, host, song, 0, 6, 1);
        else                                      stop (p, host);

        CHECK (! p.noteRecording() && names (p) == "Record notes", "%s: Record %d, %s", what, p.noteRecording(), names (p).toRawUTF8());
        CHECK (p.notes().size() == 8 && noteAt (p, 1.4)->mode == ovt::NoteMode::fixed && juce::exactlyEqual (noteAt (p, 5.4)->target, 50.0f), "%s: the edits stay", what);
        stop (p, host);
        CHECK (p.undoManager.undo() && sameNotes (p.notes(), before), "%s: undo", what);
    }

    // Nobody has sung before the gap
    {
        ovt::Processor p;
        Transport host;
        fresh (p);
        play (p, host, std::vector<float> ((size_t) (2 * sr)), 0, 2, 1);
        gap();
        play (p, host, song, 5, 7, 1);
        stop (p, host);
        CHECK (p.notes().size() == 2 && ! p.noteRecording(), "a silent start: %d notes", (int) p.notes().size());
    }
}

// A loop whose first round began inside a word: one word, one note.
void testNoteSeam()
{
    if constexpr (! ovt::Processor::hasNotes)
        return;

    const double sr = 48000;
    const auto song = makeSong (sr, { 57, 60, 62, 64 });

    // And where the pitch changes there without a rest, two
    auto bound = song;
    for (size_t i = 0, n = (size_t) sr; i < n; ++i)                       // from 60 to 62 at 2.0 s, phase continuous enough for a voice
        bound[n + i] = 0.3f * (float) std::sin (juce::MathConstants<double>::twoPi * 261.626 * (double) i / sr);
    for (size_t i = 0, n = (size_t) (0.85 * sr); i < n; ++i)
        bound[(size_t) (2 * sr) + i] = 0.3f * (float) std::sin (juce::MathConstants<double>::twoPi * 293.665 * (double) i / sr);

    for (const auto& [from, voice, notes] : { std::tuple { 2.5, &song, 4 }, { 2.2, &song, 4 }, { 2.7, &song, 4 }, { 1.3, &song, 4 }, { 1.95, &song, 4 }, { 2.0, &bound, 4 } })
    {
        ovt::Processor p;
        Transport host;
        prepare (p, sr, 512);
        p.setNoteRecording (true);
        play (p, host, *voice, from, 4, 0.7, 512);
        play (p, host, *voice, 0, 4, 0.7, 512);
        CHECK (! p.noteRecording(), "from %.2f s: ends after one round", from);
        stop (p, host);
        CHECK ((int) p.notes().size() == notes, "from %.2f s: %d notes, %d sung", from, (int) p.notes().size(), notes);
        CHECK (p.undoManager.getUndoDescriptions().size() >= 1 && p.undoManager.getUndoDescription() == "Record notes", "one step");
    }
}

// Short loops, and a voice that was moved to where nothing was recorded
void testNotesMoved()
{
    if constexpr (! ovt::Processor::hasNotes)
        return;

    using Fit = ovt::Processor::NotesFit;
    const double sr = 48000;
    const auto song = makeSong (sr, { 57, 60, 62, 64, 59, 57, 65, 60, 62, 55, 57, 60 });
    const auto shifted = [&] (double by) { std::vector<float> s ((size_t) (by * sr)); s.insert (s.end(), song.begin(), song.end()); return s; };
    juce::MemoryBlock session, paused;
    Transport host;
    {
        ovt::Processor p;
        prepare (p, sr, 512);
        p.setParameter ("retune", 0);
        p.setNoteRecording (true);
        play (p, host, song, 0, 12, 2, 512);
        stop (p, host);
        CHECK (moveNote (p, 1.4, 65), "edit");
        p.getStateInformation (session);
        play (p, host, shifted (1), 0, 9, 1, 512);
        stop (p, host);
        CHECK (p.notesFit() == Fit::off, "paused");
        p.getStateInformation (paused);
    }
    // Loops until the verdict is `wanted`; the number of rounds, or -1.
    const auto loop = [&] (const juce::MemoryBlock& from, const std::vector<float>& voice, double start, double length, Fit wanted, int rounds)
    {
        ovt::Processor p;
        p.setStateInformation (from.getData(), (int) from.getSize());
        prepare (p, sr, 512);
        int found = -1;
        for (int i = 0; i < rounds && found < 0; ++i)
        {
            play (p, host, voice, start, start + length, 1, 512);
            if (p.notesFit() == wanted) found = i + 1;
        }
        p.setPlayHead (nullptr);
        return found;
    };
    for (double length : { 1.0, 2.0, 3.0 })
    {
        const int back = loop (paused, song, 1, length, Fit::fits, 12), still = loop (paused, shifted (1), 2, length, Fit::fits, 7);
        CHECK (back > 0 && back * length < 9, "loop of %.0f s, moved back: works after %d rounds", length, back);
        CHECK (still < 0, "loop of %.0f s, still moved: %d", length, still);
        CHECK (loop (session, song, 1, length, Fit::off, (int) (9 / length)) < 0, "loop of %.0f s, the right voice", length);
        std::printf ("  loop of %.0f s: goes on after %d rounds\n", length, back);
    }
    for (double length : { 2.0, 3.0 })
    {
        const int off = loop (session, shifted (1), 2, length, Fit::off, 12);
        CHECK (off > 0, "loop of %.0f s, moved voice: not noticed", length);
        std::printf ("  loop of %.0f s: a moved voice is noticed after %d rounds\n", length, off);
    }

    // Moved behind everything
    {
        ovt::Processor p;
        p.setStateInformation (session.getData(), (int) session.getSize());
        prepare (p, sr, 512);
        const auto late = shifted (20);
        double at = 0;
        play (p, host, late, 20, 32, 1, 512, [&] (double t) { if (at <= 0 && p.notesFit() == Fit::off) at = t - 20; });
        CHECK (at > 0 && at < 9 && std::abs (p.notesShift() - 20.0) < 0.006, "moved by 20 s: noticed after %.1f s, shift %.3f", at, p.notesShift());
        stop (p, host);
        juce::MemoryBlock m;
        p.getStateInformation (m);
        ovt::Processor copy;
        copy.setStateInformation (m.getData(), (int) m.getSize());
        CHECK (copy.notesFit() == Fit::off && std::abs (copy.notesShift() - 20.0) < 0.006, "stored");
        CHECK (std::abs (measureMidi (play (p, host, song, 0, 3, 0.5, 512).out, sr, 1.2, 1.7) - 65.0) < 0.12, "what is sung in the old place keeps its edit");
        stop (p, host);
        CHECK (p.notesFit() == Fit::fits, "and takes the question back");
        copy.shiftNotes (copy.notesShift());
        prepare (copy, sr, 512);
        const double heard = measureMidi (play (copy, host, late, 20, 23, 0.5, 512).out, sr, 21.2, 21.7);
        CHECK (copy.notesFit() == Fit::fits && std::abs (heard - 65.0) < 0.12, "moved along: %.2f", heard);
        copy.setPlayHead (nullptr);
        std::printf ("  moved by 20 s: noticed after %.1f s\n", at);
    }

    // A new part behind it is no reason to ask, not even with the same tune sung once more
    auto more = makeSong (sr, { 60, 57, 62, 62, 65, 55, 64, 60, 57, 59, 64, 65 });
    CHECK (loop (session, [&] { std::vector<float> s ((size_t) (20 * sr)); s.insert (s.end(), more.begin(), more.end()); return s; }(), 20, 12, Fit::off, 1) < 0, "a new part");
}

void testNoteBounce()
{
    if constexpr (! ovt::Processor::hasNotes)
        return;

    // Faster than real time, and the message thread does not get a chance: longer than the engine's buffer.
    std::vector<double> melody;
    for (int i = 0; i < 80; ++i) melody.push_back (tune[(size_t) i % tune.size()]);
    const auto song = makeSong (44100, melody);
    ovt::Processor p;
    Transport host;
    prepare (p, 44100, 1024);
    p.setNonRealtime (true);
    prepare (p, 44100, 1024);
    p.setParameter ("retune", 0);
    p.setNoteRecording (true);
    const auto r = play (p, host, song, 0, 80, 0, 1024);
    prepare (p, 44100, 1024);                                // some hosts prepare again at once
    p.setNonRealtime (false);
    stop (p, host);
    CHECK (framesIn (p.sungTake(), 0.1, 79.9) >= 15958, "%d of 15960 frames", framesIn (p.sungTake(), 0.1, 79.9));
    CHECK (p.notes().size() == melody.size(), "%d notes of %d", (int) p.notes().size(), (int) melody.size());
    std::printf ("  80 s in %.1f s: %d frames, %d notes\n", r.seconds, framesIn (p.sungTake(), 0, 80), (int) p.notes().size());

    // The bounce hears the edits from its first block on, also right after the session was loaded on the host's own thread.
    p.setNoteRecording (false);
    CHECK (moveNote (p, 0.4, 62), "edit");
    juce::MemoryBlock session, again;
    p.getStateInformation (session);
    ovt::Processor q;
    q.setNonRealtime (true);
    prepare (q, 44100, 1024);
    Played bounce;
    std::thread worker ([&]
    {
        q.setStateInformation (session.getData(), (int) session.getSize());
        q.getStateInformation (again);
        bounce = play (q, host, song, 0, 1.5, 0, 1024);
    });
    worker.join();
    CHECK (std::abs (measureMidi (bounce.out, 44100, 0.2, 0.7) - 62.0) < 0.12, "heard %.2f", measureMidi (bounce.out, 44100, 0.2, 0.7));
    CHECK (again == session, "saved again before the message thread has seen it");
    pumpTimers();
    CHECK (sameNotes (q.notes(), p.notes()) && sameTakes (q.sungTake(), p.sungTake()), "handed over to the message thread");
}

void testNoteHosts()
{
    if constexpr (! ovt::Processor::hasNotes)
        return;

    using Kind = Transport::Kind;
    const double sr = 48000;
    const auto song = makeSong (sr, { 57, 59, 60 });

    for (auto [kind, usable] : { std::pair { Kind::samples, true }, std::pair { Kind::seconds, true }, std::pair { Kind::nothing, false },
                                 std::pair { Kind::noTime, false }, std::pair { Kind::garbage, false } })
    {
        ovt::Processor p;
        Transport host;
        host.kind = kind;
        prepare (p, sr, 256);
        p.setNoteRecording (true);
        play (p, host, song, 0, 3, 1);
        CHECK (p.hostGivesTime() == usable && p.sungTake().empty() != usable && (p.hostSeconds() >= 0.0) == usable, "kind %d", (int) kind);
        stop (p, host);
        CHECK ((p.notes().size() == 3) == usable, "kind %d: %d notes", (int) kind, (int) p.notes().size());
    }

    ovt::Processor p;
    Transport host;
    prepare (p, sr, 256);
    render (p, { song.begin(), song.begin() + 4800 }, fixed (256));
    CHECK (! p.hostGivesTime() && ! p.hostPlaying(), "no play head at all");
    p.setPlayHead (&host);
    stop (p, host);
    CHECK (p.hostGivesTime(), "a host that stands");
    p.setNoteRecording (true);

    // Plays, but the position stands still; runs without ever saying that it plays (a stand-alone player).
    for (bool playing : { true, false })
    {
        host.playing = playing;
        host.position = 5000;
        render (p, song, fixed (256), {}, [&] (int pos) { if (! playing) host.position = pos; });
        CHECK (! p.hostGivesTime(), "useless position, playing: %d", playing);
        stop (p, host);
    }
    CHECK (p.sungTake().extent().end < 1.0, "recorded at a position that stands still");
    p.setNoteRecording (false);

    // A count-in: the timeline begins before zero.
    p.clearNotes();
    p.setNoteRecording (true);
    p.setParameter ("retune", 0);
    host.origin = (int) (-1.95 * sr);
    double lowest = 1;
    play (p, host, song, 0, 3, 1, 256, [&] (double) { lowest = std::min (lowest, p.hostSeconds()); });
    stop (p, host);
    CHECK (p.notes().size() == 3 && p.notes()[0].start < -1.8 && lowest >= 0.0, "count-in: %d notes, lowest position %g", (int) p.notes().size(), lowest);
    CHECK (moveNote (p, -1.5, 60), "edit");
    p.setNoteRecording (false);
    CHECK (std::abs (measureMidi (play (p, host, song, 0, 1).out, sr, 0.2, 0.7) - 60.0) < 0.12, "a note in the count-in");
    stop (p, host);
    host.origin = 0;

    // Logic: no more calls after a stop.
    p.clearNotes();
    p.setNoteRecording (true);
    play (p, host, song, 0, 2, 1);
    CHECK (p.hostPlaying(), "plays");
    for (int i = 0; i < 8; ++i) pumpTimers();
    CHECK (! p.hostPlaying() && p.notes().size() == 2 && p.undoManager.getUndoDescription() == "Record notes", "asleep");
    play (p, host, song, 2, 2.2);
    CHECK (p.hostPlaying(), "awake");
    play (p, host, song, 0, 1);
    p.setPlayHead (nullptr);
}

void testNoteSession()
{
    if constexpr (! ovt::Processor::hasNotes)
        return;

    const double sr = 48000;
    const auto song = makeSong (sr, tune);
    juce::MemoryBlock blank, session, again;
    ovt::Processor p;
    p.getStateInformation (blank);
    Transport host;
    prepare (p, sr, 512);
    p.setNoteRecording (true);
    play (p, host, song, 0, 8, 0, 512);
    stop (p, host);
    CHECK (moveNote (p, 2.4, 65.25f), "edit");
    CHECK (p.editNotes ("Settings", [] (ovt::NoteList& l, std::uint32_t&) { l[4].mode = ovt::NoteMode::asSung; l[5].retuneMs = 12.5f; l[5].vibrato = -0.5f; return true; }), "edit");
    p.setNotesOn (false);
    p.getStateInformation (session);

    const auto load = [] (ovt::Processor& to, const juce::MemoryBlock& m) { to.setStateInformation (m.getData(), (int) m.getSize()); };
    ovt::Processor q;
    q.setNoteRecording (true);
    load (q, session);
    CHECK (sameNotes (q.notes(), p.notes()) && sameTakes (q.sungTake(), p.sungTake()) && ! q.notesOn() && ! q.noteRecording(), "round trip");
    q.getStateInformation (again);
    CHECK (again == session, "state is not stable");
    CHECK (! q.undoManager.canUndo(), "loading is no step");
    CHECK (moveNote (q, 0.4, 50) && std::none_of (p.notes().begin(), p.notes().end(), [&] (const ovt::Note& n) { return n.id == 0; }), "edit after loading");
    const auto kept = q.notes();

    // A session from before there were notes, or without any: empties them. The other way round, 1.1.0 reads what it knows.
    const auto xmlOf = [] (const juce::MemoryBlock& m) { return juce::AudioProcessor::getXmlFromBinary (m.getData(), (int) m.getSize()); };
    CHECK (xmlOf (blank)->getChildByName ("Notes") == nullptr, "a session without notes looks as it always did");
    load (q, blank);
    CHECK (q.notes().empty() && q.sungTake().empty() && q.notesOn(), "an old session");
    q.undoManager.undo();
    CHECK (sameNotes (q.notes(), kept) && sameTakes (q.sungTake(), p.sungTake()) && q.undoManager.redo() && q.notes().empty(), "the notes it has replaced come back");
    auto xml = xmlOf (session);
    CHECK (xml->getIntAttribute ("version") == 1 && xml->getChildByName ("Notes") != nullptr && xml->getNumChildElements() == xmlOf (blank)->getNumChildElements() + 1, "one more element, nothing else");

    // Damaged: what cannot be read is left out.
    std::mt19937 rng (4);
    const auto take = xml->getChildByName ("Notes")->getStringAttribute ("take"), list = xml->getChildByName ("Notes")->getStringAttribute ("list");
    const auto mangle = [&rng] (juce::String s)
    {
        const auto at = [&] { return std::uniform_int_distribution<int> (0, s.length() - 1) (rng); };
        if (rng() % 2 == 0) return s.substring (0, at());
        for (int i = 0; i < 1 + (int) (rng() % 4); ++i) { const int k = at(); s = s.substring (0, k) + juce::String::charToString ((juce::juce_wchar) "AZaz09+/=!"[rng() % 10]) + s.substring (k + 1); }
        return s;
    };
    for (int k = 0; k < 400; ++k)
    {
        auto* e = xml->getChildByName ("Notes");
        e->setAttribute ("take", k % 2 == 0 ? mangle (take) : take);
        e->setAttribute ("list", k % 3 != 0 ? mangle (list) : list);
        juce::AudioProcessor::copyXmlToBinary (*xml, again);
        load (q, again);
        double last = -1.0e9;
        for (const auto& n : q.notes())
        {
            CHECK (n.start >= last && n.end > n.start && std::isfinite (n.sung) && n.target >= 0 && n.target <= 128 && std::abs (n.vibrato) <= 1 && n.retuneMs <= 400, "damaged list %d", k);
            last = n.end;
        }
    }
    load (q, session);
    for (int k = 0; k < 300; ++k)
    {
        auto bad = session;
        bad.setSize ((size_t) std::uniform_int_distribution<int> (0, (int) session.getSize()) (rng));
        load (q, bad);
    }
    {
        // A few bytes that unpack to 200 MB
        juce::MemoryOutputStream packed;
        {
            juce::GZIPCompressorOutputStream zip (packed, 9);
            const std::vector<char> zeros (1 << 20);
            for (int i = 0; i < 200; ++i) zip.write (zeros.data(), zeros.size());
        }
        xml->getChildByName ("Notes")->setAttribute ("take", juce::Base64::toBase64 (packed.getData(), packed.getDataSize()));
        juce::AudioProcessor::copyXmlToBinary (*xml, again);
        const auto t0 = std::chrono::steady_clock::now();
        load (q, again);
        const double ms = std::chrono::duration<double, std::milli> (std::chrono::steady_clock::now() - t0).count();
        CHECK (q.sungTake().empty(), "bomb");
        std::printf ("  a take that unpacks to 200 MB is given up after %.0f ms\n", ms);
    }

    // Ten minutes with 1500 notes: hosts ask for the state often.
    ovt::SungTake longTake;
    std::vector<ovt::SungPoint> points;
    std::normal_distribution<float> gauss;
    ovt::NoteList many;
    for (int i = 0; i < 120000; ++i)
    {
        const double t = i * 0.005;
        const bool voiced = std::fmod (t, 0.4) < 0.3;
        points.push_back ({ t, voiced ? 57.0f + (float) ((i / 80) % 7) + 0.4f * std::sin ((float) t * 33.0f) + 0.05f * gauss (rng) : -1.0f, voiced ? 0.2f + 0.05f * gauss (rng) : 0.001f });
        if (i % 80 == 0) many.push_back ({ (std::uint32_t) i / 80 + 1, t, t + 0.3, 57.0f + (float) ((i / 80) % 7), ovt::NoteMode::fixed, 60.0f, -1.0f, 0.0f });
    }
    longTake.add (points.data(), (int) points.size());
    const auto raw = longTake.save();
    juce::MemoryOutputStream packed;
    {
        juce::GZIPCompressorOutputStream zip (packed, 6);
        zip.write (raw.data(), raw.size());
    }
    xml->getChildByName ("Notes")->setAttribute ("take", juce::Base64::toBase64 (packed.getData(), packed.getDataSize()));
    juce::AudioProcessor::copyXmlToBinary (*xml, again);
    const auto clock = [] (const std::function<void()>& f)
    {
        const auto t0 = std::chrono::steady_clock::now();
        f();
        return std::chrono::duration<double, std::milli> (std::chrono::steady_clock::now() - t0).count();
    };
    const double loading = clock ([&] { load (q, again); });
    CHECK (sameTakes (q.sungTake(), longTake), "long take");
    q.editNotes ("Many", [&] (ovt::NoteList& l, std::uint32_t&) { l = many; return true; });
    const double first = clock ([&] { q.getStateInformation (again); });
    double next = 1.0e9, edit = 1.0e9;
    for (int i = 0; i < 5; ++i)
    {
        next = std::min (next, clock ([&] { q.getStateInformation (again); }));
        edit = std::min (edit, clock ([&] { moveNote (q, 300.1, 50.0f + (float) i); }));
    }
    std::printf ("  10 min, %d notes: state %.0f kB, save %.1f ms the first time, then %.1f ms, load %.1f ms, one edit %.2f ms\n",
                 (int) q.notes().size(), (double) again.getSize() / 1000.0, first, next, loading, edit);
   #if ! defined (__SANITIZE_ADDRESS__) && ! defined (__SANITIZE_THREAD__)
    CHECK (next < 60.0, "saving takes %.1f ms", next);
   #endif
}

// Objects handed to the audio thread: how many live, and who frees them.
struct Counted
{
    explicit Counted (int v) : value (v) { ++alive; }
    ~Counted()                           { value = -1; --alive; if (armed) ++freedByAudio; }
    int value;
    static inline std::atomic<int> alive { 0 }, freedByAudio { 0 };
};

void testNoteThreads()
{
    {
        // No audio, then a thread that stops for good in the middle of it
        ovt::MapExchange<Counted> x;
        const auto audio = [&x] { const Armed a; x.update ([] (const Counted*) {}); return x.current() != nullptr ? x.current()->value : 0; };
        for (int i = 1; i < 100; ++i) x.publish (std::make_unique<const Counted> (i));
        CHECK (Counted::alive == 1 && audio() == 99, "%d alive", Counted::alive.load());
        for (int i = 100; i < 200; ++i)
        {
            x.publish (std::make_unique<const Counted> (i));
            if (i % 3 != 0) CHECK (audio() == i, "the newest one at once");
        }
        for (int i = 200; i < 300; ++i) x.publish (std::make_unique<const Counted> (i));
        CHECK (Counted::alive <= 3, "%d alive", Counted::alive.load());

        std::atomic<bool> done { false };
        std::atomic<int> seen { 0 };
        std::thread thread ([&]
        {
            int last = 0;
            while (! done)
            {
                const int v = audio();
                if (v < last) ++failures;                    // freed (-1), or older than before
                last = v;
                ++seen;
            }
        });
        for (int i = 300; i < 200000; ++i) x.publish (std::make_unique<const Counted> (i));
        done = true;
        thread.join();
        CHECK (audio() == 199999 && Counted::alive <= 4 && Counted::freedByAudio == 0, "%d alive, %d freed by the audio thread", Counted::alive.load(), Counted::freedByAudio.load());
    }
    CHECK (Counted::alive == 0, "%d left", Counted::alive.load());

    if constexpr (! ovt::Processor::hasNotes)
        return;

    // Everything at once: audio with loops, stops and new settings, the editor, a host that saves and loads elsewhere.
    const double sr = 48000;
    const auto song = makeSong (sr, tune);
    ovt::Processor p;
    prepare (p, sr, 256);
    juce::MemoryBlock session;
    {
        Transport host;
        p.setNoteRecording (true);
        play (p, host, song, 0, 8, 0, 256);
        stop (p, host);
        p.getStateInformation (session);
    }
    Transport host;
    std::atomic<bool> done { false };
    std::atomic<int> allocated { 0 }, states { 0 }, blocks { 0 };
    std::thread audio ([&]
    {
        std::mt19937 rng (1);
        while (! done)
        {
            const double from = (double) (rng() % 7);
            const auto r = play (p, host, song, from, from + 0.1, 0, 1 + (int) (rng() % 512));
            allocated += r.allocations;
            CHECK (std::isfinite (peakOf (r.out)) && peakOf (r.out) < 4.0f, "output");
            if (rng() % 3 == 0) stop (p, host, false);
            ++blocks;
        }
    });
    std::thread saver ([&]
    {
        while (! done)
        {
            juce::MemoryBlock m;
            p.getStateInformation (m);
            if (++states % 7 == 0) p.setStateInformation (session.getData(), (int) session.getSize());
            p.hostSeconds();
            std::this_thread::sleep_for (std::chrono::milliseconds (3));
        }
    });

    std::mt19937 rng (2);
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds (4);
    int edits = 0;
    while (std::chrono::steady_clock::now() < end)
    {
        juce::Timer::callPendingTimersSynchronously();
        const double t = (double) (rng() % 80) / 10.0;
        switch (rng() % 12)
        {
            case 0: case 1: case 2: edits += moveNote (p, t, 50.0f + (float) (rng() % 20)) ? 1 : 0; break;
            case 3: p.beginNoteDrag(); break;
            case 4: case 5: { auto l = p.notes(); for (auto& n : l) n.target += 0.01f; p.previewNotes (l); break; }
            case 6: p.endNoteDrag ("Drag", rng() % 2 == 0); break;
            case 7: p.undoManager.undo(); break;
            case 8: p.undoManager.redo(); break;
            case 9: p.setNoteRecording (rng() % 3 != 0); break;
            case 10: p.setNotesOn (rng() % 2 == 0); p.setParameter ("retune", (float) (rng() % 100)); break;
            default: if (rng() % 10 == 0) p.clearNotes(); break;
        }
        std::this_thread::sleep_for (std::chrono::microseconds (rng() % 1500));
    }
    done = true;
    audio.join();
    saver.join();
    CHECK (allocated == 0, "%d allocations", allocated.load());
    std::printf ("  %d pieces played, %d states saved, %d edits\n", blocks.load(), states.load(), edits);
    p.setPlayHead (nullptr);
}

#if JUCE_LINUX || JUCE_BSD
//==================================================================================================
// JUCE's VST3 wrapper runs timers on a thread of its own there while no editor is open, and the host closes the plug-in on another one.
// Many instances with staggered ages and moving parameters, so that some are closed in the middle of a timer callback.
void testClosing()
{
    std::atomic<bool> done { false };
    std::minstd_rand random (1);
    int closed = 0;

    // With notes: loaded on the host's thread, taken over by a timer. Nothing in the MIDI variant.
    juce::MemoryBlock session;
    {
        ovt::Processor p;
        p.editNotes ("Notes", [] (ovt::NoteList& l, std::uint32_t&)
        {
            for (int i = 0; i < 200; ++i) l.push_back ({ (std::uint32_t) i + 1, i * 0.5, i * 0.5 + 0.4, 60.0f, ovt::NoteMode::fixed, 62.0f });
            return true;
        });
        p.getStateInformation (session);
    }

    std::thread host ([&]
    {
        const auto end = juce::Time::getMillisecondCounter() + 4000;
        while (juce::Time::getMillisecondCounter() < end)
        {
            std::vector<std::unique_ptr<ovt::Processor>> open;
            for (int i = 0; i < 12; ++i)
            {
                open.push_back (std::make_unique<ovt::Processor>());
                open.back()->uiChanges.sendChangeMessage();
                if (i % 3 == 0) open.back()->setStateInformation (session.getData(), (int) session.getSize());
                std::this_thread::sleep_for (std::chrono::microseconds (3700));
            }
            while (! open.empty())
            {
                // Changed parameters are what the timers have most work with.
                const auto until = std::chrono::steady_clock::now() + std::chrono::microseconds (random() % 12000);
                do
                    for (auto* q : open.front()->getParameters())
                        q->setValueNotifyingHost ((float) (random() % 1001) / 1000.0f);
                while (std::chrono::steady_clock::now() < until);

                open.erase (open.begin());
                ++closed;
            }
        }
        done = true;
    });

    while (! done)
        if (! juce::detail::dispatchNextMessageOnSystemQueue (true))
            juce::Thread::sleep (1);

    host.join();
    CHECK (closed > 100, "only %d instances", closed);
}
#endif
} // namespace

//==================================================================================================
int main (int argc, char** argv)
{
    // Progress should be readable up to a crash. Windows has no line buffering and aborts on a buffer size of 0.
   #if JUCE_WINDOWS
    std::setvbuf (stdout, nullptr, _IONBF, 0);
   #else
    std::setvbuf (stdout, nullptr, _IOLBF, 0);
   #endif
    const juce::ScopedJuceInitialiser_GUI juceRuntime;

    const std::pair<const char*, void (*)()> tests[] {
        { "parameters", testParameters }, { "layouts", testLayouts },         { "rates", testRatesAndBlocks }, { "latency", testLatency },
        { "bypass", testBypass },         { "state", testState },             { "programs", testPrograms },    { "vst3programs", testVst3Programs },
        { "reset", testReset },           { "tail", testTail },               { "userpresets", testUserPresets },
        { "editing", testEditing },       { "keylink", testKeyLink },       { "auto", testAuto },       { "fuzz", testFuzz },               { "midi", testMidiTiming },      { "editorside", testEditorSide },
        { "notes", testNotes },           { "noteedits", testNoteEdits },     { "noterecording", testNoteRecording }, { "notebounce", testNoteBounce },
        { "notesagain", testNotesAgain }, { "notesfit", testNotesFit },
        { "notegaps", testNoteGaps },     { "noteseam", testNoteSeam },       { "notesmoved", testNotesMoved },
        { "notehosts", testNoteHosts },   { "notesession", testNoteSession }, { "notethreads", testNoteThreads },
       #if JUCE_LINUX || JUCE_BSD
        { "closing", testClosing },
       #endif
    };

    std::printf ("%s, MIDI variant: %s\n", JucePlugin_Name, ovt::Processor::isMidiVariant ? "yes" : "no");

    for (auto& [name, run] : tests)
    {
        if (argc > 1 && std::string (argv[1]) != name)
            continue;

        const int before = failures;
        std::printf ("[%s]\n", name);
        run();
        std::printf ("[%s] %s\n", name, failures == before ? "ok" : "FAILED");
    }

    std::printf ("%d failure(s)\n", failures);
    return failures == 0 ? 0 : 1;
}
