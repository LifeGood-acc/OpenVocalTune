#include "Panels.h"

namespace ovt::ui
{
using namespace juce;

RetuneKnob::RetuneKnob (RangedAudioParameter& p)
    : Knob (p, "Retune speed", "How quickly the voice is pulled onto the note. 0 ms snaps at once. For the robot effect set Transition to 0 ms as well. "
                               "Up to 50 ms sounds tight, higher values keep the natural movement of the voice.")
{
    getProperties().set ("textSize", 21.0);
    setTextBoxStyle (TextBoxBelow, false, 96, 28);
}

void RetuneKnob::paint (Graphics& g)
{
    auto area = getLocalBounds().toFloat();
    const auto bottomRow = area.removeFromBottom ((float) getTextBoxHeight());

    g.setFont (fonts->medium (15.0f));
    g.setColour (theme().text);
    g.drawText (getName(), area.removeFromTop (22.0f), Justification::centred, false);

    g.setFont (fonts->regular (13.0f));
    g.setColour (theme().muted);
    g.drawText ("Robot", bottomRow, Justification::centredLeft, false);
    g.drawText ("Natural", bottomRow, Justification::centredRight, false);

    const auto& t = theme();
    constexpr float ring = 8.0f;
    const auto radius = jmin (area.getWidth() * 0.5f - 12.0f, (area.getHeight() - 14.0f) * 0.5f);
    const Point<float> c (area.getCentreX(), area.getY() + radius + 10.0f);
    const auto angle = startAngle + (float) valueToProportionOfLength (getValue()) * (endAngle - startAngle);
    paintArc (g, c, radius, ring, startAngle, angle, false, isActive(), 1.0f);

    // The cap is the frame of a small round screen
    const auto cap = radius - ring * 0.5f - 6.0f;
    const auto face = t.knobStyle == KnobStyle::machined || t.knobStyle == KnobStyle::solid ? cap - 9.0f : cap;
    const auto faceArea = Rectangle<float> (face * 2.0f, face * 2.0f).withCentre (c);
    paintCap (g, Rectangle<float> (cap * 2.0f, cap * 2.0f).withCentre (c), isActive(), 1.0f);
    g.setColour (t.display);
    g.fillEllipse (faceArea.reduced (1.2f));

    if (face < cap)
    {
        g.setColour (t.pointer);
        g.drawLine (Line<float> (c.getPointOnCircumference (face + 0.5f, angle), c.getPointOnCircumference (cap - 0.5f, angle)), 4.0f);
    }
    else
    {
        g.setColour (t.text);
        g.drawLine (Line<float> (c.getPointOnCircumference (radius - ring * 0.5f - 3.0f, angle), c.getPointOnCircumference (radius + ring * 0.5f + 3.0f, angle)), 3.5f);
    }

    // Step response
    {
        Graphics::ScopedSaveState state (g);
        Path clip;
        clip.addEllipse (faceArea.reduced (1.0f));
        g.reduceClipRegion (clip);

        const auto low = c.y + face * 0.36f, high = c.y - face * 0.36f, onset = c.x - face * 0.42f;
        const auto right = c.x + face;
        const auto msPerPixel = 260.0f / (right - onset);
        const auto tau = (float) getValue();

        g.setColour (t.sung.withAlpha (0.65f));
        Path sung;
        sung.startNewSubPath (faceArea.getX(), low);
        sung.lineTo (onset, low);
        sung.lineTo (onset, high);
        sung.lineTo (right, high);
        g.strokePath (sung, PathStrokeType (1.5f));

        Path tuned;
        tuned.startNewSubPath (faceArea.getX(), low);
        tuned.lineTo (onset, low);
        if (tau < 1.0f)
            tuned.lineTo (onset, high);
        for (float x = onset + 1.0f; x < right; x += 1.5f)
            tuned.lineTo (x, high + (low - high) * std::exp (-(x - onset) * msPerPixel / jmax (0.3f, tau)));
        g.setColour (t.corrected);
        g.strokePath (tuned, PathStrokeType (3.0f, PathStrokeType::mitered, PathStrokeType::butt));
    }

    if (showsFocus (*this))
        drawFocus (g, getLocalBounds().toFloat(), 4.0f);
}

//======================================================================================================
Readout::Readout()
{
    setOpaque (true);
    setTitle ("Current note");
    setTooltip ("The note the voice is tuned to, and how many cents the singing is above or below it. C3 is middle C.");
}

void Readout::update (const TracePoint& p, double now)
{
    const auto dt = jlimit (0.0, 0.1, now - lastTime);
    lastTime = now;
    const auto voiced = p.detectedMidi >= 0.0f;
    if (voiced)
        lastVoiced = now;

    // Hold the last note for a moment, so that consonants do not make the display flicker
    const auto target = voiced ? roundToInt (p.targetMidi >= 0.0f ? p.targetMidi : p.detectedMidi) : (now - lastVoiced < 0.6 ? note : -1);
    auto changed = target != note;

    if (voiced)
    {
        const auto wanted = jlimit (-200.0f, 200.0f, 100.0f * (p.detectedMidi - (float) target));
        cents = changed ? wanted : cents + (wanted - cents) * (float) (1.0 - std::exp (-dt * 12.0));
    }
    note = target;

    if (changed || now - lastText > 0.12)                        // numbers that change faster cannot be read
    {
        lastText = now;
        const auto rounded = roundToInt (cents);
        if (changed || rounded != textCents)
        {
            textCents = rounded;
            text = note < 0 ? String() : (std::abs (rounded) < 3 ? String ("In tune") : String (std::abs (rounded)) + (std::abs (rounded) >= 200 ? "+" : "") + (rounded > 0 ? " cents sharp" : " cents flat"));
            changed = true;
        }
    }

    if (changed || (note >= 0 && std::abs (cents - drawnCents) > 0.7f))
    {
        drawnCents = cents;
        repaint();
    }
}

void Readout::paint (Graphics& g)
{
    fillBody (g, *this);
    auto area = getLocalBounds().toFloat();
    const auto noteArea = area.removeFromTop (92.0f).withTrimmedTop (14.0f);

    if (note >= 0)
    {
        const auto large = fonts->display (70.0f), small = fonts->display (32.0f);
        const auto name = noteName (note, false), octave = noteName (note, true).substring (name.length());
        const auto nameWidth = GlyphArrangement::getStringWidth (large, name), octaveWidth = GlyphArrangement::getStringWidth (small, octave);
        const auto x = noteArea.getCentreX() - (nameWidth + octaveWidth + 3.0f) * 0.5f;
        g.setColour (theme().text);
        g.setFont (large);
        g.drawSingleLineText (name, roundToInt (x), roundToInt (noteArea.getBottom() - 16.0f));
        g.setColour (theme().muted);
        g.setFont (small);
        g.drawSingleLineText (octave, roundToInt (x + nameWidth + 3.0f), roundToInt (noteArea.getBottom() - 16.0f));
    }
    else
    {
        g.setColour (theme().line);
        g.fillRoundedRectangle (noteArea.withSizeKeepingCentre (26.0f, 3.0f), 1.5f);
    }

    g.setFont (fonts->regular (13.0f));
    g.setColour (std::abs (textCents) < 3 ? theme().accentText : theme().text);
    g.drawText (text, area.removeFromTop (18.0f), Justification::centred, false);

    // Vertical like the graph: up is sharp
    const auto meter = area.reduced (0.0f, 22.0f).withTrimmedBottom (2.0f);
    const auto x = meter.getCentreX() + 6.0f;
    const auto yOf = [&] (float c) { return jmap (jlimit (-100.0f, 100.0f, c), 100.0f, -100.0f, meter.getY(), meter.getBottom()); };

    for (int c = -100; c <= 100; c += 10)
    {
        const auto major = c % 50 == 0;
        g.setColour (c == 0 ? theme().accent : (major ? theme().muted : theme().line));
        const auto length = c == 0 ? 26.0f : (major ? 16.0f : 9.0f);
        g.fillRect (Rectangle<float> (length, c == 0 ? 2.0f : 1.0f).withCentre ({ x, yOf ((float) c) }));
        if (major)
        {
            g.setColour (theme().muted);
            g.setFont (fonts->regular (12.0f));
            g.drawText (c > 0 ? "+" + String (c) : String (c), Rectangle<float> (38.0f, 14.0f).withCentre ({ x - 38.0f, yOf ((float) c) }),
                        Justification::centredRight, false);
        }
    }

    if (note >= 0)
    {
        const auto y = yOf (cents);
        g.setColour (theme().accent.withAlpha (0.45f));
        g.fillRect (Rectangle<float>::leftTopRightBottom (x - 3.0f, jmin (y, yOf (0.0f)), x + 3.0f, jmax (y, yOf (0.0f))));
        Path pointer;
        pointer.addTriangle (x + 9.0f, y, x + 21.0f, y - 6.5f, x + 21.0f, y + 6.5f);
        g.setColour (theme().text);
        g.fillPath (pointer);
        g.fillRect (Rectangle<float> (18.0f, 2.0f).withCentre ({ x + 2.0f, y }));
    }
}

//======================================================================================================
KeySources::KeySources (Processor& p)
    : processor (p),
      apply ("Apply", "Apply key from voice", "Sets Key and Scale to what the singing suggests. For a finished beat, OVT Key on the beat's track is more reliable."),
      reset ({}, "Listen to the voice again", "Forgets what has been sung so far and listens again. Use it when the song changes key."),
      useSent ({}, "Use key from OVT Key", "Sets Key and Scale to the key that OVT Key found in the beat.")
{
    Path again;                              // circular arrow
    again.addCentredArc (0.5f, 0.5f, 0.42f, 0.42f, 0.0f, 0.9f, MathConstants<float>::twoPi, true);
    again.startNewSubPath (0.22f, -0.06f);
    again.lineTo (0.5f, 0.08f);
    again.lineTo (0.34f, 0.34f);
    reset.setIcon (again, 13.0f, true);

    addAndMakeVisible (apply);
    addAndMakeVisible (reset);
    addChildComponent (useSent);
    apply.onClick = [this]
    {
        const auto e = estimate;
        processor.performEdit ("Apply key from voice", [this, e]
        {
            processor.setParameter (id::key, (float) e.key);
            processor.setParameter (id::scale, (float) (int) e.scale);
        });
    };
    reset.onClick = [this] { processor.requestKeyReset(); };
    useSent.onClick = [this] { processor.useSentKey(); refresh(); };
    refresh();
}

namespace
{
constexpr float likelyKey = 0.5f, veryLikelyKey = 0.8f;

// "" for the last minute. Keys are on offer for twelve hours, so hours are enough.
String ageOf (int64 sentAtMs)
{
    const auto minutes = (Time::currentTimeMillis() - sentAtMs) / 60000;
    return minutes < 1 ? String() : (minutes < 60 ? String (minutes) + " min ago" : String (minutes / 60) + " h ago");
}

String nameOfKey (int key, Scale scale)
{
    return scale == Scale::major || scale == Scale::naturalMinor ? keyName (key, scale == Scale::naturalMinor)
                                                                 : noteName (key, false) + " " + String (scaleName (scale)).toLowerCase();
}
}

void KeySources::refresh()
{
    const auto e = processor.keyEstimate();
    // Calibrated on singing, see VoiceKey.h: 0.5 = right in 4 of 5 cases, from there on Auto uses it, too. 0.8 = right in 9 of 10.
    const auto level = ! (e.confidence > 0.0f) ? 0 : (e.confidence < likelyKey ? 1 : (e.confidence < veryLikelyKey ? 2 : 3));

    KeyMessage message;
    const auto exists = processor.sentKey (message);
    const auto inUse = exists && processor.isUsingSentKey();
    const auto age = exists ? ageOf (message.sentAtMs) : String();

    if (certainty == level && e.key == estimate.key && e.scale == estimate.scale
        && exists == hasSent && inUse == usesSent && message.sentAtMs == sent.sentAtMs && age == sentAge)
        return;

    estimate = e;
    certainty = level;
    sent = message;
    usesSent = inUse;
    sentAge = age;
    apply.setEnabled (level > 0);
    useSent.setEnabled (exists && ! inUse);
    useSent.setText (inUse ? "In use" : "Use");
    useSent.setVisible (exists);
    if (hasSent != exists)
    {
        hasSent = exists;
        resized();
    }
    repaint();
}

void KeySources::paint (Graphics& g)
{
    const auto column = [&] (Rectangle<float> area, const String& source, const String& name, const String& note, bool quiet)
    {
        g.setFont (fonts->regular (13.0f));
        g.setColour (theme().muted);
        g.drawFittedText (source, area.removeFromTop (16.0f).toNearestInt(), Justification::centredLeft, 1, 0.85f);
        const auto nameArea = area.removeFromTop (25.0f);
        g.setColour (theme().text);
        g.setFont (quiet ? fonts->regular (13.5f) : fonts->display (22.0f));
        g.drawText (name, nameArea, Justification::centredLeft, false);
        g.setFont (fonts->regular (12.5f));
        g.setColour (theme().muted);
        g.drawText (note, area.removeFromTop (15.0f), Justification::centredLeft, false);
    };

    auto area = getLocalBounds().toFloat();
    const auto voiceArea = area.withRight ((float) reset.getRight());
    if (certainty > 0)
        column (voiceArea, "From voice", keyName (estimate.key, estimate.scale != Scale::major), certaintyWord (estimate.confidence, likelyKey, veryLikelyKey), false);
    else
        column (voiceArea, "From voice", "Listening...", {}, true);

    if (hasSent)
    {
        column (area.withLeft ((float) useSent.getX()), sentAge.isEmpty() ? "From beat" : "Beat, " + sentAge, nameOfKey (sent.key, (Scale) sent.scale),
                sent.setConcertA ? "A = " + String (sent.concertA, 1) + " Hz" : String ("OVT Key"), false);
    }
}

void KeySources::resized()
{
    auto row = getLocalBounds().removeFromBottom (26);
    if (hasSent)
        useSent.setBounds (row.removeFromRight ((row.getWidth() - 18) / 2));
    auto left = row.withWidth (jmin (row.getWidth() - (hasSent ? 18 : 0), 112));
    reset.setBounds (left.removeFromRight (28));
    left.removeFromRight (5);
    apply.setBounds (left);
}

//======================================================================================================
AutoButton::AutoButton() : Button ("Auto")
{
    setTitle ("Auto");
    setMouseClickGrabsKeyboardFocus (false);
    setState (false, false, 0.0f);
}

void AutoButton::setState (bool isListening, bool isInUse, float progress)
{
    const auto newPercent = isListening ? jlimit (0, 100, roundToInt (progress * 100.0f)) : 0;
    const auto caption = isListening ? (newPercent > 0 ? "Listening, " + String (newPercent) + "%" : String ("Listening"))
                                  : String (isInUse ? "Auto: listen again" : "Auto");
    if (listening == isListening && inUse == isInUse && percent == newPercent && caption == getButtonText())
        return;
    listening = isListening;
    inUse = isInUse;
    percent = newPercent;
    setTitle (isListening ? "Auto, listening. Click to cancel" : caption);
    setButtonText (caption);
    repaint();
}

void AutoButton::paintButton (Graphics& g, bool over, bool down)
{
    const auto& t = theme();
    const auto area = getLocalBounds().toFloat();
    const auto accent = down ? t.accent.darker (0.15f) : (over ? t.accent.brighter (0.15f) : t.accent);
    const auto quiet = over || down ? t.controlHi : t.control;
    g.setFont (fonts->medium (listening || inUse ? 13.5f : 15.0f));

    const auto fill = [&] (Rectangle<float> part, Colour surface, Colour ink)
    {
        Graphics::ScopedSaveState state (g);
        g.reduceClipRegion (part.getSmallestIntegerContainer());
        g.setColour (surface);
        g.fillRoundedRectangle (area, t.corner);
        g.setColour (ink);
        g.drawText (getButtonText(), area, Justification::centred, false);
    };

    if (listening)
    {
        const auto edge = std::round (area.getWidth() * (float) percent * 0.01f);
        fill (area.withLeft (edge), quiet, t.text);
        if (percent > 0)
            fill (area.withWidth (edge), t.accent, t.accentInk);
    }
    else
        fill (area, inUse ? quiet : accent, inUse ? t.text : t.accentInk);

    if (showsFocus (*this))
        drawFocus (g, area, t.corner);
}

//======================================================================================================
namespace
{
String describeVoice (const AutoResult& r)
{
    if (! voiceTypeIsKnown (r)) // too few notes: Auto left the voice type alone
        return {};

    const auto& v = r.voice;
    const auto range = r.voiceType == VoiceType::soprano ? "soprano voice" : (r.voiceType == VoiceType::lowMale ? "low male voice" : "alto or tenor voice");
    const auto text = (v.breathiness > 0.6f ? "breathy " : "") + String (range);
    return text.substring (0, 1).toUpperCase() + text.substring (1);
}

// What the style does to the vibrato that was heard. Below 15 cents there is nothing worth a word.
String describeVibrato (const AutoResult& r, AutoStyle style)
{
    const auto cents = r.voice.vibratoCents;
    if (cents < 15.0f)
        return {};
    const auto fate = style == AutoStyle::hard ? " vibrato removed" : (style == AutoStyle::modern ? " vibrato reduced" : " vibrato kept");
    return String (cents < 35.0f ? "light" : (cents < 65.0f ? "medium" : "wide")) + fate;
}
}

AutoReport::AutoReport (Processor& p)
    : processor (p),
      stop ("Cancel", "Cancel Auto", "Stops listening. Nothing is changed."),
      undo ("Undo", "Undo Auto", "Returns to the settings before this step."),
      close ({}, "Hide", "Hide this message", PushButton::Style::quiet),
      purpose ({ "Recording", "Mixing" }, { "For recording", "For mixing" },
               { "Low latency, to hear yourself tuned while you sing.", "High quality, for a voice that is recorded already." })
{
    Path cross;
    cross.startNewSubPath (0.1f, 0.1f);
    cross.lineTo (0.9f, 0.9f);
    cross.startNewSubPath (0.9f, 0.1f);
    cross.lineTo (0.1f, 0.9f);
    close.setOnScreen();
    close.setIcon (cross, 8.0f, true);

    stop.onClick  = [this] { cancel(); };
    undo.onClick  = [this] { processor.undoManager.undo(); refresh(); };
    close.onClick = [this] { visibleUntil = 0; setVisible (false); };
    purpose.attachTo (*processor.apvts.getParameter (id::quality));

    for (auto* c : std::initializer_list<Component*> { &stop, &undo, &close, &purpose })
        addChildComponent (c);
    setTitle ("Auto");
    seenPasses = processor.autoInfo().passes;          // news from before this window opened is old news
}

void AutoReport::cancel()
{
    wasListening = false;
    processor.cancelAuto();
    refresh();
}

void AutoReport::showResult (int seconds)
{
    visibleUntil = jmax (visibleUntil, Time::getMillisecondCounter() + (uint32) seconds * 1000u);
    refresh();
}

void AutoReport::refresh()
{
    const auto info = processor.autoInfo();
    const auto listening = processor.autoListening();
    const auto now = Time::getMillisecondCounter();

    if (listening && ! wasListening)
    {
        listeningSince = now;
        visibleUntil = 0;
    }
    const auto finished = info.passes != seenPasses;                 // not raised by a cancel or a session that was loaded
    const auto latestStep = processor.undoManager.getTimeOfUndoTransaction();
    seenPasses = info.passes;
    wasListening = listening;
    if (finished)
    {
        justHeard = true;
        // Without a step of its own the pass must not offer to undo an earlier one of Auto
        changedNothing = ! processor.canUndoAuto() || latestStep == stepBefore;
        foreignStep = changedNothing ? latestStep : Time();
        visibleUntil = now + 60000u;
    }

    stepBefore = latestStep;
    update (info, listening);

    if (! listening && isMouseOver (true))
        visibleUntil = visibleUntil > 0 ? jmax (visibleUntil, now + 3000u) : 0;                      // do not vanish under the hand
    const auto show = listening || (info.active && now < visibleUntil);
    if (! show)
        justHeard = latencyNews = false;
    stop.setVisible (listening);
    undo.setVisible (! listening);
    // The switch in this bar makes steps of its own, and they are taken back first
    const auto& history = processor.undoManager;
    const auto switched = history.canUndo() && history.getUndoDescription() == processor.apvts.getParameter (id::quality)->getName (64);
    undo.setEnabled ((processor.canUndoAuto() || switched) && latestStep != foreignStep);
    undo.setTooltip (undo.isEnabled() ? (switched ? "Takes back the change of Quality. Click again for the step before." : "Returns to the settings before this step.") : justHeard && changedNothing ? "Listening again changed nothing, so there is nothing to undo." : "You have changed something else since. The arrow in the top bar undoes step by step.");
    close.setVisible (! listening);
    purpose.setVisible (! listening);

    place();
    if (show != isVisible())
        setVisible (show);
    if (finished)
        if (auto* handler = getAccessibilityHandler())
            handler->postAnnouncement (headline + ". " + hint, AccessibilityHandler::AnnouncementPriority::medium);
}

void AutoReport::update (const Processor::AutoInfo& info, bool listening)
{
    const auto result = processor.autoResult();
    auto newHeadline = headline, newHint = hint;

    // Built from what holds now, so it is right for either slot and after a session was opened. After changes by hand only the voice
    // is certain: where the current key came from is not known any more.
    if (! info.active)
        sentence.clear();
    else
    {
        const auto name = nameOfKey (roundToInt (processor.parameter (id::key)), (Scale) roundToInt (processor.parameter (id::scale)));
        const auto key = info.edited ? String()
                       : info.key == Processor::AutoKey::fromBeat ? name + " from your beat"
                       : info.key == Processor::AutoKey::fromVoice ? name + " from your singing" : "your key " + name + " kept";
        StringArray parts;
        if (info.canChangeStyle)
            parts.add (describeVoice (result));
        parts.add (key);
        if (info.canChangeStyle && ! info.edited)
            parts.add (describeVibrato (result, info.style));
        parts.removeEmptyStrings();
        sentence = parts.joinIntoString (", ");
        sentence = sentence.substring (0, 1).toUpperCase() + sentence.substring (1);
    }

    if (listening)
    {
        const auto waited = Time::getMillisecondCounter() - listeningSince;
        newHeadline = result.progress > 0.0f ? "Auto is listening to your voice" : "Auto is waiting for your voice";
        newHint = result.progress > 0.0f ? "Keep going. Different notes and a few long ones help most."
                                         : (waited > 10000u ? "Nothing heard yet. Is playback running, and does the voice reach this track?"
                                                            : "Sing, or play the vocal track without the beat.");
    }
    else if (info.active)
    {
        newHeadline = sentence.isNotEmpty() ? sentence : "Set by Auto";
        if (info.edited)
            newHint = String ("Set by Auto, then changed by hand.") + (info.canChangeStyle ? " Click the style to bring Auto back." : "");
        else if (justHeard && result.confidence < 0.5f)
            newHint = "The voice was hard to read. A longer or clearer passage gives a surer result.";
        else if (justHeard && keyHint (info).isNotEmpty())
            newHint = keyHint (info);
        else if (justHeard && changedNothing)
            newHint = "Everything was set like that already.";
        else
            newHint = "Too much or too little? Switch the style, without singing again.";
    }

    const auto newProgress = listening ? result.progress : 0.0f;
    if (newHeadline != headline || newHint != hint || std::abs (newProgress - progress) > 0.001f)
    {
        headline = newHeadline;
        hint = newHint;
        progress = newProgress;
        setTitle (headline);
        setDescription (hint);
        repaint();
    }
}

// Where a better key can come from, if there is something to say about it
String AutoReport::keyHint (const Processor::AutoInfo& info) const
{
    if (info.key == Processor::AutoKey::fromBeat)
        return {};

    // Not taken over by itself, because it is old or Key Link is off
    KeyMessage sent;
    if (processor.sentKey (sent) && ! processor.isUsingSentKey())
    {
        const auto age = ageOf (sent.sentAtMs);
        return "Your beat was " + nameOfKey (sent.key, (Scale) sent.scale) + (age.isEmpty() ? String (" just now") : " " + age) + ". If it is the same one, press Use below.";
    }
    return info.key == Processor::AutoKey::kept ? String ("The singing did not reveal the key. OVT Key on the beat can find it.") : String();
}

void AutoReport::setAnchor (Rectangle<int> graphArea)
{
    anchor = graphArea;
    place();
}

void AutoReport::setLatencyNews (bool isNews)
{
    if (latencyNews == isNews)
        return;
    latencyNews = isNews;
    place();
    repaint();
    if (isNews)
        if (auto* handler = getAccessibilityHandler())
            handler->postAnnouncement (latencyText, AccessibilityHandler::AnnouncementPriority::medium);
}

void AutoReport::place()
{
    setBounds (anchor.reduced (8).removeFromBottom (latencyNews ? 96 : 72));
}

void AutoReport::resized()
{
    const auto rows = getLocalBounds().withHeight (72).reduced (8, 7);
    auto top = rows.withHeight (26), bottom = rows.withTop (rows.getBottom() - 26);
    stop.setBounds (top.withTrimmedLeft (top.getWidth() - 66));
    close.setBounds (top.removeFromRight (26));
    top.removeFromRight (4);
    undo.setBounds (top.removeFromRight (54));
    purpose.setBounds (bottom.removeFromRight (156));
}

void AutoReport::paint (Graphics& g)
{
    const auto& t = theme();
    const auto area = getLocalBounds().toFloat();
    g.setColour (t.display);
    g.fillRoundedRectangle (area, 4.0f);

    if (progress > 0.0f)
    {
        Graphics::ScopedSaveState state (g);
        g.reduceClipRegion (getLocalBounds().removeFromBottom (4));
        g.setColour (t.displayLine);
        g.fillRoundedRectangle (area, 4.0f);
        g.setColour (t.corrected);
        g.fillRect (area.withWidth (area.getWidth() * progress));
    }
    g.setColour (t.displayMuted.withAlpha (0.7f));
    g.drawRoundedRectangle (area.reduced (0.5f), 4.0f, 1.0f);

    const auto text = area.withHeight (72.0f).reduced (14.0f, 7.0f);
    if (latencyNews)
    {
        g.setColour (t.displayLine);
        g.fillRect (text.withY (71.0f).withHeight (1.0f));
        g.setColour (t.displayText);
        g.setFont (fonts->regular (13.0f));
        g.drawText (latencyText, text.withY (71.0f).withHeight (23.0f), Justification::centredLeft, true);
    }
    g.setColour (t.displayText);
    g.setFont (fonts->medium (14.0f));
    g.drawFittedText (headline, text.withHeight (26.0f).withRight ((float) (stop.isVisible() ? stop : undo).getX() - 10.0f).toNearestInt(), Justification::centredLeft, 1, 0.85f);
    g.setColour (t.displayMuted);
    g.setFont (fonts->regular (13.0f));
    g.drawFittedText (hint, text.withTop (text.getBottom() - 26.0f).withRight (purpose.isVisible() ? (float) purpose.getX() - 10.0f : text.getRight()).toNearestInt(), Justification::centredLeft, 1, 0.85f);
}

//======================================================================================================
PresetBar::PresetBar (Processor& p)
    : processor (p),
      previous ({}, "Previous preset", "Previous preset"),
      name ({}, "Preset", "Choose a preset, save your own or delete one."),
      next ({}, "Next preset", "Next preset"),
      save ("Save", "Save preset", "Saves the current settings as your own preset."),
      yes ({}, "Confirm", {}),
      no ("Cancel", "Cancel", {})
{
    const auto arrow = [] (bool left)
    {
        Path path;
        path.startNewSubPath (left ? 0.68f : 0.32f, 0.15f);
        path.lineTo (left ? 0.32f : 0.68f, 0.5f);
        path.lineTo (left ? 0.68f : 0.32f, 0.85f);
        return path;
    };
    previous.setIcon (arrow (true), 13.0f, true);
    next.setIcon (arrow (false), 13.0f, true);
    name.setTextJustification (Justification::centredLeft);

    previous.onClick = [this] { processor.stepPreset (-1); refresh(); };
    next.onClick     = [this] { processor.stepPreset (1); refresh(); };
    name.onClick     = [this] { showMenu(); };
    save.onClick     = [this] { if (mode == Mode::naming) commitName(); else startNaming(); };
    yes.onClick      = [this] { confirm(); };
    no.onClick       = [this] { setMode (Mode::browse); };

    editor.setTitle ("Preset name");
    editor.setFont (fonts->regular (13.5f));
    editor.setIndents (8, 6);
    editor.setSelectAllWhenFocused (true);
    editor.setInputRestrictions (60);
    editor.addListener (this);

    for (auto* c : std::initializer_list<Component*> { &previous, &name, &next, &save, &yes, &no, &editor })
        addChildComponent (c);
    setMode (Mode::browse);
    refresh();
}

void PresetBar::refresh()
{
    name.setText (processor.currentPresetName() + (processor.isPresetModified() ? " (edited)" : ""));
}

void PresetBar::setMode (Mode m)
{
    const auto hadFocus = hasKeyboardFocus (true);
    mode = m;
    const auto browse = mode == Mode::browse, naming = mode == Mode::naming;
    previous.setVisible (browse);
    name.setVisible (browse);
    next.setVisible (browse);
    save.setVisible (browse || naming);
    editor.setVisible (naming);
    yes.setVisible (mode == Mode::confirmReplace || mode == Mode::confirmDelete);
    no.setVisible (! browse);
    no.setText (mode == Mode::message ? "Close" : "Cancel");
    yes.setText (mode == Mode::confirmDelete ? "Delete" : "Replace");
    yes.setTitle (yes.getButtonText() + " preset");
    resized();
    repaint();
    if (naming)
        editor.grabKeyboardFocus();
    else if (! browse)
        no.grabKeyboardFocus();
    else if (hadFocus)
        unfocusAllComponents();     // back to the host, so that the space bar starts playback again
}

void PresetBar::startNaming()
{
    editor.setText (processor.currentPresetIsFactory() ? (processor.currentPresetName() == "Init" ? String ("My preset") : processor.currentPresetName() + " 2")
                                                       : processor.currentPresetName(), false);
    setMode (Mode::naming);
}

void PresetBar::commitName()
{
    pendingName = editor.getText().trim();
    if (! Processor::isValidPresetName (pendingName))
        showError ("Please use letters, numbers and spaces only");
    else if (processor.userPresetExists (pendingName))
    {
        question = "Replace \"" + pendingName + "\"?";
        setMode (Mode::confirmReplace);
    }
    else
    {
        const auto result = processor.saveUserPreset (pendingName);
        if (result.failed())
            showError (result.getErrorMessage());
        else
            setMode (Mode::browse);
        refresh();
    }
}

void PresetBar::confirm()
{
    const auto result = mode == Mode::confirmDelete ? processor.deleteUserPreset (pendingName) : processor.saveUserPreset (pendingName);
    if (result.failed())
        showError (result.getErrorMessage());
    else
        setMode (Mode::browse);
    refresh();
}

void PresetBar::showError (const String& message)
{
    question = message;
    setMode (Mode::message);
}

void PresetBar::showMenu()
{
    PopupMenu menu;
    const auto current = processor.currentPresetName();
    const auto isFactory = processor.currentPresetIsFactory();
    Component::SafePointer<PresetBar> safe (this);

    StringArray categories;
    for (int i = 0; i < Processor::numFactoryPresets(); ++i)
        categories.addIfNotAlreadyThere (Processor::factoryPresetCategory (i));

    // Two columns of about the same length: a category moves to the second one when most of it would lie beyond the middle
    const auto rows = [] (const String& category)
    {
        int n = 1;                                                  // the header
        for (int i = 0; i < Processor::numFactoryPresets(); ++i)
            n += Processor::factoryPresetCategory (i) == category ? 1 : 0;
        return n;
    };
    const auto middle = (Processor::numFactoryPresets() + categories.size()) / 2;
    int filled = 0;
    bool inSecondColumn = false;
    for (const auto& category : categories)
    {
        const auto needed = rows (category);
        if (! inSecondColumn && filled > 0 && filled + needed / 2 >= middle)
        {
            menu.addColumnBreak();
            inSecondColumn = true;
        }
        filled += needed;
        menu.addSectionHeader (category);
        for (int i = 0; i < Processor::numFactoryPresets(); ++i)
            if (Processor::factoryPresetCategory (i) == category)
                menu.addItem (Processor::factoryPresetName (i), true, isFactory && Processor::factoryPresetName (i) == current,
                              [safe, i] { if (safe != nullptr) { safe->processor.loadFactoryPreset (i); safe->refresh(); } });
    }

    menu.addColumnBreak();
    menu.addSectionHeader ("Your presets");
    const auto users = processor.userPresetNames();
    for (const auto& user : users)
        menu.addItem (user, true, ! isFactory && user == current, [safe, user]
        {
            if (safe == nullptr)
                return;
            const auto result = safe->processor.loadUserPreset (user);
            if (result.failed())
                safe->showError (result.getErrorMessage());
            safe->refresh();
        });
    if (users.isEmpty())
        menu.addItem ("None saved yet", false, false, nullptr);

    menu.addSeparator();
    menu.addItem ("Save as...", [safe] { if (safe != nullptr) safe->startNaming(); });
    if (! isFactory && processor.userPresetExists (current))
        menu.addItem ("Delete \"" + current + "\"", [safe, current]
        {
            if (safe == nullptr)
                return;
            safe->pendingName = current;
            safe->question = "Delete \"" + current + "\"?";
            safe->setMode (Mode::confirmDelete);
        });
    menu.addItem ("Open preset folder", []
    {
        const auto folder = Processor::userPresetDirectory();
        folder.createDirectory();
        folder.revealToUser();
    });

    menu.setLookAndFeel (&getLookAndFeel());
    menu.showMenuAsync (menuOptions (name).withMinimumWidth (name.getWidth()));
}

void PresetBar::resized()
{
    auto area = getLocalBounds();
    save.setBounds (mode == Mode::naming ? area.withTrimmedRight (72).removeFromRight (58) : area.removeFromRight (58));
    if (mode == Mode::browse)
    {
        area.removeFromRight (8);
        previous.setBounds (area.removeFromLeft (28));
        next.setBounds (area.removeFromRight (28));
        name.setBounds (area.reduced (4, 0));
        return;
    }
    area = getLocalBounds();
    no.setBounds (area.removeFromRight (66));
    area.removeFromRight (6);
    if (mode == Mode::naming)
        area.removeFromRight (64);
    else if (mode != Mode::message)
    {
        yes.setBounds (area.removeFromRight (70));
        area.removeFromRight (6);
    }
    editor.setBounds (area);
}

void PresetBar::paint (Graphics& g)
{
    if (mode == Mode::browse || mode == Mode::naming)
        return;
    g.setFont (fonts->regular (13.5f));
    g.setColour (theme().text);
    g.drawFittedText (question, getLocalBounds().withRight ((yes.isVisible() ? yes.getX() : no.getX()) - 8), Justification::centredLeft, 2, 0.85f);
}
} // namespace ovt::ui
