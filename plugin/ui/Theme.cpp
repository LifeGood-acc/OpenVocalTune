#include "Theme.h"
#include "BinaryData.h"
#include <juce_audio_processors/juce_audio_processors.h>

namespace ovt::ui
{
using namespace juce;

namespace
{
constexpr int menuItemHeight = 26;

Font make (const Typeface::Ptr& face, float size)
{
    // Lining figures of equal width: values do not jitter while they change.
    return Font (FontOptions (face).withPointHeight (size)
                                   .withFeatureSetting ({ FontFeatureTag ("tnum"), FontFeatureSetting::featureEnabled })
                                   .withFeatureSetting ({ FontFeatureTag ("lnum"), FontFeatureSetting::featureEnabled }));
}
}

const Theme& themeFor (ThemeId id) noexcept
{
    using C = Colour;
    static const std::array<Theme, (size_t) ThemeId::count> themes
    { {
        // Studio hardware: silver front, black screens, graphite caps, one signal red
        { "Chrome",
          C (0xffdfe2e6), C (0xffcdd1d7), C (0xffbcc2c9), C (0xff9ea5ae),
          C (0xfff2f4f6), C (0xffffffff), C (0xfff7f8fa),
          C (0xff14171b), C (0xff3d444d),
          C (0xff0a0b0d), C (0xff191b1f), C (0xff2b2e34),
          C (0xfff2f4f6), C (0xffa4abb4), C (0xff3a3f46),
          C (0xffd6201a), C (0xffffffff), C (0xffb01510),
          C (0xffff4a3d), C (0xffd4dbe3),
          C (0xffa3b0bd), C (0xffe6ecf2), C (0xff0a0b0d),
          C (0xffffffff), C (0xffa7aeb7), C (0xff17191d), C (0xff8b939d),
          C (0xff14171b), C (0xff2b3138), C (0xffffffff), C (0xff111418),
          C (0xff2c2f35), C (0xfff8f9fb), C (0xffffffff), C (0xffa3aab3),
          KnobStyle::machined, 3.0f, 0.30f, DisplayFace::barlow, 1.06f },

        // Night studio: blue-black, pink and cyan light
        { "Neon",
          C (0xff0e1026), C (0xff0a0b1c), C (0xff161937), C (0xff343a6e),
          C (0xff242a55), C (0xff343c78), C (0xff1c2146),
          C (0xfff3f4ff), C (0xffa6aedb),
          C (0xff06071a), C (0xff11143a), C (0xff232868),
          C (0xfff3f4ff), C (0xffa6aedb), C (0xff343a6e),
          C (0xffff3d9a), C (0xff1a0211), C (0xffff6db3),
          C (0xffff3d9a), C (0xff19e3f2),
          C (0xff6f57f2), C (0xffc6bcff), C (0xffffffff),
          C (0xffe9ebff), C (0xff20254c), C (0xff7b63ff), C (0xff06071a),
          C (0xff0e1026), C (0xffa6aedb), C (0xff06071a), C (0xffa6aedb),
          C (0xff161937), C (0xff3d4585), C (0xffffffff), C (0xff2c3263),
          KnobStyle::glow, 9.0f, 0.22f, DisplayFace::chakra, 0.88f },

        // One saturated blue, white caps, coral
        { "Cobalt",
          C (0xff123acb), C (0xff123acb), C (0xff0e2da2), C (0xff4a6cf0),
          C (0xff0b2688), C (0xff081c69), C (0xff0b2688),
          C (0xffffffff), C (0xffd3ddff),
          C (0xff071a63), C (0xff0f2d92), C (0xff1b45c4),
          C (0xffffffff), C (0xffbccaff), C (0xff3557cf),
          C (0xffff7a66), C (0xff230a06), C (0xffffb3a6),
          C (0xffff7a66), C (0xffb9ccff),
          C (0xff9db4ff), C (0xffe6ecff), C (0xff071a63),
          C (0xffffffff), C (0xff1c43c9), C (0xff071a63), C (0xff2f58e6),
          C (0xff0b2688), C (0xffd3ddff), C (0xffffffff), C (0xffffffff),
          C (0xffffffff), C (0xffffffff), C (0xff123acb), C (0xff0b2688),
          KnobStyle::solid, 15.0f, 0.34f, DisplayFace::outfit, 0.86f },

        // Neutral like the hosts' own dark mode, one ice blue
        { "Carbon",
          C (0xff282828), C (0xff282828), C (0xff333333), C (0xff4d4d4d),
          C (0xff454545), C (0xff525252), C (0xff3a3a3a),
          C (0xffffffff), C (0xffc8c8c8),
          C (0xff141414), C (0xff202020), C (0xff343434),
          C (0xffffffff), C (0xffb0b0b0), C (0xff454545),
          C (0xff86d5ff), C (0xff06202e), C (0xff86d5ff),
          C (0xff86d5ff), C (0xff9c9c9c),
          C (0xff999999), C (0xffe0e0e0), C (0xff101010),
          C (0xfff0f0f0), C (0xff454545), C (0xff5d9dbf), C (0xff1a1a1a),
          C (0xff1a1a1a), C (0xffc0c0c0), C (0xff061118), C (0xffb0b0b0),
          C (0xff1d1d1d), C (0xff5e5e5e), C (0xffffffff), C (0xff4d4d4d),
          KnobStyle::flat, 4.0f, 0.24f, DisplayFace::fira, 0.94f },
    } };
    return themes[(size_t) jlimit (0, (int) ThemeId::count - 1, (int) id)];
}

namespace { ThemeId activeTheme = ThemeId::chrome; }

const Theme& theme() noexcept          { return themeFor (activeTheme); }
ThemeId currentTheme() noexcept        { return activeTheme; }

namespace
{
constexpr auto themeKey = "appearance";

std::unique_ptr<PropertiesFile> openSettings()
{
    // In the folder where the sent key is kept as well
    const auto base = File::getSpecialLocation (File::userApplicationDataDirectory);
   #if JUCE_MAC
    const auto folder = base.getChildFile ("Application Support/Open Vocal Tune");
   #else
    const auto folder = base.getChildFile ("Open Vocal Tune");
   #endif
    PropertiesFile::Options options;
    options.millisecondsBeforeSaving = -1;               // saved explicitly, no timer
    return std::make_unique<PropertiesFile> (folder.getChildFile ("appearance.settings"), options);
}
}

void Appearance::load()
{
    const auto saved = openSettings()->getValue (themeKey);
    for (int i = 0; i < (int) ThemeId::count; ++i)
        if (saved == themeFor ((ThemeId) i).name)
            apply ((ThemeId) i);
}

void Appearance::choose (ThemeId id)
{
    if (id == activeTheme)
        return;
    apply (id);
    const auto settings = openSettings();
    settings->setValue (themeKey, String (theme().name));
    settings->saveIfNeeded();
}

void Appearance::apply (ThemeId id)
{
    if (id == activeTheme)
        return;
    activeTheme = id;
    sendSynchronousChangeMessage();
}

void fillBody (Graphics& g, const Component& c)
{
    const auto& t = theme();
    const auto* panel = c.getParentComponent();
    const auto isPanel = panel == nullptr || dynamic_cast<const AudioProcessorEditor*> (panel) != nullptr;
    const auto top = isPanel ? 0.0f : (float) -c.getY();
    const auto height = (float) (isPanel ? c.getHeight() : panel->getHeight());
    if (t.body == t.bodyEnd)
        g.setColour (t.body);
    else
        g.setGradientFill (ColourGradient::vertical (t.body, top, t.bodyEnd, top + height));
    g.fillRect (c.getLocalBounds());
}

//======================================================================================================
Fonts::Fonts()
    : regularFace (Typeface::createSystemTypefaceFor (BinaryData::FiraSansRegular_ttf, (size_t) BinaryData::FiraSansRegular_ttfSize)),
      mediumFace  (Typeface::createSystemTypefaceFor (BinaryData::FiraSansMedium_ttf,  (size_t) BinaryData::FiraSansMedium_ttfSize)),
      displayFaces { Typeface::createSystemTypefaceFor (BinaryData::BarlowSemiCondensedSemiBold_ttf, (size_t) BinaryData::BarlowSemiCondensedSemiBold_ttfSize),
                     Typeface::createSystemTypefaceFor (BinaryData::ChakraPetchSemiBold_ttf, (size_t) BinaryData::ChakraPetchSemiBold_ttfSize),
                     Typeface::createSystemTypefaceFor (BinaryData::OutfitSemiBold_ttf, (size_t) BinaryData::OutfitSemiBold_ttfSize),
                     mediumFace }
{
}

Font Fonts::regular (float size) const  { return make (regularFace, size); }
Font Fonts::medium  (float size) const  { return make (mediumFace, size); }
Font Fonts::display (float size) const  { return make (displayFaces[(size_t) theme().face], size * theme().faceScale); }

//======================================================================================================
Look::Look()   { applyColours(); }

void Look::themeChanged (Component& editor)
{
    applyColours();
    editor.sendLookAndFeelChange();
    editor.repaint();
}

void Look::applyColours()
{
    setColour (ResizableWindow::backgroundColourId, theme().body);
    setColour (Label::textColourId, theme().text);
    setColour (Label::textWhenEditingColourId, theme().displayText);
    setColour (TextEditor::textColourId, theme().displayText);
    setColour (TextEditor::backgroundColourId, theme().display);
    setColour (TextEditor::highlightColourId, theme().accent);
    setColour (TextEditor::highlightedTextColourId, theme().accentInk);
    setColour (TextEditor::outlineColourId, theme().line);
    setColour (TextEditor::focusedOutlineColourId, theme().accent);
    setColour (CaretComponent::caretColourId, theme().corrected);
    setColour (ComboBox::textColourId, theme().text);
    setColour (PopupMenu::backgroundColourId, theme().menu);
    setColour (PopupMenu::textColourId, theme().text);
    setColour (PopupMenu::headerTextColourId, theme().muted);
    setColour (Slider::textBoxTextColourId, theme().text);
}

//======================================================================================================
void Look::drawComboBox (Graphics& g, int w, int h, bool, int, int, int, int, ComboBox& box)
{
    const auto area = Rectangle<int> (w, h).toFloat();
    const auto alpha = box.isEnabled() ? 1.0f : 0.45f;
    g.setColour ((box.isMouseOver (true) ? theme().controlHi : theme().control).withMultipliedAlpha (alpha));
    g.fillRoundedRectangle (area, theme().corner);
    drawChevron (g, area.withLeft (area.getRight() - 22.0f).withSizeKeepingCentre (8.0f, 5.0f), 0.0f, theme().muted.withMultipliedAlpha (alpha));

    if (showsFocus (box))
        drawFocus (g, area, theme().corner);
}

Font Look::getComboBoxFont (ComboBox&)   { return fonts().regular (13.5f); }

void Look::positionComboBoxText (ComboBox& box, Label& label)
{
    label.setBounds (theme().corner > 8.0f ? 8 : 4, 0, box.getWidth() - (theme().corner > 8.0f ? 30 : 26), box.getHeight());
    label.setFont (getComboBoxFont (box));
    label.setMinimumHorizontalScale (0.85f);
}

//======================================================================================================
Font Look::getPopupMenuFont()   { return fonts().regular (13.5f); }

void Look::drawPopupMenuBackground (Graphics& g, int w, int h)
{
    g.fillAll (theme().menu);
    g.setColour (theme().line);
    g.drawRect (0, 0, w, h);
}

void Look::drawPopupMenuItem (Graphics& g, const Rectangle<int>& area, bool isSeparator, bool isActive, bool isHighlighted, bool isTicked,
                              bool hasSubMenu, const String& text, const String& shortcut, const Drawable* icon, const Colour* textColour)
{
    if (isSeparator)
    {
        g.setColour (theme().line);
        g.fillRect (area.reduced (10, 0).withSizeKeepingCentre (area.getWidth() - 20, 1));
        return;
    }

    if (isHighlighted && isActive)
    {
        g.setColour (theme().controlHi);
        g.fillRect (area.reduced (1, 0));
    }

    auto colour = isTicked ? theme().accentText : (textColour != nullptr ? *textColour : theme().text);
    g.setColour (colour.withMultipliedAlpha (isActive ? 1.0f : 0.4f));
    g.setFont (isTicked ? fonts().medium (13.5f) : getPopupMenuFont());

    auto r = area.reduced (12, 0);
    if (icon != nullptr)
    {
        const auto place = r.removeFromLeft (32).toFloat().withSizeKeepingCentre (32.0f, 14.0f);
        icon->drawWithin (g, place, RectanglePlacement::centred, isActive ? 1.0f : 0.4f);
        g.setColour (theme().muted);
        g.drawRect (place.expanded (1.0f), 1.0f);
        g.setColour (colour);
        r.removeFromLeft (10);
    }
    if (hasSubMenu)
        drawChevron (g, r.removeFromRight (14).toFloat().withSizeKeepingCentre (8.0f, 5.0f), -MathConstants<float>::halfPi, theme().muted);
    if (shortcut.isNotEmpty())
    {
        Graphics::ScopedSaveState state (g);
        g.setColour (theme().muted);
        g.drawText (shortcut, r, Justification::centredRight);
    }
    g.drawText (text, r, Justification::centredLeft);
}

void Look::getIdealPopupMenuItemSize (const String& text, bool isSeparator, int, int& width, int& height)
{
    if (isSeparator)
    {
        width = 50;
        height = 9;
        return;
    }
    width = roundToInt (std::ceil (GlyphArrangement::getStringWidth (getPopupMenuFont(), text))) + 42;
    height = menuItemHeight;
}

PopupMenu::Options Look::getOptionsForComboBoxPopupMenu (ComboBox& box, Label& label)
{
    return LookAndFeel_V4::getOptionsForComboBoxPopupMenu (box, label).withParentComponent (menuParent (&box));
}

Component* Look::getParentComponentForMenuOptions (const PopupMenu::Options& options)
{
    if (auto* parent = options.getParentComponent())
        return parent;
    return menuParent (options.getTargetComponent());
}

Component* menuParent (Component* target)
{
    for (auto* c = target; c != nullptr; c = c->getParentComponent())
        if (dynamic_cast<AudioProcessorEditor*> (c->getParentComponent()) != nullptr)
            return c;
    return nullptr;
}

PopupMenu::Options menuOptions (Component& target)
{
    return PopupMenu::Options().withTargetComponent (target).withParentComponent (menuParent (&target));
}

void Look::drawPopupMenuSectionHeader (Graphics& g, const Rectangle<int>& area, const String& name)
{
    g.setFont (fonts().medium (12.5f));
    g.setColour (theme().muted);
    g.drawText (name, area.withTrimmedLeft (10), Justification::centredLeft);
}

//======================================================================================================
Label* Look::createSliderTextBox (Slider& slider)
{
    auto* label = LookAndFeel_V2::createSliderTextBox (slider);
    const double size = slider.getProperties().getWithDefault ("textSize", 13.0);
    label->setFont (size > 15.0 ? fonts().medium ((float) size) : fonts().regular ((float) size));
    label->setJustificationType (Justification::centred);
    label->setColour (Label::backgroundColourId, Colours::transparentBlack);
    label->setColour (Label::outlineColourId, Colours::transparentBlack);
    label->setBorderSize ({ 0, 0, 0, 0 });
    label->setMinimumHorizontalScale (0.8f);
    label->setKeyboardType (TextInputTarget::textKeyboard);
    label->setMouseCursor (MouseCursor::IBeamCursor);
    return label;
}

void Look::drawLabel (Graphics& g, Label& label)
{
    if (label.isBeingEdited())
        return;

    // The value of a knob is dimmed by the knob itself
    const auto alpha = label.isEnabled() || dynamic_cast<Slider*> (label.getParentComponent()) != nullptr ? 1.0f : 0.45f;
    if (label.isEditable() && label.isMouseOver() && label.isEnabled())
    {
        g.setColour (theme().control);
        g.fillRoundedRectangle (label.getLocalBounds().toFloat(), 3.0f);
    }
    g.setColour (label.findColour (Label::textColourId).withMultipliedAlpha (alpha));
    g.setFont (label.getFont());
    g.drawFittedText (label.getText(), label.getBorderSize().subtractedFrom (label.getLocalBounds()), label.getJustificationType(), 1,
                      label.getMinimumHorizontalScale());
}

void Look::fillTextEditorBackground (Graphics& g, int w, int h, TextEditor&)
{
    g.setColour (theme().display);
    g.fillRoundedRectangle (0.0f, 0.0f, (float) w, (float) h, 3.0f);
}

void Look::drawTextEditorOutline (Graphics& g, int w, int h, TextEditor& editor)
{
    g.setColour (editor.hasKeyboardFocus (true) ? theme().accent : theme().line);
    g.drawRoundedRectangle (Rectangle<int> (w, h).toFloat().reduced (0.5f), 3.0f, 1.0f);
}

//======================================================================================================
TextLayout Look::tooltipLayout (const String& text) const
{
    AttributedString s;
    s.setJustification (Justification::centredLeft);
    s.setLineSpacing (2.0f);
    s.append (text, fonts().regular (13.0f), theme().displayText);
    TextLayout layout;
    layout.createLayoutWithBalancedLineLengths (s, 270.0f);
    return layout;
}

Rectangle<int> Look::getTooltipBounds (const String& text, Point<int> pos, Rectangle<int> parent)
{
    const auto layout = tooltipLayout (text);
    const auto w = roundToInt (std::ceil (layout.getWidth())) + 20;
    const auto h = roundToInt (std::ceil (layout.getHeight())) + 14;
    return Rectangle<int> (pos.x > parent.getCentreX() ? pos.x - (w + 12) : pos.x + 18,
                           pos.y > parent.getCentreY() ? pos.y - (h + 8)  : pos.y + 18, w, h)
        .constrainedWithin (parent);
}

void Look::drawTooltip (Graphics& g, const String& text, int w, int h)
{
    g.fillAll (theme().display);
    g.setColour (theme().displayLine);
    g.drawRect (0, 0, w, h);
    tooltipLayout (text).draw (g, Rectangle<int> (w, h).toFloat().reduced (10.0f, 7.0f));
}

void Look::drawCornerResizer (Graphics& g, int w, int h, bool isOver, bool isDragging)
{
    g.setColour (isOver || isDragging ? theme().text : theme().muted.withAlpha (0.6f));
    const auto size = (float) jmin (w, h);
    for (const auto f : { 0.35f, 0.65f })
        g.drawLine ((float) w - size * f - 2.0f, (float) h - 3.0f, (float) w - 3.0f, (float) h - size * f - 2.0f, 1.2f);
}

//======================================================================================================
void drawChevron (Graphics& g, Rectangle<float> area, float angle, Colour colour)
{
    Path p;
    p.startNewSubPath (area.getTopLeft());
    p.lineTo (area.getCentreX(), area.getBottom());
    p.lineTo (area.getTopRight());
    g.setColour (colour);
    g.strokePath (p, PathStrokeType (1.6f, PathStrokeType::curved, PathStrokeType::rounded),
                  AffineTransform::rotation (angle, area.getCentreX(), area.getCentreY()));
}

void drawFocus (Graphics& g, Rectangle<float> area, float corner, bool onScreen)
{
    g.setColour (onScreen ? theme().displayText : theme().text);
    g.drawRoundedRectangle (area.reduced (0.75f), corner, 1.5f);
}

String keyName (int key, bool minor)   { return noteName (key, false) + (minor ? " minor" : " major"); }

String certaintyWord (float value, float likely, float veryLikely)
{
    return value < likely ? "Uncertain" : (value < veryLikely ? "Likely" : "Very likely");
}

String noteName (int midi, bool withOctave)
{
    static const char* const names[] { "C", "C#", "D", "Eb", "E", "F", "F#", "G", "Ab", "A", "Bb", "B" };
    const auto pitchClass = ((midi % 12) + 12) % 12;
    const auto octave = (midi - pitchClass) / 12 - 2;
    return withOctave ? names[pitchClass] + String (octave) : String (names[pitchClass]);
}
} // namespace ovt::ui
