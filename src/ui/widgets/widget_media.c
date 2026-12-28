/*
 * Lunivect UI - Phase 2 media & custom-drawing widgets: Image, Canvas + lnv_ui_canvas_set_draw
 * (T2-UI-02 PR 3, RFC-0007, RFC-0011 §6, §13).
 * SPDX-License-Identifier: MIT
 */
#include "widget_common.h"
#include "../../render2d/drawing_ops.h"

#include <math.h>
#include <string.h>

/* ==== Image (borrowed LnvRender2DImage with fit modes & tint) ================================ */

/* Enum values from metadata/widgets/Image.json: 0=contain, 1=cover, 2=fill, 3=none, 4=scaleDown. */
#define LNV_IMG_FIT_CONTAIN 0u
#define LNV_IMG_FIT_COVER 1u
#define LNV_IMG_FIT_FILL 2u
#define LNV_IMG_FIT_NONE 3u
#define LNV_IMG_FIT_SCALE_DOWN 4u

static LnvRender2DImage lnv_wm_img_source_(const LnvUi *ui, const LnvUiNode_ *n)
{
    LnvRender2DImage none = {0u};
    const LnvUiPropEntry_ *ps = lnv_uireg_prop_by_id_(ui, LNV_PROP_SOURCE);
    if (ps != NULL && lnv_uiprop_is_applicable_(ui, n, ps)) {
        LnvValue v;
        (void)lnv_uiprop_eval_(ui, n, ps, &v);
        if (v.type == LNV_VALUE_IMAGE) return v.u.image;
    }
    return none;
}

static uint32_t lnv_wm_img_fit_(const LnvUi *ui, const LnvUiNode_ *n)
{
    const LnvUiPropEntry_ *pf = lnv_uireg_prop_by_id_(ui, LNV_PROP_FIT);
    if (pf != NULL && lnv_uiprop_is_applicable_(ui, n, pf)) {
        LnvValue v;
        (void)lnv_uiprop_eval_(ui, n, pf, &v);
        if (v.type == LNV_VALUE_ENUM && v.u.bits <= LNV_IMG_FIT_SCALE_DOWN) return v.u.bits;
    }
    return LNV_IMG_FIT_CONTAIN;
}

static LnvColor8 lnv_wm_img_tint_(const LnvUi *ui, const LnvUiNode_ *n)
{
    const LnvUiPropEntry_ *pt = lnv_uireg_prop_by_id_(ui, LNV_PROP_TINT);
    if (pt != NULL && lnv_uiprop_is_applicable_(ui, n, pt)) {
        LnvValue v;
        (void)lnv_uiprop_eval_(ui, n, pt, &v);
        return lnv_uival_color8_(&v, lnv_color8(255u, 255u, 255u, 255u));
    }
    return lnv_color8(255u, 255u, 255u, 255u);
}

LnvMeasureResult lnv_wm_img_measure_dims_(const LnvUi *ui, const LnvUiNode_ *n, LnvConstraints c,
                                          uint32_t iw, uint32_t ih)
{
    LnvMeasureResult m;
    float nat_w = (float)iw, nat_h = (float)ih;
    uint32_t fit;

    m.size = lnv_vec2(0.0f, 0.0f);
    m.baseline = NAN;
    if (n == NULL) return m;

    fit = lnv_wm_img_fit_(ui, n);
    if (nat_w > 0.0f && nat_h > 0.0f) {
        float w = nat_w;
        float h = nat_h;
        if (fit == LNV_IMG_FIT_CONTAIN || fit == LNV_IMG_FIT_SCALE_DOWN) {
            bool has_mw = isfinite(c.max_width);
            bool has_mh = isfinite(c.max_height);
            if (has_mw && has_mh) {
                float sx = c.max_width / nat_w;
                float sy = c.max_height / nat_h;
                float s = fminf(sx, sy);
                if (s < 1.0f || (fit == LNV_IMG_FIT_CONTAIN && (w < c.min_width || h < c.min_height))) {
                    float scale = (fit == LNV_IMG_FIT_SCALE_DOWN) ? fminf(1.0f, s) : s;
                    if (scale < 1.0f) {
                        w = nat_w * scale;
                        h = nat_h * scale;
                    }
                }
            } else if (has_mw && nat_w > c.max_width) {
                float s = c.max_width / nat_w;
                w = c.max_width;
                h = nat_h * s;
            } else if (has_mh && nat_h > c.max_height) {
                float s = c.max_height / nat_h;
                w = nat_w * s;
                h = c.max_height;
            }
        }
        m.size.x = fmaxf(c.min_width, fminf(w, c.max_width));
        m.size.y = fmaxf(c.min_height, fminf(h, c.max_height));
    } else {
        m.size.x = isfinite(c.min_width) ? c.min_width : 0.0f;
        m.size.y = isfinite(c.min_height) ? c.min_height : 0.0f;
    }
    return m;
}

