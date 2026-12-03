/*
 * Lunivect's access to volk (third_party/volk, unmodified), built by volk_impl.cpp.
 * SPDX-License-Identifier: MIT
 *
 * volk normally defines one global function pointer per Vulkan command (vkCreateDevice, ...).
 * Inside a host application that links the Vulkan loader itself, those globals would collide
 * with the loader's functions of the same name. volk_impl.cpp therefore compiles volk as C++
 * inside `namespace volk` (VOLK_NAMESPACE), and Lunivect calls Vulkan only through per-object
 * function tables (VolkInstanceTable, VolkDeviceTable) loaded with the functions below.
 * C code includes this header instead of calling volk's global symbols, which do not exist.
 */
#ifndef LUNIVECT_THIRD_PARTY_LNV_VOLK_H
#define LUNIVECT_THIRD_PARTY_LNV_VOLK_H

#include "volk.h"

/* volk included vulkan_core.h and the window-system headers of this build itself, with the
 * platform types forward-declared. Mark <vulkan/vulkan.h> as included so that headers which
 * include it on their own (vk_mem_alloc.h) do not pull in <X11/Xlib.h>, <windows.h> and friends. */
#ifndef VULKAN_H_
#  define VULKAN_H_ 1
#endif

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Load the system Vulkan loader once per process (thread-safe) and return its
 * vkGetInstanceProcAddr through `out` (NULL when there is no loader).
 * @return VK_SUCCESS or VK_ERROR_INITIALIZATION_FAILED.
 */
VkResult lnv_volk_load_loader(PFN_vkGetInstanceProcAddr *out);

/**
 * Fill `instance_table` (if not NULL) for `instance` and `device_table` (if not NULL) for
 * `device`, resolving through `get_instance_proc_addr`. Thread-safe. Unsupported commands are NULL.
 */
void lnv_volk_load_tables(PFN_vkGetInstanceProcAddr get_instance_proc_addr, VkInstance instance, VkDevice device,
                          struct VolkInstanceTable *instance_table, struct VolkDeviceTable *device_table);

#ifdef __cplusplus
}
#endif

#endif /* LUNIVECT_THIRD_PARTY_LNV_VOLK_H */
