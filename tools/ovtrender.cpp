// ovtrender: runs a WAV file through the OVT engine. The output is latency-compensated and as long as the input.
#include "engine/Engine.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

namespace
{
constexpr const char* usage = R"(ovtrender in.wav out.wav [options]

Pitch
  --key C|C#|Db|...|B or 0..11      key (C)
  --scale NAME                      major, minor, harmonicminor, melodicminor, chromatic, majorpentatonic, minorpentatonic, blues,
                                    dorian, phrygian, lydian, mixolydian, locrian, wholetone, custom (chromatic)
  --notes C,D,E,...                 allowed notes; implies --scale custom
  --retune MS                       0 = instant .. 400 (20)
  --transition MS                   glide from note to note, 0 = as retune .. 400 (0)
  --humanize PCT  --flex PCT  --amount PCT  --tracking PCT          (0, 0, 100, 50)
  --natvibrato PCT                  -100..100 (0)
  --transpose ST  --detune CENTS  --concerta HZ                     (0, 0, 440)
  --vibshape off|sine|ramp|square  --vibrate HZ  --vibdepth CENTS  --vibonset MS   (off, 5.5, 30, 300)
  --midi LIST                       target notes instead of a scale, e.g. "60@0.5-1.2,64@1.2-2" (note@start-end in seconds)
Sound
  --formant on|off                  preserve formants (on)
  --throat ST                       formant shift -12..12 (0)
  --voice soprano|altotenor|lowmale|instrument|bass                 (altotenor)
  --quality high|low|live           (high)
  --mix PCT  --gain DB  --bypass on|off                             (100, 0, off)
Notes edited by hand; times are seconds from the start of the input
  --take out.csv                    write what was sung: time,midi,level every 5 ms (midi at A = 440, -1 = unvoiced)
  --findnotes out.csv               write the notes found in it: start,end,sung,mode,target,retune,vibrato
  --editnotes in.csv                render with such a list; mode = auto, fixed or assung, retune -1 = as --retune, vibrato -1..1
Program
  --shifter auto|psola|cycle|spectral                               (auto)
  --block N                         host block size (512)
  --bits 16|24|32f                  output format (32f)
  --trace out.csv                   time, detected, target, output (MIDI note numbers, -1 = unvoiced), level
)";

[[noreturn]] void fail (const std::string& message)
{
    std::fprintf (stderr, "ovtrender: %s\n", message.c_str());
    std::exit (1);
}

//======================================================================================================================
struct Audio
{
    int rate = 48000;
    std::vector<std::vector<float>> channels;
};

std::uint32_t le (const std::uint8_t* p, int bytes)
{
    std::uint32_t v = 0;
    for (int i = 0; i < bytes; ++i) v |= static_cast<std::uint32_t> (p[i]) << (8 * i);
    return v;
}

