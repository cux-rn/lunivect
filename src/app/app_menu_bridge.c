/*
 * Lunivect App - LnvMenuModel bridge for in-window MenuBar (Win/Linux) and macOS NSMenu
 * auto-placement translator (RFC-0028 §2.2-§2.4, RFC-0026 §7, T5-WB-02).
 * SPDX-License-Identifier: MIT
 */
#include "app_menu_bridge_internal.h"

#include <stdio.h>
#include <string.h>

#define LNV_APP_MENU_BRIDGE_MAX_WARNED 64u
#define LNV_AMB_RETRY_NS_ (250 * LNV_NS_PER_MS)

struct LnvAppMenuBridge_ {
    LnvApp *app;
    const LnvMenuModel *model;
    LnvMenuModelObsId_ model_obs_id;
    LnvUi *observed_ui;          /* whose commands the native menu shows */
    uint64_t cmd_listener;
    LnvNode scope;               /* the focused node of observed_ui when the native menu was made */
    uint64_t place;              /* lnv_ui_command_place_ of it */
    uint32_t edit;               /* lnv_ui_edit_target_for_app_ of it */
    int64_t retry_ns;            /* there was no memory for the native menu: again at this time. 0: there was */
    uint64_t keymap_gen;         /* keymap generation when the native menu was made */
    LnvAppMenuPlan_ plan;        /* the native menu, as the platform has it */
    uint64_t menu_epoch;         /* of `plan` */
    bool has_plan;
    bool dirty;                  /* the native menu may be out of date: lnv_app_menu_bridge_flush_ */
    bool is_macos_native;
    uint32_t warned_win_ids[LNV_APP_MENU_BRIDGE_MAX_WARNED];
    uint32_t warned_count;
};

/* ==== Pure translator helpers ================================================================ */

static bool lnv_amb_visible_on_macos_(const LnvMenuModelNode_ *n)
{
    LnvMenuPlatformMask pm;
    if (n == NULL) return false;
    pm = lnv_menu_model_node_platform_mask_(n);
    if (pm != 0u && (pm & LNV_MENU_PLAT_MACOS) == 0u) return false;
    return true;
}

static bool lnv_amb_is_reloc_role_(uint32_t role)
{
    return role == LNV_APP_MENU_ROLE_ABOUT ||
           role == LNV_APP_MENU_ROLE_SETTINGS ||
           role == LNV_APP_MENU_ROLE_QUIT;
}

static bool lnv_amb_is_os_action_role_(uint32_t role)
{
    return role == LNV_APP_MENU_ROLE_HIDE ||
           role == LNV_APP_MENU_ROLE_HIDE_OTHERS ||
           role == LNV_APP_MENU_ROLE_SHOW_ALL ||
           role == LNV_APP_MENU_ROLE_MINIMIZE ||
           role == LNV_APP_MENU_ROLE_ZOOM ||
           role == LNV_APP_MENU_ROLE_TOGGLE_FULLSCREEN;
}

static bool lnv_amb_is_edit_role_(uint32_t role)
{
    return role >= LNV_APP_MENU_ROLE_UNDO && role <= LNV_APP_MENU_ROLE_SELECT_ALL;
}

static bool lnv_amb_is_system_submenu_role_(uint32_t role)
{
    return role == LNV_APP_MENU_ROLE_SERVICES ||
           role == LNV_APP_MENU_ROLE_WINDOW_MENU ||
           role == LNV_APP_MENU_ROLE_HELP_MENU;
}

static bool lnv_amb_is_fn_key_(LnvKey key)
{
    return key >= LNV_KEY_FROM_SCANCODE(LNV_SCANCODE_F1) &&
           key <= LNV_KEY_FROM_SCANCODE(LNV_SCANCODE_F12);
}

static bool lnv_amb_is_mod_key_(LnvKey key)
{
    return key == LNV_KEY_FROM_SCANCODE(LNV_SCANCODE_LCTRL) ||
           key == LNV_KEY_FROM_SCANCODE(LNV_SCANCODE_LSHIFT) ||
           key == LNV_KEY_FROM_SCANCODE(LNV_SCANCODE_LALT) ||
           key == LNV_KEY_FROM_SCANCODE(LNV_SCANCODE_LSUPER) ||
           key == LNV_KEY_FROM_SCANCODE(LNV_SCANCODE_RCTRL) ||
           key == LNV_KEY_FROM_SCANCODE(LNV_SCANCODE_RSHIFT) ||
           key == LNV_KEY_FROM_SCANCODE(LNV_SCANCODE_RALT) ||
           key == LNV_KEY_FROM_SCANCODE(LNV_SCANCODE_RSUPER);
}

static LnvKey lnv_amb_norm_key_(LnvKey key)
{
    if (key >= (LnvKey)'A' && key <= (LnvKey)'Z') return key + ((LnvKey)'a' - (LnvKey)'A');
    return key;
}

static const char *lnv_amb_role_default_label_(uint32_t role)
{
    switch (role) {
    case LNV_APP_MENU_ROLE_ABOUT:             return "About";
    case LNV_APP_MENU_ROLE_SETTINGS:          return "Settings...";
    case LNV_APP_MENU_ROLE_HIDE:              return "Hide";
    case LNV_APP_MENU_ROLE_HIDE_OTHERS:       return "Hide Others";
    case LNV_APP_MENU_ROLE_SHOW_ALL:          return "Show All";
    case LNV_APP_MENU_ROLE_QUIT:              return "Quit";
    case LNV_APP_MENU_ROLE_UNDO:              return "Undo";
    case LNV_APP_MENU_ROLE_REDO:              return "Redo";
    case LNV_APP_MENU_ROLE_CUT:               return "Cut";
    case LNV_APP_MENU_ROLE_COPY:              return "Copy";
    case LNV_APP_MENU_ROLE_PASTE:             return "Paste";
    case LNV_APP_MENU_ROLE_SELECT_ALL:        return "Select All";
    case LNV_APP_MENU_ROLE_MINIMIZE:          return "Minimize";
    case LNV_APP_MENU_ROLE_ZOOM:              return "Zoom";
    case LNV_APP_MENU_ROLE_CLOSE_WINDOW:      return "Close Window";
    case LNV_APP_MENU_ROLE_SERVICES:          return "Services";
    case LNV_APP_MENU_ROLE_WINDOW_MENU:       return "Window";
    case LNV_APP_MENU_ROLE_HELP_MENU:         return "Help";
    case LNV_APP_MENU_ROLE_TOGGLE_FULLSCREEN: return "Toggle Full Screen";
    default:                                  return NULL;
    }
}

static bool lnv_amb_submenu_has_app_marker_(const LnvMenuModelNode_ *n)
{
    uint32_t i, role, cc = 0u;
    const LnvMenuModelNode_ *kids;
    if (n == NULL) return false;
    role = lnv_menu_model_node_role_(n);
    if (role == LNV_APP_MENU_ROLE_SERVICES || role == LNV_APP_MENU_ROLE_HIDE) return true;
    kids = lnv_menu_model_node_children_(n, &cc);
    for (i = 0u; i < cc; ++i) {
        const LnvMenuModelNode_ *ch = lnv_menu_model_node_at_(kids, i);
        if (lnv_amb_visible_on_macos_(ch) && lnv_amb_submenu_has_app_marker_(ch)) {
            return true;
        }
    }
    return false;
}

typedef struct LnvAmbShortcutRec_ {
    LnvKey key;
    LnvKeyMods mods;
} LnvAmbShortcutRec_;

typedef struct LnvAmbBuildNode_ {
    uint32_t item_id;
    LnvAppMenuItemKind kind;
    LnvAppMenuRole role;
    size_t label_off; /* SIZE_MAX for separator (NULL label) */
    LnvAppMenuShortcut shortcut;
    bool enabled;
    bool checked;
    int32_t first_child;
    int32_t next_sibling;
    uint32_t child_count;
} LnvAmbBuildNode_;

