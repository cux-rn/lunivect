/*
 * Lunivect GPU - backend service provider interface (SPI).
 * SPDX-License-Identifier: MIT
 *
 * For backend authors (D3D11, Vulkan, Metal, test backends), not for applications.
 * @stability experimental: changes with every backend added in Phase 1-2.
 *
 * Division of work:
 *  - The common layer (src/gpu/common) owns handles, validation, frame numbering, deferred
 *    destruction, per-frame upload memory and command recording. Everything that reaches a
 *    backend has already been validated against the public rules and the backend's caps.
 *  - A backend creates and destroys native objects, executes a resolved command stream,
 *    signals frame completion and presents. It never sees handles, only LnvGpuNative values
 *    it produced itself.
 *  - All calls come from the device's owner thread, in the order the application made them.
 */
#ifndef LUNIVECT_BACKEND_GPU_H
#define LUNIVECT_BACKEND_GPU_H

#include "lunivect/gpu.h"

LNV_EXTERN_C_BEGIN

/** A backend object reference (pointer or index, the backend decides). 0 is never a valid object. */
typedef uint64_t LnvGpuNative;

typedef uint32_t LnvGpuObjectType;
#define LNV_GPU_OBJECT_BUFFER 1u
#define LNV_GPU_OBJECT_TEXTURE 2u
#define LNV_GPU_OBJECT_SAMPLER 3u
#define LNV_GPU_OBJECT_SHADER 4u
#define LNV_GPU_OBJECT_PIPELINE 5u
#define LNV_GPU_OBJECT_SWAPCHAIN 6u
#define LNV_GPU_OBJECT_COMPUTE_PIPELINE 7u

/* ==== Resolved command stream ================================================================= */

typedef uint32_t LnvGpuCmdType;
#define LNV_GPU_CMD_BEGIN_PASS 1u
#define LNV_GPU_CMD_END_PASS 2u
#define LNV_GPU_CMD_SET_PIPELINE 3u
#define LNV_GPU_CMD_SET_VIEWPORT 4u
#define LNV_GPU_CMD_SET_SCISSOR 5u
#define LNV_GPU_CMD_SET_VERTEX_BUFFER 6u
#define LNV_GPU_CMD_SET_INDEX_BUFFER 7u
#define LNV_GPU_CMD_SET_BIND_GROUP 8u
#define LNV_GPU_CMD_DRAW 9u
#define LNV_GPU_CMD_DRAW_INDEXED 10u
#define LNV_GPU_CMD_COPY_BUFFER 11u
#define LNV_GPU_CMD_COPY_BUFFER_TO_TEXTURE 12u   /* uploads from per-frame memory */
#define LNV_GPU_CMD_COPY_TEXTURE_TO_BUFFER 13u
#define LNV_GPU_CMD_TIMESTAMP 14u                /* RFC-0005: write a GPU timestamp outside a pass */
#define LNV_GPU_CMD_SET_STENCIL_REF 15u          /* RFC-0022: dynamic stencil reference inside a render pass */
#define LNV_GPU_CMD_BEGIN_COMPUTE_PASS 16u       /* RFC-0022: begin compute pass outside any render/compute pass */
#define LNV_GPU_CMD_END_COMPUTE_PASS 17u         /* RFC-0022: end compute pass */
#define LNV_GPU_CMD_SET_COMPUTE_PIPELINE 18u     /* RFC-0022: bind compute pipeline inside compute pass */
#define LNV_GPU_CMD_DISPATCH 19u                 /* RFC-0022: dispatch workgroups inside compute pass */
#define LNV_GPU_CMD_DISPATCH_INDIRECT 20u        /* RFC-0022: indirect dispatch inside compute pass */
#define LNV_GPU_CMD_DRAW_INDIRECT 21u            /* RFC-0022: indirect draw inside render pass */
#define LNV_GPU_CMD_DRAW_INDEXED_INDIRECT 22u    /* RFC-0022: indirect indexed draw inside render pass */
#define LNV_GPU_CMD_COPY_TEXTURE 23u             /* RFC-0022 OQ-4: texture-to-texture copy outside a pass */

