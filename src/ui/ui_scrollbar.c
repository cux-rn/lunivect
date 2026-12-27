/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Lunivect contributors
 *
 * The scrollbars of all scrolling widgets (RFC-0037 §4). A widget says where its bars are; where the thumb is follows
 * from its scroll range. Drawing, dragging, paging and the fading of overlay bars are the same for all of them.
 */

#include "ui_internal.h"
#include "widgets/widget_common.h"

#include <math.h>
#include <string.h>

#define LNV_UISB_MIN_THUMB_ 24.0f
#define LNV_UISB_EDGE_ 2.0f                    /* between an overlay thumb and the edge of the widget */
#define LNV_UISB_THIN_ 5.0f                    /* an overlay thumb */
#define LNV_UISB_WIDE_ 8.0f                    /* ... with the pointer at it */
#define LNV_UISB_STRIP_ 12.0f                  /* where the pointer is at an overlay bar */
#define LNV_UISB_LINGER_NS_ INT64_C(700000000) /* before an overlay bar fades */
#define LNV_UISB_FADE_IN_S_ 0.1f
#define LNV_UISB_FADE_OUT_S_ 0.25f
#define LNV_UISB_HOLD_NS_ INT64_C(400000000) /* before a held track button pages on */
#define LNV_UISB_REPEAT_NS_ INT64_C(80000000)
#define LNV_UISB_PAGE_ 0.9 /* of the visible part: a little of the last page stays */

/* The overlay bars of one widget while they show, or are about to. */
typedef struct LnvUiBarFade_ {
    LnvNode node;
    int64_t time_ns;  /* shown up to here; INT64_MIN: not yet */
    int64_t until_ns; /* they begin to fade then */
    bool    wanted;   /* used now, whenever that is: the next step knows the time */
    bool    settled;  /* nothing changes before until_ns */
    float   shown;    /* 0 to 1 */
    float   wide[2];  /* 0 to 1 */
} LnvUiBarFade_;

typedef struct LnvUiBar_ {
    LnvRect track, thumb;
    double  pos, max;  /* of the thumb, in DIP of content */
    double  view;
    float   start;     /* of the track, on its axis */
    float   from, len; /* of the thumb */
    float   travel;    /* how far the thumb can go */
} LnvUiBar_;

static const LnvUiClassHooks_ *lnv_uisb_hooks_(const LnvUi *ui, const LnvUiNode_ *n)
{
    const LnvUiClassEntry_ *cls = n != NULL ? lnv_uireg_class_by_slot_(ui, n->class_slot) : NULL;
    return cls != NULL && cls->hooks != NULL && cls->hooks->scroll_bars != NULL ? cls->hooks : NULL;
}

bool lnv_uisb_overlay_(const LnvUi *ui, const LnvUiNode_ *n, bool by_default)
{
    const LnvUiPropEntry_ *p = lnv_uireg_prop_by_id_(ui, LNV_PROP_SCROLL_BAR_STYLE);
    LnvValue v;
    if (p == NULL) return by_default;
    (void)lnv_uiprop_eval_(ui, n, p, &v);
    return v.type != LNV_VALUE_ENUM || v.u.bits == 0u ? by_default : v.u.bits == 2u;
}

bool lnv_uisb_wanted_(const LnvUi *ui, const LnvUiNode_ *n, bool overflows)
{
    const LnvUiPropEntry_ *p = lnv_uireg_prop_by_id_(ui, LNV_PROP_SCROLL_BAR_VISIBILITY);
    LnvValue v;
    if (p == NULL) return overflows;
    (void)lnv_uiprop_eval_(ui, n, p, &v);
    if (v.type != LNV_VALUE_ENUM || v.u.bits == 0u) return overflows;
    return v.u.bits == 1u;
}

static LnvUiBarFade_ *lnv_uisb_find_(const LnvUi *ui, LnvNode node)
{
    size_t i;
    for (i = 0u; i < ui->bar_fades.count; ++i) {
        LnvUiBarFade_ *f = LNV_VEC_AT(&ui->bar_fades, LnvUiBarFade_, i);
        if (f->node.id == node.id) return f;
    }
    return NULL;
}

