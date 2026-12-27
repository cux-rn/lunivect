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
/* What a finger has let go of slows down by itself: speed(t) = speed * exp(-DECAY * t), until it is slower than REST
 * (RFC-0025 §8.3). */
#define LNV_UISCROLL_DECAY_ 3.2       /* 1 / s */
#define LNV_UISCROLL_DECAY_SHORT_ 4.0 /* times that with reduced motion */
#define LNV_UISCROLL_REST_ 12.0       /* DIP per second */
#define LNV_UISCROLL_RUBBER_ 0.55     /* how much of the first DIP beyond the end can be seen */

/* LnvUiScrollMotion_.finger */
#define LNV_UISCROLL_HELD_ 1u /* a finger has the content: `left` is what it has moved since the last step */
#define LNV_UISCROLL_FREE_ 2u /* it has let go: the content glides, or comes back from beyond its end */

typedef struct LnvUiScrollMotion_ {
    LnvNode node;       /* id 0: over; removed at the end of the step */
    int64_t time_ns;    /* followed up to here; INT64_MIN: not yet begun */
    double  left[2];    /* x, y: DIP from what is shown to the target; positive = towards the end */
    double  ahead[2];   /* the exact position minus what is shown, which is on whole pixels */
    double  speed[2];   /* DIP per second */
    bool    spring;     /* false: all the way in the next step */
    bool    has_goal;   /* the target is a row and moves with it: ask the widget in each step */
    uint8_t finger;     /* 0: the wheel or a function */
    double  over[2];    /* how far the content is beyond its end; negative = before its start. scrollOffset does not say so */
    float   drawn[2];   /* the same in whole pixels, which is what the widget shows */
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

LnvInsets lnv_uiscroll_edge_fade_area_(const LnvUi *ui, const LnvUiNode_ *n, LnvRect *out_area, bool *out_has_area)
{
    LnvInsets out = {0.0f, 0.0f, 0.0f, 0.0f};
    const LnvUiClassHooks_ *hooks;
    const LnvUiPropEntry_ *pe;
    LnvValue v;
    LnvUiScrollRange_ range;
    LnvVec2 over;
    double fade, bx, fx, by, fy, lx, rx;
    if (out_has_area != NULL) *out_has_area = false;
    if (n == NULL) return out;
    if (n->first_anim_slot == LNV_UI_ANIM_SLOT_NONE && n->own_prop_count == 0u && n->style_set == NULL) return out;
    hooks = lnv_uiscroll_hooks_(ui, n);
    if (hooks == NULL) return out;
    pe = lnv_uireg_prop_by_id_(ui, LNV_PROP_EDGE_FADE);
    if (pe == NULL || !lnv_uiprop_is_applicable_(ui, n, pe)) return out;
    (void)lnv_uiprop_eval_(ui, n, pe, &v);
    if (v.type != LNV_VALUE_FLOAT || !isfinite(v.u.f) || !(v.u.f > 0.0f)) return out;
    fade = (double)v.u.f;
    memset(&range, 0, sizeof(range));
    hooks->scroll_range(ui, n, &range);
    if (out_has_area != NULL && range.has_fade_area) {
        *out_has_area = true;
        if (out_area != NULL) *out_area = range.fade_area;
    }
    over = lnv_uiscroll_over_(ui, n->self_handle);
    /* Overscrolled side never fades; RTL swaps horizontal start/end to geometric left/right (RFC-0029 §5.4). */
    bx = over.x < 0.0f || !(range.back[0] > 0.0) ? 0.0 : range.back[0];
    fx = over.x > 0.0f || !(range.forward[0] > 0.0) ? 0.0 : range.forward[0];
    by = over.y < 0.0f || !(range.back[1] > 0.0) ? 0.0 : range.back[1];
    fy = over.y > 0.0f || !(range.forward[1] > 0.0) ? 0.0 : range.forward[1];
    lx = range.from_end[0] ? fx : bx;
    rx = range.from_end[0] ? bx : fx;
    out.left = (float)fmin(fade, lx);
    out.right = (float)fmin(fade, rx);
    out.top = (float)fmin(fade, by);
    out.bottom = (float)fmin(fade, fy);
    return out;
}

LnvInsets lnv_uiscroll_edge_fade_(const LnvUi *ui, const LnvUiNode_ *n)
{
    return lnv_uiscroll_edge_fade_area_(ui, n, NULL, NULL);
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

/* What is shown beyond the end from now on. */
static void lnv_uiscroll_show_over_(LnvUi *ui, LnvUiScrollMotion_ *m, float x, float y)
{
    if (x == m->drawn[0] && y == m->drawn[1]) return;
    m->drawn[0] = x;
    m->drawn[1] = y;
    lnv_ui_mark_node_dirty_handle_(ui, m->node, LNV_UI_DIRTY_ARRANGE | LNV_UI_DIRTY_RENDER);
}

/* No longer moved by a finger. */
static void lnv_uiscroll_take_over_(LnvUi *ui, LnvUiScrollMotion_ *m)
{
    int a;
    if (m->finger == 0u) return;
    m->finger = 0u;
    for (a = 0; a < 2; ++a) m->left[a] = m->ahead[a] = m->speed[a] = m->over[a] = 0.0;
    lnv_uiscroll_show_over_(ui, m, 0.0f, 0.0f);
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
    keeps = m != NULL && m->finger == 0u && (spring || !m->spring);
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
        hooks->scroll_by(ui, node, next);
        return true;
    }
    lnv_uiscroll_take_over_(ui, m);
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
    lnv_uiscroll_take_over_(ui, m);
    m->left[0] = (double)delta.x;
    m->left[1] = (double)delta.y;
    m->spring = true;
    m->has_goal = has_goal;
    return true;
}

static void lnv_uiscroll_remove_(LnvUi *ui, LnvUiScrollMotion_ *m)
{
    m->node.id = 0u;
    if (!ui->scroll_in_step) {
        *m = *LNV_VEC_AT(&ui->scroll_motions, LnvUiScrollMotion_, ui->scroll_motions.count - 1u);
        ui->scroll_motions.count--;
    }
}

void lnv_uiscroll_stop_(LnvUi *ui, LnvNode node)
{
    LnvUiScrollMotion_ *m = lnv_uiscroll_find_(ui, node);
    if (m == NULL) return;
    lnv_uiscroll_take_over_(ui, m); /* what is not beyond the end any more does not come back either */
    lnv_uiscroll_remove_(ui, m);
}

bool lnv_uiscroll_halt_(LnvUi *ui, LnvNode node, int a)
{
    LnvUiScrollMotion_ *m = lnv_uiscroll_find_(ui, node);
    if (m == NULL) return false;
    m->left[a] = m->ahead[a] = m->speed[a] = m->over[a] = 0.0;
    lnv_uiscroll_show_over_(ui, m, a == 0 ? 0.0f : m->drawn[0], a == 1 ? 0.0f : m->drawn[1]);
    return m->finger != 0u || m->has_goal || m->left[1 - a] != 0.0 || m->speed[1 - a] != 0.0;
}

bool lnv_uiscroll_follow_(LnvUi *ui, LnvNode node)
{
    LnvUiScrollMotion_ *m = lnv_uiscroll_get_(ui, node);
    int a;
    if (m == NULL) return false;
    lnv_uiscroll_take_over_(ui, m);
    for (a = 0; a < 2; ++a) m->left[a] = m->ahead[a] = m->speed[a] = 0.0;
    m->spring = false;
    m->has_goal = true;
    return true;
}

void lnv_uiscroll_rested_(LnvUi *ui, LnvNode node)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, node);
    const LnvUiClassHooks_ *hooks = n != NULL ? lnv_uiscroll_hooks_(ui, n) : NULL;
    if (hooks != NULL && hooks->area != NULL && lnv_uiscroll_find_(ui, node) == NULL) hooks->area->rests(ui, node);
}

