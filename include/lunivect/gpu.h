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
 */
#ifndef LUNIVECT_GPU_H
#define LUNIVECT_GPU_H

#include "lunivect/core/context.h"
#include "lunivect/core/native.h"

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

/* Handle type tags (the low 8 bits of a handle). The GPU module owns 0x20..0x2F. */
#define LNV_HANDLE_TAG_GPU_BUFFER 0x21u
#define LNV_HANDLE_TAG_GPU_TEXTURE 0x22u
#define LNV_HANDLE_TAG_GPU_SAMPLER 0x23u
#define LNV_HANDLE_TAG_GPU_SHADER 0x24u
#define LNV_HANDLE_TAG_GPU_PIPELINE 0x25u

/* Fixed limits (Phase 1). */
#define LNV_GPU_MAX_FRAMES_IN_FLIGHT 3u
#define LNV_GPU_MAX_COMMAND_BUFFERS 16u          /* acquired and not yet submitted, per device */
#define LNV_GPU_MAX_COLOR_TARGETS 4u
#define LNV_GPU_MAX_VERTEX_BUFFERS 4u
#define LNV_GPU_MAX_VERTEX_ATTRIBUTES 8u
#define LNV_GPU_MAX_VERTEX_STRIDE 2048u
#define LNV_GPU_MAX_BIND_GROUPS 4u
#define LNV_GPU_MAX_BINDINGS_PER_GROUP 16u
#define LNV_GPU_MAX_UNIFORM_SIZE 65536u          /* D3D11 constant buffer limit */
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
#define LNV_GPU_BACKEND_D3D12 4u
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
#define LNV_GPU_FORMAT_COUNT 16u

/* Format properties follow WebGPU's core feature set (R-22): 32-bit float formats are
 * renderable but neither blendable nor filterable. */
typedef struct LnvGpuFormatInfo {
    const char *name;           /* "RGBA8_UNORM" */
    uint32_t bytes_per_pixel;
    uint32_t channels;
    bool srgb;
    bool renderable;
    bool blendable;
    bool filterable;
} LnvGpuFormatInfo;

/** Properties of a format; NULL for UNDEFINED or unknown values. @thread any-thread */
LNV_API const LnvGpuFormatInfo *lnv_gpu_format_info(LnvGpuFormat format);
/** "d3d11", "vulkan", ...; "invalid" for unknown values. @thread any-thread */
LNV_API const char *lnv_gpu_backend_name(LnvGpuBackend backend);

typedef uint32_t LnvGpuShaderFormat;
#define LNV_GPU_SHADER_NONE 0u
#define LNV_GPU_SHADER_DXBC 1u      /* D3D11 (FXC) */
#define LNV_GPU_SHADER_SPIRV 2u     /* Vulkan */
#define LNV_GPU_SHADER_MSL 3u       /* Metal source */
#define LNV_GPU_SHADER_DXIL 4u      /* D3D12 */
#define LNV_GPU_SHADER_METALLIB 5u  /* Metal library */
#define LNV_GPU_SHADER_FORMAT_COUNT 6u

typedef uint32_t LnvGpuPresentMode;
#define LNV_GPU_PRESENT_FIFO 0u        /* vsync, never tears; always supported */
#define LNV_GPU_PRESENT_MAILBOX 1u     /* vsync, newest frame wins */
#define LNV_GPU_PRESENT_IMMEDIATE 2u   /* no vsync, may tear */
#define LNV_GPU_PRESENT_MODE_COUNT 3u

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
} LnvGpuDeviceDesc;

LNV_INLINE LnvGpuDeviceDesc lnv_gpu_device_desc_default(void)
{
    LnvGpuDeviceDesc d;
    d.size = (uint32_t)sizeof(LnvGpuDeviceDesc);
    d.backend = LNV_GPU_BACKEND_AUTO;
    d.flags = 0;
    d.frames_in_flight = 0;
    d.upload_ring_size = 0;
    return d;
}

