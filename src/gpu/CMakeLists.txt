# Lunivect::GPU - RHI common layer (backends: T1-GPU-02 D3D11, T1-GPU-03 Vulkan, T2-MTL-01 Metal)
# SPDX-License-Identifier: MIT

set(LNV_GPU_SOURCES
    common/format.c
    common/device.c
    common/resources.c
    common/commands.c
    common/swapchain.c
    common/recovery.c)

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
# Metal: built on Apple platforms (macOS / iOS; ADR-0012 Objective-C + MRC).
if(APPLE)
    option(LNV_GPU_METAL "Metal backend" ON)
else()
    set(LNV_GPU_METAL OFF CACHE BOOL "Metal backend (Apple platforms only)" FORCE)
endif()
if(LNV_GPU_METAL)
    list(APPEND LNV_GPU_SOURCES metal/metal.m)
endif()

list(TRANSFORM LNV_GPU_SOURCES PREPEND "${CMAKE_CURRENT_SOURCE_DIR}/")
set(LNV_GPU_SOURCES ${LNV_GPU_SOURCES} PARENT_SCOPE)   # also compiled into liblunivect (LNV_BUILD_SHARED)

# Settings of the GPU sources, for the static module library and for liblunivect.
function(lnv_gpu_setup target)
    # Lets lunivect.h include the GPU header only when the module is linked.
    target_compile_definitions(${target} PUBLIC LNV_HAS_GPU=1)
    if(LNV_GPU_D3D11)
        target_compile_definitions(${target} PRIVATE LNV_GPU_HAS_D3D11=1)
        target_link_libraries(${target} PUBLIC d3d11 dxgi dxguid)
    endif()
    if(LNV_GPU_VULKAN)
        target_compile_definitions(${target} PRIVATE LNV_GPU_HAS_VULKAN=1)
        # lunivect/gpu_vulkan.h includes <vulkan/vulkan_core.h>: the headers are part of the interface.
        target_link_libraries(${target} PUBLIC lnv_vulkan_headers PRIVATE lnv_vma)
        if(ANDROID)
            target_link_libraries(${target} PRIVATE android)
        endif()
    endif()
    if(LNV_GPU_METAL)
        target_compile_definitions(${target} PRIVATE LNV_GPU_HAS_METAL=1)
        target_link_libraries(${target} PUBLIC "-framework Metal" "-framework QuartzCore" "-framework Foundation")
    endif()
endfunction()

add_library(lunivect_gpu STATIC ${LNV_GPU_SOURCES})
add_library(Lunivect::GPU ALIAS lunivect_gpu)
set_target_properties(lunivect_gpu PROPERTIES EXPORT_NAME GPU OUTPUT_NAME lunivect_gpu)
target_link_libraries(lunivect_gpu PUBLIC Lunivect::Core)
lnv_gpu_setup(lunivect_gpu)
lnv_apply_defaults(lunivect_gpu)

install(TARGETS lunivect_gpu EXPORT LunivectTargets
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
