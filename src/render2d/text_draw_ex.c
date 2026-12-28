/*
 * Lunivect Render2D + Text - lnv_canvas_draw_text_layout_ex (RFC-0048 §2).
 * SPDX-License-Identifier: MIT
 *
 * Kept separate from glyph.c so plain Text callers never link this file or blend/stroke code.
 */
#include "render2d_internal.h"
#include "lunivect/render2d_text.h"

#include <math.h>
#include <string.h>

LNV_EXTERN_C_BEGIN
uint32_t lnv_text_layout_decoration_line_(const LnvTextLayout *layout, uint32_t index);
bool lnv_text_layout_decoration_has_color_(const LnvTextLayout *layout, uint32_t index);

typedef bool (*LnvTextPieceVisitor_)(void *user, const LnvGlyphPiece *piece);
uint32_t lnv_text_layout_visit_pieces_(const LnvTextLayout *layout, LnvTextPieceVisitor_ fn, void *user);

typedef void (*LnvTextGlyphSliceVisitor_)(void *user, uint32_t run_index, uint32_t glyph_start, uint32_t glyph_count);
void lnv_text_layout_piece_glyphs_(const LnvTextLayout *layout, const LnvGlyphPiece *piece,
                                   LnvTextGlyphSliceVisitor_ fn, void *user);
LNV_EXTERN_C_END

typedef struct R2dTexPiece_ {
    LnvGlyphPiece piece;
    LnvGlyphChange change;
    bool visible;
    bool identity_xform;
    bool identity_offset;
} R2dTexPiece_;

static LnvMat3 r2d_tex_piece_mat_(LnvVec2 origin, const LnvGlyphPiece *p, const LnvGlyphChange *ch)
{
    float cx = origin.x + p->box.x + 0.5f * p->box.w;
    float cy = origin.y + p->box.y + 0.5f * p->box.h;
    LnvMat3 m = lnv_mat3_translate(-cx, -cy);
    if (ch->scale.x != 1.0f || ch->scale.y != 1.0f) {
        m = lnv_mat3_mul(lnv_mat3_scale(ch->scale.x, ch->scale.y), m);
    }
    if (ch->rotation != 0.0f) {
        m = lnv_mat3_mul(lnv_mat3_rotate(ch->rotation), m);
    }
    return lnv_mat3_mul(lnv_mat3_translate(cx + ch->offset.x, cy + ch->offset.y), m);
}

static bool r2d_tex_push_piece_state_(LnvCanvas *c, LnvVec2 origin, const R2dTexPiece_ *tp,
                                      bool *out_xform, bool *out_op)
{
    *out_xform = false;
    *out_op = false;
    if (!tp->visible) return false;
    if (!tp->identity_xform) {
        LnvMat3 m = r2d_tex_piece_mat_(origin, &tp->piece, &tp->change);
        lnv_canvas_push_transform(c, &m);
        *out_xform = true;
    }
    if (tp->change.opacity < 1.0f) {
        lnv_canvas_push_opacity(c, tp->change.opacity);
        *out_op = true;
    }
    return c->error == LNV_OK;
}

static void r2d_tex_pop_piece_state_(LnvCanvas *c, bool pushed_xform, bool pushed_op)
{
    if (pushed_op) lnv_canvas_pop(c);
    if (pushed_xform) lnv_canvas_pop(c);
}

static void r2d_tex_warn_bitmap_outline_once_(LnvRender2D *r, const LnvFontFace *face)
{
    static LnvAtomicU32 g_warned = {0u};
    if (lnv_atomic_fetch_add_u32(&g_warned, 1u, LNV_ORDER_RELAXED) == 0u && r != NULL && r->ctx != NULL) {
        lnv_log_write(lnv_context_log_sink(r->ctx), LNV_LOG_WARN, "render2d", __FILE__, __LINE__,
                      "lnv_canvas_draw_text_layout_ex: skipping outline for bitmap-only font '%s'",
                      lnv_font_face_family(face));
    }
}

