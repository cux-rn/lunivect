/*
 * Lunivect Render2D - lnv_canvas_draw_mesh_gradient: a smooth surface through coloured points (RFC-0029 §5.3).
 * SPDX-License-Identifier: MIT
 *
 * The points and colours go into the table of styles (fx.c), and shaders/render2d_mesh.hlsl does the rest: a mesh whose points move
 * costs 1.7 KB of upload in a frame.
 */
#include "render2d_internal.h"
#include "shaders/generated/render2d_mesh.h"

/* Rows of the record behind the paint; the same numbers are in the shader. */
#define R2D_MESH_ROW LNV_R2D_FX_PAINT_ROWS
#define R2D_MESH_POINTS (R2D_MESH_ROW + 1u)
#define R2D_MESH_MAX_POINTS (LNV_CANVAS_MAX_MESH_SIZE * LNV_CANVAS_MAX_MESH_SIZE)
#define R2D_MESH_COLORS (R2D_MESH_POINTS + R2D_MESH_MAX_POINTS / 2u)

#define R2D_MESH_TOL_PX 0.15f                  /* how far the triangles may be from the surface */
#define R2D_MESH_MAX_STEPS 32u                 /* in a cell */

static const char r2d_mesh_fn[] = "lnv_canvas_draw_mesh_gradient";

static float r2d_mesh_bend(LnvVec2 a, LnvVec2 b, LnvVec2 c)
{
    return hypotf(a.x - 2.0f * b.x + c.x, a.y - 2.0f * b.y + c.y);
}

/* How many steps a cell needs so that the triangles look round, and a box around all of it. */
static uint32_t r2d_mesh_measure(const LnvVec2 *p, uint32_t w, uint32_t h, float box[4])
{
    float x0 = p[0].x, y0 = p[0].y, x1 = x0, y1 = y0, bend = 0.0f, twist = 0.0f, reach_x = 0.0f, reach_y = 0.0f, n;
    uint32_t x, y;
    for (y = 0u; y < h; ++y) {
        for (x = 0u; x < w; ++x) {
            const LnvVec2 *q = &p[y * w + x];
            if (q->x < x0) x0 = q->x;
            if (q->y < y0) y0 = q->y;
            if (q->x > x1) x1 = q->x;
            if (q->y > y1) y1 = q->y;
            if (x > 0u && x + 1u < w) bend = fmaxf(bend, r2d_mesh_bend(q[-1], q[0], q[1]));
            if (y > 0u && y + 1u < h) bend = fmaxf(bend, r2d_mesh_bend(*(q - w), q[0], q[w]));
            if (x + 1u < w) reach_x = fmaxf(reach_x, hypotf(q[1].x - q[0].x, q[1].y - q[0].y));
            if (y + 1u < h) reach_y = fmaxf(reach_y, hypotf(q[w].x - q[0].x, q[w].y - q[0].y));
            if (x + 1u < w && y + 1u < h) {
                twist = fmaxf(twist, hypotf(q[0].x - q[1].x - q[w].x + q[w + 1u].x, q[0].y - q[1].y - q[w].y + q[w + 1u].y));
            }
        }
    }
    /* A spline leaves the points between which it runs by less than a third of the longest step, in each direction. */
    n = (reach_x + reach_y) / 3.0f + 1.5f;
    box[0] = x0 - n;
    box[1] = y0 - n;
    box[2] = x1 + n;
    box[3] = y1 + n;
    n = ceilf(sqrtf((3.0f * bend + 2.25f * twist) / (8.0f * R2D_MESH_TOL_PX)));
    return !(n > 1.0f) ? 1u : n < (float)R2D_MESH_MAX_STEPS ? (uint32_t)n : R2D_MESH_MAX_STEPS;
}

/* The points in pixels of the pass. */
static bool r2d_mesh_points(const LnvCanvas *c, const LnvCanvasMeshGradient *g, LnvVec2 *out)
{
    LnvMat3 m = lnv_r2d_canvas_phys_transform_(c);
    bool snap = g->points == NULL && c->snapping && lnv_r2d_canvas_is_axis_aligned_positive_(&c->transform);
    float x0 = floorf(m.m[6] + g->rect.x * m.m[0] + 0.5f), x1 = floorf(m.m[6] + (g->rect.x + g->rect.w) * m.m[0] + 0.5f);
    float y0 = floorf(m.m[7] + g->rect.y * m.m[4] + 0.5f), y1 = floorf(m.m[7] + (g->rect.y + g->rect.h) * m.m[4] + 0.5f);
    uint32_t x, y;
    for (y = 0u; y < g->rows; ++y) {
        for (x = 0u; x < g->columns; ++x) {
            LnvVec2 p, at = lnv_vec2((float)x / (float)(g->columns - 1u), (float)y / (float)(g->rows - 1u));
            if (snap) p = lnv_vec2(x0 + at.x * (x1 - x0), y0 + at.y * (y1 - y0));
            else if (g->points == NULL) p = lnv_mat3_transform_point(m, lnv_vec2(g->rect.x + at.x * g->rect.w, g->rect.y + at.y * g->rect.h));
            else p = lnv_mat3_transform_point(m, g->points[y * g->columns + x]);
            if (!(fabsf(p.x) < 1e9f) || !(fabsf(p.y) < 1e9f)) return false;   /* nobody sees such a mesh as it is meant */
            out[y * g->columns + x] = p;
        }
    }
    return true;
}

