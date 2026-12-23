// Tests of the plugin shell with the real engine behind it. Built once per variant (see the root CMakeLists.txt).
// Usage: plugin_test [name of a single test]. Exit code 0 = everything passed.
#include "../plugin/processor/Processor.h"
#include "../plugin/processor/Parameters.h"
#include "../plugin/processor/Presets.h"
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

#if JUCE_LINUX || JUCE_BSD
//==================================================================================================
// JUCE's VST3 wrapper runs timers on a thread of its own there while no editor is open, and the host closes the plug-in on another one.
// Many instances with staggered ages and moving parameters, so that some are closed in the middle of a timer callback.
void testClosing()
{
    std::atomic<bool> done { false };
    std::minstd_rand random (1);
    int closed = 0;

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