bool lnv_uiscroll_hold_(LnvUi *ui, LnvNode node, LnvVec2 delta)
{
    LnvUiScrollMotion_ *m = lnv_uiscroll_get_(ui, node);
    if (m == NULL) return false;
    if (m->finger == 0u) m->left[0] = m->left[1] = m->ahead[0] = m->ahead[1] = 0.0; /* it stops where it is seen */
    m->finger = LNV_UISCROLL_HELD_;
    m->spring = false;
    m->has_goal = false;
    m->speed[0] = m->speed[1] = 0.0;
    m->left[0] += (double)delta.x;
    m->left[1] += (double)delta.y;
    if (delta.x != 0.0f || delta.y != 0.0f) ui->ime_yield = true;
    return true;
}

void lnv_uiscroll_let_go_(LnvUi *ui, LnvNode node, LnvVec2 speed)
{
    LnvUiScrollMotion_ *m = lnv_uiscroll_find_(ui, node);
    int a;
    if (m == NULL || m->finger == 0u) return; /* the wheel or a function has it by now, and goes on */
    if (speed.x == 0.0f && speed.y == 0.0f && m->left[0] == 0.0 && m->left[1] == 0.0 && m->over[0] == 0.0 && m->over[1] == 0.0) {
        lnv_uiscroll_remove_(ui, m);
        lnv_uiscroll_rested_(ui, node);
        return;
    }
    m->finger = LNV_UISCROLL_FREE_;
    m->time_ns = INT64_MIN;
    m->speed[0] = (double)speed.x;
    m->speed[1] = (double)speed.y;
    for (a = 0; a < 2; ++a) {
        if (!isfinite(m->speed[a])) m->speed[a] = 0.0;
    }
}

