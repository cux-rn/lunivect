/*
 * Lunivect UI - In-window MenuBar widget bound to LnvMenuModel (RFC-0028 §2.3, T5-WB-02).
 * SPDX-License-Identifier: MIT
 */
#include "widget_common.h"
#include "../ui_menu_model_internal.h"
#include "lunivect/ui_workbench.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#define LNV_WMB_HEIGHT     28.0f
#define LNV_WMB_ITEM_PAD_X 10.0f
#define LNV_WMB_MAX_TOP    LNV_MENU_MODEL_MAX_TOP_MENUS

typedef struct LnvWmbTopItem_ {
    uint32_t model_idx;
    char label[LNV_MENU_MODEL_MAX_LABEL_BYTES + 1u];
    size_t label_len;
    unsigned char mnemonic;       /* lowercase ASCII, 0 if none */
    size_t mnem_byte_start;
    size_t mnem_byte_len;
    LnvRect rect;
    LnvUiTextCache_ tc;
} LnvWmbTopItem_;

typedef struct LnvWmbDropAction_ {
    uint32_t role;
    char command_name[LNV_UI_MAX_COMMAND_STR_BYTES + 1u];
    size_t command_name_len;
    LnvNode owner_bar;
    LnvNode menu_item;
    LnvSubscription click_sub;
    struct LnvUiMenuBarState_ *bar_state;
} LnvWmbDropAction_;

typedef struct LnvUiMenuBarState_ {
    LnvNode self_handle;
    LnvUi *ui;
    const LnvMenuModel *model;
    LnvMenuModelObsId_ model_obs_id;
    LnvCommandListenerId cmd_listener;
    LnvWmbTopItem_ tops[LNV_WMB_MAX_TOP];
    uint32_t top_count;
    int32_t hovered_idx;
    int32_t active_idx;
    int32_t open_idx;
    bool active;
    bool left_alt_armed;
    bool right_alt_down;
    bool alt_held;
    bool hidden_for_native_menu;
    bool restoring_focus;
    LnvNode previous_focus;
    LnvNode open_menu;
    LnvNode sub_root;
    LnvSubscription root_key_down_sub;
    LnvSubscription root_key_up_sub;
    LnvWmbDropAction_ *drop_actions;
    uint32_t drop_action_count;
    uint32_t drop_action_cap;
    LnvNode *all_menus;
    uint32_t all_menu_count;
    uint32_t all_menu_cap;
} LnvUiMenuBarState_;

static LnvMenuPlatformMask lnv_wmb_current_platform_(void)
{
#if defined(_WIN32)
    return LNV_MENU_PLAT_WINDOWS;
#elif defined(__APPLE__)
    return LNV_MENU_PLAT_MACOS;
#else
    return LNV_MENU_PLAT_LINUX;
#endif
}

static unsigned char lnv_wmb_lower_(unsigned char c)
{
    return (c >= 'A' && c <= 'Z') ? (unsigned char)(c + ('a' - 'A')) : c;
}

static void lnv_wmb_parse_mnemonic_(const char *raw, size_t raw_len,
                                    char out[LNV_MENU_MODEL_MAX_LABEL_BYTES + 1u],
                                    size_t *out_len, unsigned char *out_mnem,
                                    size_t *out_mstart, size_t *out_mlen)
{
    size_t i = 0u, w = 0u;
    unsigned char mnem = 0u;
    size_t ms = 0u, ml = 0u;
    while (i < raw_len && w < LNV_MENU_MODEL_MAX_LABEL_BYTES) {
        if (raw[i] == '&' && i + 1u < raw_len) {
            if (raw[i + 1u] == '&') {
                out[w++] = '&';
                i += 2u;
                continue;
            }
            if (mnem == 0u) {
                unsigned char c = (unsigned char)raw[i + 1u];
                mnem = lnv_wmb_lower_(c);
                ms = w;
                ml = 1u;
                if (c >= 0xC0u) {
                    size_t k = 1u;
                    while (i + 1u + k < raw_len && (((unsigned char)raw[i + 1u + k]) & 0xC0u) == 0x80u) {
                        k++;
                    }
                    ml = k;
                }
            }
            i++;
            continue;
        }
        out[w++] = raw[i++];
    }
    out[w] = '\0';
    *out_len = w;
    if (out_mnem != NULL) *out_mnem = mnem;
    if (out_mstart != NULL) *out_mstart = ms;
    if (out_mlen != NULL) *out_mlen = ml;
}

static bool lnv_wmb_is_macos_only_role_(const LnvMenuModelNode_ *n)
{
    return (n->command_name == NULL || n->command_name[0] == '\0') &&
           (n->role == 3u /* HIDE */ || n->role == 4u /* HIDE_OTHERS */ ||
            n->role == 5u /* SHOW_ALL */ || n->role == 16u /* SERVICES */);
}

static bool lnv_wmb_visible_on_platform_(const LnvMenuModelNode_ *n)
{
    if (n->platform_mask != 0u && (n->platform_mask & lnv_wmb_current_platform_()) == 0u) {
        return false;
    }
    if (lnv_wmb_is_macos_only_role_(n)) return false;
    return true;
}

static bool lnv_wmb_is_menu_bar_(const LnvUiNode_ *n)
{
    return n != NULL && n->widget_id == LNV_WIDGET_MENU_BAR && n->widget_state != NULL;
}

static uint32_t lnv_wmb_enum_prop_(const LnvUi *ui, const LnvUiNode_ *n, LnvPropId pid, uint32_t def_v)
{
    const LnvUiPropEntry_ *pe = lnv_uireg_prop_by_id_(ui, pid);
    LnvValue v;
    if (pe == NULL || !lnv_uiprop_is_applicable_(ui, n, pe)) return def_v;
    (void)lnv_uiprop_eval_(ui, n, pe, &v);
    if (v.type == LNV_VALUE_ENUM) return v.u.bits;
    if (v.type == LNV_VALUE_INT32 && v.u.i >= 0) return (uint32_t)v.u.i;
    return def_v;
}

