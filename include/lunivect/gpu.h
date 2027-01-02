/*
 * Lunivect GPU - render hardware interface (RHI), Phase 1 subset.
 * SPDX-License-Identifier: MIT
 *
 * Design: docs/rendering/01-rhi.md. Lifetime: docs/architecture/07-memory-and-lifetime.md §4.
 *
 * Model in brief:
 *  - A device is created on, and used from, its context's owner thread ([owner-thread] unless
 *    stated otherwise).
 *  - Resources are generational handles. Destroying one invalidates the handle at once; the
 *    backend object is released only after every frame that may use it has completed on the GPU.
 *  - Work happens inside frames: lnv_gpu_begin_frame, record command buffers, lnv_gpu_submit,
 *    lnv_gpu_end_frame. At most `frames_in_flight` frames are queued on the GPU; begin_frame
 *    waits for the oldest one when needed.
 *  - Recording functions return void, like WebGPU encoders: the first invalid call puts the
 *    command buffer in an error state, the detailed message goes to lnv_context_last_error,
 *    and lnv_gpu_submit returns the error and discards the commands.
 *  - Resource states and barriers are tracked by the backend; the API only declares usage.
 *
 * Phase 1 covers 2D rendering: buffers, 2D color textures, samplers, graphics pipelines, render
 * passes, per-frame upload memory, readback. Depth, MSAA, compute and texture arrays come later
 * (RHI §9); requesting them returns LNV_ERR_NOT_IMPLEMENTED.
 *
 * @stability stable (except YUV video frame types/constants section: @stability experimental)
 */
#ifndef LUNIVECT_GPU_H
#define LUNIVECT_GPU_H

#include "lunivect/core/context.h"
#include "lunivect/core/native.h"

#include <string.h>

LNV_EXTERN_C_BEGIN

/* ==== Objects ================================================================================ */

typedef struct LnvGpuDevice LnvGpuDevice;               /* system object */
typedef struct LnvGpuSwapchain LnvGpuSwapchain;         /* system object */
typedef struct LnvGpuCommandBuffer LnvGpuCommandBuffer; /* frame-scoped */

typedef struct LnvGpuBuffer { uint64_t id; } LnvGpuBuffer;
typedef struct LnvGpuTexture { uint64_t id; } LnvGpuTexture;
typedef struct LnvGpuSampler { uint64_t id; } LnvGpuSampler;
typedef struct LnvGpuShader { uint64_t id; } LnvGpuShader;
typedef struct LnvGpuPipeline { uint64_t id; } LnvGpuPipeline;
typedef struct LnvGpuComputePipeline { uint64_t id; } LnvGpuComputePipeline;

/* Handle type tags (the low 8 bits of a handle). The GPU module owns 0x20..0x2F. */
#define LNV_HANDLE_TAG_GPU_BUFFER 0x21u
#define LNV_HANDLE_TAG_GPU_TEXTURE 0x22u
#define LNV_HANDLE_TAG_GPU_SAMPLER 0x23u
#define LNV_HANDLE_TAG_GPU_SHADER 0x24u
#define LNV_HANDLE_TAG_GPU_PIPELINE 0x25u
#define LNV_HANDLE_TAG_GPU_COMPUTE_PIPELINE 0x26u

/* Fixed limits (Phase 1). */
#define LNV_GPU_MAX_FRAMES_IN_FLIGHT 3u
#define LNV_GPU_MAX_COMMAND_BUFFERS 16u          /* acquired and not yet submitted, per device */
#define LNV_GPU_MAX_COLOR_TARGETS 4u
#define LNV_GPU_MAX_VERTEX_BUFFERS 4u
#define LNV_GPU_MAX_VERTEX_ATTRIBUTES 8u
#define LNV_GPU_MAX_VERTEX_STRIDE 2048u
#define LNV_GPU_MAX_BIND_GROUPS 4u
#define LNV_GPU_MAX_BINDINGS_PER_GROUP 16u
#define LNV_GPU_MAX_UNIFORM_SIZE 65536u          /* API ceiling; runtime limit is LnvGpuCaps::max_uniform_block_size */
#define LNV_GPU_MAX_SHADER_CODE_SIZE (16u << 20)
#define LNV_GPU_TEXTURE_SIZE_LIMIT 16384u        /* 07-memory §6: min(device limit, 16384) */
#define LNV_GPU_COPY_PITCH_ALIGNMENT 256u        /* buffer row pitch for texture copies */
#define LNV_GPU_COPY_OFFSET_ALIGNMENT 512u       /* buffer offset for texture copies (D3D12 placement rule) */
#define LNV_GPU_DEBUG_NAME_MAX 48u               /* stored copy, bytes including NUL; longer names are truncated */

/* ==== Enumerations ============================================================================ */

typedef uint32_t LnvGpuBackend;
#define LNV_GPU_BACKEND_AUTO 0u
#define LNV_GPU_BACKEND_D3D11 1u
#define LNV_GPU_BACKEND_VULKAN 2u
#define LNV_GPU_BACKEND_METAL 3u
#define LNV_GPU_BACKEND_D3D12 4u      /* Direct3D 12 (Windows, ADR-0019) */
#define LNV_GPU_BACKEND_GLES3 5u      /* OpenGL ES 3.0+ / Desktop OpenGL 3.3 Core (ADR-0020) */
#define LNV_GPU_BACKEND_CUSTOM 100u   /* supplied through lunivect/backend/gpu.h */

typedef uint32_t LnvGpuFormat;
#define LNV_GPU_FORMAT_UNDEFINED 0u
#define LNV_GPU_FORMAT_R8_UNORM 1u
#define LNV_GPU_FORMAT_RG8_UNORM 2u
#define LNV_GPU_FORMAT_RGBA8_UNORM 3u
#define LNV_GPU_FORMAT_RGBA8_UNORM_SRGB 4u
#define LNV_GPU_FORMAT_BGRA8_UNORM 5u
#define LNV_GPU_FORMAT_BGRA8_UNORM_SRGB 6u
#define LNV_GPU_FORMAT_R16_FLOAT 7u
#define LNV_GPU_FORMAT_RG16_FLOAT 8u
#define LNV_GPU_FORMAT_RGBA16_FLOAT 9u
#define LNV_GPU_FORMAT_R32_FLOAT 10u
#define LNV_GPU_FORMAT_RG32_FLOAT 11u
#define LNV_GPU_FORMAT_RGBA32_FLOAT 12u
#define LNV_GPU_FORMAT_R32_UINT 13u
#define LNV_GPU_FORMAT_R16_UNORM 14u   /* 2 BPP, 1 channel, filterable, non-sRGB (RFC-0019) */
#define LNV_GPU_FORMAT_RG16_UNORM 15u  /* 4 BPP, 2 channels, filterable, non-sRGB (RFC-0019) */
#define LNV_GPU_FORMAT_D16_UNORM 16u          /* 2 BPP depth-only; query lnv_gpu_device_format_features (RFC-0022) */
#define LNV_GPU_FORMAT_D24_UNORM_S8_UINT 17u  /* 4 BPP depth+stencil; query lnv_gpu_device_format_features (RFC-0022) */
#define LNV_GPU_FORMAT_D32_FLOAT 18u          /* 4 BPP float depth (preferred for reverse-Z); query format_features (RFC-0022) */
#define LNV_GPU_FORMAT_D32_FLOAT_S8_UINT 19u  /* 8 BPP logical float depth+stencil; query format_features (RFC-0022) */

/* Format properties follow WebGPU's core desktop baseline (R-22): 32-bit float formats are
 * renderable but neither blendable nor filterable. Actual per-device support (e.g. mobile Vulkan,
 * Metal without D24S8, or GLES 3.0) is reported by lnv_gpu_device_format_features(). */
typedef struct LnvGpuFormatInfo {
    const char *name;           /* "RGBA8_UNORM" */
    uint32_t bytes_per_pixel;
    uint32_t channels;
    bool srgb;
    bool renderable;            /* desktop baseline; query lnv_gpu_device_format_features() for device truth */
    bool blendable;             /* desktop baseline; query lnv_gpu_device_format_features() for device truth */
    bool filterable;            /* desktop baseline; query lnv_gpu_device_format_features() for device truth */
} LnvGpuFormatInfo;

typedef uint32_t LnvGpuFormatFeatures;
#define LNV_GPU_FORMAT_FEATURE_SAMPLED       0x01u /* usable with LNV_GPU_TEXTURE_SAMPLED */
#define LNV_GPU_FORMAT_FEATURE_FILTERABLE    0x02u /* supports LNV_GPU_FILTER_LINEAR sampling & mip filtering */
#define LNV_GPU_FORMAT_FEATURE_RENDER_TARGET 0x04u /* usable with LNV_GPU_TEXTURE_RENDER_TARGET */
#define LNV_GPU_FORMAT_FEATURE_BLENDABLE     0x08u /* supports LnvGpuBlendState::enabled on a render target */
#define LNV_GPU_FORMAT_FEATURE_SWAPCHAIN     0x10u /* supported by this device's default swapchain path */
#define LNV_GPU_FORMAT_FEATURE_DEPTH_STENCIL 0x20u /* usable with LNV_GPU_TEXTURE_DEPTH_STENCIL */
#define LNV_GPU_FORMAT_FEATURE_STORAGE       0x40u  /* usable with LNV_GPU_TEXTURE_STORAGE (write-only UAV in 1.0) */
#define LNV_GPU_FORMAT_FEATURE_MSAA          0x80u  /* supports sample_count > 1 (up to max_msaa_samples) */
#define LNV_GPU_FORMAT_FEATURE_MSAA_RESOLVE  0x100u /* supports average MSAA resolve_texture (never set on integer formats) */

/** Properties of a format; NULL for UNDEFINED or unknown values. @thread any-thread @ownership Static storage duration (borrowed). @return Format info pointer or NULL. */
LNV_API const LnvGpuFormatInfo *lnv_gpu_format_info(LnvGpuFormat format);
/**
 * Query the usages supported for `format` on `device` (RFC-0022 B-01).
 * The feature table is fixed at device creation and refreshed only on device recovery.
 * @return Bitmask of LNV_GPU_FORMAT_FEATURE_*, or 0 if `device` is NULL or `format` is unknown/unsupported.
 * @ownership Borrows `device`.
 * @thread any-thread (reads an immutable per-generation snapshot published atomically; after device
 *         recovery, other threads may still observe the previous generation's snapshot until
 *         synchronized with the owner thread)
 * @stability stable
 */
LNV_API LnvGpuFormatFeatures lnv_gpu_device_format_features(const LnvGpuDevice *device, LnvGpuFormat format);
/** "d3d11", "vulkan", ...; "invalid" for unknown values. @thread any-thread @ownership None. @return Static NUL-terminated string. */
LNV_API const char *lnv_gpu_backend_name(LnvGpuBackend backend);

typedef uint32_t LnvGpuShaderFormat;
#define LNV_GPU_SHADER_NONE 0u
#define LNV_GPU_SHADER_DXBC 1u      /* D3D11 (FXC) */
#define LNV_GPU_SHADER_SPIRV 2u     /* Vulkan */
#define LNV_GPU_SHADER_MSL 3u       /* Metal source */
#define LNV_GPU_SHADER_DXIL 4u      /* D3D12 */
#define LNV_GPU_SHADER_METALLIB 5u  /* Metal library */
#define LNV_GPU_SHADER_GLSL_ES3 6u  /* OpenGL ES 3.0 GLSL (#version 300 es, ADR-0020) */
#define LNV_GPU_SHADER_GLSL_330 7u  /* Desktop OpenGL 3.3 Core GLSL (#version 330 core, ADR-0020) */

typedef uint32_t LnvGpuPresentMode;
#define LNV_GPU_PRESENT_FIFO 0u        /* vsync, never tears; always supported */
#define LNV_GPU_PRESENT_MAILBOX 1u     /* vsync, newest frame wins */
#define LNV_GPU_PRESENT_IMMEDIATE 2u   /* no vsync, may tear */

/* ==== Device ================================================================================== */

#define LNV_GPU_DEVICE_DEBUG 0x1u             /* enable the backend's validation layer */
#define LNV_GPU_DEVICE_PREFER_LOW_POWER 0x2u
#define LNV_GPU_DEVICE_REQUIRE_HARDWARE 0x4u  /* no software rasterizer (WARP, lavapipe) */
#define LNV_GPU_DEVICE_SOFTWARE 0x8u          /* use the software rasterizer: tests, headless machines */

typedef struct LnvGpuDeviceDesc {
    uint32_t size;               /* = sizeof(LnvGpuDeviceDesc) */
    LnvGpuBackend backend;       /* AUTO = best backend compiled in for this platform */
    uint32_t flags;
    uint32_t frames_in_flight;   /* 0 = 2; 1..LNV_GPU_MAX_FRAMES_IN_FLIGHT */
    uint32_t upload_ring_size;   /* bytes of upload memory per frame before it grows; 0 = 1 MiB */
    /* Tail extension (RFC-0027 erratum, read via LNV_DESC_HAS; @stability experimental).
     * Optional native display/surface hint so backends tied to a display server (e.g. GLES3/EGL
     * on Wayland) create a context on the matching connection. Borrowed for the duration of the
     * call only; `window` may be NULL (`display` is required when `kind` is WAYLAND, and the
     * referenced display connection must stay alive for the device's lifetime if swapchains or
     * recovery use it). */
    const LnvNativeSurface *compatible_surface;
} LnvGpuDeviceDesc;

