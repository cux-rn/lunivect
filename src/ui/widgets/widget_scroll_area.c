/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Lunivect contributors
 *
 * ScrollArea: the base of widgets that an application writes and that scroll what they draw (RFC-0043 §4). The class says how
 * large its content is, and this file fills in for it what the other scrolling widgets fill in themselves: how far it can go,
 * how to move it, and where its bars are. All that moves it is in ui_scroll.c, ui_scrollbar.c, ui_touch.c and ui_drop.c.
 *
 * Positions are doubles in the coordinates of the content. Only the difference to what is at the corner of the view is ever made
 * a float. Everything here begins with lnv_uiarea_: a program without such a widget has nothing of it, which a check of its link
 * map makes sure of.
 */
#include "widget_common.h"
#include "widget_scroll_area.h"

#include <math.h>
#include <string.h>

#define LNV_UIAREA_SNAP_ 0.01          /* pixels: so close to a whole one, or to an end, is there */
/* How fast the content goes after a pointer beside the view, DIP per second. */
#define LNV_UIAREA_FOLLOW_MIN_ 60.0
#define LNV_UIAREA_FOLLOW_MORE_ 24.0   /* for each DIP that it is away */
#define LNV_UIAREA_FOLLOW_MAX_ 2400.0
#define LNV_UIAREA_FOLLOW_FIRST_NS_ (16LL * LNV_NS_PER_MS)
#define LNV_UIAREA_FOLLOW_STEP_NS_ (100LL * LNV_NS_PER_MS)

LnvUiAreaState_ *lnv_uiarea_state_(const LnvUi *ui, const LnvUiNode_ *n)
{
    return n != NULL ? (LnvUiAreaState_ *)lnv_ui_builtin_state_(ui, n, LNV_WIDGET_SCROLL_AREA) : NULL;
}

static double lnv_uiarea_clamp_(double v, double lo, double hi)
{
    return v > hi ? hi : (v < lo ? lo : v);
}

/* The height of the content, and of what the on-screen keyboard covers. */
static double lnv_uiarea_height_(const LnvUi *ui, const LnvUiNode_ *n, const LnvUiAreaState_ *st)
{
    const bool pad = ui->ime_scroll_node.id == n->self_handle.id && ui->ime_scroll_pad_bottom > 0.0f && st->extent[1] > 0.0;
    return pad ? st->extent[1] + (double)ui->ime_scroll_pad_bottom : st->extent[1];
}

LnvRect lnv_uiarea_inner_(const LnvUiAreaState_ *st)
{
    return lnv_uiscroll_inside_(st->view, st->insets);
}

/* lnv_uiscroll_max_, but 0 for content that has room in the area as the class has given it: a widget that is as wide as its content
 * must not scroll by the pixel that the area has lost. */
static double lnv_uiarea_most_(const LnvUiAreaState_ *st, int a, double all, double insets, double view)
{
    const double most = lnv_uiscroll_max_(all, insets, view);
    return most <= st->lost[a] ? 0.0 : most;
}

LnvUiAreaSpan_ lnv_uiarea_span_(const LnvUi *ui, const LnvUiNode_ *n, const LnvUiAreaState_ *st)
{
    const double ins[2] = {(double)st->insets.left + (double)st->insets.right, (double)st->insets.top + (double)st->insets.bottom};
    LnvUiAreaSpan_ s;
    int a;
    for (a = 0; a < 2; ++a) {
        const double all = a == 0 ? st->extent[0] : lnv_uiarea_height_(ui, n, st), view = (double)(a == 0 ? st->view.w : st->view.h);
        const double most = lnv_uiarea_most_(st, a, all, ins[a], view);
        s.min[a] = st->origin[a];
        s.max[a] = st->origin[a] + most;
        s.beyond[a] = 0.0;
        if (st->ends[a] != LNV_ZOOM_ENDS_HARD) ui->zoom->hooks->ends(st, a, all, view - ins[a], &s);
        s.pos[a] = lnv_uiarea_clamp_(st->pos[a], s.min[a], s.max[a]);
    }
    return s;
}

static double lnv_uiarea_scale_(const LnvUi *ui, LnvNode node)
{
    const float scale = lnv_ui_effective_content_scale_(ui, node);
    return scale > 0.0f ? (double)scale : 1.0;
}

/* A step of a pixel is not a whole number of DIP, and far from 0 not even exact: without this the errors would add up. A whole
 * pixel has to be the same number as that of lnv_uiscroll_whole_, or a motion would be taken back in each frame. */
static double lnv_uiarea_settle_(double to, double lo, double hi, double scale)
{
    const double px = 1.0 / scale, whole = floor(to / px + 0.5) * px;
    if (fabs(whole - to) * scale < LNV_UIAREA_SNAP_) to = whole;
    if ((hi - to) * scale < LNV_UIAREA_SNAP_) return hi;
    return (to - lo) * scale < LNV_UIAREA_SNAP_ ? lo : to;
}

/* ==== Rows of one height (RFC-0043 §17.1) ==================================================== */

/* A position among rows from `from` on that were `row` high, now that they begin at `to` and are `now` high: as far down in the same
 * row. */
static double lnv_uiarea_same_row_(double pos, double from, double row, double to, double now, double scale)
{
    return lnv_uiarea_settle_(to + (pos - from) / row * now, -INFINITY, INFINITY, scale);
}

/* Have the rows changed so that the position is another one, for the same row? If only the place of the first one is another, that is
 * so when it has only gone to another pixel: else the class has said that what it shows is at the same place as before. */
static bool lnv_uiarea_rows_moved_(double row, double from, double said, const LnvUiAreaState_ *st)
{
    return row > 0.0 && st->row > 0.0 && (row != st->row || (from != st->origin[1] && said == st->said_y));
}

/* The rows in view, from what is at the corner of it: io_state->y. */
static void lnv_uiarea_rows_(const LnvUiAreaState_ *st, LnvScrollState *io_state)
{
    const double scale = st->scale;
    const double px = floor(st->row * scale + 0.5), high = floor((double)st->view.h * scale + 0.5);
    const double top = floor((io_state->y - st->origin[1]) * scale + 0.5); /* pixels below the first row */
    double first, below, seen;
    uint64_t last, left;
    if (!(st->row > 0.0)) return;
    last = st->rows > 0u ? st->rows - 1u : 0u;
    below = top > 0.0 ? -fmod(top, px) : -top; /* so far below the corner the first row begins. Exact, however far away that is */
    first = top > 0.0 ? floor((top + below) / px + 0.5) : 0.0;
    if (first > (double)last) { /* none is in view: the nearest */
        first = (double)last;
        below = first * px - top;
    }
    io_state->row_height = st->row;
    io_state->row_count = st->rows;
    io_state->first_row = first < (double)last ? (uint64_t)first : last; /* (double)last can be 2^64 */
    io_state->first_row_y = (float)((double)io_state->view.y + below / scale);
    if (!(high > 0.0) || !(below + px > 0.0) || !(below < high) || st->rows == 0u) return;
    seen = fmin(ceil((high - below) / px), 2147483647.0); /* not more than there are numbers for parts */
    left = st->rows - io_state->first_row;
    io_state->rows_in_view = (uint64_t)seen < left ? (uint32_t)seen : (uint32_t)left;
}

/* ==== Following a pointer ==================================================================== */

/* How far the content goes in this frame, in whole pixels, and what is left of that. False: the pointer is inside, or gone, or
 * there is nothing more on that side. */
