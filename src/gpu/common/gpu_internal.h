/*
 * Lunivect GPU - internal state of the common layer.
 * SPDX-License-Identifier: MIT
 * Not installed. Only src/gpu may include this file.
 */
#ifndef LUNIVECT_SRC_GPU_INTERNAL_H
#define LUNIVECT_SRC_GPU_INTERNAL_H

#include "lunivect/backend/gpu.h"
#include "lunivect/core.h"

#include <stdarg.h>

#define LNV_GPU_UPLOAD_MAX_ALLOC ((uint64_t)256u << 20)
#define LNV_GPU_UPLOAD_DEFAULT_RING ((uint64_t)1u << 20)
#define LNV_GPU_UPLOAD_QUIET_FRAMES 30u   /* of one slot: then a large chunk is given back; a film of 24 pictures a second keeps it */
#define LNV_GPU_MAX_SHADER_BINDINGS (LNV_GPU_MAX_BIND_GROUPS * LNV_GPU_MAX_BINDINGS_PER_GROUP)
#define LNV_GPU_MAX_TIMESTAMPS (2u + 2u * LNV_GPU_MAX_TIMING_SCOPES)

/* Internal enum sentinel counts (removed from public gpu.h in RFC-0022 B-03). */
#define LNV_GPU_FORMAT_COUNT_ 20u
#define LNV_GPU_SHADER_FORMAT_COUNT_ 8u
#define LNV_GPU_PRESENT_MODE_COUNT_ 3u
#define LNV_GPU_VERTEX_FORMAT_COUNT_ 9u
#define LNV_GPU_BLEND_FACTOR_COUNT_ 10u

/* Record flags */
#define LNV_GPU_REC_INTERNAL 0x1u          /* owned by the common layer (upload chunk, swapchain image) */
#define LNV_GPU_REC_SWAPCHAIN_IMAGE 0x2u
#define LNV_GPU_REC_IMPORTED 0x4u          /* wraps a host object: cannot be recreated after device loss */

/* How the device came to be: decides how it recovers from loss (RFC-0001). */
#define LNV_GPU_ORIGIN_CUSTOM 0u           /* lnv_gpu_device_create_custom */
#define LNV_GPU_ORIGIN_CREATED 1u          /* lnv_gpu_device_create: lnv_gpu_device_recover */
#define LNV_GPU_ORIGIN_IMPORTED 2u         /* a backend's import function: lnv_gpu_device_lost + restore */

/* What recreating a shader needs after device loss. Shared, counted, by the shader and every
 * pipeline made from it, since a shader may be destroyed once its pipelines exist. */
typedef struct LnvGpuShaderCode_ {
    uint32_t refs;
    LnvGpuShaderStage stage;
    LnvGpuShaderFormat format;
    unsigned char *code;
    size_t code_size;
    char entry[256];
    uint32_t binding_count;
    LnvGpuBindingDecl bindings[LNV_GPU_MAX_BIND_GROUPS * LNV_GPU_MAX_BINDINGS_PER_GROUP];
    uint32_t workgroup_size[3];
    LnvGpuShaderFlags flags;
} LnvGpuShaderCode_;

typedef struct LnvGpuBufferRec_ {
    LnvGpuNative native;
    LnvGpuBufferDesc desc;
    uint64_t last_write_frame;    /* frame of the last GPU copy into it (readback) */
    uint32_t flags;
    char name[LNV_GPU_DEBUG_NAME_MAX];
} LnvGpuBufferRec_;

typedef struct LnvGpuTextureRec_ {
    LnvGpuNative native;          /* 0 for a swapchain image that is not acquired */
    LnvGpuTextureDesc desc;
    uint32_t flags;
    char name[LNV_GPU_DEBUG_NAME_MAX];
} LnvGpuTextureRec_;

typedef struct LnvGpuSamplerRec_ {
    LnvGpuNative native;
    LnvGpuSamplerDesc desc;       /* normalized; debug_name is NULL (the name is in `name`) */
    char name[LNV_GPU_DEBUG_NAME_MAX];
} LnvGpuSamplerRec_;

