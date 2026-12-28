/*
 * Lunivect Render2D - canvas state stack, validation, pixel snapping and SDF primitive emitters.
 * SPDX-License-Identifier: MIT
 */
#include "render2d_internal.h"

/* ---- Validation helpers ---------------------------------------------------------------------- */

static bool r2d_usable(LnvCanvas *c)
{
    return c != NULL && c->r2d != NULL && c->r2d->canvas_open && c == &c->r2d->canvas && c->error == LNV_OK && c->lost_depth == 0u;
}

static bool r2d_finite_f(float v)
{
    return isfinite(v) != 0;
}

static bool r2d_finite_vec2(LnvVec2 v)
{
    return r2d_finite_f(v.x) && r2d_finite_f(v.y);
}

static bool r2d_finite_rect(LnvRect r)
{
    return r2d_finite_f(r.x) && r2d_finite_f(r.y) && r2d_finite_f(r.w) && r2d_finite_f(r.h);
}

static bool r2d_finite_radii(LnvCornerRadii r)
{
    return r2d_finite_f(r.top_left) && r2d_finite_f(r.top_right) &&
           r2d_finite_f(r.bottom_right) && r2d_finite_f(r.bottom_left);
}

static bool r2d_validate_paint(LnvCanvas *c, const LnvPaint *paint, const char *fn)
{
    LnvPaintKind kind;
    uint32_t i;
    if (paint == NULL) {
        lnv_r2d_canvas_fail_(c, LNV_ERR_INVALID_ARGUMENT, "%s: paint is NULL", fn);
        return false;
    }
    kind = LNV_R2D_PAINT_KIND_(paint);
    if (kind > LNV_PAINT_CONIC_GRADIENT) {
        lnv_r2d_canvas_fail_(c, LNV_ERR_INVALID_ARGUMENT, "%s: unknown paint kind %u", fn, (unsigned)paint->kind);
        return false;
    }
    if (kind == LNV_PAINT_SOLID) {
        return true;
    }
    if (paint->stops == NULL || paint->stop_count < 2u || paint->stop_count > LNV_CANVAS_MAX_GRADIENT_STOPS) {
        lnv_r2d_canvas_fail_(c, LNV_ERR_INVALID_ARGUMENT,
                             "%s: gradient needs 2..%u stops", fn, (unsigned)LNV_CANVAS_MAX_GRADIENT_STOPS);
        return false;
    }
    if (paint->spread > LNV_GRADIENT_REFLECT) {
        lnv_r2d_canvas_fail_(c, LNV_ERR_INVALID_ARGUMENT, "%s: unknown gradient spread %u", fn,
                             (unsigned)paint->spread);
        return false;
    }
    for (i = 0u; i < paint->stop_count; ++i) {
        float off = lnv_r2d_stop_(paint, i)->offset;
        if (!r2d_finite_f(off) || off < 0.0f || off > 1.0f) {
            lnv_r2d_canvas_fail_(c, LNV_ERR_INVALID_ARGUMENT, "%s: gradient stop %u offset out of [0,1]", fn,
                                 (unsigned)i);
            return false;
        }
        if (i > 0u && off < lnv_r2d_stop_(paint, i - 1u)->offset) {
            lnv_r2d_canvas_fail_(c, LNV_ERR_INVALID_ARGUMENT, "%s: gradient stop offsets must be ascending", fn);
            return false;
        }
    }
    if (kind == LNV_PAINT_LINEAR_GRADIENT) {
        if (!r2d_finite_vec2(paint->p0) || !r2d_finite_vec2(paint->p1)) {
            lnv_r2d_canvas_fail_(c, LNV_ERR_INVALID_ARGUMENT, "%s: linear gradient endpoints must be finite", fn);
            return false;
        }
    } else if (kind == LNV_PAINT_RADIAL_GRADIENT) {
        if (!r2d_finite_vec2(paint->p0) || !r2d_finite_f(paint->radius) || paint->radius <= 0.0f) {
            lnv_r2d_canvas_fail_(c, LNV_ERR_INVALID_ARGUMENT, "%s: radial gradient needs finite center and radius > 0",
                                 fn);
            return false;
        }
    } else if (kind == LNV_PAINT_CONIC_GRADIENT) {
        if (!r2d_finite_vec2(paint->p0) || !r2d_finite_f(paint->angle)) {
            lnv_r2d_canvas_fail_(c, LNV_ERR_INVALID_ARGUMENT, "%s: conic gradient needs finite center and angle", fn);
            return false;
        }
    }
    return true;
}

static bool r2d_validate_stroke(LnvCanvas *c, const LnvStroke *stroke, const char *fn)
{
    if (stroke == NULL) {
        lnv_r2d_canvas_fail_(c, LNV_ERR_INVALID_ARGUMENT, "%s: stroke is NULL", fn);
        return false;
    }
    if (!r2d_finite_f(stroke->width) || stroke->width <= 0.0f) {
        lnv_r2d_canvas_fail_(c, LNV_ERR_INVALID_ARGUMENT, "%s: stroke width must be finite and > 0", fn);
        return false;
    }
    if (stroke->align > LNV_STROKE_OUTSIDE || stroke->cap > LNV_STROKE_CAP_SQUARE ||
        stroke->join > LNV_STROKE_JOIN_BEVEL) {
        lnv_r2d_canvas_fail_(c, LNV_ERR_INVALID_ARGUMENT, "%s: invalid stroke enum", fn);
        return false;
    }
    if (!r2d_finite_f(stroke->miter_limit) || stroke->miter_limit < 0.0f) {
        lnv_r2d_canvas_fail_(c, LNV_ERR_INVALID_ARGUMENT, "%s: stroke miter_limit must be finite and >= 0", fn);
        return false;
    }
    return true;
}

/* ---- Transform & geometry math --------------------------------------------------------------- */

static bool r2d_is_axis_aligned_positive(const LnvMat3 *m)
{
    return fabsf(m->m[1]) < 1e-6f && fabsf(m->m[3]) < 1e-6f && m->m[0] > 0.0f && m->m[4] > 0.0f;
}

static bool r2d_is_axis_aligned_any(const LnvMat3 *m)
{
    return fabsf(m->m[1]) < 1e-6f && fabsf(m->m[3]) < 1e-6f && fabsf(m->m[0]) > 1e-7f && fabsf(m->m[4]) > 1e-7f;
}

static LnvMat3 r2d_phys_transform(const LnvCanvas *c)
{
    LnvMat3 m = c->transform;
    float s = c->content_scale;
    m.m[0] *= s; m.m[1] *= s;
    m.m[3] *= s; m.m[4] *= s;
    m.m[6] = m.m[6] * s - (float)c->pass_origin_x;
    m.m[7] = m.m[7] * s - (float)c->pass_origin_y;
    return m;
}

static LnvCornerRadii r2d_clamp_radii(LnvCornerRadii r, float w, float h)
{
    float f = 1.0f;
    if (r.top_left < 0.0f) r.top_left = 0.0f;
    if (r.top_right < 0.0f) r.top_right = 0.0f;
    if (r.bottom_right < 0.0f) r.bottom_right = 0.0f;
    if (r.bottom_left < 0.0f) r.bottom_left = 0.0f;
    if (w <= 0.0f || h <= 0.0f) {
        return lnv_corner_radii(0.0f);
    }
    if (r.top_left + r.top_right > w) {
        float s = w / (r.top_left + r.top_right);
        if (s < f) f = s;
    }
    if (r.bottom_left + r.bottom_right > w) {
        float s = w / (r.bottom_left + r.bottom_right);
        if (s < f) f = s;
    }
    if (r.top_left + r.bottom_left > h) {
        float s = h / (r.top_left + r.bottom_left);
        if (s < f) f = s;
    }
    if (r.top_right + r.bottom_right > h) {
        float s = h / (r.top_right + r.bottom_right);
        if (s < f) f = s;
    }
    if (f < 1.0f) {
        r.top_left *= f;
        r.top_right *= f;
        r.bottom_right *= f;
        r.bottom_left *= f;
    }
    return r;
}

static void r2d_aa_margin(const float xform_m[4], float pad_px, float *out_mx, float *out_my)
{
    float det = fabsf(xform_m[0] * xform_m[3] - xform_m[1] * xform_m[2]);
    if (det > 1e-10f) {
        float inv_x = sqrtf(xform_m[3] * xform_m[3] + xform_m[2] * xform_m[2]) / det;
        float inv_y = sqrtf(xform_m[0] * xform_m[0] + xform_m[1] * xform_m[1]) / det;
        *out_mx = pad_px * inv_x;
        *out_my = pad_px * inv_y;
    } else {
        *out_mx = pad_px;
        *out_my = pad_px;
    }
}

static void r2d_premul_color(LnvColor8 col, float opacity, float out[4])
{
    float a = ((float)col.a / 255.0f) * opacity;
    out[0] = ((float)col.r / 255.0f) * a;
    out[1] = ((float)col.g / 255.0f) * a;
    out[2] = ((float)col.b / 255.0f) * a;
    out[3] = a;
}

/* The curve of sRGB, for light that is less than 0 and more than 1 too. */
static float r2d_encode(float x)
{
    const float e = lnv_linear_to_srgb(lnv_minf(fabsf(x), 4096.0f));
    return x < 0.0f ? -e : e;
}

/* How bright, in times white. In Display P3: a saturated colour has more than 1 of red in sRGB without being brighter than white. */
static float r2d_light(LnvColor w)
{
    const float r = 0.82246197f * w.r + 0.17753803f * w.g, g = 0.03319420f * w.r + 0.96680580f * w.g;
    const float b = 0.01708263f * w.r + 0.07239744f * w.g + 0.91051993f * w.b;
    return lnv_maxf(r, lnv_maxf(g, b));
}

void lnv_r2d_paint_color_(LnvCanvas *c, const LnvPaint *paint, uint32_t stop, float opacity, float out[4])
{
    const LnvGradientStop *s = stop != LNV_R2D_PAINT_ITSELF_ ? lnv_r2d_stop_(paint, stop) : NULL;
    LnvColor w;
    float a, light, k = 1.0f;
    if ((paint->kind & LNV_PAINT_WIDE) == 0u || !c->extended) {
        r2d_premul_color(s != NULL ? s->color : paint->color, opacity, out);
        return;
    }
    if (s != NULL) {
        w = ((const LnvWideStop *)(const void *)s)->color;
    } else {
        w.r = paint->p0.x;
        w.g = paint->p0.y;
        w.b = paint->p1.x;
        w.a = paint->p1.y;
    }
    if (!isfinite(w.r)) w.r = 0.0f;
    if (!isfinite(w.g)) w.g = 0.0f;
    if (!isfinite(w.b)) w.b = 0.0f;
    a = isfinite(w.a) ? lnv_clampf(w.a, 0.0f, 1.0f) * opacity : 0.0f;
    light = lnv_minf(r2d_light(w), 1e6f);
    if (a > 0.0f && light > c->r2d->light) c->r2d->light = light;
    if (light > c->headroom) k = c->headroom / light;   /* the same colour, as bright as the screen can show it */
    out[0] = r2d_encode(w.r * k) * a;
    out[1] = r2d_encode(w.g * k) * a;
    out[2] = r2d_encode(w.b * k) * a;
    out[3] = a;
}

LnvPaint lnv_r2d_ink_(const LnvCanvas *c, LnvColor8 color)
{
    return c->ink != NULL ? *c->ink : lnv_paint_solid(color);
}

static void r2d_ink_color(LnvCanvas *c, LnvColor8 color, float out[4])
{
    const LnvPaint ink = lnv_r2d_ink_(c, color);
    lnv_r2d_paint_color_(c, &ink, LNV_R2D_PAINT_ITSELF_, c->opacity, out);
}

static float r2d_pack_rgb(LnvColor8 c)
{
    return (float)((uint32_t)c.r | (uint32_t)c.g << 8 | (uint32_t)c.b << 16);   /* 24 bits: exact in a float */
}

/* The table of gradients is full: only the first and the last colour. */
static void r2d_approximated_gradient(LnvRender2D *r)
{
    static const char text[] = "render2d: more gradients with other than two colours in a frame than LnvRender2DDesc.gradient_cache_size; the rest have only their first and last colour";
    r->pass_approximated_gradients++;
    if (lnv_r2d_is_news_(r, text)) lnv_context_log(r->ctx, LNV_LOG_WARN, "render2d", __FILE__, __LINE__, "%s", text);
}

/* Fill paint0/paint1/meta[1], and meta[2] of a gradient, for a paint whose coordinates are in DIP (`paint->p0/p1`).
 * `local_from_dip` maps DIP coordinates into the instance's local coordinate space. */
static bool r2d_fill_paint(LnvCanvas *c, const LnvPaint *paint, const LnvMat3 *local_from_dip,
                           float extra_conic_rot, LnvR2dInstance_ *inst)
{
    const LnvPaintKind kind = LNV_R2D_PAINT_KIND_(paint);
    if (kind == LNV_PAINT_SOLID) {
        lnv_r2d_paint_color_(c, paint, LNV_R2D_PAINT_ITSELF_, c->opacity, inst->paint0);
        inst->paint1[0] = 0.0f;
        inst->paint1[1] = 1.0f;
        inst->meta[1] = 0.0f;
        return true;
    }

    {
        const LnvGradientStop *first = lnv_r2d_stop_(paint, 0u), *last = lnv_r2d_stop_(paint, paint->stop_count - 1u);
        bool two = paint->stop_count == 2u && first->offset <= 0.0f && last->offset >= 1.0f &&
                   ((paint->kind & LNV_PAINT_WIDE) == 0u || !c->extended);
        uint32_t row = 0u;
        if (!two && lnv_r2d_grad_acquire_(c->r2d, paint, &row) != LNV_OK) {
            r2d_approximated_gradient(c->r2d);
            two = true;
        }
        if (two) {   /* nearly every gradient: the instance has room for two colours. The others share a table. */
            inst->paint1[0] = r2d_pack_rgb(first->color);
            inst->meta[2] = r2d_pack_rgb(last->color);
            inst->meta[1] = (float)(kind | paint->spread << 2 | 16u | (uint32_t)first->color.a << 5 | (uint32_t)last->color.a << 13);
        } else {
            inst->paint1[0] = ((float)row + 0.5f) / (float)c->r2d->grad_capacity;
            inst->meta[1] = (float)(kind | (paint->spread << 2));
        }
        inst->paint1[1] = c->opacity;

        if (kind == LNV_PAINT_LINEAR_GRADIENT) {
            LnvVec2 p0 = lnv_mat3_transform_point(*local_from_dip, paint->p0);
            LnvVec2 p1 = lnv_mat3_transform_point(*local_from_dip, paint->p1);
            float dx = p1.x - p0.x;
            float dy = p1.y - p0.y;
            float len2 = dx * dx + dy * dy;
            if (len2 > 1e-12f) {
                inst->paint0[0] = p0.x;
                inst->paint0[1] = p0.y;
                inst->paint0[2] = dx / len2;
                inst->paint0[3] = dy / len2;
            } else {
                /* Degenerate zero-length linear gradient: fill with last stop color. */
                lnv_r2d_paint_color_(c, paint, paint->stop_count - 1u, c->opacity, inst->paint0);
                inst->paint1[0] = 0.0f;
                inst->paint1[1] = 1.0f;
                inst->meta[1] = 0.0f;
            }
        } else if (kind == LNV_PAINT_RADIAL_GRADIENT) {
            LnvVec2 ctr = lnv_mat3_transform_point(*local_from_dip, paint->p0);
            /* Scale radius along local_from_dip (uniform for snapped/similarity; average for general). */
            float sx = sqrtf(local_from_dip->m[0] * local_from_dip->m[0] +
                             local_from_dip->m[1] * local_from_dip->m[1]);
            float r_local = paint->radius * sx;
            inst->paint0[0] = ctr.x;
            inst->paint0[1] = ctr.y;
            inst->paint0[2] = (r_local > 1e-6f) ? (1.0f / r_local) : 0.0f;
            inst->paint0[3] = 0.0f;
        } else {
            LnvVec2 ctr = lnv_mat3_transform_point(*local_from_dip, paint->p0);
            inst->paint0[0] = ctr.x;
            inst->paint0[1] = ctr.y;
            inst->paint0[2] = paint->angle - extra_conic_rot;
            inst->paint0[3] = 0.0f;
        }
    }
    return true;
}

static void r2d_emit_item_tex(LnvCanvas *c, const LnvR2dInstance_ *inst, uint64_t extra_tex_id)
{
    LnvR2dDrawItem_ item;
    LnvResult res;
    if (c->scissor_empty || c->opacity <= 0.0f) return;
    memset(&item, 0, sizeof(item));
    item.inst = *inst;
    item.inst.meta[3] = (float)c->clip_index;
    item.blend = c->blend;
    item.scissor[0] = c->scissor[0];
    item.scissor[1] = c->scissor[1];
    item.scissor[2] = c->scissor[2];
    item.scissor[3] = c->scissor[3];
    item.clip_chunk = c->clip_chunk;
    item.pass_idx = c->current_pass;
    item.extra_tex_id = extra_tex_id;
    item.mask_tex_id = c->has_mask_clip ? c->mask_tex_id : 0u;
    if (c->has_mask_clip) c->mask_used = true;
    res = lnv_r2d_push_item_(c->r2d, &item);
    if (res != LNV_OK) {
        lnv_r2d_canvas_fail_(c, res, "render2d: no memory to record it, or a corner that is infinitely far away in pixels");
    }
}

static bool r2d_validate_path_arg(LnvCanvas *c, const LnvPathData *path, const char *fn)
{
    LnvResult vr;
    if (path == NULL) {
        lnv_r2d_canvas_fail_(c, LNV_ERR_INVALID_ARGUMENT, "%s: path is NULL", fn);
        return false;
    }
    if (path->point_count > LNV_CANVAS_MAX_PATH_POINTS || path->verb_count > LNV_CANVAS_MAX_PATH_POINTS * 2u) {
        lnv_r2d_canvas_fail_(c, LNV_ERR_LIMIT_EXCEEDED, "%s: a path with %u points, at most %u", fn, (unsigned)path->point_count,
                             (unsigned)LNV_CANVAS_MAX_PATH_POINTS);
        return false;
    }
    vr = lnv_path_validate(path);
    if (vr != LNV_OK) {
        lnv_r2d_canvas_fail_(c, LNV_ERR_INVALID_ARGUMENT, "%s: invalid path data", fn);
        return false;
    }
    return true;
}

static void r2d_fail_path(LnvCanvas *c, LnvResult res, const char *fn)
{
    if (res == LNV_ERR_LIMIT_EXCEEDED) {
        lnv_r2d_canvas_fail_(c, res, "%s: a point is more than 10 million pixels away, or the shape needs more than %u triangles", fn,
                             (unsigned)LNV_R2D_MAX_PATH_TRIS);
    } else {
        lnv_r2d_canvas_fail_(c, res, "%s: out of memory", fn);
    }
}

/* At most this many vertices in one item, so that the items can be uploaded in several parts. */
#define R2D_ITEM_VERTS (3u << 18)

static void r2d_emit_path_mesh(LnvCanvas *c, const LnvR2dTessMesh_ *mesh, const LnvPaint *paint,
                               uint32_t target_pass, const uint32_t scissor[4], uint32_t clip_chunk,
                               uint32_t clip_index, uint64_t mask_tex_id, LnvCanvasBlend blend, float opacity)
{
    LnvR2dInstance_ paint_inst;
    LnvMat3 id = lnv_mat3_identity();
    LnvR2dPathVertex_ *pverts;
    uint32_t vcount, k, first_vtx = 0u;
    float saved_opacity = c->opacity;
    LnvR2dDrawItem_ item;
    LnvResult res;

    if (mesh->tri_count == 0u || opacity <= 0.0f) return;
    if (!isfinite(mesh->min_px) || !isfinite(mesh->min_py) || !isfinite(mesh->max_px) || !isfinite(mesh->max_py)) {
        lnv_r2d_canvas_fail_(c, LNV_ERR_LIMIT_EXCEEDED, "render2d: a path with a corner that is infinitely far away in pixels");
        return;
    }
    if (mesh->tri_count > UINT32_MAX / 3u) {
        lnv_r2d_canvas_fail_(c, LNV_ERR_LIMIT_EXCEEDED, "render2d: path triangle count overflow");
        return;
    }
    vcount = mesh->tri_count * 3u;

    memset(&paint_inst, 0, sizeof(paint_inst));
    c->opacity = opacity;
    if (!r2d_fill_paint(c, paint, &id, 0.0f, &paint_inst)) {
        c->opacity = saved_opacity;
        return;
    }
    c->opacity = saved_opacity;

    pverts = (LnvR2dPathVertex_ *)lnv_arena_alloc(&c->r2d->frame_arena,
                                                  (size_t)vcount * sizeof(LnvR2dPathVertex_),
                                                  LNV_R2D_ALIGNOF(LnvR2dPathVertex_));
    if (pverts == NULL) {
        lnv_r2d_canvas_fail_(c, LNV_ERR_OUT_OF_MEMORY, "render2d: out of memory allocating path vertices");
        return;
    }

    for (k = 0u; k < vcount; ++k) {
        const LnvR2dTessVert_ *tv = &mesh->verts[k];
        LnvR2dPathVertex_ *pv = &pverts[k];
        pv->pos[0] = tv->px;
        pv->pos[1] = tv->py;
        pv->pos[2] = tv->dx;
        pv->pos[3] = tv->dy;
        pv->paint0[0] = paint_inst.paint0[0];
        pv->paint0[1] = paint_inst.paint0[1];
        pv->paint0[2] = paint_inst.paint0[2];
        pv->paint0[3] = paint_inst.paint0[3];
        pv->paint1[0] = 0.0f;
        pv->paint1[1] = paint_inst.paint1[1];
        pv->paint1[2] = tv->cov;
        pv->paint1[3] = (float)clip_index;
        pv->meta[0] = paint_inst.meta[1];
        pv->meta[1] = paint_inst.paint1[0];
        pv->meta[2] = paint_inst.meta[2];
        pv->meta[3] = 0.0f;
    }

    res = lnv_r2d_push_path_verts_(c->r2d, pverts, vcount, &first_vtx);
    if (res != LNV_OK) {
        lnv_r2d_canvas_fail_(c, res, "render2d: out of memory storing path vertices");
        return;
    }

    memset(&item, 0, sizeof(item));
    item.blend = blend;
    item.scissor[0] = scissor[0];
    item.scissor[1] = scissor[1];
    item.scissor[2] = scissor[2];
    item.scissor[3] = scissor[3];
    item.clip_chunk = clip_chunk;
    item.pass_idx = target_pass;
    item.mask_tex_id = mask_tex_id;
    item.draw_kind = LNV_R2D_DRAW_PATH;
    for (k = 0u; k < vcount; k += item.path_vtx_count) {
        item.path_vtx_first = first_vtx + k;
        item.path_vtx_count = vcount - k > R2D_ITEM_VERTS ? R2D_ITEM_VERTS : vcount - k;
        res = lnv_r2d_push_item_(c->r2d, &item);
        if (res != LNV_OK) {
            lnv_r2d_canvas_fail_(c, res, "render2d: out of memory recording path draw item");
            return;
        }
    }
}

static void r2d_emit_item(LnvCanvas *c, const LnvR2dInstance_ *inst)
{
    r2d_emit_item_tex(c, inst, 0u);
}

/* Intersect current scissor with a physical-pixel box [x0, x1) x [y0, y1). */
static void r2d_intersect_scissor(LnvCanvas *c, float x0f, float y0f, float x1f, float y1f)
{
    int64_t ix0, iy0, ix1, iy1;
    int64_t cx0, cy0, cx1, cy1;
    float max_w = (float)c->pass_w;
    float max_h = (float)c->pass_h;
    if (c->scissor_empty) return;
    if (!(x1f > x0f) || !(y1f > y0f) || x1f <= 0.0f || y1f <= 0.0f || x0f >= max_w || y0f >= max_h) {
        c->scissor_empty = true;
        c->scissor[0] = c->scissor[1] = c->scissor[2] = c->scissor[3] = 0u;
        return;
    }
    /* Clamp in float domain before integer cast to prevent float-cast-overflow UB and x86/ARM64 divergence (08#5). */
    if (x0f < 0.0f) x0f = 0.0f;
    if (y0f < 0.0f) y0f = 0.0f;
    if (x1f > max_w) x1f = max_w;
    if (y1f > max_h) y1f = max_h;
    ix0 = (int64_t)floorf(x0f);
    iy0 = (int64_t)floorf(y0f);
    ix1 = (int64_t)ceilf(x1f);
    iy1 = (int64_t)ceilf(y1f);

    cx0 = (int64_t)c->scissor[0];
    cy0 = (int64_t)c->scissor[1];
    cx1 = cx0 + (int64_t)c->scissor[2];
    cy1 = cy0 + (int64_t)c->scissor[3];

    if (ix0 > cx0) cx0 = ix0;
    if (iy0 > cy0) cy0 = iy0;
    if (ix1 < cx1) cx1 = ix1;
    if (iy1 < cy1) cy1 = iy1;

    if (cx0 < 0) cx0 = 0;
    if (cy0 < 0) cy0 = 0;
    if (cx1 > (int64_t)c->pass_w) cx1 = (int64_t)c->pass_w;
    if (cy1 > (int64_t)c->pass_h) cy1 = (int64_t)c->pass_h;

    if (cx1 <= cx0 || cy1 <= cy0) {
        c->scissor_empty = true;
        c->scissor[0] = c->scissor[1] = c->scissor[2] = c->scissor[3] = 0u;
    } else {
        c->scissor[0] = (uint32_t)cx0;
        c->scissor[1] = (uint32_t)cy0;
        c->scissor[2] = (uint32_t)(cx1 - cx0);
        c->scissor[3] = (uint32_t)(cy1 - cy0);
    }
}

