// Correction logic: detected pitch in, pitch ratio out. Runs once per detector hop on the audio thread.
//
// Signal model (everything in semitones, note numbers relative to the concert pitch):
//
//     x     cleaned detected pitch (glitch gate, confidence weighting)
//     n     natural-vibrato term: naturalVibrato * (4..8 Hz component of x)
//     T     target note
//     c     correction, a one-pole low-pass of  amount * flex * (T - (x + n))  with time constant retuneMs
//     out = x + n + c + syntheticVibrato + transpose + detune          ratio = 2^((out - x) / 12)
//
// Consequences:
//   * retuneMs is the time after which 1 - 1/e = 63 % of a pitch error is gone. retuneMs == 0 bypasses the low-pass: c = T - x exactly.
//   * Seen from the voice, the correction is a first-order high-pass around the target: |H(f)| = wt / sqrt(1 + (wt)^2), wt = 2 pi f retune.
//     6 Hz vibrato keeps 60 % at 20 ms and 97 % at 100 ms, while a constant error is always removed completely.
//   * transitionMs > retuneMs: on the way to a new note T is replaced by a point that glides there from the current output in an S curve
//     and arrives after a finite time. The low-pass follows that point, so the voice is held as firmly during the glide as after it, and
//     nothing changes when the glide is over.
//   * The correction, hence the ratio, never jumps at retuneMs > 0. When the singer leaps to a new note and is equally far off there,
//     the output leaps with the singer. When only the target changes, the output glides from where it is.
//
// Notes edited by hand sit on top of that (NoteTuner). The live correction keeps running underneath, untouched, so that the sound right
// after an edited note is what it would have been without the edit. Whenever somebody else takes over, the difference fades out quickly.
#include "PitchCorrector.h"

#include <bit>

namespace ovt
{
namespace
{
constexpr double kTwoPi = 6.283185307179586476925;

// Timing and threshold constants. Seconds and semitones.
constexpr double kGapHold          = 0.060;   // unvoiced gaps up to this keep the note and freeze the ratio
constexpr double kReleaseTau       = 0.020;   // then the ratio glides to transpose with this time constant
constexpr double kNoTargetTau      = 0.015;   // fastest glide to "no correction" while voiced (last MIDI note released ..)
constexpr double kParamTau         = 0.008;   // smoothing of amount, flex, natural vibrato, transpose, detune, vibrato depth
constexpr double kResidualTau      = 0.005;   // decay of what is left of a vibrato that is cut off by a new note
constexpr double kEdgeTau          = 0.0025;  // rounds the edges of the ramp and square vibrato
constexpr double kJump             = 0.40;    // a change above this within one hop is not a voice moving: confirm it first
constexpr double kJumpConfirm      = 0.0010;  // .. for this long
constexpr double kOctaveConfirm    = 0.0025;  // .. longer when it looks like a harmonic error of the detector
constexpr double kOctaveConfirmMidi= 0.0120;  // .. and longest in MIDI mode, where an octave error would double the ratio
constexpr double kOctaveTolerance  = 0.60;    // semitones: a jump this close to an octave is the same note in another octave
constexpr double kErraticTimeout   = 0.0150;  // give in when the input never settles
constexpr double kLongGap          = 0.025;   // after a gap longer than this the note is sung anew: humanize starts over
constexpr double kDoubtful         = 0.85;    // after a rest, pitches below this confidence ..
constexpr double kDoubtfulTime     = 0.006;   // .. must last this long to count as a note: consonants and noise give shorter bits
constexpr double kStepTau          = 0.0030;  // step detector: deviation from a short average ..
constexpr double kStepDeviation    = 0.20;    // .. of this many semitones, about 65 st/s; vibrato of +-100 cent at 8 Hz peaks at 50 st/s
constexpr double kStepHold         = 0.010;
constexpr double kSpeedTime        = 0.004;   // speed of the pitch: difference over this time
constexpr double kArrived          = 5.0;     // semitones per second: a fast movement is over
constexpr double kSlow             = 25.0;    // below this a glide counts fully towards a new note ..
constexpr double kFast             = 50.0;    // .. above this it is only passing by
constexpr double kSettle           = 0.0025;  // a pitch that jumped decides about the note after this time; until then the ratio is frozen
constexpr double kLeftBehind       = 2.0;     // semitones: but a long fast glide must not run away from the target further than this ..
constexpr double kLeftBehindTime   = 0.060;   // .. for longer than this
constexpr double kFreezeRetune     = 10.0;    // ms: from this retune time on the output moves along with a fast glide between two notes
constexpr double kPassingSlower    = 2.0;     // the same with a transition time: the retune time is this much longer meanwhile
constexpr double kOnset            = 0.015;   // a voice that has sounded for less than this is still on its way to its first note
constexpr double kGlideShare       = 0.30;    // a glide takes at most this share of a note, up to this transition time (ms) ..
constexpr double kNormalGlide      = 80.0;
constexpr double kLongGlide        = 200.0;   // .. and a whole note from this one on
constexpr double kUsualNote        = 0.250;   // seconds: length of a note before any was heard ..
constexpr double kShortestNote     = 0.050;   // .. these are in-between notes and tell nothing ..
constexpr double kLongestNote      = 0.500;   // .. and this is long enough for every glide
constexpr double kNoteMemory       = 0.20;    // weight of a shorter note; a longer one counts at once
constexpr double kHysteresis       = 0.10;    // semitones beyond the midpoint between two notes that never count as a note change
constexpr double kHumanizeTau      = 0.250;   // added to the retune time on sustained notes at humanize = 1
constexpr double kHumanizeStart    = 0.100;   // note age at which it starts ..
constexpr double kHumanizeFull     = 0.700;   // .. and is fully there

// Notes edited by hand
constexpr double kBorderShare      = 0.25;    // the shift moves to the one of the next note within this share of the retune time ..
constexpr double kBorderFastest    = 0.002;   // .. but neither faster ..
constexpr double kBorderSlowest    = 0.010;   // .. nor slower than this
constexpr double kPitchLate        = 0.030;   // a note begins before its pitch is known: detector lag at a short latency, or a leap to confirm
constexpr double kStillThere       = 0.35;    // semitones: the pitch has not left the note before yet
constexpr double kAtNote           = 1.0;     // .. it has reached the new one
constexpr double kFoldBeyond       = 5.0;     // this far from what was sung in the note, a harmonic error of the detector is suspected ..
constexpr double kFoldWidth        = 2.5;     // .. and certain when the pitch divided by 2, 4 or 3 fits this well
constexpr double kFoldWidthThird   = 1.0;
constexpr double kFoldOnset        = 0.050;   // .. for so long at most when the note begins like that: it may be a scoop from an octave below ..
constexpr double kFoldInside       = 0.250;   // .. and so long when it was on its pitch before: a creak

constexpr float  kFrame            = 0.010f;  // KeyFinder: seconds per pitch frame
constexpr float  kNoteWidth        = 0.65f;   // .. a note ends when the pitch stays this far from its mean

// Independent of -ffast-math, unlike std::isfinite.
bool finite (float v) noexcept   { return (std::bit_cast<uint32_t> (v) & 0x7F800000u) != 0x7F800000u; }

float sane (float v, float lo, float hi, float fallback) noexcept   { return finite (v) ? std::clamp (v, lo, hi) : fallback; }

double smoothstep (double lo, double hi, double v) noexcept
{
    const double t = std::clamp ((v - lo) / (hi - lo), 0.0, 1.0);
    return t * t * (3.0 - 2.0 * t);
}

double onePole (double dt, double tau) noexcept   { return tau <= 0.0 ? 1.0 : -std::expm1 (-dt / tau); }

double flushTiny (double v) noexcept   { return std::abs (v) < 1.0e-9 ? 0.0 : v; }

constexpr uint16_t bits (std::initializer_list<int> degrees) noexcept
{
    unsigned m = 0;
    for (int d : degrees) m |= 1u << d;
    return static_cast<uint16_t> (m);
}

struct ScaleInfo { const char* name; uint16_t mask; };
constexpr std::array<ScaleInfo, static_cast<size_t> (Scale::count)> kScales { {
    { "Major",            bits ({ 0, 2, 4, 5, 7, 9, 11 }) },
    { "Natural Minor",    bits ({ 0, 2, 3, 5, 7, 8, 10 }) },
    { "Harmonic Minor",   bits ({ 0, 2, 3, 5, 7, 8, 11 }) },
    { "Melodic Minor",    bits ({ 0, 2, 3, 5, 7, 9, 11 }) },     // ascending form
    { "Chromatic",        0x0FFF },
    { "Major Pentatonic", bits ({ 0, 2, 4, 7, 9 }) },
    { "Minor Pentatonic", bits ({ 0, 3, 5, 7, 10 }) },
    { "Blues",            bits ({ 0, 3, 5, 6, 7, 10 }) },
    { "Dorian",           bits ({ 0, 2, 3, 5, 7, 9, 10 }) },
    { "Phrygian",         bits ({ 0, 1, 3, 5, 7, 8, 10 }) },
    { "Lydian",           bits ({ 0, 2, 4, 6, 7, 9, 11 }) },
    { "Mixolydian",       bits ({ 0, 2, 4, 5, 7, 9, 10 }) },
    { "Locrian",          bits ({ 0, 1, 3, 5, 6, 8, 10 }) },
    { "Whole Tone",       bits ({ 0, 2, 4, 6, 8, 10 }) },
    { "Custom",           0x0FFF },
} };

int wrap12 (int n) noexcept   { return ((n % 12) + 12) % 12; }

bool allowed (uint16_t mask, int note) noexcept   { return ((mask >> wrap12 (note)) & 1u) != 0; }

// mask must not be empty
int nearestNote (uint16_t mask, double pitch) noexcept
{
    const int centre = static_cast<int> (std::floor (pitch + 0.5));
    int best = centre;
    double bestDistance = 1.0e9;
    for (int n = centre - 12; n <= centre + 12; ++n)
        if (allowed (mask, n) && std::abs (pitch - n) < bestDistance)
        {
            best = n;
            bestDistance = std::abs (pitch - n);
        }
    return best;
}

// Held MIDI notes, most recent last.
class NoteStack
{
public:
    void clear() noexcept   { size = 0; }
    bool empty() const noexcept   { return size == 0; }
    int  top() const noexcept   { return notes[static_cast<size_t> (size - 1)]; }