LNV_INLINE LnvGpuDeviceDesc lnv_gpu_device_desc_default(void)
{
    LnvGpuDeviceDesc d;
    d.size = (uint32_t)sizeof(LnvGpuDeviceDesc);
    d.backend = LNV_GPU_BACKEND_AUTO;
    d.flags = 0;
    d.frames_in_flight = 0;
    d.upload_ring_size = 0;
    d.compatible_surface = NULL;
    return d;
}

typedef uint64_t LnvGpuFeatureFlags;
#define LNV_GPU_FEATURE_INDEPENDENT_BLEND              (1ULL << 0)  /* B-04: per-target blend/write_mask */
#define LNV_GPU_FEATURE_DRAW_BASE_VERTEX               (1ULL << 1)  /* B-06: non-zero base_vertex in draw_indexed */
#define LNV_GPU_FEATURE_ANISOTROPY                     (1ULL << 2)  /* B-09: max_anisotropy > 1 */
#define LNV_GPU_FEATURE_DEPTH_CLIP_ZERO_TO_ONE         (1ULL << 3)  /* NDC z in [0,1] (enables full-precision reverse-Z) */
#define LNV_GPU_FEATURE_COMPUTE                        (1ULL << 4)  /* compute shaders, compute pipelines & dispatch */
#define LNV_GPU_FEATURE_STORAGE_BUFFERS                (1ULL << 5)  /* LNV_GPU_BUFFER_STORAGE */
#define LNV_GPU_FEATURE_STORAGE_TEXTURES               (1ULL << 6)  /* LNV_GPU_TEXTURE_STORAGE */
#define LNV_GPU_FEATURE_INDIRECT_DRAW                  (1ULL << 7)  /* LNV_GPU_BUFFER_INDIRECT & *_indirect commands */
#define LNV_GPU_FEATURE_TEXTURE_CUBE_ARRAY             (1ULL << 8)  /* LNV_GPU_TEXTURE_DIMENSION_CUBE_ARRAY */
#define LNV_GPU_FEATURE_TEXTURE_2D_ARRAY_RENDER_TARGET (1ULL << 9)  /* 2D_ARRAY / CUBE color or depth-stencil attachment */
#define LNV_GPU_FEATURE_MSAA_RESOLVE                   (1ULL << 10) /* LnvGpuColorAttachment::resolve_texture */
#define LNV_GPU_FEATURE_VERTEX_STORAGE_BUFFERS         (1ULL << 11) /* STORAGE_BUFFER_RO bound in vertex stage */
#define LNV_GPU_FEATURE_DEPTH_BIAS_CLAMP               (1ULL << 12) /* non-zero LnvGpuDepthStencilState::depth_bias_clamp */
/** Transparent premultiplied-alpha swapchain supported (RFC-0030 §2).
 *  On Linux (Vulkan, GLES3) the device exists before any window, so this bit means the system/driver
 *  may support transparent swapchains; `lnv_gpu_swapchain_create` still checks the actual window surface
 *  (32-bit ARGB visual / alpha-8 config / `supportedCompositeAlpha`) and returns `LNV_ERR_UNSUPPORTED`
 *  when that surface cannot composite with alpha. @stability experimental */
#define LNV_GPU_FEAT_TRANSPARENT_SWAPCHAIN             (1ULL << 13)
/** A swapchain can have more colours than sRGB: LNV_GPU_COLOR_SPACE_DISPLAY_P3 or LNV_GPU_COLOR_SPACE_SCRGB_LINEAR, or both, if the
 *  display has them (lnv_gpu_surface_color_spaces, RFC-0055). @stability experimental */
#define LNV_GPU_FEAT_WIDE_SWAPCHAIN                    (1ULL << 14)
/** lnv_gpu_set_timing works and tells LnvGpuFrameTiming::gpu_ns. Scopes are measured only where LnvGpuCaps::timestamp_queries is true, too;
 *  elsewhere (Metal, OpenGL) all of them count as dropped. @stability experimental */
#define LNV_GPU_FEAT_FRAME_TIMING                      (1ULL << 15)
/** A device can give what its driver has made of the pipelines, and take it back at the next start
 *  (lnv_gpu_device_pipeline_cache_save, RFC-0060). Vulkan. @stability experimental */
#define LNV_GPU_FEAT_PIPELINE_CACHE                    (1ULL << 16)

typedef struct LnvGpuCaps {
    uint32_t size;                      /* = sizeof(LnvGpuCaps); caller MUST set before calling lnv_gpu_device_caps */
    LnvGpuBackend backend;
    uint32_t vendor_id;
    uint32_t device_id;
    char device_name[128];
    char driver_version[64];
    LnvGpuShaderFormat shader_format;   /* bytecode format shaders must use on this device */
    uint32_t max_texture_2d;            /* already clamped to LNV_GPU_TEXTURE_SIZE_LIMIT */
    uint32_t max_texture_array_layers;
    uint32_t max_msaa_samples;          /* 1, 2, 4, or 8 */
    uint32_t uniform_offset_alignment;  /* power of two, <= 256 */
    uint32_t present_modes;             /* bit (1u << LnvGpuPresentMode); FIFO always set */
    bool software;                      /* software rasterizer */
    bool timestamp_queries;
    bool bc_compression;
    bool astc_compression;
    bool hdr_output;                    /* a swapchain can have LNV_GPU_COLOR_SPACE_SCRGB_LINEAR, and the system shows values above 1 as
                                         * light above white where the display can (lnv_gpu_surface_color_spaces) */
    bool external_texture_nv12;
    bool tearing_supported;
    bool present_wait;
    uint64_t dedicated_video_memory;
    uint64_t shared_system_memory;
    /* RFC-0022 (B-07 Option C + Phase 6 3D/compute limits; compute/storage_textures unified into `features`): */
    LnvGpuFeatureFlags features;
    uint32_t max_uniform_block_size;           /* <= LNV_GPU_MAX_UNIFORM_SIZE; GLES 3.0 >= 16384 */
    uint32_t max_uniform_blocks_per_stage;     /* <= LNV_GPU_MAX_UNIFORM_SLOTS; GLES 3.0 >= 12 */
    uint32_t max_sampled_textures_per_stage;   /* <= LNV_GPU_MAX_TEXTURE_SLOTS; GLES 3.0 >= 16 */
    uint32_t max_samplers_per_stage;           /* <= LNV_GPU_MAX_SAMPLER_SLOTS; <= 16 */
    uint32_t max_anisotropy;                   /* 1 when ANISOTROPY unsupported; else 1..16 */
    uint32_t storage_offset_alignment;         /* power of two <= 256; 0 when STORAGE_BUFFERS unsupported */
    uint32_t max_storage_buffers_per_stage;    /* <= LNV_GPU_MAX_STORAGE_SLOTS; 0 when unsupported */
    uint32_t max_storage_textures_per_stage;   /* <= LNV_GPU_MAX_STORAGE_SLOTS; 0 when unsupported */
    uint32_t max_compute_workgroup_size[3];    /* {0,0,0} when COMPUTE unsupported */
    uint32_t max_compute_workgroup_invocations;/* 0 when COMPUTE unsupported */
    uint32_t max_compute_workgroups[3];        /* max dispatch groups per dimension; {0,0,0} when unsupported */
} LnvGpuCaps;

/** Frozen 1.0 minimum byte size of LnvGpuCaps (RFC-0022 OQ-1). Never update when appending 1.1+ fields. */
#if !defined(LNV_TEST_ALLOW_SIZE_1_0_OVERRIDE_) || !defined(LNV_GPU_CAPS_SIZE_1_0)
#  define LNV_GPU_CAPS_SIZE_1_0 ((uint32_t)LNV_SIZE_THROUGH(LnvGpuCaps, max_compute_workgroups))
#endif

LNV_INLINE LnvGpuCaps lnv_gpu_caps_init(void)
{
#ifdef __cplusplus
    LnvGpuCaps c = {};
#else
    LnvGpuCaps c = {0};
#endif
    c.size = (uint32_t)sizeof(LnvGpuCaps);
    return c;
}

/**
 * Create a device with a backend compiled into this build.
 * @thread owner thread of `ctx`
 * @param desc NULL = defaults.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_OUT_OF_MEMORY, LNV_ERR_WRONG_THREAD,
 *         LNV_ERR_UNSUPPORTED (no usable adapter or backend for this platform),
 *         LNV_ERR_NOT_IMPLEMENTED (the backend is not written yet; see docs/status/feature-matrix.md).
 * @ownership Caller owns the device; destroy with lnv_gpu_device_destroy before the context.
 */
LNV_MUST_CHECK LNV_API LnvResult lnv_gpu_device_create(LnvContext *ctx, const LnvGpuDeviceDesc *desc, LnvGpuDevice **out_device);

/**
 * Wait for the GPU, release every resource still alive (reported as leaks, by debug name, through
 * the context log), then release the device. Accepts NULL.
 * @ownership Consumes `device`.
 * @return None.
 * @thread owner thread
 */
LNV_API void lnv_gpu_device_destroy(LnvGpuDevice *device);

/**
 * Query device capabilities and runtime limits (RFC-0022 B-07 Option C, OQ-1).
 * Caller MUST initialize `out_caps` via lnv_gpu_caps_init() (or zero it and set `out_caps->size = sizeof(LnvGpuCaps)`).
 * Writes at most min(out_caps->size, sizeof(LnvGpuCaps)) bytes, never touches memory past that range,
 * and writes back the actual byte count to `out_caps->size`.
 * @return LNV_OK, or LNV_ERR_INVALID_ARGUMENT (writes 0 bytes if `device` or `out_caps` is NULL, or
 *         `out_caps->size < LNV_GPU_CAPS_SIZE_1_0`).
 * @ownership Borrows `device` and `out_caps`.
 * @thread any-thread (reads an immutable per-generation snapshot published atomically; after device
 *         recovery, other threads may still observe the previous generation's snapshot until
 *         synchronized with the owner thread)
 * @stability stable
 */
LNV_API LnvResult lnv_gpu_device_caps(const LnvGpuDevice *device, LnvGpuCaps *out_caps);
/** Return the backend enum used by `device`. @thread any-thread @ownership Borrows `device`. @return `LnvGpuBackend` value. */
LNV_API LnvGpuBackend lnv_gpu_device_backend(const LnvGpuDevice *device);
/** Return the owning context of `device`. @thread any-thread @ownership Borrowed from `device`. @return Context pointer or NULL. */
LNV_API LnvContext *lnv_gpu_device_context(const LnvGpuDevice *device);
/** True after the backend reported device loss; every later operation returns LNV_ERR_DEVICE_LOST. @thread any-thread @ownership Borrows `device`. @return true if lost, false otherwise. */
LNV_API bool lnv_gpu_device_is_lost(const LnvGpuDevice *device);

/*
 * Device loss and recovery (RFC-0001, RHI §7). After a recovery every handle and swapchain stays
 * valid and every object is recreated from its creation descriptor. Buffer and texture contents
 * are undefined afterwards: their owners re-upload when lnv_gpu_device_generation changes.
 * Imported textures belong to the old device and must be destroyed before recovering.
 */

/** Times the device was recovered; 0 for a device that never was. @thread any-thread @ownership Borrows `device`. @return Monotonic recovery generation. */
LNV_API uint64_t lnv_gpu_device_generation(const LnvGpuDevice *device);

/**
 * Put the device into the lost state on purpose, as a driver reset would, to test recovery code.
 * @ownership Borrows `device`.
 * @return LNV_OK (also if it was lost already), LNV_ERR_PRECONDITION (a frame is open), LNV_ERR_WRONG_THREAD.
 * @thread owner thread
 */
LNV_API LnvResult lnv_gpu_device_simulate_loss(LnvGpuDevice *device);

/**
 * Recover a lost device that Lunivect created (lnv_gpu_device_create): release every native object,
 * create a new device with the original descriptor, then recreate every live object on it.
 * @ownership Borrows `device`.
 * @return LNV_OK; LNV_ERR_PRECONDITION (the device is not lost, a frame is open, or imported textures
 *         are still alive); LNV_ERR_UNSUPPORTED (an imported device: use lnv_gpu_device_lost and the
 *         backend's restore function, e.g. lnv_gpu_device_restore_d3d11); LNV_ERR_NOT_IMPLEMENTED (this
 *         backend cannot recover yet; see docs/status/feature-matrix.md); LNV_ERR_BUSY (asynchronous
 *         recovery or driver reset still in progress; retry later, RFC-0022 B-09); otherwise the error of
 *         the new device (e.g. LNV_ERR_DEVICE_LOST or LNV_ERR_UNSUPPORTED while the driver is still
 *         resetting): the device stays lost, nothing leaks, and the call can be repeated later.
 * @thread owner thread
 */
