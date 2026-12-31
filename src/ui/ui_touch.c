/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Lunivect contributors
 *
 * Fingers (RFC-0025 §8): what a drag belongs to, scrolling with a finger, the touch targets of small controls, pinch,
 * rotate and swipe. ui_events.c asks here for events of a touch screen only; a mouse or a pen never comes in. How the content
 * moves is in ui_scroll.c.
 *
 * A finger that comes down where something can scroll may want to scroll, so nobody hears of it at first
 * (LNV_UITOUCH_WAITS_). It is told when the finger is lifted or has rested, or when the drag turns out to belong to a control.
 */

#include "ui_internal.h"

#include <math.h>
#include <string.h>

#define LNV_UITOUCH_ZONE_ 48.0f                          /* a control can be touched as if it were this large, DIP */
#define LNV_UITOUCH_MS_ 1.0e-6
#define LNV_UITOUCH_WINDOW_MS_ 100.0                     /* the speed is that of so long before the finger was lifted */
#define LNV_UITOUCH_GAP_MS_ 14.0                         /* between two samples, so that they reach that far back */
#define LNV_UITOUCH_SPEED_MAX_ 6000.0f                   /* DIP per second */
#define LNV_UITOUCH_SWIPE_DIP_ 36.0f
#define LNV_UITOUCH_SWIPE_SPEED_ 320.0f
#define LNV_UITOUCH_SWIPE_SHARE_ 0.75f                   /* of the way that goes along the axis */
#define LNV_UITOUCH_SWIPE_MS_ 350.0
#define LNV_UITOUCH_PINCH_DIP_ 4.0f
#define LNV_UITOUCH_PINCH_SCALE_ 0.03f
#define LNV_UITOUCH_ROTATE_RAD_ 0.05f
#define LNV_UITOUCH_ROOM_ 0.01                           /* DIP; with less there is nothing to scroll */

/* For the size: these are called from several places, and only when a finger does something. */
#if defined(_MSC_VER)
#  define LNV_UITOUCH_NOINLINE_ __declspec(noinline)
#else
#  define LNV_UITOUCH_NOINLINE_ __attribute__((noinline))
#endif

#define LNV_UITOUCH_BIT_(type) (UINT64_C(1) << (type))
#define LNV_UITOUCH_PRESSES_                                                                                             \
    (LNV_UITOUCH_BIT_(LNV_UI_EVENT_CLICK) | LNV_UITOUCH_BIT_(LNV_UI_EVENT_DOUBLE_CLICK) |                               \
     LNV_UITOUCH_BIT_(LNV_UI_EVENT_LONG_PRESS) | LNV_UITOUCH_BIT_(LNV_UI_EVENT_POINTER_DOWN))
#define LNV_UITOUCH_TWO_ (LNV_UITOUCH_BIT_(LNV_UI_EVENT_PINCH) | LNV_UITOUCH_BIT_(LNV_UI_EVENT_ROTATE))

/* lnv_uiev_dispatch_up_to_ writes `center` for each node. */
LNV_STATIC_ASSERT(offsetof(LnvPinchEventArgs, center) == offsetof(LnvRotateEventArgs, center) &&
                      offsetof(LnvPinchEventArgs, center) == offsetof(LnvSwipeEventArgs, center),
                  "the gestures have their centre at the same place");

static const LnvNode lnv_uitouch_none_ = {0u};

static LnvVec2 lnv_uitouch_sub_(LnvVec2 a, LnvVec2 b)
{
    return lnv_vec2(a.x - b.x, a.y - b.y);
}

/* A class of the application that gets events itself. One that extends a control of ours is like that control, but it can take
 * a pinch (`own`). */
static LNV_UITOUCH_NOINLINE_ bool lnv_uitouch_is_custom_(const LnvUi *ui, const LnvUiNode_ *n, bool own)
{
    const LnvUiClassEntry_ *cls = lnv_uireg_class_by_slot_(ui, n->class_slot);
    if (cls == NULL || cls->resolved_cb.event == NULL) return false;
    return (own ? lnv_ui_level_(ui, cls, LNV_UI_CB_(event))->id : cls->kind) >= LNV_UI_CUSTOM_ID_FIRST;
}

/* A control of ours that takes one. */
static bool lnv_uitouch_pinches_(const LnvUi *ui, const LnvUiNode_ *n)
{
    const LnvUiClassEntry_ *cls = lnv_uireg_class_by_slot_(ui, n->class_slot);
    return cls != NULL && cls->pinches;
}

/* ==== How fast =============================================================================== */

static double lnv_uitouch_ms_(int64_t from, int64_t to)
{
    return ((double)to - (double)from) * LNV_UITOUCH_MS_;
}

LNV_UITOUCH_NOINLINE_ void lnv_uispeed_add_(LnvUiSpeed_ *t, int64_t time_ns, LnvVec2 at)
{
    uint32_t n = t->count;
    if (n > 0u && time_ns < t->samples[n - 1u].time_ns) time_ns = t->samples[n - 1u].time_ns;
    if (n >= 2u && lnv_uitouch_ms_(t->samples[n - 2u].time_ns, t->samples[n - 1u].time_ns) < LNV_UITOUCH_GAP_MS_) {
        n--;
    } else if (n == LNV_UI_TOUCH_SAMPLES) {
        n--;
        memmove(&t->samples[0], &t->samples[1], (size_t)n * sizeof(t->samples[0]));
    }
    t->samples[n].time_ns = time_ns;
    t->samples[n].at = at;
    t->count = n + 1u;
}

LnvVec2 lnv_uispeed_now_(const LnvUiSpeed_ *t)
{
    const LnvUiTouchSample_ *last, *s;
    float per_s;
    if (t->count == 0u) return lnv_vec2(0.0f, 0.0f);
    s = last = &t->samples[t->count - 1u];
    while (s > t->samples && lnv_uitouch_ms_(s[-1].time_ns, last->time_ns) <= LNV_UITOUCH_WINDOW_MS_) s--;
    if (!(lnv_uitouch_ms_(s->time_ns, last->time_ns) >= 1.0)) return lnv_vec2(0.0f, 0.0f); /* that says nothing */
    per_s = (float)(1000.0 / lnv_uitouch_ms_(s->time_ns, last->time_ns));
    return lnv_vec2((last->at.x - s->at.x) * per_s, (last->at.y - s->at.y) * per_s);
}

/* ==== Touch targets (§8.1) =================================================================== */

/* The part of `n` that is nearest to `at` (local). False: it has none, look at what is in it and around it. */
static LNV_UITOUCH_NOINLINE_ bool lnv_uitouch_part_(const LnvUi *ui, const LnvUiNode_ *n, LnvVec2 at, LnvUiTouchPart_ *out)
{
    const LnvUiClassEntry_ *cls = lnv_uireg_class_by_slot_(ui, n->class_slot);
    out->rect = lnv_rect(0.0f, 0.0f, n->layout.bounds.w, n->layout.bounds.h);
    out->axes = 0u;
    if (cls != NULL && cls->resolved_cb.touch_drag != NULL) {
        LnvWidgetSelf self;
        lnv_ui_self_(ui, n, cls, LNV_UI_CB_(touch_drag), &self);
        lnv_ui_begin_read_only_(ui->self_mut);
        out->axes = cls->resolved_cb.touch_drag(&self, at) & (LNV_UITOUCH_X_ | LNV_UITOUCH_Y_);
        lnv_ui_end_read_only_(ui->self_mut);
        if (out->axes != 0u) return true;
    }
    if (cls != NULL && cls->touch_part != NULL) {
        if (cls->touch_part(ui, n, at, out)) return true;
        out->rect = lnv_rect(0.0f, 0.0f, n->layout.bounds.w, n->layout.bounds.h);
        out->axes = 0u;
    } else if (cls != NULL && cls->resolved_cb.event != NULL) {
        return true;
    }
    return lnv_uiev_hears_(ui, n, LNV_UITOUCH_PRESSES_, true);
}