    void push (int note) noexcept
    {
        remove (note);
        notes[static_cast<size_t> (size++)] = static_cast<uint8_t> (note);
    }
    void remove (int note) noexcept
    {
        int kept = 0;
        for (int i = 0; i < size; ++i)
            if (notes[static_cast<size_t> (i)] != note)
                notes[static_cast<size_t> (kept++)] = notes[static_cast<size_t> (i)];
        size = kept;
    }

private:
    std::array<uint8_t, 128> notes {};
    int size = 0;
};

// Splits the pitch into centre + vibrato with an observer for "constant plus one sinusoid" whose frequency is locked to the input.
// Once locked, the vibrato output has unit gain and no phase shift at the vibrato rate, so it can be subtracted or doubled cleanly.
class VibratoTracker
{
public:
    void reset (double pitch) noexcept
    {
        centre = pitch;
        inPhase = quadrature = errorPower = presenceValue = surprise = 0.0;
        predictable = 1.0;
        omega = kTwoPi * kRestRate;
        age = 0.0;
    }

    void shift (double semitones) noexcept   { centre += semitones; }

    void update (double pitch, double dt) noexcept
    {
        const int steps = std::clamp (static_cast<int> (std::ceil (dt / 0.002)), 1, 64);
        for (int i = 0; i < steps; ++i)
            step (pitch, dt / steps);
    }

    // No input: let the vibrato run on.
    void coast (double dt) noexcept   { rotate (dt); }

    double vibrato() const noexcept   { return inPhase; }
    double presence() const noexcept   { return presenceValue; }      // 0..1, how sure we are that this is a vibrato

    // The pitch that decides about the note: a confirmed vibrato is judged by its centre, anything else as it is.
    // As soon as the pitch leaves the predicted course the vibrato no longer counts, so a new note is not held up.
    double notePitch (double pitch) const noexcept   { return pitch + std::min (presenceValue, predictable) * (centre - pitch); }

private:
    static constexpr double kRestRate = 5.7, kMinRate = 3.6, kMaxRate = 9.0;

    void rotate (double dt) noexcept
    {
        const double c = std::cos (omega * dt), s = std::sin (omega * dt), a = inPhase;
        inPhase    = a * c - quadrature * s;
        quadrature = a * s + quadrature * c;
    }

    void step (double pitch, double dt) noexcept
    {
        rotate (dt);
        const double error = std::clamp (pitch - centre - inPhase, -3.0, 3.0);
        const double wdt = omega * dt;
        inPhase += 1.0 * wdt * error;
        centre  += 0.35 * wdt * error;

        const double power = inPhase * inPhase + quadrature * quadrature;
        omega -= 6.0 * dt * omega * error * quadrature / (power + 0.0025);
        omega += onePole (dt, 1.0) * (kTwoPi * kRestRate - omega) * (0.0025 / (power + 0.0025));
        omega  = std::clamp (omega, kTwoPi * kMinRate, kTwoPi * kMaxRate);

        errorPower += onePole (dt, 0.060) * (error * error - errorPower);
        age += dt;

        const double amplitude = std::sqrt (power);
        surprise += onePole (dt, 0.004) * (std::abs (error) - surprise);
        // A vibrato is wide enough to matter, not absurdly wide, and explains most of the movement.
        predictable = 1.0 - smoothstep (1.0, 2.0, surprise / std::max (0.10, 0.25 * amplitude));
        const double wanted = predictable * smoothstep (0.04, 0.10, amplitude) * (1.0 - smoothstep (1.5, 2.2, amplitude))
                            * smoothstep (1.5, 4.0, amplitude / (std::sqrt (errorPower) + 1.0e-6))
                            * smoothstep (0.10, 0.20, age);
        presenceValue += onePole (dt, wanted > presenceValue ? 0.030 : 0.010) * (wanted - presenceValue);
    }