static bool lnv_wmb_bool_prop_(const LnvUi *ui, const LnvUiNode_ *n, LnvPropId pid, bool def_v)
{
    const LnvUiPropEntry_ *pe = lnv_uireg_prop_by_id_(ui, pid);
    LnvValue v;
    if (pe == NULL || !lnv_uiprop_is_applicable_(ui, n, pe)) return def_v;
    (void)lnv_uiprop_eval_(ui, n, pe, &v);
    if (v.type == LNV_VALUE_BOOL) return v.u.b;
    return def_v;
}

static bool lnv_wmb_is_hidden_(const LnvUi *ui, const LnvUiNode_ *n, const LnvUiMenuBarState_ *st)
{
    return st->hidden_for_native_menu && lnv_wmb_bool_prop_(ui, n, LNV_PROP_AUTO_HIDE_ON_NATIVE_APP_MENU, true);
}

static void lnv_wmb_free_dropdown_data_(LnvUi *ui, LnvUiMenuBarState_ *st)
{
    uint32_t i;
    if (st->open_menu.id != 0u && lnv_ui_get_node_(ui, st->open_menu) != NULL) {
        lnv_menu_close(ui, st->open_menu);
    }
    st->open_menu.id = 0u;
    if (st->all_menus != NULL) {
        for (i = 0u; i < st->all_menu_count; ++i) {
            if (st->all_menus[i].id != 0u && lnv_ui_get_node_(ui, st->all_menus[i]) != NULL) {
                lnv_node_destroy(ui, st->all_menus[i]);
            }
        }
        lnv_free(ui->alloc, st->all_menus, (size_t)st->all_menu_cap * sizeof(LnvNode), LNV_ALIGNOF(LnvNode));
        st->all_menus = NULL;
    }
    st->all_menu_count = 0u;
    st->all_menu_cap = 0u;
    if (st->drop_actions != NULL) {
        lnv_free(ui->alloc, st->drop_actions, (size_t)st->drop_action_cap * sizeof(LnvWmbDropAction_),
                 LNV_ALIGNOF(LnvWmbDropAction_));
        st->drop_actions = NULL;
    }
    st->drop_action_count = 0u;
    st->drop_action_cap = 0u;
    st->open_idx = -1;
}

static void lnv_wmb_restore_focus_(LnvUi *ui, LnvUiMenuBarState_ *st)
{
    LnvNode prev = st->previous_focus;
    if (st->restoring_focus) return;
    st->restoring_focus = true;
    st->previous_focus.id = 0u;
    if (prev.id != 0u && lnv_ui_get_node_(ui, prev) != NULL) {
        (void)lnv_node_focus(ui, prev, LNV_FOCUS_PROGRAM);
    }
    st->restoring_focus = false;
}

static void lnv_wmb_deactivate_(LnvUi *ui, LnvUiMenuBarState_ *st, bool restore_focus)
{
    lnv_wmb_free_dropdown_data_(ui, st);
    st->active = false;
    st->active_idx = -1;
    st->left_alt_armed = false;
    if (restore_focus) {
        lnv_wmb_restore_focus_(ui, st);
    }
    lnv_ui_mark_node_dirty_handle_(ui, st->self_handle, LNV_UI_DIRTY_RENDER | LNV_UI_DIRTY_SEMANTICS);
}

static void lnv_wmb_rebuild_tops_(LnvUi *ui, LnvUiMenuBarState_ *st)
{
    uint32_t i, count = 0u;
    const LnvMenuModelNode_ *nodes = lnv_menu_model_top_menus_(st->model, &count);
    for (i = 0u; i < st->top_count; ++i) {
        lnv_w_text_cache_fini_(ui, &st->tops[i].tc);
    }
    st->top_count = 0u;
    for (i = 0u; i < count && st->top_count < LNV_WMB_MAX_TOP; ++i) {
        LnvWmbTopItem_ *t;
        if (!lnv_wmb_visible_on_platform_(&nodes[i])) continue;
        if (nodes[i].kind != LNV_MENU_MODEL_SUBMENU || nodes[i].label_utf8 == NULL) continue;
        t = &st->tops[st->top_count++];
        memset(t, 0, sizeof(*t));
        t->model_idx = i;
        lnv_wmb_parse_mnemonic_(nodes[i].label_utf8, nodes[i].label_len,
                                t->label, &t->label_len, &t->mnemonic,
                                &t->mnem_byte_start, &t->mnem_byte_len);
    }
    if (st->hovered_idx >= (int32_t)st->top_count) st->hovered_idx = -1;
    if (st->active_idx >= (int32_t)st->top_count) st->active_idx = -1;
}

static const char *lnv_wmb_edit_role_label_(uint32_t role)
{
    switch (role) {
    case 7u:  return "Undo";
    case 8u:  return "Redo";
    case 9u:  return "Cut";
    case 10u: return "Copy";
    case 11u: return "Paste";
    case 12u: return "Select All";
    default:  return NULL;
    }
}

static LnvKey lnv_wmb_edit_role_key_(uint32_t role)
{
    switch (role) {
    case 7u:  return (LnvKey)'z'; /* UNDO */
    case 8u:  return (LnvKey)'y'; /* REDO */
    case 9u:  return (LnvKey)'x'; /* CUT */
    case 10u: return (LnvKey)'c'; /* COPY */
    case 11u: return (LnvKey)'v'; /* PASTE */
    case 12u: return (LnvKey)'a'; /* SELECT_ALL */
    default:  return LNV_KEY_UNKNOWN;
    }
}