typedef struct LnvGpuShaderRec_ {
    LnvGpuNative native;
    LnvGpuShaderStage stage;
    uint32_t binding_count;
    LnvGpuBindingDecl bindings[LNV_GPU_MAX_SHADER_BINDINGS];
    uint32_t workgroup_size[3];
    LnvGpuShaderFlags flags;
    LnvGpuShaderCode_ *code;      /* one reference */
    char name[LNV_GPU_DEBUG_NAME_MAX];
} LnvGpuShaderRec_;

/* Pipeline layout: for each (group, binding) the kind (0 = unused) and minimum uniform size. */
typedef struct LnvGpuLayout_ {
    uint8_t kind[LNV_GPU_MAX_BIND_GROUPS][LNV_GPU_MAX_BINDINGS_PER_GROUP];
    uint32_t min_size[LNV_GPU_MAX_BIND_GROUPS][LNV_GPU_MAX_BINDINGS_PER_GROUP];
} LnvGpuLayout_;

typedef struct LnvGpuPipelineRec_ {
    LnvGpuNative native;
    uint32_t color_count;
    LnvGpuFormat color_formats[LNV_GPU_MAX_COLOR_TARGETS];
    uint32_t vertex_buffer_count;
    LnvGpuVertexBufferLayout vertex_buffers[LNV_GPU_MAX_VERTEX_BUFFERS];
    LnvGpuLayout_ layout;
    /* The rest of the descriptor, to recreate the pipeline after device loss (RFC-0001). */
    LnvGpuShaderCode_ *vs_code, *fs_code;   /* one reference each */
    uint32_t attribute_count;
    LnvGpuVertexAttribute attributes[LNV_GPU_MAX_VERTEX_ATTRIBUTES];
    LnvGpuColorTarget color_targets[LNV_GPU_MAX_COLOR_TARGETS];
    LnvGpuTopology topology;
    LnvGpuCullMode cull_mode;
    LnvGpuFrontFace front_face;
    uint32_t sample_count;
    bool has_depth;
    LnvGpuDepthStencilState depth_stencil;
    char name[LNV_GPU_DEBUG_NAME_MAX];
} LnvGpuPipelineRec_;

typedef struct LnvGpuComputePipelineRec_ {
    LnvGpuNative native;
    LnvGpuLayout_ layout;
    LnvGpuShaderCode_ *cs_code;   /* one reference */
    uint32_t workgroup_size[3];
    char name[LNV_GPU_DEBUG_NAME_MAX];
} LnvGpuComputePipelineRec_;

/* ---- Per-frame upload memory ----------------------------------------------------------- */
typedef struct LnvGpuUploadChunk_ {
    LnvGpuBuffer handle;          /* internal buffer handle, bindable like any buffer */
    LnvGpuNative native;
    unsigned char *cpu;
    uint64_t capacity;
    uint64_t used;
    uint64_t flushed;             /* bytes already passed to upload_flush */
} LnvGpuUploadChunk_;

typedef struct LnvGpuUploadSlot_ {
    LnvVec chunks;                /* LnvGpuUploadChunk_ */
    uint64_t next_capacity;       /* size of the next chunk; grows when a frame needed more */
    uint64_t quiet_most;          /* the most that one of the last `quiet` frames needed */
    uint32_t quiet;               /* frames in a row that needed a quarter of the chunk or less */
} LnvGpuUploadSlot_;

typedef struct LnvGpuRetired_ {
    uint64_t frame;               /* release once completed_frame >= frame */
    LnvGpuObjectType type;
    LnvGpuNative native;
} LnvGpuRetired_;

/* ---- GPU timing (RFC-0005) --------------------------------------------------------------- */
typedef struct LnvGpuTimingScopeMeta_ {
    const char *label;
    uint32_t depth;
} LnvGpuTimingScopeMeta_;

