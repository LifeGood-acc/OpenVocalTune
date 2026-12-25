// OVT engine: analysis mono -> pitch detector -> corrector -> pitch shifter, plus latency-compensated dry path, mix, gain, bypass.
//
// A "lane" is one complete detector + corrector + shifter chain. Voice type and quality change the latency and all analysis windows,
// so they are never changed on the lane that is heard: the second lane is reset, configured, warmed up on live input and then crossfaded
// in, together with its own dry delay. Outside of such a transition only one lane costs CPU.
#include "Engine.h"
#include "DenormalGuard.h"
#include "OutputGuard.h"

#include <cstring>
#include <limits>
#include <vector>

namespace ovt
{
namespace
{
constexpr int numVoices     = 5;
constexpr int numQualities  = 3;
constexpr int maxChannels   = 2;
constexpr int maxInnerBlock = 512;      // larger host blocks are cut, which bounds memory and keeps the data in the cache
constexpr float wetInputLimit = 100.0f; // +40 dBFS. Keeps absurd input from overflowing the analysis; the dry path is not limited

// Works on the bits, so it survives any floating point compiler option.
inline bool isFiniteBits (float x) noexcept
{
    std::uint32_t u;
    std::memcpy (&u, &x, sizeof u);
    return (u & 0x7f800000u) != 0x7f800000u;
}

inline float finiteOr (float x, float fallback) noexcept                          { return isFiniteBits (x) ? x : fallback; }
inline float cleanParam (float x, float lo, float hi, float fallback) noexcept    { return std::clamp (finiteOr (x, fallback), lo, hi); }

template <typename E> E cleanEnum (E e, int count, E fallback) noexcept
{
    const auto i = static_cast<int> (e);
    return i >= 0 && i < count ? e : fallback;
}

EngineParams sanitised (EngineParams p) noexcept
{
    const EngineParams d;
    auto& c = p.corrector;
    const auto& dc = d.corrector;
    c.key               = ((c.key % 12) + 12) % 12;
    c.scale             = cleanEnum (c.scale, static_cast<int> (Scale::count), dc.scale);
    c.concertA          = cleanParam (c.concertA, 380.0f, 500.0f, dc.concertA);
    c.retuneMs          = cleanParam (c.retuneMs, 0.0f, 2000.0f, dc.retuneMs);
    c.transitionMs      = cleanParam (c.transitionMs, 0.0f, 2000.0f, dc.transitionMs);
    c.humanize          = cleanParam (c.humanize, 0.0f, 1.0f, dc.humanize);
    c.flexTune          = cleanParam (c.flexTune, 0.0f, 1.0f, dc.flexTune);
    c.amount            = cleanParam (c.amount, 0.0f, 1.0f, dc.amount);
    c.naturalVibrato    = cleanParam (c.naturalVibrato, -1.0f, 1.0f, dc.naturalVibrato);
    c.transposeSt       = cleanParam (c.transposeSt, -24.0f, 24.0f, dc.transposeSt);
    c.detuneCents       = cleanParam (c.detuneCents, -100.0f, 100.0f, dc.detuneCents);
    c.vibratoShape      = cleanEnum (c.vibratoShape, 4, dc.vibratoShape);
    c.vibratoRateHz     = cleanParam (c.vibratoRateHz, 0.01f, 20.0f, dc.vibratoRateHz);
    c.vibratoDepthCents = cleanParam (c.vibratoDepthCents, 0.0f, 1200.0f, dc.vibratoDepthCents);
    c.vibratoOnsetMs    = cleanParam (c.vibratoOnsetMs, 0.0f, 10000.0f, dc.vibratoOnsetMs);
    c.midiMode          = cleanEnum (c.midiMode, 2, dc.midiMode);
    p.voice             = cleanEnum (p.voice, numVoices, d.voice);
    p.quality           = cleanEnum (p.quality, numQualities, d.quality);
    p.tracking          = cleanParam (p.tracking, 0.0f, 1.0f, d.tracking);
    p.formantShiftSt    = cleanParam (p.formantShiftSt, -12.0f, 12.0f, 0.0f);
    p.mix               = cleanParam (p.mix, 0.0f, 1.0f, d.mix);
    p.outputGainDb      = cleanParam (p.outputGainDb, -100.0f, 24.0f, 0.0f);
    return p;
}

// Linear ramp, optionally with its corners rounded by a one-pole filter. Ends exactly on its target.
struct Ramp
{
    float value = 0.0f, target = 0.0f, step = 0.0f, rounded = 0.0f;
    float rounding = 1.0f;              // filter coefficient, 1 = plain ramp
    int   left  = 0;

    void snap (float v) noexcept { value = target = rounded = v; step = 0.0f; left = 0; }
    void go (float v, int samples) noexcept
    {
        if (v == target) return;
        target = v;
        left   = std::max (1, samples);
        step   = (target - value) / static_cast<float> (left);
    }
    float next() noexcept
    {
        if (left > 0)
        {
            value += step;
            if (--left == 0) value = target;
        }
        rounded += rounding * (value - rounded);
        if (left == 0 && std::abs (rounded - target) < 1.0e-5f) rounded = target;
        return rounded;
    }
    bool moving() const noexcept { return left > 0 || rounded != target; }
};

// Crossfade shape without corners, exact at both ends.
inline float smoothStep (float x) noexcept { return x <= 0.0f ? 0.0f : x >= 1.0f ? 1.0f : x * x * (3.0f - 2.0f * x); }

// Projects a stereo signal on its principal axis. For in-phase material that is the mid signal, for anti-phase material the side signal,
// for a one-sided signal that side; it can never cancel. The axis turns slowly and by the shorter way, so there is nothing to click.
class AnalysisDownmix
{
public:
    void prepare (double sr) noexcept
    {
        covCoeff  = coeff (sr, 0.030);
        turnCoeff = coeff (sr, 0.005);
        reset();
    }
    void reset() noexcept
    {
        ll = rr = lr = 0.0f;
        wl = wr = tl = tr = 0.5f;
        counter = 0;
    }
    float process (float l, float r) noexcept
    {
        ll += covCoeff * (l * l - ll);
        rr += covCoeff * (r * r - rr);
        lr += covCoeff * (l * r - lr);
        if (counter == 0) updateTarget();
        counter = (counter + 1) & 15;
        wl += turnCoeff * (tl - wl);
        wr += turnCoeff * (tr - wr);
        return wl * l + wr * r;        // identical channels: exactly the mono signal
    }

private:
    static constexpr float root = 0.70710678f;
    static float coeff (double sr, double seconds) noexcept { return static_cast<float> (1.0 - std::exp (-1.0 / (sr * seconds))); }

