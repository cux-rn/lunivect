/*
 * Lunivect Platform - what a display of Windows can show (RFC-0055 section 10.1).
 * SPDX-License-Identifier: MIT
 *
 * DXGI alone cannot tell: IDXGIOutput6 says nothing about displays with more colours than sRGB that are not HDR (Microsoft, "Use
 * DirectX with Advanced Color on high/standard dynamic range displays"). DisplayConfig can, so DXGI is asked only how bright the
 * display gets.
 */
#include "window_color_win32.h"

#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#  define NOMINMAX
#endif
#include <windows.h>
#include <dxgi1_6.h>
#include <string.h>

/* By number and in structures of our own: older SDKs do not have them. */
#define LNV_WCOL_SOURCE_NAME_ 1u    /* DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME */
#define LNV_WCOL_ADVANCED_    9u    /* DISPLAYCONFIG_DEVICE_INFO_GET_ADVANCED_COLOR_INFO */
#define LNV_WCOL_SDR_WHITE_   11u   /* DISPLAYCONFIG_DEVICE_INFO_GET_SDR_WHITE_LEVEL */
#define LNV_WCOL_ADVANCED_2_  15u   /* DISPLAYCONFIG_DEVICE_INFO_GET_ADVANCED_COLOR_INFO_2 */

typedef struct LnvWcolHead_ {   /* DISPLAYCONFIG_DEVICE_INFO_HEADER */
    uint32_t type, size;
    LUID adapter;
    uint32_t id;
} LnvWcolHead_;

typedef struct LnvWcolAdvanced_ {   /* of both kinds; type 9 ends before `mode` */
    LnvWcolHead_ head;
    uint32_t bits, encoding, bits_per_channel, mode;
} LnvWcolAdvanced_;

typedef struct LnvWcolWhite_ {
    LnvWcolHead_ head;
    uint32_t level;
} LnvWcolWhite_;

typedef struct LnvWcolSource_ {
    LnvWcolHead_ head;
    uint16_t name[32];
} LnvWcolSource_;

/* ==== The system ============================================================================== */

static bool lnv_wcol_ask_(const LnvWin32ColorPath_ *path, uint32_t id, uint32_t type, void *packet, size_t size)
{
    LnvWcolHead_ *h = (LnvWcolHead_ *)packet;
    memset(packet, 0, size);
    h->type = type;
    h->size = (uint32_t)size;
    h->adapter.LowPart = (DWORD)(path->adapter & 0xffffffffu);
    h->adapter.HighPart = (LONG)(path->adapter >> 32);
    h->id = id;
    return DisplayConfigGetDeviceInfo((DISPLAYCONFIG_DEVICE_INFO_HEADER *)packet) == ERROR_SUCCESS;
}

static bool lnv_wcol_monitor_(void *hwnd, uint16_t name[32])
{
    HMONITOR mon = MonitorFromWindow((HWND)hwnd, MONITOR_DEFAULTTONEAREST);
    MONITORINFOEXW mi;
    if (mon == NULL) return false;
    memset(&mi, 0, sizeof(mi));
    mi.cbSize = (DWORD)sizeof(mi);
    if (!GetMonitorInfoW(mon, (LPMONITORINFO)&mi)) return false;
    memcpy(name, mi.szDevice, 32u * sizeof(uint16_t));
    return true;
}

static uint32_t lnv_wcol_paths_(LnvWin32ColorPath_ *out, uint32_t capacity)
{
    DISPLAYCONFIG_PATH_INFO paths[LNV_WIN32_COLOR_MAX_PATHS_];
    DISPLAYCONFIG_MODE_INFO modes[LNV_WIN32_COLOR_MAX_PATHS_ * 2u];
    UINT32 np = LNV_WIN32_COLOR_MAX_PATHS_, nm = LNV_WIN32_COLOR_MAX_PATHS_ * 2u, i;
    if (QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &np, paths, &nm, modes, NULL) != ERROR_SUCCESS) return 0u;
    if (np > capacity) np = capacity;
    for (i = 0; i < np; ++i) {
        const LUID luid = paths[i].targetInfo.adapterId;
        out[i].adapter = ((uint64_t)(uint32_t)luid.HighPart << 32) | luid.LowPart;
        out[i].source = paths[i].sourceInfo.id;
        out[i].target = paths[i].targetInfo.id;
    }
    return np;
}

