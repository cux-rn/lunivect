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
#define LNV_WMB_MORE_W     28.0f
#define LNV_WMB_MAX_TOP    LNV_MENU_MODEL_MAX_TOP_MENUS
/* The button that holds the menus which do not fit. It takes the index after the last possible top menu. */
#define LNV_WMB_MORE       ((int32_t)LNV_WMB_MAX_TOP)
#define LNV_WMB_NONE       (-1)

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

/* One command item of the open dropdown. It copies the name: the model may change while a click is on its way. */
typedef struct LnvWmbDropItem_ {
    LnvNode item;
    LnvSubscription click_sub;
    uint32_t role;
    LnvCommand cmd;               /* what the item shows now, {0} if the name does not resolve */
    bool fixed_label;             /* the model gives the label, not the command */
    size_t command_name_len;
    char command_name[LNV_UI_MAX_COMMAND_STR_BYTES + 1u];
} LnvWmbDropItem_;

typedef struct LnvWmbDropMenu_ {
    LnvNode menu;
    LnvSubscription key_subs[2];
} LnvWmbDropMenu_;

typedef struct LnvUiMenuBarState_ {
    LnvNode self_handle;
    LnvUi *ui;
    const LnvMenuModel *model;
    LnvMenuModelObsId_ model_obs_id;
    LnvWmbTopItem_ tops[LNV_WMB_MAX_TOP];
    uint32_t top_count;
    uint32_t visible_count;       /* the first ones have a button, the others are behind "more" */
    LnvRect more_rect;
    int32_t hovered_idx;          /* a button: top index or LNV_WMB_MORE */
    int32_t active_idx;           /* the button selected in menu mode */
    int32_t open_top;             /* whose dropdown is open; LNV_WMB_MORE is the list of the hidden ones */
    int32_t dismissed_idx;        /* the button whose dropdown the current press has just closed */
    bool active;                  /* menu mode */
    bool keyboard;                /* menu mode was entered through the bar, which has the focus */
    bool left_alt_armed;
    bool right_alt_down;
    bool alt_held;
    bool hidden_for_native_menu;
    bool relayout_pending;        /* the buttons moved under an open dropdown */
    bool model_pending;           /* model changed or destroyed while UI was read-only (KI-1281) */
    LnvUiLate_ model_late;
    LnvNode previous_focus;
    LnvNode scope;                /* previous_focus of the last dropdown; its click runs after menu mode has ended */
    LnvNode open_menu;
    LnvNode sub_root;
    LnvSubscription root_subs[4];
    LnvSubscription popup_closed_sub;
    uint64_t cmd_listener;
    LnvWmbDropItem_ *drop_items;
    uint32_t drop_item_count;
    uint32_t drop_item_cap;
    LnvWmbDropMenu_ *drop_menus;  /* the dropdown and its submenus */
    uint32_t drop_menu_count;
    uint32_t drop_menu_cap;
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

/* NULL once the bar is gone. Look it up again after any call that may run user code. */
static LnvUiMenuBarState_ *lnv_wmb_state_(const LnvUi *ui, LnvNode bar)
{
    LnvUiNode_ *n = lnv_ui_get_node_(ui, bar);
    return lnv_wmb_is_menu_bar_(n) ? (LnvUiMenuBarState_ *)n->widget_state : NULL;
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

/* ==== Buttons ================================================================================ */

static bool lnv_wmb_has_more_(const LnvUiMenuBarState_ *st)
{
    return st->visible_count < st->top_count;
}

/* The button a top menu hangs from. */
static int32_t lnv_wmb_button_of_(const LnvUiMenuBarState_ *st, int32_t top)
{
    if (top < 0 || (uint32_t)top < st->visible_count) return top;
    return LNV_WMB_MORE;
}

static bool lnv_wmb_button_valid_(const LnvUiMenuBarState_ *st, int32_t button)
{
    if (button == LNV_WMB_MORE) return lnv_wmb_has_more_(st);
    return button >= 0 && (uint32_t)button < st->visible_count;
}

static int32_t lnv_wmb_step_button_(const LnvUiMenuBarState_ *st, int32_t button, int32_t dir)
{
    int32_t n = (int32_t)st->visible_count + (lnv_wmb_has_more_(st) ? 1 : 0);
    int32_t pos;
    if (n == 0) return LNV_WMB_NONE;
    if (!lnv_wmb_button_valid_(st, button)) pos = (dir > 0) ? 0 : n - 1;
    else pos = ((button == LNV_WMB_MORE ? n - 1 : button) + dir + n) % n;
    return (uint32_t)pos < st->visible_count ? pos : LNV_WMB_MORE;
}

static int32_t lnv_wmb_first_button_(const LnvUiMenuBarState_ *st)
{
    if (st->visible_count > 0u) return 0;
    return lnv_wmb_has_more_(st) ? LNV_WMB_MORE : LNV_WMB_NONE;
}

static bool lnv_wmb_in_rect_(LnvRect r, LnvVec2 pt)
{
    return pt.x >= r.x && pt.x < r.x + r.w && pt.y >= r.y && pt.y < r.y + r.h;
}

/* `pt` is in the bar's own space, like the rectangles. */
static int32_t lnv_wmb_hit_button_(const LnvUiMenuBarState_ *st, LnvVec2 pt)
{
    uint32_t i;
    for (i = 0u; i < st->visible_count; ++i) {
        if (lnv_wmb_in_rect_(st->tops[i].rect, pt)) return (int32_t)i;
    }
    if (lnv_wmb_has_more_(st) && lnv_wmb_in_rect_(st->more_rect, pt)) return LNV_WMB_MORE;
    return LNV_WMB_NONE;
}

static void lnv_wmb_select_button_(LnvUi *ui, LnvUiMenuBarState_ *st, int32_t button)
{
    if (st->active_idx == button) return;
    st->active_idx = button;
    lnv_ui_mark_node_dirty_handle_(ui, st->self_handle, LNV_UI_DIRTY_RENDER | LNV_UI_DIRTY_SEMANTICS);
    if (ui->focused_node.id == st->self_handle.id) lnv_uisem_notify_focus_(ui);
}

/* Hidden, disabled and covered bars leave the keyboard alone. */
static bool lnv_wmb_takes_keys_(const LnvUi *ui, const LnvUiNode_ *n, const LnvUiMenuBarState_ *st)
{
    LnvNode modal;
    if (st->top_count == 0u || lnv_wmb_is_hidden_(ui, n, st)) return false;
    if (!lnv_uiev_node_is_focusable_ext_(ui, n->self_handle)) return false;
    modal = lnv_uipop_top_modal_(ui, lnv_ui_node_viewport_(ui, n->self_handle));
    return modal.id == 0u || lnv_uiev_is_ancestor_ext_(ui, modal, n->self_handle);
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
    st->visible_count = st->top_count;   /* until the next layout */
    st->hovered_idx = LNV_WMB_NONE;
    st->active_idx = LNV_WMB_NONE;
    st->dismissed_idx = LNV_WMB_NONE;
}

/* ==== Standard Roles ========================================================================= */

/* The label of an item that has neither its own nor a command's. */
static const char *lnv_wmb_role_label_(uint32_t role)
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
    case LNV_APP_MENU_ROLE_TOGGLE_FULLSCREEN: return "Toggle Full Screen";
    default:                                  return NULL;
    }
}

static LnvKey lnv_wmb_edit_role_key_(uint32_t role)
{
    switch (role) {
    case LNV_APP_MENU_ROLE_UNDO:       return (LnvKey)'z';
    case LNV_APP_MENU_ROLE_REDO:       return (LnvKey)'y';
    case LNV_APP_MENU_ROLE_CUT:        return (LnvKey)'x';
    case LNV_APP_MENU_ROLE_COPY:       return (LnvKey)'c';
    case LNV_APP_MENU_ROLE_PASTE:      return (LnvKey)'v';
    case LNV_APP_MENU_ROLE_SELECT_ALL: return (LnvKey)'a';
    default:                           return LNV_KEY_UNKNOWN;
    }
}