typedef struct LnvGpuCaps {
    LnvGpuBackend backend;
    uint32_t vendor_id;
    uint32_t device_id;
    char device_name[128];
    char driver_version[64];
    LnvGpuShaderFormat shader_format;   /* bytecode format shaders must use on this device */
    uint32_t max_texture_2d;            /* already clamped to LNV_GPU_TEXTURE_SIZE_LIMIT */
    uint32_t max_texture_array_layers;
    uint32_t max_msaa_samples;
    uint32_t uniform_offset_alignment;  /* power of two, <= 256 */
    uint32_t present_modes;             /* bit (1u << LnvGpuPresentMode); FIFO always set */
    bool software;                      /* software rasterizer */
    bool compute;
    bool storage_textures;
    bool timestamp_queries;
    bool bc_compression;
    bool astc_compression;
    bool hdr_output;
    bool external_texture_nv12;
    bool tearing_supported;
    bool present_wait;
    uint64_t dedicated_video_memory;
    uint64_t shared_system_memory;
} LnvGpuCaps;

/**
 * Create a device with a backend compiled into this build.
 * @thread owner thread of `ctx`
 * @param desc NULL = defaults.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_OUT_OF_MEMORY, LNV_ERR_WRONG_THREAD,
 *         LNV_ERR_UNSUPPORTED (no usable adapter or backend for this platform),
 *         LNV_ERR_NOT_IMPLEMENTED (the backend is not written yet; see docs/status/feature-matrix.md).
 * @ownership Caller owns the device; destroy with lnv_gpu_device_destroy before the context.
 */
LNV_API LnvResult lnv_gpu_device_create(LnvContext *ctx, const LnvGpuDeviceDesc *desc, LnvGpuDevice **out_device);

/**
 * Wait for the GPU, release every resource still alive (reported as leaks, by debug name, through
 * the context log), then release the device. Accepts NULL.
 * @thread owner thread
 */
LNV_API void lnv_gpu_device_destroy(LnvGpuDevice *device);

LNV_API void lnv_gpu_device_caps(const LnvGpuDevice *device, LnvGpuCaps *out_caps);
LNV_API LnvGpuBackend lnv_gpu_device_backend(const LnvGpuDevice *device);
LNV_API LnvContext *lnv_gpu_device_context(const LnvGpuDevice *device);
/** True after the backend reported device loss; every later operation returns LNV_ERR_DEVICE_LOST. */
LNV_API bool lnv_gpu_device_is_lost(const LnvGpuDevice *device);

/*
 * Device loss and recovery (RFC-0001, RHI §7). After a recovery every handle and swapchain stays
 * valid and every object is recreated from its creation descriptor. Buffer and texture contents
 * are undefined afterwards: their owners re-upload when lnv_gpu_device_generation changes.
 * Imported textures belong to the old device and must be destroyed before recovering.
 */

/** Times the device was recovered; 0 for a device that never was. */
LNV_API uint64_t lnv_gpu_device_generation(const LnvGpuDevice *device);

/**
 * Put the device into the lost state on purpose, as a driver reset would, to test recovery code.
 * @return LNV_OK (also if it was lost already), LNV_ERR_PRECONDITION (a frame is open), LNV_ERR_WRONG_THREAD.
 * @thread owner thread
 */
LNV_API LnvResult lnv_gpu_device_simulate_loss(LnvGpuDevice *device);

/**
 * Recover a lost device that Lunivect created (lnv_gpu_device_create): release every native object,
 * create a new device with the original descriptor, then recreate every live object on it.
 * @return LNV_OK; LNV_ERR_PRECONDITION (the device is not lost, a frame is open, or imported textures
 *         are still alive); LNV_ERR_UNSUPPORTED (an imported device: use lnv_gpu_device_lost and the
 *         backend's restore function, e.g. lnv_gpu_device_restore_d3d11); LNV_ERR_NOT_IMPLEMENTED (this
 *         backend cannot recover yet; see docs/status/feature-matrix.md); otherwise the error of the new
 *         device (e.g. LNV_ERR_DEVICE_LOST or LNV_ERR_UNSUPPORTED while the driver is still resetting):
 *         the device stays lost, nothing leaks, and the call can be repeated later.
 * @thread owner thread
 */
LNV_API LnvResult lnv_gpu_device_recover(LnvGpuDevice *device);

/**
 * Embedded mode (05-context §4.2): the host reports that its device is lost. Lunivect releases every
 * native object and its references to the host device now, so the host can tear the old device
 * down; descriptors are kept for the backend's restore function.
 * @return LNV_OK (also if called again), LNV_ERR_PRECONDITION (a frame is open), LNV_ERR_WRONG_THREAD.
 * @thread owner thread
 */
