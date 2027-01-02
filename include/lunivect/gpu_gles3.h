/*
 * Lunivect GPU - OpenGL ES 3.0 / Desktop OpenGL 3.3 specifics: importing a host context
 * (Embedded mode), host texture / FBO import, and state-preservation contract.
 * SPDX-License-Identifier: MIT
 *
 * Ownership & current-context rules: ADR-0020 §6 and docs/architecture/05-context-and-embedding.md §3.
 * @stability experimental
 */
#ifndef LUNIVECT_GPU_GLES3_H
#define LUNIVECT_GPU_GLES3_H

#include "lunivect/gpu.h"

LNV_EXTERN_C_BEGIN

typedef uint32_t LnvGpuGles3ImportFlags;
/* Host resets its own GL state after Lunivect submits; skip glGet* save/restore around execute. */
#define LNV_GPU_GLES3_IMPORT_ASSUME_DIRTY 0x1u

typedef void *(*LnvGpuGles3GetProcAddress)(const char *name, void *user);

typedef struct LnvGpuGles3Import {
    uint32_t size;                              /* = sizeof(LnvGpuGles3Import) */
    LnvGpuGles3GetProcAddress get_proc_address; /* required: resolves GL / GLES3 entry points */
    void *get_proc_user;                        /* passed through to get_proc_address */
    LnvGpuGles3ImportFlags flags;               /* 0 = save & restore host GL state */
} LnvGpuGles3Import;

LNV_INLINE LnvGpuGles3Import lnv_gpu_gles3_import_default(void)
{
    LnvGpuGles3Import d;
    d.size = (uint32_t)sizeof(LnvGpuGles3Import);
    d.get_proc_address = NULL;
    d.get_proc_user = NULL;
    d.flags = 0u;
    return d;
}

/**
 * Wrap a host's current OpenGL ES 3.0+ or desktop OpenGL 3.3 Core context.
 * By default saves and restores the host GL state documented in ADR-0020 §6.2 around
 * execute/resource calls; LNV_GPU_GLES3_IMPORT_ASSUME_DIRTY skips state save/restore.
 * @thread owner thread of `ctx` (with the host GL/GLES3 context current)
 * @ownership Borrows `ctx` and `import`. During normal active operation (until
 *            `lnv_gpu_device_lost` or `lnv_gpu_device_destroy`), the host MUST keep the
 *            associated GL/GLES3 context alive and current on this thread for every GPU call.
 *            Exception on loss: the host may destroy/unbind the old context before calling
 *            `lnv_gpu_device_lost`; `lnv_gpu_device_lost` itself and all destroy calls while
 *            lost (including `lnv_gpu_device_destroy`) make zero GL calls and do not require
 *            the old context to remain alive or current.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_UNSUPPORTED (context version below
 *         GLES 3.0 / GL 3.3 Core or required entry points missing), or LNV_ERR_OUT_OF_MEMORY.
 * @stability experimental
 */
LNV_MUST_CHECK LNV_API LnvResult lnv_gpu_device_import_gles3(LnvContext *ctx, const LnvGpuGles3Import *import,
                                                             const LnvGpuDeviceDesc *desc, LnvGpuDevice **out_device);

/**
 * Embedded mode, after lnv_gpu_device_lost: adopt the host's new current GL/GLES3 context
 * and recreate live Lunivect objects (RFC-0001). All old imported texture/FBO wrappers must
 * be destroyed via `lnv_gpu_texture_destroy` first (which makes zero GL calls while lost).
 * GL calls during restore target ONLY the new current context. If restore succeeds, the device
 * returns to the normal active current-context contract; if restore fails (e.g. unsupported
 * context, missing entry points, or OOM while recreating live resources), temporary objects
 * created during the attempt are cleaned up and the device remains in the lost state so the
 * host may retry `lnv_gpu_device_restore_gles3` or call `lnv_gpu_device_destroy`.
 * @thread owner thread (with the new host GL/GLES3 context current)
 * @ownership Borrows `device` and `import`; on LNV_OK, establishes the same active-phase
 *            context contract as `lnv_gpu_device_import_gles3` for the new context.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION (not lost, frame open, or
 *         imported textures/FBOs still alive), LNV_ERR_UNSUPPORTED, LNV_ERR_OUT_OF_MEMORY,
 *         or LNV_ERR_DEVICE_LOST (backend/resource recreation error propagated per recovery.c).
 * @stability experimental
 */
LNV_API LnvResult lnv_gpu_device_restore_gles3(LnvGpuDevice *device, const LnvGpuGles3Import *import);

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

