/*
 * Lunivect Platform - global application menu bar validation, mirror, and epoch rules (RFC-0026 §7).
 * SPDX-License-Identifier: MIT
 */
#include "platform_internal.h"

#include <limits.h>
#include <string.h>

static bool lnv_app_menu_valid_text_(const char *s, size_t max_bytes, size_t *out_len)
{
    size_t len = 0u;
    size_t i;
    if (s == NULL) return false;
    while (len <= max_bytes && s[len] != '\0') ++len;
    if (len == 0u || len > max_bytes) return false;
    if (!lnv_utf8_validate(s, len, NULL)) return false;
    for (i = 0u; i < len; ++i) {
        unsigned char c = (unsigned char)s[i];
        if (c < 0x20u || c == 0x7Fu) return false;
    }
    if (out_len != NULL) *out_len = len;
    return true;
}

static bool lnv_app_menu_is_os_action_role_(LnvAppMenuRole role)
{
    return role == LNV_APP_MENU_ROLE_HIDE ||
           role == LNV_APP_MENU_ROLE_HIDE_OTHERS ||
           role == LNV_APP_MENU_ROLE_SHOW_ALL ||
           role == LNV_APP_MENU_ROLE_MINIMIZE ||
           role == LNV_APP_MENU_ROLE_ZOOM ||
           role == LNV_APP_MENU_ROLE_TOGGLE_FULLSCREEN;
}

static bool lnv_app_menu_is_system_submenu_role_(LnvAppMenuRole role)
{
    return role == LNV_APP_MENU_ROLE_SERVICES ||
           role == LNV_APP_MENU_ROLE_WINDOW_MENU ||
           role == LNV_APP_MENU_ROLE_HELP_MENU;
}

static bool lnv_app_menu_is_fn_key_(LnvKey key)
{
    return key >= LNV_KEY_FROM_SCANCODE(LNV_SCANCODE_F1) &&
           key <= LNV_KEY_FROM_SCANCODE(LNV_SCANCODE_F12);
}

static bool lnv_app_menu_is_modifier_key_(LnvKey key)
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

static LnvKey lnv_app_menu_norm_key_(LnvKey key)
{
    if (key >= (LnvKey)'A' && key <= (LnvKey)'Z') {
        return key + ((LnvKey)'a' - (LnvKey)'A');
    }
    return key;
}

typedef struct LnvAppMenuShortcutRec_ {
    LnvKey key;
    LnvKeyMods mods;
} LnvAppMenuShortcutRec_;

typedef struct LnvAppMenuValidateCtx_ {
    const LnvPlatform *p;
    const char *fn;
    uint32_t seen_ids[LNV_APP_MENU_MAX_ITEMS];
    uint32_t seen_id_count;
    LnvAppMenuShortcutRec_ seen_shortcuts[LNV_APP_MENU_MAX_ITEMS];
    uint32_t seen_shortcut_count;
    bool seen_services;
    bool seen_window_menu;
    bool seen_help_menu;
    uint32_t total_nodes;
    size_t total_str_bytes;
} LnvAppMenuValidateCtx_;