/* Compute axis-aligned physical bounding box of a DIP rect under M_phys. */
static void r2d_phys_bounds(const LnvMat3 *mp, LnvRect r, float *x0, float *y0, float *x1, float *y1)
{
    LnvVec2 pts[4];
    int k;
    pts[0] = lnv_mat3_transform_point(*mp, lnv_vec2(r.x, r.y));
    pts[1] = lnv_mat3_transform_point(*mp, lnv_vec2(r.x + r.w, r.y));
    pts[2] = lnv_mat3_transform_point(*mp, lnv_vec2(r.x + r.w, r.y + r.h));
    pts[3] = lnv_mat3_transform_point(*mp, lnv_vec2(r.x, r.y + r.h));
    *x0 = *x1 = pts[0].x;
    *y0 = *y1 = pts[0].y;
    for (k = 1; k < 4; ++k) {
        if (pts[k].x < *x0) *x0 = pts[k].x;
        if (pts[k].x > *x1) *x1 = pts[k].x;
        if (pts[k].y < *y0) *y0 = pts[k].y;
        if (pts[k].y > *y1) *y1 = pts[k].y;
    }
}

/* ---- State stack ----------------------------------------------------------------------------- */

static LnvR2dStackEntry_ *r2d_push_slot(LnvCanvas *c, LnvR2dStackKind_ kind, const char *fn)
{
    LnvR2dStackEntry_ *e;
    if (c->stack_depth - c->guards >= LNV_CANVAS_MAX_STACK_DEPTH) {
        lnv_r2d_canvas_fail_(c, LNV_ERR_LIMIT_EXCEEDED, "%s: state stack exceeded %u entries", fn,
                             (unsigned)LNV_CANVAS_MAX_STACK_DEPTH);
        return NULL;
    }
    e = &c->stack[c->stack_depth++];
    memset(e, 0, sizeof(*e));
    e->kind = kind;
    return e;
}

static void r2d_push_transform(LnvCanvas *c, const LnvMat3 *transform)
{
    int i;
    LnvR2dStackEntry_ *e;
    if (!r2d_usable(c)) return;
    if (transform == NULL) {
        lnv_r2d_canvas_fail_(c, LNV_ERR_INVALID_ARGUMENT, "lnv_canvas_push_transform: transform is NULL");
        return;
    }
    for (i = 0; i < 9; ++i) {
        if (!r2d_finite_f(transform->m[i])) {
            lnv_r2d_canvas_fail_(c, LNV_ERR_INVALID_ARGUMENT, "lnv_canvas_push_transform: non-finite matrix entry");
            return;
        }
    }
    e = r2d_push_slot(c, LNV_R2D_STACK_TRANSFORM, "lnv_canvas_push_transform");
    if (e == NULL) return;
    e->u.prev_transform = c->transform;
    c->transform = lnv_mat3_mul(c->transform, *transform);
}

/* Compute integer physical box [x0, y0, x1, y1) inside active pass intersected with c->scissor. */
static bool r2d_intersect_box_with_scissor(const LnvCanvas *c, float x0f, float y0f, float x1f, float y1f,
                                           uint32_t *ox0, uint32_t *oy0, uint32_t *ox1, uint32_t *oy1)
{
    int64_t ix0, iy0, ix1, iy1;
    int64_t cx0, cy0, cx1, cy1;
    float max_w = (float)c->pass_w;
    float max_h = (float)c->pass_h;
    if (c->scissor_empty || !(x1f > x0f) || !(y1f > y0f) || x1f <= 0.0f || y1f <= 0.0f ||
        x0f >= max_w || y0f >= max_h) {
        return false;
    }
    if (x0f < 0.0f) x0f = 0.0f;
    if (y0f < 0.0f) y0f = 0.0f;
    if (x1f > max_w) x1f = max_w;
    if (y1f > max_h) y1f = max_h;
    ix0 = (int64_t)floorf(x0f);
    iy0 = (int64_t)floorf(y0f);
    ix1 = (int64_t)ceilf(x1f);
    iy1 = (int64_t)ceilf(y1f);

    cx0 = (int64_t)c->scissor[0];
    cy0 = (int64_t)c->scissor[1];
    cx1 = cx0 + (int64_t)c->scissor[2];
    cy1 = cy0 + (int64_t)c->scissor[3];

    if (ix0 > cx0) cx0 = ix0;
    if (iy0 > cy0) cy0 = iy0;
    if (ix1 < cx1) cx1 = ix1;
    if (iy1 < cy1) cy1 = iy1;
    if (cx0 < 0) cx0 = 0;
    if (cy0 < 0) cy0 = 0;
    if (cx1 > (int64_t)c->pass_w) cx1 = (int64_t)c->pass_w;
    if (cy1 > (int64_t)c->pass_h) cy1 = (int64_t)c->pass_h;
    if (cx1 <= cx0 || cy1 <= cy0) return false;
    *ox0 = (uint32_t)cx0;
    *oy0 = (uint32_t)cy0;
    *ox1 = (uint32_t)cx1;
    *oy1 = (uint32_t)cy1;
    return true;
}

bool lnv_r2d_canvas_shows_(const LnvCanvas *c, LnvRect rect)
{
    const LnvMat3 m = r2d_phys_transform(c);
    const float smooth = m.m[1] == 0.0f && m.m[3] == 0.0f ? 0.0f : 2.0f;   /* a slanted edge has a soft border outside of it */
    float x0 = INFINITY, y0 = INFINITY, x1 = -INFINITY, y1 = -INFINITY;
    uint32_t i, box[4];
    for (i = 0u; i < 4u; ++i) {
        const LnvVec2 p = lnv_mat3_transform_point(m, lnv_vec2((i & 1u) != 0u ? rect.x + rect.w : rect.x, (i & 2u) != 0u ? rect.y + rect.h : rect.y));
        x0 = fminf(x0, p.x);
        y0 = fminf(y0, p.y);
        x1 = fmaxf(x1, p.x);
        y1 = fmaxf(y1, p.y);
    }
    return c->opacity > 0.0f &&
           r2d_intersect_box_with_scissor(c, x0 - smooth, y0 - smooth, x1 + smooth, y1 + smooth, &box[0], &box[1], &box[2], &box[3]);
}

/* Build an analytical SDF clip entry in the current pass's physical coordinates.
 * Returns false if the clip degenerates to an empty region. */
static bool r2d_build_analytical_clip_entry(const LnvCanvas *c, LnvRect rect, LnvCornerRadii radii,
                                            bool sharp_axis_aligned, LnvR2dClipEntry_ *out_ce,
                                            float *bx0, float *by0, float *bx1, float *by1)
{
    LnvMat3 mp = r2d_phys_transform(c);
    LnvMat3 clip_to_phys, phys_to_clip;
    float cx, cy, hx, hy;

    if (rect.w <= 0.0f || rect.h <= 0.0f) return false;
    radii = r2d_clamp_radii(radii, rect.w, rect.h);

    if (c->snapping && r2d_is_axis_aligned_positive(&c->transform)) {
        float sx = mp.m[0], sy = mp.m[4];
        float px0 = floorf(mp.m[6] + rect.x * sx + 0.5f);
        float py0 = floorf(mp.m[7] + rect.y * sy + 0.5f);
        float px1 = floorf(mp.m[6] + (rect.x + rect.w) * sx + 0.5f);
        float py1 = floorf(mp.m[7] + (rect.y + rect.h) * sy + 0.5f);
        if (px1 <= px0 || py1 <= py0) return false;
        cx = 0.5f * (px0 + px1);
        cy = 0.5f * (py0 + py1);
        hx = 0.5f * (px1 - px0);
        hy = 0.5f * (py1 - py0);
        {
            float rs = sx < sy ? sx : sy;
            radii.top_left *= rs;
            radii.top_right *= rs;
            radii.bottom_right *= rs;
            radii.bottom_left *= rs;
            radii = r2d_clamp_radii(radii, px1 - px0, py1 - py0);
        }
        memset(out_ce, 0, sizeof(*out_ce));
        out_ce->inv_xform[0] = 1.0f; out_ce->inv_xform[1] = 0.0f;
        out_ce->inv_xform[2] = 0.0f; out_ce->inv_xform[3] = 1.0f;
        out_ce->inv_trans_hs[0] = -cx;
        out_ce->inv_trans_hs[1] = -cy;
        out_ce->inv_trans_hs[2] = hx;
        out_ce->inv_trans_hs[3] = hy;
        out_ce->radii[0] = radii.top_left;
        out_ce->radii[1] = radii.top_right;
        out_ce->radii[2] = radii.bottom_right;
        out_ce->radii[3] = radii.bottom_left;
        out_ce->meta[0] = 1.0f;
        out_ce->meta[1] = 1.0f;
        out_ce->meta[2] = sharp_axis_aligned ? 1.0f : 0.0f;
        out_ce->meta[3] = (float)LNV_R2D_CLIP_FLAG_SDF;
        *bx0 = px0; *by0 = py0; *bx1 = px1; *by1 = py1;
        return true;
    }

    cx = rect.x + rect.w * 0.5f;
    cy = rect.y + rect.h * 0.5f;
    hx = rect.w * 0.5f;
    hy = rect.h * 0.5f;
    clip_to_phys = lnv_mat3_mul(mp, lnv_mat3_translate(cx, cy));
    if (!lnv_mat3_invert(clip_to_phys, &phys_to_clip)) return false;
    memset(out_ce, 0, sizeof(*out_ce));
    out_ce->inv_xform[0] = phys_to_clip.m[0];
    out_ce->inv_xform[1] = phys_to_clip.m[1];
    out_ce->inv_xform[2] = phys_to_clip.m[3];
    out_ce->inv_xform[3] = phys_to_clip.m[4];
    out_ce->inv_trans_hs[0] = phys_to_clip.m[6];
    out_ce->inv_trans_hs[1] = phys_to_clip.m[7];
    out_ce->inv_trans_hs[2] = hx;
    out_ce->inv_trans_hs[3] = hy;
    out_ce->radii[0] = radii.top_left;
    out_ce->radii[1] = radii.top_right;
    out_ce->radii[2] = radii.bottom_right;
    out_ce->radii[3] = radii.bottom_left;
    out_ce->meta[0] = fabsf(mp.m[0]);
    out_ce->meta[1] = fabsf(mp.m[4]);
    out_ce->meta[2] = sharp_axis_aligned ? 1.0f : 0.0f;
    out_ce->meta[3] = (float)LNV_R2D_CLIP_FLAG_SDF;
    r2d_phys_bounds(&mp, rect, bx0, by0, bx1, by1);
    return true;
}

/* Open a child offscreen pass (used by lnv_canvas_push_layer and promoted nested analytical clips).
 * The box is relative to the active pass; only layers with filters may reach outside of it. */
static bool r2d_open_child_pass(LnvCanvas *c, LnvR2dStackKind_ kind, bool has_box, int32_t lx0, int32_t ly0,
                                int32_t lx1, int32_t ly1, float child_opacity, LnvCanvasBlend child_blend,
                                float composite_opacity, LnvCanvasBlend composite_blend, LnvR2dFilterChain_ *filters,
                                const char *fn)
{
    LnvR2dStackEntry_ *e;
    uint32_t child_pass = UINT32_MAX;

    if (c->layer_depth >= LNV_CANVAS_MAX_LAYER_DEPTH) {
        lnv_r2d_canvas_fail_(c, LNV_ERR_LIMIT_EXCEEDED, "%s: layer depth exceeded %u", fn,
                             (unsigned)LNV_CANVAS_MAX_LAYER_DEPTH);
        return false;
    }

    e = r2d_push_slot(c, kind, fn);
    if (e == NULL) return false;
    e->u.layer.prev_pass = c->current_pass;
    e->u.layer.prev_origin_x = c->pass_origin_x;
    e->u.layer.prev_origin_y = c->pass_origin_y;
    e->u.layer.prev_pass_w = c->pass_w;
    e->u.layer.prev_pass_h = c->pass_h;
    memcpy(e->u.layer.prev_scissor, c->scissor, sizeof(c->scissor));
    e->u.layer.prev_scissor_empty = c->scissor_empty;
    e->u.layer.prev_clip_chunk = c->clip_chunk;
    e->u.layer.prev_clip_index = c->clip_index;
    e->u.layer.prev_has_analytical = c->has_analytical_clip;
    e->u.layer.prev_has_mask = c->has_mask_clip;
    e->u.layer.prev_mask_tex_id = c->mask_tex_id;
    e->u.layer.prev_mask_pass = c->mask_pass;
    e->u.layer.prev_mask_used = c->mask_used;
    e->u.layer.prev_clip_entry = c->cur_clip_entry;
    e->u.layer.prev_opacity = c->opacity;
    e->u.layer.prev_blend = c->blend;
    e->u.layer.child_pass = UINT32_MAX;
    e->u.layer.composite_opacity = composite_opacity;
    e->u.layer.composite_blend = composite_blend;
    e->u.layer.filters = filters;
    e->u.layer.composite = NULL;
    e->u.layer.data = NULL;

    if (!has_box || lx1 <= lx0 || ly1 <= ly0 || composite_opacity <= 0.0f) {
        c->scissor_empty = true;
        c->scissor[0] = c->scissor[1] = c->scissor[2] = c->scissor[3] = 0u;
        c->opacity = child_opacity;
        c->blend = child_blend;
        c->layer_depth++;
        return true;
    }

    {
        uint32_t pw = (uint32_t)(lx1 - lx0);
        uint32_t ph = (uint32_t)(ly1 - ly0);
        LnvResult res = lnv_r2d_pass_acquire_(c->r2d, c->target_format, false, c->pass_origin_x + lx0,
                                              c->pass_origin_y + ly0, pw, ph, &child_pass);
        if (res != LNV_OK) {
            c->stack_depth--;
            lnv_r2d_canvas_fail_(c, res, "%s: failed to acquire offscreen layer texture", fn);
            return false;
        }
        e->u.layer.child_pass = child_pass;
        c->current_pass = child_pass;
        c->pass_origin_x += lx0;
        c->pass_origin_y += ly0;
        c->pass_w = pw;
        c->pass_h = ph;
        c->scissor[0] = 0u;
        c->scissor[1] = 0u;
        c->scissor[2] = pw;
        c->scissor[3] = ph;
        c->scissor_empty = false;
        c->clip_chunk = 0u;
        c->clip_index = 0u;
        c->has_analytical_clip = false;
        c->has_mask_clip = false;
        c->mask_tex_id = 0u;
        c->mask_pass = UINT32_MAX;
        c->mask_used = false;
        memset(&c->cur_clip_entry, 0, sizeof(c->cur_clip_entry));
        c->opacity = child_opacity;
        c->blend = child_blend;
        c->layer_depth++;
    }
    return true;
}

static void r2d_push_analytical_clip(LnvCanvas *c, LnvRect rect, LnvCornerRadii radii, bool sharp_axis_aligned,
                                     const char *fn)
{
    LnvR2dClipEntry_ ce;
    float bx0 = 0.0f, by0 = 0.0f, bx1 = 0.0f, by1 = 0.0f;
    uint32_t chunk = 0u, idx = 0u;
    LnvResult res;

    if (c->has_analytical_clip) {
        /* Nested analytical clip (RFC-0007 §3): promote to a pooled offscreen clip-mask pass so the
         * inner analytical SDF clips child draws and the outer analytical SDF clips the composite. */
        uint32_t lx0 = 0u, ly0 = 0u, lx1 = 0u, ly1 = 0u;
        bool has_box = false;
        LnvCanvasBlend inner_blend = (c->blend == LNV_CANVAS_BLEND_ADD) ? LNV_CANVAS_BLEND_ADD : LNV_CANVAS_BLEND_NORMAL;

        if (!c->scissor_empty && r2d_build_analytical_clip_entry(c, rect, radii, sharp_axis_aligned, &ce,
                                                                 &bx0, &by0, &bx1, &by1)) {
            has_box = r2d_intersect_box_with_scissor(c, bx0 - 1.0f, by0 - 1.0f, bx1 + 1.0f, by1 + 1.0f,
                                                     &lx0, &ly0, &lx1, &ly1);
        }
        if (!r2d_open_child_pass(c, LNV_R2D_STACK_CLIP_MASK, has_box, (int32_t)lx0, (int32_t)ly0, (int32_t)lx1,
                                 (int32_t)ly1, c->opacity, inner_blend, 1.0f, c->blend, NULL, fn)) {
            return;
        }
        if (c->scissor_empty) return;

        /* Recompute the clip entry in the child pass's physical coordinate space. */
        if (!r2d_build_analytical_clip_entry(c, rect, radii, sharp_axis_aligned, &ce, &bx0, &by0, &bx1, &by1)) {
            c->scissor_empty = true;
            c->scissor[0] = c->scissor[1] = c->scissor[2] = c->scissor[3] = 0u;
            return;
        }
        res = lnv_r2d_push_clip_(c->r2d, &ce, &chunk, &idx);
        if (res != LNV_OK) {
            lnv_r2d_canvas_fail_(c, res, "%s: out of memory allocating nested clip entry", fn);
            return;
        }
        r2d_intersect_scissor(c, bx0 - 1.0f, by0 - 1.0f, bx1 + 1.0f, by1 + 1.0f);
        c->clip_chunk = chunk;
        c->clip_index = idx;
        c->has_analytical_clip = true;
        c->cur_clip_entry = ce;
        return;
    }

    {
        LnvR2dStackEntry_ *e = r2d_push_slot(c, LNV_R2D_STACK_CLIP_ANALYTICAL, fn);
        if (e == NULL) return;
        memcpy(e->u.analytical.prev_scissor, c->scissor, sizeof(c->scissor));
        e->u.analytical.prev_scissor_empty = c->scissor_empty;
        e->u.analytical.prev_clip_chunk = c->clip_chunk;
        e->u.analytical.prev_clip_index = c->clip_index;
        e->u.analytical.prev_has_analytical = c->has_analytical_clip;
        e->u.analytical.prev_has_mask = c->has_mask_clip;
        e->u.analytical.prev_mask_tex_id = c->mask_tex_id;
        e->u.analytical.prev_mask_pass = c->mask_pass;
        e->u.analytical.prev_mask_used = c->mask_used;
        e->u.analytical.prev_clip_entry = c->cur_clip_entry;
        e->u.analytical.own_mask_pass = UINT32_MAX;

        if (!r2d_build_analytical_clip_entry(c, rect, radii, sharp_axis_aligned, &ce, &bx0, &by0, &bx1, &by1)) {
            c->scissor_empty = true;
            c->scissor[0] = c->scissor[1] = c->scissor[2] = c->scissor[3] = 0u;
            c->has_analytical_clip = true;
            return;
        }

        /* Combine with an active R8 path clip mask in the same ClipTable entry (zero extra pass). */
        if (c->has_mask_clip) {
            memcpy(ce.mask_rect, c->cur_clip_entry.mask_rect, sizeof(ce.mask_rect));
            ce.meta[3] = (float)(LNV_R2D_CLIP_FLAG_SDF | LNV_R2D_CLIP_FLAG_MASK);
        }

        res = lnv_r2d_push_clip_(c->r2d, &ce, &chunk, &idx);
        if (res != LNV_OK) {
            c->stack_depth--;
            lnv_r2d_canvas_fail_(c, res, "%s: out of memory allocating clip entry", fn);
            return;
        }

        /* Tighten scissor to clip's physical bounding box (expanded by 1 px for AA). */
        r2d_intersect_scissor(c, bx0 - 1.0f, by0 - 1.0f, bx1 + 1.0f, by1 + 1.0f);
        c->clip_chunk = chunk;
        c->clip_index = idx;
        c->has_analytical_clip = true;
        c->cur_clip_entry = ce;
    }
}

/* Clip to the physical box around `rect`: exact if the transform keeps it upright. */
static void r2d_push_box_clip(LnvCanvas *c, LnvRect rect, const char *fn)
{
    LnvMat3 mp;
    float x0, y0, x1, y1;
    LnvR2dStackEntry_ *e = r2d_push_slot(c, LNV_R2D_STACK_CLIP_SCISSOR, fn);
    if (e == NULL) return;
    memcpy(e->u.scissor.prev_scissor, c->scissor, sizeof(c->scissor));
    e->u.scissor.prev_scissor_empty = c->scissor_empty;

    if (rect.w <= 0.0f || rect.h <= 0.0f) {
        c->scissor_empty = true;
        c->scissor[0] = c->scissor[1] = c->scissor[2] = c->scissor[3] = 0u;
        return;
    }
    mp = r2d_phys_transform(c);
    r2d_phys_bounds(&mp, rect, &x0, &y0, &x1, &y1);
    if (c->snapping && r2d_is_axis_aligned_positive(&c->transform)) {
        x0 = floorf(x0 + 0.5f);
        y0 = floorf(y0 + 0.5f);
        x1 = floorf(x1 + 0.5f);
        y1 = floorf(y1 + 0.5f);
    }
    r2d_intersect_scissor(c, x0, y0, x1, y1);
}

static void r2d_push_clip_rect(LnvCanvas *c, LnvRect rect)
{
    if (!r2d_usable(c)) return;
    if (!r2d_finite_rect(rect)) {
        lnv_r2d_canvas_fail_(c, LNV_ERR_INVALID_ARGUMENT, "lnv_canvas_push_clip_rect: non-finite rect");
        return;
    }
    if (r2d_is_axis_aligned_any(&c->transform)) {
        r2d_push_box_clip(c, rect, "lnv_canvas_push_clip_rect");
        return;
    }

    /* Rotated or skewed rect clip -> 1-level analytical SDF clip. */
    r2d_push_analytical_clip(c, rect, lnv_corner_radii(0.0f), false, "lnv_canvas_push_clip_rect");
}

static void r2d_push_clip_rounded_rect(LnvCanvas *c, LnvRect rect, LnvCornerRadii radii)
{
    float max_r;
    if (!r2d_usable(c)) return;
    if (!r2d_finite_rect(rect) || !r2d_finite_radii(radii)) {
        lnv_r2d_canvas_fail_(c, LNV_ERR_INVALID_ARGUMENT, "lnv_canvas_push_clip_rounded_rect: non-finite rect or radii");
        return;
    }
    radii = r2d_clamp_radii(radii, rect.w, rect.h);
    max_r = lnv_maxf(lnv_maxf(radii.top_left, radii.top_right),
                     lnv_maxf(radii.bottom_right, radii.bottom_left));
    if (max_r <= 1e-5f) {
        /* Degenerate zero-radius rounded rect clip reduces to cheap scissor clip when axis-aligned. */
        lnv_canvas_push_clip_rect(c, rect);
        return;
    }
    r2d_push_analytical_clip(c, rect, radii, false, "lnv_canvas_push_clip_rounded_rect");
}

/* For Lunivect::UI. An SDF clip inside of another one takes a layer. If none is left, clip to the box around it instead of
 * failing the frame. One entry to pop in either case; false: the clip is larger than it should be. */
bool lnv_r2d_canvas_push_clip_or_box_(LnvCanvas *c, LnvRect rect, LnvCornerRadii radii)
{
    if (c->layer_depth < LNV_CANVAS_MAX_LAYER_DEPTH || !c->has_analytical_clip || !r2d_usable(c) || !r2d_finite_rect(rect) ||
        !r2d_finite_radii(radii)) {
        lnv_canvas_push_clip_rounded_rect(c, rect, radii);
        return true;
    }
    r2d_push_box_clip(c, rect, "lnv_r2d_canvas_push_clip_or_box_");
    radii = r2d_clamp_radii(radii, rect.w, rect.h);
    return r2d_is_axis_aligned_any(&c->transform) &&
           lnv_maxf(lnv_maxf(radii.top_left, radii.top_right), lnv_maxf(radii.bottom_right, radii.bottom_left)) <= 1e-5f;
}

static void r2d_push_opacity(LnvCanvas *c, float opacity)
{
    LnvR2dStackEntry_ *e;
    if (!r2d_usable(c)) return;
    if (!r2d_finite_f(opacity) || opacity < 0.0f || opacity > 1.0f) {
        lnv_r2d_canvas_fail_(c, LNV_ERR_INVALID_ARGUMENT, "lnv_canvas_push_opacity: opacity must be in [0, 1]");
        return;
    }
    e = r2d_push_slot(c, LNV_R2D_STACK_OPACITY, "lnv_canvas_push_opacity");
    if (e == NULL) return;
    e->u.prev_opacity = c->opacity;
    c->opacity *= opacity;
}

static void r2d_fail_blend(LnvCanvas *c, const char *fn, LnvCanvasBlend blend)
{
    lnv_r2d_canvas_fail_(c, LNV_ERR_INVALID_ARGUMENT, "%s: blend mode %u is only for lnv_canvas_push_blend_layer, or unknown", fn,
                         (unsigned)blend);
}

static void r2d_push_blend(LnvCanvas *c, LnvCanvasBlend blend)
{
    LnvR2dStackEntry_ *e;
    if (!r2d_usable(c)) return;
    if (blend >= LNV_R2D_BLEND_COUNT) {
        r2d_fail_blend(c, "lnv_canvas_push_blend", blend);
        return;
    }
    e = r2d_push_slot(c, LNV_R2D_STACK_BLEND, "lnv_canvas_push_blend");
    if (e == NULL) return;
    e->u.prev_blend = c->blend;
    c->blend = blend;
}

static void r2d_push_snapping(LnvCanvas *c, bool enabled)
{
    LnvR2dStackEntry_ *e;
    if (!r2d_usable(c)) return;
    e = r2d_push_slot(c, LNV_R2D_STACK_SNAPPING, "lnv_canvas_push_snapping");
    if (e == NULL) return;
    e->u.prev_snapping = c->snapping;
    c->snapping = enabled;
}