LNV_API LnvResult lnv_gpu_device_lost(LnvGpuDevice *device);

/** Block until all submitted work has completed. @return LNV_OK or LNV_ERR_DEVICE_LOST. */
LNV_API LnvResult lnv_gpu_wait_idle(LnvGpuDevice *device);

/* ==== Frames ================================================================================== */

typedef struct LnvGpuFrameInfo {
    uint64_t frame;             /* number of the frame now being recorded; starts at 1 */
    uint64_t completed_frame;   /* every frame <= this has finished on the GPU */
} LnvGpuFrameInfo;

/**
 * Start a frame: waits until at most frames_in_flight - 1 earlier frames are still running,
 * releases resources whose last possible use has completed, and resets this frame's upload memory.
 * @return LNV_OK, LNV_ERR_PRECONDITION (a frame is already open), LNV_ERR_DEVICE_LOST, LNV_ERR_WRONG_THREAD,
 *         LNV_ERR_BUSY (host-reported completion only: the frame frames_in_flight back has not been
 *         reported complete with lnv_gpu_frame_completed yet; nothing changed, try again later).
 */
LNV_API LnvResult lnv_gpu_begin_frame(LnvGpuDevice *device, LnvGpuFrameInfo *out_info);

/**
 * Finish the frame: the backend makes its completion observable (fence). Every acquired
 * command buffer must have been submitted.
 * @return LNV_OK, LNV_ERR_PRECONDITION (no open frame, or unsubmitted command buffers, which
 *         are discarded), LNV_ERR_DEVICE_LOST.
 */
LNV_API LnvResult lnv_gpu_end_frame(LnvGpuDevice *device);

/**
 * Embedded mode with a host-owned queue (05-context-and-embedding.md §4.1): the host reports
 * that every frame <= `frame` has completed on the GPU. Values that go backwards or exceed the
 * last ended frame are ignored. @thread owner thread
 */
LNV_API void lnv_gpu_frame_completed(LnvGpuDevice *device, uint64_t frame);

/**
 * Number of the open frame (between lnv_gpu_begin_frame and lnv_gpu_end_frame), or 0 outside frames.
 * A module that reuses memory the GPU reads (an atlas, a ring) records this frame with each use and
 * reuses the memory once lnv_gpu_completed_frame has reached it (RFC-0009).
 * @return The frame number, or 0 outside frames, for NULL, or off the owner thread.
 * @thread owner thread
 * @stability experimental
 */
LNV_API uint64_t lnv_gpu_current_frame(const LnvGpuDevice *device);

/**
 * Highest frame known to have finished on the GPU: every frame <= it has completed. Polls the
 * backend (devices Lunivect created) or returns what the host reported with lnv_gpu_frame_completed
 * (imported devices); never waits. After a device loss, every ended frame counts as completed.
 * @return The frame number; 0 for NULL or off the owner thread (that is, "nothing known complete").
 * @thread owner thread
 * @stability experimental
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
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION (no open frame),
 *         LNV_ERR_OUT_OF_MEMORY, LNV_ERR_LIMIT_EXCEEDED (size > 256 MiB), LNV_ERR_DEVICE_LOST.
 */
LNV_API LnvResult lnv_gpu_frame_alloc(LnvGpuDevice *device, uint64_t size, uint32_t align, LnvGpuTransient *out);

/* ==== Buffers ================================================================================= */

/* UNIFORM cannot be combined with VERTEX or INDEX (D3D11 binds constant buffers separately). */
typedef uint32_t LnvGpuBufferUsage;
#define LNV_GPU_BUFFER_VERTEX 0x01u
#define LNV_GPU_BUFFER_INDEX 0x02u
#define LNV_GPU_BUFFER_UNIFORM 0x04u
#define LNV_GPU_BUFFER_COPY_SRC 0x08u
#define LNV_GPU_BUFFER_COPY_DST 0x10u
#define LNV_GPU_BUFFER_STORAGE 0x20u    /* Phase 6: LNV_ERR_NOT_IMPLEMENTED */
#define LNV_GPU_BUFFER_INDIRECT 0x40u   /* Phase 6: LNV_ERR_NOT_IMPLEMENTED */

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

