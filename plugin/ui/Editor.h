#pragma once
#include "Keyboard.h"
#include "NoteEditor.h"
#include "Panels.h"
#include "PitchGraph.h"

namespace ovt::ui
{
class MainPanel final : public Panel
{
public:
    static constexpr int width = 980, height = 620;

    explicit MainPanel (Processor&);
    ~MainPanel() override;

    void frame (double nowSeconds);          // display refresh: graph and readout
    void refresh();                          // ten times a second: everything that follows the processor

    void paint (juce::Graphics&) override;
    void resized() override;

private:
    struct BypassButton;

    juce::RangedAudioParameter& param (const char* id) const;
    Knob& knob (const char* id, const char* name, const char* tip);
    void toggleNote (int pitchClass);
    uint16_t currentMask() const;
    void updateLatencyTexts();
    void announceKey();
    void refreshAuto();
    void showNotes (bool);                   // the Notes view instead of the live graph

    Processor& processor;
    juce::SharedResourcePointer<Fonts> fonts;

    Wordmark logo;
    ThemeButton themes;
    PresetBar presets;
    PushButton undo, redo, copy;
    Segments slots;
    std::unique_ptr<BypassButton> bypass;

    AutoButton autoButton;
    Segments autoStyle;
    AutoReport autoReport;
    RetuneKnob retune;
    PitchGraph graph;
    Readout readout;
    std::unique_ptr<NoteEditor> notes;       // not in the MIDI variant
    std::unique_ptr<Segments> view;          // Graph | Notes
    bool notesLarge = false;                 // the Notes view takes the keyboard's and most knobs' place
    Notice latencyNotice, keyNotice, styleNotice;

    ChoiceMenu key, scale;
    Keyboard keyboard;
    Switch keyLink;
    KeySources keySources;
    ChoiceMenu voice, quality;
    std::unique_ptr<Segments> midi;          // MIDI variant only

    juce::OwnedArray<Knob> knobs;            // left to right
    Knob *transition = nullptr, *vibRate = nullptr, *vibDepth = nullptr, *vibOnset = nullptr;
    Switch formant;
    Segments vibShape;

    juce::Array<juce::Rectangle<int>> sections;
    std::array<TracePoint, 256> incoming {};
    juce::String latencyTexts[3];
    int lastMode = -1;                       // voice type and quality the shown latency belongs to
    double lastLatency = 0.0, lastPoints = 0.0;
    int announcedKey = 0;                    // serial of the last received key that was shown
};

class Editor final : public juce::AudioProcessorEditor,
                     private juce::ChangeListener,
                     private juce::Timer
{
public:
    explicit Editor (Processor&);
    ~Editor() override;
    void paint (juce::Graphics&) override;
    void resized() override;

private:
    void changeListenerCallback (juce::ChangeBroadcaster*) override;
    void timerCallback() override                                     { if (isShowing()) panel.refresh(); }
    void onFrame (double seconds);

    Processor& sgProcessor;
    juce::SharedResourcePointer<Appearance> appearance;
    Look look;
    MainPanel panel;
    juce::TooltipWindow tooltips { &panel, 650 };
    double lastFrame = 0.0;
    bool ready = false;
    juce::VBlankAttachment vblank;
};
} // namespace ovt::ui