    void updateTarget() noexcept
    {
        const float power = ll + rr;
        if (! (power > 1.0e-12f)) return;                    // silence: stay
        if (std::abs (ll - rr) <= 1.0e-6f * power && lr > 0.0f) { tl = tr = std::copysign (0.5f, wl + wr); return; }
        const float cross = lr + 0.05f * power;              // slight preference for mid when the channels are unrelated
        const float angle = 0.5f * std::atan2 (2.0f * cross, ll - rr);
        const float x = std::cos (angle), y = std::sin (angle);
        const float sign = x * wl + y * wr < 0.0f ? -root : root;
        tl = sign * x;
        tr = sign * y;
    }

    float ll = 0, rr = 0, lr = 0, wl = 0.5f, wr = 0.5f, tl = 0.5f, tr = 0.5f;
    float covCoeff = 0.001f, turnCoeff = 0.01f;
    int   counter = 0;
};

// Tells the voice from the room. Breath, hum and spill before the first phrase can look periodic for a moment, and correcting them is audible.
// Judged by the level of the last 20 ms against the noise floor and the recent voice, so quiet singing in a quiet room counts as singing.
class LevelGate
{
public:
    void prepare (double newRate) noexcept   { sampleRate = newRate; }
    void setHop (int hopSamples) noexcept
    {
        hopSeconds = static_cast<float> (std::max (1, hopSamples) / sampleRate);
        numHops    = std::clamp (static_cast<int> (std::lround (0.020f / hopSeconds)), 1, static_cast<int> (hops.size()));
        reset();
    }
    void reset() noexcept
    {
        hops.fill (0.0f);
        power = 0.0f;
        samples = hop = filled = 0;
        open = floorKnown = voiceKnown = halfKnown = halfClear = lastHalfClear = false;
        clearTime = lowest = highest = last = 0.0f;
        floorDb = voiceDb = 0.0f;
        halfMax = lastHalfMax = silence;
        halfAge = 0.0f;
    }
    // The same room and singer, analysed anew.
    void inherit (const LevelGate& other) noexcept
    {
        floorDb = other.floorDb;    floorKnown = other.floorKnown;
        voiceDb = other.voiceDb;    voiceKnown = other.voiceKnown;
    }

    void push (float x) noexcept   { power += x * x; ++samples; }

    // Once per hop. True: loud enough to be the voice.
    bool update (const PitchEstimate& pitch) noexcept
    {
        const bool voiced = pitch.voiced;
        trackClearPitch (pitch);
        const bool sung = clearTime >= clearEnough && highest > lowest * alive;
        halfClear = halfClear || sung;
        hops[static_cast<size_t> (hop)] = power / static_cast<float> (std::max (1, samples));
        hop = (hop + 1) % numHops;
        power = 0.0f;
        samples = 0;
        float sum = 0.0f;
        for (int i = 0; i < numHops; ++i) sum += hops[static_cast<size_t> (i)];
        const float level = std::max (silence, 10.0f * std::log10 (sum / static_cast<float> (numHops) + 1.0e-12f));

        if (filled < numHops) ++filled;
        else trackFloor (level, voiced);

        float threshold = loudest;
        if (floorKnown) threshold = std::min (threshold, floorDb + aboveFloor);
        if (voiceKnown) threshold = std::min (threshold, voiceDb - belowVoice);
        open = level > (open ? threshold - hysteresis : threshold);
        // Playback starts in the middle of quiet singing: as long as the room is unknown, a clear pitch that moves is a voice.
        if (! floorKnown && ! voiceKnown && sung) open = true;

        if (open && voiced)
        {
            voiceDb = voiceKnown ? std::max (level, voiceDb - voiceFall * hopSeconds) : level;
            voiceKnown = true;
        }
        return open;
    }

private:
    static constexpr float silence = -90.0f, loudest = -48.0f;      // dBFS. Above `loudest` everything counts as voice
    static constexpr float aboveFloor = 8.0f, belowVoice = 20.0f, hysteresis = 6.0f;
    static constexpr float floorRise = 6.0f, voiceFall = 1.0f;      // dB per second
    static constexpr float half = 0.050f;
    static constexpr float clear = 0.90f, clearEnough = 0.050f;     // room noise reaches this confidence for 15 ms at most
    static constexpr float alive = 1.007f;                          // 12 cent: the hum of a machine holds its pitch better than any singer

    void trackClearPitch (const PitchEstimate& pitch) noexcept
    {
        if (! pitch.voiced || pitch.confidence < clear) { clearTime = 0.0f; return; }
        if (clearTime <= 0.0f || pitch.hz > last * 1.06f || last > pitch.hz * 1.06f)        // begins here, or jumped
        {
            clearTime = 0.0f;
            lowest = highest = pitch.hz;
        }
        lowest  = std::min (lowest, pitch.hz);
        highest = std::max (highest, pitch.hz);
        last    = pitch.hz;
        clearTime += hopSeconds;
    }

    // The floor is the lowest level that was not exceeded for 100 ms without clear singing. It rises slowly, and not while somebody sings.
    void trackFloor (float level, bool voiced) noexcept
    {
        halfMax = std::max (halfMax, level);
        halfAge += hopSeconds;
        if (halfAge < half) return;
        if (halfKnown && ! halfClear && ! lastHalfClear)
        {
            const float quiet = std::max (halfMax, lastHalfMax);
            if (! floorKnown || quiet < floorDb) floorDb = quiet;
            else if (! (open && voiced))         floorDb = std::min (quiet, floorDb + floorRise * halfAge);
            floorKnown = true;
        }
        lastHalfMax = halfMax;
        lastHalfClear = halfClear;
        halfKnown = true;
        halfClear = false;
        halfMax = silence;
        halfAge = 0.0f;
    }

    double sampleRate = 48000.0;
    std::array<float, 128> hops {};
    float hopSeconds = 0.001f, power = 0.0f, floorDb = 0.0f, voiceDb = 0.0f, halfMax = silence, lastHalfMax = silence, halfAge = 0.0f, clearTime = 0.0f, lowest = 0.0f, highest = 0.0f, last = 0.0f;
    int   numHops = 1, samples = 0, hop = 0, filled = 0;
    bool  open = false, floorKnown = false, voiceKnown = false, halfKnown = false, halfClear = false, lastHalfClear = false;
};

// Where the audio is on the host's timeline: a list of stretches in which time runs evenly. Hosts round their positions, jump, report the
// same position for several blocks in a row, or nothing useful at all.
class HostClock
{
public:
    struct Place { double seconds = 0.0; std::uint32_t run = 0; bool known = false; };      // run: changes when the position jumps

    void prepare (double newRate) noexcept   { rate = newRate; reset(); }
    void reset() noexcept                    { count = 0; reported = std::numeric_limits<double>::quiet_NaN(); }