/**
 * @param initial_data NULL or `byte_size` bytes (GPU memory only).
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT (with a message naming the rule), LNV_ERR_NOT_IMPLEMENTED,
 *         LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_OUT_OF_MEMORY, LNV_ERR_DEVICE_LOST, LNV_ERR_WRONG_THREAD.
 * @ownership Destroy with lnv_gpu_buffer_destroy.
 */
LNV_API LnvResult lnv_gpu_buffer_create(LnvGpuDevice *device, const LnvGpuBufferDesc *desc, const void *initial_data,
                                        LnvGpuBuffer *out_buffer);
/** Invalidate the handle now; the GPU object is released after its last possible use. Accepts stale/null handles. */
LNV_API void lnv_gpu_buffer_destroy(LnvGpuDevice *device, LnvGpuBuffer buffer);

/**
 * Write `size` bytes at `offset` (both multiples of 4). Needs COPY_DST usage and an open frame.
 * The data is copied now; the GPU write happens at the start of the next lnv_gpu_submit, before
 * that command buffer's commands.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, LNV_ERR_PRECONDITION, LNV_ERR_OUT_OF_MEMORY,
 *         LNV_ERR_DEVICE_LOST.
 */
LNV_API LnvResult lnv_gpu_buffer_update(LnvGpuDevice *device, LnvGpuBuffer buffer, uint64_t offset, const void *data,
                                        uint64_t size);

/**
 * Read from a READBACK buffer. The frame that last wrote it must have completed.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, LNV_ERR_BUSY (the GPU write has not
 *         completed yet: try after a later begin_frame or lnv_gpu_wait_idle), LNV_ERR_DEVICE_LOST.
 */
LNV_API LnvResult lnv_gpu_buffer_read(LnvGpuDevice *device, LnvGpuBuffer buffer, uint64_t offset, void *dst,
                                      uint64_t size);

/** Copy of the creation descriptor (debug_name points to the stored copy). */
LNV_API LnvResult lnv_gpu_buffer_desc(const LnvGpuDevice *device, LnvGpuBuffer buffer, LnvGpuBufferDesc *out_desc);

/* ==== Textures ================================================================================ */

typedef uint32_t LnvGpuTextureUsage;
#define LNV_GPU_TEXTURE_SAMPLED 0x01u
#define LNV_GPU_TEXTURE_RENDER_TARGET 0x02u
#define LNV_GPU_TEXTURE_COPY_SRC 0x04u
#define LNV_GPU_TEXTURE_COPY_DST 0x08u
#define LNV_GPU_TEXTURE_STORAGE 0x10u        /* Phase 6: LNV_ERR_NOT_IMPLEMENTED */
#define LNV_GPU_TEXTURE_DEPTH_STENCIL 0x20u  /* Phase 6: LNV_ERR_NOT_IMPLEMENTED */

typedef uint32_t LnvGpuTextureDimension;
#define LNV_GPU_TEXTURE_DIMENSION_2D 0u
#define LNV_GPU_TEXTURE_DIMENSION_2D_ARRAY 1u

typedef struct LnvGpuTextureDesc {
    uint32_t size;                /* = sizeof(LnvGpuTextureDesc) */
    LnvGpuFormat format;
    uint32_t width;
    uint32_t height;
    uint32_t mip_levels;          /* 0 = 1 */
    uint32_t sample_count;        /* 0 = 1; MSAA is Phase 2 */
    LnvGpuTextureUsage usage;
    const char *debug_name;       /* optional, copied */
    /* RFC-0005 (read only when `size` covers them) */
    LnvGpuTextureDimension dimension;   /* 0 = 2D */
    uint32_t array_layers;        /* 2D_ARRAY: 1..LnvGpuCaps::max_texture_array_layers (0 = 1); 2D: 0 or 1 */
} LnvGpuTextureDesc;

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

/** @return like lnv_gpu_buffer_create. @ownership Destroy with lnv_gpu_texture_destroy. */
LNV_API LnvResult lnv_gpu_texture_create(LnvGpuDevice *device, const LnvGpuTextureDesc *desc,
                                         const LnvGpuTextureData *initial, LnvGpuTexture *out_texture);
LNV_API void lnv_gpu_texture_destroy(LnvGpuDevice *device, LnvGpuTexture texture);