static bool lnv_uiarea_follow_move_(const LnvUi *ui, const LnvUiNode_ *n, const LnvUiAreaState_ *st, const LnvUiAreaSpan_ *s,
                                    double *out_move, double *out_rest)
{
    const LnvRect in = lnv_uiarea_inner_(st);
    const double scale = lnv_uiarea_scale_(ui, n->self_handle);
    const float at[2] = {st->follow_at.x, st->follow_at.y}, from[2] = {in.x, in.y}, size[2] = {in.w, in.h};
    int64_t dt = st->follow_ns == INT64_MIN ? LNV_UIAREA_FOLLOW_FIRST_NS_ : ui->frame.time_ns - st->follow_ns;
    bool goes = false;
    int a;
    out_move[0] = out_move[1] = out_rest[0] = out_rest[1] = 0.0;
    if (!st->following || !lnv_uiev_has_captured_(ui, n->self_handle, st->follow_id)) return false;
    dt = dt < 0 ? 0 : (dt > LNV_UIAREA_FOLLOW_STEP_NS_ ? LNV_UIAREA_FOLLOW_STEP_NS_ : dt);
    for (a = 0; a < 2; ++a) {
        const double away = at[a] < from[a] ? (double)(at[a] - from[a]) : (double)fmaxf(0.0f, at[a] - (from[a] + size[a]));
        const double room = away < 0.0 ? s->pos[a] - s->min[a] : s->max[a] - s->pos[a];
        double speed, rest, whole, move;
        if (away == 0.0 || room * scale < LNV_UIAREA_SNAP_) continue;
        speed = copysign(fmin(LNV_UIAREA_FOLLOW_MIN_ + LNV_UIAREA_FOLLOW_MORE_ * fabs(away), LNV_UIAREA_FOLLOW_MAX_), away);
        rest = (st->follow_rest[a] * speed > 0.0 ? st->follow_rest[a] : 0.0) + speed * (double)dt * 1e-9;
        whole = trunc(rest * scale) / scale;
        move = copysign(fmin(fabs(whole), room), away);
        /* Beyond 2^53 double precision a pixel step may round back to pos; treat as reached end. */
        if (move != 0.0 && s->pos[a] + move == s->pos[a]) continue;
        out_rest[a] = rest - whole;
        out_move[a] = move;
        goes = true;
    }
    return goes;
}

/* That has been done, or is about to be. `ended`: only see whether there is more to do; what is not done yet is still to come. */
static bool lnv_uiarea_followed_(const LnvUi *ui, const LnvUiNode_ *n, LnvUiAreaState_ *st, bool ended)
{
    const LnvUiAreaSpan_ s = lnv_uiarea_span_(ui, n, st);
    double move[2], rest[2];
    st->following = lnv_uiarea_follow_move_(ui, n, st, &s, move, rest);
    if (!ended) {
        st->follow_rest[0] = rest[0];
        st->follow_rest[1] = rest[1];
        st->follow_ns = ui->frame.time_ns;
    }
    return st->following;
}

/* ==== Moving ================================================================================= */

static LnvScrollState lnv_uiarea_now_(const LnvUi *ui, const LnvUiNode_ *n, const LnvUiAreaState_ *st);

/* Are other rows in view than a screen reader has heard of? From now on it has. */
static bool lnv_uiarea_other_rows_(const LnvUi *ui, const LnvUiNode_ *n, LnvUiAreaState_ *st)
{
    const LnvScrollState now = lnv_uiarea_now_(ui, n, st);
    const bool other = st->told_first != now.first_row || st->told_rows != now.rows_in_view;
    st->told_first = now.first_row;
    st->told_rows = now.rows_in_view;
    return other;
}

/* The content has come to rest, as far as anybody knows. */
static void lnv_uiarea_rests_(LnvUi *ui, LnvNode node)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, node);
    LnvUiAreaState_ *st = lnv_uiarea_state_(ui, n);
    const LnvUiClassEntry_ *cls;
    if (st == NULL) return;
    if (st->following && lnv_uiarea_followed_(ui, n, st, !st->goal_follows) && lnv_uiscroll_follow_(ui, node)) {
        st->goal_follows = true;
        return;
    }
    if (!st->moved || st->held || ui->bar_drag.node.id == node.id) return;
    st->moved = false;
    cls = lnv_uireg_class_by_slot_(ui, n->class_slot);
    (void)lnv_uiarea_other_rows_(ui, n, st);
    if (cls != NULL && (cls->resolved_cb.semantic_virtual_children != NULL || cls->resolved_cb.semantic_row != NULL)) {
        lnv_uisem_notify_structure_(ui, node); /* others are in view now */
    }
}

void lnv_uiarea_place_(LnvUi *ui, LnvNode node, const double *to)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, node);
    LnvUiAreaState_ *st = lnv_uiarea_state_(ui, n);
    const double scale = lnv_uiarea_scale_(ui, node);
    const bool by_motion = ui->scroll_mover.id == node.id; /* that one says when it is over */
    LnvUiAreaSpan_ s;
    int a;
    if (st == NULL) return;
    s = lnv_uiarea_span_(ui, n, st);
    for (a = 0; a < 2; ++a) { /* a zoom would make what is taken away here larger and larger */
        st->pos[a] = st->zooms ? lnv_uiarea_clamp_(to[a], s.min[a], s.max[a]) : lnv_uiarea_settle_(to[a], s.min[a], s.max[a], scale);
    }
    lnv_uiscroll_moved_(ui, node);
    st->goal_follows = st->goal_follows && by_motion; /* or that has been stopped, and begins anew below */
    if (st->pos[0] != s.pos[0] || st->pos[1] != s.pos[1]) {
        LnvScrollEventArgs sa;
        sa.offset = lnv_vec2((float)st->pos[0], (float)st->pos[1]);
        sa.delta = lnv_vec2((float)(st->pos[0] - s.pos[0]), (float)(st->pos[1] - s.pos[1]));
        st->said[0] = st->pos[0];
        st->said[1] = st->pos[1];
        st->moved = true;
        lnv_ui_mark_node_dirty_handle_(ui, node, LNV_UI_DIRTY_ARRANGE | LNV_UI_DIRTY_RENDER);
        (void)lnv_uiev_dispatch_ext_(ui, node, LNV_UI_EVENT_SCROLL, LNV_ROUTING_BUBBLE, &sa);
    }
    if (!by_motion) lnv_uiscroll_rested_(ui, node);
}

static void lnv_uiarea_range_(const LnvUi *ui, const LnvUiNode_ *n, LnvUiScrollRange_ *io_range)
{
    const LnvUiAreaState_ *st = lnv_uiarea_state_(ui, n);
    LnvUiAreaSpan_ s;
    double rest[2];
    int a;
    if (st == NULL || !st->has_content) return;
    s = lnv_uiarea_span_(ui, n, st);
    for (a = 0; a < 2; ++a) {
        io_range->back[a] = s.pos[a] - s.min[a];
        io_range->forward[a] = s.max[a] - s.pos[a];
        io_range->start[a] = s.min[a];
        io_range->goal[a] = st->goal[a] - s.pos[a];
    }
    io_range->slants = st->zooms;
    io_range->has_goal = io_range->wants_goal;
    if (io_range->wants_goal && st->goal_follows) (void)lnv_uiarea_follow_move_(ui, n, st, &s, io_range->goal, rest);
}