uint32_t lnv_ui_edit_target_for_app_(const LnvUi *ui, LnvNode node)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, node);
    const LnvUiClassEntry_ *cls = n != NULL ? lnv_uireg_class_by_slot_(ui, n->class_slot) : NULL;
    if (cls == NULL) return LNV_UI_EDIT_COMMAND;
    if (cls->id == LNV_WIDGET_TEXT_FIELD || cls->id == LNV_WIDGET_TEXT_AREA) return LNV_UI_EDIT_TEXT;
    for (; cls->id >= LNV_UI_CUSTOM_ID_FIRST; cls = lnv_ui_extended_(ui, cls)) { /* its base, extended or not */
        if ((cls->own_cb & LNV_UI_CB_(event)) != 0u) return LNV_UI_EDIT_ASK;
    }
    return LNV_UI_EDIT_COMMAND;
}

/* Whom to ask before the item's command (RFC-0028 §2.3, RFC-0043 §10.3). */
static uint32_t lnv_wmb_edit_target_(const LnvUi *ui, LnvNode node, uint32_t role)
{
    return lnv_wmb_edit_role_key_(role) != LNV_KEY_UNKNOWN ? lnv_ui_edit_target_for_app_(ui, node) : LNV_UI_EDIT_COMMAND;
}

/* Gives `role` to a text control or a widget of the application as the key it stands for. False when it has no use for it.
 * The key goes to the widget alone: through the event queue a command shortcut could run as well. */
static bool lnv_wmb_edit_(LnvUi *ui, LnvNode node, uint32_t role)
{
    LnvEvent in;
    LnvUiEvent ev;
    if (lnv_wmb_edit_target_(ui, node, role) == LNV_UI_EDIT_COMMAND || !lnv_uiev_node_is_focusable_ext_(ui, node)) return false;
    memset(&in, 0, sizeof(in));
    in.type = LNV_EVENT_KEY_DOWN;
    in.timestamp_ns = ui->has_frame ? ui->frame.time_ns : 0;
    in.u.key.key = lnv_wmb_edit_role_key_(role);
    in.u.key.mods = LNV_MOD_PRIMARY;
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_UI_EVENT_KEY_DOWN;
    ev.phase = LNV_PHASE_TARGET;
    ev.target = node;
    ev.current = node;
    ev.timestamp_ns = in.timestamp_ns;
    ev.input = &in;
    return lnv_uiev_ask_class_(ui, node, &ev);
}

/* ==== Dropdown =============================================================================== */

/* Sets what the item shows from its command. `gone` is a command that is being destroyed but can still be found. */
static LnvResult lnv_wmb_sync_item_(LnvUi *ui, const LnvUiMenuBarState_ *st, LnvWmbDropItem_ *it, LnvCommand gone)
{
    LnvCommandInfo info = lnv_command_info_default();
    LnvCommand cmd = {0u};
    LnvNode scope = {0u};
    bool in_scope = false, known = false, text, enabled;
    uint32_t target;
    LnvResult r = LNV_OK;

    if (lnv_ui_get_node_(ui, st->scope) != NULL) scope = st->scope;
    if (it->command_name_len > 0u) {
        in_scope = lnv_ui_find_command(ui, it->command_name, scope, &cmd) == LNV_OK && cmd.id != 0u && cmd.id != gone.id;
        /* One bound elsewhere still tells the name and the icon, as in the ToolBar. */
        known = in_scope || (lnv_uiev_find_any_command_(ui, it->command_name, &cmd) && cmd.id != 0u);
        if (known && lnv_ui_command_get_info(ui, cmd, &info) != LNV_OK) known = in_scope = false;
    }
    it->cmd.id = in_scope ? cmd.id : 0u;

    if (!it->fixed_label) {
        char label[LNV_MENU_MODEL_MAX_LABEL_BYTES + 1u];
        const char *raw = (known && info.label != NULL && info.label[0] != '\0') ? info.label : NULL;
        if (raw == NULL) raw = lnv_wmb_role_label_(it->role);
        if (raw == NULL) raw = it->command_name;
        (void)lnv_w_strip_mnemonic_(raw, strlen(raw), label, sizeof(label));
        r = lnv_node_set_string(ui, it->item, LNV_PROP_TEXT, label);
    }
    if (r == LNV_OK) {
        r = lnv_node_set_string(ui, it->item, LNV_PROP_ICON_NAME,
                                (known && info.icon_name != NULL) ? info.icon_name : "");
    }
    if (r == LNV_OK) r = lnv_node_set_bool(ui, it->item, LNV_PROP_CHECKABLE, in_scope && info.checkable);
    if (r == LNV_OK) r = lnv_node_set_bool(ui, it->item, LNV_PROP_CHECKED, in_scope && info.checkable && info.checked);

    /* A text control takes the role whatever state the command is in, so the item must not follow the command. Of a widget of the
     * application nobody knows whether it has a use for it: a command that is there decides, and what is off stays off. */
    target = lnv_wmb_edit_target_(ui, st->scope, it->role);
    text = target == LNV_UI_EDIT_TEXT || (target == LNV_UI_EDIT_ASK && !in_scope);
    enabled = text || (in_scope && info.enabled);
    if (r == LNV_OK && in_scope && !text) {
        LnvValue v;
        memset(&v, 0, sizeof(v));
        v.type = LNV_VALUE_COMMAND;
        v.u.command = cmd;
        r = lnv_node_set(ui, it->item, LNV_PROP_COMMAND, &v);
    } else if (r == LNV_OK) {
        r = lnv_node_clear(ui, it->item, LNV_PROP_COMMAND);
    }
    if (r == LNV_OK && text) {
        LnvKeyChord chord;
        char keys[64];
        size_t len = 0u;
        memset(&chord, 0, sizeof(chord));
        chord.first.key = lnv_wmb_edit_role_key_(it->role);
        chord.first.mods = LNV_MOD_PRIMARY;
        if (lnv_ui_keymap_format_chord(ui, chord, keys, sizeof(keys), &len) == LNV_OK) {
            r = lnv_node_set_string(ui, it->item, LNV_PROP_SHORTCUT_TEXT, keys);
        }
    }
    if (r == LNV_OK) r = lnv_node_set_bool(ui, it->item, LNV_PROP_ENABLED, enabled);
    return r;
}

/* The open dropdown follows its commands. Only the items of the changed command are touched, the menu stays. */
static void lnv_wmb_command_changed_(LnvUi *ui, LnvCommand cmd, uint32_t changed, void *user)
{
    LnvUiMenuBarState_ *st = (LnvUiMenuBarState_ *)user;
    LnvNode bar = st->self_handle;
    LnvCommandInfo info = lnv_command_info_default();
    LnvCommand gone = {0u};
    const char *name = NULL;
    uint32_t i;
    if (cmd.id == 0u || lnv_wmb_state_(ui, bar) == NULL || st->model_pending || st->open_menu.id == 0u) return;
    if (lnv_ui_command_get_info(ui, cmd, &info) == LNV_OK) name = info.name;
    if (changed == LNV_COMMAND_CHANGE_DESTROYED) gone = cmd;
    for (i = 0u; i < st->drop_item_count; ++i) {
        LnvWmbDropItem_ *it = &st->drop_items[i];
        if (it->cmd.id == cmd.id || (name != NULL && strcmp(name, it->command_name) == 0)) {
            (void)lnv_wmb_sync_item_(ui, st, it, gone);
        }
    }
}

static uint32_t lnv_wmb_count_commands_(const LnvMenuModelNode_ *items, uint32_t count)
{
    uint32_t i, n = 0u;
    for (i = 0u; i < count; ++i) {
        if (items[i].kind == LNV_MENU_MODEL_COMMAND) n++;
        else if (items[i].kind == LNV_MENU_MODEL_SUBMENU) {
            n += lnv_wmb_count_commands_(items[i].children, items[i].child_count);
        }
    }
    return n;
}

static void lnv_wmb_item_click_cb_(LnvUi *ui, LnvUiEvent *ev, void *user);
static void lnv_wmb_key_cb_(LnvUi *ui, LnvUiEvent *ev, void *user);

