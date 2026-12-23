// Notes edited by hand: host position, recording, edits with undo, and their place in the session.
//
// Ways of the data
//   Recording: engine (audio thread) -> heardPoints -> timer: take, then notes cut from it -> undo step "Record notes".
//   Playing:   noteList -> NoteMap, never changed afterwards -> audio thread, see MapExchange.h.
//   A session may be loaded on any thread: the audio gets its notes at once, the message thread takes them over in adoptLoadedNotes(),
//   which every function for the editor calls first.
#include "Processor.h"
#include "Parameters.h"

namespace ovt
{
namespace
{
constexpr auto notesTag        = "Notes";
constexpr auto recordStepName  = "Record notes";
constexpr int  notesVersion    = 1;                            // raise only if older versions must not read it; fields can be added without
constexpr int  noteBytes       = 4 + 8 + 8 + 4 + 1 + 4 + 4 + 4;
constexpr int  maxNotes        = 100000;
constexpr size_t maxTakeBytes  = 16u << 20, maxTakeText = 24u << 20;    // far beyond SungTake::maxSeconds; stops damaged data
constexpr double maxHostTime   = 360000.0;                     // seconds; anything beyond is garbage
constexpr double frame         = SungTake::frameSeconds;
constexpr double jump          = 0.02;                         // points further apart do not belong together
constexpr size_t maxHeard      = (size_t) (2.0 * SungTake::maxSeconds / frame);
constexpr int  restFrames      = 40;                           // 200 ms without a voice: nothing before it matters to the notes after it
constexpr double maxPhrase     = 8.0;                          // so far notes are cut anew if there is no rest
constexpr double maxCut        = 30.0;                         // seconds at once, for a bounce that brings the whole song in a moment
constexpr double touching      = 0.03;                         // also the shortest piece worth keeping
constexpr int  cutEvery        = 4;                            // timer ticks
constexpr int  quietAfterStop  = 3;                            // timer ticks without anything new: the pass is over
constexpr int  asleepAfter     = 10;                           // timer ticks without audio: the host does not play, whatever it said last
constexpr int  takeUnits = 10, editUnits = 1;                  // for the limit of the history: steps with a recording of their own are large

bool identical (const Note& a, const Note& b) noexcept
{
    const auto eq = [] (auto x, auto y) { return juce::exactlyEqual (x, y); };
    return a.id == b.id && a.mode == b.mode && eq (a.start, b.start) && eq (a.end, b.end) && eq (a.sung, b.sung) && eq (a.target, b.target)
        && eq (a.retuneMs, b.retuneMs) && eq (a.vibrato, b.vibrato);
}

bool identical (const NoteList& a, const NoteList& b) noexcept
{
    return std::equal (a.begin(), a.end(), b.begin(), b.end(), [] (const Note& x, const Note& y) { return identical (x, y); });
}

SungTake::Range hull (SungTake::Range a, SungTake::Range b) noexcept
{
    if (a.empty()) return b;
    if (b.empty()) return a;
    return { juce::jmin (a.start, b.start), juce::jmax (a.end, b.end) };
}

bool meet (SungTake::Range a, SungTake::Range b) noexcept       { return a.start <= b.end + jump && b.start <= a.end + jump; }

//---------------------------------------------------------------------------------------------- stored form. Unused in the MIDI variant
[[maybe_unused]] juce::String takeToText (const SungTake& take)
{
    const auto bytes = take.save();
    juce::MemoryOutputStream packed;
    {
        juce::GZIPCompressorOutputStream zip (packed, 6);
        zip.write (bytes.data(), bytes.size());
    }
    return juce::Base64::toBase64 (packed.getData(), packed.getDataSize());
}

[[maybe_unused]] SungTake takeFromText (const juce::String& text)               // damaged = empty
{
    SungTake take;
    juce::MemoryOutputStream packed;

    if (text.isEmpty() || (size_t) text.length() > maxTakeText || ! juce::Base64::convertFromBase64 (packed, text))
        return take;

    juce::MemoryInputStream source (packed.getData(), packed.getDataSize(), false);
    juce::GZIPDecompressorInputStream zip (source);
    std::vector<std::uint8_t> bytes;

    for (;;)                                                   // step by step: a small text can unpack to gigabytes
    {
        constexpr int step = 1 << 16;
        const auto size = bytes.size();
        if (size > maxTakeBytes)
            return take;

        bytes.resize (size + (size_t) step);
        const int got = zip.read (bytes.data() + size, step);
        bytes.resize (size + (size_t) juce::jmax (0, got));
        if (got <= 0)
            break;
    }

    take.load (bytes.data(), bytes.size());
    return take;
}

[[maybe_unused]] juce::String listToText (const NoteList& list)
{
    juce::MemoryOutputStream out;
    out.writeInt (noteBytes);                                  // later versions may append fields

    for (const auto& n : list)
    {
        out.writeInt ((int) n.id);
        out.writeDouble (n.start);
        out.writeDouble (n.end);
        out.writeFloat (n.sung);
        out.writeByte ((char) n.mode);
        out.writeFloat (n.target);
        out.writeFloat (n.retuneMs);
        out.writeFloat (n.vibrato);
    }

    return juce::Base64::toBase64 (out.getData(), out.getDataSize());
}

[[maybe_unused]] NoteList listFromText (const juce::String& text)               // drops what makes no sense
{
    NoteList list;
    juce::MemoryOutputStream bytes;

    if (text.isEmpty() || (size_t) text.length() > maxTakeText || ! juce::Base64::convertFromBase64 (bytes, text))
        return list;

    juce::MemoryInputStream in (bytes.getData(), bytes.getDataSize(), false);
    const int size = in.readInt();

    if (size < noteBytes || size > 4096)
        return list;

    for (; in.getNumBytesRemaining() >= size && list.size() < (size_t) maxNotes;)
    {
        const auto next = in.getPosition() + size;
        Note n;
        n.id       = (std::uint32_t) in.readInt();
        n.start    = in.readDouble();
        n.end      = in.readDouble();
        n.sung     = in.readFloat();
        const int mode = (juce::uint8) in.readByte();
        n.target   = in.readFloat();
        n.retuneMs = in.readFloat();
        n.vibrato  = in.readFloat();
        in.setPosition (next);

        const bool sane = std::isfinite (n.start) && std::isfinite (n.end) && std::isfinite (n.sung) && std::isfinite (n.target)
                       && std::isfinite (n.retuneMs) && std::isfinite (n.vibrato)
                       && n.start > -maxHostTime && n.end < maxHostTime && n.end > n.start && mode <= (int) NoteMode::asSung;
        if (! sane)
            continue;

        n.mode     = (NoteMode) mode;
        n.sung     = juce::jlimit (0.0f, 128.0f, n.sung);
        n.target   = juce::jlimit (0.0f, 128.0f, n.target);
        n.retuneMs = n.retuneMs < 0.0f ? -1.0f : juce::jmin (n.retuneMs, 400.0f);
        n.vibrato  = juce::jlimit (-1.0f, 1.0f, n.vibrato);
        list.push_back (n);
    }

    return list;
}
} // namespace

//==================================================================================================
class Processor::NotesAction final : public juce::UndoableAction
{
public:
    NotesAction (Processor& p, std::shared_ptr<NotesStep> s) : owner (p), step (std::move (s)), units (step->recording ? takeUnits : editUnits) {}

