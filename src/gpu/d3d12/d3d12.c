/*
 * Lunivect GPU - Direct3D 12 backend (T6-GPU-02, ADR-0019).
 * SPDX-License-Identifier: MIT
 *
 * Implements lunivect/backend/gpu.h. Everything reaching this file has been validated by the
 * common layer; this file translates to Direct3D 12 using dynamically loaded d3d12.dll (zero
 * Agility SDK or static d3d12.lib dependency) and D3D12MA (via d3d12_alloc.cpp) backed by
 * LnvAllocator. Valid as both C17 and C++17 (COM calls go through LNV_D12_COM*).
 *
 * Full ADR-0019 implementation: device/adapter selection (SM 6.0 probe), command queue &
 * per-frame allocators, monotonic fence sync, D3D12MA + LnvAllocator bridge, 3D subresource
 * barriers + Placed RT/DS DiscardResource init, CPU RTV/DSV/SRV pools + null descriptors,
 * shader-visible CBV/SRV/UAV ring heap + 2048-slot deduplicated sampler heap, canonical root
 * signature derivation & cache, graphics & compute pipelines, MSAA resolve, indirect draw/dispatch,
 * device-loss recovery, Flip-Discard swapchains, GPU timing, and gpu_d3d12.h host embedding /
 * NV12/P010 planar import.
 */
#include "../common/gpu_internal.h"
#include "../common/dcomp_win32.h"
#include "d3d12_alloc.h"
#include "lunivect/core/overflow.h"
#include "lunivect/core/time.h"
#include "lunivect/gpu_d3d12.h"

#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#  define NOMINMAX
#endif
#include <windows.h>
#include <d3d12.h>
#include <dxgi1_6.h>
#include "../common/dxgi_color_win32.h"
#include "../common/dxgi_feedback_win32.h"

#include <stdio.h>
#include <string.h>

#if defined(_MSC_VER)
#  pragma comment(lib, "dxgi.lib")
#  pragma comment(lib, "dxguid.lib")
#endif

/* ==== COM helpers usable from both C17 and C++17 ============================================ */
#if defined(__cplusplus)
#  define LNV_D12_COM(o, m, ...) ((o)->m(__VA_ARGS__))
#  define LNV_D12_COM0(o, m) ((o)->m())
#  define LNV_D12_REF(name) (name)
#else
#  define LNV_D12_COM(o, m, ...) ((o)->lpVtbl->m((o), __VA_ARGS__))
#  define LNV_D12_COM0(o, m) ((o)->lpVtbl->m(o))
#  define LNV_D12_REF(name) (&(name))
#endif
#define LNV_D12_RELEASE(o)                     \
    do {                                       \
        if ((o) != NULL) {                     \
            (void)LNV_D12_COM0((o), Release);  \
            (o) = NULL;                        \
        }                                      \
    } while (0)

#define LNV_D12_NATIVE(p) ((LnvGpuNative)(uintptr_t)(p))
#define LNV_D12_PTR(T, n) ((T *)(uintptr_t)(n))
#define LNV_D12_DESC_NONE UINT32_MAX
#define LNV_D12_BARRIER_BATCH 64u
#define LNV_D12_SWAPCHAIN_BUFFERS 3u
#define LNV_D12_MAX_SAMPLERS 2048u
#define LNV_D12_SAMPLER_HT_SIZE 4096u
#define LNV_D12_RING_INITIAL_SLICE 16384u
#define LNV_D12_RING_MAX_TOTAL 1000000u
#define LNV_D12_MAX_ROOT_TABLES 8u   /* 4 groups x 2 stages (VS/PS) */
#define LNV_D12_MAX_ROOT_SAMPLERS 32u /* 16 samplers x 2 stages */

/* Struct-returning COM methods use a hidden out-parameter in the Windows SDK C vtable. */
static D3D12_CPU_DESCRIPTOR_HANDLE lnv_d12_heap_cpu_start_(ID3D12DescriptorHeap *h)
{
    D3D12_CPU_DESCRIPTOR_HANDLE out;
#if defined(__cplusplus)
    out = h->GetCPUDescriptorHandleForHeapStart();
#else
    (void)h->lpVtbl->GetCPUDescriptorHandleForHeapStart(h, &out);
#endif
    return out;
}

static D3D12_GPU_DESCRIPTOR_HANDLE lnv_d12_heap_gpu_start_(ID3D12DescriptorHeap *h)
{
    D3D12_GPU_DESCRIPTOR_HANDLE out;
#if defined(__cplusplus)
    out = h->GetGPUDescriptorHandleForHeapStart();
#else
    (void)h->lpVtbl->GetGPUDescriptorHandleForHeapStart(h, &out);
#endif
    return out;
}

static LUID lnv_d12_adapter_luid_(ID3D12Device *dev)
{
    LUID out;
#if defined(__cplusplus)
    out = dev->GetAdapterLuid();
#else
    (void)dev->lpVtbl->GetAdapterLuid(dev, &out);
#endif
    return out;
}

static D3D12_RESOURCE_DESC lnv_d12_res_desc_(ID3D12Resource *res)
{
    D3D12_RESOURCE_DESC out;
#if defined(__cplusplus)
    out = res->GetDesc();
#else
    (void)res->lpVtbl->GetDesc(res, &out);
#endif
    return out;
}

typedef HRESULT(WINAPI *LnvD12PfnCreateDevice_)(IUnknown *, D3D_FEATURE_LEVEL, REFIID, void **);
typedef HRESULT(WINAPI *LnvD12PfnSerializeRootSig_)(const D3D12_ROOT_SIGNATURE_DESC *, D3D_ROOT_SIGNATURE_VERSION,
                                                    ID3DBlob **, ID3DBlob **);
typedef HRESULT(WINAPI *LnvD12PfnGetDebugInterface_)(REFIID, void **);

/* ==== CPU-only descriptor pool (RTV / DSV) ================================================== */

typedef struct LnvD12CpuDescBlock_ {
    ID3D12DescriptorHeap *heap;
    D3D12_CPU_DESCRIPTOR_HANDLE base;
    uint32_t capacity;
    uint32_t used;
    uint32_t *free_list;
    uint32_t free_count;
} LnvD12CpuDescBlock_;

typedef struct LnvD12CpuDescPool_ {
    D3D12_DESCRIPTOR_HEAP_TYPE type;
    UINT stride;
    uint32_t block_size;
    LnvD12CpuDescBlock_ *blocks;
    uint32_t block_count;
    uint32_t block_cap;
} LnvD12CpuDescPool_;

/* ==== Resource records ====================================================================== */

typedef uint32_t LnvD12BufferKind_;
#define LNV_D12_BUFFER_GPU 0u
#define LNV_D12_BUFFER_UPLOAD 1u
#define LNV_D12_BUFFER_READBACK 2u

typedef struct LnvD12Buffer_ {
    LnvD12BufferKind_ kind;
    ID3D12Resource *resource;
    LnvD12Allocation_ *allocation;
    uint64_t size;
    uint64_t alloc_size;
    D3D12_RESOURCE_STATES state;
    bool state_immutable; /* UPLOAD (GENERIC_READ) and READBACK (COPY_DEST) must never transition */
    void *mapped;         /* UPLOAD: persistently mapped pointer */
    bool init_pending;
    ID3D12Resource *init_res;
    LnvD12Allocation_ *init_alloc;
} LnvD12Buffer_;

typedef struct LnvD12Texture_ {
    ID3D12Resource *resource;
    LnvD12Allocation_ *allocation;
    LnvGpuFormat format;
    DXGI_FORMAT view_format;
    LnvGpuTextureDimension dimension;
    LnvGpuTextureUsage usage;
    uint32_t width, height, mips, layers, sample_count, plane_count;
    D3D12_RESOURCE_STATES inline_state;
    D3D12_RESOURCE_STATES *states; /* &inline_state when subresource_count == 1 */
    uint32_t subresource_count;
    uint32_t rtv_slot;
    D3D12_CPU_DESCRIPTOR_HANDLE rtv;
    uint32_t dsv_slot;
    D3D12_CPU_DESCRIPTOR_HANDLE dsv;
    uint32_t srv_slot;
    D3D12_CPU_DESCRIPTOR_HANDLE srv;
    bool is_swapchain;
    bool is_imported;
    bool is_plane_import;
    uint32_t imported_plane;
    D3D12_RESOURCE_STATES import_initial;
    D3D12_RESOURCE_STATES import_final;
    bool import_touched;
    uint8_t inline_needs_init;
    uint8_t *sub_needs_init; /* per-subresource Placed RT/DS init flags (NULL when not needed) */
    bool init_pending;
    ID3D12Resource *init_res;
    LnvD12Allocation_ *init_alloc;
    uint32_t init_row_pitch;
    uint64_t init_layer_stride;
} LnvD12Texture_;

typedef struct LnvD12Shader_ {
    LnvGpuShaderStage stage;
    void *bytecode;
    size_t bytecode_size;
    uint32_t binding_count;
    LnvGpuBindingDecl bindings[LNV_GPU_MAX_BIND_GROUPS * LNV_GPU_MAX_BINDINGS_PER_GROUP];
    uint32_t workgroup_size[3];
    LnvGpuShaderFlags flags;
} LnvD12Shader_;

/* Global deduplicated Sampler heap entry (ADR-0019 §4.2, hard cap 2048 slots). */
typedef struct LnvD12SamplerKey_ {
    uint8_t min_filter;
    uint8_t mag_filter;
    uint8_t mip_filter;
    uint8_t address_u;
    uint8_t address_v;
    uint8_t address_w;
    uint8_t max_anisotropy;
    uint8_t compare;
    uint32_t min_lod_bits;
    uint32_t max_lod_bits;
} LnvD12SamplerKey_;

typedef struct LnvD12SamplerSlot_ {
    LnvD12SamplerKey_ key;
    uint32_t refs;
} LnvD12SamplerSlot_;

/* Root signature layout metadata per pipeline (ADR-0019 §4.3 & §8.2 Rev-OQ-2). */
typedef struct LnvD12RootTableEntry_ {
    uint8_t binding;
    uint8_t kind;
    uint16_t table_offset;
} LnvD12RootTableEntry_;

typedef struct LnvD12RootTable_ {
    uint8_t root_idx;
    uint8_t group;
    uint8_t stage_idx; /* 0 = VS, 1 = PS, 2 = CS */
    uint8_t entry_count;
    uint16_t total_descs;
    LnvD12RootTableEntry_ entries[LNV_GPU_MAX_BINDINGS_PER_GROUP];
} LnvD12RootTable_;

typedef struct LnvD12RootSampler_ {
    uint8_t root_idx;
    uint8_t group;
    uint8_t binding;
    uint8_t stage_idx;
} LnvD12RootSampler_;

typedef struct LnvD12RsCacheEntry_ {
    uint64_t hash;
    void *key_bytes;
    size_t key_size;
    ID3D12RootSignature *root_sig;
} LnvD12RsCacheEntry_;

typedef struct LnvD12Pipeline_ {
    ID3D12RootSignature *root_sig; /* AddRef'd from cache */
    ID3D12PipelineState *pso;
    D3D_PRIMITIVE_TOPOLOGY topology;
    uint32_t vb_count;
    UINT strides[LNV_GPU_MAX_VERTEX_BUFFERS];
    uint32_t table_count;
    LnvD12RootTable_ tables[LNV_D12_MAX_ROOT_TABLES];
    uint32_t sampler_count;
    LnvD12RootSampler_ samplers[LNV_D12_MAX_ROOT_SAMPLERS];
} LnvD12Pipeline_;

typedef struct LnvD12Group_ {
    uint32_t set_mask;
    LnvGpuBindingKind kind[LNV_GPU_MAX_BINDINGS_PER_GROUP];
    LnvGpuNative object[LNV_GPU_MAX_BINDINGS_PER_GROUP];
    uint64_t offset[LNV_GPU_MAX_BINDINGS_PER_GROUP];
    uint64_t range[LNV_GPU_MAX_BINDINGS_PER_GROUP];
    uint32_t mip_level[LNV_GPU_MAX_BINDINGS_PER_GROUP];
    uint32_t array_layer[LNV_GPU_MAX_BINDINGS_PER_GROUP];
} LnvD12Group_;

typedef struct LnvD12DeferredHeap_ {
    uint64_t frame;
    ID3D12DescriptorHeap *heap;
} LnvD12DeferredHeap_;

typedef struct LnvD12Swapchain_ {
    IDXGISwapChain3 *swapchain;
    LnvDCompState_ *dcomp;
    HANDLE waitable;
    LnvD12Texture_ backs[LNV_D12_SWAPCHAIN_BUFFERS];
    uint32_t buffer_count;
    uint32_t current_idx;
    DXGI_FORMAT storage_format;
    DXGI_FORMAT view_format;
    LnvGpuFormat format;
    LnvGpuPresentMode mode;
    UINT flags;
    uint32_t width, height;
    HWND hwnd;
    LnvDxgiFeedback_ feedback;
    bool composition;
    bool slot_ready;
} LnvD12Swapchain_;

typedef struct LnvD12InitItem_ {
    bool is_texture;
    void *object;
} LnvD12InitItem_;

typedef uint32_t LnvD12UndoKind_;
#define LNV_D12_UNDO_BUF_STATE 0u
#define LNV_D12_UNDO_TEX_STATE 1u
#define LNV_D12_UNDO_TEX_INIT  2u

typedef struct LnvD12UndoEntry_ {
    LnvD12UndoKind_ kind;
    uint32_t sub_idx;
    void *object;
    uint32_t old_val;
} LnvD12UndoEntry_;

typedef struct LnvD12DeferredStaging_ {
    uint64_t frame;
    ID3D12Resource *resource;
    LnvD12Allocation_ *allocation;
} LnvD12DeferredStaging_;

typedef struct LnvD12DeferredDesc_ {
    uint64_t frame;
    bool is_dsv;
    uint32_t slot;
} LnvD12DeferredDesc_;

typedef struct LnvD12ComputePipeline_ {
    ID3D12PipelineState *pso;
    ID3D12RootSignature *root_sig;
    LnvD12RootTable_ tables[LNV_GPU_MAX_BIND_GROUPS];
    uint32_t table_count;
    LnvD12RootSampler_ samplers[LNV_GPU_MAX_SAMPLER_SLOTS];
    uint32_t sampler_count;
} LnvD12ComputePipeline_;

typedef struct LnvD12ResolveItem_ {
    LnvD12Texture_ *src;
    uint32_t src_mip;
    uint32_t src_layer;
    LnvD12Texture_ *dst;
    uint32_t dst_mip;
    uint32_t dst_layer;
    DXGI_FORMAT format;
} LnvD12ResolveItem_;

typedef struct LnvD12FrameSlot_ {
    ID3D12CommandAllocator *cmd_alloc;
    uint64_t frame;
    uint32_t ring_cursor;
} LnvD12FrameSlot_;

typedef struct LnvD12_ {
    LnvContext *ctx;
    const LnvAllocator *allocator;
    HMODULE d3d12_dll;
    LnvD12PfnCreateDevice_ pfn_create_device;
    LnvD12PfnSerializeRootSig_ pfn_serialize_rs;
    LnvD12PfnGetDebugInterface_ pfn_get_debug;

    IDXGIFactory4 *factory;
    IDXGIAdapter1 *adapter;
    ID3D12Device *device;
    ID3D12CommandQueue *queue;
    LnvD12Allocator_ *ma;
    ID3D12GraphicsCommandList *cmd_list;      /* owned when !imported; borrowed host_cmd_list while executing when imported */
    ID3D12GraphicsCommandList *host_cmd_list; /* borrowed host command list for open frame in imported mode */
    ID3D12CommandSignature *sig_draw;
    ID3D12CommandSignature *sig_draw_indexed;
    ID3D12CommandSignature *sig_dispatch;
    LnvD12FrameSlot_ frame_slots[LNV_GPU_MAX_FRAMES_IN_FLIGHT];
    uint32_t frames_in_flight;
    bool imported;
    UINT node_mask;
    uint64_t import_ts_freq;

    ID3D12Fence *frame_fence;
    HANDLE frame_fence_event;
    ID3D12Fence *idle_fence;
    HANDLE idle_fence_event;
    uint64_t idle_fence_value;
    uint64_t completed;
    uint64_t signaled_frame;
    uint64_t current_frame;

    /* CPU-only descriptor pools (RTV, DSV, static texture SRVs + null descriptors) */
    LnvD12CpuDescPool_ rtv_pool;
    LnvD12CpuDescPool_ dsv_pool;
    LnvD12CpuDescPool_ srv_pool;
    uint32_t null_cbv_slot, null_srv_slot, null_uav_slot;
    D3D12_CPU_DESCRIPTOR_HANDLE null_cbv, null_srv, null_uav;

    /* Shader-visible CBV/SRV/UAV frame ring heap (ADR-0019 §4.2) */
    ID3D12DescriptorHeap *gpu_cbv_heap;
    D3D12_CPU_DESCRIPTOR_HANDLE gpu_cbv_cpu_start;
    D3D12_GPU_DESCRIPTOR_HANDLE gpu_cbv_gpu_start;
    UINT cbv_stride;
    uint32_t ring_slice_cap;
    bool ring_grow_needed;
    /* Active CBV heap for current command list (main ring or frame overflow heap) */
    ID3D12DescriptorHeap *active_cbv_heap;
    D3D12_CPU_DESCRIPTOR_HANDLE active_cbv_cpu;
    D3D12_GPU_DESCRIPTOR_HANDLE active_cbv_gpu;
    uint32_t active_cbv_base;
    uint32_t active_cbv_cap;
    uint32_t active_cbv_cursor;
    bool using_overflow_heap;

    /* Global deduplicated shader-visible Sampler heap (2048 hard cap, ADR-0019 §4.2) */
    ID3D12DescriptorHeap *gpu_sampler_heap;
    D3D12_CPU_DESCRIPTOR_HANDLE gpu_sampler_cpu_start;
    D3D12_GPU_DESCRIPTOR_HANDLE gpu_sampler_gpu_start;
    UINT sampler_stride;
    LnvD12SamplerSlot_ *sampler_slots;
    uint16_t *sampler_ht;
    uint16_t *sampler_free;
    uint32_t sampler_used;
    uint32_t sampler_count;
    uint32_t sampler_free_count;
    uint32_t sampler_tombstones;

    /* Root signature cache (ADR-0019 §4.3) */
    LnvD12RsCacheEntry_ *rs_cache;
    size_t rs_cache_count, rs_cache_cap;

    LnvGpuCaps caps;
    uint32_t create_flags;
    bool tearing;

    /* GPU timing (RFC-0005) */
    uint64_t timestamp_freq;
    ID3D12QueryHeap *timing_heap;
    ID3D12Resource *timing_rb;
    LnvD12Allocation_ *timing_rb_alloc;
    uint32_t timing_count;
    bool timing_need_begin_ts;
    uint64_t timing_active_frame;
    uint64_t timing_resolved_frame[LNV_GPU_MAX_FRAMES_IN_FLIGHT];

    /* Pending initial-data staging uploads & completed-frame retirements */
    LnvD12InitItem_ *inits;
    size_t init_count, init_cap;
    LnvD12DeferredStaging_ *staging;
    size_t staging_count, staging_cap;
    LnvD12DeferredDesc_ *deferred_descs;
    size_t deferred_desc_count, deferred_desc_cap;
    LnvD12DeferredHeap_ *deferred_heaps;
    size_t deferred_heap_count, deferred_heap_cap;

    /* Active execution state during command recording */
    bool heaps_bound;
    const LnvD12Pipeline_ *pipeline;
    ID3D12RootSignature *root_sig_bound;
    const LnvD12ComputePipeline_ *compute_pipeline;
    ID3D12RootSignature *compute_root_sig_bound;
    bool uav_written_in_pass;
    LnvD12Buffer_ *vb[LNV_GPU_MAX_VERTEX_BUFFERS];
    uint64_t vb_offset[LNV_GPU_MAX_VERTEX_BUFFERS];
    bool vb_dirty;
    LnvD12Buffer_ *ib_buf;
    uint64_t ib_offset;
    LnvGpuIndexFormat ib_format;
    bool ib_dirty;
    LnvD12Group_ groups[LNV_GPU_MAX_BIND_GROUPS];
    uint32_t group_dirty;
    LnvD12Texture_ *pass_depth_tex;
    bool pass_depth_read_only;
    LnvD12ResolveItem_ pass_resolves[LNV_GPU_MAX_COLOR_TARGETS];
    uint32_t pass_resolve_count;
    LnvD12Texture_ **touched_imports;
    size_t touched_import_count, touched_import_cap;
    LnvD12UndoEntry_ *undo_log;
    size_t undo_count, undo_cap;
    bool recording_execute;
    bool undo_timing_need_begin_ts;

    /* Active barrier batch during command recording */
    D3D12_RESOURCE_BARRIER barriers[LNV_D12_BARRIER_BATCH];
    uint32_t barrier_count;
} LnvD12_;

static LnvD12_ *lnv_d12_(void *self) { return (LnvD12_ *)self; }

static LnvResult lnv_d12_fail_(const LnvD12_ *d, LnvResult r, const char *what, HRESULT hr)
{
    return lnv_gpu_init_fail_(d->ctx, r, "D3D12 %s failed (HRESULT 0x%08lX)", what, (unsigned long)hr);
}

static LnvResult lnv_d12_result_(const LnvD12_ *d, HRESULT hr, const char *what)
{
    if (SUCCEEDED(hr)) return LNV_OK;
    if (hr == E_OUTOFMEMORY) return lnv_d12_fail_(d, LNV_ERR_OUT_OF_MEMORY, what, hr);
    if (hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET || hr == DXGI_ERROR_DEVICE_HUNG) {
        return lnv_d12_fail_(d, LNV_ERR_DEVICE_LOST, what, hr);
    }
    if (hr == E_INVALIDARG) return lnv_d12_fail_(d, LNV_ERR_INVALID_ARGUMENT, what, hr);
    return lnv_d12_fail_(d, LNV_ERR_IO, what, hr);
}

static bool lnv_d12_removed_(const LnvD12_ *d)
{
    if (d->device == NULL) return true;
    return FAILED(LNV_D12_COM0(d->device, GetDeviceRemovedReason));
}

static void lnv_d12_set_obj_name_(ID3D12Object *obj, const char *name)
{
    WCHAR wide[LNV_GPU_DEBUG_NAME_MAX];
    int n;
    if (obj == NULL || name == NULL || name[0] == '\0') return;
    n = MultiByteToWideChar(CP_UTF8, 0, name, -1, wide, (int)(sizeof(wide) / sizeof(wide[0])));
    if (n > 0) {
        wide[(sizeof(wide) / sizeof(wide[0])) - 1u] = L'\0';
        (void)LNV_D12_COM(obj, SetName, wide);
    }
}

/* ==== Formats =============================================================================== */

static DXGI_FORMAT lnv_d12_format_(LnvGpuFormat f)
{
    switch (f) {
    case LNV_GPU_FORMAT_R8_UNORM: return DXGI_FORMAT_R8_UNORM;
    case LNV_GPU_FORMAT_RG8_UNORM: return DXGI_FORMAT_R8G8_UNORM;
    case LNV_GPU_FORMAT_RGBA8_UNORM: return DXGI_FORMAT_R8G8B8A8_UNORM;
    case LNV_GPU_FORMAT_RGBA8_UNORM_SRGB: return DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
    case LNV_GPU_FORMAT_BGRA8_UNORM: return DXGI_FORMAT_B8G8R8A8_UNORM;
    case LNV_GPU_FORMAT_BGRA8_UNORM_SRGB: return DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
    case LNV_GPU_FORMAT_R16_FLOAT: return DXGI_FORMAT_R16_FLOAT;
    case LNV_GPU_FORMAT_RG16_FLOAT: return DXGI_FORMAT_R16G16_FLOAT;
    case LNV_GPU_FORMAT_RGBA16_FLOAT: return DXGI_FORMAT_R16G16B16A16_FLOAT;
    case LNV_GPU_FORMAT_R32_FLOAT: return DXGI_FORMAT_R32_FLOAT;
    case LNV_GPU_FORMAT_RG32_FLOAT: return DXGI_FORMAT_R32G32_FLOAT;
    case LNV_GPU_FORMAT_RGBA32_FLOAT: return DXGI_FORMAT_R32G32B32A32_FLOAT;
    case LNV_GPU_FORMAT_R32_UINT: return DXGI_FORMAT_R32_UINT;
    case LNV_GPU_FORMAT_R16_UNORM: return DXGI_FORMAT_R16_UNORM;
    case LNV_GPU_FORMAT_RG16_UNORM: return DXGI_FORMAT_R16G16_UNORM;
    case LNV_GPU_FORMAT_D16_UNORM: return DXGI_FORMAT_D16_UNORM;
    case LNV_GPU_FORMAT_D24_UNORM_S8_UINT: return DXGI_FORMAT_D24_UNORM_S8_UINT;
    case LNV_GPU_FORMAT_D32_FLOAT: return DXGI_FORMAT_D32_FLOAT;
    case LNV_GPU_FORMAT_D32_FLOAT_S8_UINT: return DXGI_FORMAT_D32_FLOAT_S8X24_UINT;
    default: return DXGI_FORMAT_UNKNOWN;
    }
}

static DXGI_FORMAT lnv_d12_depth_typeless_(LnvGpuFormat f)
{
    switch (f) {
    case LNV_GPU_FORMAT_D16_UNORM: return DXGI_FORMAT_R16_TYPELESS;
    case LNV_GPU_FORMAT_D24_UNORM_S8_UINT: return DXGI_FORMAT_R24G8_TYPELESS;
    case LNV_GPU_FORMAT_D32_FLOAT: return DXGI_FORMAT_R32_TYPELESS;
    case LNV_GPU_FORMAT_D32_FLOAT_S8_UINT: return DXGI_FORMAT_R32G8X24_TYPELESS;
    default: return DXGI_FORMAT_UNKNOWN;
    }
}

static DXGI_FORMAT lnv_d12_depth_srv_(LnvGpuFormat f)
{
    switch (f) {
    case LNV_GPU_FORMAT_D16_UNORM: return DXGI_FORMAT_R16_UNORM;
    case LNV_GPU_FORMAT_D24_UNORM_S8_UINT: return DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
    case LNV_GPU_FORMAT_D32_FLOAT: return DXGI_FORMAT_R32_FLOAT;
    case LNV_GPU_FORMAT_D32_FLOAT_S8_UINT: return DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS;
    default: return DXGI_FORMAT_UNKNOWN;
    }
}

static DXGI_FORMAT lnv_d12_copy_format_(LnvGpuFormat f)
{
    return lnv_gpu_format_is_depth_(f) ? lnv_d12_depth_srv_(f) : lnv_d12_format_(f);
}

static uint32_t lnv_d12_plane_count_(ID3D12Device *dev, DXGI_FORMAT fmt)
{
    D3D12_FEATURE_DATA_FORMAT_INFO fi;
    memset(&fi, 0, sizeof(fi));
    fi.Format = fmt;
    if (SUCCEEDED(LNV_D12_COM(dev, CheckFeatureSupport, D3D12_FEATURE_FORMAT_INFO, &fi, (UINT)sizeof(fi))) &&
        fi.PlaneCount > 0u) {
        return (uint32_t)fi.PlaneCount;
    }
    return 1u;
}

/* ==== CPU descriptor pool (RTV / DSV) ======================================================= */

static void lnv_d12_desc_pool_init_(LnvD12CpuDescPool_ *p, ID3D12Device *dev, D3D12_DESCRIPTOR_HEAP_TYPE type,
                                    uint32_t block_size)
{
    memset(p, 0, sizeof(*p));
    p->type = type;
    p->stride = LNV_D12_COM(dev, GetDescriptorHandleIncrementSize, type);
    p->block_size = block_size;
}

static void lnv_d12_desc_pool_destroy_(LnvD12_ *d, LnvD12CpuDescPool_ *p)
{
    uint32_t i;
    for (i = 0u; i < p->block_count; ++i) {
        LnvD12CpuDescBlock_ *b = &p->blocks[i];
        LNV_D12_RELEASE(b->heap);
        if (b->free_list != NULL) {
            size_t bytes = 0;
            (void)lnv_mul_overflow_size((size_t)b->capacity, sizeof(uint32_t), &bytes);
            lnv_free(d->allocator, b->free_list, bytes, LNV_ALIGNOF(uint32_t));
            b->free_list = NULL;
        }
    }
    if (p->blocks != NULL) {
        size_t bytes = 0;
        (void)lnv_mul_overflow_size((size_t)p->block_cap, sizeof(LnvD12CpuDescBlock_), &bytes);
        lnv_free(d->allocator, p->blocks, bytes, LNV_ALIGNOF(LnvD12CpuDescBlock_));
        p->blocks = NULL;
    }
    p->block_count = 0u;
    p->block_cap = 0u;
}

static LnvResult lnv_d12_desc_pool_grow_(LnvD12_ *d, LnvD12CpuDescPool_ *p)
{
    D3D12_DESCRIPTOR_HEAP_DESC hd;
    ID3D12DescriptorHeap *heap = NULL;
    uint32_t *fl = NULL;
    size_t fl_bytes = 0;
    HRESULT hr;
    if (p->block_count == p->block_cap) {
        uint32_t next_cap = p->block_cap != 0u ? p->block_cap * 2u : 4u;
        size_t old_bytes = 0, new_bytes = 0;
        LnvD12CpuDescBlock_ *nb;
        if (next_cap < p->block_cap || lnv_mul_overflow_size((size_t)p->block_cap, sizeof(LnvD12CpuDescBlock_), &old_bytes) ||
            lnv_mul_overflow_size((size_t)next_cap, sizeof(LnvD12CpuDescBlock_), &new_bytes)) {
            return lnv_context_fail(d->ctx, LNV_ERR_OUT_OF_MEMORY, "D3D12: descriptor pool overflow");
        }
        nb = (LnvD12CpuDescBlock_ *)lnv_realloc(d->allocator, p->blocks, old_bytes, new_bytes,
                                                LNV_ALIGNOF(LnvD12CpuDescBlock_));
        if (nb == NULL) return lnv_context_fail(d->ctx, LNV_ERR_OUT_OF_MEMORY, "D3D12: out of memory");
        p->blocks = nb;
        p->block_cap = next_cap;
    }
    if (lnv_mul_overflow_size((size_t)p->block_size, sizeof(uint32_t), &fl_bytes)) {
        return lnv_context_fail(d->ctx, LNV_ERR_OUT_OF_MEMORY, "D3D12: descriptor pool overflow");
    }
    fl = (uint32_t *)lnv_alloc(d->allocator, fl_bytes, LNV_ALIGNOF(uint32_t));
    if (fl == NULL) return lnv_context_fail(d->ctx, LNV_ERR_OUT_OF_MEMORY, "D3D12: out of memory");
    memset(&hd, 0, sizeof(hd));
    hd.Type = p->type;
    hd.NumDescriptors = p->block_size;
    hd.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_NONE;
    hr = LNV_D12_COM(d->device, CreateDescriptorHeap, &hd, LNV_D12_REF(IID_ID3D12DescriptorHeap), (void **)&heap);
    if (FAILED(hr) || heap == NULL) {
        lnv_free(d->allocator, fl, fl_bytes, LNV_ALIGNOF(uint32_t));
        return lnv_d12_result_(d, FAILED(hr) ? hr : E_FAIL, "CreateDescriptorHeap");
    }
    {
        LnvD12CpuDescBlock_ *b = &p->blocks[p->block_count++];
        memset(b, 0, sizeof(*b));
        b->heap = heap;
        b->base = lnv_d12_heap_cpu_start_(heap);
        b->capacity = p->block_size;
        b->free_list = fl;
    }
    return LNV_OK;
}

static LnvResult lnv_d12_desc_pool_alloc_(LnvD12_ *d, LnvD12CpuDescPool_ *p, uint32_t *out_slot,
                                          D3D12_CPU_DESCRIPTOR_HANDLE *out_handle)
{
    uint32_t bi;
    LnvResult r;
    for (bi = 0u; bi < p->block_count; ++bi) {
        LnvD12CpuDescBlock_ *b = &p->blocks[bi];
        if (b->free_count > 0u) {
            uint32_t local = b->free_list[--b->free_count];
            *out_slot = bi * p->block_size + local;
            out_handle->ptr = b->base.ptr + (SIZE_T)local * (SIZE_T)p->stride;
            return LNV_OK;
        }
        if (b->used < b->capacity) {
            uint32_t local = b->used++;
            *out_slot = bi * p->block_size + local;
            out_handle->ptr = b->base.ptr + (SIZE_T)local * (SIZE_T)p->stride;
            return LNV_OK;
        }
    }
    r = lnv_d12_desc_pool_grow_(d, p);
    if (r != LNV_OK) return r;
    {
        uint32_t bi_new = p->block_count - 1u;
        LnvD12CpuDescBlock_ *b = &p->blocks[bi_new];
        uint32_t local = b->used++;
        *out_slot = bi_new * p->block_size + local;
        out_handle->ptr = b->base.ptr + (SIZE_T)local * (SIZE_T)p->stride;
    }
    return LNV_OK;
}

static void lnv_d12_desc_pool_free_(LnvD12CpuDescPool_ *p, uint32_t slot)
{
    uint32_t bi, local;
    LnvD12CpuDescBlock_ *b;
    if (slot == LNV_D12_DESC_NONE || p->block_size == 0u) return;
    bi = slot / p->block_size;
    local = slot % p->block_size;
    if (bi >= p->block_count) return;
    b = &p->blocks[bi];
    if (b->free_count < b->capacity) {
        b->free_list[b->free_count++] = local;
    }
}

/* ==== Internal staging & transient descriptor retirement ==================================== */

static LnvResult lnv_d12_reserve_staging_(LnvD12_ *d, size_t extra)
{
    size_t need;
    if (extra == 0u) return LNV_OK;
    if (lnv_add_overflow_size(d->staging_count, extra, &need)) return LNV_ERR_OUT_OF_MEMORY;
    if (need <= d->staging_cap) return LNV_OK;
    {
        size_t next_cap = d->staging_cap != 0u ? d->staging_cap : 16u;
        size_t old_bytes = 0, new_bytes = 0;
        LnvD12DeferredStaging_ *ns;
        while (next_cap < need) {
            if (next_cap > SIZE_MAX / 2u) { next_cap = need; break; }
            next_cap *= 2u;
        }
        if (lnv_mul_overflow_size(d->staging_cap, sizeof(LnvD12DeferredStaging_), &old_bytes) ||
            lnv_mul_overflow_size(next_cap, sizeof(LnvD12DeferredStaging_), &new_bytes)) {
            return LNV_ERR_OUT_OF_MEMORY;
        }
        ns = (LnvD12DeferredStaging_ *)lnv_realloc(d->allocator, d->staging, old_bytes, new_bytes,
                                                   LNV_ALIGNOF(LnvD12DeferredStaging_));
        if (ns == NULL) return LNV_ERR_OUT_OF_MEMORY;
        d->staging = ns;
        d->staging_cap = next_cap;
    }
    return LNV_OK;
}

static LnvResult lnv_d12_defer_staging_(LnvD12_ *d, uint64_t frame, ID3D12Resource *res, LnvD12Allocation_ *alloc)
{
    if (res == NULL && alloc == NULL) return LNV_OK;
    if (lnv_d12_reserve_staging_(d, 1u) != LNV_OK) {
        lnv_d12_ma_free_resource_(alloc, res);
        return LNV_ERR_OUT_OF_MEMORY;
    }
    d->staging[d->staging_count].frame = frame;
    d->staging[d->staging_count].resource = res;
    d->staging[d->staging_count].allocation = alloc;
    d->staging_count++;
    return LNV_OK;
}

static LnvResult lnv_d12_defer_desc_(LnvD12_ *d, uint64_t frame, bool is_dsv, uint32_t slot)
{
    if (slot == LNV_D12_DESC_NONE) return LNV_OK;
    if (d->deferred_desc_count == d->deferred_desc_cap) {
        size_t next_cap = d->deferred_desc_cap != 0u ? d->deferred_desc_cap * 2u : 16u;
        size_t old_bytes = 0, new_bytes = 0;
        LnvD12DeferredDesc_ *nd;
        if (next_cap < d->deferred_desc_cap ||
            lnv_mul_overflow_size(d->deferred_desc_cap, sizeof(LnvD12DeferredDesc_), &old_bytes) ||
            lnv_mul_overflow_size(next_cap, sizeof(LnvD12DeferredDesc_), &new_bytes)) {
            return LNV_ERR_OUT_OF_MEMORY;
        }
        nd = (LnvD12DeferredDesc_ *)lnv_realloc(d->allocator, d->deferred_descs, old_bytes, new_bytes,
                                                LNV_ALIGNOF(LnvD12DeferredDesc_));
        if (nd == NULL) return LNV_ERR_OUT_OF_MEMORY;
        d->deferred_descs = nd;
        d->deferred_desc_cap = next_cap;
    }
    d->deferred_descs[d->deferred_desc_count].frame = frame;
    d->deferred_descs[d->deferred_desc_count].is_dsv = is_dsv;
    d->deferred_descs[d->deferred_desc_count].slot = slot;
    d->deferred_desc_count++;
    return LNV_OK;
}

static LnvResult lnv_d12_reserve_deferred_heaps_(LnvD12_ *d, size_t extra)
{
    size_t need;
    if (extra == 0u) return LNV_OK;
    if (lnv_add_overflow_size(d->deferred_heap_count, extra, &need)) return LNV_ERR_OUT_OF_MEMORY;
    if (need <= d->deferred_heap_cap) return LNV_OK;
    {
        size_t next_cap = d->deferred_heap_cap != 0u ? d->deferred_heap_cap : 8u;
        size_t old_bytes = 0, new_bytes = 0;
        LnvD12DeferredHeap_ *nh;
        while (next_cap < need) {
            if (next_cap > SIZE_MAX / 2u) { next_cap = need; break; }
            next_cap *= 2u;
        }
        if (lnv_mul_overflow_size(d->deferred_heap_cap, sizeof(LnvD12DeferredHeap_), &old_bytes) ||
            lnv_mul_overflow_size(next_cap, sizeof(LnvD12DeferredHeap_), &new_bytes)) {
            return LNV_ERR_OUT_OF_MEMORY;
        }
        nh = (LnvD12DeferredHeap_ *)lnv_realloc(d->allocator, d->deferred_heaps, old_bytes, new_bytes,
                                                LNV_ALIGNOF(LnvD12DeferredHeap_));
        if (nh == NULL) return LNV_ERR_OUT_OF_MEMORY;
        d->deferred_heaps = nh;
        d->deferred_heap_cap = next_cap;
    }
    return LNV_OK;
}

static LnvResult lnv_d12_defer_heap_(LnvD12_ *d, uint64_t frame, ID3D12DescriptorHeap *heap)
{
    if (heap == NULL) return LNV_OK;
    if (lnv_d12_reserve_deferred_heaps_(d, 1u) != LNV_OK) {
        LNV_D12_RELEASE(heap);
        return LNV_ERR_OUT_OF_MEMORY;
    }
    d->deferred_heaps[d->deferred_heap_count].frame = frame;
    d->deferred_heaps[d->deferred_heap_count].heap = heap;
    d->deferred_heap_count++;
    return LNV_OK;
}

