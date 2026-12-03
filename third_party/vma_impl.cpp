// Compiles the implementation of the Vulkan Memory Allocator (third_party/vma, unmodified).
// Vulkan entry points are fetched at run time: VMA_STATIC_VULKAN_FUNCTIONS=0 and
// VMA_DYNAMIC_VULKAN_FUNCTIONS=1 are set on the lnv_vma target, and the caller passes
// vkGetInstanceProcAddr/vkGetDeviceProcAddr in VmaVulkanFunctions.
// Only the Vulkan headers are included, not volk.h: seeing volk, VMA would compile its volk
// helpers, which call volk's global symbols (they live in namespace volk, see lnv_volk.h).
// SPDX-License-Identifier: MIT
#include <vulkan/vulkan_core.h>
// VMA needs only the core API. Without this, vk_mem_alloc.h includes <vulkan/vulkan.h>, which with
// the window-system defines lnv_volk exports pulls in <X11/Xlib.h> or <windows.h>.
#ifndef VULKAN_H_
#  define VULKAN_H_ 1
#endif

#define VMA_IMPLEMENTATION
#include "vk_mem_alloc.h"