static void r2d_push_clip_path(LnvCanvas *c, const LnvPathData *path, LnvFillRule rule)
{
    LnvR2dStackEntry_ *e;
    LnvMat3 mp;
    LnvR2dTessMesh_ mesh;
    uint32_t lx0 = 0u, ly0 = 0u, lx1 = 0u, ly1 = 0u;
    uint32_t pw, ph, mask_pass = UINT32_MAX;
    uint32_t m_chunk = 0u, m_idx = 0u;
    uint32_t new_chunk = 0u, new_idx = 0u;
    uint32_t mask_scissor[4];
    uint32_t k;
    LnvPaint white;
    LnvR2dClipEntry_ new_ce;
    LnvResult res;
    uint32_t failed = c->failed;

    if (!r2d_usable(c)) return;
    if (!r2d_validate_path_arg(c, path, "lnv_canvas_push_clip_path")) return;
    if (rule != LNV_FILL_NONZERO && rule != LNV_FILL_EVEN_ODD) {
        lnv_r2d_canvas_fail_(c, LNV_ERR_INVALID_ARGUMENT, "lnv_canvas_push_clip_path: invalid fill rule %u",
                             (unsigned)rule);
        return;
    }
    if (c->layer_depth >= LNV_CANVAS_MAX_LAYER_DEPTH) {
        lnv_r2d_canvas_fail_(c, LNV_ERR_LIMIT_EXCEEDED, "lnv_canvas_push_clip_path: layer depth exceeded %u",
                             (unsigned)LNV_CANVAS_MAX_LAYER_DEPTH);
        return;
    }

    e = r2d_push_slot(c, LNV_R2D_STACK_CLIP_PATH, "lnv_canvas_push_clip_path");
    if (e == NULL) return;
    memcpy(e->u.analytical.prev_scissor, c->scissor, sizeof(c->scissor));
    e->u.analytical.prev_scissor_empty = c->scissor_empty;
    e->u.analytical.prev_clip_chunk = c->clip_chunk;
    e->u.analytical.prev_clip_index = c->clip_index;
    e->u.analytical.prev_has_analytical = c->has_analytical_clip;
    e->u.analytical.prev_has_mask = c->has_mask_clip;
    e->u.analytical.prev_mask_tex_id = c->mask_tex_id;
    e->u.analytical.prev_mask_pass = c->mask_pass;
    e->u.analytical.prev_mask_used = c->mask_used;
    e->u.analytical.prev_clip_entry = c->cur_clip_entry;
    e->u.analytical.own_mask_pass = UINT32_MAX;
    c->layer_depth++;

    if (c->scissor_empty || path->verb_count == 0u || path->point_count == 0u) {
        c->scissor_empty = true;
        c->scissor[0] = c->scissor[1] = c->scissor[2] = c->scissor[3] = 0u;
        return;
    }

    mp = r2d_phys_transform(c);
    res = lnv_r2d_path_tessellate_fill_(&c->r2d->frame_arena, path, rule, &mp, true, &mesh);
    if (res != LNV_OK) {
        r2d_fail_path(c, res, "lnv_canvas_push_clip_path");
        return;
    }
    if (mesh.tri_count == 0u ||
        !r2d_intersect_box_with_scissor(c, mesh.min_px, mesh.min_py, mesh.max_px, mesh.max_py,
                                        &lx0, &ly0, &lx1, &ly1)) {
        c->scissor_empty = true;
        c->scissor[0] = c->scissor[1] = c->scissor[2] = c->scissor[3] = 0u;
        return;
    }

    pw = lx1 - lx0;
    ph = ly1 - ly0;
    res = lnv_r2d_pass_acquire_(c->r2d, LNV_GPU_FORMAT_R8_UNORM, true, c->pass_origin_x + (int32_t)lx0,
                                c->pass_origin_y + (int32_t)ly0, pw, ph, &mask_pass);
    if (res != LNV_OK) {
        lnv_r2d_canvas_fail_(c, res, "lnv_canvas_push_clip_path: failed to acquire R8 clip mask texture");
        return;
    }

    /* Shift tessellated vertices into the R8 mask pass's local physical pixel space. */
    for (k = 0u; k < mesh.tri_count * 3u; ++k) {
        mesh.verts[k].px -= (float)lx0;
        mesh.verts[k].py -= (float)ly0;
    }

    /* If an outer SDF clip and/or outer R8 mask is active, intersect it while rasterizing the mask. */
    if (c->has_analytical_clip || c->has_mask_clip) {
        LnvR2dClipEntry_ mce = c->cur_clip_entry;
        uint32_t flags = (uint32_t)(mce.meta[3] + 0.5f);
        if ((flags & LNV_R2D_CLIP_FLAG_SDF) != 0u) {
            mce.inv_trans_hs[0] += mce.inv_xform[0] * (float)lx0 + mce.inv_xform[2] * (float)ly0;
            mce.inv_trans_hs[1] += mce.inv_xform[1] * (float)lx0 + mce.inv_xform[3] * (float)ly0;
        }
        if ((flags & LNV_R2D_CLIP_FLAG_MASK) != 0u) {
            mce.mask_rect[0] -= (float)lx0;
            mce.mask_rect[1] -= (float)ly0;
        }
        res = lnv_r2d_push_clip_(c->r2d, &mce, &m_chunk, &m_idx);
        if (res != LNV_OK) {
            lnv_r2d_pass_discard_empty_(c->r2d, mask_pass);
            lnv_r2d_canvas_fail_(c, res, "lnv_canvas_push_clip_path: out of memory allocating mask clip entry");
            return;
        }
    }

    mask_scissor[0] = 0u;
    mask_scissor[1] = 0u;
    mask_scissor[2] = pw;
    mask_scissor[3] = ph;
    white = lnv_paint_solid(lnv_color8(255u, 255u, 255u, 255u));
    r2d_emit_path_mesh(c, &mesh, &white, mask_pass, mask_scissor, m_chunk, m_idx,
                       c->has_mask_clip ? c->mask_tex_id : 0u, LNV_CANVAS_BLEND_NORMAL, 1.0f);
    if (c->failed != failed) {
        lnv_r2d_pass_discard_empty_(c->r2d, mask_pass);
        return;
    }

    lnv_r2d_pass_complete_(c->r2d, mask_pass);

    /* Install the new R8 mask as the active clip on the current pass (outer SDF is already baked in). */
    memset(&new_ce, 0, sizeof(new_ce));
    new_ce.meta[3] = (float)LNV_R2D_CLIP_FLAG_MASK;
    new_ce.mask_rect[0] = (float)lx0;
    new_ce.mask_rect[1] = (float)ly0;
    new_ce.mask_rect[2] = 1.0f / (float)c->r2d->passes[mask_pass].tex_w;
    new_ce.mask_rect[3] = 1.0f / (float)c->r2d->passes[mask_pass].tex_h;
    res = lnv_r2d_push_clip_(c->r2d, &new_ce, &new_chunk, &new_idx);
    if (res != LNV_OK) {
        lnv_r2d_pass_discard_empty_(c->r2d, mask_pass);
        lnv_r2d_canvas_fail_(c, res, "lnv_canvas_push_clip_path: out of memory allocating clip table entry");
        return;
    }

    e->u.analytical.own_mask_pass = mask_pass;
    c->scissor[0] = lx0;
    c->scissor[1] = ly0;
    c->scissor[2] = pw;
    c->scissor[3] = ph;
    c->scissor_empty = false;
    c->clip_chunk = new_chunk;
    c->clip_index = new_idx;
    c->has_analytical_clip = false;
    c->has_mask_clip = true;
    c->mask_tex_id = c->r2d->passes[mask_pass].tex.id;
    c->mask_pass = mask_pass;
    c->mask_used = false;
    c->cur_clip_entry = new_ce;
}

#if LNV_RENDER2D_HAS_FILTERS
static bool r2d_mat3_is_finite(const LnvMat3 *m)
{
    uint32_t i;
    for (i = 0u; i < 9u; ++i) {
        if (!r2d_finite_f(m->m[i])) return false;
    }
    return true;
}

/* Physical bounds as a box in main-canvas pixels, clamped to +-LNV_R2D_BOX_LIMIT. */
static LnvR2dBox_ r2d_box_from_phys(const LnvCanvas *c, float x0, float y0, float x1, float y1)
{
    const float limit = (float)LNV_R2D_BOX_LIMIT;
    LnvR2dBox_ b;
    b.x0 = (int32_t)floorf(x0 > -limit ? (x0 < limit ? x0 : limit) : -limit) + c->pass_origin_x;   /* NaN: -limit */
    b.y0 = (int32_t)floorf(y0 > -limit ? (y0 < limit ? y0 : limit) : -limit) + c->pass_origin_y;
    b.x1 = (int32_t)ceilf(x1 > -limit ? (x1 < limit ? x1 : limit) : -limit) + c->pass_origin_x;
    b.y1 = (int32_t)ceilf(y1 > -limit ? (y1 < limit ? y1 : limit) : -limit) + c->pass_origin_y;
    return b;
}
#endif

static void r2d_push_filtered_layer(LnvCanvas *c, const LnvCanvasLayer *layer, const LnvFilterOp *ops, uint32_t count)
{
    static const char fn[] = "lnv_canvas_push_layer";
    LnvResult res = lnv_r2d_filter_validate_(c->r2d, ops, count, fn);
    if (res != LNV_OK) {
        lnv_r2d_canvas_note_(c, res);   /* lnv_r2d_filter_validate_ has recorded the message */
        return;
    }
#if LNV_RENDER2D_HAS_FILTERS
    {
        LnvR2dFilterChain_ *chain = NULL;
        LnvR2dBox_ clip, bounds, area;
        LnvMat3 mp = r2d_phys_transform(c);
        bool has_bounds = layer->bounds.w > 0.0f && layer->bounds.h > 0.0f;
        bool has_box;
        memset(&bounds, 0, sizeof(bounds));
        memset(&area, 0, sizeof(area));
        clip.x0 = c->pass_origin_x + (int32_t)c->scissor[0];
        clip.y0 = c->pass_origin_y + (int32_t)c->scissor[1];
        clip.x1 = clip.x0 + (int32_t)c->scissor[2];
        clip.y1 = clip.y0 + (int32_t)c->scissor[3];
        if (has_bounds) {
            float bx0, by0, bx1, by1;
            r2d_phys_bounds(&mp, layer->bounds, &bx0, &by0, &bx1, &by1);
            if (c->snapping && r2d_is_axis_aligned_positive(&c->transform)) {
                bx0 = floorf(bx0 + 0.5f);
                by0 = floorf(by0 + 0.5f);
                bx1 = floorf(bx1 + 0.5f);
                by1 = floorf(by1 + 0.5f);
            }
            bounds = r2d_box_from_phys(c, bx0, by0, bx1, by1);
        }
        /* Under a transform that has overflowed nothing has a place on the canvas: an empty layer. */
        has_box = !c->scissor_empty && clip.x1 > clip.x0 && clip.y1 > clip.y0 && r2d_mat3_is_finite(&mp);
        if (has_box) {
            res = lnv_r2d_filter_resolve_(c, ops, count, &mp, has_bounds, bounds, clip, &chain, &area);
            if (res != LNV_OK) {
                lnv_r2d_canvas_fail_(c, res, "%s: out of memory resolving filters", fn);
                return;
            }
        }
        (void)r2d_open_child_pass(c, LNV_R2D_STACK_LAYER, has_box, area.x0 - c->pass_origin_x, area.y0 - c->pass_origin_y,
                                  area.x1 - c->pass_origin_x, area.y1 - c->pass_origin_y, 1.0f, LNV_CANVAS_BLEND_NORMAL,
                                  layer->opacity * c->opacity, layer->blend, chain, fn);
    }
#else
    LNV_UNUSED(layer);
    lnv_r2d_canvas_fail_(c, LNV_ERR_UNSUPPORTED, "%s: built without layer filters (LNV_RENDER2D_FILTERS=OFF)", fn);
#endif
}

static void r2d_push_layer(LnvCanvas *c, const LnvCanvasLayer *layer)
{
    uint32_t lx0 = 0u, ly0 = 0u, lx1 = 0u, ly1 = 0u;
    bool has_box = false;
    const LnvFilterOp *ops = NULL;
    uint32_t op_count = 0u;
    LnvRect box;

    if (!r2d_usable(c)) return;
    box = c->filter_box;
    c->filter_box.w = 0.0f;
    if (layer == NULL) {
        lnv_r2d_canvas_fail_(c, LNV_ERR_INVALID_ARGUMENT, "lnv_canvas_push_layer: layer is NULL");
        return;
    }
    if (!LNV_DESC_HAS(layer, LnvCanvasLayer, blend)) {
        lnv_r2d_canvas_fail_(c, LNV_ERR_INVALID_ARGUMENT, "lnv_canvas_push_layer: layer->size %u is too small",
                             (unsigned)layer->size);
        return;
    }
    if (!r2d_finite_rect(layer->bounds)) {
        lnv_r2d_canvas_fail_(c, LNV_ERR_INVALID_ARGUMENT, "lnv_canvas_push_layer: non-finite bounds");
        return;
    }
    if (!r2d_finite_f(layer->opacity) || layer->opacity < 0.0f || layer->opacity > 1.0f) {
        lnv_r2d_canvas_fail_(c, LNV_ERR_INVALID_ARGUMENT, "lnv_canvas_push_layer: opacity must be in [0, 1]");
        return;
    }
    if (layer->blend >= LNV_R2D_BLEND_COUNT) {
        r2d_fail_blend(c, "lnv_canvas_push_layer", layer->blend);
        return;
    }

    if (LNV_DESC_HAS(layer, LnvCanvasLayer, filter_count)) {
        ops = layer->filters;
        op_count = layer->filter_count;
    }
    if (op_count > 0u) {
        c->filter_box = box.w > 0.0f ? box : layer->bounds;
        r2d_push_filtered_layer(c, layer, ops, op_count);
        c->filter_box.w = 0.0f;
        return;
    }

    if (!c->scissor_empty) {
        if (layer->bounds.w <= 0.0f || layer->bounds.h <= 0.0f) {
            /* RFC-0007 §6: empty bounds inherits the current clip bounds. */
            lx0 = c->scissor[0];
            ly0 = c->scissor[1];
            lx1 = lx0 + c->scissor[2];
            ly1 = ly0 + c->scissor[3];
            has_box = (lx1 > lx0 && ly1 > ly0);
        } else {
            LnvMat3 mp = r2d_phys_transform(c);
            float bx0, by0, bx1, by1;
            r2d_phys_bounds(&mp, layer->bounds, &bx0, &by0, &bx1, &by1);
            if (c->snapping && r2d_is_axis_aligned_positive(&c->transform)) {
                bx0 = floorf(bx0 + 0.5f);
                by0 = floorf(by0 + 0.5f);
                bx1 = floorf(bx1 + 0.5f);
                by1 = floorf(by1 + 0.5f);
            }
            has_box = r2d_intersect_box_with_scissor(c, bx0, by0, bx1, by1, &lx0, &ly0, &lx1, &ly1);
        }
    }

    (void)r2d_open_child_pass(c, LNV_R2D_STACK_LAYER, has_box, (int32_t)lx0, (int32_t)ly0, (int32_t)lx1, (int32_t)ly1,
                              1.0f, LNV_CANVAS_BLEND_NORMAL, layer->opacity * c->opacity, layer->blend, NULL,
                              "lnv_canvas_push_layer");
}

/* If one of them fails, what it has put on the stack is taken off again, and until the pop that belongs to it nothing is drawn. */

void lnv_canvas_push_transform(LnvCanvas *c, const LnvMat3 *transform)
{
    LnvR2dPushMark_ mark;
    if (!lnv_r2d_push_begin_(c, &mark)) return;
    r2d_push_transform(c, transform);
    lnv_r2d_push_end_(c, mark);
}

void lnv_canvas_push_clip_rect(LnvCanvas *c, LnvRect rect)
{
    LnvR2dPushMark_ mark;
    if (!lnv_r2d_push_begin_(c, &mark)) return;
    r2d_push_clip_rect(c, rect);
    lnv_r2d_push_end_(c, mark);
}

void lnv_canvas_push_clip_rounded_rect(LnvCanvas *c, LnvRect rect, LnvCornerRadii radii)
{
    LnvR2dPushMark_ mark;
    if (!lnv_r2d_push_begin_(c, &mark)) return;
    r2d_push_clip_rounded_rect(c, rect, radii);
    lnv_r2d_push_end_(c, mark);
}

void lnv_canvas_push_opacity(LnvCanvas *c, float opacity)
{
    LnvR2dPushMark_ mark;
    if (!lnv_r2d_push_begin_(c, &mark)) return;
    r2d_push_opacity(c, opacity);
    lnv_r2d_push_end_(c, mark);
}

void lnv_canvas_push_blend(LnvCanvas *c, LnvCanvasBlend blend)
{
    LnvR2dPushMark_ mark;
    if (!lnv_r2d_push_begin_(c, &mark)) return;
    r2d_push_blend(c, blend);
    lnv_r2d_push_end_(c, mark);
}

void lnv_canvas_push_snapping(LnvCanvas *c, bool enabled)
{
    LnvR2dPushMark_ mark;
    if (!lnv_r2d_push_begin_(c, &mark)) return;
    r2d_push_snapping(c, enabled);
    lnv_r2d_push_end_(c, mark);
}

void lnv_canvas_push_clip_path(LnvCanvas *c, const LnvPathData *path, LnvFillRule rule)
{
    LnvR2dPushMark_ mark;
    if (!lnv_r2d_push_begin_(c, &mark)) return;
    r2d_push_clip_path(c, path, rule);
    lnv_r2d_push_end_(c, mark);
}

void lnv_canvas_push_layer(LnvCanvas *c, const LnvCanvasLayer *layer)
{
    LnvR2dPushMark_ mark;
    if (!lnv_r2d_push_begin_(c, &mark)) return;
    r2d_push_layer(c, layer);
    lnv_r2d_push_end_(c, mark);
}

void lnv_canvas_pop(LnvCanvas *c)
{
    const LnvR2dStackEntry_ *e;
    if (c != NULL && lnv_r2d_at_guard_(c)) {
        c->guard.extra_pops++;   /* lnv_canvas_pop_guard tells */
        return;
    }
    if (c != NULL && c->lost_depth > 0u && c->error == LNV_OK) {
        c->lost_depth--;
        return;
    }
    if (!r2d_usable(c)) return;
    if (c->stack_depth == 0u) {
        lnv_r2d_canvas_fail_(c, LNV_ERR_PRECONDITION, "lnv_canvas_pop: state stack is empty");
        return;
    }
    e = &c->stack[--c->stack_depth];
    switch (e->kind) {
    case LNV_R2D_STACK_TRANSFORM:
        c->transform = e->u.prev_transform;
        break;
    case LNV_R2D_STACK_CLIP_SCISSOR:
        memcpy(c->scissor, e->u.scissor.prev_scissor, sizeof(c->scissor));
        c->scissor_empty = e->u.scissor.prev_scissor_empty;
        break;
    case LNV_R2D_STACK_CLIP_ANALYTICAL:
    {
        bool child_used = c->mask_used;
        memcpy(c->scissor, e->u.analytical.prev_scissor, sizeof(c->scissor));
        c->scissor_empty = e->u.analytical.prev_scissor_empty;
        c->clip_chunk = e->u.analytical.prev_clip_chunk;
        c->clip_index = e->u.analytical.prev_clip_index;
        c->has_analytical_clip = e->u.analytical.prev_has_analytical;
        c->has_mask_clip = e->u.analytical.prev_has_mask;
        c->mask_tex_id = e->u.analytical.prev_mask_tex_id;
        c->mask_pass = e->u.analytical.prev_mask_pass;
        c->mask_used = e->u.analytical.prev_mask_used || child_used;
        c->cur_clip_entry = e->u.analytical.prev_clip_entry;
        break;
    }
    case LNV_R2D_STACK_CLIP_PATH:
    {
        bool child_used = c->mask_used;
        if (!child_used && e->u.analytical.own_mask_pass != UINT32_MAX) {
            lnv_r2d_pass_discard_empty_(c->r2d, e->u.analytical.own_mask_pass);
        }
        memcpy(c->scissor, e->u.analytical.prev_scissor, sizeof(c->scissor));
        c->scissor_empty = e->u.analytical.prev_scissor_empty;
        c->clip_chunk = e->u.analytical.prev_clip_chunk;
        c->clip_index = e->u.analytical.prev_clip_index;
        c->has_analytical_clip = e->u.analytical.prev_has_analytical;
        c->has_mask_clip = e->u.analytical.prev_has_mask;
        c->mask_tex_id = e->u.analytical.prev_mask_tex_id;
        c->mask_pass = e->u.analytical.prev_mask_pass;
        c->mask_used = e->u.analytical.prev_mask_used || (child_used && e->u.analytical.prev_has_mask);
        c->cur_clip_entry = e->u.analytical.prev_clip_entry;
        if (c->layer_depth > 0u) c->layer_depth--;
        break;
    }
    case LNV_R2D_STACK_LAYER:
    case LNV_R2D_STACK_CLIP_MASK:
    {
        uint32_t child_pass = e->u.layer.child_pass;
        float comp_opacity = e->u.layer.composite_opacity;
        LnvCanvasBlend comp_blend = e->u.layer.composite_blend;

        if (e->u.layer.pop != NULL) {
            c->stack_depth++;   /* it is not over yet */
            e->u.layer.pop(c);
            return;
        }

        c->current_pass = e->u.layer.prev_pass;
        c->pass_origin_x = e->u.layer.prev_origin_x;
        c->pass_origin_y = e->u.layer.prev_origin_y;
        c->pass_w = e->u.layer.prev_pass_w;
        c->pass_h = e->u.layer.prev_pass_h;
        memcpy(c->scissor, e->u.layer.prev_scissor, sizeof(c->scissor));
        c->scissor_empty = e->u.layer.prev_scissor_empty;
        c->clip_chunk = e->u.layer.prev_clip_chunk;
        c->clip_index = e->u.layer.prev_clip_index;
        c->has_analytical_clip = e->u.layer.prev_has_analytical;
        c->has_mask_clip = e->u.layer.prev_has_mask;
        c->mask_tex_id = e->u.layer.prev_mask_tex_id;
        c->mask_pass = e->u.layer.prev_mask_pass;
        c->mask_used = e->u.layer.prev_mask_used;
        c->cur_clip_entry = e->u.layer.prev_clip_entry;
        c->opacity = e->u.layer.prev_opacity;
        c->blend = e->u.layer.prev_blend;
        if (c->layer_depth > 0u) c->layer_depth--;

        if (child_pass != UINT32_MAX && child_pass < c->r2d->pass_count) {
            const LnvR2dPass_ *cp = &c->r2d->passes[child_pass];
            bool draw = !c->scissor_empty && comp_opacity > 0.0f, enlarge = false;
            LnvR2dBox_ box;
            float uv[4];
            lnv_r2d_pass_complete_(c->r2d, child_pass);
            if (cp->item_count == 0u) {
                lnv_r2d_pass_discard_empty_(c->r2d, child_pass);
                draw = false;
            }
            box.x0 = cp->origin_x;
            box.y0 = cp->origin_y;
            box.x1 = cp->origin_x + (int32_t)cp->width;
            box.y1 = cp->origin_y + (int32_t)cp->height;
            uv[0] = uv[1] = 0.0f;
            uv[2] = (float)cp->width / (float)cp->tex_w;
            uv[3] = (float)cp->height / (float)cp->tex_h;
#if LNV_RENDER2D_HAS_FILTERS
            if (draw && e->u.layer.filters != NULL) {
                LnvR2dFilterOut_ out;
                LnvResult fr = lnv_r2d_filter_emit_(c, e->u.layer.filters, child_pass, &out);
                if (fr != LNV_OK) {
                    lnv_r2d_canvas_fail_(c, fr, "lnv_canvas_pop: failed to record layer filters");
                    return;
                }
                draw = out.pass != UINT32_MAX;
                cp = &c->r2d->passes[draw ? out.pass : child_pass];   /* `passes` may have moved */
                box = out.box;
                memcpy(uv, out.uv, sizeof(uv));
                enlarge = out.enlarge;
            }
#endif
            if (e->u.layer.composite != NULL) {   /* blend.c, warp.c; nothing drawn in the layer: NULL */
                if (!c->scissor_empty) e->u.layer.composite(c, e, draw ? cp : NULL, &box, uv);
                draw = false;
            }
            if (draw) {
                float lx0 = (float)(box.x0 - c->pass_origin_x);
                float ly0 = (float)(box.y0 - c->pass_origin_y);
                LnvR2dInstance_ inst;
                LnvR2dDrawItem_ item;
                LnvResult res;
                float pw = (float)(box.x1 - box.x0);
                float ph = (float)(box.y1 - box.y0);
                float hx = pw * 0.5f;
                float hy = ph * 0.5f;

                memset(&inst, 0, sizeof(inst));
                inst.quad[0] = 0.0f; inst.quad[1] = 0.0f;
                inst.quad[2] = hx;   inst.quad[3] = hy;
                inst.xform_m[0] = 1.0f; inst.xform_m[1] = 0.0f;
                inst.xform_m[2] = 0.0f; inst.xform_m[3] = 1.0f;
                inst.xform_t_size[0] = lx0 + hx;
                inst.xform_t_size[1] = ly0 + hy;
                inst.xform_t_size[2] = hx;
                inst.xform_t_size[3] = hy;
                memcpy(inst.params, uv, sizeof(uv));
                inst.paint0[0] = comp_opacity;
                inst.paint0[1] = comp_opacity;
                inst.paint0[2] = comp_opacity;
                inst.paint0[3] = comp_opacity;
                inst.paint1[1] = 1.0f;
                inst.paint1[2] = 1.0f; /* axis-aligned 1:1 physical pixel alignment */
                inst.meta[0] = (float)LNV_R2D_KIND_IMAGE_RGBA;
                inst.meta[1] = lnv_r2d_is_stored_(c, cp->format, cp->format) ? 1.0f : 0.0f;
                inst.meta[2] = (float)(enlarge ? LNV_R2D_TEX_EXTRA_LIN : LNV_R2D_TEX_EXTRA_NEAREST);
                inst.meta[3] = (float)c->clip_index;

                memset(&item, 0, sizeof(item));
                item.inst = inst;
                item.blend = comp_blend;
                item.scissor[0] = c->scissor[0];
                item.scissor[1] = c->scissor[1];
                item.scissor[2] = c->scissor[2];
                item.scissor[3] = c->scissor[3];
                item.clip_chunk = c->clip_chunk;
                item.pass_idx = c->current_pass;
                item.extra_tex_id = cp->tex.id;
                item.mask_tex_id = c->has_mask_clip ? c->mask_tex_id : 0u;
                if (c->has_mask_clip) c->mask_used = true;
                res = lnv_r2d_push_item_(c->r2d, &item);
                if (res != LNV_OK) {
                    lnv_r2d_canvas_fail_(c, res, "lnv_canvas_pop: out of memory recording layer composite");
                }
            }
        }
        break;
    }
    case LNV_R2D_STACK_OPACITY:
        c->opacity = e->u.prev_opacity;
        break;
    case LNV_R2D_STACK_BLEND:
        c->blend = e->u.prev_blend;
        break;
    case LNV_R2D_STACK_SNAPPING:
        c->snapping = e->u.prev_snapping;
        break;
    default:
        break;
    }
}