    // `position`: the stream position of the sample that the host says is at `seconds`. Has to grow from call to call.
    void set (std::int64_t position, double seconds) noexcept
    {
        bool known = std::abs (seconds) < farthest;                       // false for NaN
        const Stretch* now = count > 0 ? &at (count - 1) : nullptr;
        if (known && now != nullptr)
        {
            const double expected = now->known ? now->seconds + static_cast<double> (position - now->start) / rate : seconds;
            const bool repeated = seconds == reported;
            if (now->known && std::abs (seconds - expected) <= rounding) { reported = seconds; return; }
            if (repeated && (! now->known || expected - seconds > 0.0))   // not updated, or standing still
            {
                if (now->known && expected - seconds < patience) return;
                known = false;
            }
        }
        reported = seconds;
        if (! known && (now == nullptr || ! now->known)) return;          // still unknown

        std::uint32_t run = now != nullptr ? now->run : 0;
        if (! known || now == nullptr || ! now->known
            || std::abs (seconds - now->seconds - static_cast<double> (position - now->start) / rate) > slip) ++run;
        if (now != nullptr && now->start == position) --count;
        if (count == size) { first = (first + 1) % size; --count; }
        at (count++) = { position, seconds, run, known };
    }

    Place find (std::int64_t position) const noexcept
    {
        for (int i = count - 1; i >= 0; --i)
        {
            const Stretch& s = at (i);
            if (s.start > position) continue;
            if (! s.known) return {};
            return { s.seconds + static_cast<double> (position - s.start) / rate, s.run, true };
        }
        return {};
    }

private:
    static constexpr double farthest = 1.44e6;      // 400 h
    static constexpr double rounding = 0.001;       // smaller differences are ignored: positions in ticks or milliseconds
    static constexpr double slip     = 0.010;       // up to this the clock is corrected but goes on
    static constexpr double patience = 0.250;       // the same position for longer than that: it stands still
    static constexpr int    size     = 128;         // more jumps than that within the lag of the detector: the oldest are forgotten

    struct Stretch { std::int64_t start = 0; double seconds = 0.0; std::uint32_t run = 0; bool known = false; };
    Stretch&       at (int i) noexcept         { return stretches[static_cast<size_t> ((first + i) % size)]; }
    const Stretch& at (int i) const noexcept   { return stretches[static_cast<size_t> ((first + i) % size)]; }

    std::array<Stretch, size> stretches;
    int first = 0, count = 0;
    double rate = 48000.0, reported = 0.0;
};

// Puts pitch and level on the grid of the recording. The level is known at once, the pitch one detector lag later, and what the detector
// says about a leap is only right after the leap has been confirmed; so a frame is finished some milliseconds after its audio.
class SungRecorder
{
public:
    void prepare (double newRate) noexcept   { rate = newRate; reset(); }
    void reset() noexcept                    { cellCount = hopCount = 0; }

    // mono[0] is at `place`, all of it in one stretch.
    void audio (const HostClock::Place& place, const float* mono, int n) noexcept
    {
        for (int i = 0; i < n;)
        {
            const double t = place.seconds + i / rate;
            const auto   k = static_cast<long long> (std::floor (t / frame + 0.5));
            const double left = std::ceil (((static_cast<double> (k) + 0.5) * frame - t) * rate - 1.0e-6);
            const int    end = i + static_cast<int> (std::clamp (left, 1.0, static_cast<double> (n - i)));
            Cell& c = cell (k, place.run);
            c.samples += end - i;
            for (; i < end; ++i) c.level = std::max (c.level, std::abs (mono[i]));
        }
    }

    // Once per detector hop: the pitch at `place` (MIDI, < 0 = unvoiced). `emit (SungPoint)` gets the frames that are complete.
    template <class F> void pitch (const HostClock::Place& place, float midi, float confidence, double hopSeconds, F&& emit) noexcept
    {
        const int waiting = std::clamp (static_cast<int> (std::ceil (settle / hopSeconds)), 1, static_cast<int> (hops.size()) - 1);
        for (int i = std::min (hopCount, static_cast<int> (hops.size()) - 1); i > 0; --i) hops[static_cast<size_t> (i)] = hops[static_cast<size_t> (i - 1)];
        hops[0] = { place, midi, confidence };
        hopCount = std::min (hopCount + 1, static_cast<int> (hops.size()));
        repairLeap (waiting);
        if (hopCount > waiting) assign (hops[static_cast<size_t> (waiting)], emit);
    }

    bool busy() const noexcept   { return cellCount > 0; }
    void setForesight (int hopsEarly) noexcept   { foresight = hopsEarly; }

    // The detector starts anew: what it knew so far is final.
    template <class F> void flush (F&& emit) noexcept
    {
        for (int i = hopCount - 1; i >= 0; --i) assign (hops[static_cast<size_t> (i)], emit);
        hopCount = 0;
    }

private:
    static constexpr double frame = SungTake::frameSeconds;
    static constexpr double settle = 0.013;         // seconds the detector needs at most to get over a leap
    static constexpr float  sure = 0.5f;            // confidence
    static constexpr float  leap = 0.7f;            // semitones

    struct Cell { long long k = 0; std::uint32_t run = 0; int samples = 0, voiced = 0, total = 0; float level = 0.0f; std::array<float, 8> midi {}; };
    struct Hop  { HostClock::Place place; float midi = -1.0f, confidence = 0.0f; };

    static bool isSure (const Hop& h) noexcept   { return h.midi >= 0.0f && h.confidence >= sure; }

    // When the voice leaps, the detector sticks to the old pitch without conviction, or says nothing, until it is sure of the new one.
    // The leap was where the conviction ended, or `foresight` hops later: the long window of low voices sees it coming.
    void repairLeap (int waiting) noexcept
    {
        if (hopCount < 3 || ! isSure (hops[0]) || isSure (hops[1])) return;
        int from = 1;
        while (from < hopCount && from <= waiting && ! isSure (hops[static_cast<size_t> (from)])) ++from;
        if (from >= hopCount || from > waiting || std::abs (hops[static_cast<size_t> (from)].midi - hops[0].midi) < leap) return;
        const float old = hops[static_cast<size_t> (from)].midi;
        for (int i = 1; i < from; ++i) hops[static_cast<size_t> (i)].midi = from - i <= foresight ? old : hops[0].midi;
    }

    Cell& cell (long long k, std::uint32_t run) noexcept
    {
        for (int i = cellCount - 1; i >= std::max (0, cellCount - 3); --i)
            if (at (i).k == k && at (i).run == run) return at (i);
        if (cellCount == static_cast<int> (cells.size())) { first = (first + 1) % static_cast<int> (cells.size()); --cellCount; }
        Cell& c = at (cellCount++);
        c = {};
        c.k = k;
        c.run = run;
        return c;
    }