bool lnv_uiscroll_glides_(LnvUi *ui, LnvNode node)
{
    const LnvUiScrollMotion_ *m = lnv_uiscroll_find_(ui, node);
    return m != NULL && m->finger == LNV_UISCROLL_FREE_;
}

LnvVec2 lnv_uiscroll_over_(const LnvUi *ui, LnvNode node)
{
    const LnvUiScrollMotion_ *m = ui->scroll_motions.count > 0u ? lnv_uiscroll_find_(ui->self_mut, node) : NULL;
    return m != NULL ? lnv_vec2(m->drawn[0], m->drawn[1]) : lnv_vec2(0.0f, 0.0f);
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
    size_t i;
    for (i = 0u; i < ui->scroll_motions.count; ++i) {
        const LnvUiScrollMotion_ *m = LNV_VEC_AT(&ui->scroll_motions, LnvUiScrollMotion_, i);
        /* A finger that rests asks for nothing. */
        if (m->finger != LNV_UISCROLL_HELD_ || m->left[0] != 0.0 || m->left[1] != 0.0) return true;
    }
    return false;
}

/* The nearest whole pixel to `move`, or the rows would be rounded to them one by one and jitter against each other. As far as
 * the position can hold it: where a * b - c is one step (ARM), `by` has a rest that adding it to a large position does not
 * change, and a motion that waits for that would never end. */
static double lnv_uiscroll_whole_(double move, const LnvUiScrollRange_ *r, int a, double px)
{
    const double at = r->start[a] + r->back[a];
    const double by = floor((at + move) / px + 0.5) * px - at;
    return lnv_uiscroll_clamp_((at + by) - at, r->back[a], r->forward[a]);
}

/* One axis of `m`, which a finger moves or has moved, for `dt` seconds. `room`: of the view, DIP; 0: the content stays inside
 * its range. `first`: `speed` is still that of the finger. Returns how far what is shown has to move; *out_over: it is at rest. */
static double lnv_uiscroll_finger_axis_(LnvUiScrollMotion_ *m, int a, const LnvUiScrollRange_ *range, double dt, double px,
                                        double room, double decay, bool first, bool *out_over)
{
    const double back = range->back[a], forward = range->forward[a];
    double over = m->over[a], v = m->speed[a], pos, move;
    int turn;

    if (!(back + forward > LNV_UISCROLL_EPS_)) room = 0.0; /* it all fits */
    /* What the finger has gone, not what it has pulled out: the further, the harder. When there is more content by now, it
     * begins at what is seen. */
    if (over != 0.0 && room > 0.0 && !((over < 0.0 ? back : forward) > LNV_UISCROLL_EPS_)) {
        double part = fmin(fabs(over) / room, 0.99);
        over = copysign((1.0 / (1.0 - part) - 1.0) * room / LNV_UISCROLL_RUBBER_, over);
    }
    move = over + m->ahead[a] + m->left[a];
    m->left[a] = 0.0;
    pos = lnv_uiscroll_clamp_(move, back, forward);
    over = move - pos;
    if (room > 0.0) over = copysign((1.0 - 1.0 / (fabs(over) * LNV_UISCROLL_RUBBER_ / room + 1.0)) * room, over);
    else over = 0.0;

    if (m->finger == LNV_UISCROLL_FREE_) {
        bool out = over != 0.0; /* `over` can be 0 out there, for a moment */
        if (out && first) v *= LNV_UISCROLL_RUBBER_ * (1.0 - fabs(over) / room) * (1.0 - fabs(over) / room); /* as it was seen */
        for (turn = 0; turn < 4 && dt > 0.0; ++turn) { /* in, out, and in again at the most */
            if (!out) {
                double left = v > 0.0 ? forward - pos : back + pos;
                double fast = fabs(v), t, d;
                if (!(fast > LNV_UISCROLL_REST_)) break;
                t = fmin(dt, log(fast / LNV_UISCROLL_REST_) / decay);
                d = fast / decay * (1.0 - exp(-decay * t));
                if (d < left) {
                    pos += copysign(d, v);
                    v = t < dt ? 0.0 : v * exp(-decay * t);
                    break;
                }
                pos = v > 0.0 ? forward : -back;
                if (!(room > 0.0)) {
                    v = 0.0;
                    break;
                }
                t = left > 0.0 ? fmin(-log(fmax(1.0 - left * decay / fast, 1e-9)) / decay, dt) : 0.0;
                v -= copysign(left * decay, v);
                dt -= t;
                out = true;
            } else {
                double b = v + LNV_UISCROLL_OMEGA_ * over, t = dt, e;
                bool through = b * over < 0.0 && -over / b < dt; /* thrown back into the range */
                if (through) t = -over / b;
                e = exp(-LNV_UISCROLL_OMEGA_ * t);
                v = (v - LNV_UISCROLL_OMEGA_ * b * t) * e;
                over = through ? 0.0 : (over + b * t) * e;
                dt -= t;
                out = !through;
                if (out && fabs(over) < 0.5 * px && fabs(v) < LNV_UISCROLL_OMEGA_ * px) {
                    out = false;
                    over = 0.0;
                    v = 0.0;
                }
            }
        }
        *out_over = !out && !(fabs(v) > LNV_UISCROLL_REST_);
    } else {
        *out_over = false;
    }
    move = pos == forward || pos == -back ? pos : lnv_uiscroll_whole_(pos, range, a, px);
    m->ahead[a] = pos - move;
    m->speed[a] = *out_over ? 0.0 : v;
    m->over[a] = over;
    return move;
}