void lnv_canvas_draw_mesh_gradient(LnvCanvas *c, const LnvCanvasMeshGradient *g)
{
    LnvRender2D *r;
    LnvCanvasPaint paint;
    LnvR2dFxStyle_ style;
    LnvR2dShaderRec_ *shader;
    LnvR2dDrawItem_ item;
    LnvGpuShaderDesc vd, pd;
    LnvGpuTransient mem;
    LnvVec2 points[R2D_MESH_MAX_POINTS];
    LnvR2dInstance_ *dst;
    LnvResult res;
    uint32_t count, cells, steps, i, index = 0u;
    bool ok;

    if (!lnv_r2d_canvas_usable_(c)) return;
    if (g == NULL || !LNV_DESC_HAS(g, LnvCanvasMeshGradient, colors) || g->colors == NULL || g->columns < 2u || g->rows < 2u ||
        g->columns > LNV_CANVAS_MAX_MESH_SIZE || g->rows > LNV_CANVAS_MAX_MESH_SIZE) {
        lnv_r2d_canvas_fail_(c, LNV_ERR_INVALID_ARGUMENT, "%s: no colours, a size that is too small, or not 2 to %u columns and rows",
                             r2d_mesh_fn, (unsigned)LNV_CANVAS_MAX_MESH_SIZE);
        return;
    }
    count = g->columns * g->rows;
    ok = isfinite(g->rect.x) && isfinite(g->rect.y) && isfinite(g->rect.w) && isfinite(g->rect.h);
    for (i = 0u; g->points != NULL && i < count; ++i) ok = ok && isfinite(g->points[i].x) && isfinite(g->points[i].y);
    if (!ok) {
        lnv_r2d_canvas_fail_(c, LNV_ERR_INVALID_ARGUMENT, "%s: a point that is not finite", r2d_mesh_fn);
        return;
    }
    paint = lnv_canvas_paint_solid(lnv_color8(255u, 255u, 255u, 255u));
    paint.flags = g->flags;
    if (!lnv_r2d_fx_paint_(c, &paint, r2d_mesh_fn, &style)) return;
    if (g->points == NULL && (g->rect.w <= 0.0f || g->rect.h <= 0.0f)) return;
    if (!r2d_mesh_points(c, g, points) || lnv_r2d_fx_(c, r2d_mesh_fn) == NULL) return;

    r = c->r2d;
    ok = lnv_shader_render2d_mesh_ps_mesh(r->caps.shader_format, &pd);
    shader = lnv_r2d_fx_shader_(c, LNV_R2D_FX_MESH, ok, &pd, "render2d.mesh", r2d_mesh_fn);
    if (shader == NULL) return;
    if (shader->vs.id == 0u) {
        ok = lnv_shader_render2d_mesh_vs_mesh(r->caps.shader_format, &vd);
        res = ok ? lnv_gpu_shader_create(r->device, &vd, &shader->vs) : LNV_ERR_UNSUPPORTED;
        if (res != LNV_OK) {
            lnv_r2d_canvas_fail_(c, res, "%s: no shader for this device", r2d_mesh_fn);
            return;
        }
    }

    memset(&item, 0, sizeof(item));
    steps = r2d_mesh_measure(points, g->columns, g->rows, item.inst.quad);
    style.rows = R2D_MESH_COLORS + count;
    style.row[R2D_MESH_ROW][0] = (float)g->columns;
    style.row[R2D_MESH_ROW][1] = (float)g->rows;
    for (i = 0u; i < count; ++i) {
        style.row[R2D_MESH_POINTS + i / 2u][(i & 1u) * 2u] = points[i].x;
        style.row[R2D_MESH_POINTS + i / 2u][(i & 1u) * 2u + 1u] = points[i].y;
        lnv_r2d_fx_color_(g->colors[i], c->opacity, style.row[R2D_MESH_COLORS + i]);
    }
    if (!lnv_r2d_fx_style_(c, &style, r2d_mesh_fn, &item, &index)) return;

    cells = (g->columns - 1u) * (g->rows - 1u);
    res = lnv_gpu_frame_alloc(r->device, (uint64_t)cells * sizeof(LnvR2dInstance_), 16u, &mem);
    if (res != LNV_OK) {
        lnv_r2d_canvas_fail_(c, res, "%s: no memory for the cells", r2d_mesh_fn);
        return;
    }
    r->pending_upload_bytes_for_pass += (uint64_t)cells * sizeof(LnvR2dInstance_);
    dst = (LnvR2dInstance_ *)mem.data;
    memset(dst, 0, (size_t)cells * sizeof(LnvR2dInstance_));
    for (i = 0u; i < cells; ++i) {
        dst[i].quad[0] = (float)(i % (g->columns - 1u));
        dst[i].quad[1] = (float)(i / (g->columns - 1u));
        dst[i].quad[2] = (float)steps;
        dst[i].quad[3] = (float)index;
    }
    item.custom_shader = shader;
    item.draw_kind = LNV_R2D_DRAW_RUN;
    item.fx.inst_buf = mem.buffer.id;
    item.fx.inst_off = mem.offset;
    item.fx.inst_count = cells;
    item.fx.vert_count = (2u * steps + 8u) * (steps + 2u);
    item.inst.xform_m[0] = 1.0f;   /* `quad` is the box already (r2d_replay_sees) */
    lnv_r2d_fx_push_(c, &item, r2d_mesh_fn);
}
