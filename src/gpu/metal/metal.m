/*
 * Lunivect GPU - Metal backend (T2-MTL-01, ADR-0012, RFC-0006).
 * SPDX-License-Identifier: MIT
 *
 * Implements lunivect/backend/gpu.h in Objective-C with manual reference counting (-fno-objc-arc).
 * Every entry point that creates autoreleased Foundation/Metal objects wraps its body in
 * @autoreleasepool. Everything reaching this file has been validated by the common layer; this
 * file only translates.
 *
 * Mapping notes:
 *  - Uniform buffers occupy Metal buffer indices 0..13 (LnvGpuBindingDecl::slot); vertex buffers
 *    occupy 16 + slot (16..23) so they never collide with constant buffers.
 *  - Textures and samplers bind to LnvGpuBindingDecl::slot ([[texture(n)]], [[sampler(n)]]).
 *  - Upload (lnv_gpu_frame_alloc) and READBACK buffers use MTLResourceStorageModeShared so CPU
 *    writes before commit and CPU reads after waitUntilCompleted need no extra staging copies.
 *  - GPU-local buffers and textures use MTLStorageModePrivate. Initial data is copied into a
 *    shared staging buffer and queued until the next execute (or dropped if the object is
 *    destroyed unused), then blitted before user commands and released once that frame completes.
 *  - Frame completion (RFC-0006): retains the last MTLCommandBuffer committed for each frame and
 *    polls cmd.status on the owner thread (no completion blocks).
 *  - GPU timing: whole frames, by the times that command buffers tell (KI-038); caps.timestamp_queries is false.
 *  - On iOS swapchains use LNV_NATIVE_SURFACE_UIKIT, a UIView whose layer is a CAMetalLayer; on macOS
 *    LNV_NATIVE_SURFACE_COCOA (NSView + optional CAMetalLayer).
 *  - swapchain_wait: the GPU has finished enough of the frames (polled on the owner thread, no completion blocks), and the display has
 *    shown enough of them (metal_queue.h; every drawable says so itself, on a thread of Core Animation's).
 */
#include "../common/gpu_internal.h"
#include "metal_queue.h"
#include "lunivect/gpu_metal.h"

#include <TargetConditionals.h>
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#import <QuartzCore/CAMetalLayer.h>
#import <QuartzCore/QuartzCore.h>
#include "lunivect/core/time.h"
#include <math.h>
#include <pthread.h>

#if defined(TARGET_OS_OSX) && TARGET_OS_OSX
/* Local protocols keep Lunivect::GPU free of any AppKit header or link dependency (ADR-0012). */
@protocol LnvMtlCocoaWindow_ <NSObject>
- (CGFloat)backingScaleFactor;
- (BOOL)isVisible;
@end

@protocol LnvMtlCocoaView_ <NSObject>
- (BOOL)wantsLayer;
- (void)setWantsLayer:(BOOL)wantsLayer;
- (CALayer *)layer;
- (void)setLayer:(CALayer *)layer;
- (id<LnvMtlCocoaWindow_>)window;
@end
#else
/* The same for UIKit. A UIView has the layer that its class says, for good: the view that shows Lunivect has a CAMetalLayer. */
@protocol LnvMtlUIView_ <NSObject>
- (CALayer *)layer;
@end
#endif

#if defined(TARGET_OS_OSX) && TARGET_OS_OSX
#  define LNV_MTL_SURFACE_KIND_ LNV_NATIVE_SURFACE_COCOA
#else
#  define LNV_MTL_SURFACE_KIND_ LNV_NATIVE_SURFACE_UIKIT
#endif

#include <float.h>
#include <stdio.h>
#include <string.h>

#define LNV_MTL_RELEASE(o) \
    do {                   \
        if ((o) != nil) {  \
            [(o) release]; \
            (o) = nil;     \
        }                  \
    } while (0)

#define LNV_MTL_VB_BASE 16u
#define LNV_MTL_STORAGE_BUF_BASE 20u
#define LNV_MTL_STORAGE_TEX_BASE 64u
#define LNV_MTL_MAX_PENDING_FRAMES 8u
#define LNV_MTL_MAX_SWAPCHAIN_INFLIGHT 3u

#define LNV_MTL_NATIVE(p) ((LnvGpuNative)(uintptr_t)(p))
#define LNV_MTL_PTR(T, n) ((T *)(uintptr_t)(n))

/* ==== Objects ==================================================================================== */

typedef struct LnvMtlBuffer_ {
    id<MTLBuffer> buffer;
    LnvGpuMemory memory;
    uint64_t size;
    id<MTLBuffer> init_staging;   /* non-nil while queued in d->inits */
    bool init_pending;
} LnvMtlBuffer_;

typedef struct LnvMtlTexture_ {
    id<MTLTexture> texture;
    LnvGpuFormat format;
    LnvGpuTextureDimension dimension;
    uint32_t width, height, mips, layers;
    id<MTLBuffer> init_staging;   /* non-nil while queued in d->inits */
    uint32_t init_row_pitch;
    uint64_t init_slice_bytes;
    bool init_pending;
    bool imported;                /* true for lnv_gpu_texture_import_metal */
    struct LnvMtlTexture_ *next_free;   /* intrusive free list (RFC-0006 zero-alloc import/destroy) */
} LnvMtlTexture_;

typedef struct LnvMtlSampler_ {
    id<MTLSamplerState> state;
} LnvMtlSampler_;

typedef struct LnvMtlShader_ {
    LnvGpuShaderStage stage;
    id<MTLLibrary> library;
    id<MTLFunction> function;
    uint32_t workgroup_size[3];
    uint32_t binding_count;
    LnvGpuBindingDecl bindings[LNV_GPU_MAX_BIND_GROUPS * LNV_GPU_MAX_BINDINGS_PER_GROUP];
    uint32_t metal_slots[LNV_GPU_MAX_BIND_GROUPS * LNV_GPU_MAX_BINDINGS_PER_GROUP];
} LnvMtlShader_;

typedef struct LnvMtlPipeline_ {
    id<MTLRenderPipelineState> pso;
    id<MTLDepthStencilState> dss;
    float depth_bias;
    float depth_bias_slope_scale;
    float depth_bias_clamp;
    MTLPrimitiveType primitive_type;
    MTLCullMode cull_mode;
    MTLWinding front_winding;
    uint32_t vs_binding_count, ps_binding_count;
    LnvGpuBindingDecl vs_bindings[LNV_GPU_MAX_BIND_GROUPS * LNV_GPU_MAX_BINDINGS_PER_GROUP];
    uint32_t vs_slots[LNV_GPU_MAX_BIND_GROUPS * LNV_GPU_MAX_BINDINGS_PER_GROUP];
    LnvGpuBindingDecl ps_bindings[LNV_GPU_MAX_BIND_GROUPS * LNV_GPU_MAX_BINDINGS_PER_GROUP];
    uint32_t ps_slots[LNV_GPU_MAX_BIND_GROUPS * LNV_GPU_MAX_BINDINGS_PER_GROUP];
} LnvMtlPipeline_;

typedef struct LnvMtlComputePipeline_ {
    id<MTLComputePipelineState> pso;
    MTLSize threads_per_group;
    uint32_t binding_count;
    LnvGpuBindingDecl bindings[LNV_GPU_MAX_BIND_GROUPS * LNV_GPU_MAX_BINDINGS_PER_GROUP];
    uint32_t slots[LNV_GPU_MAX_BIND_GROUPS * LNV_GPU_MAX_BINDINGS_PER_GROUP];
} LnvMtlComputePipeline_;

typedef struct LnvMtlInitItem_ {
    bool is_texture;
    void *target;   /* LnvMtlBuffer_* or LnvMtlTexture_* */
} LnvMtlInitItem_;

typedef struct LnvMtlRetiredStaging_ {
    uint64_t frame;
    id<MTLBuffer> buffer;
} LnvMtlRetiredStaging_;

typedef struct LnvMtlPendingFrame_ {
    uint64_t frame;
    id<MTLCommandBuffer> cb;   /* retained; nil for an empty frame with no executes */
} LnvMtlPendingFrame_;

typedef struct LnvMtlGroup_ {
    LnvGpuBindingKind kind[LNV_GPU_MAX_BINDINGS_PER_GROUP];
    LnvGpuNative object[LNV_GPU_MAX_BINDINGS_PER_GROUP];
    uint64_t offset[LNV_GPU_MAX_BINDINGS_PER_GROUP];
    uint64_t range[LNV_GPU_MAX_BINDINGS_PER_GROUP];
    uint32_t mip_level[LNV_GPU_MAX_BINDINGS_PER_GROUP];
    uint32_t array_layer[LNV_GPU_MAX_BINDINGS_PER_GROUP];
} LnvMtlGroup_;

#define LNV_MTL_FB_CAP 64u

/* What the display says of the frames. Refcounted and guarded, so that addPresentedHandler blocks never touch a freed swapchain. */
@interface LnvMtlFeedbackBox_ : NSObject {
@public
    pthread_mutex_t lock;
    pthread_cond_t moved;                    /* the queue is shorter */
    LnvMtlQueue_ queue;
    LnvGpuPresentFeedback items[LNV_MTL_FB_CAP];
    uint32_t count;
    uint64_t last_taken;
}
- (void)pushPresent:(uint64_t)present displayNs:(int64_t)displayNs flags:(uint32_t)flags;
- (uint32_t)drainTo:(LnvGpuPresentFeedback *)out capacity:(uint32_t)capacity;
- (void)clear;
- (uint64_t)give;
- (void)gone:(uint64_t)frame seen:(bool)seen;
- (bool)roomWithin:(int64_t)timeoutNs;
@end

@implementation LnvMtlFeedbackBox_
- (instancetype)init
{
    self = [super init];
    if (self != nil) {
        pthread_mutex_init(&lock, NULL);
        pthread_cond_init(&moved, NULL);     /* the rest is zero: alloc does that */
    }
    return self;
}
- (void)dealloc
{
    pthread_cond_destroy(&moved);
    pthread_mutex_destroy(&lock);
    [super dealloc];
}
- (void)pushPresent:(uint64_t)present displayNs:(int64_t)displayNs flags:(uint32_t)flags
{
    LnvGpuPresentFeedback entry;
    uint32_t pos;
    memset(&entry, 0, sizeof(entry));
    entry.present = present;
    entry.display_ns = displayNs;
    entry.flags = flags;
    pthread_mutex_lock(&lock);
    if (present <= last_taken) {
        pthread_mutex_unlock(&lock);
        return;
    }
    if (count >= LNV_MTL_FB_CAP) {
        memmove(&items[0], &items[1], (size_t)(LNV_MTL_FB_CAP - 1u) * sizeof(items[0]));
        count = LNV_MTL_FB_CAP - 1u;
    }
    pos = count;
    while (pos > 0u && items[pos - 1u].present > present) {
        items[pos] = items[pos - 1u];
        pos--;
    }
    items[pos] = entry;
    count++;
    pthread_mutex_unlock(&lock);
}
- (uint32_t)drainTo:(LnvGpuPresentFeedback *)out capacity:(uint32_t)capacity
{
    uint32_t take;
    if (out == NULL || capacity == 0u) return 0u;
    pthread_mutex_lock(&lock);
    take = (count < capacity) ? count : capacity;
    if (take > 0u) {
        memcpy(out, items, (size_t)take * sizeof(items[0]));
        if (items[take - 1u].present > last_taken) {
            last_taken = items[take - 1u].present;
        }
        if (take < count) {
            memmove(&items[0], &items[take], (size_t)(count - take) * sizeof(items[0]));
        }
        count -= take;
    }
    pthread_mutex_unlock(&lock);
    return take;
}
- (void)clear
{
    pthread_mutex_lock(&lock);
    count = 0u;
    pthread_mutex_unlock(&lock);
}
- (uint64_t)give
{
    uint64_t frame;
    pthread_mutex_lock(&lock);
    frame = lnv_mtl_queue_give_(&queue, lnv_time_now_ns());
    pthread_mutex_unlock(&lock);
    return frame;
}
- (void)gone:(uint64_t)frame seen:(bool)seen
{
    pthread_mutex_lock(&lock);
    lnv_mtl_queue_gone_(&queue, frame, seen, lnv_time_now_ns());
    pthread_cond_signal(&moved);
    pthread_mutex_unlock(&lock);
}
/* Another frame would not have to stand behind others, or will not before `timeoutNs` are over. */
- (bool)roomWithin:(int64_t)timeoutNs
{
    const int64_t begin = lnv_time_now_ns();
    int64_t wait, passed = 0;
    pthread_mutex_lock(&lock);
    for (;;) {
        struct timespec t;
        wait = lnv_mtl_queue_wait_(&queue, begin + passed);
        if (wait == 0 || passed >= timeoutNs) break;
        if (wait > timeoutNs - passed) wait = timeoutNs - passed;
        t.tv_sec = (time_t)(wait / LNV_NS_PER_SEC);
        t.tv_nsec = (long)(wait % LNV_NS_PER_SEC);
        (void)pthread_cond_timedwait_relative_np(&moved, &lock, &t);
        passed = lnv_time_now_ns() - begin;
    }
    pthread_mutex_unlock(&lock);
    return wait == 0;
}
@end

typedef struct LnvMtlSwapchain_ {
    CAMetalLayer *layer;
    id<CAMetalDrawable> drawable;   /* retained between acquire and present */
    LnvMtlTexture_ back;            /* wraps drawable.texture (borrowed from drawable) */
    LnvGpuFormat format;
    LnvGpuPresentMode present_mode;
    uint32_t width, height;
    bool owns_layer;                /* true when created and attached to NSView by us */
    bool layer_opaque;              /* what it was before the swapchain */
    LnvGpuColorSpace color_space;
    bool with_layer;                /* the next picture comes together with what was changed at the layer */
#if defined(TARGET_OS_OSX) && TARGET_OS_OSX
    id<LnvMtlCocoaView_> attached_view;   /* borrowed: only cleared if owns_layer */
#endif
    /* Frame pacing: in-flight presented command buffers (owner thread only, no blocks), and those not yet seen (display_box). */
    id<MTLCommandBuffer> present_cb[LNV_MTL_MAX_SWAPCHAIN_INFLIGHT];
    uint32_t present_head, present_count, max_in_flight;
    bool slot_ready;
    LnvMtlFeedbackBox_ *display_box;
    /* Presentation feedback (RFC-0033 §2.3) */
    uint64_t next_feedback_present;
    bool feedback_enabled;
} LnvMtlSwapchain_;

/* The command buffers of a frame that is timed; both may be the same one. */
typedef struct LnvMtlFrameTime_ {
    uint64_t frame;               /* 0 = nothing to be read */
    id<MTLCommandBuffer> first;   /* retained */
    id<MTLCommandBuffer> last;    /* retained; without the one of present, which draws nothing */
} LnvMtlFrameTime_;

typedef struct LnvMtl_ {
    LnvContext *ctx;
    const LnvAllocator *allocator;
    id<MTLDevice> device;
    id<MTLCommandQueue> queue;
    id<MTLDepthStencilState> default_dss;
    LnvGpuCaps caps;
    uint32_t create_flags;
    uint32_t fif;
    bool debug;
    bool imported;
    bool device_lost;

    /* Embedded mode: host command buffer for the open frame (borrowed, not retained). */
    id<MTLCommandBuffer> external_cb;
    uint64_t external_frame;

    /* Free list of LnvMtlTexture_ wrappers so per-frame texture import/destroy does not allocate. */
    LnvMtlTexture_ *tex_free;

    /* Deferred initial-data uploads (flushed on the next execute; cancelled if destroyed unused). */
    LnvMtlInitItem_ *inits;
    size_t init_count, init_cap;

    /* Staging buffers kept alive until the frame that blitted them completes. */
    LnvMtlRetiredStaging_ *retired;
    size_t retired_count, retired_cap;

    /* Frame completion tracking (owner thread only, no completion blocks). */
    uint64_t active_frame;
    id<MTLCommandBuffer> active_cb;   /* retained latest CB of the open frame */
    LnvMtlPendingFrame_ pending[LNV_MTL_MAX_PENDING_FRAMES];
    uint32_t pending_head, pending_count;
    uint64_t completed;
    LnvMtlFrameTime_ times[LNV_GPU_MAX_FRAMES_IN_FLIGHT];
    double timed_until;           /* GPUEndTime of the last frame that was read, in seconds */

    /* Execution state (valid during a render/compute pass inside execute). */
    const LnvMtlPipeline_ *pipeline;
    const LnvMtlComputePipeline_ *compute_pipeline;
    LnvMtlBuffer_ *ib;
    uint64_t ib_offset;
    MTLIndexType ib_type;
    LnvMtlGroup_ groups[LNV_GPU_MAX_BIND_GROUPS];
    uint32_t pass_width, pass_height;
} LnvMtl_;

static LnvMtl_ *lnv_mtl_(void *self) { return (LnvMtl_ *)self; }

/* ==== Format and enum mapping ==================================================================== */

static MTLPixelFormat lnv_mtl_format_(LnvGpuFormat f)
{
    switch (f) {
    case LNV_GPU_FORMAT_R8_UNORM: return MTLPixelFormatR8Unorm;
    case LNV_GPU_FORMAT_RG8_UNORM: return MTLPixelFormatRG8Unorm;
    case LNV_GPU_FORMAT_RGBA8_UNORM: return MTLPixelFormatRGBA8Unorm;
    case LNV_GPU_FORMAT_RGBA8_UNORM_SRGB: return MTLPixelFormatRGBA8Unorm_sRGB;
    case LNV_GPU_FORMAT_BGRA8_UNORM: return MTLPixelFormatBGRA8Unorm;
    case LNV_GPU_FORMAT_BGRA8_UNORM_SRGB: return MTLPixelFormatBGRA8Unorm_sRGB;
    case LNV_GPU_FORMAT_R16_FLOAT: return MTLPixelFormatR16Float;
    case LNV_GPU_FORMAT_RG16_FLOAT: return MTLPixelFormatRG16Float;
    case LNV_GPU_FORMAT_RGBA16_FLOAT: return MTLPixelFormatRGBA16Float;
    case LNV_GPU_FORMAT_R32_FLOAT: return MTLPixelFormatR32Float;
    case LNV_GPU_FORMAT_RG32_FLOAT: return MTLPixelFormatRG32Float;
    case LNV_GPU_FORMAT_RGBA32_FLOAT: return MTLPixelFormatRGBA32Float;
    case LNV_GPU_FORMAT_R32_UINT: return MTLPixelFormatR32Uint;
    case LNV_GPU_FORMAT_R16_UNORM: return MTLPixelFormatR16Unorm;
    case LNV_GPU_FORMAT_RG16_UNORM: return MTLPixelFormatRG16Unorm;
    case LNV_GPU_FORMAT_D16_UNORM: return MTLPixelFormatDepth16Unorm;
#if defined(TARGET_OS_OSX) && TARGET_OS_OSX
    case LNV_GPU_FORMAT_D24_UNORM_S8_UINT: return MTLPixelFormatDepth24Unorm_Stencil8;
#endif
    case LNV_GPU_FORMAT_D32_FLOAT: return MTLPixelFormatDepth32Float;
    case LNV_GPU_FORMAT_D32_FLOAT_S8_UINT: return MTLPixelFormatDepth32Float_Stencil8;
    default: return MTLPixelFormatInvalid;
    }
}

static bool lnv_mtl_depth24_supported_(id<MTLDevice> dev)
{
#if defined(TARGET_OS_OSX) && TARGET_OS_OSX
    return [dev isDepth24Stencil8PixelFormatSupported] ? true : false;
#else
    LNV_UNUSED(dev);
    return false;
#endif
}

static MTLCompareFunction lnv_mtl_compare_(LnvGpuCompareOp op)
{
    switch (op) {
    case LNV_GPU_COMPARE_NEVER: return MTLCompareFunctionNever;
    case LNV_GPU_COMPARE_LESS: return MTLCompareFunctionLess;
    case LNV_GPU_COMPARE_EQUAL: return MTLCompareFunctionEqual;
    case LNV_GPU_COMPARE_LESS_EQUAL: return MTLCompareFunctionLessEqual;
    case LNV_GPU_COMPARE_GREATER: return MTLCompareFunctionGreater;
    case LNV_GPU_COMPARE_NOT_EQUAL: return MTLCompareFunctionNotEqual;
    case LNV_GPU_COMPARE_GREATER_EQUAL: return MTLCompareFunctionGreaterEqual;
    default: return MTLCompareFunctionAlways;
    }
}

