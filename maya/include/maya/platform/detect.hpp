#pragma once
// maya::platform::detect - Compile-time platform identity
//
// Every platform fact is a constexpr value, DERIVED from maya/core/target.hpp
// (which re-exports jaal's one decision of what the platform is). Nothing in
// this file reads a compiler's raw target macro; the compiler-portability
// spellings at the bottom (restrict, force-inline) ask MAYA_CC_* too.
// All other maya code branches on the constexpr values or uses concept
// dispatch.
//

#include <cstdint>
#include <type_traits>

#include "../core/target.hpp"

namespace maya::platform {

// ============================================================================
// Architecture
// ============================================================================

enum class Arch : uint8_t {
    X86_64,
    Aarch64,
    Riscv64,
    Wasm32,
    Unknown,
};

inline constexpr Arch arch =
#if MAYA_CPU_X86_64
    Arch::X86_64;
#elif MAYA_CPU_ARM64
    Arch::Aarch64;
#elif defined(__riscv) && (__riscv_xlen == 64)
    Arch::Riscv64;
#elif defined(__wasm32__)
    Arch::Wasm32;
#else
    Arch::Unknown;
#endif

// ============================================================================
// SIMD capability flags (compile-time)
// ============================================================================

struct SimdCaps {
    bool avx512f  : 1 = false;
    bool avx2     : 1 = false;
    bool sse2     : 1 = false;
    bool neon     : 1 = false;
    bool sve      : 1 = false;    // ARM SVE (future)
    bool rvv      : 1 = false;    // RISC-V V (future)
    bool crc32_hw : 1 = false;    // Hardware CRC32 (ARM or SSE4.2)
};

inline constexpr SimdCaps simd_caps = {
#if MAYA_ISA_AVX512F
    .avx512f = true,
#endif
#if MAYA_ISA_AVX2
    .avx2 = true,
#endif
#if MAYA_CPU_X86_64
    .sse2 = true,                  // x86-64 baseline
#endif
#if MAYA_CPU_ARM64 || MAYA_ISA_NEON
    .neon = true,                  // AArch64 baseline, ARMv7+NEON build
#endif
#if defined(__ARM_FEATURE_SVE)
    .sve = true,
#endif
#if defined(__riscv_v)
    .rvv = true,
#endif
#if defined(__ARM_FEATURE_CRC32) || MAYA_ISA_SSE42
    .crc32_hw = true,
#endif
};

} // namespace maya::platform

// ============================================================================
// Compiler portability macros
// ============================================================================

// restrict qualifier: optimizer hint for non-aliasing pointers.
#define MAYA_RESTRICT __restrict__

// Force-inline hint — stronger than [[nodiscard]], used in hot paths.
// Use MAYA_FORCEINLINE in place of 'inline' for free functions.
// Use MAYA_ALWAYS_INLINE as an attribute on member functions.
#if MAYA_CC_GNU_EXT
    #define MAYA_FORCEINLINE inline __attribute__((always_inline))
    #define MAYA_ALWAYS_INLINE __attribute__((always_inline))
#else
    #define MAYA_FORCEINLINE inline
    #define MAYA_ALWAYS_INLINE
#endif
