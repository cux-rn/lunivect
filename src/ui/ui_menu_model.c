/*
 * Lunivect UI - Declarative cross-platform LnvMenuModel (RFC-0028 §2.2, T5-WB-02).
 * SPDX-License-Identifier: MIT
 */
#include "ui_menu_model_internal.h"
#include "ui_internal.h"

#include <string.h>

typedef struct LnvMenuModelObs_ {
    LnvMenuModelObsId_ id;
    LnvMenuModelObserverFn_ fn;
    void *user;
} LnvMenuModelObs_;

struct LnvMenuModel {
    LnvContext *ctx;
    const LnvAllocator *alloc;
    LnvMenuModelNode_ *top_menus;
    uint32_t top_count;
    uint64_t version;
    uint64_t next_obs_id;
    LnvMenuModelObs_ *obs;
    uint32_t obs_count;
    uint32_t obs_cap;
    bool destroying;
};

typedef struct LnvMmValidateCtx_ {
    uint32_t total_items;
    bool seen_services;
    bool seen_window_menu;
    bool seen_help_menu;
} LnvMmValidateCtx_;

static bool lnv_mm_role_is_submenu_only_(uint32_t role)
{
    return role == 16u /* SERVICES */ || role == 17u /* WINDOW_MENU */ || role == 18u /* HELP_MENU */;
}

static bool lnv_mm_role_allows_null_cmd_(uint32_t role)
{
    return (role >= 1u && role <= 15u) || role == 19u;
}

static bool lnv_mm_valid_utf8_clean_(const char *s, size_t min_len, size_t max_len, size_t *out_len)
{
    size_t i = 0u;
    if (s == NULL) return false;
    while (i <= max_len && s[i] != '\0') {
        unsigned char c = (unsigned char)s[i];
        if (c < 0x20u || c == 0x7Fu) return false;
        if (c < 0x80u) {
            i++;
        } else if ((c & 0xE0u) == 0xC0u) {
            if (c < 0xC2u || i + 1u > max_len || (((unsigned char)s[i + 1u]) & 0xC0u) != 0x80u) return false;
            i += 2u;
        } else if ((c & 0xF0u) == 0xE0u) {
            unsigned char b1, b2;
            if (i + 2u > max_len) return false;
            b1 = (unsigned char)s[i + 1u];
            b2 = (unsigned char)s[i + 2u];
            if ((b1 & 0xC0u) != 0x80u || (b2 & 0xC0u) != 0x80u) return false;
            if (c == 0xE0u && b1 < 0xA0u) return false;
            if (c == 0xEDu && b1 >= 0xA0u) return false;
            i += 3u;
        } else if ((c & 0xF8u) == 0xF0u) {
            unsigned char b1, b2, b3;
            if (c > 0xF4u || i + 3u > max_len) return false;
            b1 = (unsigned char)s[i + 1u];
            b2 = (unsigned char)s[i + 2u];
            b3 = (unsigned char)s[i + 3u];
            if ((b1 & 0xC0u) != 0x80u || (b2 & 0xC0u) != 0x80u || (b3 & 0xC0u) != 0x80u) return false;
            if (c == 0xF0u && b1 < 0x90u) return false;
            if (c == 0xF4u && b1 >= 0x90u) return false;
            i += 4u;
        } else {
            return false;
        }
    }
    if (i > max_len || s[i] != '\0' || i < min_len) return false;
    if (out_len != NULL) *out_len = i;
    return true;
}

static void lnv_mm_free_nodes_(const LnvAllocator *alloc, LnvMenuModelNode_ *nodes, uint32_t count)
{
    uint32_t i;
    if (nodes == NULL) return;
    for (i = 0u; i < count; ++i) {
        if (nodes[i].command_name != NULL) {
            lnv_free(alloc, nodes[i].command_name, nodes[i].command_name_len + 1u, 1u);
        }
        if (nodes[i].label_utf8 != NULL) {
            lnv_free(alloc, nodes[i].label_utf8, nodes[i].label_len + 1u, 1u);
        }
        if (nodes[i].children != NULL) {
            lnv_mm_free_nodes_(alloc, nodes[i].children, nodes[i].child_count);
        }
    }
    lnv_free(alloc, nodes, (size_t)count * sizeof(LnvMenuModelNode_), LNV_ALIGNOF(LnvMenuModelNode_));
}

