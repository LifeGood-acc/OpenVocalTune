#include "KeyLink.h"
#include "../../dsp/correct/PitchCorrector.h"
#include <juce_events/juce_events.h>
#include <optional>

#if JUCE_MAC
 #include <notify.h>
 #include <unistd.h>
#endif

/*  How a key travels

    A message is one 64-bit number, so there is never a half-written one:
        bits 63..22  milliseconds since 2026-01-01 UTC     bits 21..18  key         bits 17..14  scale
        bit  13      set Concert A                         bits 12..0   Concert A in steps of 0.01 Hz above 400 Hz

    It goes out on two routes, and receivers take whichever brings the newest stamp:
      1. a file of about 40 bytes in the user's application data folder, replaced atomically. Survives the end of all hosts and works on
         every system, but a sandboxed host sees only the folder inside its own container;
      2. macOS only: the state value of a Darwin notification in the user's own name space ("user.uid.<uid>."). No file, no socket, no
         entitlement. Lives as long as some process has the name registered.

    One background thread per plug-in binary looks at both four times a second, so no file access ever holds up the message thread of a
    host while waiting. OVT and OVT Key are separate binaries and meet over these routes also within one process.
*/
namespace ovt
{
namespace
{
using juce::int64;
using juce::uint64;

constexpr int64  epochMs       = 1767225600000LL;          // 2026-01-01T00:00:00Z
constexpr int64  validForMs    = 12LL * 60 * 60 * 1000;
constexpr int64  clockSlackMs  = 60 * 1000;                // stamps further in the future are garbage or a clock that was set back
constexpr int    pollMs        = 250;
constexpr auto   fileMark      = "OVTKey1";

int64 nowMs() noexcept                                     { return juce::Time::currentTimeMillis(); }

uint64 pack (const KeyMessage& m) noexcept
{
    const auto hz = std::isfinite (m.concertA) ? m.concertA : 440.0f;
    return ((uint64) (m.sentAtMs - epochMs) << 22) | ((uint64) m.key << 18) | ((uint64) m.scale << 14) | ((uint64) (m.setConcertA ? 1 : 0) << 13)
         | (uint64) juce::jlimit (0, 8191, juce::roundToInt ((hz - 400.0f) * 100.0f));
}

std::optional<KeyMessage> unpack (uint64 bits)
{
    KeyMessage m;
    m.sentAtMs    = (int64) (bits >> 22) + epochMs;
    m.key         = (int) ((bits >> 18) & 15);
    m.scale       = (int) ((bits >> 14) & 15);
    m.setConcertA = ((bits >> 13) & 1) != 0;
    m.concertA    = 400.0f + (float) (bits & 8191) * 0.01f;

    if ((bits >> 22) == 0 || m.key > 11 || m.scale >= (int) Scale::custom || m.sentAtMs > nowMs() + clockSlackMs)
        return {};

    return m;
}

juce::uint32 checksum (uint64 bits) noexcept
{
    juce::uint32 h = 2166136261u;                          // FNV-1a
    for (int i = 0; i < 8; ++i)
        h = (h ^ (juce::uint32) ((bits >> (8 * i)) & 0xff)) * 16777619u;
    return h;
}

juce::File messageFile()
{
    const auto base = juce::File::getSpecialLocation (juce::File::userApplicationDataDirectory);
   #if JUCE_MAC
    return base.getChildFile ("Application Support/Open Vocal Tune/key.txt");
   #else
    return base.getChildFile ("Open Vocal Tune/key.txt");
   #endif
}

//==================================================================================================
// One per plug-in binary, alive while there is a KeyLink.
class Hub final : private juce::Thread
{
public:
    Hub() : juce::Thread ("OVT Key Link"), file (messageFile())
    {
       #if JUCE_MAC
        const auto name = "user.uid." + juce::String ((int) getuid()) + ".io.github.lifegood-acc.ovt.key";
        if (notify_register_check (name.toRawUTF8(), &token) != NOTIFY_STATUS_OK)
            token = NOTIFY_TOKEN_INVALID;
       #endif
        refresh();
        startThread (juce::Thread::Priority::low);
    }

    ~Hub() override
    {
        signalThreadShouldExit();
        notify();
        stopThread (-1);                                   // a read of 40 bytes at most
       #if JUCE_MAC
        if (token != NOTIFY_TOKEN_INVALID)
            notify_cancel (token);
       #endif
    }

    std::optional<KeyMessage> newest() const
    {
        const juce::ScopedLock sl (lock);
        return latest;
    }

    void refresh()
    {
        if (const auto m = readFile())
            accept (*m);

       #if JUCE_MAC
        uint64_t bits = 0;
        if (token != NOTIFY_TOKEN_INVALID && notify_get_state (token, &bits) == NOTIFY_STATUS_OK && bits != 0)
            if (const auto m = unpack ((uint64) bits))
                accept (*m);
       #endif
    }

