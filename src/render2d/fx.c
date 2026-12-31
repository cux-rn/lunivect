/*
 * Lunivect Render2D - styles for the shaders of lnv_canvas_stroke_shape and its relatives: every LnvCanvasPaint, and the
 * table that the shaders read them from (RFC-0029 §5.2, §5.3).
 * SPDX-License-Identifier: MIT
 *
 * Only the public functions that need it refer to this file, so that a program without them does not contain it.
 */
#include "render2d_internal.h"

/* Of a pattern from -0.5 to 0.5. Not all of a step of the target: GPUs do not round exactly at the half (seen on an NVIDIA RTX 4070,
 * where one plain colour became two). */
#define R2D_FX_DITHER (0.875f / 255.0f)

static bool r2d_fx_finite(const float *v, uint32_t count)
{
    uint32_t i;
    for (i = 0u; i < count; ++i) {
        if (!isfinite(v[i])) return false;
    }
    return true;
}

/* ---- What LnvRender2D keeps ------------------------------------------------------------------ */

static void r2d_fx_begin(LnvRender2D *r)
{
    LnvR2dFx_ *fx = r->fx;
    fx->table_rows = 0u;
    fx->last_rows = 0u;
}

static void r2d_fx_destroy(LnvRender2D *r)
{
    LnvR2dFx_ *fx = r->fx;
    uint32_t i;
    for (i = 0u; i < LNV_R2D_FX_SHADER_COUNT; ++i) {
        lnv_r2d_shader_release_gpu_(r, &fx->shaders[i]);
        if (fx->shaders[i].vs.id != 0u) lnv_gpu_shader_destroy(r->device, fx->shaders[i].vs);
    }
    lnv_free(r->alloc, fx, sizeof(*fx), LNV_R2D_ALIGNOF(LnvR2dFx_));
    r->fx = NULL;
}

static void r2d_fx_bind(LnvGpuCommandBuffer *cmd, const LnvR2dDrawItem_ *item)
{
    LnvGpuBindGroupEntry g;
    LnvGpuBindGroupDesc d;
    memset(&g, 0, sizeof(g));
    g.buffer.id = item->fx.table_buf;
    g.offset = item->fx.table_off;
    g.range = (uint64_t)LNV_R2D_FX_TABLE_ROWS * 16u;
    d.entries = &g;
    d.entry_count = 1u;
    lnv_gpu_cmd_set_bind_group(cmd, 2u, &d);
    if (item->draw_kind == LNV_R2D_DRAW_RUN) {
        LnvGpuBuffer own;
        own.id = item->fx.inst_buf;
        lnv_gpu_cmd_set_vertex_buffer(cmd, 0u, own, item->fx.inst_off);
        lnv_gpu_cmd_draw(cmd, item->fx.vert_count, item->fx.inst_count, 0u, 0u);
    }
}

LnvR2dFx_ *lnv_r2d_fx_(LnvCanvas *c, const char *fn)
{
    LnvRender2D *r = c->r2d;
    if (r->fx == NULL) {
        LnvR2dFx_ *fx = (LnvR2dFx_ *)lnv_r2d_alloc_zero_(r->alloc, sizeof(LnvR2dFx_), LNV_R2D_ALIGNOF(LnvR2dFx_));
        if (fx == NULL) {
            lnv_r2d_canvas_fail_(c, LNV_ERR_OUT_OF_MEMORY, "%s: out of memory", fn);
            return NULL;
        }
        fx->begin = r2d_fx_begin;
        fx->destroy = r2d_fx_destroy;
        fx->bind = r2d_fx_bind;
        r->fx = fx;
    }
    return r->fx;
}

