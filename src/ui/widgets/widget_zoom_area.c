/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Lunivect contributors
 *
 * A ScrollArea whose content can be zoomed (RFC-0043 §18.1): a graph, a canvas, a timeline, a picture. The rest of a ScrollArea goes
 * on as if the content were as large as it is at the zoom that there is now (widget_scroll_area.c); here is what changes that zoom,
 * and the buttons that move the content.
 *
 * The zoom and the position are doubles and never rounded: only what is drawn goes to whole pixels. So a point that has been under the
 * pointer is there again however often somebody zooms in and out.
 *
 * Everything here begins with lnv_uizoom_, and the rest of the UI knows it only by LnvUi.zoom: a program that does not call
 * lnv_scroll_area_set_zoom_content has nothing of it, which a check of its link map makes sure of.
 */
#include "widget_common.h"
#include "widget_scroll_area.h"

#include <math.h>
#include <string.h>

/* The spring of ui_scroll.c: a response of 0.18 s, without an overshoot. */
#define LNV_UIZOOM_OMEGA_ (6.283185307179586 / 0.18)
#define LNV_UIZOOM_HEAD_START_NS_ (8LL * LNV_NS_PER_MS)
#define LNV_UIZOOM_NEAR_ 0.05           /* pixels: a zoom that is so close to its end is there */
#define LNV_UIZOOM_STEP_ 1.2            /* for a notch of the wheel */
#define LNV_UIZOOM_NOTCH_DIP_ 48.0f     /* so far on a touchpad is a notch */
#define LNV_UIZOOM_ROW_NS_ (150LL * LNV_NS_PER_MS) /* two that are done at once in less than that are one that goes on */
#define LNV_UIZOOM_TILES_ 4.0           /* the origin for drawing stays the same for so many views at least */
#define LNV_UIZOOM_KEEP_ 48.0           /* DIP: with LNV_ZOOM_ENDS_FREE so much of the content stays in view */
#define LNV_UIZOOM_ENDLESS_ 1073741824.0
#define LNV_UIZOOM_KNOWN_FLAGS_ \
    (LNV_SCROLL_STICK_BOTTOM | LNV_SCROLL_STICK_RIGHT | LNV_SCROLL_WHEEL_SIDEWAYS | LNV_ZOOM_X | LNV_ZOOM_Y | LNV_ZOOM_STICK_FIT | \
     LNV_ZOOM_WHEEL | LNV_ZOOM_CTRL_WHEEL | LNV_ZOOM_PINCH | LNV_ZOOM_MIDDLE_DRAG | LNV_ZOOM_SPACE_DRAG | LNV_ZOOM_LEFT_DRAG)

/* LnvUiZoomArea_.wants */
#define LNV_UIZOOM_TO_ 1u
#define LNV_UIZOOM_SHOW_ 2u

/* LnvUiZoomArea_.mode. In all but the first LnvUiAreaState_.drifts is true */
#define LNV_UIZOOM_RESTS_ 0u
#define LNV_UIZOOM_SPRING_ 1u   /* on its way from `from` to `to` */
#define LNV_UIZOOM_FINGERS_ 2u  /* two of them have it */

/* A zoom, and the position at that zoom, DIP; x and y. */
typedef struct LnvUiZoomPlace_ {
    double zoom[2], pos[2];
} LnvUiZoomPlace_;

typedef struct LnvUiZoomArea_ {
    struct LnvUiZoomArea_ *next;
    LnvNode node;
    uint64_t round;            /* the step that has seen it last */
    uint32_t flags;            /* what LnvZoomContent says, x and y */
    float fit_room;
    double fit_zoom;
    LnvRect area;
    double begin[2], size[2], least[2], most[2];
    double zoom[2];
    double said[2];            /* the zoom that the last onScroll was about */
    double want[4];            /* the arguments of a command that waits for a layout, which says what the content is now */
    uint8_t wants;             /* LNV_UIZOOM_TO_, _SHOW_; 0: there is none */
    bool wants_smooth;
    uint32_t wanted_in;        /* the arrange that has done it: another one does not */
    bool given;                /* there has been a lnv_scroll_area_set_zoom_content */
    bool touched;              /* somebody has zoomed before that */
    bool fits;                 /* LNV_ZOOM_STICK_FIT: all of it is in view, and will be */
    bool fits_then;            /* when the motion has come to its end */
    double fit[2];             /* the position that this has led to, or at which `wants` came: with another one somebody has scrolled */
    /* The motion. All of it goes along one straight line, so that a point stays where it is that is at the same place at both ends. */
    uint8_t mode;              /* LNV_UIZOOM_* */
    int64_t time_ns;           /* followed up to here; INT64_MIN: not yet begun */
    int64_t last_ns;           /* when it was last zoomed at once; INT64_MIN: never */
    double left, speed;        /* 1: at `from`, 0: at `to`; and how fast that goes, 1 / s */
    double apart;              /* ln(from / to) of the zoom, on the axis where it is further */
    LnvUiZoomPlace_ from, to;
    double from_shift[2];
    double at[2];              /* the position after the last step: what is different now was scrolled in the meantime */
    LnvVec2 center;            /* between the fingers, node-local, when they were looked at last */
    bool watched;              /* the fingers are in LnvUi.pinch, and not from lnv_ui_dispatch */
} LnvUiZoomArea_;

/* LnvUiZoom_.mode: what the pointer does */
#define LNV_UIZOOM_NOTHING_ 0u
#define LNV_UIZOOM_WAITS_ 1u    /* pressed, and it is a click if it does not move */
#define LNV_UIZOOM_PANS_ 2u
#define LNV_UIZOOM_SPENT_ 3u    /* that is over, but the button is still down: nobody hears of it until it is up */

typedef struct LnvUiZoom_ {
    LnvUiZoomHead_ head;       /* first: LnvUi has a pointer to it */
    LnvUiZoomArea_ *areas;
    uint64_t round;
    LnvNode space;             /* this node had the focus when Space went down, and it has not come up since */
    /* A button that moves the content, or may. */
    uint8_t mode;
    LnvPointerButton button;
    LnvViewportId viewport;
    uint64_t pointer;
    LnvNode node;
    LnvVec2 down;              /* in the window */
    LnvVec2 at;                /* where the pointer is, node-local */
    double grab[2];            /* what it holds, in the units of the content */
    double pos[2];             /* where that was last put */
} LnvUiZoom_;

static LnvUiZoom_ *lnv_uizoom_get_(const LnvUi *ui)
{
    return (LnvUiZoom_ *)(void *)ui->zoom;
}

/* The state of a node whose content can be zoomed now, or NULL. */
static LnvUiAreaState_ *lnv_uizoom_state_(const LnvUi *ui, const LnvUiNode_ *n)
{
    LnvUiAreaState_ *st = lnv_uiarea_state_(ui, n);
    return st != NULL && st->zooms && st->zoom != NULL ? st : NULL;
}

/* ==== Numbers ================================================================================ */

static double lnv_uizoom_clamp_(double v, double lo, double hi)
{
    return v > hi ? hi : (v < lo ? lo : v);
}

static bool lnv_uizoom_differs_(const double *a, const double *b)
{
    return a[0] != b[0] || a[1] != b[1];
}

/* How far `local` is from the corner that positions are about: that of the view, inside of contentInsets. NaN: the middle. */
static LNV_UI_NOINLINE_ void lnv_uizoom_in_view_(const LnvUiAreaState_ *st, LnvVec2 local, double *out)
{
    const LnvRect in = lnv_uiarea_inner_(st);
    out[0] = isnan(local.x) ? (double)in.w * 0.5 : (double)local.x - (double)in.x;
    out[1] = isnan(local.y) ? (double)in.h * 0.5 : (double)local.y - (double)in.y;
}

/* `zoom` times `by`, or less: if both axes are to change by the same, up to where the first of them is at its limit. */
static void lnv_uizoom_times_(const LnvUiZoomArea_ *z, const double *zoom, const double *by, double *out)
{
    double f[2] = {by[0], by[1]};
    int a;
    for (a = 0; a < 2 && by[0] == by[1]; ++a) f[0] = f[1] = lnv_uizoom_clamp_(f[0], z->least[a] / zoom[a], z->most[a] / zoom[a]);
    for (a = 0; a < 2; ++a) out[a] = lnv_uizoom_clamp_(zoom[a] * f[a], z->least[a], z->most[a]);
}

/* The position at the zoom io->zoom that leaves `at` (from lnv_uizoom_in_view_) where it is. */
static LNV_UI_NOINLINE_ void lnv_uizoom_keep_(const LnvUiAreaState_ *st, const double *at, LnvUiZoomPlace_ *io)
{
    int a;
    for (a = 0; a < 2; ++a) io->pos[a] = (st->pos[a] + at[a]) / st->zoom->zoom[a] * io->zoom[a] - at[a];
}

/* The ScrollArea of `out` has the content at `p`. */
static LNV_UI_NOINLINE_ void lnv_uizoom_set_(const LnvUiZoomArea_ *z, const LnvUiZoomPlace_ *p, LnvUiAreaState_ *out)
{
    int a;
    for (a = 0; a < 2; ++a) {
        out->origin[a] = z->begin[a] * p->zoom[a];
        out->extent[a] = z->size[a] * p->zoom[a];
        out->pos[a] = p->pos[a];
    }
}