/* ---- Rect & Rounded Rect (fill + stroke) ----------------------------------------------------- */

static void r2d_draw_rrect_impl(LnvCanvas *c, LnvRect rect, LnvCornerRadii radii,
                                const LnvStroke *stroke, const LnvPaint *paint, const char *fn)
{
    LnvR2dInstance_ inst;
    LnvMat3 mp, local_from_dip;
    float mx, my;
    float stroke_w = 0.0f;
    float align_off = 0.0f;
    float out_ext = 0.0f;
    bool snap;

    if (!r2d_usable(c)) return;
    if (!r2d_finite_rect(rect) || !r2d_finite_radii(radii)) {
        lnv_r2d_canvas_fail_(c, LNV_ERR_INVALID_ARGUMENT, "%s: non-finite rect or radii", fn);
        return;
    }
    if (stroke != NULL && !r2d_validate_stroke(c, stroke, fn)) return;
    if (!r2d_validate_paint(c, paint, fn)) return;
    if (rect.w <= 0.0f || rect.h <= 0.0f) return;

    memset(&inst, 0, sizeof(inst));
    mp = r2d_phys_transform(c);
    snap = c->snapping && r2d_is_axis_aligned_positive(&c->transform);

    if (snap) {
        float sx = mp.m[0], sy = mp.m[4];
        float px0 = floorf(mp.m[6] + rect.x * sx + 0.5f);
        float py0 = floorf(mp.m[7] + rect.y * sy + 0.5f);
        float px1 = floorf(mp.m[6] + (rect.x + rect.w) * sx + 0.5f);
        float py1 = floorf(mp.m[7] + (rect.y + rect.h) * sy + 0.5f);
        float pw = px1 - px0;
        float ph = py1 - py0;
        float pcx, pcy, rs;
        if (pw <= 0.0f || ph <= 0.0f) return;
        pcx = 0.5f * (px0 + px1);
        pcy = 0.5f * (py0 + py1);

        rs = sx < sy ? sx : sy;
        radii = r2d_clamp_radii(radii, rect.w, rect.h);
        radii.top_left *= rs;
        radii.top_right *= rs;
        radii.bottom_right *= rs;
        radii.bottom_left *= rs;
        radii = r2d_clamp_radii(radii, pw, ph);

        if (stroke != NULL) {
            /* RFC-0007 §2: stroke width snaps to integer physical pixels >= 1. */
            float sw_px = floorf(stroke->width * rs + 0.5f);
            if (sw_px < 1.0f) sw_px = 1.0f;
            stroke_w = sw_px;
            if (stroke->align == LNV_STROKE_INSIDE) {
                align_off = stroke_w * 0.5f;
                out_ext = 0.0f;
            } else if (stroke->align == LNV_STROKE_OUTSIDE) {
                align_off = -stroke_w * 0.5f;
                out_ext = stroke_w;
            } else {
                /* CENTER: if odd physical width, shift outer/inner by integer pixels?
                 * Even width -> half is integer; odd width -> round out_ext/in_ext cleanly so
                 * snapped CENTER stroke remains pixel-aligned on both edges! */
                float half = stroke_w * 0.5f;
                float out_snap = floorf(half);
                float in_snap = stroke_w - out_snap;
                out_ext = out_snap;
                align_off = 0.5f * (in_snap - out_snap);
            }
        }

        inst.xform_m[0] = 1.0f; inst.xform_m[1] = 0.0f;
        inst.xform_m[2] = 0.0f; inst.xform_m[3] = 1.0f;
        inst.xform_t_size[0] = pcx;
        inst.xform_t_size[1] = pcy;
        inst.xform_t_size[2] = pw * 0.5f;
        inst.xform_t_size[3] = ph * 0.5f;
        inst.quad[0] = 0.0f;
        inst.quad[1] = 0.0f;
        inst.quad[2] = pw * 0.5f + out_ext + 1.5f;
        inst.quad[3] = ph * 0.5f + out_ext + 1.5f;
        inst.paint1[2] = 1.0f; /* axis-aligned in physical pixels */

        /* local_from_dip maps DIP -> physical pixels centered at (pcx, pcy). */
        local_from_dip = lnv_mat3_mul(lnv_mat3_translate(-pcx, -pcy), mp);
    } else {
        float cx = rect.x + rect.w * 0.5f;
        float cy = rect.y + rect.h * 0.5f;
        float hx = rect.w * 0.5f;
        float hy = rect.h * 0.5f;
        LnvVec2 ctr_phys = lnv_mat3_transform_point(mp, lnv_vec2(cx, cy));

        radii = r2d_clamp_radii(radii, rect.w, rect.h);
        if (stroke != NULL) {
            stroke_w = stroke->width;
            if (stroke->align == LNV_STROKE_INSIDE) {
                align_off = stroke_w * 0.5f;
                out_ext = 0.0f;
            } else if (stroke->align == LNV_STROKE_OUTSIDE) {
                align_off = -stroke_w * 0.5f;
                out_ext = stroke_w;
            } else {
                align_off = 0.0f;
                out_ext = stroke_w * 0.5f;
            }
        }

        inst.xform_m[0] = mp.m[0]; inst.xform_m[1] = mp.m[1];
        inst.xform_m[2] = mp.m[3]; inst.xform_m[3] = mp.m[4];
        inst.xform_t_size[0] = ctr_phys.x;
        inst.xform_t_size[1] = ctr_phys.y;
        inst.xform_t_size[2] = hx;
        inst.xform_t_size[3] = hy;
        r2d_aa_margin(inst.xform_m, 1.5f, &mx, &my);
        inst.quad[0] = 0.0f;
        inst.quad[1] = 0.0f;
        inst.quad[2] = hx + out_ext + mx;
        inst.quad[3] = hy + out_ext + my;
        inst.paint1[2] = r2d_is_axis_aligned_any(&c->transform) ? 1.0f : 0.0f;

        local_from_dip = lnv_mat3_translate(-cx, -cy);
    }

    inst.params[0] = radii.top_left;
    inst.params[1] = radii.top_right;
    inst.params[2] = radii.bottom_right;
    inst.params[3] = radii.bottom_left;
    inst.extra[0] = stroke_w;
    inst.extra[1] = align_off;
    inst.meta[0] = (float)LNV_R2D_KIND_RRECT;
    inst.meta[2] = (float)LNV_R2D_TEX_NONE;

    if (!r2d_fill_paint(c, paint, &local_from_dip, 0.0f, &inst)) return;
    r2d_emit_item(c, &inst);
}

void lnv_canvas_fill_rect(LnvCanvas *c, LnvRect rect, const LnvPaint *paint)
{
    r2d_draw_rrect_impl(c, rect, lnv_corner_radii(0.0f), NULL, paint, "lnv_canvas_fill_rect");
}

void lnv_canvas_fill_rounded_rect(LnvCanvas *c, LnvRect rect, LnvCornerRadii radii, const LnvPaint *paint)
{
    r2d_draw_rrect_impl(c, rect, radii, NULL, paint, "lnv_canvas_fill_rounded_rect");
}

void lnv_canvas_stroke_rect(LnvCanvas *c, LnvRect rect, const LnvStroke *stroke, const LnvPaint *paint)
{
    r2d_draw_rrect_impl(c, rect, lnv_corner_radii(0.0f), stroke, paint, "lnv_canvas_stroke_rect");
}

void lnv_canvas_stroke_rounded_rect(LnvCanvas *c, LnvRect rect, LnvCornerRadii radii,
                                    const LnvStroke *stroke, const LnvPaint *paint)
{
    r2d_draw_rrect_impl(c, rect, radii, stroke, paint, "lnv_canvas_stroke_rounded_rect");
}

/* ---- Ellipse (fill + stroke, no pixel snapping per RFC-0007 §2) ------------------------------ */

static void r2d_draw_ellipse_impl(LnvCanvas *c, LnvRect bounds, const LnvStroke *stroke,
                                  const LnvPaint *paint, const char *fn)
{
    LnvR2dInstance_ inst;
    LnvMat3 mp, local_from_dip;
    LnvVec2 ctr_phys;
    float cx, cy, rx, ry, mx, my;
    float stroke_w = 0.0f, align_off = 0.0f, out_ext = 0.0f;

    if (!r2d_usable(c)) return;
    if (!r2d_finite_rect(bounds)) {
        lnv_r2d_canvas_fail_(c, LNV_ERR_INVALID_ARGUMENT, "%s: non-finite bounds", fn);
        return;
    }
    if (stroke != NULL && !r2d_validate_stroke(c, stroke, fn)) return;
    if (!r2d_validate_paint(c, paint, fn)) return;
    if (bounds.w <= 0.0f || bounds.h <= 0.0f) return;

    cx = bounds.x + bounds.w * 0.5f;
    cy = bounds.y + bounds.h * 0.5f;
    rx = bounds.w * 0.5f;
    ry = bounds.h * 0.5f;
    mp = r2d_phys_transform(c);
    ctr_phys = lnv_mat3_transform_point(mp, lnv_vec2(cx, cy));

    if (stroke != NULL) {
        stroke_w = stroke->width;
        if (stroke->align == LNV_STROKE_INSIDE) {
            align_off = stroke_w * 0.5f;
            out_ext = 0.0f;
        } else if (stroke->align == LNV_STROKE_OUTSIDE) {
            align_off = -stroke_w * 0.5f;
            out_ext = stroke_w;
        } else {
            align_off = 0.0f;
            out_ext = stroke_w * 0.5f;
        }
    }

    memset(&inst, 0, sizeof(inst));
    inst.xform_m[0] = mp.m[0]; inst.xform_m[1] = mp.m[1];
    inst.xform_m[2] = mp.m[3]; inst.xform_m[3] = mp.m[4];
    inst.xform_t_size[0] = ctr_phys.x;
    inst.xform_t_size[1] = ctr_phys.y;
    inst.xform_t_size[2] = rx;
    inst.xform_t_size[3] = ry;
    r2d_aa_margin(inst.xform_m, 1.5f, &mx, &my);
    inst.quad[0] = 0.0f;
    inst.quad[1] = 0.0f;
    inst.quad[2] = rx + out_ext + mx;
    inst.quad[3] = ry + out_ext + my;
    inst.extra[0] = stroke_w;
    inst.extra[1] = align_off;
    inst.meta[0] = (float)LNV_R2D_KIND_ELLIPSE;
    inst.meta[2] = (float)LNV_R2D_TEX_NONE;

    local_from_dip = lnv_mat3_translate(-cx, -cy);
    if (!r2d_fill_paint(c, paint, &local_from_dip, 0.0f, &inst)) return;
    r2d_emit_item(c, &inst);
}

void lnv_canvas_fill_ellipse(LnvCanvas *c, LnvRect bounds, const LnvPaint *paint)
{
    r2d_draw_ellipse_impl(c, bounds, NULL, paint, "lnv_canvas_fill_ellipse");
}

void lnv_canvas_stroke_ellipse(LnvCanvas *c, LnvRect bounds, const LnvStroke *stroke, const LnvPaint *paint)
{
    r2d_draw_ellipse_impl(c, bounds, stroke, paint, "lnv_canvas_stroke_ellipse");
}

/* ---- Arc (stroke, no pixel snapping per RFC-0007 §2) ----------------------------------------- */

void lnv_canvas_stroke_arc(LnvCanvas *c, LnvVec2 center, float radius, float start_angle,
                           float sweep_angle, const LnvStroke *stroke, const LnvPaint *paint)
{
    LnvR2dInstance_ inst;
    LnvMat3 mp, rot_inv, local_from_dip;
    LnvVec2 ctr_phys;
    float hw, mx, my, mid_ang = 0.0f, ap, ca = 1.0f, sa = 0.0f;
    bool is_full;

    if (!r2d_usable(c)) return;
    if (!r2d_finite_vec2(center) || !r2d_finite_f(radius) || !r2d_finite_f(start_angle) ||
        !r2d_finite_f(sweep_angle)) {
        lnv_r2d_canvas_fail_(c, LNV_ERR_INVALID_ARGUMENT, "lnv_canvas_stroke_arc: non-finite argument");
        return;
    }
    if (radius < 0.0f) {
        lnv_r2d_canvas_fail_(c, LNV_ERR_INVALID_ARGUMENT, "lnv_canvas_stroke_arc: radius must be >= 0");
        return;
    }
    if (!r2d_validate_stroke(c, stroke, "lnv_canvas_stroke_arc")) return;
    if (!r2d_validate_paint(c, paint, "lnv_canvas_stroke_arc")) return;
    if (radius <= 0.0f || sweep_angle == 0.0f) return;

    hw = stroke->width * 0.5f;
    is_full = fabsf(sweep_angle) >= LNV_R2D_TWO_PI;
    if (!is_full) {
        float st = start_angle;
        float sw = sweep_angle;
        if (sw < 0.0f) {
            st += sw;
            sw = -sw;
        }
        ap = sw * 0.5f;
        mid_ang = st + ap;
        ca = cosf(mid_ang);
        sa = sinf(mid_ang);
    } else {
        ap = LNV_R2D_PI;
    }

    mp = r2d_phys_transform(c);
    ctr_phys = lnv_mat3_transform_point(mp, center);

    memset(&inst, 0, sizeof(inst));
    /* Fold rotation by mid_ang into xform_m: mp * R(mid_ang). */
    inst.xform_m[0] = mp.m[0] * ca + mp.m[3] * sa;
    inst.xform_m[1] = mp.m[1] * ca + mp.m[4] * sa;
    inst.xform_m[2] = -mp.m[0] * sa + mp.m[3] * ca;
    inst.xform_m[3] = -mp.m[1] * sa + mp.m[4] * ca;
    inst.xform_t_size[0] = ctr_phys.x;
    inst.xform_t_size[1] = ctr_phys.y;
    inst.xform_t_size[2] = radius;
    inst.xform_t_size[3] = hw;

    r2d_aa_margin(inst.xform_m, 1.5f, &mx, &my);
    {
        float cap_ext = (stroke->cap == LNV_STROKE_CAP_SQUARE) ? (hw * 1.42f) : hw;
        inst.quad[0] = 0.0f;
        inst.quad[1] = 0.0f;
        inst.quad[2] = radius + cap_ext + mx;
        inst.quad[3] = radius + cap_ext + my;
    }
    inst.params[0] = cosf(ap);
    inst.params[1] = sinf(ap);
    inst.params[2] = (float)stroke->cap;
    inst.params[3] = is_full ? 1.0f : 0.0f;
    inst.meta[0] = (float)LNV_R2D_KIND_ARC;
    inst.meta[2] = (float)LNV_R2D_TEX_NONE;

    rot_inv = lnv_mat3_rotate(-mid_ang);
    local_from_dip = lnv_mat3_mul(rot_inv, lnv_mat3_translate(-center.x, -center.y));
    if (!r2d_fill_paint(c, paint, &local_from_dip, mid_ang, &inst)) return;
    r2d_emit_item(c, &inst);
}

/* ---- Line & Polyline ------------------------------------------------------------------------- */

static void r2d_emit_line_seg(LnvCanvas *c, LnvVec2 from, LnvVec2 to, LnvStrokeCap cap,
                              float width, const LnvPaint *paint)
{
    LnvR2dInstance_ inst;
    LnvMat3 mp = r2d_phys_transform(c);
    LnvMat3 local_from_dip;
    float dx = to.x - from.x;
    float dy = to.y - from.y;
    float len = sqrtf(dx * dx + dy * dy);
    float mx, my;
    bool snap_axis = c->snapping && r2d_is_axis_aligned_positive(&c->transform) &&
                     (fabsf(dx) < 1e-6f || fabsf(dy) < 1e-6f);

    if (len < 1e-6f) {
        if (cap == LNV_STROKE_CAP_BUTT) return;
        dx = 1.0f;
        dy = 0.0f;
        len = 0.0f;
        snap_axis = false;
    }

    memset(&inst, 0, sizeof(inst));

    if (snap_axis && len > 0.0f) {
        /* RFC-0007 §2: axis-aligned line snaps width to integer physical px >= 1;
         * if odd physical width, center snaps to pixel center (floor + 0.5). */
        bool horiz = fabsf(dy) < 1e-6f;
        float sx = mp.m[0], sy = mp.m[4];
        float scale_t = horiz ? sy : sx;
        float w_px = floorf(width * scale_t + 0.5f);
        bool odd;
        float p0x = mp.m[6] + from.x * sx;
        float p0y = mp.m[7] + from.y * sy;
        float p1x = mp.m[6] + to.x * sx;
        float p1y = mp.m[7] + to.y * sy;
        float pcx, pcy, hl_px, hw_px;
        float ang = horiz ? 0.0f : (LNV_R2D_PI * 0.5f);

        if (!(w_px >= 1.0f)) w_px = 1.0f;
        /* Above 2^24 every single-precision float is an even integer; guard cast against uint32_t overflow (08#5). */
        odd = (w_px < 16777216.0f) && ((((uint32_t)w_px) & 1u) != 0u);
        hw_px = w_px * 0.5f;

        if (horiz) {
            float x0 = floorf((p0x < p1x ? p0x : p1x) + 0.5f);
            float x1 = floorf((p0x > p1x ? p0x : p1x) + 0.5f);
            float yc = odd ? (floorf(p0y) + 0.5f) : floorf(p0y + 0.5f);
            pcx = 0.5f * (x0 + x1);
            pcy = yc;
            hl_px = 0.5f * (x1 - x0);
            inst.xform_m[0] = 1.0f; inst.xform_m[1] = 0.0f;
            inst.xform_m[2] = 0.0f; inst.xform_m[3] = 1.0f;
            inst.paint1[2] = 1.0f;
            local_from_dip = lnv_mat3_mul(lnv_mat3_translate(-pcx, -pcy), mp);
        } else {
            float y0 = floorf((p0y < p1y ? p0y : p1y) + 0.5f);
            float y1 = floorf((p0y > p1y ? p0y : p1y) + 0.5f);
            float xc = odd ? (floorf(p0x) + 0.5f) : floorf(p0x + 0.5f);
            pcx = xc;
            pcy = 0.5f * (y0 + y1);
            hl_px = 0.5f * (y1 - y0);
            /* Rotate local +X -> physical +Y (90 deg cw). */
            inst.xform_m[0] = 0.0f;  inst.xform_m[1] = 1.0f;
            inst.xform_m[2] = -1.0f; inst.xform_m[3] = 0.0f;
            /* Not identity xform_m (rotated 90 deg), so shader uses exact SDF box with Jx/Jy = 1. */
            inst.paint1[2] = 0.0f;
            local_from_dip = lnv_mat3_mul(lnv_mat3_rotate(-ang),
                                          lnv_mat3_mul(lnv_mat3_translate(-pcx, -pcy), mp));
        }

        inst.xform_t_size[0] = pcx;
        inst.xform_t_size[1] = pcy;
        inst.xform_t_size[2] = hl_px;
        inst.xform_t_size[3] = hw_px;
        inst.quad[0] = 0.0f;
        inst.quad[1] = 0.0f;
        inst.quad[2] = hl_px + hw_px + 1.5f;
        inst.quad[3] = hw_px + 1.5f;
        inst.params[0] = (float)(cap | cap << 2);   /* of the start and of the end */
        inst.meta[0] = (float)LNV_R2D_KIND_LINE;
        inst.meta[2] = (float)LNV_R2D_TEX_NONE;

        if (!r2d_fill_paint(c, paint, &local_from_dip, ang, &inst)) return;
        r2d_emit_item(c, &inst);
        return;
    }

    {
        float ux = (len > 0.0f) ? (dx / len) : 1.0f;
        float uy = (len > 0.0f) ? (dy / len) : 0.0f;
        float midx = 0.5f * (from.x + to.x);
        float midy = 0.5f * (from.y + to.y);
        float hl = len * 0.5f;
        float hw = width * 0.5f;
        float ang = atan2f(uy, ux);
        LnvVec2 mid_phys = lnv_mat3_transform_point(mp, lnv_vec2(midx, midy));
        LnvMat3 rot_inv;

        inst.xform_m[0] = mp.m[0] * ux + mp.m[3] * uy;
        inst.xform_m[1] = mp.m[1] * ux + mp.m[4] * uy;
        inst.xform_m[2] = -mp.m[0] * uy + mp.m[3] * ux;
        inst.xform_m[3] = -mp.m[1] * uy + mp.m[4] * ux;
        inst.xform_t_size[0] = mid_phys.x;
        inst.xform_t_size[1] = mid_phys.y;
        inst.xform_t_size[2] = hl;
        inst.xform_t_size[3] = hw;
        r2d_aa_margin(inst.xform_m, 1.5f, &mx, &my);
        inst.quad[0] = 0.0f;
        inst.quad[1] = 0.0f;
        inst.quad[2] = hl + ((cap != LNV_STROKE_CAP_BUTT) ? hw : 0.0f) + mx;
        inst.quad[3] = hw + my;
        inst.params[0] = (float)(cap | cap << 2);   /* of the start and of the end */
        inst.meta[0] = (float)LNV_R2D_KIND_LINE;
        inst.meta[2] = (float)LNV_R2D_TEX_NONE;

        rot_inv = lnv_mat3_rotate(-ang);
        local_from_dip = lnv_mat3_mul(rot_inv, lnv_mat3_translate(-midx, -midy));
        if (!r2d_fill_paint(c, paint, &local_from_dip, ang, &inst)) return;
        r2d_emit_item(c, &inst);
    }
}

/* ---- Paths as straight pieces, one instance each ---- */

/* The line that divides the pixels between two pieces, in pixels: those with dot(n, centre) >= c belong to the second one. */
typedef struct R2dCut_ {
    float n[2], c;
} R2dCut_;

typedef struct R2dPiece_ {
    double from[2], dir[2], len;      /* DIP */
    uint32_t cap[2];                  /* LnvStrokeCap, or R2D_CAP_ON */
    double ext[2];                    /* how far it reaches over its ends */
    R2dCut_ cut[2];                   /* at the start and at the end */
} R2dPiece_;

#define R2D_CAP_ON 3u                 /* goes on until the cut: a pointed corner, or hardly a corner at all */
#define R2D_CAP_CUT 16u               /* added to the caps of a piece that has cuts */

/* Where a meets b. False if the two do not divide the pixels between them as they should: BEVEL, and bends that are too sharp for
 * the length of a piece. `px`: a pixel in DIP, at most. */
static bool r2d_join_pieces(const LnvMat3 *mp, const LnvStroke *stroke, double px, R2dPiece_ *a, R2dPiece_ *b)
{
    double hw = 0.5 * (double)stroke->width, limit = stroke->miter_limit == 0.0f ? 4.0 : (double)stroke->miter_limit;
    double sine = fabs(a->dir[0] * b->dir[1] - a->dir[1] * b->dir[0]), cosine = a->dir[0] * b->dir[0] + a->dir[1] * b->dir[1];
    double back = 1.0 + cosine;   /* 0 for a line that goes back on itself, but for rounding, which can make anything of the next one then */
    double half = sine / back, tip = sqrt(1.0 + half * half);   /* tangent, and 1 / cosine, of half of the angle */
    double fx = a->dir[0] + b->dir[0], fy = a->dir[1] + b->dir[1];
    double lx, ly, len, x, y;
    R2dCut_ cut;
    if (!(back > 1e-9) || !((hw + px) * half <= 0.5 * (a->len < b->len ? a->len : b->len))) return false;
    if (hw * (tip - 1.0) > 0.05 * px) {   /* a corner, not a bend: the kinds of joins can be told apart */
        if (stroke->join == LNV_STROKE_JOIN_ROUND) {
            a->cap[1] = b->cap[0] = (uint32_t)LNV_STROKE_CAP_ROUND;
        } else if (stroke->join != LNV_STROKE_JOIN_MITER || !(tip <= limit)) {
            return false;
        }
    }
    a->ext[1] = b->ext[0] = a->cap[1] == R2D_CAP_ON ? hw * half : hw;
    /* The line halves the angle, in DIP; its normal, in pixels, points to b. */
    lx = (double)mp->m[0] * -fy + (double)mp->m[3] * fx;
    ly = (double)mp->m[1] * -fy + (double)mp->m[4] * fx;
    len = hypot(lx, ly);
    x = (double)mp->m[0] * b->from[0] + (double)mp->m[3] * b->from[1] + (double)mp->m[6];
    y = (double)mp->m[1] * b->from[0] + (double)mp->m[4] * b->from[1] + (double)mp->m[7];
    if (ly * ((double)mp->m[0] * fx + (double)mp->m[3] * fy) - lx * ((double)mp->m[1] * fx + (double)mp->m[4] * fy) < 0.0) len = -len;
    cut.n[0] = (float)(ly / len);
    cut.n[1] = (float)(-lx / len);
    /* Not through the centres of pixels, as it often would: there, rounding could give a pixel to both or to none. */
    cut.c = (float)((double)cut.n[0] * x + (double)cut.n[1] * y + 0.0137);
    if (!isfinite(cut.n[0]) || !isfinite(cut.n[1]) || !isfinite(cut.c)) return false;
    a->cut[1] = b->cut[0] = cut;
    return true;
}

