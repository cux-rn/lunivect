/*
 * Lunivect GPU - Direct3D 11 specifics: importing a host device (Embedded mode) and native access.
 * SPDX-License-Identifier: MIT
 *
 * Windows only. The D3D11 types are forward-declared as structs, so this header does not pull in
 * <d3d11.h>; pass the host's ID3D11Device* / ID3D11DeviceContext* directly.
 * Ownership rules: docs/architecture/05-context-and-embedding.md §3.
 * @stability stable (except LnvGpuD3D11TexturePlaneImport and lnv_gpu_texture_import_d3d11_plane: @stability experimental)
 */
#ifndef LUNIVECT_GPU_D3D11_H
#define LUNIVECT_GPU_D3D11_H

#include "lunivect/gpu.h"

struct ID3D11Device;
struct ID3D11DeviceContext;
struct ID3D11Texture2D;

LNV_EXTERN_C_BEGIN

/* Import flags */
#define LNV_GPU_IMPORT_ASSUME_DIRTY 0x1u   /* skip saving/restoring the host's pipeline state around Lunivect work */

typedef struct LnvGpuD3D11Import {
    uint32_t size;                                 /* = sizeof(LnvGpuD3D11Import) */
    struct ID3D11Device *device;                   /* borrowed; AddRef'd while imported, Release'd on destroy */
    struct ID3D11DeviceContext *immediate_context; /* borrowed; Lunivect records on it on the calling thread */
    uint32_t flags;
} LnvGpuD3D11Import;

/** @thread any-thread @ownership None. @return A zeroed LnvGpuD3D11Import with `size` set. @stability experimental */
LNV_INLINE LnvGpuD3D11Import lnv_gpu_d3d11_import_default(void)
{
    LnvGpuD3D11Import d;
    memset(&d, 0, sizeof(d));
    d.size = (uint32_t)sizeof(d);
    return d;
}

/**
 * Wrap a host's D3D11 device. Lunivect records on the host's immediate context during
 * lnv_gpu_submit/lnv_gpu_end_frame. By default it saves the pipeline state it is about to change
 * and restores it afterwards (05-context §4.1, PRESERVE_STATE); LNV_GPU_IMPORT_ASSUME_DIRTY skips that.
 * Frame completion is tracked with event queries on that context, so no host report is needed.
 * @param desc Optional device options (frames_in_flight, upload_ring_size); backend and flags are ignored.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_UNSUPPORTED (feature level below 11_0, or the
 *         device lacks the D3D11.1 constant-buffer features Lunivect needs), LNV_ERR_OUT_OF_MEMORY.
 * @ownership The host keeps owning device and context; the host MUST NOT destroy them while the
 *            Lunivect device (or any resource created from it) is still alive — call
 *            lnv_gpu_device_destroy first.
 * @thread owner thread of `ctx`
 */
LNV_MUST_CHECK LNV_API LnvResult lnv_gpu_device_import_d3d11(LnvContext *ctx, const LnvGpuD3D11Import *import,
                                                             const LnvGpuDeviceDesc *desc, LnvGpuDevice **out_device);

/**
 * Embedded mode, after lnv_gpu_device_lost: adopt the host's new device and recreate every live
 * object on it (RFC-0001). Imported textures must have been destroyed first; import the host's new
 * textures afterwards. `import->flags` may differ from the original import.
 * @return LNV_OK; LNV_ERR_INVALID_ARGUMENT; LNV_ERR_PRECONDITION (lnv_gpu_device_lost was not called,
 *         a frame is open, or imported textures are still alive); LNV_ERR_UNSUPPORTED (not an imported
 *         D3D11 device, or the new device lacks what Lunivect needs: then it stays lost, nothing leaks).
 * @ownership As lnv_gpu_device_import_d3d11 for the new device and context.
 * @thread owner thread
 */
LNV_API LnvResult lnv_gpu_device_restore_d3d11(LnvGpuDevice *device, const LnvGpuD3D11Import *import);

typedef struct LnvGpuD3D11TextureImport {
    uint32_t size;                         /* = sizeof(LnvGpuD3D11TextureImport) */
    struct ID3D11Texture2D *texture;       /* borrowed: AddRef'd while imported, Release'd on destroy */
    LnvGpuTextureUsage usage;              /* RENDER_TARGET, SAMPLED, COPY_SRC, COPY_DST; within the bind flags */
    const char *debug_name;                /* optional, copied */
} LnvGpuD3D11TextureImport;

