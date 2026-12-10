# Lunivect::Platform - windows, events, input methods, clipboard, file dialogs (T1-PLAT-01, RFC-0002)
# SPDX-License-Identifier: MIT

set(LNV_PLATFORM_SOURCES
    platform.c
    raw_input.c
    backend_host.c)
if(WIN32)
    list(APPEND LNV_PLATFORM_SOURCES raw_input_win32.c)
endif()
# SDL3 backend wherever third_party/ builds SDL (desktop platforms, LNV_PLATFORM_SDL3).
if(TARGET SDL3::SDL3-static)
    list(APPEND LNV_PLATFORM_SOURCES backend_sdl3.c)
endif()
list(TRANSFORM LNV_PLATFORM_SOURCES PREPEND "${CMAKE_CURRENT_SOURCE_DIR}/")
set(LNV_PLATFORM_SOURCES ${LNV_PLATFORM_SOURCES} PARENT_SCOPE)   # also compiled into liblunivect (LNV_BUILD_SHARED)

# Settings of the Platform sources, for the static module library and for liblunivect.
# `sdl_link` is how SDL3 is linked: the static module library links it build-only (an installed
# static Lunivect::Platform needs SDL3 from its user, KNOWN_ISSUES KI-024); liblunivect contains it.
function(lnv_platform_setup target sdl_link)
    target_compile_definitions(${target} PUBLIC LNV_HAS_PLATFORM=1)
    if(TARGET SDL3::SDL3-static)
        target_compile_definitions(${target} PRIVATE LNV_PLATFORM_HAS_SDL3=1)
        target_link_libraries(${target} PRIVATE ${sdl_link})
        if(WIN32)
            target_link_libraries(${target} PRIVATE comctl32 dwmapi)
        endif()
    endif()
endfunction()

add_library(lunivect_platform STATIC ${LNV_PLATFORM_SOURCES})
add_library(Lunivect::Platform ALIAS lunivect_platform)
set_target_properties(lunivect_platform PROPERTIES EXPORT_NAME Platform OUTPUT_NAME lunivect_platform)
target_link_libraries(lunivect_platform PUBLIC Lunivect::Core)
lnv_platform_setup(lunivect_platform "$<BUILD_INTERFACE:SDL3::SDL3-static>")
lnv_apply_defaults(lunivect_platform)

install(TARGETS lunivect_platform EXPORT LunivectTargets
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
