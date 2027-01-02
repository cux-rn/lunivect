/*
 * Lunivect UI - Desktop workbench infrastructure (RFC-0028, T5-WB-01).
 * SPDX-License-Identifier: MIT
 *
 * PR 1 scope: command registry extensions & listeners (§1.3), custom icon registration (§1.4),
 * and multi-chord runtime keymap with conflict detection, AltGr/IME suppression & JSON I/O (§4.2).
 * MenuModel/MenuBar, ToolBar/StatusBar, and CommandPalette follow in T5-WB-02..04.
 *
 * @stability experimental
 */
#ifndef LUNIVECT_UI_WORKBENCH_H
#define LUNIVECT_UI_WORKBENCH_H

#include "lunivect/ui.h"
#include "lunivect/drawing.h"

LNV_EXTERN_C_BEGIN

/* ==== LnvMenuModel & MenuBar (RFC-0028 §2.2-§2.3, T5-WB-02) ================================== */

typedef struct LnvMenuModel LnvMenuModel;

typedef uint32_t LnvMenuModelItemKind;
#define LNV_MENU_MODEL_COMMAND   0u /* binds `command_name` (or OS-handled role) */
#define LNV_MENU_MODEL_SUBMENU   1u /* nested submenu with `children[0..child_count-1]` */
#define LNV_MENU_MODEL_SEPARATOR 2u

typedef uint32_t LnvMenuPlatformMask;
#define LNV_MENU_PLAT_ALL     0u   /* visible on all desktop platforms */
#define LNV_MENU_PLAT_WINDOWS 0x1u
#define LNV_MENU_PLAT_LINUX   0x2u
#define LNV_MENU_PLAT_MACOS   0x4u

#define LNV_MENU_MODEL_MAX_TOP_MENUS   32u
#define LNV_MENU_MODEL_MAX_DEPTH       8u
#define LNV_MENU_MODEL_MAX_ITEMS       512u
#define LNV_MENU_MODEL_MAX_LABEL_BYTES 256u

/* Array element (RFC-0021 §3 cat. ③): flags + reserved0/reserved1 must be 0.
 *
 * What an item with both `role` and `command_name` does, never more than one of the two:
 * - UNDO..SELECT_ALL: the `TextField` or `TextArea` that has the focus takes it. If there is none or it has no
 *   use for it (COPY without a selection), the command runs.
 *   A widget of the application with an `event` callback of its own is asked the same way (RFC-0043 §10.3): it gets KEY_DOWN with
 *   LNV_MOD_PRIMARY and 'z', 'y' (or 'z' with LNV_MOD_SHIFT), 'x', 'c', 'v' or 'a', and returns true if it has done it, so what it has for Ctrl+C is
 *   enough. Nobody knows beforehand whether it has a use for it, so the item follows its command: disabled while that is. Without
 *   a command it can always be chosen. For an item that says when the widget can copy, bind a command of the same name to the widget.
 * - QUIT, CLOSE_WINDOW: the command runs if one of that name is found, for example to ask about unsaved
 *   changes. Otherwise macOS does its default action (quit request, close request); a `MenuBar` disables it.
 * - HIDE, HIDE_OTHERS, SHOW_ALL, MINIMIZE, ZOOM, TOGGLE_FULLSCREEN: macOS does it by itself and ignores the
 *   command. A `MenuBar` leaves the first three out and runs the command for the others.
 * - ABOUT, SETTINGS and items without a role: the command runs.
 * An item whose command is not found from the focused node is disabled. */
typedef struct LnvMenuModelItem {
    LnvMenuModelItemKind kind;
    const char *command_name;         /* COMMAND: target command name (NULL only if OS-handled role) */
    const char *label_utf8;           /* SUBMENU: required; COMMAND: optional override (NULL = command label) */
    uint32_t role;                    /* 0 = NONE; cross-platform role matching RFC-0026 §7 LnvAppMenuRole 0..19 */
    LnvMenuPlatformMask platform_mask;/* 0 = all platforms */
    const struct LnvMenuModelItem *children;
    uint32_t child_count;
    uint32_t flags;                   /* must be 0 */
    uint32_t reserved0;               /* must be 0 */
    uint32_t reserved1;               /* must be 0 */
} LnvMenuModelItem;

LNV_INLINE LnvMenuModelItem lnv_menu_model_item_default(void)
{
    LnvMenuModelItem d;
    d.kind = LNV_MENU_MODEL_COMMAND;
    d.command_name = NULL;
    d.label_utf8 = NULL;
    d.role = 0u;
    d.platform_mask = LNV_MENU_PLAT_ALL;
    d.children = NULL;
    d.child_count = 0u;
    d.flags = 0u;
    d.reserved0 = 0u;
    d.reserved1 = 0u;
    return d;
}

