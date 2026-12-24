/*
 * Lunivect UI - the targets of a drag: who is asked, scrolling at the edges, and the content for onDrop (RFC-0040 §4).
 * SPDX-License-Identifier: MIT
 */
#include "ui_drag_internal.h"
#include "../core/transfer_internal.h"

#include <math.h>
#include <string.h>

#define LNV_UIDRAG_EDGE_ 24.0f             /* DIP; a quarter of a view that is smaller than four of them */
#define LNV_UIDRAG_SCROLL_SPEED_ 1200.0    /* DIP per second, at the very edge */
#define LNV_UIDRAG_MAX_STEP_NS_ (100LL * LNV_NS_PER_MS)

bool lnv_uidrag_in_viewport_(const LnvUi *ui, LnvViewportId viewport, LnvVec2 pos)
{
    float w = ui->has_frame ? ui->frame.width : 0.0f, h = ui->has_frame ? ui->frame.height : 0.0f;
    if (viewport != LNV_VIEWPORT_MAIN) {
        const LnvUiViewport_ *slot = lnv_ui_viewport_find_const_(ui, viewport);
        if (slot == NULL) return false;
        w = slot->metrics.width;
        h = slot->metrics.height;
    }
    return pos.x >= 0.0f && pos.y >= 0.0f && pos.x < w && pos.y < h;
}

LnvVec2 lnv_uidrag_point_(const LnvUi *ui, const LnvUiNode_ *n, LnvVec2 pos)
{
    uint32_t guard = 0u;
    if (ui->ime_pan_y == 0.0f) return pos;
    while (n != NULL && n->self_handle.id != ui->root.id && guard++ <= LNV_UI_MAX_DEPTH + 1u) {
        n = n->parent.id != 0u ? lnv_ui_get_node_(ui, n->parent) : NULL;
    }
    if (n != NULL) pos.y -= ui->ime_pan_y; /* popups and other windows do not move with the main tree */
    return pos;
}

/* ==== Types ================================================================================== */

static char lnv_uidrag_lower_(char c) { return c >= 'A' && c <= 'Z' ? (char)(c + 32) : c; }

static bool lnv_uidrag_fits_(const char *pattern, size_t len, const char *type)
{
    size_t type_len = strlen(type), i;
    bool any = len == 3u && memcmp(pattern, "*/*", 3u) == 0;
    if (any) return true;
    if (memchr(pattern, ';', len) == NULL) { /* "text/plain" is also "text/plain; charset=utf-8" */
        const char *end = strchr(type, ';');
        if (end != NULL) type_len = (size_t)(end - type);
        while (type_len > 0u && type[type_len - 1u] == ' ') type_len--;
    }
    if (len >= 2u && pattern[len - 1u] == '*' && pattern[len - 2u] == '/') {
        if (type_len < len) return false;
        type_len = len = len - 1u; /* up to the slash */
    }
    if (type_len != len) return false;
    for (i = 0u; i < len; ++i) {
        if (lnv_uidrag_lower_(pattern[i]) != lnv_uidrag_lower_(type[i])) return false;
    }
    return true;
}

bool lnv_uidrag_match_(const char *drop_types, size_t len, const char *const *types, uint32_t type_count, uint32_t only,
                       const char *local_type, uint32_t *out_type)
{
    int pass;
    for (pass = local_type != NULL ? 0 : 1; pass < 2; ++pass) { /* the object itself is better than any copy of it */
        size_t at = 0u;
        while (at < len) {
            size_t end = at, from = at, to;
            uint32_t i;
            while (end < len && drop_types[end] != ',') end++;
            to = end;
            while (from < to && drop_types[from] == ' ') from++;
            while (to > from && drop_types[to - 1u] == ' ') to--;
            at = end + 1u;
            if (from == to) continue;
            if (pass == 0) {
                if (lnv_uidrag_fits_(drop_types + from, to - from, local_type)) {
                    *out_type = LNV_UIDRAG_LOCAL_;
                    return true;
                }
                continue;
            }
            for (i = 0u; i < type_count; ++i) {
                if ((only == UINT32_MAX || only == i) && lnv_uidrag_fits_(drop_types + from, to - from, types[i])) {
                    *out_type = i;
                    return true;
                }
            }
        }
    }
    return false;
}