static bool lnv_wcol_source_name_(const LnvWin32ColorPath_ *path, uint16_t name[32])
{
    LnvWcolSource_ s;
    if (!lnv_wcol_ask_(path, path->source, LNV_WCOL_SOURCE_NAME_, &s, sizeof(s))) return false;
    memcpy(name, s.name, sizeof(s.name));
    return true;
}

static bool lnv_wcol_color_mode_(const LnvWin32ColorPath_ *path, uint32_t *out_mode)
{
    LnvWcolAdvanced_ a;
    if (!lnv_wcol_ask_(path, path->target, LNV_WCOL_ADVANCED_2_, &a, sizeof(a))) return false;
    *out_mode = a.mode;
    return true;
}

static bool lnv_wcol_advanced_color_(const LnvWin32ColorPath_ *path, uint32_t *out_bits)
{
    LnvWcolAdvanced_ a;
    if (!lnv_wcol_ask_(path, path->target, LNV_WCOL_ADVANCED_, &a, offsetof(LnvWcolAdvanced_, mode))) return false;
    *out_bits = a.bits;
    return true;
}

static bool lnv_wcol_sdr_white_(const LnvWin32ColorPath_ *path, uint32_t *out_level)
{
    LnvWcolWhite_ w;
    if (!lnv_wcol_ask_(path, path->target, LNV_WCOL_SDR_WHITE_, &w, sizeof(w))) return false;
    *out_level = w.level;
    return true;
}

#ifdef __cplusplus
#  define LNV_WCOL_CALL_(o, m, ...) ((o)->m(__VA_ARGS__))
#  define LNV_WCOL_CALL0_(o, m) ((o)->m())
#  define LNV_WCOL_IID_(id) (id)
#else
#  define LNV_WCOL_CALL_(o, m, ...) ((o)->lpVtbl->m((o), __VA_ARGS__))
#  define LNV_WCOL_CALL0_(o, m) ((o)->lpVtbl->m(o))
#  define LNV_WCOL_IID_(id) (&(id))
#endif

static bool lnv_wcol_same_name_(const uint16_t *a, const uint16_t *b)
{
    uint32_t i;
    for (i = 0; i < 32u; ++i) {
        if (a[i] != b[i]) return false;
        if (a[i] == 0u) return true;   /* what is behind the end does not count */
    }
    return true;
}

static float lnv_wcol_max_luminance_(const uint16_t name[32])
{
    IDXGIFactory1 *factory = NULL;
    IDXGIAdapter1 *adapter = NULL;
    float nits = 0.0f;
    UINT a, o;
    bool found = false;
    if (FAILED(CreateDXGIFactory1(LNV_WCOL_IID_(IID_IDXGIFactory1), (void **)&factory)) || factory == NULL) return 0.0f;
    for (a = 0u; !found && SUCCEEDED(LNV_WCOL_CALL_(factory, EnumAdapters1, a, &adapter)); ++a) {
        IDXGIOutput *output = NULL;
        for (o = 0u; !found && SUCCEEDED(LNV_WCOL_CALL_(adapter, EnumOutputs, o, &output)); ++o) {
            IDXGIOutput6 *o6 = NULL;
            DXGI_OUTPUT_DESC1 d;
            memset(&d, 0, sizeof(d));
            if (SUCCEEDED(LNV_WCOL_CALL_(output, QueryInterface, LNV_WCOL_IID_(IID_IDXGIOutput6), (void **)&o6)) && o6 != NULL) {
                if (SUCCEEDED(LNV_WCOL_CALL_(o6, GetDesc1, &d)) && lnv_wcol_same_name_(d.DeviceName, name)) {
                    nits = d.MaxLuminance;
                    found = true;
                }
                (void)LNV_WCOL_CALL0_(o6, Release);
            }
            (void)LNV_WCOL_CALL0_(output, Release);
        }
        (void)LNV_WCOL_CALL0_(adapter, Release);
    }
    (void)LNV_WCOL_CALL0_(factory, Release);
    return nits;
}

