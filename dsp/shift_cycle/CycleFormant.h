#pragma once
// Spectral envelope from the harmonic amplitudes at multiples of f0, turned into a minimum-phase FIR that moves
// the formants of the resampled signal to where they belong. The work is split into small steps.
#include "CycleMath.h"
#include <algorithm>
#include <cmath>
#include <vector>

namespace ovt::cycle
{
// The impulse response is split: `head` taps at the full rate, the rest, where only low formants still ring,
// as `tail` taps at the rate divided by `decimation`, starting at head - overlap.
struct FirLayout { int head = 384, overlap = 96, tail = 288, decimation = 4, lowpass = 64; };

class FormantDesigner
{
public:
    static constexpr int numSteps = 8;

    void prepare (double sampleRate, int maxFftSize, const FirLayout& l)
    {
        sr = sampleRate;
        layout = l;
        fft.prepare (maxFftSize);
        const auto n = static_cast<size_t> (maxFftSize);
        re.assign (n, 0.0f);
        im.assign (n, 0.0f);
        env.assign (n / 2 + 2, 0.0f);
        raw.assign (n / 2 + 2, 0.0f);
        prefix.assign (n / 2 + 3, 0.0);
        harm.assign (maxHarmonics + 4, 0.0f);
        haveEnv = false;
    }

    void setFftSize (int n) noexcept   { if (n != size) { size = n; haveEnv = false; } }
    int  fftSize() const noexcept      { return size; }
    // level above 5 kHz that the wanted formants have over those of the input
    float topGain() const noexcept     { return topLevel; }
    bool hasEnvelope() const noexcept  { return haveEnv; }
    void forget() noexcept             { haveEnv = false; }

    // lift, topLift: largest boost below 3 kHz and above 5 kHz, natural logarithm
    struct Job { float periodSamples = 0; float ratio = 1, formantRatio = 1; float smoothing = 0.15f; bool reuse = false; float lift = 10.0f, topLift = 10.0f; };

    // x0 / x1: windowLength contiguous samples (x1 may be null)
    void begin (const Job& j, const float* x0, const float* x1, int windowLength) noexcept
    {
        job = j;
        if (job.reuse)
            return;
        const int n = std::min (windowLength, size);
        const double w = 2.0 * 3.14159265358979323846 / static_cast<double> (n);
        const double cw = std::cos (w), sw = std::sin (w);
        double c = std::cos (0.5 * w), s = std::sin (0.5 * w);
        winPower = 0.375f * static_cast<float> (n);     // sum of hann^2
        for (int i = 0; i < n; ++i)
        {
            const float h = 0.5f - 0.5f * static_cast<float> (c);
            re[static_cast<size_t> (i)] = x0[i] * h;
            im[static_cast<size_t> (i)] = x1 != nullptr ? x1[i] * h : 0.0f;
            const double t = c * cw - s * sw;
            s = s * cw + c * sw;
            c = t;
        }
        std::fill (re.begin() + n, re.begin() + size, 0.0f);
        std::fill (im.begin() + n, im.begin() + size, 0.0f);
    }

    // step 1 .. numSteps - 1; the last one writes the impulse response
    void step (int k, float* head, float* tail) noexcept
    {
        switch (k)
        {
            case 1: if (! job.reuse) fft.forward (re.data(), im.data(), size); break;
            case 2: if (! job.reuse) envelope(); break;
            case 3: response(); break;
            case 4: fft.forward (re.data(), im.data(), size); fold(); break;
            case 5: fft.forward (re.data(), im.data(), size); break;
            case 6: exponentiate(); break;
            case 7:
                fft.forward (re.data(), im.data(), size);
                split (head, tail);
                break;
            default: break;
        }
    }

private:
    static constexpr int maxHarmonics = 400, maxOrder = 14, maxModel = 64;

