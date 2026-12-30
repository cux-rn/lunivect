/*
 * Lunivect GPU - D3D12 Memory Allocator (D3D12MA v3.3.1) C++17 wrapper (ADR-0019 §3).
 * SPDX-License-Identifier: MIT
 *
 * Bridges D3D12MA::ALLOCATION_CALLBACKS to Lunivect's LnvAllocator (storing the exact size and
 * alignment in a small header before each aligned allocation so lnv_free receives matching values)
 * and isolates C++ exceptions at the C boundary.
 */
#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#  define NOMINMAX
#endif

#include "d3d12_alloc.h"
#include "lunivect/core/overflow.h"

#include <D3D12MemAlloc.h>
#include <malloc.h>
#include <stddef.h>
#include <string.h>

struct LnvD12Allocator_ {
    const LnvAllocator *cpu_allocator;
    D3D12MA::ALLOCATION_CALLBACKS callbacks;
    D3D12MA::Allocator *ma;
    bool ran_out;                /* since the last call began: cpu_allocator had no memory */
};

typedef struct LnvD12CpuHdr_ {
    size_t total_size;           /* 0: from _aligned_malloc */
    size_t total_align;
} LnvD12CpuHdr_;

/* D3D12MA writes to what it gets without looking (KI-303). When the program's allocator has no memory, the C library helps out, D3D12MA can
 * finish what it is doing, and the call that needed it fails (lnv_d12_ma_create_resource_). */
static void *lnv_d12_cpu_alloc_(size_t size, size_t alignment, void *user_data)
{
    LnvD12Allocator_ *w = (LnvD12Allocator_ *)user_data;
    const LnvAllocator *a = w->cpu_allocator;
    size_t eff_align;
    size_t total;
    unsigned char *base;
    unsigned char *user;
    LnvD12CpuHdr_ *hdr;
    if (a == NULL) return NULL;
    eff_align = alignment < sizeof(LnvD12CpuHdr_) ? sizeof(LnvD12CpuHdr_) : alignment;
    if (!lnv_is_pow2_size(eff_align)) {
        eff_align = lnv_next_pow2_size(eff_align);
        if (eff_align == 0u) return NULL;
    }
    if (lnv_add_overflow_size(size, eff_align, &total)) return NULL;
    base = (unsigned char *)lnv_alloc(a, total, eff_align);
    if (base == NULL) {
        w->ran_out = true;
        base = (unsigned char *)_aligned_malloc(total, eff_align);
        if (base == NULL) return NULL;
        total = 0u;
    }
    user = base + eff_align;
    hdr = ((LnvD12CpuHdr_ *)(void *)user) - 1;
    hdr->total_size = total;
    hdr->total_align = eff_align;
    return user;
}

static void lnv_d12_cpu_free_(void *memory, void *user_data)
{
    const LnvAllocator *a = ((const LnvD12Allocator_ *)user_data)->cpu_allocator;
    const LnvD12CpuHdr_ *hdr;
    size_t total;
    size_t align;
    unsigned char *base;
    if (memory == NULL || a == NULL) return;
    hdr = ((const LnvD12CpuHdr_ *)memory) - 1;
    total = hdr->total_size;
    align = hdr->total_align;
    base = ((unsigned char *)memory) - align;
    if (total == 0u) _aligned_free(base);
    else lnv_free(a, base, total, align);
}

HRESULT lnv_d12_ma_create_(ID3D12Device *device, IDXGIAdapter *adapter, const LnvAllocator *cpu_allocator,
                           LnvD12Allocator_ **out_alloc)
{
    LnvD12Allocator_ *w;
    if (out_alloc == NULL) return E_INVALIDARG;
    *out_alloc = NULL;
    if (device == NULL || adapter == NULL || cpu_allocator == NULL) return E_INVALIDARG;
    w = (LnvD12Allocator_ *)lnv_alloc(cpu_allocator, sizeof(LnvD12Allocator_), alignof(LnvD12Allocator_));
    if (w == NULL) return E_OUTOFMEMORY;
    memset(w, 0, sizeof(*w));
    w->cpu_allocator = cpu_allocator;
    w->callbacks.pAllocate = lnv_d12_cpu_alloc_;
    w->callbacks.pFree = lnv_d12_cpu_free_;
    w->callbacks.pPrivateData = w;

    try {
        D3D12MA::ALLOCATOR_DESC desc;
        memset(&desc, 0, sizeof(desc));
        desc.Flags = (D3D12MA::ALLOCATOR_FLAGS)(D3D12MA::ALLOCATOR_FLAG_SINGLETHREADED |
                                                D3D12MA_RECOMMENDED_ALLOCATOR_FLAGS);
        desc.pDevice = device;
        desc.pAdapter = adapter;
        desc.pAllocationCallbacks = &w->callbacks;
        HRESULT hr = D3D12MA::CreateAllocator(&desc, &w->ma);
        if (SUCCEEDED(hr) && w->ma != NULL && w->ran_out) {
            w->ma->Release();
            w->ma = NULL;
            hr = E_OUTOFMEMORY;
        }
        if (FAILED(hr) || w->ma == NULL) {
            lnv_free(cpu_allocator, w, sizeof(LnvD12Allocator_), alignof(LnvD12Allocator_));
            return FAILED(hr) ? hr : E_FAIL;
        }
    } catch (...) {
        lnv_free(cpu_allocator, w, sizeof(LnvD12Allocator_), alignof(LnvD12Allocator_));
        return E_OUTOFMEMORY;
    }
    *out_alloc = w;
    return S_OK;
}