static LnvResult lnv_mm_clone_level_(LnvContext *ctx, const LnvAllocator *alloc,
                                     LnvMmValidateCtx_ *vc,
                                     const LnvMenuModelItem *items, uint32_t count,
                                     uint32_t depth, LnvMenuModelNode_ **out_nodes)
{
    LnvMenuModelNode_ *dst;
    uint32_t i;
    *out_nodes = NULL;

    if (depth == 0u && count > LNV_MENU_MODEL_MAX_TOP_MENUS) {
        return lnv_context_fail(ctx, LNV_ERR_LIMIT_EXCEEDED,
                                "lnv_menu_model: top-level menu count exceeds %u",
                                (unsigned)LNV_MENU_MODEL_MAX_TOP_MENUS);
    }
    if (depth >= LNV_MENU_MODEL_MAX_DEPTH) {
        return lnv_context_fail(ctx, LNV_ERR_LIMIT_EXCEEDED,
                                "lnv_menu_model: menu depth exceeds %u",
                                (unsigned)LNV_MENU_MODEL_MAX_DEPTH);
    }
    if (count == 0u) return LNV_OK;
    if (items == NULL) {
        return lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT, "lnv_menu_model: NULL items array");
    }

    dst = (LnvMenuModelNode_ *)lnv_alloc(alloc, (size_t)count * sizeof(LnvMenuModelNode_),
                                         LNV_ALIGNOF(LnvMenuModelNode_));
    if (dst == NULL) return LNV_ERR_OUT_OF_MEMORY;
    memset(dst, 0, (size_t)count * sizeof(LnvMenuModelNode_));

    for (i = 0u; i < count; ++i) {
        const LnvMenuModelItem *src = &items[i];
        LnvMenuModelNode_ *dn = &dst[i];
        size_t len = 0u;

        if (++vc->total_items > LNV_MENU_MODEL_MAX_ITEMS) {
            lnv_mm_free_nodes_(alloc, dst, count);
            return lnv_context_fail(ctx, LNV_ERR_LIMIT_EXCEEDED,
                                    "lnv_menu_model: total item count exceeds %u",
                                    (unsigned)LNV_MENU_MODEL_MAX_ITEMS);
        }
        if (src->flags != 0u || src->reserved0 != 0u || src->reserved1 != 0u ||
            src->kind > LNV_MENU_MODEL_SEPARATOR ||
            (src->platform_mask & ~(LNV_MENU_PLAT_WINDOWS | LNV_MENU_PLAT_LINUX | LNV_MENU_PLAT_MACOS)) != 0u ||
            src->role > 19u) {
            lnv_mm_free_nodes_(alloc, dst, count);
            return lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT, "lnv_menu_model: invalid item fields");
        }
        if (depth == 0u && src->kind != LNV_MENU_MODEL_SUBMENU) {
            lnv_mm_free_nodes_(alloc, dst, count);
            return lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT,
                                    "lnv_menu_model: top-level items must be SUBMENU");
        }

        dn->kind = src->kind;
        dn->role = src->role;
        dn->platform_mask = src->platform_mask;

        if (src->kind == LNV_MENU_MODEL_SUBMENU) {
            LnvResult r;
            if (src->command_name != NULL) {
                lnv_mm_free_nodes_(alloc, dst, count);
                return lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT,
                                        "lnv_menu_model: SUBMENU must not set command_name");
            }
            if (src->role == 19u /* TOGGLE_FULLSCREEN */ || (src->role != 0u && !lnv_mm_role_is_submenu_only_(src->role))) {
                lnv_mm_free_nodes_(alloc, dst, count);
                return lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT,
                                        "lnv_menu_model: invalid role %u on SUBMENU", (unsigned)src->role);
            }
            if (src->role == 16u) {
                if (vc->seen_services) {
                    lnv_mm_free_nodes_(alloc, dst, count);
                    return lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT, "lnv_menu_model: duplicate SERVICES role");
                }
                vc->seen_services = true;
            } else if (src->role == 17u) {
                if (vc->seen_window_menu) {
                    lnv_mm_free_nodes_(alloc, dst, count);
                    return lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT, "lnv_menu_model: duplicate WINDOW_MENU role");
                }
                vc->seen_window_menu = true;
            } else if (src->role == 18u) {
                if (vc->seen_help_menu) {
                    lnv_mm_free_nodes_(alloc, dst, count);
                    return lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT, "lnv_menu_model: duplicate HELP_MENU role");
                }
                vc->seen_help_menu = true;
            }
            if (!lnv_mm_valid_utf8_clean_(src->label_utf8, 1u, LNV_MENU_MODEL_MAX_LABEL_BYTES, &len)) {
                lnv_mm_free_nodes_(alloc, dst, count);
                return lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT, "lnv_menu_model: invalid SUBMENU label");
            }
            dn->label_utf8 = lnv_uival_strdup_(alloc, src->label_utf8, len);
            dn->label_len = len;
            if (dn->label_utf8 == NULL) {
                lnv_mm_free_nodes_(alloc, dst, count);
                return LNV_ERR_OUT_OF_MEMORY;
            }
            if (src->child_count > 0u) {
                r = lnv_mm_clone_level_(ctx, alloc, vc, src->children, src->child_count,
                                        depth + 1u, &dn->children);
                if (r != LNV_OK) {
                    lnv_mm_free_nodes_(alloc, dst, count);
                    return r;
                }
                dn->child_count = src->child_count;
            }
        } else if (src->kind == LNV_MENU_MODEL_COMMAND) {
            if (src->children != NULL || src->child_count != 0u) {
                lnv_mm_free_nodes_(alloc, dst, count);
                return lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT, "lnv_menu_model: COMMAND must have no children");
            }
            if (lnv_mm_role_is_submenu_only_(src->role)) {
                lnv_mm_free_nodes_(alloc, dst, count);
                return lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT,
                                        "lnv_menu_model: submenu-only role %u on COMMAND", (unsigned)src->role);
            }
            if (src->command_name == NULL || src->command_name[0] == '\0') {
                if (!lnv_mm_role_allows_null_cmd_(src->role)) {
                    lnv_mm_free_nodes_(alloc, dst, count);
                    return lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT,
                                            "lnv_menu_model: COMMAND requires command_name or OS-handled role");
                }
            } else {
                if (!lnv_mm_valid_utf8_clean_(src->command_name, 1u, LNV_UI_MAX_COMMAND_STR_BYTES, &len)) {
                    lnv_mm_free_nodes_(alloc, dst, count);
                    return lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT, "lnv_menu_model: invalid command_name");
                }
                dn->command_name = lnv_uival_strdup_(alloc, src->command_name, len);
                dn->command_name_len = len;
                if (dn->command_name == NULL) {
                    lnv_mm_free_nodes_(alloc, dst, count);
                    return LNV_ERR_OUT_OF_MEMORY;
                }
            }
            if (src->label_utf8 != NULL && src->label_utf8[0] != '\0') {
                if (!lnv_mm_valid_utf8_clean_(src->label_utf8, 1u, LNV_MENU_MODEL_MAX_LABEL_BYTES, &len)) {
                    lnv_mm_free_nodes_(alloc, dst, count);
                    return lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT, "lnv_menu_model: invalid COMMAND label");
                }
                dn->label_utf8 = lnv_uival_strdup_(alloc, src->label_utf8, len);
                dn->label_len = len;
                if (dn->label_utf8 == NULL) {
                    lnv_mm_free_nodes_(alloc, dst, count);
                    return LNV_ERR_OUT_OF_MEMORY;
                }
            }
        } else {
            /* SEPARATOR */
            if (src->children != NULL || src->child_count != 0u ||
                src->command_name != NULL || src->role != 0u ||
                (src->label_utf8 != NULL && src->label_utf8[0] != '\0')) {
                lnv_mm_free_nodes_(alloc, dst, count);
                return lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT,
                                        "lnv_menu_model: SEPARATOR must have empty command/label/role/children");
            }
        }
    }

    *out_nodes = dst;
    return LNV_OK;
}