static void lnv_uisb_get_(const LnvUi *ui, const LnvUiNode_ *n, const LnvUiClassHooks_ *hooks, LnvUiScrollBars_ *out)
{
    const LnvUiPropEntry_ *p = lnv_uireg_prop_by_id_(ui, LNV_PROP_SCROLL_BAR_VISIBILITY);
    LnvValue v;
    memset(out, 0, sizeof(*out));
    hooks->scroll_bars(ui, n, out);
    if (p == NULL) return;
    (void)lnv_uiprop_eval_(ui, n, p, &v);
    if (v.type == LNV_VALUE_ENUM && v.u.bits == 1u) out->always[0] = out->always[1] = true;
}

/* The bar for axis `a`. False: there is none, or no room for it. */
static bool lnv_uisb_place_(const LnvUi *ui, const LnvUiNode_ *n, const LnvUiClassHooks_ *hooks,
                            const LnvUiScrollBars_ *bars, int a, float wide, LnvUiBar_ *out)
{
    LnvUiScrollRange_ range;
    LnvRect area = bars->area[a];
    double total;
    float start, end, side, ratio, thick, edge;

    if (!bars->shown[a] || !(area.w > LNV_W_SCROLLBAR_THICKNESS) || !(area.h > LNV_W_SCROLLBAR_THICKNESS)) return false;
    memset(&range, 0, sizeof(range));
    hooks->scroll_range(ui, n, &range);
    out->max = range.back[a] + range.forward[a] - fabs(bars->beyond[a]);
    out->pos = bars->from_end[a] ? range.forward[a] : fmin(range.back[a], out->max);
    out->view = bars->view[a];
    total = out->max + out->view;

    start = a == 0 ? area.x : area.y;
    end = start + (a == 0 ? area.w : area.h);
    side = a == 0 ? area.y + area.h : area.x + area.w; /* the edge that the bar is at */
    edge = 1.0f;
    thick = LNV_W_SCROLLBAR_THICKNESS - 2.0f;
    if (bars->overlay) {
        start += LNV_UISB_EDGE_;
        end -= LNV_UISB_EDGE_ + (bars->shown[1 - a] ? LNV_UISB_STRIP_ : 0.0f); /* leave the corner free */
        edge = LNV_UISB_EDGE_;
        thick = LNV_UISB_THIN_ + (LNV_UISB_WIDE_ - LNV_UISB_THIN_) * wide;
    }
    if (!(end > start)) return false;
    out->len = total > 0.0 && out->view > 0.0 ? (float)((double)(end - start) * (out->view / total)) : end - start;
    out->len = fminf(fmaxf(out->len, LNV_UISB_MIN_THUMB_), end - start);
    out->start = start;
    out->travel = end - start - out->len;
    ratio = out->max > 0.0 ? (float)(out->pos / out->max) : 0.0f;
    out->from = start + fminf(fmaxf(ratio, 0.0f), 1.0f) * out->travel;
    if (a == 0) {
        out->track = lnv_rect(start, side - LNV_W_SCROLLBAR_THICKNESS, end - start, LNV_W_SCROLLBAR_THICKNESS);
        out->thumb = lnv_rect(out->from, side - edge - thick, out->len, thick);
    } else {
        out->track = lnv_rect(side - LNV_W_SCROLLBAR_THICKNESS, start, LNV_W_SCROLLBAR_THICKNESS, end - start);
        out->thumb = lnv_rect(side - edge - thick, out->from, thick, out->len);
    }
    if (bars->overlay) {
        /* All of the strip at the edge belongs to the bar. */
        if (a == 0) out->track = lnv_rect(start, side - LNV_UISB_STRIP_, end - start, LNV_UISB_STRIP_);
        else out->track = lnv_rect(side - LNV_UISB_STRIP_, start, LNV_UISB_STRIP_, end - start);
    }
    return true;
}

/* How much of the bar for axis `a` can be seen: 0 to 1. */
static float lnv_uisb_opacity_(const LnvUi *ui, const LnvUiNode_ *n, const LnvUiScrollBars_ *bars, int a)
{
    const LnvUiBarFade_ *f;
    if (!bars->overlay || bars->always[a]) return 1.0f;
    f = lnv_uisb_find_(ui, n->self_handle);
    return f != NULL ? f->shown : 0.0f;
}