static void r2d_emit_piece(LnvCanvas *c, const LnvMat3 *mp, const R2dPiece_ *q, float width, const LnvR2dInstance_ *paint)
{
    LnvR2dInstance_ inst = *paint;   /* in DIP */
    float ux = (float)q->dir[0], uy = (float)q->dir[1], hl = (float)(0.5 * q->len), mx, my;
    float cx = (float)(q->from[0] + 0.5 * q->len * q->dir[0]), cy = (float)(q->from[1] + 0.5 * q->len * q->dir[1]);
    LnvVec2 mid = lnv_mat3_transform_point(*mp, lnv_vec2(cx, cy));
    uint32_t mode = (uint32_t)paint->meta[1] & 3u, i;
    float px;   /* a pixel across the piece, in DIP */
    if (mode != 0u) {   /* the same gradient, seen along the piece */
        float x = paint->paint0[0] - cx, y = paint->paint0[1] - cy;
        inst.paint0[0] = x * ux + y * uy;
        inst.paint0[1] = y * ux - x * uy;
        if (mode == (uint32_t)LNV_PAINT_LINEAR_GRADIENT) {
            inst.paint0[2] = paint->paint0[2] * ux + paint->paint0[3] * uy;
            inst.paint0[3] = paint->paint0[3] * ux - paint->paint0[2] * uy;
        } else if (mode == (uint32_t)LNV_PAINT_CONIC_GRADIENT) {
            inst.paint0[2] = paint->paint0[2] - atan2f(uy, ux);
        }
    }
    inst.xform_m[0] = mp->m[0] * ux + mp->m[3] * uy;
    inst.xform_m[1] = mp->m[1] * ux + mp->m[4] * uy;
    inst.xform_m[2] = -mp->m[0] * uy + mp->m[3] * ux;
    inst.xform_m[3] = -mp->m[1] * uy + mp->m[4] * ux;
    inst.xform_t_size[0] = mid.x;
    inst.xform_t_size[1] = mid.y;
    inst.xform_t_size[2] = hl;
    px = hypotf(inst.xform_m[0], inst.xform_m[1]) / fabsf(inst.xform_m[0] * inst.xform_m[3] - inst.xform_m[1] * inst.xform_m[2]);
    if (width < px) {   /* a pixel wide and fainter: the shader measures distances, which gives too much of a thin line */
        for (i = 0u; i < 4u && mode == 0u; ++i) inst.paint0[i] *= width / px;
        inst.paint1[1] *= width / px;
        width = px;
    }
    inst.xform_t_size[3] = 0.5f * width;
    r2d_aa_margin(inst.xform_m, 1.5f, &mx, &my);
    inst.quad[0] = 0.5f * (float)(q->ext[1] - q->ext[0]);
    inst.quad[1] = 0.0f;
    inst.quad[2] = hl + 0.5f * (float)(q->ext[1] + q->ext[0]) + mx;
    inst.quad[3] = 0.5f * width + my;
    inst.params[0] = (float)(R2D_CAP_CUT | q->cap[0] | q->cap[1] << 2);
    inst.params[1] = q->cut[0].n[0];
    inst.params[2] = q->cut[0].n[1];
    inst.params[3] = q->cut[0].c;
    inst.extra[0] = q->cut[1].n[0];
    inst.extra[1] = q->cut[1].n[1];
    inst.extra[2] = q->cut[1].c;
    inst.extra[3] = 0.0f;
    inst.meta[0] = (float)LNV_R2D_KIND_LINE;
    r2d_emit_item(c, &inst);
}

/* False if this path has to be made of triangles; then nothing is drawn. */
static bool r2d_stroke_pieces(LnvCanvas *c, const LnvPathData *path, const LnvStroke *stroke, const LnvPaint *paint, const LnvMat3 *mp)
{
    LnvArena *arena = &c->r2d->frame_arena;
    double det = fabs((double)mp->m[0] * mp->m[4] - (double)mp->m[1] * mp->m[3]);
    double scale = hypot(hypot((double)mp->m[0], (double)mp->m[1]), hypot((double)mp->m[3], (double)mp->m[4])), px = scale / det, hw = 0.5 * (double)stroke->width;
    LnvR2dFlatPath_ flat;
    LnvR2dInstance_ inst;
    LnvMat3 id = lnv_mat3_identity();
    R2dPiece_ *all;
    uint32_t i, k, n = 0u;
    LnvResult res;

    if (!isfinite(px)) return false;
    res = lnv_r2d_path_flatten_(arena, path, mp, 0.25, &flat);
    if (res != LNV_OK) {
        r2d_fail_path(c, res, "lnv_canvas_stroke_path");
        return true;
    }
    if (flat.point_count == 0u) return true;
    all = (R2dPiece_ *)lnv_arena_alloc(arena, (size_t)flat.point_count * sizeof(R2dPiece_), LNV_R2D_ALIGNOF(R2dPiece_));
    if (all == NULL) {
        lnv_r2d_canvas_fail_(c, LNV_ERR_OUT_OF_MEMORY, "lnv_canvas_stroke_path: out of memory");
        return true;
    }
    for (i = 0u; i < flat.contour_count; ++i) {
        const LnvR2dFlatContour_ *q = &flat.contours[i];
        const double(*pts)[2] = (const double(*)[2])flat.points + q->first;
        uint32_t first = n, count = q->closed ? q->count : q->count - 1u;
        for (k = 0u; k < count || (count == 0u && k == 0u); ++k) {
            const double *a = pts[k], *b = pts[k + 1u < q->count ? k + 1u : 0u];
            double dx = b[0] - a[0], dy = b[1] - a[1], len = hypot(dx, dy);
            R2dPiece_ *s = &all[n];
            if (len <= 1e-6) {
                if (count != 0u || stroke->cap == LNV_STROKE_CAP_BUTT) continue;
                dx = len = 1.0;   /* a dot */
                dy = 0.0;
            }
            memset(s, 0, sizeof(*s));
            s->from[0] = a[0];
            s->from[1] = a[1];
            s->dir[0] = dx / len;
            s->dir[1] = dy / len;
            s->len = count == 0u ? 0.0 : len;
            s->cap[0] = s->cap[1] = R2D_CAP_ON;
            s->cut[0].c = -1.0f;   /* none: 0 >= -1, and not 0 >= 1 */
            s->cut[1].c = 1.0f;
            n++;
        }
        for (k = first; k + 1u < n; ++k) {
            if (!r2d_join_pieces(mp, stroke, px, &all[k], &all[k + 1u])) return false;
        }
        if (n > first && q->closed) {
            if (n - first < 3u || !r2d_join_pieces(mp, stroke, px, &all[n - 1u], &all[first])) return false;
        } else if (n > first) {
            all[first].cap[0] = all[n - 1u].cap[1] = (uint32_t)stroke->cap;
            all[first].ext[0] = all[n - 1u].ext[1] = stroke->cap == LNV_STROKE_CAP_BUTT ? 0.0 : hw;
        }
    }
    if (n == 0u) return true;
    memset(&inst, 0, sizeof(inst));
    if (!r2d_fill_paint(c, paint, &id, 0.0f, &inst)) return true;
    for (i = 0u; i < n && c->error == LNV_OK; ++i) r2d_emit_piece(c, mp, &all[i], stroke->width, &inst);
    return true;
}

void lnv_canvas_stroke_line(LnvCanvas *c, LnvVec2 from, LnvVec2 to, const LnvStroke *stroke, const LnvPaint *paint)
{
    if (!r2d_usable(c)) return;
    if (!r2d_finite_vec2(from) || !r2d_finite_vec2(to)) {
        lnv_r2d_canvas_fail_(c, LNV_ERR_INVALID_ARGUMENT, "lnv_canvas_stroke_line: non-finite endpoints");
        return;
    }
    if (!r2d_validate_stroke(c, stroke, "lnv_canvas_stroke_line")) return;
    if (!r2d_validate_paint(c, paint, "lnv_canvas_stroke_line")) return;
    r2d_emit_line_seg(c, from, to, stroke->cap, stroke->width, paint);
}

void lnv_canvas_stroke_polyline(LnvCanvas *c, const LnvVec2 *points, uint32_t count,
                                const LnvStroke *stroke, const LnvPaint *paint)
{
    uint32_t i;
    if (!r2d_usable(c)) return;
    if (count > LNV_CANVAS_MAX_POLYLINE_POINTS) {
        lnv_r2d_canvas_fail_(c, LNV_ERR_INVALID_ARGUMENT, "lnv_canvas_stroke_polyline: count %u exceeds %u",
                             (unsigned)count, (unsigned)LNV_CANVAS_MAX_POLYLINE_POINTS);
        return;
    }
    if (count > 0u && points == NULL) {
        lnv_r2d_canvas_fail_(c, LNV_ERR_INVALID_ARGUMENT, "lnv_canvas_stroke_polyline: points is NULL");
        return;
    }
    if (!r2d_validate_stroke(c, stroke, "lnv_canvas_stroke_polyline")) return;
    if (!r2d_validate_paint(c, paint, "lnv_canvas_stroke_polyline")) return;
    for (i = 0u; i < count; ++i) {
        if (!r2d_finite_vec2(points[i])) {
            lnv_r2d_canvas_fail_(c, LNV_ERR_INVALID_ARGUMENT, "lnv_canvas_stroke_polyline: non-finite point %u",
                                 (unsigned)i);
            return;
        }
    }
    if (count < 2u) return;

    /* RFC-0007 §4: T2-R2D-01 renders polylines as capsule segments (round joins; MITER/BEVEL
     * route through path stroke in T2-R2D-02). End segments keep requested cap at outer ends via
     * round interior joints (when count == 2, exact single line with stroke->cap). */
    if (count == 2u) {
        r2d_emit_line_seg(c, points[0], points[1], stroke->cap, stroke->width, paint);
        return;
    }
    /* RFC-0007 §4: polylines with MITER or BEVEL join route through path stroke (T2-R2D-02). */
    if (stroke->join == LNV_STROKE_JOIN_MITER || stroke->join == LNV_STROKE_JOIN_BEVEL) {
        LnvPathVerb verbs[LNV_CANVAS_MAX_POLYLINE_POINTS];
        LnvPathData pd;
        verbs[0] = LNV_PATH_MOVE_TO;
        for (i = 1u; i < count; ++i) {
            verbs[i] = LNV_PATH_LINE_TO;
        }
        pd.verbs = verbs;
        pd.verb_count = count;
        pd.points = points;
        pd.point_count = count;
        lnv_canvas_stroke_path(c, &pd, stroke, paint);
        return;
    }
    for (i = 0u; i + 1u < count; ++i) {
        r2d_emit_line_seg(c, points[i], points[i + 1u], LNV_STROKE_CAP_ROUND, stroke->width, paint);
        if (c->error != LNV_OK) return;
    }
}

/* ---- Vector paths (T2-R2D-02, RFC-0007 §7) --------------------------------------------------- */

void lnv_canvas_fill_path(LnvCanvas *c, const LnvPathData *path, LnvFillRule rule, const LnvPaint *paint)
{
    LnvMat3 mp;
    LnvR2dTessMesh_ mesh;
    LnvResult res;

    if (!r2d_usable(c)) return;
    if (!r2d_validate_path_arg(c, path, "lnv_canvas_fill_path")) return;
    if (rule != LNV_FILL_NONZERO && rule != LNV_FILL_EVEN_ODD) {
        lnv_r2d_canvas_fail_(c, LNV_ERR_INVALID_ARGUMENT, "lnv_canvas_fill_path: invalid fill rule %u", (unsigned)rule);
        return;
    }
    if (!r2d_validate_paint(c, paint, "lnv_canvas_fill_path")) return;
    if (c->scissor_empty || c->opacity <= 0.0f || path->verb_count == 0u || path->point_count == 0u) return;

    mp = r2d_phys_transform(c);
    res = lnv_r2d_path_tessellate_fill_(&c->r2d->frame_arena, path, rule, &mp, true, &mesh);
    if (res != LNV_OK) {
        r2d_fail_path(c, res, "lnv_canvas_fill_path");
        return;
    }
    if (mesh.tri_count == 0u) return;
    if (c->has_mask_clip) c->mask_used = true;
    r2d_emit_path_mesh(c, &mesh, paint, c->current_pass, c->scissor, c->clip_chunk, c->clip_index,
                       c->has_mask_clip ? c->mask_tex_id : 0u, c->blend, c->opacity);
}

void lnv_canvas_stroke_path(LnvCanvas *c, const LnvPathData *path, const LnvStroke *stroke, const LnvPaint *paint)
{
    LnvMat3 mp;
    LnvR2dTessMesh_ mesh;
    LnvResult res;

    if (!r2d_usable(c)) return;
    if (!r2d_validate_path_arg(c, path, "lnv_canvas_stroke_path")) return;
    if (!r2d_validate_stroke(c, stroke, "lnv_canvas_stroke_path")) return;
    if (!r2d_validate_paint(c, paint, "lnv_canvas_stroke_path")) return;
    if (c->scissor_empty || c->opacity <= 0.0f || path->verb_count == 0u || path->point_count == 0u) return;

    mp = r2d_phys_transform(c);
    if (r2d_stroke_pieces(c, path, stroke, paint, &mp)) return;
    res = lnv_r2d_path_tessellate_stroke_(&c->r2d->frame_arena, path, stroke, &mp, true, &mesh);
    if (res != LNV_OK) {
        r2d_fail_path(c, res, "lnv_canvas_stroke_path");
        return;
    }
    if (mesh.tri_count == 0u) return;
    if (c->has_mask_clip) c->mask_used = true;
    r2d_emit_path_mesh(c, &mesh, paint, c->current_pass, c->scissor, c->clip_chunk, c->clip_index,
                       c->has_mask_clip ? c->mask_tex_id : 0u, c->blend, c->opacity);
}

/* ---- Custom fragment shaders (T2-R2D-02, RFC-0007 §7) ---------------------------------------- */

static bool r2d_validate_custom_tex(LnvCanvas *c, LnvGpuTexture tex, const char *fn)
{
    LnvGpuTextureDesc td;
    LnvResult res;
    if (tex.id == 0u) return true;
    res = lnv_gpu_texture_desc(c->r2d->device, tex, &td);
    if (res != LNV_OK) {
        lnv_r2d_canvas_fail_(c, res, "%s: invalid texture handle", fn);
        return false;
    }
    if (td.dimension != LNV_GPU_TEXTURE_DIMENSION_2D || (td.usage & LNV_GPU_TEXTURE_SAMPLED) == 0u) {
        lnv_r2d_canvas_fail_(c, LNV_ERR_INVALID_ARGUMENT, "%s: texture must be a 2D SAMPLED texture", fn);
        return false;
    }
    return true;
}

void lnv_canvas_draw_custom(LnvCanvas *c, LnvRect rect, LnvRender2DShader shader, const void *uniforms,
                            LnvGpuTexture texture0, LnvGpuTexture texture1)
{
    LnvR2dShaderRec_ *rec;
    LnvMat3 mp;
    LnvVec2 ctr_phys;
    float hx, hy, mx, my;
    void *ubuf_copy = NULL;
    LnvR2dDrawItem_ item;
    LnvResult res;

    if (!r2d_usable(c)) return;
    if (!r2d_finite_rect(rect)) {
        lnv_r2d_canvas_fail_(c, LNV_ERR_INVALID_ARGUMENT, "lnv_canvas_draw_custom: non-finite rect");
        return;
    }
    rec = lnv_r2d_shader_get_(c->r2d, shader);
    if (rec == NULL) {
        lnv_r2d_canvas_fail_(c, LNV_ERR_STALE_HANDLE, "lnv_canvas_draw_custom: invalid or stale shader handle");
        return;
    }
    if (rec->uniform_size > 0u && uniforms == NULL) {
        lnv_r2d_canvas_fail_(c, LNV_ERR_INVALID_ARGUMENT,
                             "lnv_canvas_draw_custom: uniforms is NULL for shader expecting %u bytes",
                             (unsigned)rec->uniform_size);
        return;
    }
    if (!r2d_validate_custom_tex(c, texture0, "lnv_canvas_draw_custom") ||
        !r2d_validate_custom_tex(c, texture1, "lnv_canvas_draw_custom")) {
        return;
    }
    if (rect.w <= 0.0f || rect.h <= 0.0f || c->scissor_empty || c->opacity <= 0.0f) return;

    if (rec->uniform_size > 0u) {
        ubuf_copy = lnv_arena_alloc(&c->r2d->frame_arena, rec->uniform_size, 16u);
        if (ubuf_copy == NULL) {
            lnv_r2d_canvas_fail_(c, LNV_ERR_OUT_OF_MEMORY, "lnv_canvas_draw_custom: out of memory copying uniforms");
            return;
        }
        memcpy(ubuf_copy, uniforms, rec->uniform_size);
    }

    mp = r2d_phys_transform(c);
    hx = rect.w * 0.5f;
    hy = rect.h * 0.5f;
    ctr_phys = lnv_mat3_transform_point(mp, lnv_vec2(rect.x + hx, rect.y + hy));

    memset(&item, 0, sizeof(item));
    item.custom_inst.xform_m[0] = mp.m[0];
    item.custom_inst.xform_m[1] = mp.m[1];
    item.custom_inst.xform_m[2] = mp.m[3];
    item.custom_inst.xform_m[3] = mp.m[4];
    item.custom_inst.xform_t_size[0] = ctr_phys.x;
    item.custom_inst.xform_t_size[1] = ctr_phys.y;
    item.custom_inst.xform_t_size[2] = hx;
    item.custom_inst.xform_t_size[3] = hy;
    r2d_aa_margin(item.custom_inst.xform_m, 1.5f, &mx, &my);
    item.custom_inst.quad_pad[0] = hx + mx;
    item.custom_inst.quad_pad[1] = hy + my;
    item.custom_inst.quad_pad[2] = c->opacity;
    item.custom_inst.quad_pad[3] = (float)c->clip_index;
    item.custom_inst.extra[0] = (float)((double)c->time_ns * 1e-9);
    item.custom_inst.extra[1] = r2d_is_axis_aligned_any(&c->transform) ? 1.0f : 0.0f;

    item.blend = c->blend;
    item.scissor[0] = c->scissor[0];
    item.scissor[1] = c->scissor[1];
    item.scissor[2] = c->scissor[2];
    item.scissor[3] = c->scissor[3];
    item.clip_chunk = c->clip_chunk;
    item.pass_idx = c->current_pass;
    item.mask_tex_id = c->has_mask_clip ? c->mask_tex_id : 0u;
    item.draw_kind = LNV_R2D_DRAW_CUSTOM;
    item.custom_shader = rec;
    item.custom_uniforms = ubuf_copy;
    item.custom_uniform_size = rec->uniform_size;
    item.custom_tex0_id = texture0.id;
    item.custom_tex1_id = texture1.id;

    if (c->has_mask_clip) c->mask_used = true;
    res = lnv_r2d_push_item_(c->r2d, &item);
    if (res != LNV_OK) {
        lnv_r2d_canvas_fail_(c, res, "lnv_canvas_draw_custom: no memory to record it, or a corner that is infinitely far away in pixels");
    }
}

/* ---- Box shadow ------------------------------------------------------------------------------ */

static void r2d_draw_shadow(LnvCanvas *c, LnvRect rect, LnvCornerRadii radii, const LnvBoxShadow *shadow, bool inset,
                            const char *fn)
{
    LnvR2dInstance_ inst;
    LnvMat3 mp;
    float cx, cy, hx, hy, sigma, blur_pad, mx, my;
    float spread, sh_hx, sh_hy, min_x, max_x, min_y, max_y;
    LnvVec2 ctr_phys;

    if (!r2d_usable(c)) return;
    if (!r2d_finite_rect(rect) || !r2d_finite_radii(radii)) {
        lnv_r2d_canvas_fail_(c, LNV_ERR_INVALID_ARGUMENT, "%s: non-finite rect or radii", fn);
        return;
    }
    if (shadow == NULL || !r2d_finite_vec2(shadow->offset) || !r2d_finite_f(shadow->blur) ||
        shadow->blur < 0.0f || !r2d_finite_f(shadow->spread)) {
        lnv_r2d_canvas_fail_(c, LNV_ERR_INVALID_ARGUMENT, "%s: invalid shadow", fn);
        return;
    }
    if (rect.w <= 0.0f || rect.h <= 0.0f) return;

    radii = r2d_clamp_radii(radii, rect.w, rect.h);
    sigma = shadow->blur * 0.5f;
    blur_pad = sigma * 3.0f;
    hx = rect.w * 0.5f;
    hy = rect.h * 0.5f;
    spread = inset ? -shadow->spread : shadow->spread;   /* INSET: how much larger the opening is than the shape */
    sh_hx = hx + spread;
    sh_hy = hy + spread;
    if (!inset && (sh_hx <= 0.0f || sh_hy <= 0.0f)) return;

    cx = rect.x + hx;
    cy = rect.y + hy;
    mp = r2d_phys_transform(c);
    ctr_phys = lnv_mat3_transform_point(mp, lnv_vec2(cx, cy));

    memset(&inst, 0, sizeof(inst));
    inst.xform_m[0] = mp.m[0]; inst.xform_m[1] = mp.m[1];
    inst.xform_m[2] = mp.m[3]; inst.xform_m[3] = mp.m[4];
    inst.xform_t_size[0] = ctr_phys.x;
    inst.xform_t_size[1] = ctr_phys.y;
    inst.xform_t_size[2] = hx;
    inst.xform_t_size[3] = hy;
    r2d_aa_margin(inst.xform_m, 1.5f, &mx, &my);

    if (inset) {
        min_x = -hx - mx;
        max_x = hx + mx;
        min_y = -hy - my;
        max_y = hy + my;
    } else {
        /* Quad covers blurred offset shadow box expanded by 3*sigma + AA margin. */
        min_x = shadow->offset.x - sh_hx - blur_pad - mx;
        max_x = shadow->offset.x + sh_hx + blur_pad + mx;
        min_y = shadow->offset.y - sh_hy - blur_pad - my;
        max_y = shadow->offset.y + sh_hy + blur_pad + my;
    }
    inst.quad[0] = 0.5f * (min_x + max_x);
    inst.quad[1] = 0.5f * (min_y + max_y);
    inst.quad[2] = 0.5f * (max_x - min_x);
    inst.quad[3] = 0.5f * (max_y - min_y);

    inst.params[0] = radii.top_left;
    inst.params[1] = radii.top_right;
    inst.params[2] = radii.bottom_right;
    inst.params[3] = radii.bottom_left;

    inst.extra[0] = 0.0f;
    inst.extra[1] = sigma;
    inst.extra[2] = shadow->offset.x;
    inst.extra[3] = shadow->offset.y;

    r2d_premul_color(shadow->color, c->opacity, inst.paint0);
    inst.paint1[0] = 0.0f;
    inst.paint1[1] = 1.0f;
    inst.paint1[2] = r2d_is_axis_aligned_any(&c->transform) ? 1.0f : 0.0f;
    inst.paint1[3] = spread;

    inst.meta[0] = (float)LNV_R2D_KIND_BOX_SHADOW;
    inst.meta[1] = inset ? 1.0f : 0.0f;
    inst.meta[2] = (float)LNV_R2D_TEX_NONE;

    r2d_emit_item(c, &inst);
}

void lnv_canvas_draw_box_shadow(LnvCanvas *c, LnvRect rect, LnvCornerRadii radii, const LnvBoxShadow *shadow)
{
    r2d_draw_shadow(c, rect, radii, shadow, false, "lnv_canvas_draw_box_shadow");
}

void lnv_canvas_draw_inset_shadow(LnvCanvas *c, LnvRect rect, LnvCornerRadii radii, const LnvBoxShadow *shadow)
{
    r2d_draw_shadow(c, rect, radii, shadow, true, "lnv_canvas_draw_inset_shadow");
}

/* ---- Images, nine-patch and arbitrary textures (T2-R2D-01 PR 2, RFC-0007 §5) ----------------- */

/* What the pixels of a texture are for the shader. */
#define R2D_TEXELS_ 0u          /* sRGB-encoded, premultiplied */
#define R2D_TEXELS_STORED_ 1u   /* as they are stored in the target */
#define R2D_TEXELS_WIDE_ 2u     /* extended sRGB, for a target that has only sRGB */

static uint32_t r2d_image_texels_(const LnvCanvas *c, const LnvR2dImageRec_ *rec)
{
    return rec->format == LNV_RENDER2D_IMAGE_RGBA16F && !c->extended ? R2D_TEXELS_WIDE_ : R2D_TEXELS_;
}

