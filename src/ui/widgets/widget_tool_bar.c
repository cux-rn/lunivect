/*
 * Lunivect UI - Workbench ToolBar widget (RFC-0028 §3.1, T5-WB-03).
 * SPDX-License-Identifier: MIT
 */
#include "widget_common.h"
#include "lunivect/ui_workbench.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#define LNV_WTB_PAD_X        6.0f
#define LNV_WTB_PAD_Y        4.0f
#define LNV_WTB_CROSS_MARGIN 2.5f
#define LNV_WTB_GAP          4.0f
#define LNV_WTB_SEP_EXTENT   9.0f
#define LNV_WTB_OVERFLOW_EXT 26.0f
#define LNV_WTB_MIN_BTN_EXT  24.0f
#define LNV_WTB_LABEL_GAP    5.0f

typedef struct LnvWtbItem_ {
    LnvToolBarItemKind kind;
    char *command_name;
    size_t command_name_len;
    char *tooltip;
    size_t tooltip_len;
    LnvNode custom_node;
    bool hide_in_overflow;
    /* Layout cache (recomputed in measure/arrange). */
    LnvRect rect;
    bool overflowed;
    LnvUiTextCache_ label_tc;
    uint32_t last_label_hash;
    float nat_main;
    float nat_cross;
} LnvWtbItem_;

typedef struct LnvWtbResolved_ {
    LnvCommand cmd;
    const char *label;
    const char *icon_name;
    char tooltip_buf[384];
    bool enabled;
    bool checkable;
    bool checked;
} LnvWtbResolved_;

typedef struct LnvUiToolBarState_ {
    LnvWtbItem_ *items;
    uint32_t count;
    LnvCommandListenerId cmd_listener;
    LnvNode previous_focus;
    bool has_previous_focus;
    int32_t hovered_idx;     /* -1 none; -2 overflow button; >=0 item index */
    int32_t pressed_idx;
    int32_t focused_idx;     /* roving tabindex cursor; -2 overflow button; >=0 item index */
    bool has_overflow;
    LnvRect overflow_rect;
    bool is_vertical;
    LnvNode overflow_menu;   /* lazily created detached Menu while/after opened */
    uint32_t overflow_menu_gen;
    LnvUiTextCache_ overflow_tc;
} LnvUiToolBarState_;

/* ==== Helpers ================================================================================ */

static bool lnv_wtlb_is_toolbar_(const LnvUi *ui, const LnvUiNode_ *n)
{
    return n != NULL && n->widget_id == LNV_WIDGET_TOOL_BAR && ui != NULL;
}

static uint32_t lnv_wtlb_enum_prop_(const LnvUi *ui, const LnvUiNode_ *n, LnvPropId pid, uint32_t def_v)
{
    const LnvUiPropEntry_ *pe = lnv_uireg_prop_by_id_(ui, pid);
    LnvValue v;
    if (pe == NULL || !lnv_uiprop_is_applicable_(ui, n, pe)) return def_v;
    (void)lnv_uiprop_eval_(ui, n, pe, &v);
    if (v.type == LNV_VALUE_ENUM) return v.u.bits;
    if (v.type == LNV_VALUE_INT32 && v.u.i >= 0) return (uint32_t)v.u.i;
    return def_v;
}

static float lnv_wtlb_float_prop_(const LnvUi *ui, const LnvUiNode_ *n, LnvPropId pid, float def_v)
{
    const LnvUiPropEntry_ *pe = lnv_uireg_prop_by_id_(ui, pid);
    LnvValue v;
    if (pe == NULL || !lnv_uiprop_is_applicable_(ui, n, pe)) return def_v;
    (void)lnv_uiprop_eval_(ui, n, pe, &v);
    if (v.type == LNV_VALUE_FLOAT && isfinite(v.u.f)) return v.u.f;
    return def_v;
}

static bool lnv_wtlb_bool_prop_(const LnvUi *ui, const LnvUiNode_ *n, LnvPropId pid, bool def_v)
{
    const LnvUiPropEntry_ *pe = lnv_uireg_prop_by_id_(ui, pid);
    LnvValue v;
    if (pe == NULL || !lnv_uiprop_is_applicable_(ui, n, pe)) return def_v;
    (void)lnv_uiprop_eval_(ui, n, pe, &v);
    return (v.type == LNV_VALUE_BOOL) ? v.u.b : def_v;
}

static float lnv_wtlb_icon_size_(const LnvUi *ui, const LnvUiNode_ *n)
{
    float s = lnv_wtlb_float_prop_(ui, n, LNV_PROP_ICON_SIZE, 16.0f);
    if (s < 12.0f) s = 12.0f;
    if (s > 48.0f) s = 48.0f;
    return s;
}

/* RFC-0028 §3.1: when ToolBar holds focus, resolve commands against `previous_focus`;
 * otherwise resolve against current `ui->focused_node` (falling back to global `{0}`). */
static LnvNode lnv_wtlb_scope_node_(const LnvUi *ui, const LnvUiToolBarState_ *st, LnvNode tb_node)
{
    if (ui->focused_node.id == tb_node.id) {
        if (st->has_previous_focus && st->previous_focus.id != 0u &&
            st->previous_focus.id != tb_node.id &&
            lnv_ui_get_node_(ui, st->previous_focus) != NULL) {
            return st->previous_focus;
        }
        {
            LnvNode z;
            z.id = 0u;
            return z;
        }
    }
    return ui->focused_node;
}

static void lnv_wtlb_resolve_item_(const LnvUi *ui, const LnvUiToolBarState_ *st, LnvNode tb_node,
                                  const LnvWtbItem_ *it, LnvWtbResolved_ *out)
{
    LnvNode scope;
    LnvCommand cmd;
    LnvCommandInfo ci;
    memset(out, 0, sizeof(*out));
    out->label = "";
    if (it->kind != LNV_TOOLBAR_ITEM_COMMAND || it->command_name == NULL) return;
    scope = lnv_wtlb_scope_node_(ui, st, tb_node);
    cmd.id = 0u;
    (void)lnv_ui_find_command(ui, it->command_name, scope, &cmd);
    if (cmd.id == 0u) {
        out->label = (it->tooltip != NULL) ? it->tooltip : it->command_name;
        out->enabled = false;
        (void)snprintf(out->tooltip_buf, sizeof(out->tooltip_buf), "%s", out->label);
        return;
    }
    ci = lnv_command_info_default();
    if (lnv_ui_command_get_info(ui, cmd, &ci) != LNV_OK) {
        out->label = it->command_name;
        out->enabled = false;
        return;
    }
    out->cmd = cmd;
    out->label = (ci.label != NULL && ci.label[0] != '\0') ? ci.label : it->command_name;
    out->icon_name = ci.icon_name;
    out->enabled = ci.enabled;
    out->checkable = ci.checkable;
    out->checked = ci.checkable && ci.checked;
    if (it->tooltip != NULL && it->tooltip[0] != '\0') {
        (void)snprintf(out->tooltip_buf, sizeof(out->tooltip_buf), "%s", it->tooltip);
    } else {
        LnvKeyChord eff[1];
        uint32_t cnt = 0u;
        LnvKeybindingOrigin orig = LNV_KEYBINDING_DEFAULT;
        char sc_buf[64];
        size_t sc_len = 0u;
        memset(eff, 0, sizeof(eff));
        sc_buf[0] = '\0';
        if (ci.name != NULL &&
            lnv_ui_keymap_get_effective(ui, ci.name, ci.scope, eff, 1u, &cnt, &orig) == LNV_OK &&
            cnt > 0u && eff[0].first.key != LNV_KEY_UNKNOWN) {
            (void)lnv_ui_keymap_format_chord(ui, eff[0], sc_buf, sizeof(sc_buf), &sc_len);
        }
        if (sc_len > 0u) {
            (void)snprintf(out->tooltip_buf, sizeof(out->tooltip_buf), "%s (%s)", out->label, sc_buf);
        } else {
            (void)snprintf(out->tooltip_buf, sizeof(out->tooltip_buf), "%s", out->label);
        }
    }
}

