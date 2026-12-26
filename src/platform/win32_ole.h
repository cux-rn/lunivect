/*
 * Lunivect Platform - what dragging out and dragging in on Windows share (RFC-0040 §6).
 * SPDX-License-Identifier: MIT
 *
 * Include <windows.h> and <ole2.h> before this.
 */
#ifndef LUNIVECT_PLATFORM_WIN32_OLE_H
#define LUNIVECT_PLATFORM_WIN32_OLE_H

#include "lunivect/core/transfer.h"

LNV_EXTERN_C_BEGIN

extern const IID lnv_w32_iid_unknown_;      /* written out: no __uuidof, no uuid.lib */
bool lnv_w32_iid_is_(REFIID a, const IID *b);
extern const CLSID lnv_w32_clsid_drag_drop_helper_;   /* draws the picture of a drag: IDragSourceHelper, IDropTargetHelper */

/* The objects of lnv_platform_start_drag say that they have this format if there is a session. Nobody else has to know. */
UINT lnv_w32_own_drag_(void);

DWORD lnv_w32_effects_of_(LnvDragAction actions);
LnvDragAction lnv_w32_actions_of_(DWORD effects);   /* all of them */

LNV_EXTERN_C_END

#endif /* LUNIVECT_PLATFORM_WIN32_OLE_H */
