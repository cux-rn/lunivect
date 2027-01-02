# Module `gpu`

Generated from the headers below; do not edit.

## `lunivect/backend/gpu.h`

Lunivect GPU - backend service provider interface (SPI).
SPDX-License-Identifier: MIT

For backend authors (D3D11, Vulkan, Metal, test backends), not for applications.
@stability experimental: changes with every backend added in Phase 1-2.

Division of work:
 - The common layer (src/gpu/common) owns handles, validation, frame numbering, deferred
   destruction, per-frame upload memory and command recording. Everything that reaches a
   backend has already been validated against the public rules and the backend's caps.
 - A backend creates and destroys native objects, executes a resolved command stream,
   signals frame completion and presents. It never sees handles, only LnvGpuNative values
   it produced itself.
 - All calls come from the device's owner thread, in the order the application made them.

#### `LnvGpuNative`

```c
typedef uint64_t LnvGpuNative;
```

A backend object reference (pointer or index, the backend decides). 0 is never a valid object.

#### `LnvGpuObjectType`

```c
typedef uint32_t LnvGpuObjectType;
```

```c
#define LNV_GPU_OBJECT_BUFFER 1u
#define LNV_GPU_OBJECT_TEXTURE 2u
#define LNV_GPU_OBJECT_SAMPLER 3u
#define LNV_GPU_OBJECT_SHADER 4u
#define LNV_GPU_OBJECT_PIPELINE 5u
#define LNV_GPU_OBJECT_SWAPCHAIN 6u
#define LNV_GPU_OBJECT_COMPUTE_PIPELINE 7u
```

### Resolved command stream

#### `LnvGpuCmdType`

```c
typedef uint32_t LnvGpuCmdType;
```

```c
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
```

#### `LnvGpuPassAttachment`

```c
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
```

#### `LnvGpuPassDepthAttachment`

```c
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
```

#### `LnvGpuCopyTexture`

```c
typedef struct LnvGpuCopyTexture {
    LnvGpuNative src;
    LnvGpuTextureRegion src_region;
    LnvGpuNative dst;
    LnvGpuTextureRegion dst_region;
    LnvGpuFormat format;
} LnvGpuCopyTexture;
```

#### `LnvGpuResolvedBinding`

```c
typedef struct LnvGpuResolvedBinding {
    uint32_t binding;
    LnvGpuBindingKind kind;
    LnvGpuNative object;          /* buffer, texture or sampler */
    uint64_t offset;              /* uniform / storage buffers */
    uint64_t range;               /* uniform / storage buffers: bytes, never 0 */
    uint32_t mip_level;           /* STORAGE_TEXTURE[_ARRAY]: target mip level */
    uint32_t array_layer;         /* STORAGE_TEXTURE: target slice */
} LnvGpuResolvedBinding;
```

#### `LnvGpuCmd`

```c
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
```

One command. Pointers inside point into per-frame memory owned by the common layer and stay
valid until `execute` returns. Rules the common layer guarantees:
 - BEGIN_PASS resets pipeline, viewport and scissor (to the whole attachment), vertex/index
   buffers and bind groups; nothing is inherited from a previous pass.
 - Draws happen inside a pass with a pipeline whose targets match the attachments, every
   vertex buffer slot of the pipeline set, and every binding of its layout set with the right kind.
 - A bind group command lists every binding of the group, in ascending binding order.
 - Copies happen outside passes; ranges are in bounds and aligned as the public API requires.

### Backend interface

#### `LnvGpuPipelineCacheKey`

```c
typedef struct LnvGpuPipelineCacheKey {
    uint32_t vendor_id, device_id, driver_version;
    uint8_t uuid[16];
} LnvGpuPipelineCacheKey;
```

Which driver has made a pipeline cache: another one cannot use it.

#### `LnvGpuBackendInterface`

```c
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
```

Function table of one backend device. `self` is the backend's device state; the common layer
owns it after lnv_gpu_device_create_custom succeeds and releases it with `destroy`.
Members marked optional may be NULL. Errors: return a LnvResult; LNV_ERR_DEVICE_LOST puts the
device into the lost state.

#### `lnv_gpu_device_create_custom`

```c
LNV_API LnvResult lnv_gpu_device_create_custom(LnvContext *ctx, const LnvGpuDeviceDesc *desc,
                                               const LnvGpuBackendInterface *backend, void *backend_self,
                                               LnvGpuDevice **out_device);
```

Create a device on a backend supplied by the caller (tests, out-of-tree backends).
`desc->backend` is ignored. On success the device owns `backend_self` and calls
`backend->destroy(backend_self)` when destroyed; on failure the caller still owns it.
@param backend Borrowed; must outlive the device.
@return like lnv_gpu_device_create; LNV_ERR_INVALID_ARGUMENT if a required member is NULL or caps are inconsistent.
@ownership Borrows `ctx`, `desc`, and `backend`; takes `backend_self` when it succeeds. Destroy the device with lnv_gpu_device_destroy.
@thread owner thread of `ctx`

## `lunivect/gpu.h`

Lunivect GPU - render hardware interface (RHI), Phase 1 subset.
SPDX-License-Identifier: MIT

Design: docs/rendering/01-rhi.md. Lifetime: docs/architecture/07-memory-and-lifetime.md §4.

Model in brief:
 - A device is created on, and used from, its context's owner thread ([owner-thread] unless
   stated otherwise).
 - Resources are generational handles. Destroying one invalidates the handle at once; the
   backend object is released only after every frame that may use it has completed on the GPU.
 - Work happens inside frames: lnv_gpu_begin_frame, record command buffers, lnv_gpu_submit,
   lnv_gpu_end_frame. At most `frames_in_flight` frames are queued on the GPU; begin_frame
   waits for the oldest one when needed.
 - Recording functions return void, like WebGPU encoders: the first invalid call puts the
   command buffer in an error state, the detailed message goes to lnv_context_last_error,
   and lnv_gpu_submit returns the error and discards the commands.
 - Resource states and barriers are tracked by the backend; the API only declares usage.

Phase 1 covers 2D rendering: buffers, 2D color textures, samplers, graphics pipelines, render
passes, per-frame upload memory, readback. Depth, MSAA, compute and texture arrays come later
(RHI §9); requesting them returns LNV_ERR_NOT_IMPLEMENTED.

@stability stable (except YUV video frame types/constants section: @stability experimental)

### Objects

#### `LnvGpuDevice`

```c
typedef struct LnvGpuDevice LnvGpuDevice;               /* system object */
```

#### `LnvGpuSwapchain`

```c
typedef struct LnvGpuSwapchain LnvGpuSwapchain;         /* system object */
```

#### `LnvGpuCommandBuffer`

```c
typedef struct LnvGpuCommandBuffer LnvGpuCommandBuffer; /* frame-scoped */
```

#### `LnvGpuBuffer`

```c
typedef struct LnvGpuBuffer { uint64_t id; } LnvGpuBuffer;
```

#### `LnvGpuTexture`

```c
typedef struct LnvGpuTexture { uint64_t id; } LnvGpuTexture;
```

#### `LnvGpuSampler`

```c
typedef struct LnvGpuSampler { uint64_t id; } LnvGpuSampler;
```

#### `LnvGpuShader`

```c
typedef struct LnvGpuShader { uint64_t id; } LnvGpuShader;
```

#### `LnvGpuPipeline`

```c
typedef struct LnvGpuPipeline { uint64_t id; } LnvGpuPipeline;
```

#### `LnvGpuComputePipeline`

```c
typedef struct LnvGpuComputePipeline { uint64_t id; } LnvGpuComputePipeline;
```

```c
#define LNV_HANDLE_TAG_GPU_BUFFER 0x21u
#define LNV_HANDLE_TAG_GPU_TEXTURE 0x22u
#define LNV_HANDLE_TAG_GPU_SAMPLER 0x23u
#define LNV_HANDLE_TAG_GPU_SHADER 0x24u
#define LNV_HANDLE_TAG_GPU_PIPELINE 0x25u
#define LNV_HANDLE_TAG_GPU_COMPUTE_PIPELINE 0x26u
```

Handle type tags (the low 8 bits of a handle). The GPU module owns 0x20..0x2F.

```c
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
```

Fixed limits (Phase 1).

### Enumerations

#### `LnvGpuBackend`

```c
typedef uint32_t LnvGpuBackend;
```

```c
#define LNV_GPU_BACKEND_AUTO 0u
#define LNV_GPU_BACKEND_D3D11 1u
#define LNV_GPU_BACKEND_VULKAN 2u
#define LNV_GPU_BACKEND_METAL 3u
#define LNV_GPU_BACKEND_D3D12 4u      /* Direct3D 12 (Windows, ADR-0019) */
#define LNV_GPU_BACKEND_GLES3 5u      /* OpenGL ES 3.0+ / Desktop OpenGL 3.3 Core (ADR-0020) */
#define LNV_GPU_BACKEND_CUSTOM 100u   /* supplied through lunivect/backend/gpu.h */
```

#### `LnvGpuFormat`

```c
typedef uint32_t LnvGpuFormat;
```

```c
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
```

#### `LnvGpuFormatInfo`

```c
typedef struct LnvGpuFormatInfo {
    const char *name;           /* "RGBA8_UNORM" */
    uint32_t bytes_per_pixel;
    uint32_t channels;
    bool srgb;
    bool renderable;            /* desktop baseline; query lnv_gpu_device_format_features() for device truth */
    bool blendable;             /* desktop baseline; query lnv_gpu_device_format_features() for device truth */
    bool filterable;            /* desktop baseline; query lnv_gpu_device_format_features() for device truth */
} LnvGpuFormatInfo;
```

Format properties follow WebGPU's core desktop baseline (R-22): 32-bit float formats are
renderable but neither blendable nor filterable. Actual per-device support (e.g. mobile Vulkan,
Metal without D24S8, or GLES 3.0) is reported by lnv_gpu_device_format_features().

#### `LnvGpuFormatFeatures`

```c
typedef uint32_t LnvGpuFormatFeatures;
```

```c
#define LNV_GPU_FORMAT_FEATURE_SAMPLED       0x01u /* usable with LNV_GPU_TEXTURE_SAMPLED */
#define LNV_GPU_FORMAT_FEATURE_FILTERABLE    0x02u /* supports LNV_GPU_FILTER_LINEAR sampling & mip filtering */
#define LNV_GPU_FORMAT_FEATURE_RENDER_TARGET 0x04u /* usable with LNV_GPU_TEXTURE_RENDER_TARGET */
#define LNV_GPU_FORMAT_FEATURE_BLENDABLE     0x08u /* supports LnvGpuBlendState::enabled on a render target */
#define LNV_GPU_FORMAT_FEATURE_SWAPCHAIN     0x10u /* supported by this device's default swapchain path */
#define LNV_GPU_FORMAT_FEATURE_DEPTH_STENCIL 0x20u /* usable with LNV_GPU_TEXTURE_DEPTH_STENCIL */
#define LNV_GPU_FORMAT_FEATURE_STORAGE       0x40u  /* usable with LNV_GPU_TEXTURE_STORAGE (write-only UAV in 1.0) */
#define LNV_GPU_FORMAT_FEATURE_MSAA          0x80u  /* supports sample_count > 1 (up to max_msaa_samples) */
#define LNV_GPU_FORMAT_FEATURE_MSAA_RESOLVE  0x100u /* supports average MSAA resolve_texture (never set on integer formats) */
```

#### `lnv_gpu_format_info`

```c
LNV_API const LnvGpuFormatInfo *lnv_gpu_format_info(LnvGpuFormat format);
```

Properties of a format; NULL for UNDEFINED or unknown values. @thread any-thread @ownership Static storage duration (borrowed). @return Format info pointer or NULL.

#### `lnv_gpu_device_format_features`

```c
LNV_API LnvGpuFormatFeatures lnv_gpu_device_format_features(const LnvGpuDevice *device, LnvGpuFormat format);
```

Query the usages supported for `format` on `device` (RFC-0022 B-01).
The feature table is fixed at device creation and refreshed only on device recovery.
@return Bitmask of LNV_GPU_FORMAT_FEATURE_*, or 0 if `device` is NULL or `format` is unknown/unsupported.
@ownership Borrows `device`.
@thread any-thread (reads an immutable per-generation snapshot published atomically; after device
        recovery, other threads may still observe the previous generation's snapshot until
        synchronized with the owner thread)
@stability stable

#### `lnv_gpu_backend_name`

```c
LNV_API const char *lnv_gpu_backend_name(LnvGpuBackend backend);
```

"d3d11", "vulkan", ...; "invalid" for unknown values. @thread any-thread @ownership None. @return Static NUL-terminated string.

#### `LnvGpuShaderFormat`

```c
typedef uint32_t LnvGpuShaderFormat;
```

```c
#define LNV_GPU_SHADER_NONE 0u
#define LNV_GPU_SHADER_DXBC 1u      /* D3D11 (FXC) */
#define LNV_GPU_SHADER_SPIRV 2u     /* Vulkan */
#define LNV_GPU_SHADER_MSL 3u       /* Metal source */
#define LNV_GPU_SHADER_DXIL 4u      /* D3D12 */
#define LNV_GPU_SHADER_METALLIB 5u  /* Metal library */
#define LNV_GPU_SHADER_GLSL_ES3 6u  /* OpenGL ES 3.0 GLSL (#version 300 es, ADR-0020) */
#define LNV_GPU_SHADER_GLSL_330 7u  /* Desktop OpenGL 3.3 Core GLSL (#version 330 core, ADR-0020) */
```

#### `LnvGpuPresentMode`

```c
typedef uint32_t LnvGpuPresentMode;
```

```c
#define LNV_GPU_PRESENT_FIFO 0u        /* vsync, never tears; always supported */
#define LNV_GPU_PRESENT_MAILBOX 1u     /* vsync, newest frame wins */
#define LNV_GPU_PRESENT_IMMEDIATE 2u   /* no vsync, may tear */
```

### Device

```c
#define LNV_GPU_DEVICE_DEBUG 0x1u             /* enable the backend's validation layer */
#define LNV_GPU_DEVICE_PREFER_LOW_POWER 0x2u
#define LNV_GPU_DEVICE_REQUIRE_HARDWARE 0x4u  /* no software rasterizer (WARP, lavapipe) */
#define LNV_GPU_DEVICE_SOFTWARE 0x8u          /* use the software rasterizer: tests, headless machines */
```

#### `LnvGpuDeviceDesc`

```c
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
```

#### `lnv_gpu_device_desc_default`

```c
LNV_INLINE LnvGpuDeviceDesc lnv_gpu_device_desc_default(void)
;
```

#### `LnvGpuFeatureFlags`

```c
typedef uint64_t LnvGpuFeatureFlags;
```

```c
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
```

```c
#define LNV_GPU_FEAT_TRANSPARENT_SWAPCHAIN             (1ULL << 13)
```

Transparent premultiplied-alpha swapchain supported (RFC-0030 §2).
 On Linux (Vulkan, GLES3) the device exists before any window, so this bit means the system/driver
 may support transparent swapchains; `lnv_gpu_swapchain_create` still checks the actual window surface
 (32-bit ARGB visual / alpha-8 config / `supportedCompositeAlpha`) and returns `LNV_ERR_UNSUPPORTED`
 when that surface cannot composite with alpha. @stability experimental

```c
#define LNV_GPU_FEAT_WIDE_SWAPCHAIN                    (1ULL << 14)
```

A swapchain can have more colours than sRGB: LNV_GPU_COLOR_SPACE_DISPLAY_P3 or LNV_GPU_COLOR_SPACE_SCRGB_LINEAR, or both, if the
 display has them (lnv_gpu_surface_color_spaces, RFC-0055). @stability experimental

```c
#define LNV_GPU_FEAT_FRAME_TIMING                      (1ULL << 15)
```

lnv_gpu_set_timing works and tells LnvGpuFrameTiming::gpu_ns. Scopes are measured only where LnvGpuCaps::timestamp_queries is true, too;
 elsewhere (Metal, OpenGL) all of them count as dropped. @stability experimental

```c
#define LNV_GPU_FEAT_PIPELINE_CACHE                    (1ULL << 16)
```

A device can give what its driver has made of the pipelines, and take it back at the next start
 (lnv_gpu_device_pipeline_cache_save, RFC-0060). Vulkan. @stability experimental

#### `LnvGpuCaps`

```c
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
```

#### `lnv_gpu_caps_init`

```c
LNV_INLINE LnvGpuCaps lnv_gpu_caps_init(void)
;
```

#### `lnv_gpu_device_create`

```c
LNV_MUST_CHECK LNV_API LnvResult lnv_gpu_device_create(LnvContext *ctx, const LnvGpuDeviceDesc *desc, LnvGpuDevice **out_device);
```

Create a device with a backend compiled into this build.
@thread owner thread of `ctx`
@param desc NULL = defaults.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_OUT_OF_MEMORY, LNV_ERR_WRONG_THREAD,
        LNV_ERR_UNSUPPORTED (no usable adapter or backend for this platform),
        LNV_ERR_NOT_IMPLEMENTED (the backend is not written yet; see docs/status/feature-matrix.md).