/**
 * Create a declarative menu model by validating and deep-copying `top_menus`.
 * Top-level items must all be `LNV_MENU_MODEL_SUBMENU`. Validates depth (<=8), total items (<=512),
 * UTF-8/label limits (<=256B), zero flags/reserved fields, and role constraints
 * (`SERVICES`/`WINDOW_MENU`/`HELP_MENU` on SUBMENU only, <=1 each; `TOGGLE_FULLSCREEN` on COMMAND only).
 * @thread owner-thread (of `ctx`)
 * @ownership Caller owns `*out_model` (NULL on error); destroy with lnv_menu_model_destroy.
 *            All input strings and arrays are deep-copied before return.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_MUST_CHECK LNV_API LnvResult lnv_menu_model_create(LnvContext *ctx, const LnvMenuModelItem *top_menus,
                                                       uint32_t count, LnvMenuModel **out_model);

/**
 * Atomically replace all items in `model` and notify all bound `MenuBar`s and `LnvApp`.
 * On any validation or OOM error, previous items remain intact.
 * @thread owner-thread
 * @ownership Borrows `model` and `top_menus` (deep-copied before return).
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_menu_model_set_items(LnvMenuModel *model, const LnvMenuModelItem *top_menus,
                                           uint32_t count);

/**
 * Destroy `model` (NULL-safe). Automatically unbinds from every attached `MenuBar` and `LnvApp`
 * via internal observer teardown before freeing (callers do not need to unbind manually first).
 * @thread owner-thread
 * @ownership Consumes `model`.
 * @return None.
 * @stability experimental
 */
LNV_API void lnv_menu_model_destroy(LnvMenuModel *model);

/**
 * Bind or clear (`model == NULL`) the declarative menu model rendered by `menu_bar`.
 * Destroying `model` automatically unbinds `menu_bar`.
 *
 * Standard edit roles (`LNV_APP_MENU_ROLE_UNDO`, `REDO`, `CUT`, `COPY`, `PASTE`, `SELECT_ALL`)
 * deliver their corresponding primary-shortcut key directly to the previously focused text control
 * (or custom widget with an `event` callback) bypassing ancestor `LNV_HANDLER_PREVIEW` key filters,
 * so the command does not execute a second time. Applications that want to restrict paste or other
 * edit operations should guard the control or command rather than relying solely on a preview key
 * handler. On macOS native menus, the same direct delivery applies whenever the role's command is
 * registered.
 * @thread owner-thread
 * @ownership Borrows `ui` and `model`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, LNV_ERR_PRECONDITION (layout/draw),
 *         LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_menu_bar_set_model(LnvUi *ui, LnvNode menu_bar, const LnvMenuModel *model);

/* ==== §1.3 Command state, query, enumeration & listeners ===================================== */

typedef uint32_t LnvCommandChangeFlags;
#define LNV_COMMAND_CHANGE_CREATED   0x01u
#define LNV_COMMAND_CHANGE_DESTROYED 0x02u
#define LNV_COMMAND_CHANGE_ENABLED   0x04u
#define LNV_COMMAND_CHANGE_CHECKED   0x08u
#define LNV_COMMAND_CHANGE_LABEL     0x10u
#define LNV_COMMAND_CHANGE_ICON      0x20u
#define LNV_COMMAND_CHANGE_SHORTCUT  0x40u /* emitted when keymap overrides change effective chords */

typedef uint64_t LnvCommandListenerId;

/** Snapshot of command metadata and current state. @stability experimental */
typedef struct LnvCommandInfo {
    uint32_t size;                    /* = sizeof(LnvCommandInfo) */
    LnvCommand handle;
    const char *name;                 /* borrowed until next command mutation or destroy on owner-thread */
    const char *label;                /* borrowed; "" if unset */
    const char *icon_name;            /* borrowed; NULL if unset */
    const char *radio_group;          /* borrowed; NULL if unset */
    const char *category;             /* borrowed; NULL if unset */
    LnvNode scope;
    LnvShortcut default_first;
    LnvShortcut default_second;
    bool enabled;
    bool checkable;
    bool checked;
} LnvCommandInfo;

LNV_INLINE LnvCommandInfo lnv_command_info_default(void)
{
    LnvCommandInfo info;
    info.size = (uint32_t)sizeof(LnvCommandInfo);
    info.handle.id = 0u;
    info.name = NULL;
    info.label = NULL;
    info.icon_name = NULL;
    info.radio_group = NULL;
    info.category = NULL;
    info.scope.id = 0u;
    info.default_first.key = LNV_KEY_UNKNOWN;
    info.default_first.mods = 0u;
    info.default_second.key = LNV_KEY_UNKNOWN;
    info.default_second.mods = 0u;
    info.enabled = false;
    info.checkable = false;
    info.checked = false;
    return info;
}

typedef void (*LnvCommandListenerFn)(LnvUi *ui, LnvCommand command,
                                     LnvCommandChangeFlags changed, void *user);

/**
 * Set checked state of a checkable command. For radio-grouped commands, setting `checked == true`
 * atomically unchecks siblings in the same `(scope, radio_group)` and notifies listeners.
 * @thread owner-thread
 * @ownership Borrows `ui`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, LNV_ERR_PRECONDITION (!checkable or
 *         called during layout/draw), or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_ui_command_set_checked(LnvUi *ui, LnvCommand command, bool checked);

/**
 * Query whether `command` is valid, checkable, and currently checked.
 * @thread owner-thread
 * @ownership Pure query.
 * @return true if valid, checkable, and checked; false otherwise.
 * @stability experimental
 */
