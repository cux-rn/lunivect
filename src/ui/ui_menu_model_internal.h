/*
 * Lunivect UI - Internal LnvMenuModel tree and observer API shared by MenuBar and LnvApp
 * (RFC-0028 §2, T5-WB-02). Zero dependency on Lunivect::Platform.
 * SPDX-License-Identifier: MIT
 */
#ifndef LUNIVECT_SRC_UI_MENU_MODEL_INTERNAL_H
#define LUNIVECT_SRC_UI_MENU_MODEL_INTERNAL_H

#include "lunivect/ui_workbench.h"

LNV_EXTERN_C_BEGIN

typedef struct LnvMenuModelNode_ {
    LnvMenuModelItemKind kind;
    char *command_name;
    size_t command_name_len;
    char *label_utf8;
    size_t label_len;
    uint32_t role;
    LnvMenuPlatformMask platform_mask;
    struct LnvMenuModelNode_ *children;
    uint32_t child_count;
} LnvMenuModelNode_;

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
uint64_t lnv_menu_model_version_(const LnvMenuModel *model);
LnvResult lnv_menu_model_subscribe_(const LnvMenuModel *model, LnvMenuModelObserverFn_ fn,
                                    void *user, LnvMenuModelObsId_ *out_id);
void lnv_menu_model_unsubscribe_(const LnvMenuModel *model, LnvMenuModelObsId_ id);
void lnv_menu_bar_set_native_hidden_(LnvUi *ui, LnvNode menu_bar, bool hidden);
/* Changes when a MenuBar is created or gets another model. */
uint32_t lnv_menu_bar_seq_(const LnvUi *ui);
/* Walks the MenuBars of `ui`, detached ones too. Start with `*cursor == 0`. */
bool lnv_menu_bar_next_(const LnvUi *ui, uint32_t *cursor, LnvNode *out_bar);
const LnvMenuModel *lnv_menu_bar_model_(const LnvUi *ui, LnvNode menu_bar);

LNV_EXTERN_C_END

#endif /* LUNIVECT_SRC_UI_MENU_MODEL_INTERNAL_H */
