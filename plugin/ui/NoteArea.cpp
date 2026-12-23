#include "NoteArea.h"

namespace ovt::ui
{
using namespace juce;

namespace
{
constexpr float leastSpan = 13.0f, widestSpan = 26.0f;         // semitones on screen
constexpr float lowestPitch = 12.0f, highestPitch = 110.0f;
constexpr float dragStart = 3.0f;                              // pixels before a press becomes a drag
constexpr float fineStep = 0.01f;                              // semitones per pixel with Shift: one cent
constexpr double joinable = 1.0;                               // seconds of rest that joining may bridge
constexpr float sameCents = 0.005f;
constexpr int64 tooManyFrames = 10;                            // per pixel; about half a minute in view

String centsText (float pitch)
{
    const auto cents = roundToInt (100.0f * (pitch - (float) roundToInt (pitch)));
    return cents == 0 ? String() : (cents > 0 ? "+" : "-") + String (std::abs (cents)) + (std::abs (cents) == 1 ? " cent" : " cents");
}

String pitchText (float pitch)
{
    const auto cents = centsText (pitch);
    return noteName (roundToInt (pitch), true) + (cents.isEmpty() ? cents : " " + cents);
}

String clockText (double seconds, int decimals)
{
    const auto scale = decimals == 0 ? 1.0 : decimals == 1 ? 10.0 : 100.0;
    const auto units = (int64) std::llround (std::abs (seconds) * scale);
    const auto perMinute = (int64) (60.0 * scale);
    const auto rest = (double) (units % perMinute) / scale;
    return (seconds < 0.0 && units > 0 ? "-" : "") + String (units / perMinute) + ":" + (rest < 10.0 ? "0" : "") + String (rest, decimals);
}

double tickStep (double secondsPerPixel)
{
    for (const auto step : { 0.05, 0.1, 0.2, 0.5, 1.0, 2.0, 5.0, 10.0, 15.0, 30.0, 60.0, 120.0, 300.0, 600.0 })
        if (step / secondsPerPixel >= 58.0)
            return step;
    return 1200.0;
}

bool commandDown (const ModifierKeys& m)   { return m.isCommandDown() || m.isCtrlDown(); }
}

//======================================================================================================
// For screen readers the notes are one control whose value is the note the keyboard is on. Its value can be stepped through.
struct NoteArea::Spot final : public AccessibilityValueInterface
{
    explicit Spot (NoteArea& a) : area (a) {}
    bool isReadOnly() const override                    { return false; }
    double getCurrentValue() const override             { return (double) jmax (0, area.indexOf (area.lead)); }
    String getCurrentValueAsString() const override
    {
        const auto index = area.indexOf (area.lead);
        if (index >= 0)
            return area.describe (index);
        const auto words = area.emptyWords();
        return area.notes().empty() ? words.title + ". " + words.text : String ((int) area.notes().size()) + " notes, none selected";
    }
    void setValue (double v) override                   { area.moveFocusTo (roundToInt (v), false); }
    void setValueAsString (const String&) override      {}
    AccessibleValueRange getRange() const override      { return { { 0.0, jmax (1.0, (double) area.notes().size() - 1.0) }, 1.0 }; }
    NoteArea& area;
};

std::unique_ptr<AccessibilityHandler> NoteArea::createAccessibilityHandler()
{
    return std::make_unique<AccessibilityHandler> (*this, AccessibilityRole::slider, AccessibilityActions(),
                                                   AccessibilityHandler::Interfaces { std::make_unique<Spot> (*this) });
}

NoteArea::NoteArea (Processor& p)
    : processor (p),
      laneFont (fonts->regular (12.0f)), labelFont (fonts->medium (11.5f)), readoutFont (fonts->display (21.0f)),
      titleFont (fonts->medium (18.0f)), textFont (fonts->regular (13.5f))
{
    setOpaque (true);
    setTitle ("Sung notes");
    setWantsKeyboardFocus (true);                        // by a click in here or with Tab, never by itself
    columns.reserve (1024);
    refreshSettings();
    sync();
}

NoteArea::~NoteArea()
{
    onChange = nullptr;
    finishEdits();
}

//======================================================================================================
// Geometry

float NoteArea::xFor (double time) const noexcept
{
    const auto width = (double) getWidth() - (double) pitchLabelWidth;
    return pitchLabelWidth + (float) jlimit (-1.0e5, 1.0e5, (time - start) / length * width);
}

double NoteArea::timeFor (float x) const noexcept
{
    return start + (double) (x - pitchLabelWidth) / jmax (1.0, (double) getWidth() - (double) pitchLabelWidth) * length;
}

float NoteArea::laneHeight() const noexcept          { return ((float) getHeight() - rulerHeight) / (top - bottom); }
float NoteArea::yFor (float midi) const noexcept     { return rulerHeight + (top - midi) * laneHeight(); }
float NoteArea::midiFor (float y) const noexcept     { return top - (y - rulerHeight) / laneHeight(); }

float NoteArea::pitchOf (int index) const noexcept
{
    const auto& n = notes()[(size_t) index];
    if (n.mode == NoteMode::fixed)
        return n.target;
    return n.mode == NoteMode::automatic && (size_t) index < automatic.size() ? automatic[(size_t) index].target : n.sung + knobs.tuning;
}

bool NoteArea::isEdited (const Note& n) noexcept
{
    return n.mode != NoteMode::automatic || n.retuneMs >= 0.0f || std::abs (n.vibrato) > 0.0005f;
}

Rectangle<float> NoteArea::blockOf (int index) const
{
    const auto& n = notes()[(size_t) index];
    const auto height = jmax (6.0f, laneHeight() - jmin (2.0f, laneHeight() * 0.12f));
    const auto left = xFor (n.start), right = jmax (left + 1.0f, xFor (n.end) - 1.0f);
    return Rectangle<float>::leftTopRightBottom (left, 0.0f, right, height).withY (yFor (pitchOf (index)) - height * 0.5f);
}

int NoteArea::firstEndingAfter (double time) const noexcept
{
    const auto& list = notes();
    return (int) (std::partition_point (list.begin(), list.end(), [time] (const Note& n) { return n.end <= time; }) - list.begin());
}

int NoteArea::indexOf (std::uint32_t id) const noexcept
{
    if (id != 0)
        for (size_t i = 0; i < notes().size(); ++i)
            if (notes()[i].id == id)
                return (int) i;
    return -1;
}

std::uint32_t NoteArea::noteAt (Range<double> time) const noexcept
{
    std::uint32_t best = 0;
    double most = 0.0;
    for (auto i = firstEndingAfter (time.getStart()); i < (int) notes().size() && notes()[(size_t) i].start < time.getEnd(); ++i)
        if (const auto shared = time.getIntersectionWith ({ notes()[(size_t) i].start, notes()[(size_t) i].end }).getLength(); shared > most)
        {
            most = shared;
            best = notes()[(size_t) i].id;
        }
    return best;
}

NoteArea::Hit NoteArea::hitAt (Point<float> at) const
{
    if (at.x < pitchLabelWidth)
        return { Part::names, -1 };
    if (at.y < rulerHeight)
        return {};

    // Narrow notes and shared borders: a few pixels of tolerance, the closest note wins
    Hit best;
    auto closest = 4.0f;
    const auto& list = notes();
    for (auto i = firstEndingAfter (timeFor (at.x - 4.0f)); i < (int) list.size() && xFor (list[(size_t) i].start) <= at.x + 4.0f; ++i)
    {
        const auto block = blockOf (i);
        if (std::abs (at.y - block.getCentreY()) > jmax (7.0f, block.getHeight() * 0.5f + 1.0f))
            continue;
        const auto distance = jmax (block.getX() - at.x, at.x - block.getRight() - 1.0f, 0.0f);
        if (distance >= closest)
            continue;
        closest = distance;
        const auto zone = jmin (6.0f, block.getWidth() * 0.25f);
        best = { block.getWidth() < 12.0f ? Part::body : at.x < block.getX() + zone ? Part::startEdge : at.x > block.getRight() - zone ? Part::endEdge : Part::body, i };
    }
    return best;
}

float NoteArea::nearestAllowed (float pitch) const noexcept
{
    const auto centre = roundToInt (pitch);
    auto best = (float) centre;
    auto distance = 100.0f;
    for (int m = centre - 6; m <= centre + 6; ++m)
        if (const auto d = std::abs ((float) m - pitch); d < distance && (mask >> ((m % 12 + 12) % 12) & 1) != 0)
        {
            distance = d;
            best = (float) m;
        }
    return best;
}

float NoteArea::nextAllowed (float pitch, int direction) const noexcept
{
    auto m = direction > 0 ? (int) std::floor (pitch + sameCents) + 1 : (int) std::ceil (pitch - sameCents) - 1;
    for (int i = 0; i < 12 && mask != 0 && (mask >> ((m % 12 + 12) % 12) & 1) == 0; ++i)
        m += direction;
    return (float) m;
}

Range<double> NoteArea::content() const
{
    Range<double> all;
    if (const auto e = processor.sungTake().extent(); ! e.empty())
        all = { e.start, e.end };
    if (! notes().empty())
    {
        const Range<double> ofNotes (notes().front().start, notes().back().end);
        all = all.isEmpty() ? ofNotes : all.getUnionWith (ofNotes);
    }
    return all;
}

//======================================================================================================
// What the owner tells us

void NoteArea::sync()
{
    const auto& list = notes();
    automatic.resize (list.size());
    for (size_t i = 0; i < list.size(); ++i)
        if (auto& a = automatic[i]; a.id != list[i].id || ! exactlyEqual (a.sung, list[i].sung))
            a = { list[i].id, list[i].sung, processor.scaleNote (list[i].sung) };

    // Recording over notes cuts them anew and numbers them anew: the selection and the mouse go on with whatever is in their place
    if (! selected.empty() || pressedId != 0)
    {
        std::vector<std::uint32_t> all, now;
        for (const auto& n : list)
            all.push_back (n.id);
        std::sort (all.begin(), all.end());
        const auto renewed = [&] (std::uint32_t id)
        {
            const auto known = std::lower_bound (places.begin(), places.end(), id, [] (const Place& p, std::uint32_t x) { return p.id < x; });
            return std::binary_search (all.begin(), all.end(), id) ? id
                 : known != places.end() && known->id == id ? noteAt (known->time) : 0;
        };
        const auto renew = [&] (std::vector<std::uint32_t>& ids)
        {
            now.clear();
            for (const auto id : ids)
                if (const auto id2 = renewed (id); id2 != 0)
                    now.push_back (id2);
            std::sort (now.begin(), now.end());
            now.erase (std::unique (now.begin(), now.end()), now.end());
            ids = now;
        };
        lead = renewed (lead);
        renew (selected);
        if (drag == Drag::frame)
            renew (selectedBefore);
        if (! isSelected (lead))
            lead = selected.empty() ? 0 : selected.front();
        if (! previewing)                                // the processor holds the list during a drag: then it is really gone
            pressedId = renewed (pressedId);
    }
    rememberPlaces();
    if (previewing && drag != Drag::none && indexOf (pressedId) < 0)
    {
        endPreview ("Move note", true);
        drag = Drag::none;
    }

    if (! everShown && ! content().isEmpty())
    {
        everShown = true;
        if (! processor.hostPlaying())
        {
            const auto all = content();
            if (all.getLength() <= 14.0)
                zoomToFit();
            else
            {
                wantedLength = 10.0;
                const auto position = processor.hostSeconds();
                wantedStart = (all.contains (position) ? position : all.getStart()) - 0.6;
            }
            start = wantedStart;
            length = wantedLength;
        }
    }
    pitchMoving = true;
    updateSummary();
    repaint();
    changed();
}

void NoteArea::setScale (uint16_t newMask, int newRoot)
{
    if (mask == newMask && root == newRoot)
        return;
    mask = newMask;
    root = newRoot;
    automatic.clear();
    sync();
}

void NoteArea::refreshSettings()
{
    Knobs k;
    k.retuneMs = processor.parameter (id::retune);
    k.transitionMs = processor.parameter (id::transition);
    k.amount = processor.parameter (id::amount) * 0.01f;
    k.natural = processor.parameter (id::natVibrato) * 0.01f;
    k.tuning = 12.0f * std::log2 (440.0f / jmax (1.0f, processor.parameter (id::concertA)));
    k.bypassed = processor.parameter (id::bypass) >= 0.5f;
    k.on = processor.notesOn();

    const auto tie = [] (const Knobs& x) { return std::tie (x.retuneMs, x.transitionMs, x.amount, x.natural, x.tuning, x.bypassed, x.on); };
    if (tie (k) != tie (knobs))
    {
        if (! exactlyEqual (k.tuning, knobs.tuning))
            automatic.clear();
        knobs = k;
        sync();
    }
    if (const auto now = notes().empty() ? emptyWords().title : hint(); now != shownHint)
    {
        shownHint = now;
        pitchMoving = true;
        repaint();
    }
}

void NoteArea::frame (double now)
{
    const auto dt = jlimit (0.0, 0.1, now - lastFrame);
    lastFrame = now;

    // The host reports its place once per block. In between the line runs on at normal speed and is steered gently.
    const auto host = processor.hostSeconds();
    const auto playing = processor.hostPlaying() && host >= 0.0;
    if (! playing || ! wasPlaying || shownPosition < 0.0)
        shownPosition = host;
    else
    {
        shownPosition += dt;
        const auto error = host - shownPosition;
        shownPosition = std::abs (error) > 0.3 ? host : shownPosition + error * jmin (1.0, dt * 4.0);
    }
    const auto recording = playing && processor.noteRecording();
    if (recording && ! wasRecording)
        setFollowing (true);
    if (playing != wasPlaying || recording != wasRecording)
        repaint();
    wasPlaying = playing;
    wasRecording = recording;

    // Keep up with the song: a moving strip while recording, page by page while listening
    auto moved = false;
    if (following && playing && drag == Drag::none && ! nudging)
    {
        if (recording)
        {
            const auto target = shownPosition - 0.8 * length;
            if (shownPosition < start || target > start)
            {
                start = std::abs (target - start) > 2.0 * length ? target : start + (target - start) * (1.0 - std::exp (-dt * 12.0));
                wantedStart = start;
                moved = true;
            }
        }
        else if (shownPosition < wantedStart || shownPosition > wantedStart + 0.92 * wantedLength)
            showTime (shownPosition - 0.08 * wantedLength, true);
    }
    if (viewMoving)
    {
        const auto step = 1.0 - std::exp (-dt * 14.0);
        start += (wantedStart - start) * step;
        length += (wantedLength - length) * step;
        const auto close = length / jmax (1.0, (double) getWidth()) * 0.25;
        if (std::abs (wantedStart - start) < close && std::abs (wantedLength - length) < close)
        {
            start = wantedStart;
            length = wantedLength;
            viewMoving = false;
        }
        moved = true;
    }
    autoScroll (dt);

    if (pitchFollows && (moved || pitchMoving) && drag == Drag::none && ! nudging)
        followSinging (dt);

    if (moved)
    {
        repaint();
        changed();
    }
    if (std::abs (shownPosition - drawnPosition) > length / jmax (1.0, (double) getWidth()) * 0.2 || (shownPosition < 0.0) != (drawnPosition < 0.0))
    {
        repaintPlayLine (drawnPosition);
        drawnPosition = shownPosition;
        repaintPlayLine (drawnPosition);
    }
}

void NoteArea::repaintPlayLine (double position)
{
    if (position >= 0.0)
        if (const auto x = xFor (position); x > pitchLabelWidth - 6.0f && x < (float) getWidth() + 6.0f)
            repaint (Rectangle<float> (x - 6.0f, 0.0f, 12.0f, (float) getHeight()).getSmallestIntegerContainer());
}

//======================================================================================================
// The view

double NoteArea::limitStart (double wanted) const
{
    auto all = content();
    if (shownPosition >= 0.0)
        all = all.isEmpty() ? Range<double> (shownPosition, shownPosition + 1.0) : all.getUnionWith (shownPosition);
    const auto lowest = jmin (0.0, all.getStart()) - 0.05 * wantedLength;
    return jlimit (lowest, jmax (lowest, all.getEnd() - 0.25 * wantedLength), wanted);
}

void NoteArea::showTime (double newStart, bool animated)
{
    if (! viewMoving)
        wantedLength = length;
    wantedStart = limitStart (newStart);
    viewMoving = animated;
    if (! animated)
    {
        start = wantedStart;
        length = wantedLength;
        pitchMoving = true;
        repaint();
        changed();
    }
}

void NoteArea::zoom (double factor, double fixedTime, bool animated)
{
    const auto from = viewMoving ? wantedLength : length, begin = viewMoving ? wantedStart : start;
    const auto newLength = jlimit (shortestView, longestView, from / factor);
    const auto place = (fixedTime - begin) / from;
    wantedLength = newLength;
    wantedStart = limitStart (fixedTime - place * newLength);
    viewMoving = animated;
    if (! animated)
    {
        start = wantedStart;
        length = wantedLength;
        pitchMoving = true;
        repaint();
        changed();
    }
}

void NoteArea::zoomStep (bool closer)
{
    auto centre = start + 0.5 * length;
    if (const auto i = indexOf (lead); i >= 0 && notes()[(size_t) i].end > start && notes()[(size_t) i].start < start + length)
        centre = 0.5 * (notes()[(size_t) i].start + notes()[(size_t) i].end);
    else if (shownPosition > start && shownPosition < start + length)
        centre = shownPosition;
    zoom (closer ? 1.8 : 1.0 / 1.8, centre, true);
}

void NoteArea::zoomToFit()
{
    pitchFollows = pitchMoving = true;
    const auto all = content();
    if (all.isEmpty())
        return;
    wantedLength = jlimit (4.0, longestView, all.getLength() * 1.04);
    wantedStart = all.getStart() - 0.5 * (wantedLength - all.getLength());
    viewMoving = true;
}

void NoteArea::setFollowing (bool shouldFollow)
{
    if (following == shouldFollow)
        return;
    following = shouldFollow;
    changed();
}

void NoteArea::userMovedView()
{
    if (wasPlaying)
        setFollowing (false);
}

void NoteArea::scrollPitch (float semitones)
{
    const auto step = jlimit (lowestPitch - bottom, highestPitch - top, semitones);
    if (exactlyEqual (step, 0.0f))
        return;
    top += step;
    bottom += step;
    pitchFollows = pitchMoving = false;
    repaint();
}

void NoteArea::followSinging (double dt)
{
    auto low = 1000.0f, high = -1000.0f;
    const auto include = [&] (float pitch) { low = jmin (low, pitch); high = jmax (high, pitch); };
    const auto& list = notes();
    for (auto i = firstEndingAfter (start); i < (int) list.size() && list[(size_t) i].start < start + length; ++i)
    {
        include (pitchOf (i));
        include (list[(size_t) i].sung + knobs.tuning);
    }
    if (wasRecording)
        for (auto t = shownPosition - 1.0; t < shownPosition; t += 0.05)
            if (const auto f = processor.sungTake().at (t); f.midi >= 0.0f)
                include (f.midi + knobs.tuning);

    pitchMoving = false;
    if (high < low)
        return;

    // As in the live graph: a still background is easier to read, so it moves only when it has to
    low -= shownHint.isEmpty() ? 2.0f : 3.2f;             // the hint lies over the lowest lanes
    high += 2.5f;
    const auto wantedSpan = jlimit (leastSpan, widestSpan, high - low), span = top - bottom;
    if (((low >= bottom - 0.01f && high <= top + 0.01f) || high - low > widestSpan) && span <= wantedSpan * 1.35f && span >= wantedSpan - 0.05f)
        return;
    const auto centre = 0.5f * (low + high);
    const auto wantedTop = centre + wantedSpan * 0.5f, wantedBottom = centre - wantedSpan * 0.5f;
    const auto step = everShown ? (float) (1.0 - std::exp (-dt * 7.0)) : 1.0f;
    top += (wantedTop - top) * step;
    bottom += (wantedBottom - bottom) * step;
    pitchMoving = std::abs (wantedTop - top) + std::abs (wantedBottom - bottom) > 0.02f;
    if (! pitchMoving)
    {
        top = wantedTop;
        bottom = wantedBottom;
    }
    repaint();
}

void NoteArea::autoScroll (double dt)
{
    if (drag != Drag::notes && drag != Drag::edge && drag != Drag::frame)
        return;
    const auto area = pitchBounds();
    const auto speed = [] (float beyond) { return jlimit (0.0f, 1.0f, beyond / 40.0f); };

    if (drag != Drag::edge)
        if (const auto up = speed (area.getY() + 4.0f - lastAt.y) - speed (lastAt.y - area.getBottom() + 4.0f); std::abs (up) > 0.0f)
        {
            const auto step = jlimit (lowestPitch - bottom, highestPitch - top, up * 14.0f * (float) dt);
            top += step;
            bottom += step;
            pitchFollows = false;
            if (drag == Drag::notes && ! lastMods.isShiftDown())
                rawMove += step;
            repaint();
        }
    if (drag != Drag::notes)
        if (const auto right = speed (lastAt.x - area.getRight() + 4.0f) - speed (area.getX() + 4.0f - lastAt.x); std::abs (right) > 0.0f)
            showTime (start + (double) right * length * 0.8 * dt, false);

    if (drag == Drag::notes)        dragNotes (lastAt, lastMods.isShiftDown());
    else if (drag == Drag::edge)    dragEdge (lastAt.x);
    else                            dragFrame (lastAt, addToSelection);
}

void NoteArea::resized()              { repaint(); }

//======================================================================================================
// Selection

bool NoteArea::isSelected (std::uint32_t id) const noexcept   { return std::binary_search (selected.begin(), selected.end(), id); }

void NoteArea::rememberPlaces()
{
    places.clear();
    if (! selected.empty() || pressedId != 0)
    {
        for (const auto& n : notes())
            if (n.id == pressedId || isSelected (n.id))
                places.push_back ({ n.id, { n.start, n.end } });
        std::sort (places.begin(), places.end(), [] (const Place& a, const Place& b) { return a.id < b.id; });
    }
}

void NoteArea::select (std::vector<std::uint32_t> ids, std::uint32_t newLead)
{
    std::sort (ids.begin(), ids.end());
    if (ids == selected && lead == newLead)
        return;
    selected = std::move (ids);
    lead = newLead;
    rememberPlaces();
    updateSummary();
    repaint();
    changed();
}

void NoteArea::toggle (std::uint32_t id)
{
    auto ids = selected;
    if (const auto found = std::lower_bound (ids.begin(), ids.end(), id); found != ids.end() && *found == id)
    {
        ids.erase (found);
        select (ids, lead != id ? lead : ids.empty() ? 0 : ids.front());
    }
    else
    {
        ids.push_back (id);
        select (std::move (ids), id);
    }
}

void NoteArea::selectNone()   { select ({}, 0); }

void NoteArea::selectAll()
{
    if (notes().empty())
        return;
    std::vector<std::uint32_t> ids;
    for (const auto& n : notes())
        ids.push_back (n.id);
    select (ids, isSelected (lead) ? lead : ids.front());
}

void NoteArea::updateSummary()
{
    summary = {};
    const auto first = indexOf (lead);
    if (selected.empty() || first < 0)
        return;
    const auto& list = notes();
    const auto& n = list[(size_t) first];
    summary.pitch = pitchOf (first);
    summary.mode = n.mode;
    summary.retuneMs = n.retuneMs;
    summary.vibrato = n.vibrato;
    for (size_t i = 0; i < list.size(); ++i)
    {
        const auto& other = list[i];
        if (! isSelected (other.id))
            continue;
        ++summary.count;
        summary.allAutomatic = summary.allAutomatic && ! isEdited (other);
        summary.allAsSung = summary.allAsSung && other.mode == NoteMode::asSung;
        summary.allOnNotes = summary.allOnNotes && other.mode == NoteMode::fixed && std::abs (other.target - nearestAllowed (other.target)) < sameCents;
        summary.sameRetune = summary.sameRetune && approximatelyEqual (other.retuneMs, n.retuneMs);
        summary.sameVibrato = summary.sameVibrato && approximatelyEqual (other.vibrato, n.vibrato);
        if (i + 1 < list.size() && (selected.size() == 1 || isSelected (list[i + 1].id)) && list[i + 1].start - other.end < joinable)
            summary.canJoin = true;
    }
}

String NoteArea::describe (int index) const
{
    const auto& n = notes()[(size_t) index];
    const auto minutes = (int) (n.start / 60.0);
    return pitchText (pitchOf (index)) + (n.mode == NoteMode::asSung ? ", as sung" : isEdited (n) ? ", changed by hand" : ", automatic")
         + ", at " + (minutes > 0 ? String (minutes) + (minutes == 1 ? " minute " : " minutes ") : String()) + String (n.start - 60.0 * minutes, 1) + " seconds, "
         + String (n.end - n.start, 1) + " seconds long, note " + String (index + 1) + " of " + String ((int) notes().size());
}

void NoteArea::announce (const String& words)
{
    if (auto* handler = getAccessibilityHandler())
    {
        handler->notifyAccessibilityEvent (AccessibilityEvent::valueChanged);
        if (hasKeyboardFocus (false))
            AccessibilityHandler::postAnnouncement (words, AccessibilityHandler::AnnouncementPriority::medium);
    }
}

void NoteArea::moveFocusTo (int index, bool extend)
{
    if (notes().empty())
        return;
    finishEdits();
    index = jlimit (0, (int) notes().size() - 1, index);
    const auto id = notes()[(size_t) index].id;
    auto ids = extend ? selected : std::vector<std::uint32_t>();
    if (! extend || ! isSelected (id))
        ids.push_back (id);
    select (std::move (ids), id);
    reveal (index);
    announce (describe (index));
}

void NoteArea::reveal (int index)
{
    const auto& n = notes()[(size_t) index];
    const auto begin = viewMoving ? wantedStart : start, shown = viewMoving ? wantedLength : length;
    if (n.start < begin + 0.02 * shown || jmin (n.end, n.start + 0.5 * shown) > begin + 0.98 * shown)
    {
        userMovedView();
        showTime (0.5 * (n.start + n.end) - 0.5 * shown, true);
    }
    if (const auto p = pitchOf (index); p > top - 1.0f || p < bottom + 1.0f)
    {
        const auto follows = pitchFollows;
        scrollPitch (p > top - 1.0f ? p - top + 2.0f : p - bottom - 2.0f);
        pitchFollows = follows;
    }
}

//======================================================================================================
// Edits

void NoteArea::edited()
{
    everDragged = true;
    // Whoever moves notes wants to hear them next, not to record again
    if (processor.noteRecording() && ! processor.hostPlaying())
        processor.setNoteRecording (false);
}

void NoteArea::edit (const String& name, const std::function<bool (Note&)>& change)
{
    finishEdits();
    if (selected.empty())
        return;
    const auto done = processor.editNotes (name, [&] (NoteList& list, std::uint32_t&)
    {
        auto any = false;
        for (auto& n : list)
            if (isSelected (n.id))
                any = change (n) || any;
        return any;
    });
    if (done)
    {
        edited();
        sync();
        if (const auto i = indexOf (lead); i >= 0)
            announce (describe (i));
    }
}

void NoteArea::toNearestNote()
{
    finishEdits();
    std::vector<std::pair<std::uint32_t, float>> targets;                  // before the list changes
    for (size_t i = 0; i < notes().size(); ++i)
        if (isSelected (notes()[i].id))
            targets.emplace_back (notes()[i].id, nearestAllowed (pitchOf ((int) i)));
    auto next = targets.begin();
    edit (selected.size() == 1 ? "Move to nearest note" : "Move to nearest notes", [&] (Note& n)
    {
        while (next != targets.end() && next->first != n.id)
            ++next;
        if (next == targets.end() || (n.mode == NoteMode::fixed && std::abs (n.target - next->second) < 0.0001f))
            return false;
        n.mode = NoteMode::fixed;
        n.target = next->second;
        return true;
    });
}

void NoteArea::asSung()
{
    edit (selected.size() == 1 ? "Note as sung" : "Notes as sung", [] (Note& n) { return std::exchange (n.mode, NoteMode::asSung) != NoteMode::asSung; });
}

void NoteArea::backToAutomatic()
{
    edit (selected.size() == 1 ? "Note back to automatic" : "Notes back to automatic", [] (Note& n)
    {
        if (! isEdited (n))
            return false;
        n.mode = NoteMode::automatic;
        n.target = 0.0f;
        n.retuneMs = -1.0f;
        n.vibrato = 0.0f;
        return true;
    });
}

void NoteArea::setSplitting (bool shouldSplit)
{
    if (splitting == shouldSplit)
        return;
    finishEdits();
    splitting = shouldSplit;
    cutTime = -1.0;
    setMouseCursor (splitting ? MouseCursor::CrosshairCursor : MouseCursor::NormalCursor);
    if (splitting)
        announce (hint());
    repaint();
    changed();
}

void NoteArea::splitAt (std::uint32_t id, double time)
{
    finishEdits();
    std::uint32_t right = 0;
    const auto done = processor.editNotes ("Split note", [&] (NoteList& list, std::uint32_t& nextId)
    {
        if (! splitNote (list, id, time, processor.sungTake(), nextId))
            return false;
        for (size_t i = 0; i + 1 < list.size(); ++i)
            if (list[i].id == id)
                right = list[i + 1].id;
        return true;
    });
    if (done)
    {
        edited();
        sync();
        select ({ right }, right);
        announce ("Split. " + describe (indexOf (right)));
    }
}

void NoteArea::joinSelected()
{
    finishEdits();
    if (! summary.canJoin)
        return;
    const auto one = selected.size() == 1;
    const auto done = processor.editNotes ("Join notes", [&] (NoteList& list, std::uint32_t&)
    {
        auto any = false;
        for (size_t i = 0; i + 1 < list.size();)
        {
            const auto wanted = isSelected (list[i].id) && (one || isSelected (list[i + 1].id)) && list[i + 1].start - list[i].end < joinable;
            if (wanted && joinNotes (list, list[i].id, list[i + 1].id, processor.sungTake()))
            {
                any = true;
                if (one)
                    break;
            }
            else
                ++i;
        }
        return any;
    });
    if (done)
    {
        edited();
        sync();
        if (const auto i = indexOf (lead); i >= 0)
            announce ("Joined. " + describe (i));
    }
}

void NoteArea::beginPreview()
{
    base = notes();
    basePitch.resize (base.size());
    for (size_t i = 0; i < base.size(); ++i)
        basePitch[i] = pitchOf ((int) i);
    rawMove = shownMove = 0.0f;
    snapsAgainFrom = -1.0f;
    processor.beginNoteDrag();
    previewing = true;
}

void NoteArea::endPreview (const String& name, bool keep)
{
    if (! std::exchange (previewing, false))
        return;
    stopTimer();
    nudging = false;
    processor.endNoteDrag (name, keep);
    if (keep)
        edited();
    base.clear();
    basePitch.clear();
    pitchMoving = true;
    sync();
}

void NoteArea::finishEdits()
{
    if (nudging)
        endPreview (selected.size() == 1 ? "Move note" : "Move notes", true);
    else if (drag == Drag::notes || drag == Drag::edge)
    {
        endPreview (drag == Drag::edge ? "Move border" : selected.size() == 1 ? "Move note" : "Move notes", true);
        drag = Drag::none;
    }
    else if (previewing)
        endPreview ("Change notes", true);
}

void NoteArea::cancelEdits()
{
    if (drag == Drag::frame)
        select (selectedBefore, lead);
    drag = Drag::none;
    frameArea = {};
    endPreview ({}, false);
    repaint();
}

void NoteArea::previewPitch (float difference)
{
    shownMove = difference;
    auto list = notes();
    size_t b = 0;
    for (auto& n : list)
    {
        if (! isSelected (n.id))
            continue;
        while (b < base.size() && base[b].id != n.id)
            ++b;
        if (b == base.size())
            break;
        const auto still = std::abs (difference) < 0.0005f;           // back where it was: not an edit
        n.mode = still ? base[b].mode : NoteMode::fixed;
        n.target = still ? base[b].target : jlimit (0.0f, 127.0f, basePitch[b] + difference);
    }
    processor.previewNotes (list);
    sync();
}

void NoteArea::dragNotes (Point<float> at, bool fine)
{
    const auto held = std::find_if (base.begin(), base.end(), [this] (const Note& n) { return n.id == pressedId; });
    if (held == base.end())
        return;
    const auto from = basePitch[(size_t) (held - base.begin())];

    // Step by step, so that pressing or releasing Shift in the middle never makes the note jump
    if (fine != lastMods.isShiftDown())
    {
        rawMove = shownMove;
        snapsAgainFrom = fine ? -1.0f : lastAt.y;
    }
    // Whoever lets go of Shift just before the mouse button wants to keep the cents: it snaps again only after a clear move
    if (! fine && snapsAgainFrom >= 0.0f && std::abs (at.y - snapsAgainFrom) < 7.0f)
        return;
    snapsAgainFrom = -1.0f;
    rawMove += (lastAt.y - at.y) * (fine ? fineStep : 1.0f / laneHeight());

    auto move = rawMove;
    if (fine)
        move = (float) roundToInt (100.0f * (from + rawMove)) * 0.01f - from;
    else if (const auto target = nearestAllowed (from + rawMove); ! exactlyEqual (target, nearestAllowed (from)) || std::abs (rawMove) > 0.5f)
        move = target - from;
    else
        move = 0.0f;
    if (! approximatelyEqual (move, shownMove))
        previewPitch (move);
}

void NoteArea::dragEdge (float x)
{
    auto list = base;
    moveBoundary (list, pressedId, pressed.part == Part::startEdge, timeFor (x), processor.sungTake());
    processor.previewNotes (list);
    sync();
}

void NoteArea::dragFrame (Point<float> at, bool add)
{
    at = { jmax (pitchLabelWidth, at.x), jlimit (rulerHeight, (float) getHeight(), at.y) };
    frameArea = Rectangle<float> (Point<float> (jlimit (pitchLabelWidth, (float) getWidth(), xFor (frameTime)), jlimit (rulerHeight, (float) getHeight(), yFor (framePitch))), at);
    const auto from = jmin (frameTime, timeFor (at.x)), to = jmax (frameTime, timeFor (at.x));
    const auto low = jmin (framePitch, midiFor (at.y)) - 0.5f, high = jmax (framePitch, midiFor (at.y)) + 0.5f;

    auto ids = add ? selectedBefore : std::vector<std::uint32_t>();
    const auto& list = notes();
    std::uint32_t first = 0;
    for (auto i = firstEndingAfter (from); i < (int) list.size() && list[(size_t) i].start < to; ++i)
        if (const auto p = pitchOf (i); p > low && p < high)
        {
            const auto id = list[(size_t) i].id;
            if (first == 0)
                first = id;
            if (! add || ! std::binary_search (selectedBefore.begin(), selectedBefore.end(), id))
                ids.push_back (id);
        }
    select (std::move (ids), first != 0 ? first : add ? lead : 0);
    repaint();
}

void NoteArea::nudge (int direction, bool fine)
{
    const auto index = indexOf (lead);
    if (index < 0)
        return;
    if (! nudging)
    {
        finishEdits();
        beginPreview();
        nudging = true;
    }
    const auto from = basePitch[(size_t) (std::find_if (base.begin(), base.end(), [this] (const Note& n) { return n.id == lead; }) - base.begin())];
    const auto now = from + shownMove;
    previewPitch ((fine ? (float) roundToInt (100.0f * now + 10.0f * (float) direction) * 0.01f : nextAllowed (now, direction)) - from);
    startTimer (600);                                    // a series of key presses is one undo step
    reveal (index);
    announce (pitchText (pitchOf (index)));
}

void NoteArea::beginSetting()
{
    finishEdits();
    if (! selected.empty())
        beginPreview();
}

void NoteArea::setRetune (float ms)
{
    if (! previewing)
        return;
    auto list = notes();
    for (auto& n : list)
        if (isSelected (n.id) && n.mode != NoteMode::asSung)
            n.retuneMs = ms < 0.0f ? -1.0f : jmin (400.0f, ms);
    processor.previewNotes (list);
    sync();
}

void NoteArea::setVibrato (float amount)
{
    if (! previewing)
        return;
    auto list = notes();
    for (auto& n : list)
        if (isSelected (n.id) && n.mode != NoteMode::asSung)
            n.vibrato = jlimit (-1.0f, 1.0f, amount);
    processor.previewNotes (list);
    sync();
}

void NoteArea::endSetting (const String& name)   { endPreview (name, true); }

//======================================================================================================
// Mouse and keyboard

void NoteArea::updateCursor (Hit hit, bool)
{
    const auto id = hit.index >= 0 ? notes()[(size_t) hit.index].id : 0;
    if (id != hovered)
    {
        hovered = id;
        repaint();
    }
    if (splitting)
        return;
    setMouseCursor (hit.part == Part::startEdge || hit.part == Part::endEdge ? MouseCursor::LeftRightResizeCursor
                    : hit.part == Part::body || hit.part == Part::names ? MouseCursor::UpDownResizeCursor : MouseCursor::NormalCursor);
}

void NoteArea::mouseMove (const MouseEvent& e)
{
    const auto hit = hitAt (e.position);
    updateCursor (hit, e.mods.isShiftDown());
    if (splitting)
    {
        const auto cut = hit.index >= 0 ? timeFor (e.position.x) : -1.0;
        if (! exactlyEqual (cut, cutTime))
        {
            cutTime = cut;
            repaint();
        }
    }
}

void NoteArea::mouseExit (const MouseEvent&)
{
    if (hovered != 0 || cutTime >= 0.0)
        repaint();
    hovered = 0;
    cutTime = -1.0;
}

void NoteArea::mouseDown (const MouseEvent& e)
{
    finishEdits();
    pressed = hitAt (e.position);
    pressedId = pressed.index >= 0 ? notes()[(size_t) pressed.index].id : 0;
    pressedNothing = pressedId == 0;
    rememberPlaces();
    pressedAt = lastAt = e.position;
    lastMods = e.mods;
    drag = Drag::none;
    addToSelection = e.mods.isShiftDown() || commandDown (e.mods);
    collapseOnRelease = false;

    if (e.mods.isPopupMenu())
    {
        if (pressedId != 0 && ! isSelected (pressedId))
            select ({ pressedId }, pressedId);
        showMenu (pressed, e.position);
        return;
    }
    if (splitting && pressed.part != Part::names)
    {
        if (pressedId != 0)
        {
            const auto time = timeFor (e.position.x);
            setSplitting (false);
            splitAt (pressedId, time);
        }
        return;
    }

    drag = pressed.part == Part::names ? Drag::names : Drag::pressed;
    if (pressedId != 0 && ! addToSelection)
    {
        if (isSelected (pressedId))
        {
            collapseOnRelease = true;
            select (selected, pressedId);
        }
        else
            select ({ pressedId }, pressedId);
        announce (describe (pressed.index));
    }
    else if (pressedId == 0)
    {
        frameTime = timeFor (e.position.x);
        framePitch = midiFor (e.position.y);
        selectedBefore = selected;
    }
}

void NoteArea::mouseDrag (const MouseEvent& e)
{
    if (drag == Drag::names)
    {
        scrollPitch ((e.position.y - lastAt.y) / laneHeight());
        lastAt = e.position;
        return;
    }
    if (drag == Drag::pressed)
    {
        if (! pressedNothing && indexOf (pressedId) < 0)
        {
            drag = Drag::none;                           // the note is gone, for example after an undo
            return;
        }
        const auto moved = e.position - pressedAt;
        const auto onEdge = pressed.part == Part::startEdge || pressed.part == Part::endEdge;
        if (pressedId == 0)
        {
            if (jmax (std::abs (moved.x), std::abs (moved.y)) < dragStart)
                return;
            drag = Drag::frame;
        }
        else if (std::abs (onEdge ? moved.x : moved.y) < dragStart)
            return;
        else if (onEdge)
        {
            beginPreview();
            drag = Drag::edge;
        }
        else
        {
            if (! isSelected (pressedId))
                toggle (pressedId);
            select (selected, pressedId);
            beginPreview();
            drag = Drag::notes;
            setMouseCursor (MouseCursor::UpDownResizeCursor);
        }
    }
    if (drag == Drag::notes)        dragNotes (e.position, e.mods.isShiftDown());
    else if (drag == Drag::edge)    dragEdge (e.position.x);
    else if (drag == Drag::frame)   dragFrame (e.position, addToSelection);
    if (drag != Drag::none)
        repaint();                                       // the readout moves along
    lastAt = e.position;
    lastMods = e.mods;
}

void NoteArea::mouseUp (const MouseEvent& e)
{
    const auto was = drag;
    if (was == Drag::notes || was == Drag::edge)
        finishEdits();
    drag = Drag::none;
    frameArea = {};

    if (was == Drag::pressed)
    {
        if (pressedNothing)
        {
            if (! addToSelection)
                selectNone();
        }
        else if (indexOf (pressedId) >= 0)
        {
            if (addToSelection)
                toggle (pressedId);
            else if (collapseOnRelease)
                select ({ pressedId }, pressedId);
        }
    }
    if (was != Drag::none)
    {
        repaint();
        updateCursor (hitAt (e.position), false);
    }
}

void NoteArea::mouseDoubleClick (const MouseEvent&)
{
    drag = Drag::none;
    if (splitting || pressedId == 0 || indexOf (pressedId) < 0)
        return;
    select ({ pressedId }, pressedId);
    backToAutomatic();
}

void NoteArea::mouseWheelMove (const MouseEvent& e, const MouseWheelDetails& wheel)
{
    if (drag != Drag::none || (e.mods.isAnyMouseButtonDown()))
        return;

    if (commandDown (e.mods))
    {
        if (! wheel.isInertial && std::abs (wheel.deltaY) > 0.0f)
        {
            userMovedView();
            zoom (wheel.isSmooth ? std::exp (4.0 * (double) wheel.deltaY) : wheel.deltaY > 0.0f ? 1.25 : 0.8, timeFor (jmax (pitchLabelWidth, e.position.x)), false);
        }
        return;
    }

    // Precise deltas are pixels. A wheel with steps moves by at least a visible amount and never by more than part of the view.
    const auto pixels = [&] (float delta)
    {
        const auto p = delta * 512.0f;
        return wheel.isSmooth || exactlyEqual (p, 0.0f) ? p : std::copysign (jlimit (24.0f, 120.0f, std::abs (p)), p);
    };
    auto dx = pixels (wheel.deltaX), dy = pixels (wheel.deltaY);

    // Up and down is time for a wheel with steps, and pitch for a trackpad, over the names and with Alt.
    const auto overNames = e.position.x < pitchLabelWidth;
    if (! wheel.isSmooth && ! overNames && ! e.mods.isAltDown())
    {
        dx += dy;
        dy = 0.0f;
    }
    else if (wheel.isSmooth && ! overNames && std::abs (dx) > 1.5f * std::abs (dy))
        dy = 0.0f;                                       // a sideways swipe is never quite level
    if (std::abs (dy) > 0.0f)
        scrollPitch (dy / laneHeight());
    if (std::abs (dx) > 0.0f)
    {
        userMovedView();
        viewMoving = false;
        showTime (start - (double) dx / jmax (1.0, (double) getWidth() - (double) pitchLabelWidth) * length, false);
    }
}

void NoteArea::mouseMagnify (const MouseEvent& e, float scale)
{
    if (drag != Drag::none || ! (scale > 0.0f))
        return;
    userMovedView();
    zoom ((double) scale, timeFor (jmax (pitchLabelWidth, e.position.x)), false);
}

bool NoteArea::keyPressed (const KeyPress& key)
{
    const auto code = key.getKeyCode();
    const auto mods = key.getModifiers();
    const auto command = commandDown (mods), shift = mods.isShiftDown();

    if (code == KeyPress::escapeKey)
    {
        if (drag != Drag::none || previewing)   { cancelEdits(); return true; }
        if (splitting)                          { setSplitting (false); return true; }
        if (! selected.empty())                 { selectNone(); return true; }
        return false;
    }
    if (drag != Drag::none)                              // the hand is on a note
        return code != KeyPress::spaceKey;

    if (command && ! mods.isAltDown())
    {
        const auto letter = CharacterFunctions::toLowerCase ((juce_wchar) code);
        if (letter == 'a' && ! shift && ! notes().empty())
        {
            finishEdits();
            selectAll();
            return true;
        }
        // After a click on a note this means the note, not something in the song
        if (letter == 'z' || (letter == 'y' && ! shift))
        {
            finishEdits();
            auto& history = processor.undoManager;
            const auto forward = shift || letter == 'y';
            if (forward ? history.canRedo() : history.canUndo())
            {
                if (forward) history.redo();
                else         history.undo();
                sync();
                return true;
            }
        }
        return false;
    }
    if (mods.isAltDown())
        return false;

    if (splitting && code == KeyPress::returnKey && indexOf (lead) >= 0)
    {
        const auto n = notes()[(size_t) indexOf (lead)];
        setSplitting (false);
        splitAt (n.id, shownPosition > n.start + 0.03 && shownPosition < n.end - 0.03 ? shownPosition : 0.5 * (n.start + n.end));
        return true;
    }
    if (code == KeyPress::leftKey || code == KeyPress::rightKey)
    {
        if (notes().empty())
            return false;
        const auto current = indexOf (lead);
        moveFocusTo (current < 0 ? firstEndingAfter (start) : current + (code == KeyPress::rightKey ? 1 : -1), shift && current >= 0);
        return true;
    }
    if (code == KeyPress::homeKey || code == KeyPress::endKey)
    {
        if (notes().empty())
            return false;
        moveFocusTo (code == KeyPress::homeKey ? 0 : (int) notes().size() - 1, false);
        return true;
    }
    if (selected.empty())
        return false;                                    // the space bar and everything else belong to the host
    if (code == KeyPress::upKey || code == KeyPress::downKey)
    {
        nudge (code == KeyPress::upKey ? 1 : -1, shift);
        return true;
    }
    if (code == KeyPress::deleteKey || code == KeyPress::backspaceKey)
    {
        backToAutomatic();
        return true;
    }
    return false;
}

void NoteArea::focusGained (FocusChangeType)   { repaint(); }

void NoteArea::focusLost (FocusChangeType)
{
    if (nudging)
        finishEdits();
    repaint();
}

void NoteArea::showMenu (Hit hit, Point<float> at)
{
    PopupMenu menu;
    const SafePointer<NoteArea> safe (this);
    const auto add = [&] (const String& text, bool enabled, std::function<void (NoteArea&)> action)
    {
        menu.addItem (text, enabled, false, [safe, action] { if (safe != nullptr) action (*safe); });
    };
    if (hit.index >= 0)
    {
        const auto time = timeFor (at.x);
        const auto& n = notes()[(size_t) hit.index];
        add ("To nearest note", ! summary.allOnNotes, [] (NoteArea& a) { a.toNearestNote(); });
        add ("As sung", ! summary.allAsSung, [] (NoteArea& a) { a.asSung(); });
        add ("Back to automatic", ! summary.allAutomatic, [] (NoteArea& a) { a.backToAutomatic(); });
        menu.addSeparator();
        add ("Split here", time > n.start + 0.03 && time < n.end - 0.03, [time] (NoteArea& a) { a.splitAt (a.noteAt ({ time, time + 0.001 }), time); });
        add (selected.size() > 1 ? "Join selected notes" : "Join with next note", summary.canJoin, [] (NoteArea& a) { a.joinSelected(); });
        menu.addSeparator();
    }
    add ("Select all notes", ! notes().empty(), [] (NoteArea& a) { a.selectAll(); });
    add ("Show the whole recording", ! content().isEmpty(), [] (NoteArea& a) { a.userMovedView(); a.zoomToFit(); });
    menu.setLookAndFeel (&getLookAndFeel());
    menu.showMenuAsync (menuOptions (*this).withTargetScreenArea (localAreaToGlobal (Rectangle<int> (1, 1).withPosition (at.toInt()))));
}

String NoteArea::getTooltip()
{
    // Help for the first steps. Later it would only lie over the notes.
    if (drag != Drag::none || splitting || everDragged || notes().empty())
        return {};
    const auto hit = hitAt (getMouseXYRelative().toFloat());
    switch (hit.part)
    {
        case Part::body:      return "Drag up or down to change the note, with Shift in single cents. Double-click or the Delete key lets the plug-in choose again.";
        case Part::startEdge:
        case Part::endEdge:   return "Drag sideways to move where the note begins or ends.";
        case Part::names:     return "Drag or scroll here to see higher and lower notes.";
        case Part::nothing:   break;
    }
    return "Drag over several notes to select them.";
}

//======================================================================================================
// Drawing

void NoteArea::paint (Graphics& g)
{
    const auto& t = theme();
    const auto area = pitchBounds();
    const auto clip = g.getClipBounds().toFloat();
    g.fillAll (t.display);

    paintPitchLanes (g, getLocalBounds().toFloat().withTrimmedTop (rulerHeight), top, bottom, mask, root, laneFont, rulerHeight, true);

    // The lane a dragged note goes to
    if (drag == Drag::notes)
        if (const auto i = indexOf (pressedId); i >= 0)
        {
            const auto lane = area.withLeft (0.0f).withHeight (laneHeight()).withY (yFor ((float) roundToInt (pitchOf (i)) + 0.5f));
            g.setColour (t.displayText.withAlpha (0.10f));
            g.fillRect (lane.getIntersection (area.withLeft (0.0f)));
        }

    paintRuler (g, clip);

    {
        Graphics::ScopedSaveState state (g);
        g.reduceClipRegion (area.getSmallestIntegerContainer());
        const auto from = timeFor (jmax (area.getX(), clip.getX()) - 8.0f), to = timeFor (jmin (area.getRight(), clip.getRight()) + 8.0f);
        paintBlocks (g, from, to);
        paintCurves (g, from, to);
        paintMarks (g, from, to);

        if (drag == Drag::frame && ! frameArea.isEmpty())
        {
            g.setColour (t.displayText.withAlpha (0.12f));
            g.fillRect (frameArea);
            g.setColour (t.displayText);
            g.drawRect (frameArea, 1.0f);
        }
    }

    if (shownPosition >= 0.0)
        if (const auto x = xFor (shownPosition); x >= pitchLabelWidth && x <= (float) getWidth())
        {
            g.setColour (wasRecording ? t.accent : t.displayText);
            g.fillRect (Rectangle<float> (x - 0.75f, rulerHeight - 5.0f, 1.5f, (float) getHeight()));
            Path flag;
            flag.addTriangle (x - 5.0f, rulerHeight - 9.0f, x + 5.0f, rulerHeight - 9.0f, x, rulerHeight - 2.0f);
            g.fillPath (flag);
        }

    paintMessage (g);
    if (drag == Drag::notes || drag == Drag::edge)
        paintReadout (g);
    if (showsFocus (*this))
        drawFocus (g, getLocalBounds().toFloat(), 0.0f, true);
}

void NoteArea::paintRuler (Graphics& g, Rectangle<float> clip)
{
    const auto& t = theme();
    const auto perPixel = length / jmax (1.0, (double) getWidth() - (double) pitchLabelWidth);
    const auto step = tickStep (perPixel);
    const auto decimals = step < 0.1 ? 2 : step < 1.0 ? 1 : 0;
    g.setColour (t.display);
    g.fillRect (0.0f, 0.0f, (float) getWidth(), rulerHeight);
    g.setFont (laneFont.withPointHeight (11.0f));

    const auto last = (int64) std::floor (timeFor (jmin ((float) getWidth(), clip.getRight() + 2.0f)) / step);
    for (auto i = (int64) std::ceil (jmax (start, timeFor (clip.getX() - 60.0f)) / step); i <= last; ++i)
    {
        const auto x = xFor ((double) i * step);
        g.setColour (t.displayLine.withAlpha (0.55f));
        g.fillRect (Rectangle<float> (x, 3.0f, 1.0f, (float) getHeight() - 3.0f));
        g.setColour (t.displayMuted);
        if (x + 40.0f < (float) getWidth())
            g.drawText (clockText ((double) i * step, decimals), Rectangle<float> (x + 4.0f, 0.0f, 54.0f, rulerHeight), Justification::centredLeft, false);
    }
}

void NoteArea::paintBlocks (Graphics& g, double from, double to)
{
    const auto& t = theme();
    const auto& list = notes();
    const auto far = length / jmax (1.0, (double) getWidth() - (double) pitchLabelWidth) > SungTake::frameSeconds * (double) tooManyFrames;
    const auto calm = t.accent.withAlpha (knobs.bypassed ? 0.12f : t.targetAlpha + (far ? 0.25f : 0.10f));
    for (auto i = firstEndingAfter (from); i < (int) list.size() && list[(size_t) i].start < to; ++i)
    {
        const auto& n = list[(size_t) i];
        const auto block = blockOf (i);
        if (n.mode == NoteMode::asSung)
            g.setColour (t.sung.withAlpha (knobs.on ? 0.10f : 0.05f));
        else if (n.mode == NoteMode::fixed)
            g.setColour (knobs.on ? t.accent.withAlpha (knobs.bypassed ? 0.25f : t.targetAlpha + 0.38f) : t.displayMuted.withAlpha (0.12f));
        else
            g.setColour (calm);
        g.fillRect (block);
        if (n.id == hovered && drag == Drag::none)
        {
            g.setColour (t.displayText.withAlpha (0.10f));
            g.fillRect (block);
        }
    }
}

void NoteArea::paintMarks (Graphics& g, double from, double to)
{
    const auto& t = theme();
    const auto& list = notes();

    // Where the moved notes come from
    if (previewing && (drag == Drag::notes || nudging) && std::abs (shownMove) > 0.0005f)
    {
        g.setColour (t.displayMuted.withAlpha (0.6f));
        for (auto i = firstEndingAfter (from); i < (int) list.size() && list[(size_t) i].start < to; ++i)
            if (isSelected (list[(size_t) i].id))
                if (const auto b = std::find_if (base.begin(), base.end(), [&] (const Note& n) { return n.id == list[(size_t) i].id; }); b != base.end())
                    g.drawRect (blockOf (i).withCentre ({ blockOf (i).getCentreX(), yFor (basePitch[(size_t) (b - base.begin())]) }), 1.0f);
    }

    g.setFont (labelFont);
    for (auto i = firstEndingAfter (from); i < (int) list.size() && list[(size_t) i].start < to; ++i)
    {
        const auto& n = list[(size_t) i];
        const auto chosen = isSelected (n.id), byHand = isEdited (n);
        if (! chosen && ! byHand && n.id != hovered)
            continue;
        const auto block = blockOf (i);
        const auto strong = knobs.on ? 1.0f : 0.55f;

        if (n.mode == NoteMode::asSung && block.getWidth() > 6.0f)
        {
            // Broken line: left alone
            g.setColour (t.sung.withAlpha (strong));
            for (auto x = block.getX(); x < block.getRight(); x += 8.0f)
                if (x + 5.0f > g.getClipBounds().toFloat().getX())
                {
                    const auto w = jmin (5.0f, block.getRight() - x);
                    g.fillRect (x, block.getY(), w, 1.5f);
                    g.fillRect (x, block.getBottom() - 1.5f, w, 1.5f);
                    if (x > g.getClipBounds().toFloat().getRight())
                        break;
                }
            g.fillRect (block.withWidth (1.5f));
            g.fillRect (block.withLeft (block.getRight() - 1.5f));
        }
        else if (byHand)
        {
            g.setColour ((knobs.on ? t.accent.interpolatedWith (t.displayText, 0.12f) : t.displayMuted).withAlpha (strong));
            if (block.getWidth() > 4.0f)
                g.drawRect (block, 1.5f);
            else
                g.fillRect (block);
        }
        if (chosen)
        {
            g.setColour (t.displayText);
            g.drawRect (block.expanded (block.getWidth() > 6.0f ? 1.0f : 1.5f, 1.0f), 2.0f);
        }

        // Its name above it, where there is room
        if (n.id == pressedId && (drag == Drag::notes || drag == Drag::edge))
            continue;
        const auto pitch = pitchOf (i);
        const auto cents = roundToInt (100.0f * (pitch - (float) roundToInt (pitch)));
        const auto text = n.mode == NoteMode::asSung ? String ("as sung") : noteName (roundToInt (pitch), false) + (cents == 0 ? String() : (cents > 0 ? " +" : " -") + String (std::abs (cents)));
        const auto room = ((size_t) i + 1 < list.size() ? xFor (list[(size_t) i + 1].start) : (float) getWidth()) - block.getX() - 3.0f;
        if (const auto width = GlyphArrangement::getStringWidth (labelFont, text); width <= room)
        {
            const auto above = block.getY() - 15.0f > rulerHeight;
            const Rectangle<float> place (jmax (block.getX(), pitchLabelWidth + 2.0f), above ? block.getY() - 15.0f : block.getBottom() + 2.0f, width + 2.0f, 13.0f);
            g.setColour (t.display.withAlpha (0.55f));
            g.fillRect (place.expanded (1.0f, 0.0f));
            g.setColour (t.displayText.withAlpha (strong));
            g.drawText (text, place, Justification::centredLeft, false);
        }
    }

    if (splitting && cutTime >= 0.0)
    {
        const auto i = firstEndingAfter (cutTime);
        if (i < (int) list.size() && list[(size_t) i].start < cutTime)
        {
            const auto block = blockOf (i);
            g.setColour (t.displayText);
            g.fillRect (Rectangle<float> (xFor (cutTime) - 1.0f, block.getY() - 5.0f, 2.0f, block.getHeight() + 10.0f));
        }
    }
}

//======================================================================================================
void NoteArea::addPhrase (bool singleFrames)
{
    if (columns.empty())
        return;
    if (columns.size() == 1)
    {
        columns.push_back (columns.front());
        columns.back().x += 1.2f;
    }

    // One polygon: along the upper side, back along the lower side
    const auto add = [&] (Path& shape, size_t first, size_t end, float Column::* low, float Column::* high, auto halfWidth)
    {
        if (end - first < 2)
            return;
        upper.clear();
        lower.clear();
        for (auto i = first; i < end; ++i)
        {
            const auto& c = columns[i];
            const auto w = halfWidth (c);
            Point<float> offset (0.0f, w);
            if (singleFrames)
            {
                const auto& a = columns[i > first ? i - 1 : i];
                const auto& b = columns[i + 1 < end ? i + 1 : i];
                const Point<float> d (b.x - a.x, yFor (b.*low) - yFor (a.*low));
                offset = Point<float> (-d.y, d.x) * (w / jmax (0.001f, d.getDistanceFromOrigin()));
            }
            upper.push_back (Point<float> (c.x, yFor (c.*high)) - offset);
            lower.push_back (Point<float> (c.x, yFor (c.*low)) + offset);
        }
        shape.startNewSubPath (upper.front());
        for (size_t i = 1; i < upper.size(); ++i)
            shape.lineTo (upper[i]);
        for (auto i = lower.size(); i-- > 0;)
            shape.lineTo (lower[i]);
        shape.closeSubPath();
    };

    add (sungShape, 0, columns.size(), &Column::sungLow, &Column::sungHigh, [] (const Column& c) { return 0.7f + 1.5f * std::sqrt (jlimit (0.0f, 1.0f, c.level)); });
    for (size_t i = 0; i < columns.size();)
    {
        auto end = i;
        while (end < columns.size() && columns[end].tuned)
            ++end;
        add (tunedShape, i, end, &Column::tunedLow, &Column::tunedHigh, [] (const Column&) { return 1.1f; });
        i = jmax (end, i + 1);
    }
    columns.clear();
}

void NoteArea::paintCurves (Graphics& g, double from, double to)
{
    constexpr auto frame = SungTake::frameSeconds;
    const auto& list = notes();
    const auto count = (int) list.size();

    // Several frames per pixel become one column from the lowest to the highest. The columns sit on fixed places in the song, so that nothing
    // shimmers while the view moves.
    const auto perPixel = length / jmax (1.0, (double) getWidth() - (double) pitchLabelWidth);
    const auto perColumn = jmax ((int64) 1, (int64) std::ceil (perPixel / frame));
    if (perColumn > tooManyFrames)
        return;                                          // notes narrower than the line is wide: the blocks say it all
    from = (std::floor (from / (frame * (double) perColumn)) - 1.0) * frame * (double) perColumn - 0.5 * frame;
    to += frame * (double) perColumn;

    // The estimate has a memory: begin where the first visible note, or the row of notes it belongs to, begins
    auto index = firstEndingAfter (from);
    for (int back = 0; back < 6 && index > 0 && index < count && list[(size_t) index].start - list[(size_t) index - 1].end < 0.01; ++back)
        --index;
    const auto begin = index < count ? jmin (from, list[(size_t) index].start) : from;

    sungShape.clear();
    tunedShape.clear();
    columns.clear();

    // A simple picture of what the correction does: the pitch error goes away at the retune speed.
    const Note* note = nullptr;
    auto tracked = -1;
    double lastTime = -1.0e9;
    int64 lastColumn = 0;
    auto lastSung = 0.0f, lastTuned = 0.0f, correction = 0.0f, average = 0.0f, target = 0.0f, amount = 0.0f, speed = 1.0f, wobble = 0.0f;
    const auto averaging = (float) (1.0 - std::exp (-frame / 0.12));

    processor.sungTake().visit ({ begin, to }, [&] (double time, SungTake::Frame f)
    {
        if (f.midi < 0.0f)
            return;
        const auto sung = f.midi + knobs.tuning;
        const auto fresh = time - lastTime > 0.03;
        while (index < count && list[(size_t) index].end <= time)
            ++index;
        note = index < count && list[(size_t) index].start <= time ? &list[(size_t) index] : nullptr;
        if (fresh)
        {
            correction = 0.0f;
            average = sung;
        }
        if (note != nullptr && (index != tracked || fresh))
        {
            const auto glide = ! fresh && tracked >= 0;
            tracked = index;
            const auto byScale = ! knobs.on || note->mode != NoteMode::fixed;
            target = byScale && (size_t) index < automatic.size() ? automatic[(size_t) index].target : note->target;
            amount = knobs.on && note->mode == NoteMode::asSung ? 0.0f : knobs.amount;
            auto ms = knobs.on && note->retuneMs >= 0.0f ? note->retuneMs : knobs.retuneMs;
            if (glide)
                ms = jmax (ms, 0.5f * knobs.transitionMs);
            speed = ms < 1.0f ? 1.0f : (float) (1.0 - std::exp (-1000.0 * frame / (double) ms));
            wobble = amount > 0.0f ? jlimit (-1.0f, 1.0f, knobs.natural + (knobs.on ? note->vibrato : 0.0f)) : 0.0f;
        }
        average += averaging * (sung - average);
        const auto withVibrato = sung + wobble * (sung - average);
        if (note != nullptr)
            correction += speed * (amount * (target - withVibrato) - correction);
        const auto tuned = withVibrato + correction;

        if (time >= from)
        {
            const auto number = (int64) std::llround (time / frame);
            const auto column = number >= 0 ? number / perColumn : -((-number + perColumn - 1) / perColumn);
            const auto broken = columns.empty() || time - lastTime > 1.5 * frame || std::abs (sung - lastSung) > 5.0f;
            if (broken)
                addPhrase (perColumn == 1);
            if (broken || column != lastColumn)
            {
                const auto x = xFor (((double) (column * perColumn) + 0.5 * (double) (perColumn - 1)) * frame);
                const auto join = ! broken && perColumn > 1;           // reaches up to its neighbour, so that steep parts stay closed
                columns.push_back ({ x, join ? jmin (sung, lastSung) : sung, join ? jmax (sung, lastSung) : sung,
                                     join ? jmin (tuned, lastTuned) : tuned, join ? jmax (tuned, lastTuned) : tuned, f.level, note != nullptr });
            }
            else
            {
                auto& c = columns.back();
                c.sungLow = jmin (c.sungLow, sung);
                c.sungHigh = jmax (c.sungHigh, sung);
                c.tunedLow = jmin (c.tunedLow, tuned);
                c.tunedHigh = jmax (c.tunedHigh, tuned);
                c.level = jmax (c.level, f.level);
                c.tuned = c.tuned || note != nullptr;
            }
            lastColumn = column;
        }
        lastTime = time;
        lastSung = sung;
        lastTuned = tuned;
    });
    addPhrase (perColumn == 1);

    g.setColour (theme().sung.withAlpha (0.78f));
    g.fillPath (sungShape);
    if (! knobs.bypassed)
    {
        g.setColour (theme().corrected);
        g.fillPath (tunedShape);
    }
}

//======================================================================================================
void NoteArea::paintReadout (Graphics& g)
{
    const auto index = indexOf (pressedId);
    if (index < 0)
        return;
    const auto& t = theme();
    const auto& n = notes()[(size_t) index];
    String large, small, more;
    if (drag == Drag::edge)
    {
        large = clockText (pressed.part == Part::startEdge ? n.start : n.end, 2);
        small = pressed.part == Part::startEdge ? "start" : "end";
    }
    else
    {
        const auto pitch = pitchOf (index);
        large = noteName (roundToInt (pitch), true);
        small = centsText (pitch);
        more = selected.size() > 1 ? String ((int) selected.size()) + " notes" : String();
        if (! lastMods.isShiftDown())
            more << (more.isEmpty() ? "" : ". ") << "Shift: single cents";
    }

    const auto smallFont = fonts->medium (13.5f), moreFont = fonts->regular (11.5f);
    const auto largeWidth = GlyphArrangement::getStringWidth (readoutFont, large), smallWidth = small.isEmpty() ? 0.0f : GlyphArrangement::getStringWidth (smallFont, small) + 7.0f;
    const auto width = jmax (largeWidth + smallWidth, more.isEmpty() ? 0.0f : GlyphArrangement::getStringWidth (moreFont, more)) + 20.0f;
    const auto height = more.isEmpty() ? 32.0f : 47.0f;
    const auto area = pitchBounds().reduced (4.0f);
    auto box = Rectangle<float> (width, height).withPosition (lastAt.x + 16.0f, lastAt.y - height - 10.0f);
    if (box.getRight() > area.getRight())
        box.setX (lastAt.x - width - 14.0f);
    box = box.constrainedWithin (area);

    g.setColour (t.display);
    g.fillRoundedRectangle (box, 4.0f);
    g.setColour (t.displayText);
    g.drawRoundedRectangle (box.reduced (0.5f), 4.0f, 1.0f);
    auto text = box.reduced (10.0f, 4.0f);
    auto line = text.removeFromTop (24.0f);
    g.setFont (readoutFont);
    g.drawText (large, line.withWidth (largeWidth + 2.0f), Justification::centredLeft, false);
    g.setFont (smallFont);
    g.drawText (small, line.withTrimmedLeft (largeWidth + 7.0f).expanded (2.0f, 0.0f).translated (2.0f, 0.0f), Justification::centredLeft, false);
    g.setFont (moreFont);
    g.setColour (t.displayMuted);
    g.drawText (more, text, Justification::centredLeft, false);
}

NoteArea::Words NoteArea::emptyWords() const
{
    if (! processor.hostGivesTime())
        return { "Notes need the position in the song", "This program does not tell plug-ins where the song is, so notes cannot be recorded here. Live works as always." };
    if (processor.noteRecording())
        return processor.hostPlaying() ? Words { "Listening", "Each note appears here as soon as it has been sung." }
                                       : Words { "Press play in your music program", "Each note appears here as soon as it has been sung." };
    if (! processor.sungTake().empty())
        return { "No notes found", "Press Record and play a part where somebody sings." };
    return { "Move the notes by hand", "Press Record, then play the song. The notes appear here, and you drag them up or down." };
}

String NoteArea::hint() const
{
    if (notes().empty())
        return {};
    if (splitting)
        return "Click a note where you want to cut it. Return cuts the selected note, Escape cancels.";
    if (knobs.bypassed)
        return "Bypassed: you hear the original voice";
    if (! processor.hostGivesTime())
        return "This program does not tell plug-ins where the song is, so your edits cannot be heard here.";
    if (processor.noteRecording())
        return processor.hostPlaying() ? String() : String ("Press play in your music program");
    if (! processor.notesOn())
        return "Your edits are off. You hear the voice as in Live.";
    return std::any_of (notes().begin(), notes().end(), isEdited) || everDragged ? String() : String ("Drag a note up or down to change it");
}

void NoteArea::paintMessage (Graphics& g)
{
    const auto& t = theme();
    if (notes().empty())
    {
        // With a recording under way the curve is already there
        if (! processor.sungTake().empty() && processor.noteRecording() && processor.hostPlaying())
            return;
        const auto words = emptyWords();
        AttributedString s;
        s.setJustification (Justification::centred);
        s.setLineSpacing (3.0f);
        s.append (words.text, textFont, t.displayText);
        TextLayout layout;
        layout.createLayoutWithBalancedLineLengths (s, 380.0f);
        const auto box = pitchBounds().withSizeKeepingCentre (430.0f, layout.getHeight() + 62.0f);
        g.setColour (t.display.withAlpha (0.92f));
        g.fillRoundedRectangle (box, 4.0f);
        g.setColour (t.displayText);
        g.setFont (titleFont);
        g.drawText (words.title, box.withTrimmedTop (14.0f).withHeight (24.0f), Justification::centred, false);
        layout.draw (g, Rectangle<float> (380.0f, layout.getHeight()).withPosition (box.getCentreX() - 190.0f, box.getY() + 45.0f));
        return;
    }
    if (const auto text = hint(); text.isNotEmpty() && drag == Drag::none)
    {
        const auto width = GlyphArrangement::getStringWidth (laneFont.withPointHeight (12.5f), text) + 24.0f;
        const auto box = pitchBounds().removeFromBottom (32.0f).withTrimmedBottom (8.0f).withSizeKeepingCentre (width, 24.0f);
        if (! g.getClipBounds().toFloat().intersects (box))
            return;
        g.setColour (t.display.withAlpha (0.92f));
        g.fillRoundedRectangle (box, 4.0f);
        g.setColour (t.displayMuted.withAlpha (0.6f));
        g.drawRoundedRectangle (box.reduced (0.5f), 4.0f, 1.0f);
        g.setColour (t.displayText);
        g.setFont (laneFont.withPointHeight (12.5f));
        g.drawText (text, box, Justification::centred, false);
    }
}
} // namespace ovt::ui