static void lnv_uiarea_by_(LnvUi *ui, LnvNode node, const double *delta)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, node);
    LnvUiAreaState_ *st = lnv_uiarea_state_(ui, n);
    LnvUiAreaSpan_ s;
    double to[2];
    if (st == NULL || !st->has_content) return;
    s = lnv_uiarea_span_(ui, n, st);
    to[0] = s.pos[0] + delta[0];
    to[1] = s.pos[1] + delta[1];
    if (st->following && ui->scroll_mover.id == node.id) {
        const bool had_delta = delta[0] != 0.0 || delta[1] != 0.0;
        (void)lnv_uiarea_followed_(ui, n, st, false); /* handlers may scroll, too */
        lnv_uiarea_place_(ui, node, to);
        st = lnv_uiarea_state_(ui, lnv_ui_get_node_(ui, node));
        if (st != NULL && had_delta && st->pos[0] == s.pos[0] && st->pos[1] == s.pos[1]) st->following = false;
        return;
    }
    lnv_uiarea_place_(ui, node, to);
}

/* Where to go along axis `a` to show `len` from `at` on. */
static double lnv_uiarea_target_(const LnvUiAreaState_ *st, const LnvUiAreaSpan_ *s, int a, double at, double len,
                                 LnvListScrollAlign align)
{
    const LnvRect in = lnv_uiarea_inner_(st);
    const double avail = (double)(a == 0 ? in.w : in.h);
    double to = at;
    if (len <= avail) {
        if (align == LNV_LIST_SCROLL_CENTER) to = at - (avail - len) * 0.5;
        else if (align == LNV_LIST_SCROLL_END) to = at - (avail - len);
        else if (align == LNV_LIST_SCROLL_NEAREST) to = lnv_uiscroll_nearest_(s->pos[a], at, at + len, avail);
    }
    return lnv_uiarea_clamp_(to, s->min[a], s->max[a]);
}

/* Runs handlers. An axis whose `at` is NaN stays as it is, also if it moves. */
static void lnv_uiarea_go_(LnvUi *ui, LnvNode node, LnvUiAreaState_ *st, const LnvUiAreaSpan_ *s, const double *at,
                           const double *len, LnvListScrollAlign align, bool animate)
{
    double to[2];
    bool stays = true, other = false;
    int a;
    if (st->held) ui->zoom->hooks->stop(ui, node);
    for (a = 0; a < 2; ++a) {
        to[a] = s->pos[a];
        if (isnan(at[a])) {
            if (!st->goal_follows) st->goal[a] = s->pos[a] + lnv_uiscroll_left_(ui, node, a);
            continue;
        }
        to[a] = lnv_uiarea_target_(st, s, a, at[a], len[a], align);
        if (to[a] != s->pos[a]) stays = false;
        else (void)lnv_uiscroll_halt_(ui, node, a); /* it is in view now: do not glide on until it is not */
        if (!st->goal_follows) st->goal[a] = to[a];
    }
    if (stays) return;
    if (animate && lnv_uiscroll_to_(ui, node, lnv_vec2((float)(to[0] - s->pos[0]), (float)(to[1] - s->pos[1])), true)) {
        for (a = 0; a < 2; ++a) {
            if (st->goal_follows) st->goal[a] = to[a];
        }
        st->goal_follows = false;
        return;
    }
    for (a = 0; a < 2; ++a) {
        if (isnan(at[1 - a]) && lnv_uiscroll_halt_(ui, node, a)) other = true;
    }
    if (other) ui->scroll_mover = node; /* what moves the other axis goes on */
    lnv_uiarea_place_(ui, node, to);
}

/* ==== The other hooks ======================================================================== */

static bool lnv_uiarea_child_area_(const LnvUi *ui, const LnvUiNode_ *n, LnvRect *out_area)
{
    const LnvUiAreaState_ *st = lnv_uiarea_state_(ui, n);
    if (st == NULL || !st->has_content) return false;
    *out_area = st->view;
    return true;
}

static void lnv_uiarea_bars_(const LnvUi *ui, const LnvUiNode_ *n, LnvUiScrollBars_ *out)
{
    const LnvUiAreaState_ *st = lnv_uiarea_state_(ui, n);
    LnvRect in, at;
    if (st == NULL || !st->has_content) return;
    in = lnv_uiarea_inner_(st);
    at = lnv_uiscroll_inside_(st->area, lnv_uiscroll_insets_(ui, n));
    out->area[0] = out->area[1] = at;
    out->shown[0] = st->bars[0];
    out->shown[1] = st->bars[1];
    out->view[0] = (double)in.w;
    out->view[1] = (double)in.h;
    if (st->zooms) {
        const LnvUiAreaSpan_ s = lnv_uiarea_span_(ui, n, st);
        out->beyond[0] = s.beyond[0];
        out->beyond[1] = s.beyond[1];
    }
    if (!st->overlay) { /* leave the corner free */
        if (st->bars[1]) out->area[0].w = fmaxf(0.0f, at.w - LNV_W_SCROLLBAR_THICKNESS);
        if (st->bars[0]) out->area[1].h = fmaxf(0.0f, at.h - LNV_W_SCROLLBAR_THICKNESS);
    }
    out->overlay = st->overlay;
    out->outline = lnv_w_node_radii_(ui, n);
}

double lnv_uiarea_x_(const LnvUi *ui, const LnvUiNode_ *n, const LnvUiAreaState_ *st, const LnvUiAreaSpan_ *s, int a)
{
    const double scale = st->scale;
    const LnvVec2 over = lnv_uiscroll_over_(ui, n->self_handle);
    const double corner = s->pos[a] - (double)(a == 0 ? st->insets.left : st->insets.top);
    return (st->drifts ? corner + st->shift[a] : floor(corner * scale + 0.5) / scale) + (double)(a == 0 ? over.x : over.y);
}

/* lnv_node_scroll_into_view: `rect` is node-local. */
static LnvVec2 lnv_uiarea_show_(LnvUi *ui, LnvNode node, LnvRect rect, bool animate)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, node);
    LnvUiAreaState_ *st = lnv_uiarea_state_(ui, n);
    LnvUiAreaSpan_ s;
    double at[2], len[2], to[2];
    int a;
    if (st == NULL || !st->has_content) return lnv_vec2(0.0f, 0.0f);
    s = lnv_uiarea_span_(ui, n, st);
    at[0] = lnv_uiarea_x_(ui, n, st, &s, 0) + (double)(rect.x - st->view.x);
    at[1] = lnv_uiarea_x_(ui, n, st, &s, 1) + (double)(rect.y - st->view.y);
    len[0] = (double)rect.w;
    len[1] = (double)rect.h;
    for (a = 0; a < 2; ++a) to[a] = lnv_uiarea_target_(st, &s, a, at[a], len[a], LNV_LIST_SCROLL_NEAREST);
    lnv_uiarea_go_(ui, node, st, &s, at, len, LNV_LIST_SCROLL_NEAREST, animate);
    return lnv_vec2((float)(to[0] - s.pos[0]), (float)(to[1] - s.pos[1]));
}

static void lnv_uiarea_info_(const LnvUi *ui, const LnvUiNode_ *n, LnvSemanticInfo *io_info)
{
    const LnvUiAreaState_ *st = lnv_uiarea_state_(ui, n);
    LnvUiAreaSpan_ s;
    LnvRect in;
    int a;
    if (st == NULL || !st->has_content) return;
    s = lnv_uiarea_span_(ui, n, st);
    in = lnv_uiarea_inner_(st);
    for (a = 0; a < 2; ++a) {
        const double room = s.max[a] - s.min[a] - fabs(s.beyond[a]);
        const double all = st->ends[a] == LNV_ZOOM_ENDS_FREE ? room + (double)(a == 0 ? in.w : in.h)
                           : a == 0 ? st->extent[0] : lnv_uiarea_height_(ui, n, st);
        float *percent = a == 0 ? &io_info->scroll_h_percent : &io_info->scroll_v_percent;
        float *seen = a == 0 ? &io_info->scroll_h_view_percent : &io_info->scroll_v_view_percent;
        if (a == 1 && st->row > 0.0 && io_info->row_count == 0u && st->rows <= UINT32_MAX) io_info->row_count = (uint32_t)st->rows;
        if (!(room > 0.0) || st->ends[a] == LNV_ZOOM_ENDS_NONE) continue;
        io_info->base.actions |= LNV_SEM_ACTION_SCROLL;
        if (*percent >= 0.0f) continue; /* the widget has said it */
        *percent = (float)(lnv_uiarea_clamp_((s.pos[a] - s.min[a]) / room, 0.0, 1.0) * 100.0);
        *seen = (float)lnv_uiarea_clamp_((double)(a == 0 ? in.w : in.h) / all * 100.0, 0.0, 100.0);
    }
}