Audio readWav (const std::string& path)
{
    std::FILE* f = std::fopen (path.c_str(), "rb");
    if (f == nullptr) fail ("cannot open " + path);
    std::vector<std::uint8_t> d;
    std::uint8_t buffer[65536];
    for (std::size_t n; (n = std::fread (buffer, 1, sizeof buffer, f)) > 0;) d.insert (d.end(), buffer, buffer + n);
    std::fclose (f);

    if (d.size() < 12 || std::memcmp (d.data(), "RIFF", 4) != 0 || std::memcmp (d.data() + 8, "WAVE", 4) != 0)
        fail (path + " is not a RIFF/WAVE file");

    std::uint32_t format = 0, numChannels = 0, rate = 0, bits = 0;
    const std::uint8_t* data = nullptr;
    std::size_t dataSize = 0;
    for (std::size_t p = 12; p + 8 <= d.size() && data == nullptr;)
    {
        const std::size_t size = le (&d[p + 4], 4), body = p + 8, there = d.size() - body;
        if (std::memcmp (&d[p], "fmt ", 4) == 0 && size >= 16 && there >= size)
        {
            format      = le (&d[body], 2);
            numChannels = le (&d[body + 2], 2);
            rate        = le (&d[body + 4], 4);
            bits        = le (&d[body + 14], 2);
            if (format == 0xfffe && size >= 26) format = le (&d[body + 24], 2);     // WAVE_FORMAT_EXTENSIBLE: sub-format
        }
        else if (std::memcmp (&d[p], "data", 4) == 0)
        {
            data = d.data() + body;
            dataSize = std::min (size, there);                                      // streamed files carry a wrong size
        }
        if (size > there) break;
        p = body + size + (size & 1);
    }
    const bool isInt = format == 1 && (bits == 16 || bits == 24 || bits == 32), isFloat = format == 3 && bits == 32;
    if (data == nullptr || rate == 0 || numChannels == 0) fail (path + " has no usable audio");
    if (! isInt && ! isFloat) fail (path + ": only 16/24/32 bit integer and 32 bit float are supported");
    if (numChannels > 2) fail (path + ": only mono and stereo are supported");
    if (rate < 8000 || rate > 768000) fail (path + ": unsupported sample rate");

    Audio a;
    a.rate = static_cast<int> (rate);
    const std::size_t bytes = bits / 8, frames = dataSize / (bytes * numChannels);
    a.channels.assign (numChannels, std::vector<float> (frames));
    for (std::size_t i = 0; i < frames; ++i)
        for (std::size_t c = 0; c < numChannels; ++c)
        {
            const std::uint32_t raw = le (data + (i * numChannels + c) * bytes, static_cast<int> (bytes));
            float x;
            if (isFloat) std::memcpy (&x, &raw, 4);
            else         x = static_cast<float> (static_cast<double> (static_cast<std::int32_t> (raw << (32 - bits))) / 2147483648.0);
            a.channels[c][i] = x;
        }
    return a;
}

void writeWav (const std::string& path, const Audio& a, int bits, bool isFloat)
{
    const std::size_t numChannels = a.channels.size(), frames = a.channels[0].size(), bytes = static_cast<std::size_t> (bits) / 8;
    const std::size_t dataSize = frames * numChannels * bytes;
    if (dataSize > 0xffffff00u) fail ("output exceeds 4 GB");

    std::vector<std::uint8_t> d;
    d.reserve (44 + dataSize + 1);
    const auto text = [&d] (const char* s) { d.insert (d.end(), s, s + 4); };
    const auto put  = [&d] (std::uint32_t v, int n) { for (int i = 0; i < n; ++i) d.push_back (static_cast<std::uint8_t> (v >> (8 * i))); };
    text ("RIFF"); put (static_cast<std::uint32_t> (36 + dataSize + (dataSize & 1)), 4); text ("WAVE");
    text ("fmt "); put (16, 4); put (isFloat ? 3 : 1, 2); put (static_cast<std::uint32_t> (numChannels), 2);
    put (static_cast<std::uint32_t> (a.rate), 4); put (static_cast<std::uint32_t> (static_cast<std::size_t> (a.rate) * numChannels * bytes), 4);
    put (static_cast<std::uint32_t> (numChannels * bytes), 2); put (static_cast<std::uint32_t> (bits), 2);
    text ("data"); put (static_cast<std::uint32_t> (dataSize), 4);

    std::size_t clipped = 0;
    const double full = std::exp2 (bits - 1);
    for (std::size_t i = 0; i < frames; ++i)
        for (const auto& ch : a.channels)
        {
            const float x = ch[i];
            if (isFloat)
            {
                std::uint32_t raw;
                std::memcpy (&raw, &x, 4);
                put (raw, 4);
                continue;
            }
            const double v = std::round (static_cast<double> (x) * full);
            if (v > full - 1.0 || v < -full) ++clipped;
            put (static_cast<std::uint32_t> (static_cast<std::int32_t> (std::clamp (v, -full, full - 1.0))), static_cast<int> (bytes));
        }
    if (dataSize & 1) d.push_back (0);
    if (clipped > 0) std::fprintf (stderr, "ovtrender: %zu samples clipped, use --gain or --bits 32f\n", clipped);

    std::FILE* f = std::fopen (path.c_str(), "wb");
    if (f == nullptr) fail ("cannot write " + path);
    const bool ok = std::fwrite (d.data(), 1, d.size(), f) == d.size();
    if (std::fclose (f) != 0 || ! ok) fail ("cannot write " + path);
}

