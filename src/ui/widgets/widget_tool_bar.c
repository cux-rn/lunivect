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
    bool in_overflow_menu;
    /* Cached command resolution (invalidated on ui->cmd_version or effective scope change). */
    bool cache_valid;
    uint64_t cache_cmd_ver;
    uint64_t cache_scope_id;
    LnvCommand cached_cmd;
    char cached_label[LNV_UI_MAX_COMMAND_STR_BYTES + 1u];
    char cached_icon[LNV_UI_MAX_ICON_NAME_BYTES + 1u];
    char tooltip_buf[384];
    bool cached_enabled;
    bool cached_checkable;
    bool cached_checked;
    /* Layout cache (recomputed in measure/arrange). */
    LnvRect rect;
    bool overflowed;
    bool menu_overflowed;
    LnvUiTextCache_ label_tc;
    float nat_main;
    float nat_cross;
    bool has_saved_nat;
    float saved_nat_main;
    float saved_nat_cross;
} LnvWtbItem_;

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
    bool close_overflow_pending;
    bool sync_overflow_pending;
    bool overflow_reclick_suppress;
    LnvNode overflow_menu;   /* detached Menu created when overflow opens */
    LnvNode overflow_scope;  /* pre-open scope preserved while overflow menu is open */
    LnvSubscription overflow_close_sub;
    uint32_t overflow_menu_gen;
    LnvUiTextCache_ overflow_tc;
} LnvUiToolBarState_;

/* ==== Forward Declarations =================================================================== */

static void lnv_wtlb_return_overflow_customs_(LnvUi *ui, LnvNode tb_node, LnvUiToolBarState_ *st, LnvNode menu_node);
static void lnv_wtlb_close_overflow_menu_(LnvUi *ui, LnvNode tb_node, LnvUiToolBarState_ *st);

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

static uint32_t lnv_wtlb_node_depth_(const LnvUi *ui, LnvNode node)
{
    uint32_t d = 0u;
    LnvNode cur = node;
    while (cur.id != 0u && d <= LNV_UI_MAX_DEPTH + 1u) {
        const LnvUiNode_ *n = lnv_ui_get_node_(ui, cur);
        if (n == NULL || n->parent.id == 0u) break;
        d++;
        cur = n->parent;
    }
    return d;
}

static uint32_t lnv_wtlb_subtree_height_(const LnvUi *ui, LnvNode root)
{
    /* Iterative DFS to avoid C stack overflow on deep untrusted trees. */
    struct Frame_ { LnvNode node; uint32_t depth; };
    struct Frame_ stack[LNV_UI_MAX_DEPTH + 2u];
    uint32_t sp = 0u, max_d = 0u;
    stack[sp].node = root;
    stack[sp].depth = 0u;
    sp++;
    while (sp > 0u) {
        struct Frame_ f = stack[--sp];
        const LnvUiNode_ *n = lnv_ui_get_node_(ui, f.node);
        LnvNode ch;
        if (n == NULL) continue;
        if (f.depth > max_d) max_d = f.depth;
        ch = n->first_child;
        while (ch.id != 0u) {
            const LnvUiNode_ *cn = lnv_ui_get_node_(ui, ch);
            if (cn == NULL) break;
            if (f.depth + 1u > LNV_UI_MAX_DEPTH) return LNV_UI_MAX_DEPTH + 1u;
            if (sp < (uint32_t)(sizeof(stack) / sizeof(stack[0]))) {
                stack[sp].node = ch;
                stack[sp].depth = f.depth + 1u;
                sp++;
            }
            ch = cn->next_sibling;
        }
    }
    return max_d;
}

/* RFC-0028 §3.1: while overflow menu is open resolve against pre-open scope; when ToolBar holds
 * focus resolve against `previous_focus`; otherwise resolve against current `ui->focused_node`. */
static LnvNode lnv_wtlb_scope_node_(const LnvUi *ui, const LnvUiToolBarState_ *st, LnvNode tb_node)
{
    LnvNode z;
    z.id = 0u;
    if (st->overflow_menu.id != 0u && lnv_uipop_is_open_(ui, st->overflow_menu)) {
        if (st->overflow_scope.id != 0u && lnv_ui_get_node_(ui, st->overflow_scope) != NULL) {
            return st->overflow_scope;
        }
        return z;
    }
    if (ui->focused_node.id == tb_node.id) {
        if (st->has_previous_focus && st->previous_focus.id != 0u &&
            st->previous_focus.id != tb_node.id &&
            lnv_ui_get_node_(ui, st->previous_focus) != NULL) {
            return st->previous_focus;
        }
        return z;
    }
    return ui->focused_node;
}

/* Ensure item's cached command resolution matches current (cmd_version, scope_id).
 * O(1) steady state: zero command-table scans when redrawing unchanged buttons. */
static void lnv_wtlb_refresh_item_(const LnvUi *ui, const LnvUiToolBarState_ *st, LnvNode tb_node,
                                   LnvWtbItem_ *it)
{
    LnvNode scope;
    LnvCommand cmd;
    LnvCommandInfo ci;
    bool in_scope = false;
    const char *raw_lbl = NULL;
    char sc_buf[64];
    size_t sc_len = 0u;

    if (it->kind != LNV_TOOLBAR_ITEM_COMMAND || it->command_name == NULL) {
        it->cache_valid = true;
        it->cached_cmd.id = 0u;
        it->cached_label[0] = '\0';
        it->cached_icon[0] = '\0';
        it->tooltip_buf[0] = '\0';
        it->cached_enabled = false;
        it->cached_checkable = false;
        it->cached_checked = false;
        return;
    }

    scope = lnv_wtlb_scope_node_(ui, st, tb_node);
    if (it->cache_valid && it->cache_cmd_ver == ui->cmd_version && it->cache_scope_id == scope.id) {
        return;
    }

    it->cache_valid = true;
    it->cache_cmd_ver = ui->cmd_version;
    it->cache_scope_id = scope.id;
    it->cached_cmd.id = 0u;
    it->cached_label[0] = '\0';
    it->cached_icon[0] = '\0';
    it->tooltip_buf[0] = '\0';
    it->cached_enabled = false;
    it->cached_checkable = false;
    it->cached_checked = false;

    cmd.id = 0u;
    if (lnv_ui_find_command(ui, it->command_name, scope, &cmd) == LNV_OK && cmd.id != 0u) {
        in_scope = true;
    } else if (lnv_uiev_find_any_command_(ui, it->command_name, &cmd) && cmd.id != 0u) {
        /* B6: out of current scope -> borrow label & icon from any command with the same name, stay disabled. */
        in_scope = false;
    }

    if (cmd.id == 0u) {
        const char *fb = (it->tooltip != NULL && it->tooltip[0] != '\0') ? it->tooltip : it->command_name;
        (void)snprintf(it->cached_label, sizeof(it->cached_label), "%s", fb);
        (void)snprintf(it->tooltip_buf, sizeof(it->tooltip_buf), "%s", it->cached_label);
        return;
    }

    ci = lnv_command_info_default();
    if (lnv_ui_command_get_info(ui, cmd, &ci) != LNV_OK) {
        (void)snprintf(it->cached_label, sizeof(it->cached_label), "%s", it->command_name);
        (void)snprintf(it->tooltip_buf, sizeof(it->tooltip_buf), "%s", it->cached_label);
        return;
    }

    if (ci.label != NULL && ci.label[0] != '\0') {
        raw_lbl = ci.label;
        (void)lnv_w_strip_mnemonic_(raw_lbl, strlen(raw_lbl), it->cached_label, sizeof(it->cached_label));
    } else {
        (void)snprintf(it->cached_label, sizeof(it->cached_label), "%s", it->command_name);
    }
    if (ci.icon_name != NULL && ci.icon_name[0] != '\0') {
        (void)snprintf(it->cached_icon, sizeof(it->cached_icon), "%s", ci.icon_name);
    }
    if (in_scope) {
        it->cached_cmd = cmd;
        it->cached_enabled = ci.enabled;
        it->cached_checkable = ci.checkable;
        it->cached_checked = ci.checkable && ci.checked;
    } else {
        it->cached_cmd.id = 0u;
        it->cached_enabled = false;
        it->cached_checkable = ci.checkable;
        it->cached_checked = false;
    }

    if (it->tooltip != NULL && it->tooltip[0] != '\0') {
        (void)snprintf(it->tooltip_buf, sizeof(it->tooltip_buf), "%s", it->tooltip);
    } else {
        LnvKeyChord eff[1];
        uint32_t cnt = 0u;
        LnvKeybindingOrigin orig = LNV_KEYBINDING_DEFAULT;
        memset(eff, 0, sizeof(eff));
        sc_buf[0] = '\0';
        if (ci.name != NULL &&
            lnv_ui_keymap_get_effective(ui, ci.name, ci.scope, eff, 1u, &cnt, &orig) == LNV_OK &&
            cnt > 0u && eff[0].first.key != LNV_KEY_UNKNOWN) {
            (void)lnv_ui_keymap_format_chord(ui, eff[0], sc_buf, sizeof(sc_buf), &sc_len);
        }
        if (sc_len > 0u) {
            (void)snprintf(it->tooltip_buf, sizeof(it->tooltip_buf), "%s (%s)", it->cached_label, sc_buf);
        } else {
            (void)snprintf(it->tooltip_buf, sizeof(it->tooltip_buf), "%s", it->cached_label);
        }
    }
}

