// Notes edited by hand: host position, recording, edits with undo, and their place in the session.
//
// Ways of the data
//   Recording: engine (audio thread) -> heardPoints -> timer: Pass, take, then notes cut from it -> undo step "Record notes".
//   Comparing: the same points without a pass -> FitCheck -> fitOff, which pauses the edits.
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
constexpr auto shiftStepName   = "Move all notes";
constexpr auto loadStepName    = "Load";
constexpr int  notesVersion    = 1;                            // raise only if older versions must not read it; fields can be added without
constexpr int  oldNoteBytes    = 4 + 8 + 8 + 4 + 1 + 4 + 4 + 4, noteBytes = oldNoteBytes + 1;   // with byHand
constexpr int  maxNotes        = 100000;
constexpr size_t maxTakeBytes  = 16u << 20, maxTakeText = 24u << 20;    // far beyond SungTake::maxSeconds; stops damaged data
constexpr double maxHostTime   = 360000.0;                     // seconds; anything beyond is garbage
constexpr double frame         = SungTake::frameSeconds;
constexpr double jump          = 0.02;                         // points further apart do not belong together
constexpr size_t maxHeard      = (size_t) (2.0 * SungTake::maxSeconds / frame);
constexpr int  restFrames      = 40;                           // 200 ms without a voice: nothing before it matters to the notes after it
constexpr double maxPhrase     = 8.0;                          // so far notes are cut anew if there is no rest
constexpr double context       = 4.5;                          // findNotes() leaves out what is far quieter than the voice around it
constexpr double maxCut        = 30.0;                         // seconds at once, for a bounce that brings the whole song in a moment
constexpr double again         = 0.05;                         // seconds a jump may lead back before it counts as a loop
constexpr double margin        = 0.25;                         // of silence that is recorded before and after a voice
constexpr int  someVoice       = 8;                            // frames that must have a voice before notes are looked for
constexpr size_t atOnce        = 400;                          // frames
constexpr double touching      = 0.03;                         // also the shortest piece worth keeping
constexpr int  cutEvery        = 4;                            // timer ticks
constexpr int  quietAfterStop  = 3;                            // timer ticks without anything new: the pass is over
constexpr int  asleepAfter     = 10;                           // timer ticks without audio: the host does not play, whatever it said last
constexpr int  takeUnits = 10, editUnits = 1;                  // for the limit of the history: steps with a recording of their own are large

