/*
 * Lunivect UI - shadows, filters and frosted glass of controls (T6-FX-10a, RFC-0029 §6.4): checking and comparing
 * the two list values, and drawing them. ui_draw.c calls in here only for nodes whose hot flags say so.
 * SPDX-License-Identifier: MIT
 */
#include "ui_internal.h"

#include <math.h>
#include <string.h>

/* ==== Values ================================================================================== */

LnvResult lnv_uifx_validate_(const LnvUi *ui, const LnvValue *val)
{
    uint32_t i = 0u;
    if (val->type == LNV_VALUE_SHADOWS) {
        const LnvUiShadow *s = val->u.shadows.items;
        if (val->u.shadows.count > LNV_UI_MAX_SHADOWS) {
            return ui == NULL ? LNV_ERR_LIMIT_EXCEEDED
                              : lnv_ui_fail_(ui, LNV_ERR_LIMIT_EXCEEDED, "%u shadows, at most %u are allowed",
                                             (unsigned)val->u.shadows.count, (unsigned)LNV_UI_MAX_SHADOWS);
        }
        if (val->u.shadows.count > 0u && s == NULL) return LNV_ERR_INVALID_ARGUMENT;
        for (i = 0u; i < val->u.shadows.count; ++i) {
            if (!isfinite(s[i].offset.x) || !isfinite(s[i].offset.y) || !isfinite(s[i].blur) || s[i].blur < 0.0f ||
                !isfinite(s[i].spread) || (s[i].flags & ~LNV_UI_SHADOW_INSET) != 0u) {
                return ui == NULL ? LNV_ERR_INVALID_ARGUMENT
                                  : lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "shadow %u has invalid parameters", (unsigned)i);
            }
        }
        return LNV_OK;
    } else {
        const char *why = NULL;
        LnvResult r = lnv_r2d_filter_check_(ui != NULL ? ui->render2d : NULL, val->u.filters.items, val->u.filters.count,
                                            &i, &why);
        if (r == LNV_OK || ui == NULL) return r;
        if (why != NULL) return lnv_ui_fail_(ui, r, "filter %u: %s", (unsigned)i, why);
        return lnv_ui_fail_(ui, r, "%u filters, at most %u are allowed", (unsigned)val->u.filters.count,
                            (unsigned)LNV_CANVAS_MAX_LAYER_FILTERS);
    }
}

/* The parameters of a kind: what is behind them in the union has no meaning and may differ. */
static size_t lnv_uifx_param_bytes_(LnvFilterKind kind)
{
    switch (kind) {
    case LNV_FILTER_GAUSSIAN_BLUR: return sizeof(LnvFilterBlur);
    case LNV_FILTER_DROP_SHADOW:
    case LNV_FILTER_INNER_SHADOW: return sizeof(LnvFilterShadow);
    case LNV_FILTER_COLOR_MATRIX: return sizeof(LnvFilterColorMatrix);
    case LNV_FILTER_MORPHOLOGY: return sizeof(LnvFilterMorphology);
    case LNV_FILTER_COLOR_LUT: return sizeof(LnvFilterLut);
    case LNV_FILTER_OUTLINE: return sizeof(LnvFilterOutline);
    case LNV_FILTER_FADE: return sizeof(LnvFilterFade);
    case LNV_FILTER_NOISE: return sizeof(LnvFilterNoise);
    default: return 0u;
    }
}

bool lnv_uifx_equals_(const LnvValue *a, const LnvValue *b)
{
    uint32_t i;
    if (a->type != b->type) return false;
    if (a->type == LNV_VALUE_SHADOWS) {
        if (a->u.shadows.count != b->u.shadows.count) return false;
        return a->u.shadows.count == 0u || a->u.shadows.items == b->u.shadows.items ||
               memcmp(a->u.shadows.items, b->u.shadows.items, (size_t)a->u.shadows.count * sizeof(LnvUiShadow)) == 0;
    }
    if (a->u.filters.count != b->u.filters.count) return false;
    if (a->u.filters.items == b->u.filters.items) return true;
    for (i = 0u; i < a->u.filters.count; ++i) {
        const LnvFilterOp *x = &a->u.filters.items[i], *y = &b->u.filters.items[i];
        if (x->kind != y->kind || memcmp(&x->u, &y->u, lnv_uifx_param_bytes_(x->kind)) != 0) return false;
    }
    return true;
}

/* ==== Drawing ================================================================================= */