static bool lnv_wtlb_item_is_navigable_(const LnvUi *ui, const LnvUiToolBarState_ *st, LnvNode tb_node, uint32_t idx)
{
    const LnvWtbItem_ *it;
    LnvWtbResolved_ rs;
    if (idx >= st->count) return false;
    it = &st->items[idx];
    if (it->overflowed || it->kind != LNV_TOOLBAR_ITEM_COMMAND) return false;
    lnv_wtlb_resolve_item_(ui, st, tb_node, it, &rs);
    return rs.enabled && rs.cmd.id != 0u;
}

static int32_t lnv_wtlb_first_navigable_(const LnvUi *ui, const LnvUiToolBarState_ *st, LnvNode tb_node, bool from_end)
{
    uint32_t k;
    if (from_end && st->has_overflow) return -2;
    for (k = 0u; k < st->count; ++k) {
        uint32_t idx = from_end ? (st->count - 1u - k) : k;
        if (lnv_wtlb_item_is_navigable_(ui, st, tb_node, idx)) return (int32_t)idx;
    }
    if (st->has_overflow) return -2;
    return -1;
}

static int32_t lnv_wtlb_step_focus_(const LnvUi *ui, const LnvUiToolBarState_ *st, LnvNode tb_node, int32_t cur, int dir)
{
    int32_t slots[LNV_TOOLBAR_MAX_ITEMS + 1u];
    uint32_t sc = 0u, i;
    int32_t pos = -1;
    for (i = 0u; i < st->count; ++i) {
        if (lnv_wtlb_item_is_navigable_(ui, st, tb_node, i)) {
            if ((int32_t)i == cur) pos = (int32_t)sc;
            slots[sc++] = (int32_t)i;
        }
    }
    if (st->has_overflow) {
        if (cur == -2) pos = (int32_t)sc;
        slots[sc++] = -2;
    }
    if (sc == 0u) return -1;
    if (pos < 0) return (dir > 0) ? slots[0] : slots[sc - 1u];
    if (dir > 0) return slots[(uint32_t)((pos + 1) % (int32_t)sc)];
    return slots[(uint32_t)((pos + (int32_t)sc - 1) % (int32_t)sc)];
}

static void lnv_wtlb_free_items_(LnvUi *ui, LnvWtbItem_ *items, uint32_t count, bool destroy_custom)
{
    uint32_t i;
    if (items == NULL) return;
    for (i = 0u; i < count; ++i) {
        lnv_w_text_cache_fini_(ui, &items[i].label_tc);
        lnv_uival_strfree_(ui->alloc, items[i].command_name);
        lnv_uival_strfree_(ui->alloc, items[i].tooltip);
        if (destroy_custom && items[i].custom_node.id != 0u &&
            lnv_ui_get_node_(ui, items[i].custom_node) != NULL) {
            lnv_node_destroy(ui, items[i].custom_node);
        }
    }
    lnv_free(ui->alloc, items, (size_t)count * sizeof(LnvWtbItem_), LNV_ALIGNOF(LnvWtbItem_));
}

typedef struct LnvWtbListenerCtx_ {
    LnvNode tb_node;
} LnvWtbListenerCtx_;

static void lnv_wtlb_on_cmd_change_(LnvUi *ui, LnvCommand cmd, LnvCommandChangeFlags changed, void *user)
{
    LnvNode tb_node;
    LnvUiNode_ *n;
    LNV_UNUSED(cmd);
    LNV_UNUSED(changed);
    tb_node.id = (uint64_t)(uintptr_t)user;
    n = lnv_ui_get_node_(ui, tb_node);
    if (n == NULL || n->widget_id != LNV_WIDGET_TOOL_BAR) return;
    lnv_ui_mark_node_dirty_handle_(ui, tb_node,
                                   LNV_UI_DIRTY_MEASURE | LNV_UI_DIRTY_ARRANGE |
                                   LNV_UI_DIRTY_RENDER | LNV_UI_DIRTY_SEMANTICS);
}

static void lnv_wtlb_close_overflow_menu_(LnvUi *ui, LnvUiToolBarState_ *st)
{
    if (st->overflow_menu.id != 0u) {
        if (lnv_uipop_is_open_(ui, st->overflow_menu)) {
            lnv_menu_close(ui, st->overflow_menu);
        }
        if (lnv_ui_get_node_(ui, st->overflow_menu) != NULL) {
            lnv_node_destroy(ui, st->overflow_menu);
        }
        st->overflow_menu.id = 0u;
    }
}

static LnvResult lnv_wtlb_open_overflow_menu_(LnvUi *ui, LnvNode tb_node, LnvUiToolBarState_ *st)
{
    LnvNode menu = {0u};
    uint32_t i, added = 0u;
    bool pending_sep = false;
    LnvResult r;
    LnvUiNode_ *n = lnv_ui_get_node_(ui, tb_node);
    if (n == NULL) return LNV_ERR_STALE_HANDLE;

    if (st->overflow_menu.id != 0u && lnv_uipop_is_open_(ui, st->overflow_menu)) {
        lnv_wtlb_close_overflow_menu_(ui, st);
        return LNV_OK;
    }
    lnv_wtlb_close_overflow_menu_(ui, st);

    r = lnv_node_create(ui, LNV_WIDGET_MENU, &menu);
    if (r != LNV_OK) return r;

    for (i = 0u; i < st->count; ++i) {
        const LnvWtbItem_ *it = &st->items[i];
        if (!it->overflowed) continue;
        if (it->kind == LNV_TOOLBAR_ITEM_SEPARATOR) {
            if (added > 0u) pending_sep = true;
            continue;
        }
        if (it->kind == LNV_TOOLBAR_ITEM_COMMAND) {
            LnvWtbResolved_ rs;
            LnvNode mi = {0u};
            if (pending_sep) {
                LnvNode sep = {0u};
                if (lnv_node_create(ui, LNV_WIDGET_MENU_SEPARATOR, &sep) == LNV_OK) {
                    (void)lnv_node_append(ui, menu, sep);
                }
                pending_sep = false;
            }
            lnv_wtlb_resolve_item_(ui, st, tb_node, it, &rs);
            r = lnv_node_create(ui, LNV_WIDGET_MENU_ITEM, &mi);
            if (r != LNV_OK) {
                lnv_node_destroy(ui, menu);
                return r;
            }
            if (rs.cmd.id != 0u) {
                LnvValue cv;
                memset(&cv, 0, sizeof(cv));
                cv.type = LNV_VALUE_COMMAND;
                cv.u.command = rs.cmd;
                (void)lnv_node_set(ui, mi, LNV_PROP_COMMAND, &cv);
            }
            (void)lnv_node_set_string(ui, mi, LNV_PROP_TEXT, rs.label != NULL ? rs.label : "");
            if (rs.icon_name != NULL && rs.icon_name[0] != '\0') {
                (void)lnv_node_set_string(ui, mi, LNV_PROP_ICON_NAME, rs.icon_name);
            }
            (void)lnv_node_set_bool(ui, mi, LNV_PROP_CHECKABLE, rs.checkable);
            (void)lnv_node_set_bool(ui, mi, LNV_PROP_CHECKED, rs.checked);
            (void)lnv_node_set_bool(ui, mi, LNV_PROP_ENABLED, rs.enabled);
            (void)lnv_node_append(ui, menu, mi);
            added++;
        }
    }
    if (added == 0u) {
        lnv_node_destroy(ui, menu);
        return LNV_OK;
    }
    st->overflow_menu = menu;
    st->overflow_menu_gen++;
    {
        LnvRect wb = lnv_node_window_bounds(ui, tb_node);
        LnvVec2 anchor_off = lnv_vec2(st->overflow_rect.x,
                                      st->overflow_rect.y + st->overflow_rect.h);
        LNV_UNUSED(wb);
        r = lnv_menu_open(ui, menu, tb_node, LNV_POPUP_BELOW, anchor_off);
        if (r != LNV_OK) {
            lnv_wtlb_close_overflow_menu_(ui, st);
        }
    }
    return r;
}

