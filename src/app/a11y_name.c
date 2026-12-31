/*
 * Lunivect App - what a control without a name is called: by the texts and pictures in it (RFC-0059 §2.1). For every bridge to a screen
 * reader, on Windows too. SPDX-License-Identifier: MIT
 */
#include "a11y_name.h"

#include <string.h>

LNV_EXTERN_C_BEGIN
bool lnv_uisem_has_parts_for_app_(const LnvUi *ui, LnvNode node);
LNV_EXTERN_C_END

#define AN_DEPTH_ 64u
#define AN_ROOM_ 32u

bool lnv_a11y_is_control_(LnvSemanticRole role)
{
    switch (role) {
    case LNV_ROLE_BUTTON: case LNV_ROLE_CHECKBOX: case LNV_ROLE_RADIO: case LNV_ROLE_SWITCH: case LNV_ROLE_SLIDER:
    case LNV_ROLE_PROGRESS: case LNV_ROLE_TEXT_FIELD: case LNV_ROLE_TEXT_AREA: case LNV_ROLE_LINK: case LNV_ROLE_LIST_ITEM:
    case LNV_ROLE_MENU_ITEM: case LNV_ROLE_TAB: case LNV_ROLE_COMBO_BOX: case LNV_ROLE_TREE_ITEM: case LNV_ROLE_TABLE_ROW:
    case LNV_ROLE_TABLE_CELL: case LNV_ROLE_TABLE_HEADER: case LNV_ROLE_SPIN_BUTTON: return true;
    default: return false;
    }
}

bool lnv_a11y_is_said_(LnvSemanticRole role)
{
    return role == LNV_ROLE_TEXT || role == LNV_ROLE_IMAGE || role == LNV_ROLE_CANVAS || role == LNV_ROLE_GRAPH;
}

bool lnv_a11y_is_nameless_(const LnvUi *ui, LnvSemanticId id, const LnvSemanticInfo *info)
{
    const LnvSemantics *b = &info->base;
    if ((b->states & LNV_SEM_STATE_FOCUSABLE) == 0u || (b->name != NULL && b->name[0] != '\0') || b->labelled_by.id != 0u) return false;
    return id.sub_id != 0u || !lnv_uisem_has_parts_for_app_(ui, id.node);
}

bool lnv_a11y_is_silent_(const LnvUi *ui, LnvSemanticId id, const LnvSemanticInfo *info)
{
    const LnvSemantics *b = &info->base;
    if (!lnv_a11y_is_said_(b->role) || (b->states & LNV_SEM_STATE_FOCUSABLE) != 0u || (b->actions & LNV_SEM_ACTION_CLICK) != 0u) return false;
    if ((b->name != NULL && b->name[0] != '\0') || (b->description != NULL && b->description[0] != '\0') || b->labelled_by.id != 0u) return false;
    return id.sub_id != 0u || !lnv_uisem_has_parts_for_app_(ui, id.node);
}

LnvSemanticRole lnv_a11y_role_(const LnvUi *ui, LnvSemanticId id, const LnvSemanticInfo *info)
{
    const LnvSemantics *b = &info->base;
    if (b->role != LNV_ROLE_GENERIC && b->role != LNV_ROLE_GROUP) return b->role;
    return (b->actions & LNV_SEM_ACTION_CLICK) != 0u || lnv_a11y_is_nameless_(ui, id, info) ? LNV_ROLE_BUTTON : b->role;
}

/* As much of `text` as there is room for, and never half of a character. */
static LnvResult an_add_(LnvStrBuf *out, size_t start, const char *text)
{
    const size_t has = out->len - start, gap = has != 0u ? 2u : 0u;
    size_t n = strlen(text);
    LnvResult r = LNV_OK;
    if (has + gap >= LNV_A11Y_NAME_MAX_) return LNV_OK;
    if (n > LNV_A11Y_NAME_MAX_ - has - gap) {
        n = LNV_A11Y_NAME_MAX_ - has - gap;
        while (n != 0u && ((uint8_t)text[n] & 0xC0u) == 0x80u) --n;
    }
    if (n == 0u) return LNV_OK;
    if (gap != 0u) r = lnv_strbuf_append_cstr(out, ", ");
    return r == LNV_OK ? lnv_strbuf_append(out, lnv_str_make(text, n)) : r;
}

static LnvResult an_inside_(const LnvUi *ui, LnvSemanticId id, LnvStrBuf *out, size_t start, uint32_t depth)
{
    LnvSemanticId room[AN_ROOM_], *at = room;
    uint32_t n = lnv_ui_semantic_children_ex(ui, id, room, AN_ROOM_), cap = AN_ROOM_, i;
    LnvResult r = LNV_OK;
    if (n > AN_ROOM_) {
        cap = n;
        at = (LnvSemanticId *)lnv_alloc_array(out->allocator, cap, sizeof(*at), LNV_ALIGNOF(LnvSemanticId));
        if (at == NULL) return LNV_ERR_OUT_OF_MEMORY;
        n = lnv_ui_semantic_children_ex(ui, id, at, cap);
        if (n > cap) n = cap;
    }
    for (i = 0u; i < n && r == LNV_OK && out->len - start < LNV_A11Y_NAME_MAX_; ++i) {
        LnvSemanticInfo info = lnv_semantic_info_init();
        if (lnv_ui_semantic_info(ui, at[i], &info) != LNV_OK) continue;
        if (lnv_a11y_is_control_(info.base.role) || info.base.role == LNV_ROLE_TOOLTIP || info.base.role == LNV_ROLE_SEPARATOR) continue;
        if (lnv_a11y_is_said_(info.base.role) && info.base.name != NULL && info.base.name[0] != '\0') r = an_add_(out, start, info.base.name);
        else if (depth < AN_DEPTH_) r = an_inside_(ui, at[i], out, start, depth + 1u);
    }
    if (at != room) lnv_free(out->allocator, at, (size_t)cap * sizeof(*at), LNV_ALIGNOF(LnvSemanticId));
    return r;
}

LnvResult lnv_a11y_name_inside_(const LnvUi *ui, LnvSemanticId id, LnvStrBuf *out) { return an_inside_(ui, id, out, out->len, 0u); }