    double centre = 0.0, inPhase = 0.0, quadrature = 0.0, omega = kTwoPi * kRestRate, errorPower = 0.0, presenceValue = 0.0,
           surprise = 0.0, predictable = 1.0, age = 0.0;
};
} // namespace

const char* scaleName (Scale s) noexcept
{
    const auto i = static_cast<size_t> (s);
    return i < kScales.size() ? kScales[i].name : "";
}

uint16_t scaleMask (Scale s, int key) noexcept
{
    const auto i = static_cast<size_t> (s);
    if (i >= kScales.size())
        return 0x0FFF;
    const unsigned m = kScales[i].mask, k = static_cast<unsigned> (wrap12 (key));
    return static_cast<uint16_t> (((m << k) | (m >> (12u - k))) & 0x0FFFu);
}

//======================================================================================================================
namespace
{
// The live correction. Copyable: an edited note starts with the state the live correction has at that moment.
struct Tuner
{
    enum class Phase { idle, voiced, gap };

    double sampleRate = 48000.0;
    CorrectorParams p;
    uint16_t mask = 0x0FFF;
    bool snapParams = true;

    // smoothed parameters
    double amount = 1.0, flex = 0.0, natural = 0.0, offset = 0.0, depth = 0.3;

    // input conditioning
    Phase  phase = Phase::idle;
    double gapTime = 0.0;
    double x = 0.0;                    // cleaned pitch
    double candidate = 0.0, candidateTime = 0.0, candidateTotal = 0.0;
    int    candidateHops = 0;
    double shortAverage = 0.0, stepTime = 0.0;
    double doubtfulTime = 0.0;         // how long a doubtful pitch has lasted after a rest
    std::array<double, 16> history {}, historyAge {};      // newest first
    int    historySize = 0;
    double speed = 0.0;                // semitones per second, magnitude
    double sinceJump = 1.0;            // seconds since the pitch jumped
    VibratoTracker tracker;

    // note
    NoteStack stack;
    bool   retrigger = false;
    bool   hasTarget = false;
    int    target = 0;
    double evidence = 0.0;             // 0..1 for leaving the current target
    double behindTime = 0.0;           // how long the pitch has been far from the target
    double noteAge = 0.0;              // since the target changed
    double attackAge = 0.0;            // since the note was last begun, also on the same target
    bool   jumping = false;            // the pitch just jumped to another note, not yet known whether it stays there
    bool   passing = false;            // moving fast and past the midpoint to another note
    int    lastDirection = 0;          // of the last sung note change
    double restless = 0.0;             // 1 after a quick there-and-back: probably an undetected vibrato, so be patient

    // output terms
    double correction = 0.0, lastError = 0.0;
    int    glideTarget = -1;               // the target of the glide between two notes, -1 = none
    double glideFrom = 0.0;                // the correction it starts with, relative to the one the new note needs
    double glideAge = 0.0, glideTime = 0.0;
    double noteLength = kUsualNote;        // how long the longer ones of the last notes were
    double sounding = 0.0;                 // since the voice set in
    double naturalTerm = 0.0, naturalResidual = 0.0;
    double vibratoTerm = 0.0, vibratoResidual = 0.0, vibratoPhase = 0.0, vibratoEdge = 0.0;
    bool   absorbNatural = false, absorbVibrato = false;

    void reset() noexcept
    {
        snapParams = true;
        phase = Phase::idle;
        gapTime = x = candidate = candidateTime = candidateTotal = shortAverage = stepTime = doubtfulTime = speed = 0.0;
        sinceJump = 1.0;
        candidateHops = historySize = 0;
        tracker.reset (0.0);
        stack.clear();
        retrigger = hasTarget = absorbNatural = absorbVibrato = jumping = passing = false;
        target = lastDirection = 0;
        glideTarget = -1;
        evidence = behindTime = noteAge = attackAge = restless = correction = lastError = sounding = 0.0;
        glideFrom = glideAge = glideTime = 0.0;
        noteLength = kUsualNote;
        naturalTerm = naturalResidual = vibratoTerm = vibratoResidual = vibratoPhase = vibratoEdge = 0.0;
    }

    void setParams (const CorrectorParams& in) noexcept
    {
        const float oldA = p.concertA;
        const auto oldShape = p.vibratoShape;

        p = in;
        p.key               = wrap12 (in.key);
        p.concertA          = sane (in.concertA, 220.0f, 880.0f, 440.0f);
        p.retuneMs          = sane (in.retuneMs, 0.0f, 5000.0f, 20.0f);
        p.transitionMs      = sane (in.transitionMs, 0.0f, 5000.0f, 0.0f);
        p.humanize          = sane (in.humanize, 0.0f, 1.0f, 0.0f);
        p.flexTune          = sane (in.flexTune, 0.0f, 1.0f, 0.0f);
        p.amount            = sane (in.amount, 0.0f, 1.0f, 1.0f);
        p.naturalVibrato    = sane (in.naturalVibrato, -1.0f, 1.0f, 0.0f);
        p.transposeSt       = sane (in.transposeSt, -48.0f, 48.0f, 0.0f);
        p.detuneCents       = sane (in.detuneCents, -1200.0f, 1200.0f, 0.0f);
        p.vibratoRateHz     = sane (in.vibratoRateHz, 0.0f, 20.0f, 5.5f);
        p.vibratoDepthCents = sane (in.vibratoDepthCents, 0.0f, 1200.0f, 0.0f);
        p.vibratoOnsetMs    = sane (in.vibratoOnsetMs, 0.0f, 10000.0f, 300.0f);
        mask = p.scale == Scale::custom ? static_cast<uint16_t> (p.customMask & 0x0FFFu) : scaleMask (p.scale, p.key);

        if (p.concertA != oldA)
        {
            // The voice did not move, only the ruler did.
            const double d = 12.0 * std::log2 (static_cast<double> (oldA) / p.concertA);
            x += d;  candidate += d;  shortAverage += d;
            for (auto& h : history) h += d;
            tracker.shift (d);
        }
        if (p.vibratoShape != oldShape)
            absorbVibrato = true;
    }

    void smoothParams (double dt) noexcept
    {
        const double k = snapParams ? 1.0 : onePole (dt, kParamTau);
        snapParams = false;
        const auto follow = [k] (double& v, double goal) { v += k * (goal - v); if (std::abs (goal - v) < 1.0e-6) v = goal; };
        follow (amount,  p.amount);
        follow (flex,    p.flexTune);
        follow (natural, p.naturalVibrato);
        follow (offset,  static_cast<double> (p.transposeSt) + p.detuneCents * 0.01);
        follow (depth,   p.vibratoDepthCents * 0.01);
    }