    // Returns the stamp, 0 if no other process can have got it.
    int64 publish (KeyMessage m)
    {
        refresh();
        const auto now = nowMs();
        m.sentAtMs = now;

        // Always newer than the last one, unless that one is from before the clock was set back: no receiver would take a stamp that far ahead.
        if (const auto last = newest(); last.has_value() && last->sentAtMs < now + clockSlackMs)
            m.sentAtMs = juce::jmax (now, last->sentAtMs + 1);

        if (m.sentAtMs <= epochMs)
            return 0;                                      // a clock that wrong would make every receiver ignore the message

        const auto bits = pack (m);
        const auto sent = unpack (bits);

        if (! sent.has_value())
            return 0;

        accept (*sent);
        bool delivered = writeFile (bits);

       #if JUCE_MAC
        if (token != NOTIFY_TOKEN_INVALID)
            delivered = (notify_set_state (token, (uint64_t) bits) == NOTIFY_STATUS_OK) || delivered;
       #endif

        return delivered ? m.sentAtMs : 0;
    }

private:
    void run() override
    {
        while (! threadShouldExit())
        {
            wait (pollMs);

            if (! threadShouldExit())
                refresh();
        }
    }

    void accept (const KeyMessage& m)
    {
        const juce::ScopedLock sl (lock);

        if (! latest.has_value() || m.sentAtMs > latest->sentAtMs || latest->sentAtMs > nowMs() + clockSlackMs)
            latest = m;
    }

    std::optional<KeyMessage> readFile() const
    {
        char text[128] {};
        {
            juce::FileInputStream in (file);
            if (! in.openedOk() || in.getTotalLength() > (int64) sizeof (text) - 1 || in.read (text, (int) sizeof (text) - 1) <= 0)
                return {};
        }

        for (auto c : text)
            if ((unsigned char) c > 126)                   // not ours; also keeps invalid UTF-8 away from juce::String
                return {};

        const auto words = juce::StringArray::fromTokens (juce::String (text).trim(), " ", "");

        if (words.size() != 3 || words[0] != fileMark || words[1].length() != 16)
            return {};

        const auto bits = (uint64) words[1].getHexValue64();
        return (juce::uint32) words[2].getHexValue64() == checksum (bits) ? unpack (bits) : std::nullopt;
    }

    bool writeFile (uint64 bits) const
    {
        if (file.getParentDirectory().createDirectory().failed())
            return false;

        const auto text = juce::String (fileMark) + " " + juce::String::toHexString ((int64) bits).paddedLeft ('0', 16) + " "
                        + juce::String::toHexString ((int) checksum (bits)).paddedLeft ('0', 8) + "\n";

        juce::TemporaryFile temp (file);
        {
            juce::FileOutputStream out (temp.getFile());
            if (! out.openedOk() || ! out.writeText (text, false, false, nullptr))
                return false;

            out.flush();
            if (out.getStatus().failed())
                return false;
        }
        return temp.overwriteTargetFileWithTemporary();
    }

    const juce::File file;
    juce::CriticalSection lock;
    std::optional<KeyMessage> latest;
   #if JUCE_MAC
    int token = NOTIFY_TOKEN_INVALID;
   #endif
};
} // namespace

//==================================================================================================
struct KeyLink::Impl final : private juce::Timer
{
    explicit Impl (KeyLink& k) : owner (k)
    {
        hub->refresh();                                    // everything sent up to now is old for this object
        if (const auto m = hub->newest())
            seen = m->sentAtMs;

        born = nowMs();
        startTimer (pollMs);
    }

    ~Impl() override                                       { stopTimer(); }

    void timerCallback() override
    {
        const auto m = hub->newest();

        if (! m.has_value() || m->sentAtMs == seen)
            return;

        seen = m->sentAtMs;
        born = juce::jmin (born, nowMs());                 // the clock may have been set back since

        // An old file that turns up late (restored backup, synchronised folder) is no new message.
        if (m->sentAtMs + 1000 >= born && owner.onKey != nullptr)
            owner.onKey (*m);
    }

    KeyLink& owner;
    juce::SharedResourcePointer<Hub> hub;
    int64 seen = 0, born = 0;
};

KeyLink::KeyLink() : impl (std::make_unique<Impl> (*this)) {}
KeyLink::~KeyLink() = default;

bool KeyLink::send (KeyMessage m)
{
    if (m.key < 0 || m.key > 11 || m.scale < 0 || m.scale >= (int) Scale::custom)
        return false;

    const auto stamp = impl->hub->publish (m);

    if (stamp == 0)
        return false;

    impl->seen = stamp;                                    // no echo to the sender
    return true;
}

bool KeyLink::latest (KeyMessage& m) const
{
    const auto newest = impl->hub->newest();

    if (! newest.has_value() || nowMs() - newest->sentAtMs > validForMs)
        return false;

    m = *newest;
    return true;
}
} // namespace ovt
