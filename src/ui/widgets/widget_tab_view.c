/*
 * Lunivect UI - Phase 3 TabView widget (T3-UI-04, RFC-0014 §7).
 * SPDX-License-Identifier: MIT
 */
#include "widget_common.h"

#include <math.h>
#include <string.h>

#define LNV_WTAB_BAR_H           32.0f
#define LNV_WTAB_SIDE_BAR_W      148.0f
#define LNV_WTAB_PAD_X           12.0f
#define LNV_WTAB_ICON_SZ         14.0f
#define LNV_WTAB_CLOSE_SZ        16.0f
#define LNV_WTAB_DOT_SZ          6.0f
#define LNV_WTAB_ARROW_SZ        24.0f
#define LNV_WTAB_MIN_SHRINK_W    44.0f
#define LNV_WTAB_ARROW_STEP      48.0f

typedef struct LnvUiTabSlot_ {
    LnvUiTextCache_ tc;
    LnvRect rect;
    LnvRect icon_rect;
    LnvRect close_rect;
    float natural_extent;
    uint32_t page; /* the page that is shown as tab number `i`, and what number page `i` has */
    uint32_t vis;
    bool has_icon;
    bool closable;
    bool disabled;
    bool pinned;
    bool dirty;
} LnvUiTabSlot_;

typedef struct LnvUiTabViewState_ {
    LnvVec slots; /* LnvUiTabSlot_, monotonic growth (0 steady-state allocs on tab switch) */
    LnvVec mru;   /* uint64_t page handles in MRU order; empty/unallocated in LINEAR mode */
    LnvStrBuf sem_desc; /* scratch for composed accessible descriptions ("pinned, modified") */
    uint32_t order_count; /* so many slots know `page` and `vis`; 0: the last layout has failed */
    uint32_t pinned_count;
    int32_t last_selected;
    LnvNode in_view;      /* the page that is not hidden; id 0: none */
    int32_t hovered_tab;
    int32_t hovered_close;
    LnvNode pressed_close_page; /* id 0: none */
    float bar_scroll;
    float bar_content_extent;
    float bar_viewport_extent;
    LnvRect bar_rect;
    LnvRect body_rect;
    LnvRect arrow_prev_rect;
    LnvRect arrow_next_rect;
    bool has_arrows;
    bool vertical_bar;
    bool suppressing_change;
    bool scroll_to_selected;
} LnvUiTabViewState_;

/* ==== Helpers ================================================================================ */

static bool lnv_wtab_pt_in_(LnvVec2 pt, LnvRect r)
{
    return r.w > 0.0f && r.h > 0.0f && pt.x >= r.x && pt.y >= r.y && pt.x < r.x + r.w && pt.y < r.y + r.h;
}

static int32_t lnv_wtab_int_prop_(const LnvUi *ui, const LnvUiNode_ *n, LnvPropId pid, int32_t def_v)
{
    const LnvUiPropEntry_ *pe = lnv_uireg_prop_by_id_(ui, pid);
    LnvValue v;
    if (pe == NULL || !lnv_uiprop_is_applicable_(ui, n, pe)) return def_v;
    (void)lnv_uiprop_eval_(ui, n, pe, &v);
    return v.type == LNV_VALUE_INT32 ? v.u.i : def_v;
}

static uint32_t lnv_wtab_enum_prop_(const LnvUi *ui, const LnvUiNode_ *n, LnvPropId pid, uint32_t def_v)
{
    const LnvUiPropEntry_ *pe = lnv_uireg_prop_by_id_(ui, pid);
    LnvValue v;
    if (pe == NULL || !lnv_uiprop_is_applicable_(ui, n, pe)) return def_v;
    (void)lnv_uiprop_eval_(ui, n, pe, &v);
    return v.type == LNV_VALUE_ENUM ? v.u.bits : def_v;
}

static LNV_UI_NOINLINE_ bool lnv_wtab_child_bool_(const LnvUi *ui, const LnvUiNode_ *cn, LnvPropId pid, bool def_v)
{
    const LnvUiPropEntry_ *pe = lnv_uireg_prop_by_id_(ui, pid);
    LnvValue v;
    if (pe == NULL || cn == NULL) return def_v;
    (void)lnv_uiprop_eval_(ui, cn, pe, &v);
    return v.type == LNV_VALUE_BOOL ? v.u.b : def_v;
}

static LNV_UI_NOINLINE_ const char *lnv_wtab_child_str_(const LnvUi *ui, const LnvUiNode_ *cn, LnvPropId pid, size_t *out_len)
{
    const LnvUiPropEntry_ *pe = lnv_uireg_prop_by_id_(ui, pid);
    LnvValue v;
    if (out_len != NULL) *out_len = 0u;
    if (pe == NULL || cn == NULL) return "";
    (void)lnv_uiprop_eval_(ui, cn, pe, &v);
    if (v.type == LNV_VALUE_STRING && v.u.str.ptr != NULL) {
        if (out_len != NULL) *out_len = v.u.str.len;
        return v.u.str.ptr;
    }
    return "";
}

static LNV_UI_NOINLINE_ LnvUiNode_ *lnv_wtab_child_at_(const LnvUi *ui, const LnvUiNode_ *n, uint32_t index)
{
    LnvNode ch;
    uint32_t i = 0u;
    if (n == NULL) return NULL;
    ch = n->first_child;
    while (ch.id != 0u) {
        LnvUiNode_ *cn = lnv_ui_get_node_(ui, ch);
        if (cn == NULL) break;
        if (i == index) return cn;
        i++;
        ch = cn->next_sibling;
    }
    return NULL;
}

static bool lnv_wtab_is_page_disabled_(const LnvUi *ui, const LnvUiNode_ *cn)
{
    return cn == NULL || lnv_wtab_child_bool_(ui, cn, LNV_PROP_TAB_VIEW_DISABLED, false);
}

static bool lnv_wtab_is_page_pinned_(const LnvUi *ui, const LnvUiNode_ *cn)
{
    return cn != NULL && lnv_wtab_child_bool_(ui, cn, LNV_PROP_TAB_VIEW_PINNED, false);
}

/* Single source of truth for visual tab bar order: pinned tabs first, then unpinned, each in child-index order.
 * op: 0 = pinned count, 1 = visual index -> page index, 2 = page index -> visual index. */
static LNV_UI_NOINLINE_ uint32_t lnv_wtab_order_query_(const LnvUi *ui, const LnvUiNode_ *n, uint32_t arg, uint8_t op)
{
    uint32_t total_pinned = 0u, pin_before = 0u, unpin_before = 0u, idx = 0u;
    bool target_pinned = false;
    const LnvUiTabViewState_ *st;
    LnvNode ch;
    if (n == NULL) return 0u;
    st = (const LnvUiTabViewState_ *)n->widget_state;
    /* Whatever changes the order asks for a layout, which has written it down: with many tabs a frame asks for each of them. */
    if (st != NULL && st->order_count > 0u && st->order_count == n->child_count && (n->dirty & LNV_UI_DIRTY_MEASURE) == 0u &&
        n->layout_cache.visibility != 2u) { /* a collapsed one is not measured */
        if (op == 0u) return st->pinned_count;
        if (arg >= n->child_count) return n->child_count;
        return op == 1u ? LNV_VEC_AT(&st->slots, LnvUiTabSlot_, arg)->page : LNV_VEC_AT(&st->slots, LnvUiTabSlot_, arg)->vis;
    }
    if (op == 1u) {
        uint32_t pass, seen = 0u;
        if (arg >= n->child_count) return n->child_count;
        for (pass = 0u; pass < 2u; ++pass) {
            idx = 0u;
            for (ch = n->first_child; ch.id != 0u; idx++) {
                const LnvUiNode_ *cn = lnv_ui_get_node_(ui, ch);
                if (cn == NULL) break;
                if (lnv_wtab_is_page_pinned_(ui, cn) == (pass == 0u)) {
                    if (seen++ == arg) return idx;
                }
                ch = cn->next_sibling;
            }
        }
        return n->child_count;
    }
    if (op == 2u && arg >= n->child_count) return n->child_count;
    for (ch = n->first_child; ch.id != 0u; idx++) {
        const LnvUiNode_ *cn = lnv_ui_get_node_(ui, ch);
        bool pin;
        if (cn == NULL) break;
        pin = lnv_wtab_is_page_pinned_(ui, cn);
        if (pin) total_pinned++;
        if (idx < arg) {
            if (pin) pin_before++;
            else unpin_before++;
        } else if (idx == arg) {
            target_pinned = pin;
        }
        ch = cn->next_sibling;
    }
    if (op == 0u) return total_pinned;
    return target_pinned ? pin_before : (total_pinned + unpin_before);
}

uint32_t lnv_w_tab_view_pinned_count_(const LnvUi *ui, const LnvUiNode_ *n)
{
    return lnv_wtab_order_query_(ui, n, 0u, 0u);
}

uint32_t lnv_w_tab_view_visual_to_page_(const LnvUi *ui, const LnvUiNode_ *n, uint32_t vis_idx)
{
    return lnv_wtab_order_query_(ui, n, vis_idx, 1u);
}

uint32_t lnv_w_tab_view_page_to_visual_(const LnvUi *ui, const LnvUiNode_ *n, uint32_t page_idx)
{
    return lnv_wtab_order_query_(ui, n, page_idx, 2u);
}

/* Search enabled pages starting at visual index `start_vis` in direction `dir`, returning a child page index. */
static int32_t lnv_wtab_find_nearest_enabled_(const LnvUi *ui, const LnvUiNode_ *n, int32_t start_vis, int dir)
{
    int32_t cnt = (int32_t)n->child_count;
    int32_t v;
    if (cnt <= 0) return -1;
    if (dir >= 0) {
        for (v = start_vis < 0 ? 0 : start_vis; v < cnt; ++v) {
            uint32_t pg = lnv_w_tab_view_visual_to_page_(ui, n, (uint32_t)v);
            if (!lnv_wtab_is_page_disabled_(ui, lnv_wtab_child_at_(ui, n, pg))) return (int32_t)pg;
        }
        for (v = (start_vis >= cnt ? cnt - 1 : start_vis - 1); v >= 0; --v) {
            uint32_t pg = lnv_w_tab_view_visual_to_page_(ui, n, (uint32_t)v);
            if (!lnv_wtab_is_page_disabled_(ui, lnv_wtab_child_at_(ui, n, pg))) return (int32_t)pg;
        }
    } else {
        for (v = (start_vis >= cnt ? cnt - 1 : start_vis); v >= 0; --v) {
            uint32_t pg = lnv_w_tab_view_visual_to_page_(ui, n, (uint32_t)v);
            if (!lnv_wtab_is_page_disabled_(ui, lnv_wtab_child_at_(ui, n, pg))) return (int32_t)pg;
        }
        for (v = start_vis < 0 ? 0 : start_vis + 1; v < cnt; ++v) {
            uint32_t pg = lnv_w_tab_view_visual_to_page_(ui, n, (uint32_t)v);
            if (!lnv_wtab_is_page_disabled_(ui, lnv_wtab_child_at_(ui, n, pg))) return (int32_t)pg;
        }
    }
    return -1;
}

static int32_t lnv_wtab_step_enabled_(const LnvUi *ui, const LnvUiNode_ *n, int32_t cur, int step, bool wrap)
{
    int32_t cnt = (int32_t)n->child_count;
    int32_t k, vis;
    if (cnt <= 0) return -1;
    vis = (cur >= 0 && cur < cnt) ? (int32_t)lnv_w_tab_view_page_to_visual_(ui, n, (uint32_t)cur)
                                  : (step >= 0 ? -1 : cnt);
    for (k = 0; k < cnt; ++k) {
        uint32_t pg;
        vis += step;
        if (vis >= cnt) {
            if (!wrap) return cur;
            vis = 0;
        } else if (vis < 0) {
            if (!wrap) return cur;
            vis = cnt - 1;
        }
        pg = lnv_w_tab_view_visual_to_page_(ui, n, (uint32_t)vis);
        if (!lnv_wtab_is_page_disabled_(ui, lnv_wtab_child_at_(ui, n, pg))) {
            return (int32_t)pg;
        }
    }
    return cur;
}

