#pragma once
// Key of an unaccompanied voice from the notes it sang. The one estimator behind KeyFinder and AutoSetup, so that both give the same
// answer for the same notes and their confidence means the same thing.
#include "../common/Types.h"

namespace ovt
{
class VoiceKey
{
public:
    struct Features
    {
        int    top = 0;             // 0..11 major, 12..23 minor
        double lead = 0;            // correlation with the profile: distance to the best key with other notes
        double inside = 0;          // share of the notes inside the scale
        double tuning = 0;          // the singer's own, semitones
        double notes = 0;           // effective number of different notes
        double seconds = 0;         // of notes
    };

    // confidence is calibrated on solo singing. 0.5 = probability 0.80 that the scale suits the singing as well as the best one does (within
    // 5 % of the sung time): from here on it is worth using. 0.8 = probability 0.89. The name may still be that of the relative key.
    struct Result { int key = 0; bool minor = false; float confidence = 0.0f; };

    void reset() noexcept   { hist.fill (0.0f); total = 0.0f; }

    void addNote (double midi, double seconds) noexcept
    {
        if (! (midi >= 0.0 && midi < 150.0 && seconds > 0.0)) return;
        const auto bin = static_cast<int> (midi * kBins + 0.5) % (12 * kBins);
        hist[static_cast<size_t> (bin)] += static_cast<float> (std::min (seconds, kLongest));
        total += static_cast<float> (seconds);
        if (total > 1800.0f)       // keeps the float resolution in very long sessions, and lets old material fade
        {
            for (auto& h : hist) h *= 0.5f;
            total *= 0.5f;
        }
    }

    bool features (Features& f) const noexcept;
    Result estimate() const noexcept;

private:
    static constexpr int kBins = 20;                // per semitone
    static constexpr double kLongest = 1.5;         // seconds: a held final note must not outweigh everything else
    std::array<float, 12 * kBins> hist {};
    float total = 0.0f;
};
} // namespace ovt