static void lnv_wmb_drop_click_cb_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    LnvWmbDropAction_ *da = (LnvWmbDropAction_ *)user;
    LnvUiMenuBarState_ *st;
    uint32_t role;
    char cmd_buf[LNV_UI_MAX_COMMAND_STR_BYTES + 1u];
    size_t cmd_len;
    LnvNode prev_focus;
    LnvKey edit_key;
    LNV_UNUSED(ev);
    if (da == NULL || da->bar_state == NULL) return;
    st = da->bar_state;
    role = da->role;
    cmd_len = da->command_name_len;
    if (cmd_len > 0u) memcpy(cmd_buf, da->command_name, cmd_len + 1u);
    else cmd_buf[0] = '\0';
    prev_focus = st->previous_focus;

    /* Close dropdown & restore previous_focus BEFORE executing command (RFC-0028 §2.2). */
    lnv_wmb_deactivate_(ui, st, true);

    /* Standard edit roles go to previous_focus TextField/TextArea first (RFC-0028 §2.3). */
    edit_key = lnv_wmb_edit_role_key_(role);
    if (edit_key != LNV_KEY_UNKNOWN && prev_focus.id != 0u) {
        const LnvUiNode_ *pn = lnv_ui_get_node_(ui, prev_focus);
        if (pn != NULL &&
            (pn->widget_id == LNV_WIDGET_TEXT_FIELD || pn->widget_id == LNV_WIDGET_TEXT_AREA)) {
            LnvEvent kev;
            memset(&kev, 0, sizeof(kev));
            kev.type = LNV_EVENT_KEY_DOWN;
            kev.u.key.key = edit_key;
            kev.u.key.mods = LNV_MOD_PRIMARY;
            (void)lnv_ui_push_event(ui, &kev);
            return;
        }
    }

    if (cmd_len > 0u) {
        LnvCommand cmd = {0u};
        LnvNode scope = (prev_focus.id != 0u && lnv_ui_get_node_(ui, prev_focus) != NULL)
                            ? prev_focus
                            : (LnvNode){0u};
        if (lnv_ui_find_command(ui, cmd_buf, scope, &cmd) == LNV_OK && cmd.id != 0u) {
            (void)lnv_ui_command_execute(ui, cmd);
        }
    }
}

static LnvResult lnv_wmb_track_menu_(LnvUi *ui, LnvUiMenuBarState_ *st, LnvNode menu)
{
    if (st->all_menu_count == st->all_menu_cap) {
        uint32_t nc = (st->all_menu_cap == 0u) ? 4u : (st->all_menu_cap * 2u);
        LnvNode *nb = (LnvNode *)lnv_alloc(ui->alloc, (size_t)nc * sizeof(LnvNode), LNV_ALIGNOF(LnvNode));
        if (nb == NULL) return LNV_ERR_OUT_OF_MEMORY;
        if (st->all_menus != NULL && st->all_menu_count > 0u) {
            memcpy(nb, st->all_menus, (size_t)st->all_menu_count * sizeof(LnvNode));
            lnv_free(ui->alloc, st->all_menus, (size_t)st->all_menu_cap * sizeof(LnvNode), LNV_ALIGNOF(LnvNode));
        }
        st->all_menus = nb;
        st->all_menu_cap = nc;
    }
    st->all_menus[st->all_menu_count++] = menu;
    return LNV_OK;
}

