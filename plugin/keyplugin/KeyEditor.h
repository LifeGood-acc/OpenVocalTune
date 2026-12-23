#pragma once
// Editor of "OVT Key": which key is the beat in, and one button that sends it to every OVT plugin.
#include "KeyProcessor.h"
#include "../ui/Controls.h"

namespace ovt::ui
{
// One octave as a bar display: how strongly each note is present in the beat, and which notes belong to the key.
class ChromaKeys final : public juce::Component,
                         public juce::SettableTooltipClient
{
public:
    ChromaKeys();
    void set (const std::array<float, 12>& chroma, uint16_t mask, int root);    // root -1 = no key yet
    void paint (juce::Graphics&) override;
private:
    juce::SharedResourcePointer<Fonts> fonts;
    std::array<float, 12> levels {};
    uint16_t mask = 0;
    int root = -1;
};

// Shows what can be dropped, the progress and the outcome. A click opens a file chooser. The drop itself is taken by the whole window.
class DropZone final : public juce::Button
{
public:
    explicit DropZone (KeyProcessor&);
    void refresh();
    void setHover (bool isOver, bool readable);
    void reject (const juce::String& message);           // shown until the next drop
    void paintButton (juce::Graphics&, bool over, bool down) override;
    void resized() override;
private:
    using juce::Button::clicked;
    void clicked() override;
    KeyProcessor& processor;
    juce::SharedResourcePointer<Fonts> fonts;
    PushButton cancel;
    KeyProcessor::FileJob job;
    juce::String formats, rejection;
    bool hovering = false, hoverReadable = false;
    std::unique_ptr<juce::FileChooser> chooser;
};

class KeyPanel final : public Panel
{
public:
    static constexpr int width = 540, height = 384;

    explicit KeyPanel (KeyProcessor&);
    void refresh();
    void fileOver (bool isOver, const juce::StringArray&);
    void fileDropped (const juce::StringArray&);

    void paint (juce::Graphics&) override;
    void resized() override;

private:
    void showKeyMenu();
    void choose (KeyCandidate);
    void sendKey();
    juce::String statusLine() const;

    KeyProcessor& processor;
    juce::SharedResourcePointer<Fonts> fonts;
    Wordmark logo;
    ThemeButton themes;
    PushButton hold, again, change;
    PushButton alternatives[2];
    DropZone drop;
    ChromaKeys keys;
    Switch concertA;
    PushButton send;

    KeyResult result;
    KeyCandidate chosen, offered[2];
    bool hasKey = false, corrected = false, sendFailed = false;
    juce::String status, certainty, tuning, feedback;
    bool feedbackGood = false;
};

class KeyEditor final : public juce::AudioProcessorEditor,
                        public juce::FileDragAndDropTarget,
                        private juce::ChangeListener,
                        private juce::Timer
{
public:
    explicit KeyEditor (KeyProcessor&);
    ~KeyEditor() override;
    void paint (juce::Graphics& g) override                                 { g.fillAll (theme().body); }
    void resized() override;

    bool isInterestedInFileDrag (const juce::StringArray&) override         { return true; }   // unreadable files get an explanation
    void fileDragEnter (const juce::StringArray& f, int, int) override      { panel.fileOver (true, f); }
    void fileDragExit (const juce::StringArray& f) override                 { panel.fileOver (false, f); }
    void filesDropped (const juce::StringArray& f, int, int) override       { panel.fileDropped (f); }

private:
    void changeListenerCallback (juce::ChangeBroadcaster*) override;
    void timerCallback() override                                           { if (isShowing()) panel.refresh(); }

    KeyProcessor& keyProcessor;
    juce::SharedResourcePointer<Appearance> appearance;
    Look look;
    KeyPanel panel;
    juce::TooltipWindow tooltips { &panel, 650 };
    bool ready = false;
};
} // namespace ovt::ui