static void r2d_tex_stroke_glyph_slice_(LnvCanvas *c, LnvTextEngine *engine, const LnvGlyphRun *run,
                                        uint32_t g_start, uint32_t g_count, LnvVec2 origin,
                                        const LnvPaint *outline, float outline_width)
{
    LnvStroke stroke;
    uint32_t i;

    if (g_count == 0u || run->face == NULL || lnv_font_face_has_color(run->face)) return;

    stroke.width = 2.0f * outline_width;
    stroke.align = LNV_STROKE_CENTER;
    stroke.cap = LNV_STROKE_CAP_ROUND;
    stroke.join = LNV_STROKE_JOIN_ROUND;
    stroke.miter_limit = 2.0f;

    for (i = 0u; i < g_count; ++i) {
        uint32_t gi = g_start + i;
        LnvPathData path;
        LnvResult res;
        LnvVec2 pos = run->positions[gi];
        LnvMat3 m;
        LnvPaint local_paint;

        if (!isfinite(pos.x) || !isfinite(pos.y)) {
            lnv_r2d_canvas_fail_(c, LNV_ERR_INVALID_ARGUMENT,
                                 "lnv_canvas_draw_text_layout_ex: non-finite glyph position");
            return;
        }
        res = lnv_text_glyph_outline(engine, run->face, run->glyphs[gi], run->size, run->synthesis, &path);
        if (res == LNV_ERR_NOT_FOUND) {
            r2d_tex_warn_bitmap_outline_once_(c->r2d, run->face);
            continue;
        }
        if (res == LNV_ERR_INVALID_DATA) continue;
        if (res != LNV_OK) {
            lnv_r2d_canvas_fail_(c, res, "lnv_canvas_draw_text_layout_ex: glyph outline failed");
            return;
        }
        if (path.verb_count == 0u || path.point_count == 0u) continue;

        /* Position glyph path at (origin + pos); shift non-solid outline paints so their
         * coordinates remain relative to the layout origin. */
        m = lnv_mat3_translate(origin.x + pos.x, origin.y + pos.y);
        local_paint = *outline;
        if (local_paint.kind != LNV_PAINT_SOLID) {
            local_paint.p0.x -= pos.x;
            local_paint.p0.y -= pos.y;
            if (local_paint.kind == LNV_PAINT_LINEAR_GRADIENT) {
                local_paint.p1.x -= pos.x;
                local_paint.p1.y -= pos.y;
            }
        }
        lnv_canvas_push_transform(c, &m);
        lnv_canvas_stroke_path(c, &path, &stroke, &local_paint);
        lnv_canvas_pop(c);
        if (c->error != LNV_OK) return;
    }
}

static LnvColor8 r2d_tex_mask_color_(const LnvPaint *fill)
{
    if (fill == NULL) return lnv_color8(255u, 255u, 255u, 255u);
    if (fill->kind == LNV_PAINT_SOLID) {
        return lnv_color8(fill->color.r, fill->color.g, fill->color.b, 255u);
    }
    if (fill->stops != NULL && fill->stop_count > 0u) {
        uint32_t i, sr = 0u, sg = 0u, sb = 0u;
        for (i = 0u; i < fill->stop_count; ++i) {
            sr += fill->stops[i].color.r;
            sg += fill->stops[i].color.g;
            sb += fill->stops[i].color.b;
        }
        return lnv_color8((uint8_t)(sr / fill->stop_count),
                          (uint8_t)(sg / fill->stop_count),
                          (uint8_t)(sb / fill->stop_count), 255u);
    }
    return lnv_color8(255u, 255u, 255u, 255u);
}

typedef struct R2dTexSliceCtx_ {
    LnvCanvas *canvas;
    LnvTextEngine *engine;
    const LnvTextLayout *layout;
    LnvVec2 origin;
    const LnvPaint *outline;
    float outline_width;
    bool draw_outline;
    bool filter_color;
    bool want_color;
    bool force_color;
    LnvColor8 forced_color;
} R2dTexSliceCtx_;

static void r2d_tex_visit_slice_(void *user, uint32_t run_index, uint32_t g_start, uint32_t g_count)
{
    R2dTexSliceCtx_ *ctx = (R2dTexSliceCtx_ *)user;
    LnvGlyphRun run;
    bool has_color;

    if (ctx->canvas->error != LNV_OK || g_count == 0u) return;
    if (!lnv_text_layout_run(ctx->layout, run_index, &run)) return;
    if (run.face == NULL || g_start + g_count > run.glyph_count) return;

    if (ctx->draw_outline) {
        r2d_tex_stroke_glyph_slice_(ctx->canvas, ctx->engine, &run, g_start, g_count,
                                    ctx->origin, ctx->outline, ctx->outline_width);
        return;
    }

    has_color = lnv_font_face_has_color(run.face);
    if (ctx->filter_color && has_color != ctx->want_color) return;

    run.glyphs += g_start;
    run.positions += g_start;
    run.glyph_count = g_count;
    if (ctx->force_color) run.color = ctx->forced_color;
    lnv_canvas_draw_glyph_run(ctx->canvas, ctx->engine, &run, ctx->origin);
}

