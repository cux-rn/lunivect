/*
 * bench_render2d_filters.c as a part of another program (BENCH_FILTERS_LIBRARY), for systems whose programs have no command line.
 * SPDX-License-Identifier: MIT
 */
#ifndef LUNIVECT_BENCH_RENDER2D_FILTERS_H
#define LUNIVECT_BENCH_RENDER2D_FILTERS_H

#include "lunivect/config.h"

LNV_EXTERN_C_BEGIN

/* The program with these arguments, argv[0] is not looked at. Each line it has to say goes to `line`. It has a device of its own, and may
 * be called on any thread. Returns what the program would: 0 if all went well. */
int bench_render2d_filters(int argc, const char *const *argv, void (*line)(void *user, const char *text), void *user);

LNV_EXTERN_C_END

#endif /* LUNIVECT_BENCH_RENDER2D_FILTERS_H */