#define LNV_UIFX_LOGGED_DEPTH 0x1u
#define LNV_UIFX_LOGGED_FILTER 0x2u
#define LNV_UIFX_LOGGED_BACKDROP 0x4u

#define LNV_UIFX_MAX_FILTER_DEPTH 6u      /* the other layers are for round clips inside of each other */
#define LNV_UIFX_BOX_LIMIT 1.0e7f         /* DIP; the canvas refuses bounds that are not finite */
#define LNV_UIFX_OVERDRAW 16.0f           /* what a control may draw outside of its border box, such as a focus ring */

static void lnv_uifx_log_once_(LnvUi *ui, uint8_t bit, LnvLogLevel level, const char *message)
{
    if ((ui->fx_logged & bit) != 0u) return;
    ui->fx_logged |= bit;
    lnv_log_write(lnv_context_log_sink(ui->ctx), level, "ui", NULL, 0, "%s", message);
}

typedef struct LnvUiFxBox_ {
    float x0, y0, x1, y1;                 /* x1 < x0: empty */
} LnvUiFxBox_;

static float lnv_uifx_limit_(float v)
{
    if (!(v > -LNV_UIFX_BOX_LIMIT)) return -LNV_UIFX_BOX_LIMIT;   /* NaN too */
    return v < LNV_UIFX_BOX_LIMIT ? v : LNV_UIFX_BOX_LIMIT;
}

static void lnv_uifx_box_add_(LnvUiFxBox_ *box, const LnvMat3 *xf, float x0, float y0, float x1, float y1)
{
    uint32_t i;
    for (i = 0u; i < 4u; ++i) {
        LnvVec2 p = lnv_mat3_transform_point(*xf, lnv_vec2((i & 1u) != 0u ? x1 : x0, (i & 2u) != 0u ? y1 : y0));
        p.x = lnv_uifx_limit_(p.x);
        p.y = lnv_uifx_limit_(p.y);
        if (box->x1 < box->x0) {
            box->x0 = box->x1 = p.x;
            box->y0 = box->y1 = p.y;
        } else {
            box->x0 = p.x < box->x0 ? p.x : box->x0;
            box->x1 = p.x > box->x1 ? p.x : box->x1;
            box->y0 = p.y < box->y0 ? p.y : box->y0;
            box->y1 = p.y > box->y1 ? p.y : box->y1;
        }
    }
}

/* How far the filters of a node inside carry its picture outwards, in DIP. */
static float lnv_uifx_filter_reach_(const LnvValue *v)
{
    float reach = 0.0f;
    uint32_t i;
    for (i = 0u; i < v->u.filters.count; ++i) {
        const LnvFilterOp *op = &v->u.filters.items[i];
        if (op->kind == LNV_FILTER_GAUSSIAN_BLUR) {
            reach += 3.0f * fmaxf(op->u.blur.sigma_x, op->u.blur.sigma_y);
        } else if (op->kind == LNV_FILTER_DROP_SHADOW) {
            reach += fmaxf(fabsf(op->u.shadow.offset.x), fabsf(op->u.shadow.offset.y)) + 3.0f * op->u.shadow.sigma +
                     fmaxf(op->u.shadow.spread, 0.0f);
        } else if (op->kind == LNV_FILTER_MORPHOLOGY) {
            reach += fmaxf(fmaxf(op->u.morphology.radius_x, op->u.morphology.radius_y), 0.0f);
        } else if (op->kind == LNV_FILTER_OUTLINE) {
            reach += op->u.outline.outer;
        }
    }
    return lnv_uifx_limit_(reach);
}

static bool lnv_uifx_list_(const LnvUi *ui, const LnvUiNode_ *n, LnvPropId id, LnvValue *out)
{
    const LnvUiPropEntry_ *pe = lnv_uireg_prop_by_id_(ui, id);
    if (pe == NULL || !lnv_uiprop_is_applicable_(ui, n, pe)) return false;
    (void)lnv_uiprop_eval_(ui, n, pe, out);
    return true;
}

/* Add the border boxes of `n` and of everything visible in it, with their shadows. `xf` leads to the layer's
 * coordinates. A node that clips its children ends at its own box. */
