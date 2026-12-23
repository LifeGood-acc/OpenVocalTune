// Tests of "OVT Key" and of the link that carries a key to the tuner, also between processes.
// Usage: key_plugin_test [name of a single test]. Exit code 0 = everything passed.
#include "../plugin/keyplugin/KeyProcessor.h"
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>
#include <random>
#include <thread>

//==================================================================================================
// Allocation counter, armed only while processing (same as in plugin_test.cpp).
namespace
{
thread_local bool armed = false;
thread_local int  allocations = 0;
inline void countAllocation() noexcept   { if (armed) ++allocations; }
}

// A system clock that can be set, for this process only.
#if defined (__linux__)
 #include <sys/syscall.h>
 #include <sys/time.h>
 #include <time.h>
 #include <unistd.h>
 #define CLOCK_CAN_BE_SET 1

namespace { std::atomic<long> clockShiftSeconds { 0 }; }

extern "C" int clock_gettime (clockid_t id, timespec* t) noexcept
{
    const auto result = (int) syscall (SYS_clock_gettime, id, t);
    if (result == 0 && id == CLOCK_REALTIME) t->tv_sec += clockShiftSeconds.load();
    return result;
}

extern "C" int gettimeofday (timeval* t, void*) noexcept
{
    timespec s {};
    const int result = clock_gettime (CLOCK_REALTIME, &s);
    t->tv_sec = s.tv_sec;
    t->tv_usec = s.tv_nsec / 1000;
    return result;
}
#endif

#if defined (__GLIBC__) && ! defined (__SANITIZE_ADDRESS__) && ! defined (__SANITIZE_THREAD__)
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
#else
void* operator new (size_t n)                     { countAllocation(); if (auto* p = std::malloc (n)) return p; throw std::bad_alloc(); }
void  operator delete (void* p) noexcept          { if (p != nullptr) countAllocation(); std::free (p); }
void  operator delete (void* p, size_t) noexcept  { if (p != nullptr) countAllocation(); std::free (p); }
#endif

