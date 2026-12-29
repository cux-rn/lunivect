/*
 * Lunivect Render2D - lnv_canvas_fill_shape: patterns, diamond gradients, transforms, dithering (RFC-0029 §5.3).
 * SPDX-License-Identifier: MIT
 *
 * The functions for LnvPaint record the shape, so that its edges are the same; then the item gets another shader and a style.
 */
#include "render2d_internal.h"
#include "shaders/generated/render2d_fill.h"

static const char r2d_fill_fn[] = "lnv_canvas_fill_shape";

static void r2d_fill_plain(LnvCanvas *c, const LnvCanvasShape *shape, const LnvPaint *paint, bool triangles)
{
    switch (shape->kind) {
    case LNV_CANVAS_SHAPE_RECT:
        lnv_canvas_fill_rect(c, shape->rect, paint);
        break;
    case LNV_CANVAS_SHAPE_ROUNDED_RECT:
        lnv_canvas_fill_rounded_rect(c, shape->rect, shape->radii, paint);
        break;
    case LNV_CANVAS_SHAPE_ELLIPSE:
        lnv_canvas_fill_ellipse(c, shape->rect, paint);
        break;
    default:
        lnv_r2d_fill_path_(c, shape->path, shape->fill_rule, paint, triangles);
        break;
    }
}

void lnv_canvas_fill_shape(LnvCanvas *c, const LnvCanvasShape *shape, const LnvCanvasPaint *paint)
{
    LnvRender2D *r;
    LnvR2dFxStyle_ style;
    LnvR2dShaderRec_ *shader;
    LnvR2dDrawItem_ *item;
    LnvGpuShaderDesc sd;
    LnvPaint any;
    const LnvPaint *plain;
    uint32_t at, index = 0u, i;
    bool path, draw, found;

    if (!lnv_r2d_canvas_usable_(c) || !lnv_r2d_check_shape_(c, shape, r2d_fill_fn)) return;
    path = shape->kind == LNV_CANVAS_SHAPE_PATH;
    if (!path && shape->kind > LNV_CANVAS_SHAPE_ELLIPSE) {
        lnv_r2d_canvas_fail_(c, LNV_ERR_INVALID_ARGUMENT, "%s: only a RECT, ROUNDED_RECT, ELLIPSE or PATH can be filled", r2d_fill_fn);
        return;
    }
    if (path && shape->fill_rule > LNV_FILL_EVEN_ODD) {
        lnv_r2d_canvas_fail_(c, LNV_ERR_INVALID_ARGUMENT, "%s: unknown fill rule %u", r2d_fill_fn, (unsigned)shape->fill_rule);
        return;
    }
    draw = lnv_r2d_fx_paint_(c, paint, r2d_fill_fn, &style);
    if (!draw) return;
    plain = lnv_r2d_fx_plain_paint_(paint);
    if (plain != NULL) {
        r2d_fill_plain(c, shape, plain, false);
        return;
    }

    r = c->r2d;
    if (lnv_r2d_fx_(c, r2d_fill_fn) == NULL) return;
    if (path) {
        found = lnv_shader_render2d_fill_ps_fill_path(r->caps.shader_format, &sd);
        shader = lnv_r2d_fx_shader_(c, LNV_R2D_FX_FILL_PATH, found, &sd, "render2d.fill_path", r2d_fill_fn);
    } else {
        found = lnv_shader_render2d_fill_ps_fill(r->caps.shader_format, &sd);
        shader = lnv_r2d_fx_shader_(c, LNV_R2D_FX_FILL, found, &sd, "render2d.fill", r2d_fill_fn);
    }
    if (shader == NULL) return;

    at = r->item_count;
    any = lnv_paint_solid(lnv_color8(255u, 255u, 255u, 255u));
    r2d_fill_plain(c, shape, &any, true);
    if (r->item_count == at) return;   /* nothing of it is visible, or it has failed */
    item = &r->items[at];
    if (!lnv_r2d_fx_style_(c, &style, r2d_fill_fn, item, &index)) return;
    for (; at < r->item_count; ++at) {   /* a path of very many triangles is more than one item */
        LnvR2dDrawItem_ *part = &r->items[at];
        part->fx = item->fx;
        part->extra_tex_id = item->extra_tex_id;
        part->custom_shader = shader;
        if (path) {
            for (i = 0u; i < part->path_vtx_count; ++i) r->path_verts[part->path_vtx_first + i].meta[1] = (float)index;
        } else {
            part->inst.meta[1] = (float)index;
        }
    }
}