static void lnv_uifx_subtree_box_(const LnvUi *ui, const LnvUiNode_ *n, const LnvMat3 *xf, bool is_top, LnvUiFxBox_ *box)
{
    const LnvUiClassEntry_ *cls;
    const LnvUiClassHooks_ *hooks;
    float w = n->layout.bounds.w, h = n->layout.bounds.h, grow = 0.0f;
    LnvValue v;
    LnvRect area;
    LnvNode ch;
    uint32_t i;

    if (!is_top && (n->layout_cache.flags & LNV_UI_HOT_FLAG_FILTER) != 0u &&
        lnv_uifx_list_(ui, n, LNV_PROP_FILTER, &v)) {
        /* Its own layer ends where the visible part of it does, so that this much is enough. */
        LnvUiFxBox_ in = {0.0f, 0.0f, -1.0f, -1.0f};
        LnvMat3 identity = lnv_mat3_identity();
        lnv_uifx_subtree_box_(ui, n, &identity, true, &in);
        grow = lnv_uifx_filter_reach_(&v);
        lnv_uifx_box_add_(box, xf, in.x0 - grow, in.y0 - grow, in.x1 + grow, in.y1 + grow);
        return;
    }
    lnv_uifx_box_add_(box, xf, 0.0f, 0.0f, w, h);
    if ((n->layout_cache.flags & LNV_UI_HOT_FLAG_SHADOW) != 0u && lnv_uifx_list_(ui, n, LNV_PROP_BOX_SHADOW, &v)) {
        for (i = 0u; i < v.u.shadows.count; ++i) {
            const LnvUiShadow *s = &v.u.shadows.items[i];
            grow = s->spread + 1.5f * s->blur;      /* 3 sigma */
            if ((s->flags & LNV_UI_SHADOW_INSET) != 0u || s->color.a == 0u) continue;
            if (w + 2.0f * grow <= 0.0f || h + 2.0f * grow <= 0.0f) continue;
            lnv_uifx_box_add_(box, xf, s->offset.x - grow, s->offset.y - grow, s->offset.x + w + grow, s->offset.y + h + grow);
        }
    }
    if (n->child_count == 0u || (n->layout_cache.flags & LNV_UI_HOT_FLAG_CLIP) != 0u) return;
    cls = lnv_uireg_class_by_slot_(ui, n->class_slot);
    hooks = cls != NULL ? cls->hooks : NULL;
    if (hooks != NULL && (hooks->clips_children || (hooks->child_area != NULL && hooks->child_area(ui, n, &area)))) return;
    for (ch = n->first_child; ch.id != 0u;) {
        const LnvUiNode_ *cn = lnv_ui_get_node_(ui, ch);
        if (cn == NULL) break;
        ch = cn->next_sibling;
        if (cn->layout.has_arranged && cn->layout_cache.visibility == 0u &&
            (cn->flags & (LNV_UI_NODE_FLAG_HIDDEN_BY_PARENT | LNV_UI_NODE_FLAG_VIEWPORT_ROOT)) == 0u) {
            LnvMat3 to_parent;
            (void)lnv_uidraw_node_xform_(ui, cn, &to_parent);
            to_parent = lnv_mat3_mul(*xf, to_parent);
            lnv_uifx_subtree_box_(ui, cn, &to_parent, false, box);
        }
    }
}

bool lnv_uifx_push_filter_(LnvUi *ui, LnvCanvas *canvas, const LnvUiNode_ *n, float opacity)
{
    LnvCanvasLayer layer = lnv_canvas_layer_default();
    LnvUiFxBox_ box = {0.0f, 0.0f, -1.0f, -1.0f};
    LnvMat3 identity = lnv_mat3_identity();
    LnvValue v;
    if (!lnv_r2d_has_filters_()) {
        lnv_uifx_log_once_(ui, LNV_UIFX_LOGGED_FILTER, LNV_LOG_INFO,
                           "`filter` has no effect: built with LNV_RENDER2D_FILTERS=OFF");
        return false;
    }
    if (lnv_r2d_canvas_layer_depth_(canvas) >= LNV_UIFX_MAX_FILTER_DEPTH) {
        lnv_uifx_log_once_(ui, LNV_UIFX_LOGGED_DEPTH, LNV_LOG_WARN,
                           "`filter` is ignored on nodes inside of more than 6 layers; their content is drawn without it");
        return false;
    }
    if (!lnv_uifx_list_(ui, n, LNV_PROP_FILTER, &v)) return false;
    lnv_uifx_subtree_box_(ui, n, &identity, true, &box);
    layer.bounds = lnv_rect(box.x0 - LNV_UIFX_OVERDRAW, box.y0 - LNV_UIFX_OVERDRAW,
                            box.x1 - box.x0 + 2.0f * LNV_UIFX_OVERDRAW, box.y1 - box.y0 + 2.0f * LNV_UIFX_OVERDRAW);
    layer.opacity = opacity < 1.0f ? opacity : 1.0f;
    layer.filters = v.u.filters.items;
    layer.filter_count = v.u.filters.count;
    lnv_canvas_push_layer(canvas, &layer);
    return true;
}

