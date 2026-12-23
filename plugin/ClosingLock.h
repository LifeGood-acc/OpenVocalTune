#pragma once

#include <juce_events/juce_events.h>
#include <optional>

namespace ovt
{
// Keeps timers and asynchronous updates away while a processor is being destroyed.
//
// On Linux the VST3 wrapper runs them on a thread of its own while no editor is open, and the host destroys the plug-in on another
// thread. Stopping a timer does not wait for a callback that is already running, and AudioProcessorValueTreeState has a timer too.
// On macOS and Windows both happen on the host's message thread; waiting there could only cause a deadlock.
//
// Declare it as the first member and call close() first in the destructor: members are destroyed in reverse order, so it outlives all others.
class ClosingLock
{
public:
    void close()
    {
       #if JUCE_LINUX || JUCE_BSD
        lock.emplace();
       #endif
    }

private:
   #if JUCE_LINUX || JUCE_BSD
    std::optional<juce::MessageManagerLock> lock;
   #endif
};
} // namespace ovt