static bool lnv_wtlb_item_is_navigable_(const LnvUi *ui, const LnvUiToolBarState_ *st, LnvNode tb_node, uint32_t idx)
{
    LnvWtbItem_ *it;
    if (idx >= st->count) return false;
    it = &st->items[idx];
    if (it->overflowed || it->kind != LNV_TOOLBAR_ITEM_COMMAND) return false;
    lnv_wtlb_refresh_item_(ui, st, tb_node, it);
    return it->cached_enabled && it->cached_cmd.id != 0u;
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

/* NB14: if the currently focused button became disabled, step forward/backward relative to `cur`
 * rather than snapping back to slot 0. */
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
    if (pos >= 0) {
        if (dir > 0) return slots[(uint32_t)((pos + 1) % (int32_t)sc)];
        return slots[(uint32_t)((pos + (int32_t)sc - 1) % (int32_t)sc)];
    }
    if (cur >= 0) {
        if (dir > 0) {
            for (i = 0u; i < sc; ++i) {
                if (slots[i] >= 0 && slots[i] > cur) return slots[i];
            }
            if (st->has_overflow) return -2;
            return slots[0];
        } else {
            for (i = sc; i > 0u; --i) {
                if (slots[i - 1u] >= 0 && slots[i - 1u] < cur) return slots[i - 1u];
            }
            return slots[sc - 1u];
        }
    }
    return (dir > 0) ? slots[0] : slots[sc - 1u];
}

/* NB5: only destroy custom nodes still parented to `owner_node`. */
static void lnv_wtlb_free_items_(LnvUi *ui, LnvNode owner_node, LnvWtbItem_ *items, uint32_t count, bool destroy_custom)
{
    uint32_t i;
    if (items == NULL) return;
    for (i = 0u; i < count; ++i) {
        lnv_w_text_cache_fini_(ui, &items[i].label_tc);
        lnv_uival_strfree_(ui->alloc, items[i].command_name);
        lnv_uival_strfree_(ui->alloc, items[i].tooltip);
        if (destroy_custom && items[i].custom_node.id != 0u) {
            LnvUiNode_ *cn = lnv_ui_get_node_(ui, items[i].custom_node);
            if (cn != NULL && cn->parent.id == owner_node.id) {
                lnv_node_destroy(ui, items[i].custom_node);
            }
        }
    }
    lnv_free(ui->alloc, items, (size_t)count * sizeof(LnvWtbItem_), LNV_ALIGNOF(LnvWtbItem_));
}

static void lnv_wtlb_on_cmd_change_(LnvUi *ui, LnvCommand cmd, uint32_t changed, void *user)
{
    LnvNode tb_node;
    LnvUiNode_ *n;
    LnvUiToolBarState_ *st;
    uint32_t i;
    LNV_UNUSED(cmd);
    LNV_UNUSED(changed);
    tb_node.id = (uint64_t)(uintptr_t)user;
    n = lnv_ui_get_node_(ui, tb_node);
    if (n == NULL || n->widget_id != LNV_WIDGET_TOOL_BAR || n->widget_state == NULL) return;
    st = (LnvUiToolBarState_ *)n->widget_state;
    if (cmd.id == 0u && ui->last_focused_node.id != 0u && ui->last_focused_node.id != tb_node.id &&
        ui->focused_node.id != 0u && ui->focused_node.id != tb_node.id &&
        lnv_uiev_is_ancestor_ext_(ui, tb_node, ui->focused_node) &&
        !lnv_uiev_is_ancestor_ext_(ui, tb_node, ui->last_focused_node)) {
        const LnvUiNode_ *on = lnv_ui_get_node_(ui, ui->last_focused_node);
        if (on != NULL && on->widget_id != LNV_WIDGET_TOOL_BAR) {
            st->previous_focus = ui->last_focused_node;
            st->has_previous_focus = true;
        }
    }
    for (i = 0u; i < st->count; ++i) {
        st->items[i].cache_valid = false;
    }
    lnv_ui_mark_node_dirty_handle_(ui, tb_node,
                                   LNV_UI_DIRTY_MEASURE | LNV_UI_DIRTY_ARRANGE |
                                   LNV_UI_DIRTY_RENDER | LNV_UI_DIRTY_SEMANTICS);
}

static void lnv_wtlb_return_overflow_customs_(LnvUi *ui, LnvNode tb_node, LnvUiToolBarState_ *st, LnvNode menu_node)
{
    uint32_t i;
    for (i = 0u; i < st->count; ++i) {
        LnvWtbItem_ *it = &st->items[i];
        if (!it->in_overflow_menu) continue;
        it->in_overflow_menu = false;
        if (it->custom_node.id != 0u) {
            LnvUiNode_ *cn = lnv_ui_get_node_(ui, it->custom_node);
            if (cn != NULL && menu_node.id != 0u && cn->parent.id == menu_node.id &&
                lnv_ui_get_node_(ui, tb_node) != NULL) {
                LnvNode before_node;
                uint32_t j;
                before_node.id = 0u;
                for (j = i + 1u; j < st->count; ++j) {
                    if (st->items[j].kind == LNV_TOOLBAR_ITEM_CUSTOM && !st->items[j].in_overflow_menu &&
                        st->items[j].custom_node.id != 0u) {
                        const LnvUiNode_ *jn = lnv_ui_get_node_(ui, st->items[j].custom_node);
                        if (jn != NULL && jn->parent.id == tb_node.id) {
                            before_node = st->items[j].custom_node;
                            break;
                        }
                    }
                }
                (void)lnv_node_detach(ui, it->custom_node);
                {
                    LnvResult ir = (before_node.id != 0u)
                        ? lnv_node_insert_before(ui, tb_node, it->custom_node, before_node)
                        : lnv_node_append(ui, tb_node, it->custom_node);
                    if (ir == LNV_OK) {
                        cn = lnv_ui_get_node_(ui, it->custom_node);
                        if (cn != NULL && it->overflowed) {
                            cn->flags |= (uint16_t)LNV_UI_NODE_FLAG_HIDDEN_BY_PARENT;
                        }
                    } else if (lnv_ui_get_node_(ui, it->custom_node) != NULL) {
                        /* rv429c 2.3: never leak an orphaned custom node on failed re-insertion. */
                        lnv_node_destroy(ui, it->custom_node);
                    }
                }
            }
        }
    }
}