/* A new detached Menu that the bar owns. Keys go to the popup with the focus, never to the root of the window. */
static LnvResult lnv_wmb_new_menu_(LnvUi *ui, LnvUiMenuBarState_ *st, LnvNode *out_menu)
{
    LnvNode menu = {0u};
    LnvWmbDropMenu_ *dm;
    LnvResult r;
    if (st->drop_menu_count == st->drop_menu_cap) {
        uint32_t cap = st->drop_menu_cap == 0u ? 4u : st->drop_menu_cap * 2u;
        LnvWmbDropMenu_ *nb = (LnvWmbDropMenu_ *)lnv_alloc_array(ui->alloc, cap, sizeof(LnvWmbDropMenu_),
                                                                 LNV_ALIGNOF(LnvWmbDropMenu_));
        if (nb == NULL) return LNV_ERR_OUT_OF_MEMORY;
        if (st->drop_menus != NULL) {
            memcpy(nb, st->drop_menus, (size_t)st->drop_menu_count * sizeof(LnvWmbDropMenu_));
            lnv_free(ui->alloc, st->drop_menus, (size_t)st->drop_menu_cap * sizeof(LnvWmbDropMenu_),
                     LNV_ALIGNOF(LnvWmbDropMenu_));
        }
        st->drop_menus = nb;
        st->drop_menu_cap = cap;
    }
    r = lnv_node_create(ui, LNV_WIDGET_MENU, &menu);
    if (r != LNV_OK) return r;
    dm = &st->drop_menus[st->drop_menu_count++];
    memset(dm, 0, sizeof(*dm));
    dm->menu = menu;
    r = lnv_node_on(ui, menu, LNV_UI_EVENT_KEY_DOWN, 0u, lnv_wmb_key_cb_, st, &dm->key_subs[0]);
    if (r == LNV_OK) r = lnv_node_on(ui, menu, LNV_UI_EVENT_KEY_UP, 0u, lnv_wmb_key_cb_, st, &dm->key_subs[1]);
    *out_menu = menu;
    return r;
}

static LnvResult lnv_wmb_new_item_(LnvUi *ui, LnvNode menu, LnvWidgetClassId widget, LnvNode *out_item)
{
    LnvNode item = {0u};
    LnvResult r = lnv_node_create(ui, widget, &item);
    if (r != LNV_OK) return r;
    r = lnv_node_append(ui, menu, item);
    if (r != LNV_OK) {
        lnv_node_destroy(ui, item);
        return r;
    }
    if (out_item != NULL) *out_item = item;
    return LNV_OK;
}

static LnvResult lnv_wmb_fill_menu_(LnvUi *ui, LnvUiMenuBarState_ *st, LnvNode menu,
                                    const LnvMenuModelNode_ *items, uint32_t count);

/* An item that opens `items` to the side. */
static LnvResult lnv_wmb_add_submenu_(LnvUi *ui, LnvUiMenuBarState_ *st, LnvNode menu, const char *label,
                                      const LnvMenuModelNode_ *items, uint32_t count)
{
    LnvNode item = {0u}, sub = {0u};
    LnvValue v;
    LnvResult r = lnv_wmb_new_item_(ui, menu, LNV_WIDGET_MENU_ITEM, &item);
    if (r == LNV_OK) r = lnv_node_set_string(ui, item, LNV_PROP_TEXT, label);
    if (r == LNV_OK) r = lnv_wmb_new_menu_(ui, st, &sub);
    if (r == LNV_OK) r = lnv_wmb_fill_menu_(ui, st, sub, items, count);
    if (r != LNV_OK) return r;
    if (lnv_node_first_child(ui, sub).id == 0u) return lnv_node_set_bool(ui, item, LNV_PROP_ENABLED, false);
    /* MenuItem has no children: the submenu stays detached and hangs on this property. */
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_NODE;
    v.u.node = sub;
    return lnv_node_set(ui, item, LNV_PROP_SUBMENU, &v);
}

static LnvResult lnv_wmb_add_command_(LnvUi *ui, LnvUiMenuBarState_ *st, LnvNode menu, const LnvMenuModelNode_ *mn)
{
    LnvWmbDropItem_ *it;
    LnvNode item = {0u};
    LnvCommand none = {0u};
    LnvResult r = lnv_wmb_new_item_(ui, menu, LNV_WIDGET_MENU_ITEM, &item);
    if (r != LNV_OK) return r;
    LNV_ASSERT(st->drop_item_count < st->drop_item_cap);
    it = &st->drop_items[st->drop_item_count++];
    memset(it, 0, sizeof(*it));
    it->item = item;
    it->role = mn->role;
    if (mn->command_name != NULL && mn->command_name_len <= LNV_UI_MAX_COMMAND_STR_BYTES) {
        memcpy(it->command_name, mn->command_name, mn->command_name_len);
        it->command_name_len = mn->command_name_len;
    }
    if (mn->label_utf8 != NULL && mn->label_len > 0u) {
        char label[LNV_MENU_MODEL_MAX_LABEL_BYTES + 1u];
        (void)lnv_w_strip_mnemonic_(mn->label_utf8, mn->label_len, label, sizeof(label));
        it->fixed_label = true;
        r = lnv_node_set_string(ui, item, LNV_PROP_TEXT, label);
    }
    if (r == LNV_OK) r = lnv_wmb_sync_item_(ui, st, it, none);
    if (r == LNV_OK) r = lnv_node_on(ui, item, LNV_UI_EVENT_CLICK, 0u, lnv_wmb_item_click_cb_, st, &it->click_sub);
    return r;
}

static LnvResult lnv_wmb_fill_menu_(LnvUi *ui, LnvUiMenuBarState_ *st, LnvNode menu,
                                    const LnvMenuModelNode_ *items, uint32_t count)
{
    uint32_t i;
    bool any = false, separate = false;
    for (i = 0u; i < count; ++i) {
        const LnvMenuModelNode_ *mn = &items[i];
        LnvResult r = LNV_OK;
        if (!lnv_wmb_visible_on_platform_(mn)) continue;
        if (mn->kind == LNV_MENU_MODEL_SEPARATOR) {
            separate = any;   /* only between two items: filtered items may leave several in a row or one at an end */
            continue;
        }
        if (separate) r = lnv_wmb_new_item_(ui, menu, LNV_WIDGET_MENU_SEPARATOR, NULL);
        separate = false;
        if (r != LNV_OK) return r;
        if (mn->kind == LNV_MENU_MODEL_SUBMENU) {
            char label[LNV_MENU_MODEL_MAX_LABEL_BYTES + 1u];
            (void)lnv_w_strip_mnemonic_(mn->label_utf8, mn->label_len, label, sizeof(label));
            r = lnv_wmb_add_submenu_(ui, st, menu, label, mn->children, mn->child_count);
        } else {
            r = lnv_wmb_add_command_(ui, st, menu, mn);
        }
        if (r != LNV_OK) return r;
        any = true;
    }
    return LNV_OK;
}

/* Takes the dropdown off the screen; menu mode goes on. The nodes stay for a click that is on its way.
 * Runs focus handlers. */
static void lnv_wmb_drop_close_(LnvUi *ui, LnvUiMenuBarState_ *st)
{
    LnvNode menu = st->open_menu;
    st->open_menu.id = 0u;   /* first: the POPUP_CLOSED handler is for the ways of closing that are not ours */
    st->open_top = LNV_WMB_NONE;
    if (st->popup_closed_sub.id != 0u) {
        lnv_ui_unsubscribe(ui, st->popup_closed_sub);
        st->popup_closed_sub.id = 0u;
    }
    if (st->cmd_listener != 0u) {
        lnv_uiev_remove_internal_cmd_listener_(ui, st->cmd_listener);
        st->cmd_listener = 0u;
    }
    if (menu.id != 0u) lnv_menu_close(ui, menu);
}