static LnvResult lnv_app_menu_validate_level_(LnvAppMenuValidateCtx_ *vc,
                                              const LnvAppMenuItem *items,
                                              uint32_t count,
                                              uint32_t depth)
{
    uint32_t i;
    if (count > 0u && items == NULL) {
        return lnv_platform_fail_(vc->p, LNV_ERR_INVALID_ARGUMENT, "%s: non-zero count with NULL items", vc->fn);
    }
    if (depth == 0u && count > LNV_APP_MENU_MAX_TOP_MENUS) {
        return lnv_platform_fail_(vc->p, LNV_ERR_LIMIT_EXCEEDED, "%s: top menu count %u exceeds %u",
                                  vc->fn, (unsigned)count, (unsigned)LNV_APP_MENU_MAX_TOP_MENUS);
    }
    if (count > 0u && depth >= LNV_APP_MENU_MAX_DEPTH) {
        return lnv_platform_fail_(vc->p, LNV_ERR_LIMIT_EXCEEDED, "%s: menu depth exceeds %u",
                                  vc->fn, (unsigned)LNV_APP_MENU_MAX_DEPTH);
    }
    for (i = 0u; i < count; ++i) {
        const LnvAppMenuItem *it = &items[i];
        size_t label_len = 0u;
        uint32_t j;
        if (vc->total_nodes >= LNV_APP_MENU_MAX_ITEMS) {
            return lnv_platform_fail_(vc->p, LNV_ERR_LIMIT_EXCEEDED, "%s: total item count exceeds %u",
                                      vc->fn, (unsigned)LNV_APP_MENU_MAX_ITEMS);
        }
        if (it->kind > LNV_APP_MENU_ITEM_SEPARATOR) {
            return lnv_platform_fail_(vc->p, LNV_ERR_INVALID_ARGUMENT, "%s: unknown item kind %u",
                                      vc->fn, (unsigned)it->kind);
        }
        if (it->role > LNV_APP_MENU_ROLE_TOGGLE_FULLSCREEN) {
            return lnv_platform_fail_(vc->p, LNV_ERR_INVALID_ARGUMENT, "%s: unknown item role %u",
                                      vc->fn, (unsigned)it->role);
        }
        if (depth == 0u && it->kind != LNV_APP_MENU_ITEM_SUBMENU) {
            return lnv_platform_fail_(vc->p, LNV_ERR_INVALID_ARGUMENT,
                                      "%s: top-level item %u must be LNV_APP_MENU_ITEM_SUBMENU",
                                      vc->fn, (unsigned)i);
        }
        vc->total_nodes++;

        if (it->kind == LNV_APP_MENU_ITEM_SEPARATOR) {
            if (it->label_utf8 != NULL) {
                return lnv_platform_fail_(vc->p, LNV_ERR_INVALID_ARGUMENT,
                                          "%s: separator must have NULL label", vc->fn);
            }
            if (it->role != LNV_APP_MENU_ROLE_NONE) {
                return lnv_platform_fail_(vc->p, LNV_ERR_INVALID_ARGUMENT,
                                          "%s: separator must have LNV_APP_MENU_ROLE_NONE", vc->fn);
            }
            if (it->shortcut.key != LNV_KEY_UNKNOWN || it->shortcut.mods != 0u) {
                return lnv_platform_fail_(vc->p, LNV_ERR_INVALID_ARGUMENT,
                                          "%s: separator cannot have a shortcut", vc->fn);
            }
            if (it->submenu_count != 0u || it->submenu_items != NULL) {
                return lnv_platform_fail_(vc->p, LNV_ERR_INVALID_ARGUMENT,
                                          "%s: separator cannot have submenu", vc->fn);
            }
            continue;
        }

        if (lnv_app_menu_is_system_submenu_role_(it->role)) {
            if (it->kind != LNV_APP_MENU_ITEM_SUBMENU) {
                return lnv_platform_fail_(vc->p, LNV_ERR_INVALID_ARGUMENT,
                                          "%s: system submenu role %u requires SUBMENU kind",
                                          vc->fn, (unsigned)it->role);
            }
            if (it->role == LNV_APP_MENU_ROLE_SERVICES) {
                if (vc->seen_services) {
                    return lnv_platform_fail_(vc->p, LNV_ERR_INVALID_ARGUMENT,
                                              "%s: duplicate LNV_APP_MENU_ROLE_SERVICES submenu", vc->fn);
                }
                vc->seen_services = true;
            } else if (it->role == LNV_APP_MENU_ROLE_WINDOW_MENU) {
                if (vc->seen_window_menu) {
                    return lnv_platform_fail_(vc->p, LNV_ERR_INVALID_ARGUMENT,
                                              "%s: duplicate LNV_APP_MENU_ROLE_WINDOW_MENU submenu", vc->fn);
                }
                vc->seen_window_menu = true;
            } else if (it->role == LNV_APP_MENU_ROLE_HELP_MENU) {
                if (vc->seen_help_menu) {
                    return lnv_platform_fail_(vc->p, LNV_ERR_INVALID_ARGUMENT,
                                              "%s: duplicate LNV_APP_MENU_ROLE_HELP_MENU submenu", vc->fn);
                }
                vc->seen_help_menu = true;
            }
        } else if (lnv_app_menu_is_os_action_role_(it->role) || it->role == LNV_APP_MENU_ROLE_QUIT) {
            if (it->kind != LNV_APP_MENU_ITEM_ACTION) {
                return lnv_platform_fail_(vc->p, LNV_ERR_INVALID_ARGUMENT,
                                          "%s: role %u requires LNV_APP_MENU_ITEM_ACTION kind",
                                          vc->fn, (unsigned)it->role);
            }
        }

        if (it->item_id == 0u) {
            bool zero_allowed = (it->kind == LNV_APP_MENU_ITEM_SUBMENU) ||
                                lnv_app_menu_is_os_action_role_(it->role) ||
                                (it->role == LNV_APP_MENU_ROLE_QUIT);
            if (!zero_allowed) {
                return lnv_platform_fail_(vc->p, LNV_ERR_INVALID_ARGUMENT,
                                          "%s: non-system item must have non-zero item_id", vc->fn);
            }
        } else {
            for (j = 0u; j < vc->seen_id_count; ++j) {
                if (vc->seen_ids[j] == it->item_id) {
                    return lnv_platform_fail_(vc->p, LNV_ERR_INVALID_ARGUMENT,
                                              "%s: duplicate item_id %u", vc->fn, (unsigned)it->item_id);
                }
            }
            vc->seen_ids[vc->seen_id_count++] = it->item_id;
        }

        if (!lnv_app_menu_valid_text_(it->label_utf8, LNV_APP_MENU_MAX_LABEL_BYTES, &label_len)) {
            return lnv_platform_fail_(vc->p, LNV_ERR_INVALID_ARGUMENT,
                                      "%s: item %u label must be non-empty valid UTF-8 <= %u bytes without controls",
                                      vc->fn, (unsigned)it->item_id, (unsigned)LNV_APP_MENU_MAX_LABEL_BYTES);
        }
        if (lnv_add_overflow_size(vc->total_str_bytes, label_len + 1u, &vc->total_str_bytes)) {
            return lnv_platform_fail_(vc->p, LNV_ERR_OVERFLOW, "%s: menu string table overflow", vc->fn);
        }

        if (it->shortcut.key == LNV_KEY_UNKNOWN) {
            if (it->shortcut.mods != 0u) {
                return lnv_platform_fail_(vc->p, LNV_ERR_INVALID_ARGUMENT,
                                          "%s: item %u has shortcut modifiers without a key",
                                          vc->fn, (unsigned)it->item_id);
            }
        } else {
            LnvKeyMods allowed_mods = LNV_MOD_SHIFT | LNV_MOD_CTRL | LNV_MOD_ALT | LNV_MOD_SUPER;
            LnvKeyMods mods = it->shortcut.mods;
            LnvKey nkey = lnv_app_menu_norm_key_(it->shortcut.key);
            if (it->kind == LNV_APP_MENU_ITEM_SUBMENU) {
                return lnv_platform_fail_(vc->p, LNV_ERR_INVALID_ARGUMENT,
                                          "%s: submenu item %u cannot have a shortcut",
                                          vc->fn, (unsigned)it->item_id);
            }
            if ((mods & ~allowed_mods) != 0u) {
                return lnv_platform_fail_(vc->p, LNV_ERR_INVALID_ARGUMENT,
                                          "%s: item %u shortcut has unsupported modifier bits 0x%x",
                                          vc->fn, (unsigned)it->item_id, (unsigned)(mods & ~allowed_mods));
            }
            if (lnv_app_menu_is_modifier_key_(nkey)) {
                return lnv_platform_fail_(vc->p, LNV_ERR_INVALID_ARGUMENT,
                                          "%s: item %u shortcut key cannot be a modifier key",
                                          vc->fn, (unsigned)it->item_id);
            }
            if ((mods & (LNV_MOD_SUPER | LNV_MOD_CTRL | LNV_MOD_ALT)) == 0u &&
                !lnv_app_menu_is_fn_key_(nkey)) {
                return lnv_platform_fail_(vc->p, LNV_ERR_INVALID_ARGUMENT,
                                          "%s: item %u shortcut must include SUPER/CTRL/ALT or be F1..F12 (IME safety)",
                                          vc->fn, (unsigned)it->item_id);
            }
            for (j = 0u; j < vc->seen_shortcut_count; ++j) {
                if (vc->seen_shortcuts[j].key == nkey && vc->seen_shortcuts[j].mods == mods) {
                    return lnv_platform_fail_(vc->p, LNV_ERR_INVALID_ARGUMENT,
                                              "%s: duplicate shortcut (key=0x%x, mods=0x%x)",
                                              vc->fn, (unsigned)nkey, (unsigned)mods);
                }
            }
            vc->seen_shortcuts[vc->seen_shortcut_count].key = nkey;
            vc->seen_shortcuts[vc->seen_shortcut_count].mods = mods;
            vc->seen_shortcut_count++;
        }

        if (it->kind == LNV_APP_MENU_ITEM_SUBMENU) {
            if (it->submenu_count > 0u) {
                LnvResult r = lnv_app_menu_validate_level_(vc, it->submenu_items, it->submenu_count, depth + 1u);
                if (r != LNV_OK) return r;
            }
        } else if (it->submenu_count != 0u || it->submenu_items != NULL) {
            return lnv_platform_fail_(vc->p, LNV_ERR_INVALID_ARGUMENT,
                                      "%s: item %u cannot have submenu unless kind is SUBMENU",
                                      vc->fn, (unsigned)it->item_id);
        }
    }
    return LNV_OK;
}