LnvR2dShaderRec_ *lnv_r2d_fx_shader_(LnvCanvas *c, LnvR2dFxShader_ which, bool found, const LnvGpuShaderDesc *sd,
                                     const char *debug_name, const char *fn)
{
    LnvR2dShaderRec_ *rec = &c->r2d->fx->shaders[which];
    if (rec->ps.id == 0u) {
        LnvResult res = found ? lnv_gpu_shader_create(c->r2d->device, sd, &rec->ps) : LNV_ERR_UNSUPPORTED;
        if (res != LNV_OK) {
            lnv_r2d_canvas_fail_(c, res, "%s: no shader for this device", fn);
            return NULL;
        }
        (void)snprintf(rec->debug_name, sizeof(rec->debug_name), "%s", debug_name);
    }
    return rec;
}

bool lnv_r2d_fx_vertex_shader_(LnvCanvas *c, LnvR2dShaderRec_ *rec, bool found, const LnvGpuShaderDesc *sd, const char *fn)
{
    if (rec->vs.id == 0u) {
        LnvResult res = found ? lnv_gpu_shader_create(c->r2d->device, sd, &rec->vs) : LNV_ERR_UNSUPPORTED;
        if (res != LNV_OK) {
            lnv_r2d_canvas_fail_(c, res, "%s: no shader for this device", fn);
            return false;
        }
    }
    return true;
}

/* ---- Shapes and paints ----------------------------------------------------------------------- */

bool lnv_r2d_check_shape_(LnvCanvas *c, const LnvCanvasShape *shape, const char *fn)
{
    bool ok = true;
    if (shape == NULL || !LNV_DESC_HAS(shape, LnvCanvasShape, fill_rule)) {
        lnv_r2d_canvas_fail_(c, LNV_ERR_INVALID_ARGUMENT, "%s: shape is NULL or its size is too small", fn);
        return false;
    }
    switch (shape->kind) {
    case LNV_CANVAS_SHAPE_ROUNDED_RECT:
        ok = r2d_fx_finite(&shape->radii.top_left, 4u) && r2d_fx_finite(&shape->rect.x, 4u);
        break;
    case LNV_CANVAS_SHAPE_RECT:
    case LNV_CANVAS_SHAPE_ELLIPSE:
        ok = r2d_fx_finite(&shape->rect.x, 4u);
        break;
    case LNV_CANVAS_SHAPE_ARC:
        ok = r2d_fx_finite(&shape->p0.x, 2u) && isfinite(shape->radius) && shape->radius >= 0.0f &&
             isfinite(shape->start_angle) && isfinite(shape->sweep_angle);
        break;
    case LNV_CANVAS_SHAPE_LINE:
        ok = r2d_fx_finite(&shape->p0.x, 2u) && r2d_fx_finite(&shape->p1.x, 2u);
        break;
    case LNV_CANVAS_SHAPE_POLYLINE:
        if (shape->point_count > LNV_CANVAS_MAX_POLYLINE_POINTS) {
            lnv_r2d_canvas_fail_(c, LNV_ERR_LIMIT_EXCEEDED, "%s: more than %u points", fn,
                                 (unsigned)LNV_CANVAS_MAX_POLYLINE_POINTS);
            return false;
        }
        ok = shape->point_count == 0u || (shape->points != NULL && r2d_fx_finite(&shape->points[0].x, 2u * shape->point_count));
        break;
    case LNV_CANVAS_SHAPE_PATH:
        return lnv_r2d_check_path_(c, shape->path, fn);
    default:
        lnv_r2d_canvas_fail_(c, LNV_ERR_INVALID_ARGUMENT, "%s: unknown shape %u", fn, (unsigned)shape->kind);
        return false;
    }
    if (!ok) lnv_r2d_canvas_fail_(c, LNV_ERR_INVALID_ARGUMENT, "%s: the shape has a value that is not possible", fn);
    return ok;
}

/* a * b, for affine matrices, in double precision: m00, m10, m01, m11, tx, ty. */
static void r2d_fx_mul(const double a[6], const double b[6], double out[6])
{
    out[0] = a[0] * b[0] + a[2] * b[1];
    out[1] = a[1] * b[0] + a[3] * b[1];
    out[2] = a[0] * b[2] + a[2] * b[3];
    out[3] = a[1] * b[2] + a[3] * b[3];
    out[4] = a[0] * b[4] + a[2] * b[5] + a[4];
    out[5] = a[1] * b[4] + a[3] * b[5] + a[5];
}