typedef struct LnvAmbCtx_ {
    const LnvAllocator *alloc;
    LnvUi *ui;
    LnvNode scope;      /* the focused node of `ui` */
    uint32_t edit;      /* LNV_UI_EDIT_* of it */
    LnvAmbBuildNode_ nodes[LNV_APP_MENU_MAX_ITEMS];
    uint32_t node_count;
    char *str_buf;
    size_t str_len;
    size_t str_cap;
    uint32_t next_item_id;
    LnvAmbShortcutRec_ seen_sc[LNV_APP_MENU_MAX_ITEMS];
    uint32_t seen_sc_count;
    LnvAppMenuIdEntry_ id_tmp[LNV_APP_MENU_MAX_ITEMS];
    uint32_t id_count;
    bool auto_reloc;
    const LnvMenuModelNode_ *reloc_about;
    const LnvMenuModelNode_ *reloc_settings;
    const LnvMenuModelNode_ *reloc_quit;
    bool seen_services;
    bool seen_window_menu;
    bool seen_help_menu;
} LnvAmbCtx_;

static LnvResult lnv_amb_str_reserve_(LnvAmbCtx_ *c, size_t need)
{
    size_t total, nc;
    char *nb;
    if (lnv_add_overflow_size(c->str_len, need, &total)) return LNV_ERR_OVERFLOW;
    if (total <= c->str_cap) return LNV_OK;
    nc = (c->str_cap == 0u) ? 512u : c->str_cap;
    while (nc < total) {
        if (lnv_mul_overflow_size(nc, 2u, &nc)) {
            nc = total;
            break;
        }
    }
    nb = (char *)lnv_alloc(c->alloc, nc, 1u);
    if (nb == NULL) return LNV_ERR_OUT_OF_MEMORY;
    if (c->str_buf != NULL && c->str_len > 0u) {
        memcpy(nb, c->str_buf, c->str_len);
        lnv_free(c->alloc, c->str_buf, c->str_cap, 1u);
    }
    c->str_buf = nb;
    c->str_cap = nc;
    return LNV_OK;
}

static LnvResult lnv_amb_intern_text_(LnvAmbCtx_ *c, const char *text, size_t len, size_t *out_off)
{
    LnvResult r;
    if (len == 0u) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_amb_str_reserve_(c, len + 1u);
    if (r != LNV_OK) return r;
    *out_off = c->str_len;
    memcpy(c->str_buf + c->str_len, text, len);
    c->str_buf[c->str_len + len] = '\0';
    c->str_len += len + 1u;
    return LNV_OK;
}

static LnvResult lnv_amb_intern_label_(LnvAmbCtx_ *c, const char *raw, size_t *out_off)
{
    char tmp[LNV_APP_MENU_MAX_LABEL_BYTES];
    size_t i = 0u, w = 0u;
    if (raw == NULL) return LNV_ERR_INVALID_ARGUMENT;
    while (raw[i] != '\0' && w < LNV_APP_MENU_MAX_LABEL_BYTES) {
        if (raw[i] == '&' && raw[i + 1u] != '\0') {
            if (raw[i + 1u] == '&') {
                tmp[w++] = '&';
                i += 2u;
                continue;
            }
            i++;
            continue;
        }
        tmp[w++] = raw[i++];
    }
    return lnv_amb_intern_text_(c, tmp, w, out_off);
}

/* `prefix` and the name of the app, which is not a label: '&' stands for itself in it. If it is too long for the platform,
 * it is cut between two characters. */
static LnvResult lnv_amb_intern_name_(LnvAmbCtx_ *c, const char *prefix, const char *name, size_t *out_off)
{
    char tmp[LNV_APP_MENU_MAX_LABEL_BYTES];
    const size_t before = strlen(prefix), room = sizeof(tmp) - before;
    size_t n = strlen(name);
    if (n > room) {
        n = room;
        while (n > 0u && ((unsigned char)name[n] & 0xC0u) == 0x80u) n--;
    }
    memcpy(tmp, prefix, before);
    memcpy(tmp + before, name, n);
    return lnv_amb_intern_text_(c, tmp, before + n, out_off);
}

static bool lnv_amb_take_unique_shortcut_(LnvAmbCtx_ *c, LnvKey key, LnvKeyMods mods, LnvAppMenuShortcut *out)
{
    LnvKeyMods allowed = LNV_MOD_SHIFT | LNV_MOD_CTRL | LNV_MOD_ALT | LNV_MOD_SUPER;
    LnvKey nkey;
    uint32_t j;
    if (key == LNV_KEY_UNKNOWN) return false;
    if ((mods & LNV_MOD_PRIMARY) != 0u) {
        mods = (mods & ~LNV_MOD_PRIMARY) | LNV_MOD_SUPER;
    }
    mods &= allowed;
    nkey = lnv_amb_norm_key_(key);
    if (lnv_amb_is_mod_key_(nkey)) return false;
    if ((mods & (LNV_MOD_SUPER | LNV_MOD_CTRL | LNV_MOD_ALT)) == 0u && !lnv_amb_is_fn_key_(nkey)) return false;
    for (j = 0u; j < c->seen_sc_count; ++j) {
        if (c->seen_sc[j].key == nkey && c->seen_sc[j].mods == mods) return false;
    }
    if (c->seen_sc_count >= LNV_APP_MENU_MAX_ITEMS) return false;
    c->seen_sc[c->seen_sc_count].key = nkey;
    c->seen_sc[c->seen_sc_count].mods = mods;
    c->seen_sc_count++;
    out->key = key;
    out->mods = mods;
    return true;
}

static int32_t lnv_amb_alloc_node_(LnvAmbCtx_ *c, LnvAppMenuItemKind kind, LnvAppMenuRole role)
{
    LnvAmbBuildNode_ *bn;
    if (c->node_count >= LNV_APP_MENU_MAX_ITEMS) return -1;
    bn = &c->nodes[c->node_count];
    memset(bn, 0, sizeof(*bn));
    bn->kind = kind;
    bn->role = role;
    bn->label_off = (size_t)-1;
    bn->first_child = -1;
    bn->next_sibling = -1;
    bn->enabled = true;
    return (int32_t)(c->node_count++);
}

static void lnv_amb_append_child_(LnvAmbCtx_ *c, int32_t parent_idx, int32_t child_idx)
{
    LnvAmbBuildNode_ *p = &c->nodes[parent_idx];
    if (p->first_child < 0) {
        p->first_child = child_idx;
    } else {
        int32_t cur = p->first_child;
        while (c->nodes[cur].next_sibling >= 0) cur = c->nodes[cur].next_sibling;
        c->nodes[cur].next_sibling = child_idx;
    }
    p->child_count++;
}

