#pragma once
// OVT shared contract. JUCE-free, C++20, header only. Owned by the lead: do not edit.
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>

namespace ovt
{
enum class VoiceType { soprano, altoTenor, lowMale, instrument, bassInstrument };

struct PitchRange { float minHz, maxHz; };

inline PitchRange rangeFor (VoiceType v) noexcept
{
    switch (v)
    {
        case VoiceType::soprano:        return { 160.0f, 1400.0f };
        case VoiceType::altoTenor:      return {  95.0f,  900.0f };
        case VoiceType::lowMale:        return {  60.0f,  550.0f };
        case VoiceType::instrument:     return {  75.0f, 1600.0f };
        case VoiceType::bassInstrument: return {  30.0f,  400.0f };
    }
    return { 80.0f, 1000.0f };
}

// live: shortest audio delay (about 2.5 ms) for monitoring while singing; the correction of a new note arrives later than the
// sound, and material is up to one period of the sung note older than the announced latency. Appended, so stored values keep their meaning.
enum class QualityMode { lowLatency, highQuality, live };

inline float hzToMidi (float hz, float a4 = 440.0f) noexcept   { return 69.0f + 12.0f * std::log2 (hz / a4); }
inline float midiToHz (float m,  float a4 = 440.0f) noexcept   { return a4 * std::exp2 ((m - 69.0f) / 12.0f); }
inline float semitonesToRatio (float st) noexcept              { return std::exp2 (st / 12.0f); }
inline float ratioToSemitones (float r) noexcept               { return 12.0f * std::log2 (r); }

struct PitchEstimate
{
    float hz         = 0.0f;   // 0 when unvoiced
    float confidence = 0.0f;   // 0..1
    bool  voiced     = false;
};

// One per audio sample, handed to the shifter.
struct ShiftFrame
{
    float f0Hz         = 0.0f;  // detected input fundamental, 0 = unvoiced
    float ratio        = 1.0f;  // output f0 / input f0. MUST be honoured in unvoiced parts only as the implementation sees fit
    float formantRatio = 1.0f;  // output formant freq / input formant freq. 1 = formants preserved, == ratio -> classic resampling sound
};
} // namespace ovt
