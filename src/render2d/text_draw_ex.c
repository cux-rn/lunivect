/*
 * Lunivect Render2D + Text - lnv_canvas_draw_text_layout_ex (RFC-0048 §2).
 * SPDX-License-Identifier: MIT
 *
 * A file of its own: a program that only draws text does not link it.
 */
#include "render2d_internal.h"
#include "text_draw_ex.h"
#include "../text/text_pieces.h"

#include <math.h>
#include <string.h>

LNV_EXTERN_C_BEGIN
uint32_t lnv_text_layout_decoration_line_(const LnvTextLayout *layout, uint32_t index);
LNV_EXTERN_C_END

#define R2D_TEX_FAR 1e7f   /* a piece that is moved farther than this is not drawn: its place would not be a number any more */

typedef struct R2dTexPiece_ {
    LnvGlyphPiece piece;
    LnvTextPieceAt_ at;
    LnvVec2 move;            /* with the shift of its line */
    LnvVec2 scale;
    float rotation, opacity; /* 0: not drawn */
} R2dTexPiece_;

typedef struct R2dTex_ {
    LnvCanvas *c;
    LnvTextEngine *engine;
    const LnvTextLayout *layout;
    const LnvR2dTextDraw_ *d;
    LnvVec2 origin;
    R2dTexPiece_ *pieces;    /* NULL: nobody changes them */
    const uint32_t *by_x;    /* the pieces of each line from the left to the right; NULL: there is no line below or through the text */
    uint32_t count;
} R2dTex_;

/* What a pass draws. */
#define R2D_TEX_STROKES 1u   /* the outlines instead of the letters */
#define R2D_TEX_PLAIN 2u     /* letters without colours of their own */
#define R2D_TEX_COLOURED 4u  /* letters with them: emoji */

/* ---- Pieces ---------------------------------------------------------------------------------- */

static float r2d_tex_dx(const R2dTex_ *t, uint32_t line)
{
    return t->d->line_dx != NULL ? t->d->line_dx(t->d->line_user, line) : 0.0f;
}

static LnvMat3 r2d_tex_place(const R2dTex_ *t, const R2dTexPiece_ *p)
{
    const float cx = t->origin.x + p->piece.box.x + 0.5f * p->piece.box.w, cy = t->origin.y + p->piece.box.y + 0.5f * p->piece.box.h;
    LnvMat3 m = lnv_mat3_mul(lnv_mat3_scale(p->scale.x, p->scale.y), lnv_mat3_translate(-cx, -cy));
    if (p->rotation != 0.0f) m = lnv_mat3_mul(lnv_mat3_rotate(p->rotation), m);
    return lnv_mat3_mul(lnv_mat3_translate(cx + p->move.x, cy + p->move.y), m);
}

static bool r2d_tex_is_turned(const R2dTexPiece_ *p)
{
    return p->scale.x != 1.0f || p->scale.y != 1.0f || p->rotation != 0.0f;
}

/* `box` with everything that is drawn for `p`, whose ink goes `pad` beyond its box. False: it is too far away. */
static bool r2d_tex_add_box(const R2dTex_ *t, const R2dTexPiece_ *p, float pad, float box[4])
{
    const LnvMat3 m = r2d_tex_place(t, p);
    uint32_t k;
    for (k = 0u; k < 4u; ++k) {
        const LnvVec2 q = lnv_mat3_transform_point(m, lnv_vec2(
            t->origin.x + ((k & 1u) != 0u ? p->piece.box.x + p->piece.box.w + pad : p->piece.box.x - pad),
            t->origin.y + ((k & 2u) != 0u ? p->piece.box.y + p->piece.box.h + pad : p->piece.box.y - pad)));
        if (!(fabsf(q.x) < R2D_TEX_FAR) || !(fabsf(q.y) < R2D_TEX_FAR)) return false;
        box[0] = fminf(box[0], q.x);
        box[1] = fminf(box[1], q.y);
        box[2] = fmaxf(box[2], q.x);
        box[3] = fmaxf(box[3], q.y);
    }
    return true;
}

typedef struct R2dTexCollect_ {
    R2dTex_ *t;
    uint32_t most, line;
    float dx;
} R2dTexCollect_;

