/*
 * Lunivect App - non-Windows stub for the optional Win32 UIA bridge API (T4-A11Y-01, RFC-0017 §5).
 * SPDX-License-Identifier: MIT
 */
#include "lunivect/app.h"

LnvResult lnv_a11y_win32_create(LnvUi *ui, void *hwnd, LnvA11yWin32Bridge **out_bridge)
{
    if (out_bridge != NULL) *out_bridge = NULL;
    LNV_UNUSED(ui);
    LNV_UNUSED(hwnd);
    return LNV_ERR_UNSUPPORTED;
}

intptr_t lnv_a11y_win32_handle_get_object(LnvA11yWin32Bridge *bridge, uintptr_t wparam, intptr_t lparam)
{
    LNV_UNUSED(bridge);
    LNV_UNUSED(wparam);
    LNV_UNUSED(lparam);
    return 0;
}

void lnv_a11y_win32_destroy(LnvA11yWin32Bridge *bridge)
{
    LNV_UNUSED(bridge);
}
