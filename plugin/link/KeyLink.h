#pragma once
// Sends a key from "OVT Key" to every open OVT instance of the same user, also across host processes.
// Interface fixed by the lead; KeyLink.cpp belongs to the processor worker. Message thread only, never the audio thread.
#include <functional>
#include <memory>

namespace ovt
{
struct KeyMessage
{
    int   key      = 0;          // 0 = C
    int   scale    = 0;          // index of ovt::Scale
    float concertA = 440.0f;
    bool  setConcertA = false;   // receivers leave their Concert A alone when false
    long long sentAtMs = 0;      // wall clock, filled in by send()
};

class KeyLink
{
public:
    KeyLink();
    ~KeyLink();
    bool send (KeyMessage);                                     // false if it could not be delivered to other processes
    bool latest (KeyMessage&) const;                            // last message of the last 12 hours, for instances opened later
    std::function<void (const KeyMessage&)> onKey;              // message thread; not called for messages older than this object
private:
    struct Impl; std::unique_ptr<Impl> impl;
};
} // namespace ovt