static LnvResult lnv_uiarea_to_percent_(LnvUi *ui, LnvNode node, const LnvValue *arg)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, node);
    LnvUiAreaState_ *st = lnv_uiarea_state_(ui, n);
    const double none[2] = {0.0, 0.0};
    LnvUiAreaSpan_ s;
    double at[2];
    int a;
    if (st == NULL || !st->has_content) return LNV_ERR_UNSUPPORTED;
    if (arg == NULL || arg->type != LNV_VALUE_POINT || !isfinite(arg->u.vec2.x) || !isfinite(arg->u.vec2.y)) {
        return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "semantic SCROLL: expected LNV_VALUE_POINT (h_pct, v_pct)");
    }
    s = lnv_uiarea_span_(ui, n, st);
    for (a = 0; a < 2; ++a) {
        const double percent = (double)(a == 0 ? arg->u.vec2.x : arg->u.vec2.y);
        at[a] = (double)NAN;
        if (percent >= 0.0 && st->ends[a] != LNV_ZOOM_ENDS_NONE) {
            const double room = s.max[a] - s.min[a] - fabs(s.beyond[a]);
            at[a] = s.min[a] + fmax(0.0, -s.beyond[a]) + room * fmin(percent, 100.0) * 0.01;
        }
    }
    lnv_uiarea_go_(ui, node, st, &s, at, none, LNV_LIST_SCROLL_START, false);
    lnv_uisem_notify_value_(ui, lnv_semantic_id_node(node));
    return LNV_OK;
}

/* ==== Rows for a screen reader (RFC-0043 §17.1) ============================================== */

static uint32_t lnv_uiarea_row_parts_(const LnvUi *ui, const LnvUiNode_ *n, uint32_t *out_ids, uint32_t max)
{
    const LnvUiAreaState_ *st = lnv_uiarea_state_(ui, n);
    LnvScrollState now;
    uint32_t i;
    if (st == NULL) return 0u;
    now = lnv_uiarea_now_(ui, n, st);
    for (i = 0u; i < now.rows_in_view && i < max; ++i) out_ids[i] = lnv_scroll_row_id(now.first_row + i);
    return now.rows_in_view;
}

/* The row in view that has this number, and where the content is. */
static bool lnv_uiarea_row_of_(const LnvUi *ui, const LnvUiNode_ *n, uint32_t id, LnvScrollState *out_now, uint64_t *out_row)
{
    const LnvUiAreaState_ *st = lnv_uiarea_state_(ui, n);
    uint32_t i;
    if (st == NULL) return false;
    *out_now = lnv_uiarea_now_(ui, n, st);
    i = (id + 0x7FFFFFFFu - lnv_scroll_row_id(out_now->first_row)) % 0x7FFFFFFFu; /* they come round again */
    *out_row = out_now->first_row + i;
    return i < out_now->rows_in_view;
}

static LnvResult lnv_uiarea_row_info_(const LnvUi *ui, const LnvUiNode_ *n, uint32_t id, LnvSemanticInfo *io_info)
{
    const LnvUiClassEntry_ *cls = lnv_uireg_class_by_slot_(ui, n->class_slot);
    const LnvRect box = lnv_node_window_bounds(ui, n->self_handle);
    LnvWidgetSelf self;
    LnvScrollState now;
    uint64_t row;
    if (!lnv_uiarea_row_of_(ui, n, id, &now, &row)) return LNV_ERR_NOT_FOUND;
    io_info->base.role = LNV_ROLE_LIST_ITEM;
    io_info->base.actions = LNV_SEM_ACTION_SCROLL_INTO_VIEW;
    io_info->bounds_dip = lnv_scroll_row_rect(&now, row);
    io_info->bounds_dip.x += box.x;
    io_info->bounds_dip.y += box.y;
    if (row < UINT32_MAX) io_info->pos_in_set = io_info->row_index = (uint32_t)row + 1u;
    if (now.row_count <= UINT32_MAX) io_info->set_size = (uint32_t)now.row_count;
    lnv_ui_self_(ui, n, cls, LNV_UI_CB_(semantic_row), &self);
    return cls->resolved_cb.semantic_row(&self, row, io_info);
}

/* Runs handlers. */
static LnvResult lnv_uiarea_row_action_(LnvUi *ui, LnvNode node, uint32_t id, uint32_t action, const LnvValue *arg)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, node);
    const LnvUiClassEntry_ *cls;
    LnvUiAreaState_ *st;
    LnvUiAreaSpan_ s;
    LnvScrollState now;
    uint64_t row;
    double at[2], len[2];
    if (n == NULL) return LNV_ERR_STALE_HANDLE;
    if (!lnv_uiarea_row_of_(ui, n, id, &now, &row)) return LNV_ERR_NOT_FOUND;
    cls = lnv_uireg_class_by_slot_(ui, n->class_slot);
    if (cls != NULL && cls->resolved_cb.semantic_row_action != NULL) {
        LnvWidgetSelf self;
        LnvResult r;
        lnv_ui_self_(ui, n, cls, LNV_UI_CB_(semantic_row_action), &self);
        r = cls->resolved_cb.semantic_row_action(&self, row, action, arg);
        if (r != LNV_ERR_UNSUPPORTED) return r;
        n = lnv_ui_get_node_(ui, node);
    }
    st = lnv_uiarea_state_(ui, n);
    if (st == NULL) return LNV_ERR_STALE_HANDLE;
    if (action != LNV_SEM_ACTION_SCROLL_INTO_VIEW) return LNV_ERR_UNSUPPORTED;
    s = lnv_uiarea_span_(ui, n, st);
    at[0] = (double)NAN;
    at[1] = st->origin[1] + (double)row * st->row;
    len[0] = 0.0;
    len[1] = st->row;
    lnv_uiarea_go_(ui, node, st, &s, at, len, LNV_LIST_SCROLL_NEAREST, false);
    return LNV_OK;
}

static uint32_t lnv_uiarea_row_focused_(const LnvUi *ui, LnvNode node, uint32_t part)
{
    const LnvUiNode_ *n;
    const LnvUiClassEntry_ *cls;
    const LnvUiAreaState_ *st;
    LnvWidgetSelf self;
    LnvScrollState now;
    uint64_t row;
    if (part != 0u) { /* the class may leave it to `semantic_info` to say that the part is out of view */
        LnvSemanticInfo info = lnv_semantic_info_init();
        if (lnv_ui_semantic_info(ui, lnv_semantic_id_virtual(node, part), &info) != LNV_ERR_NOT_FOUND) return part;
    }
    n = lnv_ui_get_node_(ui, node);
    if (n == NULL) return 0u;
    cls = lnv_uireg_class_by_slot_(ui, n->class_slot);
    if (cls == NULL || cls->resolved_cb.semantic_focused_row == NULL) return 0u;
    lnv_ui_self_(ui, n, cls, LNV_UI_CB_(semantic_focused_row), &self);
    ui->self_mut->callback_depth += LNV_UI_ASKING_;
    row = cls->resolved_cb.semantic_focused_row(&self);
    ui->self_mut->callback_depth -= LNV_UI_ASKING_;
    lnv_ui_flush_deferred_destroys_(ui->self_mut);
    n = lnv_ui_get_node_(ui, node);
    st = lnv_uiarea_state_(ui, n);
    if (st == NULL) return 0u;
    now = lnv_uiarea_now_(ui, n, st);
    return lnv_scroll_row_in_view(&now, row) ? lnv_scroll_row_id(row) : 0u;
}