typedef struct LnvGpuPassAttachment {
    LnvGpuNative texture;
    LnvGpuFormat format;
    LnvGpuLoadOp load;
    LnvGpuStoreOp store;
    float clear[4];
    uint32_t mip_level;
    uint32_t array_layer;
    LnvGpuNative resolve_texture;  /* 0 = no MSAA resolve */
    uint32_t resolve_mip;
    uint32_t resolve_layer;
} LnvGpuPassAttachment;

typedef struct LnvGpuPassDepthAttachment {
    LnvGpuNative texture;
    LnvGpuFormat format;
    uint32_t mip_level;
    uint32_t array_layer;
    LnvGpuLoadOp depth_load;
    LnvGpuStoreOp depth_store;
    float clear_depth;
    LnvGpuLoadOp stencil_load;
    LnvGpuStoreOp stencil_store;
    uint32_t clear_stencil;
    bool depth_read_only;
} LnvGpuPassDepthAttachment;

typedef struct LnvGpuCopyTexture {
    LnvGpuNative src;
    LnvGpuTextureRegion src_region;
    LnvGpuNative dst;
    LnvGpuTextureRegion dst_region;
    LnvGpuFormat format;
} LnvGpuCopyTexture;

typedef struct LnvGpuResolvedBinding {
    uint32_t binding;
    LnvGpuBindingKind kind;
    LnvGpuNative object;          /* buffer, texture or sampler */
    uint64_t offset;              /* uniform / storage buffers */
    uint64_t range;               /* uniform / storage buffers: bytes, never 0 */
    uint32_t mip_level;           /* STORAGE_TEXTURE[_ARRAY]: target mip level */
    uint32_t array_layer;         /* STORAGE_TEXTURE: target slice */
} LnvGpuResolvedBinding;

/*
 * One command. Pointers inside point into per-frame memory owned by the common layer and stay
 * valid until `execute` returns. Rules the common layer guarantees:
 *  - BEGIN_PASS resets pipeline, viewport and scissor (to the whole attachment), vertex/index
 *    buffers and bind groups; nothing is inherited from a previous pass.
 *  - Draws happen inside a pass with a pipeline whose targets match the attachments, every
 *    vertex buffer slot of the pipeline set, and every binding of its layout set with the right kind.
 *  - A bind group command lists every binding of the group, in ascending binding order.
 *  - Copies happen outside passes; ranges are in bounds and aligned as the public API requires.
 */
typedef struct LnvGpuCmd {
    LnvGpuCmdType type;
    union {
        struct {
            const LnvGpuPassAttachment *attachments;
            const LnvGpuPassDepthAttachment *depth;   /* NULL when no depth/stencil attachment */
            uint32_t count;
            uint32_t width, height;
            uint32_t sample_count;
        } begin_pass;
        struct { LnvGpuNative pipeline; } set_pipeline;
        struct { float x, y, width, height, min_depth, max_depth; } viewport;
        struct { uint32_t x, y, width, height; } scissor;
        struct { uint32_t reference; } stencil_ref;
        struct { uint32_t slot; LnvGpuNative buffer; uint64_t offset; } vertex_buffer;
        struct { LnvGpuNative buffer; uint64_t offset; LnvGpuIndexFormat format; } index_buffer;
        struct { uint32_t group; uint32_t count; const LnvGpuResolvedBinding *bindings; } bind_group;
        struct { uint32_t vertex_count, instance_count, first_vertex, first_instance; } draw;
        struct { uint32_t index_count, instance_count, first_index; int32_t base_vertex; uint32_t first_instance; } draw_indexed;
        struct { LnvGpuNative buffer; uint64_t offset; } indirect;   /* DRAW_INDIRECT, DRAW_INDEXED_INDIRECT, DISPATCH_INDIRECT */
        struct { uint32_t groups_x, groups_y, groups_z; } dispatch;
        struct { LnvGpuNative src; uint64_t src_offset; LnvGpuNative dst; uint64_t dst_offset; uint64_t size; } copy_buffer;
        /* Both texture copy directions; rows are row_pitch bytes apart in the buffer. */
        struct {
            LnvGpuNative buffer; uint64_t buffer_offset; LnvGpuNative texture;
            uint32_t row_pitch; LnvGpuFormat format; LnvGpuTextureRegion region;
        } copy_texture;
        const LnvGpuCopyTexture *copy_tex_to_tex;
        struct { uint32_t index; } timestamp;
    } u;
} LnvGpuCmd;