/**
 * Write a region (needs COPY_DST usage and an open frame). Rows of the source are `row_pitch`
 * bytes apart. Applied at the start of the next lnv_gpu_submit, like lnv_gpu_buffer_update.
 */
LNV_API LnvResult lnv_gpu_texture_update(LnvGpuDevice *device, LnvGpuTexture texture, const LnvGpuTextureRegion *region,
                                         const void *data, uint32_t row_pitch);
LNV_API LnvResult lnv_gpu_texture_desc(const LnvGpuDevice *device, LnvGpuTexture texture, LnvGpuTextureDesc *out_desc);

/* ==== YUV video frames (RFC-0019) ============================================================= */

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
#define LNV_COLOR_MATRIX_UNKNOWN    0u /* inferred: >= 720p (w>=1280 || h>=720) -> BT709, else BT601 */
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
#define LNV_COLOR_TRANSFER_PQ       2u /* SMPTE ST 2084 (HDR10; metadata preserved, tonemap Phase 6+) */
#define LNV_COLOR_TRANSFER_HLG      3u /* ARIB STD-B67 (metadata preserved, Phase 6+) */

typedef struct LnvYuvColorSpace {
    LnvColorMatrix   matrix;
    LnvColorRange    range;
    LnvColorTransfer transfer;
    bool             matrix_inferred; /* true when stream lacked VUI/colr metadata (03-media.md §6) */
    bool             range_inferred;
} LnvYuvColorSpace;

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
} LnvGpuYuvFrame;

/* ==== Samplers ================================================================================ */

typedef uint32_t LnvGpuFilter;
#define LNV_GPU_FILTER_NEAREST 0u
#define LNV_GPU_FILTER_LINEAR 1u

typedef uint32_t LnvGpuAddressMode;
#define LNV_GPU_ADDRESS_CLAMP_TO_EDGE 0u
#define LNV_GPU_ADDRESS_REPEAT 1u
#define LNV_GPU_ADDRESS_MIRROR_REPEAT 2u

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
    uint32_t max_anisotropy;       /* 0 or 1 = off; up to 16, needs all filters LINEAR */
    const char *debug_name;
} LnvGpuSamplerDesc;

LNV_API LnvResult lnv_gpu_sampler_create(LnvGpuDevice *device, const LnvGpuSamplerDesc *desc, LnvGpuSampler *out_sampler);
LNV_API void lnv_gpu_sampler_destroy(LnvGpuDevice *device, LnvGpuSampler sampler);

/* ==== Shaders ================================================================================= */

typedef uint32_t LnvGpuShaderStage;
#define LNV_GPU_STAGE_VERTEX 0x1u
#define LNV_GPU_STAGE_FRAGMENT 0x2u

typedef uint32_t LnvGpuBindingKind;
#define LNV_GPU_BINDING_UNIFORM_BUFFER 1u
#define LNV_GPU_BINDING_TEXTURE 2u
#define LNV_GPU_BINDING_SAMPLER 3u
#define LNV_GPU_BINDING_TEXTURE_ARRAY 4u   /* RFC-0005: HLSL Texture2DArray (shares LNV_GPU_MAX_TEXTURE_SLOTS) */

/* Flat per-kind slot limits (see LnvGpuBindingDecl::slot). */
#define LNV_GPU_MAX_UNIFORM_SLOTS 14u    /* D3D11 constant buffer registers b0..b13 */
#define LNV_GPU_MAX_TEXTURE_SLOTS 64u
#define LNV_GPU_MAX_SAMPLER_SLOTS 16u    /* D3D11 sampler registers s0..s15 */

/**
 * One resource a shader uses, from shader reflection (generated by shaderc).
 * `group`/`binding` address it in bind groups (Vulkan descriptor set/binding). `slot` is the
 * flat per-kind index the compiled shader uses on backends without binding groups: the D3D11
 * register (b# uniform buffers, t# textures, s# samplers) or the Metal argument index. Slots of
 * the same kind must be unique within a shader; the vertex and fragment stages have separate slots.
 */
typedef struct LnvGpuBindingDecl {
    uint32_t group;               /* < LNV_GPU_MAX_BIND_GROUPS; 0 = per frame, 1 = per batch, 2 = per object */
    uint32_t binding;             /* < LNV_GPU_MAX_BINDINGS_PER_GROUP */
    LnvGpuBindingKind kind;
    uint32_t min_size;            /* uniform buffers: bytes the shader reads; 0 = unchecked */
    uint32_t slot;                /* < LNV_GPU_MAX_{UNIFORM,TEXTURE,SAMPLER}_SLOTS for its kind */
} LnvGpuBindingDecl;