/* The position `io->pos` at the zoom `io->zoom`, limited to the ends that have to stay out of view. */
static LNV_UI_NOINLINE_ void lnv_uizoom_limit_(const LnvUi *ui, const LnvUiNode_ *n, const LnvUiAreaState_ *st, LnvUiZoomPlace_ *io)
{
    LnvUiAreaState_ then = *st;
    LnvUiAreaSpan_ s;
    lnv_uizoom_set_(st->zoom, io, &then);
    s = lnv_uiarea_span_(ui, n, &then); /* free ends leave it where it is */
    memcpy(io->pos, s.pos, sizeof(io->pos));
}

/* Where `part` (x, y, width, height) is shown as large as there is room for. `io`: where the content is now. */
static LNV_UI_NOINLINE_ void lnv_uizoom_fit_(const LnvUiAreaState_ *st, const double *part, LnvUiZoomPlace_ *io)
{
    const LnvUiZoomArea_ *z = st->zoom;
    const LnvRect in = lnv_uiarea_inner_(st);
    const double view[2] = {(double)in.w, (double)in.h};
    const uint32_t axes = z->flags & (LNV_ZOOM_X | LNV_ZOOM_Y), other[2] = {LNV_ZOOM_Y, LNV_ZOOM_X};
    double by[2] = {1.0, 1.0}, at[2], len[2], f = INFINITY;
    int a;
    for (a = 0; a < 2; ++a) {
        const bool all = isnan(part[a]) || isnan(part[a + 2]);
        const double room = fmax(view[a] - 2.0 * (double)z->fit_room, view[a] * 0.5);
        at[a] = all ? z->begin[a] : part[a];
        len[a] = all ? z->size[a] : part[a + 2];
        if (axes == other[a]) continue; /* this one is not zoomed */
        f = fmin(f, z->fit_zoom / io->zoom[a]);
        if (len[a] > 0.0 && room > 0.0) f = fmin(f, room / (len[a] * io->zoom[a]));
    }
    for (a = 0; a < 2; ++a) {
        if (axes != other[a]) by[a] = f;
    }
    lnv_uizoom_times_(z, io->zoom, by, io->zoom);
    for (a = 0; a < 2; ++a) {
        const double from = at[a] * io->zoom[a], size = len[a] * io->zoom[a];
        if (axes != other[a]) io->pos[a] = from + (size - view[a]) * 0.5;
        else io->pos[a] = lnv_uiscroll_nearest_(io->pos[a], from, from + size, view[a]);
    }
}

/* From `io` on, so that `x`, `y` is in the middle, with this zoom; what is NaN stays. */
static LNV_UI_NOINLINE_ void lnv_uizoom_center_(const LnvUiAreaState_ *st, const double *to, LnvUiZoomPlace_ *io)
{
    double half[2];
    int a;
    lnv_uizoom_in_view_(st, lnv_vec2(NAN, NAN), half);
    for (a = 0; a < 2; ++a) {
        if (!isnan(to[a + 2])) io->zoom[a] = lnv_uizoom_clamp_(to[a + 2], st->zoom->least[a], st->zoom->most[a]);
        io->pos[a] = to[a] * io->zoom[a] - half[a];
    }
}

/* Where a command leads to, `kind` LNV_UIZOOM_TO_ or _SHOW_. How much room there is depends on the bars, and these on how large the
 * content is: so once more with those that there are at that zoom. */
static LNV_UI_NOINLINE_ void lnv_uizoom_goal_(const LnvUi *ui, const LnvUiNode_ *n, const LnvUiAreaState_ *st, uint8_t kind, const double *what,
                                                  LnvUiZoomPlace_ *io)
{
    const LnvUiZoomPlace_ from = *io;
    LnvUiAreaState_ then = *st;
    double half[2], to[4];
    int a, i;
    memcpy(to, what, sizeof(to));
    lnv_uizoom_in_view_(st, lnv_vec2(NAN, NAN), half);
    for (a = 0; a < 2 && kind == LNV_UIZOOM_TO_; ++a) {
        if (isnan(to[a])) to[a] = (from.pos[a] + half[a]) / from.zoom[a]; /* what is in the middle now, beside the bars of now */
    }
    memcpy(io->zoom, st->zoom->least, sizeof(io->zoom)); /* first as if there were no bars: then what is worked out with those that come fits */
    lnv_uizoom_set_(st->zoom, io, &then);
    lnv_uiarea_lay_(ui, n, &then, false);
    for (i = 0; i < 2; ++i) {
        *io = from;
        if (kind == LNV_UIZOOM_TO_) lnv_uizoom_center_(&then, to, io);
        else lnv_uizoom_fit_(&then, to, io);
        lnv_uizoom_set_(st->zoom, io, &then);
        lnv_uiarea_lay_(ui, n, &then, false);
    }
}

static LnvUiZoomPlace_ lnv_uizoom_now_(const LnvUiAreaState_ *st)
{
    LnvUiZoomPlace_ p;
    memcpy(p.zoom, st->zoom->zoom, sizeof(p.zoom));
    memcpy(p.pos, st->pos, sizeof(p.pos));
    return p;
}

/* ==== Changing it ============================================================================ */

/* How far from its position the content is drawn: now, or when it rests at `pos`, on whole pixels. */
static LNV_UI_NOINLINE_ void lnv_uizoom_shift_(const LnvUiAreaState_ *st, const double *pos, double *out)
{
    const double inset[2] = {(double)st->insets.left, (double)st->insets.top};
    int a;
    for (a = 0; a < 2; ++a) out[a] = floor((pos[a] - inset[a]) * st->scale + 0.5) / st->scale - (pos[a] - inset[a]);
    if (st->drifts && pos == st->pos) memcpy(out, st->shift, sizeof(st->shift));
}

static void lnv_uizoom_mode_(LnvUiAreaState_ *st, uint8_t mode)
{
    st->zoom->mode = mode;
    st->drifts = mode != LNV_UIZOOM_RESTS_;
    st->held = st->held || st->drifts;
}

/* Runs handlers. False: the node is gone. */
static LNV_UI_NOINLINE_ bool lnv_uizoom_tell_(LnvUi *ui, LnvNode node)
{
    LnvUiAreaState_ *st = lnv_uizoom_state_(ui, lnv_ui_get_node_(ui, node));
    LnvUiZoomArea_ *z;
    LnvScrollEventArgs sa;
    if (st == NULL) return false;
    z = st->zoom;
    if (!lnv_uizoom_differs_(st->said, st->pos) && !lnv_uizoom_differs_(z->said, z->zoom)) return true;
    sa.offset = lnv_vec2((float)st->pos[0], (float)st->pos[1]);
    sa.delta = lnv_vec2((float)(st->pos[0] - st->said[0]), (float)(st->pos[1] - st->said[1]));
    memcpy(st->said, st->pos, sizeof(st->said));
    memcpy(z->said, z->zoom, sizeof(z->said));
    (void)lnv_uiev_dispatch_ext_(ui, node, LNV_UI_EVENT_SCROLL, LNV_ROUTING_BUBBLE, &sa);
    return lnv_uizoom_state_(ui, lnv_ui_get_node_(ui, node)) != NULL;
}

/* The button holds what is under it now. */
static LNV_UI_NOINLINE_ void lnv_uizoom_grab_(const LnvUi *ui, const LnvUiAreaState_ *st)
{
    LnvUiZoom_ *m = lnv_uizoom_get_(ui);
    double at[2];
    int a;
    lnv_uizoom_in_view_(st, m->at, at);
    for (a = 0; a < 2; ++a) {
        m->grab[a] = (st->pos[a] + at[a]) / st->zoom->zoom[a];
        m->pos[a] = st->pos[a];
    }
}

/* The content is there from now on. */
static LNV_UI_NOINLINE_ void lnv_uizoom_put_(LnvUi *ui, const LnvUiNode_ *n, LnvUiAreaState_ *st, LnvUiZoomPlace_ to)
{
    LnvUiZoomArea_ *z = st->zoom;
    const LnvUiZoom_ *m = lnv_uizoom_get_(ui);
    lnv_uizoom_limit_(ui, n, st, &to);
    lnv_uizoom_set_(z, &to, st);
    memcpy(z->zoom, to.zoom, sizeof(z->zoom));
    memcpy(z->at, to.pos, sizeof(z->at));
    if (m->mode == LNV_UIZOOM_PANS_ && m->node.id == n->self_handle.id) lnv_uizoom_grab_(ui, st);
    st->moved = true;
    lnv_uisb_use_(ui, n->self_handle);
    lnv_ui_mark_node_dirty_handle_(ui, n->self_handle, LNV_UI_DIRTY_ARRANGE | LNV_UI_DIRTY_RENDER);
}

/* What moves the content is over, and may have been the last that did. Runs an observer of the semantics later, but no handlers. */
static LNV_UI_NOINLINE_ void lnv_uizoom_rests_(LnvUi *ui, LnvNode node)
{
    const LnvUiZoom_ *m = lnv_uizoom_get_(ui);
    LnvUiAreaState_ *st = lnv_uizoom_state_(ui, lnv_ui_get_node_(ui, node));
    lnv_ui_mark_node_dirty_handle_(ui, node, LNV_UI_DIRTY_ARRANGE | LNV_UI_DIRTY_RENDER);
    if (st == NULL) return;
    st->held = st->drifts || (m->mode == LNV_UIZOOM_PANS_ && m->node.id == node.id);
    if (!st->held) lnv_uiscroll_rested_(ui, node);
}

/* It stays where it is now: in the next frame on whole pixels again. */
static void lnv_uizoom_stop_(LnvUi *ui, LnvNode node)
{
    LnvUiAreaState_ *st = lnv_uizoom_state_(ui, lnv_ui_get_node_(ui, node));
    if (st == NULL || !st->drifts) return;
    lnv_uizoom_mode_(st, LNV_UIZOOM_RESTS_);
    lnv_uizoom_rests_(ui, node);
}

