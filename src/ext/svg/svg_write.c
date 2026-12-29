/*
 * Lunivect Ext::Svg - the operations become the data of a drawing (LNVD, src/render2d/drawing_internal.h). Only what an operation
 * uses is written, and what several use, once.
 * SPDX-License-Identifier: MIT
 */
#include "svg_internal.h"

#include <string.h>

typedef struct SvgOut_ {
    SvgDoc *d;
    LnvVec commands, points, verbs, stops, dashes;   /* uint32_t, LnvVec2, LnvPathVerb, LnvGradientStop, float */
    LnvHashMapU64 runs;                /* of stops: what they are -> where */
    uint32_t xf;                       /* that is open; 0: none */
    uint32_t walk;                     /* points and verbs of all commands */
    uint32_t needs;
    bool current;
} SvgOut_;

static uint32_t so_float_(float f)
{
    uint32_t bits;
    if (f == 0.0f) f = 0.0f;           /* no -0: the same picture is the same bytes */
    memcpy(&bits, &f, sizeof(bits));
    return bits;
}

static void so_word_(SvgOut_ *o, uint32_t v)
{
    uint32_t *w = (uint32_t *)lnv_svg_add_(o->d, &o->commands, 1u);
    if (w != NULL) *w = v;
}

static void so_floats_(SvgOut_ *o, const float *v, uint32_t n)
{
    uint32_t i;
    for (i = 0u; i < n; ++i) so_word_(o, so_float_(v[i]));
}

static void so_rect_(SvgOut_ *o, SvgBox b)
{
    const bool some = b.x0 < b.x1 && b.y0 < b.y1;
    so_word_(o, so_float_(some ? b.x0 : 0.0f));
    so_word_(o, so_float_(some ? b.y0 : 0.0f));
    so_word_(o, so_float_(some ? b.x1 - b.x0 : 0.0f));
    so_word_(o, so_float_(some ? b.y1 - b.y0 : 0.0f));
}

static uint8_t so_byte_(float alpha)
{
    return (uint8_t)(alpha * 255.0f + 0.5f);
}

static void so_path_(SvgOut_ *o, uint32_t index)
{
    SvgDoc *d = o->d;
    SvgPath *p = LNV_VEC_AT(&d->paths, SvgPath, index);
    if (p->out_verb == 0u) {
        void *verbs, *points;
        p->out_verb = (uint32_t)o->verbs.count + 1u;
        p->out_point = (uint32_t)o->points.count + 1u;
        verbs = lnv_svg_add_(d, &o->verbs, p->verbs);
        points = lnv_svg_add_(d, &o->points, p->points);
        if (verbs == NULL || points == NULL) return;
        memcpy(verbs, (const LnvPathVerb *)d->verbs.data + p->verb, p->verbs);
        memcpy(points, (const LnvVec2 *)d->points.data + p->point, p->points * sizeof(LnvVec2));
    }
    o->walk += p->verbs + p->points;
    if (o->walk > LNV_LNVD_MAX_WALK) (void)lnv_svg_fail_(d, LNV_ERR_LIMIT_EXCEEDED, "with every <use> there are too many points to draw", SVG_NONE);
    so_word_(o, p->out_verb - 1u);
    so_word_(o, p->verbs);
    so_word_(o, p->out_point - 1u);
    so_word_(o, p->points);
}

/* The stops of `g` with `alpha`: where they are, and which of them are in the color of the application. */
static uint32_t so_stops_(SvgOut_ *o, const SvgGradient *g, float alpha, uint32_t *bits)
{
    SvgDoc *d = o->d;
    LnvGradientStop s[LNV_CANVAS_MAX_GRADIENT_STOPS];
    const size_t bytes = g->stops * sizeof(s[0]);
    uint64_t key, at = 0u;
    void *out;
    uint32_t i;
    *bits = 0u;
    memset(s, 0, sizeof(s));
    for (i = 0u; i < g->stops; ++i) {
        const SvgStop *in = LNV_VEC_AT(&d->stops, SvgStop, g->stop + i);
        s[i].offset = in->offset;
        s[i].color.r = in->rgb[0];
        s[i].color.g = in->rgb[1];
        s[i].color.b = in->rgb[2];
        s[i].color.a = so_byte_(in->alpha * alpha);
        if (in->current) *bits |= 1u << i;
    }
    key = lnv_hash_bytes(s, bytes, g->stops);
    if (lnv_hashmap_u64_get(&o->runs, key, &at) && at + g->stops <= o->stops.count && memcmp((const LnvGradientStop *)o->stops.data + at, s, bytes) == 0) return (uint32_t)at;
    at = o->stops.count;
    out = lnv_svg_add_(d, &o->stops, g->stops);
    if (out == NULL) return 0u;
    memcpy(out, s, bytes);
    if (lnv_hashmap_u64_set(&o->runs, key, at) != LNV_OK) (void)lnv_svg_fail_(d, LNV_ERR_OUT_OF_MEMORY, "there is no memory left", SVG_NONE);
    return (uint32_t)at;
}