static float lnv_uitouch_beside_(float at, float from, float size)
{
    return at < from ? from - at : (at > from + size ? at - (from + size) : 0.0f);
}

static LNV_UITOUCH_NOINLINE_ float lnv_uitouch_dist_(LnvRect r, LnvVec2 at)
{
    const float dx = lnv_uitouch_beside_(at.x, r.x, r.w), dy = lnv_uitouch_beside_(at.y, r.y, r.h);
    return sqrtf(dx * dx + dy * dy);
}

void lnv_uitouch_nearer_(LnvRect rect, uint32_t axes, LnvVec2 at, bool *io_found, LnvUiTouchPart_ *out)
{
    if (!(rect.w > 0.0f) || !(rect.h > 0.0f) || (*io_found && !(lnv_uitouch_dist_(rect, at) < lnv_uitouch_dist_(out->rect, at)))) {
        return;
    }
    out->rect = rect;
    out->axes = axes;
    *io_found = true;
}

bool lnv_uitouch_no_part_(const LnvUi *ui, const LnvUiNode_ *n, LnvVec2 at, LnvUiTouchPart_ *out)
{
    LNV_UNUSED(ui);
    LNV_UNUSED(n);
    LNV_UNUSED(at);
    LNV_UNUSED(out);
    return false;
}

bool lnv_uitouch_part_x_(const LnvUi *ui, const LnvUiNode_ *n, LnvVec2 at, LnvUiTouchPart_ *out)
{
    LNV_UNUSED(ui);
    LNV_UNUSED(n);
    LNV_UNUSED(at);
    out->axes = LNV_UITOUCH_X_;
    return true;
}

typedef struct LnvUiTouchAim_ {
    LnvViewportId viewport;
    LnvVec2 from;    /* the finger, in the viewport */
    float best;      /* distance of the nearest one so far */
    LnvNode hit;     /* id 0: none so far */
    LnvVec2 at;      /* where the finger would touch it, in the viewport */
    bool blocked;    /* the finger is on a control that is disabled */
} LnvUiTouchAim_;

/* Is the finger, at `local`, in the zone around `rect` of `n`, nearer than to anything so far, and is the nearest point of
 * that there to be touched? What counts is how large all that is seen. */
static void lnv_uitouch_take_aim_(LnvUi *ui, const LnvUiNode_ *n, LnvRect rect, LnvVec2 local, LnvUiTouchAim_ *aim)
{
    const float ix = fminf(0.5f, rect.w * 0.5f), iy = fminf(0.5f, rect.h * 0.5f); /* not on the edge itself */
    LnvVec2 here = aim->from, o, x, y, d, at;
    LnvNode hit;
    float det, sx, sy, dx, dy, dist;
    int i;
    /* The way back from the node to the viewport: for affine transforms three points say everything. */
    o = lnv_uiev_vp_to_local_(ui, n, here);
    x = lnv_uitouch_sub_(lnv_uiev_vp_to_local_(ui, n, lnv_vec2(here.x + 1.0f, here.y)), o);
    y = lnv_uitouch_sub_(lnv_uiev_vp_to_local_(ui, n, lnv_vec2(here.x, here.y + 1.0f)), o);
    det = x.x * y.y - y.x * x.y;
    if (!(fabsf(det) > 1e-6f)) return;
    sx = sqrtf(x.y * x.y + y.y * y.y) / fabsf(det); /* DIP of the viewport for one of `n` */
    sy = sqrtf(x.x * x.x + y.x * y.x) / fabsf(det);
    dx = lnv_uitouch_beside_(local.x, rect.x, rect.w) * sx;
    dy = lnv_uitouch_beside_(local.y, rect.y, rect.h) * sy;
    dist = sqrtf(dx * dx + dy * dy);
    if (dx > fmaxf(0.0f, (LNV_UITOUCH_ZONE_ - rect.w * sx) * 0.5f) || dy > fmaxf(0.0f, (LNV_UITOUCH_ZONE_ - rect.h * sy) * 0.5f) ||
        !(dist <= aim->best)) {
        return;
    }
    d.x = fminf(fmaxf(local.x, rect.x + ix), rect.x + rect.w - ix);
    d.y = fminf(fmaxf(local.y, rect.y + iy), rect.y + rect.h - iy);
    at = here;
    for (i = 0; i < 6; ++i) {
        const LnvVec2 left = lnv_uitouch_sub_(d, o);
        if (fabsf(left.x) + fabsf(left.y) < 0.01f || !(fabsf(det) > 1e-6f)) break;
        at.x += (left.x * y.y - y.x * left.y) / det;
        at.y += (x.x * left.y - x.y * left.x) / det;
        o = lnv_uiev_vp_to_local_(ui, n, at);
        if (fabsf(d.x - o.x) + fabsf(d.y - o.y) < 0.01f) break;   /* without perspective always after the first step */
        x = lnv_uitouch_sub_(lnv_uiev_vp_to_local_(ui, n, lnv_vec2(at.x + 1.0f, at.y)), o);
        y = lnv_uitouch_sub_(lnv_uiev_vp_to_local_(ui, n, lnv_vec2(at.x, at.y + 1.0f)), o);
        det = x.x * y.y - y.x * x.y;
    }
    hit = lnv_uiev_hit_test_viewport_(ui, aim->viewport, at);
    if (hit.id == 0u || !lnv_uiev_is_ancestor_ext_(ui, n->self_handle, hit)) return; /* cut off, or below something else */
    aim->best = dist;
    aim->hit = hit;
    aim->at = at;
}

/* In the order in which nodes are drawn, so that of two at the same distance the upper one stays. */
static void lnv_uitouch_look_(LnvUi *ui, const LnvUiNode_ *n, LnvVec2 parent_pt, LnvUiTouchAim_ *aim)
{
    const LnvNode nh = n->self_handle;
    const LnvUiClassEntry_ *cls = lnv_uireg_class_by_slot_(ui, n->class_slot);
    const LnvUiClassHooks_ *hooks = cls != NULL ? cls->hooks : NULL;
    LnvUiTouchPart_ part;
    LnvVec2 at, inner;
    LnvRect area;
    bool in_box, more = false;
    int64_t z = 0;
    uint32_t doc = 0u;
    LnvNode ch;

    if (aim->blocked || !n->layout.has_arranged || n->layout_cache.visibility != 0u ||
        (n->flags & LNV_UI_NODE_FLAG_HIDDEN_BY_PARENT) != 0u || !lnv_uiev_inv_transform_pt_(ui, n, parent_pt, &at)) {
        return;
    }
    in_box = at.x >= 0.0f && at.y >= 0.0f && at.x < n->layout.bounds.w && at.y < n->layout.bounds.h;
    if ((n->layout_cache.flags & LNV_UI_HOT_FLAG_ENABLED) == 0u || (n->states & LNV_STATE_DISABLED) != 0u) {
        if (in_box && lnv_uitouch_part_(ui, n, at, &part)) aim->blocked = true; /* it is what was meant */
        return;
    }
    if (((n->layout_cache.flags & LNV_UI_HOT_FLAG_CLIP) != 0u || (hooks != NULL && hooks->clips_children)) && !in_box) return;
    if (lnv_uitouch_part_(ui, n, at, &part) && part.rect.w > 0.0f && part.rect.h > 0.0f) {
        n = lnv_ui_get_node_(ui, nh);
        if (n == NULL) return;
        lnv_uitouch_take_aim_(ui, n, part.rect, at, aim);
    }
    n = lnv_ui_get_node_(ui, nh);
    if (n == NULL) return;
    cls = lnv_uireg_class_by_slot_(ui, n->class_slot);
    hooks = cls != NULL ? cls->hooks : NULL;
    if (hooks != NULL && hooks->child_area != NULL && hooks->child_area(ui, n, &area) &&
        !(at.x >= area.x && at.y >= area.y && at.x < area.x + area.w && at.y < area.y + area.h)) {
        return;
    }
    if (!lnv_uiev_to_children_(ui, n, cls, at, &inner)) return;
    ch = n->first_child;
    for (;;) {
        const LnvUiNode_ *cn = (n->flags & LNV_UI_NODE_FLAG_NONZERO_Z_CHILD) != 0u
                                   ? lnv_uiev_next_zchild_(ui, n, false, more, z, doc, &z, &doc)
                                   : lnv_ui_get_node_(ui, ch);
        if (cn == NULL) break;
        more = true;
        ch = cn->next_sibling;
        if ((cn->flags & LNV_UI_NODE_FLAG_VIEWPORT_ROOT) == 0u) lnv_uitouch_look_(ui, cn, inner, aim);
    }
}

