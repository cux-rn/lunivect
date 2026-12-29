/*
 * Lunivect UI - TiltView: a card in perspective, with a back, that can lean towards the pointer (T6-FX-08, RFC-0053 §3).
 * SPDX-License-Identifier: MIT
 *
 * The view itself lies flat: its box, its background and where it hears the pointer do not move. What turns is its content, which is
 * drawn as one layer (lnv_canvas_push_warp_layer). The rest of the UI asks lnv_wtilt_matrix_ where something in it is seen
 * (LnvUiProject_), so that a press lands on what is under the pointer.
 */
#include "widget_common.h"
#include "../ui_late.h"

#include <math.h>
#include <string.h>

/* The spring of ui_scroll.c, a little slower: a response of 0.3 s, without an overshoot. */
#define LNV_WTILT_OMEGA (6.283185307179586 / 0.3)
#define LNV_WTILT_MAX_STEP_NS (50LL * LNV_NS_PER_MS)
#define LNV_WTILT_HEAD_START_NS (8LL * LNV_NS_PER_MS)
#define LNV_WTILT_NEAR 0.02f            /* degrees */

#define LNV_WTILT_RAD 0.017453292519943295f

typedef struct LnvUiTiltViewState_ {
    LnvUi *ui;
    LnvNode node;
    LnvUiLate_ late;
    float lean[2];                      /* degrees about the horizontal and the vertical line, on top of the properties */
    float speed[2];                     /* degrees in a second */
    float at[2];                        /* where the pointer is, -1..1 from the middle to the edges; 0: not over the view */
    int64_t since_ns;                   /* 0: it stands still */
} LnvUiTiltViewState_;

static float lnv_wtilt_prop_(const LnvUi *ui, const LnvUiNode_ *n, LnvPropId id)
{
    const LnvUiPropEntry_ *pe = lnv_uireg_prop_by_id_(ui, id);
    LnvValue v;
    if (pe == NULL) return 0.0f;
    (void)lnv_uiprop_eval_(ui, n, pe, &v);
    return v.type == LNV_VALUE_FLOAT && isfinite(v.u.f) ? v.u.f : 0.0f;
}

/* In radians. */
static LnvVec2 lnv_wtilt_angles_(const LnvUi *ui, const LnvUiNode_ *n)
{
    const LnvUiTiltViewState_ *st = (const LnvUiTiltViewState_ *)lnv_ui_builtin_state_(ui, n, LNV_WIDGET_TILT_VIEW);
    LnvVec2 a = lnv_vec2(lnv_wtilt_prop_(ui, n, LNV_PROP_ROTATE_X), lnv_wtilt_prop_(ui, n, LNV_PROP_ROTATE_Y));
    if (st != NULL) a = lnv_vec2(a.x + st->lean[0], a.y + st->lean[1]);
    return lnv_vec2(fmodf(a.x, 360.0f) * LNV_WTILT_RAD, fmodf(a.y, 360.0f) * LNV_WTILT_RAD);
}

/* The eye is straight in front of the middle, so perspective does not change which side it sees. */
static bool lnv_wtilt_from_behind_(LnvVec2 angles)
{
    return cosf(angles.x) * cosf(angles.y) < 0.0f;
}

