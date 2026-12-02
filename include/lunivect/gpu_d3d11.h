/*
 * Lunivect GPU - Direct3D 11 specifics: importing a host device (Embedded mode) and native access.
 * SPDX-License-Identifier: MIT
 *
 * Windows only. The D3D11 types are forward-declared as structs, so this header does not pull in
 * <d3d11.h>; pass the host's ID3D11Device* / ID3D11DeviceContext* directly.
 * Ownership rules: docs/architecture/05-context-and-embedding.md §3.
 */
#ifndef LUNIVECT_GPU_D3D11_H
#define LUNIVECT_GPU_D3D11_H

#include "lunivect/gpu.h"

struct ID3D11Device;
struct ID3D11DeviceContext;

LNV_EXTERN_C_BEGIN

/* Import flags */
#define LNV_GPU_IMPORT_ASSUME_DIRTY 0x1u   /* skip saving/restoring the host's pipeline state around Lunivect work */

typedef struct LnvGpuD3D11Import {
    uint32_t size;                                 /* = sizeof(LnvGpuD3D11Import) */
    struct ID3D11Device *device;                   /* borrowed; AddRef'd while imported, Release'd on destroy */
    struct ID3D11DeviceContext *immediate_context; /* borrowed; Lunivect records on it on the calling thread */
    uint32_t flags;
} LnvGpuD3D11Import;

/**
 * Wrap a host's D3D11 device. Lunivect records on the host's immediate context during
 * lnv_gpu_submit/lnv_gpu_end_frame. By default it saves the pipeline state it is about to change
 * and restores it afterwards (05-context §4.1, PRESERVE_STATE); LNV_GPU_IMPORT_ASSUME_DIRTY skips that.
 * Frame completion is tracked with event queries on that context, so no host report is needed.
 * @param desc Optional device options (frames_in_flight, upload_ring_size); backend and flags are ignored.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_UNSUPPORTED (feature level below 11_0, or the
 *         device lacks the D3D11.1 constant-buffer features Lunivect needs), LNV_ERR_OUT_OF_MEMORY.
 * @ownership The host keeps owning device and context; they must outlive the Lunivect device.
 * @thread owner thread of `ctx`
 */
LNV_API LnvResult lnv_gpu_device_import_d3d11(LnvContext *ctx, const LnvGpuD3D11Import *import,
                                              const LnvGpuDeviceDesc *desc, LnvGpuDevice **out_device);

/** The device's ID3D11Device (borrowed, no AddRef); NULL if `device` is not a D3D11 device. */
LNV_API struct ID3D11Device *lnv_gpu_d3d11_device(const LnvGpuDevice *device);
/** The immediate context Lunivect records on (borrowed); NULL if not a D3D11 device. */
LNV_API struct ID3D11DeviceContext *lnv_gpu_d3d11_context(const LnvGpuDevice *device);

LNV_EXTERN_C_END

#endif /* LUNIVECT_GPU_D3D11_H */