static bool r2d_tex_collect(void *user, const LnvGlyphPiece *piece, const LnvTextPieceAt_ *at)
{
    R2dTexCollect_ *in = (R2dTexCollect_ *)user;
    R2dTex_ *t = in->t;
    R2dTexPiece_ *p;
    LnvGlyphChange ch;
    float box[4] = {0.0f, 0.0f, 0.0f, 0.0f};

    if (t->count >= in->most) return false;
    p = &t->pieces[t->count];
    memset(p, 0, sizeof(*p));
    p->piece = *piece;
    p->piece.count = in->most;
    p->at = *at;
    ch.offset = lnv_vec2(0.0f, 0.0f);
    ch.scale = lnv_vec2(1.0f, 1.0f);
    ch.rotation = 0.0f;
    ch.opacity = 1.0f;
    {
        const LnvGlyphPiece told = p->piece;   /* what the application gets is a copy */
        t->d->change(t->d->user, &told, &ch);
    }
    if (t->count == 0u || in->line != piece->line) {
        in->line = piece->line;
        in->dx = r2d_tex_dx(t, piece->line);
    }
    p->move = lnv_vec2(ch.offset.x + in->dx, ch.offset.y);
    p->scale = ch.scale;
    p->rotation = ch.rotation;
    if (isfinite(p->move.x) && isfinite(p->move.y) && isfinite(ch.scale.x) && isfinite(ch.scale.y) && isfinite(ch.rotation) &&
        ch.opacity > 0.0f && r2d_tex_add_box(t, p, 0.0f, box)) {
        p->opacity = ch.opacity < 1.0f ? ch.opacity : 1.0f;
    }
    t->count++;
    return true;
}

/* Whether piece `a` is before a place `x` in `line`, from the left to the right; if `or_at`, there as well. */
static bool r2d_tex_is_before(const R2dTex_ *t, uint32_t a, uint32_t line, float x, bool or_at)
{
    const LnvGlyphPiece *p = &t->pieces[a].piece;
    return p->line != line ? p->line < line : or_at ? p->box.x <= x : p->box.x < x;
}

/* `by_x`: they come in reading order, which is this one or, in lines from the right to the left, just the other way round. */
static LnvResult r2d_tex_sort(R2dTex_ *t)
{
    uint32_t *from, *to, i, width;
    bool sorted = true;
    to = (uint32_t *)lnv_arena_alloc(&t->c->r2d->frame_arena, (size_t)t->count * sizeof(uint32_t), LNV_R2D_ALIGNOF(uint32_t));
    from = (uint32_t *)lnv_arena_alloc(&t->c->r2d->frame_arena, (size_t)t->count * sizeof(uint32_t), LNV_R2D_ALIGNOF(uint32_t));
    if (to == NULL || from == NULL) return LNV_ERR_OUT_OF_MEMORY;
    for (i = 0u; i < t->count; ++i) {
        from[i] = i;
        if (i > 0u) sorted = sorted && !r2d_tex_is_before(t, i, t->pieces[i - 1u].piece.line, t->pieces[i - 1u].piece.box.x, false);
    }
    for (width = 1u; !sorted && width < t->count; width *= 2u) {
        uint32_t *was = from;
        uint32_t at;
        for (at = 0u; at < t->count; at += 2u * width) {
            const uint32_t mid = at + width < t->count ? at + width : t->count, end = mid + width < t->count ? mid + width : t->count;
            uint32_t a = at, b = mid, k;
            for (k = at; k < end; ++k) {
                const bool second = b < end && (a == mid || r2d_tex_is_before(t, from[b], t->pieces[from[a]].piece.line, t->pieces[from[a]].piece.box.x, false));
                to[k] = second ? from[b++] : from[a++];
            }
        }
        from = to;
        to = was;
    }
    t->by_x = from;
    return LNV_OK;
}

/* The piece of `line` that is above `x`: the last one that begins there or before, or the first of all. UINT32_MAX: it has none. */
static uint32_t r2d_tex_above(const R2dTex_ *t, uint32_t line, float x)
{
    uint32_t lo = 0u, hi = t->count;
    while (lo < hi) {
        const uint32_t mid = lo + (hi - lo) / 2u;
        if (r2d_tex_is_before(t, t->by_x[mid], line, x, true)) lo = mid + 1u;
        else hi = mid;
    }
    if (lo > 0u && t->pieces[t->by_x[lo - 1u]].piece.line == line) return lo - 1u;
    return lo < t->count && t->pieces[t->by_x[lo]].piece.line == line ? lo : UINT32_MAX;
}

/* ---- Letters --------------------------------------------------------------------------------- */

