/*
 * Lunivect App - internal declarations of UI menu-model hooks used by app_menu_bridge.c
 * (RFC-0028 §2, T5-WB-02). Mirrors src/ui/ui_menu_model_internal.h without including private
 * headers from src/ui.
 * SPDX-License-Identifier: MIT
 */
#ifndef LUNIVECT_SRC_APP_MENU_BRIDGE_INTERNAL_H
#define LUNIVECT_SRC_APP_MENU_BRIDGE_INTERNAL_H

#include "app_internal.h"
#include "lunivect/ui_workbench.h"

LNV_EXTERN_C_BEGIN

typedef struct LnvMenuModelNode_ LnvMenuModelNode_;
typedef uint64_t LnvMenuModelObsId_;
typedef void (*LnvMenuModelObserverFn_)(const LnvMenuModel *model, bool destroyed, void *user);

const LnvMenuModelNode_ *lnv_menu_model_top_menus_(const LnvMenuModel *model, uint32_t *out_count);
const LnvMenuModelNode_ *lnv_menu_model_node_at_(const LnvMenuModelNode_ *nodes, uint32_t idx);
const LnvMenuModelNode_ *lnv_menu_model_node_children_(const LnvMenuModelNode_ *node, uint32_t *out_count);
LnvMenuModelItemKind lnv_menu_model_node_kind_(const LnvMenuModelNode_ *node);
const char *lnv_menu_model_node_command_(const LnvMenuModelNode_ *node, size_t *out_len);
const char *lnv_menu_model_node_label_(const LnvMenuModelNode_ *node, size_t *out_len);
uint32_t lnv_menu_model_node_role_(const LnvMenuModelNode_ *node);
LnvMenuPlatformMask lnv_menu_model_node_platform_mask_(const LnvMenuModelNode_ *node);
LnvResult lnv_menu_model_subscribe_(const LnvMenuModel *model, LnvMenuModelObserverFn_ fn,
                                    void *user, LnvMenuModelObsId_ *out_id);
void lnv_menu_model_unsubscribe_(const LnvMenuModel *model, LnvMenuModelObsId_ id);
void lnv_menu_bar_set_native_hidden_(LnvUi *ui, LnvNode menu_bar, bool hidden);
/* Changes when a MenuBar is created or gets another model. */
uint32_t lnv_menu_bar_seq_(const LnvUi *ui);
/* Walks the MenuBars of `ui`, detached ones too. Start with `*cursor == 0`. */
bool lnv_menu_bar_next_(const LnvUi *ui, uint32_t *cursor, LnvNode *out_bar);
const LnvMenuModel *lnv_menu_bar_model_(const LnvUi *ui, LnvNode menu_bar);
/* A command called `name` whatever its scope is (src/ui/ui_events.c). */
bool lnv_uiev_find_any_command_(const LnvUi *ui, const char *name, LnvCommand *out_command);
/* Keymap first-stroke resolution shared with key-down dispatch (src/ui/ui_keymap.c). */
#define LNV_KEYMAP_RESOLVE_NONE    0u
#define LNV_KEYMAP_RESOLVE_COMMAND 1u
#define LNV_KEYMAP_RESOLVE_PREFIX  2u
uint32_t lnv_ui_keymap_resolve_first_stroke_(LnvUi *ui, LnvNode focus, LnvKey key, LnvKeyMods mods,
                                             LnvCommand *out_command);
uint64_t lnv_ui_keymap_gen_(const LnvUi *ui);
uint64_t lnv_ui_command_place_(const LnvUi *ui, LnvNode focus);
/* Events (src/ui/ui_events.c). */
bool lnv_ui_has_events_for_app_(const LnvUi *ui);
void lnv_ui_run_choices_for_app_(LnvUi *ui);   /* src/ui/widgets/widget_menu_bar.c */
LnvResult lnv_ui_push_edit_role_for_app_(LnvUi *ui, LnvViewportId viewport, const LnvEvent *event, LnvCommand command);
/* Uncapped internal command listeners (src/ui/ui_events.c) so the bridge does not consume user quota. */
typedef void (*LnvUiInternalCmdListenerFn_)(LnvUi *ui, LnvCommand cmd, uint32_t changed, void *user);
LnvResult lnv_uiev_add_internal_cmd_listener_(LnvUi *ui, LnvUiInternalCmdListenerFn_ fn, void *user,
                                              uint64_t *out_id);
void lnv_uiev_remove_internal_cmd_listener_(LnvUi *ui, uint64_t id);
/* Who gets Copy, Paste and the like while `node` has the focus (src/ui/widgets/widget_menu_bar.c). */
#define LNV_UI_EDIT_COMMAND 0u /* only the command of the item */
#define LNV_UI_EDIT_TEXT    1u /* a text control: it, whatever state the command is in */
#define LNV_UI_EDIT_ASK     2u /* a widget of the application with `event` of its own: it is asked before the command runs */
uint32_t lnv_ui_edit_target_for_app_(const LnvUi *ui, LnvNode node);

LNV_EXTERN_C_END

#endif /* LUNIVECT_SRC_APP_MENU_BRIDGE_INTERNAL_H */
