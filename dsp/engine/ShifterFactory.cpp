// Maps ShifterKind to the implementations that are part of this build.
#include "Engine.h"

#include <algorithm>
#include <cstring>
#include <utility>

// dsp/CMakeLists.txt says which arms exist. Without it, look for the headers.
#ifndef OVT_SHIFTERS_FROM_BUILD
 #if __has_include("../shift_psola/PsolaShifter.h")
  #define OVT_HAS_PSOLA 1
 #endif
 #if __has_include("../shift_cycle/CycleShifter.h")
  #define OVT_HAS_CYCLE 1
 #endif
 #if __has_include("../shift_spectral/SpectralShifter.h")
  #define OVT_HAS_SPECTRAL 1
 #endif
#endif

#ifdef OVT_HAS_PSOLA
 #include "../shift_psola/PsolaShifter.h"
#endif
#ifdef OVT_HAS_CYCLE
 #include "../shift_cycle/CycleShifter.h"
#endif
#ifdef OVT_HAS_SPECTRAL
 #include "../shift_spectral/SpectralShifter.h"
#endif

namespace ovt
{
namespace
{
// Meaning of ShifterKind::automatic, decided by the benchmark (bench/SCORING.md). The two modes may use different arms.
constexpr ShifterKind autoLowLatency  = ShifterKind::spectral;
constexpr ShifterKind autoHighQuality = ShifterKind::spectral;

// Last resort when a build contains no shifter at all: the voice passes unchanged, the engine stays usable.
class PassThroughShifter final : public IPitchShifter
{
public:
    void prepare (double, int, int) override {}
    void reset() noexcept override {}
    void setVoiceType (VoiceType) noexcept override {}
    void setQuality (QualityMode) noexcept override {}
    void setControlLag (int) noexcept override {}
    int  latencySamples() const noexcept override { return 0; }
    void process (const float* const* in, float* const* out, int numChannels, int numSamples, const ShiftFrame*) noexcept override
    {
        for (int c = 0; c < numChannels; ++c)
            std::memmove (out[c], in[c], sizeof (float) * static_cast<size_t> (numSamples));
    }
    const char* name() const noexcept override { return "passthrough (no shifter in this build)"; }
};

// One arm per quality mode; two modes may share an arm. The engine changes the quality only on a lane that is reset right
// after, so a plain switch is enough.
class PerQualityShifter final : public IPitchShifter
{
public:
    // `high` and `live` may be null: the mode then uses the arm of lowLatency.
    PerQualityShifter (std::unique_ptr<IPitchShifter> low, std::unique_ptr<IPitchShifter> high, std::unique_ptr<IPitchShifter> live)
    {
        owned[0] = std::move (low); owned[1] = std::move (high); owned[2] = std::move (live);
        for (int q = 0; q < 3; ++q) arm[q] = owned[q] != nullptr ? owned[q].get() : owned[0].get();
    }

    void prepare (double sr, int maxBlock, int ch) override
    {
        for (int q = 0; q < 3; ++q)
            if (owned[q] != nullptr)
            {
                owned[q]->setQuality (static_cast<QualityMode> (q));
                owned[q]->prepare (sr, maxBlock, ch);
            }
        active().setQuality (quality);
    }
    void reset() noexcept override                      { active().reset(); }
    void setVoiceType (VoiceType v) noexcept override   { for (auto& o : owned) if (o != nullptr) o->setVoiceType (v); }
    void setQuality (QualityMode q) noexcept override
    {
        if (q == quality) return;
        quality = q;
        active().setQuality (q);
        active().reset();
    }
    void setControlLag (int s) noexcept override        { for (auto& o : owned) if (o != nullptr) o->setControlLag (s); }
    int  latencySamples() const noexcept override       { return active().latencySamples(); }
    void process (const float* const* in, float* const* out, int ch, int n, const ShiftFrame* f) noexcept override
    {
        active().process (in, out, ch, n, f);
    }
    const char* name() const noexcept override          { return active().name(); }

private:
    IPitchShifter& active() const noexcept { return *arm[std::clamp (static_cast<int> (quality), 0, 2)]; }
    std::unique_ptr<IPitchShifter> owned[3];
    IPitchShifter* arm[3] {};
    QualityMode quality = QualityMode::highQuality;
};

// QualityMode::live is always the delay-line shifter with its short nominal delay, whatever arm serves the other two modes.
std::unique_ptr<IPitchShifter> makeLive()
{
   #ifdef OVT_HAS_CYCLE
    return makeLiveShifter();
   #else
    return nullptr;         // not in this build: live falls back to the low-latency arm
   #endif
}

std::unique_ptr<IPitchShifter> makeExact (ShifterKind kind)
{
    switch (kind)
    {
        case ShifterKind::psola:
           #ifdef OVT_HAS_PSOLA
            return makePsolaShifter();
           #else
            break;
           #endif
        case ShifterKind::cycle:
           #ifdef OVT_HAS_CYCLE
            return makeCycleShifter();
           #else
            break;
           #endif
        case ShifterKind::spectral:
           #ifdef OVT_HAS_SPECTRAL
            return makeSpectralShifter();
           #else
            break;
           #endif
        case ShifterKind::automatic: break;
    }
    return nullptr;
}

std::unique_ptr<IPitchShifter> makeOrFallback (ShifterKind kind)
{
    for (auto k : { kind, ShifterKind::psola, ShifterKind::cycle, ShifterKind::spectral })
        if (auto s = makeExact (k))
            return s;
    return std::make_unique<PassThroughShifter>();
}
} // namespace

// Never returns null: an arm missing from the build is replaced by another one. IPitchShifter::name() tells which one it is.
std::unique_ptr<IPitchShifter> createShifter (ShifterKind kind)
{
    if (kind != ShifterKind::automatic)
        return std::make_unique<PerQualityShifter> (makeOrFallback (kind), nullptr, makeLive());
    if constexpr (autoLowLatency == autoHighQuality)
        return std::make_unique<PerQualityShifter> (makeOrFallback (autoHighQuality), nullptr, makeLive());
    else
        return std::make_unique<PerQualityShifter> (makeOrFallback (autoLowLatency), makeOrFallback (autoHighQuality), makeLive());
}
} // namespace ovt