/* `part`: what a stretched radial gradient needs */
static void so_paint_(SvgOut_ *o, const SvgOp *op, uint32_t part)
{
    so_word_(o, op->paint);
    if (op->paint == LNV_LNVD_PAINT_CURRENT) {
        so_word_(o, so_byte_(op->alpha));
        o->current = true;
    } else if (op->paint == LNV_LNVD_PAINT_COLOR) {
        so_word_(o, (uint32_t)op->rgb[0] | (uint32_t)op->rgb[1] << 8 | (uint32_t)op->rgb[2] << 16 | (uint32_t)so_byte_(op->alpha) << 24);
    } else {
        const SvgGradient g = *LNV_VEC_AT(&o->d->gradients, SvgGradient, op->gradient);
        uint32_t bits;
        const uint32_t first = so_stops_(o, &g, op->alpha, &bits);
        so_word_(o, first);
        so_word_(o, g.stops | g.spread << 8);
        so_word_(o, bits);
        so_floats_(o, g.v, op->paint == LNV_LNVD_PAINT_LINEAR ? 4u : 9u);
        if (bits != 0u) o->current = true;
        if (op->paint == LNV_LNVD_PAINT_RADIAL && (g.v[3] != 1.0f || g.v[4] != 0.0f || g.v[5] != 0.0f || g.v[6] != 1.0f || g.v[7] != 0.0f || g.v[8] != 0.0f)) {
            o->needs |= part;
        }
    }
}

static void so_stroke_(SvgOut_ *o, uint32_t index)
{
    SvgDoc *d = o->d;
    SvgStroke *s = LNV_VEC_AT(&d->strokes, SvgStroke, index);
    so_word_(o, so_float_(s->width));
    so_word_(o, (uint32_t)s->cap | (uint32_t)s->join << 8);
    so_word_(o, so_float_(s->miter));
    if (s->dashes == 0u) return;
    if (s->out_dash == 0u) {
        float *out;
        s->out_dash = (uint32_t)o->dashes.count + 1u;
        out = (float *)lnv_svg_add_(d, &o->dashes, s->dashes);
        if (out == NULL) return;
        memcpy(out, (const float *)d->dashes.data + s->dash, s->dashes * sizeof(float));
    }
    so_word_(o, s->out_dash - 1u);
    so_word_(o, s->dashes);
    so_word_(o, so_float_(s->offset));
    o->needs |= LNV_LNVD_NEEDS_STROKES;
}

/* The transform for what comes next. */
static void so_place_(SvgOut_ *o, uint32_t xf)
{
    uint32_t i;
    if (xf == o->xf) return;
    if (o->xf != 0u) so_word_(o, LNV_LNVD_POP | 1u << 8);
    o->xf = xf;
    if (xf == 0u) return;
    so_word_(o, LNV_LNVD_TRANSFORM | 7u << 8);
    for (i = 0u; i < 6u; ++i) so_word_(o, so_float_((float)LNV_VEC_AT(&o->d->xfs, SvgXf, xf)->m[i]));
}

static void so_command_(SvgOut_ *o, const SvgOp *op)
{
    const bool paints = op->op >= LNV_LNVD_FILL_PATH;
    float v[8];
    if (paints && (op->box.x0 >= op->box.x1 || so_byte_(op->alpha) == 0u)) return;     /* nobody sees it */
    so_place_(o, paints ? op->xf : 0u);
    {
        const size_t first = o->commands.count;
        so_word_(o, op->op);
        switch (op->op) {
        case LNV_LNVD_CLIP_RECT:
            so_floats_(o, op->v, 4u);
            break;
        case LNV_LNVD_CLIP_PATH:
        case LNV_LNVD_FILL_PATH:
            so_path_(o, op->path);
            so_word_(o, op->rule);
            break;
        case LNV_LNVD_LAYER:
            so_rect_(o, op->box);
            so_word_(o, so_float_(op->alpha));
            break;
        case LNV_LNVD_MASKED:
            so_rect_(o, op->box);
            break;
        case LNV_LNVD_MASK:
            so_word_(o, op->rule);
            o->needs |= LNV_LNVD_NEEDS_MASKS;
            break;
        case LNV_LNVD_STROKE_PATH:
        case LNV_LNVD_STROKE_DASHED:
            so_path_(o, op->path);
            so_stroke_(o, op->stroke);
            break;
        case LNV_LNVD_FILL_RECT:
            memcpy(v, op->v, 4u * sizeof(float));
            v[4] = v[5] = v[6] = v[7] = op->v[4];
            so_floats_(o, v, 8u);
            break;
        case LNV_LNVD_FILL_ELLIPSE:
            so_floats_(o, op->v, 4u);
            break;
        default:
            break;
        }
        if (paints) so_paint_(o, op, op->op == LNV_LNVD_STROKE_PATH || op->op == LNV_LNVD_STROKE_DASHED ? LNV_LNVD_NEEDS_STROKES : LNV_LNVD_NEEDS_FILLS);
        if (o->d->result == LNV_OK) *LNV_VEC_AT(&o->commands, uint32_t, first) = op->op | (uint32_t)(o->commands.count - first) << 8;
    }
}

