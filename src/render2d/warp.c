/*
 * Lunivect Render2D - lnv_canvas_push_warp_layer: a layer that is tilted or bent before it is put on the canvas (RFC-0053 §2).
 * SPDX-License-Identifier: MIT
 *
 * The layer is an ordinary one that is recorded flat, in a place of its own: neither the clip nor the edge of the canvas may cut off
 * what comes into sight only when it is tilted. At lnv_canvas_pop the function here that the entry of the stack names draws it with
 * shaders/render2d_warp.hlsl. Below the layer lies the transform of the caller on the stack.
 */
#include "render2d_internal.h"
#include "shaders/generated/render2d_warp.h"

static const char r2d_warp_fn[] = "lnv_canvas_push_warp_layer";

/* Rows of the record behind the paint; the same numbers are in the shader. */
#define R2D_WARP_X LNV_R2D_FX_PAINT_ROWS
#define R2D_WARP_Y (R2D_WARP_X + 1u)
#define R2D_WARP_W (R2D_WARP_X + 2u)
#define R2D_WARP_TEX (R2D_WARP_X + 3u)
#define R2D_WARP_LIMIT (R2D_WARP_X + 4u)
#define R2D_WARP_AREA (R2D_WARP_X + 5u)
#define R2D_WARP_GRID (R2D_WARP_X + 6u)
#define R2D_WARP_ROWS (R2D_WARP_X + 7u)

#define R2D_WARP_NEAR 0.01f                /* WARP_NEAR in the shader */
#define R2D_WARP_STEPS 4u                  /* small quads in each direction of a cell that is no parallelogram */
#define R2D_WARP_MARGIN 1024u              /* pixels around the layer for what its filters add */

typedef struct R2dWarp_ {
    float h[9];                            /* row by row: (x, y, 1) of the layer -> pixels of the pass around it times w, w */
    const LnvVec2 *points;                 /* columns * rows, or NULL: evenly over `bounds` */
    uint32_t columns, rows;
    uint32_t flags;
    LnvRect bounds;
    float width, height;                   /* of the bounds in the layer's texture, not always whole pixels */
    float margin;
    float at[2];                           /* where they begin there: `margin`, and less than a pixel more */
    bool mirrored;                         /* by the canvas around it */
} R2dWarp_;

/* An instance: a cell. */
typedef struct R2dWarpCell_ {
    LnvVec2 corner[4];                     /* top left, top right, bottom left, bottom right */
    float cell[4];
} R2dWarpCell_;

static LnvVec2 r2d_warp_point(const R2dWarp_ *w, uint32_t x, uint32_t y)
{
    if (w->points != NULL) return w->points[y * w->columns + x];
    return lnv_vec2(x == 0u ? w->bounds.x : w->bounds.x + w->bounds.w, y == 0u ? w->bounds.y : w->bounds.y + w->bounds.h);
}

static void r2d_warp_project(const float h[9], float x, float y, float one, float out[3])
{
    uint32_t i;
    for (i = 0u; i < 3u; ++i) out[i] = h[i * 3u] * x + h[i * 3u + 1u] * y + h[i * 3u + 2u] * one;
}

/* How many pixels of the canvas a unit of the layer has where it is largest, `box` around all of it in pixels of the pass. False: there
 * is nothing in front of the eye. */