    template <class F> void assign (const Hop& h, F&& emit) noexcept
    {
        const auto k = static_cast<long long> (std::floor (h.place.seconds / frame + 0.5));
        for (int i = 0; h.place.known && i < cellCount; ++i)
            if (at (i).k == k && at (i).run == h.place.run)
            {
                Cell& c = at (i);
                ++c.total;
                if (h.midi >= 0.0f && c.voiced < static_cast<int> (c.midi.size())) c.midi[static_cast<size_t> (c.voiced++)] = h.midi;
                finish (i, emit);
                return;
            }
        // After the end of the recording, or of a stretch of it.
        int done = cellCount;
        while (done > 0 && at (done - 1).total == 0) --done;
        finish (done, emit);
    }

    // The first `n` cells are complete.
    template <class F> void finish (int n, F&& emit) noexcept
    {
        for (int i = 0; i < n; ++i)
        {
            Cell& c = at (0);
            if (c.total > 0 && c.samples >= static_cast<int> (0.5 * frame * rate))
            {
                float midi = -1.0f;
                if (2 * c.voiced >= c.total && c.voiced > 0)
                {
                    const auto middle = c.midi.begin() + (c.voiced - 1) / 2;
                    std::nth_element (c.midi.begin(), middle, c.midi.begin() + c.voiced);
                    midi = *middle;
                }
                emit (SungPoint { static_cast<double> (c.k) * frame, midi, c.level });
            }
            first = (first + 1) % static_cast<int> (cells.size());
            --cellCount;
        }
    }

    Cell& at (int i) noexcept   { return cells[static_cast<size_t> ((first + i) % static_cast<int> (cells.size()))]; }

    double rate = 48000.0;
    std::array<Cell, 32> cells;         // oldest first
    std::array<Hop, 40>  hops;          // newest first
    int first = 0, cellCount = 0, hopCount = 0, foresight = 0;
};

struct NoteEvent { std::int64_t time = 0; int note = 0; bool on = false; };

// Control values of one block that do not depend on the lane.
struct FormantControls
{
    std::vector<float> shift, follow;     // frequency factor; 0 = formants stay, 1 = formants follow the pitch
};

struct Lane
{
    std::unique_ptr<IPitchShifter> shifter;
    PitchDetector  detector;
    LevelGate      gate;
    PitchCorrector corrector;
    std::vector<ShiftFrame> frames;
    std::array<std::vector<float>, maxChannels> wet;

    VoiceType   voice   = VoiceType::altoTenor;
    QualityMode quality = QualityMode::highQuality;
    int latency = 0, controlLag = 0;
    int reach = 0;                      // what the corrector says at stream position s is heard with the input of s - reach
    int noteCursor = 0;                 // see NoteMap::at

    // Interpolation between two corrector results. The ramp needs one hop, which is part of controlLag.
    float ratioFrom = 1.0f, ratioTo = 1.0f, f0From = 0.0f, f0To = 0.0f;
    float ratioNow = 1.0f;
    int   pos = 0, length = 1, rampStart = 0, rampEnd = 1;
    bool  f0Steps = false;
    int   sinceRefresh = 0;
    CorrectorOutput last;
    float lastConfidence = 0.0f;
    PitchEstimate heard;                // what the detector said last, 0 Hz = no voice
    double rate = 48000.0;

    // Note events wait until the audio they were played with is the audio being analysed.
    std::array<NoteEvent, 256> notes;
    int noteHead = 0, noteCount = 0;

    void reset() noexcept
    {
        detector.reset();
        gate.reset();
        corrector.reset();
        shifter->reset();
        ratioFrom = ratioTo = ratioNow = 1.0f;
        f0From = f0To = 0.0f;
        pos = 0; length = 1; rampStart = 0; rampEnd = 1;
        f0Steps = false;
        sinceRefresh = 0;
        last = {};
        lastConfidence = 0.0f;
        heard = {};
        noteCursor = 0;
        noteHead = noteCount = 0;
    }

    void configure (VoiceType v, QualityMode q, const EngineParams& p) noexcept
    {
        voice = v;
        quality = q;
        detector.setVoiceType (v);
        detector.setTracking (p.tracking);
        gate.setHop (detector.hopSamples());
        corrector.setParams (p.corrector);
        shifter->setVoiceType (v);
        shifter->setQuality (q);
        controlLag = std::max (0, detector.lagSamples()) + std::max (1, detector.hopSamples());
        shifter->setControlLag (controlLag);
        reset();
        latency = std::max (0, shifter->latencySamples());

        // With high quality the control waits for its audio. The short latencies leave no time for that: the newest control counts, for
        // the audio that is played next (live; 1.4 ms later when the formant filter has to follow) or for the frame in the making, half
        // a latency earlier (low latency). Measured to 1 ms.
        const int little = static_cast<int> (0.0005 * rate);
        reach = q == QualityMode::live ? latency + little - static_cast<int> (0.0014 * rate) : q == QualityMode::lowLatency ? latency / 2 + little : controlLag;
        reach = std::min (reach, controlLag);
    }

    void applyNote (const NoteEvent& e) noexcept
    {
        if (e.on) corrector.noteOn (e.note);
        else      corrector.noteOff (e.note);
    }

    void applyOldestNote() noexcept
    {
        applyNote (notes[static_cast<size_t> (noteHead)]);
        noteHead = (noteHead + 1) % static_cast<int> (notes.size());
        --noteCount;
    }

    void pushNote (const NoteEvent& e) noexcept
    {
        if (noteCount == static_cast<int> (notes.size())) applyOldestNote();
        notes[static_cast<size_t> ((noteHead + noteCount) % static_cast<int> (notes.size()))] = e;
        ++noteCount;
    }

    void dropNotes() noexcept
    {
        noteHead = noteCount = 0;
        corrector.allNotesOff();
    }

    // The edited note for a corrector result at stream position `now`, which is reached one hop later.
    const Note* noteFor (const NoteMap& map, const HostClock& clock, std::int64_t now) noexcept
    {
        const auto place = clock.find (now + std::max (1, detector.hopSamples()) - reach);
        return place.known ? map.at (place.seconds, noteCursor) : nullptr;
    }

