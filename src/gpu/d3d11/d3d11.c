/*
 * Lunivect GPU - Direct3D 11 backend (T1-GPU-02).
 * SPDX-License-Identifier: MIT
 *
 * Implements lunivect/backend/gpu.h. Everything reaching this file has been validated by the
 * common layer; this file only translates. Valid as C17 and as C++17 (COM calls go through
 * LNV_COM, which picks the C vtable or the C++ method syntax).
 *
 * Mapping notes:
 *  - Upload memory (lnv_gpu_frame_alloc, updates, push_uniforms) is CPU memory. Copies from it
 *    use UpdateSubresource; when it is bound as vertex/index data or uniforms, the used range is
 *    first copied into a GPU twin (one VB|IB buffer, one constant buffer: D3D11 cannot bind one
 *    buffer both ways). Uniforms are bound with D3D11.1 constant-buffer offsets (256-byte units).
 *  - READBACK buffers are CPU memory; GPU copies into them go to staging resources that are
 *    mapped and copied when the buffer is read (the common layer only reads completed frames).
 *  - Frame completion: D3D11.4 ID3D11Fence + Win32 Event (SetEventOnCompletion + WaitForSingleObject),
 *    falling back to D3D11_QUERY_EVENT + high-resolution waitable timer sleep on pre-D3D11.4 runtimes.
 *  - Vertex attributes are matched by semantic: attribute location L is HLSL semantic TEXCOORD<L>.
 *  - Bindings use LnvGpuBindingDecl::slot as the register (b#, t#, s#) of their stage.
 */
#include "../common/gpu_internal.h"
#include "../common/dcomp_win32.h"
#include "lunivect/gpu_d3d11.h"
#include "lunivect/core/time.h"

#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#  define NOMINMAX
#endif
#include <windows.h>
#include <d3d11_4.h>
#include <dxgi1_6.h>
#include "../common/dxgi_color_win32.h"
#include "../common/dxgi_feedback_win32.h"

#include <stdio.h>
#include <string.h>

#if defined(_MSC_VER)
#  pragma comment(lib, "d3d11.lib")
#  pragma comment(lib, "dxgi.lib")
#  pragma comment(lib, "dxguid.lib")
#endif

/* ==== COM helpers usable from C and C++ ===================================================== */
#if defined(__cplusplus)
#  define LNV_COM(o, m, ...) ((o)->m(__VA_ARGS__))
#  define LNV_COM0(o, m) ((o)->m())
#  define LNV_REF(name) (name)
#else
#  define LNV_COM(o, m, ...) ((o)->lpVtbl->m((o), __VA_ARGS__))
#  define LNV_COM0(o, m) ((o)->lpVtbl->m(o))
#  define LNV_REF(name) (&(name))
#endif
#define LNV_D3D_RELEASE(o)                    \
    do {                                      \
        if ((o) != NULL) {                    \
            (void)LNV_COM0((o), Release);     \
            (o) = NULL;                       \
        }                                     \
    } while (0)

#define LNV_D3D_MAX_PENDING_FRAMES 8u
#define LNV_D3D_SRV_SLOTS LNV_GPU_MAX_TEXTURE_SLOTS
#define LNV_D3D_CB_SLOTS LNV_GPU_MAX_UNIFORM_SLOTS
#define LNV_D3D_SAMPLER_SLOTS LNV_GPU_MAX_SAMPLER_SLOTS

/* ==== Objects ==================================================================================== */

typedef struct LnvD3DPendingRead_ {
    ID3D11Resource *staging;
    unsigned char *cpu_copy; /* UPLOAD->READBACK queued behind pending GPU readbacks (KI-157) */
    size_t cpu_copy_size;
    uint64_t frame;
    bool is_texture;
    uint64_t dst_offset;
    uint32_t row_pitch;     /* texture: destination row pitch */
    uint32_t row_bytes;     /* texture: bytes per row; buffer: total bytes */
    uint32_t rows;
} LnvD3DPendingRead_;

typedef uint32_t LnvD3DBufferKind_;
#define LNV_D3D_BUFFER_GPU 0u
#define LNV_D3D_BUFFER_UPLOAD 1u
#define LNV_D3D_BUFFER_READBACK 2u

typedef struct LnvD3DBuffer_ {
    LnvD3DBufferKind_ kind;
    bool is_constant;              /* GPU: bound as a constant buffer (partial CPU updates not allowed) */
    uint64_t size;
    ID3D11Buffer *buffer;          /* GPU: the buffer; UPLOAD: VB|IB twin (lazy) */
    ID3D11Buffer *cbuffer;         /* UPLOAD: constant-buffer twin (lazy) */
    ID3D11ShaderResourceView *srv; /* STORAGE: full-range raw ByteAddressBuffer SRV */
    ID3D11UnorderedAccessView *uav;/* STORAGE: full-range raw RWByteAddressBuffer UAV */
    unsigned char *cpu;            /* UPLOAD and READBACK */
    uint64_t flushed_end;          /* UPLOAD: bytes made valid by upload_flush in this cycle */
    uint64_t vb_valid, cb_valid;   /* UPLOAD: bytes already copied to each twin in this cycle */
    LnvD3DPendingRead_ *pending;   /* READBACK */
    size_t pending_count, pending_cap;
} LnvD3DBuffer_;

typedef struct LnvD3DTexture_ {
    ID3D11Texture2D *texture;
    ID3D11ShaderResourceView *srv;
    ID3D11RenderTargetView *rtv;
    ID3D11DepthStencilView *dsv;
    ID3D11UnorderedAccessView *uav; /* STORAGE: default mip 0 UAV */
    LnvGpuFormat format;
    LnvGpuTextureDimension dimension;
    uint32_t width, height, mips, layers, sample_count;
    bool imported;
} LnvD3DTexture_;

typedef struct LnvD3DShader_ {
    LnvGpuShaderStage stage;
    ID3D11VertexShader *vs;
    ID3D11PixelShader *ps;
    ID3D11ComputeShader *cs;
    void *bytecode;                /* vertex shaders: kept for input layouts */
    size_t bytecode_size;
    uint32_t binding_count;
    LnvGpuBindingDecl bindings[LNV_GPU_MAX_BIND_GROUPS * LNV_GPU_MAX_BINDINGS_PER_GROUP];
} LnvD3DShader_;

typedef struct LnvD3DComputePipeline_ {
    ID3D11ComputeShader *cs;
    uint32_t binding_count;
    LnvGpuBindingDecl bindings[LNV_GPU_MAX_BIND_GROUPS * LNV_GPU_MAX_BINDINGS_PER_GROUP];
} LnvD3DComputePipeline_;

typedef struct LnvD3DPipeline_ {
    ID3D11InputLayout *layout;
    ID3D11VertexShader *vs;
    ID3D11PixelShader *ps;
    ID3D11RasterizerState *rasterizer;
    ID3D11BlendState *blend;
    ID3D11DepthStencilState *depth_stencil;
    D3D11_PRIMITIVE_TOPOLOGY topology;
    uint32_t vb_count;
    UINT strides[LNV_GPU_MAX_VERTEX_BUFFERS];
    uint32_t vs_binding_count, ps_binding_count;
    LnvGpuBindingDecl vs_bindings[LNV_GPU_MAX_BIND_GROUPS * LNV_GPU_MAX_BINDINGS_PER_GROUP];
    LnvGpuBindingDecl ps_bindings[LNV_GPU_MAX_BIND_GROUPS * LNV_GPU_MAX_BINDINGS_PER_GROUP];
} LnvD3DPipeline_;

typedef struct LnvD3DSwapchain_ {
    IDXGISwapChain1 *swapchain;
    LnvDCompState_ *dcomp;
    HANDLE waitable;
    LnvD3DTexture_ back;           /* wraps buffer 0 (the current back buffer with flip-discard) */
    DXGI_FORMAT storage_format;
    DXGI_FORMAT view_format;
    LnvGpuFormat format;
    LnvGpuPresentMode mode;
    UINT flags;
    uint32_t width, height;
    HWND hwnd;
    LnvDxgiFeedback_ feedback;
    bool composition;              /* DirectComposition premultiplied-alpha swapchain (RFC-0030) */
    bool slot_ready;               /* swapchain_wait took the waitable's signal for the next acquire */
} LnvD3DSwapchain_;

/* Bound per-binding state of one bind group (indexed by binding number). */
typedef struct LnvD3DGroup_ {
    LnvGpuBindingKind kind[LNV_GPU_MAX_BINDINGS_PER_GROUP];
    LnvGpuNative object[LNV_GPU_MAX_BINDINGS_PER_GROUP];
    uint64_t offset[LNV_GPU_MAX_BINDINGS_PER_GROUP];
    uint64_t range[LNV_GPU_MAX_BINDINGS_PER_GROUP];
    uint32_t mip_level[LNV_GPU_MAX_BINDINGS_PER_GROUP];
    uint32_t array_layer[LNV_GPU_MAX_BINDINGS_PER_GROUP];
} LnvD3DGroup_;

/* What is bound on one shader stage, to skip redundant calls. */
typedef struct LnvD3DStageCache_ {
    ID3D11Buffer *cb[LNV_D3D_CB_SLOTS];
    UINT cb_first[LNV_D3D_CB_SLOTS], cb_count[LNV_D3D_CB_SLOTS];
    ID3D11ShaderResourceView *srv[LNV_D3D_SRV_SLOTS];
    ID3D11SamplerState *sampler[LNV_D3D_SAMPLER_SLOTS];
} LnvD3DStageCache_;

/* Host pipeline state saved around Lunivect work on an imported context (PRESERVE_STATE). */
typedef struct LnvD3DSavedState_ {
    ID3D11InputLayout *layout;
    D3D11_PRIMITIVE_TOPOLOGY topology;
    ID3D11Buffer *vb[LNV_GPU_MAX_VERTEX_BUFFERS];
    UINT vb_stride[LNV_GPU_MAX_VERTEX_BUFFERS], vb_offset[LNV_GPU_MAX_VERTEX_BUFFERS];
    ID3D11Buffer *ib;
    DXGI_FORMAT ib_format;
    UINT ib_offset;
    ID3D11VertexShader *vs;
    ID3D11PixelShader *ps;
    ID3D11GeometryShader *gs;
    ID3D11HullShader *hs;
    ID3D11DomainShader *ds;
    ID3D11Buffer *vs_cb[LNV_D3D_CB_SLOTS], *ps_cb[LNV_D3D_CB_SLOTS];
    UINT vs_cb_first[LNV_D3D_CB_SLOTS], vs_cb_count[LNV_D3D_CB_SLOTS];
    UINT ps_cb_first[LNV_D3D_CB_SLOTS], ps_cb_count[LNV_D3D_CB_SLOTS];
    ID3D11ShaderResourceView *vs_srv[LNV_D3D_SRV_SLOTS], *ps_srv[LNV_D3D_SRV_SLOTS];
    ID3D11SamplerState *vs_sampler[LNV_D3D_SAMPLER_SLOTS], *ps_sampler[LNV_D3D_SAMPLER_SLOTS];
    ID3D11RasterizerState *rasterizer;
    UINT viewport_count, scissor_count;
    D3D11_VIEWPORT viewports[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE];
    D3D11_RECT scissors[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE];
    ID3D11BlendState *blend;
    FLOAT blend_factor[4];
    UINT sample_mask;
    ID3D11DepthStencilState *depth;
    UINT stencil_ref;
    ID3D11RenderTargetView *rtv[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT];
    ID3D11DepthStencilView *dsv;
} LnvD3DSavedState_;

typedef struct LnvD3DTimingSlot_ {
    ID3D11Query *disjoint;
    ID3D11Query **ts;
} LnvD3DTimingSlot_;

typedef struct LnvD3D11_ {
    LnvContext *ctx;
    const LnvAllocator *allocator;
    ID3D11Device *device;
    ID3D11DeviceContext *context;
    ID3D11DeviceContext1 *context1;
    ID3D11DeviceContext4 *context4;
    ID3D11Fence *frame_fence;
    HANDLE frame_fence_event;
    IDXGIFactory2 *factory;
    LnvGpuCaps caps;
    uint32_t create_flags;            /* a created device: LnvGpuDeviceDesc::flags, to create it again after loss */
    bool imported;
    bool preserve_state;
    bool tearing;
    ID3D11DepthStencilState *no_depth;
    /* frame completion */
    uint64_t pending_frame[LNV_D3D_MAX_PENDING_FRAMES];
    ID3D11Query *pending_query[LNV_D3D_MAX_PENDING_FRAMES];
    uint32_t pending_head, pending_count;
    ID3D11Query *free_query[LNV_D3D_MAX_PENDING_FRAMES];
    uint32_t free_count;
    uint64_t completed;
    uint64_t signaled_frame;
    /* GPU timing (RFC-0005) */
    LnvD3DTimingSlot_ timing[LNV_GPU_MAX_FRAMES_IN_FLIGHT];
    uint32_t timing_count;
    /* execution state (valid during execute) */
    const LnvD3DPipeline_ *pipeline;
    const LnvD3DComputePipeline_ *compute_pipeline;
    bool in_compute;
    LnvD3DBuffer_ *vb[LNV_GPU_MAX_VERTEX_BUFFERS];
    UINT vb_offset[LNV_GPU_MAX_VERTEX_BUFFERS];
    bool vb_dirty;
    LnvD3DGroup_ groups[LNV_GPU_MAX_BIND_GROUPS];
    UINT pass_rt_count;
    UINT pass_stencil_ref;
    ID3D11RenderTargetView *pass_rtvs[LNV_GPU_MAX_COLOR_TARGETS];
    bool pass_rtv_temp[LNV_GPU_MAX_COLOR_TARGETS];
    ID3D11DepthStencilView *pass_dsv;
    bool pass_dsv_temp;
    ID3D11View *temp_views[64];
    uint32_t temp_view_count;
    LnvD3DStageCache_ vs_cache, ps_cache;
    LnvD3DSavedState_ saved;
} LnvD3D11_;

static LnvD3D11_ *lnv_d3d_(void *self) { return (LnvD3D11_ *)self; }
#define LNV_D3D_NATIVE(p) ((LnvGpuNative)(uintptr_t)(p))
#define LNV_D3D_PTR(T, n) ((T *)(uintptr_t)(n))

static LnvResult lnv_d3d_fail_(const LnvD3D11_ *d, LnvResult r, const char *what, HRESULT hr)
{
    return lnv_gpu_init_fail_(d->ctx, r, "D3D11 %s failed (HRESULT 0x%08lX)", what, (unsigned long)hr);
}

/* Map an HRESULT from object creation to a LnvResult (device removal is reported as loss). */
static LnvResult lnv_d3d_result_(const LnvD3D11_ *d, HRESULT hr, const char *what)
{
    if (SUCCEEDED(hr)) return LNV_OK;
    if (hr == E_OUTOFMEMORY) return lnv_d3d_fail_(d, LNV_ERR_OUT_OF_MEMORY, what, hr);
    if (hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET || hr == DXGI_ERROR_DEVICE_HUNG) {
        return lnv_d3d_fail_(d, LNV_ERR_DEVICE_LOST, what, hr);
    }
    if (hr == E_INVALIDARG) return lnv_d3d_fail_(d, LNV_ERR_INVALID_ARGUMENT, what, hr);
    return lnv_d3d_fail_(d, LNV_ERR_IO, what, hr);
}

static void *lnv_d3d_alloc_(const LnvD3D11_ *d, size_t size)
{
    return lnv_alloc(d->allocator, size, 16);
}

static void lnv_d3d_free_(const LnvD3D11_ *d, void *p, size_t size)
{
    if (p != NULL) lnv_free(d->allocator, p, size, 16);
}

static void lnv_d3d_name_(ID3D11DeviceChild *child, const char *name)
{
    size_t len;
    if (child == NULL || name == NULL || name[0] == '\0') return;
    len = strlen(name);
    (void)LNV_COM(child, SetPrivateData, LNV_REF(WKPDID_D3DDebugObjectName), (UINT)len, name);
}

/* ==== Formats ===================================================================================== */

static DXGI_FORMAT lnv_d3d_format_(LnvGpuFormat f)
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

static DXGI_FORMAT lnv_d3d_depth_typeless_(LnvGpuFormat f)
{
    switch (f) {
    case LNV_GPU_FORMAT_D16_UNORM: return DXGI_FORMAT_R16_TYPELESS;
    case LNV_GPU_FORMAT_D24_UNORM_S8_UINT: return DXGI_FORMAT_R24G8_TYPELESS;
    case LNV_GPU_FORMAT_D32_FLOAT: return DXGI_FORMAT_R32_TYPELESS;
    case LNV_GPU_FORMAT_D32_FLOAT_S8_UINT: return DXGI_FORMAT_R32G8X24_TYPELESS;
    default: return DXGI_FORMAT_UNKNOWN;
    }
}

static DXGI_FORMAT lnv_d3d_depth_srv_(LnvGpuFormat f)
{
    switch (f) {
    case LNV_GPU_FORMAT_D16_UNORM: return DXGI_FORMAT_R16_UNORM;
    case LNV_GPU_FORMAT_D24_UNORM_S8_UINT: return DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
    case LNV_GPU_FORMAT_D32_FLOAT: return DXGI_FORMAT_R32_FLOAT;
    case LNV_GPU_FORMAT_D32_FLOAT_S8_UINT: return DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS;
    default: return DXGI_FORMAT_UNKNOWN;
    }
}

static D3D11_COMPARISON_FUNC lnv_d3d_compare_(LnvGpuCompareOp op)
{
    switch (op) {
    case LNV_GPU_COMPARE_NEVER: return D3D11_COMPARISON_NEVER;
    case LNV_GPU_COMPARE_LESS: return D3D11_COMPARISON_LESS;
    case LNV_GPU_COMPARE_EQUAL: return D3D11_COMPARISON_EQUAL;
    case LNV_GPU_COMPARE_LESS_EQUAL: return D3D11_COMPARISON_LESS_EQUAL;
    case LNV_GPU_COMPARE_GREATER: return D3D11_COMPARISON_GREATER;
    case LNV_GPU_COMPARE_NOT_EQUAL: return D3D11_COMPARISON_NOT_EQUAL;
    case LNV_GPU_COMPARE_GREATER_EQUAL: return D3D11_COMPARISON_GREATER_EQUAL;
    case LNV_GPU_COMPARE_ALWAYS: return D3D11_COMPARISON_ALWAYS;
    default: return D3D11_COMPARISON_NEVER;
    }
}

static D3D11_STENCIL_OP lnv_d3d_stencil_op_(LnvGpuStencilOp op)
{
    switch (op) {
    case LNV_GPU_STENCIL_ZERO: return D3D11_STENCIL_OP_ZERO;
    case LNV_GPU_STENCIL_REPLACE: return D3D11_STENCIL_OP_REPLACE;
    case LNV_GPU_STENCIL_INCR_CLAMP: return D3D11_STENCIL_OP_INCR_SAT;
    case LNV_GPU_STENCIL_DECR_CLAMP: return D3D11_STENCIL_OP_DECR_SAT;
    case LNV_GPU_STENCIL_INVERT: return D3D11_STENCIL_OP_INVERT;
    case LNV_GPU_STENCIL_INCR_WRAP: return D3D11_STENCIL_OP_INCR;
    case LNV_GPU_STENCIL_DECR_WRAP: return D3D11_STENCIL_OP_DECR;
    default: return D3D11_STENCIL_OP_KEEP;
    }
}

static DXGI_FORMAT lnv_d3d_vertex_format_(LnvGpuVertexFormat f)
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

/* ==== Device ========================================================================================= */

static void lnv_d3d_release_saved_(LnvD3DSavedState_ *s);

static bool lnv_d3d_removed_(const LnvD3D11_ *d)
{
    if (d->device == NULL) return true;
    return FAILED(LNV_COM0(d->device, GetDeviceRemovedReason));
}

/* Release the device, its context and every device-level helper; the backend state stays, ready
 * for lnv_d3d_open_ (device loss recovery) or to be freed. */
static void lnv_d3d_release_device_(LnvD3D11_ *d)
{
    uint32_t i;
    bool removed = lnv_d3d_removed_(d);
    for (i = 0; i < d->pending_count; ++i) {
        LNV_D3D_RELEASE(d->pending_query[(d->pending_head + i) % LNV_D3D_MAX_PENDING_FRAMES]);
    }
    for (i = 0; i < d->free_count; ++i) LNV_D3D_RELEASE(d->free_query[i]);
    d->pending_head = d->pending_count = d->free_count = 0;
    if (d->context != NULL && !d->imported && !removed) LNV_COM0(d->context, ClearState);
    for (i = 0; i < LNV_GPU_MAX_FRAMES_IN_FLIGHT; ++i) {
        LnvD3DTimingSlot_ *tslot = &d->timing[i];
        if (tslot->ts != NULL) {
            uint32_t j;
            for (j = 0; j < d->timing_count; ++j) LNV_D3D_RELEASE(tslot->ts[j]);
            lnv_free(d->allocator, tslot->ts, (size_t)d->timing_count * sizeof(ID3D11Query *), LNV_ALIGNOF(ID3D11Query *));
            tslot->ts = NULL;
        }
        LNV_D3D_RELEASE(tslot->disjoint);
    }
    d->timing_count = 0;
    /* Release the fence and every D3D11 context/device interface BEFORE closing frame_fence_event
     * so no D3D11/D3D11On12 completion path can observe a closed event handle (KI-065). */
    LNV_D3D_RELEASE(d->frame_fence);
    LNV_D3D_RELEASE(d->context4);
    LNV_D3D_RELEASE(d->no_depth);
    LNV_D3D_RELEASE(d->factory);
    LNV_D3D_RELEASE(d->context1);
    LNV_D3D_RELEASE(d->context);
    LNV_D3D_RELEASE(d->device);
    if (d->frame_fence_event != NULL) {
        (void)CloseHandle(d->frame_fence_event);
        d->frame_fence_event = NULL;
    }
    /* Execution caches hold no references between executes; forget the stale pointers. */
    d->pipeline = NULL;
    memset(d->vb, 0, sizeof(d->vb));
    memset(d->groups, 0, sizeof(d->groups));
    memset(&d->vs_cache, 0, sizeof(d->vs_cache));
    memset(&d->ps_cache, 0, sizeof(d->ps_cache));
    d->tearing = false;
}

static void lnv_d3d_destroy(void *self)
{
    LnvD3D11_ *d = lnv_d3d_(self);
    if (d == NULL) return;
    lnv_d3d_release_device_(d);
    lnv_free(d->allocator, d, sizeof(LnvD3D11_), LNV_ALIGNOF(LnvD3D11_));
}

static void lnv_d3d_caps(void *self, LnvGpuCaps *out) { *out = lnv_d3d_(self)->caps; }

