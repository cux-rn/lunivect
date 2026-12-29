# svgc - turns .svg files into data that a program carries (RFC-0056 §4). Built from what reads the files and Lunivect::Core alone:
# it is there without LNV_ENABLE_SVG, too.
# SPDX-License-Identifier: MIT

include("${PROJECT_SOURCE_DIR}/src/ext/svg/sources.cmake")
add_executable(svgc svgc_main.c ${LNV_SVG_READER_SOURCES})
target_include_directories(svgc PRIVATE "${PROJECT_SOURCE_DIR}/src/ext/svg")
target_link_libraries(svgc PRIVATE Lunivect::Core)
if(WIN32)
    target_compile_definitions(svgc PRIVATE _CRT_SECURE_NO_WARNINGS)
    target_link_libraries(svgc PRIVATE shell32)
elseif(NOT APPLE)
    target_link_libraries(svgc PRIVATE m)
endif()
lnv_apply_defaults(svgc)
install(TARGETS svgc RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