static void lnv_d12_reclaim_internal_(LnvD12_ *d, uint64_t completed)
{
    size_t i, keep = 0u;
    for (i = 0u; i < d->staging_count; ++i) {
        if (d->staging[i].frame <= completed) {
            lnv_d12_ma_free_resource_(d->staging[i].allocation, d->staging[i].resource);
        } else {
            if (keep != i) d->staging[keep] = d->staging[i];
            keep++;
        }
    }
    d->staging_count = keep;

    keep = 0u;
    for (i = 0u; i < d->deferred_desc_count; ++i) {
        if (d->deferred_descs[i].frame <= completed) {
            if (d->deferred_descs[i].is_dsv) lnv_d12_desc_pool_free_(&d->dsv_pool, d->deferred_descs[i].slot);
            else lnv_d12_desc_pool_free_(&d->rtv_pool, d->deferred_descs[i].slot);
        } else {
            if (keep != i) d->deferred_descs[keep] = d->deferred_descs[i];
            keep++;
        }
    }
    d->deferred_desc_count = keep;

    keep = 0u;
    for (i = 0u; i < d->deferred_heap_count; ++i) {
        if (d->deferred_heaps[i].frame <= completed) {
            LNV_D12_RELEASE(d->deferred_heaps[i].heap);
        } else {
            if (keep != i) d->deferred_heaps[keep] = d->deferred_heaps[i];
            keep++;
        }
    }
    d->deferred_heap_count = keep;
}

static LnvResult lnv_d12_push_init_(LnvD12_ *d, bool is_texture, void *object)
{
    if (d->init_count == d->init_cap) {
        size_t next_cap = d->init_cap != 0u ? d->init_cap * 2u : 16u;
        size_t old_bytes = 0, new_bytes = 0;
        LnvD12InitItem_ *ni;
        if (next_cap < d->init_cap || lnv_mul_overflow_size(d->init_cap, sizeof(LnvD12InitItem_), &old_bytes) ||
            lnv_mul_overflow_size(next_cap, sizeof(LnvD12InitItem_), &new_bytes)) {
            return LNV_ERR_OUT_OF_MEMORY;
        }
        ni = (LnvD12InitItem_ *)lnv_realloc(d->allocator, d->inits, old_bytes, new_bytes, LNV_ALIGNOF(LnvD12InitItem_));
        if (ni == NULL) return LNV_ERR_OUT_OF_MEMORY;
        d->inits = ni;
        d->init_cap = next_cap;
    }
    d->inits[d->init_count].is_texture = is_texture;
    d->inits[d->init_count].object = object;
    d->init_count++;
    return LNV_OK;
}

static void lnv_d12_cancel_init_(LnvD12_ *d, void *object)
{
    size_t i;
    for (i = 0u; i < d->init_count; ++i) {
        if (d->inits[i].object == object) {
            d->inits[i] = d->inits[--d->init_count];
            return;
        }
    }
}

/* ==== Frame synchronization & command list recording ======================================== */

static uint64_t lnv_d12_completed_frame(void *self)
{
    LnvD12_ *d = lnv_d12_(self);
    UINT64 v;
    if (d->frame_fence == NULL) return d->completed;
    v = LNV_D12_COM0(d->frame_fence, GetCompletedValue);
    if (v == UINT64_MAX) return d->completed; /* device removed */
    if (v > d->completed) {
        d->completed = (uint64_t)v;
        lnv_d12_reclaim_internal_(d, d->completed);
    }
    return d->completed;
}

static LnvResult lnv_d12_wait_frame(void *self, uint64_t frame)
{
    LnvD12_ *d = lnv_d12_(self);
    uint64_t target;
    if (d->frame_fence == NULL || d->frame_fence_event == NULL) return LNV_OK;
    target = frame <= d->signaled_frame ? frame : d->signaled_frame;
    for (;;) {
        HRESULT hr;
        DWORD wr;
        if (lnv_d12_removed_(d)) {
            return lnv_context_fail(d->ctx, LNV_ERR_DEVICE_LOST, "D3D12: the device was removed while waiting");
        }
        if (lnv_d12_completed_frame(d) >= target) return LNV_OK;
        if (lnv_d12_removed_(d)) {
            return lnv_context_fail(d->ctx, LNV_ERR_DEVICE_LOST, "D3D12: the device was removed while waiting");
        }
        (void)ResetEvent(d->frame_fence_event);
        hr = LNV_D12_COM(d->frame_fence, SetEventOnCompletion, target, d->frame_fence_event);
        if (FAILED(hr)) return lnv_d12_result_(d, hr, "ID3D12Fence::SetEventOnCompletion");
        wr = WaitForSingleObject(d->frame_fence_event, 1000u);
        if (wr == WAIT_OBJECT_0 || wr == WAIT_TIMEOUT) {
            if (lnv_d12_removed_(d)) {
                return lnv_context_fail(d->ctx, LNV_ERR_DEVICE_LOST, "D3D12: the device was removed while waiting");
            }
            if (lnv_d12_completed_frame(d) >= target) return LNV_OK;
        } else {
            return lnv_context_fail(d->ctx, LNV_ERR_IO, "D3D12: WaitForSingleObject on frame fence failed");
        }
    }
}

static LnvResult lnv_d12_wait_idle_(LnvD12_ *d)
{
    uint64_t val;
    HRESULT hr;
    if (d->queue == NULL || d->idle_fence == NULL || d->idle_fence_event == NULL) return LNV_OK;
    if (lnv_d12_removed_(d)) return LNV_ERR_DEVICE_LOST;
    val = ++d->idle_fence_value;
    hr = LNV_D12_COM(d->queue, Signal, d->idle_fence, val);
    if (FAILED(hr)) return lnv_d12_result_(d, hr, "ID3D12CommandQueue::Signal (idle)");
    for (;;) {
        UINT64 cv;
        DWORD wr;
        if (lnv_d12_removed_(d)) {
            return lnv_context_fail(d->ctx, LNV_ERR_DEVICE_LOST, "D3D12: the device was removed while waiting idle");
        }
        cv = LNV_D12_COM0(d->idle_fence, GetCompletedValue);
        if (cv == UINT64_MAX) {
            return lnv_context_fail(d->ctx, LNV_ERR_DEVICE_LOST, "D3D12: idle fence signaled device removal");
        }
        if (cv >= val) return LNV_OK;
        (void)ResetEvent(d->idle_fence_event);
        hr = LNV_D12_COM(d->idle_fence, SetEventOnCompletion, val, d->idle_fence_event);
        if (FAILED(hr)) return lnv_d12_result_(d, hr, "ID3D12Fence::SetEventOnCompletion (idle)");
        wr = WaitForSingleObject(d->idle_fence_event, 1000u);
        if (wr == WAIT_OBJECT_0 || wr == WAIT_TIMEOUT) {
            if (lnv_d12_removed_(d)) {
                return lnv_context_fail(d->ctx, LNV_ERR_DEVICE_LOST, "D3D12: the device was removed while waiting idle");
            }
            cv = LNV_D12_COM0(d->idle_fence, GetCompletedValue);
            if (cv == UINT64_MAX) {
                return lnv_context_fail(d->ctx, LNV_ERR_DEVICE_LOST, "D3D12: idle fence signaled device removal");
            }
            if (cv >= val) return LNV_OK;
        } else {
            return lnv_context_fail(d->ctx, LNV_ERR_IO, "D3D12: WaitForSingleObject on idle fence failed");
        }
    }
}

static LnvResult lnv_d12_ring_maybe_grow_(LnvD12_ *d)
{
    uint32_t next_slice;
    D3D12_DESCRIPTOR_HEAP_DESC hd;
    ID3D12DescriptorHeap *nh = NULL;
    HRESULT hr;
    if (!d->ring_grow_needed) return LNV_OK;
    d->ring_grow_needed = false;
    next_slice = d->ring_slice_cap * 2u;
    if (next_slice < d->ring_slice_cap || next_slice > LNV_D12_RING_MAX_TOTAL / d->frames_in_flight) {
        next_slice = LNV_D12_RING_MAX_TOTAL / d->frames_in_flight;
    }
    if (next_slice <= d->ring_slice_cap) return LNV_OK;
    memset(&hd, 0, sizeof(hd));
    hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    hd.NumDescriptors = next_slice * d->frames_in_flight;
    hd.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    hd.NodeMask = d->node_mask;
    hr = LNV_D12_COM(d->device, CreateDescriptorHeap, &hd, LNV_D12_REF(IID_ID3D12DescriptorHeap), (void **)&nh);
    if (FAILED(hr) || nh == NULL) return LNV_OK; /* keep current heap if growth OOMs */
    if (d->gpu_cbv_heap != NULL) {
        uint64_t retire_f = d->imported ? (d->current_frame > 0u ? d->current_frame - 1u : 0u) : d->signaled_frame;
        /* Reserve slot BEFORE replacing the live heap so OOM never releases an in-flight heap (30#7 / 39#4). */
        if (lnv_d12_reserve_deferred_heaps_(d, 1u) != LNV_OK) {
            LNV_D12_RELEASE(nh);
            return LNV_OK;
        }
        (void)lnv_d12_defer_heap_(d, retire_f, d->gpu_cbv_heap);
    }
    d->gpu_cbv_heap = nh;
    d->gpu_cbv_cpu_start = lnv_d12_heap_cpu_start_(nh);
    d->gpu_cbv_gpu_start = lnv_d12_heap_gpu_start_(nh);
    d->ring_slice_cap = next_slice;
    return LNV_OK;
}

static LnvResult lnv_d12_open_list_(LnvD12_ *d, uint64_t frame)
{
    uint32_t slot_idx = (uint32_t)(frame % d->frames_in_flight);
    LnvD12FrameSlot_ *slot = &d->frame_slots[slot_idx];
    HRESULT hr;
    if (d->imported) {
        if (d->host_cmd_list == NULL) {
            return lnv_context_fail(d->ctx, LNV_ERR_PRECONDITION,
                                    "D3D12: call lnv_gpu_d3d12_set_command_list before lnv_gpu_submit on an imported device");
        }
        if (slot->frame != frame) {
            /* The common layer already required host completion for frame - frames_in_flight before begin_frame. */
            if (slot->frame != 0u) lnv_d12_reclaim_internal_(d, slot->frame);
            (void)lnv_d12_ring_maybe_grow_(d);
            slot->frame = frame;
            slot->ring_cursor = 0u;
        }
        d->cmd_list = d->host_cmd_list;
    } else {
        if (slot->frame != frame) {
            if (slot->frame > d->completed) {
                LnvResult r = lnv_d12_wait_frame(d, slot->frame);
                if (r != LNV_OK) return r;
            }
            (void)lnv_d12_ring_maybe_grow_(d);
            hr = LNV_D12_COM0(slot->cmd_alloc, Reset);
            if (FAILED(hr)) return lnv_d12_result_(d, hr, "ID3D12CommandAllocator::Reset");
            slot->frame = frame;
            slot->ring_cursor = 0u;
        }
        hr = LNV_D12_COM(d->cmd_list, Reset, slot->cmd_alloc, NULL);
        if (FAILED(hr)) return lnv_d12_result_(d, hr, "ID3D12GraphicsCommandList::Reset");
    }
    d->barrier_count = 0u;
    d->heaps_bound = false;
    d->using_overflow_heap = false;
    d->active_cbv_heap = d->gpu_cbv_heap;
    d->active_cbv_cpu = d->gpu_cbv_cpu_start;
    d->active_cbv_gpu = d->gpu_cbv_gpu_start;
    d->active_cbv_base = slot_idx * d->ring_slice_cap;
    d->active_cbv_cap = d->ring_slice_cap;
    d->active_cbv_cursor = slot->ring_cursor;
    d->pipeline = NULL;
    d->root_sig_bound = NULL;
    d->compute_pipeline = NULL;
    d->compute_root_sig_bound = NULL;
    d->uav_written_in_pass = false;
    d->vb_dirty = false;
    d->ib_buf = NULL;
    d->ib_dirty = false;
    d->group_dirty = 0xFu;
    d->pass_depth_tex = NULL;
    d->pass_depth_read_only = false;
    d->pass_resolve_count = 0u;
    d->touched_import_count = 0u;
    return LNV_OK;
}

static void lnv_d12_restore_imports_(LnvD12_ *d);

static void lnv_d12_undo_rollback_(LnvD12_ *d);

static LnvResult lnv_d12_submit_list_(LnvD12_ *d)
{
    ID3D12CommandList *lists[1];
    HRESULT hr;
    lnv_d12_restore_imports_(d);
    if (!d->using_overflow_heap && d->current_frame != 0u) {
        LnvD12FrameSlot_ *slot = &d->frame_slots[d->current_frame % d->frames_in_flight];
        if (slot->frame == d->current_frame) slot->ring_cursor = d->active_cbv_cursor;
    }
    d->recording_execute = false;
    if (d->imported) {
        /* Embedded contract (ADR-0019 §6.2): never Close or ExecuteCommandLists on the host's list. */
        d->cmd_list = NULL;
        d->undo_count = 0u;
        if (lnv_d12_removed_(d)) return lnv_context_fail(d->ctx, LNV_ERR_DEVICE_LOST, "D3D12: device removed on submit");
        return LNV_OK;
    }
    hr = LNV_D12_COM0(d->cmd_list, Close);
    if (FAILED(hr)) {
        lnv_d12_undo_rollback_(d);
        return lnv_d12_result_(d, hr, "ID3D12GraphicsCommandList::Close");
    }
    d->undo_count = 0u;
    lists[0] = (ID3D12CommandList *)d->cmd_list;
    LNV_D12_COM(d->queue, ExecuteCommandLists, 1u, lists);
    if (lnv_d12_removed_(d)) return lnv_context_fail(d->ctx, LNV_ERR_DEVICE_LOST, "D3D12: device removed on submit");
    return LNV_OK;
}

static void lnv_d12_abort_list_(LnvD12_ *d)
{
    d->recording_execute = false;
    if (d->imported) {
        /* Embedded mode (30#5): barriers were already recorded onto the host command list, so do NOT roll back CPU state. */
        lnv_d12_restore_imports_(d);
        d->cmd_list = NULL;
        d->undo_count = 0u;
    } else {
        size_t i;
        if (d->cmd_list != NULL) (void)LNV_D12_COM0(d->cmd_list, Close);
        for (i = 0u; i < d->touched_import_count; ++i) {
            d->touched_imports[i]->import_touched = false;
        }
        d->touched_import_count = 0u;
        lnv_d12_undo_rollback_(d);
    }
}

/* ==== Resource barriers & 3D subresource state tracking ===================================== */

static uint32_t lnv_d12_subresource_(const LnvD12Texture_ *t, uint32_t mip, uint32_t layer, uint32_t plane)
{
    uint32_t p = t->is_plane_import ? t->imported_plane : plane;
    return mip + (layer * t->mips) + (p * t->mips * t->layers);
}

static uint32_t lnv_d12_state_index_(const LnvD12Texture_ *t, uint32_t mip, uint32_t layer, uint32_t plane)
{
    uint32_t p = t->is_plane_import ? 0u : plane;
    return mip + (layer * t->mips) + (p * t->mips * t->layers);
}

static void lnv_d12_flush_barriers_(LnvD12_ *d)
{
    if (d->barrier_count == 0u) return;
    LNV_D12_COM(d->cmd_list, ResourceBarrier, d->barrier_count, d->barriers);
    d->barrier_count = 0u;
}

static void lnv_d12_push_transition_(LnvD12_ *d, ID3D12Resource *res, UINT sub, D3D12_RESOURCE_STATES before,
                                     D3D12_RESOURCE_STATES after)
{
    D3D12_RESOURCE_BARRIER *b;
    if (before == after) return;
    if (d->barrier_count == LNV_D12_BARRIER_BATCH) lnv_d12_flush_barriers_(d);
    b = &d->barriers[d->barrier_count++];
    memset(b, 0, sizeof(*b));
    b->Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b->Flags = D3D12_RESOURCE_BARRIER_FLAG_NONE;
    b->Transition.pResource = res;
    b->Transition.Subresource = sub;
    b->Transition.StateBefore = before;
    b->Transition.StateAfter = after;
}

static void lnv_d12_push_uav_barrier_(LnvD12_ *d, ID3D12Resource *res)
{
    D3D12_RESOURCE_BARRIER *b;
    if (d->barrier_count == LNV_D12_BARRIER_BATCH) lnv_d12_flush_barriers_(d);
    b = &d->barriers[d->barrier_count++];
    memset(b, 0, sizeof(*b));
    b->Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
    b->Flags = D3D12_RESOURCE_BARRIER_FLAG_NONE;
    b->UAV.pResource = res;
}

static LnvResult lnv_d12_undo_push_(LnvD12_ *d, LnvD12UndoKind_ kind, void *obj, uint32_t sub_idx, uint32_t old_val)
{
    if (d->imported || !d->recording_execute) return LNV_OK;
    if (d->undo_count == d->undo_cap) {
        size_t next_cap = d->undo_cap != 0u ? d->undo_cap * 2u : 64u;
        size_t old_b = 0, new_b = 0;
        LnvD12UndoEntry_ *nu;
        if (next_cap < d->undo_cap ||
            lnv_mul_overflow_size(d->undo_cap, sizeof(LnvD12UndoEntry_), &old_b) ||
            lnv_mul_overflow_size(next_cap, sizeof(LnvD12UndoEntry_), &new_b)) {
            return lnv_context_fail(d->ctx, LNV_ERR_OUT_OF_MEMORY, "D3D12: undo log overflow");
        }
        nu = (LnvD12UndoEntry_ *)lnv_realloc(d->allocator, d->undo_log, old_b, new_b, LNV_ALIGNOF(LnvD12UndoEntry_));
        if (nu == NULL) return lnv_context_fail(d->ctx, LNV_ERR_OUT_OF_MEMORY, "D3D12: out of memory");
        d->undo_log = nu;
        d->undo_cap = next_cap;
    }
    d->undo_log[d->undo_count].kind = kind;
    d->undo_log[d->undo_count].sub_idx = sub_idx;
    d->undo_log[d->undo_count].object = obj;
    d->undo_log[d->undo_count].old_val = old_val;
    d->undo_count++;
    return LNV_OK;
}

static void lnv_d12_undo_rollback_(LnvD12_ *d)
{
    while (d->undo_count > 0u) {
        const LnvD12UndoEntry_ *e = &d->undo_log[--d->undo_count];
        switch (e->kind) {
        case LNV_D12_UNDO_BUF_STATE:
            ((LnvD12Buffer_ *)e->object)->state = (D3D12_RESOURCE_STATES)e->old_val;
            break;
        case LNV_D12_UNDO_TEX_STATE: {
            LnvD12Texture_ *t = (LnvD12Texture_ *)e->object;
            if (e->sub_idx < t->subresource_count) t->states[e->sub_idx] = (D3D12_RESOURCE_STATES)e->old_val;
            break;
        }
        case LNV_D12_UNDO_TEX_INIT: {
            LnvD12Texture_ *t = (LnvD12Texture_ *)e->object;
            if (t->sub_needs_init != NULL && e->sub_idx < t->subresource_count) {
                t->sub_needs_init[e->sub_idx] = (uint8_t)e->old_val;
            }
            break;
        }
        default: break;
        }
    }
    d->timing_need_begin_ts = d->undo_timing_need_begin_ts;
}

static bool lnv_d12_tex_needs_init_(const LnvD12Texture_ *t, uint32_t sidx)
{
    return t->sub_needs_init != NULL && sidx < t->subresource_count && t->sub_needs_init[sidx] != 0u;
}

static LnvResult lnv_d12_tex_clear_init_(LnvD12_ *d, LnvD12Texture_ *t, uint32_t sidx)
{
    LnvResult r;
    if (!lnv_d12_tex_needs_init_(t, sidx)) return LNV_OK;
    r = lnv_d12_undo_push_(d, LNV_D12_UNDO_TEX_INIT, t, sidx, 1u);
    if (r != LNV_OK) return r;
    t->sub_needs_init[sidx] = 0u;
    return LNV_OK;
}

static LnvResult lnv_d12_touch_import_(LnvD12_ *d, LnvD12Texture_ *t)
{
    uint32_t i;
    if (!t->is_imported || t->import_touched) return LNV_OK;
    if (d->touched_import_count == d->touched_import_cap) {
        size_t next_cap = d->touched_import_cap != 0u ? d->touched_import_cap * 2u : 16u;
        size_t old_b = 0, new_b = 0;
        LnvD12Texture_ **nt;
        if (next_cap < d->touched_import_cap ||
            lnv_mul_overflow_size(d->touched_import_cap, sizeof(LnvD12Texture_ *), &old_b) ||
            lnv_mul_overflow_size(next_cap, sizeof(LnvD12Texture_ *), &new_b)) {
            return lnv_context_fail(d->ctx, LNV_ERR_OUT_OF_MEMORY, "D3D12: touched import table overflow");
        }
        nt = (LnvD12Texture_ **)lnv_realloc(d->allocator, d->touched_imports, old_b, new_b,
                                            LNV_ALIGNOF(LnvD12Texture_ *));
        if (nt == NULL) {
            return lnv_context_fail(d->ctx, LNV_ERR_OUT_OF_MEMORY, "D3D12: out of memory");
        }
        d->touched_imports = nt;
        d->touched_import_cap = next_cap;
    }
    /* Mutate state and import_touched only after the tracking slot is guaranteed (30#8 / 39#5). */
    for (i = 0u; i < t->subresource_count; ++i) t->states[i] = t->import_initial;
    t->import_touched = true;
    d->touched_imports[d->touched_import_count++] = t;
    return LNV_OK;
}

static LnvResult lnv_d12_transition_buffer_(LnvD12_ *d, LnvD12Buffer_ *b, D3D12_RESOURCE_STATES target)
{
    LnvResult r;
    /* ADR-0019 §4.1 #5: UPLOAD (GENERIC_READ) and READBACK (COPY_DEST) buffers never transition. */
    if (b->state_immutable || b->state == target) return LNV_OK;
    r = lnv_d12_undo_push_(d, LNV_D12_UNDO_BUF_STATE, b, 0u, (uint32_t)b->state);
    if (r != LNV_OK) return r;
    lnv_d12_push_transition_(d, b->resource, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, b->state, target);
    b->state = target;
    return LNV_OK;
}

static LnvResult lnv_d12_transition_tex_sub_(LnvD12_ *d, LnvD12Texture_ *t, uint32_t mip, uint32_t layer, uint32_t plane,
                                             D3D12_RESOURCE_STATES target)
{
    uint32_t sidx = lnv_d12_state_index_(t, mip, layer, plane);
    uint32_t d3d_sub = lnv_d12_subresource_(t, mip, layer, plane);
    LnvResult r;
    if (sidx >= t->subresource_count) return LNV_OK;
    r = lnv_d12_touch_import_(d, t);
    if (r != LNV_OK) return r;
    if (t->states[sidx] == target) return LNV_OK;
    r = lnv_d12_undo_push_(d, LNV_D12_UNDO_TEX_STATE, t, sidx, (uint32_t)t->states[sidx]);
    if (r != LNV_OK) return r;
    lnv_d12_push_transition_(d, t->resource, d3d_sub, t->states[sidx], target);
    t->states[sidx] = target;
    return LNV_OK;
}

static LnvResult lnv_d12_transition_tex_all_planes_(LnvD12_ *d, LnvD12Texture_ *t, uint32_t mip, uint32_t layer,
                                                    D3D12_RESOURCE_STATES target)
{
    uint32_t plane;
    for (plane = 0u; plane < t->plane_count; ++plane) {
        LnvResult r = lnv_d12_transition_tex_sub_(d, t, mip, layer, plane, target);
        if (r != LNV_OK) return r;
    }
    return LNV_OK;
}

static void lnv_d12_restore_imports_(LnvD12_ *d)
{
    size_t i;
    if (d->touched_import_count == 0u || d->cmd_list == NULL) return;
    for (i = 0u; i < d->touched_import_count; ++i) {
        LnvD12Texture_ *t = d->touched_imports[i];
        uint32_t pl, l, m;
        for (pl = 0u; pl < t->plane_count; ++pl) {
            for (l = 0u; l < t->layers; ++l) {
                for (m = 0u; m < t->mips; ++m) {
                    uint32_t sidx = lnv_d12_state_index_(t, m, l, pl);
                    uint32_t d3d_sub = lnv_d12_subresource_(t, m, l, pl);
                    if (sidx < t->subresource_count && t->states[sidx] != t->import_final) {
                        lnv_d12_push_transition_(d, t->resource, d3d_sub, t->states[sidx], t->import_final);
                        t->states[sidx] = t->import_final;
                    }
                }
            }
        }
        t->import_touched = false;
    }
    lnv_d12_flush_barriers_(d);
    d->touched_import_count = 0u;
}

/* ==== Format capabilities & adapter query =================================================== */

static LnvGpuFormatFeatures lnv_d12_format_features(void *self, LnvGpuFormat format)
{
    LnvD12_ *d = lnv_d12_(self);
    const LnvGpuFormatInfo *info = lnv_gpu_format_info(format);
    DXGI_FORMAT dxgi = lnv_d12_format_(format);
    D3D12_FEATURE_DATA_FORMAT_SUPPORT fs;
    LnvGpuFormatFeatures bits = 0u;
    if (info == NULL || dxgi == DXGI_FORMAT_UNKNOWN || d->device == NULL) return 0u;
    if (lnv_gpu_format_is_depth_(format)) {
        DXGI_FORMAT srv_fmt = lnv_d12_depth_srv_(format);
        memset(&fs, 0, sizeof(fs));
        fs.Format = dxgi;
        if (SUCCEEDED(LNV_D12_COM(d->device, CheckFeatureSupport, D3D12_FEATURE_FORMAT_SUPPORT, &fs, (UINT)sizeof(fs)))) {
            if ((fs.Support1 & D3D12_FORMAT_SUPPORT1_DEPTH_STENCIL) != 0u) {
                bits |= LNV_GPU_FORMAT_FEATURE_DEPTH_STENCIL;
            }
            if ((fs.Support1 & D3D12_FORMAT_SUPPORT1_MULTISAMPLE_RENDERTARGET) != 0u && d->caps.max_msaa_samples > 1u) {
                bits |= LNV_GPU_FORMAT_FEATURE_MSAA;
            }
        }
        if (srv_fmt != DXGI_FORMAT_UNKNOWN) {
            memset(&fs, 0, sizeof(fs));
            fs.Format = srv_fmt;
            if (SUCCEEDED(LNV_D12_COM(d->device, CheckFeatureSupport, D3D12_FEATURE_FORMAT_SUPPORT, &fs, (UINT)sizeof(fs)))) {
                if ((fs.Support1 & D3D12_FORMAT_SUPPORT1_TEXTURE2D) != 0u &&
                    ((fs.Support1 & D3D12_FORMAT_SUPPORT1_SHADER_SAMPLE) != 0u ||
                     (fs.Support1 & D3D12_FORMAT_SUPPORT1_SHADER_SAMPLE_COMPARISON) != 0u ||
                     (fs.Support1 & D3D12_FORMAT_SUPPORT1_SHADER_LOAD) != 0u)) {
                    bits |= LNV_GPU_FORMAT_FEATURE_SAMPLED;
                }
                if ((fs.Support1 & D3D12_FORMAT_SUPPORT1_SHADER_SAMPLE) != 0u ||
                    (fs.Support1 & D3D12_FORMAT_SUPPORT1_SHADER_SAMPLE_COMPARISON) != 0u) {
                    bits |= LNV_GPU_FORMAT_FEATURE_FILTERABLE;
                }
            }
        }
        return bits;
    }
    memset(&fs, 0, sizeof(fs));
    fs.Format = dxgi;
    if (FAILED(LNV_D12_COM(d->device, CheckFeatureSupport, D3D12_FEATURE_FORMAT_SUPPORT, &fs, (UINT)sizeof(fs)))) {
        return 0u;
    }
    if ((fs.Support1 & D3D12_FORMAT_SUPPORT1_TEXTURE2D) != 0u &&
        ((fs.Support1 & D3D12_FORMAT_SUPPORT1_SHADER_SAMPLE) != 0u ||
         (fs.Support1 & D3D12_FORMAT_SUPPORT1_SHADER_LOAD) != 0u)) {
        bits |= LNV_GPU_FORMAT_FEATURE_SAMPLED;
    }
    if ((fs.Support1 & D3D12_FORMAT_SUPPORT1_SHADER_SAMPLE) != 0u && info->filterable) {
        bits |= LNV_GPU_FORMAT_FEATURE_FILTERABLE;
    }
    if ((fs.Support1 & D3D12_FORMAT_SUPPORT1_RENDER_TARGET) != 0u) {
        bits |= LNV_GPU_FORMAT_FEATURE_RENDER_TARGET;
    }
    if ((fs.Support1 & D3D12_FORMAT_SUPPORT1_BLENDABLE) != 0u && info->blendable) {
        bits |= LNV_GPU_FORMAT_FEATURE_BLENDABLE;
    }
    if (!d->imported && d->factory != NULL && lnv_gpu_swapchain_format_ok_(format) &&
        (fs.Support1 & D3D12_FORMAT_SUPPORT1_RENDER_TARGET) != 0u) {
        bits |= LNV_GPU_FORMAT_FEATURE_SWAPCHAIN;
    }
    if ((fs.Support1 & D3D12_FORMAT_SUPPORT1_MULTISAMPLE_RENDERTARGET) != 0u && d->caps.max_msaa_samples > 1u) {
        bits |= LNV_GPU_FORMAT_FEATURE_MSAA;
        if ((fs.Support1 & D3D12_FORMAT_SUPPORT1_MULTISAMPLE_RESOLVE) != 0u && !lnv_gpu_format_is_integer_(format)) {
            bits |= LNV_GPU_FORMAT_FEATURE_MSAA_RESOLVE;
        }
    }
    if (!info->srgb && (fs.Support1 & D3D12_FORMAT_SUPPORT1_TYPED_UNORDERED_ACCESS_VIEW) != 0u) {
        bits |= LNV_GPU_FORMAT_FEATURE_STORAGE;
    }
    return bits;
}