static bool r2d_warp_measure(const R2dWarp_ *w, float *out_scale, float box[4])
{
    const float du = w->bounds.w / (float)(w->columns - 1u), dv = w->bounds.h / (float)(w->rows - 1u);
    float scale = 0.0f;
    bool behind = false, seen = false;
    uint32_t x, y, k;
    box[0] = box[1] = INFINITY;
    box[2] = box[3] = -INFINITY;
    for (y = 0u; y < w->rows; ++y) {
        for (x = 0u; x < w->columns; ++x) {
            LnvVec2 p = r2d_warp_point(w, x, y), n[2];
            float q[3];
            r2d_warp_project(w->h, p.x, p.y, 1.0f, q);
            if (!(q[2] > R2D_WARP_NEAR)) {   /* also NaN */
                behind = true;
                continue;
            }
            seen = true;
            q[0] /= q[2];
            q[1] /= q[2];
            box[0] = fminf(box[0], q[0]);
            box[1] = fminf(box[1], q[1]);
            box[2] = fmaxf(box[2], q[0]);
            box[3] = fmaxf(box[3], q[1]);
            n[0] = r2d_warp_point(w, x > 0u ? x - 1u : 1u, y);
            n[1] = r2d_warp_point(w, x, y > 0u ? y - 1u : 1u);
            for (k = 0u; k < 2u; ++k) {
                float d[3];
                r2d_warp_project(w->h, n[k].x - p.x, n[k].y - p.y, 0.0f, d);
                scale = fmaxf(scale, hypotf(d[0] - q[0] * d[2], d[1] - q[1] * d[2]) / (q[2] * (k == 0u ? du : dv)));
            }
        }
    }
    if (behind) {   /* a part of it reaches as far as there is anything */
        box[0] = box[1] = -INFINITY;
        box[2] = box[3] = INFINITY;
    }
    *out_scale = scale;
    return seen && isfinite(scale);
}

/* How far into a pixel the bounds begin, along x (0) or y (1) of the layer. If it lies flat its pixels are put on those of the canvas, and it
 * is as sharp as an ordinary layer. 0 for all others: what is in it would shift against its pixels while it turns. */
static float r2d_warp_phase(const R2dWarp_ *w, uint32_t axis)
{
    const float *h = w->h;
    const bool same = h[1] == 0.0f && h[3] == 0.0f, turned = h[0] == 0.0f && h[4] == 0.0f;
    const uint32_t to = same ? axis : 1u - axis;
    float q[3], at;
    if (h[6] != 0.0f || h[7] != 0.0f || !(h[8] > 0.0f) || !(same || turned)) return 0.0f;
    r2d_warp_project(h, w->bounds.x, w->bounds.y, 1.0f, q);
    at = h[to * 3u + axis] < 0.0f ? -q[to] / q[2] : q[to] / q[2];
    at -= floorf(at);
    return at > 0.002f && at < 0.998f ? at : 0.0f;
}