static MTLStencilOperation lnv_mtl_stencil_op_(LnvGpuStencilOp op)
{
    switch (op) {
    case LNV_GPU_STENCIL_ZERO: return MTLStencilOperationZero;
    case LNV_GPU_STENCIL_REPLACE: return MTLStencilOperationReplace;
    case LNV_GPU_STENCIL_INCR_CLAMP: return MTLStencilOperationIncrementClamp;
    case LNV_GPU_STENCIL_DECR_CLAMP: return MTLStencilOperationDecrementClamp;
    case LNV_GPU_STENCIL_INVERT: return MTLStencilOperationInvert;
    case LNV_GPU_STENCIL_INCR_WRAP: return MTLStencilOperationIncrementWrap;
    case LNV_GPU_STENCIL_DECR_WRAP: return MTLStencilOperationDecrementWrap;
    default: return MTLStencilOperationKeep;
    }
}

static LnvGpuFormat lnv_mtl_format_from_(MTLPixelFormat pf)
{
    LnvGpuFormat g;
    for (g = 1; g < LNV_GPU_FORMAT_COUNT_; ++g) {
        if (lnv_mtl_format_(g) == pf) return g;
    }
    return LNV_GPU_FORMAT_UNDEFINED;
}

static bool lnv_mtl_swapchain_format_ok_(LnvGpuFormat f)
{
    /* CAMetalLayer supports BGRA8 (linear/sRGB) and RGBA16Float; RGBA8 is rejected by Metal. */
    return f == LNV_GPU_FORMAT_BGRA8_UNORM || f == LNV_GPU_FORMAT_BGRA8_UNORM_SRGB || f == LNV_GPU_FORMAT_RGBA16_FLOAT;
}

/* What the numbers in a picture of the layer mean. Without a colour space they go to the screen as they are: on one with more colours than
 * sRGB every colour is stronger than it should be (KI-2274). */
static bool lnv_mtl_layer_color_(CAMetalLayer *layer, LnvGpuColorSpace space)
{
    const CFStringRef name = space == LNV_GPU_COLOR_SPACE_SCRGB_LINEAR ? kCGColorSpaceExtendedLinearSRGB
                             : space == LNV_GPU_COLOR_SPACE_DISPLAY_P3 ? kCGColorSpaceDisplayP3 : kCGColorSpaceSRGB;
    CGColorSpaceRef cs = CGColorSpaceCreateWithName(name);
    if (cs == NULL) return false;
    layer.colorspace = cs;
    CGColorSpaceRelease(cs);
    /* Makes the backlight brighter as long as it is on, so only for what can be brighter than white. */
    if (@available(macOS 10.15, iOS 16.0, *)) layer.wantsExtendedDynamicRangeContent = space == LNV_GPU_COLOR_SPACE_SCRGB_LINEAR ? YES : NO;
    return true;
}

static MTLVertexFormat lnv_mtl_vertex_format_(LnvGpuVertexFormat f)
{
    switch (f) {
    case LNV_GPU_VERTEX_FLOAT: return MTLVertexFormatFloat;
    case LNV_GPU_VERTEX_FLOAT2: return MTLVertexFormatFloat2;
    case LNV_GPU_VERTEX_FLOAT3: return MTLVertexFormatFloat3;
    case LNV_GPU_VERTEX_FLOAT4: return MTLVertexFormatFloat4;
    case LNV_GPU_VERTEX_UNORM8X4: return MTLVertexFormatUChar4Normalized;
    case LNV_GPU_VERTEX_UINT8X4: return MTLVertexFormatUChar4;
    case LNV_GPU_VERTEX_UNORM16X2: return MTLVertexFormatUShort2Normalized;
    case LNV_GPU_VERTEX_UINT32: return MTLVertexFormatUInt;
    default: return MTLVertexFormatInvalid;
    }
}

static MTLSamplerAddressMode lnv_mtl_address_(LnvGpuAddressMode m)
{
    switch (m) {
    case LNV_GPU_ADDRESS_REPEAT: return MTLSamplerAddressModeRepeat;
    case LNV_GPU_ADDRESS_MIRROR_REPEAT: return MTLSamplerAddressModeMirrorRepeat;
    default: return MTLSamplerAddressModeClampToEdge;
    }
}

static MTLBlendFactor lnv_mtl_blend_(LnvGpuBlendFactor f)
{
    switch (f) {
    case LNV_GPU_BLEND_ZERO: return MTLBlendFactorZero;
    case LNV_GPU_BLEND_ONE: return MTLBlendFactorOne;
    case LNV_GPU_BLEND_SRC_COLOR: return MTLBlendFactorSourceColor;
    case LNV_GPU_BLEND_ONE_MINUS_SRC_COLOR: return MTLBlendFactorOneMinusSourceColor;
    case LNV_GPU_BLEND_SRC_ALPHA: return MTLBlendFactorSourceAlpha;
    case LNV_GPU_BLEND_ONE_MINUS_SRC_ALPHA: return MTLBlendFactorOneMinusSourceAlpha;
    case LNV_GPU_BLEND_DST_COLOR: return MTLBlendFactorDestinationColor;
    case LNV_GPU_BLEND_ONE_MINUS_DST_COLOR: return MTLBlendFactorOneMinusDestinationColor;
    case LNV_GPU_BLEND_DST_ALPHA: return MTLBlendFactorDestinationAlpha;
    case LNV_GPU_BLEND_ONE_MINUS_DST_ALPHA: return MTLBlendFactorOneMinusDestinationAlpha;
    default: return MTLBlendFactorOne;
    }
}

static MTLBlendOperation lnv_mtl_blend_op_(LnvGpuBlendOp op)
{
    switch (op) {
    case LNV_GPU_BLEND_OP_SUBTRACT: return MTLBlendOperationSubtract;
    case LNV_GPU_BLEND_OP_REVERSE_SUBTRACT: return MTLBlendOperationReverseSubtract;
    case LNV_GPU_BLEND_OP_MIN: return MTLBlendOperationMin;
    case LNV_GPU_BLEND_OP_MAX: return MTLBlendOperationMax;
    default: return MTLBlendOperationAdd;
    }
}

static MTLColorWriteMask lnv_mtl_write_mask_(uint32_t m)
{
    MTLColorWriteMask mask = MTLColorWriteMaskNone;
    if (m == 0) return MTLColorWriteMaskAll;
    if (m & LNV_GPU_WRITE_NONE) return MTLColorWriteMaskNone;
    if (m & LNV_GPU_WRITE_R) mask |= MTLColorWriteMaskRed;
    if (m & LNV_GPU_WRITE_G) mask |= MTLColorWriteMaskGreen;
    if (m & LNV_GPU_WRITE_B) mask |= MTLColorWriteMaskBlue;
    if (m & LNV_GPU_WRITE_A) mask |= MTLColorWriteMaskAlpha;
    return mask;
}

static MTLPrimitiveType lnv_mtl_topology_(LnvGpuTopology t)
{
    switch (t) {
    case LNV_GPU_TOPOLOGY_TRIANGLE_STRIP: return MTLPrimitiveTypeTriangleStrip;
    case LNV_GPU_TOPOLOGY_LINE_LIST: return MTLPrimitiveTypeLine;
    case LNV_GPU_TOPOLOGY_LINE_STRIP: return MTLPrimitiveTypeLineStrip;
    case LNV_GPU_TOPOLOGY_POINT_LIST: return MTLPrimitiveTypePoint;
    default: return MTLPrimitiveTypeTriangle;
    }
}

static MTLCullMode lnv_mtl_cull_(LnvGpuCullMode m)
{
    switch (m) {
    case LNV_GPU_CULL_FRONT: return MTLCullModeFront;
    case LNV_GPU_CULL_BACK: return MTLCullModeBack;
    default: return MTLCullModeNone;
    }
}

/* ==== Deferred initial uploads & staging retirement ============================================== */

static bool lnv_mtl_add_init_(LnvMtl_ *d, bool is_texture, void *target)
{
    if (d->init_count == d->init_cap) {
        size_t cap = d->init_cap ? d->init_cap * 2u : 8u;
        LnvMtlInitItem_ *n = (LnvMtlInitItem_ *)lnv_realloc(d->allocator, d->inits,
                                                            d->init_cap * sizeof(LnvMtlInitItem_),
                                                            cap * sizeof(LnvMtlInitItem_), LNV_ALIGNOF(LnvMtlInitItem_));
        if (n == NULL) return false;
        d->inits = n;
        d->init_cap = cap;
    }
    d->inits[d->init_count].is_texture = is_texture;
    d->inits[d->init_count].target = target;
    d->init_count++;
    return true;
}

static void lnv_mtl_drop_init_(LnvMtl_ *d, void *target)
{
    size_t i;
    for (i = 0; i < d->init_count; ++i) {
        if (d->inits[i].target == target) {
            d->inits[i] = d->inits[--d->init_count];
            return;
        }
    }
}

static void lnv_mtl_retire_staging_(LnvMtl_ *d, uint64_t frame, id<MTLBuffer> buf)
{
    if (buf == nil) return;
    if (d->retired_count == d->retired_cap) {
        size_t cap = d->retired_cap ? d->retired_cap * 2u : 8u;
        LnvMtlRetiredStaging_ *n = (LnvMtlRetiredStaging_ *)lnv_realloc(
            d->allocator, d->retired, d->retired_cap * sizeof(LnvMtlRetiredStaging_),
            cap * sizeof(LnvMtlRetiredStaging_), LNV_ALIGNOF(LnvMtlRetiredStaging_));
        if (n == NULL) {
            /* Command buffer retains encoded resources until completion; safe to drop our ref on OOM. */
            [buf release];
            return;
        }
        d->retired = n;
        d->retired_cap = cap;
    }
    d->retired[d->retired_count].frame = frame;
    d->retired[d->retired_count].buffer = buf;   /* takes ownership of caller's +1 ref */
    d->retired_count++;
}

static void lnv_mtl_collect_staging_(LnvMtl_ *d, bool force_all)
{
    size_t i = 0, out = 0;
    for (i = 0; i < d->retired_count; ++i) {
        if (force_all || d->retired[i].frame <= d->completed) {
            LNV_MTL_RELEASE(d->retired[i].buffer);
        } else {
            d->retired[out++] = d->retired[i];
        }
    }
    d->retired_count = out;
}

/* ==== Device lifecycle =========================================================================== */

static bool lnv_mtl_cb_is_lost_(id<MTLCommandBuffer> cb)
{
    NSError *err;
    if (cb == nil || cb.status != MTLCommandBufferStatusError) return false;
    err = cb.error;
    if (err == nil) return true;
    if ([err.domain isEqualToString:MTLCommandBufferErrorDomain]) {
        NSInteger code = err.code;
        if (code == MTLCommandBufferErrorTimeout || code == MTLCommandBufferErrorPageFault ||
            code == MTLCommandBufferErrorInternal || code == MTLCommandBufferErrorNotPermitted) {
            return true;
        }
#if defined(TARGET_OS_OSX) && TARGET_OS_OSX
        if (code == MTLCommandBufferErrorDeviceRemoved) return true;
#endif
    }
    return false;
}

static void lnv_mtl_note_cb_error_(LnvMtl_ *d, id<MTLCommandBuffer> cb, uint64_t frame, const char *what)
{
    if (cb == nil || cb.status != MTLCommandBufferStatusError) return;
    if (lnv_mtl_cb_is_lost_(cb)) {
        d->device_lost = true;
    } else {
        NSError *err = cb.error;
        const char *msg = err != nil ? [[err localizedDescription] UTF8String] : "unknown error";
        LNV_LOG_ERRORF(d->ctx, "gpu", "Metal: %s (frame %llu) failed (code %ld): %s", what,
                       (unsigned long long)frame, (long)(err != nil ? err.code : 0),
                       msg != NULL ? msg : "unknown error");
    }
}

static LnvResult lnv_mtl_check_lost_(const LnvMtl_ *d, const char *what)
{
    if (d->device_lost) {
        return lnv_context_fail(d->ctx, LNV_ERR_DEVICE_LOST, "Metal: device lost (%s)", what);
    }
    return LNV_OK;
}

static void lnv_mtl_poll_(LnvMtl_ *d)
{
    if (d->device_lost) return;
    while (d->pending_count != 0) {
        LnvMtlPendingFrame_ *e = &d->pending[d->pending_head];
        if (e->cb != nil) {
            MTLCommandBufferStatus st = e->cb.status;
            if (st != MTLCommandBufferStatusCompleted && st != MTLCommandBufferStatusError) break;
            if (st == MTLCommandBufferStatusError) lnv_mtl_note_cb_error_(d, e->cb, e->frame, "command buffer");
            LNV_MTL_RELEASE(e->cb);
        }
        /* Do not advance d->completed past a command buffer that failed with device loss (KI-154). */
        if (d->device_lost) break;
        d->completed = e->frame;
        d->pending_head = (d->pending_head + 1u) % LNV_MTL_MAX_PENDING_FRAMES;
        d->pending_count--;
    }
    lnv_mtl_collect_staging_(d, false);
}

static void lnv_mtl_forget_times_(LnvMtl_ *d)
{
    uint32_t i;
    for (i = 0; i < LNV_GPU_MAX_FRAMES_IN_FLIGHT; ++i) {
        LNV_MTL_RELEASE(d->times[i].first);
        LNV_MTL_RELEASE(d->times[i].last);
        d->times[i].frame = 0;
    }
}

static void lnv_mtl_release_device_(LnvMtl_ *d)
{
    @autoreleasepool {
        uint32_t i;
        for (i = 0; i < d->pending_count; ++i) {
            LnvMtlPendingFrame_ *e = &d->pending[(d->pending_head + i) % LNV_MTL_MAX_PENDING_FRAMES];
            LNV_MTL_RELEASE(e->cb);
        }
        d->pending_head = 0;
        d->pending_count = 0;
        LNV_MTL_RELEASE(d->active_cb);
        lnv_mtl_forget_times_(d);
        d->active_frame = 0;
        d->external_cb = nil;
        d->external_frame = 0;
        d->init_count = 0;
        lnv_mtl_collect_staging_(d, true);
        LNV_MTL_RELEASE(d->default_dss);
        LNV_MTL_RELEASE(d->queue);
        LNV_MTL_RELEASE(d->device);
        d->pipeline = NULL;
        d->compute_pipeline = NULL;
        d->ib = NULL;
        d->ib_offset = 0;
        memset(d->groups, 0, sizeof(d->groups));
        d->device_lost = false;
    }
}

static void lnv_mtl_device_release(void *self)
{
    lnv_mtl_release_device_(lnv_mtl_(self));
}

static void lnv_mtl_fill_caps_(LnvMtl_ *d)
{
    LnvGpuCaps *c = &d->caps;
    uint32_t samples;
    const char *name;
    memset(c, 0, sizeof(*c));
    c->size = (uint32_t)sizeof(*c);
    c->backend = LNV_GPU_BACKEND_METAL;
    c->shader_format = LNV_GPU_SHADER_MSL;
#if defined(TARGET_OS_SIMULATOR) && TARGET_OS_SIMULATOR
    c->max_texture_2d = 8192u;           /* and a descriptor of a larger one ends the program */
#else
    c->max_texture_2d = LNV_GPU_TEXTURE_SIZE_LIMIT;
#endif
    c->max_texture_array_layers = 2048u;
    c->uniform_offset_alignment = 256u;
    if (d->imported) {
        c->present_modes = 0u;
        c->tearing_supported = false;
    } else {
#if defined(TARGET_OS_OSX) && TARGET_OS_OSX
        c->present_modes = (1u << LNV_GPU_PRESENT_FIFO) | (1u << LNV_GPU_PRESENT_IMMEDIATE);
        c->tearing_supported = true;
#else
        c->present_modes = 1u << LNV_GPU_PRESENT_FIFO;
        c->tearing_supported = false;
#endif
    }
#if !(defined(TARGET_OS_SIMULATOR) && TARGET_OS_SIMULATOR)
    c->present_wait = true;    /* every drawable says when it was shown; the simulator's do not */
#endif
    c->software = false;
    c->external_texture_nv12 = true;   /* CVMetalTextureCacheCreateTextureFromImage -> lnv_gpu_texture_import_metal (RFC-0019 §2.3) */
    c->timestamp_queries = false;   /* KI-038: counters are sampled between passes only, and only by some GPUs */
    c->features = LNV_GPU_FEATURE_INDEPENDENT_BLEND | LNV_GPU_FEATURE_DRAW_BASE_VERTEX |
                  LNV_GPU_FEATURE_ANISOTROPY | LNV_GPU_FEATURE_DEPTH_CLIP_ZERO_TO_ONE |
                  LNV_GPU_FEATURE_TEXTURE_2D_ARRAY_RENDER_TARGET |
                  LNV_GPU_FEATURE_MSAA_RESOLVE | LNV_GPU_FEATURE_DEPTH_BIAS_CLAMP |
                  LNV_GPU_FEATURE_COMPUTE | LNV_GPU_FEATURE_STORAGE_BUFFERS |
                  LNV_GPU_FEATURE_INDIRECT_DRAW | LNV_GPU_FEATURE_VERTEX_STORAGE_BUFFERS;
#if !(defined(TARGET_OS_SIMULATOR) && TARGET_OS_SIMULATOR)
    /* The simulator is an Apple2 GPU: 31 textures for a function, and storage textures begin at LNV_MTL_STORAGE_TEX_BASE.
     * Every GPU that the backend takes (Apple4, Mac2) has at least 96. */
    c->features |= LNV_GPU_FEATURE_TEXTURE_CUBE_ARRAY | LNV_GPU_FEATURE_STORAGE_TEXTURES;
#endif
    if (!d->imported) {
        c->features |= LNV_GPU_FEAT_WIDE_SWAPCHAIN | LNV_GPU_FEAT_TRANSPARENT_SWAPCHAIN;
        if (@available(macOS 10.15, iOS 10.3, *)) c->features |= LNV_GPU_FEAT_FRAME_TIMING;
        if (@available(macOS 10.15, iOS 16.0, *)) c->hdr_output = true;
    }
    c->max_uniform_block_size = LNV_GPU_MAX_UNIFORM_SIZE;
    c->max_uniform_blocks_per_stage = LNV_GPU_MAX_UNIFORM_SLOTS;
    c->max_sampled_textures_per_stage = LNV_GPU_MAX_TEXTURE_SLOTS;
    c->max_samplers_per_stage = LNV_GPU_MAX_SAMPLER_SLOTS;
    c->max_anisotropy = 16u;
    c->storage_offset_alignment = 16u;
    c->max_storage_buffers_per_stage = LNV_GPU_MAX_STORAGE_SLOTS;
    c->max_storage_textures_per_stage = LNV_GPU_MAX_STORAGE_SLOTS;
    {
        MTLSize tg = d->device.maxThreadsPerThreadgroup;
        c->max_compute_workgroup_size[0] = (uint32_t)(tg.width > UINT32_MAX ? UINT32_MAX : tg.width);
        c->max_compute_workgroup_size[1] = (uint32_t)(tg.height > UINT32_MAX ? UINT32_MAX : tg.height);
        c->max_compute_workgroup_size[2] = (uint32_t)(tg.depth > UINT32_MAX ? UINT32_MAX : tg.depth);
        c->max_compute_workgroup_invocations = c->max_compute_workgroup_size[0];
        c->max_compute_workgroups[0] = 65535u;
        c->max_compute_workgroups[1] = 65535u;
        c->max_compute_workgroups[2] = 65535u;
    }
    c->max_msaa_samples = 1u;
    for (samples = 8u; samples > 1u; samples >>= 1) {
        if ([d->device supportsTextureSampleCount:(NSUInteger)samples]) {
            c->max_msaa_samples = samples;
            break;
        }
    }
#if defined(TARGET_OS_OSX) && TARGET_OS_OSX
    if (@available(macOS 11.0, *)) {
        c->bc_compression = d->device.supportsBCTextureCompression ? true : false;
    } else {
        c->bc_compression = true;
    }
#else
    c->bc_compression = false;
#endif
    c->astc_compression = [d->device supportsFamily:MTLGPUFamilyApple4] ? true : false;
    name = [d->device.name UTF8String];
    if (name != NULL) {
        (void)snprintf(c->device_name, sizeof(c->device_name), "%s", name);
    }
#if defined(TARGET_OS_OSX) && TARGET_OS_OSX
    if (d->device.hasUnifiedMemory) {
        c->shared_system_memory = (uint64_t)d->device.recommendedMaxWorkingSetSize;
    } else {
        c->dedicated_video_memory = (uint64_t)d->device.recommendedMaxWorkingSetSize;
    }
#else
    if (@available(iOS 16.0, *)) c->shared_system_memory = (uint64_t)d->device.recommendedMaxWorkingSetSize;
    else c->shared_system_memory = (uint64_t)[NSProcessInfo processInfo].physicalMemory;   /* one memory for both */
#endif
}