static LnvResult lnv_amb_build_command_(LnvAmbCtx_ *c, const LnvMenuModelNode_ *mn, int32_t *out_idx)
{
    LnvAppMenuRole role = (LnvAppMenuRole)lnv_menu_model_node_role_(mn);
    LnvAppMenuItemKind kind = LNV_APP_MENU_ITEM_ACTION;
    size_t cmd_len = 0u;
    const char *cmd_name = lnv_menu_model_node_command_(mn, &cmd_len);
    const char *raw_lbl = lnv_menu_model_node_label_(mn, NULL);
    bool in_scope = false;
    bool enabled = true;
    bool checked = false;
    LnvAppMenuShortcut sc;
    LnvCommand cmd = {0u};
    LnvNode scope = c->scope;
    LnvCommandInfo info = lnv_command_info_default();
    bool has_chords = false;
    LnvKeyChord eff_chord;
    int32_t ni;
    size_t off = 0u;
    LnvResult r;

    memset(&sc, 0, sizeof(sc));
    memset(&eff_chord, 0, sizeof(eff_chord));
    if (c->ui != NULL && cmd_name != NULL && cmd_name[0] != '\0') {
        in_scope = lnv_ui_find_command(c->ui, cmd_name, scope, &cmd) == LNV_OK && cmd.id != 0u;
        /* One bound elsewhere still tells the name and the shortcut: only the state of the item then changes
         * with the focus, which needs no new menu. */
        if ((in_scope || lnv_uiev_find_any_command_(c->ui, cmd_name, &cmd)) &&
            lnv_ui_command_get_info(c->ui, cmd, &info) == LNV_OK) {
            if (raw_lbl == NULL || raw_lbl[0] == '\0') raw_lbl = info.label;
            if (!in_scope) scope = info.scope;
            if (info.checkable && !lnv_amb_is_os_action_role_(role) && role != LNV_APP_MENU_ROLE_QUIT) {
                kind = LNV_APP_MENU_ITEM_CHECKBOX;
                checked = in_scope && info.checked;
            }
        }
        /* RFC-0028 §2.4: inspect effective chords[0]; only single-stroke chords may bind to NSMenu. */
        {
            LnvKeyChord chords[LNV_KEYMAP_MAX_CHORDS_PER_COMMAND];
            uint32_t cnt = 0u;
            LnvKeybindingOrigin orig = LNV_KEYBINDING_DEFAULT;
            if (lnv_ui_keymap_get_effective(c->ui, cmd_name, scope,
                                            chords, LNV_KEYMAP_MAX_CHORDS_PER_COMMAND, &cnt, &orig) == LNV_OK &&
                cnt > 0u) {
                has_chords = true;
                eff_chord = chords[0];
            }
        }
    }
    if (in_scope) {
        enabled = info.enabled;
    } else if (cmd_name != NULL && cmd_name[0] != '\0') {
        /* Without its command only an item with a default action is of use. */
        enabled = lnv_amb_is_os_action_role_(role) || role == LNV_APP_MENU_ROLE_QUIT ||
                  role == LNV_APP_MENU_ROLE_CLOSE_WINDOW;
    }
    /* As in the MenuBar: of a widget of the application only a command that is there says whether it has a use for it. */
    if ((c->edit == LNV_UI_EDIT_TEXT || (c->edit == LNV_UI_EDIT_ASK && !in_scope)) && lnv_amb_is_edit_role_(role)) enabled = true;
    if (raw_lbl == NULL || raw_lbl[0] == '\0') raw_lbl = lnv_amb_role_default_label_(role);
    if (raw_lbl == NULL || raw_lbl[0] == '\0') raw_lbl = cmd_name;
    if (raw_lbl == NULL || raw_lbl[0] == '\0') return LNV_OK; /* skip empty anonymous item */

    /* Resolve single-stroke shortcut against the same keymap dispatch query as real key-down:
     * - active in-scope enabled command gets the key only when dispatch resolves to this exact command;
     * - disabled or out-of-scope item keeps a gray shortcut only when dispatch resolves to NONE (first wins). */
    if (c->ui != NULL && has_chords &&
        eff_chord.first.key != LNV_KEY_UNKNOWN &&
        eff_chord.second.key == LNV_KEY_UNKNOWN) {
        LnvCommand winner = {0u};
        uint32_t km_res = lnv_ui_keymap_resolve_first_stroke_(c->ui, c->scope,
                                                              eff_chord.first.key, eff_chord.first.mods,
                                                              &winner);
        bool allow_sc = (in_scope && info.enabled)
                            ? (km_res == LNV_KEYMAP_RESOLVE_COMMAND && winner.id == cmd.id)
                            : (km_res == LNV_KEYMAP_RESOLVE_NONE);
        if (allow_sc) {
            (void)lnv_amb_take_unique_shortcut_(c, eff_chord.first.key, eff_chord.first.mods, &sc);
        }
    }

    /* Without a shortcut of its own that the menu can show, Quit, Settings and Hide have the standard one of macOS, unless
     * that key does something else now. */
    if (sc.key == LNV_KEY_UNKNOWN) {
        LnvKey dk = LNV_KEY_UNKNOWN;
        LnvKeyMods dm = 0u;
        if (role == LNV_APP_MENU_ROLE_QUIT) { dk = (LnvKey)'q'; dm = LNV_MOD_SUPER; }
        else if (role == LNV_APP_MENU_ROLE_SETTINGS) { dk = (LnvKey)','; dm = LNV_MOD_SUPER; }
        else if (role == LNV_APP_MENU_ROLE_HIDE) { dk = (LnvKey)'h'; dm = LNV_MOD_SUPER; }
        else if (role == LNV_APP_MENU_ROLE_HIDE_OTHERS) { dk = (LnvKey)'h'; dm = LNV_MOD_SUPER | LNV_MOD_ALT; }
        if (dk != LNV_KEY_UNKNOWN &&
            (c->ui == NULL ||
             lnv_ui_keymap_resolve_first_stroke_(c->ui, c->scope, dk, dm, NULL) == LNV_KEYMAP_RESOLVE_NONE)) {
            (void)lnv_amb_take_unique_shortcut_(c, dk, dm, &sc);
        }
    }

    r = lnv_amb_intern_label_(c, raw_lbl, &off);
    if (r != LNV_OK) return r;
    ni = lnv_amb_alloc_node_(c, kind, role);
    if (ni < 0) return LNV_ERR_LIMIT_EXCEEDED;
    c->nodes[ni].label_off = off;
    c->nodes[ni].shortcut = sc;
    c->nodes[ni].enabled = enabled;
    c->nodes[ni].checked = checked;
    /* With an id a choice of QUIT arrives as APP_MENU_ACTIVATED and can run the command (RFC-0026 §7.1). */
    if (!lnv_amb_is_os_action_role_(role) && (role != LNV_APP_MENU_ROLE_QUIT || in_scope)) {
        uint32_t id = c->next_item_id++;
        LnvAppMenuIdEntry_ *ie = &c->id_tmp[c->id_count++];
        c->nodes[ni].item_id = id;
        memset(ie, 0, sizeof(*ie));
        ie->item_id = id;
        ie->role = role;
        ie->enabled = enabled;
        ie->checked = checked;
        if (cmd_name != NULL && cmd_len > 0u) {
            char *cn = (char *)lnv_alloc(c->alloc, cmd_len + 1u, 1u);
            if (cn == NULL) return LNV_ERR_OUT_OF_MEMORY;
            memcpy(cn, cmd_name, cmd_len + 1u);
            ie->command_name = cn;
            ie->command_name_len = cmd_len;
        }
    }
    *out_idx = ni;
    return LNV_OK;
}

static LnvResult lnv_amb_build_children_(LnvAmbCtx_ *c, int32_t parent_idx,
                                         const LnvMenuModelNode_ *items, uint32_t count)
{
    uint32_t i;
    bool prev_sep = true;
    int32_t last_sep_idx = -1;
    for (i = 0u; i < count; ++i) {
        const LnvMenuModelNode_ *mn = lnv_menu_model_node_at_(items, i);
        LnvMenuModelItemKind kind;
        uint32_t role;
        if (!lnv_amb_visible_on_macos_(mn)) continue;
        kind = lnv_menu_model_node_kind_(mn);
        role = lnv_menu_model_node_role_(mn);
        if (kind == LNV_MENU_MODEL_SEPARATOR) {
            int32_t si;
            if (prev_sep) continue; /* collapse leading / consecutive separators */
            si = lnv_amb_alloc_node_(c, LNV_APP_MENU_ITEM_SEPARATOR, LNV_APP_MENU_ROLE_NONE);
            if (si < 0) return LNV_ERR_LIMIT_EXCEEDED;
            lnv_amb_append_child_(c, parent_idx, si);
            prev_sep = true;
            last_sep_idx = si;
        } else if (kind == LNV_MENU_MODEL_COMMAND) {
            int32_t ci = -1;
            LnvResult r;
            if (c->auto_reloc && lnv_amb_is_reloc_role_(role)) {
                if (role == LNV_APP_MENU_ROLE_ABOUT && c->reloc_about == NULL) c->reloc_about = mn;
                else if (role == LNV_APP_MENU_ROLE_SETTINGS && c->reloc_settings == NULL) c->reloc_settings = mn;
                else if (role == LNV_APP_MENU_ROLE_QUIT && c->reloc_quit == NULL) c->reloc_quit = mn;
                continue;
            }
            r = lnv_amb_build_command_(c, mn, &ci);
            if (r != LNV_OK) return r;
            if (ci >= 0) {
                lnv_amb_append_child_(c, parent_idx, ci);
                prev_sep = false;
                last_sep_idx = -1;
            }
        } else if (kind == LNV_MENU_MODEL_SUBMENU) {
            int32_t si;
            size_t off = 0u;
            uint32_t cc = 0u;
            const LnvMenuModelNode_ *kids = lnv_menu_model_node_children_(mn, &cc);
            const char *lbl = lnv_menu_model_node_label_(mn, NULL);
            LnvResult r;
            if (role == LNV_APP_MENU_ROLE_SERVICES) {
                if (c->seen_services) continue;
                c->seen_services = true;
            } else if (role == LNV_APP_MENU_ROLE_WINDOW_MENU) {
                if (c->seen_window_menu) continue;
                c->seen_window_menu = true;
            } else if (role == LNV_APP_MENU_ROLE_HELP_MENU) {
                if (c->seen_help_menu) continue;
                c->seen_help_menu = true;
            }
            r = lnv_amb_intern_label_(c, lbl != NULL ? lbl : "", &off);
            if (r != LNV_OK) return r;
            si = lnv_amb_alloc_node_(c, LNV_APP_MENU_ITEM_SUBMENU, (LnvAppMenuRole)role);
            if (si < 0) return LNV_ERR_LIMIT_EXCEEDED;
            c->nodes[si].label_off = off;
            r = lnv_amb_build_children_(c, si, kids, cc);
            if (r != LNV_OK) return r;
            if (c->nodes[si].child_count == 0u && !lnv_amb_is_system_submenu_role_(role)) {
                continue; /* drop submenu emptied by relocation / platform filtering */
            }
            lnv_amb_append_child_(c, parent_idx, si);
            prev_sep = false;
            last_sep_idx = -1;
        }
    }
    /* Trim trailing separator if relocation/filtering left one behind. */
    if (prev_sep && last_sep_idx >= 0) {
        LnvAmbBuildNode_ *p = &c->nodes[parent_idx];
        if (p->first_child == last_sep_idx) {
            p->first_child = -1;
            p->child_count = 0u;
        } else {
            int32_t cur = p->first_child;
            while (cur >= 0 && c->nodes[cur].next_sibling != last_sep_idx) {
                cur = c->nodes[cur].next_sibling;
            }
            if (cur >= 0) {
                c->nodes[cur].next_sibling = -1;
                p->child_count--;
            }
        }
    }
    return LNV_OK;
}