static LnvDragAction lnv_uidrag_propose_(const LnvUiDrag_ *d, LnvDragAction allowed)
{
    LnvKeyMods mods = d->mods;
    LnvDragAction want = LNV_DRAG_ACTION_NONE;
    if ((d->asked & allowed) != 0u) {
        want = d->asked & allowed;
    } else {
#if defined(__APPLE__)
        if ((mods & LNV_MOD_ALT) != 0u) want = LNV_DRAG_ACTION_COPY;
        else if ((mods & LNV_MOD_SUPER) != 0u) want = LNV_DRAG_ACTION_MOVE;
        else if ((mods & LNV_MOD_CTRL) != 0u) want = LNV_DRAG_ACTION_LINK;
#else
        if ((mods & LNV_MOD_CTRL) != 0u) want = (mods & LNV_MOD_SHIFT) != 0u ? LNV_DRAG_ACTION_LINK : LNV_DRAG_ACTION_COPY;
        else if ((mods & LNV_MOD_SHIFT) != 0u) want = LNV_DRAG_ACTION_MOVE;
#endif
        want &= allowed;
        if (want == 0u) want = allowed & (d->content != NULL ? LNV_DRAG_ACTION_MOVE : LNV_DRAG_ACTION_COPY);
        if (want == 0u) want = allowed;
    }
    return want & (0u - want); /* one of them: copying before moving before linking */
}

/* ==== Who is asked =========================================================================== */

static LnvUiDropAsk_ *lnv_uidrag_ask_of_(const LnvUiDrag_ *d, LnvNode node)
{
    size_t i;
    for (i = 0u; i < d->asks.count; ++i) {
        LnvUiDropAsk_ *e = LNV_VEC_AT(&d->asks, LnvUiDropAsk_, i);
        if (e->node.id == node.id) return e;
    }
    return NULL;
}

static bool lnv_uidrag_same_place_(const LnvDropPlace *a, const LnvDropPlace *b)
{
    return a->where == b->where && a->index == b->index && a->key == b->key && a->parent == b->parent;
}

static void lnv_uidrag_set_target_(LnvUi *ui, LnvUiDrag_ *d, LnvNode target)
{
    LnvUiNode_ *n;
    if (d->target.id == target.id) return;
    n = d->target.id != 0u ? lnv_ui_get_node_(ui, d->target) : NULL;
    if (n != NULL) lnv_uiev_set_managed_state_(ui, n, LNV_STATE_DROP_TARGET, false);
    d->target = target;
    n = target.id != 0u ? lnv_ui_get_node_(ui, target) : NULL;
    if (n != NULL) lnv_uiev_set_managed_state_(ui, n, LNV_STATE_DROP_TARGET, true);
}

static void lnv_uidrag_tell_leave_(LnvUi *ui, LnvNode node, LnvVec2 pos)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, node);
    if (n == NULL) return;
    (void)lnv_uiev_dispatch_internal_(ui, node, LNV_UI_EVENT_DRAG_LEAVE, LNV_ROUTING_DIRECT, lnv_uidrag_now_(ui), true,
                                      lnv_uidrag_point_(ui, n, pos), NULL, NULL);
}

/* onDragLeave for one of `asks`, which is taken off first. */
static void lnv_uidrag_leave_one_(LnvUi *ui, LnvUiDrag_ *d, size_t index)
{
    LnvNode node = LNV_VEC_AT(&d->asks, LnvUiDropAsk_, index)->node;
    lnv_vec_remove(&d->asks, index);
    if (d->target.id == node.id) {
        LnvNode none = { 0u };
        lnv_uidrag_set_target_(ui, d, none);
    }
    lnv_uidrag_tell_leave_(ui, node, d->pos);
}

void lnv_uidrag_enter_(LnvUi *ui, LnvUiDrag_ *d, LnvUiDragPayload_ *content, LnvViewportId viewport, LnvDragAction allowed)
{
    LNV_ASSERT(!d->over && d->content == NULL);
    d->over = true;
    d->system = false;
    d->over_viewport = viewport;
    d->allowed = allowed;
    d->asked = LNV_DRAG_ACTION_NONE;
    d->only = UINT32_MAX;
    d->content = content;
    d->types = d->foreign;
    d->type_count = 0u;
    d->scroll_node.id = 0u;
    if (content != NULL) {
        content->refs++;
        content->over = ui;
        d->types = content->types;
        d->type_count = content->type_count;
    }
}

