# lnv_add_svg: .svg files that are part of a program (RFC-0056 §4, docs/guides/03-ui-and-themes.md, 3.21).
# SPDX-License-Identifier: MIT

# lnv_add_svg(<target> HEADER <icons.h> FILES <a.svg>... [PREFIX <app_icon_>] [CURRENT <black>] [ALLOW <text> <filter>...])
#
#   Compiles the files into <target>, which has to be made in the same CMakeLists.txt and to link Lunivect::Render2D, Lunivect::UI,
#   Lunivect::App or Lunivect::Lunivect. `#include "icons.h"` then has a function for each file, named after it:
#       LnvResult app_icon_arrow_left(LnvContext *ctx, LnvDrawing **out_drawing);   for arrow-left.svg
#   HEADER   the name of the header, without folders
#   PREFIX   what the functions begin with; svg_ if it is not given
#   CURRENT  whatever has this color gets the color of the text instead: for icons that are black
#   ALLOW    what may be missing in the picture (`svgc --help` has the list). Without it the build stops at the first file with
#            something that Lunivect does not draw, and says where it is.
#
# The program svgc does it while the project is built. When that is for another system (Android, iOS), svgc has to be one for this
# computer. LNV_HOST_TOOLS=ON builds that, too (LunivectHostTools.cmake); or build or install Lunivect here and configure with
# -DLNV_SVGC=<path to svgc>.
function(lnv_add_svg target)
    cmake_parse_arguments(PARSE_ARGV 1 arg "" "HEADER;PREFIX;CURRENT" "FILES;ALLOW")
    if(NOT TARGET ${target})
        message(FATAL_ERROR "lnv_add_svg: there is no target ${target}")
    endif()
    if(NOT arg_FILES OR NOT arg_HEADER OR arg_UNPARSED_ARGUMENTS OR arg_KEYWORDS_MISSING_VALUES)
        message(FATAL_ERROR "lnv_add_svg(${target}): it needs HEADER and FILES, and knows PREFIX, CURRENT and ALLOW; "
                            "not understood: ${arg_UNPARSED_ARGUMENTS} ${arg_KEYWORDS_MISSING_VALUES}")
    endif()
    if(NOT arg_HEADER MATCHES "^[A-Za-z0-9_.-]+\\.h$")
        message(FATAL_ERROR "lnv_add_svg(${target}): HEADER ${arg_HEADER}: a name like icons.h, without folders")
    endif()

    if(LNV_SVGC)
        set(tool "${LNV_SVGC}")
    elseif(CMAKE_CROSSCOMPILING)
        message(FATAL_ERROR "lnv_add_svg(${target}): this is built for another system, so it needs the svgc of a Lunivect that was built "
                            "for this computer: configure with -DLNV_HOST_TOOLS=ON or with -DLNV_SVGC=<path to svgc>")
    elseif(TARGET svgc)
        set(tool svgc)
    else()
        message(FATAL_ERROR "lnv_add_svg(${target}): the program svgc was not found: configure with -DLNV_SVGC=<path to svgc>")
    endif()

    set(files)
    foreach(file IN LISTS arg_FILES)
        get_filename_component(file "${file}" ABSOLUTE)
        if(NOT EXISTS "${file}")
            message(FATAL_ERROR "lnv_add_svg(${target}): there is no ${file}")
        endif()
        list(APPEND files "${file}")
    endforeach()
    get_filename_component(name "${arg_HEADER}" NAME_WLE)
    set(dir "${CMAKE_CURRENT_BINARY_DIR}/lnv_svg/${target}")
    set(out "${dir}/${name}.c")
    set(header "${dir}/${arg_HEADER}")
    set(list "${dir}/${name}.txt")
    file(MAKE_DIRECTORY "${dir}")
    list(JOIN files "\n" lines)
    file(GENERATE OUTPUT "${list}" CONTENT "${lines}\n")     # a command line has no room for a thousand icons
    set(options)
    if(arg_PREFIX)
        list(APPEND options --prefix "${arg_PREFIX}")
    endif()
    if(arg_CURRENT)
        list(APPEND options --current "${arg_CURRENT}")
    endif()
    if(arg_ALLOW)
        list(JOIN arg_ALLOW "," allow)
        list(APPEND options --allow "${allow}")
    endif()
    add_custom_command(OUTPUT "${out}" "${header}"
        COMMAND ${tool} build "@${list}" -o "${out}" --header "${header}" ${options}
        DEPENDS ${tool} "${list}" ${files}
        COMMENT "Compiling .svg files into ${arg_HEADER}"
        VERBATIM)
    target_sources(${target} PRIVATE "${out}" "${header}")
    target_include_directories(${target} PRIVATE "${dir}")
endfunction()
