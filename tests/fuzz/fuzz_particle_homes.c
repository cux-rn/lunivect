/*
 * Fuzz target: lnv_particle_homes_from_path scanline sampler (T6-FX-08, RFC-0051 §2 & §5).
 * SPDX-License-Identifier: MIT
 */
#include "lunivect/core.h"
#include "lunivect/render2d_particles.h"

#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

static float fuzz_ph_f32(const uint8_t *p)
{
    uint32_t u = (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
    float f = 0.0f;
    memcpy(&f, &u, sizeof(f));
    return f;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    LnvPathVerb verbs[256];
    LnvVec2 pts[768];
    LnvParticleHome out[512];
    uint32_t verb_count = 0u, point_count = 0u, count = 0u, max_out, i;
    LnvFillRule rule;
    float spacing;
    LnvPathData path;
    size_t pos;

    if (size < 6u || size > 16384u) return 0;

    rule = (data[0] & 1u) != 0u ? LNV_FILL_EVEN_ODD : LNV_FILL_NONZERO;
    max_out = (uint32_t)(data[1] & 127u) * 4u;
    if (max_out > 512u) max_out = 512u;
    spacing = fuzz_ph_f32(data + 2u);
    if (!isfinite(spacing) || spacing < 0.0f || spacing > 1000.0f) {
        /* Also test rejecting bad spacing, then fall back to a valid spacing to reach scanline code. */
        path.verbs = NULL;
        path.verb_count = 0u;
        path.points = NULL;
        path.point_count = 0u;
        (void)lnv_particle_homes_from_path(&path, rule, spacing, lnv_color8(255u, 255u, 255u, 255u), out, max_out, &count);
        spacing = 2.0f + (float)(data[0] & 31u);
    }

    pos = 6u;
    while (pos < size && verb_count < 256u && point_count + 3u <= 768u) {
        uint8_t tag = data[pos++] % 5u;
        if (verb_count == 0u) tag = 0u; /* start with MOVE_TO */
        if (tag == 0u) {
            if (pos + 2u > size) break;
            verbs[verb_count++] = LNV_PATH_MOVE_TO;
            pts[point_count].x = (float)(int8_t)data[pos++] * 2.0f;
            pts[point_count].y = (float)(int8_t)data[pos++] * 2.0f;
            point_count++;
        } else if (tag == 1u) {
            if (pos + 2u > size) break;
            verbs[verb_count++] = LNV_PATH_LINE_TO;
            pts[point_count].x = (float)(int8_t)data[pos++] * 2.0f;
            pts[point_count].y = (float)(int8_t)data[pos++] * 2.0f;
            point_count++;
        } else if (tag == 2u) {
            if (pos + 4u > size) break;
            verbs[verb_count++] = LNV_PATH_QUAD_TO;
            for (i = 0u; i < 2u; ++i) {
                pts[point_count].x = (float)(int8_t)data[pos++] * 2.0f;
                pts[point_count].y = (float)(int8_t)data[pos++] * 2.0f;
                point_count++;
            }
        } else if (tag == 3u) {
            if (pos + 6u > size) break;
            verbs[verb_count++] = LNV_PATH_CUBIC_TO;
            for (i = 0u; i < 3u; ++i) {
                pts[point_count].x = (float)(int8_t)data[pos++] * 2.0f;
                pts[point_count].y = (float)(int8_t)data[pos++] * 2.0f;
                point_count++;
            }
        } else {
            verbs[verb_count++] = LNV_PATH_CLOSE;
        }
    }

    path.verbs = verbs;
    path.verb_count = verb_count;
    path.points = pts;
    path.point_count = point_count;

    if (lnv_particle_homes_from_path(&path, rule, spacing, lnv_color8(200u, 100u, 50u, 255u), out, max_out, &count) == LNV_OK) {
        if (count > max_out) abort();
        for (i = 0u; i < count; ++i) {
            if (!isfinite(out[i].at.x) || !isfinite(out[i].at.y)) abort();
        }
    }
    return 0;
}