static LnvGpuFormatFeatures lnv_d3d_format_features(void *self, LnvGpuFormat format)
{
    LnvD3D11_ *d = lnv_d3d_(self);
    const LnvGpuFormatInfo *info = lnv_gpu_format_info(format);
    DXGI_FORMAT dxgi = lnv_d3d_format_(format);
    UINT sup = 0u;
    LnvGpuFormatFeatures bits = 0u;
    if (info == NULL || dxgi == DXGI_FORMAT_UNKNOWN) return 0u;
    if (lnv_gpu_format_is_depth_(format)) {
        DXGI_FORMAT srv_fmt = lnv_d3d_depth_srv_(format);
        UINT srv_sup = 0u;
        if (SUCCEEDED(LNV_COM(d->device, CheckFormatSupport, dxgi, &sup))) {
            if ((sup & D3D11_FORMAT_SUPPORT_DEPTH_STENCIL) != 0u) bits |= LNV_GPU_FORMAT_FEATURE_DEPTH_STENCIL;
            if ((sup & D3D11_FORMAT_SUPPORT_MULTISAMPLE_RENDERTARGET) != 0u && d->caps.max_msaa_samples > 1u) {
                bits |= LNV_GPU_FORMAT_FEATURE_MSAA;
            }
        }
        if (srv_fmt != DXGI_FORMAT_UNKNOWN && SUCCEEDED(LNV_COM(d->device, CheckFormatSupport, srv_fmt, &srv_sup))) {
            if ((srv_sup & D3D11_FORMAT_SUPPORT_TEXTURE2D) != 0u &&
                ((srv_sup & D3D11_FORMAT_SUPPORT_SHADER_SAMPLE) != 0u ||
                 (srv_sup & D3D11_FORMAT_SUPPORT_SHADER_SAMPLE_COMPARISON) != 0u ||
                 (srv_sup & D3D11_FORMAT_SUPPORT_SHADER_LOAD) != 0u)) {
                bits |= LNV_GPU_FORMAT_FEATURE_SAMPLED;
            }
            if ((srv_sup & D3D11_FORMAT_SUPPORT_SHADER_SAMPLE) != 0u ||
                (srv_sup & D3D11_FORMAT_SUPPORT_SHADER_SAMPLE_COMPARISON) != 0u) {
                bits |= LNV_GPU_FORMAT_FEATURE_FILTERABLE;
            }
        }
        return bits;
    }
    if (FAILED(LNV_COM(d->device, CheckFormatSupport, dxgi, &sup))) return 0u;
    if ((sup & D3D11_FORMAT_SUPPORT_TEXTURE2D) != 0u &&
        ((sup & D3D11_FORMAT_SUPPORT_SHADER_SAMPLE) != 0u || (sup & D3D11_FORMAT_SUPPORT_SHADER_LOAD) != 0u)) {
        bits |= LNV_GPU_FORMAT_FEATURE_SAMPLED;
    }
    if ((sup & D3D11_FORMAT_SUPPORT_SHADER_SAMPLE) != 0u && info->filterable) {
        bits |= LNV_GPU_FORMAT_FEATURE_FILTERABLE;
    }
    if ((sup & D3D11_FORMAT_SUPPORT_RENDER_TARGET) != 0u) {
        bits |= LNV_GPU_FORMAT_FEATURE_RENDER_TARGET;
    }
    if ((sup & D3D11_FORMAT_SUPPORT_BLENDABLE) != 0u && info->blendable) {
        bits |= LNV_GPU_FORMAT_FEATURE_BLENDABLE;
    }
    if (d->factory != NULL && lnv_gpu_swapchain_format_ok_(format) &&
        (sup & D3D11_FORMAT_SUPPORT_RENDER_TARGET) != 0u) {
        bits |= LNV_GPU_FORMAT_FEATURE_SWAPCHAIN;
    }
    if ((sup & D3D11_FORMAT_SUPPORT_MULTISAMPLE_RENDERTARGET) != 0u && d->caps.max_msaa_samples > 1u) {
        bits |= LNV_GPU_FORMAT_FEATURE_MSAA;
        if ((sup & D3D11_FORMAT_SUPPORT_MULTISAMPLE_RESOLVE) != 0u && !lnv_gpu_format_is_integer_(format)) {
            bits |= LNV_GPU_FORMAT_FEATURE_MSAA_RESOLVE;
        }
    }
    if (!info->srgb && (sup & D3D11_FORMAT_SUPPORT_TYPED_UNORDERED_ACCESS_VIEW) != 0u) {
        bits |= LNV_GPU_FORMAT_FEATURE_STORAGE;
    }
    return bits;
}

