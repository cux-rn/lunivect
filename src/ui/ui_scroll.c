/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Lunivect contributors
 *
 * How the content of a scrolling widget gets to where the wheel or an animated scroll function sends it
 * (RFC-0037 §3). The widget keeps its own position; a motion only knows how far there is still to go. So a list may
 * correct its position while rows above are measured, and the motion is none the wiser.
 */

#include "ui_internal.h"

#include <math.h>
#include <string.h>

/* A critically damped spring with a response of 0.18 s. It is evaluated in closed form, so that every frame rate
 * follows the same path. */
#define LNV_UISCROLL_OMEGA_ (6.283185307179586 / 0.18)
/* A motion begins this long before the frame in which it is seen first, or that frame would show nothing new. */
#define LNV_UISCROLL_HEAD_START_NS_ 8000000
#define LNV_UISCROLL_EPS_ 0.01 /* DIP; less than this is no movement */

typedef struct LnvUiScrollMotion_ {
    LnvNode node;       /* id 0: over; removed at the end of the step */
    int64_t time_ns;    /* followed up to here; INT64_MIN: not yet begun */
    double  left[2];    /* x, y: DIP from what is shown to the target; positive = towards the end */
    double  ahead[2];   /* the exact position minus what is shown, which is on whole pixels */
    double  speed[2];   /* DIP per second */
    bool    spring;     /* false: all the way in the next step */
    bool    has_goal;   /* the target is a row and moves with it: ask the widget in each step */
} LnvUiScrollMotion_;

static const LnvUiClassHooks_ *lnv_uiscroll_hooks_(const LnvUi *ui, const LnvUiNode_ *n)
{
    const LnvUiClassEntry_ *cls = lnv_uireg_class_by_slot_(ui, n->class_slot);
    const LnvUiClassHooks_ *hooks = cls != NULL ? cls->hooks : NULL;
    return hooks != NULL && hooks->scroll_range != NULL && hooks->scroll_by != NULL ? hooks : NULL;
}

static float lnv_uiscroll_side_(float v)
{
    return isfinite(v) && v > 0.0f ? v : 0.0f;
}

LnvThickness lnv_uiscroll_insets_(const LnvUi *ui, const LnvUiNode_ *n)
{
    const LnvUiPropEntry_ *pe = lnv_uireg_prop_by_id_(ui, LNV_PROP_CONTENT_INSETS);
    LnvThickness out = lnv_thickness(0.0f, 0.0f, 0.0f, 0.0f);
    LnvValue v;
    if (pe == NULL) return out;
    (void)lnv_uiprop_eval_(ui, n, pe, &v);
    if (v.type != LNV_VALUE_THICKNESS) return out;
    out.left = lnv_uiscroll_side_(v.u.thickness.left);
    out.top = lnv_uiscroll_side_(v.u.thickness.top);
    out.right = lnv_uiscroll_side_(v.u.thickness.right);
    out.bottom = lnv_uiscroll_side_(v.u.thickness.bottom);
    return out;
}

LnvRect lnv_uiscroll_inside_(LnvRect area, LnvThickness insets)
{
    return lnv_rect(area.x + insets.left, area.y + insets.top, fmaxf(0.0f, area.w - insets.left - insets.right),
                    fmaxf(0.0f, area.h - insets.top - insets.bottom));
}

double lnv_uiscroll_max_(double content, double insets, double view)
{
    return content > 0.0 ? fmax(0.0, content + insets - view) : 0.0;
}

double lnv_uiscroll_nearest_(double pos, double top, double bottom, double avail)
{
    double lo = fmin(top, bottom - avail), hi = fmax(top, bottom - avail);
    return pos < lo ? lo : (pos > hi ? hi : pos);
}

LnvVec2 lnv_uiscroll_wheel_view_(const LnvUi *ui, const LnvUiNode_ *n)
{
    LnvRect box = lnv_rect(0.0f, 0.0f, n->layout.bounds.w, n->layout.bounds.h);
    LnvRect in = lnv_uiscroll_inside_(box, lnv_uiscroll_insets_(ui, n));
    return lnv_vec2(in.w > 0.0f ? in.w : box.w, in.h > 0.0f ? in.h : box.h);
}