@ownership Caller owns the device; destroy with lnv_gpu_device_destroy before the context.

#### `lnv_gpu_device_destroy`

```c
LNV_API void lnv_gpu_device_destroy(LnvGpuDevice *device);
```

Wait for the GPU, release every resource still alive (reported as leaks, by debug name, through
the context log), then release the device. Accepts NULL.
@ownership Consumes `device`.
@return None.
@thread owner thread

#### `lnv_gpu_device_caps`

```c
LNV_API LnvResult lnv_gpu_device_caps(const LnvGpuDevice *device, LnvGpuCaps *out_caps);
```

Query device capabilities and runtime limits (RFC-0022 B-07 Option C, OQ-1).
Caller MUST initialize `out_caps` via lnv_gpu_caps_init() (or zero it and set `out_caps->size = sizeof(LnvGpuCaps)`).
Writes at most min(out_caps->size, sizeof(LnvGpuCaps)) bytes, never touches memory past that range,
and writes back the actual byte count to `out_caps->size`.
@return LNV_OK, or LNV_ERR_INVALID_ARGUMENT (writes 0 bytes if `device` or `out_caps` is NULL, or
        `out_caps->size < LNV_GPU_CAPS_SIZE_1_0`).
@ownership Borrows `device` and `out_caps`.
@thread any-thread (reads an immutable per-generation snapshot published atomically; after device
        recovery, other threads may still observe the previous generation's snapshot until
        synchronized with the owner thread)
@stability stable

#### `lnv_gpu_device_backend`

```c
LNV_API LnvGpuBackend lnv_gpu_device_backend(const LnvGpuDevice *device);
```

Return the backend enum used by `device`. @thread any-thread @ownership Borrows `device`. @return `LnvGpuBackend` value.

#### `lnv_gpu_device_context`

```c
LNV_API LnvContext *lnv_gpu_device_context(const LnvGpuDevice *device);
```

Return the owning context of `device`. @thread any-thread @ownership Borrowed from `device`. @return Context pointer or NULL.

#### `lnv_gpu_device_is_lost`

```c
LNV_API bool lnv_gpu_device_is_lost(const LnvGpuDevice *device);
```

True after the backend reported device loss; every later operation returns LNV_ERR_DEVICE_LOST. @thread any-thread @ownership Borrows `device`. @return true if lost, false otherwise.

#### `lnv_gpu_device_generation`

```c
LNV_API uint64_t lnv_gpu_device_generation(const LnvGpuDevice *device);
```

Times the device was recovered; 0 for a device that never was. @thread any-thread @ownership Borrows `device`. @return Monotonic recovery generation.

#### `lnv_gpu_device_simulate_loss`

```c
LNV_API LnvResult lnv_gpu_device_simulate_loss(LnvGpuDevice *device);
```

Put the device into the lost state on purpose, as a driver reset would, to test recovery code.
@ownership Borrows `device`.
@return LNV_OK (also if it was lost already), LNV_ERR_PRECONDITION (a frame is open), LNV_ERR_WRONG_THREAD.
@thread owner thread

#### `lnv_gpu_device_recover`

```c
LNV_MUST_CHECK LNV_API LnvResult lnv_gpu_device_recover(LnvGpuDevice *device);
```

Recover a lost device that Lunivect created (lnv_gpu_device_create): release every native object,
create a new device with the original descriptor, then recreate every live object on it.
@ownership Borrows `device`.
@return LNV_OK; LNV_ERR_PRECONDITION (the device is not lost, a frame is open, or imported textures
        are still alive); LNV_ERR_UNSUPPORTED (an imported device: use lnv_gpu_device_lost and the
        backend's restore function, e.g. lnv_gpu_device_restore_d3d11); LNV_ERR_NOT_IMPLEMENTED (this
        backend cannot recover yet; see docs/status/feature-matrix.md); LNV_ERR_BUSY (asynchronous
        recovery or driver reset still in progress; retry later, RFC-0022 B-09); otherwise the error of
        the new device (e.g. LNV_ERR_DEVICE_LOST or LNV_ERR_UNSUPPORTED while the driver is still
        resetting): the device stays lost, nothing leaks, and the call can be repeated later.
@thread owner thread

#### `lnv_gpu_device_lost`

```c
LNV_API LnvResult lnv_gpu_device_lost(LnvGpuDevice *device);
```

Embedded mode (05-context §4.2): the host reports that its device is lost. Lunivect releases every
native object and its references to the host device now, so the host can tear the old device
down; descriptors are kept for the backend's restore function.
@ownership Borrows `device`.
@return LNV_OK (also if called again), LNV_ERR_PRECONDITION (a frame is open), LNV_ERR_WRONG_THREAD.
@thread owner thread

#### `lnv_gpu_wait_idle`

```c
LNV_API LnvResult lnv_gpu_wait_idle(LnvGpuDevice *device);
```

Block until all submitted work has completed. @thread owner thread @ownership Borrows `device`. @return LNV_OK or LNV_ERR_DEVICE_LOST.

```c
#define LNV_GPU_PIPELINE_CACHE_MAX (8u * 1024u * 1024u)
```

#### `lnv_gpu_device_pipeline_cache_save`

```c
LNV_API LnvResult lnv_gpu_device_pipeline_cache_save(LnvGpuDevice *device, void *buf, size_t cap, size_t *out_len);
```

What the driver has made of the pipelines of this device so far, to give to lnv_gpu_device_pipeline_cache_load at the next
start. Only this device with this driver can use it, and only the same version of Lunivect.
@param buf     can be NULL when `cap` is 0: then only `*out_len` is set.
@param out_len the bytes that are needed, also when `cap` is too small; at most LNV_GPU_PIPELINE_CACHE_MAX. It can grow
               between two calls while other pipelines are made.
@thread owner thread of the device
@ownership Copies into `buf`.
@return LNV_OK; LNV_ERR_LIMIT_EXCEEDED (`cap` is too small; nothing usable is in `buf`); LNV_ERR_UNSUPPORTED (no
        LNV_GPU_FEAT_PIPELINE_CACHE); LNV_ERR_DEVICE_LOST; LNV_ERR_OUT_OF_MEMORY; LNV_ERR_INVALID_ARGUMENT.

#### `lnv_gpu_device_pipeline_cache_load`

```c
LNV_API LnvResult lnv_gpu_device_pipeline_cache_load(LnvGpuDevice *device, const void *data, size_t size);
```

Give the device what lnv_gpu_device_pipeline_cache_save has written in an earlier run. Call it before the first pipeline.
Every failure leaves the device as it was: it makes its pipelines from the start, as without this call.
`data` is checked before the driver sees any of it: length, checksum, device and driver. That finds a damaged or an old
file. It does not find one that somebody has made on purpose: keep it where only the program can write.
@thread owner thread of the device
@ownership Copies `data`.
@return LNV_OK; LNV_ERR_INVALID_DATA (damaged, too long, or no such data); LNV_ERR_UNSUPPORTED (made by another device,
        driver or version of Lunivect, or no LNV_GPU_FEAT_PIPELINE_CACHE); LNV_ERR_PRECONDITION (the device has made a
        pipeline already); LNV_ERR_DEVICE_LOST; LNV_ERR_OUT_OF_MEMORY; LNV_ERR_INVALID_ARGUMENT.

### Frames

#### `LnvGpuFrameInfo`

```c
typedef struct LnvGpuFrameInfo {
    uint64_t frame;             /* number of the frame now being recorded; starts at 1 */
    uint64_t completed_frame;   /* every frame <= this has finished on the GPU */
} LnvGpuFrameInfo;
```

#### `lnv_gpu_begin_frame`

```c
LNV_MUST_CHECK LNV_API LnvResult lnv_gpu_begin_frame(LnvGpuDevice *device, LnvGpuFrameInfo *out_info);
```

Start a frame: waits until at most frames_in_flight - 1 earlier frames are still running,
releases resources whose last possible use has completed, and resets this frame's upload memory.
@thread owner thread
@ownership Borrows `device`; writes optional caller-owned `*out_info`.
@return LNV_OK, LNV_ERR_PRECONDITION (a frame is already open), LNV_ERR_DEVICE_LOST, LNV_ERR_WRONG_THREAD,
        LNV_ERR_BUSY (host-reported completion only: the frame frames_in_flight back has not been
        reported complete with lnv_gpu_frame_completed yet; nothing changed, try again later).

#### `lnv_gpu_end_frame`

```c
LNV_MUST_CHECK LNV_API LnvResult lnv_gpu_end_frame(LnvGpuDevice *device);
```

Finish the frame: the backend makes its completion observable (fence). Every acquired
command buffer must have been submitted.
@thread owner thread
@ownership Borrows `device`.
@return LNV_OK, LNV_ERR_PRECONDITION (no open frame, or unsubmitted command buffers, which
        are discarded), LNV_ERR_DEVICE_LOST.

#### `lnv_gpu_frame_completed`

```c
LNV_API void lnv_gpu_frame_completed(LnvGpuDevice *device, uint64_t frame);
```

Embedded mode with a host-owned queue (05-context-and-embedding.md §4.1): the host reports
that every frame <= `frame` has completed on the GPU. Values that go backwards, exceed the
last ended frame, or are reported off the owner thread are ignored.
@ownership Borrows `device`.
@return None.
@thread owner thread
@stability stable

#### `lnv_gpu_current_frame`

```c
LNV_API uint64_t lnv_gpu_current_frame(const LnvGpuDevice *device);
```

Number of the open frame (between lnv_gpu_begin_frame and lnv_gpu_end_frame), or 0 outside frames.
A module that reuses memory the GPU reads (an atlas, a ring) records this frame with each use and
reuses the memory once lnv_gpu_completed_frame has reached it (RFC-0009).
@ownership Borrows `device`.
@return The frame number, or 0 outside frames, for NULL, or off the owner thread.
@thread owner thread
@stability stable

#### `lnv_gpu_completed_frame`

```c
LNV_API uint64_t lnv_gpu_completed_frame(LnvGpuDevice *device);
```

Highest frame known to have finished on the GPU: every frame <= it has completed. Polls the
backend (devices Lunivect created) or returns what the host reported with lnv_gpu_frame_completed
(imported devices); never waits. After a device loss, every ended frame counts as completed.
@ownership Borrows `device`.
@return The frame number; 0 for NULL or off the owner thread (that is, "nothing known complete").
@thread owner thread
@stability stable

#### `LnvGpuTransient`

```c
typedef struct LnvGpuTransient {
    LnvGpuBuffer buffer;   /* usable as vertex, index or uniform source in this frame's commands */
    uint64_t offset;
    void *data;            /* CPU pointer to `size` writable bytes */
} LnvGpuTransient;
```

Per-frame upload memory: valid until the frame completes; write it before submitting.

#### `lnv_gpu_frame_alloc`

```c
LNV_API LnvResult lnv_gpu_frame_alloc(LnvGpuDevice *device, uint64_t size, uint32_t align, LnvGpuTransient *out);
```

Allocate `size` bytes of per-frame upload memory, aligned to `align` (power of two <= 256;
0 = 16). Must be called inside a frame. The memory is reused once the frame completes.
@thread owner thread
@ownership Writes `*out`; `out->data` is owned by the device's per-frame upload ring until frame completion.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION (no open frame),
        LNV_ERR_OUT_OF_MEMORY, LNV_ERR_LIMIT_EXCEEDED (size > 256 MiB), LNV_ERR_DEVICE_LOST.

### Buffers

#### `LnvGpuBufferUsage`

```c
typedef uint32_t LnvGpuBufferUsage;
```

UNIFORM cannot be combined with VERTEX or INDEX (D3D11 binds constant buffers separately).
Note (RFC-0022 B-08): combining VERTEX | INDEX on a single buffer is supported on all 1.0
native backends; a future WebGL 2.0 backend (post-1.0) may incur extra copies or return
LNV_ERR_UNSUPPORTED (LnvGpuTransient multi-use semantics remain guaranteed by the backend).

```c
#define LNV_GPU_BUFFER_VERTEX 0x01u
#define LNV_GPU_BUFFER_INDEX 0x02u
#define LNV_GPU_BUFFER_UNIFORM 0x04u
#define LNV_GPU_BUFFER_COPY_SRC 0x08u
#define LNV_GPU_BUFFER_COPY_DST 0x10u
#define LNV_GPU_BUFFER_STORAGE 0x20u    /* RFC-0022: raw byte-address buffer (needs STORAGE_BUFFERS; 4-byte multiple size; incompatible with UNIFORM) */
#define LNV_GPU_BUFFER_INDIRECT 0x40u   /* RFC-0022: indirect draw/dispatch args (needs INDIRECT_DRAW; incompatible with UNIFORM) */
```

#### `LnvGpuMemory`

```c
typedef uint32_t LnvGpuMemory;
```

```c
#define LNV_GPU_MEMORY_GPU 0u        /* device-local; filled by initial data, updates and copies */
#define LNV_GPU_MEMORY_UPLOAD 1u     /* reserved for per-frame upload memory (lnv_gpu_frame_alloc) */
#define LNV_GPU_MEMORY_READBACK 2u   /* copy destination read on the CPU (lnv_gpu_buffer_read) */
```

#### `LnvGpuBufferDesc`

```c
typedef struct LnvGpuBufferDesc {
    uint32_t size;                /* = sizeof(LnvGpuBufferDesc) */
    uint64_t byte_size;
    LnvGpuBufferUsage usage;
    LnvGpuMemory memory;
    const char *debug_name;       /* optional, copied */
} LnvGpuBufferDesc;
```

#### `lnv_gpu_buffer_desc_default`

```c
LNV_INLINE LnvGpuBufferDesc lnv_gpu_buffer_desc_default(void)
;
```

#### `lnv_gpu_buffer_create`

```c
LNV_MUST_CHECK LNV_API LnvResult lnv_gpu_buffer_create(LnvGpuDevice *device, const LnvGpuBufferDesc *desc, const void *initial_data,
                                                       LnvGpuBuffer *out_buffer);
```

@param initial_data NULL or `byte_size` bytes (GPU memory only).
@thread owner thread
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT (with a message naming the rule), LNV_ERR_NOT_IMPLEMENTED,
        LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_OUT_OF_MEMORY, LNV_ERR_DEVICE_LOST, LNV_ERR_WRONG_THREAD.
@ownership Destroy with lnv_gpu_buffer_destroy.

#### `lnv_gpu_buffer_destroy`

```c
LNV_API void lnv_gpu_buffer_destroy(LnvGpuDevice *device, LnvGpuBuffer buffer);
```

Invalidate the handle now; the GPU object is released after its last possible use. Accepts stale/null handles. @thread owner thread @ownership Releases `buffer`. @return None.

#### `lnv_gpu_buffer_update`

```c
LNV_API LnvResult lnv_gpu_buffer_update(LnvGpuDevice *device, LnvGpuBuffer buffer, uint64_t offset, const void *data,
                                        uint64_t size);
```

Write `size` bytes at `offset` (both multiples of 4). Needs COPY_DST usage and an open frame.
The data is copied now; the GPU write happens at the start of the next lnv_gpu_submit, before
that command buffer's commands.
@thread owner thread
@ownership Copies bytes from `data`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, LNV_ERR_PRECONDITION, LNV_ERR_OUT_OF_MEMORY,
        LNV_ERR_DEVICE_LOST.

#### `lnv_gpu_buffer_read`

```c
LNV_API LnvResult lnv_gpu_buffer_read(LnvGpuDevice *device, LnvGpuBuffer buffer, uint64_t offset, void *dst,
                                      uint64_t size);
```

Read from a READBACK buffer. The frame that last wrote it must have completed.
@thread owner thread
@ownership Writes caller-owned `dst`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, LNV_ERR_BUSY (the GPU write has not
        completed yet: try after a later begin_frame or lnv_gpu_wait_idle), LNV_ERR_DEVICE_LOST.

#### `lnv_gpu_buffer_desc`

```c
LNV_API LnvResult lnv_gpu_buffer_desc(const LnvGpuDevice *device, LnvGpuBuffer buffer, LnvGpuBufferDesc *out_desc);
```

Copy of the creation descriptor (debug_name points to the stored copy).
@ownership Borrows `device`; writes caller-owned `*out_desc` (`debug_name` borrowed from buffer).
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, LNV_ERR_WRONG_THREAD.
@thread owner thread
@stability stable

### Textures

#### `LnvGpuTextureUsage`

```c
typedef uint32_t LnvGpuTextureUsage;
```

```c
#define LNV_GPU_TEXTURE_SAMPLED 0x01u
#define LNV_GPU_TEXTURE_RENDER_TARGET 0x02u
#define LNV_GPU_TEXTURE_COPY_SRC 0x04u
#define LNV_GPU_TEXTURE_COPY_DST 0x08u
#define LNV_GPU_TEXTURE_STORAGE 0x10u        /* RFC-0022: 1.0 write-only storage texture (needs STORAGE_TEXTURES + FORMAT_FEATURE_STORAGE; 2D/2D_ARRAY, 1x) */
#define LNV_GPU_TEXTURE_DEPTH_STENCIL 0x20u  /* depth/stencil attachment (RFC-0022); may combine with SAMPLED */
```