/* Fill caps and the DXGI factory from the device's adapter. */
static LnvResult lnv_d3d_query_adapter_(LnvD3D11_ *d)
{
    IDXGIDevice *dxgi_device = NULL;
    IDXGIAdapter *adapter = NULL;
    IDXGIAdapter1 *adapter1 = NULL;
    IDXGIFactory5 *factory5 = NULL;
    DXGI_ADAPTER_DESC1 desc;
    LARGE_INTEGER umd;
    HRESULT hr;
    LnvGpuCaps *c = &d->caps;
    UINT quality = 0, samples;
    memset(&desc, 0, sizeof(desc));
    memset(c, 0, sizeof(*c));
    c->size = (uint32_t)sizeof(*c);
    c->backend = LNV_GPU_BACKEND_D3D11;
    c->shader_format = LNV_GPU_SHADER_DXBC;
    c->max_texture_2d = D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION;
    c->max_texture_array_layers = D3D11_REQ_TEXTURE2D_ARRAY_AXIS_DIMENSION;
    c->uniform_offset_alignment = 256;   /* *SetConstantBuffers1 offsets are 16-constant units */
    c->timestamp_queries = true;
    c->bc_compression = true;
    c->features = LNV_GPU_FEATURE_INDEPENDENT_BLEND | LNV_GPU_FEATURE_DRAW_BASE_VERTEX |
                  LNV_GPU_FEATURE_ANISOTROPY | LNV_GPU_FEATURE_DEPTH_CLIP_ZERO_TO_ONE |
                  LNV_GPU_FEATURE_COMPUTE | LNV_GPU_FEATURE_STORAGE_BUFFERS | LNV_GPU_FEATURE_STORAGE_TEXTURES |
                  LNV_GPU_FEATURE_INDIRECT_DRAW | LNV_GPU_FEATURE_TEXTURE_CUBE_ARRAY |
                  LNV_GPU_FEATURE_TEXTURE_2D_ARRAY_RENDER_TARGET | LNV_GPU_FEATURE_MSAA_RESOLVE |
                  LNV_GPU_FEATURE_VERTEX_STORAGE_BUFFERS | LNV_GPU_FEATURE_DEPTH_BIAS_CLAMP;
    c->max_uniform_block_size = LNV_GPU_MAX_UNIFORM_SIZE;
    c->max_uniform_blocks_per_stage = LNV_GPU_MAX_UNIFORM_SLOTS;
    c->max_sampled_textures_per_stage = LNV_GPU_MAX_TEXTURE_SLOTS;
    c->max_samplers_per_stage = LNV_GPU_MAX_SAMPLER_SLOTS;
    c->max_anisotropy = 16u;
    c->storage_offset_alignment = 16u;
    c->max_storage_buffers_per_stage = LNV_GPU_MAX_STORAGE_SLOTS;
    c->max_storage_textures_per_stage = LNV_GPU_MAX_STORAGE_SLOTS;
    c->max_compute_workgroup_size[0] = D3D11_CS_THREAD_GROUP_MAX_X;
    c->max_compute_workgroup_size[1] = D3D11_CS_THREAD_GROUP_MAX_Y;
    c->max_compute_workgroup_size[2] = D3D11_CS_THREAD_GROUP_MAX_Z;
    c->max_compute_workgroup_invocations = D3D11_CS_THREAD_GROUP_MAX_THREADS_PER_GROUP;
    c->max_compute_workgroups[0] = D3D11_CS_DISPATCH_MAX_THREAD_GROUPS_PER_DIMENSION;
    c->max_compute_workgroups[1] = D3D11_CS_DISPATCH_MAX_THREAD_GROUPS_PER_DIMENSION;
    c->max_compute_workgroups[2] = D3D11_CS_DISPATCH_MAX_THREAD_GROUPS_PER_DIMENSION;
    {
        UINT nv12_sup = 0u;
        if (SUCCEEDED(LNV_COM(d->device, CheckFormatSupport, DXGI_FORMAT_NV12, &nv12_sup)) &&
            (nv12_sup & D3D11_FORMAT_SUPPORT_TEXTURE2D) != 0u &&
            (nv12_sup & D3D11_FORMAT_SUPPORT_SHADER_SAMPLE) != 0u) {
            c->external_texture_nv12 = true;
        }
    }
    c->max_msaa_samples = 1;
    for (samples = 8; samples > 1; samples >>= 1) {
        if (SUCCEEDED(LNV_COM(d->device, CheckMultisampleQualityLevels, DXGI_FORMAT_R8G8B8A8_UNORM, samples, &quality)) &&
            quality > 0) {
            c->max_msaa_samples = samples;
            break;
        }
    }
    hr = LNV_COM(d->device, QueryInterface, LNV_REF(IID_IDXGIDevice), (void **)&dxgi_device);
    if (SUCCEEDED(hr)) hr = LNV_COM(dxgi_device, GetAdapter, &adapter);
    if (SUCCEEDED(hr)) hr = LNV_COM(adapter, QueryInterface, LNV_REF(IID_IDXGIAdapter1), (void **)&adapter1);
    if (SUCCEEDED(hr)) hr = LNV_COM(adapter1, GetDesc1, &desc);
    if (SUCCEEDED(hr)) {
        c->vendor_id = desc.VendorId;
        c->device_id = desc.DeviceId;
        (void)WideCharToMultiByte(CP_UTF8, 0, desc.Description, -1, c->device_name, (int)sizeof(c->device_name), NULL, NULL);
        c->device_name[sizeof(c->device_name) - 1u] = '\0';
        c->dedicated_video_memory = (uint64_t)desc.DedicatedVideoMemory;
        c->shared_system_memory = (uint64_t)desc.SharedSystemMemory;
        c->software = (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0 || (desc.VendorId == 0x1414u && desc.DeviceId == 0x8Cu);
        if (SUCCEEDED(LNV_COM(adapter, CheckInterfaceSupport, LNV_REF(IID_IDXGIDevice), &umd))) {
            (void)snprintf(c->driver_version, sizeof(c->driver_version), "%u.%u.%u.%u",
                           (unsigned)((umd.QuadPart >> 48) & 0xFFFF), (unsigned)((umd.QuadPart >> 32) & 0xFFFF),
                           (unsigned)((umd.QuadPart >> 16) & 0xFFFF), (unsigned)(umd.QuadPart & 0xFFFF));
        }
        hr = LNV_COM(adapter, GetParent, LNV_REF(IID_IDXGIFactory2), (void **)&d->factory);
    }
    if (SUCCEEDED(hr) && SUCCEEDED(LNV_COM(d->factory, QueryInterface, LNV_REF(IID_IDXGIFactory5), (void **)&factory5))) {
        BOOL allow = FALSE;
        if (SUCCEEDED(LNV_COM(factory5, CheckFeatureSupport, DXGI_FEATURE_PRESENT_ALLOW_TEARING, &allow, sizeof(allow)))) {
            d->tearing = allow != FALSE;
        }
        LNV_D3D_RELEASE(factory5);
    }
    c->tearing_supported = d->tearing;
    c->present_modes = (1u << LNV_GPU_PRESENT_FIFO) | (1u << LNV_GPU_PRESENT_MAILBOX);
    if (d->tearing) c->present_modes |= 1u << LNV_GPU_PRESENT_IMMEDIATE;
    if (d->factory != NULL && lnv_dcomp_is_available_()) {
        c->features |= LNV_GPU_FEAT_TRANSPARENT_SWAPCHAIN;
    }
    if (lnv_dxgi_has_color_spaces_(d->factory)) {
        c->features |= LNV_GPU_FEAT_WIDE_SWAPCHAIN;
        c->hdr_output = true;
    }
    LNV_D3D_RELEASE(adapter1);
    LNV_D3D_RELEASE(adapter);
    LNV_D3D_RELEASE(dxgi_device);
    return lnv_d3d_result_(d, hr, "adapter query");
}

/* Feature checks shared by created and imported devices; creates helper objects. */
static LnvResult lnv_d3d_finish_init_(LnvD3D11_ *d)
{
    D3D11_FEATURE_DATA_D3D11_OPTIONS opt;
    D3D11_DEPTH_STENCIL_DESC ds;
    HRESULT hr;
    LnvResult r;
    if (LNV_COM0(d->device, GetFeatureLevel) < D3D_FEATURE_LEVEL_11_0) {
        return lnv_gpu_init_fail_(d->ctx, LNV_ERR_UNSUPPORTED, "D3D11: feature level 11_0 is required");
    }
    hr = LNV_COM(d->context, QueryInterface, LNV_REF(IID_ID3D11DeviceContext1), (void **)&d->context1);
    if (FAILED(hr)) return lnv_gpu_init_fail_(d->ctx, LNV_ERR_UNSUPPORTED, "D3D11: the D3D11.1 runtime is required");
    memset(&opt, 0, sizeof(opt));
    hr = LNV_COM(d->device, CheckFeatureSupport, D3D11_FEATURE_D3D11_OPTIONS, &opt, sizeof(opt));
    if (FAILED(hr) || !opt.ConstantBufferOffsetting || !opt.ConstantBufferPartialUpdate) {
        return lnv_gpu_init_fail_(d->ctx, LNV_ERR_UNSUPPORTED,
                                  "D3D11: the device lacks constant-buffer offsetting or partial updates (D3D11.1 options)");
    }
    r = lnv_d3d_query_adapter_(d);
    if (r != LNV_OK) return r;
    memset(&ds, 0, sizeof(ds));
    ds.DepthEnable = FALSE;
    ds.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
    ds.DepthFunc = D3D11_COMPARISON_ALWAYS;
    ds.StencilEnable = FALSE;
    hr = LNV_COM(d->device, CreateDepthStencilState, &ds, &d->no_depth);
    if (FAILED(hr)) return lnv_d3d_result_(d, hr, "CreateDepthStencilState");

    /* Prefer D3D11.4 ID3D11Fence + Win32 Event for event-driven sub-ms frame waits (KI-058).
     * Devices without D3D11.4 cleanly stay on the D3D11_QUERY_EVENT + high-res timer fallback. */
    {
        ID3D11Device5 *dev5 = NULL;
        ID3D11DeviceContext4 *ctx4 = NULL;
        if (SUCCEEDED(LNV_COM(d->device, QueryInterface, LNV_REF(IID_ID3D11Device5), (void **)&dev5)) &&
            SUCCEEDED(LNV_COM(d->context, QueryInterface, LNV_REF(IID_ID3D11DeviceContext4), (void **)&ctx4))) {
            ID3D11Fence *fence = NULL;
            HANDLE ev = CreateEventW(NULL, TRUE, FALSE, NULL);
            if (ev != NULL &&
                SUCCEEDED(LNV_COM(dev5, CreateFence, d->completed, D3D11_FENCE_FLAG_NONE,
                                  LNV_REF(IID_ID3D11Fence), (void **)&fence))) {
                d->context4 = ctx4;
                d->frame_fence = fence;
                d->frame_fence_event = ev;
                ctx4 = NULL;
                ev = NULL;
            }
            if (ev != NULL) (void)CloseHandle(ev);
        }
        LNV_D3D_RELEASE(ctx4);
        LNV_D3D_RELEASE(dev5);
    }
    return LNV_OK;
}

static HRESULT lnv_d3d_create_device_(D3D_DRIVER_TYPE driver, IDXGIAdapter *adapter, UINT flags, ID3D11Device **out_dev,
                                      ID3D11DeviceContext **out_ctx)
{
    static const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
    UINT try_flags = (driver != D3D_DRIVER_TYPE_WARP) ? (flags | D3D11_CREATE_DEVICE_VIDEO_SUPPORT) : flags;
    HRESULT hr = D3D11CreateDevice(adapter, driver, NULL, try_flags, levels, 2, D3D11_SDK_VERSION, out_dev, NULL, out_ctx);
    if (FAILED(hr) && try_flags != flags) {
        /* Some adapters or layers reject VIDEO_SUPPORT; retry without it. */
        hr = D3D11CreateDevice(adapter, driver, NULL, flags, levels, 2, D3D11_SDK_VERSION, out_dev, NULL, out_ctx);
    }
    if (hr == E_INVALIDARG) {   /* runtimes that do not know 11_1 */
        hr = D3D11CreateDevice(adapter, driver, NULL, flags, levels + 1, 1, D3D11_SDK_VERSION, out_dev, NULL, out_ctx);
    }
    if (SUCCEEDED(hr) && out_dev != NULL && *out_dev != NULL) {
        /* RFC-0019 §1.4: Lunivect self-created D3D11 devices always enable multithread protection
         * so Media Foundation DXVA decoding on a worker thread can safely share the device with
         * rendering on the owner thread. Imported host devices never enter this function. */
        ID3D10Multithread *mt = NULL;
        if (SUCCEEDED(LNV_COM(*out_dev, QueryInterface, LNV_REF(IID_ID3D10Multithread), (void **)&mt))) {
            (void)LNV_COM(mt, SetMultithreadProtected, TRUE);
            LNV_D3D_RELEASE(mt);
        }
    }
    return hr;
}

/* Pick the minimum-power adapter (IDXGIFactory6), or NULL for the system default. */
static IDXGIAdapter *lnv_d3d_low_power_adapter_(void)
{
    IDXGIFactory1 *f1 = NULL;
    IDXGIFactory6 *f6 = NULL;
    IDXGIAdapter *adapter = NULL;
    if (FAILED(CreateDXGIFactory1(LNV_REF(IID_IDXGIFactory1), (void **)&f1))) return NULL;
    if (SUCCEEDED(LNV_COM(f1, QueryInterface, LNV_REF(IID_IDXGIFactory6), (void **)&f6))) {
        if (FAILED(LNV_COM(f6, EnumAdapterByGpuPreference, 0, DXGI_GPU_PREFERENCE_MINIMUM_POWER, LNV_REF(IID_IDXGIAdapter),
                           (void **)&adapter))) {
            adapter = NULL;
        }
        LNV_D3D_RELEASE(f6);
    }
    LNV_D3D_RELEASE(f1);
    return adapter;
}

/* ==== Buffers ====================================================================================== */

static LnvResult lnv_d3d_buffer_new_(LnvD3D11_ *d, LnvD3DBufferKind_ kind, uint64_t size, LnvD3DBuffer_ **out)
{
    LnvD3DBuffer_ *b = (LnvD3DBuffer_ *)lnv_alloc(d->allocator, sizeof(LnvD3DBuffer_), LNV_ALIGNOF(LnvD3DBuffer_));
    if (b == NULL) return lnv_context_fail(d->ctx, LNV_ERR_OUT_OF_MEMORY, "D3D11: out of memory");
    memset(b, 0, sizeof(*b));
    b->kind = kind;
    b->size = size;
    if (kind != LNV_D3D_BUFFER_GPU) {
        if (size > (uint64_t)SIZE_MAX) {
            lnv_free(d->allocator, b, sizeof(LnvD3DBuffer_), LNV_ALIGNOF(LnvD3DBuffer_));
            return lnv_context_fail(d->ctx, LNV_ERR_OUT_OF_MEMORY, "D3D11: buffer size exceeds host address space");
        }
        b->cpu = (unsigned char *)lnv_d3d_alloc_(d, (size_t)size);
        if (b->cpu == NULL) {
            lnv_free(d->allocator, b, sizeof(LnvD3DBuffer_), LNV_ALIGNOF(LnvD3DBuffer_));
            return lnv_context_fail(d->ctx, LNV_ERR_OUT_OF_MEMORY, "D3D11: out of memory");
        }
        memset(b->cpu, 0, (size_t)size);
    }
    *out = b;
    return LNV_OK;
}

static void lnv_d3d_pending_release_(LnvD3D11_ *d, LnvD3DPendingRead_ *p)
{
    LNV_D3D_RELEASE(p->staging);
    if (p->cpu_copy != NULL) {
        lnv_d3d_free_(d, p->cpu_copy, p->cpu_copy_size);
        p->cpu_copy = NULL;
        p->cpu_copy_size = 0;
    }
}

static void lnv_d3d_buffer_free_(LnvD3D11_ *d, LnvD3DBuffer_ *b)
{
    size_t i;
    for (i = 0; i < b->pending_count; ++i) lnv_d3d_pending_release_(d, &b->pending[i]);
    if (b->pending != NULL) lnv_free(d->allocator, b->pending, b->pending_cap * sizeof(LnvD3DPendingRead_), LNV_ALIGNOF(LnvD3DPendingRead_));
    LNV_D3D_RELEASE(b->srv);
    LNV_D3D_RELEASE(b->uav);
    LNV_D3D_RELEASE(b->buffer);
    LNV_D3D_RELEASE(b->cbuffer);
    lnv_d3d_free_(d, b->cpu, (size_t)b->size);
    lnv_free(d->allocator, b, sizeof(LnvD3DBuffer_), LNV_ALIGNOF(LnvD3DBuffer_));
}

static LnvResult lnv_d3d_buffer_create(void *self, const LnvGpuBufferDesc *desc, const void *initial, LnvGpuNative *out)
{
    LnvD3D11_ *d = lnv_d3d_(self);
    LnvD3DBuffer_ *b = NULL;
    D3D11_BUFFER_DESC bd;
    D3D11_SUBRESOURCE_DATA init;
    HRESULT hr;
    LnvResult r;
    if (desc->memory == LNV_GPU_MEMORY_READBACK) {
        r = lnv_d3d_buffer_new_(d, LNV_D3D_BUFFER_READBACK, desc->byte_size, &b);
        if (r != LNV_OK) return r;
        *out = LNV_D3D_NATIVE(b);
        return LNV_OK;
    }
    r = lnv_d3d_buffer_new_(d, LNV_D3D_BUFFER_GPU, desc->byte_size, &b);
    if (r != LNV_OK) return r;
    memset(&bd, 0, sizeof(bd));
    bd.ByteWidth = (UINT)desc->byte_size;
    bd.Usage = D3D11_USAGE_DEFAULT;
    if (desc->usage & LNV_GPU_BUFFER_VERTEX) bd.BindFlags |= D3D11_BIND_VERTEX_BUFFER;
    if (desc->usage & LNV_GPU_BUFFER_INDEX) bd.BindFlags |= D3D11_BIND_INDEX_BUFFER;
    if (desc->usage & LNV_GPU_BUFFER_STORAGE) {
        bd.BindFlags |= D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
        bd.MiscFlags |= D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS;
    }
    if (desc->usage & LNV_GPU_BUFFER_INDIRECT) {
        bd.MiscFlags |= D3D11_RESOURCE_MISC_DRAWINDIRECT_ARGS;
    }
    if (desc->usage & LNV_GPU_BUFFER_UNIFORM) {
        /* *SetConstantBuffers1 binds whole 256-byte units: round up so every binding stays inside. */
        bd.BindFlags |= D3D11_BIND_CONSTANT_BUFFER;
        bd.ByteWidth = (UINT)((desc->byte_size + 255u) & ~(uint64_t)255u);
    }
    if (bd.BindFlags == 0 && bd.MiscFlags == 0) bd.BindFlags = D3D11_BIND_VERTEX_BUFFER; /* copy-only buffers */
    b->is_constant = (bd.BindFlags & D3D11_BIND_CONSTANT_BUFFER) != 0;
    init.pSysMem = initial;
    init.SysMemPitch = 0;
    init.SysMemSlicePitch = 0;
    if (initial != NULL && bd.ByteWidth != desc->byte_size) {
        /* The initial data covers only the requested size: pad it (zeros) to the rounded size. */
        void *padded = lnv_d3d_alloc_(d, bd.ByteWidth);
        if (padded == NULL) {
            lnv_d3d_buffer_free_(d, b);
            return lnv_context_fail(d->ctx, LNV_ERR_OUT_OF_MEMORY, "D3D11: out of memory");
        }
        memset(padded, 0, bd.ByteWidth);
        memcpy(padded, initial, (size_t)desc->byte_size);
        init.pSysMem = padded;
        hr = LNV_COM(d->device, CreateBuffer, &bd, &init, &b->buffer);
        lnv_d3d_free_(d, padded, bd.ByteWidth);
    } else {
        hr = LNV_COM(d->device, CreateBuffer, &bd, initial != NULL ? &init : NULL, &b->buffer);
    }
    if (FAILED(hr)) {
        lnv_d3d_buffer_free_(d, b);
        return lnv_d3d_result_(d, hr, "CreateBuffer");
    }
    if (desc->usage & LNV_GPU_BUFFER_STORAGE) {
        D3D11_SHADER_RESOURCE_VIEW_DESC sd;
        D3D11_UNORDERED_ACCESS_VIEW_DESC ud;
        memset(&sd, 0, sizeof(sd));
        sd.Format = DXGI_FORMAT_R32_TYPELESS;
        sd.ViewDimension = D3D11_SRV_DIMENSION_BUFFEREX;
        sd.BufferEx.FirstElement = 0;
        sd.BufferEx.NumElements = (UINT)(desc->byte_size / 4u);
        sd.BufferEx.Flags = D3D11_BUFFEREX_SRV_FLAG_RAW;
        hr = LNV_COM(d->device, CreateShaderResourceView, (ID3D11Resource *)b->buffer, &sd, &b->srv);
        if (SUCCEEDED(hr)) {
            memset(&ud, 0, sizeof(ud));
            ud.Format = DXGI_FORMAT_R32_TYPELESS;
            ud.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
            ud.Buffer.FirstElement = 0;
            ud.Buffer.NumElements = (UINT)(desc->byte_size / 4u);
            ud.Buffer.Flags = D3D11_BUFFER_UAV_FLAG_RAW;
            hr = LNV_COM(d->device, CreateUnorderedAccessView, (ID3D11Resource *)b->buffer, &ud, &b->uav);
        }
        if (FAILED(hr)) {
            lnv_d3d_buffer_free_(d, b);
            return lnv_d3d_result_(d, hr, "CreateBuffer SRV/UAV");
        }
    }
    *out = LNV_D3D_NATIVE(b);
    return LNV_OK;
}

static LnvResult lnv_d3d_upload_buffer_create(void *self, uint64_t size, LnvGpuNative *out, void **out_mapped)
{
    LnvD3D11_ *d = lnv_d3d_(self);
    LnvD3DBuffer_ *b = NULL;
    /* Constant-buffer bindings read whole 256-byte units: keep the size a multiple of 256. */
    uint64_t rounded = (size + 255u) & ~(uint64_t)255u;
    LnvResult r = lnv_d3d_buffer_new_(d, LNV_D3D_BUFFER_UPLOAD, rounded, &b);
    if (r != LNV_OK) return r;
    *out = LNV_D3D_NATIVE(b);
    *out_mapped = b->cpu;
    return LNV_OK;
}

static void lnv_d3d_buffer_destroy(void *self, LnvGpuNative n)
{
    lnv_d3d_buffer_free_(lnv_d3d_(self), LNV_D3D_PTR(LnvD3DBuffer_, n));
}

static void lnv_d3d_upload_flush(void *self, LnvGpuNative n, uint64_t offset, uint64_t size)
{
    LnvD3DBuffer_ *b = LNV_D3D_PTR(LnvD3DBuffer_, n);
    LNV_UNUSED(self);
    if (offset < b->flushed_end) b->vb_valid = b->cb_valid = 0;   /* the chunk was reused: new cycle */
    b->flushed_end = offset + size;
}

/* Copy the flushed part of an upload buffer that a twin does not have yet. Twins are created on first use.
 * Propagates CreateBuffer failures (KI-161) so OOM / device removal is never silently turned into NULL binds. */
static LnvResult lnv_d3d_upload_twin_(LnvD3D11_ *d, LnvD3DBuffer_ *b, bool constant, ID3D11Buffer **out_buf)
{
    ID3D11Buffer **twin = constant ? &b->cbuffer : &b->buffer;
    uint64_t *valid = constant ? &b->cb_valid : &b->vb_valid;
    *out_buf = NULL;
    if (*twin == NULL) {
        D3D11_BUFFER_DESC bd;
        D3D11_SUBRESOURCE_DATA init;
        HRESULT hr;
        memset(&bd, 0, sizeof(bd));
        bd.ByteWidth = (UINT)b->size;
        bd.Usage = D3D11_USAGE_DEFAULT;
        bd.BindFlags = constant ? D3D11_BIND_CONSTANT_BUFFER : (D3D11_BIND_VERTEX_BUFFER | D3D11_BIND_INDEX_BUFFER);
        init.pSysMem = b->cpu;
        init.SysMemPitch = 0;
        init.SysMemSlicePitch = 0;
        hr = LNV_COM(d->device, CreateBuffer, &bd, &init, twin);
        if (FAILED(hr)) return lnv_d3d_result_(d, hr, "CreateBuffer (upload twin)");
        *valid = b->flushed_end;
        lnv_d3d_name_((ID3D11DeviceChild *)*twin, constant ? "lnv-upload-cb" : "lnv-upload-vb");
        *out_buf = *twin;
        return LNV_OK;
    }
    if (*valid < b->flushed_end) {
        /* Constant buffers update in 16-byte units; VB/IB twins update exact flushed byte ranges
         * so NO_OVERWRITE never overlaps an earlier sub-16B-aligned draw in the same frame. */
        uint64_t lo = constant ? (*valid & ~(uint64_t)15u) : *valid;
        uint64_t hi = constant ? ((b->flushed_end + 15u) & ~(uint64_t)15u) : b->flushed_end;
        D3D11_BOX box;
        if (hi > b->size) hi = b->size;
        box.left = (UINT)lo;
        box.right = (UINT)hi;
        box.top = 0;
        box.bottom = 1;
        box.front = 0;
        box.back = 1;
        LNV_COM(d->context1, UpdateSubresource1, (ID3D11Resource *)*twin, 0, &box, b->cpu + lo, 0, 0, D3D11_COPY_NO_OVERWRITE);
        *valid = b->flushed_end;
    }
    *out_buf = *twin;
    return LNV_OK;
}

/* Drain pending readback entries with frame <= max_frame in submission order (KI-157).
 * On Map failure, preserve unconsumed entries from index i onward so data is not lost. */
static LnvResult lnv_d3d_drain_pending_(LnvD3D11_ *d, LnvD3DBuffer_ *b, uint64_t max_frame)
{
    size_t i = 0;
    LnvResult result = LNV_OK;
    while (i < b->pending_count) {
        LnvD3DPendingRead_ *p = &b->pending[i];
        if (p->frame > max_frame) break;
        if (p->cpu_copy != NULL) {
            memcpy(b->cpu + p->dst_offset, p->cpu_copy, p->cpu_copy_size);
            lnv_d3d_pending_release_(d, p);
            i++;
            continue;
        }
        {
            D3D11_MAPPED_SUBRESOURCE m;
            HRESULT hr = LNV_COM(d->context, Map, p->staging, 0, D3D11_MAP_READ, 0, &m);
            if (FAILED(hr)) {
                result = lnv_d3d_result_(d, hr, "Map (readback)");
                break;
            }
            if (p->is_texture) {
                uint32_t row;
                for (row = 0; row < p->rows; ++row) {
                    memcpy(b->cpu + p->dst_offset + (uint64_t)row * p->row_pitch,
                           (const unsigned char *)m.pData + (size_t)row * m.RowPitch, p->row_bytes);
                }
            } else {
                memcpy(b->cpu + p->dst_offset, m.pData, p->row_bytes);
            }
            LNV_COM(d->context, Unmap, p->staging, 0);
            lnv_d3d_pending_release_(d, p);
            i++;
        }
    }
    if (i > 0) {
        size_t rem = b->pending_count - i;
        if (rem > 0) {
            memmove(&b->pending[0], &b->pending[i], rem * sizeof(LnvD3DPendingRead_));
        }
        b->pending_count = rem;
    }
    return result;
}

static LnvResult lnv_d3d_buffer_read(void *self, LnvGpuNative n, uint64_t offset, void *dst, uint64_t size)
{
    LnvD3D11_ *d = lnv_d3d_(self);
    LnvD3DBuffer_ *b = LNV_D3D_PTR(LnvD3DBuffer_, n);
    LnvResult result = lnv_d3d_drain_pending_(d, b, UINT64_MAX);
    if (result != LNV_OK) return result;
    memcpy(dst, b->cpu + offset, (size_t)size);
    return LNV_OK;
}

static LnvResult lnv_d3d_add_pending_(LnvD3D11_ *d, LnvD3DBuffer_ *b, const LnvD3DPendingRead_ *p)
{
    if (b->pending_count == b->pending_cap) {
        size_t cap = b->pending_cap ? b->pending_cap * 2u : 4u;
        LnvD3DPendingRead_ *n = (LnvD3DPendingRead_ *)lnv_realloc(d->allocator, b->pending,
                                                                  b->pending_cap * sizeof(LnvD3DPendingRead_),
                                                                  cap * sizeof(LnvD3DPendingRead_), LNV_ALIGNOF(LnvD3DPendingRead_));
        if (n == NULL) return LNV_ERR_OUT_OF_MEMORY;
        b->pending = n;
        b->pending_cap = cap;
    }
    b->pending[b->pending_count++] = *p;
    return LNV_OK;
}

/* ==== Textures, samplers, shaders ============================================================== */

static HRESULT lnv_d3d_create_rtv_slice_(LnvD3D11_ *d, const LnvD3DTexture_ *t, DXGI_FORMAT fmt, uint32_t mip, uint32_t layer,
                                         ID3D11RenderTargetView **out)
{
    D3D11_RENDER_TARGET_VIEW_DESC rd;
    memset(&rd, 0, sizeof(rd));
    rd.Format = fmt;
    if (t->sample_count > 1u) {
        rd.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2DMS;
    } else if (t->layers > 1u || t->dimension != LNV_GPU_TEXTURE_DIMENSION_2D) {
        rd.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2DARRAY;
        rd.Texture2DArray.MipSlice = mip;
        rd.Texture2DArray.FirstArraySlice = layer;
        rd.Texture2DArray.ArraySize = 1;
    } else {
        rd.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
        rd.Texture2D.MipSlice = mip;
    }
    return LNV_COM(d->device, CreateRenderTargetView, (ID3D11Resource *)t->texture, &rd, out);
}

static HRESULT lnv_d3d_create_dsv_slice_(LnvD3D11_ *d, const LnvD3DTexture_ *t, uint32_t mip, uint32_t layer, bool read_only,
                                         ID3D11DepthStencilView **out)
{
    D3D11_DEPTH_STENCIL_VIEW_DESC dd;
    memset(&dd, 0, sizeof(dd));
    dd.Format = lnv_d3d_format_(t->format);
    if (read_only) {
        dd.Flags = D3D11_DSV_READ_ONLY_DEPTH;
        if (lnv_gpu_format_has_stencil_(t->format)) dd.Flags |= D3D11_DSV_READ_ONLY_STENCIL;
    }
    if (t->sample_count > 1u) {
        dd.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2DMS;
    } else if (t->layers > 1u || t->dimension != LNV_GPU_TEXTURE_DIMENSION_2D) {
        dd.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2DARRAY;
        dd.Texture2DArray.MipSlice = mip;
        dd.Texture2DArray.FirstArraySlice = layer;
        dd.Texture2DArray.ArraySize = 1;
    } else {
        dd.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2D;
        dd.Texture2D.MipSlice = mip;
    }
    return LNV_COM(d->device, CreateDepthStencilView, (ID3D11Resource *)t->texture, &dd, out);
}

static HRESULT lnv_d3d_create_uav_slice_(LnvD3D11_ *d, const LnvD3DTexture_ *t, uint32_t mip, uint32_t layer,
                                         bool full_array, ID3D11UnorderedAccessView **out)
{
    D3D11_UNORDERED_ACCESS_VIEW_DESC ud;
    memset(&ud, 0, sizeof(ud));
    ud.Format = lnv_d3d_format_(t->format);
    if (t->dimension == LNV_GPU_TEXTURE_DIMENSION_2D_ARRAY) {
        ud.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2DARRAY;
        ud.Texture2DArray.MipSlice = mip;
        ud.Texture2DArray.FirstArraySlice = full_array ? 0u : layer;
        ud.Texture2DArray.ArraySize = full_array ? t->layers : 1u;
    } else {
        ud.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2D;
        ud.Texture2D.MipSlice = mip;
    }
    return LNV_COM(d->device, CreateUnorderedAccessView, (ID3D11Resource *)t->texture, &ud, out);
}

/* Views of t->texture for the bind flags it has (SRV over all mips/layers, default mip 0 layer 0 RTV/DSV/UAV). */
static HRESULT lnv_d3d_texture_views_(LnvD3D11_ *d, LnvD3DTexture_ *t, UINT bind_flags, DXGI_FORMAT format)
{
    HRESULT hr = S_OK;
    if (bind_flags & D3D11_BIND_SHADER_RESOURCE) {
        D3D11_SHADER_RESOURCE_VIEW_DESC sd;
        memset(&sd, 0, sizeof(sd));
        sd.Format = lnv_gpu_format_is_depth_(t->format) ? lnv_d3d_depth_srv_(t->format) : format;
        if (t->dimension == LNV_GPU_TEXTURE_DIMENSION_2D_ARRAY) {
            sd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DARRAY;
            sd.Texture2DArray.MostDetailedMip = 0;
            sd.Texture2DArray.MipLevels = t->mips;
            sd.Texture2DArray.FirstArraySlice = 0;
            sd.Texture2DArray.ArraySize = t->layers;
        } else if (t->dimension == LNV_GPU_TEXTURE_DIMENSION_CUBE) {
            sd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURECUBE;
            sd.TextureCube.MostDetailedMip = 0;
            sd.TextureCube.MipLevels = t->mips;
        } else if (t->dimension == LNV_GPU_TEXTURE_DIMENSION_CUBE_ARRAY) {
            sd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURECUBEARRAY;
            sd.TextureCubeArray.MostDetailedMip = 0;
            sd.TextureCubeArray.MipLevels = t->mips;
            sd.TextureCubeArray.First2DArrayFace = 0;
            sd.TextureCubeArray.NumCubes = t->layers / 6u;
        } else {
            sd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
            sd.Texture2D.MostDetailedMip = 0;
            sd.Texture2D.MipLevels = t->mips;
        }
        hr = LNV_COM(d->device, CreateShaderResourceView, (ID3D11Resource *)t->texture, &sd, &t->srv);
    }
    if (SUCCEEDED(hr) && (bind_flags & D3D11_BIND_RENDER_TARGET)) {
        hr = lnv_d3d_create_rtv_slice_(d, t, format, 0u, 0u, &t->rtv);
    }
    if (SUCCEEDED(hr) && (bind_flags & D3D11_BIND_DEPTH_STENCIL)) {
        hr = lnv_d3d_create_dsv_slice_(d, t, 0u, 0u, false, &t->dsv);
    }
    if (SUCCEEDED(hr) && (bind_flags & D3D11_BIND_UNORDERED_ACCESS)) {
        hr = lnv_d3d_create_uav_slice_(d, t, 0u, 0u, true, &t->uav);
    }
    return hr;
}

static LnvResult lnv_d3d_texture_create(void *self, const LnvGpuTextureDesc *desc, const LnvGpuTextureData *initial,
                                        LnvGpuNative *out)
{
    LnvD3D11_ *d = lnv_d3d_(self);
    LnvD3DTexture_ *t;
    D3D11_TEXTURE2D_DESC td;
    DXGI_FORMAT view_fmt = lnv_d3d_format_(desc->format);
    bool is_depth = lnv_gpu_format_is_depth_(desc->format);
    uint32_t layer;
    HRESULT hr;
    t = (LnvD3DTexture_ *)lnv_alloc(d->allocator, sizeof(LnvD3DTexture_), LNV_ALIGNOF(LnvD3DTexture_));
    if (t == NULL) return lnv_context_fail(d->ctx, LNV_ERR_OUT_OF_MEMORY, "D3D11: out of memory");
    memset(t, 0, sizeof(*t));
    t->format = desc->format;
    t->dimension = desc->dimension;
    t->width = desc->width;
    t->height = desc->height;
    t->mips = desc->mip_levels;
    t->layers = desc->array_layers;
    t->sample_count = desc->sample_count != 0 ? desc->sample_count : 1u;
    memset(&td, 0, sizeof(td));
    td.Width = desc->width;
    td.Height = desc->height;
    td.MipLevels = desc->mip_levels;
    td.ArraySize = desc->array_layers;
    td.Format = (is_depth && (desc->usage & LNV_GPU_TEXTURE_SAMPLED)) ? lnv_d3d_depth_typeless_(desc->format) : view_fmt;
    td.SampleDesc.Count = t->sample_count;
    td.Usage = D3D11_USAGE_DEFAULT;
    if (desc->dimension == LNV_GPU_TEXTURE_DIMENSION_CUBE || desc->dimension == LNV_GPU_TEXTURE_DIMENSION_CUBE_ARRAY) {
        td.MiscFlags |= D3D11_RESOURCE_MISC_TEXTURECUBE;
    }
    if (desc->usage & LNV_GPU_TEXTURE_SAMPLED) td.BindFlags |= D3D11_BIND_SHADER_RESOURCE;
    if (desc->usage & LNV_GPU_TEXTURE_RENDER_TARGET) td.BindFlags |= D3D11_BIND_RENDER_TARGET;
    if (desc->usage & LNV_GPU_TEXTURE_DEPTH_STENCIL) td.BindFlags |= D3D11_BIND_DEPTH_STENCIL;
    if (desc->usage & LNV_GPU_TEXTURE_STORAGE) td.BindFlags |= D3D11_BIND_UNORDERED_ACCESS;
    if (td.BindFlags == 0) td.BindFlags = D3D11_BIND_SHADER_RESOURCE;   /* copy-only textures */
    hr = LNV_COM(d->device, CreateTexture2D, &td, NULL, &t->texture);
    if (SUCCEEDED(hr)) hr = lnv_d3d_texture_views_(d, t, td.BindFlags, view_fmt);
    if (FAILED(hr)) {
        UINT quality = 1;   /* 0: there is no such number of samples */
        if (td.SampleDesc.Count > 1u && FAILED(LNV_COM(d->device, CheckMultisampleQualityLevels, td.Format, td.SampleDesc.Count, &quality))) {
            quality = 0;
        }
        LNV_D3D_RELEASE(t->srv);
        LNV_D3D_RELEASE(t->rtv);
        LNV_D3D_RELEASE(t->dsv);
        LNV_D3D_RELEASE(t->uav);
        LNV_D3D_RELEASE(t->texture);
        lnv_free(d->allocator, t, sizeof(LnvD3DTexture_), LNV_ALIGNOF(LnvD3DTexture_));
        if (quality == 0) {
            return lnv_context_fail(d->ctx, LNV_ERR_UNSUPPORTED, "D3D11: this format does not support %u MSAA samples",
                                    (unsigned)td.SampleDesc.Count);
        }
        return lnv_d3d_result_(d, hr, "CreateTexture2D");
    }
    if (initial != NULL) {   /* mip 0 of every layer, so not through pInitialData (which needs every mip) */
        for (layer = 0; layer < desc->array_layers; ++layer) {
            UINT sub = layer * desc->mip_levels;
            LNV_COM(d->context, UpdateSubresource, (ID3D11Resource *)t->texture, sub, NULL, initial[layer].data,
                    initial[layer].row_pitch, 0);
        }
    }
    *out = LNV_D3D_NATIVE(t);
    return LNV_OK;
}

static void lnv_d3d_texture_free_(LnvD3D11_ *d, LnvD3DTexture_ *t)
{
    LNV_D3D_RELEASE(t->srv);
    LNV_D3D_RELEASE(t->rtv);
    LNV_D3D_RELEASE(t->dsv);
    LNV_D3D_RELEASE(t->uav);
    LNV_D3D_RELEASE(t->texture);
    lnv_free(d->allocator, t, sizeof(LnvD3DTexture_), LNV_ALIGNOF(LnvD3DTexture_));
}

static void lnv_d3d_texture_destroy(void *self, LnvGpuNative n)
{
    lnv_d3d_texture_free_(lnv_d3d_(self), LNV_D3D_PTR(LnvD3DTexture_, n));
}

static D3D11_TEXTURE_ADDRESS_MODE lnv_d3d_address_(LnvGpuAddressMode m)
{
    return m == LNV_GPU_ADDRESS_REPEAT          ? D3D11_TEXTURE_ADDRESS_WRAP
         : m == LNV_GPU_ADDRESS_MIRROR_REPEAT   ? D3D11_TEXTURE_ADDRESS_MIRROR
                                                : D3D11_TEXTURE_ADDRESS_CLAMP;
}

static LnvResult lnv_d3d_sampler_create(void *self, const LnvGpuSamplerDesc *desc, LnvGpuNative *out)
{
    LnvD3D11_ *d = lnv_d3d_(self);
    ID3D11SamplerState *s = NULL;
    D3D11_SAMPLER_DESC sd;
    HRESULT hr;
    memset(&sd, 0, sizeof(sd));
    {
        bool cmp = desc->compare != LNV_GPU_COMPARE_NONE;
        if (desc->max_anisotropy > 1u) {
            sd.Filter = cmp ? D3D11_FILTER_COMPARISON_ANISOTROPIC : D3D11_FILTER_ANISOTROPIC;
        } else {
            sd.Filter = D3D11_ENCODE_BASIC_FILTER(
                desc->min_filter == LNV_GPU_FILTER_LINEAR ? D3D11_FILTER_TYPE_LINEAR : D3D11_FILTER_TYPE_POINT,
                desc->mag_filter == LNV_GPU_FILTER_LINEAR ? D3D11_FILTER_TYPE_LINEAR : D3D11_FILTER_TYPE_POINT,
                desc->mip_filter == LNV_GPU_FILTER_LINEAR ? D3D11_FILTER_TYPE_LINEAR : D3D11_FILTER_TYPE_POINT,
                cmp ? D3D11_FILTER_REDUCTION_TYPE_COMPARISON : D3D11_FILTER_REDUCTION_TYPE_STANDARD);
        }
        sd.ComparisonFunc = cmp ? lnv_d3d_compare_(desc->compare) : D3D11_COMPARISON_NEVER;
    }
    sd.AddressU = lnv_d3d_address_(desc->address_u);
    sd.AddressV = lnv_d3d_address_(desc->address_v);
    sd.AddressW = lnv_d3d_address_(desc->address_w);
    sd.MaxAnisotropy = desc->max_anisotropy;
    sd.MinLOD = desc->min_lod;
    sd.MaxLOD = desc->max_lod;
    hr = LNV_COM(d->device, CreateSamplerState, &sd, &s);
    if (FAILED(hr)) return lnv_d3d_result_(d, hr, "CreateSamplerState");
    *out = LNV_D3D_NATIVE(s);
    return LNV_OK;
}

static void lnv_d3d_sampler_destroy(void *self, LnvGpuNative n)
{
    ID3D11SamplerState *s = LNV_D3D_PTR(ID3D11SamplerState, n);
    LNV_UNUSED(self);
    LNV_D3D_RELEASE(s);
}

static LnvResult lnv_d3d_shader_create(void *self, const LnvGpuShaderDesc *desc, LnvGpuNative *out)
{
    LnvD3D11_ *d = lnv_d3d_(self);
    LnvD3DShader_ *s = (LnvD3DShader_ *)lnv_alloc(d->allocator, sizeof(LnvD3DShader_), LNV_ALIGNOF(LnvD3DShader_));
    HRESULT hr;
    if (s == NULL) return lnv_context_fail(d->ctx, LNV_ERR_OUT_OF_MEMORY, "D3D11: out of memory");
    memset(s, 0, sizeof(*s));
    s->stage = desc->stage;
    s->binding_count = desc->binding_count;
    if (desc->binding_count != 0) memcpy(s->bindings, desc->bindings, desc->binding_count * sizeof(LnvGpuBindingDecl));
    if (desc->stage == LNV_GPU_STAGE_VERTEX) {
        hr = LNV_COM(d->device, CreateVertexShader, desc->code, desc->code_size, NULL, &s->vs);
        if (SUCCEEDED(hr)) {
            s->bytecode = lnv_d3d_alloc_(d, desc->code_size);
            if (s->bytecode == NULL) hr = E_OUTOFMEMORY;
            else {
                memcpy(s->bytecode, desc->code, desc->code_size);
                s->bytecode_size = desc->code_size;
            }
        }
    } else if (desc->stage == LNV_GPU_STAGE_COMPUTE) {
        hr = LNV_COM(d->device, CreateComputeShader, desc->code, desc->code_size, NULL, &s->cs);
    } else {
        hr = LNV_COM(d->device, CreatePixelShader, desc->code, desc->code_size, NULL, &s->ps);
    }
    if (FAILED(hr)) {
        LNV_D3D_RELEASE(s->vs);
        LNV_D3D_RELEASE(s->ps);
        LNV_D3D_RELEASE(s->cs);
        lnv_d3d_free_(d, s->bytecode, s->bytecode_size);
        lnv_free(d->allocator, s, sizeof(LnvD3DShader_), LNV_ALIGNOF(LnvD3DShader_));
        return lnv_d3d_result_(d, hr,
                               desc->stage == LNV_GPU_STAGE_VERTEX  ? "CreateVertexShader"
                             : desc->stage == LNV_GPU_STAGE_COMPUTE ? "CreateComputeShader"
                                                                    : "CreatePixelShader");
    }
    lnv_d3d_name_(s->vs != NULL ? (ID3D11DeviceChild *)s->vs
                : s->cs != NULL ? (ID3D11DeviceChild *)s->cs
                                : (ID3D11DeviceChild *)s->ps,
                  desc->debug_name);
    *out = LNV_D3D_NATIVE(s);
    return LNV_OK;
}

static void lnv_d3d_shader_destroy(void *self, LnvGpuNative n)
{
    LnvD3D11_ *d = lnv_d3d_(self);
    LnvD3DShader_ *s = LNV_D3D_PTR(LnvD3DShader_, n);
    LNV_D3D_RELEASE(s->vs);
    LNV_D3D_RELEASE(s->ps);
    LNV_D3D_RELEASE(s->cs);
    lnv_d3d_free_(d, s->bytecode, s->bytecode_size);
    lnv_free(d->allocator, s, sizeof(LnvD3DShader_), LNV_ALIGNOF(LnvD3DShader_));
}

/* ==== Pipelines ===================================================================================== */

static D3D11_BLEND lnv_d3d_blend_(LnvGpuBlendFactor f, bool alpha)
{
    switch (f) {
    case LNV_GPU_BLEND_ZERO: return D3D11_BLEND_ZERO;
    case LNV_GPU_BLEND_ONE: return D3D11_BLEND_ONE;
    /* D3D11 forbids *_COLOR factors for alpha; on the alpha channel they equal the *_ALPHA ones. */
    case LNV_GPU_BLEND_SRC_COLOR: return alpha ? D3D11_BLEND_SRC_ALPHA : D3D11_BLEND_SRC_COLOR;
    case LNV_GPU_BLEND_ONE_MINUS_SRC_COLOR: return alpha ? D3D11_BLEND_INV_SRC_ALPHA : D3D11_BLEND_INV_SRC_COLOR;
    case LNV_GPU_BLEND_SRC_ALPHA: return D3D11_BLEND_SRC_ALPHA;
    case LNV_GPU_BLEND_ONE_MINUS_SRC_ALPHA: return D3D11_BLEND_INV_SRC_ALPHA;
    case LNV_GPU_BLEND_DST_COLOR: return alpha ? D3D11_BLEND_DEST_ALPHA : D3D11_BLEND_DEST_COLOR;
    case LNV_GPU_BLEND_ONE_MINUS_DST_COLOR: return alpha ? D3D11_BLEND_INV_DEST_ALPHA : D3D11_BLEND_INV_DEST_COLOR;
    case LNV_GPU_BLEND_DST_ALPHA: return D3D11_BLEND_DEST_ALPHA;
    default: return D3D11_BLEND_INV_DEST_ALPHA;   /* ONE_MINUS_DST_ALPHA */
    }
}

static D3D11_BLEND_OP lnv_d3d_blend_op_(LnvGpuBlendOp op)
{
    switch (op) {
    case LNV_GPU_BLEND_OP_SUBTRACT: return D3D11_BLEND_OP_SUBTRACT;
    case LNV_GPU_BLEND_OP_REVERSE_SUBTRACT: return D3D11_BLEND_OP_REV_SUBTRACT;
    case LNV_GPU_BLEND_OP_MIN: return D3D11_BLEND_OP_MIN;
    case LNV_GPU_BLEND_OP_MAX: return D3D11_BLEND_OP_MAX;
    default: return D3D11_BLEND_OP_ADD;
    }
}

static D3D11_PRIMITIVE_TOPOLOGY lnv_d3d_topology_(LnvGpuTopology t)
{
    switch (t) {
    case LNV_GPU_TOPOLOGY_TRIANGLE_STRIP: return D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP;
    case LNV_GPU_TOPOLOGY_LINE_LIST: return D3D11_PRIMITIVE_TOPOLOGY_LINELIST;
    case LNV_GPU_TOPOLOGY_LINE_STRIP: return D3D11_PRIMITIVE_TOPOLOGY_LINESTRIP;
    case LNV_GPU_TOPOLOGY_POINT_LIST: return D3D11_PRIMITIVE_TOPOLOGY_POINTLIST;
    default: return D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST;
    }
}

static void lnv_d3d_pipeline_free_(LnvD3D11_ *d, LnvD3DPipeline_ *p)
{
    LNV_D3D_RELEASE(p->layout);
    LNV_D3D_RELEASE(p->vs);
    LNV_D3D_RELEASE(p->ps);
    LNV_D3D_RELEASE(p->rasterizer);
    LNV_D3D_RELEASE(p->blend);
    LNV_D3D_RELEASE(p->depth_stencil);
    lnv_free(d->allocator, p, sizeof(LnvD3DPipeline_), LNV_ALIGNOF(LnvD3DPipeline_));
}

static LnvResult lnv_d3d_pipeline_create(void *self, const LnvGpuPipelineDesc *desc, LnvGpuNative vsn, LnvGpuNative fsn,
                                         LnvGpuNative *out)
{
    LnvD3D11_ *d = lnv_d3d_(self);
    const LnvD3DShader_ *vs = LNV_D3D_PTR(const LnvD3DShader_, vsn);
    const LnvD3DShader_ *fs = fsn != 0 ? LNV_D3D_PTR(const LnvD3DShader_, fsn) : NULL;
    LnvD3DPipeline_ *p;
    D3D11_INPUT_ELEMENT_DESC elems[LNV_GPU_MAX_VERTEX_ATTRIBUTES];
    D3D11_RASTERIZER_DESC rd;
    D3D11_BLEND_DESC bd;
    HRESULT hr = S_OK;
    uint32_t i;
    p = (LnvD3DPipeline_ *)lnv_alloc(d->allocator, sizeof(LnvD3DPipeline_), LNV_ALIGNOF(LnvD3DPipeline_));
    if (p == NULL) return lnv_context_fail(d->ctx, LNV_ERR_OUT_OF_MEMORY, "D3D11: out of memory");
    memset(p, 0, sizeof(*p));
    p->vs = vs->vs;
    p->ps = fs != NULL ? fs->ps : NULL;
    (void)LNV_COM0(p->vs, AddRef);   /* the shaders may be destroyed while the pipeline lives */
    if (p->ps != NULL) (void)LNV_COM0(p->ps, AddRef);
    p->topology = lnv_d3d_topology_(desc->topology);
    p->vb_count = desc->vertex_buffer_count;
    for (i = 0; i < desc->vertex_buffer_count; ++i) p->strides[i] = desc->vertex_buffers[i].stride;
    p->vs_binding_count = vs->binding_count;
    memcpy(p->vs_bindings, vs->bindings, vs->binding_count * sizeof(LnvGpuBindingDecl));
    if (fs != NULL) {
        p->ps_binding_count = fs->binding_count;
        memcpy(p->ps_bindings, fs->bindings, fs->binding_count * sizeof(LnvGpuBindingDecl));
    }

    if (desc->attribute_count != 0) {
        for (i = 0; i < desc->attribute_count; ++i) {
            const LnvGpuVertexAttribute *a = &desc->attributes[i];
            bool instance = desc->vertex_buffers[a->buffer].step == LNV_GPU_STEP_INSTANCE;
            elems[i].SemanticName = "TEXCOORD";
            elems[i].SemanticIndex = a->location;
            elems[i].Format = lnv_d3d_vertex_format_(a->format);
            elems[i].InputSlot = a->buffer;
            elems[i].AlignedByteOffset = a->offset;
            elems[i].InputSlotClass = instance ? D3D11_INPUT_PER_INSTANCE_DATA : D3D11_INPUT_PER_VERTEX_DATA;
            elems[i].InstanceDataStepRate = instance ? 1u : 0u;
        }
        hr = LNV_COM(d->device, CreateInputLayout, elems, desc->attribute_count, vs->bytecode, vs->bytecode_size, &p->layout);
        if (FAILED(hr)) {
            lnv_d3d_pipeline_free_(d, p);
            return lnv_context_fail(d->ctx, hr == E_INVALIDARG ? LNV_ERR_INVALID_ARGUMENT : LNV_ERR_IO,
                                    "D3D11 CreateInputLayout failed (HRESULT 0x%08lX): vertex shader inputs must be "
                                    "TEXCOORD<location> and match the pipeline's attributes", (unsigned long)hr);
        }
    }
    memset(&rd, 0, sizeof(rd));
    rd.FillMode = D3D11_FILL_SOLID;
    rd.CullMode = desc->cull_mode == LNV_GPU_CULL_FRONT  ? D3D11_CULL_FRONT
                : desc->cull_mode == LNV_GPU_CULL_BACK   ? D3D11_CULL_BACK
                                                         : D3D11_CULL_NONE;
    rd.FrontCounterClockwise = desc->front_face == LNV_GPU_FRONT_CCW ? TRUE : FALSE;
    rd.DepthClipEnable = TRUE;
    rd.ScissorEnable = TRUE;
    rd.MultisampleEnable = desc->sample_count > 1u ? TRUE : FALSE;
    if (desc->depth_stencil != NULL) {
        rd.DepthBias = desc->depth_stencil->depth_bias;
        rd.SlopeScaledDepthBias = desc->depth_stencil->depth_bias_slope_scale;
        rd.DepthBiasClamp = desc->depth_stencil->depth_bias_clamp;
    }
    hr = LNV_COM(d->device, CreateRasterizerState, &rd, &p->rasterizer);
    if (SUCCEEDED(hr)) {
        memset(&bd, 0, sizeof(bd));
        bd.IndependentBlendEnable = TRUE;
        for (i = 0; i < desc->color_target_count; ++i) {
            const LnvGpuColorTarget *t = &desc->color_targets[i];
            D3D11_RENDER_TARGET_BLEND_DESC *b = &bd.RenderTarget[i];
            b->BlendEnable = t->blend.enabled ? TRUE : FALSE;
            b->SrcBlend = lnv_d3d_blend_(t->blend.src_color, false);
            b->DestBlend = lnv_d3d_blend_(t->blend.dst_color, false);
            b->BlendOp = lnv_d3d_blend_op_(t->blend.color_op);
            b->SrcBlendAlpha = lnv_d3d_blend_(t->blend.src_alpha, true);
            b->DestBlendAlpha = lnv_d3d_blend_(t->blend.dst_alpha, true);
            b->BlendOpAlpha = lnv_d3d_blend_op_(t->blend.alpha_op);
            b->RenderTargetWriteMask = (UINT8)(t->write_mask == 0                      ? D3D11_COLOR_WRITE_ENABLE_ALL
                                               : (t->write_mask & LNV_GPU_WRITE_NONE) ? 0u
                                                                                      : (t->write_mask & 0xFu));
        }
        hr = LNV_COM(d->device, CreateBlendState, &bd, &p->blend);
    }
    if (SUCCEEDED(hr) && desc->depth_stencil != NULL) {
        const LnvGpuDepthStencilState *ds_in = desc->depth_stencil;
        D3D11_DEPTH_STENCIL_DESC dsd;
        memset(&dsd, 0, sizeof(dsd));
        dsd.DepthEnable = (ds_in->depth_test || ds_in->depth_write) ? TRUE : FALSE;
        dsd.DepthWriteMask = ds_in->depth_write ? D3D11_DEPTH_WRITE_MASK_ALL : D3D11_DEPTH_WRITE_MASK_ZERO;
        dsd.DepthFunc = ds_in->depth_test ? lnv_d3d_compare_(ds_in->depth_compare) : D3D11_COMPARISON_ALWAYS;
        dsd.StencilEnable = ds_in->stencil_test ? TRUE : FALSE;
        dsd.StencilReadMask = ds_in->stencil_read_mask;
        dsd.StencilWriteMask = ds_in->stencil_write_mask;
        dsd.FrontFace.StencilFunc = lnv_d3d_compare_(ds_in->stencil_front.compare);
        dsd.FrontFace.StencilFailOp = lnv_d3d_stencil_op_(ds_in->stencil_front.fail_op);
        dsd.FrontFace.StencilDepthFailOp = lnv_d3d_stencil_op_(ds_in->stencil_front.depth_fail_op);
        dsd.FrontFace.StencilPassOp = lnv_d3d_stencil_op_(ds_in->stencil_front.pass_op);
        dsd.BackFace.StencilFunc = lnv_d3d_compare_(ds_in->stencil_back.compare);
        dsd.BackFace.StencilFailOp = lnv_d3d_stencil_op_(ds_in->stencil_back.fail_op);
        dsd.BackFace.StencilDepthFailOp = lnv_d3d_stencil_op_(ds_in->stencil_back.depth_fail_op);
        dsd.BackFace.StencilPassOp = lnv_d3d_stencil_op_(ds_in->stencil_back.pass_op);
        hr = LNV_COM(d->device, CreateDepthStencilState, &dsd, &p->depth_stencil);
    }
    if (FAILED(hr)) {
        lnv_d3d_pipeline_free_(d, p);
        return lnv_d3d_result_(d, hr, "CreateRasterizerState/CreateBlendState/CreateDepthStencilState");
    }
    *out = LNV_D3D_NATIVE(p);
    return LNV_OK;
}

static void lnv_d3d_pipeline_destroy(void *self, LnvGpuNative n)
{
    lnv_d3d_pipeline_free_(lnv_d3d_(self), LNV_D3D_PTR(LnvD3DPipeline_, n));
}

static LnvResult lnv_d3d_compute_pipeline_create(void *self, const LnvGpuComputePipelineDesc *desc, LnvGpuNative csn,
                                                 LnvGpuNative *out)
{
    LnvD3D11_ *d = lnv_d3d_(self);
    const LnvD3DShader_ *cs = LNV_D3D_PTR(const LnvD3DShader_, csn);
    LnvD3DComputePipeline_ *p;
    LNV_UNUSED(desc);
    p = (LnvD3DComputePipeline_ *)lnv_alloc(d->allocator, sizeof(LnvD3DComputePipeline_), LNV_ALIGNOF(LnvD3DComputePipeline_));
    if (p == NULL) return lnv_context_fail(d->ctx, LNV_ERR_OUT_OF_MEMORY, "D3D11: out of memory");
    memset(p, 0, sizeof(*p));
    p->cs = cs->cs;
    (void)LNV_COM0(p->cs, AddRef);
    p->binding_count = cs->binding_count;
    if (cs->binding_count != 0) memcpy(p->bindings, cs->bindings, cs->binding_count * sizeof(LnvGpuBindingDecl));
    *out = LNV_D3D_NATIVE(p);
    return LNV_OK;
}

static void lnv_d3d_compute_pipeline_destroy(void *self, LnvGpuNative n)
{
    LnvD3D11_ *d = lnv_d3d_(self);
    LnvD3DComputePipeline_ *p = LNV_D3D_PTR(LnvD3DComputePipeline_, n);
    LNV_D3D_RELEASE(p->cs);
    lnv_free(d->allocator, p, sizeof(LnvD3DComputePipeline_), LNV_ALIGNOF(LnvD3DComputePipeline_));
}

static void lnv_d3d_set_debug_name(void *self, LnvGpuObjectType type, LnvGpuNative n, const char *name)
{
    LNV_UNUSED(self);
    switch (type) {
    case LNV_GPU_OBJECT_BUFFER: {
        LnvD3DBuffer_ *b = LNV_D3D_PTR(LnvD3DBuffer_, n);
        lnv_d3d_name_((ID3D11DeviceChild *)b->buffer, name);
        break;
    }
    case LNV_GPU_OBJECT_TEXTURE: {
        LnvD3DTexture_ *t = LNV_D3D_PTR(LnvD3DTexture_, n);
        if (!t->imported) lnv_d3d_name_((ID3D11DeviceChild *)t->texture, name);
        lnv_d3d_name_((ID3D11DeviceChild *)t->srv, name);
        lnv_d3d_name_((ID3D11DeviceChild *)t->rtv, name);
        lnv_d3d_name_((ID3D11DeviceChild *)t->dsv, name);
        lnv_d3d_name_((ID3D11DeviceChild *)t->uav, name);
        break;
    }
    case LNV_GPU_OBJECT_PIPELINE: {
        LnvD3DPipeline_ *p = LNV_D3D_PTR(LnvD3DPipeline_, n);
        lnv_d3d_name_((ID3D11DeviceChild *)p->layout, name);
        break;
    }
    /* Samplers, rasterizer and blend states are not named: the runtime returns one shared object
     * for equal descriptions, and a second, different name on it is a debug-layer warning. Shaders
     * are named at creation; swapchains are DXGI objects. */
    default: break;
    }
}

/* ==== Host state preservation (imported devices) ======================================================= */

static void lnv_d3d_save_state_(LnvD3D11_ *d)
{
    ID3D11DeviceContext *c = d->context;
    LnvD3DSavedState_ *s = &d->saved;
    memset(s, 0, sizeof(*s));
    LNV_COM(c, IAGetInputLayout, &s->layout);
    LNV_COM(c, IAGetPrimitiveTopology, &s->topology);
    LNV_COM(c, IAGetVertexBuffers, 0, LNV_GPU_MAX_VERTEX_BUFFERS, s->vb, s->vb_stride, s->vb_offset);
    LNV_COM(c, IAGetIndexBuffer, &s->ib, &s->ib_format, &s->ib_offset);
    LNV_COM(c, VSGetShader, &s->vs, NULL, NULL);
    LNV_COM(c, PSGetShader, &s->ps, NULL, NULL);
    LNV_COM(c, GSGetShader, &s->gs, NULL, NULL);
    LNV_COM(c, HSGetShader, &s->hs, NULL, NULL);
    LNV_COM(c, DSGetShader, &s->ds, NULL, NULL);
    LNV_COM(d->context1, VSGetConstantBuffers1, 0, LNV_D3D_CB_SLOTS, s->vs_cb, s->vs_cb_first, s->vs_cb_count);
    LNV_COM(d->context1, PSGetConstantBuffers1, 0, LNV_D3D_CB_SLOTS, s->ps_cb, s->ps_cb_first, s->ps_cb_count);
    LNV_COM(c, VSGetShaderResources, 0, LNV_D3D_SRV_SLOTS, s->vs_srv);
    LNV_COM(c, PSGetShaderResources, 0, LNV_D3D_SRV_SLOTS, s->ps_srv);
    LNV_COM(c, VSGetSamplers, 0, LNV_D3D_SAMPLER_SLOTS, s->vs_sampler);
    LNV_COM(c, PSGetSamplers, 0, LNV_D3D_SAMPLER_SLOTS, s->ps_sampler);
    LNV_COM(c, RSGetState, &s->rasterizer);
    s->viewport_count = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
    LNV_COM(c, RSGetViewports, &s->viewport_count, s->viewports);
    s->scissor_count = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
    LNV_COM(c, RSGetScissorRects, &s->scissor_count, s->scissors);
    LNV_COM(c, OMGetBlendState, &s->blend, s->blend_factor, &s->sample_mask);
    LNV_COM(c, OMGetDepthStencilState, &s->depth, &s->stencil_ref);
    LNV_COM(c, OMGetRenderTargets, D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, s->rtv, &s->dsv);
    /* Lunivect never uses these stages: make sure host shaders there do not run on our draws. */
    LNV_COM(c, GSSetShader, NULL, NULL, 0);
    LNV_COM(c, HSSetShader, NULL, NULL, 0);
    LNV_COM(c, DSSetShader, NULL, NULL, 0);
}

static void lnv_d3d_release_saved_(LnvD3DSavedState_ *s)
{
    uint32_t i;
    LNV_D3D_RELEASE(s->layout);
    for (i = 0; i < LNV_GPU_MAX_VERTEX_BUFFERS; ++i) LNV_D3D_RELEASE(s->vb[i]);
    LNV_D3D_RELEASE(s->ib);
    LNV_D3D_RELEASE(s->vs);
    LNV_D3D_RELEASE(s->ps);
    LNV_D3D_RELEASE(s->gs);
    LNV_D3D_RELEASE(s->hs);
    LNV_D3D_RELEASE(s->ds);
    for (i = 0; i < LNV_D3D_CB_SLOTS; ++i) {
        LNV_D3D_RELEASE(s->vs_cb[i]);
        LNV_D3D_RELEASE(s->ps_cb[i]);
    }
    for (i = 0; i < LNV_D3D_SRV_SLOTS; ++i) {
        LNV_D3D_RELEASE(s->vs_srv[i]);
        LNV_D3D_RELEASE(s->ps_srv[i]);
    }
    for (i = 0; i < LNV_D3D_SAMPLER_SLOTS; ++i) {
        LNV_D3D_RELEASE(s->vs_sampler[i]);
        LNV_D3D_RELEASE(s->ps_sampler[i]);
    }
    LNV_D3D_RELEASE(s->rasterizer);
    LNV_D3D_RELEASE(s->blend);
    LNV_D3D_RELEASE(s->depth);
    for (i = 0; i < D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT; ++i) LNV_D3D_RELEASE(s->rtv[i]);
    LNV_D3D_RELEASE(s->dsv);
}

static void lnv_d3d_restore_state_(LnvD3D11_ *d)
{
    ID3D11DeviceContext *c = d->context;
    LnvD3DSavedState_ *s = &d->saved;
    LNV_COM(c, IASetInputLayout, s->layout);
    LNV_COM(c, IASetPrimitiveTopology, s->topology);
    LNV_COM(c, IASetVertexBuffers, 0, LNV_GPU_MAX_VERTEX_BUFFERS, s->vb, s->vb_stride, s->vb_offset);
    LNV_COM(c, IASetIndexBuffer, s->ib, s->ib_format, s->ib_offset);
    LNV_COM(c, VSSetShader, s->vs, NULL, 0);
    LNV_COM(c, PSSetShader, s->ps, NULL, 0);
    LNV_COM(c, GSSetShader, s->gs, NULL, 0);
    LNV_COM(c, HSSetShader, s->hs, NULL, 0);
    LNV_COM(c, DSSetShader, s->ds, NULL, 0);
    LNV_COM(d->context1, VSSetConstantBuffers1, 0, LNV_D3D_CB_SLOTS, s->vs_cb, s->vs_cb_first, s->vs_cb_count);
    LNV_COM(d->context1, PSSetConstantBuffers1, 0, LNV_D3D_CB_SLOTS, s->ps_cb, s->ps_cb_first, s->ps_cb_count);
    /* Render targets first: a host SRV may alias one of our render targets of the last pass. */
    LNV_COM(c, OMSetRenderTargets, D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, s->rtv, s->dsv);
    LNV_COM(c, VSSetShaderResources, 0, LNV_D3D_SRV_SLOTS, s->vs_srv);
    LNV_COM(c, PSSetShaderResources, 0, LNV_D3D_SRV_SLOTS, s->ps_srv);
    LNV_COM(c, VSSetSamplers, 0, LNV_D3D_SAMPLER_SLOTS, s->vs_sampler);
    LNV_COM(c, PSSetSamplers, 0, LNV_D3D_SAMPLER_SLOTS, s->ps_sampler);
    LNV_COM(c, RSSetState, s->rasterizer);
    LNV_COM(c, RSSetViewports, s->viewport_count, s->viewports);
    LNV_COM(c, RSSetScissorRects, s->scissor_count, s->scissors);
    LNV_COM(c, OMSetBlendState, s->blend, s->blend_factor, s->sample_mask);
    LNV_COM(c, OMSetDepthStencilState, s->depth, s->stencil_ref);
    lnv_d3d_release_saved_(s);
}

/* ==== Execution ========================================================================================= */

static void lnv_d3d_reset_caches_(LnvD3D11_ *d)
{
    memset(&d->vs_cache, 0, sizeof(d->vs_cache));
    memset(&d->ps_cache, 0, sizeof(d->ps_cache));
}

/* Unbind every shader resource view we set, so a texture can become a render target without
 * the runtime force-unbinding it (and the debug layer warning about it). */
static void lnv_d3d_unbind_srvs_(LnvD3D11_ *d)
{
    static ID3D11ShaderResourceView *const nulls[LNV_D3D_SRV_SLOTS] = {NULL};
    UINT i, top = 0;
    for (i = 0; i < LNV_D3D_SRV_SLOTS; ++i) {
        if (d->vs_cache.srv[i] != NULL || d->ps_cache.srv[i] != NULL) top = i + 1u;
    }
    if (top == 0) return;
    LNV_COM(d->context, VSSetShaderResources, 0, top, nulls);
    LNV_COM(d->context, PSSetShaderResources, 0, top, nulls);
    memset(d->vs_cache.srv, 0, sizeof(d->vs_cache.srv));
    memset(d->ps_cache.srv, 0, sizeof(d->ps_cache.srv));
}

static void lnv_d3d_release_temp_views_(LnvD3D11_ *d)
{
    uint32_t i;
    for (i = 0; i < d->temp_view_count; ++i) LNV_D3D_RELEASE(d->temp_views[i]);
    d->temp_view_count = 0u;
}

static LnvResult lnv_d3d_track_temp_view_(LnvD3D11_ *d, ID3D11View *v)
{
    if (d->temp_view_count >= 64u) {
        LNV_D3D_RELEASE(v);
        return lnv_context_fail(d->ctx, LNV_ERR_LIMIT_EXCEEDED, "D3D11: too many sub-range views in one execute");
    }
    d->temp_views[d->temp_view_count++] = v;
    return LNV_OK;
}

static LnvResult lnv_d3d_get_buf_srv_(LnvD3D11_ *d, LnvD3DBuffer_ *buf, uint64_t offset, uint64_t range,
                                      ID3D11ShaderResourceView **out)
{
    D3D11_SHADER_RESOURCE_VIEW_DESC sd;
    HRESULT hr;
    if (offset == 0u && range == buf->size && buf->srv != NULL) {
        *out = buf->srv;
        return LNV_OK;
    }
    memset(&sd, 0, sizeof(sd));
    sd.Format = DXGI_FORMAT_R32_TYPELESS;
    sd.ViewDimension = D3D11_SRV_DIMENSION_BUFFEREX;
    sd.BufferEx.FirstElement = (UINT)(offset / 4u);
    sd.BufferEx.NumElements = (UINT)(range / 4u);
    sd.BufferEx.Flags = D3D11_BUFFEREX_SRV_FLAG_RAW;
    hr = LNV_COM(d->device, CreateShaderResourceView, (ID3D11Resource *)buf->buffer, &sd, out);
    if (FAILED(hr)) return lnv_d3d_result_(d, hr, "CreateShaderResourceView (buffer range)");
    return lnv_d3d_track_temp_view_(d, (ID3D11View *)*out);
}

static LnvResult lnv_d3d_get_buf_uav_(LnvD3D11_ *d, LnvD3DBuffer_ *buf, uint64_t offset, uint64_t range,
                                      ID3D11UnorderedAccessView **out)
{
    D3D11_UNORDERED_ACCESS_VIEW_DESC ud;
    HRESULT hr;
    if (offset == 0u && range == buf->size && buf->uav != NULL) {
        *out = buf->uav;
        return LNV_OK;
    }
    memset(&ud, 0, sizeof(ud));
    ud.Format = DXGI_FORMAT_R32_TYPELESS;
    ud.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
    ud.Buffer.FirstElement = (UINT)(offset / 4u);
    ud.Buffer.NumElements = (UINT)(range / 4u);
    ud.Buffer.Flags = D3D11_BUFFER_UAV_FLAG_RAW;
    hr = LNV_COM(d->device, CreateUnorderedAccessView, (ID3D11Resource *)buf->buffer, &ud, out);
    if (FAILED(hr)) return lnv_d3d_result_(d, hr, "CreateUnorderedAccessView (buffer range)");
    return lnv_d3d_track_temp_view_(d, (ID3D11View *)*out);
}

static void lnv_d3d_unbind_cs_(LnvD3D11_ *d)
{
    static ID3D11UnorderedAccessView *const null_uavs[LNV_GPU_MAX_STORAGE_SLOTS] = {NULL};
    static ID3D11ShaderResourceView *const null_srvs[LNV_D3D_SRV_SLOTS] = {NULL};
    LNV_COM(d->context, CSSetUnorderedAccessViews, 0, LNV_GPU_MAX_STORAGE_SLOTS, null_uavs, NULL);
    LNV_COM(d->context, CSSetShaderResources, 0, LNV_D3D_SRV_SLOTS, null_srvs);
}

static LnvResult lnv_d3d_before_dispatch_(LnvD3D11_ *d)
{
    const LnvD3DComputePipeline_ *p = d->compute_pipeline;
    ID3D11UnorderedAccessView *uavs[LNV_GPU_MAX_STORAGE_SLOTS];
    uint32_t i, uav_hi = 0u;
    memset(uavs, 0, sizeof(uavs));
    lnv_d3d_unbind_cs_(d);
    for (i = 0; i < p->binding_count; ++i) {
        const LnvGpuBindingDecl *b = &p->bindings[i];
        const LnvD3DGroup_ *g = &d->groups[b->group];
        LnvGpuNative obj = g->object[b->binding];
        UINT slot = b->slot;
        if (b->kind == LNV_GPU_BINDING_UNIFORM_BUFFER) {
            LnvD3DBuffer_ *buf = LNV_D3D_PTR(LnvD3DBuffer_, obj);
            ID3D11Buffer *cb = buf->buffer;
            UINT first = (UINT)(g->offset[b->binding] / 16u);
            UINT num = (UINT)(((g->range[b->binding] + 255u) & ~(uint64_t)255u) / 16u);
            if (buf->kind == LNV_D3D_BUFFER_UPLOAD) {
                LnvResult r = lnv_d3d_upload_twin_(d, buf, true, &cb);
                if (r != LNV_OK) return r;
            }
            LNV_COM(d->context1, CSSetConstantBuffers1, slot, 1, &cb, &first, &num);
        } else if (b->kind == LNV_GPU_BINDING_TEXTURE || b->kind == LNV_GPU_BINDING_TEXTURE_ARRAY ||
                   b->kind == LNV_GPU_BINDING_TEXTURE_CUBE || b->kind == LNV_GPU_BINDING_TEXTURE_CUBE_ARRAY) {
            ID3D11ShaderResourceView *srv = LNV_D3D_PTR(LnvD3DTexture_, obj)->srv;
            LNV_COM(d->context, CSSetShaderResources, slot, 1, &srv);
        } else if (b->kind == LNV_GPU_BINDING_STORAGE_BUFFER_RO) {
            ID3D11ShaderResourceView *srv = NULL;
            LnvResult r = lnv_d3d_get_buf_srv_(d, LNV_D3D_PTR(LnvD3DBuffer_, obj), g->offset[b->binding],
                                               g->range[b->binding], &srv);
            if (r != LNV_OK) return r;
            LNV_COM(d->context, CSSetShaderResources, slot, 1, &srv);
        } else if (b->kind == LNV_GPU_BINDING_SAMPLER) {
            ID3D11SamplerState *s = LNV_D3D_PTR(ID3D11SamplerState, obj);
            LNV_COM(d->context, CSSetSamplers, slot, 1, &s);
        } else if (b->kind == LNV_GPU_BINDING_STORAGE_BUFFER_RW) {
            ID3D11UnorderedAccessView *uav = NULL;
            LnvResult r = lnv_d3d_get_buf_uav_(d, LNV_D3D_PTR(LnvD3DBuffer_, obj), g->offset[b->binding],
                                               g->range[b->binding], &uav);
            if (r != LNV_OK) return r;
            uavs[slot] = uav;
            if (slot + 1u > uav_hi) uav_hi = slot + 1u;
        } else if (b->kind == LNV_GPU_BINDING_STORAGE_TEXTURE || b->kind == LNV_GPU_BINDING_STORAGE_TEXTURE_ARRAY) {
            const LnvD3DTexture_ *tex = LNV_D3D_PTR(const LnvD3DTexture_, obj);
            uint32_t mip = g->mip_level[b->binding];
            uint32_t layer = g->array_layer[b->binding];
            bool full_arr = (b->kind == LNV_GPU_BINDING_STORAGE_TEXTURE_ARRAY);
            ID3D11UnorderedAccessView *uav = NULL;
            if (mip == 0u && layer == 0u && tex->uav != NULL) {
                uav = tex->uav;
            } else {
                HRESULT hr = lnv_d3d_create_uav_slice_(d, tex, mip, layer, full_arr, &uav);
                if (FAILED(hr)) return lnv_d3d_result_(d, hr, "CreateUnorderedAccessView (texture slice)");
                {
                    LnvResult r = lnv_d3d_track_temp_view_(d, (ID3D11View *)uav);
                    if (r != LNV_OK) return r;
                }
            }
            uavs[slot] = uav;
            if (slot + 1u > uav_hi) uav_hi = slot + 1u;
        }
    }
    if (uav_hi != 0u) {
        LNV_COM(d->context, CSSetUnorderedAccessViews, 0, uav_hi, uavs, NULL);
    }
    return LNV_OK;
}

static LnvResult lnv_d3d_apply_bindings_(LnvD3D11_ *d, const LnvGpuBindingDecl *decls, uint32_t count, bool vertex_stage)
{
    LnvD3DStageCache_ *cache = vertex_stage ? &d->vs_cache : &d->ps_cache;
    uint32_t i;
    for (i = 0; i < count; ++i) {
        const LnvGpuBindingDecl *b = &decls[i];
        const LnvD3DGroup_ *g = &d->groups[b->group];
        LnvGpuNative obj = g->object[b->binding];
        UINT slot = b->slot;
        if (b->kind == LNV_GPU_BINDING_UNIFORM_BUFFER) {
            LnvD3DBuffer_ *buf = LNV_D3D_PTR(LnvD3DBuffer_, obj);
            ID3D11Buffer *cb = buf->buffer;
            UINT first = (UINT)(g->offset[b->binding] / 16u);
            UINT num = (UINT)(((g->range[b->binding] + 255u) & ~(uint64_t)255u) / 16u);
            if (buf->kind == LNV_D3D_BUFFER_UPLOAD) {
                LnvResult r = lnv_d3d_upload_twin_(d, buf, true, &cb);
                if (r != LNV_OK) return r;
            }
            if (cache->cb[slot] != cb || cache->cb_first[slot] != first || cache->cb_count[slot] != num) {
                if (vertex_stage) LNV_COM(d->context1, VSSetConstantBuffers1, slot, 1, &cb, &first, &num);
                else LNV_COM(d->context1, PSSetConstantBuffers1, slot, 1, &cb, &first, &num);
                cache->cb[slot] = cb;
                cache->cb_first[slot] = first;
                cache->cb_count[slot] = num;
            }
        } else if (b->kind == LNV_GPU_BINDING_TEXTURE || b->kind == LNV_GPU_BINDING_TEXTURE_ARRAY ||
                   b->kind == LNV_GPU_BINDING_TEXTURE_CUBE || b->kind == LNV_GPU_BINDING_TEXTURE_CUBE_ARRAY) {
            ID3D11ShaderResourceView *srv = LNV_D3D_PTR(LnvD3DTexture_, obj)->srv;
            if (cache->srv[slot] != srv) {
                if (vertex_stage) LNV_COM(d->context, VSSetShaderResources, slot, 1, &srv);
                else LNV_COM(d->context, PSSetShaderResources, slot, 1, &srv);
                cache->srv[slot] = srv;
            }
        } else if (b->kind == LNV_GPU_BINDING_STORAGE_BUFFER_RO) {
            ID3D11ShaderResourceView *srv = NULL;
            LnvResult r = lnv_d3d_get_buf_srv_(d, LNV_D3D_PTR(LnvD3DBuffer_, obj), g->offset[b->binding],
                                               g->range[b->binding], &srv);
            if (r != LNV_OK) return r;
            if (cache->srv[slot] != srv) {
                if (vertex_stage) LNV_COM(d->context, VSSetShaderResources, slot, 1, &srv);
                else LNV_COM(d->context, PSSetShaderResources, slot, 1, &srv);
                cache->srv[slot] = srv;
            }
        } else {
            ID3D11SamplerState *s = LNV_D3D_PTR(ID3D11SamplerState, obj);
            if (cache->sampler[slot] != s) {
                if (vertex_stage) LNV_COM(d->context, VSSetSamplers, slot, 1, &s);
                else LNV_COM(d->context, PSSetSamplers, slot, 1, &s);
                cache->sampler[slot] = s;
            }
        }
    }
    return LNV_OK;
}

static LnvResult lnv_d3d_before_draw_(LnvD3D11_ *d)
{
    const LnvD3DPipeline_ *p = d->pipeline;
    LnvResult r;
    if (d->vb_dirty && p->vb_count != 0) {
        ID3D11Buffer *bufs[LNV_GPU_MAX_VERTEX_BUFFERS];
        uint32_t i;
        for (i = 0; i < p->vb_count; ++i) {
            LnvD3DBuffer_ *b = d->vb[i];
            if (b->kind == LNV_D3D_BUFFER_UPLOAD) {
                r = lnv_d3d_upload_twin_(d, b, false, &bufs[i]);
                if (r != LNV_OK) return r;
            } else {
                bufs[i] = b->buffer;
            }
        }
        LNV_COM(d->context, IASetVertexBuffers, 0, p->vb_count, bufs, p->strides, d->vb_offset);
        d->vb_dirty = false;
    } else if (p->vb_count != 0) {
        uint32_t i;   /* new data may have been flushed into an upload buffer since it was bound */
        for (i = 0; i < p->vb_count; ++i) {
            if (d->vb[i]->kind == LNV_D3D_BUFFER_UPLOAD) {
                ID3D11Buffer *tmp = NULL;
                r = lnv_d3d_upload_twin_(d, d->vb[i], false, &tmp);
                if (r != LNV_OK) return r;
            }
        }
    }
    r = lnv_d3d_apply_bindings_(d, p->vs_bindings, p->vs_binding_count, true);
    if (r != LNV_OK) return r;
    return lnv_d3d_apply_bindings_(d, p->ps_bindings, p->ps_binding_count, false);
}

static void lnv_d3d_release_pass_views_(LnvD3D11_ *d)
{
    uint32_t i;
    for (i = 0; i < LNV_GPU_MAX_COLOR_TARGETS; ++i) {
        if (d->pass_rtv_temp[i]) LNV_D3D_RELEASE(d->pass_rtvs[i]);
        d->pass_rtvs[i] = NULL;
        d->pass_rtv_temp[i] = false;
    }
    if (d->pass_dsv_temp) LNV_D3D_RELEASE(d->pass_dsv);
    d->pass_dsv = NULL;
    d->pass_dsv_temp = false;
}

static LnvResult lnv_d3d_begin_pass_(LnvD3D11_ *d, const LnvGpuCmd *c)
{
    D3D11_VIEWPORT vp;
    D3D11_RECT sc;
    uint32_t i, n = c->u.begin_pass.count;
    HRESULT hr = S_OK;
    lnv_d3d_unbind_srvs_(d);
    lnv_d3d_release_pass_views_(d);
    for (i = 0; i < n; ++i) {
        const LnvGpuPassAttachment *a = &c->u.begin_pass.attachments[i];
        const LnvD3DTexture_ *t = LNV_D3D_PTR(const LnvD3DTexture_, a->texture);
        if (a->mip_level == 0 && a->array_layer == 0 && t->rtv != NULL) {
            d->pass_rtvs[i] = t->rtv;
            d->pass_rtv_temp[i] = false;
        } else {
            hr = lnv_d3d_create_rtv_slice_(d, t, lnv_d3d_format_(t->format), a->mip_level, a->array_layer, &d->pass_rtvs[i]);
            if (FAILED(hr)) {
                lnv_d3d_release_pass_views_(d);
                return lnv_d3d_result_(d, hr, "CreateRenderTargetView (slice)");
            }
            d->pass_rtv_temp[i] = true;
        }
    }
    if (c->u.begin_pass.depth != NULL) {
        const LnvGpuPassDepthAttachment *da = c->u.begin_pass.depth;
        const LnvD3DTexture_ *dt = LNV_D3D_PTR(const LnvD3DTexture_, da->texture);
        if (da->mip_level == 0 && da->array_layer == 0 && !da->depth_read_only && dt->dsv != NULL) {
            d->pass_dsv = dt->dsv;
            d->pass_dsv_temp = false;
        } else {
            hr = lnv_d3d_create_dsv_slice_(d, dt, da->mip_level, da->array_layer, da->depth_read_only, &d->pass_dsv);
            if (FAILED(hr)) {
                lnv_d3d_release_pass_views_(d);
                return lnv_d3d_result_(d, hr, "CreateDepthStencilView (slice)");
            }
            d->pass_dsv_temp = true;
        }
    }
    LNV_COM(d->context, OMSetRenderTargets, n, n != 0 ? d->pass_rtvs : NULL, d->pass_dsv);
    d->pass_rt_count = n;
    d->pass_stencil_ref = 0u;
    for (i = 0; i < n; ++i) {
        const LnvGpuPassAttachment *a = &c->u.begin_pass.attachments[i];
        if (a->load == LNV_GPU_LOAD_CLEAR) LNV_COM(d->context, ClearRenderTargetView, d->pass_rtvs[i], a->clear);
        else if (a->load == LNV_GPU_LOAD_DONT_CARE) LNV_COM(d->context1, DiscardView, (ID3D11View *)d->pass_rtvs[i]);
    }
    if (c->u.begin_pass.depth != NULL) {
        const LnvGpuPassDepthAttachment *da = c->u.begin_pass.depth;
        UINT clear_flags = 0u;
        bool has_stencil = lnv_gpu_format_has_stencil_(da->format);
        if (da->depth_load == LNV_GPU_LOAD_CLEAR) clear_flags |= D3D11_CLEAR_DEPTH;
        if (has_stencil && da->stencil_load == LNV_GPU_LOAD_CLEAR) clear_flags |= D3D11_CLEAR_STENCIL;
        if (clear_flags != 0u) {
            LNV_COM(d->context, ClearDepthStencilView, d->pass_dsv, clear_flags, da->clear_depth, (UINT8)da->clear_stencil);
        } else if (da->depth_load == LNV_GPU_LOAD_DONT_CARE &&
                   (!has_stencil || da->stencil_load == LNV_GPU_LOAD_DONT_CARE) && !da->depth_read_only) {
            LNV_COM(d->context1, DiscardView, (ID3D11View *)d->pass_dsv);
        }
    }
    vp.TopLeftX = 0.0f;
    vp.TopLeftY = 0.0f;
    vp.Width = (FLOAT)c->u.begin_pass.width;
    vp.Height = (FLOAT)c->u.begin_pass.height;
    vp.MinDepth = 0.0f;
    vp.MaxDepth = 1.0f;
    LNV_COM(d->context, RSSetViewports, 1, &vp);
    sc.left = 0;
    sc.top = 0;
    sc.right = (LONG)c->u.begin_pass.width;
    sc.bottom = (LONG)c->u.begin_pass.height;
    LNV_COM(d->context, RSSetScissorRects, 1, &sc);
    d->pipeline = NULL;
    memset(d->vb, 0, sizeof(d->vb));
    d->vb_dirty = true;
    memset(d->groups, 0, sizeof(d->groups));
    return LNV_OK;
}

static void lnv_d3d_end_pass_(LnvD3D11_ *d, const LnvGpuCmd *begin)
{
    uint32_t i;
    LNV_COM(d->context, OMSetRenderTargets, 0, NULL, NULL);
    if (begin != NULL) {
        for (i = 0; i < begin->u.begin_pass.count; ++i) {
            const LnvGpuPassAttachment *a = &begin->u.begin_pass.attachments[i];
            if (a->resolve_texture != 0) {
                const LnvD3DTexture_ *src = LNV_D3D_PTR(const LnvD3DTexture_, a->texture);
                const LnvD3DTexture_ *res = LNV_D3D_PTR(const LnvD3DTexture_, a->resolve_texture);
                UINT src_sub = a->mip_level + a->array_layer * src->mips;
                UINT dst_sub = a->resolve_mip + a->resolve_layer * res->mips;
                LNV_COM(d->context, ResolveSubresource, (ID3D11Resource *)res->texture, dst_sub,
                        (ID3D11Resource *)src->texture, src_sub, lnv_d3d_format_(a->format));
            }
            if (a->store == LNV_GPU_STORE_DONT_CARE && d->pass_rtvs[i] != NULL) {
                LNV_COM(d->context1, DiscardView, (ID3D11View *)d->pass_rtvs[i]);
            }
        }
        if (begin->u.begin_pass.depth != NULL && d->pass_dsv != NULL && !begin->u.begin_pass.depth->depth_read_only &&
            begin->u.begin_pass.depth->depth_store == LNV_GPU_STORE_DONT_CARE &&
            (!lnv_gpu_format_has_stencil_(begin->u.begin_pass.depth->format) ||
             begin->u.begin_pass.depth->stencil_store == LNV_GPU_STORE_DONT_CARE)) {
            LNV_COM(d->context1, DiscardView, (ID3D11View *)d->pass_dsv);
        }
    }
    lnv_d3d_release_pass_views_(d);
    d->pass_rt_count = 0;
}

static void lnv_d3d_poll_(LnvD3D11_ *d, UINT flags);

static LnvResult lnv_d3d_copy_to_readback_(LnvD3D11_ *d, uint64_t frame, const LnvGpuCmd *c)
{
    LnvD3DBuffer_ *dst;
    LnvD3DPendingRead_ p;
    HRESULT hr;
    memset(&p, 0, sizeof(p));
    p.frame = frame;
    dst = (c->type == LNV_GPU_CMD_COPY_BUFFER) ? LNV_D3D_PTR(LnvD3DBuffer_, c->u.copy_buffer.dst)
                                               : LNV_D3D_PTR(LnvD3DBuffer_, c->u.copy_texture.buffer);
    /* Drain already-completed staging entries so repeated copies without buffer_read stay bounded (KI-157). */
    if (dst->pending_count != 0 && !d->imported) {
        lnv_d3d_poll_(d, D3D11_ASYNC_GETDATA_DONOTFLUSH);
        if (d->completed != 0) {
            LnvResult dr = lnv_d3d_drain_pending_(d, dst, d->completed);
            if (dr != LNV_OK) return dr;
        }
    }
    if (c->type == LNV_GPU_CMD_COPY_BUFFER) {
        LnvD3DBuffer_ *src = LNV_D3D_PTR(LnvD3DBuffer_, c->u.copy_buffer.src);
        D3D11_BUFFER_DESC bd;
        D3D11_BOX box;
        if (src->kind == LNV_D3D_BUFFER_UPLOAD) {
            if (dst->pending_count == 0) {   /* no earlier GPU copies pending: direct CPU copy */
                memcpy(dst->cpu + c->u.copy_buffer.dst_offset, src->cpu + c->u.copy_buffer.src_offset,
                       (size_t)c->u.copy_buffer.size);
                return LNV_OK;
            }
            /* Preserve submission order behind earlier pending GPU->READBACK copies (KI-157). */
            p.cpu_copy_size = (size_t)c->u.copy_buffer.size;
            p.cpu_copy = (unsigned char *)lnv_d3d_alloc_(d, p.cpu_copy_size);
            if (p.cpu_copy == NULL) {
                return lnv_context_fail(d->ctx, LNV_ERR_OUT_OF_MEMORY, "D3D11: out of memory");
            }
            memcpy(p.cpu_copy, src->cpu + c->u.copy_buffer.src_offset, p.cpu_copy_size);
            p.dst_offset = c->u.copy_buffer.dst_offset;
            if (lnv_d3d_add_pending_(d, dst, &p) != LNV_OK) {
                lnv_d3d_pending_release_(d, &p);
                return lnv_context_fail(d->ctx, LNV_ERR_OUT_OF_MEMORY, "D3D11: out of memory");
            }
            return LNV_OK;
        }
        memset(&bd, 0, sizeof(bd));
        bd.ByteWidth = (UINT)c->u.copy_buffer.size;
        bd.Usage = D3D11_USAGE_STAGING;
        bd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        hr = LNV_COM(d->device, CreateBuffer, &bd, NULL, (ID3D11Buffer **)&p.staging);
        if (FAILED(hr)) return lnv_d3d_result_(d, hr, "CreateBuffer (readback staging)");
        box.left = (UINT)c->u.copy_buffer.src_offset;
        box.right = (UINT)(c->u.copy_buffer.src_offset + c->u.copy_buffer.size);
        box.top = 0;
        box.bottom = 1;
        box.front = 0;
        box.back = 1;
        LNV_COM(d->context, CopySubresourceRegion, p.staging, 0, 0, 0, 0, (ID3D11Resource *)src->buffer, 0, &box);
        p.is_texture = false;
        p.dst_offset = c->u.copy_buffer.dst_offset;
        p.row_bytes = (uint32_t)c->u.copy_buffer.size;
    } else {
        const LnvD3DTexture_ *tex = LNV_D3D_PTR(const LnvD3DTexture_, c->u.copy_texture.texture);
        const LnvGpuTextureRegion *r = &c->u.copy_texture.region;
        const LnvGpuFormatInfo *info = lnv_gpu_format_info(c->u.copy_texture.format);
        D3D11_TEXTURE2D_DESC td;
        D3D11_BOX box;
        if (info == NULL) return LNV_ERR_INVALID_DATA;
        memset(&td, 0, sizeof(td));
        td.Width = r->width;
        td.Height = r->height;
        td.MipLevels = 1;
        td.ArraySize = 1;
        td.Format = lnv_d3d_format_(c->u.copy_texture.format);
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_STAGING;
        td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        hr = LNV_COM(d->device, CreateTexture2D, &td, NULL, (ID3D11Texture2D **)&p.staging);
        if (FAILED(hr)) return lnv_d3d_result_(d, hr, "CreateTexture2D (readback staging)");
        box.left = r->x;
        box.right = r->x + r->width;
        box.top = r->y;
        box.bottom = r->y + r->height;
        box.front = 0;
        box.back = 1;
        LNV_COM(d->context, CopySubresourceRegion, p.staging, 0, 0, 0, 0, (ID3D11Resource *)tex->texture,
                r->mip + r->layer * tex->mips, &box);
        p.is_texture = true;
        p.dst_offset = c->u.copy_texture.buffer_offset;
        p.row_pitch = c->u.copy_texture.row_pitch;
        p.row_bytes = r->width * info->bytes_per_pixel;
        p.rows = r->height;
    }
    if (lnv_d3d_add_pending_(d, dst, &p) != LNV_OK) {
        lnv_d3d_pending_release_(d, &p);
        return lnv_context_fail(d->ctx, LNV_ERR_OUT_OF_MEMORY, "D3D11: out of memory");
    }
    return LNV_OK;
}

static LnvResult lnv_d3d_execute(void *self, uint64_t frame, const LnvGpuCmd *cmds, size_t count)
{
    LnvD3D11_ *d = lnv_d3d_(self);
    const LnvGpuCmd *pass = NULL;
    LnvResult r = LNV_OK;
    size_t i;
    if (count == 0) return LNV_OK;
    if (lnv_d3d_removed_(d)) {
        return lnv_context_fail(d->ctx, LNV_ERR_DEVICE_LOST, "D3D11: the device was removed");
    }
    if (d->preserve_state) lnv_d3d_save_state_(d);
    /* Our cache must describe what is really bound: on an imported context the host changed it. */
    if (d->imported) lnv_d3d_reset_caches_(d);
    for (i = 0; i < count && r == LNV_OK; ++i) {
        const LnvGpuCmd *c = &cmds[i];
        switch (c->type) {
        case LNV_GPU_CMD_BEGIN_PASS:
            r = lnv_d3d_begin_pass_(d, c);
            if (r == LNV_OK) pass = c;
            break;
        case LNV_GPU_CMD_END_PASS:
            lnv_d3d_end_pass_(d, pass);
            pass = NULL;
            break;
        case LNV_GPU_CMD_SET_PIPELINE: {
            const LnvD3DPipeline_ *p = LNV_D3D_PTR(const LnvD3DPipeline_, c->u.set_pipeline.pipeline);
            static const FLOAT factor[4] = {0.0f, 0.0f, 0.0f, 0.0f};
            LNV_COM(d->context, IASetInputLayout, p->layout);
            LNV_COM(d->context, IASetPrimitiveTopology, p->topology);
            LNV_COM(d->context, VSSetShader, p->vs, NULL, 0);
            LNV_COM(d->context, PSSetShader, p->ps, NULL, 0);
            LNV_COM(d->context, RSSetState, p->rasterizer);
            LNV_COM(d->context, OMSetBlendState, p->blend, factor, 0xFFFFFFFFu);
            LNV_COM(d->context, OMSetDepthStencilState, p->depth_stencil != NULL ? p->depth_stencil : d->no_depth,
                    d->pass_stencil_ref);
            d->pipeline = p;
            d->vb_dirty = true;   /* strides come from the pipeline */
            break;
        }
        case LNV_GPU_CMD_SET_STENCIL_REF:
            d->pass_stencil_ref = c->u.stencil_ref.reference & 0xFFu;
            if (d->pipeline != NULL) {
                LNV_COM(d->context, OMSetDepthStencilState,
                        d->pipeline->depth_stencil != NULL ? d->pipeline->depth_stencil : d->no_depth, d->pass_stencil_ref);
            }
            break;
        case LNV_GPU_CMD_SET_VIEWPORT: {
            D3D11_VIEWPORT vp;
            vp.TopLeftX = c->u.viewport.x;
            vp.TopLeftY = c->u.viewport.y;
            vp.Width = c->u.viewport.width;
            vp.Height = c->u.viewport.height;
            vp.MinDepth = c->u.viewport.min_depth;
            vp.MaxDepth = c->u.viewport.max_depth;
            LNV_COM(d->context, RSSetViewports, 1, &vp);
            break;
        }
        case LNV_GPU_CMD_SET_SCISSOR: {
            D3D11_RECT sc;
            sc.left = (LONG)c->u.scissor.x;
            sc.top = (LONG)c->u.scissor.y;
            sc.right = (LONG)(c->u.scissor.x + c->u.scissor.width);
            sc.bottom = (LONG)(c->u.scissor.y + c->u.scissor.height);
            LNV_COM(d->context, RSSetScissorRects, 1, &sc);
            break;
        }
        case LNV_GPU_CMD_SET_VERTEX_BUFFER:
            d->vb[c->u.vertex_buffer.slot] = LNV_D3D_PTR(LnvD3DBuffer_, c->u.vertex_buffer.buffer);
            d->vb_offset[c->u.vertex_buffer.slot] = (UINT)c->u.vertex_buffer.offset;
            d->vb_dirty = true;
            break;
        case LNV_GPU_CMD_SET_INDEX_BUFFER: {
            LnvD3DBuffer_ *b = LNV_D3D_PTR(LnvD3DBuffer_, c->u.index_buffer.buffer);
            ID3D11Buffer *ib = b->buffer;
            if (b->kind == LNV_D3D_BUFFER_UPLOAD) {
                r = lnv_d3d_upload_twin_(d, b, false, &ib);
                if (r != LNV_OK) break;
            }
            LNV_COM(d->context, IASetIndexBuffer, ib,
                    c->u.index_buffer.format == LNV_GPU_INDEX_U16 ? DXGI_FORMAT_R16_UINT : DXGI_FORMAT_R32_UINT,
                    (UINT)c->u.index_buffer.offset);
            break;
        }
        case LNV_GPU_CMD_SET_BIND_GROUP: {
            LnvD3DGroup_ *g = &d->groups[c->u.bind_group.group];
            uint32_t k;
            memset(g, 0, sizeof(*g));
            for (k = 0; k < c->u.bind_group.count; ++k) {
                const LnvGpuResolvedBinding *b = &c->u.bind_group.bindings[k];
                g->kind[b->binding] = b->kind;
                g->object[b->binding] = b->object;
                g->offset[b->binding] = b->offset;
                g->range[b->binding] = b->range;
                g->mip_level[b->binding] = b->mip_level;
                g->array_layer[b->binding] = b->array_layer;
            }
            break;
        }
        case LNV_GPU_CMD_DRAW:
            r = lnv_d3d_before_draw_(d);
            if (r != LNV_OK) break;
            if (c->u.draw.instance_count == 1u && c->u.draw.first_instance == 0) {
                LNV_COM(d->context, Draw, c->u.draw.vertex_count, c->u.draw.first_vertex);
            } else {
                LNV_COM(d->context, DrawInstanced, c->u.draw.vertex_count, c->u.draw.instance_count, c->u.draw.first_vertex,
                        c->u.draw.first_instance);
            }
            break;
        case LNV_GPU_CMD_DRAW_INDEXED:
            r = lnv_d3d_before_draw_(d);
            if (r != LNV_OK) break;
            if (c->u.draw_indexed.instance_count == 1u && c->u.draw_indexed.first_instance == 0) {
                LNV_COM(d->context, DrawIndexed, c->u.draw_indexed.index_count, c->u.draw_indexed.first_index,
                        c->u.draw_indexed.base_vertex);
            } else {
                LNV_COM(d->context, DrawIndexedInstanced, c->u.draw_indexed.index_count, c->u.draw_indexed.instance_count,
                        c->u.draw_indexed.first_index, c->u.draw_indexed.base_vertex, c->u.draw_indexed.first_instance);
            }
            break;
        case LNV_GPU_CMD_DRAW_INDIRECT: {
            const LnvD3DBuffer_ *arg = LNV_D3D_PTR(const LnvD3DBuffer_, c->u.indirect.buffer);
            r = lnv_d3d_before_draw_(d);
            if (r != LNV_OK) break;
            LNV_COM(d->context, DrawInstancedIndirect, arg->buffer, (UINT)c->u.indirect.offset);
            break;
        }
        case LNV_GPU_CMD_DRAW_INDEXED_INDIRECT: {
            const LnvD3DBuffer_ *arg = LNV_D3D_PTR(const LnvD3DBuffer_, c->u.indirect.buffer);
            r = lnv_d3d_before_draw_(d);
            if (r != LNV_OK) break;
            LNV_COM(d->context, DrawIndexedInstancedIndirect, arg->buffer, (UINT)c->u.indirect.offset);
            break;
        }
        case LNV_GPU_CMD_BEGIN_COMPUTE_PASS:
            lnv_d3d_unbind_srvs_(d);
            LNV_COM(d->context, OMSetRenderTargets, 0, NULL, NULL);
            d->compute_pipeline = NULL;
            d->in_compute = true;
            memset(d->groups, 0, sizeof(d->groups));
            break;
        case LNV_GPU_CMD_END_COMPUTE_PASS:
            lnv_d3d_unbind_cs_(d);
            LNV_COM(d->context, CSSetShader, NULL, NULL, 0);
            d->compute_pipeline = NULL;
            d->in_compute = false;
            break;
        case LNV_GPU_CMD_SET_COMPUTE_PIPELINE: {
            const LnvD3DComputePipeline_ *p = LNV_D3D_PTR(const LnvD3DComputePipeline_, c->u.set_pipeline.pipeline);
            LNV_COM(d->context, CSSetShader, p->cs, NULL, 0);
            d->compute_pipeline = p;
            break;
        }
        case LNV_GPU_CMD_DISPATCH:
            r = lnv_d3d_before_dispatch_(d);
            if (r != LNV_OK) break;
            LNV_COM(d->context, Dispatch, c->u.dispatch.groups_x, c->u.dispatch.groups_y, c->u.dispatch.groups_z);
            break;
        case LNV_GPU_CMD_DISPATCH_INDIRECT: {
            const LnvD3DBuffer_ *arg = LNV_D3D_PTR(const LnvD3DBuffer_, c->u.indirect.buffer);
            r = lnv_d3d_before_dispatch_(d);
            if (r != LNV_OK) break;
            LNV_COM(d->context, DispatchIndirect, arg->buffer, (UINT)c->u.indirect.offset);
            break;
        }
        case LNV_GPU_CMD_COPY_BUFFER: {
            LnvD3DBuffer_ *src = LNV_D3D_PTR(LnvD3DBuffer_, c->u.copy_buffer.src);
            LnvD3DBuffer_ *dst = LNV_D3D_PTR(LnvD3DBuffer_, c->u.copy_buffer.dst);
            D3D11_BOX box;
            if (dst->kind == LNV_D3D_BUFFER_READBACK) {
                r = lnv_d3d_copy_to_readback_(d, frame, c);
                break;
            }
            box.top = 0;
            box.bottom = 1;
            box.front = 0;
            box.back = 1;
            if (src->kind == LNV_D3D_BUFFER_UPLOAD && !dst->is_constant) {
                box.left = (UINT)c->u.copy_buffer.dst_offset;
                box.right = (UINT)(c->u.copy_buffer.dst_offset + c->u.copy_buffer.size);
                LNV_COM(d->context1, UpdateSubresource1, (ID3D11Resource *)dst->buffer, 0, &box,
                        src->cpu + c->u.copy_buffer.src_offset, 0, 0, 0);
            } else if (src->kind == LNV_D3D_BUFFER_UPLOAD) {
                /* A partial constant-buffer update needs NO_OVERWRITE or DISCARD, and neither is
                 * safe while earlier frames may read the buffer. Copy on the GPU instead, in order,
                 * from the upload memory's vertex-buffer twin. */
                ID3D11Buffer *twin = NULL;
                r = lnv_d3d_upload_twin_(d, src, false, &twin);
                if (r != LNV_OK) break;
                box.left = (UINT)c->u.copy_buffer.src_offset;
                box.right = (UINT)(c->u.copy_buffer.src_offset + c->u.copy_buffer.size);
                LNV_COM(d->context, CopySubresourceRegion, (ID3D11Resource *)dst->buffer, 0, (UINT)c->u.copy_buffer.dst_offset, 0,
                        0, (ID3D11Resource *)twin, 0, &box);
            } else {
                box.left = (UINT)c->u.copy_buffer.src_offset;
                box.right = (UINT)(c->u.copy_buffer.src_offset + c->u.copy_buffer.size);
                LNV_COM(d->context, CopySubresourceRegion, (ID3D11Resource *)dst->buffer, 0, (UINT)c->u.copy_buffer.dst_offset, 0,
                        0, (ID3D11Resource *)src->buffer, 0, &box);
            }
            break;
        }
        case LNV_GPU_CMD_COPY_BUFFER_TO_TEXTURE: {
            const LnvD3DBuffer_ *src = LNV_D3D_PTR(const LnvD3DBuffer_, c->u.copy_texture.buffer);
            const LnvD3DTexture_ *tex = LNV_D3D_PTR(const LnvD3DTexture_, c->u.copy_texture.texture);
            const LnvGpuTextureRegion *rg = &c->u.copy_texture.region;
            D3D11_BOX box;
            box.left = rg->x;
            box.right = rg->x + rg->width;
            box.top = rg->y;
            box.bottom = rg->y + rg->height;
            box.front = 0;
            box.back = 1;
            LNV_COM(d->context, UpdateSubresource, (ID3D11Resource *)tex->texture, rg->mip + rg->layer * tex->mips, &box,
                    src->cpu + c->u.copy_texture.buffer_offset, c->u.copy_texture.row_pitch, 0);
            break;
        }
        case LNV_GPU_CMD_COPY_TEXTURE_TO_BUFFER: r = lnv_d3d_copy_to_readback_(d, frame, c); break;
        case LNV_GPU_CMD_COPY_TEXTURE: {
            const LnvGpuCopyTexture *ct = c->u.copy_tex_to_tex;
            const LnvD3DTexture_ *src = LNV_D3D_PTR(const LnvD3DTexture_, ct->src);
            const LnvD3DTexture_ *dst = LNV_D3D_PTR(const LnvD3DTexture_, ct->dst);
            const LnvGpuTextureRegion *sr = &ct->src_region;
            const LnvGpuTextureRegion *dr = &ct->dst_region;
            D3D11_BOX box;
            box.left = sr->x;
            box.right = sr->x + sr->width;
            box.top = sr->y;
            box.bottom = sr->y + sr->height;
            box.front = 0;
            box.back = 1;
            LNV_COM(d->context, CopySubresourceRegion, (ID3D11Resource *)dst->texture, dr->mip + dr->layer * dst->mips, dr->x,
                    dr->y, 0, (ID3D11Resource *)src->texture, sr->mip + sr->layer * src->mips, &box);
            break;
        }
        case LNV_GPU_CMD_TIMESTAMP: {
            LnvD3DTimingSlot_ *slot = &d->timing[frame % LNV_GPU_MAX_FRAMES_IN_FLIGHT];
            if (slot->ts != NULL && c->u.timestamp.index < d->timing_count && slot->ts[c->u.timestamp.index] != NULL) {
                LNV_COM(d->context, End, (ID3D11Asynchronous *)slot->ts[c->u.timestamp.index]);
            }
            break;
        }
        default: break;
        }
    }
    if (pass != NULL) lnv_d3d_end_pass_(d, NULL);
    if (d->in_compute) {
        lnv_d3d_unbind_cs_(d);
        LNV_COM(d->context, CSSetShader, NULL, NULL, 0);
        d->compute_pipeline = NULL;
        d->in_compute = false;
    }
    lnv_d3d_release_temp_views_(d);
    if (d->preserve_state) lnv_d3d_restore_state_(d);
    return r;
}

/* ==== Frame completion ===================================================================================== */

static void lnv_d3d_poll_(LnvD3D11_ *d, UINT flags)
{
    if (lnv_d3d_removed_(d)) return;
    if (d->frame_fence != NULL) {
        UINT64 v = LNV_COM0(d->frame_fence, GetCompletedValue);
        if (v != UINT64_MAX && v > d->completed) d->completed = v;
        return;
    }
    while (d->pending_count != 0) {
        uint32_t i = d->pending_head;
        HRESULT hr = LNV_COM(d->context, GetData, (ID3D11Asynchronous *)d->pending_query[i], NULL, 0, flags);
        if (hr != S_OK) break;
        d->completed = d->pending_frame[i];
        d->free_query[d->free_count++] = d->pending_query[i];
        d->pending_query[i] = NULL;
        d->pending_head = (i + 1u) % LNV_D3D_MAX_PENDING_FRAMES;
        d->pending_count--;
        flags = D3D11_ASYNC_GETDATA_DONOTFLUSH;
    }
}

static LnvResult lnv_d3d_end_frame(void *self, uint64_t frame)
{
    LnvD3D11_ *d = lnv_d3d_(self);
    if (lnv_d3d_removed_(d)) {
        return lnv_context_fail(d->ctx, LNV_ERR_DEVICE_LOST, "D3D11: the device was removed");
    }
    if (d->frame_fence != NULL && d->context4 != NULL) {
        HRESULT hr = LNV_COM(d->context4, Signal, d->frame_fence, frame);
        if (FAILED(hr)) return lnv_d3d_result_(d, hr, "ID3D11DeviceContext4::Signal");
        if (frame > d->signaled_frame) d->signaled_frame = frame;
        LNV_COM0(d->context, Flush);
        if (lnv_d3d_removed_(d)) return lnv_context_fail(d->ctx, LNV_ERR_DEVICE_LOST, "D3D11: the device was removed");
        return LNV_OK;
    }
    {
        ID3D11Query *q = NULL;
        if (d->pending_count == LNV_D3D_MAX_PENDING_FRAMES) {   /* cannot happen with <= 3 frames in flight */
            while (d->pending_count == LNV_D3D_MAX_PENDING_FRAMES) lnv_d3d_poll_(d, 0);
        }
        if (d->free_count != 0) {
            q = d->free_query[--d->free_count];
        } else {
            D3D11_QUERY_DESC qd;
            HRESULT hr;
            qd.Query = D3D11_QUERY_EVENT;
            qd.MiscFlags = 0;
            hr = LNV_COM(d->device, CreateQuery, &qd, &q);
            if (FAILED(hr)) return lnv_d3d_result_(d, hr, "CreateQuery");
        }
        LNV_COM(d->context, End, (ID3D11Asynchronous *)q);
        {
            uint32_t slot = (d->pending_head + d->pending_count) % LNV_D3D_MAX_PENDING_FRAMES;
            d->pending_query[slot] = q;
            d->pending_frame[slot] = frame;
            d->pending_count++;
        }
        if (frame > d->signaled_frame) d->signaled_frame = frame;
        LNV_COM0(d->context, Flush);
        if (lnv_d3d_removed_(d)) return lnv_context_fail(d->ctx, LNV_ERR_DEVICE_LOST, "D3D11: the device was removed");
        return LNV_OK;
    }
}

static uint64_t lnv_d3d_completed_frame(void *self)
{
    LnvD3D11_ *d = lnv_d3d_(self);
    lnv_d3d_poll_(d, D3D11_ASYNC_GETDATA_DONOTFLUSH);
    return d->completed;
}

static LnvResult lnv_d3d_wait_frame(void *self, uint64_t frame)
{
    LnvD3D11_ *d = lnv_d3d_(self);
    if (d->frame_fence != NULL && d->frame_fence_event != NULL) {
        uint64_t target = frame <= d->signaled_frame ? frame : d->signaled_frame;
        for (;;) {
            HRESULT hr;
            DWORD wr;
            if (lnv_d3d_removed_(d)) {
                return lnv_context_fail(d->ctx, LNV_ERR_DEVICE_LOST, "D3D11: the device was removed while waiting");
            }
            lnv_d3d_poll_(d, 0);
            if (d->completed >= target) return LNV_OK;
            if (lnv_d3d_removed_(d)) {
                return lnv_context_fail(d->ctx, LNV_ERR_DEVICE_LOST, "D3D11: the device was removed while waiting");
            }
            (void)ResetEvent(d->frame_fence_event);
            hr = LNV_COM(d->frame_fence, SetEventOnCompletion, target, d->frame_fence_event);
            if (FAILED(hr)) {
                return lnv_d3d_result_(d, hr, "ID3D11Fence::SetEventOnCompletion");
            }
            wr = WaitForSingleObject(d->frame_fence_event, 1000u);
            if (wr == WAIT_OBJECT_0 || wr == WAIT_TIMEOUT) {
                if (lnv_d3d_removed_(d)) {
                    return lnv_context_fail(d->ctx, LNV_ERR_DEVICE_LOST, "D3D11: the device was removed while waiting");
                }
                lnv_d3d_poll_(d, 0);
                if (d->completed >= target) return LNV_OK;
            } else {
                return lnv_context_fail(d->ctx, LNV_ERR_IO, "D3D11: WaitForSingleObject on frame fence failed");
            }
        }
    }
    {
        uint32_t spins = 0;
        for (;;) {
            lnv_d3d_poll_(d, 0);
            if (d->completed >= frame || d->pending_count == 0) return LNV_OK;
            if ((++spins & 63u) == 0 && lnv_d3d_removed_(d)) {
                return lnv_context_fail(d->ctx, LNV_ERR_DEVICE_LOST, "D3D11: the device was removed while waiting");
            }
            if (spins < 64u) (void)SwitchToThread();
            else lnv_sleep_ns(500000);
        }
    }
}

/* ==== Swapchains =========================================================================================== */

static void lnv_d3d_swapchain_release_back_(LnvD3DSwapchain_ *s)
{
    LNV_D3D_RELEASE(s->back.rtv);
    LNV_D3D_RELEASE(s->back.texture);
}

/* Flip-model swapchains cannot use _SRGB formats; render through an sRGB view instead. */
static DXGI_FORMAT lnv_d3d_swapchain_storage_(LnvGpuFormat format)
{
    return format == LNV_GPU_FORMAT_BGRA8_UNORM_SRGB ? DXGI_FORMAT_B8G8R8A8_UNORM
         : format == LNV_GPU_FORMAT_RGBA8_UNORM_SRGB ? DXGI_FORMAT_R8G8B8A8_UNORM
                                                     : lnv_d3d_format_(format);
}

static LnvResult lnv_d3d_swapchain_create(void *self, const LnvGpuSwapchainDesc *desc, LnvGpuNative *out,
                                          LnvGpuFormat *out_format)
{
    LnvD3D11_ *d = lnv_d3d_(self);
    LnvD3DSwapchain_ *s;
    DXGI_SWAP_CHAIN_DESC1 sd;
    IDXGISwapChain2 *sc2 = NULL;
    LnvGpuFormat chosen = desc->format != LNV_GPU_FORMAT_UNDEFINED ? desc->format : LNV_GPU_FORMAT_BGRA8_UNORM;
    bool want_premul = LNV_DESC_HAS(desc, LnvGpuSwapchainDesc, alpha_mode) &&
                       desc->alpha_mode == LNV_GPU_ALPHA_PREMULTIPLIED;
    HWND hwnd;
    HRESULT hr;
    if (desc->surface.kind != LNV_NATIVE_SURFACE_WIN32) {
        return lnv_context_fail(d->ctx, LNV_ERR_UNSUPPORTED, "D3D11: swapchains need a win32 surface, not %s",
                                lnv_native_surface_kind_name(desc->surface.kind));
    }
    if (d->factory == NULL) return lnv_context_fail(d->ctx, LNV_ERR_UNSUPPORTED, "D3D11: no DXGI factory");
    hwnd = (HWND)desc->surface.window;
    if (want_premul) {
        if (hwnd == NULL || !IsWindow(hwnd)) {
            return lnv_context_fail(d->ctx, LNV_ERR_INVALID_ARGUMENT,
                                    "D3D11: invalid HWND for transparent swapchain");
        }
        if ((GetWindowLongPtrW(hwnd, GWL_EXSTYLE) & WS_EX_NOREDIRECTIONBITMAP) == 0) {
            return lnv_context_fail(d->ctx, LNV_ERR_PRECONDITION,
                                    "D3D11: transparent swapchain requires HWND with WS_EX_NOREDIRECTIONBITMAP (LNV_PLATFORM_WINDOW_TRANSPARENT)");
        }
    }
    s = (LnvD3DSwapchain_ *)lnv_alloc(d->allocator, sizeof(LnvD3DSwapchain_), LNV_ALIGNOF(LnvD3DSwapchain_));
    if (s == NULL) return lnv_context_fail(d->ctx, LNV_ERR_OUT_OF_MEMORY, "D3D11: out of memory");
    memset(s, 0, sizeof(*s));
    s->format = chosen;
    s->view_format = lnv_d3d_format_(chosen);
    s->storage_format = lnv_d3d_swapchain_storage_(chosen);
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
    sd.SampleDesc.Count = 1;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.BufferCount = 2;
    sd.Scaling = DXGI_SCALING_STRETCH;
    sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    sd.AlphaMode = s->composition ? DXGI_ALPHA_MODE_PREMULTIPLIED : DXGI_ALPHA_MODE_UNSPECIFIED;
    sd.Flags = s->flags;
    if (s->composition) {
        IDXGIDevice *dxgi_dev = NULL;
        LnvResult dr;
        hr = LNV_COM(d->factory, CreateSwapChainForComposition, (IUnknown *)d->device, &sd, NULL, &s->swapchain);
        if (FAILED(hr)) {
            lnv_free(d->allocator, s, sizeof(LnvD3DSwapchain_), LNV_ALIGNOF(LnvD3DSwapchain_));
            return lnv_d3d_result_(d, hr, "CreateSwapChainForComposition");
        }
        hr = LNV_COM(d->device, QueryInterface, LNV_REF(IID_IDXGIDevice), (void **)&dxgi_dev);
        if (FAILED(hr) || dxgi_dev == NULL) {
            LNV_D3D_RELEASE(s->swapchain);
            lnv_free(d->allocator, s, sizeof(LnvD3DSwapchain_), LNV_ALIGNOF(LnvD3DSwapchain_));
            return lnv_d3d_result_(d, FAILED(hr) ? hr : E_FAIL, "QueryInterface(IDXGIDevice)");
        }
        dr = lnv_dcomp_attach_(d->allocator, d->ctx, hwnd, (void *)dxgi_dev, (void *)s->swapchain, &s->dcomp);
        LNV_D3D_RELEASE(dxgi_dev);
        if (dr != LNV_OK) {
            LNV_D3D_RELEASE(s->swapchain);
            lnv_free(d->allocator, s, sizeof(LnvD3DSwapchain_), LNV_ALIGNOF(LnvD3DSwapchain_));
            return dr;
        }
    } else {
        hr = LNV_COM(d->factory, CreateSwapChainForHwnd, (IUnknown *)d->device, hwnd, &sd, NULL, NULL, &s->swapchain);
        if (FAILED(hr)) {
            lnv_free(d->allocator, s, sizeof(LnvD3DSwapchain_), LNV_ALIGNOF(LnvD3DSwapchain_));
            return lnv_d3d_result_(d, hr, "CreateSwapChainForHwnd");
        }
        (void)LNV_COM(d->factory, MakeWindowAssociation, hwnd, DXGI_MWA_NO_ALT_ENTER);
    }
    if (SUCCEEDED(LNV_COM(s->swapchain, QueryInterface, LNV_REF(IID_IDXGISwapChain2), (void **)&sc2))) {
        (void)LNV_COM(sc2, SetMaximumFrameLatency, 1);
        s->waitable = LNV_COM0(sc2, GetFrameLatencyWaitableObject);
        LNV_D3D_RELEASE(sc2);
    }
    *out = LNV_D3D_NATIVE(s);
    if (out_format != NULL) *out_format = chosen;
    return LNV_OK;
}

static void lnv_d3d_swapchain_destroy(void *self, LnvGpuNative n)
{
    LnvD3D11_ *d = lnv_d3d_(self);
    LnvD3DSwapchain_ *s = LNV_D3D_PTR(LnvD3DSwapchain_, n);
    lnv_d3d_swapchain_release_back_(s);
    lnv_dcomp_destroy_(s->dcomp);
    s->dcomp = NULL;
    LNV_D3D_RELEASE(s->swapchain);
    if (s->waitable != NULL) (void)CloseHandle(s->waitable);
    lnv_free(d->allocator, s, sizeof(LnvD3DSwapchain_), LNV_ALIGNOF(LnvD3DSwapchain_));
}

/* New buffers; `storage` UNKNOWN = the format that they have. */
static HRESULT lnv_d3d_swapchain_buffers_(LnvD3D11_ *d, LnvD3DSwapchain_ *s, uint32_t width, uint32_t height, DXGI_FORMAT storage)
{
    ID3D11RenderTargetView *saved_rtv[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT] = {NULL};
    ID3D11DepthStencilView *saved_dsv = NULL;
    HRESULT hr;
    if (d->preserve_state) {
        uint32_t i;
        LNV_COM(d->context, OMGetRenderTargets, D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, saved_rtv, &saved_dsv);
        for (i = 0; i < D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT; ++i) {
            if (saved_rtv[i] != NULL && saved_rtv[i] == s->back.rtv) {
                LNV_D3D_RELEASE(saved_rtv[i]);
            }
        }
    }
    lnv_d3d_swapchain_release_back_(s);
    /* Every reference to the old back buffers must be gone, including bindings on the context. */
    LNV_COM(d->context, OMSetRenderTargets, 0, NULL, NULL);
    LNV_COM0(d->context, Flush);
    hr = LNV_COM(s->swapchain, ResizeBuffers, 0, width, height, storage, s->flags);
    if (d->preserve_state) {
        uint32_t i;
        LNV_COM(d->context, OMSetRenderTargets, D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, saved_rtv, saved_dsv);
        for (i = 0; i < D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT; ++i) LNV_D3D_RELEASE(saved_rtv[i]);
        LNV_D3D_RELEASE(saved_dsv);
    }
    if (SUCCEEDED(hr)) {
        UINT last_pc = 0u;
        HRESULT pc_hr = s->feedback.enabled ? LNV_COM(s->swapchain, GetLastPresentCount, &last_pc) : E_FAIL;
        lnv_dxgi_fb_on_resize_(&s->feedback, pc_hr, last_pc);
    }
    return hr;
}

static LnvResult lnv_d3d_swapchain_resize(void *self, LnvGpuNative n, uint32_t width, uint32_t height)
{
    LnvD3D11_ *d = lnv_d3d_(self);
    LnvD3DSwapchain_ *s = LNV_D3D_PTR(LnvD3DSwapchain_, n);
    HRESULT hr;
    if (width == 0 || height == 0) {
        s->width = 0;
        s->height = 0;
        return LNV_OK;   /* minimized: keep the buffers until a real size */
    }
    hr = lnv_d3d_swapchain_buffers_(d, s, width, height, DXGI_FORMAT_UNKNOWN);
    if (SUCCEEDED(hr)) {
        s->width = width;
        s->height = height;
    }
    return lnv_d3d_result_(d, hr, "ResizeBuffers");
}

static uint32_t lnv_d3d_surface_color_spaces(void *self, const LnvNativeSurface *surface, LnvGpuNative swapchain)
{
    (void)swapchain;
    return lnv_dxgi_color_spaces_(&lnv_d3d_(self)->caps, surface);
}

/* ResizeBuffers changes the format of the buffers without a new swapchain, so the window does not flash. */
static LnvResult lnv_d3d_swapchain_set_color_space(void *self, LnvGpuNative n, LnvGpuFormat format, LnvGpuColorSpace color_space,
                                                   LnvGpuFormat *out_format)
{
    LnvD3D11_ *d = lnv_d3d_(self);
    LnvD3DSwapchain_ *s = LNV_D3D_PTR(LnvD3DSwapchain_, n);
    const LnvGpuFormat chosen = format != LNV_GPU_FORMAT_UNDEFINED ? format : LNV_GPU_FORMAT_BGRA8_UNORM;
    const DXGI_FORMAT storage = lnv_d3d_swapchain_storage_(chosen);
    DXGI_SWAP_CHAIN_DESC1 sd;
    IDXGISwapChain3 *sc3 = NULL;
    const char *what = "ResizeBuffers (color space)";
    HRESULT hr;
    if (color_space == LNV_GPU_COLOR_SPACE_DISPLAY_P3 || !d->caps.hdr_output ||
        FAILED(LNV_COM(s->swapchain, QueryInterface, LNV_REF(IID_IDXGISwapChain3), (void **)&sc3)) || sc3 == NULL) {
        return lnv_context_fail(d->ctx, LNV_ERR_UNSUPPORTED, "D3D11: the swapchain cannot have color space %u", (unsigned)color_space);
    }
    hr = LNV_COM(s->swapchain, GetDesc1, &sd);   /* the size of the buffers, also while the window is minimized */
    if (SUCCEEDED(hr)) {
        hr = lnv_d3d_swapchain_buffers_(d, s, sd.Width, sd.Height, storage);
        if (SUCCEEDED(hr)) {
            hr = lnv_dxgi_apply_color_space_(sc3, storage);
            what = "SetColorSpace1";
        }
        if (FAILED(hr)) (void)lnv_d3d_swapchain_buffers_(d, s, sd.Width, sd.Height, s->storage_format);
    }
    LNV_D3D_RELEASE(sc3);
    if (hr == DXGI_ERROR_UNSUPPORTED) return lnv_d3d_fail_(d, LNV_ERR_UNSUPPORTED, what, hr);
    if (FAILED(hr)) return lnv_d3d_result_(d, hr, what);
    s->format = chosen;
    s->view_format = lnv_d3d_format_(chosen);
    s->storage_format = storage;
    *out_format = chosen;
    return LNV_OK;
}

/* Frame pacing (RFC-0003): the frame-latency waitable object is signalled when DXGI can queue
 * another frame (SetMaximumFrameLatency(1)). Its signal is kept for the next acquire. */
static LnvResult lnv_d3d_swapchain_wait(void *self, LnvGpuNative n, int64_t timeout_ns)
{
    LnvD3D11_ *d = lnv_d3d_(self);
    LnvD3DSwapchain_ *s = LNV_D3D_PTR(LnvD3DSwapchain_, n);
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
    return lnv_d3d_result_(d, HRESULT_FROM_WIN32(GetLastError()), "WaitForSingleObjectEx (frame-latency object)");
}

static LnvResult lnv_d3d_swapchain_acquire(void *self, LnvGpuNative n, LnvGpuNative *out_texture, uint32_t *out_w,
                                           uint32_t *out_h)
{
    LnvD3D11_ *d = lnv_d3d_(self);
    LnvD3DSwapchain_ *s = LNV_D3D_PTR(LnvD3DSwapchain_, n);
    HRESULT hr;
    if (s->width == 0 || s->height == 0) return LNV_ERR_BUSY;
    if (s->waitable != NULL && !s->slot_ready) (void)WaitForSingleObjectEx(s->waitable, lnv_gpu_acquire_wait_ms_(), TRUE);
    s->slot_ready = false;
    if (s->back.texture == NULL) {
        D3D11_RENDER_TARGET_VIEW_DESC rd;
        hr = LNV_COM(s->swapchain, GetBuffer, 0, LNV_REF(IID_ID3D11Texture2D), (void **)&s->back.texture);
        if (FAILED(hr)) return lnv_d3d_result_(d, hr, "GetBuffer");
        memset(&rd, 0, sizeof(rd));
        rd.Format = s->view_format;
        rd.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
        hr = LNV_COM(d->device, CreateRenderTargetView, (ID3D11Resource *)s->back.texture, &rd, &s->back.rtv);
        if (FAILED(hr)) {
            lnv_d3d_swapchain_release_back_(s);
            return lnv_d3d_result_(d, hr, "CreateRenderTargetView (back buffer)");
        }
        s->back.format = s->format;
        s->back.width = s->width;
        s->back.height = s->height;
        s->back.mips = 1;
    }
    *out_texture = LNV_D3D_NATIVE(&s->back);
    *out_w = s->width;
    *out_h = s->height;
    return LNV_OK;
}

static LnvResult lnv_d3d_swapchain_present(void *self, LnvGpuNative n)
{
    LnvD3D11_ *d = lnv_d3d_(self);
    LnvD3DSwapchain_ *s = LNV_D3D_PTR(LnvD3DSwapchain_, n);
    UINT sync = s->mode == LNV_GPU_PRESENT_FIFO ? 1u : 0u;
    UINT flags = (!s->composition && s->mode == LNV_GPU_PRESENT_IMMEDIATE && d->tearing) ? DXGI_PRESENT_ALLOW_TEARING : 0u;
    HRESULT hr = LNV_COM(s->swapchain, Present, sync, flags);
    if (hr == DXGI_STATUS_OCCLUDED || SUCCEEDED(hr)) {
        if (s->feedback.enabled) {
            UINT last_pc = 0u;
            HRESULT pc_hr = LNV_COM(s->swapchain, GetLastPresentCount, &last_pc);
            lnv_dxgi_fb_on_present_(&s->feedback, hr, pc_hr, last_pc);
        }
        if (hr == DXGI_STATUS_OCCLUDED) return LNV_OK;
    }
    return lnv_d3d_result_(d, hr, "Present");
}

static LnvResult lnv_d3d_swapchain_set_present_feedback(void *self, LnvGpuNative n, bool enabled,
                                                        uint64_t present_count)
{
    LnvD3DSwapchain_ *s = LNV_D3D_PTR(LnvD3DSwapchain_, n);
    DXGI_FRAME_STATISTICS stats;
    UINT last_pc = 0u;
    HRESULT stats_hr = S_OK, pc_hr = S_OK;
    LNV_UNUSED(self);
    if (enabled) {
        memset(&stats, 0, sizeof(stats));
        stats_hr = LNV_COM(s->swapchain, GetFrameStatistics, &stats);
        pc_hr = LNV_COM(s->swapchain, GetLastPresentCount, &last_pc);
    }
    return lnv_dxgi_fb_set_enabled_(&s->feedback, s->hwnd, enabled, present_count, stats_hr, pc_hr, last_pc);
}

static uint32_t lnv_d3d_swapchain_poll_present_feedback(void *self, LnvGpuNative n,
                                                        LnvGpuPresentFeedback *out, uint32_t capacity)
{
    LnvD3DSwapchain_ *s = LNV_D3D_PTR(LnvD3DSwapchain_, n);
    DXGI_FRAME_STATISTICS stats;
    HRESULT hr;
    LNV_UNUSED(self);
    if (!s->feedback.enabled || out == NULL || capacity == 0u) return 0u;
    memset(&stats, 0, sizeof(stats));
    hr = LNV_COM(s->swapchain, GetFrameStatistics, &stats);
    return lnv_dxgi_fb_consume_(&s->feedback, hr, &stats, out, capacity);
}

/* ==== GPU timing (RFC-0005) ================================================================================ */

static void lnv_d3d_timing_destroy(void *self)
{
    LnvD3D11_ *d = lnv_d3d_(self);
    uint32_t i, j;
    for (i = 0; i < LNV_GPU_MAX_FRAMES_IN_FLIGHT; ++i) {
        LnvD3DTimingSlot_ *slot = &d->timing[i];
        if (slot->ts != NULL) {
            for (j = 0; j < d->timing_count; ++j) LNV_D3D_RELEASE(slot->ts[j]);
            lnv_free(d->allocator, slot->ts, (size_t)d->timing_count * sizeof(ID3D11Query *), LNV_ALIGNOF(ID3D11Query *));
            slot->ts = NULL;
        }
        LNV_D3D_RELEASE(slot->disjoint);
    }
    d->timing_count = 0;
}

static LnvResult lnv_d3d_timing_create(void *self, uint32_t count)
{
    LnvD3D11_ *d = lnv_d3d_(self);
    D3D11_QUERY_DESC qd;
    uint32_t i, j;
    HRESULT hr;
    lnv_d3d_timing_destroy(self);
    if (count == 0) return LNV_OK;
    d->timing_count = count;
    for (i = 0; i < LNV_GPU_MAX_FRAMES_IN_FLIGHT; ++i) {
        LnvD3DTimingSlot_ *slot = &d->timing[i];
        qd.Query = D3D11_QUERY_TIMESTAMP_DISJOINT;
        qd.MiscFlags = 0;
        hr = LNV_COM(d->device, CreateQuery, &qd, &slot->disjoint);
        if (FAILED(hr)) {
            lnv_d3d_timing_destroy(self);
            return lnv_d3d_result_(d, hr, "CreateQuery (TIMESTAMP_DISJOINT)");
        }
        slot->ts = (ID3D11Query **)lnv_alloc_array(d->allocator, count, sizeof(ID3D11Query *), LNV_ALIGNOF(ID3D11Query *));
        if (slot->ts == NULL) {
            lnv_d3d_timing_destroy(self);
            return lnv_context_fail(d->ctx, LNV_ERR_OUT_OF_MEMORY, "D3D11: out of memory");
        }
        memset(slot->ts, 0, (size_t)count * sizeof(ID3D11Query *));
        qd.Query = D3D11_QUERY_TIMESTAMP;
        qd.MiscFlags = 0;
        for (j = 0; j < count; ++j) {
            hr = LNV_COM(d->device, CreateQuery, &qd, &slot->ts[j]);
            if (FAILED(hr)) {
                lnv_d3d_timing_destroy(self);
                return lnv_d3d_result_(d, hr, "CreateQuery (TIMESTAMP)");
            }
        }
    }
    return LNV_OK;
}

static LnvResult lnv_d3d_timing_begin_frame(void *self, uint64_t frame)
{
    LnvD3D11_ *d = lnv_d3d_(self);
    LnvD3DTimingSlot_ *slot = &d->timing[frame % LNV_GPU_MAX_FRAMES_IN_FLIGHT];
    if (slot->disjoint == NULL || slot->ts == NULL || d->timing_count < 2u) return LNV_OK;
    LNV_COM(d->context, Begin, (ID3D11Asynchronous *)slot->disjoint);
    LNV_COM(d->context, End, (ID3D11Asynchronous *)slot->ts[0]);
    return LNV_OK;
}

static LnvResult lnv_d3d_timing_end_frame(void *self, uint64_t frame)
{
    LnvD3D11_ *d = lnv_d3d_(self);
    LnvD3DTimingSlot_ *slot = &d->timing[frame % LNV_GPU_MAX_FRAMES_IN_FLIGHT];
    if (slot->disjoint == NULL || slot->ts == NULL || d->timing_count < 2u) return LNV_OK;
    LNV_COM(d->context, End, (ID3D11Asynchronous *)slot->ts[1]);
    LNV_COM(d->context, End, (ID3D11Asynchronous *)slot->disjoint);
    return LNV_OK;
}

static LnvResult lnv_d3d_timing_read(void *self, uint64_t frame, uint64_t *out_ns, uint32_t count, bool *out_valid)
{
    LnvD3D11_ *d = lnv_d3d_(self);
    LnvD3DTimingSlot_ *slot = &d->timing[frame % LNV_GPU_MAX_FRAMES_IN_FLIGHT];
    D3D11_QUERY_DATA_TIMESTAMP_DISJOINT dj;
    UINT64 raw[LNV_GPU_MAX_TIMESTAMPS];
    uint32_t i;
    HRESULT hr;
    *out_valid = false;
    if (slot->disjoint == NULL || slot->ts == NULL || count == 0 || count > d->timing_count ||
        count > LNV_GPU_MAX_TIMESTAMPS) {
        return LNV_OK;
    }
    memset(&dj, 0, sizeof(dj));
    hr = LNV_COM(d->context, GetData, (ID3D11Asynchronous *)slot->disjoint, &dj, sizeof(dj), D3D11_ASYNC_GETDATA_DONOTFLUSH);
    if (FAILED(hr)) return lnv_d3d_result_(d, hr, "GetData (TIMESTAMP_DISJOINT)");
    if (hr != S_OK || dj.Disjoint || dj.Frequency == 0) return LNV_OK;
    for (i = 0; i < count; ++i) {
        raw[i] = 0;
        hr = LNV_COM(d->context, GetData, (ID3D11Asynchronous *)slot->ts[i], &raw[i], sizeof(raw[i]),
                     D3D11_ASYNC_GETDATA_DONOTFLUSH);
        if (FAILED(hr)) return lnv_d3d_result_(d, hr, "GetData (TIMESTAMP)");
        if (hr != S_OK) return LNV_OK;
    }
    for (i = 0; i < count; ++i) {
        uint64_t delta = raw[i] >= raw[0] ? (uint64_t)(raw[i] - raw[0]) : 0u;
        uint64_t sec = delta / dj.Frequency;
        uint64_t rem = delta % dj.Frequency;
        out_ns[i] = sec * 1000000000ull + (uint64_t)((double)rem * 1e9 / (double)dj.Frequency + 0.5);
    }
    *out_valid = true;
    return LNV_OK;
}

/* ==== Interface and creation ============================================================================= */

static void lnv_d3d_device_release(void *self);
static LnvResult lnv_d3d_device_recreate(void *self, const void *import, uint64_t completed);

static const LnvGpuBackendInterface lnv_d3d_iface_ = {
    sizeof(LnvGpuBackendInterface),
    LNV_GPU_BACKEND_D3D11,
    "d3d11",
    lnv_d3d_destroy,
    lnv_d3d_caps,
    lnv_d3d_buffer_create,
    lnv_d3d_upload_buffer_create,
    lnv_d3d_buffer_destroy,
    lnv_d3d_upload_flush,
    lnv_d3d_buffer_read,
    lnv_d3d_texture_create,
    lnv_d3d_texture_destroy,
    lnv_d3d_sampler_create,
    lnv_d3d_sampler_destroy,
    lnv_d3d_shader_create,
    lnv_d3d_shader_destroy,
    lnv_d3d_pipeline_create,
    lnv_d3d_pipeline_destroy,
    lnv_d3d_set_debug_name,
    lnv_d3d_execute,
    lnv_d3d_end_frame,
    lnv_d3d_completed_frame,
    lnv_d3d_wait_frame,
    lnv_d3d_swapchain_create,
    lnv_d3d_swapchain_destroy,
    lnv_d3d_swapchain_resize,
    lnv_d3d_swapchain_acquire,
    lnv_d3d_swapchain_present,
    lnv_d3d_device_release,
    lnv_d3d_device_recreate,
    lnv_d3d_swapchain_wait,
    lnv_d3d_timing_create,
    lnv_d3d_timing_destroy,
    lnv_d3d_timing_begin_frame,
    lnv_d3d_timing_end_frame,
    lnv_d3d_timing_read,
    lnv_d3d_format_features,
    lnv_d3d_compute_pipeline_create,
    lnv_d3d_compute_pipeline_destroy,
    lnv_d3d_swapchain_set_present_feedback,
    lnv_d3d_swapchain_poll_present_feedback,
    lnv_d3d_surface_color_spaces,
    lnv_d3d_swapchain_set_color_space,
    NULL, NULL, NULL,   /* pipeline cache */
};

static LnvD3D11_ *lnv_d3d_new_(LnvContext *ctx)
{
    const LnvAllocator *a = lnv_context_allocator(ctx);
    LnvD3D11_ *d = (LnvD3D11_ *)lnv_alloc(a, sizeof(LnvD3D11_), LNV_ALIGNOF(LnvD3D11_));
    if (d == NULL) return NULL;
    memset(d, 0, sizeof(*d));
    d->ctx = ctx;
    d->allocator = a;
    return d;
}

/* Create a device with `flags` (import == NULL) or adopt the host's, then run the shared checks.
 * On failure the device is released again and the error is reported on the context. */
static LnvResult lnv_d3d_open_(LnvD3D11_ *d, uint32_t flags_in, const LnvGpuD3D11Import *import)
{
    LnvContext *ctx = d->ctx;
    LnvResult r;
    if (import != NULL) {
        d->device = import->device;
        d->context = import->immediate_context;
        (void)LNV_COM0(d->device, AddRef);
        (void)LNV_COM0(d->context, AddRef);
        d->imported = true;
        d->preserve_state = !(import->flags & LNV_GPU_IMPORT_ASSUME_DIRTY);
    } else {
        UINT flags = (flags_in & LNV_GPU_DEVICE_DEBUG) ? D3D11_CREATE_DEVICE_DEBUG : 0u;
        D3D_DRIVER_TYPE driver = (flags_in & LNV_GPU_DEVICE_SOFTWARE) ? D3D_DRIVER_TYPE_WARP : D3D_DRIVER_TYPE_HARDWARE;
        IDXGIAdapter *adapter = NULL;
        HRESULT hr;
        if (driver == D3D_DRIVER_TYPE_HARDWARE && (flags_in & LNV_GPU_DEVICE_PREFER_LOW_POWER)) {
            adapter = lnv_d3d_low_power_adapter_();
            if (adapter != NULL) driver = D3D_DRIVER_TYPE_UNKNOWN;   /* required with an explicit adapter */
        }
        hr = lnv_d3d_create_device_(driver, adapter, flags, &d->device, &d->context);
        if (hr == DXGI_ERROR_SDK_COMPONENT_MISSING && (flags & D3D11_CREATE_DEVICE_DEBUG)) {
            LNV_LOG_WARNF(ctx, "gpu", "the D3D11 debug layer is not installed (Windows optional feature "
                                      "\"Graphics Tools\"); continuing without it");
            flags &= ~(UINT)D3D11_CREATE_DEVICE_DEBUG;
            hr = lnv_d3d_create_device_(driver, adapter, flags, &d->device, &d->context);
        }
        if (FAILED(hr) && driver != D3D_DRIVER_TYPE_WARP && !(flags_in & LNV_GPU_DEVICE_REQUIRE_HARDWARE)) {
            LNV_LOG_WARNF(ctx, "gpu", "no usable D3D11 hardware device (HRESULT 0x%08lX); using WARP, the software rasterizer",
                          (unsigned long)hr);
            hr = lnv_d3d_create_device_(D3D_DRIVER_TYPE_WARP, NULL, flags, &d->device, &d->context);
        }
        LNV_D3D_RELEASE(adapter);
        if (FAILED(hr)) {
            lnv_d3d_release_device_(d);
            return lnv_context_fail(ctx, LNV_ERR_UNSUPPORTED, "D3D11CreateDevice failed (HRESULT 0x%08lX)", (unsigned long)hr);
        }
    }
    r = lnv_d3d_finish_init_(d);
    if (r == LNV_OK && !import && (flags_in & LNV_GPU_DEVICE_REQUIRE_HARDWARE) && d->caps.software) {
        r = lnv_context_fail(ctx, LNV_ERR_UNSUPPORTED, "D3D11: only a software adapter is available");
    }
    if (r != LNV_OK) lnv_d3d_release_device_(d);
    return r;
}

/* ==== Device loss recovery (RFC-0001) ===================================================================== */

static void lnv_d3d_device_release(void *self)
{
    lnv_d3d_release_device_(lnv_d3d_(self));
}

static LnvResult lnv_d3d_device_recreate(void *self, const void *import, uint64_t completed)
{
    LnvD3D11_ *d = lnv_d3d_(self);
    const LnvGpuD3D11Import *imp = (const LnvGpuD3D11Import *)import;
    LnvResult r;
    uint64_t prev_completed = d->completed;
    uint64_t prev_signaled = d->signaled_frame;
    if ((imp != NULL) != d->imported) {
        return lnv_context_fail(d->ctx, LNV_ERR_INVALID_ARGUMENT, "D3D11: %s", d->imported ? "an imported device needs the host's new device"
                                                                                              : "a created device cannot adopt a host device");
    }
    /* Seed d->completed before lnv_d3d_open_ so CreateFence starts at `completed`. */
    d->completed = completed;
    d->signaled_frame = completed;
    r = lnv_d3d_open_(d, d->create_flags, imp);
    if (r != LNV_OK) {
        d->completed = prev_completed;
        d->signaled_frame = prev_signaled;
        return r;
    }
    return LNV_OK;
}

LnvResult lnv_gpu_d3d11_backend_create_(LnvContext *ctx, const LnvGpuDeviceDesc *desc, const struct LnvGpuD3D11Import *import,
                                        const LnvGpuBackendInterface **out_iface, void **out_self)
{
    LnvD3D11_ *d;
    LnvResult r;
    *out_iface = NULL;
    *out_self = NULL;
    d = lnv_d3d_new_(ctx);
    if (d == NULL) return lnv_gpu_init_fail_(ctx, LNV_ERR_OUT_OF_MEMORY, "D3D11: out of memory");
    d->create_flags = import != NULL ? 0u : desc->flags;
    r = lnv_d3d_open_(d, d->create_flags, import);
    if (r != LNV_OK) {
        lnv_d3d_destroy(d);
        return r;
    }
    *out_iface = &lnv_d3d_iface_;
    *out_self = d;
    return LNV_OK;
}

LnvResult lnv_gpu_device_import_d3d11(LnvContext *ctx, const LnvGpuD3D11Import *import, const LnvGpuDeviceDesc *desc,
                                      LnvGpuDevice **out_device)
{
    LnvGpuDeviceDesc dd = lnv_gpu_device_desc_default();
    const LnvGpuBackendInterface *iface = NULL;
    void *self = NULL;
    LnvResult r;
    LNV_VERIFY_ARG(out_device != NULL);
    *out_device = NULL;
    LNV_VERIFY_ARG(ctx != NULL && import != NULL);
    if (!LNV_DESC_HAS(import, LnvGpuD3D11Import, flags) || import->device == NULL || import->immediate_context == NULL) {
        return lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT, "lnv_gpu_device_import_d3d11: need size, device and immediate_context");
    }
    if (import->flags & ~LNV_GPU_IMPORT_ASSUME_DIRTY) {
        return lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT, "lnv_gpu_device_import_d3d11: unknown flags 0x%x", (unsigned)import->flags);
    }
    if (desc != NULL) {
        if (LNV_DESC_HAS(desc, LnvGpuDeviceDesc, frames_in_flight)) dd.frames_in_flight = desc->frames_in_flight;
        if (LNV_DESC_HAS(desc, LnvGpuDeviceDesc, upload_ring_size)) dd.upload_ring_size = desc->upload_ring_size;
    }
    if (lnv_context_check_thread(ctx) != LNV_OK) {
        return lnv_context_fail(ctx, LNV_ERR_WRONG_THREAD, "lnv_gpu_device_import_d3d11: not the context's owner thread");
    }
    r = lnv_gpu_d3d11_backend_create_(ctx, &dd, import, &iface, &self);
    if (r != LNV_OK) return r;
    r = lnv_gpu_device_create_custom(ctx, &dd, iface, self, out_device);
    if (r != LNV_OK) iface->destroy(self);
    else (*out_device)->origin = LNV_GPU_ORIGIN_IMPORTED;   /* restored with lnv_gpu_device_restore_d3d11 */
    return r;
}