LNV_MUST_CHECK LNV_API LnvResult lnv_gpu_device_recover(LnvGpuDevice *device);

/**
 * Embedded mode (05-context §4.2): the host reports that its device is lost. Lunivect releases every
 * native object and its references to the host device now, so the host can tear the old device
 * down; descriptors are kept for the backend's restore function.
 * @ownership Borrows `device`.
 * @return LNV_OK (also if called again), LNV_ERR_PRECONDITION (a frame is open), LNV_ERR_WRONG_THREAD.
 * @thread owner thread
 */
LNV_API LnvResult lnv_gpu_device_lost(LnvGpuDevice *device);

/** Block until all submitted work has completed. @thread owner thread @ownership Borrows `device`. @return LNV_OK or LNV_ERR_DEVICE_LOST. */
LNV_API LnvResult lnv_gpu_wait_idle(LnvGpuDevice *device);

#define LNV_GPU_PIPELINE_CACHE_MAX (8u * 1024u * 1024u)

/**
 * What the driver has made of the pipelines of this device so far, to give to lnv_gpu_device_pipeline_cache_load at the next
 * start. Only this device with this driver can use it, and only the same version of Lunivect.
 * @param buf     can be NULL when `cap` is 0: then only `*out_len` is set.
 * @param out_len the bytes that are needed, also when `cap` is too small; at most LNV_GPU_PIPELINE_CACHE_MAX. It can grow
 *                between two calls while other pipelines are made.
 * @thread owner thread of the device
 * @ownership Copies into `buf`.
 * @return LNV_OK; LNV_ERR_LIMIT_EXCEEDED (`cap` is too small; nothing usable is in `buf`); LNV_ERR_UNSUPPORTED (no
 *         LNV_GPU_FEAT_PIPELINE_CACHE); LNV_ERR_DEVICE_LOST; LNV_ERR_OUT_OF_MEMORY; LNV_ERR_INVALID_ARGUMENT.
 */
LNV_API LnvResult lnv_gpu_device_pipeline_cache_save(LnvGpuDevice *device, void *buf, size_t cap, size_t *out_len);

/**
 * Give the device what lnv_gpu_device_pipeline_cache_save has written in an earlier run. Call it before the first pipeline.
 * Every failure leaves the device as it was: it makes its pipelines from the start, as without this call.
 * `data` is checked before the driver sees any of it: length, checksum, device and driver. That finds a damaged or an old
 * file. It does not find one that somebody has made on purpose: keep it where only the program can write.
 * @thread owner thread of the device
 * @ownership Copies `data`.
 * @return LNV_OK; LNV_ERR_INVALID_DATA (damaged, too long, or no such data); LNV_ERR_UNSUPPORTED (made by another device,
 *         driver or version of Lunivect, or no LNV_GPU_FEAT_PIPELINE_CACHE); LNV_ERR_PRECONDITION (the device has made a
 *         pipeline already); LNV_ERR_DEVICE_LOST; LNV_ERR_OUT_OF_MEMORY; LNV_ERR_INVALID_ARGUMENT.
 */
LNV_API LnvResult lnv_gpu_device_pipeline_cache_load(LnvGpuDevice *device, const void *data, size_t size);

/* ==== Frames ================================================================================== */

typedef struct LnvGpuFrameInfo {
    uint64_t frame;             /* number of the frame now being recorded; starts at 1 */
    uint64_t completed_frame;   /* every frame <= this has finished on the GPU */
} LnvGpuFrameInfo;

/**
 * Start a frame: waits until at most frames_in_flight - 1 earlier frames are still running,
 * releases resources whose last possible use has completed, and resets this frame's upload memory.
 * @thread owner thread
 * @ownership Borrows `device`; writes optional caller-owned `*out_info`.
 * @return LNV_OK, LNV_ERR_PRECONDITION (a frame is already open), LNV_ERR_DEVICE_LOST, LNV_ERR_WRONG_THREAD,
 *         LNV_ERR_BUSY (host-reported completion only: the frame frames_in_flight back has not been
 *         reported complete with lnv_gpu_frame_completed yet; nothing changed, try again later).
 */
LNV_MUST_CHECK LNV_API LnvResult lnv_gpu_begin_frame(LnvGpuDevice *device, LnvGpuFrameInfo *out_info);

/**
 * Finish the frame: the backend makes its completion observable (fence). Every acquired
 * command buffer must have been submitted.
 * @thread owner thread
 * @ownership Borrows `device`.
 * @return LNV_OK, LNV_ERR_PRECONDITION (no open frame, or unsubmitted command buffers, which
 *         are discarded), LNV_ERR_DEVICE_LOST.
 */
LNV_MUST_CHECK LNV_API LnvResult lnv_gpu_end_frame(LnvGpuDevice *device);

/**
 * Embedded mode with a host-owned queue (05-context-and-embedding.md §4.1): the host reports
 * that every frame <= `frame` has completed on the GPU. Values that go backwards, exceed the
 * last ended frame, or are reported off the owner thread are ignored.
 * @ownership Borrows `device`.
 * @return None.
 * @thread owner thread
 * @stability stable
 */
LNV_API void lnv_gpu_frame_completed(LnvGpuDevice *device, uint64_t frame);

/**
 * Number of the open frame (between lnv_gpu_begin_frame and lnv_gpu_end_frame), or 0 outside frames.
 * A module that reuses memory the GPU reads (an atlas, a ring) records this frame with each use and
 * reuses the memory once lnv_gpu_completed_frame has reached it (RFC-0009).
 * @ownership Borrows `device`.
 * @return The frame number, or 0 outside frames, for NULL, or off the owner thread.
 * @thread owner thread
 * @stability stable
 */
LNV_API uint64_t lnv_gpu_current_frame(const LnvGpuDevice *device);

/**
 * Highest frame known to have finished on the GPU: every frame <= it has completed. Polls the
 * backend (devices Lunivect created) or returns what the host reported with lnv_gpu_frame_completed
 * (imported devices); never waits. After a device loss, every ended frame counts as completed.
 * @ownership Borrows `device`.
 * @return The frame number; 0 for NULL or off the owner thread (that is, "nothing known complete").
 * @thread owner thread
 * @stability stable
 */
LNV_API uint64_t lnv_gpu_completed_frame(LnvGpuDevice *device);

/** Per-frame upload memory: valid until the frame completes; write it before submitting. */
typedef struct LnvGpuTransient {
    LnvGpuBuffer buffer;   /* usable as vertex, index or uniform source in this frame's commands */
    uint64_t offset;
    void *data;            /* CPU pointer to `size` writable bytes */
} LnvGpuTransient;

/**
 * Allocate `size` bytes of per-frame upload memory, aligned to `align` (power of two <= 256;
 * 0 = 16). Must be called inside a frame. The memory is reused once the frame completes.
 * @thread owner thread
 * @ownership Writes `*out`; `out->data` is owned by the device's per-frame upload ring until frame completion.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION (no open frame),
 *         LNV_ERR_OUT_OF_MEMORY, LNV_ERR_LIMIT_EXCEEDED (size > 256 MiB), LNV_ERR_DEVICE_LOST.
 */
LNV_API LnvResult lnv_gpu_frame_alloc(LnvGpuDevice *device, uint64_t size, uint32_t align, LnvGpuTransient *out);

/* ==== Buffers ================================================================================= */

/* UNIFORM cannot be combined with VERTEX or INDEX (D3D11 binds constant buffers separately).
 * Note (RFC-0022 B-08): combining VERTEX | INDEX on a single buffer is supported on all 1.0
 * native backends; a future WebGL 2.0 backend (post-1.0) may incur extra copies or return
 * LNV_ERR_UNSUPPORTED (LnvGpuTransient multi-use semantics remain guaranteed by the backend). */
typedef uint32_t LnvGpuBufferUsage;
#define LNV_GPU_BUFFER_VERTEX 0x01u
#define LNV_GPU_BUFFER_INDEX 0x02u
#define LNV_GPU_BUFFER_UNIFORM 0x04u
#define LNV_GPU_BUFFER_COPY_SRC 0x08u
#define LNV_GPU_BUFFER_COPY_DST 0x10u
#define LNV_GPU_BUFFER_STORAGE 0x20u    /* RFC-0022: raw byte-address buffer (needs STORAGE_BUFFERS; 4-byte multiple size; incompatible with UNIFORM) */
#define LNV_GPU_BUFFER_INDIRECT 0x40u   /* RFC-0022: indirect draw/dispatch args (needs INDIRECT_DRAW; incompatible with UNIFORM) */

typedef uint32_t LnvGpuMemory;
#define LNV_GPU_MEMORY_GPU 0u        /* device-local; filled by initial data, updates and copies */
#define LNV_GPU_MEMORY_UPLOAD 1u     /* reserved for per-frame upload memory (lnv_gpu_frame_alloc) */
#define LNV_GPU_MEMORY_READBACK 2u   /* copy destination read on the CPU (lnv_gpu_buffer_read) */

typedef struct LnvGpuBufferDesc {
    uint32_t size;                /* = sizeof(LnvGpuBufferDesc) */
    uint64_t byte_size;
    LnvGpuBufferUsage usage;
    LnvGpuMemory memory;
    const char *debug_name;       /* optional, copied */
} LnvGpuBufferDesc;

LNV_INLINE LnvGpuBufferDesc lnv_gpu_buffer_desc_default(void)
{
    LnvGpuBufferDesc d;
    d.size = (uint32_t)sizeof(LnvGpuBufferDesc);
    d.byte_size = 0u;
    d.usage = 0u;
    d.memory = LNV_GPU_MEMORY_GPU;
    d.debug_name = NULL;
    return d;
}

/**
 * @param initial_data NULL or `byte_size` bytes (GPU memory only).
 * @thread owner thread
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT (with a message naming the rule), LNV_ERR_NOT_IMPLEMENTED,
 *         LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_OUT_OF_MEMORY, LNV_ERR_DEVICE_LOST, LNV_ERR_WRONG_THREAD.
 * @ownership Destroy with lnv_gpu_buffer_destroy.
 */
LNV_MUST_CHECK LNV_API LnvResult lnv_gpu_buffer_create(LnvGpuDevice *device, const LnvGpuBufferDesc *desc, const void *initial_data,
                                                       LnvGpuBuffer *out_buffer);
/** Invalidate the handle now; the GPU object is released after its last possible use. Accepts stale/null handles. @thread owner thread @ownership Releases `buffer`. @return None. */
LNV_API void lnv_gpu_buffer_destroy(LnvGpuDevice *device, LnvGpuBuffer buffer);

/**
 * Write `size` bytes at `offset` (both multiples of 4). Needs COPY_DST usage and an open frame.
 * The data is copied now; the GPU write happens at the start of the next lnv_gpu_submit, before
 * that command buffer's commands.
 * @thread owner thread
 * @ownership Copies bytes from `data`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, LNV_ERR_PRECONDITION, LNV_ERR_OUT_OF_MEMORY,
 *         LNV_ERR_DEVICE_LOST.
 */
LNV_API LnvResult lnv_gpu_buffer_update(LnvGpuDevice *device, LnvGpuBuffer buffer, uint64_t offset, const void *data,
                                        uint64_t size);

/**
 * Read from a READBACK buffer. The frame that last wrote it must have completed.
 * @thread owner thread
 * @ownership Writes caller-owned `dst`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, LNV_ERR_BUSY (the GPU write has not
 *         completed yet: try after a later begin_frame or lnv_gpu_wait_idle), LNV_ERR_DEVICE_LOST.
 */
LNV_API LnvResult lnv_gpu_buffer_read(LnvGpuDevice *device, LnvGpuBuffer buffer, uint64_t offset, void *dst,
                                      uint64_t size);

/**
 * Copy of the creation descriptor (debug_name points to the stored copy).
 * @ownership Borrows `device`; writes caller-owned `*out_desc` (`debug_name` borrowed from buffer).
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, LNV_ERR_WRONG_THREAD.
 * @thread owner thread
 * @stability stable
 */
LNV_API LnvResult lnv_gpu_buffer_desc(const LnvGpuDevice *device, LnvGpuBuffer buffer, LnvGpuBufferDesc *out_desc);

/* ==== Textures ================================================================================ */

typedef uint32_t LnvGpuTextureUsage;
#define LNV_GPU_TEXTURE_SAMPLED 0x01u
#define LNV_GPU_TEXTURE_RENDER_TARGET 0x02u
#define LNV_GPU_TEXTURE_COPY_SRC 0x04u
#define LNV_GPU_TEXTURE_COPY_DST 0x08u
#define LNV_GPU_TEXTURE_STORAGE 0x10u        /* RFC-0022: 1.0 write-only storage texture (needs STORAGE_TEXTURES + FORMAT_FEATURE_STORAGE; 2D/2D_ARRAY, 1x) */
#define LNV_GPU_TEXTURE_DEPTH_STENCIL 0x20u  /* depth/stencil attachment (RFC-0022); may combine with SAMPLED */