static bool lnv_mm_obs_still_alive_(const LnvMenuModel *model, LnvMenuModelObsId_ id)
{
    uint32_t i;
    for (i = 0u; i < model->obs_count; ++i) {
        if (model->obs[i].id == id) return true;
    }
    return false;
}

static void lnv_mm_notify_all_(LnvMenuModel *model, bool destroyed)
{
    LnvMenuModelObs_ stack_snap[16];
    LnvMenuModelObs_ *snap = stack_snap;
    uint32_t n = model->obs_count;
    uint32_t i;
    if (n == 0u) return;
    if (n > 16u) {
        snap = (LnvMenuModelObs_ *)lnv_alloc(model->alloc, (size_t)n * sizeof(LnvMenuModelObs_),
                                             LNV_ALIGNOF(LnvMenuModelObs_));
        if (snap == NULL) {
            /* Best-effort in-place notify without allocation if OOM during teardown. */
            for (i = 0u; i < model->obs_count; ++i) {
                LnvMenuModelObs_ o = model->obs[i];
                if (o.fn != NULL) o.fn(model, destroyed, o.user);
            }
            return;
        }
    }
    memcpy(snap, model->obs, (size_t)n * sizeof(LnvMenuModelObs_));
    if (destroyed) {
        model->obs_count = 0u;
    }
    for (i = 0u; i < n; ++i) {
        if (destroyed || lnv_mm_obs_still_alive_(model, snap[i].id)) {
            if (snap[i].fn != NULL) snap[i].fn(model, destroyed, snap[i].user);
        }
    }
    if (snap != stack_snap) {
        lnv_free(model->alloc, snap, (size_t)n * sizeof(LnvMenuModelObs_), LNV_ALIGNOF(LnvMenuModelObs_));
    }
}