/* The LnvR2dComposite_ of the layer. */
static void r2d_warp_composite(LnvCanvas *c, const LnvR2dStackEntry_ *e, const LnvR2dPass_ *layer, const LnvR2dBox_ *box, const float uv[4])
{
    const R2dWarp_ *w = (const R2dWarp_ *)e->u.layer.data;
    LnvRender2D *r = c->r2d;
    LnvCanvasPaint paint = lnv_canvas_paint_solid(lnv_color8(255u, 255u, 255u, 255u));
    LnvR2dFxStyle_ style;
    LnvR2dShaderRec_ *shader;
    LnvR2dDrawItem_ item;
    LnvGpuShaderDesc sd;
    LnvGpuTransient mem;
    R2dWarpCell_ *dst;
    LnvResult res;
    float bw = (float)(box->x1 - box->x0), bh = (float)(box->y1 - box->y0), sx = (uv[2] - uv[0]) / bw, sy = (uv[3] - uv[1]) / bh;
    float x0 = (float)(box->x0 - c->pass_origin_x) - w->at[0], y0 = (float)(box->y0 - c->pass_origin_y) - w->at[1], scale;
    uint32_t cells = (w->columns - 1u) * (w->rows - 1u), x, y, i, index = 0u, steps = w->points != NULL ? R2D_WARP_STEPS : 1u;
    const float opacity = c->opacity;
    bool ok;

    if (layer == NULL) return;
    c->opacity = e->u.layer.composite_opacity;   /* lnv_r2d_fx_paint_ and lnv_r2d_fx_push_ take them from the canvas */
    c->blend = e->u.layer.composite_blend;
    paint.flags = LNV_CANVAS_PAINT_NO_DITHER;
    memset(&item, 0, sizeof(item));
    if (!lnv_r2d_fx_paint_(c, &paint, r2d_warp_fn, &style) || !r2d_warp_measure(w, &scale, item.inst.quad) ||
        lnv_r2d_fx_(c, r2d_warp_fn) == NULL) {
        goto done;
    }
    ok = lnv_shader_render2d_warp_ps_warp(r->caps.shader_format, &sd);
    shader = lnv_r2d_fx_shader_(c, LNV_R2D_FX_WARP, ok, &sd, "render2d.warp", r2d_warp_fn);
    if (shader == NULL) goto done;
    ok = lnv_shader_render2d_warp_vs_warp(r->caps.shader_format, &sd);
    if (!lnv_r2d_fx_vertex_shader_(c, shader, ok, &sd, r2d_warp_fn)) goto done;
    shader->attr_count = (uint32_t)(sizeof(R2dWarpCell_) / 16u);

    style.rows = R2D_WARP_ROWS;
    for (i = 0u; i < 3u; ++i) memcpy(style.row[R2D_WARP_X + i], &w->h[i * 3u], 3u * sizeof(float));
    if ((w->flags & LNV_CANVAS_WARP_HIDE_BACK) != 0u) {
        const float *h = w->h;
        float det = h[0] * (h[4] * h[8] - h[5] * h[7]) - h[1] * (h[3] * h[8] - h[5] * h[6]) + h[2] * (h[3] * h[7] - h[4] * h[6]);
        style.row[R2D_WARP_W][3] = (det < 0.0f) != w->mirrored ? -1.0f : 1.0f;   /* a mirror shows the same side */
    }
    /* u = 0..1 is width pixels of the texture. */
    style.row[R2D_WARP_TEX][0] = w->width * sx;
    style.row[R2D_WARP_TEX][1] = w->height * sy;
    style.row[R2D_WARP_TEX][2] = uv[0] - x0 * sx;
    style.row[R2D_WARP_TEX][3] = uv[1] - y0 * sy;
    style.row[R2D_WARP_LIMIT][0] = uv[0] + 0.5f / (float)layer->tex_w;
    style.row[R2D_WARP_LIMIT][1] = uv[1] + 0.5f / (float)layer->tex_h;
    style.row[R2D_WARP_LIMIT][2] = uv[2] - 0.5f / (float)layer->tex_w;
    style.row[R2D_WARP_LIMIT][3] = uv[3] - 0.5f / (float)layer->tex_h;
    style.row[R2D_WARP_AREA][0] = x0 / w->width;
    style.row[R2D_WARP_AREA][1] = y0 / w->height;
    style.row[R2D_WARP_AREA][2] = (x0 + bw) / w->width;
    style.row[R2D_WARP_AREA][3] = (y0 + bh) / w->height;
    style.row[R2D_WARP_GRID][0] = (float)layer->tex_w;
    style.row[R2D_WARP_GRID][1] = (float)layer->tex_h;
    style.row[R2D_WARP_GRID][2] = (float)(w->columns - 1u);
    style.row[R2D_WARP_GRID][3] = (float)(w->rows - 1u);
    if (!lnv_r2d_fx_style_(c, &style, r2d_warp_fn, &item, &index)) goto done;

    res = lnv_gpu_frame_alloc(r->device, (uint64_t)cells * sizeof(*dst), 16u, &mem);
    if (res != LNV_OK) {
        lnv_r2d_canvas_fail_(c, res, "%s: no memory for the cells", r2d_warp_fn);
        goto done;
    }
    r->pending_upload_bytes_for_pass += (uint64_t)cells * sizeof(*dst);
    dst = (R2dWarpCell_ *)mem.data;
    for (y = 0u; y + 1u < w->rows; ++y) {
        for (x = 0u; x + 1u < w->columns; ++x, ++dst) {
            for (i = 0u; i < 4u; ++i) dst->corner[i] = r2d_warp_point(w, x + (i & 1u), y + (i >> 1));
            dst->cell[0] = (float)x;
            dst->cell[1] = (float)y;
            dst->cell[2] = (float)steps;
            dst->cell[3] = (float)index;
        }
    }
    item.custom_shader = shader;
    item.draw_kind = LNV_R2D_DRAW_RUN;
    item.extra_tex_id = layer->tex.id;
    item.fx.inst_buf = mem.buffer.id;
    item.fx.inst_off = mem.offset;
    item.fx.inst_count = cells;
    item.fx.vert_count = (2u * steps + 8u) * (steps + 2u);
    /* What a replay asks (r2d_replay_sees): the box in the canvas; what the filters add can be anywhere. */
    item.inst.quad[0] = w->margin > 0.0f ? 0.0f : lnv_clampf(item.inst.quad[0] - 3.0f, 0.0f, (float)c->pass_w);
    item.inst.quad[1] = w->margin > 0.0f ? 0.0f : lnv_clampf(item.inst.quad[1] - 3.0f, 0.0f, (float)c->pass_h);
    item.inst.quad[2] = w->margin > 0.0f ? (float)c->pass_w : lnv_clampf(item.inst.quad[2] + 3.0f, 0.0f, (float)c->pass_w);
    item.inst.quad[3] = w->margin > 0.0f ? (float)c->pass_h : lnv_clampf(item.inst.quad[3] + 3.0f, 0.0f, (float)c->pass_h);
    item.inst.xform_m[0] = 1.0f;
    lnv_r2d_fx_push_(c, &item, r2d_warp_fn);
done:
    c->opacity = opacity;
    c->blend = e->u.layer.prev_blend;
}

