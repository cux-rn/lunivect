/*
 * Lunivect UI - Phase 3 Menu, MenuItem, and MenuSeparator widgets (T3-UI-04, RFC-0014 §5).
 * SPDX-License-Identifier: MIT
 */
#include "widget_common.h"
#include "lunivect/ui_workbench.h"

#include <math.h>
#include <string.h>

#define LNV_WMENU_HOVER_OPEN_NS 150000000LL /* 150 ms cascading submenu hover delay (RFC-0014 §5.4) */
#define LNV_WMENU_SCROLL_TICK_NS 30000000LL /* 30 ms continuous hover-scroll step (RFC-0014 §5.5) */
#define LNV_WMENU_ARROW_BTN_H   18.0f
#define LNV_WMENU_ARROW_STEP    24.0f /* for each tick while the pointer rests on an arrow */
#define LNV_WMENU_SCROLL_TICK_PX 8.0f
#define LNV_WMENU_MIN_WIDTH     140.0f
#define LNV_WMENU_ICON_COL_W    20.0f
#define LNV_WMENU_ARROW_COL_W   16.0f
#define LNV_WMENU_COL_GAP       8.0f
#define LNV_WMENU_SHORTCUT_GAP  20.0f

typedef struct LnvUiMenuState_ {
    LnvNode parent_menu;
    LnvNode parent_item;
    LnvNode open_child_menu;
    LnvNode open_child_item;
    LnvNode hover_pending_item;
    float col_icon_w;
    float col_label_w;
    float col_shortcut_w;
    float scroll_y;
    float max_scroll;
    float content_h;
    float vis_h;
    float arrow_h;
    LnvRect content_rect;
    int8_t scroll_dir; /* -1 = up, 0 = none, +1 = down */
    bool has_any_submenu;
    bool overflowing;
    bool scroll_timer_pending;
    uint8_t mnem_mode;           /* 0=auto, 1=always, 2=never (matches MenuBar showMnemonics) */
    bool show_mnemonics;
} LnvUiMenuState_;

typedef struct LnvUiMenuItemState_ {
    LnvUiTextCache_ label_tc;
    LnvUiTextCache_ shortcut_tc;
    char shortcut_buf[64];
    uint32_t sem_name_id;        /* what a reader was told last, without the '&' */
    bool activating;
} LnvUiMenuItemState_;

/* ==== Helpers ================================================================================ */

static bool lnv_wmenu_is_menu_(const LnvUi *ui, const LnvUiNode_ *n)
{
    const LnvUiClassEntry_ *cls;
    if (n == NULL) return false;
    cls = lnv_uireg_class_by_id_(ui, LNV_WIDGET_MENU);
    return cls != NULL && lnv_uireg_class_is_a_(ui, n->class_slot, cls->slot);
}

static bool lnv_wmenu_is_item_(const LnvUi *ui, const LnvUiNode_ *n)
{
    const LnvUiClassEntry_ *cls;
    if (n == NULL) return false;
    cls = lnv_uireg_class_by_id_(ui, LNV_WIDGET_MENU_ITEM);
    return cls != NULL && lnv_uireg_class_is_a_(ui, n->class_slot, cls->slot);
}

static LnvUiMenuState_ *lnv_wmenu_state_(const LnvUi *ui, LnvNode menu)
{
    LnvUiNode_ *n = lnv_ui_get_node_(ui, menu);
    return (LnvUiMenuState_ *)lnv_ui_builtin_state_(ui, n, LNV_WIDGET_MENU);
}

static bool lnv_wmenu_bool_prop_(const LnvUi *ui, const LnvUiNode_ *n, LnvPropId pid, bool def_v)
{
    const LnvUiPropEntry_ *pe = lnv_uireg_prop_by_id_(ui, pid);
    LnvValue v;
    if (pe == NULL || !lnv_uiprop_is_applicable_(ui, n, pe)) return def_v;
    (void)lnv_uiprop_eval_(ui, n, pe, &v);
    return v.type == LNV_VALUE_BOOL ? v.u.b : def_v;
}

static const char *lnv_wmenu_str_prop_(const LnvUi *ui, const LnvUiNode_ *n, LnvPropId pid, size_t *out_len)
{
    const LnvUiPropEntry_ *pe = lnv_uireg_prop_by_id_(ui, pid);
    LnvValue v;
    if (out_len != NULL) *out_len = 0u;
    if (pe == NULL || !lnv_uiprop_is_applicable_(ui, n, pe)) return "";
    (void)lnv_uiprop_eval_(ui, n, pe, &v);
    if (v.type == LNV_VALUE_STRING && v.u.str.ptr != NULL) {
        if (out_len != NULL) *out_len = v.u.str.len;
        return v.u.str.ptr;
    }
    return "";
}

static LnvCommand lnv_wmenu_cmd_prop_(const LnvUi *ui, const LnvUiNode_ *n)
{
    LnvCommand none;
    const LnvUiPropEntry_ *pe = lnv_uireg_prop_by_id_(ui, LNV_PROP_COMMAND);
    LnvValue v;
    none.id = 0u;
    if (pe == NULL || !lnv_uiprop_is_applicable_(ui, n, pe)) return none;
    (void)lnv_uiprop_eval_(ui, n, pe, &v);
    return v.type == LNV_VALUE_COMMAND ? v.u.command : none;
}

static LnvNode lnv_wmenu_submenu_prop_(const LnvUi *ui, const LnvUiNode_ *n)
{
    LnvNode none;
    const LnvUiPropEntry_ *pe = lnv_uireg_prop_by_id_(ui, LNV_PROP_SUBMENU);
    LnvValue v;
    none.id = 0u;
    if (pe == NULL || !lnv_uiprop_is_applicable_(ui, n, pe)) return none;
    (void)lnv_uiprop_eval_(ui, n, pe, &v);
    return v.type == LNV_VALUE_NODE ? v.u.node : none;
}

static bool lnv_wmenu_item_is_enabled_(const LnvUi *ui, const LnvUiNode_ *n)
{
    LnvCommand cmd;
    if (n == NULL) return false;
    if (n->layout_cache.visibility != 0u) return false;
    if ((n->layout_cache.flags & LNV_UI_HOT_FLAG_ENABLED) == 0u || (n->states & LNV_STATE_DISABLED) != 0u) {
        return false;
    }
    cmd = lnv_wmenu_cmd_prop_(ui, n);
    if (cmd.id != 0u && lnv_uiev_is_command_disabled_(ui, cmd)) return false;
    return true;
}

static const char *lnv_wmenu_item_label_(const LnvUi *ui, const LnvUiNode_ *n, size_t *out_len)
{
    size_t len = 0u;
    const char *s = lnv_wmenu_str_prop_(ui, n, LNV_PROP_TEXT, &len);
    if (len > 0u) {
        if (out_len != NULL) *out_len = len;
        return s;
    }
    {
        LnvCommand cmd = lnv_wmenu_cmd_prop_(ui, n);
        const char *lbl = NULL;
        if (cmd.id != 0u && lnv_uiev_command_info_(ui, cmd, &lbl, NULL) && lbl != NULL && lbl[0] != '\0') {
            if (out_len != NULL) *out_len = strlen(lbl);
            return lbl;
        }
    }
    if (out_len != NULL) *out_len = 0u;
    return "";
}

static LnvMeasureResult lnv_wmenu_item_measure_label_(LnvUi *ui, const LnvUiNode_ *n, LnvUiMenuItemState_ *ist,
                                                      LnvUiMnemonicInfo_ *out_mi)
{
    size_t raw_len = 0u;
    const char *raw = lnv_wmenu_item_label_(ui, n, &raw_len);
    char stack_buf[256];
    char *heap_buf = NULL;
    size_t heap_cap = 0u;
    const char *disp = raw;
    size_t disp_len = raw_len;
    LnvUiMnemonicInfo_ mi;
    LnvUiTextParams_ tp;
    LnvMeasureResult tm;

    memset(&mi, 0, sizeof(mi));
    if (raw_len > 0u && memchr(raw, '&', raw_len) != NULL) {
        char *dst = stack_buf;
        size_t cap = sizeof(stack_buf);
        if (raw_len >= cap) {
            heap_cap = raw_len + 1u;
            heap_buf = (char *)lnv_alloc(ui->alloc, heap_cap, 1u);
            if (heap_buf != NULL) {
                dst = heap_buf;
                cap = heap_cap;
            }
        }
        disp_len = lnv_w_parse_mnemonic_(raw, raw_len, dst, cap, &mi);
        disp = dst;
    } else if (raw_len > 0u && out_mi != NULL) {
        (void)lnv_w_parse_mnemonic_(raw, raw_len, NULL, 0u, &mi);
    }

    memset(&tp, 0, sizeof(tp));
    tp.text = disp;
    tp.text_len = disp_len;
    tp.max_width = INFINITY;
    tp.max_lines = 1u;
    tm = lnv_w_text_cache_measure_(ui, n, &ist->label_tc, &tp);
    if (heap_buf != NULL) lnv_free(ui->alloc, heap_buf, heap_cap, 1u);
    if (out_mi != NULL) *out_mi = mi;
    return tm;
}

