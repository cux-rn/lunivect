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

LNV_EXTERN_C_END

#endif /* LUNIVECT_SRC_APP_MENU_BRIDGE_INTERNAL_H */
