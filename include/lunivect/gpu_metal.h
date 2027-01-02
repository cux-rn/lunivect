/*
 * Lunivect GPU - Metal specifics: importing a host device (Embedded mode), recording into the
 * host's command buffer, importing host textures, and native access (RFC-0006, ADR-0012).
 * SPDX-License-Identifier: MIT
 *
 * Pure C17/C++17: includes no Apple system headers. Native Metal objects are passed as void *
 * (each comment names the Objective-C protocol type). Definitions are compiled only on Apple
 * platforms with the Metal backend enabled; other platforms can still include this header.
 * Ownership rules: docs/architecture/05-context-and-embedding.md §3 and §4.1.
 * @stability stable
 */
#ifndef LUNIVECT_GPU_METAL_H
#define LUNIVECT_GPU_METAL_H

#include "lunivect/gpu.h"

LNV_EXTERN_C_BEGIN

/* Import flags: none yet; must be 0. */

typedef struct LnvGpuMetalImport {
    uint32_t size;                 /* = sizeof(LnvGpuMetalImport) */
    void *device;                  /* id<MTLDevice>: retained while imported, released on destroy */
    uint32_t flags;                /* 0 */
} LnvGpuMetalImport;

/** @thread any-thread @ownership None. @return A zeroed LnvGpuMetalImport with `size` set. @stability experimental */
LNV_INLINE LnvGpuMetalImport lnv_gpu_metal_import_default(void)
{
    LnvGpuMetalImport d;
    memset(&d, 0, sizeof(d));
    d.size = (uint32_t)sizeof(d);
    return d;
}

/**
 * Wrap a host's Metal device (Embedded mode, 05-context §4.1). Lunivect never creates a command
 * queue, never commits and never waits: in every frame it records into the command buffer the host
 * passes to lnv_gpu_metal_set_command_buffer, and the host reports completion with
 * lnv_gpu_frame_completed (from the owner thread; a completed handler of the host's must forward it).
 * Swapchains are the host's business: lnv_gpu_swapchain_create returns LNV_ERR_UNSUPPORTED; to draw
 * into a drawable, import its texture (lnv_gpu_texture_import_metal).
 * @param desc Optional (frames_in_flight, upload_ring_size); backend and flags are ignored.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_UNSUPPORTED (the device lacks what Lunivect needs:
 *         MTLGPUFamilyMac2 on macOS, MTLGPUFamilyApple4 on iOS), LNV_ERR_OUT_OF_MEMORY.
 * @ownership Lunivect retains `device` until lnv_gpu_device_destroy. The host must make the GPU idle
 *            (every command buffer that holds Lunivect's work completed) before lnv_gpu_device_destroy.
 * @thread owner thread of `ctx`
 */
LNV_MUST_CHECK LNV_API LnvResult lnv_gpu_device_import_metal(LnvContext *ctx, const LnvGpuMetalImport *import,
                                                             const LnvGpuDeviceDesc *desc, LnvGpuDevice **out_device);

/**
 * Embedded mode: the command buffer the open frame records into (id<MTLCommandBuffer>, borrowed).
 * Call after lnv_gpu_begin_frame and before the frame's first lnv_gpu_submit; it may be replaced
 * within the frame. Lunivect creates and ends its own render and blit encoders on it during
 * lnv_gpu_submit and lnv_gpu_end_frame, so no encoder of the host's may be open on it during those
 * calls. The host commits it after lnv_gpu_end_frame (or later), never before.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT (NULL, or not an imported Metal device),
 *         LNV_ERR_PRECONDITION (no open frame).
 * @ownership Borrowed for the current open frame; not retained by Lunivect.
 * @thread owner thread
 */
LNV_API LnvResult lnv_gpu_metal_set_command_buffer(LnvGpuDevice *device, void *command_buffer);

/**
 * Embedded mode, after lnv_gpu_device_lost: adopt the host's new device and recreate every live
 * object on it (RFC-0001, 05-context §4.2). Imported textures must have been destroyed first.
 * @return LNV_OK; LNV_ERR_INVALID_ARGUMENT; LNV_ERR_PRECONDITION (lnv_gpu_device_lost was not called,
 *         a frame is open, or imported textures are still alive); LNV_ERR_UNSUPPORTED (not an imported
 *         Metal device, or the new device lacks what Lunivect needs: then it stays lost, nothing leaks).
 * @ownership As lnv_gpu_device_import_metal for the new device; the old one is released.
 * @thread owner thread
 */
LNV_API LnvResult lnv_gpu_device_restore_metal(LnvGpuDevice *device, const LnvGpuMetalImport *import);

typedef struct LnvGpuMetalTextureImport {
    uint32_t size;                 /* = sizeof(LnvGpuMetalTextureImport) */
    void *texture;                 /* id<MTLTexture>: retained while imported, released on destroy */
    LnvGpuTextureUsage usage;      /* RENDER_TARGET, SAMPLED, COPY_SRC, COPY_DST; within what the texture allows */
    const char *debug_name;        /* optional, copied */
} LnvGpuMetalTextureImport;

/**
 * @thread any-thread
 * @ownership None.
 * @return A zeroed LnvGpuMetalTextureImport with `size` set, for a texture that is only sampled.
 * @stability experimental
 */
LNV_INLINE LnvGpuMetalTextureImport lnv_gpu_metal_texture_import_default(void)
{
    LnvGpuMetalTextureImport d;
    memset(&d, 0, sizeof(d));
    d.size = (uint32_t)sizeof(d);
    d.usage = LNV_GPU_TEXTURE_SAMPLED;
    return d;
}

/**
 * Wrap a texture of this device as a Lunivect texture; works on standalone and imported Metal
 * devices. It must be MTLTextureType2D, one sample, in a pixel format Lunivect knows; the format,
 * size and mip count are read from the texture. `usage` must be allowed by the texture:
 * RENDER_TARGET needs MTLTextureUsageRenderTarget, SAMPLED needs MTLTextureUsageShaderRead, and a
 * framebufferOnly texture (a CAMetalLayer drawable by default) allows RENDER_TARGET only.
 * Destroy with lnv_gpu_texture_destroy: that releases Lunivect's reference, never more.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_UNSUPPORTED (not a Metal device, another device's
 *         texture, an unknown pixel format, another texture type or sample count, or `usage` not allowed),
 *         LNV_ERR_OUT_OF_MEMORY, LNV_ERR_DEVICE_LOST.
 * @ownership Lunivect retains `texture` until the texture's retirement finishes after lnv_gpu_texture_destroy.
 * @thread owner thread
 */
LNV_MUST_CHECK LNV_API LnvResult lnv_gpu_texture_import_metal(LnvGpuDevice *device, const LnvGpuMetalTextureImport *import,
                                                              LnvGpuTexture *out_texture);

/**
 * The device's id<MTLDevice>.
 * @return Borrowed id<MTLDevice>, or NULL if `device` is NULL or not a Metal device.
 * @ownership Borrowed (not retained).
 * @thread owner thread
 */
LNV_API void *lnv_gpu_metal_device(const LnvGpuDevice *device);

/**
 * The device's id<MTLCommandQueue>.
 * @return Borrowed id<MTLCommandQueue>, or NULL if `device` is NULL, not a Metal device, or imported.
 * @ownership Borrowed (not retained).
 * @thread owner thread
 */
LNV_API void *lnv_gpu_metal_command_queue(const LnvGpuDevice *device);

LNV_EXTERN_C_END

#endif /* LUNIVECT_GPU_METAL_H */
