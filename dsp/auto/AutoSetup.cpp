// "Auto": measures a few seconds of singing and turns the facts into settings.
//
// Audio thread   two private pitch detectors (low and high range) run while listening. Every 10 ms one frame with both pitches and
//                their quality goes into a fixed buffer of atomics; nothing else happens there. Long pauses are not recorded.
// Any thread     result() evaluates the recorded frames: one pitch track -> notes -> range, key, vibrato, tempo, breath.
// Pure           propose() maps the facts to settings by the rules written next to the code.
//
// All pitches are note numbers relative to A = 440 Hz.
#include "AutoSetup.h"
#include "../pitch/PitchDetector.h"

#include <bit>
#include <mutex>

namespace ovt
{
namespace
{
constexpr double kTwoPi        = 6.283185307179586476925;
constexpr double kFrameSec     = 0.010;
constexpr int    kMaxFrames    = 6000;      // 60 s including short gaps
constexpr int    kMinRun       = 6;         // frames; shorter voiced bits are clicks and consonants, they do not count
constexpr int    kPauseFrames  = 40;        // silence longer than this is not recorded
constexpr float  kSecondsNeeded = 7.0f;     // usable voice
constexpr float  kSecondsAtLeast = 5.0f;    // .. less is enough when it takes this many frames to get it: rap and speech are half consonants
constexpr int    kPatience     = 1000;
constexpr float  kKeyKnown     = 0.5f;      // confidence from which on the key heard in the voice is good enough to be used
constexpr float  kUsableConfidence = 0.45f;
constexpr float  kQuietDb      = -28.0f;    // relative to the loud parts: below are note tails, room, and mains hum, which has a pitch as well
constexpr float  kSilenceDb    = -60.0f;    // full scale
constexpr float  kMaxStep      = 1.5f;      // semitones from frame to frame

bool finite (float v) noexcept   { return (std::bit_cast<std::uint32_t> (v) & 0x7F800000u) != 0x7F800000u; }
float clean (float v, float lo, float hi) noexcept   { return finite (v) ? std::clamp (v, lo, hi) : lo; }

float ramp (float lo, float hi, float v) noexcept   { return std::clamp ((v - lo) / (hi - lo), 0.0f, 1.0f); }
float mixf (float a, float b, float t) noexcept     { return a + (b - a) * t; }

// One pitch in 32 bits: cents (0 = unvoiced) and confidence.
std::uint32_t pack (float midi, float confidence) noexcept
{
    const auto cents = static_cast<std::uint32_t> (std::clamp (midi, 0.01f, 150.0f) * 100.0f + 0.5f);
    return cents | (static_cast<std::uint32_t> (std::clamp (confidence, 0.0f, 1.0f) * 1000.0f) << 16);
}
struct Pitch { float midi = 0.0f, confidence = 0.0f; };
Pitch unpack (std::uint32_t w) noexcept   { return { static_cast<float> (w & 0xFFFFu) * 0.01f, static_cast<float> (w >> 16) * 0.001f }; }

// Averages the hops of one detector over a frame.
struct FrameAverage
{
    float midi = 0.0f, confidence = 0.0f;
    int   count = 0;
    long long frame = -1;

