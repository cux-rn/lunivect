/*
 * Lunivect Platform - what dragging out and dragging in on Windows share (RFC-0040 §6).
 * SPDX-License-Identifier: MIT
 */
#if defined(_WIN32)

#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#  define NOMINMAX
#endif
#include <windows.h>
#include <ole2.h>

#include "win32_ole.h"

#include <string.h>

const IID lnv_w32_iid_unknown_ = {
    0x00000000u, 0x0000u, 0x0000u, {0xC0u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x46u}
};
const CLSID lnv_w32_clsid_drag_drop_helper_ = {
    0x4657278Au, 0x411Bu, 0x11D2u, {0x83u, 0x9Au, 0x00u, 0xC0u, 0x4Fu, 0xD9u, 0x18u, 0xD0u}
};

bool lnv_w32_iid_is_(REFIID a, const IID *b)
{
#if defined(__cplusplus)
    return memcmp(&a, b, sizeof(IID)) == 0;
#else
    return a != NULL && memcmp(a, b, sizeof(IID)) == 0;
#endif
}

UINT lnv_w32_own_drag_(void)
{
    return RegisterClipboardFormatW(L"Lunivect.DragSession.v1");   /* the same number each time */
}

DWORD lnv_w32_effects_of_(LnvDragAction actions)
{
    DWORD e = DROPEFFECT_NONE;
    if ((actions & LNV_DRAG_ACTION_COPY) != 0u) e |= DROPEFFECT_COPY;
    if ((actions & LNV_DRAG_ACTION_MOVE) != 0u) e |= DROPEFFECT_MOVE;
    if ((actions & LNV_DRAG_ACTION_LINK) != 0u) e |= DROPEFFECT_LINK;
    return e;
}

LnvDragAction lnv_w32_actions_of_(DWORD effects)
{
    LnvDragAction a = LNV_DRAG_ACTION_NONE;
    if ((effects & DROPEFFECT_COPY) != 0u) a |= LNV_DRAG_ACTION_COPY;
    if ((effects & DROPEFFECT_MOVE) != 0u) a |= LNV_DRAG_ACTION_MOVE;
    if ((effects & DROPEFFECT_LINK) != 0u) a |= LNV_DRAG_ACTION_LINK;
    return a;
}

#endif /* _WIN32 */