static void lnv_amb_emit_level_(const LnvAmbCtx_ *c, int32_t first_child,
                                LnvAppMenuPlan_ *plan, LnvAppMenuItem *dst_slice)
{
    int32_t cur = first_child;
    uint32_t k = 0u;
    while (cur >= 0) {
        const LnvAmbBuildNode_ *bn = &c->nodes[cur];
        LnvAppMenuItem *out = &dst_slice[k++];
        memset(out, 0, sizeof(*out));
        out->item_id = bn->item_id;
        out->kind = bn->kind;
        out->role = bn->role;
        out->label_utf8 = (bn->label_off == (size_t)-1) ? NULL : (plan->str_pool + bn->label_off);
        out->shortcut = bn->shortcut;
        out->enabled = bn->enabled;
        out->checked = bn->checked;
        if (bn->kind == LNV_APP_MENU_ITEM_SUBMENU && bn->child_count > 0u) {
            LnvAppMenuItem *child_slice = plan->items + plan->item_count;
            plan->item_count += bn->child_count;
            out->submenu_items = child_slice;
            out->submenu_count = bn->child_count;
            lnv_amb_emit_level_(c, bn->first_child, plan, child_slice);
        }
        cur = bn->next_sibling;
    }
}

static LnvResult lnv_amb_add_os_item_(LnvAmbCtx_ *c, int32_t parent_idx, LnvAppMenuRole role,
                                      const char *label, LnvKey sc_key, LnvKeyMods sc_mods)
{
    int32_t ni = lnv_amb_alloc_node_(c, LNV_APP_MENU_ITEM_ACTION, role);
    size_t off = 0u;
    LnvResult r;
    if (ni < 0) return LNV_ERR_LIMIT_EXCEEDED;
    r = lnv_amb_intern_label_(c, label, &off);
    if (r != LNV_OK) return r;
    c->nodes[ni].label_off = off;
    if (sc_key != LNV_KEY_UNKNOWN) {
        (void)lnv_amb_take_unique_shortcut_(c, sc_key, sc_mods, &c->nodes[ni].shortcut);
    }
    lnv_amb_append_child_(c, parent_idx, ni);
    return LNV_OK;
}

static LnvResult lnv_amb_add_sep_(LnvAmbCtx_ *c, int32_t parent_idx)
{
    int32_t si = lnv_amb_alloc_node_(c, LNV_APP_MENU_ITEM_SEPARATOR, LNV_APP_MENU_ROLE_NONE);
    if (si < 0) return LNV_ERR_LIMIT_EXCEEDED;
    lnv_amb_append_child_(c, parent_idx, si);
    return LNV_OK;
}

static void lnv_amb_free_ctx_temps_(LnvAmbCtx_ *c)
{
    uint32_t i;
    for (i = 0u; i < c->id_count; ++i) {
        if (c->id_tmp[i].command_name != NULL) {
            lnv_free(c->alloc, c->id_tmp[i].command_name, c->id_tmp[i].command_name_len + 1u, 1u);
            c->id_tmp[i].command_name = NULL;
        }
    }
    if (c->str_buf != NULL) {
        lnv_free(c->alloc, c->str_buf, c->str_cap, 1u);
        c->str_buf = NULL;
        c->str_cap = 0u;
    }
}

void lnv_app_menu_plan_destroy_(LnvAppMenuPlan_ *plan)
{
    uint32_t i;
    if (plan == NULL || plan->alloc == NULL) return;
    if (plan->id_map != NULL) {
        for (i = 0u; i < plan->id_count; ++i) {
            if (plan->id_map[i].command_name != NULL) {
                lnv_free(plan->alloc, plan->id_map[i].command_name,
                         plan->id_map[i].command_name_len + 1u, 1u);
            }
        }
        lnv_free(plan->alloc, plan->id_map, (size_t)plan->id_cap * sizeof(LnvAppMenuIdEntry_),
                 LNV_ALIGNOF(LnvAppMenuIdEntry_));
    }
    if (plan->str_pool != NULL) {
        lnv_free(plan->alloc, plan->str_pool, plan->str_cap, 1u);
    }
    if (plan->items != NULL) {
        lnv_free(plan->alloc, plan->items, (size_t)plan->item_cap * sizeof(LnvAppMenuItem),
                 LNV_ALIGNOF(LnvAppMenuItem));
    }
    memset(plan, 0, sizeof(*plan));
}

static LnvResult lnv_amb_populate_auto_app_menu_(LnvAmbCtx_ *c, int32_t app_idx, const char *app_name)
{
    LnvResult r;
    int32_t ci = -1;
    bool had_about_or_settings = false;

    if (c->reloc_about != NULL) {
        r = lnv_amb_build_command_(c, c->reloc_about, &ci);
        if (r != LNV_OK) return r;
        if (ci >= 0) {
            lnv_amb_append_child_(c, app_idx, ci);
            had_about_or_settings = true;
        }
    }
    if (c->reloc_settings != NULL) {
        if (had_about_or_settings) {
            r = lnv_amb_add_sep_(c, app_idx);
            if (r != LNV_OK) return r;
        }
        ci = -1;
        r = lnv_amb_build_command_(c, c->reloc_settings, &ci);
        if (r != LNV_OK) return r;
        if (ci >= 0) {
            lnv_amb_append_child_(c, app_idx, ci);
            had_about_or_settings = true;
        }
    }
    if (had_about_or_settings) {
        r = lnv_amb_add_sep_(c, app_idx);
        if (r != LNV_OK) return r;
    }
    if (!c->seen_services) {
        int32_t svc = lnv_amb_alloc_node_(c, LNV_APP_MENU_ITEM_SUBMENU, LNV_APP_MENU_ROLE_SERVICES);
        size_t off = 0u;
        if (svc < 0) return LNV_ERR_LIMIT_EXCEEDED;
        r = lnv_amb_intern_label_(c, "Services", &off);
        if (r != LNV_OK) return r;
        c->nodes[svc].label_off = off;
        lnv_amb_append_child_(c, app_idx, svc);
        c->seen_services = true;
        r = lnv_amb_add_sep_(c, app_idx);
        if (r != LNV_OK) return r;
    }
    {
        size_t hide_off = 0u;
        int32_t hide_ni = lnv_amb_alloc_node_(c, LNV_APP_MENU_ITEM_ACTION, LNV_APP_MENU_ROLE_HIDE);
        if (hide_ni < 0) return LNV_ERR_LIMIT_EXCEEDED;
        r = lnv_amb_intern_name_(c, "Hide ", app_name, &hide_off);
        if (r != LNV_OK) return r;
        c->nodes[hide_ni].label_off = hide_off;
        (void)lnv_amb_take_unique_shortcut_(c, (LnvKey)'h', LNV_MOD_SUPER, &c->nodes[hide_ni].shortcut);
        lnv_amb_append_child_(c, app_idx, hide_ni);
    }
    r = lnv_amb_add_os_item_(c, app_idx, LNV_APP_MENU_ROLE_HIDE_OTHERS, "Hide Others",
                             (LnvKey)'h', LNV_MOD_SUPER | LNV_MOD_ALT);
    if (r != LNV_OK) return r;
    r = lnv_amb_add_os_item_(c, app_idx, LNV_APP_MENU_ROLE_SHOW_ALL, "Show All", LNV_KEY_UNKNOWN, 0u);
    if (r != LNV_OK) return r;

    if (c->reloc_quit != NULL) {
        r = lnv_amb_add_sep_(c, app_idx);
        if (r != LNV_OK) return r;
        ci = -1;
        r = lnv_amb_build_command_(c, c->reloc_quit, &ci);
        if (r != LNV_OK) return r;
        if (ci >= 0) lnv_amb_append_child_(c, app_idx, ci);
    }
    return LNV_OK;
}

