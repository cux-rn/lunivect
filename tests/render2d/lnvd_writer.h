/*
 * Lunivect tests - writes drawings (LNVD version 1, RFC-0056 §2.3) by hand: command after command, without looking at src, so that
 * a mistake in the format is one in two places.
 * SPDX-License-Identifier: MIT
 */
#ifndef LUNIVECT_TEST_LNVD_WRITER_H
#define LUNIVECT_TEST_LNVD_WRITER_H

#include "lunivect/core.h"
#include "lunivect/drawing.h"

#include <stdlib.h>
#include <string.h>

enum { DW_TRANSFORM = 1, DW_CLIP_RECT, DW_CLIP_PATH, DW_LAYER, DW_MASKED, DW_MASK, DW_POP, DW_FILL, DW_STROKE, DW_DASHED, DW_RECT, DW_ELLIPSE, DW_OPS };

#define DW_MAX 4096u

typedef struct DwPath {
    uint32_t w[4];             /* first verb, verbs, first point, points */
} DwPath;

typedef struct DwData {
    LnvVec2 points[DW_MAX];
    uint8_t verbs[DW_MAX];
    LnvGradientStop stops[64];
    float dashes[64];
    uint32_t commands[DW_MAX];
    uint32_t n_points, n_verbs, n_stops, n_dashes, n_words;
    uint32_t at[DW_OPS];       /* where the last command of each kind begins */
    uint32_t start;            /* of the command that is written */
    float w, h;
    uint32_t needs;
    bool current;
    uint8_t *bytes;            /* dw_finish */
    size_t size;
} DwData;

static inline void dw_init(DwData *d, float w, float h)
{
    memset(d, 0, sizeof(*d));
    d->w = w;
    d->h = h;
}

static inline void dw_free(DwData *d)
{
    free(d->bytes);
    d->bytes = NULL;
}

/* ---- Paths ---- */

static inline void dw_verb(DwData *d, DwPath *p, uint8_t verb, const float *xy, uint32_t count)
{
    uint32_t i;
    d->verbs[d->n_verbs++] = verb;
    p->w[1]++;
    for (i = 0u; i < count; ++i) {
        d->points[d->n_points].x = xy[i * 2u];
        d->points[d->n_points++].y = xy[i * 2u + 1u];
        p->w[3]++;
    }
}

/* What an LnvPathData has, as it is. */
static inline DwPath dw_path(DwData *d, const LnvPathData *path)
{
    DwPath p;
    uint32_t i;
    p.w[0] = d->n_verbs;
    p.w[1] = path->verb_count;
    p.w[2] = d->n_points;
    p.w[3] = path->point_count;
    for (i = 0u; i < path->verb_count; ++i) d->verbs[d->n_verbs++] = path->verbs[i];
    for (i = 0u; i < path->point_count; ++i) d->points[d->n_points++] = path->points[i];
    return p;
}

/* ---- Commands ---- */

static inline void dw_u(DwData *d, uint32_t v) { d->commands[d->n_words++] = v; }

static inline void dw_f(DwData *d, float v)
{
    uint32_t bits;
    memcpy(&bits, &v, sizeof(bits));
    dw_u(d, bits);
}

static inline void dw_rect(DwData *d, LnvRect r)
{
    dw_f(d, r.x);
    dw_f(d, r.y);
    dw_f(d, r.w);
    dw_f(d, r.h);
}

static inline void dw_op(DwData *d, uint32_t op)
{
    d->start = d->n_words;
    d->at[op] = d->n_words;
    dw_u(d, op);
}

static inline void dw_end(DwData *d) { d->commands[d->start] |= (d->n_words - d->start) << 8; }

static inline void dw_path_words(DwData *d, DwPath p)
{
    uint32_t i;
    for (i = 0u; i < 4u; ++i) dw_u(d, p.w[i]);
}

