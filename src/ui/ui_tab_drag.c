/* SPDX-License-Identifier: MIT */
/* See ui_tab_drag.h. */
#include "ui_tab_drag.h"
#include "ui_drag_internal.h"

#include <math.h>
#include <string.h>

/* ==== The order of a row of tabs ============================================================= */

/* The place is the gap that is nearest to the tab, and not to the pointer. The others count where they are without the drag, or they
 * would move to and fro. */
uint32_t lnv_uitabs_place_(const LnvUiTabRow_ *t, float *io_start, float *out_gap)
{
    const float ext = t->extent(t->user, t->up), end = t->from + t->size - ext;
    float start = fmaxf(t->from, fminf(*io_start, end)), line, lead = 0.0f, group = 0.0f, before, best = INFINITY;
    uint32_t v, to = t->up;
    for (v = 0u; v < t->hi; ++v) {
        if (v < t->lo) lead += t->extent(t->user, v);
        else group += t->extent(t->user, v);
    }
    line = t->mirrored ? t->first - start - ext : start - t->first; /* from the first one on */
    if (t->lo > 0u || t->hi < t->count) {
        line = fmaxf(lead, fminf(line, lead + fmaxf(0.0f, group - ext)));
        start = fmaxf(t->from, fminf(t->mirrored ? t->first - line - ext : t->first + line, end));
    }
    *out_gap = 0.0f;
    before = lead;
    for (v = t->lo; v <= t->hi; ++v) { /* `before`: as much is in front of tab `v` when the dragged one is not there */
        const float off = fabsf(line - before);
        if (v == t->up) continue;
        if (off < best) {
            best = off;
            to = v == t->up + 1u ? t->up : v;
            *out_gap = v <= t->up + 1u ? before : before + ext;
        }
        if (v < t->hi) before += t->extent(t->user, v);
    }
    *io_start = start;
    return to;
}

float lnv_uitabs_shift_(const LnvUiTabRow_ *t, uint32_t i, uint32_t to)
{
    float by;
    if (i < t->lo || i >= t->hi || i == t->up || (i > t->up) == (i >= to)) return 0.0f; /* not between the two */
    by = t->extent(t->user, t->up);
    return (i > t->up) != t->mirrored ? -by : by;
}

/* ==== Common parts of a drag ================================================================= */

void lnv_uiguide_take_pointer_(LnvUi *ui, LnvUiPointerTrack_ *tr)
{
    const LnvUiPointerTrack_ was = *tr;
    const LnvNode none = { 0u };
    LnvEvent ev;
    LnvDragEventArgs da;
    lnv_uiev_clear_pointer_(ui, tr);
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_POINTER_CANCEL;
    ev.timestamp_ns = ui->has_frame ? ui->frame.time_ns : 0;
    ev.u.pointer.pointer_type = was.pointer_type;
    ev.u.pointer.pointer_id = was.pointer_id;
    ev.u.pointer.x = was.last_pos.x;
    ev.u.pointer.y = was.last_pos.y;
    ev.u.pointer.mods = was.mods;
    da.start = was.down_pos;
    da.current = was.last_pos;
    da.delta = lnv_vec2(da.current.x - da.start.x, da.current.y - da.start.y);
    da.pointer_type = was.pointer_type;
    da.pointer_id = was.pointer_id;
    lnv_uiev_update_hover_(ui, none, ev.timestamp_ns, was.last_pos, &ev);
    ui->pointer_inside = false;
    if (lnv_ui_get_node_(ui, was.capture_node) != NULL && was.touch.mode == LNV_UITOUCH_TOLD_) {
        (void)lnv_uiev_dispatch_internal_(ui, was.capture_node, LNV_UI_EVENT_POINTER_CANCEL, LNV_ROUTING_TUNNEL_BUBBLE,
                                          ev.timestamp_ns, true, was.last_pos, &ev, NULL);
    }
    if (was.dragging && lnv_ui_get_node_(ui, was.capture_node) != NULL) {
        (void)lnv_uiev_dispatch_internal_(ui, was.capture_node, LNV_UI_EVENT_DRAG_END, LNV_ROUTING_BUBBLE,
                                          ev.timestamp_ns, true, was.last_pos, &ev, &da);
    }
}