/* The layer, and the transform below it. */
static void r2d_warp_pop(LnvCanvas *c)
{
    c->stack[c->stack_depth - 1u].u.layer.pop = NULL;
    lnv_canvas_pop(c);
    lnv_canvas_pop(c);
}

/* The matrices of the warp and of the canvas in one: (x, y, 1) -> (pixels of the pass times w, w), with w = 1 in the middle. False: it is
 * behind the eye, or too large for float. */
static bool r2d_warp_matrix(const LnvMat3 *phys, const LnvMat4 *m, LnvRect b, float h[9])
{
    static const float k_flat[9] = {1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f};
    float a[9], q[3], most = 0.0f;
    uint32_t i;
    memcpy(a, k_flat, sizeof(a));
    if (m != NULL) {
        for (i = 0u; i < 3u; ++i) {   /* rows x, y and w; columns x, y and 1 */
            const uint32_t row = i == 2u ? 3u : i;
            a[i * 3u] = m->m[row];
            a[i * 3u + 1u] = m->m[4u + row];
            a[i * 3u + 2u] = m->m[12u + row];
        }
    }
    for (i = 0u; i < 3u; ++i) {
        h[i] = phys->m[0] * a[i] + phys->m[3] * a[3u + i] + phys->m[6] * a[6u + i];
        h[3u + i] = phys->m[1] * a[i] + phys->m[4] * a[3u + i] + phys->m[7] * a[6u + i];
        h[6u + i] = a[6u + i];
    }
    r2d_warp_project(h, b.x + 0.5f * b.w, b.y + 0.5f * b.h, 1.0f, q);
    for (i = 0u; i < 4u; ++i) {
        float corner[3];
        r2d_warp_project(h, b.x + ((i & 1u) != 0u ? b.w : 0.0f), b.y + ((i & 2u) != 0u ? b.h : 0.0f), 1.0f, corner);
        most = fmaxf(most, corner[2]);
    }
    if (!(q[2] > 1e-6f * most)) q[2] = most;   /* the middle is behind the eye, a corner is not */
    if (!(q[2] > 0.0f)) return false;
    for (i = 0u; i < 9u; ++i) {
        h[i] /= q[2];
        if (!isfinite(h[i])) return false;
    }
    return true;
}

/* How large the layer is drawn: in steps, so that text in a card that is turning is not made anew in every frame. */
static float r2d_warp_level(float ratio)
{
    static const float k_levels[4] = {0.25f, 0.5f, 1.0f, 1.5f};
    uint32_t i;
    for (i = 0u; i < 4u; ++i) {
        if (ratio <= k_levels[i] * 1.1f) return k_levels[i];
    }
    return 2.0f;
}