/* What is left of the view, such as line numbers, belongs to the row; what is right of it does not: there is the scrollbar. */
static uint32_t lnv_uiarea_row_at_(const LnvUi *ui, const LnvUiNode_ *n, LnvVec2 local)
{
    const LnvUiAreaState_ *st = lnv_uiarea_state_(ui, n);
    LnvScrollState now;
    uint64_t row;
    if (st == NULL) return 0u;
    now = lnv_uiarea_now_(ui, n, st);
    return local.x < now.view.x + now.view.w && lnv_scroll_row_at(&now, local.y, &row) ? lnv_scroll_row_id(row) : 0u;
}

static bool lnv_uiarea_event_(const LnvWidgetSelf *self, LnvUiEvent *event)
{
    LnvUi *ui = self->ui;
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, self->node);
    const LnvUiAreaState_ *st = lnv_uiarea_state_(ui, n);
    LnvUiAreaSpan_ s;
    LnvRect in;
    LnvVec2 wheel;
    bool shift, turn, only_x;
    if (st != NULL && st->zooms && ui->zoom->hooks->area_event(ui, self->node, event)) return event->handled;
    if (st == NULL || !st->has_content || event->type != LNV_UI_EVENT_POINTER_WHEEL || event->input == NULL) return false;
    if (event->target.id != self->node.id && lnv_uiev_try_wheel_scroll_(ui, event->target, self->node, event->input)) {
        event->handled = true; /* a ScrollView in here, which has no `event` */
        return true;
    }
    s = lnv_uiarea_span_(ui, n, st);
    in = lnv_uiarea_inner_(st);
    shift = (event->input->u.pointer.mods & LNV_MOD_SHIFT) != 0u;
    /* On a touchpad the content goes with the fingers, whatever the widget says about the wheel. */
    turn = (st->flags & LNV_SCROLL_WHEEL_SIDEWAYS) != 0u && (event->input->u.pointer.wheel_flags & LNV_WHEEL_PRECISE) == 0u;
    only_x = s.max[0] > s.min[0] && !(s.max[1] > s.min[1]);
    /* The size of the view limits a notch, along the way that the content goes. */
    wheel = lnv_uiev_wheel_delta_(event->input, turn ? lnv_vec2(in.h, in.w) : lnv_vec2(in.w, only_x ? in.w : in.h));
    if (turn && shift) wheel = lnv_vec2(0.0f, wheel.x != 0.0f ? wheel.x : wheel.y);
    else if ((turn || only_x) && wheel.x == 0.0f) wheel = lnv_vec2(wheel.y, 0.0f);
    if (!lnv_uiscroll_add_(ui, self->node, wheel, event->input)) return false; /* it is at the end: what is around it may go on */
    event->handled = true;
    return true;
}

/* ==== What the class says ==================================================================== */

/* Is there more of the content than there is room for? */
static bool lnv_uiarea_spills_(const LnvUiAreaState_ *st, int a, double all, double insets, double view)
{
    return st->ends[a] == LNV_ZOOM_ENDS_FREE || lnv_uiarea_most_(st, a, all, insets, view) > LNV_UIAREA_END_;
}

/* Which bars there are, and what they leave of the area. */
void lnv_uiarea_lay_(const LnvUi *ui, const LnvUiNode_ *n, LnvUiAreaState_ *st, bool again)
{
    LnvRect r = st->area;
    LnvThickness ins = lnv_uiscroll_insets_(ui, n);
    const double across = (double)ins.left + (double)ins.right, down = (double)ins.top + (double)ins.bottom;
    const double height = lnv_uiarea_height_(ui, n, st);
    const bool overlay = lnv_uisb_overlay_(ui, n, true);
    const float space = overlay ? 0.0f : LNV_W_SCROLLBAR_THICKNESS;
    bool x = again && !overlay && st->bars[0], y = again && !overlay && st->bars[1]; /* or it would come and go for ever */
    y = y || lnv_uisb_wanted_(ui, n, lnv_uiarea_spills_(st, 1, height, down, (double)(r.h - (x ? space : 0.0f))));
    x = x || lnv_uisb_wanted_(ui, n, lnv_uiarea_spills_(st, 0, st->extent[0], across, (double)(r.w - (y ? space : 0.0f))));
    /* One bar may need the other. */
    y = y || (x && lnv_uisb_wanted_(ui, n, lnv_uiarea_spills_(st, 1, height, down, (double)(r.h - space))));
    x = x && st->ends[0] != LNV_ZOOM_ENDS_NONE; /* whatever scrollBarVisibility says */
    y = y && st->ends[1] != LNV_ZOOM_ENDS_NONE;
    /* A bar at the edge takes its room from the view. One that is further in has content on both of its sides, and is one more
     * thing that the content has to come out from under. */
    if (y) {
        if (ins.right > 0.0f) ins.right += space;
        else r.w = fmaxf(0.0f, r.w - space);
    }
    if (x) {
        if (ins.bottom > 0.0f) ins.bottom += space;
        else r.h = fmaxf(0.0f, r.h - space);
    }
    st->overlay = overlay;
    st->bars[0] = x;
    st->bars[1] = y;
    st->insets = ins;
    st->view = r;
}

/* (It returns constants, so that a compiler sees that *out_n and *out_st are set after LNV_OK.) */
LnvResult lnv_uiarea_enter_(const LnvUi *ui, LnvNode node, const char *fn, bool in_arrange, LnvUiNode_ **out_n,
                            LnvUiAreaState_ **out_st)
{
    static const LnvNode none = {0u};
    const LnvResult r = lnv_ui_check_not_asking_(ui, fn, in_arrange ? node : none);
    if (r != LNV_OK) return r;
    *out_n = lnv_ui_get_node_(ui, node);
    if (*out_n == NULL) return LNV_ERR_STALE_HANDLE;
    *out_st = lnv_uiarea_state_(ui, *out_n);
    if (*out_st == NULL) {
        (void)lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "%s: the class of the node is not based on ScrollArea", fn);
        return LNV_ERR_INVALID_ARGUMENT;
    }
    return LNV_OK;
}

static bool lnv_uiarea_size_ok_(double v)
{
    return isfinite(v) && v >= 0.0;
}

bool lnv_uiarea_extent_ok_(double from, double size)
{
    return fabs(from) <= LNV_UIAREA_MOST_ && size >= 0.0 && size <= LNV_UIAREA_MOST_; /* false for NaN, too */
}

bool lnv_uiarea_area_ok_(LnvRect area)
{
    return lnv_uiarea_extent_ok_((double)area.x, (double)area.w) &&
           lnv_uiarea_extent_ok_((double)area.y, (double)area.h);
}