static bool lnv_mtl_device_supported_(id<MTLDevice> dev)
{
#if defined(TARGET_OS_OSX) && TARGET_OS_OSX
    return [dev supportsFamily:MTLGPUFamilyMac2] ? true : false;
#elif defined(TARGET_OS_SIMULATOR) && TARGET_OS_SIMULATOR
    LNV_UNUSED(dev);                 /* it answers for less than the graphics processor of the Mac behind it can do */
    return true;
#else
    return [dev supportsFamily:MTLGPUFamilyApple4] ? true : false;
#endif
}

static LnvResult lnv_mtl_open_(LnvMtl_ *d, uint32_t flags, const LnvGpuMetalImport *import)
{
    @autoreleasepool {
        id<MTLDevice> dev = nil;
        if (import != NULL) {
            id raw = (id)import->device;
            if (raw == nil || ![raw conformsToProtocol:@protocol(MTLDevice)]) {
                return lnv_context_fail(d->ctx, LNV_ERR_INVALID_ARGUMENT,
                                        "Metal: import->device is not an id<MTLDevice>");
            }
            dev = (id<MTLDevice>)raw;
            if (!lnv_mtl_device_supported_(dev)) {
                const char *name = [dev.name UTF8String];
                return lnv_context_fail(d->ctx, LNV_ERR_UNSUPPORTED,
                                        "Metal: device '%s' lacks the required GPU family (Mac2 / Apple4)",
                                        name != NULL ? name : "unknown");
            }
            d->device = [dev retain];
            d->queue = nil;
            d->imported = true;
            {
                MTLDepthStencilDescriptor *dsd = [[MTLDepthStencilDescriptor alloc] init];
                dsd.depthCompareFunction = MTLCompareFunctionAlways;
                dsd.depthWriteEnabled = NO;
                d->default_dss = [d->device newDepthStencilStateWithDescriptor:dsd];
                [dsd release];
            }
            lnv_mtl_fill_caps_(d);
            return LNV_OK;
        }
        if (flags & LNV_GPU_DEVICE_SOFTWARE) {
            return lnv_context_fail(d->ctx, LNV_ERR_UNSUPPORTED,
                                    "Metal: software devices are not supported (RFC-0006)");
        }
#if defined(TARGET_OS_OSX) && TARGET_OS_OSX
        if (flags & LNV_GPU_DEVICE_PREFER_LOW_POWER) {
            NSArray<id<MTLDevice>> *all = MTLCopyAllDevices();
            if (all != nil) {
                NSUInteger i, n = [all count];
                for (i = 0; i < n; ++i) {
                    id<MTLDevice> cand = [all objectAtIndex:i];
                    if (cand.isLowPower && lnv_mtl_device_supported_(cand)) {
                        dev = [cand retain];
                        break;
                    }
                }
                [all release];
            }
        }
#endif
        if (dev == nil) {
            dev = MTLCreateSystemDefaultDevice();
        }
        if (dev == nil) {
            return lnv_context_fail(d->ctx, LNV_ERR_UNSUPPORTED, "Metal: no Metal device is available");
        }
        if (!lnv_mtl_device_supported_(dev)) {
            const char *name = [dev.name UTF8String];
            (void)lnv_context_fail(d->ctx, LNV_ERR_UNSUPPORTED,
                                   "Metal: device '%s' lacks the required GPU family (Mac2 / Apple4)",
                                   name != NULL ? name : "unknown");
            LNV_MTL_RELEASE(dev);
            return LNV_ERR_UNSUPPORTED;
        }
        d->device = dev;
        d->queue = [dev newCommandQueue];
        if (d->queue == nil) {
            LNV_MTL_RELEASE(d->device);
            return lnv_context_fail(d->ctx, LNV_ERR_IO, "Metal: newCommandQueue returned nil");
        }
        if (d->debug) {
            d->queue.label = @"lnv-queue";
        }
        {
            MTLDepthStencilDescriptor *dsd = [[MTLDepthStencilDescriptor alloc] init];
            dsd.depthCompareFunction = MTLCompareFunctionAlways;
            dsd.depthWriteEnabled = NO;
            d->default_dss = [d->device newDepthStencilStateWithDescriptor:dsd];
            [dsd release];
        }
        lnv_mtl_fill_caps_(d);
        return LNV_OK;
    }
}

static LnvResult lnv_mtl_device_recreate(void *self, const void *import, uint64_t completed)
{
    LnvMtl_ *d = lnv_mtl_(self);
    const LnvGpuMetalImport *imp = (const LnvGpuMetalImport *)import;
    if ((imp != NULL) != d->imported) {
        return lnv_context_fail(d->ctx, LNV_ERR_INVALID_ARGUMENT, "Metal: %s",
                                d->imported ? "an imported device needs the host's new device"
                                            : "a created device cannot adopt a host device");
    }
    lnv_mtl_release_device_(d);
    d->completed = completed;
    return lnv_mtl_open_(d, d->create_flags, imp);
}

static void lnv_mtl_destroy(void *self)
{
    LnvMtl_ *d = lnv_mtl_(self);
    if (d == NULL) return;
    lnv_mtl_release_device_(d);
    while (d->tex_free != NULL) {
        LnvMtlTexture_ *t = d->tex_free;
        d->tex_free = t->next_free;
        lnv_free(d->allocator, t, sizeof(LnvMtlTexture_), LNV_ALIGNOF(LnvMtlTexture_));
    }
    if (d->inits != NULL) {
        lnv_free(d->allocator, d->inits, d->init_cap * sizeof(LnvMtlInitItem_), LNV_ALIGNOF(LnvMtlInitItem_));
    }
    if (d->retired != NULL) {
        lnv_free(d->allocator, d->retired, d->retired_cap * sizeof(LnvMtlRetiredStaging_),
                 LNV_ALIGNOF(LnvMtlRetiredStaging_));
    }
    lnv_free(d->allocator, d, sizeof(LnvMtl_), LNV_ALIGNOF(LnvMtl_));
}

static void lnv_mtl_caps(void *self, LnvGpuCaps *out)
{
    *out = lnv_mtl_(self)->caps;
}

static LnvGpuFormatFeatures lnv_mtl_format_features(void *self, LnvGpuFormat format)
{
    LnvMtl_ *d = lnv_mtl_(self);
    const LnvGpuFormatInfo *info = lnv_gpu_format_info(format);
    MTLPixelFormat pf = lnv_mtl_format_(format);
    LnvGpuFormatFeatures bits = 0u;
    if (info == NULL || pf == MTLPixelFormatInvalid) return 0u;
    if (format == LNV_GPU_FORMAT_D24_UNORM_S8_UINT && !lnv_mtl_depth24_supported_(d->device)) return 0u;
    if (lnv_gpu_format_is_depth_(format)) {
        bits |= LNV_GPU_FORMAT_FEATURE_DEPTH_STENCIL | LNV_GPU_FORMAT_FEATURE_SAMPLED | LNV_GPU_FORMAT_FEATURE_FILTERABLE;
        if (d->caps.max_msaa_samples > 1u) bits |= LNV_GPU_FORMAT_FEATURE_MSAA;
        return bits;
    }
    bits |= LNV_GPU_FORMAT_FEATURE_SAMPLED;
    if (info->filterable) bits |= LNV_GPU_FORMAT_FEATURE_FILTERABLE;
    if (info->renderable) bits |= LNV_GPU_FORMAT_FEATURE_RENDER_TARGET;
    if (info->blendable) bits |= LNV_GPU_FORMAT_FEATURE_BLENDABLE;
    if (!d->imported && lnv_mtl_swapchain_format_ok_(format)) bits |= LNV_GPU_FORMAT_FEATURE_SWAPCHAIN;
    if (info->renderable && d->caps.max_msaa_samples > 1u) {
        bits |= LNV_GPU_FORMAT_FEATURE_MSAA;
        if (!lnv_gpu_format_is_integer_(format)) bits |= LNV_GPU_FORMAT_FEATURE_MSAA_RESOLVE;
    }
    if (!info->srgb && (d->caps.features & LNV_GPU_FEATURE_STORAGE_TEXTURES) != 0u) {
        bits |= LNV_GPU_FORMAT_FEATURE_STORAGE;
    }
    return bits;
}

/* ==== Buffers ==================================================================================== */

static LnvResult lnv_mtl_buffer_create(void *self, const LnvGpuBufferDesc *desc, const void *initial, LnvGpuNative *out)
{
    LnvMtl_ *d = lnv_mtl_(self);
    if (d->device_lost) return lnv_mtl_check_lost_(d, "buffer_create");
    @autoreleasepool {
        LnvMtlBuffer_ *b;
        MTLResourceOptions opts;
        b = (LnvMtlBuffer_ *)lnv_alloc(d->allocator, sizeof(LnvMtlBuffer_), LNV_ALIGNOF(LnvMtlBuffer_));
        if (b == NULL) return lnv_context_fail(d->ctx, LNV_ERR_OUT_OF_MEMORY, "Metal: out of memory");
        memset(b, 0, sizeof(*b));
        b->memory = desc->memory;
        b->size = desc->byte_size;
        opts = (desc->memory == LNV_GPU_MEMORY_READBACK) ? MTLResourceStorageModeShared : MTLResourceStorageModePrivate;
        b->buffer = [d->device newBufferWithLength:(NSUInteger)desc->byte_size options:opts];
        if (b->buffer == nil) {
            lnv_free(d->allocator, b, sizeof(LnvMtlBuffer_), LNV_ALIGNOF(LnvMtlBuffer_));
            return lnv_context_fail(d->ctx, LNV_ERR_OUT_OF_MEMORY, "Metal: newBufferWithLength failed");
        }
        if (initial != NULL) {
            b->init_staging = [d->device newBufferWithBytes:initial
                                                     length:(NSUInteger)desc->byte_size
                                                    options:MTLResourceStorageModeShared];
            if (b->init_staging == nil || !lnv_mtl_add_init_(d, false, b)) {
                LNV_MTL_RELEASE(b->init_staging);
                LNV_MTL_RELEASE(b->buffer);
                lnv_free(d->allocator, b, sizeof(LnvMtlBuffer_), LNV_ALIGNOF(LnvMtlBuffer_));
                return lnv_context_fail(d->ctx, LNV_ERR_OUT_OF_MEMORY, "Metal: initial buffer upload out of memory");
            }
            b->init_pending = true;
        }
        *out = LNV_MTL_NATIVE(b);
        return LNV_OK;
    }
}

static LnvResult lnv_mtl_upload_buffer_create(void *self, uint64_t size, LnvGpuNative *out, void **out_mapped)
{
    LnvMtl_ *d = lnv_mtl_(self);
    if (d->device_lost) return lnv_mtl_check_lost_(d, "upload_buffer_create");
    @autoreleasepool {
        LnvMtlBuffer_ *b = (LnvMtlBuffer_ *)lnv_alloc(d->allocator, sizeof(LnvMtlBuffer_), LNV_ALIGNOF(LnvMtlBuffer_));
        if (b == NULL) return lnv_context_fail(d->ctx, LNV_ERR_OUT_OF_MEMORY, "Metal: out of memory");
        memset(b, 0, sizeof(*b));
        b->memory = LNV_GPU_MEMORY_UPLOAD;
        b->size = size;
        b->buffer = [d->device newBufferWithLength:(NSUInteger)size
                                           options:MTLResourceStorageModeShared | MTLResourceCPUCacheModeWriteCombined];
        if (b->buffer == nil) {
            lnv_free(d->allocator, b, sizeof(LnvMtlBuffer_), LNV_ALIGNOF(LnvMtlBuffer_));
            return lnv_context_fail(d->ctx, LNV_ERR_OUT_OF_MEMORY, "Metal: upload buffer allocation failed");
        }
        *out = LNV_MTL_NATIVE(b);
        *out_mapped = [b->buffer contents];
        return LNV_OK;
    }
}

static void lnv_mtl_buffer_destroy(void *self, LnvGpuNative n)
{
    LnvMtl_ *d = lnv_mtl_(self);
    LnvMtlBuffer_ *b = LNV_MTL_PTR(LnvMtlBuffer_, n);
    if (b->init_pending) {
        lnv_mtl_drop_init_(d, b);
        b->init_pending = false;
    }
    LNV_MTL_RELEASE(b->init_staging);
    LNV_MTL_RELEASE(b->buffer);
    lnv_free(d->allocator, b, sizeof(LnvMtlBuffer_), LNV_ALIGNOF(LnvMtlBuffer_));
}

static void lnv_mtl_upload_flush(void *self, LnvGpuNative n, uint64_t offset, uint64_t size)
{
    /* Shared storage mode is coherent on commit; no explicit flush is needed. */
    LNV_UNUSED(self);
    LNV_UNUSED(n);
    LNV_UNUSED(offset);
    LNV_UNUSED(size);
}

static LnvResult lnv_mtl_buffer_read(void *self, LnvGpuNative n, uint64_t offset, void *dst, uint64_t size)
{
    LnvMtl_ *d = lnv_mtl_(self);
    const LnvMtlBuffer_ *b = LNV_MTL_PTR(const LnvMtlBuffer_, n);
    const unsigned char *src;
    @autoreleasepool {
        lnv_mtl_poll_(d);
    }
    if (d->device_lost) return lnv_mtl_check_lost_(d, "buffer_read");
    src = (const unsigned char *)[b->buffer contents];
    memcpy(dst, src + offset, (size_t)size);
    return LNV_OK;
}

/* ==== Textures =================================================================================== */

static LnvMtlTexture_ *lnv_mtl_texture_alloc_(LnvMtl_ *d)
{
    LnvMtlTexture_ *t = d->tex_free;
    if (t != NULL) {
        d->tex_free = t->next_free;
    } else {
        t = (LnvMtlTexture_ *)lnv_alloc(d->allocator, sizeof(LnvMtlTexture_), LNV_ALIGNOF(LnvMtlTexture_));
        if (t == NULL) return NULL;
    }
    memset(t, 0, sizeof(*t));
    return t;
}

static void lnv_mtl_texture_free_(LnvMtl_ *d, LnvMtlTexture_ *t)
{
    if (t == NULL) return;
    if (t->init_pending) {
        lnv_mtl_drop_init_(d, t);
        t->init_pending = false;
    }
    LNV_MTL_RELEASE(t->init_staging);
    LNV_MTL_RELEASE(t->texture);
    memset(t, 0, sizeof(*t));
    t->next_free = d->tex_free;
    d->tex_free = t;
}

static LnvResult lnv_mtl_texture_create(void *self, const LnvGpuTextureDesc *desc, const LnvGpuTextureData *initial,
                                        LnvGpuNative *out)
{
    LnvMtl_ *d = lnv_mtl_(self);
    if (d->device_lost) return lnv_mtl_check_lost_(d, "texture_create");
    @autoreleasepool {
        MTLPixelFormat pf = lnv_mtl_format_(desc->format);
        MTLTextureDescriptor *td;
        MTLTextureUsage usage = 0;
        LnvMtlTexture_ *t;
        uint32_t sc = desc->sample_count != 0u ? desc->sample_count : 1u;
        if (pf == MTLPixelFormatInvalid ||
            (desc->format == LNV_GPU_FORMAT_D24_UNORM_S8_UINT && !lnv_mtl_depth24_supported_(d->device))) {
            return lnv_context_fail(d->ctx, LNV_ERR_UNSUPPORTED, "Metal: unsupported pixel format %u",
                                    (unsigned)desc->format);
        }
        if (sc > 1u && ![d->device supportsTextureSampleCount:(NSUInteger)sc]) {
            return lnv_context_fail(d->ctx, LNV_ERR_UNSUPPORTED, "Metal: device does not support %u MSAA samples",
                                    (unsigned)sc);
        }
        t = lnv_mtl_texture_alloc_(d);
        if (t == NULL) return lnv_context_fail(d->ctx, LNV_ERR_OUT_OF_MEMORY, "Metal: out of memory");
        t->format = desc->format;
        t->dimension = desc->dimension;
        t->width = desc->width;
        t->height = desc->height;
        t->mips = desc->mip_levels;
        t->layers = desc->array_layers;

        td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:pf
                                                               width:(NSUInteger)desc->width
                                                              height:(NSUInteger)desc->height
                                                           mipmapped:NO];
        td.mipmapLevelCount = (NSUInteger)desc->mip_levels;
        td.sampleCount = (NSUInteger)sc;
        if (sc > 1u) {
            td.textureType = MTLTextureType2DMultisample;
            td.arrayLength = 1u;
        } else if (desc->dimension == LNV_GPU_TEXTURE_DIMENSION_CUBE) {
            td.textureType = MTLTextureTypeCube;
            td.arrayLength = 1u;
        } else if (desc->dimension == LNV_GPU_TEXTURE_DIMENSION_CUBE_ARRAY) {
            td.textureType = MTLTextureTypeCubeArray;
            td.arrayLength = (NSUInteger)(desc->array_layers / 6u);
        } else if (desc->dimension == LNV_GPU_TEXTURE_DIMENSION_2D_ARRAY) {
            td.textureType = MTLTextureType2DArray;
            td.arrayLength = (NSUInteger)desc->array_layers;
        } else {
            td.textureType = MTLTextureType2D;
            td.arrayLength = 1u;
        }
        td.storageMode = MTLStorageModePrivate;
        if (desc->usage & LNV_GPU_TEXTURE_SAMPLED) usage |= MTLTextureUsageShaderRead;
        if (desc->usage & (LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_DEPTH_STENCIL)) usage |= MTLTextureUsageRenderTarget;
        if (desc->usage & LNV_GPU_TEXTURE_STORAGE) usage |= MTLTextureUsageShaderWrite;
        if (usage == 0) usage = MTLTextureUsageShaderRead;
        td.usage = usage;
        t->texture = [d->device newTextureWithDescriptor:td];
        if (t->texture == nil) {
            lnv_mtl_texture_free_(d, t);
            return lnv_context_fail(d->ctx, LNV_ERR_OUT_OF_MEMORY, "Metal: newTextureWithDescriptor failed");
        }

        if (initial != NULL) {
            const LnvGpuFormatInfo *info = lnv_gpu_format_info(desc->format);
            uint64_t row_bytes, pitch, slice, total = 0;
            unsigned char *dst_ptr;
            uint32_t layer, y;
            if (info == NULL) {
                lnv_mtl_texture_free_(d, t);
                return lnv_context_fail(d->ctx, LNV_ERR_INVALID_DATA, "Metal: unknown texture format");
            }
            row_bytes = (uint64_t)desc->width * info->bytes_per_pixel;
            /* Align row pitch to at least 4 bytes (and pixel size) for Metal blit copies. */
            pitch = (row_bytes + 3u) & ~(uint64_t)3u;
            if (lnv_mul_overflow_u64(pitch, desc->height, &slice) ||
                lnv_mul_overflow_u64(slice, desc->array_layers, &total)) {
                lnv_mtl_texture_free_(d, t);
                return lnv_context_fail(d->ctx, LNV_ERR_OVERFLOW, "Metal: initial texture size overflows");
            }
            t->init_staging = [d->device newBufferWithLength:(NSUInteger)total options:MTLResourceStorageModeShared];
            if (t->init_staging == nil) {
                lnv_mtl_texture_free_(d, t);
                return lnv_context_fail(d->ctx, LNV_ERR_OUT_OF_MEMORY, "Metal: initial texture staging out of memory");
            }
            dst_ptr = (unsigned char *)[t->init_staging contents];
            for (layer = 0; layer < desc->array_layers; ++layer) {
                unsigned char *layer_dst = dst_ptr + (uint64_t)layer * slice;
                for (y = 0; y < desc->height; ++y) {
                    memcpy(layer_dst + (uint64_t)y * pitch,
                           (const unsigned char *)initial[layer].data + (uint64_t)y * initial[layer].row_pitch,
                           (size_t)row_bytes);
                }
            }
            t->init_row_pitch = (uint32_t)pitch;
            t->init_slice_bytes = slice;
            if (!lnv_mtl_add_init_(d, true, t)) {
                lnv_mtl_texture_free_(d, t);
                return lnv_context_fail(d->ctx, LNV_ERR_OUT_OF_MEMORY, "Metal: out of memory");
            }
            t->init_pending = true;
        }
        *out = LNV_MTL_NATIVE(t);
        return LNV_OK;
    }
}

