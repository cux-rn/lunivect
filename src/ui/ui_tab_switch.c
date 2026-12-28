/*
 * Lunivect UI - Shared MRU Ctrl+Tab / Ctrl+Shift+Tab switcher for TabView and DockSpace
 * (T5-WB-06, RFC-0028 §8.3–8.4).
 * SPDX-License-Identifier: MIT
 */
#include "ui_internal.h"
#include "widgets/widget_common.h"
#include "lunivect/ui_workbench.h"

#include <math.h>
#include <string.h>

#define LNV_UITSW_DELAY_NS_     (150LL * LNV_NS_PER_MS)
#define LNV_UITSW_MAX_VISIBLE_  12u
#define LNV_UITSW_ROW_H_        28.0f
#define LNV_UITSW_PAD_          6.0f
#define LNV_UITSW_POPUP_W_      268.0f
#define LNV_UITSW_MIN_W_        160.0f
#define LNV_UITSW_MARGIN_       8.0f
#define LNV_UITSW_ICON_SZ_      14.0f
#define LNV_UITSW_PIN_SZ_       12.0f
#define LNV_UITSW_DOT_SZ_       6.0f
#define LNV_UITSW_SCROLLBAR_W_  6.0f
#define LNV_UITSW_MAX_SAID_     300u /* bytes of a title that a screen reader is given */

typedef struct LnvUiTabSwitch_ {
    LnvNode                   widget;
    const LnvUiTabSwitchOps_ *ops;
    LnvViewportId             viewport;        /* viewport showing the popup overlay */
    LnvViewportId             widget_viewport; /* widget's viewport at begin; change cancels */
    LnvVec                    keys;            /* uint64_t snapshot in MRU order */
    uint32_t                  selected;
    uint32_t                  scroll_top;
    int64_t                   open_at_ns;
    bool                      popup_shown;
    LnvRect                   popup_rect;
    int32_t                   hovered_row;
    LnvUiTextCache_           row_tc[LNV_UITSW_MAX_VISIBLE_];
} LnvUiTabSwitch_;

/* ==== MRU List Helpers (Shared by TabView & DockSpace) ======================================= */

static LNV_UI_NOINLINE_ bool lnv_uitsw_vec_contains_(const LnvVec *v, uint64_t key)
{
    size_t i;
    const uint64_t *data = (const uint64_t *)v->data;
    for (i = 0u; i < v->count; ++i) {
        if (data[i] == key) return true;
    }
    return false;
}

static LNV_UI_NOINLINE_ void lnv_uitsw_add_uniq_(LnvVec *dst, uint64_t key)
{
    if (key == 0u || dst->count >= dst->capacity || lnv_uitsw_vec_contains_(dst, key)) return;
    ((uint64_t *)dst->data)[dst->count++] = key;
}

LNV_UI_NOINLINE_ void lnv_uitsw_mru_touch_(const LnvUi *ui, LnvUiNode_ *n, const LnvUiTabSwitchOps_ *ops, uint64_t key)
{
    bool is_mru = false;
    LnvVec *mru;
    uint64_t *data;
    size_t i;
    if (ui == NULL || n == NULL || ops == NULL || key == 0u) return;
    mru = ops->mru_vec(ui, n, &is_mru);
    if (!is_mru || mru == NULL) return;
    data = (uint64_t *)mru->data;
    for (i = 0u; i < mru->count; ++i) {
        if (data[i] == key) {
            if (i > 0u) {
                memmove(data + 1u, data, i * sizeof(uint64_t));
                data[0] = key;
            }
            return;
        }
    }
    if (lnv_vec_push(mru, &key) == LNV_OK && mru->count > 1u) {
        data = (uint64_t *)mru->data;
        memmove(data + 1u, data, (mru->count - 1u) * sizeof(uint64_t));
        data[0] = key;
    }
}

LNV_UI_NOINLINE_ void lnv_uitsw_mru_remove_(LnvVec *mru, uint64_t key)
{
    uint64_t *data;
    size_t i;
    if (mru == NULL || key == 0u) return;
    data = (uint64_t *)mru->data;
    for (i = 0u; i < mru->count; ++i) {
        if (data[i] == key) {
            if (i + 1u < mru->count) {
                memmove(data + i, data + i + 1u, (mru->count - i - 1u) * sizeof(uint64_t));
            }
            mru->count--;
            return;
        }
    }
}