bool identical (const Note& a, const Note& b) noexcept
{
    const auto eq = [] (auto x, auto y) { return juce::exactlyEqual (x, y); };
    return a.id == b.id && a.mode == b.mode && a.byHand == b.byHand && eq (a.start, b.start) && eq (a.end, b.end) && eq (a.sung, b.sung) && eq (a.target, b.target)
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

SungTake::Range common (SungTake::Range a, SungTake::Range b) noexcept     { return { juce::jmax (a.start, b.start), juce::jmin (a.end, b.end) }; }
bool meet (SungTake::Range a, SungTake::Range b) noexcept                 { return a.start <= b.end + jump && b.start <= a.end + jump; }

bool sameTake (const SungTake& a, const SungTake& b)            // as far as a session keeps it
{
    return std::abs (a.seconds() - b.seconds()) < 0.5 * frame && a.save() == b.save();
}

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
        out.writeByte (n.byHand ? 1 : 0);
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

    if (size < oldNoteBytes || size > 4096)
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
        n.byHand   = size > oldNoteBytes && in.readByte() == 1;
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
    NotesAction (Processor& p, std::shared_ptr<NotesStep> s, bool large) : owner (p), step (std::move (s)), units (large ? takeUnits : editUnits) {}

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
    if (std::exchange (hostClock.playing, playing) && ! playing)
        stopCount.fetch_add (1, std::memory_order_relaxed);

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

Processor::NotesFit Processor::notesFit() const noexcept       { return hasNotes && fitOff.load() ? NotesFit::off : NotesFit::fits; }
double Processor::notesShift() const noexcept                  { return hasNotes && fitOff.load() ? fitShift.load() : 0.0; }
bool Processor::recordingFull() const noexcept                 { return hasNotes && takeFull.load(); }

void Processor::setNoteRecording (bool shouldRecord)
{
    if constexpr (hasNotes)
    {
        adoptLoadedNotes();

        if (recordingArmed.load() == shouldRecord)
            return;

        if (shouldRecord)
        {
            finishPass();                                      // the timer has not got round to the last one
            dropRecording();
            fitWanted = false;
        }

        recordingArmed = shouldRecord;                         // off: the timer waits for the last frames and finishes the pass
        notesChanged.sendChangeMessage();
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

    if (std::exchange (takeCopy, state.take) != state.take)
    {
        takeFull = take.seconds() > SungTake::maxSeconds - 1.0;
        setFit (state.fit, false);
        fitCheck.takeChanged();
        judgeFit();                                            // with what was sung last
    }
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
std::shared_ptr<Processor::NotesStep> Processor::addNotesStep (const juce::String& name, NotesState before, bool recording)
{
    auto step = std::make_shared<NotesStep>();
    step->before  = std::move (before);
    step->after   = notesState();
    step->session = notesSession;

    undoManager.beginNewTransaction (name);
    undoManager.perform (new NotesAction (*this, step, recording || step->after.take != step->before.take));
    undoManager.beginNewTransaction();
    return step;
}

void Processor::applyNotesStep (NotesStep& step, bool forward)
{
    adoptLoadedNotes();
    cancelDrag();
    finishPass();                                              // an undo while recording takes back what was sung so far, and a redo returns it
    dropRecording();

    if (step.session != notesSession)
        return;                                                // made in a session that is gone; the history is about to be cleared

    changeNotes (forward ? step.after : step.before);
    publishNotes();
    notesChanged.sendChangeMessage();
    tellHostOfState();
}

void Processor::clearHistory()
{
    heldVoice = heldQuality = {};
    adoptLoadedNotes();
    undoManager.clearUndoHistory();

    // Notes that a loaded session has replaced can be fetched back.
    if (const auto before = std::exchange (beforeLoad, std::nullopt))
        if (! (identical (before->list, noteList) && sameTake (*before->take, take)))
            loadStep = addNotesStep (loadStepName, *before);
}

//==================================================================================================
// Edits

bool Processor::editNotes (const juce::String& name, const std::function<bool (NoteList&, std::uint32_t&)>& edit)
{
    if constexpr (hasNotes)
    {
        adoptLoadedNotes();
        cancelDrag();
        settlePass();
        auto list = noteList;
        auto id = nextNoteId;

        if (edit == nullptr || ! edit (list, id))
            return false;

        sanitise (list, id);
        nextNoteId = id;

        if (identical (list, noteList))
            return false;

        finishPass();
        auto before = notesState();
        changeNotes (std::move (list));
        publishNotes();
        addNotesStep (name, std::move (before));
        notesChanged.sendChangeMessage();
        tellHostOfState();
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
        settlePass();
        finishPass();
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
        finishPass();
        auto before = notesState();
        changeNotes (std::move (dragged));
        publishNotes();
        addNotesStep (name, std::move (before));
        notesChanged.sendChangeMessage();
        tellHostOfState();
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
        settlePass();
        finishPass();
        dropRecording();

        if (take.empty() && noteList.empty())
            return;

        auto before = notesState();
        changeNotes (NotesState { std::make_shared<const SungTake>(), {}, {} });
        publishNotes();
        addNotesStep ("Clear notes", std::move (before));
        notesChanged.sendChangeMessage();
        tellHostOfState();
    }
}

void Processor::shiftNotes (double seconds)
{
    if constexpr (hasNotes)
    {
        adoptLoadedNotes();
        cancelDrag();
        settlePass();

        if (! (std::abs (seconds) < maxHostTime))
            return;

        const double by = std::round (seconds / frame) * frame;        // both by the same, whatever the grid of the take
        NotesState moved { nullptr, noteList, {} };
        auto recorded = std::make_shared<SungTake> (take);
        recorded->shift (by);

        if (std::abs (by) < 0.5 * frame || (take.empty() && noteList.empty()) || (! take.empty() && std::abs (recorded->extent().start - take.extent().start - by) > 0.5 * frame))
            return;                                            // nothing to do, or it would go beyond the end of all songs

        for (auto& n : moved.list)
        {
            n.start += by;
            n.end   += by;
        }
        moved.take = std::move (recorded);

        finishPass();
        auto before = notesState();
        changeNotes (moved);
        publishNotes();
        addNotesStep (shiftStepName, std::move (before));
        notesChanged.sendChangeMessage();
        tellHostOfState();
    }
    else
        juce::ignoreUnused (seconds);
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

        // Logic stops calling when it stops, without telling that it does not play any more; and also while it plays, when a track has been
        // silent for a moment. Nobody can tell which it is, so a recording stays open.
        const auto blocks = blockCount.load (std::memory_order_relaxed);
        sleepTicks = blocks == seenBlocks ? juce::jmin (sleepTicks + 1, asleepAfter) : 0;
        seenBlocks = blocks;
        if (sleepTicks >= asleepAfter)
            audioAsleep = true;

        const bool playing = hostPlaying(), time = hostGivesTime();
        if (std::exchange (shownPlaying, playing) != playing || std::exchange (shownTime, time) != time)
            notesChanged.sendChangeMessage();

        const auto stops = stopCount.load (std::memory_order_relaxed);
        if (std::exchange (seenStops, stops) != stops)
            fitCheck.hostStopped (take);

        if (beforeDrag)
            return;                                            // the user holds the list. What is sung meanwhile waits

        std::vector<SungPoint> points;
        {
            const juce::ScopedLock sl (prepareLock);
            collectRecordingWithLock();
            points.swap (heardPoints);
        }

        if (pass || recordingArmed)
            feedPass (points);
        else
            pollFit (points);

        if (pass)
        {
            quietTicks = points.empty() ? quietTicks + 1 : 0;

            const bool stopped = quietTicks >= quietAfterStop && ! (playingNow && noteRecording());
            const bool cut = std::none_of (pass->segments.begin(), pass->segments.end(), [] (const Segment& s) { return ! s.uncut.empty(); });
            const bool resting = quietTicks > 0 && audioAsleep && cut && pass->step != nullptr;

            if (stopped && pass->step == nullptr)
                pass.reset();                                  // nobody has sung: as if nothing had been played
            else if (stopped && cut)
                finishPass();
            else if (! std::exchange (restingPass, resting) && resting)
            {
                publishNotes();                                // nothing is heard now, so they may change
                tellHostOfState();                             // it may have stopped, and the user save the session
            }
            else if (++cutTicks >= cutEvery || quietTicks > 0)
                cutPass (false);
        }

        const bool edits = std::any_of (noteList.begin(), noteList.end(), [] (const Note& n)
        {
            return n.mode != NoteMode::automatic || n.retuneMs >= 0.0f || n.vibrato < 0.0f || n.vibrato > 0.0f;
        });
        if (! edits && fitOff)
            setFit ({}, false);                                // nothing to pause
        fitWanted = edits && ! pass && ! recordingArmed && ! fitAnyway && notesOn() && ! take.empty();
    }
}

//==================================================================================================
// Does the voice belong to the notes?

void Processor::setFit (const FitCheck::Answer& fit, bool anyway)
{
    {
        const juce::ScopedLock sl (notesLock);

        if (loadedNotes != nullptr)
            return;                                            // the state of a newer session is in force already

        const auto before = currentFit();
        fitAway  = fit.away;                                   // first: it says what `off` means
        fitOff   = fit.off;
        fitShift = fit.shift;
        if (fitAnyway.exchange (anyway) == anyway && before.off == fit.off && before.away == fit.away && juce::exactlyEqual (before.shift, fit.shift))
            return;
    }
    notesChanged.sendChangeMessage();
}

void Processor::judgeFit()                                     { setFit (fitCheck.judge (take, currentFit()), fitAnyway); }

void Processor::pollFit (const std::vector<SungPoint>& points)
{
    if (isNonRealtime())
        return;                                                // a bounce takes what it finds

    fitCheck.add (points.data(), (int) points.size());

    if (fitWanted && fitCheck.wantsToJudge())
        judgeFit();
}

void Processor::useNotesAnyway()
{
    if constexpr (hasNotes)
    {
        adoptLoadedNotes();

        if (! fitOff)
            return;

        setFit ({}, true);
        tellHostOfState();
    }
}

//==================================================================================================
// A pass

// What was sung, in order; it may jump.
void Processor::feedPass (const std::vector<SungPoint>& points)
{
    for (size_t from = 0; from < points.size();)
    {
        size_t to = from + 1;
        while (to < points.size() && to - from < atOnce && points[to].time > points[to - 1].time && points[to].time < points[to - 1].time + jump)
            ++to;

        // The host has said that it stopped, and this is what was played after that.
        if (pass && pass->stops != stopCount && std::abs (points[from].time - pass->lastTime) > jump)
        {
            if (pass->step != nullptr)
            {
                finishPass();
                return;
            }
            pass.reset();                                      // nobody has sung yet
        }

        if (! addToPass (points.data() + from, (int) (to - from)))
        {
            finishPass();
            return;                                            // the rest belongs to the next round of a loop
        }
        from = to;
    }
}

bool Processor::addToPass (const SungPoint* points, int count)
{
    if (! (std::abs (points[0].time) < maxHostTime && std::abs (points[count - 1].time) < maxHostTime))
        return true;                                           // garbage

    const auto startOver = [this]
    {
        pass = std::make_unique<Pass>();
        pass->firstId = nextNoteId;
        pass->stops = stopCount;
        cutTicks = cutEvery;
    };
    if (! pass)
        startOver();

    // Back where this pass has been before?
    const auto onGrid = [] (double t) { return std::round (t / frame) * frame; };
    const double first = onGrid (points[0].time);
    const auto behind = [&] (const Segment& s) { return std::abs (first - s.range.end) < jump; };      // goes on there, even if the next one is as near
    const auto within = [&] (const Segment& s) { return first > s.range.start - 0.5 * frame && first < s.range.end + jump; };
    auto it = std::find_if (pass->segments.begin(), pass->segments.end(), behind);
    if (it == pass->segments.end())
        it = std::find_if (pass->segments.begin(), pass->segments.end(), within);

    // A pass that began inside a word may have no pitch for its first moments. The next round knows better.
    const auto seam = [this] (const Segment& s)
    {
        double t = s.range.start;
        while (t < s.range.start + margin && pass->sung.at (t).midi < 0.0f)
            t += frame;
        return t;
    };
    const bool goesOn = first < pass->openUntil && std::abs (first - pass->lastTime) < jump;

    if (it != pass->segments.end() && first < it->range.end - again && ! goesOn)
    {
        if (pass->step != nullptr)
            return false;
        startOver();                                           // nobody has sung yet
        it = pass->segments.end();
    }

    pass->lastTime = points[count - 1].time;

    bool over = false;
    const auto stopAt = [&] (double end)
    {
        while (count > 0 && points[count - 1].time >= end)
        {
            over = over || points[count - 1].time > end + again;
            --count;
        }
    };
    if (goesOn)
        stopAt (pass->openUntil);
    else if (pass->step != nullptr)
        for (const auto& s : pass->segments)
            if (s.range.start > first + 0.5 * frame && s.range.start <= pass->lastTime)      // it runs into something from before
            {
                pass->openUntil = seam (s);
                stopAt (pass->openUntil);
            }
    if (count == 0)
        return ! over;

    // Long silence is not worth the room.
    if (it == pass->segments.end())
    {
        pass->quiet.clear();
        pass->voiceEnd = -maxHostTime * 2.0;
    }
    std::vector<SungPoint> kept;
    auto& quiet = pass->quiet;

    for (int i = 0; i < count; ++i)
    {
        const auto& p = points[i];
        if (p.midi >= 0.0f)
        {
            kept.insert (kept.end(), quiet.begin(), quiet.end());
            quiet.clear();
            kept.push_back (p);
            pass->voiceEnd = p.time;
            ++pass->voicedFrames;
        }
        else if (p.time < pass->voiceEnd + margin)
            kept.push_back (p);
        else
        {
            if (quiet.size() >= (size_t) (margin / frame))
                quiet.erase (quiet.begin());
            quiet.push_back (p);
        }
    }

    if (pass->step != nullptr && ! roomFor (kept))
        return false;

    pass->sung.add (kept.data(), (int) kept.size());

    const SungTake::Range range { first, onGrid (points[count - 1].time) + frame };
    auto& segments = pass->segments;

    if (it == segments.end())
        it = segments.insert (segments.end(), Segment { range, range, {} });

    it->range = hull (it->range, range);
    it->uncut = hull (it->uncut, range);

    for (auto other = segments.begin(); other != segments.end(); ++other)      // it may have closed a gap
        if (other != it && meet (it->range, other->range))
        {
            if (it->range.start < other->range.start)
                pass->openUntil = seam (*other);               // a few frames may be missing yet
            other->range = other->uncut = hull (it->range, other->range);
            other->fresh.clear();
            segments.erase (it);
            break;
        }

    if (pass->step != nullptr)
    {
        storeSung (kept);
    }
    else if (pass->voicedFrames >= someVoice && ! findNotes (pass->sung, { range.end - maxPhrase, range.end }).empty())
    {
        std::vector<SungPoint> all;
        pass->sung.visit (pass->sung.extent(), [&] (double t, SungTake::Frame f) { all.push_back ({ t, f.midi, f.level }); });

        if (! roomFor (all))
        {
            pass.reset();
            return false;
        }
        pass->step = addNotesStep (recordStepName, notesState(), true);
        storeSung (all);
        tellHostOfState();
    }

    return ! over;
}

bool Processor::roomFor (const std::vector<SungPoint>& points)
{
    const auto fits = [&]
    {
        const auto extra = std::count_if (points.begin(), points.end(), [this] (const SungPoint& p) { return ! take.recordedAt (p.time); });
        return extra == 0 || take.seconds() + (double) extra * frame <= SungTake::maxSeconds;
    };

    if (fits())
        return true;

    if (pass->step != nullptr)
    {
        cutPass (true);                                        // where nobody sings any more there is new room
        if (fits())
            return true;
    }

    takeFull = true;
    notesChanged.sendChangeMessage();
    return false;
}

// To be seen and saved at once. What was there before between the words goes with the next cut.
void Processor::storeSung (const std::vector<SungPoint>& points)
{
    {
        const juce::ScopedLock sl (notesLock);
        take.add (points.data(), (int) points.size());
        takeVersion = ++versionCounter;
    }
    takeCopy = nullptr;
}

// The take where the pass has been: what was sung now. Notes touched by hand in which nobody has sung this time keep what they were made from.
SungTake::Range Processor::rebuildTake (const Segment& s, SungTake::Range range)
{
    const auto& before = pass->step->before;
    std::vector<SungTake::Range> kept;

    for (const auto& n : before.list)
        if (const auto shared = common ({ n.start, n.end }, s.range); isTouched (n) && ! common (shared, range).empty())
        {
            range = hull (range, shared);
            if (compareSung (shared, *before.take, pass->sung) == SungAgain::silent)
                kept.push_back (shared);
        }

    range = common (range, s.range);
    std::vector<SungPoint> points;
    const auto collect = [&] (double t, SungTake::Frame f) { points.push_back ({ t, f.midi, f.level }); };
    pass->sung.visit (range, collect);
    for (const auto& k : kept)
        before.take->visit (k, collect);
    {
        const juce::ScopedLock sl (notesLock);
        take.erase (range);
        take.add (points.data(), (int) points.size());
        takeVersion = ++versionCounter;
    }
    takeCopy = nullptr;
    return range;
}

// Notes are cut anew only from the last rest before the new frames to the next one behind them: a phrase may continue, and where its notes
// begin and end depends on what comes later. Without a rest it is maxPhrase, but at the edge of a note. `context` goes on top.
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

    const SungTake::Range range { rest (juce::jmax (s.uncut.start - context, juce::jmin (s.range.start, s.uncut.start)), -frame), rest (juce::jmin (s.uncut.end, s.uncut.start + maxCut), frame) };
    NoteList list;

    for (auto n : s.fresh)
        if (n.start < range.start)
        {
            n.end = juce::jmin (n.end, range.start);
            list.push_back (n);
        }

    for (auto n : findNotes (take, { range.start - context, range.end + context }))
    {
        n.start = juce::jmax (n.start, range.start);
        n.end   = juce::jmin (n.end, range.end);
        if (n.end - n.start >= touching)
            list.push_back (n);
    }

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

    if (pass->step == nullptr)
        return;

    for (auto& s : pass->segments)
        if (! s.uncut.empty())
            s.uncut = hull (s.uncut, rebuildTake (s, s.uncut));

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
        list = mergeRecording (list, *pass->step->before.take, fresh, pass->sung, s.range, range, id);
    }

    keepIds (list);
    changeNotes (std::move (list));
    notesChanged.sendChangeMessage();
}