static bool lnv_d12_adapter_is_software_(const DXGI_ADAPTER_DESC1 *desc)
{
    /* On headless Windows Server / VM hosts, Microsoft Basic Render Driver (0x1414:0x8C)
     * can be enumerated without DXGI_ADAPTER_FLAG_SOFTWARE set. */
    return (desc->Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0u ||
           (desc->VendorId == 0x1414u && desc->DeviceId == 0x8Cu);
}

static LnvResult lnv_d12_query_caps_(LnvD12_ *d)
{
    LnvGpuCaps *c = &d->caps;
    DXGI_ADAPTER_DESC1 desc;
    IDXGIFactory5 *factory5 = NULL;
    UINT samples;
    HRESULT hr;

    memset(c, 0, sizeof(*c));
    c->size = (uint32_t)sizeof(*c);
    c->backend = LNV_GPU_BACKEND_D3D12;
    c->shader_format = LNV_GPU_SHADER_DXIL;
    c->max_texture_2d = D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION;
    c->max_texture_array_layers = D3D12_REQ_TEXTURE2D_ARRAY_AXIS_DIMENSION;
    c->uniform_offset_alignment = 256u;
    c->bc_compression = true;
    /* Full RFC-0022 & ADR-0019 capability set (SM 6.0 D3D12). */
    c->features = LNV_GPU_FEATURE_INDEPENDENT_BLEND | LNV_GPU_FEATURE_DRAW_BASE_VERTEX |
                  LNV_GPU_FEATURE_ANISOTROPY | LNV_GPU_FEATURE_DEPTH_CLIP_ZERO_TO_ONE |
                  LNV_GPU_FEATURE_DEPTH_BIAS_CLAMP | LNV_GPU_FEATURE_COMPUTE |
                  LNV_GPU_FEATURE_STORAGE_BUFFERS | LNV_GPU_FEATURE_STORAGE_TEXTURES |
                  LNV_GPU_FEATURE_INDIRECT_DRAW | LNV_GPU_FEATURE_TEXTURE_CUBE_ARRAY |
                  LNV_GPU_FEATURE_TEXTURE_2D_ARRAY_RENDER_TARGET | LNV_GPU_FEATURE_MSAA_RESOLVE |
                  LNV_GPU_FEATURE_VERTEX_STORAGE_BUFFERS;
    c->max_uniform_block_size = LNV_GPU_MAX_UNIFORM_SIZE;
    c->max_uniform_blocks_per_stage = LNV_GPU_MAX_UNIFORM_SLOTS;
    c->max_sampled_textures_per_stage = LNV_GPU_MAX_TEXTURE_SLOTS;
    c->max_samplers_per_stage = LNV_GPU_MAX_SAMPLER_SLOTS;
    c->max_anisotropy = 16u;
    c->storage_offset_alignment = 16u;
    c->max_storage_buffers_per_stage = LNV_GPU_MAX_STORAGE_SLOTS;
    c->max_storage_textures_per_stage = LNV_GPU_MAX_STORAGE_SLOTS;
    c->max_compute_workgroup_size[0] = D3D12_CS_THREAD_GROUP_MAX_X;
    c->max_compute_workgroup_size[1] = D3D12_CS_THREAD_GROUP_MAX_Y;
    c->max_compute_workgroup_size[2] = D3D12_CS_THREAD_GROUP_MAX_Z;
    c->max_compute_workgroup_invocations = D3D12_CS_THREAD_GROUP_MAX_THREADS_PER_GROUP;
    c->max_compute_workgroups[0] = D3D12_CS_DISPATCH_MAX_THREAD_GROUPS_PER_DIMENSION;
    c->max_compute_workgroups[1] = D3D12_CS_DISPATCH_MAX_THREAD_GROUPS_PER_DIMENSION;
    c->max_compute_workgroups[2] = D3D12_CS_DISPATCH_MAX_THREAD_GROUPS_PER_DIMENSION;

    {
        D3D12_FEATURE_DATA_FORMAT_SUPPORT nv12_fs;
        memset(&nv12_fs, 0, sizeof(nv12_fs));
        nv12_fs.Format = DXGI_FORMAT_NV12;
        if (SUCCEEDED(LNV_D12_COM(d->device, CheckFeatureSupport, D3D12_FEATURE_FORMAT_SUPPORT, &nv12_fs,
                                  (UINT)sizeof(nv12_fs))) &&
            (nv12_fs.Support1 & D3D12_FORMAT_SUPPORT1_TEXTURE2D) != 0u &&
            (nv12_fs.Support1 & D3D12_FORMAT_SUPPORT1_SHADER_SAMPLE) != 0u) {
            c->external_texture_nv12 = true;
        }
    }

    if (d->imported) {
        /* ADR-0019 §8.2 Rev-OQ-1: host provides non-zero timestamp_frequency to enable embedded GPU timing. */
        d->timestamp_freq = d->import_ts_freq;
        c->timestamp_queries = d->timestamp_freq != 0u;
    } else {
        UINT64 freq = 0u;
        if (d->queue != NULL && SUCCEEDED(LNV_D12_COM(d->queue, GetTimestampFrequency, &freq)) && freq > 0u) {
            d->timestamp_freq = (uint64_t)freq;
            c->timestamp_queries = true;
        }
    }

    c->max_msaa_samples = 1u;
    for (samples = 8u; samples > 1u; samples >>= 1) {
        D3D12_FEATURE_DATA_MULTISAMPLE_QUALITY_LEVELS mq;
        memset(&mq, 0, sizeof(mq));
        mq.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        mq.SampleCount = samples;
        mq.Flags = D3D12_MULTISAMPLE_QUALITY_LEVELS_FLAG_NONE;
        if (SUCCEEDED(LNV_D12_COM(d->device, CheckFeatureSupport, D3D12_FEATURE_MULTISAMPLE_QUALITY_LEVELS, &mq,
                                  (UINT)sizeof(mq))) &&
            mq.NumQualityLevels > 0u) {
            c->max_msaa_samples = samples;
            break;
        }
    }

    memset(&desc, 0, sizeof(desc));
    hr = LNV_D12_COM(d->adapter, GetDesc1, &desc);
    if (FAILED(hr)) return lnv_d12_result_(d, hr, "IDXGIAdapter1::GetDesc1");
    c->vendor_id = desc.VendorId;
    c->device_id = desc.DeviceId;
    (void)WideCharToMultiByte(CP_UTF8, 0, desc.Description, -1, c->device_name, (int)sizeof(c->device_name), NULL, NULL);
    c->device_name[sizeof(c->device_name) - 1u] = '\0';
    c->dedicated_video_memory = (uint64_t)desc.DedicatedVideoMemory;
    c->shared_system_memory = (uint64_t)desc.SharedSystemMemory;
    c->software = lnv_d12_adapter_is_software_(&desc);
    {
        LARGE_INTEGER umd;
        memset(&umd, 0, sizeof(umd));
        if (SUCCEEDED(LNV_D12_COM(d->adapter, CheckInterfaceSupport, LNV_D12_REF(IID_IDXGIDevice), &umd))) {
            (void)snprintf(c->driver_version, sizeof(c->driver_version), "%u.%u.%u.%u",
                           (unsigned)((umd.QuadPart >> 48) & 0xFFFF), (unsigned)((umd.QuadPart >> 32) & 0xFFFF),
                           (unsigned)((umd.QuadPart >> 16) & 0xFFFF), (unsigned)(umd.QuadPart & 0xFFFF));
        }
    }

    d->tearing = false;
    if (d->factory != NULL &&
        SUCCEEDED(LNV_D12_COM(d->factory, QueryInterface, LNV_D12_REF(IID_IDXGIFactory5), (void **)&factory5))) {
        BOOL allow = FALSE;
        if (SUCCEEDED(LNV_D12_COM(factory5, CheckFeatureSupport, DXGI_FEATURE_PRESENT_ALLOW_TEARING, &allow,
                                  (UINT)sizeof(allow)))) {
            d->tearing = allow != FALSE;
        }
        LNV_D12_RELEASE(factory5);
    }
    c->tearing_supported = d->tearing;
    c->present_modes = (1u << LNV_GPU_PRESENT_FIFO) | (1u << LNV_GPU_PRESENT_MAILBOX);
    if (d->tearing) c->present_modes |= 1u << LNV_GPU_PRESENT_IMMEDIATE;
    if (d->factory != NULL && d->queue != NULL && lnv_dcomp_is_available_()) {
        c->features |= LNV_GPU_FEAT_TRANSPARENT_SWAPCHAIN;
    }
    if (d->queue != NULL && lnv_dxgi_has_color_spaces_((IDXGIFactory2 *)d->factory)) {   /* no queue: the host owns the swapchains */
        c->features |= LNV_GPU_FEAT_WIDE_SWAPCHAIN;
        c->hdr_output = true;
    }
    return LNV_OK;
}

static void lnv_d12_caps(void *self, LnvGpuCaps *out) { *out = lnv_d12_(self)->caps; }

/* ==== Buffers (GPU / UPLOAD / READBACK) ===================================================== */

static void lnv_d12_buffer_free_(LnvD12_ *d, LnvD12Buffer_ *b)
{
    if (b == NULL) return;
    if (b->init_pending) {
        lnv_d12_cancel_init_(d, b);
        b->init_pending = false;
    }
    lnv_d12_ma_free_resource_(b->init_alloc, b->init_res);
    b->init_alloc = NULL;
    b->init_res = NULL;
    if (b->mapped != NULL && b->resource != NULL) {
        D3D12_RANGE wr = {0, 0};
        LNV_D12_COM(b->resource, Unmap, 0u, &wr);
        b->mapped = NULL;
    }
    lnv_d12_ma_free_resource_(b->allocation, b->resource);
    b->allocation = NULL;
    b->resource = NULL;
    lnv_free(d->allocator, b, sizeof(LnvD12Buffer_), LNV_ALIGNOF(LnvD12Buffer_));
}

static LnvResult lnv_d12_buffer_create(void *self, const LnvGpuBufferDesc *desc, const void *initial, LnvGpuNative *out)
{
    LnvD12_ *d = lnv_d12_(self);
    LnvD12Buffer_ *b;
    D3D12_RESOURCE_DESC rd;
    D3D12_HEAP_TYPE heap_type;
    D3D12_RESOURCE_STATES init_state;
    uint64_t alloc_size = desc->byte_size;
    HRESULT hr;

    if (desc->memory == LNV_GPU_MEMORY_GPU && (desc->usage & LNV_GPU_BUFFER_UNIFORM) != 0u) {
        uint64_t tmp = 0;
        if (lnv_add_overflow_u64(alloc_size, 255u, &tmp)) {
            return lnv_context_fail(d->ctx, LNV_ERR_LIMIT_EXCEEDED, "D3D12: uniform buffer size overflow");
        }
        alloc_size = tmp & ~(uint64_t)255u;
    }

    b = (LnvD12Buffer_ *)lnv_alloc(d->allocator, sizeof(LnvD12Buffer_), LNV_ALIGNOF(LnvD12Buffer_));
    if (b == NULL) return lnv_context_fail(d->ctx, LNV_ERR_OUT_OF_MEMORY, "D3D12: out of memory");
    memset(b, 0, sizeof(*b));
    b->size = desc->byte_size;
    b->alloc_size = alloc_size;

    memset(&rd, 0, sizeof(rd));
    rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    rd.Alignment = 0u;
    rd.Width = alloc_size;
    rd.Height = 1u;
    rd.DepthOrArraySize = 1u;
    rd.MipLevels = 1u;
    rd.Format = DXGI_FORMAT_UNKNOWN;
    rd.SampleDesc.Count = 1u;
    rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    rd.Flags = D3D12_RESOURCE_FLAG_NONE;

    if (desc->memory == LNV_GPU_MEMORY_READBACK) {
        b->kind = LNV_D12_BUFFER_READBACK;
        heap_type = D3D12_HEAP_TYPE_READBACK;
        init_state = D3D12_RESOURCE_STATE_COPY_DEST;
        b->state_immutable = true;
    } else if (desc->memory == LNV_GPU_MEMORY_UPLOAD) {
        b->kind = LNV_D12_BUFFER_UPLOAD;
        heap_type = D3D12_HEAP_TYPE_UPLOAD;
        init_state = D3D12_RESOURCE_STATE_GENERIC_READ;
        b->state_immutable = true;
    } else {
        b->kind = LNV_D12_BUFFER_GPU;
        heap_type = D3D12_HEAP_TYPE_DEFAULT;
        init_state = D3D12_RESOURCE_STATE_COMMON;
        if ((desc->usage & LNV_GPU_BUFFER_STORAGE) != 0u) {
            rd.Flags |= D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
        }
    }
    b->state = init_state;

    hr = lnv_d12_ma_create_resource_(d->ma, heap_type, &rd, init_state, NULL, false, &b->allocation, &b->resource);
    if (FAILED(hr)) {
        lnv_d12_buffer_free_(d, b);
        return lnv_d12_result_(d, hr, "D3D12MA::CreateResource (buffer)");
    }

    if (initial != NULL && b->kind == LNV_D12_BUFFER_GPU) {
        D3D12_RESOURCE_DESC sd = rd;
        D3D12_RANGE rr = {0, 0};
        void *p = NULL;
        sd.Flags = D3D12_RESOURCE_FLAG_NONE;
        hr = lnv_d12_ma_create_resource_(d->ma, D3D12_HEAP_TYPE_UPLOAD, &sd, D3D12_RESOURCE_STATE_GENERIC_READ, NULL,
                                         false, &b->init_alloc, &b->init_res);
        if (FAILED(hr)) {
            lnv_d12_buffer_free_(d, b);
            return lnv_d12_result_(d, hr, "D3D12MA::CreateResource (buffer init staging)");
        }
        hr = LNV_D12_COM(b->init_res, Map, 0u, &rr, &p);
        if (FAILED(hr) || p == NULL) {
            lnv_d12_buffer_free_(d, b);
            return lnv_d12_result_(d, FAILED(hr) ? hr : E_FAIL, "Map (buffer init staging)");
        }
        memcpy(p, initial, (size_t)desc->byte_size);
        if (alloc_size > desc->byte_size) {
            memset((unsigned char *)p + desc->byte_size, 0, (size_t)(alloc_size - desc->byte_size));
        }
        LNV_D12_COM(b->init_res, Unmap, 0u, NULL);
        if (lnv_d12_push_init_(d, false, b) != LNV_OK) {
            lnv_d12_buffer_free_(d, b);
            return lnv_context_fail(d->ctx, LNV_ERR_OUT_OF_MEMORY, "D3D12: out of memory");
        }
        b->init_pending = true;
    }

    *out = LNV_D12_NATIVE(b);
    return LNV_OK;
}

static LnvResult lnv_d12_upload_buffer_create(void *self, uint64_t size, LnvGpuNative *out, void **out_mapped)
{
    LnvD12_ *d = lnv_d12_(self);
    LnvD12Buffer_ *b;
    D3D12_RESOURCE_DESC rd;
    D3D12_RANGE rr = {0, 0};
    uint64_t rounded = 0;
    HRESULT hr;

    if (lnv_add_overflow_u64(size, 255u, &rounded)) {
        return lnv_context_fail(d->ctx, LNV_ERR_LIMIT_EXCEEDED, "D3D12: upload buffer size overflow");
    }
    rounded &= ~(uint64_t)255u;

    b = (LnvD12Buffer_ *)lnv_alloc(d->allocator, sizeof(LnvD12Buffer_), LNV_ALIGNOF(LnvD12Buffer_));
    if (b == NULL) return lnv_context_fail(d->ctx, LNV_ERR_OUT_OF_MEMORY, "D3D12: out of memory");
    memset(b, 0, sizeof(*b));
    b->kind = LNV_D12_BUFFER_UPLOAD;
    b->size = size;
    b->alloc_size = rounded;
    b->state = D3D12_RESOURCE_STATE_GENERIC_READ;
    b->state_immutable = true;

    memset(&rd, 0, sizeof(rd));
    rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    rd.Width = rounded;
    rd.Height = 1u;
    rd.DepthOrArraySize = 1u;
    rd.MipLevels = 1u;
    rd.Format = DXGI_FORMAT_UNKNOWN;
    rd.SampleDesc.Count = 1u;
    rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;

    hr = lnv_d12_ma_create_resource_(d->ma, D3D12_HEAP_TYPE_UPLOAD, &rd, D3D12_RESOURCE_STATE_GENERIC_READ, NULL, false,
                                     &b->allocation, &b->resource);
    if (FAILED(hr)) {
        lnv_d12_buffer_free_(d, b);
        return lnv_d12_result_(d, hr, "D3D12MA::CreateResource (upload buffer)");
    }
    hr = LNV_D12_COM(b->resource, Map, 0u, &rr, &b->mapped);
    if (FAILED(hr) || b->mapped == NULL) {
        lnv_d12_buffer_free_(d, b);
        return lnv_d12_result_(d, FAILED(hr) ? hr : E_FAIL, "Map (upload buffer)");
    }
    *out = LNV_D12_NATIVE(b);
    *out_mapped = b->mapped;
    return LNV_OK;
}

static void lnv_d12_buffer_destroy(void *self, LnvGpuNative n)
{
    lnv_d12_buffer_free_(lnv_d12_(self), LNV_D12_PTR(LnvD12Buffer_, n));
}

static LnvResult lnv_d12_buffer_read(void *self, LnvGpuNative n, uint64_t offset, void *dst, uint64_t size)
{
    LnvD12_ *d = lnv_d12_(self);
    LnvD12Buffer_ *b = LNV_D12_PTR(LnvD12Buffer_, n);
    D3D12_RANGE rr, wr = {0, 0};
    void *p = NULL;
    HRESULT hr;
    if (size > UINT64_MAX - offset || (offset + size) > (uint64_t)SIZE_MAX) {
        return lnv_context_fail(d->ctx, LNV_ERR_LIMIT_EXCEEDED, "D3D12: readback range exceeds host address space");
    }
    if (lnv_d12_removed_(d)) {
        return lnv_context_fail(d->ctx, LNV_ERR_DEVICE_LOST, "D3D12: device removed before buffer read");
    }
    rr.Begin = (SIZE_T)offset;
    rr.End = (SIZE_T)(offset + size);
    hr = LNV_D12_COM(b->resource, Map, 0u, &rr, &p);
    if (FAILED(hr) || p == NULL) {
        return lnv_d12_result_(d, FAILED(hr) ? hr : E_FAIL, "Map (readback buffer)");
    }
    memcpy(dst, (const unsigned char *)p + (size_t)offset, (size_t)size);
    LNV_D12_COM(b->resource, Unmap, 0u, &wr);
    if (lnv_d12_removed_(d)) {
        return lnv_context_fail(d->ctx, LNV_ERR_DEVICE_LOST, "D3D12: device removed during buffer read");
    }
    return LNV_OK;
}

/* ==== Textures ============================================================================== */

static void lnv_d12_fill_rtv_desc_(const LnvD12Texture_ *t, DXGI_FORMAT fmt, uint32_t mip, uint32_t layer,
                                   D3D12_RENDER_TARGET_VIEW_DESC *rd)
{
    memset(rd, 0, sizeof(*rd));
    rd->Format = fmt;
    if (t->sample_count > 1u) {
        rd->ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2DMS;
    } else if (t->layers > 1u || t->dimension != LNV_GPU_TEXTURE_DIMENSION_2D) {
        rd->ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2DARRAY;
        rd->Texture2DArray.MipSlice = mip;
        rd->Texture2DArray.FirstArraySlice = layer;
        rd->Texture2DArray.ArraySize = 1u;
    } else {
        rd->ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D;
        rd->Texture2D.MipSlice = mip;
    }
}

static void lnv_d12_fill_dsv_desc_(const LnvD12Texture_ *t, uint32_t mip, uint32_t layer, bool read_only,
                                   D3D12_DEPTH_STENCIL_VIEW_DESC *dd)
{
    memset(dd, 0, sizeof(*dd));
    dd->Format = t->view_format;
    if (read_only) {
        dd->Flags = D3D12_DSV_FLAG_READ_ONLY_DEPTH;
        if (lnv_gpu_format_has_stencil_(t->format)) dd->Flags |= D3D12_DSV_FLAG_READ_ONLY_STENCIL;
    }
    if (t->sample_count > 1u) {
        dd->ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2DMS;
    } else if (t->layers > 1u || t->dimension != LNV_GPU_TEXTURE_DIMENSION_2D) {
        dd->ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2DARRAY;
        dd->Texture2DArray.MipSlice = mip;
        dd->Texture2DArray.FirstArraySlice = layer;
        dd->Texture2DArray.ArraySize = 1u;
    } else {
        dd->ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2D;
        dd->Texture2D.MipSlice = mip;
    }
}

static void lnv_d12_texture_free_(LnvD12_ *d, LnvD12Texture_ *t)
{
    if (t == NULL) return;
    if (t->init_pending) {
        lnv_d12_cancel_init_(d, t);
        t->init_pending = false;
    }
    lnv_d12_ma_free_resource_(t->init_alloc, t->init_res);
    t->init_alloc = NULL;
    t->init_res = NULL;
    if (t->rtv_slot != LNV_D12_DESC_NONE) {
        lnv_d12_desc_pool_free_(&d->rtv_pool, t->rtv_slot);
        t->rtv_slot = LNV_D12_DESC_NONE;
    }
    if (t->dsv_slot != LNV_D12_DESC_NONE) {
        lnv_d12_desc_pool_free_(&d->dsv_pool, t->dsv_slot);
        t->dsv_slot = LNV_D12_DESC_NONE;
    }
    if (t->srv_slot != LNV_D12_DESC_NONE) {
        lnv_d12_desc_pool_free_(&d->srv_pool, t->srv_slot);
        t->srv_slot = LNV_D12_DESC_NONE;
    }
    if (t->states != NULL && t->states != &t->inline_state) {
        size_t bytes = 0;
        (void)lnv_mul_overflow_size((size_t)t->subresource_count, sizeof(D3D12_RESOURCE_STATES), &bytes);
        lnv_free(d->allocator, t->states, bytes, LNV_ALIGNOF(D3D12_RESOURCE_STATES));
        t->states = NULL;
    }
    if (t->sub_needs_init != NULL && t->sub_needs_init != &t->inline_needs_init) {
        lnv_free(d->allocator, t->sub_needs_init, (size_t)t->subresource_count, 1u);
        t->sub_needs_init = NULL;
    }
    lnv_d12_ma_free_resource_(t->allocation, t->resource);
    t->allocation = NULL;
    t->resource = NULL;
    lnv_free(d->allocator, t, sizeof(LnvD12Texture_), LNV_ALIGNOF(LnvD12Texture_));
}

static LnvResult lnv_d12_texture_create(void *self, const LnvGpuTextureDesc *desc, const LnvGpuTextureData *initial,
                                        LnvGpuNative *out)
{
    LnvD12_ *d = lnv_d12_(self);
    LnvD12Texture_ *t;
    D3D12_RESOURCE_DESC rd;
    DXGI_FORMAT view_fmt = lnv_d12_format_(desc->format);
    bool is_depth = lnv_gpu_format_is_depth_(desc->format);
    size_t ml = 0, total_subs = 0;
    uint32_t i;
    HRESULT hr;
    LnvResult r;

    t = (LnvD12Texture_ *)lnv_alloc(d->allocator, sizeof(LnvD12Texture_), LNV_ALIGNOF(LnvD12Texture_));
    if (t == NULL) return lnv_context_fail(d->ctx, LNV_ERR_OUT_OF_MEMORY, "D3D12: out of memory");
    memset(t, 0, sizeof(*t));
    t->rtv_slot = LNV_D12_DESC_NONE;
    t->dsv_slot = LNV_D12_DESC_NONE;
    t->srv_slot = LNV_D12_DESC_NONE;
    t->format = desc->format;
    t->view_format = view_fmt;
    t->dimension = desc->dimension;
    t->usage = desc->usage;
    t->width = desc->width;
    t->height = desc->height;
    t->mips = desc->mip_levels;
    t->layers = desc->array_layers;
    t->sample_count = desc->sample_count != 0u ? desc->sample_count : 1u;

    memset(&rd, 0, sizeof(rd));
    rd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    rd.Width = desc->width;
    rd.Height = desc->height;
    rd.DepthOrArraySize = (UINT16)desc->array_layers;
    rd.MipLevels = (UINT16)desc->mip_levels;
    rd.Format = (is_depth && (desc->usage & LNV_GPU_TEXTURE_SAMPLED) != 0u) ? lnv_d12_depth_typeless_(desc->format)
                                                                            : view_fmt;
    rd.SampleDesc.Count = t->sample_count;
    rd.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
    if ((desc->usage & LNV_GPU_TEXTURE_RENDER_TARGET) != 0u) rd.Flags |= D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    if ((desc->usage & LNV_GPU_TEXTURE_DEPTH_STENCIL) != 0u) {
        rd.Flags |= D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;
        if ((desc->usage & LNV_GPU_TEXTURE_SAMPLED) == 0u) {
            rd.Flags |= D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE;
        }
    }
    if ((desc->usage & LNV_GPU_TEXTURE_STORAGE) != 0u) rd.Flags |= D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;

    t->plane_count = lnv_d12_plane_count_(d->device, rd.Format);
    if (lnv_mul_overflow_size((size_t)t->mips, (size_t)t->layers, &ml) ||
        lnv_mul_overflow_size(ml, (size_t)t->plane_count, &total_subs) || total_subs == 0u ||
        total_subs > (size_t)UINT32_MAX) {
        lnv_d12_texture_free_(d, t);
        return lnv_context_fail(d->ctx, LNV_ERR_LIMIT_EXCEEDED, "D3D12: texture subresource count overflow");
    }
    t->subresource_count = (uint32_t)total_subs;
    if (t->subresource_count == 1u) {
        t->inline_state = D3D12_RESOURCE_STATE_COMMON;
        t->states = &t->inline_state;
    } else {
        size_t sbytes = 0;
        if (lnv_mul_overflow_size((size_t)t->subresource_count, sizeof(D3D12_RESOURCE_STATES), &sbytes)) {
            lnv_d12_texture_free_(d, t);
            return lnv_context_fail(d->ctx, LNV_ERR_OUT_OF_MEMORY, "D3D12: out of memory");
        }
        t->states = (D3D12_RESOURCE_STATES *)lnv_alloc(d->allocator, sbytes, LNV_ALIGNOF(D3D12_RESOURCE_STATES));
        if (t->states == NULL) {
            lnv_d12_texture_free_(d, t);
            return lnv_context_fail(d->ctx, LNV_ERR_OUT_OF_MEMORY, "D3D12: out of memory");
        }
        for (i = 0u; i < t->subresource_count; ++i) t->states[i] = D3D12_RESOURCE_STATE_COMMON;
    }

    hr = lnv_d12_ma_create_resource_(d->ma, D3D12_HEAP_TYPE_DEFAULT, &rd, D3D12_RESOURCE_STATE_COMMON, NULL, false,
                                     &t->allocation, &t->resource);
    if (FAILED(hr)) {
        lnv_d12_texture_free_(d, t);
        if (rd.SampleDesc.Count > 1u) {
            D3D12_FEATURE_DATA_MULTISAMPLE_QUALITY_LEVELS mq;
            memset(&mq, 0, sizeof(mq));
            mq.Format = rd.Format;
            mq.SampleCount = rd.SampleDesc.Count;
            if (FAILED(LNV_D12_COM(d->device, CheckFeatureSupport, D3D12_FEATURE_MULTISAMPLE_QUALITY_LEVELS, &mq, sizeof(mq))) ||
                mq.NumQualityLevels == 0u) {
                return lnv_context_fail(d->ctx, LNV_ERR_UNSUPPORTED, "D3D12: this format does not support %u MSAA samples",
                                        (unsigned)rd.SampleDesc.Count);
            }
        }
        return lnv_d12_result_(d, hr, "D3D12MA::CreateResource (texture)");
    }

    /* ADR-0019 §3.1 #2: Placed RT/DS textures require per-subresource Clear/Copy/DiscardResource before first load (30#3). */
    if (lnv_d12_ma_is_placed_(t->allocation) &&
        ((desc->usage & (LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_DEPTH_STENCIL)) != 0u)) {
        if (t->subresource_count == 1u) {
            t->inline_needs_init = 1u;
            t->sub_needs_init = &t->inline_needs_init;
        } else {
            t->sub_needs_init = (uint8_t *)lnv_alloc(d->allocator, (size_t)t->subresource_count, 1u);
            if (t->sub_needs_init == NULL) {
                lnv_d12_texture_free_(d, t);
                return lnv_context_fail(d->ctx, LNV_ERR_OUT_OF_MEMORY, "D3D12: out of memory");
            }
            memset(t->sub_needs_init, 1, (size_t)t->subresource_count);
        }
    }

    if ((desc->usage & LNV_GPU_TEXTURE_RENDER_TARGET) != 0u) {
        D3D12_RENDER_TARGET_VIEW_DESC rtvd;
        r = lnv_d12_desc_pool_alloc_(d, &d->rtv_pool, &t->rtv_slot, &t->rtv);
        if (r != LNV_OK) {
            lnv_d12_texture_free_(d, t);
            return r;
        }
        lnv_d12_fill_rtv_desc_(t, view_fmt, 0u, 0u, &rtvd);
        LNV_D12_COM(d->device, CreateRenderTargetView, t->resource, &rtvd, t->rtv);
    }
    if ((desc->usage & LNV_GPU_TEXTURE_DEPTH_STENCIL) != 0u) {
        D3D12_DEPTH_STENCIL_VIEW_DESC dsvd;
        r = lnv_d12_desc_pool_alloc_(d, &d->dsv_pool, &t->dsv_slot, &t->dsv);
        if (r != LNV_OK) {
            lnv_d12_texture_free_(d, t);
            return r;
        }
        lnv_d12_fill_dsv_desc_(t, 0u, 0u, false, &dsvd);
        LNV_D12_COM(d->device, CreateDepthStencilView, t->resource, &dsvd, t->dsv);
    }
    if ((desc->usage & LNV_GPU_TEXTURE_SAMPLED) != 0u) {
        D3D12_SHADER_RESOURCE_VIEW_DESC srvd;
        r = lnv_d12_desc_pool_alloc_(d, &d->srv_pool, &t->srv_slot, &t->srv);
        if (r != LNV_OK) {
            lnv_d12_texture_free_(d, t);
            return r;
        }
        memset(&srvd, 0, sizeof(srvd));
        srvd.Format = is_depth ? lnv_d12_depth_srv_(desc->format) : view_fmt;
        srvd.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        if (t->dimension == LNV_GPU_TEXTURE_DIMENSION_2D_ARRAY) {
            srvd.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2DARRAY;
            srvd.Texture2DArray.MostDetailedMip = 0u;
            srvd.Texture2DArray.MipLevels = t->mips;
            srvd.Texture2DArray.FirstArraySlice = 0u;
            srvd.Texture2DArray.ArraySize = t->layers;
        } else if (t->dimension == LNV_GPU_TEXTURE_DIMENSION_CUBE) {
            srvd.ViewDimension = D3D12_SRV_DIMENSION_TEXTURECUBE;
            srvd.TextureCube.MostDetailedMip = 0u;
            srvd.TextureCube.MipLevels = t->mips;
        } else if (t->dimension == LNV_GPU_TEXTURE_DIMENSION_CUBE_ARRAY) {
            srvd.ViewDimension = D3D12_SRV_DIMENSION_TEXTURECUBEARRAY;
            srvd.TextureCubeArray.MostDetailedMip = 0u;
            srvd.TextureCubeArray.MipLevels = t->mips;
            srvd.TextureCubeArray.First2DArrayFace = 0u;
            srvd.TextureCubeArray.NumCubes = t->layers / 6u;
        } else {
            srvd.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
            srvd.Texture2D.MostDetailedMip = 0u;
            srvd.Texture2D.MipLevels = t->mips;
        }
        LNV_D12_COM(d->device, CreateShaderResourceView, t->resource, &srvd, t->srv);
    }

    if (initial != NULL) {
        const LnvGpuFormatInfo *fi = lnv_gpu_format_info(desc->format);
        size_t row_bytes = 0, dst_pitch = 0, layer_bytes = 0, layer_stride = 0, total_bytes = 0;
        D3D12_RESOURCE_DESC sd;
        D3D12_RANGE rr = {0, 0};
        void *mapped = NULL;
        uint32_t layer, row;
        if (fi == NULL || fi->bytes_per_pixel == 0u ||
            lnv_mul_overflow_size((size_t)desc->width, (size_t)fi->bytes_per_pixel, &row_bytes) ||
            lnv_align_up_size(row_bytes, D3D12_TEXTURE_DATA_PITCH_ALIGNMENT, &dst_pitch) ||
            lnv_mul_overflow_size(dst_pitch, (size_t)desc->height, &layer_bytes) ||
            lnv_align_up_size(layer_bytes, D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT, &layer_stride) ||
            lnv_mul_overflow_size(layer_stride, (size_t)desc->array_layers, &total_bytes)) {
            lnv_d12_texture_free_(d, t);
            return lnv_context_fail(d->ctx, LNV_ERR_LIMIT_EXCEEDED, "D3D12: texture initial upload size overflow");
        }
        memset(&sd, 0, sizeof(sd));
        sd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        sd.Width = (UINT64)total_bytes;
        sd.Height = 1u;
        sd.DepthOrArraySize = 1u;
        sd.MipLevels = 1u;
        sd.Format = DXGI_FORMAT_UNKNOWN;
        sd.SampleDesc.Count = 1u;
        sd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        hr = lnv_d12_ma_create_resource_(d->ma, D3D12_HEAP_TYPE_UPLOAD, &sd, D3D12_RESOURCE_STATE_GENERIC_READ, NULL,
                                         false, &t->init_alloc, &t->init_res);
        if (FAILED(hr)) {
            lnv_d12_texture_free_(d, t);
            return lnv_d12_result_(d, hr, "D3D12MA::CreateResource (texture init staging)");
        }
        hr = LNV_D12_COM(t->init_res, Map, 0u, &rr, &mapped);
        if (FAILED(hr) || mapped == NULL) {
            lnv_d12_texture_free_(d, t);
            return lnv_d12_result_(d, FAILED(hr) ? hr : E_FAIL, "Map (texture init staging)");
        }
        for (layer = 0u; layer < desc->array_layers; ++layer) {
            unsigned char *dst_base = (unsigned char *)mapped + (size_t)layer * layer_stride;
            const unsigned char *src_base = (const unsigned char *)initial[layer].data;
            uint32_t src_pitch = initial[layer].row_pitch;
            for (row = 0u; row < desc->height; ++row) {
                memcpy(dst_base + (size_t)row * dst_pitch, src_base + (size_t)row * src_pitch, row_bytes);
            }
        }
        LNV_D12_COM(t->init_res, Unmap, 0u, NULL);
        t->init_row_pitch = (uint32_t)dst_pitch;
        t->init_layer_stride = (uint64_t)layer_stride;
        if (lnv_d12_push_init_(d, true, t) != LNV_OK) {
            lnv_d12_texture_free_(d, t);
            return lnv_context_fail(d->ctx, LNV_ERR_OUT_OF_MEMORY, "D3D12: out of memory");
        }
        t->init_pending = true;
    }

    *out = LNV_D12_NATIVE(t);
    return LNV_OK;
}

static void lnv_d12_texture_destroy(void *self, LnvGpuNative n)
{
    lnv_d12_texture_free_(lnv_d12_(self), LNV_D12_PTR(LnvD12Texture_, n));
}

/* ==== Shaders, Samplers, Pipelines (Part 3 adds sampler heap, root sig & PSO) =============== */

static LnvResult lnv_d12_shader_create(void *self, const LnvGpuShaderDesc *desc, LnvGpuNative *out)
{
    LnvD12_ *d = lnv_d12_(self);
    LnvD12Shader_ *s;
    if (desc->format != LNV_GPU_SHADER_DXIL) {
        return lnv_context_fail(d->ctx, LNV_ERR_UNSUPPORTED, "D3D12: shaders must be DXIL (SM 6.0)");
    }
    s = (LnvD12Shader_ *)lnv_alloc(d->allocator, sizeof(LnvD12Shader_), LNV_ALIGNOF(LnvD12Shader_));
    if (s == NULL) return lnv_context_fail(d->ctx, LNV_ERR_OUT_OF_MEMORY, "D3D12: out of memory");
    memset(s, 0, sizeof(*s));
    s->stage = desc->stage;
    s->bytecode = lnv_alloc(d->allocator, desc->code_size, 16u);
    if (s->bytecode == NULL) {
        lnv_free(d->allocator, s, sizeof(LnvD12Shader_), LNV_ALIGNOF(LnvD12Shader_));
        return lnv_context_fail(d->ctx, LNV_ERR_OUT_OF_MEMORY, "D3D12: out of memory");
    }
    memcpy(s->bytecode, desc->code, desc->code_size);
    s->bytecode_size = desc->code_size;
    s->binding_count = desc->binding_count;
    if (desc->binding_count > 0u) {
        memcpy(s->bindings, desc->bindings, (size_t)desc->binding_count * sizeof(LnvGpuBindingDecl));
    }
    s->workgroup_size[0] = desc->workgroup_size[0];
    s->workgroup_size[1] = desc->workgroup_size[1];
    s->workgroup_size[2] = desc->workgroup_size[2];
    s->flags = desc->flags;
    *out = LNV_D12_NATIVE(s);
    return LNV_OK;
}

static void lnv_d12_shader_destroy(void *self, LnvGpuNative n)
{
    LnvD12_ *d = lnv_d12_(self);
    LnvD12Shader_ *s = LNV_D12_PTR(LnvD12Shader_, n);
    if (s == NULL) return;
    if (s->bytecode != NULL) lnv_free(d->allocator, s->bytecode, s->bytecode_size, 16u);
    lnv_free(d->allocator, s, sizeof(LnvD12Shader_), LNV_ALIGNOF(LnvD12Shader_));
}

/* ==== Samplers (global deduplicated shader-visible heap, 2048 cap, ADR-0019 §4.2) =========== */

static uint64_t lnv_d12_fnv1a_(const void *data, size_t size)
{
    const unsigned char *p = (const unsigned char *)data;
    uint64_t h = 14695981039346656037ull;
    size_t i;
    for (i = 0u; i < size; ++i) {
        h ^= (uint64_t)p[i];
        h *= 1099511628211ull;
    }
    return h;
}

static D3D12_COMPARISON_FUNC lnv_d12_compare_(LnvGpuCompareOp op)
{
    switch (op) {
    case LNV_GPU_COMPARE_NEVER: return D3D12_COMPARISON_FUNC_NEVER;
    case LNV_GPU_COMPARE_LESS: return D3D12_COMPARISON_FUNC_LESS;
    case LNV_GPU_COMPARE_EQUAL: return D3D12_COMPARISON_FUNC_EQUAL;
    case LNV_GPU_COMPARE_LESS_EQUAL: return D3D12_COMPARISON_FUNC_LESS_EQUAL;
    case LNV_GPU_COMPARE_GREATER: return D3D12_COMPARISON_FUNC_GREATER;
    case LNV_GPU_COMPARE_NOT_EQUAL: return D3D12_COMPARISON_FUNC_NOT_EQUAL;
    case LNV_GPU_COMPARE_GREATER_EQUAL: return D3D12_COMPARISON_FUNC_GREATER_EQUAL;
    case LNV_GPU_COMPARE_ALWAYS: return D3D12_COMPARISON_FUNC_ALWAYS;
    default: return D3D12_COMPARISON_FUNC_NEVER;
    }
}

static D3D12_STENCIL_OP lnv_d12_stencil_op_(LnvGpuStencilOp op)
{
    switch (op) {
    case LNV_GPU_STENCIL_ZERO: return D3D12_STENCIL_OP_ZERO;
    case LNV_GPU_STENCIL_REPLACE: return D3D12_STENCIL_OP_REPLACE;
    case LNV_GPU_STENCIL_INCR_CLAMP: return D3D12_STENCIL_OP_INCR_SAT;
    case LNV_GPU_STENCIL_DECR_CLAMP: return D3D12_STENCIL_OP_DECR_SAT;
    case LNV_GPU_STENCIL_INVERT: return D3D12_STENCIL_OP_INVERT;
    case LNV_GPU_STENCIL_INCR_WRAP: return D3D12_STENCIL_OP_INCR;
    case LNV_GPU_STENCIL_DECR_WRAP: return D3D12_STENCIL_OP_DECR;
    default: return D3D12_STENCIL_OP_KEEP;
    }
}

static D3D12_TEXTURE_ADDRESS_MODE lnv_d12_address_(LnvGpuAddressMode m)
{
    return m == LNV_GPU_ADDRESS_REPEAT        ? D3D12_TEXTURE_ADDRESS_MODE_WRAP
         : m == LNV_GPU_ADDRESS_MIRROR_REPEAT ? D3D12_TEXTURE_ADDRESS_MODE_MIRROR
                                              : D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
}

static DXGI_FORMAT lnv_d12_vertex_format_(LnvGpuVertexFormat f)
{
    switch (f) {
    case LNV_GPU_VERTEX_FLOAT: return DXGI_FORMAT_R32_FLOAT;
    case LNV_GPU_VERTEX_FLOAT2: return DXGI_FORMAT_R32G32_FLOAT;
    case LNV_GPU_VERTEX_FLOAT3: return DXGI_FORMAT_R32G32B32_FLOAT;
    case LNV_GPU_VERTEX_FLOAT4: return DXGI_FORMAT_R32G32B32A32_FLOAT;
    case LNV_GPU_VERTEX_UNORM8X4: return DXGI_FORMAT_R8G8B8A8_UNORM;
    case LNV_GPU_VERTEX_UINT8X4: return DXGI_FORMAT_R8G8B8A8_UINT;
    case LNV_GPU_VERTEX_UNORM16X2: return DXGI_FORMAT_R16G16_UNORM;
    case LNV_GPU_VERTEX_UINT32: return DXGI_FORMAT_R32_UINT;
    default: return DXGI_FORMAT_UNKNOWN;
    }
}

static D3D12_BLEND lnv_d12_blend_(LnvGpuBlendFactor f)
{
    switch (f) {
    case LNV_GPU_BLEND_ZERO: return D3D12_BLEND_ZERO;
    case LNV_GPU_BLEND_ONE: return D3D12_BLEND_ONE;
    case LNV_GPU_BLEND_SRC_COLOR: return D3D12_BLEND_SRC_COLOR;
    case LNV_GPU_BLEND_ONE_MINUS_SRC_COLOR: return D3D12_BLEND_INV_SRC_COLOR;
    case LNV_GPU_BLEND_SRC_ALPHA: return D3D12_BLEND_SRC_ALPHA;
    case LNV_GPU_BLEND_ONE_MINUS_SRC_ALPHA: return D3D12_BLEND_INV_SRC_ALPHA;
    case LNV_GPU_BLEND_DST_COLOR: return D3D12_BLEND_DEST_COLOR;
    case LNV_GPU_BLEND_ONE_MINUS_DST_COLOR: return D3D12_BLEND_INV_DEST_COLOR;
    case LNV_GPU_BLEND_DST_ALPHA: return D3D12_BLEND_DEST_ALPHA;
    case LNV_GPU_BLEND_ONE_MINUS_DST_ALPHA: return D3D12_BLEND_INV_DEST_ALPHA;
    default: return D3D12_BLEND_ONE;
    }
}

static D3D12_BLEND_OP lnv_d12_blend_op_(LnvGpuBlendOp op)
{
    switch (op) {
    case LNV_GPU_BLEND_OP_SUBTRACT: return D3D12_BLEND_OP_SUBTRACT;
    case LNV_GPU_BLEND_OP_REVERSE_SUBTRACT: return D3D12_BLEND_OP_REV_SUBTRACT;
    case LNV_GPU_BLEND_OP_MIN: return D3D12_BLEND_OP_MIN;
    case LNV_GPU_BLEND_OP_MAX: return D3D12_BLEND_OP_MAX;
    default: return D3D12_BLEND_OP_ADD;
    }
}

static UINT8 lnv_d12_write_mask_(uint32_t m)
{
    UINT8 out = 0u;
    if (m == 0u) return D3D12_COLOR_WRITE_ENABLE_ALL;
    if ((m & LNV_GPU_WRITE_R) != 0u) out |= D3D12_COLOR_WRITE_ENABLE_RED;
    if ((m & LNV_GPU_WRITE_G) != 0u) out |= D3D12_COLOR_WRITE_ENABLE_GREEN;
    if ((m & LNV_GPU_WRITE_B) != 0u) out |= D3D12_COLOR_WRITE_ENABLE_BLUE;
    if ((m & LNV_GPU_WRITE_A) != 0u) out |= D3D12_COLOR_WRITE_ENABLE_ALPHA;
    return out;
}

static D3D_PRIMITIVE_TOPOLOGY lnv_d12_topology_(LnvGpuTopology t)
{
    switch (t) {
    case LNV_GPU_TOPOLOGY_TRIANGLE_STRIP: return D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP;
    case LNV_GPU_TOPOLOGY_LINE_LIST: return D3D_PRIMITIVE_TOPOLOGY_LINELIST;
    case LNV_GPU_TOPOLOGY_LINE_STRIP: return D3D_PRIMITIVE_TOPOLOGY_LINESTRIP;
    case LNV_GPU_TOPOLOGY_POINT_LIST: return D3D_PRIMITIVE_TOPOLOGY_POINTLIST;
    default: return D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST;
    }
}

static D3D12_PRIMITIVE_TOPOLOGY_TYPE lnv_d12_topology_type_(LnvGpuTopology t)
{
    switch (t) {
    case LNV_GPU_TOPOLOGY_LINE_LIST:
    case LNV_GPU_TOPOLOGY_LINE_STRIP: return D3D12_PRIMITIVE_TOPOLOGY_TYPE_LINE;
    case LNV_GPU_TOPOLOGY_POINT_LIST: return D3D12_PRIMITIVE_TOPOLOGY_TYPE_POINT;
    default: return D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    }
}

static uint32_t lnv_d12_f32_bits_(float v)
{
    uint32_t bits = 0u;
    if (v == 0.0f) v = 0.0f; /* normalize -0.0f to +0.0f for canonical deduplication */
    memcpy(&bits, &v, sizeof(bits));
    return bits;
}

static void lnv_d12_sampler_key_(const LnvGpuSamplerDesc *desc, LnvD12SamplerKey_ *out)
{
    memset(out, 0, sizeof(*out));
    out->min_filter = (uint8_t)desc->min_filter;
    out->mag_filter = (uint8_t)desc->mag_filter;
    out->mip_filter = (uint8_t)desc->mip_filter;
    out->address_u = (uint8_t)desc->address_u;
    out->address_v = (uint8_t)desc->address_v;
    out->address_w = (uint8_t)desc->address_w;
    out->max_anisotropy = (uint8_t)(desc->max_anisotropy != 0u ? desc->max_anisotropy : 1u);
    out->compare = (uint8_t)desc->compare;
    out->min_lod_bits = lnv_d12_f32_bits_(desc->min_lod);
    out->max_lod_bits = lnv_d12_f32_bits_(desc->max_lod);
}

static void lnv_d12_sampler_rehash_(LnvD12_ *d)
{
    uint32_t mask = LNV_D12_SAMPLER_HT_SIZE - 1u;
    uint32_t slot;
    memset(d->sampler_ht, 0xFF, LNV_D12_SAMPLER_HT_SIZE * sizeof(uint16_t));
    d->sampler_tombstones = 0u;
    for (slot = 0u; slot < d->sampler_used; ++slot) {
        uint32_t idx, probe;
        if (d->sampler_slots[slot].refs == 0u) continue;
        idx = (uint32_t)(lnv_d12_fnv1a_(&d->sampler_slots[slot].key, sizeof(LnvD12SamplerKey_)) & mask);
        for (probe = 0u; probe < LNV_D12_SAMPLER_HT_SIZE; ++probe) {
            if (d->sampler_ht[idx] == 0xFFFFu) {
                d->sampler_ht[idx] = (uint16_t)slot;
                break;
            }
            idx = (idx + 1u) & mask;
        }
    }
}

static LnvResult lnv_d12_sampler_create(void *self, const LnvGpuSamplerDesc *desc, LnvGpuNative *out)
{
    LnvD12_ *d = lnv_d12_(self);
    LnvD12SamplerKey_ key;
    uint32_t mask = LNV_D12_SAMPLER_HT_SIZE - 1u;
    uint32_t idx, probe, first_tomb = UINT32_MAX, slot;
    D3D12_SAMPLER_DESC sd;
    D3D12_CPU_DESCRIPTOR_HANDLE cpu_h;
    bool cmp;

    /* Rehash when tombstones + live entries exceed 75% load to prevent table saturation (30#2). */
    if (d->sampler_tombstones > 0u &&
        (d->sampler_count + d->sampler_tombstones) >= (LNV_D12_SAMPLER_HT_SIZE * 3u) / 4u) {
        lnv_d12_sampler_rehash_(d);
    }

    lnv_d12_sampler_key_(desc, &key);
    idx = (uint32_t)(lnv_d12_fnv1a_(&key, sizeof(key)) & mask);
    for (probe = 0u; probe < LNV_D12_SAMPLER_HT_SIZE; ++probe) {
        uint16_t e = d->sampler_ht[idx];
        if (e == 0xFFFFu) break;
        if (e == 0xFFFEu) {
            if (first_tomb == UINT32_MAX) first_tomb = idx;
        } else if (memcmp(&d->sampler_slots[e].key, &key, sizeof(key)) == 0) {
            d->sampler_slots[e].refs++;
            *out = (LnvGpuNative)((uint32_t)e + 1u);
            return LNV_OK;
        }
        idx = (idx + 1u) & mask;
    }
    if (probe == LNV_D12_SAMPLER_HT_SIZE && first_tomb == UINT32_MAX) {
        return lnv_context_fail(d->ctx, LNV_ERR_LIMIT_EXCEEDED, "D3D12: sampler hash table full");
    }

    if (d->sampler_count >= LNV_D12_MAX_SAMPLERS) {
        return lnv_context_fail(d->ctx, LNV_ERR_LIMIT_EXCEEDED,
                                "D3D12: unique sampler limit (%u) exceeded", (unsigned)LNV_D12_MAX_SAMPLERS);
    }
    if (d->sampler_free_count > 0u) {
        slot = d->sampler_free[--d->sampler_free_count];
    } else {
        slot = d->sampler_used++;
    }

    memset(&sd, 0, sizeof(sd));
    cmp = desc->compare != LNV_GPU_COMPARE_NONE;
    if (key.max_anisotropy > 1u) {
        sd.Filter = cmp ? D3D12_FILTER_COMPARISON_ANISOTROPIC : D3D12_FILTER_ANISOTROPIC;
    } else {
        sd.Filter = D3D12_ENCODE_BASIC_FILTER(
            desc->min_filter == LNV_GPU_FILTER_LINEAR ? D3D12_FILTER_TYPE_LINEAR : D3D12_FILTER_TYPE_POINT,
            desc->mag_filter == LNV_GPU_FILTER_LINEAR ? D3D12_FILTER_TYPE_LINEAR : D3D12_FILTER_TYPE_POINT,
            desc->mip_filter == LNV_GPU_FILTER_LINEAR ? D3D12_FILTER_TYPE_LINEAR : D3D12_FILTER_TYPE_POINT,
            cmp ? D3D12_FILTER_REDUCTION_TYPE_COMPARISON : D3D12_FILTER_REDUCTION_TYPE_STANDARD);
    }
    sd.AddressU = lnv_d12_address_(desc->address_u);
    sd.AddressV = lnv_d12_address_(desc->address_v);
    sd.AddressW = lnv_d12_address_(desc->address_w);
    sd.MaxAnisotropy = key.max_anisotropy;
    sd.ComparisonFunc = cmp ? lnv_d12_compare_(desc->compare) : D3D12_COMPARISON_FUNC_NEVER;
    sd.MinLOD = desc->min_lod;
    sd.MaxLOD = desc->max_lod;

    cpu_h.ptr = d->gpu_sampler_cpu_start.ptr + (SIZE_T)slot * (SIZE_T)d->sampler_stride;
    LNV_D12_COM(d->device, CreateSampler, &sd, cpu_h);

    d->sampler_slots[slot].key = key;
    d->sampler_slots[slot].refs = 1u;
    if (first_tomb != UINT32_MAX) {
        d->sampler_ht[first_tomb] = (uint16_t)slot;
        if (d->sampler_tombstones > 0u) d->sampler_tombstones--;
    } else {
        d->sampler_ht[idx] = (uint16_t)slot;
    }
    d->sampler_count++;
    *out = (LnvGpuNative)(slot + 1u);
    return LNV_OK;
}

static void lnv_d12_sampler_destroy(void *self, LnvGpuNative n)
{
    LnvD12_ *d = lnv_d12_(self);
    uint32_t slot, mask, idx, probe;
    LnvD12SamplerKey_ key;
    if (n == 0u || d->sampler_slots == NULL) return;
    slot = (uint32_t)(n - 1u);
    if (slot >= LNV_D12_MAX_SAMPLERS || d->sampler_slots[slot].refs == 0u) return;
    if (--d->sampler_slots[slot].refs > 0u) return;

    key = d->sampler_slots[slot].key;
    mask = LNV_D12_SAMPLER_HT_SIZE - 1u;
    idx = (uint32_t)(lnv_d12_fnv1a_(&key, sizeof(key)) & mask);
    for (probe = 0u; probe < LNV_D12_SAMPLER_HT_SIZE; ++probe) {
        uint16_t e = d->sampler_ht[idx];
        if (e == 0xFFFFu) break;
        if (e == (uint16_t)slot) {
            d->sampler_ht[idx] = 0xFFFEu;
            d->sampler_tombstones++;
            break;
        }
        idx = (idx + 1u) & mask;
    }
    d->sampler_free[d->sampler_free_count++] = (uint16_t)slot;
    if (--d->sampler_count == 0u) {
        memset(d->sampler_ht, 0xFF, LNV_D12_SAMPLER_HT_SIZE * sizeof(uint16_t));
        d->sampler_tombstones = 0u;
    }
}

/* ==== Root signature auto-derivation & cache (ADR-0019 §4.3 & §8.2 Rev-OQ-2) ================ */

static D3D12_DESCRIPTOR_RANGE_TYPE lnv_d12_range_type_(LnvGpuBindingKind k)
{
    switch (k) {
    case LNV_GPU_BINDING_UNIFORM_BUFFER: return D3D12_DESCRIPTOR_RANGE_TYPE_CBV;
    case LNV_GPU_BINDING_STORAGE_BUFFER_RW:
    case LNV_GPU_BINDING_STORAGE_TEXTURE:
    case LNV_GPU_BINDING_STORAGE_TEXTURE_ARRAY: return D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
    case LNV_GPU_BINDING_SAMPLER: return D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER;
    default: return D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
    }
}

static void lnv_d12_rs_cache_destroy_(LnvD12_ *d)
{
    size_t i;
    for (i = 0u; i < d->rs_cache_count; ++i) {
        LNV_D12_RELEASE(d->rs_cache[i].root_sig);
        if (d->rs_cache[i].key_bytes != NULL) {
            lnv_free(d->allocator, d->rs_cache[i].key_bytes, d->rs_cache[i].key_size, 8u);
        }
    }
    if (d->rs_cache != NULL) {
        size_t bytes = 0;
        (void)lnv_mul_overflow_size(d->rs_cache_cap, sizeof(LnvD12RsCacheEntry_), &bytes);
        lnv_free(d->allocator, d->rs_cache, bytes, LNV_ALIGNOF(LnvD12RsCacheEntry_));
        d->rs_cache = NULL;
    }
    d->rs_cache_count = d->rs_cache_cap = 0u;
}

typedef struct LnvD12RsKeyRange_ {
    uint32_t type;
    uint32_t count;
    uint32_t base_reg;
    uint32_t offset;
} LnvD12RsKeyRange_;

typedef struct LnvD12RsKeyParam_ {
    uint32_t visibility;
    uint32_t range_count;
} LnvD12RsKeyParam_;

static LnvResult lnv_d12_build_root_sig_(LnvD12_ *d, const LnvD12Shader_ *sh0, const LnvD12Shader_ *sh1,
                                         bool is_compute, LnvD12RootTable_ *out_tables, uint32_t *out_table_count,
                                         LnvD12RootSampler_ *out_samplers, uint32_t *out_sampler_count,
                                         ID3D12RootSignature **out_rs)
{
    D3D12_ROOT_PARAMETER params[LNV_D12_MAX_ROOT_TABLES + LNV_D12_MAX_ROOT_SAMPLERS];
    D3D12_DESCRIPTOR_RANGE ranges[LNV_GPU_MAX_BIND_GROUPS * LNV_GPU_MAX_BINDINGS_PER_GROUP * 2u];
    uint32_t param_count = 0u;
    uint32_t range_cursor = 0u;
    const LnvD12Shader_ *stages[2];
    D3D12_SHADER_VISIBILITY vis[2];
    D3D12_ROOT_SIGNATURE_FLAGS rs_flags;
    uint32_t s, g, i, j;

    *out_table_count = 0u;
    *out_sampler_count = 0u;
    *out_rs = NULL;

    stages[0] = sh0;
    stages[1] = is_compute ? NULL : sh1;
    if (is_compute) {
        vis[0] = D3D12_SHADER_VISIBILITY_ALL;
        vis[1] = D3D12_SHADER_VISIBILITY_ALL;
        rs_flags = D3D12_ROOT_SIGNATURE_FLAG_NONE;
    } else {
        vis[0] = D3D12_SHADER_VISIBILITY_VERTEX;
        vis[1] = D3D12_SHADER_VISIBILITY_PIXEL;
        rs_flags = D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT |
                   D3D12_ROOT_SIGNATURE_FLAG_DENY_HULL_SHADER_ROOT_ACCESS |
                   D3D12_ROOT_SIGNATURE_FLAG_DENY_DOMAIN_SHADER_ROOT_ACCESS |
                   D3D12_ROOT_SIGNATURE_FLAG_DENY_GEOMETRY_SHADER_ROOT_ACCESS;
        if (sh1 == NULL) rs_flags |= D3D12_ROOT_SIGNATURE_FLAG_DENY_PIXEL_SHADER_ROOT_ACCESS;
    }

    /* 1. Per-(stage, group) CBV/SRV/UAV tables: avoids cross-stage register overlap and Tier-1 holes. */
    for (s = 0u; s < 2u; ++s) {
        const LnvD12Shader_ *sh = stages[s];
        if (sh == NULL) continue;
        for (g = 0u; g < LNV_GPU_MAX_BIND_GROUPS; ++g) {
            LnvGpuBindingDecl items[LNV_GPU_MAX_BINDINGS_PER_GROUP];
            uint32_t n = 0u;
            for (i = 0u; i < sh->binding_count; ++i) {
                const LnvGpuBindingDecl *b = &sh->bindings[i];
                if (b->group == g && b->kind != LNV_GPU_BINDING_SAMPLER) {
                    items[n++] = *b;
                }
            }
            if (n == 0u) continue;
            /* Insertion sort by (range_type, slot) so consecutive registers merge into tight ranges. */
            for (i = 1u; i < n; ++i) {
                LnvGpuBindingDecl key = items[i];
                uint32_t key_rt = (uint32_t)lnv_d12_range_type_(key.kind);
                j = i;
                while (j > 0u) {
                    uint32_t prev_rt = (uint32_t)lnv_d12_range_type_(items[j - 1u].kind);
                    if (prev_rt < key_rt || (prev_rt == key_rt && items[j - 1u].slot <= key.slot)) break;
                    items[j] = items[j - 1u];
                    j--;
                }
                items[j] = key;
            }
            {
                LnvD12RootTable_ *tbl = &out_tables[(*out_table_count)++];
                uint32_t first_range = range_cursor;
                uint16_t tbl_off = 0u;
                memset(tbl, 0, sizeof(*tbl));
                tbl->root_idx = (uint8_t)param_count;
                tbl->group = (uint8_t)g;
                tbl->stage_idx = (uint8_t)s;
                for (i = 0u; i < n; ++i) {
                    D3D12_DESCRIPTOR_RANGE_TYPE rt = lnv_d12_range_type_(items[i].kind);
                    bool merged = false;
                    if (range_cursor > first_range) {
                        D3D12_DESCRIPTOR_RANGE *prev = &ranges[range_cursor - 1u];
                        if (prev->RangeType == rt && prev->BaseShaderRegister + prev->NumDescriptors == items[i].slot) {
                            prev->NumDescriptors++;
                            merged = true;
                        }
                    }
                    if (!merged) {
                        D3D12_DESCRIPTOR_RANGE *nr = &ranges[range_cursor++];
                        memset(nr, 0, sizeof(*nr));
                        nr->RangeType = rt;
                        nr->NumDescriptors = 1u;
                        nr->BaseShaderRegister = items[i].slot;
                        nr->RegisterSpace = 0u;
                        nr->OffsetInDescriptorsFromTableStart = tbl_off;
                    }
                    tbl->entries[tbl->entry_count].binding = (uint8_t)items[i].binding;
                    tbl->entries[tbl->entry_count].kind = (uint8_t)items[i].kind;
                    tbl->entries[tbl->entry_count].table_offset = tbl_off;
                    tbl->entry_count++;
                    tbl_off++;
                }
                tbl->total_descs = tbl_off;
                memset(&params[param_count], 0, sizeof(params[param_count]));
                params[param_count].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
                params[param_count].DescriptorTable.NumDescriptorRanges = range_cursor - first_range;
                params[param_count].DescriptorTable.pDescriptorRanges = &ranges[first_range];
                params[param_count].ShaderVisibility = vis[s];
                param_count++;
            }
        }
    }

    /* 2. Per-(stage, s#) single-slot Sampler tables pointing directly into the global 2048 heap (Rev-OQ-2). */
    for (s = 0u; s < 2u; ++s) {
        const LnvD12Shader_ *sh = stages[s];
        LnvGpuBindingDecl smps[LNV_GPU_MAX_SAMPLER_SLOTS];
        uint32_t n = 0u;
        if (sh == NULL) continue;
        for (i = 0u; i < sh->binding_count; ++i) {
            if (sh->bindings[i].kind == LNV_GPU_BINDING_SAMPLER && n < LNV_GPU_MAX_SAMPLER_SLOTS) {
                smps[n++] = sh->bindings[i];
            }
        }
        for (i = 1u; i < n; ++i) {
            LnvGpuBindingDecl key = smps[i];
            j = i;
            while (j > 0u && smps[j - 1u].slot > key.slot) {
                smps[j] = smps[j - 1u];
                j--;
            }
            smps[j] = key;
        }
        for (i = 0u; i < n; ++i) {
            D3D12_DESCRIPTOR_RANGE *nr = &ranges[range_cursor++];
            LnvD12RootSampler_ *rs = &out_samplers[(*out_sampler_count)++];
            memset(nr, 0, sizeof(*nr));
            nr->RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER;
            nr->NumDescriptors = 1u;
            nr->BaseShaderRegister = smps[i].slot;
            nr->RegisterSpace = 0u;
            nr->OffsetInDescriptorsFromTableStart = 0u;
            rs->root_idx = (uint8_t)param_count;
            rs->group = (uint8_t)smps[i].group;
            rs->binding = (uint8_t)smps[i].binding;
            rs->stage_idx = (uint8_t)s;
            memset(&params[param_count], 0, sizeof(params[param_count]));
            params[param_count].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
            params[param_count].DescriptorTable.NumDescriptorRanges = 1u;
            params[param_count].DescriptorTable.pDescriptorRanges = nr;
            params[param_count].ShaderVisibility = vis[s];
            param_count++;
        }
    }

    /* 3. Canonicalize key and look up in d->rs_cache. */
    {
        size_t key_size = sizeof(uint32_t) * 2u;
        size_t tmp_sz = 0, p_bytes = 0, r_bytes = 0;
        unsigned char *key_buf = NULL;
        unsigned char *wp;
        uint64_t hash;
        size_t ci;
        D3D12_ROOT_SIGNATURE_DESC rsd;
        ID3DBlob *blob = NULL, *err = NULL;
        ID3D12RootSignature *root_sig = NULL;
        HRESULT hr;

        if (lnv_mul_overflow_size((size_t)param_count, sizeof(LnvD12RsKeyParam_), &p_bytes) ||
            lnv_mul_overflow_size((size_t)range_cursor, sizeof(LnvD12RsKeyRange_), &r_bytes) ||
            lnv_add_overflow_size(key_size, p_bytes, &tmp_sz) || lnv_add_overflow_size(tmp_sz, r_bytes, &key_size)) {
            return lnv_context_fail(d->ctx, LNV_ERR_OUT_OF_MEMORY, "D3D12: root signature key overflow");
        }
        key_buf = (unsigned char *)lnv_alloc(d->allocator, key_size, 8u);
        if (key_buf == NULL) return lnv_context_fail(d->ctx, LNV_ERR_OUT_OF_MEMORY, "D3D12: out of memory");
        wp = key_buf;
        {
            uint32_t hdr[2];
            hdr[0] = (uint32_t)rs_flags;
            hdr[1] = param_count;
            memcpy(wp, hdr, sizeof(hdr));
            wp += sizeof(hdr);
        }
        for (i = 0u; i < param_count; ++i) {
            LnvD12RsKeyParam_ kp;
            kp.visibility = (uint32_t)params[i].ShaderVisibility;
            kp.range_count = params[i].DescriptorTable.NumDescriptorRanges;
            memcpy(wp, &kp, sizeof(kp));
            wp += sizeof(kp);
            for (j = 0u; j < kp.range_count; ++j) {
                const D3D12_DESCRIPTOR_RANGE *rr = &params[i].DescriptorTable.pDescriptorRanges[j];
                LnvD12RsKeyRange_ kr;
                kr.type = (uint32_t)rr->RangeType;
                kr.count = rr->NumDescriptors;
                kr.base_reg = rr->BaseShaderRegister;
                kr.offset = rr->OffsetInDescriptorsFromTableStart;
                memcpy(wp, &kr, sizeof(kr));
                wp += sizeof(kr);
            }
        }
        hash = lnv_d12_fnv1a_(key_buf, key_size);
        for (ci = 0u; ci < d->rs_cache_count; ++ci) {
            if (d->rs_cache[ci].hash == hash && d->rs_cache[ci].key_size == key_size &&
                memcmp(d->rs_cache[ci].key_bytes, key_buf, key_size) == 0) {
                lnv_free(d->allocator, key_buf, key_size, 8u);
                *out_rs = d->rs_cache[ci].root_sig;
                (void)LNV_D12_COM0(*out_rs, AddRef);
                return LNV_OK;
            }
        }

        memset(&rsd, 0, sizeof(rsd));
        rsd.NumParameters = param_count;
        rsd.pParameters = param_count > 0u ? params : NULL;
        rsd.Flags = rs_flags;
        hr = d->pfn_serialize_rs(&rsd, D3D_ROOT_SIGNATURE_VERSION_1_0, &blob, &err);
        if (err != NULL) LNV_D12_RELEASE(err);
        if (FAILED(hr) || blob == NULL) {
            lnv_free(d->allocator, key_buf, key_size, 8u);
            return lnv_d12_result_(d, FAILED(hr) ? hr : E_FAIL, "D3D12SerializeRootSignature");
        }
        hr = LNV_D12_COM(d->device, CreateRootSignature, d->node_mask, LNV_D12_COM0(blob, GetBufferPointer),
                         LNV_D12_COM0(blob, GetBufferSize), LNV_D12_REF(IID_ID3D12RootSignature), (void **)&root_sig);
        LNV_D12_RELEASE(blob);
        if (FAILED(hr) || root_sig == NULL) {
            lnv_free(d->allocator, key_buf, key_size, 8u);
            return lnv_d12_result_(d, FAILED(hr) ? hr : E_FAIL, "CreateRootSignature");
        }

        if (d->rs_cache_count == d->rs_cache_cap) {
            size_t next_cap = d->rs_cache_cap != 0u ? d->rs_cache_cap * 2u : 16u;
            size_t old_b = 0, new_b = 0;
            LnvD12RsCacheEntry_ *nc;
            if (next_cap > d->rs_cache_cap &&
                !lnv_mul_overflow_size(d->rs_cache_cap, sizeof(LnvD12RsCacheEntry_), &old_b) &&
                !lnv_mul_overflow_size(next_cap, sizeof(LnvD12RsCacheEntry_), &new_b)) {
                nc = (LnvD12RsCacheEntry_ *)lnv_realloc(d->allocator, d->rs_cache, old_b, new_b,
                                                        LNV_ALIGNOF(LnvD12RsCacheEntry_));
                if (nc != NULL) {
                    d->rs_cache = nc;
                    d->rs_cache_cap = next_cap;
                }
            }
        }
        if (d->rs_cache_count < d->rs_cache_cap) {
            LnvD12RsCacheEntry_ *e = &d->rs_cache[d->rs_cache_count++];
            e->hash = hash;
            e->key_bytes = key_buf;
            e->key_size = key_size;
            e->root_sig = root_sig;
            (void)LNV_D12_COM0(root_sig, AddRef);
        } else {
            lnv_free(d->allocator, key_buf, key_size, 8u);
        }
        *out_rs = root_sig;
    }
    return LNV_OK;
}

/* ==== Graphics pipelines ==================================================================== */

static void lnv_d12_pipeline_free_(LnvD12_ *d, LnvD12Pipeline_ *p)
{
    if (p == NULL) return;
    LNV_D12_RELEASE(p->pso);
    LNV_D12_RELEASE(p->root_sig);
    lnv_free(d->allocator, p, sizeof(LnvD12Pipeline_), LNV_ALIGNOF(LnvD12Pipeline_));
}

static LnvResult lnv_d12_pipeline_create(void *self, const LnvGpuPipelineDesc *desc, LnvGpuNative vsn, LnvGpuNative fsn,
                                         LnvGpuNative *out)
{
    LnvD12_ *d = lnv_d12_(self);
    const LnvD12Shader_ *vs = LNV_D12_PTR(const LnvD12Shader_, vsn);
    const LnvD12Shader_ *ps = fsn != 0u ? LNV_D12_PTR(const LnvD12Shader_, fsn) : NULL;
    LnvD12Pipeline_ *p;
    D3D12_INPUT_ELEMENT_DESC inputs[LNV_GPU_MAX_VERTEX_ATTRIBUTES];
    D3D12_GRAPHICS_PIPELINE_STATE_DESC gpso;
    uint32_t i;
    HRESULT hr;
    LnvResult r;

    p = (LnvD12Pipeline_ *)lnv_alloc(d->allocator, sizeof(LnvD12Pipeline_), LNV_ALIGNOF(LnvD12Pipeline_));
    if (p == NULL) return lnv_context_fail(d->ctx, LNV_ERR_OUT_OF_MEMORY, "D3D12: out of memory");
    memset(p, 0, sizeof(*p));
    p->topology = lnv_d12_topology_(desc->topology);
    p->vb_count = desc->vertex_buffer_count;
    for (i = 0u; i < desc->vertex_buffer_count; ++i) p->strides[i] = desc->vertex_buffers[i].stride;

    r = lnv_d12_build_root_sig_(d, vs, ps, false, p->tables, &p->table_count, p->samplers, &p->sampler_count,
                                &p->root_sig);
    if (r != LNV_OK) {
        lnv_d12_pipeline_free_(d, p);
        return r;
    }

    memset(&gpso, 0, sizeof(gpso));
    gpso.pRootSignature = p->root_sig;
    gpso.VS.pShaderBytecode = vs->bytecode;
    gpso.VS.BytecodeLength = vs->bytecode_size;
    if (ps != NULL) {
        gpso.PS.pShaderBytecode = ps->bytecode;
        gpso.PS.BytecodeLength = ps->bytecode_size;
    }

    gpso.BlendState.AlphaToCoverageEnable = FALSE;
    gpso.BlendState.IndependentBlendEnable = desc->color_target_count > 1u ? TRUE : FALSE;
    for (i = 0u; i < desc->color_target_count; ++i) {
        const LnvGpuColorTarget *ct = &desc->color_targets[i];
        D3D12_RENDER_TARGET_BLEND_DESC *rtb = &gpso.BlendState.RenderTarget[i];
        rtb->BlendEnable = ct->blend.enabled ? TRUE : FALSE;
        rtb->SrcBlend = lnv_d12_blend_(ct->blend.src_color);
        rtb->DestBlend = lnv_d12_blend_(ct->blend.dst_color);
        rtb->BlendOp = lnv_d12_blend_op_(ct->blend.color_op);
        rtb->SrcBlendAlpha = lnv_d12_blend_(ct->blend.src_alpha);
        rtb->DestBlendAlpha = lnv_d12_blend_(ct->blend.dst_alpha);
        rtb->BlendOpAlpha = lnv_d12_blend_op_(ct->blend.alpha_op);
        rtb->RenderTargetWriteMask = lnv_d12_write_mask_(ct->write_mask);
        gpso.RTVFormats[i] = lnv_d12_format_(ct->format);
    }
    gpso.NumRenderTargets = desc->color_target_count;
    gpso.SampleMask = 0xFFFFFFFFu;

    gpso.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    gpso.RasterizerState.CullMode = desc->cull_mode == LNV_GPU_CULL_FRONT ? D3D12_CULL_MODE_FRONT
                                  : desc->cull_mode == LNV_GPU_CULL_BACK  ? D3D12_CULL_MODE_BACK
                                                                          : D3D12_CULL_MODE_NONE;
    gpso.RasterizerState.FrontCounterClockwise = desc->front_face == LNV_GPU_FRONT_CCW ? TRUE : FALSE;
    gpso.RasterizerState.DepthClipEnable = TRUE;
    gpso.RasterizerState.MultisampleEnable = desc->sample_count > 1u ? TRUE : FALSE;

    gpso.DepthStencilState.DepthEnable = FALSE;
    gpso.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ZERO;
    gpso.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_ALWAYS;
    gpso.DepthStencilState.StencilEnable = FALSE;
    gpso.DSVFormat = DXGI_FORMAT_UNKNOWN;
    if (desc->depth_stencil != NULL && desc->depth_stencil->format != LNV_GPU_FORMAT_UNDEFINED) {
        const LnvGpuDepthStencilState *ds = desc->depth_stencil;
        gpso.DSVFormat = lnv_d12_format_(ds->format);
        gpso.DepthStencilState.DepthEnable = (ds->depth_test || ds->depth_write) ? TRUE : FALSE;
        gpso.DepthStencilState.DepthWriteMask = ds->depth_write ? D3D12_DEPTH_WRITE_MASK_ALL : D3D12_DEPTH_WRITE_MASK_ZERO;
        gpso.DepthStencilState.DepthFunc = ds->depth_test ? lnv_d12_compare_(ds->depth_compare) : D3D12_COMPARISON_FUNC_ALWAYS;
        gpso.DepthStencilState.StencilEnable = ds->stencil_test ? TRUE : FALSE;
        gpso.DepthStencilState.StencilReadMask = ds->stencil_read_mask;
        gpso.DepthStencilState.StencilWriteMask = ds->stencil_write_mask;
        gpso.DepthStencilState.FrontFace.StencilFailOp = lnv_d12_stencil_op_(ds->stencil_front.fail_op);
        gpso.DepthStencilState.FrontFace.StencilDepthFailOp = lnv_d12_stencil_op_(ds->stencil_front.depth_fail_op);
        gpso.DepthStencilState.FrontFace.StencilPassOp = lnv_d12_stencil_op_(ds->stencil_front.pass_op);
        gpso.DepthStencilState.FrontFace.StencilFunc = lnv_d12_compare_(ds->stencil_front.compare);
        gpso.DepthStencilState.BackFace.StencilFailOp = lnv_d12_stencil_op_(ds->stencil_back.fail_op);
        gpso.DepthStencilState.BackFace.StencilDepthFailOp = lnv_d12_stencil_op_(ds->stencil_back.depth_fail_op);
        gpso.DepthStencilState.BackFace.StencilPassOp = lnv_d12_stencil_op_(ds->stencil_back.pass_op);
        gpso.DepthStencilState.BackFace.StencilFunc = lnv_d12_compare_(ds->stencil_back.compare);
        gpso.RasterizerState.DepthBias = ds->depth_bias;
        gpso.RasterizerState.DepthBiasClamp = ds->depth_bias_clamp;
        gpso.RasterizerState.SlopeScaledDepthBias = ds->depth_bias_slope_scale;
    }

    memset(inputs, 0, sizeof(inputs));
    for (i = 0u; i < desc->attribute_count; ++i) {
        const LnvGpuVertexAttribute *a = &desc->attributes[i];
        bool inst = desc->vertex_buffers[a->buffer].step == LNV_GPU_STEP_INSTANCE;
        inputs[i].SemanticName = "TEXCOORD";
        inputs[i].SemanticIndex = a->location;
        inputs[i].Format = lnv_d12_vertex_format_(a->format);
        inputs[i].InputSlot = a->buffer;
        inputs[i].AlignedByteOffset = a->offset;
        inputs[i].InputSlotClass = inst ? D3D12_INPUT_CLASSIFICATION_PER_INSTANCE_DATA
                                        : D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA;
        inputs[i].InstanceDataStepRate = inst ? 1u : 0u;
    }
    gpso.InputLayout.pInputElementDescs = desc->attribute_count > 0u ? inputs : NULL;
    gpso.InputLayout.NumElements = desc->attribute_count;
    gpso.PrimitiveTopologyType = lnv_d12_topology_type_(desc->topology);
    gpso.SampleDesc.Count = desc->sample_count != 0u ? desc->sample_count : 1u;
    gpso.NodeMask = d->node_mask;

    hr = LNV_D12_COM(d->device, CreateGraphicsPipelineState, &gpso, LNV_D12_REF(IID_ID3D12PipelineState),
                     (void **)&p->pso);
    if (FAILED(hr) || p->pso == NULL) {
        lnv_d12_pipeline_free_(d, p);
        return lnv_d12_result_(d, FAILED(hr) ? hr : E_FAIL, "CreateGraphicsPipelineState");
    }
    *out = LNV_D12_NATIVE(p);
    return LNV_OK;
}

static void lnv_d12_pipeline_destroy(void *self, LnvGpuNative n)
{
    lnv_d12_pipeline_free_(lnv_d12_(self), LNV_D12_PTR(LnvD12Pipeline_, n));
}

/* ==== Compute pipelines (RFC-0022) ========================================================== */

static void lnv_d12_compute_pipeline_free_(LnvD12_ *d, LnvD12ComputePipeline_ *cp)
{
    if (cp == NULL) return;
    LNV_D12_RELEASE(cp->pso);
    LNV_D12_RELEASE(cp->root_sig);
    lnv_free(d->allocator, cp, sizeof(LnvD12ComputePipeline_), LNV_ALIGNOF(LnvD12ComputePipeline_));
}

static LnvResult lnv_d12_compute_pipeline_create(void *self, const LnvGpuComputePipelineDesc *desc, LnvGpuNative csn,
                                                 LnvGpuNative *out)
{
    LnvD12_ *d = lnv_d12_(self);
    const LnvD12Shader_ *cs = LNV_D12_PTR(const LnvD12Shader_, csn);
    LnvD12ComputePipeline_ *cp;
    D3D12_COMPUTE_PIPELINE_STATE_DESC cpso;
    LnvResult r;
    HRESULT hr;
    LNV_UNUSED(desc);

    cp = (LnvD12ComputePipeline_ *)lnv_alloc(d->allocator, sizeof(LnvD12ComputePipeline_),
                                             LNV_ALIGNOF(LnvD12ComputePipeline_));
    if (cp == NULL) return lnv_context_fail(d->ctx, LNV_ERR_OUT_OF_MEMORY, "D3D12: out of memory");
    memset(cp, 0, sizeof(*cp));

    r = lnv_d12_build_root_sig_(d, cs, NULL, true, cp->tables, &cp->table_count, cp->samplers, &cp->sampler_count,
                                &cp->root_sig);
    if (r != LNV_OK) {
        lnv_d12_compute_pipeline_free_(d, cp);
        return r;
    }

    memset(&cpso, 0, sizeof(cpso));
    cpso.pRootSignature = cp->root_sig;
    cpso.CS.pShaderBytecode = cs->bytecode;
    cpso.CS.BytecodeLength = cs->bytecode_size;
    cpso.NodeMask = d->node_mask;
    hr = LNV_D12_COM(d->device, CreateComputePipelineState, &cpso, LNV_D12_REF(IID_ID3D12PipelineState),
                     (void **)&cp->pso);
    if (FAILED(hr) || cp->pso == NULL) {
        lnv_d12_compute_pipeline_free_(d, cp);
        return lnv_d12_result_(d, FAILED(hr) ? hr : E_FAIL, "CreateComputePipelineState");
    }
    *out = LNV_D12_NATIVE(cp);
    return LNV_OK;
}

static void lnv_d12_compute_pipeline_destroy(void *self, LnvGpuNative n)
{
    lnv_d12_compute_pipeline_free_(lnv_d12_(self), LNV_D12_PTR(LnvD12ComputePipeline_, n));
}

static void lnv_d12_set_debug_name(void *self, LnvGpuObjectType type, LnvGpuNative n, const char *name)
{
    LNV_UNUSED(self);
    if (n == 0u || name == NULL || name[0] == '\0') return;
    switch (type) {
    case LNV_GPU_OBJECT_BUFFER: {
        LnvD12Buffer_ *b = LNV_D12_PTR(LnvD12Buffer_, n);
        lnv_d12_set_obj_name_((ID3D12Object *)b->resource, name);
        break;
    }
    case LNV_GPU_OBJECT_TEXTURE: {
        LnvD12Texture_ *t = LNV_D12_PTR(LnvD12Texture_, n);
        /* Do not overwrite the host's debug name on imported resources (30#12). */
        if (!t->is_imported) lnv_d12_set_obj_name_((ID3D12Object *)t->resource, name);
        break;
    }
    case LNV_GPU_OBJECT_PIPELINE: {
        LnvD12Pipeline_ *p = LNV_D12_PTR(LnvD12Pipeline_, n);
        lnv_d12_set_obj_name_((ID3D12Object *)p->pso, name);
        break;
    }
    case LNV_GPU_OBJECT_COMPUTE_PIPELINE: {
        LnvD12ComputePipeline_ *cp = LNV_D12_PTR(LnvD12ComputePipeline_, n);
        lnv_d12_set_obj_name_((ID3D12Object *)cp->pso, name);
        break;
    }
    default: break;
    }
}

/* ==== Command execution ===================================================================== */

static LnvResult lnv_d12_emit_inits_(LnvD12_ *d)
{
    size_t i;
    LnvResult r;
    if (d->init_count == 0u) return LNV_OK;
    for (i = 0u; i < d->init_count; ++i) {
        if (d->inits[i].is_texture) {
            LnvD12Texture_ *t = (LnvD12Texture_ *)d->inits[i].object;
            uint32_t layer;
            for (layer = 0u; layer < t->layers; ++layer) {
                r = lnv_d12_transition_tex_all_planes_(d, t, 0u, layer, D3D12_RESOURCE_STATE_COPY_DEST);
                if (r != LNV_OK) return r;
            }
        } else {
            LnvD12Buffer_ *b = (LnvD12Buffer_ *)d->inits[i].object;
            r = lnv_d12_transition_buffer_(d, b, D3D12_RESOURCE_STATE_COPY_DEST);
            if (r != LNV_OK) return r;
        }
    }
    lnv_d12_flush_barriers_(d);
    for (i = 0u; i < d->init_count; ++i) {
        if (d->inits[i].is_texture) {
            LnvD12Texture_ *t = (LnvD12Texture_ *)d->inits[i].object;
            uint32_t layer;
            for (layer = 0u; layer < t->layers; ++layer) {
                D3D12_TEXTURE_COPY_LOCATION dst_loc, src_loc;
                memset(&dst_loc, 0, sizeof(dst_loc));
                dst_loc.pResource = t->resource;
                dst_loc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
                dst_loc.SubresourceIndex = lnv_d12_subresource_(t, 0u, layer, 0u);
                memset(&src_loc, 0, sizeof(src_loc));
                src_loc.pResource = t->init_res;
                src_loc.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
                src_loc.PlacedFootprint.Offset = (UINT64)layer * t->init_layer_stride;
                src_loc.PlacedFootprint.Footprint.Format = lnv_d12_copy_format_(t->format);
                src_loc.PlacedFootprint.Footprint.Width = t->width;
                src_loc.PlacedFootprint.Footprint.Height = t->height;
                src_loc.PlacedFootprint.Footprint.Depth = 1u;
                src_loc.PlacedFootprint.Footprint.RowPitch = t->init_row_pitch;
                LNV_D12_COM(d->cmd_list, CopyTextureRegion, &dst_loc, 0u, 0u, 0u, &src_loc, NULL);
                r = lnv_d12_tex_clear_init_(d, t, lnv_d12_state_index_(t, 0u, layer, 0u));
                if (r != LNV_OK) return r;
            }
        } else {
            LnvD12Buffer_ *b = (LnvD12Buffer_ *)d->inits[i].object;
            LNV_D12_COM(d->cmd_list, CopyBufferRegion, b->resource, 0u, b->init_res, 0u, b->alloc_size);
        }
    }
    return LNV_OK;
}

static void lnv_d12_commit_inits_(LnvD12_ *d, uint64_t frame)
{
    size_t i;
    for (i = 0u; i < d->init_count; ++i) {
        if (d->inits[i].is_texture) {
            LnvD12Texture_ *t = (LnvD12Texture_ *)d->inits[i].object;
            t->init_pending = false;
            (void)lnv_d12_defer_staging_(d, frame, t->init_res, t->init_alloc);
            t->init_res = NULL;
            t->init_alloc = NULL;
        } else {
            LnvD12Buffer_ *b = (LnvD12Buffer_ *)d->inits[i].object;
            b->init_pending = false;
            (void)lnv_d12_defer_staging_(d, frame, b->init_res, b->init_alloc);
            b->init_res = NULL;
            b->init_alloc = NULL;
        }
    }
    d->init_count = 0u;
}

static LnvResult lnv_d12_exec_begin_pass_(LnvD12_ *d, uint64_t frame, const LnvGpuCmd *c)
{
    D3D12_CPU_DESCRIPTOR_HANDLE rtvs[LNV_GPU_MAX_COLOR_TARGETS];
    D3D12_CPU_DESCRIPTOR_HANDLE dsv;
    bool has_dsv = false;
    uint32_t i;
    LnvResult r;
    D3D12_VIEWPORT vp;
    D3D12_RECT sc;
    bool depth_needs_discard = false;
    D3D12_RESOURCE_STATES depth_target_state = D3D12_RESOURCE_STATE_DEPTH_WRITE;
    memset(rtvs, 0, sizeof(rtvs));
    memset(&dsv, 0, sizeof(dsv));

    for (i = 0u; i < c->u.begin_pass.count; ++i) {
        const LnvGpuPassAttachment *a = &c->u.begin_pass.attachments[i];
        LnvD12Texture_ *t = LNV_D12_PTR(LnvD12Texture_, a->texture);
        r = lnv_d12_transition_tex_all_planes_(d, t, a->mip_level, a->array_layer, D3D12_RESOURCE_STATE_RENDER_TARGET);
        if (r != LNV_OK) return r;
    }
    if (c->u.begin_pass.depth != NULL) {
        const LnvGpuPassDepthAttachment *da = c->u.begin_pass.depth;
        LnvD12Texture_ *dt = LNV_D12_PTR(LnvD12Texture_, da->texture);
        uint32_t pl;
        bool clearing_all = da->depth_load == LNV_GPU_LOAD_CLEAR &&
                            (!lnv_gpu_format_has_stencil_(dt->format) || da->stencil_load == LNV_GPU_LOAD_CLEAR);
        if (da->depth_read_only) {
            depth_target_state = D3D12_RESOURCE_STATE_DEPTH_READ;
            if ((dt->usage & LNV_GPU_TEXTURE_SAMPLED) != 0u) {
                depth_target_state |=
                    D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
            }
        }
        if (!clearing_all && da->depth_read_only) {
            for (pl = 0u; pl < dt->plane_count; ++pl) {
                if (lnv_d12_tex_needs_init_(dt, lnv_d12_state_index_(dt, da->mip_level, da->array_layer, pl))) {
                    depth_needs_discard = true;
                    break;
                }
            }
        }
        /* Placed DS discard requires DEPTH_WRITE; transition to DEPTH_WRITE first when read-only (30#3). */
        r = lnv_d12_transition_tex_all_planes_(d, dt, da->mip_level, da->array_layer,
                                               depth_needs_discard ? D3D12_RESOURCE_STATE_DEPTH_WRITE : depth_target_state);
        if (r != LNV_OK) return r;
    }
    lnv_d12_flush_barriers_(d);

    for (i = 0u; i < c->u.begin_pass.count; ++i) {
        const LnvGpuPassAttachment *a = &c->u.begin_pass.attachments[i];
        LnvD12Texture_ *t = LNV_D12_PTR(LnvD12Texture_, a->texture);
        uint32_t pl;
        for (pl = 0u; pl < t->plane_count; ++pl) {
            uint32_t sidx = lnv_d12_state_index_(t, a->mip_level, a->array_layer, pl);
            if (lnv_d12_tex_needs_init_(t, sidx)) {
                if (a->load != LNV_GPU_LOAD_CLEAR) {
                    D3D12_DISCARD_REGION dr;
                    dr.NumRects = 0u;
                    dr.pRects = NULL;
                    dr.FirstSubresource = lnv_d12_subresource_(t, a->mip_level, a->array_layer, pl);
                    dr.NumSubresources = 1u;
                    LNV_D12_COM(d->cmd_list, DiscardResource, t->resource, &dr);
                }
                r = lnv_d12_tex_clear_init_(d, t, sidx);
                if (r != LNV_OK) return r;
            }
        }
        if (a->mip_level == 0u && a->array_layer == 0u && t->rtv_slot != LNV_D12_DESC_NONE) {
            rtvs[i] = t->rtv;
        } else {
            uint32_t tmp_slot = LNV_D12_DESC_NONE;
            D3D12_RENDER_TARGET_VIEW_DESC rtvd;
            r = lnv_d12_desc_pool_alloc_(d, &d->rtv_pool, &tmp_slot, &rtvs[i]);
            if (r != LNV_OK) return r;
            lnv_d12_fill_rtv_desc_(t, t->view_format, a->mip_level, a->array_layer, &rtvd);
            LNV_D12_COM(d->device, CreateRenderTargetView, t->resource, &rtvd, rtvs[i]);
            if (lnv_d12_defer_desc_(d, frame, false, tmp_slot) != LNV_OK) {
                lnv_d12_desc_pool_free_(&d->rtv_pool, tmp_slot);
                return lnv_context_fail(d->ctx, LNV_ERR_OUT_OF_MEMORY, "D3D12: out of memory");
            }
        }
    }

    if (c->u.begin_pass.depth != NULL) {
        const LnvGpuPassDepthAttachment *da = c->u.begin_pass.depth;
        LnvD12Texture_ *dt = LNV_D12_PTR(LnvD12Texture_, da->texture);
        bool clearing_all = da->depth_load == LNV_GPU_LOAD_CLEAR &&
                            (!lnv_gpu_format_has_stencil_(dt->format) || da->stencil_load == LNV_GPU_LOAD_CLEAR);
        uint32_t pl;
        for (pl = 0u; pl < dt->plane_count; ++pl) {
            uint32_t sidx = lnv_d12_state_index_(dt, da->mip_level, da->array_layer, pl);
            if (lnv_d12_tex_needs_init_(dt, sidx)) {
                if (!clearing_all) {
                    D3D12_DISCARD_REGION dr;
                    dr.NumRects = 0u;
                    dr.pRects = NULL;
                    dr.FirstSubresource = lnv_d12_subresource_(dt, da->mip_level, da->array_layer, pl);
                    dr.NumSubresources = 1u;
                    LNV_D12_COM(d->cmd_list, DiscardResource, dt->resource, &dr);
                }
                r = lnv_d12_tex_clear_init_(d, dt, sidx);
                if (r != LNV_OK) return r;
            }
        }
        if (depth_needs_discard) {
            r = lnv_d12_transition_tex_all_planes_(d, dt, da->mip_level, da->array_layer, depth_target_state);
            if (r != LNV_OK) return r;
            lnv_d12_flush_barriers_(d);
        }
        if (da->mip_level == 0u && da->array_layer == 0u && !da->depth_read_only && dt->dsv_slot != LNV_D12_DESC_NONE) {
            dsv = dt->dsv;
        } else {
            uint32_t tmp_slot = LNV_D12_DESC_NONE;
            D3D12_DEPTH_STENCIL_VIEW_DESC dsvd;
            r = lnv_d12_desc_pool_alloc_(d, &d->dsv_pool, &tmp_slot, &dsv);
            if (r != LNV_OK) return r;
            lnv_d12_fill_dsv_desc_(dt, da->mip_level, da->array_layer, da->depth_read_only, &dsvd);
            LNV_D12_COM(d->device, CreateDepthStencilView, dt->resource, &dsvd, dsv);
            if (lnv_d12_defer_desc_(d, frame, true, tmp_slot) != LNV_OK) {
                lnv_d12_desc_pool_free_(&d->dsv_pool, tmp_slot);
                return lnv_context_fail(d->ctx, LNV_ERR_OUT_OF_MEMORY, "D3D12: out of memory");
            }
        }
        has_dsv = true;
    }

    LNV_D12_COM(d->cmd_list, OMSetRenderTargets, c->u.begin_pass.count, c->u.begin_pass.count > 0u ? rtvs : NULL, FALSE,
                has_dsv ? &dsv : NULL);

    for (i = 0u; i < c->u.begin_pass.count; ++i) {
        const LnvGpuPassAttachment *a = &c->u.begin_pass.attachments[i];
        if (a->load == LNV_GPU_LOAD_CLEAR) {
            LNV_D12_COM(d->cmd_list, ClearRenderTargetView, rtvs[i], a->clear, 0u, NULL);
        }
    }
    if (has_dsv) {
        const LnvGpuPassDepthAttachment *da = c->u.begin_pass.depth;
        D3D12_CLEAR_FLAGS flags = (D3D12_CLEAR_FLAGS)0;
        if (!da->depth_read_only) {
            if (da->depth_load == LNV_GPU_LOAD_CLEAR) flags |= D3D12_CLEAR_FLAG_DEPTH;
            if (lnv_gpu_format_has_stencil_(da->format) && da->stencil_load == LNV_GPU_LOAD_CLEAR) {
                flags |= D3D12_CLEAR_FLAG_STENCIL;
            }
        }
        if (flags != (D3D12_CLEAR_FLAGS)0) {
            LNV_D12_COM(d->cmd_list, ClearDepthStencilView, dsv, flags, da->clear_depth, (UINT8)da->clear_stencil, 0u,
                        NULL);
        }
    }

    vp.TopLeftX = 0.0f;
    vp.TopLeftY = 0.0f;
    vp.Width = (FLOAT)c->u.begin_pass.width;
    vp.Height = (FLOAT)c->u.begin_pass.height;
    vp.MinDepth = 0.0f;
    vp.MaxDepth = 1.0f;
    LNV_D12_COM(d->cmd_list, RSSetViewports, 1u, &vp);
    sc.left = 0;
    sc.top = 0;
    sc.right = (LONG)c->u.begin_pass.width;
    sc.bottom = (LONG)c->u.begin_pass.height;
    LNV_D12_COM(d->cmd_list, RSSetScissorRects, 1u, &sc);
    LNV_D12_COM(d->cmd_list, OMSetStencilRef, 0u);
    /* Common layer contract (backend/gpu.h:111): BEGIN_PASS resets pipeline, VB/IB, bind groups. */
    d->pipeline = NULL;
    d->vb_dirty = false;
    memset(d->vb, 0, sizeof(d->vb));
    d->ib_buf = NULL;
    d->ib_dirty = false;
    memset(d->groups, 0, sizeof(d->groups));
    d->group_dirty = 0xFu;
    d->pass_depth_tex = c->u.begin_pass.depth != NULL ? LNV_D12_PTR(LnvD12Texture_, c->u.begin_pass.depth->texture) : NULL;
    d->pass_depth_read_only = c->u.begin_pass.depth != NULL && c->u.begin_pass.depth->depth_read_only;
    d->pass_resolve_count = 0u;
    for (i = 0u; i < c->u.begin_pass.count; ++i) {
        const LnvGpuPassAttachment *a = &c->u.begin_pass.attachments[i];
        if (a->resolve_texture != 0u) {
            LnvD12ResolveItem_ *ri = &d->pass_resolves[d->pass_resolve_count++];
            ri->src = LNV_D12_PTR(LnvD12Texture_, a->texture);
            ri->src_mip = a->mip_level;
            ri->src_layer = a->array_layer;
            ri->dst = LNV_D12_PTR(LnvD12Texture_, a->resolve_texture);
            ri->dst_mip = a->resolve_mip;
            ri->dst_layer = a->resolve_layer;
            ri->format = ri->dst->view_format;
        }
    }
    return LNV_OK;
}

static LnvResult lnv_d12_exec_end_pass_(LnvD12_ *d)
{
    uint32_t i;
    LnvResult r;
    if (d->pass_resolve_count > 0u) {
        for (i = 0u; i < d->pass_resolve_count; ++i) {
            const LnvD12ResolveItem_ *ri = &d->pass_resolves[i];
            r = lnv_d12_transition_tex_all_planes_(d, ri->src, ri->src_mip, ri->src_layer,
                                                   D3D12_RESOURCE_STATE_RESOLVE_SOURCE);
            if (r != LNV_OK) return r;
            r = lnv_d12_transition_tex_all_planes_(d, ri->dst, ri->dst_mip, ri->dst_layer,
                                                   D3D12_RESOURCE_STATE_RESOLVE_DEST);
            if (r != LNV_OK) return r;
        }
        lnv_d12_flush_barriers_(d);
        for (i = 0u; i < d->pass_resolve_count; ++i) {
            const LnvD12ResolveItem_ *ri = &d->pass_resolves[i];
            UINT dst_sub = lnv_d12_subresource_(ri->dst, ri->dst_mip, ri->dst_layer, 0u);
            UINT src_sub = lnv_d12_subresource_(ri->src, ri->src_mip, ri->src_layer, 0u);
            LNV_D12_COM(d->cmd_list, ResolveSubresource, ri->dst->resource, dst_sub, ri->src->resource, src_sub,
                        ri->format);
            r = lnv_d12_tex_clear_init_(d, ri->dst, lnv_d12_state_index_(ri->dst, ri->dst_mip, ri->dst_layer, 0u));
            if (r != LNV_OK) return r;
        }
        d->pass_resolve_count = 0u;
    }
    d->pass_depth_tex = NULL;
    d->pass_depth_read_only = false;
    return LNV_OK;
}

static void lnv_d12_bind_heaps_(LnvD12_ *d)
{
    ID3D12DescriptorHeap *heaps[2];
    if (d->heaps_bound) return;
    heaps[0] = d->active_cbv_heap;
    heaps[1] = d->gpu_sampler_heap;
    LNV_D12_COM(d->cmd_list, SetDescriptorHeaps, 2u, heaps);
    d->heaps_bound = true;
}

static LnvResult lnv_d12_ring_alloc_(LnvD12_ *d, uint64_t frame, uint32_t count, D3D12_CPU_DESCRIPTOR_HANDLE *out_cpu,
                                     D3D12_GPU_DESCRIPTOR_HANDLE *out_gpu)
{
    uint32_t idx;
    if (d->active_cbv_cursor + count > d->active_cbv_cap) {
        /* Rare single-frame overflow: switch to a temporary overflow heap and grow main ring on next frame. */
        uint32_t next_cap = d->active_cbv_cap * 2u;
        D3D12_DESCRIPTOR_HEAP_DESC hd;
        ID3D12DescriptorHeap *oh = NULL;
        HRESULT hr;
        if (next_cap < count) next_cap = count;
        if (next_cap > LNV_D12_RING_MAX_TOTAL) next_cap = LNV_D12_RING_MAX_TOTAL;
        if (count > next_cap) {
            return lnv_context_fail(d->ctx, LNV_ERR_LIMIT_EXCEEDED, "D3D12: CBV/SRV/UAV descriptor heap exhausted");
        }
        if (lnv_d12_reserve_deferred_heaps_(d, 1u) != LNV_OK) {
            return lnv_context_fail(d->ctx, LNV_ERR_OUT_OF_MEMORY, "D3D12: out of memory");
        }
        memset(&hd, 0, sizeof(hd));
        hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
        hd.NumDescriptors = next_cap;
        hd.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
        hd.NodeMask = d->node_mask;
        hr = LNV_D12_COM(d->device, CreateDescriptorHeap, &hd, LNV_D12_REF(IID_ID3D12DescriptorHeap), (void **)&oh);
        if (FAILED(hr) || oh == NULL) return lnv_d12_result_(d, FAILED(hr) ? hr : E_FAIL, "CreateDescriptorHeap (overflow)");
        /* Persist the main ring cursor before switching so a second submit in the same frame cannot overwrite in-flight descriptors (30#1). */
        if (!d->using_overflow_heap && d->current_frame != 0u) {
            LnvD12FrameSlot_ *s = &d->frame_slots[d->current_frame % d->frames_in_flight];
            if (s->frame == d->current_frame) s->ring_cursor = d->active_cbv_cursor;
        }
        (void)lnv_d12_defer_heap_(d, frame, oh);
        d->active_cbv_heap = oh;
        d->active_cbv_cpu = lnv_d12_heap_cpu_start_(oh);
        d->active_cbv_gpu = lnv_d12_heap_gpu_start_(oh);
        d->active_cbv_base = 0u;
        d->active_cbv_cap = next_cap;
        d->active_cbv_cursor = 0u;
        d->using_overflow_heap = true;
        d->ring_grow_needed = true;
        d->heaps_bound = false;
        d->group_dirty = 0xFu;
        lnv_d12_bind_heaps_(d);
    }
    idx = d->active_cbv_base + d->active_cbv_cursor;
    d->active_cbv_cursor += count;
    out_cpu->ptr = d->active_cbv_cpu.ptr + (SIZE_T)idx * (SIZE_T)d->cbv_stride;
    out_gpu->ptr = d->active_cbv_gpu.ptr + (UINT64)idx * (UINT64)d->cbv_stride;
    return LNV_OK;
}

static LnvResult lnv_d12_transition_tex_sampled_(LnvD12_ *d, LnvD12Texture_ *t)
{
    D3D12_RESOURCE_STATES target =
        D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    uint32_t m, l, pl;
    if (t == d->pass_depth_tex && d->pass_depth_read_only) {
        target |= D3D12_RESOURCE_STATE_DEPTH_READ;
    }
    for (pl = 0u; pl < t->plane_count; ++pl) {
        for (l = 0u; l < t->layers; ++l) {
            for (m = 0u; m < t->mips; ++m) {
                LnvResult r = lnv_d12_transition_tex_sub_(d, t, m, l, pl, target);
                if (r != LNV_OK) return r;
            }
        }
    }
    return LNV_OK;
}

/* Combine all read states needed for one draw before flushing barriers so a buffer bound in
 * multiple roles (e.g. VB + IB + CBV + indirect) transitions once with zero contradictory barriers. */
static LnvResult lnv_d12_draw_barriers_(LnvD12_ *d, const LnvD12Pipeline_ *p, bool indexed, LnvD12Buffer_ *indirect_buf)
{
    LnvD12Buffer_ *bufs[LNV_GPU_MAX_VERTEX_BUFFERS + 2u + LNV_GPU_MAX_BIND_GROUPS * LNV_GPU_MAX_BINDINGS_PER_GROUP];
    D3D12_RESOURCE_STATES bstates[LNV_GPU_MAX_VERTEX_BUFFERS + 2u + LNV_GPU_MAX_BIND_GROUPS * LNV_GPU_MAX_BINDINGS_PER_GROUP];
    uint32_t bcount = 0u;
    uint32_t i, ti, ei, k;

    for (i = 0u; i < p->vb_count; ++i) {
        LnvD12Buffer_ *b = d->vb[i];
        if (b == NULL || b->state_immutable) continue;
        for (k = 0u; k < bcount && bufs[k] != b; ++k) {}
        if (k == bcount) {
            bufs[bcount] = b;
            bstates[bcount++] = D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER;
        } else {
            bstates[k] |= D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER;
        }
    }
    if (indexed && d->ib_buf != NULL && !d->ib_buf->state_immutable) {
        LnvD12Buffer_ *b = d->ib_buf;
        for (k = 0u; k < bcount && bufs[k] != b; ++k) {}
        if (k == bcount) {
            bufs[bcount] = b;
            bstates[bcount++] = D3D12_RESOURCE_STATE_INDEX_BUFFER;
        } else {
            bstates[k] |= D3D12_RESOURCE_STATE_INDEX_BUFFER;
        }
    }
    if (indirect_buf != NULL && !indirect_buf->state_immutable) {
        LnvD12Buffer_ *b = indirect_buf;
        for (k = 0u; k < bcount && bufs[k] != b; ++k) {}
        if (k == bcount) {
            bufs[bcount] = b;
            bstates[bcount++] = D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT;
        } else {
            bstates[k] |= D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT;
        }
    }
    for (ti = 0u; ti < p->table_count; ++ti) {
        const LnvD12RootTable_ *tbl = &p->tables[ti];
        const LnvD12Group_ *grp = &d->groups[tbl->group];
        for (ei = 0u; ei < tbl->entry_count; ++ei) {
            const LnvD12RootTableEntry_ *e = &tbl->entries[ei];
            LnvGpuNative obj = grp->object[e->binding];
            if (obj == 0u) continue;
            if (e->kind == LNV_GPU_BINDING_UNIFORM_BUFFER) {
                LnvD12Buffer_ *b = LNV_D12_PTR(LnvD12Buffer_, obj);
                if (!b->state_immutable) {
                    for (k = 0u; k < bcount && bufs[k] != b; ++k) {}
                    if (k == bcount) {
                        bufs[bcount] = b;
                        bstates[bcount++] = D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER;
                    } else {
                        bstates[k] |= D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER;
                    }
                }
            } else if (e->kind == LNV_GPU_BINDING_STORAGE_BUFFER_RO) {
                LnvD12Buffer_ *b = LNV_D12_PTR(LnvD12Buffer_, obj);
                if (!b->state_immutable) {
                    D3D12_RESOURCE_STATES st =
                        D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
                    for (k = 0u; k < bcount && bufs[k] != b; ++k) {}
                    if (k == bcount) {
                        bufs[bcount] = b;
                        bstates[bcount++] = st;
                    } else {
                        bstates[k] |= st;
                    }
                }
            } else if (e->kind == LNV_GPU_BINDING_TEXTURE || e->kind == LNV_GPU_BINDING_TEXTURE_ARRAY ||
                       e->kind == LNV_GPU_BINDING_TEXTURE_CUBE || e->kind == LNV_GPU_BINDING_TEXTURE_CUBE_ARRAY) {
                LnvResult r = lnv_d12_transition_tex_sampled_(d, LNV_D12_PTR(LnvD12Texture_, obj));
                if (r != LNV_OK) return r;
            }
        }
    }
    for (k = 0u; k < bcount; ++k) {
        LnvResult r = lnv_d12_transition_buffer_(d, bufs[k], bstates[k]);
        if (r != LNV_OK) return r;
    }
    lnv_d12_flush_barriers_(d);
    return LNV_OK;
}

static LnvResult lnv_d12_prepare_draw_(LnvD12_ *d, uint64_t frame, bool indexed, LnvD12Buffer_ *indirect_buf)
{
    const LnvD12Pipeline_ *p = d->pipeline;
    uint32_t ti, ei, si, i;
    LnvResult r;

    lnv_d12_bind_heaps_(d);
    if (d->root_sig_bound != p->root_sig) {
        LNV_D12_COM(d->cmd_list, SetGraphicsRootSignature, p->root_sig);
        d->root_sig_bound = p->root_sig;
        d->group_dirty = 0xFu;
    }

    r = lnv_d12_draw_barriers_(d, p, indexed, indirect_buf);
    if (r != LNV_OK) return r;

    if (d->vb_dirty && p->vb_count > 0u) {
        D3D12_VERTEX_BUFFER_VIEW views[LNV_GPU_MAX_VERTEX_BUFFERS];
        memset(views, 0, sizeof(views));
        for (i = 0u; i < p->vb_count; ++i) {
            LnvD12Buffer_ *b = d->vb[i];
            if (b != NULL) {
                uint64_t rem = b->alloc_size > d->vb_offset[i] ? (b->alloc_size - d->vb_offset[i]) : 0u;
                views[i].BufferLocation = LNV_D12_COM0(b->resource, GetGPUVirtualAddress) + d->vb_offset[i];
                views[i].SizeInBytes = rem > UINT32_MAX ? UINT32_MAX : (UINT)rem;
                views[i].StrideInBytes = p->strides[i];
            }
        }
        LNV_D12_COM(d->cmd_list, IASetVertexBuffers, 0u, p->vb_count, views);
        d->vb_dirty = false;
    }
    if (indexed && d->ib_dirty && d->ib_buf != NULL) {
        D3D12_INDEX_BUFFER_VIEW ibv;
        uint64_t rem = d->ib_buf->alloc_size > d->ib_offset ? (d->ib_buf->alloc_size - d->ib_offset) : 0u;
        ibv.BufferLocation = LNV_D12_COM0(d->ib_buf->resource, GetGPUVirtualAddress) + d->ib_offset;
        ibv.SizeInBytes = rem > UINT32_MAX ? UINT32_MAX : (UINT)rem;
        ibv.Format = d->ib_format == LNV_GPU_INDEX_U32 ? DXGI_FORMAT_R32_UINT : DXGI_FORMAT_R16_UINT;
        LNV_D12_COM(d->cmd_list, IASetIndexBuffer, &ibv);
        d->ib_dirty = false;
    }

    if (d->group_dirty != 0u) {
        uint32_t total_needed = 0u;
        for (ti = 0u; ti < p->table_count; ++ti) {
            if ((d->group_dirty & (1u << p->tables[ti].group)) != 0u) total_needed += p->tables[ti].total_descs;
        }
        if (total_needed > 0u && d->active_cbv_cursor + total_needed > d->active_cbv_cap) {
            /* Overflow triggers SetDescriptorHeaps, which invalidates all prior root tables;
             * reserve up front for all tables in this pipeline and mark all groups dirty. */
            uint32_t all_needed = 0u;
            D3D12_CPU_DESCRIPTOR_HANDLE tmp_cpu;
            D3D12_GPU_DESCRIPTOR_HANDLE tmp_gpu;
            for (ti = 0u; ti < p->table_count; ++ti) all_needed += p->tables[ti].total_descs;
            r = lnv_d12_ring_alloc_(d, frame, all_needed, &tmp_cpu, &tmp_gpu);
            if (r != LNV_OK) return r;
            d->active_cbv_cursor -= all_needed;
            d->group_dirty = 0xFu;
        }
        for (ti = 0u; ti < p->table_count; ++ti) {
            const LnvD12RootTable_ *tbl = &p->tables[ti];
            const LnvD12Group_ *grp = &d->groups[tbl->group];
            D3D12_CPU_DESCRIPTOR_HANDLE base_cpu;
            D3D12_GPU_DESCRIPTOR_HANDLE base_gpu;
            if ((d->group_dirty & (1u << tbl->group)) == 0u) continue;
            r = lnv_d12_ring_alloc_(d, frame, tbl->total_descs, &base_cpu, &base_gpu);
            if (r != LNV_OK) return r;
            for (ei = 0u; ei < tbl->entry_count; ++ei) {
                const LnvD12RootTableEntry_ *e = &tbl->entries[ei];
                D3D12_CPU_DESCRIPTOR_HANDLE dst_cpu;
                LnvGpuNative obj = grp->object[e->binding];
                dst_cpu.ptr = base_cpu.ptr + (SIZE_T)e->table_offset * (SIZE_T)d->cbv_stride;
                if (e->kind == LNV_GPU_BINDING_UNIFORM_BUFFER) {
                    if (obj != 0u) {
                        LnvD12Buffer_ *b = LNV_D12_PTR(LnvD12Buffer_, obj);
                        uint64_t off = grp->offset[e->binding];
                        uint64_t rng = (grp->range[e->binding] + 255u) & ~(uint64_t)255u;
                        D3D12_CONSTANT_BUFFER_VIEW_DESC cbvd;
                        if (off + rng > b->alloc_size) rng = b->alloc_size - off;
                        cbvd.BufferLocation = LNV_D12_COM0(b->resource, GetGPUVirtualAddress) + off;
                        cbvd.SizeInBytes = (UINT)rng;
                        LNV_D12_COM(d->device, CreateConstantBufferView, &cbvd, dst_cpu);
                    } else {
                        LNV_D12_COM(d->device, CopyDescriptorsSimple, 1u, dst_cpu, d->null_cbv,
                                    D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
                    }
                } else if (e->kind == LNV_GPU_BINDING_TEXTURE || e->kind == LNV_GPU_BINDING_TEXTURE_ARRAY ||
                           e->kind == LNV_GPU_BINDING_TEXTURE_CUBE || e->kind == LNV_GPU_BINDING_TEXTURE_CUBE_ARRAY) {
                    D3D12_CPU_DESCRIPTOR_HANDLE src_cpu = d->null_srv;
                    if (obj != 0u) {
                        LnvD12Texture_ *t = LNV_D12_PTR(LnvD12Texture_, obj);
                        if (t->srv_slot != LNV_D12_DESC_NONE) src_cpu = t->srv;
                    }
                    LNV_D12_COM(d->device, CopyDescriptorsSimple, 1u, dst_cpu, src_cpu,
                                D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
                } else if (e->kind == LNV_GPU_BINDING_STORAGE_BUFFER_RO && obj != 0u) {
                    LnvD12Buffer_ *b = LNV_D12_PTR(LnvD12Buffer_, obj);
                    D3D12_SHADER_RESOURCE_VIEW_DESC srvd;
                    memset(&srvd, 0, sizeof(srvd));
                    srvd.Format = DXGI_FORMAT_R32_TYPELESS;
                    srvd.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
                    srvd.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
                    srvd.Buffer.FirstElement = grp->offset[e->binding] / 4u;
                    srvd.Buffer.NumElements = (UINT)(grp->range[e->binding] / 4u);
                    srvd.Buffer.Flags = D3D12_BUFFER_SRV_FLAG_RAW;
                    LNV_D12_COM(d->device, CreateShaderResourceView, b->resource, &srvd, dst_cpu);
                } else {
                    LNV_D12_COM(d->device, CopyDescriptorsSimple, 1u, dst_cpu, d->null_srv,
                                D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
                }
            }
            LNV_D12_COM(d->cmd_list, SetGraphicsRootDescriptorTable, tbl->root_idx, base_gpu);
        }
        for (si = 0u; si < p->sampler_count; ++si) {
            const LnvD12RootSampler_ *rs = &p->samplers[si];
            LnvGpuNative obj;
            D3D12_GPU_DESCRIPTOR_HANDLE smp_gpu;
            if ((d->group_dirty & (1u << rs->group)) == 0u) continue;
            obj = d->groups[rs->group].object[rs->binding];
            if (obj == 0u) continue;
            smp_gpu.ptr = d->gpu_sampler_gpu_start.ptr + (UINT64)(obj - 1u) * (UINT64)d->sampler_stride;
            LNV_D12_COM(d->cmd_list, SetGraphicsRootDescriptorTable, rs->root_idx, smp_gpu);
        }
        d->group_dirty = 0u;
    }
    return LNV_OK;
}

static LnvResult lnv_d12_compute_barriers_(LnvD12_ *d, const LnvD12ComputePipeline_ *cp, LnvD12Buffer_ *indirect_buf)
{
    LnvD12Buffer_ *read_bufs[1u + LNV_GPU_MAX_BIND_GROUPS * LNV_GPU_MAX_BINDINGS_PER_GROUP];
    D3D12_RESOURCE_STATES read_states[1u + LNV_GPU_MAX_BIND_GROUPS * LNV_GPU_MAX_BINDINGS_PER_GROUP];
    uint32_t rcount = 0u;
    uint32_t ti, ei, k;
    bool has_uav_write = false;

    if (d->uav_written_in_pass) {
        /* Guarantee prior dispatch UAV writes are visible before subsequent dispatches in the same pass. */
        lnv_d12_push_uav_barrier_(d, NULL);
        d->uav_written_in_pass = false;
    }

    if (indirect_buf != NULL && !indirect_buf->state_immutable) {
        read_bufs[rcount] = indirect_buf;
        read_states[rcount++] = D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT;
    }

    for (ti = 0u; ti < cp->table_count; ++ti) {
        const LnvD12RootTable_ *tbl = &cp->tables[ti];
        const LnvD12Group_ *grp = &d->groups[tbl->group];
        for (ei = 0u; ei < tbl->entry_count; ++ei) {
            const LnvD12RootTableEntry_ *e = &tbl->entries[ei];
            LnvGpuNative obj = grp->object[e->binding];
            if (obj == 0u) continue;
            if (e->kind == LNV_GPU_BINDING_UNIFORM_BUFFER) {
                LnvD12Buffer_ *b = LNV_D12_PTR(LnvD12Buffer_, obj);
                if (!b->state_immutable) {
                    for (k = 0u; k < rcount && read_bufs[k] != b; ++k) {}
                    if (k == rcount) {
                        read_bufs[rcount] = b;
                        read_states[rcount++] = D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER;
                    } else {
                        read_states[k] |= D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER;
                    }
                }
            } else if (e->kind == LNV_GPU_BINDING_STORAGE_BUFFER_RO) {
                LnvD12Buffer_ *b = LNV_D12_PTR(LnvD12Buffer_, obj);
                if (!b->state_immutable) {
                    for (k = 0u; k < rcount && read_bufs[k] != b; ++k) {}
                    if (k == rcount) {
                        read_bufs[rcount] = b;
                        read_states[rcount++] = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
                    } else {
                        read_states[k] |= D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
                    }
                }
            } else if (e->kind == LNV_GPU_BINDING_STORAGE_BUFFER_RW) {
                LnvD12Buffer_ *b = LNV_D12_PTR(LnvD12Buffer_, obj);
                LnvResult r = lnv_d12_transition_buffer_(d, b, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
                if (r != LNV_OK) return r;
                has_uav_write = true;
            } else if (e->kind == LNV_GPU_BINDING_TEXTURE || e->kind == LNV_GPU_BINDING_TEXTURE_ARRAY ||
                       e->kind == LNV_GPU_BINDING_TEXTURE_CUBE || e->kind == LNV_GPU_BINDING_TEXTURE_CUBE_ARRAY) {
                LnvResult r = lnv_d12_transition_tex_sampled_(d, LNV_D12_PTR(LnvD12Texture_, obj));
                if (r != LNV_OK) return r;
            } else if (e->kind == LNV_GPU_BINDING_STORAGE_TEXTURE) {
                LnvD12Texture_ *t = LNV_D12_PTR(LnvD12Texture_, obj);
                LnvResult r = lnv_d12_transition_tex_all_planes_(d, t, grp->mip_level[e->binding], grp->array_layer[e->binding],
                                                                 D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
                if (r != LNV_OK) return r;
                r = lnv_d12_tex_clear_init_(d, t, lnv_d12_state_index_(t, grp->mip_level[e->binding], grp->array_layer[e->binding], 0u));
                if (r != LNV_OK) return r;
                has_uav_write = true;
            } else if (e->kind == LNV_GPU_BINDING_STORAGE_TEXTURE_ARRAY) {
                LnvD12Texture_ *t = LNV_D12_PTR(LnvD12Texture_, obj);
                uint32_t l;
                for (l = 0u; l < t->layers; ++l) {
                    LnvResult r = lnv_d12_transition_tex_all_planes_(d, t, grp->mip_level[e->binding], l,
                                                                     D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
                    if (r != LNV_OK) return r;
                    r = lnv_d12_tex_clear_init_(d, t, lnv_d12_state_index_(t, grp->mip_level[e->binding], l, 0u));
                    if (r != LNV_OK) return r;
                }
                has_uav_write = true;
            }
        }
    }
    for (k = 0u; k < rcount; ++k) {
        LnvResult r = lnv_d12_transition_buffer_(d, read_bufs[k], read_states[k]);
        if (r != LNV_OK) return r;
    }
    lnv_d12_flush_barriers_(d);
    if (has_uav_write) d->uav_written_in_pass = true;
    return LNV_OK;
}

static LnvResult lnv_d12_prepare_compute_(LnvD12_ *d, uint64_t frame, LnvD12Buffer_ *indirect_buf)
{
    const LnvD12ComputePipeline_ *cp = d->compute_pipeline;
    uint32_t ti, ei, si;
    LnvResult r;

    lnv_d12_bind_heaps_(d);
    if (d->compute_root_sig_bound != cp->root_sig) {
        LNV_D12_COM(d->cmd_list, SetComputeRootSignature, cp->root_sig);
        d->compute_root_sig_bound = cp->root_sig;
        d->group_dirty = 0xFu;
    }

    r = lnv_d12_compute_barriers_(d, cp, indirect_buf);
    if (r != LNV_OK) return r;

    if (d->group_dirty != 0u) {
        uint32_t total_needed = 0u;
        for (ti = 0u; ti < cp->table_count; ++ti) {
            if ((d->group_dirty & (1u << cp->tables[ti].group)) != 0u) total_needed += cp->tables[ti].total_descs;
        }
        if (total_needed > 0u && d->active_cbv_cursor + total_needed > d->active_cbv_cap) {
            uint32_t all_needed = 0u;
            D3D12_CPU_DESCRIPTOR_HANDLE tmp_cpu;
            D3D12_GPU_DESCRIPTOR_HANDLE tmp_gpu;
            for (ti = 0u; ti < cp->table_count; ++ti) all_needed += cp->tables[ti].total_descs;
            r = lnv_d12_ring_alloc_(d, frame, all_needed, &tmp_cpu, &tmp_gpu);
            if (r != LNV_OK) return r;
            d->active_cbv_cursor -= all_needed;
            d->group_dirty = 0xFu;
        }
        for (ti = 0u; ti < cp->table_count; ++ti) {
            const LnvD12RootTable_ *tbl = &cp->tables[ti];
            const LnvD12Group_ *grp = &d->groups[tbl->group];
            D3D12_CPU_DESCRIPTOR_HANDLE base_cpu;
            D3D12_GPU_DESCRIPTOR_HANDLE base_gpu;
            if ((d->group_dirty & (1u << tbl->group)) == 0u) continue;
            r = lnv_d12_ring_alloc_(d, frame, tbl->total_descs, &base_cpu, &base_gpu);
            if (r != LNV_OK) return r;
            for (ei = 0u; ei < tbl->entry_count; ++ei) {
                const LnvD12RootTableEntry_ *e = &tbl->entries[ei];
                D3D12_CPU_DESCRIPTOR_HANDLE dst_cpu;
                LnvGpuNative obj = grp->object[e->binding];
                dst_cpu.ptr = base_cpu.ptr + (SIZE_T)e->table_offset * (SIZE_T)d->cbv_stride;
                if (e->kind == LNV_GPU_BINDING_UNIFORM_BUFFER) {
                    if (obj != 0u) {
                        LnvD12Buffer_ *b = LNV_D12_PTR(LnvD12Buffer_, obj);
                        uint64_t off = grp->offset[e->binding];
                        uint64_t rng = (grp->range[e->binding] + 255u) & ~(uint64_t)255u;
                        D3D12_CONSTANT_BUFFER_VIEW_DESC cbvd;
                        if (off + rng > b->alloc_size) rng = b->alloc_size - off;
                        cbvd.BufferLocation = LNV_D12_COM0(b->resource, GetGPUVirtualAddress) + off;
                        cbvd.SizeInBytes = (UINT)rng;
                        LNV_D12_COM(d->device, CreateConstantBufferView, &cbvd, dst_cpu);
                    } else {
                        LNV_D12_COM(d->device, CopyDescriptorsSimple, 1u, dst_cpu, d->null_cbv,
                                    D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
                    }
                } else if (e->kind == LNV_GPU_BINDING_TEXTURE || e->kind == LNV_GPU_BINDING_TEXTURE_ARRAY ||
                           e->kind == LNV_GPU_BINDING_TEXTURE_CUBE || e->kind == LNV_GPU_BINDING_TEXTURE_CUBE_ARRAY) {
                    D3D12_CPU_DESCRIPTOR_HANDLE src_cpu = d->null_srv;
                    if (obj != 0u) {
                        LnvD12Texture_ *t = LNV_D12_PTR(LnvD12Texture_, obj);
                        if (t->srv_slot != LNV_D12_DESC_NONE) src_cpu = t->srv;
                    }
                    LNV_D12_COM(d->device, CopyDescriptorsSimple, 1u, dst_cpu, src_cpu,
                                D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
                } else if (e->kind == LNV_GPU_BINDING_STORAGE_BUFFER_RO && obj != 0u) {
                    LnvD12Buffer_ *b = LNV_D12_PTR(LnvD12Buffer_, obj);
                    D3D12_SHADER_RESOURCE_VIEW_DESC srvd;
                    memset(&srvd, 0, sizeof(srvd));
                    srvd.Format = DXGI_FORMAT_R32_TYPELESS;
                    srvd.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
                    srvd.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
                    srvd.Buffer.FirstElement = grp->offset[e->binding] / 4u;
                    srvd.Buffer.NumElements = (UINT)(grp->range[e->binding] / 4u);
                    srvd.Buffer.Flags = D3D12_BUFFER_SRV_FLAG_RAW;
                    LNV_D12_COM(d->device, CreateShaderResourceView, b->resource, &srvd, dst_cpu);
                } else if (e->kind == LNV_GPU_BINDING_STORAGE_BUFFER_RW && obj != 0u) {
                    LnvD12Buffer_ *b = LNV_D12_PTR(LnvD12Buffer_, obj);
                    D3D12_UNORDERED_ACCESS_VIEW_DESC uavd;
                    memset(&uavd, 0, sizeof(uavd));
                    uavd.Format = DXGI_FORMAT_R32_TYPELESS;
                    uavd.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
                    uavd.Buffer.FirstElement = grp->offset[e->binding] / 4u;
                    uavd.Buffer.NumElements = (UINT)(grp->range[e->binding] / 4u);
                    uavd.Buffer.Flags = D3D12_BUFFER_UAV_FLAG_RAW;
                    LNV_D12_COM(d->device, CreateUnorderedAccessView, b->resource, NULL, &uavd, dst_cpu);
                } else if (e->kind == LNV_GPU_BINDING_STORAGE_TEXTURE && obj != 0u) {
                    LnvD12Texture_ *t = LNV_D12_PTR(LnvD12Texture_, obj);
                    D3D12_UNORDERED_ACCESS_VIEW_DESC uavd;
                    memset(&uavd, 0, sizeof(uavd));
                    uavd.Format = t->view_format;
                    if (t->layers > 1u || t->dimension != LNV_GPU_TEXTURE_DIMENSION_2D) {
                        uavd.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2DARRAY;
                        uavd.Texture2DArray.MipSlice = grp->mip_level[e->binding];
                        uavd.Texture2DArray.FirstArraySlice = grp->array_layer[e->binding];
                        uavd.Texture2DArray.ArraySize = 1u;
                    } else {
                        uavd.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
                        uavd.Texture2D.MipSlice = grp->mip_level[e->binding];
                    }
                    LNV_D12_COM(d->device, CreateUnorderedAccessView, t->resource, NULL, &uavd, dst_cpu);
                } else if (e->kind == LNV_GPU_BINDING_STORAGE_TEXTURE_ARRAY && obj != 0u) {
                    LnvD12Texture_ *t = LNV_D12_PTR(LnvD12Texture_, obj);
                    D3D12_UNORDERED_ACCESS_VIEW_DESC uavd;
                    memset(&uavd, 0, sizeof(uavd));
                    uavd.Format = t->view_format;
                    uavd.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2DARRAY;
                    uavd.Texture2DArray.MipSlice = grp->mip_level[e->binding];
                    uavd.Texture2DArray.FirstArraySlice = 0u;
                    uavd.Texture2DArray.ArraySize = t->layers;
                    LNV_D12_COM(d->device, CreateUnorderedAccessView, t->resource, NULL, &uavd, dst_cpu);
                } else {
                    LNV_D12_COM(d->device, CopyDescriptorsSimple, 1u, dst_cpu, d->null_uav,
                                D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
                }
            }
            LNV_D12_COM(d->cmd_list, SetComputeRootDescriptorTable, tbl->root_idx, base_gpu);
        }
        for (si = 0u; si < cp->sampler_count; ++si) {
            const LnvD12RootSampler_ *rs = &cp->samplers[si];
            LnvGpuNative obj;
            D3D12_GPU_DESCRIPTOR_HANDLE smp_gpu;
            if ((d->group_dirty & (1u << rs->group)) == 0u) continue;
            obj = d->groups[rs->group].object[rs->binding];
            if (obj == 0u) continue;
            smp_gpu.ptr = d->gpu_sampler_gpu_start.ptr + (UINT64)(obj - 1u) * (UINT64)d->sampler_stride;
            LNV_D12_COM(d->cmd_list, SetComputeRootDescriptorTable, rs->root_idx, smp_gpu);
        }
        d->group_dirty = 0u;
    }
    return LNV_OK;
}

static LnvResult lnv_d12_execute(void *self, uint64_t frame, const LnvGpuCmd *cmds, size_t count)
{
    LnvD12_ *d = lnv_d12_(self);
    size_t i;
    LnvResult r;

    d->current_frame = frame;
    r = lnv_d12_open_list_(d, frame);
    if (r != LNV_OK) return r;
    d->undo_count = 0u;
    d->undo_timing_need_begin_ts = d->timing_need_begin_ts;
    d->recording_execute = true;

    if (d->timing_need_begin_ts && d->timing_active_frame == frame && d->timing_heap != NULL && d->timing_count >= 2u) {
        uint32_t base = (uint32_t)(frame % LNV_GPU_MAX_FRAMES_IN_FLIGHT) * d->timing_count;
        LNV_D12_COM(d->cmd_list, EndQuery, d->timing_heap, D3D12_QUERY_TYPE_TIMESTAMP, base + 0u);
        d->timing_need_begin_ts = false;
    }

    r = lnv_d12_emit_inits_(d);
    if (r != LNV_OK) {
        lnv_d12_abort_list_(d);
        return r;
    }

    for (i = 0u; i < count; ++i) {
        const LnvGpuCmd *c = &cmds[i];
        switch (c->type) {
        case LNV_GPU_CMD_BEGIN_PASS:
            r = lnv_d12_exec_begin_pass_(d, frame, c);
            if (r != LNV_OK) {
                lnv_d12_abort_list_(d);
                return r;
            }
            break;
        case LNV_GPU_CMD_END_PASS:
            r = lnv_d12_exec_end_pass_(d);
            if (r != LNV_OK) {
                lnv_d12_abort_list_(d);
                return r;
            }
            break;
        case LNV_GPU_CMD_BEGIN_COMPUTE_PASS:
            d->compute_pipeline = NULL;
            d->uav_written_in_pass = false;
            memset(d->groups, 0, sizeof(d->groups));
            d->group_dirty = 0xFu;
            break;
        case LNV_GPU_CMD_END_COMPUTE_PASS:
            if (d->uav_written_in_pass) {
                lnv_d12_push_uav_barrier_(d, NULL);
                lnv_d12_flush_barriers_(d);
                d->uav_written_in_pass = false;
            }
            d->compute_pipeline = NULL;
            break;
        case LNV_GPU_CMD_SET_PIPELINE: {
            const LnvD12Pipeline_ *p = LNV_D12_PTR(const LnvD12Pipeline_, c->u.set_pipeline.pipeline);
            d->pipeline = p;
            LNV_D12_COM(d->cmd_list, SetPipelineState, p->pso);
            LNV_D12_COM(d->cmd_list, IASetPrimitiveTopology, p->topology);
            d->vb_dirty = true;
            d->group_dirty = 0xFu;
            break;
        }
        case LNV_GPU_CMD_SET_COMPUTE_PIPELINE: {
            const LnvD12ComputePipeline_ *cp = LNV_D12_PTR(const LnvD12ComputePipeline_, c->u.set_pipeline.pipeline);
            d->compute_pipeline = cp;
            LNV_D12_COM(d->cmd_list, SetPipelineState, cp->pso);
            d->group_dirty = 0xFu;
            break;
        }
        case LNV_GPU_CMD_SET_VERTEX_BUFFER:
            d->vb[c->u.vertex_buffer.slot] = LNV_D12_PTR(LnvD12Buffer_, c->u.vertex_buffer.buffer);
            d->vb_offset[c->u.vertex_buffer.slot] = c->u.vertex_buffer.offset;
            d->vb_dirty = true;
            break;
        case LNV_GPU_CMD_SET_INDEX_BUFFER:
            d->ib_buf = LNV_D12_PTR(LnvD12Buffer_, c->u.index_buffer.buffer);
            d->ib_offset = c->u.index_buffer.offset;
            d->ib_format = c->u.index_buffer.format;
            d->ib_dirty = true;
            break;
        case LNV_GPU_CMD_SET_BIND_GROUP: {
            uint32_t g = c->u.bind_group.group;
            uint32_t bi;
            LnvD12Group_ *grp = &d->groups[g];
            memset(grp, 0, sizeof(*grp));
            for (bi = 0u; bi < c->u.bind_group.count; ++bi) {
                const LnvGpuResolvedBinding *rb = &c->u.bind_group.bindings[bi];
                grp->set_mask |= 1u << rb->binding;
                grp->kind[rb->binding] = rb->kind;
                grp->object[rb->binding] = rb->object;
                grp->offset[rb->binding] = rb->offset;
                grp->range[rb->binding] = rb->range;
                grp->mip_level[rb->binding] = rb->mip_level;
                grp->array_layer[rb->binding] = rb->array_layer;
            }
            d->group_dirty |= 1u << g;
            break;
        }
        case LNV_GPU_CMD_DRAW:
            r = lnv_d12_prepare_draw_(d, frame, false, NULL);
            if (r != LNV_OK) {
                lnv_d12_abort_list_(d);
                return r;
            }
            LNV_D12_COM(d->cmd_list, DrawInstanced, c->u.draw.vertex_count, c->u.draw.instance_count,
                        c->u.draw.first_vertex, c->u.draw.first_instance);
            break;
        case LNV_GPU_CMD_DRAW_INDEXED:
            r = lnv_d12_prepare_draw_(d, frame, true, NULL);
            if (r != LNV_OK) {
                lnv_d12_abort_list_(d);
                return r;
            }
            LNV_D12_COM(d->cmd_list, DrawIndexedInstanced, c->u.draw_indexed.index_count,
                        c->u.draw_indexed.instance_count, c->u.draw_indexed.first_index, c->u.draw_indexed.base_vertex,
                        c->u.draw_indexed.first_instance);
            break;
        case LNV_GPU_CMD_DRAW_INDIRECT: {
            LnvD12Buffer_ *ib = LNV_D12_PTR(LnvD12Buffer_, c->u.indirect.buffer);
            r = lnv_d12_prepare_draw_(d, frame, false, ib);
            if (r != LNV_OK) {
                lnv_d12_abort_list_(d);
                return r;
            }
            LNV_D12_COM(d->cmd_list, ExecuteIndirect, d->sig_draw, 1u, ib->resource, c->u.indirect.offset, NULL, 0u);
            break;
        }
        case LNV_GPU_CMD_DRAW_INDEXED_INDIRECT: {
            LnvD12Buffer_ *ib = LNV_D12_PTR(LnvD12Buffer_, c->u.indirect.buffer);
            r = lnv_d12_prepare_draw_(d, frame, true, ib);
            if (r != LNV_OK) {
                lnv_d12_abort_list_(d);
                return r;
            }
            LNV_D12_COM(d->cmd_list, ExecuteIndirect, d->sig_draw_indexed, 1u, ib->resource, c->u.indirect.offset, NULL,
                        0u);
            break;
        }
        case LNV_GPU_CMD_DISPATCH:
            r = lnv_d12_prepare_compute_(d, frame, NULL);
            if (r != LNV_OK) {
                lnv_d12_abort_list_(d);
                return r;
            }
            LNV_D12_COM(d->cmd_list, Dispatch, c->u.dispatch.groups_x, c->u.dispatch.groups_y, c->u.dispatch.groups_z);
            break;
        case LNV_GPU_CMD_DISPATCH_INDIRECT: {
            LnvD12Buffer_ *ib = LNV_D12_PTR(LnvD12Buffer_, c->u.indirect.buffer);
            r = lnv_d12_prepare_compute_(d, frame, ib);
            if (r != LNV_OK) {
                lnv_d12_abort_list_(d);
                return r;
            }
            LNV_D12_COM(d->cmd_list, ExecuteIndirect, d->sig_dispatch, 1u, ib->resource, c->u.indirect.offset, NULL, 0u);
            break;
        }
        case LNV_GPU_CMD_SET_VIEWPORT: {
            D3D12_VIEWPORT vp;
            vp.TopLeftX = c->u.viewport.x;
            vp.TopLeftY = c->u.viewport.y;
            vp.Width = c->u.viewport.width;
            vp.Height = c->u.viewport.height;
            vp.MinDepth = c->u.viewport.min_depth;
            vp.MaxDepth = c->u.viewport.max_depth;
            LNV_D12_COM(d->cmd_list, RSSetViewports, 1u, &vp);
            break;
        }
        case LNV_GPU_CMD_SET_SCISSOR: {
            D3D12_RECT sc;
            sc.left = (LONG)c->u.scissor.x;
            sc.top = (LONG)c->u.scissor.y;
            sc.right = (LONG)(c->u.scissor.x + c->u.scissor.width);
            sc.bottom = (LONG)(c->u.scissor.y + c->u.scissor.height);
            LNV_D12_COM(d->cmd_list, RSSetScissorRects, 1u, &sc);
            break;
        }
        case LNV_GPU_CMD_SET_STENCIL_REF:
            LNV_D12_COM(d->cmd_list, OMSetStencilRef, c->u.stencil_ref.reference);
            break;
        case LNV_GPU_CMD_COPY_BUFFER: {
            LnvD12Buffer_ *src = LNV_D12_PTR(LnvD12Buffer_, c->u.copy_buffer.src);
            LnvD12Buffer_ *dst = LNV_D12_PTR(LnvD12Buffer_, c->u.copy_buffer.dst);
            if (src == dst) {
                /* D3D12 forbids a buffer being both COPY_SOURCE and COPY_DEST in one CopyBufferRegion;
                 * bounce non-overlapping self-copy through a temporary default buffer (30#4). */
                D3D12_RESOURCE_DESC trd;
                ID3D12Resource *tmp_res = NULL;
                LnvD12Allocation_ *tmp_alloc = NULL;
                HRESULT hr;
                if (lnv_d12_reserve_staging_(d, 1u) != LNV_OK) {
                    lnv_d12_abort_list_(d);
                    return lnv_context_fail(d->ctx, LNV_ERR_OUT_OF_MEMORY, "D3D12: out of memory");
                }
                memset(&trd, 0, sizeof(trd));
                trd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
                trd.Width = (UINT64)c->u.copy_buffer.size;
                trd.Height = 1u;
                trd.DepthOrArraySize = 1u;
                trd.MipLevels = 1u;
                trd.Format = DXGI_FORMAT_UNKNOWN;
                trd.SampleDesc.Count = 1u;
                trd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
                hr = lnv_d12_ma_create_resource_(d->ma, D3D12_HEAP_TYPE_DEFAULT, &trd, D3D12_RESOURCE_STATE_COPY_DEST,
                                                 NULL, false, &tmp_alloc, &tmp_res);
                if (FAILED(hr) || tmp_res == NULL) {
                    lnv_d12_abort_list_(d);
                    return lnv_d12_result_(d, FAILED(hr) ? hr : E_FAIL, "D3D12MA::CreateResource (self-copy tmp)");
                }
                r = lnv_d12_transition_buffer_(d, src, D3D12_RESOURCE_STATE_COPY_SOURCE);
                if (r != LNV_OK) {
                    lnv_d12_ma_free_resource_(tmp_alloc, tmp_res);
                    lnv_d12_abort_list_(d);
                    return r;
                }
                lnv_d12_flush_barriers_(d);
                LNV_D12_COM(d->cmd_list, CopyBufferRegion, tmp_res, 0u, src->resource, c->u.copy_buffer.src_offset,
                            c->u.copy_buffer.size);
                lnv_d12_push_transition_(d, tmp_res, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
                                         D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COPY_SOURCE);
                r = lnv_d12_transition_buffer_(d, src, D3D12_RESOURCE_STATE_COPY_DEST);
                if (r != LNV_OK) {
                    lnv_d12_ma_free_resource_(tmp_alloc, tmp_res);
                    lnv_d12_abort_list_(d);
                    return r;
                }
                lnv_d12_flush_barriers_(d);
                LNV_D12_COM(d->cmd_list, CopyBufferRegion, dst->resource, c->u.copy_buffer.dst_offset, tmp_res, 0u,
                            c->u.copy_buffer.size);
                (void)lnv_d12_defer_staging_(d, frame, tmp_res, tmp_alloc);
            } else {
                r = lnv_d12_transition_buffer_(d, src, D3D12_RESOURCE_STATE_COPY_SOURCE);
                if (r != LNV_OK) { lnv_d12_abort_list_(d); return r; }
                r = lnv_d12_transition_buffer_(d, dst, D3D12_RESOURCE_STATE_COPY_DEST);
                if (r != LNV_OK) { lnv_d12_abort_list_(d); return r; }
                lnv_d12_flush_barriers_(d);
                LNV_D12_COM(d->cmd_list, CopyBufferRegion, dst->resource, c->u.copy_buffer.dst_offset, src->resource,
                            c->u.copy_buffer.src_offset, c->u.copy_buffer.size);
            }
            break;
        }
        case LNV_GPU_CMD_COPY_BUFFER_TO_TEXTURE: {
            LnvD12Buffer_ *src = LNV_D12_PTR(LnvD12Buffer_, c->u.copy_texture.buffer);
            LnvD12Texture_ *dst = LNV_D12_PTR(LnvD12Texture_, c->u.copy_texture.texture);
            D3D12_TEXTURE_COPY_LOCATION dst_loc, src_loc;
            r = lnv_d12_transition_buffer_(d, src, D3D12_RESOURCE_STATE_COPY_SOURCE);
            if (r != LNV_OK) { lnv_d12_abort_list_(d); return r; }
            r = lnv_d12_transition_tex_all_planes_(d, dst, c->u.copy_texture.region.mip,
                                                   c->u.copy_texture.region.layer, D3D12_RESOURCE_STATE_COPY_DEST);
            if (r != LNV_OK) { lnv_d12_abort_list_(d); return r; }
            lnv_d12_flush_barriers_(d);
            memset(&dst_loc, 0, sizeof(dst_loc));
            dst_loc.pResource = dst->resource;
            dst_loc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
            dst_loc.SubresourceIndex =
                lnv_d12_subresource_(dst, c->u.copy_texture.region.mip, c->u.copy_texture.region.layer, 0u);
            memset(&src_loc, 0, sizeof(src_loc));
            src_loc.pResource = src->resource;
            src_loc.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
            src_loc.PlacedFootprint.Offset = c->u.copy_texture.buffer_offset;
            src_loc.PlacedFootprint.Footprint.Format = lnv_d12_copy_format_(c->u.copy_texture.format);
            src_loc.PlacedFootprint.Footprint.Width = c->u.copy_texture.region.width;
            src_loc.PlacedFootprint.Footprint.Height = c->u.copy_texture.region.height;
            src_loc.PlacedFootprint.Footprint.Depth = 1u;
            src_loc.PlacedFootprint.Footprint.RowPitch = c->u.copy_texture.row_pitch;
            LNV_D12_COM(d->cmd_list, CopyTextureRegion, &dst_loc, c->u.copy_texture.region.x,
                        c->u.copy_texture.region.y, 0u, &src_loc, NULL);
            r = lnv_d12_tex_clear_init_(
                d, dst, lnv_d12_state_index_(dst, c->u.copy_texture.region.mip, c->u.copy_texture.region.layer, 0u));
            if (r != LNV_OK) { lnv_d12_abort_list_(d); return r; }
            break;
        }
        case LNV_GPU_CMD_COPY_TEXTURE_TO_BUFFER: {
            LnvD12Texture_ *src = LNV_D12_PTR(LnvD12Texture_, c->u.copy_texture.texture);
            LnvD12Buffer_ *dst = LNV_D12_PTR(LnvD12Buffer_, c->u.copy_texture.buffer);
            D3D12_TEXTURE_COPY_LOCATION dst_loc, src_loc;
            D3D12_BOX box;
            r = lnv_d12_transition_tex_all_planes_(d, src, c->u.copy_texture.region.mip,
                                                   c->u.copy_texture.region.layer, D3D12_RESOURCE_STATE_COPY_SOURCE);
            if (r != LNV_OK) { lnv_d12_abort_list_(d); return r; }
            r = lnv_d12_transition_buffer_(d, dst, D3D12_RESOURCE_STATE_COPY_DEST);
            if (r != LNV_OK) { lnv_d12_abort_list_(d); return r; }
            lnv_d12_flush_barriers_(d);
            memset(&dst_loc, 0, sizeof(dst_loc));
            dst_loc.pResource = dst->resource;
            dst_loc.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
            dst_loc.PlacedFootprint.Offset = c->u.copy_texture.buffer_offset;
            dst_loc.PlacedFootprint.Footprint.Format = lnv_d12_copy_format_(c->u.copy_texture.format);
            dst_loc.PlacedFootprint.Footprint.Width = c->u.copy_texture.region.width;
            dst_loc.PlacedFootprint.Footprint.Height = c->u.copy_texture.region.height;
            dst_loc.PlacedFootprint.Footprint.Depth = 1u;
            dst_loc.PlacedFootprint.Footprint.RowPitch = c->u.copy_texture.row_pitch;
            memset(&src_loc, 0, sizeof(src_loc));
            src_loc.pResource = src->resource;
            src_loc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
            src_loc.SubresourceIndex =
                lnv_d12_subresource_(src, c->u.copy_texture.region.mip, c->u.copy_texture.region.layer, 0u);
            box.left = c->u.copy_texture.region.x;
            box.top = c->u.copy_texture.region.y;
            box.front = 0u;
            box.right = c->u.copy_texture.region.x + c->u.copy_texture.region.width;
            box.bottom = c->u.copy_texture.region.y + c->u.copy_texture.region.height;
            box.back = 1u;
            LNV_D12_COM(d->cmd_list, CopyTextureRegion, &dst_loc, 0u, 0u, 0u, &src_loc, &box);
            break;
        }
        case LNV_GPU_CMD_COPY_TEXTURE: {
            const LnvGpuCopyTexture *ct = c->u.copy_tex_to_tex;
            LnvD12Texture_ *src = LNV_D12_PTR(LnvD12Texture_, ct->src);
            LnvD12Texture_ *dst = LNV_D12_PTR(LnvD12Texture_, ct->dst);
            uint32_t planes = src->plane_count < dst->plane_count ? src->plane_count : dst->plane_count;
            uint32_t plane;
            D3D12_TEXTURE_COPY_LOCATION dst_loc, src_loc;
            D3D12_BOX box;
            bool self_sub = (src == dst && ct->src_region.mip == ct->dst_region.mip &&
                             ct->src_region.layer == ct->dst_region.layer);
            box.left = ct->src_region.x;
            box.top = ct->src_region.y;
            box.front = 0u;
            box.right = ct->src_region.x + ct->src_region.width;
            box.bottom = ct->src_region.y + ct->src_region.height;
            box.back = 1u;
            if (self_sub) {
                /* D3D12 forbids one subresource being COPY_SOURCE and COPY_DEST simultaneously; stage via a temp texture (H3). */
                D3D12_RESOURCE_DESC trd;
                D3D12_BOX tmp_box;
                LnvD12Allocation_ *tmp_alloc = NULL;
                ID3D12Resource *tmp_res = NULL;
                bool is_depth = lnv_gpu_format_is_depth_(src->format);
                HRESULT hr;
                if (lnv_d12_reserve_staging_(d, 1u) != LNV_OK) {
                    lnv_d12_abort_list_(d);
                    return lnv_context_fail(d->ctx, LNV_ERR_OUT_OF_MEMORY, "D3D12: out of memory");
                }
                memset(&trd, 0, sizeof(trd));
                trd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
                trd.Width = ct->src_region.width;
                trd.Height = ct->src_region.height;
                trd.DepthOrArraySize = 1u;
                trd.MipLevels = 1u;
                trd.Format = (is_depth && (src->usage & LNV_GPU_TEXTURE_SAMPLED) != 0u)
                                 ? lnv_d12_depth_typeless_(src->format)
                                 : src->view_format;
                trd.SampleDesc.Count = src->sample_count != 0u ? src->sample_count : 1u;
                trd.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
                trd.Flags = is_depth ? D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL : D3D12_RESOURCE_FLAG_NONE;
                hr = lnv_d12_ma_create_resource_(d->ma, D3D12_HEAP_TYPE_DEFAULT, &trd, D3D12_RESOURCE_STATE_COPY_DEST,
                                                 NULL, false, &tmp_alloc, &tmp_res);
                if (FAILED(hr) || tmp_res == NULL) {
                    lnv_d12_abort_list_(d);
                    return lnv_d12_result_(d, FAILED(hr) ? hr : E_FAIL, "D3D12MA::CreateResource (tex self-copy tmp)");
                }
                r = lnv_d12_transition_tex_all_planes_(d, src, ct->src_region.mip, ct->src_region.layer,
                                                       D3D12_RESOURCE_STATE_COPY_SOURCE);
                if (r != LNV_OK) {
                    lnv_d12_ma_free_resource_(tmp_alloc, tmp_res);
                    lnv_d12_abort_list_(d);
                    return r;
                }
                lnv_d12_flush_barriers_(d);
                for (plane = 0u; plane < planes; ++plane) {
                    memset(&dst_loc, 0, sizeof(dst_loc));
                    dst_loc.pResource = tmp_res;
                    dst_loc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
                    dst_loc.SubresourceIndex = plane;
                    memset(&src_loc, 0, sizeof(src_loc));
                    src_loc.pResource = src->resource;
                    src_loc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
                    src_loc.SubresourceIndex = lnv_d12_subresource_(src, ct->src_region.mip, ct->src_region.layer, plane);
                    LNV_D12_COM(d->cmd_list, CopyTextureRegion, &dst_loc, 0u, 0u, 0u, &src_loc, &box);
                }
                lnv_d12_push_transition_(d, tmp_res, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
                                         D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COPY_SOURCE);
                r = lnv_d12_transition_tex_all_planes_(d, dst, ct->dst_region.mip, ct->dst_region.layer,
                                                       D3D12_RESOURCE_STATE_COPY_DEST);
                if (r != LNV_OK) {
                    lnv_d12_ma_free_resource_(tmp_alloc, tmp_res);
                    lnv_d12_abort_list_(d);
                    return r;
                }
                lnv_d12_flush_barriers_(d);
                tmp_box.left = 0u;
                tmp_box.top = 0u;
                tmp_box.front = 0u;
                tmp_box.right = ct->src_region.width;
                tmp_box.bottom = ct->src_region.height;
                tmp_box.back = 1u;
                for (plane = 0u; plane < planes; ++plane) {
                    memset(&dst_loc, 0, sizeof(dst_loc));
                    dst_loc.pResource = dst->resource;
                    dst_loc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
                    dst_loc.SubresourceIndex = lnv_d12_subresource_(dst, ct->dst_region.mip, ct->dst_region.layer, plane);
                    memset(&src_loc, 0, sizeof(src_loc));
                    src_loc.pResource = tmp_res;
                    src_loc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
                    src_loc.SubresourceIndex = plane;
                    LNV_D12_COM(d->cmd_list, CopyTextureRegion, &dst_loc, ct->dst_region.x, ct->dst_region.y, 0u,
                                &src_loc, &tmp_box);
                    r = lnv_d12_tex_clear_init_(d, dst,
                                                lnv_d12_state_index_(dst, ct->dst_region.mip, ct->dst_region.layer, plane));
                    if (r != LNV_OK) {
                        lnv_d12_ma_free_resource_(tmp_alloc, tmp_res);
                        lnv_d12_abort_list_(d);
                        return r;
                    }
                }
                (void)lnv_d12_defer_staging_(d, frame, tmp_res, tmp_alloc);
            } else {
                r = lnv_d12_transition_tex_all_planes_(d, src, ct->src_region.mip, ct->src_region.layer,
                                                       D3D12_RESOURCE_STATE_COPY_SOURCE);
                if (r != LNV_OK) { lnv_d12_abort_list_(d); return r; }
                r = lnv_d12_transition_tex_all_planes_(d, dst, ct->dst_region.mip, ct->dst_region.layer,
                                                       D3D12_RESOURCE_STATE_COPY_DEST);
                if (r != LNV_OK) { lnv_d12_abort_list_(d); return r; }
                lnv_d12_flush_barriers_(d);
                for (plane = 0u; plane < planes; ++plane) {
                    memset(&dst_loc, 0, sizeof(dst_loc));
                    dst_loc.pResource = dst->resource;
                    dst_loc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
                    dst_loc.SubresourceIndex = lnv_d12_subresource_(dst, ct->dst_region.mip, ct->dst_region.layer, plane);
                    memset(&src_loc, 0, sizeof(src_loc));
                    src_loc.pResource = src->resource;
                    src_loc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
                    src_loc.SubresourceIndex = lnv_d12_subresource_(src, ct->src_region.mip, ct->src_region.layer, plane);
                    LNV_D12_COM(d->cmd_list, CopyTextureRegion, &dst_loc, ct->dst_region.x, ct->dst_region.y, 0u,
                                &src_loc, &box);
                    r = lnv_d12_tex_clear_init_(d, dst,
                                                lnv_d12_state_index_(dst, ct->dst_region.mip, ct->dst_region.layer, plane));
                    if (r != LNV_OK) { lnv_d12_abort_list_(d); return r; }
                }
            }
            break;
        }
        case LNV_GPU_CMD_TIMESTAMP:
            if (d->timing_heap != NULL && c->u.timestamp.index < d->timing_count) {
                uint32_t base = (uint32_t)(frame % LNV_GPU_MAX_FRAMES_IN_FLIGHT) * d->timing_count;
                LNV_D12_COM(d->cmd_list, EndQuery, d->timing_heap, D3D12_QUERY_TYPE_TIMESTAMP,
                            base + c->u.timestamp.index);
            }
            break;
        default:
            lnv_d12_abort_list_(d);
            return lnv_context_fail(d->ctx, LNV_ERR_INVALID_DATA, "D3D12: unknown command %u", (unsigned)c->type);
        }
    }

    /* Pre-reserve staging slots before submitting so commit_inits_ never releases an in-flight buffer (30#7 / 39#4). */
    if (d->init_count > 0u && lnv_d12_reserve_staging_(d, d->init_count) != LNV_OK) {
        lnv_d12_abort_list_(d);
        return lnv_context_fail(d->ctx, LNV_ERR_OUT_OF_MEMORY, "D3D12: out of memory");
    }
    r = lnv_d12_submit_list_(d);
    if (r == LNV_OK) {
        lnv_d12_commit_inits_(d, frame);
    }
    return r;
}

static LnvResult lnv_d12_end_frame(void *self, uint64_t frame)
{
    LnvD12_ *d = lnv_d12_(self);
    HRESULT hr;
    d->current_frame = frame;
    if (d->imported) {
        d->host_cmd_list = NULL;
        if (lnv_d12_removed_(d)) return lnv_context_fail(d->ctx, LNV_ERR_DEVICE_LOST, "D3D12: the device was removed");
        return LNV_OK;
    }
    hr = LNV_D12_COM(d->queue, Signal, d->frame_fence, frame);
    if (FAILED(hr)) return lnv_d12_result_(d, hr, "ID3D12CommandQueue::Signal");
    if (frame > d->signaled_frame) d->signaled_frame = frame;
    (void)lnv_d12_completed_frame(d);
    if (lnv_d12_removed_(d)) return lnv_context_fail(d->ctx, LNV_ERR_DEVICE_LOST, "D3D12: the device was removed");
    return LNV_OK;
}

/* ==== Swapchains (IDXGISwapChain3, Flip-Discard + Waitable + Tearing) ======================= */

static void lnv_d12_swapchain_release_backs_(LnvD12_ *d, LnvD12Swapchain_ *s)
{
    uint32_t i;
    for (i = 0u; i < s->buffer_count; ++i) {
        LnvD12Texture_ *b = &s->backs[i];
        if (b->rtv_slot != LNV_D12_DESC_NONE) {
            lnv_d12_desc_pool_free_(&d->rtv_pool, b->rtv_slot);
            b->rtv_slot = LNV_D12_DESC_NONE;
        }
        LNV_D12_RELEASE(b->resource);
    }
}

static LnvResult lnv_d12_swapchain_bind_backs_(LnvD12_ *d, LnvD12Swapchain_ *s)
{
    uint32_t i;
    for (i = 0u; i < s->buffer_count; ++i) {
        LnvD12Texture_ *b = &s->backs[i];
        D3D12_RENDER_TARGET_VIEW_DESC rtvd;
        HRESULT hr;
        LnvResult r;
        memset(b, 0, sizeof(*b));
        b->rtv_slot = LNV_D12_DESC_NONE;
        b->dsv_slot = LNV_D12_DESC_NONE;
        b->srv_slot = LNV_D12_DESC_NONE;
        b->format = s->format;
        b->view_format = s->view_format;
        b->dimension = LNV_GPU_TEXTURE_DIMENSION_2D;
        b->usage = LNV_GPU_TEXTURE_RENDER_TARGET;
        b->width = s->width;
        b->height = s->height;
        b->mips = 1u;
        b->layers = 1u;
        b->sample_count = 1u;
        b->plane_count = 1u;
        b->subresource_count = 1u;
        b->inline_state = D3D12_RESOURCE_STATE_PRESENT;
        b->states = &b->inline_state;
        b->is_swapchain = true;

        hr = LNV_D12_COM(s->swapchain, GetBuffer, i, LNV_D12_REF(IID_ID3D12Resource), (void **)&b->resource);
        if (FAILED(hr) || b->resource == NULL) {
            lnv_d12_swapchain_release_backs_(d, s);
            return lnv_d12_result_(d, FAILED(hr) ? hr : E_FAIL, "IDXGISwapChain3::GetBuffer");
        }
        r = lnv_d12_desc_pool_alloc_(d, &d->rtv_pool, &b->rtv_slot, &b->rtv);
        if (r != LNV_OK) {
            lnv_d12_swapchain_release_backs_(d, s);
            return r;
        }
        memset(&rtvd, 0, sizeof(rtvd));
        rtvd.Format = s->view_format;
        rtvd.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D;
        LNV_D12_COM(d->device, CreateRenderTargetView, b->resource, &rtvd, b->rtv);
    }
    return LNV_OK;
}

static DXGI_FORMAT lnv_d12_swapchain_storage_(LnvGpuFormat format)
{
    return format == LNV_GPU_FORMAT_BGRA8_UNORM_SRGB ? DXGI_FORMAT_B8G8R8A8_UNORM
         : format == LNV_GPU_FORMAT_RGBA8_UNORM_SRGB ? DXGI_FORMAT_R8G8B8A8_UNORM
                                                     : lnv_d12_format_(format);
}

static LnvResult lnv_d12_swapchain_create(void *self, const LnvGpuSwapchainDesc *desc, LnvGpuNative *out,
                                          LnvGpuFormat *out_format)
{
    LnvD12_ *d = lnv_d12_(self);
    LnvD12Swapchain_ *s;
    DXGI_SWAP_CHAIN_DESC1 sd;
    IDXGISwapChain1 *sc1 = NULL;
    LnvGpuFormat chosen = desc->format != LNV_GPU_FORMAT_UNDEFINED ? desc->format : LNV_GPU_FORMAT_BGRA8_UNORM;
    bool want_premul = LNV_DESC_HAS(desc, LnvGpuSwapchainDesc, alpha_mode) &&
                       desc->alpha_mode == LNV_GPU_ALPHA_PREMULTIPLIED;
    HWND hwnd;
    HRESULT hr;
    LnvResult r;

    if (desc->surface.kind != LNV_NATIVE_SURFACE_WIN32) {
        return lnv_context_fail(d->ctx, LNV_ERR_UNSUPPORTED, "D3D12: swapchains need a win32 surface, not %s",
                                lnv_native_surface_kind_name(desc->surface.kind));
    }
    if (d->factory == NULL || d->queue == NULL) {
        return lnv_context_fail(d->ctx, LNV_ERR_UNSUPPORTED, "D3D12: no DXGI factory or command queue");
    }
    hwnd = (HWND)desc->surface.window;
    if (want_premul) {
        if (hwnd == NULL || !IsWindow(hwnd)) {
            return lnv_context_fail(d->ctx, LNV_ERR_INVALID_ARGUMENT,
                                    "D3D12: invalid HWND for transparent swapchain");
        }
        if ((GetWindowLongPtrW(hwnd, GWL_EXSTYLE) & WS_EX_NOREDIRECTIONBITMAP) == 0) {
            return lnv_context_fail(d->ctx, LNV_ERR_PRECONDITION,
                                    "D3D12: transparent swapchain requires HWND with WS_EX_NOREDIRECTIONBITMAP (LNV_PLATFORM_WINDOW_TRANSPARENT)");
        }
    }
    s = (LnvD12Swapchain_ *)lnv_alloc(d->allocator, sizeof(LnvD12Swapchain_), LNV_ALIGNOF(LnvD12Swapchain_));
    if (s == NULL) return lnv_context_fail(d->ctx, LNV_ERR_OUT_OF_MEMORY, "D3D12: out of memory");
    memset(s, 0, sizeof(*s));
    for (s->buffer_count = 0u; s->buffer_count < LNV_D12_SWAPCHAIN_BUFFERS; ++s->buffer_count) {
        s->backs[s->buffer_count].rtv_slot = LNV_D12_DESC_NONE;
        s->backs[s->buffer_count].dsv_slot = LNV_D12_DESC_NONE;
    }
    s->buffer_count = LNV_D12_SWAPCHAIN_BUFFERS;
    s->format = chosen;
    s->view_format = lnv_d12_format_(chosen);
    s->storage_format = lnv_d12_swapchain_storage_(chosen);
    s->mode = desc->present_mode;
    s->hwnd = hwnd;
    s->composition = want_premul;
    /* DXGI forbids ALLOW_TEARING on DirectComposition swapchains (RFC-0030 §2). */
    s->flags = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;
    if (!s->composition && d->tearing) s->flags |= DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING;
    s->width = desc->width;
    s->height = desc->height;

    memset(&sd, 0, sizeof(sd));
    sd.Width = desc->width;
    sd.Height = desc->height;
    sd.Format = s->storage_format;
    sd.SampleDesc.Count = 1u;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.BufferCount = s->buffer_count;
    sd.Scaling = DXGI_SCALING_STRETCH;
    sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    sd.AlphaMode = s->composition ? DXGI_ALPHA_MODE_PREMULTIPLIED : DXGI_ALPHA_MODE_UNSPECIFIED;
    sd.Flags = s->flags;

    /* D3D12 CreateSwapChainForHwnd / ForComposition take the direct command queue, not the device. */
    if (s->composition) {
        hr = LNV_D12_COM(d->factory, CreateSwapChainForComposition, (IUnknown *)d->queue, &sd, NULL, &sc1);
        if (FAILED(hr) || sc1 == NULL) {
            lnv_free(d->allocator, s, sizeof(LnvD12Swapchain_), LNV_ALIGNOF(LnvD12Swapchain_));
            return lnv_d12_result_(d, FAILED(hr) ? hr : E_FAIL, "CreateSwapChainForComposition");
        }
    } else {
        hr = LNV_D12_COM(d->factory, CreateSwapChainForHwnd, (IUnknown *)d->queue, hwnd, &sd, NULL, NULL, &sc1);
        if (FAILED(hr) || sc1 == NULL) {
            lnv_free(d->allocator, s, sizeof(LnvD12Swapchain_), LNV_ALIGNOF(LnvD12Swapchain_));
            return lnv_d12_result_(d, FAILED(hr) ? hr : E_FAIL, "CreateSwapChainForHwnd");
        }
        (void)LNV_D12_COM(d->factory, MakeWindowAssociation, hwnd, DXGI_MWA_NO_ALT_ENTER);
    }
    hr = LNV_D12_COM(sc1, QueryInterface, LNV_D12_REF(IID_IDXGISwapChain3), (void **)&s->swapchain);
    LNV_D12_RELEASE(sc1);
    if (FAILED(hr) || s->swapchain == NULL) {
        lnv_free(d->allocator, s, sizeof(LnvD12Swapchain_), LNV_ALIGNOF(LnvD12Swapchain_));
        return lnv_d12_result_(d, FAILED(hr) ? hr : E_FAIL, "QueryInterface(IDXGISwapChain3)");
    }
    if (s->composition) {
        r = lnv_dcomp_attach_(d->allocator, d->ctx, hwnd, NULL, (void *)s->swapchain, &s->dcomp);
        if (r != LNV_OK) {
            LNV_D12_RELEASE(s->swapchain);
            lnv_free(d->allocator, s, sizeof(LnvD12Swapchain_), LNV_ALIGNOF(LnvD12Swapchain_));
            return r;
        }
    }
    (void)LNV_D12_COM(s->swapchain, SetMaximumFrameLatency, 1u);
    s->waitable = LNV_D12_COM0(s->swapchain, GetFrameLatencyWaitableObject);

    r = lnv_d12_swapchain_bind_backs_(d, s);
    if (r != LNV_OK) {
        lnv_dcomp_destroy_(s->dcomp);
        s->dcomp = NULL;
        LNV_D12_RELEASE(s->swapchain);
        if (s->waitable != NULL) (void)CloseHandle(s->waitable);
        lnv_free(d->allocator, s, sizeof(LnvD12Swapchain_), LNV_ALIGNOF(LnvD12Swapchain_));
        return r;
    }

    *out = LNV_D12_NATIVE(s);
    if (out_format != NULL) *out_format = chosen;
    return LNV_OK;
}

static void lnv_d12_swapchain_destroy(void *self, LnvGpuNative n)
{
    LnvD12_ *d = lnv_d12_(self);
    LnvD12Swapchain_ *s = LNV_D12_PTR(LnvD12Swapchain_, n);
    if (s == NULL) return;
    (void)lnv_d12_wait_idle_(d);
    lnv_d12_swapchain_release_backs_(d, s);
    lnv_dcomp_destroy_(s->dcomp);
    s->dcomp = NULL;
    LNV_D12_RELEASE(s->swapchain);
    if (s->waitable != NULL) {
        (void)CloseHandle(s->waitable);
        s->waitable = NULL;
    }
    lnv_free(d->allocator, s, sizeof(LnvD12Swapchain_), LNV_ALIGNOF(LnvD12Swapchain_));
}

static LnvResult lnv_d12_swapchain_resize(void *self, LnvGpuNative n, uint32_t width, uint32_t height)
{
    LnvD12_ *d = lnv_d12_(self);
    LnvD12Swapchain_ *s = LNV_D12_PTR(LnvD12Swapchain_, n);
    HRESULT hr;
    LnvResult r;
    if (width == 0u || height == 0u) {
        s->width = 0u;
        s->height = 0u;
        return LNV_OK;
    }
    r = lnv_d12_wait_idle_(d);
    if (r != LNV_OK) return r;
    lnv_d12_swapchain_release_backs_(d, s);
    /* Clear dimensions immediately so failed ResizeBuffers/bind_backs_ cannot hand out NULL backs (30#6 / 39#6). */
    s->width = 0u;
    s->height = 0u;
    hr = LNV_D12_COM(s->swapchain, ResizeBuffers, s->buffer_count, width, height, DXGI_FORMAT_UNKNOWN, s->flags);
    if (FAILED(hr)) return lnv_d12_result_(d, hr, "IDXGISwapChain3::ResizeBuffers");
    s->width = width;
    s->height = height;
    r = lnv_d12_swapchain_bind_backs_(d, s);
    if (r != LNV_OK) {
        s->width = 0u;
        s->height = 0u;
    } else if (s->feedback.enabled) {
        UINT last_pc = 0u;
        HRESULT pc_hr = LNV_D12_COM(s->swapchain, GetLastPresentCount, &last_pc);
        lnv_dxgi_fb_on_resize_(&s->feedback, pc_hr, last_pc);
    }
    return r;
}

static uint32_t lnv_d12_surface_color_spaces(void *self, const LnvNativeSurface *surface, LnvGpuNative swapchain)
{
    (void)swapchain;
    return lnv_dxgi_color_spaces_(&lnv_d12_(self)->caps, surface);
}

/* Buffers of the format `storage` and size `width` x `height`, and what their values mean. */
static HRESULT lnv_d12_swapchain_reformat_(LnvD12Swapchain_ *s, uint32_t width, uint32_t height, DXGI_FORMAT storage)
{
    HRESULT hr = LNV_D12_COM(s->swapchain, ResizeBuffers, s->buffer_count, width, height, storage, s->flags);
    return SUCCEEDED(hr) ? lnv_dxgi_apply_color_space_(s->swapchain, storage) : hr;
}

/* ResizeBuffers changes the format of the buffers without a new swapchain, so the window does not flash. */
static LnvResult lnv_d12_swapchain_set_color_space(void *self, LnvGpuNative n, LnvGpuFormat format, LnvGpuColorSpace color_space,
                                                   LnvGpuFormat *out_format)
{
    LnvD12_ *d = lnv_d12_(self);
    LnvD12Swapchain_ *s = LNV_D12_PTR(LnvD12Swapchain_, n);
    const LnvGpuFormat chosen = format != LNV_GPU_FORMAT_UNDEFINED ? format : LNV_GPU_FORMAT_BGRA8_UNORM;
    const LnvGpuFormat before = s->format;
    const DXGI_FORMAT storage = lnv_d12_swapchain_storage_(chosen);
    const uint32_t width = s->width, height = s->height;
    DXGI_SWAP_CHAIN_DESC1 sd;
    HRESULT hr;
    LnvResult r;
    if (color_space == LNV_GPU_COLOR_SPACE_DISPLAY_P3 || !d->caps.hdr_output) {
        return lnv_context_fail(d->ctx, LNV_ERR_UNSUPPORTED, "D3D12: the swapchain cannot have color space %u", (unsigned)color_space);
    }
    hr = LNV_D12_COM(s->swapchain, GetDesc1, &sd);   /* the size of the buffers, also while the window is minimized */
    if (FAILED(hr)) return lnv_d12_result_(d, hr, "IDXGISwapChain3::GetDesc1");
    r = lnv_d12_wait_idle_(d);
    if (r != LNV_OK) return r;
    lnv_d12_swapchain_release_backs_(d, s);
    hr = lnv_d12_swapchain_reformat_(s, sd.Width, sd.Height, storage);
    if (FAILED(hr)) {
        r = hr == DXGI_ERROR_UNSUPPORTED ? lnv_d12_fail_(d, LNV_ERR_UNSUPPORTED, "IDXGISwapChain3::SetColorSpace1", hr)
                                         : lnv_d12_result_(d, hr, "IDXGISwapChain3::ResizeBuffers (color space)");
        (void)lnv_d12_swapchain_reformat_(s, sd.Width, sd.Height, s->storage_format);
    } else {
        s->format = chosen;
        s->view_format = lnv_d12_format_(chosen);
        s->storage_format = storage;
    }
    /* The render target views need the size of the buffers. */
    s->width = sd.Width;
    s->height = sd.Height;
    if (r == LNV_OK) {
        r = lnv_d12_swapchain_bind_backs_(d, s);
        if (r != LNV_OK) {
            s->format = before;
            s->view_format = lnv_d12_format_(before);
            s->storage_format = lnv_d12_swapchain_storage_(before);
            (void)lnv_d12_swapchain_reformat_(s, sd.Width, sd.Height, s->storage_format);
        }
    }
    if (r != LNV_OK && lnv_d12_swapchain_bind_backs_(d, s) != LNV_OK) {
        s->width = 0u;   /* nothing to draw into until the next resize */
        s->height = 0u;
        return r;
    }
    s->width = width;
    s->height = height;
    if (r != LNV_OK) return r;
    if (s->feedback.enabled) {
        UINT last_pc = 0u;
        HRESULT pc_hr = LNV_D12_COM(s->swapchain, GetLastPresentCount, &last_pc);
        lnv_dxgi_fb_on_resize_(&s->feedback, pc_hr, last_pc);
    }
    *out_format = chosen;
    return LNV_OK;
}

static LnvResult lnv_d12_swapchain_wait(void *self, LnvGpuNative n, int64_t timeout_ns)
{
    LnvD12_ *d = lnv_d12_(self);
    LnvD12Swapchain_ *s = LNV_D12_PTR(LnvD12Swapchain_, n);
    DWORD ms, w;
    if (s->waitable == NULL || s->slot_ready) return LNV_OK;
    if (timeout_ns < 0) {
        ms = INFINITE;
    } else {
        uint64_t ns = (uint64_t)timeout_ns;
        uint64_t m = ns / 1000000ull + (ns % 1000000ull != 0u ? 1ull : 0ull);
        ms = m >= (uint64_t)INFINITE ? INFINITE - 1u : (DWORD)m;
    }
    w = WaitForSingleObjectEx(s->waitable, ms, TRUE);
    if (w == WAIT_OBJECT_0) {
        s->slot_ready = true;
        return LNV_OK;
    }
    if (w == WAIT_TIMEOUT || w == WAIT_IO_COMPLETION) return LNV_ERR_TIMEOUT;
    return lnv_d12_result_(d, HRESULT_FROM_WIN32(GetLastError()), "WaitForSingleObjectEx (frame-latency object)");
}

static LnvResult lnv_d12_swapchain_acquire(void *self, LnvGpuNative n, LnvGpuNative *out_texture, uint32_t *out_w,
                                           uint32_t *out_h)
{
    LnvD12_ *d = lnv_d12_(self);
    LnvD12Swapchain_ *s = LNV_D12_PTR(LnvD12Swapchain_, n);
    UINT idx;
    if (lnv_d12_removed_(d)) {
        return lnv_context_fail(d->ctx, LNV_ERR_DEVICE_LOST, "D3D12: device removed before swapchain acquire");
    }
    if (s->width == 0u || s->height == 0u) return LNV_ERR_BUSY;
    if (s->waitable != NULL && !s->slot_ready) (void)WaitForSingleObjectEx(s->waitable, lnv_gpu_acquire_wait_ms_(), TRUE);
    s->slot_ready = false;
    idx = LNV_D12_COM0(s->swapchain, GetCurrentBackBufferIndex);
    if (idx >= s->buffer_count) idx = 0u;
    if (s->backs[idx].resource == NULL) return LNV_ERR_BUSY;
    s->current_idx = idx;
    *out_texture = LNV_D12_NATIVE(&s->backs[idx]);
    *out_w = s->width;
    *out_h = s->height;
    return LNV_OK;
}

static LnvResult lnv_d12_swapchain_present(void *self, LnvGpuNative n)
{
    LnvD12_ *d = lnv_d12_(self);
    LnvD12Swapchain_ *s = LNV_D12_PTR(LnvD12Swapchain_, n);
    LnvD12Texture_ *back = &s->backs[s->current_idx];
    UINT sync = s->mode == LNV_GPU_PRESENT_FIFO ? 1u : 0u;
    UINT flags = (!s->composition && s->mode == LNV_GPU_PRESENT_IMMEDIATE && d->tearing) ? DXGI_PRESENT_ALLOW_TEARING : 0u;
    HRESULT hr;

    if (back->inline_state != D3D12_RESOURCE_STATE_PRESENT) {
        uint64_t frame = d->current_frame != 0u ? d->current_frame : (d->signaled_frame + 1u);
        LnvResult r = lnv_d12_open_list_(d, frame);
        if (r != LNV_OK) return r;
        lnv_d12_transition_tex_sub_(d, back, 0u, 0u, 0u, D3D12_RESOURCE_STATE_PRESENT);
        lnv_d12_flush_barriers_(d);
        r = lnv_d12_submit_list_(d);
        if (r != LNV_OK) return r;
    }
    hr = LNV_D12_COM(s->swapchain, Present, sync, flags);
    if (hr == DXGI_STATUS_OCCLUDED || SUCCEEDED(hr)) {
        if (s->feedback.enabled) {
            UINT last_pc = 0u;
            HRESULT pc_hr = LNV_D12_COM(s->swapchain, GetLastPresentCount, &last_pc);
            lnv_dxgi_fb_on_present_(&s->feedback, hr, pc_hr, last_pc);
        }
        if (hr == DXGI_STATUS_OCCLUDED) return LNV_OK;
    }
    return lnv_d12_result_(d, hr, "IDXGISwapChain3::Present");
}

static LnvResult lnv_d12_swapchain_set_present_feedback(void *self, LnvGpuNative n, bool enabled,
                                                        uint64_t present_count)
{
    LnvD12Swapchain_ *s = LNV_D12_PTR(LnvD12Swapchain_, n);
    DXGI_FRAME_STATISTICS stats;
    UINT last_pc = 0u;
    HRESULT stats_hr = S_OK, pc_hr = S_OK;
    LNV_UNUSED(self);
    if (enabled) {
        memset(&stats, 0, sizeof(stats));
        stats_hr = LNV_D12_COM(s->swapchain, GetFrameStatistics, &stats);
        pc_hr = LNV_D12_COM(s->swapchain, GetLastPresentCount, &last_pc);
    }
    return lnv_dxgi_fb_set_enabled_(&s->feedback, s->hwnd, enabled, present_count, stats_hr, pc_hr, last_pc);
}

static uint32_t lnv_d12_swapchain_poll_present_feedback(void *self, LnvGpuNative n,
                                                        LnvGpuPresentFeedback *out, uint32_t capacity)
{
    LnvD12Swapchain_ *s = LNV_D12_PTR(LnvD12Swapchain_, n);
    DXGI_FRAME_STATISTICS stats;
    HRESULT hr;
    LNV_UNUSED(self);
    if (!s->feedback.enabled || out == NULL || capacity == 0u) return 0u;
    memset(&stats, 0, sizeof(stats));
    hr = LNV_D12_COM(s->swapchain, GetFrameStatistics, &stats);
    return lnv_dxgi_fb_consume_(&s->feedback, hr, &stats, out, capacity);
}

/* ==== GPU timing (RFC-0005, ADR-0019 §4.4) ================================================== */

static void lnv_d12_timing_destroy(void *self)
{
    LnvD12_ *d = lnv_d12_(self);
    LNV_D12_RELEASE(d->timing_heap);
    lnv_d12_ma_free_resource_(d->timing_rb_alloc, d->timing_rb);
    d->timing_rb_alloc = NULL;
    d->timing_rb = NULL;
    d->timing_count = 0u;
    d->timing_need_begin_ts = false;
    d->timing_active_frame = 0u;
    memset(d->timing_resolved_frame, 0, sizeof(d->timing_resolved_frame));
}

static LnvResult lnv_d12_timing_create(void *self, uint32_t count)
{
    LnvD12_ *d = lnv_d12_(self);
    D3D12_QUERY_HEAP_DESC qd;
    D3D12_RESOURCE_DESC rd;
    size_t total_q = 0, total_bytes = 0;
    HRESULT hr;

    lnv_d12_timing_destroy(self);
    if (count == 0u) return LNV_OK;
    if (lnv_mul_overflow_size((size_t)LNV_GPU_MAX_FRAMES_IN_FLIGHT, (size_t)count, &total_q) ||
        lnv_mul_overflow_size(total_q, sizeof(uint64_t), &total_bytes) || total_q > (size_t)UINT32_MAX) {
        return lnv_context_fail(d->ctx, LNV_ERR_LIMIT_EXCEEDED, "D3D12: timing query heap size overflow");
    }

    memset(&qd, 0, sizeof(qd));
    qd.Type = D3D12_QUERY_HEAP_TYPE_TIMESTAMP;
    qd.Count = (UINT)total_q;
    hr = LNV_D12_COM(d->device, CreateQueryHeap, &qd, LNV_D12_REF(IID_ID3D12QueryHeap), (void **)&d->timing_heap);
    if (FAILED(hr) || d->timing_heap == NULL) {
        return lnv_d12_result_(d, FAILED(hr) ? hr : E_FAIL, "CreateQueryHeap (TIMESTAMP)");
    }

    memset(&rd, 0, sizeof(rd));
    rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    rd.Width = (UINT64)total_bytes;
    rd.Height = 1u;
    rd.DepthOrArraySize = 1u;
    rd.MipLevels = 1u;
    rd.Format = DXGI_FORMAT_UNKNOWN;
    rd.SampleDesc.Count = 1u;
    rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    hr = lnv_d12_ma_create_resource_(d->ma, D3D12_HEAP_TYPE_READBACK, &rd, D3D12_RESOURCE_STATE_COPY_DEST, NULL, false,
                                     &d->timing_rb_alloc, &d->timing_rb);
    if (FAILED(hr)) {
        lnv_d12_timing_destroy(self);
        return lnv_d12_result_(d, hr, "D3D12MA::CreateResource (timing readback)");
    }
    d->timing_count = count;
    return LNV_OK;
}

static LnvResult lnv_d12_timing_begin_frame(void *self, uint64_t frame)
{
    LnvD12_ *d = lnv_d12_(self);
    d->timing_active_frame = frame;
    d->timing_need_begin_ts = true;
    return LNV_OK;
}

static LnvResult lnv_d12_timing_end_frame(void *self, uint64_t frame)
{
    LnvD12_ *d = lnv_d12_(self);
    uint32_t base;
    LnvResult r;
    if (d->timing_heap == NULL || d->timing_rb == NULL || d->timing_count < 2u) return LNV_OK;
    base = (uint32_t)(frame % LNV_GPU_MAX_FRAMES_IN_FLIGHT) * d->timing_count;
    if (d->imported) {
        if (d->host_cmd_list == NULL) return LNV_OK;
        if (d->timing_need_begin_ts && d->timing_active_frame == frame) {
            LNV_D12_COM(d->host_cmd_list, EndQuery, d->timing_heap, D3D12_QUERY_TYPE_TIMESTAMP, base + 0u);
            d->timing_need_begin_ts = false;
        }
        LNV_D12_COM(d->host_cmd_list, EndQuery, d->timing_heap, D3D12_QUERY_TYPE_TIMESTAMP, base + 1u);
        LNV_D12_COM(d->host_cmd_list, ResolveQueryData, d->timing_heap, D3D12_QUERY_TYPE_TIMESTAMP, base,
                    d->timing_count, d->timing_rb, (UINT64)base * sizeof(uint64_t));
        d->timing_resolved_frame[frame % LNV_GPU_MAX_FRAMES_IN_FLIGHT] = frame;
        return LNV_OK;
    }
    r = lnv_d12_open_list_(d, frame);
    if (r != LNV_OK) return r;
    if (d->timing_need_begin_ts && d->timing_active_frame == frame) {
        LNV_D12_COM(d->cmd_list, EndQuery, d->timing_heap, D3D12_QUERY_TYPE_TIMESTAMP, base + 0u);
        d->timing_need_begin_ts = false;
    }
    LNV_D12_COM(d->cmd_list, EndQuery, d->timing_heap, D3D12_QUERY_TYPE_TIMESTAMP, base + 1u);
    LNV_D12_COM(d->cmd_list, ResolveQueryData, d->timing_heap, D3D12_QUERY_TYPE_TIMESTAMP, base, d->timing_count,
                d->timing_rb, (UINT64)base * sizeof(uint64_t));
    r = lnv_d12_submit_list_(d);
    if (r == LNV_OK) d->timing_resolved_frame[frame % LNV_GPU_MAX_FRAMES_IN_FLIGHT] = frame;
    return r;
}

static LnvResult lnv_d12_timing_read(void *self, uint64_t frame, uint64_t *out_ns, uint32_t count, bool *out_valid)
{
    LnvD12_ *d = lnv_d12_(self);
    uint32_t base, slot, i;
    D3D12_RANGE rr, wr = {0, 0};
    void *p = NULL;
    const uint64_t *raw;
    HRESULT hr;

    *out_valid = false;
    if (lnv_d12_removed_(d)) {
        return lnv_context_fail(d->ctx, LNV_ERR_DEVICE_LOST, "D3D12: device removed before timing read");
    }
    if (d->timing_rb == NULL || d->timestamp_freq == 0u || count == 0u || count > d->timing_count ||
        count > LNV_GPU_MAX_TIMESTAMPS) {
        return LNV_OK;
    }
    slot = (uint32_t)(frame % LNV_GPU_MAX_FRAMES_IN_FLIGHT);
    /* Guard against returning stale timestamps from an earlier cycle when ResolveQueryData was skipped (30#11). */
    if (d->timing_resolved_frame[slot] != frame) return LNV_OK;
    base = slot * d->timing_count;
    rr.Begin = (SIZE_T)base * sizeof(uint64_t);
    rr.End = (SIZE_T)(base + count) * sizeof(uint64_t);
    hr = LNV_D12_COM(d->timing_rb, Map, 0u, &rr, &p);
    if (FAILED(hr) || p == NULL) return lnv_d12_result_(d, FAILED(hr) ? hr : E_FAIL, "Map (timing readback)");
    raw = (const uint64_t *)((const unsigned char *)p + rr.Begin);
    for (i = 0u; i < count; ++i) {
        uint64_t delta = raw[i] >= raw[0] ? (raw[i] - raw[0]) : 0u;
        uint64_t sec = delta / d->timestamp_freq;
        uint64_t rem = delta % d->timestamp_freq;
        out_ns[i] = sec * 1000000000ull + (uint64_t)((double)rem * 1e9 / (double)d->timestamp_freq + 0.5);
    }
    LNV_D12_COM(d->timing_rb, Unmap, 0u, &wr);
    if (lnv_d12_removed_(d)) {
        return lnv_context_fail(d->ctx, LNV_ERR_DEVICE_LOST, "D3D12: device removed during timing read");
    }
    *out_valid = true;
    return LNV_OK;
}

/* ==== Device lifecycle & adapter selection ================================================== */

static void lnv_d12_release_device_(LnvD12_ *d)
{
    uint32_t i;
    (void)lnv_d12_wait_idle_(d);
    lnv_d12_reclaim_internal_(d, UINT64_MAX);
    if (d->staging != NULL) {
        size_t bytes = 0;
        (void)lnv_mul_overflow_size(d->staging_cap, sizeof(LnvD12DeferredStaging_), &bytes);
        lnv_free(d->allocator, d->staging, bytes, LNV_ALIGNOF(LnvD12DeferredStaging_));
        d->staging = NULL;
    }
    d->staging_count = d->staging_cap = 0u;
    if (d->deferred_descs != NULL) {
        size_t bytes = 0;
        (void)lnv_mul_overflow_size(d->deferred_desc_cap, sizeof(LnvD12DeferredDesc_), &bytes);
        lnv_free(d->allocator, d->deferred_descs, bytes, LNV_ALIGNOF(LnvD12DeferredDesc_));
        d->deferred_descs = NULL;
    }
    d->deferred_desc_count = d->deferred_desc_cap = 0u;
    if (d->deferred_heaps != NULL) {
        size_t bytes = 0;
        (void)lnv_mul_overflow_size(d->deferred_heap_cap, sizeof(LnvD12DeferredHeap_), &bytes);
        lnv_free(d->allocator, d->deferred_heaps, bytes, LNV_ALIGNOF(LnvD12DeferredHeap_));
        d->deferred_heaps = NULL;
    }
    d->deferred_heap_count = d->deferred_heap_cap = 0u;
    if (d->inits != NULL) {
        size_t bytes = 0;
        (void)lnv_mul_overflow_size(d->init_cap, sizeof(LnvD12InitItem_), &bytes);
        lnv_free(d->allocator, d->inits, bytes, LNV_ALIGNOF(LnvD12InitItem_));
        d->inits = NULL;
    }
    d->init_count = d->init_cap = 0u;
    if (d->touched_imports != NULL) {
        size_t bytes = 0;
        (void)lnv_mul_overflow_size(d->touched_import_cap, sizeof(LnvD12Texture_ *), &bytes);
        lnv_free(d->allocator, d->touched_imports, bytes, LNV_ALIGNOF(LnvD12Texture_ *));
        d->touched_imports = NULL;
    }
    d->touched_import_count = d->touched_import_cap = 0u;
    if (d->undo_log != NULL) {
        size_t bytes = 0;
        (void)lnv_mul_overflow_size(d->undo_cap, sizeof(LnvD12UndoEntry_), &bytes);
        lnv_free(d->allocator, d->undo_log, bytes, LNV_ALIGNOF(LnvD12UndoEntry_));
        d->undo_log = NULL;
    }
    d->undo_count = d->undo_cap = 0u;
    d->recording_execute = false;

    LNV_D12_RELEASE(d->sig_draw);
    LNV_D12_RELEASE(d->sig_draw_indexed);
    LNV_D12_RELEASE(d->sig_dispatch);
    lnv_d12_rs_cache_destroy_(d);
    lnv_d12_timing_destroy(d);
    lnv_d12_desc_pool_destroy_(d, &d->rtv_pool);
    lnv_d12_desc_pool_destroy_(d, &d->dsv_pool);
    lnv_d12_desc_pool_destroy_(d, &d->srv_pool);
    d->null_cbv_slot = d->null_srv_slot = d->null_uav_slot = LNV_D12_DESC_NONE;

    LNV_D12_RELEASE(d->gpu_cbv_heap);
    LNV_D12_RELEASE(d->gpu_sampler_heap);
    if (d->sampler_slots != NULL) {
        lnv_free(d->allocator, d->sampler_slots, LNV_D12_MAX_SAMPLERS * sizeof(LnvD12SamplerSlot_),
                 LNV_ALIGNOF(LnvD12SamplerSlot_));
        d->sampler_slots = NULL;
    }
    if (d->sampler_ht != NULL) {
        lnv_free(d->allocator, d->sampler_ht, LNV_D12_SAMPLER_HT_SIZE * sizeof(uint16_t), LNV_ALIGNOF(uint16_t));
        d->sampler_ht = NULL;
    }
    if (d->sampler_free != NULL) {
        lnv_free(d->allocator, d->sampler_free, LNV_D12_MAX_SAMPLERS * sizeof(uint16_t), LNV_ALIGNOF(uint16_t));
        d->sampler_free = NULL;
    }
    d->sampler_used = d->sampler_count = d->sampler_free_count = 0u;

    lnv_d12_ma_destroy_(d->ma);
    d->ma = NULL;

    if (d->imported) {
        d->cmd_list = NULL;
        d->host_cmd_list = NULL;
    } else {
        LNV_D12_RELEASE(d->cmd_list);
    }
    for (i = 0u; i < LNV_GPU_MAX_FRAMES_IN_FLIGHT; ++i) {
        LNV_D12_RELEASE(d->frame_slots[i].cmd_alloc);
        d->frame_slots[i].frame = 0u;
        d->frame_slots[i].ring_cursor = 0u;
    }
    /* Release fences, queue, and device BEFORE closing fence events (KI-065). */
    LNV_D12_RELEASE(d->idle_fence);
    LNV_D12_RELEASE(d->frame_fence);
    d->idle_fence_value = 0u;
    LNV_D12_RELEASE(d->queue);
    LNV_D12_RELEASE(d->device);
    LNV_D12_RELEASE(d->adapter);
    LNV_D12_RELEASE(d->factory);
    if (d->idle_fence_event != NULL) {
        (void)CloseHandle(d->idle_fence_event);
        d->idle_fence_event = NULL;
    }
    if (d->frame_fence_event != NULL) {
        (void)CloseHandle(d->frame_fence_event);
        d->frame_fence_event = NULL;
    }
}

static void lnv_d12_destroy(void *self)
{
    LnvD12_ *d = lnv_d12_(self);
    HMODULE dll;
    const LnvAllocator *a;
    if (d == NULL) return;
    lnv_d12_release_device_(d);
    dll = d->d3d12_dll;
    a = d->allocator;
    lnv_free(a, d, sizeof(LnvD12_), LNV_ALIGNOF(LnvD12_));
    if (dll != NULL) (void)FreeLibrary(dll);
}

static HRESULT lnv_d12_try_adapter_(LnvD12_ *d, IDXGIAdapter1 *ad, ID3D12Device **out_dev)
{
    ID3D12Device *dev = NULL;
    D3D12_FEATURE_DATA_SHADER_MODEL sm;
    HRESULT hr;
    *out_dev = NULL;
    hr = d->pfn_create_device((IUnknown *)ad, D3D_FEATURE_LEVEL_12_0, LNV_D12_REF(IID_ID3D12Device), (void **)&dev);
    if (FAILED(hr) || dev == NULL) {
        hr = d->pfn_create_device((IUnknown *)ad, D3D_FEATURE_LEVEL_11_0, LNV_D12_REF(IID_ID3D12Device), (void **)&dev);
    }
    if (FAILED(hr) || dev == NULL) return FAILED(hr) ? hr : E_FAIL;

    /* ADR-0019 §2.2 (Revision 2): SM 6.0 is mandatory because shaderc emits SM 6.0 DXIL. */
    memset(&sm, 0, sizeof(sm));
    sm.HighestShaderModel = D3D_SHADER_MODEL_6_0;
    hr = LNV_D12_COM(dev, CheckFeatureSupport, D3D12_FEATURE_SHADER_MODEL, &sm, (UINT)sizeof(sm));
    if (FAILED(hr) || sm.HighestShaderModel < D3D_SHADER_MODEL_6_0) {
        LNV_D12_RELEASE(dev);
        return DXGI_ERROR_UNSUPPORTED;
    }
    *out_dev = dev;
    return S_OK;
}

static LnvResult lnv_d12_pick_device_(LnvD12_ *d)
{
    bool software = (d->create_flags & LNV_GPU_DEVICE_SOFTWARE) != 0u;
    bool req_hw = (d->create_flags & LNV_GPU_DEVICE_REQUIRE_HARDWARE) != 0u;
    bool low_power = (d->create_flags & LNV_GPU_DEVICE_PREFER_LOW_POWER) != 0u;
    IDXGIFactory6 *f6 = NULL;
    HRESULT hr = DXGI_ERROR_NOT_FOUND;

    if (!software) {
        if (SUCCEEDED(LNV_D12_COM(d->factory, QueryInterface, LNV_D12_REF(IID_IDXGIFactory6), (void **)&f6))) {
            DXGI_GPU_PREFERENCE pref =
                low_power ? DXGI_GPU_PREFERENCE_MINIMUM_POWER : DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE;
            UINT i;
            for (i = 0u;; ++i) {
                IDXGIAdapter1 *ad = NULL;
                DXGI_ADAPTER_DESC1 ad_desc;
                hr = LNV_D12_COM(f6, EnumAdapterByGpuPreference, i, pref, LNV_D12_REF(IID_IDXGIAdapter1), (void **)&ad);
                if (hr == DXGI_ERROR_NOT_FOUND || ad == NULL) break;
                memset(&ad_desc, 0, sizeof(ad_desc));
                (void)LNV_D12_COM(ad, GetDesc1, &ad_desc);
                if (lnv_d12_adapter_is_software_(&ad_desc)) {
                    LNV_D12_RELEASE(ad);
                    continue;
                }
                if (SUCCEEDED(lnv_d12_try_adapter_(d, ad, &d->device))) {
                    d->adapter = ad;
                    LNV_D12_RELEASE(f6);
                    return LNV_OK;
                }
                LNV_D12_RELEASE(ad);
            }
            LNV_D12_RELEASE(f6);
        } else {
            UINT i;
            for (i = 0u;; ++i) {
                IDXGIAdapter1 *ad = NULL;
                DXGI_ADAPTER_DESC1 ad_desc;
                hr = LNV_D12_COM(d->factory, EnumAdapters1, i, &ad);
                if (hr == DXGI_ERROR_NOT_FOUND || ad == NULL) break;
                memset(&ad_desc, 0, sizeof(ad_desc));
                (void)LNV_D12_COM(ad, GetDesc1, &ad_desc);
                if (lnv_d12_adapter_is_software_(&ad_desc)) {
                    LNV_D12_RELEASE(ad);
                    continue;
                }
                if (SUCCEEDED(lnv_d12_try_adapter_(d, ad, &d->device))) {
                    d->adapter = ad;
                    return LNV_OK;
                }
                LNV_D12_RELEASE(ad);
            }
        }
        if (req_hw) {
            return lnv_gpu_init_fail_(d->ctx, LNV_ERR_UNSUPPORTED,
                                      "D3D12: no hardware adapter with Shader Model 6.0 is available");
        }
        LNV_LOG_WARNF(d->ctx, "gpu", "D3D12: no SM 6.0 hardware adapter available; falling back to WARP");
    }

    {
        IDXGIAdapter1 *warp = NULL;
        hr = LNV_D12_COM(d->factory, EnumWarpAdapter, LNV_D12_REF(IID_IDXGIAdapter1), (void **)&warp);
        if (FAILED(hr) || warp == NULL) {
            return lnv_d12_result_(d, FAILED(hr) ? hr : DXGI_ERROR_NOT_FOUND, "EnumWarpAdapter");
        }
        hr = lnv_d12_try_adapter_(d, warp, &d->device);
        if (FAILED(hr)) {
            LNV_D12_RELEASE(warp);
            return lnv_gpu_init_fail_(d->ctx, LNV_ERR_UNSUPPORTED,
                                      "D3D12: WARP device creation or Shader Model 6.0 check failed (HRESULT 0x%08lX)",
                                      (unsigned long)hr);
        }
        d->adapter = warp;
    }
    return LNV_OK;
}

static LnvResult lnv_d12_create_cmd_sig_(LnvD12_ *d, D3D12_INDIRECT_ARGUMENT_TYPE type, UINT stride,
                                         ID3D12CommandSignature **out)
{
    D3D12_INDIRECT_ARGUMENT_DESC arg;
    D3D12_COMMAND_SIGNATURE_DESC csd;
    HRESULT hr;
    memset(&arg, 0, sizeof(arg));
    arg.Type = type;
    memset(&csd, 0, sizeof(csd));
    csd.ByteStride = stride;
    csd.NumArgumentDescs = 1u;
    csd.pArgumentDescs = &arg;
    csd.NodeMask = d->node_mask;
    hr = LNV_D12_COM(d->device, CreateCommandSignature, &csd, NULL, LNV_D12_REF(IID_ID3D12CommandSignature),
                     (void **)out);
    if (FAILED(hr) || *out == NULL) {
        return lnv_d12_result_(d, FAILED(hr) ? hr : E_FAIL, "CreateCommandSignature");
    }
    return LNV_OK;
}

static LnvResult lnv_d12_open_device_(LnvD12_ *d, const LnvGpuD3D12Import *imp)
{
    UINT dxgi_flags = 0u;
    D3D12_COMMAND_QUEUE_DESC qd;
    uint32_t i;
    HRESULT hr;
    LnvResult r;

    if (imp != NULL) {
        D3D12_FEATURE_DATA_SHADER_MODEL sm;
        LUID luid;

        if (imp->node_mask == 0u || imp->node_mask == 1u) {
            d->node_mask = 1u;
        } else {
            uint32_t m = imp->node_mask;
            if ((m & (m - 1u)) != 0u) {
                return lnv_context_fail(d->ctx, LNV_ERR_INVALID_ARGUMENT,
                                        "D3D12: import node_mask 0x%x must be 0 or a single-bit mask", (unsigned)m);
            }
            /* 1.0 supports single-GPU node 0 only (ADR-0019 erratum, 30#13). */
            return lnv_context_fail(d->ctx, LNV_ERR_UNSUPPORTED,
                                    "D3D12: import node_mask 0x%x is unsupported in 1.0 (node 0 only)", (unsigned)m);
        }

        memset(&sm, 0, sizeof(sm));
        sm.HighestShaderModel = D3D_SHADER_MODEL_6_0;
        hr = LNV_D12_COM(imp->device, CheckFeatureSupport, D3D12_FEATURE_SHADER_MODEL, &sm, (UINT)sizeof(sm));
        if (FAILED(hr) || sm.HighestShaderModel < D3D_SHADER_MODEL_6_0) {
            return lnv_context_fail(d->ctx, LNV_ERR_UNSUPPORTED,
                                    "D3D12: imported device does not support Shader Model 6.0");
        }

        hr = CreateDXGIFactory2(0u, LNV_D12_REF(IID_IDXGIFactory4), (void **)&d->factory);
        if (FAILED(hr) || d->factory == NULL) {
            return lnv_d12_result_(d, FAILED(hr) ? hr : E_FAIL, "CreateDXGIFactory2");
        }
        luid = lnv_d12_adapter_luid_(imp->device);
        hr = LNV_D12_COM(d->factory, EnumAdapterByLuid, luid, LNV_D12_REF(IID_IDXGIAdapter1), (void **)&d->adapter);
        if (FAILED(hr) || d->adapter == NULL) {
            return lnv_context_fail(d->ctx, LNV_ERR_UNSUPPORTED,
                                    "D3D12: EnumAdapterByLuid failed for imported device (HRESULT 0x%08lX)",
                                    (unsigned long)hr);
        }
        d->device = imp->device;
        (void)LNV_D12_COM0(d->device, AddRef);
        d->imported = true;
        d->import_ts_freq = imp->timestamp_frequency;
    } else {
        d->imported = false;
        d->node_mask = 1u;
        d->import_ts_freq = 0u;
        if ((d->create_flags & LNV_GPU_DEVICE_DEBUG) != 0u) {
            if (d->pfn_get_debug != NULL) {
                ID3D12Debug *dbg = NULL;
                if (SUCCEEDED(d->pfn_get_debug(LNV_D12_REF(IID_ID3D12Debug), (void **)&dbg)) && dbg != NULL) {
                    LNV_D12_COM0(dbg, EnableDebugLayer);
                    LNV_D12_RELEASE(dbg);
                    dxgi_flags |= DXGI_CREATE_FACTORY_DEBUG;
                } else {
                    LNV_LOG_WARNF(d->ctx, "gpu", "D3D12: debug layer requested but Graphics Tools is not installed");
                }
            }
        }

        hr = CreateDXGIFactory2(dxgi_flags, LNV_D12_REF(IID_IDXGIFactory4), (void **)&d->factory);
        if (FAILED(hr) && dxgi_flags != 0u) {
            hr = CreateDXGIFactory2(0u, LNV_D12_REF(IID_IDXGIFactory4), (void **)&d->factory);
        }
        if (FAILED(hr) || d->factory == NULL) {
            return lnv_d12_result_(d, FAILED(hr) ? hr : E_FAIL, "CreateDXGIFactory2");
        }

        r = lnv_d12_pick_device_(d);
        if (r != LNV_OK) return r;

        memset(&qd, 0, sizeof(qd));
        qd.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
        qd.Priority = D3D12_COMMAND_QUEUE_PRIORITY_NORMAL;
        qd.Flags = D3D12_COMMAND_QUEUE_FLAG_NONE;
        hr = LNV_D12_COM(d->device, CreateCommandQueue, &qd, LNV_D12_REF(IID_ID3D12CommandQueue), (void **)&d->queue);
        if (FAILED(hr) || d->queue == NULL) {
            return lnv_d12_result_(d, FAILED(hr) ? hr : E_FAIL, "CreateCommandQueue");
        }
    }

    hr = lnv_d12_ma_create_(d->device, (IDXGIAdapter *)d->adapter, d->allocator, &d->ma);
    if (FAILED(hr)) return lnv_d12_result_(d, hr, "D3D12MA::CreateAllocator");

    if (!d->imported) {
        for (i = 0u; i < d->frames_in_flight; ++i) {
            hr = LNV_D12_COM(d->device, CreateCommandAllocator, D3D12_COMMAND_LIST_TYPE_DIRECT,
                             LNV_D12_REF(IID_ID3D12CommandAllocator), (void **)&d->frame_slots[i].cmd_alloc);
            if (FAILED(hr) || d->frame_slots[i].cmd_alloc == NULL) {
                return lnv_d12_result_(d, FAILED(hr) ? hr : E_FAIL, "CreateCommandAllocator");
            }
            d->frame_slots[i].frame = 0u;
            d->frame_slots[i].ring_cursor = 0u;
        }

        hr = LNV_D12_COM(d->device, CreateCommandList, 0u, D3D12_COMMAND_LIST_TYPE_DIRECT, d->frame_slots[0].cmd_alloc,
                         NULL, LNV_D12_REF(IID_ID3D12GraphicsCommandList), (void **)&d->cmd_list);
        if (FAILED(hr) || d->cmd_list == NULL) {
            return lnv_d12_result_(d, FAILED(hr) ? hr : E_FAIL, "CreateCommandList");
        }
        (void)LNV_D12_COM0(d->cmd_list, Close);

        hr = LNV_D12_COM(d->device, CreateFence, d->completed, D3D12_FENCE_FLAG_NONE, LNV_D12_REF(IID_ID3D12Fence),
                         (void **)&d->frame_fence);
        if (FAILED(hr) || d->frame_fence == NULL) {
            return lnv_d12_result_(d, FAILED(hr) ? hr : E_FAIL, "CreateFence");
        }
        d->frame_fence_event = CreateEventW(NULL, TRUE, FALSE, NULL);
        if (d->frame_fence_event == NULL) {
            return lnv_d12_result_(d, HRESULT_FROM_WIN32(GetLastError()), "CreateEventW");
        }
        d->idle_fence_value = 0u;
        hr = LNV_D12_COM(d->device, CreateFence, 0u, D3D12_FENCE_FLAG_NONE, LNV_D12_REF(IID_ID3D12Fence),
                         (void **)&d->idle_fence);
        if (FAILED(hr) || d->idle_fence == NULL) {
            return lnv_d12_result_(d, FAILED(hr) ? hr : E_FAIL, "CreateFence (idle)");
        }
        d->idle_fence_event = CreateEventW(NULL, TRUE, FALSE, NULL);
        if (d->idle_fence_event == NULL) {
            return lnv_d12_result_(d, HRESULT_FROM_WIN32(GetLastError()), "CreateEventW (idle)");
        }
    } else {
        for (i = 0u; i < LNV_GPU_MAX_FRAMES_IN_FLIGHT; ++i) {
            d->frame_slots[i].cmd_alloc = NULL;
            d->frame_slots[i].frame = 0u;
            d->frame_slots[i].ring_cursor = 0u;
        }
    }

    r = lnv_d12_create_cmd_sig_(d, D3D12_INDIRECT_ARGUMENT_TYPE_DRAW, (UINT)sizeof(D3D12_DRAW_ARGUMENTS), &d->sig_draw);
    if (r == LNV_OK) {
        r = lnv_d12_create_cmd_sig_(d, D3D12_INDIRECT_ARGUMENT_TYPE_DRAW_INDEXED,
                                    (UINT)sizeof(D3D12_DRAW_INDEXED_ARGUMENTS), &d->sig_draw_indexed);
    }
    if (r == LNV_OK) {
        r = lnv_d12_create_cmd_sig_(d, D3D12_INDIRECT_ARGUMENT_TYPE_DISPATCH, (UINT)sizeof(D3D12_DISPATCH_ARGUMENTS),
                                    &d->sig_dispatch);
    }
    if (r != LNV_OK) return r;

    lnv_d12_desc_pool_init_(&d->rtv_pool, d->device, D3D12_DESCRIPTOR_HEAP_TYPE_RTV, 256u);
    lnv_d12_desc_pool_init_(&d->dsv_pool, d->device, D3D12_DESCRIPTOR_HEAP_TYPE_DSV, 64u);
    lnv_d12_desc_pool_init_(&d->srv_pool, d->device, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 2048u);
    d->null_cbv_slot = d->null_srv_slot = d->null_uav_slot = LNV_D12_DESC_NONE;

    /* Pre-create Null CBV / SRV / UAV descriptors for Tier-1 compliance (ADR-0019 §4.2). */
    r = lnv_d12_desc_pool_alloc_(d, &d->srv_pool, &d->null_cbv_slot, &d->null_cbv);
    if (r == LNV_OK) r = lnv_d12_desc_pool_alloc_(d, &d->srv_pool, &d->null_srv_slot, &d->null_srv);
    if (r == LNV_OK) r = lnv_d12_desc_pool_alloc_(d, &d->srv_pool, &d->null_uav_slot, &d->null_uav);
    if (r != LNV_OK) return r;
    {
        D3D12_CONSTANT_BUFFER_VIEW_DESC ncbv;
        D3D12_SHADER_RESOURCE_VIEW_DESC nsrv;
        D3D12_UNORDERED_ACCESS_VIEW_DESC nuav;
        memset(&ncbv, 0, sizeof(ncbv));
        LNV_D12_COM(d->device, CreateConstantBufferView, &ncbv, d->null_cbv);
        memset(&nsrv, 0, sizeof(nsrv));
        nsrv.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        nsrv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        nsrv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        nsrv.Texture2D.MipLevels = 1u;
        LNV_D12_COM(d->device, CreateShaderResourceView, NULL, &nsrv, d->null_srv);
        memset(&nuav, 0, sizeof(nuav));
        nuav.Format = DXGI_FORMAT_R32_TYPELESS;
        nuav.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
        nuav.Buffer.Flags = D3D12_BUFFER_UAV_FLAG_RAW;
        LNV_D12_COM(d->device, CreateUnorderedAccessView, NULL, NULL, &nuav, d->null_uav);
    }

    /* Shader-visible CBV/SRV/UAV frame ring heap (16,384 slots per frame in flight). */
    {
        D3D12_DESCRIPTOR_HEAP_DESC hd;
        d->cbv_stride = LNV_D12_COM(d->device, GetDescriptorHandleIncrementSize, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
        d->ring_slice_cap = LNV_D12_RING_INITIAL_SLICE;
        memset(&hd, 0, sizeof(hd));
        hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
        hd.NumDescriptors = d->ring_slice_cap * d->frames_in_flight;
        hd.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
        hd.NodeMask = d->node_mask;
        hr = LNV_D12_COM(d->device, CreateDescriptorHeap, &hd, LNV_D12_REF(IID_ID3D12DescriptorHeap),
                         (void **)&d->gpu_cbv_heap);
        if (FAILED(hr) || d->gpu_cbv_heap == NULL) {
            return lnv_d12_result_(d, FAILED(hr) ? hr : E_FAIL, "CreateDescriptorHeap (CBV/SRV/UAV ring)");
        }
        d->gpu_cbv_cpu_start = lnv_d12_heap_cpu_start_(d->gpu_cbv_heap);
        d->gpu_cbv_gpu_start = lnv_d12_heap_gpu_start_(d->gpu_cbv_heap);
    }

    /* Global deduplicated shader-visible Sampler heap (2,048 hardware limit, ADR-0019 §4.2). */
    {
        D3D12_DESCRIPTOR_HEAP_DESC hd;
        d->sampler_stride = LNV_D12_COM(d->device, GetDescriptorHandleIncrementSize, D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER);
        memset(&hd, 0, sizeof(hd));
        hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER;
        hd.NumDescriptors = LNV_D12_MAX_SAMPLERS;
        hd.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
        hd.NodeMask = d->node_mask;
        hr = LNV_D12_COM(d->device, CreateDescriptorHeap, &hd, LNV_D12_REF(IID_ID3D12DescriptorHeap),
                         (void **)&d->gpu_sampler_heap);
        if (FAILED(hr) || d->gpu_sampler_heap == NULL) {
            return lnv_d12_result_(d, FAILED(hr) ? hr : E_FAIL, "CreateDescriptorHeap (Sampler)");
        }
        d->gpu_sampler_cpu_start = lnv_d12_heap_cpu_start_(d->gpu_sampler_heap);
        d->gpu_sampler_gpu_start = lnv_d12_heap_gpu_start_(d->gpu_sampler_heap);
        d->sampler_slots = (LnvD12SamplerSlot_ *)lnv_alloc(d->allocator, LNV_D12_MAX_SAMPLERS * sizeof(LnvD12SamplerSlot_),
                                                           LNV_ALIGNOF(LnvD12SamplerSlot_));
        d->sampler_ht = (uint16_t *)lnv_alloc(d->allocator, LNV_D12_SAMPLER_HT_SIZE * sizeof(uint16_t), LNV_ALIGNOF(uint16_t));
        d->sampler_free = (uint16_t *)lnv_alloc(d->allocator, LNV_D12_MAX_SAMPLERS * sizeof(uint16_t), LNV_ALIGNOF(uint16_t));
        if (d->sampler_slots == NULL || d->sampler_ht == NULL || d->sampler_free == NULL) {
            return lnv_gpu_init_fail_(d->ctx, LNV_ERR_OUT_OF_MEMORY, "D3D12: out of memory");
        }
        memset(d->sampler_slots, 0, LNV_D12_MAX_SAMPLERS * sizeof(LnvD12SamplerSlot_));
        memset(d->sampler_ht, 0xFF, LNV_D12_SAMPLER_HT_SIZE * sizeof(uint16_t));
        d->sampler_used = d->sampler_count = d->sampler_free_count = d->sampler_tombstones = 0u;
    }

    r = lnv_d12_query_caps_(d);
    if (r == LNV_OK && !d->imported && (d->create_flags & LNV_GPU_DEVICE_REQUIRE_HARDWARE) != 0u && d->caps.software) {
        return lnv_gpu_init_fail_(d->ctx, LNV_ERR_UNSUPPORTED, "D3D12: only a software adapter is available");
    }
    return r;
}

/* ==== Device loss recovery (RFC-0001, ADR-0019 §4.4 & §6.2) ================================= */

static void lnv_d12_device_release(void *self)
{
    lnv_d12_release_device_(lnv_d12_(self));
}

static LnvResult lnv_d12_device_recreate(void *self, const void *import, uint64_t completed)
{
    LnvD12_ *d = lnv_d12_(self);
    const LnvGpuD3D12Import *imp = (const LnvGpuD3D12Import *)import;
    uint64_t prev_completed = d->completed;
    uint64_t prev_signaled = d->signaled_frame;
    LnvResult r;
    if ((imp != NULL) != d->imported) {
        return lnv_context_fail(d->ctx, LNV_ERR_INVALID_ARGUMENT, "D3D12: %s",
                                d->imported ? "an imported device needs the host's new device"
                                            : "a created device cannot adopt a host device");
    }
    d->completed = completed;
    d->signaled_frame = completed;
    r = lnv_d12_open_device_(d, imp);
    if (r != LNV_OK) {
        lnv_d12_release_device_(d);
        d->completed = prev_completed;
        d->signaled_frame = prev_signaled;
        return r;
    }
    return LNV_OK;
}

static const LnvGpuBackendInterface lnv_d12_iface_ = {
    sizeof(LnvGpuBackendInterface),
    LNV_GPU_BACKEND_D3D12,
    "d3d12",
    lnv_d12_destroy,
    lnv_d12_caps,
    lnv_d12_buffer_create,
    lnv_d12_upload_buffer_create,
    lnv_d12_buffer_destroy,
    NULL, /* upload_flush: D3D12 UPLOAD heap is write-combined & coherent across ExecuteCommandLists */
    lnv_d12_buffer_read,
    lnv_d12_texture_create,
    lnv_d12_texture_destroy,
    lnv_d12_sampler_create,
    lnv_d12_sampler_destroy,
    lnv_d12_shader_create,
    lnv_d12_shader_destroy,
    lnv_d12_pipeline_create,
    lnv_d12_pipeline_destroy,
    lnv_d12_set_debug_name,
    lnv_d12_execute,
    lnv_d12_end_frame,
    lnv_d12_completed_frame,
    lnv_d12_wait_frame,
    lnv_d12_swapchain_create,
    lnv_d12_swapchain_destroy,
    lnv_d12_swapchain_resize,
    lnv_d12_swapchain_acquire,
    lnv_d12_swapchain_present,
    lnv_d12_device_release,
    lnv_d12_device_recreate,
    lnv_d12_swapchain_wait,
    lnv_d12_timing_create,
    lnv_d12_timing_destroy,
    lnv_d12_timing_begin_frame,
    lnv_d12_timing_end_frame,
    lnv_d12_timing_read,
    lnv_d12_format_features,
    lnv_d12_compute_pipeline_create,
    lnv_d12_compute_pipeline_destroy,
    lnv_d12_swapchain_set_present_feedback,
    lnv_d12_swapchain_poll_present_feedback,
    lnv_d12_surface_color_spaces,
    lnv_d12_swapchain_set_color_space,
    NULL, NULL, NULL,   /* pipeline cache */
};

static const LnvGpuBackendInterface lnv_d12_iface_imported_ = {
    sizeof(LnvGpuBackendInterface),
    LNV_GPU_BACKEND_D3D12,
    "d3d12",
    lnv_d12_destroy,
    lnv_d12_caps,
    lnv_d12_buffer_create,
    lnv_d12_upload_buffer_create,
    lnv_d12_buffer_destroy,
    NULL,
    lnv_d12_buffer_read,
    lnv_d12_texture_create,
    lnv_d12_texture_destroy,
    lnv_d12_sampler_create,
    lnv_d12_sampler_destroy,
    lnv_d12_shader_create,
    lnv_d12_shader_destroy,
    lnv_d12_pipeline_create,
    lnv_d12_pipeline_destroy,
    lnv_d12_set_debug_name,
    lnv_d12_execute,
    lnv_d12_end_frame,
    NULL, /* completed_frame: host reports completion via lnv_gpu_frame_completed */
    NULL, /* wait_frame: host owns the queue and fences */
    NULL, /* swapchain_create: host owns swapchains in Embedded mode */
    NULL,
    NULL,
    NULL,
    NULL,
    lnv_d12_device_release,
    lnv_d12_device_recreate,
    NULL, /* swapchain_wait */
    lnv_d12_timing_create,
    lnv_d12_timing_destroy,
    lnv_d12_timing_begin_frame,
    lnv_d12_timing_end_frame,
    lnv_d12_timing_read,
    lnv_d12_format_features,
    lnv_d12_compute_pipeline_create,
    lnv_d12_compute_pipeline_destroy,
    NULL,   /* swapchain_set_present_feedback: host owns swapchains */
    NULL,   /* swapchain_poll_present_feedback */
    NULL,   /* surface_color_spaces */
    NULL,   /* swapchain_set_color_space */
    NULL, NULL, NULL,   /* pipeline cache */
};

LnvResult lnv_gpu_d3d12_backend_create_(LnvContext *ctx, const LnvGpuDeviceDesc *desc,
                                        const struct LnvGpuD3D12Import *import,
                                        const LnvGpuBackendInterface **out_iface, void **out_self)
{
    const LnvAllocator *a = lnv_context_allocator(ctx);
    LnvD12_ *d;
    LnvResult r;
    d = (LnvD12_ *)lnv_alloc(a, sizeof(LnvD12_), LNV_ALIGNOF(LnvD12_));
    if (d == NULL) return lnv_gpu_init_fail_(ctx, LNV_ERR_OUT_OF_MEMORY, "D3D12: out of memory");
    memset(d, 0, sizeof(*d));
    d->ctx = ctx;
    d->allocator = a;
    d->create_flags = (import != NULL || desc == NULL) ? 0u : desc->flags;
    d->frames_in_flight = (desc != NULL && desc->frames_in_flight != 0u) ? desc->frames_in_flight : 2u;
    if (d->frames_in_flight > LNV_GPU_MAX_FRAMES_IN_FLIGHT) d->frames_in_flight = LNV_GPU_MAX_FRAMES_IN_FLIGHT;

    /* ADR-0019 §2.1: load d3d12.dll dynamically from System32 (anti-hijack, zero Agility SDK). */
    d->d3d12_dll = LoadLibraryExW(L"d3d12.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (d->d3d12_dll == NULL) {
        lnv_free(a, d, sizeof(LnvD12_), LNV_ALIGNOF(LnvD12_));
        return lnv_gpu_init_fail_(ctx, LNV_ERR_UNSUPPORTED, "D3D12: d3d12.dll is not available on this system");
    }
    d->pfn_create_device = (LnvD12PfnCreateDevice_)(void *)GetProcAddress(d->d3d12_dll, "D3D12CreateDevice");
    d->pfn_serialize_rs = (LnvD12PfnSerializeRootSig_)(void *)GetProcAddress(d->d3d12_dll, "D3D12SerializeRootSignature");
    d->pfn_get_debug = (LnvD12PfnGetDebugInterface_)(void *)GetProcAddress(d->d3d12_dll, "D3D12GetDebugInterface");
    if (d->pfn_create_device == NULL || d->pfn_serialize_rs == NULL) {
        lnv_d12_destroy(d);
        return lnv_gpu_init_fail_(ctx, LNV_ERR_UNSUPPORTED, "D3D12: required entry points missing from d3d12.dll");
    }

    r = lnv_d12_open_device_(d, import);
    if (r != LNV_OK) {
        lnv_d12_destroy(d);
        return r;
    }
    *out_iface = import != NULL ? &lnv_d12_iface_imported_ : &lnv_d12_iface_;
    *out_self = d;
    return LNV_OK;
}

/* ==== Public gpu_d3d12.h APIs (ADR-0019 §6) ================================================= */

LnvResult lnv_gpu_device_import_d3d12(LnvContext *ctx, const LnvGpuD3D12Import *import, const LnvGpuDeviceDesc *desc,
                                      LnvGpuDevice **out_device)
{
    LnvGpuDeviceDesc dd = lnv_gpu_device_desc_default();
    const LnvGpuBackendInterface *iface = NULL;
    void *self = NULL;
    LnvResult r;
    LNV_VERIFY_ARG(out_device != NULL);
    *out_device = NULL;
    LNV_VERIFY_ARG(ctx != NULL && import != NULL);
    if (import->size < LNV_GPU_D3D12_IMPORT_SIZE_1_0 || import->device == NULL) {
        return lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT,
                                "lnv_gpu_device_import_d3d12: need valid size (>= LNV_GPU_D3D12_IMPORT_SIZE_1_0) and device");
    }
    if (import->flags != 0u) {
        return lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT, "lnv_gpu_device_import_d3d12: unknown flags 0x%x",
                                (unsigned)import->flags);
    }
    if (desc != NULL) {
        if (LNV_DESC_HAS(desc, LnvGpuDeviceDesc, frames_in_flight)) dd.frames_in_flight = desc->frames_in_flight;
        if (LNV_DESC_HAS(desc, LnvGpuDeviceDesc, upload_ring_size)) dd.upload_ring_size = desc->upload_ring_size;
    }
    if (lnv_context_check_thread(ctx) != LNV_OK) {
        return lnv_context_fail(ctx, LNV_ERR_WRONG_THREAD,
                                "lnv_gpu_device_import_d3d12: not the context's owner thread");
    }
    r = lnv_gpu_d3d12_backend_create_(ctx, &dd, import, &iface, &self);
    if (r != LNV_OK) return r;
    r = lnv_gpu_device_create_custom(ctx, &dd, iface, self, out_device);
    if (r != LNV_OK) {
        iface->destroy(self);
    } else {
        (*out_device)->origin = LNV_GPU_ORIGIN_IMPORTED;
    }
    return r;
}

LnvResult lnv_gpu_device_restore_d3d12(LnvGpuDevice *device, const LnvGpuD3D12Import *import)
{
    static const char fn[] = "lnv_gpu_device_restore_d3d12";
    LnvD12_ *d;
    LNV_VERIFY_ARG(device != NULL && import != NULL);
    d = (LnvD12_ *)lnv_gpu_backend_self_(device, LNV_GPU_BACKEND_D3D12);
    if (lnv_context_check_thread(device->ctx) != LNV_OK) {
        return lnv_gpu_fail_(device, LNV_ERR_WRONG_THREAD, "%s: called from a thread that does not own the device", fn);
    }
    if (d == NULL || device->origin != LNV_GPU_ORIGIN_IMPORTED) {
        return lnv_gpu_fail_(device, LNV_ERR_UNSUPPORTED,
                             "%s: not an imported D3D12 device (use lnv_gpu_device_recover)", fn);
    }
    if (import->size < LNV_GPU_D3D12_IMPORT_SIZE_1_0 || import->device == NULL) {
        return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT,
                             "%s: need valid size (>= LNV_GPU_D3D12_IMPORT_SIZE_1_0) and device", fn);
    }
    if (import->flags != 0u) {
        return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT, "%s: unknown flags 0x%x", fn, (unsigned)import->flags);
    }
    if (!device->released) {
        return lnv_gpu_fail_(device, LNV_ERR_PRECONDITION, "%s: report the loss with lnv_gpu_device_lost first", fn);
    }
    return lnv_gpu_device_rebuild_(device, import, fn);
}

LnvResult lnv_gpu_d3d12_set_command_list(LnvGpuDevice *device, struct ID3D12GraphicsCommandList *cmd_list)
{
    static const char fn[] = "lnv_gpu_d3d12_set_command_list";
    LnvD12_ *d;
    LnvResult r;
    LNV_VERIFY_ARG(device != NULL && cmd_list != NULL);
    r = lnv_gpu_enter_(device, fn);
    if (r != LNV_OK) return r;
    d = (LnvD12_ *)lnv_gpu_backend_self_(device, LNV_GPU_BACKEND_D3D12);
    if (d == NULL || !d->imported) {
        return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT, "%s: device is not an imported D3D12 device", fn);
    }
    if (!device->in_frame) {
        return lnv_gpu_fail_(device, LNV_ERR_PRECONDITION, "%s: call inside an open frame (after lnv_gpu_begin_frame)",
                             fn);
    }
    d->host_cmd_list = cmd_list;
    return LNV_OK;
}

static bool lnv_d12_resource_same_device_(const LnvD12_ *d, ID3D12Resource *res)
{
    ID3D12Device *rdev = NULL;
    HRESULT hr = LNV_D12_COM(res, GetDevice, LNV_D12_REF(IID_ID3D12Device), (void **)&rdev);
    bool same = SUCCEEDED(hr) && rdev == d->device;
    LNV_D12_RELEASE(rdev);
    return same;
}

LnvResult lnv_gpu_texture_import_d3d12(LnvGpuDevice *device, const LnvGpuD3D12TextureImport *import,
                                       LnvGpuTexture *out_texture)
{
    static const char fn[] = "lnv_gpu_texture_import_d3d12";
    LnvD12_ *d;
    D3D12_RESOURCE_DESC rd;
    DXGI_FORMAT view_fmt;
    bool is_depth, fmt_ok;
    uint32_t mips, i;
    LnvD12Texture_ *t;
    LnvGpuTextureDesc tdesc;
    LnvResult r;

    LNV_VERIFY_ARG(out_texture != NULL);
    memset(out_texture, 0, sizeof(*out_texture));
    LNV_VERIFY_ARG(device != NULL && import != NULL);
    r = lnv_gpu_enter_(device, fn);
    if (r != LNV_OK) return r;
    d = (LnvD12_ *)lnv_gpu_backend_self_(device, LNV_GPU_BACKEND_D3D12);
    if (d == NULL) return lnv_gpu_fail_(device, LNV_ERR_UNSUPPORTED, "%s: device is not a D3D12 device", fn);

    if (import->size < LNV_GPU_D3D12_TEXTURE_IMPORT_SIZE_1_0 || import->resource == NULL || import->width == 0u ||
        import->height == 0u || import->usage == 0u) {
        return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT,
                             "%s: need valid size, resource, non-zero dimensions, and usage", fn);
    }
    if ((import->usage & ~(LNV_GPU_TEXTURE_SAMPLED | LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_COPY_SRC |
                           LNV_GPU_TEXTURE_COPY_DST | LNV_GPU_TEXTURE_DEPTH_STENCIL | LNV_GPU_TEXTURE_STORAGE)) != 0u) {
        return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT, "%s: unknown texture usage flags 0x%x", fn,
                             (unsigned)import->usage);
    }
    if (!lnv_d12_resource_same_device_(d, import->resource)) {
        return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT, "%s: resource does not belong to this ID3D12Device", fn);
    }

    view_fmt = lnv_d12_format_(import->format);
    if (view_fmt == DXGI_FORMAT_UNKNOWN) {
        return lnv_gpu_fail_(device, LNV_ERR_UNSUPPORTED, "%s: unsupported format %u", fn, (unsigned)import->format);
    }
    is_depth = lnv_gpu_format_is_depth_(import->format);
    mips = import->mip_levels != 0u ? import->mip_levels : 1u;

    rd = lnv_d12_res_desc_(import->resource);
    if (rd.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || rd.DepthOrArraySize != 1u || rd.SampleDesc.Count != 1u) {
        return lnv_gpu_fail_(device, LNV_ERR_UNSUPPORTED,
                             "%s: resource must be a single-slice, single-sample 2D texture", fn);
    }
    if (rd.Width != (UINT64)import->width || rd.Height != import->height || rd.MipLevels != mips) {
        return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT,
                             "%s: resource dimensions (%llux%u, %u mips) do not match import descriptor (%ux%u, %u mips)",
                             fn, (unsigned long long)rd.Width, (unsigned)rd.Height, (unsigned)rd.MipLevels,
                             (unsigned)import->width, (unsigned)import->height, (unsigned)mips);
    }

    {
        const LnvGpuFormatInfo *fi = lnv_gpu_format_info(import->format);
        if ((import->usage & LNV_GPU_TEXTURE_STORAGE) != 0u && fi != NULL && fi->srgb) {
            return lnv_gpu_fail_(device, LNV_ERR_UNSUPPORTED,
                                 "%s: D3D12 does not support sRGB format %u with LNV_GPU_TEXTURE_STORAGE (UAV)", fn,
                                 (unsigned)import->format);
        }
    }
    if (is_depth && (import->usage & LNV_GPU_TEXTURE_SAMPLED) != 0u &&
        rd.Format != lnv_d12_depth_typeless_(import->format)) {
        return lnv_gpu_fail_(device, LNV_ERR_UNSUPPORTED,
                             "%s: sampled depth texture must use typeless DXGI_FORMAT %u (got %u)", fn,
                             (unsigned)lnv_d12_depth_typeless_(import->format), (unsigned)rd.Format);
    }
    /* ADR-0019 §6.1 Rev 2: allow *_UNORM_SRGB view on RGBA8/BGRA8_UNORM Flip Model backbuffers. */
    fmt_ok = (rd.Format == view_fmt) ||
             (is_depth && rd.Format == lnv_d12_depth_typeless_(import->format)) ||
             (import->format == LNV_GPU_FORMAT_RGBA8_UNORM_SRGB && rd.Format == DXGI_FORMAT_R8G8B8A8_UNORM) ||
             (import->format == LNV_GPU_FORMAT_BGRA8_UNORM_SRGB && rd.Format == DXGI_FORMAT_B8G8R8A8_UNORM);
    if (!fmt_ok) {
        return lnv_gpu_fail_(device, LNV_ERR_UNSUPPORTED, "%s: resource DXGI_FORMAT %u is incompatible with format %u",
                             fn, (unsigned)rd.Format, (unsigned)import->format);
    }
    if (((import->usage & LNV_GPU_TEXTURE_RENDER_TARGET) != 0u &&
         (rd.Flags & D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET) == 0u) ||
        ((import->usage & LNV_GPU_TEXTURE_DEPTH_STENCIL) != 0u &&
         (rd.Flags & D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL) == 0u) ||
        ((import->usage & LNV_GPU_TEXTURE_STORAGE) != 0u &&
         (rd.Flags & D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS) == 0u) ||
        ((import->usage & LNV_GPU_TEXTURE_SAMPLED) != 0u &&
         (rd.Flags & D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE) != 0u)) {
        return lnv_gpu_fail_(device, LNV_ERR_UNSUPPORTED, "%s: resource D3D12_RESOURCE_FLAGS 0x%x do not allow usage 0x%x",
                             fn, (unsigned)rd.Flags, (unsigned)import->usage);
    }

    t = (LnvD12Texture_ *)lnv_alloc(d->allocator, sizeof(LnvD12Texture_), LNV_ALIGNOF(LnvD12Texture_));
    if (t == NULL) return lnv_gpu_fail_(device, LNV_ERR_OUT_OF_MEMORY, "%s: out of memory", fn);
    memset(t, 0, sizeof(*t));
    t->rtv_slot = LNV_D12_DESC_NONE;
    t->dsv_slot = LNV_D12_DESC_NONE;
    t->srv_slot = LNV_D12_DESC_NONE;
    t->resource = import->resource;
    (void)LNV_D12_COM0(t->resource, AddRef);
    t->format = import->format;
    t->view_format = view_fmt;
    t->dimension = LNV_GPU_TEXTURE_DIMENSION_2D;
    t->usage = import->usage;
    t->width = import->width;
    t->height = import->height;
    t->mips = mips;
    t->layers = 1u;
    t->sample_count = 1u;
    t->plane_count = lnv_d12_plane_count_(d->device, rd.Format);
    t->is_imported = true;
    t->import_initial = (D3D12_RESOURCE_STATES)import->initial_state;
    t->import_final = (D3D12_RESOURCE_STATES)import->final_state;

    {
        size_t total_subs = 0;
        if (lnv_mul_overflow_size((size_t)t->mips, (size_t)t->plane_count, &total_subs) || total_subs == 0u ||
            total_subs > (size_t)UINT32_MAX) {
            lnv_d12_texture_free_(d, t);
            return lnv_gpu_fail_(device, LNV_ERR_LIMIT_EXCEEDED, "%s: subresource count overflow", fn);
        }
        t->subresource_count = (uint32_t)total_subs;
    }
    if (t->subresource_count == 1u) {
        t->inline_state = t->import_initial;
        t->states = &t->inline_state;
    } else {
        size_t sbytes = 0;
        if (lnv_mul_overflow_size((size_t)t->subresource_count, sizeof(D3D12_RESOURCE_STATES), &sbytes)) {
            lnv_d12_texture_free_(d, t);
            return lnv_gpu_fail_(device, LNV_ERR_OUT_OF_MEMORY, "%s: out of memory", fn);
        }
        t->states = (D3D12_RESOURCE_STATES *)lnv_alloc(d->allocator, sbytes, LNV_ALIGNOF(D3D12_RESOURCE_STATES));
        if (t->states == NULL) {
            lnv_d12_texture_free_(d, t);
            return lnv_gpu_fail_(device, LNV_ERR_OUT_OF_MEMORY, "%s: out of memory", fn);
        }
        for (i = 0u; i < t->subresource_count; ++i) t->states[i] = t->import_initial;
    }

    if ((t->usage & LNV_GPU_TEXTURE_RENDER_TARGET) != 0u) {
        D3D12_RENDER_TARGET_VIEW_DESC rtvd;
        r = lnv_d12_desc_pool_alloc_(d, &d->rtv_pool, &t->rtv_slot, &t->rtv);
        if (r != LNV_OK) {
            lnv_d12_texture_free_(d, t);
            return r;
        }
        lnv_d12_fill_rtv_desc_(t, view_fmt, 0u, 0u, &rtvd);
        LNV_D12_COM(d->device, CreateRenderTargetView, t->resource, &rtvd, t->rtv);
    }
    if ((t->usage & LNV_GPU_TEXTURE_DEPTH_STENCIL) != 0u) {
        D3D12_DEPTH_STENCIL_VIEW_DESC dsvd;
        r = lnv_d12_desc_pool_alloc_(d, &d->dsv_pool, &t->dsv_slot, &t->dsv);
        if (r != LNV_OK) {
            lnv_d12_texture_free_(d, t);
            return r;
        }
        lnv_d12_fill_dsv_desc_(t, 0u, 0u, false, &dsvd);
        LNV_D12_COM(d->device, CreateDepthStencilView, t->resource, &dsvd, t->dsv);
    }
    if ((t->usage & LNV_GPU_TEXTURE_SAMPLED) != 0u) {
        D3D12_SHADER_RESOURCE_VIEW_DESC srvd;
        r = lnv_d12_desc_pool_alloc_(d, &d->srv_pool, &t->srv_slot, &t->srv);
        if (r != LNV_OK) {
            lnv_d12_texture_free_(d, t);
            return r;
        }
        memset(&srvd, 0, sizeof(srvd));
        srvd.Format = is_depth ? lnv_d12_depth_srv_(import->format) : view_fmt;
        srvd.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        srvd.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        srvd.Texture2D.MostDetailedMip = 0u;
        srvd.Texture2D.MipLevels = t->mips;
        LNV_D12_COM(d->device, CreateShaderResourceView, t->resource, &srvd, t->srv);
    }

    memset(&tdesc, 0, sizeof(tdesc));
    tdesc.size = (uint32_t)sizeof(tdesc);
    tdesc.format = import->format;
    tdesc.width = import->width;
    tdesc.height = import->height;
    tdesc.mip_levels = mips;
    tdesc.sample_count = 1u;
    tdesc.usage = import->usage;
    tdesc.debug_name = import->debug_name;
    tdesc.dimension = LNV_GPU_TEXTURE_DIMENSION_2D;
    tdesc.array_layers = 1u;
    r = lnv_gpu_texture_adopt_(device, &tdesc, LNV_D12_NATIVE(t), out_texture);
    if (r != LNV_OK) lnv_d12_texture_free_(d, t);
    return r;
}

LnvResult lnv_gpu_texture_import_d3d12_plane(LnvGpuDevice *device, const LnvGpuD3D12TexturePlaneImport *import,
                                             LnvGpuTexture *out_texture)
{
    static const char fn[] = "lnv_gpu_texture_import_d3d12_plane";
    LnvD12_ *d;
    D3D12_RESOURCE_DESC rd;
    DXGI_FORMAT view_fmt;
    LnvGpuFormat expected_fmt;
    uint32_t plane_w, plane_h, i;
    LnvD12Texture_ *t;
    LnvGpuTextureDesc tdesc;
    D3D12_SHADER_RESOURCE_VIEW_DESC srvd;
    LnvResult r;

    LNV_VERIFY_ARG(out_texture != NULL);
    memset(out_texture, 0, sizeof(*out_texture));
    LNV_VERIFY_ARG(device != NULL && import != NULL);
    r = lnv_gpu_enter_(device, fn);
    if (r != LNV_OK) return r;
    d = (LnvD12_ *)lnv_gpu_backend_self_(device, LNV_GPU_BACKEND_D3D12);
    if (d == NULL) return lnv_gpu_fail_(device, LNV_ERR_UNSUPPORTED, "%s: device is not a D3D12 device", fn);

    if (import->size < LNV_GPU_D3D12_TEXTURE_PLANE_IMPORT_SIZE_1_0 || import->resource == NULL ||
        import->plane_index > 1u) {
        return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT,
                             "%s: need valid size, resource, and plane_index 0 or 1", fn);
    }
    if (!lnv_d12_resource_same_device_(d, import->resource)) {
        return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT, "%s: resource does not belong to this ID3D12Device", fn);
    }

    rd = lnv_d12_res_desc_(import->resource);
    if (rd.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || rd.DepthOrArraySize != 1u || rd.SampleDesc.Count != 1u ||
        (rd.Flags & D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE) != 0u || rd.Width == 0u || rd.Height == 0u ||
        rd.Width > (UINT64)UINT32_MAX) {
        return lnv_gpu_fail_(device, LNV_ERR_UNSUPPORTED,
                             "%s: resource must be a single-slice, single-sample SRV-capable 2D NV12/P010 texture", fn);
    }
    if (rd.Format == DXGI_FORMAT_NV12) {
        expected_fmt = import->plane_index == 0u ? LNV_GPU_FORMAT_R8_UNORM : LNV_GPU_FORMAT_RG8_UNORM;
    } else if (rd.Format == DXGI_FORMAT_P010) {
        expected_fmt = import->plane_index == 0u ? LNV_GPU_FORMAT_R16_UNORM : LNV_GPU_FORMAT_RG16_UNORM;
    } else {
        return lnv_gpu_fail_(device, LNV_ERR_UNSUPPORTED, "%s: expected DXGI_FORMAT_NV12 or DXGI_FORMAT_P010, got %u",
                             fn, (unsigned)rd.Format);
    }
    if (import->view_format != expected_fmt) {
        return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT,
                             "%s: view_format %u does not match plane %u of DXGI_FORMAT %u", fn,
                             (unsigned)import->view_format, (unsigned)import->plane_index, (unsigned)rd.Format);
    }
    view_fmt = lnv_d12_format_(import->view_format);
    plane_w = import->plane_index == 0u ? (uint32_t)rd.Width : (uint32_t)((rd.Width + 1u) / 2u);
    plane_h = import->plane_index == 0u ? rd.Height : ((rd.Height + 1u) / 2u);
    if (plane_w == 0u) plane_w = 1u;
    if (plane_h == 0u) plane_h = 1u;

    t = (LnvD12Texture_ *)lnv_alloc(d->allocator, sizeof(LnvD12Texture_), LNV_ALIGNOF(LnvD12Texture_));
    if (t == NULL) return lnv_gpu_fail_(device, LNV_ERR_OUT_OF_MEMORY, "%s: out of memory", fn);
    memset(t, 0, sizeof(*t));
    t->rtv_slot = LNV_D12_DESC_NONE;
    t->dsv_slot = LNV_D12_DESC_NONE;
    t->srv_slot = LNV_D12_DESC_NONE;
    t->resource = import->resource;
    (void)LNV_D12_COM0(t->resource, AddRef);
    t->format = import->view_format;
    t->view_format = view_fmt;
    t->dimension = LNV_GPU_TEXTURE_DIMENSION_2D;
    t->usage = LNV_GPU_TEXTURE_SAMPLED;
    t->width = plane_w;
    t->height = plane_h;
    t->mips = rd.MipLevels != 0u ? rd.MipLevels : 1u;
    t->layers = 1u;
    t->sample_count = 1u;
    t->plane_count = 1u; /* Only the imported plane is owned and transitioned (ADR-0019 §6.1). */
    t->is_imported = true;
    t->is_plane_import = true;
    t->imported_plane = import->plane_index;
    t->import_initial = (D3D12_RESOURCE_STATES)import->initial_state;
    t->import_final = (D3D12_RESOURCE_STATES)import->final_state;
    t->subresource_count = t->mips;

    if (t->subresource_count == 1u) {
        t->inline_state = t->import_initial;
        t->states = &t->inline_state;
    } else {
        size_t sbytes = 0;
        if (lnv_mul_overflow_size((size_t)t->subresource_count, sizeof(D3D12_RESOURCE_STATES), &sbytes)) {
            lnv_d12_texture_free_(d, t);
            return lnv_gpu_fail_(device, LNV_ERR_OUT_OF_MEMORY, "%s: out of memory", fn);
        }
        t->states = (D3D12_RESOURCE_STATES *)lnv_alloc(d->allocator, sbytes, LNV_ALIGNOF(D3D12_RESOURCE_STATES));
        if (t->states == NULL) {
            lnv_d12_texture_free_(d, t);
            return lnv_gpu_fail_(device, LNV_ERR_OUT_OF_MEMORY, "%s: out of memory", fn);
        }
        for (i = 0u; i < t->subresource_count; ++i) t->states[i] = t->import_initial;
    }

    r = lnv_d12_desc_pool_alloc_(d, &d->srv_pool, &t->srv_slot, &t->srv);
    if (r != LNV_OK) {
        lnv_d12_texture_free_(d, t);
        return r;
    }
    memset(&srvd, 0, sizeof(srvd));
    srvd.Format = view_fmt;
    srvd.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    srvd.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    srvd.Texture2D.MostDetailedMip = 0u;
    srvd.Texture2D.MipLevels = t->mips;
    srvd.Texture2D.PlaneSlice = import->plane_index;
    LNV_D12_COM(d->device, CreateShaderResourceView, t->resource, &srvd, t->srv);

    memset(&tdesc, 0, sizeof(tdesc));
    tdesc.size = (uint32_t)sizeof(tdesc);
    tdesc.format = import->view_format;
    tdesc.width = plane_w;
    tdesc.height = plane_h;
    tdesc.mip_levels = t->mips;
    tdesc.sample_count = 1u;
    tdesc.usage = LNV_GPU_TEXTURE_SAMPLED;
    tdesc.debug_name = import->debug_name;
    tdesc.dimension = LNV_GPU_TEXTURE_DIMENSION_2D;
    tdesc.array_layers = 1u;
    r = lnv_gpu_texture_adopt_(device, &tdesc, LNV_D12_NATIVE(t), out_texture);
    if (r != LNV_OK) lnv_d12_texture_free_(d, t);
    return r;
}

struct ID3D12Device *lnv_gpu_d3d12_device(const LnvGpuDevice *device)
{
    const LnvD12_ *d = (const LnvD12_ *)lnv_gpu_backend_self_(device, LNV_GPU_BACKEND_D3D12);
    return d != NULL ? d->device : NULL;
}

struct ID3D12CommandQueue *lnv_gpu_d3d12_command_queue(const LnvGpuDevice *device)
{
    const LnvD12_ *d = (const LnvD12_ *)lnv_gpu_backend_self_(device, LNV_GPU_BACKEND_D3D12);
    return (d != NULL && !d->imported) ? d->queue : NULL;
}