    //------------------------------------------------------------------------------------------------------------------
    // Glitch gate and confidence weighting. weight: 1 = trust fully.
    void acceptPitch (double pitch, double weight, double dt) noexcept
    {
        const double distance = pitch - x, jump = kJump * std::max (1.0, dt / 0.0015);
        if (std::abs (distance) <= jump)
        {
            candidateHops = 0;
            candidateTotal = 0.0;
            x += onePole (dt, 0.030 * (1.0 - weight) * (1.0 - weight)) * distance;
            return;
        }

        if (candidateHops > 0 && std::abs (pitch - candidate) <= jump)
        {
            candidateTime += dt * std::max (weight, 0.1);
            ++candidateHops;
        }
        else
        {
            candidateTime = 0.0;
            candidateHops = 1;
        }
        candidate = pitch;
        candidateTotal += dt;

        const double size = std::abs (distance);
        const bool harmonic = std::abs (size - 12.0) < 1.0 || std::abs (size - 19.0) < 1.0 || std::abs (size - 24.0) < 1.0;
        const double needed = ! harmonic ? kJumpConfirm : p.midiMode == MidiMode::off ? kOctaveConfirm : kOctaveConfirmMidi;

        if ((candidateHops >= 2 && candidateTime >= needed - 1.0e-9) || candidateTotal >= needed + kErraticTimeout)
        {
            candidateHops = 0;
            candidateTotal = 0.0;
            if (sameNoteInOtherOctave (pitch))
            {
                x = pitch;
                return;
            }
            x = pitch;
            tracker.reset (x);
            absorbNatural = true;
            historySize = 0;
            sinceJump = 0.0;
        }
    }

    // A creaky voice, or the detector on one, drops to the octave below and back in a moment. For scales every octave is the same, so the
    // correction stays as it is and the note goes on: only the ruler moves. No delay for a singer who really leaps by an octave.
    bool sameNoteInOtherOctave (double pitch) noexcept
    {
        const int octaves = static_cast<int> (std::lround ((pitch - x) / 12.0));
        if (p.midiMode != MidiMode::off || ! hasTarget || octaves == 0 || mask == 0 || ! allowed (mask, target)) return false;
        const int moved = 12 * octaves, there = target + moved;
        if (std::abs (pitch - x - moved) > kOctaveTolerance) return false;
        const auto past = [this] (double at, int note) { return 0.5 * (std::abs (at - note) - std::abs (at - nearestNote (mask, at))); };
        if (past (pitch, there) > std::max (0.0, past (x, target)) + kHysteresis) return false;         // another note after all

        target = there;
        if (glideTarget >= 0) glideTarget += moved;
        x += moved;
        shortAverage += moved;
        for (auto& h : history) h += moved;
        tracker.shift (moved);
        return true;
    }

    void updateSpeed (double dt) noexcept
    {
        sinceJump += dt;
        const int last = static_cast<int> (history.size()) - 1;
        for (int i = std::min (historySize, last); i > 0; --i)
        {
            history[static_cast<size_t> (i)]    = history[static_cast<size_t> (i - 1)];
            historyAge[static_cast<size_t> (i)] = historyAge[static_cast<size_t> (i - 1)] + dt;
        }
        history[0] = x;
        historyAge[0] = 0.0;
        historySize = std::min (historySize + 1, last);

        int k = 0;
        while (k + 1 < historySize && historyAge[static_cast<size_t> (k)] < kSpeedTime - 1.0e-9) ++k;
        speed = k > 0 ? std::abs (x - history[static_cast<size_t> (k)]) / historyAge[static_cast<size_t> (k)] : 0.0;
    }

    void startNote() noexcept
    {
        if (noteAge >= kShortestNote)
        {
            const double length = std::min (noteAge, kLongestNote);
            noteLength += (length > noteLength ? 1.0 : kNoteMemory) * (length - noteLength);
        }
        noteAge = attackAge = 0.0;
        evidence = behindTime = 0.0;
        vibratoPhase = 0.0;
        absorbVibrato = true;
    }

    void chooseTarget (double weight, double dt) noexcept
    {
        jumping = passing = false;
        if (p.midiMode == MidiMode::targetNotes)
        {
            const bool held = ! stack.empty();
            if (held && (! hasTarget || retrigger || stack.top() != target))
            {
                target = stack.top();
                startNote();
            }
            hasTarget = held;
            retrigger = false;
            return;
        }
        retrigger = false;

        if (mask == 0)
        {
            hasTarget = false;
            return;
        }

        restless *= std::exp (-dt / 0.400);

        const double pitch = tracker.notePitch (x);
        const int nearest = nearestNote (mask, pitch);

        if (! hasTarget || ! allowed (mask, target))
        {
            const bool changed = ! hasTarget || nearest != target;
            hasTarget = true;
            target = nearest;
            if (changed) startNote();
            return;
        }
        if (nearest == target)
        {
            evidence = behindTime = 0.0;
            return;
        }

        // How far past the midpoint: in semitones, and relative to the way from the midpoint to the new note.
        const double past = 0.5 * (std::abs (pitch - target) - std::abs (pitch - nearest));
        const double relative = 2.0 * past / std::abs (nearest - target);

        // On its way a fast glide crosses notes that nobody means. So what counts is where it slows down, not where it passes.
        bool change = false;
        behindTime = std::abs (pitch - target) > kLeftBehind ? behindTime + dt : 0.0;
        const bool stepped = stepTime > 0.0 && relative > 0.35;
        if (stepped && sinceJump < kSettle)
            jumping = true;
        else if (stepped && speed < kArrived)
            change = true;                                          // the singer stepped and has arrived: act at once
        else if (behindTime > kLeftBehindTime)
            change = true;
        else if (past > kHysteresis)
        {
            // Gliding: the deeper into the new note, the sooner (91 ms at 0.1 st, 25 ms at 0.5 st, 8 ms at 1 st past the midpoint).
            // With a slow retune a late decision is inaudible, so more patience is free.
            const double patience = (1.0 + std::min (static_cast<double> (p.retuneMs), 40.0) / 40.0) * (1.0 + 1.5 * restless);
            evidence += weight * dt * (1.0 - smoothstep (kSlow, kFast, speed)) * (8.0 + 20.0 * past + 90.0 * past * past) / patience;
            change = evidence >= 1.0;
        }
        else
            evidence = std::max (0.0, evidence - dt / 0.050);

        passing = ! change && past > 0.0 && stepTime > 0.0;
        if (change)
        {
            const int direction = nearest > target ? 1 : -1;
            if (direction == -lastDirection && noteAge < 0.200) restless = 1.0;
            lastDirection = direction;
            target = nearest;
            startNote();
        }
    }

    //------------------------------------------------------------------------------------------------------------------
    double flexWeight() const noexcept
    {
        if (flex <= 0.0 || p.midiMode == MidiMode::targetNotes)     // a played note is meant, however far away the voice is
            return 1.0;
        // Corridor: full correction up to `inner`, none beyond `outer`. The first quarter of the range blends the corridor in.
        const double pitch = tracker.notePitch (x);
        const double inner = 0.45 - 0.30 * flex, outer = 1.00 - 0.55 * flex;
        return 1.0 - std::min (1.0, 4.0 * flex) * smoothstep (inner, outer, std::abs (pitch - target));
    }