static void r2d_tex_draw_glyphs_(LnvCanvas *c, LnvTextEngine *engine, const LnvTextLayout *layout,
                                 LnvVec2 origin, const R2dTexPiece_ *pieces, uint32_t piece_count,
                                 bool has_change, bool draw_outline, const LnvPaint *outline,
                                 float outline_width, bool filter_color, bool want_color,
                                 bool force_color, LnvColor8 forced_color)
{
    if (!has_change) {
        uint32_t rc = lnv_text_layout_run_count(layout), ri;
        for (ri = 0u; ri < rc; ++ri) {
            LnvGlyphRun run;
            bool has_color;
            if (!lnv_text_layout_run(layout, ri, &run) || run.face == NULL || run.glyph_count == 0u) continue;
            if (draw_outline) {
                r2d_tex_stroke_glyph_slice_(c, engine, &run, 0u, run.glyph_count, origin, outline, outline_width);
            } else {
                has_color = lnv_font_face_has_color(run.face);
                if (filter_color && has_color != want_color) continue;
                if (force_color) run.color = forced_color;
                lnv_canvas_draw_glyph_run(c, engine, &run, origin);
            }
            if (c->error != LNV_OK) return;
        }
        return;
    }

    {
        R2dTexSliceCtx_ sctx;
        uint32_t pi;
        memset(&sctx, 0, sizeof(sctx));
        sctx.canvas = c;
        sctx.engine = engine;
        sctx.layout = layout;
        sctx.origin = origin;
        sctx.outline = outline;
        sctx.outline_width = outline_width;
        sctx.draw_outline = draw_outline;
        sctx.filter_color = filter_color;
        sctx.want_color = want_color;
        sctx.force_color = force_color;
        sctx.forced_color = forced_color;

        for (pi = 0u; pi < piece_count; ++pi) {
            bool px = false, po = false;
            if (!r2d_tex_push_piece_state_(c, origin, &pieces[pi], &px, &po)) {
                r2d_tex_pop_piece_state_(c, px, po);
                if (c->error != LNV_OK) return;
                continue;
            }
            lnv_text_layout_piece_glyphs_(layout, &pieces[pi].piece, r2d_tex_visit_slice_, &sctx);
            r2d_tex_pop_piece_state_(c, px, po);
            if (c->error != LNV_OK) return;
        }
    }
}

static bool r2d_tex_line_is_all_identity_(const R2dTexPiece_ *pieces, uint32_t piece_count, uint32_t line)
{
    uint32_t i;
    bool any = false;
    for (i = 0u; i < piece_count; ++i) {
        if (pieces[i].piece.line != line) continue;
        any = true;
        if (!pieces[i].visible || !pieces[i].identity_offset || pieces[i].change.opacity < 1.0f) {
            return false;
        }
    }
    return any;
}

static void r2d_tex_draw_decorations_(LnvCanvas *c, const LnvTextLayout *layout, LnvVec2 origin,
                                      const R2dTexPiece_ *pieces, uint32_t piece_count, bool has_change,
                                      bool filter_explicit, bool want_explicit, bool force_white)
{
    uint32_t dec_count = lnv_text_layout_decoration_count(layout), di;
    LnvMat3 mp;
    float scale_y, min_h;

    if (dec_count == 0u) return;
    mp = lnv_r2d_canvas_phys_transform_(c);
    scale_y = sqrtf(mp.m[3] * mp.m[3] + mp.m[4] * mp.m[4]);
    if (scale_y <= 1e-6f) return;
    min_h = 1.0f / scale_y;

    for (di = 0u; di < dec_count; ++di) {
        LnvTextDecorationRect dec;
        LnvTextLine ln;
        LnvColor8 c8;
        uint32_t line;
        float line_x;
        bool has_explicit;

        if (!lnv_text_layout_decoration(layout, di, &dec)) continue;
        has_explicit = lnv_text_layout_decoration_has_color_(layout, di);
        if (filter_explicit && has_explicit != want_explicit) continue;

        line = lnv_text_layout_decoration_line_(layout, di);
        c8 = force_white ? lnv_color8(255u, 255u, 255u, 255u) : dec.color;
        line_x = lnv_text_layout_line(layout, line, &ln) ? ln.x : dec.rect.x;

        if (!has_change || r2d_tex_line_is_all_identity_(pieces, piece_count, line)) {
            LnvRect r = lnv_rect(origin.x + dec.rect.x, origin.y + dec.rect.y, dec.rect.w, dec.rect.h);
            lnv_r2d_draw_decoration_one_(c, &dec, r, origin.x + line_x, c8, min_h);
            if (c->error != LNV_OK) return;
        } else {
            uint32_t pi;
            float dx0 = dec.rect.x, dx1 = dec.rect.x + dec.rect.w;
            for (pi = 0u; pi < piece_count; ++pi) {
                const R2dTexPiece_ *tp = &pieces[pi];
                float x0, x1;
                LnvRect r;
                bool po = false;
                if (tp->piece.line != line || !tp->visible) continue;
                x0 = tp->piece.box.x > dx0 ? tp->piece.box.x : dx0;
                x1 = (tp->piece.box.x + tp->piece.box.w) < dx1 ? (tp->piece.box.x + tp->piece.box.w) : dx1;
                if (x1 <= x0) continue;
                r = lnv_rect(origin.x + x0 + tp->change.offset.x,
                             origin.y + dec.rect.y + tp->change.offset.y,
                             x1 - x0, dec.rect.h);
                if (tp->change.opacity < 1.0f) {
                    lnv_canvas_push_opacity(c, tp->change.opacity);
                    po = true;
                }
                lnv_r2d_draw_decoration_one_(c, &dec, r, origin.x + line_x + tp->change.offset.x, c8, min_h);
                if (po) lnv_canvas_pop(c);
                if (c->error != LNV_OK) return;
            }
        }
    }
}

