/*
 * Lunivect GPU - Vulkan backend (T1-GPU-03).
 * SPDX-License-Identifier: MIT
 *
 * Implements lunivect/backend/gpu.h on Vulkan 1.1+ with dynamic rendering (Vulkan 1.3 or
 * VK_KHR_dynamic_rendering). Everything reaching this file has been validated by the common
 * layer; this file translates. Valid as C17 and as C++17.
 *
 * Notes:
 *  - Vulkan is called only through volk's per-instance/per-device tables (third_party/lnv_volk.h);
 *    memory comes from VMA. Both are vendored (third_party/MANIFEST.json).
 *  - Image layouts are tracked per mip level. Barriers are batched: one before each run of copy
 *    commands and one before each render pass (the pass is scanned ahead for the textures it
 *    samples). Every barrier waits for all earlier work (ALL_COMMANDS, MEMORY_WRITE), which is
 *    conservative and simple; RHI §3.2.
 *  - Descriptor sets come from per-frame descriptor pools, reset when the frame slot is reused.
 *  - Initial data of buffers and textures goes through staging memory and is copied at the start
 *    of the next execute, so standalone and embedded devices upload the same way.
 *  - NDC y points up as on D3D: viewports are flipped with a negative height (Vulkan 1.1 core).
 *  - Standalone: one queue, one command buffer per execute submitted at once, one fence per frame.
 *    Embedded (lnv_gpu_device_import_vulkan): everything is recorded into the host's command
 *    buffer; the host submits and reports frame completion.
 */
#include "../common/gpu_internal.h"
#include "../common/unseen.h"
#include "lunivect/core/overflow.h"
#include "lunivect/gpu_vulkan.h"

#if defined(_WIN32)
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include <windows.h>
#elif defined(__ANDROID__)
#  include <android/api-level.h>
#  include <android/hardware_buffer.h>
#  include <dlfcn.h>
#elif defined(LNV_PLATFORM_LINUX)
#  include <dlfcn.h>
#endif

#include "lnv_volk.h"
#include "vk_mem_alloc.h"

#if defined(__ANDROID__) && defined(VK_ANDROID_EXTERNAL_MEMORY_ANDROID_HARDWARE_BUFFER_EXTENSION_NAME)
#  define LNV_VK_HAS_ANDROID_AHB 1
#else
#  define LNV_VK_HAS_ANDROID_AHB 0
#endif

#include <stdio.h>
#include <string.h>

#if LNV_VK_HAS_ANDROID_AHB
#  include "shaders/generated/picture_plane.h"
#endif

#if VK_USE_64_BIT_PTR_DEFINES == 1
#  define LNV_VK_U64(h) ((uint64_t)(uintptr_t)(h))
#else
#  define LNV_VK_U64(h) ((uint64_t)(h))
#endif

#define LNV_VK_MAX_MIPS 16u
#define LNV_VK_ACQUIRE_RING (LNV_GPU_MAX_FRAMES_IN_FLIGHT + 1u)
#define LNV_VK_POOL_SETS 256u
#define LNV_VK_MAX_BARRIERS 64u
#define LNV_VK_NATIVE(p) ((LnvGpuNative)(uintptr_t)(p))
#define LNV_VK_PTR(T, n) ((T *)(uintptr_t)(n))
#define LNV_VK_ZERO(x) memset(&(x), 0, sizeof(x))

/* ==== Objects ==================================================================================== */

typedef struct LnvVkStaging_ {
    VkBuffer buffer;
    VmaAllocation alloc;
} LnvVkStaging_;

typedef struct LnvVkBuffer_ {
    VkBuffer buffer;
    VmaAllocation alloc;
    LnvGpuMemory memory;
    uint64_t size;
    unsigned char *mapped;         /* UPLOAD and READBACK */
    bool init_pending;
    LnvVkStaging_ init;
    uint64_t busy_frame;           /* last frame in which the backend itself wrote it (initial data) */
} LnvVkBuffer_;

typedef uint32_t LnvVkTexKind_;
#define LNV_VK_TEX_OWNED 0u
#define LNV_VK_TEX_SWAPCHAIN 1u
#define LNV_VK_TEX_IMPORTED 2u
#define LNV_VK_TEX_AHB_IMPORTED 3u

struct LnvVkSwapchain_;

typedef struct LnvVkTexture_ {
    LnvVkTexKind_ kind;
    VkImage image;
    VmaAllocation alloc;           /* owned images only */
#if LNV_VK_HAS_ANDROID_AHB
    VkDeviceMemory external_memory; /* LNV_VK_TEX_AHB_IMPORTED */
    AHardwareBuffer *ahb;           /* retained while imported */
    bool needs_foreign_acquire;     /* first transition acquires from FOREIGN/EXTERNAL (KI-159) */
    struct LnvVkTexture_ *picture;  /* an owned one: the plane is still to be copied out of this (init_pending) */
    float copy[6];                  /* and with these constants of picture_plane.hlsl */
    uint32_t picture_refs;          /* a picture: so many planes are still to be copied */
    uint32_t picture_kind;          /* and its place in LnvVk_::kinds */
#endif
    VkImageView view;              /* all mips, for sampling */
    VkImageView rt_view;           /* mip 0, for rendering */
    VkFormat vk_format;
    LnvGpuFormat format;
    LnvGpuTextureDimension dimension;
    uint32_t width, height, mips, layers, sample_count;
    VkImageLayout layout[LNV_VK_MAX_MIPS];
    VkImageLayout import_initial, import_final;
    uint64_t import_exec;          /* imported: execute in which the layout was last reset to import_initial */
    bool init_pending;
    LnvVkStaging_ init;
    uint64_t busy_frame;
    struct LnvVkSwapchain_ *swapchain;
} LnvVkTexture_;

#if LNV_VK_HAS_ANDROID_AHB
/* How pictures of a format are read whose layout only the driver knows. The numbers come out as they are stored. */
#define LNV_VK_PICTURE_KINDS 8u
typedef struct LnvVkPictureKind_ {
    uint64_t external;             /* VkExternalFormatANDROID; 0: `format` says it */
    VkFormat format;
    VkSamplerYcbcrConversion conversion;
    VkSampler sampler;
    VkDescriptorSetLayout set_layout;
    VkPipelineLayout layout;
    VkPipeline pipelines[4];       /* for textures of R8, RG8, R16, RG16 */
} LnvVkPictureKind_;
#endif

typedef struct LnvVkShader_ {
    VkShaderModule module;
    LnvGpuShaderStage stage;
    char *entry;
    size_t entry_size;
    uint32_t binding_count;
    LnvGpuBindingDecl bindings[LNV_GPU_MAX_SHADER_BINDINGS];
} LnvVkShader_;

typedef struct LnvVkPipeline_ {
    VkPipeline pipeline;
    VkPipelineLayout layout;
    VkDescriptorSetLayout set_layouts[LNV_GPU_MAX_BIND_GROUPS];
    uint32_t set_count;
    uint32_t binding_mask[LNV_GPU_MAX_BIND_GROUPS];
    LnvGpuBindingKind kind[LNV_GPU_MAX_BIND_GROUPS][LNV_GPU_MAX_BINDINGS_PER_GROUP];
} LnvVkPipeline_;

typedef struct LnvVkSwapchain_ {
    VkSurfaceKHR surface;
    VkSwapchainKHR swapchain;
    VkFormat vk_format;
    VkColorSpaceKHR color_space;
    LnvGpuFormat format;
    LnvGpuAlphaMode alpha_mode;
#if defined(LNV_PLATFORM_LINUX)
    LnvNativeSurfaceKind surface_kind;
    void *x11_dpy;
    uint64_t x11_win;
#endif
    VkPresentModeKHR mode;
    uint32_t width, height;        /* requested size; 0 = not presentable */
    uint32_t extent_w, extent_h;   /* size of the current images */
    uint32_t image_count;
    uint32_t image_cap;            /* allocated capacity of images and present_sem (KI-153) */
    LnvVkTexture_ *images;
    VkSemaphore *present_sem;
    VkSemaphore acquire_sem[LNV_VK_ACQUIRE_RING];
    uint32_t acquire_next;
    uint32_t current;              /* acquired image, UINT32_MAX if none */
    VkSemaphore current_wait;      /* acquire semaphore no submission has waited on yet */
    uint32_t stashed;              /* image acquired early by swapchain_wait (KI-2162), UINT32_MAX if none */
    VkSemaphore stashed_wait;      /* acquire semaphore for stashed image */
    bool stashed_suboptimal;       /* stashed acquire returned VK_SUBOPTIMAL_KHR */
    bool needs_recreate;
    VkSurfaceTransformFlagBitsKHR pre_transform;
    VkSurfaceTransformFlagBitsKHR surface_transform;
    VkExtent2D surface_extent;
    uint64_t present_id;           /* VK_KHR_present_id: id of the last present */
    bool slot_ready;               /* swapchain_wait already waited for present_id */
    uint32_t time_id;              /* VK_GOOGLE_display_timing: what the last present is called; never 0 */
    LnvGpuUnseen_ unseen;          /* used if the device has that */
} LnvVkSwapchain_;

/* Per frame slot (frame % frames_in_flight). */
typedef struct LnvVkFrame_ {
    uint64_t frame;
    VkFence fence;                 /* standalone */
    bool fence_submitted;
    VkCommandPool cmd_pool;        /* standalone */
    VkCommandBuffer *cbs;
    uint32_t cb_count, cb_cap, cb_used;
    VkDescriptorPool *pools;
    uint32_t pool_count, pool_cap, pool_used;
    VkImageView *temp_views;
    uint32_t temp_view_count, temp_view_cap;
    VkQueryPool query_pool;
    bool timing_need_begin;
    bool timing_began;
} LnvVkFrame_;

typedef uint32_t LnvVkDeferredKind_;
#define LNV_VK_DEFER_STAGING 0u
#define LNV_VK_DEFER_BUFFER 1u
#define LNV_VK_DEFER_TEXTURE 2u

typedef struct LnvVkDeferred_ {
    uint64_t frame;
    LnvVkDeferredKind_ kind;
    void *object;
    LnvVkStaging_ staging;
} LnvVkDeferred_;

typedef struct LnvVkInit_ {
    bool texture;
    void *object;
} LnvVkInit_;

typedef struct LnvVk_ {
    LnvContext *ctx;
    const LnvAllocator *allocator;
    bool imported;
    bool apply_android_auto_blacklist;
    uint32_t fif;
    uint32_t create_flags;
    PFN_vkGetInstanceProcAddr gipa;
    VkInstance instance;
    uint32_t instance_api_version;
    VkPhysicalDevice phys;
    VkDevice device;
    VkQueue queue;
    uint32_t queue_family;
    uint32_t api_version;
    struct VolkInstanceTable it;
    struct VolkDeviceTable dt;
    VkDebugUtilsMessengerEXT messenger;
    VmaAllocator vma;
    bool surface_color_spaces;     /* VK_EXT_swapchain_colorspace is enabled on the instance */
    bool swapchain_ext, present_wait, display_timing, debug_names, anisotropy, independent_blend, depth_bias_clamp, cube_array;
    bool queue_supports_compute, draw_indirect_first_instance, storage_image_write_no_fmt;
#if LNV_VK_HAS_ANDROID_AHB
    bool ahb_ext;
    bool foreign_ext;
    PFN_vkGetAndroidHardwareBufferPropertiesANDROID vkGetAndroidHardwareBufferPropertiesANDROID;
    bool ycbcr;                    /* the feature samplerYcbcrConversion */
    LnvVkPictureKind_ kinds[LNV_VK_PICTURE_KINDS];
    uint32_t kind_count;
    LnvVkTexture_ *last_picture;   /* the second plane is copied out of the same image as the first; NULL: that is done */
#endif
    VkPipelineCache made;          /* of every pipeline so far (RFC-0060); NULL: the driver did not want one */
    PFN_vkCmdBeginRendering begin_rendering;
    PFN_vkCmdEndRendering end_rendering;
    VkPhysicalDeviceProperties props;
    LnvGpuCaps caps;
    uint32_t timestamp_valid_bits;
    uint32_t timing_count;
    LnvVkFrame_ frames[LNV_GPU_MAX_FRAMES_IN_FLIGHT];
    uint64_t recording_frame;      /* frame being recorded: last ended + 1 */
    uint64_t completed;            /* standalone: highest frame whose fence signaled */
    VkCommandBuffer external_cb;   /* embedded */
    uint64_t external_frame;
    LnvVkInit_ *inits;
    uint32_t init_count, init_cap;
    LnvVkDeferred_ *deferred;
    uint32_t deferred_count, deferred_cap;
    /* execute state */
    VkCommandBuffer cb;
    uint64_t exec_serial;
    const LnvVkPipeline_ *pipeline;
    const LnvVkPipeline_ *compute_pipeline;
    const LnvVkTexture_ *pass_ro_depth;
    LnvGpuResolvedBinding bound[LNV_GPU_MAX_BIND_GROUPS][LNV_GPU_MAX_BINDINGS_PER_GROUP];
    bool group_dirty[LNV_GPU_MAX_BIND_GROUPS];
    uint32_t pass_w, pass_h;
    VkSemaphore *waits;            /* dynamically grown wait semaphore list (KI-156) */
    VkPipelineStageFlags *wait_stages;
    LnvVkSwapchain_ **wait_scs;    /* owning swapchain per wait entry (for rollback on failed execute) */
    uint32_t wait_count, wait_cap, wait_stage_cap, wait_sc_cap;
    LnvVkTexture_ **imported_used;
    uint32_t imported_count, imported_cap;
    LnvResult exec_error;          /* sticky OOM/error recorded by void barrier helpers (KI-164) */
    bool readback_written;
    /* barrier batch */
    VkImageMemoryBarrier barriers[LNV_VK_MAX_BARRIERS];
    uint32_t barrier_count;
    VkPipelineStageFlags dst_stages;
    VkAccessFlags dst_access;
    bool barrier_wanted;
} LnvVk_;

static LnvVk_ *lnv_vk_(void *self) { return (LnvVk_ *)self; }

/* ==== Errors and memory =============================================================================== */

static const char *lnv_vk_result_name_(VkResult r)
{
    switch (r) {
    case VK_SUCCESS: return "VK_SUCCESS";
    case VK_NOT_READY: return "VK_NOT_READY";
    case VK_TIMEOUT: return "VK_TIMEOUT";
    case VK_SUBOPTIMAL_KHR: return "VK_SUBOPTIMAL_KHR";
    case VK_ERROR_OUT_OF_HOST_MEMORY: return "VK_ERROR_OUT_OF_HOST_MEMORY";
    case VK_ERROR_OUT_OF_DEVICE_MEMORY: return "VK_ERROR_OUT_OF_DEVICE_MEMORY";
    case VK_ERROR_INITIALIZATION_FAILED: return "VK_ERROR_INITIALIZATION_FAILED";
    case VK_ERROR_DEVICE_LOST: return "VK_ERROR_DEVICE_LOST";
    case VK_ERROR_LAYER_NOT_PRESENT: return "VK_ERROR_LAYER_NOT_PRESENT";
    case VK_ERROR_EXTENSION_NOT_PRESENT: return "VK_ERROR_EXTENSION_NOT_PRESENT";
    case VK_ERROR_FEATURE_NOT_PRESENT: return "VK_ERROR_FEATURE_NOT_PRESENT";
    case VK_ERROR_INCOMPATIBLE_DRIVER: return "VK_ERROR_INCOMPATIBLE_DRIVER";
    case VK_ERROR_FORMAT_NOT_SUPPORTED: return "VK_ERROR_FORMAT_NOT_SUPPORTED";
    case VK_ERROR_SURFACE_LOST_KHR: return "VK_ERROR_SURFACE_LOST_KHR";
    case VK_ERROR_NATIVE_WINDOW_IN_USE_KHR: return "VK_ERROR_NATIVE_WINDOW_IN_USE_KHR";
    case VK_ERROR_OUT_OF_DATE_KHR: return "VK_ERROR_OUT_OF_DATE_KHR";
    case VK_ERROR_OUT_OF_POOL_MEMORY: return "VK_ERROR_OUT_OF_POOL_MEMORY";
    case VK_ERROR_FRAGMENTED_POOL: return "VK_ERROR_FRAGMENTED_POOL";
    default: return "VkResult";
    }
}

/* Map a failed VkResult to a LnvResult and record a message. */
static LnvResult lnv_vk_fail_(const LnvVk_ *d, VkResult vr, const char *what)
{
    LnvResult r;
    switch (vr) {
    case VK_ERROR_OUT_OF_HOST_MEMORY:
    case VK_ERROR_OUT_OF_DEVICE_MEMORY:
    case VK_ERROR_OUT_OF_POOL_MEMORY:
        r = LNV_ERR_OUT_OF_MEMORY;
        break;
    case VK_ERROR_DEVICE_LOST: r = LNV_ERR_DEVICE_LOST; break;
    case VK_ERROR_FORMAT_NOT_SUPPORTED:
    case VK_ERROR_FEATURE_NOT_PRESENT:
    case VK_ERROR_EXTENSION_NOT_PRESENT:
    case VK_ERROR_INCOMPATIBLE_DRIVER:
        r = LNV_ERR_UNSUPPORTED;
        break;
    default: r = LNV_ERR_IO; break;
    }
    return lnv_gpu_init_fail_(d->ctx, r, "Vulkan %s failed (%s, %d)", what, lnv_vk_result_name_(vr), (int)vr);
}

static void *lnv_vk_alloc_(const LnvVk_ *d, size_t size)
{
    return lnv_alloc(d->allocator, size, 16);
}

static void lnv_vk_free_(const LnvVk_ *d, void *p, size_t size)
{
    if (p != NULL) lnv_free(d->allocator, p, size, 16);
}

/* Grow an array of `elem`-byte items to hold at least `need` items. */
static bool lnv_vk_grow_(const LnvVk_ *d, void **items, uint32_t *cap, uint32_t need, size_t elem)
{
    uint32_t n;
    void *p;
    if (need <= *cap) return true;
    n = *cap != 0 ? *cap * 2u : 8u;
    while (n < need) n *= 2u;
    p = lnv_realloc(d->allocator, *items, (size_t)*cap * elem, (size_t)n * elem, 16);
    if (p == NULL) return false;
    *items = p;
    *cap = n;
    return true;
}

/* ==== Formats ========================================================================================== */

static VkFormat lnv_vk_format_(LnvGpuFormat f)
{
    switch (f) {
    case LNV_GPU_FORMAT_R8_UNORM: return VK_FORMAT_R8_UNORM;
    case LNV_GPU_FORMAT_RG8_UNORM: return VK_FORMAT_R8G8_UNORM;
    case LNV_GPU_FORMAT_RGBA8_UNORM: return VK_FORMAT_R8G8B8A8_UNORM;
    case LNV_GPU_FORMAT_RGBA8_UNORM_SRGB: return VK_FORMAT_R8G8B8A8_SRGB;
    case LNV_GPU_FORMAT_BGRA8_UNORM: return VK_FORMAT_B8G8R8A8_UNORM;
    case LNV_GPU_FORMAT_BGRA8_UNORM_SRGB: return VK_FORMAT_B8G8R8A8_SRGB;
    case LNV_GPU_FORMAT_R16_FLOAT: return VK_FORMAT_R16_SFLOAT;
    case LNV_GPU_FORMAT_RG16_FLOAT: return VK_FORMAT_R16G16_SFLOAT;
    case LNV_GPU_FORMAT_RGBA16_FLOAT: return VK_FORMAT_R16G16B16A16_SFLOAT;
    case LNV_GPU_FORMAT_R32_FLOAT: return VK_FORMAT_R32_SFLOAT;
    case LNV_GPU_FORMAT_RG32_FLOAT: return VK_FORMAT_R32G32_SFLOAT;
    case LNV_GPU_FORMAT_RGBA32_FLOAT: return VK_FORMAT_R32G32B32A32_SFLOAT;
    case LNV_GPU_FORMAT_R32_UINT: return VK_FORMAT_R32_UINT;
    case LNV_GPU_FORMAT_R16_UNORM: return VK_FORMAT_R16_UNORM;
    case LNV_GPU_FORMAT_RG16_UNORM: return VK_FORMAT_R16G16_UNORM;
    case LNV_GPU_FORMAT_D16_UNORM: return VK_FORMAT_D16_UNORM;
    case LNV_GPU_FORMAT_D24_UNORM_S8_UINT: return VK_FORMAT_D24_UNORM_S8_UINT;
    case LNV_GPU_FORMAT_D32_FLOAT: return VK_FORMAT_D32_SFLOAT;
    case LNV_GPU_FORMAT_D32_FLOAT_S8_UINT: return VK_FORMAT_D32_SFLOAT_S8_UINT;
    default: return VK_FORMAT_UNDEFINED;
    }
}

static VkImageAspectFlags lnv_vk_aspect_(LnvGpuFormat f)
{
    if (lnv_gpu_format_is_depth_(f)) {
        return (VkImageAspectFlags)VK_IMAGE_ASPECT_DEPTH_BIT |
               (lnv_gpu_format_has_stencil_(f) ? (VkImageAspectFlags)VK_IMAGE_ASPECT_STENCIL_BIT : (VkImageAspectFlags)0);
    }
    return VK_IMAGE_ASPECT_COLOR_BIT;
}

static VkImageAspectFlags lnv_vk_sample_aspect_(LnvGpuFormat f)
{
    return lnv_gpu_format_is_depth_(f) ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT;
}

static VkSampleCountFlagBits lnv_vk_samples_(uint32_t sample_count)
{
    switch (sample_count) {
    case 8u: return VK_SAMPLE_COUNT_8_BIT;
    case 4u: return VK_SAMPLE_COUNT_4_BIT;
    case 2u: return VK_SAMPLE_COUNT_2_BIT;
    default: return VK_SAMPLE_COUNT_1_BIT;
    }
}

static VkCompareOp lnv_vk_compare_(LnvGpuCompareOp op)
{
    switch (op) {
    case LNV_GPU_COMPARE_NEVER: return VK_COMPARE_OP_NEVER;
    case LNV_GPU_COMPARE_LESS: return VK_COMPARE_OP_LESS;
    case LNV_GPU_COMPARE_EQUAL: return VK_COMPARE_OP_EQUAL;
    case LNV_GPU_COMPARE_LESS_EQUAL: return VK_COMPARE_OP_LESS_OR_EQUAL;
    case LNV_GPU_COMPARE_GREATER: return VK_COMPARE_OP_GREATER;
    case LNV_GPU_COMPARE_NOT_EQUAL: return VK_COMPARE_OP_NOT_EQUAL;
    case LNV_GPU_COMPARE_GREATER_EQUAL: return VK_COMPARE_OP_GREATER_OR_EQUAL;
    default: return VK_COMPARE_OP_ALWAYS;
    }
}

static VkStencilOp lnv_vk_stencil_op_(LnvGpuStencilOp op)
{
    switch (op) {
    case LNV_GPU_STENCIL_ZERO: return VK_STENCIL_OP_ZERO;
    case LNV_GPU_STENCIL_REPLACE: return VK_STENCIL_OP_REPLACE;
    case LNV_GPU_STENCIL_INCR_CLAMP: return VK_STENCIL_OP_INCREMENT_AND_CLAMP;
    case LNV_GPU_STENCIL_DECR_CLAMP: return VK_STENCIL_OP_DECREMENT_AND_CLAMP;
    case LNV_GPU_STENCIL_INVERT: return VK_STENCIL_OP_INVERT;
    case LNV_GPU_STENCIL_INCR_WRAP: return VK_STENCIL_OP_INCREMENT_AND_WRAP;
    case LNV_GPU_STENCIL_DECR_WRAP: return VK_STENCIL_OP_DECREMENT_AND_WRAP;
    default: return VK_STENCIL_OP_KEEP;
    }
}

/* The common layer validated every format that reaches the backend; these stay NULL-safe anyway. */
static const char *lnv_vk_format_name_(LnvGpuFormat f)
{
    const LnvGpuFormatInfo *info = lnv_gpu_format_info(f);
    return info != NULL ? info->name : "an unknown format";
}

static uint32_t lnv_vk_bytes_per_pixel_(LnvGpuFormat f)
{
    const LnvGpuFormatInfo *info = lnv_gpu_format_info(f);
    return info != NULL && info->bytes_per_pixel != 0 ? info->bytes_per_pixel : 1u;
}

static VkFormat lnv_vk_vertex_format_(LnvGpuVertexFormat f)
{
    switch (f) {
    case LNV_GPU_VERTEX_FLOAT: return VK_FORMAT_R32_SFLOAT;
    case LNV_GPU_VERTEX_FLOAT2: return VK_FORMAT_R32G32_SFLOAT;
    case LNV_GPU_VERTEX_FLOAT3: return VK_FORMAT_R32G32B32_SFLOAT;
    case LNV_GPU_VERTEX_FLOAT4: return VK_FORMAT_R32G32B32A32_SFLOAT;
    case LNV_GPU_VERTEX_UNORM8X4: return VK_FORMAT_R8G8B8A8_UNORM;
    case LNV_GPU_VERTEX_UINT8X4: return VK_FORMAT_R8G8B8A8_UINT;
    case LNV_GPU_VERTEX_UNORM16X2: return VK_FORMAT_R16G16_UNORM;
    case LNV_GPU_VERTEX_UINT32: return VK_FORMAT_R32_UINT;
    default: return VK_FORMAT_UNDEFINED;
    }
}

/* Format features a texture with `usage` needs; "" when supported, else the missing feature. */
static const char *lnv_vk_missing_feature_(const LnvVk_ *d, VkFormat f, LnvGpuTextureUsage usage)
{
    VkFormatProperties fp;
    VkFormatFeatureFlags have;
    d->it.vkGetPhysicalDeviceFormatProperties(d->phys, f, &fp);
    have = fp.optimalTilingFeatures;
    if ((usage & LNV_GPU_TEXTURE_SAMPLED) && !(have & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT)) return "sampling";
    if ((usage & LNV_GPU_TEXTURE_RENDER_TARGET) && !(have & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT)) return "rendering";
    if ((usage & LNV_GPU_TEXTURE_DEPTH_STENCIL) && !(have & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT)) return "depth/stencil";
    if ((usage & LNV_GPU_TEXTURE_COPY_SRC) && !(have & VK_FORMAT_FEATURE_TRANSFER_SRC_BIT)) return "copying from";
    if ((usage & LNV_GPU_TEXTURE_COPY_DST) && !(have & VK_FORMAT_FEATURE_TRANSFER_DST_BIT)) return "copying to";
    if ((usage & LNV_GPU_TEXTURE_STORAGE) &&
        (!d->storage_image_write_no_fmt || !(have & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT))) {
        return "storage";
    }
    return "";
}

/* ==== Barriers ========================================================================================== */

static void lnv_vk_layout_dst_(VkImageLayout l, VkPipelineStageFlags *stage, VkAccessFlags *access)
{
    switch (l) {
    case VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL:
        *stage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        *access = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
        break;
    case VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL:
        *stage = VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
        *access = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
        break;
    case VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL:
        *stage = VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT |
                 VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
        *access = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_SHADER_READ_BIT;
        break;
    case VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL:
        *stage = VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
        *access = VK_ACCESS_SHADER_READ_BIT;
        break;
    case VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL:
        *stage = VK_PIPELINE_STAGE_TRANSFER_BIT;
        *access = VK_ACCESS_TRANSFER_WRITE_BIT;
        break;
    case VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL:
        *stage = VK_PIPELINE_STAGE_TRANSFER_BIT;
        *access = VK_ACCESS_TRANSFER_READ_BIT;
        break;
    case VK_IMAGE_LAYOUT_PRESENT_SRC_KHR:
        *stage = VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT;
        *access = 0;
        break;
    default:
        *stage = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
        *access = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
        break;
    }
}

/* Ask the next barrier to also make earlier writes visible to `stages`/`access`. */
static void lnv_vk_want_(LnvVk_ *d, VkPipelineStageFlags stages, VkAccessFlags access)
{
    d->dst_stages |= stages;
    d->dst_access |= access;
    d->barrier_wanted = true;
}

/* Emit the batched barrier: everything earlier (all stages, all writes) before the wanted stages. */
static void lnv_vk_flush_barriers_(LnvVk_ *d)
{
    VkMemoryBarrier mb;
    if (!d->barrier_wanted && d->barrier_count == 0) return;
    LNV_VK_ZERO(mb);
    mb.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
    mb.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
    mb.dstAccessMask = d->dst_access;
    d->dt.vkCmdPipelineBarrier(d->cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                               d->dst_stages != 0 ? d->dst_stages : (VkPipelineStageFlags)VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1,
                               &mb, 0, NULL,
                               d->barrier_count, d->barriers);
    d->barrier_count = 0;
    d->dst_stages = 0;
    d->dst_access = 0;
    d->barrier_wanted = false;
}

static bool lnv_vk_note_imported_(LnvVk_ *d, LnvVkTexture_ *t)
{
    uint32_t m;
    if (t->kind != LNV_VK_TEX_IMPORTED || t->import_exec == d->exec_serial) return true;
    /* Grow tracking array before mutating layout/serial so OOM never leaves an untracked transition (KI-164). */
    if (!lnv_vk_grow_(d, (void **)&d->imported_used, &d->imported_cap, d->imported_count + 1u, sizeof(LnvVkTexture_ *))) {
        if (d->exec_error == LNV_OK) {
            d->exec_error = lnv_context_fail(d->ctx, LNV_ERR_OUT_OF_MEMORY, "Vulkan: out of memory tracking imported texture");
        }
        return false;
    }
    /* First use in this execute: the host promised `initial_layout` here. */
    t->import_exec = d->exec_serial;
    for (m = 0; m < t->mips; ++m) t->layout[m] = t->import_initial;
    d->imported_used[d->imported_count++] = t;
    return true;
}

/* Move mips [base, base + count) of `t` to `to`. `discard`: earlier contents are not needed. */
static void lnv_vk_transition_(LnvVk_ *d, LnvVkTexture_ *t, uint32_t base, uint32_t count, VkImageLayout to, bool discard)
{
    VkPipelineStageFlags stage;
    VkAccessFlags access;
    uint32_t m = base, end = base + count;
    if (!lnv_vk_note_imported_(d, t)) return;
    lnv_vk_layout_dst_(to, &stage, &access);
    lnv_vk_want_(d, stage, access);
#if LNV_VK_HAS_ANDROID_AHB
    if (t->kind == LNV_VK_TEX_AHB_IMPORTED && t->needs_foreign_acquire) {
        VkImageMemoryBarrier *b;
        if (d->barrier_count == LNV_VK_MAX_BARRIERS) lnv_vk_flush_barriers_(d);
        b = &d->barriers[d->barrier_count++];
        LNV_VK_ZERO(*b);
        b->sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        b->srcAccessMask = 0;
        b->dstAccessMask = access;
        b->oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        b->newLayout = to;
        b->srcQueueFamilyIndex = d->foreign_ext ? VK_QUEUE_FAMILY_FOREIGN_EXT : VK_QUEUE_FAMILY_EXTERNAL;
        b->dstQueueFamilyIndex = d->queue_family;
        b->image = t->image;
        b->subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        b->subresourceRange.baseMipLevel = 0;
        b->subresourceRange.levelCount = 1;
        b->subresourceRange.baseArrayLayer = 0;
        b->subresourceRange.layerCount = 1;
        t->layout[0] = to;
        t->needs_foreign_acquire = false;
        return;
    }
#endif
    while (m < end) {
        VkImageLayout from = discard ? VK_IMAGE_LAYOUT_UNDEFINED : t->layout[m];
        uint32_t run = 1;
        VkImageMemoryBarrier *b;
        if (!discard && from == to) {
            m++;
            continue;
        }
        while (m + run < end && (discard || t->layout[m + run] == from) && !(!discard && t->layout[m + run] == to)) run++;
        if (d->barrier_count == LNV_VK_MAX_BARRIERS) lnv_vk_flush_barriers_(d);
        b = &d->barriers[d->barrier_count++];
        LNV_VK_ZERO(*b);
        b->sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        b->srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
        b->dstAccessMask = access;
        b->oldLayout = from;
        b->newLayout = to;
        b->srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b->dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b->image = t->image;
        b->subresourceRange.aspectMask = lnv_vk_aspect_(t->format);
        b->subresourceRange.baseMipLevel = m;
        b->subresourceRange.levelCount = run;
        b->subresourceRange.baseArrayLayer = 0;
        b->subresourceRange.layerCount = t->layers != 0 ? t->layers : 1u;
        {
            uint32_t k;
            for (k = m; k < m + run; ++k) t->layout[k] = to;
        }
        m += run;
    }
}

/* ==== Frames, command buffers, deferred release ========================================================= */

static void lnv_vk_poll_(LnvVk_ *d)
{
    uint32_t i;
    if (d->imported) return;
    for (i = 0; i < d->fif; ++i) {
        LnvVkFrame_ *f = &d->frames[i];
        if (f->fence_submitted && f->frame > d->completed && d->dt.vkGetFenceStatus(d->device, f->fence) == VK_SUCCESS) {
            d->completed = f->frame;
        }
    }
}

/* Every frame <= the returned one has completed on the GPU. */
static uint64_t lnv_vk_safe_frame_(LnvVk_ *d)
{
    if (!d->imported) {
        lnv_vk_poll_(d);
        return d->completed;
    }
    /* Host-reported completion: lnv_gpu_begin_frame(F) returned only after F - frames_in_flight
     * completed, and the last frame begun is at least recording_frame - 1. */
    return d->recording_frame > d->fif + 1u ? d->recording_frame - 1u - d->fif : 0;
}

static void lnv_vk_staging_free_(LnvVk_ *d, LnvVkStaging_ *s)
{
    if (s->buffer != VK_NULL_HANDLE) vmaDestroyBuffer(d->vma, s->buffer, s->alloc);
    s->buffer = VK_NULL_HANDLE;
    s->alloc = NULL;
}

static void lnv_vk_buffer_free_(LnvVk_ *d, LnvVkBuffer_ *b);
static void lnv_vk_texture_free_(LnvVk_ *d, LnvVkTexture_ *t);
#if LNV_VK_HAS_ANDROID_AHB
static void lnv_vk_picture_done_(LnvVk_ *d, LnvVkTexture_ *picture);
static void lnv_vk_draw_plane_(LnvVk_ *d, const LnvVkTexture_ *t);
static void lnv_vk_kinds_free_(LnvVk_ *d);
#endif

static void lnv_vk_defer_(LnvVk_ *d, uint64_t frame, LnvVkDeferredKind_ kind, void *object, const LnvVkStaging_ *staging)
{
    LnvVkDeferred_ *e;
    if (!lnv_vk_grow_(d, (void **)&d->deferred, &d->deferred_cap, d->deferred_count + 1u, sizeof(LnvVkDeferred_))) {
        /* Out of memory for the list: wait instead of leaking or freeing early. */
        if (!d->imported) (void)d->dt.vkDeviceWaitIdle(d->device);
        if (kind == LNV_VK_DEFER_STAGING) {
            LnvVkStaging_ s = *staging;
            lnv_vk_staging_free_(d, &s);
        } else if (kind == LNV_VK_DEFER_BUFFER) {
            lnv_vk_buffer_free_(d, (LnvVkBuffer_ *)object);
        } else {
            lnv_vk_texture_free_(d, (LnvVkTexture_ *)object);
        }
        return;
    }
    e = &d->deferred[d->deferred_count++];
    e->frame = frame;
    e->kind = kind;
    e->object = object;
    if (staging != NULL) e->staging = *staging;
    else LNV_VK_ZERO(e->staging);
}

static void lnv_vk_collect_(LnvVk_ *d, bool all)
{
    uint64_t safe = all ? UINT64_MAX : lnv_vk_safe_frame_(d);
    uint32_t i = 0;
    while (i < d->deferred_count) {
        LnvVkDeferred_ e = d->deferred[i];
        if (e.frame > safe) {
            i++;
            continue;
        }
        d->deferred[i] = d->deferred[--d->deferred_count];
        if (e.kind == LNV_VK_DEFER_STAGING) lnv_vk_staging_free_(d, &e.staging);
        else if (e.kind == LNV_VK_DEFER_BUFFER) lnv_vk_buffer_free_(d, (LnvVkBuffer_ *)e.object);
        else lnv_vk_texture_free_(d, (LnvVkTexture_ *)e.object);
    }
}

/* Prepare the slot of `frame` the first time this frame touches it. */
static LnvResult lnv_vk_frame_enter_(LnvVk_ *d, uint64_t frame)
{
    LnvVkFrame_ *f = &d->frames[frame % d->fif];
    uint32_t i;
    d->recording_frame = frame;
    if (f->frame == frame) return LNV_OK;
    if (f->frame != 0) {
        if (f->fence_submitted) {
            /* The common layer waited for this frame before begin_frame; this returns at once. */
            VkResult vr = d->dt.vkWaitForFences(d->device, 1, &f->fence, VK_TRUE, UINT64_MAX);
            if (vr != VK_SUCCESS) return lnv_vk_fail_(d, vr, "vkWaitForFences");
            if (f->frame > d->completed) d->completed = f->frame;
            vr = d->dt.vkResetFences(d->device, 1, &f->fence);
            if (vr != VK_SUCCESS) return lnv_vk_fail_(d, vr, "vkResetFences");
            f->fence_submitted = false;
        }
        if (f->cmd_pool != VK_NULL_HANDLE) {
            VkResult vr = d->dt.vkResetCommandPool(d->device, f->cmd_pool, 0);
            if (vr != VK_SUCCESS) return lnv_vk_fail_(d, vr, "vkResetCommandPool");
        }
        for (i = 0; i < f->pool_used && i < f->pool_count; ++i) (void)d->dt.vkResetDescriptorPool(d->device, f->pools[i], 0);
        for (i = 0; i < f->temp_view_count; ++i) d->dt.vkDestroyImageView(d->device, f->temp_views[i], NULL);
        f->temp_view_count = 0;
    }
    f->cb_used = 0;
    f->pool_used = 0;
    f->frame = frame;
    lnv_vk_collect_(d, false);
    return LNV_OK;
}