/* An outline without a picture. */
static LnvResult r2d_tex_stroke(LnvCanvas *c, LnvTextEngine *engine, const LnvGlyphRun *run, uint32_t i, LnvVec2 origin, float width)
{
    const LnvPaint paint = lnv_r2d_ink_(c, run->color);
    const LnvMat3 m = lnv_mat3_translate(origin.x + run->positions[i].x, origin.y + run->positions[i].y);
    LnvStroke stroke;
    LnvPathData path;
    const LnvResult res = lnv_text_glyph_outline(engine, run->face, run->glyphs[i], run->size, run->synthesis, &path);
    if (res == LNV_ERR_NOT_FOUND || res == LNV_ERR_INVALID_DATA) return LNV_OK;   /* a letter that is a picture; as when it is filled */
    if (res != LNV_OK || path.verb_count == 0u) return res;
    stroke.width = 2.0f * width;
    stroke.align = LNV_STROKE_CENTER;
    /* Glyph contours are closed; BUTT avoids drawing dots on 1-point font anchor marks (M x y Z, KI-2236). */
    stroke.cap = LNV_STROKE_CAP_BUTT;
    stroke.join = LNV_STROKE_JOIN_ROUND;
    stroke.miter_limit = 0.0f;
    lnv_canvas_push_transform(c, &m);
    lnv_canvas_stroke_path(c, &path, &stroke, &paint);
    lnv_canvas_pop(c);
    return LNV_OK;
}

/* `least`: the square of how far each pixel is from the edge of the letter; now from the line from `a` to `b` as well. */
static void r2d_tex_near(float *least, uint32_t w, uint32_t h, const double a[2], const double b[2], float x0, float y0, float reach)
{
    const float ax = (float)a[0] - x0, ay = (float)a[1] - y0, dx = (float)(b[0] - a[0]), dy = (float)(b[1] - a[1]);
    const float len2 = dx * dx + dy * dy, inv = len2 > 0.0f ? 1.0f / len2 : 0.0f;
    const uint32_t left = (uint32_t)fmaxf(floorf(fminf(ax, ax + dx) - reach), 0.0f), top = (uint32_t)fmaxf(floorf(fminf(ay, ay + dy) - reach), 0.0f);
    const uint32_t right = (uint32_t)fminf(ceilf(fmaxf(ax, ax + dx) + reach), (float)w), bottom = (uint32_t)fminf(ceilf(fmaxf(ay, ay + dy) + reach), (float)h);
    uint32_t x, y;
    for (y = top; y < bottom; ++y) {
        const float py = (float)y + 0.5f - ay;
        for (x = left; x < right; ++x) {
            const float px = (float)x + 0.5f - ax, along = (px * dx + py * dy) * inv, t = along < 0.0f ? 0.0f : along > 1.0f ? 1.0f : along;
            const float ex = px - t * dx, ey = py - t * dy, d = ex * ex + ey * ey;
            if (d < least[y * w + x]) least[y * w + x] = d;
        }
    }
}

static LnvResult r2d_tex_picture(LnvRender2D *r, LnvTextEngine *engine, const LnvGlyphRun *run, uint32_t glyph, float size_px, float shift,
                                 float spread_px, LnvGlyphBitmap *out)
{
    const LnvMat3 same = lnv_mat3_identity();
    const float reach = spread_px + 0.5f, most = fminf(2.0f * spread_px, 1.0f);   /* a line that is thinner than a pixel is paler */
    float box[4] = {INFINITY, INFINITY, -INFINITY, -INFINITY}, w, h;
    float *least;
    uint8_t *pixels;
    LnvR2dFlatPath_ flat;
    LnvPathData path;
    uint32_t i, k;
    LnvResult res = lnv_text_glyph_outline(engine, run->face, glyph, size_px, run->synthesis, &path);
    memset(out, 0, sizeof(*out));   /* nothing to draw */
    out->format = LNV_GLYPH_BITMAP_A8;
    if (res == LNV_ERR_NOT_FOUND) return LNV_OK;
    if (res != LNV_OK || path.verb_count == 0u) return res;
    res = lnv_r2d_path_flatten_(&r->frame_arena, &path, &same, 0.1, &flat);
    if (res != LNV_OK || flat.point_count == 0u) return res;
    for (i = 0u; i < flat.contour_count; ++i) {
        LnvR2dFlatContour_ *ct = &flat.contours[i];
        double (*p)[2] = &flat.points[ct->first];
        for (k = 1u; k < ct->count && p[k][0] == p[0][0] && p[k][1] == p[0][1];) k++;
        if (k >= ct->count) ct->count = 0u;   /* one point: fonts have them as marks for programs; around it there would be a dot */
        for (k = 0u; k < ct->count; ++k) {
            p[k][0] += (double)shift;
            box[0] = fminf(box[0], (float)p[k][0]);
            box[1] = fminf(box[1], (float)p[k][1]);
            box[2] = fmaxf(box[2], (float)p[k][0]);
            box[3] = fmaxf(box[3], (float)p[k][1]);
        }
    }
    if (box[0] > box[2]) return LNV_OK;
    box[0] = floorf(box[0] - reach);
    box[1] = floorf(box[1] - reach);
    w = ceilf(box[2] + reach) - box[0];
    h = ceilf(box[3] + reach) - box[1];
    out->width = out->pitch = w < 65536.0f ? (uint32_t)w : 65536u;
    out->height = h < 65536.0f ? (uint32_t)h : 65536u;
    out->left = (int32_t)box[0];
    out->top = -(int32_t)box[1];
    if (out->width + 2u > r->atlas_page_size || out->height + 2u > r->atlas_page_size) return LNV_OK;   /* no page has room for it */
    least = (float *)lnv_arena_alloc(&r->frame_arena, (size_t)out->width * out->height * sizeof(float), LNV_R2D_ALIGNOF(float));
    pixels = (uint8_t *)lnv_arena_alloc(&r->frame_arena, (size_t)out->width * out->height, 1u);
    if (least == NULL || pixels == NULL) return LNV_ERR_OUT_OF_MEMORY;
    for (i = 0u; i < out->width * out->height; ++i) least[i] = reach * reach;
    for (i = 0u; i < flat.contour_count; ++i) {
        const LnvR2dFlatContour_ *ct = &flat.contours[i];
        for (k = 0u; k < ct->count; ++k) {
            r2d_tex_near(least, out->width, out->height, flat.points[ct->first + k], flat.points[ct->first + (k + 1u) % ct->count], box[0], box[1], reach);
        }
    }
    for (i = 0u; i < out->width * out->height; ++i) {
        pixels[i] = (uint8_t)(fminf(reach - sqrtf(least[i]), most) * 255.0f + 0.5f);
    }
    out->pixels = pixels;
    return LNV_OK;
}