void lnv_uidrag_leave_(LnvUi *ui, LnvUiDrag_ *d)
{
    LnvUiDragPayload_ *content = d->content;
    if (!d->over) return;
    d->over = false;
    d->content = NULL;
    d->look_again = false;
    d->scrolling = false;
    if (content != NULL && content->over == ui) content->over = NULL;
    d->over_serial++;
    /* From the inside out. A handler can bring the next drag over the UI, but that has no targets before the next look. */
    while (d->asks.count > 0u) lnv_uidrag_leave_one_(ui, d, 0u);
    if (content != NULL) lnv_uidrag_payload_release_(content);
}

static void lnv_uidrag_place_(const LnvUi *ui, const LnvUiNode_ *n, LnvVec2 at, LnvDropPlace *out, LnvRect *out_mark)
{
    const LnvUiClassEntry_ *cls = lnv_uireg_class_by_slot_(ui, n->class_slot);
    memset(out, 0, sizeof(*out));
    *out_mark = lnv_rect(0.0f, 0.0f, n->layout.bounds.w, n->layout.bounds.h);
    if (cls != NULL && cls->resolved_cb.drop_place != NULL) {
        LnvWidgetSelf self;
        LnvDropPlace place;
        LnvRect mark = *out_mark;
        bool found;
        memset(&place, 0, sizeof(place));
        self.ui = ui->self_mut;
        self.node = n->self_handle;
        self.state = n->widget_state;
        lnv_ui_begin_read_only_(ui->self_mut);
        found = cls->resolved_cb.drop_place(&self, at, &place, &mark);
        lnv_ui_end_read_only_(ui->self_mut);
        if (found) {
            *out = place;
            if (place.where != LNV_DROP_CONTROL) *out_mark = mark;
        }
    }
}

/* Whether `n` would take this drag; then what it can do, and with which type. `asked`: what it has said before, or NULL.
 * (What is disabled is never below the pointer, nor is anything in it.) */
static bool lnv_uidrag_wants_(const LnvUi *ui, const LnvUiDrag_ *d, const LnvUiNode_ *n, const LnvUiDropAsk_ *asked,
                              LnvDragAction *out_allowed, uint32_t *out_type)
{
    const LnvUiPropEntry_ *types = lnv_uireg_prop_by_id_(ui, LNV_PROP_DROP_TYPES);
    const LnvUiPropEntry_ *actions = lnv_uireg_prop_by_id_(ui, LNV_PROP_DROP_ACTIONS);
    LnvValue v;
    if (types == NULL || actions == NULL || (n->own_prop_count == 0u && n->style_set == NULL)) return false;
    if (!lnv_uiprop_is_applicable_(ui, n, types)) return false;
    (void)lnv_uiprop_eval_(ui, n, actions, &v);
    *out_allowed = d->allowed & (v.type == LNV_VALUE_FLAGS ? v.u.bits : 0u);
    if (*out_allowed == 0u) return false;
    (void)lnv_uiprop_eval_(ui, n, types, &v);
    if (v.type != LNV_VALUE_STRING || v.u.str.len == 0u) return false;
    if (lnv_uidrag_match_(v.u.str.ptr, v.u.str.len, d->types, d->type_count, d->only,
                          d->content != NULL ? d->content->local_type : NULL, out_type)) {
        return true;
    }
    /* It has asked for this type with lnv_ui_drop_accept, which may be one that dropTypes does not name. */
    *out_type = d->only;
    return d->only != UINT32_MAX && asked != NULL && asked->action != LNV_DRAG_ACTION_NONE && asked->type == d->only;
}

static const LnvDragItems *lnv_uidrag_items_(const LnvUiDrag_ *d)
{
    return d->content != NULL ? &d->content->items : &d->no_items;
}

static const char *lnv_uidrag_type_name_(const LnvUiDrag_ *d, const char *const *types, uint32_t type)
{
    return type == LNV_UIDRAG_LOCAL_ ? d->content->local_type : types[type];
}

