/*
 * Lunivect GPU - format tables.
 * SPDX-License-Identifier: MIT
 */
#include "gpu_internal.h"

/* name, bytes per pixel, channels, srgb, renderable, blendable, filterable (WebGPU core desktop baseline) */
static const LnvGpuFormatInfo lnv_gpu_formats_[LNV_GPU_FORMAT_COUNT_] = {
    {"UNDEFINED", 0, 0, false, false, false, false},
    {"R8_UNORM", 1, 1, false, true, true, true},
    {"RG8_UNORM", 2, 2, false, true, true, true},
    {"RGBA8_UNORM", 4, 4, false, true, true, true},
    {"RGBA8_UNORM_SRGB", 4, 4, true, true, true, true},
    {"BGRA8_UNORM", 4, 4, false, true, true, true},
    {"BGRA8_UNORM_SRGB", 4, 4, true, true, true, true},
    {"R16_FLOAT", 2, 1, false, true, true, true},
    {"RG16_FLOAT", 4, 2, false, true, true, true},
    {"RGBA16_FLOAT", 8, 4, false, true, true, true},
    {"R32_FLOAT", 4, 1, false, true, false, false},
    {"RG32_FLOAT", 8, 2, false, true, false, false},
    {"RGBA32_FLOAT", 16, 4, false, true, false, false},
    {"R32_UINT", 4, 1, false, true, false, false},
    {"R16_UNORM", 2, 1, false, true, true, true},
    {"RG16_UNORM", 4, 2, false, true, true, true},
    {"D16_UNORM", 2, 1, false, false, false, false},
    {"D24_UNORM_S8_UINT", 4, 2, false, false, false, false},
    {"D32_FLOAT", 4, 1, false, false, false, false},
    {"D32_FLOAT_S8_UINT", 8, 2, false, false, false, false},
};

bool lnv_gpu_format_is_depth_(LnvGpuFormat f)
{
    return f == LNV_GPU_FORMAT_D16_UNORM || f == LNV_GPU_FORMAT_D24_UNORM_S8_UINT || f == LNV_GPU_FORMAT_D32_FLOAT ||
           f == LNV_GPU_FORMAT_D32_FLOAT_S8_UINT;
}

bool lnv_gpu_format_has_stencil_(LnvGpuFormat f)
{
    return f == LNV_GPU_FORMAT_D24_UNORM_S8_UINT || f == LNV_GPU_FORMAT_D32_FLOAT_S8_UINT;
}

bool lnv_gpu_format_is_integer_(LnvGpuFormat f)
{
    return f == LNV_GPU_FORMAT_R32_UINT;
}

const LnvGpuFormatInfo *lnv_gpu_format_info(LnvGpuFormat format)
{
    if (format == LNV_GPU_FORMAT_UNDEFINED || format >= LNV_GPU_FORMAT_COUNT_) return NULL;
    return &lnv_gpu_formats_[format];
}

const char *lnv_gpu_backend_name(LnvGpuBackend backend)
{
    switch (backend) {
    case LNV_GPU_BACKEND_AUTO: return "auto";
    case LNV_GPU_BACKEND_D3D11: return "d3d11";
    case LNV_GPU_BACKEND_VULKAN: return "vulkan";
    case LNV_GPU_BACKEND_METAL: return "metal";
    case LNV_GPU_BACKEND_D3D12: return "d3d12";
    case LNV_GPU_BACKEND_GLES3: return "gles3";
    case LNV_GPU_BACKEND_CUSTOM: return "custom";
    default: return "invalid";
    }
}

uint32_t lnv_gpu_vertex_format_size(LnvGpuVertexFormat format)
{
    static const uint32_t sizes[LNV_GPU_VERTEX_FORMAT_COUNT_] = {0, 4, 8, 12, 16, 4, 4, 4, 4};
    return format < LNV_GPU_VERTEX_FORMAT_COUNT_ ? sizes[format] : 0u;
}