LNV_API bool lnv_ui_command_is_checked(const LnvUi *ui, LnvCommand command);

/**
 * Update display label of `command` (UTF-8 <= 256B, deep-copied) and emit LNV_COMMAND_CHANGE_LABEL.
 * @thread owner-thread
 * @ownership Borrows `ui` and `label_utf8`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_STALE_HANDLE,
 *         LNV_ERR_PRECONDITION (layout/draw), LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_ui_command_set_label(LnvUi *ui, LnvCommand command, const char *label_utf8);

/**
 * Update icon name of `command` (`NULL` clears; UTF-8 <= 128B, deep-copied) and emit LNV_COMMAND_CHANGE_ICON.
 * @thread owner-thread
 * @ownership Borrows `ui` and `icon_name`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_STALE_HANDLE,
 *         LNV_ERR_PRECONDITION (layout/draw), LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_ui_command_set_icon(LnvUi *ui, LnvCommand command, const char *icon_name);

/**
 * Snapshot metadata and current state of `command` into `*out_info` (within `out_info->size`).
 * @thread owner-thread
 * @ownership Borrows `ui`; string pointers in `*out_info` are borrowed until next command mutation/destroy.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_ui_command_get_info(const LnvUi *ui, LnvCommand command, LnvCommandInfo *out_info);

/**
 * Return the total number of live registered commands in `ui`.
 * @thread owner-thread
 * @ownership Pure query.
 * @return Live command count (0 on NULL or wrong thread).
 * @stability experimental
 */
LNV_API uint32_t lnv_ui_command_count(const LnvUi *ui);

/**
 * Enumerate live command handles in stable registration order.
 * Passing `out_commands == NULL && cap == 0` queries `*out_total` only.
 * @thread owner-thread
 * @ownership Borrows `ui`; writes up to `cap` handles into `out_commands` and total live count into `*out_total`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_ui_command_enumerate(const LnvUi *ui, LnvCommand *out_commands,
                                           uint32_t cap, uint32_t *out_total);

/**
 * Subscribe to command registry lifecycle and state changes (single source of truth fan-out).
 * @thread owner-thread
 * @ownership Borrows `ui`; caller keeps `user` valid until removed or `ui` destroyed.
 *            Writes non-zero `*out_id` (0 on error).
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED (>64 listeners),
 *         LNV_ERR_PRECONDITION (layout/draw), LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_ui_command_add_listener(LnvUi *ui, LnvCommandListenerFn fn, void *user,
                                              LnvCommandListenerId *out_id);

/**
 * Unsubscribe a command listener. Unknown/zero ID is a no-op; safe to call reentrantly from inside a listener.
 * @thread owner-thread
 * @ownership Borrows `ui`.
 * @return None.
 * @stability experimental
 */
LNV_API void lnv_ui_command_remove_listener(LnvUi *ui, LnvCommandListenerId id);

/* ==== §1.4 Application custom icon registration ============================================== */

#define LNV_UI_MAX_CUSTOM_ICONS        1024u
#define LNV_UI_MAX_ICON_NAME_BYTES     128u
#define LNV_UI_MAX_ICON_BITMAP_DIM     256u
#define LNV_UI_MAX_ICON_PATH_COMMANDS  1024u
#define LNV_UI_MAX_ICON_PATH_POINTS    4096u

typedef uint32_t LnvIconKind;
#define LNV_ICON_VECTOR 0u /* LnvPathData + viewbox; tinted with theme/foreground color */
#define LNV_ICON_BITMAP 1u /* straight-alpha RGBA8 pixels; deep-copied, lazy GPU upload */
#define LNV_ICON_DRAWING 2u /* LnvDrawing, for example from an .svg file: `currentColor` in it is the foreground color */

typedef uint32_t LnvIconFlags;
#define LNV_ICON_FLAG_STROKE   0x1u /* VECTOR only: stroke path instead of fill */
#define LNV_ICON_FLAG_TINTABLE 0x2u /* BITMAP only: multiply RGB by foreground tint */
#define LNV_ICON_FLAG_RECOLOR  0x4u /* DRAWING only: all of it in the foreground color (LNV_DRAWING_RECOLOR) */

/** Custom icon description (vector path, RGBA8 bitmap or drawing). @stability experimental */
typedef struct LnvIconDesc {
    uint32_t size;                    /* = sizeof(LnvIconDesc) */
    LnvIconKind kind;
    LnvIconFlags flags;
    /* VECTOR fields (ignored when kind == LNV_ICON_BITMAP): */
    const LnvPathData *path;          /* deep-copied commands & points; <= 1024 cmds / 4096 pts */
    float viewbox_width;              /* finite > 0 */
    float viewbox_height;             /* finite > 0 */
    LnvFillRule fill_rule;            /* default LNV_FILL_NONZERO (when FLAG_STROKE is clear) */
    float stroke_width;               /* finite > 0 in viewbox units (when FLAG_STROKE is set) */
    /* BITMAP fields (ignored when kind == LNV_ICON_VECTOR): */
    const uint8_t *rgba8_pixels;      /* straight-alpha RGBA8, deep-copied */
    uint32_t width;                   /* 1..256 */
    uint32_t height;                  /* 1..256 */
    uint32_t stride_bytes;            /* 0 = width * 4; otherwise >= width * 4 */
    /* DRAWING (tail extension): */
    LnvDrawing *drawing;              /* the registry takes a reference; drawn in its proportions in the middle of the icon */
} LnvIconDesc;