void lnv_uifx_draw_shadows_(LnvUi *ui, LnvCanvas *canvas, const LnvUiNode_ *n, LnvRect box, LnvCornerRadii radii, bool inset)
{
    LnvValue v;
    uint32_t i;
    if (!lnv_uifx_list_(ui, n, LNV_PROP_BOX_SHADOW, &v)) return;
    for (i = v.u.shadows.count; i-- > 0u;) {      /* the first one lies on top */
        const LnvUiShadow *s = &v.u.shadows.items[i];
        LnvBoxShadow sh;
        if (((s->flags & LNV_UI_SHADOW_INSET) != 0u) != inset || s->color.a == 0u) continue;
        sh.offset = s->offset;
        sh.blur = s->blur;
        sh.spread = s->spread;
        sh.color = s->color;
        if (inset) lnv_canvas_draw_inset_shadow(canvas, box, radii, &sh);
        else lnv_canvas_draw_box_shadow(canvas, box, radii, &sh);
    }
}

void lnv_uifx_draw_backdrop_(LnvUi *ui, LnvCanvas *canvas, const LnvUiNode_ *n, LnvRect box, LnvCornerRadii radii)
{
    LnvValue v;
    if (box.w <= 0.0f || box.h <= 0.0f || !lnv_uifx_list_(ui, n, LNV_PROP_BACKDROP_FILTER, &v)) return;
    if (!ui->reduced_transparency && lnv_r2d_has_filters_()) {
        LnvCanvasBackdrop b = lnv_canvas_backdrop_default();
        b.rect = box;
        b.radii = radii;
        b.filters = v.u.filters.items;
        b.filter_count = v.u.filters.count;
        lnv_canvas_draw_backdrop(canvas, &b);
    } else {
        /* The background that follows is made for glass: give it an opaque ground, or text runs into what is behind. */
        const LnvTheme *th = lnv_uistyle_effective_theme_ext_(ui, n);
        LnvColor8 fg = n->inherit_cache.foreground;
        bool dark_text = (uint32_t)fg.r * 2u + (uint32_t)fg.g * 5u + fg.b < 1024u;
        LnvColor8 ground = dark_text ? lnv_color8(255u, 255u, 255u, 255u) : lnv_color8(0u, 0u, 0u, 255u);
        LnvPaint paint;
        LnvValue tv;
        if (th != NULL && lnv_theme_token(th, "color.surface", &tv) == LNV_OK && tv.type == LNV_VALUE_COLOR) {
            ground = tv.u.color;
            ground.a = 255u;
        }
        paint = lnv_paint_solid(ground);
        lnv_canvas_fill_rounded_rect(canvas, box, radii, &paint);
        if (!lnv_r2d_has_filters_()) {
            lnv_uifx_log_once_(ui, LNV_UIFX_LOGGED_BACKDROP, LNV_LOG_INFO,
                               "`backdropFilter` is drawn as an opaque ground: built with LNV_RENDER2D_FILTERS=OFF");
        }
    }
}

/* ==== Less transparency ======================================================================= */

LnvResult lnv_ui_set_reduced_transparency(LnvUi *ui, bool reduced)
{
    LnvResult r;
    uint32_t i;
    LNV_VERIFY_ARG(ui != NULL);
    r = lnv_ui_enter_(ui, "lnv_ui_set_reduced_transparency");
    if (r != LNV_OK || ui->reduced_transparency == reduced) return r;
    ui->reduced_transparency = reduced;
    lnv_ui_mark_node_dirty_handle_(ui, ui->root, LNV_UI_DIRTY_RENDER);
    for (i = 0u; i < LNV_UI_MAX_VIEWPORTS; ++i) {
        if (ui->viewports[i].active) lnv_ui_mark_node_dirty_handle_(ui, ui->viewports[i].root, LNV_UI_DIRTY_RENDER);
    }
    return LNV_OK;
}

bool lnv_ui_reduced_transparency(const LnvUi *ui)
{
    if (ui == NULL || lnv_ui_enter_(ui, "lnv_ui_reduced_transparency") != LNV_OK) return false;
    return ui->reduced_transparency;
}