    void updateNaturalVibrato (double dt) noexcept
    {
        const double wanted = hasTarget ? natural * tracker.presence() * tracker.vibrato() : 0.0;
        if (! hasTarget)
        {
            naturalTerm *= 1.0 - onePole (dt, kNoTargetTau);
            absorbNatural = true;
            return;
        }
        if (absorbNatural)
            naturalResidual = naturalTerm - wanted;
        absorbNatural = false;
        naturalTerm = wanted + naturalResidual;
        naturalResidual = flushTiny (naturalResidual * (1.0 - onePole (dt, kResidualTau)));
    }

    double glideShare() const noexcept   { return kGlideShare + (1.0 - kGlideShare) * smoothstep (kNormalGlide, kLongGlide, p.transitionMs); }
    double heldLonger() const noexcept   { return p.humanize * kHumanizeTau * smoothstep (kHumanizeStart, kHumanizeFull, attackAge); }

    void approach (double error, double tau, double dt) noexcept
    {
        if (tau < 1.0e-6)
            correction = error;
        else
        {
            // Exact one-pole step for an input that moves linearly during the hop: independent of the hop size.
            const double keep = std::exp (-dt / tau), g = (1.0 - keep) * tau / dt;
            correction = keep * correction + (g - keep) * lastError + (1.0 - g) * error;
        }
    }

    void updateCorrection (double dt) noexcept
    {
        if (jumping)
            return;                                                 // the output jumps along
        const double before = correction;
        double tau = p.retuneMs * 0.001, error = 0.0;
        if (hasTarget)
        {
            tau += heldLonger();
            if (p.midiMode != MidiMode::targetNotes)
                tau = std::max (tau, 0.010 * flex);                    // the corridor edges stay soft even with an instant retune
            error = amount * flexWeight() * (target - (x + naturalTerm));
            // The first note after a rest is hit at the retune time, any other one is reached by a glide that starts at the current output.
            // It gets what the retune time leaves of the transition time, because the low-pass arrives that much later.
            if (target != glideTarget)
            {
                glideTarget = target;
                glideTime = sounding > kOnset ? std::max (0.0f, p.transitionMs - p.retuneMs) * 0.001 : 0.0;
                // In a fast line the note would be over before it is reached. A long transition is meant to take more of it.
                glideTime = std::min (glideTime, noteLength * glideShare());
                glideFrom = correction - error;
                glideAge  = 0.0;
            }
            if (glideAge < glideTime)
                error += glideFrom * (1.0 - smoothstep (0.0, glideTime, glideAge));
            glideAge += dt;
        }
        else
        {
            tau = std::max (tau, kNoTargetTau);
            glideTarget = -1;
            glideTime = 0.0;
        }

        // On the way to another note the output moves along with the voice, all the more with a slow retune. With a transition the change
        // itself is soft already: then the old note only lets go a little.
        const bool gliding = p.transitionMs > p.retuneMs;
        if (passing && gliding)
            tau *= kPassingSlower;

        approach (error, tau, dt);
        if (passing && ! gliding)
            correction += std::min (1.0, p.retuneMs / kFreezeRetune) * (before - correction);
        correction = flushTiny (correction);
        lastError = error;
    }

    void updateSyntheticVibrato (double dt) noexcept
    {
        if (! hasTarget)
        {
            vibratoTerm = flushTiny (vibratoTerm * (1.0 - onePole (dt, kNoTargetTau)));
            absorbVibrato = true;
            return;
        }

        // All shapes start at zero, going up.
        double shape = 0.0;
        switch (p.vibratoShape)
        {
            case VibratoShape::sine:   shape = std::sin (kTwoPi * vibratoPhase); break;
            case VibratoShape::ramp:   shape = vibratoPhase < 0.5 ? 2.0 * vibratoPhase : 2.0 * vibratoPhase - 2.0; break;
            case VibratoShape::square: shape = vibratoPhase < 0.5 ? 1.0 : -1.0; break;
            case VibratoShape::off:    break;
        }
        if (p.vibratoShape == VibratoShape::ramp || p.vibratoShape == VibratoShape::square)
        {
            if (absorbVibrato) vibratoEdge = 0.0;
            vibratoEdge += onePole (dt, kEdgeTau) * (shape - vibratoEdge);
            shape = vibratoEdge;
        }

        const double onset = p.vibratoOnsetMs * 0.001;
        const double envelope = onset <= 0.0 ? 1.0 : std::clamp ((noteAge - onset) / onset, 0.0, 1.0);
        const double wanted = depth * envelope * shape;

        if (absorbVibrato)
            vibratoResidual = vibratoTerm - wanted;
        absorbVibrato = false;
        vibratoTerm = wanted + vibratoResidual;
        vibratoResidual = flushTiny (vibratoResidual * (1.0 - onePole (dt, kResidualTau)));

        vibratoPhase += p.vibratoRateHz * dt;
        vibratoPhase -= std::floor (vibratoPhase);
    }

    //------------------------------------------------------------------------------------------------------------------
    // The shifter handles ratios of 1/4 .. 4. At transpose +24 / -24 that is used up, so corrections further up / down are lost there and the
    // other direction works. Up to 23 every correction of a scale note fits.
    double totalShift() const noexcept   { return std::clamp (naturalTerm + correction + vibratoTerm + offset, -24.0, 24.0); }
    double ownShift() const noexcept     { return naturalTerm + correction + vibratoTerm; }

    static float toRatio (double semitones) noexcept   { return std::clamp (static_cast<float> (std::exp2 (semitones / 12.0)), 0.25f, 4.0f); }

    CorrectorOutput processUnvoiced (double dt) noexcept
    {
        if (phase != Phase::idle)
        {
            phase = Phase::gap;
            gapTime += dt;
            noteAge += dt;
            attackAge += dt;
            tracker.coast (dt);
            absorbNatural = true;
            if (gapTime >= kGapHold)
            {
                phase = Phase::idle;
                hasTarget = false;
            }
        }
        if (phase == Phase::idle)
        {
            const double keep = 1.0 - onePole (dt, kReleaseTau);
            glideTarget = -1;                                       // a glide does not survive a rest
            glideTime = 0.0;
            correction  = flushTiny (correction * keep);
            naturalTerm = flushTiny (naturalTerm * keep);
            vibratoTerm = flushTiny (vibratoTerm * keep);
            lastError   = 0.0;
        }
        CorrectorOutput out;
        out.ratio = toRatio (totalShift());
        out.targetMidi = hasTarget ? static_cast<float> (target) : -1.0f;
        return out;
    }

    double seconds (int hopSamples) const noexcept   { return std::clamp (hopSamples / sampleRate, 1.0 / sampleRate, 0.25); }

    static bool usable (const PitchEstimate& e) noexcept
    {
        return e.voiced && finite (e.hz) && e.hz >= 10.0f && e.hz <= 12000.0f && finite (e.confidence);
    }
    double midiOf (const PitchEstimate& e) const noexcept   { return 69.0 + 12.0 * std::log2 (static_cast<double> (e.hz) / p.concertA); }
    static double weightOf (const PitchEstimate& e) noexcept   { return std::max (0.05, smoothstep (0.0, 0.6, e.confidence)); }

