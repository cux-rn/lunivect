# Lunivect::App - the Standalone main loop: windows, swapchains, frame scheduling (T1-APP-01, RFC-0003)
# SPDX-License-Identifier: MIT
#
# Phase 1 App drives GPU directly; from Phase 2 it reaches the GPU through UI (tools/checks/modules.json:
# app -> platform, ui -> render2d -> gpu).

set(LNV_APP_SOURCES app.c app_ios.c app_menu_bridge.c drag_image.c window_material.c window_color.c)
if(WIN32)
    list(APPEND LNV_APP_SOURCES a11y_win32.cpp a11y_name.c)
else()
    list(APPEND LNV_APP_SOURCES a11y_stub.c)
    if(APPLE OR ANDROID)       # RFC-0059: the same for the three of them; the tests compile it everywhere
        list(APPEND LNV_APP_SOURCES a11y_name.c a11y_tree.c)
    endif()
    if(CMAKE_SYSTEM_NAME STREQUAL "iOS")
        list(APPEND LNV_APP_SOURCES a11y_ios.m)
    elseif(APPLE)
        list(APPEND LNV_APP_SOURCES a11y_macos.m)
    elseif(ANDROID)
        list(APPEND LNV_APP_SOURCES a11y_shot.c a11y_android.c pipelines.c)
    endif()
endif()
list(TRANSFORM LNV_APP_SOURCES PREPEND "${CMAKE_CURRENT_SOURCE_DIR}/")
set(LNV_APP_SOURCES ${LNV_APP_SOURCES} PARENT_SCOPE)   # also compiled into liblunivect (LNV_BUILD_SHARED)

# Settings of the App sources, for the static module library and for liblunivect.
function(lnv_app_setup target)
    target_compile_definitions(${target} PUBLIC LNV_HAS_APP=1)
    if(WIN32)
        target_link_libraries(${target} PRIVATE ole32 oleaut32 uuid)
    elseif(APPLE AND NOT IOS)
        target_link_libraries(${target} PRIVATE "-framework AppKit" "-framework Foundation" "-lobjc")
    endif()
endfunction()

add_library(lunivect_app STATIC ${LNV_APP_SOURCES})
add_library(Lunivect::App ALIAS lunivect_app)
set_target_properties(lunivect_app PROPERTIES EXPORT_NAME App OUTPUT_NAME lunivect_app)
target_link_libraries(lunivect_app PUBLIC Lunivect::Platform Lunivect::UI)
lnv_app_setup(lunivect_app)
lnv_apply_defaults(lunivect_app)

install(TARGETS lunivect_app EXPORT LunivectTargets
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
