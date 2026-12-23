#pragma once
// "Auto": listens to a few seconds of singing and proposes settings. Public interface fixed by the lead; private members and
// AutoSetup.cpp belong to the auto worker.
#include "../correct/PitchCorrector.h"
#include <memory>

namespace ovt
{
enum class AutoStyle { natural, modern, hard, count };      // what the user wants to hear; everything else is measured

// Measured facts about the voice, for the UI to explain the choice in plain words.
struct VoiceProfile
{
    float lowMidi = 0, highMidi = 0;        // robust range actually sung (5th..95th percentile)
    float vibratoRateHz = 0, vibratoCents = 0;
    float driftCents = 0;                   // typical distance from the nearest note of the chosen key
    float notesPerSecond = 0;
    float breathiness = 0;                  // 0..1
    float secondsVoiced = 0;
};

struct AutoResult
{
    bool        ready = false;
    float       progress = 0;               // 0..1 while listening; grows only with usable voice
    float       confidence = 0;             // 0..1
    VoiceProfile voice;
    KeyEstimate keyFromVoice;               // used only when no key came from the beat
    VoiceType   voiceType = VoiceType::altoTenor;
    float tracking = 0.5f;                  // engine units as in EngineParams / CorrectorParams
    float retuneMs = 20, transitionMs = 0, humanize = 0, flexTune = 0, amount = 1, naturalVibrato = 0;
};

class AutoSetup
{
public:
    AutoSetup();
    ~AutoSetup();
    void prepare (double sampleRate);                                   // allocates
    void start() noexcept;                                              // any thread: begin a new listening pass
    void cancel() noexcept;                                             // any thread
    bool listening() const noexcept;                                    // any thread
    void process (const float* mono, int numSamples) noexcept;          // audio thread, RT-safe, costs nothing when not listening
    AutoResult result() const noexcept;                                 // any thread: progress while listening, then the measured facts
    // Pure function, any thread: settings for the measured voice in this style and key. Style can be changed without listening again.
    static AutoResult propose (const AutoResult& measured, AutoStyle, int key, Scale) noexcept;
private:
    struct Impl; std::unique_ptr<Impl> impl;
};
} // namespace ovt