void lnv_uiguide_hover_(LnvUi *ui, LnvViewportId viewport, const LnvEvent *ev)
{
    const LnvVec2 pt = lnv_vec2(ev->u.pointer.x, ev->u.pointer.y);
    if (!lnv_ui_viewport_exists_(ui, viewport)) return;
    lnv_uiev_pointer_at_(ui, viewport, &ev->u.pointer);
    lnv_uiev_update_hover_(ui, lnv_uiev_hit_test_viewport_(ui, viewport, pt), ev->timestamp_ns, pt, ev);
}

void lnv_uiguide_say_(LnvUi *ui, LnvNode node, uint32_t text, uint32_t a, uint32_t b)
{
    LnvStrBuf out;
    if (lnv_ui_get_node_(ui, node) == NULL) return;
    lnv_strbuf_init(&out, ui->alloc);
    if (lnv_ui_append_builtin_str_(ui, text, a, b, &out) == LNV_OK && out.len <= LNV_UI_MAX_ANNOUNCE_BYTES) {
        (void)lnv_ui_semantic_announce(ui, lnv_semantic_id_node(node), LNV_LIVE_POLITE, lnv_strbuf_cstr(&out));
    }
    lnv_strbuf_destroy(&out);
}

uint32_t lnv_uiguide_push_to_(LnvUi *ui, const LnvUiNode_ *n, LnvCanvas *canvas)
{
    const LnvUiNode_ *chain[LNV_UI_MAX_DEPTH + 2u];
    uint32_t len = 0u, pushes = 0u;
    while (n != NULL && len < LNV_UI_MAX_DEPTH + 2u) {
        chain[len++] = n;
        n = n->parent.id != 0u ? lnv_ui_get_node_(ui, n->parent) : NULL;
    }
    if (len > 0u && chain[len - 1u]->self_handle.id == ui->root.id && ui->ime_pan_y != 0.0f) {
        LnvMat3 pan = lnv_mat3_translate(0.0f, ui->ime_pan_y);
        lnv_canvas_push_transform(canvas, &pan);
        pushes++;
    }
    while (len-- > 0u) {
        const LnvUiNode_ *c = chain[len];
        const LnvUiClassEntry_ *cls = lnv_uireg_class_by_slot_(ui, c->class_slot);
        const LnvUiClassHooks_ *hooks = cls != NULL ? cls->hooks : NULL;
        LnvRect box = lnv_rect(0.0f, 0.0f, c->layout.bounds.w, c->layout.bounds.h);
        LnvMat3 xf;
        (void)lnv_uidraw_node_xform_(ui, c, &xf);
        lnv_canvas_push_transform(canvas, &xf);
        pushes++;
        if ((c->layout_cache.flags & LNV_UI_HOT_FLAG_CLIP) != 0u || (hooks != NULL && hooks->clips_children)) {
            lnv_uidraw_push_clip_(ui, canvas, box, lnv_w_node_radii_(ui, c));
            pushes++;
        }
        if (len > 0u && hooks != NULL && hooks->child_area != NULL && hooks->child_area(ui, c, &box)) {
            lnv_uidraw_push_clip_rect_(ui, canvas, box);
            pushes++;
        }
    }
    return pushes;
}

/* ==== A drag with guides ===================================================================== */

typedef struct LnvUiGuide_ {
    LnvUiDragHead_ head;         /* first. That of `ui` while drag and drop is off */
    LnvUiDragHooks_ hooks;       /* `was`, with a few of ours */
    const LnvUiDragHooks_ *was;
    const LnvUiGuideOps_ *ops;
    LnvNode source, window;
    LnvUiGuideAt_ at;
    uint64_t pointer_id;
    LnvPointerButton button;
    bool tells_buttons;
    bool dead;                   /* it is over, but the button is still down: the rest of the press goes to nobody */
} LnvUiGuide_;

/* While drag and drop is off. */
static bool lnv_uiguide_no_event_(LnvUi *ui, LnvViewportId viewport, const LnvEvent *ev)
{
    LNV_UNUSED(ui);
    LNV_UNUSED(viewport);
    LNV_UNUSED(ev);
    return false;
}

static void lnv_uiguide_no_pressed_(LnvUi *ui, const LnvUiPointerTrack_ *tr)
{
    LNV_UNUSED(ui);
    LNV_UNUSED(tr);
}

