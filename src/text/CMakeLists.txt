# Lunivect::Text - font management, shaping, layout, navigation and rasterization (T2-TEXT-01, RFC-0008)
# SPDX-License-Identifier: MIT

set(LNV_TEXT_SOURCES
    text_engine.c
    font_match.c
    font_list.c
    boundaries.c
    cell_width.c
    layout.c
    caret.c
    pieces.c
    raster.c
    color_glyph.c)
if(WIN32)
    list(APPEND LNV_TEXT_SOURCES platform_win.cpp)
elseif(APPLE)
    list(APPEND LNV_TEXT_SOURCES platform_macos.c)
elseif(ANDROID)
    list(APPEND LNV_TEXT_SOURCES platform_android.c)
elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    list(APPEND LNV_TEXT_SOURCES platform_linux.c)
else()
    list(APPEND LNV_TEXT_SOURCES platform_stub.c)
endif()
list(TRANSFORM LNV_TEXT_SOURCES PREPEND "${CMAKE_CURRENT_SOURCE_DIR}/")
set(LNV_TEXT_SOURCES ${LNV_TEXT_SOURCES} PARENT_SCOPE)   # also compiled into liblunivect (LNV_BUILD_SHARED)

# Deterministic float arithmetic in the COLRv1 compositor (ADR-0005 decision 15): disable FP
# contraction on GCC/Clang; MSVC keeps /fp:precise without /fp:contract by default.
if(NOT MSVC)
    set_source_files_properties("${CMAKE_CURRENT_SOURCE_DIR}/color_glyph.c"
        DIRECTORY "${PROJECT_SOURCE_DIR}" "${CMAKE_CURRENT_SOURCE_DIR}"
        PROPERTIES COMPILE_OPTIONS "-ffp-contract=off")
endif()

if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    find_package(Fontconfig QUIET)
    if(TARGET Fontconfig::Fontconfig)
        set(LNV_CONFIG_HAS_FONTCONFIG ON PARENT_SCOPE)
    endif()
endif()

# Settings of the Text sources, for the static module library and for liblunivect.
function(lnv_text_setup target)
    target_compile_definitions(${target} PUBLIC LNV_HAS_TEXT=1)
    target_link_libraries(${target} PRIVATE lnv_freetype lnv_harfbuzz lnv_sheenbidi lnv_unibreak)
    if(WIN32)
        target_link_libraries(${target} PRIVATE dwrite)
    elseif(APPLE)
        target_link_libraries(${target} PRIVATE "-framework CoreText" "-framework CoreGraphics" "-framework CoreFoundation")
    elseif(ANDROID)
        target_link_libraries(${target} PRIVATE dl m)
    elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        target_link_libraries(${target} PRIVATE m)
        if(TARGET Fontconfig::Fontconfig)
            target_compile_definitions(${target} PRIVATE LNV_TEXT_HAS_FONTCONFIG=1)
            target_link_libraries(${target} PRIVATE Fontconfig::Fontconfig)
        endif()
    else()
        target_link_libraries(${target} PRIVATE m)
    endif()
endfunction()

add_library(lunivect_text STATIC ${LNV_TEXT_SOURCES})
add_library(Lunivect::Text ALIAS lunivect_text)
set_target_properties(lunivect_text PROPERTIES EXPORT_NAME Text OUTPUT_NAME lunivect_text)
target_link_libraries(lunivect_text PUBLIC Lunivect::Core)
if(LNV_ENABLE_IMAGE)
    target_link_libraries(lunivect_text PRIVATE Lunivect::Image)
endif()
lnv_text_setup(lunivect_text)
lnv_apply_defaults(lunivect_text)

install(TARGETS lunivect_text EXPORT LunivectTargets
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