/* The axis of the bar at `pt` (node-local), or -1. */
static int lnv_uisb_at_(const LnvUi *ui, const LnvUiNode_ *n, const LnvUiClassHooks_ *hooks, LnvVec2 pt)
{
    LnvUiScrollBars_ bars;
    LnvUiBar_ bar;
    int a;
    lnv_uisb_get_(ui, n, hooks, &bars);
    for (a = 1; a >= 0; --a) {
        /* The corner between two bars belongs to the one at the right, or a click there would reach the content. */
        float corner = a == 0 || !bars.shown[0] ? 0.0f : bars.overlay ? LNV_UISB_STRIP_ + LNV_UISB_EDGE_ : LNV_W_SCROLLBAR_THICKNESS;
        if (!(lnv_uisb_opacity_(ui, n, &bars, a) > 0.0f)) continue; /* what cannot be seen does not stand in the way */
        if (lnv_uisb_place_(ui, n, hooks, &bars, a, 1.0f, &bar) && (!bars.overlay || bar.max > 0.0) &&
            pt.x >= bar.track.x && pt.x <= bar.track.x + bar.track.w && pt.y >= bar.track.y &&
            pt.y <= bar.track.y + bar.track.h + corner) {
            return a;
        }
    }
    return -1;
}

bool lnv_uisb_hit_(const LnvUi *ui, const LnvUiNode_ *n, LnvVec2 pt)
{
    const LnvUiClassHooks_ *hooks = lnv_uisb_hooks_(ui, n);
    return hooks != NULL && lnv_uisb_at_(ui, n, hooks, pt) >= 0;
}

bool lnv_uisb_hovers_(const LnvUi *ui, LnvNode node)
{
    return node.id != 0u && ui->bar_hover.id == node.id;
}

void lnv_uisb_use_(LnvUi *ui, LnvNode node)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, node);
    const LnvUiClassHooks_ *hooks = lnv_uisb_hooks_(ui, n);
    LnvUiScrollBars_ bars;
    LnvUiBarFade_ fresh, *f;
    if (hooks == NULL || !n->layout.has_arranged) return;
    f = lnv_uisb_find_(ui, node);
    if (f == NULL) {
        lnv_uisb_get_(ui, n, hooks, &bars);
        if (!bars.overlay || (!bars.shown[0] && !bars.shown[1])) return;
        memset(&fresh, 0, sizeof(fresh));
        fresh.node = node;
        fresh.time_ns = INT64_MIN;
        if (lnv_vec_push(&ui->bar_fades, &fresh) != LNV_OK) return; /* no bar, then */
        f = LNV_VEC_AT(&ui->bar_fades, LnvUiBarFade_, ui->bar_fades.count - 1u);
    }
    if (ui->in_update && ui->has_frame) f->until_ns = lnv_ui_deadline_add_(ui->frame.time_ns, LNV_UISB_LINGER_NS_);
    else f->wanted = true; /* the last frame may have been long ago */
}

/* The pointer brings up the bars of what it is over, and of what that is in. But not where there is one already: the
 * bar of a page would cover that of a list that is as wide, which is the one that a press takes. */
void lnv_uisb_pointer_over_(LnvUi *ui, LnvNode hit)
{
    bool inside[2] = {false, false};
    uint32_t guard = 0u;
    if (ui->bar_hover.id != 0u && ui->bar_hover.id != hit.id) {
        LnvUiBarFade_ *f = lnv_uisb_find_(ui, ui->bar_hover);
        if (f != NULL) f->settled = false;
        ui->bar_hover.id = 0u;
    }
    while (hit.id != 0u && guard++ <= LNV_UI_MAX_DEPTH + 1u) {
        const LnvUiNode_ *n = lnv_ui_get_node_(ui, hit);
        const LnvUiClassHooks_ *hooks = lnv_uisb_hooks_(ui, n);
        if (n == NULL) break;
        if (hooks != NULL && n->layout.has_arranged) {
            LnvUiScrollBars_ bars;
            lnv_uisb_get_(ui, n, hooks, &bars);
            if (!(inside[0] && bars.shown[0]) && !(inside[1] && bars.shown[1])) lnv_uisb_use_(ui, hit);
            inside[0] = inside[0] || bars.shown[0];
            inside[1] = inside[1] || bars.shown[1];
        }
        hit = n->parent;
    }
}

static void lnv_uisb_move_(LnvUi *ui, LnvNode node, const LnvUiClassHooks_ *hooks, const LnvUiScrollBars_ *bars,
                           int a, double thumb_delta)
{
    double d[2] = {0.0, 0.0};
    d[a] = bars->from_end[a] ? -thumb_delta : thumb_delta;
    d[a] -= bars->beyond[a]; /* back to where the thumb is */
    if (thumb_delta != 0.0) hooks->scroll_by(ui, node, d);
}