static const LnvWin32ColorSystem_ lnv_wcol_real_ = {
    lnv_wcol_monitor_,        lnv_wcol_paths_,     lnv_wcol_source_name_,   lnv_wcol_color_mode_,
    lnv_wcol_advanced_color_, lnv_wcol_sdr_white_, lnv_wcol_max_luminance_,
};
static const LnvWin32ColorSystem_ *lnv_wcol_system_ = &lnv_wcol_real_;

void lnv_win32_color_use_for_test_(const LnvWin32ColorSystem_ *system)
{
    lnv_wcol_system_ = system != NULL ? system : &lnv_wcol_real_;
}

const LnvWin32ColorSystem_ *lnv_win32_color_real_for_test_(void)
{
    return &lnv_wcol_real_;
}

/* ==== What it means =========================================================================== */

static LnvDisplayColor lnv_wcol_kind_(const LnvWin32ColorPath_ *path)
{
    const LnvWin32ColorSystem_ *sys = lnv_wcol_system_;
    uint32_t v = 0u;
    if (sys->color_mode(path, &v)) {
        return v == 2u ? LNV_DISPLAY_COLOR_HDR : v == 1u ? LNV_DISPLAY_COLOR_WIDE : LNV_DISPLAY_COLOR_SRGB;
    }
    if (sys->advanced_color(path, &v)) {   /* bit 1: enabled, bit 2: wide colour enforced, which is not HDR */
        if ((v & 2u) == 0u) return LNV_DISPLAY_COLOR_SRGB;
        return (v & 4u) != 0u ? LNV_DISPLAY_COLOR_WIDE : LNV_DISPLAY_COLOR_HDR;
    }
    return LNV_DISPLAY_COLOR_UNKNOWN;
}

void lnv_win32_display_color_(void *hwnd, float *io_max_nits, LnvWindowDisplayColor *out)
{
    const LnvWin32ColorSystem_ *sys = lnv_wcol_system_;
    LnvWin32ColorPath_ paths[LNV_WIN32_COLOR_MAX_PATHS_];
    uint16_t name[32], other[32];
    uint32_t n, i, white_level = 0u;
    bool found = false;
    *out = lnv_window_display_color_init();
    out->kind = LNV_DISPLAY_COLOR_UNKNOWN;
    memset(name, 0, sizeof(name));
    if (!sys->monitor(hwnd, name)) return;
    n = sys->paths(paths, LNV_WIN32_COLOR_MAX_PATHS_);
    for (i = 0; i < n; ++i) {
        LnvDisplayColor kind;
        uint32_t level = 0u;
        memset(other, 0, sizeof(other));
        if (!sys->source_name(&paths[i], other) || !lnv_wcol_same_name_(name, other)) continue;
        kind = lnv_wcol_kind_(&paths[i]);
        /* The same picture on two screens: what both can show. */
        if (!found || kind < out->kind) out->kind = kind;
        if (kind == LNV_DISPLAY_COLOR_HDR && sys->sdr_white(&paths[i], &level) && (white_level == 0u || level < white_level)) white_level = level;
        found = true;
    }
    if (out->kind != LNV_DISPLAY_COLOR_HDR) return;
    if (white_level == 0u) white_level = 1000u;
    out->white = (float)white_level / 1000.0f;
    out->white_nits = out->white * 80.0f;
    if (!(*io_max_nits > 0.0f)) *io_max_nits = sys->max_luminance(name);
    if (*io_max_nits > out->white_nits) out->headroom = *io_max_nits / out->white_nits;
    out->max_headroom = out->headroom;
}