static LnvResult lnv_vk_alloc_cb_(LnvVk_ *d, VkCommandBuffer *out)
{
    LnvVkFrame_ *f = &d->frames[d->recording_frame % d->fif];
    VkCommandBufferBeginInfo bi;
    VkResult vr;
    if (f->cb_used == f->cb_count) {
        VkCommandBufferAllocateInfo ai;
        if (!lnv_vk_grow_(d, (void **)&f->cbs, &f->cb_cap, f->cb_count + 1u, sizeof(VkCommandBuffer))) {
            return lnv_context_fail(d->ctx, LNV_ERR_OUT_OF_MEMORY, "Vulkan: out of memory");
        }
        LNV_VK_ZERO(ai);
        ai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
        ai.commandPool = f->cmd_pool;
        ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        ai.commandBufferCount = 1;
        vr = d->dt.vkAllocateCommandBuffers(d->device, &ai, &f->cbs[f->cb_count]);
        if (vr != VK_SUCCESS) return lnv_vk_fail_(d, vr, "vkAllocateCommandBuffers");
        f->cb_count++;
    }
    *out = f->cbs[f->cb_used++];
    LNV_VK_ZERO(bi);
    bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vr = d->dt.vkBeginCommandBuffer(*out, &bi);
    if (vr != VK_SUCCESS) return lnv_vk_fail_(d, vr, "vkBeginCommandBuffer");
    return LNV_OK;
}

/* End `cb` and submit it, waiting for `waits` at color-attachment output; signal `signal` if given. */
static LnvResult lnv_vk_submit_cb_(LnvVk_ *d, VkCommandBuffer cb, const VkSemaphore *waits, uint32_t wait_count,
                                   VkSemaphore signal)
{
    VkPipelineStageFlags stack_stages[8];
    const VkPipelineStageFlags *stages = stack_stages;
    VkSubmitInfo si;
    VkResult vr;
    uint32_t i;
    vr = d->dt.vkEndCommandBuffer(cb);
    if (vr != VK_SUCCESS) return lnv_vk_fail_(d, vr, "vkEndCommandBuffer");
    if (wait_count > 8u) {
        if (wait_count > d->wait_stage_cap) {
            return lnv_context_fail(d->ctx, LNV_ERR_OUT_OF_MEMORY, "Vulkan: wait stage buffer too small");
        }
        for (i = 0; i < wait_count; ++i) d->wait_stages[i] = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        stages = d->wait_stages;
    } else {
        for (i = 0; i < wait_count; ++i) stack_stages[i] = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    }
    LNV_VK_ZERO(si);
    si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    si.waitSemaphoreCount = wait_count;
    si.pWaitSemaphores = waits;
    si.pWaitDstStageMask = wait_count != 0 ? stages : NULL;
    si.commandBufferCount = 1;
    si.pCommandBuffers = &cb;
    si.signalSemaphoreCount = signal != VK_NULL_HANDLE ? 1u : 0u;
    si.pSignalSemaphores = &signal;
    vr = d->dt.vkQueueSubmit(d->queue, 1, &si, VK_NULL_HANDLE);
    if (vr != VK_SUCCESS) return lnv_vk_fail_(d, vr, "vkQueueSubmit");
    return LNV_OK;
}

static LnvResult lnv_vk_alloc_set_(LnvVk_ *d, VkDescriptorSetLayout layout, VkDescriptorSet *out)
{
    LnvVkFrame_ *f = &d->frames[d->recording_frame % d->fif];
    for (;;) {
        VkDescriptorSetAllocateInfo ai;
        VkResult vr;
        if (f->pool_used == f->pool_count) {
            VkDescriptorPoolSize sizes[6];
            uint32_t size_count = 5u;
            VkDescriptorPoolCreateInfo pi;
            if (!lnv_vk_grow_(d, (void **)&f->pools, &f->pool_cap, f->pool_count + 1u, sizeof(VkDescriptorPool))) {
                return lnv_context_fail(d->ctx, LNV_ERR_OUT_OF_MEMORY, "Vulkan: out of memory");
            }
            sizes[0].type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
            sizes[0].descriptorCount = LNV_VK_POOL_SETS * 4u;
            sizes[1].type = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
            sizes[1].descriptorCount = LNV_VK_POOL_SETS * 4u;
            sizes[2].type = VK_DESCRIPTOR_TYPE_SAMPLER;
            sizes[2].descriptorCount = LNV_VK_POOL_SETS * 4u;
            sizes[3].type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            sizes[3].descriptorCount = LNV_VK_POOL_SETS * 4u;
            sizes[4].type = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
            sizes[4].descriptorCount = LNV_VK_POOL_SETS * 4u;
#if LNV_VK_HAS_ANDROID_AHB
            if (d->ycbcr) {        /* for pictures: one of them may take several */
                sizes[size_count].type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
                sizes[size_count++].descriptorCount = 64u;
            }
#endif
            LNV_VK_ZERO(pi);
            pi.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
            pi.maxSets = LNV_VK_POOL_SETS;
            pi.poolSizeCount = size_count;
            pi.pPoolSizes = sizes;
            vr = d->dt.vkCreateDescriptorPool(d->device, &pi, NULL, &f->pools[f->pool_count]);
            if (vr != VK_SUCCESS) return lnv_vk_fail_(d, vr, "vkCreateDescriptorPool");
            f->pool_count++;
        }
        LNV_VK_ZERO(ai);
        ai.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
        ai.descriptorPool = f->pools[f->pool_used];
        ai.descriptorSetCount = 1;
        ai.pSetLayouts = &layout;
        vr = d->dt.vkAllocateDescriptorSets(d->device, &ai, out);
        if (vr == VK_SUCCESS) return LNV_OK;
        if (vr != VK_ERROR_OUT_OF_POOL_MEMORY && vr != VK_ERROR_FRAGMENTED_POOL) return lnv_vk_fail_(d, vr, "vkAllocateDescriptorSets");
        f->pool_used++;   /* full: continue with the next pool of this frame */
    }
}

/* ==== Device lifetime ==================================================================================== */

static void lnv_vk_frames_destroy_(LnvVk_ *d)
{
    uint32_t i, k;
    for (i = 0; i < LNV_GPU_MAX_FRAMES_IN_FLIGHT; ++i) {
        LnvVkFrame_ *f = &d->frames[i];
        if (f->query_pool != VK_NULL_HANDLE) d->dt.vkDestroyQueryPool(d->device, f->query_pool, NULL);
        for (k = 0; k < f->temp_view_count; ++k) d->dt.vkDestroyImageView(d->device, f->temp_views[k], NULL);
        for (k = 0; k < f->pool_count; ++k) d->dt.vkDestroyDescriptorPool(d->device, f->pools[k], NULL);
        if (f->cmd_pool != VK_NULL_HANDLE) d->dt.vkDestroyCommandPool(d->device, f->cmd_pool, NULL);
        if (f->fence != VK_NULL_HANDLE) d->dt.vkDestroyFence(d->device, f->fence, NULL);
        lnv_vk_free_(d, f->cbs, (size_t)f->cb_cap * sizeof(VkCommandBuffer));
        lnv_vk_free_(d, f->pools, (size_t)f->pool_cap * sizeof(VkDescriptorPool));
        lnv_vk_free_(d, f->temp_views, (size_t)f->temp_view_cap * sizeof(VkImageView));
        LNV_VK_ZERO(*f);
    }
}

/* Release the VkDevice and every device-owned object (VMA, command/descriptor pools, fences,
 * pending staging/deferred releases), while keeping VkInstance and the debug messenger intact so
 * standalone device loss recovery can recreate VkDevice and swapchains on the same instance. */
static void lnv_vk_release_device_(LnvVk_ *d)
{
    uint32_t i;
    if (d->device != VK_NULL_HANDLE) {
        if (!d->imported) (void)d->dt.vkDeviceWaitIdle(d->device);
        for (i = 0; i < d->init_count; ++i) {   /* initial data never recorded */
#if LNV_VK_HAS_ANDROID_AHB
            if (d->inits[i].texture && ((LnvVkTexture_ *)d->inits[i].object)->picture != NULL) {
                LnvVkTexture_ *t = (LnvVkTexture_ *)d->inits[i].object;
                lnv_vk_picture_done_(d, t->picture);
                t->picture = NULL;
                continue;
            }
#endif
            if (d->inits[i].texture) lnv_vk_staging_free_(d, &((LnvVkTexture_ *)d->inits[i].object)->init);
            else lnv_vk_staging_free_(d, &((LnvVkBuffer_ *)d->inits[i].object)->init);
        }
        d->init_count = 0;
        lnv_vk_collect_(d, true);
        lnv_vk_frames_destroy_(d);
#if LNV_VK_HAS_ANDROID_AHB
        lnv_vk_kinds_free_(d);
#endif
        if (d->made != VK_NULL_HANDLE) d->dt.vkDestroyPipelineCache(d->device, d->made, NULL);
        if (d->vma != NULL) {
            vmaDestroyAllocator(d->vma);
            d->vma = NULL;
        }
        if (!d->imported) d->dt.vkDestroyDevice(d->device, NULL);
    }
    d->device = VK_NULL_HANDLE;
    d->phys = VK_NULL_HANDLE;
    d->queue = VK_NULL_HANDLE;
    d->queue_family = UINT32_MAX;
    d->api_version = d->instance_api_version;
    LNV_VK_ZERO(d->dt);
    d->swapchain_ext = false;
    d->present_wait = false;
    d->display_timing = false;
    d->anisotropy = false;
    d->independent_blend = false;
    d->depth_bias_clamp = false;
    d->cube_array = false;
    d->queue_supports_compute = false;
    d->draw_indirect_first_instance = false;
    d->storage_image_write_no_fmt = false;
#if LNV_VK_HAS_ANDROID_AHB
    d->ahb_ext = false;
    d->foreign_ext = false;
    d->vkGetAndroidHardwareBufferPropertiesANDROID = NULL;
    d->ycbcr = false;
    d->kind_count = 0u;
    d->last_picture = NULL;
#endif
    d->made = VK_NULL_HANDLE;
    d->begin_rendering = NULL;
    d->end_rendering = NULL;
    LNV_VK_ZERO(d->props);
    LNV_VK_ZERO(d->caps);
    d->timestamp_valid_bits = 0;
    d->timing_count = 0;
    d->external_cb = VK_NULL_HANDLE;
    d->external_frame = 0;
    d->cb = VK_NULL_HANDLE;
    d->pipeline = NULL;
    d->compute_pipeline = NULL;
    d->pass_ro_depth = NULL;
    d->wait_count = 0;
    d->imported_count = 0;
    d->exec_error = LNV_OK;
    d->readback_written = false;
    d->barrier_count = 0;
    d->dst_stages = 0;
    d->dst_access = 0;
    d->barrier_wanted = false;
    d->init_count = 0;
    d->deferred_count = 0;
}

static void lnv_vk_destroy(void *self)
{
    LnvVk_ *d = lnv_vk_(self);
    lnv_vk_release_device_(d);
    if (!d->imported && d->instance != VK_NULL_HANDLE) {
        if (d->messenger != VK_NULL_HANDLE && d->it.vkDestroyDebugUtilsMessengerEXT != NULL) {
            d->it.vkDestroyDebugUtilsMessengerEXT(d->instance, d->messenger, NULL);
        }
        d->it.vkDestroyInstance(d->instance, NULL);
    }
    lnv_vk_free_(d, d->waits, (size_t)d->wait_cap * sizeof(VkSemaphore));
    lnv_vk_free_(d, d->wait_stages, (size_t)d->wait_stage_cap * sizeof(VkPipelineStageFlags));
    lnv_vk_free_(d, d->wait_scs, (size_t)d->wait_sc_cap * sizeof(LnvVkSwapchain_ *));
    lnv_vk_free_(d, d->inits, (size_t)d->init_cap * sizeof(LnvVkInit_));
    lnv_vk_free_(d, d->deferred, (size_t)d->deferred_cap * sizeof(LnvVkDeferred_));
    lnv_vk_free_(d, d->imported_used, (size_t)d->imported_cap * sizeof(LnvVkTexture_ *));
    lnv_free(d->allocator, d, sizeof(LnvVk_), LNV_ALIGNOF(LnvVk_));
}

static void lnv_vk_caps(void *self, LnvGpuCaps *out) { *out = lnv_vk_(self)->caps; }

static LnvGpuFormatFeatures lnv_vk_format_features(void *self, LnvGpuFormat format)
{
    LnvVk_ *d = lnv_vk_(self);
    const LnvGpuFormatInfo *info = lnv_gpu_format_info(format);
    VkFormat vkf = lnv_vk_format_(format);
    VkFormatProperties fp;
    VkFormatFeatureFlags opt;
    LnvGpuFormatFeatures bits = 0u;
    if (info == NULL || vkf == VK_FORMAT_UNDEFINED) return 0u;
    memset(&fp, 0, sizeof(fp));
    d->it.vkGetPhysicalDeviceFormatProperties(d->phys, vkf, &fp);
    opt = fp.optimalTilingFeatures;
    if ((opt & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT) != 0u) {
        bits |= LNV_GPU_FORMAT_FEATURE_SAMPLED;
    }
    if ((opt & VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT) != 0u && info->filterable) {
        bits |= LNV_GPU_FORMAT_FEATURE_FILTERABLE;
    }
    if ((opt & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT) != 0u) {
        bits |= LNV_GPU_FORMAT_FEATURE_RENDER_TARGET;
    }
    if ((opt & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT) != 0u && info->blendable) {
        bits |= LNV_GPU_FORMAT_FEATURE_BLENDABLE;
    }
    if (d->swapchain_ext && lnv_gpu_swapchain_format_ok_(format) &&
        (opt & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT) != 0u) {
        bits |= LNV_GPU_FORMAT_FEATURE_SWAPCHAIN;
    }
    if (lnv_gpu_format_is_depth_(format) && (opt & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT) != 0u) {
        bits |= LNV_GPU_FORMAT_FEATURE_DEPTH_STENCIL;
        if (d->caps.max_msaa_samples > 1u) {
            bits |= LNV_GPU_FORMAT_FEATURE_MSAA;
        }
    }
    if ((opt & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT) != 0u && d->caps.max_msaa_samples > 1u) {
        bits |= LNV_GPU_FORMAT_FEATURE_MSAA;
        if (!lnv_gpu_format_is_integer_(format)) {
            bits |= LNV_GPU_FORMAT_FEATURE_MSAA_RESOLVE;
        }
    }
    if (d->storage_image_write_no_fmt && !lnv_gpu_format_is_depth_(format) && !info->srgb &&
        (opt & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT) != 0u) {
        bits |= LNV_GPU_FORMAT_FEATURE_STORAGE;
    }
    return bits;
}

/* ==== Buffers ============================================================================================== */

static LnvResult lnv_vk_new_buffer_(LnvVk_ *d, uint64_t size, VkBufferUsageFlags usage, VmaAllocationCreateFlags flags,
                                    VkBuffer *out_buffer, VmaAllocation *out_alloc, void **out_mapped)
{
    VkBufferCreateInfo bi;
    VmaAllocationCreateInfo ai;
    VmaAllocationInfo info;
    VkResult vr;
    LNV_VK_ZERO(bi);
    bi.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bi.size = size;
    bi.usage = usage;
    bi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    LNV_VK_ZERO(ai);
    ai.usage = VMA_MEMORY_USAGE_AUTO;
    ai.flags = flags;
    vr = vmaCreateBuffer(d->vma, &bi, &ai, out_buffer, out_alloc, &info);
    if (vr != VK_SUCCESS) return lnv_vk_fail_(d, vr, "vmaCreateBuffer");
    if (out_mapped != NULL) *out_mapped = info.pMappedData;
    return LNV_OK;
}

static bool lnv_vk_add_init_(LnvVk_ *d, bool texture, void *object)
{
    if (!lnv_vk_grow_(d, (void **)&d->inits, &d->init_cap, d->init_count + 1u, sizeof(LnvVkInit_))) return false;
    d->inits[d->init_count].texture = texture;
    d->inits[d->init_count].object = object;
    d->init_count++;
    return true;
}

static void lnv_vk_drop_init_(LnvVk_ *d, void *object)
{
    uint32_t i;
    for (i = 0; i < d->init_count; ++i) {
        if (d->inits[i].object == object) {
            d->inits[i] = d->inits[--d->init_count];
            return;
        }
    }
}

/* Staging buffer with `size` bytes from `fill` (called with the mapped pointer). */
static LnvResult lnv_vk_staging_(LnvVk_ *d, uint64_t size, LnvVkStaging_ *out, void **out_mapped)
{
    return lnv_vk_new_buffer_(d, size, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                              VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT,
                              &out->buffer, &out->alloc, out_mapped);
}

static LnvResult lnv_vk_buffer_create(void *self, const LnvGpuBufferDesc *desc, const void *initial, LnvGpuNative *out)
{
    LnvVk_ *d = lnv_vk_(self);
    LnvVkBuffer_ *b = (LnvVkBuffer_ *)lnv_vk_alloc_(d, sizeof(LnvVkBuffer_));
    VkBufferUsageFlags usage = 0;
    VmaAllocationCreateFlags flags = 0;
    void *mapped = NULL;
    LnvResult r;
    if (b == NULL) return lnv_context_fail(d->ctx, LNV_ERR_OUT_OF_MEMORY, "Vulkan: out of memory");
    memset(b, 0, sizeof(*b));
    b->memory = desc->memory;
    b->size = desc->byte_size;
    if (desc->memory == LNV_GPU_MEMORY_READBACK) {
        usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
    } else {
        if (desc->usage & LNV_GPU_BUFFER_VERTEX) usage |= VK_BUFFER_USAGE_VERTEX_BUFFER_BIT;
        if (desc->usage & LNV_GPU_BUFFER_INDEX) usage |= VK_BUFFER_USAGE_INDEX_BUFFER_BIT;
        if (desc->usage & LNV_GPU_BUFFER_UNIFORM) usage |= VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT;
        if (desc->usage & LNV_GPU_BUFFER_STORAGE) usage |= VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
        if (desc->usage & LNV_GPU_BUFFER_INDIRECT) usage |= VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT;
        if (desc->usage & LNV_GPU_BUFFER_COPY_SRC) usage |= VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
        if ((desc->usage & LNV_GPU_BUFFER_COPY_DST) || initial != NULL) usage |= VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    }
    r = lnv_vk_new_buffer_(d, desc->byte_size, usage, flags, &b->buffer, &b->alloc, &mapped);
    if (r != LNV_OK) {
        lnv_vk_free_(d, b, sizeof(LnvVkBuffer_));
        return r;
    }
    b->mapped = (unsigned char *)mapped;
    if (initial != NULL) {
        void *dst = NULL;
        r = lnv_vk_staging_(d, desc->byte_size, &b->init, &dst);
        if (r == LNV_OK) {
            memcpy(dst, initial, (size_t)desc->byte_size);
            (void)vmaFlushAllocation(d->vma, b->init.alloc, 0, VK_WHOLE_SIZE);
            if (!lnv_vk_add_init_(d, false, b)) r = lnv_context_fail(d->ctx, LNV_ERR_OUT_OF_MEMORY, "Vulkan: out of memory");
            else b->init_pending = true;
        }
        if (r != LNV_OK) {
            lnv_vk_staging_free_(d, &b->init);
            vmaDestroyBuffer(d->vma, b->buffer, b->alloc);
            lnv_vk_free_(d, b, sizeof(LnvVkBuffer_));
            return r;
        }
    }
    *out = LNV_VK_NATIVE(b);
    return LNV_OK;
}

static LnvResult lnv_vk_upload_buffer_create(void *self, uint64_t size, LnvGpuNative *out, void **out_mapped)
{
    LnvVk_ *d = lnv_vk_(self);
    LnvVkBuffer_ *b = (LnvVkBuffer_ *)lnv_vk_alloc_(d, sizeof(LnvVkBuffer_));
    void *mapped = NULL;
    LnvResult r;
    if (b == NULL) return lnv_context_fail(d->ctx, LNV_ERR_OUT_OF_MEMORY, "Vulkan: out of memory");
    memset(b, 0, sizeof(*b));
    b->memory = LNV_GPU_MEMORY_UPLOAD;
    b->size = size;
    r = lnv_vk_new_buffer_(d, size,
                           VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT |
                               VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                           VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT,
                           &b->buffer, &b->alloc, &mapped);
    if (r != LNV_OK) {
        lnv_vk_free_(d, b, sizeof(LnvVkBuffer_));
        return r;
    }
    b->mapped = (unsigned char *)mapped;
    *out = LNV_VK_NATIVE(b);
    *out_mapped = mapped;
    return LNV_OK;
}

static void lnv_vk_buffer_free_(LnvVk_ *d, LnvVkBuffer_ *b)
{
    lnv_vk_staging_free_(d, &b->init);
    if (b->buffer != VK_NULL_HANDLE) vmaDestroyBuffer(d->vma, b->buffer, b->alloc);
    lnv_vk_free_(d, b, sizeof(LnvVkBuffer_));
}

static void lnv_vk_buffer_destroy(void *self, LnvGpuNative n)
{
    LnvVk_ *d = lnv_vk_(self);
    LnvVkBuffer_ *b = LNV_VK_PTR(LnvVkBuffer_, n);
    if (b->init_pending) {
        lnv_vk_drop_init_(d, b);
        b->init_pending = false;
    }
    /* The common layer only knows about the application's uses; the initial-data copy may still run. */
    if (b->busy_frame > lnv_vk_safe_frame_(d)) lnv_vk_defer_(d, b->busy_frame, LNV_VK_DEFER_BUFFER, b, NULL);
    else lnv_vk_buffer_free_(d, b);
}

static void lnv_vk_upload_flush(void *self, LnvGpuNative n, uint64_t offset, uint64_t size)
{
    LnvVk_ *d = lnv_vk_(self);
    (void)vmaFlushAllocation(d->vma, LNV_VK_PTR(LnvVkBuffer_, n)->alloc, offset, size);
}

static LnvResult lnv_vk_buffer_read(void *self, LnvGpuNative n, uint64_t offset, void *dst, uint64_t size)
{
    LnvVk_ *d = lnv_vk_(self);
    LnvVkBuffer_ *b = LNV_VK_PTR(LnvVkBuffer_, n);
    VkResult vr = vmaInvalidateAllocation(d->vma, b->alloc, offset, size);
    if (vr != VK_SUCCESS) return lnv_vk_fail_(d, vr, "vmaInvalidateAllocation");
    memcpy(dst, b->mapped + offset, (size_t)size);
    return LNV_OK;
}

/* ==== Textures ================================================================================================ */

static VkResult lnv_vk_view_(const LnvVk_ *d, VkImage image, VkFormat format, VkImageViewType view_type,
                             VkImageAspectFlags aspect, uint32_t base_mip, uint32_t mips, uint32_t base_layer,
                             uint32_t layers, VkImageView *out)
{
    VkImageViewCreateInfo vi;
    LNV_VK_ZERO(vi);
    vi.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    vi.image = image;
    vi.viewType = view_type;
    vi.format = format;
    vi.components.r = VK_COMPONENT_SWIZZLE_IDENTITY;
    vi.components.g = VK_COMPONENT_SWIZZLE_IDENTITY;
    vi.components.b = VK_COMPONENT_SWIZZLE_IDENTITY;
    vi.components.a = VK_COMPONENT_SWIZZLE_IDENTITY;
    vi.subresourceRange.aspectMask = aspect;
    vi.subresourceRange.baseMipLevel = base_mip;
    vi.subresourceRange.levelCount = mips;
    vi.subresourceRange.baseArrayLayer = base_layer;
    vi.subresourceRange.layerCount = layers;
    return d->dt.vkCreateImageView(d->device, &vi, NULL, out);
}

/* Views for `usage` on t->image (all mips/layers for sampling, mip 0 layer 0 for rendering). */
static LnvResult lnv_vk_texture_views_(LnvVk_ *d, LnvVkTexture_ *t, LnvGpuTextureUsage usage)
{
    VkResult vr;
    if (usage & LNV_GPU_TEXTURE_SAMPLED) {
        VkImageViewType vt = VK_IMAGE_VIEW_TYPE_2D;
        if (t->dimension == LNV_GPU_TEXTURE_DIMENSION_2D_ARRAY) vt = VK_IMAGE_VIEW_TYPE_2D_ARRAY;
        else if (t->dimension == LNV_GPU_TEXTURE_DIMENSION_CUBE) vt = VK_IMAGE_VIEW_TYPE_CUBE;
        else if (t->dimension == LNV_GPU_TEXTURE_DIMENSION_CUBE_ARRAY) vt = VK_IMAGE_VIEW_TYPE_CUBE_ARRAY;
        vr = lnv_vk_view_(d, t->image, t->vk_format, vt, lnv_vk_sample_aspect_(t->format), 0u, t->mips, 0u, t->layers,
                          &t->view);
        if (vr != VK_SUCCESS) return lnv_vk_fail_(d, vr, "vkCreateImageView");
    }
    if (usage & (LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_DEPTH_STENCIL)) {
        vr = lnv_vk_view_(d, t->image, t->vk_format, VK_IMAGE_VIEW_TYPE_2D, lnv_vk_aspect_(t->format), 0u, 1u, 0u, 1u,
                          &t->rt_view);
        if (vr != VK_SUCCESS) return lnv_vk_fail_(d, vr, "vkCreateImageView");
    }
    return LNV_OK;
}

static VkImageView lnv_vk_slice_view_(LnvVk_ *d, LnvVkTexture_ *t, uint32_t mip, uint32_t layer)
{
    LnvVkFrame_ *f;
    VkImageView v = VK_NULL_HANDLE;
    VkResult vr;
    if (mip == 0u && layer == 0u && t->rt_view != VK_NULL_HANDLE) return t->rt_view;
    if (mip == 0u && layer == 0u && t->dimension == LNV_GPU_TEXTURE_DIMENSION_2D && t->mips == 1u &&
        t->layers == 1u && t->view != VK_NULL_HANDLE && !lnv_gpu_format_is_depth_(t->format)) {
        return t->view;
    }
    f = &d->frames[d->recording_frame % d->fif];
    if (!lnv_vk_grow_(d, (void **)&f->temp_views, &f->temp_view_cap, f->temp_view_count + 1u, sizeof(VkImageView))) {
        if (d->exec_error == LNV_OK) {
            d->exec_error = lnv_context_fail(d->ctx, LNV_ERR_OUT_OF_MEMORY, "Vulkan: out of memory allocating slice view");
        }
        return VK_NULL_HANDLE;
    }
    vr = lnv_vk_view_(d, t->image, t->vk_format, VK_IMAGE_VIEW_TYPE_2D, lnv_vk_aspect_(t->format), mip, 1u, layer, 1u, &v);
    if (vr != VK_SUCCESS) {
        if (d->exec_error == LNV_OK) d->exec_error = lnv_vk_fail_(d, vr, "vkCreateImageView");
        return VK_NULL_HANDLE;
    }
    f->temp_views[f->temp_view_count++] = v;
    return v;
}

static VkImageView lnv_vk_mip_array_view_(LnvVk_ *d, LnvVkTexture_ *t, uint32_t mip)
{
    LnvVkFrame_ *f;
    VkImageView v = VK_NULL_HANDLE;
    VkResult vr;
    if (mip == 0u && t->mips == 1u && t->dimension == LNV_GPU_TEXTURE_DIMENSION_2D_ARRAY &&
        t->view != VK_NULL_HANDLE) {
        return t->view;
    }
    f = &d->frames[d->recording_frame % d->fif];
    if (!lnv_vk_grow_(d, (void **)&f->temp_views, &f->temp_view_cap, f->temp_view_count + 1u, sizeof(VkImageView))) {
        if (d->exec_error == LNV_OK) {
            d->exec_error = lnv_context_fail(d->ctx, LNV_ERR_OUT_OF_MEMORY, "Vulkan: out of memory allocating array mip view");
        }
        return VK_NULL_HANDLE;
    }
    vr = lnv_vk_view_(d, t->image, t->vk_format, VK_IMAGE_VIEW_TYPE_2D_ARRAY, lnv_vk_aspect_(t->format), mip, 1u, 0u,
                      t->layers, &v);
    if (vr != VK_SUCCESS) {
        if (d->exec_error == LNV_OK) d->exec_error = lnv_vk_fail_(d, vr, "vkCreateImageView");
        return VK_NULL_HANDLE;
    }
    f->temp_views[f->temp_view_count++] = v;
    return v;
}

#if LNV_VK_HAS_ANDROID_AHB
/* A plane has been copied out of it, or will not be. */
static void lnv_vk_picture_done_(LnvVk_ *d, LnvVkTexture_ *picture)
{
    if (--picture->picture_refs != 0u) return;
    if (d->last_picture == picture) d->last_picture = NULL;
    if (picture->busy_frame > lnv_vk_safe_frame_(d)) lnv_vk_defer_(d, picture->busy_frame, LNV_VK_DEFER_TEXTURE, picture, NULL);
    else lnv_vk_texture_free_(d, picture);
}
#endif

static void lnv_vk_texture_free_(LnvVk_ *d, LnvVkTexture_ *t)
{
    if (t->view != VK_NULL_HANDLE) d->dt.vkDestroyImageView(d->device, t->view, NULL);
    if (t->rt_view != VK_NULL_HANDLE) d->dt.vkDestroyImageView(d->device, t->rt_view, NULL);
    lnv_vk_staging_free_(d, &t->init);
    if (t->kind == LNV_VK_TEX_OWNED && t->image != VK_NULL_HANDLE) vmaDestroyImage(d->vma, t->image, t->alloc);
#if LNV_VK_HAS_ANDROID_AHB
    if (t->kind == LNV_VK_TEX_AHB_IMPORTED) {
        if (t->image != VK_NULL_HANDLE) d->dt.vkDestroyImage(d->device, t->image, NULL);
        if (t->external_memory != VK_NULL_HANDLE) d->dt.vkFreeMemory(d->device, t->external_memory, NULL);
        if (t->ahb != NULL) AHardwareBuffer_release(t->ahb);
    }
    if (t->picture != NULL) lnv_vk_picture_done_(d, t->picture);
#endif
    if (t->kind != LNV_VK_TEX_SWAPCHAIN) lnv_vk_free_(d, t, sizeof(LnvVkTexture_));
}

static LnvResult lnv_vk_texture_create(void *self, const LnvGpuTextureDesc *desc, const LnvGpuTextureData *initial,
                                       LnvGpuNative *out)
{
    LnvVk_ *d = lnv_vk_(self);
    LnvVkTexture_ *t;
    VkImageCreateInfo ii;
    VmaAllocationCreateInfo ai;
    VkFormat vf = lnv_vk_format_(desc->format);
    const char *missing;
    uint32_t m;
    LnvResult r;
    VkResult vr;
    missing = lnv_vk_missing_feature_(d, vf, desc->usage | (initial != NULL ? LNV_GPU_TEXTURE_COPY_DST : 0u));
    if (missing[0] != '\0') {
        return lnv_context_fail(d->ctx, LNV_ERR_UNSUPPORTED, "Vulkan: this device does not support %s %s textures", missing,
                                lnv_vk_format_name_(desc->format));
    }
    if (desc->mip_levels > LNV_VK_MAX_MIPS) {
        return lnv_context_fail(d->ctx, LNV_ERR_LIMIT_EXCEEDED, "Vulkan: at most %u mip levels", (unsigned)LNV_VK_MAX_MIPS);
    }
    t = (LnvVkTexture_ *)lnv_vk_alloc_(d, sizeof(LnvVkTexture_));
    if (t == NULL) return lnv_context_fail(d->ctx, LNV_ERR_OUT_OF_MEMORY, "Vulkan: out of memory");
    memset(t, 0, sizeof(*t));
    t->kind = LNV_VK_TEX_OWNED;
    t->vk_format = vf;
    t->format = desc->format;
    t->dimension = desc->dimension;
    t->width = desc->width;
    t->height = desc->height;
    t->mips = desc->mip_levels;
    t->layers = desc->array_layers;
    t->sample_count = desc->sample_count != 0u ? desc->sample_count : 1u;
    for (m = 0; m < LNV_VK_MAX_MIPS; ++m) t->layout[m] = VK_IMAGE_LAYOUT_UNDEFINED;
    LNV_VK_ZERO(ii);
    ii.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    if (desc->dimension == LNV_GPU_TEXTURE_DIMENSION_CUBE || desc->dimension == LNV_GPU_TEXTURE_DIMENSION_CUBE_ARRAY) {
        ii.flags |= VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT;
    }
    ii.imageType = VK_IMAGE_TYPE_2D;
    ii.format = vf;
    ii.extent.width = desc->width;
    ii.extent.height = desc->height;
    ii.extent.depth = 1;
    ii.mipLevels = desc->mip_levels;
    ii.arrayLayers = desc->array_layers;
    ii.samples = lnv_vk_samples_(t->sample_count);
    ii.tiling = VK_IMAGE_TILING_OPTIMAL;
    if (desc->usage & LNV_GPU_TEXTURE_SAMPLED) ii.usage |= VK_IMAGE_USAGE_SAMPLED_BIT;
    if (desc->usage & LNV_GPU_TEXTURE_RENDER_TARGET) ii.usage |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    if (desc->usage & LNV_GPU_TEXTURE_DEPTH_STENCIL) ii.usage |= VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
    if (desc->usage & LNV_GPU_TEXTURE_STORAGE) ii.usage |= VK_IMAGE_USAGE_STORAGE_BIT;
    if (desc->usage & LNV_GPU_TEXTURE_COPY_SRC) ii.usage |= VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    if ((desc->usage & LNV_GPU_TEXTURE_COPY_DST) || initial != NULL) ii.usage |= VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    if (t->sample_count > 1u && d->it.vkGetPhysicalDeviceImageFormatProperties != NULL) {
        VkImageFormatProperties ifp;
        LNV_VK_ZERO(ifp);
        vr = d->it.vkGetPhysicalDeviceImageFormatProperties(d->phys, ii.format, ii.imageType, ii.tiling, ii.usage,
                                                            ii.flags, &ifp);
        if (vr != VK_SUCCESS || (ifp.sampleCounts & ii.samples) == 0u) {
            const uint32_t samples = t->sample_count;
            lnv_vk_free_(d, t, sizeof(LnvVkTexture_));
            return lnv_context_fail(d->ctx, LNV_ERR_UNSUPPORTED,
                                    "Vulkan: format %s does not support %u MSAA samples with this usage",
                                    lnv_vk_format_name_(desc->format), (unsigned)samples);
        }
    }
    ii.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    ii.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    LNV_VK_ZERO(ai);
    ai.usage = VMA_MEMORY_USAGE_AUTO;
    vr = vmaCreateImage(d->vma, &ii, &ai, &t->image, &t->alloc, NULL);
    if (vr != VK_SUCCESS) {
        lnv_vk_free_(d, t, sizeof(LnvVkTexture_));
        return lnv_vk_fail_(d, vr, "vmaCreateImage");
    }
    r = lnv_vk_texture_views_(d, t, desc->usage);
    if (r == LNV_OK && initial != NULL) {
        uint64_t row = (uint64_t)desc->width * lnv_vk_bytes_per_pixel_(desc->format);
        uint64_t slice = row * desc->height;
        uint64_t total = 0;
        void *dst = NULL;
        if (lnv_mul_overflow_u64(slice, desc->array_layers, &total)) {
            r = lnv_context_fail(d->ctx, LNV_ERR_OVERFLOW, "Vulkan: initial texture size overflows");
        } else {
            r = lnv_vk_staging_(d, total, &t->init, &dst);
        }
        if (r == LNV_OK) {
            uint32_t layer, y;
            for (layer = 0; layer < desc->array_layers; ++layer) {
                unsigned char *layer_dst = (unsigned char *)dst + (uint64_t)layer * slice;
                for (y = 0; y < desc->height; ++y) {
                    memcpy(layer_dst + row * y,
                           (const unsigned char *)initial[layer].data + (uint64_t)initial[layer].row_pitch * y, (size_t)row);
                }
            }
            (void)vmaFlushAllocation(d->vma, t->init.alloc, 0, VK_WHOLE_SIZE);
            if (!lnv_vk_add_init_(d, true, t)) r = lnv_context_fail(d->ctx, LNV_ERR_OUT_OF_MEMORY, "Vulkan: out of memory");
            else t->init_pending = true;
        }
    }
    if (r != LNV_OK) {
        lnv_vk_texture_free_(d, t);
        return r;
    }
    *out = LNV_VK_NATIVE(t);
    return LNV_OK;
}

static void lnv_vk_texture_destroy(void *self, LnvGpuNative n)
{
    LnvVk_ *d = lnv_vk_(self);
    LnvVkTexture_ *t = LNV_VK_PTR(LnvVkTexture_, n);
    if (t->init_pending) {
        lnv_vk_drop_init_(d, t);
        t->init_pending = false;
    }
    if (t->busy_frame > lnv_vk_safe_frame_(d)) lnv_vk_defer_(d, t->busy_frame, LNV_VK_DEFER_TEXTURE, t, NULL);
    else lnv_vk_texture_free_(d, t);
}

/* ==== Samplers, shaders ===================================================================================== */

static VkSamplerAddressMode lnv_vk_address_(LnvGpuAddressMode m)
{
    switch (m) {
    case LNV_GPU_ADDRESS_REPEAT: return VK_SAMPLER_ADDRESS_MODE_REPEAT;
    case LNV_GPU_ADDRESS_MIRROR_REPEAT: return VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT;
    default: return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    }
}

static LnvResult lnv_vk_sampler_create(void *self, const LnvGpuSamplerDesc *desc, LnvGpuNative *out)
{
    LnvVk_ *d = lnv_vk_(self);
    VkSamplerCreateInfo si;
    VkSampler s = VK_NULL_HANDLE;
    VkResult vr;
    LNV_VK_ZERO(si);
    si.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    si.magFilter = desc->mag_filter == LNV_GPU_FILTER_LINEAR ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    si.minFilter = desc->min_filter == LNV_GPU_FILTER_LINEAR ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    si.mipmapMode = desc->mip_filter == LNV_GPU_FILTER_LINEAR ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST;
    si.addressModeU = lnv_vk_address_(desc->address_u);
    si.addressModeV = lnv_vk_address_(desc->address_v);
    si.addressModeW = lnv_vk_address_(desc->address_w);
    if (desc->max_anisotropy > 1u) {
        if (!d->anisotropy) {
            return lnv_context_fail(d->ctx, LNV_ERR_UNSUPPORTED, "Vulkan: this device does not support anisotropic filtering");
        }
        si.anisotropyEnable = VK_TRUE;
        si.maxAnisotropy = (float)desc->max_anisotropy;
        if (si.maxAnisotropy > d->props.limits.maxSamplerAnisotropy) si.maxAnisotropy = d->props.limits.maxSamplerAnisotropy;
    }
    if (desc->compare != LNV_GPU_COMPARE_NONE) {
        si.compareEnable = VK_TRUE;
        si.compareOp = lnv_vk_compare_(desc->compare);
    } else {
        si.compareEnable = VK_FALSE;
        si.compareOp = VK_COMPARE_OP_NEVER;
    }
    si.minLod = desc->min_lod;
    si.maxLod = (desc->min_lod == 0.0f && desc->max_lod == 0.0f) ? VK_LOD_CLAMP_NONE : desc->max_lod;
    si.borderColor = VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK;
    vr = d->dt.vkCreateSampler(d->device, &si, NULL, &s);
    if (vr != VK_SUCCESS) return lnv_vk_fail_(d, vr, "vkCreateSampler");
    *out = (LnvGpuNative)LNV_VK_U64(s);
    return LNV_OK;
}