static LnvUiScrollMotion_ *lnv_uiscroll_find_(LnvUi *ui, LnvNode node)
{
    size_t i;
    for (i = 0u; i < ui->scroll_motions.count; ++i) {
        LnvUiScrollMotion_ *m = LNV_VEC_AT(&ui->scroll_motions, LnvUiScrollMotion_, i);
        if (m->node.id == node.id && node.id != 0u) return m;
    }
    return NULL;
}

static double lnv_uiscroll_clamp_(double v, double back, double forward)
{
    return v < -back ? -back : (v > forward ? forward : v);
}

static bool lnv_uiscroll_may_move_(const LnvUi *ui)
{
    return ui->has_frame && (ui->anim_driver == NULL || !lnv_anim_driver_reduced_motion(ui->anim_driver));
}

/* The motion of `node`, or a new one at rest. NULL: out of memory, or lnv_ui_destroy has dropped them all. */
static LnvUiScrollMotion_ *lnv_uiscroll_get_(LnvUi *ui, LnvNode node)
{
    LnvUiScrollMotion_ fresh;
    LnvUiScrollMotion_ *m = lnv_uiscroll_find_(ui, node);
    if (m != NULL || ui->ui_destroying) return m;
    memset(&fresh, 0, sizeof(fresh));
    fresh.node = node;
    fresh.time_ns = INT64_MIN;
    if (lnv_vec_push(&ui->scroll_motions, &fresh) != LNV_OK) return NULL;
    return LNV_VEC_AT(&ui->scroll_motions, LnvUiScrollMotion_, ui->scroll_motions.count - 1u);
}

bool lnv_uiscroll_add_(LnvUi *ui, LnvNode node, LnvVec2 delta, const LnvEvent *wheel)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, node);
    const LnvUiClassHooks_ *hooks = n != NULL ? lnv_uiscroll_hooks_(ui, n) : NULL;
    const LnvUiPropEntry_ *pe;
    LnvUiScrollMotion_ *m;
    LnvUiScrollRange_ range;
    double by[2], base[2], next[2];
    bool spring, keeps, moves = false;
    int a;

    if (hooks == NULL || !isfinite(delta.x) || !isfinite(delta.y)) return false;
    spring = (wheel == NULL || (wheel->u.pointer.wheel_flags & LNV_WHEEL_PRECISE) == 0u) && lnv_uiscroll_may_move_(ui);
    pe = spring ? lnv_uireg_prop_by_id_(ui, LNV_PROP_SMOOTH_SCROLL) : NULL;
    if (pe != NULL) {
        LnvValue v;
        (void)lnv_uiprop_eval_(ui, n, pe, &v);
        spring = v.type == LNV_VALUE_BOOL && v.u.b;
    } else {
        spring = false;
    }

    memset(&range, 0, sizeof(range));
    hooks->scroll_range(ui, n, &range);
    m = lnv_uiscroll_find_(ui, node);
    /* Fingers on a touchpad take hold of the content where it is; what the wheel had left to go is dropped. */
    keeps = m != NULL && (spring || !m->spring);
    by[0] = (double)delta.x;
    by[1] = (double)delta.y;
    for (a = 0; a < 2; ++a) {
        base[a] = keeps ? lnv_uiscroll_clamp_(m->left[a], range.back[a], range.forward[a]) : 0.0;
        next[a] = lnv_uiscroll_clamp_(base[a] + by[a], range.back[a], range.forward[a]);
        if (fabs(next[a] - base[a]) > LNV_UISCROLL_EPS_) moves = true;
    }
    if (!moves) return false; /* the target is at the end already: the view around this one may scroll */

    m = lnv_uiscroll_get_(ui, node);
    if (m == NULL) {
        hooks->scroll_by(ui, node, lnv_vec2((float)next[0], (float)next[1]));
        return true;
    }
    for (a = 0; a < 2; ++a) {
        m->left[a] = next[a];
        if (!spring) {
            m->ahead[a] = 0.0;
            m->speed[a] = 0.0;
        }
    }
    m->spring = spring;
    m->has_goal = false;
    return true;
}

