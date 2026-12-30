/*
 * Lunivect Platform - the materials that Windows puts under a window (RFC-0054 section 4).
 * SPDX-License-Identifier: MIT
 */
#include "window_material_win32.h"

#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#  define NOMINMAX
#endif
#include <windows.h>
#include <dwmapi.h>
#include <string.h>

/* By number: an older SDK has no names for them. */
#define LNV_WMAT_DARK_     20u    /* DWMWA_USE_IMMERSIVE_DARK_MODE */
#define LNV_WMAT_CORNERS_  33u    /* DWMWA_WINDOW_CORNER_PREFERENCE */
#define LNV_WMAT_BACKDROP_ 38u    /* DWMWA_SYSTEMBACKDROP_TYPE */

/* ==== The system ============================================================================== */

static uint32_t lnv_wmat_build_(void)
{
    typedef LONG(WINAPI *RtlGetVersionFn)(OSVERSIONINFOW *info);   /* GetVersionEx tells what the manifest allows, not what it is */
    HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    RtlGetVersionFn get_version;
    FARPROC proc = ntdll != NULL ? GetProcAddress(ntdll, "RtlGetVersion") : NULL;
    OSVERSIONINFOW info;
    if (proc == NULL) return 0u;
    memcpy(&get_version, &proc, sizeof(get_version));
    memset(&info, 0, sizeof(info));
    info.dwOSVersionInfoSize = sizeof(info);
    if (get_version(&info) != 0 || info.dwMajorVersion < 10u) return 0u;
    return (uint32_t)info.dwBuildNumber;
}

static int32_t lnv_wmat_set_attribute_(void *hwnd, uint32_t attribute, uint32_t value)
{
    return (int32_t)DwmSetWindowAttribute((HWND)hwnd, (DWORD)attribute, &value, (DWORD)sizeof(value));
}

static int32_t lnv_wmat_extend_frame_(void *hwnd, int32_t left, int32_t right, int32_t top, int32_t bottom)
{
    MARGINS m;
    m.cxLeftWidth = left;
    m.cxRightWidth = right;
    m.cyTopHeight = top;
    m.cyBottomHeight = bottom;
    return (int32_t)DwmExtendFrameIntoClientArea((HWND)hwnd, &m);
}

static const LnvWin32MaterialSystem_ lnv_wmat_real_ = { lnv_wmat_build_, lnv_wmat_set_attribute_, lnv_wmat_extend_frame_ };
static const LnvWin32MaterialSystem_ *lnv_wmat_system_ = &lnv_wmat_real_;

void lnv_win32_material_use_for_test_(const LnvWin32MaterialSystem_ *system)
{
    lnv_wmat_system_ = system != NULL ? system : &lnv_wmat_real_;
}

/* ==== The materials =========================================================================== */

uint32_t lnv_win32_materials_(void)
{
    if (lnv_wmat_system_->build() < LNV_WIN32_MATERIAL_BUILD_) return 0u;
    return (1u << LNV_WINDOW_MATERIAL_MAIN) | (1u << LNV_WINDOW_MATERIAL_TABBED) | (1u << LNV_WINDOW_MATERIAL_TRANSIENT);
}

/* DWM_SYSTEMBACKDROP_TYPE. */
static uint32_t lnv_wmat_backdrop_(LnvWindowMaterial material)
{
    switch (material) {
    case LNV_WINDOW_MATERIAL_MAIN: return 2u;         /* DWMSBT_MAINWINDOW */
    case LNV_WINDOW_MATERIAL_TABBED: return 4u;       /* DWMSBT_TABBEDWINDOW */
    case LNV_WINDOW_MATERIAL_TRANSIENT: return 3u;    /* DWMSBT_TRANSIENTWINDOW */
    default: return 1u;                               /* DWMSBT_NONE */
    }
}

void lnv_win32_material_shade_(void *hwnd, bool dark)
{
    (void)lnv_wmat_system_->set_attribute(hwnd, LNV_WMAT_DARK_, dark ? 1u : 0u);
}

int32_t lnv_win32_material_set_(void *hwnd, LnvWin32MaterialFrame_ frame, LnvWindowMaterial from, LnvWindowMaterial to, bool dark)
{
    const LnvWin32MaterialSystem_ *sys = lnv_wmat_system_;
    int32_t hr = 0;
    if (from != to) {
        hr = sys->set_attribute(hwnd, LNV_WMAT_BACKDROP_, lnv_wmat_backdrop_(to));
        if (hr < 0) return hr;
        if ((from == LNV_WINDOW_MATERIAL_NONE) != (to == LNV_WINDOW_MATERIAL_NONE)) {
            bool on = to != LNV_WINDOW_MATERIAL_NONE;
            if (frame == LNV_WIN32_MATERIAL_FRAME_SYSTEM_) {
                hr = on ? sys->extend_frame(hwnd, -1, -1, -1, -1) : sys->extend_frame(hwnd, 0, 0, 0, 0);
            } else {
                /* The least that keeps the shadow. Further up the system would draw its own buttons under those of the application. */
                hr = sys->extend_frame(hwnd, 0, 0, 0, on || frame == LNV_WIN32_MATERIAL_FRAME_OWN_ ? 1 : 0);
            }
            if (hr < 0) {
                (void)sys->set_attribute(hwnd, LNV_WMAT_BACKDROP_, lnv_wmat_backdrop_(from));
                return hr;
            }
            /* The system rounds only what has its frame. 2: DWMWCP_ROUND, 0: DWMWCP_DEFAULT. Square corners are not an error. */
            if (frame == LNV_WIN32_MATERIAL_FRAME_BARE_) (void)sys->set_attribute(hwnd, LNV_WMAT_CORNERS_, on ? 2u : 0u);
        }
    }
    lnv_win32_material_shade_(hwnd, dark);
    return 0;
}