//======================================================================================================================
using Names = std::vector<std::pair<std::string_view, int>>;

int choice (const std::string& option, const std::string& value, const Names& names)
{
    for (const auto& [name, index] : names) if (name == value) return index;
    std::string all;
    for (const auto& n : names) all += " " + std::string (n.first);
    fail (option + ": unknown value '" + value + "', expected one of" + all);
}

float number (const std::string& option, const std::string& value, double lo, double hi)
{
    char* end = nullptr;
    const double v = std::strtod (value.c_str(), &end);
    if (end == value.c_str() || *end != 0 || ! (v >= lo && v <= hi))
        fail (option + ": '" + value + "' is not a number from " + std::to_string (lo) + " to " + std::to_string (hi));
    return static_cast<float> (v);
}

std::vector<std::string> split (const std::string& s)
{
    std::vector<std::string> parts;
    for (std::size_t p = 0; p <= s.size();)
    {
        const auto q = std::min (s.find (',', p), s.size());
        if (q > p) parts.push_back (s.substr (p, q - p));
        p = q + 1;
    }
    return parts;
}

int pitchClass (const std::string& option, const std::string& value)
{
    static const Names names { { "C", 0 }, { "C#", 1 }, { "Db", 1 }, { "D", 2 }, { "D#", 3 }, { "Eb", 3 }, { "E", 4 }, { "F", 5 }, { "F#", 6 }, { "Gb", 6 },
                               { "G", 7 }, { "G#", 8 }, { "Ab", 8 }, { "A", 9 }, { "A#", 10 }, { "Bb", 10 }, { "B", 11 }, { "0", 0 }, { "1", 1 }, { "2", 2 },
                               { "3", 3 }, { "4", 4 }, { "5", 5 }, { "6", 6 }, { "7", 7 }, { "8", 8 }, { "9", 9 }, { "10", 10 }, { "11", 11 } };
    return choice (option, value, names);
}

struct NoteEvent { std::size_t time; int note; bool on; };

struct Settings
{
    ovt::EngineParams engine;
    ovt::ShifterKind shifter = ovt::ShifterKind::automatic;
    std::string in, out, trace, midi, take, foundNotes, editedNotes;
    int block = 512, bits = 32;
    bool floatOut = true;
};

