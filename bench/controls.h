#pragma once
// Reference shifters that calibrate the benchmark. None of them is a candidate.
#include "common/IPitchShifter.h"
#include <memory>
#include <vector>

namespace ovt::bench
{
// Plain delay: perfectly transparent, never shifts. Has to win every transparency metric and lose every pitch metric.
class DelayControl final : public IPitchShifter
{
public:
    void prepare (double sampleRate, int, int numChannels) override
    {
        len = std::max (1, int (sampleRate * 0.010));
        buf.assign (size_t (numChannels), std::vector<float> (size_t (len), 0.0f));
        reset();
    }
    void reset() noexcept override { for (auto& b : buf) std::fill (b.begin(), b.end(), 0.0f); pos = 0; }
    void setVoiceType (VoiceType) noexcept override {}
    void setQuality (QualityMode) noexcept override {}
    void setControlLag (int) noexcept override {}
    int latencySamples() const noexcept override { return len; }
    void process (const float* const* in, float* const* out, int nch, int n, const ShiftFrame*) noexcept override
    {
        int p = pos;
        for (int c = 0; c < nch; ++c)
        {
            p = pos;
            auto& b = buf[size_t (c)];
            for (int i = 0; i < n; ++i)
            {
                const float x = in[c][i];
                out[c][i] = b[size_t (p)];
                b[size_t (p)] = x;
                if (++p == len) p = 0;
            }
        }
        pos = p;
    }
    const char* name() const noexcept override { return "control: plain delay"; }

private:
    std::vector<std::vector<float>> buf;
    int len = 1, pos = 0;
};

// Deliberately bad: the textbook two-head delay-line shifter with a fixed 30 ms window, linear interpolation, no pitch
// synchronisation and no formant handling. Pitch is right on average, everything else is audibly rough.
class NaiveControl final : public IPitchShifter
{
public:
    void prepare (double sampleRate, int, int numChannels) override
    {
        win = float (sampleRate * 0.030);
        size = 1; while (size < int (win) + 8) size *= 2;
        buf.assign (size_t (numChannels), std::vector<float> (size_t (size), 0.0f));
        lat = int (win / 2);
        ctl.assign (size_t (lat + 1), ShiftFrame {});
        reset();
    }
    void reset() noexcept override
    {
        for (auto& b : buf) std::fill (b.begin(), b.end(), 0.0f);
        std::fill (ctl.begin(), ctl.end(), ShiftFrame {});
        w = 0; cw = 0; phase = 0.0f;
    }
    void setVoiceType (VoiceType) noexcept override {}
    void setQuality (QualityMode) noexcept override {}
    void setControlLag (int samples) noexcept override { lag = samples; }
    int latencySamples() const noexcept override { return lat; }
    void process (const float* const* in, float* const* out, int nch, int n, const ShiftFrame* fr) noexcept override
    {
        const int d = std::max (0, lat - lag), cs = int (ctl.size());
        for (int i = 0; i < n; ++i)
        {
            ctl[size_t (cw)] = fr[i];
            const float ratio = ctl[size_t ((cw - d + cs) % cs)].ratio;
            if (++cw == cs) cw = 0;
            phase += (1.0f - ratio) / win;
            phase -= std::floor (phase);
            float p2 = phase + 0.5f; if (p2 >= 1.0f) p2 -= 1.0f;
            const float g1 = 1.0f - std::abs (2.0f * phase - 1.0f), g2 = 1.0f - g1;
            for (int c = 0; c < nch; ++c)
            {
                auto& b = buf[size_t (c)];
                b[size_t (w)] = in[c][i];
                out[c][i] = g1 * tap (b, phase * win) + g2 * tap (b, p2 * win);
            }
            w = (w + 1) & (size - 1);
        }
    }
    const char* name() const noexcept override { return "control: naive two-head"; }

private:
    float tap (const std::vector<float>& b, float delay) const noexcept
    {
        const int di = int (delay);
        const float fr = delay - float (di);
        const float a = b[size_t ((w - di + size) & (size - 1))], c = b[size_t ((w - di - 1 + size) & (size - 1))];
        return a + fr * (c - a);
    }
    std::vector<std::vector<float>> buf;
    std::vector<ShiftFrame> ctl;
    float win = 1.0f, phase = 0.0f;
    int size = 1, lat = 0, lag = 0, w = 0, cw = 0;
};

// Violates the contract on purpose (allocates, emits a NaN on loud input, lies about its latency, depends on the block size):
// proves that the knock-out checks fire.
class FaultyControl final : public IPitchShifter
{
public:
    void prepare (double sr, int maxBlock, int nch) override { d.prepare (sr, maxBlock, nch); }
    void reset() noexcept override { d.reset(); }
    void setVoiceType (VoiceType) noexcept override {}
    void setQuality (QualityMode) noexcept override {}
    void setControlLag (int) noexcept override {}
    int latencySamples() const noexcept override { return d.latencySamples() + 100; }
    void process (const float* const* in, float* const* out, int nch, int n, const ShiftFrame* fr) noexcept override
    {
        auto* leak = new float[size_t (n)]; keep = leak[0]; delete[] leak;
        const bool loud = std::abs (in[0][0]) > 0.99f;
        d.process (in, out, nch, n, fr);
        out[0][0] *= 0.999f;
        if (loud) out[0][0] = std::nanf ("");
    }
    const char* name() const noexcept override { return "control: contract breaker"; }

private:
    DelayControl d;
    volatile float keep = 0.0f;
};
} // namespace ovt::bench