static bool r2d_warp_finite(const LnvCanvasWarp *warp, const LnvCanvasLayer *layer)
{
    bool ok = isfinite(layer->bounds.x) && isfinite(layer->bounds.y) && isfinite(layer->bounds.w) && isfinite(layer->bounds.h);
    uint32_t i;
    for (i = 0u; warp->matrix != NULL && i < 16u; ++i) ok = ok && isfinite(warp->matrix->m[i]);
    for (i = 0u; warp->points != NULL && i < warp->columns * warp->rows; ++i) ok = ok && isfinite(warp->points[i].x) && isfinite(warp->points[i].y);
    return ok;
}

static void r2d_push_warp_layer(LnvCanvas *c, const LnvCanvasLayer *layer, const LnvCanvasWarp *warp)
{
    LnvRender2D *r = c->r2d;
    LnvCanvasLayer copy = lnv_canvas_layer_default();
    LnvMat3 phys, flat = lnv_mat3_identity();
    LnvR2dStackEntry_ *e;
    R2dWarp_ *w;
    float scale = 0.0f, base, box[4], room, limit;
    uint32_t scissor[4], pass_w, pass_h, depth;
    bool empty, seen;

    if (layer == NULL || !LNV_DESC_HAS(layer, LnvCanvasLayer, blend) || warp == NULL || !LNV_DESC_HAS(warp, LnvCanvasWarp, flags)) {
        lnv_r2d_canvas_fail_(c, LNV_ERR_INVALID_ARGUMENT, "%s: layer or warp is NULL, or its size is too small", r2d_warp_fn);
        return;
    }
    if (warp->points != NULL && (warp->columns < 2u || warp->rows < 2u || warp->columns > LNV_CANVAS_MAX_WARP_POINTS || warp->rows > LNV_CANVAS_MAX_WARP_POINTS)) {
        lnv_r2d_canvas_fail_(c, LNV_ERR_INVALID_ARGUMENT, "%s: not 2 to %u columns and rows", r2d_warp_fn, (unsigned)LNV_CANVAS_MAX_WARP_POINTS);
        return;
    }
    if (!(layer->bounds.w > 0.0f && layer->bounds.h > 0.0f) || (warp->flags & ~LNV_CANVAS_WARP_HIDE_BACK) != 0u || !r2d_warp_finite(warp, layer)) {
        lnv_r2d_canvas_fail_(c, LNV_ERR_INVALID_ARGUMENT, "%s: empty bounds, unknown flags, or a number that is not finite", r2d_warp_fn);
        return;
    }
    memcpy(&copy, layer, layer->size < sizeof(copy) ? layer->size : sizeof(copy));
    copy.size = (uint32_t)sizeof(copy);
    w = (R2dWarp_ *)lnv_arena_alloc(&r->frame_arena, sizeof(*w), LNV_R2D_ALIGNOF(R2dWarp_));
    if (w == NULL) {
        lnv_r2d_canvas_fail_(c, LNV_ERR_OUT_OF_MEMORY, "%s: out of memory", r2d_warp_fn);
        return;
    }
    memset(w, 0, sizeof(*w));
    w->bounds = layer->bounds;
    w->flags = warp->flags;
    w->columns = w->rows = 2u;
    if (warp->points != NULL) {
        const size_t bytes = (size_t)warp->columns * warp->rows * sizeof(LnvVec2);
        LnvVec2 *points = (LnvVec2 *)lnv_arena_alloc(&r->frame_arena, bytes, LNV_R2D_ALIGNOF(LnvVec2));
        if (points == NULL) {
            lnv_r2d_canvas_fail_(c, LNV_ERR_OUT_OF_MEMORY, "%s: out of memory", r2d_warp_fn);
            return;
        }
        memcpy(points, warp->points, bytes);
        w->points = points;
        w->columns = warp->columns;
        w->rows = warp->rows;
    }

    phys = lnv_r2d_canvas_phys_transform_(c);
    base = sqrtf(fabsf(phys.m[0] * phys.m[4] - phys.m[1] * phys.m[3]));
    seen = !c->scissor_empty && r2d_warp_matrix(&phys, warp->matrix, w->bounds, w->h) && r2d_warp_measure(w, &scale, box) && isfinite(base) && base > 0.0f;
    if (seen && copy.filter_count > 0u) {
        w->margin = (float)R2D_WARP_MARGIN;
    } else if (seen) {
        const float x0 = (float)c->scissor[0] - 3.0f, y0 = (float)c->scissor[1] - 3.0f;
        seen = box[2] > x0 && box[3] > y0 && box[0] < x0 + (float)c->scissor[2] + 6.0f && box[1] < y0 + (float)c->scissor[3] + 6.0f;
    }
    if (seen) {
        scale = base * r2d_warp_level(scale / base);
        limit = (float)r->caps.max_texture_2d;
        room = w->bounds.w > w->bounds.h ? w->bounds.w : w->bounds.h;
        if (scale * room > limit - 2.0f) scale = (limit - 2.0f) / room;
        /* Nor more than 64 MB, or four canvases: a picture that is shown at 16 times its size would take a gigabyte in every frame. */
        limit = 2.0f * sqrtf((float)c->pass_w * (float)c->pass_h);
        if (limit < 4096.0f) limit = 4096.0f;
        limit /= sqrtf(w->bounds.w) * sqrtf(w->bounds.h);
        if (scale > limit) scale = limit;
        w->width = w->bounds.w * scale;
        w->height = w->bounds.h * scale;
        w->mirrored = phys.m[0] * phys.m[4] - phys.m[1] * phys.m[3] < 0.0f;
        w->at[0] = w->margin + r2d_warp_phase(w, 0u);
        w->at[1] = w->margin + r2d_warp_phase(w, 1u);
        flat.m[0] = flat.m[4] = scale / c->content_scale;
        flat.m[6] = (w->at[0] + (float)c->pass_origin_x) / c->content_scale - flat.m[0] * w->bounds.x;
        flat.m[7] = (w->at[1] + (float)c->pass_origin_y) / c->content_scale - flat.m[4] * w->bounds.y;
    }

    lnv_canvas_push_transform(c, &flat);   /* its entry keeps the one of the caller */
    if (!lnv_r2d_canvas_usable_(c)) return;
    if (seen) c->transform = flat;
    /* While the layer is made, the canvas is as large as the layer and what is around it. */
    memcpy(scissor, c->scissor, sizeof(scissor));
    empty = c->scissor_empty;
    pass_w = c->pass_w;
    pass_h = c->pass_h;
    c->scissor_empty = !seen;
    c->scissor[0] = c->scissor[1] = 0u;
    c->scissor[2] = c->pass_w = seen ? (uint32_t)(fmaxf(ceilf(w->at[0] + w->width - 0.01f), 1.0f) + w->margin) : 0u;
    c->scissor[3] = c->pass_h = seen ? (uint32_t)(fmaxf(ceilf(w->at[1] + w->height - 0.01f), 1.0f) + w->margin) : 0u;
    depth = c->stack_depth;
    lnv_canvas_push_layer(c, &copy);
    if (c->error != LNV_OK || c->stack_depth == depth) {
        memcpy(c->scissor, scissor, sizeof(scissor));
        c->scissor_empty = empty;
        c->pass_w = pass_w;
        c->pass_h = pass_h;
        return;
    }
    e = &c->stack[c->stack_depth - 1u];
    e->u.layer.prev_pass_w = pass_w;
    e->u.layer.prev_pass_h = pass_h;
    memcpy(e->u.layer.prev_scissor, scissor, sizeof(scissor));
    e->u.layer.prev_scissor_empty = empty;
    e->u.layer.composite = r2d_warp_composite;
    e->u.layer.data = w;
    e->u.layer.pop = r2d_warp_pop;
}