    // The detector has a new estimate at stream position `now`.
    void refresh (std::int64_t now, const Note* note) noexcept
    {
        while (noteCount > 0 && notes[static_cast<size_t> (noteHead)].time + controlLag <= now)
            applyOldestNote();

        PitchEstimate aligned = detector.latest();
        if (! isFiniteBits (aligned.hz) || aligned.hz <= 0.0f) { aligned.hz = 0.0f; aligned.voiced = false; }
        aligned.confidence = cleanParam (aligned.confidence, 0.0f, 1.0f, 0.0f);

        // Live plays audio from a few milliseconds ago; the centre pitch is older than that, so vibrato is corrected
        // late. early() is the edge view while it still agrees with the tracked note. Leaps stay on the centre: the
        // edge's compromise period would smear them. The recording keeps the centre pitch at its own lag.
        PitchEstimate drive = aligned;
        if (quality == QualityMode::live)
        {
            PitchEstimate fast = detector.early();
            if (! isFiniteBits (fast.hz) || fast.hz <= 0.0f) { fast.hz = 0.0f; fast.voiced = false; }
            fast.confidence = cleanParam (fast.confidence, 0.0f, 1.0f, 0.0f);
            if (fast.voiced) drive = fast;
        }

        // The shifter still sees every periodic sound, only the corrector is spared the noise.
        const bool open = gate.update (aligned);
        PitchEstimate sung = drive;
        if (! open) { sung.hz = 0.0f; sung.voiced = false; }
        last = corrector.process (sung, std::max (1, sinceRefresh), note);
        heard = aligned;
        if (! open) { heard.hz = 0.0f; heard.voiced = false; }
        lastConfidence = drive.confidence;
        const float ratio = cleanParam (last.ratio, 0.25f, 4.0f, 1.0f);

        ratioFrom = ratioNow;
        ratioTo   = ratio;
        f0From    = f0To;
        f0To      = drive.voiced ? drive.hz : 0.0f;
        pos       = 0;
        length    = std::max (1, detector.hopSamples());

        // Glides are interpolated over the whole hop. Real steps are placed in its middle and kept short.
        f0Steps = (f0From > 0.0f) != (f0To > 0.0f) || f0To > 1.06f * f0From || f0From > 1.06f * f0To;
        const bool step = f0Steps || ratioTo > 1.03f * ratioFrom || ratioFrom > 1.03f * ratioTo;
        const int  half = step ? std::max (1, length / 8) : length;
        rampStart = step ? std::max (0, length / 2 - half) : 0;
        rampEnd   = step ? std::max (rampStart + 1, length / 2 + half) : length;
        sinceRefresh = 0;
    }

    void nextFrame (ShiftFrame& f) noexcept
    {
        float t;
        if (pos >= rampEnd)         { t = 1.0f; ratioNow = ratioTo; }
        else if (pos <= rampStart)  { t = 0.0f; ratioNow = ratioFrom; }
        else
        {
            t = static_cast<float> (pos - rampStart) / static_cast<float> (rampEnd - rampStart);
            ratioNow = ratioFrom + t * (ratioTo - ratioFrom);
        }
        f.ratio = ratioNow;
        f.f0Hz  = f0Steps ? (t < 0.5f ? f0From : f0To) : f0From + t * (f0To - f0From);
        if (pos < rampEnd) ++pos;
    }
};
} // namespace

struct Engine::Impl
{
    explicit Impl (ShifterKind kind)
    {
        for (auto& lane : lanes) lane.shifter = createShifter (kind);
        for (auto& row : latencyTable) for (auto& l : row) l.store (0, std::memory_order_relaxed);
    }

    //==============================================================================
    void prepare (double newRate, int maxBlock, int numChannels)
    {
        rate       = std::isfinite (newRate) && newRate > 1000.0 ? newRate : 48000.0;
        channels   = std::clamp (numChannels, 1, maxChannels);
        innerBlock = std::clamp (maxBlock, 1, maxInnerBlock);
        const auto block = static_cast<size_t> (innerBlock);

        for (auto& lane : lanes)
        {
            lane.shifter->prepare (rate, innerBlock, channels);
            lane.detector.prepare (rate);
            lane.gate.prepare (rate);
            lane.corrector.prepare (rate);
            lane.rate = rate;
            lane.frames.assign (block, {});
            for (auto& w : lane.wet) w.assign (block, 0.0f);
        }

        int longest = 0;
        for (int v = 0; v < numVoices; ++v)
            for (int q = 0; q < numQualities; ++q)
            {
                auto& s = *lanes[0].shifter;
                s.setVoiceType (static_cast<VoiceType> (v));
                s.setQuality (static_cast<QualityMode> (q));
                const int l = std::max (0, s.latencySamples());
                latencyTable[static_cast<size_t> (v)][static_cast<size_t> (q)].store (l, std::memory_order_relaxed);
                longest = std::max (longest, l);
            }

        size_t size = 1;
        while (size < static_cast<size_t> (longest) + block + 1) size *= 2;
        ringMask = static_cast<std::int64_t> (size) - 1;
        for (auto& d : dryRing) d.assign (size, 0.0f);
        for (auto& d : wetIn)   d.assign (block, 0.0f);
        for (auto& d : dryNow)  d.assign (block, 0.0f);
        for (auto& d : wetNow)  d.assign (block, 0.0f);
        mono.assign (block, 0.0f);
        formant.shift.assign (block, 1.0f);
        formant.follow.assign (block, 0.0f);

        autoSetup.prepare (rate);
        downmix.prepare (rate);
        for (auto* r : { &mix, &gain, &throat, &follow })
            r->rounding = static_cast<float> (1.0 - std::exp (-1.0 / (rate * 0.002)));
        smoothLength = samples (0.020);
        bypassLength = samples (0.015);
        fadeLength   = samples (0.030);
        traceInterval = rate * 0.010;
        outputGuard.prepare (rate, longest + samples (0.050));
        clock.prepare (rate);
        recorder.prepare (rate);
        prepared = true;
        reset();
    }

    int samples (double seconds) const noexcept { return std::max (1, static_cast<int> (rate * seconds + 0.5)); }

    void reset() noexcept
    {
        if (! prepared) return;
        for (auto& d : dryRing) std::fill (d.begin(), d.end(), 0.0f);
        downmix.reset();
        outputGuard.reset();
        now = 0;
        clock.reset();
        recorder.reset();
        nextTrace = traceInterval;
        tracePeak = 0.0f;
        numHeld = 0;
        nextLane = -1;
        fadePos = 0;
        snapSmoothers();
        lanes[static_cast<size_t> (active)].configure (params.voice, params.quality, params);
        fresh = true;
    }

    void snapSmoothers() noexcept
    {
        mix.snap (params.mix);
        gain.snap (gainFactor());
        bypass.snap (params.bypass ? 1.0f : 0.0f);
        throat.snap (params.formantShiftSt);
        follow.snap (params.formantPreserve ? 0.0f : 1.0f);
        throatFactor = semitonesToRatio (throat.value);
    }

    float gainFactor() const noexcept { return params.outputGainDb <= -99.9f ? 0.0f : std::pow (10.0f, params.outputGainDb / 20.0f); }