static void lnv_vk_sampler_destroy(void *self, LnvGpuNative n)
{
    LnvVk_ *d = lnv_vk_(self);
#if VK_USE_64_BIT_PTR_DEFINES == 1
    d->dt.vkDestroySampler(d->device, (VkSampler)(uintptr_t)n, NULL);
#else
    d->dt.vkDestroySampler(d->device, (VkSampler)n, NULL);
#endif
}

#if VK_USE_64_BIT_PTR_DEFINES == 1
#  define LNV_VK_SAMPLER(n) ((VkSampler)(uintptr_t)(n))
#else
#  define LNV_VK_SAMPLER(n) ((VkSampler)(n))
#endif

static LnvResult lnv_vk_shader_create(void *self, const LnvGpuShaderDesc *desc, LnvGpuNative *out)
{
    LnvVk_ *d = lnv_vk_(self);
    LnvVkShader_ *s;
    VkShaderModuleCreateInfo mi;
    const char *entry = desc->entry_point != NULL ? desc->entry_point : "main";
    uint32_t *aligned = NULL;
    VkResult vr;
    if ((desc->code_size & 3u) != 0) {
        return lnv_context_fail(d->ctx, LNV_ERR_INVALID_ARGUMENT, "Vulkan: SPIR-V code size %llu is not a multiple of 4",
                                (unsigned long long)desc->code_size);
    }
    s = (LnvVkShader_ *)lnv_vk_alloc_(d, sizeof(LnvVkShader_));
    if (s == NULL) return lnv_context_fail(d->ctx, LNV_ERR_OUT_OF_MEMORY, "Vulkan: out of memory");
    memset(s, 0, sizeof(*s));
    s->stage = desc->stage;
    s->entry_size = strlen(entry) + 1u;
    s->entry = (char *)lnv_vk_alloc_(d, s->entry_size);
    if (s->entry == NULL) {
        lnv_vk_free_(d, s, sizeof(LnvVkShader_));
        return lnv_context_fail(d->ctx, LNV_ERR_OUT_OF_MEMORY, "Vulkan: out of memory");
    }
    memcpy(s->entry, entry, s->entry_size);
    s->binding_count = desc->binding_count;
    if (desc->binding_count != 0) memcpy(s->bindings, desc->bindings, desc->binding_count * sizeof(LnvGpuBindingDecl));
    LNV_VK_ZERO(mi);
    mi.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    mi.codeSize = desc->code_size;
    if (((uintptr_t)desc->code & 3u) != 0) {   /* pCode must be 4-byte aligned */
        aligned = (uint32_t *)lnv_vk_alloc_(d, desc->code_size);
        if (aligned == NULL) {
            lnv_vk_free_(d, s->entry, s->entry_size);
            lnv_vk_free_(d, s, sizeof(LnvVkShader_));
            return lnv_context_fail(d->ctx, LNV_ERR_OUT_OF_MEMORY, "Vulkan: out of memory");
        }
        memcpy(aligned, desc->code, desc->code_size);
        mi.pCode = aligned;
    } else {
        mi.pCode = (const uint32_t *)desc->code;
    }
    vr = d->dt.vkCreateShaderModule(d->device, &mi, NULL, &s->module);
    lnv_vk_free_(d, aligned, desc->code_size);
    if (vr != VK_SUCCESS) {
        lnv_vk_free_(d, s->entry, s->entry_size);
        lnv_vk_free_(d, s, sizeof(LnvVkShader_));
        return lnv_vk_fail_(d, vr, "vkCreateShaderModule");
    }
    *out = LNV_VK_NATIVE(s);
    return LNV_OK;
}

static void lnv_vk_shader_destroy(void *self, LnvGpuNative n)
{
    LnvVk_ *d = lnv_vk_(self);
    LnvVkShader_ *s = LNV_VK_PTR(LnvVkShader_, n);
    d->dt.vkDestroyShaderModule(d->device, s->module, NULL);
    lnv_vk_free_(d, s->entry, s->entry_size);
    lnv_vk_free_(d, s, sizeof(LnvVkShader_));
}

/* ==== Pipelines ============================================================================================ */

static VkBlendFactor lnv_vk_blend_(LnvGpuBlendFactor f)
{
    switch (f) {
    case LNV_GPU_BLEND_ZERO: return VK_BLEND_FACTOR_ZERO;
    case LNV_GPU_BLEND_ONE: return VK_BLEND_FACTOR_ONE;
    case LNV_GPU_BLEND_SRC_COLOR: return VK_BLEND_FACTOR_SRC_COLOR;
    case LNV_GPU_BLEND_ONE_MINUS_SRC_COLOR: return VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR;
    case LNV_GPU_BLEND_SRC_ALPHA: return VK_BLEND_FACTOR_SRC_ALPHA;
    case LNV_GPU_BLEND_ONE_MINUS_SRC_ALPHA: return VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    case LNV_GPU_BLEND_DST_COLOR: return VK_BLEND_FACTOR_DST_COLOR;
    case LNV_GPU_BLEND_ONE_MINUS_DST_COLOR: return VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR;
    case LNV_GPU_BLEND_DST_ALPHA: return VK_BLEND_FACTOR_DST_ALPHA;
    case LNV_GPU_BLEND_ONE_MINUS_DST_ALPHA: return VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA;
    default: return VK_BLEND_FACTOR_ONE;
    }
}

static VkBlendOp lnv_vk_blend_op_(LnvGpuBlendOp op)
{
    switch (op) {
    case LNV_GPU_BLEND_OP_SUBTRACT: return VK_BLEND_OP_SUBTRACT;
    case LNV_GPU_BLEND_OP_REVERSE_SUBTRACT: return VK_BLEND_OP_REVERSE_SUBTRACT;
    case LNV_GPU_BLEND_OP_MIN: return VK_BLEND_OP_MIN;
    case LNV_GPU_BLEND_OP_MAX: return VK_BLEND_OP_MAX;
    default: return VK_BLEND_OP_ADD;
    }
}

static VkPrimitiveTopology lnv_vk_topology_(LnvGpuTopology t)
{
    switch (t) {
    case LNV_GPU_TOPOLOGY_TRIANGLE_STRIP: return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;
    case LNV_GPU_TOPOLOGY_LINE_LIST: return VK_PRIMITIVE_TOPOLOGY_LINE_LIST;
    case LNV_GPU_TOPOLOGY_LINE_STRIP: return VK_PRIMITIVE_TOPOLOGY_LINE_STRIP;
    case LNV_GPU_TOPOLOGY_POINT_LIST: return VK_PRIMITIVE_TOPOLOGY_POINT_LIST;
    default: return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    }
}

static VkColorComponentFlags lnv_vk_write_mask_(uint32_t m)
{
    VkColorComponentFlags f = 0;
    if (m == 0) return VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
    if (m & LNV_GPU_WRITE_NONE) return 0;
    if (m & LNV_GPU_WRITE_R) f |= VK_COLOR_COMPONENT_R_BIT;
    if (m & LNV_GPU_WRITE_G) f |= VK_COLOR_COMPONENT_G_BIT;
    if (m & LNV_GPU_WRITE_B) f |= VK_COLOR_COMPONENT_B_BIT;
    if (m & LNV_GPU_WRITE_A) f |= VK_COLOR_COMPONENT_A_BIT;
    return f;
}

static VkDescriptorType lnv_vk_descriptor_type_(LnvGpuBindingKind k)
{
    switch (k) {
    case LNV_GPU_BINDING_UNIFORM_BUFFER: return VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    case LNV_GPU_BINDING_TEXTURE:
    case LNV_GPU_BINDING_TEXTURE_ARRAY:
    case LNV_GPU_BINDING_TEXTURE_CUBE:
    case LNV_GPU_BINDING_TEXTURE_CUBE_ARRAY: return VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
    case LNV_GPU_BINDING_STORAGE_BUFFER_RO:
    case LNV_GPU_BINDING_STORAGE_BUFFER_RW: return VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    case LNV_GPU_BINDING_STORAGE_TEXTURE:
    case LNV_GPU_BINDING_STORAGE_TEXTURE_ARRAY: return VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    default: return VK_DESCRIPTOR_TYPE_SAMPLER;
    }
}

static void lnv_vk_pipeline_free_(LnvVk_ *d, LnvVkPipeline_ *p)
{
    uint32_t g;
    if (p->pipeline != VK_NULL_HANDLE) d->dt.vkDestroyPipeline(d->device, p->pipeline, NULL);
    if (p->layout != VK_NULL_HANDLE) d->dt.vkDestroyPipelineLayout(d->device, p->layout, NULL);
    for (g = 0; g < LNV_GPU_MAX_BIND_GROUPS; ++g) {
        if (p->set_layouts[g] != VK_NULL_HANDLE) d->dt.vkDestroyDescriptorSetLayout(d->device, p->set_layouts[g], NULL);
    }
    lnv_vk_free_(d, p, sizeof(LnvVkPipeline_));
}

static bool lnv_vk_same_target_(const LnvGpuColorTarget *a, const LnvGpuColorTarget *b)
{
    if (a->write_mask != b->write_mask || a->blend.enabled != b->blend.enabled) return false;
    if (!a->blend.enabled) return true;
    return a->blend.src_color == b->blend.src_color && a->blend.dst_color == b->blend.dst_color &&
           a->blend.color_op == b->blend.color_op && a->blend.src_alpha == b->blend.src_alpha &&
           a->blend.dst_alpha == b->blend.dst_alpha && a->blend.alpha_op == b->blend.alpha_op;
}

static LnvResult lnv_vk_pipeline_create(void *self, const LnvGpuPipelineDesc *desc, LnvGpuNative vsn, LnvGpuNative fsn,
                                        LnvGpuNative *out)
{
    LnvVk_ *d = lnv_vk_(self);
    const LnvVkShader_ *shaders[2];
    VkShaderStageFlags stage_flags[LNV_GPU_MAX_BIND_GROUPS][LNV_GPU_MAX_BINDINGS_PER_GROUP];
    VkPipelineShaderStageCreateInfo stages[2];
    VkVertexInputBindingDescription vbind[LNV_GPU_MAX_VERTEX_BUFFERS];
    VkVertexInputAttributeDescription vattr[LNV_GPU_MAX_VERTEX_ATTRIBUTES];
    VkPipelineVertexInputStateCreateInfo vi;
    VkPipelineInputAssemblyStateCreateInfo ia;
    VkPipelineViewportStateCreateInfo vp;
    VkPipelineRasterizationStateCreateInfo rs;
    VkPipelineMultisampleStateCreateInfo ms;
    VkPipelineDepthStencilStateCreateInfo ds;
    VkPipelineColorBlendAttachmentState blend[LNV_GPU_MAX_COLOR_TARGETS];
    VkPipelineColorBlendStateCreateInfo cb;
    VkDynamicState dyn_states[3];
    VkPipelineDynamicStateCreateInfo dyn;
    VkFormat color_formats[LNV_GPU_MAX_COLOR_TARGETS];
    VkPipelineRenderingCreateInfo ri;
    VkPipelineLayoutCreateInfo li;
    VkGraphicsPipelineCreateInfo gi;
    LnvVkPipeline_ *p;
    int64_t began;
    uint32_t i, g, s, stage_count;
    VkResult vr;
    shaders[0] = LNV_VK_PTR(const LnvVkShader_, vsn);
    shaders[1] = fsn != 0 ? LNV_VK_PTR(const LnvVkShader_, fsn) : NULL;
    stage_count = shaders[1] != NULL ? 2u : 1u;
    for (i = 1; i < desc->color_target_count; ++i) {
        if (!d->independent_blend && !lnv_vk_same_target_(&desc->color_targets[0], &desc->color_targets[i])) {
            return lnv_context_fail(d->ctx, LNV_ERR_UNSUPPORTED,
                                    "Vulkan: different blend states per color target need independentBlend, which this "
                                    "device lacks");
        }
    }
    for (i = 0; i < desc->color_target_count; ++i) {
        VkFormatProperties fp;
        d->it.vkGetPhysicalDeviceFormatProperties(d->phys, lnv_vk_format_(desc->color_targets[i].format), &fp);
        if (desc->color_targets[i].blend.enabled && !(fp.optimalTilingFeatures & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT)) {
            return lnv_context_fail(d->ctx, LNV_ERR_UNSUPPORTED, "Vulkan: this device cannot blend into %s",
                                    lnv_vk_format_name_(desc->color_targets[i].format));
        }
    }
    if (desc->depth_stencil != NULL && desc->depth_stencil->format != LNV_GPU_FORMAT_UNDEFINED) {
        VkFormatProperties fp;
        d->it.vkGetPhysicalDeviceFormatProperties(d->phys, lnv_vk_format_(desc->depth_stencil->format), &fp);
        if (!(fp.optimalTilingFeatures & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT)) {
            return lnv_context_fail(d->ctx, LNV_ERR_UNSUPPORTED, "Vulkan: this device does not support depth/stencil format %s",
                                    lnv_vk_format_name_(desc->depth_stencil->format));
        }
    }
    p = (LnvVkPipeline_ *)lnv_vk_alloc_(d, sizeof(LnvVkPipeline_));
    if (p == NULL) return lnv_context_fail(d->ctx, LNV_ERR_OUT_OF_MEMORY, "Vulkan: out of memory");
    memset(p, 0, sizeof(*p));
    memset(stage_flags, 0, sizeof(stage_flags));

    /* layout: merge active stages' bindings */
    for (s = 0; s < stage_count; ++s) {
        VkShaderStageFlags sf = s == 0 ? VK_SHADER_STAGE_VERTEX_BIT : VK_SHADER_STAGE_FRAGMENT_BIT;
        for (i = 0; i < shaders[s]->binding_count; ++i) {
            const LnvGpuBindingDecl *b = &shaders[s]->bindings[i];
            p->binding_mask[b->group] |= 1u << b->binding;
            p->kind[b->group][b->binding] = b->kind;
            stage_flags[b->group][b->binding] |= sf;
            if (b->group + 1u > p->set_count) p->set_count = b->group + 1u;
        }
    }
    for (g = 0; g < p->set_count; ++g) {
        VkDescriptorSetLayoutBinding lb[LNV_GPU_MAX_BINDINGS_PER_GROUP];
        VkDescriptorSetLayoutCreateInfo sli;
        uint32_t n = 0, b;
        for (b = 0; b < LNV_GPU_MAX_BINDINGS_PER_GROUP; ++b) {
            if (!(p->binding_mask[g] & (1u << b))) continue;
            LNV_VK_ZERO(lb[n]);
            lb[n].binding = b;
            lb[n].descriptorType = lnv_vk_descriptor_type_(p->kind[g][b]);
            lb[n].descriptorCount = 1;
            lb[n].stageFlags = stage_flags[g][b];
            n++;
        }
        LNV_VK_ZERO(sli);
        sli.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
        sli.bindingCount = n;
        sli.pBindings = lb;
        vr = d->dt.vkCreateDescriptorSetLayout(d->device, &sli, NULL, &p->set_layouts[g]);
        if (vr != VK_SUCCESS) {
            lnv_vk_pipeline_free_(d, p);
            return lnv_vk_fail_(d, vr, "vkCreateDescriptorSetLayout");
        }
    }
    LNV_VK_ZERO(li);
    li.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    li.setLayoutCount = p->set_count;
    li.pSetLayouts = p->set_layouts;
    vr = d->dt.vkCreatePipelineLayout(d->device, &li, NULL, &p->layout);
    if (vr != VK_SUCCESS) {
        lnv_vk_pipeline_free_(d, p);
        return lnv_vk_fail_(d, vr, "vkCreatePipelineLayout");
    }

    for (s = 0; s < stage_count; ++s) {
        LNV_VK_ZERO(stages[s]);
        stages[s].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        stages[s].stage = s == 0 ? VK_SHADER_STAGE_VERTEX_BIT : VK_SHADER_STAGE_FRAGMENT_BIT;
        stages[s].module = shaders[s]->module;
        stages[s].pName = shaders[s]->entry;
    }
    for (i = 0; i < desc->vertex_buffer_count; ++i) {
        vbind[i].binding = i;
        vbind[i].stride = desc->vertex_buffers[i].stride;
        vbind[i].inputRate = desc->vertex_buffers[i].step == LNV_GPU_STEP_INSTANCE ? VK_VERTEX_INPUT_RATE_INSTANCE
                                                                                   : VK_VERTEX_INPUT_RATE_VERTEX;
    }
    for (i = 0; i < desc->attribute_count; ++i) {
        vattr[i].location = desc->attributes[i].location;
        vattr[i].binding = desc->attributes[i].buffer;
        vattr[i].format = lnv_vk_vertex_format_(desc->attributes[i].format);
        vattr[i].offset = desc->attributes[i].offset;
    }
    LNV_VK_ZERO(vi);
    vi.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
    vi.vertexBindingDescriptionCount = desc->vertex_buffer_count;
    vi.pVertexBindingDescriptions = vbind;
    vi.vertexAttributeDescriptionCount = desc->attribute_count;
    vi.pVertexAttributeDescriptions = vattr;
    LNV_VK_ZERO(ia);
    ia.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
    ia.topology = lnv_vk_topology_(desc->topology);
    /* D3D11 always cuts strips at the all-ones index; do the same. */
    ia.primitiveRestartEnable = (desc->topology == LNV_GPU_TOPOLOGY_TRIANGLE_STRIP || desc->topology == LNV_GPU_TOPOLOGY_LINE_STRIP)
                                    ? VK_TRUE
                                    : VK_FALSE;
    LNV_VK_ZERO(vp);
    vp.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
    vp.viewportCount = 1;
    vp.scissorCount = 1;
    LNV_VK_ZERO(rs);
    rs.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
    rs.polygonMode = VK_POLYGON_MODE_FILL;
    rs.cullMode = desc->cull_mode == LNV_GPU_CULL_FRONT  ? VK_CULL_MODE_FRONT_BIT
                : desc->cull_mode == LNV_GPU_CULL_BACK ? VK_CULL_MODE_BACK_BIT
                                                       : VK_CULL_MODE_NONE;
    /* Winding is decided in framebuffer coordinates; with the flipped viewport those show the
     * image the same way up as D3D, so the API's convention maps directly. */
    rs.frontFace = desc->front_face == LNV_GPU_FRONT_CW ? VK_FRONT_FACE_CLOCKWISE : VK_FRONT_FACE_COUNTER_CLOCKWISE;
    rs.lineWidth = 1.0f;
    LNV_VK_ZERO(ds);
    ds.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
    ds.depthCompareOp = VK_COMPARE_OP_ALWAYS;
    LNV_VK_ZERO(ri);
    ri.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO;
    ri.colorAttachmentCount = desc->color_target_count;
    ri.pColorAttachmentFormats = color_formats;
    if (desc->depth_stencil != NULL && desc->depth_stencil->format != LNV_GPU_FORMAT_UNDEFINED) {
        const LnvGpuDepthStencilState *dsv = desc->depth_stencil;
        VkFormat df = lnv_vk_format_(dsv->format);
        ri.depthAttachmentFormat = df;
        if (lnv_gpu_format_has_stencil_(dsv->format)) ri.stencilAttachmentFormat = df;
        ds.depthTestEnable = dsv->depth_test ? VK_TRUE : VK_FALSE;
        ds.depthWriteEnable = dsv->depth_write ? VK_TRUE : VK_FALSE;
        ds.depthCompareOp = dsv->depth_test ? lnv_vk_compare_(dsv->depth_compare) : VK_COMPARE_OP_ALWAYS;
        ds.stencilTestEnable = dsv->stencil_test ? VK_TRUE : VK_FALSE;
        ds.front.failOp = lnv_vk_stencil_op_(dsv->stencil_front.fail_op);
        ds.front.passOp = lnv_vk_stencil_op_(dsv->stencil_front.pass_op);
        ds.front.depthFailOp = lnv_vk_stencil_op_(dsv->stencil_front.depth_fail_op);
        ds.front.compareOp = lnv_vk_compare_(dsv->stencil_front.compare);
        ds.front.compareMask = dsv->stencil_read_mask;
        ds.front.writeMask = dsv->stencil_write_mask;
        ds.front.reference = 0u;
        ds.back.failOp = lnv_vk_stencil_op_(dsv->stencil_back.fail_op);
        ds.back.passOp = lnv_vk_stencil_op_(dsv->stencil_back.pass_op);
        ds.back.depthFailOp = lnv_vk_stencil_op_(dsv->stencil_back.depth_fail_op);
        ds.back.compareOp = lnv_vk_compare_(dsv->stencil_back.compare);
        ds.back.compareMask = dsv->stencil_read_mask;
        ds.back.writeMask = dsv->stencil_write_mask;
        ds.back.reference = 0u;
        if (dsv->depth_bias != 0 || dsv->depth_bias_slope_scale != 0.0f) {
            rs.depthBiasEnable = VK_TRUE;
            rs.depthBiasConstantFactor = (float)dsv->depth_bias;
            rs.depthBiasSlopeFactor = dsv->depth_bias_slope_scale;
            rs.depthBiasClamp = d->depth_bias_clamp ? dsv->depth_bias_clamp : 0.0f;
        }
    }
    LNV_VK_ZERO(ms);
    ms.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
    ms.rasterizationSamples = lnv_vk_samples_(desc->sample_count != 0u ? desc->sample_count : 1u);
    for (i = 0; i < desc->color_target_count; ++i) {
        const LnvGpuColorTarget *t = &desc->color_targets[i];
        LNV_VK_ZERO(blend[i]);
        blend[i].blendEnable = t->blend.enabled ? VK_TRUE : VK_FALSE;
        blend[i].srcColorBlendFactor = lnv_vk_blend_(t->blend.src_color);
        blend[i].dstColorBlendFactor = lnv_vk_blend_(t->blend.dst_color);
        blend[i].colorBlendOp = lnv_vk_blend_op_(t->blend.color_op);
        blend[i].srcAlphaBlendFactor = lnv_vk_blend_(t->blend.src_alpha);
        blend[i].dstAlphaBlendFactor = lnv_vk_blend_(t->blend.dst_alpha);
        blend[i].alphaBlendOp = lnv_vk_blend_op_(t->blend.alpha_op);
        blend[i].colorWriteMask = lnv_vk_write_mask_(t->write_mask);
        color_formats[i] = lnv_vk_format_(t->format);
    }
    LNV_VK_ZERO(cb);
    cb.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
    cb.attachmentCount = desc->color_target_count;
    cb.pAttachments = blend;
    dyn_states[0] = VK_DYNAMIC_STATE_VIEWPORT;
    dyn_states[1] = VK_DYNAMIC_STATE_SCISSOR;
    dyn_states[2] = VK_DYNAMIC_STATE_STENCIL_REFERENCE;
    LNV_VK_ZERO(dyn);
    dyn.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
    dyn.dynamicStateCount = 3;
    dyn.pDynamicStates = dyn_states;
    LNV_VK_ZERO(gi);
    gi.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
    gi.pNext = &ri;
    gi.stageCount = stage_count;
    gi.pStages = stages;
    gi.pVertexInputState = &vi;
    gi.pInputAssemblyState = &ia;
    gi.pViewportState = &vp;
    gi.pRasterizationState = &rs;
    gi.pMultisampleState = &ms;
    gi.pDepthStencilState = &ds;
    gi.pColorBlendState = &cb;
    gi.pDynamicState = &dyn;
    gi.layout = p->layout;
    began = lnv_time_now_ns();
    vr = d->dt.vkCreateGraphicsPipelines(d->device, d->made, 1, &gi, NULL, &p->pipeline);
    if (vr != VK_SUCCESS) {
        lnv_vk_pipeline_free_(d, p);
        return lnv_vk_fail_(d, vr, "vkCreateGraphicsPipelines");
    }
    LNV_LOG_DEBUGF(d->ctx, "gpu", "Vulkan: pipeline in %.3f ms: %s", (double)(lnv_time_now_ns() - began) / 1e6,
                   desc->debug_name != NULL ? desc->debug_name : "");
    *out = LNV_VK_NATIVE(p);
    return LNV_OK;
}

static void lnv_vk_pipeline_destroy(void *self, LnvGpuNative n)
{
    lnv_vk_pipeline_free_(lnv_vk_(self), LNV_VK_PTR(LnvVkPipeline_, n));
}

static LnvResult lnv_vk_compute_pipeline_create(void *self, const LnvGpuComputePipelineDesc *desc, LnvGpuNative csn,
                                                LnvGpuNative *out)
{
    LnvVk_ *d = lnv_vk_(self);
    const LnvVkShader_ *cs = LNV_VK_PTR(const LnvVkShader_, csn);
    LnvVkPipeline_ *p;
    VkPipelineLayoutCreateInfo li;
    VkComputePipelineCreateInfo ci;
    uint32_t i, g;
    VkResult vr;
    LNV_UNUSED(desc);
    p = (LnvVkPipeline_ *)lnv_vk_alloc_(d, sizeof(LnvVkPipeline_));
    if (p == NULL) return lnv_context_fail(d->ctx, LNV_ERR_OUT_OF_MEMORY, "Vulkan: out of memory");
    memset(p, 0, sizeof(*p));
    for (i = 0; i < cs->binding_count; ++i) {
        const LnvGpuBindingDecl *b = &cs->bindings[i];
        p->binding_mask[b->group] |= 1u << b->binding;
        p->kind[b->group][b->binding] = b->kind;
        if (b->group + 1u > p->set_count) p->set_count = b->group + 1u;
    }
    for (g = 0; g < p->set_count; ++g) {
        VkDescriptorSetLayoutBinding lb[LNV_GPU_MAX_BINDINGS_PER_GROUP];
        VkDescriptorSetLayoutCreateInfo sli;
        uint32_t n = 0, b;
        for (b = 0; b < LNV_GPU_MAX_BINDINGS_PER_GROUP; ++b) {
            if (!(p->binding_mask[g] & (1u << b))) continue;
            LNV_VK_ZERO(lb[n]);
            lb[n].binding = b;
            lb[n].descriptorType = lnv_vk_descriptor_type_(p->kind[g][b]);
            lb[n].descriptorCount = 1;
            lb[n].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
            n++;
        }
        LNV_VK_ZERO(sli);
        sli.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
        sli.bindingCount = n;
        sli.pBindings = lb;
        vr = d->dt.vkCreateDescriptorSetLayout(d->device, &sli, NULL, &p->set_layouts[g]);
        if (vr != VK_SUCCESS) {
            lnv_vk_pipeline_free_(d, p);
            return lnv_vk_fail_(d, vr, "vkCreateDescriptorSetLayout");
        }
    }
    LNV_VK_ZERO(li);
    li.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    li.setLayoutCount = p->set_count;
    li.pSetLayouts = p->set_layouts;
    vr = d->dt.vkCreatePipelineLayout(d->device, &li, NULL, &p->layout);
    if (vr != VK_SUCCESS) {
        lnv_vk_pipeline_free_(d, p);
        return lnv_vk_fail_(d, vr, "vkCreatePipelineLayout");
    }
    LNV_VK_ZERO(ci);
    ci.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
    ci.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    ci.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    ci.stage.module = cs->module;
    ci.stage.pName = cs->entry;
    ci.layout = p->layout;
    vr = d->dt.vkCreateComputePipelines(d->device, d->made, 1, &ci, NULL, &p->pipeline);
    if (vr != VK_SUCCESS) {
        lnv_vk_pipeline_free_(d, p);
        return lnv_vk_fail_(d, vr, "vkCreateComputePipelines");
    }
    *out = LNV_VK_NATIVE(p);
    return LNV_OK;
}

static void lnv_vk_compute_pipeline_destroy(void *self, LnvGpuNative n)
{
    lnv_vk_pipeline_free_(lnv_vk_(self), LNV_VK_PTR(LnvVkPipeline_, n));
}

static void lnv_vk_set_name_(const LnvVk_ *d, VkObjectType type, uint64_t handle, const char *name)
{
    VkDebugUtilsObjectNameInfoEXT ni;
    if (!d->debug_names || handle == 0 || name == NULL || name[0] == '\0') return;
    LNV_VK_ZERO(ni);
    ni.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_OBJECT_NAME_INFO_EXT;
    ni.objectType = type;
    ni.objectHandle = handle;
    ni.pObjectName = name;
    (void)d->it.vkSetDebugUtilsObjectNameEXT(d->device, &ni);
}

static void lnv_vk_set_debug_name(void *self, LnvGpuObjectType type, LnvGpuNative n, const char *name)
{
    LnvVk_ *d = lnv_vk_(self);
    switch (type) {
    case LNV_GPU_OBJECT_BUFFER: lnv_vk_set_name_(d, VK_OBJECT_TYPE_BUFFER, LNV_VK_U64(LNV_VK_PTR(LnvVkBuffer_, n)->buffer), name); break;
    case LNV_GPU_OBJECT_TEXTURE: {
        const LnvVkTexture_ *t = LNV_VK_PTR(const LnvVkTexture_, n);
        if (t->kind != LNV_VK_TEX_IMPORTED) lnv_vk_set_name_(d, VK_OBJECT_TYPE_IMAGE, LNV_VK_U64(t->image), name);
        if (t->view != VK_NULL_HANDLE) lnv_vk_set_name_(d, VK_OBJECT_TYPE_IMAGE_VIEW, LNV_VK_U64(t->view), name);
        if (t->rt_view != VK_NULL_HANDLE) lnv_vk_set_name_(d, VK_OBJECT_TYPE_IMAGE_VIEW, LNV_VK_U64(t->rt_view), name);
        break;
    }
    case LNV_GPU_OBJECT_SAMPLER: lnv_vk_set_name_(d, VK_OBJECT_TYPE_SAMPLER, (uint64_t)n, name); break;
    case LNV_GPU_OBJECT_SHADER:
        lnv_vk_set_name_(d, VK_OBJECT_TYPE_SHADER_MODULE, LNV_VK_U64(LNV_VK_PTR(LnvVkShader_, n)->module), name);
        break;
    case LNV_GPU_OBJECT_PIPELINE:
    case LNV_GPU_OBJECT_COMPUTE_PIPELINE:
        lnv_vk_set_name_(d, VK_OBJECT_TYPE_PIPELINE, LNV_VK_U64(LNV_VK_PTR(LnvVkPipeline_, n)->pipeline), name);
        break;
    case LNV_GPU_OBJECT_SWAPCHAIN: {
        const LnvVkSwapchain_ *s = LNV_VK_PTR(const LnvVkSwapchain_, n);
        lnv_vk_set_name_(d, VK_OBJECT_TYPE_SWAPCHAIN_KHR, LNV_VK_U64(s->swapchain), name);
        break;
    }
    default: break;
    }
}

/* ==== Execution ================================================================================================ */

/* Record pending initial-data uploads into d->cb without consuming d->inits yet, so an
 * aborted standalone execute preserves them for the next successful submit (KI-155). */
static void lnv_vk_emit_inits_(LnvVk_ *d)
{
    uint32_t i;
    if (d->init_count == 0) return;
    lnv_vk_want_(d, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT);
    for (i = 0; i < d->init_count; ++i) {
        if (d->inits[i].texture) {
            LnvVkTexture_ *t = (LnvVkTexture_ *)d->inits[i].object;
#if LNV_VK_HAS_ANDROID_AHB
            if (t->picture != NULL) {
                lnv_vk_transition_(d, t->picture, 0, 1u, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, false);
                lnv_vk_transition_(d, t, 0, 1u, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, true);
                continue;
            }
#endif
            lnv_vk_transition_(d, t, 0, t->mips, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, true);
        }
    }
    lnv_vk_flush_barriers_(d);
    for (i = 0; i < d->init_count; ++i) {
        if (d->inits[i].texture) {
            LnvVkTexture_ *t = (LnvVkTexture_ *)d->inits[i].object;
            VkBufferImageCopy c;
#if LNV_VK_HAS_ANDROID_AHB
            if (t->picture != NULL) {
                lnv_vk_draw_plane_(d, t);
                continue;
            }
#endif
            LNV_VK_ZERO(c);
            c.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
            c.imageSubresource.baseArrayLayer = 0;
            c.imageSubresource.layerCount = t->layers;
            c.imageExtent.width = t->width;
            c.imageExtent.height = t->height;
            c.imageExtent.depth = 1;
            d->dt.vkCmdCopyBufferToImage(d->cb, t->init.buffer, t->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &c);
        } else {
            LnvVkBuffer_ *b = (LnvVkBuffer_ *)d->inits[i].object;
            VkBufferCopy c;
            c.srcOffset = 0;
            c.dstOffset = 0;
            c.size = b->size;
            d->dt.vkCmdCopyBuffer(d->cb, b->init.buffer, b->buffer, 1, &c);
        }
    }
}

static void lnv_vk_commit_inits_(LnvVk_ *d, uint64_t frame)
{
    uint32_t i;
    for (i = 0; i < d->init_count; ++i) {
        if (d->inits[i].texture) {
            LnvVkTexture_ *t = (LnvVkTexture_ *)d->inits[i].object;
            t->init_pending = false;
            t->busy_frame = frame;
#if LNV_VK_HAS_ANDROID_AHB
            if (t->picture != NULL) {
                t->picture->busy_frame = frame;
                lnv_vk_picture_done_(d, t->picture);
                t->picture = NULL;
                continue;
            }
#endif
            lnv_vk_defer_(d, frame, LNV_VK_DEFER_STAGING, NULL, &t->init);
            LNV_VK_ZERO(t->init);
        } else {
            LnvVkBuffer_ *b = (LnvVkBuffer_ *)d->inits[i].object;
            b->init_pending = false;
            b->busy_frame = frame;
            lnv_vk_defer_(d, frame, LNV_VK_DEFER_STAGING, NULL, &b->init);
            LNV_VK_ZERO(b->init);
        }
    }
    d->init_count = 0;
}

static void lnv_vk_rollback_inits_(LnvVk_ *d)
{
    uint32_t i, m;
    for (i = 0; i < d->init_count; ++i) {
        if (d->inits[i].texture) {
            LnvVkTexture_ *t = (LnvVkTexture_ *)d->inits[i].object;
            for (m = 0; m < t->mips; ++m) t->layout[m] = VK_IMAGE_LAYOUT_UNDEFINED;
#if LNV_VK_HAS_ANDROID_AHB
            if (t->picture != NULL) {
                t->picture->layout[0] = VK_IMAGE_LAYOUT_UNDEFINED;
                t->picture->needs_foreign_acquire = true;
            }
#endif
        }
    }
}

static bool lnv_vk_is_copy_(LnvGpuCmdType t)
{
    return t == LNV_GPU_CMD_COPY_BUFFER || t == LNV_GPU_CMD_COPY_BUFFER_TO_TEXTURE ||
           t == LNV_GPU_CMD_COPY_TEXTURE_TO_BUFFER || t == LNV_GPU_CMD_COPY_TEXTURE;
}

static void lnv_vk_record_copy_(LnvVk_ *d, const LnvGpuCmd *c)
{
    if (c->type == LNV_GPU_CMD_COPY_BUFFER) {
        VkBufferCopy bc;
        bc.srcOffset = c->u.copy_buffer.src_offset;
        bc.dstOffset = c->u.copy_buffer.dst_offset;
        bc.size = c->u.copy_buffer.size;
        d->dt.vkCmdCopyBuffer(d->cb, LNV_VK_PTR(LnvVkBuffer_, c->u.copy_buffer.src)->buffer,
                              LNV_VK_PTR(LnvVkBuffer_, c->u.copy_buffer.dst)->buffer, 1, &bc);
    } else if (c->type == LNV_GPU_CMD_COPY_TEXTURE) {
        const LnvGpuCopyTexture *ct = c->u.copy_tex_to_tex;
        LnvVkTexture_ *src = LNV_VK_PTR(LnvVkTexture_, ct->src);
        LnvVkTexture_ *dst = LNV_VK_PTR(LnvVkTexture_, ct->dst);
        bool same_mip = (src == dst && ct->src_region.mip == ct->dst_region.mip);
        VkImageLayout sl = same_mip ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        VkImageLayout dl = same_mip ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        VkImageCopy ic;
        LNV_VK_ZERO(ic);
        ic.srcSubresource.aspectMask = lnv_vk_aspect_(src->format);
        ic.srcSubresource.mipLevel = ct->src_region.mip;
        ic.srcSubresource.baseArrayLayer = ct->src_region.layer;
        ic.srcSubresource.layerCount = 1u;
        ic.srcOffset.x = (int32_t)ct->src_region.x;
        ic.srcOffset.y = (int32_t)ct->src_region.y;
        ic.dstSubresource.aspectMask = lnv_vk_aspect_(dst->format);
        ic.dstSubresource.mipLevel = ct->dst_region.mip;
        ic.dstSubresource.baseArrayLayer = ct->dst_region.layer;
        ic.dstSubresource.layerCount = 1u;
        ic.dstOffset.x = (int32_t)ct->dst_region.x;
        ic.dstOffset.y = (int32_t)ct->dst_region.y;
        ic.extent.width = ct->src_region.width;
        ic.extent.height = ct->src_region.height;
        ic.extent.depth = 1u;
        d->dt.vkCmdCopyImage(d->cb, src->image, sl, dst->image, dl, 1u, &ic);
    } else {
        LnvVkTexture_ *t = LNV_VK_PTR(LnvVkTexture_, c->u.copy_texture.texture);
        VkBufferImageCopy ic;
        LNV_VK_ZERO(ic);
        ic.bufferOffset = c->u.copy_texture.buffer_offset;
        ic.bufferRowLength = c->u.copy_texture.row_pitch / lnv_vk_bytes_per_pixel_(c->u.copy_texture.format);
        ic.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        ic.imageSubresource.mipLevel = c->u.copy_texture.region.mip;
        ic.imageSubresource.baseArrayLayer = c->u.copy_texture.region.layer;
        ic.imageSubresource.layerCount = 1;
        ic.imageOffset.x = (int32_t)c->u.copy_texture.region.x;
        ic.imageOffset.y = (int32_t)c->u.copy_texture.region.y;
        ic.imageExtent.width = c->u.copy_texture.region.width;
        ic.imageExtent.height = c->u.copy_texture.region.height;
        ic.imageExtent.depth = 1;
        if (c->type == LNV_GPU_CMD_COPY_BUFFER_TO_TEXTURE) {
            d->dt.vkCmdCopyBufferToImage(d->cb, LNV_VK_PTR(LnvVkBuffer_, c->u.copy_texture.buffer)->buffer, t->image,
                                         VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &ic);
        } else {
            d->dt.vkCmdCopyImageToBuffer(d->cb, t->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                                         LNV_VK_PTR(LnvVkBuffer_, c->u.copy_texture.buffer)->buffer, 1, &ic);
        }
    }
}