/* Glyphs `from` to `to` of a run. `color` NULL: that of the run. */
static void r2d_tex_run(const R2dTex_ *t, uint32_t index, uint32_t from, uint32_t to, uint32_t what, const LnvColor8 *color, LnvVec2 origin,
                        float scale)
{
    LnvR2dGlyphHow_ how;
    LnvGlyphRun run;
    bool coloured;
    if (!lnv_text_layout_run(t->layout, index, &run) || run.face == NULL) return;
    if (to > run.glyph_count) to = run.glyph_count;
    if (from >= to) return;
    coloured = lnv_font_face_has_color(run.face);
    if ((what & (coloured ? R2D_TEX_COLOURED : R2D_TEX_PLAIN)) == 0u) return;
    run.glyphs += from;
    run.positions += from;
    run.glyph_count = to - from;
    if (color != NULL) run.color = *color;
    memset(&how, 0, sizeof(how));
    how.scale = scale;
    if ((what & R2D_TEX_STROKES) != 0u) {
        how.spread = t->d->outline_width;
        how.picture = r2d_tex_picture;
        how.path = r2d_tex_stroke;
    }
    lnv_r2d_draw_glyphs_(t->c, t->engine, &run, origin, &how);
}

typedef struct R2dTexSlice_ {
    const R2dTex_ *t;
    uint32_t what;
    const LnvColor8 *color;
    LnvVec2 origin;
    float scale;
} R2dTexSlice_;

static void r2d_tex_slice(void *user, uint32_t run, uint32_t from, uint32_t count)
{
    const R2dTexSlice_ *s = (const R2dTexSlice_ *)user;
    if (lnv_r2d_canvas_usable_(s->t->c)) r2d_tex_run(s->t, run, from, from + count, s->what, s->color, s->origin, s->scale);
}

/* Pixels per DIP for a piece that is turned or scaled. In steps: while a letter grows it is not a new picture in each frame. */
static float r2d_tex_scale(const R2dTex_ *t, const R2dTexPiece_ *p)
{
    const LnvMat3 mp = lnv_r2d_canvas_phys_transform_(t->c);
    const float s = fmaxf(fabsf(p->scale.x), fabsf(p->scale.y)), step = powf(2.0f, 0.5f * ceilf(2.0f * log2f(fmaxf(s, 1.0f / 16.0f)) - 1e-3f));
    const bool uniform = lnv_r2d_canvas_is_axis_aligned_positive_(&t->c->transform) && fabsf(mp.m[0] - mp.m[4]) <= 1e-4f * fmaxf(mp.m[0], 1.0f);
    return (uniform ? mp.m[4] : t->c->content_scale) * fminf(step, 16.0f);
}