static void lnv_wmb_drop_free_(LnvUi *ui, LnvUiMenuBarState_ *st)
{
    LnvWmbDropMenu_ *menus = st->drop_menus;
    uint32_t i, count = st->drop_menu_count, cap = st->drop_menu_cap;
    if (st->popup_closed_sub.id != 0u) {
        lnv_ui_unsubscribe(ui, st->popup_closed_sub);
        st->popup_closed_sub.id = 0u;
    }
    if (st->drop_items != NULL) {
        for (i = 0u; i < st->drop_item_count; ++i) {
            if (st->drop_items[i].click_sub.id != 0u) lnv_ui_unsubscribe(ui, st->drop_items[i].click_sub);
        }
        lnv_free(ui->alloc, st->drop_items, (size_t)st->drop_item_cap * sizeof(LnvWmbDropItem_),
                 LNV_ALIGNOF(LnvWmbDropItem_));
    }
    st->drop_items = NULL;
    st->drop_item_count = 0u;
    st->drop_item_cap = 0u;
    st->drop_menus = NULL;
    st->drop_menu_count = 0u;
    st->drop_menu_cap = 0u;
    if (menus == NULL) return;
    for (i = 0u; i < count; ++i) {
        if (menus[i].key_subs[0].id != 0u) lnv_ui_unsubscribe(ui, menus[i].key_subs[0]);
        if (menus[i].key_subs[1].id != 0u) lnv_ui_unsubscribe(ui, menus[i].key_subs[1]);
        if (lnv_ui_get_node_(ui, menus[i].menu) != NULL) lnv_node_destroy(ui, menus[i].menu);
    }
    lnv_free(ui->alloc, menus, (size_t)cap * sizeof(LnvWmbDropMenu_), LNV_ALIGNOF(LnvWmbDropMenu_));
}

/* Ends menu mode. The focus goes back unless the user has already taken it to another control. */
static void lnv_wmb_leave_(LnvUi *ui, LnvUiMenuBarState_ *st, bool restore_focus)
{
    LnvNode bar = st->self_handle;
    LnvNode prev = st->previous_focus;
    LnvNode none = {0u};
    if (!st->active) return;
    st->active = false;
    st->keyboard = false;
    st->active_idx = LNV_WMB_NONE;
    st->left_alt_armed = false;
    st->previous_focus.id = 0u;
    lnv_ui_mark_node_dirty_handle_(ui, bar, LNV_UI_DIRTY_RENDER | LNV_UI_DIRTY_SEMANTICS);
    if (!restore_focus || (ui->focused_node.id != 0u && ui->focused_node.id != bar.id)) return;
    if (prev.id != 0u && lnv_uiev_node_is_focusable_ext_(ui, prev)) {
        (void)lnv_node_focus(ui, prev, LNV_FOCUS_PROGRAM);
    }
    /* Outside menu mode the bar has no use for the focus. */
    if (ui->focused_node.id == bar.id) (void)lnv_node_focus(ui, none, LNV_FOCUS_PROGRAM);
}

/* Closes the dropdown, if any, and ends menu mode. */
static void lnv_wmb_close_(LnvUi *ui, LnvNode bar, bool restore_focus)
{
    LnvUiMenuBarState_ *st = lnv_wmb_state_(ui, bar);
    if (st == NULL) return;
    ui->callback_depth++;   /* the focus handlers may destroy the bar: keep `st` until the end */
    if (st->open_menu.id != 0u) {
        /* A Menu that is closing for a click gives the focus back first: its handler may bring us here. */
        bool clicked = !lnv_uipop_is_open_(ui, st->open_menu);
        lnv_wmb_drop_close_(ui, st);
        if (!clicked && lnv_wmb_state_(ui, bar) != NULL && st->open_menu.id == 0u) lnv_wmb_drop_free_(ui, st);
    }
    if (lnv_wmb_state_(ui, bar) != NULL && st->open_menu.id == 0u) lnv_wmb_leave_(ui, st, restore_focus);
    ui->callback_depth--;
    lnv_ui_flush_deferred_destroys_(ui);
}

/* The dropdown was closed by Escape, by a press outside, by a chosen item or by the application. */
static void lnv_wmb_popup_closed_cb_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    LnvUiMenuBarState_ *st = (LnvUiMenuBarState_ *)user;
    const LnvPopupClosedEventArgs *args = (const LnvPopupClosedEventArgs *)ev->args;
    int32_t button;
    if (lnv_wmb_state_(ui, st->self_handle) == NULL) return;
    if (st->open_menu.id == 0u || ev->target.id != st->open_menu.id) return;
    if (st->model_pending) {
        st->open_menu.id = 0u;
        return;
    }
    button = lnv_wmb_button_of_(st, st->open_top);
    st->open_menu.id = 0u;
    lnv_wmb_drop_close_(ui, st);
    /* The menu stays for now: the click handler of the chosen item runs after this. */
    lnv_ui_mark_node_dirty_handle_(ui, st->self_handle, LNV_UI_DIRTY_RENDER | LNV_UI_DIRTY_SEMANTICS);
    if (args != NULL && args->reason == LNV_POPUP_CLOSE_ESCAPE && st->keyboard &&
        ui->focused_node.id == st->self_handle.id) {
        st->active_idx = LNV_WMB_NONE;
        lnv_wmb_select_button_(ui, st, button);   /* one level up: a second Escape leaves the bar */
        return;
    }
    if (args != NULL && args->reason == LNV_POPUP_CLOSE_OUTSIDE) st->dismissed_idx = button;
    lnv_wmb_leave_(ui, st, true);
}

/* The Menu has closed itself and given the focus back before this runs (RFC-0028 §2.2). */
static void lnv_wmb_item_click_cb_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    LnvUiMenuBarState_ *st = (LnvUiMenuBarState_ *)user;
    char name[LNV_UI_MAX_COMMAND_STR_BYTES + 1u];
    LnvNode scope = {0u};
    LnvCommand cmd = {0u};
    uint32_t i, role;
    if (lnv_wmb_state_(ui, st->self_handle) == NULL) return;   /* the item runs its own command */
    if (st->model_pending) {
        ev->handled = true;   /* swallow stale click before deferred model teardown runs (KI-1281) */
        return;
    }
    for (i = 0u; i < st->drop_item_count && st->drop_items[i].item.id != ev->current.id; ++i) {
    }
    if (i == st->drop_item_count) return;
    ev->handled = true;   /* it runs here, once */
    role = st->drop_items[i].role;
    memcpy(name, st->drop_items[i].command_name, sizeof(name));
    if (lnv_ui_get_node_(ui, st->scope) != NULL) scope = st->scope;
    if (lnv_wmb_edit_(ui, scope, role) || name[0] == '\0') return;
    if (lnv_ui_get_node_(ui, scope) == NULL) scope.id = 0u;
    if (lnv_ui_find_command(ui, name, scope, &cmd) == LNV_OK && lnv_ui_command_is_enabled(ui, cmd)) {
        (void)lnv_ui_command_execute(ui, cmd);
    }
}

/* The same choice for an edit role of the native menu of macOS: the widget first, else the command, once. */
void lnv_w_menu_bar_edit_role_(LnvUi *ui, uint32_t role, LnvCommand command)
{
    if (lnv_wmb_edit_(ui, ui->focused_node, role)) return;
    if (lnv_ui_command_is_enabled(ui, command)) (void)lnv_ui_command_execute(ui, command);
}

static LnvResult lnv_wmb_build_drop_(LnvUi *ui, LnvUiMenuBarState_ *st, int32_t top, LnvNode *out_menu)
{
    uint32_t count = 0u, commands = 0u, i, last;
    uint32_t first = (top == LNV_WMB_MORE) ? st->visible_count : (uint32_t)top;
    const LnvMenuModelNode_ *nodes = lnv_menu_model_top_menus_(st->model, &count);
    LnvResult r;
    last = (top == LNV_WMB_MORE) ? st->top_count : first + 1u;
    for (i = first; i < last; ++i) {
        if (nodes == NULL || st->tops[i].model_idx >= count) return LNV_ERR_NOT_FOUND;
        commands += lnv_wmb_count_commands_(nodes[st->tops[i].model_idx].children,
                                            nodes[st->tops[i].model_idx].child_count);
    }
    if (commands > 0u) {
        st->drop_items = (LnvWmbDropItem_ *)lnv_alloc_array(ui->alloc, commands, sizeof(LnvWmbDropItem_),
                                                            LNV_ALIGNOF(LnvWmbDropItem_));
        if (st->drop_items == NULL) return LNV_ERR_OUT_OF_MEMORY;
        st->drop_item_cap = commands;
    }
    r = lnv_wmb_new_menu_(ui, st, out_menu);
    if (r != LNV_OK) return r;
    if (top != LNV_WMB_MORE) {
        const LnvMenuModelNode_ *tm = &nodes[st->tops[first].model_idx];
        return lnv_wmb_fill_menu_(ui, st, *out_menu, tm->children, tm->child_count);
    }
    for (i = first; i < last && r == LNV_OK; ++i) {
        const LnvMenuModelNode_ *tm = &nodes[st->tops[i].model_idx];
        r = lnv_wmb_add_submenu_(ui, st, *out_menu, st->tops[i].label, tm->children, tm->child_count);
    }
    return r;
}