/* `hit` is what is under the finger. If that is not a control, but there is a small one next to it, what the finger would touch
 * there, and *io_pt moves to it. */
static LnvNode lnv_uitouch_aim_(LnvUi *ui, LnvViewportId viewport, LnvNode hit, LnvVec2 *io_pt)
{
    LnvUiTouchAim_ aim;
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, hit), *top = n;
    LnvUiTouchPart_ part;
    LnvVec2 pt = *io_pt, local;
    uint32_t guard = 0u;

    while (top != NULL && top->parent.id != 0u && (top->flags & LNV_UI_NODE_FLAG_VIEWPORT_ROOT) == 0u &&
           guard++ <= LNV_UI_MAX_DEPTH + 1u) {
        top = lnv_ui_get_node_(ui, top->parent);
    }
    if (top == NULL) return hit;
    memset(&aim, 0, sizeof(aim));
    for (guard = 0u; n != NULL && guard++ <= LNV_UI_MAX_DEPTH + 1u; n = lnv_ui_get_node_(ui, n->parent)) {
        const LnvNode nh = n->self_handle;
        local = lnv_uiev_vp_to_local_(ui, n, pt);
        if (nh.id == hit.id && lnv_uisb_hit_(ui, n, local)) return hit;
        if (lnv_uitouch_part_(ui, n, local, &part) && lnv_uitouch_dist_(part.rect, local) == 0.0f) return hit;
        n = lnv_ui_get_node_(ui, nh);
        if (n == NULL || n == top) break;
    }
    if (top->self_handle.id == ui->root.id) pt.y -= ui->ime_pan_y;
    aim.viewport = viewport;
    aim.from = *io_pt;
    aim.best = LNV_UITOUCH_ZONE_;
    ui->callback_depth++; /* hit_test of a widget is code of the application: the nodes stay */
    lnv_uitouch_look_(ui, top, pt, &aim);
    ui->callback_depth--;
    lnv_ui_flush_deferred_destroys_(ui);
    if (aim.hit.id == 0u || aim.blocked) return hit;
    *io_pt = aim.at;
    return aim.hit;
}

static LNV_UITOUCH_NOINLINE_ const LnvUiClassHooks_ *lnv_uitouch_scrolls_(const LnvUi *ui, const LnvUiNode_ *n,
                                                                          LnvNode hit, LnvVec2 local)
{
    const LnvUiClassEntry_ *cls = lnv_uireg_class_by_slot_(ui, n->class_slot);
    const LnvUiClassHooks_ *hooks = cls != NULL ? cls->hooks : NULL;
    if (hooks == NULL || hooks->scroll_range == NULL || !n->layout.has_arranged) return NULL;
    if (lnv_ui_kind_(ui, n) == LNV_WIDGET_TAB_VIEW) {
        LnvUiTouchPart_ part;
        if (hit.id != n->self_handle.id || !lnv_uitouch_part_(ui, n, local, &part) ||
            lnv_uitouch_dist_(part.rect, local) != 0.0f) {
            return NULL;
        }
    }
    return hooks;
}

/* ==== A finger comes down ==================================================================== */

static LNV_UITOUCH_NOINLINE_ LnvUiPointerTrack_ *lnv_uitouch_find_(LnvUi *ui, LnvViewportId viewport, uint64_t id)
{
    return lnv_uiev_find_pointer_(ui, viewport, id, false);
}

LNV_UITOUCH_NOINLINE_ bool lnv_uitouch_in_pair_(const LnvUi *ui, const LnvUiPointerTrack_ *tr)
{
    const LnvUiPinch_ *g = &ui->pinch[0];
    return g->target.id != 0u && g->viewport == tr->viewport && (g->ids[0] == tr->pointer_id || g->ids[1] == tr->pointer_id);
}

uint32_t lnv_uitouch_land_(LnvUi *ui, LnvViewportId viewport, uint64_t id, LnvNode *io_hit, LnvVec2 *io_pt, LnvNode *out_held)
{
    LnvUiPointerTrack_ *was = lnv_uitouch_find_(ui, viewport, id);
    LnvNode cur;
    const LnvUiNode_ *n;
    uint32_t guard = 0u, mode = LNV_UITOUCH_TOLD_;
    bool on_bar, told, taken = false;

    if (was != NULL) { /* it was lifted where nobody told us */
        if (was->touch.pan.id != 0u) lnv_uitouch_drop_(ui, &was->touch);
        if (lnv_uitouch_in_pair_(ui, was)) lnv_uitouch_end_pair_(ui, LNV_GESTURE_CANCEL, was->down_time_ns);
    }
    cur = lnv_uitouch_aim_(ui, viewport, *io_hit, io_pt);
    n = lnv_ui_get_node_(ui, cur);
    told = on_bar = n != NULL && lnv_uisb_hit_(ui, n, lnv_uiev_vp_to_local_(ui, n, *io_pt));
    *io_hit = cur;
    out_held->id = 0u;
    while (n != NULL && guard++ <= LNV_UI_MAX_DEPTH + 1u) {
        const LnvUiClassHooks_ *hooks = lnv_uitouch_scrolls_(ui, n, *io_hit, lnv_uiev_vp_to_local_(ui, n, *io_pt));
        const LnvWidgetClassId kind = lnv_ui_kind_(ui, n);
        LnvUiScrollRange_ range;
        uint32_t i;
        cur = n->self_handle;
        memset(&range, 0, sizeof(range));
        if (hooks != NULL) hooks->scroll_range(ui, n, &range);
        if (kind == LNV_WIDGET_TEXT_AREA || kind == LNV_WIDGET_SCROLL_AREA || /* the same whether there is enough to scroll or not */
            range.back[0] + range.forward[0] > LNV_UITOUCH_ROOM_ || range.back[1] + range.forward[1] > LNV_UITOUCH_ROOM_) {
            if (!told) mode = LNV_UITOUCH_WAITS_;
            told = true;
        } else if (!told && (lnv_uitouch_is_custom_(ui, n, false) ||
                             lnv_uiev_hears_(ui, n, LNV_UITOUCH_BIT_(LNV_UI_EVENT_POINTER_DOWN), false))) {
            told = true; /* a canvas: it draws where the finger is, at once */
        }
        for (i = 0u; hooks != NULL && i < LNV_UI_MAX_ACTIVE_POINTERS; ++i) {
            const LnvUiTouchTrack_ *t = &ui->pointers[i].touch;
            if (ui->pointers[i].active && t->mode == LNV_UITOUCH_PANS_ && t->pan.id == cur.id) taken = true;
        }
        if (hooks != NULL && lnv_uiscroll_glides_(ui, cur)) {
            if (out_held->id == 0u && !on_bar && lnv_uiscroll_hold_(ui, cur, lnv_vec2(0.0f, 0.0f))) *out_held = cur;
            else lnv_uiscroll_let_go_(ui, cur, lnv_vec2(0.0f, 0.0f));
        }
        n = lnv_ui_get_node_(ui, n->parent);
    }
    if (on_bar) return LNV_UITOUCH_TOLD_;
    return taken ? LNV_UITOUCH_SPENT_ : out_held->id != 0u ? LNV_UITOUCH_WAITS_ : mode;
}