static LnvResult lnv_wmb_populate_menu_(LnvUi *ui, LnvUiMenuBarState_ *st, LnvNode menu,
                                        const LnvMenuModelNode_ *items, uint32_t count)
{
    uint32_t i;
    bool prev_was_sep = true;
    uint32_t added = 0u;
    LnvNode last_sep = {0u};

    for (i = 0u; i < count; ++i) {
        const LnvMenuModelNode_ *mn = &items[i];
        if (!lnv_wmb_visible_on_platform_(mn)) continue;

        if (mn->kind == LNV_MENU_MODEL_SEPARATOR) {
            LnvNode sep = {0u};
            if (prev_was_sep) continue; /* collapse leading / consecutive separators */
            if (lnv_node_create(ui, LNV_WIDGET_MENU_SEPARATOR, &sep) != LNV_OK) continue;
            if (lnv_node_append(ui, menu, sep) != LNV_OK) {
                lnv_node_destroy(ui, sep);
                continue;
            }
            prev_was_sep = true;
            last_sep = sep;
            added++;
        } else if (mn->kind == LNV_MENU_MODEL_COMMAND) {
            LnvNode mi = {0u};
            LnvCommand cmd = {0u};
            LnvCommandInfo info = lnv_command_info_default();
            char clean_lbl[LNV_MENU_MODEL_MAX_LABEL_BYTES + 1u];
            size_t clen = 0u;
            const char *raw_lbl = mn->label_utf8;
            bool enabled = true;
            LnvNode scope = (st->previous_focus.id != 0u && lnv_ui_get_node_(ui, st->previous_focus) != NULL)
                                ? st->previous_focus
                                : (LnvNode){0u};
            if (mn->command_name != NULL && mn->command_name[0] != '\0') {
                if (lnv_ui_find_command(ui, mn->command_name, scope, &cmd) == LNV_OK &&
                    cmd.id != 0u && lnv_ui_command_get_info(ui, cmd, &info) == LNV_OK) {
                    if (raw_lbl == NULL || raw_lbl[0] == '\0') raw_lbl = info.label;
                    enabled = info.enabled;
                } else {
                    enabled = (lnv_wmb_edit_role_key_(mn->role) != LNV_KEY_UNKNOWN);
                }
            }
            if (raw_lbl == NULL || raw_lbl[0] == '\0') {
                raw_lbl = lnv_wmb_edit_role_label_(mn->role);
            }
            if (raw_lbl == NULL) raw_lbl = (mn->command_name != NULL) ? mn->command_name : "";
            lnv_wmb_parse_mnemonic_(raw_lbl, strlen(raw_lbl), clean_lbl, &clen, NULL, NULL, NULL);
            if (lnv_node_create(ui, LNV_WIDGET_MENU_ITEM, &mi) != LNV_OK) continue;
            (void)lnv_node_set_string(ui, mi, LNV_PROP_TEXT, clean_lbl);
            if (cmd.id != 0u) {
                LnvValue cv;
                memset(&cv, 0, sizeof(cv));
                cv.type = LNV_VALUE_COMMAND;
                cv.u.command = cmd;
                (void)lnv_node_set(ui, mi, LNV_PROP_COMMAND, &cv);
            }
            (void)lnv_node_set_bool(ui, mi, LNV_PROP_ENABLED, enabled);
            if (lnv_node_append(ui, menu, mi) != LNV_OK) {
                lnv_node_destroy(ui, mi);
                continue;
            }
            if (st->drop_action_count < st->drop_action_cap) {
                LnvWmbDropAction_ *da = &st->drop_actions[st->drop_action_count++];
                memset(da, 0, sizeof(*da));
                da->role = mn->role;
                if (mn->command_name != NULL && mn->command_name_len > 0u) {
                    memcpy(da->command_name, mn->command_name, mn->command_name_len + 1u);
                    da->command_name_len = mn->command_name_len;
                }
                da->owner_bar = st->self_handle;
                da->menu_item = mi;
                da->bar_state = st;
                (void)lnv_node_on(ui, mi, LNV_UI_EVENT_CLICK, 0u, lnv_wmb_drop_click_cb_, da, &da->click_sub);
            }
            prev_was_sep = false;
            last_sep.id = 0u;
            added++;
        } else if (mn->kind == LNV_MENU_MODEL_SUBMENU) {
            LnvNode mi = {0u}, sub = {0u};
            char clean_lbl[LNV_MENU_MODEL_MAX_LABEL_BYTES + 1u];
            size_t clen = 0u;
            if (lnv_node_create(ui, LNV_WIDGET_MENU_ITEM, &mi) != LNV_OK) continue;
            if (lnv_node_create(ui, LNV_WIDGET_MENU, &sub) != LNV_OK) {
                lnv_node_destroy(ui, mi);
                continue;
            }
            lnv_wmb_parse_mnemonic_(mn->label_utf8 != NULL ? mn->label_utf8 : "", mn->label_len,
                                    clean_lbl, &clen, NULL, NULL, NULL);
            (void)lnv_node_set_string(ui, mi, LNV_PROP_TEXT, clean_lbl);
            (void)lnv_wmb_track_menu_(ui, st, sub);
            (void)lnv_wmb_populate_menu_(ui, st, sub, mn->children, mn->child_count);
            (void)lnv_node_append(ui, mi, sub);
            if (lnv_node_append(ui, menu, mi) != LNV_OK) {
                lnv_node_destroy(ui, mi);
                continue;
            }
            prev_was_sep = false;
            last_sep.id = 0u;
            added++;
        }
    }

    if (prev_was_sep && last_sep.id != 0u && lnv_ui_get_node_(ui, last_sep) != NULL) {
        lnv_node_destroy(ui, last_sep);
    }
    LNV_UNUSED(added);
    return LNV_OK;
}

static uint32_t lnv_wmb_count_cmds_(const LnvMenuModelNode_ *items, uint32_t count)
{
    uint32_t i, n = 0u;
    for (i = 0u; i < count; ++i) {
        if (items[i].kind == LNV_MENU_MODEL_COMMAND) n++;
        else if (items[i].kind == LNV_MENU_MODEL_SUBMENU) {
            n += lnv_wmb_count_cmds_(items[i].children, items[i].child_count);
        }
    }
    return n;
}

static void lnv_wmb_open_top_(LnvUi *ui, LnvUiMenuBarState_ *st, int32_t idx)
{
    const LnvMenuModelNode_ *tops;
    uint32_t tcount = 0u, need_actions;
    const LnvMenuModelNode_ *tm;
    LnvNode menu = {0u};
    LnvRect bar_wb;
    float ox;
    if (idx < 0 || (uint32_t)idx >= st->top_count) return;
    if (!st->active) {
        st->previous_focus = ui->focused_node;
        st->active = true;
    }
    lnv_wmb_free_dropdown_data_(ui, st);
    tops = lnv_menu_model_top_menus_(st->model, &tcount);
    if (tops == NULL || st->tops[idx].model_idx >= tcount) return;
    tm = &tops[st->tops[idx].model_idx];

    need_actions = lnv_wmb_count_cmds_(tm->children, tm->child_count);
    if (need_actions > 0u) {
        st->drop_actions = (LnvWmbDropAction_ *)lnv_alloc(ui->alloc,
                                                          (size_t)need_actions * sizeof(LnvWmbDropAction_),
                                                          LNV_ALIGNOF(LnvWmbDropAction_));
        if (st->drop_actions == NULL) return;
        st->drop_action_cap = need_actions;
    }
    if (lnv_node_create(ui, LNV_WIDGET_MENU, &menu) != LNV_OK) {
        lnv_wmb_free_dropdown_data_(ui, st);
        return;
    }
    (void)lnv_wmb_track_menu_(ui, st, menu);
    (void)lnv_wmb_populate_menu_(ui, st, menu, tm->children, tm->child_count);

    bar_wb = lnv_node_window_bounds(ui, st->self_handle);
    ox = st->tops[idx].rect.x - bar_wb.x;
    if (lnv_menu_open(ui, menu, st->self_handle, LNV_POPUP_BELOW, lnv_vec2(ox, 0.0f)) == LNV_OK) {
        st->open_menu = menu;
        st->open_idx = idx;
        st->active_idx = idx;
    } else {
        lnv_wmb_free_dropdown_data_(ui, st);
    }
    lnv_ui_mark_node_dirty_handle_(ui, st->self_handle, LNV_UI_DIRTY_RENDER | LNV_UI_DIRTY_SEMANTICS);
}