LnvResult lnv_app_menu_translate_model_(const LnvAllocator *alloc,
                                        const LnvMenuModel *model,
                                        LnvUi *ui,
                                        const char *app_name,
                                        LnvAppMenuPlan_ *out_plan)
{
    const LnvMenuModelNode_ *tops;
    uint32_t tcount = 0u, i;
    int32_t root_first = -1, root_last = -1;
    uint32_t root_count = 0u;
    int32_t app_menu_idx = -1;
    const char *eff_app_name = (app_name != NULL && app_name[0] != '\0') ? app_name : "App";
    bool first_has_app_marker = false;
    LnvAmbCtx_ *ctx;
    LnvResult r = LNV_OK;

    if (alloc == NULL || out_plan == NULL) return LNV_ERR_INVALID_ARGUMENT;
    memset(out_plan, 0, sizeof(*out_plan));
    if (model == NULL) return LNV_OK;
    tops = lnv_menu_model_top_menus_(model, &tcount);
    if (tops == NULL || tcount == 0u) return LNV_OK;

    ctx = (LnvAmbCtx_ *)lnv_alloc(alloc, sizeof(LnvAmbCtx_), LNV_ALIGNOF(LnvAmbCtx_));
    if (ctx == NULL) return LNV_ERR_OUT_OF_MEMORY;
    memset(ctx, 0, sizeof(*ctx));
    ctx->alloc = alloc;
    ctx->ui = ui;
    if (ui != NULL) {
        ctx->scope = lnv_ui_focused(ui);
        ctx->edit = lnv_ui_edit_target_for_app_(ui, ctx->scope);
    }
    ctx->next_item_id = 1u;

    /* Detect whether the first visible top menu is already a custom macOS application menu. */
    for (i = 0u; i < tcount; ++i) {
        const LnvMenuModelNode_ *tm = lnv_menu_model_node_at_(tops, i);
        if (lnv_amb_visible_on_macos_(tm)) {
            first_has_app_marker = lnv_amb_submenu_has_app_marker_(tm);
            break;
        }
    }
    ctx->auto_reloc = !first_has_app_marker;

    if (ctx->auto_reloc) {
        size_t off = 0u;
        r = lnv_amb_intern_name_(ctx, "", eff_app_name, &off);
        if (r != LNV_OK) goto fail;
        app_menu_idx = lnv_amb_alloc_node_(ctx, LNV_APP_MENU_ITEM_SUBMENU, LNV_APP_MENU_ROLE_NONE);
        if (app_menu_idx < 0) {
            r = LNV_ERR_LIMIT_EXCEEDED;
            goto fail;
        }
        ctx->nodes[app_menu_idx].label_off = off;
        root_first = root_last = app_menu_idx;
        root_count = 1u;
    }

    for (i = 0u; i < tcount; ++i) {
        const LnvMenuModelNode_ *tm = lnv_menu_model_node_at_(tops, i);
        uint32_t role, cc = 0u;
        const LnvMenuModelNode_ *kids;
        const char *lbl;
        int32_t ti;
        size_t off = 0u;
        if (!lnv_amb_visible_on_macos_(tm) || lnv_menu_model_node_kind_(tm) != LNV_MENU_MODEL_SUBMENU) continue;
        role = lnv_menu_model_node_role_(tm);
        lbl = lnv_menu_model_node_label_(tm, NULL);
        kids = lnv_menu_model_node_children_(tm, &cc);
        r = lnv_amb_intern_label_(ctx, lbl != NULL ? lbl : "", &off);
        if (r != LNV_OK) goto fail;
        ti = lnv_amb_alloc_node_(ctx, LNV_APP_MENU_ITEM_SUBMENU, (LnvAppMenuRole)role);
        if (ti < 0) {
            r = LNV_ERR_LIMIT_EXCEEDED;
            goto fail;
        }
        ctx->nodes[ti].label_off = off;
        if (role == LNV_APP_MENU_ROLE_WINDOW_MENU) ctx->seen_window_menu = true;
        else if (role == LNV_APP_MENU_ROLE_HELP_MENU) ctx->seen_help_menu = true;
        else if (role == LNV_APP_MENU_ROLE_SERVICES) ctx->seen_services = true;
        r = lnv_amb_build_children_(ctx, ti, kids, cc);
        if (r != LNV_OK) goto fail;
        if (ctx->auto_reloc && ctx->nodes[ti].child_count == 0u && !lnv_amb_is_system_submenu_role_(role)) {
            continue; /* drop menu emptied after relocating ABOUT/SETTINGS/QUIT */
        }
        if (root_first < 0) root_first = root_last = ti;
        else {
            ctx->nodes[root_last].next_sibling = ti;
            root_last = ti;
        }
        root_count++;
    }

    if (ctx->auto_reloc && app_menu_idx >= 0) {
        r = lnv_amb_populate_auto_app_menu_(ctx, app_menu_idx, eff_app_name);
        if (r != LNV_OK) goto fail;
    }

    out_plan->alloc = alloc;
    out_plan->auto_app_menu_added = ctx->auto_reloc;
    if (ctx->node_count > 0u) {
        out_plan->items = (LnvAppMenuItem *)lnv_alloc(alloc, (size_t)ctx->node_count * sizeof(LnvAppMenuItem),
                                                      LNV_ALIGNOF(LnvAppMenuItem));
        if (out_plan->items == NULL) {
            r = LNV_ERR_OUT_OF_MEMORY;
            goto fail;
        }
        out_plan->item_cap = ctx->node_count;
    }
    if (ctx->str_len > 0u) {
        out_plan->str_pool = (char *)lnv_alloc(alloc, ctx->str_len, 1u);
        if (out_plan->str_pool == NULL) {
            r = LNV_ERR_OUT_OF_MEMORY;
            goto fail;
        }
        memcpy(out_plan->str_pool, ctx->str_buf, ctx->str_len);
        out_plan->str_len = ctx->str_len;
        out_plan->str_cap = ctx->str_len;
    }
    if (ctx->id_count > 0u) {
        out_plan->id_map = (LnvAppMenuIdEntry_ *)lnv_alloc(alloc, (size_t)ctx->id_count * sizeof(LnvAppMenuIdEntry_),
                                                           LNV_ALIGNOF(LnvAppMenuIdEntry_));
        if (out_plan->id_map == NULL) {
            r = LNV_ERR_OUT_OF_MEMORY;
            goto fail;
        }
        memcpy(out_plan->id_map, ctx->id_tmp, (size_t)ctx->id_count * sizeof(LnvAppMenuIdEntry_));
        for (i = 0u; i < ctx->id_count; ++i) ctx->id_tmp[i].command_name = NULL;
        out_plan->id_count = ctx->id_count;
        out_plan->id_cap = ctx->id_count;
    }

    if (root_count > 0u) {
        out_plan->top_menus = out_plan->items;
        out_plan->top_count = root_count;
        out_plan->item_count = root_count;
        lnv_amb_emit_level_(ctx, root_first, out_plan, out_plan->top_menus);
    }

    lnv_amb_free_ctx_temps_(ctx);
    lnv_free(alloc, ctx, sizeof(LnvAmbCtx_), LNV_ALIGNOF(LnvAmbCtx_));
    return LNV_OK;

fail:
    lnv_app_menu_plan_destroy_(out_plan);
    lnv_amb_free_ctx_temps_(ctx);
    lnv_free(alloc, ctx, sizeof(LnvAmbCtx_), LNV_ALIGNOF(LnvAmbCtx_));
    return r;
}

/* ==== LnvApp bridge wiring =================================================================== */

