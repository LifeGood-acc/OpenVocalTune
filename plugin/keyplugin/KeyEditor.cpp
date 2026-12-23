#include "KeyEditor.h"
#include "KeyEditorFactory.h"

namespace ovt
{
juce::AudioProcessorEditor* createKeyEditor (KeyProcessor& p)   { return new ui::KeyEditor (p); }
}

namespace ovt::ui
{
using namespace juce;

namespace
{
constexpr int margin = 20, topBar = 50, heroBottom = 206, stripBottom = 300;
constexpr int dropLeft = 318;

constexpr bool isBlack (int pc) noexcept   { return pc == 1 || pc == 3 || pc == 6 || pc == 8 || pc == 10; }

bool sameKey (const KeyCandidate& a, const KeyCandidate& b) noexcept   { return a.key == b.key && a.scale == b.scale; }

String nameOf (const KeyCandidate& k)
{
    if (k.scale == Scale::major || k.scale == Scale::naturalMinor)
        return keyName (k.key, k.scale == Scale::naturalMinor);
    return noteName (k.key, false) + " " + String (scaleName (k.scale)).toLowerCase();
}

String hertz (float hz)   { return String (hz, 1) + " Hz"; }

String heard (float seconds)
{
    const auto s = roundToInt (seconds);
    return s < 60 ? String (s) + (s == 1 ? " second" : " seconds")
                  : String (s / 60) + ":" + String (s % 60).paddedLeft ('0', 2) + " minutes";
}

// "WAV, AIFF, FLAC or MP3", from the patterns the platform can really read
String describeFormats()
{
    const auto patterns = KeyProcessor::supportedFilePatterns().toLowerCase();
    StringArray names;
    for (const auto* known : { "wav", "aif", "flac", "mp3", "m4a" })
        if (patterns.contains (String ("*.") + known))
            names.add (String (known) == "aif" ? String ("AIFF") : String (known).toUpperCase());
    if (names.size() < 2)
        return names.joinIntoString ({});
    const auto last = names[names.size() - 1];
    names.remove (names.size() - 1);
    return names.joinIntoString (", ") + " or " + last;
}
}

//======================================================================================================
ChromaKeys::ChromaKeys()
{
    setTitle ("Notes in the beat");
    setTooltip ("How strongly each note is present in the beat. Bright keys belong to the detected key, the line marks its root.");
}

void ChromaKeys::set (const std::array<float, 12>& chroma, uint16_t newMask, int newRoot)
{
    auto changed = newMask != mask || newRoot != root;
    for (size_t i = 0; i < 12; ++i)
        changed = changed || std::abs (chroma[i] - levels[i]) > 0.01f;
    if (! changed)
        return;
    levels = chroma;
    mask = newMask;
    root = newRoot;
    repaint();
}

void ChromaKeys::paint (Graphics& g)
{
    const auto whiteWidth = (float) getWidth() / 7.0f, blackWidth = whiteWidth * 0.66f, height = (float) getHeight();

    for (const auto black : { false, true })
    {
        int white = 0;
        for (int pc = 0; pc < 12; ++pc)
        {
            const auto x = (float) white * whiteWidth;
            if (! isBlack (pc))
                ++white;
            if (isBlack (pc) != black)
                continue;

            auto area = black ? Rectangle<float> (x - blackWidth * 0.5f, 0.0f, blackWidth, height * 0.6f)
                              : Rectangle<float> (x + 0.75f, 0.0f, whiteWidth - 1.5f, height);
            if (black)
            {
                g.setColour (theme().strip);
                g.fillRect (area);
                area = area.reduced (1.5f, 0.0f).withTrimmedBottom (1.5f);
            }

            Path shape;
            shape.addRoundedRectangle (area.getX(), area.getY(), area.getWidth(), area.getHeight(), 3.0f, 3.0f, false, false, true, true);
            const auto& t = theme();
            const auto inKey = root >= 0 && (mask >> pc & 1) != 0;
            const auto ink = black ? (inKey ? t.blackOnInk : t.blackOffInk) : (inKey ? t.whiteOnInk : t.whiteOffInk);
            g.setColour (black ? (inKey ? t.blackOn : t.blackOff) : (inKey ? t.whiteOn : t.whiteOff));
            g.fillPath (shape);

            // Level: a column above the name
            const auto nameArea = area.withTop (area.getBottom() - 21.0f);
            const auto level = jlimit (0.0f, 1.0f, levels[(size_t) pc]);
            const auto column = area.withBottom (nameArea.getY() - 1.0f).withTrimmedTop (4.0f).withSizeKeepingCentre (black ? 7.0f : 9.0f, nameArea.getY() - area.getY() - 5.0f);
            // White keys are partly covered: keep the column in their visible part
            const auto columnArea = column.withX (pc == 0 || pc == 5 ? area.getX() + 6.0f : (pc == 4 || pc == 11 ? area.getRight() - 15.0f : column.getX()));
            g.setColour (ink.withMultipliedAlpha (inKey ? 0.9f : 0.55f));
            g.fillRect (columnArea.withTop (columnArea.getBottom() - level * columnArea.getHeight()));

            g.setColour (ink);
            g.setFont (inKey ? fonts->medium (12.5f) : fonts->regular (12.5f));
            g.drawText (noteName (pc, false), nameArea, Justification::centred, false);
            if (pc == root)
                g.fillRect (nameArea.withTop (nameArea.getBottom() - 3.5f).withSizeKeepingCentre (14.0f, 2.0f));
        }
    }
}

//======================================================================================================
DropZone::DropZone (KeyProcessor& p)
    : Button ("Choose an audio file"), processor (p),
      cancel ("Cancel", "Cancel file analysis", "Stops reading the file. The earlier result stays."),
      formats (describeFormats())
{
    setTitle (getName());
    setTooltip ("Drop the audio file of the beat anywhere on this window, or click to choose it. That is quicker than playing it.");
    setMouseClickGrabsKeyboardFocus (false);
    cancel.onClick = [this] { processor.cancelFile(); refresh(); };
    addChildComponent (cancel);
    refresh();
}

void DropZone::refresh()
{
    const auto now = processor.fileJob();
    if (now.state != job.state || now.fileName != job.fileName || now.error != job.error || std::abs (now.progress - job.progress) > 0.002f)
    {
        if (now.state != job.state)
            rejection.clear();
        job = now;
        cancel.setVisible (job.state == KeyProcessor::FileJob::State::running);
        repaint();
    }
}

void DropZone::setHover (bool isOver, bool readable)
{
    hovering = isOver;
    hoverReadable = readable;
    repaint();
}

void DropZone::reject (const String& message)
{
    rejection = message;
    repaint();
}

void DropZone::clicked()
{
    if (job.state == KeyProcessor::FileJob::State::running)
        return;
    chooser = std::make_unique<FileChooser> ("Choose the audio file of the beat", File(), KeyProcessor::supportedFilePatterns());
    chooser->launchAsync (FileBrowserComponent::openMode | FileBrowserComponent::canSelectFiles, [safe = SafePointer<DropZone> (this)] (const FileChooser& c)
    {
        if (safe == nullptr || c.getResult() == File())
            return;
        safe->rejection.clear();
        safe->processor.analyseFile (c.getResult());
        safe->refresh();
    });
}

void DropZone::resized()
{
    cancel.setBounds (getLocalBounds().removeFromBottom (40).withTrimmedBottom (12).withSizeKeepingCentre (72, 28));
}

void DropZone::paintButton (Graphics& g, bool over, bool)
{
    using State = KeyProcessor::FileJob::State;
    const auto area = getLocalBounds().toFloat();
    const auto running = job.state == State::running;
    const auto accepting = hovering && hoverReadable;

    g.setColour (accepting ? theme().laneRoot : theme().display);
    g.fillRoundedRectangle (area, 5.0f);

    Path outline, dashed;
    outline.addRoundedRectangle (area.reduced (1.0f), 5.0f);
    const float dashes[] { 6.0f, 5.0f };
    PathStrokeType (accepting ? 2.0f : 1.4f).createDashedStroke (dashed, outline, dashes, 2);
    g.setColour (accepting ? theme().corrected : (over && ! running ? theme().displayMuted : theme().displayLine));
    if (accepting || running)
        g.strokePath (outline, PathStrokeType (accepting ? 2.0f : 1.4f));
    else
        g.fillPath (dashed);

    String title, detail;
    if (hovering)
    {
        title  = hoverReadable ? "Let go to find the key" : "This file cannot be read";
        detail = hoverReadable ? String() : "Use " + formats;
    }
    else if (running)
        title = "Reading the file";
    else if (rejection.isNotEmpty())
    {
        title = "That did not work";
        detail = rejection;
    }
    else if (job.state == State::failed)
    {
        title = "That did not work";
        detail = job.error;
    }
    else if (job.state == State::done && processor.source() == KeyProcessor::Source::file)
    {
        title = "Drop another beat here";
        detail = "or click to choose a file";
    }
    else
    {
        title = "Drop your beat here";
        detail = "or click to choose a file\n" + formats;
    }

    auto content = area.reduced (14.0f, 10.0f);
    if (running)
    {
        content.removeFromTop (6.0f);
        g.setFont (fonts->medium (14.0f));
        g.setColour (theme().displayText);
        g.drawText (title, content.removeFromTop (20.0f), Justification::centred, false);
        g.setFont (fonts->regular (13.0f));
        g.setColour (theme().displayMuted);
        g.drawText (job.fileName, content.removeFromTop (19.0f), Justification::centred, true);
        const auto bar = content.removeFromTop (22.0f).withSizeKeepingCentre (content.getWidth(), 6.0f);
        g.setColour (theme().displayLine);
        g.fillRoundedRectangle (bar, 3.0f);
        g.setColour (theme().corrected);
        g.fillRoundedRectangle (bar.withWidth (jmax (6.0f, bar.getWidth() * jlimit (0.0f, 1.0f, job.progress))), 3.0f);
    }
    else
    {
        // Icon, title and up to three lines of detail, centred as a group
        const auto lines = detail.isEmpty() ? 0 : (detail.containsChar ('\n') || detail.length() > 34 ? 2 : 1);
        auto group = content.withSizeKeepingCentre (content.getWidth(), 30.0f + 21.0f + (float) lines * 17.0f);
        const auto icon = group.removeFromTop (30.0f).withSizeKeepingCentre (18.0f, 18.0f).translated (0.0f, -3.0f);
        Path arrow;
        arrow.startNewSubPath (icon.getCentreX(), icon.getY());
        arrow.lineTo (icon.getCentreX(), icon.getBottom() - 6.0f);
        arrow.startNewSubPath (icon.getCentreX() - 5.0f, icon.getBottom() - 11.0f);
        arrow.lineTo (icon.getCentreX(), icon.getBottom() - 6.0f);
        arrow.lineTo (icon.getCentreX() + 5.0f, icon.getBottom() - 11.0f);
        arrow.startNewSubPath (icon.getX(), icon.getBottom() - 4.0f);
        arrow.lineTo (icon.getX(), icon.getBottom());
        arrow.lineTo (icon.getRight(), icon.getBottom());
        arrow.lineTo (icon.getRight(), icon.getBottom() - 4.0f);
        g.setColour (accepting ? theme().corrected : theme().displayMuted);
        g.strokePath (arrow, PathStrokeType (1.8f, PathStrokeType::curved, PathStrokeType::rounded));

        g.setFont (fonts->medium (14.0f));
        g.setColour (theme().displayText);
        g.drawText (title, group.removeFromTop (21.0f), Justification::centred, false);
        g.setFont (fonts->regular (13.0f));
        g.setColour (theme().displayMuted);
        g.drawFittedText (detail, group.toNearestInt(), Justification::centredTop, jmax (1, lines), 0.9f);
    }

    if (showsFocus (*this) && ! cancel.hasKeyboardFocus (true))
        drawFocus (g, area, 5.0f);
}

//======================================================================================================
KeyPanel::KeyPanel (KeyProcessor& p)
    : Panel (width, height), processor (p),
      logo ("Key"),
      hold ("Hold", "Hold the result", "Keeps the key as it is while the song plays on. Click again to go on listening.", PushButton::Style::lit),
      again ("Listen again", "Listen again", "Forgets the key, the file and your choice, and listens from the start."),
      change ("Change", "Change the key", "Set the key yourself if you know better. The names are English: B is the German H, Bb is the German B."),
      alternatives { { {}, {}, {} }, { {}, {}, {} } },
      drop (p),
      concertA ("Also set Concert A", "Also sends the tuning of the beat. Switch it on when the tuning is clearly off 440 Hz, for example in old or sped-up samples."),
      send ("Send to all OVT plugins", "Send to all OVT plugins",
            "Sets this key in every open OVT plugin that has Key link switched on.", PushButton::Style::primary)
{
    setTitle ("OVT Key");
    logo.onScale = [this] (float s) { NullCheckedInvocation::invoke (scaleWindow, s); };
    hold.setClickingTogglesState (true);
    hold.onClick = [this] { processor.setHold (hold.getToggleState()); refresh(); };
    again.onClick = [this] { sendFailed = false; processor.restart(); refresh(); };
    change.onClick = [this] { showKeyMenu(); };
    for (int i = 0; i < 2; ++i)
        alternatives[i].onClick = [this, i] { choose (offered[i]); };
    concertA.setToggleState (processor.sendsConcertA(), dontSendNotification);
    concertA.setClickingTogglesState (true);
    concertA.onClick = [this] { sendFailed = false; processor.setSendConcertA (concertA.getToggleState()); refresh(); };
    send.onClick = [this] { sendKey(); };

    for (auto* c : std::initializer_list<Component*> { &logo, &themes, &hold, &again, &change, &drop, &keys, &concertA, &send })
        addAndMakeVisible (c);
    for (auto& a : alternatives)
        addChildComponent (a);

    setSize (width, height);
    refresh();
}

void KeyPanel::choose (KeyCandidate k)
{
    sendFailed = false;
    if (sameKey (k, processor.result().best) && processor.result().confidence > 0.0f)
        processor.clearCorrection();
    else
        processor.setCorrection (k.key, k.scale);
    refresh();
}

void KeyPanel::showKeyMenu()
{
    PopupMenu menu;
    SafePointer<KeyPanel> safe (this);
    for (const auto scale : { Scale::major, Scale::naturalMinor })
    {
        if (scale == Scale::naturalMinor)
            menu.addColumnBreak();
        menu.addSectionHeader (scale == Scale::major ? "Major" : "Minor");
        for (int key = 0; key < 12; ++key)
        {
            const KeyCandidate k { key, scale, 0.0f };
            menu.addItem (nameOf (k), true, hasKey && sameKey (k, chosen), [safe, k] { if (safe != nullptr) safe->choose (k); });
        }
    }
    menu.setLookAndFeel (&getLookAndFeel());
    menu.showMenuAsync (menuOptions (change).withStandardItemHeight (22));
}

void KeyPanel::sendKey()
{
    sendFailed = ! processor.send (concertA.getToggleState());
    refresh();
}

String KeyPanel::statusLine() const
{
    if (processor.source() == KeyProcessor::Source::file)
        return "From " + processor.sourceFileName() + ", " + heard (result.secondsAnalysed);
    if (processor.isHeld())
        return "On hold after " + heard (result.secondsAnalysed);
    if (result.confidence > 0.0f)
        return (processor.isListening() ? "Listening, " : "Listened for ") + heard (result.secondsAnalysed) + (processor.isListening() ? " so far" : "");
    return processor.isListening() ? "Give it a few seconds of music" : "Play the beat, or drop its file on the right";
}

// "at 14:05", "yesterday at 14:05", "on 21 Dec at 14:05"
static String whenSent (Time t)
{
    const auto daysOf = [] (Time x) { return Time (x.getYear(), x.getMonth(), x.getDayOfMonth(), 12, 0); };      // noon, so that summer time does no harm
    const auto days = roundToInt ((daysOf (Time::getCurrentTime()) - daysOf (t)).inDays());
    const auto clock = "at " + t.formatted ("%H:%M");
    return days == 0 ? clock : (days == 1 ? "yesterday " + clock : "on " + String (t.getDayOfMonth()) + " " + Time::getMonthName (t.getMonth(), true) + " " + clock);
}

void KeyPanel::refresh()
{
    const auto previousStatus = status + certainty + tuning + feedback;
    const auto previousKey = chosen;
    const auto hadKey = hasKey;

    result = processor.result();
    hasKey = processor.hasKey();
    corrected = processor.hasCorrection();
    chosen = hasKey ? processor.chosenKey() : KeyCandidate();
    const auto detected = result.confidence > 0.0f;

    status = statusLine();
    certainty = ! hasKey ? String()
              : corrected ? (detected ? "Your choice. Detected: " + nameOf (result.best) : String ("Your choice"))
                          : certaintyWord (result.confidence, 0.55f, 0.8f);
    const auto cents = roundToInt (result.tuningCents);
    tuning = ! detected ? String() : (cents == 0 ? String ("In tune") : (cents > 0 ? "+" : "") + String (cents) + " cents");

    // The other candidates, or the detected key itself after a correction
    int shown = 0;
    if (detected)
        for (const auto& candidate : result.ranking)
            if (shown < 2 && candidate.score > 0.0f && ! sameKey (candidate, chosen))
                offered[shown++] = candidate;
    // A major key and its relative minor consist of the same notes, so for the tuning it does not matter which of them is right.
    const auto sameNotes = [this] (const KeyCandidate& k) { return hasKey && scaleMask (k.scale, k.key) == scaleMask (chosen.scale, chosen.key); };
    if (! corrected)
        for (int i = 0; i < shown; ++i)
            if (sameNotes (offered[i]))
                certainty << ". " << nameOf (offered[i]) << " has the same notes";

    for (int i = 0; i < 2; ++i)
    {
        alternatives[i].setVisible (i < shown);
        if (i < shown)
        {
            const auto name = nameOf (offered[i]);
            alternatives[i].setText (name);
            alternatives[i].setTitle ("Use " + name);
            alternatives[i].setTooltip (sameNotes (offered[i]) ? name + " has the same notes as " + nameOf (chosen) + ". The tuning stays the same." : "Use " + name + " instead.");
        }
    }

    const auto fromFile = processor.source() == KeyProcessor::Source::file;
    hold.setToggleState (processor.isHeld(), dontSendNotification);
    hold.setEnabled (! fromFile && (detected || processor.isHeld()));
    again.setEnabled (detected || corrected);
    change.setText (hasKey ? "Change" : "Set by hand");
    send.setEnabled (hasKey);
    concertA.setEnabled (detected);
    concertA.setToggleState (processor.sendsConcertA(), dontSendNotification);      // a session may have been loaded
    keys.set (result.chroma, hasKey ? scaleMask (chosen.scale, chosen.key) : (uint16_t) 0, hasKey ? chosen.key : -1);
    drop.refresh();

    const auto last = processor.lastSent();
    feedbackGood = false;
    if (sendFailed)
        feedback = hasKey ? "Sending failed. Set " + nameOf (chosen) + " in OVT by hand." : String();
    else if (last.has_value() && hasKey && processor.isSentUpToDate (concertA.getToggleState()))
    {
        feedback = nameOf ({ last->key, (Scale) last->scale, 0.0f }) + " sent " + whenSent (Time (last->sentAtMs)) + ".";
        // Nothing comes back from the other side, so this must not sound like a receipt
        if (Time::currentTimeMillis() - last->sentAtMs < 10 * 60 * 1000)
            feedback << " OVT shows a notice when it arrives.";
        feedbackGood = true;
    }
    else if (last.has_value())
        feedback = "Last sent: " + nameOf ({ last->key, (Scale) last->scale, 0.0f }) + (last->setConcertA ? ", A = " + hertz (last->concertA) : String());
    else
        feedback = {};

    if (previousStatus != status + certainty + tuning + feedback || hadKey != hasKey || ! sameKey (previousKey, chosen))
    {
        resized();      // the Change button follows the width of the name
        repaint();
    }
}

void KeyPanel::fileOver (bool isOver, const StringArray& files)
{
    drop.setHover (isOver, files.size() == 1 && KeyProcessor::canRead (File (files[0])));
}

void KeyPanel::fileDropped (const StringArray& files)
{
    drop.setHover (false, false);
    if (files.size() != 1)
        drop.reject ("Please drop one file at a time");
    else if (! KeyProcessor::canRead (File (files[0])))
        drop.reject ("Use " + describeFormats());
    else
    {
        sendFailed = false;
        drop.reject ({});
        processor.analyseFile (File (files[0]));
    }
    refresh();
}

//======================================================================================================
void KeyPanel::resized()
{
    logo.setBounds (margin, 5, 176, 40);
    auto bar = Rectangle<int> (0, 10, width - margin, 30);
    again.setBounds (bar.removeFromRight (98));
    bar.removeFromRight (6);
    hold.setBounds (bar.removeFromRight (56));
    bar.removeFromRight (6);
    themes.setBounds (bar.removeFromRight (30));

    drop.setBounds (dropLeft, topBar + 10, width - margin - dropLeft, heroBottom - topBar - 24);

    const auto nameWidth = hasKey ? GlyphArrangement::getStringWidth (fonts->display (50.0f), nameOf (chosen)) : 0.0f;
    if (hasKey)
        change.setBounds (jmin (dropLeft - 18 - 64, margin + roundToInt (nameWidth) + 14), topBar + 28, 64, 26);
    else
        change.setBounds (margin, heroBottom - 44, 96, 28);

    int x = margin + 62;
    for (auto& a : alternatives)
    {
        const auto w = jmax (74, roundToInt (GlyphArrangement::getStringWidth (fonts->regular (13.5f), a.getButtonText())) + 22);
        a.setBounds (x, heroBottom - 42, w, 28);
        x += w + 6;
    }

    keys.setBounds (margin, heroBottom + 12, 282, stripBottom - heroBottom - 24);
    concertA.setBounds (margin, stripBottom + 16, 170, 22);
    send.setBounds (width - margin - 262, stripBottom + 20, 262, 42);
}

void KeyPanel::paint (Graphics& g)
{
    fillBody (g, *this);
    g.setColour (theme().strip);
    g.fillRect (0, heroBottom, width, stripBottom - heroBottom);

    // Key
    auto left = Rectangle<int> (margin, topBar, dropLeft - margin - 14, heroBottom - topBar).toFloat();
    if (hasKey)
    {
        const auto large = fonts->display (50.0f);
        g.setFont (large);
        g.setColour (theme().text);
        g.drawText (nameOf (chosen), left.withHeight (76.0f).withRight ((float) change.getX() - 4.0f), Justification::centredLeft, true);
        g.setFont (fonts->medium (14.0f));
        g.drawText (certainty, left.withTop (left.getY() + 68.0f).withHeight (18.0f), Justification::centredLeft, true);
    }
    else
    {
        g.setFont (fonts->display (34.0f));
        g.setColour (theme().text);
        g.drawText (processor.isListening() ? "Listening..." : "No key yet", left.withHeight (76.0f), Justification::centredLeft, false);
    }
    g.setFont (fonts->regular (13.0f));
    g.setColour (theme().muted);
    g.drawText (status, left.withTop (left.getY() + (hasKey ? 87.0f : 66.0f)).withHeight (18.0f), Justification::centredLeft, true);
    if (alternatives[0].isVisible())
        g.drawText ("Could be", Rectangle<int> (margin, alternatives[0].getY(), 70, alternatives[0].getHeight()), Justification::centredLeft, false);

    // Tuning
    auto side = Rectangle<int> (dropLeft, heroBottom + 16, width - margin - dropLeft, stripBottom - heroBottom - 32).toFloat();
    g.setColour (theme().muted);
    g.drawText ("Tuning of the beat", side.removeFromTop (17.0f), Justification::centredLeft, false);
    if (tuning.isNotEmpty())
    {
        g.setColour (theme().text);
        g.setFont (fonts->display (24.0f));
        g.drawText (tuning, side.removeFromTop (28.0f), Justification::centredLeft, false);
        g.setFont (fonts->regular (13.0f));
        g.setColour (theme().muted);
        g.drawText ("A = " + hertz (result.concertA), side.removeFromTop (17.0f), Justification::centredLeft, false);
    }
    else
    {
        g.setFont (fonts->regular (13.5f));
        g.drawText ("Not known yet", side.removeFromTop (26.0f), Justification::centredLeft, false);
    }

    // Feedback under the Concert A switch
    if (feedback.isNotEmpty())
    {
        const auto area = Rectangle<int> (margin, stripBottom + 44, send.getX() - margin - 12, 32).toFloat();
        g.setFont (fonts->regular (13.0f));
        g.setColour (feedbackGood || sendFailed ? theme().text : theme().muted);
        g.drawFittedText (feedback, area.toNearestInt(), Justification::topLeft, 2, 0.9f);
    }
}

//======================================================================================================
KeyEditor::KeyEditor (KeyProcessor& p)
    : AudioProcessorEditor (p), keyProcessor (p), panel (p)
{
    appearance->load();
    look.themeChanged (*this);
    const auto saved = p.editorSize();
    ready = true;
    panel.attachTo (*this, saved);
    setLookAndFeel (&look);
    appearance->addChangeListener (this);
    p.uiChanges.addChangeListener (this);
    startTimerHz (10);
}

KeyEditor::~KeyEditor()
{
    stopTimer();
    keyProcessor.uiChanges.removeChangeListener (this);
    appearance->removeChangeListener (this);
    setLookAndFeel (nullptr);
}

void KeyEditor::changeListenerCallback (ChangeBroadcaster* source)
{
    if (source == &appearance.get())
        look.themeChanged (*this);
    else
        panel.refresh();
}

void KeyEditor::resized()
{
    panel.fit (*this);
    if (ready)
        keyProcessor.setEditorSize (getWidth(), getHeight());
}
} // namespace ovt::ui