LNV_INLINE LnvIconDesc lnv_icon_desc_default(void)
{
    LnvIconDesc d;
    d.size = (uint32_t)sizeof(LnvIconDesc);
    d.kind = LNV_ICON_VECTOR;
    d.flags = 0u;
    d.path = NULL;
    d.viewbox_width = 16.0f;
    d.viewbox_height = 16.0f;
    d.fill_rule = LNV_FILL_NONZERO;
    d.stroke_width = 1.5f;
    d.rgba8_pixels = NULL;
    d.width = 0u;
    d.height = 0u;
    d.stride_bytes = 0u;
    d.drawing = NULL;
    return d;
}

/**
 * Register or replace a custom icon under `name` (1..128B valid UTF-8, no control chars) on `ui`.
 * Vector paths and RGBA8 bitmaps are deep-copied before return; bitmap GPU textures are created
 * lazily on draw and automatically recreated after GPU device loss.
 * @thread owner-thread
 * @ownership Borrows `ui`, `name`, and `desc` (all payloads deep-copied before return).
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_OVERFLOW,
 *         LNV_ERR_PRECONDITION (layout/draw), LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_ui_icon_register(LnvUi *ui, const char *name, const LnvIconDesc *desc);

/**
 * lnv_ui_icon_register for a drawing (lunivect/drawing.h): wherever the name of an icon is written, `name` is this drawing then.
 * What is `currentColor` in it follows the foreground color of the widget, with hover, disabled, themes and transitions; other
 * colors stay as they are, and all of it is as translucent as the foreground.
 * @param flags 0 or LNV_ICON_FLAG_RECOLOR, for icons that are drawn in black instead of `currentColor`.
 * @thread owner-thread
 * @ownership Takes a reference to `drawing`, which ends when the icon is replaced or removed, or with `ui`.
 * @return As lnv_ui_icon_register.
 * @stability experimental
 */
LNV_API LnvResult lnv_ui_icon_register_drawing(LnvUi *ui, const char *name, LnvDrawing *drawing, LnvIconFlags flags);

/**
 * Unregister a custom icon by `name` (restoring any built-in icon of the same name). No-op if absent.
 * @thread owner-thread
 * @ownership Borrows `ui` and `name`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION (layout/draw), or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_ui_icon_unregister(LnvUi *ui, const char *name);

/**
 * Query whether `name` resolves to a registered custom or built-in icon on `ui`.
 * @thread owner-thread
 * @ownership Pure query.
 * @return true if found, false otherwise.
 * @stability experimental
 */
LNV_API bool lnv_ui_icon_exists(const LnvUi *ui, const char *name);

/* ==== §4.2 Keymap, multi-chord bindings & two-chord state machine ============================ */

#define LNV_KEYMAP_MAX_JSON_BYTES         (256u * 1024u)
#define LNV_KEYMAP_MAX_BINDINGS           2048u
#define LNV_KEYMAP_MAX_CHORDS_PER_COMMAND 4u
#define LNV_KEYMAP_MAX_JSON_DEPTH         8u
#define LNV_KEYMAP_MAX_KEY_STR_BYTES      64u

/** One single-stroke or two-stroke shortcut binding. @stability experimental */
typedef struct LnvKeyChord {
    LnvShortcut first;                /* key == LNV_KEY_UNKNOWN means unbound */
    LnvShortcut second;               /* key == LNV_KEY_UNKNOWN means single-stroke */
} LnvKeyChord;

typedef uint32_t LnvKeybindingOrigin;
#define LNV_KEYBINDING_DEFAULT       0u
#define LNV_KEYBINDING_USER_OVERRIDE 1u
#define LNV_KEYBINDING_USER_UNBIND   2u

typedef uint32_t LnvKeyConflictKind;
#define LNV_KEY_CONFLICT_EXACT  1u    /* identical chord in overlapping scopes */
#define LNV_KEY_CONFLICT_PREFIX 2u    /* single stroke collides with two-chord prefix in overlapping scopes */

/** Reported conflict entry from lnv_ui_keymap_find_conflicts. @stability experimental */
typedef struct LnvKeybindingConflict {
    LnvKeyConflictKind kind;
    LnvKeyChord existing_chord;
    LnvNode existing_scope;           /* {0} = global */
    char command_name[LNV_UI_MAX_COMMAND_STR_BYTES];
} LnvKeybindingConflict;

typedef uint32_t LnvKeyChordCancelReason;
#define LNV_KEY_CHORD_CANCEL_NONE     0u /* used in LNV_UI_EVENT_KEY_CHORD_PENDING */
#define LNV_KEY_CHORD_CANCEL_ESCAPE   1u
#define LNV_KEY_CHORD_CANCEL_MISMATCH 2u
#define LNV_KEY_CHORD_CANCEL_TIMEOUT  3u
#define LNV_KEY_CHORD_CANCEL_FOCUS    4u
#define LNV_KEY_CHORD_CANCEL_IME      5u