/* What one copy batch touches, to find the copy that must wait behind a barrier. */
typedef struct LnvVkCopyBatch_ {
    const void *object[LNV_VK_MAX_BARRIERS];   /* LnvVkBuffer_ or LnvVkTexture_ */
    uint32_t mip[LNV_VK_MAX_BARRIERS];         /* textures */
    bool wrote[LNV_VK_MAX_BARRIERS];
    uint32_t count;
} LnvVkCopyBatch_;

/* Would accessing `object` (mip `mip`) this way race with an access already in the batch? Copies in
 * one batch run without barriers between them: a read after a write, or a write after anything,
 * of the same buffer or texture mip needs a new batch. */
static bool lnv_vk_batch_conflict_(const LnvVkCopyBatch_ *b, const void *object, uint32_t mip, bool write)
{
    uint32_t k;
    for (k = 0; k < b->count; ++k) {
        if (b->object[k] == object && b->mip[k] == mip && (write || b->wrote[k])) return true;
    }
    return false;
}

static void lnv_vk_batch_add_(LnvVkCopyBatch_ *b, const void *object, uint32_t mip, bool write)
{
    b->object[b->count] = object;
    b->mip[b->count] = mip;
    b->wrote[b->count] = write;
    b->count++;
}

/* A run of copy commands, batched into as few barriers as the dependencies between them allow. */
static void lnv_vk_copies_(LnvVk_ *d, const LnvGpuCmd *cmds, size_t count)
{
    size_t start = 0, i;
    LnvVkCopyBatch_ batch;
    batch.count = 0;
    lnv_vk_want_(d, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT);
    for (i = 0; i < count; ++i) {
        const LnvGpuCmd *c = &cmds[i];
        const void *src, *dst;
        uint32_t src_mip = 0, dst_mip = 0;
        if (c->type == LNV_GPU_CMD_COPY_BUFFER) {
            src = LNV_VK_PTR(const LnvVkBuffer_, c->u.copy_buffer.src);
            dst = LNV_VK_PTR(const LnvVkBuffer_, c->u.copy_buffer.dst);
        } else if (c->type == LNV_GPU_CMD_COPY_BUFFER_TO_TEXTURE) {
            src = LNV_VK_PTR(const LnvVkBuffer_, c->u.copy_texture.buffer);
            dst = LNV_VK_PTR(const LnvVkTexture_, c->u.copy_texture.texture);
            dst_mip = c->u.copy_texture.region.mip;
        } else if (c->type == LNV_GPU_CMD_COPY_TEXTURE) {
            const LnvGpuCopyTexture *ct = c->u.copy_tex_to_tex;
            src = LNV_VK_PTR(const LnvVkTexture_, ct->src);
            src_mip = ct->src_region.mip;
            dst = LNV_VK_PTR(const LnvVkTexture_, ct->dst);
            dst_mip = ct->dst_region.mip;
        } else {
            src = LNV_VK_PTR(const LnvVkTexture_, c->u.copy_texture.texture);
            src_mip = c->u.copy_texture.region.mip;
            dst = LNV_VK_PTR(const LnvVkBuffer_, c->u.copy_texture.buffer);
        }
        if (batch.count + 2u > LNV_VK_MAX_BARRIERS || lnv_vk_batch_conflict_(&batch, src, src_mip, false) ||
            lnv_vk_batch_conflict_(&batch, dst, dst_mip, true)) {
            size_t j;
            lnv_vk_flush_barriers_(d);
            for (j = start; j < i; ++j) lnv_vk_record_copy_(d, &cmds[j]);
            start = i;
            batch.count = 0;
            lnv_vk_want_(d, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT);
        }
        lnv_vk_batch_add_(&batch, src, src_mip, false);
        lnv_vk_batch_add_(&batch, dst, dst_mip, true);
        if (c->type == LNV_GPU_CMD_COPY_BUFFER_TO_TEXTURE) {
            lnv_vk_transition_(d, LNV_VK_PTR(LnvVkTexture_, c->u.copy_texture.texture), dst_mip, 1,
                               VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, false);
        } else if (c->type == LNV_GPU_CMD_COPY_TEXTURE_TO_BUFFER) {
            lnv_vk_transition_(d, LNV_VK_PTR(LnvVkTexture_, c->u.copy_texture.texture), src_mip, 1,
                               VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, false);
        } else if (c->type == LNV_GPU_CMD_COPY_TEXTURE) {
            LnvVkTexture_ *st = LNV_VK_PTR(LnvVkTexture_, c->u.copy_tex_to_tex->src);
            LnvVkTexture_ *dt = LNV_VK_PTR(LnvVkTexture_, c->u.copy_tex_to_tex->dst);
            if (st == dt && src_mip == dst_mip) {
                lnv_vk_transition_(d, st, src_mip, 1, VK_IMAGE_LAYOUT_GENERAL, false);
            } else {
                lnv_vk_transition_(d, st, src_mip, 1, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, false);
                lnv_vk_transition_(d, dt, dst_mip, 1, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, false);
            }
        }
        if (c->type == LNV_GPU_CMD_COPY_TEXTURE_TO_BUFFER ||
            (c->type == LNV_GPU_CMD_COPY_BUFFER && LNV_VK_PTR(LnvVkBuffer_, c->u.copy_buffer.dst)->memory == LNV_GPU_MEMORY_READBACK)) {
            d->readback_written = true;
        }
    }
    lnv_vk_flush_barriers_(d);
    for (i = start; i < count; ++i) lnv_vk_record_copy_(d, &cmds[i]);
}

static void lnv_vk_add_wait_(LnvVk_ *d, LnvVkTexture_ *t)
{
    LnvVkSwapchain_ *s = t->swapchain;
    if (t->kind != LNV_VK_TEX_SWAPCHAIN || s == NULL || s->current_wait == VK_NULL_HANDLE) return;
    if (!lnv_vk_grow_(d, (void **)&d->waits, &d->wait_cap, d->wait_count + 1u, sizeof(VkSemaphore)) ||
        !lnv_vk_grow_(d, (void **)&d->wait_stages, &d->wait_stage_cap, d->wait_count + 1u, sizeof(VkPipelineStageFlags)) ||
        !lnv_vk_grow_(d, (void **)&d->wait_scs, &d->wait_sc_cap, d->wait_count + 1u, sizeof(LnvVkSwapchain_ *))) {
        if (d->exec_error == LNV_OK) {
            d->exec_error = lnv_context_fail(d->ctx, LNV_ERR_OUT_OF_MEMORY, "Vulkan: out of memory growing wait semaphore list");
        }
        return;
    }
    d->waits[d->wait_count] = s->current_wait;
    d->wait_scs[d->wait_count] = s;
    d->wait_count++;
    s->current_wait = VK_NULL_HANDLE;
}

/* Barrier before a render pass: attachments, every texture the pass samples, and earlier writes
 * to buffers it reads. Returns the index of the END_PASS. */
static size_t lnv_vk_prepare_pass_(LnvVk_ *d, const LnvGpuCmd *cmds, size_t begin, size_t count)
{
    const LnvGpuCmd *bp = &cmds[begin];
    const LnvVkTexture_ *ro_depth = (bp->u.begin_pass.depth != NULL && bp->u.begin_pass.depth->depth_read_only)
                                        ? LNV_VK_PTR(const LnvVkTexture_, bp->u.begin_pass.depth->texture)
                                        : NULL;
    size_t i;
    uint32_t a;
    lnv_vk_want_(d, VK_PIPELINE_STAGE_VERTEX_INPUT_BIT | VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                 VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT | VK_ACCESS_INDEX_READ_BIT | VK_ACCESS_UNIFORM_READ_BIT |
                     VK_ACCESS_SHADER_READ_BIT);
    for (i = begin + 1; i < count && cmds[i].type != LNV_GPU_CMD_END_PASS; ++i) {
        const LnvGpuCmd *c = &cmds[i];
        uint32_t k;
        if (c->type == LNV_GPU_CMD_DRAW_INDIRECT || c->type == LNV_GPU_CMD_DRAW_INDEXED_INDIRECT) {
            lnv_vk_want_(d, VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT, VK_ACCESS_INDIRECT_COMMAND_READ_BIT);
            continue;
        }
        if (c->type != LNV_GPU_CMD_SET_BIND_GROUP) continue;
        for (k = 0; k < c->u.bind_group.count; ++k) {
            LnvGpuBindingKind bk = c->u.bind_group.bindings[k].kind;
            if (bk == LNV_GPU_BINDING_TEXTURE || bk == LNV_GPU_BINDING_TEXTURE_ARRAY ||
                bk == LNV_GPU_BINDING_TEXTURE_CUBE || bk == LNV_GPU_BINDING_TEXTURE_CUBE_ARRAY) {
                LnvVkTexture_ *t = LNV_VK_PTR(LnvVkTexture_, c->u.bind_group.bindings[k].object);
                VkImageLayout to = (t == ro_depth) ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL
                                                   : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
                lnv_vk_transition_(d, t, 0, t->mips, to, false);
            }
        }
    }
    for (a = 0; a < bp->u.begin_pass.count; ++a) {
        const LnvGpuPassAttachment *att = &bp->u.begin_pass.attachments[a];
        LnvVkTexture_ *t = LNV_VK_PTR(LnvVkTexture_, att->texture);
        lnv_vk_add_wait_(d, t);
        lnv_vk_transition_(d, t, att->mip_level, 1, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                           att->load != LNV_GPU_LOAD_LOAD && t->layers <= 1u);
        if (att->resolve_texture != 0) {
            LnvVkTexture_ *rt = LNV_VK_PTR(LnvVkTexture_, att->resolve_texture);
            lnv_vk_add_wait_(d, rt);
            lnv_vk_transition_(d, rt, att->resolve_mip, 1, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, rt->layers <= 1u);
        }
    }
    if (bp->u.begin_pass.depth != NULL) {
        const LnvGpuPassDepthAttachment *dp = bp->u.begin_pass.depth;
        LnvVkTexture_ *dt = LNV_VK_PTR(LnvVkTexture_, dp->texture);
        VkImageLayout dlayout = dp->depth_read_only ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL
                                                    : VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
        bool ddiscard = !dp->depth_read_only && dp->depth_load != LNV_GPU_LOAD_LOAD &&
                        (!lnv_gpu_format_has_stencil_(dt->format) || dp->stencil_load != LNV_GPU_LOAD_LOAD) &&
                        dt->layers <= 1u;
        lnv_vk_transition_(d, dt, dp->mip_level, 1, dlayout, ddiscard);
    }
    lnv_vk_flush_barriers_(d);
    return i;
}

static void lnv_vk_viewport_(LnvVk_ *d, float x, float y, float w, float h, float min_depth, float max_depth)
{
    VkViewport v;
    v.x = x;
    v.y = y + h;       /* negative height: NDC y up, as on D3D */
    v.width = w;
    v.height = -h;
    v.minDepth = min_depth;
    v.maxDepth = max_depth;
    d->dt.vkCmdSetViewport(d->cb, 0, 1, &v);
}

static void lnv_vk_begin_pass_(LnvVk_ *d, const LnvGpuCmd *c)
{
    VkRenderingAttachmentInfo att[LNV_GPU_MAX_COLOR_TARGETS];
    VkRenderingAttachmentInfo depth_att;
    VkRenderingAttachmentInfo stencil_att;
    VkRenderingInfo ri;
    VkRect2D sc;
    uint32_t a;
    d->pass_ro_depth = NULL;
    for (a = 0; a < c->u.begin_pass.count; ++a) {
        const LnvGpuPassAttachment *p = &c->u.begin_pass.attachments[a];
        LnvVkTexture_ *t = LNV_VK_PTR(LnvVkTexture_, p->texture);
        LNV_VK_ZERO(att[a]);
        att[a].sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
        att[a].imageView = lnv_vk_slice_view_(d, t, p->mip_level, p->array_layer);
        att[a].imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        att[a].resolveMode = VK_RESOLVE_MODE_NONE;
        if (p->resolve_texture != 0) {
            LnvVkTexture_ *rt = LNV_VK_PTR(LnvVkTexture_, p->resolve_texture);
            att[a].resolveMode = VK_RESOLVE_MODE_AVERAGE_BIT;
            att[a].resolveImageView = lnv_vk_slice_view_(d, rt, p->resolve_mip, p->resolve_layer);
            att[a].resolveImageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        }
        att[a].loadOp = p->load == LNV_GPU_LOAD_LOAD    ? VK_ATTACHMENT_LOAD_OP_LOAD
                      : p->load == LNV_GPU_LOAD_CLEAR ? VK_ATTACHMENT_LOAD_OP_CLEAR
                                                      : VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        att[a].storeOp = p->store == LNV_GPU_STORE_STORE ? VK_ATTACHMENT_STORE_OP_STORE : VK_ATTACHMENT_STORE_OP_DONT_CARE;
        if (p->format == LNV_GPU_FORMAT_R32_UINT) {
            att[a].clearValue.color.uint32[0] = (uint32_t)p->clear[0];
            att[a].clearValue.color.uint32[1] = (uint32_t)p->clear[1];
            att[a].clearValue.color.uint32[2] = (uint32_t)p->clear[2];
            att[a].clearValue.color.uint32[3] = (uint32_t)p->clear[3];
        } else {
            memcpy(att[a].clearValue.color.float32, p->clear, sizeof(p->clear));
        }
    }
    LNV_VK_ZERO(ri);
    ri.sType = VK_STRUCTURE_TYPE_RENDERING_INFO;
    ri.renderArea.extent.width = c->u.begin_pass.width;
    ri.renderArea.extent.height = c->u.begin_pass.height;
    ri.layerCount = 1;
    ri.colorAttachmentCount = c->u.begin_pass.count;
    ri.pColorAttachments = c->u.begin_pass.count != 0u ? att : NULL;
    if (c->u.begin_pass.depth != NULL) {
        const LnvGpuPassDepthAttachment *dp = c->u.begin_pass.depth;
        LnvVkTexture_ *dt = LNV_VK_PTR(LnvVkTexture_, dp->texture);
        VkImageView dview = lnv_vk_slice_view_(d, dt, dp->mip_level, dp->array_layer);
        VkImageLayout dlayout = dp->depth_read_only ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL
                                                    : VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
        if (dp->depth_read_only) d->pass_ro_depth = dt;
        LNV_VK_ZERO(depth_att);
        depth_att.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
        depth_att.imageView = dview;
        depth_att.imageLayout = dlayout;
        depth_att.resolveMode = VK_RESOLVE_MODE_NONE;
        depth_att.loadOp = dp->depth_load == LNV_GPU_LOAD_LOAD    ? VK_ATTACHMENT_LOAD_OP_LOAD
                         : dp->depth_load == LNV_GPU_LOAD_CLEAR   ? VK_ATTACHMENT_LOAD_OP_CLEAR
                                                                  : VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        depth_att.storeOp = dp->depth_store == LNV_GPU_STORE_STORE ? VK_ATTACHMENT_STORE_OP_STORE
                                                                   : VK_ATTACHMENT_STORE_OP_DONT_CARE;
        depth_att.clearValue.depthStencil.depth = dp->clear_depth;
        depth_att.clearValue.depthStencil.stencil = dp->clear_stencil;
        ri.pDepthAttachment = &depth_att;
        if (lnv_gpu_format_has_stencil_(dt->format)) {
            LNV_VK_ZERO(stencil_att);
            stencil_att.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
            stencil_att.imageView = dview;
            stencil_att.imageLayout = dlayout;
            stencil_att.resolveMode = VK_RESOLVE_MODE_NONE;
            stencil_att.loadOp = dp->stencil_load == LNV_GPU_LOAD_LOAD    ? VK_ATTACHMENT_LOAD_OP_LOAD
                               : dp->stencil_load == LNV_GPU_LOAD_CLEAR   ? VK_ATTACHMENT_LOAD_OP_CLEAR
                                                                          : VK_ATTACHMENT_LOAD_OP_DONT_CARE;
            stencil_att.storeOp = dp->stencil_store == LNV_GPU_STORE_STORE ? VK_ATTACHMENT_STORE_OP_STORE
                                                                           : VK_ATTACHMENT_STORE_OP_DONT_CARE;
            stencil_att.clearValue.depthStencil.depth = dp->clear_depth;
            stencil_att.clearValue.depthStencil.stencil = dp->clear_stencil;
            ri.pStencilAttachment = &stencil_att;
        }
    }
    if (d->exec_error != LNV_OK) return;
    d->begin_rendering(d->cb, &ri);
    d->pass_w = c->u.begin_pass.width;
    d->pass_h = c->u.begin_pass.height;
    /* BEGIN_PASS resets viewport, scissor, stencil reference, pipeline and bindings (SPI contract) */
    lnv_vk_viewport_(d, 0.0f, 0.0f, (float)d->pass_w, (float)d->pass_h, 0.0f, 1.0f);
    sc.offset.x = 0;
    sc.offset.y = 0;
    sc.extent.width = d->pass_w;
    sc.extent.height = d->pass_h;
    d->dt.vkCmdSetScissor(d->cb, 0, 1, &sc);
    d->dt.vkCmdSetStencilReference(d->cb, VK_STENCIL_FACE_FRONT_AND_BACK, 0u);
    d->pipeline = NULL;
    memset(d->group_dirty, 0, sizeof(d->group_dirty));
}

/* Barrier before a compute dispatch: transitions sampled textures to SHADER_READ_ONLY_OPTIMAL,
 * storage textures to GENERAL, and ensures earlier writes are visible to compute (and indirect). */
static void lnv_vk_prepare_dispatch_(LnvVk_ *d, bool is_indirect)
{
    const LnvVkPipeline_ *p = d->compute_pipeline;
    uint32_t g, b;
    VkPipelineStageFlags stages = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
    VkAccessFlags access = VK_ACCESS_UNIFORM_READ_BIT | VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
    if (is_indirect) {
        stages |= VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT;
        access |= VK_ACCESS_INDIRECT_COMMAND_READ_BIT;
    }
    lnv_vk_want_(d, stages, access);
    for (g = 0; g < p->set_count; ++g) {
        if (p->binding_mask[g] == 0u) continue;
        for (b = 0; b < LNV_GPU_MAX_BINDINGS_PER_GROUP; ++b) {
            const LnvGpuResolvedBinding *rb;
            LnvGpuBindingKind bk;
            if (!(p->binding_mask[g] & (1u << b))) continue;
            bk = p->kind[g][b];
            rb = &d->bound[g][b];
            if (bk == LNV_GPU_BINDING_TEXTURE || bk == LNV_GPU_BINDING_TEXTURE_ARRAY ||
                bk == LNV_GPU_BINDING_TEXTURE_CUBE || bk == LNV_GPU_BINDING_TEXTURE_CUBE_ARRAY) {
                LnvVkTexture_ *t = LNV_VK_PTR(LnvVkTexture_, rb->object);
                lnv_vk_transition_(d, t, 0u, t->mips, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, false);
            } else if (bk == LNV_GPU_BINDING_STORAGE_TEXTURE || bk == LNV_GPU_BINDING_STORAGE_TEXTURE_ARRAY) {
                LnvVkTexture_ *t = LNV_VK_PTR(LnvVkTexture_, rb->object);
                lnv_vk_transition_(d, t, rb->mip_level, 1u, VK_IMAGE_LAYOUT_GENERAL, false);
            }
        }
    }
    lnv_vk_flush_barriers_(d);
}

/* Allocate, write and bind the descriptor sets of `p` whose groups changed. */
static LnvResult lnv_vk_bind_sets_(LnvVk_ *d, const LnvVkPipeline_ *p, VkPipelineBindPoint bp)
{
    uint32_t g;
    for (g = 0; g < p->set_count; ++g) {
        VkWriteDescriptorSet w[LNV_GPU_MAX_BINDINGS_PER_GROUP];
        VkDescriptorBufferInfo bi[LNV_GPU_MAX_BINDINGS_PER_GROUP];
        VkDescriptorImageInfo ii[LNV_GPU_MAX_BINDINGS_PER_GROUP];
        VkDescriptorSet set = VK_NULL_HANDLE;
        uint32_t n = 0, b;
        LnvResult r;
        if (p->binding_mask[g] == 0 || !d->group_dirty[g]) continue;
        r = lnv_vk_alloc_set_(d, p->set_layouts[g], &set);
        if (r != LNV_OK) return r;
        for (b = 0; b < LNV_GPU_MAX_BINDINGS_PER_GROUP; ++b) {
            const LnvGpuResolvedBinding *rb = &d->bound[g][b];
            LnvGpuBindingKind bk;
            if (!(p->binding_mask[g] & (1u << b))) continue;
            bk = p->kind[g][b];
            LNV_VK_ZERO(w[n]);
            w[n].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            w[n].dstSet = set;
            w[n].dstBinding = b;
            w[n].descriptorCount = 1;
            w[n].descriptorType = lnv_vk_descriptor_type_(bk);
            if (bk == LNV_GPU_BINDING_UNIFORM_BUFFER || bk == LNV_GPU_BINDING_STORAGE_BUFFER_RO ||
                bk == LNV_GPU_BINDING_STORAGE_BUFFER_RW) {
                bi[n].buffer = LNV_VK_PTR(LnvVkBuffer_, rb->object)->buffer;
                bi[n].offset = rb->offset;
                bi[n].range = rb->range;
                w[n].pBufferInfo = &bi[n];
            } else if (bk == LNV_GPU_BINDING_TEXTURE || bk == LNV_GPU_BINDING_TEXTURE_ARRAY ||
                       bk == LNV_GPU_BINDING_TEXTURE_CUBE || bk == LNV_GPU_BINDING_TEXTURE_CUBE_ARRAY) {
                const LnvVkTexture_ *tex = LNV_VK_PTR(const LnvVkTexture_, rb->object);
                ii[n].sampler = VK_NULL_HANDLE;
                ii[n].imageView = tex->view;
                ii[n].imageLayout = (bp == VK_PIPELINE_BIND_POINT_GRAPHICS && tex == d->pass_ro_depth)
                                        ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL
                                        : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
                w[n].pImageInfo = &ii[n];
            } else if (bk == LNV_GPU_BINDING_STORAGE_TEXTURE) {
                LnvVkTexture_ *tex = LNV_VK_PTR(LnvVkTexture_, rb->object);
                VkImageView v = lnv_vk_slice_view_(d, tex, rb->mip_level, rb->array_layer);
                if (v == VK_NULL_HANDLE) return d->exec_error != LNV_OK ? d->exec_error : LNV_ERR_OUT_OF_MEMORY;
                ii[n].sampler = VK_NULL_HANDLE;
                ii[n].imageView = v;
                ii[n].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
                w[n].pImageInfo = &ii[n];
            } else if (bk == LNV_GPU_BINDING_STORAGE_TEXTURE_ARRAY) {
                LnvVkTexture_ *tex = LNV_VK_PTR(LnvVkTexture_, rb->object);
                VkImageView v = lnv_vk_mip_array_view_(d, tex, rb->mip_level);
                if (v == VK_NULL_HANDLE) return d->exec_error != LNV_OK ? d->exec_error : LNV_ERR_OUT_OF_MEMORY;
                ii[n].sampler = VK_NULL_HANDLE;
                ii[n].imageView = v;
                ii[n].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
                w[n].pImageInfo = &ii[n];
            } else {
                ii[n].sampler = LNV_VK_SAMPLER(rb->object);
                ii[n].imageView = VK_NULL_HANDLE;
                ii[n].imageLayout = VK_IMAGE_LAYOUT_UNDEFINED;
                w[n].pImageInfo = &ii[n];
            }
            n++;
        }
        d->dt.vkUpdateDescriptorSets(d->device, n, w, 0, NULL);
        d->dt.vkCmdBindDescriptorSets(d->cb, bp, p->layout, g, 1, &set, 0, NULL);
        d->group_dirty[g] = false;
    }
    return LNV_OK;
}

static void lnv_vk_finish_imported_(LnvVk_ *d)
{
    uint32_t i;
    for (i = 0; i < d->imported_count; ++i) {
        LnvVkTexture_ *t = d->imported_used[i];
        lnv_vk_transition_(d, t, 0, t->mips, t->import_final, false);
    }
    d->imported_count = 0;
    lnv_vk_flush_barriers_(d);
}

static LnvResult lnv_vk_execute(void *self, uint64_t frame, const LnvGpuCmd *cmds, size_t count)
{
    LnvVk_ *d = lnv_vk_(self);
    LnvVkFrame_ *f;
    LnvResult r;
    size_t i = 0;
    r = lnv_vk_frame_enter_(d, frame);
    if (r != LNV_OK) return r;
    f = &d->frames[frame % d->fif];
    if (count == 0 && d->init_count == 0 && !f->timing_need_begin) return LNV_OK;
    if (d->imported) {
        if (d->external_cb == VK_NULL_HANDLE || d->external_frame != frame) {
            return lnv_context_fail(d->ctx, LNV_ERR_PRECONDITION,
                                    "Vulkan (imported device): call lnv_gpu_vulkan_set_command_buffer after lnv_gpu_begin_frame "
                                    "and before submitting");
        }
        d->cb = d->external_cb;
    } else {
        r = lnv_vk_alloc_cb_(d, &d->cb);
        if (r != LNV_OK) return r;
    }
    if (f->timing_need_begin && f->query_pool != VK_NULL_HANDLE) {
        d->dt.vkCmdResetQueryPool(d->cb, f->query_pool, 0, d->timing_count);
        d->dt.vkCmdWriteTimestamp(d->cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, f->query_pool, 0);
        f->timing_need_begin = false;
        f->timing_began = true;
    }
    d->exec_serial++;
    d->wait_count = 0;
    d->readback_written = false;
    d->imported_count = 0;
    d->exec_error = LNV_OK;
    d->pipeline = NULL;
    d->compute_pipeline = NULL;
    lnv_vk_emit_inits_(d);
    {
        bool in_pass = false;
        while (i < count && r == LNV_OK) {
            const LnvGpuCmd *c = &cmds[i];
            if (lnv_vk_is_copy_(c->type)) {
                size_t j = i;
                while (j < count && lnv_vk_is_copy_(cmds[j].type)) j++;
                lnv_vk_copies_(d, &cmds[i], j - i);
                if (d->exec_error != LNV_OK) r = d->exec_error;
                i = j;
                continue;
            }
            switch (c->type) {
            case LNV_GPU_CMD_BEGIN_PASS:
                (void)lnv_vk_prepare_pass_(d, cmds, i, count);
                if (d->exec_error != LNV_OK) {
                    r = d->exec_error;
                    break;
                }
                lnv_vk_begin_pass_(d, c);
                if (d->exec_error != LNV_OK) {
                    r = d->exec_error;
                    break;
                }
                in_pass = true;
                break;
            case LNV_GPU_CMD_END_PASS:
                d->end_rendering(d->cb);
                d->pass_ro_depth = NULL;
                in_pass = false;
                break;
            case LNV_GPU_CMD_SET_PIPELINE: {
                uint32_t g;
                d->pipeline = LNV_VK_PTR(const LnvVkPipeline_, c->u.set_pipeline.pipeline);
                d->dt.vkCmdBindPipeline(d->cb, VK_PIPELINE_BIND_POINT_GRAPHICS, d->pipeline->pipeline);
                for (g = 0; g < LNV_GPU_MAX_BIND_GROUPS; ++g) d->group_dirty[g] = true;   /* the layout may differ */
                break;
            }
            case LNV_GPU_CMD_SET_VIEWPORT:
                lnv_vk_viewport_(d, c->u.viewport.x, c->u.viewport.y, c->u.viewport.width, c->u.viewport.height,
                                 c->u.viewport.min_depth, c->u.viewport.max_depth);
                break;
            case LNV_GPU_CMD_SET_SCISSOR: {
                VkRect2D sc;
                sc.offset.x = (int32_t)c->u.scissor.x;
                sc.offset.y = (int32_t)c->u.scissor.y;
                sc.extent.width = c->u.scissor.width;
                sc.extent.height = c->u.scissor.height;
                d->dt.vkCmdSetScissor(d->cb, 0, 1, &sc);
                break;
            }
            case LNV_GPU_CMD_SET_STENCIL_REF:
                d->dt.vkCmdSetStencilReference(d->cb, VK_STENCIL_FACE_FRONT_AND_BACK, c->u.stencil_ref.reference);
                break;
            case LNV_GPU_CMD_SET_VERTEX_BUFFER: {
                VkBuffer b = LNV_VK_PTR(LnvVkBuffer_, c->u.vertex_buffer.buffer)->buffer;
                VkDeviceSize off = c->u.vertex_buffer.offset;
                d->dt.vkCmdBindVertexBuffers(d->cb, c->u.vertex_buffer.slot, 1, &b, &off);
                break;
            }
            case LNV_GPU_CMD_SET_INDEX_BUFFER:
                d->dt.vkCmdBindIndexBuffer(d->cb, LNV_VK_PTR(LnvVkBuffer_, c->u.index_buffer.buffer)->buffer, c->u.index_buffer.offset,
                                           c->u.index_buffer.format == LNV_GPU_INDEX_U16 ? VK_INDEX_TYPE_UINT16 : VK_INDEX_TYPE_UINT32);
                break;
            case LNV_GPU_CMD_SET_BIND_GROUP: {
                uint32_t g = c->u.bind_group.group, k;
                for (k = 0; k < c->u.bind_group.count; ++k) d->bound[g][c->u.bind_group.bindings[k].binding] = c->u.bind_group.bindings[k];
                d->group_dirty[g] = true;
                break;
            }
            case LNV_GPU_CMD_DRAW:
                r = lnv_vk_bind_sets_(d, d->pipeline, VK_PIPELINE_BIND_POINT_GRAPHICS);
                if (r == LNV_OK) {
                    d->dt.vkCmdDraw(d->cb, c->u.draw.vertex_count, c->u.draw.instance_count, c->u.draw.first_vertex,
                                    c->u.draw.first_instance);
                }
                break;
            case LNV_GPU_CMD_DRAW_INDEXED:
                r = lnv_vk_bind_sets_(d, d->pipeline, VK_PIPELINE_BIND_POINT_GRAPHICS);
                if (r == LNV_OK) {
                    d->dt.vkCmdDrawIndexed(d->cb, c->u.draw_indexed.index_count, c->u.draw_indexed.instance_count,
                                           c->u.draw_indexed.first_index, c->u.draw_indexed.base_vertex,
                                           c->u.draw_indexed.first_instance);
                }
                break;
            case LNV_GPU_CMD_DRAW_INDIRECT:
                r = lnv_vk_bind_sets_(d, d->pipeline, VK_PIPELINE_BIND_POINT_GRAPHICS);
                if (r == LNV_OK) {
                    d->dt.vkCmdDrawIndirect(d->cb, LNV_VK_PTR(LnvVkBuffer_, c->u.indirect.buffer)->buffer,
                                            c->u.indirect.offset, 1u, 0u);
                }
                break;
            case LNV_GPU_CMD_DRAW_INDEXED_INDIRECT:
                r = lnv_vk_bind_sets_(d, d->pipeline, VK_PIPELINE_BIND_POINT_GRAPHICS);
                if (r == LNV_OK) {
                    d->dt.vkCmdDrawIndexedIndirect(d->cb, LNV_VK_PTR(LnvVkBuffer_, c->u.indirect.buffer)->buffer,
                                                   c->u.indirect.offset, 1u, 0u);
                }
                break;
            case LNV_GPU_CMD_BEGIN_COMPUTE_PASS:
                d->compute_pipeline = NULL;
                memset(d->group_dirty, 0, sizeof(d->group_dirty));
                break;
            case LNV_GPU_CMD_END_COMPUTE_PASS:
                d->compute_pipeline = NULL;
                break;
            case LNV_GPU_CMD_SET_COMPUTE_PIPELINE: {
                uint32_t g;
                d->compute_pipeline = LNV_VK_PTR(const LnvVkPipeline_, c->u.set_pipeline.pipeline);
                d->dt.vkCmdBindPipeline(d->cb, VK_PIPELINE_BIND_POINT_COMPUTE, d->compute_pipeline->pipeline);
                for (g = 0; g < LNV_GPU_MAX_BIND_GROUPS; ++g) d->group_dirty[g] = true;
                break;
            }
            case LNV_GPU_CMD_DISPATCH:
                lnv_vk_prepare_dispatch_(d, false);
                if (d->exec_error != LNV_OK) {
                    r = d->exec_error;
                } else {
                    r = lnv_vk_bind_sets_(d, d->compute_pipeline, VK_PIPELINE_BIND_POINT_COMPUTE);
                    if (r == LNV_OK) {
                        d->dt.vkCmdDispatch(d->cb, c->u.dispatch.groups_x, c->u.dispatch.groups_y, c->u.dispatch.groups_z);
                    }
                }
                break;
            case LNV_GPU_CMD_DISPATCH_INDIRECT:
                lnv_vk_prepare_dispatch_(d, true);
                if (d->exec_error != LNV_OK) {
                    r = d->exec_error;
                } else {
                    r = lnv_vk_bind_sets_(d, d->compute_pipeline, VK_PIPELINE_BIND_POINT_COMPUTE);
                    if (r == LNV_OK) {
                        d->dt.vkCmdDispatchIndirect(d->cb, LNV_VK_PTR(LnvVkBuffer_, c->u.indirect.buffer)->buffer,
                                                    c->u.indirect.offset);
                    }
                }
                break;
            case LNV_GPU_CMD_TIMESTAMP:
                if (f->query_pool != VK_NULL_HANDLE && c->u.timestamp.index < d->timing_count) {
                    VkPipelineStageFlagBits stage = (c->u.timestamp.index & 1u)
                                                        ? VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT
                                                        : VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT;
                    d->dt.vkCmdWriteTimestamp(d->cb, stage, f->query_pool, c->u.timestamp.index);
                }
                break;
            default: break;
            }
            i++;
        }
        /* Always close an open dynamic render pass before barriers or vkEndCommandBuffer (KI-155). */
        if (in_pass) {
            d->end_rendering(d->cb);
            in_pass = false;
        }
    }
    lnv_vk_finish_imported_(d);
    if (r == LNV_OK && d->readback_written) {
        VkMemoryBarrier mb;
        LNV_VK_ZERO(mb);
        mb.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
        mb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        mb.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
        d->dt.vkCmdPipelineBarrier(d->cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb, 0, NULL, 0, NULL);
    }
    if (d->imported) {
        lnv_vk_commit_inits_(d, frame);
    } else if (r == LNV_OK) {
        LnvResult sr = lnv_vk_submit_cb_(d, d->cb, d->waits, d->wait_count, VK_NULL_HANDLE);
        if (sr == LNV_OK) {
            lnv_vk_commit_inits_(d, frame);
        } else {
            r = sr;
            lnv_vk_rollback_inits_(d);
        }
    } else {
        uint32_t wk;
        /* Do not submit a half-recorded command buffer; restore unwaited acquire semaphores & inits (KI-155). */
        (void)d->dt.vkEndCommandBuffer(d->cb);
        for (wk = 0; wk < d->wait_count; ++wk) {
            if (d->wait_scs[wk] != NULL) d->wait_scs[wk]->current_wait = d->waits[wk];
        }
        lnv_vk_rollback_inits_(d);
    }
    d->wait_count = 0;
    d->cb = VK_NULL_HANDLE;
    return r;
}

static LnvResult lnv_vk_end_frame(void *self, uint64_t frame)
{
    LnvVk_ *d = lnv_vk_(self);
    LnvResult r = lnv_vk_frame_enter_(d, frame);
    if (r != LNV_OK) return r;
    if (!d->imported) {
        LnvVkFrame_ *f = &d->frames[frame % d->fif];
        /* No batches, just the fence: it signals once everything submitted before has finished. */
        VkResult vr = d->dt.vkQueueSubmit(d->queue, 0, NULL, f->fence);
        if (vr != VK_SUCCESS) return lnv_vk_fail_(d, vr, "vkQueueSubmit (frame fence)");
        f->fence_submitted = true;
    } else {
        d->external_cb = VK_NULL_HANDLE;
    }
    d->recording_frame = frame + 1u;
    lnv_vk_collect_(d, false);
    return LNV_OK;
}

static uint64_t lnv_vk_completed_frame(void *self)
{
    LnvVk_ *d = lnv_vk_(self);
    lnv_vk_poll_(d);
    return d->completed;
}

static LnvResult lnv_vk_wait_frame(void *self, uint64_t frame)
{
    LnvVk_ *d = lnv_vk_(self);
    uint32_t i;
    lnv_vk_poll_(d);
    if (d->completed >= frame) return LNV_OK;
    for (i = 0; i < d->fif; ++i) {
        LnvVkFrame_ *f = &d->frames[i];
        if (f->fence_submitted && f->frame <= frame) {
            VkResult vr = d->dt.vkWaitForFences(d->device, 1, &f->fence, VK_TRUE, UINT64_MAX);
            if (vr != VK_SUCCESS) return lnv_vk_fail_(d, vr, "vkWaitForFences");
        }
    }
    lnv_vk_poll_(d);
    return LNV_OK;
}

/* ==== Swapchains =============================================================================================== */

