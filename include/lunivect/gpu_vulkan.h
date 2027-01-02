/*
 * Lunivect GPU - Vulkan specifics: importing a host device (Embedded mode), recording into the
 * host's command buffer, importing host images, and native access.
 * SPDX-License-Identifier: MIT
 *
 * Includes <vulkan/vulkan_core.h>; Lunivect builds and installs the Vulkan-Headers it was
 * built with (third_party/MANIFEST.json). Ownership rules: docs/architecture/05-context-and-embedding.md
 * §3 and §4.1.
 * @stability stable (except LnvGpuVulkanAhbPlaneImport and lnv_gpu_texture_import_vulkan_ahb_plane: @stability experimental)
 */
#ifndef LUNIVECT_GPU_VULKAN_H
#define LUNIVECT_GPU_VULKAN_H

#include "lunivect/gpu.h"

#include <vulkan/vulkan_core.h>

LNV_EXTERN_C_BEGIN

/* What the host enabled on its device. Vulkan cannot report enabled features afterwards, so the
 * host states them. DYNAMIC_RENDERING is required. */
#define LNV_GPU_VULKAN_IMPORT_DYNAMIC_RENDERING 0x1u   /* dynamicRendering (Vulkan 1.3 or VK_KHR_dynamic_rendering) */
#define LNV_GPU_VULKAN_IMPORT_SAMPLER_ANISOTROPY 0x2u  /* samplerAnisotropy: samplers with max_anisotropy > 1 */
#define LNV_GPU_VULKAN_IMPORT_INDEPENDENT_BLEND 0x4u   /* independentBlend: different blend states per color target */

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

/** @thread any-thread @ownership None. @return A zeroed LnvGpuVulkanImport with `size` set. @stability experimental */
LNV_INLINE LnvGpuVulkanImport lnv_gpu_vulkan_import_default(void)
{
    LnvGpuVulkanImport d;
    memset(&d, 0, sizeof(d));
    d.size = (uint32_t)sizeof(d);
    return d;
}

/**
 * Wrap a host's Vulkan device (Embedded mode, 05-context §4.1). Lunivect never submits to a
 * queue and never waits: in every frame it records into the command buffer the host passes to
 * lnv_gpu_vulkan_set_command_buffer, and the host reports completion with lnv_gpu_frame_completed.
 * Swapchains are the host's business: lnv_gpu_swapchain_create returns LNV_ERR_UNSUPPORTED.
 * @param desc Optional (frames_in_flight, upload_ring_size); backend and flags are ignored.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_UNSUPPORTED (api_version below 1.1, or no
 *         dynamic rendering), LNV_ERR_OUT_OF_MEMORY.
 * @ownership The host keeps owning instance and device; they must outlive the Lunivect device,
 *            and the host must make the GPU idle before lnv_gpu_device_destroy.
 * @thread owner thread of `ctx`
 */
LNV_MUST_CHECK LNV_API LnvResult lnv_gpu_device_import_vulkan(LnvContext *ctx, const LnvGpuVulkanImport *import,
                                                              const LnvGpuDeviceDesc *desc, LnvGpuDevice **out_device);

/**
 * Embedded mode: the command buffer the open frame records into. Call after lnv_gpu_begin_frame
 * and before the frame's first lnv_gpu_submit. It must stay in the recording state, outside any
 * render pass, until lnv_gpu_end_frame; Lunivect records its uploads, layout transitions and
 * rendering into it and never begins, ends or submits it. The host submits it on `queue_family`.
 * @ownership Borrows `device` and `command_buffer` until `lnv_gpu_end_frame`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT (NULL, or not an imported Vulkan device),
 *         LNV_ERR_PRECONDITION (no open frame).
 * @thread owner thread
 */
LNV_API LnvResult lnv_gpu_vulkan_set_command_buffer(LnvGpuDevice *device, VkCommandBuffer command_buffer);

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

/**
 * @thread any-thread
 * @ownership None.
 * @return A zeroed LnvGpuVulkanImageImport with `size` set, for an RGBA8_UNORM texture that is only sampled. The two layouts have no default.
 * @stability experimental
 */
LNV_INLINE LnvGpuVulkanImageImport lnv_gpu_vulkan_image_import_default(void)
{
    LnvGpuVulkanImageImport d;
    memset(&d, 0, sizeof(d));
    d.size = (uint32_t)sizeof(d);
    d.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    d.usage = LNV_GPU_TEXTURE_SAMPLED;
    return d;
}

/**
 * Wrap a host image as a Lunivect texture (borrowed). Lunivect creates its own image views.
 * Every lnv_gpu_submit that uses the texture assumes it is in `initial_layout` and transitions it
 * to `final_layout` at the end; between those, Lunivect tracks the layout itself.
 * Destroy with lnv_gpu_texture_destroy: that releases Lunivect's views, never the image.
 * @ownership Borrows `import->image` (must outlive the texture); caller owns `*out_texture`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_UNSUPPORTED (not a Vulkan device, or the format
 *         lacks the features `usage` needs), LNV_ERR_OUT_OF_MEMORY, LNV_ERR_DEVICE_LOST.
 * @thread owner thread
 */