/* Opens the dropdown of `top`, or with LNV_WMB_MORE the list of the menus that do not fit.
 * On failure nothing is left open and menu mode has ended. */
static LnvResult lnv_wmb_open_(LnvUi *ui, LnvNode bar, int32_t top)
{
    LnvUiMenuBarState_ *st = lnv_wmb_state_(ui, bar);
    LnvNode menu = {0u};
    LnvResult r;
    if (st == NULL) return LNV_ERR_STALE_HANDLE;
    if (top == LNV_WMB_MORE ? !lnv_wmb_has_more_(st) : (top < 0 || (uint32_t)top >= st->top_count)) {
        return LNV_ERR_NOT_FOUND;
    }
    ui->callback_depth++;   /* the focus handlers may destroy the bar: keep `st` until the end */
    if (!st->active) {
        st->previous_focus = ui->focused_node;
        st->active = true;
    }
    lnv_wmb_drop_close_(ui, st);
    if (lnv_wmb_state_(ui, bar) == NULL) {
        r = LNV_ERR_STALE_HANDLE;
        goto done;
    }
    lnv_wmb_drop_free_(ui, st);
    /* A focus handler may have changed the model or left menu mode meanwhile. */
    if (!st->active || (top != LNV_WMB_MORE && (uint32_t)top >= st->top_count)) {
        r = LNV_ERR_PRECONDITION;
        goto done;
    }
    st->scope = st->previous_focus;
    r = lnv_wmb_build_drop_(ui, st, top, &menu);
    if (r == LNV_OK) {
        r = lnv_node_on(ui, menu, LNV_UI_EVENT_POPUP_CLOSED, 0u, lnv_wmb_popup_closed_cb_, st, &st->popup_closed_sub);
    }
    if (r == LNV_OK) r = lnv_uiev_add_internal_cmd_listener_(ui, lnv_wmb_command_changed_, st, &st->cmd_listener);
    if (r == LNV_OK) {
        const LnvUiNode_ *n = lnv_ui_get_node_(ui, bar);
        int32_t button = lnv_wmb_button_of_(st, top);
        LnvRect r_btn = (button == LNV_WMB_MORE) ? st->more_rect : st->tops[button].rect;
        LnvVec2 offset;
        /* The popup starts at the bottom left corner of the bar; its offset is the leading edge of the button. */
        offset.x = (n->layout_cache.direction == 2u) ? r_btn.x + r_btn.w : r_btn.x;
        offset.y = fminf(0.0f, r_btn.y + r_btn.h - n->layout.bounds.h);
        /* Before opening: the bar must not take the loss of the focus for the user leaving it. */
        st->open_menu = menu;
        st->open_top = top;
        st->active_idx = button;
        st->relayout_pending = false;
        r = lnv_menu_open(ui, menu, bar, LNV_POPUP_BELOW, offset);
    }
    if (lnv_wmb_state_(ui, bar) == NULL) {
        r = LNV_ERR_STALE_HANDLE;
        goto done;
    }
    lnv_ui_mark_node_dirty_handle_(ui, bar, LNV_UI_DIRTY_RENDER | LNV_UI_DIRTY_SEMANTICS);
    if (r != LNV_OK) {
        lnv_wmb_drop_close_(ui, st);
        if (lnv_wmb_state_(ui, bar) != NULL) {
            lnv_wmb_drop_free_(ui, st);
            lnv_wmb_leave_(ui, st, true);
        }
    }
done:
    ui->callback_depth--;
    lnv_ui_flush_deferred_destroys_(ui);
    return r;
}

/* ==== Keyboard =============================================================================== */

/* Enters menu mode on `button`. The bar takes the focus, so keys no longer reach the editor. */
static LnvResult lnv_wmb_enter_(LnvUi *ui, LnvNode bar, int32_t button)
{
    LnvUiMenuBarState_ *st = lnv_wmb_state_(ui, bar);
    LnvResult r;
    if (st == NULL) return LNV_ERR_STALE_HANDLE;
    if (!lnv_wmb_button_valid_(st, button)) return LNV_ERR_NOT_FOUND;
    if (st->active) {
        lnv_wmb_select_button_(ui, st, button);
        return LNV_OK;
    }
    ui->callback_depth++;
    st->previous_focus = ui->focused_node;
    st->active = true;
    st->keyboard = true;
    st->active_idx = button;
    lnv_ui_mark_node_dirty_handle_(ui, bar, LNV_UI_DIRTY_RENDER | LNV_UI_DIRTY_SEMANTICS);
    r = lnv_node_focus(ui, bar, LNV_FOCUS_PROGRAM);
    /* The focus may not have come, or a focus handler has sent it on. */
    if (lnv_wmb_state_(ui, bar) != NULL && ui->focused_node.id != bar.id && st->open_menu.id == 0u) {
        lnv_wmb_leave_(ui, st, false);
    }
    ui->callback_depth--;
    lnv_ui_flush_deferred_destroys_(ui);
    return r;
}

/* Follows both Alt keys. True when the left one was tapped alone. */
static bool lnv_wmb_track_alt_(LnvUi *ui, LnvUiMenuBarState_ *st, const LnvUiEvent *ev)
{
    const LnvKeyEventData *ke = &ev->input->u.key;
    bool down = ev->type == LNV_UI_EVENT_KEY_DOWN;
    bool was_held = st->alt_held;
    bool tapped = false;
    if (ke->scancode == LNV_SCANCODE_RALT) {
        st->right_alt_down = down;
        st->left_alt_armed = false;
    } else if (ke->scancode == LNV_SCANCODE_LALT) {
        if (!down) {
            tapped = st->left_alt_armed;
            st->left_alt_armed = false;
            st->alt_held = false;
        } else if (!ke->repeat) {   /* a repeat must not arm it again after a click */
            st->alt_held = (ke->mods & (LNV_MOD_CTRL | LNV_MOD_SHIFT | LNV_MOD_SUPER)) == 0u && !st->right_alt_down;
            st->left_alt_armed = st->alt_held;
        }
    } else if (down) {
        st->left_alt_armed = false;
        if ((ke->mods & LNV_MOD_ALT) == 0u) {
            /* The release went to another window or popup. */
            st->right_alt_down = false;
            st->alt_held = false;
        }
    }
    if (st->alt_held != was_held) lnv_ui_mark_node_dirty_handle_(ui, st->self_handle, LNV_UI_DIRTY_RENDER);
    return tapped;
}

/* Keys of the window (before the focused control sees them) and, while a dropdown has the focus, the keys that
 * its menus have no use for. */