static int32_t lnv_wtab_effective_selected_(const LnvUi *ui, const LnvUiNode_ *n)
{
    int32_t raw = lnv_wtab_int_prop_(ui, n, LNV_PROP_SELECTED_INDEX, 0);
    int32_t cnt = (int32_t)n->child_count;
    if (cnt <= 0 || raw < 0) return -1;
    if (raw >= cnt) raw = cnt - 1;
    if (lnv_wtab_is_page_disabled_(ui, lnv_wtab_child_at_(ui, n, (uint32_t)raw))) {
        return lnv_wtab_find_nearest_enabled_(ui, n, (int32_t)lnv_w_tab_view_page_to_visual_(ui, n, (uint32_t)raw), +1);
    }
    return raw;
}

static const LnvUiTabSwitchOps_ *lnv_wtab_switch_ops_(void);

static void lnv_wtab_sync_child_visibility_(LnvUi *ui, LnvNode tab_h, int32_t active_idx)
{
    LnvUiNode_ *n = lnv_ui_get_node_(ui, tab_h);
    LnvUiNode_ *page = n != NULL && active_idx >= 0 ? lnv_wtab_child_at_(ui, n, (uint32_t)active_idx) : NULL;
    LnvUiTabViewState_ *st;
    LnvNode ch, prev_seen, seen = { 0u };
    if (n == NULL) return;
    st = (LnvUiTabViewState_ *)n->widget_state;
    prev_seen = st->in_view;
    /* That one first: a field in the other one that loses the focus tells the application, which can move pages. */
    if (page != NULL) seen = page->self_handle;
    st->in_view = seen;
    if (seen.id != 0u && seen.id != prev_seen.id) {
        lnv_uitsw_mru_touch_(ui, n, lnv_wtab_switch_ops_(), seen.id);
    }
    if (page != NULL && (page->flags & LNV_UI_NODE_FLAG_HIDDEN_BY_PARENT) != 0u) {
        lnv_ui_show_child_(ui, page, true);
        lnv_ui_mark_node_dirty_handle_(ui, seen, LNV_UI_DIRTY_MEASURE | LNV_UI_DIRTY_ARRANGE | LNV_UI_DIRTY_RENDER | LNV_UI_DIRTY_SEMANTICS);
    }
    ch = n->first_child;
    while (ch.id != 0u) {
        LnvUiNode_ *cn = lnv_ui_get_node_(ui, ch);
        LnvNode next;
        if (cn == NULL) break;
        next = cn->next_sibling;
        if (ch.id != seen.id && (cn->flags & LNV_UI_NODE_FLAG_HIDDEN_BY_PARENT) == 0u) {
            lnv_ui_show_child_(ui, cn, false);
            lnv_ui_mark_node_dirty_handle_(ui, ch, LNV_UI_DIRTY_RENDER | LNV_UI_DIRTY_SEMANTICS);
            if (ui->focused_node.id != 0u && lnv_uiev_is_ancestor_ext_(ui, ch, ui->focused_node)) {
                (void)lnv_node_focus(ui, tab_h, LNV_FOCUS_PROGRAM);
                n = lnv_ui_get_node_(ui, tab_h);
                if (n == NULL) return;
                st = (LnvUiTabViewState_ *)n->widget_state;
                if (st == NULL || st->in_view.id != seen.id) return; /* or another one is in view now */
                ch = n->first_child; /* focus-lost callbacks may have inserted/moved siblings */
                continue;
            }
        }
        ch = next;
    }
}

/* false: the field that has lost the focus with this has told the application, and that has destroyed the TabView, or has brought
 * another page into view: of that one everybody has heard already. */
static bool lnv_wtab_bring_into_view_(LnvUi *ui, LnvNode tab_h, int32_t index)
{
    const LnvUiNode_ *n;
    lnv_wtab_sync_child_visibility_(ui, tab_h, index);
    n = lnv_ui_get_node_(ui, tab_h);
    return n != NULL && ((const LnvUiTabViewState_ *)n->widget_state)->last_selected == index;
}

static float lnv_wtab_target_scroll_for_row_(const LnvUi *ui, const LnvUiNode_ *n, uint32_t row);
static bool lnv_wtab_drag_scroll_to_(LnvUi *ui, LnvUiNode_ *n, float to);

static void lnv_wtab_select_index_(LnvUi *ui, LnvNode tab_h, int32_t new_idx, bool emit_event)
{
    LnvUiNode_ *n = lnv_ui_get_node_(ui, tab_h);
    LnvUiTabViewState_ *st;
    int32_t old_idx;
    LnvNode old_view;
    bool changed;
    if (n == NULL) return;
    st = (LnvUiTabViewState_ *)n->widget_state;
    if (st == NULL) return;

    old_idx = st->last_selected;
    old_view = st->in_view;
    if (new_idx >= 0 && (uint32_t)new_idx < n->child_count) {
        if (lnv_wtab_is_page_disabled_(ui, lnv_wtab_child_at_(ui, n, (uint32_t)new_idx))) return;
    }

    st->suppressing_change = true;
    (void)lnv_node_set_int(ui, tab_h, LNV_PROP_SELECTED_INDEX, new_idx);
    /* The write can run user code (bindings) that destroys the TabView, and lnv_node_set_int may then free
       its state: look both up again before touching them (ui_internal.h, re-entrancy rules). */
    n = lnv_ui_get_node_(ui, tab_h);
    if (n == NULL) return;
    st = (LnvUiTabViewState_ *)n->widget_state;
    if (st == NULL) return;
    st->suppressing_change = false;
    new_idx = lnv_wtab_effective_selected_(ui, n); /* a model can have written something else in there */
    st->last_selected = new_idx;
    if (!lnv_wtab_bring_into_view_(ui, tab_h, new_idx)) return;
    n = lnv_ui_get_node_(ui, tab_h);
    st = (LnvUiTabViewState_ *)n->widget_state;
    if (st->in_view.id != old_view.id || (old_view.id == 0u && new_idx != old_idx)) {
        st->scroll_to_selected = true;
    }
    lnv_ui_mark_node_dirty_handle_(ui, tab_h,
                                   LNV_UI_DIRTY_MEASURE | LNV_UI_DIRTY_ARRANGE | LNV_UI_DIRTY_RENDER |
                                       LNV_UI_DIRTY_SEMANTICS);

    changed = (new_idx != old_idx) || (old_view.id != 0u && st->in_view.id != old_view.id);
    if (changed) {
        if (old_idx >= 0 && old_idx != new_idx) {
            lnv_uisem_notify_state_(ui, lnv_semantic_id_virtual(tab_h, (uint32_t)old_idx + 1u),
                                    LNV_SEM_STATE_SELECTED, 0u);
        }
        if (new_idx >= 0) {
            lnv_uisem_notify_state_(ui, lnv_semantic_id_virtual(tab_h, (uint32_t)new_idx + 1u),
                                    0u, LNV_SEM_STATE_SELECTED);
        }
        lnv_uisem_notify_structure_(ui, tab_h);
        if ((n->states & LNV_STATE_FOCUSED) != 0u) lnv_uisem_notify_focus_(ui);
    }

    if (emit_event && changed) {
        LnvTabChangeEventArgs args;
        args.old_index = old_idx;
        args.new_index = new_idx;
        (void)lnv_uiev_dispatch_ext_(ui, tab_h, LNV_UI_EVENT_TAB_CHANGE, LNV_ROUTING_BUBBLE, &args);
    }
}

static bool lnv_wtab_request_close_(LnvUi *ui, LnvNode tab_h, int32_t idx)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, tab_h);
    const LnvUiNode_ *cn;
    LnvTabCloseEventArgs args;
    if (n == NULL || idx < 0 || (uint32_t)idx >= n->child_count) return false;
    cn = lnv_wtab_child_at_(ui, n, (uint32_t)idx);
    if (cn == NULL || lnv_wtab_is_page_pinned_(ui, cn) ||
        !lnv_wtab_child_bool_(ui, cn, LNV_PROP_TAB_VIEW_CLOSABLE, false)) {
        return false;
    }
    args.index = idx;
    args.page = cn->self_handle;
    (void)lnv_uiev_dispatch_ext_(ui, tab_h, LNV_UI_EVENT_TAB_CLOSE_REQUESTED, LNV_ROUTING_BUBBLE, &args);
    return true;
}

static LnvResult lnv_wtab_ensure_slots_(LnvUi *ui, LnvUiTabViewState_ *st, uint32_t count)
{
    while (st->slots.count < (size_t)count) {
        LnvUiTabSlot_ zero;
        LnvResult r;
        memset(&zero, 0, sizeof(zero));
        r = lnv_vec_push(&st->slots, &zero);
        if (r != LNV_OK) return r;
    }
    (void)ui;
    return LNV_OK;
}

/* What lnv_wtab_order_query_ says, for all tabs; the slots know which ones are pinned. */
static void lnv_wtab_write_order_(LnvUiTabViewState_ *st, uint32_t count)
{
    uint32_t pass, i, at = 0u;
    for (pass = 0u; pass < 2u; ++pass) {
        for (i = 0u; i < count; ++i) {
            LnvUiTabSlot_ *sl = LNV_VEC_AT(&st->slots, LnvUiTabSlot_, i);
            if (sl->pinned != (pass == 0u)) continue;
            sl->vis = at;
            LNV_VEC_AT(&st->slots, LnvUiTabSlot_, at)->page = i;
            at++;
        }
        if (pass == 0u) st->pinned_count = at;
    }
    st->order_count = count;
}

static uint32_t lnv_wtab_resolved_placement_(const LnvUi *ui, const LnvUiNode_ *n)
{
    uint32_t p = lnv_wtab_enum_prop_(ui, n, LNV_PROP_TAB_PLACEMENT, 0u);
    bool is_rtl = (n->layout_cache.direction == 2u);
    /* 0=top, 1=bottom, 2=start(left in LTR / right in RTL), 3=end(right in LTR / left in RTL) */
    if (is_rtl) {
        if (p == 2u) return 3u;
        if (p == 3u) return 2u;
    }
    return p;
}

/* ==== Internal Hooks ========================================================================= */

/* Which child `page` is; -1: none. */
static int32_t lnv_wtab_index_of_(const LnvUi *ui, const LnvUiNode_ *n, LnvNode page)
{
    LnvNode ch = n->first_child;
    int32_t i = 0;
    while (ch.id != 0u && ch.id != page.id) {
        const LnvUiNode_ *cn = lnv_ui_get_node_(ui, ch);
        if (cn == NULL) return -1;
        ch = cn->next_sibling;
        i++;
    }
    return ch.id != 0u ? i : -1;
}

static void lnv_wtab_child_inserted_(LnvUi *ui, LnvNode tab_view, LnvNode child)
{
    LnvUiNode_ *n = lnv_ui_get_node_(ui, tab_view);
    LnvUiNode_ *cn = lnv_ui_get_node_(ui, child);
    LnvUiTabViewState_ *st;
    int32_t now;
    if (n == NULL || n->widget_state == NULL) return;
    st = (LnvUiTabViewState_ *)n->widget_state;
    if (st->in_view.id == 0u) return; /* nobody has viewed a page yet (initial tree / layout setup) */
    if (cn != NULL && child.id != st->in_view.id) {
        lnv_ui_show_child_(ui, cn, false);
    }
    st->hovered_tab = st->hovered_close = -1;
    now = lnv_wtab_index_of_(ui, n, st->in_view);
    if (now >= 0 && now != st->last_selected) {
        lnv_wtab_select_index_(ui, tab_view, now, true);
    }
}