/** Event payload for LNV_UI_EVENT_KEY_CHORD_PENDING / CANCELLED. @stability experimental */
typedef struct LnvKeyChordEventArgs {
    LnvKeyChord pending;              /* first filled, second empty */
    LnvKeyChordCancelReason reason;   /* NONE for PENDING; cancel cause for CANCELLED */
} LnvKeyChordEventArgs;

/**
 * Configure two-chord timeout in milliseconds (valid range [200, 10000]; default 1500).
 * @thread owner-thread
 * @ownership Borrows `ui`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION (layout/draw), or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_ui_keymap_set_chord_timeout_ms(LnvUi *ui, uint32_t timeout_ms);

/**
 * Set user keymap overrides for `command_name` (up to 4 chords; `count == 0` explicitly unbinds
 * the command's default shortcut). `chords[0]` is used for display text. Retains overrides even
 * if `command_name` is not registered yet. Rebuilds key index and emits `LNV_COMMAND_CHANGE_SHORTCUT`.
 * Each call walks the UI tree once to refresh menu shortcuts; use `lnv_ui_keymap_load_json` for bulk updates.
 * @thread owner-thread
 * @ownership Borrows `ui`, `command_name`, and `chords[0..count-1]` (deep-copied).
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED (>4 chords or >2048 bindings),
 *         LNV_ERR_PRECONDITION (layout/draw), LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_ui_keymap_set_user(LnvUi *ui, const char *command_name,
                                         const LnvKeyChord *chords, uint32_t count);

/**
 * Remove user overrides for `command_name` (`NULL` resets ALL user overrides back to defaults).
 * Rebuilds key index and emits `LNV_COMMAND_CHANGE_SHORTCUT`.
 * @thread owner-thread
 * @ownership Borrows `ui` and `command_name`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION, or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_ui_keymap_reset_user(LnvUi *ui, const char *command_name);

/**
 * Query effective chords (`0..4`) for `command_name` (resolved against `scope`, `{0}` = global).
 * Passing `out_chords == NULL && cap == 0` queries `*out_count` and `*out_origin` only.
 * @thread owner-thread
 * @ownership Borrows `ui`; writes up to `cap` chords into `out_chords`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_ui_keymap_get_effective(const LnvUi *ui, const char *command_name, LnvNode scope,
                                              LnvKeyChord *out_chords, uint32_t cap, uint32_t *out_count,
                                              LnvKeybindingOrigin *out_origin);

/**
 * Find all exact and prefix conflicts for `chord` overlapping `scope` (`{0}` = global).
 * Two bindings overlap iff scopes are equal, ancestor/descendant, or either is `{0}`.
 * Passing `out == NULL && cap == 0` queries `*out_total` only.
 * @thread owner-thread
 * @ownership Borrows `ui`; writes up to `cap` entries into `out` and total count into `*out_total`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_ui_keymap_find_conflicts(const LnvUi *ui, LnvKeyChord chord, LnvNode scope,
                                               LnvKeybindingConflict *out, uint32_t cap,
                                               uint32_t *out_total);

/**
 * Format `chord` into platform-idiomatic UTF-8 text (e.g. "Ctrl+K, Ctrl+C" or "Cmd+K, Cmd+C").
 * `buf == NULL || cap == 0` queries required bytes (excluding NUL) in `*out_len`.
 * @thread owner-thread
 * @ownership Borrows `ui`; writes NUL-terminated UTF-8 into `buf`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_ui_keymap_format_chord(const LnvUi *ui, LnvKeyChord chord,
                                             char *buf, size_t cap, size_t *out_len);

/**
 * Serialize user keymap overrides (including entries for not-yet-registered commands) as versioned
 * UTF-8 JSON: `{"version":1,"bindings":[{"command":"edit.redo","keys":["Primary+Y","Primary+Shift+Z"]},
 * {"command":"file.save","keys":[]}]}` (empty `keys` array = explicit user unbind).
 * Replaces `out_json` atomically on LNV_OK; leaves `out_json` untouched on failure.
 * @thread owner-thread
 * @ownership Borrows `ui` and `out_json`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_ui_keymap_save_json(const LnvUi *ui, LnvStrBuf *out_json);

/**
 * Parse and atomically replace user keymap overrides from untrusted UTF-8 JSON.
 * Strict limits (`<= 256 KiB`, depth `<= 8`, bindings `<= 2048`,
 * `<= 4` chords per command, duplicate object keys and duplicate command entries rejected,
 * unknown `version != 1` rejected, malformed key strings rejected).
 * On any failure, existing user bindings remain 100% unchanged.
 * @thread owner-thread
 * @ownership Borrows `ui` and `json[0..len)`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_INVALID_DATA, LNV_ERR_LIMIT_EXCEEDED,
 *         LNV_ERR_PRECONDITION (layout/draw), LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_ui_keymap_load_json(LnvUi *ui, const char *json, size_t len);

/* ==== ToolBar (RFC-0028 §3.1, T5-WB-03) ====================================================== */