static void r2d_tex_letters(const R2dTex_ *t, uint32_t what, const LnvColor8 *color)
{
    LnvCanvas *c = t->c;
    uint32_t i, n;
    if (t->pieces == NULL) {
        n = lnv_text_layout_run_count(t->layout);
        for (i = 0u; i < n && lnv_r2d_canvas_usable_(c); ++i) {
            LnvGlyphRun run;
            if (!lnv_text_layout_run(t->layout, i, &run)) continue;
            r2d_tex_run(t, i, 0u, run.glyph_count, what, color, lnv_vec2(t->origin.x + r2d_tex_dx(t, run.line), t->origin.y), 0.0f);
        }
        return;
    }
    for (i = 0u; i < t->count && c->error == LNV_OK; ++i) {
        const R2dTexPiece_ *p = &t->pieces[i];
        const bool turned = r2d_tex_is_turned(p);
        R2dTexSlice_ s;
        if (p->opacity <= 0.0f) continue;
        s.t = t;
        s.what = what;
        s.color = color;
        s.scale = turned ? r2d_tex_scale(t, p) : 0.0f;
        /* A piece that is only moved is drawn where it is then, on whole pixels like other text. */
        s.origin = turned ? t->origin : lnv_vec2(t->origin.x + p->move.x, t->origin.y + p->move.y);
        if (turned) {
            const LnvMat3 m = r2d_tex_place(t, p);
            lnv_canvas_push_transform(c, &m);
        }
        if (p->opacity < 1.0f) lnv_canvas_push_opacity(c, p->opacity);
        if (p->at.more) lnv_text_layout_piece_glyphs_(t->layout, &p->piece, r2d_tex_slice, &s);
        else r2d_tex_slice(&s, p->at.run, p->at.from, p->at.to - p->at.from);
        if (p->opacity < 1.0f) lnv_canvas_pop(c);
        if (turned) lnv_canvas_pop(c);
    }
}

/* ---- Lines under, through and over the text --------------------------------------------------- */

#define R2D_TEX_UNCOLOURED 1u   /* those that have the colour of the text */
#define R2D_TEX_OWN 2u          /* those that have one of their own */

static void r2d_tex_decorations(const R2dTex_ *t, uint32_t which, const LnvColor8 *color)
{
    LnvCanvas *c = t->c;
    const uint32_t n = lnv_text_layout_decoration_count(t->layout);
    const LnvMat3 mp = lnv_r2d_canvas_phys_transform_(c);
    const float scale_y = sqrtf(mp.m[3] * mp.m[3] + mp.m[4] * mp.m[4]);
    const LnvPaint *ink = c->ink;
    uint32_t i;
    if (n == 0u || scale_y <= 1e-6f) return;
    c->waves = lnv_r2d_wave_strips_;        /* the same pixels as under text that stands still */
    for (i = 0u; i < n && c->error == LNV_OK; ++i) {
        const uint32_t line = lnv_text_layout_decoration_line_(t->layout, i);
        const bool own = t->d->decoration_color.a != 0u || lnv_text_layout_decoration_has_color_(t->layout, i);
        LnvTextDecorationRect dec;
        LnvTextLine ln;
        LnvColor8 col;
        float left, x, dx = 0.0f;
        uint32_t k;
        if ((which & (own ? R2D_TEX_OWN : R2D_TEX_UNCOLOURED)) == 0u || !lnv_text_layout_decoration(t->layout, i, &dec)) continue;
        col = t->d->decoration_color.a != 0u ? t->d->decoration_color : !own && color != NULL ? *color : dec.color;
        c->ink = own ? NULL : ink;
        left = lnv_text_layout_line(t->layout, line, &ln) ? ln.x : dec.rect.x;
        k = t->by_x != NULL ? r2d_tex_above(t, line, dec.rect.x) : UINT32_MAX;
        if (k == UINT32_MAX) {
            dx = r2d_tex_dx(t, line);
            lnv_r2d_draw_decoration_one_(c, &dec, lnv_rect(t->origin.x + dec.rect.x + dx, t->origin.y + dec.rect.y, dec.rect.w, dec.rect.h),
                                         t->origin.x + left + dx, col, 1.0f / scale_y);
            continue;
        }
        /* Each part goes with the piece above it, a space with the piece at its left. Parts that go the same way are one. */
        x = dec.rect.x;
        while (k < t->count && t->pieces[t->by_x[k]].piece.line == line && x < dec.rect.x + dec.rect.w && c->error == LNV_OK) {
            const R2dTexPiece_ *p = &t->pieces[t->by_x[k]], *q = NULL;
            float end = dec.rect.x + dec.rect.w;
            for (k++; k < t->count && t->pieces[t->by_x[k]].piece.line == line; ++k) {
                q = &t->pieces[t->by_x[k]];
                if (q->piece.box.x >= end) break;
                if (q->move.x != p->move.x || q->move.y != p->move.y || q->opacity != p->opacity) {
                    end = fminf(end, q->piece.box.x);
                    break;
                }
            }
            if (end <= x) continue;
            if (p->opacity > 0.0f) {
                if (p->opacity < 1.0f) lnv_canvas_push_opacity(c, p->opacity);
                lnv_r2d_draw_decoration_one_(c, &dec, lnv_rect(t->origin.x + x + p->move.x, t->origin.y + dec.rect.y + p->move.y, end - x, dec.rect.h),
                                             t->origin.x + left + p->move.x, col, 1.0f / scale_y);
                if (p->opacity < 1.0f) lnv_canvas_pop(c);
            }
            x = end;
        }
    }
    c->waves = NULL;
}