static void lnv_wtab_child_removed_(LnvUi *ui, LnvUiNode_ *tab_node, uint32_t removed_index, LnvNode removed_page)
{
    LnvUiTabViewState_ *st;
    int32_t cur_sel, next_sel;
    bool removed_was_viewed;
    if (tab_node == NULL || tab_node->widget_state == NULL) return;
    if (ui->drag != NULL) ui->drag->hooks->nodes_changed(ui, tab_node->self_handle);
    st = (LnvUiTabViewState_ *)tab_node->widget_state;
    lnv_uitsw_mru_remove_(&st->mru, removed_page.id);
    if (ui->tab_switch != NULL) lnv_uitsw_item_removed_(ui, tab_node->self_handle, removed_page.id);
    if (st->pressed_close_page.id == removed_page.id) st->pressed_close_page.id = 0u;
    cur_sel = st->last_selected;
    removed_was_viewed = (st->in_view.id != 0u && st->in_view.id == removed_page.id);
    if (tab_node->child_count == 0u) {
        next_sel = -1;
    } else if (removed_was_viewed || (st->in_view.id == 0u && (int32_t)removed_index == cur_sel)) {
        const LnvUiNode_ *rcn = lnv_ui_get_node_(ui, removed_page);
        bool rem_pin = lnv_wtab_is_page_pinned_(ui, rcn);
        uint32_t tp = 0u, pb = 0u, ub = 0u, idx = 0u;
        LnvNode ch;
        for (ch = tab_node->first_child; ch.id != 0u;) {
            const LnvUiNode_ *cn = lnv_ui_get_node_(ui, ch);
            bool pin;
            if (cn == NULL) break;
            pin = lnv_wtab_is_page_pinned_(ui, cn);
            if (pin) tp++;
            if (idx < removed_index) {
                if (pin) pb++;
                else ub++;
            }
            idx++;
            ch = cn->next_sibling;
        }
        next_sel = lnv_wtab_find_nearest_enabled_(ui, tab_node, (int32_t)(rem_pin ? pb : (tp + ub)), +1);
    } else if (st->in_view.id != 0u) {
        next_sel = lnv_wtab_index_of_(ui, tab_node, st->in_view);
        if (next_sel < 0) next_sel = lnv_wtab_find_nearest_enabled_(ui, tab_node, (int32_t)removed_index, +1);
    } else if ((int32_t)removed_index < cur_sel) {
        next_sel = cur_sel - 1;
    } else {
        next_sel = cur_sel;
    }
    if (st->suppressing_change && !removed_was_viewed &&
        next_sel == lnv_wtab_int_prop_(ui, tab_node, LNV_PROP_SELECTED_INDEX, 0)) {
        return;
    }
    if (removed_was_viewed || next_sel != cur_sel) {
        lnv_wtab_select_index_(ui, tab_node->self_handle, next_sel, true);
    } else {
        lnv_wtab_sync_child_visibility_(ui, tab_node->self_handle, next_sel);
    }
}

static LnvResult lnv_wtab_move_page_(LnvUi *ui, LnvNode tab_view, LnvNode page, LnvNode before)
{
    LnvUiNode_ *n = lnv_ui_get_node_(ui, tab_view);
    const LnvUiNode_ *moved = lnv_ui_get_node_(ui, page);
    LnvUiTabViewState_ *st;
    int32_t now;
    if (n == NULL || moved == NULL) return LNV_ERR_STALE_HANDLE;
    if (moved->next_sibling.id == before.id) return LNV_OK; /* it is there already */
    st = (LnvUiTabViewState_ *)n->widget_state;
    lnv_uitree_move_child_before_(ui, tab_view, page, before);
    st->hovered_tab = st->hovered_close = -1; /* they are other tabs now */
    st->pressed_close_page.id = 0u;
    lnv_ui_mark_node_dirty_(ui, n, LNV_UI_DIRTY_MEASURE | LNV_UI_DIRTY_ARRANGE | LNV_UI_DIRTY_RENDER | LNV_UI_DIRTY_SEMANTICS);
    ui->callback_depth++;
    if (ui->drag != NULL) ui->drag->hooks->nodes_changed(ui, tab_view);
    now = lnv_wtab_index_of_(ui, n, st->in_view);
    /* selectedIndex can be the number of a disabled page, next to the one in view: then only one of the two may be another now. */
    if (now >= 0 && (now != st->last_selected || now != lnv_wtab_int_prop_(ui, n, LNV_PROP_SELECTED_INDEX, 0))) {
        lnv_wtab_select_index_(ui, tab_view, now, true);
    }
    ui->callback_depth--;
    lnv_uisem_notify_structure_(ui, tab_view);
    lnv_ui_flush_deferred_destroys_(ui);
    return LNV_OK;
}

static LnvResult lnv_wtab_set_semantic_value_(LnvUi *ui, LnvNode tab_node, const LnvValue *arg)
{
    LnvUiNode_ *n = lnv_ui_get_node_(ui, tab_node);
    int32_t idx;
    if (n == NULL) return LNV_ERR_STALE_HANDLE;
    if (arg->type == LNV_VALUE_INT32) {
        idx = arg->u.i;
    } else if (arg->type == LNV_VALUE_FLOAT && isfinite(arg->u.f)) {
        idx = (int32_t)lroundf(arg->u.f);
    } else {
        return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "TabView SET_VALUE expects Int32 or Float index");
    }
    if (idx < 0 || (uint32_t)idx >= n->child_count) {
        return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "TabView SET_VALUE index %d out of range", (int)idx);
    }
    if (lnv_wtab_is_page_disabled_(ui, lnv_wtab_child_at_(ui, n, (uint32_t)idx))) {
        return lnv_ui_fail_(ui, LNV_ERR_PRECONDITION, "TabView SET_VALUE target tab %d is disabled", (int)idx);
    }
    lnv_wtab_select_index_(ui, tab_node, idx, true);
    return LNV_OK;
}

/* ==== Widget Callbacks ======================================================================= */

static LnvResult lnv_wtab_init_(const LnvWidgetSelf *self)
{
    LnvUiTabViewState_ *st = (LnvUiTabViewState_ *)self->state;
    memset(st, 0, sizeof(*st));
    lnv_vec_init(&st->slots, self->ui->alloc, sizeof(LnvUiTabSlot_), LNV_ALIGNOF(LnvUiTabSlot_));
    lnv_vec_init(&st->mru, self->ui->alloc, sizeof(uint64_t), LNV_ALIGNOF(uint64_t));
    lnv_strbuf_init(&st->sem_desc, self->ui->alloc);
    st->last_selected = 0;
    st->hovered_tab = -1;
    st->hovered_close = -1;
    return LNV_OK;
}

static void lnv_wtab_fini_(const LnvWidgetSelf *self)
{
    LnvUiTabViewState_ *st = (LnvUiTabViewState_ *)self->state;
    size_t i;
    if (self->ui->tab_switch != NULL) lnv_uitsw_node_leaving_(self->ui, self->node);
    for (i = 0u; i < st->slots.count; ++i) {
        LnvUiTabSlot_ *sl = LNV_VEC_AT(&st->slots, LnvUiTabSlot_, i);
        lnv_w_text_cache_fini_(self->ui, &sl->tc);
    }
    lnv_strbuf_destroy(&st->sem_desc);
    lnv_vec_destroy(&st->mru);
    lnv_vec_destroy(&st->slots);
}

static LnvMeasureResult lnv_wtab_measure_(const LnvWidgetSelf *self, LnvConstraints constraints)
{
    LnvUi *ui = self->ui;
    LnvUiNode_ *n = lnv_ui_get_node_(ui, self->node);
    LnvUiTabViewState_ *st = (LnvUiTabViewState_ *)self->state;
    LnvMeasureResult res;
    uint32_t place, i;
    bool vert;
    int32_t active_idx;
    float bar_w = 0.0f, bar_h = 0.0f, body_w = 0.0f, body_h = 0.0f;
    float sum_tab_w = 0.0f;
    LnvNode ch;

    res.size = lnv_vec2(0.0f, 0.0f);
    res.baseline = 0.0f;
    if (n == NULL) return res;

    lnv_ui_icon_mark_needed_(ui, "close");
    lnv_ui_icon_mark_needed_(ui, "pin");
    lnv_ui_icon_mark_needed_(ui, "chevron-up");
    lnv_ui_icon_mark_needed_(ui, "chevron-down");
    lnv_ui_icon_mark_needed_(ui, "chevron-left");
    lnv_ui_icon_mark_needed_(ui, "chevron-right");

    place = lnv_wtab_resolved_placement_(ui, n);
    vert = (place == 2u || place == 3u);
    st->vertical_bar = vert;

    {
        LnvNode prev_in_view = st->in_view;
        active_idx = lnv_wtab_effective_selected_(ui, n);
        st->last_selected = active_idx;
        lnv_wtab_sync_child_visibility_(ui, n->self_handle, active_idx);
        n = lnv_ui_get_node_(ui, self->node);
        if (n == NULL) return res;
        st = (LnvUiTabViewState_ *)n->widget_state;
        if (st == NULL) return res;
        if (prev_in_view.id != 0u && st->in_view.id != prev_in_view.id) {
            st->scroll_to_selected = true;
        }
    }

    st->order_count = 0u;
    if (lnv_wtab_ensure_slots_(ui, st, n->child_count) != LNV_OK) {
        ui->layout_error = LNV_ERR_OUT_OF_MEMORY;
        return res;
    }

    ch = n->first_child;
    for (i = 0u; i < n->child_count && ch.id != 0u; ++i) {
        LnvUiNode_ *cn = lnv_ui_get_node_(ui, ch);
        LnvUiTabSlot_ *sl = LNV_VEC_AT(&st->slots, LnvUiTabSlot_, i);
        size_t tlen = 0u, ilen = 0u;
        const char *title;
        LnvUiTextParams_ tp;
        LnvMeasureResult tm;
        float w;
        if (cn == NULL) break;
        title = lnv_wtab_child_str_(ui, cn, LNV_PROP_TAB_VIEW_TITLE, &tlen);
        const char *iname = lnv_wtab_child_str_(ui, cn, LNV_PROP_TAB_VIEW_ICON_NAME, &ilen);
        sl->has_icon = (ilen > 0u);
        if (ilen > 0u) {
            lnv_ui_icon_mark_needed_(ui, iname);
        }
        sl->pinned = lnv_wtab_is_page_pinned_(ui, cn);
        sl->dirty = lnv_wtab_child_bool_(ui, cn, LNV_PROP_TAB_VIEW_DIRTY, false);
        sl->closable = !sl->pinned && lnv_wtab_child_bool_(ui, cn, LNV_PROP_TAB_VIEW_CLOSABLE, false);
        sl->disabled = lnv_wtab_child_bool_(ui, cn, LNV_PROP_TAB_VIEW_DISABLED, false);

        memset(&tp, 0, sizeof(tp));
        tp.text = title;
        tp.text_len = tlen;
        tp.max_width = INFINITY;
        tp.max_lines = 1u;
        tm = lnv_w_text_cache_measure_(ui, n, &sl->tc, &tp);

        {
            bool inline_dot = sl->dirty && (sl->pinned || !sl->closable);
            bool has_trail = sl->pinned || sl->closable;
            w = LNV_WTAB_PAD_X * 2.0f + tm.size.x + (sl->has_icon ? LNV_WTAB_ICON_SZ + 6.0f : 0.0f) +
                (inline_dot ? LNV_WTAB_DOT_SZ + 6.0f : 0.0f) +
                (has_trail ? LNV_WTAB_CLOSE_SZ + 6.0f : 0.0f);
        }
        if (w < 64.0f) w = 64.0f;
        sl->natural_extent = vert ? LNV_WTAB_BAR_H : w;
        sum_tab_w += sl->natural_extent;
        ch = cn->next_sibling;
    }
    lnv_wtab_write_order_(st, i);

    if (vert) {
        bar_w = LNV_WTAB_SIDE_BAR_W;
        bar_h = sum_tab_w;
    } else {
        bar_w = sum_tab_w;
        bar_h = LNV_WTAB_BAR_H;
    }

    /* Measure ONLY the active page child (RFC-0014 §7.2). */
    if (active_idx >= 0 && (uint32_t)active_idx < n->child_count) {
        LnvUiNode_ *ac = lnv_wtab_child_at_(ui, n, (uint32_t)active_idx);
        if (ac != NULL && ac->layout_cache.visibility == 0u) {
            LnvConstraints cc;
            LnvMeasureResult cm;
            float aw = isfinite(constraints.max_width) ? fmaxf(0.0f, constraints.max_width - (vert ? bar_w : 0.0f)) : INFINITY;
            float ah = isfinite(constraints.max_height) ? fmaxf(0.0f, constraints.max_height - (vert ? 0.0f : bar_h)) : INFINITY;
            cc.min_width = 0.0f;
            cc.min_height = 0.0f;
            cc.max_width = aw;
            cc.max_height = ah;
            cm = lnv_widget_measure_child(self, ac->self_handle, cc);
            body_w = cm.size.x;
            body_h = cm.size.y;
        }
    }

    {
        float cw = vert ? (bar_w + body_w) : fmaxf(bar_w, body_w);
        float ch_sz = vert ? fmaxf(bar_h, body_h) : (bar_h + body_h);
        res.size.x = fminf(fmaxf(cw, constraints.min_width), constraints.max_width);
        res.size.y = fminf(fmaxf(ch_sz, constraints.min_height), constraints.max_height);
    }
    return res;
}