#define LNV_TOOLBAR_MAX_ITEMS 128u

typedef uint32_t LnvToolBarItemKind;
#define LNV_TOOLBAR_ITEM_COMMAND   0u /* binds command_name; inherits label/icon/enabled/checked/shortcut */
#define LNV_TOOLBAR_ITEM_SEPARATOR 1u
#define LNV_TOOLBAR_ITEM_SPACER    2u /* flexible spacer pushing following items to far end */
#define LNV_TOOLBAR_ITEM_CUSTOM    3u /* detached LnvNode child (e.g. search TextField / ComboBox) */

typedef uint32_t LnvToolBarDisplayMode;
#define LNV_TOOLBAR_DISPLAY_ICON_ONLY        0u
#define LNV_TOOLBAR_DISPLAY_TEXT_ONLY        1u
#define LNV_TOOLBAR_DISPLAY_ICON_TEXT_BESIDE 2u
#define LNV_TOOLBAR_DISPLAY_ICON_TEXT_BELOW  3u

/* Array element (RFC-0021 §3 cat. ③): flags + reserved0/reserved1 must be 0. */
typedef struct LnvToolBarItemDesc {
    LnvToolBarItemKind kind;
    const char *command_name;     /* COMMAND only (1..256B UTF-8) */
    const char *tooltip_utf8;     /* optional override; NULL uses command label + effective primary shortcut */
    LnvNode custom_node;          /* CUSTOM only; detached node owned by ToolBar ONLY on LNV_OK */
    bool hide_in_overflow;        /* CUSTOM only: true = hide when overflowing; false = move into popup */
    uint32_t flags;               /* must be 0 */
    uint32_t reserved0;           /* must be 0 */
    uint32_t reserved1;           /* must be 0 */
} LnvToolBarItemDesc;

LNV_INLINE LnvToolBarItemDesc lnv_tool_bar_item_desc_default(void)
{
    LnvToolBarItemDesc d;
    d.kind = LNV_TOOLBAR_ITEM_COMMAND;
    d.command_name = NULL;
    d.tooltip_utf8 = NULL;
    d.custom_node.id = 0u;
    d.hide_in_overflow = false;
    d.flags = 0u;
    d.reserved0 = 0u;
    d.reserved1 = 0u;
    return d;
}

/**
 * Atomically replace all items of `tool_bar`. On error, previous items remain intact and any
 * `custom_node` entries remain caller-owned.
 * @thread owner-thread
 * @ownership Borrows `ui` and `items`; takes ownership of `custom_node` children ONLY on LNV_OK.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_STALE_HANDLE,
 *         LNV_ERR_PRECONDITION (layout/draw), LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_tool_bar_set_items(LnvUi *ui, LnvNode tool_bar,
                                         const LnvToolBarItemDesc *items, uint32_t count);

/* ==== StatusBar (RFC-0028 §3.2, T5-WB-03) ==================================================== */

#define LNV_STATUS_BAR_MAX_SECTIONS   32u
#define LNV_STATUS_BAR_MAX_TEXT_BYTES 512u
#define LNV_STATUS_BAR_MAX_ID_BYTES   64u

typedef uint32_t LnvStatusSectionKind;
#define LNV_STATUS_SECTION_TEXT     0u /* plain text label (e.g. cursor Ln/Col, chord hint) */
#define LNV_STATUS_SECTION_COMMAND  1u /* clickable command trigger (e.g. UTF-8 / LF / branch) */
#define LNV_STATUS_SECTION_PROGRESS 2u /* compact progress bar (determinate 0..1 or indeterminate) + label */
#define LNV_STATUS_SECTION_CUSTOM   3u /* detached custom LnvNode */

typedef uint32_t LnvStatusSectionAlign;
#define LNV_STATUS_ALIGN_START 0u      /* left in LTR, right in RTL */
#define LNV_STATUS_ALIGN_END   1u      /* right in LTR, left in RTL */

/* Array element (RFC-0021 §3 cat. ③): flags + reserved0/reserved1 must be 0. */
typedef struct LnvStatusSectionDesc {
    const char *section_id;        /* unique stable key (1..64B UTF-8) */
    LnvStatusSectionKind kind;
    LnvStatusSectionAlign align;
    const char *text_utf8;         /* initial text (<= 512B; optional) */
    const char *command_name;      /* COMMAND only */
    const char *tooltip_utf8;      /* optional <= 256B */
    LnvNode custom_node;           /* CUSTOM only */
    float min_width_dip;           /* >= 0; 0 = fit content */
    float max_width_dip;           /* 0 = unbounded */
    float flex;                    /* >= 0; stretch weight */
    int32_t priority;              /* higher priority kept longer when bar shrinks */
    bool visible;                  /* default true */
    bool live_region;              /* default false; opt-in polite screen-reader announcement for this section */
    uint32_t flags;                /* must be 0 */
    uint32_t reserved0;            /* must be 0 */
    uint32_t reserved1;            /* must be 0 */
} LnvStatusSectionDesc;