#### `LnvGpuTextureDimension`

```c
typedef uint32_t LnvGpuTextureDimension;
```

```c
#define LNV_GPU_TEXTURE_DIMENSION_2D 0u
#define LNV_GPU_TEXTURE_DIMENSION_2D_ARRAY 1u
#define LNV_GPU_TEXTURE_DIMENSION_CUBE 2u       /* width == height; array_layers 0 or 6 (+X,-X,+Y,-Y,+Z,-Z) (RFC-0022) */
#define LNV_GPU_TEXTURE_DIMENSION_CUBE_ARRAY 3u /* width == height; array_layers = 6*N; needs TEXTURE_CUBE_ARRAY (RFC-0022) */
```

#### `LnvGpuTextureDesc`

```c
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
```

#### `lnv_gpu_texture_desc_default`

```c
LNV_INLINE LnvGpuTextureDesc lnv_gpu_texture_desc_default(void)
;
```

#### `LnvGpuTextureData`

```c
typedef struct LnvGpuTextureData {
    const void *data;
    uint32_t row_pitch;
} LnvGpuTextureData;
```

Initial content of mip 0: rows of width * bytes_per_pixel bytes, `row_pitch` apart.
For 2D_ARRAY textures, `initial` points to `array_layers` entries (mip 0 of layers 0..array_layers-1).

#### `LnvGpuTextureRegion`

```c
typedef struct LnvGpuTextureRegion {
    uint32_t mip;
    uint32_t x, y;
    uint32_t width, height;   /* 0, 0 = the whole mip level */
    uint32_t layer;           /* RFC-0005: array layer; 0 for 2D textures */
} LnvGpuTextureRegion;
```

#### `lnv_gpu_texture_create`

```c
LNV_MUST_CHECK LNV_API LnvResult lnv_gpu_texture_create(LnvGpuDevice *device, const LnvGpuTextureDesc *desc,
                                                        const LnvGpuTextureData *initial, LnvGpuTexture *out_texture);
```

@thread owner thread @return like lnv_gpu_buffer_create. @ownership Destroy with lnv_gpu_texture_destroy.

#### `lnv_gpu_texture_destroy`

```c
LNV_API void lnv_gpu_texture_destroy(LnvGpuDevice *device, LnvGpuTexture texture);
```

Invalidate the handle now; the GPU object is released after its last possible use. Accepts stale/null handles. @thread owner thread @ownership Releases `texture`. @return None.

#### `lnv_gpu_texture_update`

```c
LNV_API LnvResult lnv_gpu_texture_update(LnvGpuDevice *device, LnvGpuTexture texture, const LnvGpuTextureRegion *region,
                                         const void *data, uint32_t row_pitch);
```

Write a region (needs COPY_DST usage and an open frame). Rows of the source are `row_pitch`
bytes apart. Applied at the start of the next lnv_gpu_submit, like lnv_gpu_buffer_update.
@thread owner thread
@ownership Copies bytes from `data`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, LNV_ERR_PRECONDITION, LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_DEVICE_LOST.

#### `lnv_gpu_texture_desc`

```c
LNV_API LnvResult lnv_gpu_texture_desc(const LnvGpuDevice *device, LnvGpuTexture texture, LnvGpuTextureDesc *out_desc);
```

Copy of the creation descriptor (debug_name points to the stored copy).
@ownership Borrows `device`; writes caller-owned `*out_desc` (`debug_name` borrowed from texture).
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, LNV_ERR_WRONG_THREAD.
@thread owner thread
@stability stable

#### `LnvGpuEncoding`

```c
typedef uint32_t LnvGpuEncoding;
```

How colours are stored in a texture that Render2D or Render3D draws into (RFC-0055). @stability experimental

```c
#define LNV_GPU_ENCODING_FROM_FORMAT   0u /* default: linear in _SRGB formats and RGBA16_FLOAT, with the curve of sRGB in the others */
#define LNV_GPU_ENCODING_EXTENDED_SRGB 1u /* RGBA16_FLOAT only: with the curve of sRGB; less than 0 (colours that sRGB does not have) and
```

#### `LnvGpuColorSpace`

```c
typedef uint32_t LnvGpuColorSpace;
```

How the values that a screen is given are to be understood (RFC-0055). @stability experimental

```c
#define LNV_GPU_COLOR_SPACE_SRGB         0u /* default */
#define LNV_GPU_COLOR_SPACE_DISPLAY_P3   1u /* the primaries of P3, the curve of sRGB; BGRA8_UNORM or RGBA8_UNORM */
#define LNV_GPU_COLOR_SPACE_SCRGB_LINEAR 2u /* the primaries of sRGB, linear, less than 0 and more than 1 allowed; RGBA16_FLOAT */
```

### YUV video frames (RFC-0019, @stability experimental)

#### `LnvYuvPixelLayout`

```c
typedef uint32_t LnvYuvPixelLayout;
```

```c
#define LNV_YUV_LAYOUT_NONE      0u
#define LNV_YUV_LAYOUT_NV12      1u /* 2 planes: Y (R8_UNORM), UV interleaved (RG8_UNORM, 1/2 x 1/2) */
#define LNV_YUV_LAYOUT_P010      2u /* 2 planes: Y (R16_UNORM, top 10 bits), UV (RG16_UNORM, top 10 bits, 1/2 x 1/2) */
#define LNV_YUV_LAYOUT_I420      3u /* 3 planes: Y, U, V (R8_UNORM; U/V 1/2 x 1/2) */
#define LNV_YUV_LAYOUT_I420_10LE 4u /* 3 planes: Y, U, V (R16_UNORM, low 10 bits [0..1023], e.g. dav1d 10-bit) */
#define LNV_YUV_LAYOUT_I422      5u /* 3 planes: Y, U, V (R8_UNORM; U/V 1/2 x 1) */
#define LNV_YUV_LAYOUT_I444      6u /* 3 planes: Y, U, V (R8_UNORM; U/V 1 x 1) */
#define LNV_YUV_LAYOUT_RGBA8     7u /* 1 plane: RGBA8_UNORM / BGRA8_UNORM passthrough */
```

#### `LnvColorMatrix`

```c
typedef uint32_t LnvColorMatrix;
```

```c
#define LNV_COLOR_MATRIX_UNKNOWN    0u /* inferred: PQ or HLG -> BT2020_NCL; >= 720p (w>=1280 || h>=720) -> BT709, else BT601 */
#define LNV_COLOR_MATRIX_BT601      1u /* ITU-R BT.601 (SD) */
#define LNV_COLOR_MATRIX_BT709      2u /* ITU-R BT.709 (HD) */
#define LNV_COLOR_MATRIX_BT2020_NCL 3u /* ITU-R BT.2020 non-constant luminance */
```

#### `LnvColorRange`

```c
typedef uint32_t LnvColorRange;
```

```c
#define LNV_COLOR_RANGE_UNKNOWN 0u /* inferred -> LIMITED */
#define LNV_COLOR_RANGE_LIMITED 1u /* studio/video swing: Y [16..235], C [16..240] (8-bit); scaled for 10-bit */
#define LNV_COLOR_RANGE_FULL    2u /* PC/full swing: [0..255] / [0..1023] */
```

#### `LnvColorTransfer`

```c
typedef uint32_t LnvColorTransfer;
```

```c
#define LNV_COLOR_TRANSFER_UNKNOWN  0u /* inferred -> SDR_SRGB */
#define LNV_COLOR_TRANSFER_SDR_SRGB 1u /* BT.709 / sRGB / BT.1886 SDR */
#define LNV_COLOR_TRANSFER_PQ       2u /* SMPTE ST 2084 (HDR10): light in cd/m2, mapped to what the target can show */
#define LNV_COLOR_TRANSFER_HLG      3u /* ARIB STD-B67, as on a display with 1000 cd/m2; mapped like PQ */
```

#### `LnvYuvColorSpace`

```c
typedef struct LnvYuvColorSpace {
    LnvColorMatrix   matrix;
    LnvColorRange    range;
    LnvColorTransfer transfer;
    bool             matrix_inferred; /* true when stream lacked VUI/colr metadata (03-media.md §6) */
    bool             range_inferred;
} LnvYuvColorSpace;
```

#### `LnvColorPrimaries`

```c
typedef uint32_t LnvColorPrimaries;
```

```c
#define LNV_COLOR_PRIMARIES_UNKNOWN 0u /* inferred: BT2020 with PQ or HLG, else BT709 */
#define LNV_COLOR_PRIMARIES_BT709   1u /* those of sRGB */
#define LNV_COLOR_PRIMARIES_BT2020  2u
#define LNV_COLOR_PRIMARIES_P3_D65  3u /* Display P3 */
```

#### `LnvHdrMetadata`

```c
typedef struct LnvHdrMetadata {
    float mastering_max_nits;          /* of the display on which it was made (SMPTE ST 2086), cd/m2; 0 = not known */
    float max_content_nits;            /* of its brightest pixel (MaxCLL), cd/m2; 0 = not known */
} LnvHdrMetadata;
```

How bright an HDR video is meant to be, as its file says. All 0: nothing is known, and 1000 cd/m2 is assumed.
 @stability experimental

#### `LnvGpuYuvFrame`

```c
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
```

Shared POD descriptor of a multi-plane YUV (or single-plane RGBA) video frame residing in
LnvGpuTexture handles (RFC-0019 §2.1).
@stability experimental

#### `lnv_gpu_yuv_frame_default`

```c
LNV_INLINE LnvGpuYuvFrame lnv_gpu_yuv_frame_default(void)
;
```

@thread any-thread @ownership None. @return A zeroed LnvGpuYuvFrame with `size` set. @stability experimental

### Samplers

#### `LnvGpuFilter`

```c
typedef uint32_t LnvGpuFilter;
```

```c
#define LNV_GPU_FILTER_NEAREST 0u
#define LNV_GPU_FILTER_LINEAR 1u
```

#### `LnvGpuAddressMode`

```c
typedef uint32_t LnvGpuAddressMode;
```

```c
#define LNV_GPU_ADDRESS_CLAMP_TO_EDGE 0u
#define LNV_GPU_ADDRESS_REPEAT 1u
#define LNV_GPU_ADDRESS_MIRROR_REPEAT 2u
```

#### `LnvGpuCompareOp`

```c
typedef uint32_t LnvGpuCompareOp;
```

```c
#define LNV_GPU_COMPARE_NONE          0u /* sampler: comparison disabled; depth_test: defaults to LESS */
#define LNV_GPU_COMPARE_NEVER         1u
#define LNV_GPU_COMPARE_LESS          2u
#define LNV_GPU_COMPARE_EQUAL         3u
#define LNV_GPU_COMPARE_LESS_EQUAL    4u
#define LNV_GPU_COMPARE_GREATER       5u
#define LNV_GPU_COMPARE_NOT_EQUAL     6u
#define LNV_GPU_COMPARE_GREATER_EQUAL 7u
#define LNV_GPU_COMPARE_ALWAYS        8u
```

#### `LnvGpuSamplerDesc`

```c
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
```

#### `lnv_gpu_sampler_desc_default`

```c
LNV_INLINE LnvGpuSamplerDesc lnv_gpu_sampler_desc_default(void)
;
```

#### `lnv_gpu_sampler_create`

```c
LNV_MUST_CHECK LNV_API LnvResult lnv_gpu_sampler_create(LnvGpuDevice *device, const LnvGpuSamplerDesc *desc, LnvGpuSampler *out_sampler);
```

Create a sampler object. @thread owner thread @ownership Caller owns `*out_sampler`; destroy with `lnv_gpu_sampler_destroy`. @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_OUT_OF_MEMORY, LNV_ERR_DEVICE_LOST, or LNV_ERR_WRONG_THREAD.

#### `lnv_gpu_sampler_destroy`

```c
LNV_API void lnv_gpu_sampler_destroy(LnvGpuDevice *device, LnvGpuSampler sampler);
```

Invalidate the handle now; released after last possible GPU use. @thread owner thread @ownership Releases `sampler`. @return None.

### Shaders

#### `LnvGpuShaderStage`

```c
typedef uint32_t LnvGpuShaderStage;
```

```c
#define LNV_GPU_STAGE_VERTEX 0x1u
#define LNV_GPU_STAGE_FRAGMENT 0x2u
#define LNV_GPU_STAGE_COMPUTE 0x4u
```

#### `LnvGpuBindingKind`

```c
typedef uint32_t LnvGpuBindingKind;
```

```c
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
```

```c
#define LNV_GPU_MAX_UNIFORM_SLOTS 14u    /* API ceiling (D3D11 b0..b13); runtime limit is LnvGpuCaps::max_uniform_blocks_per_stage */
#define LNV_GPU_MAX_TEXTURE_SLOTS 64u    /* API ceiling; runtime limit is LnvGpuCaps::max_sampled_textures_per_stage */
#define LNV_GPU_MAX_SAMPLER_SLOTS 16u    /* API ceiling (D3D11 s0..s15); runtime limit is LnvGpuCaps::max_samplers_per_stage */
#define LNV_GPU_MAX_STORAGE_SLOTS 8u     /* API ceiling (D3D11 FL 11_0 CS UAV u0..u7); runtime limit is LnvGpuCaps::max_storage_*_per_stage */
```

Flat per-kind API declaration ceilings (runtime limits are bounded by LnvGpuCaps, RFC-0022 B-05).

#### `LnvGpuShaderFlags`

```c
typedef uint32_t LnvGpuShaderFlags;
```

```c
#define LNV_GPU_SHADER_FLAG_STORAGE_TEXTURES_WRITE_ONLY 0x1u /* RFC-0022 Rev-OQ-3: shaderc verified all STORAGE_TEXTURE[_ARRAY] bindings are write-only */
```

#### `LnvGpuBindingDecl`

```c
typedef struct LnvGpuBindingDecl {
    uint32_t group;               /* < LNV_GPU_MAX_BIND_GROUPS; 0 = per frame, 1 = per batch, 2 = per object */
    uint32_t binding;             /* < LNV_GPU_MAX_BINDINGS_PER_GROUP */
    LnvGpuBindingKind kind;
    uint32_t min_size;            /* uniform buffers: bytes the shader reads; 0 = unchecked */
    uint32_t slot;                /* < LNV_GPU_MAX_{UNIFORM,TEXTURE,SAMPLER,STORAGE}_SLOTS for its register class */
} LnvGpuBindingDecl;
```

One resource a shader uses, from shader reflection (generated by shaderc).
`group`/`binding` address it in bind groups (Vulkan descriptor set/binding). `slot` is the
flat per-kind index the compiled shader uses on backends without binding groups: the D3D11
register (b# uniform buffers, t# textures and read-only storage buffers, s# samplers, u#
read-write storage buffers and storage textures) or the Metal argument index. Slots of the
same register class must be unique within a shader; each stage has separate slots.

#### `LnvGpuShaderDesc`

```c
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
```

#### `lnv_gpu_shader_desc_default`

```c
LNV_INLINE LnvGpuShaderDesc lnv_gpu_shader_desc_default(void)
;
```

#### `lnv_gpu_shader_create`

```c
LNV_MUST_CHECK LNV_API LnvResult lnv_gpu_shader_create(LnvGpuDevice *device, const LnvGpuShaderDesc *desc, LnvGpuShader *out_shader);
```

Create a shader object from compiled bytecode/source. @thread owner thread @ownership Caller owns `*out_shader`; destroy with `lnv_gpu_shader_destroy`. @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_UNSUPPORTED, LNV_ERR_OUT_OF_MEMORY, LNV_ERR_DEVICE_LOST, or LNV_ERR_WRONG_THREAD.

#### `lnv_gpu_shader_destroy`

```c
LNV_API void lnv_gpu_shader_destroy(LnvGpuDevice *device, LnvGpuShader shader);
```

Invalidate the handle now; released after last possible GPU use. @thread owner thread @ownership Releases `shader`. @return None.

### Pipelines

#### `LnvGpuVertexFormat`

```c
typedef uint32_t LnvGpuVertexFormat;
```

```c
#define LNV_GPU_VERTEX_FLOAT 1u
#define LNV_GPU_VERTEX_FLOAT2 2u
#define LNV_GPU_VERTEX_FLOAT3 3u
#define LNV_GPU_VERTEX_FLOAT4 4u
#define LNV_GPU_VERTEX_UNORM8X4 5u
#define LNV_GPU_VERTEX_UINT8X4 6u
#define LNV_GPU_VERTEX_UNORM16X2 7u
#define LNV_GPU_VERTEX_UINT32 8u
```

#### `lnv_gpu_vertex_format_size`

```c
LNV_API uint32_t lnv_gpu_vertex_format_size(LnvGpuVertexFormat format);
```