static void lnv_wtab_arrange_(const LnvWidgetSelf *self, LnvRect content_rect)
{
    LnvUi *ui = self->ui;
    LnvUiNode_ *n = lnv_ui_get_node_(ui, self->node);
    LnvUiTabViewState_ *st = (LnvUiTabViewState_ *)self->state;
    LnvRect cr = content_rect;
    uint32_t place, align, overflow, cnt, i;
    bool vert, is_rtl;
    float total_nat = 0.0f, vp_ext, pos, scale = 1.0f;
    int32_t active_idx;

    if (n == NULL) return;
    place = lnv_wtab_resolved_placement_(ui, n);
    align = lnv_wtab_enum_prop_(ui, n, LNV_PROP_TAB_BAR_ALIGNMENT, 0u);
    overflow = lnv_wtab_enum_prop_(ui, n, LNV_PROP_TAB_OVERFLOW, 0u);
    vert = (place == 2u || place == 3u);
    is_rtl = (n->layout_cache.direction == 2u);
    st->vertical_bar = vert;

    if (place == 0u) {
        st->bar_rect = lnv_rect(cr.x, cr.y, cr.w, fminf(LNV_WTAB_BAR_H, cr.h));
        st->body_rect = lnv_rect(cr.x, cr.y + st->bar_rect.h, cr.w, fmaxf(0.0f, cr.h - st->bar_rect.h));
    } else if (place == 1u) {
        float bh = fminf(LNV_WTAB_BAR_H, cr.h);
        st->body_rect = lnv_rect(cr.x, cr.y, cr.w, fmaxf(0.0f, cr.h - bh));
        st->bar_rect = lnv_rect(cr.x, cr.y + st->body_rect.h, cr.w, bh);
    } else if (place == 2u) {
        float bw = fminf(LNV_WTAB_SIDE_BAR_W, cr.w);
        st->bar_rect = lnv_rect(cr.x, cr.y, bw, cr.h);
        st->body_rect = lnv_rect(cr.x + bw, cr.y, fmaxf(0.0f, cr.w - bw), cr.h);
    } else {
        float bw = fminf(LNV_WTAB_SIDE_BAR_W, cr.w);
        st->body_rect = lnv_rect(cr.x, cr.y, fmaxf(0.0f, cr.w - bw), cr.h);
        st->bar_rect = lnv_rect(cr.x + st->body_rect.w, cr.y, bw, cr.h);
    }

    cnt = n->child_count;
    if (cnt > (uint32_t)st->slots.count) cnt = (uint32_t)st->slots.count;
    for (i = 0u; i < cnt; ++i) {
        total_nat += LNV_VEC_AT(&st->slots, LnvUiTabSlot_, i)->natural_extent;
    }

    vp_ext = vert ? st->bar_rect.h : st->bar_rect.w;
    st->bar_content_extent = total_nat;
    st->has_arrows = (overflow == 0u && total_nat > vp_ext + 0.5f && vp_ext > LNV_WTAB_ARROW_SZ * 2.0f + 16.0f);
    if (st->has_arrows) {
        if (vert) {
            st->arrow_prev_rect = lnv_rect(st->bar_rect.x, st->bar_rect.y, st->bar_rect.w, LNV_WTAB_ARROW_SZ);
            st->arrow_next_rect = lnv_rect(st->bar_rect.x, st->bar_rect.y + st->bar_rect.h - LNV_WTAB_ARROW_SZ,
                                           st->bar_rect.w, LNV_WTAB_ARROW_SZ);
        } else {
            st->arrow_prev_rect = lnv_rect(st->bar_rect.x, st->bar_rect.y, LNV_WTAB_ARROW_SZ, st->bar_rect.h);
            st->arrow_next_rect = lnv_rect(st->bar_rect.x + st->bar_rect.w - LNV_WTAB_ARROW_SZ, st->bar_rect.y,
                                           LNV_WTAB_ARROW_SZ, st->bar_rect.h);
        }
        vp_ext -= LNV_WTAB_ARROW_SZ * 2.0f;
    } else {
        st->arrow_prev_rect = lnv_rect(0.0f, 0.0f, 0.0f, 0.0f);
        st->arrow_next_rect = lnv_rect(0.0f, 0.0f, 0.0f, 0.0f);
    }
    st->bar_viewport_extent = vp_ext;
    active_idx = lnv_wtab_effective_selected_(ui, n);
    if (st->scroll_to_selected && cnt > 0u) {
        st->scroll_to_selected = false;
        if (overflow == 0u && active_idx >= 0 && (uint32_t)active_idx < cnt) {
            float target = lnv_wtab_target_scroll_for_row_(ui, n, (uint32_t)active_idx);
            if (target != st->bar_scroll) {
                st->bar_scroll = target;
                lnv_uiscroll_stop_(ui, self->node);
            }
        }
    }

    if (overflow == 1u && total_nat > vp_ext && total_nat > 0.0f) {
        scale = vp_ext / total_nat;
        st->bar_scroll = 0.0f;
    } else {
        float max_s = fmaxf(0.0f, total_nat - vp_ext);
        if (st->bar_scroll < 0.0f) st->bar_scroll = 0.0f;
        if (st->bar_scroll > max_s) st->bar_scroll = max_s;
    }

    {
        float origin = (vert ? st->bar_rect.y : st->bar_rect.x) + (st->has_arrows ? LNV_WTAB_ARROW_SZ : 0.0f);
        float used_ext = total_nat * scale;
        float free_ext = fmaxf(0.0f, vp_ext - used_ext);
        float start_off = 0.0f;
        bool rtl_horiz = (!vert && is_rtl);
        if (align == 1u) start_off = free_ext * 0.5f;
        else if (align == 2u) start_off = free_ext;
        pos = rtl_horiz ? (origin + vp_ext - start_off + st->bar_scroll) : (origin + start_off - st->bar_scroll);

        for (i = 0u; i < cnt; ++i) {
            uint32_t draw_idx = lnv_w_tab_view_visual_to_page_(ui, n, i);
            LnvUiTabSlot_ *sl = LNV_VEC_AT(&st->slots, LnvUiTabSlot_, draw_idx);
            float ext = (align == 3u && cnt > 0u && total_nat <= vp_ext) ? (vp_ext / (float)cnt) : (sl->natural_extent * scale);
            if (overflow == 1u && ext < LNV_WTAB_MIN_SHRINK_W && !vert) ext = LNV_WTAB_MIN_SHRINK_W;
            if (vert) {
                sl->rect = lnv_rect(st->bar_rect.x, pos, st->bar_rect.w, ext);
                pos += ext;
            } else if (rtl_horiz) {
                sl->rect = lnv_rect(pos - ext, st->bar_rect.y, ext, st->bar_rect.h);
                pos -= ext;
            } else {
                sl->rect = lnv_rect(pos, st->bar_rect.y, ext, st->bar_rect.h);
                pos += ext;
            }
            if (sl->closable) {
                float cx = is_rtl ? (sl->rect.x + 6.0f) : (sl->rect.x + sl->rect.w - LNV_WTAB_CLOSE_SZ - 6.0f);
                float cy = sl->rect.y + (sl->rect.h - LNV_WTAB_CLOSE_SZ) * 0.5f;
                sl->close_rect = lnv_rect(cx, cy, LNV_WTAB_CLOSE_SZ, LNV_WTAB_CLOSE_SZ);
            } else {
                sl->close_rect = lnv_rect(0.0f, 0.0f, 0.0f, 0.0f);
            }
            if (sl->has_icon) {
                float ix = is_rtl ? (sl->rect.x + sl->rect.w - LNV_WTAB_PAD_X - LNV_WTAB_ICON_SZ)
                                  : (sl->rect.x + LNV_WTAB_PAD_X);
                float iy = sl->rect.y + (sl->rect.h - LNV_WTAB_ICON_SZ) * 0.5f;
                sl->icon_rect = lnv_rect(ix, iy, LNV_WTAB_ICON_SZ, LNV_WTAB_ICON_SZ);
            } else {
                sl->icon_rect = lnv_rect(0.0f, 0.0f, 0.0f, 0.0f);
            }
        }
    }

    /* Arrange ONLY the active page child. */
    if (active_idx >= 0 && (uint32_t)active_idx < n->child_count) {
        LnvUiNode_ *ac = lnv_wtab_child_at_(ui, n, (uint32_t)active_idx);
        if (ac != NULL && ac->layout_cache.visibility == 0u) {
            lnv_widget_arrange_child(self, ac->self_handle, st->body_rect);
        }
    }
}

/* Where the tabs are seen, in the control. */
static LnvRect lnv_wtab_strip_(const LnvUiTabViewState_ *st)
{
    LnvRect r = st->bar_rect;
    if (st->has_arrows && st->vertical_bar) {
        r.y += LNV_WTAB_ARROW_SZ;
        r.h = fmaxf(0.0f, r.h - LNV_WTAB_ARROW_SZ * 2.0f);
    } else if (st->has_arrows) {
        r.x += LNV_WTAB_ARROW_SZ;
        r.w = fmaxf(0.0f, r.w - LNV_WTAB_ARROW_SZ * 2.0f);
    }
    return r;
}

/* The tab that the user drags: it is drawn where the pointer has it, and the others make room; LNV_LIST_NO_INDEX: none. */
static uint32_t lnv_wtab_lifted_(const LnvUi *ui, LnvNode tab_view)
{
    return ui->drag != NULL && ui->drag->rows_of.id == tab_view.id ? ui->drag->lift_row : LNV_LIST_NO_INDEX;
}

