/*
 * Fuzz target: a drawing (LNVD) from any bytes, and playing it (T6-PAR-11, RFC-0056 §2.3).
 * SPDX-License-Identifier: MIT
 *
 * lnv_drawing_create has to find everything that is wrong, because playing looks at nothing again. Here the real code of both is
 * compiled together with a canvas that draws nothing, but reads all that it is given. The input is the data; where its header does
 * not fit to the rest, it is tried again with one that does.
 * Invariants checked (abort on violation): the output is NULL exactly after an error; all pointers and counts that the canvas gets
 * can be read, all numbers are finite, stops and dashes are in order; the stack is even in the end and as deep as was announced.
 */
#include "../../src/render2d/drawing.c"
#include "../../src/render2d/drawing_fills.c"
#include "../../src/render2d/drawing_masks.c"
#include "../../src/render2d/drawing_strokes.c"

#include <stdlib.h>

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

#define FZ_REQUIRE(cond) do { if (!(cond)) abort(); } while (0)

static uint32_t g_deepest, g_most_layers;
static uint64_t g_walk;
static volatile float g_sink;     /* so that all of it is really read */

/* ---- The canvas: whatever the real one refuses is refused here too (r2d_validate_* in canvas.c, lnv_r2d_check_* in fx.c, stroke.c).
 * How far away something is in pixels is not looked at: that depends on how large it is drawn. ---- */

static void fz_number_(float v)
{
    FZ_REQUIRE(isfinite(v));
    g_sink = g_sink + v * 1e-20f;
}
static void fz_rect_(LnvRect r)
{
    fz_number_(r.x);
    fz_number_(r.y);
    FZ_REQUIRE(r.w >= 0.0f && r.h >= 0.0f);
    fz_number_(r.w);
    fz_number_(r.h);
}
static void fz_matrix_(const LnvMat3 *m)
{
    int i;
    for (i = 0; i < 9; ++i) fz_number_(m->m[i]);
}
static void fz_path_(const LnvPathData *p)
{
    uint32_t i;
    FZ_REQUIRE(p->verb_count > 0u && p->point_count <= LNV_CANVAS_MAX_PATH_POINTS && p->verb_count <= LNV_CANVAS_MAX_PATH_POINTS * 2u);
    FZ_REQUIRE(lnv_path_validate(p) == LNV_OK && p->verbs[0] == LNV_PATH_MOVE_TO);
    for (i = 0u; i < p->point_count; ++i) {
        fz_number_(p->points[i].x);
        fz_number_(p->points[i].y);
    }
    g_walk += (uint64_t)p->point_count + p->verb_count;
}
static void fz_paint_(const LnvPaint *p)
{
    uint32_t i;
    float last = 0.0f;
    FZ_REQUIRE(p->kind <= LNV_PAINT_RADIAL_GRADIENT);
    if (p->kind == LNV_PAINT_SOLID) return;
    FZ_REQUIRE(p->stops != NULL && p->stop_count >= 2u && p->stop_count <= LNV_CANVAS_MAX_GRADIENT_STOPS && p->spread <= LNV_GRADIENT_REFLECT);
    if (p->kind == LNV_PAINT_RADIAL_GRADIENT) FZ_REQUIRE(p->radius > 0.0f);
    fz_number_(p->p0.x + p->p0.y + p->p1.x + p->p1.y + p->radius);
    for (i = 0u; i < p->stop_count; ++i) {
        FZ_REQUIRE(p->stops[i].offset >= last && p->stops[i].offset <= 1.0f);
        last = p->stops[i].offset;
    }
}
static void fz_line_(const LnvStroke *s)
{
    FZ_REQUIRE(s->width > 0.0f && s->align <= LNV_STROKE_OUTSIDE && s->cap <= LNV_STROKE_CAP_SQUARE && s->join <= LNV_STROKE_JOIN_BEVEL &&
               s->miter_limit >= 0.0f);
    fz_number_(s->width + s->miter_limit);
}