static LnvMeasureResult lnv_wm_img_measure_(const LnvWidgetSelf *self, LnvConstraints c)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    uint32_t iw = 0u, ih = 0u;
    if (n != NULL && self->ui->render2d != NULL) {
        LnvRender2DImage src = lnv_wm_img_source_(self->ui, n);
        if (src.id != 0u) (void)lnv_render2d_image_size(self->ui->render2d, src, &iw, &ih);
    }
    return lnv_wm_img_measure_dims_(self->ui, n, c, iw, ih);
}

void lnv_wm_img_draw_handle_(LnvUi *ui, const LnvUiNode_ *n, LnvCanvas *canvas, LnvRect bounds,
                             LnvRender2DImage src, uint32_t iw, uint32_t ih)
{
    LnvRect cr, dst;
    float nat_w, nat_h;
    uint32_t fit;
    LnvColor8 tint;
    bool need_clip = false;

    if (n == NULL || src.id == 0u || iw == 0u || ih == 0u) return;

    cr = lnv_w_content_rect_(n, bounds);
    if (cr.w <= 0.0f || cr.h <= 0.0f) return;

    nat_w = (float)iw;
    nat_h = (float)ih;
    fit = lnv_wm_img_fit_(ui, n);
    tint = lnv_wm_img_tint_(ui, n);
    if (tint.a == 0u) return;

    switch (fit) {
    case LNV_IMG_FIT_FILL:
        dst = cr;
        break;
    case LNV_IMG_FIT_COVER: {
        float s = fmaxf(cr.w / nat_w, cr.h / nat_h);
        float dw = nat_w * s;
        float dh = nat_h * s;
        dst = lnv_rect(cr.x + (cr.w - dw) * 0.5f, cr.y + (cr.h - dh) * 0.5f, dw, dh);
        need_clip = true;
        break;
    }
    case LNV_IMG_FIT_NONE:
        dst = lnv_rect(cr.x + (cr.w - nat_w) * 0.5f, cr.y + (cr.h - nat_h) * 0.5f, nat_w, nat_h);
        need_clip = (nat_w > cr.w + 0.5f || nat_h > cr.h + 0.5f);
        break;
    case LNV_IMG_FIT_SCALE_DOWN: {
        float s = fminf(1.0f, fminf(cr.w / nat_w, cr.h / nat_h));
        float dw = nat_w * s;
        float dh = nat_h * s;
        dst = lnv_rect(cr.x + (cr.w - dw) * 0.5f, cr.y + (cr.h - dh) * 0.5f, dw, dh);
        break;
    }
    case LNV_IMG_FIT_CONTAIN:
    default: {
        float s = fminf(cr.w / nat_w, cr.h / nat_h);
        float dw = nat_w * s;
        float dh = nat_h * s;
        dst = lnv_rect(cr.x + (cr.w - dw) * 0.5f, cr.y + (cr.h - dh) * 0.5f, dw, dh);
        break;
    }
    }

    if (need_clip) lnv_uidraw_push_clip_rect_(ui, canvas, cr);
    {
        const LnvColor8 was = lnv_r2d_canvas_set_current_(canvas, lnv_w_effective_fg_(ui, n));   /* `currentColor` of a drawing */
        lnv_canvas_draw_image(canvas, src, NULL, dst, tint, LNV_CANVAS_SAMPLING_LINEAR);
        (void)lnv_r2d_canvas_set_current_(canvas, was);
    }
    if (need_clip) lnv_canvas_pop(canvas);
}

static void lnv_wm_img_draw_(const LnvWidgetSelf *self, LnvCanvas *canvas, LnvRect bounds)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    LnvRender2DImage src;
    uint32_t iw = 0u, ih = 0u;
    if (n == NULL || self->ui->render2d == NULL) return;
    src = lnv_wm_img_source_(self->ui, n);
    if (src.id == 0u) return;
    if (lnv_render2d_image_size(self->ui->render2d, src, &iw, &ih) != LNV_OK) return;
    lnv_wm_img_draw_handle_(self->ui, n, canvas, bounds, src, iw, ih);
}

static const LnvUiCallbacksShort_ lnv_cb_image_ = {
    (uint32_t)sizeof(LnvUiCallbacksShort_), NULL, NULL, lnv_wm_img_measure_, NULL,
    lnv_wm_img_draw_, NULL, NULL, NULL, NULL
};

/* ==== Canvas (clipped custom Render2D drawing surface, RFC-0011 §6) ========================== */

static LnvResult lnv_wm_canvas_init_(const LnvWidgetSelf *self)
{
    /* Canvas clips to its bounds by default (RFC-0011 §6, 2026-12-09 revision). */
    return lnv_node_set_bool(self->ui, self->node, LNV_PROP_CLIP, true);
}