Size in bytes of a vertex format; 0 if unknown. @thread any-thread @ownership None. @return Byte size or 0.

#### `LnvGpuVertexStep`

```c
typedef uint32_t LnvGpuVertexStep;
```

```c
#define LNV_GPU_STEP_VERTEX 0u
#define LNV_GPU_STEP_INSTANCE 1u
```

#### `LnvGpuVertexBufferLayout`

```c
typedef struct LnvGpuVertexBufferLayout {
    uint32_t stride;              /* multiple of 4, <= LNV_GPU_MAX_VERTEX_STRIDE */
    LnvGpuVertexStep step;
} LnvGpuVertexBufferLayout;
```

#### `LnvGpuVertexAttribute`

```c
typedef struct LnvGpuVertexAttribute {
    uint32_t location;            /* shader input location, < 16, unique */
    LnvGpuVertexFormat format;
    uint32_t offset;              /* within the vertex, multiple of 4 */
    uint32_t buffer;              /* index into vertex_buffers */
} LnvGpuVertexAttribute;
```

#### `LnvGpuTopology`

```c
typedef uint32_t LnvGpuTopology;
```

```c
#define LNV_GPU_TOPOLOGY_TRIANGLE_LIST 0u
#define LNV_GPU_TOPOLOGY_TRIANGLE_STRIP 1u
#define LNV_GPU_TOPOLOGY_LINE_LIST 2u
#define LNV_GPU_TOPOLOGY_LINE_STRIP 3u
#define LNV_GPU_TOPOLOGY_POINT_LIST 4u
```

#### `LnvGpuCullMode`

```c
typedef uint32_t LnvGpuCullMode;
```

```c
#define LNV_GPU_CULL_NONE 0u
#define LNV_GPU_CULL_FRONT 1u
#define LNV_GPU_CULL_BACK 2u
```

#### `LnvGpuFrontFace`

```c
typedef uint32_t LnvGpuFrontFace;
```

```c
#define LNV_GPU_FRONT_CCW 0u
#define LNV_GPU_FRONT_CW 1u
```

#### `LnvGpuBlendFactor`

```c
typedef uint32_t LnvGpuBlendFactor;
```

```c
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
```

#### `LnvGpuBlendOp`

```c
typedef uint32_t LnvGpuBlendOp;
```

```c
#define LNV_GPU_BLEND_OP_ADD 0u
#define LNV_GPU_BLEND_OP_SUBTRACT 1u
#define LNV_GPU_BLEND_OP_REVERSE_SUBTRACT 2u
#define LNV_GPU_BLEND_OP_MIN 3u
#define LNV_GPU_BLEND_OP_MAX 4u
```

#### `LnvGpuBlendState`

```c
typedef struct LnvGpuBlendState {
    bool enabled;                 /* needs a blendable target format */
    LnvGpuBlendFactor src_color, dst_color;
    LnvGpuBlendOp color_op;
    LnvGpuBlendFactor src_alpha, dst_alpha;
    LnvGpuBlendOp alpha_op;
} LnvGpuBlendState;
```

```c
#define LNV_GPU_WRITE_R 0x1u
#define LNV_GPU_WRITE_G 0x2u
#define LNV_GPU_WRITE_B 0x4u
#define LNV_GPU_WRITE_A 0x8u
#define LNV_GPU_WRITE_NONE 0x10u
```

Color write mask: 0 = all channels (the zero default), LNV_GPU_WRITE_NONE disables writes.

#### `LnvGpuColorTarget`

```c
typedef struct LnvGpuColorTarget {
    LnvGpuFormat format;
    LnvGpuBlendState blend;
    uint32_t write_mask;
} LnvGpuColorTarget;
```

#### `LnvGpuStencilOp`

```c
typedef uint32_t LnvGpuStencilOp;
```

```c
#define LNV_GPU_STENCIL_KEEP       0u
#define LNV_GPU_STENCIL_ZERO       1u
#define LNV_GPU_STENCIL_REPLACE    2u
#define LNV_GPU_STENCIL_INCR_CLAMP 3u
#define LNV_GPU_STENCIL_DECR_CLAMP 4u
#define LNV_GPU_STENCIL_INVERT     5u
#define LNV_GPU_STENCIL_INCR_WRAP  6u
#define LNV_GPU_STENCIL_DECR_WRAP  7u
```

#### `LnvGpuStencilFaceState`

```c
typedef struct LnvGpuStencilFaceState {
    LnvGpuCompareOp compare;      /* 0 = ALWAYS */
    LnvGpuStencilOp fail_op;
    LnvGpuStencilOp depth_fail_op;
    LnvGpuStencilOp pass_op;
} LnvGpuStencilFaceState;
```

#### `LnvGpuDepthStencilState`

```c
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
```

#### `LnvGpuPipelineDesc`

```c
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
```

#### `lnv_gpu_pipeline_desc_default`

```c
LNV_INLINE LnvGpuPipelineDesc lnv_gpu_pipeline_desc_default(void)
;
```

#### `lnv_gpu_pipeline_create`

```c
LNV_MUST_CHECK LNV_API LnvResult lnv_gpu_pipeline_create(LnvGpuDevice *device, const LnvGpuPipelineDesc *desc,
                                                         LnvGpuPipeline *out_pipeline);
```

Create a graphics pipeline. The bindings of both shaders are merged into the pipeline layout;
the same (group, binding) declared with different kinds is an error. The shaders may be
destroyed afterwards.
@thread owner thread
@ownership Caller owns `*out_pipeline`; destroy with `lnv_gpu_pipeline_destroy`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, LNV_ERR_UNSUPPORTED, LNV_ERR_OUT_OF_MEMORY, LNV_ERR_DEVICE_LOST, or LNV_ERR_WRONG_THREAD.

#### `lnv_gpu_pipeline_destroy`

```c
LNV_API void lnv_gpu_pipeline_destroy(LnvGpuDevice *device, LnvGpuPipeline pipeline);
```

Invalidate the handle now; released after last possible GPU use. @thread owner thread @ownership Releases `pipeline`. @return None.

#### `LnvGpuComputePipelineDesc`

```c
typedef struct LnvGpuComputePipelineDesc {
    uint32_t size;                /* = sizeof(LnvGpuComputePipelineDesc) */
    LnvGpuShader compute_shader;  /* stage == LNV_GPU_STAGE_COMPUTE */
    const char *debug_name;
} LnvGpuComputePipelineDesc;
```

#### `lnv_gpu_compute_pipeline_desc_default`

```c
LNV_INLINE LnvGpuComputePipelineDesc lnv_gpu_compute_pipeline_desc_default(void)
;
```

#### `lnv_gpu_compute_pipeline_create`

```c
LNV_MUST_CHECK LNV_API LnvResult lnv_gpu_compute_pipeline_create(LnvGpuDevice *device,
                                                                 const LnvGpuComputePipelineDesc *desc,
                                                                 LnvGpuComputePipeline *out_pipeline);
```

Create a compute pipeline (RFC-0022). The shader handle may be destroyed afterwards.
Requires LNV_GPU_FEATURE_COMPUTE; shaders declaring STORAGE_TEXTURE[_ARRAY] must carry
LNV_GPU_SHADER_FLAG_STORAGE_TEXTURES_WRITE_ONLY (enforced in both lnv_gpu_shader_create and
lnv_gpu_compute_pipeline_create; otherwise LNV_ERR_UNSUPPORTED).
@return LNV_OK, LNV_ERR_UNSUPPORTED, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE,
        LNV_ERR_OUT_OF_MEMORY, LNV_ERR_DEVICE_LOST, LNV_ERR_WRONG_THREAD.
@ownership Caller owns the handle; destroy with lnv_gpu_compute_pipeline_destroy.
@thread owner thread
@stability stable

#### `lnv_gpu_compute_pipeline_destroy`

```c
LNV_API void lnv_gpu_compute_pipeline_destroy(LnvGpuDevice *device, LnvGpuComputePipeline pipeline);
```

Invalidate the compute pipeline handle now; native object released after last possible GPU use (RFC-0022).
Accepts stale/null handles.
@return void.
@ownership Releases the handle.
@thread owner thread
@stability stable

### Swapchains

#### `LnvGpuAlphaMode`

```c
typedef uint32_t LnvGpuAlphaMode;
```

Swapchain alpha composition mode (RFC-0030 §2). @stability experimental

```c
#define LNV_GPU_ALPHA_OPAQUE        0u /* default: preserves existing opaque behavior */
#define LNV_GPU_ALPHA_PREMULTIPLIED 1u /* transparent window backing (RGB premultiplied by A) */
```

#### `LnvGpuSwapchainDesc`

```c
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
```

#### `lnv_gpu_swapchain_desc_default`

```c
LNV_INLINE LnvGpuSwapchainDesc lnv_gpu_swapchain_desc_default(void)
;
```

#### `lnv_gpu_swapchain_create`

```c
LNV_MUST_CHECK LNV_API LnvResult lnv_gpu_swapchain_create(LnvGpuDevice *device, const LnvGpuSwapchainDesc *desc,
                                                          LnvGpuSwapchain **out_swapchain);
```

Create a swapchain targeting `desc->surface`. For `LNV_GPU_ALPHA_PREMULTIPLIED` on Windows, DirectComposition hosts the swapchain and `LNV_GPU_PRESENT_IMMEDIATE` presents tear-free (no `DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING`). @thread owner thread @ownership Caller owns `*out_swapchain`; destroy with `lnv_gpu_swapchain_destroy` before `device` and the native surface. @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION, LNV_ERR_BUSY, LNV_ERR_UNSUPPORTED, LNV_ERR_OUT_OF_MEMORY, LNV_ERR_IO, LNV_ERR_DEVICE_LOST, or LNV_ERR_WRONG_THREAD.

#### `lnv_gpu_swapchain_destroy`

```c
LNV_API void lnv_gpu_swapchain_destroy(LnvGpuSwapchain *swapchain);
```

Accepts NULL. Must not be called between acquire and present in the same frame. macOS: if the window is closed next, hide it first (`lnv_platform_window_hide`, `-[NSWindow orderOut:]`), or the system keeps its last picture in memory; `lnv_window_destroy` does. @thread owner thread @ownership Consumes `swapchain`. @return None.

#### `lnv_gpu_swapchain_format`

```c
LNV_API LnvGpuFormat lnv_gpu_swapchain_format(const LnvGpuSwapchain *swapchain);
```

Return the concrete pixel format chosen for `swapchain` (RFC-0022 B-02).
Useful when LnvGpuSwapchainDesc::format was LNV_GPU_FORMAT_UNDEFINED (0).
@return A concrete LnvGpuFormat, or LNV_GPU_FORMAT_UNDEFINED if `swapchain` is NULL.
@ownership Borrows `swapchain`.
@thread any-thread
@stability stable

#### `lnv_gpu_swapchain_resize`

```c
LNV_API LnvResult lnv_gpu_swapchain_resize(LnvGpuSwapchain *swapchain, uint32_t width, uint32_t height);
```

Resize outside a frame (e.g. after a window resize). 0 x 0 marks the surface as not presentable. @thread owner thread @ownership Borrows `swapchain`. @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION, LNV_ERR_DEVICE_LOST, LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_WRONG_THREAD.

#### `lnv_gpu_surface_color_spaces`

```c
LNV_API uint32_t lnv_gpu_surface_color_spaces(LnvGpuDevice *device, const LnvNativeSurface *surface);
```

The colour spaces that a swapchain on `surface` can have now (RFC-0055). It can change when the window moves to another display
or the user changes the settings of the display; whether the display really shows more than sRGB is for the system to say
(lnv_platform_window_display_color).
@return Bits (1u << LNV_GPU_COLOR_SPACE_...); that of LNV_GPU_COLOR_SPACE_SRGB is always set.
@ownership Borrows `device` and `surface`.
@thread owner thread
@stability experimental

#### `lnv_gpu_swapchain_set_color_space`

```c
LNV_API LnvResult lnv_gpu_swapchain_set_color_space(LnvGpuSwapchain *swapchain, LnvGpuFormat format,
                                                    LnvGpuColorSpace color_space);
```

Change the format and the colour space of `swapchain` outside a frame (RFC-0055). Size, present mode and alpha mode stay, and the
window does not flash as it would with a new swapchain. After an error the swapchain is as it was.
@param format 0 = the one that fits: RGBA16_FLOAT for LNV_GPU_COLOR_SPACE_SCRGB_LINEAR, else the 8-bit format that the surface
              prefers; if `color_space` is what the swapchain has already, the format stays, too.
@ownership Borrows `swapchain`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT (unknown colour space, or `format` does not go with it), LNV_ERR_UNSUPPORTED (the surface
        does not have it now), LNV_ERR_PRECONDITION (inside a frame), LNV_ERR_DEVICE_LOST, LNV_ERR_OUT_OF_MEMORY, LNV_ERR_IO, or
        LNV_ERR_WRONG_THREAD.
@thread owner thread
@stability experimental

#### `lnv_gpu_swapchain_wait`

```c
LNV_API LnvResult lnv_gpu_swapchain_wait(LnvGpuSwapchain *swapchain, int64_t timeout_ns);
```

Frame pacing (09-frame-scheduling §2, RFC-0003): wait until the swapchain can take another frame,
so that input can be sampled after the wait instead of before it. Uses the DXGI frame-latency
waitable object (D3D11), VK_KHR_present_wait (Vulkan, where the device has it), what the drawables say (Metal), or the times that
Android tells of the frames before (VK_GOOGLE_display_timing, EGL_ANDROID_get_frame_timestamps: as few of them wait for the
display as possible without a refresh being missed). The next lnv_gpu_swapchain_acquire then does not wait again. Without such a signal, or for a 0 x 0
swapchain, it returns LNV_OK at once (acquire and present still block as the driver requires).
@param timeout_ns < 0 = no limit.
@ownership Borrows `swapchain`.
@return LNV_OK, LNV_ERR_TIMEOUT, LNV_ERR_PRECONDITION (inside a frame), LNV_ERR_DEVICE_LOST, LNV_ERR_WRONG_THREAD.
@thread owner thread

#### `lnv_gpu_swapchain_acquire`

```c
LNV_MUST_CHECK LNV_API LnvResult lnv_gpu_swapchain_acquire(LnvGpuSwapchain *swapchain, LnvGpuTexture *out_texture);
```

Get this frame's back buffer as a render-target texture. The handle stays valid until present.
@thread owner thread
@ownership Borrows `swapchain`; `*out_texture` is owned by `swapchain` until `lnv_gpu_swapchain_present`.
@return LNV_OK, LNV_ERR_BUSY (surface not presentable now, e.g. minimized: skip rendering),
        LNV_ERR_PRECONDITION (no open frame, or already acquired), LNV_ERR_DEVICE_LOST.

#### `lnv_gpu_swapchain_present`

```c
LNV_MUST_CHECK LNV_API LnvResult lnv_gpu_swapchain_present(LnvGpuSwapchain *swapchain);
```

Present the acquired image after the commands rendering to it were submitted. @thread owner thread @ownership Borrows `swapchain`. @return LNV_OK, LNV_ERR_PRECONDITION, LNV_ERR_DEVICE_LOST, or LNV_ERR_WRONG_THREAD.

### Swapchain presentation feedback (RFC-0033 §2.3)

```c
#define LNV_GPU_PRESENT_FEEDBACK_DROPPED (1u << 0)
```

#### `LnvGpuPresentFeedback`

```c
typedef struct LnvGpuPresentFeedback {
    uint64_t present;      /* lnv_gpu_swapchain_present_count right after that present */
    int64_t display_ns;    /* lnv_time_now_ns domain; -1 = not known */
    uint32_t flags;        /* LNV_GPU_PRESENT_FEEDBACK_DROPPED */
    uint32_t reserved;     /* 0 */
} LnvGpuPresentFeedback;
```

When a presented image appeared on the display. Array element, no `size`.
@stability experimental

#### `lnv_gpu_swapchain_present_count`

```c
LNV_API uint64_t lnv_gpu_swapchain_present_count(const LnvGpuSwapchain *swapchain);
```

Successful presents since `swapchain` was created; resizing does not reset it.
@thread owner thread
@ownership Borrows `swapchain`.
@return Monotonic count starting at 0 (0 if `swapchain` is NULL).
@stability experimental

#### `lnv_gpu_swapchain_set_present_feedback`

```c
LNV_API LnvResult lnv_gpu_swapchain_set_present_feedback(LnvGpuSwapchain *swapchain, bool enabled);
```

Enable or disable display-time feedback collection on `swapchain`. Off by default.
@thread owner thread
@ownership Borrows `swapchain`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT (NULL), LNV_ERR_UNSUPPORTED (backend or swapchain has no display times),
        LNV_ERR_DEVICE_LOST, LNV_ERR_WRONG_THREAD, or backend error.
@stability experimental

#### `lnv_gpu_swapchain_poll_present_feedback`