/* What scrolls the content by itself stops. What a finger has pulled over an end comes back, though. */
static LNV_UI_NOINLINE_ void lnv_uizoom_stop_scrolling_(LnvUi *ui, LnvNode node)
{
    lnv_uiscroll_let_go_(ui, node, lnv_vec2(0.0f, 0.0f));
    if (!lnv_uiscroll_glides_(ui, node)) lnv_uiscroll_stop_(ui, node);
}

/* A motion begins at where the content is, drawn with `shift`. */
static LNV_UI_NOINLINE_ void lnv_uizoom_spring_(LnvUiAreaState_ *st, const LnvUiZoomPlace_ *to, const double *shift)
{
    LnvUiZoomArea_ *z = st->zoom;
    const double was = z->mode == LNV_UIZOOM_SPRING_ ? z->apart * z->speed : 0.0; /* how fast the zoom went, ln / s */
    int a;
    if (z->mode != LNV_UIZOOM_SPRING_) z->time_ns = INT64_MIN;
    memcpy(z->from_shift, shift, sizeof(z->from_shift));
    memcpy(st->shift, shift, sizeof(st->shift));
    z->from = lnv_uizoom_now_(st);
    z->to = *to;
    z->apart = 0.0;
    for (a = 0; a < 2; ++a) {
        const double apart = log(z->from.zoom[a] / z->to.zoom[a]);
        if (fabs(apart) > fabs(z->apart)) z->apart = apart;
    }
    z->left = 1.0;
    z->speed = z->apart != 0.0 ? lnv_uizoom_clamp_(was / z->apart, 0.0, LNV_UIZOOM_OMEGA_) : 0.0; /* the other way it begins anew */
    lnv_uizoom_mode_(st, LNV_UIZOOM_SPRING_);
}

/* The fingers have gone: what is between the pixels goes to its place. */
static LNV_UI_NOINLINE_ void lnv_uizoom_let_fingers_go_(LnvUiAreaState_ *st)
{
    const LnvUiZoomPlace_ p = lnv_uizoom_now_(st);
    double shift[2];
    lnv_uizoom_shift_(st, st->pos, shift);
    lnv_uizoom_spring_(st, &p, shift);
}

/* Do two fingers zoom something in `node`, as ui_touch.c sees it? */
static LNV_UI_NOINLINE_ bool lnv_uizoom_has_fingers_(const LnvUi *ui, LnvNode node)
{
    int i;
    for (i = 0; i < 2; ++i) {
        if (ui->pinch[i].begun[0] && ui->pinch[i].target.id != 0u && lnv_uiev_is_ancestor_ext_(ui, node, ui->pinch[i].target)) return true;
    }
    return false;
}

static bool lnv_uizoom_is_smooth_(const LnvUi *ui, const LnvUiNode_ *n)
{
    const LnvUiPropEntry_ *pe = lnv_uireg_prop_by_id_(ui, LNV_PROP_SMOOTH_SCROLL);
    LnvValue v;
    if (!ui->has_frame || pe == NULL || (ui->anim_driver != NULL && lnv_anim_driver_reduced_motion(ui->anim_driver))) return false;
    (void)lnv_uiprop_eval_(ui, n, pe, &v);
    return v.type == LNV_VALUE_BOOL && v.u.b;
}

/* Go there. Runs handlers: the node may be gone afterwards. */
static LNV_UI_NOINLINE_ void lnv_uizoom_go_(LnvUi *ui, LnvNode node, LnvUiAreaState_ *st, LnvUiZoomPlace_ to, bool animate)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, node);
    LnvUiZoomArea_ *z = st->zoom;
    const int64_t now = ui->frame.time_ns, was = z->last_ns;
    double shift[2];
    lnv_uizoom_stop_scrolling_(ui, node);
    lnv_uizoom_shift_(st, st->pos, shift);
    if (animate && lnv_uizoom_is_smooth_(ui, n)) {
        lnv_uizoom_limit_(ui, n, st, &to);
        lnv_uizoom_spring_(st, &to, shift);
        return;
    }
    lnv_uizoom_mode_(st, LNV_UIZOOM_RESTS_);
    lnv_uizoom_put_(ui, n, st, to);
    /* Somebody zooms with a slider or a touchpad, a little in each frame: whole pixels would make the content tremble. So what is
     * between the pixels goes to its place smoothly, after the last one. */
    if (ui->has_frame && was != INT64_MIN && now > was && now - was < LNV_UIZOOM_ROW_NS_) {
        to = lnv_uizoom_now_(st);
        lnv_uizoom_spring_(st, &to, shift);
    }
    z->last_ns = now;
    if (lnv_uizoom_tell_(ui, node)) lnv_uizoom_rests_(ui, node);
}

/* Along axis `a`, how far the content can go that has not the ends of a text. */
static void lnv_uizoom_ends_(const LnvUiAreaState_ *st, int a, double all, double view, LnvUiAreaSpan_ *io)
{
    const double room = fmax(0.0, view);
    if (st->ends[a] == LNV_ZOOM_ENDS_CENTER) {
        if (io->max[a] == io->min[a]) io->min[a] = io->max[a] = st->origin[a] - fmax(0.0, room - all) * 0.5;
        return;
    }
    if (st->ends[a] == LNV_ZOOM_ENDS_FREE) {
        const double keep = fmin(fmin(all, room), LNV_UIZOOM_KEEP_);
        io->min[a] = st->origin[a] - room + keep;
        io->max[a] = st->origin[a] + all - keep;
    } else { /* as far as anybody scrolls in one go; a sum with it is still exact */
        io->min[a] = st->pos[a] - LNV_UIZOOM_ENDLESS_;
        io->max[a] = st->pos[a] + LNV_UIZOOM_ENDLESS_;
    }
    io->beyond[a] = st->pos[a] - lnv_uizoom_clamp_(st->pos[a], io->min[a], io->max[a]);
    if (io->beyond[a] < 0.0) io->min[a] = st->pos[a];
    if (io->beyond[a] > 0.0) io->max[a] = st->pos[a];
}

/* Where a zoom goes that is under way, or where the content is. */
static const double *lnv_uizoom_target_(const LnvUiZoomArea_ *z)
{
    return z->mode == LNV_UIZOOM_SPRING_ ? z->to.zoom : z->zoom;
}

/* Zoom around `at` (node-local). Runs handlers. */
static void lnv_uizoom_by_(LnvUi *ui, LnvNode node, LnvUiAreaState_ *st, LnvVec2 at, const double *by, bool animate)
{
    LnvUiZoomArea_ *z = st->zoom;
    const double *target = lnv_uizoom_target_(z);
    LnvUiZoomPlace_ to;
    double in[2];
    lnv_uizoom_times_(z, target, by, to.zoom);
    if (!lnv_uizoom_differs_(to.zoom, target)) return; /* at its limit */
    lnv_uizoom_in_view_(st, at, in);
    lnv_uizoom_keep_(st, in, &to);
    z->fits = z->fits_then = false;
    z->wants = 0u;
    lnv_uizoom_go_(ui, node, st, to, animate);
}

/* ==== The motion ============================================================================= */

/* Runs handlers. */
static void lnv_uizoom_move_(LnvUi *ui, LnvNode node, LnvUiAreaState_ *st)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, node);
    LnvUiZoomArea_ *z = st->zoom;
    const double dt = z->time_ns == INT64_MIN ? (double)LNV_UIZOOM_HEAD_START_NS_ * 1e-9
                      : ui->frame.time_ns > z->time_ns ? (double)(ui->frame.time_ns - z->time_ns) * 1e-9 : 0.0;
    const double b = LNV_UIZOOM_OMEGA_ * z->left - z->speed, e = exp(-LNV_UIZOOM_OMEGA_ * dt);
    const double left = (z->left + b * dt) * e;
    const LnvRect in = lnv_uiarea_inner_(st);
    LnvUiZoomPlace_ p, end;
    double part, last[2], away = 0.0;
    int a;
    z->time_ns = ui->frame.time_ns;
    z->speed = (z->speed + LNV_UIZOOM_OMEGA_ * b * dt) * e;
    z->left = left > 0.0 ? left : 0.0; /* faster than the spring wants it */
    /* The zoom grows by the same factor in the same time, and the position goes along the line. */
    part = fabs(z->apart) > 1e-6 ? expm1(z->apart * z->left) / expm1(z->apart) : z->left;
    for (a = 0; a < 2; ++a) {
        const double by = st->pos[a] - z->at[a]; /* scrolled since the last step */
        z->from.pos[a] += by;
        z->to.pos[a] += by;
    }
    end = z->to;
    lnv_uizoom_limit_(ui, n, st, &end);
    lnv_uizoom_shift_(st, end.pos, last);
    for (a = 0; a < 2; ++a) {
        p.zoom[a] = lnv_uizoom_clamp_(z->to.zoom[a] + (z->from.zoom[a] - z->to.zoom[a]) * part, /* the sum can be 0 from 1e-9 to 1e9 */
                                      fmin(z->from.zoom[a], z->to.zoom[a]), fmax(z->from.zoom[a], z->to.zoom[a]));
        p.pos[a] = z->to.pos[a] + (z->from.pos[a] - z->to.pos[a]) * part;
        away = fmax(away, fabs(p.pos[a] - z->to.pos[a]) + fabs(p.zoom[a] / z->to.zoom[a] - 1.0) * (double)(a == 0 ? in.w : in.h));
        away = fmax(away, fabs(z->from_shift[a] - last[a]) * z->left);
    }
    if (away * st->scale < LNV_UIZOOM_NEAR_) {
        p = z->to;
        lnv_uizoom_mode_(st, LNV_UIZOOM_RESTS_);
    }
    lnv_uizoom_put_(ui, n, st, p);
    if (st->drifts) {
        for (a = 0; a < 2; ++a) st->shift[a] = last[a] + (z->from_shift[a] - last[a]) * z->left; /* so that nothing jumps at the end */
    } else if (z->fits_then) {
        z->fits = true;
        z->fits_then = false;
        memcpy(z->fit, st->pos, sizeof(z->fit));
    }
    if (lnv_uizoom_tell_(ui, node)) lnv_uizoom_rests_(ui, node);
}