Settings parse (int argc, char** argv)
{
    Settings s;
    auto& e = s.engine;
    auto& c = e.corrector;
    const Names onOff { { "on", 1 }, { "off", 0 }, { "1", 1 }, { "0", 0 } };

    for (int i = 1; i < argc; ++i)
    {
        const std::string o = argv[i];
        if (o == "--help" || o == "-h") { std::fputs (usage, stdout); std::exit (0); }
        if (o.rfind ("--", 0) != 0)
        {
            if (s.in.empty())       s.in = o;
            else if (s.out.empty()) s.out = o;
            else                    fail ("unexpected argument " + o);
            continue;
        }
        if (i + 1 >= argc) fail (o + " needs a value");
        const std::string v = argv[++i];
        const auto num     = [&] (double lo, double hi) { return number (o, v, lo, hi); };
        const auto percent = [&] (double lo) { return number (o, v, lo, 100.0) / 100.0f; };

        if      (o == "--key")        c.key = pitchClass (o, v);
        else if (o == "--scale")      c.scale = static_cast<ovt::Scale> (choice (o, v, {
                                          { "major", 0 }, { "minor", 1 }, { "naturalminor", 1 }, { "harmonicminor", 2 }, { "melodicminor", 3 }, { "chromatic", 4 },
                                          { "majorpentatonic", 5 }, { "minorpentatonic", 6 }, { "blues", 7 }, { "dorian", 8 }, { "phrygian", 9 }, { "lydian", 10 },
                                          { "mixolydian", 11 }, { "locrian", 12 }, { "wholetone", 13 }, { "custom", 14 } }));
        else if (o == "--notes")
        {
            c.scale = ovt::Scale::custom;
            c.customMask = 0;
            for (const auto& n : split (v)) c.customMask = static_cast<std::uint16_t> (c.customMask | (1 << pitchClass (o, n)));
        }
        else if (o == "--retune")     c.retuneMs = num (0, 2000);
        else if (o == "--transition") c.transitionMs = num (0, 2000);
        else if (o == "--humanize")   c.humanize = percent (0);
        else if (o == "--flex")       c.flexTune = percent (0);
        else if (o == "--amount")     c.amount = percent (0);
        else if (o == "--tracking")   e.tracking = percent (0);
        else if (o == "--natvibrato") c.naturalVibrato = percent (-100);
        else if (o == "--transpose")  c.transposeSt = num (-24, 24);
        else if (o == "--detune")     c.detuneCents = num (-100, 100);
        else if (o == "--concerta")   c.concertA = num (380, 500);
        else if (o == "--vibshape")   c.vibratoShape = static_cast<ovt::VibratoShape> (choice (o, v, { { "off", 0 }, { "sine", 1 }, { "ramp", 2 }, { "square", 3 } }));
        else if (o == "--vibrate")    c.vibratoRateHz = num (0.01, 20);
        else if (o == "--vibdepth")   c.vibratoDepthCents = num (0, 1200);
        else if (o == "--vibonset")   c.vibratoOnsetMs = num (0, 10000);
        else if (o == "--midi")     { s.midi = v; c.midiMode = ovt::MidiMode::targetNotes; }
        else if (o == "--formant")    e.formantPreserve = choice (o, v, onOff) != 0;
        else if (o == "--throat")     e.formantShiftSt = num (-12, 12);
        else if (o == "--voice")      e.voice = static_cast<ovt::VoiceType> (choice (o, v, { { "soprano", 0 }, { "altotenor", 1 }, { "lowmale", 2 }, { "instrument", 3 }, { "bass", 4 } }));
        else if (o == "--quality")    e.quality = static_cast<ovt::QualityMode> (choice (o, v, { { "low", 0 }, { "high", 1 }, { "live", 2 } }));
        else if (o == "--mix")        e.mix = percent (0);
        else if (o == "--gain")       e.outputGainDb = num (-100, 24);
        else if (o == "--bypass")     e.bypass = choice (o, v, onOff) != 0;
        else if (o == "--shifter")    s.shifter = static_cast<ovt::ShifterKind> (choice (o, v, { { "psola", 0 }, { "cycle", 1 }, { "spectral", 2 }, { "auto", 3 } }));
        else if (o == "--block")      s.block = static_cast<int> (num (1, 65536));
        else if (o == "--trace")      s.trace = v;
        else if (o == "--take")       s.take = v;
        else if (o == "--findnotes")  s.foundNotes = v;
        else if (o == "--editnotes")  s.editedNotes = v;
        else if (o == "--bits")
        {
            const int k = choice (o, v, { { "16", 16 }, { "24", 24 }, { "32f", 32 } });
            s.bits = k;
            s.floatOut = k == 32;
        }
        else fail ("unknown option " + o + ", see --help");
    }
    if (s.out.empty()) { std::fputs (usage, stderr); std::exit (1); }
    return s;
}