static void fz_push_(LnvCanvas *c, bool layer)
{
    c->stack[c->stack_depth].kind = layer ? 1 : 0;
    c->stack_depth++;
    if (layer) c->layer_depth++;
    FZ_REQUIRE(c->stack_depth <= LNV_CANVAS_MAX_STACK_DEPTH && c->layer_depth <= LNV_CANVAS_MAX_LAYER_DEPTH);
    if (c->stack_depth > g_deepest) g_deepest = c->stack_depth;
    if (c->layer_depth > g_most_layers) g_most_layers = c->layer_depth;
}
static void fz_layer_(LnvCanvas *c, const LnvCanvasLayer *l)
{
    FZ_REQUIRE(LNV_DESC_HAS(l, LnvCanvasLayer, filter_count) && (l->filter_count == 0u || l->filters != NULL));
    fz_rect_(l->bounds);
    FZ_REQUIRE(l->opacity >= 0.0f && l->opacity <= 1.0f);
    fz_push_(c, true);
}

bool lnv_r2d_canvas_usable_(LnvCanvas *c) { return c != NULL; }
void lnv_r2d_canvas_fail_(LnvCanvas *c, LnvResult err, const char *fmt, ...)
{
    LNV_UNUSED(fmt);
    if (c->first_error == LNV_OK) c->first_error = err;
}
LnvMat3 lnv_r2d_canvas_phys_transform_(const LnvCanvas *c) { return c->transform; }
void *lnv_r2d_alloc_zero_(const LnvAllocator *alloc, size_t size, size_t align)
{
    void *p = lnv_alloc(alloc, size, align);
    if (p != NULL) memset(p, 0, size);
    return p;
}
LnvFilterOp lnv_effect_luminance_to_alpha(void) { return lnv_filter_blur(0.0f); }