static void lnv_uizoom_step_(LnvUi *ui)
{
    LnvUiZoom_ *m = lnv_uizoom_get_(ui);
    LnvUiZoomArea_ *z = m->areas;
    m->round++;
    while (z != NULL) {
        LnvUiAreaState_ *st;
        LnvNode node;
        if (z->round == m->round) {
            z = z->next;
            continue;
        }
        z->round = m->round;
        node = z->node;
        st = lnv_uizoom_state_(ui, lnv_ui_get_node_(ui, node));
        /* It has gone to another parent, or somebody has kept the end from it. */
        if (st != NULL && z->mode == LNV_UIZOOM_FINGERS_ && z->watched && !lnv_uizoom_has_fingers_(ui, node)) lnv_uizoom_let_fingers_go_(st);
        if (st != NULL && z->mode == LNV_UIZOOM_SPRING_ && ui->has_frame) lnv_uizoom_move_(ui, node, st);
        else if (st != NULL && st->laid) (void)lnv_uizoom_tell_(ui, node); /* what has changed in the last arrange */
        else {
            z = z->next;
            continue;
        }
        z = m->areas; /* a handler can have destroyed any of them */
    }
}

static bool lnv_uizoom_needs_frame_(const LnvUi *ui)
{
    const LnvUiZoomArea_ *z;
    for (z = lnv_uizoom_get_(ui)->areas; z != NULL; z = z->next) {
        const LnvUiAreaState_ *st = lnv_uizoom_state_(ui, lnv_ui_get_node_(ui, z->node));
        if (st == NULL) continue;
        if (z->mode == LNV_UIZOOM_SPRING_) return true;
        if (st->laid && (lnv_uizoom_differs_(st->said, st->pos) || lnv_uizoom_differs_(z->said, z->zoom))) return true;
    }
    return false;
}

/* ==== A button that moves the content ======================================================== */

static LnvUiPointerTrack_ *lnv_uizoom_track_(LnvUi *ui)
{
    const LnvUiZoom_ *m = lnv_uizoom_get_(ui);
    LnvUiPointerTrack_ *tr = lnv_uiev_find_pointer_(ui, m->viewport, m->pointer, false);
    return tr != NULL && tr->capture_node.id == m->node.id ? tr : NULL;
}

/* `mode`: LNV_UIZOOM_SPENT_, or LNV_UIZOOM_NOTHING_ if the button is up. */
static void lnv_uizoom_let_go_(LnvUi *ui, uint8_t mode)
{
    LnvUiZoom_ *m = lnv_uizoom_get_(ui);
    const bool panned = m->mode == LNV_UIZOOM_PANS_;
    LnvUiPointerTrack_ *tr = panned ? lnv_uizoom_track_(ui) : NULL;
    m->mode = mode;
    if (!panned) return;
    if (tr != NULL) lnv_uiev_clear_pointer_(ui, tr);
    lnv_ui_mark_node_dirty_handle_(ui, m->node, LNV_UI_DIRTY_RENDER);
    lnv_uizoom_rests_(ui, m->node);
}

/* The pointer is at `pt` of the window, and what it holds goes there. Runs handlers. */
static void lnv_uizoom_drag_to_(LnvUi *ui, LnvVec2 pt)
{
    LnvUiZoom_ *m = lnv_uizoom_get_(ui);
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, m->node);
    const LnvUiAreaState_ *st = lnv_uizoom_state_(ui, n);
    double was[2], in[2], to[2];
    int a;
    if (st == NULL || !isfinite(pt.x) || !isfinite(pt.y)) return;
    lnv_uizoom_in_view_(st, m->at, was);
    m->at = lnv_uiev_vp_to_local_(ui, n, pt);
    lnv_uizoom_in_view_(st, m->at, in);
    for (a = 0; a < 2; ++a) {
        const double zoom = st->zoom->zoom[a];
        if (st->pos[a] != m->pos[a]) m->grab[a] = (st->pos[a] + was[a]) / zoom; /* somebody else has scrolled: it holds something else now */
        to[a] = m->grab[a] * zoom - in[a];
    }
    lnv_uiarea_place_(ui, m->node, to);
    st = lnv_uizoom_state_(ui, lnv_ui_get_node_(ui, m->node));
    if (st != NULL) memcpy(m->pos, st->pos, sizeof(m->pos)); /* it may be at an end: then the pointer has to come back first */
}

/* From now on `m->button` has what is at `m->down`. */
static void lnv_uizoom_take_hold_(LnvUi *ui, const LnvUiNode_ *n, LnvUiAreaState_ *st)
{
    LnvUiZoom_ *m = lnv_uizoom_get_(ui);
    m->mode = LNV_UIZOOM_PANS_;
    m->at = lnv_uiev_vp_to_local_(ui, n, m->down);
    lnv_uizoom_stop_scrolling_(ui, m->node);
    lnv_uizoom_grab_(ui, st);
    st->held = true;
    lnv_ui_mark_node_dirty_handle_(ui, m->node, LNV_UI_DIRTY_RENDER);
}

/* The next one around `from`, or itself, that has the flag `with` and `pt` of the window in its view. `only`: this one; id 0: any. */
static LnvNode lnv_uizoom_around_(const LnvUi *ui, LnvNode from, LnvVec2 pt, uint32_t with, LnvNode only)
{
    uint32_t guard = 0u;
    while (from.id != 0u && guard++ <= LNV_UI_MAX_DEPTH + 1u) {
        const LnvUiNode_ *n = lnv_ui_get_node_(ui, from);
        const LnvUiAreaState_ *st = n != NULL ? lnv_uizoom_state_(ui, n) : NULL;
        if (n == NULL) break;
        if (st != NULL && (st->zoom->flags & with) != 0u && (only.id == 0u || only.id == from.id)) {
            const LnvVec2 at = lnv_uiev_vp_to_local_(ui, n, pt);
            if (lnv_rect_contains(st->view, at) && !lnv_uisb_hit_(ui, n, at)) return from;
        }
        from = n->parent;
    }
    from.id = 0u;
    return from;
}

/* The one that Space moves when the left button goes down at `pt`, over `hit`. It has to have the focus still. */
static LnvNode lnv_uizoom_of_space_(const LnvUi *ui, LnvNode hit, LnvVec2 pt)
{
    const LnvNode space = lnv_uizoom_get_(ui)->space, none = {0u};
    if (space.id == 0u || ui->focused_node.id != space.id) return none;
    return lnv_uizoom_around_(ui, hit, pt, LNV_ZOOM_SPACE_DRAG, space);
}

static bool lnv_uizoom_press_(LnvUi *ui, LnvViewportId viewport, LnvNode hit, const LnvEvent *ev)
{
    LnvUiZoom_ *m = lnv_uizoom_get_(ui);
    const LnvPointerEventData *pe = &ev->u.pointer;
    const LnvVec2 pt = lnv_vec2(pe->x, pe->y);
    const LnvUiPointerTrack_ *was = lnv_uiev_find_pointer_(ui, viewport, pe->pointer_id, false);
    LnvUiPointerTrack_ *tr;
    LnvUiAreaState_ *st;
    const LnvUiNode_ *n;
    LnvNode node = {0u};
    const LnvNode any = {0u};
    if (was != NULL && was->capture_node.id != 0u) return false; /* another button has something already */
    if (pe->button == LNV_BUTTON_MIDDLE) node = lnv_uizoom_around_(ui, hit, pt, LNV_ZOOM_MIDDLE_DRAG, any);
    if (pe->button == LNV_BUTTON_LEFT) node = lnv_uizoom_of_space_(ui, hit, pt);
    n = lnv_ui_get_node_(ui, node);
    st = lnv_uizoom_state_(ui, n);
    if (st == NULL || m->mode == LNV_UIZOOM_PANS_) return false;
    tr = lnv_uiev_find_pointer_(ui, viewport, pe->pointer_id, true);
    if (tr == NULL) return false;
    tr->capture_node = node;
    tr->held = true;
    tr->pointer_type = pe->pointer_type;
    tr->button = pe->button;
    tr->down_pos = tr->last_pos = pt;
    tr->has_last_pos = true;
    m->button = pe->button;
    m->viewport = viewport;
    m->pointer = pe->pointer_id;
    m->node = node;
    m->down = pt;
    lnv_uizoom_take_hold_(ui, n, st);
    return true;
}