typedef struct LnvGpuShaderDesc {
    uint32_t size;                /* = sizeof(LnvGpuShaderDesc) */
    LnvGpuShaderStage stage;      /* exactly one stage */
    LnvGpuShaderFormat format;    /* must equal LnvGpuCaps::shader_format */
    const void *code;
    size_t code_size;
    const char *entry_point;      /* NULL = "main" */
    const LnvGpuBindingDecl *bindings;
    uint32_t binding_count;
    const char *debug_name;
} LnvGpuShaderDesc;

LNV_API LnvResult lnv_gpu_shader_create(LnvGpuDevice *device, const LnvGpuShaderDesc *desc, LnvGpuShader *out_shader);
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
#define LNV_GPU_VERTEX_FORMAT_COUNT 9u

/** Size in bytes of a vertex format; 0 if unknown. @thread any-thread */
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
#define LNV_GPU_BLEND_FACTOR_COUNT 10u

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

typedef struct LnvGpuPipelineDesc {
    uint32_t size;                /* = sizeof(LnvGpuPipelineDesc) */
    LnvGpuShader vertex_shader;
    LnvGpuShader fragment_shader;
    const LnvGpuVertexBufferLayout *vertex_buffers;
    uint32_t vertex_buffer_count;
    const LnvGpuVertexAttribute *attributes;
    uint32_t attribute_count;
    LnvGpuTopology topology;
    LnvGpuCullMode cull_mode;
    LnvGpuFrontFace front_face;
    const LnvGpuColorTarget *color_targets;
    uint32_t color_target_count;  /* 1..LNV_GPU_MAX_COLOR_TARGETS */
    uint32_t sample_count;        /* 0 = 1 */
    const char *debug_name;
} LnvGpuPipelineDesc;

/**
 * Create a graphics pipeline. The bindings of both shaders are merged into the pipeline layout;
 * the same (group, binding) declared with different kinds is an error. The shaders may be
 * destroyed afterwards.
 */
LNV_API LnvResult lnv_gpu_pipeline_create(LnvGpuDevice *device, const LnvGpuPipelineDesc *desc,
                                          LnvGpuPipeline *out_pipeline);
LNV_API void lnv_gpu_pipeline_destroy(LnvGpuDevice *device, LnvGpuPipeline pipeline);

/* ==== Swapchains ============================================================================== */

typedef struct LnvGpuSwapchainDesc {
    uint32_t size;                /* = sizeof(LnvGpuSwapchainDesc) */
    LnvNativeSurface surface;     /* borrowed: must stay valid until the swapchain is destroyed */
    uint32_t width, height;       /* pixels */
    LnvGpuFormat format;          /* 0 = BGRA8_UNORM; BGRA8/RGBA8 (+_SRGB) or RGBA16_FLOAT */
    LnvGpuPresentMode present_mode;
    const char *debug_name;
} LnvGpuSwapchainDesc;

LNV_API LnvResult lnv_gpu_swapchain_create(LnvGpuDevice *device, const LnvGpuSwapchainDesc *desc,
                                           LnvGpuSwapchain **out_swapchain);
/** Accepts NULL. Must not be called between acquire and present in the same frame. */
LNV_API void lnv_gpu_swapchain_destroy(LnvGpuSwapchain *swapchain);
/** Resize outside a frame (e.g. after a window resize). 0 x 0 marks the surface as not presentable. */
LNV_API LnvResult lnv_gpu_swapchain_resize(LnvGpuSwapchain *swapchain, uint32_t width, uint32_t height);
/**
 * Frame pacing (09-frame-scheduling §2, RFC-0003): wait until the swapchain can take another frame,
 * so that input can be sampled after the wait instead of before it. Uses the DXGI frame-latency
 * waitable object (D3D11) or VK_KHR_present_wait (Vulkan, where the device has it); the next
 * lnv_gpu_swapchain_acquire then does not wait again. Without such a signal, or for a 0 x 0
 * swapchain, it returns LNV_OK at once (acquire and present still block as the driver requires).
 * @param timeout_ns < 0 = no limit.
 * @return LNV_OK, LNV_ERR_TIMEOUT, LNV_ERR_PRECONDITION (inside a frame), LNV_ERR_DEVICE_LOST, LNV_ERR_WRONG_THREAD.
 * @thread owner thread
 */
