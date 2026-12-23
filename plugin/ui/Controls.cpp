#include "Controls.h"

namespace ovt::ui
{
using namespace juce;

void showParameterMenu (Component& source, RangedAudioParameter& parameter, std::function<void()> typeValue)
{
    PopupMenu menu;
    auto* editor = source.findParentComponentOfClass<AudioProcessorEditor>();

    menu.addItem ("Reset to default", [&parameter]
    {
        parameter.beginChangeGesture();
        parameter.setValueNotifyingHost (parameter.getDefaultValue());
        parameter.endChangeGesture();
    });

    if (typeValue)
        menu.addItem ("Type a value", [safe = Component::SafePointer<Component> (&source), typeValue] { if (safe != nullptr) typeValue(); });

    if (editor != nullptr)
        if (auto* context = editor->getHostContext())
            if (auto hostMenu = context->getContextMenuForParameter (&parameter))
            {
                auto items = hostMenu->getEquivalentPopupMenu();
                if (items.getNumItems() > 0)
                {
                    menu.addSeparator();
                    for (PopupMenu::MenuItemIterator it (items); it.next();)
                        menu.addItem (it.getItem());
                }
            }

    menu.setLookAndFeel (&source.getLookAndFeel());
    menu.showMenuAsync (menuOptions (source).withMousePosition());
}

//======================================================================================================
Knob::Knob (RangedAudioParameter& p, const String& name, const String& tip)
    : Slider (RotaryHorizontalVerticalDrag, TextBoxBelow), parameter (p)
{
    setName (name);
    setTitle (name);
    setTooltip (tip);
    setTextBoxStyle (TextBoxBelow, false, 62, 19);
    setWantsKeyboardFocus (true);
    setMouseClickGrabsKeyboardFocus (false);
    setRepaintsOnMouseActivity (true);
    attachment = std::make_unique<SliderParameterAttachment> (p, *this);

    // The parameter text comes without its unit
    const auto unit = p.getLabel().isEmpty() || p.getLabel() == "%" ? p.getLabel() : " " + p.getLabel();
    textFromValueFunction = [this, unit] (double v)
    {
        return ineffectiveWords.isNotEmpty() && v <= effectLimit ? ineffectiveWords : parameter.getText (parameter.convertTo0to1 ((float) v), 0) + unit;
    };
    updateText();
}

Knob::~Knob()
{
    gesture.reset();   // closes an open host gesture while the attachment still listens
}

String Knob::getTooltip()
{
    return isEnabled() ? Slider::getTooltip() : Slider::getTooltip() + " " + inactiveReason;
}

void Knob::setInactive (bool inactive, const String& reason)
{
    inactiveReason = reason;
    const auto value = inactive ? 0.6f : 1.0f;
    if (inactive)
        hideTextBox (true);
    setEnabled (! inactive);
    if (! approximatelyEqual (value, dim))
    {
        dim = value;
        updateTextColour();
        repaint();
    }
}

void Knob::setEffectiveAbove (double limit, const String& words)
{
    if (approximatelyEqual (limit, effectLimit) && words == ineffectiveWords)
        return;
    effectLimit = limit;
    ineffectiveWords = words;
    updateText();
    updateTextColour();
    repaint();
}

Label* Knob::textBox() const
{
    for (auto* child : getChildren())
        if (auto* box = dynamic_cast<Label*> (child))
            return box;
    return nullptr;
}

void Knob::updateTextColour()
{
    // Straight to the text box: a colour of the slider would make a new box, also while the old one is still at work
    if (auto* box = textBox())
        box->setColour (Label::textColourId, (hasEffect() ? theme().text : theme().muted).withMultipliedAlpha (dim));
}

void Knob::paintDial (Graphics& g, Point<float> c, float radius, float arcWidth)
{
    const auto& t = theme();
    const auto proportion = (float) valueToProportionOfLength (getValue());
    const auto angle = startAngle + proportion * (endAngle - startAngle);
    const auto bipolar = origin.has_value() || (getMinimum() < 0.0 && getMaximum() > 0.0);
    const auto zero = bipolar ? startAngle + (float) valueToProportionOfLength (origin.value_or (0.0)) * (endAngle - startAngle) : startAngle;

    paintArc (g, c, radius, arcWidth, zero, hasEffect() ? angle : zero, bipolar, isActive(), dim);

    const auto body = radius - arcWidth * 0.5f - 3.0f;
    const auto cap = Rectangle<float> (body * 2.0f, body * 2.0f).withCentre (c);
    paintCap (g, cap, isActive(), dim);

    g.setColour (t.pointer.withMultipliedAlpha (dim));
    switch (t.knobStyle)
    {
        case KnobStyle::machined: g.drawLine (Line<float> (c.getPointOnCircumference (body * 0.30f, angle), c.getPointOnCircumference (body * 0.86f, angle)), 2.4f); break;
        case KnobStyle::solid:    g.drawLine (Line<float> (c.getPointOnCircumference (body * 0.10f, angle), c.getPointOnCircumference (body, angle)), 3.4f); break;
        case KnobStyle::flat:     g.drawLine (Line<float> (c.getPointOnCircumference (body * 0.42f, angle), c.getPointOnCircumference (body, angle)), 2.2f); break;
        case KnobStyle::glow:     g.fillEllipse (Rectangle<float> (5.0f, 5.0f).withCentre (c.getPointOnCircumference (body * 0.66f, angle))); break;
    }
}

void paintArc (Graphics& g, Point<float> c, float radius, float width, float from, float to, bool markOrigin, bool active, float alpha)
{
    const auto& t = theme();
    const auto rounded = t.knobStyle == KnobStyle::glow || t.knobStyle == KnobStyle::solid;
    const PathStrokeType stroke (width, PathStrokeType::curved, rounded ? PathStrokeType::rounded : PathStrokeType::butt);

    Path track;
    track.addCentredArc (c.x, c.y, radius, radius, 0.0f, Knob::startAngle, Knob::endAngle, true);
    g.setColour (t.track.withMultipliedAlpha (alpha));
    g.strokePath (track, stroke);

    if (std::abs (to - from) > 0.01f)
    {
        Path value;
        value.addCentredArc (c.x, c.y, radius, radius, 0.0f, jmin (from, to), jmax (from, to), true);
        if (t.knobStyle == KnobStyle::glow)
        {
            g.setColour (t.accent.withMultipliedAlpha (0.22f * alpha));
            g.strokePath (value, PathStrokeType (width * 2.6f, PathStrokeType::curved, PathStrokeType::rounded));
        }
        g.setColour ((active ? t.accent.brighter (0.15f) : t.accent).withMultipliedAlpha (alpha));
        g.strokePath (value, stroke);
    }
    if (markOrigin)
    {
        g.setColour (t.muted.withMultipliedAlpha (alpha));
        g.drawLine (Line<float> (c.getPointOnCircumference (radius - width * 0.5f, from), c.getPointOnCircumference (radius + width * 0.5f + 1.5f, from)), 1.6f);
    }
}

void paintCap (Graphics& g, Rectangle<float> cap, bool active, float alpha)
{
    const auto& t = theme();
    const auto knobColour = active ? t.knob.interpolatedWith (t.knob.getPerceivedBrightness() > 0.5f ? Colours::black : Colours::white, 0.08f) : t.knob;

    switch (t.knobStyle)
    {
        case KnobStyle::machined:
            g.setColour (Colours::black.withAlpha (0.22f * alpha));
            g.fillEllipse (cap.translated (0.0f, cap.getWidth() * 0.045f).expanded (0.6f));
            g.setGradientFill (ColourGradient::vertical (t.knobEdge.withMultipliedAlpha (alpha), cap.getY(), t.track.darker (0.35f).withMultipliedAlpha (alpha), cap.getBottom()));
            g.fillEllipse (cap);
            g.setGradientFill (ColourGradient::vertical (knobColour.brighter (0.22f).withMultipliedAlpha (alpha), cap.getY(), knobColour.darker (0.35f).withMultipliedAlpha (alpha), cap.getBottom()));
            g.fillEllipse (cap.reduced (jmax (1.5f, cap.getWidth() * 0.035f)));
            break;
        case KnobStyle::glow:
        case KnobStyle::flat:
            g.setColour (knobColour.withMultipliedAlpha (alpha));
            g.fillEllipse (cap);
            g.setColour (t.knobEdge.withMultipliedAlpha (alpha));
            g.drawEllipse (cap.reduced (0.6f), 1.2f);
            break;
        case KnobStyle::solid:
            g.setColour (knobColour.withMultipliedAlpha (alpha));
            g.fillEllipse (cap);
            break;
    }
}

void Knob::lookAndFeelChanged()
{
    Slider::lookAndFeelChanged();
    updateTextColour();

    // Typing starts from the number, also where words stand in for it
    if (auto* box = textBox())
        box->onEditorShow = [this, box]
        {
            if (auto* editor = box->getCurrentTextEditor(); editor != nullptr && ! hasEffect())
            {
                editor->setText (parameter.getText (parameter.convertTo0to1 ((float) getValue()), 0) + " " + parameter.getLabel(), false);
                editor->selectAll();
            }
        };
}

void Knob::paint (Graphics& g)
{
    auto area = getLocalBounds().toFloat();
    area.removeFromBottom ((float) getTextBoxHeight());
    const auto nameArea = area.removeFromTop (18.0f);

    g.setFont (fonts->regular (13.0f).withExtraKerningFactor (-0.015f));
    g.setColour ((isActive() ? theme().text : theme().muted).withMultipliedAlpha (dim));
    g.drawText (getName(), nameArea, Justification::centred, false);

    const auto radius = jmin (area.getWidth(), area.getHeight()) * 0.5f - 4.0f;
    paintDial (g, area.getCentre().translated (0.0f, 1.5f), radius, 3.0f);

    if (showsFocus (*this))
        drawFocus (g, getLocalBounds().toFloat(), 4.0f);
}

void Knob::beginGesture()
{
    if (gesture == nullptr)
        gesture = std::make_unique<ScopedDragNotification> (*this);
}

void Knob::mouseDown (const MouseEvent& e)
{
    if (e.mods.isPopupMenu())
    {
        showParameterMenu (*this, parameter, isEnabled() ? std::function<void()> ([this] { showTextBox(); }) : std::function<void()>());
        return;
    }

    if (! isEnabled())
        return;

    hideTextBox (false);
    stopTimer();
    gesture.reset();
    dragging = true;
    dragPosition = valueToProportionOfLength (getValue());
    lastDragX = e.position.x;
    lastDragY = e.position.y;
}

void Knob::mouseDrag (const MouseEvent& e)
{
    if (! dragging)
        return;

    // Incremental, so that pressing or releasing Shift in the middle of a move never makes the value jump.
    const auto moved = (double) ((e.position.x - lastDragX) - (e.position.y - lastDragY));
    lastDragX = e.position.x;
    lastDragY = e.position.y;

    if (exactlyEqual (moved, 0.0))
        return;

    beginGesture();
    dragPosition = jlimit (0.0, 1.0, dragPosition + moved * (e.mods.isShiftDown() ? 0.0004 : 0.0045));
    setValue (proportionOfLengthToValue (dragPosition), sendNotificationSync);
}

void Knob::mouseUp (const MouseEvent&)
{
    dragging = false;
    gesture.reset();
    repaint();
}

void Knob::mouseDoubleClick (const MouseEvent&)
{
    if (! isEnabled())
        return;

    dragging = false;
    beginGesture();
    setValue (getDoubleClickReturnValue(), sendNotificationSync);
    gesture.reset();
}

void Knob::nudge (double delta)
{
    const auto before = getValue();
    const auto position = valueToProportionOfLength (before);
    wheelRest += delta;
    const auto target = getNormalisableRange().snapToLegalValue (proportionOfLengthToValue (jlimit (0.0, 1.0, position + wheelRest)));

    if (approximatelyEqual (target, before) && position + wheelRest > 0.0 && position + wheelRest < 1.0)
        return;                                                     // stepped values: collect small wheel moves

    wheelRest = 0.0;
    beginGesture();
    setValue (target, sendNotificationSync);
    startTimer (500);
}

void Knob::mouseWheelMove (const MouseEvent& e, const MouseWheelDetails& wheel)
{
    if (! isEnabled() || dragging || e.mods.isAnyMouseButtonDown() || wheel.isInertial)
        return;

    // macOS turns Shift + wheel into a horizontal move
    auto delta = (double) (std::abs (wheel.deltaX) > std::abs (wheel.deltaY) ? -wheel.deltaX : wheel.deltaY);
    if (wheel.isReversed)
        delta = -delta;
    nudge (delta * (e.mods.isShiftDown() ? 0.015 : 0.15));
}

bool Knob::keyPressed (const KeyPress& key)
{
    keyboardNavigation = true;
    const auto code = key.getKeyCode();
    const auto fine = key.getModifiers().isShiftDown();
    const auto step = getInterval() > 0.0 && (getMaximum() - getMinimum()) / getInterval() < 100.0
                        ? getInterval() / (getMaximum() - getMinimum()) * 1.001
                        : (fine ? 0.002 : 0.01);

    if (key.getModifiers().isCommandDown() || key.getModifiers().isAltDown())
        return false;

    wheelRest = 0.0;
    if (code == KeyPress::upKey || code == KeyPress::rightKey)    { nudge (step);  return true; }
    if (code == KeyPress::downKey || code == KeyPress::leftKey)   { nudge (-step); return true; }
    if (code == KeyPress::pageUpKey)                              { nudge (0.1);   return true; }
    if (code == KeyPress::pageDownKey)                            { nudge (-0.1);  return true; }
    if (code == KeyPress::returnKey)                              { showTextBox(); return true; }
    if (code == KeyPress::deleteKey || code == KeyPress::backspaceKey)
    {
        beginGesture();
        setValue (getDoubleClickReturnValue(), sendNotificationSync);
        gesture.reset();
        return true;
    }
    return false;   // the space bar and everything else belong to the host
}

//======================================================================================================
ChoiceMenu::ChoiceMenu (RangedAudioParameter& p, const String& name, const String& tip, const StringArray& items)
    : ComboBox (name), parameter (p)
{
    setTitle (name);
    setTooltip (tip);
    setMouseClickGrabsKeyboardFocus (false);
    setScrollWheelEnabled (false);
    addItemList (items, 1);
    attachment = std::make_unique<ComboBoxParameterAttachment> (p, *this);
}

void ChoiceMenu::mouseDown (const MouseEvent& e)
{
    if (e.mods.isPopupMenu())
        showParameterMenu (*this, parameter);
    else
        ComboBox::mouseDown (e);
}

//======================================================================================================
PushButton::PushButton (const String& caption, const String& title, const String& tip, Style s)
    : Button (title), style (s)
{
    setButtonText (caption);
    setTitle (title);
    setTooltip (tip);
    setMouseClickGrabsKeyboardFocus (false);
}

void PushButton::setIcon (const Path& p, float size, bool stroked)
{
    icon = p;
    iconSize = size;
    iconStroked = stroked;
    repaint();
}

void PushButton::setText (const String& caption)
{
    if (getButtonText() != caption)
        setButtonText (caption);
}

void PushButton::paintButton (Graphics& g, bool over, bool down)
{
    const auto area = getLocalBounds().toFloat();
    const auto alpha = isEnabled() ? 1.0f : 0.5f;
    const auto lit = (style == Style::lit && getToggleState()) || style == Style::primary;
    const auto held = onScreen && getToggleState();
    const auto framed = onScreen && style == Style::filled;
    auto colour = lit && isEnabled() ? theme().accentInk : onScreen ? (over || held || framed ? theme().displayText : theme().displayMuted) : (style == Style::quiet && ! over ? theme().muted : theme().text);

    if (lit)
        g.setColour (isEnabled() ? (down ? theme().accent.darker (0.15f) : (over ? theme().accent.brighter (0.15f) : theme().accent)) : theme().control);
    else if (framed)
        g.setColour (theme().displayLine.interpolatedWith (theme().displayText, down ? 0.4f : over && isEnabled() ? 0.25f : 0.1f));
    else
        g.setColour (down ? theme().controlHi : (onScreen ? theme().displayLine.withAlpha ((over && isEnabled()) || held ? 1.0f : 0.0f) : over && isEnabled() ? theme().controlHi : theme().control.withMultipliedAlpha (style == Style::quiet ? 0.0f : alpha)));
    g.fillRoundedRectangle (area, theme().corner);

    g.setColour (colour.withMultipliedAlpha (alpha));
    auto textArea = area.reduced (justification.testFlags (Justification::left) ? 10.0f : 4.0f, 0.0f);

    if (! icon.isEmpty())
    {
        const auto font = fonts->regular (13.5f);
        const auto textWidth = getButtonText().isEmpty() ? 0.0f : GlyphArrangement::getStringWidth (font, getButtonText()) + 6.0f;
        const auto x = area.getCentreX() - (iconSize + textWidth) * 0.5f;
        const auto transform = AffineTransform::scale (iconSize).translated (x, area.getCentreY() - iconSize * 0.5f);
        if (iconStroked)
            g.strokePath (icon, PathStrokeType (1.7f, PathStrokeType::curved, PathStrokeType::rounded), transform);
        else
            g.fillPath (icon, transform);
        textArea = { x + iconSize + 6.0f, area.getY(), textWidth, area.getHeight() };
    }

    g.setFont (fonts->regular (13.5f));
    g.drawText (getButtonText(), textArea, icon.isEmpty() ? justification : Justification::centredLeft, icon.isEmpty());

    if (showsFocus (*this))
        drawFocus (g, area, theme().corner, onScreen);
}

//======================================================================================================
Switch::Switch (RangedAudioParameter& p, const String& caption, const String& tip)
    : Switch (caption, tip)
{
    parameter = &p;
    attachment = std::make_unique<ButtonParameterAttachment> (p, *this);
}

Switch::Switch (const String& caption, const String& tip)
    : Button (caption)
{
    setButtonText (caption);
    setTitle (caption);
    setTooltip (tip);
    setClickingTogglesState (true);
    setMouseClickGrabsKeyboardFocus (false);
}

void Switch::mouseDown (const MouseEvent& e)
{
    if (e.mods.isPopupMenu() && parameter != nullptr)
        showParameterMenu (*this, *parameter);
    else if (! e.mods.isPopupMenu())
        Button::mouseDown (e);
}

void Switch::paintButton (Graphics& g, bool over, bool)
{
    auto area = getLocalBounds().toFloat();
    const auto on = getToggleState();
    const auto track = area.removeFromLeft (26.0f).withSizeKeepingCentre (26.0f, 14.0f);

    g.setColour (on ? theme().accent : onScreen ? theme().displayLine : theme().line);
    g.fillRoundedRectangle (track, 7.0f);
    g.setColour (on ? theme().accentInk : onScreen ? theme().displayText : theme().text);
    g.fillEllipse (Rectangle<float> (10.0f, 10.0f).withCentre ({ on ? track.getRight() - 7.0f : track.getX() + 7.0f, track.getCentreY() }));

    g.setColour (onScreen ? (over ? theme().displayText : theme().displayMuted) : over ? theme().text : theme().muted);
    g.setFont (fonts->regular (13.0f));
    g.drawText (getButtonText(), area.withTrimmedLeft (7.0f), Justification::centredLeft, false);

    if (showsFocus (*this))
        drawFocus (g, getLocalBounds().toFloat(), 4.0f, onScreen);
}

//======================================================================================================
struct Segments::Segment final : public Button
{
    Segment (Segments& s, int i, const String& caption, const String& title, const String& tip) : Button (title), owner (s), index (i)
    {
        setButtonText (caption);
        setTitle (title);
        setTooltip (tip);
        setMouseClickGrabsKeyboardFocus (false);
    }