    void add (const PitchEstimate& e) noexcept
    {
        if (! e.voiced || ! finite (e.hz) || e.hz < 20.0f || ! finite (e.confidence)) return;
        const float m = hzToMidi (e.hz);
        if (count > 0 && std::abs (m - midi / static_cast<float> (count)) > 0.7f) { midi = confidence = 0.0f; count = 0; }    // jumped: the newer one counts
        midi += m; confidence += e.confidence; ++count;
    }
    std::uint32_t take() noexcept
    {
        const auto n = static_cast<float> (count);
        const std::uint32_t w = count > 0 ? pack (midi / n, confidence / n) : 0u;
        midi = confidence = 0.0f; count = 0;
        return w;
    }
};

// The two detectors overlap from 160 to 550 Hz. Outside of that only one of them can be right, and the other one, if it reports
// anything, reports a multiple or a fraction of the true pitch. A tone is also periodic over two of its periods, so a pitch above the
// low detector's range looks nearly as good an octave down; the opposite error costs a lot of periodicity.
Pitch choose (Pitch low, Pitch high) noexcept
{
    if (low.midi <= 0.0f)  return high;
    if (high.midi <= 0.0f) return low;
    if (std::abs (low.midi - high.midi) < 0.7f) return low.confidence > high.confidence ? low : high;
    return high.midi > low.midi ? (high.confidence >= low.confidence - 0.06f ? high : low)
                                : (low.confidence >= high.confidence ? low : high);
}

struct Note { int from = 0, to = 0; float midi = 0.0f; };       // frames [from, to)

template <typename It> float quantile (It first, It last, float q) noexcept     // reorders
{
    const auto n = last - first;
    if (n <= 0) return 0.0f;
    auto nth = first + std::clamp (static_cast<std::ptrdiff_t> (q * static_cast<float> (n)), std::ptrdiff_t { 0 }, n - 1);
    std::nth_element (first, nth, last);
    return *nth;
}

int wrap12 (int n) noexcept   { return ((n % 12) + 12) % 12; }

//======================================================================================================================
// Evaluates the recorded frames. About 110 kB, lives on the stack of the calling thread.
class Evaluation
{
public:
    Evaluation (const std::atomic<std::uint32_t>* lowTrack, const std::atomic<std::uint32_t>* highTrack, const std::atomic<float>* levels, int frames) noexcept
        : n (std::min (frames, kMaxFrames))
    {
        int count = 0;
        for (int i = 0; i < n; ++i)
        {
            const float level = levels[i].load (std::memory_order_relaxed);
            if (level > kSilenceDb) scratch[idx (count++)] = level;
        }
        const float quiet = std::max (kSilenceDb, quantile (scratch.begin(), scratch.begin() + count, 0.9f) + kQuietDb);

        for (int i = 0; i < n; ++i)
        {
            const Pitch p = choose (unpack (lowTrack[i].load (std::memory_order_relaxed)), unpack (highTrack[i].load (std::memory_order_relaxed)));
            midi[idx (i)] = levels[i].load (std::memory_order_relaxed) > quiet ? p.midi : 0.0f;
            confidence[idx (i)] = p.confidence;
        }
        dropShortRuns();
        removeOctaveErrors();
        measureVibrato();
        findNotes();
    }

    AutoResult facts() noexcept
    {
        AutoResult r;
        auto& v = r.voice;
        int count = 0;
        for (int i = 0; i < n; ++i) if (midi[idx (i)] > 0.0f) ++count;
        v.secondsVoiced = static_cast<float> (count * kFrameSec);
        count = 0;
        for (int k = 0; k < numNotes; ++k)
            for (int i = note (k).from; i < note (k).to; ++i) if (midi[idx (i)] > 0.0f) scratch[idx (count++)] = midi[idx (i)];
        if (count == 0) return r;
        // A little material (up to a tenth) far off everything else, with 5 empty semitones in between, is no part of the singing:
        // hum in the breaks, a cough, an octave error that lasted.
        std::sort (scratch.begin(), scratch.begin() + count);
        int first = 0, last = count;
        for (int i = 1; i < count; ++i)
            if (scratch[idx (i)] - scratch[idx (i - 1)] > 5.0f)
            {
                if (i * 10 <= count) first = i;
                else if ((count - i) * 10 <= count) { last = i; break; }
            }
        v.lowMidi  = quantile (scratch.begin() + first, scratch.begin() + last, 0.05f);
        v.highMidi = quantile (scratch.begin() + first, scratch.begin() + last, 0.95f);

        v.notesPerSecond = static_cast<float> (numNotes) / v.secondsVoiced;
        measureKey (r);
        v.vibratoCents  = vibratoCents;
        v.vibratoRateHz = vibratoRate;

        // Share of the signal that does not repeat from period to period, in steady notes. The detector's confidence is
        // (periodicity - 0.4) / 0.58.
        count = 0;
        for (int i = 2; i + 2 < n; ++i)
            if (midi[idx (i - 2)] > 0.0f && midi[idx (i + 2)] > 0.0f && std::abs (midi[idx (i + 2)] - midi[idx (i - 2)]) < 0.4f)
                scratch[idx (count++)] = 0.6f - 0.58f * confidence[idx (i)];
        const float aperiodic = quantile (scratch.begin(), scratch.begin() + count, 0.5f);
        v.breathiness = count > 0 ? ramp (-17.0f, -8.0f, 10.0f * std::log10 (std::max (aperiodic, 1.0e-4f))) : 0.0f;

        r.confidence = ramp (0.0f, kSecondsNeeded, v.secondsVoiced) * mixf (1.0f, 0.5f, v.breathiness) * ramp (0.0f, 4.0f, static_cast<float> (numNotes));
        return r;
    }

