/*
 * What a program measures that is started once on a phone or a tablet, as one line (T7-IOS-01).
 * SPDX-License-Identifier: MIT
 */
#ifndef LUNIVECT_BENCH_ARGUMENTS_H
#define LUNIVECT_BENCH_ARGUMENTS_H

#include "lunivect/core/base.h"

LNV_EXTERN_C_BEGIN

typedef struct BsWhat {
    char scene[32];
    double seconds;
    uint32_t heat_s;
    bool effects;
} BsWhat;

/*
 * --scene NAME|all|none   which scenes of frame_scenes.h; all if it is not said
 * --seconds N             for each of them, 0.5 to 20; 8
 * --heat N                one scene for so long, up to 600, and a line every 10 seconds
 * --effects               blur, shadows, glass and bloom after them, into a texture of 1920x1080
 * LNV_ERR_INVALID_ARGUMENT: something else.
 */
LnvResult bs_read(const char *arguments, BsWhat *out);

LNV_EXTERN_C_END

#endif /* LUNIVECT_BENCH_ARGUMENTS_H */