/**
 * @thread any-thread
 * @ownership None.
 * @return A zeroed LnvGpuD3D11TextureImport with `size` set, for a texture that is only sampled.
 * @stability experimental
 */
LNV_INLINE LnvGpuD3D11TextureImport lnv_gpu_d3d11_texture_import_default(void)
{
    LnvGpuD3D11TextureImport d;
    memset(&d, 0, sizeof(d));
    d.size = (uint32_t)sizeof(d);
    d.usage = LNV_GPU_TEXTURE_SAMPLED;
    return d;
}

/**
 * Wrap a host texture as a Lunivect texture. It must belong to this device and be 2D, one array
 * slice, one sample, in a format Lunivect knows (an sRGB or plain view of a TYPELESS format is not
 * supported). Lunivect creates its own views. Destroy with lnv_gpu_texture_destroy: that releases
 * Lunivect's views and reference, never the texture itself.
 * @ownership Retains `import->texture` until retirement after `lnv_gpu_texture_destroy`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_UNSUPPORTED (not a D3D11 device, an unknown format,
 *         or bind flags that do not allow `usage`), LNV_ERR_OUT_OF_MEMORY, LNV_ERR_DEVICE_LOST.
 * @thread owner thread
 */
LNV_MUST_CHECK LNV_API LnvResult lnv_gpu_texture_import_d3d11(LnvGpuDevice *device, const LnvGpuD3D11TextureImport *import,
                                                              LnvGpuTexture *out_texture);

/**
 * Descriptor for planar NV12/P010 SRV import from a host D3D11 texture (RFC-0019 §2.2).
 * @stability experimental
 */
typedef struct LnvGpuD3D11TexturePlaneImport {
    uint32_t                size;        /* = sizeof(LnvGpuD3D11TexturePlaneImport) */
    struct ID3D11Texture2D *texture;     /* borrowed 1-slice NV12 or P010 texture with D3D11_BIND_SHADER_RESOURCE */
    LnvGpuFormat            view_format; /* plane 0: R8_UNORM (NV12) or R16_UNORM (P010);
                                          * plane 1: RG8_UNORM (NV12) or RG16_UNORM (P010) */
    uint32_t                plane_index; /* 0 (luma Y) or 1 (interleaved chroma UV) */
    const char             *debug_name;  /* optional, copied */
} LnvGpuD3D11TexturePlaneImport;

/** @thread any-thread @ownership None. @return A zeroed LnvGpuD3D11TexturePlaneImport with `size` set. @stability experimental */
LNV_INLINE LnvGpuD3D11TexturePlaneImport lnv_gpu_d3d11_texture_plane_import_default(void)
{
    LnvGpuD3D11TexturePlaneImport d;
    memset(&d, 0, sizeof(d));
    d.size = (uint32_t)sizeof(d);
    return d;
}

/**
 * Import one shader-resource plane view (Y or UV) of a single-slice D3D11 NV12 or P010 texture
 * belonging to `device` as a SAMPLED LnvGpuTexture (ADR-0008, RFC-0019 §2.2).
 * The source texture MUST have ArraySize == 1, SampleDesc.Count == 1, and D3D11_BIND_SHADER_RESOURCE.
 * Destroy with lnv_gpu_texture_destroy BEFORE calling lnv_gpu_device_recover / restore_d3d11.
 *
 * @thread owner thread
 * @ownership AddRefs `import->texture` until retirement after lnv_gpu_texture_destroy.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_UNSUPPORTED, LNV_ERR_OUT_OF_MEMORY,
 *         LNV_ERR_DEVICE_LOST, or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_MUST_CHECK LNV_API LnvResult lnv_gpu_texture_import_d3d11_plane(LnvGpuDevice *device,
                                                                    const LnvGpuD3D11TexturePlaneImport *import,
                                                                    LnvGpuTexture *out_texture);

/** The device's ID3D11Device (borrowed, no AddRef); NULL if `device` is not a D3D11 device. @thread owner thread @ownership Borrowed from `device`. @return `ID3D11Device *` or NULL. */
LNV_API struct ID3D11Device *lnv_gpu_d3d11_device(const LnvGpuDevice *device);
/** The immediate context Lunivect records on (borrowed); NULL if not a D3D11 device. @thread owner thread @ownership Borrowed from `device`. @return `ID3D11DeviceContext *` or NULL. */
LNV_API struct ID3D11DeviceContext *lnv_gpu_d3d11_context(const LnvGpuDevice *device);

LNV_EXTERN_C_END

#endif /* LUNIVECT_GPU_D3D11_H */