    int  noteCount() const noexcept   { return numNotes; }
    const Note& note (int i) const noexcept   { return notes[idx (i)]; }

private:
    static size_t idx (int i) noexcept   { return static_cast<size_t> (i); }

    // A run is a stretch of confident frames without jumps. Noise and hum give erratic pitches, hence short runs.
    void dropShortRuns() noexcept
    {
        for (int i = 0; i < n; ++i) if (confidence[idx (i)] < kUsableConfidence) midi[idx (i)] = 0.0f;
        for (int i = 0; i < n;)
        {
            if (midi[idx (i)] <= 0.0f) { ++i; continue; }
            int j = i + 1;
            while (j < n && midi[idx (j)] > 0.0f && std::abs (midi[idx (j)] - midi[idx (j - 1)]) < kMaxStep) ++j;
            if (j - i < kMinRun) for (int k = i; k < j; ++k) midi[idx (k)] = 0.0f;
            i = j;
        }
    }

    // A stretch that sits an octave (or a twelfth) away from everything around it, for less than 0.25 s and entered by a jump.
    void removeOctaveErrors() noexcept
    {
        for (int i = 1; i < n; ++i)
        {
            const float before = midi[idx (i - 1)], d = midi[idx (i)] - before;
            if (before <= 0.0f || midi[idx (i)] <= 0.0f || std::abs (d) < 10.0f) continue;
            int j = i;
            while (j < n && j - i < 25 && midi[idx (j)] > 0.0f && std::abs (midi[idx (j)] - before - d) < 2.0f) ++j;
            if (j < n && j - i < 25 && (midi[idx (j)] <= 0.0f || std::abs (midi[idx (j)] - before) < 4.0f))
                for (int k = i; k < j; ++k) midi[idx (k)] = 0.0f;
        }
    }

    // A new note starts after a gap, or when the pitch stays more than 0.65 st away from the running note for 50 ms:
    // long enough not to be fooled by vibrato up to about +-80 cent.
    void findNotes() noexcept
    {
        constexpr int minLength = 8, minAlone = 6, gapFrames = 3, moved = 5;
        const float distance = 0.65f + std::max (0.0f, 0.01f * vibratoCents - 0.5f);     // what is left of a wide vibrato at its edges
        int from = -1, away = 0, gap = 0;
        double sum = 0.0, count = 0.0;
        bool split = false;         // this piece touches another one: a glide leaves short pieces that are no notes
        int runStart = 0, notesBefore = 0;
        const auto finish = [&] (int to) noexcept
        {
            if (from >= 0 && to - from >= (split ? minLength : minAlone) && numNotes < static_cast<int> (notes.size()))
            {
                const int trim = std::min (4, (to - from) / 5);
                int c = 0;
                for (int k = from + trim; k < to - trim; ++k) if (steady[idx (k)] > 0.0f) scratch[idx (c++)] = steady[idx (k)];
                notes[idx (numNotes++)] = { from, to, quantile (scratch.begin(), scratch.begin() + c, 0.5f) };
            }
            from = -1; away = gap = 0; sum = count = 0.0;
        };
        // A short syllable that glides all the way falls into pieces that are all too short: it is one note nevertheless, where it ends.
        const auto endRun = [&] (int to) noexcept
        {
            finish (to);
            if (numNotes == notesBefore && to - runStart >= minAlone) { split = false; from = std::max (runStart, to - minLength); finish (to); }
        };
        for (int i = 0; i < n; ++i)
        {
            const float m = steady[idx (i)];
            if (m <= 0.0f)
            {
                if (from >= 0 && ++gap >= gapFrames) { endRun (i - gap + 1); split = false; }
                continue;
            }
            gap = 0;
            if (from < 0) { from = i; if (! split) { runStart = i; notesBefore = numNotes; } }
            if (count > 0.0 && std::abs (m - static_cast<float> (sum / count)) > distance)
            {
                if (++away >= moved) { const int start = i - away + 1; split = true; finish (start); from = start; for (int k = start; k <= i; ++k) if (steady[idx (k)] > 0.0f) { sum += static_cast<double> (steady[idx (k)]); count += 1.0; } }
            }
            else
            {
                away = 0;
                sum += static_cast<double> (m); count += 1.0;
                if (count > 40.0) { sum *= 0.5; count *= 0.5; }        // follow slow drift
            }
        }
        if (from >= 0) endRun (n);
    }