/* ---- Paints that are not one colour ------------------------------------------------------------ */

/* Everything that is drawn, `more` DIP beyond the letters. Empty: nothing is. */
static LnvRect r2d_tex_bounds(const R2dTex_ *t, float more)
{
    float box[4] = {INFINITY, INFINITY, -INFINITY, -INFINITY}, pad = 4.0f;
    LnvTextMetrics tm;
    uint32_t i, n = lnv_text_layout_run_count(t->layout);
    for (i = 0u; i < n; ++i) {   /* letters go beyond their boxes: slanted ones, tall marks */
        LnvGlyphRun run;
        if (lnv_text_layout_run(t->layout, i, &run)) pad = fmaxf(pad, 1.5f * run.size);
    }
    pad += more;
    lnv_text_layout_metrics(t->layout, &tm);
    if (t->pieces != NULL) {
        for (i = 0u; i < t->count; ++i) {
            if (t->pieces[i].opacity > 0.0f) (void)r2d_tex_add_box(t, &t->pieces[i], pad, box);
        }
    } else {
        for (i = 0u; i < tm.line_count; ++i) {
            const float x = t->origin.x + r2d_tex_dx(t, i);
            LnvTextLine ln;
            if (!lnv_text_layout_line(t->layout, i, &ln)) continue;
            box[0] = fminf(box[0], x + ln.x - pad);   /* where the line lies in the width of the layout */
            box[2] = fmaxf(box[2], x + ln.x + ln.width + pad);
        }
        box[1] = t->origin.y - pad;
        box[3] = t->origin.y + tm.height + pad;
    }
    n = lnv_text_layout_decoration_count(t->layout);
    for (i = 0u; i < n && box[0] <= box[2]; ++i) {
        LnvTextDecorationRect dec;
        float x;
        if (!lnv_text_layout_decoration(t->layout, i, &dec)) continue;
        x = t->origin.x + dec.rect.x + r2d_tex_dx(t, lnv_text_layout_decoration_line_(t->layout, i));
        box[0] = fminf(box[0], x);
        box[1] = fminf(box[1], t->origin.y + dec.rect.y);
        box[2] = fmaxf(box[2], x + dec.rect.w);
        box[3] = fmaxf(box[3], t->origin.y + dec.rect.y + dec.rect.h);
    }
    return box[0] < box[2] && box[1] < box[3] ? lnv_rect(box[0], box[1], box[2] - box[0], box[3] - box[1]) : lnv_rect(0.0f, 0.0f, 0.0f, 0.0f);
}

/* One colour for `paint`: how strong the edges of letters are depends on how light they are. */
static LnvColor8 r2d_tex_mean(const LnvPaint *paint)
{
    uint32_t i, r = 0u, g = 0u, b = 0u;
    const uint32_t n = paint == NULL || LNV_R2D_PAINT_KIND_(paint) == LNV_PAINT_SOLID ? 0u : paint->stop_count;
    if (n == 0u) return paint != NULL ? paint->color : lnv_color8(128u, 128u, 128u, 255u);
    for (i = 0u; i < n; ++i) {
        const LnvColor8 col = lnv_r2d_stop_(paint, i)->color;
        r += col.r;
        g += col.g;
        b += col.b;
    }
    return lnv_color8((uint8_t)(r / n), (uint8_t)(g / n), (uint8_t)(b / n), 255u);
}

/* The part of `area` that the canvas shows, and a little more. One letter that is a million DIP away would make the area so large that
 * the places of a gradient could not be told from each other in it. */
static LnvRect r2d_tex_shown(const LnvCanvas *c, LnvRect area)
{
    LnvMat3 back;
    float box[4] = {INFINITY, INFINITY, -INFINITY, -INFINITY};
    uint32_t i;
    if (!lnv_mat3_invert(lnv_r2d_canvas_phys_transform_(c), &back)) return area;
    for (i = 0u; i < 4u; ++i) {
        const LnvVec2 q = lnv_mat3_transform_point(back, lnv_vec2(
            (float)c->scissor[0] + ((i & 1u) != 0u ? (float)c->scissor[2] + 2.0f : -2.0f),
            (float)c->scissor[1] + ((i & 2u) != 0u ? (float)c->scissor[3] + 2.0f : -2.0f)));
        box[0] = fminf(box[0], q.x);
        box[1] = fminf(box[1], q.y);
        box[2] = fmaxf(box[2], q.x);
        box[3] = fmaxf(box[3], q.y);
    }
    box[0] = fmaxf(box[0], area.x);
    box[1] = fmaxf(box[1], area.y);
    return lnv_rect(box[0], box[1], fminf(box[2], area.x + area.w) - box[0], fminf(box[3], area.y + area.h) - box[1]);
}

