/*
 * Lunivect GPU - shared DXGI flip-model presentation feedback helper (RFC-0033 §2.3).
 * SPDX-License-Identifier: MIT
 *
 * Included only by Windows DXGI backends (d3d11.c, d3d12.c). Valid as both C17 and C++17.
 */
#ifndef LUNIVECT_GPU_DXGI_FEEDBACK_WIN32_H
#define LUNIVECT_GPU_DXGI_FEEDBACK_WIN32_H

#if defined(_WIN32)

#include "lunivect/core/time.h"
#include "lunivect/gpu.h"

#include <string.h>

#define LNV_DXGI_FB_MAP_CAP 64u

typedef struct LnvDxgiFbMapEntry_ {
    UINT dxgi_pc;
    uint64_t lnv_present;
} LnvDxgiFbMapEntry_;

typedef struct LnvDxgiFeedback_ {
    HWND hwnd;
    int64_t qpc_freq;
    int64_t fallback_refresh_ns;
    int64_t est_refresh_ns;
    int64_t last_sync_ns;
    UINT last_sync_refresh;
    UINT last_reported_dxgi_pc;
    UINT last_seen_dxgi_pc;
    uint64_t next_lnv_present;
    LnvDxgiFbMapEntry_ map[LNV_DXGI_FB_MAP_CAP];
    uint32_t map_head;
    uint32_t map_count;
    bool enabled;
    bool has_sync_baseline;
    bool has_last_pc;
    bool has_reported_pc;
} LnvDxgiFeedback_;

static int64_t lnv_dxgi_qpc_to_ns_(int64_t qpc, int64_t freq)
{
    int64_t whole, rem;
    if (freq <= 0 || qpc <= 0) return -1;
    whole = qpc / freq;
    rem = qpc % freq;
    return whole * LNV_NS_PER_SEC + (rem * LNV_NS_PER_SEC) / freq;
}

static int64_t lnv_dxgi_query_refresh_ns_(HWND hwnd)
{
    HMONITOR mon = (hwnd != NULL) ? MonitorFromWindow(hwnd, MONITOR_DEFAULTTOPRIMARY) : NULL;
    if (mon != NULL) {
        MONITORINFOEXW mi;
        memset(&mi, 0, sizeof(mi));
        mi.cbSize = (DWORD)sizeof(mi);
        if (GetMonitorInfoW(mon, (LPMONITORINFO)&mi)) {
            DEVMODEW dm;
            memset(&dm, 0, sizeof(dm));
            dm.dmSize = (WORD)sizeof(dm);
            if (EnumDisplaySettingsW(mi.szDevice, ENUM_CURRENT_SETTINGS, &dm) &&
                dm.dmDisplayFrequency >= 10u && dm.dmDisplayFrequency <= 1000u) {
                return (int64_t)(1e9 / (double)dm.dmDisplayFrequency + 0.5);
            }
        }
    }
    return 16666667;
}

static void lnv_dxgi_fb_map_push_(LnvDxgiFeedback_ *fb, UINT dxgi_pc, uint64_t lnv_present)
{
    uint32_t tail;
    if (fb->map_count > 0u) {
        uint32_t last_idx = (fb->map_head + fb->map_count - 1u) % LNV_DXGI_FB_MAP_CAP;
        if (fb->map[last_idx].dxgi_pc == dxgi_pc) {
            fb->map[last_idx].lnv_present = lnv_present;
            return;
        }
    }
    if (fb->map_count >= LNV_DXGI_FB_MAP_CAP) {
        fb->map_head = (fb->map_head + 1u) % LNV_DXGI_FB_MAP_CAP;
        fb->map_count--;
    }
    tail = (fb->map_head + fb->map_count) % LNV_DXGI_FB_MAP_CAP;
    fb->map[tail].dxgi_pc = dxgi_pc;
    fb->map[tail].lnv_present = lnv_present;
    fb->map_count++;
}