    KeyEstimate estimateKey() const noexcept                       // the same estimator and confidence as KeyFinder
    {
        VoiceKey k;
        for (int i = 0; i < numNotes; ++i) k.addNote (static_cast<double> (note (i).midi), (note (i).to - note (i).from) * kFrameSec);
        const auto r = k.estimate();
        return { r.key, r.minor ? Scale::naturalMinor : Scale::major, r.confidence };
    }

    void measureKey (AutoResult& r) noexcept
    {
        r.keyFromVoice = estimateKey();

        const bool sure = r.keyFromVoice.confidence >= kKeyKnown;
        const std::uint16_t mask = sure ? scaleMask (r.keyFromVoice.scale, r.keyFromVoice.key) : std::uint16_t { 0x0FFF };
        for (int i = 0; i < numNotes; ++i)
        {
            const float m = note (i).midi;
            float best = 12.0f;
            const int c = static_cast<int> (std::floor (m + 0.5f));
            for (int k = c - 3; k <= c + 3; ++k) if ((mask >> wrap12 (k)) & 1u) best = std::min (best, std::abs (m - static_cast<float> (k)));
            scratch[idx (i)] = best;
        }
        r.voice.driftCents = 100.0f * quantile (scratch.begin(), scratch.begin() + numNotes, 0.5f);
    }