static void r2d_emit_textured_quad(LnvCanvas *c, LnvRect dst, float u0, float v0, float u1, float v1,
                                   uint32_t kind, uint32_t tex_src, float layer, uint64_t extra_tex_id,
                                   LnvColor8 tint, uint32_t texels)
{
    LnvR2dInstance_ inst;
    LnvMat3 mp = r2d_phys_transform(c);
    bool snap = c->snapping && r2d_is_axis_aligned_positive(&c->transform);
    float mx, my;

    if (dst.w <= 0.0f || dst.h <= 0.0f) return;
    memset(&inst, 0, sizeof(inst));

    if (snap) {
        float sx = mp.m[0], sy = mp.m[4];
        float px0 = floorf(mp.m[6] + dst.x * sx + 0.5f);
        float py0 = floorf(mp.m[7] + dst.y * sy + 0.5f);
        float px1 = floorf(mp.m[6] + (dst.x + dst.w) * sx + 0.5f);
        float py1 = floorf(mp.m[7] + (dst.y + dst.h) * sy + 0.5f);
        float pw = px1 - px0;
        float ph = py1 - py0;
        if (pw <= 0.0f || ph <= 0.0f) return;
        inst.xform_m[0] = 1.0f; inst.xform_m[1] = 0.0f;
        inst.xform_m[2] = 0.0f; inst.xform_m[3] = 1.0f;
        inst.xform_t_size[0] = 0.5f * (px0 + px1);
        inst.xform_t_size[1] = 0.5f * (py0 + py1);
        inst.xform_t_size[2] = pw * 0.5f;
        inst.xform_t_size[3] = ph * 0.5f;
        inst.quad[0] = 0.0f;
        inst.quad[1] = 0.0f;
        inst.quad[2] = pw * 0.5f + 1.5f;
        inst.quad[3] = ph * 0.5f + 1.5f;
        inst.paint1[2] = 1.0f;
    } else {
        float cx = dst.x + dst.w * 0.5f;
        float cy = dst.y + dst.h * 0.5f;
        float hx = dst.w * 0.5f;
        float hy = dst.h * 0.5f;
        LnvVec2 ctr_phys = lnv_mat3_transform_point(mp, lnv_vec2(cx, cy));
        inst.xform_m[0] = mp.m[0]; inst.xform_m[1] = mp.m[1];
        inst.xform_m[2] = mp.m[3]; inst.xform_m[3] = mp.m[4];
        inst.xform_t_size[0] = ctr_phys.x;
        inst.xform_t_size[1] = ctr_phys.y;
        inst.xform_t_size[2] = hx;
        inst.xform_t_size[3] = hy;
        r2d_aa_margin(inst.xform_m, 1.5f, &mx, &my);
        inst.quad[0] = 0.0f;
        inst.quad[1] = 0.0f;
        inst.quad[2] = hx + mx;
        inst.quad[3] = hy + my;
        inst.paint1[2] = r2d_is_axis_aligned_any(&c->transform) ? 1.0f : 0.0f;
    }

    inst.params[0] = u0;
    inst.params[1] = v0;
    inst.params[2] = u1;
    inst.params[3] = v1;
    inst.extra[1] = layer;
    if (texels == R2D_TEXELS_STORED_) {
        /* Target and source texture are both linear: convert tint to linear so shader skips double decode. */
        float a = ((float)tint.a / 255.0f) * c->opacity;
        inst.paint0[0] = lnv_srgb_to_linear((float)tint.r / 255.0f) * a;
        inst.paint0[1] = lnv_srgb_to_linear((float)tint.g / 255.0f) * a;
        inst.paint0[2] = lnv_srgb_to_linear((float)tint.b / 255.0f) * a;
        inst.paint0[3] = a;
    } else {
        r2d_premul_color(tint, c->opacity, inst.paint0);
    }
    inst.meta[0] = (float)kind;
    inst.meta[1] = (float)texels;
    inst.meta[2] = (float)tex_src;

    r2d_emit_item_tex(c, &inst, extra_tex_id);
}

static void r2d_image_tex_params(const LnvRender2D *r, const LnvR2dImageRec_ *rec, LnvCanvasSampling sampling,
                                 LnvRect sr, float *u0, float *v0, float *u1, float *v1,
                                 uint32_t *out_tex_src, float *out_layer, uint64_t *out_extra_id)
{
    bool nearest = (sampling == LNV_CANVAS_SAMPLING_NEAREST);
    if (rec->dedicated) {
        float inv_w = 1.0f / (float)rec->width;
        float inv_h = 1.0f / (float)rec->height;
        *u0 = sr.x * inv_w;
        *v0 = sr.y * inv_h;
        *u1 = (sr.x + sr.w) * inv_w;
        *v1 = (sr.y + sr.h) * inv_h;
        *out_tex_src = nearest ? LNV_R2D_TEX_EXTRA_NEAREST : LNV_R2D_TEX_EXTRA_LIN;
        *out_layer = 0.0f;
        *out_extra_id = rec->dedicated_tex.id;
    } else {
        float inv_p = 1.0f / (float)r->atlas_page_size;
        float bx = (float)rec->atlas_x + 1.0f;
        float by = (float)rec->atlas_y + 1.0f;
        *u0 = (bx + sr.x) * inv_p;
        *v0 = (by + sr.y) * inv_p;
        *u1 = (bx + sr.x + sr.w) * inv_p;
        *v1 = (by + sr.y + sr.h) * inv_p;
        if (rec->format == LNV_RENDER2D_IMAGE_A8) {
            if (nearest) *out_tex_src = rec->array_idx == 0u ? LNV_R2D_TEX_A8_0_NEAREST : LNV_R2D_TEX_A8_1_NEAREST;
            else         *out_tex_src = rec->array_idx == 0u ? LNV_R2D_TEX_A8_0_LIN : LNV_R2D_TEX_A8_1_LIN;
        } else {
            if (nearest) *out_tex_src = rec->array_idx == 0u ? LNV_R2D_TEX_RGBA_0_NEAREST : LNV_R2D_TEX_RGBA_1_NEAREST;
            else         *out_tex_src = rec->array_idx == 0u ? LNV_R2D_TEX_RGBA_0_LIN : LNV_R2D_TEX_RGBA_1_LIN;
        }
        *out_layer = (float)rec->layer_idx;
        *out_extra_id = 0u;
    }
}

void lnv_canvas_draw_image(LnvCanvas *c, LnvRender2DImage image, const LnvRect *src, LnvRect dst,
                           LnvColor8 tint, LnvCanvasSampling sampling)
{
    LnvR2dImageRec_ *rec;
    LnvRect sr;
    float u0, v0, u1, v1, layer;
    uint32_t tex_src, kind;
    uint64_t extra_id;

    if (!r2d_usable(c)) return;
    if (image.id == 0u) {
        lnv_r2d_canvas_fail_(c, LNV_ERR_INVALID_ARGUMENT, "lnv_canvas_draw_image: null image handle");
        return;
    }
    rec = lnv_r2d_image_get_(c->r2d, image);
    if (rec == NULL) {
        lnv_r2d_canvas_fail_(c, LNV_ERR_STALE_HANDLE, "lnv_canvas_draw_image: stale image handle");
        return;
    }
    if (!r2d_finite_rect(dst)) {
        lnv_r2d_canvas_fail_(c, LNV_ERR_INVALID_ARGUMENT, "lnv_canvas_draw_image: non-finite dst rect");
        return;
    }
    if (sampling > LNV_CANVAS_SAMPLING_NEAREST) {
        lnv_r2d_canvas_fail_(c, LNV_ERR_INVALID_ARGUMENT, "lnv_canvas_draw_image: unknown sampling %u",
                             (unsigned)sampling);
        return;
    }
    if (src != NULL) {
        if (!r2d_finite_rect(*src) || src->x < 0.0f || src->y < 0.0f || src->w < 0.0f || src->h < 0.0f ||
            src->x + src->w > (float)rec->width + 1e-4f || src->y + src->h > (float)rec->height + 1e-4f) {
            lnv_r2d_canvas_fail_(c, LNV_ERR_INVALID_ARGUMENT, "lnv_canvas_draw_image: src rect out of image bounds");
            return;
        }
        sr = *src;
    } else {
        sr = lnv_rect(0.0f, 0.0f, (float)rec->width, (float)rec->height);
    }
    if (sr.w <= 0.0f || sr.h <= 0.0f || dst.w <= 0.0f || dst.h <= 0.0f) return;

    rec->last_used_frame = lnv_gpu_current_frame(c->r2d->device);
    if (rec->draw_hdr != NULL) {
        if (c->extended && tint.a != 0u && c->opacity > 0.0f) c->r2d->light = lnv_maxf(c->r2d->light, rec->max_light);
        if (rec->max_light > c->headroom) {
            rec->draw_hdr(c, rec, sr, dst, tint, sampling);
            return;
        }
    }
    r2d_image_tex_params(c->r2d, rec, sampling, sr, &u0, &v0, &u1, &v1, &tex_src, &layer, &extra_id);
    kind = (rec->format == LNV_RENDER2D_IMAGE_A8) ? LNV_R2D_KIND_IMAGE_A8 : LNV_R2D_KIND_IMAGE_RGBA;
    r2d_emit_textured_quad(c, dst, u0, v0, u1, v1, kind, tex_src, layer, extra_id, tint, r2d_image_texels_(c, rec));
}

void lnv_canvas_draw_nine_patch(LnvCanvas *c, LnvRender2DImage image, LnvInsets src_insets, LnvRect dst,
                                LnvInsets dst_insets, LnvColor8 tint)
{
    LnvR2dImageRec_ *rec;
    float iw, ih;
    float sx[4], sy[4], dx[4], dy[4];
    float dl, dr, dt, db;
    uint32_t kind;
    int col, row;

    if (!r2d_usable(c)) return;
    if (image.id == 0u) {
        lnv_r2d_canvas_fail_(c, LNV_ERR_INVALID_ARGUMENT, "lnv_canvas_draw_nine_patch: null image handle");
        return;
    }
    rec = lnv_r2d_image_get_(c->r2d, image);
    if (rec == NULL) {
        lnv_r2d_canvas_fail_(c, LNV_ERR_STALE_HANDLE, "lnv_canvas_draw_nine_patch: stale image handle");
        return;
    }
    if (!r2d_finite_rect(dst) ||
        !r2d_finite_f(src_insets.left) || !r2d_finite_f(src_insets.top) ||
        !r2d_finite_f(src_insets.right) || !r2d_finite_f(src_insets.bottom) ||
        !r2d_finite_f(dst_insets.left) || !r2d_finite_f(dst_insets.top) ||
        !r2d_finite_f(dst_insets.right) || !r2d_finite_f(dst_insets.bottom)) {
        lnv_r2d_canvas_fail_(c, LNV_ERR_INVALID_ARGUMENT, "lnv_canvas_draw_nine_patch: non-finite argument");
        return;
    }
    iw = (float)rec->width;
    ih = (float)rec->height;
    if (src_insets.left < 0.0f || src_insets.top < 0.0f || src_insets.right < 0.0f || src_insets.bottom < 0.0f ||
        src_insets.left + src_insets.right > iw + 1e-4f || src_insets.top + src_insets.bottom > ih + 1e-4f ||
        dst_insets.left < 0.0f || dst_insets.top < 0.0f || dst_insets.right < 0.0f || dst_insets.bottom < 0.0f) {
        lnv_r2d_canvas_fail_(c, LNV_ERR_INVALID_ARGUMENT, "lnv_canvas_draw_nine_patch: invalid insets");
        return;
    }
    if (dst.w <= 0.0f || dst.h <= 0.0f) return;

    dl = dst_insets.left;
    dr = dst_insets.right;
    if (dl + dr > dst.w && dl + dr > 0.0f) {
        float s = dst.w / (dl + dr);
        dl *= s;
        dr *= s;
    }
    dt = dst_insets.top;
    db = dst_insets.bottom;
    if (dt + db > dst.h && dt + db > 0.0f) {
        float s = dst.h / (dt + db);
        dt *= s;
        db *= s;
    }

    sx[0] = 0.0f; sx[1] = src_insets.left; sx[2] = iw - src_insets.right; sx[3] = iw;
    sy[0] = 0.0f; sy[1] = src_insets.top;  sy[2] = ih - src_insets.bottom; sy[3] = ih;
    dx[0] = dst.x; dx[1] = dst.x + dl; dx[2] = dst.x + dst.w - dr; dx[3] = dst.x + dst.w;
    dy[0] = dst.y; dy[1] = dst.y + dt; dy[2] = dst.y + dst.h - db; dy[3] = dst.y + dst.h;

    rec->last_used_frame = lnv_gpu_current_frame(c->r2d->device);
    kind = (rec->format == LNV_RENDER2D_IMAGE_A8) ? LNV_R2D_KIND_IMAGE_A8 : LNV_R2D_KIND_IMAGE_RGBA;

    for (row = 0; row < 3; ++row) {
        float sh = sy[row + 1] - sy[row];
        float dh = dy[row + 1] - dy[row];
        if (sh <= 0.0f || dh <= 0.0f) continue;
        for (col = 0; col < 3; ++col) {
            float sw = sx[col + 1] - sx[col];
            float dw = dx[col + 1] - dx[col];
            float u0, v0, u1, v1, layer;
            uint32_t tex_src;
            uint64_t extra_id;
            if (sw <= 0.0f || dw <= 0.0f) continue;
            r2d_image_tex_params(c->r2d, rec, LNV_CANVAS_SAMPLING_LINEAR,
                                 lnv_rect(sx[col], sy[row], sw, sh),
                                 &u0, &v0, &u1, &v1, &tex_src, &layer, &extra_id);
            r2d_emit_textured_quad(c, lnv_rect(dx[col], dy[row], dw, dh),
                                   u0, v0, u1, v1, kind, tex_src, layer, extra_id, tint, r2d_image_texels_(c, rec));
            if (c->error != LNV_OK) return;
        }
    }
}

void lnv_canvas_draw_texture(LnvCanvas *c, LnvGpuTexture texture, const LnvRect *src, LnvRect dst,
                             LnvColor8 tint, LnvCanvasSampling sampling)
{
    LnvGpuTextureDesc td;
    LnvResult res;
    LnvRect sr;
    float inv_w, inv_h;
    uint32_t tex_src;
    bool already_linear;

    if (!r2d_usable(c)) return;
    if (texture.id == 0u) {
        lnv_r2d_canvas_fail_(c, LNV_ERR_INVALID_ARGUMENT, "lnv_canvas_draw_texture: null texture handle");
        return;
    }
    res = lnv_gpu_texture_desc(c->r2d->device, texture, &td);
    if (res != LNV_OK) {
        lnv_r2d_canvas_fail_(c, res, "lnv_canvas_draw_texture: invalid or stale texture handle");
        return;
    }
    if (td.dimension != LNV_GPU_TEXTURE_DIMENSION_2D || (td.usage & LNV_GPU_TEXTURE_SAMPLED) == 0u) {
        lnv_r2d_canvas_fail_(c, LNV_ERR_INVALID_ARGUMENT, "lnv_canvas_draw_texture: need 2D SAMPLED texture");
        return;
    }
    if (!r2d_finite_rect(dst)) {
        lnv_r2d_canvas_fail_(c, LNV_ERR_INVALID_ARGUMENT, "lnv_canvas_draw_texture: non-finite dst rect");
        return;
    }
    if (sampling > LNV_CANVAS_SAMPLING_NEAREST) {
        lnv_r2d_canvas_fail_(c, LNV_ERR_INVALID_ARGUMENT, "lnv_canvas_draw_texture: unknown sampling %u",
                             (unsigned)sampling);
        return;
    }
    if (src != NULL) {
        if (!r2d_finite_rect(*src) || src->x < 0.0f || src->y < 0.0f || src->w < 0.0f || src->h < 0.0f ||
            src->x + src->w > (float)td.width + 1e-4f || src->y + src->h > (float)td.height + 1e-4f) {
            lnv_r2d_canvas_fail_(c, LNV_ERR_INVALID_ARGUMENT, "lnv_canvas_draw_texture: src rect out of texture bounds");
            return;
        }
        sr = *src;
    } else {
        sr = lnv_rect(0.0f, 0.0f, (float)td.width, (float)td.height);
    }
    if (sr.w <= 0.0f || sr.h <= 0.0f || dst.w <= 0.0f || dst.h <= 0.0f) return;

    inv_w = 1.0f / (float)td.width;
    inv_h = 1.0f / (float)td.height;
    tex_src = (sampling == LNV_CANVAS_SAMPLING_NEAREST) ? LNV_R2D_TEX_EXTRA_NEAREST : LNV_R2D_TEX_EXTRA_LIN;
    /* Hardware sampling of _SRGB or float textures already produces linear values when target is linear. */
    already_linear = lnv_r2d_is_stored_(c, c->target_format, td.format);

    r2d_emit_textured_quad(c, dst, sr.x * inv_w, sr.y * inv_h, (sr.x + sr.w) * inv_w, (sr.y + sr.h) * inv_h,
                           LNV_R2D_KIND_IMAGE_RGBA, tex_src, 0.0f, texture.id, tint, already_linear ? R2D_TEXELS_STORED_ : R2D_TEXELS_);
}

static bool r2d_yuv_format_is_rgba_(LnvGpuFormat fmt)
{
    return fmt == LNV_GPU_FORMAT_RGBA8_UNORM || fmt == LNV_GPU_FORMAT_RGBA8_UNORM_SRGB ||
           fmt == LNV_GPU_FORMAT_BGRA8_UNORM || fmt == LNV_GPU_FORMAT_BGRA8_UNORM_SRGB ||
           fmt == LNV_GPU_FORMAT_RGBA16_FLOAT;
}

/* How bright the brightest pixel of HDR content is, in cd/m2. */
static uint32_t r2d_yuv_peak_(LnvColorTransfer transfer, const LnvHdrMetadata *hdr)
{
    float peak = 1000.0f;   /* of HLG by definition, of PQ when the file says nothing */
    if (transfer == LNV_COLOR_TRANSFER_PQ && hdr != NULL) {
        if (hdr->max_content_nits > 0.0f) peak = hdr->max_content_nits;   /* false for NaN */
        else if (hdr->mastering_max_nits > 0.0f) peak = hdr->mastering_max_nits;
    }
    return (uint32_t)(lnv_clampf(peak, LNV_R2D_WHITE_NITS, 10000.0f) + 0.5f);
}

static void r2d_yuv_clamp_bounds_(float x0, float y0, float x1, float y1, float tw, float th, float out[4])
{
    float inv_w = 1.0f / tw;
    float inv_h = 1.0f / th;
    float u0 = (x0 + 0.5f) * inv_w;
    float u1 = (x1 - 0.5f) * inv_w;
    float v0 = (y0 + 0.5f) * inv_h;
    float v1 = (y1 - 0.5f) * inv_h;
    if (u0 > u1) {
        u0 = u1 = 0.5f * (x0 + x1) * inv_w;
    }
    if (v0 > v1) {
        v0 = v1 = 0.5f * (y0 + y1) * inv_h;
    }
    out[0] = u0;
    out[1] = v0;
    out[2] = u1;
    out[3] = v1;
}

/* Where the quad of a video or an HDR picture lies. false: it is less than a pixel. */
static bool r2d_yuv_place_(const LnvCanvas *c, LnvRect dst, LnvR2dYuvInst_ *yinst, bool *out_axis_aligned)
{
    const LnvMat3 mp = r2d_phys_transform(c);
    if (c->snapping && r2d_is_axis_aligned_positive(&c->transform)) {
        float scx = mp.m[0], scy = mp.m[4];
        float px0 = floorf(mp.m[6] + dst.x * scx + 0.5f);
        float py0 = floorf(mp.m[7] + dst.y * scy + 0.5f);
        float px1 = floorf(mp.m[6] + (dst.x + dst.w) * scx + 0.5f);
        float py1 = floorf(mp.m[7] + (dst.y + dst.h) * scy + 0.5f);
        float pw = px1 - px0;
        float ph = py1 - py0;
        if (pw <= 0.0f || ph <= 0.0f) return false;
        yinst->xform_m[0] = 1.0f; yinst->xform_m[1] = 0.0f;
        yinst->xform_m[2] = 0.0f; yinst->xform_m[3] = 1.0f;
        yinst->xform_t_size[0] = 0.5f * (px0 + px1);
        yinst->xform_t_size[1] = 0.5f * (py0 + py1);
        yinst->xform_t_size[2] = pw * 0.5f;
        yinst->xform_t_size[3] = ph * 0.5f;
        yinst->meta[0] = 1.5f;
        yinst->meta[1] = 1.5f;
        *out_axis_aligned = true;
    } else {
        float cx = dst.x + dst.w * 0.5f;
        float cy = dst.y + dst.h * 0.5f;
        float hx = dst.w * 0.5f;
        float hy = dst.h * 0.5f;
        float mx, my;
        LnvVec2 ctr_phys = lnv_mat3_transform_point(mp, lnv_vec2(cx, cy));
        yinst->xform_m[0] = mp.m[0]; yinst->xform_m[1] = mp.m[1];
        yinst->xform_m[2] = mp.m[3]; yinst->xform_m[3] = mp.m[4];
        yinst->xform_t_size[0] = ctr_phys.x;
        yinst->xform_t_size[1] = ctr_phys.y;
        yinst->xform_t_size[2] = hx;
        yinst->xform_t_size[3] = hy;
        r2d_aa_margin(yinst->xform_m, 1.5f, &mx, &my);
        yinst->meta[0] = mx;
        yinst->meta[1] = my;
        *out_axis_aligned = r2d_is_axis_aligned_any(&c->transform);
    }
    return true;
}

/* Into the list: what draw_yuv and an HDR picture have in common. */
static void r2d_yuv_push_(LnvCanvas *c, const LnvR2dYuvInst_ *yinst, uint64_t tex0, uint64_t tex1, uint64_t tex2, const char *fn)
{
    LnvR2dDrawItem_ item;
    LnvResult res;
    memset(&item, 0, sizeof(item));
    memcpy(&item.inst, yinst, sizeof(*yinst));
    item.draw_kind = LNV_R2D_DRAW_YUV;
    item.blend = c->blend;
    item.scissor[0] = c->scissor[0];
    item.scissor[1] = c->scissor[1];
    item.scissor[2] = c->scissor[2];
    item.scissor[3] = c->scissor[3];
    item.clip_chunk = c->clip_chunk;
    item.pass_idx = c->current_pass;
    item.extra_tex_id = tex0;
    item.custom_tex0_id = tex1;
    item.custom_tex1_id = tex2;
    item.mask_tex_id = c->has_mask_clip ? c->mask_tex_id : 0u;
    if (c->has_mask_clip) c->mask_used = true;

    res = lnv_r2d_push_item_(c->r2d, &item);
    if (res != LNV_OK) {
        lnv_r2d_canvas_fail_(c, res, "%s: no memory to record it, or a corner that is infinitely far away in pixels", fn);
    }
}