/* onDragOver at the entry `index` of `asks`. Afterwards the drag may have ended or left. */
static void lnv_uidrag_ask_(LnvUi *ui, LnvUiDrag_ *d, size_t index, LnvDragOverFlags flags)
{
    LnvUiDropAsk_ *e = LNV_VEC_AT(&d->asks, LnvUiDropAsk_, index);
    LnvNode node = e->node;
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, node);
    uint32_t serial = d->over_serial;
    LnvDragOverEventArgs a;
    LnvUiDragPayload_ *content = d->content;
    bool handled;
    if (n == NULL) return;
    memset(&a, 0, sizeof(a));
    a.size = (uint32_t)sizeof(a);
    a.flags = flags;
    a.allowed = e->allowed;
    a.proposed = e->proposed;
    a.mods = e->mods;
    a.place = e->place;
    a.type = lnv_uidrag_type_name_(d, d->types, e->offered);
    a.types = d->types;
    a.type_count = d->type_count;
    a.external = content == NULL;
    a.items = lnv_uidrag_items_(d);
    if (content != NULL) {
        a.local_type = content->local_type;
        a.local = content->local;
        content->refs++; /* the arguments have to live until the last handler is through */
    }
    d->asking = 1u;
    d->may = e->allowed;
    d->answer = e->proposed;
    d->answer_type = e->offered;
    handled = lnv_uiev_dispatch_internal_(ui, node, LNV_UI_EVENT_DRAG_OVER, LNV_ROUTING_DIRECT, lnv_uidrag_now_(ui), true,
                                          lnv_uidrag_point_(ui, n, d->pos), NULL, &a);
    d->asking = 0u;
    if (d->over_serial == serial) {
        e = LNV_VEC_AT(&d->asks, LnvUiDropAsk_, index);
        e->action = d->answer;
        e->type = d->answer_type;
        e->stops = d->answer == LNV_DRAG_ACTION_NONE && handled;
    }
    if (content != NULL) lnv_uidrag_payload_release_(content);
}

bool lnv_uidrag_is_gone_(const LnvUi *ui, const LnvUiDrag_ *d)
{
    return (d->content != NULL && d->content->ui == NULL) || !lnv_ui_viewport_exists_(ui, d->over_viewport);
}

/* After handlers have run: whether the drag `serial` is still over the UI. The source may have had its onDragFinish, and then
 * nobody is given `local` any more. */
static bool lnv_uidrag_is_here_(LnvUi *ui, LnvUiDrag_ *d, uint32_t serial)
{
    if (d->over_serial != serial) return false;
    if (!lnv_uidrag_is_gone_(ui, d)) return true;
    lnv_uidrag_leave_(ui, d);
    return false;
}

/* Whether both have a row in common. */
static bool lnv_uidrag_share_rows_(const LnvDragItems *a, const LnvDragItems *b)
{
    uint32_t i = 0u, k;
    if (a->ids != NULL && b->ids != NULL) {
        for (; i < a->count; ++i) {
            for (k = 0u; k < b->count; ++k) {
                if (a->ids[i] == b->ids[k]) return true;
            }
        }
        return false;
    }
    for (k = 0u; i < a->range_count && k < b->range_count;) { /* both ascending */
        const LnvListRange *x = &a->ranges[i], *y = &b->ranges[k];
        if (x->first < y->first ? y->first - x->first < x->count : x->first - y->first < y->count) return true;
        if (x->first < y->first) i++;
        else k++;
    }
    return false;
}

/* How many of `chain`, which begins with the innermost, belong to what is dragged: a drop on one of these would put it into
 * itself, and then it would be deleted. The source can be among them; it may be asked all the same (see `on_source`). */
static uint32_t lnv_uidrag_dragged_part_(const LnvUi *ui, const LnvUiDrag_ *d, const LnvNode *chain, uint32_t len)
{
    const LnvUiDragPayload_ *p = d->content;
    const LnvUiNode_ *row, *here;
    uint32_t i, source = len, preview = len;
    bool shown;
    if (p == NULL || p->ui != ui) return 0u;
    for (i = 0u; i < len; ++i) {
        if (chain[i].id == p->source.id) source = i;
        if (chain[i].id == d->preview.id) preview = i;
    }
    /* The picture shows what is dragged, if it is a part of the source, or the source is a handle on it. */
    shown = d->preview.id != 0u && (lnv_uiev_is_ancestor_ext_(ui, p->source, d->preview) ||
                                    lnv_uiev_is_ancestor_ext_(ui, d->preview, p->source));
    if (shown && preview < len) return preview + 1u;
    if (source == len || source == 0u) return 0u;
    if (p->items.count > 0u) {
        LnvDragItems at = lnv_uidrag_find_items_(ui, p->source, d->pos, false);
        return lnv_uidrag_share_rows_(&at, &p->items) ? source : 0u;
    }
    if (shown && d->row.id == 0u) return 0u; /* the picture of a row can be a part of it: one cell of a table */
    if (d->row.id == 0u) return source;
    if (chain[source - 1u].id == d->row.id) return source;
    /* The cells of a table are its children, each for itself. */
    row = lnv_ui_get_node_(ui, d->row);
    here = lnv_ui_get_node_(ui, chain[source - 1u]);
    return row != NULL && here != NULL && row->parent.id == p->source.id && here->layout.bounds.y == row->layout.bounds.y &&
                   lnv_ui_get_node_(ui, p->source)->widget_id == LNV_WIDGET_TABLE_VIEW
               ? source
               : 0u;
}