typedef struct R2dTexCollectCtx_ {
    R2dTexPiece_ *dst;
    uint32_t idx;
    uint32_t total;
    LnvGlyphChangeFn fn;
    void *user;
} R2dTexCollectCtx_;

static bool r2d_tex_collect_piece_(void *user, const LnvGlyphPiece *piece)
{
    R2dTexCollectCtx_ *ctx = (R2dTexCollectCtx_ *)user;
    R2dTexPiece_ *tp;
    LnvGlyphChange ch;
    LnvGlyphPiece p;

    if (ctx->idx >= ctx->total) return false;
    tp = &ctx->dst[ctx->idx++];
    p = *piece;
    p.count = ctx->total;
    ch.offset = lnv_vec2(0.0f, 0.0f);
    ch.scale = lnv_vec2(1.0f, 1.0f);
    ch.rotation = 0.0f;
    ch.opacity = 1.0f;

    ctx->fn(ctx->user, &p, &ch);

    tp->piece = p;
    if (!isfinite(ch.offset.x) || !isfinite(ch.offset.y) ||
        !isfinite(ch.scale.x) || !isfinite(ch.scale.y) ||
        !isfinite(ch.rotation)) {
        tp->change = ch;
        tp->visible = false;
        tp->identity_xform = false;
        tp->identity_offset = false;
        return true;
    }
    if (isnan(ch.opacity) || ch.opacity <= 0.0f) {
        ch.opacity = 0.0f;
    } else if (ch.opacity > 1.0f) {
        ch.opacity = 1.0f;
    }
    tp->change = ch;
    tp->visible = (ch.opacity > 0.0f);
    tp->identity_offset = (ch.offset.x == 0.0f && ch.offset.y == 0.0f);
    tp->identity_xform = tp->identity_offset && ch.scale.x == 1.0f && ch.scale.y == 1.0f && ch.rotation == 0.0f;
    return true;
}