typedef struct LnvGpuTimingSlot_ {
    uint64_t frame;               /* 0 = empty / already harvested */
    bool active;                  /* timing was on for `frame` */
    bool executed;                /* at least one execute ran for `frame` */
    uint32_t scope_count;
    uint32_t dropped_scopes;
    LnvGpuTimingScopeMeta_ scopes[LNV_GPU_MAX_TIMING_SCOPES];
} LnvGpuTimingSlot_;

typedef struct LnvGpuTimingHistory_ {
    uint64_t frame;               /* 0 = empty */
    bool valid;
    LnvGpuFrameTiming result;
    LnvGpuTimingScope scopes[LNV_GPU_MAX_TIMING_SCOPES];
} LnvGpuTimingHistory_;

/* ---- Command buffers ---------------------------------------------------------------------- */
typedef struct LnvGpuBindState_ {
    uint32_t set_mask;            /* bit b = binding b is set */
    uint8_t entry_type[LNV_GPU_MAX_BINDINGS_PER_GROUP]; /* 1 = buffer, 2 = texture, 3 = sampler */
    uint32_t usage[LNV_GPU_MAX_BINDINGS_PER_GROUP];     /* buffer or texture usage bits */
    LnvGpuTextureDimension dim[LNV_GPU_MAX_BINDINGS_PER_GROUP];
    LnvGpuBindingKind kind[LNV_GPU_MAX_BINDINGS_PER_GROUP];
    LnvGpuBindingKind emitted_kind[LNV_GPU_MAX_BINDINGS_PER_GROUP];
    uint64_t id[LNV_GPU_MAX_BINDINGS_PER_GROUP];       /* handle id (buffer, texture or sampler) */
    LnvGpuNative native[LNV_GPU_MAX_BINDINGS_PER_GROUP];
    uint64_t offset[LNV_GPU_MAX_BINDINGS_PER_GROUP];
    uint64_t range[LNV_GPU_MAX_BINDINGS_PER_GROUP];
    uint32_t mip_level[LNV_GPU_MAX_BINDINGS_PER_GROUP];
    uint32_t array_layer[LNV_GPU_MAX_BINDINGS_PER_GROUP];
} LnvGpuBindState_;

struct LnvGpuCommandBuffer {
    LnvGpuDevice *device;
    bool in_use;
    LnvResult error;
    LnvVec cmds;                  /* LnvGpuCmd; capacity kept between frames */
    LnvVec readback_writes;       /* LnvGpuBuffer handles written by COPY_* to READBACK (stamped on submit) */
    uint64_t draws;
    /* render pass state */
    bool in_pass;
    /* compute pass state (RFC-0022) */
    bool in_compute;
    uint64_t compute_pipeline;    /* handle id, 0 = none */
    uint32_t pass_count;
    uint32_t pass_width, pass_height;
    uint32_t pass_sample_count;
    LnvGpuFormat pass_formats[LNV_GPU_MAX_COLOR_TARGETS];
    uint64_t pass_textures[LNV_GPU_MAX_COLOR_TARGETS];
    uint64_t pass_resolve_textures[LNV_GPU_MAX_COLOR_TARGETS];
    bool pass_has_depth;
    bool pass_depth_read_only;
    LnvGpuFormat pass_depth_format;
    uint64_t pass_depth_texture;
    uint64_t pipeline;            /* handle id, 0 = none */
    uint64_t vb_id[LNV_GPU_MAX_VERTEX_BUFFERS];
    uint64_t vb_offset[LNV_GPU_MAX_VERTEX_BUFFERS];
    uint64_t ib_id;
    uint64_t ib_offset;
    LnvGpuIndexFormat ib_format;
    LnvGpuBindState_ groups[LNV_GPU_MAX_BIND_GROUPS];
    /* timing scope recording state (RFC-0005) */
    uint32_t timing_depth;
    uint32_t timing_scope_count;
    uint32_t timing_dropped;
    uint32_t timing_stack[LNV_GPU_MAX_TIMING_SCOPES];
    LnvGpuTimingScopeMeta_ timing_scopes[LNV_GPU_MAX_TIMING_SCOPES];
};

