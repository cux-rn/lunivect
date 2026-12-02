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

add_library(lunivect_gpu STATIC ${LNV_GPU_SOURCES})
add_library(Lunivect::GPU ALIAS lunivect_gpu)
set_target_properties(lunivect_gpu PROPERTIES EXPORT_NAME GPU OUTPUT_NAME lunivect_gpu)
target_link_libraries(lunivect_gpu PUBLIC Lunivect::Core)
# Lets lunivect.h include the GPU header only when the module is linked.
target_compile_definitions(lunivect_gpu PUBLIC LNV_HAS_GPU=1)
lnv_apply_defaults(lunivect_gpu)

install(TARGETS lunivect_gpu EXPORT LunivectTargets
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