static LnvNode lnv_uitouch_common_(const LnvUi *ui, LnvNode a, LnvNode b)
{
    uint32_t guard = 0u;
    while (a.id != 0u && guard++ <= LNV_UI_MAX_DEPTH + 1u) {
        const LnvUiNode_ *n = lnv_ui_get_node_(ui, a);
        if (n == NULL) break;
        if (lnv_uiev_is_ancestor_ext_(ui, a, b)) return a;
        a = n->parent;
    }
    a.id = 0u;
    return a;
}

LNV_UITOUCH_NOINLINE_ void lnv_uitouch_drop_(LnvUi *ui, LnvUiTouchTrack_ *t)
{
    LnvNode pan = t->pan;
    t->pan.id = 0u;
    if (t->mode == LNV_UITOUCH_PANS_) t->mode = LNV_UITOUCH_SPENT_;
    if (pan.id != 0u) lnv_uiscroll_let_go_(ui, pan, lnv_vec2(0.0f, 0.0f));
}

void lnv_uitouch_begin_(LnvUi *ui, LnvUiPointerTrack_ *tr, uint32_t mode, LnvNode hit, LnvNode held, LnvVec2 shift, bool on_bar)
{
    LnvUiTouchTrack_ *t = &tr->touch;
    LnvUiPinch_ *g = &ui->pinch[0];
    const bool busy = g->target.id != 0u;
    const bool can_yield = busy && !g->sure && !g->begun[0] && !g->begun[1];
    LnvUiPointerTrack_ *other = NULL;
    LnvNode target = { 0u };
    uint32_t i;
    bool asked = false;

    memset(t, 0, sizeof(*t));
    t->mode = (uint8_t)mode;
    t->alone = true;
    t->caught = held.id != 0u;
    t->hit = hit;
    t->pan = held;
    t->shift = shift;
    t->dismissed = ui->popup_dismiss_anchor;
    lnv_uispeed_add_(&t->speed, tr->down_time_ns, tr->down_pos);
    if (t->caught) tr->long_press_deadline_ns = INT64_MAX;
    if (mode == LNV_UITOUCH_SPENT_) {
        tr->pressed = false;
        tr->capture_node.id = tr->pressed_node.id = 0u;
        tr->long_press_deadline_ns = INT64_MAX;
    }
    if (on_bar) return;

    for (i = 0u; i < LNV_UI_MAX_ACTIVE_POINTERS; ++i) {
        LnvUiPointerTrack_ *o = &ui->pointers[i];
        LnvNode both, cur;
        uint32_t guard = 0u;
        bool o_asked = false, o_may = false;
        if (!o->active || o == tr || o->pointer_type != LNV_POINTER_TOUCH || o->viewport != tr->viewport) continue;
        o->touch.alone = false;
        t->alone = false;
        if (busy && !can_yield) continue;
        if (o->touch.claimed == LNV_UITOUCH_BY_WIDGET_ || lnv_uisb_holds_(ui, o->pointer_id)) continue;
        both = lnv_uitouch_common_(ui, hit, o->touch.hit);
        cur = both;
        while (cur.id != 0u && !o_asked && guard++ <= LNV_UI_MAX_DEPTH + 1u) {
            const LnvUiNode_ *n = lnv_ui_get_node_(ui, cur);
            if (n == NULL) break;
            o_asked = lnv_uiev_hears_(ui, n, LNV_UITOUCH_TWO_, true);
            o_may = o_may || lnv_uitouch_is_custom_(ui, n, true) || lnv_uitouch_pinches_(ui, n) || (ui->zoom != NULL && ui->zoom->hooks->pinches(ui, n));
            cur = n->parent;
        }
        /* An unclaimed, unstarted custom-widget pair yields to a pair with an explicit onPinch/onRotate handler (KI-2151). */
        if (o_asked || (!busy && !asked && o_may)) {
            other = o;
            target = both;
            asked = o_asked;
        }
    }
    if (other == NULL) return;
    g->target = target;
    g->viewport = tr->viewport;
    g->ids[0] = other->pointer_id;
    g->ids[1] = tr->pointer_id;
    g->sure = asked;
    g->fingers = 2u;
    g->begun[0] = g->begun[1] = false;
    g->refused[0] = g->refused[1] = false;
    g->dist = 0.0f; /* the first look says, and where the centre is */
    lnv_uitouch_pinch_(ui, tr->down_time_ns);
    if (asked && other->touch.mode == LNV_UITOUCH_PANS_) lnv_uitouch_drop_(ui, &other->touch);
}

/* ==== What was kept back ===================================================================== */

bool lnv_uitouch_tell_(LnvUi *ui, LnvUiPointerTrack_ *tr)
{
    const LnvViewportId viewport = tr->viewport;
    const uint64_t id = tr->pointer_id;
    const LnvNode hit = tr->capture_node;
    LnvEvent ev;
    if (tr->touch.mode != LNV_UITOUCH_WAITS_) return tr->pressed;
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_POINTER_DOWN;
    ev.timestamp_ns = tr->down_time_ns;
    ev.u.pointer.pointer_type = tr->pointer_type;
    ev.u.pointer.pointer_id = id;
    ev.u.pointer.x = tr->down_pos.x;
    ev.u.pointer.y = tr->down_pos.y;
    ev.u.pointer.button = tr->button;
    ev.u.pointer.buttons = LNV_BUTTON_MASK(tr->button);
    ev.u.pointer.clicks = tr->clicks;
    ev.u.pointer.pressure = tr->touch.pressure;
    ev.u.pointer.mods = tr->mods;
    tr->touch.mode = LNV_UITOUCH_TOLD_;
    ui->popup_dismiss_anchor = lnv_ui_get_node_(ui, tr->touch.dismissed) != NULL ? tr->touch.dismissed : lnv_uitouch_none_;
    lnv_uiev_focus_pressed_(ui, viewport, hit, false);
    if (lnv_ui_get_node_(ui, hit) != NULL) {
        (void)lnv_uiev_dispatch_internal_(ui, hit, LNV_UI_EVENT_POINTER_DOWN, LNV_ROUTING_TUNNEL_BUBBLE, ev.timestamp_ns, true,
                                          lnv_vec2(ev.u.pointer.x, ev.u.pointer.y), &ev, NULL);
    }
    ui->popup_dismiss_anchor.id = 0u;
    tr = lnv_uitouch_find_(ui, viewport, id);
    return tr != NULL && tr->pressed && tr->capture_node.id != 0u;
}

/* The controls let go of the finger: something else has it now. `last`: how far up DRAG_START went; id 0: to the root. */
static LNV_UITOUCH_NOINLINE_ void lnv_uitouch_take_(LnvUi *ui, LnvUiPointerTrack_ *tr, LnvNode last, uint32_t mode,
                                                    const LnvEvent *ev)
{
    const LnvUiPointerTrack_ was = *tr;
    const LnvVec2 pt = was.last_pos;
    LnvDragEventArgs da;
    tr->touch.mode = (uint8_t)mode;
    tr->capture_node.id = 0u;
    tr->pressed = false;
    tr->pressed_node.id = 0u;
    tr->dragging = false;
    tr->long_press_deadline_ns = INT64_MAX;
    if (was.pressed) lnv_uiev_clear_pressed_from_(ui, was.pressed_node);
    da.start = was.down_pos;
    da.current = pt;
    da.delta = lnv_uitouch_sub_(pt, was.down_pos);
    da.pointer_type = was.pointer_type;
    da.pointer_id = was.pointer_id;
    tr->touch.leaving = true;
    lnv_uiev_update_hover_(ui, lnv_uitouch_none_, ev->timestamp_ns, pt, ev);
    if (was.touch.mode == LNV_UITOUCH_TOLD_ && lnv_ui_get_node_(ui, was.capture_node) != NULL) {
        LnvEvent cancel = *ev;
        cancel.type = LNV_EVENT_POINTER_CANCEL;
        (void)lnv_uiev_dispatch_internal_(ui, was.capture_node, LNV_UI_EVENT_POINTER_CANCEL, LNV_ROUTING_TUNNEL_BUBBLE,
                                          ev->timestamp_ns, true, pt, &cancel, NULL);
    }
    if (was.dragging && lnv_ui_get_node_(ui, was.capture_node) != NULL) {
        (void)lnv_uiev_dispatch_up_to_(ui, was.capture_node, last, LNV_UI_EVENT_DRAG_END, LNV_ROUTING_BUBBLE, ev->timestamp_ns,
                                       true, pt, ev, &da);
    }
    tr = lnv_uitouch_find_(ui, was.viewport, was.pointer_id);
    if (tr != NULL) tr->touch.leaving = false;
}

