/*
 * Windows DXGI QueryVideoMemoryInfo helper for Lunivect benchmarks (T2-BENCH-02).
 * Queries per-process local and non-local GPU memory usage on the active DXGI adapter.
 * SPDX-License-Identifier: MIT
 */
#ifndef LUNIVECT_BENCH_VRAM_WIN_H
#define LUNIVECT_BENCH_VRAM_WIN_H

#if defined(_WIN32)

#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
#ifndef COBJMACROS
#  define COBJMACROS
#endif
#include <windows.h>
#include <dxgi1_4.h>

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef struct BenchVramInfo {
    bool valid;
    uint64_t local_usage_bytes;
    uint64_t local_budget_bytes;
    uint64_t nonlocal_usage_bytes;
    uint64_t nonlocal_budget_bytes;
    char adapter_name[128];
} BenchVramInfo;

static inline bool bench_vram_query_adapter(IDXGIAdapter *adapter, BenchVramInfo *out)
{
    IDXGIAdapter3 *a3 = NULL;
    DXGI_QUERY_VIDEO_MEMORY_INFO local_mi;
    DXGI_QUERY_VIDEO_MEMORY_INFO nonlocal_mi;
    DXGI_ADAPTER_DESC desc;
    HRESULT hr;

    if (adapter == NULL || out == NULL) return false;
    memset(out, 0, sizeof(*out));

    hr = IDXGIAdapter_QueryInterface(adapter, &IID_IDXGIAdapter3, (void **)&a3);
    if (FAILED(hr) || a3 == NULL) return false;

    memset(&local_mi, 0, sizeof(local_mi));
    memset(&nonlocal_mi, 0, sizeof(nonlocal_mi));
    hr = IDXGIAdapter3_QueryVideoMemoryInfo(a3, 0u, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &local_mi);
    if (SUCCEEDED(hr)) {
        (void)IDXGIAdapter3_QueryVideoMemoryInfo(a3, 0u, DXGI_MEMORY_SEGMENT_GROUP_NON_LOCAL, &nonlocal_mi);
        out->valid = true;
        out->local_usage_bytes = local_mi.CurrentUsage;
        out->local_budget_bytes = local_mi.Budget;
        out->nonlocal_usage_bytes = nonlocal_mi.CurrentUsage;
        out->nonlocal_budget_bytes = nonlocal_mi.Budget;
        memset(&desc, 0, sizeof(desc));
        if (SUCCEEDED(IDXGIAdapter_GetDesc(adapter, &desc))) {
            (void)WideCharToMultiByte(CP_UTF8, 0u, desc.Description, -1, out->adapter_name,
                                      (int)sizeof(out->adapter_name), NULL, NULL);
            out->adapter_name[sizeof(out->adapter_name) - 1u] = '\0';
        }
    }
    IDXGIAdapter3_Release(a3);
    return out->valid;
}

static inline bool bench_vram_query_process(const char *preferred_device_name, bool software, BenchVramInfo *out)
{
    IDXGIFactory4 *factory = NULL;
    IDXGIAdapter *chosen = NULL;
    IDXGIAdapter1 *fallback = NULL;
    UINT idx = 0u;
    bool ok = false;

    if (out == NULL) return false;
    memset(out, 0, sizeof(*out));

    if (FAILED(CreateDXGIFactory1(&IID_IDXGIFactory4, (void **)&factory)) || factory == NULL) {
        return false;
    }

    if (software) {
        if (SUCCEEDED(IDXGIFactory4_EnumWarpAdapter(factory, &IID_IDXGIAdapter, (void **)&chosen)) && chosen != NULL) {
            ok = bench_vram_query_adapter(chosen, out);
            IDXGIAdapter_Release(chosen);
        }
        IDXGIFactory4_Release(factory);
        return ok;
    }

    for (idx = 0u;; ++idx) {
        IDXGIAdapter1 *a1 = NULL;
        DXGI_ADAPTER_DESC1 d1;
        char utf8_name[128];
        if (IDXGIFactory4_EnumAdapters1(factory, idx, &a1) == DXGI_ERROR_NOT_FOUND) break;
        if (a1 == NULL) continue;
        memset(&d1, 0, sizeof(d1));
        if (SUCCEEDED(IDXGIAdapter1_GetDesc1(a1, &d1))) {
            if ((d1.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0u) {
                IDXGIAdapter1_Release(a1);
                continue;
            }
            if (fallback == NULL) {
                fallback = a1;
                IDXGIAdapter1_AddRef(fallback);
            }
            memset(utf8_name, 0, sizeof(utf8_name));
            (void)WideCharToMultiByte(CP_UTF8, 0u, d1.Description, -1, utf8_name, (int)sizeof(utf8_name), NULL, NULL);
            if (preferred_device_name != NULL && preferred_device_name[0] != '\0' &&
                strstr(utf8_name, preferred_device_name) != NULL) {
                chosen = (IDXGIAdapter *)a1;
                break;
            }
        }
        IDXGIAdapter1_Release(a1);
    }

    if (chosen == NULL && fallback != NULL) {
        chosen = (IDXGIAdapter *)fallback;
        fallback = NULL;
    }
    if (chosen != NULL) {
        ok = bench_vram_query_adapter(chosen, out);
        IDXGIAdapter_Release(chosen);
    }
    if (fallback != NULL) IDXGIAdapter1_Release(fallback);
    IDXGIFactory4_Release(factory);
    return ok;
}

static inline void bench_vram_print(const BenchVramInfo *info)
{
    if (info == NULL || !info->valid) return;
    printf("vram_info: local_usage_mib=%.3f local_budget_mib=%.3f nonlocal_usage_mib=%.3f nonlocal_budget_mib=%.3f\n",
           (double)info->local_usage_bytes / (1024.0 * 1024.0),
           (double)info->local_budget_bytes / (1024.0 * 1024.0),
           (double)info->nonlocal_usage_bytes / (1024.0 * 1024.0),
           (double)info->nonlocal_budget_bytes / (1024.0 * 1024.0));
    fflush(stdout);
}

#endif /* _WIN32 */
#endif /* LUNIVECT_BENCH_VRAM_WIN_H */