/* To the next whole pixel; from the middle of one inwards. A border of 1.5 pixels is drawn with 2, which would be painted over (KI-2178). */
static void lnv_uiarea_to_pixels_(LnvRect *io_area, double scale)
{
    const double half = 0.5 + 1.0 / 64.0;
    const double x = floor((double)io_area->x * scale + half), y = floor((double)io_area->y * scale + half);
    const double right = ceil(((double)io_area->x + (double)io_area->w) * scale - half);
    const double bottom = ceil(((double)io_area->y + (double)io_area->h) * scale - half);
    io_area->x = (float)(x / scale);
    io_area->y = (float)(y / scale);
    io_area->w = (float)(fmax(0.0, right - x) / scale);
    io_area->h = (float)(fmax(0.0, bottom - y) / scale);
}

void lnv_uiarea_take_(LnvUi *ui, LnvNode node, LnvUiNode_ *n, LnvUiAreaState_ *st, const LnvScrollContent *c, double said_y)
{
    static const uint32_t stick[2] = {LNV_SCROLL_STICK_RIGHT, LNV_SCROLL_STICK_BOTTOM};
    const double scale = lnv_uiarea_scale_(ui, node);
    LnvUiAreaSpan_ s;
    double at[2], was[3];
    bool in_layout, again, want_row;
    int a;

    in_layout = ui->in_layout_depth > 0u;
    again = in_layout && st->arrange == ui->layout_arrange;
    if (!again) { /* what is said in the same arrange is about the same change */
        s = lnv_uiarea_span_(ui, n, st);
        for (a = 0; a < 2; ++a) {
            const double left = lnv_uiscroll_left_(ui, node, a), to_go = s.max[a] - s.pos[a];
            const bool goes_there = to_go - left <= LNV_UIAREA_END_; /* also if it is there and does not move */
            st->base[a] = s.pos[a];
            if (!st->laid || (to_go <= LNV_UIAREA_END_ && (left >= 0.0 || goes_there))) st->to_go[a] = 0.0;
            else st->to_go[a] = left > 0.0 && goes_there ? to_go : (double)NAN; /* nor if it has only just begun to go away */
        }
        st->base_row = st->row;
        st->base_from = st->origin[1];
        st->base_said = st->said_y;
        st->arrange = in_layout ? ui->layout_arrange : 0u;
        st->fresh = !st->laid;
        st->laid = st->laid || in_layout;
        if (st->want_row == 2u) st->want_row = 0u;
    }
    was[0] = st->row;
    was[1] = st->origin[1];
    was[2] = st->said_y;
    at[0] = c->at_x;
    at[1] = isnan(c->at_row) ? c->at_y : c->y + c->at_row * c->row_height;
    for (a = 0; a < 2; ++a) {
        if (isnan(at[a])) continue;
        st->base[a] = st->zooms ? at[a] : lnv_uiarea_settle_(at[a], -INFINITY, INFINITY, scale);
        st->to_go[a] = (double)NAN;
        if (st->want_row == 0u) st->want_align[a] = 0u; /* somebody has asked for a row: that is more than what the class begins with */
        (void)lnv_uiscroll_halt_(ui, node, a);
        if (a == 1) {
            st->base_row = c->row_height;
            st->base_from = c->y;
            st->base_said = said_y;
        }
    }
    st->has_content = true;
    st->flags = c->flags;
    st->area = c->area;
    lnv_uiarea_to_pixels_(&st->area, scale);
    st->lost[0] = (double)c->area.w - (double)st->area.w + 1e-4;
    st->lost[1] = (double)c->area.h - (double)st->area.h + 1e-4;
    st->row = c->row_height;
    st->scale = scale;
    st->rows = c->row_count;
    st->origin[0] = c->x;
    st->origin[1] = c->y;
    st->said_y = said_y;
    if (lnv_uiarea_rows_moved_(was[0], was[1], was[2], st)) {
        st->goal[1] = lnv_uiarea_same_row_(st->goal[1], was[1], was[0], c->y, st->row, scale);
    }
    st->extent[0] = c->width;
    st->extent[1] = c->height;
    lnv_uiarea_lay_(ui, n, st, again);

    st->pos[0] = st->base[0];
    st->pos[1] = st->base[1];
    if (lnv_uiarea_rows_moved_(st->base_row, st->base_from, st->base_said, st)) {
        st->pos[1] = lnv_uiarea_same_row_(st->pos[1], st->base_from, st->base_row, st->origin[1], st->row, scale);
    }
    s = lnv_uiarea_span_(ui, n, st);
    want_row = st->want_row != 0u && st->rows > 0u && st->view.h > 0.0f;
    if (want_row && in_layout) st->want_row = 2u;
    for (a = 0; a < 2; ++a) {
        st->pos[a] = s.pos[a];
        if (st->want_align[a] != 0u && (want_row || (st->fresh && (a == 0 || st->want_row == 0u)))) {
            const bool row = want_row && a == 1;
            st->pos[a] = lnv_uiarea_target_(st, &s, a, row ? c->y + fmin(st->want[1], (double)(st->rows - 1u)) * st->row : st->want[a],
                                            row ? st->row : st->want_len[a], (LnvListScrollAlign)(st->want_align[a] - 1u));
        } else if ((st->flags & stick[a]) != 0u && !isnan(st->to_go[a])) {
            /* As far from the end as it was. A motion that goes there has as far to go as before: it would never catch up with an
             * end that goes away from it. */
            st->pos[a] = fmax(s.max[a] - st->to_go[a], s.min[a]);
            if (!st->goal_follows) st->goal[a] = s.max[a];
        }
        if (!isnan(at[a]) && !st->goal_follows) st->goal[a] = st->pos[a];
    }
    if (want_row && !in_layout && st->laid) st->want_row = 0u; /* before the first layout the size can be another one then */
    if (!st->moved && lnv_uiarea_other_rows_(ui, n, st)) { /* or that is told when the content comes to rest */
        const LnvUiClassEntry_ *cls = lnv_uireg_class_by_slot_(ui, n->class_slot);
        if (cls != NULL && cls->resolved_cb.semantic_row != NULL) lnv_uisem_notify_structure_(ui, node);
    }
    if (!in_layout) lnv_ui_mark_node_dirty_(ui, n, LNV_UI_DIRTY_ARRANGE | LNV_UI_DIRTY_RENDER);
}

LnvResult lnv_scroll_area_set_content(LnvUi *ui, LnvNode node, const LnvScrollContent *content, LnvRect *out_view)
{
    LnvScrollContent c = lnv_scroll_content_default();
    LnvUiNode_ *n;
    LnvUiAreaState_ *st;
    LnvResult r;
    double scale, said_y;

    if (out_view != NULL) *out_view = lnv_rect(0.0f, 0.0f, 0.0f, 0.0f);
    LNV_VERIFY_ARG(ui != NULL && content != NULL);
    r = lnv_uiarea_enter_(ui, node, "lnv_scroll_area_set_content", true, &n, &st);
    if (r != LNV_OK) return r;
    if (content->size < LNV_SIZE_THROUGH(LnvScrollContent, height)) {
        return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "lnv_scroll_area_set_content: size is not set; use lnv_scroll_content_default");
    }
    memcpy(&c, content, content->size < sizeof(c) ? content->size : sizeof(c));
    scale = lnv_uiarea_scale_(ui, node);
    said_y = c.y;
    if (c.row_height > 0.0) {
        if (!(c.row_height <= LNV_UIAREA_ROW_MOST_)) {
            return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT,
                                "lnv_scroll_area_set_content: row_height must be finite and at most 1e6 DIP");
        }
        c.row_height = fmax(1.0, floor(c.row_height * scale + 0.5)) / scale;
        if (fabs(c.y) <= LNV_UIAREA_MOST_) c.y = floor(c.y * scale + 0.5) / scale; /* or no row would begin on a whole pixel */
        c.height = (double)c.row_count * c.row_height;
    } else {
        if (c.row_height != 0.0) c.height = (double)NAN; /* it is refused below */
        c.row_count = 0u;
        c.at_row = (double)NAN;
    }
    if (!lnv_uiarea_area_ok_(c.area) || !lnv_uiarea_extent_ok_(c.x, c.width) || !lnv_uiarea_extent_ok_(c.y, c.height)) {
        return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "lnv_scroll_area_set_content: a number is not finite, a size is negative, or "
                            "the content is beyond 1e30");
    }
    if ((c.flags & ~(LNV_SCROLL_STICK_BOTTOM | LNV_SCROLL_STICK_RIGHT | LNV_SCROLL_WHEEL_SIDEWAYS)) != 0u) {
        return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "lnv_scroll_area_set_content: unknown bits in flags, which is 0x%x", (unsigned)c.flags);
    }

    if (st->zooms) ui->zoom->hooks->stop(ui, node);
    st->zooms = st->held = false;
    st->ends[0] = st->ends[1] = LNV_ZOOM_ENDS_HARD;
    lnv_uiarea_take_(ui, node, n, st, &c, said_y);
    if (out_view != NULL) *out_view = st->view;
    return LNV_OK;
}