/* The header, points, stops, dashes, commands, verbs: the order that leaves nothing between them. */
static uint8_t *so_join_(SvgOut_ *o, size_t *out_size)
{
    SvgDoc *d = o->d;
    const LnvVec *const parts[5] = {&o->points, &o->stops, &o->dashes, &o->commands, &o->verbs};
    uint32_t head[LNV_LNVD_HEADER_SIZE / 4u];
    size_t size = LNV_LNVD_HEADER_SIZE, at = LNV_LNVD_HEADER_SIZE;
    uint8_t *data;
    uint32_t i;
    for (i = 0u; i < 5u; ++i) size += parts[i]->count * parts[i]->elem_size;
    size = (size + 3u) & ~(size_t)3u;
    if (size > LNV_LNVD_MAX_SIZE) {
        (void)lnv_svg_fail_(d, LNV_ERR_LIMIT_EXCEEDED, "the drawing gets too large", SVG_NONE);
        return NULL;
    }
    data = (uint8_t *)lnv_alloc(d->alloc, size, 4u);
    if (data == NULL) {
        (void)lnv_svg_fail_(d, LNV_ERR_OUT_OF_MEMORY, "there is no memory left", SVG_NONE);
        return NULL;
    }
    memset(head, 0, sizeof(head));
    head[0] = LNV_LNVD_MAGIC;
    head[LNV_LNVD_AT_VERSION / 4u] = LNV_LNVD_VERSION | o->needs << 16;
    head[LNV_LNVD_AT_SIZE / 4u] = (uint32_t)size;
    head[LNV_LNVD_AT_WIDTH / 4u] = so_float_(d->width);
    head[LNV_LNVD_AT_HEIGHT / 4u] = so_float_(d->height);
    head[LNV_LNVD_AT_FLAGS / 4u] = o->current ? 1u : 0u;
    head[LNV_LNVD_AT_COUNTS / 4u] = (uint32_t)o->commands.count;
    head[LNV_LNVD_AT_COUNTS / 4u + 1u] = (uint32_t)o->points.count;
    head[LNV_LNVD_AT_COUNTS / 4u + 2u] = (uint32_t)o->verbs.count;
    head[LNV_LNVD_AT_COUNTS / 4u + 3u] = (uint32_t)o->stops.count;
    head[LNV_LNVD_AT_COUNTS / 4u + 4u] = (uint32_t)o->dashes.count;
    memcpy(data, head, sizeof(head));
    for (i = 0u; i < 5u; ++i) {
        const size_t bytes = parts[i]->count * parts[i]->elem_size;
        if (bytes != 0u) memcpy(data + at, parts[i]->data, bytes);
        at += bytes;
    }
    memset(data + at, 0, size - at);
    *out_size = size;
    return data;
}

void lnv_svg_write_(SvgDoc *d, uint8_t **out_data, size_t *out_size)
{
    SvgOut_ o;
    size_t i;
    memset(&o, 0, sizeof(o));
    o.d = d;
    lnv_vec_init(&o.commands, d->alloc, sizeof(uint32_t), LNV_ALIGNOF(uint32_t));
    lnv_vec_init(&o.points, d->alloc, sizeof(LnvVec2), LNV_ALIGNOF(LnvVec2));
    lnv_vec_init(&o.verbs, d->alloc, sizeof(LnvPathVerb), LNV_ALIGNOF(LnvPathVerb));
    lnv_vec_init(&o.stops, d->alloc, sizeof(LnvGradientStop), LNV_ALIGNOF(LnvGradientStop));
    lnv_vec_init(&o.dashes, d->alloc, sizeof(float), LNV_ALIGNOF(float));
    lnv_hashmap_u64_init(&o.runs, d->alloc);
    for (i = 0u; i < d->ops.count && d->result == LNV_OK; ++i) {
        const SvgOp op = *LNV_VEC_AT(&d->ops, SvgOp, i);
        if (op.op != 0u) so_command_(&o, &op);
    }
    so_place_(&o, 0u);
    if (d->result == LNV_OK) *out_data = so_join_(&o, out_size);
    lnv_hashmap_u64_destroy(&o.runs);
    lnv_vec_destroy(&o.commands);
    lnv_vec_destroy(&o.points);
    lnv_vec_destroy(&o.verbs);
    lnv_vec_destroy(&o.stops);
    lnv_vec_destroy(&o.dashes);
}