static bool lnv_wtilt_matrix_(const LnvUi *ui, const LnvUiNode_ *n, LnvMat3 *out)
{
    const LnvVec2 a = lnv_wtilt_angles_(ui, n);
    const float w = n->layout.bounds.w, h = n->layout.bounds.h;
    LnvMat4 m;
    uint32_t i;
    if (a.x == 0.0f && a.y == 0.0f) return false;
    m = lnv_mat4_tilt(lnv_vec2(0.5f * w, 0.5f * h), a.x, a.y, lnv_wtilt_prop_(ui, n, LNV_PROP_PERSPECTIVE));
    for (i = 0u; i < 3u; ++i) {
        const uint32_t col = i == 2u ? 12u : i * 4u;
        out->m[i * 3u] = m.m[col];
        out->m[i * 3u + 1u] = m.m[col + 1u];
        out->m[i * 3u + 2u] = m.m[col + 3u];
    }
    if (n->child_count > 1u && lnv_wtilt_from_behind_(a)) {
        /* The back is put on the card so that it reads right when the card has been turned over, whichever way that was. */
        const uint32_t axis = cosf(a.y) < 0.0f ? 0u : 1u;
        const float size = axis == 0u ? w : h;
        for (i = 0u; i < 3u; ++i) {
            out->m[6u + i] += out->m[axis * 3u + i] * size;
            out->m[axis * 3u + i] = -out->m[axis * 3u + i];
        }
    }
    return true;
}

static bool lnv_wtilt_push_(LnvUi *ui, LnvCanvas *canvas, const LnvUiNode_ *n)
{
    LnvCanvasLayer layer = lnv_canvas_layer_default();
    LnvCanvasWarp warp = lnv_canvas_warp_default();
    LnvUiTiltViewState_ *st = (LnvUiTiltViewState_ *)lnv_ui_builtin_state_(ui, n, LNV_WIDGET_TILT_VIEW);
    LnvMat4 m = lnv_mat4_identity();
    LnvMat3 h;
    uint32_t i;
    if (st != NULL && ui->less_motion && (st->lean[0] != 0.0f || st->lean[1] != 0.0f)) lnv_ui_late_(ui, &st->late);   /* since now */
    /* Deeper than layers can be inside of each other it is drawn flat, and the rest of the window as always. */
    if (lnv_r2d_canvas_layer_depth_(canvas) >= LNV_CANVAS_MAX_LAYER_DEPTH || !lnv_wtilt_matrix_(ui, n, &h) ||
        !lnv_uifx_children_box_(ui, n, &layer.bounds)) {
        return false;
    }
    for (i = 0u; i < 3u; ++i) {
        const uint32_t col = i == 2u ? 12u : i * 4u;
        m.m[col] = h.m[i * 3u];
        m.m[col + 1u] = h.m[i * 3u + 1u];
        m.m[col + 3u] = h.m[i * 3u + 2u];
    }
    warp.matrix = &m;
    lnv_canvas_push_warp_layer(canvas, &layer, &warp);
    return true;
}

static const LnvUiProject_ lnv_wtilt_project_ = {lnv_wtilt_matrix_, lnv_wtilt_push_};

/* Shows the side that is seen, and hides the other one. Outside of the layout the application may hear that something in it has lost
 * the focus, so the view may be gone after this. */
static void lnv_wtilt_sides_(LnvUi *ui, LnvNode node)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, node);
    LnvNode ch, shown = {0u};
    uint32_t seen, i;
    bool lost = false;
    if (n == NULL) return;
    seen = n->child_count > 1u && lnv_wtilt_from_behind_(lnv_wtilt_angles_(ui, n)) ? 1u : 0u;
    ch = n->first_child;
    for (i = 0u; ch.id != 0u; ++i) {
        const LnvNode at = ch;
        LnvUiNode_ *cn = lnv_ui_get_node_(ui, ch);
        if (cn == NULL) break;
        ch = cn->next_sibling;
        if (i == seen) shown = at;
        if (((cn->flags & LNV_UI_NODE_FLAG_HIDDEN_BY_PARENT) == 0u) == (i == seen)) continue;
        /* Not lnv_ui_show_child_: a side comes and goes because the card turns, so `enterMotion` and `exitMotion` have no part in it. */
        cn->flags ^= (uint16_t)LNV_UI_NODE_FLAG_HIDDEN_BY_PARENT;
        if (ui->motion != NULL) ui->motion->hooks->on_side(ui, cn, i == seen);
        lnv_ui_mark_node_dirty_handle_(ui, at, LNV_UI_DIRTY_RENDER | LNV_UI_DIRTY_SEMANTICS);
        if (i != seen && ui->focused_node.id != 0u && lnv_uiev_is_ancestor_ext_(ui, at, ui->focused_node)) lost = true;
    }
    /* After a layout lnv_uilay_run_ does it. */
    if (lost && ui->in_layout_depth == 0u) (void)lnv_node_focus(ui, lnv_uiev_first_focusable_in_(ui, shown), LNV_FOCUS_PROGRAM);
}