/* ---- Swapchain ---------------------------------------------------------------------------- */
struct LnvGpuSwapchain {
    LnvGpuDevice *device;
    LnvGpuSwapchain *next;        /* device's list */
    LnvGpuNative native;
    LnvGpuTexture image;          /* internal texture handle; native set while acquired */
    LnvGpuSwapchainDesc desc;     /* normalized; width/height = last non-zero size; debug_name -> name */
    uint32_t width, height;
    LnvAtomicU32 format;
    bool acquired;
    bool needs_resize;            /* true after backend swapchain_resize failure until a resize succeeds */
    bool feedback_enabled;        /* RFC-0033 §2.3 presentation feedback collection enabled */
    uint64_t acquired_frame;
    uint64_t present_count;       /* monotonic successful presents since creation (never reset on resize) */
    char name[LNV_GPU_DEBUG_NAME_MAX];
};

/* ---- Device ------------------------------------------------------------------------------- */
/* Immutable per-generation capabilities snapshot published atomically for @thread any-thread readers.
 * Previous generations stay alive on the `prev` list until lnv_gpu_device_destroy so concurrent
 * readers never observe torn state or freed memory during device recovery. */
typedef struct LnvGpuCapsSnapshot_ {
    LnvGpuCaps caps;
    LnvGpuFormatFeatures format_features[LNV_GPU_FORMAT_COUNT_];
    struct LnvGpuCapsSnapshot_ *prev;       /* in LnvGpuDevice::caps_snapshots */
} LnvGpuCapsSnapshot_;

struct LnvGpuDevice {
    LnvContext *ctx;
    const LnvAllocator *allocator;
    const LnvGpuBackendInterface *be;
    void *be_self;
    LnvGpuCaps caps;              /* owner-thread mirror of the latest published snapshot */
    LnvAtomicPtr caps_snapshot;   /* const LnvGpuCapsSnapshot_ *, release/acquire for any-thread queries */
    LnvGpuCapsSnapshot_ *caps_snapshots;    /* all there have been, each once; the owner thread */
    uint32_t frames_in_flight;
    uint64_t ring_size;

    LnvAtomicU32 lost;            /* only by lnv_gpu_lost_ and lnv_gpu_set_lost_: any thread may ask, the owner sets it */
    bool released;                /* lost, and every native object has been released (RFC-0001) */
    bool pipeline_made;           /* or tried: too late for lnv_gpu_device_pipeline_cache_load */
    uint8_t origin;               /* LNV_GPU_ORIGIN_* */
    uint64_t generation;          /* completed recoveries */
    bool in_frame;
    uint64_t frame;               /* frame being recorded (in_frame) or the last one begun */
    uint64_t last_ended;
    uint64_t completed;           /* every frame <= completed has finished */
    uint64_t host_completed;      /* reported with lnv_gpu_frame_completed */

    LnvHandleTable buffers, textures, samplers, shaders, pipelines, compute_pipelines;
    LnvGpuUploadSlot_ slots[LNV_GPU_MAX_FRAMES_IN_FLIGHT];
    LnvVec retired;               /* LnvGpuRetired_, ordered by frame */
    size_t retired_head;
    LnvArena frame_arena;         /* resolved pass attachments and bindings of the open frame */
    LnvVec pending;               /* LnvGpuCmd: updates applied at the next submit */
    LnvVec scratch;               /* LnvGpuCmd: pending + command buffer, handed to execute */
    LnvGpuCommandBuffer cmd_pool[LNV_GPU_MAX_COMMAND_BUFFERS];
    LnvGpuSwapchain *swapchains;

    /* GPU timing (RFC-0005): fixed slots + history ring (steady-state zero allocation) */
    bool timing_enabled;          /* requested by lnv_gpu_set_timing; takes effect on next begin_frame */
    bool timing_allocated;        /* backend query resources have been created */
    bool frame_timing_active;     /* timing active for the currently open frame */
    LnvGpuTimingSlot_ timing_slots[LNV_GPU_MAX_FRAMES_IN_FLIGHT];
    LnvGpuTimingHistory_ timing_history[LNV_GPU_TIMING_HISTORY];