bool lnv_uidrag_look_(LnvUi *ui, LnvUiDrag_ *d, bool ask)
{
    LnvNode chain[LNV_UI_MAX_DEPTH + 2u];
    uint32_t len = 0u, itself, i;
    size_t k = 0u;
    uint32_t serial = d->over_serial;
    int64_t now = lnv_uidrag_now_(ui);
    LnvNode target = { 0u };
    LnvNode cur = { 0u };

    if (lnv_uidrag_in_viewport_(ui, d->over_viewport, d->pos)) {
        cur = lnv_uiev_hit_test_viewport_(ui, d->over_viewport, d->pos);
    }
    /* After the hit test: a class of the application can end the drag in it. */
    if (d->over_serial != serial) return false;
    if (!ask && lnv_uidrag_is_gone_(ui, d)) return true;
    if (!lnv_uidrag_is_here_(ui, d, serial)) return false;
    while (cur.id != 0u && len < LNV_UI_MAX_DEPTH + 2u) {
        const LnvUiNode_ *n = lnv_ui_get_node_(ui, cur);
        if (n == NULL) break;
        chain[len++] = cur;
        cur = n->parent;
    }

    /* First onDragLeave for whoever is not below the pointer any more. */
    while (k < d->asks.count) {
        LnvNode node = LNV_VEC_AT(&d->asks, LnvUiDropAsk_, k)->node;
        for (i = 0u; i < len && chain[i].id != node.id; ++i) {}
        if (i < len) {
            k++;
            continue;
        }
        if (!ask) return true;
        lnv_uidrag_leave_one_(ui, d, k);
        if (!lnv_uidrag_is_here_(ui, d, serial)) return false;
    }

    itself = lnv_uidrag_dragged_part_(ui, d, chain, len);
    for (i = 0u; i < len; ++i) {
        const LnvUiNode_ *n = lnv_ui_get_node_(ui, chain[i]);
        LnvUiDropAsk_ *e = lnv_uidrag_ask_of_(d, chain[i]);
        LnvUiDropAsk_ now_at;
        LnvDragOverFlags flags = 0u;
        bool changed;
        if (n == NULL) continue; /* the entry of a node that is gone goes with the next search */
        memset(&now_at, 0, sizeof(now_at));
        if ((i < itself && chain[i].id != d->content->source.id) ||
            !lnv_uidrag_wants_(ui, d, n, e, &now_at.allowed, &now_at.offered)) {
            if (e == NULL) continue;
            if (!ask) return true;
            lnv_uidrag_leave_one_(ui, d, (size_t)(e - LNV_VEC_AT(&d->asks, LnvUiDropAsk_, 0u)));
            if (!lnv_uidrag_is_here_(ui, d, serial)) return false;
            continue;
        }
        now_at.node = chain[i];
        now_at.at = lnv_uiev_vp_to_local_(ui, n, lnv_uidrag_point_(ui, n, d->pos));
        now_at.mods = d->mods;
        now_at.proposed = lnv_uidrag_propose_(d, now_at.allowed);
        now_at.since_ns = now;
        lnv_uidrag_place_(ui, n, now_at.at, &now_at.place, &now_at.mark);
        if (e == NULL) {
            if (!ask) return true;
            if (lnv_vec_push(&d->asks, &now_at) != LNV_OK) continue; /* nothing can be dropped here for now */
            e = LNV_VEC_AT(&d->asks, LnvUiDropAsk_, d->asks.count - 1u);
            flags = LNV_DRAG_OVER_ENTERED;
            changed = true;
        } else {
            changed = !lnv_uidrag_same_place_(&e->place, &now_at.place);
            if (!changed) {
                now_at.since_ns = e->since_ns;
                now_at.dwelt = e->dwelt;
                if (!e->dwelt && now - e->since_ns >= LNV_UIDRAG_DWELL_NS_) {
                    flags = LNV_DRAG_OVER_DWELL;
                    now_at.dwelt = true;
                }
            }
            changed = changed || flags != 0u || e->at.x != now_at.at.x || e->at.y != now_at.at.y || e->mods != now_at.mods ||
                      e->allowed != now_at.allowed || e->proposed != now_at.proposed || e->offered != now_at.offered;
            if (changed && !ask) return true;
            now_at.action = e->action;
            now_at.type = e->type;
            now_at.stops = e->stops;
            *e = now_at;
        }
        if (changed) {
            lnv_uidrag_ask_(ui, d, (size_t)(e - LNV_VEC_AT(&d->asks, LnvUiDropAsk_, 0u)), flags);
            if (!lnv_uidrag_is_here_(ui, d, serial)) return false;
        }
        e = lnv_uidrag_ask_of_(d, chain[i]);
        if (e == NULL || lnv_ui_get_node_(ui, chain[i]) == NULL) continue;
        if (e->action != LNV_DRAG_ACTION_NONE) {
            target = chain[i];
            i++;
            break;
        }
        if (e->stops) {
            i++;
            break;
        }
    }

    /* The controls around the one that has decided are not asked now. */
    for (; i < len; ++i) {
        LnvUiDropAsk_ *e = lnv_uidrag_ask_of_(d, chain[i]);
        if (e == NULL) continue;
        if (!ask) return true;
        lnv_uidrag_leave_one_(ui, d, (size_t)(e - LNV_VEC_AT(&d->asks, LnvUiDropAsk_, 0u)));
        if (!lnv_uidrag_is_here_(ui, d, serial)) return false;
    }
    if (ask) lnv_uidrag_set_target_(ui, d, target);
    return false;
}