/* One page towards the pointer, unless the thumb is there or on its way there. */
static void lnv_uisb_page_(LnvUi *ui)
{
    LnvUiBarDrag_ *d = &ui->bar_drag;
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, d->node);
    const LnvUiClassHooks_ *hooks = lnv_uisb_hooks_(ui, n);
    LnvUiScrollBars_ bars;
    LnvUiBar_ bar;
    double left, target, by;
    float from;
    if (hooks == NULL) return;
    lnv_uisb_get_(ui, n, hooks, &bars);
    if (!lnv_uisb_place_(ui, n, hooks, &bars, d->axis, 1.0f, &bar) || !(bar.max > 0.0)) return;
    left = lnv_uiscroll_left_(ui, d->node, d->axis);
    target = fmin(fmax(bar.pos + (bars.from_end[d->axis] ? -left : left), 0.0), bar.max);
    from = bar.from + (float)((target - bar.pos) / bar.max) * bar.travel;
    if (d->page < 0 ? d->point >= from : d->point < from + bar.len) return;
    by = (double)d->page * bar.view * LNV_UISB_PAGE_;
    if (bars.from_end[d->axis]) by = -by;
    (void)lnv_uiscroll_add_(ui, d->node, d->axis == 0 ? lnv_vec2((float)by, 0.0f) : lnv_vec2(0.0f, (float)by), NULL);
}

void lnv_uisb_end_drag_(LnvUi *ui)
{
    LnvNode node = ui->bar_drag.node;
    uint64_t pointer = ui->bar_drag.pointer_id;
    memset(&ui->bar_drag, 0, sizeof(ui->bar_drag));
    lnv_ui_release_pointer(ui, pointer);
    lnv_ui_mark_node_dirty_handle_(ui, node, LNV_UI_DIRTY_RENDER);
    lnv_uisb_use_(ui, node);
    lnv_uiscroll_rested_(ui, node);
}

static void lnv_uisb_press_(LnvUi *ui, const LnvUiNode_ *n, const LnvUiClassHooks_ *hooks, const LnvUiEvent *ev, int a)
{
    LnvUiBarDrag_ *d = &ui->bar_drag;
    LnvNode node = n->self_handle;
    LnvUiScrollBars_ bars;
    LnvUiBar_ bar;
    lnv_uisb_get_(ui, n, hooks, &bars);
    if (!lnv_uisb_place_(ui, n, hooks, &bars, a, 1.0f, &bar)) return;
    if (a == 1 && ev->position.y > bar.track.y + bar.track.h) return; /* the corner between two bars does nothing */
    if (lnv_node_capture_pointer(ui, node, ev->input->u.pointer.pointer_id) != LNV_OK) return;
    memset(d, 0, sizeof(*d));
    d->node = node;
    d->pointer_id = ev->input->u.pointer.pointer_id;
    d->axis = a;
    d->point = a == 0 ? ev->position.x : ev->position.y;
    d->grip = d->point - bar.from;
    d->page_at_ns = INT64_MIN;
    lnv_ui_mark_node_dirty_handle_(ui, node, LNV_UI_DIRTY_RENDER);
    if (d->point >= bar.from && d->point < bar.from + bar.len) {
        lnv_uiscroll_stop_(ui, node); /* the thumb is held where it is */
    } else if ((ev->input->u.pointer.mods & LNV_MOD_SHIFT) != 0u && bar.travel > 0.0f) {
        /* The middle of the thumb to the pointer, and go on from there. */
        float from = fminf(fmaxf(d->point - bar.len * 0.5f, bar.start), bar.start + bar.travel);
        d->grip = d->point - from;
        lnv_uisb_move_(ui, node, hooks, &bars, a, (double)(from - bar.start) / (double)bar.travel * bar.max - bar.pos);
    } else {
        d->page = d->point < bar.from ? -1 : 1;
        lnv_uisb_page_(ui);
    }
}