/* One axis of `m` for `dt` seconds. Returns how far what is shown has to move; *out_over: it is there. */
static double lnv_uiscroll_axis_(LnvUiScrollMotion_ *m, int a, const LnvUiScrollRange_ *range, double dt, double px, bool *out_over)
{
    double left = lnv_uiscroll_clamp_(m->left[a], range->back[a], range->forward[a]); /* the content may have become shorter */
    double r0 = left - m->ahead[a];                               /* from the exact position to the target */
    const double at = range->start[a] + range->back[a];
    double r1 = 0.0, speed = 0.0, move;

    *out_over = true;
    if (m->spring && r0 != 0.0) {
        double b = LNV_UISCROLL_OMEGA_ * r0 - m->speed[a];
        double e = exp(-LNV_UISCROLL_OMEGA_ * dt);
        r1 = (r0 + b * dt) * e;
        speed = (m->speed[a] + LNV_UISCROLL_OMEGA_ * b * dt) * e;
        /* Close enough, or past the target, which happens if it was moved closer than the speed allows, or as close as a large
         * position can be. */
        if ((r1 > 0.0) != (r0 > 0.0) || at + r1 == at || (fabs(r1) < 0.5 * px && fabs(speed) < LNV_UISCROLL_OMEGA_ * px)) {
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
    move = lnv_uiscroll_whole_(left - r1, range, a, px);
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
        bool over[2], arrives, first = m->time_ns == INT64_MIN;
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
        dt = first                          ? (double)LNV_UISCROLL_HEAD_START_NS_ * 1e-9
             : ui->frame.time_ns > m->time_ns ? (double)(ui->frame.time_ns - m->time_ns) * 1e-9
                                              : 0.0;
        m->time_ns = ui->frame.time_ns;
        if (m->finger != 0u) {
            bool calm = !lnv_uiscroll_may_move_(ui);
            double decay = LNV_UISCROLL_DECAY_ * (calm ? LNV_UISCROLL_DECAY_SHORT_ : 1.0);
            for (a = 0; a < 2; ++a) {
                double room = calm ? 0.0 : fmax(0.0, (double)(a == 0 ? n->layout.bounds.w : n->layout.bounds.h));
                move[a] = lnv_uiscroll_finger_axis_(m, a, &range, dt, px, room, decay, first, &over[a]);
            }
            lnv_uiscroll_show_over_(ui, m, (float)(floor(m->over[0] / px + 0.5) * px), (float)(floor(m->over[1] / px + 0.5) * px));
        } else {
            for (a = 0; a < 2; ++a) move[a] = lnv_uiscroll_axis_(m, a, &range, dt, px, &over[a]);
        }
        if (over[0] && over[1]) m->node.id = 0u;
        arrives = range.has_goal && over[0] && over[1];
        if (move[0] != 0.0 || move[1] != 0.0) {
            ui->scroll_mover = node;
            hooks->scroll_by(ui, node, move); /* runs handlers: `m` is stale */
            ui->scroll_mover.id = 0u;
        }
        /* Not if a handler has started another motion: that one is not there yet. */
        if (arrives && hooks->scroll_arrived != NULL && lnv_uiscroll_find_(ui, node) == NULL) hooks->scroll_arrived(ui, node);
        if (over[0] && over[1]) lnv_uiscroll_rested_(ui, node);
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