static void lnv_wmb_model_obs_cb_(const LnvMenuModel *model, bool destroyed, void *user)
{
    LnvUiMenuBarState_ *st = (LnvUiMenuBarState_ *)user;
    LNV_UNUSED(model);
    if (st == NULL || st->ui == NULL) return;
    lnv_wmb_deactivate_(st->ui, st, false);
    if (destroyed) {
        st->model = NULL;
        st->model_obs_id = 0u;
    }
    lnv_wmb_rebuild_tops_(st->ui, st);
    lnv_ui_mark_node_dirty_handle_(st->ui, st->self_handle,
                                   LNV_UI_DIRTY_MEASURE | LNV_UI_DIRTY_ARRANGE |
                                   LNV_UI_DIRTY_RENDER | LNV_UI_DIRTY_SEMANTICS);
}

static void lnv_wmb_root_key_cb_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    LnvUiMenuBarState_ *st = (LnvUiMenuBarState_ *)user;
    const LnvUiNode_ *n;
    LnvKey key;
    uint32_t sc;
    LnvKeyMods mods;
    bool is_rtl;
    if (st == NULL || ev == NULL || ev->input == NULL) return;
    n = lnv_ui_get_node_(ui, st->self_handle);
    if (!lnv_wmb_is_menu_bar_(n) || lnv_wmb_is_hidden_(ui, n, st)) return;
    if (st->top_count == 0u) return;

    key = ev->input->u.key.key;
    sc = ev->input->u.key.scancode;
    mods = ev->input->u.key.mods;
    is_rtl = (n->layout_cache.direction == 2u);

    if (ev->type == LNV_UI_EVENT_KEY_DOWN) {
        if (sc == LNV_SCANCODE_RALT) {
            st->right_alt_down = true;
            st->left_alt_armed = false;
            return;
        }
        if (sc == LNV_SCANCODE_LALT) {
            if ((mods & (LNV_MOD_CTRL | LNV_MOD_SHIFT | LNV_MOD_SUPER)) == 0u && !st->right_alt_down) {
                st->left_alt_armed = true;
                st->alt_held = true;
                lnv_ui_mark_node_dirty_handle_(ui, st->self_handle, LNV_UI_DIRTY_RENDER);
            } else {
                st->left_alt_armed = false;
            }
            return;
        }
        st->left_alt_armed = false;

        if (key == LNV_KEY_FROM_SCANCODE(67u) /* F10 */ && (mods & (LNV_MOD_CTRL | LNV_MOD_ALT | LNV_MOD_SUPER)) == 0u) {
            if (st->active) {
                lnv_wmb_deactivate_(ui, st, true);
            } else {
                st->previous_focus = ui->focused_node;
                st->active = true;
                st->active_idx = 0;
                (void)lnv_node_focus(ui, st->self_handle, LNV_FOCUS_PROGRAM);
                lnv_ui_mark_node_dirty_handle_(ui, st->self_handle, LNV_UI_DIRTY_RENDER | LNV_UI_DIRTY_SEMANTICS);
            }
            ev->handled = true;
            return;
        }

        /* Alt+<mnemonic> (strictly left Alt only, no Ctrl/Super/AltGr/IME). */
        if ((mods & LNV_MOD_ALT) != 0u &&
            (mods & (LNV_MOD_CTRL | LNV_MOD_SUPER)) == 0u &&
            !st->right_alt_down && !ui->ime_composing &&
            key >= 32u && key < 127u) {
            unsigned char ch = lnv_wmb_lower_((unsigned char)key);
            uint32_t i;
            for (i = 0u; i < st->top_count; ++i) {
                if (st->tops[i].mnemonic == ch) {
                    lnv_wmb_open_top_(ui, st, (int32_t)i);
                    ev->handled = true;
                    return;
                }
            }
        }

        if (st->active) {
            if (key == LNV_KEY_ESCAPE) {
                lnv_wmb_deactivate_(ui, st, true);
                ev->handled = true;
            } else if (key == LNV_KEY_LEFT || key == LNV_KEY_RIGHT) {
                int32_t dir = (key == LNV_KEY_RIGHT) ? 1 : -1;
                int32_t next;
                if (is_rtl) dir = -dir;
                next = (st->active_idx < 0 ? 0 : st->active_idx) + dir;
                if (next < 0) next = (int32_t)st->top_count - 1;
                if (next >= (int32_t)st->top_count) next = 0;
                if (st->open_idx >= 0) {
                    lnv_wmb_open_top_(ui, st, next);
                } else {
                    st->active_idx = next;
                    lnv_ui_mark_node_dirty_handle_(ui, st->self_handle, LNV_UI_DIRTY_RENDER);
                }
                ev->handled = true;
            } else if ((key == LNV_KEY_DOWN || key == LNV_KEY_RETURN || key == LNV_KEY_SPACE) && st->open_idx < 0) {
                lnv_wmb_open_top_(ui, st, st->active_idx >= 0 ? st->active_idx : 0);
                ev->handled = true;
            }
        }
    } else if (ev->type == LNV_UI_EVENT_KEY_UP) {
        if (sc == LNV_SCANCODE_RALT) {
            st->right_alt_down = false;
            return;
        }
        if (sc == LNV_SCANCODE_LALT) {
            st->alt_held = false;
            if (st->left_alt_armed && !ui->ime_composing) {
                st->left_alt_armed = false;
                if (st->active) {
                    lnv_wmb_deactivate_(ui, st, true);
                } else {
                    st->previous_focus = ui->focused_node;
                    st->active = true;
                    st->active_idx = 0;
                    (void)lnv_node_focus(ui, st->self_handle, LNV_FOCUS_PROGRAM);
                }
                ev->handled = true;
            }
            lnv_ui_mark_node_dirty_handle_(ui, st->self_handle, LNV_UI_DIRTY_RENDER | LNV_UI_DIRTY_SEMANTICS);
        }
    }
}