    void split (float* head, float* tail) const noexcept
    {
        const float pi = 3.14159265f;
        const int start = layout.head - layout.overlap, end = layout.head + layout.tail * layout.decimation - layout.overlap;
        for (int i = 0; i < layout.head; ++i)
        {
            const float x = i < start ? 0.0f : (static_cast<float> (i - start) + 0.5f) / static_cast<float> (layout.overlap);
            head[i] = re[static_cast<size_t> (i)] * (0.5f + 0.5f * std::cos (pi * x));
        }
        for (int m = 0; m < layout.tail; ++m)
        {
            const int i = start + m * layout.decimation;
            const float x = std::min (1.0f, (static_cast<float> (i - start) + 0.5f) / static_cast<float> (layout.overlap));
            const float e = std::min (1.0f, 3.0f * static_cast<float> (end - i) / static_cast<float> (end - start));
            tail[m] = re[static_cast<size_t> (i)] * (0.5f - 0.5f * std::cos (pi * x)) * (0.5f - 0.5f * std::cos (pi * e)) * static_cast<float> (layout.decimation);
        }
    }

    float at (float bin) const noexcept
    {
        const float b = std::min (std::max (bin, 0.0f), static_cast<float> (size / 2) - 0.001f);
        const int i = static_cast<int> (b);
        const float t = b - static_cast<float> (i);
        return env[static_cast<size_t> (i)] + t * (env[static_cast<size_t> (i + 1)] - env[static_cast<size_t> (i)]);
    }

    void envelope() noexcept
    {
        const int half = size / 2;
        // power of both channels (x0 + j x1 packed into one transform)
        raw[0] = re[0] * re[0] + im[0] * im[0];
        for (int b = 1; b < half; ++b)
        {
            const auto u = static_cast<size_t> (b), m = static_cast<size_t> (size - b);
            raw[u] = 0.5f * (re[u] * re[u] + im[u] * im[u] + re[m] * re[m] + im[m] * im[m]);
        }
        raw[static_cast<size_t> (half)] = re[static_cast<size_t> (half)] * re[static_cast<size_t> (half)];

        const float f0Bin = static_cast<float> (size) / job.periodSamples;
        const float top = std::min (static_cast<float> (half) - 1.0f, static_cast<float> (20000.0 / sr * size));
        const int numH = std::max (1, std::min (maxHarmonics, static_cast<int> (top / f0Bin - 0.45f)));
        const float reach = 0.45f * f0Bin;
        float peak = 0.0f;
        for (int k = 1; k <= numH; ++k)
        {
            const float centre = static_cast<float> (k) * f0Bin;
            const int lo = std::max (1, static_cast<int> (std::ceil (centre - reach)));
            const int hi = std::min (half, static_cast<int> (centre + reach));
            float acc = 0.0f;
            for (int b = lo; b <= hi; ++b)
            {
                const float d = (static_cast<float> (b) - centre) / reach;
                const float w = 1.0f - d * d;
                acc += w * w * raw[static_cast<size_t> (b)];
            }
            harm[static_cast<size_t> (k)] = acc;
            peak = std::max (peak, acc);
        }
        const float floorPower = peak * 3.0e-8f + 1.0e-12f * winPower;
        for (int k = 1; k <= numH; ++k)
            harm[static_cast<size_t> (k)] = 0.5f * std::log (harm[static_cast<size_t> (k)] + floorPower);
        harm[0] = harm[1];
        harm[static_cast<size_t> (numH + 1)] = harm[static_cast<size_t> (numH)];
        harm[static_cast<size_t> (numH + 2)] = harm[static_cast<size_t> (numH)];

        const float binToH = 1.0f / f0Bin;
        for (int b = 0; b <= half; ++b)
        {
            const float u = std::min (static_cast<float> (b) * binToH, static_cast<float> (numH));
            raw[static_cast<size_t> (b)] = cubic (harm.data(), u);
        }

        betweenHarmonics (f0Bin, numH);

        // the noisy top is smoothed over a band that widens with frequency
        prefix[0] = 0.0;
        for (int b = 0; b <= half; ++b)
            prefix[static_cast<size_t> (b + 1)] = prefix[static_cast<size_t> (b)] + static_cast<double> (raw[static_cast<size_t> (b)]);
        const float binHz = static_cast<float> (sr) / static_cast<float> (size);
        // Level changes pass at once, changes of shape are averaged: slowly while the vowel stands, faster when it moves.
        float blendIn = 1.0f;
        if (! haveEnv)
            std::fill (env.begin(), env.end(), 0.0f);        // or the rounding below would remember the old one
        else
        {
            const int lo = std::max (1, static_cast<int> (f0Bin)), hi = static_cast<int> (5000.0f / binHz);
            float mean = 0.0f, spread = 0.0f;
            for (int b = lo; b < hi; ++b)
                mean += raw[static_cast<size_t> (b)] - env[static_cast<size_t> (b)];
            mean /= static_cast<float> (std::max (1, hi - lo));
            for (int b = lo; b < hi; ++b)
                spread += std::abs (raw[static_cast<size_t> (b)] - env[static_cast<size_t> (b)] - mean);
            spread /= static_cast<float> (std::max (1, hi - lo));
            for (int b = 0; b <= half; ++b)
                env[static_cast<size_t> (b)] += mean;
            blendIn = std::min (0.7f, std::max (job.smoothing, job.smoothing + 1.5f * (spread - 0.2f)));
        }
        for (int b = 0; b <= half; ++b)
        {
            const float f = static_cast<float> (b) * binHz;
            const float x = std::min (1.0f, std::max (0.0f, (f - 4500.0f) / 3000.0f));
            float v = raw[static_cast<size_t> (b)];
            if (x > 0.0f)
            {
                const int w = std::min (static_cast<int> (x * 0.12f * f / binHz), half - b);
                v = static_cast<float> ((prefix[static_cast<size_t> (b + w + 1)] - prefix[static_cast<size_t> (b - w)]) / (2 * w + 1));
            }
            const float a = blendIn * (1.0f - (haveEnv ? 0.5f * x : 0.0f));
            env[static_cast<size_t> (b)] += a * (v - env[static_cast<size_t> (b)]);
        }
        env[static_cast<size_t> (half + 1)] = env[static_cast<size_t> (half)];
        haveEnv = true;
    }