static bool lnv_uiguide_no_prepare_(LnvUi *ui, LnvUiPointerTrack_ *tr, int64_t now_ns)
{
    LNV_UNUSED(ui);
    LNV_UNUSED(tr);
    LNV_UNUSED(now_ns);
    return false;
}

static void lnv_uiguide_no_step_(LnvUi *ui) { LNV_UNUSED(ui); }

static bool lnv_uiguide_no_frame_(const LnvUi *ui, int64_t *io_deadline_ns)
{
    LNV_UNUSED(ui);
    LNV_UNUSED(io_deadline_ns);
    return false;
}

static void lnv_uiguide_no_node_(LnvUi *ui, LnvNode node)
{
    LNV_UNUSED(ui);
    LNV_UNUSED(node);
}

static void lnv_uiguide_no_draw_(LnvUi *ui, LnvViewportId viewport, LnvCanvas *canvas)
{
    LNV_UNUSED(ui);
    LNV_UNUSED(viewport);
    LNV_UNUSED(canvas);
}

static bool lnv_uiguide_no_row_(const LnvUi *ui, uint32_t row)
{
    LNV_UNUSED(ui);
    LNV_UNUSED(row);
    return false;
}

static void lnv_uiguide_no_change_(LnvUi *ui, LnvNode list, const LnvListChange *change)
{
    LNV_UNUSED(ui);
    LNV_UNUSED(list);
    LNV_UNUSED(change);
}

static LnvResult lnv_uiguide_no_move_(LnvUi *ui, LnvNode list, uint32_t row, int32_t steps, bool lines)
{
    LNV_UNUSED(ui);
    LNV_UNUSED(list);
    LNV_UNUSED(row);
    LNV_UNUSED(steps);
    LNV_UNUSED(lines);
    return LNV_ERR_PRECONDITION;
}

static bool lnv_uiguide_no_key_(LnvUi *ui, const LnvUiNode_ *n, LnvKey key)
{
    LNV_UNUSED(ui);
    LNV_UNUSED(n);
    LNV_UNUSED(key);
    return false;
}

static LnvVec2 lnv_uiguide_no_shift_(const LnvUi *ui, const LnvUiNode_ *n, uint32_t row)
{
    LNV_UNUSED(ui);
    LNV_UNUSED(n);
    LNV_UNUSED(row);
    return lnv_vec2(0.0f, 0.0f);
}

static bool lnv_uiguide_no_text_(const LnvWidgetSelf *self, LnvUiEventCb_ event, LnvUiEvent *ev)
{
    LNV_UNUSED(self);
    LNV_UNUSED(event);
    LNV_UNUSED(ev);
    return false;
}

static const LnvUiDragHooks_ lnv_uiguide_none_ = {
    lnv_uiguide_no_event_, lnv_uiguide_no_pressed_, lnv_uiguide_no_prepare_, lnv_uiguide_no_step_, lnv_uiguide_no_step_,
    lnv_uiguide_no_frame_, lnv_uiguide_no_node_,    lnv_uiguide_no_draw_,    lnv_uiguide_no_step_, lnv_uiguide_no_row_,
    lnv_uiguide_no_change_, lnv_uiguide_no_node_,   lnv_uiguide_no_node_,    lnv_uiguide_no_move_, lnv_uiguide_no_key_,
    lnv_uiguide_no_shift_, lnv_uiguide_no_text_
};

static void lnv_uiguide_unhook_(LnvUi *ui, LnvUiGuide_ *g)
{
    if (ui->drag == &g->head) {
        ui->drag = NULL;
    } else {
        ui->drag->hooks = g->was;
        ui->drag->guide = NULL;
    }
    lnv_free(ui->alloc, g, sizeof(*g), LNV_ALIGNOF(LnvUiGuide_));
}

/* `down`: the button is, still; else `g` is freed. */
static void lnv_uiguide_end_(LnvUi *ui, LnvUiGuide_ *g, bool drop, bool down)
{
    const LnvUiGuideOps_ *ops = g->ops;
    const LnvNode source = g->source;
    ui->drag->has_pointer = false;
    g->dead = true;
    if (!down) lnv_uiguide_unhook_(ui, g);
    lnv_uiev_set_cursor_(ui, LNV_CURSOR_DEFAULT);
    ops->done(ui, source, drop);
    if (!drop) lnv_uiguide_say_(ui, source, LNV_UI_STR_DRAG_CANCELLED, 0u, 0u);
}

