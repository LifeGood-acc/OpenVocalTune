#include "Keyboard.h"

namespace ovt::ui
{
using namespace juce;

namespace
{
constexpr bool isBlack (int pc) noexcept   { return pc == 1 || pc == 3 || pc == 6 || pc == 8 || pc == 10; }
}

struct Keyboard::Key final : public Button
{
    Key (Keyboard& k, int pitchClass) : Button (noteName (pitchClass, false)), owner (k), pc (pitchClass)
    {
        setMouseClickGrabsKeyboardFocus (false);
        setClickingTogglesState (false);
        setToggleable (true);
        setTooltip ("Click to allow or forbid this note. The first click copies the current scale and switches to Custom.");
        updateTitle();
    }

    void updateTitle()   { setTitle (noteName (pc, false) + (getToggleState() ? ", allowed" : ", not used")); }

    using Button::clicked;
    void clicked() override                       { NullCheckedInvocation::invoke (owner.onToggle, pc); }
    void focusGained (FocusChangeType) override   { repaint(); }
    void focusLost (FocusChangeType) override     { repaint(); }

    void paintButton (Graphics& g, bool over, bool down) override
    {
        const auto black = isBlack (pc);
        const auto on = getToggleState();
        auto area = getLocalBounds().toFloat().reduced (black ? 0.0f : 0.75f, 0.0f);

        const auto& t = theme();
        const auto lit = on && ! dimmed;
        auto fill = black ? (lit ? t.blackOn : t.blackOff) : (lit ? t.whiteOn : t.whiteOff);
        auto ink = black ? (lit ? t.blackOnInk : t.blackOffInk) : (lit ? t.whiteOnInk : t.whiteOffInk);
        if (sounding)
        {
            fill = t.accent;
            ink = t.accentInk;
        }
        if (over || down)
            fill = fill.interpolatedWith (fill.getPerceivedBrightness() > 0.5f ? Colours::black : Colours::white, down ? 0.2f : 0.1f);

        Path shape;
        shape.addRoundedRectangle (area.getX(), area.getY(), area.getWidth(), area.getHeight(), 3.0f, 3.0f, false, false, true, true);
        if (black)
        {
            g.setColour (theme().strip);
            g.fillRect (getLocalBounds());
            shape.clear();
            area = area.reduced (1.5f, 0.0f).withTrimmedBottom (1.5f);
            shape.addRoundedRectangle (area.getX(), area.getY(), area.getWidth(), area.getHeight(), 2.5f, 2.5f, false, false, true, true);
        }
        g.setColour (fill);
        g.fillPath (shape);

        g.setColour (ink);
        g.setFont (on ? fonts->medium (12.5f) : fonts->regular (12.5f));
        const auto nameArea = area.withTop (area.getBottom() - 21.0f);
        g.drawText (getName(), nameArea, Justification::centred, false);

        if (isRoot)
            g.fillEllipse (Rectangle<float> (5.0f, 5.0f).withCentre ({ area.getCentreX(), nameArea.getY() - 3.0f }));

        if (showsFocus (*this))
        {
            g.setColour (ink);
            g.strokePath (shape, PathStrokeType (2.0f), AffineTransform::scale (0.92f, 0.95f, area.getCentreX(), area.getCentreY()));
        }
    }

    Keyboard& owner;
    const int pc;
    bool isRoot = false, sounding = false, dimmed = false;
    SharedResourcePointer<Fonts> fonts;
};

Keyboard::Keyboard()
{
    setTitle ("Scale notes");
    for (const auto black : { false, true })                    // black keys on top
        for (int pc = 0; pc < 12; ++pc)
            if (isBlack (pc) == black)
            {
                keys[(size_t) pc] = std::make_unique<Key> (*this, pc);
                addAndMakeVisible (*keys[(size_t) pc]);
            }
    for (int pc = 0; pc < 12; ++pc)
        keys[(size_t) pc]->setExplicitFocusOrder (pc + 1);
    setFocusContainerType (FocusContainerType::focusContainer);
}

Keyboard::~Keyboard() = default;

void Keyboard::setState (uint16_t mask, int root, int soundingPc, bool dim)
{
    for (int pc = 0; pc < 12; ++pc)
    {
        auto& key = *keys[(size_t) pc];
        const auto on = (mask >> pc & 1) != 0;
        const auto rootHere = pc == root, soundingHere = pc == soundingPc;
        if (key.getToggleState() == on && key.isRoot == rootHere && key.sounding == soundingHere && key.dimmed == dim)
            continue;
        key.isRoot = rootHere;
        key.sounding = soundingHere;
        key.dimmed = dim;
        if (key.getToggleState() != on)
        {
            key.setToggleState (on, dontSendNotification);
            key.updateTitle();
        }
        key.repaint();
    }
}

void Keyboard::resized()
{
    const auto whiteWidth = (float) getWidth() / 7.0f;
    const auto blackWidth = whiteWidth * 0.66f;
    int white = 0;
    for (int pc = 0; pc < 12; ++pc)
    {
        if (isBlack (pc))
            keys[(size_t) pc]->setBounds (Rectangle<float> ((float) white * whiteWidth - blackWidth * 0.5f, 0.0f, blackWidth, (float) getHeight() * 0.6f).toNearestInt());
        else
        {
            const auto left = roundToInt ((float) white * whiteWidth), right = roundToInt ((float) (white + 1) * whiteWidth);
            keys[(size_t) pc]->setBounds (left, 0, right - left, getHeight());
            ++white;
        }
    }
}
} // namespace ovt::ui