/* ==== Widget Callbacks ======================================================================= */

static LnvResult lnv_wtlb_init_(const LnvWidgetSelf *self)
{
    LnvUiToolBarState_ *st = (LnvUiToolBarState_ *)self->state;
    memset(st, 0, sizeof(*st));
    st->hovered_idx = -1;
    st->pressed_idx = -1;
    st->focused_idx = -1;
    (void)lnv_ui_command_add_listener(self->ui, lnv_wtlb_on_cmd_change_,
                                      (void *)(uintptr_t)self->node.id, &st->cmd_listener);
    return LNV_OK;
}

static void lnv_wtlb_fini_(const LnvWidgetSelf *self)
{
    LnvUiToolBarState_ *st = (LnvUiToolBarState_ *)self->state;
    if (st == NULL) return;
    if (st->cmd_listener != 0u) {
        lnv_ui_command_remove_listener(self->ui, st->cmd_listener);
        st->cmd_listener = 0u;
    }
    lnv_wtlb_close_overflow_menu_(self->ui, st);
    lnv_w_text_cache_fini_(self->ui, &st->overflow_tc);
    lnv_wtlb_free_items_(self->ui, st->items, st->count, false); /* tree destroys attached children */
    st->items = NULL;
    st->count = 0u;
}

static void lnv_wtlb_compute_item_natural_(LnvUi *ui, const LnvUiNode_ *n, LnvUiToolBarState_ *st,
                                          uint32_t idx, uint32_t mode, float icon_sz, bool vert)
{
    LnvWtbItem_ *it = &st->items[idx];
    LnvWtbResolved_ rs;
    float pad_x = LNV_WTB_PAD_X;
    float pad_y = LNV_WTB_PAD_Y;
    float w = 0.0f, h = 0.0f;

    it->nat_main = 0.0f;
    it->nat_cross = 0.0f;
    if (it->kind == LNV_TOOLBAR_ITEM_SEPARATOR) {
        it->nat_main = LNV_WTB_SEP_EXTENT;
        it->nat_cross = icon_sz + pad_y * 2.0f;
        return;
    }
    if (it->kind == LNV_TOOLBAR_ITEM_SPACER) {
        it->nat_main = 0.0f;
        it->nat_cross = 0.0f;
        return;
    }
    if (it->kind == LNV_TOOLBAR_ITEM_CUSTOM) {
        LnvUiNode_ *cn = lnv_ui_get_node_(ui, it->custom_node);
        if (cn != NULL) {
            LnvConstraints cc;
            LnvMeasureResult cm;
            cc.min_width = 0.0f;
            cc.min_height = 0.0f;
            cc.max_width = INFINITY;
            cc.max_height = INFINITY;
            cm = lnv_uilay_measure_node_ext_(ui, cn, cc);
            w = cm.size.x;
            h = cm.size.y;
        }
        it->nat_main = vert ? h : w;
        it->nat_cross = vert ? w : h;
        return;
    }

    lnv_wtlb_resolve_item_(ui, st, n->self_handle, it, &rs);
    if (rs.icon_name != NULL && rs.icon_name[0] != '\0') {
        lnv_ui_icon_mark_needed_(ui, rs.icon_name);
    }

    if (mode == LNV_TOOLBAR_DISPLAY_ICON_ONLY) {
        w = icon_sz + pad_x * 2.0f;
        h = icon_sz + pad_y * 2.0f;
    } else {
        LnvUiTextParams_ tp;
        LnvMeasureResult tm;
        memset(&tp, 0, sizeof(tp));
        tp.text = rs.label != NULL ? rs.label : "";
        tp.text_len = strlen(tp.text);
        tp.max_width = INFINITY;
        tp.max_lines = 1u;
        tm = lnv_w_text_cache_measure_(ui, n, &it->label_tc, &tp);
        if (mode == LNV_TOOLBAR_DISPLAY_TEXT_ONLY) {
            w = tm.size.x + pad_x * 2.0f;
            h = fmaxf(tm.size.y, icon_sz) + pad_y * 2.0f;
        } else if (mode == LNV_TOOLBAR_DISPLAY_ICON_TEXT_BESIDE) {
            w = icon_sz + LNV_WTB_LABEL_GAP + tm.size.x + pad_x * 2.0f;
            h = fmaxf(icon_sz, tm.size.y) + pad_y * 2.0f;
        } else { /* ICON_TEXT_BELOW */
            w = fmaxf(icon_sz, tm.size.x) + pad_x * 2.0f;
            h = icon_sz + 3.0f + tm.size.y + pad_y * 2.0f;
        }
    }
    if (w < LNV_WTB_MIN_BTN_EXT) w = LNV_WTB_MIN_BTN_EXT;
    if (h < LNV_WTB_MIN_BTN_EXT) h = LNV_WTB_MIN_BTN_EXT;
    it->nat_main = vert ? h : w;
    it->nat_cross = vert ? w : h;
}

static LnvMeasureResult lnv_wtlb_measure_(const LnvWidgetSelf *self, LnvConstraints constraints)
{
    LnvUi *ui = self->ui;
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, self->node);
    LnvUiToolBarState_ *st = (LnvUiToolBarState_ *)self->state;
    LnvMeasureResult res;
    uint32_t i, mode, orient;
    float icon_sz, sum_main = 0.0f, max_cross = 0.0f;
    float pad_main, pad_cross;
    bool vert;

    res.size = lnv_vec2(0.0f, 0.0f);
    res.baseline = 0.0f;
    if (n == NULL || st == NULL) return res;

    orient = lnv_wtlb_enum_prop_(ui, n, LNV_PROP_ORIENTATION, 0u);
    vert = (orient == 1u);
    mode = lnv_wtlb_enum_prop_(ui, n, LNV_PROP_DISPLAY_MODE, 0u);
    icon_sz = lnv_wtlb_icon_size_(ui, n);
    st->is_vertical = vert;

    pad_main = vert ? (n->layout_cache.inset.top + n->layout_cache.inset.bottom)
                    : (n->layout_cache.inset.left + n->layout_cache.inset.right);
    pad_cross = vert ? (n->layout_cache.inset.left + n->layout_cache.inset.right)
                     : (n->layout_cache.inset.top + n->layout_cache.inset.bottom);

    max_cross = icon_sz + LNV_WTB_PAD_Y * 2.0f + LNV_WTB_CROSS_MARGIN * 2.0f;
    for (i = 0u; i < st->count; ++i) {
        lnv_wtlb_compute_item_natural_(ui, n, st, i, mode, icon_sz, vert);
        if (i > 0u) sum_main += LNV_WTB_GAP;
        sum_main += st->items[i].nat_main;
        if (st->items[i].nat_cross + LNV_WTB_CROSS_MARGIN * 2.0f > max_cross) {
            max_cross = st->items[i].nat_cross + LNV_WTB_CROSS_MARGIN * 2.0f;
        }
    }
    sum_main += pad_main;
    max_cross += pad_cross;

    if (vert) {
        res.size.x = fminf(fmaxf(max_cross, constraints.min_width), constraints.max_width);
        res.size.y = fminf(fmaxf(sum_main, constraints.min_height), constraints.max_height);
    } else {
        res.size.x = fminf(fmaxf(sum_main, constraints.min_width), constraints.max_width);
        res.size.y = fminf(fmaxf(max_cross, constraints.min_height), constraints.max_height);
    }
    res.baseline = res.size.y * 0.7f;
    return res;
}