static void lnv_mtl_texture_destroy(void *self, LnvGpuNative n)
{
    lnv_mtl_texture_free_(lnv_mtl_(self), LNV_MTL_PTR(LnvMtlTexture_, n));
}

/* ==== Samplers & Shaders ========================================================================= */

static LnvResult lnv_mtl_sampler_create(void *self, const LnvGpuSamplerDesc *desc, LnvGpuNative *out)
{
    LnvMtl_ *d = lnv_mtl_(self);
    if (d->device_lost) return lnv_mtl_check_lost_(d, "sampler_create");
    @autoreleasepool {
        MTLSamplerDescriptor *sd = [[MTLSamplerDescriptor alloc] init];
        LnvMtlSampler_ *s;
        sd.minFilter = (desc->min_filter == LNV_GPU_FILTER_LINEAR) ? MTLSamplerMinMagFilterLinear
                                                                   : MTLSamplerMinMagFilterNearest;
        sd.magFilter = (desc->mag_filter == LNV_GPU_FILTER_LINEAR) ? MTLSamplerMinMagFilterLinear
                                                                   : MTLSamplerMinMagFilterNearest;
        sd.mipFilter = (desc->mip_filter == LNV_GPU_FILTER_LINEAR) ? MTLSamplerMipFilterLinear
                                                                   : MTLSamplerMipFilterNearest;
        sd.sAddressMode = lnv_mtl_address_(desc->address_u);
        sd.tAddressMode = lnv_mtl_address_(desc->address_v);
        sd.rAddressMode = lnv_mtl_address_(desc->address_w);
        sd.maxAnisotropy = desc->max_anisotropy > 1u ? (NSUInteger)desc->max_anisotropy : 1u;
        sd.lodMinClamp = desc->min_lod;
        sd.lodMaxClamp = (desc->min_lod == 0.0f && desc->max_lod == 0.0f) ? FLT_MAX : desc->max_lod;
        sd.compareFunction = (desc->compare != LNV_GPU_COMPARE_NONE) ? lnv_mtl_compare_(desc->compare)
                                                                     : MTLCompareFunctionNever;
        sd.normalizedCoordinates = YES;
        if (desc->debug_name != NULL && desc->debug_name[0] != '\0') {
            sd.label = [NSString stringWithUTF8String:desc->debug_name];
        }
        s = (LnvMtlSampler_ *)lnv_alloc(d->allocator, sizeof(LnvMtlSampler_), LNV_ALIGNOF(LnvMtlSampler_));
        if (s == NULL) {
            [sd release];
            return lnv_context_fail(d->ctx, LNV_ERR_OUT_OF_MEMORY, "Metal: out of memory");
        }
        memset(s, 0, sizeof(*s));
        s->state = [d->device newSamplerStateWithDescriptor:sd];
        [sd release];
        if (s->state == nil) {
            lnv_free(d->allocator, s, sizeof(LnvMtlSampler_), LNV_ALIGNOF(LnvMtlSampler_));
            return lnv_context_fail(d->ctx, LNV_ERR_IO, "Metal: newSamplerStateWithDescriptor failed");
        }
        *out = LNV_MTL_NATIVE(s);
        return LNV_OK;
    }
}

static void lnv_mtl_sampler_destroy(void *self, LnvGpuNative n)
{
    LnvMtl_ *d = lnv_mtl_(self);
    LnvMtlSampler_ *s = LNV_MTL_PTR(LnvMtlSampler_, n);
    LNV_MTL_RELEASE(s->state);
    lnv_free(d->allocator, s, sizeof(LnvMtlSampler_), LNV_ALIGNOF(LnvMtlSampler_));
}

static void lnv_mtl_resolve_slots_(const LnvGpuBindingDecl *decls, uint32_t count, uint32_t *out_slots)
{
    uint32_t i, j;
    for (i = 0; i < count; ++i) {
        LnvGpuBindingKind k = decls[i].kind;
        if (k == LNV_GPU_BINDING_STORAGE_BUFFER_RO || k == LNV_GPU_BINDING_STORAGE_BUFFER_RW) {
            uint32_t rank = 0u;
            for (j = 0; j < count; ++j) {
                LnvGpuBindingKind kj = decls[j].kind;
                if (kj != LNV_GPU_BINDING_STORAGE_BUFFER_RO && kj != LNV_GPU_BINDING_STORAGE_BUFFER_RW) continue;
                if (decls[j].group < decls[i].group ||
                    (decls[j].group == decls[i].group && decls[j].binding < decls[i].binding)) {
                    rank++;
                }
            }
            out_slots[i] = LNV_MTL_STORAGE_BUF_BASE + rank;
        } else if (k == LNV_GPU_BINDING_STORAGE_TEXTURE || k == LNV_GPU_BINDING_STORAGE_TEXTURE_ARRAY) {
            out_slots[i] = LNV_MTL_STORAGE_TEX_BASE + decls[i].slot;
        } else {
            out_slots[i] = decls[i].slot;
        }
    }
}

static LnvResult lnv_mtl_shader_create(void *self, const LnvGpuShaderDesc *desc, LnvGpuNative *out)
{
    LnvMtl_ *d = lnv_mtl_(self);
    if (d->device_lost) return lnv_mtl_check_lost_(d, "shader_create");
    @autoreleasepool {
        NSString *src;
        MTLCompileOptions *opts;
        NSError *err = nil;
        id<MTLLibrary> lib;
        id<MTLFunction> fn;
        const char *entry = (desc->entry_point != NULL && desc->entry_point[0] != '\0') ? desc->entry_point : "main";
        NSString *entry_ns;
        LnvMtlShader_ *s;
        const int64_t began = lnv_time_now_ns();

        src = [[NSString alloc] initWithBytes:desc->code length:desc->code_size encoding:NSUTF8StringEncoding];
        if (src == nil) {
            return lnv_context_fail(d->ctx, LNV_ERR_INVALID_ARGUMENT, "Metal: shader MSL source is not valid UTF-8");
        }
        opts = [[MTLCompileOptions alloc] init];
        opts.languageVersion = MTLLanguageVersion2_1;
        lib = [d->device newLibraryWithSource:src options:opts error:&err];
        [opts release];
        [src release];
        if (lib == nil) {
            const char *msg = err != nil ? [[err localizedDescription] UTF8String] : "unknown error";
            return lnv_context_fail(d->ctx, LNV_ERR_INVALID_DATA, "Metal: MSL compilation failed: %s",
                                    msg != NULL ? msg : "unknown error");
        }
        entry_ns = [NSString stringWithUTF8String:entry];
        fn = entry_ns != nil ? [lib newFunctionWithName:entry_ns] : nil;
        if (fn == nil) {
            LNV_MTL_RELEASE(lib);
            return lnv_context_fail(d->ctx, LNV_ERR_INVALID_ARGUMENT,
                                    "Metal: entry point '%s' not found in MSL library", entry);
        }
        LNV_LOG_DEBUGF(d->ctx, "gpu", "Metal: library in %.3f ms: %s", (double)(lnv_time_now_ns() - began) / 1e6,
                       desc->debug_name != NULL ? desc->debug_name : "");
        if (desc->debug_name != NULL && desc->debug_name[0] != '\0') {
            NSString *lbl = [NSString stringWithUTF8String:desc->debug_name];
            if (lbl != nil) {
                lib.label = lbl;
                fn.label = lbl;
            }
        }
        s = (LnvMtlShader_ *)lnv_alloc(d->allocator, sizeof(LnvMtlShader_), LNV_ALIGNOF(LnvMtlShader_));
        if (s == NULL) {
            LNV_MTL_RELEASE(fn);
            LNV_MTL_RELEASE(lib);
            return lnv_context_fail(d->ctx, LNV_ERR_OUT_OF_MEMORY, "Metal: out of memory");
        }
        memset(s, 0, sizeof(*s));
        s->stage = desc->stage;
        s->library = lib;
        s->function = fn;
        s->workgroup_size[0] = desc->workgroup_size[0];
        s->workgroup_size[1] = desc->workgroup_size[1];
        s->workgroup_size[2] = desc->workgroup_size[2];
        s->binding_count = desc->binding_count;
        if (desc->binding_count != 0) {
            memcpy(s->bindings, desc->bindings, desc->binding_count * sizeof(LnvGpuBindingDecl));
            lnv_mtl_resolve_slots_(s->bindings, s->binding_count, s->metal_slots);
        }
        *out = LNV_MTL_NATIVE(s);
        return LNV_OK;
    }
}

static void lnv_mtl_shader_destroy(void *self, LnvGpuNative n)
{
    LnvMtl_ *d = lnv_mtl_(self);
    LnvMtlShader_ *s = LNV_MTL_PTR(LnvMtlShader_, n);
    LNV_MTL_RELEASE(s->function);
    LNV_MTL_RELEASE(s->library);
    lnv_free(d->allocator, s, sizeof(LnvMtlShader_), LNV_ALIGNOF(LnvMtlShader_));
}

/* ==== Pipelines & Debug Names ==================================================================== */

static LnvResult lnv_mtl_pipeline_create(void *self, const LnvGpuPipelineDesc *desc, LnvGpuNative vsn, LnvGpuNative fsn,
                                         LnvGpuNative *out)
{
    LnvMtl_ *d = lnv_mtl_(self);
    const LnvMtlShader_ *vs = LNV_MTL_PTR(const LnvMtlShader_, vsn);
    const LnvMtlShader_ *fs = fsn != 0 ? LNV_MTL_PTR(const LnvMtlShader_, fsn) : NULL;
    if (d->device_lost) return lnv_mtl_check_lost_(d, "pipeline_create");
    @autoreleasepool {
        MTLRenderPipelineDescriptor *rpd = [[MTLRenderPipelineDescriptor alloc] init];
        NSError *err = nil;
        id<MTLRenderPipelineState> pso;
        id<MTLDepthStencilState> dss = nil;
        LnvMtlPipeline_ *p;
        int64_t began;
        uint32_t i;
        uint32_t sc = desc->sample_count != 0u ? desc->sample_count : 1u;

        rpd.vertexFunction = vs->function;
        rpd.fragmentFunction = (fs != NULL) ? fs->function : nil;
        rpd.rasterSampleCount = (NSUInteger)sc;
        if (desc->debug_name != NULL && desc->debug_name[0] != '\0') {
            rpd.label = [NSString stringWithUTF8String:desc->debug_name];
        }
        if (desc->attribute_count != 0) {
            MTLVertexDescriptor *vd = [MTLVertexDescriptor vertexDescriptor];
            for (i = 0; i < desc->vertex_buffer_count; ++i) {
                NSUInteger idx = LNV_MTL_VB_BASE + (NSUInteger)i;
                vd.layouts[idx].stride = (NSUInteger)desc->vertex_buffers[i].stride;
                vd.layouts[idx].stepFunction = (desc->vertex_buffers[i].step == LNV_GPU_STEP_INSTANCE)
                                                   ? MTLVertexStepFunctionPerInstance
                                                   : MTLVertexStepFunctionPerVertex;
                vd.layouts[idx].stepRate = 1u;
            }
            for (i = 0; i < desc->attribute_count; ++i) {
                const LnvGpuVertexAttribute *a = &desc->attributes[i];
                vd.attributes[a->location].format = lnv_mtl_vertex_format_(a->format);
                vd.attributes[a->location].offset = (NSUInteger)a->offset;
                vd.attributes[a->location].bufferIndex = LNV_MTL_VB_BASE + (NSUInteger)a->buffer;
            }
            rpd.vertexDescriptor = vd;
        }
        for (i = 0; i < desc->color_target_count; ++i) {
            const LnvGpuColorTarget *ct = &desc->color_targets[i];
            MTLRenderPipelineColorAttachmentDescriptor *ca = rpd.colorAttachments[i];
            ca.pixelFormat = lnv_mtl_format_(ct->format);
            ca.writeMask = lnv_mtl_write_mask_(ct->write_mask);
            ca.blendingEnabled = ct->blend.enabled ? YES : NO;
            if (ct->blend.enabled) {
                ca.sourceRGBBlendFactor = lnv_mtl_blend_(ct->blend.src_color);
                ca.destinationRGBBlendFactor = lnv_mtl_blend_(ct->blend.dst_color);
                ca.rgbBlendOperation = lnv_mtl_blend_op_(ct->blend.color_op);
                ca.sourceAlphaBlendFactor = lnv_mtl_blend_(ct->blend.src_alpha);
                ca.destinationAlphaBlendFactor = lnv_mtl_blend_(ct->blend.dst_alpha);
                ca.alphaBlendOperation = lnv_mtl_blend_op_(ct->blend.alpha_op);
            }
        }
        if (desc->depth_stencil != NULL && desc->depth_stencil->format != LNV_GPU_FORMAT_UNDEFINED) {
            const LnvGpuDepthStencilState *dsv = desc->depth_stencil;
            MTLPixelFormat dpf = lnv_mtl_format_(dsv->format);
            MTLDepthStencilDescriptor *dsd;
            if (dpf == MTLPixelFormatInvalid ||
                (dsv->format == LNV_GPU_FORMAT_D24_UNORM_S8_UINT && !lnv_mtl_depth24_supported_(d->device))) {
                [rpd release];
                return lnv_context_fail(d->ctx, LNV_ERR_UNSUPPORTED, "Metal: unsupported depth/stencil format %u",
                                        (unsigned)dsv->format);
            }
            rpd.depthAttachmentPixelFormat = dpf;
            if (lnv_gpu_format_has_stencil_(dsv->format)) rpd.stencilAttachmentPixelFormat = dpf;
            dsd = [[MTLDepthStencilDescriptor alloc] init];
            dsd.depthCompareFunction = dsv->depth_test ? lnv_mtl_compare_(dsv->depth_compare) : MTLCompareFunctionAlways;
            dsd.depthWriteEnabled = dsv->depth_write ? YES : NO;
            if (dsv->stencil_test) {
                MTLStencilDescriptor *front = [[MTLStencilDescriptor alloc] init];
                MTLStencilDescriptor *back = [[MTLStencilDescriptor alloc] init];
                front.stencilCompareFunction = lnv_mtl_compare_(dsv->stencil_front.compare);
                front.stencilFailureOperation = lnv_mtl_stencil_op_(dsv->stencil_front.fail_op);
                front.depthFailureOperation = lnv_mtl_stencil_op_(dsv->stencil_front.depth_fail_op);
                front.depthStencilPassOperation = lnv_mtl_stencil_op_(dsv->stencil_front.pass_op);
                front.readMask = dsv->stencil_read_mask;
                front.writeMask = dsv->stencil_write_mask;
                back.stencilCompareFunction = lnv_mtl_compare_(dsv->stencil_back.compare);
                back.stencilFailureOperation = lnv_mtl_stencil_op_(dsv->stencil_back.fail_op);
                back.depthFailureOperation = lnv_mtl_stencil_op_(dsv->stencil_back.depth_fail_op);
                back.depthStencilPassOperation = lnv_mtl_stencil_op_(dsv->stencil_back.pass_op);
                back.readMask = dsv->stencil_read_mask;
                back.writeMask = dsv->stencil_write_mask;
                dsd.frontFaceStencil = front;
                dsd.backFaceStencil = back;
                [front release];
                [back release];
            }
            dss = [d->device newDepthStencilStateWithDescriptor:dsd];
            [dsd release];
            if (dss == nil) {
                [rpd release];
                return lnv_context_fail(d->ctx, LNV_ERR_IO, "Metal: newDepthStencilStateWithDescriptor failed");
            }
        }
        began = lnv_time_now_ns();
        pso = [d->device newRenderPipelineStateWithDescriptor:rpd error:&err];
        [rpd release];
        if (pso == nil) {
            const char *msg = err != nil ? [[err localizedDescription] UTF8String] : "unknown error";
            LNV_MTL_RELEASE(dss);
            return lnv_context_fail(d->ctx, LNV_ERR_IO, "Metal: newRenderPipelineStateWithDescriptor failed: %s",
                                    msg != NULL ? msg : "unknown error");
        }
        LNV_LOG_DEBUGF(d->ctx, "gpu", "Metal: pipeline in %.3f ms: %s", (double)(lnv_time_now_ns() - began) / 1e6,
                       desc->debug_name != NULL ? desc->debug_name : "");
        p = (LnvMtlPipeline_ *)lnv_alloc(d->allocator, sizeof(LnvMtlPipeline_), LNV_ALIGNOF(LnvMtlPipeline_));
        if (p == NULL) {
            LNV_MTL_RELEASE(dss);
            LNV_MTL_RELEASE(pso);
            return lnv_context_fail(d->ctx, LNV_ERR_OUT_OF_MEMORY, "Metal: out of memory");
        }
        memset(p, 0, sizeof(*p));
        p->pso = pso;
        p->dss = dss;
        if (desc->depth_stencil != NULL && desc->depth_stencil->format != LNV_GPU_FORMAT_UNDEFINED) {
            p->depth_bias = (float)desc->depth_stencil->depth_bias;
            p->depth_bias_slope_scale = desc->depth_stencil->depth_bias_slope_scale;
            p->depth_bias_clamp = desc->depth_stencil->depth_bias_clamp;
        }
        p->primitive_type = lnv_mtl_topology_(desc->topology);
        p->cull_mode = lnv_mtl_cull_(desc->cull_mode);
        p->front_winding = (desc->front_face == LNV_GPU_FRONT_CW) ? MTLWindingClockwise : MTLWindingCounterClockwise;
        p->vs_binding_count = vs->binding_count;
        if (vs->binding_count != 0) {
            memcpy(p->vs_bindings, vs->bindings, vs->binding_count * sizeof(LnvGpuBindingDecl));
            memcpy(p->vs_slots, vs->metal_slots, vs->binding_count * sizeof(uint32_t));
        }
        if (fs != NULL) {
            p->ps_binding_count = fs->binding_count;
            if (fs->binding_count != 0) {
                memcpy(p->ps_bindings, fs->bindings, fs->binding_count * sizeof(LnvGpuBindingDecl));
                memcpy(p->ps_slots, fs->metal_slots, fs->binding_count * sizeof(uint32_t));
            }
        }
        *out = LNV_MTL_NATIVE(p);
        return LNV_OK;
    }
}

static void lnv_mtl_pipeline_destroy(void *self, LnvGpuNative n)
{
    LnvMtl_ *d = lnv_mtl_(self);
    LnvMtlPipeline_ *p = LNV_MTL_PTR(LnvMtlPipeline_, n);
    LNV_MTL_RELEASE(p->dss);
    LNV_MTL_RELEASE(p->pso);
    lnv_free(d->allocator, p, sizeof(LnvMtlPipeline_), LNV_ALIGNOF(LnvMtlPipeline_));
}