static void lnv_wtab_draw_(const LnvWidgetSelf *self, LnvCanvas *canvas, LnvRect bounds)
{
    LnvUi *ui = self->ui;
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, self->node);
    const LnvUiTabViewState_ *st = (const LnvUiTabViewState_ *)self->state;
    const uint32_t up = lnv_wtab_lifted_(ui, self->node);
    LnvColor8 bg_bar, bg_active, bg_hover, border_col, fg, muted, disabled_col, accent;
    LnvRect bar_abs, tabs_clip;
    uint32_t cnt, i, k, place;
    int32_t active_idx;
    bool is_rtl;

    if (n == NULL) return;
    bg_bar = lnv_w_theme_color_(ui, n, "color.tab.inactive", lnv_color8(239u, 242u, 246u, 255u));
    bg_active = lnv_w_theme_color_(ui, n, "color.tab.active", lnv_color8(255u, 255u, 255u, 255u));
    bg_hover = lnv_w_theme_color_(ui, n, "color.surfaceHover", lnv_color8(230u, 234u, 240u, 255u));
    border_col = lnv_w_theme_color_(ui, n, "color.border", lnv_color8(203u, 210u, 220u, 255u));
    fg = lnv_w_effective_fg_(ui, n);
    muted = lnv_w_theme_color_(ui, n, "color.textMuted", lnv_color8(90u, 100u, 114u, 255u));
    disabled_col = lnv_w_theme_color_(ui, n, "color.textDisabled", lnv_color8(154u, 164u, 178u, 255u));
    accent = lnv_w_theme_color_(ui, n, "color.accent", lnv_color8(37u, 99u, 235u, 255u));
    place = lnv_wtab_resolved_placement_(ui, n);
    is_rtl = (n->layout_cache.direction == 2u);
    active_idx = st->last_selected;

    LnvPaint p_bar = lnv_paint_solid(bg_bar);
    LnvPaint p_active = lnv_paint_solid(bg_active);
    LnvPaint p_hover = lnv_paint_solid(bg_hover);
    LnvPaint p_border = lnv_paint_solid(border_col);
    LnvPaint p_accent = lnv_paint_solid(accent);
    bar_abs = lnv_rect(bounds.x + st->bar_rect.x, bounds.y + st->bar_rect.y, st->bar_rect.w, st->bar_rect.h);
    lnv_canvas_fill_rect(canvas, bar_abs, &p_bar);

    /* Separator between tab bar and body */
    {
        float tv_scale = lnv_ui_effective_content_scale_(self->ui, n->self_handle);
        if (place == 0u) {
            lnv_canvas_fill_rect(canvas, lnv_w_snap_hrule_(bar_abs.x, bar_abs.y + bar_abs.h - 1.0f, bar_abs.w, 1.0f, tv_scale), &p_border);
        } else if (place == 1u) {
            lnv_canvas_fill_rect(canvas, lnv_w_snap_hrule_(bar_abs.x, bar_abs.y, bar_abs.w, 1.0f, tv_scale), &p_border);
        } else if (place == 2u) {
            lnv_canvas_fill_rect(canvas, lnv_w_snap_vrule_(bar_abs.x + bar_abs.w - 1.0f, bar_abs.y, 1.0f, bar_abs.h, tv_scale), &p_border);
        } else {
            lnv_canvas_fill_rect(canvas, lnv_w_snap_vrule_(bar_abs.x, bar_abs.y, 1.0f, bar_abs.h, tv_scale), &p_border);
        }
    }

    tabs_clip = lnv_wtab_strip_(st);
    tabs_clip.x += bounds.x;
    tabs_clip.y += bounds.y;
    lnv_uidraw_push_clip_rect_(ui, canvas, tabs_clip);
    cnt = n->child_count;
    if (cnt > (uint32_t)st->slots.count) cnt = (uint32_t)st->slots.count;
    for (k = 0u; k <= cnt; ++k) {
        const bool lifted = k == cnt; /* that one comes last, over the others */
        const LnvUiTabSlot_ *sl;
        const LnvUiNode_ *cn;
        LnvVec2 o = lnv_vec2(bounds.x, bounds.y);
        LnvRect tr;
        i = lifted ? up : lnv_w_tab_view_visual_to_page_(ui, n, k);
        if (i >= cnt || (!lifted && i == up)) continue;
        sl = LNV_VEC_AT(&st->slots, LnvUiTabSlot_, i);
        cn = lnv_wtab_child_at_(ui, n, i);
        if (up != LNV_LIST_NO_INDEX) {
            const LnvVec2 by = ui->drag->hooks->tab_shift(ui, n, i);
            o = lnv_vec2(o.x + by.x, o.y + by.y);
        }
        tr = lnv_rect(o.x + sl->rect.x, o.y + sl->rect.y, sl->rect.w, sl->rect.h);
        bool is_sel = ((int32_t)i == active_idx);
        bool is_hov = lifted || ((int32_t)i == st->hovered_tab && !sl->disabled);
        LnvColor8 tcol = sl->disabled ? disabled_col : (is_sel ? fg : muted);
        LnvColor8 dcol = sl->disabled ? disabled_col : accent;
        bool inline_dot = sl->dirty && (sl->pinned || !sl->closable);
        bool has_trail = sl->pinned || (sl->closable && sl->close_rect.w > 0.0f);
        float text_x, trail_reserve = has_trail ? (LNV_WTAB_CLOSE_SZ + 8.0f) : LNV_WTAB_PAD_X;

        if (is_sel) {
            lnv_canvas_fill_rect(canvas, tr, &p_active);
            if (place == 0u) {
                lnv_canvas_fill_rect(canvas, lnv_rect(tr.x, tr.y + tr.h - 2.0f, tr.w, 2.0f), &p_accent);
            } else if (place == 1u) {
                lnv_canvas_fill_rect(canvas, lnv_rect(tr.x, tr.y, tr.w, 2.0f), &p_accent);
            } else if (place == 2u) {
                lnv_canvas_fill_rect(canvas, lnv_rect(tr.x + tr.w - 2.0f, tr.y, 2.0f, tr.h), &p_accent);
            } else {
                lnv_canvas_fill_rect(canvas, lnv_rect(tr.x, tr.y, 2.0f, tr.h), &p_accent);
            }
        } else if (is_hov) {
            lnv_canvas_fill_rect(canvas, tr, &p_hover);
            tcol = lnv_w_on_fill_(ui, n, tcol, bg_hover);
            dcol = lnv_w_on_fill_(ui, n, dcol, bg_hover);
        }

        text_x = is_rtl ? (tr.x + tr.w - LNV_WTAB_PAD_X) : (tr.x + LNV_WTAB_PAD_X);
        if (sl->has_icon && cn != NULL) {
            size_t ilen = 0u;
            const char *iname = lnv_wtab_child_str_(ui, cn, LNV_PROP_TAB_VIEW_ICON_NAME, &ilen);
            LnvRect ib = lnv_rect(o.x + sl->icon_rect.x, o.y + sl->icon_rect.y,
                                  sl->icon_rect.w, sl->icon_rect.h);
            lnv_ui_icon_draw_(ui, canvas, iname, ib, tcol);
            if (is_rtl) {
                text_x -= LNV_WTAB_ICON_SZ + 6.0f;
            } else {
                text_x += LNV_WTAB_ICON_SZ + 6.0f;
            }
        }
        {
            float dot_reserve = inline_dot ? (LNV_WTAB_DOT_SZ + 6.0f) : 0.0f;
            float clip_x0 = is_rtl ? (tr.x + trail_reserve + dot_reserve) : text_x;
            float clip_x1 = is_rtl ? text_x : (tr.x + tr.w - trail_reserve - dot_reserve);
            LnvRect tclip = lnv_rect(clip_x0, tr.y, fmaxf(0.0f, clip_x1 - clip_x0), tr.h);
            if (sl->tc.valid) {
                float ty = tr.y + (tr.h - sl->tc.measured_h) * 0.5f;
                float max_tx = is_rtl ? (text_x - sl->tc.measured_w) : text_x;
                lnv_w_text_cache_draw_(ui, canvas, &sl->tc, lnv_vec2(max_tx, ty), tclip, true, tcol);
            }
            if (inline_dot) {
                float drawn_w = sl->tc.valid ? fminf(sl->tc.measured_w, tclip.w) : 0.0f;
                float dx = is_rtl ? (text_x - drawn_w - 5.0f - LNV_WTAB_DOT_SZ) : (text_x + drawn_w + 5.0f);
                float dy = tr.y + (tr.h - LNV_WTAB_DOT_SZ) * 0.5f;
                LnvPaint pdot = lnv_paint_solid(dcol);
                lnv_canvas_fill_ellipse(canvas, lnv_rect(dx, dy, LNV_WTAB_DOT_SZ, LNV_WTAB_DOT_SZ), &pdot);
            }
        }
        if (sl->pinned) {
            float px = is_rtl ? (tr.x + 6.0f) : (tr.x + tr.w - LNV_WTAB_CLOSE_SZ - 6.0f);
            float py = tr.y + (tr.h - LNV_WTAB_CLOSE_SZ) * 0.5f;
            LnvRect ir = lnv_rect(px + 2.0f, py + 2.0f, LNV_WTAB_CLOSE_SZ - 4.0f, LNV_WTAB_CLOSE_SZ - 4.0f);
            lnv_ui_icon_draw_(ui, canvas, "pin", ir, tcol);
        } else if (sl->closable && sl->close_rect.w > 0.0f) {
            LnvRect cr = lnv_rect(o.x + sl->close_rect.x, o.y + sl->close_rect.y,
                                  sl->close_rect.w, sl->close_rect.h);
            bool show_x = !sl->dirty || ((int32_t)i == st->hovered_tab) ||
                          (is_sel && (n->states & LNV_STATE_FOCUSED) != 0u) ||
                          (cn != NULL && st->pressed_close_page.id == cn->self_handle.id);
            if (show_x) {
                LnvRect ir = lnv_rect(cr.x + 3.0f, cr.y + 3.0f, cr.w - 6.0f, cr.h - 6.0f);
                if ((int32_t)i == st->hovered_close) {
                    lnv_canvas_fill_rounded_rect(canvas, cr, lnv_corner_radii(3.0f), &p_hover);
                    lnv_ui_icon_draw_(ui, canvas, "close", ir, lnv_w_on_fill_(ui, n, tcol, bg_hover));
                } else {
                    lnv_ui_icon_draw_(ui, canvas, "close", ir, tcol);
                }
            } else {
                float dx = cr.x + (cr.w - LNV_WTAB_DOT_SZ) * 0.5f;
                float dy = cr.y + (cr.h - LNV_WTAB_DOT_SZ) * 0.5f;
                LnvPaint pdot = lnv_paint_solid(dcol);
                lnv_canvas_fill_ellipse(canvas, lnv_rect(dx, dy, LNV_WTAB_DOT_SZ, LNV_WTAB_DOT_SZ), &pdot);
            }
        }
    }
    lnv_canvas_pop(canvas);

    if (st->has_arrows) {
        LnvRect pabs = lnv_rect(bounds.x + st->arrow_prev_rect.x, bounds.y + st->arrow_prev_rect.y,
                                st->arrow_prev_rect.w, st->arrow_prev_rect.h);
        LnvRect nabs = lnv_rect(bounds.x + st->arrow_next_rect.x, bounds.y + st->arrow_next_rect.y,
                                st->arrow_next_rect.w, st->arrow_next_rect.h);
        lnv_canvas_fill_rect(canvas, pabs, &p_bar);
        lnv_canvas_fill_rect(canvas, nabs, &p_bar);
        lnv_ui_icon_draw_(ui, canvas, st->vertical_bar ? "chevron-up" : "chevron-left",
                         lnv_rect(pabs.x + 5.0f, pabs.y + 5.0f, pabs.w - 10.0f, pabs.h - 10.0f), fg);
        lnv_ui_icon_draw_(ui, canvas, st->vertical_bar ? "chevron-down" : "chevron-right",
                         lnv_rect(nabs.x + 5.0f, nabs.y + 5.0f, nabs.w - 10.0f, nabs.h - 10.0f), fg);
    }

    if ((n->states & LNV_STATE_FOCUS_VISIBLE) != 0u) {
        lnv_w_draw_focus_ring_(ui, n, canvas, bar_abs, lnv_corner_radii(2.0f));
    }
}

static int32_t lnv_wtab_hit_tab_(const LnvUiNode_ *n, const LnvUiTabViewState_ *st, LnvVec2 pt, bool *out_close)
{
    uint32_t cnt = n->child_count;
    uint32_t i;
    if (out_close != NULL) *out_close = false;
    if (!lnv_wtab_pt_in_(pt, st->bar_rect)) return -1;
    if (st->has_arrows && (lnv_wtab_pt_in_(pt, st->arrow_prev_rect) || lnv_wtab_pt_in_(pt, st->arrow_next_rect))) {
        return -1;
    }
    if (cnt > (uint32_t)st->slots.count) cnt = (uint32_t)st->slots.count;
    for (i = 0u; i < cnt; ++i) {
        const LnvUiTabSlot_ *sl = LNV_VEC_AT(&st->slots, LnvUiTabSlot_, i);
        if (lnv_wtab_pt_in_(pt, sl->rect)) {
            if (out_close != NULL && sl->closable && lnv_wtab_pt_in_(pt, sl->close_rect)) {
                *out_close = true;
            }
            return (int32_t)i;
        }
    }
    return -1;
}