static void lnv_wtlb_arrange_(const LnvWidgetSelf *self, LnvRect content_rect)
{
    LnvUi *ui = self->ui;
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, self->node);
    LnvUiToolBarState_ *st = (LnvUiToolBarState_ *)self->state;
    uint32_t i, mode, orient, spacer_count = 0u;
    float icon_sz, avail_main, avail_cross, total_fixed = 0.0f, used = 0.0f, extra_per_spacer = 0.0f;
    bool vert, is_rtl, overflow_enabled;
    float cursor;

    if (n == NULL || st == NULL) return;
    orient = lnv_wtlb_enum_prop_(ui, n, LNV_PROP_ORIENTATION, 0u);
    vert = (orient == 1u);
    mode = lnv_wtlb_enum_prop_(ui, n, LNV_PROP_DISPLAY_MODE, 0u);
    icon_sz = lnv_wtlb_icon_size_(ui, n);
    overflow_enabled = lnv_wtlb_bool_prop_(ui, n, LNV_PROP_OVERFLOW_ENABLED, true);
    is_rtl = (!vert && n->layout_cache.direction == 2u);
    st->is_vertical = vert;
    st->has_overflow = false;
    memset(&st->overflow_rect, 0, sizeof(st->overflow_rect));

    avail_main = vert ? content_rect.h : content_rect.w;
    avail_cross = vert ? content_rect.w : content_rect.h;
    if (avail_main < 0.0f) avail_main = 0.0f;
    if (avail_cross < 0.0f) avail_cross = 0.0f;

    for (i = 0u; i < st->count; ++i) {
        lnv_wtlb_compute_item_natural_(ui, n, st, i, mode, icon_sz, vert);
        st->items[i].overflowed = false;
        memset(&st->items[i].rect, 0, sizeof(st->items[i].rect));
        if (i > 0u) total_fixed += LNV_WTB_GAP;
        total_fixed += st->items[i].nat_main;
        if (st->items[i].kind == LNV_TOOLBAR_ITEM_SPACER) spacer_count++;
    }

    if (overflow_enabled && total_fixed > avail_main + 0.5f && st->count > 0u) {
        float limit = fmaxf(0.0f, avail_main - LNV_WTB_OVERFLOW_EXT - LNV_WTB_GAP);
        st->has_overflow = true;
        spacer_count = 0u;
        used = 0.0f;
        for (i = 0u; i < st->count; ++i) {
            float step = st->items[i].nat_main + (used > 0.0f ? LNV_WTB_GAP : 0.0f);
            if (st->items[i].kind == LNV_TOOLBAR_ITEM_SPACER) {
                st->items[i].overflowed = true;
                continue;
            }
            if (used + step > limit + 0.5f) {
                for (; i < st->count; ++i) {
                    st->items[i].overflowed = true;
                }
                break;
            }
            used += step;
        }
        if (vert) {
            st->overflow_rect = lnv_rect(content_rect.x, content_rect.y + avail_main - LNV_WTB_OVERFLOW_EXT,
                                         avail_cross, LNV_WTB_OVERFLOW_EXT);
        } else if (is_rtl) {
            st->overflow_rect = lnv_rect(content_rect.x, content_rect.y,
                                         LNV_WTB_OVERFLOW_EXT, avail_cross);
        } else {
            st->overflow_rect = lnv_rect(content_rect.x + avail_main - LNV_WTB_OVERFLOW_EXT, content_rect.y,
                                         LNV_WTB_OVERFLOW_EXT, avail_cross);
        }
        /* Hide any trailing separator immediately adjacent to the overflow button. */
        {
            int32_t j = (int32_t)st->count - 1;
            while (j >= 0 && st->items[j].overflowed) --j;
            while (j >= 0 && st->items[j].kind == LNV_TOOLBAR_ITEM_SEPARATOR) {
                st->items[j].overflowed = true;
                --j;
            }
        }
    } else if (spacer_count > 0u && avail_main > total_fixed) {
        extra_per_spacer = (avail_main - total_fixed) / (float)spacer_count;
    }

    cursor = is_rtl ? (content_rect.x + content_rect.w) : (vert ? content_rect.y : content_rect.x);
    for (i = 0u; i < st->count; ++i) {
        LnvWtbItem_ *it = &st->items[i];
        float ext = it->nat_main + (it->kind == LNV_TOOLBAR_ITEM_SPACER ? extra_per_spacer : 0.0f);
        if (it->overflowed) {
            if (it->kind == LNV_TOOLBAR_ITEM_CUSTOM && it->custom_node.id != 0u) {
                LnvUiNode_ *cn = lnv_ui_get_node_(ui, it->custom_node);
                if (cn != NULL && (cn->flags & LNV_UI_NODE_FLAG_HIDDEN_BY_PARENT) == 0u) {
                    cn->flags |= (uint16_t)LNV_UI_NODE_FLAG_HIDDEN_BY_PARENT;
                    lnv_ui_mark_node_dirty_handle_(ui, it->custom_node,
                                                   LNV_UI_DIRTY_RENDER | LNV_UI_DIRTY_SEMANTICS);
                }
            }
            continue;
        }
        if (vert) {
            it->rect = lnv_rect(content_rect.x, cursor, avail_cross, ext);
            cursor += ext + LNV_WTB_GAP;
        } else if (is_rtl) {
            cursor -= ext;
            it->rect = lnv_rect(cursor, content_rect.y, ext, avail_cross);
            cursor -= LNV_WTB_GAP;
        } else {
            it->rect = lnv_rect(cursor, content_rect.y, ext, avail_cross);
            cursor += ext + LNV_WTB_GAP;
        }
        if (it->kind == LNV_TOOLBAR_ITEM_CUSTOM && it->custom_node.id != 0u) {
            LnvUiNode_ *cn = lnv_ui_get_node_(ui, it->custom_node);
            if (cn != NULL) {
                if ((cn->flags & LNV_UI_NODE_FLAG_HIDDEN_BY_PARENT) != 0u) {
                    cn->flags &= (uint16_t)(0xFFFFu ^ LNV_UI_NODE_FLAG_HIDDEN_BY_PARENT);
                    lnv_ui_mark_node_dirty_handle_(ui, it->custom_node,
                                                   LNV_UI_DIRTY_MEASURE | LNV_UI_DIRTY_ARRANGE |
                                                   LNV_UI_DIRTY_RENDER | LNV_UI_DIRTY_SEMANTICS);
                }
                lnv_uilay_arrange_node_ext_(ui, cn, it->rect, lnv_vec2(0.0f, 0.0f));
            }
        }
    }
}