static void lnv_wtlb_overflow_menu_closed_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    LnvNode tb_node, menu;
    LnvUiNode_ *n;
    LnvUiToolBarState_ *st;
    LNV_UNUSED(ev);
    tb_node.id = (uint64_t)(uintptr_t)user;
    n = lnv_ui_get_node_(ui, tb_node);
    if (n == NULL || n->widget_id != LNV_WIDGET_TOOL_BAR || n->widget_state == NULL) return;
    st = (LnvUiToolBarState_ *)n->widget_state;
    menu = st->overflow_menu;
    st->overflow_menu.id = 0u;
    st->overflow_scope.id = 0u;
    st->close_overflow_pending = false;
    st->sync_overflow_pending = false;
    lnv_wtlb_return_overflow_customs_(ui, tb_node, st, menu);
    lnv_ui_mark_node_dirty_handle_(ui, tb_node,
                                   LNV_UI_DIRTY_MEASURE | LNV_UI_DIRTY_ARRANGE | LNV_UI_DIRTY_RENDER);
}

static void lnv_wtlb_close_overflow_menu_(LnvUi *ui, LnvNode tb_node, LnvUiToolBarState_ *st)
{
    st->close_overflow_pending = false;
    st->sync_overflow_pending = false;
    if (st->overflow_menu.id != 0u) {
        LnvNode menu = st->overflow_menu;
        LnvUiNode_ *n;
        if (st->overflow_close_sub.id != 0u) {
            lnv_ui_unsubscribe(ui, st->overflow_close_sub);
            st->overflow_close_sub.id = 0u;
        }
        st->overflow_menu.id = 0u;
        st->overflow_scope.id = 0u;
        /* rv429c B2: close popup FIRST so focus leaves any custom child inside `menu` before
         * detaching it; re-fetch `tb_node` afterwards because FOCUS_LOST may mutate or destroy it. */
        if (lnv_uipop_is_open_(ui, menu)) {
            lnv_menu_close(ui, menu);
        }
        n = lnv_ui_get_node_(ui, tb_node);
        if (n != NULL && n->widget_id == LNV_WIDGET_TOOL_BAR && n->widget_state != NULL) {
            lnv_wtlb_return_overflow_customs_(ui, tb_node, (LnvUiToolBarState_ *)n->widget_state, menu);
        }
        if (lnv_ui_get_node_(ui, menu) != NULL) {
            lnv_node_destroy(ui, menu);
        }
    }
}

static LnvResult lnv_wtlb_open_overflow_menu_with_scope_(LnvUi *ui, LnvNode tb_node, LnvUiToolBarState_ *st,
                                                         LnvNode forced_scope, bool use_forced_scope)
{
    LnvNode menu;
    uint32_t i, added = 0u;
    bool pending_sep = false;
    LnvResult r;
    LnvUiNode_ *n = lnv_ui_get_node_(ui, tb_node);
    menu.id = 0u;
    if (n == NULL) return LNV_ERR_STALE_HANDLE;

    if (!use_forced_scope && st->overflow_menu.id != 0u && lnv_uipop_is_open_(ui, st->overflow_menu)) {
        lnv_wtlb_close_overflow_menu_(ui, tb_node, st);
        return LNV_OK;
    }
    lnv_wtlb_close_overflow_menu_(ui, tb_node, st);
    n = lnv_ui_get_node_(ui, tb_node);
    if (n == NULL || n->widget_id != LNV_WIDGET_TOOL_BAR || n->widget_state == NULL) {
        return LNV_ERR_STALE_HANDLE;
    }
    st = (LnvUiToolBarState_ *)n->widget_state;

    /* B6: capture pre-open scope before opening the menu. */
    st->overflow_scope = use_forced_scope ? forced_scope : lnv_wtlb_scope_node_(ui, st, tb_node);

    r = lnv_node_create(ui, LNV_WIDGET_MENU, &menu);
    if (r != LNV_OK) {
        st->overflow_scope.id = 0u;
        return r;
    }
    st->overflow_menu = menu;

    for (i = 0u; i < st->count; ++i) {
        LnvWtbItem_ *it = &st->items[i];
        it->menu_overflowed = it->overflowed;
        if (!it->overflowed) continue;
        if (it->kind == LNV_TOOLBAR_ITEM_SEPARATOR) {
            if (added > 0u) pending_sep = true;
            continue;
        }
        if (it->kind == LNV_TOOLBAR_ITEM_CUSTOM) {
            /* B2: hide_in_overflow == false moves the live custom node into the popup. */
            if (!it->hide_in_overflow && it->custom_node.id != 0u) {
                LnvUiNode_ *cn = lnv_ui_get_node_(ui, it->custom_node);
                if (cn != NULL && cn->parent.id == tb_node.id) {
                    if (pending_sep) {
                        LnvNode sep;
                        sep.id = 0u;
                        if (lnv_node_create(ui, LNV_WIDGET_MENU_SEPARATOR, &sep) == LNV_OK) {
                            (void)lnv_node_append(ui, menu, sep);
                        }
                        pending_sep = false;
                    }
                    cn->flags &= (uint16_t)(0xFFFFu ^ LNV_UI_NODE_FLAG_HIDDEN_BY_PARENT);
                    if (lnv_node_detach(ui, it->custom_node) == LNV_OK &&
                        lnv_node_append(ui, menu, it->custom_node) == LNV_OK) {
                        it->in_overflow_menu = true;
                        added++;
                    } else {
                        (void)lnv_node_append(ui, tb_node, it->custom_node);
                        cn = lnv_ui_get_node_(ui, it->custom_node);
                        if (cn != NULL) cn->flags |= (uint16_t)LNV_UI_NODE_FLAG_HIDDEN_BY_PARENT;
                    }
                }
            }
            continue;
        }
        if (it->kind == LNV_TOOLBAR_ITEM_COMMAND) {
            LnvNode mi;
            mi.id = 0u;
            if (pending_sep) {
                LnvNode sep;
                sep.id = 0u;
                if (lnv_node_create(ui, LNV_WIDGET_MENU_SEPARATOR, &sep) == LNV_OK) {
                    (void)lnv_node_append(ui, menu, sep);
                }
                pending_sep = false;
            }
            lnv_wtlb_refresh_item_(ui, st, tb_node, it);
            r = lnv_node_create(ui, LNV_WIDGET_MENU_ITEM, &mi);
            if (r != LNV_OK) {
                lnv_wtlb_close_overflow_menu_(ui, tb_node, st);
                return r;
            }
            if (it->cached_cmd.id != 0u) {
                LnvValue cv;
                memset(&cv, 0, sizeof(cv));
                cv.type = LNV_VALUE_COMMAND;
                cv.u.command = it->cached_cmd;
                (void)lnv_node_set(ui, mi, LNV_PROP_COMMAND, &cv);
            }
            (void)lnv_node_set_string(ui, mi, LNV_PROP_TEXT, it->cached_label);
            if (it->cached_icon[0] != '\0') {
                (void)lnv_node_set_string(ui, mi, LNV_PROP_ICON_NAME, it->cached_icon);
            }
            (void)lnv_node_set_bool(ui, mi, LNV_PROP_CHECKABLE, it->cached_checkable);
            (void)lnv_node_set_bool(ui, mi, LNV_PROP_CHECKED, it->cached_checked);
            (void)lnv_node_set_bool(ui, mi, LNV_PROP_ENABLED, it->cached_enabled);
            (void)lnv_node_append(ui, menu, mi);
            added++;
        }
    }
    if (added == 0u) {
        lnv_wtlb_close_overflow_menu_(ui, tb_node, st);
        return LNV_OK;
    }

    (void)lnv_node_on(ui, menu, LNV_UI_EVENT_POPUP_CLOSED, 0u,
                      lnv_wtlb_overflow_menu_closed_, (void *)(uintptr_t)tb_node.id,
                      &st->overflow_close_sub);
    st->overflow_menu_gen++;
    {
        /* B3: BELOW/END already start from ToolBar's outer edge; do NOT double-add toolbar height/width! */
        LnvPopupPlacement pl = st->is_vertical ? LNV_POPUP_END : LNV_POPUP_BELOW;
        LnvVec2 anchor_off = st->is_vertical
                                 ? lnv_vec2(0.0f, st->overflow_rect.y)
                                 : lnv_vec2(st->overflow_rect.x, 0.0f);
        r = lnv_menu_open(ui, menu, tb_node, pl, anchor_off);
        if (r != LNV_OK) {
            lnv_wtlb_close_overflow_menu_(ui, tb_node, st);
        }
    }
    return r;
}