static void r2d_fx_affine(const LnvMat3 *m, double out[6])
{
    out[0] = m->m[0];
    out[1] = m->m[1];
    out[2] = m->m[3];
    out[3] = m->m[4];
    out[4] = m->m[6];
    out[5] = m->m[7];
}

/* From pixels of the pass to the space of the paint. */
static bool r2d_fx_paint_matrix(const LnvCanvas *c, const LnvCanvasPaint *p, LnvR2dFxStyle_ *out)
{
    LnvMat3 phys = lnv_r2d_canvas_phys_transform_(c);
    double a[6], b[6], m[6], inv[6], det, big = 0.0;
    uint32_t i;
    r2d_fx_affine(&phys, a);
    r2d_fx_affine(&p->transform, b);
    if (LNV_R2D_PAINT_KIND_(&p->paint) == LNV_PAINT_DIAMOND_GRADIENT && p->paint.angle != 0.0f) {
        double s = sin((double)p->paint.angle), k = cos((double)p->paint.angle), x = p->paint.p0.x, y = p->paint.p0.y;
        double turn[6];
        turn[0] = k;
        turn[1] = s;
        turn[2] = -s;
        turn[3] = k;
        turn[4] = x - k * x + s * y;
        turn[5] = y - s * x - k * y;
        r2d_fx_mul(b, turn, m);
        memcpy(b, m, sizeof(b));
    }
    r2d_fx_mul(a, b, m);
    det = m[0] * m[3] - m[1] * m[2];
    if (!isfinite(det) || det == 0.0) return false;
    inv[0] = m[3] / det;
    inv[1] = -m[1] / det;
    inv[2] = -m[2] / det;
    inv[3] = m[0] / det;
    inv[4] = -(inv[0] * m[4] + inv[2] * m[5]);
    inv[5] = -(inv[1] * m[4] + inv[3] * m[5]);
    for (i = 0u; i < 6u; ++i) {
        if (!(fabs(inv[i]) <= big)) big = fabs(inv[i]);
    }
    if (!(big < 1e30)) return false;   /* flat, as far as float goes */
    for (i = 0u; i < 4u; ++i) out->row[1][i] = (float)inv[i];
    out->row[2][0] = (float)inv[4];
    out->row[2][1] = (float)inv[5];
    return true;
}

void lnv_r2d_fx_color_(LnvColor8 col, float opacity, float out[4])
{
    float a = ((float)col.a / 255.0f) * opacity;
    out[0] = ((float)col.r / 255.0f) * a;
    out[1] = ((float)col.g / 255.0f) * a;
    out[2] = ((float)col.b / 255.0f) * a;
    out[3] = a;
}

static void r2d_fx_stops(LnvCanvas *c, const LnvPaint *p, LnvR2dFxStyle_ *out)
{
    uint32_t i;
    out->stop_rows = 4u + p->stop_count;
    for (i = 0u; i < p->stop_count; ++i) {
        out->stops[i / 4u][i % 4u] = lnv_r2d_stop_(p, i)->offset;
        lnv_r2d_paint_color_(c, p, i, c->opacity, out->stops[4u + i]);
    }
    out->row[0][1] = (float)p->spread;
    out->row[0][3] = (float)p->stop_count;
}

