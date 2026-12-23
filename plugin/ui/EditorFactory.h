#pragma once
// The only header the processor needs to know about the UI.
namespace juce { class AudioProcessorEditor; }

namespace ovt
{
class Processor;
juce::AudioProcessorEditor* createEditor (Processor&);   // message thread; the host owns the result
}