/* ==== Widget Callbacks ======================================================================= */

static LnvResult lnv_wmb_init_(const LnvWidgetSelf *self)
{
    LnvUi *ui = self->ui;
    LnvUiMenuBarState_ *st = (LnvUiMenuBarState_ *)self->state;
    memset(st, 0, sizeof(*st));
    st->self_handle = self->node;
    st->ui = ui;
    st->hovered_idx = -1;
    st->active_idx = -1;
    st->open_idx = -1;
    st->sub_root = ui->root;
    if (st->sub_root.id != 0u) {
        (void)lnv_node_on(ui, st->sub_root, LNV_UI_EVENT_KEY_DOWN, LNV_HANDLER_PREVIEW,
                          lnv_wmb_root_key_cb_, st, &st->root_key_down_sub);
        (void)lnv_node_on(ui, st->sub_root, LNV_UI_EVENT_KEY_UP, LNV_HANDLER_PREVIEW,
                          lnv_wmb_root_key_cb_, st, &st->root_key_up_sub);
    }
    return LNV_OK;
}

static void lnv_wmb_fini_(const LnvWidgetSelf *self)
{
    LnvUi *ui = self->ui;
    LnvUiMenuBarState_ *st = (LnvUiMenuBarState_ *)self->state;
    uint32_t i;
    if (st->root_key_down_sub.id != 0u) lnv_ui_unsubscribe(ui, st->root_key_down_sub);
    if (st->root_key_up_sub.id != 0u) lnv_ui_unsubscribe(ui, st->root_key_up_sub);
    if (st->model != NULL && st->model_obs_id != 0u) {
        lnv_menu_model_unsubscribe_(st->model, st->model_obs_id);
        st->model = NULL;
        st->model_obs_id = 0u;
    }
    lnv_wmb_free_dropdown_data_(ui, st);
    for (i = 0u; i < st->top_count; ++i) {
        lnv_w_text_cache_fini_(ui, &st->tops[i].tc);
    }
}

static LnvMeasureResult lnv_wmb_measure_(const LnvWidgetSelf *self, LnvConstraints c)
{
    LnvUi *ui = self->ui;
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, self->node);
    LnvUiMenuBarState_ *st = (LnvUiMenuBarState_ *)self->state;
    LnvMeasureResult m;
    float nat_w = 0.0f;
    uint32_t i;
    m.baseline = NAN;
    if (n == NULL || lnv_wmb_is_hidden_(ui, n, st)) {
        m.size = lnv_vec2(0.0f, 0.0f);
        return m;
    }
    for (i = 0u; i < st->top_count; ++i) {
        LnvUiTextParams_ tp;
        LnvMeasureResult tm;
        memset(&tp, 0, sizeof(tp));
        tp.text = st->tops[i].label;
        tp.text_len = st->tops[i].label_len;
        tp.max_width = INFINITY;
        tp.max_lines = 1u;
        tm = lnv_w_text_cache_measure_(ui, n, &st->tops[i].tc, &tp);
        nat_w += tm.size.x + LNV_WMB_ITEM_PAD_X * 2.0f;
    }
    m.size.x = isfinite(c.max_width) ? c.max_width : nat_w;
    m.size.x = fmaxf(c.min_width, fminf(m.size.x, c.max_width));
    m.size.y = fmaxf(c.min_height, fminf(LNV_WMB_HEIGHT, c.max_height));
    return m;
}

static void lnv_wmb_arrange_(const LnvWidgetSelf *self, LnvRect content_rect)
{
    LnvUi *ui = self->ui;
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, self->node);
    LnvUiMenuBarState_ *st = (LnvUiMenuBarState_ *)self->state;
    bool is_rtl = (n != NULL && n->layout_cache.direction == 2u);
    float bar_h = fminf(content_rect.h, LNV_WMB_HEIGHT);
    float x = is_rtl ? (content_rect.x + content_rect.w) : content_rect.x;
    uint32_t i;
    for (i = 0u; i < st->top_count; ++i) {
        float w = st->tops[i].tc.measured_w + LNV_WMB_ITEM_PAD_X * 2.0f;
        if (is_rtl) {
            x -= w;
            st->tops[i].rect = lnv_rect(x, content_rect.y, w, bar_h);
        } else {
            st->tops[i].rect = lnv_rect(x, content_rect.y, w, bar_h);
            x += w;
        }
    }
}

