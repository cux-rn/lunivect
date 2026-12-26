/*
 * Test programs on Windows cannot reach the real DoDragDrop.
 * SPDX-License-Identifier: MIT
 *
 * There is only one drag at a time in a whole logon session, and a window station of its own does not change that: a test that
 * called the real function, by a mistake in it or in what it tests, would wait for a mouse button and keep every other program of
 * the user from dragging anything. Whoever links this file gets the answer that Windows gives while another program drags.
 */
#if !defined(_WIN32)
typedef int lnv_no_drag_empty_;
#else

#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

unsigned lnv_test_real_drags = 0u;       /* how often somebody has wanted it */

static HRESULT WINAPI no_drag_do_(void *data, void *source, DWORD allowed, DWORD *effect)
{
    (void)data;
    (void)source;
    (void)allowed;
    if (effect != NULL) *effect = 0u;
    ++lnv_test_real_drags;
    return E_FAIL;
}

/* The name under which a compiler calls a function of ole32.dll. An object file comes before the import library, so that is not
 * asked for it any more, and the program does not import the function at all. */
extern void *const __imp_DoDragDrop;
void *const __imp_DoDragDrop = (void *)(ULONG_PTR)no_drag_do_;

#endif /* _WIN32 */
