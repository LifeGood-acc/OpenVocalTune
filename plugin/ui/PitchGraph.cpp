#include "PitchGraph.h"

namespace ovt::ui
{
using namespace juce;

namespace
{
constexpr float headSpace = 26.0f;       // room between the newest point and the right edge
constexpr float labelWidth = pitchLabelWidth;
constexpr float minSpan = 13.0f, maxSpan = 50.0f;
constexpr int   pointsPerSegment = 2;    // 20 ms per drawn segment is finer than one can see at this scroll speed
}

PitchGraph::PitchGraph()
    : laneFont (fonts->regular (12.0f)), hintFont (fonts->regular (15.0f))
{
    setOpaque (true);
    setInterceptsMouseClicks (true, false);
    ribbon.preallocateSpace (capacity * 8);
    setTitle ("Pitch graph");
}

void PitchGraph::push (const TracePoint* source, int count)
{
    for (int i = 0; i < count; ++i)
    {
        points[(size_t) (written & (capacity - 1))] = source[i];
        if (source[i].detectedMidi >= 0.0f)
        {
            lastVoiced = written;
            everVoiced = true;
        }
        ++written;
    }
    if (count > 0)
        newest = source[count - 1];
}

void PitchGraph::setScale (uint16_t newMask, int newRoot)
{
    if (mask != newMask || root != newRoot)
    {
        mask = newMask;
        root = newRoot;
        dirty = true;
    }
}

void PitchGraph::setBypassed (bool b)
{
    if (bypassed != b)
    {
        bypassed = b;
        dirty = true;
    }
}

bool PitchGraph::advance (double now)
{
    const auto dt = jlimit (0.0, 0.1, now - lastTime);
    lastTime = now;

    // Points arrive in bursts of one host block. Scroll at the nominal speed and steer gently towards a small reserve.
    const auto ahead = (double) written - shown;
    if (ahead > 40.0)
        shown = (double) written - 4.0;
    else if (ahead > 0.0)
        shown = jmin ((double) written, shown + dt / secondsPerPoint * jlimit (0.5, 2.0, 1.0 + 0.06 * (ahead - 4.0)));

    const auto moved = ahead > 0.0;
    const auto somethingVisible = (double) lastVoiced > shown - (secondsShown + 0.5) / secondsPerPoint;

    if (somethingVisible || rangeMoving)
        followRange (dt);

    const auto needed = dirty || rangeMoving || (moved && somethingVisible);
    if (needed)
        repaint();
    dirty = false;
    return needed;
}

void PitchGraph::followRange (double dt)
{
    float lo = 1000.0f, hi = -1000.0f;
    const auto last = (int64) shown;
    const auto first = jmax ((int64) 0, last - (int64) (secondsShown / secondsPerPoint));
    for (auto i = first; i < last; i += 3)
    {
        const auto& p = at (i);
        if (p.detectedMidi < 0.0f)
            continue;
        lo = jmin (lo, p.detectedMidi);
        hi = jmax (hi, p.detectedMidi);
        if (p.outputMidi >= 0.0f)
        {
            lo = jmin (lo, p.outputMidi);
            hi = jmax (hi, p.outputMidi);
        }
    }

    rangeMoving = false;
    if (hi < lo)
        return;

    // Move only when the singing gets close to an edge or the range has become far too large: a still background is easier to read.
    lo -= 2.0f;
    hi += 2.0f;
    const auto wantedSpan = jlimit (minSpan, maxSpan, hi - lo);
    const auto span = top - bottom;
    const auto inside = lo >= bottom - 0.01f && hi <= top + 0.01f;
    if (inside && span <= wantedSpan * 1.35f)
        return;

    const auto centre = (lo + hi) * 0.5f;
    const auto wantedTop = centre + wantedSpan * 0.5f, wantedBottom = centre - wantedSpan * 0.5f;
    const auto step = (float) (1.0 - std::exp (-dt * 5.0));
    top    += (wantedTop - top) * step;
    bottom += (wantedBottom - bottom) * step;
    rangeMoving = std::abs (wantedTop - top) + std::abs (wantedBottom - bottom) > 0.02f;
}

float PitchGraph::xFor (int64 index) const noexcept
{
    const auto perPoint = ((float) getWidth() - headSpace - labelWidth) / (float) (secondsShown / secondsPerPoint);
    return (float) getWidth() - headSpace - (float) (shown - (double) index) * perPoint;
}

//======================================================================================================
void PitchGraph::paint (Graphics& g)
{
    g.fillAll (theme().display);
    paintPitchLanes (g, getLocalBounds().toFloat(), top, bottom, mask, root, laneFont, (float) coveredTop);

    const auto last = (int64) shown;
    const auto first = jmax ((int64) 0, last - (int64) (secondsShown / secondsPerPoint) - 1);

    {
        Graphics::ScopedSaveState state (g);
        g.reduceClipRegion (getLocalBounds().withTrimmedLeft ((int) labelWidth));
        paintTargets (g, first, last);
        paintLine (g, first, last, &TracePoint::detectedMidi, true, theme().sung.withAlpha (0.78f));
        if (! bypassed)
            paintLine (g, first, last, &TracePoint::outputMidi, false, theme().corrected);
    }

    if (! everVoiced || bypassed)
    {
        g.setFont (hintFont);
        const auto message = bypassed ? "Bypassed: you hear the original voice" : "Play the track or sing to see the pitch";
        const auto box = getLocalBounds().toFloat().withSizeKeepingCentre (GlyphArrangement::getStringWidth (hintFont, message) + 32.0f, 34.0f);
        g.setColour (theme().display.withAlpha (0.9f));
        g.fillRoundedRectangle (box, 4.0f);
        g.setColour (theme().displayText);
        g.drawText (message, box, Justification::centred, false);
    }
}

void paintPitchLanes (Graphics& g, Rectangle<float> area, float top, float bottom, uint16_t mask, int root, const Font& font, float labelsFrom, bool allThatFit)
{
    const auto laneHeight = area.getHeight() / (top - bottom);
    const auto lowest = (int) std::floor (bottom - 0.5f), highest = (int) std::ceil (top + 0.5f);
    auto lastLabel = area.getBottom() + 100.0f;
    g.setFont (font);

    for (int midi = lowest; midi <= highest; ++midi)
    {
        const auto pc = ((midi % 12) + 12) % 12;
        const auto allowed = (mask >> pc & 1) != 0;
        const auto isRoot = pc == root;
        const auto lane = area.withY (area.getY() + (top - (float) midi - 0.5f) * laneHeight).withHeight (laneHeight);

        if (allowed)
        {
            g.setColour (isRoot ? theme().laneRoot : theme().lane);
            g.fillRect (lane.reduced (0.0f, jmin (1.0f, laneHeight * 0.06f)).getIntersection (area));
        }
        const auto labelFits = lane.getCentreY() > labelsFrom + 9.0f && lane.getCentreY() < area.getBottom() - 9.0f;
        auto hasRoom = laneHeight >= 13.0f || isRoot;
        if (! hasRoom && allThatFit)
        {
            hasRoom = lastLabel - lane.getCentreY() >= 13.0f;                        // lastLabel: the one below
            for (int above = 1; (float) above * laneHeight < 13.0f; ++above)         // the root goes first
                hasRoom = hasRoom && ((midi + above) % 12 + 12) % 12 != root;
        }
        if (allowed && labelFits && hasRoom)
        {
            lastLabel = lane.getCentreY();
            g.setColour (isRoot ? theme().displayText : theme().displayMuted);
            g.drawText (noteName (midi, isRoot || pc == 0), lane.withWidth (pitchLabelWidth - 7.0f).withSizeKeepingCentre (pitchLabelWidth - 7.0f, 16.0f),
                        Justification::centredRight, false);
        }
    }
}

void PitchGraph::paintTargets (Graphics& g, int64 first, int64 last)
{
    const auto laneHeight = (float) getHeight() / (top - bottom);
    g.setColour (theme().accent.withAlpha (bypassed ? 0.10f : theme().targetAlpha));

    for (auto i = first; i < last;)
    {
        const auto target = at (i).targetMidi;
        auto end = i + 1;
        while (end < last && exactlyEqual (at (end).targetMidi, target))
            ++end;

        if (target >= 0.0f)
            g.fillRect (Rectangle<float>::leftTopRightBottom (xFor (i), yFor (target + 0.5f), xFor (end), yFor (target + 0.5f) + laneHeight)
                            .reduced (0.0f, jmin (1.0f, laneHeight * 0.06f)));
        i = end;
    }
}

void PitchGraph::paintLine (Graphics& g, int64 first, int64 last, float TracePoint::* pitch, bool byLevel, Colour colour)
{
    // One polygon per sung phrase: along the upper side, back along the lower side. No stroker, no temporary paths.
    ribbon.clear();
    int count = 0;

    const auto flush = [&]
    {
        if (count == 1)
        {
            line[1] = line[0].translated (1.0f, 0.0f);
            halfWidth[1] = halfWidth[0];
            count = 2;
        }
        if (count >= 2)
        {
            const auto offset = [&] (int i)
            {
                const auto d = line[(size_t) jmin (i + 1, count - 1)] - line[(size_t) jmax (i - 1, 0)];
                const auto length = jmax (0.001f, std::sqrt (d.x * d.x + d.y * d.y));
                return Point<float> (-d.y / length, d.x / length) * halfWidth[(size_t) i];
            };
            ribbon.startNewSubPath (line[0] - offset (0));
            for (int i = 1; i < count; ++i)
                ribbon.lineTo (line[(size_t) i] - offset (i));
            for (int i = count; --i >= 0;)
                ribbon.lineTo (line[(size_t) i] + offset (i));
            ribbon.closeSubPath();
        }
        count = 0;
    };

    float previous = -1.0f;
    first -= first % pointsPerSegment;                      // fixed grid: the same points are drawn in every frame, nothing shimmers
    for (auto i = first; i < last; i += (last - 1 - i < pointsPerSegment && i != last - 1) ? last - 1 - i : pointsPerSegment)
    {
        const auto& p = at (i);
        const auto value = p.*pitch;
        if (value < 0.0f || (previous >= 0.0f && std::abs (value - previous) > 5.0f))
            flush();
        if (value >= 0.0f)
        {
            line[(size_t) count] = { xFor (i), yFor (value) };
            halfWidth[(size_t) count] = byLevel ? 0.8f + 2.6f * std::sqrt (jlimit (0.0f, 1.0f, p.level)) : 1.25f;
            ++count;
        }
        previous = value;
    }
    flush();

    if (! byLevel && theme().knobStyle == KnobStyle::glow)
    {
        g.setColour (colour.withAlpha (0.28f));
        g.strokePath (ribbon, PathStrokeType (4.0f));
    }
    g.setColour (colour);
    g.fillPath (ribbon);

    if (last > first && at (last - 1).*pitch >= 0.0f)
        g.fillEllipse (Rectangle<float> (7.0f, 7.0f).withCentre ({ xFor (last - 1), yFor (at (last - 1).*pitch) }));
}
} // namespace ovt::ui
