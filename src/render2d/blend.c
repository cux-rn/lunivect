/*
 * Lunivect Render2D - lnv_canvas_push_blend_layer: the blend modes that the fixed-function unit does not have (RFC-0029 §5.1).
 * SPDX-License-Identifier: MIT
 *
 * The layer is an ordinary one; only at lnv_canvas_pop it is not composited by canvas.c, but by the function here that the entry
 * of the stack names. It draws what is behind the layer a second time (like a backdrop, §4.2), and one shader mixes the two.
 */
#include "render2d_internal.h"

static const char r2d_blend_fn[] = "lnv_canvas_push_blend_layer";

#if LNV_RENDER2D_HAS_FILTERS
#  include "shaders/generated/render2d_blend.h"

/* cbuffer LnvCustomUniforms in shaders/render2d_blend.hlsl. */
typedef struct R2dBlendParams_ {
    float layer_map[4];
    float layer_lim[4];
    float back_map[4];
    float back_lim[4];
    float mode[4];
} R2dBlendParams_;

#define R2D_BLEND_NEEDS_BACK 1u            /* what is behind the layer is in the formula: replay it */
#define R2D_BLEND_ERASES 2u                /* Fb is not 1 */
#define R2D_BLEND_ADDS 4u                  /* Fa is not 0 */
#define R2D_BLEND_CLEARS 8u                /* changes what is behind also where the layer is transparent */

/* For the operators from SRC on. All before them need what is behind, and are drawn once with source-over. */
static uint32_t r2d_blend_traits(LnvCanvasBlend mode)
{
    static const uint8_t traits[] = {
        R2D_BLEND_ERASES | R2D_BLEND_ADDS | R2D_BLEND_CLEARS,                               /* SRC */
        0u,                                                                                 /* DST */
        R2D_BLEND_NEEDS_BACK | R2D_BLEND_ADDS,                                              /* DST_OVER */
        R2D_BLEND_NEEDS_BACK | R2D_BLEND_ERASES | R2D_BLEND_ADDS | R2D_BLEND_CLEARS,        /* SRC_IN */
        R2D_BLEND_ERASES | R2D_BLEND_CLEARS,                                                /* DST_IN */
        R2D_BLEND_NEEDS_BACK | R2D_BLEND_ERASES | R2D_BLEND_ADDS | R2D_BLEND_CLEARS,        /* SRC_OUT */
        R2D_BLEND_ERASES,                                                                   /* DST_OUT */
        R2D_BLEND_NEEDS_BACK | R2D_BLEND_ERASES | R2D_BLEND_ADDS,                           /* SRC_ATOP */
        R2D_BLEND_NEEDS_BACK | R2D_BLEND_ERASES | R2D_BLEND_ADDS | R2D_BLEND_CLEARS,        /* DST_ATOP */
        R2D_BLEND_NEEDS_BACK | R2D_BLEND_ERASES | R2D_BLEND_ADDS,                           /* XOR */
    };
    return mode < LNV_CANVAS_BLEND_SRC ? R2D_BLEND_NEEDS_BACK : traits[mode - LNV_CANVAS_BLEND_SRC];
}

static void r2d_blend_clip(LnvR2dBox_ *b, int32_t x0, int32_t y0, int32_t x1, int32_t y1)
{
    if (b->x0 < x0) b->x0 = x0;
    if (b->y0 < y0) b->y0 = y0;
    if (b->x1 > x1) b->x1 = x1;
    if (b->y1 > y1) b->y1 = y1;
}