std::vector<NoteEvent> parseMidi (const std::string& text, int rate)
{
    std::vector<NoteEvent> events;
    for (const auto& item : split (text))
    {
        int note = -1;
        double from = 0, to = 0;
        if (std::sscanf (item.c_str(), "%d@%lf-%lf", &note, &from, &to) != 3 || note < 0 || note > 127 || ! (from >= 0 && to > from && to < 1.0e6))
            fail ("--midi: cannot read '" + item + "'");
        events.push_back ({ static_cast<std::size_t> (from * rate), note, true });
        events.push_back ({ static_cast<std::size_t> (to * rate), note, false });
    }
    std::stable_sort (events.begin(), events.end(), [] (const auto& a, const auto& b) { return a.time != b.time ? a.time < b.time : (! a.on && b.on); });
    return events;
}
const char* const modeNames[] = { "auto", "fixed", "assung" };

ovt::NoteList readNotes (const std::string& path)
{
    std::FILE* f = std::fopen (path.c_str(), "rb");
    if (f == nullptr) fail ("cannot open " + path);
    ovt::NoteList list;
    char line[512];
    for (int number = 1; std::fgets (line, sizeof line, f) != nullptr; ++number)
    {
        ovt::Note n;
        char mode[16] = "";
        const int fields = std::sscanf (line, " %lf , %lf , %f , %15[a-z] , %f , %f , %f", &n.start, &n.end, &n.sung, mode, &n.target, &n.retuneMs, &n.vibrato);
        if (fields < 1 && (number == 1 || std::string_view (line).find_first_not_of (" \t\r\n") == std::string_view::npos)) continue;      // heading, empty line
        int m = 0;
        while (m < 3 && std::strcmp (mode, modeNames[m]) != 0) ++m;
        if (fields != 7 || m == 3 || ! (n.end > n.start)) fail (path + ": cannot read line " + std::to_string (number));
        n.mode = static_cast<ovt::NoteMode> (m);
        list.push_back (n);
    }
    std::fclose (f);
    std::uint32_t nextId = 1;
    ovt::sanitise (list, nextId);
    return list;
}

void writeNotes (const std::string& path, const ovt::NoteList& list)
{
    std::FILE* f = std::fopen (path.c_str(), "wb");
    if (f == nullptr) fail ("cannot write " + path);
    std::fputs ("start,end,sung,mode,target,retune,vibrato\n", f);
    for (const auto& n : list)
        std::fprintf (f, "%.3f,%.3f,%.3f,%s,%.3f,%.1f,%.2f\n", n.start, n.end, static_cast<double> (n.sung), modeNames[static_cast<int> (n.mode)],
                      static_cast<double> (n.target), static_cast<double> (n.retuneMs), static_cast<double> (n.vibrato));
    if (std::fclose (f) != 0) fail ("cannot write " + path);
}
} // namespace