LNV_UI_NOINLINE_ void lnv_uitsw_mru_reset_mode_(LnvUi *ui, LnvNode widget, LnvVec *mru, bool to_mru, uint64_t active_key)
{
    if (mru == NULL) return;
    lnv_vec_destroy(mru);
    lnv_vec_init(mru, ui->alloc, sizeof(uint64_t), LNV_ALIGNOF(uint64_t));
    if (to_mru && active_key != 0u) {
        (void)lnv_vec_push(mru, &active_key);
    } else if (!to_mru && ui->tab_switch != NULL && ui->tab_switch->widget.id == widget.id) {
        lnv_uitsw_cancel_(ui);
    }
}

/* ==== Session Helpers ======================================================================== */

static float lnv_uitsw_clamp_(float v, float lo, float hi)
{
    if (hi < lo) return lo;
    if (v < lo) return lo;
    return v > hi ? hi : v;
}

static bool lnv_uitsw_is_mod_key_(const LnvKeyEventData *ke, uint32_t sc_l, uint32_t sc_r)
{
    return ke->scancode == sc_l || ke->scancode == sc_r ||
           ke->key == LNV_KEY_FROM_SCANCODE(sc_l) || ke->key == LNV_KEY_FROM_SCANCODE(sc_r);
}

static LNV_UI_NOINLINE_ void lnv_uitsw_mark_dirty_(LnvUi *ui, LnvViewportId viewport)
{
    if (viewport == LNV_VIEWPORT_MAIN) {
        if (ui->root.id != 0u) lnv_ui_mark_node_dirty_handle_(ui, ui->root, LNV_UI_DIRTY_RENDER);
    } else {
        LnvUiViewport_ *slot = lnv_ui_viewport_find_(ui, viewport);
        if (slot != NULL) {
            slot->dirty |= LNV_UI_DIRTY_RENDER;
            if (slot->root.id != 0u) lnv_ui_mark_node_dirty_handle_(ui, slot->root, LNV_UI_DIRTY_RENDER);
        }
    }
}

static LNV_UI_NOINLINE_ bool lnv_uitsw_widget_alive_and_visible_(const LnvUi *ui, const LnvUiTabSwitch_ *ts)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, ts->widget);
    uint32_t guard = 0u;
    if (n == NULL) return false;
    if (lnv_ui_node_viewport_(ui, ts->widget) != ts->widget_viewport) return false;
    if (ts->viewport != LNV_VIEWPORT_MAIN && !lnv_ui_viewport_exists_(ui, ts->viewport)) return false;
    while (n != NULL && guard++ <= LNV_UI_MAX_DEPTH + 2u) {
        if (n->layout_cache.visibility != 0u ||
            (n->flags & LNV_UI_NODE_FLAG_HIDDEN_BY_PARENT) != 0u ||
            (n->states & LNV_STATE_DISABLED) != 0u) {
            return false;
        }
        if ((n->flags & (LNV_UI_NODE_FLAG_ROOT | LNV_UI_NODE_FLAG_VIEWPORT_ROOT)) != 0u) return true;
        if (n->parent.id == 0u) return false;
        n = lnv_ui_get_node_(ui, n->parent);
    }
    return false;
}

static LNV_UI_NOINLINE_ void lnv_uitsw_free_(LnvUi *ui, LnvUiTabSwitch_ *ts)
{
    uint32_t i;
    if (ts == NULL) return;
    for (i = 0u; i < LNV_UITSW_MAX_VISIBLE_; ++i) {
        lnv_w_text_cache_fini_(ui, &ts->row_tc[i]);
    }
    lnv_vec_destroy(&ts->keys);
    lnv_free(ui->alloc, ts, sizeof(*ts), LNV_ALIGNOF(LnvUiTabSwitch_));
}

static LNV_UI_NOINLINE_ void lnv_uitsw_sync_scroll_(LnvUiTabSwitch_ *ts)
{
    uint32_t cnt = (uint32_t)ts->keys.count;
    uint32_t vis = cnt < LNV_UITSW_MAX_VISIBLE_ ? cnt : LNV_UITSW_MAX_VISIBLE_;
    if (cnt == 0u) {
        ts->selected = 0u;
        ts->scroll_top = 0u;
        return;
    }
    if (ts->selected >= cnt) ts->selected = cnt - 1u;
    if (ts->selected < ts->scroll_top) ts->scroll_top = ts->selected;
    if (vis > 0u && ts->selected >= ts->scroll_top + vis) ts->scroll_top = ts->selected - vis + 1u;
    if (cnt <= vis) ts->scroll_top = 0u;
    else if (ts->scroll_top > cnt - vis) ts->scroll_top = cnt - vis;
}