static bool lnv_amb_has_warned_(const LnvAppMenuBridge_ *b, uint32_t win_id)
{
    uint32_t i;
    for (i = 0u; i < b->warned_count; ++i) {
        if (b->warned_win_ids[i] == win_id) return true;
    }
    return false;
}

static void lnv_amb_mark_warned_(LnvAppMenuBridge_ *b, uint32_t win_id)
{
    if (b->warned_count < LNV_APP_MENU_BRIDGE_MAX_WARNED && !lnv_amb_has_warned_(b, win_id)) {
        b->warned_win_ids[b->warned_count++] = win_id;
    }
}

/* Binds the MenuBars of `w` that have no model or `old`, and hides those that the native menu stands in for.
 * A bar to which the application gave a model of its own is left alone. */
static LnvResult lnv_amb_sync_window_(LnvAppMenuBridge_ *b, LnvWindow *w, const LnvMenuModel *old, uint32_t *out_found)
{
    LnvUi *ui;
    LnvNode bar = {0u};
    LnvResult result = LNV_OK;
    uint32_t cursor = 0u;
    *out_found = 0u;
    if (lnv_app_window_is_aux_or_dead_internal_(w)) return LNV_OK;
    ui = lnv_app_window_ui_internal_(w);
    if (ui == NULL) return LNV_OK;
    while (lnv_menu_bar_next_(ui, &cursor, &bar)) {
        const LnvMenuModel *cur = lnv_menu_bar_model_(ui, bar);
        (*out_found)++;
        /* Both calls may give the focus back and so run code of the application: read `b` each time. */
        if (cur != b->model && (cur == NULL || cur == old)) {
            LnvResult r = lnv_menu_bar_set_model(ui, bar, b->model);
            if (r != LNV_OK && result == LNV_OK) result = r;
        }
        lnv_menu_bar_set_native_hidden_(ui, bar, b->has_plan && b->model != NULL &&
                                                 lnv_menu_bar_model_(ui, bar) == b->model);
    }
    /* A bar that could not be bound gets another try. */
    *lnv_app_window_menu_bar_seq_internal_(w) = lnv_menu_bar_seq_(ui) - (result == LNV_OK ? 0u : 1u);
    return result;
}

static void lnv_amb_warn_missing_(LnvAppMenuBridge_ *b, const LnvWindow *w)
{
    uint32_t wid = lnv_app_window_id_internal_(w);
    if (b->is_macos_native || lnv_amb_has_warned_(b, wid)) return;
    lnv_amb_mark_warned_(b, wid);
    LNV_LOG_WARNF(lnv_app_get_ctx_internal_(b->app), "app",
                  "lnv_app_set_menu_model: window %u has no MenuBar widget; no in-window menu rendered", (unsigned)wid);
}

static LnvResult lnv_amb_sync_all_(LnvAppMenuBridge_ *b, const LnvMenuModel *old)
{
    LnvWindow *w;
    LnvResult result = LNV_OK;
    for (w = lnv_app_first_window_internal_(b->app); w != NULL; w = lnv_app_next_window_internal_(w)) {
        uint32_t found = 0u;
        LnvResult r = lnv_amb_sync_window_(b, w, old, &found);
        if (r != LNV_OK && result == LNV_OK) result = r;
    }
    return result;
}

/* The UI whose commands the native menu shows: of the window in front, or of the window that owns it when it is a
 * floating panel. While no window is in front the menu stays with the last one. */
static LnvUi *lnv_amb_active_ui_(const LnvAppMenuBridge_ *b)
{
    uint32_t fid = lnv_app_focused_window_id_internal_(b->app);
    LnvWindow *w = (fid != 0u) ? lnv_app_find_window_internal_(b->app, fid) : NULL;
    if (w != NULL) w = lnv_app_window_main_internal_(w);
    if (w != NULL && lnv_app_window_ui_internal_(w) != NULL) return lnv_app_window_ui_internal_(w);
    if (b->observed_ui != NULL) return b->observed_ui;
    for (w = lnv_app_first_window_internal_(b->app); w != NULL; w = lnv_app_next_window_internal_(w)) {
        if (!lnv_app_window_is_aux_or_dead_internal_(w) && lnv_app_window_ui_internal_(w) != NULL) {
            return lnv_app_window_ui_internal_(w);
        }
    }
    return NULL;
}

/* The UI in which a choice made while window `wid` was in front runs its command. */
static LnvUi *lnv_amb_target_ui_(const LnvAppMenuBridge_ *b, uint32_t wid, LnvAppMenuRole role)
{
    LnvWindow *w;
    if (wid == 0u) return lnv_amb_active_ui_(b);
    w = lnv_app_find_window_internal_(b->app, wid);
    if (w != NULL) w = lnv_app_window_main_internal_(w);
    /* The window is gone. Its commands must not hit another one, but About, Settings and Quit are the application's. */
    if (w == NULL) return lnv_amb_is_reloc_role_(role) ? lnv_amb_active_ui_(b) : NULL;
    return lnv_app_window_ui_internal_(w) != NULL ? lnv_app_window_ui_internal_(w) : lnv_amb_active_ui_(b);
}

static bool lnv_amb_model_uses_(const LnvMenuModelNode_ *items, uint32_t count, const char *command_name)
{
    uint32_t i;
    for (i = 0u; i < count; ++i) {
        const LnvMenuModelNode_ *n = lnv_menu_model_node_at_(items, i);
        const char *name = lnv_menu_model_node_command_(n, NULL);
        uint32_t cc = 0u;
        const LnvMenuModelNode_ *kids = lnv_menu_model_node_children_(n, &cc);
        if (name != NULL && strcmp(name, command_name) == 0) return true;
        if (cc > 0u && lnv_amb_model_uses_(kids, cc, command_name)) return true;
    }
    return false;
}

/* Only takes note: a new menu for every change would drop the choices that wait behind this event. */
static void lnv_amb_cmd_listener_(LnvUi *ui, LnvCommand cmd, uint32_t changed, void *user)
{
    LnvAppMenuBridge_ *b = (LnvAppMenuBridge_ *)user;
    LnvCommandInfo info = lnv_command_info_default();
    const LnvMenuModelNode_ *tops;
    uint32_t count = 0u;
    if (b->dirty || b->model == NULL || cmd.id == 0u || changed == LNV_COMMAND_CHANGE_ICON) return;
    /* Changes to existence, enabled state, or shortcuts on ANY command (even outside the menu)
     * can shadow, un-shadow, or turn a menu item's key into a chord prefix. */
    if ((changed & (LNV_COMMAND_CHANGE_CREATED | LNV_COMMAND_CHANGE_DESTROYED |
                    LNV_COMMAND_CHANGE_ENABLED | LNV_COMMAND_CHANGE_SHORTCUT)) == 0u) {
        tops = lnv_menu_model_top_menus_(b->model, &count);
        if (lnv_ui_command_get_info(ui, cmd, &info) == LNV_OK && info.name != NULL &&
            !lnv_amb_model_uses_(tops, count, info.name)) {
            return;
        }
    }
    b->dirty = true;
}

static void lnv_amb_observe_ui_(LnvAppMenuBridge_ *b, LnvUi *ui)
{
    if (b->observed_ui != ui) {
        if (b->cmd_listener != 0u) lnv_uiev_remove_internal_cmd_listener_(b->observed_ui, b->cmd_listener);
        b->cmd_listener = 0u;
        b->observed_ui = ui;
    }
    if (ui != NULL && b->cmd_listener == 0u &&
        lnv_uiev_add_internal_cmd_listener_(ui, lnv_amb_cmd_listener_, b, &b->cmd_listener) != LNV_OK) {
        b->cmd_listener = 0u;   /* lnv_app_menu_bridge_flush_ tries again */
    }
}

typedef enum LnvAmbDiff_ {
    LNV_AMB_SAME = 0,
    LNV_AMB_STATES,      /* only enabled or checked, of items the platform can find by id */
    LNV_AMB_OTHER_MENU
} LnvAmbDiff_;