static const char *lnv_wmenu_item_shortcut_(const LnvUi *ui, const LnvUiNode_ *n, LnvUiMenuItemState_ *st,
                                            size_t *out_len)
{
    LnvCommand cmd = lnv_wmenu_cmd_prop_(ui, n);
    if (cmd.id != 0u) {
        LnvCommandInfo ci = lnv_command_info_default();
        if (lnv_ui_command_get_info(ui, cmd, &ci) == LNV_OK && ci.name != NULL) {
            LnvKeyChord eff[1];
            uint32_t cnt = 0u;
            LnvKeybindingOrigin orig = LNV_KEYBINDING_DEFAULT;
            memset(eff, 0, sizeof(eff));
            if (lnv_ui_keymap_get_effective(ui, ci.name, ci.scope, eff, 1u, &cnt, &orig) == LNV_OK) {
                if (cnt > 0u && eff[0].first.key != LNV_KEY_UNKNOWN) {
                    size_t slen = 0u;
                    if (lnv_ui_keymap_format_chord(ui, eff[0], st->shortcut_buf,
                                                   sizeof(st->shortcut_buf), &slen) == LNV_OK &&
                        slen > 0u) {
                        if (out_len != NULL) *out_len = slen;
                        return st->shortcut_buf;
                    }
                } else {
                    st->shortcut_buf[0] = '\0';
                    if (out_len != NULL) *out_len = 0u;
                    return "";
                }
            }
        }
    }
    return lnv_wmenu_str_prop_(ui, n, LNV_PROP_SHORTCUT_TEXT, out_len);
}

static bool lnv_wmenu_is_in_chain_(const LnvUi *ui, LnvNode menu, LnvNode candidate)
{
    LnvNode cur = menu;
    uint32_t guard = 0u;
    while (cur.id != 0u && guard++ < 64u) {
        const LnvUiMenuState_ *ms;
        if (cur.id == candidate.id) return true;
        ms = lnv_wmenu_state_(ui, cur);
        if (ms == NULL) break;
        cur = ms->parent_menu;
    }
    return false;
}

static LnvNode lnv_wmenu_root_menu_(const LnvUi *ui, LnvNode menu)
{
    LnvNode cur = menu;
    uint32_t guard = 0u;
    while (cur.id != 0u && guard++ < 64u) {
        const LnvUiMenuState_ *ms = lnv_wmenu_state_(ui, cur);
        if (ms == NULL || ms->parent_menu.id == 0u) break;
        cur = ms->parent_menu;
    }
    return cur;
}

static bool lnv_wmenu_set_scroll_(LnvUi *ui, LnvNode menu, float next_y)
{
    LnvUiNode_ *mn = lnv_ui_get_node_(ui, menu);
    LnvUiMenuState_ *ms = (LnvUiMenuState_ *)lnv_ui_builtin_state_(ui, mn, LNV_WIDGET_MENU);
    float clamped;
    lnv_uiscroll_moved_(ui, menu);
    if (ms == NULL || !ms->overflowing) return false;
    clamped = next_y;
    if (!isfinite(clamped)) return false;
    if (clamped < 0.0f) clamped = 0.0f;
    if (clamped > ms->max_scroll) clamped = ms->max_scroll;
    if (fabsf(clamped - ms->scroll_y) < 0.01f) return false;
    ms->scroll_y = clamped;
    lnv_ui_mark_node_dirty_(ui, mn, LNV_UI_DIRTY_ARRANGE | LNV_UI_DIRTY_RENDER);
    return true;
}

static void lnv_wmenu_scroll_range_(const LnvUi *ui, const LnvUiNode_ *n, LnvUiScrollRange_ *io_range)
{
    const LnvUiMenuState_ *ms = (const LnvUiMenuState_ *)n->widget_state;
    LNV_UNUSED(ui);
    if (!ms->overflowing) return;
    io_range->back[1] = fmax(0.0, (double)ms->scroll_y);
    io_range->forward[1] = fmax(0.0, (double)ms->max_scroll - (double)ms->scroll_y);
}

static void lnv_wmenu_scroll_by_(LnvUi *ui, LnvNode menu, const double *delta)
{
    const LnvUiNode_ *mn = lnv_ui_get_node_(ui, menu);
    if (mn != NULL) (void)lnv_wmenu_set_scroll_(ui, menu, ((const LnvUiMenuState_ *)mn->widget_state)->scroll_y + (float)delta[1]);
}

static void lnv_wmenu_reset_scroll_(LnvUiMenuState_ *ms)
{
    if (ms == NULL) return;
    ms->scroll_y = 0.0f;
    ms->scroll_dir = 0;
    ms->scroll_timer_pending = false;
}

static void lnv_wmenu_ensure_item_visible_(LnvUi *ui, LnvNode menu, LnvNode item)
{
    const LnvUiNode_ *mn = lnv_ui_get_node_(ui, menu);
    LnvUiMenuState_ *ms = (LnvUiMenuState_ *)lnv_ui_builtin_state_(ui, mn, LNV_WIDGET_MENU);
    LnvNode ch;
    float y = 0.0f;
    float item_top = 0.0f;
    float item_h = 0.0f;
    bool found = false;
    bool has_prev_vis = false;
    bool has_next_vis = false;

    if (ms == NULL || !ms->overflowing || item.id == 0u) return;
    ch = mn->first_child;
    while (ch.id != 0u) {
        const LnvUiNode_ *cn = lnv_ui_get_node_(ui, ch);
        if (cn == NULL) break;
        if (cn->layout_cache.visibility == 0u) {
            float ch_h = cn->layout.measured.size.y;
            if (ch.id == item.id) {
                item_top = y;
                item_h = ch_h;
                found = true;
            } else if (!found) {
                has_prev_vis = true;
            } else {
                has_next_vis = true;
            }
            y += ch_h;
        }
        ch = cn->next_sibling;
    }
    if (!found) return;
    if (!has_prev_vis) {
        (void)lnv_wmenu_set_scroll_(ui, menu, 0.0f);
    } else if (!has_next_vis) {
        (void)lnv_wmenu_set_scroll_(ui, menu, ms->max_scroll);
    } else if (item_top < ms->scroll_y) {
        (void)lnv_wmenu_set_scroll_(ui, menu, item_top);
    } else if (item_top + item_h > ms->scroll_y + ms->vis_h) {
        (void)lnv_wmenu_set_scroll_(ui, menu, item_top + item_h - ms->vis_h);
    }
}

static int8_t lnv_wmenu_arrow_dir_at_(const LnvUi *ui, const LnvUiNode_ *mn, const LnvUiMenuState_ *ms, LnvVec2 win_pt)
{
    LnvRect wb;
    float ly;
    float top_end;
    float bot_start;
    if (mn == NULL || ms == NULL || !ms->overflowing) return 0;
    wb = lnv_node_window_bounds(ui->self_mut, mn->self_handle);
    if (win_pt.x < wb.x || win_pt.x >= wb.x + wb.w || win_pt.y < wb.y || win_pt.y >= wb.y + wb.h) {
        return 0;
    }
    ly = win_pt.y - wb.y;
    top_end = ms->content_rect.y + ms->arrow_h;
    bot_start = ms->content_rect.y + ms->arrow_h + ms->vis_h;
    if (ly < top_end) return -1;
    if (ly >= bot_start) return +1;
    return 0;
}

static bool lnv_wmenu_can_scroll_(const LnvUiMenuState_ *ms, int8_t dir)
{
    if (ms == NULL || !ms->overflowing || dir == 0) return false;
    return dir < 0 ? (ms->scroll_y > 0.01f) : (ms->scroll_y < ms->max_scroll - 0.01f);
}

static void lnv_wmenu_focus_first_item_(LnvUi *ui, LnvNode menu, bool from_end)
{
    LnvUiNode_ *mn = lnv_ui_get_node_(ui, menu);
    LnvNode ch;
    if (mn == NULL) return;
    ch = from_end ? mn->last_child : mn->first_child;
    while (ch.id != 0u) {
        LnvUiNode_ *cn = lnv_ui_get_node_(ui, ch);
        if (cn == NULL) break;
        if (lnv_wmenu_is_item_(ui, cn) && lnv_wmenu_item_is_enabled_(ui, cn)) {
            (void)lnv_node_focus(ui, ch, LNV_FOCUS_ARROW);
            lnv_wmenu_ensure_item_visible_(ui, menu, ch);
            return;
        }
        ch = from_end ? cn->prev_sibling : cn->next_sibling;
    }
}

