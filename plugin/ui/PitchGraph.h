#pragma once
// Scrolling pitch display. The voice as sung is a ribbon whose width follows the loudness, the corrected pitch a narrow line,
// and every target note a block in its lane. Drawing works on fixed buffers, so a frame allocates next to nothing.
#include "Theme.h"
#include "../../dsp/engine/Engine.h"

namespace ovt::ui
{
inline constexpr float pitchLabelWidth = 34.0f;          // note names at the left edge

// The background of both views: a lane per allowed note, the root brighter, with their names. No names above `labelsFrom`. Lanes lower than
// the lettering show the root only, or with `allThatFit` every name that has room beside its neighbours.
void paintPitchLanes (juce::Graphics&, juce::Rectangle<float> area, float top, float bottom, uint16_t mask, int root, const juce::Font&, float labelsFrom,
                      bool allThatFit = false);

class PitchGraph final : public juce::Component,
                         public juce::SettableTooltipClient
{
public:
    static constexpr double secondsShown = 6.0, secondsPerPoint = 0.010;

    PitchGraph();

    void push (const TracePoint*, int count);
    bool advance (double nowSeconds);                    // once per display frame; repaints only if something moves. true = moving
    void setScale (uint16_t mask, int root);             // root -1 = none
    void setBypassed (bool);
    void setCoveredTop (int height)                      { coveredTop = height; }   // something lies over the names there
    const TracePoint& latest() const noexcept            { return newest; }

    void paint (juce::Graphics&) override;

private:
    static constexpr int capacity = 1024;                // power of two, more than secondsShown plus the largest host block
    struct Ribbon;

    const TracePoint& at (juce::int64 index) const noexcept   { return points[(size_t) (index & (capacity - 1))]; }
    float yFor (float midi) const noexcept               { return ((top - midi) / (top - bottom)) * (float) getHeight(); }
    void followRange (double dt);
    void paintTargets (juce::Graphics&, juce::int64 first, juce::int64 last);
    void paintLine (juce::Graphics&, juce::int64 first, juce::int64 last, float TracePoint::* pitch, bool byLevel, juce::Colour);
    float xFor (juce::int64 index) const noexcept;

    std::array<TracePoint, capacity> points {};
    TracePoint newest;
    juce::int64 written = 0;                             // points received so far
    double shown = 0.0;                                  // scroll position in points, runs smoothly behind `written`
    double lastTime = 0.0;
    juce::int64 lastVoiced = -capacity;
    float top = 64.0f, bottom = 50.0f;                   // visible range in semitones
    uint16_t mask = 0x0fff;
    int root = 0, coveredTop = 0;
    bool bypassed = false, rangeMoving = false, dirty = true, everVoiced = false;

    juce::SharedResourcePointer<Fonts> fonts;
    juce::Font laneFont, hintFont;
    juce::Path ribbon;
    std::array<juce::Point<float>, capacity> line {};
    std::array<float, capacity> halfWidth {};
};
} // namespace ovt::ui
