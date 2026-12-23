#pragma once
// Safety limiter for the wet signal. It does nothing, bit-exactly, as long as the wet signal stays below `margin` times the recent
// input peak, which every sensible setting does. Beyond that the level is held at this ceiling. No latency, all channels share one gain.
//
// The gain reduction starts where the waveform touches the ceiling, so the attack has no step; the release is slow.
#include <algorithm>
#include <cmath>

namespace ovt
{
class OutputGuard
{
public:
    static constexpr float margin = 4.0f;        // +12 dB; real voices two octaves down with shifted formants reach +10.6 dB
    static constexpr float floorLevel = 1.0e-3f; // -60 dBFS: below that nothing can hurt

    // holdSamples: how long an input peak counts at least. Has to cover the longest latency plus the grain length.
    void prepare (double sampleRate, int holdSamples) noexcept
    {
        hold = std::max (1, holdSamples);
        fall    = static_cast<float> (1.0 - std::exp (-1.0 / (sampleRate * 0.020)));
        release = static_cast<float> (1.0 - std::exp (-1.0 / (sampleRate * 0.080)));
        reset();
    }
    void reset() noexcept { current = previous = reference = 0.0f; gain = 1.0f; count = 0; }

    // inputPeak, wetPeak: largest magnitude over the channels. Returns the gain for the wet sample.
    float process (float inputPeak, float wetPeak) noexcept
    {
        current = std::max (current, inputPeak);
        const float recent = std::max (current, previous);
        reference = recent >= reference ? recent : reference + fall * (recent - reference);
        if (++count >= hold) { previous = current; current = 0.0f; count = 0; }

        if (gain < 1.0f)
        {
            gain += release * (1.0f - gain);
            if (gain > 0.99999f) gain = 1.0f;
        }
        const float ceiling = std::max (floorLevel, margin * reference);
        if (wetPeak * gain > ceiling) gain = ceiling / wetPeak;
        return gain;
    }
    float ceilingNow() const noexcept { return std::max (floorLevel, margin * reference); }

private:
    float current = 0, previous = 0, reference = 0, gain = 1, fall = 0.001f, release = 0.0002f;
    int hold = 1, count = 0;
};
} // namespace ovt