static void lnv_wmenu_move_item_focus_(LnvUi *ui, LnvNode menu, LnvNode cur_item, int dir)
{
    LnvUiNode_ *mn = lnv_ui_get_node_(ui, menu);
    LnvNode start_h, it;
    uint32_t guard = 0u;
    if (mn == NULL || mn->child_count == 0u) return;

    if (cur_item.id == 0u || cur_item.id == menu.id) {
        lnv_wmenu_focus_first_item_(ui, menu, dir < 0);
        return;
    }
    start_h = cur_item;
    it = cur_item;
    while (guard++ <= mn->child_count + 1u) {
        LnvUiNode_ *cn = lnv_ui_get_node_(ui, it);
        if (cn == NULL) break;
        it = (dir > 0) ? cn->next_sibling : cn->prev_sibling;
        if (it.id == 0u) it = (dir > 0) ? mn->first_child : mn->last_child;
        if (it.id == 0u) break;
        cn = lnv_ui_get_node_(ui, it);
        if (cn != NULL && lnv_wmenu_is_item_(ui, cn) && lnv_wmenu_item_is_enabled_(ui, cn)) {
            (void)lnv_node_focus(ui, it, LNV_FOCUS_ARROW);
            lnv_wmenu_ensure_item_visible_(ui, menu, it);
            return;
        }
        if (it.id == start_h.id) break;
    }
}

static LnvResult lnv_wmenu_open_submenu_(LnvUi *ui, LnvNode parent_menu, LnvNode item, bool focus_first)
{
    LnvUiMenuState_ *pms = lnv_wmenu_state_(ui, parent_menu);
    LnvUiNode_ *in = lnv_ui_get_node_(ui, item);
    LnvNode sub_h;
    LnvUiNode_ *sub_n;
    LnvUiMenuState_ *sms;
    LnvPopupDesc pd;
    LnvResult r;

    if (pms == NULL || in == NULL) return LNV_ERR_STALE_HANDLE;
    sub_h = lnv_wmenu_submenu_prop_(ui, in);
    if (sub_h.id == 0u) return LNV_ERR_INVALID_ARGUMENT;
    sub_n = lnv_ui_get_node_(ui, sub_h);
    if (sub_n == NULL) return LNV_ERR_STALE_HANDLE;
    if (!lnv_wmenu_is_menu_(ui, sub_n)) return LNV_ERR_INVALID_ARGUMENT;

    if (pms->open_child_menu.id == sub_h.id && lnv_uipop_is_open_(ui, sub_h)) {
        if (focus_first) lnv_wmenu_focus_first_item_(ui, sub_h, false);
        return LNV_OK;
    }

    /* Cycle detection: reject if submenu is already open anywhere in this chain or overlay (RFC-0014 §5.4). */
    if (lnv_wmenu_is_in_chain_(ui, parent_menu, sub_h) || lnv_uipop_is_open_(ui, sub_h)) {
        return lnv_ui_fail_(ui, LNV_ERR_PRECONDITION, "Menu: cascading submenu cycle or submenu already open");
    }

    /* At most one open child submenu per level. */
    if (pms->open_child_menu.id != 0u) {
        lnv_menu_close(ui, pms->open_child_menu);
    }

    memset(&pd, 0, sizeof(pd));
    pd.size = (uint32_t)sizeof(pd);
    pd.content = sub_h;
    pd.anchor = item;
    pd.placement = LNV_POPUP_END;
    pd.offset = lnv_vec2(0.0f, 0.0f);
    pd.flags = LNV_POPUP_LIGHT_DISMISS | (focus_first ? 0u : LNV_POPUP_NO_FOCUS);

    r = lnv_uipop_open_custom_(ui, &pd, false, lnv_vec2(0.0f, 0.0f), false);
    if (r != LNV_OK) return r;

    sms = lnv_wmenu_state_(ui, sub_h);
    if (sms != NULL) {
        sms->parent_menu = parent_menu;
        sms->parent_item = item;
        sms->mnem_mode = pms->mnem_mode;
        sms->show_mnemonics = pms->show_mnemonics;
        lnv_wmenu_reset_scroll_(sms);
    }
    pms->open_child_menu = sub_h;
    pms->open_child_item = item;
    in->states |= LNV_STATE_SELECTED;
    lnv_ui_mark_node_dirty_(ui, in, LNV_UI_DIRTY_STYLE | LNV_UI_DIRTY_RENDER);
    if (focus_first) {
        lnv_wmenu_focus_first_item_(ui, sub_h, false);
    }
    return LNV_OK;
}

static bool lnv_wmenu_handle_click_(LnvUi *ui, LnvNode menu, LnvNode item, bool from_keyboard)
{
    LnvUiNode_ *in = lnv_ui_get_node_(ui, item);
    LnvNode sub_h;
    LnvNode root_menu;

    if (in == NULL || !lnv_wmenu_item_is_enabled_(ui, in)) return true; /* swallow disabled click */
    sub_h = lnv_wmenu_submenu_prop_(ui, in);
    if (sub_h.id != 0u) {
        (void)lnv_wmenu_open_submenu_(ui, menu, item, from_keyboard);
        return true;
    }

    if (lnv_wmenu_bool_prop_(ui, in, LNV_PROP_CHECKABLE, false)) {
        bool cur_chk = lnv_wmenu_bool_prop_(ui, in, LNV_PROP_CHECKED, false);
        (void)lnv_node_set_bool(ui, item, LNV_PROP_CHECKED, !cur_chk);
        in = lnv_ui_get_node_(ui, item);
        if (in != NULL) {
            if (!cur_chk) in->states |= LNV_STATE_CHECKED;
            else in->states &= ~LNV_STATE_CHECKED;
            lnv_ui_mark_node_dirty_handle_(ui, item, LNV_UI_DIRTY_STYLE | LNV_UI_DIRTY_RENDER | LNV_UI_DIRTY_SEMANTICS);
        }
    }

    root_menu = lnv_wmenu_root_menu_(ui, menu);
    /* Close entire menu chain and restore pre-open focus (RFC-0014 §5.4).
     * Return false so ui_events.c step 4 executes any bound LNV_PROP_COMMAND once (shared by pointer/key/semantic). */
    lnv_menu_close(ui, root_menu);
    return false;
}

/* ==== Menu Widget Callbacks ================================================================== */

static LnvResult lnv_wmenu_init_(const LnvWidgetSelf *self)
{
    LnvUiMenuState_ *ms = (LnvUiMenuState_ *)self->state;
    memset(ms, 0, sizeof(*ms));
    return LNV_OK;
}

static void lnv_wmenu_fini_(const LnvWidgetSelf *self)
{
    LnvUiMenuState_ *ms = (LnvUiMenuState_ *)self->state;
    /* Destroying a Menu detaches any open child submenu popups but NEVER destroys submenu nodes (RFC-0014 §5.2). */
    if (ms->open_child_menu.id != 0u) {
        lnv_menu_close(self->ui, ms->open_child_menu);
        ms->open_child_menu.id = 0u;
        ms->open_child_item.id = 0u;
    }
    if (ms->parent_menu.id != 0u) {
        LnvUiMenuState_ *pms = lnv_wmenu_state_(self->ui, ms->parent_menu);
        if (pms != NULL && pms->open_child_menu.id == self->node.id) {
            pms->open_child_menu.id = 0u;
            pms->open_child_item.id = 0u;
        }
    }
}

static LnvMeasureResult lnv_wmenu_measure_(const LnvWidgetSelf *self, LnvConstraints constraints)
{
    LnvUi *ui = self->ui;
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, self->node);
    LnvUiMenuState_ *ms = (LnvUiMenuState_ *)self->state;
    LnvMeasureResult res;
    LnvNode ch;
    float max_icon = 0.0f, max_label = 0.0f, max_shortcut = 0.0f;
    float total_h = 0.0f;
    bool any_sub = false;
    float item_w;

    res.size = lnv_vec2(0.0f, 0.0f);
    res.baseline = 0.0f;
    if (n == NULL) return res;

    /* Pass 1: align all MenuItem columns (icon/check, label, shortcut, submenu arrow). */
    ch = n->first_child;
    while (ch.id != 0u) {
        LnvUiNode_ *cn = lnv_ui_get_node_(ui, ch);
        if (cn == NULL) break;
        if (cn->layout_cache.visibility == 0u && lnv_wmenu_is_item_(ui, cn)) {
            LnvUiMenuItemState_ *ist = (LnvUiMenuItemState_ *)lnv_ui_builtin_state_(ui, cn, LNV_WIDGET_MENU_ITEM);
            size_t ilen = 0u, slen = 0u;
            const char *sc = ist != NULL ? lnv_wmenu_item_shortcut_(ui, cn, ist, &slen) : "";
            const char *iname = lnv_wmenu_str_prop_(ui, cn, LNV_PROP_ICON_NAME, &ilen);
            if (ilen > 0u || lnv_wmenu_bool_prop_(ui, cn, LNV_PROP_CHECKABLE, false)) {
                max_icon = LNV_WMENU_ICON_COL_W;
            }
            if (ilen > 0u) {
                lnv_ui_icon_mark_needed_(ui, iname);
            }
            if (lnv_wmenu_submenu_prop_(ui, cn).id != 0u) {
                any_sub = true;
            }
            if (ist != NULL) {
                LnvMeasureResult tm = lnv_wmenu_item_measure_label_(ui, cn, ist, NULL);
                if (tm.size.x > max_label) max_label = tm.size.x;
                if (slen > 0u) {
                    LnvUiTextParams_ tp;
                    memset(&tp, 0, sizeof(tp));
                    tp.text = sc;
                    tp.text_len = slen;
                    tp.max_width = INFINITY;
                    tp.max_lines = 1u;
                    tm = lnv_w_text_cache_measure_(ui, cn, &ist->shortcut_tc, &tp);
                    if (tm.size.x > max_shortcut) max_shortcut = tm.size.x;
                }
            }
        }
        ch = cn->next_sibling;
    }

    ms->col_icon_w = max_icon;
    ms->col_label_w = max_label;
    ms->col_shortcut_w = max_shortcut;
    ms->has_any_submenu = any_sub;

    item_w = 16.0f + max_icon + (max_icon > 0.0f ? LNV_WMENU_COL_GAP : 0.0f) + max_label +
             (max_shortcut > 0.0f ? LNV_WMENU_SHORTCUT_GAP + max_shortcut : 0.0f) +
             (any_sub ? LNV_WMENU_COL_GAP + LNV_WMENU_ARROW_COL_W : 0.0f);
    if (item_w < LNV_WMENU_MIN_WIDTH) item_w = LNV_WMENU_MIN_WIDTH;
    if (isfinite(constraints.max_width)) {
        float avail = fmaxf(0.0f, constraints.max_width);
        if (item_w > avail) item_w = avail;
    }

    /* Pass 2: measure each child with unified column width. */
    ch = n->first_child;
    while (ch.id != 0u) {
        LnvUiNode_ *cn = lnv_ui_get_node_(ui, ch);
        if (cn == NULL) break;
        if (cn->layout_cache.visibility == 0u) {
            LnvConstraints cc;
            LnvMeasureResult cm;
            cc.min_width = item_w;
            cc.max_width = item_w;
            cc.min_height = 0.0f;
            cc.max_height = INFINITY;
            cm = lnv_widget_measure_child(self, ch, cc);
            total_h += cm.size.y;
            if (cm.size.x > item_w) item_w = cm.size.x;
        }
        ch = cn->next_sibling;
    }

    ms->content_h = total_h;
    if (isfinite(constraints.max_height) && total_h > fmaxf(0.0f, constraints.max_height) + 0.5f) {
        ms->overflowing = true;
    } else {
        ms->overflowing = false;
        ms->scroll_y = 0.0f;
        ms->max_scroll = 0.0f;
        ms->scroll_dir = 0;
    }

    res.size.x = fminf(fmaxf(item_w, constraints.min_width), constraints.max_width);
    res.size.y = fminf(fmaxf(total_h, constraints.min_height), constraints.max_height);
    return res;
}