bool lnv_uiscroll_to_(LnvUi *ui, LnvNode node, LnvVec2 delta, bool has_goal)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, node);
    LnvUiScrollMotion_ *m;
    /* Before the first layout nobody knows how far it may go: the motion would end at the start. */
    if (n == NULL || !n->layout.has_arranged || lnv_uiscroll_hooks_(ui, n) == NULL || !lnv_uiscroll_may_move_(ui)) {
        return false;
    }
    m = lnv_uiscroll_get_(ui, node);
    if (m == NULL) return false;
    m->left[0] = (double)delta.x;
    m->left[1] = (double)delta.y;
    m->spring = true;
    m->has_goal = has_goal;
    return true;
}

void lnv_uiscroll_stop_(LnvUi *ui, LnvNode node)
{
    LnvUiScrollMotion_ *m = ui->scroll_motions.count > 0u ? lnv_uiscroll_find_(ui, node) : NULL;
    if (m == NULL) return;
    m->node.id = 0u;
    if (!ui->scroll_in_step) {
        *m = *LNV_VEC_AT(&ui->scroll_motions, LnvUiScrollMotion_, ui->scroll_motions.count - 1u);
        ui->scroll_motions.count--;
    }
}

double lnv_uiscroll_left_(LnvUi *ui, LnvNode node, int axis)
{
    const LnvUiScrollMotion_ *m = lnv_uiscroll_find_(ui, node);
    return m != NULL ? m->left[axis] : 0.0;
}

void lnv_uiscroll_moved_(LnvUi *ui, LnvNode node)
{
    lnv_uisb_use_(ui, node);
    if (ui->scroll_mover.id == node.id) {
        ui->scroll_mover.id = 0u; /* this one is the motion's; what onScroll handlers do now is not */
        return;
    }
    lnv_uiscroll_stop_(ui, node);
}

bool lnv_uiscroll_write_(LnvUi *ui, LnvNode node, LnvVec2 offset)
{
    uint32_t saved_lay = ui->in_layout_depth;
    LnvResult r;
    LnvValue v;
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_POINT;
    v.u.vec2 = offset;
    ui->in_layout_depth = 0u; /* a widget may correct its own position while it is laid out */
    ui->scroll_write_depth++;
    r = lnv_node_set(ui, node, LNV_PROP_SCROLL_OFFSET, &v);
    ui->scroll_write_depth--;
    ui->in_layout_depth = saved_lay;
    return r == LNV_OK;
}

void lnv_uiscroll_on_set_(LnvUi *ui, const LnvUiNode_ *n, const LnvUiPropEntry_ *pe, const LnvValue *val)
{
    LnvValue cur;
    if (ui->scroll_write_depth > 0u || val->type != LNV_VALUE_POINT) return;
    lnv_uisb_use_(ui, n->self_handle);
    if (ui->scroll_motions.count == 0u) return;
    (void)lnv_uiprop_eval_(ui, n, pe, &cur);
    /* A two-way binding sends back what the motion has written. */
    if (cur.type == LNV_VALUE_POINT && cur.u.vec2.x == val->u.vec2.x && cur.u.vec2.y == val->u.vec2.y) return;
    lnv_uiscroll_stop_(ui, n->self_handle);
}

bool lnv_uiscroll_needs_frame_(const LnvUi *ui)
{
    return ui->scroll_motions.count > 0u;
}

/* One axis of `m` for `dt` seconds. Returns how far what is shown has to move; *out_over: it is there. */
static double lnv_uiscroll_axis_(LnvUiScrollMotion_ *m, int a, double back, double forward, double dt, double px,
                                 bool *out_over)
{
    double left = lnv_uiscroll_clamp_(m->left[a], back, forward); /* the content may have become shorter */
    double r0 = left - m->ahead[a];                               /* from the exact position to the target */
    double r1 = 0.0, speed = 0.0, move;

    *out_over = true;
    if (m->spring && r0 != 0.0) {
        double b = LNV_UISCROLL_OMEGA_ * r0 - m->speed[a];
        double e = exp(-LNV_UISCROLL_OMEGA_ * dt);
        r1 = (r0 + b * dt) * e;
        speed = (m->speed[a] + LNV_UISCROLL_OMEGA_ * b * dt) * e;
        /* Close enough, or past the target, which happens if it was moved closer than the speed allows. */
        if ((r1 > 0.0) != (r0 > 0.0) || (fabs(r1) < 0.5 * px && fabs(speed) < LNV_UISCROLL_OMEGA_ * px)) {
            r1 = 0.0;
        } else {
            *out_over = false;
        }
    }
    if (*out_over) {
        m->left[a] = 0.0;
        m->ahead[a] = 0.0;
        m->speed[a] = 0.0;
        return left;
    }
    move = left - r1;
    /* Only whole pixels, or the rows would be rounded to them one by one and jitter against each other. */
    move = lnv_uiscroll_clamp_(floor((back + move) / px + 0.5) * px - back, back, forward);
    m->left[a] = left - move;
    m->ahead[a] = m->left[a] - r1;
    m->speed[a] = speed;
    return move;
}

