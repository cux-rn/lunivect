/*
 * Lunivect UI - what a widget does before the UI is drawn: `prepare` of LnvWidgetCallbacks (RFC-0024 section 5.3)
 * SPDX-License-Identifier: MIT
 */
#include "ui_internal.h"

#include <math.h>

/* So long after it was last in view a widget is told that nobody looks at it. */
#define LNV_UIPRE_KEEPS_NS_ 2000000000ll

/* A node whose class has `prepare`. One that is gone stays until lnv_uipre_add_ needs its place. */
typedef struct LnvUiPrepared_ {
    LnvNode node;
    int64_t seen_ns;     /* when it was last in view */
    bool holds;          /* the last call had `in_view`: it may have something to let go of */
    bool in_view;
} LnvUiPrepared_;

static LnvUiPrepared_ *lnv_uipre_at_(LnvUi *ui, size_t i) { return LNV_VEC_AT(&ui->prepared, LnvUiPrepared_, i); }

static void lnv_uipre_tell_(LnvUi *ui, LnvUiPrepared_ *p, bool in_view, float scale)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, p->node);
    const LnvUiClassEntry_ *cls = n != NULL ? lnv_uireg_class_by_slot_(ui, n->class_slot) : NULL;
    const bool was_drawing = ui->in_draw;
    LnvWidgetPrepare info;
    LnvWidgetSelf self;
    p->holds = p->in_view = in_view;
    if (cls == NULL || cls->resolved_cb.prepare == NULL) return;
    memset(&info, 0, sizeof(info));
    info.size = (uint32_t)sizeof(info);
    info.in_view = in_view;
    info.device = lnv_r2d_device_(ui->render2d);
    info.bounds = lnv_rect(0.0f, 0.0f, n->layout.bounds.w, n->layout.bounds.h);
    info.content_scale = scale;
    lnv_ui_self_(ui, n, cls, LNV_UI_CB_(prepare), &self);
    ui->in_draw = true;   /* it may do as much as `draw` */
    cls->resolved_cb.prepare(&self, &info);
    ui->in_draw = was_drawing;
}

/* Those that have been out of view for long enough; the timer for the next one. */
static void lnv_uipre_late_(void *user)
{
    LnvUi *ui = (LnvUi *)user;
    int64_t next = INT64_MAX;
    size_t i;
    for (i = 0u; i < ui->prepared.count; ++i) {
        LnvUiPrepared_ *p = lnv_uipre_at_(ui, i);
        const int64_t due = lnv_ui_deadline_add_(p->seen_ns, LNV_UIPRE_KEEPS_NS_);
        if (!p->holds || p->in_view) continue;
        if (due <= ui->frame.time_ns) lnv_uipre_tell_(ui, p, false, ui->draw_active_scale);
        else if (due < next) next = due;
    }
    if (next != INT64_MAX) lnv_ui_late_at_(ui, &ui->prepare_late, next);
}

static LnvResult lnv_uipre_add_(LnvUi *ui, LnvNode node)
{
    LnvUiPrepared_ p;
    if (ui->prepared.count == ui->prepared.capacity) {
        size_t i, kept = 0u;
        for (i = 0u; i < ui->prepared.count; ++i) {
            if (lnv_ui_get_node_(ui, lnv_uipre_at_(ui, i)->node) != NULL) *lnv_uipre_at_(ui, kept++) = *lnv_uipre_at_(ui, i);
        }
        ui->prepared.count = kept;
    }
    memset(&p, 0, sizeof(p));
    p.node = node;
    return lnv_vec_push(&ui->prepared, &p);
}

static LnvRect lnv_uipre_through_(const LnvMat3 *m, LnvRect r)
{
    LnvVec2 lo = lnv_mat3_transform_point(*m, lnv_vec2(r.x, r.y)), hi = lo;
    int i;
    for (i = 1; i < 4; ++i) {
        const LnvVec2 q = lnv_mat3_transform_point(*m, lnv_vec2(r.x + ((i & 1) != 0 ? r.w : 0.0f), r.y + ((i & 2) != 0 ? r.h : 0.0f)));
        lo = lnv_vec2(fminf(lo.x, q.x), fminf(lo.y, q.y));
        hi = lnv_vec2(fmaxf(hi.x, q.x), fmaxf(hi.y, q.y));
    }
    return lnv_rect(lo.x, lo.y, hi.x - lo.x, hi.y - lo.y);
}

