#include "Editor.h"
#include "EditorFactory.h"

namespace ovt
{
juce::AudioProcessorEditor* createEditor (Processor& p)   { return new ui::Editor (p); }
}

namespace ovt::ui
{
using namespace juce;

namespace layout
{
constexpr int margin = 20;
constexpr int heroTop = 50, heroBottom = 350, stripBottom = 466;
constexpr int graphLeft = 214, graphRight = 848;
}

namespace { const Identifier notesViewProperty { "notesView" }, notesLargeProperty { "notesLarge" }; }      // not saved: last as long as the plug-in is loaded

struct MainPanel::BypassButton final : public PushButton
{
    explicit BypassButton (RangedAudioParameter& p)
        : PushButton ("Bypass", "Bypass", "Lets the original voice through without a jump in timing or volume.", Style::lit), parameter (p)
    {
        setClickingTogglesState (true);
        attachment = std::make_unique<ButtonParameterAttachment> (p, *this);
    }
    void mouseDown (const MouseEvent& e) override
    {
        if (e.mods.isPopupMenu())
            showParameterMenu (*this, parameter);
        else
            PushButton::mouseDown (e);
    }
    RangedAudioParameter& parameter;
    std::unique_ptr<ButtonParameterAttachment> attachment;
};

namespace
{
Path historyIcon (bool forward)
{
    Path p;
    p.startNewSubPath (0.10f, 0.34f);
    p.lineTo (0.62f, 0.34f);
    p.cubicTo (1.0f, 0.34f, 1.0f, 0.88f, 0.62f, 0.88f);
    p.lineTo (0.34f, 0.88f);
    p.startNewSubPath (0.32f, 0.10f);
    p.lineTo (0.08f, 0.34f);
    p.lineTo (0.32f, 0.58f);
    if (forward)
        p.applyTransform (AffineTransform::scale (-1.0f, 1.0f, 0.5f, 0.5f));
    return p;
}

StringArray choicesOf (RangedAudioParameter& p)
{
    auto* choice = dynamic_cast<AudioParameterChoice*> (&p);
    return choice != nullptr ? choice->choices : StringArray();
}
}

//======================================================================================================
RangedAudioParameter& MainPanel::param (const char* paramId) const
{
    auto* p = processor.apvts.getParameter (paramId);
    jassert (p != nullptr);
    return *p;
}

Knob& MainPanel::knob (const char* paramId, const char* name, const char* tip)
{
    auto* k = knobs.add (new Knob (param (paramId), name, tip));
    addAndMakeVisible (k);
    return *k;
}

MainPanel::MainPanel (Processor& p)
    : Panel (width, height),
      processor (p),
      logo (Processor::isMidiVariant ? "MIDI" : ""),
      presets (p),
      undo ({}, "Undo", "Undo", PushButton::Style::quiet),
      redo ({}, "Redo", "Redo", PushButton::Style::quiet),
      copy ({}, "Copy settings", {}),
      slots ({ "A", "B" }, { "Settings A", "Settings B" }, { "Switch to settings A to compare.", "Switch to settings B to compare." }),
      bypass (std::make_unique<BypassButton> (param (id::bypass))),
      autoStyle ({ "Natural", "Modern", "Hard" }, { "Natural style", "Modern style", "Hard style" },
                 { "Auto keeps the voice alive and only takes away what is off.", "Auto makes it tight and clearly tuned: held notes stand still, the way between notes stays soft.", "Auto snaps every note, for the robot effect." }),
      autoReport (p),
      retune (param (id::retune)),
      key (param (id::key), "Key", "The root note of the song. The names are English: B is the German H, Bb is the German B.", choicesOf (param (id::key))),
      scale (param (id::scale), "Scale", "The notes the voice may be tuned to. Custom uses exactly the keys you switch on.", choicesOf (param (id::scale))),
      keyLink (param (id::keyLink), "Key link", "Takes over the key as soon as OVT Key on the beat sends one. Turn it off for tracks that should keep their own key."),
      keySources (p),
      voice (param (id::voice), "Voice", "Choose the range that fits the singer. It keeps the pitch from being read an octave too high or too low.", choicesOf (param (id::voice))),
      quality (param (id::quality), "Quality", "Low latency is for singing through the plug-in, High quality for mixing. Live has the shortest delay of all while you sing, but sounds slightly rougher, most of all on low voices. The correction itself does not arrive earlier.", choicesOf (param (id::quality))),
      formant (param (id::formant), "Preserve formants", "On keeps the character of the voice when the pitch moves. Off lets it shift along, like a tape played faster or slower."),
      vibShape (choicesOf (param (id::vibShape)), { "Vibrato off", "Sine vibrato", "Ramp vibrato", "Square vibrato" },
                { "Adds no vibrato.", "Smooth vibrato, like a singer.", "Sawtooth movement, for effects.", "Jumps between two pitches, like a trill." })
{
    setTitle (Processor::isMidiVariant ? "OVT MIDI" : "OVT, Open Vocal Tune");
    logo.onScale = [this] (float s) { NullCheckedInvocation::invoke (scaleWindow, s); };

    undo.setIcon (historyIcon (false), 15.0f, true);
    redo.setIcon (historyIcon (true), 15.0f, true);
    undo.onClick = [this] { if (notes != nullptr) notes->finishEdits(); processor.undoManager.undo(); refresh(); };
    redo.onClick = [this] { if (notes != nullptr) notes->finishEdits(); processor.undoManager.redo(); refresh(); };
    slots.onSelect = [this] (int slot) { processor.selectSlot (slot); refresh(); };
    copy.onClick = [this] { processor.copyToOtherSlot(); };
    graph.setTooltip ("Wide line: the voice as sung, wider when louder. Narrow line: the corrected pitch. Blocks: the notes it is tuned to.");
    autoButton.onClick = [this]
    {
        if (processor.autoListening())
            autoReport.cancel();
        else
            processor.startAuto();
        refreshAuto();
    };
    autoStyle.canRepeat = true;                             // brings back the settings of Auto after changes by hand
    autoStyle.onSelect = [this] (int style)
    {
        if (processor.applyAuto ((AutoStyle) style))
            autoReport.showResult (12);
        else if (! processor.autoListening())
        {
            // Above the news about the delay, should that be there
            styleNotice.setAnchor (graph.getBounds().removeFromBottom (latencyNotice.isVisible() ? 94 : 54).removeFromTop (54).reduced (8, 0));
            styleNotice.show ("Style saved. Press Auto to use it.", 6);
        }
        refresh();
    };
    keyboard.onToggle = [this] (int pc) { toggleNote (pc); };

    if (Processor::isMidiVariant)
    {
        midi = std::make_unique<Segments> (StringArray { "Scale", "MIDI" }, StringArray { "Tune to scale", "Tune to MIDI notes" },
                                           StringArray { "The voice is tuned to the scale.",
                                                         "The voice is tuned only to the MIDI notes you hold, in exactly their octave. Send MIDI to this plug-in from another track." });
        midi->attachTo (param (id::midiMode));
        addAndMakeVisible (*midi);
    }
    vibShape.attachTo (param (id::vibShape));

    for (auto* c : std::initializer_list<Component*> { &logo, &presets, &themes, &undo, &redo, &slots, &copy, bypass.get(), &autoButton, &autoStyle, &retune, &graph, &readout,
                                                       &key, &scale, &keyboard, &keyLink, &keySources, &voice, &quality })
        addAndMakeVisible (c);

    transition = &knob (id::transition, "Transition", "How softly the pitch glides to the next note, while Retune speed still keeps each note steady. It only acts above the Retune speed, below that both are the same.");
    knob (id::flex,       "Flex",      "Corrects only when the voice is already close to a note. Slides and expressive bends pass untouched.");
    knob (id::humanize,   "Humanize",  "Relaxes the correction on long notes so they stay alive, while short notes stay tight.");
    knob (id::amount,     "Amount",    "How much of the pitch error is removed. 100% tunes fully, 0% leaves the pitch alone.");
    knob (id::tracking,   "Tracking",  "How willingly the pitch is followed. Turn it up for breathy voices, down if noise or bleed gets tuned.");
    knob (id::transpose,  "Transpose", "Moves the whole voice up or down in semitones.");
    knob (id::detune,     "Detune",    "Fine tuning of the whole voice in cents.");
    knob (id::concertA,   "Concert A", "Reference pitch of the recording. Change it only if the instruments are not tuned to 440 Hz.").setArcOrigin (440.0);
    knob (id::throat,     "Throat",    "Makes the voice sound larger (left) or smaller (right) without changing the pitch.");
    addAndMakeVisible (formant);
    if constexpr (Processor::hasNotes)
    {
        notes = std::make_unique<NoteEditor> (p);
        view = std::make_unique<Segments> (StringArray { "Graph", "Notes" }, StringArray { "Graph view", "Notes view" },
                                           StringArray { "Shows the voice as it is tuned right now.", "Record what was sung, then move the notes by hand." });
        view->setOnScreen();
        view->onSelect = [this] (int choice)
        {
            processor.apvts.state.setProperty (notesViewProperty, choice == 1, nullptr);
            showNotes (choice == 1);
            refresh();
        };
        notes->onSize = [this] (bool large)
        {
            processor.apvts.state.setProperty (notesLargeProperty, large, nullptr);
            showNotes (true);
        };
        notes->onSelection = [this] { showNotes (view->selected() == 1); };
        addChildComponent (*notes);
        addChildComponent (notes->noteBar());
        addAndMakeVisible (*view);
        graph.setCoveredTop (NoteEditor::toolHeight);
    }
    addChildComponent (autoReport);
    addChildComponent (latencyNotice);
    addChildComponent (keyNotice);
    addChildComponent (styleNotice);
    announcedKey = processor.lastReceivedKey().serial;      // old news when the window opens later
    addAndMakeVisible (vibShape);
    knob (id::natVibrato, "Natural",   "Reduces (left) or exaggerates (right) the vibrato the singer already has.");
    vibRate  = &knob (id::vibRate,  "Rate",  "Speed of the added vibrato.");
    vibDepth = &knob (id::vibDepth, "Depth", "Width of the added vibrato in cents.");
    vibOnset = &knob (id::vibOnset, "Onset", "How long a note is held before the added vibrato fades in.");
    knob (id::mix,        "Mix",       "Blend between the original and the tuned voice. Both stay in time.");
    knob (id::gain,       "Gain",      "Output volume.");

    setSize (width, height);        // lays out the children, so it comes after all of them exist
    if (notes != nullptr)
        showNotes (p.apvts.state.getProperty (notesViewProperty, p.noteRecording() || ! p.sungTake().empty()));
    refresh();
}

MainPanel::~MainPanel() = default;

void MainPanel::showNotes (bool show)
{
    view->setSelected (show ? 1 : 0);
    graph.setVisible (! show);
    notes->setVisible (show);
    if (const auto large = show && (bool) processor.apvts.state.getProperty (notesLargeProperty, false); large != notesLarge)
    {
        notesLarge = large;
        notes->setLarge (large);
        resized();
        repaint();
    }
    const auto detail = show && notes->hasSelection();
    notes->noteBar().setVisible (detail);
    readout.setVisible (! detail);
}

//======================================================================================================
uint16_t MainPanel::currentMask() const
{
    const auto s = (Scale) roundToInt (processor.parameter (id::scale));
    if (s != Scale::custom)
        return scaleMask (s, roundToInt (processor.parameter (id::key)));

    unsigned mask = 0;
    for (int i = 0; i < 12; ++i)
        if (processor.parameter (id::notePrefix + String (i)) >= 0.5f)
            mask |= 1u << i;
    return (uint16_t) mask;
}

void MainPanel::toggleNote (int pitchClass)
{
    const auto before = currentMask();
    const auto after = (unsigned) before ^ (1u << pitchClass);

    processor.performEdit (noteName (pitchClass, false) + ((after >> pitchClass & 1u) != 0 ? " on" : " off"), [&]
    {
        for (int i = 0; i < 12; ++i)
        {
            const auto wanted = (after >> i & 1u) != 0 ? 1.0f : 0.0f;
            const auto noteId = id::notePrefix + String (i);
            if (! approximatelyEqual (processor.parameter (noteId), wanted))
                processor.setParameter (noteId, wanted);
        }
        if (roundToInt (processor.parameter (id::scale)) != (int) Scale::custom)
            processor.setParameter (id::scale, (float) (int) Scale::custom);
    });
    refresh();
}

void MainPanel::updateLatencyTexts()
{
    const auto type = (VoiceType) roundToInt (processor.parameter (id::voice));
    const auto names = choicesOf (param (id::quality));

    const auto mode = (int) type * 3 + roundToInt (processor.parameter (id::quality));
    const auto latency = processor.latencyMs();
    if (mode != lastMode && lastMode >= 0 && latency > 0.0 && lastLatency > 0.0 && std::abs (latency - lastLatency) > 0.05)
    {
        if (autoReport.isVisible())                          // one message box is enough
            autoReport.setLatencyNews (true);
        else
            latencyNotice.show (latencyText, 20);
    }
    lastMode = mode;
    lastLatency = latency;

    for (int i = 0; i < names.size(); ++i)
    {
        const auto ms = processor.latencyMs (type, (QualityMode) i);
        const auto text = names[i] + (ms > 0.0 ? ", " + (ms < 9.95 ? String (ms, 1) : String (roundToInt (ms))) + " ms" : String());
        if (latencyTexts[i] != text)
        {
            latencyTexts[i] = text;
            const auto chosen = quality.getSelectedId();         // before the text changes: the box looks its selection up by text
            quality.changeItemText (i + 1, text);
            if (chosen == i + 1)
                quality.setSelectedId (chosen, dontSendNotification);
        }
    }
}

void MainPanel::refresh()
{
    presets.refresh();
    keySources.refresh();
    announceKey();
    refreshAuto();
    updateLatencyTexts();

    auto& history = processor.undoManager;
    undo.setEnabled (history.canUndo());
    redo.setEnabled (history.canRedo());
    const auto describe = [] (const String& verb, const String& what) { return what.isEmpty() ? verb : verb + ": " + what; };
    undo.setTooltip (describe ("Undo", history.canUndo() ? history.getUndoDescription() : String()));
    redo.setTooltip (describe ("Redo", history.canRedo() ? history.getRedoDescription() : String()));

    const auto slot = processor.currentSlot();
    slots.setSelected (slot);
    copy.setText (slot == 0 ? "Copy to B" : "Copy to A");
    copy.setTooltip (slot == 0 ? "Copies these settings to B." : "Copies these settings to A.");

    const auto noVibrato = roundToInt (processor.parameter (id::vibShape)) == 0;
    for (auto* k : { vibRate, vibDepth, vibOnset })
        k->setInactive (noVibrato, "Choose a vibrato shape first.");
    transition->setEffectiveAbove (retune.getValue(), "as Retune");

    // With MIDI targets every note is possible, so no lane stands out
    const auto followsMidi = midi != nullptr && midi->selected() == 1;
    graph.setScale (followsMidi ? (uint16_t) 0x0fff : currentMask(), followsMidi ? -1 : roundToInt (processor.parameter (id::key)));
    graph.setBypassed (processor.parameter (id::bypass) >= 0.5f);
    if (notes != nullptr)
    {
        notes->refresh (currentMask(), roundToInt (processor.parameter (id::key)));
        view->setMarked (processor.noteRecording() && ! notes->isVisible() ? 1 : -1);
    }
}

void MainPanel::refreshAuto()
{
    autoReport.refresh();
    const auto info = processor.autoInfo();
    const auto listening = processor.autoListening();
    autoButton.setState (listening, info.active, listening ? processor.autoResult().progress : 0.0f);
    autoButton.setTooltip (listening ? String ("Click to cancel. Nothing is changed.")
                           : info.active ? (autoReport.summary().isNotEmpty() ? autoReport.summary() + ". " : String()) + (info.edited ? "Changed by hand since. " : "") + "Click to listen again, for example for another singer."
                                         : String ("Sets the plug-in up by itself. Click, then sing or play the vocal track for about ten seconds."));
    autoStyle.setSelected ((int) info.style);
    autoStyle.setSubdued (! info.active || info.edited || listening);

    if (autoReport.isVisible() && styleNotice.isVisible())
        styleNotice.dismiss();
    if (autoReport.isVisible() && latencyNotice.isVisible())
    {
        latencyNotice.dismiss();
        autoReport.setLatencyNews (true);
    }
}

void MainPanel::announceKey()
{
    const auto received = processor.lastReceivedKey();
    if (received.serial != announcedKey)
    {
        announcedKey = received.serial;
        const auto& m = received.message;
        const auto known = m.scale == (int) Scale::major || m.scale == (int) Scale::naturalMinor;
        const auto name = known ? keyName (m.key, m.scale == (int) Scale::naturalMinor) : noteName (m.key, false) + " " + scaleName ((Scale) m.scale);
        const auto tuning = m.setConcertA ? " and A = " + String (m.concertA, 1) + " Hz" : String();

        if (received.changedSomething)
            keyNotice.show ("Key set to " + name + tuning + " by OVT Key", 15, "Undo", [this] { processor.undoReceivedKey(); refresh(); });
        else
            keyNotice.show ("OVT Key sent " + name + tuning + ". That was set already.", 8);
    }
    else if (keyNotice.isVisible() && ! processor.canUndoReceivedKey())
        keyNotice.withdrawAction();
}

void MainPanel::frame (double now)
{
    for (int i = 0; i < 8; ++i)
    {
        const auto n = processor.popTrace (incoming.data(), (int) incoming.size());
        if (n > 0)
        {
            // Audio is back after a pause: the host has started again and has read the new latency
            if (now - lastPoints > 0.4)
            {
                if (latencyNotice.isVisible())
                    latencyNotice.dismiss();
                autoReport.setLatencyNews (false);
            }
            lastPoints = now;
        }
        graph.push (incoming.data(), n);
        if (n < (int) incoming.size())
            break;
    }
    graph.advance (now);
    readout.update (graph.latest(), now);
    if (notes != nullptr)
        notes->frame (now);

    const auto target = graph.latest().targetMidi;
    const auto followsMidi = midi != nullptr && midi->selected() == 1;
    keyboard.setState (currentMask(), roundToInt (processor.parameter (id::key)), target >= 0.0f ? roundToInt (target) % 12 : -1, followsMidi);
}

//======================================================================================================
void MainPanel::resized()
{
    using namespace layout;

    // Top bar
    constexpr int barY = 10, barH = 30;
    logo.setBounds (margin, 5, graphLeft - margin - 8, 40);
    presets.setBounds (graphLeft, barY, 366, barH);

    auto right = Rectangle<int> (0, barY, width - margin, barH);
    bypass->setBounds (right.removeFromRight (74));
    right.removeFromRight (16);
    copy.setBounds (right.removeFromRight (82));
    right.removeFromRight (6);
    slots.setBounds (right.removeFromRight (62));
    right.removeFromRight (16);
    redo.setBounds (right.removeFromRight (30));
    right.removeFromRight (2);
    undo.setBounds (right.removeFromRight (30));
    right.removeFromRight (10);
    themes.setBounds (right.removeFromRight (30));

    // Hero
    autoButton.setBounds (margin, heroTop + 8, graphLeft - 2 * margin, 32);
    autoStyle.setBounds (margin, heroTop + 46, graphLeft - 2 * margin, 26);
    retune.setBounds (margin - 4, heroTop + 86, graphLeft - 2 * margin + 8, 210);
    graph.setBounds (graphLeft, heroTop, graphRight - graphLeft, heroBottom - heroTop);
    autoReport.setAnchor (graph.getBounds());
    latencyNotice.setAnchor (graph.getBounds().withBottom (notesLarge ? height - 12 : heroBottom).removeFromBottom (54).reduced (8, 0));
    keyNotice.setAnchor (graph.getBounds().withTrimmedTop (notes != nullptr ? NoteEditor::toolHeight - 6 : 0).removeFromTop (54).reduced (8, 0));
    readout.setBounds (graphRight, heroTop, width - graphRight, heroBottom - heroTop);
    if (notes != nullptr)
    {
        notes->setBounds (graph.getBounds().withBottom (notesLarge ? height - 12 : heroBottom));
        notes->noteBar().setBounds (readout.getBounds().withBottom (notesLarge ? stripBottom : heroBottom));
        view->setBounds (graphLeft + 8, heroTop + 5, NoteEditor::switchWidth, NoteEditor::toolHeight - 10);
    }

    // Scale strip
    constexpr int stripH = stripBottom - heroBottom, labelW = 40;
    const auto rows = [] (int count, int index, int x, int w)
    {
        constexpr int gap = 8;
        const auto rowH = count == 3 ? 26 : 30;
        const auto total = count * rowH + (count - 1) * gap;
        return Rectangle<int> (x, heroBottom + (stripH - total) / 2 + index * (rowH + gap), w, rowH);
    };
    key.setBounds (rows (3, 0, margin + labelW, graphLeft - margin * 2 - labelW + 4));
    scale.setBounds (rows (3, 1, margin + labelW, graphLeft - margin * 2 - labelW + 4));
    keyLink.setBounds (rows (3, 2, margin + labelW, graphLeft - margin * 2 - labelW + 4));
    keyboard.setBounds (graphLeft, heroBottom + 12, 282, stripH - 24);
    keySources.setBounds (graphLeft + 282 + 20, heroBottom + 13, 208, stripH - 26);

    const auto count = midi != nullptr ? 3 : 2;
    constexpr int inputX = 792, inputW = width - margin - inputX;
    voice.setBounds (rows (count, 0, inputX, inputW));
    quality.setBounds (rows (count, 1, inputX, inputW));
    if (midi != nullptr)
        midi->setBounds (rows (count, 2, inputX, inputW));

    // Knob sections: 5 + 4 + 4 + 2 knobs of equal width
    constexpr int gap = 20, top = stripBottom + 14;
    constexpr int perSection[] { 5, 4, 4, 2 };
    const auto cell = (float) (width - 2 * margin - 3 * gap) / 15.0f;
    float x = (float) margin;
    int index = 0;
    sections.clear();
    for (const auto n : perSection)
    {
        if (notesLarge && n == 2)
            x += 8.0f;                                      // clear of the notes
        const auto left = x;
        for (int i = 0; i < n; ++i, x += cell)
            knobs[index++]->setBounds (Rectangle<float> (x, (float) top + 28.0f, cell, 98.0f).toNearestInt());
        sections.add (Rectangle<float> (left, (float) top, x - left, 22.0f).toNearestInt());
        x += (float) gap;
    }
    formant.setBounds (sections[1].withTrimmedLeft (sections[1].getWidth() - 146).expanded (0, 1));
    vibShape.setBounds (sections[2].withTrimmedLeft (66).expanded (0, 1));

    // Large notes take the middle of the window from top to bottom. What stands left and right of it stays where it is: Retune speed, key
    // and scale, the first knobs and the output.
    for (auto* c : std::initializer_list<Component*> { &keyboard, &keySources, &voice, &quality, &formant, &vibShape })
        c->setVisible (! notesLarge);
    if (midi != nullptr)
        midi->setVisible (! notesLarge);
    for (auto* k : knobs)
        k->setVisible (! notesLarge || k->getRight() <= graphLeft || k->getX() >= graphRight - 8);
}

void MainPanel::paint (Graphics& g)
{
    using namespace layout;
    fillBody (g, *this);
    g.setColour (theme().strip);
    g.fillRect (0, heroBottom, notesLarge ? graphLeft : width, stripBottom - heroBottom);

    g.setFont (fonts->regular (13.0f));
    g.setColour (theme().muted);
    const auto labelFor = [&] (const Component& c, const char* text, int w)
    {
        g.drawText (text, Rectangle<int> (c.getX() - w - 8, c.getY(), w, c.getHeight()), w > 40 ? Justification::centredRight : Justification::centredLeft, false);
    };
    labelFor (key, "Key", 32);
    labelFor (scale, "Scale", 32);
    if (! notesLarge)
    {
        labelFor (voice, "Voice", 44);
        labelFor (quality, "Quality", 44);
    }
    if (midi != nullptr)
        labelFor (*midi, "Tune to", 48);

    static constexpr const char* titles[] { "Correction", "Pitch", "Vibrato", "Output" };
    for (int i = 0; i < sections.size(); ++i)
    {
        const auto& s = sections.getReference (i);
        if (notesLarge && (i == 1 || i == 2))
            continue;
        g.setColour (theme().text);
        g.setFont (fonts->medium (14.0f));
        g.drawText (titles[i], s.withTrimmedLeft (5), Justification::centredLeft, false);
        if (i > 0 && ! notesLarge)
        {
            g.setColour (theme().line);
            g.fillRect (s.getX() - 10, s.getY() + 2, 1, 122);
        }
    }
}

//======================================================================================================
Editor::Editor (Processor& p)
    : AudioProcessorEditor (p), sgProcessor (p), panel (p),
      vblank (this, [this] (double seconds) { onFrame (seconds); })
{
    appearance->load();
    look.themeChanged (*this);
    const auto saved = p.editorSize();
    ready = true;
    panel.attachTo (*this, saved);
    setLookAndFeel (&look);          // after the panel: only components that are already inside are told about it

    appearance->addChangeListener (this);
    p.uiChanges.addChangeListener (this);
    p.undoManager.addChangeListener (this);
    startTimerHz (10);
}

Editor::~Editor()
{
    stopTimer();
    sgProcessor.undoManager.removeChangeListener (this);
    sgProcessor.uiChanges.removeChangeListener (this);
    appearance->removeChangeListener (this);
    setLookAndFeel (nullptr);
}

void Editor::changeListenerCallback (ChangeBroadcaster* source)
{
    if (source == &appearance.get())
        look.themeChanged (*this);
    else
        panel.refresh();
}

void Editor::paint (Graphics& g)   { g.fillAll (theme().body); }

void Editor::resized()
{
    panel.fit (*this);
    if (ready)
        sgProcessor.setEditorSize (getWidth(), getHeight());
}

void Editor::onFrame (double seconds)
{
    if (seconds - lastFrame < 0.012 || ! isShowing())    // 120 Hz displays: every second frame is enough
        return;
    lastFrame = seconds;
    panel.frame (seconds);
}
} // namespace ovt::ui
