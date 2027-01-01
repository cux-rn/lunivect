/*
 * Lunivect soak test - what its parts share (see soak_main.c).
 * SPDX-License-Identifier: MIT
 */
#ifndef LUNIVECT_SOAK_H
#define LUNIVECT_SOAK_H

#include "lunivect/core.h"

/* What is looked at after each round, when everything that the round has made is gone again. */
typedef enum SoakWhat {
    SOAK_HEAP_BYTES,        /* what Lunivect has allocated and not freed */
    SOAK_HEAP_BLOCKS,
    SOAK_PROCESS_BYTES,     /* memory that belongs to the process alone, with the C library's and the driver's */
    SOAK_GPU_BYTES,         /* as the system counts it; 0 where it does not */
    SOAK_HANDLES,           /* Windows: kernel, USER and GDI objects; elsewhere open files */
    SOAK_THREADS,
    SOAK_FRAME_US,          /* the median of the round: from the start of recording to the end of submitting */
    SOAK_FRAME_P99_US,      /* printed, not judged: one busy moment of the computer decides it */
    SOAK_WHAT_COUNT
} SoakWhat;

const char *soak_name(SoakWhat what);

/* The process as the system sees it: SOAK_PROCESS_BYTES to SOAK_THREADS of `out`. `adapter`: LnvGpuCaps::device_name. */
void soak_read_process(const char *adapter, bool software, double out[SOAK_WHAT_COUNT]);
/* Windows: a desktop of its own, which nobody sees, for all windows from now on. False: not here, or not allowed. */
bool soak_own_desktop(void);

typedef struct SoakTrend {
    double level;           /* the median of the rounds that count */
    double slope;           /* for each round */
    double growth;          /* over all rounds that count */
    double rising;          /* of all pairs of rounds, how many have the later one higher: 0.5 for noise, 1 for a leak */
    double limit;           /* of the growth */
    bool bad;
} SoakTrend;

/* The first rounds fill caches: they do not count. How many these are is seen from what Lunivect itself has allocated, which is known to the byte:
 * until it stays the same, but at least a quarter of the rounds and at most half of them, because a leak never stops. `bytes`, `blocks`: one
 * SOAK_HEAP_BYTES and SOAK_HEAP_BLOCKS for each round. */
uint32_t soak_rounds_left_out(const double *bytes, const double *blocks, uint32_t rounds);
/* `values`: one for each round; the first `skip` do not count. At least SOAK_MIN_ROUNDS have to. */
#define SOAK_MIN_ROUNDS 6u
SoakTrend soak_judge(SoakWhat what, const double *values, uint32_t rounds, uint32_t skip);

/* How many rounds come before the first one that loses the device. A device that is made anew gives back what the driver has kept for the old one,
 * and so hides that it grew: two thirds of the rounds leave it alone. `lost`, `others`: whether that load is there, and any other one. */
uint32_t soak_rounds_before_loss(uint32_t rounds, bool lost, bool others);
/* With fewer, the second part has so few that count that a memory which only jumps is called growing by chance. */
#define SOAK_ROUNDS_LEAST 36u

/* Whether soak_judge finds what it should and nothing else, with numbers made up for it. 0: yes. */
int soak_test_judge(void);

#endif /* LUNIVECT_SOAK_H */
