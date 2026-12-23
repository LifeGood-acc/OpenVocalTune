#pragma once
// Colours, fonts and the look of standard widgets. Every colour is a role in a Theme, so that a theme can change surfaces, keyboard,
// knobs and lettering as well. One rule holds in all of them: the accent means "tuned" (corrected line, target notes, control values).
#include <array>
#include <juce_gui_basics/juce_gui_basics.h>

namespace ovt::ui
{
enum class ThemeId { chrome, neon, cobalt, carbon, count };
enum class KnobStyle { machined, glow, solid, flat };
enum class DisplayFace { barlow, chakra, outfit, fira };

struct Theme
{
    const char* name;

    juce::Colour body, bodyEnd;                           // window, top to bottom
    juce::Colour strip, line;                             // raised strip with the keyboard; dividers and unused scales
    juce::Colour control, controlHi, menu;                // buttons and menus, hovered, pop-up menus
    juce::Colour text, muted;                             // on all of the above

    juce::Colour display, lane, laneRoot;                 // graph and other screens; lanes of the allowed notes, of the root
    juce::Colour displayText, displayMuted, displayLine;  // on screens

    juce::Colour accent, accentInk;                       // "tuned", and lettering on it
    juce::Colour accentText;                              // the accent as lettering on the body
    juce::Colour corrected, sung;                         // the two lines of the graph; always different in width and brightness, too

    juce::Colour note, noteEdge, noteInk;                 // notes in the Notes view the plug-in tunes by itself. Set by hand: accent and accentInk

    juce::Colour whiteOn, whiteOff, blackOn, blackOff;    // keys: allowed, not allowed
    juce::Colour whiteOnInk, whiteOffInk, blackOnInk, blackOffInk;

    juce::Colour knob, knobEdge, pointer, track;
    KnobStyle knobStyle;
    float corner;                                         // rounding of buttons
    float targetAlpha;                                    // blocks behind the corrected line
    DisplayFace face;                                     // wordmark and note names
    float faceScale;
};

const Theme& themeFor (ThemeId) noexcept;
const Theme& theme() noexcept;                            // the current one, shared by all editors in the process. Message thread
ThemeId currentTheme() noexcept;
void fillBody (juce::Graphics&, const juce::Component&);  // the part of the window background behind a component of the panel

// The user's choice of a theme: one setting for all instances and for OVT Key, kept in the user's settings folder and not in the
// project. Every open editor of the process listens and changes at once; other processes notice when they open their next window.
// A setting that cannot be read or written is no error, the choice then lasts as long as the process.
class Appearance final : public juce::ChangeBroadcaster
{
public:
    void load();                                          // once per editor, when it opens
    void choose (ThemeId);                                // by the user: applies, tells the editors and saves
private:
    void apply (ThemeId);
};

// Shared by all open editors, so a second instance costs no extra font memory.
struct Fonts
{
    Fonts();
    juce::Font regular (float size) const;   // size = em height in pixels at 100 %
    juce::Font medium  (float size) const;
    juce::Font display (float size) const;   // wordmark and note names
private:
    juce::Typeface::Ptr regularFace, mediumFace;
    std::array<juce::Typeface::Ptr, 4> displayFaces;      // by DisplayFace
};

class Look final : public juce::LookAndFeel_V4
{
public:
    Look();
    void themeChanged (juce::Component& editor);
    const Fonts& fonts() const noexcept { return *sharedFonts; }

    void drawComboBox (juce::Graphics&, int, int, bool, int, int, int, int, juce::ComboBox&) override;
    juce::Font getComboBoxFont (juce::ComboBox&) override;
    void positionComboBoxText (juce::ComboBox&, juce::Label&) override;

    juce::Font getPopupMenuFont() override;
    void drawPopupMenuBackground (juce::Graphics&, int, int) override;
    void drawPopupMenuItem (juce::Graphics&, const juce::Rectangle<int>&, bool, bool, bool, bool, bool, const juce::String&,
                            const juce::String&, const juce::Drawable*, const juce::Colour*) override;
    void getIdealPopupMenuItemSize (const juce::String&, bool, int, int&, int&) override;
    void drawPopupMenuSectionHeader (juce::Graphics&, const juce::Rectangle<int>&, const juce::String&) override;

    juce::Label* createSliderTextBox (juce::Slider&) override;
    void drawLabel (juce::Graphics&, juce::Label&) override;
    void fillTextEditorBackground (juce::Graphics&, int, int, juce::TextEditor&) override;
    void drawTextEditorOutline (juce::Graphics&, int, int, juce::TextEditor&) override;

    juce::PopupMenu::Options getOptionsForComboBoxPopupMenu (juce::ComboBox&, juce::Label&) override;
    juce::Component* getParentComponentForMenuOptions (const juce::PopupMenu::Options&) override;

    juce::Rectangle<int> getTooltipBounds (const juce::String&, juce::Point<int>, juce::Rectangle<int>) override;
    void drawTooltip (juce::Graphics&, const juce::String&, int, int) override;
    void drawCornerResizer (juce::Graphics&, int, int, bool, bool) override;

private:
    void applyColours();
    juce::SharedResourcePointer<Fonts> sharedFonts;
    juce::TextLayout tooltipLayout (const juce::String&) const;
};

// Menus open inside the editor instead of in a window of their own: Logic hosts Audio Units in another process, where separate
// desktop windows can end up behind the plug-in window or lose the keyboard. Every menu of the UI starts from these options.
juce::PopupMenu::Options menuOptions (juce::Component& target);
juce::Component* menuParent (juce::Component* target);          // the panel that fills the editor, or nullptr

void drawChevron (juce::Graphics&, juce::Rectangle<float> area, float angle, juce::Colour);   // angle 0 = pointing down
void drawFocus (juce::Graphics&, juce::Rectangle<float>, float corner, bool onScreen = false);

// The focus ring is for people who navigate with the keyboard: a key press shows it, a mouse click hides it. Message thread only.
inline bool keyboardNavigation = false;
inline bool showsFocus (const juce::Component& c)   { return keyboardNavigation && c.hasKeyboardFocus (true); }
juce::String keyName (int key, bool minor);                                                     // "F minor"
juce::String certaintyWord (float value, float likely, float veryLikely);                      // "Uncertain", "Likely", "Very likely"
juce::String noteName (int midi, bool withOctave);                                             // C3 = 60, as Logic and Live show it
} // namespace ovt::ui