```c
LNV_API uint32_t lnv_gpu_swapchain_poll_present_feedback(LnvGpuSwapchain *swapchain,
                                                         LnvGpuPresentFeedback *out, uint32_t capacity);
```

Take up to `capacity` presentation feedback records in ascending `present` order. Never blocks.
Receiving feedback for present `N` guarantees earlier pending presents `< N` will not receive feedback.
@thread owner thread
@ownership Borrows `swapchain`; writes caller-owned `out[0..return-1]`.
@return Number of records written (0 if none, disabled, or `swapchain`/`out` is NULL or `capacity == 0`).
@stability experimental

### Command recording

#### `LnvGpuLoadOp`

```c
typedef uint32_t LnvGpuLoadOp;
```

```c
#define LNV_GPU_LOAD_CLEAR 0u
#define LNV_GPU_LOAD_LOAD 1u
#define LNV_GPU_LOAD_DONT_CARE 2u
```

#### `LnvGpuStoreOp`

```c
typedef uint32_t LnvGpuStoreOp;
```

```c
#define LNV_GPU_STORE_STORE 0u
#define LNV_GPU_STORE_DONT_CARE 1u
```

#### `LnvGpuColorAttachment`

```c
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
```

#### `LnvGpuDepthStencilAttachment`

```c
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
```

#### `LnvGpuRenderPassDesc`

```c
typedef struct LnvGpuRenderPassDesc {
    uint32_t size;                                    /* = sizeof(LnvGpuRenderPassDesc) (RFC-0022 OQ-2) */
    const LnvGpuColorAttachment *color;               /* may be NULL iff color_count == 0 && depth_stencil != NULL */
    uint32_t color_count;                             /* 0..LNV_GPU_MAX_COLOR_TARGETS; all attachments same mip size & sample_count */
    const LnvGpuDepthStencilAttachment *depth_stencil;/* NULL = no depth/stencil attachment */
} LnvGpuRenderPassDesc;
```

#### `lnv_gpu_render_pass_desc_default`

```c
LNV_INLINE LnvGpuRenderPassDesc lnv_gpu_render_pass_desc_default(void)
;
```

#### `LnvGpuIndexFormat`

```c
typedef uint32_t LnvGpuIndexFormat;
```

```c
#define LNV_GPU_INDEX_U16 0u
#define LNV_GPU_INDEX_U32 1u
```

#### `LnvGpuBindGroupEntry`

```c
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
```

One binding of a bind group: set exactly one of buffer, texture, sampler.

#### `LnvGpuBindGroupDesc`

```c
typedef struct LnvGpuBindGroupDesc {
    const LnvGpuBindGroupEntry *entries;
    uint32_t entry_count;         /* <= LNV_GPU_MAX_BINDINGS_PER_GROUP */
} LnvGpuBindGroupDesc;
```

#### `LnvGpuDrawIndirectArgs`

```c
typedef struct LnvGpuDrawIndirectArgs {
    uint32_t vertex_count;
    uint32_t instance_count;
    uint32_t first_vertex;
    uint32_t first_instance;
} LnvGpuDrawIndirectArgs;
```

Standard indirect command argument layouts (byte-identical across D3D11, D3D12, Vulkan, Metal; RFC-0022).

#### `LnvGpuDrawIndexedIndirectArgs`

```c
typedef struct LnvGpuDrawIndexedIndirectArgs {
    uint32_t index_count;
    uint32_t instance_count;
    uint32_t first_index;
    int32_t  base_vertex;
    uint32_t first_instance;
} LnvGpuDrawIndexedIndirectArgs;
```

#### `LnvGpuDispatchIndirectArgs`

```c
typedef struct LnvGpuDispatchIndirectArgs {
    uint32_t groups_x;
    uint32_t groups_y;
    uint32_t groups_z;
} LnvGpuDispatchIndirectArgs;
```

#### `lnv_gpu_acquire_command_buffer`

```c
LNV_MUST_CHECK LNV_API LnvResult lnv_gpu_acquire_command_buffer(LnvGpuDevice *device, LnvGpuCommandBuffer **out_cmd);
```

Get a command buffer for the open frame. It must be submitted with lnv_gpu_submit in the same frame.
@thread owner thread
@ownership Caller submits `*out_cmd` via `lnv_gpu_submit` in the same frame.
@return LNV_OK, LNV_ERR_PRECONDITION (no open frame), LNV_ERR_LIMIT_EXCEEDED (LNV_GPU_MAX_COMMAND_BUFFERS unsubmitted),
        LNV_ERR_DEVICE_LOST.

#### `lnv_gpu_submit`

```c
LNV_MUST_CHECK LNV_API LnvResult lnv_gpu_submit(LnvGpuDevice *device, LnvGpuCommandBuffer *cmd);
```

Submit and release the command buffer. Pending buffer/texture updates are applied first.
@thread owner thread
@ownership Consumes `cmd`.
@return LNV_OK; the first recording error of `cmd` (nothing of it executes; see lnv_context_last_error);
        LNV_ERR_PRECONDITION (render pass, compute pass, or timing scope still open); LNV_ERR_DEVICE_LOST.

#### `lnv_gpu_cmd_error`

```c
LNV_MUST_CHECK LNV_API LnvResult lnv_gpu_cmd_error(const LnvGpuCommandBuffer *cmd);
```

First recording error so far (LNV_OK if none). @thread owner thread @ownership Borrows `cmd`. @return First sticky `LnvResult` on `cmd`.

#### `lnv_gpu_cmd_begin_render_pass`

```c
LNV_API void lnv_gpu_cmd_begin_render_pass(LnvGpuCommandBuffer *cmd, const LnvGpuRenderPassDesc *desc);
```

Begin a render pass described by `desc`. @thread owner thread @ownership Borrows `cmd` and `desc` for the call. @return None (errors recorded on `cmd`).

#### `lnv_gpu_cmd_end_render_pass`

```c
LNV_API void lnv_gpu_cmd_end_render_pass(LnvGpuCommandBuffer *cmd);
```

End the open render pass. @thread owner thread @ownership Borrows `cmd`. @return None (errors recorded on `cmd`).

#### `lnv_gpu_cmd_set_pipeline`

```c
LNV_API void lnv_gpu_cmd_set_pipeline(LnvGpuCommandBuffer *cmd, LnvGpuPipeline pipeline);
```

The pipeline's color targets must match the pass attachments in count and format. @thread owner thread @ownership Borrows `cmd`. @return None (errors recorded on `cmd`).

#### `lnv_gpu_cmd_set_viewport`

```c
LNV_API void lnv_gpu_cmd_set_viewport(LnvGpuCommandBuffer *cmd, float x, float y, float width, float height,
                                      float min_depth, float max_depth);
```

Defaults to the whole attachment at the start of a pass. @thread owner thread @ownership Borrows `cmd`. @return None (errors recorded on `cmd`).

#### `lnv_gpu_cmd_set_scissor`

```c
LNV_API void lnv_gpu_cmd_set_scissor(LnvGpuCommandBuffer *cmd, uint32_t x, uint32_t y, uint32_t width, uint32_t height);
```

Set the scissor rectangle inside an open render pass. @thread owner thread @ownership Borrows `cmd`. @return None (errors recorded on `cmd`).

#### `lnv_gpu_cmd_set_stencil_reference`

```c
LNV_API void lnv_gpu_cmd_set_stencil_reference(LnvGpuCommandBuffer *cmd, uint32_t reference);
```

Set the dynamic stencil reference value (low 8 bits used) inside an open render pass (RFC-0022).
Resets to 0 at the start of every render pass. Calling outside a render pass records LNV_ERR_PRECONDITION.
@return void (errors recorded on `cmd`).
@ownership Borrows `cmd`.
@thread owner thread
@stability stable

#### `lnv_gpu_cmd_set_vertex_buffer`

```c
LNV_API void lnv_gpu_cmd_set_vertex_buffer(LnvGpuCommandBuffer *cmd, uint32_t slot, LnvGpuBuffer buffer, uint64_t offset);
```

Bind a vertex buffer slot inside an open render pass. @thread owner thread @ownership Borrows `cmd`. @return None (errors recorded on `cmd`).

#### `lnv_gpu_cmd_set_index_buffer`

```c
LNV_API void lnv_gpu_cmd_set_index_buffer(LnvGpuCommandBuffer *cmd, LnvGpuBuffer buffer, uint64_t offset,
                                          LnvGpuIndexFormat format);
```

Bind an index buffer inside an open render pass. @thread owner thread @ownership Borrows `cmd`. @return None (errors recorded on `cmd`).

#### `lnv_gpu_cmd_set_bind_group`

```c
LNV_API void lnv_gpu_cmd_set_bind_group(LnvGpuCommandBuffer *cmd, uint32_t group, const LnvGpuBindGroupDesc *desc);
```

Bind a group of resources inside an open render or compute pass. @thread owner thread @ownership Borrows `cmd` and `desc` for the call. @return None (errors recorded on `cmd`).

#### `lnv_gpu_cmd_push_uniforms`

```c
LNV_API void lnv_gpu_cmd_push_uniforms(LnvGpuCommandBuffer *cmd, uint32_t group, uint32_t binding, const void *data,
                                       uint32_t size);
```

Copy `size` bytes into per-frame memory and bind them as uniform buffer (group, binding) inside a render or compute pass. @thread owner thread @ownership Copies bytes from `data`. @return None (errors recorded on `cmd`).

#### `lnv_gpu_cmd_draw`

```c
LNV_API void lnv_gpu_cmd_draw(LnvGpuCommandBuffer *cmd, uint32_t vertex_count, uint32_t instance_count,
                              uint32_t first_vertex, uint32_t first_instance);
```

Record a non-indexed draw call inside an open render pass. @thread owner thread @ownership Borrows `cmd`. @return None (errors recorded on `cmd`).

#### `lnv_gpu_cmd_draw_indexed`

```c
LNV_API void lnv_gpu_cmd_draw_indexed(LnvGpuCommandBuffer *cmd, uint32_t index_count, uint32_t instance_count,
                                      uint32_t first_index, int32_t base_vertex, uint32_t first_instance);
```

Record an indexed draw call inside an open render pass. @thread owner thread @ownership Borrows `cmd`. @return None (errors recorded on `cmd`).

#### `lnv_gpu_cmd_draw_indirect`

```c
LNV_API void lnv_gpu_cmd_draw_indirect(LnvGpuCommandBuffer *cmd, LnvGpuBuffer buffer, uint64_t offset);
```

Draw primitives with arguments read from `buffer` (LNV_GPU_BUFFER_INDIRECT) at `offset` (multiple of 4) (RFC-0022).
Requires LNV_GPU_FEATURE_INDIRECT_DRAW and an open render pass. Buffer must contain at least
sizeof(LnvGpuDrawIndirectArgs) bytes from `offset`.
@return void (errors recorded on `cmd`).
@ownership Borrows `cmd`.
@thread owner thread
@stability stable

#### `lnv_gpu_cmd_draw_indexed_indirect`

```c
LNV_API void lnv_gpu_cmd_draw_indexed_indirect(LnvGpuCommandBuffer *cmd, LnvGpuBuffer buffer, uint64_t offset);
```

Indexed draw with arguments read from `buffer` (LNV_GPU_BUFFER_INDIRECT) at `offset` (multiple of 4) (RFC-0022).
Requires LNV_GPU_FEATURE_INDIRECT_DRAW, an open render pass, and a bound index buffer. Buffer must contain
at least sizeof(LnvGpuDrawIndexedIndirectArgs) bytes from `offset`.
@return void (errors recorded on `cmd`).
@ownership Borrows `cmd`.
@thread owner thread
@stability stable

#### `lnv_gpu_cmd_begin_compute_pass`

```c
LNV_API void lnv_gpu_cmd_begin_compute_pass(LnvGpuCommandBuffer *cmd);
```

Begin a compute pass outside any render or compute pass (RFC-0022). Requires LNV_GPU_FEATURE_COMPUTE.
Graphics commands, copy commands, timing commands, and nested passes are forbidden until end_compute_pass.
@return void (errors recorded on `cmd`).
@ownership Borrows `cmd`.
@thread owner thread
@stability stable

#### `lnv_gpu_cmd_end_compute_pass`

```c
LNV_API void lnv_gpu_cmd_end_compute_pass(LnvGpuCommandBuffer *cmd);
```

End the open compute pass (RFC-0022).
@return void (errors recorded on `cmd`).
@ownership Borrows `cmd`.
@thread owner thread
@stability stable

#### `lnv_gpu_cmd_set_compute_pipeline`

```c
LNV_API void lnv_gpu_cmd_set_compute_pipeline(LnvGpuCommandBuffer *cmd, LnvGpuComputePipeline pipeline);
```

Bind a compute pipeline inside an open compute pass (RFC-0022).
@return void (errors recorded on `cmd`).
@ownership Borrows `cmd`.
@thread owner thread
@stability stable

#### `lnv_gpu_cmd_dispatch`

```c
LNV_API void lnv_gpu_cmd_dispatch(LnvGpuCommandBuffer *cmd, uint32_t groups_x, uint32_t groups_y, uint32_t groups_z);
```

Dispatch `groups_x * groups_y * groups_z` workgroups inside an open compute pass (RFC-0022).
If any dimension is 0, the call validates bindings and records a no-op; exceeding
LnvGpuCaps::max_compute_workgroups[i] records LNV_ERR_LIMIT_EXCEEDED.
@return void (errors recorded on `cmd`).
@ownership Borrows `cmd`.
@thread owner thread
@stability stable

#### `lnv_gpu_cmd_dispatch_indirect`

```c
LNV_API void lnv_gpu_cmd_dispatch_indirect(LnvGpuCommandBuffer *cmd, LnvGpuBuffer buffer, uint64_t offset);
```

Indirect compute dispatch reading LnvGpuDispatchIndirectArgs from `buffer` (LNV_GPU_BUFFER_INDIRECT)
at `offset` (multiple of 4) inside an open compute pass (RFC-0022). Requires LNV_GPU_FEATURE_INDIRECT_DRAW.
@return void (errors recorded on `cmd`).
@ownership Borrows `cmd`.
@thread owner thread
@stability stable

#### `lnv_gpu_cmd_copy_buffer`

```c
LNV_API void lnv_gpu_cmd_copy_buffer(LnvGpuCommandBuffer *cmd, LnvGpuBuffer src, uint64_t src_offset, LnvGpuBuffer dst,
                                     uint64_t dst_offset, uint64_t size);
```

Outside any render or compute pass. Offsets and size are multiples of 4. @thread owner thread @ownership Borrows `cmd`. @return None (errors recorded on `cmd`).

#### `lnv_gpu_cmd_copy_texture_to_buffer`

```c
LNV_API void lnv_gpu_cmd_copy_texture_to_buffer(LnvGpuCommandBuffer *cmd, LnvGpuTexture src,
                                                const LnvGpuTextureRegion *region, LnvGpuBuffer dst,
                                                uint64_t dst_offset, uint32_t row_pitch);
```

Outside a render pass: copy a texture region into a READBACK buffer, rows `row_pitch` bytes
apart (multiple of LNV_GPU_COPY_PITCH_ALIGNMENT), starting at `dst_offset` (multiple of
LNV_GPU_COPY_OFFSET_ALIGNMENT). Phase 1 uses texture-to-buffer copies only for readback
(D3D11 cannot copy a texture into a GPU buffer).
@thread owner thread
@ownership Borrows `cmd` and `region`.
@return None (errors recorded on `cmd`).

#### `lnv_gpu_cmd_copy_texture`

```c
LNV_API void lnv_gpu_cmd_copy_texture(LnvGpuCommandBuffer *cmd, LnvGpuTexture src,
                                      const LnvGpuTextureRegion *src_region, LnvGpuTexture dst,
                                      const LnvGpuTextureRegion *dst_region);
```

Outside any render or compute pass: copy a rectangular region from `src` (COPY_SRC) to `dst`
(COPY_DST) (RFC-0022 OQ-4). Both regions must be non-NULL with equal positive width and height
within their mip dimensions; `src` and `dst` must have identical format and sample_count == 1.
Overlapping source and destination rectangles on the same (texture, mip, layer) subresource
record LNV_ERR_INVALID_ARGUMENT.
@return void (errors recorded on `cmd`).
@ownership Borrows `cmd`, `src_region` and `dst_region` for the call.
@thread owner thread
@stability stable

### GPU timing (RFC-0005)

```c
#define LNV_GPU_MAX_TIMING_SCOPES 32u     /* per frame; more are dropped and counted */
#define LNV_GPU_TIMING_HISTORY 8u         /* completed frames whose results are kept */
```

#### `lnv_gpu_set_timing`

```c
LNV_API LnvResult lnv_gpu_set_timing(LnvGpuDevice *device, bool enabled);
```

Turn GPU timing on or off. Takes effect at the next lnv_gpu_begin_frame; off by default.
@ownership Borrows `device`.
@return LNV_OK, LNV_ERR_UNSUPPORTED (without LNV_GPU_FEAT_FRAME_TIMING), LNV_ERR_WRONG_THREAD.
@thread owner thread

