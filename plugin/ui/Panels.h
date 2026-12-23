#pragma once
// The larger building blocks of the editor: Auto, retune knob, note readout, key detection and preset browser.
#include "Controls.h"
#include "../processor/Processor.h"

namespace ovt::ui
{
// The dial face shows what the setting does: the sung step, and how the corrected pitch glides after it.
class RetuneKnob final : public Knob
{
public:
    explicit RetuneKnob (juce::RangedAudioParameter&);
    void paint (juce::Graphics&) override;
};

// Target note in large type and how far the voice is away from it.
class Readout final : public juce::Component,
                      public juce::SettableTooltipClient
{
public:
    Readout();
    void update (const TracePoint&, double nowSeconds);      // once per display frame; repaints only on a visible change
    void paint (juce::Graphics&) override;
private:
    juce::SharedResourcePointer<Fonts> fonts;
    int note = -1;
    float cents = 0.0f, drawnCents = 1000.0f;
    int textCents = 0;
    double lastTime = 0.0, lastText = 0.0, lastVoiced = -10.0;
    juce::String text;
};

// Where the key can come from: the singing heard so far and, next to it, the key sent by "OVT Key" once there is one.
class KeySources final : public juce::Component
{
public:
    explicit KeySources (Processor&);
    void refresh();
    void paint (juce::Graphics&) override;
    void resized() override;
private:
    Processor& processor;
    juce::SharedResourcePointer<Fonts> fonts;
    PushButton apply, reset, useSent;
    KeyEstimate estimate;
    int certainty = -1;                      // 0 = listening, 1 .. 3 = the words of certaintyWord()
    KeyMessage sent;
    juce::String sentAge;
    bool hasSent = false, usesSent = false;
};

// The button that lets the plug-in set itself up. While it listens, it fills up with the voice heard so far.
class AutoButton final : public juce::Button
{
public:
    AutoButton();
    void setState (bool isListening, bool isInUse, float progress);
    void paintButton (juce::Graphics&, bool over, bool down) override;
    void focusGained (FocusChangeType) override          { repaint(); }
    void focusLost (FocusChangeType) override            { repaint(); }
private:
    juce::SharedResourcePointer<Fonts> fonts;
    bool listening = false, inUse = false;
    int percent = 0;
};

inline constexpr auto latencyText = "Delay changed. Stop playback and start it again to stay in time.";

// Lies over the lower edge of the graph while Auto listens, and afterwards says in plain words what it heard and set.
class AutoReport final : public juce::Component
{
public:
    explicit AutoReport (Processor&);
    void refresh();                                      // decides by itself whether it is visible
    void showResult (int seconds);
    void cancel();
    juce::String summary() const                         { return sentence; }   // empty = nothing set by Auto
    void setAnchor (juce::Rectangle<int> graphArea);     // sits on its lower edge, as high as needed
    void setLatencyNews (bool);                          // one more line; gone with the report or when playback has started again
    void paint (juce::Graphics&) override;
    void resized() override;
private:
    void update (const Processor::AutoInfo&, bool listening);
    void place();
    juce::String keyHint (const Processor::AutoInfo&) const;

    Processor& processor;
    juce::SharedResourcePointer<Fonts> fonts;
    PushButton stop, undo, close;
    Segments purpose;
    juce::String sentence, headline, hint;
    float progress = 0.0f;
    juce::Rectangle<int> anchor;
    int seenPasses = 0;
    juce::Time stepBefore, foreignStep;                  // the latest undo step before a pass; not to be offered if the pass added none
    bool wasListening = false, justHeard = false, changedNothing = false, latencyNews = false;
    juce::uint32 listeningSince = 0, visibleUntil = 0;
};

class PresetBar final : public juce::Component,
                        private juce::TextEditor::Listener
{
public:
    explicit PresetBar (Processor&);
    void refresh();
    void resized() override;
    void paint (juce::Graphics&) override;
private:
    enum class Mode { browse, naming, confirmReplace, confirmDelete, message };

    void setMode (Mode);
    void showMenu();
    void startNaming();
    void commitName();
    void confirm();
    void showError (const juce::String&);
    void textEditorReturnKeyPressed (juce::TextEditor&) override   { commitName(); }
    void textEditorEscapeKeyPressed (juce::TextEditor&) override   { setMode (Mode::browse); }

    Processor& processor;
    juce::SharedResourcePointer<Fonts> fonts;
    PushButton previous, name, next, save, yes, no;
    juce::TextEditor editor;
    Mode mode = Mode::browse;
    juce::String pendingName, question;
};
} // namespace ovt::ui