static void lnv_app_menu_mirror_destroy_(const LnvAllocator *a, LnvAppMenuMirror_ *m)
{
    if (m == NULL) return;
    if (m->nodes != NULL) {
        lnv_free(a, m->nodes, (size_t)m->node_count * sizeof(LnvAppMenuMirrorNode_),
                 LNV_ALIGNOF(LnvAppMenuMirrorNode_));
    }
    if (m->root_indices != NULL) {
        lnv_free(a, m->root_indices, (size_t)m->root_count * sizeof(uint32_t), LNV_ALIGNOF(uint32_t));
    }
    if (m->strings != NULL) {
        lnv_free(a, m->strings, m->strings_bytes, 1u);
    }
    lnv_free(a, m, sizeof(LnvAppMenuMirror_), LNV_ALIGNOF(LnvAppMenuMirror_));
}

typedef struct LnvAppMenuFillCtx_ {
    LnvAppMenuMirror_ *m;
    uint32_t next_node;
    size_t next_str;
} LnvAppMenuFillCtx_;

static void lnv_app_menu_fill_level_(LnvAppMenuFillCtx_ *fc, const LnvAppMenuItem *items, uint32_t count,
                                     uint32_t *out_indices)
{
    uint32_t i;
    uint32_t base = fc->next_node;
    fc->next_node += count;
    for (i = 0u; i < count; ++i) {
        const LnvAppMenuItem *src = &items[i];
        uint32_t idx = base + i;
        LnvAppMenuMirrorNode_ *dst = &fc->m->nodes[idx];
        if (out_indices != NULL) out_indices[i] = idx;
        memset(dst, 0, sizeof(*dst));
        dst->item_id = (src->kind == LNV_APP_MENU_ITEM_SEPARATOR) ? 0u : src->item_id;
        dst->kind = src->kind;
        dst->role = src->role;
        dst->key = lnv_app_menu_norm_key_(src->shortcut.key);
        dst->mods = (dst->key == LNV_KEY_UNKNOWN) ? 0u : src->shortcut.mods;
        dst->enabled = src->enabled;
        dst->checked = (src->kind == LNV_APP_MENU_ITEM_CHECKBOX) ? src->checked : false;
        if (src->kind != LNV_APP_MENU_ITEM_SEPARATOR) {
            size_t len = strlen(src->label_utf8);
            dst->label_offset = fc->next_str;
            memcpy(fc->m->strings + fc->next_str, src->label_utf8, len + 1u);
            fc->next_str += len + 1u;
        }
        if (src->kind == LNV_APP_MENU_ITEM_SUBMENU && src->submenu_count > 0u) {
            dst->first_child = fc->next_node;
            dst->child_count = src->submenu_count;
            lnv_app_menu_fill_level_(fc, src->submenu_items, src->submenu_count, NULL);
        }
    }
}