    // Where there is one, `steady` gets the trend instead of the pitch, so that a wide vibrato is not taken for a row of notes.
    // Half-second windows with a held pitch: after removing a parabola (drift, scoops), how much is one sinusoid of 3.5 .. 8.5 Hz?
    void measureVibrato() noexcept
    {
        constexpr int length = 50, step = 5, longestGap = 3;
        int windows = 0, hits = 0;
        std::copy_n (midi.begin(), n, scratch.begin());                 // bridge tiny gaps
        for (int i = 1, last = -1; i < n; ++i)
        {
            if (midi[idx (i - 1)] > 0.0f) last = i - 1;
            if (midi[idx (i)] > 0.0f && last >= 0 && last < i - 1 && i - last - 1 <= longestGap && std::abs (midi[idx (i)] - midi[idx (last)]) < 1.0f)
                for (int k = last + 1; k < i; ++k)
                    scratch[idx (k)] = mixf (midi[idx (last)], midi[idx (i)], static_cast<float> (k - last) / static_cast<float> (i - last));
        }

        steady = midi;
        for (int from = 0; from + length <= n; from += step)
        {
            std::array<double, length> y;
            bool whole = true;
            for (int k = 0; k < length; ++k) { y[idx (k)] = static_cast<double> (scratch[idx (from + k)]); whole = whole && y[idx (k)] > 0.0; }
            if (! whole) continue;

            // orthogonal polynomials 1, x, x^2 - mean
            double mean = 0.0, sx = 0.0, sxx = 0.0, sq = 0.0, sqq = 0.0, x2 = (length * length - 1) / 12.0;
            for (double value : y) mean += value / length;
            for (int k = 0; k < length; ++k)
            {
                const double x = k - 0.5 * (length - 1), q = x * x - x2;
                y[idx (k)] -= mean;
                sx += x * y[idx (k)]; sxx += x * x; sq += q * y[idx (k)]; sqq += q * q;
            }
            // Held means: the trend moves by less than 0.6 st, and nothing strays more than 1.5 st from it.
            const double slope = sx / sxx, bend = sq / sqq, half = 0.5 * (length - 1);
            const double start = -slope * half + bend * half * half, end = slope * half + bend * half * half;
            if (std::max ({ start, end, 0.0 }) - std::min ({ start, end, 0.0 }) > 0.6) continue;

            double power = 0.0, stray = 0.0;
            for (int k = 0; k < length; ++k)
            {
                const double x = k - 0.5 * (length - 1);
                y[idx (k)] -= x * slope + (x * x - x2) * bend;
                stray = std::max (stray, std::abs (y[idx (k)]));
                power += y[idx (k)] * y[idx (k)];
            }
            if (stray > 1.5) continue;
            ++windows;

            double bestShare = 0.0, bestAmp = 0.0, bestRate = 0.0;
            for (double rate = 3.5; rate <= 8.51; rate += 0.25)
            {
                double yc = 0.0, ys = 0.0, cc = 0.0, ss = 0.0;                // symmetric around the middle: sine and cosine are orthogonal
                for (int k = 0; k < length; ++k)
                {
                    const double a = kTwoPi * rate * kFrameSec * (k - 0.5 * (length - 1)), c = std::cos (a), s = std::sin (a);
                    yc += y[idx (k)] * c; ys += y[idx (k)] * s; cc += c * c; ss += s * s;
                }
                const double share = (yc * yc / cc + ys * ys / ss) / std::max (power, 1.0e-9);
                if (share > bestShare) { bestShare = share; bestRate = rate; bestAmp = std::sqrt ((yc / cc) * (yc / cc) + (ys / ss) * (ys / ss)); }
            }
            if (bestShare > 0.6 && bestAmp > 0.10)
            {
                amplitudes[idx (hits)] = static_cast<float> (bestAmp);
                rates[idx (hits)] = static_cast<float> (bestRate);
                if (hits + 1 < static_cast<int> (rates.size())) ++hits;
                for (int k = 0; k < length; ++k)
                    if (midi[idx (from + k)] > 0.0f)
                    {
                        const double x = k - half;
                        steady[idx (from + k)] = static_cast<float> (mean + slope * x + bend * (x * x - x2));
                    }
            }
        }
        // A habit, not an accident: at least a quarter of the held notes' time.
        if (hits >= 5 && hits * 4 >= windows)
        {
            vibratoCents = 100.0f * quantile (amplitudes.begin(), amplitudes.begin() + hits, 0.5f);
            vibratoRate  = quantile (rates.begin(), rates.begin() + hits, 0.5f);
        }
    }

    int n = 0, numNotes = 0;
    float vibratoCents = 0.0f, vibratoRate = 0.0f;
    std::array<float, static_cast<size_t> (kMaxFrames)> midi {}, confidence {}, steady {}, scratch {};
    std::array<Note, 750> notes {};
    std::array<float, 600> amplitudes {}, rates {};
};

} // namespace

//======================================================================================================================
struct AutoSetup::Impl
{
    enum State : int { idle, requested, running, finished };

    std::atomic<int> state { idle };
    std::atomic<std::uint32_t> generation { 0 };    // odd while the buffer is being filled
    std::atomic<int> frames { 0 };
    std::atomic<int> usable { 0 };                  // frames that count
    std::array<std::atomic<std::uint32_t>, static_cast<size_t> (kMaxFrames)> lowTrack {}, highTrack {};
    std::array<std::atomic<float>, static_cast<size_t> (kMaxFrames)> levels {};        // dB full scale

