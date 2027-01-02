/*
 * Lunivect GPU - Direct3D 12 specifics: importing a host device (Embedded mode), recording into
 * the host's graphics command list, importing host resources (incl. NV12/P010 planes), and native access.
 * SPDX-License-Identifier: MIT
 *
 * Windows only. The D3D12 COM interfaces are forward-declared as structs, so this header does not
 * pull in <d3d12.h> or <windows.h>; pass the host's ID3D12Device* / ID3D12GraphicsCommandList* /
 * ID3D12Resource* directly. Resource states use uint32_t (matching D3D12_RESOURCE_STATES bit values).
 * Ownership and command-list state rules: docs/architecture/05-context-and-embedding.md §3-§4.1
 * and docs/adr/0019-d3d12-backend-selection-and-embedding.md §6.
 * @stability stable (except LnvGpuD3D12TexturePlaneImport and lnv_gpu_texture_import_d3d12_plane: @stability experimental)
 */
#ifndef LUNIVECT_GPU_D3D12_H
#define LUNIVECT_GPU_D3D12_H

#include "lunivect/gpu.h"

struct ID3D12Device;
struct ID3D12CommandQueue;
struct ID3D12GraphicsCommandList;
struct ID3D12Resource;

LNV_EXTERN_C_BEGIN

/**
 * Host Direct3D 12 device import parameters (Embedded mode, ADR-0019 §6.1 & §8.2 Rev-OQ-1).
 * @stability stable
 */
typedef struct LnvGpuD3D12Import {
    uint32_t size;                     /* = sizeof(LnvGpuD3D12Import) (frozen LNV_GPU_D3D12_IMPORT_SIZE_1_0) */
    struct ID3D12Device *device;       /* borrowed; AddRef'd while imported, Release'd on destroy/lost */
    uint32_t node_mask;                /* 0 or 1u in 1.0 (single-GPU node 0 only); > 1u single-bit returns LNV_ERR_UNSUPPORTED */
    uint32_t flags;                    /* reserved, must be 0 in 1.0 */
    uint64_t timestamp_frequency;      /* optional host queue ticks/sec (0 = disable GPU timestamps; Rev-OQ-1) */
} LnvGpuD3D12Import;

/** @thread any-thread @ownership None. @return A zeroed LnvGpuD3D12Import with `size` set. @stability experimental */
LNV_INLINE LnvGpuD3D12Import lnv_gpu_d3d12_import_default(void)
{
    LnvGpuD3D12Import d;
    memset(&d, 0, sizeof(d));
    d.size = (uint32_t)sizeof(d);
    return d;
}

/** Frozen 1.0 minimum byte size of LnvGpuD3D12Import (RFC-0021, ADR-0019 §6.1). Never update when appending 1.1+ fields. */
#if !defined(LNV_TEST_ALLOW_SIZE_1_0_OVERRIDE_) || !defined(LNV_GPU_D3D12_IMPORT_SIZE_1_0)
#  define LNV_GPU_D3D12_IMPORT_SIZE_1_0 ((uint32_t)LNV_SIZE_THROUGH(LnvGpuD3D12Import, timestamp_frequency))
#endif

/**
 * Wrap a host's Direct3D 12 device (Embedded mode, ADR-0019 §6.2).
 * Lunivect never creates a command queue, never closes or submits the host command list, and never
 * waits on a fence: in every frame it records into the open ID3D12GraphicsCommandList passed to
 * lnv_gpu_d3d12_set_command_list, and the host reports completion with lnv_gpu_frame_completed.
 * Swapchains are owned by the host (lnv_gpu_swapchain_create returns LNV_ERR_UNSUPPORTED).
 * During lnv_gpu_submit Lunivect binds its own descriptor heaps and pipeline state on the host
 * command list; the host MUST re-bind its own descriptor heaps and pipeline state before issuing
 * further host draws after lnv_gpu_submit returns.
 * Validates Shader Model >= 6.0, adapter LUID resolution for D3D12MA, and node_mask.
 *
 * @param desc Optional device options (frames_in_flight, upload_ring_size); backend and flags are ignored.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT (NULL arguments, invalid size, non-zero flags, or multi-bit node_mask),
 *         LNV_ERR_UNSUPPORTED (D3D12 backend not built, Shader Model < 6.0, adapter LUID resolution failed,
 *         or node_mask > 1u in 1.0), LNV_ERR_OUT_OF_MEMORY, LNV_ERR_WRONG_THREAD.
 * @ownership The host keeps owning `import->device`; Lunivect AddRefs it until lnv_gpu_device_destroy
 *            or lnv_gpu_device_lost. The host MUST NOT destroy the device while Lunivect holds it, and
 *            MUST wait for GPU work referencing Lunivect resources to finish before lnv_gpu_device_destroy.
 * @thread owner thread of `ctx`
 * @stability stable
 */
