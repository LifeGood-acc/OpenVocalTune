#pragma once
// Parameter table: order, ranges, names, units and text of everything in ParamIDs.h.
#include "../ParamIDs.h"
#include <juce_audio_processors/juce_audio_processors.h>
#include <array>

namespace ovt
{
namespace param
{
// Order of the parameters in the host. Append only once shipped.
enum Index : int
{
    voice, quality, key, scale, note0,
    retune = note0 + 12, transition, humanize, flex, amount, tracking, natVibrato,
    transpose, detune, concertA,
    formant, throat,
    vibShape, vibRate, vibDepth, vibOnset,
    midiMode, keyLink,
    mix, gain, bypass,
    count
};

juce::String idOf (int index);

juce::AudioProcessorValueTreeState::ParameterLayout createLayout (bool midiVariant);
} // namespace param
} // namespace ovt