static void lnv_wtlb_draw_(const LnvWidgetSelf *self, LnvCanvas *canvas, LnvRect bounds)
{
    LnvUi *ui = self->ui;
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, self->node);
    LnvUiToolBarState_ *st = (LnvUiToolBarState_ *)self->state;
    uint32_t i, mode;
    float icon_sz, scale;
    bool vert, focus_vis;
    LnvColor8 bg, border, fg, fg_dis, hover_bg, press_bg, accent, accent_bg;
    LnvPaint p_bg, p_border, p_hover, p_press, p_accent_bg, p_accent;
    LnvCornerRadii rad;

    if (n == NULL || st == NULL) return;
    mode = lnv_wtlb_enum_prop_(ui, n, LNV_PROP_DISPLAY_MODE, 0u);
    icon_sz = lnv_wtlb_icon_size_(ui, n);
    vert = st->is_vertical;
    scale = lnv_ui_effective_content_scale_(ui, self->node);
    focus_vis = (n->states & LNV_STATE_FOCUS_VISIBLE) != 0u;

    bg = lnv_w_theme_color_(ui, n, "color.surface", lnv_color8(245u, 246u, 248u, 255u));
    border = lnv_w_theme_color_(ui, n, "color.border", lnv_color8(208u, 213u, 221u, 255u));
    fg = lnv_w_effective_fg_(ui, n);
    fg_dis = lnv_w_theme_color_(ui, n, "color.textDisabled", lnv_color8(154u, 164u, 178u, 255u));
    hover_bg = lnv_w_theme_color_(ui, n, "color.surfaceHover", lnv_color8(229u, 233u, 240u, 255u));
    press_bg = lnv_w_theme_color_(ui, n, "color.surfacePressed", lnv_color8(212u, 219u, 230u, 255u));
    accent = lnv_w_theme_color_(ui, n, "color.accent", lnv_color8(37u, 99u, 235u, 255u));
    accent_bg = lnv_w_color_with_alpha_(accent, 0.18f);
    rad = lnv_corner_radii(4.0f);

    p_bg = lnv_paint_solid(bg);
    p_border = lnv_paint_solid(border);
    p_hover = lnv_paint_solid(hover_bg);
    p_press = lnv_paint_solid(press_bg);
    p_accent_bg = lnv_paint_solid(accent_bg);
    p_accent = lnv_paint_solid(accent);

    lnv_canvas_fill_rect(canvas, bounds, &p_bg);
    if (vert) {
        lnv_canvas_fill_rect(canvas, lnv_w_snap_vrule_(bounds.x + bounds.w - 1.0f, bounds.y, 1.0f, bounds.h, scale), &p_border);
    } else {
        lnv_canvas_fill_rect(canvas, lnv_w_snap_hrule_(bounds.x, bounds.y + bounds.h - 1.0f, bounds.w, 1.0f, scale), &p_border);
    }

    for (i = 0u; i < st->count; ++i) {
        LnvWtbItem_ *it = &st->items[i];
        LnvRect r = it->rect;
        if (it->overflowed || r.w <= 0.5f || r.h <= 0.5f) continue;

        if (it->kind == LNV_TOOLBAR_ITEM_SEPARATOR) {
            if (vert) {
                lnv_canvas_fill_rect(canvas, lnv_w_snap_hrule_(r.x + 4.0f, r.y + r.h * 0.5f, fmaxf(0.0f, r.w - 8.0f), 1.0f, scale), &p_border);
            } else {
                lnv_canvas_fill_rect(canvas, lnv_w_snap_vrule_(r.x + r.w * 0.5f, r.y + 4.0f, 1.0f, fmaxf(0.0f, r.h - 8.0f), scale), &p_border);
            }
            continue;
        }
        if (it->kind != LNV_TOOLBAR_ITEM_COMMAND) continue;

        {
            LnvWtbResolved_ rs;
            LnvColor8 c_fg;
            float cm = vert ? fminf(LNV_WTB_CROSS_MARGIN, fmaxf(0.0f, (r.w - 4.0f) * 0.5f))
                            : fminf(LNV_WTB_CROSS_MARGIN, fmaxf(0.0f, (r.h - 4.0f) * 0.5f));
            LnvRect btn_r = vert ? lnv_rect(r.x + cm, r.y, fmaxf(0.0f, r.w - cm * 2.0f), r.h)
                                 : lnv_rect(r.x, r.y + cm, r.w, fmaxf(0.0f, r.h - cm * 2.0f));
            bool is_hov = ((int32_t)i == st->hovered_idx);
            bool is_prs = ((int32_t)i == st->pressed_idx);
            bool is_foc = (focus_vis && (int32_t)i == st->focused_idx);

            lnv_wtlb_resolve_item_(ui, st, self->node, it, &rs);
            c_fg = rs.enabled ? fg : fg_dis;

            if (rs.checked) {
                LnvStroke bs;
                lnv_canvas_fill_rounded_rect(canvas, btn_r, rad, &p_accent_bg);
                memset(&bs, 0, sizeof(bs));
                bs.width = 1.0f;
                bs.align = LNV_STROKE_INSIDE;
                lnv_canvas_stroke_rounded_rect(canvas, btn_r, rad, &bs, &p_accent);
            } else if (rs.enabled && is_prs) {
                lnv_canvas_fill_rounded_rect(canvas, btn_r, rad, &p_press);
            } else if (rs.enabled && is_hov) {
                lnv_canvas_fill_rounded_rect(canvas, btn_r, rad, &p_hover);
            }

            if (mode == LNV_TOOLBAR_DISPLAY_ICON_ONLY) {
                LnvRect ib = lnv_rect(r.x + (r.w - icon_sz) * 0.5f, r.y + (r.h - icon_sz) * 0.5f, icon_sz, icon_sz);
                const char *iname = (rs.icon_name != NULL && rs.icon_name[0] != '\0') ? rs.icon_name : "settings";
                lnv_ui_icon_draw_(ui, canvas, iname, ib, rs.checked ? accent : c_fg);
            } else if (mode == LNV_TOOLBAR_DISPLAY_TEXT_ONLY) {
                LnvUiTextParams_ tp;
                memset(&tp, 0, sizeof(tp));
                tp.text = rs.label != NULL ? rs.label : "";
                tp.text_len = strlen(tp.text);
                tp.max_width = fmaxf(4.0f, r.w - 4.0f);
                tp.max_lines = 1u;
                (void)lnv_w_text_cache_measure_(ui, n, &it->label_tc, &tp);
                if (it->label_tc.valid) {
                    lnv_w_text_cache_draw_(ui, canvas, &it->label_tc,
                                           lnv_vec2(r.x + (r.w - it->label_tc.measured_w) * 0.5f,
                                                    r.y + (r.h - it->label_tc.measured_h) * 0.5f),
                                           r, true, c_fg);
                }
            } else if (mode == LNV_TOOLBAR_DISPLAY_ICON_TEXT_BESIDE) {
                bool is_rtl = (n->layout_cache.direction == 2u);
                const char *iname = (rs.icon_name != NULL && rs.icon_name[0] != '\0') ? rs.icon_name : "settings";
                float ix = is_rtl ? (r.x + r.w - LNV_WTB_PAD_X - icon_sz) : (r.x + LNV_WTB_PAD_X);
                float iy = r.y + (r.h - icon_sz) * 0.5f;
                LnvUiTextParams_ tp;
                lnv_ui_icon_draw_(ui, canvas, iname, lnv_rect(ix, iy, icon_sz, icon_sz), rs.checked ? accent : c_fg);
                memset(&tp, 0, sizeof(tp));
                tp.text = rs.label != NULL ? rs.label : "";
                tp.text_len = strlen(tp.text);
                tp.max_width = fmaxf(4.0f, r.w - LNV_WTB_PAD_X * 2.0f - icon_sz - LNV_WTB_LABEL_GAP);
                tp.max_lines = 1u;
                (void)lnv_w_text_cache_measure_(ui, n, &it->label_tc, &tp);
                if (it->label_tc.valid) {
                    float tx = is_rtl ? (ix - LNV_WTB_LABEL_GAP - it->label_tc.measured_w)
                                      : (ix + icon_sz + LNV_WTB_LABEL_GAP);
                    lnv_w_text_cache_draw_(ui, canvas, &it->label_tc,
                                           lnv_vec2(tx, r.y + (r.h - it->label_tc.measured_h) * 0.5f),
                                           r, true, c_fg);
                }
            } else { /* ICON_TEXT_BELOW */
                const char *iname = (rs.icon_name != NULL && rs.icon_name[0] != '\0') ? rs.icon_name : "settings";
                LnvUiTextParams_ tp;
                float iy = r.y + LNV_WTB_PAD_Y;
                lnv_ui_icon_draw_(ui, canvas, iname, lnv_rect(r.x + (r.w - icon_sz) * 0.5f, iy, icon_sz, icon_sz),
                                  rs.checked ? accent : c_fg);
                memset(&tp, 0, sizeof(tp));
                tp.text = rs.label != NULL ? rs.label : "";
                tp.text_len = strlen(tp.text);
                tp.max_width = fmaxf(4.0f, r.w - 4.0f);
                tp.max_lines = 1u;
                (void)lnv_w_text_cache_measure_(ui, n, &it->label_tc, &tp);
                if (it->label_tc.valid) {
                    lnv_w_text_cache_draw_(ui, canvas, &it->label_tc,
                                           lnv_vec2(r.x + (r.w - it->label_tc.measured_w) * 0.5f, iy + icon_sz + 3.0f),
                                           r, true, c_fg);
                }
            }

            if (is_foc) {
                lnv_w_draw_row_focus_ring_(ui, n, canvas, btn_r, rad);
            }
        }
    }

    if (st->has_overflow && st->overflow_rect.w > 0.5f && st->overflow_rect.h > 0.5f) {
        LnvRect ovr = st->overflow_rect;
        float cm = vert ? fminf(LNV_WTB_CROSS_MARGIN, fmaxf(0.0f, (ovr.w - 4.0f) * 0.5f))
                        : fminf(LNV_WTB_CROSS_MARGIN, fmaxf(0.0f, (ovr.h - 4.0f) * 0.5f));
        LnvRect ov_btn = vert ? lnv_rect(ovr.x + cm, ovr.y, fmaxf(0.0f, ovr.w - cm * 2.0f), ovr.h)
                              : lnv_rect(ovr.x, ovr.y + cm, ovr.w, fmaxf(0.0f, ovr.h - cm * 2.0f));
        if (st->pressed_idx == -2) {
            lnv_canvas_fill_rounded_rect(canvas, ov_btn, rad, &p_press);
        } else if (st->hovered_idx == -2) {
            lnv_canvas_fill_rounded_rect(canvas, ov_btn, rad, &p_hover);
        }
        lnv_ui_icon_draw_(ui, canvas, "more-horizontal",
                          lnv_rect(ov_btn.x + (ov_btn.w - 14.0f) * 0.5f, ov_btn.y + (ov_btn.h - 14.0f) * 0.5f, 14.0f, 14.0f),
                          fg);
        if (focus_vis && st->focused_idx == -2) {
            lnv_w_draw_row_focus_ring_(ui, n, canvas, ov_btn, rad);
        }
    }
}