static LNV_UI_NOINLINE_ void lnv_uitsw_layout_popup_(const LnvUi *ui, LnvUiTabSwitch_ *ts)
{
    float vp_w = ui->has_frame ? ui->frame.width : 800.0f;
    float vp_h = ui->has_frame ? ui->frame.height : 600.0f;
    LnvRect anchor;
    uint32_t cnt = (uint32_t)ts->keys.count;
    uint32_t vis = cnt < LNV_UITSW_MAX_VISIBLE_ ? cnt : LNV_UITSW_MAX_VISIBLE_;
    float max_w, max_h, w, h, x, y;
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, ts->widget);

    if (ts->viewport != LNV_VIEWPORT_MAIN) {
        const LnvUiViewport_ *slot = lnv_ui_viewport_find_const_(ui, ts->viewport);
        if (slot != NULL && slot->metrics.width > 0.0f && slot->metrics.height > 0.0f) {
            vp_w = slot->metrics.width;
            vp_h = slot->metrics.height;
        }
    }
    anchor = lnv_rect(0.0f, 0.0f, vp_w, vp_h);
    if (n != NULL && n->layout.has_arranged && ts->viewport == ts->widget_viewport) {
        LnvRect wb = lnv_node_window_bounds(ui, ts->widget);
        if (wb.w > 0.0f && wb.h > 0.0f) anchor = wb;
    }

    max_w = vp_w - LNV_UITSW_MARGIN_ * 2.0f;
    max_h = vp_h - LNV_UITSW_MARGIN_ * 2.0f;
    w = max_w < LNV_UITSW_MIN_W_ ? lnv_uitsw_clamp_(max_w, 40.0f, LNV_UITSW_POPUP_W_)
                                 : lnv_uitsw_clamp_(LNV_UITSW_POPUP_W_, LNV_UITSW_MIN_W_, max_w);
    h = lnv_uitsw_clamp_(LNV_UITSW_PAD_ * 2.0f + (float)vis * LNV_UITSW_ROW_H_, LNV_UITSW_ROW_H_, max_h);
    x = lnv_uitsw_clamp_(anchor.x + (anchor.w - w) * 0.5f, LNV_UITSW_MARGIN_, vp_w - LNV_UITSW_MARGIN_ - w);
    y = lnv_uitsw_clamp_(anchor.y + (anchor.h - h) * 0.5f, LNV_UITSW_MARGIN_, vp_h - LNV_UITSW_MARGIN_ - h);
    ts->popup_rect = lnv_rect(floorf(x), floorf(y), floorf(w), floorf(h));
}

static LNV_UI_NOINLINE_ void lnv_uitsw_announce_(LnvUi *ui, const LnvUiTabSwitch_ *ts)
{
    const LnvUiNode_ *n;
    LnvUiTabSwitchItem_ item;
    LnvStrBuf out;
    LnvStr title;
    LnvResult r = LNV_OK;
    if (ts == NULL || ts->selected >= (uint32_t)ts->keys.count) return;
    n = lnv_ui_get_node_(ui, ts->widget);
    if (n == NULL) return;
    memset(&item, 0, sizeof(item));
    if (!ts->ops->describe(ui, n, ((const uint64_t *)ts->keys.data)[ts->selected], &item)) return;
    title.ptr = item.title;
    title.len = item.title != NULL ? item.title_len : 0u;
    if (title.len > LNV_UITSW_MAX_SAID_) { /* and no half character */
        title.len = LNV_UITSW_MAX_SAID_;
        while (title.len > 0u && ((unsigned char)title.ptr[title.len] & 0xC0u) == 0x80u) title.len--;
    }
    lnv_strbuf_init(&out, ui->alloc);
    if (title.len > 0u) {
        r = lnv_strbuf_append(&out, title);
        if (r == LNV_OK) r = lnv_strbuf_append(&out, LNV_STR(", "));
    }
    if (r == LNV_OK) r = lnv_ui_append_builtin_str_(ui, LNV_UI_STR_TAB_POSITION, ts->selected + 1u, (uint32_t)ts->keys.count, &out);
    if (r == LNV_OK && out.len <= LNV_UI_MAX_ANNOUNCE_BYTES) {
        (void)lnv_ui_semantic_announce(ui, lnv_semantic_id_node(ts->widget), LNV_LIVE_POLITE, lnv_strbuf_cstr(&out));
    }
    lnv_strbuf_destroy(&out);
}

