/*
 * Lunivect Core - basic types, result codes, assertions, version.
 * SPDX-License-Identifier: MIT
 * @stability stable
 */
#ifndef LUNIVECT_CORE_BASE_H
#define LUNIVECT_CORE_BASE_H

#include "lunivect/config.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

LNV_EXTERN_C_BEGIN

/* ---- Version ------------------------------------------------------------ */
#define LNV_VERSION_MAJOR 0
#define LNV_VERSION_MINOR 1
#define LNV_VERSION_PATCH 0
#define LNV_MAKE_VERSION(major, minor, patch) \
    ((uint32_t)(((uint32_t)(major) << 22) | ((uint32_t)(minor) << 12) | (uint32_t)(patch)))
#define LNV_VERSION LNV_MAKE_VERSION(LNV_VERSION_MAJOR, LNV_VERSION_MINOR, LNV_VERSION_PATCH)

/**
 * Runtime library version, encoded like LNV_MAKE_VERSION. Compare with LNV_VERSION to
 * detect a mismatch between headers and a dynamically linked library.
 * @thread any-thread
 * @ownership None.
 * @return Packed version integer.
 */
LNV_API uint32_t lnv_version(void);

/**
 * Human-readable build description: version, compiler, architecture, build type.
 * @return Static string; never NULL.
 * @ownership Static storage duration (borrowed).
 * @thread any-thread
 */
LNV_API const char *lnv_build_info(void);

/* ---- Result codes ------------------------------------------------------- */

/** 0 = success, negative = error. Positive values are reserved. */
typedef int32_t LnvResult;

/* Single definition of all Core result codes: name, value, description. */
#define LNV_RESULT_LIST(X)                                                                  \
    X(LNV_OK, 0, "success")                                                                 \
    X(LNV_ERR_INVALID_ARGUMENT, -1, "invalid argument")                                     \
    X(LNV_ERR_OUT_OF_MEMORY, -2, "out of memory")                                           \
    X(LNV_ERR_NOT_FOUND, -3, "not found")                                                   \
    X(LNV_ERR_UNSUPPORTED, -4, "not supported by this platform, device or build")           \
    X(LNV_ERR_NOT_IMPLEMENTED, -5, "not implemented yet")                                   \
    X(LNV_ERR_STALE_HANDLE, -6, "handle is invalid or refers to a destroyed object")        \
    X(LNV_ERR_WRONG_THREAD, -7, "called from a thread that does not own the object")        \
    X(LNV_ERR_PRECONDITION, -8, "precondition not met")                                     \
    X(LNV_ERR_LIMIT_EXCEEDED, -9, "resource limit exceeded")                                \
    X(LNV_ERR_PARSE, -10, "parse error")                                                    \
    X(LNV_ERR_IO, -11, "input/output error")                                                \
    X(LNV_ERR_DEVICE_LOST, -12, "device lost")                                              \
    X(LNV_ERR_TIMEOUT, -13, "timed out")                                                    \
    X(LNV_ERR_BUSY, -14, "resource busy")                                                   \
    X(LNV_ERR_OVERFLOW, -15, "arithmetic overflow")                                         \
    X(LNV_ERR_ACCESS_DENIED, -16, "access denied")                                          \
    X(LNV_ERR_ALREADY_EXISTS, -17, "already exists")                                        \
    X(LNV_ERR_INVALID_DATA, -18, "invalid or corrupt data")                                 \
    X(LNV_ERR_CANCELLED, -19, "operation cancelled")                                        \
    X(LNV_ERR_NO_SPACE, -20, "no space left on the volume")

enum {
#define LNV_RESULT_ENUM_(name, value, desc) name = (value),
    LNV_RESULT_LIST(LNV_RESULT_ENUM_)
#undef LNV_RESULT_ENUM_
    LNV_RESULT_LIST_END_ = 1
};