/* Those who have heard of the press, and of the beginning of a drag, hear that it was none. Runs handlers. */
static bool lnv_uizoom_take_over_(LnvUi *ui, bool kept, const LnvEvent *ev, const LnvDragEventArgs *da)
{
    LnvUiZoom_ *m = lnv_uizoom_get_(ui);
    LnvUiPointerTrack_ *tr = lnv_uiev_find_pointer_(ui, m->viewport, m->pointer, false);
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, m->node);
    LnvUiAreaState_ *st = lnv_uizoom_state_(ui, n);
    LnvNode told, pressed;
    LnvEvent cancel = *ev;
    if (m->mode != LNV_UIZOOM_WAITS_) return false;
    if (kept || st == NULL || tr == NULL || !tr->pressed || tr->held) { /* a handler has begun something with it */
        m->mode = LNV_UIZOOM_NOTHING_;
        return false;
    }
    told = tr->capture_node;
    pressed = tr->pressed_node;
    tr->capture_node = m->node;
    tr->held = true;
    tr->pressed = tr->dragging = false;
    tr->pressed_node.id = 0u;
    lnv_uizoom_take_hold_(ui, n, st);
    lnv_uiev_clear_pressed_from_(ui, pressed);
    cancel.type = LNV_EVENT_POINTER_CANCEL;
    (void)lnv_uiev_dispatch_internal_(ui, told, LNV_UI_EVENT_POINTER_CANCEL, LNV_ROUTING_TUNNEL_BUBBLE, ev->timestamp_ns, true, m->down,
                                      &cancel, NULL);
    (void)lnv_uiev_dispatch_up_to_(ui, told, m->node, LNV_UI_EVENT_DRAG_END, LNV_ROUTING_BUBBLE, ev->timestamp_ns, true, da->current, ev, da);
    if (m->mode == LNV_UIZOOM_PANS_) lnv_uizoom_drag_to_(ui, da->current);
    return true;
}

static LnvNode lnv_uizoom_waits_(const LnvUi *ui, const LnvUiPointerTrack_ *tr)
{
    static const LnvNode none = {0u};
    const LnvUiZoom_ *m = lnv_uizoom_get_(ui);
    return m->mode == LNV_UIZOOM_WAITS_ && tr->pointer_id == m->pointer && tr->viewport == m->viewport && !tr->held && !tr->long_handled ? m->node : none;
}

static uint32_t lnv_uizoom_drag_(LnvUi *ui, LnvUiPointerTrack_ *tr, const LnvEvent *ev, const LnvDragEventArgs *da)
{
    const LnvNode last = lnv_uizoom_waits_(ui, tr);
    bool kept;
    if (last.id == 0u) return 0u;
    kept = lnv_uiev_dispatch_up_to_(ui, tr->capture_node, last, LNV_UI_EVENT_DRAG_START, LNV_ROUTING_BUBBLE, ev->timestamp_ns, true,
                                    da->current, ev, da);
    return lnv_uizoom_take_over_(ui, kept, ev, da) ? 2u : 1u;
}

/* A pointer event of the one that `m` is about. */
static bool lnv_uizoom_pointer_(LnvUi *ui, const LnvEvent *ev)
{
    LnvUiZoom_ *m = lnv_uizoom_get_(ui);
    const LnvPointerEventData *pe = &ev->u.pointer;
    const LnvVec2 pt = lnv_vec2(pe->x, pe->y);
    const bool ours = pe->button == m->button || (ev->type == LNV_EVENT_POINTER_UP && pe->button == LNV_BUTTON_NONE);
    if (m->mode == LNV_UIZOOM_PANS_ && lnv_uizoom_track_(ui) == NULL) { /* somebody else has captured it */
        lnv_uizoom_let_go_(ui, LNV_UIZOOM_NOTHING_);
        return false;
    }
    if (ev->type == LNV_EVENT_POINTER_MOVE) {
        if (m->mode == LNV_UIZOOM_WAITS_) return false;
        if (m->mode == LNV_UIZOOM_SPENT_ && (pe->buttons & LNV_BUTTON_MASK(m->button)) == 0u) {
            m->mode = LNV_UIZOOM_NOTHING_; /* it was let go where nobody told us */
            return false;
        }
        lnv_uiev_pointer_at_(ui, m->viewport, pe);
        if (m->mode == LNV_UIZOOM_PANS_) {
            LnvUiPointerTrack_ *tr = lnv_uizoom_track_(ui);
            if (tr != NULL) tr->last_pos = pt;
            lnv_uizoom_drag_to_(ui, pt);
        }
        return true;
    }
    if (m->mode == LNV_UIZOOM_WAITS_) { /* a click, or something else */
        m->mode = LNV_UIZOOM_NOTHING_;
        return false;
    }
    if (ev->type == LNV_EVENT_POINTER_DOWN) {
        if (ours) lnv_uizoom_let_go_(ui, LNV_UIZOOM_NOTHING_); /* the same */
        return !ours;
    }
    if (!ours && ev->type == LNV_EVENT_POINTER_UP) return true;
    if (m->mode == LNV_UIZOOM_PANS_ && ev->type == LNV_EVENT_POINTER_UP) lnv_uizoom_drag_to_(ui, pt); /* the last bit of the way */
    lnv_uizoom_let_go_(ui, LNV_UIZOOM_NOTHING_);
    if (ev->type == LNV_EVENT_POINTER_UP) {
        const LnvViewportId viewport = m->viewport;
        lnv_uiev_pointer_at_(ui, m->viewport, pe);
        lnv_uiev_update_hover_(ui, lnv_uiev_hit_test_viewport_(ui, viewport, pt), ev->timestamp_ns, pt, ev);
    }
    return true;
}

static bool lnv_uizoom_event_(LnvUi *ui, LnvViewportId viewport, const LnvEvent *ev)
{
    LnvUiZoom_ *m = lnv_uizoom_get_(ui);
    switch (ev->type) {
    case LNV_EVENT_WINDOW_FOCUS_LOST: /* that a key or a button is let go now, nobody tells us */
        m->space.id = 0u;
        if (m->mode != LNV_UIZOOM_NOTHING_ && m->viewport == viewport) lnv_uizoom_let_go_(ui, LNV_UIZOOM_NOTHING_);
        return false;
    case LNV_EVENT_KEY_UP:
        if (ev->u.key.key == LNV_KEY_SPACE) m->space.id = 0u;
        return false;
    case LNV_EVENT_KEY_DOWN:
        if (ev->u.key.key != LNV_KEY_ESCAPE || m->mode != LNV_UIZOOM_PANS_) return false;
        lnv_uizoom_let_go_(ui, LNV_UIZOOM_SPENT_);
        return true;
    case LNV_EVENT_POINTER_DOWN:
    case LNV_EVENT_POINTER_MOVE:
    case LNV_EVENT_POINTER_UP:
    case LNV_EVENT_POINTER_CANCEL:
        return m->mode != LNV_UIZOOM_NOTHING_ && m->viewport == viewport && m->pointer == ev->u.pointer.pointer_id &&
               ev->u.pointer.pointer_type != LNV_POINTER_TOUCH && lnv_uizoom_pointer_(ui, ev);
    default: return false;
    }
}

static void lnv_uizoom_check_(LnvUi *ui)
{
    LnvUiZoom_ *m = lnv_uizoom_get_(ui);
    const LnvUiNode_ *n;
    if (m->mode != LNV_UIZOOM_NOTHING_ && !lnv_ui_viewport_exists_(ui, m->viewport)) {
        lnv_uizoom_let_go_(ui, LNV_UIZOOM_NOTHING_); /* the window has been closed: nobody tells us when the button is let go */
        return;
    }
    if (m->mode == LNV_UIZOOM_WAITS_) { /* a drag has begun with it (lnv_ui_start_drag), and hears of the button from now on */
        const LnvUiPointerTrack_ *tr = lnv_uiev_find_pointer_(ui, m->viewport, m->pointer, false);
        if (tr == NULL || !tr->pressed) m->mode = LNV_UIZOOM_NOTHING_;
    }
    if (m->mode != LNV_UIZOOM_PANS_) return;
    n = lnv_ui_get_node_(ui, m->node);
    if (n == NULL || !lnv_uiev_node_is_interactable_(ui, n) || lnv_uizoom_state_(ui, n) == NULL) lnv_uizoom_let_go_(ui, LNV_UIZOOM_SPENT_);
    else if (lnv_uizoom_track_(ui) == NULL) lnv_uizoom_let_go_(ui, LNV_UIZOOM_NOTHING_); /* somebody else has captured the pointer */
}

static LnvSystemCursor lnv_uizoom_cursor_(const LnvUi *ui, LnvNode at, bool held)
{
    const LnvUiZoom_ *m = lnv_uizoom_get_(ui);
    if (held) return m->mode == LNV_UIZOOM_PANS_ && m->node.id == at.id ? LNV_CURSOR_GRABBING : LNV_CURSOR_DEFAULT;
    return ui->has_last_pointer_pos && lnv_uizoom_of_space_(ui, at, ui->last_pointer_pos).id != 0u ? LNV_CURSOR_GRAB : LNV_CURSOR_DEFAULT;
}

/* ==== What the class has not handled ========================================================= */

static bool lnv_uizoom_pinches_(const LnvUi *ui, const LnvUiNode_ *n)
{
    const LnvUiAreaState_ *st = lnv_uizoom_state_(ui, n);
    return st != NULL && (st->zoom->flags & LNV_ZOOM_PINCH) != 0u;
}

/* Does a notch of the wheel scroll something between `from` and `node`, be it at its end now? Nobody who scrolls a list to its end wants
 * the next notch to zoom what is around it. */