static LnvResult lnv_app_menu_build_mirror_(LnvPlatform *p, const char *fn,
                                            const LnvAppMenuItem *top_menus, uint32_t count,
                                            LnvAppMenuMirror_ **out_mirror)
{
    LnvAppMenuValidateCtx_ vc;
    LnvAppMenuMirror_ *m;
    LnvAppMenuFillCtx_ fc;
    LnvResult r;
    *out_mirror = NULL;
    if (count == 0u) {
        if (top_menus != NULL) {
            return lnv_platform_fail_(p, LNV_ERR_INVALID_ARGUMENT,
                                      "%s: reset to default requires top_menus == NULL and count == 0", fn);
        }
        return LNV_OK;
    }
    memset(&vc, 0, sizeof(vc));
    vc.p = p;
    vc.fn = fn;
    r = lnv_app_menu_validate_level_(&vc, top_menus, count, 0u);
    if (r != LNV_OK) return r;

    m = (LnvAppMenuMirror_ *)lnv_alloc(p->allocator, sizeof(LnvAppMenuMirror_), LNV_ALIGNOF(LnvAppMenuMirror_));
    if (m == NULL) return lnv_platform_fail_(p, LNV_ERR_OUT_OF_MEMORY, "%s: out of memory", fn);
    memset(m, 0, sizeof(*m));
    m->node_count = vc.total_nodes;
    m->root_count = count;
    m->strings_bytes = vc.total_str_bytes > 0u ? vc.total_str_bytes : 1u;
    m->nodes = (LnvAppMenuMirrorNode_ *)lnv_alloc_array(p->allocator, vc.total_nodes,
                                                        sizeof(LnvAppMenuMirrorNode_),
                                                        LNV_ALIGNOF(LnvAppMenuMirrorNode_));
    m->root_indices = (uint32_t *)lnv_alloc_array(p->allocator, count, sizeof(uint32_t), LNV_ALIGNOF(uint32_t));
    m->strings = (char *)lnv_alloc(p->allocator, m->strings_bytes, 1u);
    if (m->nodes == NULL || m->root_indices == NULL || m->strings == NULL) {
        lnv_app_menu_mirror_destroy_(p->allocator, m);
        return lnv_platform_fail_(p, LNV_ERR_OUT_OF_MEMORY, "%s: out of memory", fn);
    }
    m->strings[0] = '\0';
    memset(&fc, 0, sizeof(fc));
    fc.m = m;
    lnv_app_menu_fill_level_(&fc, top_menus, count, m->root_indices);
    *out_mirror = m;
    return LNV_OK;
}

