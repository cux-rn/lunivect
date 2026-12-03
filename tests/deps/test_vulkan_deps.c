/* Link and run check for the vendored Vulkan libraries (T1-DEP-01): Vulkan-Headers, volk and the
 * Vulkan Memory Allocator build with the project's compilers and sanitizers, link, and run
 * without a Vulkan driver. With a loader present, volk must load it and report a version.
 * SPDX-License-Identifier: MIT */
#include <stdio.h>

#include "volk.h"
#include "vk_mem_alloc.h"

/* The build must use the vendored headers, not a Vulkan SDK or system copy. */
_Static_assert(VK_HEADER_VERSION == 363, "expected Vulkan-Headers 1.4.363 (third_party/MANIFEST.json)");

int main(void)
{
    printf("deps.vulkan: Vulkan-Headers %u.%u.%u\n", VK_API_VERSION_MAJOR(VK_HEADER_VERSION_COMPLETE),
           VK_API_VERSION_MINOR(VK_HEADER_VERSION_COMPLETE), VK_API_VERSION_PATCH(VK_HEADER_VERSION_COMPLETE));

    VkResult r = volkInitialize();
    if (r == VK_SUCCESS) {
        uint32_t v = volkGetInstanceVersion();
        printf("deps.vulkan: loader found, instance version %u.%u.%u\n", VK_API_VERSION_MAJOR(v),
               VK_API_VERSION_MINOR(v), VK_API_VERSION_PATCH(v));
        if (v == 0 || vkGetInstanceProcAddr == NULL) {
            printf("deps.vulkan: FAILED: volk loaded the loader but found no entry points\n");
            return 1;
        }
        volkFinalize();
    } else if (r == VK_ERROR_INITIALIZATION_FAILED) {
        printf("deps.vulkan: no Vulkan loader on this machine (fine for this test)\n");
    } else {
        printf("deps.vulkan: FAILED: volkInitialize returned %d\n", (int)r);
        return 1;
    }

    vmaDestroyAllocator(VK_NULL_HANDLE);   /* a null allocator is a no-op; this proves VMA links */
    printf("deps.vulkan: ok\n");
    return 0;
}