static void lnv_wmenu_arrange_(const LnvWidgetSelf *self, LnvRect content_rect)
{
    LnvUi *ui = self->ui;
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, self->node);
    LnvUiMenuState_ *ms = (LnvUiMenuState_ *)self->state;
    float total_h = 0.0f;
    float y;
    LnvNode ch;
    if (n == NULL) return;

    ch = n->first_child;
    while (ch.id != 0u) {
        const LnvUiNode_ *cn = lnv_ui_get_node_(ui, ch);
        if (cn == NULL) break;
        if (cn->layout_cache.visibility == 0u) {
            total_h += cn->layout.measured.size.y;
        }
        ch = cn->next_sibling;
    }

    ms->content_rect = content_rect;
    ms->content_h = total_h;
    if (ms->overflowing && total_h > content_rect.h + 0.5f) {
        ms->arrow_h = fminf(LNV_WMENU_ARROW_BTN_H, fmaxf(0.0f, content_rect.h * 0.25f));
        ms->vis_h = fmaxf(0.0f, content_rect.h - 2.0f * ms->arrow_h);
        ms->max_scroll = fmaxf(0.0f, total_h - ms->vis_h);
        if (ms->scroll_y < 0.0f) ms->scroll_y = 0.0f;
        if (ms->scroll_y > ms->max_scroll) ms->scroll_y = ms->max_scroll;
        y = content_rect.y + ms->arrow_h - ms->scroll_y - lnv_uiscroll_over_(ui, self->node).y;
    } else {
        ms->overflowing = false;
        ms->arrow_h = 0.0f;
        ms->vis_h = content_rect.h;
        ms->max_scroll = 0.0f;
        ms->scroll_y = 0.0f;
        ms->scroll_dir = 0;
        y = content_rect.y;
    }

    ch = n->first_child;
    while (ch.id != 0u) {
        LnvUiNode_ *cn = lnv_ui_get_node_(ui, ch);
        if (cn == NULL) break;
        if (cn->layout_cache.visibility == 0u) {
            float ch_h = cn->layout.measured.size.y;
            lnv_widget_arrange_child(self, ch, lnv_rect(content_rect.x, y, content_rect.w, ch_h));
            y += ch_h;
        }
        ch = cn->next_sibling;
    }
}

static bool lnv_wmenu_child_area_(const LnvUi *ui, const LnvUiNode_ *n, LnvRect *out_area)
{
    const LnvUiMenuState_ *ms;
    (void)ui;
    ms = (const LnvUiMenuState_ *)n->widget_state;
    if (ms == NULL || !ms->overflowing) return false;
    *out_area = lnv_rect(ms->content_rect.x, ms->content_rect.y + ms->arrow_h, ms->content_rect.w, ms->vis_h);
    return true;
}

static void lnv_wmenu_post_draw_(LnvUi *ui, const LnvUiNode_ *n, LnvCanvas *canvas, LnvRect bounds)
{
    const LnvUiMenuState_ *ms;
    LnvColor8 active_col, dis_col, border_col, hover_col;
    LnvPaint bp;
    LnvRect cr;
    float ah;
    bool can_up, can_down;
    (void)bounds;

    if (n == NULL || canvas == NULL) return;
    ms = (const LnvUiMenuState_ *)n->widget_state;
    if (ms == NULL || !ms->overflowing || ms->arrow_h < 4.0f) return;

    cr = ms->content_rect;
    ah = ms->arrow_h;
    can_up = lnv_wmenu_can_scroll_(ms, -1);
    can_down = lnv_wmenu_can_scroll_(ms, +1);
    active_col = lnv_w_theme_color_(ui, n, "color.textMuted", lnv_color8(90u, 100u, 114u, 255u));
    dis_col = lnv_w_theme_color_(ui, n, "color.textDisabled", lnv_color8(154u, 164u, 178u, 255u));
    border_col = lnv_w_theme_color_(ui, n, "color.border", lnv_color8(203u, 210u, 220u, 255u));
    hover_col = lnv_w_theme_color_(ui, n, "color.list.hover", lnv_color8(226u, 232u, 240u, 255u));
    bp = lnv_paint_solid(border_col);

    /* Top scroll arrow band */
    {
        LnvRect band = lnv_rect(cr.x, cr.y, cr.w, ah);
        float isz = fminf(12.0f, ah - 2.0f);
        LnvRect ibox = lnv_rect(band.x + (band.w - isz) * 0.5f, band.y + (band.h - isz) * 0.5f, isz, isz);
        if (ms->scroll_dir < 0 && can_up) {
            LnvPaint hp = lnv_paint_solid(hover_col);
            lnv_canvas_fill_rounded_rect(canvas, band, lnv_w_theme_radii_(ui, n, "radius.sm", 4.0f), &hp);
        }
        lnv_ui_icon_draw_(ui, canvas, "chevron-up", ibox, can_up ? active_col : dis_col);
        if (can_up) {
            lnv_canvas_fill_rect(canvas, lnv_rect(band.x + 2.0f, floorf(band.y + band.h) - 1.0f, fmaxf(0.0f, band.w - 4.0f), 1.0f),
                                 &bp);
        }
    }

    /* Bottom scroll arrow band */
    {
        LnvRect band = lnv_rect(cr.x, cr.y + ah + ms->vis_h, cr.w, ah);
        float isz = fminf(12.0f, ah - 2.0f);
        LnvRect ibox = lnv_rect(band.x + (band.w - isz) * 0.5f, band.y + (band.h - isz) * 0.5f, isz, isz);
        if (ms->scroll_dir > 0 && can_down) {
            LnvPaint hp = lnv_paint_solid(hover_col);
            lnv_canvas_fill_rounded_rect(canvas, band, lnv_w_theme_radii_(ui, n, "radius.sm", 4.0f), &hp);
        }
        lnv_ui_icon_draw_(ui, canvas, "chevron-down", ibox, can_down ? active_col : dis_col);
        if (can_down) {
            lnv_canvas_fill_rect(canvas, lnv_rect(band.x + 2.0f, floorf(band.y), fmaxf(0.0f, band.w - 4.0f), 1.0f), &bp);
        }
    }
}