//==================================================================================================
namespace
{
using Buffer = juce::AudioBuffer<float>;
using State  = ovt::KeyProcessor::FileJob::State;
using Clock  = std::chrono::steady_clock;

int failures = 0;

#define CHECK(condition, ...) \
    do { if (! (condition)) { ++failures; std::printf ("  FAIL %s:%d  %s  ", "key_plugin_test.cpp", __LINE__, #condition); \
         std::printf (__VA_ARGS__); std::printf ("\n"); } } while (false)

double since (Clock::time_point t)   { return std::chrono::duration<double> (Clock::now() - t).count(); }

// i - VI - iv - V in a minor key (root = pitch class) with bass and a noise hi-hat: 4 bars of 2 s, looped.
Buffer makeBeat (double sr, double seconds, int root, double tuningCents = 0.0)
{
    const int n = (int) (sr * seconds);
    Buffer b (2, n);
    b.clear();
    const int chords[4][3] { { 0, 3, 7 }, { 8, 12, 15 }, { 5, 8, 12 }, { 7, 11, 14 } };
    std::mt19937 rng (7);
    std::uniform_real_distribution<float> noise (-1.0f, 1.0f);

    for (int i = 0; i < n; ++i)
    {
        const double t = i / sr, inBar = std::fmod (t, 2.0), inBeat = std::fmod (t, 0.5);
        const auto& chord = chords[(int) (t / 2.0) % 4];
        double x = 0;
        const auto tone = [&] (double midi, double level)
        {
            const double f = 440.0 * std::exp2 ((midi + tuningCents / 100.0 - 69.0) / 12.0);
            for (int h = 1; h <= 5; ++h)
                x += level / (h * h) * std::sin (juce::MathConstants<double>::twoPi * std::fmod (f * h * t, 1.0));
        };
        for (int note : chord)
            tone (60 + root + note, 0.12 * std::exp (-inBar));
        tone (36 + root + chord[0], 0.25 * std::exp (-2.0 * inBeat));
        const float hat = 0.05f * noise (rng) * (float) std::exp (-60.0 * std::fmod (t, 0.25));
        b.setSample (0, i, (float) x + hat);
        b.setSample (1, i, (float) (0.9 * x) - hat);
    }
    return b;
}

void prepare (ovt::KeyProcessor& p, double sr, int block, int channels = 2)
{
    juce::AudioProcessor::BusesLayout l;
    l.inputBuses.add (juce::AudioChannelSet::canonicalChannelSet (channels));
    l.outputBuses.add (juce::AudioChannelSet::canonicalChannelSet (channels));
    CHECK (p.setBusesLayout (l), "%d channels", channels);
    p.setRateAndBufferSizeDetails (sr, block);
    p.prepareToPlay (sr, block);
}

struct Played { bool identical = true; int allocations = 0; double seconds = 0; };

Played play (ovt::KeyProcessor& p, const Buffer& source, int block)
{
    Played r;
    const int channels = juce::jmin (source.getNumChannels(), p.getTotalNumInputChannels());
    Buffer work (channels, block);
    juce::MidiBuffer midi;

    for (int pos = 0; pos < source.getNumSamples(); pos += block)
    {
        const int n = juce::jmin (block, source.getNumSamples() - pos);
        Buffer view (work.getArrayOfWritePointers(), channels, n);
        for (int c = 0; c < channels; ++c)
            std::memcpy (view.getWritePointer (c), source.getReadPointer (c, pos), sizeof (float) * (size_t) n);

        const auto t0 = Clock::now();
        allocations = 0;
        armed = true;
        p.processBlock (view, midi);
        armed = false;
        r.allocations += allocations;
        r.seconds += since (t0);

        for (int c = 0; c < channels; ++c)
            r.identical = r.identical && std::memcmp (view.getReadPointer (c), source.getReadPointer (c, pos), sizeof (float) * (size_t) n) == 0;
    }
    return r;
}

const char* keyNames[] { "C", "C#", "D", "Eb", "E", "F", "F#", "G", "Ab", "A", "Bb", "B" };

void print (const char* what, const ovt::KeyResult& r)
{
    std::printf ("  %s: %s %s, confidence %.2f, tuning %+.1f ct, A = %.1f Hz, %.1f s\n", what, keyNames[r.best.key],
                 r.best.scale == ovt::Scale::major ? "major" : "minor", (double) r.confidence, (double) r.tuningCents, (double) r.concertA, (double) r.secondsAnalysed);
}

bool isMinor (const ovt::KeyResult& r, int key)   { return r.confidence > 0.0f && r.best.key == key && r.best.scale == ovt::Scale::naturalMinor; }

template <typename Condition>
bool waitFor (Condition&& condition, double seconds)
{
    for (const auto t0 = Clock::now(); since (t0) < seconds;)
    {
        juce::Timer::callPendingTimersSynchronously();
        if (condition()) return true;
        std::this_thread::sleep_for (std::chrono::milliseconds (10));
    }
    return false;
}

juce::File messageFile()                                    // same place as in KeyLink.cpp
{
    const auto base = juce::File::getSpecialLocation (juce::File::userApplicationDataDirectory);
   #if JUCE_MAC
    return base.getChildFile ("Application Support/Open Vocal Tune/key.txt");
   #else
    return base.getChildFile ("Open Vocal Tune/key.txt");
   #endif
}

//==================================================================================================
void testShell()
{
    ovt::KeyProcessor p;
    CHECK (! p.acceptsMidi() && ! p.producesMidi() && p.getLatencySamples() == 0 && p.getParameters().isEmpty(), "shell");
    for (auto [in, out, ok] : { std::tuple { 1, 1, true }, std::tuple { 2, 2, true }, std::tuple { 1, 2, false }, std::tuple { 2, 1, false }, std::tuple { 6, 6, false } })
    {
        juce::AudioProcessor::BusesLayout l;
        l.inputBuses.add (juce::AudioChannelSet::canonicalChannelSet (in));
        l.outputBuses.add (juce::AudioChannelSet::canonicalChannelSet (out));
        CHECK (p.checkBusesLayoutSupported (l) == ok, "%d -> %d", in, out);
    }
    CHECK (! p.hasKey() && ! p.send (false) && ! p.lastSent().has_value() && ! p.isListening(), "nothing to send at the start");
}

void testPassThrough()
{
    int allocated = 0;
    double worst = 0;

    for (double sr : { 11025.0, 44100.0, 48000.0, 96000.0, 192000.0 })
    {
        auto beat = makeBeat (sr, 1.0, 5);
        // Anything may be on a track: pass it on as it is, and do not let it spoil the analysis.
        for (int i = 1000; i < 1100; ++i)
        {
            beat.setSample (0, i, i % 3 == 0 ? std::numeric_limits<float>::quiet_NaN() : std::numeric_limits<float>::infinity());
            beat.setSample (1, i, 1.0e-40f * (float) i);
        }

        for (int block : { 1, 64, 137, 4096 })
            for (int channels : { 1, 2 })
            {
                ovt::KeyProcessor p;
                prepare (p, sr, block, channels);
                const auto r = play (p, beat, block);
                CHECK (r.identical, "%g Hz, block %d, %d channels: output differs", sr, block, channels);
                const auto k = p.result();
                CHECK (std::isfinite (k.confidence) && std::isfinite (k.tuningCents) && std::isfinite (k.secondsAnalysed), "NaN in the result");
                CHECK (p.getLatencySamples() == 0, "latency");
                allocated += r.allocations;
                if (block >= 64) worst = std::max (worst, r.seconds);
            }
    }

    CHECK (allocated == 0, "%d allocations", allocated);
    std::printf ("  bit-exact in 40 combinations, %d allocations, worst load %.2f %% of one core\n", allocated, worst * 100);
}

void testLive()
{
    ovt::KeyProcessor p;
    prepare (p, 48000, 512);
    const auto beat = makeBeat (48000, 24, 5);
    const auto r = play (p, beat, 512);
    auto k = p.result();
    print ("live", k);
    std::printf ("  load %.2f %% of one core\n", 100 * r.seconds / 24);
    CHECK (isMinor (k, 5), "expected F minor");
    CHECK (p.source() == ovt::KeyProcessor::Source::live && p.isListening() && p.hasKey(), "live");

    p.prepareToPlay (48000, 512);                            // transport stop and start
    CHECK (juce::exactlyEqual (p.result().confidence, k.confidence) && juce::exactlyEqual (p.result().secondsAnalysed, k.secondsAnalysed), "lost by a new prepare");
    p.reset();
    CHECK (juce::exactlyEqual (p.result().confidence, k.confidence), "lost by a host reset");

    prepare (p, 44100, 512);                                 // other rate: the old answer stays until there is a new one
    CHECK (isMinor (p.result(), 5), "lost by a new sample rate");
    play (p, makeBeat (44100, 24, 5), 512);
    CHECK (isMinor (p.result(), 5), "after the new sample rate");

    p.setHold (true);
    k = p.result();
    play (p, makeBeat (44100, 8, 0), 512);
    CHECK (p.isHeld() && ! p.isListening() && juce::exactlyEqual (p.result().secondsAnalysed, k.secondsAnalysed) && isMinor (p.result(), 5), "hold");
    p.setHold (false);
    CHECK (! p.isHeld(), "hold off");

    p.setCorrection (8, ovt::Scale::major);
    CHECK (p.hasCorrection() && p.chosenKey().key == 8 && p.chosenKey().scale == ovt::Scale::major && p.result().best.key == 5, "correction");
    p.setCorrection (12, ovt::Scale::major);
    p.setCorrection (0, ovt::Scale::custom);
    CHECK (p.chosenKey().key == 8, "invalid corrections must be ignored");
    p.clearCorrection();
    CHECK (p.chosenKey().key == 5, "correction removed");

    p.setCorrection (1, ovt::Scale::dorian);
    p.restart();
    CHECK (! p.hasKey() && ! p.hasCorrection() && juce::exactlyEqual (p.result().secondsAnalysed, 0.0f), "restart");
    play (p, makeBeat (44100, 24, 9), 512);
    print ("after restart", p.result());
    CHECK (isMinor (p.result(), 9), "expected A minor");
}

void testState()
{
    ovt::KeyProcessor p;
    prepare (p, 48000, 512);
    play (p, makeBeat (48000, 20, 5), 512);
    p.setCorrection (8, ovt::Scale::major);
    p.setSendConcertA (true);
    p.setEditorSize (600, 420);
    const auto k = p.result();
    juce::MemoryBlock m;
    p.getStateInformation (m);

    ovt::KeyProcessor q;
    q.setStateInformation (m.getData(), (int) m.getSize());
    const auto r = q.result();
    CHECK (r.best.key == k.best.key && r.best.scale == k.best.scale && juce::exactlyEqual (r.confidence, k.confidence) && juce::exactlyEqual (r.concertA, k.concertA)
           && r.ranking[2].key == k.ranking[2].key && std::abs (r.chroma[5] - k.chroma[5]) < 1.0e-4f, "result");
    CHECK (q.hasCorrection() && q.chosenKey().key == 8 && q.sendsConcertA() && q.editorSize() == juce::Point<int> (600, 420), "settings");
    juce::MemoryBlock again;
    q.getStateInformation (again);
    CHECK (again == m, "state is not stable");
    prepare (q, 48000, 512);
    play (q, makeBeat (48000, 0.5, 2), 512);
    CHECK (q.result().best.key == k.best.key, "a restored result must not give way to half a second of music");

    std::mt19937 rng (11);
    int bad = 0;
    for (int i = 0; i < 2000; ++i)
    {
        auto d = m;
        if (i % 3 == 0) d.setSize ((size_t) std::uniform_int_distribution<int> (0, (int) m.getSize()) (rng));
        else for (int j = 0; j < (i % 3 == 1 ? 1 : 30); ++j) d[(size_t) std::uniform_int_distribution<int> (0, (int) m.getSize() - 1) (rng)] = (char) rng();
        q.setStateInformation (d.getData(), (int) d.getSize());
        const auto c = q.chosenKey();
        const auto x = q.result();
        if (c.key < 0 || c.key > 11 || (int) c.scale < 0 || c.scale >= ovt::Scale::custom || ! std::isfinite (x.confidence) || ! std::isfinite (x.concertA)) ++bad;
    }
    CHECK (bad == 0, "%d damaged states gave nonsense", bad);
    std::printf ("  state %d bytes, 2000 damaged states survived\n", (int) m.getSize());
}

struct TempFile
{
    explicit TempFile (const juce::String& suffix) : file (juce::File::createTempFile (suffix)) {}
    ~TempFile() { file.deleteFile(); }
    juce::File file;
};

void write (juce::AudioFormat& format, const juce::File& file, const Buffer& audio, double sr, int bits)
{
    std::unique_ptr<juce::OutputStream> out (file.createOutputStream());
    auto writer = format.createWriterFor (out, juce::AudioFormatWriterOptions().withSampleRate (sr).withNumChannels (audio.getNumChannels()).withBitsPerSample (bits));
    CHECK (writer != nullptr && writer->writeFromAudioSampleBuffer (audio, 0, audio.getNumSamples()), "cannot write the test file");
}

void testFiles()
{
    TempFile wav (".wav"), flac (".flac"), text (".wav"), tiny (".wav");
    juce::WavAudioFormat wavFormat;
    juce::FlacAudioFormat flacFormat;
    write (wavFormat, wav.file, makeBeat (44100, 30, 9), 44100, 24);
    write (flacFormat, flac.file, makeBeat (48000, 30, 0, 20.0), 48000, 16);
    write (wavFormat, tiny.file, makeBeat (44100, 0.2, 9), 44100, 16);
    text.file.replaceWithText ("this is no audio file");

    ovt::KeyProcessor p;
    prepare (p, 48000, 512);
    CHECK (ovt::KeyProcessor::canRead (wav.file) && ovt::KeyProcessor::canRead (flac.file) && ! ovt::KeyProcessor::canRead (juce::File ("/tmp/a.txt")), "%s", ovt::KeyProcessor::supportedFilePatterns().toRawUTF8());
    const auto finished = [&] { return p.fileJob().state != State::running; };

    auto t0 = Clock::now();
    p.analyseFile (wav.file);
    CHECK (since (t0) < 0.1, "analyseFile blocks: %.3f s", since (t0));
    CHECK (waitFor (finished, 60) && p.fileJob().state == State::done, "%s", p.fileJob().error.toRawUTF8());
    std::printf ("  30 s WAV analysed in %.2f s\n", since (t0));
    print ("WAV", p.result());
    CHECK (isMinor (p.result(), 9) && p.source() == ovt::KeyProcessor::Source::file && p.sourceFileName() == wav.file.getFileName(), "expected A minor");
    play (p, makeBeat (48000, 4, 5), 512);
    CHECK (isMinor (p.result(), 9), "playback replaced the file's result");

    p.analyseFile (flac.file);
    CHECK (waitFor (finished, 60) && p.fileJob().state == State::done, "%s", p.fileJob().error.toRawUTF8());
    print ("FLAC, 20 cents sharp", p.result());
    CHECK (isMinor (p.result(), 0) && std::abs (p.result().tuningCents - 20.0f) < 6.0f, "expected C minor, +20 cents");

    for (const auto& f : { text.file, tiny.file, juce::File ("/nonexistent/beat.wav") })
    {
        p.analyseFile (f);
        CHECK (waitFor (finished, 20) && p.fileJob().state == State::failed && p.fileJob().error.isNotEmpty(), "%s", f.getFullPathName().toRawUTF8());
        CHECK (isMinor (p.result(), 0), "an unreadable file destroyed the earlier result");
        std::printf ("  error text: %s\n", p.fileJob().error.toRawUTF8());
    }

    juce::MemoryBlock m;
    p.getStateInformation (m);
    ovt::KeyProcessor q;
    q.setStateInformation (m.getData(), (int) m.getSize());
    CHECK (isMinor (q.result(), 0) && q.source() == ovt::KeyProcessor::Source::file && q.sourceFileName() == flac.file.getFileName(), "file result in the session");

    // Cancel, replace, restart and delete while running.
    p.analyseFile (wav.file);
    p.cancelFile();
    CHECK (p.fileJob().state == State::cancelled, "cancel");
    std::this_thread::sleep_for (std::chrono::milliseconds (300));
    CHECK (p.fileJob().state == State::cancelled && isMinor (p.result(), 0), "a cancelled file came through");
    p.analyseFile (flac.file);
    p.analyseFile (wav.file);
    CHECK (waitFor (finished, 60) && isMinor (p.result(), 9), "the later file wins");
    p.analyseFile (flac.file);
    std::this_thread::sleep_for (std::chrono::milliseconds (50));
    p.restart();
    std::this_thread::sleep_for (std::chrono::milliseconds (500));
    CHECK (! p.hasKey() && p.source() == ovt::KeyProcessor::Source::live, "restart during a file");

    t0 = Clock::now();
    {
        ovt::KeyProcessor gone;
        gone.analyseFile (wav.file);
        std::this_thread::sleep_for (std::chrono::milliseconds (60));
        t0 = Clock::now();
    }
    std::printf ("  deleting the plugin during an analysis takes %.0f ms\n", since (t0) * 1000);
    CHECK (since (t0) < 1.0, "%.2f s", since (t0));
}

//==================================================================================================
int runChild (const juce::StringArray& arguments)           // the other process
{
    if (arguments[0] == "--send")
    {
        ovt::KeyLink link;
        ovt::KeyMessage m;
        m.key = arguments[1].getIntValue();
        m.scale = arguments[2].getIntValue();
        m.concertA = arguments[3].getFloatValue();
        m.setConcertA = true;
        return link.send (m) ? 0 : 1;
    }

    ovt::KeyLink link;                                       // --receive
    std::optional<ovt::KeyMessage> got;
    link.onKey = [&] (const ovt::KeyMessage& m) { got = m; };
    std::printf ("ready\n");
    std::fflush (stdout);
    waitFor ([&] { return got.has_value(); }, 10);
    if (got.has_value())
        std::printf ("got %d %d %.2f %d\n", got->key, got->scale, (double) got->concertA, got->setConcertA ? 1 : 0);
    return got.has_value() ? 0 : 1;
}

void testLink()
{
    const auto self = juce::File::getSpecialLocation (juce::File::currentExecutableFile).getFullPathName();

    auto t0 = Clock::now();
    ovt::KeyLink a, b;
    std::printf ("  creating two links: %.1f ms\n", since (t0) * 1000);
    int atA = 0, atB = 0;
    ovt::KeyMessage last;
    a.onKey = [&] (const ovt::KeyMessage&) { ++atA; };
    b.onKey = [&] (const ovt::KeyMessage& m) { ++atB; last = m; };

    ovt::KeyMessage m;
    m.key = 5; m.scale = 1; m.concertA = 443.12f; m.setConcertA = true;
    t0 = Clock::now();
    CHECK (a.send (m), "send");
    std::printf ("  sending: %.1f ms\n", since (t0) * 1000);
    CHECK (waitFor ([&] { return atB == 1; }, 3), "not received");
    CHECK (last.key == 5 && last.scale == 1 && std::abs (last.concertA - 443.12f) < 0.006f && last.setConcertA && last.sentAtMs > 0, "content");
    CHECK (atA == 0, "echo to the sender");
    a.send (m);
    CHECK (waitFor ([&] { return atB == 2; }, 3), "the same key again is a new message");

    // Opened later: not called, but it can ask.
    ovt::KeyLink late;
    int atLate = 0;
    late.onKey = [&] (const ovt::KeyMessage&) { ++atLate; };
    waitFor ([] { return false; }, 0.8);
    CHECK (atLate == 0 && atB == 2, "an old message was delivered");
    ovt::KeyMessage asked;
    CHECK (late.latest (asked) && asked.key == 5, "latest");

    m.key = 12;
    CHECK (! a.send (m), "invalid key");
    m.key = 5; m.scale = (int) ovt::Scale::custom;
    CHECK (! a.send (m), "invalid scale");

    // Another process sends.
    juce::ChildProcess sender;
    t0 = Clock::now();
    CHECK (sender.start (juce::StringArray { self, "--send", "9", "0", "438.5" }), "child");
    CHECK (waitFor ([&] { return atB == 3; }, 5) && last.key == 9 && last.scale == 0 && std::abs (last.concertA - 438.5f) < 0.006f, "from another process");
    std::printf ("  from another process incl. its start: %.0f ms\n", since (t0) * 1000);
    sender.waitForProcessToFinish (5000);

    // Another process receives.
    juce::ChildProcess receiver;
    CHECK (receiver.start (juce::StringArray { self, "--receive" }), "child");
    char ready[6] {};
    receiver.readProcessOutput (ready, 6);
    m.key = 2; m.scale = 8; m.concertA = 440.0f; m.setConcertA = false;
    CHECK (a.send (m), "send");
    const auto answer = receiver.readAllProcessOutput();
    CHECK (answer.contains ("got 2 8 440.00 0"), "\"%s\"", answer.toRawUTF8());

    // Garbage in the file: nobody is called, nothing breaks, and the next message gets through.
    waitFor ([&] { return atB == 4; }, 3);
    const int before = atB;
    std::mt19937 rng (3);
    const auto good = messageFile().loadFileAsString();
    for (int i = 0; i < 12; ++i)
    {
        juce::MemoryBlock junk ((size_t) std::uniform_int_distribution<int> (0, i == 0 ? 2000000 : 100) (rng));
        for (size_t k = 0; k < junk.getSize(); ++k) junk[k] = (char) rng();
        if (i % 3 == 1) { junk.reset(); junk.append (good.toRawUTF8(), (size_t) (i * 3)); }                                   // cut off
        if (i % 3 == 2) { const auto s = good.replaceSection (15 + i, 1, "7"); junk.reset(); junk.append (s.toRawUTF8(), s.getNumBytesAsUTF8()); }   // one digit changed
        messageFile().replaceWithData (junk.getData(), junk.getSize());
        waitFor ([] { return false; }, 0.3);
    }
    CHECK (atB == before, "garbage was taken for a message");
    CHECK (b.latest (asked) && asked.key == 2, "garbage destroyed the last message");
    m.key = 11;
    CHECK (a.send (m) && waitFor ([&] { return atB == before + 1; }, 3) && last.key == 11, "after garbage");

    messageFile().deleteFile();
    m.key = 0;
    CHECK (a.send (m) && waitFor ([&] { return atB == before + 2; }, 3), "after the file was deleted");
}

// The clock of the computer ran fast and is put right while everything is open.
void testClock()
{
   #ifdef CLOCK_CAN_BE_SET
    const auto self = juce::File::getSpecialLocation (juce::File::currentExecutableFile).getFullPathName();
    messageFile().deleteFile();

    for (long fast : { 3600L, 61L, 59L, 5L, 86400L * 365 })
    {
        clockShiftSeconds = fast;
        ovt::KeyLink a, b;
        std::optional<ovt::KeyMessage> got;
        b.onKey = [&] (const ovt::KeyMessage& m) { got = m; };
        const auto arrives = [&] (int key) { return waitFor ([&] { return got.has_value() && got->key == key; }, 3); };

        ovt::KeyMessage m;
        m.key = 5; m.scale = 1;
        CHECK (a.send (m) && arrives (5), "%ld s fast", fast);
        clockShiftSeconds = 0;
        m.key = 7;
        CHECK (a.send (m), "%ld s fast, then right: not sent", fast);
        CHECK (arrives (7), "%ld s fast, then right: not received", fast);
        m.key = 8;
        CHECK (a.send (m) && arrives (8), "%ld s fast, then right: second message", fast);
        ovt::KeyMessage newest;
        CHECK (b.latest (newest) && newest.key == 8 && newest.sentAtMs <= juce::Time::currentTimeMillis() + 60000, "%ld s fast: latest", fast);

        juce::ChildProcess receiver;                        // one that was never wrong
        CHECK (receiver.start (juce::StringArray { self, "--receive" }), "child");
        char ready[6] {};
        receiver.readProcessOutput (ready, 6);
        m.key = 2;
        CHECK (a.send (m) && receiver.readAllProcessOutput().contains ("got 2 1"), "%ld s fast: other process", fast);
        messageFile().deleteFile();
    }
   #else
    std::printf ("  not possible on this system\n");
   #endif
}

// The host has to know that there is something to save, but only when the user did something.
void testHostIsTold()
{
    struct Ear final : juce::AudioProcessorListener
    {
        void audioProcessorParameterChanged (juce::AudioProcessor*, int, float) override {}
        void audioProcessorChanged (juce::AudioProcessor*, const ChangeDetails& d) override { calls += d.nonParameterStateChanged ? 1 : 0; }
        std::atomic<int> calls { 0 };                       // a file ends on its own thread
    } host;

    ovt::KeyProcessor p;
    p.addListener (&host);
    const auto told = [&] (int times, const char* by)
    {
        const int n = host.calls.exchange (0);
        CHECK (n == times, "%s: told %d times, wanted %d", by, n, times);
    };

    prepare (p, 48000, 512);
    play (p, makeBeat (48000, 20, 5), 512);
    waitFor ([] { return false; }, 0.3);
    CHECK (p.hasKey(), "key");
    told (0, "listening");
    p.setHold (true);                          told (1, "hold");
    p.setHold (true);                          told (0, "hold again");
    p.setHold (false);                         told (1, "hold off");
    p.setCorrection (8, ovt::Scale::major);     told (1, "correction");
    p.setCorrection (8, ovt::Scale::major);     told (0, "same correction");
    p.clearCorrection();                       told (1, "correction off");
    p.clearCorrection();                       told (0, "no correction");
    p.setSendConcertA (true);                  told (1, "Concert A");
    p.setSendConcertA (true);                  told (0, "Concert A again");
    CHECK (p.send (true), "send");             told (1, "send");

    TempFile wav (".wav");
    juce::WavAudioFormat format;
    write (format, wav.file, makeBeat (44100, 12, 9), 44100, 16);
    p.analyseFile (wav.file);
    CHECK (waitFor ([&] { return p.fileJob().state == State::done && host.calls > 0; }, 60), "file");
    told (1, "file");
    p.analyseFile (juce::File ("/nonexistent/beat.wav"));
    CHECK (waitFor ([&] { return p.fileJob().state == State::failed; }, 20), "missing file");
    told (0, "missing file");

    juce::MemoryBlock m;
    p.getStateInformation (m);
    p.setStateInformation (m.getData(), (int) m.getSize());
    told (0, "loading a session");
    p.restart();                               told (1, "restart");
    p.removeListener (&host);
}

void testSending()
{
    ovt::KeyLink receiver;
    std::optional<ovt::KeyMessage> got;
    receiver.onKey = [&] (const ovt::KeyMessage& m) { got = m; };

    ovt::KeyProcessor p;
    prepare (p, 48000, 512);
    play (p, makeBeat (48000, 24, 5, 12.0), 512);
    CHECK (! p.isSentUpToDate (false), "nothing sent yet");
    CHECK (p.send (true) && p.isSentUpToDate (true) && ! p.isSentUpToDate (false), "send");
    CHECK (waitFor ([&] { return got.has_value(); }, 3) && got->key == 5 && got->scale == (int) ovt::Scale::naturalMinor && got->setConcertA, "message");
    CHECK (got.has_value() && std::abs (got->concertA - 443.06f) < 1.5f, "Concert A %.2f", got.has_value() ? (double) got->concertA : 0.0);

    p.setCorrection (8, ovt::Scale::major);
    CHECK (! p.isSentUpToDate (true), "a correction makes the sent key outdated");
    got.reset();
    CHECK (p.send (false) && waitFor ([&] { return got.has_value(); }, 3) && got->key == 8 && got->scale == 0 && ! got->setConcertA, "corrected key");

    // A restored session shows what was sent and stays silent.
    juce::MemoryBlock m;
    p.getStateInformation (m);
    got.reset();
    ovt::KeyProcessor q;
    q.setStateInformation (m.getData(), (int) m.getSize());
    waitFor ([] { return false; }, 0.8);
    CHECK (! got.has_value(), "loading a session sent a key");
    CHECK (q.lastSent().has_value() && q.lastSent()->key == 8 && q.isSentUpToDate (false), "last sent in the session");
}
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

    if (argc > 1 && std::strncmp (argv[1], "--", 2) == 0)
        return runChild (juce::StringArray (argv + 1, argc - 1));

    const std::pair<const char*, void (*)()> tests[] {
        { "shell", testShell }, { "passthrough", testPassThrough }, { "live", testLive }, { "state", testState },
        { "files", testFiles }, { "link", testLink },               { "sending", testSending },
        { "clock", testClock }, { "host", testHostIsTold } };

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
