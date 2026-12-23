#pragma once
// One octave that shows which notes are allowed. Clicking a key allows or forbids that note.
#include "Theme.h"
#include <functional>

namespace ovt::ui
{
class Keyboard final : public juce::Component
{
public:
    Keyboard();
    ~Keyboard() override;
    std::function<void (int)> onToggle;                          // pitch class 0..11
    void setState (uint16_t mask, int root, int sounding, bool dimmed);   // sounding: current target pitch class or -1
    void resized() override;

private:
    struct Key;
    std::array<std::unique_ptr<Key>, 12> keys;
};
} // namespace ovt::ui