static bool lnv_wmenu_on_event_(const LnvWidgetSelf *self, LnvUiEvent *event)
{
    LnvUi *ui = self->ui;
    LnvUiMenuState_ *ms = (LnvUiMenuState_ *)self->state;
    LnvUiNode_ *mn = lnv_ui_get_node_(ui, self->node);
    bool is_rtl = (mn != NULL && mn->layout_cache.direction == 2u);

    if (event->type == LNV_UI_EVENT_POPUP_CLOSED) {
        const LnvPopupClosedEventArgs *pa = (const LnvPopupClosedEventArgs *)event->args;
        LnvNode restore_pitem = ms->parent_item;
        /* Detach open descendants and clear parent link on close (RFC-0014 §5.4). */
        if (ms->open_child_menu.id != 0u) {
            LnvNode child_m = ms->open_child_menu;
            ms->open_child_menu.id = 0u;
            ms->open_child_item.id = 0u;
            lnv_menu_close(ui, child_m);
        }
        if (ms->parent_item.id != 0u) {
            LnvUiNode_ *pin = lnv_ui_get_node_(ui, ms->parent_item);
            if (pin != NULL) {
                pin->states &= ~LNV_STATE_SELECTED;
                lnv_ui_mark_node_dirty_handle_(ui, ms->parent_item, LNV_UI_DIRTY_STYLE | LNV_UI_DIRTY_RENDER);
            }
        }
        if (ms->parent_menu.id != 0u) {
            LnvUiMenuState_ *pms = lnv_wmenu_state_(ui, ms->parent_menu);
            if (pms != NULL && pms->open_child_menu.id == self->node.id) {
                pms->open_child_menu.id = 0u;
                pms->open_child_item.id = 0u;
            }
        }
        ms->parent_menu.id = 0u;
        ms->parent_item.id = 0u;
        ms->hover_pending_item.id = 0u;
        lnv_wmenu_reset_scroll_(ms);
        if (pa != NULL && pa->reason == LNV_POPUP_CLOSE_ESCAPE && restore_pitem.id != 0u &&
            lnv_ui_get_node_(ui, restore_pitem) != NULL) {
            (void)lnv_node_focus(ui, restore_pitem, LNV_FOCUS_ARROW);
        }
        return false;
    }

    if (event->type == LNV_UI_EVENT_POINTER_WHEEL && event->input != NULL) {
        LnvRect box = lnv_node_bounds(ui, self->node);
        LnvVec2 wheel = lnv_uiev_wheel_delta_(event->input, lnv_vec2(box.w, box.h));
        return lnv_uiscroll_add_(ui, self->node, lnv_vec2(0.0f, wheel.y), event->input);
    }

    if ((event->type == LNV_UI_EVENT_POINTER_MOVE || event->type == LNV_UI_EVENT_POINTER_ENTER) &&
        event->input != NULL) {
        int8_t dir = lnv_wmenu_arrow_dir_at_(ui, mn, ms, lnv_vec2(event->input->u.pointer.x, event->input->u.pointer.y));
        if (dir != 0 && lnv_wmenu_can_scroll_(ms, dir)) {
            int8_t prev_dir = ms->scroll_dir;
            ms->hover_pending_item.id = 0u;
            ms->scroll_dir = dir;
            if (prev_dir != dir && mn != NULL) {
                lnv_ui_mark_node_dirty_(ui, mn, LNV_UI_DIRTY_RENDER);
            }
            if (!ms->scroll_timer_pending) {
                ms->scroll_timer_pending = true;
                lnv_widget_request_timer(self, lnv_ui_deadline_add_(ui->frame.time_ns, LNV_WMENU_SCROLL_TICK_NS));
            }
        } else if (ms->scroll_dir != 0) {
            ms->scroll_dir = 0;
            if (mn != NULL) {
                lnv_ui_mark_node_dirty_(ui, mn, LNV_UI_DIRTY_RENDER);
            }
        }
        return false;
    }

    if (event->type == LNV_UI_EVENT_POINTER_LEAVE) {
        if (ms->scroll_dir != 0) {
            ms->scroll_dir = 0;
            if (mn != NULL) {
                lnv_ui_mark_node_dirty_(ui, mn, LNV_UI_DIRTY_RENDER);
            }
        }
        return false;
    }

    if (event->type == LNV_UI_EVENT_POINTER_DOWN && event->input != NULL) {
        int8_t dir = lnv_wmenu_arrow_dir_at_(ui, mn, ms, lnv_vec2(event->input->u.pointer.x, event->input->u.pointer.y));
        if (dir != 0) {
            (void)lnv_wmenu_set_scroll_(ui, self->node, ms->scroll_y + (float)dir * LNV_WMENU_ARROW_STEP);
            return true;
        }
        return false;
    }

    if (event->type == LNV_UI_EVENT_TIMER) {
        ms->scroll_timer_pending = false;
        if (ms->overflowing && ms->scroll_dir != 0) {
            float step = (float)ms->scroll_dir * LNV_WMENU_SCROLL_TICK_PX;
            (void)lnv_wmenu_set_scroll_(ui, self->node, ms->scroll_y + step);
            if (lnv_wmenu_can_scroll_(ms, ms->scroll_dir)) {
                ms->scroll_timer_pending = true;
                lnv_widget_request_timer(self, lnv_ui_deadline_add_(ui->frame.time_ns, LNV_WMENU_SCROLL_TICK_NS));
            } else {
                ms->scroll_dir = 0;
                if (mn != NULL) {
                    lnv_ui_mark_node_dirty_(ui, mn, LNV_UI_DIRTY_RENDER);
                }
            }
        }
        return true;
    }

    if (event->type == LNV_UI_EVENT_KEY_DOWN && event->input != NULL) {
        const LnvKeyEventData *ke = &event->input->u.key;
        LnvKey close_dir = is_rtl ? LNV_KEY_RIGHT : LNV_KEY_LEFT;
        LnvKey open_dir = is_rtl ? LNV_KEY_LEFT : LNV_KEY_RIGHT;
        LnvNode focused = ui->focused_node;

        if (ke->key == LNV_KEY_DOWN) {
            lnv_wmenu_move_item_focus_(ui, self->node, focused, +1);
            return true;
        }
        if (ke->key == LNV_KEY_UP) {
            lnv_wmenu_move_item_focus_(ui, self->node, focused, -1);
            return true;
        }
        if (ke->key == LNV_KEY_HOME) {
            lnv_wmenu_focus_first_item_(ui, self->node, false);
            return true;
        }
        if (ke->key == LNV_KEY_END) {
            lnv_wmenu_focus_first_item_(ui, self->node, true);
            return true;
        }
        if (ke->key == open_dir) {
            const LnvUiNode_ *fn = lnv_ui_get_node_(ui, focused);
            if (fn != NULL && fn->parent.id == self->node.id && lnv_wmenu_is_item_(ui, fn) &&
                lnv_wmenu_submenu_prop_(ui, fn).id != 0u && lnv_wmenu_item_is_enabled_(ui, fn)) {
                (void)lnv_wmenu_open_submenu_(ui, self->node, focused, true);
                return true;
            }
            return false;
        }
        if (ke->key == close_dir && ms->parent_menu.id != 0u) {
            LnvNode pitem = ms->parent_item;
            lnv_menu_close(ui, self->node);
            if (pitem.id != 0u && lnv_ui_get_node_(ui, pitem) != NULL) {
                (void)lnv_node_focus(ui, pitem, LNV_FOCUS_ARROW);
            }
            return true;
        }
        if (ke->key == LNV_KEY_ESCAPE) {
            LnvNode pitem = ms->parent_item;
            bool is_sub = (ms->parent_menu.id != 0u);
            lnv_menu_close(ui, self->node);
            if (is_sub && pitem.id != 0u && lnv_ui_get_node_(ui, pitem) != NULL) {
                (void)lnv_node_focus(ui, pitem, LNV_FOCUS_ARROW);
            }
            return true;
        }
        /* Mnemonics (KI-331): unique explicit '&' executes, duplicates cycle; items without '&' match by first letter (focus only). */
        if (lnv_w_is_mnemonic_key_(ke->key) && !ui->ime_composing &&
            (ke->mods & (LNV_MOD_CTRL | LNV_MOD_ALT | LNV_MOD_SUPER)) == 0u && mn != NULL) {
            uint32_t ch = lnv_w_cp_lower_((uint32_t)ke->key);
            LnvNode first_mnem = {0u}, next_mnem = {0u};
            LnvNode first_lead = {0u}, next_lead = {0u};
            uint32_t mnem_count = 0u;
            bool seen_focused = false;
            LnvNode ch_h = mn->first_child;
            while (ch_h.id != 0u) {
                const LnvUiNode_ *cn = lnv_ui_get_node_(ui, ch_h);
                if (cn == NULL) break;
                if (lnv_wmenu_is_item_(ui, cn) && lnv_wmenu_item_is_enabled_(ui, cn)) {
                    LnvUiMnemonicInfo_ mi;
                    size_t llen = 0u;
                    const char *raw = lnv_wmenu_item_label_(ui, cn, &llen);
                    (void)lnv_w_parse_mnemonic_(raw, llen, NULL, 0u, &mi);
                    if (mi.mnemonic == ch) {
                        mnem_count++;
                        if (first_mnem.id == 0u) first_mnem = ch_h;
                        if (seen_focused && next_mnem.id == 0u) next_mnem = ch_h;
                    } else if (mi.mnemonic == 0u && mi.first_cp == ch) {
                        if (first_lead.id == 0u) first_lead = ch_h;
                        if (seen_focused && next_lead.id == 0u) next_lead = ch_h;
                    }
                }
                if (ch_h.id == focused.id) seen_focused = true;
                ch_h = cn->next_sibling;
            }
            if (mnem_count == 1u) {
                const LnvUiNode_ *tn;
                LnvNode sub_h;
                if (ke->repeat) return true;
                tn = lnv_ui_get_node_(ui, first_mnem);
                if (tn == NULL) return false;
                sub_h = lnv_wmenu_submenu_prop_(ui, tn);
                if (sub_h.id != 0u) {
                    (void)lnv_node_focus(ui, first_mnem, LNV_FOCUS_ARROW);
                    lnv_wmenu_ensure_item_visible_(ui, self->node, first_mnem);
                    if (lnv_ui_get_node_(ui, first_mnem) != NULL && lnv_uipop_is_open_(ui, self->node)) {
                        (void)lnv_wmenu_open_submenu_(ui, self->node, first_mnem, true);
                    }
                } else {
                    LnvClickEventArgs ca;
                    ca.button = LNV_BUTTON_LEFT;
                    ca.clicks = 1u;
                    ca.mods = ke->mods;
                    (void)lnv_uiev_dispatch_ext_(ui, first_mnem, LNV_UI_EVENT_CLICK, LNV_ROUTING_BUBBLE, &ca);
                }
                return true;
            }
            if (mnem_count > 1u) {
                LnvNode target = (next_mnem.id != 0u) ? next_mnem : first_mnem;
                (void)lnv_node_focus(ui, target, LNV_FOCUS_ARROW);
                lnv_wmenu_ensure_item_visible_(ui, self->node, target);
                return true;
            }
            if (first_lead.id != 0u) {
                LnvNode target = (next_lead.id != 0u) ? next_lead : first_lead;
                (void)lnv_node_focus(ui, target, LNV_FOCUS_ARROW);
                lnv_wmenu_ensure_item_visible_(ui, self->node, target);
                return true;
            }
        }
    }

    return false;
}