    // audio thread
    PitchDetector low, high;
    FrameAverage lowFrame, highFrame;
    double frameLength = 480.0;
    long long now = 0;              // samples of recorded time
    int  runLength = 0, silence = 0;
    float lastMidi = 0.0f;
    double energy = 0.0;            // of the current frame
    long long levelFrame = 0, levelCount = 0;
    float loudest = kSilenceDb;
    int  lowLag = 0, highLag = 0;
    bool prepared = false, complete = false;

    // cache for result()
    mutable std::mutex cacheMutex;
    mutable AutoResult cache;
    mutable std::uint32_t cacheGeneration = 0;

    void prepare (double sampleRate)
    {
        const double rate = sampleRate >= 8000.0 && sampleRate <= 1.0e6 ? sampleRate : 48000.0;
        int s = running;
        state.compare_exchange_strong (s, requested);        // hosts prepare again at any time: listen anew, but keep a finished result
        frameLength = rate * kFrameSec;
        low.prepare (rate);
        high.prepare (rate);
        low.setVoiceType (VoiceType::lowMale);
        high.setVoiceType (VoiceType::soprano);
        low.setTracking (0.5f);
        high.setTracking (0.5f);
        prepared = true;
    }

    void begin() noexcept
    {
        generation.fetch_add (1);
        frames.store (0);
        usable.store (0);
        low.reset();
        high.reset();
        lowFrame = highFrame = {};
        now = 0;
        runLength = silence = 0;
        complete = false;
        energy = 0.0;
        levelFrame = levelCount = 0;
        loudest = kSilenceDb;
        lowLag = low.lagSamples();
        highLag = high.lagSamples();
    }

    // The detectors look back by different amounts; each estimate goes into the frame it describes.
    bool put (std::array<std::atomic<std::uint32_t>, static_cast<size_t> (kMaxFrames)>& track, FrameAverage& f, const PitchEstimate& e, int lag) noexcept
    {
        const long long at = static_cast<long long> (static_cast<double> (now - lag) / frameLength);
        bool completed = false;
        if (now >= lag && at != f.frame)
        {
            if (f.frame >= 0 && f.frame < kMaxFrames) { track[static_cast<size_t> (f.frame)].store (f.take(), std::memory_order_relaxed); completed = true; }
            f.frame = at;
        }
        f.add (e);
        return completed;
    }

    void process (const float* mono, int numSamples) noexcept
    {
        int s = state.load (std::memory_order_acquire);
        if (s != requested && s != running) return;
        if (! prepared || mono == nullptr) return;
        if (s == requested)
        {
            if (! state.compare_exchange_strong (s, running)) return;
            begin();
        }

        for (int i = 0; i < numSamples && ! complete; ++i)
        {
            const float x = finite (mono[i]) ? std::clamp (mono[i], -8.0f, 8.0f) : 0.0f;
            const bool newLow = low.pushSample (x), newHigh = high.pushSample (x);
            const bool paused = silence >= kPauseFrames;
            if (! paused) { ++now; addLevel (x); }
            if (newLow)
            {
                if (paused) { if (low.latest().voiced) silence = 0; }
                else if (put (lowTrack, lowFrame, low.latest(), lowLag)) frameDone();
            }
            if (newHigh)
            {
                if (paused) { if (high.latest().voiced) silence = 0; }
                else put (highTrack, highFrame, high.latest(), highLag);
            }
        }
    }

    void addLevel (float x) noexcept
    {
        energy += static_cast<double> (x) * static_cast<double> (x);
        ++levelCount;
        const auto at = static_cast<long long> (static_cast<double> (now) / frameLength);
        if (at == levelFrame) return;
        if (levelFrame < kMaxFrames)
            levels[static_cast<size_t> (levelFrame)].store (static_cast<float> (10.0 * std::log10 (energy / static_cast<double> (levelCount) + 1.0e-12)), std::memory_order_relaxed);
        levelFrame = at;
        energy = 0.0;
        levelCount = 0;
    }