LNV_MUST_CHECK LNV_API LnvResult lnv_gpu_texture_import_vulkan(LnvGpuDevice *device, const LnvGpuVulkanImageImport *import,
                                                               LnvGpuTexture *out_texture);

/**
 * Descriptor for planar Android AHardwareBuffer import into Vulkan (RFC-0019 §2.4).
 * @stability experimental
 */
typedef struct LnvGpuVulkanAhbPlaneImport {
    uint32_t     size;             /* = sizeof(LnvGpuVulkanAhbPlaneImport) */
    void        *ahardware_buffer; /* borrowed AHardwareBuffer* (Android API 28+); retained via AHardwareBuffer_acquire */
    LnvGpuFormat view_format;      /* plane 0: R8_UNORM / R16_UNORM; plane 1: RG8_UNORM / RG16_UNORM */
    uint32_t     plane_index;      /* 0 (Y) or 1 (UV) */
    const char  *debug_name;       /* optional, copied */
    uint32_t     crop_x, crop_y;   /* the part that is a picture, in pixels of plane 0 (even numbers): decoders round the size up */
    uint32_t     width, height;    /* its size; 0 = the whole buffer. The texture of plane 1 is half as large, rounded up */
} LnvGpuVulkanAhbPlaneImport;

/** @thread any-thread @ownership None. @return A zeroed LnvGpuVulkanAhbPlaneImport with `size` set. @stability experimental */
LNV_INLINE LnvGpuVulkanAhbPlaneImport lnv_gpu_vulkan_ahb_plane_import_default(void)
{
    LnvGpuVulkanAhbPlaneImport d;
    memset(&d, 0, sizeof(d));
    d.size = (uint32_t)sizeof(d);
    return d;
}

/**
 * Import one planar shader-sampled view of an Android AHardwareBuffer (API 28+) into a Vulkan
 * LnvGpuDevice via VK_ANDROID_external_memory_android_hardware_buffer (ADR-0008, RFC-0019 §2.4).
 * A buffer of NV12 or P010 is read where it is. One in a layout that only the driver knows, which is what
 * decoders usually give, and a part of a buffer are copied by the GPU at the beginning of the next submit.
 * Either way the buffer must not be written until the frames that use the texture are complete: an AImage
 * goes back to its reader only then.
 * Returns LNV_ERR_UNSUPPORTED on non-Android platforms, non-Vulkan devices, when the device lacks support
 * for AHardwareBuffer (LnvGpuCaps::external_texture_nv12 == false), or when it cannot read the format of the
 * buffer (caller falls back to CPU upload).
 *
 * @thread owner thread
 * @ownership Retains `ahardware_buffer` until GPU retirement after lnv_gpu_texture_destroy.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_UNSUPPORTED, LNV_ERR_OUT_OF_MEMORY,
 *         LNV_ERR_DEVICE_LOST, or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_MUST_CHECK LNV_API LnvResult lnv_gpu_texture_import_vulkan_ahb_plane(LnvGpuDevice *device,
                                                                         const LnvGpuVulkanAhbPlaneImport *import,
                                                                         LnvGpuTexture *out_texture);

/** Native `VkInstance` (borrowed); `VK_NULL_HANDLE` if `device` is not a Vulkan device. @thread owner thread @ownership Borrowed from `device`. @return `VkInstance` or `VK_NULL_HANDLE`. */
LNV_API VkInstance lnv_gpu_vulkan_instance(const LnvGpuDevice *device);
/** Native `VkPhysicalDevice` (borrowed); `VK_NULL_HANDLE` if `device` is not a Vulkan device. @thread owner thread @ownership Borrowed from `device`. @return `VkPhysicalDevice` or `VK_NULL_HANDLE`. */
LNV_API VkPhysicalDevice lnv_gpu_vulkan_physical_device(const LnvGpuDevice *device);
/** Native `VkDevice` (borrowed); `VK_NULL_HANDLE` if `device` is not a Vulkan device. @thread owner thread @ownership Borrowed from `device`. @return `VkDevice` or `VK_NULL_HANDLE`. */
LNV_API VkDevice lnv_gpu_vulkan_device(const LnvGpuDevice *device);
/** Native queue family index; `UINT32_MAX` if `device` is not a Vulkan device. @thread owner thread @ownership Borrows `device`. @return Queue family index or `UINT32_MAX`. */
LNV_API uint32_t lnv_gpu_vulkan_queue_family(const LnvGpuDevice *device);

LNV_EXTERN_C_END

#endif /* LUNIVECT_GPU_VULKAN_H */