/* ==== MenuItem Widget Callbacks ============================================================== */

static LnvResult lnv_wmi_init_(const LnvWidgetSelf *self)
{
    LnvUiMenuItemState_ *st = (LnvUiMenuItemState_ *)self->state;
    memset(st, 0, sizeof(*st));
    return LNV_OK;
}

static void lnv_wmi_fini_(const LnvWidgetSelf *self)
{
    LnvUiMenuItemState_ *st = (LnvUiMenuItemState_ *)self->state;
    lnv_w_text_cache_fini_(self->ui, &st->label_tc);
    lnv_w_text_cache_fini_(self->ui, &st->shortcut_tc);
    lnv_uival_str_release_(&self->ui->strings, st->sem_name_id);
}

static LnvMeasureResult lnv_wmi_measure_(const LnvWidgetSelf *self, LnvConstraints constraints)
{
    LnvUi *ui = self->ui;
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, self->node);
    LnvUiMenuItemState_ *st = (LnvUiMenuItemState_ *)self->state;
    LnvMeasureResult res;
    LnvMeasureResult tm;
    float w, h;

    res.size = lnv_vec2(0.0f, 0.0f);
    res.baseline = 0.0f;
    if (n == NULL) return res;

    lnv_ui_icon_mark_needed_(ui, "check");
    lnv_ui_icon_mark_needed_(ui, "chevron-left");
    lnv_ui_icon_mark_needed_(ui, "chevron-right");

    tm = lnv_wmenu_item_measure_label_(ui, n, st, NULL);

    w = tm.size.x;
    h = tm.size.y;
    if (h < 18.0f) h = 18.0f;

    res.size.x = fminf(fmaxf(w, constraints.min_width), constraints.max_width);
    res.size.y = fminf(fmaxf(h, constraints.min_height), constraints.max_height);
    res.baseline = tm.baseline;
    return res;
}

static void lnv_wmi_draw_(const LnvWidgetSelf *self, LnvCanvas *canvas, LnvRect bounds)
{
    LnvUi *ui = self->ui;
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, self->node);
    LnvUiMenuItemState_ *st = (LnvUiMenuItemState_ *)self->state;
    const LnvUiMenuState_ *ms;
    LnvRect cr;
    LnvColor8 fg, muted;
    bool enabled, is_rtl, has_sub, is_checkable, is_checked;
    float icon_w = 0.0f, arrow_w = 0.0f, sc_w = 0.0f;
    size_t ilen = 0u, slen = 0u;
    const char *icon_name, *sc_text;

    if (n == NULL || st == NULL) return;
    ms = lnv_wmenu_state_(ui, n->parent);
    if (ms != NULL) {
        icon_w = ms->col_icon_w;
        arrow_w = ms->has_any_submenu ? LNV_WMENU_ARROW_COL_W : 0.0f;
        sc_w = ms->col_shortcut_w;
    }

    enabled = lnv_wmenu_item_is_enabled_(ui, n);
    is_rtl = (n->layout_cache.direction == 2u);
    has_sub = (lnv_wmenu_submenu_prop_(ui, n).id != 0u);
    is_checkable = lnv_wmenu_bool_prop_(ui, n, LNV_PROP_CHECKABLE, false);
    is_checked = lnv_wmenu_bool_prop_(ui, n, LNV_PROP_CHECKED, false);
    icon_name = lnv_wmenu_str_prop_(ui, n, LNV_PROP_ICON_NAME, &ilen);
    sc_text = lnv_wmenu_item_shortcut_(ui, n, st, &slen);

    fg = enabled ? lnv_w_effective_fg_(ui, n)
                 : lnv_w_theme_color_(ui, n, "color.textDisabled", lnv_color8(154u, 164u, 178u, 255u));
    muted = enabled ? lnv_w_theme_color_(ui, n, "color.textMuted", lnv_color8(90u, 100u, 114u, 255u)) : fg;
    cr = lnv_w_content_rect_(n, bounds);

    /* Ensure text caches are fresh even if drawn without prior Menu measure. */
    LnvUiMnemonicInfo_ mi;
    memset(&mi, 0, sizeof(mi));
    (void)lnv_wmenu_item_measure_label_(ui, n, st, &mi);
    if (slen > 0u) {
        LnvUiTextParams_ tp;
        memset(&tp, 0, sizeof(tp));
        tp.text = sc_text;
        tp.text_len = slen;
        tp.max_width = INFINITY;
        tp.max_lines = 1u;
        (void)lnv_w_text_cache_measure_(ui, n, &st->shortcut_tc, &tp);
    }

    /* Leading check / icon column */
    if (icon_w > 0.0f) {
        float ix = is_rtl ? (cr.x + cr.w - icon_w) : cr.x;
        float iy = cr.y + (cr.h - 14.0f) * 0.5f;
        LnvRect ibox = lnv_rect(ix + (icon_w - 14.0f) * 0.5f, iy, 14.0f, 14.0f);
        if (is_checkable && is_checked) {
            lnv_ui_icon_draw_(ui, canvas, "check", ibox, fg);
        } else if (ilen > 0u) {
            lnv_ui_icon_draw_(ui, canvas, icon_name, ibox, fg);
        }
    }

    /* Label text */
    if (st->label_tc.valid) {
        float lx;
        float ly = cr.y + (cr.h - st->label_tc.measured_h) * 0.5f;
        if (!is_rtl) {
            lx = cr.x + (icon_w > 0.0f ? icon_w + LNV_WMENU_COL_GAP : 0.0f);
        } else {
            lx = cr.x + cr.w - (icon_w > 0.0f ? icon_w + LNV_WMENU_COL_GAP : 0.0f) - st->label_tc.measured_w;
        }
        lnv_w_text_cache_draw_(ui, canvas, &st->label_tc, lnv_vec2(lx, ly), cr, true, fg);
        if (ms != NULL && ms->show_mnemonics && mi.mnemonic != 0u && mi.mnem_byte_len > 0u) {
            lnv_w_draw_mnemonic_underline_(ui, self->node, canvas, &st->label_tc, lnv_vec2(lx, ly), cr,
                                           mi.mnem_byte_start, mi.mnem_byte_len, fg);
        }
    }

    /* Shortcut hint text */
    if (slen > 0u && st->shortcut_tc.valid) {
        float sx;
        float sy = cr.y + (cr.h - st->shortcut_tc.measured_h) * 0.5f;
        if (!is_rtl) {
            sx = cr.x + cr.w - (arrow_w > 0.0f ? arrow_w + LNV_WMENU_COL_GAP : 0.0f) - st->shortcut_tc.measured_w;
        } else {
            sx = cr.x + (arrow_w > 0.0f ? arrow_w + LNV_WMENU_COL_GAP : 0.0f);
        }
        (void)sc_w;
        lnv_w_text_cache_draw_(ui, canvas, &st->shortcut_tc, lnv_vec2(sx, sy), cr, true, muted);
    }

    /* Submenu arrow indicator via shared vector icon renderer */
    if (has_sub) {
        float ax = is_rtl ? (cr.x + 1.0f) : (cr.x + cr.w - LNV_WMENU_ARROW_COL_W + 1.0f);
        float ay = cr.y + (cr.h - 12.0f) * 0.5f;
        lnv_ui_icon_draw_(ui, canvas, is_rtl ? "chevron-left" : "chevron-right", lnv_rect(ax, ay, 12.0f, 12.0f), muted);
    }

    if ((n->states & LNV_STATE_FOCUS_VISIBLE) != 0u) {
        lnv_w_draw_focus_ring_(ui, n, canvas, bounds, lnv_w_node_radii_(ui, n));
    }
}