    // Catmull-Rom through values given at whole harmonic numbers 0 .. n + 2
    static float cubic (const float* h, float u) noexcept
    {
        const int k = static_cast<int> (u);
        const float t = u - static_cast<float> (k);
        const float y0 = h[std::max (0, k - 1)], y1 = h[k], y2 = h[k + 1], y3 = h[k + 2];
        const float c1 = 0.5f * (y2 - y0), c2 = y0 - 2.5f * y1 + 2.0f * y2 - 0.5f * y3, c3 = 0.5f * (y3 - y0) + 1.5f * (y1 - y2);
        return ((c3 * t + c2) * t + c1) * t + y1;
    }

    // The harmonics only sample the envelope. A discrete all-pole model (El-Jaroudi / Makhoul iteration) of the band
    // below 6 kHz tells what a vocal tract does between them; only its deviation from the spline is added to `raw`.
    void betweenHarmonics (float f0Bin, int numH) noexcept
    {
        const float bandBin = static_cast<float> (6000.0 / sr * size);
        const int n = std::min (std::min (numH, maxModel), static_cast<int> (bandBin / f0Bin));
        const int order = std::min (maxOrder, static_cast<int> (0.75f * static_cast<float> (n)));
        if (order < 4)
            return;
        const double theta = 3.14159265358979323846 * static_cast<double> (f0Bin / bandBin);
        double r[maxOrder + 1] {}, p[maxModel + 1], c[maxModel + 1], s[maxModel + 1];
        float peak = -100.0f;
        for (int k = 1; k <= n; ++k)
            peak = std::max (peak, harm[static_cast<size_t> (k)] + std::log (static_cast<float> (k)));
        for (int k = 1; k <= n; ++k)
        {
            const double tilt = std::log (static_cast<double> (k));               // pre-emphasis, 6 dB per octave
            p[k] = std::exp (2.0 * (static_cast<double> (harm[static_cast<size_t> (k)] - peak) + tilt)) + 1.0e-4;
            c[k] = std::cos (theta * k);
            s[k] = std::sin (theta * k);
            double c0 = 1.0, s0 = 0.0;
            for (int i = 0; i <= order; ++i)
            {
                r[i] += p[k] * c0;
                const double t = c0 * c[k] - s0 * s[k];
                s0 = s0 * c[k] + c0 * s[k];
                c0 = t;
            }
        }
        for (int i = 0; i <= order; ++i)
            r[i] /= n;
        r[0] *= 1.0 + 1.0e-6;

        // Cholesky factor of the Toeplitz matrix, used by every iteration
        double l[maxOrder + 1][maxOrder + 1];
        for (int i = 0; i <= order; ++i)
            for (int j = 0; j <= i; ++j)
            {
                double v = r[i - j];
                for (int q = 0; q < j; ++q)
                    v -= l[i][q] * l[j][q];
                if (i == j)
                {
                    if (v < 1.0e-12 * r[0])
                        return;
                    l[i][i] = std::sqrt (v);
                }
                else
                    l[i][j] = v / l[j][j];
            }
        auto solve = [&] (double* b) noexcept
        {
            for (int i = 0; i <= order; ++i)
            {
                for (int q = 0; q < i; ++q)
                    b[i] -= l[i][q] * b[q];
                b[i] /= l[i][i];
            }
            for (int i = order; i >= 0; --i)
            {
                for (int q = i + 1; q <= order; ++q)
                    b[i] -= l[q][i] * b[q];
                b[i] /= l[i][i];
            }
        };
        double a[maxOrder + 1] {};
        a[0] = 1.0;
        solve (a);
        const double g0 = 1.0 / std::sqrt (std::max (1.0e-30, a[0]));
        for (int i = 0; i <= order; ++i)
            a[i] *= g0;                                                           // now 1 / |A|^2 models p
        for (int it = 0; it < 12; ++it)
        {
            double h[maxOrder + 1] {};
            for (int k = 1; k <= n; ++k)
            {
                double ar = 0.0, ai = 0.0, c0 = 1.0, s0 = 0.0;
                for (int i = 0; i <= order; ++i)
                {
                    ar += a[i] * c0;
                    ai -= a[i] * s0;
                    const double t = c0 * c[k] - s0 * s[k];
                    s0 = s0 * c[k] + c0 * s[k];
                    c0 = t;
                }
                const double den = 1.0 / (ar * ar + ai * ai + 1.0e-30);
                const double hr = ar * den, hi = -ai * den;                       // 1 / A at this harmonic
                c0 = 1.0;
                s0 = 0.0;
                for (int i = 0; i <= order; ++i)
                {
                    h[i] += (hr * c0 + hi * s0) / n;                              // Re (H e^{-j i theta})
                    const double t = c0 * c[k] - s0 * s[k];
                    s0 = s0 * c[k] + c0 * s[k];
                    c0 = t;
                }
            }
            solve (h);
            for (int i = 0; i <= order; ++i)
                a[i] += 0.5 * (h[i] - a[i]);
        }

        auto model = [&] (double angle) noexcept                                  // ln amplitude without the pre-emphasis
        {
            const double x = 2.0 * std::cos (angle);                              // Clenshaw
            double b1 = 0.0, b2 = 0.0;
            for (int i = order; i >= 1; --i)
            {
                const double t = a[i] + x * b1 - b2;
                b2 = b1;
                b1 = t;
            }
            const double ar = a[0] + 0.5 * x * b1 - b2, ai = b1 * std::sin (angle);
            return static_cast<float> (-0.5 * std::log (ar * ar + ai * ai + 1.0e-30));
        };
        for (int k = 1; k <= n; ++k)
            modelAt[k] = model (theta * k);
        modelAt[0] = modelAt[1];
        modelAt[n + 1] = modelAt[n + 2] = modelAt[n];
        const int last = std::min (size / 2, static_cast<int> (static_cast<float> (n) * f0Bin));
        const float binToH = 1.0f / f0Bin;
        for (int b = 1; b <= last; ++b)
        {
            const float u = static_cast<float> (b) * binToH;
            const float extra = model (theta * static_cast<double> (u)) - cubic (modelAt, u);
            const float edge = std::min (1.0f, 0.5f * (static_cast<float> (n) - u));
            raw[static_cast<size_t> (b)] += edge * 1.2f * std::tanh (0.7f * extra);     // about 0.85 of small deviations, never more than 10 dB
        }
    }