/* `current`: the bits of the stops that are currentColor, or 1 for a color that is. `m`: the transform of a radial gradient, or NULL */
/* `m` in a stroke needs another part than in a fill. */
static inline void dw_paint(DwData *d, const LnvPaint *paint, uint32_t current, const LnvMat3 *m)
{
    uint32_t i;
    if (current != 0u) d->current = true;
    if (paint->kind == LNV_PAINT_SOLID) {
        dw_u(d, current != 0u ? 1u : 0u);
        dw_u(d, current != 0u ? paint->color.a : (uint32_t)paint->color.r | (uint32_t)paint->color.g << 8 | (uint32_t)paint->color.b << 16 | (uint32_t)paint->color.a << 24);
        return;
    }
    dw_u(d, paint->kind == LNV_PAINT_LINEAR_GRADIENT ? 2u : 3u);
    dw_u(d, d->n_stops);
    dw_u(d, paint->stop_count | paint->spread << 8);
    dw_u(d, current);
    for (i = 0u; i < paint->stop_count; ++i) d->stops[d->n_stops++] = paint->stops[i];
    dw_f(d, paint->p0.x);
    dw_f(d, paint->p0.y);
    if (paint->kind == LNV_PAINT_LINEAR_GRADIENT) {
        dw_f(d, paint->p1.x);
        dw_f(d, paint->p1.y);
        return;
    }
    dw_f(d, paint->radius);
    dw_f(d, m != NULL ? m->m[0] : 1.0f);
    dw_f(d, m != NULL ? m->m[1] : 0.0f);
    dw_f(d, m != NULL ? m->m[3] : 0.0f);
    dw_f(d, m != NULL ? m->m[4] : 1.0f);
    dw_f(d, m != NULL ? m->m[6] : 0.0f);
    dw_f(d, m != NULL ? m->m[7] : 0.0f);
    if (m != NULL) d->needs |= (d->commands[d->start] & 0xFFu) == DW_STROKE || (d->commands[d->start] & 0xFFu) == DW_DASHED ? 4u : 1u;
}

static inline void dw_transform(DwData *d, LnvMat3 m)
{
    dw_op(d, DW_TRANSFORM);
    dw_f(d, m.m[0]);
    dw_f(d, m.m[1]);
    dw_f(d, m.m[3]);
    dw_f(d, m.m[4]);
    dw_f(d, m.m[6]);
    dw_f(d, m.m[7]);
    dw_end(d);
}

static inline void dw_clip_rect(DwData *d, LnvRect r)
{
    dw_op(d, DW_CLIP_RECT);
    dw_rect(d, r);
    dw_end(d);
}

static inline void dw_clip_path(DwData *d, DwPath p, LnvFillRule rule)
{
    dw_op(d, DW_CLIP_PATH);
    dw_path_words(d, p);
    dw_u(d, rule);
    dw_end(d);
}

static inline void dw_layer(DwData *d, LnvRect bounds, float opacity)
{
    dw_op(d, DW_LAYER);
    dw_rect(d, bounds);
    dw_f(d, opacity);
    dw_end(d);
}

static inline void dw_masked(DwData *d, LnvRect bounds)
{
    dw_op(d, DW_MASKED);
    dw_rect(d, bounds);
    dw_end(d);
    d->needs |= 2u;
}

static inline void dw_mask(DwData *d, bool by_brightness)
{
    dw_op(d, DW_MASK);
    dw_u(d, by_brightness ? 1u : 0u);
    dw_end(d);
}

static inline void dw_pop(DwData *d)
{
    dw_op(d, DW_POP);
    dw_end(d);
}

static inline void dw_fill(DwData *d, DwPath p, LnvFillRule rule, const LnvPaint *paint, uint32_t current, const LnvMat3 *m)
{
    dw_op(d, DW_FILL);
    dw_path_words(d, p);
    dw_u(d, rule);
    dw_paint(d, paint, current, m);
    dw_end(d);
}