static int32_t lnv_wtlb_hit_item_(const LnvUiToolBarState_ *st, LnvVec2 pt)
{
    uint32_t i;
    if (st->has_overflow && pt.x >= st->overflow_rect.x && pt.x < st->overflow_rect.x + st->overflow_rect.w &&
        pt.y >= st->overflow_rect.y && pt.y < st->overflow_rect.y + st->overflow_rect.h) {
        return -2;
    }
    for (i = 0u; i < st->count; ++i) {
        const LnvWtbItem_ *it = &st->items[i];
        if (it->overflowed || it->kind != LNV_TOOLBAR_ITEM_COMMAND) continue;
        if (pt.x >= it->rect.x && pt.x < it->rect.x + it->rect.w &&
            pt.y >= it->rect.y && pt.y < it->rect.y + it->rect.h) {
            return (int32_t)i;
        }
    }
    return -1;
}

static bool lnv_wtlb_activate_idx_(LnvUi *ui, LnvNode tb_node, LnvUiToolBarState_ *st, int32_t idx)
{
    if (idx == -2 && st->has_overflow) {
        (void)lnv_wtlb_open_overflow_menu_(ui, tb_node, st);
        return true;
    }
    if (idx >= 0 && (uint32_t)idx < st->count && st->items[idx].kind == LNV_TOOLBAR_ITEM_COMMAND) {
        LnvWtbResolved_ rs;
        lnv_wtlb_resolve_item_(ui, st, tb_node, &st->items[idx], &rs);
        if (rs.enabled && rs.cmd.id != 0u) {
            (void)lnv_ui_command_execute(ui, rs.cmd);
            return true;
        }
    }
    return false;
}