/* ---- The pointer ---------------------------------------------------------------------------- */

static void lnv_wtilt_go_(LnvUi *ui, LnvUiTiltViewState_ *st, float x, float y)
{
    if (st->at[0] == x && st->at[1] == y) return;
    st->at[0] = x;
    st->at[1] = y;
    lnv_ui_late_(ui, &st->late);
}

static void lnv_wtilt_late_(void *user)
{
    LnvUiTiltViewState_ *st = (LnvUiTiltViewState_ *)user;
    LnvUi *ui = st->ui;
    const LnvNode node = st->node;
    LnvUiNode_ *n = lnv_ui_get_node_(ui, node);
    const int64_t now = ui->frame.time_ns;
    bool moving = false;
    float t, most;
    uint32_t i;

    if (n == NULL) return;
    most = ui->less_motion ? 0.0f : fmaxf(lnv_wtilt_prop_(ui, n, LNV_PROP_POINTER_TILT), 0.0f);
    if (st->since_ns == 0 || now < st->since_ns) st->since_ns = now - LNV_WTILT_HEAD_START_NS;
    if (now - st->since_ns > LNV_WTILT_MAX_STEP_NS) st->since_ns = now - LNV_WTILT_MAX_STEP_NS;
    t = (float)((double)(now - st->since_ns) * 1e-9 * LNV_WTILT_OMEGA);
    for (i = 0u; i < 2u; ++i) {
        const float to = i == 0u ? -most * st->at[1] : most * st->at[0];   /* what is under the pointer goes down */
        const float d = st->lean[i] - to, c = st->speed[i] / (float)LNV_WTILT_OMEGA + d, e = expf(-t);
        st->lean[i] = to + (d + c * t) * e;
        st->speed[i] = (float)LNV_WTILT_OMEGA * (c - (d + c * t)) * e;
        if (ui->less_motion || (fabsf(st->lean[i] - to) < LNV_WTILT_NEAR && fabsf(st->speed[i]) < 1.0f)) {
            st->lean[i] = to;
            st->speed[i] = 0.0f;
        } else {
            moving = true;
        }
    }
    st->since_ns = moving ? now : 0;
    if (moving) lnv_ui_late_(ui, &st->late);
    ui->cursor_stale = true;
    lnv_ui_mark_node_dirty_(ui, n, LNV_UI_DIRTY_RENDER);
    lnv_wtilt_sides_(ui, node);   /* the last thing */
}

static bool lnv_wtilt_event_(const LnvWidgetSelf *self, LnvUiEvent *event)
{
    LnvUi *ui = self->ui;
    LnvUiTiltViewState_ *st = (LnvUiTiltViewState_ *)self->state;
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, self->node);
    if (n == NULL) return false;
    if (event->type == LNV_UI_EVENT_POINTER_LEAVE) {
        lnv_wtilt_go_(ui, st, 0.0f, 0.0f);
    } else if ((event->type == LNV_UI_EVENT_POINTER_MOVE || event->type == LNV_UI_EVENT_POINTER_ENTER) && event->input != NULL &&
               event->input->u.pointer.pointer_type != LNV_POINTER_TOUCH) {
        const float most = lnv_wtilt_prop_(ui, n, LNV_PROP_POINTER_TILT), w = n->layout.bounds.w, h = n->layout.bounds.h;
        const LnvVec2 at = lnv_uiev_vp_to_local_(ui, n, lnv_vec2(event->input->u.pointer.x, event->input->u.pointer.y));
        if (most > 0.0f && w > 0.0f && h > 0.0f && !ui->less_motion && isfinite(at.x) && isfinite(at.y)) {
            lnv_wtilt_go_(ui, st, lnv_clampf(2.0f * at.x / w - 1.0f, -1.0f, 1.0f), lnv_clampf(2.0f * at.y / h - 1.0f, -1.0f, 1.0f));
        }
    }
    return false;
}