static void lnv_wmb_key_cb_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    LnvUiMenuBarState_ *st = (LnvUiMenuBarState_ *)user;
    LnvNode bar = st->self_handle;
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, bar);
    LnvKey key;
    LnvKeyMods mods;
    bool tapped, on_bar;
    if (n == NULL || ev->input == NULL) return;
    if (st->model_pending) {
        if (ev->current.id != st->sub_root.id) ev->handled = true;
        return;
    }
    tapped = lnv_wmb_track_alt_(ui, st, ev);
    if (ev->handled || !lnv_wmb_takes_keys_(ui, n, st)) return;
    key = ev->input->u.key.key;
    mods = ev->input->u.key.mods;

    if ((tapped && !ui->ime_composing) ||
        (ev->type == LNV_UI_EVENT_KEY_DOWN && key == LNV_KEY_FROM_SCANCODE(67u) /* F10 */ &&
         (mods & (LNV_MOD_CTRL | LNV_MOD_ALT | LNV_MOD_SUPER | LNV_MOD_SHIFT)) == 0u)) {
        ev->handled = true;
        if (ev->input->u.key.repeat) return;
        if (st->active) lnv_wmb_close_(ui, bar, true);
        else (void)lnv_wmb_enter_(ui, bar, lnv_wmb_first_button_(st));
        return;
    }
    if (ev->type != LNV_UI_EVENT_KEY_DOWN) return;
    on_bar = st->active && st->open_menu.id == 0u && ui->focused_node.id == bar.id;

    /* Alt+letter: the left Alt alone (no Shift), never AltGr, never while composing. On the bar the letter is enough. */
    if (key >= 32u && key < 127u && !st->right_alt_down && !ui->ime_composing &&
        (mods & (LNV_MOD_CTRL | LNV_MOD_SUPER)) == 0u &&
        (((mods & (LNV_MOD_ALT | LNV_MOD_SHIFT)) == LNV_MOD_ALT) || on_bar)) {
        unsigned char ch = lnv_wmb_lower_((unsigned char)key);
        uint32_t i;
        for (i = 0u; i < st->top_count; ++i) {
            if (st->tops[i].mnemonic == ch) {
                ev->handled = true;
                (void)lnv_wmb_open_(ui, bar, (int32_t)i);
                return;
            }
        }
    }

    if (!on_bar && (!st->active || st->open_menu.id == 0u)) return;
    if (key == LNV_KEY_LEFT || key == LNV_KEY_RIGHT) {
        int32_t dir = (key == LNV_KEY_RIGHT) == (n->layout_cache.direction != 2u) ? 1 : -1;
        int32_t next = lnv_wmb_step_button_(st, st->active_idx, dir);
        ev->handled = true;
        if (on_bar) lnv_wmb_select_button_(ui, st, next);
        else (void)lnv_wmb_open_(ui, bar, next);
    } else if (key == LNV_KEY_ESCAPE) {
        ev->handled = true;
        lnv_wmb_close_(ui, bar, true);
    } else if (on_bar && (key == LNV_KEY_DOWN || key == LNV_KEY_UP || key == LNV_KEY_RETURN || key == LNV_KEY_SPACE)) {
        ev->handled = true;
        (void)lnv_wmb_open_(ui, bar, st->active_idx);
    }
}

/* A press or a turn of the wheel means Alt was not tapped alone. */
static void lnv_wmb_root_pointer_cb_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    LnvUiMenuBarState_ *st = (LnvUiMenuBarState_ *)user;
    LnvNode bar = st->self_handle;
    if (lnv_wmb_state_(ui, bar) == NULL || st->model_pending) return;
    st->left_alt_armed = false;
    /* Presses that leave the focus alone, as on a ToolBar, also end menu mode: their command is for the editor. */
    if (ev->type == LNV_UI_EVENT_POINTER_DOWN && ev->target.id != bar.id && st->open_menu.id == 0u) {
        lnv_wmb_close_(ui, bar, true);
    }
}

/* Called by ui_events.c. Some systems release Alt just before the window loses the focus (Alt+Tab), which looks like a
 * tap: clear Alt tracking on every bar in the viewport, and if a bar has the focus give it back (KI-1290). */
void lnv_w_menu_bar_window_blurred_(LnvUi *ui, LnvViewportId viewport)
{
    uint32_t cursor = 0u;
    LnvNode bar = {0u};
    while (lnv_menu_bar_next_(ui, &cursor, &bar)) {
        LnvUiMenuBarState_ *st = lnv_wmb_state_(ui, bar);
        if (st == NULL || lnv_ui_node_viewport_(ui, bar) != viewport) continue;
        st->left_alt_armed = false;
        st->right_alt_down = false;
        if (st->alt_held) {
            st->alt_held = false;
            lnv_ui_mark_node_dirty_handle_(ui, bar, LNV_UI_DIRTY_RENDER);
        }
    }
    bar = ui->focused_node;
    if (lnv_wmb_state_(ui, bar) != NULL && lnv_ui_node_viewport_(ui, bar) == viewport) lnv_wmb_close_(ui, bar, true);
}

/* Called by ui_events.c when the keymap consumes a key before widget preview handlers see it (KI-1290). */
void lnv_w_menu_bar_key_consumed_(LnvUi *ui, LnvKeyMods mods)
{
    uint32_t cursor = 0u;
    LnvNode bar = {0u};
    while (lnv_menu_bar_next_(ui, &cursor, &bar)) {
        LnvUiMenuBarState_ *st = lnv_wmb_state_(ui, bar);
        if (st == NULL) continue;
        st->left_alt_armed = false;
        if ((mods & LNV_MOD_ALT) == 0u) {
            st->right_alt_down = false;
            if (st->alt_held) {
                st->alt_held = false;
                lnv_ui_mark_node_dirty_handle_(ui, bar, LNV_UI_DIRTY_RENDER);
            }
        }
    }
}

/* ==== Model ================================================================================== */

static void lnv_wmb_model_changed_(LnvUi *ui, LnvNode bar);

static void lnv_wmb_model_late_(void *user)
{
    LnvUiMenuBarState_ *st = (LnvUiMenuBarState_ *)user;
    LnvUi *ui = st->ui;
    LnvNode bar = st->self_handle;
    if (!st->model_pending) return;
    st->model_pending = false;
    lnv_wmb_model_changed_(ui, bar);
    st = lnv_wmb_state_(ui, bar);
    if (st != NULL && st->open_menu.id == 0u && st->drop_menu_count > 0u) {
        lnv_wmb_drop_free_(ui, st);
    }
}

static void lnv_wmb_model_changed_(LnvUi *ui, LnvNode bar)
{
    LnvUiMenuBarState_ *st = lnv_wmb_state_(ui, bar);
    if (st == NULL) return;
    if (lnv_ui_late_if_read_only_(ui, &st->model_late)) {
        st->model_pending = true;
        return;
    }
    st->model_pending = false;
    lnv_ui_late_forget_(ui, &st->model_late);
    ui->callback_depth++;
    lnv_wmb_close_(ui, bar, true);
    if (lnv_wmb_state_(ui, bar) != NULL) {
        lnv_wmb_rebuild_tops_(ui, st);
        lnv_ui_mark_node_dirty_handle_(ui, bar, LNV_UI_DIRTY_MEASURE | LNV_UI_DIRTY_ARRANGE | LNV_UI_DIRTY_RENDER |
                                                    LNV_UI_DIRTY_SEMANTICS);
    }
    ui->callback_depth--;
    lnv_ui_flush_deferred_destroys_(ui);
}

static void lnv_wmb_model_obs_cb_(const LnvMenuModel *model, bool destroyed, void *user)
{
    LnvUiMenuBarState_ *st = (LnvUiMenuBarState_ *)user;
    LNV_UNUSED(model);
    if (destroyed) {
        st->model = NULL;
        st->model_obs_id = 0u;
        st->ui->menu_bar_seq++;   /* the bar can show the model of the application now */
    }
    lnv_wmb_model_changed_(st->ui, st->self_handle);
}

/* ==== Widget Callbacks ======================================================================= */

static LnvResult lnv_wmb_init_(const LnvWidgetSelf *self)
{
    static const struct {
        LnvUiEventType type;
        LnvUiHandlerFn fn;
    } on[4] = {
        {LNV_UI_EVENT_KEY_DOWN, lnv_wmb_key_cb_},
        {LNV_UI_EVENT_KEY_UP, lnv_wmb_key_cb_},
        {LNV_UI_EVENT_POINTER_DOWN, lnv_wmb_root_pointer_cb_},
        {LNV_UI_EVENT_POINTER_WHEEL, lnv_wmb_root_pointer_cb_},
    };
    LnvUi *ui = self->ui;
    LnvUiMenuBarState_ *st = (LnvUiMenuBarState_ *)self->state;
    uint32_t i;
    memset(st, 0, sizeof(*st));
    st->self_handle = self->node;
    st->ui = ui;
    st->model_late.run = lnv_wmb_model_late_;
    st->model_late.user = st;
    st->hovered_idx = LNV_WMB_NONE;
    st->active_idx = LNV_WMB_NONE;
    st->open_top = LNV_WMB_NONE;
    st->dismissed_idx = LNV_WMB_NONE;
    st->sub_root = ui->root;
    ui->menu_bar_seq++;
    for (i = 0u; i < 4u; ++i) {
        /* Handled ones too: another bar or the application may take a key that ends the tap of Alt. */
        LnvResult r = lnv_node_on(ui, st->sub_root, on[i].type, LNV_HANDLER_PREVIEW | LNV_HANDLER_HANDLED_TOO, on[i].fn,
                                  st, &st->root_subs[i]);
        if (r != LNV_OK) {
            while (i-- > 0u) lnv_ui_unsubscribe(ui, st->root_subs[i]);   /* there is no fini after a failed init */
            return r;
        }
    }
    return LNV_OK;
}