LNV_INLINE LnvStatusSectionDesc lnv_status_section_desc_default(void)
{
    LnvStatusSectionDesc d;
    d.section_id = NULL;
    d.kind = LNV_STATUS_SECTION_TEXT;
    d.align = LNV_STATUS_ALIGN_START;
    d.text_utf8 = NULL;
    d.command_name = NULL;
    d.tooltip_utf8 = NULL;
    d.custom_node.id = 0u;
    d.min_width_dip = 0.0f;
    d.max_width_dip = 0.0f;
    d.flex = 0.0f;
    d.priority = 0;
    d.visible = true;
    d.live_region = false;
    d.flags = 0u;
    d.reserved0 = 0u;
    d.reserved1 = 0u;
    return d;
}

/**
 * Atomically configure all sections of `status_bar`. Rejects duplicate `section_id`, non-finite
 * widths/flex, non-zero flags/reserved, or limits exceeded without mutating existing sections.
 * @thread owner-thread
 * @ownership Borrows `ui` and `sections`; takes ownership of `custom_node` ONLY on LNV_OK.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_STALE_HANDLE,
 *         LNV_ERR_PRECONDITION (layout/draw), LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_status_bar_set_sections(LnvUi *ui, LnvNode status_bar,
                                              const LnvStatusSectionDesc *sections, uint32_t count);

/**
 * Update text of an existing TEXT / COMMAND / PROGRESS section without rebuilding the bar.
 * Emits a polite live-region announcement only when the section has `live_region == true`.
 * @thread owner-thread
 * @ownership Borrows `ui`, `section_id`, and `text_utf8`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_NOT_FOUND, LNV_ERR_LIMIT_EXCEEDED,
 *         LNV_ERR_STALE_HANDLE, LNV_ERR_PRECONDITION (layout/draw), LNV_ERR_OUT_OF_MEMORY,
 *         or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_status_bar_set_text(LnvUi *ui, LnvNode status_bar,
                                          const char *section_id, const char *text_utf8);

/**
 * Update progress state of a PROGRESS section (`value_0_1` clamped to [0,1]; NaN/Inf rejected).
 * @thread owner-thread
 * @ownership Borrows `ui` and `section_id`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_NOT_FOUND, LNV_ERR_STALE_HANDLE,
 *         LNV_ERR_PRECONDITION (layout/draw), or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_status_bar_set_progress(LnvUi *ui, LnvNode status_bar,
                                              const char *section_id, float value_0_1,
                                              bool indeterminate, bool visible);

/**
 * Toggle visibility of an existing section.
 * @thread owner-thread
 * @ownership Borrows `ui` and `section_id`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_NOT_FOUND, LNV_ERR_STALE_HANDLE,
 *         LNV_ERR_PRECONDITION (layout/draw), or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_status_bar_set_visible(LnvUi *ui, LnvNode status_bar,
                                             const char *section_id, bool visible);

/* ==== CommandPalette (RFC-0028 §5.2, T5-WB-04) =============================================== */

#define LNV_PALETTE_MAX_PROVIDERS       16u
#define LNV_PALETTE_MAX_PREFIX_BYTES    16u
#define LNV_PALETTE_MAX_QUERY_BYTES     256u
#define LNV_PALETTE_MAX_RESULTS         200u
#define LNV_PALETTE_MAX_HIGHLIGHT_SPANS 32u
#define LNV_PALETTE_MAX_ITEM_TEXT_BYTES 512u

typedef uint64_t LnvPaletteProviderId;
typedef struct LnvPaletteQuery LnvPaletteQuery;

typedef struct LnvTextByteSpan {
    uint32_t start;                   /* UTF-8 byte offset within label_utf8 */
    uint32_t len;                     /* UTF-8 byte length */
} LnvTextByteSpan;

/* Array element (RFC-0021 §3 cat. ③): flags + reserved0/reserved1 must be 0. */
typedef struct LnvPaletteItem {
    uint64_t item_id;                 /* provider-defined stable ID */
    const char *label_utf8;           /* primary text (1..512B UTF-8, copied) */
    const char *detail_utf8;          /* optional secondary text/category/address (<= 512B) */
    const char *shortcut_utf8;        /* optional right-aligned shortcut/badge (<= 64B) */
    const char *icon_name;            /* optional icon name (<= 128B) */
    int32_t score;                    /* higher ranks first; built-in commands score ~0..10k (fuzzy/detail), +1e6 (contiguous), +1e7 (label); prefix "" reserves up to 50 of 200 slots for provider items */
    const LnvTextByteSpan *highlights;/* optional highlight spans (<= 32) */
    uint32_t highlight_count;
    bool enabled;                     /* false = shown dimmed, Enter ignored */
    uint32_t flags;                   /* must be 0 */
    uint32_t reserved0;               /* must be 0 */
    uint32_t reserved1;               /* must be 0 */
} LnvPaletteItem;

typedef void (*LnvPaletteQueryFn)(void *user, LnvPaletteQuery *query);
typedef void (*LnvPaletteExecuteFn)(void *user, uint64_t item_id);