typedef uint32_t LnvGpuTextureDimension;
#define LNV_GPU_TEXTURE_DIMENSION_2D 0u
#define LNV_GPU_TEXTURE_DIMENSION_2D_ARRAY 1u
#define LNV_GPU_TEXTURE_DIMENSION_CUBE 2u       /* width == height; array_layers 0 or 6 (+X,-X,+Y,-Y,+Z,-Z) (RFC-0022) */
#define LNV_GPU_TEXTURE_DIMENSION_CUBE_ARRAY 3u /* width == height; array_layers = 6*N; needs TEXTURE_CUBE_ARRAY (RFC-0022) */

typedef struct LnvGpuTextureDesc {
    uint32_t size;                /* = sizeof(LnvGpuTextureDesc) */
    LnvGpuFormat format;
    uint32_t width;
    uint32_t height;
    uint32_t mip_levels;          /* 0 = 1 */
    uint32_t sample_count;        /* 0 or 1 = non-MSAA; 2/4/8 up to LnvGpuCaps::max_msaa_samples (RFC-0022) */
    LnvGpuTextureUsage usage;
    const char *debug_name;       /* optional, copied */
    /* RFC-0005 / RFC-0022 (read only when `size` covers them) */
    LnvGpuTextureDimension dimension;   /* 0 = 2D */
    uint32_t array_layers;        /* 2D: 0/1; 2D_ARRAY: 1..max; CUBE: 0/6; CUBE_ARRAY: 6*N */
} LnvGpuTextureDesc;

LNV_INLINE LnvGpuTextureDesc lnv_gpu_texture_desc_default(void)
{
    LnvGpuTextureDesc d;
    d.size = (uint32_t)sizeof(LnvGpuTextureDesc);
    d.format = LNV_GPU_FORMAT_UNDEFINED;
    d.width = 0u;
    d.height = 0u;
    d.mip_levels = 0u;
    d.sample_count = 0u;
    d.usage = 0u;
    d.debug_name = NULL;
    d.dimension = LNV_GPU_TEXTURE_DIMENSION_2D;
    d.array_layers = 0u;
    return d;
}

/**
 * Initial content of mip 0: rows of width * bytes_per_pixel bytes, `row_pitch` apart.
 * For 2D_ARRAY textures, `initial` points to `array_layers` entries (mip 0 of layers 0..array_layers-1).
 */
typedef struct LnvGpuTextureData {
    const void *data;
    uint32_t row_pitch;
} LnvGpuTextureData;

typedef struct LnvGpuTextureRegion {
    uint32_t mip;
    uint32_t x, y;
    uint32_t width, height;   /* 0, 0 = the whole mip level */
    uint32_t layer;           /* RFC-0005: array layer; 0 for 2D textures */
} LnvGpuTextureRegion;

/** @thread owner thread @return like lnv_gpu_buffer_create. @ownership Destroy with lnv_gpu_texture_destroy. */
LNV_MUST_CHECK LNV_API LnvResult lnv_gpu_texture_create(LnvGpuDevice *device, const LnvGpuTextureDesc *desc,
                                                        const LnvGpuTextureData *initial, LnvGpuTexture *out_texture);
/** Invalidate the handle now; the GPU object is released after its last possible use. Accepts stale/null handles. @thread owner thread @ownership Releases `texture`. @return None. */
LNV_API void lnv_gpu_texture_destroy(LnvGpuDevice *device, LnvGpuTexture texture);

/**
 * Write a region (needs COPY_DST usage and an open frame). Rows of the source are `row_pitch`
 * bytes apart. Applied at the start of the next lnv_gpu_submit, like lnv_gpu_buffer_update.
 * @thread owner thread
 * @ownership Copies bytes from `data`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, LNV_ERR_PRECONDITION, LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_DEVICE_LOST.
 */
LNV_API LnvResult lnv_gpu_texture_update(LnvGpuDevice *device, LnvGpuTexture texture, const LnvGpuTextureRegion *region,
                                         const void *data, uint32_t row_pitch);
/**
 * Copy of the creation descriptor (debug_name points to the stored copy).
 * @ownership Borrows `device`; writes caller-owned `*out_desc` (`debug_name` borrowed from texture).
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, LNV_ERR_WRONG_THREAD.
 * @thread owner thread
 * @stability stable
 */
LNV_API LnvResult lnv_gpu_texture_desc(const LnvGpuDevice *device, LnvGpuTexture texture, LnvGpuTextureDesc *out_desc);

/** How colours are stored in a texture that Render2D or Render3D draws into (RFC-0055). @stability experimental */
typedef uint32_t LnvGpuEncoding;
#define LNV_GPU_ENCODING_FROM_FORMAT   0u /* default: linear in _SRGB formats and RGBA16_FLOAT, with the curve of sRGB in the others */
#define LNV_GPU_ENCODING_EXTENDED_SRGB 1u /* RGBA16_FLOAT only: with the curve of sRGB; less than 0 (colours that sRGB does not have) and
                                           * more than 1 (brighter than white) allowed */

/** How the values that a screen is given are to be understood (RFC-0055). @stability experimental */
typedef uint32_t LnvGpuColorSpace;
#define LNV_GPU_COLOR_SPACE_SRGB         0u /* default */
#define LNV_GPU_COLOR_SPACE_DISPLAY_P3   1u /* the primaries of P3, the curve of sRGB; BGRA8_UNORM or RGBA8_UNORM */
#define LNV_GPU_COLOR_SPACE_SCRGB_LINEAR 2u /* the primaries of sRGB, linear, less than 0 and more than 1 allowed; RGBA16_FLOAT */

/* ==== YUV video frames (RFC-0019, @stability experimental) ==================================== */

typedef uint32_t LnvYuvPixelLayout;
#define LNV_YUV_LAYOUT_NONE      0u
#define LNV_YUV_LAYOUT_NV12      1u /* 2 planes: Y (R8_UNORM), UV interleaved (RG8_UNORM, 1/2 x 1/2) */
#define LNV_YUV_LAYOUT_P010      2u /* 2 planes: Y (R16_UNORM, top 10 bits), UV (RG16_UNORM, top 10 bits, 1/2 x 1/2) */
#define LNV_YUV_LAYOUT_I420      3u /* 3 planes: Y, U, V (R8_UNORM; U/V 1/2 x 1/2) */
#define LNV_YUV_LAYOUT_I420_10LE 4u /* 3 planes: Y, U, V (R16_UNORM, low 10 bits [0..1023], e.g. dav1d 10-bit) */
#define LNV_YUV_LAYOUT_I422      5u /* 3 planes: Y, U, V (R8_UNORM; U/V 1/2 x 1) */
#define LNV_YUV_LAYOUT_I444      6u /* 3 planes: Y, U, V (R8_UNORM; U/V 1 x 1) */
#define LNV_YUV_LAYOUT_RGBA8     7u /* 1 plane: RGBA8_UNORM / BGRA8_UNORM passthrough */

typedef uint32_t LnvColorMatrix;
#define LNV_COLOR_MATRIX_UNKNOWN    0u /* inferred: PQ or HLG -> BT2020_NCL; >= 720p (w>=1280 || h>=720) -> BT709, else BT601 */
#define LNV_COLOR_MATRIX_BT601      1u /* ITU-R BT.601 (SD) */
#define LNV_COLOR_MATRIX_BT709      2u /* ITU-R BT.709 (HD) */
#define LNV_COLOR_MATRIX_BT2020_NCL 3u /* ITU-R BT.2020 non-constant luminance */

typedef uint32_t LnvColorRange;
#define LNV_COLOR_RANGE_UNKNOWN 0u /* inferred -> LIMITED */
#define LNV_COLOR_RANGE_LIMITED 1u /* studio/video swing: Y [16..235], C [16..240] (8-bit); scaled for 10-bit */
#define LNV_COLOR_RANGE_FULL    2u /* PC/full swing: [0..255] / [0..1023] */

typedef uint32_t LnvColorTransfer;
#define LNV_COLOR_TRANSFER_UNKNOWN  0u /* inferred -> SDR_SRGB */
#define LNV_COLOR_TRANSFER_SDR_SRGB 1u /* BT.709 / sRGB / BT.1886 SDR */
#define LNV_COLOR_TRANSFER_PQ       2u /* SMPTE ST 2084 (HDR10): light in cd/m2, mapped to what the target can show */
#define LNV_COLOR_TRANSFER_HLG      3u /* ARIB STD-B67, as on a display with 1000 cd/m2; mapped like PQ */

typedef struct LnvYuvColorSpace {
    LnvColorMatrix   matrix;
    LnvColorRange    range;
    LnvColorTransfer transfer;
    bool             matrix_inferred; /* true when stream lacked VUI/colr metadata (03-media.md §6) */
    bool             range_inferred;
} LnvYuvColorSpace;

typedef uint32_t LnvColorPrimaries;
#define LNV_COLOR_PRIMARIES_UNKNOWN 0u /* inferred: BT2020 with PQ or HLG, else BT709 */
#define LNV_COLOR_PRIMARIES_BT709   1u /* those of sRGB */
#define LNV_COLOR_PRIMARIES_BT2020  2u
#define LNV_COLOR_PRIMARIES_P3_D65  3u /* Display P3 */

/** How bright an HDR video is meant to be, as its file says. All 0: nothing is known, and 1000 cd/m2 is assumed.
 *  @stability experimental */
typedef struct LnvHdrMetadata {
    float mastering_max_nits;          /* of the display on which it was made (SMPTE ST 2086), cd/m2; 0 = not known */
    float max_content_nits;            /* of its brightest pixel (MaxCLL), cd/m2; 0 = not known */
} LnvHdrMetadata;

/**
 * Shared POD descriptor of a multi-plane YUV (or single-plane RGBA) video frame residing in
 * LnvGpuTexture handles (RFC-0019 §2.1).
 * @stability experimental
 */
typedef struct LnvGpuYuvFrame {
    uint32_t          size;        /* = sizeof(LnvGpuYuvFrame) */
    LnvGpuTexture     planes[3];   /* NV12/P010: [0]=Y,[1]=UV,[2]={0}; I420*: [0]=Y,[1]=U,[2]=V; RGBA8: [0]=tex */
    uint32_t          plane_count; /* 1 (RGBA8), 2 (NV12/P010), or 3 (I420/I420_10LE/I422/I444) */
    LnvYuvPixelLayout layout;
    LnvYuvColorSpace  color_space;
    uint32_t          width;       /* visible luma width in pixels (cropping alignment padding) */
    uint32_t          height;      /* visible luma height in pixels */
    uint32_t          src_x;       /* source crop origin in pixels (0,0,0,0 = full [0,0,width,height]) */
    uint32_t          src_y;
    uint32_t          src_width;
    uint32_t          src_height;
    LnvColorPrimaries primaries;   /* RFC-0055; not looked at for RGBA8 */
    LnvHdrMetadata    hdr;         /* RFC-0055; for PQ */
} LnvGpuYuvFrame;

/** @thread any-thread @ownership None. @return A zeroed LnvGpuYuvFrame with `size` set. @stability experimental */
LNV_INLINE LnvGpuYuvFrame lnv_gpu_yuv_frame_default(void)
{
    LnvGpuYuvFrame d;
    memset(&d, 0, sizeof(d));
    d.size = (uint32_t)sizeof(d);
    return d;
}

/* ==== Samplers ================================================================================ */

typedef uint32_t LnvGpuFilter;
#define LNV_GPU_FILTER_NEAREST 0u
#define LNV_GPU_FILTER_LINEAR 1u

typedef uint32_t LnvGpuAddressMode;
#define LNV_GPU_ADDRESS_CLAMP_TO_EDGE 0u
#define LNV_GPU_ADDRESS_REPEAT 1u
#define LNV_GPU_ADDRESS_MIRROR_REPEAT 2u

typedef uint32_t LnvGpuCompareOp;
#define LNV_GPU_COMPARE_NONE          0u /* sampler: comparison disabled; depth_test: defaults to LESS */
#define LNV_GPU_COMPARE_NEVER         1u
#define LNV_GPU_COMPARE_LESS          2u
#define LNV_GPU_COMPARE_EQUAL         3u
#define LNV_GPU_COMPARE_LESS_EQUAL    4u
#define LNV_GPU_COMPARE_GREATER       5u
#define LNV_GPU_COMPARE_NOT_EQUAL     6u
#define LNV_GPU_COMPARE_GREATER_EQUAL 7u
#define LNV_GPU_COMPARE_ALWAYS        8u