static LNV_UI_NOINLINE_ bool lnv_uizoom_scrolls_inside_(const LnvUi *ui, LnvNode from, LnvNode node)
{
    const LnvUiNode_ *n;
    const LnvNode start = from;
    for (; from.id != node.id && (n = lnv_ui_get_node_(ui, from)) != NULL; from = n->parent) {
        const LnvUiClassEntry_ *cls = lnv_uireg_class_by_slot_(ui, n->class_slot);
        const LnvUiAreaState_ *st = lnv_uiarea_state_(ui, n);
        LnvUiScrollRange_ range;
        if (cls == NULL || cls->hooks == NULL || cls->hooks->scroll_range == NULL) continue;
        if (lnv_ui_kind_(ui, n) == LNV_WIDGET_TAB_VIEW && from.id != start.id) continue;
        memset(&range, 0, sizeof(range));
        cls->hooks->scroll_range(ui, n, &range);
        if ((st == NULL || (st->flags & LNV_SCROLL_WHEEL_SIDEWAYS) == 0u) && range.back[1] + range.forward[1] > LNV_UIAREA_END_) return true;
        /* These two turn the wheel if they have only the other way to go. */
        if ((st != NULL || lnv_ui_kind_(ui, n) == LNV_WIDGET_LIST_VIEW) && range.back[0] + range.forward[0] > LNV_UIAREA_END_) return true;
    }
    return false;
}

/* Runs handlers. */
static bool lnv_uizoom_wheel_(LnvUi *ui, LnvNode node, LnvUiAreaState_ *st, LnvUiEvent *event)
{
    const LnvPointerEventData *pe = &event->input->u.pointer;
    const uint32_t flags = st->zoom->flags;
    const bool precise = (pe->wheel_flags & LNV_WHEEL_PRECISE) != 0u;
    const bool ctrl = (pe->mods & (LNV_MOD_CTRL | LNV_MOD_SUPER)) != 0u && (flags & LNV_ZOOM_CTRL_WHEEL) != 0u;
    double notches = (double)pe->wheel_y, by[2];
    if ((!ctrl && ((flags & LNV_ZOOM_WHEEL) == 0u || precise)) || (pe->mods & LNV_MOD_SHIFT) != 0u || (flags & (LNV_ZOOM_X | LNV_ZOOM_Y)) == 0u ||
        !isfinite(notches) || notches == 0.0) {
        return false;
    }
    if (!ctrl) {
        event->handled = lnv_uiev_try_wheel_scroll_(ui, event->target, node, event->input);
        if (event->handled || lnv_uizoom_scrolls_inside_(ui, event->target, node)) return true; /* what is around may scroll, and this stays */
    }
    if (precise && pe->wheel_unit_dip > 0.0f) notches *= (double)(fminf(pe->wheel_unit_dip, LNV_UIZOOM_NOTCH_DIP_) / LNV_UIZOOM_NOTCH_DIP_);
    by[0] = by[1] = pow(LNV_UIZOOM_STEP_, notches); /* infinite or 0: at the limit */
    if ((flags & LNV_ZOOM_X) == 0u) by[0] = 1.0;
    if ((flags & LNV_ZOOM_Y) == 0u) by[1] = 1.0;
    lnv_uizoom_by_(ui, node, st, event->position, by, !precise);
    event->handled = true; /* also at the limit: what is around it would scroll away */
    return true;
}

/* Runs handlers. */
static bool lnv_uizoom_pinch_(LnvUi *ui, LnvNode node, LnvUiAreaState_ *st, const LnvPinchEventArgs *args)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, node);
    LnvUiZoomArea_ *z = st->zoom;
    LnvUiZoomPlace_ p = lnv_uizoom_now_(st);
    LnvUiAreaSpan_ s;
    double by[2], at[2];
    if (args == NULL) return false; /* from lnv_ui_dispatch */
    if (args->phase >= LNV_GESTURE_END) { /* also if LNV_ZOOM_PINCH has gone */
        if (z->mode == LNV_UIZOOM_FINGERS_) lnv_uizoom_let_fingers_go_(st);
        return lnv_uizoom_pinches_(ui, n);
    }
    if (!lnv_uizoom_pinches_(ui, n) || !(args->scale > 0.0f) || !isfinite(args->scale) || !isfinite(args->center.x) || !isfinite(args->center.y)) {
        return false;
    }
    if (z->mode != LNV_UIZOOM_FINGERS_) {
        lnv_uizoom_stop_scrolling_(ui, node);
        lnv_uizoom_shift_(st, st->pos, at);
        memcpy(st->shift, at, sizeof(st->shift));
        lnv_uizoom_mode_(st, LNV_UIZOOM_FINGERS_);
        z->fits_then = false;
        z->center = args->center;
        z->watched = ui->pinch[0].begun[0] || ui->pinch[1].begun[0]; /* wherever: a handler of the same event can have moved the node */
    }
    if (args->phase == LNV_GESTURE_BEGIN) return true;
    by[0] = (z->flags & LNV_ZOOM_X) != 0u ? (double)args->scale : 1.0;
    by[1] = (z->flags & LNV_ZOOM_Y) != 0u ? (double)args->scale : 1.0;
    lnv_uizoom_times_(z, z->zoom, by, p.zoom);
    lnv_uizoom_in_view_(st, z->center, at);
    lnv_uizoom_keep_(st, at, &p);
    lnv_uizoom_put_(ui, n, st, p);
    s = lnv_uiarea_span_(ui, n, st); /* and moving it does not bring it further out */
    p = lnv_uizoom_now_(st);
    p.pos[0] = lnv_uizoom_clamp_(p.pos[0] - (double)(args->center.x - z->center.x), s.min[0], s.max[0]);
    p.pos[1] = lnv_uizoom_clamp_(p.pos[1] - (double)(args->center.y - z->center.y), s.min[1], s.max[1]);
    lnv_uizoom_put_(ui, n, st, p);
    z->center = args->center;
    z->fits = false;
    (void)lnv_uizoom_tell_(ui, node);
    return true;
}

static bool lnv_uizoom_area_event_(LnvUi *ui, LnvNode node, LnvUiEvent *event)
{
    LnvUiZoom_ *m = lnv_uizoom_get_(ui);
    LnvUiAreaState_ *st = lnv_uizoom_state_(ui, lnv_ui_get_node_(ui, node));
    const LnvPointerEventData *pe = event->input != NULL ? &event->input->u.pointer : NULL;
    if (st == NULL || !st->laid) return false;
    if (event->type == LNV_UI_EVENT_PINCH) return event->handled = lnv_uizoom_pinch_(ui, node, st, (const LnvPinchEventArgs *)event->args);
    if (pe == NULL) return false;
    if (event->type == LNV_UI_EVENT_POINTER_WHEEL) return lnv_uizoom_wheel_(ui, node, st, event);
    if (event->type == LNV_UI_EVENT_KEY_DOWN && event->input->u.key.key == LNV_KEY_SPACE && event->target.id == node.id &&
        (st->zoom->flags & LNV_ZOOM_SPACE_DRAG) != 0u) {
        m->space = node; /* and others may use the key as well */
    }
    if (event->type == LNV_UI_EVENT_POINTER_DOWN && pe->button == LNV_BUTTON_LEFT && pe->pointer_type != LNV_POINTER_TOUCH &&
        m->mode == LNV_UIZOOM_NOTHING_ && (st->zoom->flags & LNV_ZOOM_LEFT_DRAG) != 0u && lnv_rect_contains(st->view, event->position)) {
        m->mode = LNV_UIZOOM_WAITS_;
        m->button = pe->button;
        m->viewport = lnv_ui_node_viewport_(ui, node);
        m->pointer = pe->pointer_id;
        m->node = node;
        m->down = lnv_vec2(pe->x, pe->y);
    }
    return false;
}

/* ==== What the class and the application call ================================================ */

static void lnv_uizoom_fini_(LnvUi *ui, LnvUiAreaState_ *st)
{
    LnvUiZoom_ *m = lnv_uizoom_get_(ui);
    LnvUiZoomArea_ *z = st->zoom, **at = &m->areas;
    while (*at != z) at = &(*at)->next;
    *at = z->next;
    if (m->node.id == z->node.id) m->mode = m->mode >= LNV_UIZOOM_PANS_ ? LNV_UIZOOM_SPENT_ : LNV_UIZOOM_NOTHING_;
    st->zoom = NULL;
    lnv_free(ui->alloc, z, sizeof(*z), LNV_ALIGNOF(LnvUiZoomArea_));
}

static void lnv_uizoom_destroy_(LnvUi *ui)
{
    LnvUiZoom_ *m = lnv_uizoom_get_(ui);
    LNV_ASSERT(m->areas == NULL);
    ui->zoom = NULL;
    lnv_free(ui->alloc, m, sizeof(*m), LNV_ALIGNOF(LnvUiZoom_));
}

static const LnvUiZoomHooks_ lnv_uizoom_hooks_ = {
    lnv_uizoom_event_,  lnv_uizoom_press_,   lnv_uizoom_waits_, lnv_uizoom_drag_, lnv_uizoom_step_, lnv_uizoom_check_, lnv_uizoom_needs_frame_,
    lnv_uizoom_cursor_, lnv_uizoom_pinches_, lnv_uizoom_area_event_, lnv_uizoom_ends_,  lnv_uizoom_stop_,
    lnv_uizoom_fini_,   lnv_uizoom_destroy_,
};