static LnvRect r2d_tex_mask_bounds_(const LnvTextLayout *layout, LnvVec2 origin,
                                    const R2dTexPiece_ *pieces, uint32_t piece_count, bool has_change)
{
    LnvTextMetrics tm;
    uint32_t rc = lnv_text_layout_run_count(layout), ri;
    uint32_t dc = lnv_text_layout_decoration_count(layout), di;
    float min_x = 0.0f, min_y = 0.0f, max_x = 0.0f, max_y = 0.0f;
    float pad = 4.0f;
    bool any = false;

    lnv_text_layout_metrics(layout, &tm);
    if (tm.width > 0.0f || tm.height > 0.0f) {
        min_x = origin.x;
        min_y = origin.y;
        max_x = origin.x + tm.width;
        max_y = origin.y + tm.height;
        any = true;
    }
    for (ri = 0u; ri < rc; ++ri) {
        LnvGlyphRun run;
        if (lnv_text_layout_run(layout, ri, &run) && run.size > pad) pad = run.size;
    }
    for (di = 0u; di < dc; ++di) {
        LnvTextDecorationRect dec;
        if (!lnv_text_layout_decoration(layout, di, &dec)) continue;
        if (!any) {
            min_x = origin.x + dec.rect.x;
            min_y = origin.y + dec.rect.y;
            max_x = min_x + dec.rect.w;
            max_y = min_y + dec.rect.h;
            any = true;
        } else {
            if (origin.x + dec.rect.x < min_x) min_x = origin.x + dec.rect.x;
            if (origin.y + dec.rect.y < min_y) min_y = origin.y + dec.rect.y;
            if (origin.x + dec.rect.x + dec.rect.w > max_x) max_x = origin.x + dec.rect.x + dec.rect.w;
            if (origin.y + dec.rect.y + dec.rect.h > max_y) max_y = origin.y + dec.rect.y + dec.rect.h;
        }
    }
    if (has_change) {
        uint32_t pi;
        for (pi = 0u; pi < piece_count; ++pi) {
            const R2dTexPiece_ *tp = &pieces[pi];
            LnvMat3 m;
            LnvVec2 pts[4];
            uint32_t k;
            if (!tp->visible) continue;
            m = r2d_tex_piece_mat_(origin, &tp->piece, &tp->change);
            pts[0] = lnv_vec2(origin.x + tp->piece.box.x, origin.y + tp->piece.box.y);
            pts[1] = lnv_vec2(pts[0].x + tp->piece.box.w, pts[0].y);
            pts[2] = lnv_vec2(pts[1].x, pts[0].y + tp->piece.box.h);
            pts[3] = lnv_vec2(pts[0].x, pts[2].y);
            for (k = 0u; k < 4u; ++k) {
                LnvVec2 q = lnv_mat3_transform_point(m, pts[k]);
                if (!any) {
                    min_x = max_x = q.x;
                    min_y = max_y = q.y;
                    any = true;
                } else {
                    if (q.x < min_x) min_x = q.x;
                    if (q.y < min_y) min_y = q.y;
                    if (q.x > max_x) max_x = q.x;
                    if (q.y > max_y) max_y = q.y;
                }
            }
        }
    }
    if (!any) return lnv_rect(0.0f, 0.0f, 0.0f, 0.0f);
    /* Expand generously for glyph overhang, italic slant and scaled piece ink. */
    pad *= 1.5f;
    return lnv_rect(min_x - pad, min_y - pad, (max_x - min_x) + 2.0f * pad, (max_y - min_y) + 2.0f * pad);
}

