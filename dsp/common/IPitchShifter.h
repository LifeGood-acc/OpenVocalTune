#pragma once
// Contract for every pitch-shifter candidate. Owned by the lead: do not edit.
#include "Types.h"

namespace ovt
{
/*  Timing: the output sample written at stream index n corresponds to input sample n - latencySamples().
    The control frame at stream index n describes input sample n - controlLag (set by setControlLag);
    a shifter with latency L therefore should look its controls up at stream index (n - L + controlLag)
    for the output sample n, i.e. delay the control stream by max(0, L - controlLag).
    With controlLag > L the newest available frame is used.

    Real-time rules: prepare() may allocate; everything else must not allocate, lock, throw or do IO.
    process() must accept any numSamples from 1 to maxBlock, in == out aliasing per channel, and give
    bit-identical (or at least < -100 dB different) output for any block partitioning.
    Channels: 1 or 2. The analysis / grain positions are shared by all channels, so the stereo image is kept.
    Unity: ratio == 1 && formantRatio == 1 has to be (near) transparent, as does unvoiced material.
    Robustness: silence, DC, NaN-free on full-scale noise, sudden f0 jumps, f0 on/off toggling must all be click-free.
*/
class IPitchShifter
{
public:
    virtual ~IPitchShifter() = default;
    virtual void prepare (double sampleRate, int maxBlock, int numChannels) = 0; // 44.1k .. 192k
    virtual void reset() noexcept = 0;
    virtual void setVoiceType (VoiceType) noexcept = 0;      // may change latency
    virtual void setQuality (QualityMode) noexcept = 0;      // may change latency
    virtual void setControlLag (int samples) noexcept = 0;
    virtual int  latencySamples() const noexcept = 0;        // constant for given SR / voice type / quality
    virtual void process (const float* const* in, float* const* out, int numChannels, int numSamples,
                          const ShiftFrame* frames) noexcept = 0;
    virtual const char* name() const noexcept = 0;
};
} // namespace ovt