void lnv_canvas_push_snapping(LnvCanvas *c, bool enabled)
{
    FZ_REQUIRE(!enabled);
    fz_push_(c, false);
}
void lnv_canvas_push_transform(LnvCanvas *c, const LnvMat3 *m)
{
    fz_matrix_(m);
    fz_push_(c, false);
}
void lnv_canvas_push_clip_rect(LnvCanvas *c, LnvRect r)
{
    fz_rect_(r);
    fz_push_(c, false);
}
void lnv_canvas_push_clip_path(LnvCanvas *c, const LnvPathData *path, LnvFillRule rule)
{
    fz_path_(path);
    FZ_REQUIRE(rule <= LNV_FILL_EVEN_ODD);
    fz_push_(c, true);
}
void lnv_canvas_push_layer(LnvCanvas *c, const LnvCanvasLayer *l)
{
    FZ_REQUIRE(l->blend == LNV_CANVAS_BLEND_NORMAL);
    fz_layer_(c, l);
}
void lnv_canvas_push_blend_layer(LnvCanvas *c, const LnvCanvasLayer *l)
{
    FZ_REQUIRE(l->blend == LNV_CANVAS_BLEND_DST_IN && l->filter_count <= 1u && c->stack_depth > 0u && c->stack[c->stack_depth - 1u].kind == 1);
    fz_layer_(c, l);
}
void lnv_canvas_pop(LnvCanvas *c)
{
    FZ_REQUIRE(c->stack_depth > 0u);
    if (c->stack[--c->stack_depth].kind == 1) c->layer_depth--;
}
void lnv_canvas_fill_path(LnvCanvas *c, const LnvPathData *path, LnvFillRule rule, const LnvPaint *paint)
{
    LNV_UNUSED(c);
    FZ_REQUIRE(rule <= LNV_FILL_EVEN_ODD);
    fz_path_(path);
    fz_paint_(paint);
}
void lnv_canvas_stroke_path(LnvCanvas *c, const LnvPathData *path, const LnvStroke *stroke, const LnvPaint *paint)
{
    LNV_UNUSED(c);
    fz_path_(path);
    fz_line_(stroke);
    fz_paint_(paint);
}
void lnv_canvas_fill_rounded_rect(LnvCanvas *c, LnvRect r, LnvCornerRadii radii, const LnvPaint *paint)
{
    LNV_UNUSED(c);
    fz_rect_(r);
    FZ_REQUIRE(radii.top_left >= 0.0f && radii.top_right >= 0.0f && radii.bottom_right >= 0.0f && radii.bottom_left >= 0.0f);
    fz_number_(radii.top_left + radii.top_right + radii.bottom_right + radii.bottom_left);
    fz_paint_(paint);
}
void lnv_canvas_fill_ellipse(LnvCanvas *c, LnvRect r, const LnvPaint *paint)
{
    LNV_UNUSED(c);
    fz_rect_(r);
    fz_paint_(paint);
}
static void fz_shape_(const LnvCanvasShape *s, const LnvCanvasPaint *p)
{
    FZ_REQUIRE(LNV_DESC_HAS(s, LnvCanvasShape, fill_rule) && LNV_DESC_HAS(p, LnvCanvasPaint, sampling) && (p->flags & ~LNV_CANVAS_PAINT_NO_DITHER) == 0u);
    FZ_REQUIRE(s->kind == LNV_CANVAS_SHAPE_PATH || s->kind == LNV_CANVAS_SHAPE_ROUNDED_RECT || s->kind == LNV_CANVAS_SHAPE_ELLIPSE);
    if (s->kind == LNV_CANVAS_SHAPE_PATH) {
        FZ_REQUIRE(s->fill_rule <= LNV_FILL_EVEN_ODD);
        fz_path_(s->path);
    } else {
        fz_rect_(s->rect);
        fz_number_(s->radii.top_left + s->radii.top_right + s->radii.bottom_right + s->radii.bottom_left);
    }
    fz_matrix_(&p->transform);
    fz_paint_(&p->paint);
}
void lnv_canvas_fill_shape(LnvCanvas *c, const LnvCanvasShape *s, const LnvCanvasPaint *p)
{
    LNV_UNUSED(c);
    fz_shape_(s, p);
}
void lnv_canvas_stroke_shape(LnvCanvas *c, const LnvCanvasShape *s, const LnvCanvasStroke *line, const LnvCanvasPaint *p)
{
    float sum = 0.0f;
    uint32_t i;
    LNV_UNUSED(c);
    fz_shape_(s, p);
    FZ_REQUIRE(LNV_DESC_HAS(line, LnvCanvasStroke, trim_offset) && (line->flags & ~LNV_CANVAS_STROKE_FIT_DASHES) == 0u);
    fz_line_(&line->stroke);
    FZ_REQUIRE(line->stroke.align == LNV_STROKE_CENTER || s->kind != LNV_CANVAS_SHAPE_PATH);
    fz_number_(line->dash_offset + line->trim_start + line->trim_end + line->trim_offset);
    FZ_REQUIRE(line->dash_count <= LNV_CANVAS_MAX_DASHES && (line->dash_count == 0u || line->dashes != NULL));
    for (i = 0u; i < line->dash_count; ++i) {
        FZ_REQUIRE(line->dashes[i] >= 0.0f);
        sum += line->dashes[i];
    }
    FZ_REQUIRE(line->dash_count == 0u || (sum > 0.0f && isfinite(sum)));
}

/* ---- The target ---- */

static LnvContext *g_ctx;
static LnvCanvas *g_canvas;
static LnvLogSink g_quiet;

static void fz_log_(void *user, const LnvLogRecord *rec)
{
    LNV_UNUSED(user);
    LNV_UNUSED(rec);
}