LNV_API LnvResult lnv_gpu_swapchain_wait(LnvGpuSwapchain *swapchain, int64_t timeout_ns);
/**
 * Get this frame's back buffer as a render-target texture. The handle stays valid until present.
 * @return LNV_OK, LNV_ERR_BUSY (surface not presentable now, e.g. minimized: skip rendering),
 *         LNV_ERR_PRECONDITION (no open frame, or already acquired), LNV_ERR_DEVICE_LOST.
 */
LNV_API LnvResult lnv_gpu_swapchain_acquire(LnvGpuSwapchain *swapchain, LnvGpuTexture *out_texture);
/** Present the acquired image after the commands rendering to it were submitted. */
LNV_API LnvResult lnv_gpu_swapchain_present(LnvGpuSwapchain *swapchain);

/* ==== Command recording ======================================================================= */

typedef uint32_t LnvGpuLoadOp;
#define LNV_GPU_LOAD_CLEAR 0u
#define LNV_GPU_LOAD_LOAD 1u
#define LNV_GPU_LOAD_DONT_CARE 2u

typedef uint32_t LnvGpuStoreOp;
#define LNV_GPU_STORE_STORE 0u
#define LNV_GPU_STORE_DONT_CARE 1u

typedef struct LnvGpuColorAttachment {
    LnvGpuTexture texture;        /* RENDER_TARGET usage, mip 0 */
    LnvGpuLoadOp load;
    LnvGpuStoreOp store;
    float clear[4];               /* used with LNV_GPU_LOAD_CLEAR; in the attachment's color space */
} LnvGpuColorAttachment;

typedef struct LnvGpuRenderPassDesc {
    const LnvGpuColorAttachment *color;
    uint32_t color_count;         /* 1..LNV_GPU_MAX_COLOR_TARGETS; all attachments the same size */
} LnvGpuRenderPassDesc;

typedef uint32_t LnvGpuIndexFormat;
#define LNV_GPU_INDEX_U16 0u
#define LNV_GPU_INDEX_U32 1u

/** One binding of a bind group: set exactly one of buffer, texture, sampler. */
typedef struct LnvGpuBindGroupEntry {
    uint32_t binding;
    LnvGpuBuffer buffer;          /* UNIFORM usage */
    uint64_t offset;              /* multiple of LnvGpuCaps::uniform_offset_alignment */
    uint64_t range;               /* 0 = to the end of the buffer (at most LNV_GPU_MAX_UNIFORM_SIZE) */
    LnvGpuTexture texture;        /* SAMPLED usage */
    LnvGpuSampler sampler;
} LnvGpuBindGroupEntry;

typedef struct LnvGpuBindGroupDesc {
    const LnvGpuBindGroupEntry *entries;
    uint32_t entry_count;         /* <= LNV_GPU_MAX_BINDINGS_PER_GROUP */
} LnvGpuBindGroupDesc;

/**
 * Get a command buffer for the open frame. It must be submitted with lnv_gpu_submit in the same frame.
 * @return LNV_OK, LNV_ERR_PRECONDITION (no open frame), LNV_ERR_LIMIT_EXCEEDED (LNV_GPU_MAX_COMMAND_BUFFERS unsubmitted),
 *         LNV_ERR_DEVICE_LOST.
 */
LNV_API LnvResult lnv_gpu_acquire_command_buffer(LnvGpuDevice *device, LnvGpuCommandBuffer **out_cmd);

/**
 * Submit and release the command buffer. Pending buffer/texture updates are applied first.
 * @return LNV_OK; the first recording error of `cmd` (nothing of it executes; see lnv_context_last_error);
 *         LNV_ERR_PRECONDITION (render pass still open); LNV_ERR_DEVICE_LOST.
 */
LNV_API LnvResult lnv_gpu_submit(LnvGpuDevice *device, LnvGpuCommandBuffer *cmd);

/** First recording error so far (LNV_OK if none). */
LNV_API LnvResult lnv_gpu_cmd_error(const LnvGpuCommandBuffer *cmd);

