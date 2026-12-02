// Compiles the implementation of the Vulkan Memory Allocator (third_party/vma, unmodified).
// Vulkan entry points come from volk at run time: VMA_STATIC_VULKAN_FUNCTIONS=0 and
// VMA_DYNAMIC_VULKAN_FUNCTIONS=1 are set on the lnv_vma target, and the caller passes
// vkGetInstanceProcAddr/vkGetDeviceProcAddr in VmaVulkanFunctions.
// SPDX-License-Identifier: MIT
#include "volk.h"

#define VMA_IMPLEMENTATION
#include "vk_mem_alloc.h"