static void lnv_vk_swapchain_release_images_(LnvVk_ *d, LnvVkSwapchain_ *s)
{
    uint32_t i;
    if (s->images != NULL) {
        for (i = 0; i < s->image_count; ++i) {
            if (s->images[i].rt_view != VK_NULL_HANDLE) d->dt.vkDestroyImageView(d->device, s->images[i].rt_view, NULL);
        }
        lnv_vk_free_(d, s->images, (size_t)s->image_cap * sizeof(LnvVkTexture_));
        s->images = NULL;
    }
    if (s->present_sem != NULL) {
        for (i = 0; i < s->image_cap; ++i) {
            if (s->present_sem[i] != VK_NULL_HANDLE) d->dt.vkDestroySemaphore(d->device, s->present_sem[i], NULL);
        }
        lnv_vk_free_(d, s->present_sem, (size_t)s->image_cap * sizeof(VkSemaphore));
        s->present_sem = NULL;
    }
    s->image_count = 0;
    s->image_cap = 0;
}

static LnvResult lnv_vk_swapchain_reset_acquire_sems_(LnvVk_ *d, LnvVkSwapchain_ *s)
{
    uint32_t i;
    for (i = 0; i < LNV_VK_ACQUIRE_RING; ++i) {
        if (s->acquire_sem[i] != VK_NULL_HANDLE) {
            d->dt.vkDestroySemaphore(d->device, s->acquire_sem[i], NULL);
            s->acquire_sem[i] = VK_NULL_HANDLE;
        }
    }
    for (i = 0; i < LNV_VK_ACQUIRE_RING; ++i) {
        VkSemaphoreCreateInfo si;
        VkResult vr;
        LNV_VK_ZERO(si);
        si.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
        vr = d->dt.vkCreateSemaphore(d->device, &si, NULL, &s->acquire_sem[i]);
        if (vr != VK_SUCCESS) return lnv_vk_fail_(d, vr, "vkCreateSemaphore");
    }
    s->acquire_next = 0;
    s->current = UINT32_MAX;
    s->current_wait = VK_NULL_HANDLE;
    s->stashed = UINT32_MAX;
    s->stashed_wait = VK_NULL_HANDLE;
    s->stashed_suboptimal = false;
    return LNV_OK;
}

static bool lnv_vk_is_rot90_or_270_(VkSurfaceTransformFlagBitsKHR t)
{
    return t == VK_SURFACE_TRANSFORM_ROTATE_90_BIT_KHR ||
           t == VK_SURFACE_TRANSFORM_ROTATE_270_BIT_KHR ||
           t == VK_SURFACE_TRANSFORM_HORIZONTAL_MIRROR_ROTATE_90_BIT_KHR ||
           t == VK_SURFACE_TRANSFORM_HORIZONTAL_MIRROR_ROTATE_270_BIT_KHR;
}

