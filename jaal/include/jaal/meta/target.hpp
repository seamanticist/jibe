#pragma once
// jaal::platform::target: what this is compiled FOR: the compiler, the CPU
// and the vector instructions it may use, on GNU/Linux.
//
// In meta/ because it depends on nothing: every layer (meta, core, kernel,
// platform) and every project above may include it.
//
// THE one place in jaal, maya and jibe that reads the compiler's predefined
// target macros (__linux__, __clang__, __GNUC__, __aarch64__, __SSE2__, ...).
// The OS is not a question: this header refuses anything but GNU/Linux.
// Everything else asks here, as JAAL_CC_* / JAAL_CPU_* / JAAL_ISA_* (maya
// re-exports them as MAYA_*). The one_os lint fails any file that tests a raw
// target macro outside this one. Every macro is ALWAYS defined, 0 or 1, so
// `#if` (never `#ifdef`) reads it.

// ── the operating system: Linux, and nothing else ─────────────────────────────
#if !defined(__linux__) || defined(__ANDROID__)
#  error "jaal: GNU/Linux only"
#endif

// ── the compiler ─────────────────────────────────────────────────────────────────────────────
// Exactly one of CLANG / GCC is 1 on a compiler this stack builds with.
#if defined(__clang__)
#  define JAAL_CC_CLANG 1
#else
#  define JAAL_CC_CLANG 0
#endif
#if defined(__GNUC__) && !defined(__clang__)
#  define JAAL_CC_GCC 1
#else
#  define JAAL_CC_GCC 0
#endif
/// GNU extensions (__PRETTY_FUNCTION__, __is_same): GCC and clang.
#define JAAL_CC_GNU_EXT (JAAL_CC_CLANG || JAAL_CC_GCC)
/// A native 128-bit integer (__int128): GCC and clang on 64-bit targets. Code that wants one tests this and keeps an exact fallback.
#if defined(__SIZEOF_INT128__)
#  define JAAL_CC_INT128 1
#else
#  define JAAL_CC_INT128 0
#endif

// ── the CPU and its vector unit ─────────────────────────────────────────────────────────────
#if defined(__aarch64__)
#  define JAAL_CPU_ARM64 1
#else
#  define JAAL_CPU_ARM64 0
#endif
#if defined(__x86_64__)
#  define JAAL_CPU_X86_64 1
#else
#  define JAAL_CPU_X86_64 0
#endif
/// 32-bit x86 (i386..i686): a release target of its own for
/// some projects above (their asset names, their syscall tables).
#if defined(__i386__)
#  define JAAL_CPU_X86_32 1
#else
#  define JAAL_CPU_X86_32 0
#endif
/// What the compiler may emit for this build (its -m flags), not what the
/// machine it runs on has: SIMD code tests these, never the raw __SSE2__.
#if defined(__ARM_NEON) || defined(__ARM_NEON__) || defined(__aarch64__)
#  define JAAL_ISA_NEON 1
#else
#  define JAAL_ISA_NEON 0
#endif
#if defined(__SSE2__)
#  define JAAL_ISA_SSE2 1
#else
#  define JAAL_ISA_SSE2 0
#endif
#if defined(__SSE4_1__)
#  define JAAL_ISA_SSE41 1
#else
#  define JAAL_ISA_SSE41 0
#endif
#if defined(__SSE4_2__)
#  define JAAL_ISA_SSE42 1
#else
#  define JAAL_ISA_SSE42 0
#endif
#if defined(__AVX2__)
#  define JAAL_ISA_AVX2 1
#else
#  define JAAL_ISA_AVX2 0
#endif
#if defined(__AVX512F__)
#  define JAAL_ISA_AVX512F 1
#else
#  define JAAL_ISA_AVX512F 0
#endif