    void response() noexcept
    {
        const int half = size / 2;
        const float toSource = 1.0f / job.formantRatio, toShifted = 1.0f / job.ratio;
        // loudness: keep the power of the harmonics below 6 kHz
        const float f0Bin = static_cast<float> (size) / job.periodSamples;
        const float limit = static_cast<float> (6000.0 / sr * size);
        double pin = 1.0e-20, pout = 1.0e-20;
        for (int k = 1; k <= 64 && static_cast<float> (k) * f0Bin < limit; ++k)
        {
            const float b = static_cast<float> (k) * f0Bin;
            pin  += static_cast<double> (std::exp (2.0f * at (b)));
            pout += static_cast<double> (std::exp (2.0f * at (b * job.ratio * toSource)));
        }
        const float gain = std::min (1.4f, std::max (-1.4f, static_cast<float> (0.5 * std::log (pin / pout))));
        const float binHz = static_cast<float> (sr) / static_cast<float> (size);
        // largest boost: 24 dB for tiny moves, 60 dB when the formants move an octave against the source
        const float reach = 2.8f + 4.1f * std::min (1.0f, std::abs (std::log2 (job.ratio / job.formantRatio)));
        for (int b = 0; b <= half; ++b)
        {
            const float fb = static_cast<float> (b);
            const float d = at (fb * toSource) - at (fb * toShifted);
            const float lim = reach - 1.5f * std::min (1.0f, std::max (0.0f, (fb * binHz - 5000.0f) / 5000.0f));
            const float most = job.lift + (job.topLift - job.lift) * std::min (1.0f, std::max (0.0f, (fb * binHz - 3000.0f) / 2000.0f));
            re[static_cast<size_t> (b)] = gain + std::min (std::min (lim, most), std::max (-8.0f, d));
        }
        topLevel = 1.0f;
        if (job.formantRatio > 1.0f)
        {
            double was = 1.0e-20, wanted = 1.0e-20;
            const int hi = std::min (half, static_cast<int> (16000.0f / binHz));
            for (int b = static_cast<int> (5000.0f / binHz); b < hi; b += 8)
            {
                was    += static_cast<double> (std::exp (2.0f * at (static_cast<float> (b))));
                wanted += static_cast<double> (std::exp (2.0f * at (static_cast<float> (b) * toSource)));
            }
            topLevel = std::min (8.0f, static_cast<float> (std::sqrt (wanted / was)));
        }
        for (int b = 1; b < half; ++b)
            re[static_cast<size_t> (size - b)] = re[static_cast<size_t> (b)];
        std::fill (im.begin(), im.begin() + size, 0.0f);
    }