void lnv_canvas_push_warp_layer(LnvCanvas *c, const LnvCanvasLayer *layer, const LnvCanvasWarp *warp)
{
    LnvR2dPushMark_ mark;
    if (!lnv_r2d_push_begin_(c, &mark)) return;
    r2d_push_warp_layer(c, layer, warp);
    lnv_r2d_push_end_(c, mark);
}

/* ---- Matrices -------------------------------------------------------------------------------- */

LnvMat4 lnv_mat4_tilt(LnvVec2 center, float x, float y, float distance)
{
    const float sx = sinf(x), kx = cosf(x), sy = sinf(y), ky = cosf(y);
    const float per = distance > 0.0f && isfinite(distance) ? -1.0f / distance : 0.0f;
    float rows[4][3];                      /* of the turned place, for x, y and z of a point around `center` */
    LnvMat4 m;
    uint32_t i;
    rows[0][0] = ky;       rows[0][1] = 0.0f; rows[0][2] = sy;
    rows[1][0] = sx * sy;  rows[1][1] = kx;   rows[1][2] = -sx * ky;
    rows[2][0] = -kx * sy; rows[2][1] = sx;   rows[2][2] = kx * ky;
    for (i = 0u; i < 3u; ++i) {
        rows[3][i] = rows[2][i] * per;     /* w = 1 - z / distance */
        rows[0][i] += center.x * rows[3][i];
        rows[1][i] += center.y * rows[3][i];
        m.m[i * 4u] = rows[0][i];
        m.m[i * 4u + 1u] = rows[1][i];
        m.m[i * 4u + 2u] = rows[2][i];
        m.m[i * 4u + 3u] = rows[3][i];
    }
    m.m[12] = center.x - rows[0][0] * center.x - rows[0][1] * center.y;
    m.m[13] = center.y - rows[1][0] * center.x - rows[1][1] * center.y;
    m.m[14] = -rows[2][0] * center.x - rows[2][1] * center.y;
    m.m[15] = 1.0f - rows[3][0] * center.x - rows[3][1] * center.y;
    return m;
}

