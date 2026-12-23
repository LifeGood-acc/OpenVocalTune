#pragma once
// Small mixed-radix (2, 3, 4, 5) complex FFT, Stockham autosort, split re/im, single precision.
// Header only, private to the spectral shifter. Written from scratch, no third-party code.
#include <cmath>
#include <cstddef>
#include <memory>
#include <vector>

#if defined(__SSE2__) || defined(_M_X64)
 #include <emmintrin.h>
 #define OVT_SPECTRAL_SSE 1
#elif defined(__ARM_NEON) || defined(__aarch64__) || defined(_M_ARM64)
 #include <arm_neon.h>
 #define OVT_SPECTRAL_NEON 1
#endif

namespace ovt::spectral
{
// Four floats. SSE2 on x86-64, NEON on arm64, plain loops elsewhere.
struct F4
{
#if OVT_SPECTRAL_SSE
    __m128 v;
    static F4 zero() noexcept                          { return { _mm_setzero_ps() }; }
    static F4 all (float a) noexcept                   { return { _mm_set1_ps (a) }; }
    static F4 load (const float* p) noexcept           { return { _mm_loadu_ps (p) }; }
    void store (float* p) const noexcept               { _mm_storeu_ps (p, v); }
    friend F4 operator+ (F4 a, F4 b) noexcept          { return { _mm_add_ps (a.v, b.v) }; }
    friend F4 operator- (F4 a, F4 b) noexcept          { return { _mm_sub_ps (a.v, b.v) }; }
    friend F4 operator* (F4 a, F4 b) noexcept          { return { _mm_mul_ps (a.v, b.v) }; }
#elif OVT_SPECTRAL_NEON
    float32x4_t v;
    static F4 zero() noexcept                          { return { vdupq_n_f32 (0.0f) }; }
    static F4 all (float a) noexcept                   { return { vdupq_n_f32 (a) }; }
    static F4 load (const float* p) noexcept           { return { vld1q_f32 (p) }; }
    void store (float* p) const noexcept               { vst1q_f32 (p, v); }
    friend F4 operator+ (F4 a, F4 b) noexcept          { return { vaddq_f32 (a.v, b.v) }; }
    friend F4 operator- (F4 a, F4 b) noexcept          { return { vsubq_f32 (a.v, b.v) }; }
    friend F4 operator* (F4 a, F4 b) noexcept          { return { vmulq_f32 (a.v, b.v) }; }
#else
    float v[4];
    static F4 zero() noexcept                          { return all (0.0f); }
    static F4 all (float a) noexcept                   { return { { a, a, a, a } }; }
    static F4 load (const float* p) noexcept           { return { { p[0], p[1], p[2], p[3] } }; }
    void store (float* p) const noexcept               { for (int i = 0; i < 4; ++i) p[i] = v[i]; }
    friend F4 operator+ (F4 a, F4 b) noexcept          { for (int i = 0; i < 4; ++i) a.v[i] += b.v[i]; return a; }
    friend F4 operator- (F4 a, F4 b) noexcept          { for (int i = 0; i < 4; ++i) a.v[i] -= b.v[i]; return a; }
    friend F4 operator* (F4 a, F4 b) noexcept          { for (int i = 0; i < 4; ++i) a.v[i] *= b.v[i]; return a; }
#endif
    float sum() const noexcept { float t[4]; store (t); return (t[0] + t[1]) + (t[2] + t[3]); }
};

struct FftStage
{
    int radix = 0, m = 0, stride = 0;   // m = remaining length / radix
    std::vector<float> wr, wi;          // (radix - 1) blocks of m twiddles
};

struct FftPlan
{
    int n = 0;
    std::vector<FftStage> stages;

    explicit FftPlan (int size) : n (size)
    {
        int rest = size, stride = 1;
        while (rest > 1)
        {
            const int r = rest % 4 == 0 ? 4 : rest % 2 == 0 ? 2 : rest % 3 == 0 ? 3 : 5;
            FftStage s;
            s.radix = r; s.m = rest / r; s.stride = stride;
            s.wr.resize ((size_t) ((r - 1) * s.m));
            s.wi.resize (s.wr.size());
            for (int j = 1; j < r; ++j)
                for (int p = 0; p < s.m; ++p)
                {
                    const double a = -2.0 * 3.14159265358979323846 * (double) j * p / rest;
                    s.wr[(size_t) ((j - 1) * s.m + p)] = (float) std::cos (a);
                    s.wi[(size_t) ((j - 1) * s.m + p)] = (float) std::sin (a);
                }
            stages.push_back (std::move (s));
            rest /= r; stride *= r;
        }
    }

    static bool isSmooth (int v) noexcept
    {
        if (v < 1) return false;
        for (int p : { 2, 3, 5 }) while (v % p == 0) v /= p;
        return v == 1;
    }