/* The LnvR2dComposite_ of these layers. */
static void r2d_blend_composite(LnvCanvas *c, const LnvR2dStackEntry_ *e, const LnvR2dPass_ *layer, const LnvR2dBox_ *box,
                                const float uv[4])
{
    LnvRender2D *r = c->r2d;
    LnvCanvasBlend mode = e->u.layer.composite_blend;
    uint32_t traits = r2d_blend_traits(mode), back = 0u;
    float opacity = layer != NULL ? e->u.layer.composite_opacity : 0.0f, w = (float)(box->x1 - box->x0), h = (float)(box->y1 - box->y0);
    R2dBlendParams_ *p;
    LnvR2dDrawItem_ item;
    LnvGpuShaderDesc sd;
    LnvR2dShaderRec_ *shader;
    LnvResult res = LNV_OK;
    bool found;

    if (!(opacity > 0.0f) && (traits & R2D_BLEND_CLEARS) == 0u) return;
    if ((traits & (R2D_BLEND_ERASES | R2D_BLEND_ADDS)) == 0u && mode >= LNV_CANVAS_BLEND_SRC) return;
    if (lnv_r2d_fx_(c, r2d_blend_fn) == NULL) return;
    found = lnv_shader_render2d_blend_ps_blend(r->caps.shader_format, &sd);
    shader = lnv_r2d_fx_shader_(c, LNV_R2D_FX_BLEND, found, &sd, "render2d.blend", r2d_blend_fn);
    if (shader == NULL) return;
    shader->uniform_size = (uint32_t)sizeof(*p);
    p = (R2dBlendParams_ *)lnv_arena_alloc(&r->frame_arena, 2u * sizeof(*p), 16u);
    if (p == NULL) {
        lnv_r2d_canvas_fail_(c, LNV_ERR_OUT_OF_MEMORY, "%s: out of memory", r2d_blend_fn);
        return;
    }
    memset(p, 0, sizeof(*p));
    memset(&item, 0, sizeof(item));
    if (opacity > 0.0f) {
        p->layer_map[0] = (uv[2] - uv[0]) / w;
        p->layer_map[1] = (uv[3] - uv[1]) / h;
        p->layer_map[2] = uv[0] + (float)(c->pass_origin_x - box->x0) * p->layer_map[0];
        p->layer_map[3] = uv[1] + (float)(c->pass_origin_y - box->y0) * p->layer_map[1];
        p->layer_lim[0] = 0.5f / (float)layer->tex_w;
        p->layer_lim[1] = 0.5f / (float)layer->tex_h;
        p->layer_lim[2] = ((float)layer->width - 0.5f) / (float)layer->tex_w;
        p->layer_lim[3] = ((float)layer->height - 0.5f) / (float)layer->tex_h;
        item.custom_tex0_id = layer->tex.id;
    }
    if ((traits & R2D_BLEND_NEEDS_BACK) != 0u) {
        uint32_t passes[LNV_CANVAS_MAX_LAYER_DEPTH + 1u], count = 1u;
        LnvR2dBox_ area = *box;
        const LnvR2dPass_ *b;
        int32_t sx = c->pass_origin_x + (int32_t)c->scissor[0], sy = c->pass_origin_y + (int32_t)c->scissor[1];
        /* The operators can only change the pass that the layer lies in. */
        if (mode < LNV_CANVAS_BLEND_SRC) count = lnv_r2d_backdrop_passes_(c, passes);
        else passes[0] = c->current_pass;
        r2d_blend_clip(&area, sx, sy, sx + (int32_t)c->scissor[2], sy + (int32_t)c->scissor[3]);
        b = &r->passes[passes[count - 1u]];
        r2d_blend_clip(&area, b->origin_x, b->origin_y, b->origin_x + (int32_t)b->width, b->origin_y + (int32_t)b->height);
        if (area.x1 <= area.x0 || area.y1 <= area.y0) return;
        res = lnv_r2d_backdrop_replay_(c, passes, count, area, &back);
        if (res != LNV_OK) {
            lnv_r2d_canvas_fail_(c, res, "%s: failed to record what is behind the layer", r2d_blend_fn);
            return;
        }
        b = &r->passes[back];
        p->back_map[0] = 1.0f / (float)b->tex_w;
        p->back_map[1] = 1.0f / (float)b->tex_h;
        p->back_map[2] = (float)(c->pass_origin_x - b->origin_x) / (float)b->tex_w;
        p->back_map[3] = (float)(c->pass_origin_y - b->origin_y) / (float)b->tex_h;
        p->back_lim[0] = 0.5f / (float)b->tex_w;
        p->back_lim[1] = 0.5f / (float)b->tex_h;
        p->back_lim[2] = ((float)b->width - 0.5f) / (float)b->tex_w;
        p->back_lim[3] = ((float)b->height - 0.5f) / (float)b->tex_h;
        item.custom_tex1_id = b->tex.id;
    }
    p->mode[0] = (float)mode;
    p->mode[2] = c->extended ? 1.0f : 0.0f;
    p[1] = p[0];
    p[1].mode[1] = 1.0f;

    item.draw_kind = LNV_R2D_DRAW_CUSTOM;
    item.custom_shader = shader;
    item.custom_uniform_size = (uint32_t)sizeof(*p);
    item.custom_inst.xform_m[0] = item.custom_inst.xform_m[3] = 1.0f;
    item.custom_inst.xform_t_size[0] = (float)(box->x0 - c->pass_origin_x) + 0.5f * w;
    item.custom_inst.xform_t_size[1] = (float)(box->y0 - c->pass_origin_y) + 0.5f * h;
    item.custom_inst.xform_t_size[2] = item.custom_inst.quad_pad[0] = 0.5f * w;
    item.custom_inst.xform_t_size[3] = item.custom_inst.quad_pad[1] = 0.5f * h;
    item.custom_inst.quad_pad[2] = opacity;
    item.custom_inst.quad_pad[3] = (float)c->clip_index;
    item.custom_inst.extra[1] = 1.0f;   /* its edges are edges of pixels */
    /* lnv_r2d_fx_push_ takes the blend mode from the canvas. */
    if ((traits & R2D_BLEND_ERASES) != 0u) {
        item.custom_uniforms = &p[1];
        c->blend = LNV_R2D_BLEND_ERASE;
        lnv_r2d_fx_push_(c, &item, r2d_blend_fn);
    }
    if (c->error == LNV_OK && (mode < LNV_CANVAS_BLEND_SRC || (traits & R2D_BLEND_ADDS) != 0u)) {
        item.custom_uniforms = p;
        c->blend = mode < LNV_CANVAS_BLEND_SRC ? LNV_CANVAS_BLEND_NORMAL : LNV_CANVAS_BLEND_ADD;
        lnv_r2d_fx_push_(c, &item, r2d_blend_fn);
    }
    c->blend = e->u.layer.prev_blend;
}
#endif