static bool lnv_wtab_on_event_(const LnvWidgetSelf *self, LnvUiEvent *event)
{
    LnvUi *ui = self->ui;
    LnvUiNode_ *n = lnv_ui_get_node_(ui, self->node);
    LnvUiTabViewState_ *st = (LnvUiTabViewState_ *)self->state;
    if (n == NULL) return false;

    if (event->type == LNV_UI_EVENT_POINTER_MOVE && event->target.id == self->node.id) {
        bool on_close = false;
        int32_t ht = lnv_wtab_hit_tab_(n, st, event->position, &on_close);
        int32_t hc = on_close ? ht : -1;
        if (ht != st->hovered_tab || hc != st->hovered_close) {
            st->hovered_tab = ht;
            st->hovered_close = hc;
            lnv_ui_mark_node_dirty_(ui, n, LNV_UI_DIRTY_RENDER);
        }
        return false;
    }

    if (event->type == LNV_UI_EVENT_POINTER_LEAVE && event->target.id == self->node.id) {
        if (st->hovered_tab != -1 || st->hovered_close != -1) {
            st->hovered_tab = -1;
            st->hovered_close = -1;
            lnv_ui_mark_node_dirty_(ui, n, LNV_UI_DIRTY_RENDER);
        }
        return false;
    }

    if (event->type == LNV_UI_EVENT_POINTER_DOWN && event->input != NULL && event->target.id == self->node.id) {
        const LnvPointerEventData *pe = &event->input->u.pointer;
        LnvVec2 pt = event->position;
        if (pe->button == LNV_BUTTON_LEFT && st->has_arrows) {
            float dir = (!st->vertical_bar && n->layout_cache.direction == 2u) ? -1.0f : 1.0f;
            if (lnv_wtab_pt_in_(pt, st->arrow_prev_rect)) {
                (void)lnv_wtab_drag_scroll_to_(ui, n, st->bar_scroll - dir * LNV_WTAB_ARROW_STEP);
                return true;
            }
            if (lnv_wtab_pt_in_(pt, st->arrow_next_rect)) {
                (void)lnv_wtab_drag_scroll_to_(ui, n, st->bar_scroll + dir * LNV_WTAB_ARROW_STEP);
                return true;
            }
        }
        {
            bool on_close = false;
            int32_t ht = lnv_wtab_hit_tab_(n, st, pt, &on_close);
            if (ht >= 0) {
                if (pe->button == LNV_BUTTON_MIDDLE) {
                    return lnv_wtab_request_close_(ui, self->node, ht);
                }
                if (pe->button == LNV_BUTTON_LEFT) {
                    const LnvUiNode_ *hit_cn = lnv_wtab_child_at_(ui, n, (uint32_t)ht);
                    LnvNode hit_page = { 0u };
                    if (hit_cn != NULL) hit_page = hit_cn->self_handle;
                    (void)lnv_uiev_can_reorder_(ui, n); /* tells the application if it has forgotten something */
                    (void)lnv_node_focus(ui, self->node, LNV_FOCUS_POINTER);
                    n = lnv_ui_get_node_(ui, self->node);
                    if (n == NULL) return true;
                    st = (LnvUiTabViewState_ *)n->widget_state;
                    if (st == NULL) return true;
                    st->pressed_close_page.id = on_close ? hit_page.id : 0u;
                    if (on_close) lnv_ui_mark_node_dirty_(ui, n, LNV_UI_DIRTY_RENDER);
                    if (!on_close) {
                        int32_t cur_idx = lnv_wtab_index_of_(ui, n, hit_page);
                        if (cur_idx >= 0) lnv_wtab_select_index_(ui, self->node, cur_idx, true);
                    }
                    return true;
                }
            }
        }
        return false;
    }

    if (event->type == LNV_UI_EVENT_POINTER_UP && event->input != NULL && event->target.id == self->node.id) {
        const LnvPointerEventData *pe = &event->input->u.pointer;
        if (pe->button == LNV_BUTTON_LEFT && st->pressed_close_page.id != 0u) {
            LnvNode pc_page = st->pressed_close_page;
            bool on_close = false;
            int32_t ht = lnv_wtab_hit_tab_(n, st, event->position, &on_close);
            const LnvUiNode_ *hit_cn = (on_close && ht >= 0) ? lnv_wtab_child_at_(ui, n, (uint32_t)ht) : NULL;
            st->pressed_close_page.id = 0u;
            lnv_ui_mark_node_dirty_(ui, n, LNV_UI_DIRTY_RENDER);
            if (hit_cn != NULL && hit_cn->self_handle.id == pc_page.id) {
                (void)lnv_wtab_request_close_(ui, self->node, ht);
            }
            return true;
        }
        st->pressed_close_page.id = 0u;
        return false;
    }

    if (event->type == LNV_UI_EVENT_POINTER_CANCEL) {
        if (st->pressed_close_page.id != 0u) {
            st->pressed_close_page.id = 0u;
            lnv_ui_mark_node_dirty_(ui, n, LNV_UI_DIRTY_RENDER);
        }
        return false;
    }

    if (event->type == LNV_UI_EVENT_POINTER_WHEEL && event->input != NULL && event->target.id == self->node.id) {
        if (lnv_wtab_pt_in_(event->position, st->bar_rect) &&
            lnv_wtab_enum_prop_(ui, n, LNV_PROP_TAB_OVERFLOW, 0u) == 0u) {
            if (st->bar_content_extent > st->bar_viewport_extent) {
                LnvVec2 wheel = lnv_uiev_wheel_delta_(event->input, lnv_vec2(st->bar_viewport_extent,
                                                                             st->bar_viewport_extent));
                if (!st->vertical_bar && n->layout_cache.direction == 2u) wheel.x = -wheel.x;
                return lnv_wtab_drag_scroll_to_(ui, n, st->bar_scroll + (fabsf(wheel.x) > fabsf(wheel.y) ? wheel.x : wheel.y));
            }
        }
        return false;
    }

    if (event->type == LNV_UI_EVENT_KEY_DOWN && event->input != NULL) {
        const LnvKeyEventData *ke = &event->input->u.key;
        /* Ctrl+Tab / Ctrl+Shift+Tab works from anywhere inside TabView or its descendants (RFC-0014 §7.2, RFC-0028 §8.3). */
        if (ke->key == LNV_KEY_TAB && (ke->mods & LNV_MOD_CTRL) != 0u &&
            (ke->mods & (LNV_MOD_ALT | LNV_MOD_SUPER)) == 0u) {
            int step = ((ke->mods & LNV_MOD_SHIFT) != 0u) ? -1 : +1;
            if (lnv_wtab_enum_prop_(ui, n, LNV_PROP_TAB_SWITCH_MODE, LNV_PROP_TAB_SWITCH_MODE_LINEAR) ==
                LNV_PROP_TAB_SWITCH_MODE_MRU) {
                return lnv_uitsw_begin_(ui, self->node, lnv_wtab_switch_ops_(), step, event->input->timestamp_ns);
            }
            {
                int32_t next = lnv_wtab_step_enabled_(ui, n, st->last_selected, step, true);
                lnv_wtab_select_index_(ui, self->node, next, true);
            }
            return true;
        }
        /* Tab-bar-focused navigation (only when TabView itself holds focus). */
        if (event->target.id == self->node.id) {
            bool is_rtl = (n->layout_cache.direction == 2u);
            LnvKey prev_k = st->vertical_bar ? LNV_KEY_UP : (is_rtl ? LNV_KEY_RIGHT : LNV_KEY_LEFT);
            LnvKey next_k = st->vertical_bar ? LNV_KEY_DOWN : (is_rtl ? LNV_KEY_LEFT : LNV_KEY_RIGHT);
            if (lnv_uiev_reorder_key_(ui, n, ke)) return true;
            if (ke->key == next_k) {
                int32_t next = lnv_wtab_step_enabled_(ui, n, st->last_selected, +1, false);
                lnv_wtab_select_index_(ui, self->node, next, true);
                return true;
            }
            if (ke->key == prev_k) {
                int32_t prev = lnv_wtab_step_enabled_(ui, n, st->last_selected, -1, false);
                lnv_wtab_select_index_(ui, self->node, prev, true);
                return true;
            }
            if (ke->key == LNV_KEY_HOME) {
                int32_t first = lnv_wtab_find_nearest_enabled_(ui, n, 0, +1);
                lnv_wtab_select_index_(ui, self->node, first, true);
                return true;
            }
            if (ke->key == LNV_KEY_END) {
                int32_t last = lnv_wtab_find_nearest_enabled_(ui, n, (int32_t)n->child_count - 1, -1);
                lnv_wtab_select_index_(ui, self->node, last, true);
                return true;
            }
            if (ke->key == LNV_KEY_DELETE ||
                ((ke->key == (LnvKey)'w' || ke->key == (LnvKey)'W') && (ke->mods & LNV_MOD_CTRL) != 0u)) {
                return lnv_wtab_request_close_(ui, self->node, st->last_selected);
            }
        }
    }

    return false;
}

static void lnv_wtab_on_prop_changed_(const LnvWidgetSelf *self, LnvPropId prop_id)
{
    LnvUi *ui = self->ui;
    LnvUiNode_ *n = lnv_ui_get_node_(ui, self->node);
    LnvUiTabViewState_ *st = (LnvUiTabViewState_ *)self->state;
    if (n == NULL || st == NULL) return;
    if (prop_id == LNV_PROP_TAB_SWITCH_MODE) {
        bool to_mru = lnv_wtab_enum_prop_(ui, n, LNV_PROP_TAB_SWITCH_MODE, LNV_PROP_TAB_SWITCH_MODE_LINEAR) ==
                      LNV_PROP_TAB_SWITCH_MODE_MRU;
        uint64_t act = st->in_view.id;
        if (act == 0u) {
            int32_t eff = lnv_wtab_effective_selected_(ui, n);
            const LnvUiNode_ *cn = eff >= 0 ? lnv_wtab_child_at_(ui, n, (uint32_t)eff) : NULL;
            if (cn != NULL) act = cn->self_handle.id;
        }
        lnv_uitsw_mru_reset_mode_(ui, self->node, &st->mru, to_mru, act);
        return;
    }
    if (prop_id == LNV_PROP_SELECTED_INDEX && !st->suppressing_change) {
        int32_t old_idx = st->last_selected;
        LnvNode old_view = st->in_view;
        int32_t eff = lnv_wtab_effective_selected_(ui, n);
        st->last_selected = eff;
        if (lnv_wtab_bring_into_view_(ui, self->node, eff)) {
            n = lnv_ui_get_node_(ui, self->node);
            st = n != NULL ? (LnvUiTabViewState_ *)n->widget_state : NULL;
            if (st != NULL && (st->in_view.id != old_view.id || (old_view.id == 0u && eff != old_idx))) {
                st->scroll_to_selected = true;
            }
            if (eff != old_idx) {
                LnvTabChangeEventArgs args;
                args.old_index = old_idx;
                args.new_index = eff;
                (void)lnv_uiev_dispatch_ext_(ui, self->node, LNV_UI_EVENT_TAB_CHANGE, LNV_ROUTING_BUBBLE, &args);
            }
        }
    }
}

static void lnv_wtab_semantics_(const LnvWidgetSelf *self, LnvSemantics *out)
{
    LnvUi *ui = self->ui;
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, self->node);
    int32_t sel;
    if (n == NULL) return;
    out->role = LNV_ROLE_TAB_LIST;
    if (n->child_count == 0u) {
        out->value = NAN;
        out->min_value = NAN;
        out->max_value = NAN;
        out->value_text = NULL;
        return;
    }
    sel = lnv_wtab_effective_selected_(ui, n);
    out->min_value = 0.0f;
    out->max_value = (float)(n->child_count - 1u);
    out->value = (sel >= 0) ? (float)sel : NAN;
    if (sel >= 0 && (uint32_t)sel < n->child_count) {
        size_t tlen = 0u;
        const char *title = lnv_wtab_child_str_(ui, lnv_wtab_child_at_(ui, n, (uint32_t)sel),
                                                LNV_PROP_TAB_VIEW_TITLE, &tlen);
        out->value_text = (tlen > 0u) ? title : NULL;
    }
    out->actions |= LNV_SEM_ACTION_SET_VALUE;
}

static uint32_t lnv_wtab_sem_virtual_children_(const LnvWidgetSelf *self, uint32_t *out_sub_ids, uint32_t max)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    uint32_t i, wn;
    if (n == NULL) return 0u;
    if (out_sub_ids != NULL && max > 0u) {
        wn = n->child_count < max ? n->child_count : max;
        for (i = 0u; i < wn; ++i) out_sub_ids[i] = lnv_w_tab_view_visual_to_page_(self->ui, n, i) + 1u;
    }
    return n->child_count;
}

