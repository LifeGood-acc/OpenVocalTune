#pragma once
// OVT key analysis, stage 1: mix -> frames of a tuning-neutral, whitened log-frequency spectrum.
//
//   L/R -> decimation to about 11 kHz -> windowed FFT (L and R as one complex signal, so nothing cancels between the channels)
//       -> spectral peaks above the local noise floor -> 420 bins of 20 cents (C1 .. B7) -> square-root compression
//
// Real-time safe after prepare(). The work of one frame is spread evenly over the samples of one hop.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <vector>

namespace ovt::keydetail
{
inline constexpr int   kBinsPerSemitone = 5;
inline constexpr int   kSemitones       = 84;                                   // C1 (32.7 Hz) .. B7 (3951 Hz)
inline constexpr int   kFineBins        = kBinsPerSemitone * kSemitones;
inline constexpr float kLowestMidi      = 24.0f;
inline constexpr int   kFftOrder        = 13;
inline constexpr int   kFftSize         = 1 << kFftOrder;
inline constexpr int   kHop             = kFftSize / 4;
inline constexpr float kPi              = 3.14159265358979323846f;

struct Frame
{
    std::array<float, kFineBins> spectrum {};   // compressed peak salience, 20-cent bins; bin 2 of each semitone = equal temperament at A = 440 Hz
    float tuneCos = 0.0f, tuneSin = 0.0f;       // sum over peaks of weight * exp (2 pi i * deviation in semitones)
    float level   = 0.0f;                       // mean square of the frame, both channels
    bool  musical = false;                      // false: silence or nothing with a pitch
};

class FrontEnd
{
public:
    void prepare (double sampleRate)
    {
        const double fs = std::isfinite (sampleRate) && sampleRate > 1000.0 ? sampleRate : 44100.0;
        factor    = std::max (1, static_cast<int> (std::lround (fs / 11025.0)));
        rate      = fs / factor;
        const int taps = factor == 1 ? 1 : 24 * factor + 1;
        coeffs.assign (static_cast<size_t> (taps), 1.0f);
        if (factor > 1)
        {
            double sum = 0.0;
            const double fc = 0.43 / factor;                                    // cut-off in cycles per input sample
            for (int n = 0; n < taps; ++n)
            {
                const double t = n - 0.5 * (taps - 1);
                const double x = static_cast<double> (n) / (taps - 1);
                const double w = 0.42 - 0.5 * std::cos (2.0 * 3.14159265358979 * x) + 0.08 * std::cos (4.0 * 3.14159265358979 * x);
                const double s = std::abs (t) < 1e-9 ? 2.0 * fc : std::sin (2.0 * 3.14159265358979 * fc * t) / (3.14159265358979 * t);
                coeffs[static_cast<size_t> (n)] = static_cast<float> (s * w);
                sum += s * w;
            }
            for (auto& c : coeffs)
                c = static_cast<float> (c / sum);
        }
        for (auto& d : delay)
            d.assign (coeffs.size() * 2, 0.0f);

        window.resize (kFftSize);
        for (int n = 0; n < kFftSize; ++n)
            window[static_cast<size_t> (n)] = 0.5f - 0.5f * std::cos (2.0f * kPi * (static_cast<float> (n) + 0.5f) / static_cast<float> (kFftSize));
        twiddle.resize (kFftSize / 2);
        for (int n = 0; n < kFftSize / 2; ++n)
        {
            const double a = -2.0 * 3.14159265358979323846 * n / kFftSize;
            twiddle[static_cast<size_t> (n)] = { static_cast<float> (std::cos (a)), static_cast<float> (std::sin (a)) };
        }
        reversed.resize (kFftSize);
        for (int n = 0; n < kFftSize; ++n)
        {
            int r = 0;
            for (int b = 0; b < kFftOrder; ++b)
                r |= ((n >> b) & 1) << (kFftOrder - 1 - b);
            reversed[static_cast<size_t> (n)] = r;
        }
        history.assign (kFftSize, {});
        work.assign (kFftSize, {});

        firstBin = std::max (2, static_cast<int> (std::floor (30.0 * kFftSize / rate)));
        lastBin  = std::min (kFftSize / 2 - 2, static_cast<int> (std::ceil (4100.0 * kFftSize / rate)));
        power.assign (static_cast<size_t> (kFftSize / 2 + 1), 0.0f);
        cumulative.assign (static_cast<size_t> (kFftSize / 2 + 2), 0.0f);
        reset();
    }