LNV_MUST_CHECK LNV_API LnvResult lnv_gpu_device_import_d3d12(LnvContext *ctx, const LnvGpuD3D12Import *import,
                                                             const LnvGpuDeviceDesc *desc, LnvGpuDevice **out_device);

/**
 * Embedded mode, after lnv_gpu_device_lost: adopt the host's new ID3D12Device and recreate every
 * live Lunivect object on it (RFC-0001, ADR-0019 §6.2). Imported textures must have been destroyed
 * first; import the host's new resources afterwards.
 *
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION (lnv_gpu_device_lost was not called,
 *         a frame is open, or imported textures are still alive), LNV_ERR_UNSUPPORTED (not an imported
 *         D3D12 device, or the new device fails SM 6.0 / adapter LUID / node_mask validation: the device
 *         stays lost and nothing leaks), LNV_ERR_OUT_OF_MEMORY, LNV_ERR_WRONG_THREAD.
 * @ownership As lnv_gpu_device_import_d3d12 for the new device.
 * @thread owner thread
 * @stability stable
 */
LNV_API LnvResult lnv_gpu_device_restore_d3d12(LnvGpuDevice *device, const LnvGpuD3D12Import *import);

/**
 * Embedded mode: set the open ID3D12GraphicsCommandList that subsequent lnv_gpu_submit calls in
 * the open frame record into (ADR-0019 §6.2). Call after lnv_gpu_begin_frame and before the frame's
 * first lnv_gpu_submit; may be called again between submits in the same frame to switch command
 * lists. The command list must remain open and outside any render/compute pass until lnv_gpu_submit
 * returns; Lunivect never resets, closes, or executes it. Calling lnv_gpu_submit without an active
 * command list returns LNV_ERR_PRECONDITION.
 *
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT (`device` or `cmd_list` is NULL, or not an imported D3D12 device),
 *         LNV_ERR_PRECONDITION (no open frame), LNV_ERR_DEVICE_LOST, LNV_ERR_WRONG_THREAD.
 * @ownership Borrows `cmd_list` until replaced or until lnv_gpu_end_frame; no AddRef/Release.
 * @thread owner thread
 * @stability stable
 */
LNV_API LnvResult lnv_gpu_d3d12_set_command_list(LnvGpuDevice *device, struct ID3D12GraphicsCommandList *cmd_list);

/**
 * Descriptor for importing a host ID3D12Resource as a 2D LnvGpuTexture (ADR-0019 §6.1).
 * @stability stable
 */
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

/**
 * @thread any-thread
 * @ownership None.
 * @return A zeroed LnvGpuD3D12TextureImport with `size` set, for an RGBA8_UNORM texture that is only sampled, in the state COMMON before and after.
 * @stability experimental
 */
LNV_INLINE LnvGpuD3D12TextureImport lnv_gpu_d3d12_texture_import_default(void)
{
    LnvGpuD3D12TextureImport d;
    memset(&d, 0, sizeof(d));
    d.size = (uint32_t)sizeof(d);
    d.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    d.usage = LNV_GPU_TEXTURE_SAMPLED;
    return d;
}

/** Frozen 1.0 minimum byte size of LnvGpuD3D12TextureImport (RFC-0021, ADR-0019 §6.1). */
#if !defined(LNV_TEST_ALLOW_SIZE_1_0_OVERRIDE_) || !defined(LNV_GPU_D3D12_TEXTURE_IMPORT_SIZE_1_0)
#  define LNV_GPU_D3D12_TEXTURE_IMPORT_SIZE_1_0 ((uint32_t)LNV_SIZE_THROUGH(LnvGpuD3D12TextureImport, debug_name))
#endif