static void lnv_wmb_draw_(const LnvWidgetSelf *self, LnvCanvas *canvas, LnvRect bounds)
{
    LnvUi *ui = self->ui;
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, self->node);
    LnvUiMenuBarState_ *st = (LnvUiMenuBarState_ *)self->state;
    float scale = lnv_ui_effective_content_scale_(ui, self->node);
    uint32_t mnem_mode;
    bool show_mnem;
    LnvColor8 bg, border, fg, hover_bg, accent_bg;
    LnvPaint p_bg, p_border, p_hover, p_accent_bg, p_fg;
    LnvRect bar_bounds = lnv_rect(bounds.x, bounds.y, bounds.w, fminf(bounds.h, LNV_WMB_HEIGHT));
    uint32_t i;

    if (n == NULL || lnv_wmb_is_hidden_(ui, n, st)) return;
    mnem_mode = lnv_wmb_enum_prop_(ui, n, LNV_PROP_SHOW_MNEMONICS, 0u);
    show_mnem = (mnem_mode == 1u) || (mnem_mode == 0u && (st->active || st->alt_held));

    bg = lnv_w_theme_color_(ui, n, "color.surface", lnv_color8(245u, 246u, 248u, 255u));
    border = lnv_w_theme_color_(ui, n, "color.border", lnv_color8(208u, 213u, 221u, 255u));
    fg = lnv_w_effective_fg_(ui, n);
    hover_bg = lnv_w_theme_color_(ui, n, "color.surfaceHover", lnv_color8(229u, 233u, 240u, 255u));
    accent_bg = lnv_w_color_with_alpha_(lnv_w_theme_color_(ui, n, "color.accent", lnv_color8(37u, 99u, 235u, 255u)), 0.22f);
    p_bg = lnv_paint_solid(bg);
    p_border = lnv_paint_solid(border);
    p_hover = lnv_paint_solid(hover_bg);
    p_accent_bg = lnv_paint_solid(accent_bg);
    p_fg = lnv_paint_solid(fg);

    lnv_canvas_fill_rect(canvas, bar_bounds, &p_bg);
    lnv_canvas_fill_rect(canvas, lnv_w_snap_hrule_(bar_bounds.x, bar_bounds.y + bar_bounds.h - 1.0f, bar_bounds.w, 1.0f, scale),
                         &p_border);

    for (i = 0u; i < st->top_count; ++i) {
        LnvWmbTopItem_ *t = &st->tops[i];
        LnvRect r = t->rect;
        LnvVec2 origin = lnv_vec2(r.x + LNV_WMB_ITEM_PAD_X, r.y + (r.h - t->tc.measured_h) * 0.5f);
        if ((int32_t)i == st->open_idx || (st->active && (int32_t)i == st->active_idx)) {
            lnv_canvas_fill_rounded_rect(canvas, lnv_rect(r.x + 2.0f, r.y + 3.0f, fmaxf(0.0f, r.w - 4.0f), fmaxf(0.0f, r.h - 6.0f)),
                                         lnv_corner_radii(4.0f), &p_accent_bg);
        } else if ((int32_t)i == st->hovered_idx) {
            lnv_canvas_fill_rounded_rect(canvas, lnv_rect(r.x + 2.0f, r.y + 3.0f, fmaxf(0.0f, r.w - 4.0f), fmaxf(0.0f, r.h - 6.0f)),
                                         lnv_corner_radii(4.0f), &p_hover);
        }
        lnv_w_text_cache_draw_(ui, canvas, &t->tc, origin, r, true, fg);
        if (show_mnem && t->mnemonic != 0u && t->tc.layout != NULL) {
            LnvRect mrects[2];
            uint32_t mc = lnv_text_layout_selection_rects(t->tc.layout, t->mnem_byte_start,
                                                          t->mnem_byte_start + t->mnem_byte_len, mrects, 2u);
            if (mc > 0u) {
                lnv_canvas_fill_rect(canvas, lnv_w_snap_hrule_(origin.x + mrects[0].x,
                                                               origin.y + t->tc.measured_h - 1.0f,
                                                               fmaxf(4.0f, mrects[0].w), 1.0f, scale),
                                     &p_fg);
            }
        }
    }
}

static bool lnv_wmb_event_(const LnvWidgetSelf *self, LnvUiEvent *ev)
{
    LnvUi *ui = self->ui;
    LnvUiMenuBarState_ *st = (LnvUiMenuBarState_ *)self->state;
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, self->node);
    int32_t hit = -1;
    uint32_t i;
    LnvRect wb;
    if (st == NULL || n == NULL || ev == NULL) return false;
    if (lnv_wmb_is_hidden_(ui, n, st)) return false;

    if (ev->type == LNV_UI_EVENT_POINTER_LEAVE) {
        if (st->hovered_idx != -1) {
            st->hovered_idx = -1;
            lnv_ui_mark_node_dirty_handle_(ui, self->node, LNV_UI_DIRTY_RENDER);
        }
        return false;
    }

    if (ev->type == LNV_UI_EVENT_POINTER_MOVE || ev->type == LNV_UI_EVENT_POINTER_DOWN) {
        wb = lnv_node_window_bounds(ui, self->node);
        for (i = 0u; i < st->top_count; ++i) {
            float lx = st->tops[i].rect.x - wb.x;
            float ly = st->tops[i].rect.y - wb.y;
            if (ev->position.x >= lx && ev->position.x < lx + st->tops[i].rect.w &&
                ev->position.y >= ly && ev->position.y < ly + st->tops[i].rect.h) {
                hit = (int32_t)i;
                break;
            }
        }
        if (ev->type == LNV_UI_EVENT_POINTER_MOVE) {
            if (hit != st->hovered_idx) {
                st->hovered_idx = hit;
                lnv_ui_mark_node_dirty_handle_(ui, self->node, LNV_UI_DIRTY_RENDER);
            }
            if (st->active && hit >= 0 && hit != st->open_idx) {
                lnv_wmb_open_top_(ui, st, hit);
            }
            return false;
        }
        if (hit >= 0) {
            if (st->open_idx == hit) {
                lnv_wmb_deactivate_(ui, st, true);
            } else {
                lnv_wmb_open_top_(ui, st, hit);
            }
            return true;
        }
    }
    return false;
}

static void lnv_wmb_semantics_(const LnvWidgetSelf *self, LnvSemantics *out_sem)
{
    LNV_UNUSED(self);
    out_sem->role = LNV_ROLE_MENU_BAR;
}

static uint32_t lnv_wmb_sem_virtual_children_(const LnvWidgetSelf *self, uint32_t *out_sub_ids, uint32_t cap)
{
    const LnvUiMenuBarState_ *st = (const LnvUiMenuBarState_ *)self->state;
    uint32_t i, n = st->top_count;
    if (out_sub_ids != NULL && cap < n) n = cap;
    if (out_sub_ids != NULL) {
        for (i = 0u; i < n; ++i) out_sub_ids[i] = i + 1u;
    }
    return st->top_count;
}