static bool lnv_wmi_on_event_(const LnvWidgetSelf *self, LnvUiEvent *event)
{
    LnvUi *ui = self->ui;
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, self->node);
    LnvNode parent_menu;
    LnvUiMenuState_ *ms;

    if (n == NULL) return false;
    parent_menu = n->parent;
    ms = lnv_wmenu_state_(ui, parent_menu);

    if (event->type == LNV_UI_EVENT_POINTER_ENTER) {
        if (ms != NULL && lnv_wmenu_item_is_enabled_(ui, n)) {
            if (lnv_wmenu_submenu_prop_(ui, n).id != 0u || ms->open_child_menu.id != 0u) {
                ms->hover_pending_item = self->node;
                lnv_widget_request_timer(self, lnv_ui_deadline_add_(ui->frame.time_ns, LNV_WMENU_HOVER_OPEN_NS));
            } else {
                ms->hover_pending_item.id = 0u;
            }
        }
        return false;
    }

    if (event->type == LNV_UI_EVENT_TIMER) {
        if (ms != NULL && ms->hover_pending_item.id == self->node.id) {
            ms->hover_pending_item.id = 0u;
            if ((n->states & LNV_STATE_HOVER) != 0u && lnv_wmenu_item_is_enabled_(ui, n)) {
                if (lnv_wmenu_submenu_prop_(ui, n).id != 0u) {
                    (void)lnv_wmenu_open_submenu_(ui, parent_menu, self->node, false);
                } else if (ms->open_child_menu.id != 0u) {
                    lnv_menu_close(ui, ms->open_child_menu);
                }
            }
        }
        return true;
    }

    if (event->type == LNV_UI_EVENT_CLICK) {
        bool from_kb = (event->input != NULL && event->input->type == LNV_EVENT_KEY_DOWN);
        return lnv_wmenu_handle_click_(ui, parent_menu, self->node, from_kb);
    }

    if (event->type == LNV_UI_EVENT_KEY_DOWN && event->input != NULL) {
        const LnvKeyEventData *ke = &event->input->u.key;
        if (ke->key == LNV_KEY_RETURN || ke->key == LNV_KEY_SPACE) {
            if (lnv_wmenu_item_is_enabled_(ui, n)) {
                LnvNode sub_h = lnv_wmenu_submenu_prop_(ui, n);
                if (sub_h.id != 0u) {
                    (void)lnv_wmenu_open_submenu_(ui, parent_menu, self->node, true);
                } else {
                    LnvClickEventArgs ca;
                    ca.button = LNV_BUTTON_LEFT;
                    ca.clicks = 1u;
                    ca.mods = ke->mods;
                    (void)lnv_uiev_dispatch_ext_(ui, self->node, LNV_UI_EVENT_CLICK, LNV_ROUTING_BUBBLE, &ca);
                }
                return true;
            }
        }
    }

    return false;
}

static void lnv_wmi_on_prop_changed_(const LnvWidgetSelf *self, LnvPropId prop_id)
{
    LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    if (n == NULL) return;
    if (prop_id == LNV_PROP_CHECKED) {
        bool chk = lnv_wmenu_bool_prop_(self->ui, n, LNV_PROP_CHECKED, false);
        if (chk) n->states |= LNV_STATE_CHECKED;
        else n->states &= ~LNV_STATE_CHECKED;
        lnv_ui_mark_node_dirty_(self->ui, n, LNV_UI_DIRTY_STYLE | LNV_UI_DIRTY_RENDER | LNV_UI_DIRTY_SEMANTICS);
    }
}

static void lnv_wmi_semantics_(const LnvWidgetSelf *self, LnvSemantics *out)
{
    LnvUi *ui = self->ui;
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, self->node);
    LnvUiMenuItemState_ *st = (LnvUiMenuItemState_ *)self->state;
    LnvNode sub;
    if (n == NULL) return;
    /* Always strip '&' mnemonics from MenuItem label; explicit accessibleName overrides after this callback. */
    {
        size_t llen = 0u;
        const char *lbl = lnv_wmenu_item_label_(ui, n, &llen);
        if (llen > 0u) {
            if (memchr(lbl, '&', llen) != NULL) {
                char stack_buf[256];
                char *heap_buf = NULL;
                size_t heap_cap = 0u;
                char *dst = stack_buf;
                size_t cap = sizeof(stack_buf);
                size_t dlen;
                uint32_t id = 0u;
                if (llen >= cap) {
                    heap_cap = llen + 1u;
                    heap_buf = (char *)lnv_alloc(ui->alloc, heap_cap, 1u);
                    if (heap_buf != NULL) {
                        dst = heap_buf;
                        cap = heap_cap;
                    }
                }
                dlen = lnv_w_parse_mnemonic_(lbl, llen, dst, cap, NULL);
                if (st != NULL && lnv_uival_intern_(&ui->strings, dst, dlen, &id) == LNV_OK) {
                    lnv_uival_str_release_(&ui->strings, st->sem_name_id);
                    st->sem_name_id = id;
                    out->name = lnv_uival_str_cstr_(&ui->strings, id, NULL);
                }
                if (heap_buf != NULL) lnv_free(ui->alloc, heap_buf, heap_cap, 1u);
            } else {
                out->name = lbl;
            }
        }
    }
    if (lnv_wmenu_bool_prop_(ui, n, LNV_PROP_CHECKED, false)) {
        out->states |= LNV_SEM_STATE_CHECKED;
    }
    if (!lnv_wmenu_item_is_enabled_(ui, n)) {
        out->states |= LNV_SEM_STATE_DISABLED;
    }
    sub = lnv_wmenu_submenu_prop_(ui, n);
    if (sub.id != 0u && lnv_ui_get_node_(ui, sub) != NULL) {
        out->actions |= LNV_SEM_ACTION_EXPAND | LNV_SEM_ACTION_COLLAPSE;
        if (lnv_uipop_is_open_(ui, sub)) {
            out->states |= LNV_SEM_STATE_EXPANDED;
        }
    }
}

static bool lnv_wmenu_item_is_checkable_(const LnvUi *ui, const LnvUiNode_ *n)
{
    LnvCommand cmd;
    if (lnv_wmenu_bool_prop_(ui, n, LNV_PROP_CHECKABLE, false)) return true;
    cmd = lnv_wmenu_cmd_prop_(ui, n);
    if (cmd.id != 0u) {
        LnvCommandInfo ci = lnv_command_info_default();
        if (lnv_ui_command_get_info(ui, cmd, &ci) == LNV_OK && ci.checkable) return true;
    }
    return false;
}

static LnvResult lnv_wmi_sem_info_(const LnvWidgetSelf *self, uint32_t sub_id, LnvSemanticInfo *io_info)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    if (sub_id != 0u) return LNV_ERR_NOT_FOUND;
    if (n == NULL) return LNV_ERR_STALE_HANDLE;
    if (lnv_wmenu_item_is_checkable_(self->ui, n)) {
        io_info->flags |= LNV_SEM_FLAG_CHECKABLE;
    }
    return LNV_OK;
}

static LnvResult lnv_wmi_sem_action_(const LnvWidgetSelf *self, uint32_t sub_id, uint32_t action, const LnvValue *arg)
{
    LnvUi *ui = self->ui;
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, self->node);
    LnvNode sub;
    (void)arg;
    if (sub_id != 0u) return LNV_ERR_NOT_FOUND;
    if (n == NULL) return LNV_ERR_STALE_HANDLE;
    sub = lnv_wmenu_submenu_prop_(ui, n);
    if (action == LNV_SEM_ACTION_EXPAND) {
        if (sub.id == 0u || lnv_ui_get_node_(ui, sub) == NULL) return LNV_ERR_UNSUPPORTED;
        if (lnv_uipop_is_open_(ui, sub)) return LNV_OK;
        if (n->parent.id != 0u && lnv_wmenu_state_(ui, n->parent) != NULL) {
            return lnv_wmenu_open_submenu_(ui, n->parent, self->node, true);
        }
        return lnv_menu_open(ui, sub, self->node, LNV_POPUP_END, lnv_vec2(0.0f, 0.0f));
    }
    if (action == LNV_SEM_ACTION_COLLAPSE) {
        if (sub.id == 0u || lnv_ui_get_node_(ui, sub) == NULL) return LNV_ERR_UNSUPPORTED;
        if (lnv_uipop_is_open_(ui, sub)) {
            lnv_menu_close(ui, sub);
        }
        return LNV_OK;
    }
    return LNV_ERR_UNSUPPORTED;
}

/* ==== MenuSeparator Widget Callbacks ========================================================= */

static LnvMeasureResult lnv_wsep_measure_(const LnvWidgetSelf *self, LnvConstraints constraints)
{
    LnvMeasureResult res;
    (void)self;
    res.size.x = fminf(fmaxf(16.0f, constraints.min_width), constraints.max_width);
    res.size.y = fminf(fmaxf(9.0f, constraints.min_height), constraints.max_height);
    res.baseline = 0.0f;
    return res;
}