static LnvDrawing *fz_create_(const uint8_t *data, size_t size, bool borrow)
{
    const LnvDrawingPart *parts[3];
    LnvDrawingDesc desc = lnv_drawing_desc_default();
    LnvDrawing *drawing = NULL;
    LnvResult r;
    parts[0] = lnv_drawing_part_fills();
    parts[1] = lnv_drawing_part_strokes();
    parts[2] = lnv_drawing_part_masks();
    desc.data = data;
    desc.data_size = size;
    desc.borrow = borrow;
    desc.parts = parts;
    desc.part_count = 3u;
    r = lnv_drawing_create(g_ctx, &desc, &drawing);
    FZ_REQUIRE((r == LNV_OK) == (drawing != NULL));
    return drawing;
}

static void fz_play_(const LnvDrawing *drawing)
{
    const LnvDrawingData_ *d = (const LnvDrawingData_ *)drawing;
    LnvDrawingDrawDesc desc = lnv_drawing_draw_desc_default();
    int round;
    for (round = 0; round < 3; ++round) {
        LnvCanvas *c = g_canvas;
        memset(c, 0, sizeof(*c));
        c->opacity = 1.0f;
        c->snapping = round != 0;
        c->transform = lnv_mat3_scale(1.25f, 1.5f);
        if (round == 2) c->layer_depth = LNV_CANVAS_MAX_LAYER_DEPTH - d->layers;   /* just enough places left */
        desc.flags = round == 1 ? LNV_DRAWING_RECOLOR : 0u;
        g_deepest = g_most_layers = 0u;
        g_walk = 0u;
        lnv_canvas_draw_drawing(c, drawing, lnv_rect(3.4f, -7.25f, 100.0f, 50.0f), &desc);
        FZ_REQUIRE(c->first_error == LNV_OK && c->stack_depth == 0u && g_walk <= LNV_LNVD_MAX_WALK && g_deepest == d->depth + 2u);
        if (round != 2) FZ_REQUIRE(g_most_layers == d->layers);
    }
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    uint8_t *copy;
    LnvDrawing *drawing;
    uint32_t i;
    if (g_ctx == NULL) {
        LnvContextDesc cd = lnv_context_desc_default();
        g_quiet = lnv_log_sink_init();
        g_quiet.write = fz_log_;
        cd.log = &g_quiet;
        FZ_REQUIRE(lnv_context_create(&cd, &g_ctx) == LNV_OK);
        g_canvas = (LnvCanvas *)malloc(sizeof(LnvCanvas));
        FZ_REQUIRE(g_canvas != NULL);
    }
    if (size > 262144u) return 0;
    copy = (uint8_t *)malloc(size != 0u ? size : 1u);   /* aligned, and of exactly this size */
    FZ_REQUIRE(copy != NULL);
    if (size != 0u) memcpy(copy, data, size);
    drawing = fz_create_(copy, size, false);
    if (drawing != NULL) fz_play_(drawing);
    lnv_drawing_release(drawing);

    size &= ~(size_t)3u;
    if (drawing == NULL && size >= LNV_LNVD_HEADER_SIZE) {
        /* The header that these bytes should have: as many commands as there is room for */
        uint64_t rest = size - LNV_LNVD_HEADER_SIZE, used;
        uint32_t head[16];
        memcpy(head, copy, sizeof(head));
        for (i = 0u; i < 4u; ++i) head[7u + i] %= 64u;
        used = (uint64_t)head[7] * 8u + ((uint64_t)head[8] + 3u) / 4u * 4u + (uint64_t)head[9] * 8u + (uint64_t)head[10] * 4u;
        if (used <= rest) {
            head[0] = LNV_LNVD_MAGIC;
            head[2] = (uint32_t)size;
            head[6] = (uint32_t)((rest - used) / 4u);
            for (i = 11u; i < 16u; ++i) head[i] = 0u;
            for (i = 0u; i < 16u; ++i) {    /* what it needs */
                head[1] = LNV_LNVD_VERSION | (i & 7u) << 16;
                head[5] = i >> 3;
                memcpy(copy, head, sizeof(head));
                drawing = fz_create_(copy, size, true);
                if (drawing != NULL) fz_play_(drawing);
                lnv_drawing_release(drawing);
                if (drawing != NULL) break;
            }
        }
    }
    free(copy);
    return 0;
}