static LnvAmbDiff_ lnv_amb_compare_level_(const LnvAppMenuItem *a, uint32_t an, const LnvAppMenuItem *n, uint32_t nn)
{
    LnvAmbDiff_ diff = LNV_AMB_SAME;
    uint32_t i;
    if (an != nn) return LNV_AMB_OTHER_MENU;
    for (i = 0u; i < an; ++i) {
        LnvAmbDiff_ d;
        if (a[i].item_id != n[i].item_id || a[i].kind != n[i].kind || a[i].role != n[i].role ||
            a[i].shortcut.key != n[i].shortcut.key || a[i].shortcut.mods != n[i].shortcut.mods ||
            (a[i].label_utf8 == NULL) != (n[i].label_utf8 == NULL) ||
            (a[i].label_utf8 != NULL && strcmp(a[i].label_utf8, n[i].label_utf8) != 0)) {
            return LNV_AMB_OTHER_MENU;
        }
        if (a[i].enabled != n[i].enabled || a[i].checked != n[i].checked) {
            if (a[i].item_id == 0u) return LNV_AMB_OTHER_MENU;
            diff = LNV_AMB_STATES;
        }
        d = lnv_amb_compare_level_(a[i].submenu_items, a[i].submenu_count, n[i].submenu_items, n[i].submenu_count);
        if (d == LNV_AMB_OTHER_MENU) return d;
        if (d == LNV_AMB_STATES) diff = d;
    }
    return diff;
}

static LnvAmbDiff_ lnv_amb_compare_plans_(const LnvAppMenuPlan_ *a, const LnvAppMenuPlan_ *n)
{
    uint32_t i;
    /* A changed command_name under the same label and item_id must still bump menu_epoch
     * so activations queued from the previous menu cannot run the replacement command. */
    if (a->id_count != n->id_count) return LNV_AMB_OTHER_MENU;
    for (i = 0u; i < a->id_count; ++i) {
        const LnvAppMenuIdEntry_ *ai = &a->id_map[i];
        const LnvAppMenuIdEntry_ *ni = &n->id_map[i];
        if (ai->item_id != ni->item_id || ai->role != ni->role ||
            ai->command_name_len != ni->command_name_len ||
            (ai->command_name == NULL) != (ni->command_name == NULL) ||
            (ai->command_name != NULL && memcmp(ai->command_name, ni->command_name, ai->command_name_len) != 0)) {
            return LNV_AMB_OTHER_MENU;
        }
    }
    return lnv_amb_compare_level_(a->top_menus, a->top_count, n->top_menus, n->top_count);
}

static LnvResult lnv_amb_push_states_(LnvPlatform *plat, const LnvAppMenuItem *a, const LnvAppMenuItem *n, uint32_t count)
{
    LnvResult r = LNV_OK;
    uint32_t i;
    for (i = 0u; i < count && r == LNV_OK; ++i) {
        if (a[i].enabled != n[i].enabled || a[i].checked != n[i].checked) {
            r = lnv_platform_app_menu_set_item_state(plat, n[i].item_id, n[i].enabled, n[i].checked);
        }
        if (r == LNV_OK) r = lnv_amb_push_states_(plat, a[i].submenu_items, n[i].submenu_items, n[i].submenu_count);
    }
    return r;
}

/* Gives the platform the menu of the model, or its own back when there is none. */
static LnvResult lnv_amb_update_native_(LnvAppMenuBridge_ *b)
{
    LnvPlatform *plat = lnv_app_get_platform_internal_(b->app);
    LnvUi *ui = (b->model != NULL) ? lnv_amb_active_ui_(b) : NULL;
    LnvAppMenuPlan_ next;
    LnvNode next_scope = {0u};
    uint64_t next_km_gen = 0u;
    LnvResult r = LNV_OK;

    b->dirty = false;
    b->retry_ns = 0;
    memset(&next, 0, sizeof(next));
    lnv_amb_observe_ui_(b, ui);
    if (ui != NULL) {
        next_scope = lnv_ui_focused(ui);
        next_km_gen = lnv_ui_keymap_gen_(ui);
        b->place = lnv_ui_command_place_(ui, next_scope);
        b->edit = lnv_ui_edit_target_for_app_(ui, next_scope);
    }
    if (b->model != NULL) {
        r = lnv_app_menu_translate_model_(lnv_app_get_alloc_internal_(b->app), b->model, ui,
                                          lnv_app_get_name_internal_(b->app), &next);
        if (r == LNV_OK) {
            LnvAmbDiff_ diff = b->has_plan ? lnv_amb_compare_plans_(&b->plan, &next)
                                           : LNV_AMB_OTHER_MENU;
            if (diff == LNV_AMB_STATES &&
                lnv_amb_push_states_(plat, b->plan.top_menus, next.top_menus, next.top_count) != LNV_OK) {
                diff = LNV_AMB_OTHER_MENU;   /* the host cannot do that, or not now */
            }
            if (diff == LNV_AMB_OTHER_MENU) {
                r = lnv_platform_set_app_menu(plat, next.top_menus, next.top_count, &b->menu_epoch);
            }
        }
        if (r == LNV_OK) {
            if (b->has_plan) lnv_app_menu_plan_destroy_(&b->plan);
            b->plan = next;
            b->has_plan = true;
            b->scope = next_scope;
            b->keymap_gen = next_km_gen;
            return LNV_OK;
        }
        lnv_app_menu_plan_destroy_(&next);
        if (r == LNV_ERR_PRECONDITION) {
            b->dirty = true;   /* the platform is in the middle of a drag */
            return r;
        }
        if (r == LNV_ERR_OUT_OF_MEMORY) b->retry_ns = lnv_time_now_ns() + LNV_AMB_RETRY_NS_;
    }
    /* No menu of ours, and none that is out of date: the MenuBars show the model instead. */
    if (b->has_plan) {
        LnvResult reset = lnv_platform_set_app_menu(plat, NULL, 0u, NULL);
        if (reset != LNV_OK) {
            b->dirty = true;
            return r != LNV_OK ? r : reset;
        }
        lnv_app_menu_plan_destroy_(&b->plan);
        b->has_plan = false;
    }
    b->scope = next_scope;
    b->keymap_gen = next_km_gen;
    return r;
}

static void lnv_amb_model_obs_cb_(const LnvMenuModel *model, bool destroyed, void *user)
{
    LnvAppMenuBridge_ *b = (LnvAppMenuBridge_ *)user;
    LNV_UNUSED(model);
    if (destroyed) {   /* the MenuBars watch the model themselves */
        b->model = NULL;
        b->model_obs_id = 0u;
    }
    b->dirty = true;
}

void lnv_app_menu_bridge_destroy_(LnvApp *app)
{
    LnvAppMenuBridge_ **slot = lnv_app_menu_bridge_slot_(app);
    LnvAppMenuBridge_ *b = (slot != NULL) ? *slot : NULL;
    if (b == NULL) return;
    lnv_amb_observe_ui_(b, NULL);
    if (b->model != NULL && b->model_obs_id != 0u) {
        lnv_menu_model_unsubscribe_(b->model, b->model_obs_id);
        b->model = NULL;
        b->model_obs_id = 0u;
    }
    if (b->has_plan) {
        lnv_app_menu_plan_destroy_(&b->plan);
        b->has_plan = false;
    }
    lnv_free(lnv_app_get_alloc_internal_(app), b, sizeof(LnvAppMenuBridge_), LNV_ALIGNOF(LnvAppMenuBridge_));
    *slot = NULL;
}

static LnvAppMenuBridge_ *lnv_amb_of_(LnvApp *app)
{
    LnvAppMenuBridge_ **slot = lnv_app_menu_bridge_slot_(app);
    return (slot != NULL) ? *slot : NULL;
}

void lnv_app_menu_bridge_on_window_focus_(LnvApp *app, LnvWindow *w)
{
    LnvAppMenuBridge_ *b = lnv_amb_of_(app);
    LnvUi *ui;
    LnvNode bar = {0u};
    uint32_t cursor = 0u;
    if (b == NULL || b->model == NULL || lnv_app_window_is_aux_or_dead_internal_(w)) return;
    ui = lnv_app_window_ui_internal_(w);
    if (ui != NULL && !lnv_menu_bar_next_(ui, &cursor, &bar)) lnv_amb_warn_missing_(b, w);
}

void lnv_app_menu_bridge_on_window_destroyed_(LnvApp *app, LnvWindow *w)
{
    LnvAppMenuBridge_ *b = lnv_amb_of_(app);
    if (b != NULL && b->observed_ui != NULL && b->observed_ui == lnv_app_window_ui_internal_(w)) {
        lnv_amb_observe_ui_(b, NULL);
        b->dirty = true;   /* its commands are gone, also when no other window is left */
    }
}

