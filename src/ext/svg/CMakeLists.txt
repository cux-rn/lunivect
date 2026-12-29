# Lunivect::Ext::Svg - reads SVG files and makes drawings of them (RFC-0056, ADR-0023)
# SPDX-License-Identifier: MIT

include(sources.cmake)
set(LNV_SVG_SOURCES ${LNV_SVG_READER_SOURCES} "${CMAKE_CURRENT_SOURCE_DIR}/svg_load.c")
set(LNV_SVG_SOURCES ${LNV_SVG_SOURCES} PARENT_SCOPE) # also compiled into liblunivect

function(lnv_svg_setup target)
    target_compile_definitions(${target} PUBLIC LNV_HAS_SVG=1)
    if(NOT WIN32 AND NOT APPLE)
        target_link_libraries(${target} PRIVATE m)
    endif()
endfunction()

add_library(lunivect_ext_svg STATIC ${LNV_SVG_SOURCES})
add_library(Lunivect::Ext::Svg ALIAS lunivect_ext_svg)
set_target_properties(lunivect_ext_svg PROPERTIES
    EXPORT_NAME ExtSvg
    OUTPUT_NAME lunivect_ext_svg)
target_link_libraries(lunivect_ext_svg PUBLIC Lunivect::Render2D)
lnv_svg_setup(lunivect_ext_svg)
lnv_apply_defaults(lunivect_ext_svg)

install(TARGETS lunivect_ext_svg EXPORT LunivectTargets
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
