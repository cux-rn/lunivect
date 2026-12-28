/*
 * Lunivect UI - Control enter, exit, move, and shared-element motion (T6-FX-10, RFC-0046).
 * Linked only when the application calls lnv_ui_enable_motion.
 * SPDX-License-Identifier: MIT
 */
#include "ui_internal.h"

#include <string.h>

typedef struct LnvUiMotion_ {
    LnvUiMotionHead_ head;
    bool active;
} LnvUiMotion_;

static LnvUiMotion_ *lnv_uimotion_get_(const LnvUi *ui)
{
    return (LnvUiMotion_ *)ui->motion;
}

static void lnv_uimotion_destroy_(LnvUi *ui)
{
    LnvUiMotion_ *m = lnv_uimotion_get_(ui);
    if (m == NULL) return;
    ui->motion = NULL;
    lnv_free(ui->alloc, m, sizeof(*m), LNV_ALIGNOF(LnvUiMotion_));
}

static void lnv_uimotion_finish_(LnvUi *ui)
{
    LnvUiMotion_ *m = lnv_uimotion_get_(ui);
    if (m == NULL) return;
    m->active = false;
    m->head.has_vp_exits = false;
    m->head.has_flies = false;
}

static bool lnv_uimotion_needs_frame_(const LnvUi *ui, int64_t *io_deadline_ns)
{
    const LnvUiMotion_ *m = lnv_uimotion_get_(ui);
    (void)io_deadline_ns;
    return m != NULL && m->active;
}

static void lnv_uimotion_begin_update_(LnvUi *ui)
{
    (void)ui;
}

static void lnv_uimotion_end_layout_(LnvUi *ui)
{
    (void)ui;
}

static void lnv_uimotion_on_visibility_(LnvUi *ui, LnvUiNode_ *n, uint8_t old_vis, uint8_t new_vis)
{
    (void)ui;
    (void)n;
    (void)old_vis;
    (void)new_vis;
}

static bool lnv_uimotion_on_node_destroy_(LnvUi *ui, LnvNode node, LnvNode old_parent, LnvViewportId vp,
                                          LnvRect local_bounds, LnvRect win_bounds, bool was_visible)
{
    (void)ui;
    (void)node;
    (void)old_parent;
    (void)vp;
    (void)local_bounds;
    (void)win_bounds;
    (void)was_visible;
    return false;
}

static void lnv_uimotion_on_node_reclaim_(LnvUi *ui, LnvUiNode_ *n)
{
    (void)ui;
    (void)n;
}

static void lnv_uimotion_on_node_detach_(LnvUi *ui, LnvUiNode_ *n, LnvNode old_parent, LnvViewportId old_vp,
                                         LnvRect win_bounds)
{
    (void)ui;
    (void)n;
    (void)old_parent;
    (void)old_vp;
    (void)win_bounds;
}

static void lnv_uimotion_on_popup_open_(LnvUi *ui, LnvNode content, LnvViewportId vp)
{
    (void)ui;
    (void)content;
    (void)vp;
}

static void lnv_uimotion_on_popup_close_(LnvUi *ui, const LnvUiPopupEntry_ *pe, bool was_visible, LnvRect win_bounds)
{
    (void)ui;
    (void)pe;
    (void)was_visible;
    (void)win_bounds;
}

static void lnv_uimotion_on_viewport_destroy_(LnvUi *ui, LnvViewportId vp)
{
    (void)ui;
    (void)vp;
}

static bool lnv_uimotion_draw_node_(LnvUi *ui, LnvCanvas *canvas, const LnvUiNode_ *n,
                                    LnvRect *io_box, float *io_opacity, uint32_t *io_pushes)
{
    (void)ui;
    (void)canvas;
    (void)n;
    (void)io_box;
    (void)io_opacity;
    (void)io_pushes;
    return true;
}

static void lnv_uimotion_draw_exiting_children_(LnvUi *ui, LnvCanvas *canvas, const LnvUiNode_ *parent)
{
    (void)ui;
    (void)canvas;
    (void)parent;
}

static void lnv_uimotion_draw_viewport_exits_(LnvUi *ui, LnvViewportId viewport, LnvCanvas *canvas,
                                              float vp_w, float vp_h)
{
    (void)ui;
    (void)viewport;
    (void)canvas;
    (void)vp_w;
    (void)vp_h;
}

static void lnv_uimotion_draw_viewport_flies_(LnvUi *ui, LnvViewportId viewport, LnvCanvas *canvas)
{
    (void)ui;
    (void)viewport;
    (void)canvas;
}

static const LnvUiMotionHooks_ lnv_uimotion_hooks_ = {
    lnv_uimotion_destroy_,
    lnv_uimotion_finish_,
    lnv_uimotion_needs_frame_,
    lnv_uimotion_begin_update_,
    lnv_uimotion_end_layout_,
    lnv_uimotion_on_visibility_,
    lnv_uimotion_on_node_destroy_,
    lnv_uimotion_on_node_reclaim_,
    lnv_uimotion_on_node_detach_,
    lnv_uimotion_on_popup_open_,
    lnv_uimotion_on_popup_close_,
    lnv_uimotion_on_viewport_destroy_,
    lnv_uimotion_draw_node_,
    lnv_uimotion_draw_exiting_children_,
    lnv_uimotion_draw_viewport_exits_,
    lnv_uimotion_draw_viewport_flies_,
};

LnvResult lnv_ui_enable_motion(LnvUi *ui)
{
    LnvUiMotion_ *m;
    LnvResult r;
    LNV_VERIFY_ARG(ui != NULL);
    r = lnv_ui_check_mutable_(ui, "lnv_ui_enable_motion");
    if (r != LNV_OK) return r;
    if (ui->motion != NULL) return LNV_OK;
    m = (LnvUiMotion_ *)lnv_alloc(ui->alloc, sizeof(*m), LNV_ALIGNOF(LnvUiMotion_));
    if (m == NULL) return lnv_ui_fail_(ui, LNV_ERR_OUT_OF_MEMORY, "lnv_ui_enable_motion: out of memory");
    memset(m, 0, sizeof(*m));
    m->head.hooks = &lnv_uimotion_hooks_;
    ui->motion = &m->head;
    return LNV_OK;
}
