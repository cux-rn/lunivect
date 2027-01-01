/*
 * Lunivect Platform - system tray common validation, mirror, and lifecycle (RFC-0026 §5).
 * SPDX-License-Identifier: MIT
 */
#include "platform_internal.h"

#include <string.h>

#define LNV_TRAY_MAX_ICON_BYTES_ (256u * 1024u)

static bool lnv_tray_valid_text_(const char *s, size_t max_bytes, bool allow_empty, size_t *out_len)
{
    size_t len = 0u;
    size_t i;
    if (s == NULL) return false;
    while (len <= max_bytes && s[len] != '\0') ++len;
    if (len > max_bytes) return false;
    if (!allow_empty && len == 0u) return false;
    if (len > 0u && !lnv_utf8_validate(s, len, NULL)) return false;
    for (i = 0u; i < len; ++i) {
        unsigned char c = (unsigned char)s[i];
        if (c < 0x20u || c == 0x7Fu) return false;
    }
    if (out_len != NULL) *out_len = len;
    return true;
}

static LnvResult lnv_tray_validate_icon_(const LnvPlatform *p, const char *fn,
                                         const LnvPlatformIcon *icon, size_t *out_bytes)
{
    size_t px = 0u;
    size_t bytes = 0u;
    if (icon == NULL) {
        *out_bytes = 0u;
        return LNV_OK;
    }
    if (icon->width == 0u || icon->height == 0u || icon->rgba8 == NULL) {
        return lnv_platform_fail_(p, LNV_ERR_INVALID_ARGUMENT, "%s: icon requires non-zero dimensions and rgba8", fn);
    }
    if (icon->width > LNV_TRAY_MAX_ICON_DIM || icon->height > LNV_TRAY_MAX_ICON_DIM) {
        return lnv_platform_fail_(p, LNV_ERR_LIMIT_EXCEEDED, "%s: icon %ux%u exceeds %u max dimension",
                                  fn, (unsigned)icon->width, (unsigned)icon->height, (unsigned)LNV_TRAY_MAX_ICON_DIM);
    }
    if (lnv_mul_overflow_size((size_t)icon->width, (size_t)icon->height, &px) ||
        lnv_mul_overflow_size(px, 4u, &bytes)) {
        return lnv_platform_fail_(p, LNV_ERR_OVERFLOW, "%s: icon byte size overflow", fn);
    }
    if (bytes > (size_t)LNV_TRAY_MAX_ICON_BYTES_) {
        return lnv_platform_fail_(p, LNV_ERR_LIMIT_EXCEEDED, "%s: icon exceeds %u byte limit",
                                  fn, (unsigned)LNV_TRAY_MAX_ICON_BYTES_);
    }
    *out_bytes = bytes;
    return LNV_OK;
}

typedef struct LnvTrayValidateCtx_ {
    const LnvPlatform *p;
    const char *fn;
    uint32_t seen_ids[LNV_TRAY_MAX_ITEMS];
    uint32_t seen_count;
    uint32_t total_nodes;
    size_t total_str_bytes;
} LnvTrayValidateCtx_;

