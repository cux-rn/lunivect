# iconc - makes the icons of a program out of one picture, for lnv_add_app (docs/adr/0024-what-1.0-promises.md, section 5). Built from what
# reads SVG files and from Core and Image alone: it draws without a graphics card.
# SPDX-License-Identifier: MIT

include("${PROJECT_SOURCE_DIR}/src/ext/svg/sources.cmake")
add_executable(iconc iconc_main.c iconc_draw.c iconc_files.c ${LNV_SVG_READER_SOURCES})
target_link_libraries(iconc PRIVATE Lunivect::Core Lunivect::Image)
if(WIN32)
    target_compile_definitions(iconc PRIVATE _CRT_SECURE_NO_WARNINGS)
    target_link_libraries(iconc PRIVATE shell32)
elseif(NOT APPLE)
    target_link_libraries(iconc PRIVATE m)
endif()
lnv_apply_defaults(iconc)
install(TARGETS iconc RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