/* Prune any keys that disappeared or became disabled; cancel if widget became invalid/hidden/empty. */
static LNV_UI_NOINLINE_ bool lnv_uitsw_refresh_(LnvUi *ui)
{
    LnvUiTabSwitch_ *ts = ui->tab_switch;
    const LnvUiNode_ *n;
    uint64_t *keys;
    uint64_t prev_sel_key = 0u;
    size_t i, write = 0u;
    uint32_t new_sel;
    if (ts == NULL) return false;
    if (!lnv_uitsw_widget_alive_and_visible_(ui, ts)) {
        lnv_uitsw_cancel_(ui);
        return false;
    }
    n = lnv_ui_get_node_(ui, ts->widget);
    keys = (uint64_t *)ts->keys.data;
    if (ts->selected < (uint32_t)ts->keys.count) prev_sel_key = keys[ts->selected];
    new_sel = ts->selected;
    for (i = 0u; i < ts->keys.count; ++i) {
        LnvUiTabSwitchItem_ item;
        memset(&item, 0, sizeof(item));
        if (ts->ops->describe(ui, n, keys[i], &item)) {
            keys[write++] = keys[i];
        } else if (i < (size_t)new_sel && new_sel > 0u) {
            new_sel--;
        }
    }
    if (write == 0u) {
        lnv_uitsw_cancel_(ui);
        return false;
    }
    if (write != ts->keys.count) {
        ts->keys.count = write;
        ts->selected = (new_sel < (uint32_t)write) ? new_sel : (uint32_t)(write - 1u);
        ts->hovered_row = -1;
        lnv_uitsw_sync_scroll_(ts);
        lnv_uitsw_layout_popup_(ui, ts);
        lnv_uitsw_mark_dirty_(ui, ts->viewport);
        if (keys[ts->selected] != prev_sel_key) lnv_uitsw_announce_(ui, ts);
    }
    return true;
}

static LNV_UI_NOINLINE_ void lnv_uitsw_commit_(LnvUi *ui)
{
    LnvUiTabSwitch_ *ts = ui->tab_switch;
    LnvNode widget;
    const LnvUiTabSwitchOps_ *ops;
    LnvViewportId vp;
    uint64_t target_key;
    if (ts == NULL || !lnv_uitsw_refresh_(ui)) return;
    ts = ui->tab_switch;
    if (ts == NULL || ts->selected >= (uint32_t)ts->keys.count) {
        lnv_uitsw_cancel_(ui);
        return;
    }
    widget = ts->widget;
    ops = ts->ops;
    vp = ts->viewport;
    target_key = ((const uint64_t *)ts->keys.data)[ts->selected];
    /* Detach and free BEFORE invoking ops->activate so re-entrant callbacks see clean state. */
    ui->tab_switch = NULL;
    lnv_uitsw_free_(ui, ts);
    lnv_uitsw_mark_dirty_(ui, vp);
    ops->activate(ui, widget, target_key);
}

/* ==== Public Internal Hooks ================================================================== */

LNV_UI_NOINLINE_ void lnv_uitsw_cancel_(LnvUi *ui)
{
    LnvUiTabSwitch_ *ts;
    LnvViewportId vp;
    if (ui == NULL || ui->tab_switch == NULL) return;
    ts = ui->tab_switch;
    vp = ts->viewport;
    ui->tab_switch = NULL;
    lnv_uitsw_free_(ui, ts);
    lnv_uitsw_mark_dirty_(ui, vp);
}