static bool lnv_wtlb_event_(const LnvWidgetSelf *self, LnvUiEvent *event)
{
    LnvUi *ui = self->ui;
    LnvUiToolBarState_ *st = (LnvUiToolBarState_ *)self->state;
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, self->node);
    if (st == NULL || n == NULL || event == NULL) return false;

    if (event->type == LNV_UI_EVENT_FOCUS_GAINED) {
        if (ui->last_focused_node.id != 0u && ui->last_focused_node.id != self->node.id) {
            st->previous_focus = ui->last_focused_node;
            st->has_previous_focus = true;
        }
        if (st->focused_idx == -1 ||
            (st->focused_idx >= 0 && !lnv_wtlb_item_is_navigable_(ui, st, self->node, (uint32_t)st->focused_idx)) ||
            (st->focused_idx == -2 && !st->has_overflow)) {
            st->focused_idx = lnv_wtlb_first_navigable_(ui, st, self->node, false);
        }
        lnv_ui_mark_node_dirty_handle_(ui, self->node, LNV_UI_DIRTY_RENDER | LNV_UI_DIRTY_SEMANTICS);
        return false;
    }

    if (event->type == LNV_UI_EVENT_POINTER_MOVE) {
        int32_t hit = lnv_wtlb_hit_item_(st, event->position);
        if (hit != st->hovered_idx) {
            st->hovered_idx = hit;
            lnv_ui_mark_node_dirty_handle_(ui, self->node, LNV_UI_DIRTY_RENDER);
        }
        return false;
    }

    if (event->type == LNV_UI_EVENT_POINTER_LEAVE) {
        if (st->hovered_idx != -1) {
            st->hovered_idx = -1;
            lnv_ui_mark_node_dirty_handle_(ui, self->node, LNV_UI_DIRTY_RENDER);
        }
        return false;
    }

    /* RFC-0028 §3.1: mouse click MUST NOT steal keyboard focus from the active editor! */
    if (event->type == LNV_UI_EVENT_POINTER_DOWN) {
        int32_t hit = lnv_wtlb_hit_item_(st, event->position);
        if (hit != -1) {
            st->pressed_idx = hit;
            lnv_ui_mark_node_dirty_handle_(ui, self->node, LNV_UI_DIRTY_RENDER);
            return true;
        }
        return false;
    }

    if (event->type == LNV_UI_EVENT_POINTER_UP) {
        int32_t was = st->pressed_idx;
        int32_t hit = lnv_wtlb_hit_item_(st, event->position);
        st->pressed_idx = -1;
        lnv_ui_mark_node_dirty_handle_(ui, self->node, LNV_UI_DIRTY_RENDER);
        if (was != -1 && was == hit) {
            return lnv_wtlb_activate_idx_(ui, self->node, st, hit);
        }
        return false;
    }

    if (event->type == LNV_UI_EVENT_KEY_DOWN && event->input != NULL) {
        LnvKey k = event->input->u.key.key;
        bool is_rtl = (!st->is_vertical && n->layout_cache.direction == 2u);
        LnvKey prev_k = st->is_vertical ? LNV_KEY_UP : (is_rtl ? LNV_KEY_RIGHT : LNV_KEY_LEFT);
        LnvKey next_k = st->is_vertical ? LNV_KEY_DOWN : (is_rtl ? LNV_KEY_LEFT : LNV_KEY_RIGHT);

        if (k == next_k) {
            st->focused_idx = lnv_wtlb_step_focus_(ui, st, self->node, st->focused_idx, +1);
            lnv_ui_mark_node_dirty_handle_(ui, self->node, LNV_UI_DIRTY_RENDER | LNV_UI_DIRTY_SEMANTICS);
            return true;
        }
        if (k == prev_k) {
            st->focused_idx = lnv_wtlb_step_focus_(ui, st, self->node, st->focused_idx, -1);
            lnv_ui_mark_node_dirty_handle_(ui, self->node, LNV_UI_DIRTY_RENDER | LNV_UI_DIRTY_SEMANTICS);
            return true;
        }
        if (k == LNV_KEY_HOME) {
            st->focused_idx = lnv_wtlb_first_navigable_(ui, st, self->node, false);
            lnv_ui_mark_node_dirty_handle_(ui, self->node, LNV_UI_DIRTY_RENDER | LNV_UI_DIRTY_SEMANTICS);
            return true;
        }
        if (k == LNV_KEY_END) {
            st->focused_idx = lnv_wtlb_first_navigable_(ui, st, self->node, true);
            lnv_ui_mark_node_dirty_handle_(ui, self->node, LNV_UI_DIRTY_RENDER | LNV_UI_DIRTY_SEMANTICS);
            return true;
        }
        if (k == LNV_KEY_RETURN || k == LNV_KEY_SPACE) {
            return lnv_wtlb_activate_idx_(ui, self->node, st, st->focused_idx);
        }
    }

    return false;
}

static void lnv_wtlb_semantics_(const LnvWidgetSelf *self, LnvSemantics *out)
{
    LNV_UNUSED(self);
    out->role = LNV_ROLE_TOOL_BAR;
}

static uint32_t lnv_wtlb_sem_virtual_children_(const LnvWidgetSelf *self, uint32_t *out_sub_ids, uint32_t max)
{
    const LnvUiToolBarState_ *st = (const LnvUiToolBarState_ *)self->state;
    uint32_t i, total = 0u;
    if (st == NULL) return 0u;
    for (i = 0u; i < st->count; ++i) {
        if (!st->items[i].overflowed && st->items[i].kind == LNV_TOOLBAR_ITEM_COMMAND) {
            if (out_sub_ids != NULL && total < max) out_sub_ids[total] = i + 1u;
            total++;
        }
    }
    if (st->has_overflow) {
        if (out_sub_ids != NULL && total < max) out_sub_ids[total] = LNV_TOOLBAR_MAX_ITEMS + 1u;
        total++;
    }
    return total;
}

static LnvResult lnv_wtlb_sem_info_(const LnvWidgetSelf *self, uint32_t sub_id, LnvSemanticInfo *io_info)
{
    const LnvUi *ui = self->ui;
    const LnvUiToolBarState_ *st = (const LnvUiToolBarState_ *)self->state;
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, self->node);
    if (st == NULL || n == NULL) return LNV_ERR_STALE_HANDLE;

    if (sub_id == 0u) {
        io_info->base.role = LNV_ROLE_TOOL_BAR;
        io_info->flags |= st->is_vertical ? LNV_SEM_FLAG_VERTICAL : LNV_SEM_FLAG_HORIZONTAL;
        return LNV_OK;
    }

    if (sub_id == LNV_TOOLBAR_MAX_ITEMS + 1u) {
        LnvRect wb = lnv_node_window_bounds(ui, self->node);
        if (!st->has_overflow) return LNV_ERR_NOT_FOUND;
        io_info->base.role = LNV_ROLE_BUTTON;
        io_info->base.name = "More toolbar items";
        io_info->bounds_dip = lnv_rect(wb.x + st->overflow_rect.x,
                                       wb.y + st->overflow_rect.y,
                                       st->overflow_rect.w, st->overflow_rect.h);
        io_info->base.states = LNV_SEM_STATE_FOCUSABLE;
        if ((n->states & LNV_STATE_FOCUSED) != 0u && st->focused_idx == -2) {
            io_info->base.states |= LNV_SEM_STATE_FOCUSED;
        }
        io_info->base.actions = LNV_SEM_ACTION_FOCUS | LNV_SEM_ACTION_CLICK;
        return LNV_OK;
    }

    {
        uint32_t idx = sub_id - 1u;
        LnvWtbResolved_ rs;
        LnvRect wb = lnv_node_window_bounds(ui, self->node);
        if (idx >= st->count || st->items[idx].overflowed || st->items[idx].kind != LNV_TOOLBAR_ITEM_COMMAND) {
            return LNV_ERR_NOT_FOUND;
        }
        lnv_wtlb_resolve_item_(ui, st, self->node, &st->items[idx], &rs);
        io_info->base.role = LNV_ROLE_BUTTON;
        io_info->base.name = rs.label != NULL ? rs.label : "";
        io_info->bounds_dip = lnv_rect(wb.x + st->items[idx].rect.x,
                                       wb.y + st->items[idx].rect.y,
                                       st->items[idx].rect.w, st->items[idx].rect.h);
        io_info->base.states = LNV_SEM_STATE_FOCUSABLE;
        if (!rs.enabled) io_info->base.states |= LNV_SEM_STATE_DISABLED;
        if (rs.checked) io_info->base.states |= LNV_SEM_STATE_CHECKED;
        if ((n->states & LNV_STATE_FOCUSED) != 0u && st->focused_idx == (int32_t)idx) {
            io_info->base.states |= LNV_SEM_STATE_FOCUSED;
        }
        io_info->base.actions = LNV_SEM_ACTION_FOCUS | (rs.enabled ? LNV_SEM_ACTION_CLICK : 0u);
        return LNV_OK;
    }
}