/* Makes `st->zoom` if there is none. */
static LnvResult lnv_uizoom_make_(LnvUi *ui, LnvNode node, LnvUiAreaState_ *st, const char *fn)
{
    LnvUiZoomArea_ *z;
    if (st->zoom != NULL) return LNV_OK;
    if (ui->zoom == NULL) {
        LnvUiZoom_ *m = (LnvUiZoom_ *)lnv_alloc(ui->alloc, sizeof(*m), LNV_ALIGNOF(LnvUiZoom_));
        if (m == NULL) return lnv_ui_fail_(ui, LNV_ERR_OUT_OF_MEMORY, "%s: out of memory", fn);
        memset(m, 0, sizeof(*m));
        m->head.hooks = &lnv_uizoom_hooks_;
        ui->zoom = &m->head;
    }
    z = (LnvUiZoomArea_ *)lnv_alloc(ui->alloc, sizeof(*z), LNV_ALIGNOF(LnvUiZoomArea_));
    if (z == NULL) return lnv_ui_fail_(ui, LNV_ERR_OUT_OF_MEMORY, "%s: out of memory", fn);
    memset(z, 0, sizeof(*z));
    z->node = node;
    z->last_ns = INT64_MIN;
    z->zoom[0] = z->zoom[1] = z->said[0] = z->said[1] = 1.0;
    z->next = lnv_uizoom_get_(ui)->areas;
    lnv_uizoom_get_(ui)->areas = z;
    st->zoom = z;
    return LNV_OK;
}

static LNV_UI_NOINLINE_ bool lnv_uizoom_is_zoom_(double v)
{
    return v >= 1e-30 && v <= LNV_UIAREA_MOST_;
}

static LNV_UI_NOINLINE_ bool lnv_uizoom_is_place_(double v) { return isnan(v) || fabs(v) <= LNV_UIAREA_MOST_; }

/* `c`: the defaults, for what an older caller does not know of. */
static LnvResult lnv_uizoom_read_(const LnvUi *ui, const LnvZoomContent *content, LnvZoomContent *c)
{
    static const char fn[] = "lnv_scroll_area_set_zoom_content";
    if (content->size < LNV_SIZE_THROUGH(LnvZoomContent, fit_room)) {
        return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "%s: size is not set; use lnv_zoom_content_default", fn);
    }
    memcpy(c, content, content->size < sizeof(*c) ? content->size : sizeof(*c));
    if (c->min_zoom_y == 0.0) c->min_zoom_y = c->min_zoom;
    if (c->max_zoom_y == 0.0) c->max_zoom_y = c->max_zoom;
    if (!lnv_uizoom_is_zoom_(c->min_zoom) || !lnv_uizoom_is_zoom_(c->max_zoom) || !lnv_uizoom_is_zoom_(c->min_zoom_y) ||
        !lnv_uizoom_is_zoom_(c->max_zoom_y) || c->min_zoom > c->max_zoom || c->min_zoom_y > c->max_zoom_y || !lnv_uizoom_is_zoom_(c->fit_zoom)) {
        return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "%s: a zoom is not between 1e-30 and 1e30, or min_zoom is above max_zoom", fn);
    }
    if (!lnv_uiarea_area_ok_(c->area) || !(c->width >= 0.0) || !(c->height >= 0.0) || !isfinite(c->fit_room) || c->fit_room < 0.0f ||
        !lnv_uiarea_extent_ok_(c->x * c->max_zoom, c->width * c->max_zoom) || !lnv_uiarea_extent_ok_(c->y * c->max_zoom_y, c->height * c->max_zoom_y)) {
        return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "%s: a number is not finite, a size is negative, or the content is beyond 1e30", fn);
    }
    if ((c->flags & ~LNV_UIZOOM_KNOWN_FLAGS_) != 0u || c->ends_x > LNV_ZOOM_ENDS_NONE || c->ends_y > LNV_ZOOM_ENDS_NONE) {
        return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "%s: unknown bits in flags, which is 0x%x, or unknown ends", fn, (unsigned)c->flags);
    }
    return LNV_OK;
}

/* Does somebody hold a part of the widget? */
static bool lnv_uizoom_is_pressed_(const LnvUi *ui, LnvNode node)
{
    uint32_t i;
    for (i = 0u; i < LNV_UI_MAX_ACTIVE_POINTERS; ++i) {
        const LnvNode held = ui->pointers[i].capture_node;
        if (ui->pointers[i].active && held.id != 0u && (held.id == node.id || lnv_uiev_is_ancestor_ext_(ui, node, held))) return true;
    }
    return false;
}

/* The content at `p`, or where the ScrollArea leaves it. */
static void lnv_uizoom_lay_(LnvUi *ui, LnvNode node, LnvUiNode_ *n, LnvUiAreaState_ *st, const LnvUiZoomPlace_ *p)
{
    LnvUiZoomArea_ *z = st->zoom;
    LnvScrollContent sc = lnv_scroll_content_default();
    sc.flags = z->flags & (LNV_SCROLL_STICK_BOTTOM | LNV_SCROLL_STICK_RIGHT | LNV_SCROLL_WHEEL_SIDEWAYS);
    sc.area = z->area;
    if (p != NULL) {
        memcpy(z->zoom, p->zoom, sizeof(z->zoom));
        sc.at_x = p->pos[0];
        sc.at_y = p->pos[1];
    }
    sc.x = z->begin[0] * z->zoom[0];
    sc.y = z->begin[1] * z->zoom[1];
    sc.width = z->size[0] * z->zoom[0];
    sc.height = z->size[1] * z->zoom[1];
    lnv_uiarea_take_(ui, node, n, st, &sc, sc.y);
}

LnvResult lnv_scroll_area_set_zoom_content(LnvUi *ui, LnvNode node, const LnvZoomContent *content, LnvRect *out_view)
{
    static const double all[4] = {NAN, NAN, NAN, NAN};
    LnvZoomContent c = lnv_zoom_content_default();
    LnvUiNode_ *n;
    LnvUiAreaState_ *st;
    LnvUiZoomArea_ *z;
    LnvUiZoomPlace_ p;
    LnvResult r;
    double begin[2], size[2];
    bool first, in_layout, wants, limited, smooth;
    int i;

    if (out_view != NULL) *out_view = lnv_rect(0.0f, 0.0f, 0.0f, 0.0f);
    LNV_VERIFY_ARG(ui != NULL && content != NULL);
    r = lnv_uiarea_enter_(ui, node, "lnv_scroll_area_set_zoom_content", true, &n, &st);
    if (r != LNV_OK) return r;
    r = lnv_uizoom_read_(ui, content, &c);
    if (r != LNV_OK) return r;
    r = lnv_uizoom_make_(ui, node, st, "lnv_scroll_area_set_zoom_content");
    if (r != LNV_OK) return r;

    z = st->zoom;
    begin[0] = c.x;
    begin[1] = c.y;
    size[0] = c.width;
    size[1] = c.height;
    first = !z->given;
    if (first) z->fits = !z->touched && z->wants == 0u && st->want_align[0] == 0u && st->want_align[1] == 0u;
    else if ((lnv_uizoom_differs_(begin, z->begin) || lnv_uizoom_differs_(size, z->size)) && lnv_uizoom_is_pressed_(ui, node)) {
        z->fits = false; /* or the content would shrink away from under the pointer that pulls a part of it out */
    }
    z->fits = z->fits && (c.flags & LNV_ZOOM_STICK_FIT) != 0u && (first || !lnv_uizoom_differs_(st->pos, z->fit));
    z->given = true;
    z->flags = c.flags;
    z->area = c.area;
    z->fit_room = c.fit_room;
    z->fit_zoom = c.fit_zoom;
    memcpy(z->begin, begin, sizeof(begin));
    memcpy(z->size, size, sizeof(size));
    z->least[0] = c.min_zoom;
    z->least[1] = c.min_zoom_y;
    z->most[0] = c.max_zoom;
    z->most[1] = c.max_zoom_y;
    st->zooms = true;
    st->ends[0] = (uint8_t)c.ends_x;
    st->ends[1] = (uint8_t)c.ends_y;

    in_layout = ui->in_layout_depth > 0u;
    if (z->wants != 0u && z->wanted_in != ui->layout_arrange && (z->wanted_in != 0u || (st->laid && lnv_uizoom_differs_(st->pos, z->fit)))) z->wants = 0u;
    wants = z->wants != 0u && in_layout;
    p = lnv_uizoom_now_(st);
    memcpy(begin, p.zoom, sizeof(begin));
    for (i = 0; i < 2; ++i) p.zoom[i] = lnv_uizoom_clamp_(p.zoom[i], z->least[i], z->most[i]); /* they can be others than before */
    limited = lnv_uizoom_differs_(begin, p.zoom);
    if (limited && st->laid) {
        lnv_uizoom_in_view_(st, lnv_vec2(NAN, NAN), begin);
        lnv_uizoom_keep_(st, begin, &p);
    }
    if (limited || z->fits) lnv_uizoom_stop_(ui, node);
    smooth = wants && z->wants_smooth && lnv_uizoom_is_smooth_(ui, n);
    if ((!z->fits && !wants) || smooth) {
        lnv_uizoom_lay_(ui, node, n, st, limited && st->laid ? &p : NULL);
        if (limited && !st->laid) memcpy(z->zoom, p.zoom, sizeof(z->zoom));
        if (smooth) {
            double shift[2];
            p = lnv_uizoom_now_(st);
            lnv_uizoom_goal_(ui, n, st, z->wants, z->want, &p);
            lnv_uizoom_limit_(ui, n, st, &p);
            lnv_uizoom_shift_(st, st->pos, shift);
            lnv_uizoom_spring_(st, &p, shift);
            z->wanted_in = ui->layout_arrange;
            z->fits_then = z->fits;
            z->fits = false;
        }
    } else {
        memcpy(z->zoom, z->least, sizeof(z->zoom)); /* first without bars: in one layout they only come, and do not go */
        lnv_uizoom_lay_(ui, node, n, st, NULL);
        lnv_uizoom_goal_(ui, n, st, wants ? z->wants : LNV_UIZOOM_SHOW_, wants ? z->want : all, &p);
        lnv_uizoom_lay_(ui, node, n, st, &p);
        if (wants && st->view.w > 0.0f && st->view.h > 0.0f) z->wanted_in = ui->layout_arrange; /* with no room there is nothing to see yet */
        memcpy(z->fit, st->pos, sizeof(z->fit));
    }
    memcpy(z->at, st->pos, sizeof(z->at));
    if (out_view != NULL) *out_view = st->view;
    return LNV_OK;
}