    void reset() noexcept
    {
        for (auto& d : delay)
            std::fill (d.begin(), d.end(), 0.0f);
        std::fill (history.begin(), history.end(), Complex {});
        delayPos = phase = historyPos = 0;
        sinceHop = filled = 0;
        stage = Stage::idle;
        unit = 0;
    }

    double hopSeconds() const noexcept { return kHop / rate; }

    // Feeds samples; calls onFrame (const Frame&) whenever a frame is complete. r may equal l.
    template <typename OnFrame>
    void process (const float* l, const float* r, int numSamples, OnFrame&& onFrame) noexcept
    {
        const int taps = static_cast<int> (coeffs.size());
        for (int i = 0; i < numSamples; ++i)
        {
            const float x[2] = { sane (l[i]), sane (r[i]) };
            for (size_t c = 0; c < 2; ++c)
            {
                delay[c][static_cast<size_t> (delayPos)] = x[c];
                delay[c][static_cast<size_t> (delayPos + taps)] = x[c];
            }
            delayPos = delayPos + 1 == taps ? 0 : delayPos + 1;
            if (++phase < factor)
                continue;
            phase = 0;
            const float* a = delay[0].data() + delayPos;
            const float* b = delay[1].data() + delayPos;
            float re = 0.0f, im = 0.0f;
            for (int k = 0; k < taps; ++k)
            {
                re += coeffs[static_cast<size_t> (k)] * a[k];
                im += coeffs[static_cast<size_t> (k)] * b[k];
            }
            pushDecimated ({ re, im }, onFrame);
        }
    }

private:
    struct Complex { float re = 0.0f, im = 0.0f; };
    enum class Stage { idle, load, fft, power, peaks, finish };

    static float sane (float v) noexcept { return std::abs (v) < 1.0e4f ? v : 0.0f; }     // false for NaN too

    template <typename OnFrame>
    void pushDecimated (Complex s, OnFrame&& onFrame) noexcept
    {
        history[static_cast<size_t> (historyPos)] = s;
        historyPos = (historyPos + 1) & (kFftSize - 1);
        filled = std::min (filled + 1, kFftSize);
        runJob (onFrame);
        if (++sinceHop >= kHop)
        {
            sinceHop = 0;
            if (filled == kFftSize)
            {
                stage = Stage::load;                                            // the previous job is always done by now
                unit = 0;
                jobStart = historyPos;
            }
        }
    }

    // One slice of the frame job. The slices are sized so that a job takes a little less than one hop.
    template <typename OnFrame>
    void runJob (OnFrame&& onFrame) noexcept
    {
        switch (stage)
        {
            case Stage::idle: return;
            case Stage::load:
            {
                // The oldest samples are read first and faster than new ones overwrite them.
                constexpr int slice = 32;
                float sum = unit == 0 ? 0.0f : levelSum;
                for (int n = unit; n < unit + slice; ++n)
                {
                    const Complex h = history[static_cast<size_t> ((jobStart + n) & (kFftSize - 1))];
                    const float w = window[static_cast<size_t> (n)];
                    work[static_cast<size_t> (reversed[static_cast<size_t> (n)])] = { h.re * w, h.im * w };
                    sum += h.re * h.re + h.im * h.im;
                }
                levelSum = sum;
                unit += slice;
                if (unit >= kFftSize) { stage = Stage::fft; unit = 0; fftStage = 0; }
                return;
            }
            case Stage::fft:
            {
                constexpr int slice = 64;                                       // 13 stages * 4096 butterflies / 64 = 832 steps
                const int half = 1 << fftStage;
                const int stride = kFftSize >> (fftStage + 1);
                for (int n = unit; n < unit + slice; ++n)
                {
                    const int k = n & (half - 1);
                    const int i0 = ((n - k) << 1) + k;
                    const Complex w = twiddle[static_cast<size_t> (k * stride)];
                    Complex& p = work[static_cast<size_t> (i0)];
                    Complex& q = work[static_cast<size_t> (i0 + half)];
                    const Complex t { q.re * w.re - q.im * w.im, q.re * w.im + q.im * w.re };
                    q = { p.re - t.re, p.im - t.im };
                    p = { p.re + t.re, p.im + t.im };
                }
                unit += slice;
                if (unit >= kFftSize / 2)
                {
                    unit = 0;
                    if (++fftStage == kFftOrder) stage = Stage::power;
                }
                return;
            }
            case Stage::power:
            {
                constexpr int slice = 32;
                for (int n = unit; n < std::min (unit + slice, kFftSize / 2); ++n)
                {
                    const Complex a = work[static_cast<size_t> (n)];
                    const Complex b = work[static_cast<size_t> ((kFftSize - n) & (kFftSize - 1))];
                    const float p = 0.5f * (a.re * a.re + a.im * a.im + b.re * b.re + b.im * b.im);    // |L|^2 + |R|^2
                    power[static_cast<size_t> (n)] = p;
                    cumulative[static_cast<size_t> (n + 1)] = (n == 0 ? 0.0f : cumulative[static_cast<size_t> (n)]) + std::sqrt (p);
                }
                unit += slice;
                if (unit >= kFftSize / 2) { stage = Stage::peaks; unit = firstBin; frame = Frame {}; peakSum = 0.0f; }
                return;
            }
            case Stage::peaks:
            {
                constexpr int slice = 8;
                for (int n = unit; n < std::min (unit + slice, lastBin); ++n)
                    peak (n);
                unit += slice;
                if (unit >= lastBin) stage = Stage::finish;
                return;
            }
            case Stage::finish:
            {
                frame.level = levelSum / static_cast<float> (kFftSize);
                frame.musical = frame.level > 1.0e-8f && peakSum > 0.0f;
                stage = Stage::idle;
                onFrame (static_cast<const Frame&> (frame));
                return;
            }
        }
    }

