#pragma once
// The recorded singing on the song's time axis, with a block for every note. Everything that is done to notes with the mouse or the
// keyboard happens here; buttons around it call the same functions. Message thread only.
//
// Pitches here count from Concert A, as the targets do: 69 is always in tune.
#include "PitchGraph.h"
#include "../processor/Processor.h"

namespace ovt::ui
{
class NoteArea final : public juce::Component,
                       public juce::SettableTooltipClient,
                       private juce::Timer
{
public:
    explicit NoteArea (Processor&);
    ~NoteArea() override;

    //---------------------------------------------------------------------------------------------- called by the owner
    void sync();                                         // notes, recording or a state of the processor changed
    void setScale (uint16_t mask, int root);             // as shown in the live graph
    void refreshSettings();                              // ten times a second: what the knobs mean for the estimated line
    void frame (double nowSeconds);                      // once per display frame; repaints only what moved
    void finishEdits();                                  // completes a drag or a series of key presses as an undo step
    void cancelEdits();                                  // takes back what is going on
    std::function<void()> onChange;                      // selection, view, tool or play line: whoever shows them looks again

    //---------------------------------------------------------------------------------------------- the visible part
    static constexpr double shortestView = 0.5, longestView = 2.0 * SungTake::maxSeconds;
    static constexpr float  rulerHeight = 17.0f;
    double viewStart() const noexcept                    { return start; }
    double viewLength() const noexcept                   { return length; }
    juce::Range<double> content() const;                 // everything recorded or cut into notes; empty if there is nothing
    double playPosition() const noexcept                 { return shownPosition; }       // -1 = none
    void showTime (double newStart, bool animated);
    void zoom (double factor, double fixedTime, bool animated);                          // > 1 = closer
    void zoomStep (bool closer);                         // buttons: around the play line if visible, else the middle
    void zoomToFit();
    void setFollowing (bool);                            // the view keeps up with the song
    bool isFollowing() const noexcept                    { return following; }
    const juce::String& currentHint() const noexcept     { return shownHint; }           // the owner shows it; empty = none
    bool editsWork() const noexcept                      { return knobs.on; }            // neither switched off nor paused by a different singing
    bool asksAboutFit() const noexcept;                  // the hint is about that, and an answer is wanted
    void userMovedView();                                // by hand: no longer follows while the song plays

    //---------------------------------------------------------------------------------------------- selection and edits
    struct Selection
    {
        int count = 0;
        bool allAutomatic = true, allAsSung = true, allOnNotes = true;         // allOnNotes: "to nearest note" would change nothing
        bool sameRetune = true, sameVibrato = true;
        float pitch = 0.0f;                              // of the note the selection was started with
        NoteMode mode = NoteMode::automatic;             // of that note
        float retuneMs = -1.0f, vibrato = 0.0f;          // of that note
        bool canJoin = false;
    };
    const Selection& selection() const noexcept          { return summary; }
    void selectAll();
    void selectNone();
    void toNearestNote();
    void asSung();
    void backToAutomatic();
    void joinSelected();                                 // neighbours among the selected ones; a single note with the next one
    void setSplitting (bool);                            // the next click on a note cuts it
    bool isSplitting() const noexcept                    { return splitting; }
    // Sliders for all selected notes: begin, set as often as needed, end = one undo step.
    void beginSetting();
    void setRetune (float ms);                           // -1 = as the main knob
    void setVibrato (float);
    void endSetting (const juce::String& name);

    float pitchOf (int index) const noexcept;            // where the block of a note is
    static bool isEdited (const Note&) noexcept;         // anything set by hand

    //---------------------------------------------------------------------------------------------- juce::Component
    void paint (juce::Graphics&) override;
    void resized() override;
    void mouseMove (const juce::MouseEvent&) override;
    void mouseExit (const juce::MouseEvent&) override;
    void mouseDown (const juce::MouseEvent&) override;
    void mouseDrag (const juce::MouseEvent&) override;
    void mouseUp (const juce::MouseEvent&) override;
    void mouseDoubleClick (const juce::MouseEvent&) override;
    void mouseWheelMove (const juce::MouseEvent&, const juce::MouseWheelDetails&) override;
    void mouseMagnify (const juce::MouseEvent&, float scale) override;
    bool keyPressed (const juce::KeyPress&) override;
    void focusGained (FocusChangeType) override;
    void focusLost (FocusChangeType) override;
    juce::String getTooltip() override;
    std::unique_ptr<juce::AccessibilityHandler> createAccessibilityHandler() override;

private:
    enum class Part { nothing, body, startEdge, endEdge, names };
    struct Hit { Part part = Part::nothing; int index = -1; };
    enum class Drag { none, pressed, notes, edge, frame, names };
    struct Automatic { std::uint32_t id; float sung, target; };
    struct Spot;                                         // the accessibility value

    const NoteList& notes() const noexcept               { return processor.notes(); }
    juce::Rectangle<float> pitchBounds() const           { return getLocalBounds().toFloat().withTrimmedTop (rulerHeight).withTrimmedLeft (pitchLabelWidth); }
    float  xFor (double time) const noexcept;
    double timeFor (float x) const noexcept;
    float  yFor (float midi) const noexcept;
    float  midiFor (float y) const noexcept;
    float  laneHeight() const noexcept;
    juce::Rectangle<float> blockOf (int index) const;
    int    firstEndingAfter (double time) const noexcept;
    int    indexOf (std::uint32_t id) const noexcept;
    void   rememberPlaces();
    std::uint32_t noteAt (juce::Range<double>) const noexcept;                           // the one that shares most time with it, 0 = none
    Hit    hitAt (juce::Point<float>) const;
    bool   hasHandle (int index, bool atStart) const;
    int    handledNote() const noexcept;                 // the one whose borders have handles, -1 = none
    float  nearestAllowed (float pitch) const noexcept;
    float  nextAllowed (float pitch, int direction) const noexcept;

    bool   isSelected (std::uint32_t id) const noexcept;
    void   select (std::vector<std::uint32_t>, std::uint32_t lead);
    void   toggle (std::uint32_t id);
    void   updateSummary();
    void   moveFocusTo (int index, bool extend);
    void   reveal (int index);
    juce::String describe (int index) const;
    void   announce (const juce::String&);

    void   edit (const juce::String& name, const std::function<bool (Note&)>& change);    // every selected note
    void   splitAt (std::uint32_t id, double time);
    bool   canJoinSelected() const;
    void   dragNotes (juce::Point<float> position, bool fine);
    void   dragEdge (float x);
    void   dragFrame (juce::Point<float> position, bool add);
    void   previewPitch (float difference);
    void   nudge (int direction, bool fine);
    void   beginPreview();
    void   endPreview (const juce::String& name, bool keep);
    void   edited();
    void   updateCursor (Hit, bool fine);
    void   showMenu (Hit, juce::Point<float>);
    void   timerCallback() override                      { finishEdits(); }

    void   scrollPitch (float semitones);
    double limitStart (double) const;
    bool   anyNoteInSight() const;                       // or no note at all in this part of the song
    void   followSinging (double dt);
    void   autoScroll (double dt);
    void   repaintPlayLine (double position);
    void   changed()                                     { juce::NullCheckedInvocation::invoke (onChange); }

    void   paintRuler (juce::Graphics&, juce::Rectangle<float> clip);
    void   paintBlocks (juce::Graphics&, double from, double to);
    void   paintMarks (juce::Graphics&, double from, double to);
    void   paintCurves (juce::Graphics&, double from, double to);
    void   addPhrase (bool singleFrames);
    void   paintReadout (juce::Graphics&);
    void   paintMessage (juce::Graphics&);
    struct Words { juce::String title, text; };
    Words  emptyWords() const;
    juce::String hint() const;
    void   updateHint();
    double firstStart (double playPosition) const;

    Processor& processor;
    juce::SharedResourcePointer<Fonts> fonts;
    juce::Font laneFont, labelFont, readoutFont, titleFont, textFont;

    // The view, and where it is moving to
    double start = 0.0, length = 7.0, wantedStart = 0.0, wantedLength = 7.0;
    float  top = 64.0f, bottom = 50.0f;
    bool   viewMoving = false, pitchFollows = true, followedPitch = true, pitchMoving = false, following = true, everShown = false;
    double lastFrame = 0.0, shownPosition = -1.0, drawnPosition = -1.0;
    bool   wasPlaying = false, wasRecording = false, snapPitch = false;                  // snap: no gliding to the next pitch range
    float  lastHeight = 0.0f;
    std::vector<float> sampled;
    juce::String shownHint, shownWords;

    // The key, and the main knobs
    uint16_t mask = 0x0fff;
    int root = 0;
    struct Knobs { float retuneMs = 20.0f, transitionMs = 0.0f, amount = 1.0f, natural = 0.0f, tuning = 0.0f; bool bypassed = false, on = true, paused = false; } knobs;

    std::vector<Automatic> automatic;                    // parallel to the notes: where the scale would put each
    std::vector<std::uint32_t> selected;                 // sorted
    struct Place { std::uint32_t id; juce::Range<double> time; };
    std::vector<Place> places;                           // of the selected and the held notes, sorted by id: finds them again under new ids
    std::uint32_t lead = 0;                              // the note the keyboard is on
    Selection summary;
    bool splitting = false;
    double cutTime = -1.0;                               // where the split tool points at
    std::uint32_t hovered = 0;

    // What the mouse or the keyboard is doing
    Drag drag = Drag::none;
    Hit  pressed;
    std::uint32_t pressedId = 0;
    juce::Point<float> pressedAt, lastAt;
    juce::ModifierKeys lastMods;
    bool   pressedNothing = true, addToSelection = false, collapseOnRelease = false, previewing = false, nudging = false, everDragged = false;
    float  rawMove = 0.0f, shownMove = 0.0f;             // semitones, before and after snapping
    float  snapsAgainFrom = -1.0f;                       // where Shift was let go, -1 = nowhere
    NoteList base;                                       // before the drag
    std::vector<float> basePitch;                        // parallel to it
    std::vector<std::uint32_t> selectedBefore;
    double frameTime = 0.0;                              // the corner of the selection frame that stays, in song time and pitch
    float  framePitch = 0.0f;
    juce::Rectangle<float> frameArea;

    juce::Path sungShape, tunedShape;
    struct Column { float x, sungLow, sungHigh, tunedLow, tunedHigh, level; bool tuned; };
    std::vector<Column> columns;                         // of one sung phrase
    std::vector<juce::Point<float>> upper, lower;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (NoteArea)
};
} // namespace ovt::ui