/* false: it cannot go on. */
static bool lnv_uiguide_look_(LnvUi *ui, const LnvUiGuide_ *g)
{
    LnvSystemCursor cursor = LNV_CURSOR_DEFAULT;
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, g->window);
    if (!lnv_ui_viewport_exists_(ui, g->at.viewport) || n == NULL || !lnv_uiev_node_is_interactable_(ui, n) ||
        !g->ops->look(ui, g->source, &g->at, &cursor)) {
        return false;
    }
    lnv_uiev_set_cursor_(ui, cursor);
    return true;
}

static bool lnv_uiguide_event_(LnvUi *ui, LnvViewportId viewport, const LnvEvent *ev)
{
    LnvUiGuide_ *g = ui->drag->guide;
    const LnvUiDragHooks_ *was = g->was;
    const LnvPointerEventData *pe = &ev->u.pointer;
    const LnvEventType type = ev->type;
    switch (type) {
    case LNV_EVENT_POINTER_DOWN:
    case LNV_EVENT_POINTER_UP:
    case LNV_EVENT_POINTER_MOVE:
    case LNV_EVENT_POINTER_CANCEL:
        if (viewport != g->at.viewport || pe->pointer_id != g->pointer_id) break;
        if ((type == LNV_EVENT_POINTER_DOWN || type == LNV_EVENT_POINTER_UP) && pe->button != g->button && pe->button != LNV_BUTTON_NONE) return true;
        if (pe->buttons != 0u) g->tells_buttons = true;
        if (type == LNV_EVENT_POINTER_DOWN || (type == LNV_EVENT_POINTER_MOVE && g->tells_buttons && pe->pointer_type == LNV_POINTER_MOUSE &&
                                               (pe->buttons & LNV_BUTTON_MASK(g->button)) == 0u)) {
            if (!g->dead) lnv_uiguide_end_(ui, g, false, false);   /* it was let go where nobody told us */
            else lnv_uiguide_unhook_(ui, g);
            break;
        }
        if (type == LNV_EVENT_POINTER_MOVE && g->dead) return true;
        if (!g->dead) {
            if (type != LNV_EVENT_POINTER_CANCEL) g->at.at = lnv_vec2(pe->x, pe->y);
            lnv_uiev_pointer_at_(ui, viewport, pe);
            ui->pointer_inside = false;
        }
        if (type == LNV_EVENT_POINTER_MOVE) {
            if (!lnv_uiguide_look_(ui, g)) lnv_uiguide_end_(ui, g, false, true);
            return true;
        }
        if (g->dead) lnv_uiguide_unhook_(ui, g);
        else lnv_uiguide_end_(ui, g, type == LNV_EVENT_POINTER_UP && lnv_uiguide_look_(ui, g), false);
        if (type == LNV_EVENT_POINTER_UP) lnv_uiguide_hover_(ui, viewport, ev);
        return true;
    case LNV_EVENT_KEY_DOWN:
        if (g->dead || ev->u.key.key != LNV_KEY_ESCAPE) break;
        ui->suppress_repeat_key_active = true; /* or the dialog behind it goes as well while the key is held */
        ui->suppress_repeat_key = LNV_KEY_ESCAPE;
        lnv_uiguide_end_(ui, g, false, true);
        return true;
    case LNV_EVENT_WINDOW_FOCUS_LOST:
        if (!g->dead && viewport == g->at.viewport) lnv_uiguide_end_(ui, g, false, true);
        break;
    default:
        break;
    }
    return was->event(ui, viewport, ev);
}

static bool lnv_uiguide_prepare_(LnvUi *ui, LnvUiPointerTrack_ *tr, int64_t now_ns)
{
    const LnvUiGuide_ *g = ui->drag->guide;
    return g->dead && g->was->prepare(ui, tr, now_ns); /* there is one pointer that drags */
}

static void lnv_uiguide_updated_(LnvUi *ui)
{
    LnvUiGuide_ *g = ui->drag->guide;
    g->was->updated(ui);
    g = ui->drag != NULL ? ui->drag->guide : NULL;
    if (g != NULL && !g->dead && !lnv_uiguide_look_(ui, g)) lnv_uiguide_end_(ui, g, false, true);
}