void lnv_app_menu_bridge_bind_new_bars_(LnvApp *app, LnvWindow *w)
{
    LnvAppMenuBridge_ *b = lnv_amb_of_(app);
    uint32_t found;
    if (b == NULL || b->model == NULL || lnv_app_window_is_aux_or_dead_internal_(w)) return;
    if (lnv_app_window_ui_internal_(w) == NULL) return;
    if (*lnv_app_window_menu_bar_seq_internal_(w) == lnv_menu_bar_seq_(lnv_app_window_ui_internal_(w))) return;
    (void)lnv_amb_sync_window_(b, w, b->model, &found);
}

void lnv_app_menu_bridge_flush_(LnvApp *app)
{
    LnvAppMenuBridge_ *b = lnv_amb_of_(app);
    LnvWindow *w;
    LnvUi *ui;
    bool shown;
    if (b == NULL) return;
    for (w = lnv_app_first_window_internal_(app); w != NULL; w = lnv_app_next_window_internal_(w)) {
        lnv_app_menu_bridge_bind_new_bars_(app, w);
    }
    if (!b->is_macos_native || (b->model == NULL && !b->has_plan)) return;
    for (w = lnv_app_first_window_internal_(app); w != NULL; w = lnv_app_next_window_internal_(w)) {
        if (!lnv_app_window_is_aux_or_dead_internal_(w) && lnv_app_window_ui_internal_(w) != NULL && !lnv_app_window_updates_internal_(app, w)) {
            lnv_ui_run_choices_for_app_(lnv_app_window_ui_internal_(w));
        }
    }
    ui = lnv_amb_active_ui_(b);
    if (ui != NULL && ui == b->observed_ui && b->cmd_listener == 0u) {
        /* There was no memory for the listener. Making the whole menu again every frame would not help; once the
         * listener is there, the menu is made again for what was missed. */
        lnv_amb_observe_ui_(b, ui);
        if (b->cmd_listener != 0u) b->dirty = true;
    }
    if (b->retry_ns != 0 && lnv_time_now_ns() >= b->retry_ns) b->dirty = true;
    if (!b->dirty && ui == b->observed_ui && (ui == NULL || lnv_ui_keymap_gen_(ui) == b->keymap_gen)) {
        const LnvNode focus = ui != NULL ? lnv_ui_focused(ui) : b->scope;
        /* Another focus with the same commands around it makes the same menu, and a big one takes milliseconds to make. */
        if (focus.id == b->scope.id ||
            (lnv_ui_command_place_(ui, focus) == b->place && lnv_ui_edit_target_for_app_(ui, focus) == b->edit)) {
            b->scope = focus;
            return;
        }
    }
    shown = b->has_plan;
    (void)lnv_amb_update_native_(b);
    if (b->has_plan != shown) (void)lnv_amb_sync_all_(b, b->model);
}

int64_t lnv_app_menu_bridge_deadline_(const LnvApp *app)
{
    const LnvAppMenuBridge_ *b = *lnv_app_menu_bridge_slot_((LnvApp *)(uintptr_t)app);
    return b != NULL && b->retry_ns != 0 ? b->retry_ns : INT64_MAX;
}

bool lnv_app_menu_bridge_find_command_(LnvApp *app, const LnvEvent *ev, LnvUi **out_ui, LnvCommand *out_command)
{
    const LnvAppMenuBridge_ *b = lnv_amb_of_(app);
    uint32_t i;
    if (b == NULL || !b->has_plan || ev->u.app_menu.item_id == 0u || ev->u.app_menu.menu_epoch != b->menu_epoch) {
        return false;
    }
    for (i = 0u; i < b->plan.id_count; ++i) {
        const LnvAppMenuIdEntry_ *ie = &b->plan.id_map[i];
        if (ie->item_id != ev->u.app_menu.item_id) continue;
        if (ie->command_name == NULL) return false;
        *out_ui = lnv_amb_target_ui_(b, ev->u.app_menu.target_window_id, ie->role);
        return *out_ui != NULL &&
               lnv_ui_find_command(*out_ui, ie->command_name, lnv_ui_focused(*out_ui), out_command) == LNV_OK &&
               out_command->id != 0u;
    }
    return false;
}

static void lnv_amb_note_native_checked_(LnvAppMenuBridge_ *b, const LnvEvent *ev)
{
    uint32_t i;
    if (b == NULL || !b->has_plan || ev->u.app_menu.menu_epoch != b->menu_epoch) return;
    for (i = 0u; i < b->plan.item_count; ++i) {
        if (b->plan.items[i].item_id == ev->u.app_menu.item_id) {
            if (b->plan.items[i].kind == LNV_APP_MENU_ITEM_CHECKBOX) {
                b->plan.items[i].checked = ev->u.app_menu.checked;
                b->dirty = true;
            }
            break;
        }
    }
}

bool lnv_app_menu_bridge_on_activated_(LnvApp *app, const LnvEvent *ev)
{
    LnvUi *ui = NULL;
    LnvCommand cmd = {0u};
    bool found = lnv_app_menu_bridge_find_command_(app, ev, &ui, &cmd);
    /* Save, right after a letter was typed: the letter still waits for the next update, and is to be in the file. */
    if (found && (!lnv_ui_has_events_for_app_(ui) ||
                  lnv_ui_push_edit_role_for_app_(ui, LNV_VIEWPORT_MAIN, ev, cmd) != LNV_OK) &&
        lnv_ui_command_is_enabled(ui, cmd)) {
        (void)lnv_ui_command_execute(ui, cmd);
    }
    /* The OS already flipped a checkbox item before sending the event; record that state and mark
     * dirty so the next flush restores it if the command kept its previous checked value. */
    lnv_amb_note_native_checked_(lnv_amb_of_(app), ev);
    return found;
}

LnvResult lnv_app_set_menu_model(LnvApp *app, const LnvMenuModel *model)
{
    LnvAppMenuBridge_ **slot;
    LnvAppMenuBridge_ *b;
    LnvPlatformCapsEx cx = lnv_platform_caps_ex_default();
    LnvMenuModelObsId_ new_obs = 0u;
    const LnvMenuModel *old;
    LnvWindow *w;
    LnvResult r, bound;

    LNV_VERIFY_ARG(app != NULL);
    r = lnv_app_enter_for_bridge_(app, "lnv_app_set_menu_model");
    if (r != LNV_OK) return r;
    if (lnv_app_busy_for_bridge_(app)) {
        return lnv_context_fail(lnv_app_get_ctx_internal_(app), LNV_ERR_PRECONDITION,
                                "lnv_app_set_menu_model: called from inside a callback");
    }
    slot = lnv_app_menu_bridge_slot_(app);
    b = *slot;
    if (b == NULL) {
        const LnvAllocator *alloc = lnv_app_get_alloc_internal_(app);
        if (model == NULL) return LNV_OK;
        b = (LnvAppMenuBridge_ *)lnv_alloc(alloc, sizeof(LnvAppMenuBridge_), LNV_ALIGNOF(LnvAppMenuBridge_));
        if (b == NULL) {
            return lnv_context_fail(lnv_app_get_ctx_internal_(app), LNV_ERR_OUT_OF_MEMORY,
                                    "lnv_app_set_menu_model: out of memory");
        }
        memset(b, 0, sizeof(*b));
        b->app = app;
        (void)lnv_platform_caps_ex(lnv_app_get_platform_internal_(app), &cx);
        b->is_macos_native = cx.app_menu;
        *slot = b;
    }
    old = b->model;
    if (model != NULL && model != old) {
        r = lnv_menu_model_subscribe_(model, lnv_amb_model_obs_cb_, b, &new_obs);
        if (r != LNV_OK) return r;
    }
    if (model != old) {
        if (old != NULL) lnv_menu_model_unsubscribe_(old, b->model_obs_id);
        b->model = model;
        b->model_obs_id = new_obs;
        b->warned_count = 0u;
    }
    /* Not later, as after other changes: the caller learns whether the platform takes the menu. First, because
     * a MenuBar is hidden only when the native menu is really there. */
    r = b->is_macos_native ? lnv_amb_update_native_(b) : LNV_OK;
    lnv_app_hold_for_bridge_(app);
    bound = lnv_amb_sync_all_(b, old);
    for (w = lnv_app_first_window_internal_(app); w != NULL; w = lnv_app_next_window_internal_(w)) {
        lnv_app_menu_bridge_on_window_focus_(app, w);   /* warns about a window without a MenuBar */
    }
    lnv_app_release_for_bridge_(app);
    return r != LNV_OK ? r : bound;
}
