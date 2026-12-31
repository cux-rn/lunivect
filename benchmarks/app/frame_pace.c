/*
 * See frame_pace.h.
 * SPDX-License-Identifier: MIT
 */
#include "frame_pace.h"

#include <math.h>

/* From the first picture to the last one, not from one to the next: a program that is 2 ms late every time would never be late by that. */
uint32_t bench_missed(const int64_t *at, uint32_t n, double refresh_ms)
{
    double refreshes;
    if (n < 2u || refresh_ms <= 0.0) return 0u;
    refreshes = floor((double)(at[n - 1u] - at[0]) * 1e-6 / refresh_ms + 0.5);
    return refreshes > (double)(n - 1u) ? (uint32_t)(refreshes - (double)(n - 1u)) : 0u;
}