LNV_INLINE LnvGpuGles3TextureImport lnv_gpu_gles3_texture_import_default(void)
{
    LnvGpuGles3TextureImport d;
    d.size = (uint32_t)sizeof(LnvGpuGles3TextureImport);
    d.texture = 0u;
    d.width = 0u;
    d.height = 0u;
    d.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    d.usage = LNV_GPU_TEXTURE_SAMPLED;
    d.y_up = true;
    d.debug_name = NULL;
    return d;
}

/**
 * Import a host-owned GLuint 2D texture into a GLES3/GL33 LnvGpuDevice.
 * Note: OpenGL ES 3.0 has no `glGetTexLevelParameter`; `width`, `height`, and `format` are
 * guaranteed by the host. A mismatch may produce visual artifacts or GL errors, never CPU
 * out-of-bounds memory access. Debug builds check `glGetError()` only while the device is
 * active with a valid current context (draining/logging any pre-existing host error first,
 * and never querying GL during lost-state cleanup).
 * @thread owner thread (with the imported GL/GLES3 context current)
 * @ownership Host keeps ownership of `import->texture`; Lunivect never deletes it.
 *            During normal active operation, the host MUST keep `import->texture` alive
 *            until `lnv_gpu_texture_destroy` completes. Lost exception: once the device is
 *            marked lost via `lnv_gpu_device_lost`, `import->texture` need not remain alive
 *            or current; `lnv_gpu_texture_destroy` makes zero GL calls and only releases the
 *            Lunivect wrapper handle (required before `lnv_gpu_device_restore_gles3`).
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_DEVICE_LOST, LNV_ERR_UNSUPPORTED
 *         (non-GLES3 device or unsupported format/usage), or LNV_ERR_OUT_OF_MEMORY.
 * @stability experimental
 */
LNV_MUST_CHECK LNV_API LnvResult lnv_gpu_texture_import_gles3(LnvGpuDevice *device,
                                                              const LnvGpuGles3TextureImport *import,
                                                              LnvGpuTexture *out_texture);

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

LNV_INLINE LnvGpuGles3FboImport lnv_gpu_gles3_fbo_import_default(void)
{
    LnvGpuGles3FboImport d;
    d.size = (uint32_t)sizeof(LnvGpuGles3FboImport);
    d.fbo = 0u;
    d.width = 0u;
    d.height = 0u;
    d.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    d.sample_count = 1u;
    d.y_up = true;
    d.debug_name = NULL;
    return d;
}

/**
 * Wrap a host-owned framebuffer object (e.g. Qt QOpenGLWidget::defaultFramebufferObject() or
 * Android GLSurfaceView FBO) as a color-only, write-only RENDER_TARGET LnvGpuTexture handle (ADR-0020 OQ-4).
 * `width`, `height`, `format`, and `sample_count` are guaranteed by the host (same Debug-only
 * active-context `glGetError()` contract as `lnv_gpu_texture_import_gles3`, never queried
 * during lost cleanup). `sample_count` accepts 0/1 (non-MSAA) or 2/4/8 (aligned with `gpu.h`);
 * any other value returns `LNV_ERR_INVALID_ARGUMENT`, and values exceeding device MSAA support
 * return `LNV_ERR_UNSUPPORTED`.
 * Rendering that requires depth/stencil must render to a Lunivect-owned target first and composite;
 * pairing an imported FBO with a Lunivect depth texture in the same render pass returns LNV_ERR_UNSUPPORTED.
 * @thread owner thread (with the imported GL/GLES3 context current)
 * @ownership Host keeps ownership of `import->fbo`; Lunivect never deletes it.
 *            During normal active operation, the host MUST keep `import->fbo` alive until
 *            `lnv_gpu_texture_destroy` completes. Lost exception: once `lnv_gpu_device_lost`
 *            is called, `import->fbo` need not remain alive or current; `lnv_gpu_texture_destroy`
 *            makes zero GL calls and only releases the wrapper handle (required before restore).
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT (incl. invalid sample_count outside {0,1,2,4,8}),
 *         LNV_ERR_DEVICE_LOST, LNV_ERR_UNSUPPORTED (incl. sample_count > max_msaa_samples),
 *         or LNV_ERR_OUT_OF_MEMORY.
 * @stability experimental
 */
LNV_MUST_CHECK LNV_API LnvResult lnv_gpu_texture_import_gles3_fbo(LnvGpuDevice *device,
                                                                  const LnvGpuGles3FboImport *import,
                                                                  LnvGpuTexture *out_texture);

LNV_EXTERN_C_END

#endif /* LUNIVECT_GPU_GLES3_H */