static LnvResult lnv_wmb_sem_info_(const LnvWidgetSelf *self, uint32_t sub_id, LnvSemanticInfo *out_info)
{
    const LnvUiMenuBarState_ *st = (const LnvUiMenuBarState_ *)self->state;
    uint32_t idx;
    if (sub_id == 0u) return LNV_OK;
    if (sub_id > st->top_count) return LNV_ERR_NOT_FOUND;
    idx = sub_id - 1u;
    out_info->base.role = LNV_ROLE_MENU_ITEM;
    out_info->base.name = st->tops[idx].label;
    out_info->base.actions = LNV_SEM_ACTION_CLICK | LNV_SEM_ACTION_EXPAND | LNV_SEM_ACTION_COLLAPSE;
    if (st->open_idx == (int32_t)idx) out_info->base.states |= LNV_SEM_STATE_EXPANDED;
    out_info->bounds_dip = st->tops[idx].rect;
    out_info->set_size = st->top_count;
    out_info->pos_in_set = idx + 1u;
    return LNV_OK;
}

static LnvResult lnv_wmb_sem_action_(const LnvWidgetSelf *self, uint32_t sub_id, uint32_t action, const LnvValue *arg)
{
    LnvUiMenuBarState_ *st = (LnvUiMenuBarState_ *)self->state;
    int32_t idx;
    LNV_UNUSED(arg);
    if (sub_id == 0u) return LNV_OK;
    if (sub_id > st->top_count) return LNV_ERR_NOT_FOUND;
    idx = (int32_t)(sub_id - 1u);
    if (action == LNV_SEM_ACTION_EXPAND || action == LNV_SEM_ACTION_CLICK) {
        lnv_wmb_open_top_(self->ui, st, idx);
        return LNV_OK;
    }
    if (action == LNV_SEM_ACTION_COLLAPSE) {
        if (st->open_idx == idx) lnv_wmb_deactivate_(self->ui, st, true);
        return LNV_OK;
    }
    return LNV_ERR_UNSUPPORTED;
}

static const LnvWidgetCallbacks lnv_cb_menu_bar_ = {
    (uint32_t)sizeof(LnvWidgetCallbacks),
    lnv_wmb_init_,
    lnv_wmb_fini_,
    lnv_wmb_measure_,
    lnv_wmb_arrange_,
    lnv_wmb_draw_,
    lnv_wmb_event_,
    lnv_wmb_semantics_,
    NULL, NULL,
    lnv_wmb_sem_virtual_children_,
    lnv_wmb_sem_info_,
    lnv_wmb_sem_action_,
    NULL, NULL, NULL, NULL, NULL
};

LnvResult lnv_ui_register_widget_menu_bar(LnvUi *ui)
{
    return lnv_uireg_register_builtin_class_(ui, &lnv_meta_widget_menu_bar_, &lnv_cb_menu_bar_,
                                             sizeof(LnvUiMenuBarState_), LNV_ALIGNOF(LnvUiMenuBarState_));
}

/* Internal hook used by LnvApp on macOS to hide in-window MenuBar when native NSMenu is active. */
void lnv_menu_bar_set_native_hidden_(LnvUi *ui, LnvNode menu_bar, bool hidden)
{
    LnvUiNode_ *n = lnv_ui_get_node_(ui, menu_bar);
    LnvUiMenuBarState_ *st;
    if (!lnv_wmb_is_menu_bar_(n)) return;
    st = (LnvUiMenuBarState_ *)n->widget_state;
    if (st->hidden_for_native_menu != hidden) {
        st->hidden_for_native_menu = hidden;
        if (hidden) lnv_wmb_deactivate_(ui, st, false);
        lnv_ui_mark_node_dirty_handle_(ui, menu_bar,
                                       LNV_UI_DIRTY_MEASURE | LNV_UI_DIRTY_ARRANGE |
                                       LNV_UI_DIRTY_RENDER | LNV_UI_DIRTY_SEMANTICS);
    }
}

LnvResult lnv_menu_bar_set_model(LnvUi *ui, LnvNode menu_bar, const LnvMenuModel *model)
{
    LnvUiNode_ *n;
    LnvUiMenuBarState_ *st;
    LnvMenuModelObsId_ new_obs = 0u;
    LnvResult r;

    LNV_VERIFY_ARG(ui != NULL);
    r = lnv_ui_check_mutable_(ui, "lnv_menu_bar_set_model");
    if (r != LNV_OK) return r;
    n = lnv_ui_get_node_(ui, menu_bar);
    if (n == NULL) return LNV_ERR_STALE_HANDLE;
    if (!lnv_wmb_is_menu_bar_(n)) {
        return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "lnv_menu_bar_set_model: node is not a MenuBar");
    }
    st = (LnvUiMenuBarState_ *)n->widget_state;
    if (st->model == model) return LNV_OK;

    if (model != NULL) {
        r = lnv_menu_model_subscribe_(model, lnv_wmb_model_obs_cb_, st, &new_obs);
        if (r != LNV_OK) return r;
    }
    lnv_wmb_deactivate_(ui, st, false);
    if (st->model != NULL && st->model_obs_id != 0u) {
        lnv_menu_model_unsubscribe_(st->model, st->model_obs_id);
    }
    st->model = model;
    st->model_obs_id = new_obs;
    lnv_wmb_rebuild_tops_(ui, st);
    lnv_ui_mark_node_dirty_handle_(ui, menu_bar,
                                   LNV_UI_DIRTY_MEASURE | LNV_UI_DIRTY_ARRANGE |
                                   LNV_UI_DIRTY_RENDER | LNV_UI_DIRTY_SEMANTICS);
    return LNV_OK;
}
