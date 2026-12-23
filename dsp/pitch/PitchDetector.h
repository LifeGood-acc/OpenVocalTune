#pragma once
// Public interface fixed by the lead; private members and PitchDetector.cpp belong to the detector worker.
#include "../common/Types.h"
#include <memory>

namespace ovt
{
class PitchDetector
{
public:
    PitchDetector();
    ~PitchDetector();
    void prepare (double sampleRate);                    // allocates
    void reset() noexcept;
    void setVoiceType (VoiceType) noexcept;
    void setTracking (float amount0to1) noexcept;        // 0 = choosy (only very periodic input), 1 = relaxed (noisy/breathy input tracked)
    bool pushSample (float mono) noexcept;               // true when latest() was just refreshed (hop <= 1.5 ms). RT-safe, CPU spread evenly
    const PitchEstimate& latest() const noexcept;
    int  lagSamples() const noexcept;                    // latest() describes the input this many samples before the newest one
    int  hopSamples() const noexcept;
private:
    struct Impl; std::unique_ptr<Impl> impl;
};
} // namespace ovt