#### `lnv_gpu_cmd_begin_timing`

```c
LNV_API void lnv_gpu_cmd_begin_timing(LnvGpuCommandBuffer *cmd, const char *label);
```

Time the commands recorded between begin and end. Outside a render pass (portable to Metal,
which samples counters at encoder boundaries). Scopes nest; begin and end must be in the same
command buffer. `label` is not copied: it must stay valid until the frame's results have been
read or have left the history (string literals). No-ops while timing is off.
Recording errors (lnv_gpu_cmd_error): end without begin, a scope still open at submit, either call
inside a render pass -> LNV_ERR_PRECONDITION.
@ownership Borrows `cmd` and `label` (must remain valid until results leave history).
@return None (errors recorded on `cmd`).
@thread owner thread

#### `lnv_gpu_cmd_end_timing`

```c
LNV_API void lnv_gpu_cmd_end_timing(LnvGpuCommandBuffer *cmd);
```

End the innermost GPU timing scope on `cmd`. @thread owner thread @ownership Borrows `cmd`. @return None (errors recorded on `cmd`).

#### `LnvGpuTimingScope`

```c
typedef struct LnvGpuTimingScope {
    const char *label;
    uint32_t depth;               /* 0 = outermost */
    uint64_t begin_ns;            /* from the frame's first GPU timestamp */
    uint64_t end_ns;
} LnvGpuTimingScope;
```

#### `LnvGpuFrameTiming`

```c
typedef struct LnvGpuFrameTiming {
    uint64_t frame;
    uint64_t gpu_ns;              /* start of the frame's first command buffer to the end of its last */
    uint32_t scope_count;         /* scopes measured; may exceed the capacity passed in */
    uint32_t dropped_scopes;      /* beyond LNV_GPU_MAX_TIMING_SCOPES; or all, without LnvGpuCaps::timestamp_queries */
} LnvGpuFrameTiming;
```

#### `lnv_gpu_frame_timing`

```c
LNV_API LnvResult lnv_gpu_frame_timing(LnvGpuDevice *device, uint64_t frame, LnvGpuFrameTiming *out,
                                       LnvGpuTimingScope *scopes, uint32_t scope_capacity);
```

Results of a completed frame. Copies up to `scope_capacity` scopes (in begin order) to `scopes`
(may be NULL when the capacity is 0).
@ownership Borrows `device`; writes caller-owned `*out` and optional `scopes` (`label` pointers stay borrowed from caller).
@return LNV_OK;
        LNV_ERR_BUSY (the frame has not completed yet);
        LNV_ERR_NOT_FOUND (timing was off for that frame, it is older than LNV_GPU_TIMING_HISTORY
        completed frames, or the measurement is unusable: D3D11 reported a disjoint interval, or the
        device was lost before the results were read);
        LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD.
@thread owner thread

## `lunivect/gpu_d3d11.h`

Lunivect GPU - Direct3D 11 specifics: importing a host device (Embedded mode) and native access.
SPDX-License-Identifier: MIT

Windows only. The D3D11 types are forward-declared as structs, so this header does not pull in
<d3d11.h>; pass the host's ID3D11Device* / ID3D11DeviceContext* directly.
Ownership rules: docs/architecture/05-context-and-embedding.md §3.
@stability stable (except LnvGpuD3D11TexturePlaneImport and lnv_gpu_texture_import_d3d11_plane: @stability experimental)

```c
#define LNV_GPU_IMPORT_ASSUME_DIRTY 0x1u   /* skip saving/restoring the host's pipeline state around Lunivect work */
```

Import flags

#### `LnvGpuD3D11Import`

```c
typedef struct LnvGpuD3D11Import {
    uint32_t size;                                 /* = sizeof(LnvGpuD3D11Import) */
    struct ID3D11Device *device;                   /* borrowed; AddRef'd while imported, Release'd on destroy */
    struct ID3D11DeviceContext *immediate_context; /* borrowed; Lunivect records on it on the calling thread */
    uint32_t flags;
} LnvGpuD3D11Import;
```

#### `lnv_gpu_d3d11_import_default`

```c
LNV_INLINE LnvGpuD3D11Import lnv_gpu_d3d11_import_default(void)
;
```

@thread any-thread @ownership None. @return A zeroed LnvGpuD3D11Import with `size` set. @stability experimental

#### `lnv_gpu_device_import_d3d11`

```c
LNV_MUST_CHECK LNV_API LnvResult lnv_gpu_device_import_d3d11(LnvContext *ctx, const LnvGpuD3D11Import *import,
                                                             const LnvGpuDeviceDesc *desc, LnvGpuDevice **out_device);
```

Wrap a host's D3D11 device. Lunivect records on the host's immediate context during
lnv_gpu_submit/lnv_gpu_end_frame. By default it saves the pipeline state it is about to change
and restores it afterwards (05-context §4.1, PRESERVE_STATE); LNV_GPU_IMPORT_ASSUME_DIRTY skips that.
Frame completion is tracked with event queries on that context, so no host report is needed.
@param desc Optional device options (frames_in_flight, upload_ring_size); backend and flags are ignored.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_UNSUPPORTED (feature level below 11_0, or the
        device lacks the D3D11.1 constant-buffer features Lunivect needs), LNV_ERR_OUT_OF_MEMORY.
@ownership The host keeps owning device and context; the host MUST NOT destroy them while the
           Lunivect device (or any resource created from it) is still alive — call
           lnv_gpu_device_destroy first.
@thread owner thread of `ctx`

#### `lnv_gpu_device_restore_d3d11`

```c
LNV_API LnvResult lnv_gpu_device_restore_d3d11(LnvGpuDevice *device, const LnvGpuD3D11Import *import);
```

Embedded mode, after lnv_gpu_device_lost: adopt the host's new device and recreate every live
object on it (RFC-0001). Imported textures must have been destroyed first; import the host's new
textures afterwards. `import->flags` may differ from the original import.
@return LNV_OK; LNV_ERR_INVALID_ARGUMENT; LNV_ERR_PRECONDITION (lnv_gpu_device_lost was not called,
        a frame is open, or imported textures are still alive); LNV_ERR_UNSUPPORTED (not an imported
        D3D11 device, or the new device lacks what Lunivect needs: then it stays lost, nothing leaks).
@ownership As lnv_gpu_device_import_d3d11 for the new device and context.
@thread owner thread

#### `LnvGpuD3D11TextureImport`

```c
typedef struct LnvGpuD3D11TextureImport {
    uint32_t size;                         /* = sizeof(LnvGpuD3D11TextureImport) */
    struct ID3D11Texture2D *texture;       /* borrowed: AddRef'd while imported, Release'd on destroy */
    LnvGpuTextureUsage usage;              /* RENDER_TARGET, SAMPLED, COPY_SRC, COPY_DST; within the bind flags */
    const char *debug_name;                /* optional, copied */
} LnvGpuD3D11TextureImport;
```

#### `lnv_gpu_d3d11_texture_import_default`

```c
LNV_INLINE LnvGpuD3D11TextureImport lnv_gpu_d3d11_texture_import_default(void)
;
```

@thread any-thread
@ownership None.
@return A zeroed LnvGpuD3D11TextureImport with `size` set, for a texture that is only sampled.
@stability experimental

#### `lnv_gpu_texture_import_d3d11`

```c
LNV_MUST_CHECK LNV_API LnvResult lnv_gpu_texture_import_d3d11(LnvGpuDevice *device, const LnvGpuD3D11TextureImport *import,
                                                              LnvGpuTexture *out_texture);
```

Wrap a host texture as a Lunivect texture. It must belong to this device and be 2D, one array
slice, one sample, in a format Lunivect knows (an sRGB or plain view of a TYPELESS format is not
supported). Lunivect creates its own views. Destroy with lnv_gpu_texture_destroy: that releases
Lunivect's views and reference, never the texture itself.
@ownership Retains `import->texture` until retirement after `lnv_gpu_texture_destroy`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_UNSUPPORTED (not a D3D11 device, an unknown format,
        or bind flags that do not allow `usage`), LNV_ERR_OUT_OF_MEMORY, LNV_ERR_DEVICE_LOST.
@thread owner thread

#### `LnvGpuD3D11TexturePlaneImport`

```c
typedef struct LnvGpuD3D11TexturePlaneImport {
    uint32_t                size;        /* = sizeof(LnvGpuD3D11TexturePlaneImport) */
    struct ID3D11Texture2D *texture;     /* borrowed 1-slice NV12 or P010 texture with D3D11_BIND_SHADER_RESOURCE */
    LnvGpuFormat            view_format; /* plane 0: R8_UNORM (NV12) or R16_UNORM (P010);
                                          * plane 1: RG8_UNORM (NV12) or RG16_UNORM (P010) */
    uint32_t                plane_index; /* 0 (luma Y) or 1 (interleaved chroma UV) */
    const char             *debug_name;  /* optional, copied */
} LnvGpuD3D11TexturePlaneImport;
```

Descriptor for planar NV12/P010 SRV import from a host D3D11 texture (RFC-0019 §2.2).
@stability experimental

#### `lnv_gpu_d3d11_texture_plane_import_default`

```c
LNV_INLINE LnvGpuD3D11TexturePlaneImport lnv_gpu_d3d11_texture_plane_import_default(void)
;
```

@thread any-thread @ownership None. @return A zeroed LnvGpuD3D11TexturePlaneImport with `size` set. @stability experimental

#### `lnv_gpu_texture_import_d3d11_plane`

```c
LNV_MUST_CHECK LNV_API LnvResult lnv_gpu_texture_import_d3d11_plane(LnvGpuDevice *device,
                                                                    const LnvGpuD3D11TexturePlaneImport *import,
                                                                    LnvGpuTexture *out_texture);
```

Import one shader-resource plane view (Y or UV) of a single-slice D3D11 NV12 or P010 texture
belonging to `device` as a SAMPLED LnvGpuTexture (ADR-0008, RFC-0019 §2.2).
The source texture MUST have ArraySize == 1, SampleDesc.Count == 1, and D3D11_BIND_SHADER_RESOURCE.
Destroy with lnv_gpu_texture_destroy BEFORE calling lnv_gpu_device_recover / restore_d3d11.

@thread owner thread
@ownership AddRefs `import->texture` until retirement after lnv_gpu_texture_destroy.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_UNSUPPORTED, LNV_ERR_OUT_OF_MEMORY,
        LNV_ERR_DEVICE_LOST, or LNV_ERR_WRONG_THREAD.
@stability experimental

#### `lnv_gpu_d3d11_device`

```c
LNV_API struct ID3D11Device *lnv_gpu_d3d11_device(const LnvGpuDevice *device);
```

The device's ID3D11Device (borrowed, no AddRef); NULL if `device` is not a D3D11 device. @thread owner thread @ownership Borrowed from `device`. @return `ID3D11Device *` or NULL.

#### `lnv_gpu_d3d11_context`

```c
LNV_API struct ID3D11DeviceContext *lnv_gpu_d3d11_context(const LnvGpuDevice *device);
```

The immediate context Lunivect records on (borrowed); NULL if not a D3D11 device. @thread owner thread @ownership Borrowed from `device`. @return `ID3D11DeviceContext *` or NULL.

## `lunivect/gpu_d3d12.h`

Lunivect GPU - Direct3D 12 specifics: importing a host device (Embedded mode), recording into
the host's graphics command list, importing host resources (incl. NV12/P010 planes), and native access.
SPDX-License-Identifier: MIT

Windows only. The D3D12 COM interfaces are forward-declared as structs, so this header does not
pull in <d3d12.h> or <windows.h>; pass the host's ID3D12Device* / ID3D12GraphicsCommandList* /
ID3D12Resource* directly. Resource states use uint32_t (matching D3D12_RESOURCE_STATES bit values).
Ownership and command-list state rules: docs/architecture/05-context-and-embedding.md §3-§4.1
and docs/adr/0019-d3d12-backend-selection-and-embedding.md §6.
@stability stable (except LnvGpuD3D12TexturePlaneImport and lnv_gpu_texture_import_d3d12_plane: @stability experimental)

#### `LnvGpuD3D12Import`

```c
typedef struct LnvGpuD3D12Import {
    uint32_t size;                     /* = sizeof(LnvGpuD3D12Import) (frozen LNV_GPU_D3D12_IMPORT_SIZE_1_0) */
    struct ID3D12Device *device;       /* borrowed; AddRef'd while imported, Release'd on destroy/lost */
    uint32_t node_mask;                /* 0 or 1u in 1.0 (single-GPU node 0 only); > 1u single-bit returns LNV_ERR_UNSUPPORTED */
    uint32_t flags;                    /* reserved, must be 0 in 1.0 */
    uint64_t timestamp_frequency;      /* optional host queue ticks/sec (0 = disable GPU timestamps; Rev-OQ-1) */
} LnvGpuD3D12Import;
```

Host Direct3D 12 device import parameters (Embedded mode, ADR-0019 §6.1 & §8.2 Rev-OQ-1).
@stability stable

#### `lnv_gpu_d3d12_import_default`

```c
LNV_INLINE LnvGpuD3D12Import lnv_gpu_d3d12_import_default(void)
;
```

@thread any-thread @ownership None. @return A zeroed LnvGpuD3D12Import with `size` set. @stability experimental

#### `lnv_gpu_device_import_d3d12`

```c
LNV_MUST_CHECK LNV_API LnvResult lnv_gpu_device_import_d3d12(LnvContext *ctx, const LnvGpuD3D12Import *import,
                                                             const LnvGpuDeviceDesc *desc, LnvGpuDevice **out_device);
```

Wrap a host's Direct3D 12 device (Embedded mode, ADR-0019 §6.2).
Lunivect never creates a command queue, never closes or submits the host command list, and never
waits on a fence: in every frame it records into the open ID3D12GraphicsCommandList passed to
lnv_gpu_d3d12_set_command_list, and the host reports completion with lnv_gpu_frame_completed.
Swapchains are owned by the host (lnv_gpu_swapchain_create returns LNV_ERR_UNSUPPORTED).
During lnv_gpu_submit Lunivect binds its own descriptor heaps and pipeline state on the host
command list; the host MUST re-bind its own descriptor heaps and pipeline state before issuing
further host draws after lnv_gpu_submit returns.
Validates Shader Model >= 6.0, adapter LUID resolution for D3D12MA, and node_mask.

@param desc Optional device options (frames_in_flight, upload_ring_size); backend and flags are ignored.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT (NULL arguments, invalid size, non-zero flags, or multi-bit node_mask),
        LNV_ERR_UNSUPPORTED (D3D12 backend not built, Shader Model < 6.0, adapter LUID resolution failed,
        or node_mask > 1u in 1.0), LNV_ERR_OUT_OF_MEMORY, LNV_ERR_WRONG_THREAD.
@ownership The host keeps owning `import->device`; Lunivect AddRefs it until lnv_gpu_device_destroy
           or lnv_gpu_device_lost. The host MUST NOT destroy the device while Lunivect holds it, and
           MUST wait for GPU work referencing Lunivect resources to finish before lnv_gpu_device_destroy.
@thread owner thread of `ctx`
@stability stable

#### `lnv_gpu_device_restore_d3d12`

```c
LNV_API LnvResult lnv_gpu_device_restore_d3d12(LnvGpuDevice *device, const LnvGpuD3D12Import *import);
```

Embedded mode, after lnv_gpu_device_lost: adopt the host's new ID3D12Device and recreate every
live Lunivect object on it (RFC-0001, ADR-0019 §6.2). Imported textures must have been destroyed
first; import the host's new resources afterwards.

@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION (lnv_gpu_device_lost was not called,
        a frame is open, or imported textures are still alive), LNV_ERR_UNSUPPORTED (not an imported
        D3D12 device, or the new device fails SM 6.0 / adapter LUID / node_mask validation: the device
        stays lost and nothing leaks), LNV_ERR_OUT_OF_MEMORY, LNV_ERR_WRONG_THREAD.
@ownership As lnv_gpu_device_import_d3d12 for the new device.
@thread owner thread
@stability stable

#### `lnv_gpu_d3d12_set_command_list`

```c
LNV_API LnvResult lnv_gpu_d3d12_set_command_list(LnvGpuDevice *device, struct ID3D12GraphicsCommandList *cmd_list);
```

Embedded mode: set the open ID3D12GraphicsCommandList that subsequent lnv_gpu_submit calls in
the open frame record into (ADR-0019 §6.2). Call after lnv_gpu_begin_frame and before the frame's
first lnv_gpu_submit; may be called again between submits in the same frame to switch command
lists. The command list must remain open and outside any render/compute pass until lnv_gpu_submit
returns; Lunivect never resets, closes, or executes it. Calling lnv_gpu_submit without an active
command list returns LNV_ERR_PRECONDITION.

@return LNV_OK, LNV_ERR_INVALID_ARGUMENT (`device` or `cmd_list` is NULL, or not an imported D3D12 device),
        LNV_ERR_PRECONDITION (no open frame), LNV_ERR_DEVICE_LOST, LNV_ERR_WRONG_THREAD.
