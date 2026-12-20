/*
 * Lunivect Platform - native Win32 system preferences query & change watcher (RFC-0026 §6.1).
 * SPDX-License-Identifier: MIT
 *
 * Uses SPI_GETHIGHCONTRAST, SPI_GETCLIENTAREAANIMATION, HKCU\Software\Microsoft\Windows\DWM\
 * AccentColor (fallback DwmGetColorizationColor), and a hidden top-level WS_POPUP listener window
 * to catch broadcast WM_SETTINGCHANGE and WM_DWMCOLORIZATIONCOLORCHANGED even with zero app windows.
 */
#include "platform_internal.h"

#if defined(_WIN32)

#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#  define NOMINMAX
#endif
#include <windows.h>
#include <dwmapi.h>

#include <string.h>

#ifndef WM_DWMCOLORIZATIONCOLORCHANGED
#  define WM_DWMCOLORIZATIONCOLORCHANGED 0x0320u
#endif

typedef struct LnvWin32SysPrefs_ {
    HWND hwnd;
    LnvAtomicU32 dirty;
} LnvWin32SysPrefs_;

static const WCHAR LNV_WIN32_SYSPREFS_CLASS_[] = L"LunivectSysPrefsListener";

static LRESULT CALLBACK lnv_win32_sysprefs_wndproc_(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam)
{
    LnvWin32SysPrefs_ *st = (LnvWin32SysPrefs_ *)(uintptr_t)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    if (st != NULL && (msg == WM_SETTINGCHANGE || msg == WM_DWMCOLORIZATIONCOLORCHANGED)) {
        lnv_atomic_store_u32(&st->dirty, 1u, LNV_ORDER_RELEASE);
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

static void lnv_win32_sysprefs_ensure_class_(void)
{
    WNDCLASSEXW wc;
    HINSTANCE hinst = GetModuleHandleW(NULL);
    memset(&wc, 0, sizeof(wc));
    if (GetClassInfoExW(hinst, LNV_WIN32_SYSPREFS_CLASS_, &wc)) return;
    wc.cbSize = (UINT)sizeof(wc);
    wc.lpfnWndProc = lnv_win32_sysprefs_wndproc_;
    wc.hInstance = hinst;
    wc.lpszClassName = LNV_WIN32_SYSPREFS_CLASS_;
    (void)RegisterClassExW(&wc);
}

void *lnv_win32_system_prefs_init_(LnvPlatform *p, bool headless)
{
    LnvWin32SysPrefs_ *st;
    if (p == NULL || headless) return NULL;
    st = (LnvWin32SysPrefs_ *)lnv_alloc(p->allocator, sizeof(LnvWin32SysPrefs_), LNV_ALIGNOF(LnvWin32SysPrefs_));
    if (st == NULL) return NULL;
    memset(st, 0, sizeof(*st));
    lnv_win32_sysprefs_ensure_class_();
    /* Top-level hidden WS_POPUP (NOT HWND_MESSAGE) so broadcast WM_SETTINGCHANGE arrives even at 0 windows. */
    st->hwnd = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, LNV_WIN32_SYSPREFS_CLASS_, L"",
                               WS_POPUP, 0, 0, 0, 0, NULL, NULL, GetModuleHandleW(NULL), NULL);
    if (st->hwnd != NULL) {
        (void)SetWindowLongPtrW(st->hwnd, GWLP_USERDATA, (LONG_PTR)(uintptr_t)st);
    }
    return st;
}

void lnv_win32_system_prefs_destroy_(LnvPlatform *p, void *state)
{
    LnvWin32SysPrefs_ *st = (LnvWin32SysPrefs_ *)state;
    if (st == NULL) return;
    if (st->hwnd != NULL) {
        (void)SetWindowLongPtrW(st->hwnd, GWLP_USERDATA, 0);
        (void)DestroyWindow(st->hwnd);
        st->hwnd = NULL;
    }
    lnv_free(p->allocator, st, sizeof(LnvWin32SysPrefs_), LNV_ALIGNOF(LnvWin32SysPrefs_));
}

bool lnv_win32_system_prefs_take_dirty_(void *state)
{
    LnvWin32SysPrefs_ *st = (LnvWin32SysPrefs_ *)state;
    if (st == NULL) return false;
    return lnv_atomic_exchange_u32(&st->dirty, 0u, LNV_ORDER_ACQ_REL) != 0u;
}

LnvResult lnv_win32_system_prefs_query_(LnvSystemPrefs *out)
{
    HIGHCONTRASTW hc;
    BOOL anim_enabled = TRUE;
    DWORD abgr = 0u;
    DWORD cb = (DWORD)sizeof(abgr);
    DWORD argb = 0u;
    BOOL opaque = FALSE;

    if (out == NULL) return LNV_ERR_INVALID_ARGUMENT;

    memset(&hc, 0, sizeof(hc));
    hc.cbSize = (UINT)sizeof(hc);
    if (SystemParametersInfoW(SPI_GETHIGHCONTRAST, (UINT)sizeof(hc), &hc, 0)) {
        out->high_contrast = (hc.dwFlags & HCF_HIGHCONTRASTON) != 0u;
        out->known_mask |= LNV_SYS_PREF_HIGH_CONTRAST_KNOWN;
    }

    if (SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0u, &anim_enabled, 0)) {
        out->reduced_motion = (anim_enabled == FALSE);
        out->known_mask |= LNV_SYS_PREF_REDUCED_MOTION_KNOWN;
    }

    if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\DWM", L"AccentColor",
                     RRF_RT_REG_DWORD, NULL, &abgr, &cb) == ERROR_SUCCESS &&
        cb == (DWORD)sizeof(abgr)) {
        lnv_system_prefs_color_from_abgr_((uint32_t)abgr, &out->accent_color);
        out->known_mask |= LNV_SYS_PREF_ACCENT_COLOR_KNOWN;
    } else if (SUCCEEDED(DwmGetColorizationColor(&argb, &opaque))) {
        lnv_system_prefs_color_from_argb_((uint32_t)argb, &out->accent_color);
        out->known_mask |= LNV_SYS_PREF_ACCENT_COLOR_KNOWN;
    }
    return LNV_OK;
}

#endif /* _WIN32 */