/**
 * Wrap a host 2D ID3D12Resource (single array slice, sample_count == 1) as a Lunivect texture
 * (usable on both standalone and imported D3D12 devices). Validates GetDesc() dimensions, mip count,
 * sample count, format (explicitly allowing RGBA8/BGRA8_UNORM_SRGB views on RGBA8/BGRA8_UNORM
 * Flip Model swapchain buffers), and D3D12_RESOURCE_FLAGS against `usage`.
 * Every lnv_gpu_submit that touches the texture assumes it begins in `initial_state` and emits a
 * barrier restoring it to `final_state` before returning. Destroy with lnv_gpu_texture_destroy
 * before device loss recovery.
 *
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_UNSUPPORTED (not a D3D12 device, unsupported
 *         resource dimensions/format/flags), LNV_ERR_OUT_OF_MEMORY, LNV_ERR_DEVICE_LOST, LNV_ERR_WRONG_THREAD.
 * @ownership AddRefs `import->resource` until GPU retirement after lnv_gpu_texture_destroy.
 * @thread owner thread
 * @stability stable
 */
LNV_MUST_CHECK LNV_API LnvResult lnv_gpu_texture_import_d3d12(LnvGpuDevice *device, const LnvGpuD3D12TextureImport *import,
                                                              LnvGpuTexture *out_texture);

/**
 * Descriptor for planar NV12/P010 SRV zero-copy import from a host ID3D12Resource (ADR-0019 §6.1, RFC-0019).
 * @stability experimental
 */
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

/** @thread any-thread @ownership None. @return A zeroed LnvGpuD3D12TexturePlaneImport with `size` set. @stability experimental */
LNV_INLINE LnvGpuD3D12TexturePlaneImport lnv_gpu_d3d12_texture_plane_import_default(void)
{
    LnvGpuD3D12TexturePlaneImport d;
    memset(&d, 0, sizeof(d));
    d.size = (uint32_t)sizeof(d);
    return d;
}

/** Frozen 1.0 minimum byte size of LnvGpuD3D12TexturePlaneImport (RFC-0021, ADR-0019 §6.1). */
#if !defined(LNV_TEST_ALLOW_SIZE_1_0_OVERRIDE_) || !defined(LNV_GPU_D3D12_TEXTURE_PLANE_IMPORT_SIZE_1_0)
#  define LNV_GPU_D3D12_TEXTURE_PLANE_IMPORT_SIZE_1_0 ((uint32_t)LNV_SIZE_THROUGH(LnvGpuD3D12TexturePlaneImport, debug_name))
#endif

/**
 * Import one planar shader-resource view (Y plane 0 or UV plane 1) of a single-slice D3D12 NV12 or
 * P010 resource as a SAMPLED LnvGpuTexture (ADR-0019 §6.1, OQ-3).
 * Transitions ONLY the imported `plane_index` subresource (never `ALL_SUBRESOURCES`) between
 * `initial_state` and `final_state` on each lnv_gpu_submit that samples it.
 * Destroy with lnv_gpu_texture_destroy before calling lnv_gpu_device_recover / restore_d3d12.
 *
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_UNSUPPORTED (not a D3D12 device, unsupported
 *         source format/plane/flags), LNV_ERR_OUT_OF_MEMORY, LNV_ERR_DEVICE_LOST, LNV_ERR_WRONG_THREAD.
 * @ownership AddRefs `import->resource` until GPU retirement after lnv_gpu_texture_destroy.
 * @thread owner thread
 * @stability experimental
 */
LNV_MUST_CHECK LNV_API LnvResult lnv_gpu_texture_import_d3d12_plane(LnvGpuDevice *device,
                                                                    const LnvGpuD3D12TexturePlaneImport *import,
                                                                    LnvGpuTexture *out_texture);

/**
 * Return the device's underlying ID3D12Device (borrowed, no AddRef), or NULL if `device` is NULL,
 * lost/released, or not a D3D12 device.
 * @return Borrowed ID3D12Device*, or NULL.
 * @ownership Borrows `device`; do not Release the returned pointer.
 * @thread any-thread
 * @stability stable
 */
LNV_API struct ID3D12Device *lnv_gpu_d3d12_device(const LnvGpuDevice *device);

/**
 * Return the device's direct ID3D12CommandQueue (borrowed, no AddRef), or NULL if `device` is
 * NULL, lost/released, not a D3D12 device, or an imported (Embedded mode) D3D12 device.
 * @return Borrowed ID3D12CommandQueue*, or NULL.
 * @ownership Borrows `device`; do not Release the returned pointer.
 * @thread any-thread
 * @stability stable
 */
LNV_API struct ID3D12CommandQueue *lnv_gpu_d3d12_command_queue(const LnvGpuDevice *device);

LNV_EXTERN_C_END

#endif /* LUNIVECT_GPU_D3D12_H */