static uint32_t lnv_vk_clamp_u32_(uint32_t v, uint32_t lo, uint32_t hi)
{
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

static void lnv_vk_choose_transform_and_extent_(const VkSurfaceCapabilitiesKHR *sc,
                                                uint32_t req_w, uint32_t req_h,
                                                VkSurfaceTransformFlagBitsKHR *out_transform,
                                                VkExtent2D *out_extent)
{
    VkSurfaceTransformFlagBitsKHR pre =
        (sc->supportedTransforms & VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR)
            ? VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR
            : sc->currentTransform;
    VkExtent2D ext;
    if (sc->currentExtent.width != UINT32_MAX) {
        ext = sc->currentExtent;
        /* When overriding a 90/270-degree surface transform with IDENTITY (KI-1001),
         * Android reports currentExtent in rotated physical orientation; swap to match the
         * logical window extent when allowed by min/max limits. */
        if (pre == VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR &&
            lnv_vk_is_rot90_or_270_(sc->currentTransform) &&
            ext.width != ext.height) {
            uint32_t sw = ext.height, sh = ext.width;
            bool req_matches_swapped =
                (req_w > 0u && req_h > 0u) &&
                ((req_w > req_h && sw > sh) || (req_h > req_w && sh > sw));
            if (req_matches_swapped &&
                sw >= sc->minImageExtent.width && sw <= sc->maxImageExtent.width &&
                sh >= sc->minImageExtent.height && sh <= sc->maxImageExtent.height) {
                ext.width = sw;
                ext.height = sh;
            }
        }
    } else {
        ext.width = lnv_vk_clamp_u32_(req_w, sc->minImageExtent.width, sc->maxImageExtent.width);
        ext.height = lnv_vk_clamp_u32_(req_h, sc->minImageExtent.height, sc->maxImageExtent.height);
    }
    *out_transform = pre;
    *out_extent = ext;
}

void lnv_vk_choose_transform_and_extent_for_test_(const VkSurfaceCapabilitiesKHR *sc,
                                                 uint32_t req_w, uint32_t req_h,
                                                 VkSurfaceTransformFlagBitsKHR *out_transform,
                                                 VkExtent2D *out_extent);

void lnv_vk_choose_transform_and_extent_for_test_(const VkSurfaceCapabilitiesKHR *sc,
                                                 uint32_t req_w, uint32_t req_h,
                                                 VkSurfaceTransformFlagBitsKHR *out_transform,
                                                 VkExtent2D *out_extent)
{
    lnv_vk_choose_transform_and_extent_(sc, req_w, req_h, out_transform, out_extent);
}

static void lnv_vk_handle_suboptimal_(LnvVk_ *d, LnvVkSwapchain_ *s)
{
    VkSurfaceCapabilitiesKHR sc;
    /* Deliberate IDENTITY override on rotated Android displays yields VK_SUBOPTIMAL_KHR on
     * every acquire/present; only recreate when the underlying transform or extent changes. */
    if (s->pre_transform == s->surface_transform) {
        s->needs_recreate = true;
        return;
    }
    if (d->it.vkGetPhysicalDeviceSurfaceCapabilitiesKHR(d->phys, s->surface, &sc) != VK_SUCCESS ||
        sc.currentTransform != s->surface_transform ||
        sc.currentExtent.width != s->surface_extent.width ||
        sc.currentExtent.height != s->surface_extent.height) {
        s->needs_recreate = true;
    }
}

#if defined(LNV_PLATFORM_LINUX)
static bool lnv_vk_x11_window_has_depth32_(void *dpy, uint64_t win_id)
{
    typedef struct LnvVkXWinAttr_ {
        int x, y, width, height, border_width, depth;
        void *visual;
        unsigned char pad[256];
    } LnvVkXWinAttr_;
    typedef void *(*PfnXOpenDisplay)(const char *);
    typedef int (*PfnXCloseDisplay)(void *);
    typedef int (*PfnXGetWindowAttributes)(void *, unsigned long, LnvVkXWinAttr_ *);
    static bool probed = false;
    static PfnXOpenDisplay p_open = NULL;
    static PfnXCloseDisplay p_close = NULL;
    static PfnXGetWindowAttributes p_attrs = NULL;
    void *use_dpy = dpy;
    bool own_dpy = false;
    LnvVkXWinAttr_ wa;
    int rc;

    if (win_id == 0u) return false;
    if (!probed) {
        void *lib = dlopen("libX11.so.6", RTLD_LAZY | RTLD_LOCAL);
        probed = true;
        if (lib != NULL) {
            void *s;
            s = dlsym(lib, "XOpenDisplay"); memcpy(&p_open, &s, sizeof(s));
            s = dlsym(lib, "XCloseDisplay"); memcpy(&p_close, &s, sizeof(s));
            s = dlsym(lib, "XGetWindowAttributes"); memcpy(&p_attrs, &s, sizeof(s));
        }
    }
    if (p_attrs == NULL) return false;
    if (use_dpy == NULL) {
        if (p_open == NULL || p_close == NULL) return false;
        use_dpy = p_open(NULL);
        if (use_dpy == NULL) return false;
        own_dpy = true;
    }
    memset(&wa, 0, sizeof(wa));
    rc = p_attrs(use_dpy, (unsigned long)win_id, &wa);
    if (own_dpy) (void)p_close(use_dpy);
    return rc != 0 && wa.depth == 32;
}
#endif

/* (Re)create the VkSwapchainKHR and its views for the current requested size. */
static LnvResult lnv_vk_swapchain_build_(LnvVk_ *d, LnvVkSwapchain_ *s)
{
    VkSurfaceCapabilitiesKHR sc;
    VkSwapchainCreateInfoKHR ci;
    VkSwapchainKHR old = s->swapchain;
    VkSurfaceTransformFlagBitsKHR pre_transform;
    VkExtent2D chosen_extent;
    VkImage *vk_images = NULL;
    uint32_t actual_count = 0, count = 0, i;
    VkResult vr;
    LnvResult r;
    vr = d->it.vkGetPhysicalDeviceSurfaceCapabilitiesKHR(d->phys, s->surface, &sc);
    if (vr != VK_SUCCESS) return lnv_vk_fail_(d, vr, "vkGetPhysicalDeviceSurfaceCapabilitiesKHR");
    LNV_VK_ZERO(ci);
    ci.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR;
    ci.surface = s->surface;
    ci.minImageCount = sc.minImageCount < 2u ? 2u : sc.minImageCount;
    if (s->mode == VK_PRESENT_MODE_MAILBOX_KHR) ci.minImageCount++;
    if (sc.maxImageCount != 0 && ci.minImageCount > sc.maxImageCount) ci.minImageCount = sc.maxImageCount;
    ci.imageFormat = s->vk_format;
    ci.imageColorSpace = s->color_space;
    lnv_vk_choose_transform_and_extent_(&sc, s->width, s->height, &pre_transform, &chosen_extent);
    ci.imageExtent = chosen_extent;
    if (ci.imageExtent.width == 0 || ci.imageExtent.height == 0) return LNV_ERR_BUSY;   /* minimized */
    if (old != VK_NULL_HANDLE) {
        vr = d->dt.vkDeviceWaitIdle(d->device);   /* the old images and semaphores may still be in use */
        if (vr != VK_SUCCESS) return lnv_vk_fail_(d, vr, "vkDeviceWaitIdle");
        lnv_vk_swapchain_release_images_(d, s);
        /* Recreate acquire semaphores so none remain signaled after OUT_OF_DATE or unpresented acquire (KI-156). */
        r = lnv_vk_swapchain_reset_acquire_sems_(d, s);
        if (r != LNV_OK) return r;
    }
    ci.imageArrayLayers = 1;
    ci.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    ci.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
    ci.preTransform = pre_transform;
    if (s->alpha_mode == LNV_GPU_ALPHA_PREMULTIPLIED) {
#if defined(LNV_PLATFORM_LINUX)
        if (s->surface_kind == LNV_NATIVE_SURFACE_XLIB || s->surface_kind == LNV_NATIVE_SURFACE_XCB) {
            /* X11 Present WSI (e.g. Mesa X11) reports OPAQUE | INHERIT and delegates alpha compositing
             * to the 32-bit ARGB X11 visual + compositing manager (RFC-0030 §4.2). Require depth == 32
             * so opaque 24-bit windows reliably fail with LNV_ERR_UNSUPPORTED. */
            if (!lnv_vk_x11_window_has_depth32_(s->x11_dpy, s->x11_win)) {
                return lnv_context_fail(d->ctx, LNV_ERR_UNSUPPORTED,
                                        "Vulkan: X11 window does not have a 32-bit ARGB visual");
            }
            if ((sc.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR) != 0u) {
                ci.compositeAlpha = VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR;
            } else if ((sc.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR) != 0u) {
                ci.compositeAlpha = VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR;
            } else {
                return lnv_context_fail(d->ctx, LNV_ERR_UNSUPPORTED,
                                        "Vulkan: X11 surface does not support PRE_MULTIPLIED or INHERIT compositeAlpha");
            }
        } else
#endif
        {
            if ((sc.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR) == 0u) {
                return lnv_context_fail(d->ctx, LNV_ERR_UNSUPPORTED,
                                        "Vulkan: surface does not support VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR");
            }
            ci.compositeAlpha = VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR;
        }
    } else {
        ci.compositeAlpha = (sc.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR) ? VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR
                          : (sc.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR) ? VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR
                                                                                              : VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR;
    }
    ci.presentMode = s->mode;
    ci.clipped = VK_TRUE;
    ci.oldSwapchain = old;
    vr = d->dt.vkCreateSwapchainKHR(d->device, &ci, NULL, &s->swapchain);
    if (old != VK_NULL_HANDLE) d->dt.vkDestroySwapchainKHR(d->device, old, NULL);
    if (vr != VK_SUCCESS) {
        s->swapchain = VK_NULL_HANDLE;
        return lnv_vk_fail_(d, vr, "vkCreateSwapchainKHR");
    }
    /* Query exact image count first and allocate dynamically; never accept VK_INCOMPLETE (KI-153). */
    vr = d->dt.vkGetSwapchainImagesKHR(d->device, s->swapchain, &actual_count, NULL);
    if (vr != VK_SUCCESS || actual_count == 0) {
        d->dt.vkDestroySwapchainKHR(d->device, s->swapchain, NULL);
        s->swapchain = VK_NULL_HANDLE;
        return vr != VK_SUCCESS ? lnv_vk_fail_(d, vr, "vkGetSwapchainImagesKHR")
                                : lnv_context_fail(d->ctx, LNV_ERR_IO, "Vulkan: swapchain returned 0 images");
    }
    vk_images = (VkImage *)lnv_vk_alloc_(d, (size_t)actual_count * sizeof(VkImage));
    s->images = (LnvVkTexture_ *)lnv_vk_alloc_(d, (size_t)actual_count * sizeof(LnvVkTexture_));
    s->present_sem = (VkSemaphore *)lnv_vk_alloc_(d, (size_t)actual_count * sizeof(VkSemaphore));
    if (vk_images == NULL || s->images == NULL || s->present_sem == NULL) {
        lnv_vk_free_(d, vk_images, (size_t)actual_count * sizeof(VkImage));
        lnv_vk_free_(d, s->images, (size_t)actual_count * sizeof(LnvVkTexture_));
        lnv_vk_free_(d, s->present_sem, (size_t)actual_count * sizeof(VkSemaphore));
        s->images = NULL;
        s->present_sem = NULL;
        d->dt.vkDestroySwapchainKHR(d->device, s->swapchain, NULL);
        s->swapchain = VK_NULL_HANDLE;
        return lnv_context_fail(d->ctx, LNV_ERR_OUT_OF_MEMORY, "Vulkan: out of memory allocating swapchain images");
    }
    memset(s->images, 0, (size_t)actual_count * sizeof(LnvVkTexture_));
    memset(s->present_sem, 0, (size_t)actual_count * sizeof(VkSemaphore));
    s->image_cap = actual_count;
    count = actual_count;
    vr = d->dt.vkGetSwapchainImagesKHR(d->device, s->swapchain, &count, vk_images);
    if (vr != VK_SUCCESS || count != actual_count) {
        lnv_vk_free_(d, vk_images, (size_t)actual_count * sizeof(VkImage));
        lnv_vk_swapchain_release_images_(d, s);
        d->dt.vkDestroySwapchainKHR(d->device, s->swapchain, NULL);
        s->swapchain = VK_NULL_HANDLE;
        return lnv_vk_fail_(d, vr, "vkGetSwapchainImagesKHR");
    }
    for (i = 0; i < count; ++i) {
        LnvVkTexture_ *t = &s->images[i];
        uint32_t m;
        VkSemaphoreCreateInfo si;
        t->kind = LNV_VK_TEX_SWAPCHAIN;
        t->image = vk_images[i];
        t->vk_format = s->vk_format;
        t->format = s->format;
        t->dimension = LNV_GPU_TEXTURE_DIMENSION_2D;
        t->width = ci.imageExtent.width;
        t->height = ci.imageExtent.height;
        t->mips = 1;
        t->layers = 1;
        t->sample_count = 1u;
        t->swapchain = s;
        for (m = 0; m < LNV_VK_MAX_MIPS; ++m) t->layout[m] = VK_IMAGE_LAYOUT_UNDEFINED;
        vr = lnv_vk_view_(d, t->image, t->vk_format, VK_IMAGE_VIEW_TYPE_2D, VK_IMAGE_ASPECT_COLOR_BIT, 0u, 1u, 0u, 1u,
                          &t->rt_view);
        s->image_count = i + 1u;
        if (vr != VK_SUCCESS) {
            lnv_vk_free_(d, vk_images, (size_t)actual_count * sizeof(VkImage));
            return lnv_vk_fail_(d, vr, "vkCreateImageView (swapchain)");
        }
        LNV_VK_ZERO(si);
        si.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
        vr = d->dt.vkCreateSemaphore(d->device, &si, NULL, &s->present_sem[i]);
        if (vr != VK_SUCCESS) {
            lnv_vk_free_(d, vk_images, (size_t)actual_count * sizeof(VkImage));
            return lnv_vk_fail_(d, vr, "vkCreateSemaphore");
        }
    }
    lnv_vk_free_(d, vk_images, (size_t)actual_count * sizeof(VkImage));
    s->extent_w = ci.imageExtent.width;
    s->extent_h = ci.imageExtent.height;
    s->pre_transform = ci.preTransform;
    s->surface_transform = sc.currentTransform;
    s->surface_extent = sc.currentExtent;
    s->needs_recreate = false;
    s->present_id = 0;
    s->slot_ready = false;
    s->stashed = UINT32_MAX;
    s->stashed_wait = VK_NULL_HANDLE;
    s->stashed_suboptimal = false;
    return LNV_OK;
}

static LnvResult lnv_vk_create_surface_(LnvVk_ *d, const LnvNativeSurface *ns, VkSurfaceKHR *out)
{
    VkResult vr = VK_ERROR_EXTENSION_NOT_PRESENT;
    switch (ns->kind) {
#if defined(VK_USE_PLATFORM_WIN32_KHR)
    case LNV_NATIVE_SURFACE_WIN32: {
        VkWin32SurfaceCreateInfoKHR ci;
        if (d->it.vkCreateWin32SurfaceKHR == NULL) break;
        LNV_VK_ZERO(ci);
        ci.sType = VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR;
        ci.hinstance = ns->display != NULL ? (HINSTANCE)ns->display : GetModuleHandleW(NULL);
        ci.hwnd = (HWND)ns->window;
        vr = d->it.vkCreateWin32SurfaceKHR(d->instance, &ci, NULL, out);
        break;
    }
#endif
#if defined(VK_USE_PLATFORM_ANDROID_KHR)
    case LNV_NATIVE_SURFACE_ANDROID: {
        VkAndroidSurfaceCreateInfoKHR ci;
        if (d->it.vkCreateAndroidSurfaceKHR == NULL) break;
        LNV_VK_ZERO(ci);
        ci.sType = VK_STRUCTURE_TYPE_ANDROID_SURFACE_CREATE_INFO_KHR;
        ci.window = (struct ANativeWindow *)ns->window;
        vr = d->it.vkCreateAndroidSurfaceKHR(d->instance, &ci, NULL, out);
        break;
    }
#endif
#if defined(VK_USE_PLATFORM_WAYLAND_KHR)
    case LNV_NATIVE_SURFACE_WAYLAND: {
        VkWaylandSurfaceCreateInfoKHR ci;
        if (d->it.vkCreateWaylandSurfaceKHR == NULL) break;
        LNV_VK_ZERO(ci);
        ci.sType = VK_STRUCTURE_TYPE_WAYLAND_SURFACE_CREATE_INFO_KHR;
        ci.display = (struct wl_display *)ns->display;
        ci.surface = (struct wl_surface *)ns->window;
        vr = d->it.vkCreateWaylandSurfaceKHR(d->instance, &ci, NULL, out);
        break;
    }
#endif
#if defined(VK_USE_PLATFORM_XLIB_KHR)
    case LNV_NATIVE_SURFACE_XLIB: {
        VkXlibSurfaceCreateInfoKHR ci;
        if (d->it.vkCreateXlibSurfaceKHR == NULL) break;
        LNV_VK_ZERO(ci);
        ci.sType = VK_STRUCTURE_TYPE_XLIB_SURFACE_CREATE_INFO_KHR;
        ci.dpy = (Display *)ns->display;
        ci.window = (Window)ns->window_id;
        vr = d->it.vkCreateXlibSurfaceKHR(d->instance, &ci, NULL, out);
        break;
    }
#endif
    default: break;
    }
    if (vr == VK_ERROR_EXTENSION_NOT_PRESENT) {
        return lnv_context_fail(d->ctx, LNV_ERR_UNSUPPORTED, "Vulkan: no surface support for %s windows in this build",
                                lnv_native_surface_kind_name(ns->kind));
    }
    if (vr != VK_SUCCESS) return lnv_vk_fail_(d, vr, "surface creation");
    return LNV_OK;
}

/* Find `format` (0 = the first that the surface has of those that go with `color_space`) among what the surface offers now. */
static bool lnv_vk_pick_surface_format_(LnvVk_ *d, VkSurfaceKHR surface, LnvGpuFormat format, LnvGpuColorSpace color_space,
                                        LnvGpuFormat *out_format, VkColorSpaceKHR *out_space)
{
    static const LnvGpuFormat pref[] = {
        LNV_GPU_FORMAT_BGRA8_UNORM,      LNV_GPU_FORMAT_RGBA8_UNORM,
        LNV_GPU_FORMAT_BGRA8_UNORM_SRGB, LNV_GPU_FORMAT_RGBA8_UNORM_SRGB,
        LNV_GPU_FORMAT_RGBA16_FLOAT,
    };
    const VkColorSpaceKHR want = color_space == LNV_GPU_COLOR_SPACE_DISPLAY_P3     ? VK_COLOR_SPACE_DISPLAY_P3_NONLINEAR_EXT
                               : color_space == LNV_GPU_COLOR_SPACE_SCRGB_LINEAR ? VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT
                                                                                 : VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
    /* P3 only with the curve in the values, linear only as floating point. */
    const uint32_t first = color_space == LNV_GPU_COLOR_SPACE_SCRGB_LINEAR ? 4u : 0u;
    const uint32_t end = color_space == LNV_GPU_COLOR_SPACE_DISPLAY_P3 ? 2u : (uint32_t)LNV_ARRAY_COUNT(pref);
    VkSurfaceFormatKHR formats[128];
    uint32_t nf = (uint32_t)LNV_ARRAY_COUNT(formats), p, i;
    VkResult vr = d->it.vkGetPhysicalDeviceSurfaceFormatsKHR(d->phys, surface, &nf, formats);
    if (vr != VK_SUCCESS && vr != VK_INCOMPLETE) return false;
    for (p = first; p < end; ++p) {
        if (format != LNV_GPU_FORMAT_UNDEFINED && pref[p] != format) continue;
        for (i = 0; i < nf; ++i) {
            if (formats[i].format == lnv_vk_format_(pref[p]) && formats[i].colorSpace == want) {
                *out_format = pref[p];
                *out_space = want;
                return true;
            }
        }
    }
    return false;
}

static void lnv_vk_swapchain_free_(LnvVk_ *d, LnvVkSwapchain_ *s)
{
    uint32_t i;
    lnv_vk_swapchain_release_images_(d, s);
    for (i = 0; i < LNV_VK_ACQUIRE_RING; ++i) {
        if (s->acquire_sem[i] != VK_NULL_HANDLE) d->dt.vkDestroySemaphore(d->device, s->acquire_sem[i], NULL);
    }
    if (s->swapchain != VK_NULL_HANDLE) d->dt.vkDestroySwapchainKHR(d->device, s->swapchain, NULL);
    if (s->surface != VK_NULL_HANDLE) d->it.vkDestroySurfaceKHR(d->instance, s->surface, NULL);
    lnv_free(d->allocator, s, sizeof(LnvVkSwapchain_), LNV_ALIGNOF(LnvVkSwapchain_));
}

static LnvResult lnv_vk_swapchain_create(void *self, const LnvGpuSwapchainDesc *desc, LnvGpuNative *out,
                                         LnvGpuFormat *out_format)
{
    LnvVk_ *d = lnv_vk_(self);
    LnvVkSwapchain_ *s;
    VkPresentModeKHR modes[16];
    uint32_t nm = 16, i;
    VkBool32 supported = VK_FALSE;
    VkPresentModeKHR want;
    LnvResult r;
    VkResult vr;
    if (!d->swapchain_ext) return lnv_context_fail(d->ctx, LNV_ERR_UNSUPPORTED, "Vulkan: the device has no VK_KHR_swapchain");
    s = (LnvVkSwapchain_ *)lnv_alloc(d->allocator, sizeof(LnvVkSwapchain_), LNV_ALIGNOF(LnvVkSwapchain_));
    if (s == NULL) return lnv_context_fail(d->ctx, LNV_ERR_OUT_OF_MEMORY, "Vulkan: out of memory");
    memset(s, 0, sizeof(*s));
    s->current = UINT32_MAX;
    s->stashed = UINT32_MAX;
    lnv_gpu_unseen_reset_(&s->unseen, 0u);
    s->alpha_mode = LNV_DESC_HAS(desc, LnvGpuSwapchainDesc, alpha_mode) ? desc->alpha_mode : LNV_GPU_ALPHA_OPAQUE;
#if defined(LNV_PLATFORM_LINUX)
    s->surface_kind = desc->surface.kind;
    s->x11_dpy = desc->surface.display;
    s->x11_win = desc->surface.window_id;
#endif
    s->width = desc->width;
    s->height = desc->height;
    r = lnv_vk_create_surface_(d, &desc->surface, &s->surface);
    if (r != LNV_OK) {
        lnv_vk_swapchain_free_(d, s);
        return r;
    }
    vr = d->it.vkGetPhysicalDeviceSurfaceSupportKHR(d->phys, d->queue_family, s->surface, &supported);
    if (vr != VK_SUCCESS || !supported) {
        lnv_vk_swapchain_free_(d, s);
        return lnv_context_fail(d->ctx, LNV_ERR_UNSUPPORTED, "Vulkan: the graphics queue cannot present to this surface");
    }
    if (!lnv_vk_pick_surface_format_(d, s->surface, desc->format, LNV_GPU_COLOR_SPACE_SRGB, &s->format, &s->color_space)) {
        lnv_vk_swapchain_free_(d, s);
        return lnv_context_fail(d->ctx, LNV_ERR_UNSUPPORTED, "Vulkan: the surface cannot present %s",
                                desc->format != LNV_GPU_FORMAT_UNDEFINED ? lnv_vk_format_name_(desc->format)
                                                                         : "any supported format");
    }
    s->vk_format = lnv_vk_format_(s->format);
    vr = d->it.vkGetPhysicalDeviceSurfacePresentModesKHR(d->phys, s->surface, &nm, modes);
    if (vr != VK_SUCCESS && vr != VK_INCOMPLETE) nm = 0;
    want = desc->present_mode == LNV_GPU_PRESENT_MAILBOX     ? VK_PRESENT_MODE_MAILBOX_KHR
         : desc->present_mode == LNV_GPU_PRESENT_IMMEDIATE ? VK_PRESENT_MODE_IMMEDIATE_KHR
                                                           : VK_PRESENT_MODE_FIFO_KHR;
    s->mode = VK_PRESENT_MODE_FIFO_KHR;   /* always available */
    for (i = 0; i < nm; ++i) {
        if (modes[i] == want) s->mode = want;
    }
    if (s->mode != want) {
        LNV_LOG_INFOF(d->ctx, "gpu", "Vulkan: the surface does not offer present mode %u; using FIFO",
                      (unsigned)desc->present_mode);
    }
    for (i = 0; i < LNV_VK_ACQUIRE_RING; ++i) {
        VkSemaphoreCreateInfo si;
        LNV_VK_ZERO(si);
        si.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
        vr = d->dt.vkCreateSemaphore(d->device, &si, NULL, &s->acquire_sem[i]);
        if (vr != VK_SUCCESS) {
            lnv_vk_swapchain_free_(d, s);
            return lnv_vk_fail_(d, vr, "vkCreateSemaphore");
        }
    }
    r = lnv_vk_swapchain_build_(d, s);
    if (r == LNV_ERR_BUSY) {
        s->needs_recreate = true;   /* zero-sized now; built on the first acquire with a real size */
        r = LNV_OK;
    }
    if (r != LNV_OK) {
        lnv_vk_swapchain_free_(d, s);
        return r;
    }
    *out = LNV_VK_NATIVE(s);
    if (out_format != NULL) *out_format = s->format;
    return LNV_OK;
}

static void lnv_vk_swapchain_destroy(void *self, LnvGpuNative n)
{
    LnvVk_ *d = lnv_vk_(self);
    (void)d->dt.vkDeviceWaitIdle(d->device);   /* semaphores and images may still be in use by presents */
    lnv_vk_swapchain_free_(d, LNV_VK_PTR(LnvVkSwapchain_, n));
}

static LnvResult lnv_vk_swapchain_resize(void *self, LnvGpuNative n, uint32_t width, uint32_t height)
{
    LnvVkSwapchain_ *s = LNV_VK_PTR(LnvVkSwapchain_, n);
    LNV_UNUSED(self);
    s->width = width;
    s->height = height;
    if (width != 0 && height != 0) s->needs_recreate = true;   /* rebuilt at the next acquire */
    return LNV_OK;
}

static uint32_t lnv_vk_surface_color_spaces(void *self, const LnvNativeSurface *surface, LnvGpuNative swapchain)
{
    LnvVk_ *d = lnv_vk_(self);
    uint32_t bits = 1u << LNV_GPU_COLOR_SPACE_SRGB, cs;
    VkSurfaceKHR vk_surface = VK_NULL_HANDLE, own = VK_NULL_HANDLE;
    LnvGpuFormat format;
    VkColorSpaceKHR space;
    if (!d->surface_color_spaces) return bits;
#if defined(LNV_PLATFORM_LINUX)
    {
        const LnvNativeSurfaceKind sk =
            swapchain != 0 ? LNV_VK_PTR(LnvVkSwapchain_, swapchain)->surface_kind
                           : (surface != NULL ? surface->kind : LNV_NATIVE_SURFACE_NONE);
        /* RFC-0055 §10: X11 has no swapchain color management; report SRGB only. */
        if (sk == LNV_NATIVE_SURFACE_XLIB || sk == LNV_NATIVE_SURFACE_XCB) return bits;
    }
#endif
    if (swapchain != 0) {
        vk_surface = LNV_VK_PTR(LnvVkSwapchain_, swapchain)->surface;   /* a window can have only one on some systems */
    } else {
        if (lnv_vk_create_surface_(d, surface, &own) != LNV_OK) return bits;
        vk_surface = own;
    }
    for (cs = LNV_GPU_COLOR_SPACE_DISPLAY_P3; cs <= LNV_GPU_COLOR_SPACE_SCRGB_LINEAR; ++cs) {
        if (lnv_vk_pick_surface_format_(d, vk_surface, LNV_GPU_FORMAT_UNDEFINED, cs, &format, &space)) bits |= 1u << cs;
    }
    if (own != VK_NULL_HANDLE) d->it.vkDestroySurfaceKHR(d->instance, own, NULL);
    return bits;
}

static LnvResult lnv_vk_swapchain_set_color_space(void *self, LnvGpuNative n, LnvGpuFormat format, LnvGpuColorSpace color_space,
                                                  LnvGpuFormat *out_format)
{
    LnvVk_ *d = lnv_vk_(self);
    LnvVkSwapchain_ *s = LNV_VK_PTR(LnvVkSwapchain_, n);
    const LnvGpuFormat before = s->format;
    const VkColorSpaceKHR space_before = s->color_space;
    LnvGpuFormat chosen = LNV_GPU_FORMAT_UNDEFINED;
    VkColorSpaceKHR space = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
    LnvResult r = LNV_OK;
    if ((color_space != LNV_GPU_COLOR_SPACE_SRGB && !d->surface_color_spaces) ||
#if defined(LNV_PLATFORM_LINUX)
        (color_space != LNV_GPU_COLOR_SPACE_SRGB &&
         (s->surface_kind == LNV_NATIVE_SURFACE_XLIB || s->surface_kind == LNV_NATIVE_SURFACE_XCB)) ||
#endif
        !lnv_vk_pick_surface_format_(d, s->surface, format, color_space, &chosen, &space)) {
        return lnv_context_fail(d->ctx, LNV_ERR_UNSUPPORTED, "Vulkan: the surface does not have color space %u", (unsigned)color_space);
    }
    s->format = chosen;
    s->vk_format = lnv_vk_format_(chosen);
    s->color_space = space;
    s->needs_recreate = true;
    if (s->width != 0u && s->height != 0u) r = lnv_vk_swapchain_build_(d, s);   /* now, to know whether it works */
    if (r != LNV_OK && r != LNV_ERR_BUSY) {
        s->format = before;
        s->vk_format = lnv_vk_format_(before);
        s->color_space = space_before;
        s->needs_recreate = true;   /* the next acquire builds it as it was */
        return r;
    }
    *out_format = chosen;
    return LNV_OK;
}

/* What VK_GOOGLE_display_timing has to say. It tells of each present once; Android does so with the fifth after it, and so never of the
 * last ones. */
static void lnv_vk_swapchain_ask_(LnvVk_ *d, LnvVkSwapchain_ *s)
{
    VkPastPresentationTimingGOOGLE told[16];
    uint32_t i, count = (uint32_t)LNV_ARRAY_COUNT(told);
    VkResult vr;
    if (s->swapchain == VK_NULL_HANDLE || s->unseen.count == 0u) return;
    if (lnv_gpu_unseen_wants_refresh_(&s->unseen)) {
        VkRefreshCycleDurationGOOGLE cycle;
        LNV_VK_ZERO(cycle);
        vr = d->dt.vkGetRefreshCycleDurationGOOGLE(d->device, s->swapchain, &cycle);
        lnv_gpu_unseen_refresh_(&s->unseen, vr == VK_SUCCESS && cycle.refreshDuration <= (uint64_t)INT64_MAX ? (int64_t)cycle.refreshDuration : 0);
    }
    vr = d->dt.vkGetPastPresentationTimingGOOGLE(d->device, s->swapchain, &count, told);
    if (vr != VK_SUCCESS && vr != VK_INCOMPLETE) return;
    for (i = 0u; i < count; ++i) {
        const uint64_t at = told[i].actualPresentTime;
        lnv_gpu_unseen_told_(&s->unseen, told[i].presentID, at == 0u || at > (uint64_t)INT64_MAX ? -1 : (int64_t)at, 0u);
    }
}

/* Frame pacing (RFC-0003): wait until the last presented image is on screen (VK_KHR_present_wait), or on Android until few enough of them
 * are on their way there (unseen.h). Without either, probe/wait via vkAcquireNextImageKHR and stash the image for the next acquire so a
 * non-blocking timeout_ns == 0 probe returns LNV_ERR_TIMEOUT instead of blocking 5 s in acquire (KI-2162). */
static LnvResult lnv_vk_swapchain_wait(void *self, LnvGpuNative n, int64_t timeout_ns)
{
    LnvVk_ *d = lnv_vk_(self);
    LnvVkSwapchain_ *s = LNV_VK_PTR(LnvVkSwapchain_, n);
    VkSemaphore sem;
    uint32_t index = 0u;
    VkResult vr;
    if (d->display_timing) {
        if (s->mode == VK_PRESENT_MODE_FIFO_KHR) {
            lnv_vk_swapchain_ask_(d, s);
            return lnv_gpu_unseen_sleep_(&s->unseen, timeout_ns);
        }
        return LNV_OK;
    }
    if (d->present_wait) {
        if (s->swapchain == VK_NULL_HANDLE || s->present_id == 0 || s->slot_ready) return LNV_OK;
        vr = d->dt.vkWaitForPresentKHR(d->device, s->swapchain, s->present_id,
                                       timeout_ns < 0 ? UINT64_MAX : (uint64_t)timeout_ns);
        if (vr == VK_SUCCESS || vr == VK_SUBOPTIMAL_KHR) {
            s->slot_ready = true;
            return LNV_OK;
        }
        if (vr == VK_TIMEOUT) return LNV_ERR_TIMEOUT;
        if (vr == VK_ERROR_OUT_OF_DATE_KHR || vr == VK_ERROR_SURFACE_LOST_KHR) {
            s->needs_recreate = true;   /* acquire rebuilds it */
            return LNV_OK;
        }
        return lnv_vk_fail_(d, vr, "vkWaitForPresentKHR");
    }
    if (s->swapchain == VK_NULL_HANDLE || s->needs_recreate || s->width == 0u || s->height == 0u ||
        s->current != UINT32_MAX || s->stashed != UINT32_MAX) {
        return LNV_OK;
    }
    sem = s->acquire_sem[s->acquire_next % LNV_VK_ACQUIRE_RING];
    vr = d->dt.vkAcquireNextImageKHR(d->device, s->swapchain,
                                     timeout_ns < 0 ? UINT64_MAX : (uint64_t)timeout_ns,
                                     sem, VK_NULL_HANDLE, &index);
    if (vr == VK_TIMEOUT || vr == VK_NOT_READY) return LNV_ERR_TIMEOUT;
    if (vr == VK_ERROR_OUT_OF_DATE_KHR || vr == VK_ERROR_SURFACE_LOST_KHR) {
        s->needs_recreate = true;   /* acquire rebuilds it */
        return LNV_OK;
    }
    if (vr != VK_SUCCESS && vr != VK_SUBOPTIMAL_KHR) return lnv_vk_fail_(d, vr, "vkAcquireNextImageKHR");
    if (index >= s->image_count) {
        return lnv_context_fail(d->ctx, LNV_ERR_IO, "Vulkan: vkAcquireNextImageKHR returned out-of-range index %u (>= %u)",
                                (unsigned)index, (unsigned)s->image_count);
    }
    s->acquire_next++;
    s->stashed = index;
    s->stashed_wait = sem;
    s->stashed_suboptimal = (vr == VK_SUBOPTIMAL_KHR);
    return LNV_OK;
}

static LnvResult lnv_vk_swapchain_acquire(void *self, LnvGpuNative n, LnvGpuNative *out_texture, uint32_t *out_w,
                                          uint32_t *out_h)
{
    LnvVk_ *d = lnv_vk_(self);
    LnvVkSwapchain_ *s = LNV_VK_PTR(LnvVkSwapchain_, n);
    uint32_t attempt, index = 0;
    if (s->width == 0 || s->height == 0) return LNV_ERR_BUSY;
    /* A previous frame acquired an image without presenting it: rebuild swapchain and semaphores
     * so neither the unpresented image slot nor its signaled acquire semaphore is leaked (KI-156). */
    if (s->current != UINT32_MAX) s->needs_recreate = true;
    for (attempt = 0; attempt < 2; ++attempt) {
        VkSemaphore sem;
        VkResult vr;
        if (s->needs_recreate || s->swapchain == VK_NULL_HANDLE) {
            LnvResult r = lnv_vk_swapchain_build_(d, s);
            if (r != LNV_OK) return r;
        }
        if (s->stashed != UINT32_MAX) {
            index = s->stashed;
            sem = s->stashed_wait;
            s->stashed = UINT32_MAX;
            s->stashed_wait = VK_NULL_HANDLE;
            if (s->stashed_suboptimal) {
                s->stashed_suboptimal = false;
                lnv_vk_handle_suboptimal_(d, s);
            }
            s->current = index;
            s->current_wait = sem;
            *out_texture = LNV_VK_NATIVE(&s->images[index]);
            *out_w = s->extent_w;
            *out_h = s->extent_h;
            return LNV_OK;
        }
        if (d->present_wait && s->present_id != 0 && !s->slot_ready) {
            /* Like D3D11's frame-latency wait: start the next frame once the previous one is shown. */
            vr = d->dt.vkWaitForPresentKHR(d->device, s->swapchain, s->present_id, 1000000000ull);
            if (vr == VK_ERROR_DEVICE_LOST) return lnv_vk_fail_(d, vr, "vkWaitForPresentKHR");
        }
        s->slot_ready = false;
        if (d->display_timing && attempt == 0u) (void)lnv_vk_swapchain_wait(self, n, LNV_NS_PER_SEC);
        sem = s->acquire_sem[s->acquire_next % LNV_VK_ACQUIRE_RING];
        /* Bounded acquire timeout (KI-056): prevents an unmapped/occluded Wayland surface without
         * frame callbacks from deadlocking indefinitely; returns LNV_ERR_BUSY so App skips rendering. */
        vr = d->dt.vkAcquireNextImageKHR(d->device, s->swapchain, 5000000000ull, sem, VK_NULL_HANDLE, &index);
        if (vr == VK_TIMEOUT || vr == VK_NOT_READY) return LNV_ERR_BUSY;
        if (vr == VK_ERROR_OUT_OF_DATE_KHR) {
            s->needs_recreate = true;
            continue;
        }
        if (vr != VK_SUCCESS && vr != VK_SUBOPTIMAL_KHR) return lnv_vk_fail_(d, vr, "vkAcquireNextImageKHR");
        if (index >= s->image_count) {
            return lnv_context_fail(d->ctx, LNV_ERR_IO, "Vulkan: vkAcquireNextImageKHR returned out-of-range index %u (>= %u)",
                                    (unsigned)index, (unsigned)s->image_count);
        }
        if (vr == VK_SUBOPTIMAL_KHR) lnv_vk_handle_suboptimal_(d, s);   /* still usable; skip per-frame thrash on IDENTITY override */
        s->acquire_next++;
        s->current = index;
        s->current_wait = sem;
        *out_texture = LNV_VK_NATIVE(&s->images[index]);
        *out_w = s->extent_w;
        *out_h = s->extent_h;
        return LNV_OK;
    }
    return LNV_ERR_BUSY;
}

static LnvResult lnv_vk_swapchain_present(void *self, LnvGpuNative n)
{
    LnvVk_ *d = lnv_vk_(self);
    LnvVkSwapchain_ *s = LNV_VK_PTR(LnvVkSwapchain_, n);
    LnvVkTexture_ *t;
    VkPresentInfoKHR pi;
    VkPresentIdKHR pid;
    VkPresentTimesInfoGOOGLE times;
    VkPresentTimeGOOGLE time;
    uint64_t id;
    VkSemaphore wait;
    LnvResult r;
    VkResult vr;
    if (s->current == UINT32_MAX) return LNV_OK;
    t = &s->images[s->current];
    r = lnv_vk_frame_enter_(d, d->recording_frame);
    if (r == LNV_OK) r = lnv_vk_alloc_cb_(d, &d->cb);
    if (r != LNV_OK) return r;
    lnv_vk_transition_(d, t, 0, 1, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, false);
    lnv_vk_flush_barriers_(d);
    wait = s->current_wait;
    s->current_wait = VK_NULL_HANDLE;
    r = lnv_vk_submit_cb_(d, d->cb, &wait, wait != VK_NULL_HANDLE ? 1u : 0u, s->present_sem[s->current]);
    d->cb = VK_NULL_HANDLE;
    if (r != LNV_OK) return r;
    LNV_VK_ZERO(pi);
    pi.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR;
    pi.waitSemaphoreCount = 1;
    pi.pWaitSemaphores = &s->present_sem[s->current];
    pi.swapchainCount = 1;
    pi.pSwapchains = &s->swapchain;
    pi.pImageIndices = &s->current;
    if (d->present_wait) {
        id = s->present_id + 1u;
        LNV_VK_ZERO(pid);
        pid.sType = VK_STRUCTURE_TYPE_PRESENT_ID_KHR;
        pid.swapchainCount = 1;
        pid.pPresentIds = &id;
        pi.pNext = &pid;
    }
    if (d->display_timing) {
        if (++s->time_id == 0u) s->time_id = 1u;
        time.presentID = s->time_id;
        time.desiredPresentTime = 0u;    /* as soon as it can */
        LNV_VK_ZERO(times);
        times.sType = VK_STRUCTURE_TYPE_PRESENT_TIMES_INFO_GOOGLE;
        times.pNext = pi.pNext;
        times.swapchainCount = 1;
        times.pTimes = &time;
        pi.pNext = &times;
    }
    vr = d->dt.vkQueuePresentKHR(d->queue, &pi);
    s->current = UINT32_MAX;
    if (vr == VK_SUCCESS || vr == VK_SUBOPTIMAL_KHR) {
        if (d->present_wait) s->present_id++;
        if (d->display_timing) lnv_gpu_unseen_given_(&s->unseen, true, s->time_id, lnv_time_now_ns());
        if (vr == VK_SUBOPTIMAL_KHR) lnv_vk_handle_suboptimal_(d, s);
        return LNV_OK;
    }
    if (vr == VK_ERROR_OUT_OF_DATE_KHR) {
        s->needs_recreate = true;
        if (d->display_timing) lnv_gpu_unseen_given_(&s->unseen, false, 0u, lnv_time_now_ns());
        return LNV_OK;
    }
    return lnv_vk_fail_(d, vr, "vkQueuePresentKHR");
}

static LnvResult lnv_vk_swapchain_set_present_feedback(void *self, LnvGpuNative n, bool enabled, uint64_t present_count)
{
    LnvVk_ *d = lnv_vk_(self);
    LnvVkSwapchain_ *s = LNV_VK_PTR(LnvVkSwapchain_, n);
    if (!d->display_timing) return enabled ? LNV_ERR_UNSUPPORTED : LNV_OK;
    if (present_count != s->unseen.presents) lnv_gpu_unseen_reset_(&s->unseen, present_count);   /* the first one of a new device */
    lnv_gpu_unseen_report_(&s->unseen, enabled);
    return LNV_OK;
}

static uint32_t lnv_vk_swapchain_poll_present_feedback(void *self, LnvGpuNative n, LnvGpuPresentFeedback *out, uint32_t capacity)
{
    LnvVk_ *d = lnv_vk_(self);
    LnvVkSwapchain_ *s = LNV_VK_PTR(LnvVkSwapchain_, n);
    if (!d->display_timing) return 0u;
    lnv_vk_swapchain_ask_(d, s);
    return lnv_gpu_unseen_take_(&s->unseen, out, capacity);
}

/* ==== GPU timing (RFC-0005) ==================================================================================== */

static void lnv_vk_timing_destroy(void *self)
{
    LnvVk_ *d = lnv_vk_(self);
    uint32_t i;
    for (i = 0; i < LNV_GPU_MAX_FRAMES_IN_FLIGHT; ++i) {
        LnvVkFrame_ *f = &d->frames[i];
        if (f->query_pool != VK_NULL_HANDLE && d->device != VK_NULL_HANDLE) {
            d->dt.vkDestroyQueryPool(d->device, f->query_pool, NULL);
        }
        f->query_pool = VK_NULL_HANDLE;
        f->timing_need_begin = false;
        f->timing_began = false;
    }
    d->timing_count = 0;
}

static LnvResult lnv_vk_timing_create(void *self, uint32_t count)
{
    LnvVk_ *d = lnv_vk_(self);
    uint32_t i;
    lnv_vk_timing_destroy(self);
    if (count == 0) return LNV_OK;
    for (i = 0; i < d->fif; ++i) {
        VkQueryPoolCreateInfo ci;
        VkResult vr;
        LNV_VK_ZERO(ci);
        ci.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO;
        ci.queryType = VK_QUERY_TYPE_TIMESTAMP;
        ci.queryCount = count;
        vr = d->dt.vkCreateQueryPool(d->device, &ci, NULL, &d->frames[i].query_pool);
        if (vr != VK_SUCCESS) {
            lnv_vk_timing_destroy(self);
            return lnv_vk_fail_(d, vr, "vkCreateQueryPool");
        }
    }
    d->timing_count = count;
    return LNV_OK;
}

static LnvResult lnv_vk_timing_begin_frame(void *self, uint64_t frame)
{
    LnvVk_ *d = lnv_vk_(self);
    LnvResult r = lnv_vk_frame_enter_(d, frame);
    LnvVkFrame_ *f;
    if (r != LNV_OK) return r;
    f = &d->frames[frame % d->fif];
    f->timing_need_begin = true;
    f->timing_began = false;
    return LNV_OK;
}

static LnvResult lnv_vk_timing_end_frame(void *self, uint64_t frame)
{
    LnvVk_ *d = lnv_vk_(self);
    LnvVkFrame_ *f = &d->frames[frame % d->fif];
    if (f->query_pool == VK_NULL_HANDLE || !f->timing_began) return LNV_OK;
    if (d->imported) {
        if (d->external_cb != VK_NULL_HANDLE && d->external_frame == frame) {
            d->dt.vkCmdWriteTimestamp(d->external_cb, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, f->query_pool, 1);
        }
        return LNV_OK;
    }
    {
        VkCommandBuffer cb = VK_NULL_HANDLE;
        LnvResult r = lnv_vk_alloc_cb_(d, &cb);
        if (r != LNV_OK) return r;
        d->dt.vkCmdWriteTimestamp(cb, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, f->query_pool, 1);
        return lnv_vk_submit_cb_(d, cb, NULL, 0, VK_NULL_HANDLE);
    }
}

static LnvResult lnv_vk_timing_read(void *self, uint64_t frame, uint64_t *out_ns, uint32_t count, bool *out_valid)
{
    LnvVk_ *d = lnv_vk_(self);
    LnvVkFrame_ *f = &d->frames[frame % d->fif];
    uint64_t raw[LNV_GPU_MAX_TIMESTAMPS];
    uint64_t mask, base;
    uint32_t i;
    VkResult vr;
    *out_valid = false;
    if (f->query_pool == VK_NULL_HANDLE || !f->timing_began || count == 0 || count > d->timing_count ||
        count > LNV_GPU_MAX_TIMESTAMPS || d->timestamp_valid_bits == 0 || d->props.limits.timestampPeriod <= 0.0f) {
        return LNV_OK;
    }
    /* Do not pass VK_QUERY_RESULT_WAIT_BIT: timing_read is only called after the frame has
     * completed, and waiting on an unwritten query (e.g., if timing_end_frame could not record
     * timestamp 1) may block indefinitely or report VK_ERROR_DEVICE_LOST. Without WAIT, an
     * unwritten query returns VK_NOT_READY and the common layer reports LNV_ERR_NOT_FOUND. */
    vr = d->dt.vkGetQueryPoolResults(d->device, f->query_pool, 0, count, (size_t)count * sizeof(uint64_t), raw, sizeof(uint64_t),
                                     VK_QUERY_RESULT_64_BIT);
    if (vr == VK_NOT_READY) return LNV_OK;
    if (vr != VK_SUCCESS) return lnv_vk_fail_(d, vr, "vkGetQueryPoolResults");
    mask = d->timestamp_valid_bits >= 64u ? UINT64_MAX : ((1ull << d->timestamp_valid_bits) - 1ull);
    base = raw[0] & mask;
    for (i = 0; i < count; ++i) {
        uint64_t delta = ((raw[i] & mask) - base) & mask;
        if (delta > (mask >> 1)) delta = 0;   /* guard against slight counter skew */
        out_ns[i] = (uint64_t)((double)delta * (double)d->props.limits.timestampPeriod + 0.5);
    }
    *out_valid = true;
    return LNV_OK;
}

/* ==== Interfaces ================================================================================================ */

static void lnv_vk_device_release(void *self);
static LnvResult lnv_vk_device_recreate(void *self, const void *import, uint64_t completed);

/* ==== What the driver has made of the pipelines (RFC-0060) =========================================================== */

static VkPipelineCache lnv_vk_pipeline_cache_new_(const LnvVk_ *d, const void *data, size_t size, VkResult *out_vr)
{
    VkPipelineCacheCreateInfo ci;
    VkPipelineCache made = VK_NULL_HANDLE;
    LNV_VK_ZERO(ci);
    ci.sType = VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO;
    ci.initialDataSize = size;
    ci.pInitialData = data;
    *out_vr = d->dt.vkCreatePipelineCache(d->device, &ci, NULL, &made);
    return *out_vr == VK_SUCCESS ? made : VK_NULL_HANDLE;
}

static void lnv_vk_pipeline_cache_key(void *self, LnvGpuPipelineCacheKey *out)
{
    const LnvVk_ *d = lnv_vk_(self);
    out->vendor_id = d->props.vendorID;
    out->device_id = d->props.deviceID;
    out->driver_version = d->props.driverVersion;
    memcpy(out->uuid, d->props.pipelineCacheUUID, sizeof(out->uuid));
}

static LnvResult lnv_vk_pipeline_cache_get(void *self, void *buf, size_t cap, size_t *out_len)
{
    const LnvVk_ *d = lnv_vk_(self);
    size_t n = buf != NULL ? cap : 0u;
    VkResult vr;
    *out_len = 0u;
    if (d->made == VK_NULL_HANDLE) return LNV_OK;
    vr = d->dt.vkGetPipelineCacheData(d->device, d->made, &n, buf);
    if (vr != VK_SUCCESS && vr != VK_INCOMPLETE) return lnv_vk_fail_(d, vr, "vkGetPipelineCacheData");
    *out_len = n;                  /* VK_INCOMPLETE: what has been written can be used all the same */
    return LNV_OK;
}

static LnvResult lnv_vk_pipeline_cache_set(void *self, const void *data, size_t size)
{
    LnvVk_ *d = lnv_vk_(self);
    VkResult vr;
    const VkPipelineCache made = lnv_vk_pipeline_cache_new_(d, data, size, &vr);
    if (vr != VK_SUCCESS) return lnv_vk_fail_(d, vr, "vkCreatePipelineCache");
    if (d->made != VK_NULL_HANDLE) d->dt.vkDestroyPipelineCache(d->device, d->made, NULL);
    d->made = made;
    return LNV_OK;
}

static const LnvGpuBackendInterface lnv_vk_iface_ = {
    sizeof(LnvGpuBackendInterface),
    LNV_GPU_BACKEND_VULKAN,
    "vulkan",
    lnv_vk_destroy,
    lnv_vk_caps,
    lnv_vk_buffer_create,
    lnv_vk_upload_buffer_create,
    lnv_vk_buffer_destroy,
    lnv_vk_upload_flush,
    lnv_vk_buffer_read,
    lnv_vk_texture_create,
    lnv_vk_texture_destroy,
    lnv_vk_sampler_create,
    lnv_vk_sampler_destroy,
    lnv_vk_shader_create,
    lnv_vk_shader_destroy,
    lnv_vk_pipeline_create,
    lnv_vk_pipeline_destroy,
    lnv_vk_set_debug_name,
    lnv_vk_execute,
    lnv_vk_end_frame,
    lnv_vk_completed_frame,
    lnv_vk_wait_frame,
    lnv_vk_swapchain_create,
    lnv_vk_swapchain_destroy,
    lnv_vk_swapchain_resize,
    lnv_vk_swapchain_acquire,
    lnv_vk_swapchain_present,
    lnv_vk_device_release,
    lnv_vk_device_recreate,
    lnv_vk_swapchain_wait,
    lnv_vk_timing_create,
    lnv_vk_timing_destroy,
    lnv_vk_timing_begin_frame,
    lnv_vk_timing_end_frame,
    lnv_vk_timing_read,
    lnv_vk_format_features,
    lnv_vk_compute_pipeline_create,
    lnv_vk_compute_pipeline_destroy,
    lnv_vk_swapchain_set_present_feedback,
    lnv_vk_swapchain_poll_present_feedback,
    lnv_vk_surface_color_spaces,
    lnv_vk_swapchain_set_color_space,
    lnv_vk_pipeline_cache_key,
    lnv_vk_pipeline_cache_get,
    lnv_vk_pipeline_cache_set,
};

/* Imported devices: the host reports completion and owns presentation. */
static const LnvGpuBackendInterface lnv_vk_iface_imported_ = {
    sizeof(LnvGpuBackendInterface),
    LNV_GPU_BACKEND_VULKAN,
    "vulkan",
    lnv_vk_destroy,
    lnv_vk_caps,
    lnv_vk_buffer_create,
    lnv_vk_upload_buffer_create,
    lnv_vk_buffer_destroy,
    lnv_vk_upload_flush,
    lnv_vk_buffer_read,
    lnv_vk_texture_create,
    lnv_vk_texture_destroy,
    lnv_vk_sampler_create,
    lnv_vk_sampler_destroy,
    lnv_vk_shader_create,
    lnv_vk_shader_destroy,
    lnv_vk_pipeline_create,
    lnv_vk_pipeline_destroy,
    lnv_vk_set_debug_name,
    lnv_vk_execute,
    lnv_vk_end_frame,
    NULL,
    NULL,
    NULL,
    NULL,
    NULL,
    NULL,
    NULL,
    lnv_vk_device_release,
    lnv_vk_device_recreate,
    NULL,   /* swapchain_wait */
    lnv_vk_timing_create,
    lnv_vk_timing_destroy,
    lnv_vk_timing_begin_frame,
    lnv_vk_timing_end_frame,
    lnv_vk_timing_read,
    lnv_vk_format_features,
    lnv_vk_compute_pipeline_create,
    lnv_vk_compute_pipeline_destroy,
    NULL,   /* swapchain_set_present_feedback */
    NULL,   /* swapchain_poll_present_feedback */
    NULL,   /* surface_color_spaces */
    NULL,   /* swapchain_set_color_space */
    lnv_vk_pipeline_cache_key,
    lnv_vk_pipeline_cache_get,
    lnv_vk_pipeline_cache_set,
};

/* ==== Instance and device creation ================================================================================= */

static VKAPI_ATTR VkBool32 VKAPI_CALL lnv_vk_debug_cb_(VkDebugUtilsMessageSeverityFlagBitsEXT severity,
                                                      VkDebugUtilsMessageTypeFlagsEXT types,
                                                      const VkDebugUtilsMessengerCallbackDataEXT *data, void *user)
{
    LnvContext *ctx = (LnvContext *)user;
    LNV_UNUSED(types);
    if (severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT) {
        LNV_LOG_ERRORF(ctx, "gpu", "Vulkan validation: %s", data->pMessage != NULL ? data->pMessage : "(no message)");
    } else {
        LNV_LOG_WARNF(ctx, "gpu", "Vulkan validation: %s", data->pMessage != NULL ? data->pMessage : "(no message)");
    }
    return VK_FALSE;
}

static bool lnv_vk_has_ext_(const VkExtensionProperties *exts, uint32_t count, const char *name)
{
    uint32_t i;
    for (i = 0; i < count; ++i) {
        if (strcmp(exts[i].extensionName, name) == 0) return true;
    }
    return false;
}

/* Two-call dynamic Vulkan enumeration helpers (G-14 / G-20): never truncate at a fixed stack
 * cap or ignore VK_INCOMPLETE. */
static LnvResult lnv_vk_enum_inst_exts_(LnvVk_ *d, PFN_vkEnumerateInstanceExtensionProperties fn, const char *layer,
                                        VkExtensionProperties **out_items, uint32_t *out_count, size_t *out_bytes)
{
    int attempt;
    *out_items = NULL;
    *out_count = 0;
    *out_bytes = 0;
    for (attempt = 0; attempt < 4; ++attempt) {
        uint32_t count = 0, got = 0;
        size_t bytes;
        VkExtensionProperties *items;
        VkResult vr = fn(layer, &count, NULL);
        if (vr != VK_SUCCESS) return lnv_vk_fail_(d, vr, "vkEnumerateInstanceExtensionProperties");
        if (count == 0) return LNV_OK;
        if (lnv_mul_overflow_size((size_t)count, sizeof(VkExtensionProperties), &bytes)) {
            return lnv_gpu_init_fail_(d->ctx, LNV_ERR_OUT_OF_MEMORY, "Vulkan: extension list too large");
        }
        items = (VkExtensionProperties *)lnv_vk_alloc_(d, bytes);
        if (items == NULL) return lnv_gpu_init_fail_(d->ctx, LNV_ERR_OUT_OF_MEMORY, "Vulkan: out of memory");
        got = count;
        vr = fn(layer, &got, items);
        if (vr == VK_SUCCESS) {
            *out_items = items;
            *out_count = got;
            *out_bytes = bytes;
            return LNV_OK;
        }
        lnv_vk_free_(d, items, bytes);
        if (vr != VK_INCOMPLETE) return lnv_vk_fail_(d, vr, "vkEnumerateInstanceExtensionProperties");
    }
    return lnv_gpu_init_fail_(d->ctx, LNV_ERR_IO, "Vulkan: vkEnumerateInstanceExtensionProperties kept returning VK_INCOMPLETE");
}

static LnvResult lnv_vk_enum_inst_layers_(LnvVk_ *d, PFN_vkEnumerateInstanceLayerProperties fn,
                                          VkLayerProperties **out_items, uint32_t *out_count, size_t *out_bytes)
{
    int attempt;
    *out_items = NULL;
    *out_count = 0;
    *out_bytes = 0;
    for (attempt = 0; attempt < 4; ++attempt) {
        uint32_t count = 0, got = 0;
        size_t bytes;
        VkLayerProperties *items;
        VkResult vr = fn(&count, NULL);
        if (vr != VK_SUCCESS) return lnv_vk_fail_(d, vr, "vkEnumerateInstanceLayerProperties");
        if (count == 0) return LNV_OK;
        if (lnv_mul_overflow_size((size_t)count, sizeof(VkLayerProperties), &bytes)) {
            return lnv_gpu_init_fail_(d->ctx, LNV_ERR_OUT_OF_MEMORY, "Vulkan: layer list too large");
        }
        items = (VkLayerProperties *)lnv_vk_alloc_(d, bytes);
        if (items == NULL) return lnv_gpu_init_fail_(d->ctx, LNV_ERR_OUT_OF_MEMORY, "Vulkan: out of memory");
        got = count;
        vr = fn(&got, items);
        if (vr == VK_SUCCESS) {
            *out_items = items;
            *out_count = got;
            *out_bytes = bytes;
            return LNV_OK;
        }
        lnv_vk_free_(d, items, bytes);
        if (vr != VK_INCOMPLETE) return lnv_vk_fail_(d, vr, "vkEnumerateInstanceLayerProperties");
    }
    return lnv_gpu_init_fail_(d->ctx, LNV_ERR_IO, "Vulkan: vkEnumerateInstanceLayerProperties kept returning VK_INCOMPLETE");
}

static LnvResult lnv_vk_enum_dev_exts_(LnvVk_ *d, VkPhysicalDevice phys, VkExtensionProperties **out_items,
                                       uint32_t *out_count, size_t *out_bytes)
{
    int attempt;
    *out_items = NULL;
    *out_count = 0;
    *out_bytes = 0;
    for (attempt = 0; attempt < 4; ++attempt) {
        uint32_t count = 0, got = 0;
        size_t bytes;
        VkExtensionProperties *items;
        VkResult vr = d->it.vkEnumerateDeviceExtensionProperties(phys, NULL, &count, NULL);
        if (vr != VK_SUCCESS) return lnv_vk_fail_(d, vr, "vkEnumerateDeviceExtensionProperties");
        if (count == 0) return LNV_OK;
        if (lnv_mul_overflow_size((size_t)count, sizeof(VkExtensionProperties), &bytes)) {
            return lnv_gpu_init_fail_(d->ctx, LNV_ERR_OUT_OF_MEMORY, "Vulkan: device extension list too large");
        }
        items = (VkExtensionProperties *)lnv_vk_alloc_(d, bytes);
        if (items == NULL) return lnv_gpu_init_fail_(d->ctx, LNV_ERR_OUT_OF_MEMORY, "Vulkan: out of memory");
        got = count;
        vr = d->it.vkEnumerateDeviceExtensionProperties(phys, NULL, &got, items);
        if (vr == VK_SUCCESS) {
            *out_items = items;
            *out_count = got;
            *out_bytes = bytes;
            return LNV_OK;
        }
        lnv_vk_free_(d, items, bytes);
        if (vr != VK_INCOMPLETE) return lnv_vk_fail_(d, vr, "vkEnumerateDeviceExtensionProperties");
    }
    return lnv_gpu_init_fail_(d->ctx, LNV_ERR_IO, "Vulkan: vkEnumerateDeviceExtensionProperties kept returning VK_INCOMPLETE");
}

static LnvResult lnv_vk_enum_phys_devs_(LnvVk_ *d, VkPhysicalDevice **out_items, uint32_t *out_count, size_t *out_bytes)
{
    int attempt;
    *out_items = NULL;
    *out_count = 0;
    *out_bytes = 0;
    for (attempt = 0; attempt < 4; ++attempt) {
        uint32_t count = 0, got = 0;
        size_t bytes;
        VkPhysicalDevice *items;
        VkResult vr = d->it.vkEnumeratePhysicalDevices(d->instance, &count, NULL);
        if (vr != VK_SUCCESS) return lnv_vk_fail_(d, vr, "vkEnumeratePhysicalDevices");
        if (count == 0) return LNV_OK;
        if (lnv_mul_overflow_size((size_t)count, sizeof(VkPhysicalDevice), &bytes)) {
            return lnv_gpu_init_fail_(d->ctx, LNV_ERR_OUT_OF_MEMORY, "Vulkan: physical device list too large");
        }
        items = (VkPhysicalDevice *)lnv_vk_alloc_(d, bytes);
        if (items == NULL) return lnv_gpu_init_fail_(d->ctx, LNV_ERR_OUT_OF_MEMORY, "Vulkan: out of memory");
        got = count;
        vr = d->it.vkEnumeratePhysicalDevices(d->instance, &got, items);
        if (vr == VK_SUCCESS) {
            *out_items = items;
            *out_count = got;
            *out_bytes = bytes;
            return LNV_OK;
        }
        lnv_vk_free_(d, items, bytes);
        if (vr != VK_INCOMPLETE) return lnv_vk_fail_(d, vr, "vkEnumeratePhysicalDevices");
    }
    return lnv_gpu_init_fail_(d->ctx, LNV_ERR_IO, "Vulkan: vkEnumeratePhysicalDevices kept returning VK_INCOMPLETE");
}

#if defined(__ANDROID__)
/* Qualcomm's drivers read what they have to do for this very program as soon as either API comes into them, and guard that by nothing: a
 * program has ended there when the system's own drawing thread began with EGL while this one began with Vulkan (KI-2288). Android lets one
 * thread at a time into eglInitialize, and the second one finds it done. So after this nobody else is in there. */
static void lnv_vk_egl_first_(void)
{
    typedef void *(*GetDisplay)(void *);
    typedef unsigned (*Initialize)(void *, int32_t *, int32_t *);
    void *lib = dlopen("libEGL.so", RTLD_NOW | RTLD_LOCAL);          /* it stays: the system has it as well */
    GetDisplay get = NULL;
    Initialize init = NULL;
    void *sym;
    if (lib == NULL) return;
    sym = dlsym(lib, "eglGetDisplay");
    memcpy(&get, &sym, sizeof(get));
    sym = dlsym(lib, "eglInitialize");
    memcpy(&init, &sym, sizeof(init));
    if (get != NULL && init != NULL) (void)init(get(NULL), NULL, NULL);      /* nobody ends it, as the system does not either */
}
#endif

static LnvResult lnv_vk_create_instance_(LnvVk_ *d, const LnvGpuDeviceDesc *desc)
{
    PFN_vkCreateInstance create_instance = (PFN_vkCreateInstance)d->gipa(VK_NULL_HANDLE, "vkCreateInstance");
    PFN_vkEnumerateInstanceVersion enum_version =
        (PFN_vkEnumerateInstanceVersion)d->gipa(VK_NULL_HANDLE, "vkEnumerateInstanceVersion");
    PFN_vkEnumerateInstanceExtensionProperties enum_exts =
        (PFN_vkEnumerateInstanceExtensionProperties)d->gipa(VK_NULL_HANDLE, "vkEnumerateInstanceExtensionProperties");
    PFN_vkEnumerateInstanceLayerProperties enum_layers =
        (PFN_vkEnumerateInstanceLayerProperties)d->gipa(VK_NULL_HANDLE, "vkEnumerateInstanceLayerProperties");
    VkExtensionProperties *exts = NULL, *layer_exts = NULL;
    VkLayerProperties *layers = NULL;
    uint32_t n_exts = 0, n_layer_exts = 0, n_layers = 0, loader_version = VK_API_VERSION_1_0, i;
    size_t exts_bytes = 0, layer_exts_bytes = 0, layers_bytes = 0;
    const char *enabled[8];
    const char *layer_names[1];
    uint32_t n_enabled = 0, n_enabled_layers = 0;
    bool validation = false, debug_utils;
    VkApplicationInfo app;
    VkInstanceCreateInfo ci;
    VkValidationFeaturesEXT vf;
    VkValidationFeatureEnableEXT vf_enable[1];
    VkDebugUtilsMessengerCreateInfoEXT mi;
    VkResult vr;
    if (create_instance == NULL || enum_exts == NULL) {
        return lnv_gpu_init_fail_(d->ctx, LNV_ERR_UNSUPPORTED, "Vulkan: the loader lacks vkCreateInstance");
    }
    if (enum_version != NULL) (void)enum_version(&loader_version);
    if (loader_version < VK_API_VERSION_1_1) {
        return lnv_gpu_init_fail_(d->ctx, LNV_ERR_UNSUPPORTED, "Vulkan: the loader supports only Vulkan 1.0; 1.1 is required");
    }
    if (lnv_vk_enum_inst_exts_(d, enum_exts, NULL, &exts, &n_exts, &exts_bytes) != LNV_OK) {
        n_exts = 0;
    }
    debug_utils = lnv_vk_has_ext_(exts, n_exts, VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
    if (lnv_vk_has_ext_(exts, n_exts, VK_KHR_SURFACE_EXTENSION_NAME)) {
        enabled[n_enabled++] = VK_KHR_SURFACE_EXTENSION_NAME;
#if defined(VK_USE_PLATFORM_WIN32_KHR)
        if (lnv_vk_has_ext_(exts, n_exts, VK_KHR_WIN32_SURFACE_EXTENSION_NAME)) enabled[n_enabled++] = VK_KHR_WIN32_SURFACE_EXTENSION_NAME;
#endif
#if defined(VK_USE_PLATFORM_ANDROID_KHR)
        if (lnv_vk_has_ext_(exts, n_exts, VK_KHR_ANDROID_SURFACE_EXTENSION_NAME)) enabled[n_enabled++] = VK_KHR_ANDROID_SURFACE_EXTENSION_NAME;
#endif
#if defined(VK_USE_PLATFORM_XLIB_KHR)
        if (lnv_vk_has_ext_(exts, n_exts, VK_KHR_XLIB_SURFACE_EXTENSION_NAME)) enabled[n_enabled++] = VK_KHR_XLIB_SURFACE_EXTENSION_NAME;
#endif
#if defined(VK_USE_PLATFORM_WAYLAND_KHR)
        if (lnv_vk_has_ext_(exts, n_exts, VK_KHR_WAYLAND_SURFACE_EXTENSION_NAME)) enabled[n_enabled++] = VK_KHR_WAYLAND_SURFACE_EXTENSION_NAME;
#endif
        /* Surfaces then also list the pairs with colour spaces other than sRGB (RFC-0055). */
        d->surface_color_spaces = lnv_vk_has_ext_(exts, n_exts, VK_EXT_SWAPCHAIN_COLOR_SPACE_EXTENSION_NAME);
        if (d->surface_color_spaces) enabled[n_enabled++] = VK_EXT_SWAPCHAIN_COLOR_SPACE_EXTENSION_NAME;
    }
    lnv_vk_free_(d, exts, exts_bytes);
    if (debug_utils) enabled[n_enabled++] = VK_EXT_DEBUG_UTILS_EXTENSION_NAME;
    LNV_VK_ZERO(ci);
    if (desc->flags & LNV_GPU_DEVICE_DEBUG) {
        if (enum_layers != NULL) {
            if (lnv_vk_enum_inst_layers_(d, enum_layers, &layers, &n_layers, &layers_bytes) == LNV_OK) {
                for (i = 0; i < n_layers; ++i) {
                    if (strcmp(layers[i].layerName, "VK_LAYER_KHRONOS_validation") == 0) validation = true;
                }
                lnv_vk_free_(d, layers, layers_bytes);
            }
        }
        if (!validation) {
            LNV_LOG_WARNF(d->ctx, "gpu", "the Vulkan validation layer (VK_LAYER_KHRONOS_validation) is not installed; "
                                         "continuing without it");
        } else {
            layer_names[n_enabled_layers++] = "VK_LAYER_KHRONOS_validation";
            if (lnv_vk_enum_inst_exts_(d, enum_exts, "VK_LAYER_KHRONOS_validation", &layer_exts, &n_layer_exts,
                                       &layer_exts_bytes) == LNV_OK) {
                /* Synchronization validation too (T1-GPU-03 acceptance). */
                if (lnv_vk_has_ext_(layer_exts, n_layer_exts, VK_EXT_VALIDATION_FEATURES_EXTENSION_NAME)) {
                    enabled[n_enabled++] = VK_EXT_VALIDATION_FEATURES_EXTENSION_NAME;
                    vf_enable[0] = VK_VALIDATION_FEATURE_ENABLE_SYNCHRONIZATION_VALIDATION_EXT;
                    LNV_VK_ZERO(vf);
                    vf.sType = VK_STRUCTURE_TYPE_VALIDATION_FEATURES_EXT;
                    vf.enabledValidationFeatureCount = 1;
                    vf.pEnabledValidationFeatures = vf_enable;
                    ci.pNext = &vf;
                }
                lnv_vk_free_(d, layer_exts, layer_exts_bytes);
            }
        }
    }
    LNV_VK_ZERO(app);
    app.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    app.pApplicationName = "Lunivect";
    app.pEngineName = "Lunivect";
    app.apiVersion = loader_version >= VK_API_VERSION_1_3 ? VK_API_VERSION_1_3 : VK_API_VERSION_1_1;
    ci.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    ci.pApplicationInfo = &app;
    ci.enabledExtensionCount = n_enabled;
    ci.ppEnabledExtensionNames = enabled;
    ci.enabledLayerCount = n_enabled_layers;
    ci.ppEnabledLayerNames = layer_names;
    vr = create_instance(&ci, NULL, &d->instance);
    if (vr != VK_SUCCESS) {
        d->instance = VK_NULL_HANDLE;
        return lnv_vk_fail_(d, vr, "vkCreateInstance");
    }
    d->api_version = app.apiVersion;
    d->instance_api_version = app.apiVersion;
    lnv_volk_load_tables(d->gipa, d->instance, VK_NULL_HANDLE, &d->it, NULL);
    d->debug_names = debug_utils;
    if (validation && debug_utils && d->it.vkCreateDebugUtilsMessengerEXT != NULL) {
        LNV_VK_ZERO(mi);
        mi.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT;
        mi.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
        mi.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT;
        mi.pfnUserCallback = lnv_vk_debug_cb_;
        mi.pUserData = d->ctx;
        vr = d->it.vkCreateDebugUtilsMessengerEXT(d->instance, &mi, NULL, &d->messenger);
        if (vr != VK_SUCCESS) d->messenger = VK_NULL_HANDLE;
    }
    return LNV_OK;
}

typedef struct LnvVkCandidate_ {
    VkPhysicalDevice phys;
    VkPhysicalDeviceProperties props;
    uint32_t queue_family;
    bool dynamic_rendering_ext;   /* needs VK_KHR_dynamic_rendering (device below 1.3) */
    int score;
} LnvVkCandidate_;

/* Fill `c` and return NULL if `phys` can run Lunivect; otherwise the requirement it misses. */
static const char *lnv_vk_check_device_(LnvVk_ *d, VkPhysicalDevice phys, LnvVkCandidate_ *c)
{
    VkQueueFamilyProperties *qf = NULL;
    VkExtensionProperties *exts = NULL;
    uint32_t nq = 0, ne = 0, i;
    size_t qf_bytes = 0, exts_bytes = 0;
    VkPhysicalDeviceFeatures2 f2;
    VkPhysicalDeviceVulkan13Features f13;
    VkPhysicalDeviceDynamicRenderingFeaturesKHR fdr;
    bool has_dr_ext;
    memset(c, 0, sizeof(*c));
    c->phys = phys;
    d->it.vkGetPhysicalDeviceProperties(phys, &c->props);
    if (c->props.apiVersion < VK_API_VERSION_1_1) return "Vulkan 1.0 only, 1.1 is required";
    d->it.vkGetPhysicalDeviceQueueFamilyProperties(phys, &nq, NULL);
    if (nq > 0) {
        if (lnv_mul_overflow_size((size_t)nq, sizeof(VkQueueFamilyProperties), &qf_bytes)) {
            return "queue family list too large";
        }
        qf = (VkQueueFamilyProperties *)lnv_vk_alloc_(d, qf_bytes);
        if (qf == NULL) return "out of memory enumerating queue families";
        d->it.vkGetPhysicalDeviceQueueFamilyProperties(phys, &nq, qf);
    }
    c->queue_family = UINT32_MAX;
    for (i = 0; i < nq; ++i) {
        if ((qf[i].queueFlags & (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT)) ==
            (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT)) {
            c->queue_family = i;
            break;
        }
    }
    if (c->queue_family == UINT32_MAX) {
        for (i = 0; i < nq; ++i) {
            if (qf[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) {
                c->queue_family = i;
                break;
            }
        }
    }
    lnv_vk_free_(d, qf, qf_bytes);
    if (c->queue_family == UINT32_MAX) return "no graphics queue";
    if (c->props.limits.maxUniformBufferRange < LNV_GPU_MAX_UNIFORM_SIZE) return "uniform buffers smaller than 64 KiB";
    LNV_VK_ZERO(f2);
    f2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
    if (c->props.apiVersion >= VK_API_VERSION_1_3 && d->api_version >= VK_API_VERSION_1_3) {
        LNV_VK_ZERO(f13);
        f13.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES;
        f2.pNext = &f13;
        d->it.vkGetPhysicalDeviceFeatures2(phys, &f2);
        return f13.dynamicRendering == VK_TRUE ? NULL : "dynamicRendering feature off";
    }
    if (lnv_vk_enum_dev_exts_(d, phys, &exts, &ne, &exts_bytes) != LNV_OK) {
        return "could not enumerate device extensions";
    }
    has_dr_ext = lnv_vk_has_ext_(exts, ne, VK_KHR_DYNAMIC_RENDERING_EXTENSION_NAME);
    lnv_vk_free_(d, exts, exts_bytes);
    if (!has_dr_ext) {
        return "below Vulkan 1.3 and without VK_KHR_dynamic_rendering";
    }
    LNV_VK_ZERO(fdr);
    fdr.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_FEATURES_KHR;
    f2.pNext = &fdr;
    d->it.vkGetPhysicalDeviceFeatures2(phys, &f2);
    c->dynamic_rendering_ext = true;
    return fdr.dynamicRendering == VK_TRUE ? NULL : "dynamicRendering feature off";
}

static LnvResult lnv_vk_pick_device_(LnvVk_ *d, const LnvGpuDeviceDesc *desc, LnvVkCandidate_ *out)
{
    VkPhysicalDevice *phys = NULL;
    uint32_t n = 0, i;
    size_t phys_bytes = 0;
    bool found = false;
    char rejected[512];   /* why each unusable device was skipped, for the error message */
    size_t used = 0;
    LnvResult er = lnv_vk_enum_phys_devs_(d, &phys, &n, &phys_bytes);
    if (er != LNV_OK) return er;
    if (n == 0) {
        lnv_vk_free_(d, phys, phys_bytes);
        return lnv_gpu_init_fail_(d->ctx, LNV_ERR_UNSUPPORTED, "Vulkan: the loader reports no physical device (no driver)");
    }
    rejected[0] = '\0';
    for (i = 0; i < n; ++i) {
        LnvVkCandidate_ c;
        bool cpu;
        const char *missing = lnv_vk_check_device_(d, phys[i], &c);
        if (missing == NULL && d->apply_android_auto_blacklist) {
            const char *bl = lnv_gpu_android_vk_blacklist_reason_(c.props.vendorID, c.props.deviceName,
                                                                  c.props.driverVersion);
            if (bl != NULL) {
                LNV_LOG_WARNF(d->ctx, "gpu",
                              "Android AUTO skipping Vulkan device '%s' (vendor=0x%x, driver=0x%x): %s",
                              c.props.deviceName, (unsigned)c.props.vendorID,
                              (unsigned)c.props.driverVersion, bl);
                missing = bl;
            }
        }
        if (missing == NULL) {
            cpu = c.props.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU;
            if ((desc->flags & LNV_GPU_DEVICE_SOFTWARE) && !cpu) missing = "hardware, LNV_GPU_DEVICE_SOFTWARE asks for software";
            if ((desc->flags & LNV_GPU_DEVICE_REQUIRE_HARDWARE) && cpu) missing = "software, LNV_GPU_DEVICE_REQUIRE_HARDWARE";
        }
        if (missing != NULL) {
            if (used < sizeof(rejected)) {
                int w = snprintf(rejected + used, sizeof(rejected) - used, "; '%.64s' (Vulkan %u.%u): %s", c.props.deviceName,
                                 (unsigned)VK_API_VERSION_MAJOR(c.props.apiVersion),
                                 (unsigned)VK_API_VERSION_MINOR(c.props.apiVersion), missing);
                if (w > 0) used += (size_t)w;
            }
            continue;
        }
        switch (c.props.deviceType) {
        case VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU: c.score = (desc->flags & LNV_GPU_DEVICE_PREFER_LOW_POWER) ? 3 : 4; break;
        case VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU: c.score = (desc->flags & LNV_GPU_DEVICE_PREFER_LOW_POWER) ? 4 : 3; break;
        case VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU: c.score = 2; break;
        case VK_PHYSICAL_DEVICE_TYPE_CPU: c.score = 0; break;
        default: c.score = 1; break;
        }
        if (!found || c.score > out->score) {
            *out = c;
            found = true;
        }
    }
    lnv_vk_free_(d, phys, phys_bytes);
    if (!found) {
        return lnv_gpu_init_fail_(d->ctx, LNV_ERR_UNSUPPORTED, "%s%s",
                                (desc->flags & LNV_GPU_DEVICE_SOFTWARE)
                                    ? "Vulkan: no software device (lavapipe) with Vulkan 1.1 and dynamic rendering"
                                    : "Vulkan: no device with Vulkan 1.1, dynamic rendering and 64 KiB uniform buffers",
                                rejected);
    }
    if (out->props.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU && !(desc->flags & LNV_GPU_DEVICE_SOFTWARE)) {
        LNV_LOG_WARNF(d->ctx, "gpu", "no usable Vulkan hardware device; using '%s', a software rasterizer", out->props.deviceName);
    }
    return LNV_OK;
}

static LnvResult lnv_vk_create_device_(LnvVk_ *d, const LnvVkCandidate_ *c)
{
    VkExtensionProperties *exts = NULL;
    uint32_t ne = 0;
    size_t exts_bytes = 0;
    const char *enabled[13];
    uint32_t n_enabled = 0;
    float priority = 1.0f;
    VkDeviceQueueCreateInfo qi;
    VkPhysicalDeviceFeatures2 have, want;
    VkPhysicalDeviceVulkan13Features f13;
    VkPhysicalDeviceDynamicRenderingFeaturesKHR fdr;
    VkPhysicalDevicePresentIdFeaturesKHR fpid, fpid_have;
    VkPhysicalDevicePresentWaitFeaturesKHR fpw, fpw_have;
#if LNV_VK_HAS_ANDROID_AHB
    VkPhysicalDeviceSamplerYcbcrConversionFeatures fyc;
#endif
    VkDeviceCreateInfo ci;
    bool core13 = !c->dynamic_rendering_ext;
    void **tail;
    VkResult vr;
    LnvResult er = lnv_vk_enum_dev_exts_(d, c->phys, &exts, &ne, &exts_bytes);
    if (er != LNV_OK) return er;
    d->swapchain_ext = lnv_vk_has_ext_(exts, ne, VK_KHR_SWAPCHAIN_EXTENSION_NAME);
    if (d->swapchain_ext) enabled[n_enabled++] = VK_KHR_SWAPCHAIN_EXTENSION_NAME;
    if (c->dynamic_rendering_ext) {
        enabled[n_enabled++] = VK_KHR_DYNAMIC_RENDERING_EXTENSION_NAME;
        if (lnv_vk_has_ext_(exts, ne, VK_KHR_DEPTH_STENCIL_RESOLVE_EXTENSION_NAME)) enabled[n_enabled++] = VK_KHR_DEPTH_STENCIL_RESOLVE_EXTENSION_NAME;
        if (lnv_vk_has_ext_(exts, ne, VK_KHR_CREATE_RENDERPASS_2_EXTENSION_NAME)) enabled[n_enabled++] = VK_KHR_CREATE_RENDERPASS_2_EXTENSION_NAME;
    }
    /* present wait (optional): VK_KHR_present_id + VK_KHR_present_wait */
    LNV_VK_ZERO(have);
    have.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
    LNV_VK_ZERO(fpid_have);
    fpid_have.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_ID_FEATURES_KHR;
    LNV_VK_ZERO(fpw_have);
    fpw_have.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_WAIT_FEATURES_KHR;
    have.pNext = &fpid_have;
    fpid_have.pNext = &fpw_have;
#if LNV_VK_HAS_ANDROID_AHB
    LNV_VK_ZERO(fyc);
    fyc.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SAMPLER_YCBCR_CONVERSION_FEATURES;
    fpw_have.pNext = &fyc;
#endif
    d->it.vkGetPhysicalDeviceFeatures2(c->phys, &have);
    d->present_wait = d->swapchain_ext && lnv_vk_has_ext_(exts, ne, VK_KHR_PRESENT_ID_EXTENSION_NAME) &&
                      lnv_vk_has_ext_(exts, ne, VK_KHR_PRESENT_WAIT_EXTENSION_NAME) && fpid_have.presentId && fpw_have.presentWait;
#if defined(LNV_PLATFORM_ANDROID)
    /* Only there its times are known to be of the clock of lnv_time_now_ns. There the way to the display takes two refreshes at least, so that
     * to wait for the last present to be seen, as present_wait does, would leave out every second one. */
    d->display_timing = d->swapchain_ext && lnv_vk_has_ext_(exts, ne, VK_GOOGLE_DISPLAY_TIMING_EXTENSION_NAME);
    if (d->display_timing) d->present_wait = false;
#endif
    if (d->display_timing) enabled[n_enabled++] = VK_GOOGLE_DISPLAY_TIMING_EXTENSION_NAME;
    if (d->present_wait) {
        enabled[n_enabled++] = VK_KHR_PRESENT_ID_EXTENSION_NAME;
        enabled[n_enabled++] = VK_KHR_PRESENT_WAIT_EXTENSION_NAME;
    }
#if LNV_VK_HAS_ANDROID_AHB
    if (android_get_device_api_level() >= 28 &&
        lnv_vk_has_ext_(exts, ne, VK_ANDROID_EXTERNAL_MEMORY_ANDROID_HARDWARE_BUFFER_EXTENSION_NAME)) {
        enabled[n_enabled++] = VK_ANDROID_EXTERNAL_MEMORY_ANDROID_HARDWARE_BUFFER_EXTENSION_NAME;
        if (lnv_vk_has_ext_(exts, ne, VK_EXT_QUEUE_FAMILY_FOREIGN_EXTENSION_NAME)) {
            enabled[n_enabled++] = VK_EXT_QUEUE_FAMILY_FOREIGN_EXTENSION_NAME;
            d->foreign_ext = true;
        }
        d->ahb_ext = true;
        d->ycbcr = fyc.samplerYcbcrConversion == VK_TRUE;
    }
#endif
    lnv_vk_free_(d, exts, exts_bytes);
    d->anisotropy = have.features.samplerAnisotropy == VK_TRUE;
    d->independent_blend = have.features.independentBlend == VK_TRUE;
    d->depth_bias_clamp = have.features.depthBiasClamp == VK_TRUE;
    d->cube_array = have.features.imageCubeArray == VK_TRUE;
    d->draw_indirect_first_instance = have.features.drawIndirectFirstInstance == VK_TRUE;
    d->storage_image_write_no_fmt = have.features.shaderStorageImageWriteWithoutFormat == VK_TRUE;

    LNV_VK_ZERO(want);
    want.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
    want.features.samplerAnisotropy = have.features.samplerAnisotropy;
    want.features.independentBlend = have.features.independentBlend;
    want.features.depthBiasClamp = have.features.depthBiasClamp;
    want.features.imageCubeArray = have.features.imageCubeArray;
    want.features.drawIndirectFirstInstance = have.features.drawIndirectFirstInstance;
    want.features.shaderStorageImageWriteWithoutFormat = have.features.shaderStorageImageWriteWithoutFormat;
    tail = &want.pNext;
    if (core13) {
        LNV_VK_ZERO(f13);
        f13.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES;
        f13.dynamicRendering = VK_TRUE;
        *tail = &f13;
        tail = &f13.pNext;
    } else {
        LNV_VK_ZERO(fdr);
        fdr.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_FEATURES_KHR;
        fdr.dynamicRendering = VK_TRUE;
        *tail = &fdr;
        tail = &fdr.pNext;
    }
    if (d->present_wait) {
        LNV_VK_ZERO(fpid);
        fpid.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_ID_FEATURES_KHR;
        fpid.presentId = VK_TRUE;
        LNV_VK_ZERO(fpw);
        fpw.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_WAIT_FEATURES_KHR;
        fpw.presentWait = VK_TRUE;
        *tail = &fpid;
        fpid.pNext = &fpw;
        tail = &fpw.pNext;
    }
#if LNV_VK_HAS_ANDROID_AHB
    if (d->ycbcr) {
        fyc.pNext = NULL;
        *tail = &fyc;
    }
#else
    LNV_UNUSED(tail);
#endif
    LNV_VK_ZERO(qi);
    qi.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
    qi.queueFamilyIndex = c->queue_family;
    qi.queueCount = 1;
    qi.pQueuePriorities = &priority;
    LNV_VK_ZERO(ci);
    ci.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    ci.pNext = &want;
    ci.queueCreateInfoCount = 1;
    ci.pQueueCreateInfos = &qi;
    ci.enabledExtensionCount = n_enabled;
    ci.ppEnabledExtensionNames = enabled;
    vr = d->it.vkCreateDevice(c->phys, &ci, NULL, &d->device);
    if (vr != VK_SUCCESS) {
        d->device = VK_NULL_HANDLE;
        return lnv_vk_fail_(d, vr, "vkCreateDevice");
    }
    d->phys = c->phys;
    d->queue_family = c->queue_family;
    if (c->props.apiVersion < d->api_version) d->api_version = c->props.apiVersion;
    if (d->api_version > VK_API_VERSION_1_3) d->api_version = VK_API_VERSION_1_3;
    lnv_volk_load_tables(d->gipa, d->instance, d->device, NULL, &d->dt);
    d->dt.vkGetDeviceQueue(d->device, c->queue_family, 0, &d->queue);
    return LNV_OK;
}

static void lnv_vk_driver_version_(const VkPhysicalDeviceProperties *p, char *out, size_t size)
{
    uint32_t v = p->driverVersion;
    if (p->vendorID == 0x10DEu) {   /* NVIDIA packs 10.8.8.6 bits */
        (void)snprintf(out, size, "%u.%u.%u.%u", (unsigned)((v >> 22) & 0x3FFu), (unsigned)((v >> 14) & 0xFFu),
                       (unsigned)((v >> 6) & 0xFFu), (unsigned)(v & 0x3Fu));
    } else {
        (void)snprintf(out, size, "%u.%u.%u", (unsigned)VK_API_VERSION_MAJOR(v), (unsigned)VK_API_VERSION_MINOR(v),
                       (unsigned)VK_API_VERSION_PATCH(v));
    }
}

/* Caps, VMA, frame slots: common to created and imported devices. */
static LnvResult lnv_vk_finish_init_(LnvVk_ *d)
{
    VkPhysicalDeviceMemoryProperties mp;
    VmaVulkanFunctions vf;
    VmaAllocatorCreateInfo ai;
    LnvGpuCaps *c = &d->caps;
    VkSampleCountFlags samples;
    uint32_t i;
    VkResult vr;
    d->it.vkGetPhysicalDeviceProperties(d->phys, &d->props);
    d->it.vkGetPhysicalDeviceMemoryProperties(d->phys, &mp);
    if (d->props.limits.minUniformBufferOffsetAlignment > 256u) {
        return lnv_gpu_init_fail_(d->ctx, LNV_ERR_UNSUPPORTED, "Vulkan: uniform buffer offset alignment %llu exceeds 256",
                                (unsigned long long)d->props.limits.minUniformBufferOffsetAlignment);
    }
    if (d->api_version >= VK_API_VERSION_1_3 && d->dt.vkCmdBeginRendering != NULL) {
        d->begin_rendering = d->dt.vkCmdBeginRendering;
        d->end_rendering = d->dt.vkCmdEndRendering;
    } else {
        d->begin_rendering = d->dt.vkCmdBeginRenderingKHR;
        d->end_rendering = d->dt.vkCmdEndRenderingKHR;
    }
    if (d->begin_rendering == NULL || d->end_rendering == NULL) {
        return lnv_gpu_init_fail_(d->ctx, LNV_ERR_UNSUPPORTED, "Vulkan: dynamic rendering commands are not available");
    }
    if (d->debug_names && d->it.vkSetDebugUtilsObjectNameEXT == NULL) d->debug_names = false;
    d->made = lnv_vk_pipeline_cache_new_(d, NULL, 0u, &vr);      /* without one each pipeline is made from the start, as ever */

    LNV_VK_ZERO(vf);
    vf.vkGetInstanceProcAddr = d->gipa;
    vf.vkGetDeviceProcAddr = d->it.vkGetDeviceProcAddr;
    LNV_VK_ZERO(ai);
    ai.physicalDevice = d->phys;
    ai.device = d->device;
    ai.instance = d->instance;
    ai.vulkanApiVersion = d->api_version;
    ai.pVulkanFunctions = &vf;
    vr = vmaCreateAllocator(&ai, &d->vma);
    if (vr != VK_SUCCESS) {
        d->vma = NULL;
        return lnv_vk_fail_(d, vr, "vmaCreateAllocator");
    }

    memset(c, 0, sizeof(*c));
    c->size = (uint32_t)sizeof(*c);
    c->backend = LNV_GPU_BACKEND_VULKAN;
    c->vendor_id = d->props.vendorID;
    c->device_id = d->props.deviceID;
    {   /* bounded copy: deviceName holds up to 255 characters, caps.device_name 127 */
        const char *end = (const char *)memchr(d->props.deviceName, '\0', sizeof(d->props.deviceName));
        size_t len = end != NULL ? (size_t)(end - d->props.deviceName) : sizeof(d->props.deviceName);
        if (len >= sizeof(c->device_name)) len = sizeof(c->device_name) - 1u;
        memcpy(c->device_name, d->props.deviceName, len);
        c->device_name[len] = '\0';
    }
    lnv_vk_driver_version_(&d->props, c->driver_version, sizeof(c->driver_version));
    c->shader_format = LNV_GPU_SHADER_SPIRV;
    c->max_texture_2d = d->props.limits.maxImageDimension2D < LNV_GPU_TEXTURE_SIZE_LIMIT ? d->props.limits.maxImageDimension2D
                                                                                         : LNV_GPU_TEXTURE_SIZE_LIMIT;
    c->max_texture_array_layers = d->props.limits.maxImageArrayLayers;
    samples = d->props.limits.framebufferColorSampleCounts & d->props.limits.framebufferDepthSampleCounts;
    c->max_msaa_samples = 1;
    for (i = 1; i <= 64u; i <<= 1) {
        if (samples & i) c->max_msaa_samples = i;
    }
    c->uniform_offset_alignment = (uint32_t)d->props.limits.minUniformBufferOffsetAlignment;
    if (c->uniform_offset_alignment == 0) c->uniform_offset_alignment = 1;
    c->present_modes = 1u << LNV_GPU_PRESENT_FIFO;
    if (d->swapchain_ext) {
        /* Availability depends on the surface; an unavailable mode falls back to FIFO (logged). */
        c->present_modes |= (1u << LNV_GPU_PRESENT_MAILBOX) | (1u << LNV_GPU_PRESENT_IMMEDIATE);
    }
    c->software = d->props.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU;
    {
        VkQueueFamilyProperties qf[32];
        uint32_t nq = 32;
        d->it.vkGetPhysicalDeviceQueueFamilyProperties(d->phys, &nq, qf);
        d->timestamp_valid_bits = d->queue_family < nq ? qf[d->queue_family].timestampValidBits : 0u;
        d->queue_supports_compute = d->queue_family < nq && (qf[d->queue_family].queueFlags & VK_QUEUE_COMPUTE_BIT) != 0u;
    }
    c->timestamp_queries = (d->props.limits.timestampComputeAndGraphics == VK_TRUE) && (d->timestamp_valid_bits != 0) &&
                           (d->props.limits.timestampPeriod > 0.0f);
    {
        VkPhysicalDeviceFeatures f;
        d->it.vkGetPhysicalDeviceFeatures(d->phys, &f);
        c->bc_compression = f.textureCompressionBC == VK_TRUE;
        c->astc_compression = f.textureCompressionASTC_LDR == VK_TRUE;
        c->features = LNV_GPU_FEATURE_DRAW_BASE_VERTEX | LNV_GPU_FEATURE_DEPTH_CLIP_ZERO_TO_ONE |
                      LNV_GPU_FEATURE_TEXTURE_2D_ARRAY_RENDER_TARGET | LNV_GPU_FEATURE_MSAA_RESOLVE;
        if (f.independentBlend == VK_TRUE) c->features |= LNV_GPU_FEATURE_INDEPENDENT_BLEND;
        if (d->cube_array) c->features |= LNV_GPU_FEATURE_TEXTURE_CUBE_ARRAY;
        if (d->swapchain_ext && d->surface_color_spaces) {   /* what a window has depends on its surface, too */
            c->features |= LNV_GPU_FEAT_WIDE_SWAPCHAIN;
            c->hdr_output = true;
        }
#if defined(LNV_PLATFORM_LINUX)
        if (d->swapchain_ext) {
            /* Device exists before any window; swapchain_create checks surface supportedCompositeAlpha / depth. */
            c->features |= LNV_GPU_FEAT_TRANSPARENT_SWAPCHAIN;
        }
#endif
        if (d->depth_bias_clamp) c->features |= LNV_GPU_FEATURE_DEPTH_BIAS_CLAMP;
        if (d->queue_supports_compute) c->features |= LNV_GPU_FEATURE_COMPUTE;
        if (d->draw_indirect_first_instance) c->features |= LNV_GPU_FEATURE_INDIRECT_DRAW;
        if (f.samplerAnisotropy == VK_TRUE && d->props.limits.maxSamplerAnisotropy >= 2.0f) {
            uint32_t ma = (uint32_t)d->props.limits.maxSamplerAnisotropy;
            if (ma > 16u) ma = 16u;
            if (ma < 1u) ma = 1u;
            c->features |= LNV_GPU_FEATURE_ANISOTROPY;
            c->max_anisotropy = ma;
        } else {
            c->max_anisotropy = 1u;
        }
    }
    c->storage_offset_alignment = (uint32_t)d->props.limits.minStorageBufferOffsetAlignment;
    if (c->storage_offset_alignment == 0u) c->storage_offset_alignment = 1u;
    c->max_storage_buffers_per_stage = d->props.limits.maxPerStageDescriptorStorageBuffers < LNV_GPU_MAX_STORAGE_SLOTS
                                           ? d->props.limits.maxPerStageDescriptorStorageBuffers
                                           : LNV_GPU_MAX_STORAGE_SLOTS;
    c->max_storage_textures_per_stage = d->props.limits.maxPerStageDescriptorStorageImages < LNV_GPU_MAX_STORAGE_SLOTS
                                            ? d->props.limits.maxPerStageDescriptorStorageImages
                                            : LNV_GPU_MAX_STORAGE_SLOTS;
    if (c->max_storage_buffers_per_stage > 0u) {
        c->features |= LNV_GPU_FEATURE_STORAGE_BUFFERS | LNV_GPU_FEATURE_VERTEX_STORAGE_BUFFERS;
    }
    if (d->storage_image_write_no_fmt && c->max_storage_textures_per_stage > 0u) {
        c->features |= LNV_GPU_FEATURE_STORAGE_TEXTURES;
    }
    if (d->queue_supports_compute) {
        c->max_compute_workgroup_size[0] = d->props.limits.maxComputeWorkGroupSize[0];
        c->max_compute_workgroup_size[1] = d->props.limits.maxComputeWorkGroupSize[1];
        c->max_compute_workgroup_size[2] = d->props.limits.maxComputeWorkGroupSize[2];
        c->max_compute_workgroup_invocations = d->props.limits.maxComputeWorkGroupInvocations;
        c->max_compute_workgroups[0] = d->props.limits.maxComputeWorkGroupCount[0];
        c->max_compute_workgroups[1] = d->props.limits.maxComputeWorkGroupCount[1];
        c->max_compute_workgroups[2] = d->props.limits.maxComputeWorkGroupCount[2];
    }
    c->max_uniform_block_size = d->props.limits.maxUniformBufferRange < LNV_GPU_MAX_UNIFORM_SIZE
                                    ? d->props.limits.maxUniformBufferRange
                                    : LNV_GPU_MAX_UNIFORM_SIZE;
    c->max_uniform_blocks_per_stage = d->props.limits.maxPerStageDescriptorUniformBuffers < LNV_GPU_MAX_UNIFORM_SLOTS
                                          ? d->props.limits.maxPerStageDescriptorUniformBuffers
                                          : LNV_GPU_MAX_UNIFORM_SLOTS;
    c->max_sampled_textures_per_stage = d->props.limits.maxPerStageDescriptorSampledImages < LNV_GPU_MAX_TEXTURE_SLOTS
                                            ? d->props.limits.maxPerStageDescriptorSampledImages
                                            : LNV_GPU_MAX_TEXTURE_SLOTS;
    c->max_samplers_per_stage = d->props.limits.maxPerStageDescriptorSamplers < LNV_GPU_MAX_SAMPLER_SLOTS
                                    ? d->props.limits.maxPerStageDescriptorSamplers
                                    : LNV_GPU_MAX_SAMPLER_SLOTS;
    c->present_wait = d->present_wait || d->display_timing;
#if LNV_VK_HAS_ANDROID_AHB
    if (d->ahb_ext && d->it.vkGetDeviceProcAddr != NULL) {
        d->vkGetAndroidHardwareBufferPropertiesANDROID =
            (PFN_vkGetAndroidHardwareBufferPropertiesANDROID)(void *)d->it.vkGetDeviceProcAddr(
                d->device, "vkGetAndroidHardwareBufferPropertiesANDROID");
    }
    c->external_texture_nv12 = d->ahb_ext && (d->vkGetAndroidHardwareBufferPropertiesANDROID != NULL);
#endif
    for (i = 0; i < mp.memoryHeapCount; ++i) {
        if (mp.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) c->dedicated_video_memory += mp.memoryHeaps[i].size;
        else c->shared_system_memory += mp.memoryHeaps[i].size;
    }

    for (i = 0; i < d->fif; ++i) {
        LnvVkFrame_ *f = &d->frames[i];
        if (d->imported) continue;
        {
            VkFenceCreateInfo fi;
            VkCommandPoolCreateInfo pi;
            LNV_VK_ZERO(fi);
            fi.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
            vr = d->dt.vkCreateFence(d->device, &fi, NULL, &f->fence);
            if (vr != VK_SUCCESS) return lnv_vk_fail_(d, vr, "vkCreateFence");
            LNV_VK_ZERO(pi);
            pi.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
            pi.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
            pi.queueFamilyIndex = d->queue_family;
            vr = d->dt.vkCreateCommandPool(d->device, &pi, NULL, &f->cmd_pool);
            if (vr != VK_SUCCESS) return lnv_vk_fail_(d, vr, "vkCreateCommandPool");
        }
    }
    d->recording_frame = 1;
    return LNV_OK;
}

static LnvVk_ *lnv_vk_new_(LnvContext *ctx, const LnvGpuDeviceDesc *desc)
{
    const LnvAllocator *a = lnv_context_allocator(ctx);
    LnvVk_ *d = (LnvVk_ *)lnv_alloc(a, sizeof(LnvVk_), LNV_ALIGNOF(LnvVk_));
    if (d == NULL) return NULL;
    memset(d, 0, sizeof(*d));
    d->ctx = ctx;
    d->allocator = a;
    d->create_flags = desc->flags;
    d->queue_family = UINT32_MAX;
    d->fif = desc->frames_in_flight != 0 ? desc->frames_in_flight : 2u;
    if (d->fif > LNV_GPU_MAX_FRAMES_IN_FLIGHT) d->fif = LNV_GPU_MAX_FRAMES_IN_FLIGHT;
    return d;
}

/* ==== Device loss recovery (T2-GPU-01, RFC-0001) ========================================================== */

static void lnv_vk_device_release(void *self)
{
    lnv_vk_release_device_(lnv_vk_(self));
}

/* Recreate a standalone Vulkan device on the kept VkInstance (import == NULL).
 * Restoring an imported host Vulkan device requires a new public API and is out of scope here. */
static LnvResult lnv_vk_device_recreate(void *self, const void *import, uint64_t completed)
{
    LnvVk_ *d = lnv_vk_(self);
    LnvGpuDeviceDesc dd;
    LnvVkCandidate_ cand;
    LnvResult r;
    if (d->imported || import != NULL) {
        return lnv_context_fail(d->ctx, LNV_ERR_UNSUPPORTED,
                                "Vulkan: restoring an imported device is not supported");
    }
    if (d->instance == VK_NULL_HANDLE) {
        return lnv_context_fail(d->ctx, LNV_ERR_PRECONDITION, "Vulkan: no VkInstance to recreate the device on");
    }
    memset(&dd, 0, sizeof(dd));
    dd.flags = d->create_flags;
    d->api_version = d->instance_api_version;
    r = lnv_vk_pick_device_(d, &dd, &cand);
    if (r == LNV_OK) r = lnv_vk_create_device_(d, &cand);
    if (r == LNV_OK) r = lnv_vk_finish_init_(d);
    if (r != LNV_OK) {
        lnv_vk_release_device_(d);
        return r;
    }
    d->completed = completed;
    d->recording_frame = completed + 1u;
    return LNV_OK;
}

LnvResult lnv_gpu_vulkan_backend_create_ex_(LnvContext *ctx, const LnvGpuDeviceDesc *desc,
                                            const struct LnvGpuVulkanImport *import,
                                            bool apply_android_auto_blacklist,
                                            const LnvGpuBackendInterface **out_iface, void **out_self)
{
    LnvVk_ *d;
    LnvResult r = LNV_OK;
    *out_iface = NULL;
    *out_self = NULL;
    d = lnv_vk_new_(ctx, desc);
    if (d == NULL) return lnv_gpu_init_fail_(ctx, LNV_ERR_OUT_OF_MEMORY, "Vulkan: out of memory");
    d->apply_android_auto_blacklist = apply_android_auto_blacklist;
    if (import != NULL) {
        uint32_t i;
        d->imported = true;
        d->create_flags = 0;
        d->gipa = import->get_instance_proc_addr;
        d->instance = import->instance;
        d->phys = import->physical_device;
        d->device = import->device;
        d->queue_family = import->queue_family;
        d->api_version = import->api_version;
        lnv_volk_load_tables(d->gipa, d->instance, d->device, &d->it, &d->dt);
        {
            VkPhysicalDeviceProperties p;
            d->it.vkGetPhysicalDeviceProperties(d->phys, &p);
            if (p.apiVersion < d->api_version) d->api_version = p.apiVersion;
        }
        if (d->api_version < VK_API_VERSION_1_3) {
            bool ext = false;
            for (i = 0; i < import->enabled_device_extension_count; ++i) {
                ext = ext || strcmp(import->enabled_device_extensions[i], VK_KHR_DYNAMIC_RENDERING_EXTENSION_NAME) == 0;
            }
            if (!ext) {
                r = lnv_context_fail(ctx, LNV_ERR_UNSUPPORTED,
                                     "lnv_gpu_device_import_vulkan: below Vulkan 1.3 the host must enable VK_KHR_dynamic_rendering");
            }
        }
        d->anisotropy = (import->flags & LNV_GPU_VULKAN_IMPORT_SAMPLER_ANISOTROPY) != 0;
        d->independent_blend = (import->flags & LNV_GPU_VULKAN_IMPORT_INDEPENDENT_BLEND) != 0;
        d->debug_names = false;   /* the host may not have enabled VK_EXT_debug_utils */
#if LNV_VK_HAS_ANDROID_AHB
        for (i = 0; i < import->enabled_device_extension_count; ++i) {
            if (import->enabled_device_extensions[i] == NULL) continue;
            if (strcmp(import->enabled_device_extensions[i],
                       VK_ANDROID_EXTERNAL_MEMORY_ANDROID_HARDWARE_BUFFER_EXTENSION_NAME) == 0) {
                d->ahb_ext = (android_get_device_api_level() >= 28);
            } else if (strcmp(import->enabled_device_extensions[i],
                              VK_EXT_QUEUE_FAMILY_FOREIGN_EXTENSION_NAME) == 0) {
                d->foreign_ext = true;
            }
        }
#endif
    } else {
        LnvVkCandidate_ cand;
#if defined(__ANDROID__)
        lnv_vk_egl_first_();
#endif
        if (lnv_volk_load_loader(&d->gipa) != VK_SUCCESS || d->gipa == NULL) {
            r = lnv_gpu_init_fail_(ctx, LNV_ERR_UNSUPPORTED, "Vulkan: no Vulkan loader on this system");
        }
        if (r == LNV_OK) r = lnv_vk_create_instance_(d, desc);
        if (r == LNV_OK) r = lnv_vk_pick_device_(d, desc, &cand);
        if (r == LNV_OK) r = lnv_vk_create_device_(d, &cand);
    }
    if (r == LNV_OK) r = lnv_vk_finish_init_(d);
    if (r != LNV_OK) {
        lnv_vk_destroy(d);
        return r;
    }
    *out_iface = d->imported ? &lnv_vk_iface_imported_ : &lnv_vk_iface_;
    *out_self = d;
    return LNV_OK;
}

LnvResult lnv_gpu_vulkan_backend_create_(LnvContext *ctx, const LnvGpuDeviceDesc *desc, const struct LnvGpuVulkanImport *import,
                                         const LnvGpuBackendInterface **out_iface, void **out_self)
{
    return lnv_gpu_vulkan_backend_create_ex_(ctx, desc, import, false, out_iface, out_self);
}

/* ==== Public Vulkan functions =================================================================================== */

LnvResult lnv_gpu_device_import_vulkan(LnvContext *ctx, const LnvGpuVulkanImport *import, const LnvGpuDeviceDesc *desc,
                                       LnvGpuDevice **out_device)
{
    static const char fn[] = "lnv_gpu_device_import_vulkan";
    LnvGpuDeviceDesc dd = lnv_gpu_device_desc_default();
    const LnvGpuBackendInterface *iface = NULL;
    void *self = NULL;
    LnvResult r;
    LNV_VERIFY_ARG(out_device != NULL);
    *out_device = NULL;
    LNV_VERIFY_ARG(ctx != NULL && import != NULL);
    if (!LNV_DESC_HAS(import, LnvGpuVulkanImport, flags) || import->get_instance_proc_addr == NULL ||
        import->instance == VK_NULL_HANDLE || import->physical_device == VK_NULL_HANDLE || import->device == VK_NULL_HANDLE) {
        return lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT,
                                "%s: need size, get_instance_proc_addr, instance, physical_device and device", fn);
    }
    if (import->flags & ~(uint32_t)(LNV_GPU_VULKAN_IMPORT_DYNAMIC_RENDERING | LNV_GPU_VULKAN_IMPORT_SAMPLER_ANISOTROPY |
                                    LNV_GPU_VULKAN_IMPORT_INDEPENDENT_BLEND)) {
        return lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT, "%s: unknown flags 0x%x", fn, (unsigned)import->flags);
    }
    if (import->enabled_device_extension_count != 0 && import->enabled_device_extensions == NULL) {
        return lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT, "%s: enabled_device_extensions is NULL", fn);
    }
    if (import->api_version < VK_API_VERSION_1_1) {
        return lnv_context_fail(ctx, LNV_ERR_UNSUPPORTED, "%s: Vulkan 1.1 or later is required", fn);
    }
    if (!(import->flags & LNV_GPU_VULKAN_IMPORT_DYNAMIC_RENDERING)) {
        return lnv_context_fail(ctx, LNV_ERR_UNSUPPORTED,
                                "%s: the host must enable dynamic rendering and say so with LNV_GPU_VULKAN_IMPORT_DYNAMIC_RENDERING",
                                fn);
    }
    if (desc != NULL) {
        if (LNV_DESC_HAS(desc, LnvGpuDeviceDesc, frames_in_flight)) dd.frames_in_flight = desc->frames_in_flight;
        if (LNV_DESC_HAS(desc, LnvGpuDeviceDesc, upload_ring_size)) dd.upload_ring_size = desc->upload_ring_size;
    }
    if (dd.frames_in_flight > LNV_GPU_MAX_FRAMES_IN_FLIGHT) {
        return lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT, "%s: frames_in_flight %u is above %u", fn,
                                (unsigned)dd.frames_in_flight, (unsigned)LNV_GPU_MAX_FRAMES_IN_FLIGHT);
    }
    if (lnv_context_check_thread(ctx) != LNV_OK) {
        return lnv_context_fail(ctx, LNV_ERR_WRONG_THREAD, "%s: not the context's owner thread", fn);
    }
    r = lnv_gpu_vulkan_backend_create_(ctx, &dd, import, &iface, &self);
    if (r != LNV_OK) return r;
    r = lnv_gpu_device_create_custom(ctx, &dd, iface, self, out_device);
    if (r != LNV_OK) iface->destroy(self);
    else (*out_device)->origin = LNV_GPU_ORIGIN_IMPORTED;
    return r;
}