static LnvResult lnv_wtlb_open_overflow_menu_(LnvUi *ui, LnvNode tb_node, LnvUiToolBarState_ *st)
{
    LnvNode zero_scope;
    zero_scope.id = 0u;
    return lnv_wtlb_open_overflow_menu_with_scope_(ui, tb_node, st, zero_scope, false);
}

/* ==== Internal Hooks (ui_events.c) =========================================================== */

bool lnv_w_tool_bar_tooltip_(const LnvUi *ui, const LnvUiNode_ *n, LnvVec2 win_pt,
                             uint64_t *out_sub_key, const char **out_text, LnvRect *out_anchor_rect)
{
    const LnvUiToolBarState_ *st;
    LnvRect wb;
    float lx, ly;
    uint32_t i;
    if (n == NULL || n->widget_id != LNV_WIDGET_TOOL_BAR || n->widget_state == NULL) return false;
    st = (const LnvUiToolBarState_ *)n->widget_state;
    wb = lnv_node_window_bounds(ui, n->self_handle);
    lx = win_pt.x - wb.x;
    ly = win_pt.y - wb.y;
    for (i = 0u; i < st->count; ++i) {
        LnvWtbItem_ *it = &st->items[i];
        if (it->overflowed || it->kind != LNV_TOOLBAR_ITEM_COMMAND) continue;
        if (lx >= it->rect.x && lx < it->rect.x + it->rect.w &&
            ly >= it->rect.y && ly < it->rect.y + it->rect.h) {
            lnv_wtlb_refresh_item_(ui, st, n->self_handle, it);
            if (it->tooltip_buf[0] == '\0') return false;
            if (out_sub_key != NULL) *out_sub_key = (uint64_t)i + 2u;
            if (out_text != NULL) *out_text = it->tooltip_buf;
            if (out_anchor_rect != NULL) *out_anchor_rect = it->rect;
            return true;
        }
    }
    return false;
}

LnvNode lnv_w_tool_bar_effective_scope_(const LnvUi *ui, LnvNode start_focus)
{
    const LnvUiNode_ *cur = lnv_ui_get_node_(ui, start_focus);
    uint32_t guard = 0u;
    while (cur != NULL && guard++ <= LNV_UI_MAX_DEPTH + 1u) {
        if (cur->widget_id == LNV_WIDGET_TOOL_BAR && cur->widget_state != NULL) {
            const LnvUiToolBarState_ *ost = (const LnvUiToolBarState_ *)cur->widget_state;
            if (ost->has_previous_focus && ost->previous_focus.id != 0u &&
                lnv_ui_get_node_(ui, ost->previous_focus) != NULL) {
                return ost->previous_focus;
            }
            break;
        }
        if (cur->parent.id == 0u) break;
        cur = lnv_ui_get_node_(ui, cur->parent);
    }
    return start_focus;
}

bool lnv_w_tool_bar_has_focus_stop_(const LnvUi *ui, const LnvUiNode_ *n)
{
    const LnvUiToolBarState_ *st;
    LnvNode scope;
    uint32_t i;
    if (n == NULL || n->widget_id != LNV_WIDGET_TOOL_BAR || n->widget_state == NULL) return false;
    st = (const LnvUiToolBarState_ *)n->widget_state;
    if (st->count == 0u) return false;
    if (st->has_overflow) return true;
    /* Determine the scope this ToolBar would use if it gained focus (matches FOCUS_GAINED NB3). */
    scope = lnv_wtlb_scope_node_(ui, st, n->self_handle);
    if (ui->focused_node.id != 0u && ui->focused_node.id != n->self_handle.id) {
        const LnvUiNode_ *cur = lnv_ui_get_node_(ui, ui->focused_node);
        uint32_t guard = 0u;
        while (cur != NULL && guard++ <= LNV_UI_MAX_DEPTH + 1u) {
            if (cur->widget_id == LNV_WIDGET_TOOL_BAR && cur->widget_state != NULL) {
                const LnvUiToolBarState_ *ost = (const LnvUiToolBarState_ *)cur->widget_state;
                if (cur->self_handle.id == n->self_handle.id && st->has_previous_focus &&
                    st->previous_focus.id != 0u && lnv_ui_get_node_(ui, st->previous_focus) != NULL) {
                    scope = st->previous_focus;
                } else if (ost->has_previous_focus && ost->previous_focus.id != 0u &&
                           ost->previous_focus.id != n->self_handle.id &&
                           lnv_ui_get_node_(ui, ost->previous_focus) != NULL) {
                    scope = ost->previous_focus;
                }
                break;
            }
            if (cur->parent.id == 0u) break;
            cur = lnv_ui_get_node_(ui, cur->parent);
        }
    }
    for (i = 0u; i < st->count; ++i) {
        if (!st->items[i].overflowed && st->items[i].kind == LNV_TOOLBAR_ITEM_COMMAND) {
            if (st->items[i].cache_valid && st->items[i].cache_cmd_ver == ui->cmd_version &&
                st->items[i].cache_scope_id == scope.id) {
                if (st->items[i].cached_enabled) return true;
            } else {
                LnvCommand cmd;
                cmd.id = 0u;
                if (lnv_ui_find_command(ui, st->items[i].command_name, scope, &cmd) == LNV_OK && cmd.id != 0u) {
                    LnvCommandInfo ci = lnv_command_info_default();
                    if (lnv_ui_command_get_info(ui, cmd, &ci) == LNV_OK && ci.enabled) {
                        return true;
                    }
                }
            }
        }
    }
    return false;
}

/* ==== Widget Callbacks ======================================================================= */

static LnvResult lnv_wtlb_init_(const LnvWidgetSelf *self)
{
    LnvUiToolBarState_ *st = (LnvUiToolBarState_ *)self->state;
    LnvResult r;
    memset(st, 0, sizeof(*st));
    st->hovered_idx = -1;
    st->pressed_idx = -1;
    st->focused_idx = -1;
    /* NB8: internal listener does NOT consume any of the app's 64 listener slots. */
    r = lnv_uiev_add_internal_cmd_listener_(self->ui, lnv_wtlb_on_cmd_change_,
                                            (void *)(uintptr_t)self->node.id, &st->cmd_listener);
    if (r != LNV_OK) return r;
    return LNV_OK;
}