/* ---- Widget callbacks ----------------------------------------------------------------------- */

static LnvResult lnv_wtilt_init_(const LnvWidgetSelf *self)
{
    LnvUiTiltViewState_ *st = (LnvUiTiltViewState_ *)self->state;
    st->ui = self->ui;
    st->node = self->node;
    st->late.run = lnv_wtilt_late_;
    st->late.user = st;
    return LNV_OK;
}

static void lnv_wtilt_fini_(const LnvWidgetSelf *self)
{
    lnv_ui_late_forget_(self->ui, &((LnvUiTiltViewState_ *)self->state)->late);
}

/* As large as the larger one of its sides: what comes after them is not there. */
static LnvMeasureResult lnv_wtilt_measure_(const LnvWidgetSelf *self, LnvConstraints c)
{
    return lnv_stack_measure_first_(self, c, 2u);
}

static void lnv_wtilt_arrange_(const LnvWidgetSelf *self, LnvRect content_rect)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    lnv_stack_arrange_(self, content_rect);
    /* It has been somewhere else, and the pointer did not leave it there. */
    if (n != NULL && (n->states & LNV_STATE_HOVER) == 0u) lnv_wtilt_go_(self->ui, (LnvUiTiltViewState_ *)self->state, 0.0f, 0.0f);
    lnv_wtilt_sides_(self->ui, self->node);   /* there may be other children now */
}

static void lnv_wtilt_prop_changed_(const LnvWidgetSelf *self, LnvPropId prop)
{
    LnvUi *ui = self->ui;
    if (prop == LNV_PROP_POINTER_TILT) {
        LnvUiTiltViewState_ *st = (LnvUiTiltViewState_ *)self->state;
        if (st->at[0] != 0.0f || st->at[1] != 0.0f) lnv_ui_late_(ui, &st->late);
    } else if (prop == LNV_PROP_ROTATE_X || prop == LNV_PROP_ROTATE_Y) {
        lnv_wtilt_sides_(ui, self->node);
    }
}

static const LnvWidgetCallbacks lnv_cb_tilt_view_ = {
    (uint32_t)sizeof(LnvWidgetCallbacks),
    lnv_wtilt_init_, lnv_wtilt_fini_, lnv_wtilt_measure_, lnv_wtilt_arrange_, NULL,
    lnv_wtilt_event_, NULL, lnv_wtilt_prop_changed_, NULL,
    NULL, NULL, NULL, NULL, NULL,
    NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL,
    NULL,
};

LnvResult lnv_ui_register_widget_tilt_view(LnvUi *ui)
{
    LnvResult r;
    if (ui == NULL) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_uireg_register_builtin_class_(ui, &lnv_meta_widget_tilt_view_, &lnv_cb_tilt_view_,
                                          sizeof(LnvUiTiltViewState_), LNV_ALIGNOF(LnvUiTiltViewState_));
    if (r == LNV_OK) {
        lnv_uireg_set_hooks_(ui, LNV_WIDGET_TILT_VIEW, &lnv_hooks_leave_);
        lnv_uireg_set_project_(ui, LNV_WIDGET_TILT_VIEW, &lnv_wtilt_project_);
        lnv_uireg_set_touch_part_(ui, LNV_WIDGET_TILT_VIEW, lnv_uitouch_no_part_);   /* `event` is for the mouse over it */
    }
    return r;
}