LNV_UI_NOINLINE_ bool lnv_uitsw_begin_(LnvUi *ui, LnvNode widget, const LnvUiTabSwitchOps_ *ops,
                                       int step, int64_t event_ts_ns)
{
    LnvUiNode_ *n;
    LnvVec vis_keys;
    uint64_t active_key = 0u;
    LnvUiTabSwitch_ *ts = NULL;
    bool is_mru = false;
    LnvVec *mru;
    size_t i;
    int64_t base_t;

    if (ui == NULL || ops == NULL) return false;
    if (ui->tab_switch != NULL) lnv_uitsw_cancel_(ui);
    n = lnv_ui_get_node_(ui, widget);
    if (n == NULL) return false;

    lnv_vec_init(&vis_keys, ui->alloc, sizeof(uint64_t), LNV_ALIGNOF(uint64_t));
    if (ops->collect(ui, n, &vis_keys, &active_key) != LNV_OK || vis_keys.count <= 1u) {
        lnv_vec_destroy(&vis_keys);
        return false; /* <= 1 switchable page (or OOM): nothing opens and key bubbles up */
    }

    ts = (LnvUiTabSwitch_ *)lnv_alloc(ui->alloc, sizeof(*ts), LNV_ALIGNOF(LnvUiTabSwitch_));
    if (ts == NULL) {
        lnv_vec_destroy(&vis_keys);
        return false;
    }
    memset(ts, 0, sizeof(*ts));
    ts->widget = widget;
    ts->ops = ops;
    ts->widget_viewport = lnv_ui_node_viewport_(ui, widget);
    ts->viewport = (ui->active_viewport != LNV_VIEWPORT_MAIN &&
                    lnv_ui_viewport_exists_(ui, ui->active_viewport))
                       ? ui->active_viewport
                       : ts->widget_viewport;
    ts->hovered_row = -1;
    lnv_vec_init(&ts->keys, ui->alloc, sizeof(uint64_t), LNV_ALIGNOF(uint64_t));
    if (lnv_vec_reserve(&ts->keys, vis_keys.count) != LNV_OK) {
        lnv_uitsw_free_(ui, ts);
        lnv_vec_destroy(&vis_keys);
        return false;
    }

    /* Order: currently active page -> previously visited MRU pages -> unseen pages in visual order. */
    if (lnv_uitsw_vec_contains_(&vis_keys, active_key)) lnv_uitsw_add_uniq_(&ts->keys, active_key);
    mru = ops->mru_vec(ui, n, &is_mru);
    if (mru != NULL) {
        for (i = 0u; i < mru->count; ++i) {
            uint64_t k = ((const uint64_t *)mru->data)[i];
            if (lnv_uitsw_vec_contains_(&vis_keys, k)) lnv_uitsw_add_uniq_(&ts->keys, k);
        }
    }
    for (i = 0u; i < vis_keys.count; ++i) {
        lnv_uitsw_add_uniq_(&ts->keys, ((const uint64_t *)vis_keys.data)[i]);
    }
    lnv_vec_destroy(&vis_keys);

    if (ts->keys.count <= 1u) {
        lnv_uitsw_free_(ui, ts);
        return false;
    }

    ts->selected = (step >= 0) ? 1u : (uint32_t)(ts->keys.count - 1u);
    lnv_uitsw_sync_scroll_(ts);
    base_t = event_ts_ns > 0 ? event_ts_ns : (ui->has_frame ? ui->frame.time_ns : 0);
    ts->open_at_ns = lnv_ui_deadline_add_(base_t, LNV_UITSW_DELAY_NS_);
    lnv_uitsw_layout_popup_(ui, ts);
    lnv_ui_icon_mark_needed_(ui, "pin");
    ui->tab_switch = ts;
    lnv_uitsw_announce_(ui, ts);
    return true;
}