void lnv_uiscroll_step_(LnvUi *ui)
{
    size_t i, kept = 0u;
    size_t count = ui->scroll_motions.count; /* what onScroll handlers start begins with the next frame */
    if (count == 0u) return;
    ui->scroll_in_step = true;
    for (i = 0u; i < count; ++i) {
        LnvUiScrollMotion_ *m = LNV_VEC_AT(&ui->scroll_motions, LnvUiScrollMotion_, i);
        LnvNode node = m->node;
        const LnvUiNode_ *n = lnv_ui_get_node_(ui, node);
        const LnvUiClassHooks_ *hooks = n != NULL ? lnv_uiscroll_hooks_(ui, n) : NULL;
        LnvUiScrollRange_ range;
        double dt, px, move[2];
        float scale;
        bool over[2], arrives;
        int a;
        if (hooks == NULL) {
            m->node.id = 0u;
            continue;
        }
        memset(&range, 0, sizeof(range));
        range.wants_goal = m->has_goal;
        hooks->scroll_range(ui, n, &range);
        if (range.has_goal) {
            m->left[0] = range.goal[0];
            m->left[1] = range.goal[1];
        }
        scale = lnv_ui_effective_content_scale_(ui, node);
        px = scale > 0.0f ? 1.0 / (double)scale : 1.0;
        dt = m->time_ns == INT64_MIN        ? (double)LNV_UISCROLL_HEAD_START_NS_ * 1e-9
             : ui->frame.time_ns > m->time_ns ? (double)(ui->frame.time_ns - m->time_ns) * 1e-9
                                              : 0.0;
        m->time_ns = ui->frame.time_ns;
        for (a = 0; a < 2; ++a) move[a] = lnv_uiscroll_axis_(m, a, range.back[a], range.forward[a], dt, px, &over[a]);
        if (over[0] && over[1]) m->node.id = 0u;
        arrives = range.has_goal && over[0] && over[1];
        if (move[0] != 0.0 || move[1] != 0.0) {
            ui->scroll_mover = node;
            hooks->scroll_by(ui, node, lnv_vec2((float)move[0], (float)move[1])); /* runs handlers: `m` is stale */
            ui->scroll_mover.id = 0u;
        }
        /* Not if a handler has started another motion: that one is not there yet. */
        if (arrives && hooks->scroll_arrived != NULL && lnv_uiscroll_find_(ui, node) == NULL) hooks->scroll_arrived(ui, node);
    }
    ui->scroll_in_step = false;
    for (i = 0u; i < ui->scroll_motions.count; ++i) {
        const LnvUiScrollMotion_ *m = LNV_VEC_AT(&ui->scroll_motions, LnvUiScrollMotion_, i);
        if (m->node.id == 0u) continue;
        if (kept != i) *LNV_VEC_AT(&ui->scroll_motions, LnvUiScrollMotion_, kept) = *m;
        kept++;
    }
    ui->scroll_motions.count = kept;
}

void lnv_uiscroll_init_(LnvUi *ui)
{
    lnv_vec_init(&ui->scroll_motions, ui->alloc, sizeof(LnvUiScrollMotion_), LNV_ALIGNOF(LnvUiScrollMotion_));
}

void lnv_uiscroll_destroy_(LnvUi *ui)
{
    lnv_vec_destroy(&ui->scroll_motions);
}
