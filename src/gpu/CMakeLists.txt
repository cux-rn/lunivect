# Lunivect::GPU - RHI common layer (backends: T1-GPU-02 D3D11, T1-GPU-03 Vulkan)
# SPDX-License-Identifier: MIT

set(LNV_GPU_SOURCES
    common/format.c
    common/device.c
    common/resources.c
    common/commands.c
    common/swapchain.c)

if(LNV_BUILD_SHARED)
    # Each module needs its own export macro before modules can be separate DLLs (TECH_DEBT TD-006).
    message(FATAL_ERROR "LNV_BUILD_SHARED supports Core only for now; configure with -DLNV_ENABLE_GPU=OFF.")
endif()

# Backends. D3D11 needs only the Windows SDK (d3d11, dxgi, dxguid are system libraries).
if(WIN32)
    option(LNV_GPU_D3D11 "Direct3D 11 backend" ON)
else()
    set(LNV_GPU_D3D11 OFF CACHE BOOL "Direct3D 11 backend (Windows only)" FORCE)
endif()
if(LNV_GPU_D3D11)
    list(APPEND LNV_GPU_SOURCES d3d11/d3d11.c)
endif()
# Vulkan: built wherever third_party/ provides volk and VMA (Windows, Linux, Android). It needs no
# SDK at build time; at run time a Vulkan loader and driver (or lavapipe) must be installed.
if(TARGET lnv_vma)
    option(LNV_GPU_VULKAN "Vulkan backend" ON)
else()
    set(LNV_GPU_VULKAN OFF CACHE BOOL "Vulkan backend (not on Apple platforms)" FORCE)
endif()
if(LNV_GPU_VULKAN)
    list(APPEND LNV_GPU_SOURCES vulkan/vulkan.c)
endif()

add_library(lunivect_gpu STATIC ${LNV_GPU_SOURCES})
add_library(Lunivect::GPU ALIAS lunivect_gpu)
set_target_properties(lunivect_gpu PROPERTIES EXPORT_NAME GPU OUTPUT_NAME lunivect_gpu)
target_link_libraries(lunivect_gpu PUBLIC Lunivect::Core)
# Lets lunivect.h include the GPU header only when the module is linked.
target_compile_definitions(lunivect_gpu PUBLIC LNV_HAS_GPU=1)
if(LNV_GPU_D3D11)
    target_compile_definitions(lunivect_gpu PRIVATE LNV_GPU_HAS_D3D11=1)
    target_link_libraries(lunivect_gpu PUBLIC d3d11 dxgi dxguid)
endif()
if(LNV_GPU_VULKAN)
    target_compile_definitions(lunivect_gpu PRIVATE LNV_GPU_HAS_VULKAN=1)
    # lunivect/gpu_vulkan.h includes <vulkan/vulkan_core.h>: the headers are part of the interface.
    target_link_libraries(lunivect_gpu PUBLIC lnv_vulkan_headers PRIVATE lnv_vma)
endif()
lnv_apply_defaults(lunivect_gpu)

install(TARGETS lunivect_gpu EXPORT LunivectTargets
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
