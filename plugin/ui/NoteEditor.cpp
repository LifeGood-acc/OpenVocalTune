#include "NoteEditor.h"

namespace ovt::ui
{
using namespace juce;

namespace
{
constexpr int overviewHeight = 26, hintHeight = 22, pausedHeight = 40;

Path recordIcon()
{
    Path p;
    p.addEllipse (0.0f, 0.0f, 1.0f, 1.0f);
    return p;
}

Path zoomIcon (bool closer)
{
    Path p;
    p.startNewSubPath (0.12f, 0.5f);
    p.lineTo (0.88f, 0.5f);
    if (closer)
    {
        p.startNewSubPath (0.5f, 0.12f);
        p.lineTo (0.5f, 0.88f);
    }
    return p;
}

Path fitIcon()                                                   // everything between two walls
{
    Path p;
    for (const auto x : { 0.0f, 1.0f })
    {
        p.startNewSubPath (x, 0.1f);
        p.lineTo (x, 0.9f);
    }
    p.startNewSubPath (0.22f, 0.5f);
    p.lineTo (0.78f, 0.5f);
    for (const auto side : { 0.22f, 0.78f })
    {
        const auto inwards = side < 0.5f ? 0.17f : -0.17f;
        p.startNewSubPath (side + inwards, 0.32f);
        p.lineTo (side, 0.5f);
        p.lineTo (side + inwards, 0.68f);
    }
    return p;
}

Path sizeIcon (bool larger)                                      // two arrows to the corners, or back from them
{
    Path p;
    for (const auto s : { 1.0f, -1.0f })
    {
        const auto tip = larger ? 0.44f : 0.08f, tail = larger ? 0.08f : 0.44f, head = larger ? -0.28f : 0.28f;
        const auto at = [s] (float x, float y) { return Point<float> (0.5f + s * x, 0.5f - s * y); };
        p.startNewSubPath (at (tail, tail));
        p.lineTo (at (tip, tip));
        p.startNewSubPath (at (tip + head, tip));
        p.lineTo (at (tip, tip));
        p.lineTo (at (tip, tip + head));
    }
    return p;
}

Path followIcon()                                                // the play line and an arrow with it
{
    Path p;
    p.startNewSubPath (0.12f, 0.05f);
    p.lineTo (0.12f, 0.95f);
    p.startNewSubPath (0.34f, 0.5f);
    p.lineTo (0.96f, 0.5f);
    p.startNewSubPath (0.70f, 0.24f);
    p.lineTo (0.96f, 0.5f);
    p.lineTo (0.70f, 0.76f);
    return p;
}
}

//======================================================================================================
// The whole recording in one strip, with a frame around the part shown above.
class NoteEditor::Overview final : public Component,
                                   public SettableTooltipClient
{
public:
    Overview (Processor& p, NoteArea& a) : processor (p), area (a)
    {
        setOpaque (true);
        setTitle ("Whole recording");
        setTooltip ("The whole recording. Click or drag to move through it.");
        setMouseCursor (MouseCursor::PointingHandCursor);
    }

    void notesChanged()
    {
        all = area.content();
        all = all.expanded (jmax (0.5, all.getLength() * 0.01));
        columns.assign ((size_t) jmax (0, getWidth() - roundToInt (pitchLabelWidth)), {});
        low = 1000.0f;
        high = -1000.0f;
        if (! area.content().isEmpty() && ! columns.empty())
        {
            const auto& notes = processor.notes();
            for (int i = 0; i < (int) notes.size(); ++i)
            {
                const auto& n = notes[(size_t) i];
                const auto pitch = area.pitchOf (i);
                low = jmin (low, pitch);
                high = jmax (high, pitch);
                const auto last = jlimit (0, (int) columns.size() - 1, (int) (xFor (n.end) - pitchLabelWidth));
                for (auto c = jlimit (0, last, (int) (xFor (n.start) - pitchLabelWidth)); c <= last; ++c)
                {
                    auto& column = columns[(size_t) c];
                    auto& range = NoteArea::isEdited (n) ? column.edited : column.untouched;
                    range.low = jmin (range.low, pitch);
                    range.high = jmax (range.high, pitch);
                }
            }
        }
        repaint();
    }

    void frame()
    {
        const auto x = area.playPosition() < 0.0 || all.isEmpty() ? -1 : roundToInt (xFor (area.playPosition()));
        if (x != playX)
        {
            repaint (playX - 1, 0, 3, getHeight());
            playX = x;
            repaint (playX - 1, 0, 3, getHeight());
        }
    }

    void resized() override                          { notesChanged(); }

    void paint (Graphics& g) override
    {
        const auto& t = theme();
        g.fillAll (t.display);
        g.setColour (t.displayLine);
        g.fillRect (0, 0, getWidth(), 1);
        if (area.content().isEmpty())
            return;

        const auto screen = getLocalBounds().toFloat().withTrimmedLeft (pitchLabelWidth).withTrimmedTop (1.0f);
        const auto window = windowArea();
        g.setColour (t.laneRoot);
        g.fillRect (window);

        const auto centre = 0.5f * (low + high), span = jmax (8.0f, high - low);
        const auto yFor = [&] (float pitch) { return screen.getCentreY() - (pitch - centre) / span * (screen.getHeight() - 8.0f); };
        const auto clip = g.getClipBounds();
        const auto offset = roundToInt (pitchLabelWidth);
        for (auto c = jmax (0, clip.getX() - offset); c < jmin ((int) columns.size(), clip.getRight() - offset); ++c)
            for (const auto byHand : { false, true })
                if (const auto& r = byHand ? columns[(size_t) c].edited : columns[(size_t) c].untouched; r.high >= r.low)
                {
                    g.setColour (byHand ? (area.editsWork() ? t.accent : t.displayMuted) : t.noteEdge.withAlpha (0.75f));
                    const auto half = byHand ? 1.75f : 1.0f;
                    g.fillRect (Rectangle<float>::leftTopRightBottom ((float) (c + offset), yFor (r.high) - half, (float) (c + offset + 1), yFor (r.low) + half));
                }

        g.setColour (t.displayMuted);
        g.drawRect (window, 1.0f);
        if (playX >= offset)
        {
            g.setColour (t.displayText);
            g.fillRect (playX, 1, 1, getHeight() - 1);
        }
    }

    void mouseDown (const MouseEvent& e) override
    {
        if (e.mods.isPopupMenu() || all.isEmpty())
            return;
        const auto window = windowArea();
        grip = window.contains (e.position) ? e.position.x - window.getX() : window.getWidth() * 0.5f;
        mouseDrag (e);
    }
    void mouseDrag (const MouseEvent& e) override
    {
        if (e.mods.isPopupMenu() || all.isEmpty())
            return;
        area.userMovedView();
        area.showTime (timeFor (e.position.x - grip), false);
    }
    void mouseWheelMove (const MouseEvent& e, const MouseWheelDetails& wheel) override   { area.mouseWheelMove (e.getEventRelativeTo (&area).withNewPosition (Point<float> ((float) area.getWidth() * 0.5f, 60.0f)), wheel); }

private:
    struct Pitches { float low = 1000.0f, high = -1000.0f; };
    struct Column { Pitches untouched, edited; };

    float xFor (double time) const   { return pitchLabelWidth + (float) (jlimit (-0.1, 1.1, (time - all.getStart()) / all.getLength()) * ((double) getWidth() - (double) pitchLabelWidth)); }
    double timeFor (float x) const   { return all.getStart() + (double) (x - pitchLabelWidth) / ((double) getWidth() - (double) pitchLabelWidth) * all.getLength(); }
    Rectangle<float> windowArea() const
    {
        const auto left = jlimit (pitchLabelWidth, (float) getWidth() - 4.0f, xFor (area.viewStart()));
        const auto right = jlimit (left + 4.0f, (float) getWidth(), jmax (left + 4.0f, xFor (area.viewStart() + area.viewLength())));
        return Rectangle<float>::leftTopRightBottom (left, 1.0f, right, (float) getHeight());
    }

    Processor& processor;
    NoteArea& area;
    Range<double> all;
    std::vector<Column> columns;
    float low = 0.0f, high = 0.0f, grip = 0.0f;
    int playX = -1;
};

//======================================================================================================
NoteEditor::NoteEditor (Processor& p)
    : processor (p),
      area (p),
      bar (p, area),
      overview (std::make_unique<Overview> (p, area)),
      record ("Record notes", "Record notes", {}, PushButton::Style::lit),
      split ("Split", "Split a note", "Click here, then click the note where you want to cut it.", PushButton::Style::quiet),
      join ("Join", "Join notes", "Makes one note of the selected neighbours. A single note is joined with the next one.", PushButton::Style::quiet),
      farther ({}, "Zoom out", "Shows more of the song. Hold Ctrl or Cmd and scroll to zoom with the mouse.", PushButton::Style::quiet),
      closer ({}, "Zoom in", "Shows the notes larger. Hold Ctrl or Cmd and scroll to zoom with the mouse.", PushButton::Style::quiet),
      fit ({}, "Zoom to fit", "Shows the whole recording.", PushButton::Style::quiet),
      follow ({}, "Follow the song", "Keeps the part that is playing in view. Scrolling while the song plays turns it off.", PushButton::Style::quiet),
      clear ("Clear", "Clear", "Deletes the recording and all notes. You can undo this.", PushButton::Style::quiet),
      size ({}, "Larger notes", {}, PushButton::Style::quiet),
      yes ("Delete", "Delete recording and notes", "Deletes the recording and all notes. You can undo this.", PushButton::Style::primary),
      no ("Keep", "Keep recording and notes", "Nothing is deleted.", PushButton::Style::quiet),
      moveNotes ("Move notes to fit", "Move notes to fit", {}, PushButton::Style::filled),
      useAnyway ("Use anyway", "Use anyway", "Your edits work again, although the singing is different.", PushButton::Style::filled),
      edits ("My edits", "Turn this off to hear the voice without your changes. They are kept.")
{
    setOpaque (true);
    record.setIcon (recordIcon(), 10.0f, false);
    farther.setIcon (zoomIcon (false), 12.0f, true);
    closer.setIcon (zoomIcon (true), 12.0f, true);
    fit.setIcon (fitIcon(), 14.0f, true);
    follow.setIcon (followIcon(), 14.0f, true);
    for (auto* b : { &record, &split, &join, &farther, &closer, &fit, &follow, &clear, &size, &yes, &no, &moveNotes, &useAnyway })
    {
        b->setOnScreen();
        addAndMakeVisible (b);
    }
    yes.setVisible (false);
    no.setVisible (false);
    moveNotes.setVisible (false);
    useAnyway.setVisible (false);
    edits.setOnScreen();
    addChildComponent (edits);
    addAndMakeVisible (area);
    addAndMakeVisible (*overview);

    record.onClick = [this]
    {
        area.finishEdits();
        processor.setNoteRecording (! processor.noteRecording());
        if (processor.noteRecording())
            area.setFollowing (true);
        showState();
    };
    edits.onClick = [this]
    {
        area.finishEdits();
        processor.setNotesOn (edits.getToggleState());
        area.refreshSettings();
    };
    split.onClick = [this] { area.setSplitting (! area.isSplitting()); };
    join.onClick = [this] { area.joinSelected(); };
    farther.onClick = [this] { area.userMovedView(); area.zoomStep (false); };
    closer.onClick = [this] { area.zoomStep (true); };
    fit.onClick = [this] { area.userMovedView(); area.zoomToFit(); };
    follow.onClick = [this] { area.setFollowing (! area.isFollowing()); };
    moveNotes.onClick = [this]
    {
        area.finishEdits();
        const auto shift = processor.notesShift();
        processor.shiftNotes (shift);
        area.sync();
        area.refreshSettings();
        area.showTime (area.viewStart() + shift, true);
    };
    useAnyway.onClick = [this]
    {
        area.finishEdits();
        processor.useNotesAnyway();
        area.refreshSettings();
    };
    size.onClick = [this] { NullCheckedInvocation::invoke (onSize, ! large); };
    clear.onClick = [this] { askToClear (true); };
    no.onClick = [this] { askToClear (false); };
    yes.onClick = [this]
    {
        askToClear (false);
        area.selectNone();
        processor.clearNotes();
        area.sync();
        overview->notesChanged();
        showState();
    };
    area.onChange = [this]
    {
        overview->repaint();
        showState();
    };

    setLarge (false);
    processor.notesChanged.addChangeListener (this);
    showState();
}

NoteEditor::~NoteEditor()
{
    processor.notesChanged.removeChangeListener (this);
    area.onChange = nullptr;
}

void NoteEditor::setLarge (bool isLarge)
{
    large = isLarge;
    size.setIcon (sizeIcon (! large), 13.0f, true);
    size.setTitle (large ? "Smaller notes" : "Larger notes");
    size.setTooltip (large ? "Brings back the keyboard and the other knobs." : "More room for the notes. Hides the keyboard and most knobs for now.");
}

void NoteEditor::changeListenerCallback (ChangeBroadcaster*)
{
    if (! isVisible())
    {
        stale = true;                                            // looked at when the view is opened
        return;
    }
    area.sync();
    overview->notesChanged();
}

void NoteEditor::visibilityChanged()
{
    if (! isVisible())
    {
        area.finishEdits();
        area.setSplitting (false);
        askToClear (false);
    }
    else if (std::exchange (stale, false))
        changeListenerCallback (nullptr);
}

void NoteEditor::refresh (uint16_t mask, int root)
{
    if (! isVisible())
        return;
    area.setScale (mask, root);
    area.refreshSettings();
    showState();
}

void NoteEditor::frame (double now)
{
    if (! isVisible())
        return;
    area.frame (now);
    overview->frame();
}

void NoteEditor::showState()
{
    const auto something = ! area.content().isEmpty();
    const auto recording = processor.noteRecording();
    record.setToggleState (recording, dontSendNotification);
    record.setTooltip (recording ? "Recording ends by itself when the song stops. Click to end it now."
                                 : "Click, then play the song. The sung notes appear as blocks. No sound is recorded, only the notes.");
    edits.setToggleState (processor.notesOn(), dontSendNotification);
    split.setToggleState (area.isSplitting(), dontSendNotification);
    split.setEnabled (! processor.notes().empty());
    edits.setVisible (! asking && ! processor.notes().empty());
    join.setEnabled (area.selection().canJoin);
    follow.setToggleState (area.isFollowing(), dontSendNotification);
    for (auto* b : { &farther, &closer, &fit, &clear })
        b->setEnabled (something);
    if (asking && ! something)
        askToClear (false);

    showHint();
    if (hasSelection())
        bar.refresh();
    if (std::exchange (hadSelection, hasSelection()) != hasSelection())
        NullCheckedInvocation::invoke (onSelection);
}

void NoteEditor::showHint()
{
    const auto asks = area.asksAboutFit();
    const auto shift = asks ? processor.notesShift() : 0.0;
    const auto canMove = std::abs (shift) > 0.0;
    if (canMove)
        moveNotes.setTooltip ("The same words come " + String (std::abs (shift), std::abs (shift) < 0.95 ? 2 : 1) + " seconds " + (shift > 0.0 ? "later" : "earlier")
                              + " than in the recording. This moves all notes there. You can undo it.");
    const auto more = canMove ? String ("Move the notes to the singing, or record them again.") : asks ? String ("If this is a new take, record the notes again.") : String();
    if (hint == area.currentHint() && wayOut == more)
        return;
    hint = area.currentHint();
    wayOut = more;
    moveNotes.setVisible (canMove);
    if (asks && ! useAnyway.isVisible() && isShowing())
        AccessibilityHandler::postAnnouncement (hint + " " + wayOut, AccessibilityHandler::AnnouncementPriority::medium);
    useAnyway.setVisible (asks);
    resized();
    repaint();
}

void NoteEditor::askToClear (bool ask)
{
    if (asking == ask)
        return;
    area.finishEdits();
    asking = ask;
    for (auto* b : { &split, &join, &farther, &closer, &fit, &follow, &clear, &size })
        b->setVisible (! asking);
    yes.setVisible (asking);
    no.setVisible (asking);
    edits.setVisible (! asking && ! processor.notes().empty());
    if (keyboardNavigation && isShowing())
        (asking ? no : clear).grabKeyboardFocus();
    repaint();
}

void NoteEditor::resized()
{
    auto r = getLocalBounds();
    auto tools = r.removeFromTop (toolHeight).reduced (8, 5);
    overview->setBounds (r.removeFromBottom (overviewHeight));
    hintArea = hint.isEmpty() ? Rectangle<int>() : r.removeFromBottom (wayOut.isEmpty() ? hintHeight : pausedHeight);
    area.setBounds (r);

    auto ways = hintArea.withTrimmedTop (1).reduced (8, 6);
    useAnyway.setBounds (ways.removeFromRight (84));
    ways.removeFromRight (4);
    moveNotes.setBounds (ways.removeFromRight (114));

    auto question = tools;
    tools.removeFromLeft (switchWidth + 6);
    record.setBounds (tools.removeFromLeft (116));
    tools.removeFromLeft (8);
    edits.setBounds (tools.removeFromLeft (92));

    size.setBounds (tools.removeFromRight (26));
    tools.removeFromRight (2);
    clear.setBounds (tools.removeFromRight (46));
    tools.removeFromRight (4);
    for (auto* b : { &follow, &fit, &closer, &farther })
        b->setBounds (tools.removeFromRight (27));
    tools.removeFromRight (4);
    join.setBounds (tools.removeFromRight (42));
    split.setBounds (tools.removeFromRight (46));

    no.setBounds (question.removeFromRight (52));
    question.removeFromRight (4);
    yes.setBounds (question.removeFromRight (62));
}

void NoteEditor::paint (Graphics& g)
{
    g.fillAll (theme().display);
    g.setColour (theme().displayLine);
    g.fillRect (0, toolHeight - 1, getWidth(), 1);
    if (! hintArea.isEmpty())
    {
        g.fillRect (hintArea.withHeight (1));
        g.setColour (theme().displayText);
        g.setFont (fonts->regular (12.5f));
        if (wayOut.isEmpty())
            g.drawText (hint, hintArea.withTrimmedTop (1), Justification::centred, false);
        else
        {
            auto text = hintArea.withTrimmedTop (1).withRight ((moveNotes.isVisible() ? moveNotes : useAnyway).getX() - 4).withTrimmedLeft (8);
            const auto pause = text.removeFromLeft (17).toFloat().withSizeKeepingCentre (9.0f, 12.0f).translated (-4.0f, 0.0f);
            g.fillRect (pause.withWidth (3.0f));
            g.fillRect (pause.withLeft (pause.getRight() - 3.0f));
            text.reduce (0, 3);
            g.drawText (hint, text.removeFromTop (text.getHeight() / 2), Justification::centredLeft, false);
            g.setColour (theme().displayMuted);
            g.drawText (wayOut, text, Justification::centredLeft, false);
        }
    }
    if (asking)
    {
        g.setColour (theme().displayText);
        g.setFont (fonts->regular (13.5f));
        g.drawText ("Delete the recording and all notes?", Rectangle<int>::leftTopRightBottom (record.getRight() + 4, 0, yes.getX() - 10, toolHeight - 1), Justification::centredRight, false);
    }
}
} // namespace ovt::ui
