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
#include <SDL3/SDL.h>

#include <string.h>

#ifndef WM_DWMCOLORIZATIONCOLORCHANGED
#  define WM_DWMCOLORIZATIONCOLORCHANGED 0x0320u
#endif

typedef struct LnvWin32SysPrefs_ {
    HINSTANCE hinst;
    ATOM cls_atom;
    HWND hwnd;
    uint32_t wake_type;
    LnvAtomicU32 alive;
    LnvAtomicU32 dirty;
    LnvAtomicU32 locale_changed;
} LnvWin32SysPrefs_;

static const WCHAR LNV_WIN32_SYSPREFS_CLASS_[] = L"LunivectSysPrefsListener";
static SRWLOCK g_lnv_win32_sysprefs_cls_lock_ = SRWLOCK_INIT;
static uint32_t g_lnv_win32_sysprefs_cls_refs_ = 0u;
static HINSTANCE g_lnv_win32_sysprefs_cls_hinst_ = NULL;

static LRESULT CALLBACK lnv_win32_sysprefs_wndproc_(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam)
{
    LnvWin32SysPrefs_ *st = (LnvWin32SysPrefs_ *)(uintptr_t)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    if (st != NULL && (msg == WM_SETTINGCHANGE || msg == WM_DWMCOLORIZATIONCOLORCHANGED)) {
        lnv_atomic_store_u32(&st->dirty, 1u, LNV_ORDER_RELEASE);
        /* The regional settings: Windows says so several times for one change. */
        if (msg == WM_SETTINGCHANGE && lParam != 0 && lstrcmpiW((LPCWSTR)(uintptr_t)lParam, L"intl") == 0) {
            lnv_atomic_store_u32(&st->locale_changed, 1u, LNV_ORDER_RELEASE);
        }
        if (lnv_atomic_load_u32(&st->alive, LNV_ORDER_ACQUIRE) != 0u && st->wake_type != 0u) {
            SDL_Event e;
            SDL_zero(e);
            e.type = st->wake_type;
            (void)SDL_PushEvent(&e);
        }
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

static HINSTANCE lnv_win32_sysprefs_module_(void)
{
    HMODULE hmod = NULL;
    if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                               GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           (LPCWSTR)(uintptr_t)&lnv_win32_sysprefs_wndproc_,
                           &hmod)) {
        return (HINSTANCE)hmod;
    }
    return GetModuleHandleW(NULL);
}

void *lnv_win32_system_prefs_init_(LnvPlatform *p, bool headless, uint32_t wake_type)
{
    LnvWin32SysPrefs_ *st;
    WNDCLASSEXW wc;
    if (p == NULL || headless) return NULL;
    st = (LnvWin32SysPrefs_ *)lnv_alloc(p->allocator, sizeof(LnvWin32SysPrefs_), LNV_ALIGNOF(LnvWin32SysPrefs_));
    if (st == NULL) return NULL;
    memset(st, 0, sizeof(*st));
    st->wake_type = wake_type;
    lnv_atomic_store_u32(&st->alive, 1u, LNV_ORDER_RELEASE);
    st->hinst = lnv_win32_sysprefs_module_();
    AcquireSRWLockExclusive(&g_lnv_win32_sysprefs_cls_lock_);
    if (g_lnv_win32_sysprefs_cls_refs_ == 0u) {
        memset(&wc, 0, sizeof(wc));
        wc.cbSize = (UINT)sizeof(wc);
        wc.lpfnWndProc = lnv_win32_sysprefs_wndproc_;
        wc.hInstance = st->hinst;
        wc.lpszClassName = LNV_WIN32_SYSPREFS_CLASS_;
        st->cls_atom = RegisterClassExW(&wc);
        if (st->cls_atom != 0u) {
            g_lnv_win32_sysprefs_cls_hinst_ = st->hinst;
            g_lnv_win32_sysprefs_cls_refs_ = 1u;
        }
    } else if (g_lnv_win32_sysprefs_cls_hinst_ == st->hinst) {
        g_lnv_win32_sysprefs_cls_refs_++;
        st->cls_atom = 1u; /* Marks that this instance holds a ref to the registered class. */
    }
    ReleaseSRWLockExclusive(&g_lnv_win32_sysprefs_cls_lock_);
    /* Top-level hidden WS_POPUP (NOT HWND_MESSAGE) so broadcast WM_SETTINGCHANGE arrives even at 0 windows. */
    st->hwnd = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, LNV_WIN32_SYSPREFS_CLASS_, L"",
                               WS_POPUP, 0, 0, 0, 0, NULL, NULL, st->hinst, NULL);
    if (st->hwnd != NULL) {
        (void)SetWindowLongPtrW(st->hwnd, GWLP_USERDATA, (LONG_PTR)(uintptr_t)st);
    } else if (st->cls_atom != 0u) {
        AcquireSRWLockExclusive(&g_lnv_win32_sysprefs_cls_lock_);
        if (g_lnv_win32_sysprefs_cls_refs_ > 0u) {
            g_lnv_win32_sysprefs_cls_refs_--;
            if (g_lnv_win32_sysprefs_cls_refs_ == 0u) {
                (void)UnregisterClassW(LNV_WIN32_SYSPREFS_CLASS_, g_lnv_win32_sysprefs_cls_hinst_);
                g_lnv_win32_sysprefs_cls_hinst_ = NULL;
            }
        }
        ReleaseSRWLockExclusive(&g_lnv_win32_sysprefs_cls_lock_);
        st->cls_atom = 0u;
    }
    return st;
}