void lnv_d12_ma_destroy_(LnvD12Allocator_ *alloc)
{
    const LnvAllocator *cpu_allocator;
    if (alloc == NULL) return;
    cpu_allocator = alloc->cpu_allocator;
    try {
        if (alloc->ma != NULL) {
            alloc->ma->Release();
            alloc->ma = NULL;
        }
    } catch (...) {
    }
    lnv_free(cpu_allocator, alloc, sizeof(LnvD12Allocator_), alignof(LnvD12Allocator_));
}

HRESULT lnv_d12_ma_create_resource_(LnvD12Allocator_ *alloc, D3D12_HEAP_TYPE heap_type,
                                    const D3D12_RESOURCE_DESC *res_desc, D3D12_RESOURCE_STATES initial_state,
                                    const D3D12_CLEAR_VALUE *clear_value, bool committed,
                                    LnvD12Allocation_ **out_allocation, ID3D12Resource **out_resource)
{
    if (out_allocation != NULL) *out_allocation = NULL;
    if (out_resource != NULL) *out_resource = NULL;
    if (alloc == NULL || alloc->ma == NULL || res_desc == NULL || out_allocation == NULL || out_resource == NULL) {
        return E_INVALIDARG;
    }
    try {
        D3D12MA::ALLOCATION_DESC ad;
        D3D12MA::Allocation *ma_alloc = NULL;
        ID3D12Resource *res = NULL;
        memset(&ad, 0, sizeof(ad));
        ad.HeapType = heap_type;
        if (committed) ad.Flags = D3D12MA::ALLOCATION_FLAG_COMMITTED;
        alloc->ran_out = false;
        HRESULT hr = alloc->ma->CreateResource(&ad, res_desc, initial_state, clear_value, &ma_alloc, IID_ID3D12Resource,
                                               reinterpret_cast<void **>(&res));
        if (SUCCEEDED(hr) && alloc->ran_out) hr = E_OUTOFMEMORY;
        if (FAILED(hr) || ma_alloc == NULL || res == NULL) {
            if (res != NULL) res->Release();
            if (ma_alloc != NULL) ma_alloc->Release();
            return FAILED(hr) ? hr : E_FAIL;
        }
        *out_allocation = reinterpret_cast<LnvD12Allocation_ *>(ma_alloc);
        *out_resource = res;
        return S_OK;
    } catch (...) {
        return E_OUTOFMEMORY;
    }
}

void lnv_d12_ma_free_resource_(LnvD12Allocation_ *allocation, ID3D12Resource *resource)
{
    try {
        if (resource != NULL) resource->Release();
        if (allocation != NULL) reinterpret_cast<D3D12MA::Allocation *>(allocation)->Release();
    } catch (...) {
    }
}

bool lnv_d12_ma_is_placed_(const LnvD12Allocation_ *allocation)
{
    if (allocation == NULL) return false;
    try {
        return reinterpret_cast<const D3D12MA::Allocation *>(allocation)->GetHeap() != NULL;
    } catch (...) {
        return false;
    }
}

void lnv_d12_ma_get_stats_(LnvD12Allocator_ *alloc, LnvD12AllocStats_ *out_stats)
{
    if (out_stats == NULL) return;
    memset(out_stats, 0, sizeof(*out_stats));
    if (alloc == NULL || alloc->ma == NULL) return;
    try {
        D3D12MA::TotalStatistics st;
        memset(&st, 0, sizeof(st));
        alloc->ma->CalculateStatistics(&st);
        out_stats->block_count = st.Total.Stats.BlockCount;
        out_stats->allocation_count = st.Total.Stats.AllocationCount;
        out_stats->block_bytes = st.Total.Stats.BlockBytes;
        out_stats->allocation_bytes = st.Total.Stats.AllocationBytes;
    } catch (...) {
    }
}