// Every cut numbers the notes of the pass anew. The editor shall find those again that it has seen.
void Processor::keepIds (NoteList& list)
{
    std::uint32_t next = nextNoteId;
    size_t i = 0;

    for (auto& n : list)
    {
        if (n.id < pass->firstId)
            continue;

        while (i < noteList.size() && (noteList[i].id < pass->firstId || noteList[i].start < n.start - touching))
            ++i;

        const bool known = i < noteList.size() && noteList[i].start < n.start + touching;
        n.id = known ? noteList[i++].id : next++;
    }
    nextNoteId = next;
}

// All that has come so far, as if the timer had just been here.
void Processor::settlePass()
{
    if (! pass && ! recordingArmed)
        return;

    std::vector<SungPoint> points;
    {
        const juce::ScopedLock sl (prepareLock);
        collectRecordingWithLock();
        points.swap (heardPoints);
    }
    feedPass (points);

    if (pass)
        cutPass (true);
}

void Processor::finishPass()
{
    if (recordingArmed.exchange (false))
        notesChanged.sendChangeMessage();

    if (! pass)
        return;

    if (pass->step != nullptr)
    {
        cutPass (true);
        pass->step->after = notesState();
        publishNotes();                                        // not before: what is heard shall not change while it is recorded
        takeFull = take.seconds() > SungTake::maxSeconds - 1.0;
        setFit ({}, false);
        fitCheck.clear();
        notesChanged.sendChangeMessage();
        tellHostOfState();
    }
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
        FitCheck::Answer fit;
        bool anyway = false;
        {
            const juce::ScopedLock sl (notesLock);
            const auto& t = loadedNotes != nullptr ? loadedNotes->take : take;
            list    = loadedNotes != nullptr ? loadedNotes->list : noteList;
            version = loadedNotes != nullptr ? loadedNotes->takeVersion : takeVersion;
            fit     = currentFit();
            anyway  = fitAnyway;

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
        if (fit.off)                                           // a copy of this instance that bounces shall sound the same
        {
            e->setAttribute ("fit", fit.away ? "away" : "off");
            e->setAttribute ("shift", fit.shift);
        }
        if (anyway)
            e->setAttribute ("fit", "anyway");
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

            const auto fit = e->getStringAttribute ("fit");
            const double shift = e->getDoubleAttribute ("shift");
            loaded->fit.off   = (fit == "off" || fit == "away") && ! loaded->take.empty();
            loaded->fit.away  = loaded->fit.off && fit == "away";
            loaded->fit.shift = loaded->fit.off && std::abs (shift) < maxHostTime ? shift : 0.0;
            loaded->anyway    = fit == "anyway";
        }

        recordingArmed = false;                                // what is played now belongs to the last session
        {
            const juce::ScopedLock sl (notesLock);
            noteMaps.publish (std::make_unique<const NoteMap> (loaded->list));
            loaded->takeVersion = ++versionCounter;
            fitAway   = loaded->fit.away;
            fitOff    = loaded->fit.off;
            fitAnyway = loaded->anyway;
            fitShift  = loaded->fit.shift;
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
    std::unique_ptr<LoadedNotes> loaded;
    {
        const juce::ScopedLock sl (notesLock);

        if (loadedNotes == nullptr)
            return;
    }

    auto before = notesState();                                // with the notes as they were before a drag
    before.fit = {};
    if (beforeDrag)
        before.list = *beforeDrag;
    {
        const juce::ScopedLock sl (notesLock);
        loaded      = std::move (loadedNotes);
        take        = std::move (loaded->take);
        noteList    = std::move (loaded->list);
        nextNoteId  = loaded->nextId;
        takeVersion = loaded->takeVersion;
    }

    // One step back leads to the user's own notes, also when a host tries several presets one after the other.
    if (! beforeLoad)
    {
        if (loadStep != nullptr && loadStep->after.take == before.take && identical (loadStep->after.list, before.list))
            beforeLoad = loadStep->before;
        else if (! before.take->empty() || ! before.list.empty())
            beforeLoad = std::move (before);
    }
    loadStep = nullptr;

    ++notesSession;                                            // undo steps of the last one have no effect any more
    takeCopy = nullptr;
    pass.reset();
    beforeDrag.reset();
    dropRecording();
    fitCheck.clear();
    takeFull = take.seconds() > SungTake::maxSeconds - 1.0;
    notesChanged.sendChangeMessage();
}
} // namespace ovt