LNV_API void lnv_gpu_cmd_begin_render_pass(LnvGpuCommandBuffer *cmd, const LnvGpuRenderPassDesc *desc);
LNV_API void lnv_gpu_cmd_end_render_pass(LnvGpuCommandBuffer *cmd);
/** The pipeline's color targets must match the pass attachments in count and format. */
LNV_API void lnv_gpu_cmd_set_pipeline(LnvGpuCommandBuffer *cmd, LnvGpuPipeline pipeline);
/** Defaults to the whole attachment at the start of a pass. */
LNV_API void lnv_gpu_cmd_set_viewport(LnvGpuCommandBuffer *cmd, float x, float y, float width, float height,
                                      float min_depth, float max_depth);
LNV_API void lnv_gpu_cmd_set_scissor(LnvGpuCommandBuffer *cmd, uint32_t x, uint32_t y, uint32_t width, uint32_t height);
LNV_API void lnv_gpu_cmd_set_vertex_buffer(LnvGpuCommandBuffer *cmd, uint32_t slot, LnvGpuBuffer buffer, uint64_t offset);
LNV_API void lnv_gpu_cmd_set_index_buffer(LnvGpuCommandBuffer *cmd, LnvGpuBuffer buffer, uint64_t offset,
                                          LnvGpuIndexFormat format);
LNV_API void lnv_gpu_cmd_set_bind_group(LnvGpuCommandBuffer *cmd, uint32_t group, const LnvGpuBindGroupDesc *desc);
/** Copy `size` bytes into per-frame memory and bind them as uniform buffer (group, binding). */
LNV_API void lnv_gpu_cmd_push_uniforms(LnvGpuCommandBuffer *cmd, uint32_t group, uint32_t binding, const void *data,
                                       uint32_t size);
LNV_API void lnv_gpu_cmd_draw(LnvGpuCommandBuffer *cmd, uint32_t vertex_count, uint32_t instance_count,
                              uint32_t first_vertex, uint32_t first_instance);
LNV_API void lnv_gpu_cmd_draw_indexed(LnvGpuCommandBuffer *cmd, uint32_t index_count, uint32_t instance_count,
                                      uint32_t first_index, int32_t base_vertex, uint32_t first_instance);
/** Outside a render pass. Offsets and size are multiples of 4. */
LNV_API void lnv_gpu_cmd_copy_buffer(LnvGpuCommandBuffer *cmd, LnvGpuBuffer src, uint64_t src_offset, LnvGpuBuffer dst,
                                     uint64_t dst_offset, uint64_t size);
/**
 * Outside a render pass: copy a texture region into a READBACK buffer, rows `row_pitch` bytes
 * apart (multiple of LNV_GPU_COPY_PITCH_ALIGNMENT), starting at `dst_offset` (multiple of
 * LNV_GPU_COPY_OFFSET_ALIGNMENT). Phase 1 uses texture-to-buffer copies only for readback
 * (D3D11 cannot copy a texture into a GPU buffer).
 */
LNV_API void lnv_gpu_cmd_copy_texture_to_buffer(LnvGpuCommandBuffer *cmd, LnvGpuTexture src,
                                                const LnvGpuTextureRegion *region, LnvGpuBuffer dst,
                                                uint64_t dst_offset, uint32_t row_pitch);

/* ==== GPU timing (RFC-0005) ==================================================================== */

#define LNV_GPU_MAX_TIMING_SCOPES 32u     /* per frame; more are dropped and counted */
#define LNV_GPU_TIMING_HISTORY 8u         /* completed frames whose results are kept */

/**
 * Turn GPU timing on or off. Takes effect at the next lnv_gpu_begin_frame; off by default.
 * @return LNV_OK, LNV_ERR_UNSUPPORTED (LnvGpuCaps::timestamp_queries is false), LNV_ERR_WRONG_THREAD.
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
 * @thread owner thread
 */
LNV_API void lnv_gpu_cmd_begin_timing(LnvGpuCommandBuffer *cmd, const char *label);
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
    uint32_t dropped_scopes;      /* beyond LNV_GPU_MAX_TIMING_SCOPES */
} LnvGpuFrameTiming;

/**
 * Results of a completed frame. Copies up to `scope_capacity` scopes (in begin order) to `scopes`
 * (may be NULL when the capacity is 0).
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