    CorrectorOutput process (const PitchEstimate& estimate, int hopSamples) noexcept
    {
        const double dt = seconds (hopSamples);
        smoothParams (dt);
        const double doubtful = doubtfulTime + dt;
        doubtfulTime = 0.0;

        if (! usable (estimate))
            return processUnvoiced (dt);

        const double pitch = midiOf (estimate), weight = weightOf (estimate);

        if (phase == Phase::idle && estimate.confidence < static_cast<float> (kDoubtful) && doubtful < kDoubtfulTime)
        {
            doubtfulTime = doubtful;
            return processUnvoiced (dt);
        }

        if (phase == Phase::idle)
        {
            x = shortAverage = pitch;
            stepTime = 0.0;
            sinceJump = 1.0;
            candidateHops = historySize = 0;
            candidateTotal = 0.0;
            tracker.reset (x);
            absorbNatural = true;
            hasTarget = false;
            sounding = 0.0;
        }
        else
        {
            acceptPitch (pitch, weight, dt);
            if (gapTime > kLongGap) attackAge = sounding = 0.0;
        }
        phase = Phase::voiced;
        gapTime = 0.0;

        const double deviation = x - shortAverage;
        stepTime = std::abs (deviation) > kStepDeviation ? kStepHold : std::max (0.0, stepTime - dt);
        shortAverage += onePole (dt, kStepTau) * deviation;

        updateSpeed (dt);
        tracker.update (x, dt);
        chooseTarget (weight, dt);
        updateNaturalVibrato (dt);
        updateCorrection (dt);
        updateSyntheticVibrato (dt);
        noteAge += dt;
        attackAge += dt;
        sounding += dt;

        const double shift = totalShift();
        CorrectorOutput out;
        out.ratio        = toRatio (shift);
        out.detectedMidi = static_cast<float> (x);
        out.targetMidi   = hasTarget ? static_cast<float> (target) : -1.0f;
        out.outputMidi   = static_cast<float> (x + shift);
        return out;
    }
};

//======================================================================================================================
// Correction inside a note that was edited by hand.
//
// A moved note is shifted as a whole by  target - sung  from its first moment on; on top of that the retune time pulls the voice towards
// the target like it does live. So the note arrives where the user put it at any retune time, and a slow one keeps the singer's
// expression. As the shift does not wait for the detector, it is right even while the pitch of the new note is not known yet.
struct NoteTuner
{
    Tuner  t;                          // borrowed parts: conditioning of the pitch, vibrato, low-pass (only what is left after `base`)
    Note   note;
    double base = 0.0, sung = 0.0;     // semitones, relative to the concert pitch
    bool   late = false;               // the pitch may still be the one of the note before ..
    double lateTime = 0.0, before = 0.0;       // .. since then, and which one that is
    bool   settled = false;            // the pitch has been where the note was sung
    double foldTime = 0.0;             // how long it has been an octave or so away from there

    static Note cleaned (Note n) noexcept
    {
        n.target   = sane (n.target, -24.0f, 151.0f, 60.0f);
        n.sung     = sane (n.sung, -24.0f, 151.0f, n.target);
        n.retuneMs = finite (n.retuneMs) && n.retuneMs >= 0.0f ? std::min (n.retuneMs, 5000.0f) : -1.0f;
        n.vibrato  = sane (n.vibrato, -1.0f, 1.0f, 0.0f);
        if (n.mode != NoteMode::fixed && n.mode != NoteMode::asSung) n.mode = NoteMode::automatic;
        return n;
    }
    bool isSameNote (const Note& n) const noexcept    { return n.id == note.id && (n.id != 0 || n.start == note.start); }
    bool soundsAlike (const Note& n) const noexcept   { return n.mode == note.mode && (n.mode != NoteMode::fixed || (n.target == note.target && n.sung == note.sung)); }
    bool isFixed() const noexcept                     { return note.mode == NoteMode::fixed; }

    void setParams (CorrectorParams p) noexcept
    {
        if (note.retuneMs >= 0.0f && note.mode != NoteMode::asSung) p.retuneMs = note.retuneMs;
        p.naturalVibrato = (note.mode == NoteMode::asSung ? 0.0f : sane (p.naturalVibrato, -1.0f, 1.0f, 0.0f)) + note.vibrato;
        if (isFixed()) p.midiMode = MidiMode::targetNotes;      // a target with an exact octave
        t.setParams (p);
        sung = note.sung + 12.0 * std::log2 (440.0 / t.p.concertA);
        base = isFixed() ? note.target - sung : 0.0;
    }

    // `live` as it was before the first pitch of the note.
    void begin (const Tuner& live, const CorrectorParams& p, const Note& n) noexcept
    {
        t = live;
        note = n;
        setParams (p);
        if (note.mode == NoteMode::automatic) return;
        t.hasTarget = isFixed();
        t.correction = t.lastError = 0.0;
        t.startNote();
        late     = t.phase != Tuner::Phase::idle;
        lateTime = 0.0;
        before   = t.x;
        settled  = false;
        foldTime = 0.0;
    }

    void change (const CorrectorParams& p, const Note& n) noexcept
    {
        note = n;
        setParams (p);
    }

    // An error of the detector by an octave or a twelfth: for a while the recording knows better which octave it is.
    double fold (double pitch, double dt) noexcept
    {
        const double away = pitch - sung, size = std::abs (away);
        if (size < kFoldBeyond)
        {
            foldTime = 0.0;
            settled  = settled || size < kAtNote;
            return pitch;
        }
        foldTime += dt;
        if (foldTime > (settled ? kFoldInside : kFoldOnset)) return pitch;
        for (double h : { 12.0, 24.0 })
            if (std::abs (size - h) < kFoldWidth) return pitch - std::copysign (h, away);
        constexpr double third = 19.01955;
        return std::abs (size - third) < kFoldWidthThird ? pitch - std::copysign (third, away) : pitch;
    }

    double shift() const noexcept   { return base + t.ownShift(); }

    void process (const Tuner& live, const PitchEstimate& e, int hopSamples) noexcept
    {
        if (note.mode == NoteMode::automatic) { t.process (e, hopSamples); return; }
        const double dt = t.seconds (hopSamples);
        t.smoothParams (dt);

        if (note.mode == NoteMode::asSung)                      // only the vibrato can be changed
        {
            t.correction = t.vibratoTerm = 0.0;
            t.tracker = live.tracker;
            t.x = live.x;
            t.hasTarget = live.phase == Tuner::Phase::voiced;
            t.updateNaturalVibrato (dt);
            return;
        }

        lateTime += dt;
        t.noteAge += dt;
        t.attackAge += dt;
        if (Tuner::usable (e)) voiced (e, dt);
        else                   silent (dt);
    }

private:
    void silent (double dt) noexcept
    {
        t.gapTime += dt;
        t.tracker.coast (dt);
        t.absorbNatural = true;
        if (t.phase == Tuner::Phase::idle || t.gapTime < kGapHold) return;
        const double keep = 1.0 - onePole (dt, kReleaseTau);
        t.correction  = flushTiny (t.correction * keep);
        t.naturalTerm = flushTiny (t.naturalTerm * keep);
        t.vibratoTerm = flushTiny (t.vibratoTerm * keep);
        t.lastError   = 0.0;
        late = false;
    }