static bool lnv_dxgi_fb_map_take_(LnvDxgiFeedback_ *fb, UINT dxgi_pc, uint64_t *out_lnv_present)
{
    uint32_t i;
    for (i = 0u; i < fb->map_count; ++i) {
        uint32_t idx = (fb->map_head + i) % LNV_DXGI_FB_MAP_CAP;
        if (fb->map[idx].dxgi_pc == dxgi_pc) {
            *out_lnv_present = fb->map[idx].lnv_present;
            fb->map_head = (idx + 1u) % LNV_DXGI_FB_MAP_CAP;
            fb->map_count -= (i + 1u);
            return true;
        }
    }
    return false;
}

static LnvResult lnv_dxgi_fb_set_enabled_(LnvDxgiFeedback_ *fb, HWND hwnd, bool enabled,
                                          uint64_t current_present_count,
                                          HRESULT stats_hr, HRESULT last_pc_hr, UINT last_pc)
{
    LARGE_INTEGER f;
    if (!enabled) {
        fb->enabled = false;
        fb->map_head = 0u;
        fb->map_count = 0u;
        fb->has_sync_baseline = false;
        return LNV_OK;
    }
    if (last_pc_hr == DXGI_ERROR_DEVICE_REMOVED || last_pc_hr == DXGI_ERROR_DEVICE_RESET ||
        last_pc_hr == DXGI_ERROR_DEVICE_HUNG || stats_hr == DXGI_ERROR_DEVICE_REMOVED ||
        stats_hr == DXGI_ERROR_DEVICE_RESET || stats_hr == DXGI_ERROR_DEVICE_HUNG) {
        return LNV_ERR_DEVICE_LOST;
    }
    if (FAILED(last_pc_hr)) return LNV_ERR_UNSUPPORTED;
    if (stats_hr == DXGI_ERROR_UNSUPPORTED || stats_hr == DXGI_ERROR_INVALID_CALL || stats_hr == E_NOTIMPL) {
        return LNV_ERR_UNSUPPORTED;
    }
    if (FAILED(stats_hr) && stats_hr != DXGI_ERROR_FRAME_STATISTICS_DISJOINT) {
        return LNV_ERR_UNSUPPORTED;
    }
    if (fb->qpc_freq <= 0) {
        if (!QueryPerformanceFrequency(&f) || f.QuadPart <= 0) return LNV_ERR_UNSUPPORTED;
        fb->qpc_freq = (int64_t)f.QuadPart;
    }
    fb->hwnd = hwnd;
    fb->fallback_refresh_ns = lnv_dxgi_query_refresh_ns_(hwnd);
    fb->est_refresh_ns = fb->fallback_refresh_ns;
    fb->last_sync_ns = 0;
    fb->last_sync_refresh = 0u;
    fb->has_sync_baseline = false;
    fb->last_seen_dxgi_pc = last_pc;
    fb->has_last_pc = true;
    fb->last_reported_dxgi_pc = last_pc;
    fb->has_reported_pc = true;
    fb->next_lnv_present = current_present_count + 1u;
    fb->map_head = 0u;
    fb->map_count = 0u;
    fb->enabled = true;
    return LNV_OK;
}

static void lnv_dxgi_fb_on_resize_(LnvDxgiFeedback_ *fb, HRESULT last_pc_hr, UINT last_pc)
{
    if (!fb->enabled) return;
    fb->has_sync_baseline = false;
    fb->fallback_refresh_ns = lnv_dxgi_query_refresh_ns_(fb->hwnd);
    fb->est_refresh_ns = fb->fallback_refresh_ns;
    if (SUCCEEDED(last_pc_hr) && fb->has_last_pc && last_pc < fb->last_seen_dxgi_pc) {
        /* Driver reset DXGI PresentCount across ResizeBuffers: re-anchor baseline. */
        fb->map_head = 0u;
        fb->map_count = 0u;
        fb->last_seen_dxgi_pc = last_pc;
        fb->last_reported_dxgi_pc = last_pc;
        fb->has_reported_pc = true;
    }
}