    // Once per 10 ms of recorded time, following the slower detector.
    void frameDone() noexcept
    {
        const int done = static_cast<int> (std::min (lowFrame.frame, highFrame.frame));     // both tracks are complete before this frame
        if (done <= frames.load (std::memory_order_relaxed) || done > kMaxFrames) return;
        const auto k = static_cast<size_t> (done - 1);
        const Pitch p = choose (unpack (lowTrack[k].load (std::memory_order_relaxed)), unpack (highTrack[k].load (std::memory_order_relaxed)));
        const float level = levels[k].load (std::memory_order_relaxed);
        loudest = std::max (loudest, level);
        if (p.midi > 0.0f && p.confidence >= kUsableConfidence && level > std::max (kSilenceDb, loudest + kQuietDb - 4.0f))
        {
            runLength = runLength > 0 && std::abs (p.midi - lastMidi) < kMaxStep ? runLength + 1 : 1;
            lastMidi = p.midi;
            if (runLength == kMinRun) usable.fetch_add (kMinRun, std::memory_order_relaxed);
            else if (runLength > kMinRun) usable.fetch_add (1, std::memory_order_relaxed);
            if (runLength >= kMinRun) silence = 0; else ++silence;
        }
        else
        {
            runLength = 0;
            ++silence;
        }
        frames.store (done, std::memory_order_release);

        const float seconds = static_cast<float> (usable.load (std::memory_order_relaxed) * kFrameSec);
        if (seconds >= kSecondsNeeded || (seconds >= kSecondsAtLeast && done >= kPatience) || done >= kMaxFrames)
        {
            complete = true;
            generation.fetch_add (1);
            int expected = running;
            state.compare_exchange_strong (expected, finished);      // unless cancelled or restarted meanwhile
        }
    }