/* ==== Whose drag it is (§8.2) ================================================================ */

typedef struct LnvUiTouchOwner_ {
    LnvNode pan;     /* what scrolls; id 0: nothing does */
    int axis;        /* 0 x, 1 y, in `pan`; 2: both */
    uint32_t by;     /* LNV_UITOUCH_BY_*: who else has it */
} LnvUiTouchOwner_;

/* From `from` to `to` on the longer axis of `n`; positive = towards the end of its content. */
static double lnv_uitouch_along_(const LnvUi *ui, const LnvUiNode_ *n, LnvVec2 from, LnvVec2 to, int *io_axis)
{
    const LnvVec2 d = lnv_uitouch_sub_(lnv_uiev_vp_to_local_(ui, n, to), lnv_uiev_vp_to_local_(ui, n, from));
    const LnvUiClassEntry_ *cls = lnv_uireg_class_by_slot_(ui, n->class_slot);
    double by;
    if (*io_axis < 0) *io_axis = fabsf(d.x) >= fabsf(d.y) ? 0 : 1;
    by = -(double)(*io_axis == 0 ? d.x : d.y);
    if (*io_axis == 0 && cls != NULL && cls->hooks != NULL) {
        if (cls->hooks->scroll_bars != NULL) {
            LnvUiScrollBars_ bars;
            memset(&bars, 0, sizeof(bars));
            cls->hooks->scroll_bars(ui, n, &bars);
            if (bars.from_end[0]) by = -by;
        } else if (cls->hooks->scroll_range != NULL) {
            LnvUiScrollRange_ range;
            memset(&range, 0, sizeof(range));
            cls->hooks->scroll_range(ui, n, &range);
            if (range.from_right) by = -by;
        }
    }
    return isfinite(by) ? by : 0.0;
}

static LnvUiTouchOwner_ lnv_uitouch_owner_(const LnvUi *ui, const LnvUiPointerTrack_ *tr, LnvVec2 pt)
{
    LnvUiTouchOwner_ none, fits;
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, tr->capture_node);
    LnvVec2 down = tr->down_pos;
    uint32_t guard = 0u;
    memset(&none, 0, sizeof(none));
    fits = none;
    if (tr->held && n != NULL) { /* a widget of our own says below what it wants, and so does a class that extends it */
        const LnvUiClassEntry_ *cls = lnv_uireg_class_by_slot_(ui, n->class_slot);
        if (cls != NULL && (cls->kind >= LNV_UI_CUSTOM_ID_FIRST || cls->kind == LNV_WIDGET_SCROLL_VIEW ||
                            cls->kind == LNV_WIDGET_SCROLL_AREA || cls->resolved_cb.event == NULL)) {
            none.by = LNV_UITOUCH_BY_APP_;
            return none;
        }
    }
    n = lnv_ui_get_node_(ui, tr->touch.hit);
    while (n != NULL && guard++ <= LNV_UI_MAX_DEPTH + 1u) {
        const LnvNode nh = n->self_handle;
        const LnvVec2 local = lnv_uiev_vp_to_local_(ui, n, down);
        const LnvUiClassHooks_ *hooks;
        LnvUiTouchPart_ part;
        int axis = -1;
        const double by = lnv_uitouch_along_(ui, n, tr->down_pos, pt, &axis);
        if (lnv_uitouch_part_(ui, n, local, &part) && part.axes != 0u && lnv_uitouch_dist_(part.rect, local) == 0.0f) {
            none.by = LNV_UITOUCH_BY_WIDGET_; /* it follows the finger, if nothing else does */
            if ((part.axes & (1u << axis)) != 0u) return none;
        }
        n = lnv_ui_get_node_(ui, nh);
        if (n == NULL) break;
        hooks = lnv_uitouch_scrolls_(ui, n, tr->touch.hit, local);
        if (hooks != NULL) {
            LnvUiScrollRange_ range;
            const LnvVec2 over = lnv_uiscroll_over_(ui, n->self_handle);
            memset(&range, 0, sizeof(range));
            hooks->scroll_range(ui, n, &range);
            if (range.back[axis] + range.forward[axis] > LNV_UITOUCH_ROOM_) {
                LnvUiTouchOwner_ this_one = none;
                this_one.pan = n->self_handle;
                this_one.axis = range.slants ? 2 : axis;
                if ((by > 0.0 ? range.forward[axis] : range.back[axis]) > LNV_UITOUCH_ROOM_ ||
                    (axis == 0 ? over.x : over.y) != 0.0f) {
                    return this_one;
                }
                if (!range.no_bounce && fits.pan.id == 0u) fits = this_one; /* at its end: it can only be pulled over that */
            }
        }
        n = lnv_ui_get_node_(ui, n->parent);
    }
    return fits.pan.id != 0u ? fits : none;
}

/* The same for the axes that `t` moves. */
static LnvVec2 lnv_uitouch_way_(const LnvUi *ui, const LnvUiNode_ *n, const LnvUiTouchTrack_ *t, LnvVec2 from, LnvVec2 to)
{
    int x = 0, y = 1;
    return lnv_vec2(t->axis != 1u ? (float)lnv_uitouch_along_(ui, n, from, to, &x) : 0.0f,
                    t->axis != 0u ? (float)lnv_uitouch_along_(ui, n, from, to, &y) : 0.0f);
}

static void lnv_uitouch_pan_(LnvUi *ui, LnvUiTouchTrack_ *t, LnvVec2 from, LnvVec2 to)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, t->pan);
    LnvVec2 by;
    if (n == NULL) {
        lnv_uitouch_drop_(ui, t);
        return;
    }
    by = lnv_uitouch_way_(ui, n, t, from, to);
    if (by.x != 0.0f || by.y != 0.0f) (void)lnv_uiscroll_hold_(ui, t->pan, by);
}