LnvResult lnv_ui_drop_accept(LnvUi *ui, LnvDragAction action, const char *type)
{
    LnvUiDrag_ *d;
    uint32_t found = UINT32_MAX;
    LnvResult r;
    LNV_VERIFY_ARG(ui != NULL);
    r = lnv_ui_enter_(ui, "lnv_ui_drop_accept");
    if (r != LNV_OK) return r;
    d = lnv_uidrag_get_(ui);
    if (d == NULL || d->asking == 0u) {
        return lnv_ui_fail_(ui, LNV_ERR_PRECONDITION, "lnv_ui_drop_accept: only in a handler of onDragOver or onDrop");
    }
    if ((action & (action - 1u)) != 0u || (action & ~d->may) != 0u) {
        return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "lnv_ui_drop_accept: action %u is not one of those allowed (%u)",
                            (unsigned)action, (unsigned)d->may);
    }
    if (type != NULL) {
        const char *local = d->content != NULL ? d->content->local_type : NULL;
        if (d->asking == 2u) {
            return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "lnv_ui_drop_accept: in onDrop the content is there already");
        }
        if (local != NULL && strcmp(local, type) == 0) {
            d->answer_type = LNV_UIDRAG_LOCAL_;
        } else {
            uint32_t i;
            for (i = 0u; i < d->type_count && found == UINT32_MAX; ++i) {
                if (strcmp(d->types[i], type) == 0) found = i;
            }
            if (found == UINT32_MAX || (d->only != UINT32_MAX && d->only != found)) {
                return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "lnv_ui_drop_accept: '%s' is not on offer", type);
            }
            d->answer_type = found;
        }
    }
    d->answer = action;
    return LNV_OK;
}

/* ==== The drop =============================================================================== */

