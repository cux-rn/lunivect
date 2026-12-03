# Third-party libraries built from the unmodified sources in third_party/<dir>/ (MANIFEST.json).
# They use the project's language standards and sanitizers but not its warnings:
# lnv_apply_third_party_defaults().
# SPDX-License-Identifier: MIT

# ---- Vulkan: headers, the volk loader and the Vulkan Memory Allocator (T1-GPU-03) --------------
# Not on Apple platforms: macOS/iOS use the Metal backend (MoltenVK is not used, 14-dependencies).
if(LNV_ENABLE_GPU AND NOT APPLE)
    # Public: lunivect/gpu_vulkan.h includes <vulkan/vulkan_core.h>. Installed under
    # include/lunivect/third_party so that it cannot shadow a system or SDK copy by accident.
    add_library(lnv_vulkan_headers INTERFACE)
    target_include_directories(lnv_vulkan_headers SYSTEM INTERFACE
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/vulkan-headers/include>
        $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}/lunivect/third_party>)

    # volk_impl.cpp compiles volk.c as C++ inside namespace volk (no global vk* symbols that could
    # collide with a loader the host links) and provides lnv_volk.h; users call Vulkan through
    # volk's per-instance/per-device tables only.
    # Window-system extensions are defined PUBLIC so that volk and its users agree on the layout of
    # those tables. volk forward-declares the platform types, so no system headers are needed.
    add_library(lnv_volk STATIC volk_impl.cpp)
    target_include_directories(lnv_volk SYSTEM PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/volk>
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}>)
    target_compile_definitions(lnv_volk PUBLIC VK_NO_PROTOTYPES)
    if(WIN32)
        target_compile_definitions(lnv_volk PUBLIC VK_USE_PLATFORM_WIN32_KHR)
    elseif(ANDROID)
        target_compile_definitions(lnv_volk PUBLIC VK_USE_PLATFORM_ANDROID_KHR)
    elseif(UNIX)
        target_compile_definitions(lnv_volk PUBLIC VK_USE_PLATFORM_XLIB_KHR VK_USE_PLATFORM_WAYLAND_KHR)
    endif()
    target_link_libraries(lnv_volk PUBLIC lnv_vulkan_headers ${CMAKE_DL_LIBS})
    lnv_apply_third_party_defaults(lnv_volk)

    add_library(lnv_vma STATIC vma_impl.cpp)
    target_include_directories(lnv_vma SYSTEM PUBLIC $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/vma/include>)
    target_compile_definitions(lnv_vma PUBLIC VMA_STATIC_VULKAN_FUNCTIONS=0 VMA_DYNAMIC_VULKAN_FUNCTIONS=1)
    target_link_libraries(lnv_vma PUBLIC lnv_volk)
    lnv_apply_third_party_defaults(lnv_vma)

    # Lunivect::GPU links these; a static Lunivect::GPU needs them in the export set too.
    install(TARGETS lnv_vulkan_headers lnv_volk lnv_vma EXPORT LunivectTargets
        ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
        LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
        RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
    install(DIRECTORY vulkan-headers/include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/lunivect/third_party)
endif()

# ---- SDL3: the desktop platform backend (T1-PLAT-01, ADR-0004) ---------------------------------
# A static library with only what the platform layer uses: video (windows, events, keyboard and
# mouse, text input, clipboard, drag and drop) and file dialogs. Audio is miniaudio's (Audio
# module), SDL_GPU and SDL_Render are not used (Lunivect has its own RHI), and gamepads, haptics,
# sensors and cameras are off until a module needs them. Android and iOS get their own backends
# (11-cross-platform §3), so SDL is not built there.
if(WIN32 OR APPLE OR (UNIX AND NOT ANDROID))
    set(_lnv_sdl_default ON)
else()
    set(_lnv_sdl_default OFF)
endif()
option(LNV_PLATFORM_SDL3 "SDL3 platform backend (desktop)" ${_lnv_sdl_default})
if(LNV_PLATFORM_SDL3)
    if(ANDROID OR IOS)
        message(FATAL_ERROR "LNV_PLATFORM_SDL3 is for desktop platforms; Android and iOS have their own backends.")
    endif()
    foreach(_lnv_opt SDL_SHARED SDL_TEST_LIBRARY SDL_TESTS SDL_EXAMPLES SDL_INSTALL SDL_INSTALL_DOCS SDL_AUDIO SDL_GPU SDL_RENDER
                     SDL_CAMERA SDL_JOYSTICK SDL_HAPTIC SDL_HIDAPI SDL_SENSOR SDL_OPENGL SDL_OPENGLES)
        set(${_lnv_opt} OFF CACHE BOOL "set by Lunivect (third_party/CMakeLists.txt)" FORCE)
    endforeach()
    set(SDL_STATIC ON CACHE BOOL "set by Lunivect (third_party/CMakeLists.txt)" FORCE)
    if(LNV_BUILD_SHARED)
        set(SDL_STATIC_PIC ON CACHE BOOL "set by Lunivect: linked into liblunivect" FORCE)
    endif()
    # Inside Lunivect's repository `git describe` would describe Lunivect, not SDL.
    set(SDL_REVISION "SDL-3.4.22 (vendored by Lunivect)" CACHE STRING "set by Lunivect (third_party/CMakeLists.txt)" FORCE)
    add_subdirectory(SDL3 EXCLUDE_FROM_ALL)
    # SDL keeps its own language level and warnings (it relies on GNU extensions on Linux); only
    # the sanitizers are shared, so that sanitizer builds instrument it too.
    lnv_apply_sanitizers(SDL3-static)
endif()

# ---- Wuffs: PNG and JPEG decoding (T1-IMG-01, ADR-0011) ------------------------------------------
# Only an include path: src/image/image.c compiles the single-file C release itself, with every
# Wuffs function static. SYSTEM keeps the project's warning flags off the third-party code.
if(LNV_ENABLE_IMAGE)
    add_library(lnv_wuffs INTERFACE)
    target_include_directories(lnv_wuffs SYSTEM INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}/wuffs/release/c")
endif()