/* The next power of two that `view`, a length in the content, goes into several times: `x` rounded down to a multiple of it. */
static double lnv_uizoom_origin_(double x, double view)
{
    int e = 0;
    double tile;
    (void)frexp(view * LNV_UIZOOM_TILES_, &e);
    tile = ldexp(1.0, e);
    return floor(x / tile) * tile;
}

LnvResult lnv_scroll_area_zoom_state(const LnvUi *ui, LnvNode node, LnvZoomState *io_state)
{
    LnvZoomState out = lnv_zoom_state_init();
    const LnvUiNode_ *n;
    const LnvUiAreaState_ *st;
    LnvResult r;
    LNV_VERIFY_ARG(ui != NULL && io_state != NULL);
    r = lnv_ui_enter_(ui, "lnv_scroll_area_zoom_state");
    if (r != LNV_OK) return r;
    n = lnv_ui_get_node_(ui, node);
    if (n == NULL) return LNV_ERR_STALE_HANDLE;
    st = lnv_uiarea_state_(ui, n);
    if (st == NULL) return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "lnv_scroll_area_zoom_state: the class of the node is not based on ScrollArea");
    if (io_state->size < LNV_SIZE_THROUGH(LnvZoomState, to_view)) {
        return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "lnv_scroll_area_zoom_state: size is not set; use lnv_zoom_state_init");
    }
    out.zoom_x = out.zoom_y = 1.0;
    if (st->zooms) {
        const LnvUiZoom_ *m = lnv_uizoom_get_(ui);
        out.zoom_x = st->zoom->zoom[0];
        out.zoom_y = st->zoom->zoom[1];
        out.moving = st->zoom->mode != LNV_UIZOOM_RESTS_;
        out.panning = m->mode == LNV_UIZOOM_PANS_ && m->node.id == node.id;
    }
    if (st->has_content) {
        const LnvUiAreaSpan_ s = lnv_uiarea_span_(ui, n, st);
        const double x = lnv_uiarea_x_(ui, n, st, &s, 0), y = lnv_uiarea_x_(ui, n, st, &s, 1);
        out.view = st->view;
        out.x = x / out.zoom_x;
        out.y = y / out.zoom_y;
        out.origin_x = lnv_uizoom_origin_(out.x, (double)st->view.w / out.zoom_x);
        out.origin_y = lnv_uizoom_origin_(out.y, (double)st->view.h / out.zoom_y);
        out.to_view = lnv_mat3_scale((float)out.zoom_x, (float)out.zoom_y);
        out.to_view.m[6] = (float)((double)st->view.x + (out.origin_x * out.zoom_x - x));
        out.to_view.m[7] = (float)((double)st->view.y + (out.origin_y * out.zoom_y - y));
    } else {
        out.to_view = lnv_mat3_identity();
    }
    out.size = io_state->size;
    memcpy(io_state, &out, out.size < sizeof(out) ? out.size : sizeof(out));
    return LNV_OK;
}

/* Has it been laid out, with room for something? */
static bool lnv_uizoom_is_laid_(const LnvUiAreaState_ *st)
{
    return st->zooms && st->laid && st->view.w > 0.0f && st->view.h > 0.0f;
}

static LnvResult lnv_uizoom_enter_(LnvUi *ui, LnvNode node, const char *fn, LnvUiAreaState_ **out_st)
{
    LnvUiNode_ *n;
    LnvResult r = lnv_uiarea_enter_(ui, node, fn, false, &n, out_st);
    if (r != LNV_OK) return r;
    return lnv_uizoom_make_(ui, node, *out_st, fn);
}

LnvResult lnv_scroll_area_zoom_by(LnvUi *ui, LnvNode node, LnvVec2 at, double factor_x, double factor_y, bool animate)
{
    static const char fn[] = "lnv_scroll_area_zoom_by";
    const double by[2] = {factor_x, factor_y};
    LnvUiAreaState_ *st;
    LnvResult r;
    int a;
    LNV_VERIFY_ARG(ui != NULL);
    if (!lnv_uizoom_is_zoom_(factor_x) || !lnv_uizoom_is_zoom_(factor_y) || !lnv_uizoom_is_place_((double)at.x) || !lnv_uizoom_is_place_((double)at.y)) {
        return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "%s: a factor is not between 1e-30 and 1e30, or a number is beyond 1e30", fn);
    }
    r = lnv_uizoom_enter_(ui, node, fn, &st);
    if (r != LNV_OK) return r;
    if (lnv_uizoom_is_laid_(st) && (st->zoom->wants != LNV_UIZOOM_TO_ || st->zoom->wanted_in != 0u)) {
        lnv_uizoom_by_(ui, node, st, at, by, animate);
        return lnv_ui_get_node_(ui, node) != NULL ? LNV_OK : LNV_ERR_STALE_HANDLE;
    }
    for (a = 0; a < 2; ++a) {
        const bool waits = st->zoom->wants == LNV_UIZOOM_TO_;
        const double zoom = waits && !isnan(st->zoom->want[a + 2]) ? st->zoom->want[a + 2] : st->zoom->zoom[a];
        *(waits ? &st->zoom->want[a + 2] : &st->zoom->zoom[a]) = lnv_uizoom_clamp_(zoom * by[a], 1e-30, 1e30); /* the content says later how far it may go */
    }
    st->zoom->touched = true;
    st->zoom->fits = false;
    return LNV_OK;
}

/* A command that says where to go, `kind` LNV_UIZOOM_TO_ or _SHOW_. */
static LnvResult lnv_uizoom_command_(LnvUi *ui, LnvNode node, const char *fn, uint8_t kind, const double *what, bool animate)
{
    LnvUiAreaState_ *st;
    LnvUiZoomArea_ *z;
    LnvUiZoomPlace_ p;
    LnvResult r = lnv_uizoom_enter_(ui, node, fn, &st);
    bool all, laid;
    if (r != LNV_OK) return r;
    z = st->zoom;
    all = kind == LNV_UIZOOM_SHOW_ && (z->flags & LNV_ZOOM_STICK_FIT) != 0u && (isnan(what[0]) || isnan(what[2])) &&
          (isnan(what[1]) || isnan(what[3]));
    laid = lnv_uizoom_is_laid_(st);
    if (!laid || (lnv_ui_get_node_(ui, node)->dirty & LNV_UI_DIRTY_MEASURE) != 0u) { /* there may be other content now */
        if (laid) {
            lnv_uizoom_stop_scrolling_(ui, node);
            lnv_uizoom_stop_(ui, node);
            memcpy(z->fit, st->pos, sizeof(z->fit));
        }
        memcpy(z->want, what, sizeof(z->want));
        z->wants = kind;
        z->wants_smooth = animate && laid;
        z->wanted_in = 0u;
        z->fits = all;
        z->fits_then = false;
        return LNV_OK;
    }
    p = lnv_uizoom_now_(st);
    lnv_uizoom_goal_(ui, lnv_ui_get_node_(ui, node), st, kind, what, &p);
    z->fits = false;
    lnv_uizoom_go_(ui, node, st, p, animate);
    st = lnv_uizoom_state_(ui, lnv_ui_get_node_(ui, node));
    if (st == NULL) return LNV_ERR_STALE_HANDLE;
    if (all && st->zoom->mode == LNV_UIZOOM_RESTS_) {
        st->zoom->fits = true;
        memcpy(st->zoom->fit, st->pos, sizeof(st->zoom->fit));
    } else {
        st->zoom->fits_then = all;
    }
    return LNV_OK;
}

LnvResult lnv_scroll_area_zoom_to(LnvUi *ui, LnvNode node, double x, double y, double zoom_x, double zoom_y, bool animate)
{
    static const char fn[] = "lnv_scroll_area_zoom_to";
    const double what[4] = {x, y, zoom_x, zoom_y};
    LNV_VERIFY_ARG(ui != NULL);
    if (!lnv_uizoom_is_place_(x) || !lnv_uizoom_is_place_(y) || !(isnan(zoom_x) || lnv_uizoom_is_zoom_(zoom_x)) || !(isnan(zoom_y) || lnv_uizoom_is_zoom_(zoom_y))) {
        return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "%s: a number is beyond 1e30, or a zoom is not between 1e-30 and 1e30", fn);
    }
    return lnv_uizoom_command_(ui, node, fn, LNV_UIZOOM_TO_, what, animate);
}

LnvResult lnv_scroll_area_zoom_to_show(LnvUi *ui, LnvNode node, double x, double y, double width, double height, bool animate)
{
    static const char fn[] = "lnv_scroll_area_zoom_to_show";
    const double what[4] = {x, y, width, height};
    LNV_VERIFY_ARG(ui != NULL);
    if (!lnv_uizoom_is_place_(x) || !lnv_uizoom_is_place_(y) || !lnv_uizoom_is_place_(width) || !lnv_uizoom_is_place_(height) || width < 0.0 || height < 0.0) {
        return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "%s: a number is beyond 1e30, or a size is negative", fn);
    }
    return lnv_uizoom_command_(ui, node, fn, LNV_UIZOOM_SHOW_, what, animate);
}
