#include "NoteBar.h"

namespace ovt::ui
{
using namespace juce;

NoteValue::NoteValue (const String& name, const String& tip)
    : Slider (LinearHorizontal, NoTextBox),
      clear ({}, name + " as the main knob", "Uses the main knob again. Double-click does the same.", PushButton::Style::quiet)
{
    setName (name);
    setTitle ("Note " + name.toLowerCase());
    setTooltip (tip);
    setWantsKeyboardFocus (true);
    setMouseClickGrabsKeyboardFocus (false);
    setRepaintsOnMouseActivity (true);
    textFromValueFunction = [this] (double) { return valueText(); };

    Path cross;
    cross.startNewSubPath (0.1f, 0.1f);
    cross.lineTo (0.9f, 0.9f);
    cross.startNewSubPath (0.9f, 0.1f);
    cross.lineTo (0.1f, 0.9f);
    clear.setIcon (cross, 7.0f, true);
    clear.onClick = [this] { reset(); };
    addChildComponent (clear);
}

String NoteValue::valueText() const
{
    if (! state.available)
        return "as sung";
    if (! state.same)
        return "different";
    return state.isSet && words != nullptr ? words (state.value) : String ("as main knob");
}

void NoteValue::setState (const State& s)
{
    if (s == state)
        return;
    state = s;
    setValue (s.value, dontSendNotification);
    setEnabled (s.available);
    clear.setVisible (s.available && (s.isSet || ! s.same));
    repaint();
}

void NoteValue::resized()   { clear.setBounds (getWidth() - 18, 0, 18, 17); }

void NoteValue::paint (Graphics& g)
{
    const auto& t = theme();
    const auto alpha = state.available ? 1.0f : 0.5f;
    auto area = getLocalBounds().toFloat();
    const auto top = area.removeFromTop (17.0f), foot = area.removeFromBottom (16.0f);

    g.setFont (fonts->regular (13.0f));
    g.setColour ((isMouseOverOrDragging() ? t.text : t.muted).withMultipliedAlpha (alpha));
    g.drawText (getName(), top, Justification::centredLeft, false);

    const auto handleHeight = jlimit (14.0f, 22.0f, area.getHeight() - 9.0f);
    const auto line = area.withSizeKeepingCentre (area.getWidth(), 4.0f);
    g.setColour (t.track.withMultipliedAlpha (alpha));
    g.fillRoundedRectangle (line, 2.0f);
    const auto xOf = [&] (double value) { return line.getX() + 4.0f + (float) valueToProportionOfLength (value) * (line.getWidth() - 8.0f); };
    const auto x = xOf (getValue());
    const auto zero = getMinimum() < 0.0 ? xOf (0.0) : line.getX();
    const auto known = state.isSet && state.same && state.available;
    if (known)
    {
        g.setColour (t.accent);
        g.fillRoundedRectangle (Rectangle<float>::leftTopRightBottom (jmin (x, zero), line.getY(), jmax (x, zero), line.getBottom()), 2.0f);
    }
    if (getMinimum() < 0.0)
    {
        g.setColour (t.muted.withMultipliedAlpha (alpha));
        g.fillRect (Rectangle<float> (1.5f, 9.0f).withCentre ({ zero, line.getCentreY() }));
    }
    if (state.same && state.available)
    {
        const auto handle = Rectangle<float> (0.5f * handleHeight, handleHeight).withCentre ({ x, line.getCentreY() });
        g.setColour (known ? t.text : t.muted);
        if (known)
            g.fillRoundedRectangle (handle, 2.0f);
        else
        {
            g.setColour (t.body);
            g.fillRoundedRectangle (handle, 2.0f);
            g.setColour (t.muted);
            g.drawRoundedRectangle (handle.reduced (0.6f), 2.0f, 1.2f);
        }
    }

    g.setColour ((known || ! state.same ? t.text : t.muted).withMultipliedAlpha (alpha));
    g.drawText (valueText(), foot, Justification::centredLeft, false);

    if (showsFocus (*this))
        drawFocus (g, area.withSizeKeepingCentre (area.getWidth(), handleHeight + 6.0f), 3.0f);         // round the slider, clear of the words
}

void NoteValue::begin()
{
    if (! std::exchange (active, true))
        NullCheckedInvocation::invoke (onBegin);
}

void NoteValue::finish()
{
    stopTimer();
    if (std::exchange (active, false))
        NullCheckedInvocation::invoke (onFinish);
}

void NoteValue::reset()
{
    if (! state.available || (! state.isSet && state.same))
        return;
    dragging = false;
    begin();
    NullCheckedInvocation::invoke (onReset);
    finish();
}

void NoteValue::mouseDown (const MouseEvent& e)
{
    finish();
    dragging = state.available && ! e.mods.isPopupMenu();
    position = valueToProportionOfLength (getValue());
    lastX = e.position.x;
}

void NoteValue::mouseDrag (const MouseEvent& e)
{
    if (! dragging)
        return;
    const auto moved = (double) (e.position.x - lastX);
    lastX = e.position.x;
    if (exactlyEqual (moved, 0.0))
        return;
    begin();
    position = jlimit (0.0, 1.0, position + moved / (double) jmax (1, getWidth() - 8) * (e.mods.isShiftDown() ? 0.1 : 1.0));
    setValue (proportionOfLengthToValue (position), sendNotificationSync);
}

void NoteValue::mouseUp (const MouseEvent&)
{
    dragging = false;
    finish();
}

void NoteValue::mouseDoubleClick (const MouseEvent&)   { reset(); }

void NoteValue::nudge (double proportion)
{
    begin();
    setValue (proportionOfLengthToValue (jlimit (0.0, 1.0, valueToProportionOfLength (getValue()) + proportion)), sendNotificationSync);
    startTimer (500);
}

void NoteValue::mouseWheelMove (const MouseEvent& e, const MouseWheelDetails& wheel)
{
    if (! state.available || dragging || e.mods.isAnyMouseButtonDown() || wheel.isInertial)
        return;
    const auto delta = (double) (std::abs (wheel.deltaX) > std::abs (wheel.deltaY) ? -wheel.deltaX : wheel.deltaY) * (wheel.isReversed ? -1.0 : 1.0);
    if (std::abs (delta) > 0.0)
        nudge (delta * (e.mods.isShiftDown() ? 0.015 : 0.15));
}

bool NoteValue::keyPressed (const KeyPress& key)
{
    if (! state.available || key.getModifiers().isCommandDown() || key.getModifiers().isAltDown())
        return false;
    const auto code = key.getKeyCode();
    const auto step = key.getModifiers().isShiftDown() ? 0.01 : 0.05;
    if (code == KeyPress::rightKey || code == KeyPress::upKey)            { nudge (step); return true; }
    if (code == KeyPress::leftKey || code == KeyPress::downKey)           { nudge (-step); return true; }
    if (code == KeyPress::deleteKey || code == KeyPress::backspaceKey)    { reset(); return true; }
    return false;
}

//======================================================================================================
NoteBar::NoteBar (Processor& p, NoteArea& a)
    : processor (p), area (a),
      nearest ("Nearest note", "To nearest note", "Puts each selected note exactly on the nearest note of the key and scale."),
      asSung ("As sung", "As sung", "Leaves the selected notes as they were sung, without correction."),
      automatic ("Follow scale", "Follow scale", "Takes back everything set by hand: the note follows the key and scale again. Double-click on a note or the Delete key does the same."),
      retune ("Retune speed", "How fast the selected notes are tuned. Robot is on the left, Natural on the right. Double-click to use the main knob."),
      vibrato ("Vibrato", "Calms (left) or exaggerates (right) the vibrato in the selected notes, on top of the Natural knob. Double-click to use only the knob.")
{
    nearest.onClick = [this] { area.toNearestNote(); };
    asSung.onClick = [this] { area.asSung(); };
    automatic.onClick = [this] { area.backToAutomatic(); };

    const auto range = processor.apvts.getParameterRange (id::retune);
    retune.setNormalisableRange ({ 0.0, 400.0, [range] (double, double, double x) { return (double) range.convertFrom0to1 (jlimit (0.0f, 1.0f, (float) x)); },
                                               [range] (double, double, double v) { return (double) range.convertTo0to1 (jlimit (0.0f, 400.0f, (float) v)); },
                                               [] (double, double, double v) { return jlimit (0.0, 400.0, v < 10.0 ? std::round (v * 10.0) * 0.1 : std::round (v)); } });
    vibrato.setNormalisableRange ({ -100.0, 100.0, 1.0 });
    retune.words = [] (double v) { return (v < 9.95 && v > 0.0 ? String (v, 1) : String (roundToInt (v))) + " ms"; };
    vibrato.words = [] (double v) { return (v > 0.0 ? "+" : "") + String (roundToInt (v)) + "%"; };

    for (auto* v : { &retune, &vibrato })
        v->onBegin = [this] { area.beginSetting(); };
    retune.onValueChange = [this] { area.setRetune ((float) retune.getValue()); };
    retune.onReset = [this] { area.setRetune (-1.0f); };
    retune.onFinish = [this] { area.endSetting ("Note retune speed"); };
    vibrato.onValueChange = [this] { area.setVibrato ((float) vibrato.getValue() * 0.01f); };
    vibrato.onReset = [this] { area.setVibrato (0.0f); };
    vibrato.onFinish = [this] { area.endSetting ("Note vibrato"); };

    for (auto* c : std::initializer_list<Component*> { &nearest, &asSung, &automatic, &retune, &vibrato })
        addAndMakeVisible (c);
    setTitle ("Selected notes");
}

void NoteBar::refresh()
{
    const auto& s = area.selection();
    if (s.count == 0)
        return;

    nearest.setEnabled (! s.allOnNotes);
    asSung.setEnabled (! s.allAsSung);
    automatic.setEnabled (! s.allAutomatic);
    retune.setState ({ s.retuneMs >= 0.0f, s.sameRetune, ! s.allAsSung, (double) (s.retuneMs >= 0.0f ? s.retuneMs : processor.parameter (id::retune)) });
    vibrato.setState ({ std::abs (s.vibrato) > 0.0005f, s.sameVibrato, ! s.allAsSung, 100.0 * (double) s.vibrato });

    String newName, newOctave, newState;
    if (s.count == 1)
    {
        const auto note = roundToInt (s.pitch), cents = roundToInt (100.0f * (s.pitch - (float) roundToInt (s.pitch)));
        newName = noteName (note, false);
        newOctave = noteName (note, true).substring (newName.length());
        const auto offset = (cents > 0 ? "+" : "") + String (cents) + (std::abs (cents) == 1 ? " cent" : " cents");
        newState = s.mode == NoteMode::asSung ? String ("As sung") : s.mode == NoteMode::automatic ? String ("Follows the scale") : cents == 0 ? String ("Set by hand") : offset;
    }
    else
    {
        newName = String (s.count);
        newState = "notes selected";
    }
    if (newName != name || newOctave != octave || newState != state)
    {
        name = newName;
        octave = newOctave;
        state = newState;
        repaint();
    }
}

void NoteBar::resized()
{
    const auto tall = getHeight() > 380;                        // beside the large view: more to grab
    auto r = getLocalBounds().withTrimmedLeft (12).withTrimmedRight (20).withTrimmedTop (tall ? 80 : 74);
    for (auto* b : { &nearest, &asSung, &automatic })
    {
        b->setBounds (r.removeFromTop (tall ? 34 : 25));
        r.removeFromTop (tall ? 6 : 4);
    }
    r.removeFromTop (tall ? 18 : 9);
    retune.setBounds (r.removeFromTop (tall ? 70 : 56));
    r.removeFromTop (tall ? 18 : 9);
    vibrato.setBounds (r.removeFromTop (tall ? 70 : 56));
}

void NoteBar::paint (Graphics& g)
{
    fillBody (g, *this);
    const auto left = (float) nearest.getX();
    const auto large = fonts->display (octave.isEmpty() ? 44.0f : 50.0f), small = fonts->display (24.0f);
    constexpr int foot = 48;
    g.setColour (theme().text);
    g.setFont (large);
    g.drawSingleLineText (name, roundToInt (left), foot);
    g.setColour (theme().muted);
    g.setFont (small);
    g.drawSingleLineText (octave, roundToInt (left + GlyphArrangement::getStringWidth (large, name) + 3.0f), foot);
    g.setFont (fonts->regular (13.0f));
    g.setColour (theme().text);
    g.drawText (state, Rectangle<float> (left, 52.0f, (float) getWidth() - left, 18.0f), Justification::centredLeft, false);
}
} // namespace ovt::ui