    //==============================================================================
    void setParams (const EngineParams& p) noexcept
    {
        params = sanitised (p);
        currentIndex.store (static_cast<int> (params.voice) * numQualities + static_cast<int> (params.quality), std::memory_order_relaxed);
        if (! prepared) return;

        if (fresh)      // nothing has been heard yet: no fades
        {
            snapSmoothers();
            auto& lane = lanes[static_cast<size_t> (active)];
            if (lane.voice != params.voice || lane.quality != params.quality)
            {
                lane.configure (params.voice, params.quality, params);
                replayHeldNotes (lane);
            }
        }
        else
        {
            mix.go (params.mix, smoothLength);
            gain.go (gainFactor(), smoothLength);
            bypass.go (params.bypass ? 1.0f : 0.0f, bypassLength);
            throat.go (params.formantShiftSt, smoothLength);
            follow.go (params.formantPreserve ? 0.0f : 1.0f, smoothLength);
        }

        updateTransition();
        applyLaneParams (lanes[static_cast<size_t> (active)]);
        if (nextLane >= 0) applyLaneParams (lanes[static_cast<size_t> (nextLane)]);
    }

    void applyLaneParams (Lane& lane) noexcept
    {
        lane.detector.setTracking (params.tracking);
        lane.corrector.setParams (params.corrector);
    }

    // Starts, retargets or abandons the move to another voice / quality. A crossfade that has begun is always finished first.
    void updateTransition() noexcept
    {
        const auto wanted = [this] (const Lane& l) { return l.voice == params.voice && l.quality == params.quality; };

        if (nextLane >= 0)
        {
            if (fadePos > 0 || wanted (lanes[static_cast<size_t> (nextLane)])) return;
            nextLane = -1;
        }
        if (wanted (lanes[static_cast<size_t> (active)])) return;

        nextLane = 1 - active;
        auto& lane = lanes[static_cast<size_t> (nextLane)];
        lane.configure (params.voice, params.quality, params);
        lane.gate.inherit (lanes[static_cast<size_t> (active)].gate);
        replayHeldNotes (lane);
        fadePos = -(lane.latency + lane.controlLag + samples (0.120));
    }

    //==============================================================================
    void replayHeldNotes (Lane& lane) noexcept
    {
        for (int i = 0; i < numHeld; ++i) lane.corrector.noteOn (held[static_cast<size_t> (i)]);
    }

    void note (int n, bool on) noexcept
    {
        if (n < 0 || n > 127) return;
        int kept = 0;
        for (int i = 0; i < numHeld; ++i)
            if (held[static_cast<size_t> (i)] != n) held[static_cast<size_t> (kept++)] = held[static_cast<size_t> (i)];
        numHeld = kept;
        if (on) held[static_cast<size_t> (numHeld++)] = n;

        if (! prepared) return;
        lanes[static_cast<size_t> (active)].pushNote ({ now, n, on });
        if (nextLane >= 0) lanes[static_cast<size_t> (nextLane)].pushNote ({ now, n, on });
    }

    void allNotesOff() noexcept
    {
        numHeld = 0;
        if (! prepared) return;
        for (auto& lane : lanes) lane.dropNotes();
    }

    //==============================================================================
    void process (const float* const* in, float* const* out, int numChannels, int numSamples, double hostSeconds) noexcept
    {
        if (numSamples <= 0 || numChannels <= 0) return;
        if (! prepared)
        {
            for (int c = 0; c < numChannels; ++c)
                std::memmove (out[c], in[c], sizeof (float) * static_cast<size_t> (numSamples));
            return;
        }

        const DenormalGuard guard;
        fresh = false;
        clock.set (now, hostSeconds);
        const int used = std::min (numChannels, channels);
        for (int done = 0; done < numSamples;)
        {
            const int n = std::min (innerBlock, numSamples - done);
            processInner (in, out, used, done, n);
            done += n;
        }
        for (int c = used; c < numChannels; ++c)
            std::fill (out[c], out[c] + numSamples, 0.0f);
    }

    void processInner (const float* const* in, float* const* out, int used, int offset, int n) noexcept
    {
        const auto count = static_cast<size_t> (n);

        // Input: cleaned into the dry ring (bit-exact for finite input) and, limited, into the shifter input.
        for (int c = 0; c < channels; ++c)
        {
            const float* src = in[c < used ? c : 0] + offset;
            float* ring = dryRing[static_cast<size_t> (c)].data();
            float* wi   = wetIn[static_cast<size_t> (c)].data();
            for (int i = 0; i < n; ++i)
            {
                const float x = finiteOr (src[i], 0.0f);
                ring[(now + i) & ringMask] = x;
                wi[i] = std::clamp (x, -wetInputLimit, wetInputLimit);
            }
        }

        if (channels == 2)
            for (int i = 0; i < n; ++i) mono[static_cast<size_t> (i)] = downmix.process (wetIn[0][static_cast<size_t> (i)], wetIn[1][static_cast<size_t> (i)]);
        else
            std::memcpy (mono.data(), wetIn[0].data(), sizeof (float) * count);

        autoSetup.process (mono.data(), n);
        if (recording)
            if (const auto place = clock.find (now); place.known) recorder.audio (place, mono.data(), n);       // one stretch: see process()
        fillFormantControls (n);

        auto& a = lanes[static_cast<size_t> (active)];
        runLane (a, n, true);
        gatherLane (a, n);
        if (nextLane >= 0) blendNextLane (n);
        guardWet (n);

        // Mix, gain, bypass. Every stage is bit-transparent at its end positions.
        for (int i = 0; i < n; ++i)
        {
            const float m = mix.next(), g = gain.next(), b = smoothStep (bypass.next());
            for (int c = 0; c < used; ++c)
            {
                const float dry = dryNow[static_cast<size_t> (c)][static_cast<size_t> (i)];
                const float wet = wetNow[static_cast<size_t> (c)][static_cast<size_t> (i)];
                const float processed = (m >= 1.0f ? wet : m <= 0.0f ? dry : dry + m * (wet - dry)) * g;
                out[c][offset + i] = b >= 1.0f ? dry : b <= 0.0f ? processed : processed + b * (dry - processed);
            }
        }
        now += n;
    }

    void fillFormantControls (int n) noexcept
    {
        for (int i = 0; i < n; ++i)
        {
            if (throat.moving()) throatFactor = semitonesToRatio (throat.next());
            formant.shift[static_cast<size_t> (i)]  = throatFactor;
            formant.follow[static_cast<size_t> (i)] = follow.next();
        }
    }