    // Forward transform, unscaled. Data in (re, im); (tr, ti) is scratch of the same size. The inverse is forward (im, re, ti, tr).
    void forward (float* re, float* im, float* tr, float* ti) const noexcept
    {
        float *xr = re, *xi = im, *yr = tr, *yi = ti;
        for (const auto& s : stages)
        {
            switch (s.radix)
            {
                case 4: radix4 (s, xr, xi, yr, yi); break;
                case 2: radix2 (s, xr, xi, yr, yi); break;
                case 3: radix3 (s, xr, xi, yr, yi); break;
                default: radix5 (s, xr, xi, yr, yi); break;
            }
            std::swap (xr, yr); std::swap (xi, yi);
        }
        if (xr != re)
            for (int i = 0; i < n; ++i) { re[i] = xr[i]; im[i] = xi[i]; }
    }

private:
#if defined(__GNUC__) || defined(__clang__) || defined(_MSC_VER)
 #define OVT_FFT_RESTRICT __restrict
#else
 #define OVT_FFT_RESTRICT
#endif
    using In = const float* OVT_FFT_RESTRICT;
    using Out = float* OVT_FFT_RESTRICT;

    static void radix4 (const FftStage& st, In xr, In xi, Out yr, Out yi) noexcept
    {
        const int s = st.stride, m = st.m, sm = s * m;
        const float *w1r = st.wr.data(), *w1i = st.wi.data();
        const float *w2r = w1r + m, *w2i = w1i + m, *w3r = w2r + m, *w3i = w2i + m;
        for (int p = 0; p < m; ++p)
        {
            const float ar = w1r[p], ai = w1i[p], br = w2r[p], bi = w2i[p], cr = w3r[p], ci = w3i[p];
            const int i0 = s * p, o0 = 4 * s * p;
            In r0 = xr + i0, r1 = r0 + sm, r2 = r1 + sm, r3 = r2 + sm;
            In q0 = xi + i0, q1 = q0 + sm, q2 = q1 + sm, q3 = q2 + sm;
            Out u0 = yr + o0; Out u1 = u0 + s; Out u2 = u1 + s; Out u3 = u2 + s;
            Out v0 = yi + o0; Out v1 = v0 + s; Out v2 = v1 + s; Out v3 = v2 + s;
            for (int q = 0; q < s; ++q)
            {
                const float t0r = r0[q] + r2[q], t0i = q0[q] + q2[q], t1r = r0[q] - r2[q], t1i = q0[q] - q2[q];
                const float t2r = r1[q] + r3[q], t2i = q1[q] + q3[q], t3r = q1[q] - q3[q], t3i = r3[q] - r1[q];
                const float b1r = t1r + t3r, b1i = t1i + t3i, b2r = t0r - t2r, b2i = t0i - t2i, b3r = t1r - t3r, b3i = t1i - t3i;
                u0[q] = t0r + t2r;             v0[q] = t0i + t2i;
                u1[q] = b1r * ar - b1i * ai;   v1[q] = b1r * ai + b1i * ar;
                u2[q] = b2r * br - b2i * bi;   v2[q] = b2r * bi + b2i * br;
                u3[q] = b3r * cr - b3i * ci;   v3[q] = b3r * ci + b3i * cr;
            }
        }
    }

    static void radix2 (const FftStage& st, In xr, In xi, Out yr, Out yi) noexcept
    {
        const int s = st.stride, m = st.m, sm = s * m;
        for (int p = 0; p < m; ++p)
        {
            const float ar = st.wr[(size_t) p], ai = st.wi[(size_t) p];
            In r0 = xr + s * p, r1 = r0 + sm; In q0 = xi + s * p, q1 = q0 + sm;
            Out u0 = yr + 2 * s * p; Out u1 = u0 + s; Out v0 = yi + 2 * s * p; Out v1 = v0 + s;
            for (int q = 0; q < s; ++q)
            {
                const float dr = r0[q] - r1[q], di = q0[q] - q1[q];
                u0[q] = r0[q] + r1[q];         v0[q] = q0[q] + q1[q];
                u1[q] = dr * ar - di * ai;     v1[q] = dr * ai + di * ar;
            }
        }
    }

    static void radix3 (const FftStage& st, In xr, In xi, Out yr, Out yi) noexcept
    {
        const int s = st.stride, m = st.m, sm = s * m;
        constexpr float h = 0.86602540378443864676f;
        for (int p = 0; p < m; ++p)
        {
            const float ar = st.wr[(size_t) p], ai = st.wi[(size_t) p], br = st.wr[(size_t) (m + p)], bi = st.wi[(size_t) (m + p)];
            In r0 = xr + s * p, r1 = r0 + sm, r2 = r1 + sm; In q0 = xi + s * p, q1 = q0 + sm, q2 = q1 + sm;
            Out u0 = yr + 3 * s * p; Out u1 = u0 + s; Out u2 = u1 + s;
            Out v0 = yi + 3 * s * p; Out v1 = v0 + s; Out v2 = v1 + s;
            for (int q = 0; q < s; ++q)
            {
                const float tr = r1[q] + r2[q], ti = q1[q] + q2[q];
                const float er = r0[q] - 0.5f * tr, ei = q0[q] - 0.5f * ti;
                const float fr = h * (q1[q] - q2[q]), fi = h * (r2[q] - r1[q]);
                const float b1r = er + fr, b1i = ei + fi, b2r = er - fr, b2i = ei - fi;
                u0[q] = r0[q] + tr;            v0[q] = q0[q] + ti;
                u1[q] = b1r * ar - b1i * ai;   v1[q] = b1r * ai + b1i * ar;
                u2[q] = b2r * br - b2i * bi;   v2[q] = b2r * bi + b2i * br;
            }
        }
    }