static LnvMeasureResult lnv_wm_canvas_measure_(const LnvWidgetSelf *self, LnvConstraints c)
{
    LnvMeasureResult m;
    (void)self;
    m.size.x = isfinite(c.min_width) ? c.min_width : 0.0f;
    m.size.y = isfinite(c.min_height) ? c.min_height : 0.0f;
    m.baseline = NAN;
    return m;
}

static const LnvUiCallbacksShort_ lnv_cb_canvas_ = {
    (uint32_t)sizeof(LnvUiCallbacksShort_), lnv_wm_canvas_init_, NULL, lnv_wm_canvas_measure_, NULL,
    NULL, NULL, NULL, NULL, NULL
};

void lnv_wm_canvas_invoke_draw_(LnvUi *ui, const LnvUiNode_ *n, LnvCanvas *canvas, LnvRect bounds)
{
    size_t i;
    if (ui == NULL || n == NULL) return;
    for (i = 0u; i < ui->canvas_draws.count; ++i) {
        const LnvUiCanvasDrawEntry_ *e = LNV_VEC_AT(&ui->canvas_draws, LnvUiCanvasDrawEntry_, i);
        if (e->node.id == n->self_handle.id && e->fn != NULL) {
            e->fn(ui, n->self_handle, canvas, bounds, e->user);
            return;
        }
    }
}

void lnv_wm_canvas_on_node_destroy_(LnvUi *ui, LnvNode handle)
{
    size_t i;
    if (ui == NULL || handle.id == 0u) return;
    for (i = 0u; i < ui->canvas_draws.count; ++i) {
        if (LNV_VEC_AT(&ui->canvas_draws, LnvUiCanvasDrawEntry_, i)->node.id == handle.id) {
            if (i + 1u < ui->canvas_draws.count) {
                *LNV_VEC_AT(&ui->canvas_draws, LnvUiCanvasDrawEntry_, i) =
                    *LNV_VEC_AT(&ui->canvas_draws, LnvUiCanvasDrawEntry_, ui->canvas_draws.count - 1u);
            }
            ui->canvas_draws.count--;
            return;
        }
    }
}

LnvResult lnv_ui_canvas_set_draw(LnvUi *ui, LnvNode node, LnvUiCanvasDrawFn fn, void *user)
{
    LnvUiNode_ *n;
    const LnvUiClassEntry_ *canvas_cls;
    size_t i;
    LnvResult r;

    LNV_VERIFY_ARG(ui != NULL);
    r = lnv_ui_check_mutable_(ui, "lnv_ui_canvas_set_draw");
    if (r != LNV_OK) return r;
    n = lnv_ui_get_node_(ui, node);
    if (n == NULL) return LNV_ERR_STALE_HANDLE;

    canvas_cls = lnv_uireg_class_by_id_(ui, LNV_WIDGET_CANVAS);
    if (canvas_cls == NULL || !lnv_uireg_class_is_a_(ui, n->class_slot, canvas_cls->slot)) {
        return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT,
                            "lnv_ui_canvas_set_draw: node is not a Canvas (or subclass)");
    }

    if (fn == NULL) {
        lnv_wm_canvas_on_node_destroy_(ui, node);
        n->dirty |= (uint16_t)LNV_UI_DIRTY_RENDER;
        ui->tree_dirty |= LNV_UI_DIRTY_RENDER;
        return LNV_OK;
    }

    for (i = 0u; i < ui->canvas_draws.count; ++i) {
        LnvUiCanvasDrawEntry_ *e = LNV_VEC_AT(&ui->canvas_draws, LnvUiCanvasDrawEntry_, i);
        if (e->node.id == node.id) {
            e->fn = fn;
            e->user = user;
            n->dirty |= (uint16_t)LNV_UI_DIRTY_RENDER;
            ui->tree_dirty |= LNV_UI_DIRTY_RENDER;
            return LNV_OK;
        }
    }

    {
        LnvUiCanvasDrawEntry_ entry;
        entry.node = node;
        entry.fn = fn;
        entry.user = user;
        r = lnv_vec_push(&ui->canvas_draws, &entry);
        if (r != LNV_OK) return r;
    }
    n->dirty |= (uint16_t)LNV_UI_DIRTY_RENDER;
    ui->tree_dirty |= LNV_UI_DIRTY_RENDER;
    return LNV_OK;
}

/* ==== Public Registration Functions (ui_widgets.h) =========================================== */

LnvResult lnv_ui_register_widget_image(LnvUi *ui)
{
    LnvResult r = lnv_uireg_register_builtin_class_(ui, &lnv_meta_widget_image_, &lnv_cb_image_, 0u, 1u);
    if (r == LNV_OK) lnv_uireg_set_hooks_(ui, LNV_WIDGET_IMAGE, &lnv_hooks_leave_);
    return r;
}

LnvResult lnv_ui_register_widget_canvas(LnvUi *ui)
{
    return lnv_uireg_register_builtin_class_(ui, &lnv_meta_widget_canvas_, &lnv_cb_canvas_, 0u, 1u);
}