static void r2d_push_blend_layer(LnvCanvas *c, const LnvCanvasLayer *layer)
{
    LnvCanvasLayer copy = lnv_canvas_layer_default();
    if (layer == NULL || !LNV_DESC_HAS(layer, LnvCanvasLayer, blend) || layer->blend > LNV_CANVAS_BLEND_XOR) {
        lnv_r2d_canvas_fail_(c, LNV_ERR_INVALID_ARGUMENT, "%s: layer is NULL, its size is too small, or its blend mode is unknown",
                             r2d_blend_fn);
        return;
    }
#if LNV_RENDER2D_HAS_FILTERS
    if (layer->blend >= LNV_CANVAS_BLEND_MULTIPLY) {
        LnvR2dStackEntry_ *e;
        float opacity = c->opacity;
        uint32_t depth = c->stack_depth;
        memcpy(&copy, layer, layer->size < sizeof(copy) ? layer->size : sizeof(copy));
        copy.size = (uint32_t)sizeof(copy);
        copy.blend = LNV_CANVAS_BLEND_NORMAL;
        if ((r2d_blend_traits(layer->blend) & R2D_BLEND_CLEARS) != 0u && copy.opacity >= 0.0f && copy.opacity <= 1.0f) {
            /* An invisible layer still clears what is behind it: it needs its place. */
            copy.opacity = 1.0f;
            c->opacity = 1.0f;
        }
        lnv_canvas_push_layer(c, &copy);
        if (c->error != LNV_OK || c->stack_depth == depth) {
            c->opacity = opacity;
            return;
        }
        e = &c->stack[c->stack_depth - 1u];
        e->u.layer.prev_opacity = opacity;
        e->u.layer.composite_opacity = layer->opacity * opacity;
        e->u.layer.composite_blend = layer->blend;
        e->u.layer.composite = r2d_blend_composite;
        return;
    }
#else
    if (layer->blend > LNV_CANVAS_BLEND_MULTIPLY) {
        lnv_r2d_canvas_fail_(c, LNV_ERR_UNSUPPORTED, "%s: built without layer filters (LNV_RENDER2D_FILTERS=OFF)", r2d_blend_fn);
        return;
    }
#endif
    LNV_UNUSED(copy);
    lnv_canvas_push_layer(c, layer);
}

void lnv_canvas_push_blend_layer(LnvCanvas *c, const LnvCanvasLayer *layer)
{
    LnvR2dPushMark_ mark;
    if (!lnv_r2d_push_begin_(c, &mark)) return;
    r2d_push_blend_layer(c, layer);
    lnv_r2d_push_end_(c, mark);
}
