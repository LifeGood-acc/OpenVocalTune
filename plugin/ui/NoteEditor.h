#pragma once
// The Notes view: a row of tools, the notes on the time axis and below them the whole recording at a glance. Takes the place of the live
// graph. The controls for selected notes are a component of their own, which the owner puts where the readout is.
#include "NoteBar.h"

namespace ovt::ui
{
class NoteEditor final : public juce::Component,
                         private juce::ChangeListener
{
public:
    static constexpr int toolHeight = 36, switchWidth = 108;     // the owner's "Graph | Notes" lies over the left end of the tools

    explicit NoteEditor (Processor&);
    ~NoteEditor() override;

    void refresh (uint16_t scaleMask, int root);                 // ten times a second
    void frame (double nowSeconds);                              // display refresh
    void finishEdits()                                           { area.finishEdits(); }
    NoteBar& noteBar() noexcept                                  { return bar; }
    std::function<void()> onSelection;                           // some notes are selected, or none any more
    void setLarge (bool);                                        // only the button; the owner makes the room
    std::function<void (bool)> onSize;                           // the user wants more room, or less again
    bool hasSelection() const noexcept                           { return area.selection().count > 0; }

    void paint (juce::Graphics&) override;
    void resized() override;
    void visibilityChanged() override;

private:
    class Overview;
    void changeListenerCallback (juce::ChangeBroadcaster*) override;
    void showState();
    void askToClear (bool);
    void showHint();

    Processor& processor;
    juce::SharedResourcePointer<Fonts> fonts;
    NoteArea area;
    NoteBar bar;
    std::unique_ptr<Overview> overview;
    PushButton record, split, join, farther, closer, fit, follow, clear, size, yes, no, moveNotes, useAnyway;
    Switch edits;
    bool asking = false, hadSelection = false, stale = false, large = false;
    juce::String hint, wayOut;                                   // what is going on, and what can be done about it
    juce::Rectangle<int> hintArea;                               // its own row, so that it never lies over notes
};
} // namespace ovt::ui