/* The finger has left the place where it came down. */
static void lnv_uitouch_decide_(LnvUi *ui, LnvUiPointerTrack_ *tr, const LnvEvent *ev, float dist, float slop)
{
    const LnvViewportId viewport = tr->viewport;
    const uint64_t id = tr->pointer_id;
    const LnvVec2 pt = lnv_vec2(ev->u.pointer.x, ev->u.pointer.y), d = lnv_uitouch_sub_(pt, tr->down_pos);
    const LnvUiTouchOwner_ to = lnv_uitouch_owner_(ui, tr, pt);
    LnvDragEventArgs da;
    LnvVec2 from;
    bool kept;
    uint32_t i;

    tr = lnv_uitouch_find_(ui, viewport, id);
    if (tr == NULL || !tr->pressed) return;

    if (to.pan.id == 0u && to.by == LNV_UITOUCH_BY_WIDGET_) {
        if (!lnv_uitouch_tell_(ui, tr)) return;
        tr = lnv_uitouch_find_(ui, viewport, id);
        if (tr == NULL) return;
    }
    tr->touch.claimed = to.pan.id == 0u ? (uint8_t)to.by : 0u;
    tr->dragging = true;
    tr->long_press_deadline_ns = INT64_MAX;
    da.start = tr->down_pos;
    da.current = pt;
    da.delta = d;
    da.pointer_type = tr->pointer_type;
    da.pointer_id = id;
    kept = lnv_uiev_dispatch_up_to_(ui, tr->capture_node, to.pan, LNV_UI_EVENT_DRAG_START, LNV_ROUTING_BUBBLE, ev->timestamp_ns,
                                    true, pt, ev, &da);
    tr = lnv_uitouch_find_(ui, viewport, id);
    if (tr == NULL || !tr->pressed || !tr->dragging) return; /* released, or a handler has begun to drag something with it */
    if (!kept && to.pan.id != 0u && lnv_ui_get_node_(ui, to.pan) != NULL) {
        uint32_t mode = LNV_UITOUCH_PANS_;
        for (i = 0u; i < LNV_UI_MAX_ACTIVE_POINTERS; ++i) { /* one finger for each */
            const LnvUiTouchTrack_ *o = &ui->pointers[i].touch;
            if (ui->pointers[i].active && o->mode == LNV_UITOUCH_PANS_ && o->pan.id == to.pan.id) mode = LNV_UITOUCH_SPENT_;
        }
        if (tr->touch.pan.id != to.pan.id) lnv_uitouch_drop_(ui, &tr->touch);
        if (mode == LNV_UITOUCH_PANS_) {
            tr->touch.pan = to.pan;
            tr->touch.axis = (uint8_t)to.axis;
            from = lnv_vec2(tr->down_pos.x + d.x * slop / dist, tr->down_pos.y + d.y * slop / dist);
            lnv_uitouch_pan_(ui, &tr->touch, from, pt); /* without what it took to be sure */
        }
        lnv_uitouch_take_(ui, tr, to.pan, mode, ev);
        return;
    }
    if (tr->touch.pan.id != 0u) lnv_uitouch_drop_(ui, &tr->touch); /* it had stopped that, and does something else now */
    if (kept) tr->touch.claimed = LNV_UITOUCH_BY_APP_;
    if (tr->touch.mode == LNV_UITOUCH_TOLD_) {
        (void)lnv_uiev_dispatch_internal_(ui, tr->capture_node, LNV_UI_EVENT_POINTER_MOVE, LNV_ROUTING_TUNNEL_BUBBLE,
                                          ev->timestamp_ns, true, pt, ev, NULL);
    }
}

bool lnv_uitouch_move_(LnvUi *ui, LnvUiPointerTrack_ *tr, const LnvEvent *ev)
{
    LnvUiTouchTrack_ *t = &tr->touch;
    const LnvVec2 pt = lnv_vec2(ev->u.pointer.x, ev->u.pointer.y), d = lnv_uitouch_sub_(pt, tr->down_pos), was = tr->last_pos;
    const float dist = sqrtf(d.x * d.x + d.y * d.y);
    if (!isfinite(dist)) return true;
    lnv_uispeed_add_(&t->speed, ev->timestamp_ns, pt);
    /* Something is dragged by now, with another finger or the mouse: that scrolls at the edges, and only that. */
    if (t->mode == LNV_UITOUCH_PANS_ && ui->drag != NULL && ui->drag->has_pointer) lnv_uitouch_drop_(ui, t);
    if (t->mode == LNV_UITOUCH_PANS_ || t->mode == LNV_UITOUCH_SPENT_) {
        tr->last_pos = pt;
        if (t->mode == LNV_UITOUCH_PANS_) lnv_uitouch_pan_(ui, t, was, pt);
        return true;
    }
    if (!tr->pressed || tr->capture_node.id == 0u) return false;
    if (!tr->dragging && !tr->long_handled && !(ui->pinch[0].sure && lnv_uitouch_in_pair_(ui, tr))) {
        const float slop = lnv_uiev_drag_threshold_(ui, LNV_POINTER_TOUCH);
        if (dist > slop) {
            tr->last_pos = pt;
            lnv_uitouch_decide_(ui, tr, ev, dist, slop);
            return true;
        }
    }
    if (t->mode == LNV_UITOUCH_TOLD_) {
        if (tr->dragging || tr->long_handled || !lnv_uitouch_in_pair_(ui, tr)) return false;
        tr->last_pos = pt;
        (void)lnv_uiev_dispatch_internal_(ui, tr->capture_node, LNV_UI_EVENT_POINTER_MOVE, LNV_ROUTING_TUNNEL_BUBBLE,
                                          ev->timestamp_ns, true, pt, ev, NULL);
        return true;
    }
    tr->last_pos = pt;
    if (tr->dragging) {
        LnvDragEventArgs da;
        da.start = tr->down_pos;
        da.current = pt;
        da.delta = d;
        da.pointer_type = tr->pointer_type;
        da.pointer_id = tr->pointer_id;
        (void)lnv_uiev_dispatch_internal_(ui, tr->capture_node, LNV_UI_EVENT_DRAG_MOVE, LNV_ROUTING_BUBBLE, ev->timestamp_ns, true,
                                          pt, ev, &da);
    }
    return true;
}

void lnv_uitouch_keep_(LnvUi *ui, uint64_t id)
{
    uint32_t i;
    for (i = 0u; i < LNV_UI_MAX_ACTIVE_POINTERS; ++i) {
        LnvUiPointerTrack_ *tr = &ui->pointers[i];
        if (tr->active && tr->pointer_id == id && tr->pointer_type == LNV_POINTER_TOUCH) tr->long_handled = true;
    }
}

/* ==== The finger is lifted =================================================================== */

/* The way of `tr` was a swipe. */
static bool lnv_uitouch_swiped_(const LnvUiPointerTrack_ *tr, LnvSwipeEventArgs *out)
{
    const LnvVec2 d = lnv_uitouch_sub_(tr->last_pos, tr->down_pos), v = lnv_uispeed_now_(&tr->touch.speed);
    const float ax = fabsf(d.x), ay = fabsf(d.y), along = fmaxf(ax, ay);
    const bool flat = ax >= ay;
    if (!tr->dragging || !tr->touch.alone || tr->touch.claimed != 0u || tr->long_pressed ||
        !(sqrtf(ax * ax + ay * ay) >= LNV_UITOUCH_SWIPE_DIP_) || !(along >= LNV_UITOUCH_SWIPE_SHARE_ * (ax + ay)) ||
        !(sqrtf(v.x * v.x + v.y * v.y) >= LNV_UITOUCH_SWIPE_SPEED_) || !((flat ? v.x * d.x : v.y * d.y) > 0.0f) ||
        lnv_uitouch_ms_(tr->down_time_ns, tr->touch.speed.samples[tr->touch.speed.count - 1u].time_ns) > LNV_UITOUCH_SWIPE_MS_) {
        return false;
    }
    out->direction = flat ? (d.x < 0.0f ? LNV_SWIPE_LEFT : LNV_SWIPE_RIGHT) : (d.y < 0.0f ? LNV_SWIPE_UP : LNV_SWIPE_DOWN);
    out->finger_count = 1u;
    out->center = tr->last_pos;
    out->velocity = v;
    return true;
}

