#pragma once
// Public interface fixed by the lead; private members and Engine.cpp belong to the engine worker.
#include "../auto/AutoSetup.h"
#include "../common/IPitchShifter.h"
#include "../correct/PitchCorrector.h"
#include "../pitch/PitchDetector.h"
#include <memory>

namespace ovt
{
enum class ShifterKind { psola, cycle, spectral, automatic };   // automatic = whichever wins the race
std::unique_ptr<IPitchShifter> createShifter (ShifterKind);     // engine/ShifterFactory.cpp

struct EngineParams
{
    CorrectorParams corrector;
    VoiceType   voice           = VoiceType::altoTenor;
    QualityMode quality         = QualityMode::highQuality;
    float       tracking        = 0.5f;
    bool        formantPreserve = true;      // false: formants follow the pitch
    float       formantShiftSt  = 0.0f;      // throat; on top of the above, -12..12
    float       mix             = 1.0f;      // dry is latency-compensated
    float       outputGainDb    = 0.0f;
    bool        bypass          = false;     // latency-compensated, crossfaded
};

struct TracePoint { float detectedMidi = -1, targetMidi = -1, outputMidi = -1, level = 0; };

class Engine
{
public:
    explicit Engine (ShifterKind = ShifterKind::automatic);
    ~Engine();
    void prepare (double sampleRate, int maxBlock, int numChannels);
    void reset() noexcept;
    void setParams (const EngineParams&) noexcept;            // audio thread, once per block; gain/mix/formant smoothed inside
    int  latencySamples() const noexcept;                     // for the current voice/quality
    int  latencyFor (VoiceType, QualityMode) const noexcept;  // any thread after prepare()
    void noteOn (int) noexcept;  void noteOff (int) noexcept;  void allNotesOff() noexcept;
    void process (const float* const* in, float* const* out, int numChannels, int numSamples) noexcept; // aliasing ok, numSamples may exceed maxBlock (chunked)

    // UI side: single consumer, lock-free. One point every ~10 ms.
    int  popTrace (TracePoint* dst, int max) noexcept;
    KeyEstimate keyEstimate() const noexcept;                 // any thread
    void requestKeyReset() noexcept;                          // any thread

    // "Auto": listens to the input for some seconds and measures the voice. Settings: AutoSetup::propose (autoResult(), style, key, scale).
    // Any thread; it needs running audio to make progress.
    void startAuto() noexcept;
    void cancelAuto() noexcept;
    bool autoListening() const noexcept;
    AutoResult autoResult() const noexcept;
private:
    struct Impl; std::unique_ptr<Impl> impl;
};
} // namespace ovt