LnvDragAction lnv_uidrag_deliver_(LnvUi *ui, LnvUiDrag_ *d, const LnvDropInput *in, bool *out_on_source)
{
    const LnvUiDropAsk_ *e = lnv_uidrag_ask_of_(d, d->target);
    const LnvUiNode_ *n;
    LnvUiDropAsk_ ask;
    LnvUiDragPayload_ *p = d->content;
    const char *const *types = d->types;
    LnvTransferFiles_ files;
    LnvDropEventArgs a;
    LnvVec2 pos = d->pos;
    LnvNode none = { 0u };
    LnvDragAction done;
    uint32_t handlers;
    bool handled;

    *out_on_source = false;
    if (e == NULL) return LNV_DRAG_ACTION_NONE;
    ask = *e;
    memset(&files, 0, sizeof(files));
    memset(&a, 0, sizeof(a));
    if (p != NULL) p->refs++;
    a.type = lnv_uidrag_type_name_(d, types, ask.type);
    a.items = lnv_uidrag_items_(d);

    lnv_vec_remove(&d->asks, (size_t)(e - LNV_VEC_AT(&d->asks, LnvUiDropAsk_, 0u)));
    lnv_uidrag_set_target_(ui, d, none);
    lnv_uidrag_leave_(ui, d);                        /* those inside of the target that have refused */
    n = lnv_ui_get_node_(ui, ask.node);
    if (n == NULL || d->over || (p != NULL && p->ui == NULL)) {
        /* In one of those handlers the target or the source has gone, or another drag has begun. */
        lnv_uidrag_tell_leave_(ui, ask.node, pos);
        if (p != NULL) lnv_uidrag_payload_release_(p);
        return LNV_DRAG_ACTION_NONE;
    }

    a.size = (uint32_t)sizeof(a);
    a.action = ask.action;
    a.mods = ask.mods;
    a.place = ask.place;
    a.external = p == NULL;
    if (p != NULL) {
        a.local_type = p->local_type;
        a.local = p->local;
        *out_on_source = p->ui == ui && p->source.id == ask.node.id;
        if (ask.type != LNV_UIDRAG_LOCAL_) {
            lnv_strbuf_clear(&d->buf);
            lnv_ui_begin_read_only_(ui);
            a.result = lnv_uidrag_payload_get_(p, ask.type, &d->buf);
            lnv_ui_end_read_only_(ui);
            if (a.result == LNV_OK && ask.type == 0u && p->has_files) {
                a.files = p->files;
                a.file_count = p->file_count;
            } else if (a.result == LNV_OK && lnv_uidrag_fits_("text/uri-list", 13u, a.type)) {
                a.result = lnv_transfer_decode_uri_list_(ui->alloc, (const uint8_t *)lnv_strbuf_cstr(&d->buf), d->buf.len,
                                                         true, &files);
                a.files = files.paths;
                a.file_count = files.count;
                a.skipped = files.skipped;
            }
            if (a.result == LNV_OK) {
                a.data = (const uint8_t *)lnv_strbuf_cstr(&d->buf);
                a.data_size = d->buf.len;
            }
        }
    } else {
        a.result = in->result;
        if (a.result == LNV_OK) {
            a.data = in->data;
            a.data_size = in->data_size;
            a.files = in->files;
            a.file_count = in->file_count;
            a.skipped = in->skipped;
        }
    }

    d->asking = 2u;
    d->may = ask.allowed;
    d->answer = ask.action;
    d->head.unheard = 0u;
    handlers = lnv_uiev_count_handlers_(ui, ask.node, LNV_UI_EVENT_DROP);
    handled = lnv_uiev_dispatch_internal_(ui, ask.node, LNV_UI_EVENT_DROP, LNV_ROUTING_DIRECT, lnv_uidrag_now_(ui), true,
                                          lnv_uidrag_point_(ui, n, pos), NULL, &a);
    d->asking = 0u;
    /* Without anybody who takes it nothing has been taken, and the source must not delete its original. */
    done = a.result == LNV_OK && (handled || handlers > d->head.unheard) ? d->answer : LNV_DRAG_ACTION_NONE;
    lnv_transfer_files_free_(ui->alloc, &files);
    if (d->buf.capacity > 65536u) lnv_strbuf_destroy(&d->buf);
    if (p != NULL) lnv_uidrag_payload_release_(p);
    return done;
}

/* ==== Scrolling at the edges ================================================================= */

/* -1 .. 1: how strongly `at` in [from, from + size] pushes towards the start or the end. */
static float lnv_uidrag_push_(float at, float from, float size)
{
    float band = fminf(LNV_UIDRAG_EDGE_, size * 0.25f);
    float low, high;
    if (band <= 0.0f) return 0.0f;
    low = (from + band - at) / band;
    high = (at - (from + size - band)) / band;
    if (low > 0.0f) return -fminf(low, 1.0f);
    return high > 0.0f ? fminf(high, 1.0f) : 0.0f;
}