static LnvScrollState lnv_uiarea_now_(const LnvUi *ui, const LnvUiNode_ *n, const LnvUiAreaState_ *st)
{
    LnvScrollState out = lnv_scroll_state_init();
    if (st->has_content) {
        const LnvUiAreaSpan_ s = lnv_uiarea_span_(ui, n, st);
        out.view = st->view;
        out.x = lnv_uiarea_x_(ui, n, st, &s, 0);
        out.y = lnv_uiarea_x_(ui, n, st, &s, 1);
        out.pos_x = s.pos[0];
        out.pos_y = s.pos[1];
        out.min_x = s.min[0];
        out.min_y = s.min[1];
        out.max_x = s.max[0];
        out.max_y = s.max[1];
        if (st->ends[0] == LNV_ZOOM_ENDS_NONE) out.max_x = -(out.min_x = -INFINITY);
        if (st->ends[1] == LNV_ZOOM_ENDS_NONE) out.max_y = -(out.min_y = -INFINITY);
        lnv_uiarea_rows_(st, &out);
    }
    return out;
}

LnvResult lnv_scroll_area_state(const LnvUi *ui, LnvNode node, LnvScrollState *io_state)
{
    LnvScrollState out;
    const LnvUiNode_ *n;
    const LnvUiAreaState_ *st;
    LnvResult r;
    LNV_VERIFY_ARG(ui != NULL && io_state != NULL);
    r = lnv_ui_enter_(ui, "lnv_scroll_area_state");
    if (r != LNV_OK) return r;
    n = lnv_ui_get_node_(ui, node);
    if (n == NULL) return LNV_ERR_STALE_HANDLE;
    st = lnv_uiarea_state_(ui, n);
    if (st == NULL) return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "lnv_scroll_area_state: the class of the node is not based on ScrollArea");
    if (io_state->size < LNV_SIZE_THROUGH(LnvScrollState, max_y)) {
        return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "lnv_scroll_area_state: size is not set; use lnv_scroll_state_init");
    }
    out = lnv_uiarea_now_(ui, n, st);
    out.size = io_state->size;
    memcpy(io_state, &out, out.size < sizeof(out) ? out.size : sizeof(out));
    return LNV_OK;
}

LnvResult lnv_scroll_area_push_view(const LnvUi *ui, LnvNode node, LnvCanvas *canvas)
{
    const LnvUiNode_ *n;
    const LnvUiAreaState_ *st;
    LnvResult r;
    LNV_VERIFY_ARG(ui != NULL && canvas != NULL);
    r = lnv_ui_enter_(ui, "lnv_scroll_area_push_view");
    if (r != LNV_OK) return r;
    n = lnv_ui_get_node_(ui, node);
    if (n == NULL) return LNV_ERR_STALE_HANDLE;
    st = lnv_uiarea_state_(ui, n);
    if (st == NULL) return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "lnv_scroll_area_push_view: the class of the node is not based on ScrollArea");
    lnv_uidraw_push_view_(ui->self_mut, canvas, n, st->view);
    return LNV_OK;
}

static LnvResult lnv_uiarea_check_(const LnvUi *ui, const char *fn, const double *at, const double *len, LnvListScrollAlign align)
{
    if (align <= LNV_LIST_SCROLL_END && (isnan(at[0]) || lnv_uiarea_size_ok_(len[0])) && (isnan(at[1]) || lnv_uiarea_size_ok_(len[1]))) {
        return LNV_OK;
    }
    return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "%s: a size is negative or not finite, or `align` is none of LNV_LIST_SCROLL_*", fn);
}

static LnvResult lnv_uiarea_ask_(LnvUi *ui, LnvNode node, const char *fn, const double *at, const double *len,
                                 LnvListScrollAlign align, bool animate)
{
    LnvUiNode_ *n;
    LnvUiAreaState_ *st;
    LnvUiAreaSpan_ s;
    LnvResult r;
    int a;
    LNV_VERIFY_ARG(ui != NULL);
    r = lnv_uiarea_enter_(ui, node, fn, false, &n, &st);
    if (r != LNV_OK) return r;
    r = lnv_uiarea_check_(ui, fn, at, len, align);
    if (r != LNV_OK) return r;
    if (!isnan(at[1])) st->want_row = 0u;
    for (a = 0; a < 2; ++a) { /* for the first layout, and until there are rows that lnv_scroll_area_reveal_row waits for */
        if (isnan(at[a])) continue;
        st->want[a] = at[a];
        st->want_len[a] = len[a];
        st->want_align[a] = (uint8_t)(align + 1u);
    }
    if (!st->has_content) return LNV_OK;
    s = lnv_uiarea_span_(ui, n, st);
    lnv_uiarea_go_(ui, node, st, &s, at, len, align, animate);
    return lnv_ui_get_node_(ui, node) != NULL ? LNV_OK : LNV_ERR_STALE_HANDLE;
}

LnvResult lnv_scroll_area_scroll_to(LnvUi *ui, LnvNode node, double x, double y, bool animate)
{
    const double at[2] = {x, y}, none[2] = {0.0, 0.0};
    return lnv_uiarea_ask_(ui, node, "lnv_scroll_area_scroll_to", at, none, LNV_LIST_SCROLL_START, animate);
}

LnvResult lnv_scroll_area_reveal(LnvUi *ui, LnvNode node, double x, double y, double width, double height, LnvListScrollAlign align,
                                 bool animate)
{
    const double at[2] = {x, y}, len[2] = {width, height};
    return lnv_uiarea_ask_(ui, node, "lnv_scroll_area_reveal", at, len, align, animate);
}