static void lnv_wsep_draw_(const LnvWidgetSelf *self, LnvCanvas *canvas, LnvRect bounds)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    LnvColor8 col = lnv_w_theme_color_(self->ui, n, "color.border", lnv_color8(203u, 210u, 220u, 255u));
    LnvPaint p = lnv_paint_solid(col);
    float scale = lnv_ui_effective_content_scale_(self->ui, self->node);
    float y = floorf(bounds.y + bounds.h * 0.5f);
    lnv_canvas_fill_rect(canvas, lnv_w_snap_hrule_(bounds.x + 4.0f, y, fmaxf(0.0f, bounds.w - 8.0f), 1.0f, scale), &p);
}

/* ==== Registration =========================================================================== */

static const LnvUiCallbacksShort_ lnv_cb_menu_ = {
    (uint32_t)sizeof(LnvUiCallbacksShort_),
    lnv_wmenu_init_,
    lnv_wmenu_fini_,
    lnv_wmenu_measure_,
    lnv_wmenu_arrange_,
    NULL,
    lnv_wmenu_on_event_,
    NULL,
    NULL,
    NULL
};

static const LnvUiCallbacksSem_ lnv_cb_menu_item_ = {
    (uint32_t)sizeof(LnvUiCallbacksSem_),
    lnv_wmi_init_,
    lnv_wmi_fini_,
    lnv_wmi_measure_,
    NULL,
    lnv_wmi_draw_,
    lnv_wmi_on_event_,
    lnv_wmi_semantics_,
    lnv_wmi_on_prop_changed_,
    NULL,
    NULL,
    lnv_wmi_sem_info_,
    lnv_wmi_sem_action_,
    NULL,
    NULL
};

static const LnvUiCallbacksShort_ lnv_cb_menu_separator_ = {
    (uint32_t)sizeof(LnvUiCallbacksShort_),
    NULL,
    NULL,
    lnv_wsep_measure_,
    NULL,
    lnv_wsep_draw_,
    NULL,
    NULL,
    NULL,
    NULL
};

static bool lnv_wmenu_leave_(const LnvWidgetSelf *self)
{
    lnv_wmenu_fini_(self); /* that frees nothing; it closes the menus that hang on this one */
    return true;
}

static const LnvUiClassHooks_ lnv_hooks_menu_ = {true, lnv_wmenu_child_area_, lnv_wmenu_post_draw_, NULL,
                                                  lnv_wmenu_scroll_range_, lnv_wmenu_scroll_by_, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, lnv_wmenu_leave_};

LnvResult lnv_ui_register_widget_menu(LnvUi *ui)
{
    LnvResult r = lnv_uireg_register_builtin_class_(ui, &lnv_meta_widget_menu_, &lnv_cb_menu_, sizeof(LnvUiMenuState_),
                                             LNV_ALIGNOF(LnvUiMenuState_));
    if (r == LNV_OK) lnv_uireg_set_hooks_(ui, LNV_WIDGET_MENU, &lnv_hooks_menu_);
    return r;
}

LnvResult lnv_ui_register_widget_menu_item(LnvUi *ui)
{
    LnvResult r = lnv_uireg_register_builtin_class_(ui, &lnv_meta_widget_menu_item_, &lnv_cb_menu_item_,
                                                    sizeof(LnvUiMenuItemState_), LNV_ALIGNOF(LnvUiMenuItemState_));
    if (r == LNV_OK) lnv_uireg_set_hooks_(ui, LNV_WIDGET_MENU_ITEM, &lnv_hooks_leave_);
    return r;
}

LnvResult lnv_ui_register_widget_menu_separator(LnvUi *ui)
{
    LnvResult r = lnv_uireg_register_builtin_class_(ui, &lnv_meta_widget_menu_separator_, &lnv_cb_menu_separator_, 0u, 1u);
    if (r == LNV_OK) lnv_uireg_set_hooks_(ui, LNV_WIDGET_MENU_SEPARATOR, &lnv_hooks_leave_);
    return r;
}

/* ==== Public Menu C API (RFC-0014 §5.3) ====================================================== */

static LnvResult lnv_wmenu_open_impl_(LnvUi *ui, LnvNode menu, LnvNode anchor, LnvPopupPlacement placement,
                                      LnvVec2 offset, bool has_point, LnvVec2 point)
{
    LnvUiNode_ *mn;
    LnvPopupDesc pd;
    LnvResult r;

    LNV_VERIFY_ARG(ui != NULL);
    r = lnv_ui_check_mutable_(ui, "lnv_menu_open");
    if (r != LNV_OK) return r;
    mn = lnv_ui_get_node_(ui, menu);
    if (mn == NULL) return LNV_ERR_STALE_HANDLE;
    if (!lnv_wmenu_is_menu_(ui, mn)) {
        return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "lnv_menu_open: node is not a Menu");
    }
    if (mn->parent.id != 0u) {
        return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "lnv_menu_open: Menu must be detached");
    }
    if (lnv_uipop_is_open_(ui, menu)) {
        return lnv_ui_fail_(ui, LNV_ERR_PRECONDITION, "lnv_menu_open: Menu is already open");
    }

    memset(&pd, 0, sizeof(pd));
    pd.size = (uint32_t)sizeof(pd);
    pd.content = menu;
    pd.anchor = anchor;
    pd.placement = placement;
    pd.offset = offset;
    pd.flags = LNV_POPUP_LIGHT_DISMISS;

    r = lnv_uipop_open_custom_(ui, &pd, has_point, point, false);
    if (r != LNV_OK) return r;

    {
        LnvUiMenuState_ *ms = (LnvUiMenuState_ *)lnv_ui_builtin_state_(ui, mn, LNV_WIDGET_MENU);
        if (ms != NULL) {
            ms->parent_menu.id = 0u;
            ms->parent_item.id = 0u;
            ms->open_child_menu.id = 0u;
            ms->open_child_item.id = 0u;
            ms->hover_pending_item.id = 0u;
            ms->mnem_mode = 0u;
            ms->show_mnemonics = ui->last_input_was_keyboard;
            lnv_wmenu_reset_scroll_(ms);
        }
    }
    /* Move focus into the menu (first enabled item, or menu itself) so keyboard nav works immediately. */
    lnv_wmenu_focus_first_item_(ui, menu, false);
    if (!lnv_uiev_is_ancestor_ext_(ui, menu, ui->focused_node)) {
        (void)lnv_node_focus(ui, menu, LNV_FOCUS_PROGRAM);
    }
    return LNV_OK;
}

LnvResult lnv_menu_open(LnvUi *ui, LnvNode menu, LnvNode anchor, LnvPopupPlacement placement, LnvVec2 offset)
{
    return lnv_wmenu_open_impl_(ui, menu, anchor, placement, offset, false, lnv_vec2(0.0f, 0.0f));
}

LnvResult lnv_menu_open_context(LnvUi *ui, LnvNode menu, LnvNode anchor, LnvVec2 viewport_point)
{
    if (!isfinite(viewport_point.x) || !isfinite(viewport_point.y)) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    return lnv_wmenu_open_impl_(ui, menu, anchor, LNV_POPUP_POINTER, lnv_vec2(0.0f, 0.0f), true, viewport_point);
}

void lnv_menu_close(LnvUi *ui, LnvNode menu)
{
    LnvUiMenuState_ *ms;
    if (ui == NULL || menu.id == 0u) return;
    if (lnv_context_check_thread(ui->ctx) != LNV_OK) return;
    if (lnv_ui_is_read_only_(ui)) return;

    ms = lnv_wmenu_state_(ui, menu);
    if (ms != NULL && ms->open_child_menu.id != 0u) {
        LnvNode child_m = ms->open_child_menu;
        ms->open_child_menu.id = 0u;
        ms->open_child_item.id = 0u;
        lnv_menu_close(ui, child_m);
    }
    if (lnv_uipop_is_open_(ui, menu)) {
        lnv_ui_close_popup(ui, menu);
    }
}

const char *lnv_wmenu_item_displayed_shortcut_(const LnvUi *ui, LnvNode item)
{
    const LnvUiNode_ *n = (ui != NULL) ? lnv_ui_get_node_(ui, item) : NULL;
    const LnvUiMenuItemState_ *st;
    st = (const LnvUiMenuItemState_ *)lnv_ui_builtin_state_(ui, n, LNV_WIDGET_MENU_ITEM);
    return st != NULL ? st->shortcut_buf : "";
}

void lnv_wmenu_set_mnemonics_(LnvUi *ui, LnvNode menu, uint8_t mode, bool from_keyboard)
{
    LnvUiMenuState_ *ms = (ui != NULL) ? lnv_wmenu_state_(ui, menu) : NULL;
    bool next_show;
    if (ms == NULL) return;
    ms->mnem_mode = mode;
    next_show = (mode == 1u) || (mode == 0u && from_keyboard);
    if (ms->show_mnemonics != next_show) {
        ms->show_mnemonics = next_show;
        lnv_ui_mark_node_dirty_handle_(ui, menu, LNV_UI_DIRTY_RENDER);
    }
}