static void lnv_uisb_drag_to_(LnvUi *ui, const LnvUiNode_ *n, const LnvUiClassHooks_ *hooks, float point)
{
    LnvUiBarDrag_ *d = &ui->bar_drag;
    LnvUiScrollBars_ bars;
    LnvUiBar_ bar;
    double to;
    if (!isfinite(point)) return;
    d->point = point;
    if (d->page != 0) return; /* the next step sees where the pointer is */
    lnv_uisb_get_(ui, n, hooks, &bars);
    if (!lnv_uisb_place_(ui, n, hooks, &bars, d->axis, 1.0f, &bar) || !(bar.travel > 1.0f)) return;
    /* Not from where the content was: that may have grown in the meantime, and the thumb belongs under the pointer, also
     * when it has become shorter than what was above the pointer. */
    to = (double)(point - fminf(d->grip, bar.len) - bar.start) / (double)bar.travel * bar.max;
    lnv_uisb_move_(ui, n->self_handle, hooks, &bars, d->axis, fmin(fmax(to, 0.0), bar.max) - bar.pos);
}

bool lnv_uisb_holds_(const LnvUi *ui, uint64_t pointer_id)
{
    return ui->bar_drag.node.id != 0u && ui->bar_drag.pointer_id == pointer_id;
}

/* A finger does not hover: it leaves nothing behind. */
static void lnv_uisb_hover_(LnvUi *ui, const LnvUiNode_ *n, const LnvUiClassHooks_ *hooks, const LnvUiEvent *ev)
{
    LnvNode node = n->self_handle;
    int a = ev->type != LNV_UI_EVENT_POINTER_CANCEL && ev->input != NULL && ev->input->u.pointer.pointer_type != LNV_POINTER_TOUCH
                ? lnv_uisb_at_(ui, n, hooks, ev->position)
                : -1;
    if ((a >= 0) != lnv_uisb_hovers_(ui, node) || (a >= 0 && a != ui->bar_hover_axis)) {
        LnvUiBarFade_ *f = lnv_uisb_find_(ui, node);
        if (f != NULL) f->settled = false;
        ui->bar_hover.id = a >= 0 ? node.id : 0u;
        ui->bar_hover_axis = a;
    }
}

bool lnv_uisb_event_(LnvUi *ui, const LnvUiNode_ *n, const LnvUiEvent *ev)
{
    const LnvUiClassHooks_ *hooks = lnv_uisb_hooks_(ui, n);
    LnvNode node;
    bool held;
    int a;
    if (hooks == NULL || ev->phase != LNV_PHASE_TARGET) return false;
    node = n->self_handle;
    held = ui->bar_drag.node.id == node.id &&
           (ev->input == NULL || ev->input->u.pointer.pointer_id == ui->bar_drag.pointer_id);
    switch (ev->type) {
        case LNV_UI_EVENT_POINTER_MOVE:
            if (held && ev->input != NULL) {
                lnv_uisb_drag_to_(ui, n, hooks, ui->bar_drag.axis == 0 ? ev->position.x : ev->position.y);
                return true;
            }
            lnv_uisb_hover_(ui, n, hooks, ev);
            return false; /* the widget may want to know as well */
        case LNV_UI_EVENT_POINTER_DOWN:
            a = ev->input != NULL ? lnv_uisb_at_(ui, n, hooks, ev->position) : -1;
            if (a < 0) return false;
            if (ev->input->u.pointer.button == LNV_BUTTON_LEFT && ui->bar_drag.node.id == 0u) {
                lnv_uisb_press_(ui, n, hooks, ev, a);
            }
            return true;
        case LNV_UI_EVENT_POINTER_UP:
        case LNV_UI_EVENT_POINTER_CANCEL:
            if (!held) return false;
            lnv_uisb_hover_(ui, n, hooks, ev); /* the pointer may have left the bar */
            lnv_uisb_end_drag_(ui);
            return true;
        default: return false;
    }
}

static LnvColor8 lnv_uisb_fade_color_(LnvColor8 c, float opacity)
{
    c.a = (uint8_t)((float)c.a * fminf(fmaxf(opacity, 0.0f), 1.0f) + 0.5f);
    return c;
}

/* How round a corner of a track is that is `dx` and `dy` away from a corner of the widget. */
static float lnv_uisb_corner_(float radius, float dx, float dy)
{
    return dx < 1.5f && dy < 1.5f ? fmaxf(0.0f, radius - fmaxf(dx, dy)) : 0.0f;
}