static LnvResult lnv_wtlb_sem_action_(const LnvWidgetSelf *self, uint32_t sub_id, uint32_t action,
                                     const LnvValue *arg)
{
    LnvUi *ui = self->ui;
    LnvUiToolBarState_ *st = (LnvUiToolBarState_ *)self->state;
    int32_t idx;
    LNV_UNUSED(arg);
    if (st == NULL) return LNV_ERR_STALE_HANDLE;
    if (sub_id == 0u) return LNV_ERR_UNSUPPORTED;
    idx = (sub_id == LNV_TOOLBAR_MAX_ITEMS + 1u) ? -2 : (int32_t)(sub_id - 1u);
    if (idx >= 0 && ((uint32_t)idx >= st->count || st->items[idx].overflowed)) return LNV_ERR_NOT_FOUND;
    if (idx == -2 && !st->has_overflow) return LNV_ERR_NOT_FOUND;

    if (action == LNV_SEM_ACTION_FOCUS) {
        st->focused_idx = idx;
        return lnv_node_focus(ui, self->node, LNV_FOCUS_PROGRAM);
    }
    if (action == LNV_SEM_ACTION_CLICK) {
        return lnv_wtlb_activate_idx_(ui, self->node, st, idx) ? LNV_OK : LNV_ERR_PRECONDITION;
    }
    return LNV_ERR_UNSUPPORTED;
}

static const LnvWidgetCallbacks lnv_cb_tool_bar_ = {
    (uint32_t)sizeof(LnvWidgetCallbacks),
    lnv_wtlb_init_,
    lnv_wtlb_fini_,
    lnv_wtlb_measure_,
    lnv_wtlb_arrange_,
    lnv_wtlb_draw_,
    lnv_wtlb_event_,
    lnv_wtlb_semantics_,
    NULL,
    NULL,
    lnv_wtlb_sem_virtual_children_,
    lnv_wtlb_sem_info_,
    lnv_wtlb_sem_action_,
    NULL, NULL, NULL, NULL, NULL
};

LnvResult lnv_ui_register_widget_tool_bar(LnvUi *ui)
{
    return lnv_uireg_register_builtin_class_(ui, &lnv_meta_widget_tool_bar_, &lnv_cb_tool_bar_,
                                             sizeof(LnvUiToolBarState_), LNV_ALIGNOF(LnvUiToolBarState_));
}

/* ==== Public ToolBar API ===================================================================== */

LnvResult lnv_tool_bar_set_items(LnvUi *ui, LnvNode tool_bar,
                                 const LnvToolBarItemDesc *items, uint32_t count)
{
    LnvUiNode_ *tn;
    LnvUiToolBarState_ *st;
    LnvWtbItem_ *staging = NULL;
    uint32_t i, j;
    LnvResult r;

    LNV_VERIFY_ARG(ui != NULL);
    r = lnv_ui_check_mutable_(ui, "lnv_tool_bar_set_items");
    if (r != LNV_OK) return r;
    if (count > 0u && items == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (count > LNV_TOOLBAR_MAX_ITEMS) {
        return lnv_ui_fail_(ui, LNV_ERR_LIMIT_EXCEEDED, "lnv_tool_bar_set_items: count exceeds %u",
                            (unsigned)LNV_TOOLBAR_MAX_ITEMS);
    }
    tn = lnv_ui_get_node_(ui, tool_bar);
    if (tn == NULL) return LNV_ERR_STALE_HANDLE;
    if (!lnv_wtlb_is_toolbar_(ui, tn) || tn->widget_state == NULL) {
        return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "lnv_tool_bar_set_items: node is not a ToolBar");
    }
    st = (LnvUiToolBarState_ *)tn->widget_state;

    if (count > 0u) {
        staging = (LnvWtbItem_ *)lnv_alloc(ui->alloc, (size_t)count * sizeof(LnvWtbItem_), LNV_ALIGNOF(LnvWtbItem_));
        if (staging == NULL) return LNV_ERR_OUT_OF_MEMORY;
        memset(staging, 0, (size_t)count * sizeof(LnvWtbItem_));
    }

    for (i = 0u; i < count; ++i) {
        const LnvToolBarItemDesc *d = &items[i];
        if (d->flags != 0u || d->reserved0 != 0u || d->reserved1 != 0u || d->kind > LNV_TOOLBAR_ITEM_CUSTOM) {
            lnv_wtlb_free_items_(ui, staging, count, false);
            return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "lnv_tool_bar_set_items: invalid item flags or kind");
        }
        staging[i].kind = d->kind;
        staging[i].hide_in_overflow = d->hide_in_overflow;
        if (d->kind == LNV_TOOLBAR_ITEM_COMMAND) {
            if (d->command_name == NULL ||
                !lnv_uiev_clean_str_ok_(d->command_name, 1u, LNV_UI_MAX_COMMAND_STR_BYTES)) {
                lnv_wtlb_free_items_(ui, staging, count, false);
                return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "lnv_tool_bar_set_items: invalid command_name");
            }
            staging[i].command_name_len = strlen(d->command_name);
            staging[i].command_name = lnv_uival_strdup_(ui->alloc, d->command_name, staging[i].command_name_len);
            if (staging[i].command_name == NULL) {
                lnv_wtlb_free_items_(ui, staging, count, false);
                return LNV_ERR_OUT_OF_MEMORY;
            }
            if (d->tooltip_utf8 != NULL && d->tooltip_utf8[0] != '\0') {
                if (!lnv_uiev_clean_str_ok_(d->tooltip_utf8, 1u, 256u)) {
                    lnv_wtlb_free_items_(ui, staging, count, false);
                    return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "lnv_tool_bar_set_items: invalid tooltip_utf8");
                }
                staging[i].tooltip_len = strlen(d->tooltip_utf8);
                staging[i].tooltip = lnv_uival_strdup_(ui->alloc, d->tooltip_utf8, staging[i].tooltip_len);
                if (staging[i].tooltip == NULL) {
                    lnv_wtlb_free_items_(ui, staging, count, false);
                    return LNV_ERR_OUT_OF_MEMORY;
                }
            }
        } else if (d->kind == LNV_TOOLBAR_ITEM_CUSTOM) {
            LnvUiNode_ *cn = lnv_ui_get_node_(ui, d->custom_node);
            if (cn == NULL || cn->parent.id != 0u || cn->self_handle.id == ui->root.id ||
                cn->self_handle.id == tool_bar.id) {
                lnv_wtlb_free_items_(ui, staging, count, false);
                return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT,
                                    "lnv_tool_bar_set_items: custom_node must be a live detached node");
            }
            for (j = 0u; j < i; ++j) {
                if (staging[j].custom_node.id == d->custom_node.id) {
                    lnv_wtlb_free_items_(ui, staging, count, false);
                    return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT,
                                        "lnv_tool_bar_set_items: duplicate custom_node");
                }
            }
            staging[i].custom_node = d->custom_node;
        }
    }

    /* Atomic commit: close overflow popup, swap items, destroy old custom nodes, attach new ones. */
    lnv_wtlb_close_overflow_menu_(ui, st);
    lnv_wtlb_free_items_(ui, st->items, st->count, true);
    st->items = staging;
    st->count = count;
    st->hovered_idx = -1;
    st->pressed_idx = -1;
    st->focused_idx = -1;
    for (i = 0u; i < count; ++i) {
        if (st->items[i].kind == LNV_TOOLBAR_ITEM_CUSTOM && st->items[i].custom_node.id != 0u) {
            (void)lnv_node_append(ui, tool_bar, st->items[i].custom_node);
        }
    }
    lnv_ui_mark_node_dirty_handle_(ui, tool_bar,
                                   LNV_UI_DIRTY_MEASURE | LNV_UI_DIRTY_ARRANGE |
                                   LNV_UI_DIRTY_RENDER | LNV_UI_DIRTY_SEMANTICS);
    return LNV_OK;
}
