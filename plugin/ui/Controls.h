#pragma once
// Parameter controls: knob, menu, switch, segmented choice; plus the plain push button used in the top bar.
// Common behaviour: right-click = host menu, mouse clicks never take the keyboard away from the host, Tab still reaches everything.
#include "Theme.h"
#include <juce_audio_processors/juce_audio_processors.h>

namespace ovt::ui
{
// Host-provided parameter menu (automation, MIDI learn ...) plus "Reset to default" and optionally "Type a value".
void showParameterMenu (juce::Component&, juce::RangedAudioParameter&, std::function<void()> typeValue = {});

// The parts of a knob, drawn in the style of the theme
void paintArc (juce::Graphics&, juce::Point<float> centre, float radius, float width, float from, float to, bool markOrigin, bool active, float alpha);
void paintCap (juce::Graphics&, juce::Rectangle<float> area, bool active, float alpha);

class Knob : public juce::Slider,
             private juce::Timer
{
public:
    Knob (juce::RangedAudioParameter&, const juce::String& name, const juce::String& tip);
    ~Knob() override;

    void setArcOrigin (double value)             { origin = value; repaint(); }   // where the coloured arc starts; default: 0 or the minimum
    // For controls without effect at the moment: dimmed and not adjustable, but still following automation and offering the host's menu.
    void setInactive (bool, const juce::String& reason);
    // For values without effect of their own: up to the limit the knob shows these words instead of the number and a quiet arc.
    void setEffectiveAbove (double limit, const juce::String& words);
    juce::String getTooltip() override;

    void paint (juce::Graphics&) override;
    void mouseDown (const juce::MouseEvent&) override;
    void mouseDrag (const juce::MouseEvent&) override;
    void mouseUp (const juce::MouseEvent&) override;
    void mouseDoubleClick (const juce::MouseEvent&) override;
    void mouseWheelMove (const juce::MouseEvent&, const juce::MouseWheelDetails&) override;
    void mouseEnter (const juce::MouseEvent&) override   { repaint(); }
    void mouseExit (const juce::MouseEvent&) override    { repaint(); }
    void focusGained (FocusChangeType) override          { repaint(); }
    void focusLost (FocusChangeType) override            { repaint(); }
    bool keyPressed (const juce::KeyPress&) override;
    void lookAndFeelChanged() override;
    void valueChanged() override                         { updateTextColour(); }

    static constexpr float startAngle = -2.36f, endAngle = 2.36f;

protected:
    void paintDial (juce::Graphics&, juce::Point<float> centre, float radius, float arcWidth);
    bool hasEffect() const                               { return ineffectiveWords.isEmpty() || getValue() > effectLimit; }
    bool isActive() const                                { return isMouseOverOrDragging() || gesture != nullptr; }

    juce::RangedAudioParameter& parameter;
    juce::SharedResourcePointer<Fonts> fonts;
    float dim = 1.0f;
    juce::String inactiveReason;
    std::optional<double> origin;

private:
    void nudge (double proportionDelta);         // wheel and arrow keys; moves made in quick succession form one undo step
    void beginGesture();
    void updateTextColour();
    juce::Label* textBox() const;
    void timerCallback() override                { stopTimer(); gesture.reset(); repaint(); }

    std::unique_ptr<ScopedDragNotification> gesture;
    juce::String ineffectiveWords;
    double effectLimit = 0.0;
    double dragPosition = 0.0, wheelRest = 0.0;
    float lastDragY = 0.0f, lastDragX = 0.0f;
    bool dragging = false;
    std::unique_ptr<juce::SliderParameterAttachment> attachment;
};

class ChoiceMenu final : public juce::ComboBox
{
public:
    ChoiceMenu (juce::RangedAudioParameter&, const juce::String& name, const juce::String& tip, const juce::StringArray& items);
    void mouseDown (const juce::MouseEvent&) override;
    void mouseEnter (const juce::MouseEvent&) override   { repaint(); }
    void mouseExit (const juce::MouseEvent&) override    { repaint(); }
private:
    juce::RangedAudioParameter& parameter;
    std::unique_ptr<juce::ComboBoxParameterAttachment> attachment;
};

class PushButton : public juce::Button
{
public:
    enum class Style { quiet, filled, lit, primary };   // lit: accent while the toggle state is on. primary: always accent, one per window
    PushButton (const juce::String& text, const juce::String& title, const juce::String& tip, Style = Style::filled);
    void setIcon (const juce::Path&, float size, bool stroked);   // path in a unit square
    void setText (const juce::String&);
    void setOnScreen()                                   { onScreen = true; }   // sits on a display surface
    void setTextJustification (juce::Justification j)    { justification = j; }
    void paintButton (juce::Graphics&, bool over, bool down) override;
    void focusGained (FocusChangeType) override          { repaint(); }
    void focusLost (FocusChangeType) override            { repaint(); }
private:
    juce::SharedResourcePointer<Fonts> fonts;
    Style style;
    juce::Path icon;
    float iconSize = 0.0f;
    bool iconStroked = true, onScreen = false;
    juce::Justification justification { juce::Justification::centred };
};

// On/off parameter, drawn as a small switch with its text.
class Switch final : public juce::Button
{
public:
    Switch (juce::RangedAudioParameter&, const juce::String& text, const juce::String& tip);
    Switch (const juce::String& text, const juce::String& tip);           // not a parameter: use onClick
    void paintButton (juce::Graphics&, bool over, bool down) override;
    void mouseDown (const juce::MouseEvent&) override;
    void setOnScreen()                                   { onScreen = true; }   // sits on a display surface
    void focusGained (FocusChangeType) override          { repaint(); }
    void focusLost (FocusChangeType) override            { repaint(); }
private:
    juce::RangedAudioParameter* parameter = nullptr;
    bool onScreen = false;
    juce::SharedResourcePointer<Fonts> fonts;
    std::unique_ptr<juce::ButtonParameterAttachment> attachment;
};

// A few exclusive options side by side.
class Segments final : public juce::Component
{
public:
    Segments (const juce::StringArray& labels, const juce::StringArray& titles, const juce::StringArray& tips);
    ~Segments() override;
    void attachTo (juce::RangedAudioParameter&);
    void setSelected (int);
    int  selected() const noexcept                       { return current; }
    void setSubdued (bool);                              // the choice is remembered, but not what is in effect at the moment
    void setOnScreen()                                   { onScreen = true; }   // sits on a display surface; a neutral choice, so no accent
    void setMarked (int index);                          // a dot of the accent colour: something is going on there. -1 = none
    std::function<void (int)> onSelect;                  // by the user only
    bool canRepeat = false;                              // onSelect also for a click on the current choice
    void resized() override;
    void paint (juce::Graphics&) override;
private:
    struct Segment;
    juce::OwnedArray<Segment> segments;
    juce::RangedAudioParameter* parameter = nullptr;
    std::unique_ptr<juce::ParameterAttachment> attachment;
    int current = -1, marked = -1;
    bool subdued = false, onScreen = false;
};

// One line of news over the graph with an optional action. Goes away by itself or on a click.
class Notice final : public juce::Component,
                     private juce::Timer
{
public:
    Notice();
    void show (const juce::String& message, int seconds, const juce::String& actionText = {}, std::function<void()> action = {});
    void withdrawAction();                               // the action no longer makes sense, the message still does
    void dismiss();
    void setAnchor (juce::Rectangle<int>);               // centred in it, as wide as the text needs
    void paint (juce::Graphics&) override;
private:
    void timerCallback() override                        { dismiss(); }
    void place();
    juce::SharedResourcePointer<Fonts> fonts;
    PushButton actionButton, close;
    juce::Rectangle<int> anchor;
    juce::String text;
};

//======================================================================================================
// Four swatches in the top bar; a click offers the themes.
class ThemeButton final : public juce::Button
{
public:
    ThemeButton();
    using juce::Button::clicked;
    void clicked() override;
    void paintButton (juce::Graphics&, bool over, bool down) override;
    void focusGained (FocusChangeType) override          { repaint(); }
    void focusLost (FocusChangeType) override            { repaint(); }
private:
    juce::SharedResourcePointer<Appearance> appearance;
};

// Tuning fork, name and a suffix such as "MIDI". A click offers the window sizes.
class Wordmark final : public juce::Button
{
public:
    explicit Wordmark (const juce::String& suffix);     // empty: the long name follows instead
    std::function<void (float)> onScale;
    using juce::Button::clicked;
    void clicked() override;
    void paintButton (juce::Graphics&, bool, bool) override;
    void focusGained (FocusChangeType) override          { repaint(); }
    void focusLost (FocusChangeType) override            { repaint(); }
private:
    juce::String suffix;
    juce::SharedResourcePointer<Fonts> fonts;
};

// Fills an editor. It is laid out once at its base size and scaled as a whole, so proportions are the same at every window size.
class Panel : public juce::Component
{
public:
    Panel (int baseWidth, int baseHeight);
    ~Panel() override;
    void attachTo (juce::AudioProcessorEditor&, juce::Point<int> savedSize);   // resizable 70 .. 200 %, fixed aspect
    void fit (juce::AudioProcessorEditor&);                                     // from the editor's resized()
    void mouseDown (const juce::MouseEvent&) override;                          // hears the clicks on all children, too
    bool keyPressed (const juce::KeyPress&) override;
    void lookAndFeelChanged() override                   { resized(); }         // other lettering, other widths
protected:
    const int baseWidth, baseHeight;
    std::function<void (float)> scaleWindow;
};
} // namespace ovt::ui