void lnv_win32_system_prefs_destroy_(LnvPlatform *p, void *state)
{
    LnvWin32SysPrefs_ *st = (LnvWin32SysPrefs_ *)state;
    if (st == NULL) return;
    lnv_atomic_store_u32(&st->alive, 0u, LNV_ORDER_RELEASE);
    if (st->hwnd != NULL) {
        (void)SetWindowLongPtrW(st->hwnd, GWLP_USERDATA, 0);
        (void)DestroyWindow(st->hwnd);
        st->hwnd = NULL;
    }
    if (st->cls_atom != 0u) {
        AcquireSRWLockExclusive(&g_lnv_win32_sysprefs_cls_lock_);
        if (g_lnv_win32_sysprefs_cls_refs_ > 0u) {
            g_lnv_win32_sysprefs_cls_refs_--;
            if (g_lnv_win32_sysprefs_cls_refs_ == 0u) {
                (void)UnregisterClassW(LNV_WIN32_SYSPREFS_CLASS_, g_lnv_win32_sysprefs_cls_hinst_);
                g_lnv_win32_sysprefs_cls_hinst_ = NULL;
            }
        }
        ReleaseSRWLockExclusive(&g_lnv_win32_sysprefs_cls_lock_);
        st->cls_atom = 0u;
    }
    lnv_free(p->allocator, st, sizeof(LnvWin32SysPrefs_), LNV_ALIGNOF(LnvWin32SysPrefs_));
}

bool lnv_win32_system_prefs_take_dirty_(void *state)
{
    LnvWin32SysPrefs_ *st = (LnvWin32SysPrefs_ *)state;
    if (st == NULL) return false;
    return lnv_atomic_exchange_u32(&st->dirty, 0u, LNV_ORDER_ACQ_REL) != 0u;
}

bool lnv_win32_system_prefs_take_locale_changed_(void *state)
{
    LnvWin32SysPrefs_ *st = (LnvWin32SysPrefs_ *)state;
    if (st == NULL) return false;
    return lnv_atomic_exchange_u32(&st->locale_changed, 0u, LNV_ORDER_ACQ_REL) != 0u;
}

LnvResult lnv_win32_system_prefs_query_(LnvSystemPrefs *out)
{
    HIGHCONTRASTW hc;
    BOOL anim_enabled = TRUE;
    DWORD transparency = 1u;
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

    /* Settings > Accessibility > Visual effects > Transparency effects. Windows sends WM_SETTINGCHANGE. */
    if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                     L"EnableTransparency", RRF_RT_REG_DWORD, NULL, &transparency, &cb) == ERROR_SUCCESS) {
        out->reduced_transparency = (transparency == 0u);
        out->known_mask |= LNV_SYS_PREF_REDUCED_TRANSPARENCY_KNOWN;
    }

    cb = (DWORD)sizeof(abgr);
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