    using Button::clicked;
    void clicked() override
    {
        if (owner.current == index && ! owner.canRepeat)
            return;
        owner.setSelected (index);
        if (owner.attachment != nullptr)
            owner.attachment->setValueAsCompleteGesture ((float) index);
        NullCheckedInvocation::invoke (owner.onSelect, index);
    }

    void mouseDown (const MouseEvent& e) override
    {
        if (e.mods.isPopupMenu() && owner.parameter != nullptr)
            showParameterMenu (*this, *owner.parameter);
        else if (! e.mods.isPopupMenu())
            Button::mouseDown (e);
    }

    void focusGained (FocusChangeType) override   { repaint(); }
    void focusLost (FocusChangeType) override     { repaint(); }

    void paintButton (Graphics& g, bool over, bool) override
    {
        const auto area = getLocalBounds().toFloat();
        const auto on = getToggleState();
        if (on)
        {
            const auto corner = jmax (1.0f, theme().corner - 1.5f);
            g.setColour (owner.subdued ? theme().muted.withMultipliedAlpha (0.7f) : owner.onScreen ? theme().displayText : theme().accent);
            if (owner.subdued)
                g.drawRoundedRectangle (area.reduced (2.5f), corner, 1.0f);
            else
                g.fillRoundedRectangle (area.reduced (2.0f), corner);
        }
        if (owner.onScreen)
            g.setColour (on ? theme().display : (over ? theme().displayText : theme().displayMuted));
        else
            g.setColour (on ? (owner.subdued ? theme().text : theme().accentInk) : (over ? theme().text : theme().muted));
        g.setFont (on && ! owner.subdued ? fonts->medium (13.0f) : fonts->regular (13.0f));
        g.drawText (getButtonText(), area, Justification::centred, false);

        if (owner.marked == index)
        {
            g.setColour (theme().accent);
            g.fillEllipse (Rectangle<float> (6.0f, 6.0f).withCentre ({ area.getRight() - 6.5f, area.getY() + 7.0f }));
        }
        if (showsFocus (*this) && owner.onScreen && getToggleState())
        {
            g.setColour (theme().display);                   // on the white pill
            g.drawRoundedRectangle (area.reduced (2.5f), 3.0f, 1.5f);
        }
        else if (showsFocus (*this))
            drawFocus (g, area, 4.0f, owner.onScreen);
    }