static bool r2d_fx_pattern(LnvCanvas *c, const LnvCanvasPaint *p, const char *fn, LnvR2dFxStyle_ *out)
{
    LnvRender2D *r = c->r2d;
    LnvR2dImageRec_ *rec = lnv_r2d_image_get_(r, p->image);
    float w, h, inv_w, inv_h;
    if (rec == NULL) {
        lnv_r2d_canvas_fail_(c, p->image.id == 0u ? LNV_ERR_INVALID_ARGUMENT : LNV_ERR_STALE_HANDLE,
                             "%s: the pattern has no image, or one that is destroyed", fn);
        return false;
    }
    if (rec->drawing != NULL) {
        lnv_r2d_canvas_fail_(c, LNV_ERR_UNSUPPORTED, "%s: the image of the pattern is a drawing and has no pixels", fn);
        return false;
    }
    rec->last_used_frame = lnv_gpu_current_frame(r->device);
    w = p->tile.w > 0.0f && p->tile.h > 0.0f ? p->tile.w : (float)rec->width;
    h = p->tile.w > 0.0f && p->tile.h > 0.0f ? p->tile.h : (float)rec->height;
    out->row[3][0] = p->tile.x;
    out->row[3][1] = p->tile.y;
    out->row[3][2] = (float)rec->width / w;
    out->row[3][3] = (float)rec->height / h;
    out->row[5][0] = (float)rec->width;
    out->row[5][1] = (float)rec->height;
    out->row[7][0] = (float)p->tile_x;
    out->row[7][1] = (float)p->tile_y;
    out->row[7][2] = p->sampling == LNV_CANVAS_SAMPLING_NEAREST ? 1.0f : 0.0f;
    out->row[7][3] = rec->format == LNV_RENDER2D_IMAGE_A8 ? 1.0f : 0.0f;
    if (rec->dedicated) {
        inv_w = 1.0f / (float)rec->width;
        inv_h = 1.0f / (float)rec->height;
        out->row[5][2] = (float)LNV_R2D_TEX_EXTRA_NEAREST;
        out->extra_tex_id = rec->dedicated_tex.id;
    } else {
        uint32_t base = rec->format == LNV_RENDER2D_IMAGE_A8 ? LNV_R2D_TEX_A8_0_NEAREST : LNV_R2D_TEX_RGBA_0_NEAREST;
        inv_w = inv_h = 1.0f / (float)r->atlas_page_size;
        out->row[5][2] = (float)(base + rec->array_idx);
        out->row[5][3] = (float)rec->layer_idx;
        out->row[6][0] = ((float)rec->atlas_x + 1.0f) * inv_w;
        out->row[6][1] = ((float)rec->atlas_y + 1.0f) * inv_h;
    }
    out->row[6][2] = inv_w;
    out->row[6][3] = inv_h;
    return isfinite(out->row[3][2]) && isfinite(out->row[3][3]);
}

const LnvPaint *lnv_r2d_fx_plain_paint_(const LnvCanvasPaint *paint)
{
    static const float id[9] = {1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f};
    if (LNV_R2D_PAINT_KIND_(&paint->paint) == LNV_PAINT_SOLID) return &paint->paint;
    if (LNV_R2D_PAINT_KIND_(&paint->paint) > LNV_PAINT_CONIC_GRADIENT || (paint->flags & LNV_CANVAS_PAINT_NO_DITHER) == 0u) return NULL;
    return memcmp(paint->transform.m, id, sizeof(id)) == 0 ? &paint->paint : NULL;
}