bool lnv_uitouch_up_(LnvUi *ui, LnvViewportId viewport, LnvEvent *ev, LnvSwipeEventArgs *out_swipe)
{
    const uint64_t id = ev->u.pointer.pointer_id;
    LnvUiPointerTrack_ *tr = lnv_uitouch_find_(ui, viewport, id);
    LnvUiTouchTrack_ *t;
    out_swipe->direction = LNV_SWIPE_NONE;
    if (tr == NULL) return false;
    if (tr->touch.mode != LNV_UITOUCH_TOLD_ && (ev->u.pointer.x != tr->last_pos.x || ev->u.pointer.y != tr->last_pos.y)) {
        LnvEvent move = *ev; /* the last bit of the way may come with this event only */
        move.type = LNV_EVENT_POINTER_MOVE;
        (void)lnv_uitouch_move_(ui, tr, &move);
        tr = lnv_uitouch_find_(ui, viewport, id);
        if (tr == NULL) return true;
    }
    if (lnv_uitouch_in_pair_(ui, tr)) {
        lnv_uitouch_end_pair_(ui, LNV_GESTURE_END, ev->timestamp_ns);
        tr = lnv_uitouch_find_(ui, viewport, id);
        if (tr == NULL) return true;
    }
    t = &tr->touch;
    lnv_uispeed_add_(&t->speed, ev->timestamp_ns, tr->last_pos);
    if (t->mode == LNV_UITOUCH_PANS_) {
        const LnvUiNode_ *n = lnv_ui_get_node_(ui, t->pan);
        const LnvNode pan = t->pan;
        if (n != NULL) {
            LnvVec2 by = lnv_uitouch_way_(ui, n, t, lnv_vec2(0.0f, 0.0f), lnv_uispeed_now_(&t->speed));
            by.x = fminf(fmaxf(by.x, -LNV_UITOUCH_SPEED_MAX_), LNV_UITOUCH_SPEED_MAX_);
            by.y = fminf(fmaxf(by.y, -LNV_UITOUCH_SPEED_MAX_), LNV_UITOUCH_SPEED_MAX_);
            t->pan.id = 0u;
            lnv_uiscroll_let_go_(ui, pan, by);
        }
    }
    if (t->mode == LNV_UITOUCH_PANS_ || t->mode == LNV_UITOUCH_SPENT_ || (t->caught && !tr->dragging)) {
        lnv_uiev_clear_pointer_(ui, tr);
        return true;
    }
    if (tr->pressed && !tr->dragging && (t->mode == LNV_UITOUCH_WAITS_ || t->shift.x != 0.0f || t->shift.y != 0.0f)) {
        ev->u.pointer.x = tr->down_pos.x; /* a tap is where it began */
        ev->u.pointer.y = tr->down_pos.y;
        if (t->mode == LNV_UITOUCH_WAITS_) (void)lnv_uitouch_tell_(ui, tr);
        return false;
    }
    if (!lnv_uitouch_swiped_(tr, out_swipe)) out_swipe->direction = LNV_SWIPE_NONE;
    return false;
}

/* ==== Two fingers (§8.3) ===================================================================== */

/* PINCH (0) or ROTATE (1) for what `g` says now. */
static bool lnv_uitouch_send_(LnvUi *ui, const LnvUiPinch_ *g, int which, LnvGesturePhase phase, float by, int64_t time_ns,
                              const LnvEvent *ev)
{
    LnvPinchEventArgs pinch;
    LnvRotateEventArgs turn;
    pinch.phase = turn.phase = phase;
    pinch.finger_count = turn.finger_count = g->fingers;
    pinch.center = turn.center = g->center;
    pinch.scale = by;
    pinch.total_scale = g->scale;
    turn.rotation_rad = by;
    turn.total_rad = g->turn;
    return lnv_uiev_dispatch_internal_(ui, g->target, which == 0 ? LNV_UI_EVENT_PINCH : LNV_UI_EVENT_ROTATE,
                                       LNV_ROUTING_TUNNEL_BUBBLE, time_ns, true, g->center, ev,
                                       which == 0 ? (const void *)&pinch : (const void *)&turn);
}

/* END or CANCEL for whatever has begun. */
static LNV_UITOUCH_NOINLINE_ void lnv_uitouch_finish_(LnvUi *ui, LnvUiPinch_ *g, LnvGesturePhase phase, int64_t time_ns,
                                                      const LnvEvent *ev)
{
    int i;
    for (i = 0; i < 2; ++i) {
        const LnvUiPinch_ now = *g;
        if (!g->begun[i]) continue;
        g->begun[i] = false;
        if (!g->begun[0] && !g->begun[1]) {
            g->target.id = 0u;
            g->refused[0] = g->refused[1] = false;
        }
        (void)lnv_uitouch_send_(ui, &now, i, phase, i == 0 ? 1.0f : 0.0f, time_ns, ev);
    }
    if (!g->begun[0] && !g->begun[1]) {
        g->target.id = 0u;
        g->refused[0] = g->refused[1] = false;
    }
}

/* The fingers do nothing but the gesture. */
static LNV_UITOUCH_NOINLINE_ void lnv_uitouch_yield_(LnvUi *ui, int64_t time_ns)
{
    const LnvUiPinch_ g = ui->pinch[0];
    int i;
    for (i = 0; i < 2; ++i) {
        LnvUiPointerTrack_ *tr = lnv_uitouch_find_(ui, g.viewport, g.ids[i]);
        LnvEvent ev;
        if (tr == NULL) continue;
        if (tr->touch.pan.id != 0u) lnv_uitouch_drop_(ui, &tr->touch);
        if (tr->touch.mode == LNV_UITOUCH_SPENT_) continue;
        memset(&ev, 0, sizeof(ev));
        ev.type = LNV_EVENT_POINTER_CANCEL;
        ev.timestamp_ns = time_ns;
        ev.u.pointer.pointer_type = LNV_POINTER_TOUCH;
        ev.u.pointer.pointer_id = tr->pointer_id;
        ev.u.pointer.x = tr->last_pos.x;
        ev.u.pointer.y = tr->last_pos.y;
        lnv_uitouch_take_(ui, tr, lnv_uitouch_none_, LNV_UITOUCH_SPENT_, &ev);
    }
}

LNV_UITOUCH_NOINLINE_ void lnv_uitouch_pinch_(LnvUi *ui, int64_t time_ns)
{
    LnvUiPinch_ *g = &ui->pinch[0];
    const LnvUiPointerTrack_ *a, *b;
    LnvVec2 d, center;
    float dist, angle, by[2];
    bool moved;
    int i;
    if (g->target.id == 0u) return;
    a = lnv_uitouch_find_(ui, g->viewport, g->ids[0]);
    b = lnv_uitouch_find_(ui, g->viewport, g->ids[1]);
    if (a == NULL || b == NULL) { /* released by the application, or gone with a window */
        lnv_uitouch_finish_(ui, g, LNV_GESTURE_CANCEL, time_ns, NULL);
        return;
    }
    d = lnv_uitouch_sub_(b->last_pos, a->last_pos);
    dist = fmaxf(1.0f, sqrtf(d.x * d.x + d.y * d.y));
    angle = atan2f(-d.y, d.x);
    center = lnv_vec2((a->last_pos.x + b->last_pos.x) * 0.5f, (a->last_pos.y + b->last_pos.y) * 0.5f);
    if (g->dist == 0.0f) {
        g->dist = dist;
        g->angle = angle;
    }
    moved = center.x != g->center.x || center.y != g->center.y;
    g->center = center;
    by[0] = dist / g->dist;
    by[1] = remainderf(angle - g->angle, 6.2831853f);
    for (i = 0; i < 2 && g->target.id != 0u; ++i) {
        LnvGesturePhase phase = LNV_GESTURE_UPDATE;
        float now = by[i];
        bool handled;
        if (g->refused[i]) continue;
        if (!g->begun[i]) {
            if (i == 0 ? !(fabsf(dist - g->dist) > LNV_UITOUCH_PINCH_DIP_ || fabsf(now - 1.0f) > LNV_UITOUCH_PINCH_SCALE_)
                       : !(fabsf(now) > LNV_UITOUCH_ROTATE_RAD_)) {
                continue;
            }
            g->begun[i] = true;
            g->scale = i == 0 ? 1.0f : g->scale;
            g->turn = i == 1 ? 0.0f : g->turn;
            now = i == 0 ? 1.0f : 0.0f; /* it starts from here: nothing jumps by what it took to be sure */
            phase = LNV_GESTURE_BEGIN;
        } else if (!moved && now == (i == 0 ? 1.0f : 0.0f)) {
            continue;
        }
        if (i == 0) {
            g->dist = dist;
            g->scale *= now;
        } else {
            g->angle = angle;
            g->turn += now;
        }
        if (phase == LNV_GESTURE_BEGIN && g->sure && !g->begun[1 - i]) {
            lnv_uitouch_yield_(ui, time_ns);
            if (g->target.id == 0u) return;
        }
        handled = lnv_uitouch_send_(ui, g, i, phase, now, time_ns, NULL);
        if (phase == LNV_GESTURE_BEGIN && !g->sure) { /* only a widget of the application might have wanted it */
            if (!handled) {
                g->begun[i] = false;
                g->refused[i] = true;
                if (!g->begun[1 - i] && g->refused[1 - i]) g->target.id = 0u;
            } else if (g->target.id != 0u) {
                g->sure = true;
                lnv_uitouch_yield_(ui, time_ns);
            }
        }
    }
}

