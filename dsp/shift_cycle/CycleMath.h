#pragma once
// Small numeric helpers of the cycle shifter: SIMD kernels with a portable fallback and a compact FFT.
#include <cmath>
#include <cstddef>
#include <utility>
#include <vector>

#if defined(__SSE2__) || defined(_M_X64)
 #include <emmintrin.h>
 #define OVT_CYCLE_SSE 1
#elif defined(__ARM_NEON) || defined(__aarch64__)
 #include <arm_neon.h>
 #define OVT_CYCLE_NEON 1
#endif

namespace ovt::cycle
{
struct V4
{
#if defined(OVT_CYCLE_SSE)
    __m128 v;
    static V4 zero() noexcept                          { return { _mm_setzero_ps() }; }
    static V4 set (float x) noexcept                   { return { _mm_set1_ps (x) }; }
    static V4 load (const float* p) noexcept           { return { _mm_loadu_ps (p) }; }
    void store (float* p) const noexcept               { _mm_storeu_ps (p, v); }
    friend V4 operator+ (V4 a, V4 b) noexcept          { return { _mm_add_ps (a.v, b.v) }; }
    friend V4 operator- (V4 a, V4 b) noexcept          { return { _mm_sub_ps (a.v, b.v) }; }
    friend V4 operator* (V4 a, V4 b) noexcept          { return { _mm_mul_ps (a.v, b.v) }; }
#elif defined(OVT_CYCLE_NEON)
    float32x4_t v;
    static V4 zero() noexcept                          { return { vdupq_n_f32 (0.0f) }; }
    static V4 set (float x) noexcept                   { return { vdupq_n_f32 (x) }; }
    static V4 load (const float* p) noexcept           { return { vld1q_f32 (p) }; }
    void store (float* p) const noexcept               { vst1q_f32 (p, v); }
    friend V4 operator+ (V4 a, V4 b) noexcept          { return { vaddq_f32 (a.v, b.v) }; }
    friend V4 operator- (V4 a, V4 b) noexcept          { return { vsubq_f32 (a.v, b.v) }; }
    friend V4 operator* (V4 a, V4 b) noexcept          { return { vmulq_f32 (a.v, b.v) }; }
#else
    float v[4];
    static V4 zero() noexcept                          { return { { 0, 0, 0, 0 } }; }
    static V4 set (float x) noexcept                   { return { { x, x, x, x } }; }
    static V4 load (const float* p) noexcept           { return { { p[0], p[1], p[2], p[3] } }; }
    void store (float* p) const noexcept               { for (int i = 0; i < 4; ++i) p[i] = v[i]; }
    friend V4 operator+ (V4 a, V4 b) noexcept          { for (int i = 0; i < 4; ++i) a.v[i] += b.v[i]; return a; }
    friend V4 operator- (V4 a, V4 b) noexcept          { for (int i = 0; i < 4; ++i) a.v[i] -= b.v[i]; return a; }
    friend V4 operator* (V4 a, V4 b) noexcept          { for (int i = 0; i < 4; ++i) a.v[i] *= b.v[i]; return a; }
#endif
    float sum() const noexcept
    {
        float t[4];
        store (t);
        return (t[0] + t[1]) + (t[2] + t[3]);
    }
};

inline float dot (const float* a, const float* b, int n) noexcept
{
    V4 s0 = V4::zero(), s1 = s0, s2 = s0, s3 = s0;
    int i = 0;
    for (; i + 16 <= n; i += 16)
    {
        s0 = s0 + V4::load (a + i)      * V4::load (b + i);
        s1 = s1 + V4::load (a + i + 4)  * V4::load (b + i + 4);
        s2 = s2 + V4::load (a + i + 8)  * V4::load (b + i + 8);
        s3 = s3 + V4::load (a + i + 12) * V4::load (b + i + 12);
    }
    for (; i + 4 <= n; i += 4)
        s0 = s0 + V4::load (a + i) * V4::load (b + i);
    float r = ((s0 + s1) + (s2 + s3)).sum();
    for (; i < n; ++i)
        r += a[i] * b[i];
    return r;
}

// dot (x, a + t * (b - a))
inline float dotLerp (const float* x, const float* a, const float* b, float t, int n) noexcept
{
    V4 s0 = V4::zero(), s1 = s0;
    const V4 vt = V4::set (t);
    for (int i = 0; i + 8 <= n; i += 8)
    {
        const V4 a0 = V4::load (a + i), a1 = V4::load (a + i + 4);
        s0 = s0 + V4::load (x + i)     * (a0 + vt * (V4::load (b + i) - a0));
        s1 = s1 + V4::load (x + i + 4) * (a1 + vt * (V4::load (b + i + 4) - a1));
    }
    return (s0 + s1).sum();
}

// Complex Stockham FFT, result in place, forward transform, split real / imaginary arrays.
class Fft
{
public:
    void prepare (int maxSize)
    {
        size = maxSize;
        cosT.resize (static_cast<size_t> (size));
        sinT.resize (static_cast<size_t> (size));
        for (int i = 0; i < size; ++i)
        {
            const double a = -2.0 * 3.14159265358979323846 * i / size;
            cosT[static_cast<size_t> (i)] = static_cast<float> (std::cos (a));
            sinT[static_cast<size_t> (i)] = static_cast<float> (std::sin (a));
        }
        workRe.assign (static_cast<size_t> (size), 0.0f);
        workIm.assign (static_cast<size_t> (size), 0.0f);
    }