static LnvAppMenuMirrorNode_ *lnv_app_menu_find_node_(const LnvAppMenuMirror_ *m, uint32_t item_id)
{
    uint32_t i;
    if (m == NULL || item_id == 0u) return NULL;
    for (i = 0u; i < m->node_count; ++i) {
        if (m->nodes[i].item_id == item_id && m->nodes[i].kind != LNV_APP_MENU_ITEM_SEPARATOR) {
            return &m->nodes[i];
        }
    }
    return NULL;
}

void lnv_platform_app_menu_free_(LnvPlatform *p)
{
    if (p == NULL) return;
    if (p->be != NULL && p->be->app_menu_destroy != NULL) {
        p->be->app_menu_destroy(p);
    }
    lnv_app_menu_mirror_destroy_(p->allocator, p->app_menu_mirror);
    p->app_menu_mirror = NULL;
    p->app_menu_epoch = 0u;
    p->has_last_app_menu_focus_gen = false;
    p->last_app_menu_focus_gen = 0u;
}

bool lnv_platform_app_menu_accept_event_(const LnvPlatform *p, const LnvEvent *ev)
{
    const LnvAppMenuMirrorNode_ *node;
    if (p == NULL || ev == NULL || ev->type != LNV_EVENT_APP_MENU_ACTIVATED) return true;
    if (ev->window_id != 0u) return false;
    if (p->app_menu_epoch == 0u || ev->u.app_menu.menu_epoch != p->app_menu_epoch) return false;
    if (p->app_menu_mirror == NULL) return false;
    node = lnv_app_menu_find_node_(p->app_menu_mirror, ev->u.app_menu.item_id);
    if (node == NULL || !node->enabled) return false;
    return true;
}