LnvResult lnv_scroll_area_reveal_row(LnvUi *ui, LnvNode node, uint64_t row, double x, double width, LnvListScrollAlign align,
                                     bool animate)
{
    static const char fn[] = "lnv_scroll_area_reveal_row";
    double at[2], len[2];
    LnvUiNode_ *n;
    LnvUiAreaState_ *st;
    LnvResult r;
    LNV_VERIFY_ARG(ui != NULL);
    r = lnv_uiarea_enter_(ui, node, fn, false, &n, &st);
    if (r != LNV_OK) return r;
    if (!(st->row > 0.0) && st->extent[1] > 0.0) return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "%s: the content is not rows", fn);
    at[0] = x;
    len[0] = width;
    at[1] = (double)NAN;
    len[1] = st->row;
    if (st->laid && st->rows > 0u) {
        at[1] = st->origin[1] + (double)(row < st->rows ? row : st->rows - 1u) * st->row;
        return lnv_uiarea_ask_(ui, node, fn, at, len, align, animate);
    }
    r = lnv_uiarea_check_(ui, fn, at, len, align);
    if (r != LNV_OK) return r;
    if (!isnan(x)) {
        st->want[0] = x;
        st->want_len[0] = width;
        st->want_align[0] = (uint8_t)(align + 1u);
    } else if (st->laid) {
        st->want_align[0] = 0u; /* that has been done */
    }
    st->want[1] = (double)row;
    st->want_align[1] = (uint8_t)(align + 1u);
    st->want_row = 1u;
    return LNV_OK;
}

LnvResult lnv_scroll_area_follow_pointer(LnvUi *ui, LnvNode node, const LnvUiEvent *event)
{
    LnvUiNode_ *n;
    LnvUiAreaState_ *st;
    LnvUiAreaSpan_ s;
    LnvResult r;
    double move[2], rest[2];
    LNV_VERIFY_ARG(ui != NULL && event != NULL);
    r = lnv_uiarea_enter_(ui, node, "lnv_scroll_area_follow_pointer", false, &n, &st);
    if (r != LNV_OK) return r;
    if (event->input == NULL || event->current.id != node.id || !isfinite(event->position.x) || !isfinite(event->position.y) ||
        (event->type != LNV_UI_EVENT_POINTER_DOWN && event->type != LNV_UI_EVENT_POINTER_MOVE &&
         event->type != LNV_UI_EVENT_POINTER_UP && event->type != LNV_UI_EVENT_POINTER_CANCEL)) {
        return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "lnv_scroll_area_follow_pointer: not a pointer event of this node");
    }
    if (event->type == LNV_UI_EVENT_POINTER_UP || event->type == LNV_UI_EVENT_POINTER_CANCEL) {
        st->following = false;
        return LNV_OK;
    }
    if (!lnv_uiev_has_captured_(ui, node, event->input->u.pointer.pointer_id)) {
        return lnv_ui_fail_(ui, LNV_ERR_PRECONDITION, "lnv_scroll_area_follow_pointer: the node has not captured the pointer");
    }
    if (!st->following) {
        st->follow_ns = INT64_MIN;
        st->follow_rest[0] = st->follow_rest[1] = 0.0;
    }
    st->follow_id = event->input->u.pointer.pointer_id;
    st->follow_at = event->position;
    st->following = true;
    s = lnv_uiarea_span_(ui, n, st);
    if (!st->has_content || !lnv_uiarea_follow_move_(ui, n, st, &s, move, rest)) {
        st->following = false;
        return LNV_OK;
    }
    if (!lnv_uiscroll_follow_(ui, node)) {
        st->following = false;
        return LNV_ERR_OUT_OF_MEMORY;
    }
    st->goal_follows = true;
    return LNV_OK;
}

float lnv_scroll_area_bar_width(const LnvUi *ui, LnvNode node)
{
    const LnvUiNode_ *n;
    if (ui == NULL || lnv_context_check_thread(ui->ctx) != LNV_OK) return 0.0f;
    n = lnv_ui_get_node_(ui, node);
    if (lnv_uiarea_state_(ui, n) == NULL || !lnv_uisb_wanted_(ui, n, true) || lnv_uisb_overlay_(ui, n, true)) return 0.0f;
    return LNV_W_SCROLLBAR_THICKNESS;
}

/* ==== Registration =========================================================================== */

static const LnvUiAreaHooks_ lnv_uiarea_more_ = {
    lnv_uiarea_rests_,     lnv_uiarea_show_,       lnv_uiarea_info_,        lnv_uiarea_to_percent_, lnv_uiarea_row_parts_,
    lnv_uiarea_row_info_,  lnv_uiarea_row_action_, lnv_uiarea_row_focused_, lnv_uiarea_row_at_,
};

static const LnvUiClassHooks_ lnv_uiarea_hooks_ = {
    true, lnv_uiarea_child_area_, NULL, NULL, lnv_uiarea_range_, lnv_uiarea_by_, NULL, lnv_uiarea_bars_, NULL, NULL, NULL, NULL,
    &lnv_uiarea_more_, NULL, NULL, false
};

static void lnv_uiarea_fini_(const LnvWidgetSelf *self)
{
    LnvUiAreaState_ *st = (LnvUiAreaState_ *)self->state;
    if (st->zoom != NULL) self->ui->zoom->hooks->fini(self->ui, st);
}

static const LnvUiCallbacksShort_ lnv_uiarea_cb_ = {(uint32_t)sizeof(LnvUiCallbacksShort_), NULL, lnv_uiarea_fini_, NULL, NULL, NULL,
                                                    lnv_uiarea_event_, NULL, NULL, NULL};

/* How it looks when nobody says anything (RFC-0043 §17.4): like a ListView, and with the focus like a TextField, as most of these
 * widgets have a caret. A property and the token that it takes. */
#define LNV_UIAREA_LOOKS_ 5u
static const char *const lnv_uiarea_look_[LNV_UIAREA_LOOKS_][2] = {
    {"background", "color.surface"},   {"borderBrush", "color.border"},    {"borderThickness", "border.thin"},
    {"cornerRadius", "radius.sm"},     {"borderBrush", "color.focusRing"}, /* the last one: with the focus */
};

LnvResult lnv_ui_register_widget_scroll_area(LnvUi *ui)
{
    LnvStyleSetter setters[LNV_UIAREA_LOOKS_];
    LnvStyleRule rules[2];
    LnvTheme *look = NULL;
    LnvResult r;
    uint32_t i;
    LNV_VERIFY_ARG(ui != NULL);
    r = lnv_ui_enter_(ui, "lnv_ui_register_widget_scroll_area");
    if (r != LNV_OK) return r;
    if (lnv_uireg_class_by_id_(ui, LNV_WIDGET_SCROLL_AREA) != NULL) return LNV_ERR_ALREADY_EXISTS;
    memset(setters, 0, sizeof(setters));
    memset(rules, 0, sizeof(rules));
    for (i = 0u; i < LNV_UIAREA_LOOKS_; ++i) {
        setters[i].property = lnv_uiarea_look_[i][0];
        setters[i].token = lnv_uiarea_look_[i][1];
    }
    rules[0].setters = setters;
    rules[0].setter_count = LNV_UIAREA_LOOKS_ - 1u;
    rules[1].states = LNV_STATE_FOCUSED;
    rules[1].setters = &setters[LNV_UIAREA_LOOKS_ - 1u];
    rules[1].setter_count = 1u;
    r = lnv_theme_create_rules_(ui->ctx, rules, LNV_ARRAY_COUNT(rules), &look);
    if (r != LNV_OK) return r;
    r = lnv_uireg_register_builtin_class_(ui, &lnv_meta_widget_scroll_area_, &lnv_uiarea_cb_, sizeof(LnvUiAreaState_),
                                          LNV_ALIGNOF(LnvUiAreaState_));
    if (r == LNV_OK) {
        LnvUiClassEntry_ *cls = *LNV_VEC_AT(&ui->classes, LnvUiClassEntry_ *, ui->classes.count - 1u);
        cls->hooks = &lnv_uiarea_hooks_;
        cls->default_rules = look;
        ui->default_rules += (uint32_t)LNV_ARRAY_COUNT(rules);
        return LNV_OK;
    }
    lnv_theme_release(look);
    return r;
}
