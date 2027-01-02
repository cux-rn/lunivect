/*
 * Lunivect - compile-time configuration and portability macros.
 * SPDX-License-Identifier: MIT
 *
 * This header has no dependencies other than the user configuration file named by
 * LNV_CONFIG_FILE (optional). It must stay valid as C17 and as C++17.
 * @stability stable
 */
#ifndef LUNIVECT_CONFIG_H
#define LUNIVECT_CONFIG_H

#ifdef LNV_CONFIG_FILE
#include LNV_CONFIG_FILE
#endif

/* ---- Language level ---------------------------------------------------- */
#if defined(__cplusplus)
#  define LNV_LANG_CPP 1
#elif !defined(__STDC_VERSION__) || __STDC_VERSION__ < 201112L
#  error "Lunivect requires C17 (or at least C11) or C++17."
#endif

/* ---- Platform ---------------------------------------------------------- */
#if defined(_WIN32)
#  define LNV_PLATFORM_WINDOWS 1
#elif defined(__ANDROID__)
#  define LNV_PLATFORM_ANDROID 1
#  define LNV_PLATFORM_POSIX 1
#elif defined(__APPLE__)
#  include <TargetConditionals.h>
#  if TARGET_OS_IPHONE
#    define LNV_PLATFORM_IOS 1
#  else
#    define LNV_PLATFORM_MACOS 1
#  endif
#  define LNV_PLATFORM_APPLE 1
#  define LNV_PLATFORM_POSIX 1
#elif defined(__EMSCRIPTEN__)
#  define LNV_PLATFORM_EMSCRIPTEN 1
#  define LNV_PLATFORM_POSIX 1
#elif defined(__linux__)
#  define LNV_PLATFORM_LINUX 1
#  define LNV_PLATFORM_POSIX 1
#elif defined(__unix__)
#  define LNV_PLATFORM_POSIX 1
#else
#  error "Unsupported platform."
#endif

/* ---- Compiler ---------------------------------------------------------- */
#if defined(__clang__)
#  define LNV_COMPILER_CLANG 1
#elif defined(__GNUC__)
#  define LNV_COMPILER_GCC 1
#elif defined(_MSC_VER)
#  define LNV_COMPILER_MSVC 1
#else
#  error "Unsupported compiler."
#endif
#if defined(__GNUC__) || defined(__clang__)
#  define LNV_COMPILER_GNU_LIKE 1
#endif

/* ---- Architecture ------------------------------------------------------ */
#if defined(_M_X64) || defined(__x86_64__)
#  define LNV_ARCH_X64 1
#  define LNV_HAS_SSE2 1
#elif defined(_M_ARM64) || defined(__aarch64__)
#  define LNV_ARCH_ARM64 1
#  define LNV_HAS_NEON 1
#elif defined(_M_IX86) || defined(__i386__)
#  define LNV_ARCH_X86 1
#elif defined(_M_ARM) || defined(__arm__)
#  define LNV_ARCH_ARM32 1
#elif defined(__wasm32__)
#  define LNV_ARCH_WASM32 1
#endif
#if defined(LNV_COMPILER_MSVC) && !defined(LNV_ARCH_X64) && !defined(LNV_ARCH_ARM64)
#  error "MSVC builds are supported on x64 and ARM64 only."
#endif

/* ---- Build type -------------------------------------------------------- */
#if !defined(NDEBUG) || defined(LNV_FORCE_DEBUG)
#  define LNV_DEBUG 1
#endif

/* ---- Symbol visibility ------------------------------------------------- */
#if defined(LNV_SHARED)
#  if defined(LNV_PLATFORM_WINDOWS)
#    if defined(LNV_BUILDING_LIBRARY)
#      define LNV_API __declspec(dllexport)
#    else
#      define LNV_API __declspec(dllimport)
#    endif
#  else
#    define LNV_API __attribute__((visibility("default")))
#  endif
#else
#  define LNV_API
#endif

#if defined(__cplusplus)
#  define LNV_EXTERN_C_BEGIN extern "C" {
#  define LNV_EXTERN_C_END   }
#else
#  define LNV_EXTERN_C_BEGIN
#  define LNV_EXTERN_C_END
#endif

/* ---- Language feature shims (identical meaning in C17 and C++17) ------- */
#if defined(__cplusplus)
#  define LNV_STATIC_ASSERT(cond, msg) static_assert(cond, msg)
#  define LNV_ALIGNOF(type) alignof(type)
#  define LNV_THREAD_LOCAL thread_local
#  define LNV_NORETURN [[noreturn]]
#else
#  define LNV_STATIC_ASSERT(cond, msg) _Static_assert(cond, msg)
#  define LNV_ALIGNOF(type) _Alignof(type)
#  if defined(LNV_COMPILER_MSVC)
#    define LNV_THREAD_LOCAL __declspec(thread)
#    define LNV_NORETURN __declspec(noreturn)
#  else
#    define LNV_THREAD_LOCAL _Thread_local
#    define LNV_NORETURN _Noreturn
#  endif
#endif

#define LNV_INLINE static inline

/* In front of a function whose result must not be forgotten: without it there is no object, no file, no picture. The compiler
 * warns when a call throws it away; `(void)lnv_...` says that it is meant. C17 has it only in Clang: GCC would warn about
 * the `(void)`, too, and MSVC has nothing. */
#if (defined(__cplusplus) && __cplusplus >= 201703L) || (defined(_MSVC_LANG) && _MSVC_LANG >= 201703L) || \
    (!defined(__cplusplus) && defined(__STDC_VERSION__) && __STDC_VERSION__ >= 202311L && !defined(_MSC_VER))
#  define LNV_MUST_CHECK [[nodiscard]]
#elif defined(__clang__)
#  define LNV_MUST_CHECK __attribute__((warn_unused_result))
#else
#  define LNV_MUST_CHECK
#endif

#if defined(LNV_COMPILER_GNU_LIKE)
#  define LNV_LIKELY(x) __builtin_expect(!!(x), 1)
#  define LNV_UNLIKELY(x) __builtin_expect(!!(x), 0)
#  define LNV_PRINTF_FORMAT(fmt_index, args_index) __attribute__((format(printf, fmt_index, args_index)))
#else
#  define LNV_LIKELY(x) (x)
#  define LNV_UNLIKELY(x) (x)
#  define LNV_PRINTF_FORMAT(fmt_index, args_index)
#endif

/* Cross-compiler deprecation marker (RFC-0021 §4.4). Define LNV_DISABLE_DEPRECATION_WARNINGS to silence. */
#if !defined(LNV_DEPRECATED)
#  if defined(LNV_DISABLE_DEPRECATION_WARNINGS)
#    define LNV_DEPRECATED(msg)
#  elif defined(LNV_COMPILER_MSVC)
#    define LNV_DEPRECATED(msg) __declspec(deprecated(msg))
#  elif defined(LNV_COMPILER_GNU_LIKE)
#    define LNV_DEPRECATED(msg) __attribute__((deprecated(msg)))
#  else
#    define LNV_DEPRECATED(msg)
#  endif
#endif

#define LNV_UNUSED(x) ((void)(x))
#define LNV_ARRAY_COUNT(a) (sizeof(a) / sizeof((a)[0]))

/* Default alignment of general-purpose allocations (bytes). */
#define LNV_DEFAULT_ALIGN 16u

/* Assumed cache line size for padding concurrent data structures. */
#define LNV_CACHE_LINE 64u

#endif /* LUNIVECT_CONFIG_H */