static void lnv_uiguide_node_leaving_(LnvUi *ui, LnvNode node)
{
    LnvUiGuide_ *g = ui->drag->guide;
    const LnvUiDragHooks_ *was = g->was;
    if (!g->dead && (lnv_uiev_is_ancestor_ext_(ui, node, g->source) || lnv_uiev_is_ancestor_ext_(ui, node, g->window))) {
        lnv_uiguide_end_(ui, g, false, true);
    }
    was->node_leaving(ui, node);
}

static void lnv_uiguide_draw_(LnvUi *ui, LnvViewportId viewport, LnvCanvas *canvas)
{
    const LnvUiGuide_ *g = ui->drag->guide;
    g->was->draw(ui, viewport, canvas);
    if (!g->dead) g->ops->draw(ui, g->source, &g->at, viewport, canvas);
}

/* Also when drag and drop is turned on meanwhile. */
static void lnv_uiguide_destroy_(LnvUi *ui)
{
    LnvUiGuide_ *g = ui->drag->guide;
    const LnvUiDragHooks_ *was = g->was;
    ui->drag->has_pointer = false;
    if (!g->dead) g->ops->done(ui, g->source, false);
    lnv_uiguide_unhook_(ui, g);
    was->destroy(ui);
}

bool lnv_uiguide_start_(LnvUi *ui, LnvNode source, LnvNode window, const LnvUiGuideOps_ *ops)
{
    LnvUiPointerTrack_ *tr = NULL;
    LnvUiGuide_ *g;
    uint32_t i;
    for (i = 0u; i < LNV_UI_MAX_ACTIVE_POINTERS; ++i) {
        LnvUiPointerTrack_ *t = &ui->pointers[i];
        if (!t->active || !t->pressed || t->capture_node.id != window.id || (t->button != LNV_BUTTON_LEFT && t->button != LNV_BUTTON_NONE)) continue;
        if (tr == NULL || t->down_time_ns > tr->down_time_ns) tr = t;
    }
    if (tr == NULL) return false;
    if (ui->drag != NULL) {
        if (ui->drag->guide != NULL && ui->drag->guide->dead) lnv_uiguide_unhook_(ui, ui->drag->guide);
        if (ui->drag != NULL && (ui->drag->guide != NULL || lnv_uidrag_get_(ui)->own != NULL)) return false;
    }
    g = (LnvUiGuide_ *)lnv_alloc(ui->alloc, sizeof(*g), LNV_ALIGNOF(LnvUiGuide_));
    if (g == NULL) return false;
    memset(g, 0, sizeof(*g));
    if (ui->drag == NULL) {
        g->head.hooks = &lnv_uiguide_none_;
        g->head.source_opacity = 1.0f;
        g->head.lift_row = LNV_LIST_NO_INDEX;
        ui->drag = &g->head;
    }
    g->was = ui->drag->hooks;
    g->hooks = *g->was;
    g->hooks.event = lnv_uiguide_event_;
    g->hooks.prepare = lnv_uiguide_prepare_;
    g->hooks.updated = lnv_uiguide_updated_;
    g->hooks.node_leaving = lnv_uiguide_node_leaving_;
    g->hooks.draw = lnv_uiguide_draw_;
    g->hooks.destroy = lnv_uiguide_destroy_;
    g->ops = ops;
    g->source = source;
    g->window = window;
    g->at.viewport = tr->viewport;
    g->at.down = tr->down_pos;
    g->at.at = tr->last_pos;
    g->pointer_id = tr->pointer_id;
    g->button = tr->button != LNV_BUTTON_NONE ? tr->button : LNV_BUTTON_LEFT;
    ui->drag->hooks = &g->hooks;
    ui->drag->guide = g;
    ui->drag->has_pointer = true;
    ui->drag->taken++;
    lnv_uiguide_take_pointer_(ui, tr);
    if (ui->drag != NULL && ui->drag->guide == g && !g->dead && !lnv_uiguide_look_(ui, g)) lnv_uiguide_end_(ui, g, false, true);
    return true;
}

bool lnv_uiguide_is_covered_(const LnvUi *ui, const LnvUiGuideAt_ *at, bool *out_known, bool *out_ours)
{
    const LnvUiDrag_ *d = lnv_uidrag_is_on_(ui) ? lnv_uidrag_get_(ui) : NULL;
    *out_ours = false;
    *out_known = d != NULL && d->covered != NULL;
    return *out_known && d->covered(d->host.user, at->viewport, at->at, out_ours);
}