    void voiced (const PitchEstimate& e, double dt) noexcept
    {
        const double pitch = fold (t.midiOf (e), dt);
        bool restart = false;
        if (late && std::abs (pitch - sung) > kAtNote && std::abs (pitch - before) < kStillThere && lateTime < kPitchLate)
        {
            t.x = sung;                                         // the best guess until the detector gets there
        }
        else if (late || t.phase == Tuner::Phase::idle || t.gapTime >= kGapHold)
        {
            restart = late ? std::abs (pitch - before) > kJump : true;
            late = false;
            t.x = pitch;
            t.candidateHops = 0;
            t.candidateTotal = 0.0;
        }
        else
            t.acceptPitch (pitch, Tuner::weightOf (e), dt);     // resets the tracker when the pitch jumps

        if (t.gapTime > kLongGap) t.attackAge = 0.0;
        t.phase = Tuner::Phase::voiced;
        t.gapTime = 0.0;
        if (restart)
        {
            t.tracker.reset (t.x);
            t.absorbNatural = true;
        }
        if (late) t.tracker.coast (dt);
        else      t.tracker.update (t.x, dt);

        t.updateNaturalVibrato (dt);
        const double error = sung - (t.x + t.naturalTerm);
        t.approach (error, t.p.retuneMs * 0.001 + t.heldLonger(), dt);
        t.correction = flushTiny (t.correction);
        t.lastError = error;
        t.updateSyntheticVibrato (dt);
    }
};
} // namespace

//======================================================================================================================
struct PitchCorrector::Impl
{
    Tuner live;
    NoteTuner edited;
    CorrectorParams params;            // as given
    bool   inNote = false;
    // What is left of the shift that was heard before the last border.
    double fadeFrom = 0.0, fadeAge = 0.0, fadeTime = 0.0;
    double lastShift = 0.0;

    void reset() noexcept
    {
        live.reset();
        inNote = false;
        fadeFrom = fadeAge = fadeTime = lastShift = 0.0;
    }

    void setParams (const CorrectorParams& p) noexcept
    {
        params = p;
        live.setParams (p);
        if (inNote) edited.setParams (p);
    }

    bool fading() const noexcept   { return fadeAge < fadeTime; }

    // How long the change at a border takes. `to` is what follows, `length` how long it lasts.
    static double borderTime (const Tuner& to, bool glides, double length) noexcept
    {
        const double quick = std::clamp (kBorderShare * 0.001 * to.p.retuneMs, kBorderFastest, kBorderSlowest);
        if (! glides || to.p.transitionMs <= to.p.retuneMs) return quick;
        return std::max (quick, std::min (0.001 * static_cast<double> (to.p.transitionMs - to.p.retuneMs), length * to.glideShare()));
    }