    bool perform() override        { if (! std::exchange (isNew, false)) owner.applyNotesStep (*step, true); return true; }    // new: done already
    bool undo() override           { owner.applyNotesStep (*step, false); return true; }
    int getSizeInUnits() override  { return units; }

private:
    Processor& owner;
    const std::shared_ptr<NotesStep> step;
    const int units;
    bool isNew = true;
};

//==================================================================================================
// Audio thread

double Processor::readPlayHead (int numSamples) noexcept
{
    constexpr auto unknown = std::numeric_limits<double>::quiet_NaN();
    blockCount.fetch_add (1, std::memory_order_relaxed);
    audioAsleep.store (false, std::memory_order_relaxed);

    bool answered = false, playing = false;
    double time = unknown;

    if (auto* head = getPlayHead())
        if (const auto info = head->getPosition())
        {
            answered = true;
            playing  = info->getIsPlaying();

            if (const auto samples = info->getTimeInSamples())       time = (double) *samples / blockRate;
            else if (const auto seconds = info->getTimeInSeconds())  time = *seconds;

            if (! (std::abs (time) < maxHostTime))
                time = unknown;
        }

    const bool known = std::isfinite (time);

    if (numSamples > 0)                                        // hosts send empty blocks with new parameters
    {
        // Two kinds of hosts whose position is of no use: it stands still while they play, or runs although they never say that they play.
        const double length = numSamples / blockRate;
        const bool stands   = known && juce::exactlyEqual (time, hostClock.last);
        const bool advances = known && hostClock.lastLength > 0.0 && std::abs (time - hostClock.last - hostClock.lastLength) < 0.001;
        hostClock.frozen  = playing && stands ? hostClock.frozen + length : 0.0;
        hostClock.running = ! playing && advances ? hostClock.running + length : 0.0;
        hostClock.last = time;
        hostClock.lastLength = length;
    }

    const bool usable = known && hostClock.frozen < 0.5;

    if (! answered || playing || known)                        // stopped and no position: that may change once it plays
        timeUsable.store (usable && hostClock.running < 2.0, std::memory_order_relaxed);

    playingNow.store (playing, std::memory_order_relaxed);

    // While the host plays, the output is what came in one latency ago.
    if (usable)
        heardSeconds.store (juce::jmax (0.0, playing ? time - dsp.latencySamples() / blockRate : time), std::memory_order_relaxed);

    return playing && usable ? time : unknown;
}

//==================================================================================================
// State the editor asks for

bool Processor::noteRecording() const noexcept                 { return hasNotes && recordingArmed.load(); }
bool Processor::notesOn() const noexcept                       { return hasNotes && notesEnabled.load(); }
bool Processor::hostGivesTime() const noexcept                 { return hasNotes && timeUsable.load(); }
bool Processor::hostPlaying() const noexcept                   { return hasNotes && playingNow.load() && ! audioAsleep.load(); }
double Processor::hostSeconds() const noexcept                 { return hasNotes ? heardSeconds.load() : -1.0; }

void Processor::setNoteRecording (bool shouldRecord)
{
    if constexpr (hasNotes)
    {
        adoptLoadedNotes();

        if (recordingArmed.exchange (shouldRecord) != shouldRecord)
            notesChanged.sendChangeMessage();                  // the timer finishes the pass
    }
    else
        juce::ignoreUnused (shouldRecord);
}

void Processor::setNotesOn (bool shouldBeOn)
{
    if constexpr (hasNotes)
    {
        adoptLoadedNotes();

        if (notesEnabled.exchange (shouldBeOn) != shouldBeOn)
        {
            notesChanged.sendChangeMessage();
            tellHostOfState();
        }
    }
    else
        juce::ignoreUnused (shouldBeOn);
}

float Processor::scaleNote (float sungMidi) const noexcept
{
    if constexpr (hasNotes)
    {
        const auto index = [this] (int i) { return juce::roundToInt (raw[(size_t) i]->load()); };
        const auto scale = (Scale) index (param::scale);
        unsigned mask = scaleMask (scale, index (param::key));

        if (scale == Scale::custom)
        {
            mask = 0;
            for (int n = 0; n < 12; ++n)
                mask |= raw[(size_t) (param::note0 + n)]->load() >= 0.5f ? 1u << n : 0u;
        }

        const float pitch = sungMidi - 12.0f * std::log2 (raw[param::concertA]->load() / 440.0f);      // counted from Concert A, like a target

        if (! std::isfinite (pitch) || std::abs (pitch) > 1000.0f)
            return 0.0f;

        float best = pitch;                                    // no note allowed: nothing is pulled anywhere
        if (mask != 0)
            for (int centre = juce::roundToInt (pitch), n = centre - 12, first = 1; n <= centre + 12; ++n)
                if (((mask >> (((n % 12) + 12) % 12)) & 1u) != 0 && (std::exchange (first, 0) == 1 || std::abs (pitch - (float) n) < std::abs (pitch - best)))
                    best = (float) n;

        return best;
    }
    else
    {
        juce::ignoreUnused (sungMidi);
        return 0.0f;
    }
}

//==================================================================================================
// Changing take and list. Message thread.

void Processor::changeNotes (NoteList&& list)
{
    const juce::ScopedLock sl (notesLock);
    noteList = std::move (list);
}

void Processor::changeNotes (const NotesState& state)
{
    {
        const juce::ScopedLock sl (notesLock);
        noteList = state.list;

        if (takeCopy != state.take)
        {
            take = *state.take;
            takeVersion = ++versionCounter;
        }
    }
    takeCopy = state.take;
}

std::shared_ptr<const SungTake> Processor::sharedTake()
{
    if (takeCopy == nullptr)
        takeCopy = std::make_shared<const SungTake> (take);

    return takeCopy;
}

void Processor::publishNotes()
{
    const juce::ScopedLock sl (notesLock);

    if (loadedNotes == nullptr)                                // else the audio has the notes of a newer session already
        noteMaps.publish (std::make_unique<const NoteMap> (noteList));
}

// Of a change that was made already.
void Processor::addNotesStep (const juce::String& name, NotesState before, bool recording)
{
    auto step = std::make_shared<NotesStep>();
    const bool newTake = ! recording && before.take != sharedTake();
    step->before    = std::move (before);
    step->after     = recording ? NotesState {} : notesState();
    step->recording = recording || newTake;                    // for the size
    step->session   = notesSession;

    undoManager.beginNewTransaction (name);
    undoManager.perform (new NotesAction (*this, step));
    undoManager.beginNewTransaction();
    step->recording = recording;

    if (recording)
        pass->step = std::move (step);
    else
        tellHostOfState();
}

void Processor::applyNotesStep (NotesStep& step, bool forward)
{
    adoptLoadedNotes();

    if (step.session != notesSession)
        return;                                                // made in a session that is gone; the history is about to be cleared

    cancelDrag();
    finishPass (true);                                         // an undo while recording takes back what was sung so far, and a redo returns it
    if (step.before.take != step.after.take)
        uncutLeftovers.clear();

    changeNotes (forward ? step.after : step.before);
    publishNotes();
    notesChanged.sendChangeMessage();
    tellHostOfState();
}

//==================================================================================================
// Edits

bool Processor::editNotes (const juce::String& name, const std::function<bool (NoteList&, std::uint32_t&)>& edit)
{
    if constexpr (hasNotes)
    {
        adoptLoadedNotes();
        cancelDrag();
        auto list = noteList;
        auto id = nextNoteId;

        if (edit == nullptr || ! edit (list, id))
            return false;

        sanitise (list, id);
        nextNoteId = id;

        if (identical (list, noteList))
            return false;

        finishPass (false);
        auto before = notesState();
        changeNotes (std::move (list));
        publishNotes();
        addNotesStep (name, std::move (before), false);
        notesChanged.sendChangeMessage();
        return true;
    }
    else
    {
        juce::ignoreUnused (name, edit);
        return false;
    }
}

void Processor::beginNoteDrag()
{
    if constexpr (hasNotes)
    {
        adoptLoadedNotes();
        cancelDrag();
        beforeDrag = noteList;                                 // from now on the timer leaves the list alone
    }
}

void Processor::previewNotes (const NoteList& preview)
{
    if constexpr (hasNotes)
    {
        adoptLoadedNotes();

        if (! beforeDrag)                                      // an undo or a new session has ended the drag
            return;

        auto list = preview;
        sanitise (list, nextNoteId);

        if (identical (list, noteList))
            return;

        changeNotes (std::move (list));
        publishNotes();
        notesChanged.sendChangeMessage();
    }
    else
        juce::ignoreUnused (preview);
}

void Processor::endNoteDrag (const juce::String& name, bool keep)
{
    if constexpr (hasNotes)
    {
        adoptLoadedNotes();

        if (! beforeDrag)
            return;

        if (! keep || identical (noteList, *beforeDrag))
        {
            cancelDrag();
            return;
        }

        auto dragged = noteList;
        changeNotes (std::move (*beforeDrag));
        beforeDrag.reset();
        finishPass (false);
        auto before = notesState();
        changeNotes (std::move (dragged));
        publishNotes();
        addNotesStep (name, std::move (before), false);
        notesChanged.sendChangeMessage();
    }
    else
        juce::ignoreUnused (name, keep);
}

void Processor::cancelDrag()
{
    if (! beforeDrag)
        return;

    auto list = std::move (*beforeDrag);
    beforeDrag.reset();

    if (identical (list, noteList))
        return;

    changeNotes (std::move (list));
    publishNotes();
    notesChanged.sendChangeMessage();
}

void Processor::clearNotes()
{
    if constexpr (hasNotes)
    {
        adoptLoadedNotes();
        cancelDrag();
        finishPass (false);
        dropRecording();

        if (take.empty() && noteList.empty())
            return;

        auto before = notesState();
        changeNotes (NotesState { std::make_shared<const SungTake>(), {} });
        publishNotes();
        addNotesStep ("Clear notes", std::move (before), false);
        notesChanged.sendChangeMessage();
    }
}

//==================================================================================================
// Recording

void Processor::collectRecordingWithLock()                     // with prepareLock
{
    if constexpr (hasNotes)
        if (prepared.load (std::memory_order_acquire))
        {
            SungPoint points[256];
            while (const int n = dsp.popRecording (points, (int) std::size (points)))
                if (heardPoints.size() < maxHeard)
                    heardPoints.insert (heardPoints.end(), points, points + n);
        }
}

void Processor::collectRecording()
{
    const juce::ScopedLock sl (prepareLock);
    collectRecordingWithLock();
}

void Processor::dropRecording()
{
    const juce::ScopedLock sl (prepareLock);
    collectRecordingWithLock();
    heardPoints.clear();
    uncutLeftovers.clear();
}

void Processor::pollNotes()
{
    if constexpr (hasNotes)
    {
        adoptLoadedNotes();
        {
            const juce::ScopedLock sl (notesLock);
            noteMaps.collect();
        }

        // Logic stops calling when it stops, without telling that it does not play any more.
        const auto blocks = blockCount.load (std::memory_order_relaxed);
        sleepTicks = blocks == seenBlocks ? juce::jmin (sleepTicks + 1, asleepAfter) : 0;
        seenBlocks = blocks;
        if (sleepTicks >= asleepAfter)
            audioAsleep = true;

        const bool playing = hostPlaying(), time = hostGivesTime();
        if (std::exchange (shownPlaying, playing) != playing || std::exchange (shownTime, time) != time)
            notesChanged.sendChangeMessage();

        if (beforeDrag)
            return;                                            // the user holds the list. What is sung meanwhile waits

        std::vector<SungPoint> points;
        {
            const juce::ScopedLock sl (prepareLock);
            collectRecordingWithLock();
            points.swap (heardPoints);
        }

        for (const auto& range : std::exchange (uncutLeftovers, {}))
            addToPass (range);

        for (size_t from = 0; from < points.size();)           // one stretch without a jump after the other
        {
            size_t to = from + 1;
            while (to < points.size() && points[to].time > points[to - 1].time && points[to].time < points[to - 1].time + jump)
                ++to;

            addToPass (points.data() + from, (int) (to - from));
            from = to;
        }

        if (! pass)
            return;

        quietTicks = points.empty() ? quietTicks + 1 : 0;

        const bool stopped = quietTicks >= quietAfterStop && ! (playing && noteRecording());

        if (stopped && std::none_of (pass->segments.begin(), pass->segments.end(), [] (const Segment& s) { return ! s.uncut.empty(); }))
        {
            finishPass (true);
            publishNotes();                                    // not before: what is heard shall not change while it is recorded
            notesChanged.sendChangeMessage();
            tellHostOfState();
        }
        else if (++cutTicks >= cutEvery || quietTicks > 0)
        {
            cutPass (false);
        }
    }
}

void Processor::addToPass (const SungPoint* points, int count)
{
    auto before = pass ? NotesState {} : notesState();
    SungTake::Range touched;
    {
        const juce::ScopedLock sl (notesLock);
        touched = take.add (points, count);

        if (touched.empty())
            return;                                            // garbage, or the recording is full

        takeVersion = ++versionCounter;
    }
    takeCopy = nullptr;

    if (! pass)
    {
        pass = std::make_unique<Pass>();
        pass->firstId = nextNoteId;
        addNotesStep (recordStepName, std::move (before), true);
        cutTicks = cutEvery;
    }

    addToPass (touched);
}

void Processor::addToPass (SungTake::Range range)
{
    if (range.empty())
        return;

    if (! pass)                                                // frames left over by an edit
    {
        pass = std::make_unique<Pass>();
        pass->firstId = nextNoteId;
        addNotesStep (recordStepName, notesState(), true);
        cutTicks = 0;
    }

    auto& segments = pass->segments;
    auto it = std::find_if (segments.begin(), segments.end(), [&] (const Segment& s) { return meet (s.range, range); });

    if (it == segments.end())
    {
        segments.push_back ({ range, range, {} });
        return;
    }

    it->range = hull (it->range, range);
    it->uncut = hull (it->uncut, range);

    for (auto other = std::next (it); other != segments.end();)        // it may have grown into another one
    {
        if (! meet (it->range, other->range))
        {
            ++other;
            continue;
        }
        it->range = it->uncut = hull (it->range, other->range);
        it->fresh.clear();
        other = segments.erase (other);
    }
}

// Notes are cut anew only from the last rest before the new frames to the next one behind them: a phrase may continue, and where its notes
// begin and end depends on what comes later. Without a rest it is maxPhrase, but at the edge of a note.
void Processor::cutSegment (Segment& s) const
{
    const auto rest = [this, &s] (double from, double step)
    {
        for (int i = 1, silent = 0;; ++i)
        {
            const double at = from + i * step;
            silent = take.at (at).midi < 0.0f ? silent + 1 : 0;

            if (silent >= restFrames)
                return at;

            if (std::abs (at - from) >= maxPhrase)
            {
                for (const auto& n : s.fresh)
                    if (n.start < at && at < n.end)
                        return step > 0 ? n.end : n.start;
                return at;
            }
        }
    };

    const SungTake::Range range { rest (s.uncut.start, -frame), rest (juce::jmin (s.uncut.end, s.uncut.start + maxCut), frame) };
    NoteList list;

    for (auto n : s.fresh)
        if (n.start < range.start)
        {
            n.end = juce::jmin (n.end, range.start);
            list.push_back (n);
        }

    const auto cut = findNotes (take, range);
    list.insert (list.end(), cut.begin(), cut.end());

    for (auto n : s.fresh)
        if (n.end > range.end)
        {
            n.start = juce::jmax (n.start, range.end);
            list.push_back (n);
        }

    s.fresh = std::move (list);
    s.uncut.start = juce::jmin (range.end, s.uncut.end);
}

// The list is always made from the one before the pass, so that it does not depend on when the timer came.
void Processor::cutPass (bool everything)
{
    cutTicks = 0;
    bool anything = false;

    for (auto& s : pass->segments)
        while (! s.uncut.empty() && (everything || ! anything))
        {
            cutSegment (s);
            anything = true;
        }

    if (! anything)
        return;

    auto list = pass->step->before.list;
    auto id = pass->firstId;

    for (const auto& s : pass->segments)
    {
        auto range = s.range;
        NoteList fresh;

        for (const auto& n : s.fresh)
            if (n.end > range.start && n.start < range.end)
                fresh.push_back (n);

        // A note held across the edge of the pass takes in the part that is there already, and nothing else outside: that may have been
        // edited by hand.
        if (! fresh.empty() && fresh.front().start < range.start)
        {
            auto& n = fresh.front();
            double start = range.start;
            for (const auto& old : list)
                if (old.start < range.start && old.end > range.start - touching)
                    start = n.start - old.start < touching ? old.start : n.start;
            n.start = range.start = start;
        }

        if (! fresh.empty() && fresh.back().end > range.end)
        {
            auto& n = fresh.back();
            double end = range.end;
            for (const auto& old : list)
                if (old.end > range.end && old.start < range.end + touching)
                    end = old.end - n.end < touching ? old.end : n.end;
            n.end = range.end = end;
        }

        fresh.erase (std::remove_if (fresh.begin(), fresh.end(), [] (const Note& n) { return n.end - n.start < touching; }), fresh.end());
        list = mergeNotes (list, fresh, range, id);
    }

    nextNoteId = juce::jmax (nextNoteId, id);
    changeNotes (std::move (list));
    notesChanged.sendChangeMessage();
}

// cutFirst = false: the notes stay as the user sees them, the newest frames begin the next pass.
void Processor::finishPass (bool cutFirst)
{
    if (! pass)
        return;

    if (cutFirst)
        cutPass (true);
    else
        for (const auto& s : pass->segments)
            if (! s.uncut.empty())
                uncutLeftovers.push_back (s.uncut);

    auto& step = *pass->step;
    step.after = notesState();
    step.recording = false;
    pass.reset();
}

//==================================================================================================
// Session

void Processor::saveNotes (juce::XmlElement& parent) const
{
    if constexpr (hasNotes)
    {
        SungTake recorded;
        NoteList list;
        juce::String text;
        std::uint32_t version = 0;
        {
            const juce::ScopedLock sl (notesLock);
            const auto& t = loadedNotes != nullptr ? loadedNotes->take : take;
            list    = loadedNotes != nullptr ? loadedNotes->list : noteList;
            version = loadedNotes != nullptr ? loadedNotes->takeVersion : takeVersion;

            if (! t.empty())
            {
                if (encodedVersion == version)
                    text = encodedTake;
                else
                    recorded = t;
            }
        }

        if (! recorded.empty())
        {
            text = takeToText (recorded);
            const juce::ScopedLock sl (notesLock);
            encodedTake = text;
            encodedVersion = version;
        }

        if (text.isEmpty() && list.empty() && notesOn())
            return;                                            // never used: the session looks as it did before there were notes

        auto* e = parent.createNewChildElement (notesTag);
        e->setAttribute ("version", notesVersion);
        e->setAttribute ("on", notesOn() ? 1 : 0);
        if (! list.empty())
            e->setAttribute ("list", listToText (list));
        if (text.isNotEmpty())
            e->setAttribute ("take", text);
    }
    else
        juce::ignoreUnused (parent);
}

void Processor::loadNotes (const juce::XmlElement& parent)
{
    if constexpr (hasNotes)
    {
        auto loaded = std::make_unique<LoadedNotes>();
        bool on = true;

        if (const auto* e = parent.getChildByName (notesTag); e != nullptr && e->getIntAttribute ("version") == notesVersion)
        {
            on = e->getIntAttribute ("on", 1) != 0;
            loaded->take = takeFromText (e->getStringAttribute ("take"));
            loaded->list = listFromText (e->getStringAttribute ("list"));

            for (const auto& n : loaded->list)
                if (n.id < std::numeric_limits<std::uint32_t>::max() - (std::uint32_t) maxNotes)
                    loaded->nextId = juce::jmax (loaded->nextId, n.id + 1);
            sanitise (loaded->list, loaded->nextId);
        }

        recordingArmed = false;                                // what is played now belongs to the last session
        {
            const juce::ScopedLock sl (notesLock);
            noteMaps.publish (std::make_unique<const NoteMap> (loaded->list));
            loaded->takeVersion = ++versionCounter;
            loadedNotes = std::move (loaded);
            notesEnabled = on;
        }

        if (const auto* mm = juce::MessageManager::getInstanceWithoutCreating(); mm != nullptr && mm->isThisTheMessageThread())
            adoptLoadedNotes();
    }
    else
        juce::ignoreUnused (parent);
}

void Processor::adoptLoadedNotes()
{
    {
        const juce::ScopedLock sl (notesLock);

        if (loadedNotes == nullptr)
            return;

        take        = std::move (loadedNotes->take);
        noteList    = std::move (loadedNotes->list);
        nextNoteId  = loadedNotes->nextId;
        takeVersion = loadedNotes->takeVersion;
        loadedNotes.reset();
    }

    ++notesSession;                                            // undo steps of the last one have no effect any more
    takeCopy = nullptr;
    pass.reset();
    beforeDrag.reset();
    dropRecording();
    notesChanged.sendChangeMessage();
}
} // namespace ovt