static void lnv_dxgi_fb_on_present_(LnvDxgiFeedback_ *fb, HRESULT present_hr,
                                    HRESULT last_pc_hr, UINT last_pc)
{
    uint64_t lnv_present;
    if (!fb->enabled) return;
    lnv_present = fb->next_lnv_present++;
    if (present_hr == DXGI_STATUS_OCCLUDED) return;
    if (SUCCEEDED(last_pc_hr)) {
        if (!fb->has_last_pc || last_pc != fb->last_seen_dxgi_pc) {
            lnv_dxgi_fb_map_push_(fb, last_pc, lnv_present);
            fb->last_seen_dxgi_pc = last_pc;
            fb->has_last_pc = true;
        }
    }
}

static uint32_t lnv_dxgi_fb_consume_(LnvDxgiFeedback_ *fb, HRESULT stats_hr,
                                     const DXGI_FRAME_STATISTICS *stats,
                                     LnvGpuPresentFeedback *out, uint32_t capacity)
{
    int64_t sync_ns, display_ns;
    int64_t delta_vblanks;
    UINT pdiff;
    uint64_t lnv_present = 0u;
    if (!fb->enabled || out == NULL || capacity == 0u || stats == NULL) return 0u;
    if (stats_hr == DXGI_ERROR_FRAME_STATISTICS_DISJOINT) {
        fb->has_sync_baseline = false;
        fb->fallback_refresh_ns = lnv_dxgi_query_refresh_ns_(fb->hwnd);
        fb->est_refresh_ns = fb->fallback_refresh_ns;
        return 0u;
    }
    if (FAILED(stats_hr)) return 0u;
    if (stats->SyncRefreshCount == 0u || stats->SyncQPCTime.QuadPart == 0) return 0u;
    sync_ns = lnv_dxgi_qpc_to_ns_((int64_t)stats->SyncQPCTime.QuadPart, fb->qpc_freq);
    if (sync_ns < 0) return 0u;
    if (fb->has_sync_baseline) {
        UINT dr = (UINT)(stats->SyncRefreshCount - fb->last_sync_refresh);
        if (dr > 0u && dr < 0x80000000u && sync_ns > fb->last_sync_ns) {
            int64_t period = (sync_ns - fb->last_sync_ns) / (int64_t)dr;
            if (period >= 1000000 && period <= 100000000) {
                fb->est_refresh_ns = period;
            }
        }
    }
    fb->last_sync_refresh = stats->SyncRefreshCount;
    fb->last_sync_ns = sync_ns;
    fb->has_sync_baseline = true;

    pdiff = (UINT)(stats->PresentCount - fb->last_reported_dxgi_pc);
    if (fb->has_reported_pc && (pdiff == 0u || pdiff >= 0x80000000u)) return 0u;
    if (!lnv_dxgi_fb_map_take_(fb, stats->PresentCount, &lnv_present)) return 0u;

    display_ns = -1;
    if (stats->PresentRefreshCount != 0u) {
        delta_vblanks = (int64_t)(int32_t)(UINT)(stats->PresentRefreshCount - stats->SyncRefreshCount);
        if (delta_vblanks >= -60 && delta_vblanks <= 60) {
            display_ns = sync_ns + delta_vblanks * fb->est_refresh_ns;
            if (display_ns < 0) display_ns = -1;
        }
    }
    fb->last_reported_dxgi_pc = stats->PresentCount;
    fb->has_reported_pc = true;
    memset(&out[0], 0, sizeof(out[0]));
    out[0].present = lnv_present;
    out[0].display_ns = display_ns;
    out[0].flags = 0u;
    out[0].reserved = 0u;
    return 1u;
}

#endif /* _WIN32 */
#endif /* LUNIVECT_GPU_DXGI_FEEDBACK_WIN32_H */