LnvResult lnv_gpu_device_restore_d3d11(LnvGpuDevice *device, const LnvGpuD3D11Import *import)
{
    static const char fn[] = "lnv_gpu_device_restore_d3d11";
    LnvD3D11_ *d;
    LNV_VERIFY_ARG(device != NULL && import != NULL);
    d = (LnvD3D11_ *)lnv_gpu_backend_self_(device, LNV_GPU_BACKEND_D3D11);
    if (lnv_context_check_thread(device->ctx) != LNV_OK) {
        return lnv_gpu_fail_(device, LNV_ERR_WRONG_THREAD, "%s: called from a thread that does not own the device", fn);
    }
    if (d == NULL || device->origin != LNV_GPU_ORIGIN_IMPORTED) {
        return lnv_gpu_fail_(device, LNV_ERR_UNSUPPORTED, "%s: not an imported D3D11 device (use lnv_gpu_device_recover)", fn);
    }
    if (!LNV_DESC_HAS(import, LnvGpuD3D11Import, flags) || import->device == NULL || import->immediate_context == NULL) {
        return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT, "%s: need size, device and immediate_context", fn);
    }
    if (import->flags & ~LNV_GPU_IMPORT_ASSUME_DIRTY) {
        return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT, "%s: unknown flags 0x%x", fn, (unsigned)import->flags);
    }
    if (!device->released) {
        return lnv_gpu_fail_(device, LNV_ERR_PRECONDITION, "%s: report the loss with lnv_gpu_device_lost first", fn);
    }
    return lnv_gpu_device_rebuild_(device, import, fn);
}