    LnvDiagCounter diag_draws, diag_submits, diag_upload_bytes;
};

/* ---- Shared helpers (device.c) ----------------------------------------------------------------- */
/* LnvGpuDevice::lost. */
bool lnv_gpu_lost_(const LnvGpuDevice *dev);
void lnv_gpu_set_lost_(LnvGpuDevice *dev, bool lost);
LnvResult lnv_gpu_fail_(const LnvGpuDevice *dev, LnvResult r, const char *fmt, ...) LNV_PRINTF_FORMAT(3, 4);
LnvResult lnv_gpu_failv_(const LnvGpuDevice *dev, LnvResult r, const char *fmt, va_list args) LNV_PRINTF_FORMAT(3, 0);
/* Call right before a backend function that can fail: clears the error slot so a message the
 * backend records can be told apart from an older one. */
void lnv_gpu_backend_begin_(const LnvGpuDevice *dev);
/* Note a backend result: LNV_ERR_DEVICE_LOST switches the device to the lost state; the message
 * keeps the backend's own explanation when it gave one. */
LnvResult lnv_gpu_backend_result_(LnvGpuDevice *dev, LnvResult r, const char *what);
/* Entry check for owner-thread operations: thread, lost state. */
LnvResult lnv_gpu_enter_(const LnvGpuDevice *dev, const char *fn);
/* Ask the backend for a colour space; `*out_format` stays when it fails. */
LnvResult lnv_gpu_swapchain_apply_color_space_(LnvGpuDevice *dev, LnvGpuNative native, LnvGpuFormat format,
                                               LnvGpuColorSpace color_space, LnvGpuFormat *out_format);
/* Refresh `completed` from the backend or the host report. */
void lnv_gpu_update_completed_(LnvGpuDevice *dev);
/* Block until `frame` has completed. LNV_ERR_BUSY: host-reported completion is not there yet. */
LnvResult lnv_gpu_wait_frame_(LnvGpuDevice *dev, uint64_t frame);
/* Frame after which a destroyed object may be released. */
uint64_t lnv_gpu_retire_frame_(const LnvGpuDevice *dev);
void lnv_gpu_retire_(LnvGpuDevice *dev, LnvGpuObjectType type, LnvGpuNative native);
void lnv_gpu_release_native_(LnvGpuDevice *dev, LnvGpuObjectType type, LnvGpuNative native);
void lnv_gpu_copy_name_(char *dst, const char *src);
/* Allocate per-frame upload memory (open frame required). */
LnvResult lnv_gpu_upload_alloc_(LnvGpuDevice *dev, uint64_t size, uint64_t align, LnvGpuUploadChunk_ **out_chunk,
                                uint64_t *out_offset);
/* Release all per-frame upload memory now (device idle or lost). */
void lnv_gpu_upload_release_all_(LnvGpuDevice *dev);
/* Discard unread timing results and destroy backend timing resources (device loss / destroy). */
void lnv_gpu_timing_release_(LnvGpuDevice *dev);
/* Recreate backend timing resources after device recovery if timing is enabled. */
LnvResult lnv_gpu_timing_recreate_(LnvGpuDevice *dev);

/* ---- Record lookup (resources.c) ------------------------------------------------------------- */
LnvGpuBufferRec_ *lnv_gpu_buffer_rec_(const LnvGpuDevice *dev, LnvGpuBuffer h);
LnvGpuTextureRec_ *lnv_gpu_texture_rec_(const LnvGpuDevice *dev, LnvGpuTexture h);
LnvGpuSamplerRec_ *lnv_gpu_sampler_rec_(const LnvGpuDevice *dev, LnvGpuSampler h);
LnvGpuPipelineRec_ *lnv_gpu_pipeline_rec_(const LnvGpuDevice *dev, LnvGpuPipeline h);
LnvGpuComputePipelineRec_ *lnv_gpu_compute_pipeline_rec_(const LnvGpuDevice *dev, LnvGpuComputePipeline h);
uint32_t lnv_gpu_max_mips_(uint32_t w, uint32_t h);
/* Release every remaining user resource (device destroy), logging leaks. */
void lnv_gpu_resources_release_all_(LnvGpuDevice *dev);
/* Register a texture whose native object a backend already created (imported host images). The
 * caller validated `desc`; on failure the caller still owns `native`. */