/** Symbolic name ("LNV_ERR_STALE_HANDLE"); "LNV_ERR_UNKNOWN" for unknown values. @thread any-thread @ownership None. @return Static NUL-terminated string. */
LNV_API const char *lnv_result_name(LnvResult result);
/** Short English description. @thread any-thread @ownership None. @return Static NUL-terminated string. */
LNV_API const char *lnv_result_description(LnvResult result);

/* ---- String view -------------------------------------------------------- */

/** UTF-8 string view. Not necessarily NUL-terminated. */
typedef struct LnvStr {
    const char *ptr;
    size_t len;
} LnvStr;

LNV_INLINE LnvStr lnv_str_make(const char *ptr, size_t len)
{
    LnvStr s;
    s.ptr = ptr;
    s.len = len;
    return s;
}
/** View of a string literal, e.g. LNV_STR("abc"). */
#define LNV_STR(literal) lnv_str_make((literal), sizeof(literal) - 1u)

/* ---- Assertions and panic ----------------------------------------------- */

/**
 * Panic callback signature. Invoked synchronously on whichever thread calls `lnv_panic` or trips
 * a failed `LNV_ASSERT` (any-thread; implementations must be thread-safe and avoid re-entering
 * Lunivect APIs).
 */
typedef void (*LnvPanicHandler)(const char *file, int line, const char *message, void *user);

/**
 * Install a process-wide panic hook (e.g. to write a crash dump). This is the only
 * process-wide mutable setting in Core; set it once during start-up.
 * @thread any-thread
 * @ownership Borrows `user` until replaced or cleared.
 * @return None.
 */
LNV_API void lnv_set_panic_handler(LnvPanicHandler handler, void *user);

/** Report an unrecoverable internal error, call the panic hook, then abort(). @thread any-thread @ownership Borrows `file` and `message`. @return Does not return. */
LNV_NORETURN LNV_API void lnv_panic(const char *file, int line, const char *message);

/** Internal: reports a failed LNV_VERIFY_ARG and returns LNV_ERR_INVALID_ARGUMENT. @thread any-thread @ownership Borrows `file` and `expression`. @return LNV_ERR_INVALID_ARGUMENT. */
LNV_API LnvResult lnv_verify_arg_failed_(const char *file, int line, const char *expression);

#if defined(LNV_DEBUG)
#  define LNV_ASSERT(cond) \
      do { if (LNV_UNLIKELY(!(cond))) lnv_panic(__FILE__, __LINE__, "assertion failed: " #cond); } while (0)
#else
#  define LNV_ASSERT(cond) ((void)0)
#endif

/** Public API argument check; kept in release builds. Use in functions returning LnvResult. */
#define LNV_VERIFY_ARG(cond) \
    do { if (LNV_UNLIKELY(!(cond))) return lnv_verify_arg_failed_(__FILE__, __LINE__, #cond); } while (0)
/** Variant for functions returning a value other than LnvResult. */
#define LNV_VERIFY_ARG_RET(cond, ret) \
    do { if (LNV_UNLIKELY(!(cond))) { (void)lnv_verify_arg_failed_(__FILE__, __LINE__, #cond); return ret; } } while (0)
/** Variant for void functions. */
#define LNV_VERIFY_ARG_VOID(cond) \
    do { if (LNV_UNLIKELY(!(cond))) { (void)lnv_verify_arg_failed_(__FILE__, __LINE__, #cond); return; } } while (0)

#define LNV_PANIC(message) lnv_panic(__FILE__, __LINE__, (message))

/* ---- Struct-size versioning of descriptor structs ------------------------ */

/** Byte size of `type` from offset 0 through the end of `last_field` (frozen across 1.x trailing-field additions). */
#define LNV_SIZE_THROUGH(type, last_field) \
    (offsetof(type, last_field) + sizeof(((const type *)0)->last_field))

/** True if a descriptor that starts with `uint32_t size` contains `field`. */
#define LNV_DESC_HAS(desc, type, field) \
    ((desc)->size >= LNV_SIZE_THROUGH(type, field))

LNV_EXTERN_C_END

#endif /* LUNIVECT_CORE_BASE_H */