static LnvResult lnv_mtl_compute_pipeline_create(void *self, const LnvGpuComputePipelineDesc *desc, LnvGpuNative csn,
                                                 LnvGpuNative *out)
{
    LnvMtl_ *d = lnv_mtl_(self);
    const LnvMtlShader_ *cs = LNV_MTL_PTR(const LnvMtlShader_, csn);
    if (d->device_lost) return lnv_mtl_check_lost_(d, "compute_pipeline_create");
    @autoreleasepool {
        MTLComputePipelineDescriptor *cpd = [[MTLComputePipelineDescriptor alloc] init];
        NSError *err = nil;
        id<MTLComputePipelineState> pso;
        LnvMtlComputePipeline_ *p;
        cpd.computeFunction = cs->function;
        if (desc->debug_name != NULL && desc->debug_name[0] != '\0') {
            cpd.label = [NSString stringWithUTF8String:desc->debug_name];
        }
        pso = [d->device newComputePipelineStateWithDescriptor:cpd
                                                       options:MTLPipelineOptionNone
                                                    reflection:nil
                                                         error:&err];
        [cpd release];
        if (pso == nil) {
            const char *msg = err != nil ? [[err localizedDescription] UTF8String] : "unknown error";
            return lnv_context_fail(d->ctx, LNV_ERR_IO, "Metal: newComputePipelineStateWithDescriptor failed: %s",
                                    msg != NULL ? msg : "unknown error");
        }
        p = (LnvMtlComputePipeline_ *)lnv_alloc(d->allocator, sizeof(LnvMtlComputePipeline_),
                                                LNV_ALIGNOF(LnvMtlComputePipeline_));
        if (p == NULL) {
            LNV_MTL_RELEASE(pso);
            return lnv_context_fail(d->ctx, LNV_ERR_OUT_OF_MEMORY, "Metal: out of memory");
        }
        memset(p, 0, sizeof(*p));
        p->pso = pso;
        p->threads_per_group = MTLSizeMake((NSUInteger)cs->workgroup_size[0],
                                           (NSUInteger)cs->workgroup_size[1],
                                           (NSUInteger)cs->workgroup_size[2]);
        p->binding_count = cs->binding_count;
        if (cs->binding_count != 0u) {
            memcpy(p->bindings, cs->bindings, cs->binding_count * sizeof(LnvGpuBindingDecl));
            memcpy(p->slots, cs->metal_slots, cs->binding_count * sizeof(uint32_t));
        }
        *out = LNV_MTL_NATIVE(p);
        return LNV_OK;
    }
}

static void lnv_mtl_compute_pipeline_destroy(void *self, LnvGpuNative n)
{
    LnvMtl_ *d = lnv_mtl_(self);
    LnvMtlComputePipeline_ *p = LNV_MTL_PTR(LnvMtlComputePipeline_, n);
    LNV_MTL_RELEASE(p->pso);
    lnv_free(d->allocator, p, sizeof(LnvMtlComputePipeline_), LNV_ALIGNOF(LnvMtlComputePipeline_));
}

static void lnv_mtl_set_debug_name(void *self, LnvGpuObjectType type, LnvGpuNative n, const char *name)
{
    LNV_UNUSED(self);
    if (name == NULL || name[0] == '\0') return;
    @autoreleasepool {
        NSString *lbl = [NSString stringWithUTF8String:name];
        if (lbl == nil) return;
        switch (type) {
        case LNV_GPU_OBJECT_BUFFER:
            LNV_MTL_PTR(LnvMtlBuffer_, n)->buffer.label = lbl;
            break;
        case LNV_GPU_OBJECT_TEXTURE: {
            LnvMtlTexture_ *t = LNV_MTL_PTR(LnvMtlTexture_, n);
            if (!t->imported) t->texture.label = lbl;
            break;
        }
        /* Samplers and render pipeline states have immutable labels set at creation time; shaders
         * are named at creation too. */
        default:
            break;
        }
    }
}

/* ==== Execution ================================================================================== */

static void lnv_mtl_apply_bindings_(const LnvMtl_ *d, id<MTLRenderCommandEncoder> ren,
                                    const LnvGpuBindingDecl *decls, const uint32_t *slots, uint32_t count,
                                    bool is_vertex)
{
    uint32_t i;
    for (i = 0; i < count; ++i) {
        const LnvGpuBindingDecl *b = &decls[i];
        const LnvMtlGroup_ *g = &d->groups[b->group];
        LnvGpuNative obj = g->object[b->binding];
        NSUInteger slot = (NSUInteger)slots[i];
        if (b->kind == LNV_GPU_BINDING_UNIFORM_BUFFER || b->kind == LNV_GPU_BINDING_STORAGE_BUFFER_RO) {
            const LnvMtlBuffer_ *buf = LNV_MTL_PTR(const LnvMtlBuffer_, obj);
            NSUInteger off = (NSUInteger)g->offset[b->binding];
            if (is_vertex) [ren setVertexBuffer:buf->buffer offset:off atIndex:slot];
            else [ren setFragmentBuffer:buf->buffer offset:off atIndex:slot];
        } else if (b->kind == LNV_GPU_BINDING_TEXTURE || b->kind == LNV_GPU_BINDING_TEXTURE_ARRAY ||
                   b->kind == LNV_GPU_BINDING_TEXTURE_CUBE || b->kind == LNV_GPU_BINDING_TEXTURE_CUBE_ARRAY) {
            const LnvMtlTexture_ *tex = LNV_MTL_PTR(const LnvMtlTexture_, obj);
            if (is_vertex) [ren setVertexTexture:tex->texture atIndex:slot];
            else [ren setFragmentTexture:tex->texture atIndex:slot];
        } else if (b->kind == LNV_GPU_BINDING_SAMPLER) {
            const LnvMtlSampler_ *smp = LNV_MTL_PTR(const LnvMtlSampler_, obj);
            if (is_vertex) [ren setVertexSamplerState:smp->state atIndex:slot];
            else [ren setFragmentSamplerState:smp->state atIndex:slot];
        }
    }
}

static void lnv_mtl_before_draw_(const LnvMtl_ *d, id<MTLRenderCommandEncoder> ren)
{
    const LnvMtlPipeline_ *p = d->pipeline;
    if (p == NULL) return;
    if (p->vs_binding_count != 0) {
        lnv_mtl_apply_bindings_(d, ren, p->vs_bindings, p->vs_slots, p->vs_binding_count, true);
    }
    if (p->ps_binding_count != 0) {
        lnv_mtl_apply_bindings_(d, ren, p->ps_bindings, p->ps_slots, p->ps_binding_count, false);
    }
}

static void lnv_mtl_before_dispatch_(const LnvMtl_ *d, id<MTLComputeCommandEncoder> comp)
{
    const LnvMtlComputePipeline_ *p = d->compute_pipeline;
    uint32_t i;
    if (p == NULL) return;
    for (i = 0; i < p->binding_count; ++i) {
        const LnvGpuBindingDecl *b = &p->bindings[i];
        const LnvMtlGroup_ *g = &d->groups[b->group];
        LnvGpuNative obj = g->object[b->binding];
        NSUInteger slot = (NSUInteger)p->slots[i];
        if (b->kind == LNV_GPU_BINDING_UNIFORM_BUFFER || b->kind == LNV_GPU_BINDING_STORAGE_BUFFER_RO ||
            b->kind == LNV_GPU_BINDING_STORAGE_BUFFER_RW) {
            const LnvMtlBuffer_ *buf = LNV_MTL_PTR(const LnvMtlBuffer_, obj);
            [comp setBuffer:buf->buffer offset:(NSUInteger)g->offset[b->binding] atIndex:slot];
        } else if (b->kind == LNV_GPU_BINDING_TEXTURE || b->kind == LNV_GPU_BINDING_TEXTURE_ARRAY ||
                   b->kind == LNV_GPU_BINDING_TEXTURE_CUBE || b->kind == LNV_GPU_BINDING_TEXTURE_CUBE_ARRAY) {
            const LnvMtlTexture_ *tex = LNV_MTL_PTR(const LnvMtlTexture_, obj);
            [comp setTexture:tex->texture atIndex:slot];
        } else if (b->kind == LNV_GPU_BINDING_STORAGE_TEXTURE) {
            const LnvMtlTexture_ *tex = LNV_MTL_PTR(const LnvMtlTexture_, obj);
            uint32_t mip = g->mip_level[b->binding];
            uint32_t layer = g->array_layer[b->binding];
            if (tex->dimension == LNV_GPU_TEXTURE_DIMENSION_2D && mip == 0u && layer == 0u) {
                [comp setTexture:tex->texture atIndex:slot];
            } else {
                id<MTLTexture> view = [tex->texture newTextureViewWithPixelFormat:tex->texture.pixelFormat
                                                                      textureType:MTLTextureType2D
                                                                           levels:NSMakeRange((NSUInteger)mip, 1u)
                                                                           slices:NSMakeRange((NSUInteger)layer, 1u)];
                if (view != nil) {
                    [comp setTexture:view atIndex:slot];
                    [view release];
                }
            }
        } else if (b->kind == LNV_GPU_BINDING_STORAGE_TEXTURE_ARRAY) {
            const LnvMtlTexture_ *tex = LNV_MTL_PTR(const LnvMtlTexture_, obj);
            uint32_t mip = g->mip_level[b->binding];
            if (mip == 0u) {
                [comp setTexture:tex->texture atIndex:slot];
            } else {
                id<MTLTexture> view =
                    [tex->texture newTextureViewWithPixelFormat:tex->texture.pixelFormat
                                                    textureType:MTLTextureType2DArray
                                                         levels:NSMakeRange((NSUInteger)mip, 1u)
                                                         slices:NSMakeRange(0u, (NSUInteger)tex->layers)];
                if (view != nil) {
                    [comp setTexture:view atIndex:slot];
                    [view release];
                }
            }
        } else if (b->kind == LNV_GPU_BINDING_SAMPLER) {
            const LnvMtlSampler_ *smp = LNV_MTL_PTR(const LnvMtlSampler_, obj);
            [comp setSamplerState:smp->state atIndex:slot];
        }
    }
}

static void lnv_mtl_flush_inits_(LnvMtl_ *d, uint64_t frame, id<MTLBlitCommandEncoder> blit)
{
    size_t i;
    for (i = 0; i < d->init_count; ++i) {
        if (!d->inits[i].is_texture) {
            LnvMtlBuffer_ *b = (LnvMtlBuffer_ *)d->inits[i].target;
            [blit copyFromBuffer:b->init_staging
                    sourceOffset:0u
                        toBuffer:b->buffer
               destinationOffset:0u
                            size:(NSUInteger)b->size];
            lnv_mtl_retire_staging_(d, frame, b->init_staging);
            b->init_staging = nil;
            b->init_pending = false;
        } else {
            LnvMtlTexture_ *t = (LnvMtlTexture_ *)d->inits[i].target;
            uint32_t layer;
            MTLSize sz = MTLSizeMake((NSUInteger)t->width, (NSUInteger)t->height, 1u);
            MTLOrigin orig = MTLOriginMake(0u, 0u, 0u);
            for (layer = 0; layer < t->layers; ++layer) {
                [blit copyFromBuffer:t->init_staging
                        sourceOffset:(NSUInteger)((uint64_t)layer * t->init_slice_bytes)
                   sourceBytesPerRow:(NSUInteger)t->init_row_pitch
                 sourceBytesPerImage:0u
                          sourceSize:sz
                           toTexture:t->texture
                    destinationSlice:(NSUInteger)layer
                    destinationLevel:0u
                   destinationOrigin:orig];
            }
            lnv_mtl_retire_staging_(d, frame, t->init_staging);
            t->init_staging = nil;
            t->init_pending = false;
        }
    }
    d->init_count = 0;
}