void lnv_canvas_draw_text_layout_ex(LnvCanvas *canvas, const LnvTextLayout *layout, LnvVec2 origin,
                                    const LnvTextDrawDesc *desc)
{
    static const char fn[] = "lnv_canvas_draw_text_layout_ex";
    LnvTextEngine *engine;
    bool has_outline, has_fill, has_change;
    R2dTexPiece_ *pieces = NULL;
    uint32_t piece_count = 0u;

    if (!lnv_r2d_canvas_usable_(canvas)) return;
    if (desc == NULL) {
        lnv_canvas_draw_text_layout(canvas, layout, origin);
        return;
    }
    if (layout == NULL) {
        lnv_r2d_canvas_fail_(canvas, LNV_ERR_INVALID_ARGUMENT, "%s: layout is NULL", fn);
        return;
    }
    if (!isfinite(origin.x) || !isfinite(origin.y)) {
        lnv_r2d_canvas_fail_(canvas, LNV_ERR_INVALID_ARGUMENT, "%s: non-finite origin", fn);
        return;
    }
    engine = lnv_text_layout_engine(layout);
    if (engine == NULL || lnv_text_engine_context(engine) != canvas->r2d->ctx) {
        lnv_r2d_canvas_fail_(canvas, LNV_ERR_INVALID_ARGUMENT,
                             "%s: layout engine belongs to a different LnvContext", fn);
        return;
    }
    if (desc->size < (uint32_t)sizeof(LnvTextDrawDesc)) {
        lnv_r2d_canvas_fail_(canvas, LNV_ERR_INVALID_ARGUMENT, "%s: desc->size %u is too small", fn,
                             (unsigned)desc->size);
        return;
    }
    if (!isfinite(desc->outline_width) || desc->outline_width < 0.0f) {
        lnv_r2d_canvas_fail_(canvas, LNV_ERR_INVALID_ARGUMENT,
                             "%s: outline_width must be finite and >= 0", fn);
        return;
    }
    if (desc->fill != NULL && !lnv_r2d_check_paint_(canvas, desc->fill, fn)) return;
    if (desc->outline != NULL && !lnv_r2d_check_paint_(canvas, desc->outline, fn)) return;

    has_fill = (desc->fill != NULL);
    has_outline = (desc->outline != NULL && desc->outline_width > 0.0f);
    has_change = (desc->change != NULL);

    if (!has_fill && !has_outline && !has_change) {
        lnv_canvas_draw_text_layout(canvas, layout, origin);
        return;
    }

    if (has_change) {
        piece_count = lnv_text_layout_piece_count(layout);
        if (piece_count > 0u) {
            R2dTexCollectCtx_ cctx;
            pieces = (R2dTexPiece_ *)lnv_arena_alloc(&canvas->r2d->frame_arena,
                                                     (size_t)piece_count * sizeof(R2dTexPiece_),
                                                     LNV_R2D_ALIGNOF(R2dTexPiece_));
            if (pieces == NULL) {
                lnv_r2d_canvas_fail_(canvas, LNV_ERR_OUT_OF_MEMORY, "%s: out of memory", fn);
                return;
            }
            cctx.dst = pieces;
            cctx.idx = 0u;
            cctx.total = piece_count;
            cctx.fn = desc->change;
            cctx.user = desc->user;
            (void)lnv_text_layout_visit_pieces_(layout, r2d_tex_collect_piece_, &cctx);
            piece_count = cctx.idx;
        }
    }

    /* 1. Outlines underneath all glyphs so adjacent letters never paint over each other. */
    if (has_outline) {
        r2d_tex_draw_glyphs_(canvas, engine, layout, origin, pieces, piece_count, has_change,
                             true, desc->outline, desc->outline_width, false, false, false,
                             lnv_color8(0u, 0u, 0u, 0u));
        if (canvas->error != LNV_OK) return;
    }

    /* 2. Fill glyphs and decorations. */
    if (has_fill) {
        LnvRect bounds = r2d_tex_mask_bounds_(layout, origin, pieces, piece_count, has_change);
        if (bounds.w > 0.0f && bounds.h > 0.0f) {
            LnvCanvasLayer outer = lnv_canvas_layer_default();
            LnvCanvasLayer inner = lnv_canvas_layer_default();
            LnvMat3 m_org = lnv_mat3_translate(origin.x, origin.y);
            LnvRect local_r = lnv_rect(bounds.x - origin.x, bounds.y - origin.y, bounds.w, bounds.h);
            /* Match glyph stem gamma luminance to the fill paint so solid fill matches plain draw. */
            LnvColor8 mask_col = r2d_tex_mask_color_(desc->fill);

            outer.bounds = bounds;
            inner.bounds = bounds;
            inner.blend = LNV_CANVAS_BLEND_SRC_IN;

            lnv_canvas_push_layer(canvas, &outer);
            /* Monochrome glyphs and default-coloured decorations become the alpha mask. */
            r2d_tex_draw_glyphs_(canvas, engine, layout, origin, pieces, piece_count, has_change,
                                 false, NULL, 0.0f, true, false, true, mask_col);
            r2d_tex_draw_decorations_(canvas, layout, origin, pieces, piece_count, has_change,
                                      true, false, true);
            /* Composite the fill paint across the entire layout mask via SRC_IN. */
            lnv_canvas_push_blend_layer(canvas, &inner);
            lnv_canvas_push_transform(canvas, &m_org);
            lnv_canvas_fill_rect(canvas, local_r, desc->fill);
            lnv_canvas_pop(canvas);
            lnv_canvas_pop(canvas);
            lnv_canvas_pop(canvas);
            if (canvas->error != LNV_OK) return;
        }
        /* Colour glyphs (emoji) and explicitly-coloured decorations keep their own colours. */
        r2d_tex_draw_glyphs_(canvas, engine, layout, origin, pieces, piece_count, has_change,
                             false, NULL, 0.0f, true, true, false, lnv_color8(0u, 0u, 0u, 0u));
        if (canvas->error != LNV_OK) return;
        r2d_tex_draw_decorations_(canvas, layout, origin, pieces, piece_count, has_change,
                                  true, true, false);
    } else {
        r2d_tex_draw_glyphs_(canvas, engine, layout, origin, pieces, piece_count, has_change,
                             false, NULL, 0.0f, false, false, false, lnv_color8(0u, 0u, 0u, 0u));
        if (canvas->error != LNV_OK) return;
        r2d_tex_draw_decorations_(canvas, layout, origin, pieces, piece_count, has_change,
                                  false, false, false);
    }
}
