# Third-party libraries built from the unmodified sources in third_party/<dir>/ (MANIFEST.json).
# They use the project's language standards and sanitizers but not its warnings:
# lnv_apply_third_party_defaults().
# SPDX-License-Identifier: MIT

# ---- Vulkan: headers, the volk loader and the Vulkan Memory Allocator (for T1-GPU-03) ----------
# Not on Apple platforms: macOS/iOS use the Metal backend (MoltenVK is not used, 14-dependencies).
if(LNV_ENABLE_GPU AND NOT APPLE)
    add_library(lnv_vulkan_headers INTERFACE)
    target_include_directories(lnv_vulkan_headers SYSTEM INTERFACE
        ${CMAKE_CURRENT_SOURCE_DIR}/vulkan-headers/include)

    # Window-system extensions (VK_USE_PLATFORM_*_KHR) must be defined PUBLIC on lnv_volk, so that
    # volk.c and its users agree on which function pointers exist; T1-GPU-03 chooses them.
    add_library(lnv_volk STATIC volk/volk.c)
    target_include_directories(lnv_volk SYSTEM PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/volk)
    target_compile_definitions(lnv_volk PUBLIC VK_NO_PROTOTYPES)
    target_link_libraries(lnv_volk PUBLIC lnv_vulkan_headers ${CMAKE_DL_LIBS})
    lnv_apply_third_party_defaults(lnv_volk)

    add_library(lnv_vma STATIC vma_impl.cpp)
    target_include_directories(lnv_vma SYSTEM PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/vma/include)
    target_compile_definitions(lnv_vma PUBLIC VMA_STATIC_VULKAN_FUNCTIONS=0 VMA_DYNAMIC_VULKAN_FUNCTIONS=1)
    target_link_libraries(lnv_vma PUBLIC lnv_volk)
    lnv_apply_third_party_defaults(lnv_vma)
endif()