bool lnv_r2d_fx_paint_(LnvCanvas *c, const LnvCanvasPaint *paint, const char *fn, LnvR2dFxStyle_ *out)
{
    LnvPaint p;
    LnvPaintKind kind;
    LnvGpuFormat fmt = c->r2d->passes[c->current_pass].format;
    bool visible;

    memset(out, 0, sizeof(*out));
    out->rows = LNV_R2D_FX_PAINT_ROWS;
    if (paint == NULL || !LNV_DESC_HAS(paint, LnvCanvasPaint, sampling)) {
        lnv_r2d_canvas_fail_(c, LNV_ERR_INVALID_ARGUMENT, "%s: paint is NULL or its size is too small", fn);
        return false;
    }
    p = paint->paint;
    kind = LNV_R2D_PAINT_KIND_(&p);
    if ((paint->flags & ~LNV_CANVAS_PAINT_NO_DITHER) != 0u || kind > LNV_PAINT_PATTERN || p.kind == (LNV_PAINT_PATTERN | LNV_PAINT_WIDE) ||
        !r2d_fx_finite(paint->transform.m, 9u)) {
        lnv_r2d_canvas_fail_(c, LNV_ERR_INVALID_ARGUMENT, "%s: unknown kind or flags of the paint, or a transform that is not finite",
                             fn);
        return false;
    }
    if (kind == LNV_PAINT_PATTERN) {
        if (!r2d_fx_finite(&paint->tile.x, 4u) || paint->tile.w < 0.0f || paint->tile.h < 0.0f ||
            paint->tile_x > LNV_FILTER_TILE_REPEAT || paint->tile_y > LNV_FILTER_TILE_REPEAT ||
            paint->sampling > LNV_CANVAS_SAMPLING_NEAREST) {
            lnv_r2d_canvas_fail_(c, LNV_ERR_INVALID_ARGUMENT, "%s: tile, tile mode or sampling of the pattern is not possible", fn);
            return false;
        }
    } else {
        if (kind == LNV_PAINT_DIAMOND_GRADIENT) p.kind = LNV_PAINT_RADIAL_GRADIENT | (p.kind & LNV_PAINT_WIDE);   /* it has the same fields, and `angle` */
        if (!lnv_r2d_check_paint_(c, &p, fn)) return false;
        if (kind == LNV_PAINT_DIAMOND_GRADIENT && !isfinite(p.angle)) {
            lnv_r2d_canvas_fail_(c, LNV_ERR_INVALID_ARGUMENT, "%s: the angle of the gradient is not finite", fn);
            return false;
        }
    }

    visible = r2d_fx_paint_matrix(c, paint, out);
    out->row[0][0] = (float)kind;
    out->row[2][3] = (float)c->clip_index;
    if (fmt != LNV_GPU_FORMAT_RGBA16_FLOAT && (paint->flags & LNV_CANVAS_PAINT_NO_DITHER) == 0u) out->row[2][2] = R2D_FX_DITHER;
    /* Not of a wide gradient: it has its places where a wide colour is. */
    if (kind == LNV_PAINT_SOLID || (p.kind & LNV_PAINT_WIDE) == 0u) lnv_r2d_paint_color_(c, &p, LNV_R2D_PAINT_ITSELF_, c->opacity, out->row[4]);
    switch (kind) {
    case LNV_PAINT_PATTERN:
        if (!r2d_fx_pattern(c, paint, fn, out)) return false;
        break;
    case LNV_PAINT_LINEAR_GRADIENT: {
        double dx = (double)p.p1.x - p.p0.x, dy = (double)p.p1.y - p.p0.y, len2 = dx * dx + dy * dy;
        if (len2 > 1e-12) {
            out->row[3][0] = p.p0.x;
            out->row[3][1] = p.p0.y;
            out->row[3][2] = (float)(dx / len2);
            out->row[3][3] = (float)(dy / len2);
            r2d_fx_stops(c, &p, out);
        } else {   /* like the shaders for LnvPaint: the last colour */
            out->row[0][0] = (float)LNV_PAINT_SOLID;
            lnv_r2d_paint_color_(c, &p, p.stop_count - 1u, c->opacity, out->row[4]);
        }
        break;
    }
    case LNV_PAINT_RADIAL_GRADIENT:
    case LNV_PAINT_DIAMOND_GRADIENT:
    case LNV_PAINT_CONIC_GRADIENT:
        out->row[3][0] = p.p0.x;
        out->row[3][1] = p.p0.y;
        out->row[3][2] = kind == LNV_PAINT_CONIC_GRADIENT ? p.angle : (p.radius > 1e-30f ? 1.0f / p.radius : 0.0f);
        r2d_fx_stops(c, &p, out);
        break;
    default:
        break;
    }
    return visible && !c->scissor_empty && c->opacity > 0.0f;
}

/* ---- The table ------------------------------------------------------------------------------- */