    CorrectorOutput process (const PitchEstimate& e, int hopSamples, const Note* wanted) noexcept
    {
        if (wanted == nullptr && ! inNote && ! fading())
            return live.process (e, hopSamples);

        double before = inNote || fading() ? lastShift : live.ownShift();
        const double rest = fading() ? fadeFrom * (1.0 - smoothstep (0.0, fadeTime, fadeAge)) : 0.0;
        const bool wasInNote = inNote;
        const bool sounding = live.phase != Tuner::Phase::idle, legato = sounding && live.sounding > kOnset;
        bool border = false;
        double time = 0.0;
        if (wanted == nullptr)
        {
            border = inNote;
            if (border) time = borderTime (live, legato && edited.isFixed(), live.noteLength);
            inNote = false;
        }
        else
        {
            const Note n = NoteTuner::cleaned (*wanted);
            if (! inNote || ! edited.isSameNote (n) || edited.note.mode != n.mode)
            {
                const bool wasFixed = inNote && edited.isFixed();
                border = true;
                edited.begin (live, params, n);
                const double length = std::clamp (n.end - n.start, 0.0, 10.0);
                // Nothing to fade from after a rest: the first sound of the note is already where it belongs.
                if (inNote || sounding) time = borderTime (edited.t, legato && (wasFixed || edited.isFixed()) && n.mode != NoteMode::asSung, length);
                inNote = true;
            }
            else if (! edited.soundsAlike (n))
            {
                border = true;
                edited.change (params, n);
                time = borderTime (edited.t, false, 0.0);
            }
            else if (n.retuneMs != edited.note.retuneMs || n.vibrato != edited.note.vibrato)
                edited.change (params, n);
        }

        const double dt = live.seconds (hopSamples);
        CorrectorOutput out = live.process (e, hopSamples);
        double shift = live.ownShift();
        // Between the live correction and an automatic note both sides are moving: fade from where the old one is now, not from where it was.
        if (border && ! wasInNote && edited.note.mode == NoteMode::automatic) before = shift + rest;
        if (border && ! inNote && edited.note.mode == NoteMode::automatic)
        {
            edited.process (live, e, hopSamples);
            before = edited.shift() + rest;
        }
        if (inNote)
        {
            edited.process (live, e, hopSamples);
            shift = edited.shift();
        }
        if (border)
        {
            fadeFrom = before - shift;
            fadeAge  = 0.0;
            fadeTime = time;
        }
        if (fading())
        {
            fadeAge += dt;
            shift += fadeFrom * (1.0 - smoothstep (0.0, fadeTime, fadeAge));
        }
        lastShift = shift;

        const double total = std::clamp (shift + live.offset, -24.0, 24.0);
        out.ratio = Tuner::toRatio (total);
        if (inNote)
        {
            const bool held = edited.t.phase != Tuner::Phase::idle && edited.t.gapTime < kGapHold;
            out.targetMidi = edited.isFixed() ? (held ? edited.note.target : -1.0f)
                           : edited.note.mode == NoteMode::asSung || ! edited.t.hasTarget ? -1.0f : static_cast<float> (edited.t.target);
        }
        if (out.detectedMidi >= 0.0f)
            out.outputMidi = static_cast<float> ((inNote ? edited.t.x : live.x) + total);
        return out;
    }
};

PitchCorrector::PitchCorrector() : impl (std::make_unique<Impl>()) {}
PitchCorrector::~PitchCorrector() = default;

void PitchCorrector::prepare (double sampleRate)
{
    impl->live.sampleRate = sampleRate >= 1000.0 && sampleRate <= 1.0e7 ? sampleRate : 48000.0;
    impl->reset();
}

void PitchCorrector::reset() noexcept   { impl->reset(); }
void PitchCorrector::setParams (const CorrectorParams& p) noexcept   { impl->setParams (p); }

void PitchCorrector::noteOn (int note) noexcept
{
    if (note < 0 || note > 127) return;
    for (auto* t : { &impl->live, &impl->edited.t })
    {
        t->stack.push (note);
        t->retrigger = true;
    }
}

void PitchCorrector::noteOff (int note) noexcept   { impl->live.stack.remove (note); impl->edited.t.stack.remove (note); }
void PitchCorrector::allNotesOff() noexcept   { impl->live.stack.clear(); impl->edited.t.stack.clear(); }

CorrectorOutput PitchCorrector::process (const PitchEstimate& e, int hopSamples, const Note* note) noexcept
{
    return impl->process (e, hopSamples, note);
}

//======================================================================================================================
bool VoiceKey::features (Features& f) const noexcept
{
    // Kostka & Payne harmony textbook statistics, after Temperley: of three published profiles the best one on solo singing.
    static constexpr double profiles[2][12] = {
        { 0.748, 0.060, 0.488, 0.082, 0.670, 0.460, 0.096, 0.715, 0.104, 0.366, 0.057, 0.400 },
        { 0.712, 0.084, 0.474, 0.618, 0.049, 0.460, 0.105, 0.747, 0.404, 0.067, 0.133, 0.330 } };

    double re = 0.0, im = 0.0, sum = 0.0;
    for (size_t i = 0; i < hist.size(); ++i)
    {
        const double a = kTwoPi * static_cast<double> (i % kBins) / kBins, h = static_cast<double> (hist[i]);
        re += h * std::cos (a); im += h * std::sin (a); sum += h;
    }
    if (! (sum > 1.0e-3)) return false;
    f.tuning = std::atan2 (im, re) / kTwoPi;
    f.seconds = static_cast<double> (total);

    std::array<double, 12> pc {};
    for (size_t i = 0; i < hist.size(); ++i)
        pc[static_cast<size_t> (wrap12 (static_cast<int> (std::floor (static_cast<double> (i) / kBins - f.tuning + 0.5))))] += static_cast<double> (hist[i]) / sum;

    double squares = 0.0;
    for (double v : pc) squares += v * v;
    f.notes = 1.0 / squares;

    std::array<double, 24> score {};
    for (int k = 0; k < 24; ++k)
    {
        const auto& profile = profiles[k / 12];
        double mean = 0.0, var = 0.0, dot = 0.0;
        for (double v : profile) mean += v / 12.0;
        for (int i = 0; i < 12; ++i)
        {
            const double d = profile[i] - mean;
            var += d * d;
            dot += d * pc[static_cast<size_t> ((i + k) % 12)];
        }
        score[static_cast<size_t> (k)] = dot / std::sqrt (std::max (1.0e-12, (squares - 1.0 / 12.0) * var));
    }
    f.top = static_cast<int> (std::max_element (score.begin(), score.end()) - score.begin());

    // The relative major / minor has the same notes, so it is no rival.
    const int relative = f.top < 12 ? 12 + (f.top + 9) % 12 : (f.top + 3) % 12;
    double rival = -1.0;
    for (int k = 0; k < 24; ++k) if (k != f.top && k != relative) rival = std::max (rival, score[static_cast<size_t> (k)]);
    f.lead = score[static_cast<size_t> (f.top)] - rival;

    const auto mask = scaleMask (f.top < 12 ? Scale::major : Scale::naturalMinor, f.top % 12);
    f.inside = 0.0;
    for (int i = 0; i < 12; ++i) if (allowed (mask, i)) f.inside += pc[static_cast<size_t> (i)];
    return true;
}

VoiceKey::Result VoiceKey::estimate() const noexcept
{
    Result r;
    Features f;
    if (! features (f)) return r;
    r.key = f.top % 12;
    r.minor = f.top >= 12;

    // Logistic model, fitted to 40 clips of solo singing (712 excerpts of 4 .. 30 s) and, with a quarter of their weight, to speech-like,
    // rap-like and random pitch contours, which have no key.
    const double z = -0.20 + 0.74 * std::min (f.lead, 0.3) / 0.2 + 1.09 * (std::max (f.inside, 0.6) - 0.8) / 0.1
                   + 0.69 * std::log (std::clamp (f.seconds, 0.5, 20.0) / 8.0);
    const double p = 1.0 / (1.0 + std::exp (-z));
    const auto ramp = [] (double lo, double hi, double v) { return std::clamp ((v - lo) / (hi - lo), 0.0, 1.0); };
    r.confidence = static_cast<float> ((p < 0.8 ? 0.5 * ramp (0.5, 0.8, p) : 0.5 + 0.5 * ramp (0.8, 0.95, p))
                                      * ramp (1.5, 5.0, f.seconds) * ramp (2.0, 4.0, f.notes));          // too little to judge
    return r;
}

//======================================================================================================================
void KeyFinder::reset() noexcept   { *this = KeyFinder(); }

void KeyFinder::add (float midi, float seconds) noexcept
{
    if (! finite (midi) || ! finite (seconds) || midi < 0.0f || midi > 136.0f || seconds <= 0.0f)
        return;
    seconds = std::min (seconds, 10.0f);

    // Frames of 10 ms. After a jump the newer pitch counts.
    if (frameCount > 0 && std::abs (midi - frameSum / static_cast<float> (frameCount)) > 0.7f) { frameSum = 0.0f; frameCount = 0; }
    frameSum += midi;
    ++frameCount;
    frameTime += seconds;
    if (frameTime < kFrame - 1.0e-6f) return;
    const float mean = frameSum / static_cast<float> (frameCount);
    for (int i = 0; i < 100 && frameTime >= kFrame - 1.0e-6f; ++i, frameTime -= kFrame) frame (mean);
    frameTime = std::clamp (frameTime, 0.0f, kFrame);
    frameSum = 0.0f; frameCount = 0;
}

void KeyFinder::frame (float midi) noexcept
{
    constexpr int moved = 5;
    if (length == static_cast<int> (note.size()))            // a long note: forget its beginning
    {
        std::copy (note.begin() + 1, note.end(), note.begin());
        --length;
        longer += kFrame;
    }
    note[static_cast<size_t> (length++)] = midi;
    const int settled = length - away - 1;
    if (settled > 0 && std::abs (midi - level) > kNoteWidth)
    {
        if (++away < moved) return;
        finishNote (length - moved);
        std::copy (note.begin() + length - moved, note.begin() + length, note.begin());
        length = moved; away = 0; longer = 0.0f; split = true;
        level = 0.0f;
        for (int i = 0; i < moved; ++i) level += note[static_cast<size_t> (i)] / static_cast<float> (moved);
        return;
    }
    away = 0;
    level += (midi - level) / static_cast<float> (std::min (settled + 1, 30));
}

void KeyFinder::finishNote (int frames) noexcept
{
    const float seconds = static_cast<float> (frames) * kFrame + longer;
    if (frames < (split ? 8 : 6)) return;                    // passing: a glide leaves short pieces that are no notes
    std::array<float, 100> sorted;
    const int trim = std::min (4, frames / 5), n = frames - 2 * trim;
    std::copy_n (note.begin() + trim, n, sorted.begin());
    std::nth_element (sorted.begin(), sorted.begin() + n / 2, sorted.begin() + n);
    evidence.addNote (static_cast<double> (sorted[static_cast<size_t> (n / 2)]), static_cast<double> (seconds));
}

KeyEstimate KeyFinder::estimate() const noexcept
{
    KeyFinder now = *this;                                   // the note that is still sung counts as well
    if (length > 0) now.finishNote (length - away);
    const auto r = now.evidence.estimate();
    return { r.key, r.minor ? Scale::naturalMinor : Scale::major, r.confidence };
}
} // namespace ovt