/* Whether some of `n` can be seen in a viewport of that size. What lies above it or is transparent does not count. */
static bool lnv_uipre_in_view_(const LnvUi *ui, const LnvUiNode_ *n, LnvViewportId viewport, LnvNode root, float w, float h)
{
    LnvRect r = lnv_rect(0.0f, 0.0f, n->layout.bounds.w, n->layout.bounds.h);
    uint32_t guard = 0u;
    for (;;) {
        const LnvUiClassEntry_ *cls;
        const LnvUiNode_ *p;
        LnvRect area;
        LnvMat3 m;
        if (!n->layout.has_arranged || n->layout_cache.visibility != 0u || (n->flags & LNV_UI_NODE_FLAG_HIDDEN_BY_PARENT) != 0u ||
            !(r.w > 0.0f && r.h > 0.0f)) {
            return false;
        }
        (void)lnv_uidraw_node_xform_(ui, n, &m);
        r = lnv_uipre_through_(&m, r);
        if (n->parent.id == 0u || (n->flags & (LNV_UI_NODE_FLAG_VIEWPORT_ROOT | LNV_UI_NODE_FLAG_POPUP_ROOT)) != 0u) break;
        p = lnv_ui_get_node_(ui, n->parent);
        if (p == NULL || ++guard > LNV_UI_MAX_DEPTH) return false;
        area = lnv_rect(0.0f, 0.0f, p->layout.bounds.w, p->layout.bounds.h);
        cls = lnv_uireg_class_by_slot_(ui, p->class_slot);
        if (cls != NULL && cls->project != NULL) {
            r = area;   /* turned in space: it may be anywhere in there */
        } else {
            if ((p->layout_cache.flags & LNV_UI_HOT_FLAG_CLIP) != 0u || (cls != NULL && cls->hooks != NULL && cls->hooks->clips_children)) {
                r = lnv_rect_intersect(r, area);
            }
            if (cls != NULL && cls->hooks != NULL && cls->hooks->child_area != NULL && cls->hooks->child_area(ui, p, &area)) {
                r = lnv_rect_intersect(r, area);
            }
        }
        n = p;
    }
    if (n->self_handle.id != root.id && (n->flags & LNV_UI_NODE_FLAG_POPUP_ROOT) == 0u) return false;   /* in no window */
    if (viewport == LNV_VIEWPORT_MAIN && n->self_handle.id == root.id) r.y += ui->ime_pan_y;
    if (w > 0.0f && h > 0.0f) r = lnv_rect_intersect(r, lnv_rect(0.0f, 0.0f, w, h));
    return r.w > 0.0f && r.h > 0.0f;
}

static void lnv_uipre_before_draw_(LnvUi *ui, LnvViewportId viewport, LnvNode root, float w, float h, float scale)
{
    size_t i;
    for (i = 0u; i < ui->prepared.count; ++i) {
        LnvUiPrepared_ *p = lnv_uipre_at_(ui, i);
        const LnvUiNode_ *n = lnv_ui_get_node_(ui, p->node);
        if (n == NULL || lnv_ui_node_viewport_(ui, p->node) != viewport) continue;
        if (lnv_uipre_in_view_(ui, n, viewport, root, w, h)) {
            p->seen_ns = ui->frame.time_ns;
            lnv_uipre_tell_(ui, p, true, scale);
        } else if (p->in_view) {
            p->in_view = false;
            lnv_ui_late_at_(ui, &ui->prepare_late, lnv_ui_deadline_add_(p->seen_ns, LNV_UIPRE_KEEPS_NS_));
        }
    }
}

static void lnv_uipre_out_of_view_(LnvUi *ui, LnvViewportId viewport)
{
    size_t i;
    for (i = 0u; i < ui->prepared.count; ++i) {
        LnvUiPrepared_ *p = lnv_uipre_at_(ui, i);
        if (p->holds && lnv_ui_node_viewport_(ui, p->node) == viewport) lnv_uipre_tell_(ui, p, false, ui->draw_active_scale);
    }
}

static const LnvUiPrepareHooks_ lnv_uipre_hooks_ = {lnv_uipre_add_, lnv_uipre_before_draw_, lnv_uipre_out_of_view_};

void lnv_ui_prepare_use_(LnvUi *ui)
{
    if (ui->prepare != NULL) return;
    ui->prepare = &lnv_uipre_hooks_;
    lnv_vec_init(&ui->prepared, ui->alloc, sizeof(LnvUiPrepared_), LNV_ALIGNOF(LnvUiPrepared_));
    ui->prepare_late.run = lnv_uipre_late_;
    ui->prepare_late.user = ui;
}