    AutoResult result() const noexcept
    {
        AutoResult r;
        const int s = state.load (std::memory_order_acquire);
        if (s == running)
        {
            const float seconds = static_cast<float> (usable.load (std::memory_order_relaxed) * kFrameSec);
            const float waited = static_cast<float> (frames.load (std::memory_order_relaxed)) / static_cast<float> (kPatience);
            r.progress = std::clamp (std::max (seconds / kSecondsNeeded, std::min (seconds / kSecondsAtLeast, waited)), 0.0f, 0.99f);
        }
        if (s != finished) return r;

        const std::uint32_t g = generation.load (std::memory_order_acquire);
        const std::unique_lock<std::mutex> lock (cacheMutex, std::try_to_lock);
        if (lock.owns_lock() && cacheGeneration == g && cache.ready) return cache;

        Evaluation evaluation (lowTrack.data(), highTrack.data(), levels.data(), frames.load (std::memory_order_acquire));
        r = evaluation.facts();
        r.ready = true;
        r.progress = 1.0f;
        r = propose (r, AutoStyle::natural, r.keyFromVoice.key, r.keyFromVoice.confidence >= kKeyKnown ? r.keyFromVoice.scale : Scale::chromatic);

        std::atomic_thread_fence (std::memory_order_acquire);
        if (generation.load (std::memory_order_acquire) != g || state.load (std::memory_order_acquire) != finished) return {};      // a new pass began meanwhile
        if (lock.owns_lock()) { cache = r; cacheGeneration = g; }
        return r;
    }
};

AutoSetup::AutoSetup() : impl (std::make_unique<Impl>()) {}
AutoSetup::~AutoSetup() = default;

void AutoSetup::prepare (double sampleRate)   { impl->prepare (sampleRate); }
void AutoSetup::start() noexcept              { impl->state.store (Impl::requested); }
void AutoSetup::cancel() noexcept             { impl->state.store (Impl::idle); }
void AutoSetup::process (const float* mono, int numSamples) noexcept   { impl->process (mono, numSamples); }
AutoResult AutoSetup::result() const noexcept   { return impl->result(); }

bool AutoSetup::listening() const noexcept
{
    const int s = impl->state.load (std::memory_order_acquire);
    return s == Impl::requested || s == Impl::running;
}

//======================================================================================================================
AutoResult AutoSetup::propose (const AutoResult& measured, AutoStyle style, int key, Scale scale) noexcept
{
    (void) key;
    AutoResult r = measured;
    const float seconds = clean (measured.voice.secondsVoiced, 0.0f, 1.0e6f);
    const float low     = clean (measured.voice.lowMidi, 0.0f, 150.0f), high = std::max (low, clean (measured.voice.highMidi, 0.0f, 150.0f));
    const float vibrato = clean (measured.voice.vibratoCents, 0.0f, 300.0f);
    const float speed   = clean (measured.voice.notesPerSecond, 0.0f, 20.0f);
    const float breath  = clean (measured.voice.breathiness, 0.0f, 1.0f);
    const float drift   = clean (measured.voice.driftCents, 0.0f, 100.0f);

    // Voice type: the highest range that still leaves room below what was heard, because the song may go lower and a higher
    // range means less delay. If a low voice also goes very high, the range with the smaller miss wins.
    r.voiceType = VoiceType::altoTenor;
    if (seconds > 0.0f && low > 0.0f)
    {
        constexpr float roomAbove = 1.0f;
        float best = 1.0e9f;
        for (VoiceType t : { VoiceType::soprano, VoiceType::altoTenor, VoiceType::lowMale })
        {
            const auto range = rangeFor (t);
            const float roomBelow = t == VoiceType::soprano ? 5.0f : 3.0f;      // losing the bottom of a line is worse than a few ms
            const float miss = std::max (0.0f, hzToMidi (range.minHz) + roomBelow - low) + std::max (0.0f, high + roomAbove - hzToMidi (range.maxHz));
            if (miss < best - 1.0e-3f) { best = miss; r.voiceType = t; }
        }
    }

    // Tracking: the normal setting, more relaxed the more breath there is.
    r.tracking = 0.5f + 0.3f * breath;

    const float vib = ramp (15.0f, 70.0f, vibrato);                         // 0 = hardly any, 1 = wide
    switch (style)
    {
        case AutoStyle::hard:
            r.retuneMs = 0.0f; r.transitionMs = 0.0f; r.humanize = 0.0f; r.flexTune = 0.0f; r.amount = 1.0f; r.naturalVibrato = 0.0f;
            break;

        case AutoStyle::modern:
            // Held notes stand still, the way from note to note is soft. Only a real vibrato loosens long notes.
            r.retuneMs = 3.0f;
            r.transitionMs = 80.0f;
            r.humanize = 0.20f * vib;
            r.flexTune = 0.0f;
            r.amount = 1.0f;
            r.naturalVibrato = 0.0f;
            break;

        case AutoStyle::natural:
        case AutoStyle::count:
        default:
        {
            // 57 ms at two notes per second, 40 ms at four, 33 ms at six: fast passages need a faster retune, or notes end before they arrive.
            r.retuneMs = seconds > 0.0f ? std::clamp (80.0f / std::sqrt (std::max (speed, 0.5f)), 30.0f, 75.0f) : 50.0f;
            r.transitionMs = 0.0f;                                          // the retune time is long enough for the way between notes
            r.humanize = 0.30f + 0.40f * vib;                               // wide vibrato is part of the voice: protect it on held notes
            const float off = ramp (12.0f, 26.0f, drift);                   // 0 = sings in tune, 1 = notes are clearly off
            r.flexTune = mixf (0.18f, 0.0f, off);                          // in tune: leave bends alone. Off: the corridor would let wrong notes pass
            r.amount = mixf (0.90f, 1.0f, off);
            r.naturalVibrato = 0.0f;
            // Many notes per second of voice is rap or speech. Its pitch is on its way most of the time: leave that alone, catch what is held.
            const float rap = seconds > 0.0f ? ramp (4.0f, 5.5f, speed) : 0.0f;
            r.flexTune = std::max (r.flexTune, 0.25f * rap);
            r.humanize *= 1.0f - 0.5f * rap;
            const int notesInScale = std::popcount (scaleMask (scale, 0));
            if (notesInScale <= 6) r.flexTune = std::max (r.flexTune, 0.20f);   // sparse scales: passing notes must not be pulled far away
            break;
        }
    }
    return r;
}
} // namespace ovt