bool lnv_r2d_fx_style_extra_(LnvCanvas *c, const LnvR2dFxStyle_ *style, const float (*extra)[4], uint32_t extra_rows,
                             const char *fn, LnvR2dDrawItem_ *io_item, uint32_t *out_index)
{
    LnvRender2D *r = c->r2d;
    LnvR2dFx_ *fx = r->fx;
    uint32_t rows = style->rows + style->stop_rows, total = rows + extra_rows, unit = 1u, at;
    float all[LNV_R2D_FX_MAX_ROWS][4];

    memcpy(all, style->row, (size_t)style->rows * sizeof(all[0]));
    memcpy(all + style->rows, style->stops, (size_t)style->stop_rows * sizeof(all[0]));
    if (style->stop_rows > 0u) all[0][2] = (float)style->rows;
    if (out_index == NULL && r->caps.uniform_offset_alignment > 16u) unit = r->caps.uniform_offset_alignment / 16u;
    if (extra_rows > 0u || fx->table_seq != r->pass_seq || fx->last_rows != rows || fx->last_at % unit != 0u ||
        memcmp(fx->last, all, (size_t)rows * sizeof(all[0])) != 0) {
        at = (fx->table_rows + unit - 1u) / unit * unit;
        if (fx->table_seq != r->pass_seq || at + total > LNV_R2D_FX_TABLE_ROWS) {
            /* Twice the size: what is bound always has LNV_R2D_FX_TABLE_ROWS, also if it begins with the last record. */
            const uint64_t bytes = 2u * (uint64_t)LNV_R2D_FX_TABLE_ROWS * sizeof(all[0]);
            LnvResult res = lnv_gpu_frame_alloc(r->device, bytes,
                                                r->caps.uniform_offset_alignment, &fx->table);
            if (res != LNV_OK) {
                fx->table_seq = 0u;
                lnv_r2d_canvas_fail_(c, res, "%s: no memory for the styles", fn);
                return false;
            }
            fx->table_seq = r->pass_seq;
            at = 0u;
            r->pending_upload_bytes_for_pass += bytes;
        }
        memcpy((float *)fx->table.data + (size_t)at * 4u, all, (size_t)rows * sizeof(all[0]));
        if (extra_rows > 0u) {
            memcpy((float *)fx->table.data + (size_t)(at + rows) * 4u, extra, (size_t)extra_rows * sizeof(all[0]));
            fx->last_rows = 0u;
        } else {
            memcpy(fx->last, all, (size_t)rows * sizeof(all[0]));
            fx->last_rows = rows;
        }
        fx->last_at = at;
        fx->table_rows = at + total;
    }
    io_item->fx.table_buf = fx->table.buffer.id;
    io_item->fx.table_off = fx->table.offset;
    io_item->extra_tex_id = style->extra_tex_id;
    if (out_index != NULL) *out_index = fx->last_at;
    else io_item->fx.table_off += (uint64_t)fx->last_at * sizeof(all[0]);
    return true;
}

bool lnv_r2d_fx_style_(LnvCanvas *c, const LnvR2dFxStyle_ *style, const char *fn, LnvR2dDrawItem_ *io_item, uint32_t *out_index)
{
    return lnv_r2d_fx_style_extra_(c, style, NULL, 0u, fn, io_item, out_index);
}

void lnv_r2d_fx_push_(LnvCanvas *c, LnvR2dDrawItem_ *item, const char *fn)
{
    LnvResult res;
    item->blend = c->blend;
    memcpy(item->scissor, c->scissor, sizeof(item->scissor));
    item->clip_chunk = c->clip_chunk;
    item->pass_idx = c->current_pass;
    item->mask_tex_id = c->has_mask_clip ? c->mask_tex_id : 0u;
    if (c->has_mask_clip) c->mask_used = true;
    res = lnv_r2d_push_item_(c->r2d, item);
    if (res != LNV_OK) lnv_r2d_canvas_fail_(c, res, "%s: no memory to record it, or a corner that is infinitely far away in pixels", fn);
}
