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
uint64_t lnv_menu_model_version_(const LnvMenuModel *model);
LnvResult lnv_menu_model_subscribe_(const LnvMenuModel *model, LnvMenuModelObserverFn_ fn,
                                    void *user, LnvMenuModelObsId_ *out_id);
void lnv_menu_model_unsubscribe_(const LnvMenuModel *model, LnvMenuModelObsId_ id);
void lnv_menu_bar_set_native_hidden_(LnvUi *ui, LnvNode menu_bar, bool hidden);

LNV_EXTERN_C_END

#endif /* LUNIVECT_SRC_UI_MENU_MODEL_INTERNAL_H */