    void runLane (Lane& lane, int n, bool reports) noexcept
    {
        for (int i = 0; i < n; ++i)
        {
            const auto k = static_cast<size_t> (i);
            const float x = mono[k];
            if (reports) tracePeak = std::max (tracePeak, std::abs (x));

            ++lane.sinceRefresh;
            lane.gate.push (x);
            if (lane.detector.pushSample (x))
            {
                const int hop = lane.sinceRefresh;
                lane.refresh (now + i, noteMap != nullptr ? lane.noteFor (*noteMap, clock, now + i) : nullptr);
                if (reports) report (lane, now + i, hop);
            }

            auto& f = lane.frames[k];
            lane.nextFrame (f);
            const float amount = formant.follow[k];
            const float moved  = amount <= 0.0f ? 1.0f : amount >= 1.0f ? f.ratio : std::exp2 (amount * std::log2 (f.ratio));
            f.formantRatio = std::clamp (moved * formant.shift[k], 0.25f, 4.0f);
        }

        const float* ins[maxChannels] = { wetIn[0].data(), wetIn[1].data() };
        float* outs[maxChannels]      = { lane.wet[0].data(), lane.wet[1].data() };
        lane.shifter->process (ins, outs, channels, n, lane.frames.data());

        // Safety net: a non-finite value must neither reach the host nor stay in a feedback path.
        bool broken = false;
        for (int c = 0; c < channels; ++c)
            for (int i = 0; i < n; ++i)
                if (! isFiniteBits (outs[c][i])) { outs[c][i] = 0.0f; broken = true; }
        if (broken) lane.shifter->reset();
    }

    void gatherLane (const Lane& lane, int n) noexcept
    {
        for (int c = 0; c < channels; ++c)
        {
            const auto ch = static_cast<size_t> (c);
            std::memcpy (wetNow[ch].data(), lane.wet[ch].data(), sizeof (float) * static_cast<size_t> (n));
            const float* ring = dryRing[ch].data();
            for (int i = 0; i < n; ++i)
                dryNow[ch][static_cast<size_t> (i)] = ring[(now + i - lane.latency) & ringMask];
        }
    }

    void blendNextLane (int n) noexcept
    {
        auto& lane = lanes[static_cast<size_t> (nextLane)];
        runLane (lane, n, false);

        const float scale = 1.0f / static_cast<float> (fadeLength);
        for (int i = 0; i < n; ++i)
        {
            const int p = fadePos + i + 1;
            if (p <= 0) continue;
            const float g = p >= fadeLength ? 1.0f : smoothStep (static_cast<float> (p) * scale);
            const auto k = static_cast<size_t> (i);
            for (size_t c = 0; c < static_cast<size_t> (channels); ++c)
            {
                const float dry = dryRing[c][static_cast<size_t> ((now + i - lane.latency) & ringMask)];
                dryNow[c][k] = g >= 1.0f ? dry : dryNow[c][k] + g * (dry - dryNow[c][k]);
                wetNow[c][k] = g >= 1.0f ? lane.wet[c][k] : wetNow[c][k] + g * (lane.wet[c][k] - wetNow[c][k]);
            }
        }

        fadePos += n;
        if (fadePos >= fadeLength)
        {
            active = nextLane;
            nextLane = -1;
            recorder.flush (push());    // the other detector has another lag
            fadePos = 0;
            updateTransition();         // the settings may have changed again during the crossfade
        }
    }

    // A pitch shifter fed with garbage can get much louder than its input. Ears and speakers come first.
    void guardWet (int n) noexcept
    {
        for (int i = 0; i < n; ++i)
        {
            const auto k = static_cast<size_t> (i);
            float inPeak = std::abs (wetIn[0][k]), outPeak = std::abs (wetNow[0][k]);
            if (channels == 2)
            {
                inPeak  = std::max (inPeak, std::abs (wetIn[1][k]));
                outPeak = std::max (outPeak, std::abs (wetNow[1][k]));
            }
            const float g = outputGuard.process (inPeak, outPeak);
            if (g < 1.0f)
                for (size_t c = 0; c < static_cast<size_t> (channels); ++c) wetNow[c][k] *= g;
        }
    }

    //==============================================================================
    void report (const Lane& lane, std::int64_t position, int hop) noexcept
    {
        const bool voiced = lane.last.detectedMidi >= 0.0f && isFiniteBits (lane.last.detectedMidi);
        if (recording || recorder.busy()) record (lane, position, hop);

        if (keyResetRequested.exchange (false, std::memory_order_acq_rel))
        {
            keyFinder.reset();
            publishKey();
        }
        if (voiced && lane.lastConfidence > 0.5f)
            keyFinder.add (lane.last.detectedMidi, static_cast<float> (hop / rate));

        if (static_cast<double> (position + 1) < nextTrace) return;
        nextTrace += traceInterval;

        TracePoint p;
        p.detectedMidi = voiced ? lane.last.detectedMidi : -1.0f;
        p.targetMidi   = finiteOr (lane.last.targetMidi, -1.0f);
        p.outputMidi   = finiteOr (lane.last.outputMidi, -1.0f);
        p.level        = tracePeak;
        tracePeak = 0.0f;

        const auto head = traceHead.load (std::memory_order_relaxed);
        if (head - traceTail.load (std::memory_order_acquire) < trace.size())   // full: nobody is listening, drop the point
        {
            trace[head % trace.size()] = p;
            traceHead.store (head + 1, std::memory_order_release);
        }

        if (++pointsSinceKey >= 20)
        {
            pointsSinceKey = 0;
            publishKey();
        }
    }

    void record (const Lane& lane, std::int64_t position, int hop) noexcept
    {
        const bool voiced = lane.heard.voiced && lane.heard.hz > 0.0f;
        // What the detector says is somewhat older than it announces. Measured with vibrato and slides on voice-like signals.
        const double older = lane.voice == VoiceType::soprano ? 0.0025 : 0.0015;
        recorder.setForesight (static_cast<int> (std::lround ((lane.voice == VoiceType::bassInstrument ? 0.004 : lane.voice == VoiceType::lowMale ? 0.002 : 0.0) * rate / std::max (1, hop))));
        recorder.pitch (clock.find (position - lane.detector.lagSamples() - static_cast<int> (older * rate)), voiced ? hzToMidi (lane.heard.hz) : -1.0f, lane.heard.confidence, hop / rate, push());
    }

    // Finished frames go to the message thread. Full: nobody is listening, drop them.
    struct Push
    {
        Impl& e;
        void operator() (const SungPoint& p) const noexcept
        {
            const auto head = e.sungHead.load (std::memory_order_relaxed);
            if (head - e.sungTail.load (std::memory_order_acquire) >= e.sungPoints.size()) return;
            e.sungPoints[head % e.sungPoints.size()] = p;
            e.sungHead.store (head + 1, std::memory_order_release);
        }
    };
    Push push() noexcept   { return { *this }; }

    int popRecording (SungPoint* dst, int maxPoints) noexcept
    {
        if (dst == nullptr || maxPoints <= 0) return 0;
        const auto tail  = sungTail.load (std::memory_order_relaxed);
        const auto ready = sungHead.load (std::memory_order_acquire) - tail;
        const auto n     = std::min (ready, static_cast<std::uint32_t> (maxPoints));
        for (std::uint32_t i = 0; i < n; ++i) dst[i] = sungPoints[(tail + i) % sungPoints.size()];
        sungTail.store (tail + n, std::memory_order_release);
        return static_cast<int> (n);
    }