LnvResult lnv_gpu_vulkan_set_command_buffer(LnvGpuDevice *device, VkCommandBuffer command_buffer)
{
    LnvVk_ *d = (LnvVk_ *)lnv_gpu_backend_self_(device, LNV_GPU_BACKEND_VULKAN);
    LnvResult r;
    if (d == NULL || !d->imported || command_buffer == VK_NULL_HANDLE) {
        if (device == NULL) return LNV_ERR_INVALID_ARGUMENT;
        return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT,
                             "lnv_gpu_vulkan_set_command_buffer: needs a command buffer and an imported Vulkan device");
    }
    r = lnv_gpu_enter_(device, "lnv_gpu_vulkan_set_command_buffer");
    if (r != LNV_OK) return r;
    if (!device->in_frame) {
        return lnv_gpu_fail_(device, LNV_ERR_PRECONDITION, "lnv_gpu_vulkan_set_command_buffer: no open frame");
    }
    d->external_cb = command_buffer;
    d->external_frame = device->frame;
    return LNV_OK;
}

LnvResult lnv_gpu_texture_import_vulkan(LnvGpuDevice *device, const LnvGpuVulkanImageImport *import, LnvGpuTexture *out_texture)
{
    static const char fn[] = "lnv_gpu_texture_import_vulkan";
    LnvVk_ *d;
    LnvVkTexture_ *t;
    const LnvGpuFormatInfo *info;
    LnvGpuTextureDesc desc;
    const char *missing;
    uint32_t mips, m;
    LnvResult r;
    LNV_VERIFY_ARG(out_texture != NULL);
    out_texture->id = 0;
    LNV_VERIFY_ARG(device != NULL && import != NULL);
    r = lnv_gpu_enter_(device, fn);
    if (r != LNV_OK) return r;
    d = (LnvVk_ *)lnv_gpu_backend_self_(device, LNV_GPU_BACKEND_VULKAN);
    if (d == NULL) return lnv_gpu_fail_(device, LNV_ERR_UNSUPPORTED, "%s: not a Vulkan device", fn);
    if (!LNV_DESC_HAS(import, LnvGpuVulkanImageImport, debug_name) || import->image == VK_NULL_HANDLE) {
        return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT, "%s: need size and image", fn);
    }
    info = lnv_gpu_format_info(import->format);
    if (info == NULL) return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT, "%s: unknown format %u", fn, (unsigned)import->format);
    mips = import->mip_levels != 0 ? import->mip_levels : 1u;
    if (import->width == 0 || import->height == 0 || import->width > d->caps.max_texture_2d ||
        import->height > d->caps.max_texture_2d || mips > LNV_VK_MAX_MIPS ||
        mips > lnv_gpu_max_mips_(import->width, import->height)) {
        return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT, "%s: size %ux%u or %u mip levels out of range", fn,
                             (unsigned)import->width, (unsigned)import->height, (unsigned)mips);
    }
    if (import->usage == 0 || (import->usage & ~(uint32_t)(LNV_GPU_TEXTURE_SAMPLED | LNV_GPU_TEXTURE_RENDER_TARGET |
                                                           LNV_GPU_TEXTURE_COPY_SRC | LNV_GPU_TEXTURE_COPY_DST))) {
        return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT, "%s: usage must be SAMPLED, RENDER_TARGET, COPY_SRC or COPY_DST", fn);
    }
    if ((import->usage & LNV_GPU_TEXTURE_RENDER_TARGET) && !info->renderable) {
        return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT, "%s: %s cannot be a render target", fn, info->name);
    }
    if (import->final_layout == VK_IMAGE_LAYOUT_UNDEFINED || import->final_layout == VK_IMAGE_LAYOUT_PREINITIALIZED) {
        return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT, "%s: final_layout cannot be UNDEFINED or PREINITIALIZED", fn);
    }
    missing = lnv_vk_missing_feature_(d, lnv_vk_format_(import->format), import->usage);
    if (missing[0] != '\0') {
        return lnv_gpu_fail_(device, LNV_ERR_UNSUPPORTED, "%s: this device does not support %s %s images", fn, missing, info->name);
    }
    t = (LnvVkTexture_ *)lnv_vk_alloc_(d, sizeof(LnvVkTexture_));
    if (t == NULL) return lnv_gpu_fail_(device, LNV_ERR_OUT_OF_MEMORY, "%s: out of memory", fn);
    memset(t, 0, sizeof(*t));
    t->kind = LNV_VK_TEX_IMPORTED;
    t->image = import->image;
    t->vk_format = lnv_vk_format_(import->format);
    t->format = import->format;
    t->dimension = LNV_GPU_TEXTURE_DIMENSION_2D;
    t->width = import->width;
    t->height = import->height;
    t->mips = mips;
    t->layers = 1;
    t->sample_count = 1u;
    t->import_initial = import->initial_layout;
    t->import_final = import->final_layout;
    for (m = 0; m < LNV_VK_MAX_MIPS; ++m) t->layout[m] = import->initial_layout;
    lnv_gpu_backend_begin_(device);
    r = lnv_vk_texture_views_(d, t, import->usage);
    if (r != LNV_OK) {
        lnv_vk_texture_free_(d, t);
        return lnv_gpu_backend_result_(device, r, fn);
    }
    memset(&desc, 0, sizeof(desc));
    desc.size = (uint32_t)sizeof(desc);
    desc.format = import->format;
    desc.width = import->width;
    desc.height = import->height;
    desc.mip_levels = mips;
    desc.sample_count = 1;
    desc.usage = import->usage;
    desc.debug_name = import->debug_name;
    desc.dimension = LNV_GPU_TEXTURE_DIMENSION_2D;
    desc.array_layers = 1;
    r = lnv_gpu_texture_adopt_(device, &desc, LNV_VK_NATIVE(t), out_texture);
    if (r != LNV_OK) lnv_vk_texture_free_(d, t);
    return r;
}