    void forward (float* re, float* im, int n) noexcept
    {
        float *xr = re, *xi = im, *yr = workRe.data(), *yi = workIm.data();
        int len = n, s = 1;
        for (; len >= 4; len /= 4, s *= 4)
        {
            const int m = len / 4, step = size / len;
            for (int p = 0; p < m; ++p)
            {
                const float w1r = cosT[static_cast<size_t> (p * step)],     w1i = sinT[static_cast<size_t> (p * step)];
                const float w2r = cosT[static_cast<size_t> (2 * p * step)], w2i = sinT[static_cast<size_t> (2 * p * step)];
                const float w3r = cosT[static_cast<size_t> (3 * p * step)], w3i = sinT[static_cast<size_t> (3 * p * step)];
                const float *ar = xr + s * p, *br = ar + s * m, *cr = br + s * m, *dr = cr + s * m;
                const float *ai = xi + s * p, *bi = ai + s * m, *ci = bi + s * m, *di = ci + s * m;
                float *o0r = yr + 4 * s * p, *o1r = o0r + s, *o2r = o1r + s, *o3r = o2r + s;
                float *o0i = yi + 4 * s * p, *o1i = o0i + s, *o2i = o1i + s, *o3i = o2i + s;
                if (s == 1)
                {
                    const float pr = ar[0] + cr[0], pi = ai[0] + ci[0], qr = ar[0] - cr[0], qi = ai[0] - ci[0];
                    const float rr = br[0] + dr[0], ri = bi[0] + di[0], tr = bi[0] - di[0], ti = dr[0] - br[0];
                    o0r[0] = pr + rr;                 o0i[0] = pi + ri;
                    const float ur = qr + tr, ui = qi + ti, vr = pr - rr, vi = pi - ri, zr = qr - tr, zi = qi - ti;
                    o1r[0] = ur * w1r - ui * w1i;     o1i[0] = ur * w1i + ui * w1r;
                    o2r[0] = vr * w2r - vi * w2i;     o2i[0] = vr * w2i + vi * w2r;
                    o3r[0] = zr * w3r - zi * w3i;     o3i[0] = zr * w3i + zi * w3r;
                    continue;
                }
                const V4 W1r = V4::set (w1r), W1i = V4::set (w1i), W2r = V4::set (w2r), W2i = V4::set (w2i),
                         W3r = V4::set (w3r), W3i = V4::set (w3i);
                for (int q = 0; q < s; q += 4)
                {
                    const V4 Ar = V4::load (ar + q), Ai = V4::load (ai + q), Br = V4::load (br + q), Bi = V4::load (bi + q);
                    const V4 Cr = V4::load (cr + q), Ci = V4::load (ci + q), Dr = V4::load (dr + q), Di = V4::load (di + q);
                    const V4 pr = Ar + Cr, pi = Ai + Ci, qr = Ar - Cr, qi = Ai - Ci;
                    const V4 rr = Br + Dr, ri = Bi + Di, tr = Bi - Di, ti = Dr - Br;
                    (pr + rr).store (o0r + q);
                    (pi + ri).store (o0i + q);
                    const V4 ur = qr + tr, ui = qi + ti, vr = pr - rr, vi = pi - ri, zr = qr - tr, zi = qi - ti;
                    (ur * W1r - ui * W1i).store (o1r + q);  (ur * W1i + ui * W1r).store (o1i + q);
                    (vr * W2r - vi * W2i).store (o2r + q);  (vr * W2i + vi * W2r).store (o2i + q);
                    (zr * W3r - zi * W3i).store (o3r + q);  (zr * W3i + zi * W3r).store (o3i + q);
                }
            }
            std::swap (xr, yr);
            std::swap (xi, yi);
        }
        if (len == 2)
        {
            for (int q = 0; q < s; ++q)
            {
                const float ar = xr[q], ai = xi[q], br = xr[q + s], bi = xi[q + s];
                yr[q] = ar + br;      yi[q] = ai + bi;
                yr[q + s] = ar - br;  yi[q + s] = ai - bi;
            }
            std::swap (xr, yr);
            std::swap (xi, yi);
        }
        if (xr != re)
            for (int i = 0; i < n; ++i)
            {
                re[i] = xr[i];
                im[i] = xi[i];
            }
    }

private:
    int size = 0;
    std::vector<float> cosT, sinT, workRe, workIm;
};
} // namespace ovt::cycle