void lnv_uisb_draw_(const LnvUi *ui, const LnvUiNode_ *n, LnvCanvas *canvas)
{
    const LnvUiClassHooks_ *hooks = lnv_uisb_hooks_(ui, n);
    const LnvUiBarFade_ *f;
    LnvUiScrollBars_ bars;
    LnvUiBar_ bar;
    LnvColor8 c_track, c_thumb, c_held;
    int a;
    if (hooks == NULL) return;
    lnv_uisb_get_(ui, n, hooks, &bars);
    if (!bars.shown[0] && !bars.shown[1]) return;
    f = bars.overlay ? lnv_uisb_find_(ui, n->self_handle) : NULL;
    c_track = lnv_w_theme_color_(ui, n, "color.surfaceSubtle", lnv_color8(239u, 242u, 246u, 255u));
    c_track = lnv_w_theme_color_(ui, n, "color.scrollbar.track", c_track);
    c_thumb = lnv_w_theme_color_(ui, n, "color.borderStrong", lnv_color8(148u, 160u, 176u, 255u));
    c_thumb = lnv_w_theme_color_(ui, n, "color.scrollbar.thumb", c_thumb);
    c_held = lnv_w_theme_color_(ui, n, "color.accent", c_thumb);
    for (a = 1; a >= 0; --a) {
        float opacity = lnv_uisb_opacity_(ui, n, &bars, a);
        float wide = f != NULL ? f->wide[a] : 0.0f;
        bool held = ui->bar_drag.node.id == n->self_handle.id && ui->bar_drag.axis == a && ui->bar_drag.page == 0;
        LnvPaint paint;
        if (!(opacity > 0.0f)) continue;
        if (!lnv_uisb_place_(ui, n, hooks, &bars, a, wide, &bar) || (bars.overlay && !(bar.max > 0.0))) continue;
        if (!bars.overlay) {
            LnvCornerRadii r = lnv_corner_radii(0.0f);
            float left = bar.track.x, top = bar.track.y, right, below;
            if (a == 1 && bars.shown[0]) bar.track.h += LNV_W_SCROLLBAR_THICKNESS; /* the corner between the two */
            right = n->layout.bounds.w - (left + bar.track.w);
            below = n->layout.bounds.h - (top + bar.track.h);
            r.top_right = lnv_uisb_corner_(bars.outline.top_right, right, top);
            r.bottom_right = lnv_uisb_corner_(bars.outline.bottom_right, right, below);
            r.bottom_left = lnv_uisb_corner_(bars.outline.bottom_left, left, below);
            paint = lnv_paint_solid(c_track);
            lnv_canvas_fill_rounded_rect(canvas, bar.track, r, &paint);
        } else if (wide > 0.0f) {
            paint = lnv_paint_solid(lnv_uisb_fade_color_(c_track, 0.6f * wide * opacity));
            lnv_canvas_fill_rounded_rect(canvas, bar.track, lnv_corner_radii(LNV_UISB_STRIP_ * 0.5f), &paint);
        }
        paint = lnv_paint_solid(lnv_uisb_fade_color_(held ? c_held : c_thumb, opacity));
        lnv_canvas_fill_rounded_rect(
            canvas, bar.thumb,
            lnv_corner_radii(bars.overlay ? 0.5f * (a == 0 ? bar.thumb.h : bar.thumb.w) : 3.0f), &paint);
    }
}

/* `v` on its way to `to`, which takes `seconds` for all of the way. True: it has changed. */
static bool lnv_uisb_approach_(float *v, float to, float dt, float seconds, bool at_once)
{
    float was = *v, step = dt / seconds;
    if (at_once || fabsf(to - was) <= step) *v = to;
    else *v = to > was ? was + step : was - step;
    return *v != was;
}

static bool lnv_uisb_disabled_(const LnvUi *ui, LnvNode node)
{
    const LnvUiNode_ *n;
    for (n = lnv_ui_get_node_(ui, node); n != NULL; n = lnv_ui_get_node_(ui, n->parent)) {
        if ((n->layout_cache.flags & LNV_UI_HOT_FLAG_ENABLED) == 0u || (n->states & LNV_STATE_DISABLED) != 0u) return true;
    }
    return false;
}