static LnvResult lnv_mtl_execute(void *self, uint64_t frame, const LnvGpuCmd *cmds, size_t count)
{
    LnvMtl_ *d = lnv_mtl_(self);
    if (d->device_lost) return lnv_mtl_check_lost_(d, "execute");
    if (count == 0 && d->init_count == 0) return LNV_OK;
    @autoreleasepool {
        id<MTLCommandBuffer> cb;
        id<MTLBlitCommandEncoder> blit = nil;
        id<MTLRenderCommandEncoder> ren = nil;
        id<MTLComputeCommandEncoder> comp = nil;
        bool comp_dispatched = false;
        size_t i;
        if (d->imported) {
            if (d->external_cb == nil || d->external_frame != frame) {
                return lnv_context_fail(d->ctx, LNV_ERR_PRECONDITION,
                                        "Metal (imported device): call lnv_gpu_metal_set_command_buffer after "
                                        "lnv_gpu_begin_frame and before submitting");
            }
            cb = d->external_cb;
        } else {
            cb = [d->queue commandBuffer];
            if (cb == nil) {
                return lnv_context_fail(d->ctx, LNV_ERR_DEVICE_LOST, "Metal: commandBuffer returned nil");
            }
        }
        if (d->init_count != 0) {
            blit = [cb blitCommandEncoder];
            lnv_mtl_flush_inits_(d, frame, blit);
        }
        for (i = 0; i < count; ++i) {
            const LnvGpuCmd *c = &cmds[i];
            switch (c->type) {
            case LNV_GPU_CMD_BEGIN_PASS: {
                MTLRenderPassDescriptor *rpd = [MTLRenderPassDescriptor renderPassDescriptor];
                MTLViewport vp;
                MTLScissorRect sc;
                uint32_t k, n = c->u.begin_pass.count;
                if (blit != nil) {
                    [blit endEncoding];
                    blit = nil;
                }
                for (k = 0; k < n; ++k) {
                    const LnvGpuPassAttachment *a = &c->u.begin_pass.attachments[k];
                    const LnvMtlTexture_ *tex = LNV_MTL_PTR(const LnvMtlTexture_, a->texture);
                    MTLRenderPassColorAttachmentDescriptor *ca = rpd.colorAttachments[k];
                    ca.texture = tex->texture;
                    ca.level = (NSUInteger)a->mip_level;
                    ca.slice = (NSUInteger)a->array_layer;
                    ca.loadAction = (a->load == LNV_GPU_LOAD_CLEAR) ? MTLLoadActionClear
                                  : (a->load == LNV_GPU_LOAD_LOAD)  ? MTLLoadActionLoad
                                                                    : MTLLoadActionDontCare;
                    if (a->resolve_texture != 0) {
                        const LnvMtlTexture_ *rtex = LNV_MTL_PTR(const LnvMtlTexture_, a->resolve_texture);
                        ca.resolveTexture = rtex->texture;
                        ca.resolveLevel = (NSUInteger)a->resolve_mip;
                        ca.resolveSlice = (NSUInteger)a->resolve_layer;
                        ca.storeAction = (a->store == LNV_GPU_STORE_STORE) ? MTLStoreActionStoreAndMultisampleResolve
                                                                           : MTLStoreActionMultisampleResolve;
                    } else {
                        ca.storeAction = (a->store == LNV_GPU_STORE_DONT_CARE) ? MTLStoreActionDontCare : MTLStoreActionStore;
                    }
                    ca.clearColor = MTLClearColorMake((double)a->clear[0], (double)a->clear[1],
                                                      (double)a->clear[2], (double)a->clear[3]);
                }
                if (c->u.begin_pass.depth != NULL) {
                    const LnvGpuPassDepthAttachment *dp = c->u.begin_pass.depth;
                    const LnvMtlTexture_ *dtex = LNV_MTL_PTR(const LnvMtlTexture_, dp->texture);
                    MTLRenderPassDepthAttachmentDescriptor *da = rpd.depthAttachment;
                    da.texture = dtex->texture;
                    da.level = (NSUInteger)dp->mip_level;
                    da.slice = (NSUInteger)dp->array_layer;
                    da.loadAction = (dp->depth_load == LNV_GPU_LOAD_CLEAR) ? MTLLoadActionClear
                                  : (dp->depth_load == LNV_GPU_LOAD_LOAD)  ? MTLLoadActionLoad
                                                                           : MTLLoadActionDontCare;
                    da.storeAction = (dp->depth_store == LNV_GPU_STORE_DONT_CARE) ? MTLStoreActionDontCare : MTLStoreActionStore;
                    da.clearDepth = (double)dp->clear_depth;
                    if (lnv_gpu_format_has_stencil_(dtex->format)) {
                        MTLRenderPassStencilAttachmentDescriptor *sa = rpd.stencilAttachment;
                        sa.texture = dtex->texture;
                        sa.level = (NSUInteger)dp->mip_level;
                        sa.slice = (NSUInteger)dp->array_layer;
                        sa.loadAction = (dp->stencil_load == LNV_GPU_LOAD_CLEAR) ? MTLLoadActionClear
                                      : (dp->stencil_load == LNV_GPU_LOAD_LOAD)  ? MTLLoadActionLoad
                                                                                 : MTLLoadActionDontCare;
                        sa.storeAction = (dp->stencil_store == LNV_GPU_STORE_DONT_CARE) ? MTLStoreActionDontCare
                                                                                        : MTLStoreActionStore;
                        sa.clearStencil = (uint32_t)dp->clear_stencil;
                    }
                }
                ren = [cb renderCommandEncoderWithDescriptor:rpd];
                d->pass_width = c->u.begin_pass.width;
                d->pass_height = c->u.begin_pass.height;
                vp.originX = 0.0;
                vp.originY = 0.0;
                vp.width = (double)d->pass_width;
                vp.height = (double)d->pass_height;
                vp.znear = 0.0;
                vp.zfar = 1.0;
                [ren setViewport:vp];
                sc.x = 0u;
                sc.y = 0u;
                sc.width = (NSUInteger)d->pass_width;
                sc.height = (NSUInteger)d->pass_height;
                [ren setScissorRect:sc];
                [ren setStencilReferenceValue:0u];
                if (d->default_dss != nil) [ren setDepthStencilState:d->default_dss];
                d->pipeline = NULL;
                d->ib = NULL;
                d->ib_offset = 0;
                memset(d->groups, 0, sizeof(d->groups));
                break;
            }
            case LNV_GPU_CMD_END_PASS:
                if (ren != nil) {
                    [ren endEncoding];
                    ren = nil;
                }
                break;
            case LNV_GPU_CMD_SET_PIPELINE: {
                const LnvMtlPipeline_ *p = LNV_MTL_PTR(const LnvMtlPipeline_, c->u.set_pipeline.pipeline);
                id<MTLDepthStencilState> dss = (p->dss != nil) ? p->dss : d->default_dss;
                d->pipeline = p;
                [ren setRenderPipelineState:p->pso];
                if (dss != nil) [ren setDepthStencilState:dss];
                [ren setDepthBias:p->depth_bias slopeScale:p->depth_bias_slope_scale clamp:p->depth_bias_clamp];
                [ren setCullMode:p->cull_mode];
                [ren setFrontFacingWinding:p->front_winding];
                break;
            }
            case LNV_GPU_CMD_SET_VIEWPORT: {
                MTLViewport vp;
                vp.originX = (double)c->u.viewport.x;
                vp.originY = (double)c->u.viewport.y;
                vp.width = (double)c->u.viewport.width;
                vp.height = (double)c->u.viewport.height;
                vp.znear = (double)c->u.viewport.min_depth;
                vp.zfar = (double)c->u.viewport.max_depth;
                [ren setViewport:vp];
                break;
            }
            case LNV_GPU_CMD_SET_SCISSOR: {
                uint32_t sx = c->u.scissor.x;
                uint32_t sy = c->u.scissor.y;
                uint32_t sw = c->u.scissor.width;
                uint32_t sh = c->u.scissor.height;
                MTLScissorRect sc;
                if (sx > d->pass_width) sx = d->pass_width;
                if (sy > d->pass_height) sy = d->pass_height;
                if (sw > d->pass_width - sx) sw = d->pass_width - sx;
                if (sh > d->pass_height - sy) sh = d->pass_height - sy;
                sc.x = (NSUInteger)sx;
                sc.y = (NSUInteger)sy;
                sc.width = (NSUInteger)sw;
                sc.height = (NSUInteger)sh;
                [ren setScissorRect:sc];
                break;
            }
            case LNV_GPU_CMD_SET_STENCIL_REF:
                [ren setStencilReferenceValue:c->u.stencil_ref.reference];
                break;
            case LNV_GPU_CMD_SET_VERTEX_BUFFER: {
                const LnvMtlBuffer_ *b = LNV_MTL_PTR(const LnvMtlBuffer_, c->u.vertex_buffer.buffer);
                [ren setVertexBuffer:b->buffer
                              offset:(NSUInteger)c->u.vertex_buffer.offset
                             atIndex:LNV_MTL_VB_BASE + (NSUInteger)c->u.vertex_buffer.slot];
                break;
            }
            case LNV_GPU_CMD_SET_INDEX_BUFFER:
                d->ib = LNV_MTL_PTR(LnvMtlBuffer_, c->u.index_buffer.buffer);
                d->ib_offset = c->u.index_buffer.offset;
                d->ib_type = (c->u.index_buffer.format == LNV_GPU_INDEX_U16) ? MTLIndexTypeUInt16 : MTLIndexTypeUInt32;
                break;
            case LNV_GPU_CMD_SET_BIND_GROUP: {
                LnvMtlGroup_ *g = &d->groups[c->u.bind_group.group];
                uint32_t k;
                memset(g, 0, sizeof(*g));
                for (k = 0; k < c->u.bind_group.count; ++k) {
                    const LnvGpuResolvedBinding *rb = &c->u.bind_group.bindings[k];
                    g->kind[rb->binding] = rb->kind;
                    g->object[rb->binding] = rb->object;
                    g->offset[rb->binding] = rb->offset;
                    g->range[rb->binding] = rb->range;
                    g->mip_level[rb->binding] = rb->mip_level;
                    g->array_layer[rb->binding] = rb->array_layer;
                }
                break;
            }
            case LNV_GPU_CMD_DRAW:
                if (c->u.draw.vertex_count != 0 && c->u.draw.instance_count != 0) {
                    lnv_mtl_before_draw_(d, ren);
                    [ren drawPrimitives:d->pipeline->primitive_type
                            vertexStart:(NSUInteger)c->u.draw.first_vertex
                            vertexCount:(NSUInteger)c->u.draw.vertex_count
                          instanceCount:(NSUInteger)c->u.draw.instance_count
                           baseInstance:(NSUInteger)c->u.draw.first_instance];
                }
                break;
            case LNV_GPU_CMD_DRAW_INDEXED: {
                if (c->u.draw_indexed.index_count != 0 && c->u.draw_indexed.instance_count != 0) {
                    NSUInteger idx_bytes = (d->ib_type == MTLIndexTypeUInt16) ? 2u : 4u;
                    NSUInteger byte_off =
                        (NSUInteger)d->ib_offset + (NSUInteger)c->u.draw_indexed.first_index * idx_bytes;
                    lnv_mtl_before_draw_(d, ren);
                    [ren drawIndexedPrimitives:d->pipeline->primitive_type
                                    indexCount:(NSUInteger)c->u.draw_indexed.index_count
                                     indexType:d->ib_type
                                   indexBuffer:d->ib->buffer
                             indexBufferOffset:byte_off
                                 instanceCount:(NSUInteger)c->u.draw_indexed.instance_count
                                    baseVertex:(NSInteger)c->u.draw_indexed.base_vertex
                                  baseInstance:(NSUInteger)c->u.draw_indexed.first_instance];
                }
                break;
            }
            case LNV_GPU_CMD_DRAW_INDIRECT: {
                const LnvMtlBuffer_ *arg = LNV_MTL_PTR(const LnvMtlBuffer_, c->u.indirect.buffer);
                lnv_mtl_before_draw_(d, ren);
                [ren drawPrimitives:d->pipeline->primitive_type
                     indirectBuffer:arg->buffer
               indirectBufferOffset:(NSUInteger)c->u.indirect.offset];
                break;
            }
            case LNV_GPU_CMD_DRAW_INDEXED_INDIRECT: {
                const LnvMtlBuffer_ *arg = LNV_MTL_PTR(const LnvMtlBuffer_, c->u.indirect.buffer);
                lnv_mtl_before_draw_(d, ren);
                [ren drawIndexedPrimitives:d->pipeline->primitive_type
                                 indexType:d->ib_type
                               indexBuffer:d->ib->buffer
                         indexBufferOffset:(NSUInteger)d->ib_offset
                            indirectBuffer:arg->buffer
                      indirectBufferOffset:(NSUInteger)c->u.indirect.offset];
                break;
            }
            case LNV_GPU_CMD_BEGIN_COMPUTE_PASS:
                if (blit != nil) {
                    [blit endEncoding];
                    blit = nil;
                }
                comp = [cb computeCommandEncoder];
                d->compute_pipeline = NULL;
                memset(d->groups, 0, sizeof(d->groups));
                comp_dispatched = false;
                break;
            case LNV_GPU_CMD_END_COMPUTE_PASS:
                if (comp != nil) {
                    [comp endEncoding];
                    comp = nil;
                }
                d->compute_pipeline = NULL;
                comp_dispatched = false;
                break;
            case LNV_GPU_CMD_SET_COMPUTE_PIPELINE: {
                const LnvMtlComputePipeline_ *p = LNV_MTL_PTR(const LnvMtlComputePipeline_, c->u.set_pipeline.pipeline);
                d->compute_pipeline = p;
                [comp setComputePipelineState:p->pso];
                break;
            }
            case LNV_GPU_CMD_DISPATCH:
                if (c->u.dispatch.groups_x != 0u && c->u.dispatch.groups_y != 0u && c->u.dispatch.groups_z != 0u) {
                    if (comp_dispatched) {
                        if (@available(macOS 10.14, iOS 12.0, *)) {
                            [comp memoryBarrierWithScope:MTLBarrierScopeBuffers | MTLBarrierScopeTextures];
                        }
                    }
                    lnv_mtl_before_dispatch_(d, comp);
                    [comp dispatchThreadgroups:MTLSizeMake((NSUInteger)c->u.dispatch.groups_x,
                                                           (NSUInteger)c->u.dispatch.groups_y,
                                                           (NSUInteger)c->u.dispatch.groups_z)
                         threadsPerThreadgroup:d->compute_pipeline->threads_per_group];
                    comp_dispatched = true;
                }
                break;
            case LNV_GPU_CMD_DISPATCH_INDIRECT: {
                const LnvMtlBuffer_ *arg = LNV_MTL_PTR(const LnvMtlBuffer_, c->u.indirect.buffer);
                if (comp_dispatched) {
                    if (@available(macOS 10.14, iOS 12.0, *)) {
                        [comp memoryBarrierWithScope:MTLBarrierScopeBuffers | MTLBarrierScopeTextures];
                    }
                }
                lnv_mtl_before_dispatch_(d, comp);
                [comp dispatchThreadgroupsWithIndirectBuffer:arg->buffer
                                        indirectBufferOffset:(NSUInteger)c->u.indirect.offset
                                       threadsPerThreadgroup:d->compute_pipeline->threads_per_group];
                comp_dispatched = true;
                break;
            }
            case LNV_GPU_CMD_COPY_BUFFER: {
                const LnvMtlBuffer_ *src = LNV_MTL_PTR(const LnvMtlBuffer_, c->u.copy_buffer.src);
                const LnvMtlBuffer_ *dst = LNV_MTL_PTR(const LnvMtlBuffer_, c->u.copy_buffer.dst);
                if (blit == nil) blit = [cb blitCommandEncoder];
                [blit copyFromBuffer:src->buffer
                        sourceOffset:(NSUInteger)c->u.copy_buffer.src_offset
                            toBuffer:dst->buffer
                   destinationOffset:(NSUInteger)c->u.copy_buffer.dst_offset
                                size:(NSUInteger)c->u.copy_buffer.size];
                break;
            }
            case LNV_GPU_CMD_COPY_BUFFER_TO_TEXTURE: {
                const LnvMtlBuffer_ *src = LNV_MTL_PTR(const LnvMtlBuffer_, c->u.copy_texture.buffer);
                const LnvMtlTexture_ *tex = LNV_MTL_PTR(const LnvMtlTexture_, c->u.copy_texture.texture);
                const LnvGpuTextureRegion *rg = &c->u.copy_texture.region;
                if (blit == nil) blit = [cb blitCommandEncoder];
                [blit copyFromBuffer:src->buffer
                        sourceOffset:(NSUInteger)c->u.copy_texture.buffer_offset
                   sourceBytesPerRow:(NSUInteger)c->u.copy_texture.row_pitch
                 sourceBytesPerImage:0u
                          sourceSize:MTLSizeMake((NSUInteger)rg->width, (NSUInteger)rg->height, 1u)
                           toTexture:tex->texture
                    destinationSlice:(NSUInteger)rg->layer
                    destinationLevel:(NSUInteger)rg->mip
                   destinationOrigin:MTLOriginMake((NSUInteger)rg->x, (NSUInteger)rg->y, 0u)];
                break;
            }
            case LNV_GPU_CMD_COPY_TEXTURE_TO_BUFFER: {
                const LnvMtlTexture_ *tex = LNV_MTL_PTR(const LnvMtlTexture_, c->u.copy_texture.texture);
                const LnvMtlBuffer_ *dst = LNV_MTL_PTR(const LnvMtlBuffer_, c->u.copy_texture.buffer);
                const LnvGpuTextureRegion *rg = &c->u.copy_texture.region;
                if (blit == nil) blit = [cb blitCommandEncoder];
                [blit copyFromTexture:tex->texture
                          sourceSlice:(NSUInteger)rg->layer
                          sourceLevel:(NSUInteger)rg->mip
                         sourceOrigin:MTLOriginMake((NSUInteger)rg->x, (NSUInteger)rg->y, 0u)
                           sourceSize:MTLSizeMake((NSUInteger)rg->width, (NSUInteger)rg->height, 1u)
                             toBuffer:dst->buffer
                    destinationOffset:(NSUInteger)c->u.copy_texture.buffer_offset
               destinationBytesPerRow:(NSUInteger)c->u.copy_texture.row_pitch
             destinationBytesPerImage:0u];
                break;
            }
            case LNV_GPU_CMD_COPY_TEXTURE: {
                const LnvGpuCopyTexture *ct = c->u.copy_tex_to_tex;
                const LnvMtlTexture_ *src = LNV_MTL_PTR(const LnvMtlTexture_, ct->src);
                const LnvMtlTexture_ *dst = LNV_MTL_PTR(const LnvMtlTexture_, ct->dst);
                const LnvGpuTextureRegion *sr = &ct->src_region;
                const LnvGpuTextureRegion *dr = &ct->dst_region;
                if (blit == nil) blit = [cb blitCommandEncoder];
                [blit copyFromTexture:src->texture
                          sourceSlice:(NSUInteger)sr->layer
                          sourceLevel:(NSUInteger)sr->mip
                         sourceOrigin:MTLOriginMake((NSUInteger)sr->x, (NSUInteger)sr->y, 0u)
                           sourceSize:MTLSizeMake((NSUInteger)sr->width, (NSUInteger)sr->height, 1u)
                            toTexture:dst->texture
                     destinationSlice:(NSUInteger)dr->layer
                     destinationLevel:(NSUInteger)dr->mip
                    destinationOrigin:MTLOriginMake((NSUInteger)dr->x, (NSUInteger)dr->y, 0u)];
                break;
            }
            default:
                break;
            }
        }
        if (comp != nil) [comp endEncoding];
        if (ren != nil) [ren endEncoding];
        if (blit != nil) [blit endEncoding];
        if (!d->imported) {
            [cb commit];
            LNV_MTL_RELEASE(d->active_cb);
            d->active_cb = [cb retain];
            d->active_frame = frame;
            {
                LnvMtlFrameTime_ *t = &d->times[frame % LNV_GPU_MAX_FRAMES_IN_FLIGHT];
                if (t->frame == frame) {
                    if (t->first == nil) t->first = [cb retain];
                    LNV_MTL_RELEASE(t->last);
                    t->last = [cb retain];
                }
            }
        }
        return LNV_OK;
    }
}

/* ==== Timing of frames (RFC-0005) ================================================================ */

static LnvResult lnv_mtl_timing_create(void *self, uint32_t count)
{
    LNV_UNUSED(count);
    lnv_mtl_(self)->timed_until = 0.0;
    return LNV_OK;
}

static void lnv_mtl_timing_destroy(void *self)
{
    @autoreleasepool {
        lnv_mtl_forget_times_(lnv_mtl_(self));
    }
}

static LnvResult lnv_mtl_timing_begin_frame(void *self, uint64_t frame)
{
    LnvMtlFrameTime_ *t = &lnv_mtl_(self)->times[frame % LNV_GPU_MAX_FRAMES_IN_FLIGHT];
    @autoreleasepool {
        LNV_MTL_RELEASE(t->first);
        LNV_MTL_RELEASE(t->last);
    }
    t->frame = frame;
    return LNV_OK;
}

static LnvResult lnv_mtl_timing_end_frame(void *self, uint64_t frame)
{
    LNV_UNUSED(self);
    LNV_UNUSED(frame);
    return LNV_OK;
}

/* From where the GPU began with the frame to where it was done with it. It begins with the vertices of a frame while it still colors
 * the one before: that time is not counted, or a GPU that is busy all the time would seem to need twice as long. */
static LnvResult lnv_mtl_timing_read(void *self, uint64_t frame, uint64_t *out_ns, uint32_t count, bool *out_valid)
{
    LnvMtl_ *d = lnv_mtl_(self);
    LnvMtlFrameTime_ *t = &d->times[frame % LNV_GPU_MAX_FRAMES_IN_FLIGHT];
    *out_valid = false;
    if (t->frame != frame || count < 2u) return LNV_OK;
    t->frame = 0;
    @autoreleasepool {
        if (@available(macOS 10.15, iOS 10.3, *)) {
            if (t->first != nil && t->first.status == MTLCommandBufferStatusCompleted &&
                t->last.status == MTLCommandBufferStatusCompleted) {
                double begin = t->first.GPUStartTime, end = t->last.GPUEndTime;
                if (begin > 0.0 && end >= begin) {
                    if (begin < d->timed_until) begin = d->timed_until < end ? d->timed_until : end;
                    out_ns[0] = 0;
                    out_ns[1] = (uint64_t)((end - begin) * 1e9);
                    d->timed_until = end;
                    *out_valid = true;
                }
            }
        }
        LNV_MTL_RELEASE(t->first);
        LNV_MTL_RELEASE(t->last);
    }
    return LNV_OK;
}

/* ==== Frame completion =========================================================================== */

static LnvResult lnv_mtl_end_frame(void *self, uint64_t frame)
{
    LnvMtl_ *d = lnv_mtl_(self);
    if (d->imported) {
        d->external_cb = nil;
        d->external_frame = 0;
        /* In embedded mode the host reports completion via lnv_gpu_frame_completed rather than
         * backend polling. The common layer's lnv_gpu_begin_frame(N) guarantees that frame
         * (N - frames_in_flight) has already been reported complete before opening frame N
         * (returning LNV_ERR_BUSY otherwise), so (frame - d->fif) is a safe lower bound for
         * retiring our internal initial-data staging buffers. d->fif must match the common
         * layer's frames_in_flight (both default to 2 and reject values above
         * LNV_GPU_MAX_FRAMES_IN_FLIGHT). */
        if (frame > d->fif && frame - d->fif > d->completed) {
            d->completed = frame - d->fif;
        }
        @autoreleasepool {
            lnv_mtl_collect_staging_(d, false);
        }
        return LNV_OK;
    }
    @autoreleasepool {
        uint32_t slot;
        lnv_mtl_poll_(d);
        if (d->device_lost) return lnv_mtl_check_lost_(d, "end_frame");
        if (d->pending_count == LNV_MTL_MAX_PENDING_FRAMES) {
            LnvMtlPendingFrame_ *head = &d->pending[d->pending_head];
            if (head->cb != nil) [head->cb waitUntilCompleted];
            lnv_mtl_poll_(d);
            if (d->device_lost) return lnv_mtl_check_lost_(d, "end_frame");
        }
        slot = (d->pending_head + d->pending_count) % LNV_MTL_MAX_PENDING_FRAMES;
        d->pending[slot].frame = frame;
        if (d->active_frame == frame) {
            d->pending[slot].cb = d->active_cb;   /* transfers +1 ownership */
            d->active_cb = nil;
            d->active_frame = 0;
        } else {
            d->pending[slot].cb = nil;
        }
        d->pending_count++;
        lnv_mtl_poll_(d);
        if (d->device_lost) {
            return lnv_context_fail(d->ctx, LNV_ERR_DEVICE_LOST, "Metal: command buffer reported device loss");
        }
        return LNV_OK;
    }
}

static uint64_t lnv_mtl_completed_frame(void *self)
{
    LnvMtl_ *d = lnv_mtl_(self);
    @autoreleasepool {
        lnv_mtl_poll_(d);
    }
    return d->completed;
}

static LnvResult lnv_mtl_wait_frame(void *self, uint64_t frame)
{
    LnvMtl_ *d = lnv_mtl_(self);
    @autoreleasepool {
        lnv_mtl_poll_(d);
        while (d->completed < frame && d->pending_count != 0 && !d->device_lost) {
            LnvMtlPendingFrame_ *head = &d->pending[d->pending_head];
            if (head->cb != nil) [head->cb waitUntilCompleted];
            lnv_mtl_poll_(d);
        }
        if (d->device_lost) {
            return lnv_context_fail(d->ctx, LNV_ERR_DEVICE_LOST, "Metal: command buffer failed with device loss");
        }
        return LNV_OK;
    }
}

/* ==== Swapchains (Cocoa: NSView + CAMetalLayer; UIKit: UIView + CAMetalLayer) ==================== */

static void lnv_mtl_swapchain_drain_(LnvMtl_ *d, LnvMtlSwapchain_ *s)
{
    while (s->present_count != 0) {
        id<MTLCommandBuffer> cb = s->present_cb[s->present_head];
        MTLCommandBufferStatus st = cb.status;
        if (st != MTLCommandBufferStatusCompleted && st != MTLCommandBufferStatusError) break;
        if (st == MTLCommandBufferStatusError) lnv_mtl_note_cb_error_(d, cb, 0, "swapchain present");
        LNV_MTL_RELEASE(s->present_cb[s->present_head]);
        s->present_head = (s->present_head + 1u) % LNV_MTL_MAX_SWAPCHAIN_INFLIGHT;
        s->present_count--;
    }
}

#if defined(TARGET_OS_OSX) && TARGET_OS_OSX
static CGFloat lnv_mtl_view_scale_(id<LnvMtlCocoaView_> view)
{
    if (view != nil) {
        id<LnvMtlCocoaWindow_> win = [view window];
        if (win != nil) {
            CGFloat scale = [win backingScaleFactor];
            if (scale > 0.0) return scale;
        }
    }
    return (CGFloat)1.0;
}
#endif