void lnv_uitouch_end_pair_(LnvUi *ui, LnvGesturePhase phase, int64_t time_ns)
{
    LnvUiPinch_ *g = &ui->pinch[0];
    int i;
    if (phase == LNV_GESTURE_END) lnv_uitouch_pinch_(ui, time_ns);
    if (g->target.id == 0u) return;
    for (i = 0; i < 2; ++i) { /* one that has gone somewhere without a gesture does not start to scroll from there */
        LnvUiPointerTrack_ *tr = lnv_uitouch_find_(ui, g->viewport, g->ids[i]);
        const float slop = lnv_uiev_drag_threshold_(ui, LNV_POINTER_TOUCH);
        LnvVec2 d;
        if (tr == NULL || !g->sure || tr->touch.mode != LNV_UITOUCH_WAITS_) continue;
        d = lnv_uitouch_sub_(tr->last_pos, tr->down_pos);
        if (d.x * d.x + d.y * d.y > slop * slop) {
            lnv_uitouch_drop_(ui, &tr->touch);
            tr->touch.caught = true;
        }
    }
    lnv_uitouch_finish_(ui, g, phase, time_ns, NULL);
}

/* What the system has recognized on a touchpad. */
void lnv_uitouch_gesture_(LnvUi *ui, LnvViewportId viewport, const LnvEvent *ev)
{
    LnvUiPinch_ *g = &ui->pinch[1];
    const LnvGestureEventData *e = &ev->u.gesture;
    const LnvVec2 at = lnv_vec2(e->center_x, e->center_y);
    const int i = ev->type == LNV_EVENT_GESTURE_PINCH ? 0 : 1;
    float by = i == 0 ? e->scale : e->rotation_rad;
    LnvGesturePhase phase = e->phase;
    if (!isfinite(at.x) || !isfinite(at.y)) return;
    if (ev->type == LNV_EVENT_GESTURE_SWIPE) {
        LnvSwipeEventArgs sw;
        sw.direction = e->direction;
        sw.finger_count = e->finger_count;
        sw.center = at;
        sw.velocity = lnv_vec2(isfinite(e->velocity_x) ? e->velocity_x : 0.0f, isfinite(e->velocity_y) ? e->velocity_y : 0.0f);
        if (sw.direction == LNV_SWIPE_NONE || sw.direction > LNV_SWIPE_DOWN) return;
        (void)lnv_uiev_dispatch_internal_(ui, lnv_uiev_hit_test_viewport_(ui, viewport, at), LNV_UI_EVENT_SWIPE,
                                          LNV_ROUTING_TUNNEL_BUBBLE, ev->timestamp_ns, true, at, ev, &sw);
        return;
    }
    if (phase >= LNV_GESTURE_END) {
        if (g->begun[i] && phase <= LNV_GESTURE_CANCEL) {
            const LnvUiPinch_ now = *g;
            g->begun[i] = false;
            if (!g->begun[1 - i]) g->target.id = 0u;
            (void)lnv_uitouch_send_(ui, &now, i, phase, i == 0 ? 1.0f : 0.0f, ev->timestamp_ns, ev);
        }
        return;
    }
    if (phase == LNV_GESTURE_BEGIN && (g->begun[i] || (g->target.id != 0u && g->viewport != viewport))) {
        lnv_uitouch_finish_(ui, g, LNV_GESTURE_CANCEL, ev->timestamp_ns, ev); /* nobody has told us of its end */
    }
    if (!g->begun[i]) {
        phase = LNV_GESTURE_BEGIN;
        by = i == 0 ? 1.0f : 0.0f;
        if (g->target.id == 0u) g->target = lnv_uiev_hit_test_viewport_(ui, viewport, at);
        if (g->target.id == 0u) return;
        g->viewport = viewport;
        g->begun[i] = true;
        if (i == 0) g->scale = 1.0f;
        else g->turn = 0.0f;
    }
    {
        const float total = i == 0 ? g->scale * by : g->turn + by;
        if (!isfinite(total) || (i == 0 && !(by > 0.0f && total > 0.0f))) return;
        if (i == 0) g->scale = total;
        else g->turn = total;
    }
    g->center = at;
    g->fingers = e->finger_count;
    (void)lnv_uitouch_send_(ui, g, i, phase, by, ev->timestamp_ns, ev);
}

void lnv_uitouch_cancel_(LnvUi *ui, LnvViewportId viewport, int64_t time_ns)
{
    int i;
    for (i = 0; i < 2; ++i) {
        if (ui->pinch[i].target.id != 0u && ui->pinch[i].viewport == viewport) {
            lnv_uitouch_finish_(ui, &ui->pinch[i], LNV_GESTURE_CANCEL, time_ns, NULL);
        }
    }
}

/* ==== Nodes that leave ======================================================================= */

void lnv_uitouch_node_left_(LnvUi *ui, LnvNode node, LnvNode old_parent)
{
    uint32_t i;
    for (i = 0u; i < 2u; ++i) { /* those around it still have to hear of the end */
        LnvUiPinch_ *g = &ui->pinch[i];
        if (g->target.id != 0u && lnv_uiev_is_ancestor_ext_(ui, node, g->target)) {
            /* A closed popup or root has no parent that heard BEGIN: forget the gesture (KI-2145). */
            if (old_parent.id == 0u) {
                memset(g, 0, sizeof(*g));
            } else {
                g->target = old_parent;
            }
        }
    }
    for (i = 0u; i < LNV_UI_MAX_ACTIVE_POINTERS; ++i) {
        LnvUiPointerTrack_ *tr = &ui->pointers[i];
        if (!tr->active) continue;
        if (tr->touch.pan.id != 0u && lnv_uiev_is_ancestor_ext_(ui, node, tr->touch.pan)) lnv_uitouch_drop_(ui, &tr->touch);
        /* Keep tr->touch.hit in the live tree in any mode so two-finger gestures and ancestor scrolling still resolve it. */
        if (tr->touch.hit.id != 0u && lnv_uiev_is_ancestor_ext_(ui, node, tr->touch.hit)) tr->touch.hit = old_parent;
        if (tr->touch.mode == LNV_UITOUCH_WAITS_ && !tr->dragging && old_parent.id != 0u && tr->pressed &&
            lnv_uiev_is_ancestor_ext_(ui, node, tr->capture_node)) {
            /* A row was made again under the finger: it can still scroll the list, but it is not a click on anything. One that has
             * heard of a drag hears of its end instead. */
            lnv_uiev_clear_pressed_until_(ui, tr->pressed_node, node);
            tr->capture_node = tr->pressed_node = tr->touch.hit = old_parent;
            tr->touch.caught = true;
            tr->long_press_deadline_ns = INT64_MAX;
        }
    }
}