bool lnv_mat4_from_corners(LnvRect rect, const LnvVec2 corners[4], LnvMat4 *out)
{
    double turn[4], big = 0.0, g, k, det, x[4], y[4], a[3], b[3], w[3];
    uint32_t i;
    if (out == NULL) return false;
    *out = lnv_mat4_identity();
    if (corners == NULL || !(rect.w > 0.0f && rect.h > 0.0f) || !isfinite(rect.x) || !isfinite(rect.y) || !isfinite(rect.w) || !isfinite(rect.h)) return false;
    for (i = 0u; i < 4u; ++i) {
        x[i] = corners[i].x;
        y[i] = corners[i].y;
        if (!isfinite(x[i]) || !isfinite(y[i])) return false;
    }
    for (i = 0u; i < 4u; ++i) {
        const uint32_t n = (i + 1u) & 3u, o = (i + 2u) & 3u;
        turn[i] = (x[n] - x[i]) * (y[o] - y[n]) - (y[n] - y[i]) * (x[o] - x[n]);
        big = fmax(big, fabs(turn[i]));
    }
    for (i = 0u; i < 4u; ++i) {
        if (!(turn[i] * (turn[0] > 0.0 ? 1.0 : -1.0) > 1e-6 * big)) return false;
    }
    /* The unit square to the corners (Heckbert), then the rectangle to the unit square. */
    det = (x[1] - x[2]) * (y[3] - y[2]) - (x[3] - x[2]) * (y[1] - y[2]);
    a[2] = x[0] - x[1] + x[2] - x[3];
    b[2] = y[0] - y[1] + y[2] - y[3];
    g = (a[2] * (y[3] - y[2]) - (x[3] - x[2]) * b[2]) / det;
    k = ((x[1] - x[2]) * b[2] - a[2] * (y[1] - y[2])) / det;
    a[0] = (x[1] - x[0] + g * x[1]) / rect.w;
    a[1] = (x[3] - x[0] + k * x[3]) / rect.h;
    b[0] = (y[1] - y[0] + g * y[1]) / rect.w;
    b[1] = (y[3] - y[0] + k * y[3]) / rect.h;
    w[0] = g / rect.w;
    w[1] = k / rect.h;
    a[2] = x[0] - a[0] * rect.x - a[1] * rect.y;
    b[2] = y[0] - b[0] * rect.x - b[1] * rect.y;
    w[2] = 1.0 - w[0] * rect.x - w[1] * rect.y;
    for (i = 0u; i < 3u; ++i) {
        const uint32_t col = i == 2u ? 12u : i * 4u;
        out->m[col] = (float)a[i];
        out->m[col + 1u] = (float)b[i];
        out->m[col + 2u] = 0.0f;
        out->m[col + 3u] = (float)w[i];
    }
    return true;
}