static LnvResult lnv_wtab_sem_info_(const LnvWidgetSelf *self, uint32_t sub_id, LnvSemanticInfo *io_info)
{
    const LnvUi *ui = self->ui;
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, self->node);
    const LnvUiTabViewState_ *st = (const LnvUiTabViewState_ *)self->state;
    uint32_t idx;
    const LnvUiNode_ *cn;
    size_t tlen = 0u;
    const char *title;
    int32_t eff_sel;

    if (n == NULL || st == NULL) return LNV_ERR_STALE_HANDLE;
    if (sub_id == 0u) {
        io_info->flags |= st->vertical_bar ? LNV_SEM_FLAG_VERTICAL : LNV_SEM_FLAG_HORIZONTAL;
        return LNV_OK;
    }

    idx = sub_id - 1u;
    if (idx >= n->child_count) return LNV_ERR_NOT_FOUND;
    cn = lnv_wtab_child_at_(ui, n, idx);
    if (cn == NULL) return LNV_ERR_NOT_FOUND;

    eff_sel = lnv_wtab_effective_selected_(ui, n);
    title = lnv_wtab_child_str_(ui, cn, LNV_PROP_TAB_VIEW_TITLE, &tlen);
    {
        size_t dlen = 0u;
        const char *base_desc = lnv_wtab_child_str_(ui, cn, LNV_PROP_ACCESSIBLE_DESCRIPTION, &dlen);
        bool is_pin = lnv_wtab_is_page_pinned_(ui, cn);
        bool is_dirty = lnv_wtab_child_bool_(ui, cn, LNV_PROP_TAB_VIEW_DIRTY, false);
        LnvUiTabViewState_ *mst = (LnvUiTabViewState_ *)self->state;
        io_info->base.description = lnv_w_tab_sem_desc_(ui, &mst->sem_desc, dlen > 0u ? base_desc : NULL, is_pin, is_dirty);
    }

    io_info->base.role = LNV_ROLE_TAB;
    io_info->base.name = (tlen > 0u) ? title : "Tab";
    io_info->set_size = n->child_count;
    io_info->pos_in_set = lnv_w_tab_view_page_to_visual_(ui, n, idx) + 1u;
    io_info->controls = lnv_semantic_id_node(cn->self_handle);
    io_info->flags |= st->vertical_bar ? LNV_SEM_FLAG_VERTICAL : LNV_SEM_FLAG_HORIZONTAL;
    io_info->base.states |= LNV_SEM_STATE_FOCUSABLE;
    if (lnv_wtab_is_page_disabled_(ui, cn)) {
        io_info->base.states |= LNV_SEM_STATE_DISABLED;
    }
    if ((int32_t)idx == eff_sel) {
        io_info->base.states |= LNV_SEM_STATE_SELECTED;
        if ((n->states & LNV_STATE_FOCUSED) != 0u) {
            io_info->base.states |= LNV_SEM_STATE_FOCUSED;
        }
    }
    io_info->base.actions = LNV_SEM_ACTION_SELECT | LNV_SEM_ACTION_CLICK | LNV_SEM_ACTION_FOCUS;
    if (lnv_uiev_can_reorder_(self->ui, n)) io_info->base.actions |= LNV_SEM_ACTION_MOVE_BACKWARD | LNV_SEM_ACTION_MOVE_FORWARD;
    if (n->layout.has_arranged && (size_t)idx < st->slots.count) {
        LnvRect wb = lnv_node_window_bounds(ui, self->node);
        const LnvUiTabSlot_ *slot = LNV_VEC_AT(&st->slots, LnvUiTabSlot_, idx);
        io_info->bounds_dip = lnv_rect(wb.x + slot->rect.x, wb.y + slot->rect.y, slot->rect.w, slot->rect.h);
    }
    return LNV_OK;
}

static LnvResult lnv_wtab_sem_action_(const LnvWidgetSelf *self, uint32_t sub_id, uint32_t action, const LnvValue *arg)
{
    LnvUi *ui = self->ui;
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, self->node);
    uint32_t idx;
    const LnvUiNode_ *cn;
    (void)arg;

    if (sub_id == 0u) return LNV_ERR_UNSUPPORTED;
    if (n == NULL) return LNV_ERR_STALE_HANDLE;
    idx = sub_id - 1u;
    if (idx >= n->child_count) return LNV_ERR_NOT_FOUND;
    cn = lnv_wtab_child_at_(ui, n, idx);
    if (cn == NULL) return LNV_ERR_NOT_FOUND;
    if (lnv_wtab_is_page_disabled_(ui, cn)) return LNV_ERR_PRECONDITION;

    if (action == LNV_SEM_ACTION_SELECT || action == LNV_SEM_ACTION_CLICK) {
        lnv_wtab_select_index_(ui, self->node, (int32_t)idx, true);
        return LNV_OK;
    }
    if (action == LNV_SEM_ACTION_MOVE_BACKWARD || action == LNV_SEM_ACTION_MOVE_FORWARD) return lnv_uiev_reorder_action_(ui, n, idx, action);
    if (action == LNV_SEM_ACTION_FOCUS) {
        lnv_wtab_select_index_(ui, self->node, (int32_t)idx, true);
        {
            LnvResult fr = lnv_node_focus(ui, self->node, LNV_FOCUS_PROGRAM);
            if (fr == LNV_OK) lnv_uisem_notify_focus_(ui);
            return fr;
        }
    }
    return LNV_ERR_UNSUPPORTED;
}

static uint32_t lnv_wtab_sem_focused_sub_id_(const LnvWidgetSelf *self)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    int32_t eff;
    if (n == NULL || n->child_count == 0u) return 0u;
    eff = lnv_wtab_effective_selected_(self->ui, n);
    return (eff >= 0 && (uint32_t)eff < n->child_count) ? ((uint32_t)eff + 1u) : 0u;
}

static uint32_t lnv_wtab_sem_hit_test_sub_id_(const LnvWidgetSelf *self, LnvVec2 local_point)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    const LnvUiTabViewState_ *st = (const LnvUiTabViewState_ *)self->state;
    uint32_t i, cnt;
    if (n == NULL || st == NULL) return 0u;
    if (!lnv_wtab_pt_in_(local_point, st->bar_rect)) return 0u;
    cnt = n->child_count < (uint32_t)st->slots.count ? n->child_count : (uint32_t)st->slots.count;
    for (i = 0u; i < cnt; ++i) {
        const LnvUiTabSlot_ *slot = LNV_VEC_AT(&st->slots, LnvUiTabSlot_, i);
        if (lnv_wtab_pt_in_(local_point, slot->rect)) return i + 1u;
    }
    return 0u;
}

/* ==== Shared MRU Ctrl+Tab Switcher Adapter (ui_tab_switch.c) ================================= */

static LnvResult lnv_wtab_sw_collect_(const LnvUi *ui, const LnvUiNode_ *n, LnvVec *out_keys, uint64_t *out_active_key)
{
    uint32_t pass;
    int32_t eff = lnv_wtab_effective_selected_(ui, n);
    *out_active_key = 0u;
    for (pass = 0u; pass < 2u; ++pass) {
        uint32_t pg = 0u;
        LnvNode ch;
        for (ch = n->first_child; ch.id != 0u; pg++) {
            const LnvUiNode_ *cn = lnv_ui_get_node_(ui, ch);
            if (cn == NULL) break;
            if (lnv_wtab_is_page_pinned_(ui, cn) == (pass == 0u) && !lnv_wtab_is_page_disabled_(ui, cn)) {
                uint64_t k = cn->self_handle.id;
                LnvResult r = lnv_vec_push(out_keys, &k);
                if (r != LNV_OK) return r;
                if ((int32_t)pg == eff) *out_active_key = k;
            }
            ch = cn->next_sibling;
        }
    }
    return LNV_OK;
}

static bool lnv_wtab_sw_describe_(const LnvUi *ui, const LnvUiNode_ *n, uint64_t key, LnvUiTabSwitchItem_ *out)
{
    LnvNode h;
    const LnvUiNode_ *cn;
    size_t tlen = 0u, ilen = 0u;
    h.id = key;
    cn = lnv_ui_get_node_(ui, h);
    if (cn == NULL || cn->parent.id != n->self_handle.id || lnv_wtab_is_page_disabled_(ui, cn)) return false;
    out->key = key;
    out->title = lnv_wtab_child_str_(ui, cn, LNV_PROP_TAB_VIEW_TITLE, &tlen);
    out->title_len = tlen;
    out->icon_name = lnv_wtab_child_str_(ui, cn, LNV_PROP_TAB_VIEW_ICON_NAME, &ilen);
    if (ilen == 0u) out->icon_name = NULL;
    out->pinned = lnv_wtab_is_page_pinned_(ui, cn);
    out->dirty = lnv_wtab_child_bool_(ui, cn, LNV_PROP_TAB_VIEW_DIRTY, false);
    return true;
}

static void lnv_wtab_sw_activate_(LnvUi *ui, LnvNode widget, uint64_t key)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, widget);
    LnvNode h;
    int32_t idx;
    h.id = key;
    if (n == NULL) return;
    idx = lnv_wtab_index_of_(ui, n, h);
    if (idx >= 0) lnv_wtab_select_index_(ui, widget, idx, true);
}

static LnvVec *lnv_wtab_sw_mru_vec_(const LnvUi *ui, LnvUiNode_ *n, bool *out_is_mru)
{
    LnvUiTabViewState_ *st = (LnvUiTabViewState_ *)n->widget_state;
    if (out_is_mru != NULL) {
        *out_is_mru = lnv_wtab_enum_prop_(ui, n, LNV_PROP_TAB_SWITCH_MODE, LNV_PROP_TAB_SWITCH_MODE_LINEAR) ==
                      LNV_PROP_TAB_SWITCH_MODE_MRU;
    }
    return st != NULL ? &st->mru : NULL;
}

static const LnvUiTabSwitchOps_ *lnv_wtab_switch_ops_(void)
{
    static const LnvUiTabSwitchOps_ ops = {
        lnv_wtab_sw_collect_,
        lnv_wtab_sw_describe_,
        lnv_wtab_sw_activate_,
        lnv_wtab_sw_mru_vec_
    };
    return &ops;
}

/* ==== Tabs for ui_reorder.c =================================================================== */

static const LnvUiTabSlot_ *lnv_wtab_slot_(const LnvUiNode_ *n, uint32_t row)
{
    const LnvUiTabViewState_ *st = (const LnvUiTabViewState_ *)n->widget_state;
    return row < n->child_count && (size_t)row < st->slots.count ? LNV_VEC_AT(&st->slots, LnvUiTabSlot_, row) : NULL;
}

static void lnv_wtab_drag_info_(const LnvUi *ui, const LnvUiNode_ *n, LnvUiRows_ *out)
{
    const LnvUiTabViewState_ *st = (const LnvUiTabViewState_ *)n->widget_state;
    const int32_t selected = lnv_wtab_effective_selected_(ui, n);
    out->count = n->child_count;
    out->across = 1u;
    out->focused = selected >= 0 ? (uint32_t)selected : LNV_LIST_NO_INDEX;
    out->horizontal = !st->vertical_bar;
    out->area = lnv_wtab_strip_(st);
}

/* Only one tab moves, whichever is selected. */
static LnvResult lnv_wtab_drag_selected_(const LnvUi *ui, const LnvUiNode_ *n, LnvVec *out)
{
    (void)ui;
    (void)n;
    (void)out;
    return LNV_OK;
}

static bool lnv_wtab_drag_is_selected_(const LnvUi *ui, const LnvUiNode_ *n, uint32_t row)
{
    (void)ui;
    (void)n;
    (void)row;
    return false;
}

static uint32_t lnv_wtab_drag_at_(const LnvUi *ui, const LnvUiNode_ *n, LnvVec2 point)
{
    const int32_t hit = lnv_wtab_hit_tab_(n, (const LnvUiTabViewState_ *)n->widget_state, point, NULL);
    (void)ui;
    return hit >= 0 ? (uint32_t)hit : n->child_count;
}

static uint32_t lnv_wtab_drag_of_node_(const LnvUi *ui, const LnvUiNode_ *n, LnvNode node)
{
    return (uint32_t)lnv_wtab_index_of_(ui, n, node); /* -1 is LNV_LIST_NO_INDEX; what is in a page is on no tab */
}

static LnvRect lnv_wtab_drag_rect_(const LnvUi *ui, const LnvUiNode_ *n, uint32_t row)
{
    const LnvUiTabSlot_ *slot = lnv_wtab_slot_(n, row);
    (void)ui;
    return slot != NULL ? slot->rect : lnv_rect(0.0f, 0.0f, 0.0f, 0.0f);
}

static bool lnv_wtab_drag_scroll_to_(LnvUi *ui, LnvUiNode_ *n, float to)
{
    LnvUiTabViewState_ *st = (LnvUiTabViewState_ *)n->widget_state;
    to = fmaxf(0.0f, fminf(to, st->bar_content_extent - st->bar_viewport_extent));
    if (to == st->bar_scroll) return false; /* also when all tabs have room: both are 0 */
    st->bar_scroll = to;
    lnv_uiscroll_moved_(ui, n->self_handle);
    lnv_ui_mark_node_dirty_(ui, n, LNV_UI_DIRTY_ARRANGE | LNV_UI_DIRTY_RENDER);
    return true;
}

