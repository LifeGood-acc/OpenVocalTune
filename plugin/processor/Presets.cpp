#include "Presets.h"
#include "../../dsp/correct/PitchCorrector.h"

namespace ovt
{
const std::vector<FactoryPreset>& factoryPresets()
{
    using namespace param;

    constexpr auto soprano = (float) VoiceType::soprano;
    constexpr auto lowMale = (float) VoiceType::lowMale;
    constexpr auto bass    = (float) VoiceType::bassInstrument;
    constexpr auto sine    = (float) VibratoShape::sine;
    constexpr auto lowLat  = (float) QualityMode::lowLatency;

    static const std::vector<FactoryPreset> presets
    {
        { "Init",               "Utility", {} },
        // Rap. Hard and short glides for hard deliveries, long ones for dreamy or sliding lines; Flex leaves spoken words alone.
        { "Trap Lead",          "Rap",     { { retune, 1 }, { transition, 40 }, { natVibrato, -40 }, { throat, -0.5f } } },
        { "Melodic Hook",       "Rap",     { { retune, 2 }, { transition, 60 }, { natVibrato, -60 }, { vibShape, sine }, { vibRate, 5.5f }, { vibDepth, 12 }, { vibOnset, 450 } } },
        { "Cloud Rap",          "Rap",     { { retune, 3 }, { transition, 160 }, { natVibrato, -50 }, { throat, 0.7f } } },
        { "Dark Drill",         "Rap",     { { voice, lowMale }, { retune, 2 }, { transition, 110 }, { throat, -1.5f } } },
        { "Rap Verse",          "Rap",     { { retune, 10 }, { transition, 60 }, { flex, 35 }, { amount, 95 }, { tracking, 60 } } },
        { "Ad-Libs",            "Rap",     { { retune, 0 }, { natVibrato, -100 }, { throat, 1.5f }, { tracking, 60 } } },
        { "Low Double",         "Rap",     { { retune, 4 }, { transition, 60 }, { transpose, -12 }, { throat, -1.5f }, { gain, -6 } } },
        { "Natural Lead",       "Natural", { { retune, 45 }, { humanize, 40 }, { flex, 15 } } },
        { "Transparent Touch",  "Natural", { { retune, 90 }, { humanize, 50 }, { flex, 40 }, { amount, 80 } } },
        { "Modern Pop",         "Modern",  { { retune, 3 }, { transition, 80 } } },
        { "Hard Tune",          "Modern",  { { retune, 0 } } },
        { "Robot Classic",      "Effect",  { { retune, 0 }, { natVibrato, -100 }, { formant, 0 } } },
        { "Soft Backing",       "Natural", { { retune, 25 }, { humanize, 20 }, { natVibrato, -40 }, { amount, 95 } } },
        { "Low Male Natural",   "Natural", { { voice, lowMale }, { retune, 40 }, { humanize, 35 }, { flex, 15 } } },
        { "Soprano Natural",    "Natural", { { voice, soprano }, { retune, 45 }, { humanize, 45 }, { flex, 15 } } },
        { "Low Latency Start",  "Utility", { { quality, lowLat }, { retune, 20 }, { humanize, 20 }, { tracking, 60 } } },
        { "Octave Down Double", "Effect",  { { retune, 15 }, { transpose, -12 }, { throat, -2 }, { mix, 50 } } },
        { "Deep Voice",         "Effect",  { { retune, 25 }, { humanize, 20 }, { throat, -4 } } },
        { "Vibrato Tamer",      "Utility", { { retune, 30 }, { humanize, 20 }, { natVibrato, -80 } } },
        { "Added Vibrato",      "Effect",  { { retune, 20 }, { natVibrato, -50 }, { vibShape, sine }, { vibRate, 5.5f }, { vibDepth, 35 }, { vibOnset, 400 } } },
        { "Bass Instrument",    "Utility", { { voice, bass }, { retune, 15 }, { tracking, 40 } } },
    };

    return presets;
}
} // namespace ovt