LNV_UI_NOINLINE_ bool lnv_uitsw_event_(LnvUi *ui, LnvViewportId viewport, const LnvEvent *ev)
{
    LnvUiTabSwitch_ *ts = ui->tab_switch;
    if (ts == NULL || ev == NULL || !lnv_uitsw_refresh_(ui)) return false;
    ts = ui->tab_switch;

    if (ev->type == LNV_EVENT_WINDOW_FOCUS_LOST) {
        lnv_uitsw_cancel_(ui);
        return false; /* let ui_events run normal window blur cleanup */
    }
    if (ev->type == LNV_EVENT_KEY_UP) {
        if (lnv_uitsw_is_mod_key_(&ev->u.key, LNV_SCANCODE_LCTRL, LNV_SCANCODE_RCTRL)) {
            lnv_uitsw_commit_(ui);
        }
        return false;
    }
    if (ev->type == LNV_EVENT_KEY_DOWN) {
        const LnvKeyEventData *ke = &ev->u.key;
        if (ke->key == LNV_KEY_ESCAPE) {
            lnv_uitsw_cancel_(ui);
            return true;
        }
        if (lnv_uitsw_is_mod_key_(ke, LNV_SCANCODE_LCTRL, LNV_SCANCODE_RCTRL)) return true;
        if (lnv_uitsw_is_mod_key_(ke, LNV_SCANCODE_LSHIFT, LNV_SCANCODE_RSHIFT) &&
            (ke->mods & LNV_MOD_CTRL) != 0u) {
            return false;
        }
        if ((ke->mods & LNV_MOD_CTRL) == 0u) {
            /* Lost Ctrl key-up: commit and let this non-Ctrl key proceed normally. */
            lnv_uitsw_commit_(ui);
            return false;
        }
        if ((ke->key == LNV_KEY_TAB || ke->key == LNV_KEY_UP || ke->key == LNV_KEY_DOWN) &&
            (ke->mods & (LNV_MOD_ALT | LNV_MOD_SUPER)) == 0u) {
            uint32_t cnt = (uint32_t)ts->keys.count;
            bool back = (ke->key == LNV_KEY_UP) || (ke->key == LNV_KEY_TAB && (ke->mods & LNV_MOD_SHIFT) != 0u);
            ts->selected = back ? ((ts->selected == 0u) ? (cnt - 1u) : (ts->selected - 1u))
                                : ((ts->selected + 1u) % cnt);
            lnv_uitsw_sync_scroll_(ts);
            lnv_uitsw_mark_dirty_(ui, ts->viewport);
            lnv_uitsw_announce_(ui, ts);
            return true;
        }
        lnv_uitsw_commit_(ui);
        return ke->key == LNV_KEY_RETURN;
    }

    if (ts->popup_shown && viewport == ts->viewport &&
        (ev->type == LNV_EVENT_POINTER_MOVE || ev->type == LNV_EVENT_POINTER_DOWN ||
         ev->type == LNV_EVENT_POINTER_WHEEL)) {
        LnvRect pr = ts->popup_rect;
        float px = ev->u.pointer.x, py = ev->u.pointer.y;
        bool inside = isfinite(px) && isfinite(py) &&
                      px >= pr.x && py >= pr.y && px < pr.x + pr.w && py < pr.y + pr.h;
        uint32_t cnt = (uint32_t)ts->keys.count;
        uint32_t vis = cnt < LNV_UITSW_MAX_VISIBLE_ ? cnt : LNV_UITSW_MAX_VISIBLE_;
        int32_t hit_row = -1;
        if (inside && py >= pr.y + LNV_UITSW_PAD_) {
            uint32_t r = (uint32_t)((py - (pr.y + LNV_UITSW_PAD_)) / LNV_UITSW_ROW_H_);
            if (r < vis && ts->scroll_top + r < cnt) hit_row = (int32_t)(ts->scroll_top + r);
        }
        if (ev->type == LNV_EVENT_POINTER_MOVE) {
            if (hit_row != ts->hovered_row) {
                ts->hovered_row = hit_row;
                lnv_uitsw_mark_dirty_(ui, ts->viewport);
            }
            return inside;
        }
        if (ev->type == LNV_EVENT_POINTER_DOWN) {
            if (!inside) {
                lnv_uitsw_cancel_(ui);
                return false;
            }
            if (ev->u.pointer.button == LNV_BUTTON_LEFT && hit_row >= 0) {
                ts->selected = (uint32_t)hit_row;
                lnv_uitsw_commit_(ui);
            }
            return true;
        }
        if (inside && cnt > vis && isfinite(ev->u.pointer.wheel_y) && ev->u.pointer.wheel_y != 0.0f) {
            int32_t next = (int32_t)ts->scroll_top + (ev->u.pointer.wheel_y > 0.0f ? -1 : 1);
            if (next < 0) next = 0;
            if (next > (int32_t)(cnt - vis)) next = (int32_t)(cnt - vis);
            if ((uint32_t)next != ts->scroll_top) {
                ts->scroll_top = (uint32_t)next;
                lnv_uitsw_mark_dirty_(ui, ts->viewport);
            }
            return true;
        }
        return inside;
    }

    return false;
}

LNV_UI_NOINLINE_ void lnv_uitsw_step_(LnvUi *ui)
{
    LnvUiTabSwitch_ *ts = ui->tab_switch;
    if (ts == NULL || !lnv_uitsw_refresh_(ui)) return;
    ts = ui->tab_switch;
    if (!ts->popup_shown && ui->has_frame && ui->frame.time_ns >= ts->open_at_ns) {
        ts->popup_shown = true;
        lnv_uitsw_layout_popup_(ui, ts);
        lnv_uitsw_mark_dirty_(ui, ts->viewport);
    }
}

void lnv_uitsw_check_(LnvUi *ui)
{
    if (ui->tab_switch != NULL) (void)lnv_uitsw_refresh_(ui);
}

LNV_UI_NOINLINE_ void lnv_uitsw_node_leaving_(LnvUi *ui, LnvNode node)
{
    const LnvUiTabSwitch_ *ts = ui->tab_switch;
    if (ts == NULL || node.id == 0u) return;
    if (node.id == ts->widget.id || lnv_uiev_is_ancestor_ext_(ui, node, ts->widget)) {
        lnv_uitsw_cancel_(ui);
    }
}

void lnv_uitsw_item_removed_(LnvUi *ui, LnvNode widget, uint64_t key)
{
    (void)key;
    if (ui != NULL && ui->tab_switch != NULL && ui->tab_switch->widget.id == widget.id) {
        (void)lnv_uitsw_refresh_(ui);
    }
}

LNV_UI_NOINLINE_ bool lnv_uitsw_needs_frame_(const LnvUi *ui, int64_t *io_deadline_ns)
{
    const LnvUiTabSwitch_ *ts = ui->tab_switch;
    if (ts == NULL || ts->popup_shown) return false;
    if (ui->has_frame && ts->open_at_ns <= ui->frame.time_ns) return true;
    if (io_deadline_ns != NULL && ts->open_at_ns < *io_deadline_ns) *io_deadline_ns = ts->open_at_ns;
    return false;
}

