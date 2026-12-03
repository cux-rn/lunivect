/* Link and run check for the vendored Vulkan libraries (T1-DEP-01): Vulkan-Headers, volk and the
 * Vulkan Memory Allocator build with the project's compilers and sanitizers, link, and run
 * without a Vulkan driver. With a loader present, volk must load it and report a version.
 * volk is reached through lnv_volk.h only (its globals live in a C++ namespace, see there).
 * SPDX-License-Identifier: MIT */
#include <stdio.h>

#include "lnv_volk.h"
#include "vk_mem_alloc.h"

/* The build must use the vendored headers, not a Vulkan SDK or system copy. */
_Static_assert(VK_HEADER_VERSION == 363, "expected Vulkan-Headers 1.4.363 (third_party/MANIFEST.json)");

int main(void)
{
    PFN_vkGetInstanceProcAddr gipa = NULL;
    VkResult r;
    printf("deps.vulkan: Vulkan-Headers %u.%u.%u\n", VK_API_VERSION_MAJOR(VK_HEADER_VERSION_COMPLETE),
           VK_API_VERSION_MINOR(VK_HEADER_VERSION_COMPLETE), VK_API_VERSION_PATCH(VK_HEADER_VERSION_COMPLETE));

    r = lnv_volk_load_loader(&gipa);
    if (r == VK_SUCCESS) {
        PFN_vkEnumerateInstanceVersion enum_version =
            (PFN_vkEnumerateInstanceVersion)gipa(VK_NULL_HANDLE, "vkEnumerateInstanceVersion");
        uint32_t v = VK_API_VERSION_1_0;
        if (gipa == NULL || gipa(VK_NULL_HANDLE, "vkCreateInstance") == NULL) {
            printf("deps.vulkan: FAILED: the loader was found but vkCreateInstance was not\n");
            return 1;
        }
        if (enum_version != NULL) (void)enum_version(&v);
        printf("deps.vulkan: loader found, instance version %u.%u.%u\n", VK_API_VERSION_MAJOR(v), VK_API_VERSION_MINOR(v),
               VK_API_VERSION_PATCH(v));
    } else if (r == VK_ERROR_INITIALIZATION_FAILED) {
        printf("deps.vulkan: no Vulkan loader on this machine (fine for this test)\n");
    } else {
        printf("deps.vulkan: FAILED: lnv_volk_load_loader returned %d\n", (int)r);
        return 1;
    }

    vmaDestroyAllocator(VK_NULL_HANDLE);   /* a null allocator is a no-op; this proves VMA links */
    printf("deps.vulkan: ok\n");
    return 0;
}