/* The LnvGpuFormat whose D3D11 format is `f`, or UNDEFINED. */
static LnvGpuFormat lnv_d3d_format_from_(DXGI_FORMAT f)
{
    LnvGpuFormat g;
    for (g = 1; g < LNV_GPU_FORMAT_COUNT_; ++g) {
        if (lnv_d3d_format_(g) == f) return g;
    }
    return LNV_GPU_FORMAT_UNDEFINED;
}

LnvResult lnv_gpu_texture_import_d3d11(LnvGpuDevice *device, const LnvGpuD3D11TextureImport *import, LnvGpuTexture *out_texture)
{
    static const char fn[] = "lnv_gpu_texture_import_d3d11";
    const uint32_t known = LNV_GPU_TEXTURE_SAMPLED | LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_COPY_SRC | LNV_GPU_TEXTURE_COPY_DST;
    const LnvGpuFormatInfo *info;
    LnvD3D11_ *d;
    LnvD3DTexture_ *t;
    D3D11_TEXTURE2D_DESC td;
    ID3D11Device *owner = NULL;
    LnvGpuTextureDesc desc;
    LnvGpuFormat format;
    UINT bind = 0;
    HRESULT hr;
    LnvResult r;
    LNV_VERIFY_ARG(out_texture != NULL);
    out_texture->id = 0;
    LNV_VERIFY_ARG(device != NULL && import != NULL);
    r = lnv_gpu_enter_(device, fn);
    if (r != LNV_OK) return r;
    d = (LnvD3D11_ *)lnv_gpu_backend_self_(device, LNV_GPU_BACKEND_D3D11);
    if (d == NULL) return lnv_gpu_fail_(device, LNV_ERR_UNSUPPORTED, "%s: not a D3D11 device", fn);
    if (!LNV_DESC_HAS(import, LnvGpuD3D11TextureImport, debug_name) || import->texture == NULL) {
        return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT, "%s: need size and texture", fn);
    }
    if (import->usage == 0 || (import->usage & ~known) != 0) {
        return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT, "%s: usage must be SAMPLED, RENDER_TARGET, COPY_SRC or COPY_DST", fn);
    }
    LNV_COM(import->texture, GetDevice, &owner);
    if (owner != d->device) {
        LNV_D3D_RELEASE(owner);
        return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT, "%s: the texture belongs to another D3D11 device", fn);
    }
    LNV_D3D_RELEASE(owner);
    memset(&td, 0, sizeof(td));
    LNV_COM(import->texture, GetDesc, &td);
    if (td.ArraySize != 1 || td.SampleDesc.Count != 1) {
        return lnv_gpu_fail_(device, LNV_ERR_UNSUPPORTED, "%s: only 2D textures with one array slice and one sample", fn);
    }
    if (td.Width == 0u || td.Height == 0u || td.Width > d->caps.max_texture_2d || td.Height > d->caps.max_texture_2d ||
        td.MipLevels == 0u || td.MipLevels > lnv_gpu_max_mips_(td.Width, td.Height)) {
        return lnv_gpu_fail_(device, LNV_ERR_UNSUPPORTED, "%s: texture size %ux%u (%u mips) out of range", fn,
                             (unsigned)td.Width, (unsigned)td.Height, (unsigned)td.MipLevels);
    }
    format = lnv_d3d_format_from_(td.Format);
    info = lnv_gpu_format_info(format);
    if (info == NULL) {
        return lnv_gpu_fail_(device, LNV_ERR_UNSUPPORTED, "%s: DXGI format %u has no Lunivect equivalent", fn, (unsigned)td.Format);
    }
    if (((import->usage & LNV_GPU_TEXTURE_SAMPLED) && !(td.BindFlags & D3D11_BIND_SHADER_RESOURCE)) ||
        ((import->usage & LNV_GPU_TEXTURE_RENDER_TARGET) && !(td.BindFlags & D3D11_BIND_RENDER_TARGET)) ||
        ((import->usage & (LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_COPY_DST)) && td.Usage != D3D11_USAGE_DEFAULT)) {
        return lnv_gpu_fail_(device, LNV_ERR_UNSUPPORTED,
                             "%s: the texture's bind flags 0x%x or usage %u do not allow Lunivect usage 0x%x", fn,
                             (unsigned)td.BindFlags, (unsigned)td.Usage, (unsigned)import->usage);
    }
    if ((import->usage & LNV_GPU_TEXTURE_RENDER_TARGET) && !info->renderable) {
        return lnv_gpu_fail_(device, LNV_ERR_UNSUPPORTED, "%s: %s cannot be a render target", fn, info->name);
    }
    t = (LnvD3DTexture_ *)lnv_alloc(d->allocator, sizeof(LnvD3DTexture_), LNV_ALIGNOF(LnvD3DTexture_));
    if (t == NULL) return lnv_gpu_fail_(device, LNV_ERR_OUT_OF_MEMORY, "%s: out of memory", fn);
    memset(t, 0, sizeof(*t));
    t->texture = import->texture;
    (void)LNV_COM0(t->texture, AddRef);
    t->format = format;
    t->dimension = LNV_GPU_TEXTURE_DIMENSION_2D;
    t->width = td.Width;
    t->height = td.Height;
    t->mips = td.MipLevels;
    t->layers = 1u;
    t->imported = true;
    if (import->usage & LNV_GPU_TEXTURE_SAMPLED) bind |= D3D11_BIND_SHADER_RESOURCE;
    if (import->usage & LNV_GPU_TEXTURE_RENDER_TARGET) bind |= D3D11_BIND_RENDER_TARGET;
    hr = lnv_d3d_texture_views_(d, t, bind, td.Format);
    if (FAILED(hr)) {
        lnv_d3d_texture_free_(d, t);
        return lnv_gpu_backend_result_(device, lnv_d3d_result_(d, hr, "texture import views"), fn);
    }
    memset(&desc, 0, sizeof(desc));
    desc.size = (uint32_t)sizeof(desc);
    desc.format = format;
    desc.width = td.Width;
    desc.height = td.Height;
    desc.mip_levels = td.MipLevels;
    desc.sample_count = 1;
    desc.usage = import->usage;
    desc.debug_name = import->debug_name;
    desc.dimension = LNV_GPU_TEXTURE_DIMENSION_2D;
    desc.array_layers = 1u;
    r = lnv_gpu_texture_adopt_(device, &desc, LNV_D3D_NATIVE(t), out_texture);
    if (r != LNV_OK) lnv_d3d_texture_free_(d, t);
    return r;
}