typedef struct LnvGpuSamplerDesc {
    uint32_t size;                 /* = sizeof(LnvGpuSamplerDesc) */
    LnvGpuFilter min_filter;
    LnvGpuFilter mag_filter;
    LnvGpuFilter mip_filter;
    LnvGpuAddressMode address_u;
    LnvGpuAddressMode address_v;
    LnvGpuAddressMode address_w;
    float min_lod;
    float max_lod;                 /* 0 together with min_lod 0 = no limit */
    uint32_t max_anisotropy;       /* 0 or 1 = off; up to 16, needs LINEAR filters; silently clamped to LnvGpuCaps::max_anisotropy (RFC-0022 B-09) */
    const char *debug_name;
    /* RFC-0022 (read only when `size` covers it): 0 = NONE (regular sampler); non-zero = hardware comparison sampler (PCF) */
    LnvGpuCompareOp compare;
} LnvGpuSamplerDesc;

LNV_INLINE LnvGpuSamplerDesc lnv_gpu_sampler_desc_default(void)
{
    LnvGpuSamplerDesc d;
    d.size = (uint32_t)sizeof(LnvGpuSamplerDesc);
    d.min_filter = 0u;
    d.mag_filter = 0u;
    d.mip_filter = 0u;
    d.address_u = 0u;
    d.address_v = 0u;
    d.address_w = 0u;
    d.min_lod = 0.0f;
    d.max_lod = 0.0f;
    d.max_anisotropy = 0u;
    d.debug_name = NULL;
    d.compare = 0u;
    return d;
}

/** Create a sampler object. @thread owner thread @ownership Caller owns `*out_sampler`; destroy with `lnv_gpu_sampler_destroy`. @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_OUT_OF_MEMORY, LNV_ERR_DEVICE_LOST, or LNV_ERR_WRONG_THREAD. */
LNV_MUST_CHECK LNV_API LnvResult lnv_gpu_sampler_create(LnvGpuDevice *device, const LnvGpuSamplerDesc *desc, LnvGpuSampler *out_sampler);
/** Invalidate the handle now; released after last possible GPU use. @thread owner thread @ownership Releases `sampler`. @return None. */
LNV_API void lnv_gpu_sampler_destroy(LnvGpuDevice *device, LnvGpuSampler sampler);

/* ==== Shaders ================================================================================= */

typedef uint32_t LnvGpuShaderStage;
#define LNV_GPU_STAGE_VERTEX 0x1u
#define LNV_GPU_STAGE_FRAGMENT 0x2u
#define LNV_GPU_STAGE_COMPUTE 0x4u

typedef uint32_t LnvGpuBindingKind;
#define LNV_GPU_BINDING_UNIFORM_BUFFER 1u
#define LNV_GPU_BINDING_TEXTURE 2u
#define LNV_GPU_BINDING_SAMPLER 3u
#define LNV_GPU_BINDING_TEXTURE_ARRAY 4u        /* RFC-0005: HLSL Texture2DArray (shares LNV_GPU_MAX_TEXTURE_SLOTS) */
#define LNV_GPU_BINDING_TEXTURE_CUBE 5u         /* RFC-0022: HLSL TextureCube (shares LNV_GPU_MAX_TEXTURE_SLOTS) */
#define LNV_GPU_BINDING_TEXTURE_CUBE_ARRAY 6u   /* RFC-0022: HLSL TextureCubeArray (shares LNV_GPU_MAX_TEXTURE_SLOTS) */
#define LNV_GPU_BINDING_STORAGE_BUFFER_RO 7u    /* RFC-0022: read-only ByteAddressBuffer SRV (t#, shares MAX_TEXTURE_SLOTS); valid in VS/FS/CS */
#define LNV_GPU_BINDING_STORAGE_BUFFER_RW 8u    /* RFC-0022: read-write RWByteAddressBuffer UAV (u#, < MAX_STORAGE_SLOTS); valid in CS */
#define LNV_GPU_BINDING_STORAGE_TEXTURE 9u      /* RFC-0022: write-only RWTexture2D UAV (u#, < MAX_STORAGE_SLOTS); 2D only; valid in CS */
#define LNV_GPU_BINDING_STORAGE_TEXTURE_ARRAY 10u /* RFC-0022: write-only RWTexture2DArray UAV (u#, < MAX_STORAGE_SLOTS); 2D_ARRAY only; valid in CS */

/* Flat per-kind API declaration ceilings (runtime limits are bounded by LnvGpuCaps, RFC-0022 B-05). */
#define LNV_GPU_MAX_UNIFORM_SLOTS 14u    /* API ceiling (D3D11 b0..b13); runtime limit is LnvGpuCaps::max_uniform_blocks_per_stage */
#define LNV_GPU_MAX_TEXTURE_SLOTS 64u    /* API ceiling; runtime limit is LnvGpuCaps::max_sampled_textures_per_stage */
#define LNV_GPU_MAX_SAMPLER_SLOTS 16u    /* API ceiling (D3D11 s0..s15); runtime limit is LnvGpuCaps::max_samplers_per_stage */
#define LNV_GPU_MAX_STORAGE_SLOTS 8u     /* API ceiling (D3D11 FL 11_0 CS UAV u0..u7); runtime limit is LnvGpuCaps::max_storage_*_per_stage */

typedef uint32_t LnvGpuShaderFlags;
#define LNV_GPU_SHADER_FLAG_STORAGE_TEXTURES_WRITE_ONLY 0x1u /* RFC-0022 Rev-OQ-3: shaderc verified all STORAGE_TEXTURE[_ARRAY] bindings are write-only */

/**
 * One resource a shader uses, from shader reflection (generated by shaderc).
 * `group`/`binding` address it in bind groups (Vulkan descriptor set/binding). `slot` is the
 * flat per-kind index the compiled shader uses on backends without binding groups: the D3D11
 * register (b# uniform buffers, t# textures and read-only storage buffers, s# samplers, u#
 * read-write storage buffers and storage textures) or the Metal argument index. Slots of the
 * same register class must be unique within a shader; each stage has separate slots.
 */
typedef struct LnvGpuBindingDecl {
    uint32_t group;               /* < LNV_GPU_MAX_BIND_GROUPS; 0 = per frame, 1 = per batch, 2 = per object */
    uint32_t binding;             /* < LNV_GPU_MAX_BINDINGS_PER_GROUP */
    LnvGpuBindingKind kind;
    uint32_t min_size;            /* uniform buffers: bytes the shader reads; 0 = unchecked */
    uint32_t slot;                /* < LNV_GPU_MAX_{UNIFORM,TEXTURE,SAMPLER,STORAGE}_SLOTS for its register class */
} LnvGpuBindingDecl;

typedef struct LnvGpuShaderDesc {
    uint32_t size;                /* = sizeof(LnvGpuShaderDesc) */
    LnvGpuShaderStage stage;      /* exactly one stage (VERTEX, FRAGMENT, or COMPUTE) */
    LnvGpuShaderFormat format;    /* must equal LnvGpuCaps::shader_format */
    const void *code;
    size_t code_size;
    const char *entry_point;      /* NULL = "main" */
    const LnvGpuBindingDecl *bindings;
    uint32_t binding_count;
    const char *debug_name;
    /* RFC-0022 (read only when `size` covers them; populated by shaderc): */
    uint32_t workgroup_size[3];   /* LNV_GPU_STAGE_COMPUTE: [numthreads(x,y,z)] >= 1; non-CS: {0, 0, 0} */
    LnvGpuShaderFlags flags;      /* LNV_GPU_SHADER_FLAG_* (STORAGE_TEXTURES_WRITE_ONLY required in lnv_gpu_shader_create and lnv_gpu_compute_pipeline_create if binding storage textures) */
} LnvGpuShaderDesc;

LNV_INLINE LnvGpuShaderDesc lnv_gpu_shader_desc_default(void)
{
    LnvGpuShaderDesc d;
    d.size = (uint32_t)sizeof(LnvGpuShaderDesc);
    d.stage = 0u;
    d.format = 0u;
    d.code = NULL;
    d.code_size = 0u;
    d.entry_point = NULL;
    d.bindings = NULL;
    d.binding_count = 0u;
    d.debug_name = NULL;
    d.workgroup_size[0] = 0u;
    d.workgroup_size[1] = 0u;
    d.workgroup_size[2] = 0u;
    d.flags = 0u;
    return d;
}

/** Create a shader object from compiled bytecode/source. @thread owner thread @ownership Caller owns `*out_shader`; destroy with `lnv_gpu_shader_destroy`. @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_UNSUPPORTED, LNV_ERR_OUT_OF_MEMORY, LNV_ERR_DEVICE_LOST, or LNV_ERR_WRONG_THREAD. */
LNV_MUST_CHECK LNV_API LnvResult lnv_gpu_shader_create(LnvGpuDevice *device, const LnvGpuShaderDesc *desc, LnvGpuShader *out_shader);
/** Invalidate the handle now; released after last possible GPU use. @thread owner thread @ownership Releases `shader`. @return None. */
LNV_API void lnv_gpu_shader_destroy(LnvGpuDevice *device, LnvGpuShader shader);

/* ==== Pipelines =============================================================================== */

typedef uint32_t LnvGpuVertexFormat;
#define LNV_GPU_VERTEX_FLOAT 1u
#define LNV_GPU_VERTEX_FLOAT2 2u
#define LNV_GPU_VERTEX_FLOAT3 3u
#define LNV_GPU_VERTEX_FLOAT4 4u
#define LNV_GPU_VERTEX_UNORM8X4 5u
#define LNV_GPU_VERTEX_UINT8X4 6u
#define LNV_GPU_VERTEX_UNORM16X2 7u
#define LNV_GPU_VERTEX_UINT32 8u

/** Size in bytes of a vertex format; 0 if unknown. @thread any-thread @ownership None. @return Byte size or 0. */
LNV_API uint32_t lnv_gpu_vertex_format_size(LnvGpuVertexFormat format);

typedef uint32_t LnvGpuVertexStep;
#define LNV_GPU_STEP_VERTEX 0u
#define LNV_GPU_STEP_INSTANCE 1u

typedef struct LnvGpuVertexBufferLayout {
    uint32_t stride;              /* multiple of 4, <= LNV_GPU_MAX_VERTEX_STRIDE */
    LnvGpuVertexStep step;
} LnvGpuVertexBufferLayout;

typedef struct LnvGpuVertexAttribute {
    uint32_t location;            /* shader input location, < 16, unique */
    LnvGpuVertexFormat format;
    uint32_t offset;              /* within the vertex, multiple of 4 */
    uint32_t buffer;              /* index into vertex_buffers */
} LnvGpuVertexAttribute;

typedef uint32_t LnvGpuTopology;
#define LNV_GPU_TOPOLOGY_TRIANGLE_LIST 0u
#define LNV_GPU_TOPOLOGY_TRIANGLE_STRIP 1u
#define LNV_GPU_TOPOLOGY_LINE_LIST 2u
#define LNV_GPU_TOPOLOGY_LINE_STRIP 3u
#define LNV_GPU_TOPOLOGY_POINT_LIST 4u

typedef uint32_t LnvGpuCullMode;
#define LNV_GPU_CULL_NONE 0u
#define LNV_GPU_CULL_FRONT 1u
#define LNV_GPU_CULL_BACK 2u

typedef uint32_t LnvGpuFrontFace;
#define LNV_GPU_FRONT_CCW 0u
#define LNV_GPU_FRONT_CW 1u

typedef uint32_t LnvGpuBlendFactor;
#define LNV_GPU_BLEND_ZERO 0u
#define LNV_GPU_BLEND_ONE 1u
#define LNV_GPU_BLEND_SRC_COLOR 2u
#define LNV_GPU_BLEND_ONE_MINUS_SRC_COLOR 3u
#define LNV_GPU_BLEND_SRC_ALPHA 4u
#define LNV_GPU_BLEND_ONE_MINUS_SRC_ALPHA 5u
#define LNV_GPU_BLEND_DST_COLOR 6u
#define LNV_GPU_BLEND_ONE_MINUS_DST_COLOR 7u
#define LNV_GPU_BLEND_DST_ALPHA 8u
#define LNV_GPU_BLEND_ONE_MINUS_DST_ALPHA 9u

typedef uint32_t LnvGpuBlendOp;
#define LNV_GPU_BLEND_OP_ADD 0u
#define LNV_GPU_BLEND_OP_SUBTRACT 1u
#define LNV_GPU_BLEND_OP_REVERSE_SUBTRACT 2u
#define LNV_GPU_BLEND_OP_MIN 3u
#define LNV_GPU_BLEND_OP_MAX 4u

typedef struct LnvGpuBlendState {
    bool enabled;                 /* needs a blendable target format */
    LnvGpuBlendFactor src_color, dst_color;
    LnvGpuBlendOp color_op;
    LnvGpuBlendFactor src_alpha, dst_alpha;
    LnvGpuBlendOp alpha_op;
} LnvGpuBlendState;

/* Color write mask: 0 = all channels (the zero default), LNV_GPU_WRITE_NONE disables writes. */
#define LNV_GPU_WRITE_R 0x1u
#define LNV_GPU_WRITE_G 0x2u
#define LNV_GPU_WRITE_B 0x4u
#define LNV_GPU_WRITE_A 0x8u
#define LNV_GPU_WRITE_NONE 0x10u