void lnv_uisb_step_(LnvUi *ui)
{
    LnvUiBarDrag_ *d = &ui->bar_drag;
    int64_t now = ui->frame.time_ns;
    bool at_once = ui->anim_driver != NULL && lnv_anim_driver_reduced_motion(ui->anim_driver);
    size_t i, kept = 0u;

    if (!ui->has_frame) return;
    if (d->node.id != 0u) {
        if (!lnv_uiev_has_captured_(ui, d->node, d->pointer_id)) {
            LnvNode node = d->node; /* hidden or taken out of the tree while it was held */
            memset(d, 0, sizeof(*d));
            lnv_ui_mark_node_dirty_handle_(ui, node, LNV_UI_DIRTY_RENDER);
        } else if (lnv_uisb_disabled_(ui, d->node)) {
            lnv_uisb_end_drag_(ui);
        } else if (d->page != 0) {
            if (d->page_at_ns == INT64_MIN) {
                d->page_at_ns = lnv_ui_deadline_add_(now, LNV_UISB_HOLD_NS_);
            } else if (now >= d->page_at_ns) {
                d->page_at_ns = lnv_ui_deadline_add_(now, LNV_UISB_REPEAT_NS_);
                lnv_uisb_page_(ui); /* may run handlers */
            }
        }
    }
    for (i = 0u; i < ui->bar_fades.count; ++i) {
        LnvUiBarFade_ *f = LNV_VEC_AT(&ui->bar_fades, LnvUiBarFade_, i);
        bool held = d->node.id == f->node.id, over = ui->bar_hover.id == f->node.id, changed = false, stay;
        float dt;
        int a;
        if (lnv_ui_get_node_(ui, f->node) == NULL) continue;
        if (f->wanted || held || over) f->until_ns = lnv_ui_deadline_add_(now, LNV_UISB_LINGER_NS_);
        f->wanted = false;
        stay = now < f->until_ns;
        /* After a rest the change begins now, not when the last frame was; clamp backward clock jumps to 0. */
        dt = f->settled || f->time_ns == INT64_MIN
                 ? 0.016f
                 : (now <= f->time_ns ? 0.0f : (float)(((double)now - (double)f->time_ns) * 1e-9));
        f->time_ns = now;
        changed = lnv_uisb_approach_(&f->shown, stay ? 1.0f : 0.0f, dt, stay ? LNV_UISB_FADE_IN_S_ : LNV_UISB_FADE_OUT_S_,
                                     at_once);
        f->settled = f->shown == (stay ? 1.0f : 0.0f);
        for (a = 0; a < 2; ++a) {
            float to = (held && d->axis == a) || (over && !held && ui->bar_hover_axis == a) ? 1.0f : 0.0f;
            if (lnv_uisb_approach_(&f->wide[a], to, dt, LNV_UISB_FADE_IN_S_, at_once)) changed = true;
            if (f->wide[a] != to) f->settled = false;
        }
        if (changed) {
            lnv_ui_mark_node_dirty_handle_(ui, f->node, LNV_UI_DIRTY_RENDER);
            ui->cursor_stale = true; /* a bar that is seen is in the way of what is below it */
        }
        if (!stay && f->settled) continue; /* gone */
        if (kept != i) *LNV_VEC_AT(&ui->bar_fades, LnvUiBarFade_, kept) = *f;
        kept++;
    }
    ui->bar_fades.count = kept;
}

bool lnv_uisb_needs_frame_(const LnvUi *ui, int64_t *io_deadline_ns)
{
    const LnvUiBarDrag_ *d = &ui->bar_drag;
    size_t i;
    if (d->node.id != 0u && d->page != 0) {
        if (d->page_at_ns == INT64_MIN) return true;
        if (d->page_at_ns < *io_deadline_ns) *io_deadline_ns = d->page_at_ns;
    }
    for (i = 0u; i < ui->bar_fades.count; ++i) {
        const LnvUiBarFade_ *f = LNV_VEC_AT(&ui->bar_fades, LnvUiBarFade_, i);
        if (!f->settled) return true;
        if (d->node.id == f->node.id || ui->bar_hover.id == f->node.id) continue; /* stays until that changes */
        if (f->until_ns < *io_deadline_ns) *io_deadline_ns = f->until_ns;
    }
    return false;
}

void lnv_uisb_init_(LnvUi *ui)
{
    lnv_vec_init(&ui->bar_fades, ui->alloc, sizeof(LnvUiBarFade_), LNV_ALIGNOF(LnvUiBarFade_));
}

void lnv_uisb_destroy_(LnvUi *ui)
{
    lnv_vec_destroy(&ui->bar_fades);
}