void lnv_uidrag_scroll_(LnvUi *ui, LnvUiDrag_ *d)
{
    int64_t now = lnv_uidrag_now_(ui), dt;
    LnvNode cur = { 0u };
    uint32_t guard = 0u, serial = d->over_serial;
    d->scrolling = false;
    if (lnv_uidrag_in_viewport_(ui, d->over_viewport, d->pos)) {
        cur = lnv_uiev_hit_test_viewport_(ui, d->over_viewport, d->pos);
        if (d->over_serial != serial) return; /* ended in there */
    }
    while (cur.id != 0u && guard++ <= LNV_UI_MAX_DEPTH + 1u) {
        const LnvUiNode_ *n = lnv_ui_get_node_(ui, cur);
        const LnvUiClassEntry_ *cls = n != NULL ? lnv_uireg_class_by_slot_(ui, n->class_slot) : NULL;
        const LnvUiClassHooks_ *hooks = cls != NULL ? cls->hooks : NULL;
        if (n == NULL) break;
        if (hooks != NULL && hooks->scroll_range != NULL && hooks->scroll_by != NULL) {
            LnvRect area = lnv_rect(0.0f, 0.0f, n->layout.bounds.w, n->layout.bounds.h);
            LnvVec2 at = lnv_uiev_vp_to_local_(ui, n, lnv_uidrag_point_(ui, n, d->pos));
            LnvUiScrollRange_ range;
            float push[2], scale = lnv_ui_effective_content_scale_(ui, cur);
            double px = scale > 0.0f ? 1.0 / (double)scale : 1.0;
            int a;
            if (hooks->child_area != NULL) (void)hooks->child_area(ui, n, &area);
            area = lnv_uiscroll_inside_(area, lnv_uiscroll_insets_(ui, n));
            memset(&range, 0, sizeof(range));
            hooks->scroll_range(ui, n, &range);
            push[0] = lnv_uidrag_push_(at.x, area.x, area.w);
            push[1] = lnv_uidrag_push_(at.y, area.y, area.h);
            if (push[0] != 0.0f && hooks->scroll_bars != NULL) {
                LnvUiScrollBars_ bars;
                memset(&bars, 0, sizeof(bars));
                hooks->scroll_bars(ui, n, &bars);
                if (bars.from_end[0]) push[0] = -push[0]; /* right to left */
            }
            for (a = 0; a < 2; ++a) {
                if ((push[a] < 0.0f ? range.back[a] : range.forward[a]) < px * 0.5) push[a] = 0.0f;
            }
            if (push[0] != 0.0f || push[1] != 0.0f) {
                double move[2];
                if (d->scroll_node.id != cur.id) {
                    d->scroll_node = cur;
                    d->scroll_ns = now;
                    d->scroll_rest[0] = d->scroll_rest[1] = 0.0;
                }
                dt = now - d->scroll_ns;
                if (dt < 0) dt = 0;
                if (dt > LNV_UIDRAG_MAX_STEP_NS_) dt = LNV_UIDRAG_MAX_STEP_NS_;
                d->scroll_ns = now;
                for (a = 0; a < 2; ++a) {
                    double room = push[a] < 0.0f ? range.back[a] : range.forward[a], whole;
                    double v = (double)(push[a] * fabsf(push[a])) * LNV_UIDRAG_SCROLL_SPEED_;
                    if (v * d->scroll_rest[a] <= 0.0) d->scroll_rest[a] = 0.0; /* it has turned round */
                    d->scroll_rest[a] += v * (double)dt * 1e-9;
                    whole = trunc(d->scroll_rest[a] / px) * px;
                    d->scroll_rest[a] -= whole;
                    move[a] = whole < 0.0 ? -fmin(-whole, room) : fmin(whole, room);
                }
                d->scrolling = true;
                if (move[0] != 0.0 || move[1] != 0.0) {
                    hooks->scroll_by(ui, cur, lnv_vec2((float)move[0], (float)move[1])); /* ends a motion that runs */
                }
                return;
            }
        }
        cur = n->parent;
    }
    d->scroll_node.id = 0u;
}