static void lnv_wtlb_fini_(const LnvWidgetSelf *self)
{
    LnvUiToolBarState_ *st = (LnvUiToolBarState_ *)self->state;
    if (st == NULL) return;
    if (st->cmd_listener != 0u) {
        lnv_uiev_remove_internal_cmd_listener_(self->ui, st->cmd_listener);
        st->cmd_listener = 0u;
    }
    lnv_wtlb_close_overflow_menu_(self->ui, self->node, st);
    lnv_w_text_cache_fini_(self->ui, &st->overflow_tc);
    lnv_wtlb_free_items_(self->ui, self->node, st->items, st->count, false);
    st->items = NULL;
    st->count = 0u;
}

static void lnv_wtlb_compute_item_natural_(LnvUi *ui, const LnvUiNode_ *n, LnvUiToolBarState_ *st,
                                           uint32_t idx, uint32_t mode, float icon_sz, bool vert)
{
    LnvWtbItem_ *it = &st->items[idx];
    float pad_x = LNV_WTB_PAD_X;
    float pad_y = LNV_WTB_PAD_Y;
    float w = 0.0f, h = 0.0f;
    bool has_icon;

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
        if (it->in_overflow_menu) {
            /* Keep the pre-overflow measured size while hosted in the overflow menu so overflow
               membership never depends on where the node is currently parented (rv429b B1). */
            if (cn != NULL && cn->parent.id == st->overflow_menu.id && it->has_saved_nat) {
                it->nat_main = it->saved_nat_main;
                it->nat_cross = it->saved_nat_cross;
            }
            return;
        }
        if (cn != NULL && cn->parent.id == n->self_handle.id) {
            LnvConstraints cc;
            LnvMeasureResult cm;
            cc.min_width = 0.0f;
            cc.min_height = 0.0f;
            cc.max_width = INFINITY;
            cc.max_height = INFINITY;
            cm = lnv_uilay_measure_node_ext_(ui, cn, cc);
            w = cm.size.x;
            h = cm.size.y;
            it->nat_main = vert ? h : w;
            it->nat_cross = vert ? w : h;
            it->saved_nat_main = it->nat_main;
            it->saved_nat_cross = it->nat_cross;
            it->has_saved_nat = true;
        }
        return;
    }

    lnv_wtlb_refresh_item_(ui, st, n->self_handle, it);
    has_icon = (it->cached_icon[0] != '\0');
    if (has_icon) {
        lnv_ui_icon_mark_needed_(ui, it->cached_icon);
    }

    /* NB2: if a command has no icon, display its text even in ICON_ONLY mode (no fake gear icon). */
    if (mode == LNV_TOOLBAR_DISPLAY_ICON_ONLY && has_icon) {
        w = icon_sz + pad_x * 2.0f;
        h = icon_sz + pad_y * 2.0f;
    } else {
        LnvUiTextParams_ tp;
        LnvMeasureResult tm;
        memset(&tp, 0, sizeof(tp));
        tp.text = it->cached_label;
        tp.text_len = strlen(tp.text);
        tp.max_width = INFINITY;
        tp.max_lines = 1u;
        tm = lnv_w_text_cache_measure_(ui, n, &it->label_tc, &tp);
        if (mode == LNV_TOOLBAR_DISPLAY_TEXT_ONLY || !has_icon) {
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
    bool any_menu_item = false;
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
        float ov_ext = fminf(LNV_WTB_OVERFLOW_EXT, avail_main);
        float limit = fmaxf(0.0f, avail_main - ov_ext - LNV_WTB_GAP);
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
                    if (st->items[i].kind == LNV_TOOLBAR_ITEM_COMMAND ||
                        (st->items[i].kind == LNV_TOOLBAR_ITEM_CUSTOM && !st->items[i].hide_in_overflow)) {
                        any_menu_item = true;
                    }
                }
                break;
            }
            used += step;
        }
        if (any_menu_item) {
            st->has_overflow = true;
            if (vert) {
                st->overflow_rect = lnv_rect(content_rect.x, content_rect.y + avail_main - ov_ext,
                                             avail_cross, ov_ext);
            } else if (is_rtl) {
                st->overflow_rect = lnv_rect(content_rect.x, content_rect.y,
                                             ov_ext, avail_cross);
            } else {
                st->overflow_rect = lnv_rect(content_rect.x + avail_main - ov_ext, content_rect.y,
                                             ov_ext, avail_cross);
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
        }
    } else if (spacer_count > 0u && avail_main > total_fixed) {
        extra_per_spacer = (avail_main - total_fixed) / (float)spacer_count;
    }

    /* NB17 & rv429c 2.2: when overflow menu is open, close it if empty or rebuild if set changed. */
    if (st->overflow_menu.id != 0u && lnv_uipop_is_open_(ui, st->overflow_menu)) {
        if (!st->has_overflow) {
            if (!st->close_overflow_pending) {
                st->close_overflow_pending = true;
                lnv_widget_request_timer(self, ui->has_frame ? ui->frame.time_ns : 0);
            }
        } else if (!st->sync_overflow_pending) {
            for (i = 0u; i < st->count; ++i) {
                if (st->items[i].overflowed != st->items[i].menu_overflowed) {
                    st->sync_overflow_pending = true;
                    lnv_widget_request_timer(self, ui->has_frame ? ui->frame.time_ns : 0);
                    break;
                }
            }
        }
    }

    cursor = is_rtl ? (content_rect.x + content_rect.w) : (vert ? content_rect.y : content_rect.x);
    for (i = 0u; i < st->count; ++i) {
        LnvWtbItem_ *it = &st->items[i];
        float ext = it->nat_main + (it->kind == LNV_TOOLBAR_ITEM_SPACER ? extra_per_spacer : 0.0f);
        if (it->overflowed) {
            if (it->kind == LNV_TOOLBAR_ITEM_CUSTOM && !it->in_overflow_menu && it->custom_node.id != 0u) {
                LnvUiNode_ *cn = lnv_ui_get_node_(ui, it->custom_node);
                if (cn != NULL && cn->parent.id == self->node.id &&
                    (cn->flags & LNV_UI_NODE_FLAG_HIDDEN_BY_PARENT) == 0u) {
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
        if (it->kind == LNV_TOOLBAR_ITEM_CUSTOM && !it->in_overflow_menu && it->custom_node.id != 0u) {
            LnvUiNode_ *cn = lnv_ui_get_node_(ui, it->custom_node);
            if (cn != NULL && cn->parent.id == self->node.id) {
                LnvRect cr = it->rect;
                /* NB18: vertical/cross padding so custom inputs don't touch outer border lines. */
                float cm = fminf(LNV_WTB_CROSS_MARGIN, fmaxf(0.0f, (avail_cross - 12.0f) * 0.5f));
                if (vert) {
                    cr.x += cm;
                    cr.w = fmaxf(0.0f, cr.w - cm * 2.0f);
                } else {
                    cr.y += cm;
                    cr.h = fmaxf(0.0f, cr.h - cm * 2.0f);
                }
                if ((cn->flags & LNV_UI_NODE_FLAG_HIDDEN_BY_PARENT) != 0u) {
                    cn->flags &= (uint16_t)(0xFFFFu ^ LNV_UI_NODE_FLAG_HIDDEN_BY_PARENT);
                    lnv_ui_mark_node_dirty_handle_(ui, it->custom_node,
                                                   LNV_UI_DIRTY_MEASURE | LNV_UI_DIRTY_ARRANGE |
                                                   LNV_UI_DIRTY_RENDER | LNV_UI_DIRTY_SEMANTICS);
                }
                lnv_uilay_arrange_node_ext_(ui, cn, cr, lnv_vec2(0.0f, 0.0f));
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
            LnvColor8 c_fg;
            float cm = vert ? fminf(LNV_WTB_CROSS_MARGIN, fmaxf(0.0f, (r.w - 4.0f) * 0.5f))
                            : fminf(LNV_WTB_CROSS_MARGIN, fmaxf(0.0f, (r.h - 4.0f) * 0.5f));
            LnvRect btn_r = vert ? lnv_rect(r.x + cm, r.y, fmaxf(0.0f, r.w - cm * 2.0f), r.h)
                                 : lnv_rect(r.x, r.y + cm, r.w, fmaxf(0.0f, r.h - cm * 2.0f));
            bool is_hov = ((int32_t)i == st->hovered_idx);
            bool is_prs = ((int32_t)i == st->pressed_idx);
            bool is_foc = (focus_vis && (int32_t)i == st->focused_idx);
            bool has_icon;

            lnv_wtlb_refresh_item_(ui, st, self->node, it);
            has_icon = (it->cached_icon[0] != '\0');
            c_fg = it->cached_enabled ? fg : fg_dis;

            if (it->cached_checked) {
                LnvStroke bs;
                lnv_canvas_fill_rounded_rect(canvas, btn_r, rad, &p_accent_bg);
                memset(&bs, 0, sizeof(bs));
                bs.width = 1.0f;
                bs.align = LNV_STROKE_INSIDE;
                lnv_canvas_stroke_rounded_rect(canvas, btn_r, rad, &bs, &p_accent);
            } else if (it->cached_enabled && is_prs) {
                lnv_canvas_fill_rounded_rect(canvas, btn_r, rad, &p_press);
            } else if (it->cached_enabled && is_hov) {
                lnv_canvas_fill_rounded_rect(canvas, btn_r, rad, &p_hover);
            }

            if (mode == LNV_TOOLBAR_DISPLAY_ICON_ONLY && has_icon) {
                LnvRect ib = lnv_rect(r.x + (r.w - icon_sz) * 0.5f, r.y + (r.h - icon_sz) * 0.5f, icon_sz, icon_sz);
                lnv_ui_icon_draw_(ui, canvas, it->cached_icon, ib, it->cached_checked ? accent : c_fg);
            } else if (mode == LNV_TOOLBAR_DISPLAY_TEXT_ONLY || !has_icon) {
                LnvUiTextParams_ tp;
                memset(&tp, 0, sizeof(tp));
                tp.text = it->cached_label;
                tp.text_len = strlen(tp.text);
                tp.max_width = fmaxf(4.0f, r.w - 4.0f);
                tp.max_lines = 1u;
                tp.overflow = 1u;
                tp.align = 3u; /* LNV_TEXT_ALIGN_LEFT: keep glyphs anchored left before manual centering (RTL safe). */
                (void)lnv_w_text_cache_measure_(ui, n, &it->label_tc, &tp);
                if (it->label_tc.valid) {
                    lnv_w_text_cache_draw_(ui, canvas, &it->label_tc,
                                           lnv_vec2(r.x + (r.w - it->label_tc.measured_w) * 0.5f,
                                                    r.y + (r.h - it->label_tc.measured_h) * 0.5f),
                                           r, true, c_fg);
                }
            } else if (mode == LNV_TOOLBAR_DISPLAY_ICON_TEXT_BESIDE) {
                bool is_rtl = (n->layout_cache.direction == 2u);
                float ix = is_rtl ? (r.x + r.w - LNV_WTB_PAD_X - icon_sz) : (r.x + LNV_WTB_PAD_X);
                float iy = r.y + (r.h - icon_sz) * 0.5f;
                LnvUiTextParams_ tp;
                lnv_ui_icon_draw_(ui, canvas, it->cached_icon, lnv_rect(ix, iy, icon_sz, icon_sz),
                                  it->cached_checked ? accent : c_fg);
                memset(&tp, 0, sizeof(tp));
                tp.text = it->cached_label;
                tp.text_len = strlen(tp.text);
                tp.max_width = fmaxf(4.0f, r.w - LNV_WTB_PAD_X * 2.0f - icon_sz - LNV_WTB_LABEL_GAP);
                tp.max_lines = 1u;
                tp.overflow = 1u;
                (void)lnv_w_text_cache_measure_(ui, n, &it->label_tc, &tp);
                if (it->label_tc.valid) {
                    float tx = is_rtl ? (ix - LNV_WTB_LABEL_GAP - it->label_tc.measured_w)
                                      : (ix + icon_sz + LNV_WTB_LABEL_GAP);
                    lnv_w_text_cache_draw_(ui, canvas, &it->label_tc,
                                           lnv_vec2(tx, r.y + (r.h - it->label_tc.measured_h) * 0.5f),
                                           r, true, c_fg);
                }
            } else { /* ICON_TEXT_BELOW */
                LnvUiTextParams_ tp;
                float iy = r.y + LNV_WTB_PAD_Y;
                lnv_ui_icon_draw_(ui, canvas, it->cached_icon,
                                  lnv_rect(r.x + (r.w - icon_sz) * 0.5f, iy, icon_sz, icon_sz),
                                  it->cached_checked ? accent : c_fg);
                memset(&tp, 0, sizeof(tp));
                tp.text = it->cached_label;
                tp.text_len = strlen(tp.text);
                tp.max_width = fmaxf(4.0f, r.w - 4.0f);
                tp.max_lines = 1u;
                tp.overflow = 1u;
                tp.align = 3u; /* LNV_TEXT_ALIGN_LEFT: keep glyphs anchored left before manual centering (RTL safe). */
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
        LnvWtbItem_ *it = &st->items[idx];
        lnv_wtlb_refresh_item_(ui, st, tb_node, it);
        if (it->cached_enabled && it->cached_cmd.id != 0u) {
            (void)lnv_ui_command_execute(ui, it->cached_cmd);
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

    if (event->type == LNV_UI_EVENT_TIMER) {
        if (st->close_overflow_pending) {
            st->close_overflow_pending = false;
            st->sync_overflow_pending = false;
            if (!st->has_overflow) {
                lnv_wtlb_close_overflow_menu_(ui, self->node, st);
            }
            return true;
        }
        if (st->sync_overflow_pending) {
            st->sync_overflow_pending = false;
            if (st->overflow_menu.id != 0u && lnv_uipop_is_open_(ui, st->overflow_menu)) {
                LnvNode saved_scope = st->overflow_scope;
                lnv_wtlb_close_overflow_menu_(ui, self->node, st);
                n = lnv_ui_get_node_(ui, self->node);
                if (n != NULL && n->widget_id == LNV_WIDGET_TOOL_BAR && n->widget_state != NULL) {
                    st = (LnvUiToolBarState_ *)n->widget_state;
                    if (st->has_overflow && st->overflow_menu.id == 0u) {
                        (void)lnv_wtlb_open_overflow_menu_with_scope_(ui, self->node, st, saved_scope, true);
                    }
                }
            }
            return true;
        }
        return false;
    }

    if (event->type == LNV_UI_EVENT_FOCUS_GAINED) {
        /* NB3: keep previous_focus when arriving from a child of this ToolBar or from another ToolBar. */
        if (ui->last_focused_node.id != 0u && ui->last_focused_node.id != self->node.id) {
            LnvNode anc = ui->last_focused_node;
            uint32_t guard = 0u;
            bool from_self_child = false;
            LnvNode other_tb;
            other_tb.id = 0u;
            while (anc.id != 0u && guard++ <= LNV_UI_MAX_DEPTH + 1u) {
                const LnvUiNode_ *an = lnv_ui_get_node_(ui, anc);
                if (an == NULL) break;
                if (anc.id == self->node.id) {
                    from_self_child = true;
                    break;
                }
                if (other_tb.id == 0u && an->widget_id == LNV_WIDGET_TOOL_BAR && anc.id != self->node.id) {
                    other_tb = anc;
                }
                anc = an->parent;
            }
            if (!from_self_child) {
                if (other_tb.id != 0u) {
                    const LnvUiNode_ *otn = lnv_ui_get_node_(ui, other_tb);
                    const LnvUiToolBarState_ *ost =
                        (otn != NULL) ? (const LnvUiToolBarState_ *)otn->widget_state : NULL;
                    if (ost != NULL && ost->has_previous_focus && ost->previous_focus.id != self->node.id &&
                        lnv_ui_get_node_(ui, ost->previous_focus) != NULL) {
                        st->previous_focus = ost->previous_focus;
                        st->has_previous_focus = true;
                    }
                } else {
                    st->previous_focus = ui->last_focused_node;
                    st->has_previous_focus = true;
                }
            }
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

    if (event->type == LNV_UI_EVENT_POINTER_CANCEL) {
        st->pressed_idx = -1;
        st->overflow_reclick_suppress = false;
        lnv_ui_mark_node_dirty_handle_(ui, self->node, LNV_UI_DIRTY_RENDER);
        return false;
    }

    /* RFC-0028 §3.1: mouse click MUST NOT steal keyboard focus from the active editor;
     * B4: only primary (left) button activates commands. */
    if (event->type == LNV_UI_EVENT_POINTER_DOWN) {
        int32_t hit;
        if (event->input == NULL || event->input->u.pointer.button != LNV_BUTTON_LEFT) return false;
        hit = lnv_wtlb_hit_item_(st, event->position);
        if (hit == -2 && ui->popup_dismiss_anchor.id == self->node.id) {
            /* NB1: the light-dismiss press just closed our overflow menu; suppress reopen on release. */
            st->overflow_reclick_suppress = true;
            return true;
        }
        st->overflow_reclick_suppress = false;
        if (hit != -1) {
            st->pressed_idx = hit;
            lnv_ui_mark_node_dirty_handle_(ui, self->node, LNV_UI_DIRTY_RENDER);
            return true;
        }
        return false;
    }

    if (event->type == LNV_UI_EVENT_POINTER_UP) {
        int32_t was = st->pressed_idx;
        int32_t hit;
        if (event->input == NULL || event->input->u.pointer.button != LNV_BUTTON_LEFT) return false;
        if (st->overflow_reclick_suppress) {
            st->overflow_reclick_suppress = false;
            st->pressed_idx = -1;
            return true;
        }
        hit = lnv_wtlb_hit_item_(st, event->position);
        st->pressed_idx = -1;
        lnv_ui_mark_node_dirty_handle_(ui, self->node, LNV_UI_DIRTY_RENDER);
        if (was != -1 && was == hit) {
            return lnv_wtlb_activate_idx_(ui, self->node, st, hit);
        }
        return false;
    }

    /* B5: only handle keyboard navigation when the ToolBar itself is the target (not a custom child).
     * NB15: ignore chords with CTRL/ALT/SUPER so global shortcuts are never swallowed. */
    if (event->type == LNV_UI_EVENT_KEY_DOWN && event->input != NULL && event->target.id == self->node.id) {
        LnvKey k = event->input->u.key.key;
        LnvKeyMods mods = event->input->u.key.mods;
        bool is_rtl = (!st->is_vertical && n->layout_cache.direction == 2u);
        LnvKey prev_k = st->is_vertical ? LNV_KEY_UP : (is_rtl ? LNV_KEY_RIGHT : LNV_KEY_LEFT);
        LnvKey next_k = st->is_vertical ? LNV_KEY_DOWN : (is_rtl ? LNV_KEY_LEFT : LNV_KEY_RIGHT);

        if ((mods & (LNV_MOD_CTRL | LNV_MOD_ALT | LNV_MOD_SUPER)) != 0u) return false;

        if (k == next_k) {
            st->focused_idx = lnv_wtlb_step_focus_(ui, st, self->node, st->focused_idx, +1);
            lnv_ui_mark_node_dirty_handle_(ui, self->node, LNV_UI_DIRTY_RENDER | LNV_UI_DIRTY_SEMANTICS);
            lnv_uisem_notify_focus_(ui);
            return true;
        }
        if (k == prev_k) {
            st->focused_idx = lnv_wtlb_step_focus_(ui, st, self->node, st->focused_idx, -1);
            lnv_ui_mark_node_dirty_handle_(ui, self->node, LNV_UI_DIRTY_RENDER | LNV_UI_DIRTY_SEMANTICS);
            lnv_uisem_notify_focus_(ui);
            return true;
        }
        if (k == LNV_KEY_HOME) {
            st->focused_idx = lnv_wtlb_first_navigable_(ui, st, self->node, false);
            lnv_ui_mark_node_dirty_handle_(ui, self->node, LNV_UI_DIRTY_RENDER | LNV_UI_DIRTY_SEMANTICS);
            lnv_uisem_notify_focus_(ui);
            return true;
        }
        if (k == LNV_KEY_END) {
            st->focused_idx = lnv_wtlb_first_navigable_(ui, st, self->node, true);
            lnv_ui_mark_node_dirty_handle_(ui, self->node, LNV_UI_DIRTY_RENDER | LNV_UI_DIRTY_SEMANTICS);
            lnv_uisem_notify_focus_(ui);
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
        LnvWtbItem_ *it;
        LnvRect wb = lnv_node_window_bounds(ui, self->node);
        if (idx >= st->count || st->items[idx].overflowed || st->items[idx].kind != LNV_TOOLBAR_ITEM_COMMAND) {
            return LNV_ERR_NOT_FOUND;
        }
        it = &st->items[idx];
        lnv_wtlb_refresh_item_(ui, st, self->node, it);
        io_info->base.role = LNV_ROLE_BUTTON;
        io_info->base.name = it->cached_label;
        io_info->base.description = (it->tooltip_buf[0] != '\0') ? it->tooltip_buf : NULL;
        io_info->bounds_dip = lnv_rect(wb.x + it->rect.x,
                                       wb.y + it->rect.y,
                                       it->rect.w, it->rect.h);
        io_info->base.states = LNV_SEM_STATE_FOCUSABLE;
        if (!it->cached_enabled) io_info->base.states |= LNV_SEM_STATE_DISABLED;
        if (it->cached_checked) io_info->base.states |= LNV_SEM_STATE_CHECKED;
        if ((n->states & LNV_STATE_FOCUSED) != 0u && st->focused_idx == (int32_t)idx) {
            io_info->base.states |= LNV_SEM_STATE_FOCUSED;
        }
        io_info->base.actions = LNV_SEM_ACTION_FOCUS | (it->cached_enabled ? LNV_SEM_ACTION_CLICK : 0u);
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
        lnv_uisem_notify_focus_(ui);
        return lnv_node_focus(ui, self->node, LNV_FOCUS_PROGRAM);
    }
    if (action == LNV_SEM_ACTION_CLICK) {
        return lnv_wtlb_activate_idx_(ui, self->node, st, idx) ? LNV_OK : LNV_ERR_PRECONDITION;
    }
    return LNV_ERR_UNSUPPORTED;
}

static uint32_t lnv_wtlb_sem_focused_sub_(const LnvWidgetSelf *self)
{
    const LnvUiToolBarState_ *st = (const LnvUiToolBarState_ *)self->state;
    if (st == NULL) return 0u;
    if (st->focused_idx == -2 && st->has_overflow) return LNV_TOOLBAR_MAX_ITEMS + 1u;
    if (st->focused_idx >= 0 && (uint32_t)st->focused_idx < st->count &&
        !st->items[st->focused_idx].overflowed &&
        st->items[st->focused_idx].kind == LNV_TOOLBAR_ITEM_COMMAND) {
        return (uint32_t)st->focused_idx + 1u;
    }
    return 0u;
}

static uint32_t lnv_wtlb_sem_hit_test_sub_(const LnvWidgetSelf *self, LnvVec2 local_pt)
{
    const LnvUiToolBarState_ *st = (const LnvUiToolBarState_ *)self->state;
    int32_t hit;
    if (st == NULL) return 0u;
    hit = lnv_wtlb_hit_item_(st, local_pt);
    if (hit == -2) return LNV_TOOLBAR_MAX_ITEMS + 1u;
    if (hit >= 0) return (uint32_t)hit + 1u;
    return 0u;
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
    lnv_wtlb_sem_focused_sub_,
    lnv_wtlb_sem_hit_test_sub_,
    NULL, NULL, NULL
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
    uint32_t i, j, tb_depth, appended = 0u;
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
    tb_depth = lnv_wtlb_node_depth_(ui, tool_bar);

    if (count > 0u) {
        staging = (LnvWtbItem_ *)lnv_alloc(ui->alloc, (size_t)count * sizeof(LnvWtbItem_), LNV_ALIGNOF(LnvWtbItem_));
        if (staging == NULL) return LNV_ERR_OUT_OF_MEMORY;
        memset(staging, 0, (size_t)count * sizeof(LnvWtbItem_));
    }

    for (i = 0u; i < count; ++i) {
        const LnvToolBarItemDesc *d = &items[i];
        if (d->flags != 0u || d->reserved0 != 0u || d->reserved1 != 0u || d->kind > LNV_TOOLBAR_ITEM_CUSTOM) {
            lnv_wtlb_free_items_(ui, tool_bar, staging, count, false);
            return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "lnv_tool_bar_set_items: invalid item flags or kind");
        }
        staging[i].kind = d->kind;
        staging[i].hide_in_overflow = d->hide_in_overflow;
        if (d->kind == LNV_TOOLBAR_ITEM_COMMAND) {
            if (d->command_name == NULL ||
                !lnv_uiev_clean_str_ok_(d->command_name, 1u, LNV_UI_MAX_COMMAND_STR_BYTES)) {
                lnv_wtlb_free_items_(ui, tool_bar, staging, count, false);
                return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "lnv_tool_bar_set_items: invalid command_name");
            }
            staging[i].command_name_len = strlen(d->command_name);
            staging[i].command_name = lnv_uival_strdup_(ui->alloc, d->command_name, staging[i].command_name_len);
            if (staging[i].command_name == NULL) {
                lnv_wtlb_free_items_(ui, tool_bar, staging, count, false);
                return LNV_ERR_OUT_OF_MEMORY;
            }
            if (d->tooltip_utf8 != NULL && d->tooltip_utf8[0] != '\0') {
                if (!lnv_uiev_clean_str_ok_(d->tooltip_utf8, 1u, 256u)) {
                    lnv_wtlb_free_items_(ui, tool_bar, staging, count, false);
                    return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "lnv_tool_bar_set_items: invalid tooltip_utf8");
                }
                staging[i].tooltip_len = strlen(d->tooltip_utf8);
                staging[i].tooltip = lnv_uival_strdup_(ui->alloc, d->tooltip_utf8, staging[i].tooltip_len);
                if (staging[i].tooltip == NULL) {
                    lnv_wtlb_free_items_(ui, tool_bar, staging, count, false);
                    return LNV_ERR_OUT_OF_MEMORY;
                }
            }
        } else if (d->kind == LNV_TOOLBAR_ITEM_CUSTOM) {
            LnvUiNode_ *cn = lnv_ui_get_node_(ui, d->custom_node);
            uint32_t sub_h;
            if (cn == NULL || cn->parent.id != 0u || cn->self_handle.id == ui->root.id ||
                cn->self_handle.id == tool_bar.id) {
                lnv_wtlb_free_items_(ui, tool_bar, staging, count, false);
                return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT,
                                    "lnv_tool_bar_set_items: custom_node must be a live detached node");
            }
            /* B7: reject ancestor cycle (even when detached) and subtree depth overflow. */
            if (lnv_uiev_is_ancestor_ext_(ui, d->custom_node, tool_bar)) {
                lnv_wtlb_free_items_(ui, tool_bar, staging, count, false);
                return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT,
                                    "lnv_tool_bar_set_items: custom_node is an ancestor of ToolBar");
            }
            sub_h = lnv_wtlb_subtree_height_(ui, d->custom_node);
            if (tb_depth + 1u + sub_h > LNV_UI_MAX_DEPTH) {
                lnv_wtlb_free_items_(ui, tool_bar, staging, count, false);
                return lnv_ui_fail_(ui, LNV_ERR_LIMIT_EXCEEDED,
                                    "lnv_tool_bar_set_items: custom_node subtree exceeds max depth");
            }
            for (j = 0u; j < i; ++j) {
                if (staging[j].custom_node.id == d->custom_node.id) {
                    lnv_wtlb_free_items_(ui, tool_bar, staging, count, false);
                    return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT,
                                        "lnv_tool_bar_set_items: duplicate custom_node");
                }
            }
            staging[i].custom_node = d->custom_node;
        }
    }

    /* B7 atomic commit: append all new custom nodes BEFORE freeing/destroying old items;
     * on any append failure, detach newly appended nodes and leave old items untouched. */
    for (i = 0u; i < count; ++i) {
        if (staging[i].kind == LNV_TOOLBAR_ITEM_CUSTOM && staging[i].custom_node.id != 0u) {
            r = lnv_node_append(ui, tool_bar, staging[i].custom_node);
            if (r != LNV_OK) {
                for (j = 0u; j < appended; ++j) {
                    if (staging[j].kind == LNV_TOOLBAR_ITEM_CUSTOM && staging[j].custom_node.id != 0u) {
                        (void)lnv_node_detach(ui, staging[j].custom_node);
                    }
                }
                lnv_wtlb_free_items_(ui, tool_bar, staging, count, false);
                return r;
            }
        }
        appended++;
    }

    {
        LnvWtbItem_ *old_items;
        uint32_t old_count;
        lnv_wtlb_close_overflow_menu_(ui, tool_bar, st);
        tn = lnv_ui_get_node_(ui, tool_bar);
        if (tn == NULL || tn->widget_state == NULL) {
            lnv_wtlb_free_items_(ui, tool_bar, staging, count, false);
            return LNV_OK;
        }
        st = (LnvUiToolBarState_ *)tn->widget_state;
        old_items = st->items;
        old_count = st->count;
        st->items = staging;
        st->count = count;
        st->hovered_idx = -1;
        st->pressed_idx = -1;
        st->focused_idx = -1;
        lnv_wtlb_free_items_(ui, tool_bar, old_items, old_count, true);
    }
    if (lnv_ui_get_node_(ui, tool_bar) != NULL) {
        lnv_ui_mark_node_dirty_handle_(ui, tool_bar,
                                       LNV_UI_DIRTY_MEASURE | LNV_UI_DIRTY_ARRANGE |
                                       LNV_UI_DIRTY_RENDER | LNV_UI_DIRTY_SEMANTICS);
    }
    return LNV_OK;
}