@ownership Borrows `cmd_list` until replaced or until lnv_gpu_end_frame; no AddRef/Release.
@thread owner thread
@stability stable

#### `LnvGpuD3D12TextureImport`

```c
typedef struct LnvGpuD3D12TextureImport {
    uint32_t size;                     /* = sizeof(LnvGpuD3D12TextureImport) (frozen LNV_GPU_D3D12_TEXTURE_IMPORT_SIZE_1_0) */
    struct ID3D12Resource *resource;   /* borrowed 2D single-layer single-sample texture; AddRef'd until retire */
    LnvGpuFormat format;               /* matches resource DXGI_FORMAT, or *_UNORM_SRGB view on RGBA8/BGRA8_UNORM Flip Model backbuffer */
    uint32_t width;
    uint32_t height;
    uint32_t mip_levels;               /* 0 = 1 */
    LnvGpuTextureUsage usage;          /* validated against ID3D12Resource::GetDesc() Flags/Dims/Samples */
    uint32_t initial_state;            /* D3D12_RESOURCE_STATES assumed at start of each lnv_gpu_submit */
    uint32_t final_state;              /* D3D12_RESOURCE_STATES restored before lnv_gpu_submit returns */
    const char *debug_name;            /* optional, copied */
} LnvGpuD3D12TextureImport;
```

Descriptor for importing a host ID3D12Resource as a 2D LnvGpuTexture (ADR-0019 §6.1).
@stability stable

#### `lnv_gpu_d3d12_texture_import_default`

```c
LNV_INLINE LnvGpuD3D12TextureImport lnv_gpu_d3d12_texture_import_default(void)
;
```

@thread any-thread
@ownership None.
@return A zeroed LnvGpuD3D12TextureImport with `size` set, for an RGBA8_UNORM texture that is only sampled, in the state COMMON before and after.
@stability experimental

#### `lnv_gpu_texture_import_d3d12`

```c
LNV_MUST_CHECK LNV_API LnvResult lnv_gpu_texture_import_d3d12(LnvGpuDevice *device, const LnvGpuD3D12TextureImport *import,
                                                              LnvGpuTexture *out_texture);
```

Wrap a host 2D ID3D12Resource (single array slice, sample_count == 1) as a Lunivect texture
(usable on both standalone and imported D3D12 devices). Validates GetDesc() dimensions, mip count,
sample count, format (explicitly allowing RGBA8/BGRA8_UNORM_SRGB views on RGBA8/BGRA8_UNORM
Flip Model swapchain buffers), and D3D12_RESOURCE_FLAGS against `usage`.
Every lnv_gpu_submit that touches the texture assumes it begins in `initial_state` and emits a
barrier restoring it to `final_state` before returning. Destroy with lnv_gpu_texture_destroy
before device loss recovery.

@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_UNSUPPORTED (not a D3D12 device, unsupported
        resource dimensions/format/flags), LNV_ERR_OUT_OF_MEMORY, LNV_ERR_DEVICE_LOST, LNV_ERR_WRONG_THREAD.
@ownership AddRefs `import->resource` until GPU retirement after lnv_gpu_texture_destroy.
@thread owner thread
@stability stable

#### `LnvGpuD3D12TexturePlaneImport`

```c
typedef struct LnvGpuD3D12TexturePlaneImport {
    uint32_t size;                     /* = sizeof(LnvGpuD3D12TexturePlaneImport) (frozen LNV_GPU_D3D12_TEXTURE_PLANE_IMPORT_SIZE_1_0) */
    struct ID3D12Resource *resource;   /* borrowed 1-slice NV12 or P010 resource */
    LnvGpuFormat view_format;          /* plane 0: R8_UNORM (NV12) or R16_UNORM (P010);
                                        * plane 1: RG8_UNORM (NV12) or RG16_UNORM (P010) */
    uint32_t plane_index;              /* 0 (Y) or 1 (UV); transitions ONLY this plane's subresource */
    uint32_t initial_state;            /* D3D12_RESOURCE_STATES */
    uint32_t final_state;              /* D3D12_RESOURCE_STATES */
    const char *debug_name;            /* optional, copied */
} LnvGpuD3D12TexturePlaneImport;
```

Descriptor for planar NV12/P010 SRV zero-copy import from a host ID3D12Resource (ADR-0019 §6.1, RFC-0019).
@stability experimental

#### `lnv_gpu_d3d12_texture_plane_import_default`

```c
LNV_INLINE LnvGpuD3D12TexturePlaneImport lnv_gpu_d3d12_texture_plane_import_default(void)
;
```

@thread any-thread @ownership None. @return A zeroed LnvGpuD3D12TexturePlaneImport with `size` set. @stability experimental

#### `lnv_gpu_texture_import_d3d12_plane`

```c
LNV_MUST_CHECK LNV_API LnvResult lnv_gpu_texture_import_d3d12_plane(LnvGpuDevice *device,
                                                                    const LnvGpuD3D12TexturePlaneImport *import,
                                                                    LnvGpuTexture *out_texture);
```

Import one planar shader-resource view (Y plane 0 or UV plane 1) of a single-slice D3D12 NV12 or
P010 resource as a SAMPLED LnvGpuTexture (ADR-0019 §6.1, OQ-3).
Transitions ONLY the imported `plane_index` subresource (never `ALL_SUBRESOURCES`) between
`initial_state` and `final_state` on each lnv_gpu_submit that samples it.
Destroy with lnv_gpu_texture_destroy before calling lnv_gpu_device_recover / restore_d3d12.

@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_UNSUPPORTED (not a D3D12 device, unsupported
        source format/plane/flags), LNV_ERR_OUT_OF_MEMORY, LNV_ERR_DEVICE_LOST, LNV_ERR_WRONG_THREAD.
@ownership AddRefs `import->resource` until GPU retirement after lnv_gpu_texture_destroy.
@thread owner thread
@stability experimental

#### `lnv_gpu_d3d12_device`

```c
LNV_API struct ID3D12Device *lnv_gpu_d3d12_device(const LnvGpuDevice *device);
```

Return the device's underlying ID3D12Device (borrowed, no AddRef), or NULL if `device` is NULL,
lost/released, or not a D3D12 device.
@return Borrowed ID3D12Device*, or NULL.
@ownership Borrows `device`; do not Release the returned pointer.
@thread any-thread
@stability stable

#### `lnv_gpu_d3d12_command_queue`

```c
LNV_API struct ID3D12CommandQueue *lnv_gpu_d3d12_command_queue(const LnvGpuDevice *device);
```

Return the device's direct ID3D12CommandQueue (borrowed, no AddRef), or NULL if `device` is
NULL, lost/released, not a D3D12 device, or an imported (Embedded mode) D3D12 device.
@return Borrowed ID3D12CommandQueue*, or NULL.
@ownership Borrows `device`; do not Release the returned pointer.
@thread any-thread
@stability stable

## `lunivect/gpu_gles3.h`

Lunivect GPU - OpenGL ES 3.0 / Desktop OpenGL 3.3 specifics: importing a host context
(Embedded mode), host texture / FBO import, and state-preservation contract.
SPDX-License-Identifier: MIT

Ownership & current-context rules: ADR-0020 §6 and docs/architecture/05-context-and-embedding.md §3.
@stability experimental

#### `LnvGpuGles3ImportFlags`

```c
typedef uint32_t LnvGpuGles3ImportFlags;
```

```c
#define LNV_GPU_GLES3_IMPORT_ASSUME_DIRTY 0x1u
```

Host resets its own GL state after Lunivect submits; skip glGet* save/restore around execute.

#### `LnvGpuGles3GetProcAddress`

```c
typedef void *(*LnvGpuGles3GetProcAddress)(const char *name, void *user);
```

#### `LnvGpuGles3Import`

```c
typedef struct LnvGpuGles3Import {
    uint32_t size;                              /* = sizeof(LnvGpuGles3Import) */
    LnvGpuGles3GetProcAddress get_proc_address; /* required: resolves GL / GLES3 entry points */
    void *get_proc_user;                        /* passed through to get_proc_address */
    LnvGpuGles3ImportFlags flags;               /* 0 = save & restore host GL state */
} LnvGpuGles3Import;
```

#### `lnv_gpu_gles3_import_default`

```c
LNV_INLINE LnvGpuGles3Import lnv_gpu_gles3_import_default(void)
;
```

#### `lnv_gpu_device_import_gles3`

```c
LNV_MUST_CHECK LNV_API LnvResult lnv_gpu_device_import_gles3(LnvContext *ctx, const LnvGpuGles3Import *import,
                                                             const LnvGpuDeviceDesc *desc, LnvGpuDevice **out_device);
```

Wrap a host's current OpenGL ES 3.0+ or desktop OpenGL 3.3 Core context.
By default saves and restores the host GL state documented in ADR-0020 §6.2 around
execute/resource calls; LNV_GPU_GLES3_IMPORT_ASSUME_DIRTY skips state save/restore.
@thread owner thread of `ctx` (with the host GL/GLES3 context current)
@ownership Borrows `ctx` and `import`. During normal active operation (until
           `lnv_gpu_device_lost` or `lnv_gpu_device_destroy`), the host MUST keep the
           associated GL/GLES3 context alive and current on this thread for every GPU call.
           Exception on loss: the host may destroy/unbind the old context before calling
           `lnv_gpu_device_lost`; `lnv_gpu_device_lost` itself and all destroy calls while
           lost (including `lnv_gpu_device_destroy`) make zero GL calls and do not require
           the old context to remain alive or current.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_UNSUPPORTED (context version below
        GLES 3.0 / GL 3.3 Core or required entry points missing), or LNV_ERR_OUT_OF_MEMORY.
@stability experimental

#### `lnv_gpu_device_restore_gles3`

```c
LNV_API LnvResult lnv_gpu_device_restore_gles3(LnvGpuDevice *device, const LnvGpuGles3Import *import);
```

Embedded mode, after lnv_gpu_device_lost: adopt the host's new current GL/GLES3 context
and recreate live Lunivect objects (RFC-0001). All old imported texture/FBO wrappers must
be destroyed via `lnv_gpu_texture_destroy` first (which makes zero GL calls while lost).
GL calls during restore target ONLY the new current context. If restore succeeds, the device
returns to the normal active current-context contract; if restore fails (e.g. unsupported
context, missing entry points, or OOM while recreating live resources), temporary objects
created during the attempt are cleaned up and the device remains in the lost state so the
host may retry `lnv_gpu_device_restore_gles3` or call `lnv_gpu_device_destroy`.
@thread owner thread (with the new host GL/GLES3 context current)
@ownership Borrows `device` and `import`; on LNV_OK, establishes the same active-phase
           context contract as `lnv_gpu_device_import_gles3` for the new context.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION (not lost, frame open, or
        imported textures/FBOs still alive), LNV_ERR_UNSUPPORTED, LNV_ERR_OUT_OF_MEMORY,
        or LNV_ERR_DEVICE_LOST (backend/resource recreation error propagated per recovery.c).
@stability experimental

#### `LnvGpuGles3TextureImport`

```c
typedef struct LnvGpuGles3TextureImport {
    uint32_t size;                 /* = sizeof(LnvGpuGles3TextureImport) */
    uint32_t texture;              /* GLuint 2D texture name owned by host */
    uint32_t width;
    uint32_t height;
    LnvGpuFormat format;
    LnvGpuTextureUsage usage;      /* RENDER_TARGET, SAMPLED, COPY_SRC, COPY_DST */
    bool y_up;                     /* true if GL bottom-left origin (typical host texture); false if top-down */
    const char *debug_name;        /* optional, copied */
} LnvGpuGles3TextureImport;
```

#### `lnv_gpu_gles3_texture_import_default`

```c
LNV_INLINE LnvGpuGles3TextureImport lnv_gpu_gles3_texture_import_default(void)
;
```

#### `lnv_gpu_texture_import_gles3`

```c
LNV_MUST_CHECK LNV_API LnvResult lnv_gpu_texture_import_gles3(LnvGpuDevice *device,
                                                              const LnvGpuGles3TextureImport *import,
                                                              LnvGpuTexture *out_texture);
```

Import a host-owned GLuint 2D texture into a GLES3/GL33 LnvGpuDevice.
Note: OpenGL ES 3.0 has no `glGetTexLevelParameter`; `width`, `height`, and `format` are
guaranteed by the host. A mismatch may produce visual artifacts or GL errors, never CPU
out-of-bounds memory access. Debug builds check `glGetError()` only while the device is
active with a valid current context (draining/logging any pre-existing host error first,
and never querying GL during lost-state cleanup).
@thread owner thread (with the imported GL/GLES3 context current)
@ownership Host keeps ownership of `import->texture`; Lunivect never deletes it.
           During normal active operation, the host MUST keep `import->texture` alive
           until `lnv_gpu_texture_destroy` completes. Lost exception: once the device is
           marked lost via `lnv_gpu_device_lost`, `import->texture` need not remain alive
           or current; `lnv_gpu_texture_destroy` makes zero GL calls and only releases the
           Lunivect wrapper handle (required before `lnv_gpu_device_restore_gles3`).
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_DEVICE_LOST, LNV_ERR_UNSUPPORTED
        (non-GLES3 device or unsupported format/usage), or LNV_ERR_OUT_OF_MEMORY.
@stability experimental

#### `LnvGpuGles3FboImport`

```c
typedef struct LnvGpuGles3FboImport {
    uint32_t size;                 /* = sizeof(LnvGpuGles3FboImport) */
    uint32_t fbo;                  /* GLuint framebuffer object name owned by host (may be 0 or non-zero e.g. QOpenGLWidget) */
    uint32_t width;
    uint32_t height;
    LnvGpuFormat format;
    uint32_t sample_count;         /* 0 or 1 = non-MSAA (default 1u); otherwise only 2, 4, or 8 accepted (aligned with gpu.h); > caps.max_msaa_samples or unsupported returns LNV_ERR_UNSUPPORTED */
    bool y_up;                     /* true for standard GL bottom-left FBOs */
    const char *debug_name;        /* optional, copied */
} LnvGpuGles3FboImport;
```

#### `lnv_gpu_gles3_fbo_import_default`

```c
LNV_INLINE LnvGpuGles3FboImport lnv_gpu_gles3_fbo_import_default(void)
;
```

#### `lnv_gpu_texture_import_gles3_fbo`

```c
LNV_MUST_CHECK LNV_API LnvResult lnv_gpu_texture_import_gles3_fbo(LnvGpuDevice *device,
                                                                  const LnvGpuGles3FboImport *import,
                                                                  LnvGpuTexture *out_texture);
```

Wrap a host-owned framebuffer object (e.g. Qt QOpenGLWidget::defaultFramebufferObject() or
Android GLSurfaceView FBO) as a color-only, write-only RENDER_TARGET LnvGpuTexture handle (ADR-0020 OQ-4).
`width`, `height`, `format`, and `sample_count` are guaranteed by the host (same Debug-only
active-context `glGetError()` contract as `lnv_gpu_texture_import_gles3`, never queried
during lost cleanup). `sample_count` accepts 0/1 (non-MSAA) or 2/4/8 (aligned with `gpu.h`);
any other value returns `LNV_ERR_INVALID_ARGUMENT`, and values exceeding device MSAA support
return `LNV_ERR_UNSUPPORTED`.
Rendering that requires depth/stencil must render to a Lunivect-owned target first and composite;
pairing an imported FBO with a Lunivect depth texture in the same render pass returns LNV_ERR_UNSUPPORTED.
@thread owner thread (with the imported GL/GLES3 context current)
@ownership Host keeps ownership of `import->fbo`; Lunivect never deletes it.
           During normal active operation, the host MUST keep `import->fbo` alive until
           `lnv_gpu_texture_destroy` completes. Lost exception: once `lnv_gpu_device_lost`
           is called, `import->fbo` need not remain alive or current; `lnv_gpu_texture_destroy`
           makes zero GL calls and only releases the wrapper handle (required before restore).
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT (incl. invalid sample_count outside {0,1,2,4,8}),
        LNV_ERR_DEVICE_LOST, LNV_ERR_UNSUPPORTED (incl. sample_count > max_msaa_samples),
        or LNV_ERR_OUT_OF_MEMORY.
@stability experimental

## `lunivect/gpu_metal.h`

Lunivect GPU - Metal specifics: importing a host device (Embedded mode), recording into the
host's command buffer, importing host textures, and native access (RFC-0006, ADR-0012).
SPDX-License-Identifier: MIT

Pure C17/C++17: includes no Apple system headers. Native Metal objects are passed as void *
(each comment names the Objective-C protocol type). Definitions are compiled only on Apple
platforms with the Metal backend enabled; other platforms can still include this header.
Ownership rules: docs/architecture/05-context-and-embedding.md §3 and §4.1.
@stability stable

#### `LnvGpuMetalImport`