static float lnv_wtab_target_scroll_for_row_(const LnvUi *ui, const LnvUiNode_ *n, uint32_t row)
{
    const LnvUiTabViewState_ *st = (const LnvUiTabViewState_ *)n->widget_state;
    const LnvUiTabSlot_ *slot = lnv_wtab_slot_(n, row);
    const bool pinned = lnv_wtab_is_page_pinned_(ui, lnv_wtab_child_at_(ui, n, row));
    uint32_t i = 0u;
    LnvNode ch;
    float from = 0.0f, to;
    if (slot == NULL) return st->bar_scroll;
    for (ch = n->first_child; ch.id != 0u; ++i) {
        const LnvUiNode_ *cn = lnv_ui_get_node_(ui, ch);
        const LnvUiTabSlot_ *other = lnv_wtab_slot_(n, i);
        bool other_pinned;
        if (cn == NULL || other == NULL) break;
        other_pinned = lnv_wtab_is_page_pinned_(ui, cn);
        if (other_pinned == pinned ? i < row : other_pinned) from += other->natural_extent; /* that one is ahead */
        ch = cn->next_sibling;
    }
    /* `bar_scroll` measures distance from visual tab 0 (left edge in LTR, right edge in RTL, KI-317). */
    to = fminf(from, fmaxf(st->bar_scroll, from + slot->natural_extent - st->bar_viewport_extent));
    return fmaxf(0.0f, fminf(to, st->bar_content_extent - st->bar_viewport_extent));
}

/* The tabs are where the next layout puts them. */
static void lnv_wtab_drag_show_(LnvUi *ui, LnvNode tab_view, uint32_t row)
{
    LnvUiNode_ *n = lnv_ui_get_node_(ui, tab_view);
    if (n == NULL) return;
    (void)lnv_wtab_drag_scroll_to_(ui, n, lnv_wtab_target_scroll_for_row_(ui, n, row));
}

/* For a drag that the application starts, with content: what is seen away from the bar. */
static LnvResult lnv_wtab_drag_make_(LnvUi *ui, LnvNode tab_view, uint32_t row, float width, LnvVec *out, LnvVec2 *out_size)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, tab_view);
    const LnvUiTabSlot_ *slot = n != NULL ? lnv_wtab_slot_(n, row) : NULL;
    const LnvUiNode_ *page = n != NULL ? lnv_wtab_child_at_(ui, n, row) : NULL;
    LnvUiRowPart_ part;
    LnvResult r;
    if (slot == NULL || page == NULL) return LNV_ERR_PRECONDITION;
    memset(&part, 0, sizeof(part));
    part.rect = lnv_rect(LNV_WTAB_PAD_X, 0.0f, fminf(slot->rect.w, width) - LNV_WTAB_PAD_X * 2.0f, slot->rect.h);
    part.centred = true;
    *out_size = lnv_vec2(part.rect.w + LNV_WTAB_PAD_X * 2.0f, part.rect.h);
    r = lnv_node_create(ui, LNV_WIDGET_TEXT, &part.node);
    if (r == LNV_OK) r = lnv_vec_push(out, &part);
    if (r != LNV_OK) (void)lnv_node_destroy(ui, part.node);
    else (void)lnv_node_set_string(ui, part.node, LNV_PROP_TEXT, lnv_wtab_child_str_(ui, page, LNV_PROP_TAB_VIEW_TITLE, NULL));
    return r;
}

static void lnv_wtab_drag_unmake_(LnvUi *ui, LnvNode tab_view, const LnvUiRowPart_ *part)
{
    (void)tab_view;
    (void)lnv_node_destroy(ui, part->node);
}

static bool lnv_wtab_drag_button_(const LnvUi *ui, const LnvUiNode_ *n, uint32_t row, LnvVec2 point)
{
    const LnvUiTabSlot_ *slot = lnv_wtab_slot_(n, row);
    return slot == NULL || (slot->closable && lnv_wtab_pt_in_(point, slot->close_rect)) ||
           lnv_wtab_is_page_disabled_(ui, lnv_wtab_child_at_(ui, n, row));
}

/* The page of another tab, by its node: it stays the same one when tabs move. */
static uint64_t lnv_wtab_drag_closed_(const LnvUi *ui, const LnvUiNode_ *n, LnvVec2 point)
{
    const int32_t hit = lnv_wtab_hit_tab_(n, (const LnvUiTabViewState_ *)n->widget_state, point, NULL);
    const LnvUiNode_ *page = hit >= 0 ? lnv_wtab_child_at_(ui, n, (uint32_t)hit) : NULL;
    if (page == NULL || hit == lnv_wtab_effective_selected_(ui, n) || ui->drag->rows_of.id == n->self_handle.id ||
        lnv_wtab_is_page_disabled_(ui, page)) {
        return 0u;
    }
    return page->self_handle.id;
}

static void lnv_wtab_drag_open_(LnvUi *ui, LnvNode tab_view, uint64_t what)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, tab_view);
    LnvNode page;
    int32_t index;
    page.id = what;
    index = n != NULL ? lnv_wtab_index_of_(ui, n, page) : -1;
    if (index < 0 || lnv_ui_begin_call_(ui) != LNV_OK) return;
    lnv_wtab_select_index_(ui, tab_view, index, true);
    (void)lnv_ui_end_call_(ui, LNV_OK);
}

/* The slots go along with their pages, so that it is known how wide the tabs are. */
static void lnv_wtab_drag_moved_(LnvUi *ui, LnvNode tab_view, uint32_t from, uint32_t to)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, tab_view);
    LnvUiTabViewState_ *st = n != NULL ? (LnvUiTabViewState_ *)n->widget_state : NULL;
    LnvUiTabSlot_ keep;
    if (st == NULL || (size_t)from >= st->slots.count || (size_t)to >= st->slots.count) return;
    keep = *LNV_VEC_AT(&st->slots, LnvUiTabSlot_, from);
    for (; from < to; ++from) *LNV_VEC_AT(&st->slots, LnvUiTabSlot_, from) = *LNV_VEC_AT(&st->slots, LnvUiTabSlot_, from + 1u);
    for (; from > to; --from) *LNV_VEC_AT(&st->slots, LnvUiTabSlot_, from) = *LNV_VEC_AT(&st->slots, LnvUiTabSlot_, from - 1u);
    *LNV_VEC_AT(&st->slots, LnvUiTabSlot_, to) = keep;
}

static bool lnv_wtab_drag_area_(const LnvUi *ui, const LnvUiNode_ *n, LnvRect *out_area)
{
    (void)ui;
    *out_area = lnv_wtab_strip_((const LnvUiTabViewState_ *)n->widget_state);
    return true;
}

static void lnv_wtab_drag_range_(const LnvUi *ui, const LnvUiNode_ *n, LnvUiScrollRange_ *io_range)
{
    const LnvUiTabViewState_ *st = (const LnvUiTabViewState_ *)n->widget_state;
    const int axis = st->vertical_bar ? 1 : 0;
    (void)ui;
    if (!st->has_arrows) return;
    io_range->back[axis] = st->bar_scroll;
    io_range->forward[axis] = fmaxf(0.0f, st->bar_content_extent - st->bar_viewport_extent - st->bar_scroll);
    io_range->from_right = (!st->vertical_bar && n->layout_cache.direction == 2u);
    io_range->no_bounce = true;
}

static void lnv_wtab_drag_by_(LnvUi *ui, LnvNode node, const double *delta)
{
    LnvUiNode_ *n = lnv_ui_get_node_(ui, node);
    const LnvUiTabViewState_ *st = n != NULL ? (const LnvUiTabViewState_ *)n->widget_state : NULL;
    if (st == NULL) return;
    (void)lnv_wtab_drag_scroll_to_(ui, n, st->bar_scroll + (float)delta[st->vertical_bar ? 1 : 0]);
}

/* Touch pan hook on the class itself: no child_area/clips_children so page bodies are unaffected. */
static bool lnv_wtab_leave_(const LnvWidgetSelf *self)
{
    if (self->ui->tab_switch != NULL) lnv_uitsw_node_leaving_(self->ui, self->node);
    return true;
}

static const LnvUiClassHooks_ lnv_hooks_tab_view_ = {
    false, NULL, NULL, NULL, lnv_wtab_drag_range_, lnv_wtab_drag_by_, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, lnv_wtab_leave_
};

static const LnvUiClassHooks_ lnv_wtab_drag_scroll_ = {
    false, lnv_wtab_drag_area_, NULL, NULL, lnv_wtab_drag_range_, lnv_wtab_drag_by_, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL
};

const LnvUiRowsHooks_ lnv_uidrag_rows_tab_view_ = {
    lnv_wtab_drag_info_, lnv_wtab_drag_selected_, lnv_wtab_drag_is_selected_, lnv_wtab_drag_at_,     lnv_wtab_drag_of_node_,
    lnv_wtab_drag_rect_, lnv_wtab_drag_show_,     lnv_wtab_drag_make_,        lnv_wtab_drag_unmake_, lnv_wtab_drag_button_,
    NULL,                lnv_wtab_drag_closed_,   lnv_wtab_drag_open_,        lnv_wtab_drag_moved_,  &lnv_wtab_drag_scroll_
};

static const LnvUiCallbacksSem_ lnv_cb_tab_view_ = {
    (uint32_t)sizeof(LnvUiCallbacksSem_),
    lnv_wtab_init_,
    lnv_wtab_fini_,
    lnv_wtab_measure_,
    lnv_wtab_arrange_,
    lnv_wtab_draw_,
    lnv_wtab_on_event_,
    lnv_wtab_semantics_,
    lnv_wtab_on_prop_changed_,
    NULL,
    lnv_wtab_sem_virtual_children_,
    lnv_wtab_sem_info_,
    lnv_wtab_sem_action_,
    lnv_wtab_sem_focused_sub_id_,
    lnv_wtab_sem_hit_test_sub_id_
};

/* The tabs; the page is not a control. */
static bool lnv_wtab_touch_part_(const LnvUi *ui, const LnvUiNode_ *n, LnvVec2 at, LnvUiTouchPart_ *out)
{
    LNV_UNUSED(ui);
    LNV_UNUSED(at);
    out->rect = ((const LnvUiTabViewState_ *)n->widget_state)->bar_rect;
    return true;
}

static const LnvUiTabHooks_ lnv_kind_tab_view_ = {lnv_wtab_child_removed_, lnv_wtab_child_inserted_, lnv_wtab_move_page_, lnv_wtab_set_semantic_value_};

LnvResult lnv_ui_register_widget_tab_view(LnvUi *ui)
{
    LnvResult r = lnv_uireg_register_builtin_class_(ui, &lnv_meta_widget_tab_view_, &lnv_cb_tab_view_,
                                                    sizeof(LnvUiTabViewState_), LNV_ALIGNOF(LnvUiTabViewState_));
    if (r == LNV_OK) {
        lnv_uireg_set_hooks_(ui, LNV_WIDGET_TAB_VIEW, &lnv_hooks_tab_view_);
        ui->kind.tab_view = &lnv_kind_tab_view_;
        lnv_uireg_set_touch_part_(ui, LNV_WIDGET_TAB_VIEW, lnv_wtab_touch_part_);
    }
    return r;
}

bool lnv_wtab_tab_rects_for_test_(const LnvUi *ui, LnvNode tab_view, uint32_t index,
                                  LnvRect *out_icon_rect, LnvRect *out_close_rect)
{
    const LnvUiNode_ *n;
    const LnvUiTabViewState_ *st;
    const LnvUiTabSlot_ *sl;
    if (ui == NULL) return false;
    n = lnv_ui_get_node_(ui, tab_view);
    if (lnv_ui_builtin_state_(ui, n, LNV_WIDGET_TAB_VIEW) == NULL) return false;
    st = (const LnvUiTabViewState_ *)n->widget_state;
    if (index >= (uint32_t)st->slots.count) return false;
    sl = LNV_VEC_AT(&st->slots, LnvUiTabSlot_, index);
    if (out_icon_rect != NULL) *out_icon_rect = sl->icon_rect;
    if (out_close_rect != NULL) *out_close_rect = sl->close_rect;
    return true;
}

bool lnv_wtab_drawn_rect_for_test_(const LnvUi *ui, LnvNode tab_view, uint32_t index, LnvRect *out_rect)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, tab_view);
    const LnvUiTabSlot_ *slot = n != NULL ? lnv_wtab_slot_(n, index) : NULL;
    LnvVec2 by = lnv_vec2(0.0f, 0.0f);
    if (slot == NULL) return false;
    if (lnv_wtab_lifted_(ui, tab_view) != LNV_LIST_NO_INDEX) by = ui->drag->hooks->tab_shift(ui, n, index);
    *out_rect = lnv_rect(slot->rect.x + by.x, slot->rect.y + by.y, slot->rect.w, slot->rect.h);
    return true;
}