/* ==== Public LnvMenuModel API ================================================================ */

LnvResult lnv_menu_model_create(LnvContext *ctx, const LnvMenuModelItem *top_menus,
                                uint32_t count, LnvMenuModel **out_model)
{
    const LnvAllocator *alloc;
    LnvMmValidateCtx_ vc;
    LnvMenuModelNode_ *nodes = NULL;
    LnvMenuModel *m;
    LnvResult r;

    if (out_model != NULL) *out_model = NULL;
    LNV_VERIFY_ARG(ctx != NULL && out_model != NULL);
    r = lnv_context_check_thread(ctx);
    if (r != LNV_OK) return r;

    alloc = lnv_context_allocator(ctx);
    memset(&vc, 0, sizeof(vc));
    r = lnv_mm_clone_level_(ctx, alloc, &vc, top_menus, count, 0u, &nodes);
    if (r != LNV_OK) return r;

    m = (LnvMenuModel *)lnv_alloc(alloc, sizeof(LnvMenuModel), LNV_ALIGNOF(LnvMenuModel));
    if (m == NULL) {
        lnv_mm_free_nodes_(alloc, nodes, count);
        return LNV_ERR_OUT_OF_MEMORY;
    }
    memset(m, 0, sizeof(*m));
    m->ctx = ctx;
    m->alloc = alloc;
    m->top_menus = nodes;
    m->top_count = count;
    m->version = 1u;
    m->next_obs_id = 1u;
    *out_model = m;
    return LNV_OK;
}

LnvResult lnv_menu_model_set_items(LnvMenuModel *model, const LnvMenuModelItem *top_menus,
                                   uint32_t count)
{
    LnvMmValidateCtx_ vc;
    LnvMenuModelNode_ *new_nodes = NULL;
    LnvMenuModelNode_ *old_nodes;
    uint32_t old_count;
    LnvResult r;

    LNV_VERIFY_ARG(model != NULL);
    r = lnv_context_check_thread(model->ctx);
    if (r != LNV_OK) return r;
    if (model->destroying) return LNV_ERR_PRECONDITION;

    memset(&vc, 0, sizeof(vc));
    r = lnv_mm_clone_level_(model->ctx, model->alloc, &vc, top_menus, count, 0u, &new_nodes);
    if (r != LNV_OK) return r;

    old_nodes = model->top_menus;
    old_count = model->top_count;
    model->top_menus = new_nodes;
    model->top_count = count;
    model->version++;
    lnv_mm_free_nodes_(model->alloc, old_nodes, old_count);
    lnv_mm_notify_all_(model, false);
    return LNV_OK;
}

void lnv_menu_model_destroy(LnvMenuModel *model)
{
    const LnvAllocator *alloc;
    if (model == NULL) return;
    if (model->destroying) return;
    model->destroying = true;
    lnv_mm_notify_all_(model, true);
    alloc = model->alloc;
    lnv_mm_free_nodes_(alloc, model->top_menus, model->top_count);
    if (model->obs != NULL) {
        lnv_free(alloc, model->obs, (size_t)model->obs_cap * sizeof(LnvMenuModelObs_),
                 LNV_ALIGNOF(LnvMenuModelObs_));
    }
    lnv_free(alloc, model, sizeof(LnvMenuModel), LNV_ALIGNOF(LnvMenuModel));
}

/* ==== Internal MenuModel API for MenuBar & LnvApp ============================================ */