LnvResult lnv_gpu_texture_import_d3d11_plane(LnvGpuDevice *device, const LnvGpuD3D11TexturePlaneImport *import,
                                             LnvGpuTexture *out_texture)
{
    static const char fn[] = "lnv_gpu_texture_import_d3d11_plane";
    LnvD3D11_ *d;
    LnvD3DTexture_ *t;
    D3D11_TEXTURE2D_DESC td;
    ID3D11Device *owner = NULL;
    LnvGpuTextureDesc desc;
    DXGI_FORMAT srv_fmt = DXGI_FORMAT_UNKNOWN;
    uint32_t plane_w, plane_h;
    HRESULT hr;
    LnvResult r;
    LNV_VERIFY_ARG(out_texture != NULL);
    out_texture->id = 0;
    LNV_VERIFY_ARG(device != NULL && import != NULL);
    r = lnv_gpu_enter_(device, fn);
    if (r != LNV_OK) return r;
    d = (LnvD3D11_ *)lnv_gpu_backend_self_(device, LNV_GPU_BACKEND_D3D11);
    if (d == NULL) return lnv_gpu_fail_(device, LNV_ERR_UNSUPPORTED, "%s: not a D3D11 device", fn);
    if (!LNV_DESC_HAS(import, LnvGpuD3D11TexturePlaneImport, debug_name) || import->texture == NULL) {
        return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT, "%s: need size and texture", fn);
    }
    if (import->plane_index > 1u) {
        return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT, "%s: plane_index must be 0 or 1", fn);
    }
    LNV_COM(import->texture, GetDevice, &owner);
    if (owner != d->device) {
        LNV_D3D_RELEASE(owner);
        return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT, "%s: the texture belongs to another D3D11 device", fn);
    }
    LNV_D3D_RELEASE(owner);
    memset(&td, 0, sizeof(td));
    LNV_COM(import->texture, GetDesc, &td);
    if (td.ArraySize != 1u || td.SampleDesc.Count != 1u) {
        return lnv_gpu_fail_(device, LNV_ERR_UNSUPPORTED,
                             "%s: planar import requires a single-slice, single-sample 2D texture (ArraySize=%u, Samples=%u)",
                             fn, (unsigned)td.ArraySize, (unsigned)td.SampleDesc.Count);
    }
    if ((td.BindFlags & D3D11_BIND_SHADER_RESOURCE) == 0u) {
        return lnv_gpu_fail_(device, LNV_ERR_UNSUPPORTED,
                             "%s: source texture lacks D3D11_BIND_SHADER_RESOURCE (bind flags 0x%x)",
                             fn, (unsigned)td.BindFlags);
    }
    if (td.Format == DXGI_FORMAT_NV12) {
        if (import->plane_index == 0u) {
            if (import->view_format != LNV_GPU_FORMAT_R8_UNORM) {
                return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT, "%s: NV12 plane 0 requires LNV_GPU_FORMAT_R8_UNORM", fn);
            }
            srv_fmt = DXGI_FORMAT_R8_UNORM;
        } else {
            if (import->view_format != LNV_GPU_FORMAT_RG8_UNORM) {
                return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT, "%s: NV12 plane 1 requires LNV_GPU_FORMAT_RG8_UNORM", fn);
            }
            srv_fmt = DXGI_FORMAT_R8G8_UNORM;
        }
    } else if (td.Format == DXGI_FORMAT_P010) {
        if (import->plane_index == 0u) {
            if (import->view_format != LNV_GPU_FORMAT_R16_UNORM) {
                return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT, "%s: P010 plane 0 requires LNV_GPU_FORMAT_R16_UNORM", fn);
            }
            srv_fmt = DXGI_FORMAT_R16_UNORM;
        } else {
            if (import->view_format != LNV_GPU_FORMAT_RG16_UNORM) {
                return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT, "%s: P010 plane 1 requires LNV_GPU_FORMAT_RG16_UNORM", fn);
            }
            srv_fmt = DXGI_FORMAT_R16G16_UNORM;
        }
    } else {
        return lnv_gpu_fail_(device, LNV_ERR_UNSUPPORTED,
                             "%s: DXGI format %u is not NV12 or P010", fn, (unsigned)td.Format);
    }
    plane_w = (import->plane_index == 0u) ? td.Width : (td.Width / 2u);
    plane_h = (import->plane_index == 0u) ? td.Height : (td.Height / 2u);
    if (plane_w == 0u || plane_h == 0u || plane_w > d->caps.max_texture_2d || plane_h > d->caps.max_texture_2d) {
        return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT, "%s: degenerate or oversized plane dimensions %ux%u", fn,
                             (unsigned)plane_w, (unsigned)plane_h);
    }
    if (td.MipLevels > lnv_gpu_max_mips_(plane_w, plane_h)) {
        return lnv_gpu_fail_(device, LNV_ERR_UNSUPPORTED, "%s: plane mip count %u exceeds %ux%u limit", fn,
                             (unsigned)td.MipLevels, (unsigned)plane_w, (unsigned)plane_h);
    }
    t = (LnvD3DTexture_ *)lnv_alloc(d->allocator, sizeof(LnvD3DTexture_), LNV_ALIGNOF(LnvD3DTexture_));
    if (t == NULL) return lnv_gpu_fail_(device, LNV_ERR_OUT_OF_MEMORY, "%s: out of memory", fn);
    memset(t, 0, sizeof(*t));
    t->texture = import->texture;
    (void)LNV_COM0(t->texture, AddRef);
    t->format = import->view_format;
    t->dimension = LNV_GPU_TEXTURE_DIMENSION_2D;
    t->width = plane_w;
    t->height = plane_h;
    t->mips = td.MipLevels != 0u ? td.MipLevels : 1u;
    t->layers = 1u;
    t->imported = true;
    hr = lnv_d3d_texture_views_(d, t, D3D11_BIND_SHADER_RESOURCE, srv_fmt);
    if (FAILED(hr)) {
        lnv_d3d_texture_free_(d, t);
        return lnv_gpu_backend_result_(device, lnv_d3d_result_(d, hr, "planar texture import SRV"), fn);
    }
    memset(&desc, 0, sizeof(desc));
    desc.size = (uint32_t)sizeof(desc);
    desc.format = import->view_format;
    desc.width = plane_w;
    desc.height = plane_h;
    desc.mip_levels = t->mips;
    desc.sample_count = 1u;
    desc.usage = LNV_GPU_TEXTURE_SAMPLED;
    desc.debug_name = import->debug_name;
    desc.dimension = LNV_GPU_TEXTURE_DIMENSION_2D;
    desc.array_layers = 1u;
    r = lnv_gpu_texture_adopt_(device, &desc, LNV_D3D_NATIVE(t), out_texture);
    if (r != LNV_OK) lnv_d3d_texture_free_(d, t);
    return r;
}

struct ID3D11Device *lnv_gpu_d3d11_device(const LnvGpuDevice *device)
{
    const LnvD3D11_ *d = (const LnvD3D11_ *)lnv_gpu_backend_self_(device, LNV_GPU_BACKEND_D3D11);
    return d != NULL ? d->device : NULL;
}

struct ID3D11DeviceContext *lnv_gpu_d3d11_context(const LnvGpuDevice *device)
{
    const LnvD3D11_ *d = (const LnvD3D11_ *)lnv_gpu_backend_self_(device, LNV_GPU_BACKEND_D3D11);
    return d != NULL ? d->context : NULL;
}