LnvResult lnv_platform_set_app_menu(LnvPlatform *platform,
                                    const LnvAppMenuItem *top_menus, uint32_t count,
                                    uint64_t *out_menu_epoch)
{
    static const char fn[] = "lnv_platform_set_app_menu";
    LnvAppMenuMirror_ *new_mirror = NULL;
    uint64_t next_epoch;
    LnvResult r;
    LNV_VERIFY_ARG(platform != NULL);
    r = lnv_platform_enter_pub_(platform, fn);
    if (r != LNV_OK) return r;
    if (platform->host_cb_depth > 0u || platform->in_drag_modal) {
        return lnv_platform_fail_(platform, LNV_ERR_PRECONDITION,
                                  "%s: cannot replace app menu re-entrantly", fn);
    }
    if (platform->be->set_app_menu == NULL) {
        return lnv_platform_fail_(platform, LNV_ERR_UNSUPPORTED,
                                  "%s: not supported by the %s backend", fn, platform->be->name);
    }
    if (platform->app_menu_epoch == UINT64_MAX) {
        return lnv_platform_fail_(platform, LNV_ERR_OVERFLOW, "%s: menu_epoch overflow", fn);
    }
    r = lnv_app_menu_build_mirror_(platform, fn, top_menus, count, &new_mirror);
    if (r != LNV_OK) return r;
    next_epoch = platform->app_menu_epoch + 1u;
    r = platform->be->set_app_menu(platform, top_menus, count, new_mirror, next_epoch);
    if (r != LNV_OK) {
        lnv_app_menu_mirror_destroy_(platform->allocator, new_mirror);
        return r;
    }
    lnv_app_menu_mirror_destroy_(platform->allocator, platform->app_menu_mirror);
    platform->app_menu_mirror = new_mirror;
    platform->app_menu_epoch = next_epoch;
    if (out_menu_epoch != NULL) *out_menu_epoch = next_epoch;
    return LNV_OK;
}

uint64_t lnv_platform_app_menu_epoch(const LnvPlatform *platform)
{
    if (platform == NULL) return 0u;
    if (lnv_platform_enter_pub_(platform, "lnv_platform_app_menu_epoch") != LNV_OK) return 0u;
    if (platform->be == NULL || platform->be->set_app_menu == NULL) return 0u;
    return platform->app_menu_epoch;
}

LnvResult lnv_platform_app_menu_set_item_state(LnvPlatform *platform, uint32_t item_id,
                                               bool enabled, bool checked)
{
    static const char fn[] = "lnv_platform_app_menu_set_item_state";
    LnvAppMenuMirrorNode_ *node;
    LnvResult r;
    LNV_VERIFY_ARG(platform != NULL);
    r = lnv_platform_enter_pub_(platform, fn);
    if (r != LNV_OK) return r;
    if (platform->host_cb_depth > 0u || platform->in_drag_modal) {
        return lnv_platform_fail_(platform, LNV_ERR_PRECONDITION,
                                  "%s: cannot update app menu item re-entrantly", fn);
    }
    if (platform->be->set_app_menu == NULL || platform->be->set_app_menu_item_state == NULL ||
        (platform->kind == LNV_PLATFORM_BACKEND_HOST && platform->host.set_app_menu_item_state == NULL)) {
        return lnv_platform_fail_(platform, LNV_ERR_UNSUPPORTED,
                                  "%s: not supported by the %s backend", fn, platform->be->name);
    }
    if (item_id == 0u) {
        return lnv_platform_fail_(platform, LNV_ERR_INVALID_ARGUMENT, "%s: item_id must be non-zero", fn);
    }
    node = lnv_app_menu_find_node_(platform->app_menu_mirror, item_id);
    if (node == NULL) {
        return lnv_platform_fail_(platform, LNV_ERR_NOT_FOUND, "%s: item_id %u not found", fn, (unsigned)item_id);
    }
    r = platform->be->set_app_menu_item_state(platform, item_id, enabled, checked);
    if (r != LNV_OK) return r;
    node->enabled = enabled;
    if (node->kind == LNV_APP_MENU_ITEM_CHECKBOX) {
        node->checked = checked;
    }
    return LNV_OK;
}