int main (int argc, char** argv)
{
    const Settings s = parse (argc, argv);
    Audio audio = readWav (s.in);
    const auto numChannels = static_cast<int> (audio.channels.size());
    const std::size_t frames = audio.channels[0].size();
    const auto events = parseMidi (s.midi, audio.rate);

    ovt::Engine engine (s.shifter);
    engine.setParams (s.engine);
    engine.prepare (audio.rate, s.block, numChannels);
    const auto latency = static_cast<std::size_t> (engine.latencySamples());

    auto work = audio.channels;                                 // input followed by silence that flushes the latency
    for (auto& c : work) c.resize (frames + latency, 0.0f);

    std::vector<ovt::TracePoint> trace;
    const auto drain = [&]
    {
        ovt::TracePoint points[256];
        for (int n; (n = engine.popTrace (points, 256)) > 0;) trace.insert (trace.end(), points, points + n);
    };

    const ovt::NoteMap notes (s.editedNotes.empty() ? ovt::NoteList() : readNotes (s.editedNotes));
    engine.setNotes (&notes);
    const bool records = ! s.take.empty() || ! s.foundNotes.empty();
    engine.setRecording (records);
    std::vector<ovt::SungPoint> sung;
    const auto drainTake = [&]
    {
        ovt::SungPoint points[256];
        for (int n; (n = engine.popRecording (points, 256)) > 0;) sung.insert (sung.end(), points, points + n);
    };

    std::size_t nextEvent = 0;
    const auto start = std::chrono::steady_clock::now();
    for (std::size_t p = 0; p < frames + latency;)
    {
        for (; nextEvent < events.size() && events[nextEvent].time <= p; ++nextEvent)
            if (events[nextEvent].on) engine.noteOn (events[nextEvent].note);
            else                      engine.noteOff (events[nextEvent].note);

        std::size_t n = std::min (static_cast<std::size_t> (s.block), frames + latency - p);
        if (nextEvent < events.size()) n = std::min (n, events[nextEvent].time - p);

        float* io[2] = { work[0].data() + p, work[static_cast<std::size_t> (numChannels - 1)].data() + p };
        engine.setParams (s.engine);
        engine.process (io, io, numChannels, static_cast<int> (n), static_cast<double> (p) / audio.rate);
        drain();
        drainTake();
        p += n;
    }
    const double seconds = std::chrono::duration<double> (std::chrono::steady_clock::now() - start).count();

    for (std::size_t c = 0; c < work.size(); ++c)
        audio.channels[c].assign (work[c].begin() + static_cast<std::ptrdiff_t> (latency), work[c].end());
    writeWav (s.out, audio, s.bits, s.floatOut);

    if (! s.trace.empty())
    {
        // The engine reports what the detector knows; the detector describes the past. The time column refers to the input file.
        ovt::PitchDetector probe;
        probe.prepare (audio.rate);
        probe.setVoiceType (s.engine.voice);
        const double lag = static_cast<double> (probe.lagSamples()) / audio.rate;

        std::FILE* f = std::fopen (s.trace.c_str(), "wb");
        if (f == nullptr) fail ("cannot write " + s.trace);
        std::fputs ("time_s,detected_midi,target_midi,output_midi,level\n", f);
        for (std::size_t i = 0; i < trace.size(); ++i)
        {
            const double t = static_cast<double> (i + 1) * 0.01 - lag;
            const auto& q = trace[i];
            if (t >= 0.0)
                std::fprintf (f, "%.4f,%.4f,%.4f,%.4f,%.5f\n", t, static_cast<double> (q.detectedMidi), static_cast<double> (q.targetMidi),
                              static_cast<double> (q.outputMidi), static_cast<double> (q.level));
        }
        if (std::fclose (f) != 0) fail ("cannot write " + s.trace);
    }

    if (! s.take.empty())
    {
        std::FILE* f = std::fopen (s.take.c_str(), "wb");
        if (f == nullptr) fail ("cannot write " + s.take);
        std::fputs ("time,midi,level\n", f);
        for (const auto& q : sung) std::fprintf (f, "%.3f,%.4f,%.6f\n", q.time, static_cast<double> (q.midi), static_cast<double> (q.level));
        if (std::fclose (f) != 0) fail ("cannot write " + s.take);
    }
    if (! s.foundNotes.empty())
    {
        ovt::SungTake take;
        take.add (sung.data(), static_cast<int> (sung.size()));
        auto found = ovt::findNotes (take, take.extent());
        for (auto& n : found) n.target = n.sung;
        writeNotes (s.foundNotes, found);
    }

    const double duration = static_cast<double> (frames + latency) / audio.rate;
    const auto key = engine.keyEstimate();
    static const char* const keys[] = { "C", "C#", "D", "Eb", "E", "F", "F#", "G", "Ab", "A", "Bb", "B" };
    std::printf ("shifter    %s\n", ovt::createShifter (s.shifter)->name());
    std::printf ("latency    %zu samples, %.2f ms\n", latency, 1000.0 * static_cast<double> (latency) / audio.rate);
    std::printf ("speed      %.1f x real time (%.2f %% of one core)\n", duration / std::max (seconds, 1.0e-9), 100.0 * seconds / std::max (duration, 1.0e-9));
    std::printf ("key guess  %s %s, confidence %.2f\n", keys[((key.key % 12) + 12) % 12], ovt::scaleName (key.scale), static_cast<double> (key.confidence));
    return 0;
}