/* `dashes` NULL: solid */
static inline void dw_stroke(DwData *d, DwPath p, const LnvStroke *s, const float *dashes, uint32_t count, float offset, const LnvPaint *paint,
                             uint32_t current, const LnvMat3 *m)
{
    uint32_t i;
    dw_op(d, dashes != NULL ? DW_DASHED : DW_STROKE);
    dw_path_words(d, p);
    dw_f(d, s->width);
    dw_u(d, s->cap | s->join << 8);
    dw_f(d, s->miter_limit);
    if (dashes != NULL) {
        dw_u(d, d->n_dashes);
        dw_u(d, count);
        dw_f(d, offset);
        for (i = 0u; i < count; ++i) d->dashes[d->n_dashes++] = dashes[i];
        d->needs |= 4u;
    }
    dw_paint(d, paint, current, m);
    dw_end(d);
}

static inline void dw_fill_rect(DwData *d, LnvRect r, LnvCornerRadii radii, const LnvPaint *paint, uint32_t current, const LnvMat3 *m)
{
    dw_op(d, DW_RECT);
    dw_rect(d, r);
    dw_f(d, radii.top_left);
    dw_f(d, radii.top_right);
    dw_f(d, radii.bottom_right);
    dw_f(d, radii.bottom_left);
    dw_paint(d, paint, current, m);
    dw_end(d);
}

static inline void dw_fill_ellipse(DwData *d, LnvRect r, const LnvPaint *paint, uint32_t current, const LnvMat3 *m)
{
    dw_op(d, DW_ELLIPSE);
    dw_rect(d, r);
    dw_paint(d, paint, current, m);
    dw_end(d);
}

/* ---- The bytes ---- */

static inline void dw_put(uint8_t **at, const void *src, size_t bytes)
{
    if (bytes != 0u) memcpy(*at, src, bytes);
    *at += bytes;
}

static inline void dw_finish(DwData *d)
{
    const size_t size = (64u + (size_t)d->n_points * 8u + (size_t)d->n_stops * 8u + (size_t)d->n_dashes * 4u + (size_t)d->n_words * 4u + d->n_verbs + 3u) & ~(size_t)3u;
    uint32_t head[16];
    uint8_t *at;
    memset(head, 0, sizeof(head));
    head[0] = 0x44564E4Cu;
    head[1] = 1u | d->needs << 16;
    head[2] = (uint32_t)size;
    memcpy(&head[3], &d->w, 4u);
    memcpy(&head[4], &d->h, 4u);
    head[5] = d->current ? 1u : 0u;
    head[6] = d->n_words;
    head[7] = d->n_points;
    head[8] = d->n_verbs;
    head[9] = d->n_stops;
    head[10] = d->n_dashes;
    free(d->bytes);
    d->bytes = at = (uint8_t *)calloc(1u, size);
    d->size = size;
    if (at == NULL) abort();
    dw_put(&at, head, sizeof(head));
    dw_put(&at, d->points, d->n_points * sizeof(LnvVec2));
    dw_put(&at, d->stops, d->n_stops * sizeof(LnvGradientStop));
    dw_put(&at, d->dashes, d->n_dashes * sizeof(float));
    dw_put(&at, d->commands, d->n_words * sizeof(uint32_t));
    dw_put(&at, d->verbs, d->n_verbs);
}

/* Where word `word` of command `op` is in the bytes. */
static inline size_t dw_byte_of(const DwData *d, uint32_t op, uint32_t word)
{
    return 64u + (size_t)d->n_points * 8u + (size_t)d->n_stops * 8u + (size_t)d->n_dashes * 4u + (d->at[op] + word) * 4u;
}

static inline LnvResult dw_create(LnvContext *ctx, const void *bytes, size_t size, bool borrow, LnvDrawing **out)
{
    const LnvDrawingPart *parts[3];
    LnvDrawingDesc desc = lnv_drawing_desc_default();
    parts[0] = lnv_drawing_part_fills();
    parts[1] = lnv_drawing_part_strokes();
    parts[2] = lnv_drawing_part_masks();
    desc.data = bytes;
    desc.data_size = size;
    desc.borrow = borrow;
    desc.parts = parts;
    desc.part_count = 3u;
    return lnv_drawing_create(ctx, &desc, out);
}

#endif /* LUNIVECT_TEST_LNVD_WRITER_H */