```c
typedef struct LnvGpuMetalImport {
    uint32_t size;                 /* = sizeof(LnvGpuMetalImport) */
    void *device;                  /* id<MTLDevice>: retained while imported, released on destroy */
    uint32_t flags;                /* 0 */
} LnvGpuMetalImport;
```

#### `lnv_gpu_metal_import_default`

```c
LNV_INLINE LnvGpuMetalImport lnv_gpu_metal_import_default(void)
;
```

@thread any-thread @ownership None. @return A zeroed LnvGpuMetalImport with `size` set. @stability experimental

#### `lnv_gpu_device_import_metal`

```c
LNV_MUST_CHECK LNV_API LnvResult lnv_gpu_device_import_metal(LnvContext *ctx, const LnvGpuMetalImport *import,
                                                             const LnvGpuDeviceDesc *desc, LnvGpuDevice **out_device);
```

Wrap a host's Metal device (Embedded mode, 05-context §4.1). Lunivect never creates a command
queue, never commits and never waits: in every frame it records into the command buffer the host
passes to lnv_gpu_metal_set_command_buffer, and the host reports completion with
lnv_gpu_frame_completed (from the owner thread; a completed handler of the host's must forward it).
Swapchains are the host's business: lnv_gpu_swapchain_create returns LNV_ERR_UNSUPPORTED; to draw
into a drawable, import its texture (lnv_gpu_texture_import_metal).
@param desc Optional (frames_in_flight, upload_ring_size); backend and flags are ignored.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_UNSUPPORTED (the device lacks what Lunivect needs:
        MTLGPUFamilyMac2 on macOS, MTLGPUFamilyApple4 on iOS), LNV_ERR_OUT_OF_MEMORY.
@ownership Lunivect retains `device` until lnv_gpu_device_destroy. The host must make the GPU idle
           (every command buffer that holds Lunivect's work completed) before lnv_gpu_device_destroy.
@thread owner thread of `ctx`

#### `lnv_gpu_metal_set_command_buffer`

```c
LNV_API LnvResult lnv_gpu_metal_set_command_buffer(LnvGpuDevice *device, void *command_buffer);
```

Embedded mode: the command buffer the open frame records into (id<MTLCommandBuffer>, borrowed).
Call after lnv_gpu_begin_frame and before the frame's first lnv_gpu_submit; it may be replaced
within the frame. Lunivect creates and ends its own render and blit encoders on it during
lnv_gpu_submit and lnv_gpu_end_frame, so no encoder of the host's may be open on it during those
calls. The host commits it after lnv_gpu_end_frame (or later), never before.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT (NULL, or not an imported Metal device),
        LNV_ERR_PRECONDITION (no open frame).
@ownership Borrowed for the current open frame; not retained by Lunivect.
@thread owner thread

#### `lnv_gpu_device_restore_metal`

```c
LNV_API LnvResult lnv_gpu_device_restore_metal(LnvGpuDevice *device, const LnvGpuMetalImport *import);
```

Embedded mode, after lnv_gpu_device_lost: adopt the host's new device and recreate every live
object on it (RFC-0001, 05-context §4.2). Imported textures must have been destroyed first.
@return LNV_OK; LNV_ERR_INVALID_ARGUMENT; LNV_ERR_PRECONDITION (lnv_gpu_device_lost was not called,
        a frame is open, or imported textures are still alive); LNV_ERR_UNSUPPORTED (not an imported
        Metal device, or the new device lacks what Lunivect needs: then it stays lost, nothing leaks).
@ownership As lnv_gpu_device_import_metal for the new device; the old one is released.
@thread owner thread

#### `LnvGpuMetalTextureImport`

```c
typedef struct LnvGpuMetalTextureImport {
    uint32_t size;                 /* = sizeof(LnvGpuMetalTextureImport) */
    void *texture;                 /* id<MTLTexture>: retained while imported, released on destroy */
    LnvGpuTextureUsage usage;      /* RENDER_TARGET, SAMPLED, COPY_SRC, COPY_DST; within what the texture allows */
    const char *debug_name;        /* optional, copied */
} LnvGpuMetalTextureImport;
```

#### `lnv_gpu_metal_texture_import_default`

```c
LNV_INLINE LnvGpuMetalTextureImport lnv_gpu_metal_texture_import_default(void)
;
```

@thread any-thread
@ownership None.
@return A zeroed LnvGpuMetalTextureImport with `size` set, for a texture that is only sampled.
@stability experimental

#### `lnv_gpu_texture_import_metal`

```c
LNV_MUST_CHECK LNV_API LnvResult lnv_gpu_texture_import_metal(LnvGpuDevice *device, const LnvGpuMetalTextureImport *import,
                                                              LnvGpuTexture *out_texture);
```

Wrap a texture of this device as a Lunivect texture; works on standalone and imported Metal
devices. It must be MTLTextureType2D, one sample, in a pixel format Lunivect knows; the format,
size and mip count are read from the texture. `usage` must be allowed by the texture:
RENDER_TARGET needs MTLTextureUsageRenderTarget, SAMPLED needs MTLTextureUsageShaderRead, and a
framebufferOnly texture (a CAMetalLayer drawable by default) allows RENDER_TARGET only.
Destroy with lnv_gpu_texture_destroy: that releases Lunivect's reference, never more.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_UNSUPPORTED (not a Metal device, another device's
        texture, an unknown pixel format, another texture type or sample count, or `usage` not allowed),
        LNV_ERR_OUT_OF_MEMORY, LNV_ERR_DEVICE_LOST.
@ownership Lunivect retains `texture` until the texture's retirement finishes after lnv_gpu_texture_destroy.
@thread owner thread

#### `lnv_gpu_metal_device`

```c
LNV_API void *lnv_gpu_metal_device(const LnvGpuDevice *device);
```

The device's id<MTLDevice>.
@return Borrowed id<MTLDevice>, or NULL if `device` is NULL or not a Metal device.
@ownership Borrowed (not retained).
@thread owner thread

#### `lnv_gpu_metal_command_queue`

```c
LNV_API void *lnv_gpu_metal_command_queue(const LnvGpuDevice *device);
```

The device's id<MTLCommandQueue>.
@return Borrowed id<MTLCommandQueue>, or NULL if `device` is NULL, not a Metal device, or imported.
@ownership Borrowed (not retained).
@thread owner thread

## `lunivect/gpu_vulkan.h`

Lunivect GPU - Vulkan specifics: importing a host device (Embedded mode), recording into the
host's command buffer, importing host images, and native access.
SPDX-License-Identifier: MIT

Includes <vulkan/vulkan_core.h>; Lunivect builds and installs the Vulkan-Headers it was
built with (third_party/MANIFEST.json). Ownership rules: docs/architecture/05-context-and-embedding.md
§3 and §4.1.
@stability stable (except LnvGpuVulkanAhbPlaneImport and lnv_gpu_texture_import_vulkan_ahb_plane: @stability experimental)

```c
#define LNV_GPU_VULKAN_IMPORT_DYNAMIC_RENDERING 0x1u   /* dynamicRendering (Vulkan 1.3 or VK_KHR_dynamic_rendering) */
#define LNV_GPU_VULKAN_IMPORT_SAMPLER_ANISOTROPY 0x2u  /* samplerAnisotropy: samplers with max_anisotropy > 1 */
#define LNV_GPU_VULKAN_IMPORT_INDEPENDENT_BLEND 0x4u   /* independentBlend: different blend states per color target */
```

What the host enabled on its device. Vulkan cannot report enabled features afterwards, so the
host states them. DYNAMIC_RENDERING is required.

#### `LnvGpuVulkanImport`

```c
typedef struct LnvGpuVulkanImport {
    uint32_t size;                                   /* = sizeof(LnvGpuVulkanImport) */
    PFN_vkGetInstanceProcAddr get_instance_proc_addr; /* the loader entry point the host uses */
    VkInstance instance;                             /* borrowed */
    VkPhysicalDevice physical_device;
    VkDevice device;                                 /* borrowed */
    uint32_t queue_family;                           /* family of the queue the host submits Lunivect's work on */
    uint32_t api_version;                            /* VkApplicationInfo::apiVersion of the host's instance, >= 1.1 */
    const char *const *enabled_device_extensions;    /* extensions the host enabled on `device` */
    uint32_t enabled_device_extension_count;
    uint32_t flags;                                  /* LNV_GPU_VULKAN_IMPORT_* */
} LnvGpuVulkanImport;
```

#### `lnv_gpu_vulkan_import_default`

```c
LNV_INLINE LnvGpuVulkanImport lnv_gpu_vulkan_import_default(void)
;
```

@thread any-thread @ownership None. @return A zeroed LnvGpuVulkanImport with `size` set. @stability experimental

#### `lnv_gpu_device_import_vulkan`

```c
LNV_MUST_CHECK LNV_API LnvResult lnv_gpu_device_import_vulkan(LnvContext *ctx, const LnvGpuVulkanImport *import,
                                                              const LnvGpuDeviceDesc *desc, LnvGpuDevice **out_device);
```

Wrap a host's Vulkan device (Embedded mode, 05-context §4.1). Lunivect never submits to a
queue and never waits: in every frame it records into the command buffer the host passes to
lnv_gpu_vulkan_set_command_buffer, and the host reports completion with lnv_gpu_frame_completed.
Swapchains are the host's business: lnv_gpu_swapchain_create returns LNV_ERR_UNSUPPORTED.
@param desc Optional (frames_in_flight, upload_ring_size); backend and flags are ignored.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_UNSUPPORTED (api_version below 1.1, or no
        dynamic rendering), LNV_ERR_OUT_OF_MEMORY.
@ownership The host keeps owning instance and device; they must outlive the Lunivect device,
           and the host must make the GPU idle before lnv_gpu_device_destroy.
@thread owner thread of `ctx`

#### `lnv_gpu_vulkan_set_command_buffer`

```c
LNV_API LnvResult lnv_gpu_vulkan_set_command_buffer(LnvGpuDevice *device, VkCommandBuffer command_buffer);
```

Embedded mode: the command buffer the open frame records into. Call after lnv_gpu_begin_frame
and before the frame's first lnv_gpu_submit. It must stay in the recording state, outside any
render pass, until lnv_gpu_end_frame; Lunivect records its uploads, layout transitions and
rendering into it and never begins, ends or submits it. The host submits it on `queue_family`.
@ownership Borrows `device` and `command_buffer` until `lnv_gpu_end_frame`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT (NULL, or not an imported Vulkan device),
        LNV_ERR_PRECONDITION (no open frame).
@thread owner thread

#### `LnvGpuVulkanImageImport`

```c
typedef struct LnvGpuVulkanImageImport {
    uint32_t size;                 /* = sizeof(LnvGpuVulkanImageImport) */
    VkImage image;                 /* borrowed: 2D, one array layer, one sample; must outlive the texture */
    LnvGpuFormat format;           /* the image's VkFormat must be this format's Vulkan equivalent */
    uint32_t width, height;
    uint32_t mip_levels;           /* 0 = 1 */
    LnvGpuTextureUsage usage;      /* RENDER_TARGET, SAMPLED, COPY_SRC, COPY_DST: what the image was created for */
    VkImageLayout initial_layout;  /* layout of the image whenever a lnv_gpu_submit that uses it starts */
    VkImageLayout final_layout;    /* layout Lunivect leaves it in at the end of that submit's commands */
    const char *debug_name;        /* optional, copied */
} LnvGpuVulkanImageImport;
```

#### `lnv_gpu_vulkan_image_import_default`

```c
LNV_INLINE LnvGpuVulkanImageImport lnv_gpu_vulkan_image_import_default(void)
;
```

@thread any-thread
@ownership None.
@return A zeroed LnvGpuVulkanImageImport with `size` set, for an RGBA8_UNORM texture that is only sampled. The two layouts have no default.
@stability experimental

#### `lnv_gpu_texture_import_vulkan`

```c
LNV_MUST_CHECK LNV_API LnvResult lnv_gpu_texture_import_vulkan(LnvGpuDevice *device, const LnvGpuVulkanImageImport *import,
                                                               LnvGpuTexture *out_texture);
```

Wrap a host image as a Lunivect texture (borrowed). Lunivect creates its own image views.
Every lnv_gpu_submit that uses the texture assumes it is in `initial_layout` and transitions it
to `final_layout` at the end; between those, Lunivect tracks the layout itself.
Destroy with lnv_gpu_texture_destroy: that releases Lunivect's views, never the image.
@ownership Borrows `import->image` (must outlive the texture); caller owns `*out_texture`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_UNSUPPORTED (not a Vulkan device, or the format
        lacks the features `usage` needs), LNV_ERR_OUT_OF_MEMORY, LNV_ERR_DEVICE_LOST.
@thread owner thread

#### `LnvGpuVulkanAhbPlaneImport`

```c
typedef struct LnvGpuVulkanAhbPlaneImport {
    uint32_t     size;             /* = sizeof(LnvGpuVulkanAhbPlaneImport) */
    void        *ahardware_buffer; /* borrowed AHardwareBuffer* (Android API 28+); retained via AHardwareBuffer_acquire */
    LnvGpuFormat view_format;      /* plane 0: R8_UNORM / R16_UNORM; plane 1: RG8_UNORM / RG16_UNORM */
    uint32_t     plane_index;      /* 0 (Y) or 1 (UV) */
    const char  *debug_name;       /* optional, copied */
    uint32_t     crop_x, crop_y;   /* the part that is a picture, in pixels of plane 0 (even numbers): decoders round the size up */
    uint32_t     width, height;    /* its size; 0 = the whole buffer. The texture of plane 1 is half as large, rounded up */
} LnvGpuVulkanAhbPlaneImport;
```

Descriptor for planar Android AHardwareBuffer import into Vulkan (RFC-0019 §2.4).
@stability experimental

#### `lnv_gpu_vulkan_ahb_plane_import_default`

```c
LNV_INLINE LnvGpuVulkanAhbPlaneImport lnv_gpu_vulkan_ahb_plane_import_default(void)
;
```

@thread any-thread @ownership None. @return A zeroed LnvGpuVulkanAhbPlaneImport with `size` set. @stability experimental

#### `lnv_gpu_texture_import_vulkan_ahb_plane`

```c
LNV_MUST_CHECK LNV_API LnvResult lnv_gpu_texture_import_vulkan_ahb_plane(LnvGpuDevice *device,
                                                                         const LnvGpuVulkanAhbPlaneImport *import,
                                                                         LnvGpuTexture *out_texture);
```

Import one planar shader-sampled view of an Android AHardwareBuffer (API 28+) into a Vulkan
LnvGpuDevice via VK_ANDROID_external_memory_android_hardware_buffer (ADR-0008, RFC-0019 §2.4).
A buffer of NV12 or P010 is read where it is. One in a layout that only the driver knows, which is what
decoders usually give, and a part of a buffer are copied by the GPU at the beginning of the next submit.
Either way the buffer must not be written until the frames that use the texture are complete: an AImage
goes back to its reader only then.
Returns LNV_ERR_UNSUPPORTED on non-Android platforms, non-Vulkan devices, when the device lacks support
for AHardwareBuffer (LnvGpuCaps::external_texture_nv12 == false), or when it cannot read the format of the
buffer (caller falls back to CPU upload).

@thread owner thread
@ownership Retains `ahardware_buffer` until GPU retirement after lnv_gpu_texture_destroy.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_UNSUPPORTED, LNV_ERR_OUT_OF_MEMORY,
        LNV_ERR_DEVICE_LOST, or LNV_ERR_WRONG_THREAD.
@stability experimental

#### `lnv_gpu_vulkan_instance`

```c
LNV_API VkInstance lnv_gpu_vulkan_instance(const LnvGpuDevice *device);
```

Native `VkInstance` (borrowed); `VK_NULL_HANDLE` if `device` is not a Vulkan device. @thread owner thread @ownership Borrowed from `device`. @return `VkInstance` or `VK_NULL_HANDLE`.

#### `lnv_gpu_vulkan_physical_device`

```c
LNV_API VkPhysicalDevice lnv_gpu_vulkan_physical_device(const LnvGpuDevice *device);
```

Native `VkPhysicalDevice` (borrowed); `VK_NULL_HANDLE` if `device` is not a Vulkan device. @thread owner thread @ownership Borrowed from `device`. @return `VkPhysicalDevice` or `VK_NULL_HANDLE`.

#### `lnv_gpu_vulkan_device`

```c
LNV_API VkDevice lnv_gpu_vulkan_device(const LnvGpuDevice *device);
```

Native `VkDevice` (borrowed); `VK_NULL_HANDLE` if `device` is not a Vulkan device. @thread owner thread @ownership Borrowed from `device`. @return `VkDevice` or `VK_NULL_HANDLE`.

#### `lnv_gpu_vulkan_queue_family`

```c
LNV_API uint32_t lnv_gpu_vulkan_queue_family(const LnvGpuDevice *device);
```

Native queue family index; `UINT32_MAX` if `device` is not a Vulkan device. @thread owner thread @ownership Borrows `device`. @return Queue family index or `UINT32_MAX`.