LnvResult lnv_gpu_texture_adopt_(LnvGpuDevice *dev, const LnvGpuTextureDesc *desc, LnvGpuNative native,
                                 LnvGpuTexture *out_texture);
void lnv_gpu_shader_code_release_(LnvGpuDevice *dev, LnvGpuShaderCode_ *code);

/* ---- What the driver has made of the pipelines (pipeline_cache.c, RFC-0060) ------------------------- */
#define LNV_GPU_PIPELINE_CACHE_HEAD_ 64u
void lnv_gpu_pipeline_cache_head_(uint8_t *head, LnvGpuBackend backend, const LnvGpuPipelineCacheKey *key, const void *data, size_t size);
/* LNV_OK, LNV_ERR_INVALID_DATA or LNV_ERR_UNSUPPORTED, and why. The driver sees nothing that has not passed this. */
LnvResult lnv_gpu_pipeline_cache_check_(const void *data, size_t size, LnvGpuBackend backend, const LnvGpuPipelineCacheKey *key,
                                        const char **out_why);

/* ---- Device loss recovery (recovery.c, RFC-0001) ----------------------------------------------- */
/* Mark the device lost and release every native object and the lost device itself (idempotent). */
void lnv_gpu_device_release_natives_(LnvGpuDevice *dev);
/* Create a new device on the backend (`import` NULL = the original flags) and recreate every live
 * object. On failure the device stays lost and released. `fn` names the caller for messages. */
LnvResult lnv_gpu_device_rebuild_(LnvGpuDevice *dev, const void *import, const char *fn);
LnvResult lnv_gpu_resolve_region_(const LnvGpuTextureDesc *desc, const LnvGpuTextureRegion *in, LnvGpuTextureRegion *out);

/* ---- Command buffers (commands.c) ------------------------------------------------------------- */
void lnv_gpu_cmd_reset_(LnvGpuCommandBuffer *cmd);

/* Populate device->caps defaults/clamps and publish an immutable per-generation snapshot. */
void lnv_gpu_finalize_caps_(const LnvGpuBackendInterface *be, LnvGpuCaps *caps);
LnvResult lnv_gpu_publish_caps_snapshot_(LnvGpuDevice *dev, const LnvGpuCaps *caps);
bool lnv_gpu_swapchain_format_ok_(LnvGpuFormat f);
bool lnv_gpu_format_is_depth_(LnvGpuFormat f);
bool lnv_gpu_format_has_stencil_(LnvGpuFormat f);
bool lnv_gpu_format_is_integer_(LnvGpuFormat f);

/* ---- Built-in backends ------------------------------------------------------------------------ */
/* Backend state of `dev` if it runs on backend `kind`, else NULL. */
void *lnv_gpu_backend_self_(const LnvGpuDevice *dev, LnvGpuBackend kind);

#if defined(LNV_GPU_HAS_D3D11)
struct LnvGpuD3D11Import;
/* Create the D3D11 backend state (d3d11/d3d11.c). `import` NULL = create a device. Reports errors on `ctx`. */
LnvResult lnv_gpu_d3d11_backend_create_(LnvContext *ctx, const LnvGpuDeviceDesc *desc, const struct LnvGpuD3D11Import *import,
                                        const LnvGpuBackendInterface **out_iface, void **out_self);
#endif