static LnvResult lnv_tray_validate_level_(LnvTrayValidateCtx_ *vc, const LnvTrayMenuItem *items,
                                          uint32_t count, uint32_t depth)
{
    uint32_t i;
    if (count > 0u && items == NULL) {
        return lnv_platform_fail_(vc->p, LNV_ERR_INVALID_ARGUMENT, "%s: non-zero count with NULL items", vc->fn);
    }
    if (count > 0u && depth >= LNV_TRAY_MAX_DEPTH) {
        return lnv_platform_fail_(vc->p, LNV_ERR_LIMIT_EXCEEDED, "%s: menu depth exceeds %u",
                                  vc->fn, (unsigned)LNV_TRAY_MAX_DEPTH);
    }
    for (i = 0u; i < count; ++i) {
        const LnvTrayMenuItem *it = &items[i];
        if (vc->total_nodes >= LNV_TRAY_MAX_ITEMS) {
            return lnv_platform_fail_(vc->p, LNV_ERR_LIMIT_EXCEEDED, "%s: menu item count exceeds %u",
                                      vc->fn, (unsigned)LNV_TRAY_MAX_ITEMS);
        }
        if (it->kind > LNV_TRAY_ITEM_SEPARATOR) {
            return lnv_platform_fail_(vc->p, LNV_ERR_INVALID_ARGUMENT, "%s: unknown item kind %u",
                                      vc->fn, (unsigned)it->kind);
        }
        vc->total_nodes++;
        if (it->kind == LNV_TRAY_ITEM_SEPARATOR) {
            if (it->label_utf8 != NULL) {
                return lnv_platform_fail_(vc->p, LNV_ERR_INVALID_ARGUMENT, "%s: separator must have NULL label", vc->fn);
            }
            if (it->submenu_count != 0u || it->submenu_items != NULL) {
                return lnv_platform_fail_(vc->p, LNV_ERR_INVALID_ARGUMENT, "%s: separator cannot have submenu", vc->fn);
            }
            continue;
        }
        {
            size_t len = 0u;
            uint32_t j;
            if (it->item_id == 0u) {
                return lnv_platform_fail_(vc->p, LNV_ERR_INVALID_ARGUMENT, "%s: non-separator item_id must be non-zero",
                                          vc->fn);
            }
            for (j = 0u; j < vc->seen_count; ++j) {
                if (vc->seen_ids[j] == it->item_id) {
                    return lnv_platform_fail_(vc->p, LNV_ERR_INVALID_ARGUMENT, "%s: duplicate item_id %u",
                                              vc->fn, (unsigned)it->item_id);
                }
            }
            vc->seen_ids[vc->seen_count++] = it->item_id;
            if (!lnv_tray_valid_text_(it->label_utf8, LNV_TRAY_MAX_LABEL_BYTES, false, &len)) {
                return lnv_platform_fail_(vc->p, LNV_ERR_INVALID_ARGUMENT,
                                          "%s: item %u label must be non-empty valid UTF-8 <= %u bytes without controls",
                                          vc->fn, (unsigned)it->item_id, (unsigned)LNV_TRAY_MAX_LABEL_BYTES);
            }
            if (lnv_add_overflow_size(vc->total_str_bytes, len + 1u, &vc->total_str_bytes)) {
                return lnv_platform_fail_(vc->p, LNV_ERR_OVERFLOW, "%s: menu string table overflow", vc->fn);
            }
        }
        if (it->kind == LNV_TRAY_ITEM_SUBMENU) {
            if (it->submenu_count > 0u) {
                LnvResult r = lnv_tray_validate_level_(vc, it->submenu_items, it->submenu_count, depth + 1u);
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

static void lnv_tray_mirror_free_(const LnvAllocator *a, LnvTrayMenuMirror_ *m)
{
    if (m == NULL) return;
    if (m->nodes != NULL) {
        lnv_free(a, m->nodes, (size_t)m->node_count * sizeof(LnvTrayMirrorNode_), LNV_ALIGNOF(LnvTrayMirrorNode_));
    }
    if (m->root_indices != NULL) {
        lnv_free(a, m->root_indices, (size_t)m->root_count * sizeof(uint32_t), LNV_ALIGNOF(uint32_t));
    }
    if (m->strings != NULL) {
        lnv_free(a, m->strings, m->strings_bytes, 1u);
    }
    lnv_free(a, m, sizeof(LnvTrayMenuMirror_), LNV_ALIGNOF(LnvTrayMenuMirror_));
}

typedef struct LnvTrayFillCtx_ {
    LnvPlatform *p;
    uint32_t tray_id;
    LnvTrayMenuMirror_ *m;
    uint32_t next_node;
    size_t next_str;
} LnvTrayFillCtx_;

static void lnv_tray_fill_level_(LnvTrayFillCtx_ *fc, const LnvTrayMenuItem *items, uint32_t count,
                                 uint32_t *out_indices)
{
    uint32_t i;
    /* Reserve contiguous indices for this level first so sibling traversal stays O(count). */
    uint32_t base = fc->next_node;
    fc->next_node += count;
    for (i = 0u; i < count; ++i) {
        const LnvTrayMenuItem *src = &items[i];
        uint32_t idx = base + i;
        LnvTrayMirrorNode_ *dst = &fc->m->nodes[idx];
        if (out_indices != NULL) out_indices[i] = idx;
        memset(dst, 0, sizeof(*dst));
        dst->platform = fc->p;
        dst->tray_id = fc->tray_id;
        dst->item_id = (src->kind == LNV_TRAY_ITEM_SEPARATOR) ? 0u : src->item_id;
        dst->kind = src->kind;
        dst->enabled = src->enabled;
        dst->checked = (src->kind == LNV_TRAY_ITEM_CHECKBOX) ? src->checked : false;
        if (src->kind != LNV_TRAY_ITEM_SEPARATOR) {
            size_t len = strlen(src->label_utf8);
            dst->label_offset = fc->next_str;
            memcpy(fc->m->strings + fc->next_str, src->label_utf8, len + 1u);
            fc->next_str += len + 1u;
        }
        if (src->kind == LNV_TRAY_ITEM_SUBMENU && src->submenu_count > 0u) {
            dst->first_child = fc->next_node;
            dst->child_count = src->submenu_count;
            lnv_tray_fill_level_(fc, src->submenu_items, src->submenu_count, NULL);
        }
    }
}

static LnvResult lnv_tray_build_mirror_(LnvPlatform *p, uint32_t tray_id, const char *fn,
                                        const LnvTrayMenuItem *items, uint32_t count,
                                        LnvTrayMenuMirror_ **out_mirror)
{
    LnvTrayValidateCtx_ vc;
    LnvTrayMenuMirror_ *m;
    LnvTrayFillCtx_ fc;
    LnvResult r;
    *out_mirror = NULL;
    if (count == 0u) return LNV_OK;
    memset(&vc, 0, sizeof(vc));
    vc.p = p;
    vc.fn = fn;
    r = lnv_tray_validate_level_(&vc, items, count, 0u);
    if (r != LNV_OK) return r;

    m = (LnvTrayMenuMirror_ *)lnv_alloc(p->allocator, sizeof(LnvTrayMenuMirror_), LNV_ALIGNOF(LnvTrayMenuMirror_));
    if (m == NULL) return lnv_platform_fail_(p, LNV_ERR_OUT_OF_MEMORY, "%s: out of memory", fn);
    memset(m, 0, sizeof(*m));
    m->node_count = vc.total_nodes;
    m->root_count = count;
    m->strings_bytes = vc.total_str_bytes > 0u ? vc.total_str_bytes : 1u;
    m->nodes = (LnvTrayMirrorNode_ *)lnv_alloc_array(p->allocator, vc.total_nodes,
                                                     sizeof(LnvTrayMirrorNode_), LNV_ALIGNOF(LnvTrayMirrorNode_));
    m->root_indices = (uint32_t *)lnv_alloc_array(p->allocator, count, sizeof(uint32_t), LNV_ALIGNOF(uint32_t));
    m->strings = (char *)lnv_alloc(p->allocator, m->strings_bytes, 1u);
    if (m->nodes == NULL || m->root_indices == NULL || m->strings == NULL) {
        lnv_tray_mirror_free_(p->allocator, m);
        return lnv_platform_fail_(p, LNV_ERR_OUT_OF_MEMORY, "%s: out of memory", fn);
    }
    m->strings[0] = '\0';
    memset(&fc, 0, sizeof(fc));
    fc.p = p;
    fc.tray_id = tray_id;
    fc.m = m;
    lnv_tray_fill_level_(&fc, items, count, m->root_indices);
    *out_mirror = m;
    return LNV_OK;
}

static bool lnv_platform_has_tray_id_(const LnvPlatform *p, uint32_t id)
{
    const LnvPlatformTray *t;
    for (t = p->trays; t != NULL; t = t->next) {
        if (t->id == id) return true;
    }
    return false;
}

static void lnv_tray_free_now_(LnvPlatform *p, LnvPlatformTray *tray)
{
    LnvPlatformTray **link;
    for (link = &p->trays; *link != NULL; link = &(*link)->next) {
        if (*link == tray) {
            *link = tray->next;
            break;
        }
    }
    lnv_platform_drop_tray_events_(p, tray->id);
    if (p->be->tray_destroy != NULL) {
        p->be->tray_destroy(p, tray);
    }
    lnv_tray_mirror_free_(p->allocator, tray->menu);
    if (tray->icon_rgba8 != NULL) {
        lnv_free(p->allocator, tray->icon_rgba8, tray->icon_bytes, 1u);
    }
    if (tray->tooltip != NULL) {
        lnv_free(p->allocator, tray->tooltip, tray->tooltip_bytes, 1u);
    }
    lnv_free(p->allocator, tray, sizeof(LnvPlatformTray), LNV_ALIGNOF(LnvPlatformTray));
}

void lnv_platform_destroy_all_trays_(LnvPlatform *p)
{
    if (p == NULL) return;
    while (p->trays != NULL) {
        LNV_LOG_ERRORF(p->ctx, "platform", "leak: tray %u was not destroyed before its platform",
                       (unsigned)p->trays->id);
        lnv_tray_free_now_(p, p->trays);
    }
}

LnvResult lnv_platform_tray_create(LnvPlatform *platform, const LnvTrayDesc *desc,
                                   LnvPlatformTray **out_tray)
{
    static const char fn[] = "lnv_platform_tray_create";
    LnvTrayDesc d;
    LnvPlatformTray *tray;
    size_t icon_bytes = 0u;
    size_t tip_len = 0u;
    LnvResult r;
    LNV_VERIFY_ARG(out_tray != NULL);
    *out_tray = NULL;
    LNV_VERIFY_ARG(platform != NULL);
    r = lnv_platform_enter_pub_(platform, fn);
    if (r != LNV_OK) return r;
    if (platform->be->tray_create == NULL) {
        return lnv_platform_fail_(platform, LNV_ERR_UNSUPPORTED,
                                  "%s: not supported by the %s backend", fn, platform->be->name);
    }
    d = lnv_tray_desc_default();
    if (desc != NULL) {
        if (desc->size < (uint32_t)sizeof(uint32_t)) {
            return lnv_platform_fail_(platform, LNV_ERR_INVALID_ARGUMENT,
                                      "%s: desc->size %u is too small", fn, (unsigned)desc->size);
        }
        if (LNV_DESC_HAS(desc, LnvTrayDesc, icon)) d.icon = desc->icon;
        if (LNV_DESC_HAS(desc, LnvTrayDesc, tooltip_utf8)) d.tooltip_utf8 = desc->tooltip_utf8;
    }
    r = lnv_tray_validate_icon_(platform, fn, d.icon, &icon_bytes);
    if (r != LNV_OK) return r;
    if (d.tooltip_utf8 != NULL) {
        if (strlen(d.tooltip_utf8) > (size_t)LNV_TRAY_MAX_TOOLTIP_BYTES) {
            return lnv_platform_fail_(platform, LNV_ERR_LIMIT_EXCEEDED,
                                      "%s: tooltip exceeds %u bytes",
                                      fn, (unsigned)LNV_TRAY_MAX_TOOLTIP_BYTES);
        }
        if (!lnv_tray_valid_text_(d.tooltip_utf8, LNV_TRAY_MAX_TOOLTIP_BYTES, true, &tip_len)) {
            return lnv_platform_fail_(platform, LNV_ERR_INVALID_ARGUMENT,
                                      "%s: tooltip must be valid UTF-8 <= %u bytes without controls",
                                      fn, (unsigned)LNV_TRAY_MAX_TOOLTIP_BYTES);
        }
    }

    tray = (LnvPlatformTray *)lnv_alloc(platform->allocator, sizeof(LnvPlatformTray), LNV_ALIGNOF(LnvPlatformTray));
    if (tray == NULL) return lnv_platform_fail_(platform, LNV_ERR_OUT_OF_MEMORY, "%s: out of memory", fn);
    memset(tray, 0, sizeof(*tray));
    tray->platform = platform;
    if (d.icon != NULL) {
        tray->icon_rgba8 = (uint8_t *)lnv_alloc(platform->allocator, icon_bytes, 1u);
        if (tray->icon_rgba8 == NULL) {
            lnv_free(platform->allocator, tray, sizeof(LnvPlatformTray), LNV_ALIGNOF(LnvPlatformTray));
            return lnv_platform_fail_(platform, LNV_ERR_OUT_OF_MEMORY, "%s: out of memory", fn);
        }
        memcpy(tray->icon_rgba8, d.icon->rgba8, icon_bytes);
        tray->icon_w = d.icon->width;
        tray->icon_h = d.icon->height;
        tray->icon_bytes = icon_bytes;
    }
    if (d.tooltip_utf8 != NULL) {
        tray->tooltip_bytes = tip_len + 1u;
        tray->tooltip = (char *)lnv_alloc(platform->allocator, tray->tooltip_bytes, 1u);
        if (tray->tooltip == NULL) {
            if (tray->icon_rgba8 != NULL) lnv_free(platform->allocator, tray->icon_rgba8, tray->icon_bytes, 1u);
            lnv_free(platform->allocator, tray, sizeof(LnvPlatformTray), LNV_ALIGNOF(LnvPlatformTray));
            return lnv_platform_fail_(platform, LNV_ERR_OUT_OF_MEMORY, "%s: out of memory", fn);
        }
        memcpy(tray->tooltip, d.tooltip_utf8, tip_len + 1u);
    }
    do {
        tray->id = platform->next_tray_id++;
        if (platform->next_tray_id == 0u) platform->next_tray_id = 1u;
    } while (tray->id == 0u || lnv_platform_has_tray_id_(platform, tray->id));

    r = platform->be->tray_create(platform, tray, d.icon, tray->tooltip);
    if (r != LNV_OK) {
        if (tray->icon_rgba8 != NULL) lnv_free(platform->allocator, tray->icon_rgba8, tray->icon_bytes, 1u);
        if (tray->tooltip != NULL) lnv_free(platform->allocator, tray->tooltip, tray->tooltip_bytes, 1u);
        lnv_free(platform->allocator, tray, sizeof(LnvPlatformTray), LNV_ALIGNOF(LnvPlatformTray));
        return r;
    }
    tray->next = platform->trays;
    platform->trays = tray;
    *out_tray = tray;
    return LNV_OK;
}

void lnv_platform_tray_destroy(LnvPlatformTray *tray)
{
    LnvPlatform *p;
    if (tray == NULL) return;
    p = tray->platform;
    if (lnv_platform_enter_pub_(p, "lnv_platform_tray_destroy") != LNV_OK) return;
    if (p->host_cb_depth > 0u) {
        (void)lnv_platform_fail_(p, LNV_ERR_PRECONDITION,
                                 "lnv_platform_tray_destroy: called re-entrantly from host callback");
        return;
    }
    lnv_tray_free_now_(p, tray);
}

uint32_t lnv_platform_tray_id(const LnvPlatformTray *tray)
{
    if (tray == NULL) return 0u;
    if (lnv_platform_enter_pub_(tray->platform, "lnv_platform_tray_id") != LNV_OK) return 0u;
    return tray->id;
}

LnvResult lnv_platform_tray_set_icon(LnvPlatformTray *tray, const LnvPlatformIcon *icon)
{
    static const char fn[] = "lnv_platform_tray_set_icon";
    LnvPlatform *p;
    size_t icon_bytes = 0u;
    uint8_t *copy = NULL;
    LnvResult r;
    LNV_VERIFY_ARG(tray != NULL);
    p = tray->platform;
    r = lnv_platform_enter_pub_(p, fn);
    if (r != LNV_OK) return r;
    if (p->be->tray_set_icon == NULL) {
        return lnv_platform_fail_(p, LNV_ERR_UNSUPPORTED, "%s: not supported by the %s backend", fn, p->be->name);
    }
    r = lnv_tray_validate_icon_(p, fn, icon, &icon_bytes);
    if (r != LNV_OK) return r;
    if (icon != NULL) {
        copy = (uint8_t *)lnv_alloc(p->allocator, icon_bytes, 1u);
        if (copy == NULL) return lnv_platform_fail_(p, LNV_ERR_OUT_OF_MEMORY, "%s: out of memory", fn);
        memcpy(copy, icon->rgba8, icon_bytes);
    }
    r = p->be->tray_set_icon(p, tray, icon);
    if (r != LNV_OK) {
        if (copy != NULL) lnv_free(p->allocator, copy, icon_bytes, 1u);
        return r;
    }
    if (tray->icon_rgba8 != NULL) lnv_free(p->allocator, tray->icon_rgba8, tray->icon_bytes, 1u);
    tray->icon_rgba8 = copy;
    tray->icon_bytes = icon_bytes;
    tray->icon_w = icon != NULL ? icon->width : 0u;
    tray->icon_h = icon != NULL ? icon->height : 0u;
    return LNV_OK;
}

LnvResult lnv_platform_tray_set_tooltip(LnvPlatformTray *tray, const char *tooltip_utf8)
{
    static const char fn[] = "lnv_platform_tray_set_tooltip";
    LnvPlatform *p;
    size_t tip_len = 0u;
    char *copy = NULL;
    size_t alloc_sz = 0u;
    LnvResult r;
    LNV_VERIFY_ARG(tray != NULL);
    p = tray->platform;
    r = lnv_platform_enter_pub_(p, fn);
    if (r != LNV_OK) return r;
    if (p->be->tray_set_tooltip == NULL) {
        return lnv_platform_fail_(p, LNV_ERR_UNSUPPORTED, "%s: not supported by the %s backend", fn, p->be->name);
    }
    if (tooltip_utf8 != NULL) {
        if (strlen(tooltip_utf8) > (size_t)LNV_TRAY_MAX_TOOLTIP_BYTES) {
            return lnv_platform_fail_(p, LNV_ERR_LIMIT_EXCEEDED,
                                      "%s: tooltip exceeds %u bytes",
                                      fn, (unsigned)LNV_TRAY_MAX_TOOLTIP_BYTES);
        }
        if (!lnv_tray_valid_text_(tooltip_utf8, LNV_TRAY_MAX_TOOLTIP_BYTES, true, &tip_len)) {
            return lnv_platform_fail_(p, LNV_ERR_INVALID_ARGUMENT,
                                      "%s: tooltip must be valid UTF-8 <= %u bytes without controls",
                                      fn, (unsigned)LNV_TRAY_MAX_TOOLTIP_BYTES);
        }
        alloc_sz = tip_len + 1u;
        copy = (char *)lnv_alloc(p->allocator, alloc_sz, 1u);
        if (copy == NULL) return lnv_platform_fail_(p, LNV_ERR_OUT_OF_MEMORY, "%s: out of memory", fn);
        memcpy(copy, tooltip_utf8, alloc_sz);
    }
    r = p->be->tray_set_tooltip(p, tray, copy);
    if (r != LNV_OK) {
        if (copy != NULL) lnv_free(p->allocator, copy, alloc_sz, 1u);
        return r;
    }
    if (tray->tooltip != NULL) lnv_free(p->allocator, tray->tooltip, tray->tooltip_bytes, 1u);
    tray->tooltip = copy;
    tray->tooltip_bytes = alloc_sz;
    return LNV_OK;
}

LnvResult lnv_platform_tray_set_menu(LnvPlatformTray *tray,
                                     const LnvTrayMenuItem *items, uint32_t count)
{
    static const char fn[] = "lnv_platform_tray_set_menu";
    LnvPlatform *p;
    LnvTrayMenuMirror_ *new_mirror = NULL;
    LnvTrayMenuMirror_ *old_mirror;
    LnvResult r;
    LNV_VERIFY_ARG(tray != NULL);
    p = tray->platform;
    r = lnv_platform_enter_pub_(p, fn);
    if (r != LNV_OK) return r;
    if (p->be->tray_set_menu == NULL) {
        return lnv_platform_fail_(p, LNV_ERR_UNSUPPORTED, "%s: not supported by the %s backend", fn, p->be->name);
    }
    if (count > 0u && items == NULL) {
        return lnv_platform_fail_(p, LNV_ERR_INVALID_ARGUMENT, "%s: non-zero count with NULL items", fn);
    }
    r = lnv_tray_build_mirror_(p, tray->id, fn, items, count, &new_mirror);
    if (r != LNV_OK) return r;
    old_mirror = tray->menu;
    r = p->be->tray_set_menu(p, tray, new_mirror, old_mirror);
    if (r != LNV_OK) {
        lnv_tray_mirror_free_(p->allocator, new_mirror);
        return r;
    }
    tray->menu = new_mirror;
    lnv_tray_mirror_free_(p->allocator, old_mirror);
    return LNV_OK;
}