    Segments& owner;
    const int index;
    SharedResourcePointer<Fonts> fonts;
};

Segments::Segments (const StringArray& labels, const StringArray& titles, const StringArray& tips)
{
    for (int i = 0; i < labels.size(); ++i)
        addAndMakeVisible (segments.add (new Segment (*this, i, labels[i], titles[i], tips[i])));
    setFocusContainerType (FocusContainerType::none);
}

Segments::~Segments() = default;

void Segments::attachTo (RangedAudioParameter& p)
{
    parameter = &p;
    attachment = std::make_unique<ParameterAttachment> (p, [this] (float v) { setSelected (roundToInt (v)); });
    attachment->sendInitialUpdate();
}

void Segments::setSelected (int index)
{
    if (current == index)
        return;
    current = index;
    for (int i = 0; i < segments.size(); ++i)
        segments[i]->setToggleState (i == index, dontSendNotification);
}

void Segments::setSubdued (bool shouldBe)
{
    if (subdued == shouldBe)
        return;
    subdued = shouldBe;
    repaint();
}

void Segments::setMarked (int index)
{
    if (marked == index)
        return;
    marked = index;
    repaint();
}

void Segments::paint (Graphics& g)
{
    g.setColour (onScreen ? theme().displayLine : theme().control);
    g.fillRoundedRectangle (getLocalBounds().toFloat(), theme().corner);
}

void Segments::resized()
{
    // Width by text, so that short labels do not get as much room as long ones
    SharedResourcePointer<Fonts> fonts;
    float total = 0.0f;
    std::vector<float> widths;
    for (auto* s : segments)
    {
        widths.push_back (GlyphArrangement::getStringWidth (fonts->medium (13.0f), s->getButtonText()));
        total += widths.back();
    }
    const auto space = ((float) getWidth() - total) / (float) segments.size();
    float x = 0.0f;
    for (int i = 0; i < segments.size(); ++i)
    {
        const auto next = x + widths[(size_t) i] + space;
        segments[i]->setBounds (Rectangle<int>::leftTopRightBottom (roundToInt (x), 0, roundToInt (next), getHeight()));
        x = next;
    }
}

//======================================================================================================
Notice::Notice()
    : actionButton ({}, {}, {}),
      close ({}, "Hide", "Hide this message", PushButton::Style::quiet)
{
    Path cross;
    cross.startNewSubPath (0.1f, 0.1f);
    cross.lineTo (0.9f, 0.9f);
    cross.startNewSubPath (0.9f, 0.1f);
    cross.lineTo (0.1f, 0.9f);
    close.setOnScreen();
    close.setIcon (cross, 8.0f, true);
    close.onClick = [this] { dismiss(); };
    addChildComponent (actionButton);
    addAndMakeVisible (close);
}

void Notice::show (const String& message, int seconds, const String& actionText, std::function<void()> action)
{
    text = message;
    setTitle (message);
    actionButton.setText (actionText);
    actionButton.setTitle (actionText);
    actionButton.setVisible (action != nullptr);
    actionButton.onClick = [this, action]
    {
        const auto perform = action;       // dismiss() may replace the message, and with it this function
        dismiss();
        NullCheckedInvocation::invoke (perform);
    };
    place();
    setVisible (true);
    startTimer (seconds * 1000);
    if (auto* handler = getAccessibilityHandler())
        handler->postAnnouncement (message, AccessibilityHandler::AnnouncementPriority::medium);
}

void Notice::withdrawAction()
{
    if (actionButton.isVisible())
    {
        actionButton.setVisible (false);
        place();
    }
}

void Notice::setAnchor (Rectangle<int> area)
{
    if (anchor == area)
        return;
    anchor = area;
    if (isVisible())
        place();
}

void Notice::dismiss()
{
    stopTimer();
    setVisible (false);
}

void Notice::place()
{
    const auto textWidth = roundToInt (std::ceil (GlyphArrangement::getStringWidth (fonts->regular (13.0f), text)));
    const auto actionWidth = actionButton.isVisible() ? roundToInt (GlyphArrangement::getStringWidth (fonts->regular (13.5f), actionButton.getButtonText())) + 24 : 0;
    const auto width = 12 + textWidth + (actionWidth > 0 ? 12 + actionWidth : 0) + 34;
    setBounds (anchor.withSizeKeepingCentre (jmin (width, anchor.getWidth()), 32));

    auto area = getLocalBounds().reduced (0, 4);
    close.setBounds (area.removeFromRight (30).withTrimmedRight (4));
    actionButton.setBounds (area.removeFromRight (actionWidth));
    repaint();
}

void Notice::paint (Graphics& g)
{
    const auto area = getLocalBounds().toFloat();
    g.setColour (theme().display);
    g.fillRoundedRectangle (area, 4.0f);
    g.setColour (theme().displayMuted.withAlpha (0.7f));
    g.drawRoundedRectangle (area.reduced (0.5f), 4.0f, 1.0f);
    g.setColour (theme().displayText);
    g.setFont (fonts->regular (13.0f));
    g.drawText (text, area.withTrimmedLeft (12.0f).withRight ((float) (actionButton.isVisible() ? actionButton.getX() - 8 : close.getX())), Justification::centredLeft, true);
}

//======================================================================================================
ThemeButton::ThemeButton() : Button ("Appearance")
{
    setTitle ("Appearance");
    setTooltip ("Choose the colours. The choice applies to all OVT windows.");
    setMouseClickGrabsKeyboardFocus (false);
}

void ThemeButton::clicked()
{
    PopupMenu menu;
    menu.addSectionHeader ("Appearance");
    for (int i = 0; i < (int) ThemeId::count; ++i)
    {
        // Body, screen and accent side by side
        const auto& t = themeFor ((ThemeId) i);
        auto swatch = std::make_unique<DrawableComposite>();
        float x = 0.0f;
        for (const auto& [colour, width] : { std::pair { t.body, 14.0f }, { t.display, 8.0f }, { t.accent, 10.0f } })
        {
            auto part = std::make_unique<DrawableRectangle>();
            part->setRectangle (Rectangle<float> (x, 0.0f, width, 14.0f));
            part->setFill (colour);
            swatch->addChild (std::move (part));
            x += width;
        }
        swatch->resetContentAreaAndBoundingBoxToFitChildren();

        PopupMenu::Item item (t.name);
        item.isTicked = currentTheme() == (ThemeId) i;
        item.image = std::move (swatch);
        item.action = [safe = SafePointer<ThemeButton> (this), i]
        {
            if (safe != nullptr)
                safe->appearance->choose ((ThemeId) i);
        };
        menu.addItem (std::move (item));
    }
    menu.setLookAndFeel (&getLookAndFeel());
    menu.showMenuAsync (menuOptions (*this).withMinimumWidth (150));
}

void ThemeButton::paintButton (Graphics& g, bool over, bool down)
{
    const auto area = getLocalBounds().toFloat();
    g.setColour (over || down ? theme().controlHi : theme().control);
    g.fillRoundedRectangle (area, theme().corner);

    const Colour swatches[] { themeFor (ThemeId::chrome).accent, themeFor (ThemeId::neon).accent, themeFor (ThemeId::cobalt).body.brighter (0.35f), themeFor (ThemeId::carbon).accent };
    for (int i = 0; i < 4; ++i)
    {
        const auto square = Rectangle<float> (7.0f, 7.0f).withPosition (area.getCentreX() - 8.0f + (float) (i % 2) * 9.0f, area.getCentreY() - 8.0f + (float) (i / 2) * 9.0f);
        g.setColour (swatches[i]);
        g.fillRoundedRectangle (square, 1.5f);
    }
    if (showsFocus (*this))
        drawFocus (g, area, theme().corner);
}

//======================================================================================================
Wordmark::Wordmark (const String& s) : Button ("OVT"), suffix (s)
{
    setTitle (suffix.isEmpty() ? String ("OVT, Open Vocal Tune") : "OVT " + suffix);
    setTooltip ("Choose the window size. You can also drag the lower right corner.");
    setMouseClickGrabsKeyboardFocus (false);
}

void Wordmark::clicked()
{
    PopupMenu menu;
    menu.addSectionHeader ("Window size");
    for (const auto percent : { 70, 85, 100, 125, 150, 200 })
        menu.addItem (String (percent) + "%", [safe = SafePointer<Wordmark> (this), percent]
        {
            if (safe != nullptr)
                NullCheckedInvocation::invoke (safe->onScale, (float) percent / 100.0f);
        });
    menu.setLookAndFeel (&getLookAndFeel());
    menu.showMenuAsync (menuOptions (*this));
}

void Wordmark::paintButton (Graphics& g, bool, bool)
{
    Path fork;                                                      // tines, stem
    fork.startNewSubPath (2.5f, 2.0f);
    fork.lineTo (2.5f, 11.0f);
    fork.cubicTo (2.5f, 18.5f, 13.5f, 18.5f, 13.5f, 11.0f);
    fork.lineTo (13.5f, 2.0f);
    fork.startNewSubPath (8.0f, 17.0f);
    fork.lineTo (8.0f, 28.0f);
    const auto y = ((float) getHeight() - 30.0f) * 0.5f;
    g.setColour (theme().accent);
    g.strokePath (fork, PathStrokeType (2.8f, PathStrokeType::curved, PathStrokeType::rounded), AffineTransform::translation (0.0f, y));

    // Capitals of the same height in every theme, standing on one line with whatever follows
    const auto lettering = [] (const Font& face, const String& words, float x, float foot)
    {
        GlyphArrangement glyphs;
        glyphs.addLineOfText (face, words, x, foot);
        Path path;
        glyphs.createPath (path);
        return path;
    };
    constexpr float capitals = 23.0f, left = 26.0f;
    const auto sample = fonts->display (100.0f);
    const auto font = sample.withHeight (sample.getHeight() * capitals / lettering (sample, "T", 0.0f, 0.0f).getBounds().getHeight()).withExtraKerningFactor (0.02f);
    const auto baseline = ((float) getHeight() + capitals) * 0.5f;
    const auto name = lettering (font, "OVT", left, baseline);
    g.setColour (theme().text);
    g.fillPath (name);

    const auto next = name.getBounds().getRight() + 9.0f;
    g.setColour (theme().muted);
    if (suffix.isNotEmpty())
        g.fillPath (lettering (font, suffix, next, baseline));
    else
    {
        // The long name in two lines, from the top edge of the capitals to their foot
        const auto small = fonts->medium (12.5f);
        const auto height = lettering (small, "T", 0.0f, 0.0f).getBounds().getHeight();
        g.setFont (small);
        g.drawSingleLineText ("Open Vocal", roundToInt (next), roundToInt (baseline - capitals + height));
        g.drawSingleLineText ("Tune", roundToInt (next), roundToInt (baseline));
    }
    if (showsFocus (*this))
        drawFocus (g, getLocalBounds().toFloat(), 4.0f);
}

//======================================================================================================
Panel::Panel (int w, int h) : baseWidth (w), baseHeight (h)
{
    setOpaque (true);
    setFocusContainerType (FocusContainerType::keyboardFocusContainer);
    addMouseListener (this, true);
}

Panel::~Panel()
{
    removeMouseListener (this);
}

void Panel::attachTo (AudioProcessorEditor& editor, Point<int> saved)
{
    editor.setOpaque (true);
    editor.addAndMakeVisible (this);
    editor.setResizable (true, true);
    editor.setResizeLimits (baseWidth * 7 / 10, baseHeight * 7 / 10, baseWidth * 2, baseHeight * 2);
    editor.getConstrainer()->setFixedAspectRatio ((double) baseWidth / baseHeight);
    scaleWindow = [this, &editor] (float s) { editor.setSize (roundToInt ((float) baseWidth * s), roundToInt ((float) baseHeight * s)); };

    const auto width = saved.x > 0 ? jlimit (baseWidth * 7 / 10, baseWidth * 2, saved.x) : baseWidth;
    editor.setSize (width, roundToInt ((double) width * baseHeight / baseWidth));
}

void Panel::fit (AudioProcessorEditor& editor)
{
    // Whole width, whole height: at odd sizes the aspect is off by less than a pixel, which would leave a visible seam otherwise.
    setTransform (AffineTransform::scale ((float) editor.getWidth() / (float) baseWidth, (float) editor.getHeight() / (float) baseHeight));
}

void Panel::mouseDown (const MouseEvent&)
{
    if (keyboardNavigation)
    {
        keyboardNavigation = false;
        repaint();
    }
}

bool Panel::keyPressed (const KeyPress& pressed)
{
    if (pressed.isKeyCode (KeyPress::tabKey))
        keyboardNavigation = true;
    return false;
}
} // namespace ovt::ui