static LnvResult lnv_mtl_swapchain_create(void *self, const LnvGpuSwapchainDesc *desc, LnvGpuNative *out,
                                          LnvGpuFormat *out_format)
{
    LnvMtl_ *d = lnv_mtl_(self);
    if (d->device_lost) return lnv_mtl_check_lost_(d, "swapchain_create");
    @autoreleasepool {
        LnvMtlSwapchain_ *s;
        LnvGpuFormat chosen = desc->format != LNV_GPU_FORMAT_UNDEFINED ? desc->format : LNV_GPU_FORMAT_BGRA8_UNORM;
        MTLPixelFormat pf;
        CAMetalLayer *layer = nil;
        LnvMtlFeedbackBox_ *box;
        bool owns_layer = false;
#if defined(TARGET_OS_OSX) && TARGET_OS_OSX
        id<LnvMtlCocoaView_> attached_view = nil;
#endif
        if (desc->surface.kind != LNV_MTL_SURFACE_KIND_) {
            return lnv_context_fail(d->ctx, LNV_ERR_UNSUPPORTED, "Metal: swapchains need a %s surface, not %s",
                                    lnv_native_surface_kind_name(LNV_MTL_SURFACE_KIND_),
                                    lnv_native_surface_kind_name(desc->surface.kind));
        }
        if (!lnv_mtl_swapchain_format_ok_(chosen)) {
            const LnvGpuFormatInfo *info = lnv_gpu_format_info(chosen);
            return lnv_context_fail(d->ctx, LNV_ERR_UNSUPPORTED,
                                    "Metal: CAMetalLayer does not support %s (use BGRA8_UNORM, BGRA8_UNORM_SRGB, or RGBA16_FLOAT)",
                                    info != NULL ? info->name : "this format");
        }
        pf = lnv_mtl_format_(chosen);
        if (desc->surface.layer != NULL) {
            id raw = (id)desc->surface.layer;
            if (![raw isKindOfClass:[CAMetalLayer class]]) {
                return lnv_context_fail(d->ctx, LNV_ERR_INVALID_ARGUMENT,
                                        "Metal: surface.layer is not a CAMetalLayer");
            }
            layer = [(CAMetalLayer *)raw retain];
        } else {
#if defined(TARGET_OS_OSX) && TARGET_OS_OSX
            Class nsview_cls;
            id raw_view = (id)desc->surface.window;
            id<LnvMtlCocoaView_> view;
            CALayer *existing_layer;
            if (![NSThread isMainThread]) {
                return lnv_context_fail(d->ctx, LNV_ERR_PRECONDITION,
                                        "Metal: NSView-only swapchain creation requires the main thread (pass surface.layer off the main thread)");
            }
            nsview_cls = NSClassFromString(@"NSView");
            if (raw_view == nil || nsview_cls == Nil || ![raw_view isKindOfClass:nsview_cls]) {
                return lnv_context_fail(d->ctx, LNV_ERR_INVALID_ARGUMENT,
                                        "Metal: cocoa surface.window must be an NSView");
            }
            view = (id<LnvMtlCocoaView_>)raw_view;
            existing_layer = [view layer];
            if (existing_layer != nil && [existing_layer isKindOfClass:[CAMetalLayer class]]) {
                layer = [(CAMetalLayer *)existing_layer retain];
            } else {
                layer = [[CAMetalLayer alloc] init];
                if (layer == nil) {
                    return lnv_context_fail(d->ctx, LNV_ERR_OUT_OF_MEMORY, "Metal: CAMetalLayer allocation failed");
                }
                layer.contentsScale = lnv_mtl_view_scale_(view);
                [view setWantsLayer:YES];
                [view setLayer:layer];
                owns_layer = true;
                attached_view = view;
            }
#else
            Class uiview_cls;
            id raw_view = (id)desc->surface.window;
            CALayer *own;
            if (![NSThread isMainThread]) {
                return lnv_context_fail(d->ctx, LNV_ERR_PRECONDITION,
                                        "Metal: a swapchain for a UIView alone is made on the main thread (pass surface.layer off the main thread)");
            }
            uiview_cls = NSClassFromString(@"UIView");
            if (raw_view == nil || uiview_cls == Nil || ![raw_view isKindOfClass:uiview_cls]) {
                return lnv_context_fail(d->ctx, LNV_ERR_INVALID_ARGUMENT, "Metal: uikit surface.window must be a UIView");
            }
            own = [(id<LnvMtlUIView_>)raw_view layer];
            if (own == nil || ![own isKindOfClass:[CAMetalLayer class]]) {
                return lnv_context_fail(d->ctx, LNV_ERR_INVALID_ARGUMENT,
                                        "Metal: the layer of the UIView is not a CAMetalLayer (say so in +layerClass, or pass surface.layer)");
            }
            layer = [(CAMetalLayer *)own retain];
#endif
        }

        layer.device = d->device;
        layer.pixelFormat = pf;
        layer.framebufferOnly = YES;
        layer.drawableSize = CGSizeMake((CGFloat)desc->width, (CGFloat)desc->height);
        /* One that is seen, one that waits for its turn, one to draw into, however many frames are in flight. With two an iPad with a display of
         * 120 Hz waited 15.7 ms for each of them: 60 frames a second. That not all three wait for their turn is up to swapchain_wait. */
        layer.maximumDrawableCount = 3u;
        layer.allowsNextDrawableTimeout = YES;
        /* An application that has given its layer a colour space has done so for what it draws. */
        if (layer.colorspace == NULL && chosen != LNV_GPU_FORMAT_RGBA16_FLOAT) (void)lnv_mtl_layer_color_(layer, LNV_GPU_COLOR_SPACE_SRGB);
#if defined(TARGET_OS_OSX) && TARGET_OS_OSX
        layer.displaySyncEnabled = (desc->present_mode == LNV_GPU_PRESENT_IMMEDIATE) ? NO : YES;
#endif

        box = [[LnvMtlFeedbackBox_ alloc] init];
        s = box != nil ? (LnvMtlSwapchain_ *)lnv_alloc(d->allocator, sizeof(LnvMtlSwapchain_), LNV_ALIGNOF(LnvMtlSwapchain_)) : NULL;
        if (s == NULL) {
            LNV_MTL_RELEASE(box);
#if defined(TARGET_OS_OSX) && TARGET_OS_OSX
            if (owns_layer && attached_view != nil && [attached_view layer] == layer) {
                [attached_view setLayer:nil];
            }
#endif
            LNV_MTL_RELEASE(layer);
            return lnv_context_fail(d->ctx, LNV_ERR_OUT_OF_MEMORY, "Metal: out of memory");
        }
        memset(s, 0, sizeof(*s));
        s->display_box = box;
        s->layer = layer;
        s->layer_opaque = layer.opaque ? true : false;
        layer.opaque = desc->alpha_mode == LNV_GPU_ALPHA_PREMULTIPLIED ? NO : YES;      /* YES: the alpha that is drawn means nothing */
        s->format = chosen;
        s->present_mode = desc->present_mode;
        s->width = desc->width;
        s->height = desc->height;
        s->owns_layer = owns_layer;
#if defined(TARGET_OS_OSX) && TARGET_OS_OSX
        s->attached_view = attached_view;
#endif
        s->max_in_flight = (d->fif >= 1u && d->fif <= LNV_MTL_MAX_SWAPCHAIN_INFLIGHT) ? d->fif : 2u;
        *out = LNV_MTL_NATIVE(s);
        if (out_format != NULL) *out_format = chosen;
        return LNV_OK;
    }
}

#if defined(TARGET_OS_OSX) && TARGET_OS_OSX
/* Whether the layer is that of a view in a window that has been hidden. */
static bool lnv_mtl_layer_is_hidden_(CAMetalLayer *layer)
{
    id owner = (id)layer.delegate;      /* the view, if it is the layer of one */
    id<LnvMtlCocoaWindow_> window = nil;
    if ([NSThread isMainThread] && [owner respondsToSelector:@selector(window)]) window = [(id<LnvMtlCocoaView_>)owner window];
    return window != nil && ![window isVisible];
}

/* The system keeps the last picture of a window that is closed for as long as the program runs, whatever is released and in whatever order: 420 KB
 * for 400 x 240 on macOS 26, also without any of our code. It only gives it back when a smaller one has come after it, and that one has to get there
 * before the system learns that the layer has left its window, which is at the end of this turn of the main loop (KI-2314). So the layer gets one of
 * a single pixel now. */
static void lnv_mtl_forget_picture_(CAMetalLayer *layer, id<MTLCommandQueue> queue)
{
    MTLRenderPassDescriptor *pass;
    id<CAMetalDrawable> drawable;
    id<MTLCommandBuffer> cb;
    layer.displaySyncEnabled = NO;              /* does not wait for the screen; the next swapchain sets it anew */
    layer.drawableSize = CGSizeMake(1.0, 1.0);
    drawable = [layer nextDrawable];
    cb = drawable != nil ? [queue commandBuffer] : nil;
    if (cb == nil) return;
    pass = [MTLRenderPassDescriptor renderPassDescriptor];
    pass.colorAttachments[0].texture = drawable.texture;
    pass.colorAttachments[0].loadAction = MTLLoadActionClear;
    pass.colorAttachments[0].storeAction = MTLStoreActionStore;
    [[cb renderCommandEncoderWithDescriptor:pass] endEncoding];
    [cb presentDrawable:drawable];
    [cb commit];
    [cb waitUntilCompleted];
}
#endif

static void lnv_mtl_swapchain_destroy(void *self, LnvGpuNative n)
{
    LnvMtl_ *d = lnv_mtl_(self);
    LnvMtlSwapchain_ *s = LNV_MTL_PTR(LnvMtlSwapchain_, n);
    @autoreleasepool {
        uint32_t i;
        for (i = 0; i < s->present_count; ++i) {
            uint32_t idx = (s->present_head + i) % LNV_MTL_MAX_SWAPCHAIN_INFLIGHT;
            if (!d->device_lost && s->present_cb[idx] != nil) {
                [s->present_cb[idx] waitUntilCompleted];
            }
            LNV_MTL_RELEASE(s->present_cb[idx]);
        }
        s->present_head = 0;
        s->present_count = 0;
        s->back.texture = nil;
        LNV_MTL_RELEASE(s->drawable);
        LNV_MTL_RELEASE(s->display_box);
        if (s->with_layer) s->layer.presentsWithTransaction = NO;
        if (s->color_space != LNV_GPU_COLOR_SPACE_SRGB) (void)lnv_mtl_layer_color_(s->layer, LNV_GPU_COLOR_SPACE_SRGB);   /* the next one begins with it */
        s->feedback_enabled = false;
        s->layer.opaque = s->layer_opaque ? YES : NO;
#if defined(TARGET_OS_OSX) && TARGET_OS_OSX
        {
            const bool ours = s->owns_layer && s->attached_view != nil && [s->attached_view layer] == s->layer;
            const bool unseen = ours || lnv_mtl_layer_is_hidden_(s->layer);       /* in a window that is shown the last picture stays */
            if (ours) [s->attached_view setLayer:nil];
            if (unseen && !d->device_lost) lnv_mtl_forget_picture_(s->layer, d->queue);
        }
        s->attached_view = nil;
#endif
        LNV_MTL_RELEASE(s->layer);
    }
    lnv_free(d->allocator, s, sizeof(LnvMtlSwapchain_), LNV_ALIGNOF(LnvMtlSwapchain_));
}

static LnvResult lnv_mtl_swapchain_resize(void *self, LnvGpuNative n, uint32_t width, uint32_t height)
{
    LnvMtlSwapchain_ *s = LNV_MTL_PTR(LnvMtlSwapchain_, n);
    LNV_UNUSED(self);
    @autoreleasepool {
        s->width = width;
        s->height = height;
        s->slot_ready = false;
        s->back.texture = nil;
        LNV_MTL_RELEASE(s->drawable);
#if defined(TARGET_OS_OSX) && TARGET_OS_OSX
        if (s->owns_layer && s->attached_view != nil) {
            s->layer.contentsScale = lnv_mtl_view_scale_(s->attached_view);
        }
#endif
        if (width != 0 && height != 0) {
            const CGSize want = CGSizeMake((CGFloat)width, (CGFloat)height);
            if (s->layer.drawableSize.width != want.width || s->layer.drawableSize.height != want.height) {
                s->layer.drawableSize = want;
            }
        }
    }
    return LNV_OK;
}

static uint32_t lnv_mtl_surface_color_spaces(void *self, const LnvNativeSurface *surface, LnvGpuNative swapchain)
{
    const uint32_t srgb = 1u << LNV_GPU_COLOR_SPACE_SRGB, p3 = 1u << LNV_GPU_COLOR_SPACE_DISPLAY_P3;
    LNV_UNUSED(swapchain);
    if (surface->kind != LNV_MTL_SURFACE_KIND_) return srgb;
    return srgb | p3 | (lnv_mtl_(self)->caps.hdr_output ? 1u << LNV_GPU_COLOR_SPACE_SCRGB_LINEAR : 0u);
}

/* The layer converts to the colours of the screen, whatever that is. Its pictures stay as many as they are, and those that wait to be seen
 * are seen: only new ones have the new format. */
static LnvResult lnv_mtl_swapchain_set_color_space(void *self, LnvGpuNative n, LnvGpuFormat format, LnvGpuColorSpace color_space,
                                                   LnvGpuFormat *out_format)
{
    LnvMtl_ *d = lnv_mtl_(self);
    LnvMtlSwapchain_ *s = LNV_MTL_PTR(LnvMtlSwapchain_, n);
    const bool linear = color_space == LNV_GPU_COLOR_SPACE_SCRGB_LINEAR;
    const LnvGpuFormat chosen = format != LNV_GPU_FORMAT_UNDEFINED ? format : linear ? LNV_GPU_FORMAT_RGBA16_FLOAT : LNV_GPU_FORMAT_BGRA8_UNORM;
    if ((linear && !d->caps.hdr_output) || !lnv_mtl_swapchain_format_ok_(chosen)) {
        return lnv_context_fail(d->ctx, LNV_ERR_UNSUPPORTED, "Metal: no swapchain with color space %u and this format", (unsigned)color_space);
    }
    @autoreleasepool {
        const BOOL had_tx = s->layer.presentsWithTransaction;
        bool ok;
        [CATransaction begin];
        [CATransaction setDisableActions:YES];
        ok = lnv_mtl_layer_color_(s->layer, color_space);
        if (ok) {
            s->layer.pixelFormat = lnv_mtl_format_(chosen);
            /* A picture goes to the screen when it is ready, the layer when its transaction is over: the old picture would be shown with
             * the new colours for a frame, or the other way round. Once, they go together. If Platform already asked for the transaction
             * (live resize), keep it under Platform's ownership so present does not turn it back off mid-drag (KI-2412). */
            if (!had_tx) s->layer.presentsWithTransaction = YES;
        }
        [CATransaction commit];
        if (!ok) return lnv_context_fail(d->ctx, LNV_ERR_OUT_OF_MEMORY, "Metal: no color space %u", (unsigned)color_space);
        if (!had_tx) s->with_layer = true;
        s->back.texture = nil;
        LNV_MTL_RELEASE(s->drawable);
        s->format = chosen;
        s->color_space = color_space;
        *out_format = chosen;
        return LNV_OK;
    }
}

static LnvResult lnv_mtl_swapchain_wait(void *self, LnvGpuNative n, int64_t timeout_ns)
{
    LnvMtl_ *d = lnv_mtl_(self);
    LnvMtlSwapchain_ *s = LNV_MTL_PTR(LnvMtlSwapchain_, n);
    @autoreleasepool {
        const int64_t begin = lnv_time_now_ns();
        for (;;) {
            const bool sync_tx = s->with_layer || s->layer.presentsWithTransaction;
            bool idle;
            int64_t left;
            lnv_mtl_swapchain_drain_(d, s);
            if (d->device_lost) {
                return lnv_context_fail(d->ctx, LNV_ERR_DEVICE_LOST, "Metal: device lost during swapchain wait");
            }
            if (s->slot_ready) return LNV_OK;
            left = timeout_ns < 0 ? LNV_NS_PER_SEC : timeout_ns - (lnv_time_now_ns() - begin);   /* a second: ask again after it */
            if (left < 0) left = 0;
            idle = s->present_count < s->max_in_flight;
            /* With presentsWithTransaction (live resize, color-space change), presentedHandler cannot fire before the caller returns
             * and Core Animation commits the transaction; waiting on display_box would stall for LNV_MTL_QUEUE_PATIENCE_NS_ (KI-2412).
             * GPU command-buffer completion (present_count < max_in_flight) still bounds in-flight work. */
            if (idle && (s->present_mode == LNV_GPU_PRESENT_IMMEDIATE || sync_tx || [s->display_box roomWithin:left])) {
                s->slot_ready = true;
                return LNV_OK;
            }
            if (timeout_ns >= 0 && lnv_time_now_ns() - begin >= timeout_ns) return LNV_ERR_TIMEOUT;
            if (idle) continue;
            if (timeout_ns < 0) [s->present_cb[s->present_head] waitUntilCompleted];
            else lnv_sleep_ns(left < 500000 ? left : 500000);
        }
    }
}

static LnvResult lnv_mtl_swapchain_acquire(void *self, LnvGpuNative n, LnvGpuNative *out_texture,
                                           uint32_t *out_width, uint32_t *out_height)
{
    LnvMtl_ *d = lnv_mtl_(self);
    LnvMtlSwapchain_ *s = LNV_MTL_PTR(LnvMtlSwapchain_, n);
    if (d->device_lost) return lnv_mtl_check_lost_(d, "swapchain_acquire");
    @autoreleasepool {
        id<CAMetalDrawable> drawable;
        id<MTLTexture> tex;
        CGSize want;
        s->slot_ready = false;
        if (s->width == 0 || s->height == 0) return LNV_ERR_BUSY;
        s->back.texture = nil;
        LNV_MTL_RELEASE(s->drawable);
        want = CGSizeMake((CGFloat)s->width, (CGFloat)s->height);
        if (s->layer.drawableSize.width != want.width || s->layer.drawableSize.height != want.height) {
            s->layer.drawableSize = want;
        }
        drawable = [s->layer nextDrawable];
        if (drawable == nil) return LNV_ERR_BUSY;
        tex = drawable.texture;
        if (tex == nil || tex.width == 0 || tex.height == 0) return LNV_ERR_BUSY;
        s->drawable = [drawable retain];
        memset(&s->back, 0, sizeof(s->back));
        s->back.texture = tex;   /* borrowed from s->drawable */
        s->back.format = s->format;
        s->back.dimension = LNV_GPU_TEXTURE_DIMENSION_2D;
        s->back.width = (uint32_t)tex.width;
        s->back.height = (uint32_t)tex.height;
        s->back.mips = 1u;
        s->back.layers = 1u;
        *out_texture = LNV_MTL_NATIVE(&s->back);
        *out_width = s->back.width;
        *out_height = s->back.height;
        return LNV_OK;
    }
}

static LnvResult lnv_mtl_swapchain_present(void *self, LnvGpuNative n)
{
    LnvMtl_ *d = lnv_mtl_(self);
    LnvMtlSwapchain_ *s = LNV_MTL_PTR(LnvMtlSwapchain_, n);
    @autoreleasepool {
        id<MTLCommandBuffer> cb;
        uint32_t slot;
        if (s->drawable == nil) {
            return lnv_context_fail(d->ctx, LNV_ERR_PRECONDITION, "Metal: swapchain_present without an acquired drawable");
        }
        cb = [d->queue commandBuffer];
        if (cb == nil) {
            s->back.texture = nil;
            LNV_MTL_RELEASE(s->drawable);
            return lnv_context_fail(d->ctx, LNV_ERR_DEVICE_LOST, "Metal: commandBuffer returned nil on present");
        }
        {
            const bool sync_tx = s->with_layer || s->layer.presentsWithTransaction;
#if !(defined(TARGET_OS_SIMULATOR) && TARGET_OS_SIMULATOR)   /* its MTLDrawable does not say when it was shown */
            const uint64_t present_id = s->feedback_enabled ? s->next_feedback_present++ : 0u;
            if (!sync_tx || present_id != 0u) {
                /* Under MRC, Block_copy retains captured ObjC objects automatically and releases on block dealloc.
                 * Transaction-bound presents are paced by Core Animation's transaction commit, not LnvMtlQueue_, so
                 * counting them in display_box would stall swapchain_wait before the transaction commits (KI-2412). */
                LnvMtlFeedbackBox_ *box = s->display_box;
                const uint64_t given = sync_tx ? 0u : [box give];
                [s->drawable addPresentedHandler:^(id<MTLDrawable> presentedDrawable) {
                    CFTimeInterval pt = presentedDrawable.presentedTime;
                    int64_t display_ns = -1;
                    uint32_t flags = 0u;
                    if (given != 0u) [box gone:given seen:pt > 0.0];
                    if (present_id == 0u) return;
                    if (pt <= 0.0) {
                        flags = LNV_GPU_PRESENT_FEEDBACK_DROPPED;
                    } else {
                        CFTimeInterval now_ca = 0.0;
                        int64_t now_lnv = 0, best_span = INT64_MAX;
                        double delta_ns;
                        int attempt;
                        for (attempt = 0; attempt < 4; ++attempt) {
                            int64_t t0 = lnv_time_now_ns();
                            CFTimeInterval ca = CACurrentMediaTime();
                            int64_t t1 = lnv_time_now_ns();
                            int64_t span = (t1 >= t0) ? (t1 - t0) : INT64_MAX;
                            if (span < best_span) {
                                best_span = span;
                                now_ca = ca;
                                now_lnv = t0 + (span / 2);
                            }
                            if (best_span <= 200000) break;
                        }
                        delta_ns = (pt - now_ca) * 1e9;
                        if (isfinite(delta_ns) && fabs(delta_ns) < 60e9) {
                            int64_t d_ns = (int64_t)llround(delta_ns);
                            if (d_ns >= 0 || now_lnv >= -d_ns) {
                                display_ns = now_lnv + d_ns;
                            }
                        }
                    }
                    [box pushPresent:present_id displayNs:display_ns flags:flags];
                }];
            }
#endif
            if (sync_tx) {
                [cb commit];
                [cb waitUntilScheduled];           /* not until it is drawn */
                [s->drawable present];
                /* Whoever else has set it wants the picture together with what they do to the window: Platform, while the user pulls at the
                 * border. Their transaction ends by itself. */
                if (s->with_layer) {
                    s->layer.presentsWithTransaction = NO;
                    [CATransaction flush];         /* now, and not when somebody comes to the run loop: swapchain_wait may be before that */
                    s->with_layer = false;
                }
            } else {
                [cb presentDrawable:s->drawable];
                [cb commit];
            }
        }
        s->back.texture = nil;
        LNV_MTL_RELEASE(s->drawable);

        lnv_mtl_swapchain_drain_(d, s);
        if (s->present_count == LNV_MTL_MAX_SWAPCHAIN_INFLIGHT) {
            [s->present_cb[s->present_head] waitUntilCompleted];
            lnv_mtl_swapchain_drain_(d, s);
        }
        slot = (s->present_head + s->present_count) % LNV_MTL_MAX_SWAPCHAIN_INFLIGHT;
        s->present_cb[slot] = [cb retain];
        s->present_count++;

        if (d->active_frame != 0) {
            LNV_MTL_RELEASE(d->active_cb);
            d->active_cb = [cb retain];
        }
        if (d->device_lost) {
            return lnv_context_fail(d->ctx, LNV_ERR_DEVICE_LOST, "Metal: device lost on present");
        }
        return LNV_OK;
    }
}

