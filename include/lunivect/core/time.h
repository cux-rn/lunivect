/*
 * Lunivect Core - monotonic time and clock-domain mapping.
 * SPDX-License-Identifier: MIT
 *
 * See docs/multimedia/01-time-and-clocks.md. H = host monotonic clock in nanoseconds.
 * @stability stable
 */
#ifndef LUNIVECT_CORE_TIME_H
#define LUNIVECT_CORE_TIME_H

#include "lunivect/core/base.h"

LNV_EXTERN_C_BEGIN

/** Host monotonic clock in nanoseconds (QPC / CLOCK_MONOTONIC). @thread any-thread @ownership None. @return Monotonic timestamp in nanoseconds. */
LNV_API int64_t lnv_time_now_ns(void);
/** Sleep at least `ns` nanoseconds (granularity is OS-dependent, often ~1 ms). @thread any-thread @ownership None. @return None. */
LNV_API void lnv_sleep_ns(int64_t ns);

#define LNV_NS_PER_MS 1000000ll
#define LNV_NS_PER_SEC 1000000000ll

/* ---- Clock map -------------------------------------------------------------------
 * Linear mapping between H and another clock X (e.g. audio frames):
 *     x(h) = anchor_x + (h - anchor_h) * rate
 * fed by (h, x) observations. The fit is a robust least-squares line over a time window.
 * Small corrections are slewed (continuous, rate-limited); large errors or explicit
 * resets jump and increment `generation` so consumers can reset their own state.
 */
#define LNV_CLOCK_MAP_MAX_SAMPLES 256

typedef struct LnvClockMap {
    /* current mapping (read these through the functions below) */
    int64_t anchor_h_ns;
    double anchor_x;
    double rate;              /* x units per ns currently applied (fitted rate + slew correction) */
    double fitted_rate;       /* last fitted rate (diagnostics) */
    uint32_t generation;
    double residual_ns;       /* RMS residual of the last fit, in ns */
    /* configuration (set by init; may be adjusted before the first observation) */
    double nominal_rate;
    int64_t window_ns;        /* observations older than this are dropped (default 2 s) */
    double jump_threshold_ns; /* corrections above this jump instead of slewing (default 2 ms) */
    int64_t slew_ns;          /* time over which a correction is absorbed (default 500 ms) */
    double max_rate_dev;      /* max relative deviation from the fitted rate while slewing (default 0.005) */
    double max_drift;         /* fitted rate is clamped to nominal * (1 +- max_drift) (default 0.001 = 1000 ppm) */
    uint32_t warmup_samples;  /* until this many observations, the mapping follows the fit directly
                                 without counting jumps (default 24) */
    /* observation ring */
    int64_t sample_h_[LNV_CLOCK_MAP_MAX_SAMPLES];
    double sample_x_[LNV_CLOCK_MAP_MAX_SAMPLES];
    uint32_t sample_head_;
    uint32_t sample_count_;
    uint32_t rejected_count_;
} LnvClockMap;

/** @param nominal_rate Expected x units per nanosecond (e.g. 48000.0 / 1e9 for audio frames). @thread owner-thread (unsynchronized) @ownership Initializes caller-owned `m`. @return None. */
LNV_API void lnv_clock_map_init(LnvClockMap *m, double nominal_rate);
/** Discontinuity (seek, device change): forget history, anchor at (h, x), generation + 1. @thread owner-thread (unsynchronized) @ownership Borrows `m`. @return None. */
LNV_API void lnv_clock_map_reset(LnvClockMap *m, int64_t h_ns, double x);
/** Add an observation. Observations must have non-decreasing h; others are rejected. @thread owner-thread (unsynchronized) @ownership Borrows `m`. @return None. */
LNV_API void lnv_clock_map_observe(LnvClockMap *m, int64_t h_ns, double x);
/** X at host time h. @thread owner-thread (unsynchronized) @ownership Borrows `m`. @return Mapped clock coordinate X. */
LNV_API double lnv_clock_map_from_h(const LnvClockMap *m, int64_t h_ns);
/** Host time at which X reaches x. @thread owner-thread (unsynchronized) @ownership Borrows `m`. @return Mapped host timestamp in nanoseconds. */
LNV_API int64_t lnv_clock_map_to_h(const LnvClockMap *m, double x);

LNV_EXTERN_C_END

#endif /* LUNIVECT_CORE_TIME_H */