    int popTrace (TracePoint* dst, int maxPoints) noexcept
    {
        if (dst == nullptr || maxPoints <= 0) return 0;
        const auto tail  = traceTail.load (std::memory_order_relaxed);
        const auto ready = traceHead.load (std::memory_order_acquire) - tail;
        const auto n     = std::min (ready, static_cast<std::uint32_t> (maxPoints));
        for (std::uint32_t i = 0; i < n; ++i) dst[i] = trace[(tail + i) % trace.size()];
        traceTail.store (tail + n, std::memory_order_release);
        return static_cast<int> (n);
    }

    // Key estimate packed into one word: confidence bits | scale << 8 | key.
    static std::uint64_t pack (const KeyEstimate& e) noexcept
    {
        const float c = cleanParam (e.confidence, 0.0f, 1.0f, 0.0f);
        std::uint32_t bits;
        std::memcpy (&bits, &c, sizeof bits);
        return (static_cast<std::uint64_t> (bits) << 32)
             | (static_cast<std::uint64_t> (static_cast<int> (e.scale) & 0xff) << 8)
             | static_cast<std::uint64_t> (e.key & 0xff);
    }
    static KeyEstimate unpack (std::uint64_t v) noexcept
    {
        KeyEstimate e;
        const auto bits = static_cast<std::uint32_t> (v >> 32);
        std::memcpy (&e.confidence, &bits, sizeof bits);
        e.scale = static_cast<Scale> ((v >> 8) & 0xff);
        e.key   = static_cast<int> (v & 0xff);
        return e;
    }
    void publishKey() noexcept { keyWord.store (pack (keyFinder.estimate()), std::memory_order_release); }

    //==============================================================================
    std::array<Lane, 2> lanes;
    int  active = 0, nextLane = -1;
    int  fadePos = 0;                   // < 0 while the next lane warms up
    int  fadeLength = 1;

    EngineParams params;
    bool prepared = false, fresh = true;
    double rate = 48000.0;
    int  channels = 1, innerBlock = 1, smoothLength = 1, bypassLength = 1;
    std::int64_t now = 0, ringMask = 0;

    std::array<std::vector<float>, maxChannels> dryRing, wetIn, dryNow, wetNow;
    std::vector<float> mono;
    AnalysisDownmix downmix;
    AutoSetup autoSetup;
    FormantControls formant;
    OutputGuard outputGuard;
    Ramp mix, gain, bypass, throat, follow;
    float throatFactor = 1.0f;

    std::array<int, 128> held {};       // oldest first
    int numHeld = 0;

    HostClock clock;
    const NoteMap* noteMap = nullptr;
    SungRecorder recorder;
    bool recording = false;

    // Audio thread -> UI
    std::array<SungPoint, 16384> sungPoints {};                 // 82 s
    std::atomic<std::uint32_t> sungHead { 0 }, sungTail { 0 };
    std::array<TracePoint, 1024> trace {};      // power of two: the free-running indices may wrap
    std::atomic<std::uint32_t> traceHead { 0 }, traceTail { 0 };
    double traceInterval = 480.0, nextTrace = 480.0;
    float  tracePeak = 0.0f;
    int    pointsSinceKey = 0;
    KeyFinder keyFinder;
    std::atomic<std::uint64_t> keyWord { pack ({}) };
    std::atomic<bool> keyResetRequested { false };

    std::array<std::array<std::atomic<int>, numQualities>, numVoices> latencyTable;
    std::atomic<int> currentIndex { static_cast<int> (VoiceType::altoTenor) * numQualities + static_cast<int> (QualityMode::highQuality) };

    static_assert (std::atomic<std::uint64_t>::is_always_lock_free && std::atomic<std::uint32_t>::is_always_lock_free);
};

Engine::Engine (ShifterKind kind) : impl (std::make_unique<Impl> (kind)) {}
Engine::~Engine() = default;

void Engine::prepare (double sampleRate, int maxBlock, int numChannels)   { impl->prepare (sampleRate, maxBlock, numChannels); }

// Clears all audio and note state and snaps the smoothers. The key statistics stay: they describe the song, not the stream.
void Engine::reset() noexcept                                             { const DenormalGuard guard; impl->reset(); }
void Engine::setParams (const EngineParams& p) noexcept                   { const DenormalGuard guard; impl->setParams (p); }

// Latency of the settings last given to setParams; the audio gets there after the crossfade (latency + about 0.2 s).
int Engine::latencySamples() const noexcept
{
    const auto i = static_cast<size_t> (impl->currentIndex.load (std::memory_order_relaxed));
    return impl->latencyTable[i / numQualities][i % numQualities].load (std::memory_order_relaxed);
}

int Engine::latencyFor (VoiceType v, QualityMode q) const noexcept
{
    const auto cv = static_cast<size_t> (cleanEnum (v, numVoices, VoiceType::altoTenor));
    const auto cq = static_cast<size_t> (cleanEnum (q, numQualities, QualityMode::highQuality));
    return impl->latencyTable[cv][cq].load (std::memory_order_relaxed);
}

void Engine::noteOn (int note) noexcept     { impl->note (note, true); }
void Engine::noteOff (int note) noexcept    { impl->note (note, false); }
void Engine::allNotesOff() noexcept         { impl->allNotesOff(); }

void Engine::process (const float* const* in, float* const* out, int numChannels, int numSamples, double hostSeconds) noexcept
{
    impl->process (in, out, numChannels, numSamples, hostSeconds);
}

void Engine::setNotes (const NoteMap* map) noexcept           { impl->noteMap = map != nullptr && ! map->empty() ? map : nullptr; }
void Engine::setRecording (bool on) noexcept                  { impl->recording = on; }
int Engine::popRecording (SungPoint* dst, int max) noexcept   { return impl->popRecording (dst, max); }

int Engine::popTrace (TracePoint* dst, int max) noexcept      { return impl->popTrace (dst, max); }
KeyEstimate Engine::keyEstimate() const noexcept              { return Impl::unpack (impl->keyWord.load (std::memory_order_acquire)); }

void Engine::startAuto() noexcept                     { impl->autoSetup.start(); }
void Engine::cancelAuto() noexcept                    { impl->autoSetup.cancel(); }
bool Engine::autoListening() const noexcept           { return impl->autoSetup.listening(); }
AutoResult Engine::autoResult() const noexcept        { return impl->autoSetup.result(); }

void Engine::requestKeyReset() noexcept
{
    impl->keyResetRequested.store (true, std::memory_order_release);
    impl->keyWord.store (Impl::pack ({}), std::memory_order_release);     // visible at once, even while the audio is stopped
}
} // namespace ovt
