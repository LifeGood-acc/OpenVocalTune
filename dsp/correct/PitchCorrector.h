#pragma once
// Public interface fixed by the lead; private members and PitchCorrector.cpp belong to the corrector worker.
#include "../common/Types.h"
#include "../notes/Notes.h"
#include "VoiceKey.h"
#include <memory>

namespace ovt
{
enum class Scale { major, naturalMinor, harmonicMinor, melodicMinor, chromatic, majorPentatonic, minorPentatonic,
                   blues, dorian, phrygian, lydian, mixolydian, locrian, wholeTone, custom, count };
const char* scaleName (Scale) noexcept;
uint16_t scaleMask (Scale, int key) noexcept;            // bit n = pitch class n (0 = C) allowed. custom -> 0xFFF

enum class VibratoShape { off, sine, ramp, square };
enum class MidiMode { off, targetNotes };                // targetNotes: held MIDI notes are the only targets (exact octave)

struct CorrectorParams
{
    int      key            = 0;                         // 0 = C
    Scale    scale          = Scale::chromatic;
    uint16_t customMask     = 0x0FFF;                    // used when scale == custom, absolute pitch classes
    float    concertA       = 440.0f;
    float    retuneMs       = 20.0f;                     // 0 = instant, robotic .. 400 = barely corrects
    float    transitionMs   = 0.0f;                      // 0..400: time to glide from one note to the next; shorter than retuneMs = as retuneMs
    float    humanize       = 0.0f;                      // 0..1: slows the retune on sustained notes, keeps short ones tight
    float    flexTune       = 0.0f;                      // 0..1: only correct near a target; expressive moves between notes pass
    float    amount         = 1.0f;                      // 0..1 correction depth
    float    naturalVibrato = 0.0f;                      // -1..1: damp / boost vibrato already in the voice
    float    transposeSt    = 0.0f;                      // semitones
    float    detuneCents    = 0.0f;
    VibratoShape vibratoShape = VibratoShape::off;
    float    vibratoRateHz  = 5.5f;
    float    vibratoDepthCents = 30.0f;
    float    vibratoOnsetMs = 300.0f;                    // delay after note start, then fades in over the same time
    MidiMode midiMode       = MidiMode::off;
};

struct CorrectorOutput
{
    float ratio         = 1.0f;                          // out/in incl. transpose, detune, vibrato. Glides click-free to 1*transpose when unvoiced
    float detectedMidi  = -1.0f;                         // -1 = unvoiced
    float targetMidi    = -1.0f;                         // chosen scale note
    float outputMidi    = -1.0f;                         // what comes out
};

class PitchCorrector
{
public:
    PitchCorrector();
    ~PitchCorrector();
    void prepare (double sampleRate);
    void reset() noexcept;
    void setParams (const CorrectorParams&) noexcept;    // RT-safe, called per block
    void noteOn (int midiNote) noexcept;
    void noteOff (int midiNote) noexcept;
    void allNotesOff() noexcept;
    // Once per detector hop. `note`: the edited note this pitch belongs to, nullptr = none (exactly the behaviour without notes).
    CorrectorOutput process (const PitchEstimate&, int hopSamples, const Note* note = nullptr) noexcept;
private:
    struct Impl; std::unique_ptr<Impl> impl;
};

// Suggests the key/scale of what has been sung so far.
struct KeyEstimate { int key = 0; Scale scale = Scale::major; float confidence = 0.0f; };
class KeyFinder
{
public:
    void reset() noexcept;
    void add (float midi, float seconds) noexcept;       // detected pitch, weight in seconds. RT-safe
    KeyEstimate estimate() const noexcept;               // major / naturalMinor only
private:
    void frame (float midi) noexcept;
    void finishNote (int frames) noexcept;               // the first `frames` of `note` are a note or a passing bit
    VoiceKey evidence;
    std::array<float, 100> note {};                      // pitch every 10 ms since the current note began
    int   length = 0, away = 0;                          // frames in `note`; the last `away` of them have left it
    float level = 0.0f;                                  // running mean of the current note
    bool  split = false;                                 // it began by leaving another note
    float frameSum = 0.0f, frameTime = 0.0f; int frameCount = 0;
    float longer = 0.0f;                                 // seconds of the current note that no longer fit into `note`
};
} // namespace ovt