typedef struct LnvGpuColorTarget {
    LnvGpuFormat format;
    LnvGpuBlendState blend;
    uint32_t write_mask;
} LnvGpuColorTarget;

typedef uint32_t LnvGpuStencilOp;
#define LNV_GPU_STENCIL_KEEP       0u
#define LNV_GPU_STENCIL_ZERO       1u
#define LNV_GPU_STENCIL_REPLACE    2u
#define LNV_GPU_STENCIL_INCR_CLAMP 3u
#define LNV_GPU_STENCIL_DECR_CLAMP 4u
#define LNV_GPU_STENCIL_INVERT     5u
#define LNV_GPU_STENCIL_INCR_WRAP  6u
#define LNV_GPU_STENCIL_DECR_WRAP  7u

typedef struct LnvGpuStencilFaceState {
    LnvGpuCompareOp compare;      /* 0 = ALWAYS */
    LnvGpuStencilOp fail_op;
    LnvGpuStencilOp depth_fail_op;
    LnvGpuStencilOp pass_op;
} LnvGpuStencilFaceState;

typedef struct LnvGpuDepthStencilState {
    LnvGpuFormat format;          /* UNDEFINED = no depth/stencil attachment */
    bool depth_test;
    bool depth_write;
    LnvGpuCompareOp depth_compare;/* 0 = LNV_GPU_COMPARE_LESS (for reverse-Z set GREATER or GREATER_EQUAL) */
    bool stencil_test;
    uint8_t stencil_read_mask;    /* 0xFF recommended when stencil_test is true */
    uint8_t stencil_write_mask;
    LnvGpuStencilFaceState stencil_front;
    LnvGpuStencilFaceState stencil_back;
    int32_t depth_bias;           /* constant depth bias units */
    float depth_bias_slope_scale; /* slope-scaled depth bias (shadow mapping) */
    float depth_bias_clamp;       /* 0 = unclamped; treated as 0 when LNV_GPU_FEATURE_DEPTH_BIAS_CLAMP is 0 */
} LnvGpuDepthStencilState;

typedef struct LnvGpuPipelineDesc {
    uint32_t size;                /* = sizeof(LnvGpuPipelineDesc) */
    LnvGpuShader vertex_shader;
    LnvGpuShader fragment_shader; /* may be {0} iff color_target_count == 0 and depth_stencil != NULL (depth-only pass) */
    const LnvGpuVertexBufferLayout *vertex_buffers;
    uint32_t vertex_buffer_count;
    const LnvGpuVertexAttribute *attributes;
    uint32_t attribute_count;
    LnvGpuTopology topology;
    LnvGpuCullMode cull_mode;
    LnvGpuFrontFace front_face;
    const LnvGpuColorTarget *color_targets;
    uint32_t color_target_count;  /* 1..LNV_GPU_MAX_COLOR_TARGETS (or 0 iff depth_stencil != NULL) */
    uint32_t sample_count;        /* 0 or 1 = non-MSAA; 2/4/8 matching render pass attachments */
    const char *debug_name;
    /* RFC-0022 (read only when `size` covers it): NULL or format == UNDEFINED means no depth/stencil */
    const LnvGpuDepthStencilState *depth_stencil;
} LnvGpuPipelineDesc;

LNV_INLINE LnvGpuPipelineDesc lnv_gpu_pipeline_desc_default(void)
{
    LnvGpuPipelineDesc d;
    d.size = (uint32_t)sizeof(LnvGpuPipelineDesc);
    d.vertex_shader.id = 0u;
    d.fragment_shader.id = 0u;
    d.vertex_buffers = NULL;
    d.vertex_buffer_count = 0u;
    d.attributes = NULL;
    d.attribute_count = 0u;
    d.topology = 0u;
    d.cull_mode = 0u;
    d.front_face = 0u;
    d.color_targets = NULL;
    d.color_target_count = 0u;
    d.sample_count = 0u;
    d.debug_name = NULL;
    d.depth_stencil = NULL;
    return d;
}

/**
 * Create a graphics pipeline. The bindings of both shaders are merged into the pipeline layout;
 * the same (group, binding) declared with different kinds is an error. The shaders may be
 * destroyed afterwards.
 * @thread owner thread
 * @ownership Caller owns `*out_pipeline`; destroy with `lnv_gpu_pipeline_destroy`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, LNV_ERR_UNSUPPORTED, LNV_ERR_OUT_OF_MEMORY, LNV_ERR_DEVICE_LOST, or LNV_ERR_WRONG_THREAD.
 */
LNV_MUST_CHECK LNV_API LnvResult lnv_gpu_pipeline_create(LnvGpuDevice *device, const LnvGpuPipelineDesc *desc,
                                                         LnvGpuPipeline *out_pipeline);
/** Invalidate the handle now; released after last possible GPU use. @thread owner thread @ownership Releases `pipeline`. @return None. */
LNV_API void lnv_gpu_pipeline_destroy(LnvGpuDevice *device, LnvGpuPipeline pipeline);

typedef struct LnvGpuComputePipelineDesc {
    uint32_t size;                /* = sizeof(LnvGpuComputePipelineDesc) */
    LnvGpuShader compute_shader;  /* stage == LNV_GPU_STAGE_COMPUTE */
    const char *debug_name;
} LnvGpuComputePipelineDesc;

/** Frozen 1.0 minimum byte size of LnvGpuComputePipelineDesc (RFC-0022). Never update when appending 1.1+ fields. */
#if !defined(LNV_TEST_ALLOW_SIZE_1_0_OVERRIDE_) || !defined(LNV_GPU_COMPUTE_PIPELINE_DESC_SIZE_1_0)
#  define LNV_GPU_COMPUTE_PIPELINE_DESC_SIZE_1_0 ((uint32_t)LNV_SIZE_THROUGH(LnvGpuComputePipelineDesc, debug_name))
#endif

LNV_INLINE LnvGpuComputePipelineDesc lnv_gpu_compute_pipeline_desc_default(void)
{
#ifdef __cplusplus
    LnvGpuComputePipelineDesc d = {};
#else
    LnvGpuComputePipelineDesc d = {0};
#endif
    d.size = (uint32_t)sizeof(LnvGpuComputePipelineDesc);
    return d;
}

/**
 * Create a compute pipeline (RFC-0022). The shader handle may be destroyed afterwards.
 * Requires LNV_GPU_FEATURE_COMPUTE; shaders declaring STORAGE_TEXTURE[_ARRAY] must carry
 * LNV_GPU_SHADER_FLAG_STORAGE_TEXTURES_WRITE_ONLY (enforced in both lnv_gpu_shader_create and
 * lnv_gpu_compute_pipeline_create; otherwise LNV_ERR_UNSUPPORTED).
 * @return LNV_OK, LNV_ERR_UNSUPPORTED, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE,
 *         LNV_ERR_OUT_OF_MEMORY, LNV_ERR_DEVICE_LOST, LNV_ERR_WRONG_THREAD.
 * @ownership Caller owns the handle; destroy with lnv_gpu_compute_pipeline_destroy.
 * @thread owner thread
 * @stability stable
 */
LNV_MUST_CHECK LNV_API LnvResult lnv_gpu_compute_pipeline_create(LnvGpuDevice *device,
                                                                 const LnvGpuComputePipelineDesc *desc,
                                                                 LnvGpuComputePipeline *out_pipeline);

/**
 * Invalidate the compute pipeline handle now; native object released after last possible GPU use (RFC-0022).
 * Accepts stale/null handles.
 * @return void.
 * @ownership Releases the handle.
 * @thread owner thread
 * @stability stable
 */
LNV_API void lnv_gpu_compute_pipeline_destroy(LnvGpuDevice *device, LnvGpuComputePipeline pipeline);

/* ==== Swapchains ============================================================================== */

/** Swapchain alpha composition mode (RFC-0030 §2). @stability experimental */
typedef uint32_t LnvGpuAlphaMode;
#define LNV_GPU_ALPHA_OPAQUE        0u /* default: preserves existing opaque behavior */
#define LNV_GPU_ALPHA_PREMULTIPLIED 1u /* transparent window backing (RGB premultiplied by A) */

typedef struct LnvGpuSwapchainDesc {
    uint32_t size;                /* = sizeof(LnvGpuSwapchainDesc) */
    LnvNativeSurface surface;     /* borrowed: must stay valid until the swapchain is destroyed */
    uint32_t width, height;       /* pixels */
    LnvGpuFormat format;          /* 0 = device/surface preferred format (query with lnv_gpu_swapchain_format); or explicit BGRA8/RGBA8 (+_SRGB) / RGBA16_FLOAT */
    LnvGpuPresentMode present_mode;
    const char *debug_name;
    /* Tail extension (RFC-0030 §2, read via LNV_DESC_HAS; @stability experimental). */
    LnvGpuAlphaMode alpha_mode;
    /** How the screen understands the values (RFC-0055); `format` must fit or be 0. @stability experimental */
    LnvGpuColorSpace color_space;
} LnvGpuSwapchainDesc;

LNV_INLINE LnvGpuSwapchainDesc lnv_gpu_swapchain_desc_default(void)
{
    LnvGpuSwapchainDesc d;
    d.size = (uint32_t)sizeof(LnvGpuSwapchainDesc);
    d.surface.kind = LNV_NATIVE_SURFACE_NONE;
    d.surface.display = NULL;
    d.surface.window = NULL;
    d.surface.window_id = 0u;
    d.surface.layer = NULL;
    d.width = 0u;
    d.height = 0u;
    d.format = LNV_GPU_FORMAT_UNDEFINED;
    d.present_mode = LNV_GPU_PRESENT_FIFO;
    d.debug_name = NULL;
    d.alpha_mode = LNV_GPU_ALPHA_OPAQUE;
    d.color_space = LNV_GPU_COLOR_SPACE_SRGB;
    return d;
}

/** Create a swapchain targeting `desc->surface`. For `LNV_GPU_ALPHA_PREMULTIPLIED` on Windows, DirectComposition hosts the swapchain and `LNV_GPU_PRESENT_IMMEDIATE` presents tear-free (no `DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING`). @thread owner thread @ownership Caller owns `*out_swapchain`; destroy with `lnv_gpu_swapchain_destroy` before `device` and the native surface. @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION, LNV_ERR_BUSY, LNV_ERR_UNSUPPORTED, LNV_ERR_OUT_OF_MEMORY, LNV_ERR_IO, LNV_ERR_DEVICE_LOST, or LNV_ERR_WRONG_THREAD. */
LNV_MUST_CHECK LNV_API LnvResult lnv_gpu_swapchain_create(LnvGpuDevice *device, const LnvGpuSwapchainDesc *desc,
                                                          LnvGpuSwapchain **out_swapchain);
/** Accepts NULL. Must not be called between acquire and present in the same frame. macOS: if the window is closed next, hide it first (`lnv_platform_window_hide`, `-[NSWindow orderOut:]`), or the system keeps its last picture in memory; `lnv_window_destroy` does. @thread owner thread @ownership Consumes `swapchain`. @return None. */
LNV_API void lnv_gpu_swapchain_destroy(LnvGpuSwapchain *swapchain);
/**
 * Return the concrete pixel format chosen for `swapchain` (RFC-0022 B-02).
 * Useful when LnvGpuSwapchainDesc::format was LNV_GPU_FORMAT_UNDEFINED (0).
 * @return A concrete LnvGpuFormat, or LNV_GPU_FORMAT_UNDEFINED if `swapchain` is NULL.
 * @ownership Borrows `swapchain`.
 * @thread any-thread
 * @stability stable
 */
LNV_API LnvGpuFormat lnv_gpu_swapchain_format(const LnvGpuSwapchain *swapchain);
/** Resize outside a frame (e.g. after a window resize). 0 x 0 marks the surface as not presentable. @thread owner thread @ownership Borrows `swapchain`. @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION, LNV_ERR_DEVICE_LOST, LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_WRONG_THREAD. */
LNV_API LnvResult lnv_gpu_swapchain_resize(LnvGpuSwapchain *swapchain, uint32_t width, uint32_t height);
/**
 * The colour spaces that a swapchain on `surface` can have now (RFC-0055). It can change when the window moves to another display
 * or the user changes the settings of the display; whether the display really shows more than sRGB is for the system to say
 * (lnv_platform_window_display_color).
 * @return Bits (1u << LNV_GPU_COLOR_SPACE_...); that of LNV_GPU_COLOR_SPACE_SRGB is always set.
 * @ownership Borrows `device` and `surface`.
 * @thread owner thread
 * @stability experimental
 */