static LnvResult lnv_mtl_swapchain_set_present_feedback(void *self, LnvGpuNative n, bool enabled,
                                                        uint64_t present_count)
{
    LnvMtlSwapchain_ *s = LNV_MTL_PTR(LnvMtlSwapchain_, n);
#if defined(TARGET_OS_SIMULATOR) && TARGET_OS_SIMULATOR
    if (enabled) return lnv_context_fail(lnv_mtl_(self)->ctx, LNV_ERR_UNSUPPORTED, "Metal: the iOS simulator does not say when a frame was shown");
#else
    LNV_UNUSED(self);
#endif
    @autoreleasepool {
        if (!enabled) {
            s->feedback_enabled = false;
            [s->display_box clear];
            return LNV_OK;
        }
        [s->display_box clear];
        s->next_feedback_present = present_count + 1u;
        s->feedback_enabled = true;
        return LNV_OK;
    }
}

static uint32_t lnv_mtl_swapchain_poll_present_feedback(void *self, LnvGpuNative n,
                                                        LnvGpuPresentFeedback *out, uint32_t capacity)
{
    LnvMtlSwapchain_ *s = LNV_MTL_PTR(LnvMtlSwapchain_, n);
    LNV_UNUSED(self);
    if (!s->feedback_enabled || out == NULL || capacity == 0u) return 0u;
    return [s->display_box drainTo:out capacity:capacity];
}

/* ==== Backend vtable & entry point =============================================================== */

static const LnvGpuBackendInterface lnv_mtl_iface_ = {
    (uint32_t)sizeof(LnvGpuBackendInterface),
    LNV_GPU_BACKEND_METAL,
    "metal",
    lnv_mtl_destroy,
    lnv_mtl_caps,
    lnv_mtl_buffer_create,
    lnv_mtl_upload_buffer_create,
    lnv_mtl_buffer_destroy,
    lnv_mtl_upload_flush,
    lnv_mtl_buffer_read,
    lnv_mtl_texture_create,
    lnv_mtl_texture_destroy,
    lnv_mtl_sampler_create,
    lnv_mtl_sampler_destroy,
    lnv_mtl_shader_create,
    lnv_mtl_shader_destroy,
    lnv_mtl_pipeline_create,
    lnv_mtl_pipeline_destroy,
    lnv_mtl_set_debug_name,
    lnv_mtl_execute,
    lnv_mtl_end_frame,
    lnv_mtl_completed_frame,
    lnv_mtl_wait_frame,
    lnv_mtl_swapchain_create,
    lnv_mtl_swapchain_destroy,
    lnv_mtl_swapchain_resize,
    lnv_mtl_swapchain_acquire,
    lnv_mtl_swapchain_present,
    lnv_mtl_device_release,
    lnv_mtl_device_recreate,
    lnv_mtl_swapchain_wait,
    lnv_mtl_timing_create,
    lnv_mtl_timing_destroy,
    lnv_mtl_timing_begin_frame,
    lnv_mtl_timing_end_frame,
    lnv_mtl_timing_read,
    lnv_mtl_format_features,
    lnv_mtl_compute_pipeline_create,
    lnv_mtl_compute_pipeline_destroy,
    lnv_mtl_swapchain_set_present_feedback,
    lnv_mtl_swapchain_poll_present_feedback,
    lnv_mtl_surface_color_spaces,
    lnv_mtl_swapchain_set_color_space,
    NULL, NULL, NULL,   /* pipeline cache */
};

static const LnvGpuBackendInterface lnv_mtl_iface_imported_ = {
    (uint32_t)sizeof(LnvGpuBackendInterface),
    LNV_GPU_BACKEND_METAL,
    "metal",
    lnv_mtl_destroy,
    lnv_mtl_caps,
    lnv_mtl_buffer_create,
    lnv_mtl_upload_buffer_create,
    lnv_mtl_buffer_destroy,
    lnv_mtl_upload_flush,
    lnv_mtl_buffer_read,
    lnv_mtl_texture_create,
    lnv_mtl_texture_destroy,
    lnv_mtl_sampler_create,
    lnv_mtl_sampler_destroy,
    lnv_mtl_shader_create,
    lnv_mtl_shader_destroy,
    lnv_mtl_pipeline_create,
    lnv_mtl_pipeline_destroy,
    lnv_mtl_set_debug_name,
    lnv_mtl_execute,
    lnv_mtl_end_frame,
    NULL,   /* completed_frame: host reports via lnv_gpu_frame_completed */
    NULL,   /* wait_frame: host waits */
    NULL,   /* swapchain_create: host owns swapchains in embedded mode */
    NULL,   /* swapchain_destroy */
    NULL,   /* swapchain_resize */
    NULL,   /* swapchain_acquire */
    NULL,   /* swapchain_present */
    lnv_mtl_device_release,
    lnv_mtl_device_recreate,
    NULL,   /* swapchain_wait */
    NULL,   /* timing_create: the command buffer is the host's, and so is its time */
    NULL,   /* timing_destroy */
    NULL,   /* timing_begin_frame */
    NULL,   /* timing_end_frame */
    NULL,   /* timing_read */
    lnv_mtl_format_features,
    lnv_mtl_compute_pipeline_create,
    lnv_mtl_compute_pipeline_destroy,
    NULL,   /* swapchain_set_present_feedback: host owns swapchains */
    NULL,   /* swapchain_poll_present_feedback */
    NULL,   /* surface_color_spaces */
    NULL,   /* swapchain_set_color_space */
    NULL, NULL, NULL,   /* pipeline cache */
};

LnvResult lnv_gpu_metal_backend_create_(LnvContext *ctx, const LnvGpuDeviceDesc *desc,
                                        const struct LnvGpuMetalImport *import,
                                        const LnvGpuBackendInterface **out_iface, void **out_self)
{
    const LnvAllocator *alloc = lnv_context_allocator(ctx);
    LnvMtl_ *d = (LnvMtl_ *)lnv_alloc(alloc, sizeof(LnvMtl_), LNV_ALIGNOF(LnvMtl_));
    LnvResult r;
    *out_iface = NULL;
    *out_self = NULL;
    if (d == NULL) return lnv_context_fail(ctx, LNV_ERR_OUT_OF_MEMORY, "Metal: out of memory");
    memset(d, 0, sizeof(*d));
    d->ctx = ctx;
    d->allocator = alloc;
    d->create_flags = (import == NULL && desc != NULL) ? desc->flags : 0u;
    d->fif = (desc != NULL && desc->frames_in_flight != 0) ? desc->frames_in_flight : 2u;
    d->debug = (d->create_flags & LNV_GPU_DEVICE_DEBUG) != 0;
    r = lnv_mtl_open_(d, d->create_flags, import);
    if (r != LNV_OK) {
        lnv_mtl_destroy(d);
        return r;
    }
    *out_iface = d->imported ? &lnv_mtl_iface_imported_ : &lnv_mtl_iface_;
    *out_self = d;
    return LNV_OK;
}

/* ==== Public Metal functions (RFC-0006) ========================================================== */

LnvResult lnv_gpu_device_import_metal(LnvContext *ctx, const LnvGpuMetalImport *import,
                                      const LnvGpuDeviceDesc *desc, LnvGpuDevice **out_device)
{
    static const char fn[] = "lnv_gpu_device_import_metal";
    LnvGpuDeviceDesc dd = lnv_gpu_device_desc_default();
    const LnvGpuBackendInterface *iface = NULL;
    void *self = NULL;
    LnvResult r;
    LNV_VERIFY_ARG(out_device != NULL);
    *out_device = NULL;
    LNV_VERIFY_ARG(ctx != NULL && import != NULL);
    if (!LNV_DESC_HAS(import, LnvGpuMetalImport, flags) || import->device == NULL) {
        return lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT, "%s: need size and device", fn);
    }
    if (import->flags != 0) {
        return lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT, "%s: unknown flags 0x%x (must be 0)", fn,
                                (unsigned)import->flags);
    }
    if (desc != NULL) {
        if (LNV_DESC_HAS(desc, LnvGpuDeviceDesc, frames_in_flight)) dd.frames_in_flight = desc->frames_in_flight;
        if (LNV_DESC_HAS(desc, LnvGpuDeviceDesc, upload_ring_size)) dd.upload_ring_size = desc->upload_ring_size;
    }
    if (dd.frames_in_flight > LNV_GPU_MAX_FRAMES_IN_FLIGHT) {
        return lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT, "%s: frames_in_flight %u is above %u", fn,
                                (unsigned)dd.frames_in_flight, (unsigned)LNV_GPU_MAX_FRAMES_IN_FLIGHT);
    }
    if (lnv_context_check_thread(ctx) != LNV_OK) {
        return lnv_context_fail(ctx, LNV_ERR_WRONG_THREAD, "%s: not the context's owner thread", fn);
    }
    r = lnv_gpu_metal_backend_create_(ctx, &dd, import, &iface, &self);
    if (r != LNV_OK) return r;
    r = lnv_gpu_device_create_custom(ctx, &dd, iface, self, out_device);
    if (r != LNV_OK) iface->destroy(self);
    else (*out_device)->origin = LNV_GPU_ORIGIN_IMPORTED;
    return r;
}

LnvResult lnv_gpu_metal_set_command_buffer(LnvGpuDevice *device, void *command_buffer)
{
    static const char fn[] = "lnv_gpu_metal_set_command_buffer";
    LnvMtl_ *d;
    LnvResult r;
    LNV_VERIFY_ARG(device != NULL);
    r = lnv_gpu_enter_(device, fn);
    if (r != LNV_OK) return r;
    d = (LnvMtl_ *)lnv_gpu_backend_self_(device, LNV_GPU_BACKEND_METAL);
    if (d == NULL || !d->imported || command_buffer == NULL) {
        return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT,
                             "%s: needs a command buffer and an imported Metal device", fn);
    }
    @autoreleasepool {
        id raw = (id)command_buffer;
        id<MTLCommandBuffer> cb;
        MTLCommandBufferStatus st;
        if (![raw conformsToProtocol:@protocol(MTLCommandBuffer)]) {
            return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT,
                                 "%s: command_buffer is not an id<MTLCommandBuffer>", fn);
        }
        if (!device->in_frame) {
            return lnv_gpu_fail_(device, LNV_ERR_PRECONDITION, "%s: no open frame", fn);
        }
        cb = (id<MTLCommandBuffer>)raw;
        if (cb.device != d->device) {
            return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT,
                                 "%s: command_buffer belongs to another Metal device", fn);
        }
        st = cb.status;
        if (st != MTLCommandBufferStatusNotEnqueued && st != MTLCommandBufferStatusEnqueued) {
            return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT,
                                 "%s: command_buffer has already been committed (status %lu)", fn, (unsigned long)st);
        }
        d->external_cb = cb;
        d->external_frame = device->frame;
    }
    return LNV_OK;
}

LnvResult lnv_gpu_device_restore_metal(LnvGpuDevice *device, const LnvGpuMetalImport *import)
{
    static const char fn[] = "lnv_gpu_device_restore_metal";
    LnvMtl_ *d;
    LNV_VERIFY_ARG(device != NULL && import != NULL);
    if (lnv_context_check_thread(device->ctx) != LNV_OK) {
        return lnv_gpu_fail_(device, LNV_ERR_WRONG_THREAD, "%s: called from a thread that does not own the device", fn);
    }
    d = (LnvMtl_ *)lnv_gpu_backend_self_(device, LNV_GPU_BACKEND_METAL);
    if (d == NULL || device->origin != LNV_GPU_ORIGIN_IMPORTED) {
        return lnv_gpu_fail_(device, LNV_ERR_UNSUPPORTED,
                             "%s: not an imported Metal device (use lnv_gpu_device_recover)", fn);
    }
    if (!LNV_DESC_HAS(import, LnvGpuMetalImport, flags) || import->device == NULL) {
        return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT, "%s: need size and device", fn);
    }
    if (import->flags != 0) {
        return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT, "%s: unknown flags 0x%x (must be 0)", fn,
                             (unsigned)import->flags);
    }
    if (!device->released) {
        return lnv_gpu_fail_(device, LNV_ERR_PRECONDITION, "%s: report the loss with lnv_gpu_device_lost first", fn);
    }
    return lnv_gpu_device_rebuild_(device, import, fn);
}

LnvResult lnv_gpu_texture_import_metal(LnvGpuDevice *device, const LnvGpuMetalTextureImport *import,
                                       LnvGpuTexture *out_texture)
{
    static const char fn[] = "lnv_gpu_texture_import_metal";
    const uint32_t known =
        LNV_GPU_TEXTURE_SAMPLED | LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_COPY_SRC | LNV_GPU_TEXTURE_COPY_DST;
    LnvMtl_ *d;
    LnvResult r;
    LNV_VERIFY_ARG(out_texture != NULL);
    out_texture->id = 0;
    LNV_VERIFY_ARG(device != NULL && import != NULL);
    r = lnv_gpu_enter_(device, fn);
    if (r != LNV_OK) return r;
    d = (LnvMtl_ *)lnv_gpu_backend_self_(device, LNV_GPU_BACKEND_METAL);
    if (d == NULL) return lnv_gpu_fail_(device, LNV_ERR_UNSUPPORTED, "%s: not a Metal device", fn);
    if (!LNV_DESC_HAS(import, LnvGpuMetalTextureImport, debug_name) || import->texture == NULL) {
        return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT, "%s: need size and texture", fn);
    }
    if (import->usage == 0 || (import->usage & ~known) != 0) {
        return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT,
                             "%s: usage must be SAMPLED, RENDER_TARGET, COPY_SRC or COPY_DST", fn);
    }
    @autoreleasepool {
        id raw = (id)import->texture;
        id<MTLTexture> tex;
        LnvGpuFormat format;
        const LnvGpuFormatInfo *info;
        MTLTextureUsage tu;
        NSUInteger w, h, mips;
        LnvMtlTexture_ *t;
        LnvGpuTextureDesc desc;
        if (![raw conformsToProtocol:@protocol(MTLTexture)]) {
            return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT, "%s: import->texture is not an id<MTLTexture>", fn);
        }
        tex = (id<MTLTexture>)raw;
        if (tex.device != d->device) {
            return lnv_gpu_fail_(device, LNV_ERR_UNSUPPORTED, "%s: the texture belongs to another Metal device", fn);
        }
        if (tex.textureType != MTLTextureType2D || tex.sampleCount != 1u || tex.arrayLength != 1u) {
            return lnv_gpu_fail_(device, LNV_ERR_UNSUPPORTED,
                                 "%s: only MTLTextureType2D with sampleCount == 1 and arrayLength == 1", fn);
        }
        format = lnv_mtl_format_from_(tex.pixelFormat);
        info = lnv_gpu_format_info(format);
        if (info == NULL) {
            return lnv_gpu_fail_(device, LNV_ERR_UNSUPPORTED, "%s: MTLPixelFormat %lu has no Lunivect equivalent", fn,
                                 (unsigned long)tex.pixelFormat);
        }
        w = tex.width;
        h = tex.height;
        mips = tex.mipmapLevelCount;
        if (w == 0 || h == 0 || mips == 0 || w > d->caps.max_texture_2d || h > d->caps.max_texture_2d ||
            mips > (NSUInteger)lnv_gpu_max_mips_((uint32_t)w, (uint32_t)h)) {
            return lnv_gpu_fail_(device, LNV_ERR_UNSUPPORTED, "%s: texture size %lux%lu (%lu mips) out of range", fn,
                                 (unsigned long)w, (unsigned long)h, (unsigned long)mips);
        }
        if (@available(macOS 11.0, iOS 10.0, *)) {
            if (tex.storageMode == MTLStorageModeMemoryless) {
                return lnv_gpu_fail_(device, LNV_ERR_UNSUPPORTED,
                                     "%s: MTLStorageModeMemoryless textures cannot be imported", fn);
            }
        }
        tu = tex.usage;
        if (tex.framebufferOnly && (import->usage & ~(uint32_t)LNV_GPU_TEXTURE_RENDER_TARGET) != 0) {
            return lnv_gpu_fail_(device, LNV_ERR_UNSUPPORTED,
                                 "%s: framebufferOnly textures allow RENDER_TARGET usage only", fn);
        }
        if (import->usage & LNV_GPU_TEXTURE_RENDER_TARGET) {
            if (!info->renderable || !(tu & MTLTextureUsageRenderTarget)) {
                return lnv_gpu_fail_(device, LNV_ERR_UNSUPPORTED,
                                     "%s: texture does not allow RENDER_TARGET usage", fn);
            }
        }
        if ((import->usage & LNV_GPU_TEXTURE_SAMPLED) && !(tu & MTLTextureUsageShaderRead)) {
            return lnv_gpu_fail_(device, LNV_ERR_UNSUPPORTED,
                                 "%s: texture lacks MTLTextureUsageShaderRead for SAMPLED usage", fn);
        }
        t = lnv_mtl_texture_alloc_(d);
        if (t == NULL) return lnv_gpu_fail_(device, LNV_ERR_OUT_OF_MEMORY, "%s: out of memory", fn);
        t->texture = [tex retain];
        t->format = format;
        t->dimension = LNV_GPU_TEXTURE_DIMENSION_2D;
        t->width = (uint32_t)w;
        t->height = (uint32_t)h;
        t->mips = (uint32_t)mips;
        t->layers = 1u;
        t->imported = true;
        memset(&desc, 0, sizeof(desc));
        desc.size = (uint32_t)sizeof(desc);
        desc.format = format;
        desc.width = (uint32_t)w;
        desc.height = (uint32_t)h;
        desc.mip_levels = (uint32_t)mips;
        desc.sample_count = 1u;
        desc.usage = import->usage;
        desc.debug_name = import->debug_name;
        desc.dimension = LNV_GPU_TEXTURE_DIMENSION_2D;
        desc.array_layers = 1u;
        r = lnv_gpu_texture_adopt_(device, &desc, LNV_MTL_NATIVE(t), out_texture);
        if (r != LNV_OK) lnv_mtl_texture_free_(d, t);
        return r;
    }
}

void *lnv_gpu_metal_device(const LnvGpuDevice *device)
{
    const LnvMtl_ *d = (const LnvMtl_ *)lnv_gpu_backend_self_(device, LNV_GPU_BACKEND_METAL);
    return d != NULL ? (void *)d->device : NULL;
}

void *lnv_gpu_metal_command_queue(const LnvGpuDevice *device)
{
    const LnvMtl_ *d = (const LnvMtl_ *)lnv_gpu_backend_self_(device, LNV_GPU_BACKEND_METAL);
    return d != NULL ? (void *)d->queue : NULL;
}
