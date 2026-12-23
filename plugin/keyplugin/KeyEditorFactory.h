#pragma once
// The only header the key processor needs to know about its UI.
namespace juce { class AudioProcessorEditor; }

namespace ovt
{
class KeyProcessor;
juce::AudioProcessorEditor* createKeyEditor (KeyProcessor&);   // message thread; the host owns the result
}