/* Between these two, draw letters that say where `paint` is to be seen, in any colour. Only what every program has: the paint is laid
 * down everywhere, the letters are cut out of a full layer above it, and what is left of that is taken away from the paint. False:
 * there is nothing to draw. `paint` NULL: the application paints. */
static bool r2d_tex_begin_paint(const R2dTex_ *t, const LnvPaint *paint, float more)
{
    LnvCanvas *c = t->c;
    LnvCanvasLayer layer = lnv_canvas_layer_default();
    const LnvMat3 m = lnv_mat3_translate(t->origin.x, t->origin.y);
    const LnvPaint black = lnv_paint_solid(lnv_color8(0u, 0u, 0u, 255u));
    const LnvRect b = r2d_tex_bounds(t, more), area = lnv_rect(b.x - t->origin.x, b.y - t->origin.y, b.w, b.h);
    if (b.w <= 0.0f) return false;
    layer.bounds = b;
    layer.blend = c->blend;
    lnv_canvas_push_layer(c, &layer);
    if (!lnv_r2d_canvas_usable_(c)) {
        lnv_canvas_pop(c);
        return false;
    }
    lnv_canvas_push_transform(c, &m);
    if (paint != NULL) {
        lnv_canvas_fill_rect(c, r2d_tex_shown(c, area), paint);
    } else {
        lnv_canvas_push_guard(c, "LnvTextPaintFn");
        t->d->paint(t->d->user, c, area);
        lnv_canvas_pop_guard(c);
    }
    lnv_canvas_pop(c);
    layer.blend = LNV_CANVAS_BLEND_NORMAL;
    lnv_canvas_push_layer(c, &layer);
    if (!lnv_r2d_canvas_usable_(c)) {   /* no place for it: nothing, instead of the paint everywhere */
        lnv_canvas_pop(c);
        if (c->error == LNV_OK) c->stack[c->stack_depth - 1u].u.layer.composite_opacity = 0.0f;
        lnv_canvas_pop(c);
        return false;
    }
    c->stack[c->stack_depth - 1u].u.layer.composite_blend = LNV_R2D_BLEND_ERASE;
    lnv_canvas_fill_rect(c, lnv_rect(b.x - b.w, b.y - b.h, 3.0f * b.w, 3.0f * b.h), &black); /* its soft edges are outside */
    c->blend = LNV_R2D_BLEND_ERASE;
    return true;
}

static void r2d_tex_end_paint(const R2dTex_ *t)
{
    lnv_canvas_pop(t->c);
    lnv_canvas_pop(t->c);
}

/* ---------------------------------------------------------------------------------------------- */

static void r2d_tex_outline(const R2dTex_ *t)
{
    const LnvPaint *paint = t->d->outline;
    LnvColor8 color = r2d_tex_mean(paint);
    /* Where the outlines of two letters are over each other they are one line, not a darker one. */
    const bool masked = LNV_R2D_PAINT_KIND_(paint) != LNV_PAINT_SOLID || paint->color.a != 255u;
    if (masked && !r2d_tex_begin_paint(t, t->d->outline, t->d->outline_width)) return;
    color.a = 255u;
    if (!masked) t->c->ink = paint;
    r2d_tex_letters(t, R2D_TEX_STROKES | R2D_TEX_PLAIN, &color);
    t->c->ink = NULL;
    if (masked) r2d_tex_end_paint(t);
}

static void r2d_tex_fill(const R2dTex_ *t)
{
    const LnvPaint *paint = t->d->paint == NULL ? t->d->fill : NULL;
    if (t->d->paint != NULL || (paint != NULL && LNV_R2D_PAINT_KIND_(paint) != LNV_PAINT_SOLID)) {
        LnvColor8 color = r2d_tex_mean(paint);
        color.a = 255u;
        if (r2d_tex_begin_paint(t, paint, 0.0f)) {
            r2d_tex_letters(t, R2D_TEX_PLAIN, &color);
            r2d_tex_decorations(t, R2D_TEX_UNCOLOURED, &color);
            r2d_tex_end_paint(t);
        }
        r2d_tex_letters(t, R2D_TEX_COLOURED, NULL);
        r2d_tex_decorations(t, R2D_TEX_OWN, NULL);
        return;
    }
    t->c->ink = paint;
    if (paint == NULL || paint->color.a != 0u) r2d_tex_letters(t, R2D_TEX_PLAIN | R2D_TEX_COLOURED, paint != NULL ? &paint->color : NULL);
    r2d_tex_decorations(t, R2D_TEX_UNCOLOURED | R2D_TEX_OWN, paint != NULL ? &paint->color : NULL);
    t->c->ink = NULL;
}