void lnv_canvas_draw_yuv(LnvCanvas *c, const LnvGpuYuvFrame *frame, LnvRect dst,
                         LnvColor8 tint, LnvCanvasSampling sampling)
{
    LnvGpuTextureDesc td[3];
    uint32_t expected_planes = 0u;
    uint32_t sub_x = 1u, sub_y = 1u;
    uint32_t sx, sy, sw, sh;
    uint32_t k;
    LnvColorMatrix mat;
    LnvColorRange rng;
    LnvColorPrimaries primaries = LNV_COLOR_PRIMARIES_UNKNOWN;
    uint32_t transfer = 0u;      /* in the shader: 1 = PQ, 2 = HLG */
    bool already_linear = false;
    bool axis_aligned = false;
    uint32_t packed_cfg;
    LnvR2dYuvInst_ yinst;
    LnvResult res;

    LNV_STATIC_ASSERT(sizeof(LnvR2dYuvInst_) == sizeof(LnvR2dInstance_), "yuv_inst_matches_instance_size");

    if (!r2d_usable(c)) return;
    if (frame == NULL || !LNV_DESC_HAS(frame, LnvGpuYuvFrame, src_height)) {
        lnv_r2d_canvas_fail_(c, LNV_ERR_INVALID_ARGUMENT, "lnv_canvas_draw_yuv: invalid frame descriptor");
        return;
    }
    if (!r2d_finite_rect(dst)) {
        lnv_r2d_canvas_fail_(c, LNV_ERR_INVALID_ARGUMENT, "lnv_canvas_draw_yuv: non-finite dst rect");
        return;
    }
    if (sampling > LNV_CANVAS_SAMPLING_NEAREST) {
        lnv_r2d_canvas_fail_(c, LNV_ERR_INVALID_ARGUMENT, "lnv_canvas_draw_yuv: unknown sampling %u",
                             (unsigned)sampling);
        return;
    }
    if (frame->width == 0u || frame->height == 0u) {
        lnv_r2d_canvas_fail_(c, LNV_ERR_INVALID_ARGUMENT, "lnv_canvas_draw_yuv: frame width and height must be > 0");
        return;
    }
    if (frame->color_space.matrix > LNV_COLOR_MATRIX_BT2020_NCL ||
        frame->color_space.range > LNV_COLOR_RANGE_FULL ||
        frame->color_space.transfer > LNV_COLOR_TRANSFER_HLG) {
        lnv_r2d_canvas_fail_(c, LNV_ERR_INVALID_ARGUMENT, "lnv_canvas_draw_yuv: unknown color space enum");
        return;
    }
    if (LNV_DESC_HAS(frame, LnvGpuYuvFrame, primaries)) primaries = frame->primaries;
    if (primaries > LNV_COLOR_PRIMARIES_P3_D65) {
        lnv_r2d_canvas_fail_(c, LNV_ERR_INVALID_ARGUMENT, "lnv_canvas_draw_yuv: unknown primaries %u", (unsigned)primaries);
        return;
    }

    switch (frame->layout) {
    case LNV_YUV_LAYOUT_NV12:
    case LNV_YUV_LAYOUT_P010:
        expected_planes = 2u;
        sub_x = 2u;
        sub_y = 2u;
        break;
    case LNV_YUV_LAYOUT_I420:
    case LNV_YUV_LAYOUT_I420_10LE:
        expected_planes = 3u;
        sub_x = 2u;
        sub_y = 2u;
        break;
    case LNV_YUV_LAYOUT_I422:
        expected_planes = 3u;
        sub_x = 2u;
        sub_y = 1u;
        break;
    case LNV_YUV_LAYOUT_I444:
        expected_planes = 3u;
        sub_x = 1u;
        sub_y = 1u;
        break;
    case LNV_YUV_LAYOUT_RGBA8:
        expected_planes = 1u;
        sub_x = 1u;
        sub_y = 1u;
        break;
    default:
        lnv_r2d_canvas_fail_(c, LNV_ERR_INVALID_ARGUMENT, "lnv_canvas_draw_yuv: unsupported layout %u",
                             (unsigned)frame->layout);
        return;
    }

    if (frame->plane_count != expected_planes) {
        lnv_r2d_canvas_fail_(c, LNV_ERR_INVALID_ARGUMENT,
                             "lnv_canvas_draw_yuv: layout %u requires %u planes, got %u",
                             (unsigned)frame->layout, (unsigned)expected_planes, (unsigned)frame->plane_count);
        return;
    }

    memset(td, 0, sizeof(td));
    for (k = 0u; k < expected_planes; ++k) {
        if (frame->planes[k].id == 0u) {
            lnv_r2d_canvas_fail_(c, LNV_ERR_INVALID_ARGUMENT, "lnv_canvas_draw_yuv: null plane %u handle", (unsigned)k);
            return;
        }
        res = lnv_gpu_texture_desc(c->r2d->device, frame->planes[k], &td[k]);
        if (res != LNV_OK) {
            lnv_r2d_canvas_fail_(c, res, "lnv_canvas_draw_yuv: invalid or stale plane %u handle", (unsigned)k);
            return;
        }
        if (td[k].dimension != LNV_GPU_TEXTURE_DIMENSION_2D || (td[k].usage & LNV_GPU_TEXTURE_SAMPLED) == 0u) {
            lnv_r2d_canvas_fail_(c, LNV_ERR_INVALID_ARGUMENT,
                                 "lnv_canvas_draw_yuv: plane %u must be a 2D SAMPLED texture", (unsigned)k);
            return;
        }
    }

    /* Validate per-plane pixel formats against layout. */
    if (frame->layout == LNV_YUV_LAYOUT_NV12) {
        if (td[0].format != LNV_GPU_FORMAT_R8_UNORM || td[1].format != LNV_GPU_FORMAT_RG8_UNORM) {
            lnv_r2d_canvas_fail_(c, LNV_ERR_INVALID_ARGUMENT, "lnv_canvas_draw_yuv: NV12 requires R8_UNORM + RG8_UNORM");
            return;
        }
    } else if (frame->layout == LNV_YUV_LAYOUT_P010) {
        if (td[0].format != LNV_GPU_FORMAT_R16_UNORM || td[1].format != LNV_GPU_FORMAT_RG16_UNORM) {
            lnv_r2d_canvas_fail_(c, LNV_ERR_INVALID_ARGUMENT, "lnv_canvas_draw_yuv: P010 requires R16_UNORM + RG16_UNORM");
            return;
        }
    } else if (frame->layout == LNV_YUV_LAYOUT_I420_10LE) {
        if (td[0].format != LNV_GPU_FORMAT_R16_UNORM || td[1].format != LNV_GPU_FORMAT_R16_UNORM ||
            td[2].format != LNV_GPU_FORMAT_R16_UNORM) {
            lnv_r2d_canvas_fail_(c, LNV_ERR_INVALID_ARGUMENT, "lnv_canvas_draw_yuv: I420_10LE requires 3x R16_UNORM");
            return;
        }
    } else if (frame->layout == LNV_YUV_LAYOUT_RGBA8) {
        if (!r2d_yuv_format_is_rgba_(td[0].format)) {
            lnv_r2d_canvas_fail_(c, LNV_ERR_INVALID_ARGUMENT, "lnv_canvas_draw_yuv: RGBA8 requires an RGBA/BGRA/F16 texture");
            return;
        }
    } else {
        if (td[0].format != LNV_GPU_FORMAT_R8_UNORM || td[1].format != LNV_GPU_FORMAT_R8_UNORM ||
            td[2].format != LNV_GPU_FORMAT_R8_UNORM) {
            lnv_r2d_canvas_fail_(c, LNV_ERR_INVALID_ARGUMENT, "lnv_canvas_draw_yuv: 8-bit 3-plane YUV requires 3x R8_UNORM");
            return;
        }
    }

    /* Validate visible dimensions against backing texture sizes (planes may have decoder padding). */
    if (td[0].width < frame->width || td[0].height < frame->height) {
        lnv_r2d_canvas_fail_(c, LNV_ERR_INVALID_ARGUMENT,
                             "lnv_canvas_draw_yuv: luma texture %ux%u smaller than frame %ux%u",
                             (unsigned)td[0].width, (unsigned)td[0].height,
                             (unsigned)frame->width, (unsigned)frame->height);
        return;
    }
    if (expected_planes >= 2u) {
        uint32_t min_cw = (frame->width + sub_x - 1u) / sub_x;
        uint32_t min_ch = (frame->height + sub_y - 1u) / sub_y;
        if (td[1].width < min_cw || td[1].height < min_ch) {
            lnv_r2d_canvas_fail_(c, LNV_ERR_INVALID_ARGUMENT,
                                 "lnv_canvas_draw_yuv: chroma plane 1 %ux%u smaller than required %ux%u",
                                 (unsigned)td[1].width, (unsigned)td[1].height,
                                 (unsigned)min_cw, (unsigned)min_ch);
            return;
        }
        if (expected_planes == 3u && (td[2].width != td[1].width || td[2].height != td[1].height)) {
            lnv_r2d_canvas_fail_(c, LNV_ERR_INVALID_ARGUMENT,
                                 "lnv_canvas_draw_yuv: chroma plane 2 dimensions %ux%u mismatch plane 1 %ux%u",
                                 (unsigned)td[2].width, (unsigned)td[2].height,
                                 (unsigned)td[1].width, (unsigned)td[1].height);
            return;
        }
    }

    /* Resolve source crop rect (0,0,0,0 = full visible frame [0,0,width,height]). */
    if (frame->src_x == 0u && frame->src_y == 0u && frame->src_width == 0u && frame->src_height == 0u) {
        sx = 0u;
        sy = 0u;
        sw = frame->width;
        sh = frame->height;
    } else {
        if (frame->src_x > frame->width || frame->src_y > frame->height ||
            frame->src_width > frame->width - frame->src_x || frame->src_height > frame->height - frame->src_y) {
            lnv_r2d_canvas_fail_(c, LNV_ERR_INVALID_ARGUMENT, "lnv_canvas_draw_yuv: source crop out of frame bounds");
            return;
        }
        sx = frame->src_x;
        sy = frame->src_y;
        sw = frame->src_width;
        sh = frame->src_height;
    }
    if (sw == 0u || sh == 0u || dst.w <= 0.0f || dst.h <= 0.0f || c->scissor_empty || c->opacity <= 0.0f) {
        return;
    }

    mat = frame->color_space.matrix;
    if (mat == LNV_COLOR_MATRIX_UNKNOWN && frame->color_space.transfer >= LNV_COLOR_TRANSFER_PQ) {
        mat = LNV_COLOR_MATRIX_BT2020_NCL;
    } else if (mat == LNV_COLOR_MATRIX_UNKNOWN) {
        mat = (frame->width >= 1280u || frame->height >= 720u) ? LNV_COLOR_MATRIX_BT709 : LNV_COLOR_MATRIX_BT601;
    }
    rng = frame->color_space.range;
    if (rng == LNV_COLOR_RANGE_UNKNOWN) {
        rng = LNV_COLOR_RANGE_LIMITED;
    }
    if (frame->layout == LNV_YUV_LAYOUT_RGBA8) {
        primaries = LNV_COLOR_PRIMARIES_BT709;
        already_linear = lnv_r2d_is_stored_(c, c->target_format, td[0].format);
    } else if (frame->color_space.transfer >= LNV_COLOR_TRANSFER_PQ) {
        transfer = frame->color_space.transfer - LNV_COLOR_TRANSFER_PQ + 1u;
        if (primaries == LNV_COLOR_PRIMARIES_UNKNOWN) primaries = LNV_COLOR_PRIMARIES_BT2020;
    }

    memset(&yinst, 0, sizeof(yinst));
    if (!r2d_yuv_place_(c, dst, &yinst, &axis_aligned)) return;

    /* Luma UV + 0.5-texel inset clamp. */
    {
        float tw0 = (float)td[0].width;
        float th0 = (float)td[0].height;
        yinst.uv_y[0] = (float)sx / tw0;
        yinst.uv_y[1] = (float)sy / th0;
        yinst.uv_y[2] = (float)(sx + sw) / tw0;
        yinst.uv_y[3] = (float)(sy + sh) / th0;
        r2d_yuv_clamp_bounds_((float)sx, (float)sy, (float)(sx + sw), (float)(sy + sh), tw0, th0, yinst.uv_y_clamp);
    }

    /* Chroma UV + 0.5-texel inset clamp (independent of luma plane padding). */
    if (expected_planes >= 2u) {
        float tw1 = (float)td[1].width;
        float th1 = (float)td[1].height;
        float cx0 = (float)sx / (float)sub_x;
        float cy0 = (float)sy / (float)sub_y;
        float cx1 = (float)(sx + sw) / (float)sub_x;
        float cy1 = (float)(sy + sh) / (float)sub_y;
        yinst.uv_c[0] = cx0 / tw1;
        yinst.uv_c[1] = cy0 / th1;
        yinst.uv_c[2] = cx1 / tw1;
        yinst.uv_c[3] = cy1 / th1;
        r2d_yuv_clamp_bounds_(cx0, cy0, cx1, cy1, tw1, th1, yinst.uv_c_clamp);
    } else {
        memcpy(yinst.uv_c, yinst.uv_y, sizeof(yinst.uv_c));
        memcpy(yinst.uv_c_clamp, yinst.uv_y_clamp, sizeof(yinst.uv_c_clamp));
    }

    if (already_linear) {
        float a = ((float)tint.a / 255.0f) * c->opacity;
        yinst.tint[0] = lnv_srgb_to_linear((float)tint.r / 255.0f) * a;
        yinst.tint[1] = lnv_srgb_to_linear((float)tint.g / 255.0f) * a;
        yinst.tint[2] = lnv_srgb_to_linear((float)tint.b / 255.0f) * a;
        yinst.tint[3] = a;
    } else if (transfer != 0u) {
        yinst.tint[0] = (float)(((uint32_t)tint.r << 16) | ((uint32_t)tint.g << 8) | tint.b);
        yinst.tint[1] = ((float)tint.a / 255.0f) * c->opacity;
        yinst.tint[2] = lnv_minf(c->white_nits * c->headroom, 10000.0f);
        yinst.tint[3] = c->white_nits;
    } else {
        r2d_premul_color(tint, c->opacity, yinst.tint);
    }

    packed_cfg = (frame->layout & 7u) |
                 ((mat & 3u) << 3) |
                 (((rng == LNV_COLOR_RANGE_FULL) ? 1u : 0u) << 5) |
                 (((sampling == LNV_CANVAS_SAMPLING_NEAREST) ? 1u : 0u) << 6) |
                 ((axis_aligned ? 1u : 0u) << 7) |
                 ((already_linear ? 1u : 0u) << 8) |
                 (transfer << 9) |
                 ((primaries >= LNV_COLOR_PRIMARIES_BT2020 ? primaries - LNV_COLOR_PRIMARIES_BT709 : 0u) << 11) |
                 ((c->extended ? 1u : 0u) << 13);
    yinst.meta[2] = (float)packed_cfg;
    yinst.meta[3] = (float)c->clip_index;   /* at most LNV_R2D_CLIPS_PER_CHUNK, so less than 256 */
    if (transfer != 0u) {
        const LnvHdrMetadata *hdr = LNV_DESC_HAS(frame, LnvGpuYuvFrame, hdr) ? &frame->hdr : NULL;
        const uint32_t peak = r2d_yuv_peak_(frame->color_space.transfer, hdr);
        yinst.meta[3] += 256.0f * (float)peak;   /* exact: below 2^24 */
        if (c->extended && yinst.tint[1] > 0.0f) c->r2d->light = lnv_maxf(c->r2d->light, (float)peak / c->white_nits);
    }

    r2d_yuv_push_(c, &yinst, frame->planes[0].id, (expected_planes >= 2u) ? frame->planes[1].id : 0u,
                  (expected_planes >= 3u) ? frame->planes[2].id : 0u, "lnv_canvas_draw_yuv");
}

/* LnvR2dImageRec_::draw_hdr: a picture that is brighter than the target goes through the shader for video, for its tone curve. */
void lnv_r2d_draw_hdr_image_(LnvCanvas *c, const LnvR2dImageRec_ *rec, LnvRect sr, LnvRect dst, LnvColor8 tint, LnvCanvasSampling sampling)
{
    const float w = (float)rec->width, h = (float)rec->height;
    const float peak = floorf(lnv_clampf(rec->max_light * c->white_nits, c->white_nits, 10000.0f) + 0.5f);
    bool axis_aligned = false;
    LnvR2dYuvInst_ yinst;
    if (c->scissor_empty || c->opacity <= 0.0f) return;
    memset(&yinst, 0, sizeof(yinst));
    if (!r2d_yuv_place_(c, dst, &yinst, &axis_aligned)) return;
    yinst.uv_y[0] = sr.x / w;
    yinst.uv_y[1] = sr.y / h;
    yinst.uv_y[2] = (sr.x + sr.w) / w;
    yinst.uv_y[3] = (sr.y + sr.h) / h;
    memcpy(yinst.uv_y_clamp, yinst.uv_y, sizeof(yinst.uv_y_clamp));   /* as pictures are drawn that are not HDR */
    memcpy(yinst.uv_c, yinst.uv_y, sizeof(yinst.uv_c));
    memcpy(yinst.uv_c_clamp, yinst.uv_y, sizeof(yinst.uv_c_clamp));
    yinst.tint[0] = (float)(((uint32_t)tint.r << 16) | ((uint32_t)tint.g << 8) | tint.b);
    yinst.tint[1] = ((float)tint.a / 255.0f) * c->opacity;
    yinst.tint[2] = lnv_minf(c->white_nits * c->headroom, 10000.0f);
    yinst.tint[3] = c->white_nits;
    yinst.meta[2] = (float)(LNV_YUV_LAYOUT_RGBA8 | ((sampling == LNV_CANVAS_SAMPLING_NEAREST ? 1u : 0u) << 6) | ((axis_aligned ? 1u : 0u) << 7) |
                            (3u << 9) | ((c->extended ? 1u : 0u) << 13));
    yinst.meta[3] = (float)c->clip_index + 256.0f * peak;
    r2d_yuv_push_(c, &yinst, rec->dedicated_tex.id, 0u, 0u, "lnv_canvas_draw_image");
}

/* ---- Internal glyph emitters shared with glyph.c (T2-R2D-03) --------------------------------- */

bool lnv_r2d_canvas_usable_(LnvCanvas *c)
{
    return r2d_usable(c);
}

bool lnv_r2d_canvas_is_axis_aligned_positive_(const LnvMat3 *m)
{
    return r2d_is_axis_aligned_positive(m);
}

LnvMat3 lnv_r2d_canvas_phys_transform_(const LnvCanvas *c)
{
    return r2d_phys_transform(c);
}

void lnv_r2d_canvas_emit_glyph_quad_phys_(LnvCanvas *c, float px, float py, float pw, float ph,
                                          float u0, float v0, float u1, float v1,
                                          uint8_t array_idx, uint16_t layer_idx, bool is_rgba, LnvColor8 color)
{
    LnvR2dInstance_ inst;
    uint32_t tex_src;
    if (pw <= 0.0f || ph <= 0.0f || c->scissor_empty) return;

    memset(&inst, 0, sizeof(inst));
    inst.xform_m[0] = 1.0f;
    inst.xform_m[1] = 0.0f;
    inst.xform_m[2] = 0.0f;
    inst.xform_m[3] = 1.0f;
    inst.xform_t_size[0] = px + pw * 0.5f;
    inst.xform_t_size[1] = py + ph * 0.5f;
    inst.xform_t_size[2] = pw * 0.5f;
    inst.xform_t_size[3] = ph * 0.5f;
    inst.quad[0] = 0.0f;
    inst.quad[1] = 0.0f;
    inst.quad[2] = pw * 0.5f + 1.5f;
    inst.quad[3] = ph * 0.5f + 1.5f;
    inst.paint1[2] = 1.0f;

    inst.params[0] = u0;
    inst.params[1] = v0;
    inst.params[2] = u1;
    inst.params[3] = v1;
    inst.extra[1] = (float)layer_idx;
    if (is_rgba) {
        /* RFC-0008 §8: color glyphs modulate alpha only (no RGB tint, no text contrast curve). */
        float a = ((float)color.a / 255.0f) * c->opacity;
        inst.paint0[0] = a;
        inst.paint0[1] = a;
        inst.paint0[2] = a;
        inst.paint0[3] = a;
        tex_src = (array_idx == 0u) ? LNV_R2D_TEX_RGBA_0_LIN : LNV_R2D_TEX_RGBA_1_LIN;
        inst.meta[0] = (float)LNV_R2D_KIND_IMAGE_RGBA;
        inst.meta[1] = 0.0f;
    } else {
        r2d_ink_color(c, color, inst.paint0);
        tex_src = (array_idx == 0u) ? LNV_R2D_TEX_A8_0_LIN : LNV_R2D_TEX_A8_1_LIN;
        inst.meta[0] = (float)LNV_R2D_KIND_IMAGE_A8;
        inst.meta[1] = 1.0f; /* enable text gamma/contrast enhancement in render2d.hlsl */
    }
    inst.meta[2] = (float)tex_src;
    r2d_emit_item_tex(c, &inst, 0u);
}

void lnv_r2d_canvas_emit_glyph_quad_dip_(LnvCanvas *c, LnvRect dst_dip,
                                         float u0, float v0, float u1, float v1,
                                         uint8_t array_idx, uint16_t layer_idx, bool is_rgba, LnvColor8 color)
{
    LnvR2dInstance_ inst;
    LnvMat3 mp = r2d_phys_transform(c);
    float cx, cy, hx, hy, mx, my;
    LnvVec2 ctr_phys;
    uint32_t tex_src;
    if (dst_dip.w <= 0.0f || dst_dip.h <= 0.0f || c->scissor_empty) return;

    cx = dst_dip.x + dst_dip.w * 0.5f;
    cy = dst_dip.y + dst_dip.h * 0.5f;
    hx = dst_dip.w * 0.5f;
    hy = dst_dip.h * 0.5f;
    ctr_phys = lnv_mat3_transform_point(mp, lnv_vec2(cx, cy));

    memset(&inst, 0, sizeof(inst));
    inst.xform_m[0] = mp.m[0]; inst.xform_m[1] = mp.m[1];
    inst.xform_m[2] = mp.m[3]; inst.xform_m[3] = mp.m[4];
    inst.xform_t_size[0] = ctr_phys.x;
    inst.xform_t_size[1] = ctr_phys.y;
    inst.xform_t_size[2] = hx;
    inst.xform_t_size[3] = hy;
    r2d_aa_margin(inst.xform_m, 1.5f, &mx, &my);
    inst.quad[0] = 0.0f;
    inst.quad[1] = 0.0f;
    inst.quad[2] = hx + mx;
    inst.quad[3] = hy + my;
    inst.paint1[2] = r2d_is_axis_aligned_any(&c->transform) ? 1.0f : 0.0f;

    inst.params[0] = u0;
    inst.params[1] = v0;
    inst.params[2] = u1;
    inst.params[3] = v1;
    inst.extra[1] = (float)layer_idx;
    if (is_rgba) {
        float a = ((float)color.a / 255.0f) * c->opacity;
        inst.paint0[0] = a;
        inst.paint0[1] = a;
        inst.paint0[2] = a;
        inst.paint0[3] = a;
        tex_src = (array_idx == 0u) ? LNV_R2D_TEX_RGBA_0_LIN : LNV_R2D_TEX_RGBA_1_LIN;
        inst.meta[0] = (float)LNV_R2D_KIND_IMAGE_RGBA;
        inst.meta[1] = 0.0f;
    } else {
        r2d_ink_color(c, color, inst.paint0);
        tex_src = (array_idx == 0u) ? LNV_R2D_TEX_A8_0_LIN : LNV_R2D_TEX_A8_1_LIN;
        inst.meta[0] = (float)LNV_R2D_KIND_IMAGE_A8;
        inst.meta[1] = 1.0f; /* enable text gamma/contrast enhancement in render2d.hlsl */
    }
    inst.meta[2] = (float)tex_src;
    r2d_emit_item_tex(c, &inst, 0u);
}

void lnv_r2d_canvas_emit_glyph_mesh_(LnvCanvas *c, const LnvR2dTessMesh_ *mesh,
                                     float offset_px_x, float offset_px_y, LnvColor8 color)
{
    uint32_t vcount, first = 0u, i;
    LnvR2dPathVertex_ *dst;
    LnvR2dDrawItem_ item;
    float p0[4];
    LnvResult res;

    if (mesh == NULL || mesh->tri_count == 0u || c->scissor_empty) return;
    vcount = mesh->tri_count * 3u;
    r2d_ink_color(c, color, p0);

    /* Ensure capacity and append shifted solid-color path vertices directly (zero extra copy). */
    if (c->r2d->path_vert_count + vcount > c->r2d->path_vert_capacity) {
        LnvR2dPathVertex_ *tmp = (LnvR2dPathVertex_ *)lnv_arena_alloc(
            &c->r2d->frame_arena, (size_t)vcount * sizeof(LnvR2dPathVertex_), LNV_R2D_ALIGNOF(LnvR2dPathVertex_));
        if (tmp == NULL) {
            lnv_r2d_canvas_fail_(c, LNV_ERR_OUT_OF_MEMORY, "glyph path: out of memory");
            return;
        }
        for (i = 0u; i < vcount; ++i) {
            tmp[i].pos[0] = mesh->verts[i].px + offset_px_x;
            tmp[i].pos[1] = mesh->verts[i].py + offset_px_y;
            tmp[i].pos[2] = 0.0f;
            tmp[i].pos[3] = 0.0f;
            memcpy(tmp[i].paint0, p0, sizeof(p0));
            tmp[i].paint1[0] = 0.0f;
            tmp[i].paint1[1] = c->opacity;
            tmp[i].paint1[2] = mesh->verts[i].cov;
            tmp[i].paint1[3] = (float)c->clip_index;
            tmp[i].meta[0] = 0.0f;
            tmp[i].meta[1] = 0.0f;
            tmp[i].meta[2] = 0.0f;
            tmp[i].meta[3] = 0.0f;
        }
        res = lnv_r2d_push_path_verts_(c->r2d, tmp, vcount, &first);
        if (res != LNV_OK) {
            lnv_r2d_canvas_fail_(c, res, "glyph path: out of memory appending path vertices");
            return;
        }
    } else {
        first = c->r2d->path_vert_count;
        dst = &c->r2d->path_verts[first];
        for (i = 0u; i < vcount; ++i) {
            dst[i].pos[0] = mesh->verts[i].px + offset_px_x;
            dst[i].pos[1] = mesh->verts[i].py + offset_px_y;
            dst[i].pos[2] = 0.0f;
            dst[i].pos[3] = 0.0f;
            memcpy(dst[i].paint0, p0, sizeof(p0));
            dst[i].paint1[0] = 0.0f;
            dst[i].paint1[1] = c->opacity;
            dst[i].paint1[2] = mesh->verts[i].cov;
            dst[i].paint1[3] = (float)c->clip_index;
            dst[i].meta[0] = 0.0f;
            dst[i].meta[1] = 0.0f;
            dst[i].meta[2] = 0.0f;
            dst[i].meta[3] = 0.0f;
        }
        c->r2d->path_vert_count += vcount;
    }

    memset(&item, 0, sizeof(item));
    item.draw_kind = LNV_R2D_DRAW_PATH;
    item.blend = c->blend;
    memcpy(item.scissor, c->scissor, sizeof(item.scissor));
    item.clip_chunk = c->clip_chunk;
    item.pass_idx = c->current_pass;
    item.mask_tex_id = c->has_mask_clip ? c->mask_tex_id : 0u;
    item.path_vtx_first = first;
    item.path_vtx_count = vcount;
    if (c->has_mask_clip) c->mask_used = true;
    res = lnv_r2d_push_item_(c->r2d, &item);
    if (res != LNV_OK) {
        lnv_r2d_canvas_fail_(c, res, "glyph path: out of memory pushing draw item");
        return;
    }
}

/* ---- Backdrops (RFC-0029 §4) ----------------------------------------------------------------- */

#if LNV_RENDER2D_HAS_FILTERS

/* The passes that, one over the other, show what is on the canvas at this point, innermost first: from the
 * current pass outwards to one that is changed as a whole when it is composited, or to the main target. */
