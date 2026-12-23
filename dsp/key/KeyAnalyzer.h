#pragma once
// Key detection for full mixes (beats, instrumentals). Public interface fixed by the lead; private members and KeyAnalyzer.cpp
// belong to the key-analysis worker.
#include "../correct/PitchCorrector.h"
#include <array>
#include <functional>
#include <memory>

namespace ovt
{
struct KeyCandidate { int key = 0; Scale scale = Scale::major; float score = 0.0f; };   // major or naturalMinor

struct KeyResult
{
    KeyCandidate best;
    std::array<KeyCandidate, 3> ranking {};      // best first
    float confidence      = 0.0f;                // 0..1, calibrated: about the share of cases in which `best` is right; 0 = not enough music yet
    float tuningCents     = 0.0f;                // mix against A = 440 Hz, -50..50
    float concertA        = 440.0f;              // the same as a frequency, for OVT's Concert A
    float secondsAnalysed = 0.0f;                // musical content only, silence not counted
    std::array<float, 12> chroma {};             // for display, max = 1, pitch class 0 = C
};

class KeyAnalyzer
{
public:
    KeyAnalyzer();
    ~KeyAnalyzer();
    void prepare (double sampleRate);                                                   // allocates
    void reset() noexcept;                                                              // audio thread
    void process (const float* const* in, int numChannels, int numSamples) noexcept;    // audio thread, RT-safe, load spread evenly
    KeyResult result() const noexcept;                                                  // any thread, lock-free for the audio thread

    // Offline, for a dropped audio file. progress may be empty; it returns false to cancel. Not for the audio thread.
    static KeyResult analyse (const float* const* in, int numChannels, long long numSamples, double sampleRate,
                              const std::function<bool (float)>& progress = {});
private:
    struct Impl; std::unique_ptr<Impl> impl;
};
} // namespace ovt