const LnvMenuModelNode_ *lnv_menu_model_top_menus_(const LnvMenuModel *model, uint32_t *out_count)
{
    if (model == NULL) {
        if (out_count != NULL) *out_count = 0u;
        return NULL;
    }
    if (out_count != NULL) *out_count = model->top_count;
    return model->top_menus;
}

const LnvMenuModelNode_ *lnv_menu_model_node_at_(const LnvMenuModelNode_ *nodes, uint32_t idx)
{
    return (nodes != NULL) ? &nodes[idx] : NULL;
}

const LnvMenuModelNode_ *lnv_menu_model_node_children_(const LnvMenuModelNode_ *node, uint32_t *out_count)
{
    if (out_count != NULL) *out_count = (node != NULL) ? node->child_count : 0u;
    return (node != NULL) ? node->children : NULL;
}

LnvMenuModelItemKind lnv_menu_model_node_kind_(const LnvMenuModelNode_ *node)
{
    return (node != NULL) ? node->kind : LNV_MENU_MODEL_SEPARATOR;
}

const char *lnv_menu_model_node_command_(const LnvMenuModelNode_ *node, size_t *out_len)
{
    if (out_len != NULL) *out_len = (node != NULL) ? node->command_name_len : 0u;
    return (node != NULL) ? node->command_name : NULL;
}

const char *lnv_menu_model_node_label_(const LnvMenuModelNode_ *node, size_t *out_len)
{
    if (out_len != NULL) *out_len = (node != NULL) ? node->label_len : 0u;
    return (node != NULL) ? node->label_utf8 : NULL;
}

uint32_t lnv_menu_model_node_role_(const LnvMenuModelNode_ *node)
{
    return (node != NULL) ? node->role : 0u;
}

LnvMenuPlatformMask lnv_menu_model_node_platform_mask_(const LnvMenuModelNode_ *node)
{
    return (node != NULL) ? node->platform_mask : 0u;
}

uint64_t lnv_menu_model_version_(const LnvMenuModel *model)
{
    return (model != NULL) ? model->version : 0u;
}

LnvResult lnv_menu_model_subscribe_(const LnvMenuModel *model_c, LnvMenuModelObserverFn_ fn,
                                    void *user, LnvMenuModelObsId_ *out_id)
{
    LnvMenuModel *model = (LnvMenuModel *)(uintptr_t)model_c;
    if (out_id != NULL) *out_id = 0u;
    if (model == NULL || fn == NULL || out_id == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (model->destroying) return LNV_ERR_PRECONDITION;
    if (model->obs_count == model->obs_cap) {
        uint32_t new_cap = (model->obs_cap == 0u) ? 4u : (model->obs_cap * 2u);
        LnvMenuModelObs_ *nb = (LnvMenuModelObs_ *)lnv_alloc(model->alloc,
                                                             (size_t)new_cap * sizeof(LnvMenuModelObs_),
                                                             LNV_ALIGNOF(LnvMenuModelObs_));
        if (nb == NULL) return LNV_ERR_OUT_OF_MEMORY;
        if (model->obs != NULL && model->obs_count > 0u) {
            memcpy(nb, model->obs, (size_t)model->obs_count * sizeof(LnvMenuModelObs_));
            lnv_free(model->alloc, model->obs, (size_t)model->obs_cap * sizeof(LnvMenuModelObs_),
                     LNV_ALIGNOF(LnvMenuModelObs_));
        }
        model->obs = nb;
        model->obs_cap = new_cap;
    }
    {
        LnvMenuModelObsId_ id = model->next_obs_id++;
        LnvMenuModelObs_ *slot = &model->obs[model->obs_count++];
        slot->id = id;
        slot->fn = fn;
        slot->user = user;
        *out_id = id;
    }
    return LNV_OK;
}

void lnv_menu_model_unsubscribe_(const LnvMenuModel *model_c, LnvMenuModelObsId_ id)
{
    LnvMenuModel *model = (LnvMenuModel *)(uintptr_t)model_c;
    uint32_t i;
    if (model == NULL || id == 0u) return;
    for (i = 0u; i < model->obs_count; ++i) {
        if (model->obs[i].id == id) {
            if (i + 1u < model->obs_count) {
                memmove(&model->obs[i], &model->obs[i + 1u],
                        (size_t)(model->obs_count - i - 1u) * sizeof(LnvMenuModelObs_));
            }
            model->obs_count--;
            return;
        }
    }
}