LNV_API uint32_t lnv_gpu_surface_color_spaces(LnvGpuDevice *device, const LnvNativeSurface *surface);
/**
 * Change the format and the colour space of `swapchain` outside a frame (RFC-0055). Size, present mode and alpha mode stay, and the
 * window does not flash as it would with a new swapchain. After an error the swapchain is as it was.
 * @param format 0 = the one that fits: RGBA16_FLOAT for LNV_GPU_COLOR_SPACE_SCRGB_LINEAR, else the 8-bit format that the surface
 *               prefers; if `color_space` is what the swapchain has already, the format stays, too.
 * @ownership Borrows `swapchain`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT (unknown colour space, or `format` does not go with it), LNV_ERR_UNSUPPORTED (the surface
 *         does not have it now), LNV_ERR_PRECONDITION (inside a frame), LNV_ERR_DEVICE_LOST, LNV_ERR_OUT_OF_MEMORY, LNV_ERR_IO, or
 *         LNV_ERR_WRONG_THREAD.
 * @thread owner thread
 * @stability experimental
 */
LNV_API LnvResult lnv_gpu_swapchain_set_color_space(LnvGpuSwapchain *swapchain, LnvGpuFormat format,
                                                    LnvGpuColorSpace color_space);
/**
 * Frame pacing (09-frame-scheduling §2, RFC-0003): wait until the swapchain can take another frame,
 * so that input can be sampled after the wait instead of before it. Uses the DXGI frame-latency
 * waitable object (D3D11), VK_KHR_present_wait (Vulkan, where the device has it), what the drawables say (Metal), or the times that
 * Android tells of the frames before (VK_GOOGLE_display_timing, EGL_ANDROID_get_frame_timestamps: as few of them wait for the
 * display as possible without a refresh being missed). The next lnv_gpu_swapchain_acquire then does not wait again. Without such a signal, or for a 0 x 0
 * swapchain, it returns LNV_OK at once (acquire and present still block as the driver requires).
 * @param timeout_ns < 0 = no limit.
 * @ownership Borrows `swapchain`.
 * @return LNV_OK, LNV_ERR_TIMEOUT, LNV_ERR_PRECONDITION (inside a frame), LNV_ERR_DEVICE_LOST, LNV_ERR_WRONG_THREAD.
 * @thread owner thread
 */
LNV_API LnvResult lnv_gpu_swapchain_wait(LnvGpuSwapchain *swapchain, int64_t timeout_ns);
/**
 * Get this frame's back buffer as a render-target texture. The handle stays valid until present.
 * @thread owner thread
 * @ownership Borrows `swapchain`; `*out_texture` is owned by `swapchain` until `lnv_gpu_swapchain_present`.
 * @return LNV_OK, LNV_ERR_BUSY (surface not presentable now, e.g. minimized: skip rendering),
 *         LNV_ERR_PRECONDITION (no open frame, or already acquired), LNV_ERR_DEVICE_LOST.
 */
LNV_MUST_CHECK LNV_API LnvResult lnv_gpu_swapchain_acquire(LnvGpuSwapchain *swapchain, LnvGpuTexture *out_texture);
/** Present the acquired image after the commands rendering to it were submitted. @thread owner thread @ownership Borrows `swapchain`. @return LNV_OK, LNV_ERR_PRECONDITION, LNV_ERR_DEVICE_LOST, or LNV_ERR_WRONG_THREAD. */
LNV_MUST_CHECK LNV_API LnvResult lnv_gpu_swapchain_present(LnvGpuSwapchain *swapchain);

/* ==== Swapchain presentation feedback (RFC-0033 §2.3) ========================================== */

#define LNV_GPU_PRESENT_FEEDBACK_DROPPED (1u << 0)

/**
 * When a presented image appeared on the display. Array element, no `size`.
 * @stability experimental
 */
typedef struct LnvGpuPresentFeedback {
    uint64_t present;      /* lnv_gpu_swapchain_present_count right after that present */
    int64_t display_ns;    /* lnv_time_now_ns domain; -1 = not known */
    uint32_t flags;        /* LNV_GPU_PRESENT_FEEDBACK_DROPPED */
    uint32_t reserved;     /* 0 */
} LnvGpuPresentFeedback;

/**
 * Successful presents since `swapchain` was created; resizing does not reset it.
 * @thread owner thread
 * @ownership Borrows `swapchain`.
 * @return Monotonic count starting at 0 (0 if `swapchain` is NULL).
 * @stability experimental
 */
LNV_API uint64_t lnv_gpu_swapchain_present_count(const LnvGpuSwapchain *swapchain);

/**
 * Enable or disable display-time feedback collection on `swapchain`. Off by default.
 * @thread owner thread
 * @ownership Borrows `swapchain`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT (NULL), LNV_ERR_UNSUPPORTED (backend or swapchain has no display times),
 *         LNV_ERR_DEVICE_LOST, LNV_ERR_WRONG_THREAD, or backend error.
 * @stability experimental
 */
LNV_API LnvResult lnv_gpu_swapchain_set_present_feedback(LnvGpuSwapchain *swapchain, bool enabled);

/**
 * Take up to `capacity` presentation feedback records in ascending `present` order. Never blocks.
 * Receiving feedback for present `N` guarantees earlier pending presents `< N` will not receive feedback.
 * @thread owner thread
 * @ownership Borrows `swapchain`; writes caller-owned `out[0..return-1]`.
 * @return Number of records written (0 if none, disabled, or `swapchain`/`out` is NULL or `capacity == 0`).
 * @stability experimental
 */
LNV_API uint32_t lnv_gpu_swapchain_poll_present_feedback(LnvGpuSwapchain *swapchain,
                                                         LnvGpuPresentFeedback *out, uint32_t capacity);

/* ==== Command recording ======================================================================= */

typedef uint32_t LnvGpuLoadOp;
#define LNV_GPU_LOAD_CLEAR 0u
#define LNV_GPU_LOAD_LOAD 1u
#define LNV_GPU_LOAD_DONT_CARE 2u

typedef uint32_t LnvGpuStoreOp;
#define LNV_GPU_STORE_STORE 0u
#define LNV_GPU_STORE_DONT_CARE 1u

typedef struct LnvGpuColorAttachment {
    LnvGpuTexture texture;        /* RENDER_TARGET usage */
    LnvGpuLoadOp load;
    LnvGpuStoreOp store;
    float clear[4];               /* used with LNV_GPU_LOAD_CLEAR; in the attachment's color space */
    /* RFC-0022 (zero-initialized defaults match Phase 1-4 behavior): */
    uint32_t mip_level;           /* 0 = mip 0 */
    uint32_t array_layer;         /* 0 = layer 0 (2D_ARRAY layer / CUBE face 0..5) */
    LnvGpuTexture resolve_texture;/* {0} = no MSAA resolve */
    uint32_t resolve_mip;         /* 0 = mip 0 */
    uint32_t resolve_layer;       /* 0 = layer 0 */
} LnvGpuColorAttachment;

typedef struct LnvGpuDepthStencilAttachment {
    LnvGpuTexture texture;        /* DEPTH_STENCIL usage */
    uint32_t mip_level;           /* 0 = mip 0 */
    uint32_t array_layer;         /* 0 = layer 0 (CSM cascade / cubemap face) */
    LnvGpuLoadOp depth_load;
    LnvGpuStoreOp depth_store;
    float clear_depth;            /* [0.0, 1.0]; 0.0 for reverse-Z, 1.0 for standard-Z */
    LnvGpuLoadOp stencil_load;    /* ignored on depth-only formats */
    LnvGpuStoreOp stencil_store;
    uint32_t clear_stencil;       /* low 8 bits used */
    bool depth_read_only;         /* read-only depth attachment (forbids depth_write == true and depth_load == CLEAR) */
} LnvGpuDepthStencilAttachment;

typedef struct LnvGpuRenderPassDesc {
    uint32_t size;                                    /* = sizeof(LnvGpuRenderPassDesc) (RFC-0022 OQ-2) */
    const LnvGpuColorAttachment *color;               /* may be NULL iff color_count == 0 && depth_stencil != NULL */
    uint32_t color_count;                             /* 0..LNV_GPU_MAX_COLOR_TARGETS; all attachments same mip size & sample_count */
    const LnvGpuDepthStencilAttachment *depth_stencil;/* NULL = no depth/stencil attachment */
} LnvGpuRenderPassDesc;

/** Frozen 1.0 minimum byte size of LnvGpuRenderPassDesc (RFC-0022 OQ-2). Never update when appending 1.1+ fields. */
#if !defined(LNV_TEST_ALLOW_SIZE_1_0_OVERRIDE_) || !defined(LNV_GPU_RENDER_PASS_DESC_SIZE_1_0)
#  define LNV_GPU_RENDER_PASS_DESC_SIZE_1_0 ((uint32_t)LNV_SIZE_THROUGH(LnvGpuRenderPassDesc, depth_stencil))
#endif

LNV_INLINE LnvGpuRenderPassDesc lnv_gpu_render_pass_desc_default(void)
{
#ifdef __cplusplus
    LnvGpuRenderPassDesc d = {};
#else
    LnvGpuRenderPassDesc d = {0};
#endif
    d.size = (uint32_t)sizeof(LnvGpuRenderPassDesc);
    return d;
}

typedef uint32_t LnvGpuIndexFormat;
#define LNV_GPU_INDEX_U16 0u
#define LNV_GPU_INDEX_U32 1u

/** One binding of a bind group: set exactly one of buffer, texture, sampler. */
typedef struct LnvGpuBindGroupEntry {
    uint32_t binding;
    LnvGpuBuffer buffer;          /* UNIFORM or STORAGE usage */
    uint64_t offset;              /* UNIFORM: multiple of uniform_offset_alignment; STORAGE: multiple of storage_offset_alignment */
    uint64_t range;               /* 0 = to the end of the buffer (UNIFORM <= max_uniform_block_size; STORAGE multiple of 4) */
    LnvGpuTexture texture;        /* SAMPLED or STORAGE usage */
    LnvGpuSampler sampler;
    /* RFC-0022 (zero-initialized defaults match Phase 1-4 behavior): */
    uint32_t mip_level;           /* STORAGE_TEXTURE[_ARRAY] only: target mip level (0 for SAMPLED textures) */
    uint32_t array_layer;         /* STORAGE_TEXTURE only: target slice (0 for 2D; STORAGE_TEXTURE_ARRAY binds full array) */
} LnvGpuBindGroupEntry;

typedef struct LnvGpuBindGroupDesc {
    const LnvGpuBindGroupEntry *entries;
    uint32_t entry_count;         /* <= LNV_GPU_MAX_BINDINGS_PER_GROUP */
} LnvGpuBindGroupDesc;

/* Standard indirect command argument layouts (byte-identical across D3D11, D3D12, Vulkan, Metal; RFC-0022). */
typedef struct LnvGpuDrawIndirectArgs {
    uint32_t vertex_count;
    uint32_t instance_count;
    uint32_t first_vertex;
    uint32_t first_instance;
} LnvGpuDrawIndirectArgs;

typedef struct LnvGpuDrawIndexedIndirectArgs {
    uint32_t index_count;
    uint32_t instance_count;
    uint32_t first_index;
    int32_t  base_vertex;
    uint32_t first_instance;
} LnvGpuDrawIndexedIndirectArgs;

typedef struct LnvGpuDispatchIndirectArgs {
    uint32_t groups_x;
    uint32_t groups_y;
    uint32_t groups_z;
} LnvGpuDispatchIndirectArgs;

/**
 * Get a command buffer for the open frame. It must be submitted with lnv_gpu_submit in the same frame.
 * @thread owner thread
 * @ownership Caller submits `*out_cmd` via `lnv_gpu_submit` in the same frame.
 * @return LNV_OK, LNV_ERR_PRECONDITION (no open frame), LNV_ERR_LIMIT_EXCEEDED (LNV_GPU_MAX_COMMAND_BUFFERS unsubmitted),
 *         LNV_ERR_DEVICE_LOST.
 */
LNV_MUST_CHECK LNV_API LnvResult lnv_gpu_acquire_command_buffer(LnvGpuDevice *device, LnvGpuCommandBuffer **out_cmd);

/**
 * Submit and release the command buffer. Pending buffer/texture updates are applied first.
 * @thread owner thread
 * @ownership Consumes `cmd`.
 * @return LNV_OK; the first recording error of `cmd` (nothing of it executes; see lnv_context_last_error);
 *         LNV_ERR_PRECONDITION (render pass, compute pass, or timing scope still open); LNV_ERR_DEVICE_LOST.
 */
LNV_MUST_CHECK LNV_API LnvResult lnv_gpu_submit(LnvGpuDevice *device, LnvGpuCommandBuffer *cmd);

/** First recording error so far (LNV_OK if none). @thread owner thread @ownership Borrows `cmd`. @return First sticky `LnvResult` on `cmd`. */
LNV_MUST_CHECK LNV_API LnvResult lnv_gpu_cmd_error(const LnvGpuCommandBuffer *cmd);

