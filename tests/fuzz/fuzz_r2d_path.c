/*
 * Fuzz target: Render2D 2D vector path validation, flattening, hole bridging, ear-clipping
 * triangulation, AA fringe generation, and stroke expansion (T2-R2D-02, RFC-0007 §7).
 * SPDX-License-Identifier: MIT
 */
#include "lunivect/core.h"
#include "render2d_internal.h"

#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

static uint32_t read_u32_le(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static float read_f32_le(const uint8_t *p)
{
    uint32_t u = read_u32_le(p);
    float f = 0.0f;
    memcpy(&f, &u, sizeof(f));
    return f;
}

static void verify_mesh_invariants(const LnvR2dTessMesh_ *m)
{
    uint32_t t;
    for (t = 0u; t < m->tri_count; ++t) {
        const LnvR2dTessVert_ *v0 = &m->verts[t * 3u + 0u];
        const LnvR2dTessVert_ *v1 = &m->verts[t * 3u + 1u];
        const LnvR2dTessVert_ *v2 = &m->verts[t * 3u + 2u];
        if (!isfinite(v0->px) || !isfinite(v0->py) || !isfinite(v0->dx) || !isfinite(v0->dy) ||
            !isfinite(v1->px) || !isfinite(v1->py) || !isfinite(v1->dx) || !isfinite(v1->dy) ||
            !isfinite(v2->px) || !isfinite(v2->py) || !isfinite(v2->dx) || !isfinite(v2->dy)) {
            abort();
        }
        /* Interior triangles (all vertices cov == 1) must never be flipped in y-down orientation. */
        if (v0->cov >= 1.0f && v1->cov >= 1.0f && v2->cov >= 1.0f) {
            double area = ((double)v1->px - (double)v0->px) * ((double)v2->py - (double)v0->py) -
                          ((double)v1->py - (double)v0->py) * ((double)v2->px - (double)v0->px);
            if (area < -1e-4) {
                abort();
            }
        }
    }
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    LnvArena arena;
    LnvPathVerb verbs[512];
    LnvVec2 pts[1024];
    uint32_t verb_count = 0u;
    uint32_t point_count = 0u;
    uint8_t flags;
    size_t pos;
    LnvPathData path;
    LnvMat3 mp;
    LnvStroke stroke;
    LnvR2dTessMesh_ m1, m2;

    if (size < 4u || size > 16384u) return 0;

    flags = data[0];
    pos = 1u;

    /* First exercise raw untrusted verb/point arrays on lnv_path_validate (may have invalid verbs/mismatched counts). */
    {
        uint32_t raw_vc = (uint32_t)data[1] % 64u;
        uint32_t raw_pc = (uint32_t)data[2] % 64u;
        uint32_t i;
        LnvPathData raw_path;
        for (i = 0u; i < raw_vc; ++i) {
            verbs[i] = data[(pos + i) % size];
        }
        for (i = 0u; i < raw_pc; ++i) {
            size_t o = (pos + raw_vc + (size_t)i * 8u) % size;
            if (o + 8u <= size) {
                pts[i].x = read_f32_le(data + o);
                pts[i].y = read_f32_le(data + o + 4u);
            } else {
                pts[i].x = (float)(int8_t)data[o];
                pts[i].y = (float)(int8_t)data[(o + 1u) % size];
            }
        }
        raw_path.verbs = verbs;
        raw_path.verb_count = raw_vc;
        raw_path.points = pts;
        raw_path.point_count = raw_pc;
        (void)lnv_path_validate(&raw_path);
    }

    /* Decode a structurally well-formed path from the input stream to reach deep tessellation paths. */
    pos = 4u;
    while (pos < size && verb_count < 256u && point_count + 3u <= 768u) {
        uint8_t v = data[pos++] % 5u;
        uint32_t need_pts = 0u;
        uint32_t k;
        if (v == LNV_PATH_MOVE_TO || v == LNV_PATH_LINE_TO) need_pts = 1u;
        else if (v == LNV_PATH_QUAD_TO) need_pts = 2u;
        else if (v == LNV_PATH_CUBIC_TO) need_pts = 3u;
        else need_pts = 0u;

        if ((flags & 1u) != 0u) {
            /* Raw IEEE-754 float coordinates (hits NaN, Inf, subnormals, huge values). */
            if (pos + (size_t)need_pts * 8u > size) break;
            for (k = 0u; k < need_pts; ++k) {
                pts[point_count].x = read_f32_le(data + pos);
                pts[point_count].y = read_f32_le(data + pos + 4u);
                pos += 8u;
                point_count++;
            }
        } else {
            /* Compact screen-range coordinates (hits dense self-intersections, holes, sharp joins). */
            if (pos + (size_t)need_pts * 2u > size) break;
            for (k = 0u; k < need_pts; ++k) {
                pts[point_count].x = (float)(int8_t)data[pos] * 2.0f;
                pts[point_count].y = (float)(int8_t)data[pos + 1u] * 2.0f;
                pos += 2u;
                point_count++;
            }
        }
        verbs[verb_count++] = v;
    }

    path.verbs = verbs;
    path.verb_count = verb_count;
    path.points = pts;
    path.point_count = point_count;

    if (lnv_path_validate(&path) != LNV_OK) return 0;

    /* Select transform (identity, scaled, rotated, or near-singular). */
    switch ((flags >> 1) & 3u) {
    case 0u: mp = lnv_mat3_identity(); break;
    case 1u: mp = lnv_mat3_scale(2.5f, 1.75f); break;
    case 2u: mp = lnv_mat3_mul(lnv_mat3_translate(128.0f, 128.0f), lnv_mat3_rotate(0.73f)); break;
    default: mp = lnv_mat3_scale(0.0f, 1.0f); break;
    }

    lnv_arena_init(&arena, lnv_default_allocator(), 65536u, 0u);

    /* Fill tessellation (both fill rules) + determinism check. */
    {
        LnvFillRule rule = (flags & 8u) != 0u ? LNV_FILL_EVEN_ODD : LNV_FILL_NONZERO;
        LnvResult r1 = lnv_r2d_path_tessellate_fill_(&arena, &path, rule, &mp, true, &m1);
        if (r1 == LNV_OK) {
            verify_mesh_invariants(&m1);
            /* Determinism: second tessellation of identical input must match bit-for-bit. */
            if (m1.tri_count > 0u && m1.tri_count <= 4096u) {
                LnvArena arena2;
                lnv_arena_init(&arena2, lnv_default_allocator(), 65536u, 0u);
                if (lnv_r2d_path_tessellate_fill_(&arena2, &path, rule, &mp, true, &m2) == LNV_OK) {
                    if (m1.tri_count != m2.tri_count ||
                        memcmp(m1.verts, m2.verts, (size_t)m1.tri_count * 3u * sizeof(LnvR2dTessVert_)) != 0) {
                        abort();
                    }
                }
                lnv_arena_destroy(&arena2);
            }
        }
        lnv_arena_reset(&arena);
        if (lnv_r2d_path_fill_here_(&arena, &path, rule, &mp, &m1) == LNV_OK) verify_mesh_invariants(&m1);   /* small ones by coverage */
    }

    lnv_arena_reset(&arena);

    /* Stroke tessellation across caps, joins and miter limits. */
    memset(&stroke, 0, sizeof(stroke));
    stroke.width = (float)((data[3] % 32u) + 1u) * 0.5f;
    stroke.cap = (LnvStrokeCap)((flags >> 4) % 3u);
    stroke.join = (LnvStrokeJoin)((flags >> 6) % 3u);
    stroke.miter_limit = (data[3] & 1u) ? 2.0f : 4.0f;
    if (lnv_r2d_path_tessellate_stroke_(&arena, &path, &stroke, &mp, true, &m1) == LNV_OK) {
        verify_mesh_invariants(&m1);
    }

    lnv_arena_destroy(&arena);
    return 0;
}