    static void radix5 (const FftStage& st, In xr, In xi, Out yr, Out yi) noexcept
    {
        const int s = st.stride, m = st.m, sm = s * m;
        constexpr float c1 = 0.30901699437494742410f, c2 = -0.80901699437494742410f;
        constexpr float s1 = 0.95105651629515357212f, s2 = 0.58778525229247312917f;
        for (int p = 0; p < m; ++p)
        {
            float wr[4], wi[4];
            for (int j = 0; j < 4; ++j) { wr[j] = st.wr[(size_t) (j * m + p)]; wi[j] = st.wi[(size_t) (j * m + p)]; }
            In r0 = xr + s * p, r1 = r0 + sm, r2 = r1 + sm, r3 = r2 + sm, r4 = r3 + sm;
            In q0 = xi + s * p, q1 = q0 + sm, q2 = q1 + sm, q3 = q2 + sm, q4 = q3 + sm;
            Out u0 = yr + 5 * s * p; Out u1 = u0 + s; Out u2 = u1 + s; Out u3 = u2 + s; Out u4 = u3 + s;
            Out v0 = yi + 5 * s * p; Out v1 = v0 + s; Out v2 = v1 + s; Out v3 = v2 + s; Out v4 = v3 + s;
            for (int q = 0; q < s; ++q)
            {
                const float a1r = r1[q] + r4[q], a1i = q1[q] + q4[q], d1r = r1[q] - r4[q], d1i = q1[q] - q4[q];
                const float a2r = r2[q] + r3[q], a2i = q2[q] + q3[q], d2r = r2[q] - r3[q], d2i = q2[q] - q3[q];
                const float e1r = r0[q] + c1 * a1r + c2 * a2r, e1i = q0[q] + c1 * a1i + c2 * a2i;
                const float e2r = r0[q] + c2 * a1r + c1 * a2r, e2i = q0[q] + c2 * a1i + c1 * a2i;
                const float f1r = s1 * d1i + s2 * d2i, f1i = -(s1 * d1r + s2 * d2r);
                const float f2r = s2 * d1i - s1 * d2i, f2i = -(s2 * d1r - s1 * d2r);
                const float b1r = e1r + f1r, b1i = e1i + f1i, b4r = e1r - f1r, b4i = e1i - f1i;
                const float b2r = e2r + f2r, b2i = e2i + f2i, b3r = e2r - f2r, b3i = e2i - f2i;
                u0[q] = r0[q] + a1r + a2r;             v0[q] = q0[q] + a1i + a2i;
                u1[q] = b1r * wr[0] - b1i * wi[0];     v1[q] = b1r * wi[0] + b1i * wr[0];
                u2[q] = b2r * wr[1] - b2i * wi[1];     v2[q] = b2r * wi[1] + b2i * wr[1];
                u3[q] = b3r * wr[2] - b3i * wi[2];     v3[q] = b3r * wi[2] + b3i * wr[2];
                u4[q] = b4r * wr[3] - b4i * wi[3];     v4[q] = b4r * wi[3] + b4i * wr[3];
            }
        }
    }
#undef OVT_FFT_RESTRICT
};

// Plans for every 5-smooth size up to maxSize. Immutable after construction, shared between instances.
struct FftBank
{
    int maxSize = 0;
    std::vector<std::unique_ptr<FftPlan>> plans;   // index = size, null where not smooth
    std::vector<int> smoothUp;                     // smallest smooth size >= index

    explicit FftBank (int maxN) : maxSize (maxN)
    {
        while (! FftPlan::isSmooth (maxSize)) ++maxSize;
        plans.resize ((size_t) maxSize + 1);
        smoothUp.assign ((size_t) maxSize + 1, maxSize);
        int up = maxSize;
        for (int i = maxSize; i >= 1; --i)
        {
            if (FftPlan::isSmooth (i)) { up = i; if (i >= 8) plans[(size_t) i] = std::make_unique<FftPlan> (i); }
            smoothUp[(size_t) i] = up;
        }
    }
    const FftPlan& plan (int n) const noexcept { return *plans[(size_t) n]; }
};
} // namespace ovt::spectral