/** Begin a render pass described by `desc`. @thread owner thread @ownership Borrows `cmd` and `desc` for the call. @return None (errors recorded on `cmd`). */
LNV_API void lnv_gpu_cmd_begin_render_pass(LnvGpuCommandBuffer *cmd, const LnvGpuRenderPassDesc *desc);
/** End the open render pass. @thread owner thread @ownership Borrows `cmd`. @return None (errors recorded on `cmd`). */
LNV_API void lnv_gpu_cmd_end_render_pass(LnvGpuCommandBuffer *cmd);
/** The pipeline's color targets must match the pass attachments in count and format. @thread owner thread @ownership Borrows `cmd`. @return None (errors recorded on `cmd`). */
LNV_API void lnv_gpu_cmd_set_pipeline(LnvGpuCommandBuffer *cmd, LnvGpuPipeline pipeline);
/** Defaults to the whole attachment at the start of a pass. @thread owner thread @ownership Borrows `cmd`. @return None (errors recorded on `cmd`). */
LNV_API void lnv_gpu_cmd_set_viewport(LnvGpuCommandBuffer *cmd, float x, float y, float width, float height,
                                      float min_depth, float max_depth);
/** Set the scissor rectangle inside an open render pass. @thread owner thread @ownership Borrows `cmd`. @return None (errors recorded on `cmd`). */
LNV_API void lnv_gpu_cmd_set_scissor(LnvGpuCommandBuffer *cmd, uint32_t x, uint32_t y, uint32_t width, uint32_t height);
/**
 * Set the dynamic stencil reference value (low 8 bits used) inside an open render pass (RFC-0022).
 * Resets to 0 at the start of every render pass. Calling outside a render pass records LNV_ERR_PRECONDITION.
 * @return void (errors recorded on `cmd`).
 * @ownership Borrows `cmd`.
 * @thread owner thread
 * @stability stable
 */
LNV_API void lnv_gpu_cmd_set_stencil_reference(LnvGpuCommandBuffer *cmd, uint32_t reference);
/** Bind a vertex buffer slot inside an open render pass. @thread owner thread @ownership Borrows `cmd`. @return None (errors recorded on `cmd`). */
LNV_API void lnv_gpu_cmd_set_vertex_buffer(LnvGpuCommandBuffer *cmd, uint32_t slot, LnvGpuBuffer buffer, uint64_t offset);
/** Bind an index buffer inside an open render pass. @thread owner thread @ownership Borrows `cmd`. @return None (errors recorded on `cmd`). */
LNV_API void lnv_gpu_cmd_set_index_buffer(LnvGpuCommandBuffer *cmd, LnvGpuBuffer buffer, uint64_t offset,
                                          LnvGpuIndexFormat format);
/** Bind a group of resources inside an open render or compute pass. @thread owner thread @ownership Borrows `cmd` and `desc` for the call. @return None (errors recorded on `cmd`). */
LNV_API void lnv_gpu_cmd_set_bind_group(LnvGpuCommandBuffer *cmd, uint32_t group, const LnvGpuBindGroupDesc *desc);
/** Copy `size` bytes into per-frame memory and bind them as uniform buffer (group, binding) inside a render or compute pass. @thread owner thread @ownership Copies bytes from `data`. @return None (errors recorded on `cmd`). */
LNV_API void lnv_gpu_cmd_push_uniforms(LnvGpuCommandBuffer *cmd, uint32_t group, uint32_t binding, const void *data,
                                       uint32_t size);
/** Record a non-indexed draw call inside an open render pass. @thread owner thread @ownership Borrows `cmd`. @return None (errors recorded on `cmd`). */
LNV_API void lnv_gpu_cmd_draw(LnvGpuCommandBuffer *cmd, uint32_t vertex_count, uint32_t instance_count,
                              uint32_t first_vertex, uint32_t first_instance);
/** Record an indexed draw call inside an open render pass. @thread owner thread @ownership Borrows `cmd`. @return None (errors recorded on `cmd`). */
LNV_API void lnv_gpu_cmd_draw_indexed(LnvGpuCommandBuffer *cmd, uint32_t index_count, uint32_t instance_count,
                                      uint32_t first_index, int32_t base_vertex, uint32_t first_instance);
/**
 * Draw primitives with arguments read from `buffer` (LNV_GPU_BUFFER_INDIRECT) at `offset` (multiple of 4) (RFC-0022).
 * Requires LNV_GPU_FEATURE_INDIRECT_DRAW and an open render pass. Buffer must contain at least
 * sizeof(LnvGpuDrawIndirectArgs) bytes from `offset`.
 * @return void (errors recorded on `cmd`).
 * @ownership Borrows `cmd`.
 * @thread owner thread
 * @stability stable
 */
LNV_API void lnv_gpu_cmd_draw_indirect(LnvGpuCommandBuffer *cmd, LnvGpuBuffer buffer, uint64_t offset);
/**
 * Indexed draw with arguments read from `buffer` (LNV_GPU_BUFFER_INDIRECT) at `offset` (multiple of 4) (RFC-0022).
 * Requires LNV_GPU_FEATURE_INDIRECT_DRAW, an open render pass, and a bound index buffer. Buffer must contain
 * at least sizeof(LnvGpuDrawIndexedIndirectArgs) bytes from `offset`.
 * @return void (errors recorded on `cmd`).
 * @ownership Borrows `cmd`.
 * @thread owner thread
 * @stability stable
 */
LNV_API void lnv_gpu_cmd_draw_indexed_indirect(LnvGpuCommandBuffer *cmd, LnvGpuBuffer buffer, uint64_t offset);

/**
 * Begin a compute pass outside any render or compute pass (RFC-0022). Requires LNV_GPU_FEATURE_COMPUTE.
 * Graphics commands, copy commands, timing commands, and nested passes are forbidden until end_compute_pass.
 * @return void (errors recorded on `cmd`).
 * @ownership Borrows `cmd`.
 * @thread owner thread
 * @stability stable
 */
LNV_API void lnv_gpu_cmd_begin_compute_pass(LnvGpuCommandBuffer *cmd);
/**
 * End the open compute pass (RFC-0022).
 * @return void (errors recorded on `cmd`).
 * @ownership Borrows `cmd`.
 * @thread owner thread
 * @stability stable
 */
LNV_API void lnv_gpu_cmd_end_compute_pass(LnvGpuCommandBuffer *cmd);
/**
 * Bind a compute pipeline inside an open compute pass (RFC-0022).
 * @return void (errors recorded on `cmd`).
 * @ownership Borrows `cmd`.
 * @thread owner thread
 * @stability stable
 */
LNV_API void lnv_gpu_cmd_set_compute_pipeline(LnvGpuCommandBuffer *cmd, LnvGpuComputePipeline pipeline);
/**
 * Dispatch `groups_x * groups_y * groups_z` workgroups inside an open compute pass (RFC-0022).
 * If any dimension is 0, the call validates bindings and records a no-op; exceeding
 * LnvGpuCaps::max_compute_workgroups[i] records LNV_ERR_LIMIT_EXCEEDED.
 * @return void (errors recorded on `cmd`).
 * @ownership Borrows `cmd`.
 * @thread owner thread
 * @stability stable
 */
LNV_API void lnv_gpu_cmd_dispatch(LnvGpuCommandBuffer *cmd, uint32_t groups_x, uint32_t groups_y, uint32_t groups_z);
/**
 * Indirect compute dispatch reading LnvGpuDispatchIndirectArgs from `buffer` (LNV_GPU_BUFFER_INDIRECT)
 * at `offset` (multiple of 4) inside an open compute pass (RFC-0022). Requires LNV_GPU_FEATURE_INDIRECT_DRAW.
 * @return void (errors recorded on `cmd`).
 * @ownership Borrows `cmd`.
 * @thread owner thread
 * @stability stable
 */
LNV_API void lnv_gpu_cmd_dispatch_indirect(LnvGpuCommandBuffer *cmd, LnvGpuBuffer buffer, uint64_t offset);

/** Outside any render or compute pass. Offsets and size are multiples of 4. @thread owner thread @ownership Borrows `cmd`. @return None (errors recorded on `cmd`). */
LNV_API void lnv_gpu_cmd_copy_buffer(LnvGpuCommandBuffer *cmd, LnvGpuBuffer src, uint64_t src_offset, LnvGpuBuffer dst,
                                     uint64_t dst_offset, uint64_t size);
/**
 * Outside a render pass: copy a texture region into a READBACK buffer, rows `row_pitch` bytes
 * apart (multiple of LNV_GPU_COPY_PITCH_ALIGNMENT), starting at `dst_offset` (multiple of
 * LNV_GPU_COPY_OFFSET_ALIGNMENT). Phase 1 uses texture-to-buffer copies only for readback
 * (D3D11 cannot copy a texture into a GPU buffer).
 * @thread owner thread
 * @ownership Borrows `cmd` and `region`.
 * @return None (errors recorded on `cmd`).
 */
LNV_API void lnv_gpu_cmd_copy_texture_to_buffer(LnvGpuCommandBuffer *cmd, LnvGpuTexture src,
                                                const LnvGpuTextureRegion *region, LnvGpuBuffer dst,
                                                uint64_t dst_offset, uint32_t row_pitch);
/**
 * Outside any render or compute pass: copy a rectangular region from `src` (COPY_SRC) to `dst`
 * (COPY_DST) (RFC-0022 OQ-4). Both regions must be non-NULL with equal positive width and height
 * within their mip dimensions; `src` and `dst` must have identical format and sample_count == 1.
 * Overlapping source and destination rectangles on the same (texture, mip, layer) subresource
 * record LNV_ERR_INVALID_ARGUMENT.
 * @return void (errors recorded on `cmd`).
 * @ownership Borrows `cmd`, `src_region` and `dst_region` for the call.
 * @thread owner thread
 * @stability stable
 */
LNV_API void lnv_gpu_cmd_copy_texture(LnvGpuCommandBuffer *cmd, LnvGpuTexture src,
                                      const LnvGpuTextureRegion *src_region, LnvGpuTexture dst,
                                      const LnvGpuTextureRegion *dst_region);

/* ==== GPU timing (RFC-0005) ==================================================================== */

#define LNV_GPU_MAX_TIMING_SCOPES 32u     /* per frame; more are dropped and counted */
#define LNV_GPU_TIMING_HISTORY 8u         /* completed frames whose results are kept */

/**
 * Turn GPU timing on or off. Takes effect at the next lnv_gpu_begin_frame; off by default.
 * @ownership Borrows `device`.
 * @return LNV_OK, LNV_ERR_UNSUPPORTED (without LNV_GPU_FEAT_FRAME_TIMING), LNV_ERR_WRONG_THREAD.
 * @thread owner thread
 */
LNV_API LnvResult lnv_gpu_set_timing(LnvGpuDevice *device, bool enabled);

/**
 * Time the commands recorded between begin and end. Outside a render pass (portable to Metal,
 * which samples counters at encoder boundaries). Scopes nest; begin and end must be in the same
 * command buffer. `label` is not copied: it must stay valid until the frame's results have been
 * read or have left the history (string literals). No-ops while timing is off.
 * Recording errors (lnv_gpu_cmd_error): end without begin, a scope still open at submit, either call
 * inside a render pass -> LNV_ERR_PRECONDITION.
 * @ownership Borrows `cmd` and `label` (must remain valid until results leave history).
 * @return None (errors recorded on `cmd`).
 * @thread owner thread
 */
LNV_API void lnv_gpu_cmd_begin_timing(LnvGpuCommandBuffer *cmd, const char *label);
/** End the innermost GPU timing scope on `cmd`. @thread owner thread @ownership Borrows `cmd`. @return None (errors recorded on `cmd`). */
LNV_API void lnv_gpu_cmd_end_timing(LnvGpuCommandBuffer *cmd);

typedef struct LnvGpuTimingScope {
    const char *label;
    uint32_t depth;               /* 0 = outermost */
    uint64_t begin_ns;            /* from the frame's first GPU timestamp */
    uint64_t end_ns;
} LnvGpuTimingScope;

typedef struct LnvGpuFrameTiming {
    uint64_t frame;
    uint64_t gpu_ns;              /* start of the frame's first command buffer to the end of its last */
    uint32_t scope_count;         /* scopes measured; may exceed the capacity passed in */
    uint32_t dropped_scopes;      /* beyond LNV_GPU_MAX_TIMING_SCOPES; or all, without LnvGpuCaps::timestamp_queries */
} LnvGpuFrameTiming;

/**
 * Results of a completed frame. Copies up to `scope_capacity` scopes (in begin order) to `scopes`
 * (may be NULL when the capacity is 0).
 * @ownership Borrows `device`; writes caller-owned `*out` and optional `scopes` (`label` pointers stay borrowed from caller).
 * @return LNV_OK;
 *         LNV_ERR_BUSY (the frame has not completed yet);
 *         LNV_ERR_NOT_FOUND (timing was off for that frame, it is older than LNV_GPU_TIMING_HISTORY
 *         completed frames, or the measurement is unusable: D3D11 reported a disjoint interval, or the
 *         device was lost before the results were read);
 *         LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD.
 * @thread owner thread
 */
LNV_API LnvResult lnv_gpu_frame_timing(LnvGpuDevice *device, uint64_t frame, LnvGpuFrameTiming *out,
                                       LnvGpuTimingScope *scopes, uint32_t scope_capacity);

LNV_EXTERN_C_END

#endif /* LUNIVECT_GPU_H */
