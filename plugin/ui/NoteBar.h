#pragma once
// What can be set for the selected notes, in the place of the note readout: name, what the plug-in does with them, retune speed, vibrato.
#include "Controls.h"
#include "NoteArea.h"

namespace ovt::ui
{
// A value that belongs to notes and not to the plug-in: name, a slim track and the value in words. As long as nothing is set it stands where
// the main knob is and says so. Moves like the knobs: by the way of the mouse, with Shift slowly.
class NoteValue final : public juce::Slider,
                        private juce::Timer
{
public:
    NoteValue (const juce::String& name, const juce::String& tip);
    ~NoteValue() override                                { stopTimer(); }
    struct State
    {
        bool isSet = false, same = true, available = true;
        double value = 0.0;                              // what the main knob says if not set
        bool operator== (const State& o) const { return isSet == o.isSet && same == o.same && available == o.available && juce::exactlyEqual (value, o.value); }
    };
    void setState (const State&);
    std::function<void()> onBegin, onFinish, onReset;    // begin .. finish = one undo step; in between onValueChange
    std::function<juce::String (double)> words;

    void paint (juce::Graphics&) override;
    void resized() override;
    void mouseDown (const juce::MouseEvent&) override;
    void mouseDrag (const juce::MouseEvent&) override;
    void mouseUp (const juce::MouseEvent&) override;
    void mouseDoubleClick (const juce::MouseEvent&) override;
    void mouseWheelMove (const juce::MouseEvent&, const juce::MouseWheelDetails&) override;
    bool keyPressed (const juce::KeyPress&) override;
    void valueChanged() override                         { if (! active) { begin(); startTimer (500); } }   // by a screen reader
    void focusGained (FocusChangeType) override          { repaint(); }
    void focusLost (FocusChangeType) override            { repaint(); }

private:
    void begin();
    void finish();
    void reset();
    void nudge (double proportion);
    void timerCallback() override                        { finish(); }
    juce::String valueText() const;

    juce::SharedResourcePointer<Fonts> fonts;
    PushButton clear;
    State state;
    double position = 0.0;
    float lastX = 0.0f;
    bool dragging = false, active = false;
};

class NoteBar final : public juce::Component
{
public:
    NoteBar (Processor&, NoteArea&);
    void refresh();
    void paint (juce::Graphics&) override;
    void resized() override;

private:
    Processor& processor;
    NoteArea& area;
    juce::SharedResourcePointer<Fonts> fonts;
    PushButton nearest, asSung, automatic;
    NoteValue retune, vibrato;
    juce::String name, octave, state;
};
} // namespace ovt::ui