static void lnv_wmb_fini_(const LnvWidgetSelf *self)
{
    LnvUi *ui = self->ui;
    LnvUiMenuBarState_ *st = (LnvUiMenuBarState_ *)self->state;
    uint32_t i;
    lnv_ui_late_forget_(ui, &st->model_late);
    for (i = 0u; i < 4u; ++i) lnv_ui_unsubscribe(ui, st->root_subs[i]);
    if (st->model != NULL && st->model_obs_id != 0u) {
        lnv_menu_model_unsubscribe_(st->model, st->model_obs_id);
        st->model = NULL;
        st->model_obs_id = 0u;
    }
    lnv_wmb_drop_close_(ui, st);
    lnv_wmb_drop_free_(ui, st);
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
    lnv_ui_icon_mark_needed_(ui, "chevron-right");
    lnv_ui_icon_mark_needed_(ui, "chevron-left");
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
    float total = 0.0f, used = 0.0f, x;
    uint32_t i, visible = st->top_count;
    for (i = 0u; i < st->top_count; ++i) total += st->tops[i].tc.measured_w + LNV_WMB_ITEM_PAD_X * 2.0f;
    if (total > content_rect.w + 0.5f) {
        visible = 0u;
        while (visible < st->top_count) {
            float w = st->tops[visible].tc.measured_w + LNV_WMB_ITEM_PAD_X * 2.0f;
            if (used + w + LNV_WMB_MORE_W > content_rect.w) break;
            used += w;
            visible++;
        }
    }
    if (visible != st->visible_count) {
        st->visible_count = visible;
        st->hovered_idx = LNV_WMB_NONE;
        if (st->active && !st->relayout_pending) {
            /* The dropdown hangs from a button that moved. It cannot close during the layout. */
            st->relayout_pending = true;
            lnv_widget_request_timer(self, ui->has_frame ? ui->frame.time_ns : 0);
        }
    }
    x = is_rtl ? (content_rect.x + content_rect.w) : content_rect.x;
    for (i = 0u; i <= visible; ++i) {
        float w = (i < visible) ? st->tops[i].tc.measured_w + LNV_WMB_ITEM_PAD_X * 2.0f : LNV_WMB_MORE_W;
        LnvRect r = lnv_rect(is_rtl ? x - w : x, content_rect.y, w, bar_h);
        if (i < visible) st->tops[i].rect = r;
        else st->more_rect = r;
        x = is_rtl ? x - w : x + w;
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
    int32_t button;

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

    for (button = lnv_wmb_first_button_(st); button != LNV_WMB_NONE;) {
        LnvRect r = (button == LNV_WMB_MORE) ? st->more_rect : st->tops[button].rect;
        if ((st->active && button == st->active_idx) || button == st->hovered_idx) {
            bool selected = st->active && button == st->active_idx;
            lnv_canvas_fill_rounded_rect(canvas, lnv_rect(r.x + 2.0f, r.y + 3.0f, fmaxf(0.0f, r.w - 4.0f), fmaxf(0.0f, r.h - 6.0f)),
                                         lnv_corner_radii(4.0f), selected ? &p_accent_bg : &p_hover);
        }
        if (button == LNV_WMB_MORE) {
            const char *icon = (n->layout_cache.direction == 2u) ? "chevron-left" : "chevron-right";
            float ix = r.x + r.w * 0.5f, iy = r.y + (r.h - 12.0f) * 0.5f;
            lnv_ui_icon_draw_(ui, canvas, icon, lnv_rect(ix - 9.0f, iy, 12.0f, 12.0f), fg);
            lnv_ui_icon_draw_(ui, canvas, icon, lnv_rect(ix - 3.0f, iy, 12.0f, 12.0f), fg);
            break;
        } else {
            const LnvWmbTopItem_ *t = &st->tops[button];
            LnvVec2 origin = lnv_vec2(r.x + LNV_WMB_ITEM_PAD_X, r.y + (r.h - t->tc.measured_h) * 0.5f);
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
        if ((uint32_t)button + 1u < st->visible_count) button++;
        else button = lnv_wmb_has_more_(st) ? LNV_WMB_MORE : LNV_WMB_NONE;
    }
}

static bool lnv_wmb_event_(const LnvWidgetSelf *self, LnvUiEvent *ev)
{
    LnvUi *ui = self->ui;
    LnvUiMenuBarState_ *st = (LnvUiMenuBarState_ *)self->state;
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, self->node);
    int32_t hit;
    if (st == NULL || n == NULL || ev == NULL) return false;

    if (ev->type == LNV_UI_EVENT_TIMER) {
        if (st->relayout_pending) {
            st->relayout_pending = false;
            lnv_wmb_close_(ui, self->node, true);
        }
        return true;
    }
    if (ev->type == LNV_UI_EVENT_FOCUS_LOST) {
        /* To its own dropdown the bar loses the focus with `open_menu` set. Otherwise the user went elsewhere. */
        if (st->open_menu.id == 0u) lnv_wmb_leave_(ui, st, false);
        return false;
    }
    if (ev->type == LNV_UI_EVENT_FOCUS_GAINED) {
        /* The application or a screen reader gave it the focus. A focused bar is always in menu mode. */
        if (!st->active && lnv_wmb_first_button_(st) != LNV_WMB_NONE) {
            st->previous_focus = ui->last_focused_node;
            st->active = true;
            st->keyboard = true;
            lnv_wmb_select_button_(ui, st, lnv_wmb_first_button_(st));
        }
        return false;
    }
    if (lnv_wmb_is_hidden_(ui, n, st) || st->model_pending) return false;

    if (ev->type == LNV_UI_EVENT_POINTER_LEAVE) {
        if (st->hovered_idx != LNV_WMB_NONE) {
            st->hovered_idx = LNV_WMB_NONE;
            lnv_ui_mark_node_dirty_handle_(ui, self->node, LNV_UI_DIRTY_RENDER);
        }
        return false;
    }
    if (ev->type != LNV_UI_EVENT_POINTER_MOVE && ev->type != LNV_UI_EVENT_POINTER_DOWN) return false;
    hit = lnv_wmb_hit_button_(st, ev->position);
    if (ev->type == LNV_UI_EVENT_POINTER_MOVE) {
        if (hit != st->hovered_idx) {
            st->hovered_idx = hit;
            lnv_ui_mark_node_dirty_handle_(ui, self->node, LNV_UI_DIRTY_RENDER);
        }
        if (hit != LNV_WMB_NONE && st->active) {
            if (st->open_menu.id == 0u) lnv_wmb_select_button_(ui, st, hit);
            else if (hit != lnv_wmb_button_of_(st, st->open_top)) (void)lnv_wmb_open_(ui, self->node, hit);
        }
        return false;
    }
    if (ev->input == NULL || ev->input->u.pointer.button != LNV_BUTTON_LEFT || hit == LNV_WMB_NONE) return false;
    {
        /* This press closed our dropdown before it came here. On the same button that is all it should do. */
        bool dismissed = ui->popup_dismiss_anchor.id == self->node.id && st->dismissed_idx == hit;
        st->dismissed_idx = LNV_WMB_NONE;
        if (!dismissed) (void)lnv_wmb_open_(ui, self->node, hit);
    }
    return true;
}

/* ==== Semantics ============================================================================== */

/* A button's sub id is its index + 1; "more" follows the last possible top menu. */
static int32_t lnv_wmb_sub_button_(const LnvUiMenuBarState_ *st, uint32_t sub_id)
{
    int32_t button = (sub_id >= 1u && sub_id <= LNV_WMB_MAX_TOP + 1u) ? (int32_t)sub_id - 1 : LNV_WMB_NONE;
    return lnv_wmb_button_valid_(st, button) ? button : LNV_WMB_NONE;
}

static void lnv_wmb_semantics_(const LnvWidgetSelf *self, LnvSemantics *out_sem)
{
    LNV_UNUSED(self);
    out_sem->role = LNV_ROLE_MENU_BAR;
}

static uint32_t lnv_wmb_sem_virtual_children_(const LnvWidgetSelf *self, uint32_t *out_sub_ids, uint32_t cap)
{
    const LnvUiMenuBarState_ *st = (const LnvUiMenuBarState_ *)self->state;
    const LnvUiNode_ *node = lnv_ui_get_node_(self->ui, self->node);
    uint32_t i, n = st->visible_count + (lnv_wmb_has_more_(st) ? 1u : 0u);
    if (node == NULL || lnv_wmb_is_hidden_(self->ui, node, st)) return 0u;   /* the native menu has them */
    for (i = 0u; out_sub_ids != NULL && i < n && i < cap; ++i) {
        out_sub_ids[i] = (i < st->visible_count) ? i + 1u : (uint32_t)LNV_WMB_MORE + 1u;
    }
    return n;
}

static LnvResult lnv_wmb_sem_info_(const LnvWidgetSelf *self, uint32_t sub_id, LnvSemanticInfo *out_info)
{
    const LnvUiMenuBarState_ *st = (const LnvUiMenuBarState_ *)self->state;
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    LnvRect wb, r;
    int32_t button;
    if (sub_id == 0u) return LNV_OK;
    button = lnv_wmb_sub_button_(st, sub_id);
    if (n == NULL || button == LNV_WMB_NONE) return LNV_ERR_NOT_FOUND;
    out_info->base.role = LNV_ROLE_MENU_ITEM;
    out_info->base.name = (button == LNV_WMB_MORE) ? "More menus" : st->tops[button].label;
    out_info->base.actions = LNV_SEM_ACTION_FOCUS | LNV_SEM_ACTION_CLICK | LNV_SEM_ACTION_EXPAND | LNV_SEM_ACTION_COLLAPSE;
    out_info->base.states |= LNV_SEM_STATE_FOCUSABLE;
    if (st->open_menu.id != 0u && button == lnv_wmb_button_of_(st, st->open_top)) {
        out_info->base.states |= LNV_SEM_STATE_EXPANDED;
    }
    if ((n->states & LNV_STATE_FOCUSED) != 0u && st->active && button == st->active_idx) {
        out_info->base.states |= LNV_SEM_STATE_FOCUSED;
    }
    wb = lnv_node_window_bounds(self->ui, self->node);
    r = (button == LNV_WMB_MORE) ? st->more_rect : st->tops[button].rect;
    out_info->bounds_dip = lnv_rect(wb.x + r.x, wb.y + r.y, r.w, r.h);
    out_info->set_size = st->visible_count + (lnv_wmb_has_more_(st) ? 1u : 0u);
    out_info->pos_in_set = (button == LNV_WMB_MORE) ? out_info->set_size : (uint32_t)button + 1u;
    return LNV_OK;
}

static LnvResult lnv_wmb_sem_action_(const LnvWidgetSelf *self, uint32_t sub_id, uint32_t action, const LnvValue *arg)
{
    LnvUiMenuBarState_ *st = (LnvUiMenuBarState_ *)self->state;
    int32_t button;
    bool open;
    LNV_UNUSED(arg);
    if (sub_id == 0u || st->model_pending) return LNV_OK;
    button = lnv_wmb_sub_button_(st, sub_id);
    if (button == LNV_WMB_NONE) return LNV_ERR_NOT_FOUND;
    open = st->open_menu.id != 0u && button == lnv_wmb_button_of_(st, st->open_top);
    if (action == LNV_SEM_ACTION_FOCUS) return lnv_wmb_enter_(self->ui, self->node, button);
    if (action == LNV_SEM_ACTION_COLLAPSE || (action == LNV_SEM_ACTION_CLICK && open)) {
        if (open) lnv_wmb_close_(self->ui, self->node, true);
        return LNV_OK;
    }
    if (action == LNV_SEM_ACTION_EXPAND || action == LNV_SEM_ACTION_CLICK) {
        return open ? LNV_OK : lnv_wmb_open_(self->ui, self->node, button);
    }
    return LNV_ERR_UNSUPPORTED;
}

static uint32_t lnv_wmb_sem_focused_sub_(const LnvWidgetSelf *self)
{
    const LnvUiMenuBarState_ *st = (const LnvUiMenuBarState_ *)self->state;
    return (st->active && lnv_wmb_button_valid_(st, st->active_idx)) ? (uint32_t)st->active_idx + 1u : 0u;
}

static uint32_t lnv_wmb_sem_hit_test_sub_(const LnvWidgetSelf *self, LnvVec2 local_pt)
{
    int32_t button = lnv_wmb_hit_button_((const LnvUiMenuBarState_ *)self->state, local_pt);
    return button != LNV_WMB_NONE ? (uint32_t)button + 1u : 0u;
}

static const LnvUiCallbacksSem_ lnv_cb_menu_bar_ = {
    (uint32_t)sizeof(LnvUiCallbacksSem_),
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
    lnv_wmb_sem_focused_sub_,
    lnv_wmb_sem_hit_test_sub_
};

LnvResult lnv_ui_register_widget_menu_bar(LnvUi *ui)
{
    return lnv_uireg_register_builtin_class_(ui, &lnv_meta_widget_menu_bar_, &lnv_cb_menu_bar_,
                                             sizeof(LnvUiMenuBarState_), LNV_ALIGNOF(LnvUiMenuBarState_));
}

/* ==== MenuBar API ============================================================================ */

/* Internal hook used by LnvApp on macOS to hide in-window MenuBar when native NSMenu is active. */
void lnv_menu_bar_set_native_hidden_(LnvUi *ui, LnvNode menu_bar, bool hidden)
{
    LnvUiMenuBarState_ *st = lnv_wmb_state_(ui, menu_bar);
    if (st == NULL || st->hidden_for_native_menu == hidden) return;
    st->hidden_for_native_menu = hidden;
    lnv_ui_mark_node_dirty_handle_(ui, menu_bar,
                                   LNV_UI_DIRTY_MEASURE | LNV_UI_DIRTY_ARRANGE |
                                   LNV_UI_DIRTY_RENDER | LNV_UI_DIRTY_SEMANTICS);
    if (hidden && lnv_wmb_is_hidden_(ui, lnv_ui_get_node_(ui, menu_bar), st)) lnv_wmb_close_(ui, menu_bar, true);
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
    if (st->model != NULL && st->model_obs_id != 0u) {
        lnv_menu_model_unsubscribe_(st->model, st->model_obs_id);
    }
    st->model = model;
    st->model_obs_id = new_obs;
    ui->menu_bar_seq++;
    lnv_wmb_model_changed_(ui, menu_bar);   /* last: it may run user code */
    return LNV_OK;
}

/* Hooks of LnvApp, which binds bars that are created after the model was set. */
uint32_t lnv_menu_bar_seq_(const LnvUi *ui)
{
    return ui->menu_bar_seq;
}

bool lnv_menu_bar_next_(const LnvUi *ui, uint32_t *cursor, LnvNode *out_bar)
{
    uint64_t raw = 0u;
    void *payload = NULL;
    while (lnv_handle_table_next(&ui->nodes, cursor, &raw, &payload)) {
        const LnvUiNode_ *n = (const LnvUiNode_ *)payload;
        if (lnv_wmb_state_(ui, n->self_handle) != NULL) {
            *out_bar = n->self_handle;
            return true;
        }
    }
    return false;
}

const LnvMenuModel *lnv_menu_bar_model_(const LnvUi *ui, LnvNode menu_bar)
{
    const LnvUiMenuBarState_ *st = lnv_wmb_state_(ui, menu_bar);
    return st != NULL ? st->model : NULL;
}