LNV_UI_NOINLINE_ void lnv_uitsw_draw_(LnvUi *ui, LnvViewportId viewport, LnvCanvas *canvas)
{
    static const struct { const char *tok; LnvColor8 fb; } k_toks[6] = {
        {"color.surface.menu",  {255u, 255u, 255u, 255u}},
        {"color.borderStrong",  {148u, 163u, 184u, 255u}},
        {"color.textMuted",     { 90u, 100u, 114u, 255u}},
        {"color.list.selected", {219u, 234u, 254u, 255u}},
        {"color.surfaceHover",  {230u, 234u, 240u, 255u}},
        {"color.accent",        { 37u,  99u, 235u, 255u}},
    };
    LnvUiTabSwitch_ *ts = ui->tab_switch;
    const LnvUiNode_ *n;
    LnvColor8 c[6], fg;
    LnvPaint paint;
    LnvStroke st_bdr;
    LnvRect pr;
    uint32_t cnt, vis, r, i;
    bool is_rtl, has_scroll;
    float content_w;

    if (ts == NULL || !ts->popup_shown || ts->viewport != viewport) return;
    n = lnv_ui_get_node_(ui, ts->widget);
    if (n == NULL) return;
    lnv_uitsw_layout_popup_(ui, ts);
    pr = ts->popup_rect;
    cnt = (uint32_t)ts->keys.count;
    vis = cnt < LNV_UITSW_MAX_VISIBLE_ ? cnt : LNV_UITSW_MAX_VISIBLE_;
    if (vis == 0u) return;

    for (i = 0u; i < 6u; ++i) c[i] = lnv_w_theme_color_(ui, n, k_toks[i].tok, k_toks[i].fb);
    fg = lnv_w_effective_fg_(ui, n);
    is_rtl = (n->layout_cache.direction == 2u);
    has_scroll = (cnt > vis);
    content_w = pr.w - LNV_UITSW_PAD_ * 2.0f - (has_scroll ? (LNV_UITSW_SCROLLBAR_W_ + 4.0f) : 0.0f);
    if (content_w < 40.0f) content_w = 40.0f;

    memset(&st_bdr, 0, sizeof(st_bdr));
    st_bdr.width = 1.0f;
    st_bdr.align = LNV_STROKE_INSIDE;

    paint = lnv_paint_solid(c[0]);
    lnv_canvas_fill_rounded_rect(canvas, pr, lnv_corner_radii(6.0f), &paint);
    paint = lnv_paint_solid(c[1]);
    lnv_canvas_stroke_rounded_rect(canvas, pr, lnv_corner_radii(6.0f), &st_bdr, &paint);

    lnv_uidraw_push_clip_rect_(ui, canvas, lnv_rect(pr.x + 1.0f, pr.y + 1.0f, pr.w > 2.0f ? pr.w - 2.0f : 0.0f,
                                                     pr.h > 2.0f ? pr.h - 2.0f : 0.0f));
    for (r = 0u; r < vis; ++r) {
        uint32_t idx = ts->scroll_top + r;
        LnvUiTabSwitchItem_ item;
        LnvRect rr;
        LnvColor8 tcol = fg, dcol = c[5];
        float lead_x, trail_x, text_x, text_w;
        bool is_sel = (idx == ts->selected);
        bool is_hov = (!is_sel && (int32_t)idx == ts->hovered_row);

        if (idx >= cnt) break;
        memset(&item, 0, sizeof(item));
        if (!ts->ops->describe(ui, n, ((const uint64_t *)ts->keys.data)[idx], &item)) continue;

        rr = lnv_rect(pr.x + LNV_UITSW_PAD_ + (is_rtl && has_scroll ? (LNV_UITSW_SCROLLBAR_W_ + 4.0f) : 0.0f),
                      pr.y + LNV_UITSW_PAD_ + (float)r * LNV_UITSW_ROW_H_,
                      content_w, LNV_UITSW_ROW_H_);
        if (is_sel || is_hov) {
            LnvColor8 rbg = is_sel ? c[3] : c[4];
            paint = lnv_paint_solid(rbg);
            lnv_canvas_fill_rounded_rect(canvas, rr, lnv_corner_radii(4.0f), &paint);
            tcol = lnv_w_on_fill_(ui, n, fg, rbg);
            dcol = lnv_w_on_fill_(ui, n, c[5], rbg);
        }

        lead_x = is_rtl ? (rr.x + rr.w - 8.0f) : (rr.x + 8.0f);
        trail_x = is_rtl ? (rr.x + 8.0f) : (rr.x + rr.w - 8.0f);

        if (item.icon_name != NULL && item.icon_name[0] != '\0') {
            float ix = is_rtl ? (lead_x - LNV_UITSW_ICON_SZ_) : lead_x;
            if (lnv_ui_icon_exists(ui, item.icon_name)) {
                lnv_ui_icon_mark_needed_(ui, item.icon_name);
                lnv_ui_icon_draw_(ui, canvas, item.icon_name,
                                  lnv_rect(ix, rr.y + (rr.h - LNV_UITSW_ICON_SZ_) * 0.5f,
                                           LNV_UITSW_ICON_SZ_, LNV_UITSW_ICON_SZ_), tcol);
            }
            lead_x = is_rtl ? (ix - 6.0f) : (ix + LNV_UITSW_ICON_SZ_ + 6.0f);
        }
        if (item.pinned) {
            float px = is_rtl ? trail_x : (trail_x - LNV_UITSW_PIN_SZ_);
            lnv_ui_icon_draw_(ui, canvas, "pin",
                              lnv_rect(px, rr.y + (rr.h - LNV_UITSW_PIN_SZ_) * 0.5f,
                                       LNV_UITSW_PIN_SZ_, LNV_UITSW_PIN_SZ_), tcol);
            trail_x = is_rtl ? (px + LNV_UITSW_PIN_SZ_ + 6.0f) : (px - 6.0f);
        }
        if (item.dirty) {
            float dx = is_rtl ? trail_x : (trail_x - LNV_UITSW_DOT_SZ_);
            paint = lnv_paint_solid(dcol);
            lnv_canvas_fill_ellipse(canvas, lnv_rect(dx, rr.y + (rr.h - LNV_UITSW_DOT_SZ_) * 0.5f,
                                                     LNV_UITSW_DOT_SZ_, LNV_UITSW_DOT_SZ_), &paint);
            trail_x = is_rtl ? (dx + LNV_UITSW_DOT_SZ_ + 6.0f) : (dx - 6.0f);
        }

        text_x = is_rtl ? trail_x : lead_x;
        text_w = is_rtl ? (lead_x - trail_x) : (trail_x - lead_x);
        if (text_w < 8.0f) text_w = 8.0f;
        {
            LnvUiTextParams_ tp;
            LnvMeasureResult tm;
            memset(&tp, 0, sizeof(tp));
            tp.text = (item.title != NULL && item.title_len > 0u) ? item.title : "Tab";
            tp.text_len = (item.title != NULL && item.title_len > 0u) ? item.title_len : 3u;
            tp.max_width = text_w;
            tp.overflow = 1u;
            tp.max_lines = 1u;
            tm = lnv_w_text_cache_measure_(ui, n, &ts->row_tc[r], &tp);
            {
                float mw = tm.size.x < text_w ? tm.size.x : text_w;
                float tx = is_rtl ? (lead_x - mw) : text_x;
                lnv_w_text_cache_draw_(ui, canvas, &ts->row_tc[r],
                                       lnv_vec2(tx, rr.y + (rr.h - tm.size.y) * 0.5f),
                                       lnv_rect(text_x, rr.y, text_w, rr.h), true, tcol);
            }
        }
    }

    if (has_scroll) {
        float track_h = (float)vis * LNV_UITSW_ROW_H_;
        float thumb_h = track_h * ((float)vis / (float)cnt);
        float thumb_y, sx;
        if (thumb_h < 16.0f) thumb_h = 16.0f;
        thumb_y = pr.y + LNV_UITSW_PAD_ +
                  (track_h - thumb_h) * ((float)ts->scroll_top / (float)(cnt - vis));
        sx = is_rtl ? (pr.x + LNV_UITSW_PAD_) : (pr.x + pr.w - LNV_UITSW_PAD_ - LNV_UITSW_SCROLLBAR_W_);
        paint = lnv_paint_solid(c[2]);
        lnv_canvas_fill_rounded_rect(canvas, lnv_rect(sx, thumb_y, LNV_UITSW_SCROLLBAR_W_, thumb_h),
                                     lnv_corner_radii(3.0f), &paint);
    }
    lnv_canvas_pop(canvas);
}

bool lnv_uitsw_state_for_test_(const LnvUi *ui, LnvUiTabSwitchTestState_ *out)
{
    const LnvUiTabSwitch_ *ts = ui != NULL ? ui->tab_switch : NULL;
    if (out != NULL) {
        memset(out, 0, sizeof(*out));
        if (ts != NULL) {
            out->active = true;
            out->shown = ts->popup_shown;
            out->count = (uint32_t)ts->keys.count;
            out->selected = ts->selected;
            out->scroll_top = ts->scroll_top;
            out->popup_rect = ts->popup_rect;
        }
    }
    return ts != NULL;
}
