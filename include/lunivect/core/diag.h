/*
 * Lunivect Core - diagnostic counters.
 * SPDX-License-Identifier: MIT
 *
 * Named 64-bit counters per context (draw calls, glyph cache misses, decoded frames, ...).
 * Modules register their counters once; updating is one relaxed atomic operation and is safe
 * on real-time threads. Inspect and the benchmark tools read them with lnv_diag_snapshot.
 * @stability stable
 */
#ifndef LUNIVECT_CORE_DIAG_H
#define LUNIVECT_CORE_DIAG_H

#include "lunivect/core/context.h"

LNV_EXTERN_C_BEGIN

#define LNV_DIAG_MAX_COUNTERS 128u
#define LNV_DIAG_NAME_MAX 48u        /* bytes including the NUL terminator */

/** Counter id: index + 1. 0 is never a valid counter. */
typedef uint32_t LnvDiagCounter;

typedef uint32_t LnvDiagKind;
#define LNV_DIAG_CUMULATIVE 0u   /* only grows (lnv_diag_counter_add); readers compute rates from deltas */
#define LNV_DIAG_GAUGE 1u        /* current value (lnv_diag_counter_set), e.g. bytes in a cache */

/**
 * Register a counter, or return the existing one with the same name.
 * @param name "<module>.<what>", e.g. "gpu.draw_calls"; 1..LNV_DIAG_NAME_MAX-1 bytes of printable ASCII.
 * @ownership Borrows `ctx` and `name`; writes `*out_counter`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_ALREADY_EXISTS (same name, different kind),
 *         LNV_ERR_LIMIT_EXCEEDED (LNV_DIAG_MAX_COUNTERS reached).
 * @thread any-thread
 */
LNV_API LnvResult lnv_diag_counter_register(LnvContext *ctx, const char *name, LnvDiagKind kind,
                                            LnvDiagCounter *out_counter);

/** Add to a counter. Invalid ids are ignored (asserted in debug builds). @thread any-thread [realtime-safe] @ownership Borrows `ctx`. @return None. */
LNV_API void lnv_diag_counter_add(LnvContext *ctx, LnvDiagCounter counter, uint64_t amount);
/** Set a gauge. @thread any-thread [realtime-safe] @ownership Borrows `ctx`. @return None. */
LNV_API void lnv_diag_counter_set(LnvContext *ctx, LnvDiagCounter counter, uint64_t value);
/** Current value; 0 for invalid ids. @thread any-thread [realtime-safe] @ownership Borrows `ctx`. @return Counter value or 0. */
LNV_API uint64_t lnv_diag_counter_get(const LnvContext *ctx, LnvDiagCounter counter);

typedef struct LnvDiagSample {
    const char *name;     /* valid for the lifetime of the context */
    LnvDiagCounter counter;
    LnvDiagKind kind;
    uint64_t value;
} LnvDiagSample;

/**
 * Copy up to `capacity` counters (in registration order) into `out`.
 * Values are read one by one, not as an atomic snapshot of all counters.
 * @ownership Borrows `ctx`; writes caller-owned `out`.
 * @return Number of registered counters (may exceed `capacity`).
 * @thread any-thread
 */
LNV_API size_t lnv_diag_snapshot(const LnvContext *ctx, LnvDiagSample *out, size_t capacity);

LNV_EXTERN_C_END

#endif /* LUNIVECT_CORE_DIAG_H */