#if defined(LNV_GPU_HAS_D3D12)
struct LnvGpuD3D12Import;
/* Create the D3D12 backend state (d3d12/d3d12.c). `import` NULL = create a device. Reports errors on `ctx`. */
LnvResult lnv_gpu_d3d12_backend_create_(LnvContext *ctx, const LnvGpuDeviceDesc *desc, const struct LnvGpuD3D12Import *import,
                                        const LnvGpuBackendInterface **out_iface, void **out_self);
#endif

#if defined(LNV_GPU_HAS_VULKAN)
struct LnvGpuVulkanImport;
/* Create the Vulkan backend state (vulkan/vulkan.c). `import` NULL = create instance and device. */
LnvResult lnv_gpu_vulkan_backend_create_(LnvContext *ctx, const LnvGpuDeviceDesc *desc, const struct LnvGpuVulkanImport *import,
                                         const LnvGpuBackendInterface **out_iface, void **out_self);
LnvResult lnv_gpu_vulkan_backend_create_ex_(LnvContext *ctx, const LnvGpuDeviceDesc *desc,
                                            const struct LnvGpuVulkanImport *import,
                                            bool apply_android_auto_blacklist,
                                            const LnvGpuBackendInterface **out_iface, void **out_self);
#endif

/* Pure Android & desktop AUTO selection helpers (ADR-0020 §3; implemented in common/device.c, testable on all hosts). */
bool lnv_gpu_android_auto_should_try_vulkan_(int api_level, const char **out_reason);
const char *lnv_gpu_android_vk_blacklist_reason_(uint32_t vendor_id, const char *device_name,
                                                 uint32_t driver_version);
uint32_t lnv_gpu_desktop_auto_candidates_(bool is_windows, bool is_linux, bool is_apple,
                                          uint32_t avail_mask, LnvGpuBackend out[4]);

/* How long the Direct3D backends let lnv_gpu_swapchain_acquire wait for room: a second. On a desktop that is not shown no frame is ever
 * done, and each frame of a test would take that long there. */
uint32_t lnv_gpu_acquire_wait_ms_(void);
void lnv_gpu_set_acquire_wait_for_test_(uint32_t ms);

/* Thread-local quiet probe mode for AUTO fallback (common/device.c):
 * when enabled, lnv_gpu_init_fail_ records the reason in a thread-local buffer and logs at DEBUG
 * instead of ERROR via lnv_context_fail so benign fallback probes emit no [error] logs. */
bool lnv_gpu_set_probe_quiet_(bool quiet);
const char *lnv_gpu_probe_last_error_(void);
LnvResult lnv_gpu_init_fail_(LnvContext *ctx, LnvResult result, const char *fmt, ...) LNV_PRINTF_FORMAT(3, 4);

#if defined(LNV_PLATFORM_LINUX)
/* Query an X11 Window's 32-bit ARGB depth (and optional VisualID) under an XSetErrorHandler trap
 * so a destroyed/invalid Window returns false cleanly instead of triggering Xlib's fatal exit(). */
bool lnv_gpu_x11_window_visual_depth32_(void *dpy, uint64_t win_id, unsigned long *out_visual_id);
#endif

#if defined(LNV_GPU_HAS_METAL)
struct LnvGpuMetalImport;
/* Create the Metal backend state (metal/metal.m). `import` NULL = create a device. Reports errors on `ctx`. */
LnvResult lnv_gpu_metal_backend_create_(LnvContext *ctx, const LnvGpuDeviceDesc *desc,
                                        const struct LnvGpuMetalImport *import,
                                        const LnvGpuBackendInterface **out_iface, void **out_self);
#endif

#if defined(LNV_GPU_HAS_GLES3)
struct LnvGpuGles3Import;
/* Create the GLES 3.0 / Desktop GL 3.3 backend state (gles3/gles3.c). `import` NULL = create own context. */
LnvResult lnv_gpu_gles3_backend_create_(LnvContext *ctx, const LnvGpuDeviceDesc *desc,
                                        const struct LnvGpuGles3Import *import,
                                        const LnvGpuBackendInterface **out_iface, void **out_self);
#endif

#endif /* LUNIVECT_SRC_GPU_INTERNAL_H */