#if LNV_VK_HAS_ANDROID_AHB
/* Decoders give their pictures in a layout of their own (on phones with a Qualcomm chip always, KI-2172), an "external format". Vulkan reads
 * one only through a sampler that converts, and a pipeline that was made for this sampler. So that everybody else sees two ordinary textures,
 * the planes are copied out of it once, at the beginning of the next commands. */

static void lnv_vk_kinds_free_(LnvVk_ *d)
{
    uint32_t i, k;
    for (i = 0u; i < d->kind_count; ++i) {
        LnvVkPictureKind_ *kind = &d->kinds[i];
        for (k = 0u; k < LNV_ARRAY_COUNT(kind->pipelines); ++k) d->dt.vkDestroyPipeline(d->device, kind->pipelines[k], NULL);
        d->dt.vkDestroyPipelineLayout(d->device, kind->layout, NULL);
        d->dt.vkDestroyDescriptorSetLayout(d->device, kind->set_layout, NULL);
        d->dt.vkDestroySampler(d->device, kind->sampler, NULL);
        d->dt.vkDestroySamplerYcbcrConversion(d->device, kind->conversion, NULL);
        LNV_VK_ZERO(*kind);
    }
    d->kind_count = 0u;
}

/* *out: its place in d->kinds, which are kept until the device goes. */
static LnvResult lnv_vk_picture_kind_(LnvVk_ *d, const VkAndroidHardwareBufferFormatPropertiesANDROID *of, uint32_t *out)
{
    const uint64_t external = of->format == VK_FORMAT_UNDEFINED ? of->externalFormat : 0u;
    LnvVkPictureKind_ *kind;
    VkExternalFormatANDROID ef;
    VkSamplerYcbcrConversionCreateInfo cc;
    VkSamplerYcbcrConversionInfo use;
    VkSamplerCreateInfo sc;
    VkDescriptorSetLayoutBinding binding;
    VkDescriptorSetLayoutCreateInfo dc;
    VkPushConstantRange range;
    VkPipelineLayoutCreateInfo pc;
    VkResult vr;
    for (*out = 0u; *out < d->kind_count; ++*out) {
        if (d->kinds[*out].external == external && d->kinds[*out].format == of->format) return LNV_OK;
    }
    if (d->kind_count == LNV_VK_PICTURE_KINDS || d->dt.vkCreateSamplerYcbcrConversion == NULL) return LNV_ERR_UNSUPPORTED;
    if ((of->formatFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT) == 0u ||
        (of->formatFeatures & (VK_FORMAT_FEATURE_MIDPOINT_CHROMA_SAMPLES_BIT | VK_FORMAT_FEATURE_COSITED_CHROMA_SAMPLES_BIT)) == 0u) {
        return LNV_ERR_UNSUPPORTED;
    }
    kind = &d->kinds[d->kind_count];
    LNV_VK_ZERO(*kind);
    d->kind_count++;               /* whatever fails: lnv_vk_kinds_free_ takes what is there */
    kind->external = external;
    kind->format = of->format;
    LNV_VK_ZERO(ef);
    ef.sType = VK_STRUCTURE_TYPE_EXTERNAL_FORMAT_ANDROID;
    ef.externalFormat = external;
    LNV_VK_ZERO(cc);
    cc.sType = VK_STRUCTURE_TYPE_SAMPLER_YCBCR_CONVERSION_CREATE_INFO;
    cc.pNext = &ef;
    cc.format = of->format;
    cc.ycbcrModel = VK_SAMPLER_YCBCR_MODEL_CONVERSION_RGB_IDENTITY;
    cc.ycbcrRange = VK_SAMPLER_YCBCR_RANGE_ITU_FULL;
    cc.components = of->samplerYcbcrConversionComponents;
    cc.xChromaOffset = of->suggestedXChromaOffset;
    cc.yChromaOffset = of->suggestedYChromaOffset;
    cc.chromaFilter = VK_FILTER_NEAREST;
    vr = d->dt.vkCreateSamplerYcbcrConversion(d->device, &cc, NULL, &kind->conversion);
    if (vr == VK_SUCCESS) {
        LNV_VK_ZERO(use);
        use.sType = VK_STRUCTURE_TYPE_SAMPLER_YCBCR_CONVERSION_INFO;
        use.conversion = kind->conversion;
        LNV_VK_ZERO(sc);
        sc.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
        sc.pNext = &use;
        sc.magFilter = sc.minFilter = VK_FILTER_NEAREST;
        sc.addressModeU = sc.addressModeV = sc.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        vr = d->dt.vkCreateSampler(d->device, &sc, NULL, &kind->sampler);
    }
    if (vr == VK_SUCCESS) {
        LNV_VK_ZERO(binding);
        binding.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        binding.descriptorCount = 1u;
        binding.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
        binding.pImmutableSamplers = &kind->sampler;
        LNV_VK_ZERO(dc);
        dc.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
        dc.bindingCount = 1u;
        dc.pBindings = &binding;
        vr = d->dt.vkCreateDescriptorSetLayout(d->device, &dc, NULL, &kind->set_layout);
    }
    if (vr == VK_SUCCESS) {
        range.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
        range.offset = 0u;
        range.size = (uint32_t)sizeof(((LnvVkTexture_ *)NULL)->copy);
        LNV_VK_ZERO(pc);
        pc.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
        pc.setLayoutCount = 1u;
        pc.pSetLayouts = &kind->set_layout;
        pc.pushConstantRangeCount = 1u;
        pc.pPushConstantRanges = &range;
        vr = d->dt.vkCreatePipelineLayout(d->device, &pc, NULL, &kind->layout);
    }
    if (vr == VK_SUCCESS) return LNV_OK;
    d->kind_count--;               /* the other kinds stay: only this one goes */
    d->dt.vkDestroyDescriptorSetLayout(d->device, kind->set_layout, NULL);
    d->dt.vkDestroySampler(d->device, kind->sampler, NULL);
    d->dt.vkDestroySamplerYcbcrConversion(d->device, kind->conversion, NULL);
    LNV_VK_ZERO(*kind);
    return lnv_vk_fail_(d, vr, "vkCreateSamplerYcbcrConversion");
}

static int lnv_vk_plane_format_(LnvGpuFormat f)
{
    return f == LNV_GPU_FORMAT_R8_UNORM ? 0 : f == LNV_GPU_FORMAT_RG8_UNORM ? 1 : f == LNV_GPU_FORMAT_R16_UNORM ? 2 : 3;
}

static LnvResult lnv_vk_picture_pipeline_(LnvVk_ *d, LnvVkPictureKind_ *kind, LnvGpuFormat format)
{
    static const VkDynamicState moving[2] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipeline *out = &kind->pipelines[lnv_vk_plane_format_(format)];
    const VkFormat vf = lnv_vk_format_(format);
    VkShaderModuleCreateInfo mc;
    VkPipelineShaderStageCreateInfo stages[2];
    VkPipelineVertexInputStateCreateInfo vi;
    VkPipelineInputAssemblyStateCreateInfo ia;
    VkPipelineViewportStateCreateInfo vp;
    VkPipelineRasterizationStateCreateInfo rs;
    VkPipelineMultisampleStateCreateInfo ms;
    VkPipelineColorBlendAttachmentState att;
    VkPipelineColorBlendStateCreateInfo cb;
    VkPipelineDynamicStateCreateInfo dy;
    VkPipelineRenderingCreateInfo ri;
    VkGraphicsPipelineCreateInfo gi;
    VkResult vr;
    if (*out != VK_NULL_HANDLE) return LNV_OK;
    LNV_VK_ZERO(stages);
    LNV_VK_ZERO(mc);
    mc.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    mc.codeSize = sizeof(lnv_shader_picture_plane_vs_main_spirv);
    mc.pCode = lnv_shader_picture_plane_vs_main_spirv;
    vr = d->dt.vkCreateShaderModule(d->device, &mc, NULL, &stages[0].module);
    if (vr == VK_SUCCESS) {
        mc.codeSize = sizeof(lnv_shader_picture_plane_fs_main_spirv);
        mc.pCode = lnv_shader_picture_plane_fs_main_spirv;
        vr = d->dt.vkCreateShaderModule(d->device, &mc, NULL, &stages[1].module);
    }
    if (vr == VK_SUCCESS) {
        stages[0].sType = stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
        stages[0].pName = "vs_main";
        stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
        stages[1].pName = "fs_main";
        LNV_VK_ZERO(vi);
        vi.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
        LNV_VK_ZERO(ia);
        ia.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
        ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        LNV_VK_ZERO(vp);
        vp.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
        vp.viewportCount = vp.scissorCount = 1u;
        LNV_VK_ZERO(rs);
        rs.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
        rs.polygonMode = VK_POLYGON_MODE_FILL;
        rs.cullMode = VK_CULL_MODE_NONE;
        rs.lineWidth = 1.0f;
        LNV_VK_ZERO(ms);
        ms.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
        ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
        LNV_VK_ZERO(att);
        att.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
        LNV_VK_ZERO(cb);
        cb.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
        cb.attachmentCount = 1u;
        cb.pAttachments = &att;
        LNV_VK_ZERO(dy);
        dy.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
        dy.dynamicStateCount = 2u;
        dy.pDynamicStates = moving;
        LNV_VK_ZERO(ri);
        ri.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO;
        ri.colorAttachmentCount = 1u;
        ri.pColorAttachmentFormats = &vf;
        LNV_VK_ZERO(gi);
        gi.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
        gi.pNext = &ri;
        gi.stageCount = 2u;
        gi.pStages = stages;
        gi.pVertexInputState = &vi;
        gi.pInputAssemblyState = &ia;
        gi.pViewportState = &vp;
        gi.pRasterizationState = &rs;
        gi.pMultisampleState = &ms;
        gi.pColorBlendState = &cb;
        gi.pDynamicState = &dy;
        gi.layout = kind->layout;
        {
            const int64_t began = lnv_time_now_ns();
            vr = d->dt.vkCreateGraphicsPipelines(d->device, d->made, 1u, &gi, NULL, out);
            LNV_LOG_DEBUGF(d->ctx, "gpu", "Vulkan: pipeline in %.3f ms: %s", (double)(lnv_time_now_ns() - began) / 1e6, "picture_plane");
        }
    }
    d->dt.vkDestroyShaderModule(d->device, stages[0].module, NULL);
    d->dt.vkDestroyShaderModule(d->device, stages[1].module, NULL);
    if (vr == VK_SUCCESS) return LNV_OK;
    *out = VK_NULL_HANDLE;
    return lnv_vk_fail_(d, vr, "vkCreateGraphicsPipelines");
}

/* Into d->cb: `t` is the target, and its picture can be read. */
static void lnv_vk_draw_plane_(LnvVk_ *d, const LnvVkTexture_ *t)
{
    const LnvVkPictureKind_ *kind = &d->kinds[t->picture->picture_kind];
    VkDescriptorSet set = VK_NULL_HANDLE;
    VkDescriptorImageInfo image;
    VkWriteDescriptorSet write;
    VkRenderingAttachmentInfo att;
    VkRenderingInfo ri;
    VkViewport vp;
    LnvResult r = lnv_vk_alloc_set_(d, kind->set_layout, &set);
    if (r != LNV_OK) {
        if (d->exec_error == LNV_OK) d->exec_error = r;
        return;
    }
    image.sampler = VK_NULL_HANDLE;
    image.imageView = t->picture->view;
    image.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    LNV_VK_ZERO(write);
    write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    write.dstSet = set;
    write.descriptorCount = 1u;
    write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    write.pImageInfo = &image;
    d->dt.vkUpdateDescriptorSets(d->device, 1u, &write, 0u, NULL);
    LNV_VK_ZERO(att);
    att.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
    att.imageView = t->rt_view;
    att.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    att.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    att.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    LNV_VK_ZERO(ri);
    ri.sType = VK_STRUCTURE_TYPE_RENDERING_INFO;
    ri.renderArea.extent.width = t->width;
    ri.renderArea.extent.height = t->height;
    ri.layerCount = 1u;
    ri.colorAttachmentCount = 1u;
    ri.pColorAttachments = &att;
    vp.x = vp.y = vp.minDepth = 0.0f;
    vp.width = (float)t->width;
    vp.height = (float)t->height;
    vp.maxDepth = 1.0f;
    d->begin_rendering(d->cb, &ri);
    d->dt.vkCmdBindPipeline(d->cb, VK_PIPELINE_BIND_POINT_GRAPHICS, kind->pipelines[lnv_vk_plane_format_(t->format)]);
    d->dt.vkCmdSetViewport(d->cb, 0u, 1u, &vp);
    d->dt.vkCmdSetScissor(d->cb, 0u, 1u, &ri.renderArea);
    d->dt.vkCmdBindDescriptorSets(d->cb, VK_PIPELINE_BIND_POINT_GRAPHICS, kind->layout, 0u, 1u, &set, 0u, NULL);
    d->dt.vkCmdPushConstants(d->cb, kind->layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0u, (uint32_t)sizeof(t->copy), t->copy);
    d->dt.vkCmdDraw(d->cb, 3u, 1u, 0u, 0u);
    d->end_rendering(d->cb);
}

/* The memory of the buffer as an image of `t`, which is zeroed. If it fails, lnv_vk_texture_free_(t) takes what is there. */
static LnvResult lnv_vk_ahb_image_(LnvVk_ *d, LnvGpuDevice *device, const char *fn, AHardwareBuffer *ahb, const AHardwareBuffer_Desc *desc,
                                   const VkAndroidHardwareBufferPropertiesANDROID *props,
                                   const VkAndroidHardwareBufferFormatPropertiesANDROID *of, VkSamplerYcbcrConversion conversion,
                                   VkFormat view_format, VkImageAspectFlags aspect, LnvVkTexture_ *t)
{
    VkExternalFormatANDROID ef;
    VkExternalMemoryImageCreateInfo ext_ci;
    VkImageCreateInfo img_ci;
    VkImportAndroidHardwareBufferInfoANDROID imp_info;
    VkMemoryDedicatedAllocateInfo ded_ai;
    VkMemoryAllocateInfo mem_ai;
    VkSamplerYcbcrConversionInfo use;
    VkImageViewCreateInfo view_ci;
    VkPhysicalDeviceMemoryProperties mp;
    VkResult vr;
    uint32_t type = 0u;
    t->kind = LNV_VK_TEX_AHB_IMPORTED;
    t->vk_format = view_format;
    t->dimension = LNV_GPU_TEXTURE_DIMENSION_2D;
    t->mips = 1u;
    t->layers = 1u;
    t->layout[0] = VK_IMAGE_LAYOUT_UNDEFINED;
    t->needs_foreign_acquire = true;
    d->it.vkGetPhysicalDeviceMemoryProperties(d->phys, &mp);
    while (type < mp.memoryTypeCount && (props->memoryTypeBits & (1u << type)) == 0u) type++;
    if (type == mp.memoryTypeCount) return lnv_gpu_fail_(device, LNV_ERR_UNSUPPORTED, "%s: no compatible Vulkan memory type for AHB", fn);

    LNV_VK_ZERO(ef);
    ef.sType = VK_STRUCTURE_TYPE_EXTERNAL_FORMAT_ANDROID;
    ef.externalFormat = of->format == VK_FORMAT_UNDEFINED ? of->externalFormat : 0u;
    LNV_VK_ZERO(ext_ci);
    ext_ci.sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO;
    ext_ci.pNext = &ef;
    ext_ci.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_ANDROID_HARDWARE_BUFFER_BIT_ANDROID;
    LNV_VK_ZERO(img_ci);
    img_ci.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    img_ci.pNext = &ext_ci;
    img_ci.flags = conversion == VK_NULL_HANDLE ? (VkImageCreateFlags)(VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT | VK_IMAGE_CREATE_EXTENDED_USAGE_BIT) : 0u;
    img_ci.imageType = VK_IMAGE_TYPE_2D;
    img_ci.format = of->format;
    img_ci.extent.width = desc->width;
    img_ci.extent.height = desc->height;
    img_ci.extent.depth = 1u;
    img_ci.mipLevels = 1u;
    img_ci.arrayLayers = 1u;
    img_ci.samples = VK_SAMPLE_COUNT_1_BIT;
    img_ci.tiling = VK_IMAGE_TILING_OPTIMAL;
    img_ci.usage = VK_IMAGE_USAGE_SAMPLED_BIT;
    img_ci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    img_ci.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    vr = d->dt.vkCreateImage(d->device, &img_ci, NULL, &t->image);
    if (vr != VK_SUCCESS) {
        t->image = VK_NULL_HANDLE;
        return lnv_gpu_fail_(device, LNV_ERR_UNSUPPORTED, "%s: vkCreateImage for AHB failed (%d)", fn, (int)vr);
    }

    LNV_VK_ZERO(imp_info);
    imp_info.sType = VK_STRUCTURE_TYPE_IMPORT_ANDROID_HARDWARE_BUFFER_INFO_ANDROID;
    imp_info.buffer = ahb;
    LNV_VK_ZERO(ded_ai);
    ded_ai.sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO;
    ded_ai.pNext = &imp_info;
    ded_ai.image = t->image;
    LNV_VK_ZERO(mem_ai);
    mem_ai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    mem_ai.pNext = &ded_ai;
    mem_ai.allocationSize = props->allocationSize;
    mem_ai.memoryTypeIndex = type;
    vr = d->dt.vkAllocateMemory(d->device, &mem_ai, NULL, &t->external_memory);
    if (vr != VK_SUCCESS) {
        t->external_memory = VK_NULL_HANDLE;
        return lnv_gpu_fail_(device, LNV_ERR_OUT_OF_MEMORY, "%s: vkAllocateMemory for AHB failed (%d)", fn, (int)vr);
    }
    vr = d->dt.vkBindImageMemory(d->device, t->image, t->external_memory, 0);
    if (vr != VK_SUCCESS) return lnv_gpu_fail_(device, LNV_ERR_UNSUPPORTED, "%s: vkBindImageMemory for AHB failed (%d)", fn, (int)vr);

    LNV_VK_ZERO(use);
    use.sType = VK_STRUCTURE_TYPE_SAMPLER_YCBCR_CONVERSION_INFO;
    use.conversion = conversion;
    LNV_VK_ZERO(view_ci);
    view_ci.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    view_ci.pNext = conversion != VK_NULL_HANDLE ? &use : NULL;
    view_ci.image = t->image;
    view_ci.viewType = VK_IMAGE_VIEW_TYPE_2D;
    view_ci.format = view_format;
    view_ci.subresourceRange.aspectMask = aspect;
    view_ci.subresourceRange.levelCount = 1u;
    view_ci.subresourceRange.layerCount = 1u;
    vr = d->dt.vkCreateImageView(d->device, &view_ci, NULL, &t->view);
    if (vr != VK_SUCCESS) {
        t->view = VK_NULL_HANDLE;
        return lnv_gpu_fail_(device, LNV_ERR_UNSUPPORTED, "%s: vkCreateImageView for AHB plane failed (%d)", fn, (int)vr);
    }
    AHardwareBuffer_acquire(ahb);
    t->ahb = ahb;
    return LNV_OK;
}

/* A plane as a texture of its own. crop: x, y, width, height in the picture. */
static LnvResult lnv_vk_import_plane_copy_(LnvVk_ *d, LnvGpuDevice *device, const char *fn, const LnvGpuVulkanAhbPlaneImport *import,
                                           const AHardwareBuffer_Desc *desc, const VkAndroidHardwareBufferPropertiesANDROID *props,
                                           const VkAndroidHardwareBufferFormatPropertiesANDROID *of, const uint32_t crop[4],
                                           LnvGpuTexture *out_texture)
{
    AHardwareBuffer *ahb = (AHardwareBuffer *)import->ahardware_buffer;
    const float step = import->plane_index == 0u ? 1.0f : 2.0f, back = import->plane_index == 0u ? 0.0f : 0.5f;
    LnvVkTexture_ *picture = d->last_picture, *t;
    LnvGpuTextureDesc td;
    LnvGpuNative native = 0;
    uint32_t kind = 0u;
    LnvResult r;
    if (!d->ycbcr) return lnv_gpu_fail_(device, LNV_ERR_UNSUPPORTED, "%s: this device cannot read such a picture", fn);
    r = lnv_vk_picture_kind_(d, of, &kind);
    if (r == LNV_OK) r = lnv_vk_picture_pipeline_(d, &d->kinds[kind], import->view_format);
    if (r == LNV_ERR_UNSUPPORTED) return lnv_gpu_fail_(device, r, "%s: this device cannot read such a picture", fn);
    if (r != LNV_OK) return r;

    memset(&td, 0, sizeof(td));
    td.size = (uint32_t)sizeof(td);
    td.format = import->view_format;
    td.width = import->plane_index == 0u ? crop[2] : (crop[2] + 1u) / 2u;
    td.height = import->plane_index == 0u ? crop[3] : (crop[3] + 1u) / 2u;
    td.mip_levels = 1u;
    td.sample_count = 1u;
    td.usage = LNV_GPU_TEXTURE_SAMPLED | LNV_GPU_TEXTURE_RENDER_TARGET;
    td.debug_name = import->debug_name;
    td.dimension = LNV_GPU_TEXTURE_DIMENSION_2D;
    td.array_layers = 1u;
    r = lnv_vk_texture_create(d, &td, NULL, &native);
    if (r != LNV_OK) return r;
    t = LNV_VK_PTR(LnvVkTexture_, native);

    if (picture == NULL || picture->ahb != ahb || picture->picture_kind != kind) {
        picture = (LnvVkTexture_ *)lnv_vk_alloc_(d, sizeof(*picture));
        if (picture == NULL) {
            lnv_vk_texture_free_(d, t);
            return lnv_gpu_fail_(device, LNV_ERR_OUT_OF_MEMORY, "%s: out of memory", fn);
        }
        memset(picture, 0, sizeof(*picture));
        picture->picture_kind = kind;
        r = lnv_vk_ahb_image_(d, device, fn, ahb, desc, props, of, d->kinds[kind].conversion, of->format, VK_IMAGE_ASPECT_COLOR_BIT, picture);
        if (r != LNV_OK) {
            lnv_vk_texture_free_(d, picture);
            lnv_vk_texture_free_(d, t);
            return r;
        }
        d->last_picture = picture;
    }
    picture->picture_refs++;
    t->picture = picture;          /* from here on lnv_vk_texture_free_(t) gives it back */
    /* A pixel of the chroma plane is where the upper left of its four pixels is, whichever way the chroma lies between them. */
    t->copy[0] = step / (float)desc->width;
    t->copy[1] = step / (float)desc->height;
    t->copy[2] = ((float)crop[0] - back) / (float)desc->width;
    t->copy[3] = ((float)crop[1] - back) / (float)desc->height;
    t->copy[4] = lnv_vk_plane_format_(import->view_format) >= 2 ? 1023.0f * 64.0f / 65535.0f : 1.0f;
    t->copy[5] = import->plane_index == 0u ? 0.0f : 1.0f;
    if (!lnv_vk_add_init_(d, true, t)) {
        lnv_vk_texture_free_(d, t);
        return lnv_gpu_fail_(device, LNV_ERR_OUT_OF_MEMORY, "%s: out of memory", fn);
    }
    t->init_pending = true;
    td.usage = LNV_GPU_TEXTURE_SAMPLED;
    r = lnv_gpu_texture_adopt_(device, &td, native, out_texture);
    if (r != LNV_OK) {
        lnv_vk_drop_init_(d, t);
        lnv_vk_texture_free_(d, t);
    }
    return r;
}
#endif

LnvResult lnv_gpu_texture_import_vulkan_ahb_plane(LnvGpuDevice *device, const LnvGpuVulkanAhbPlaneImport *import,
                                                  LnvGpuTexture *out_texture)
{
    static const char fn[] = "lnv_gpu_texture_import_vulkan_ahb_plane";
    LnvVk_ *d;
    LnvResult r;
    LNV_VERIFY_ARG(out_texture != NULL);
    out_texture->id = 0;
    LNV_VERIFY_ARG(device != NULL && import != NULL);
    r = lnv_gpu_enter_(device, fn);
    if (r != LNV_OK) return r;
    d = (LnvVk_ *)lnv_gpu_backend_self_(device, LNV_GPU_BACKEND_VULKAN);
    if (d == NULL) return lnv_gpu_fail_(device, LNV_ERR_UNSUPPORTED, "%s: not a Vulkan device", fn);
    if (!LNV_DESC_HAS(import, LnvGpuVulkanAhbPlaneImport, debug_name) || import->ahardware_buffer == NULL) {
        return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT, "%s: need size and ahardware_buffer", fn);
    }
    if (import->plane_index > 1u) {
        return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT, "%s: plane_index must be 0 or 1", fn);
    }
    if (import->plane_index == 0u) {
        if (import->view_format != LNV_GPU_FORMAT_R8_UNORM && import->view_format != LNV_GPU_FORMAT_R16_UNORM) {
            return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT,
                                 "%s: plane 0 view_format must be R8_UNORM or R16_UNORM", fn);
        }
    } else {
        if (import->view_format != LNV_GPU_FORMAT_RG8_UNORM && import->view_format != LNV_GPU_FORMAT_RG16_UNORM) {
            return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT,
                                 "%s: plane 1 view_format must be RG8_UNORM or RG16_UNORM", fn);
        }
    }
    /* RFC-0019 §2.4: non-Android platforms and devices without AHB planar NV12/P010 support return UNSUPPORTED. */
#if LNV_VK_HAS_ANDROID_AHB
    if (!d->ahb_ext || d->vkGetAndroidHardwareBufferPropertiesANDROID == NULL) {
        return lnv_gpu_fail_(device, LNV_ERR_UNSUPPORTED,
                             "%s: VK_ANDROID_external_memory_android_hardware_buffer is not enabled on this device",
                             fn);
    }
    {
        AHardwareBuffer *ahb = (AHardwareBuffer *)import->ahardware_buffer;
        AHardwareBuffer_Desc ahb_desc;
        VkAndroidHardwareBufferFormatPropertiesANDROID fmt_props;
        VkAndroidHardwareBufferPropertiesANDROID ahb_props;
        VkResult vr;
        uint32_t plane_w, plane_h, crop[4];
        bool planar = false;
        LnvVkTexture_ *t;
        LnvGpuTextureDesc tdesc;

        AHardwareBuffer_describe(ahb, &ahb_desc);
        if (ahb_desc.width == 0u || ahb_desc.height == 0u ||
            ahb_desc.width > d->caps.max_texture_2d || ahb_desc.height > d->caps.max_texture_2d) {
            return lnv_gpu_fail_(device, LNV_ERR_UNSUPPORTED,
                                 "%s: AHardwareBuffer dimensions %ux%u out of range",
                                 fn, (unsigned)ahb_desc.width, (unsigned)ahb_desc.height);
        }

        LNV_VK_ZERO(fmt_props);
        fmt_props.sType = VK_STRUCTURE_TYPE_ANDROID_HARDWARE_BUFFER_FORMAT_PROPERTIES_ANDROID;
        LNV_VK_ZERO(ahb_props);
        ahb_props.sType = VK_STRUCTURE_TYPE_ANDROID_HARDWARE_BUFFER_PROPERTIES_ANDROID;
        ahb_props.pNext = &fmt_props;
        vr = d->vkGetAndroidHardwareBufferPropertiesANDROID(d->device, ahb, &ahb_props);
        if (vr != VK_SUCCESS) {
            return lnv_gpu_fail_(device, LNV_ERR_UNSUPPORTED,
                                 "%s: vkGetAndroidHardwareBufferPropertiesANDROID failed (%d)", fn, (int)vr);
        }
        if (fmt_props.format == VK_FORMAT_G8_B8R8_2PLANE_420_UNORM) {
            planar = true;
            if ((import->plane_index == 0u && import->view_format != LNV_GPU_FORMAT_R8_UNORM) ||
                (import->plane_index == 1u && import->view_format != LNV_GPU_FORMAT_RG8_UNORM)) {
                return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT,
                                     "%s: NV12 plane %u requires 8-bit UNORM view_format",
                                     fn, (unsigned)import->plane_index);
            }
        } else if (fmt_props.format == VK_FORMAT_G10X6_B10X6R10X6_2PLANE_420_UNORM_3PACK16) {
            planar = true;
            if ((import->plane_index == 0u && import->view_format != LNV_GPU_FORMAT_R16_UNORM) ||
                (import->plane_index == 1u && import->view_format != LNV_GPU_FORMAT_RG16_UNORM)) {
                return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT,
                                     "%s: P010 plane %u requires 16-bit UNORM view_format",
                                     fn, (unsigned)import->plane_index);
            }
        } else if (fmt_props.externalFormat == 0u) {
            return lnv_gpu_fail_(device, LNV_ERR_UNSUPPORTED,
                                 "%s: AHardwareBuffer format %d is not planar 2-plane NV12/P010, and there is no external format for it",
                                 fn, (int)fmt_props.format);
        }

        if (LNV_DESC_HAS(import, LnvGpuVulkanAhbPlaneImport, height) && import->width != 0u && import->height != 0u) {
            crop[0] = import->crop_x;
            crop[1] = import->crop_y;
            crop[2] = import->width;
            crop[3] = import->height;
            if (crop[0] >= ahb_desc.width || crop[2] > ahb_desc.width - crop[0] || crop[1] >= ahb_desc.height ||
                crop[3] > ahb_desc.height - crop[1]) {
                return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT, "%s: %ux%u at %u, %u is not inside %ux%u", fn, (unsigned)crop[2],
                                     (unsigned)crop[3], (unsigned)crop[0], (unsigned)crop[1], (unsigned)ahb_desc.width, (unsigned)ahb_desc.height);
            }
        } else {
            crop[0] = crop[1] = 0u;
            crop[2] = ahb_desc.width;
            crop[3] = ahb_desc.height;
        }
        if (!planar || crop[2] != ahb_desc.width || crop[3] != ahb_desc.height) {
            return lnv_vk_import_plane_copy_(d, device, fn, import, &ahb_desc, &ahb_props, &fmt_props, crop, out_texture);
        }

        t = (LnvVkTexture_ *)lnv_vk_alloc_(d, sizeof(*t));
        if (t == NULL) return lnv_gpu_fail_(device, LNV_ERR_OUT_OF_MEMORY, "%s: out of memory", fn);
        memset(t, 0, sizeof(*t));
        r = lnv_vk_ahb_image_(d, device, fn, ahb, &ahb_desc, &ahb_props, &fmt_props, VK_NULL_HANDLE, lnv_vk_format_(import->view_format),
                              import->plane_index == 0u ? VK_IMAGE_ASPECT_PLANE_0_BIT : VK_IMAGE_ASPECT_PLANE_1_BIT, t);
        if (r != LNV_OK) {
            lnv_vk_texture_free_(d, t);
            return r;
        }
        plane_w = (import->plane_index == 0u) ? ahb_desc.width : ((ahb_desc.width + 1u) / 2u);
        plane_h = (import->plane_index == 0u) ? ahb_desc.height : ((ahb_desc.height + 1u) / 2u);
        t->format = import->view_format;
        t->width = plane_w;
        t->height = plane_h;

        memset(&tdesc, 0, sizeof(tdesc));
        tdesc.size = (uint32_t)sizeof(tdesc);
        tdesc.format = import->view_format;
        tdesc.width = plane_w;
        tdesc.height = plane_h;
        tdesc.mip_levels = 1u;
        tdesc.sample_count = 1u;
        tdesc.usage = LNV_GPU_TEXTURE_SAMPLED;
        tdesc.debug_name = import->debug_name;
        tdesc.dimension = LNV_GPU_TEXTURE_DIMENSION_2D;
        tdesc.array_layers = 1u;
        r = lnv_gpu_texture_adopt_(device, &tdesc, LNV_VK_NATIVE(t), out_texture);
        if (r != LNV_OK) lnv_vk_texture_free_(d, t);
        return r;
    }
#else
    return lnv_gpu_fail_(device, LNV_ERR_UNSUPPORTED,
                         "%s: AHardwareBuffer planar import requires Android API 28+ with VK_ANDROID_external_memory_android_hardware_buffer",
                         fn);
#endif
}

static const LnvVk_ *lnv_vk_of_(const LnvGpuDevice *device)
{
    return (const LnvVk_ *)lnv_gpu_backend_self_(device, LNV_GPU_BACKEND_VULKAN);
}

VkInstance lnv_gpu_vulkan_instance(const LnvGpuDevice *device)
{
    const LnvVk_ *d = lnv_vk_of_(device);
    return d != NULL ? d->instance : VK_NULL_HANDLE;
}

VkPhysicalDevice lnv_gpu_vulkan_physical_device(const LnvGpuDevice *device)
{
    const LnvVk_ *d = lnv_vk_of_(device);
    return d != NULL ? d->phys : VK_NULL_HANDLE;
}

VkDevice lnv_gpu_vulkan_device(const LnvGpuDevice *device)
{
    const LnvVk_ *d = lnv_vk_of_(device);
    return d != NULL ? d->device : VK_NULL_HANDLE;
}

uint32_t lnv_gpu_vulkan_queue_family(const LnvGpuDevice *device)
{
    const LnvVk_ *d = lnv_vk_of_(device);
    return d != NULL ? d->queue_family : UINT32_MAX;
}

void lnv_vk_set_acquire_hook_for_test_(LnvGpuDevice *device, bool disable_present_wait,
                                       PFN_vkAcquireNextImageKHR hook,
                                       PFN_vkAcquireNextImageKHR *out_orig);

void lnv_vk_set_acquire_hook_for_test_(LnvGpuDevice *device, bool disable_present_wait,
                                       PFN_vkAcquireNextImageKHR hook,
                                       PFN_vkAcquireNextImageKHR *out_orig)
{
    LnvVk_ *d = (LnvVk_ *)lnv_gpu_backend_self_(device, LNV_GPU_BACKEND_VULKAN);
    if (d == NULL) return;
    if (out_orig != NULL) *out_orig = d->dt.vkAcquireNextImageKHR;
    if (disable_present_wait) {
        d->present_wait = false;
        d->display_timing = false;
    }
    if (hook != NULL) d->dt.vkAcquireNextImageKHR = hook;
}
