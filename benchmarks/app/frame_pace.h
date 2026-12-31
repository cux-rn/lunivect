/*
 * How many refreshes of a display got no new picture. Apart from frame_window.c, so that a test needs no window.
 * SPDX-License-Identifier: MIT
 */
#ifndef LNV_BENCH_FRAME_PACE_H
#define LNV_BENCH_FRAME_PACE_H

#include "lunivect/core.h"

LNV_EXTERN_C_BEGIN

/* `at`: when each of the `n` pictures came, in ns. `refresh_ms`: what the display needs for one; 0: not known, and nothing is missed. */
uint32_t bench_missed(const int64_t *at, uint32_t n, double refresh_ms);

LNV_EXTERN_C_END

#endif
