#pragma once
// Flush-to-zero for the lifetime of the object; the caller's floating point state is restored on exit. x86, x86_64, arm64.
#include <cstdint>

#if defined(__SSE__) || defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 1)
 #define OVT_DENORMALS_SSE 1
 #include <xmmintrin.h>
#elif defined(__aarch64__)
 #define OVT_DENORMALS_ARM64 1
#elif defined(_M_ARM64)
 #define OVT_DENORMALS_ARM64_MSVC 1
 #include <intrin.h>
#endif

namespace ovt
{
class DenormalGuard
{
public:
    DenormalGuard() noexcept : saved (read())   { write (saved | flushBits); }
    ~DenormalGuard()                            { write (saved); }
    DenormalGuard (const DenormalGuard&) = delete;
    DenormalGuard& operator= (const DenormalGuard&) = delete;

    // Raw control register, 0 on unknown CPUs. Public for the tests.
    static std::uint64_t read() noexcept
    {
       #if defined(OVT_DENORMALS_SSE)
        return _mm_getcsr();
       #elif defined(OVT_DENORMALS_ARM64)
        std::uint64_t v;
        __asm__ __volatile__ ("mrs %0, fpcr" : "=r" (v));
        return v;
       #elif defined(OVT_DENORMALS_ARM64_MSVC)
        return static_cast<std::uint64_t> (_ReadStatusReg (ARM64_FPCR));
       #else
        return 0;
       #endif
    }

private:
    static void write (std::uint64_t v) noexcept
    {
       #if defined(OVT_DENORMALS_SSE)
        _mm_setcsr (static_cast<unsigned int> (v));
       #elif defined(OVT_DENORMALS_ARM64)
        __asm__ __volatile__ ("msr fpcr, %0" : : "r" (v));
       #elif defined(OVT_DENORMALS_ARM64_MSVC)
        _WriteStatusReg (ARM64_FPCR, static_cast<__int64> (v));
       #else
        (void) v;
       #endif
    }

   #if defined(OVT_DENORMALS_SSE)
    static constexpr std::uint64_t flushBits = 0x8040;       // FTZ | DAZ
   #else
    static constexpr std::uint64_t flushBits = 1u << 24;     // FPCR.FZ
   #endif
    std::uint64_t saved;
};
} // namespace ovt