bool lnv_r2d_text_push_group_(LnvCanvas *c, LnvRect bounds)
{
    LnvCanvasLayer layer = lnv_canvas_layer_default();
    if (!lnv_r2d_canvas_usable_(c) || (c->opacity >= 1.0f && c->blend == LNV_CANVAS_BLEND_NORMAL)) return false;
    layer.bounds = bounds;
    layer.blend = c->blend;
    lnv_canvas_push_layer(c, &layer);
    return true;
}

void lnv_r2d_draw_text_ex_(LnvCanvas *c, const LnvTextLayout *layout, LnvVec2 origin, const LnvR2dTextDraw_ *d)
{
    static const char fn[] = "lnv_canvas_draw_text_layout_ex";
    R2dTex_ t;
    const bool outlined = d->outline != NULL && d->outline_width > 0.0f;
    bool group = false;

    if (!lnv_r2d_canvas_usable_(c)) return;
    if (!isfinite(d->outline_width) || d->outline_width < 0.0f) {
        lnv_r2d_canvas_fail_(c, LNV_ERR_INVALID_ARGUMENT, "%s: outline_width must be finite and >= 0", fn);
        return;
    }
    if ((d->fill != NULL && !lnv_r2d_check_paint_(c, d->fill, fn)) || (d->outline != NULL && !lnv_r2d_check_paint_(c, d->outline, fn))) return;
    memset(&t, 0, sizeof(t));
    if (!lnv_r2d_check_text_layout_(c, layout, origin, fn, &t.engine)) return;
    if (c->scissor_empty || c->opacity <= 0.0f) return;
    t.c = c;
    t.layout = layout;
    t.origin = origin;
    t.d = d;
    if (d->change != NULL) {
        R2dTexCollect_ in;
        in.t = &t;
        in.most = lnv_text_layout_piece_count(layout);
        in.line = 0u;
        in.dx = 0.0f;
        if (in.most > 0u) {
            t.pieces = (R2dTexPiece_ *)lnv_arena_alloc(&c->r2d->frame_arena, (size_t)in.most * sizeof(R2dTexPiece_), LNV_R2D_ALIGNOF(R2dTexPiece_));
            if (t.pieces != NULL) (void)lnv_text_layout_visit_pieces_(layout, r2d_tex_collect, &in);
            if (t.pieces == NULL || (lnv_text_layout_decoration_count(layout) > 0u && r2d_tex_sort(&t) != LNV_OK)) {
                lnv_r2d_canvas_fail_(c, LNV_ERR_OUT_OF_MEMORY, "%s: out of memory", fn);
                return;
            }
        }
    }
    if (outlined && d->parts == LNV_R2D_TEXT_ALL) {
        const LnvRect bounds = r2d_tex_bounds(&t, d->outline_width);
        if (bounds.w <= 0.0f) return;
        group = lnv_r2d_text_push_group_(c, bounds);
    }
    if (outlined && (d->parts & LNV_R2D_TEXT_OUTLINE) != 0u) r2d_tex_outline(&t);
    if ((d->parts & LNV_R2D_TEXT_FILL) != 0u && c->error == LNV_OK) r2d_tex_fill(&t);
    if (group) lnv_canvas_pop(c);
}

void lnv_canvas_draw_text_layout_ex(LnvCanvas *canvas, const LnvTextLayout *layout, LnvVec2 origin, const LnvTextDrawDesc *desc)
{
    LnvR2dTextDraw_ d;
    if (desc == NULL) {
        lnv_canvas_draw_text_layout(canvas, layout, origin);
        return;
    }
    if (!lnv_r2d_canvas_usable_(canvas)) return;
    if (desc->size < (uint32_t)sizeof(LnvTextDrawDesc)) {
        lnv_r2d_canvas_fail_(canvas, LNV_ERR_INVALID_ARGUMENT, "lnv_canvas_draw_text_layout_ex: desc->size %u is too small", (unsigned)desc->size);
        return;
    }
    memset(&d, 0, sizeof(d));
    d.parts = LNV_R2D_TEXT_ALL;
    d.fill = desc->fill;
    d.paint = desc->paint;
    d.outline = desc->outline;
    d.outline_width = desc->outline_width;
    d.change = desc->change;
    d.user = desc->user;
    lnv_r2d_draw_text_ex_(canvas, layout, origin, &d);
}