    void fold() noexcept
    {
        const int half = size / 2;
        const float s = 1.0f / static_cast<float> (size);
        re[0] *= s;
        re[static_cast<size_t> (half)] *= s;
        for (int i = 1; i < half; ++i)
            re[static_cast<size_t> (i)] *= 2.0f * s;
        std::fill (re.begin() + half + 1, re.begin() + size, 0.0f);
        std::fill (im.begin(), im.begin() + size, 0.0f);
    }

    void exponentiate() noexcept
    {
        const int half = size / 2;
        const float s = 1.0f / static_cast<float> (size);
        for (int b = 0; b <= half; ++b)
        {
            const auto u = static_cast<size_t> (b);
            const float m = s * std::exp (re[u]);
            const float c = m * std::cos (im[u]), d = m * std::sin (im[u]);
            re[u] = c;
            im[u] = -d;                                  // conjugate: the next forward transform acts as the inverse
            if (b > 0 && b < half)
            {
                re[static_cast<size_t> (size - b)] = c;
                im[static_cast<size_t> (size - b)] = d;
            }
        }
    }

    double sr = 48000.0;
    FirLayout layout;
    int size = 2048;
    float winPower = 1.0f, topLevel = 1.0f;
    bool haveEnv = false;
    float modelAt[maxModel + 3] {};
    Job job;
    Fft fft;
    std::vector<float> re, im, env, raw, harm;
    std::vector<double> prefix;
};
} // namespace ovt::cycle