/* ==== Backend interface ======================================================================= */

/* Which driver has made a pipeline cache: another one cannot use it. */
typedef struct LnvGpuPipelineCacheKey {
    uint32_t vendor_id, device_id, driver_version;
    uint8_t uuid[16];
} LnvGpuPipelineCacheKey;

/*
 * Function table of one backend device. `self` is the backend's device state; the common layer
 * owns it after lnv_gpu_device_create_custom succeeds and releases it with `destroy`.
 * Members marked optional may be NULL. Errors: return a LnvResult; LNV_ERR_DEVICE_LOST puts the
 * device into the lost state.
 */
typedef struct LnvGpuBackendInterface {
    uint32_t size;                 /* = sizeof(LnvGpuBackendInterface) */
    LnvGpuBackend kind;
    const char *name;

    void (*destroy)(void *self);
    void (*caps)(void *self, LnvGpuCaps *out_caps);

    LnvResult (*buffer_create)(void *self, const LnvGpuBufferDesc *desc, const void *initial_data, LnvGpuNative *out);
    /* Per-frame upload memory: CPU-writable, usable as vertex/index/uniform/copy source. */
    LnvResult (*upload_buffer_create)(void *self, uint64_t size, LnvGpuNative *out, void **out_mapped);
    void (*buffer_destroy)(void *self, LnvGpuNative buffer);
    /* Optional: make CPU writes to an upload buffer range visible before `execute` (D3D11 copies). */
    void (*upload_flush)(void *self, LnvGpuNative buffer, uint64_t offset, uint64_t size);
    /* Called only once the frame that last wrote the READBACK buffer has completed. */
    LnvResult (*buffer_read)(void *self, LnvGpuNative buffer, uint64_t offset, void *dst, uint64_t size);

    LnvResult (*texture_create)(void *self, const LnvGpuTextureDesc *desc, const LnvGpuTextureData *initial,
                                LnvGpuNative *out);
    void (*texture_destroy)(void *self, LnvGpuNative texture);
    LnvResult (*sampler_create)(void *self, const LnvGpuSamplerDesc *desc, LnvGpuNative *out);
    void (*sampler_destroy)(void *self, LnvGpuNative sampler);
    LnvResult (*shader_create)(void *self, const LnvGpuShaderDesc *desc, LnvGpuNative *out);
    void (*shader_destroy)(void *self, LnvGpuNative shader);
    /* `vertex_shader`/`fragment_shader` are the natives of the descriptor's shader handles. */
    LnvResult (*pipeline_create)(void *self, const LnvGpuPipelineDesc *desc, LnvGpuNative vertex_shader,
                                 LnvGpuNative fragment_shader, LnvGpuNative *out);
    void (*pipeline_destroy)(void *self, LnvGpuNative pipeline);
    /* Optional: forward a debug name to the native API (SetPrivateData, vkSetDebugUtilsObjectNameEXT, label). */
    void (*set_debug_name)(void *self, LnvGpuObjectType type, LnvGpuNative object, const char *name);

    /* Record and submit the commands of one command buffer for frame `frame`. */
    LnvResult (*execute)(void *self, uint64_t frame, const LnvGpuCmd *cmds, size_t count);
    /* Frame `frame` has no more work: make its completion observable (signal a fence). */
    LnvResult (*end_frame)(void *self, uint64_t frame);
    /* Optional: highest frame known complete. NULL = the host reports completion (lnv_gpu_frame_completed). */
    uint64_t (*completed_frame)(void *self);
    /* Optional with completed_frame: block until frame `frame` has completed. */
    LnvResult (*wait_frame)(void *self, uint64_t frame);

    /* Optional group: swapchains (NULL for backends that only render offscreen).
     * When desc->format is LNV_GPU_FORMAT_UNDEFINED (0), the backend selects its preferred format for
     * the surface and writes it to *out_format (RFC-0022 B-02). */
    LnvResult (*swapchain_create)(void *self, const LnvGpuSwapchainDesc *desc, LnvGpuNative *out, LnvGpuFormat *out_format);
    void (*swapchain_destroy)(void *self, LnvGpuNative swapchain);
    LnvResult (*swapchain_resize)(void *self, LnvGpuNative swapchain, uint32_t width, uint32_t height);
    /* Return the back buffer as a texture native (render target, valid until present) and its size;
     * LNV_ERR_BUSY when the surface cannot be presented right now. */
    LnvResult (*swapchain_acquire)(void *self, LnvGpuNative swapchain, LnvGpuNative *out_texture,
                                   uint32_t *out_width, uint32_t *out_height);
    LnvResult (*swapchain_present)(void *self, LnvGpuNative swapchain);

    /* Optional group: device loss recovery (RFC-0001). Both NULL = this backend cannot recover.
     * Called only while the device is lost, after every object's native has been destroyed. */
    /* Release the lost device itself (and, for an imported device, the references to the host's). */
    void (*device_release)(void *self);
    /* Create a new device (import == NULL, with the original creation flags) or adopt the host's new
     * device (`import` points to the backend's import struct). Frames <= `completed` count as
     * completed on the new device. On failure the backend is left released, ready for another try. */
    LnvResult (*device_recreate)(void *self, const void *import, uint64_t completed);

    /* Optional (RFC-0003): block up to `timeout_ns` (< 0 = no limit) until the swapchain can take
     * another frame (DXGI frame-latency waitable object, VK_KHR_present_wait, MTLDrawable, the times that Android tells); LNV_ERR_TIMEOUT if it
     * could not. Called outside frames. After LNV_OK, the next swapchain_acquire must not wait for
     * the same slot again, and further calls return LNV_OK at once until that acquire. */
    LnvResult (*swapchain_wait)(void *self, LnvGpuNative swapchain, int64_t timeout_ns);

    /* Optional group: GPU timing (RFC-0005). All NULL = the backend must report timestamp_queries = false. A backend that can only time
     * whole frames reports LNV_GPU_FEAT_FRAME_TIMING instead: it never gets a LNV_GPU_CMD_TIMESTAMP, and timing_read is asked for the
     * two timestamps of the frame. */
    /* Allocate the per-frame-slot query resources for `count` timestamps (lnv_gpu_set_timing, recovery). */
    LnvResult (*timing_create)(void *self, uint32_t count);
    void (*timing_destroy)(void *self);
    /* Before the first execute of `frame`: reset the slot's queries, begin the D3D11 disjoint query,
     * and write timestamp 0 when the first command buffer starts. Not called for a frame without
     * executes (see RFC-0005 "empty frames"). */
    LnvResult (*timing_begin_frame)(void *self, uint64_t frame);
    /* From end_frame, before completion becomes observable: write the frame's last timestamp (index 1)
     * after all of the frame's work, end the disjoint query. Called only if timing_begin_frame was. */
    LnvResult (*timing_end_frame)(void *self, uint64_t frame);
    /* Only after `frame` has completed: `count` timestamps in ns from an arbitrary origin, or
     * *out_valid = false when the interval is unusable (disjoint). */
    LnvResult (*timing_read)(void *self, uint64_t frame, uint64_t *out_ns, uint32_t count, bool *out_valid);

    /* Optional (RFC-0022 B-01): query supported usages for `format` at device creation/recovery.
     * NULL = derive from desktop-baseline LnvGpuFormatInfo. */
    LnvGpuFormatFeatures (*format_features)(void *self, LnvGpuFormat format);

    /* Optional group (RFC-0022): compute pipelines. NULL when LNV_GPU_FEATURE_COMPUTE is not set. */
    LnvResult (*compute_pipeline_create)(void *self, const LnvGpuComputePipelineDesc *desc,
                                         LnvGpuNative compute_shader, LnvGpuNative *out);
    void (*compute_pipeline_destroy)(void *self, LnvGpuNative pipeline);

    /* Optional group (RFC-0033 §2.3): swapchain presentation feedback. Both NULL = unsupported.
     * `present_count` is the swapchain's monotonic present count at the moment feedback is toggled. */
    LnvResult (*swapchain_set_present_feedback)(void *self, LnvGpuNative swapchain, bool enabled,
                                                uint64_t present_count);
    uint32_t (*swapchain_poll_present_feedback)(void *self, LnvGpuNative swapchain,
                                                LnvGpuPresentFeedback *out, uint32_t capacity);

    /* Optional group (RFC-0055): swapchains with more colours than sRGB. Both NULL = only LNV_GPU_COLOR_SPACE_SRGB.
     * `swapchain` is the one that is on `surface` now, or 0. Return bits (1u << LNV_GPU_COLOR_SPACE_...). */
    uint32_t (*surface_color_spaces)(void *self, const LnvNativeSurface *surface, LnvGpuNative swapchain);
    /* Outside frames. swapchain_create always gets LNV_GPU_COLOR_SPACE_SRGB; other colour spaces are set here afterwards. `format`
     * goes with `color_space` or is 0 (the 8-bit format that the surface prefers). On failure format, colour space and images are
     * as before; LNV_ERR_UNSUPPORTED if the surface does not have `color_space`. Also called while the swapchain is 0 x 0. */
    LnvResult (*swapchain_set_color_space)(void *self, LnvGpuNative swapchain, LnvGpuFormat format,
                                           LnvGpuColorSpace color_space, LnvGpuFormat *out_format);

    /* Optional group (RFC-0060): what the driver has made of the pipelines. All NULL = no LNV_GPU_FEAT_PIPELINE_CACHE. */
    void (*pipeline_cache_key)(void *self, LnvGpuPipelineCacheKey *out);
    /* `buf` NULL: only how much there is. Otherwise at most `cap` bytes; less than everything is fine if the driver can still
     * use it. */
    LnvResult (*pipeline_cache_get)(void *self, void *buf, size_t cap, size_t *out_len);
    /* Checked data of pipeline_cache_get, before the first pipeline. On failure nothing has changed. */
    LnvResult (*pipeline_cache_set)(void *self, const void *data, size_t size);
} LnvGpuBackendInterface;

/**
 * Create a device on a backend supplied by the caller (tests, out-of-tree backends).
 * `desc->backend` is ignored. On success the device owns `backend_self` and calls
 * `backend->destroy(backend_self)` when destroyed; on failure the caller still owns it.
 * @param backend Borrowed; must outlive the device.
 * @return like lnv_gpu_device_create; LNV_ERR_INVALID_ARGUMENT if a required member is NULL or caps are inconsistent.
 * @ownership Borrows `ctx`, `desc`, and `backend`; takes `backend_self` when it succeeds. Destroy the device with lnv_gpu_device_destroy.
 * @thread owner thread of `ctx`
 */
LNV_API LnvResult lnv_gpu_device_create_custom(LnvContext *ctx, const LnvGpuDeviceDesc *desc,
                                               const LnvGpuBackendInterface *backend, void *backend_self,
                                               LnvGpuDevice **out_device);

LNV_EXTERN_C_END

#endif /* LUNIVECT_BACKEND_GPU_H */