uint32_t lnv_r2d_backdrop_passes_(const LnvCanvas *c, uint32_t passes[LNV_CANVAS_MAX_LAYER_DEPTH + 1u])
{
    uint32_t n = 1u, d = c->stack_depth;
    passes[0] = c->current_pass;
    while (d > 0u && n <= LNV_CANVAS_MAX_LAYER_DEPTH) {
        const LnvR2dStackEntry_ *e = &c->stack[--d];
        if (e->kind != LNV_R2D_STACK_LAYER && e->kind != LNV_R2D_STACK_CLIP_MASK) continue;
        if (e->u.layer.composite_opacity < 1.0f || e->u.layer.composite_blend != LNV_CANVAS_BLEND_NORMAL ||
            e->u.layer.filters != NULL || e->u.layer.composite != NULL) {
            break;
        }
        passes[n++] = e->u.layer.prev_pass;
    }
    return n;
}

/* Where lnv_canvas_draw_backdrop and lnv_canvas_draw_glass put their quad. "Local" is the space of the shader's
 * local_pos: physical pixels if the edges are snapped to pixels, DIP otherwise; its origin is the middle of the
 * rectangle. */
typedef struct LnvR2dGlassPlace_ {
    LnvMat3 phys;
    float x0, y0, x1, y1;   /* the rectangle in physical pixels of the current pass */
    bool snapped;
    float unit;             /* one DIP in local units */
    float ox, oy;           /* the origin: physical pixels if snapped, else DIP */
} LnvR2dGlassPlace_;

/* Snaps like lnv_canvas_fill_rounded_rect, which often draws over the same rectangle. */
static bool r2d_glass_place(const LnvCanvas *c, LnvRect rect, LnvR2dGlassPlace_ *g)
{
    g->phys = r2d_phys_transform(c);
    if (rect.w <= 0.0f || rect.h <= 0.0f || c->scissor_empty || !r2d_mat3_is_finite(&g->phys)) return false;
    r2d_phys_bounds(&g->phys, rect, &g->x0, &g->y0, &g->x1, &g->y1);
    g->snapped = c->snapping && r2d_is_axis_aligned_positive(&c->transform);
    g->unit = 1.0f;
    g->ox = rect.x + rect.w * 0.5f;
    g->oy = rect.y + rect.h * 0.5f;
    if (g->snapped) {
        g->x0 = floorf(g->x0 + 0.5f);
        g->y0 = floorf(g->y0 + 0.5f);
        g->x1 = floorf(g->x1 + 0.5f);
        g->y1 = floorf(g->y1 + 0.5f);
        if (g->x1 <= g->x0 || g->y1 <= g->y0) return false;
        g->unit = g->phys.m[0] < g->phys.m[4] ? g->phys.m[0] : g->phys.m[4];
        g->ox = 0.5f * (g->x0 + g->x1);
        g->oy = 0.5f * (g->y0 + g->y1);
    }
    return true;
}

/* The quad covers the rectangle and `outset` (DIP) around it. */
static void r2d_glass_quad(const LnvCanvas *c, const LnvR2dGlassPlace_ *g, LnvRect rect, float outset, float opacity,
                           LnvR2dCustomInst_ *inst)
{
    if (g->snapped) {
        inst->xform_m[0] = 1.0f;
        inst->xform_m[3] = 1.0f;
        inst->xform_t_size[0] = g->ox;
        inst->xform_t_size[1] = g->oy;
        inst->xform_t_size[2] = 0.5f * (g->x1 - g->x0);
        inst->xform_t_size[3] = 0.5f * (g->y1 - g->y0);
        inst->quad_pad[0] = 1.5f;
        inst->quad_pad[1] = 1.5f;
    } else {
        LnvVec2 center = lnv_mat3_transform_point(g->phys, lnv_vec2(g->ox, g->oy));
        inst->xform_m[0] = g->phys.m[0];
        inst->xform_m[1] = g->phys.m[1];
        inst->xform_m[2] = g->phys.m[3];
        inst->xform_m[3] = g->phys.m[4];
        inst->xform_t_size[0] = center.x;
        inst->xform_t_size[1] = center.y;
        inst->xform_t_size[2] = rect.w * 0.5f;
        inst->xform_t_size[3] = rect.h * 0.5f;
        r2d_aa_margin(inst->xform_m, 1.5f, &inst->quad_pad[0], &inst->quad_pad[1]);
    }
    inst->quad_pad[0] += inst->xform_t_size[2] + outset * g->unit;
    inst->quad_pad[1] += inst->xform_t_size[3] + outset * g->unit;
    inst->quad_pad[2] = opacity;
    inst->quad_pad[3] = (float)c->clip_index;
    inst->extra[1] = r2d_is_axis_aligned_any(&c->transform) ? 1.0f : 0.0f;
}

/* Record what `bounds` shows, run the filters on it and draw `item` with the result as its texture. `params` are
 * two copies of the shader's constants in the frame arena, which begin like LnvR2dBackdropParams_ and have `mode`
 * at `mode_offset`; `clip` is the part that is needed, `bent` that the shader reads all of `bounds` even so. */
static void r2d_glass_record(LnvCanvas *c, const char *fn, LnvR2dDrawItem_ *item, const LnvMat3 *phys, LnvR2dBox_ bounds,
                             LnvR2dBox_ clip, bool bent, const LnvFilterOp *filters, uint32_t filter_count, float *params,
                             uint32_t params_size, uint32_t mode_offset)
{
    LnvRender2D *r = c->r2d;
    uint32_t passes[LNV_CANVAS_MAX_LAYER_DEPTH + 1u], pass_count, pass = 0u;
    LnvR2dBox_ root, area;
    LnvR2dFilterChain_ *chain = NULL;
    LnvR2dFilterOut_ out;
    const LnvR2dPass_ *p;
    float *second = params + params_size / sizeof(float);
    bool erase, main_root;
    LnvResult res;

    memset(&out, 0, sizeof(out));
    pass_count = lnv_r2d_backdrop_passes_(c, passes);
    main_root = passes[pass_count - 1u] == 0u;
    p = &r->passes[passes[pass_count - 1u]];
    root.x0 = p->origin_x;
    root.y0 = p->origin_y;
    root.x1 = p->origin_x + (int32_t)p->width;
    root.y1 = p->origin_y + (int32_t)p->height;
    if (bounds.x0 < root.x0) bounds.x0 = root.x0;
    if (bounds.y0 < root.y0) bounds.y0 = root.y0;
    if (bounds.x1 > root.x1) bounds.x1 = root.x1;
    if (bounds.y1 > root.y1) bounds.y1 = root.y1;
    if (bounds.x1 <= bounds.x0 || bounds.y1 <= bounds.y0) {
        if (!bent) return;
        /* The glass has left the canvas, its shadow has not. Any texture will do. */
        bounds.x0 = bounds.x0 >= root.x1 ? root.x1 - 1 : bounds.x1 <= root.x0 ? root.x0 : bounds.x0;
        bounds.y0 = bounds.y0 >= root.y1 ? root.y1 - 1 : bounds.y1 <= root.y0 ? root.y0 : bounds.y0;
        bounds.x1 = bounds.x0 + 1;
        bounds.y1 = bounds.y0 + 1;
    }
    if (bent) clip = bounds;

    res = lnv_r2d_backdrop_resolve_(c, filters, filter_count, phys, root, bounds, clip, &chain, &area);
    if (res == LNV_OK && chain == NULL && bent) {   /* nothing to filter, but still something to bend */
        chain = (LnvR2dFilterChain_ *)lnv_arena_alloc(&r->frame_arena, sizeof(*chain), LNV_R2D_ALIGNOF(LnvR2dFilterChain_));
        if (chain == NULL) {
            res = LNV_ERR_OUT_OF_MEMORY;
        } else {
            memset(chain, 0, sizeof(*chain));
            chain->clip = clip;
            chain->keeps_opaque = true;
        }
    }
    if (res == LNV_OK && (chain == NULL || area.x1 <= area.x0 || area.y1 <= area.y0)) return;   /* it stays as it is */
    if (res == LNV_OK) res = lnv_r2d_backdrop_replay_(c, passes, pass_count, area, &pass);
    if (res == LNV_OK) res = lnv_r2d_filter_emit_(c, chain, pass, &out);
    if (res != LNV_OK) {
        lnv_r2d_canvas_fail_(c, res, "%s: failed to record the filters", fn);
        return;
    }
    if (out.pass == UINT32_MAX) return;

    p = &r->passes[out.pass];
    params[0] = (out.uv[2] - out.uv[0]) / (float)(out.box.x1 - out.box.x0);
    params[1] = (out.uv[3] - out.uv[1]) / (float)(out.box.y1 - out.box.y0);
    params[2] = out.uv[0] + (float)(c->pass_origin_x - out.box.x0) * params[0];
    params[3] = out.uv[1] + (float)(c->pass_origin_y - out.box.y0) * params[1];
    params[4] = 0.5f / (float)p->tex_w;
    params[5] = 0.5f / (float)p->tex_h;
    params[6] = ((float)p->width - 0.5f) / (float)p->tex_w;
    params[7] = ((float)p->height - 0.5f) / (float)p->tex_h;
    memcpy(second, params, params_size);
    second[mode_offset / sizeof(float)] = 1.0f;

    /* The result replaces what it was made from. Over an opaque canvas that is what blending does; elsewhere the
     * sharp original would show through, unless it is removed first. What was on the target before this canvas
     * is unknown, so there it stays. */
    erase = chain->keeps_opaque && (main_root ? c->load == LNV_GPU_LOAD_CLEAR && c->clear_color.a != 255u : true);

    memcpy(item->scissor, c->scissor, sizeof(item->scissor));
    item->clip_chunk = c->clip_chunk;
    item->pass_idx = c->current_pass;
    item->mask_tex_id = c->has_mask_clip ? c->mask_tex_id : 0u;
    item->draw_kind = LNV_R2D_DRAW_CUSTOM;
    item->custom_uniform_size = params_size;
    item->custom_tex0_id = p->tex.id;
    if (c->has_mask_clip) c->mask_used = true;
    if (erase) {
        item->blend = LNV_R2D_BLEND_ERASE;
        item->custom_uniforms = second;
        res = lnv_r2d_push_item_(r, item);
    }
    item->blend = erase ? LNV_CANVAS_BLEND_ADD : LNV_CANVAS_BLEND_NORMAL;
    item->custom_uniforms = params;
    if (res == LNV_OK) res = lnv_r2d_push_item_(r, item);
    if (res != LNV_OK) lnv_r2d_canvas_fail_(c, res, "%s: no memory to record it, or a corner that is infinitely far away in pixels", fn);
}

static void r2d_glass_radii(float out[4], LnvCornerRadii radii, float scale, float w, float h)
{
    radii.top_left *= scale;
    radii.top_right *= scale;
    radii.bottom_right *= scale;
    radii.bottom_left *= scale;
    radii = r2d_clamp_radii(radii, w, h);
    out[0] = radii.top_left;
    out[1] = radii.top_right;
    out[2] = radii.bottom_right;
    out[3] = radii.bottom_left;
}

static void r2d_draw_backdrop(LnvCanvas *c, const LnvCanvasBackdrop *b)
{
    static const char fn[] = "lnv_canvas_draw_backdrop";
    LnvRender2D *r = c->r2d;
    float opacity = b->opacity * c->opacity;
    LnvR2dGlassPlace_ g;
    LnvR2dDrawItem_ item;
    LnvR2dBackdropParams_ *params;
    LnvR2dBox_ clip;
    LnvResult res;
    uint32_t x0, y0, x1, y1;

    if (opacity <= 0.0f || !r2d_glass_place(c, b->rect, &g)) return;
    if (!r2d_intersect_box_with_scissor(c, g.x0 - 1.0f, g.y0 - 1.0f, g.x1 + 1.0f, g.y1 + 1.0f, &x0, &y0, &x1, &y1)) return;
    clip.x0 = c->pass_origin_x + (int32_t)x0;
    clip.y0 = c->pass_origin_y + (int32_t)y0;
    clip.x1 = c->pass_origin_x + (int32_t)x1;
    clip.y1 = c->pass_origin_y + (int32_t)y1;
    memset(&item, 0, sizeof(item));
    r2d_glass_quad(c, &g, b->rect, 0.0f, opacity, &item.custom_inst);
    params = (LnvR2dBackdropParams_ *)lnv_arena_alloc(&r->frame_arena, 2u * sizeof(*params), 16u);
    res = params == NULL ? LNV_ERR_OUT_OF_MEMORY : lnv_r2d_backdrop_shader_(r, &item.custom_shader);
    if (res != LNV_OK) {
        lnv_r2d_canvas_fail_(c, res, "%s: no memory or no shader", fn);
        return;
    }
    memset(params, 0, 2u * sizeof(*params));
    r2d_glass_radii(params->radii, b->radii, g.unit, 2.0f * item.custom_inst.xform_t_size[2], 2.0f * item.custom_inst.xform_t_size[3]);
    c->filter_box = b->rect;
    r2d_glass_record(c, fn, &item, &g.phys, r2d_box_from_phys(c, g.x0, g.y0, g.x1, g.y1), clip, false, b->filters, b->filter_count,
                     params->map, (uint32_t)sizeof(*params), (uint32_t)offsetof(LnvR2dBackdropParams_, mode));
    c->filter_box.w = 0.0f;
}

static void r2d_glass_color(float out[4], LnvColor8 color)
{
    out[0] = (float)color.r / 255.0f;
    out[1] = (float)color.g / 255.0f;
    out[2] = (float)color.b / 255.0f;
    out[3] = (float)color.a / 255.0f;
}

static void r2d_draw_glass(LnvCanvas *c, const LnvCanvasGlass *d)
{
    static const char fn[] = "lnv_canvas_draw_glass";
    LnvRender2D *r = c->r2d;
    float opacity = d->opacity * c->opacity, x0 = 0.0f, y0 = 0.0f, x1 = 0.0f, y1 = 0.0f, grow = 0.3f * d->merge, reach = 0.0f;
    LnvR2dGlassPlace_ g;
    LnvR2dDrawItem_ item;
    LnvR2dGlassParams_ *params;
    LnvR2dBox_ bounds;
    LnvRect all;
    LnvResult res;
    uint32_t i, n = 0u, u0, v0, u1, v1;
    float light = sqrtf(d->light.x * d->light.x + d->light.y * d->light.y);

    for (i = 0u; i < d->shape_count; ++i) {
        LnvRect q = d->shapes[i].rect;
        if (q.w <= 0.0f || q.h <= 0.0f) continue;
        if (n == 0u || q.x < x0) x0 = q.x;
        if (n == 0u || q.y < y0) y0 = q.y;
        if (n == 0u || q.x + q.w > x1) x1 = q.x + q.w;
        if (n == 0u || q.y + q.h > y1) y1 = q.y + q.h;
        n++;
    }
    all = lnv_rect(x0, y0, x1 - x0, y1 - y0);
    if (n == 0u || opacity <= 0.0f || !r2d_glass_place(c, all, &g)) return;
    if (n == 1u) grow = 0.0f;   /* merged shapes leave their common rectangle, by up to 0.26 * merge (measured) */
    if (d->shadow.a != 0u) {
        reach = 2.0f * d->shadow_sigma + (fabsf(d->shadow_offset.x) > fabsf(d->shadow_offset.y) ? fabsf(d->shadow_offset.x)
                                                                                                : fabsf(d->shadow_offset.y));
    }
    memset(&item, 0, sizeof(item));
    r2d_glass_quad(c, &g, all, grow + reach, opacity, &item.custom_inst);
    {   /* anything of it to see, shadow included? */
        float bx0, by0, bx1, by1, o = grow + reach;
        r2d_phys_bounds(&g.phys, lnv_rect(all.x - o, all.y - o, all.w + 2.0f * o, all.h + 2.0f * o), &bx0, &by0, &bx1, &by1);
        if (!r2d_intersect_box_with_scissor(c, bx0 - 2.0f, by0 - 2.0f, bx1 + 2.0f, by1 + 2.0f, &u0, &v0, &u1, &v1)) return;
        r2d_phys_bounds(&g.phys, lnv_rect(all.x - grow, all.y - grow, all.w + 2.0f * grow, all.h + 2.0f * grow), &bx0, &by0, &bx1, &by1);
        bounds = r2d_box_from_phys(c, g.snapped && grow == 0.0f ? g.x0 : bx0, g.snapped && grow == 0.0f ? g.y0 : by0,
                                   g.snapped && grow == 0.0f ? g.x1 : bx1, g.snapped && grow == 0.0f ? g.y1 : by1);
    }
    params = (LnvR2dGlassParams_ *)lnv_arena_alloc(&r->frame_arena, 2u * sizeof(*params), 16u);
    res = params == NULL ? LNV_ERR_OUT_OF_MEMORY : lnv_r2d_glass_shader_(r, &item.custom_shader);
    if (res != LNV_OK) {
        lnv_r2d_canvas_fail_(c, res, "%s: no memory or no shader", fn);
        return;
    }
    memset(params, 0, 2u * sizeof(*params));
    params->axes[0] = item.custom_inst.xform_m[0];
    params->axes[1] = item.custom_inst.xform_m[1];
    params->axes[2] = item.custom_inst.xform_m[2];
    params->axes[3] = item.custom_inst.xform_m[3];
    params->optic[0] = d->bevel * g.unit;
    params->optic[1] = d->depth * g.unit;
    params->optic[2] = d->refraction;
    params->optic[3] = 3.0f * d->merge * g.unit;
    if (params->optic[3] < 1e-6f) params->optic[3] = 1e-6f;
    params->light[0] = light > 1e-6f ? d->light.x / light : 0.0f;
    params->light[1] = light > 1e-6f ? d->light.y / light : 0.0f;
    params->light[2] = d->dispersion;
    params->light[3] = g.unit;
    r2d_glass_color(params->tint, d->tint);
    r2d_glass_color(params->highlight, d->highlight);
    if (light <= 1e-6f) params->highlight[3] = 0.0f;
    r2d_glass_color(params->shadow, d->shadow);
    params->cast[0] = d->shadow_offset.x * g.unit;
    params->cast[1] = d->shadow_offset.y * g.unit;
    params->cast[2] = d->shadow_sigma * g.unit;
    if (params->cast[2] < 1e-3f) params->cast[2] = 1e-3f;
    params->cast[3] = (float)n;
    n = 0u;
    for (i = 0u; i < d->shape_count; ++i) {
        LnvRect q = d->shapes[i].rect;
        float *s = params->shape[n], qx0 = q.x, qy0 = q.y, qx1 = q.x + q.w, qy1 = q.y + q.h;
        if (q.w <= 0.0f || q.h <= 0.0f) continue;
        if (g.snapped) {
            r2d_phys_bounds(&g.phys, q, &qx0, &qy0, &qx1, &qy1);
            qx0 = floorf(qx0 + 0.5f);
            qy0 = floorf(qy0 + 0.5f);
            qx1 = floorf(qx1 + 0.5f);
            qy1 = floorf(qy1 + 0.5f);
        }
        s[0] = 0.5f * (qx0 + qx1) - g.ox;
        s[1] = 0.5f * (qy0 + qy1) - g.oy;
        s[2] = 0.5f * (qx1 - qx0);
        s[3] = 0.5f * (qy1 - qy0);
        r2d_glass_radii(&s[4], d->shapes[i].radii, g.unit, qx1 - qx0, qy1 - qy0);
        /* The distance to all four corners takes twice as long (the 1.0001: see lnv_custom_sd_rrect_). */
        if (lnv_maxf(lnv_maxf(s[4], s[5]), lnv_maxf(s[6], s[7])) > lnv_minf(s[2], s[3]) * 1.0001f) params->mode[1] = 1.0f;
        n++;
    }
    c->filter_box = all;
    r2d_glass_record(c, fn, &item, &g.phys, bounds, bounds, true, d->filters, d->filter_count, params->map, (uint32_t)sizeof(*params),
                     (uint32_t)offsetof(LnvR2dGlassParams_, mode));
    c->filter_box.w = 0.0f;
}

#endif /* LNV_RENDER2D_HAS_FILTERS */

void lnv_canvas_draw_backdrop(LnvCanvas *c, const LnvCanvasBackdrop *backdrop)
{
    static const char fn[] = "lnv_canvas_draw_backdrop";
    LnvResult res;
    if (!r2d_usable(c)) return;
    if (backdrop == NULL || !LNV_DESC_HAS(backdrop, LnvCanvasBackdrop, opacity)) {
        lnv_r2d_canvas_fail_(c, LNV_ERR_INVALID_ARGUMENT, "%s: backdrop is NULL or its size is too small", fn);
        return;
    }
    if (!r2d_finite_rect(backdrop->rect) || !r2d_finite_radii(backdrop->radii)) {
        lnv_r2d_canvas_fail_(c, LNV_ERR_INVALID_ARGUMENT, "%s: non-finite rect or radii", fn);
        return;
    }
    if (!r2d_finite_f(backdrop->opacity) || backdrop->opacity < 0.0f || backdrop->opacity > 1.0f) {
        lnv_r2d_canvas_fail_(c, LNV_ERR_INVALID_ARGUMENT, "%s: opacity must be in [0, 1]", fn);
        return;
    }
    if (backdrop->filter_count == 0u) return;
    res = lnv_r2d_filter_validate_(c->r2d, backdrop->filters, backdrop->filter_count, fn);
    if (res != LNV_OK) {
        lnv_r2d_canvas_note_(c, res);   /* lnv_r2d_filter_validate_ has recorded the message */
        return;
    }
#if LNV_RENDER2D_HAS_FILTERS
    r2d_draw_backdrop(c, backdrop);
#else
    lnv_r2d_canvas_fail_(c, LNV_ERR_UNSUPPORTED, "%s: built without layer filters (LNV_RENDER2D_FILTERS=OFF)", fn);
#endif
}

static bool r2d_glass_length_ok(float v)
{
    return r2d_finite_f(v) && v >= 0.0f;
}

void lnv_canvas_draw_glass(LnvCanvas *c, const LnvCanvasGlass *glass)
{
    static const char fn[] = "lnv_canvas_draw_glass";
    LnvResult res;
    uint32_t i;
    if (!r2d_usable(c)) return;
    if (glass == NULL || !LNV_DESC_HAS(glass, LnvCanvasGlass, opacity)) {
        lnv_r2d_canvas_fail_(c, LNV_ERR_INVALID_ARGUMENT, "%s: glass is NULL or its size is too small", fn);
        return;
    }
    if (glass->shape_count == 0u || glass->shapes == NULL) {
        lnv_r2d_canvas_fail_(c, LNV_ERR_INVALID_ARGUMENT, "%s: no shapes", fn);
        return;
    }
    if (glass->shape_count > LNV_CANVAS_MAX_GLASS_SHAPES) {
        lnv_r2d_canvas_fail_(c, LNV_ERR_LIMIT_EXCEEDED, "%s: %u shapes, at most %u", fn, (unsigned)glass->shape_count,
                             (unsigned)LNV_CANVAS_MAX_GLASS_SHAPES);
        return;
    }
    for (i = 0u; i < glass->shape_count; ++i) {
        if (!r2d_finite_rect(glass->shapes[i].rect) || !r2d_finite_radii(glass->shapes[i].radii)) {
            lnv_r2d_canvas_fail_(c, LNV_ERR_INVALID_ARGUMENT, "%s: non-finite rect or radii of shape %u", fn, (unsigned)i);
            return;
        }
    }
    if (!r2d_glass_length_ok(glass->merge) || !r2d_glass_length_ok(glass->bevel) || !r2d_glass_length_ok(glass->depth) ||
        !r2d_glass_length_ok(glass->shadow_sigma) || !r2d_finite_f(glass->shadow_offset.x) || !r2d_finite_f(glass->shadow_offset.y) ||
        !r2d_finite_f(glass->light.x) || !r2d_finite_f(glass->light.y)) {
        lnv_r2d_canvas_fail_(c, LNV_ERR_INVALID_ARGUMENT, "%s: negative or non-finite length, or non-finite light", fn);
        return;
    }
    if (!r2d_finite_f(glass->refraction) || glass->refraction < 1.0f || glass->refraction > 3.0f || !r2d_finite_f(glass->dispersion) ||
        glass->dispersion < 0.0f || glass->dispersion > 1.0f || !r2d_finite_f(glass->opacity) || glass->opacity < 0.0f ||
        glass->opacity > 1.0f) {
        lnv_r2d_canvas_fail_(c, LNV_ERR_INVALID_ARGUMENT, "%s: refraction must be in [1, 3], dispersion and opacity in [0, 1]", fn);
        return;
    }
    if (glass->filter_count > 0u) {
        res = lnv_r2d_filter_validate_(c->r2d, glass->filters, glass->filter_count, fn);
        if (res != LNV_OK) {
            lnv_r2d_canvas_note_(c, res);   /* lnv_r2d_filter_validate_ has recorded the message */
            return;
        }
    }
#if LNV_RENDER2D_HAS_FILTERS
    r2d_draw_glass(c, glass);
#else
    lnv_r2d_canvas_fail_(c, LNV_ERR_UNSUPPORTED, "%s: built without layer filters (LNV_RENDER2D_FILTERS=OFF)", fn);
#endif
}

/* ---- For fx.c, stroke.c ---------------------------------------------------------------------- */

bool lnv_r2d_check_paint_(LnvCanvas *c, const LnvPaint *paint, const char *fn) { return r2d_validate_paint(c, paint, fn); }

bool lnv_r2d_check_stroke_(LnvCanvas *c, const LnvStroke *stroke, const char *fn) { return r2d_validate_stroke(c, stroke, fn); }

bool lnv_r2d_check_path_(LnvCanvas *c, const LnvPathData *path, const char *fn) { return r2d_validate_path_arg(c, path, fn); }

LnvCornerRadii lnv_r2d_clamp_radii_(LnvCornerRadii radii, float w, float h) { return r2d_clamp_radii(radii, w, h); }

void lnv_r2d_aa_margin_(const float xform_m[4], float pad_px, float *out_mx, float *out_my)
{
    r2d_aa_margin(xform_m, pad_px, out_mx, out_my);
}