typedef struct LnvPaletteProviderDesc {
    uint32_t size;                    /* = sizeof(LnvPaletteProviderDesc) */
    const char *prefix_utf8;          /* e.g. "@", ":", "#" ("" = mixed mode merged with built-in commands; unique per palette) */
    const char *placeholder_utf8;     /* optional search input placeholder when prefix active */
    LnvPaletteQueryFn query;          /* required; `query` borrowed for call duration */
    LnvPaletteExecuteFn execute;      /* required */
    void *user;
} LnvPaletteProviderDesc;

LNV_INLINE LnvPaletteProviderDesc lnv_palette_provider_desc_default(void)
{
    LnvPaletteProviderDesc d;
    d.size = (uint32_t)sizeof(LnvPaletteProviderDesc);
    d.prefix_utf8 = "";
    d.placeholder_utf8 = NULL;
    d.query = NULL;
    d.execute = NULL;
    d.user = NULL;
    return d;
}

/**
 * Increment atomic reference count of `query` so an async worker can safely hold it past `query()`.
 * @thread any-thread
 * @ownership Caller acquires one reference and must pair with `lnv_palette_query_release`.
 * @return None.
 * @stability experimental
 */
LNV_API void lnv_palette_query_retain(LnvPaletteQuery *query);

/**
 * Decrement atomic reference count of `query`, freeing its immutable buffer when count hits 0. NULL-safe.
 * @thread any-thread
 * @ownership Releases one reference.
 * @return None.
 * @stability experimental
 */
LNV_API void lnv_palette_query_release(LnvPaletteQuery *query);

/**
 * Poll whether `query` has been superseded, provider removed, or palette closed/destroyed.
 * @thread any-thread
 * @ownership Pure atomic load.
 * @return true if cancelled (or NULL), false while still current.
 * @stability experimental
 */
LNV_API bool lnv_palette_query_is_cancelled(const LnvPaletteQuery *query);

/**
 * Return immutable NUL-terminated UTF-8 query text (prefix stripped) owned by `query`.
 * Valid for as long as the caller holds a reference to `query`.
 * @thread any-thread
 * @ownership Borrowed from `query`.
 * @return Non-NULL UTF-8 string ("" on NULL), writing byte length to optional `*out_len`.
 * @stability experimental
 */
LNV_API const char *lnv_palette_query_text(const LnvPaletteQuery *query, size_t *out_len);

/**
 * Return maximum requested result count for `query` (<= LNV_PALETTE_MAX_RESULTS).
 * @thread any-thread
 * @ownership Pure immutable read.
 * @return Maximum result count (0 on NULL).
 * @stability experimental
 */
LNV_API uint32_t lnv_palette_query_max_results(const LnvPaletteQuery *query);

/**
 * Open `palette` as a top-centered dismissible overlay on `viewport`, saving `previous_focus`.
 * @thread owner-thread
 * @ownership Borrows `ui` and `initial_query_utf8`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_STALE_HANDLE,
 *         LNV_ERR_PRECONDITION (layout/draw), LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_command_palette_open(LnvUi *ui, LnvNode palette, LnvViewportId viewport,
                                           const char *initial_query_utf8);

/**
 * Close `palette`, cancel active `LnvPaletteQuery`, and restore `previous_focus`.
 * @thread owner-thread
 * @ownership Borrows `ui`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, LNV_ERR_PRECONDITION, or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_command_palette_close(LnvUi *ui, LnvNode palette);

/**
 * Register a custom sync/async data provider on `palette`. Rejects duplicate `prefix_utf8` or >16 providers.
 * @thread owner-thread
 * @ownership Borrows `ui` and `desc` (`desc->user` remains caller-owned until unregistered or palette destroyed).
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_ALREADY_EXISTS, LNV_ERR_LIMIT_EXCEEDED,
 *         LNV_ERR_STALE_HANDLE, LNV_ERR_PRECONDITION, LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_command_palette_add_provider(LnvUi *ui, LnvNode palette,
                                                   const LnvPaletteProviderDesc *desc,
                                                   LnvPaletteProviderId *out_id);

/**
 * Unregister a custom provider and cancel any active query bound to it. Safe if unknown/0.
 * @thread owner-thread
 * @ownership Borrows `ui`.
 * @return None.
 * @stability experimental
 */
LNV_API void lnv_command_palette_remove_provider(LnvUi *ui, LnvNode palette, LnvPaletteProviderId id);

/**
 * Submit sync or async results for `query` on the UI owner thread.
 * If `query` is cancelled, belongs to another palette, or its provider was removed, discards cleanly
 * (returns `LNV_OK`, `*out_accepted = false`). Deep-copies all items/spans (<= 200 items, zero flags/reserved).
 * @thread owner-thread
 * @ownership Borrows `ui`, `query`, and `items[0..count-1]`; writes optional `*out_accepted`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_STALE_HANDLE,
 *         LNV_ERR_PRECONDITION (layout/draw), LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_command_palette_submit_results(LnvUi *ui, LnvNode palette,
                                                     const LnvPaletteQuery *query,
                                                     const LnvPaletteItem *items, uint32_t count,
                                                     bool is_final, bool *out_accepted);

LNV_EXTERN_C_END

#endif /* LUNIVECT_UI_WORKBENCH_H */