    void peak (int n) noexcept
    {
        const auto i = static_cast<size_t> (n);
        const float p = power[i];
        if (p <= power[i - 1] || p < power[i + 1] || p < 1.0e-9f)
            return;
        // Local floor: mean magnitude over about a fifth around the peak.
        const int reach = std::max (12, n / 5);
        const int lo = std::max (1, n - reach), hi = std::min (kFftSize / 2 - 1, n + reach);
        const float floorMag = (cumulative[static_cast<size_t> (hi + 1)] - cumulative[static_cast<size_t> (lo)]) / static_cast<float> (hi - lo + 1);
        const float mag = std::sqrt (p);
        const float excess = mag / (floorMag + 1.0e-12f) - 1.8f;
        if (excess <= 0.0f)
            return;
        const float a = std::log (power[i - 1] + 1.0e-20f), b = std::log (p + 1.0e-20f), c = std::log (power[i + 1] + 1.0e-20f);
        const float den = a - 2.0f * b + c;
        const float shift = den < -1.0e-6f ? std::clamp (0.5f * (a - c) / den, -0.5f, 0.5f) : 0.0f;
        const float hz = (static_cast<float> (n) + shift) * static_cast<float> (rate / kFftSize);
        const float midi = 69.0f + 12.0f * std::log2 (hz / 440.0f);
        const float pos = (midi - kLowestMidi) * kBinsPerSemitone + 2.0f;       // centre of a semitone = bin 2
        if (pos < 0.0f || pos >= static_cast<float> (kFineBins - 1))
            return;
        const float weight = std::sqrt (mag) * std::min (1.0f, 0.5f * excess);
        const auto k = static_cast<size_t> (pos);
        const float frac = pos - static_cast<float> (k);
        frame.spectrum[k]     += weight * (1.0f - frac);
        frame.spectrum[k + 1] += weight * frac;
        if (hz > 100.0f)
        {
            const float angle = 2.0f * kPi * midi;
            frame.tuneCos += weight * std::cos (angle);
            frame.tuneSin += weight * std::sin (angle);
        }
        peakSum += weight;
    }

    int    factor = 4;
    double rate   = 11025.0;
    std::vector<float> coeffs;
    std::array<std::vector<float>, 2> delay;
    std::vector<float> window, power, cumulative;
    std::vector<Complex> twiddle, history, work;
    std::vector<int> reversed;
    int delayPos = 0, phase = 0, historyPos = 0, sinceHop = 0, filled = 0;
    int firstBin = 2, lastBin = 100;
    Stage stage = Stage::idle;
    int unit = 0, fftStage = 0, jobStart = 0;
    float levelSum = 0.0f, peakSum = 0.0f;
    Frame frame;
};
} // namespace ovt::keydetail
