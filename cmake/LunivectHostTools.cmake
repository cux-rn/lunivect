# svgc, layoutc and iconc for this computer, when Lunivect itself is built for another system (Android, iOS).
# SPDX-License-Identifier: MIT

# lnv_configure_host_tools()
#
#   lnv_add_svg, lnv_add_app and what compiles .lnvl files need a program that runs here. With LNV_HOST_TOOLS a second, small build of this
#   source tree (Core and the tools, nothing else) in <build>/host-tools makes them, and LNV_SVGC, LNV_LAYOUTC and LNV_ICONC say where they
#   are. iconc is made when something asks for an icon: it needs the module Image, too.
#   Whoever has the tools already sets LNV_SVGC and LNV_LAYOUTC; nothing is built then. Without a compiler for this computer there
#   are no tools: a line says so, and what needs them is left out, or stops with a message that names LNV_SVGC.
function(lnv_configure_host_tools)
    if(NOT CMAKE_CROSSCOMPILING OR NOT LNV_HOST_TOOLS OR (LNV_SVGC AND LNV_LAYOUTC))
        return()
    endif()
    set(dir "${CMAKE_BINARY_DIR}/host-tools")
    if(CMAKE_HOST_WIN32)
        set(suffix ".exe")
    else()
        set(suffix "")
    endif()
    # The variables that say for what this build is do not apply to the other one.
    set(clean "${CMAKE_COMMAND}" -E env --unset=SDKROOT --unset=IPHONEOS_DEPLOYMENT_TARGET)
    set(options "-DCMAKE_BUILD_TYPE=Release" "-DLNV_BUILD_TESTS=OFF" "-DLNV_BUILD_EXAMPLES=OFF" "-DLNV_BUILD_BENCHMARKS=OFF" "-DLNV_BUILD_APPS=OFF")
    foreach(module IN ITEMS GPU RENDER2D PLATFORM APP TEXT ANIMATION UI INSPECT LAYOUT AUDIO MEDIA GAME2D RENDER3D SCENE3D MODEL_IMPORT VIEWPORT3D)
        list(APPEND options "-DLNV_ENABLE_${module}=OFF")
    endforeach()
    list(APPEND options "-DLNV_AUDIO_STRETCH=OFF")
    execute_process(
        COMMAND ${clean} "${CMAKE_COMMAND}" -S "${PROJECT_SOURCE_DIR}" -B "${dir}" -G "${CMAKE_GENERATOR}" "-DCMAKE_MAKE_PROGRAM=${CMAKE_MAKE_PROGRAM}" ${options}
        RESULT_VARIABLE failed OUTPUT_VARIABLE text ERROR_VARIABLE text)
    if(failed)
        file(WRITE "${CMAKE_BINARY_DIR}/host-tools.log" "${text}")
        message(STATUS "Lunivect: no compiler for this computer, so svgc and layoutc are not built (${CMAKE_BINARY_DIR}/host-tools.log)")
        return()
    endif()
    set(svgc "${dir}/tools/svgc/svgc${suffix}")
    set(layoutc "${dir}/tools/layoutc/layoutc${suffix}")
    # Always looked at, so that a change to a tool counts here, too; it is done at once when there is none.
    add_custom_target(lnv_host_tools
        COMMAND ${clean} "${CMAKE_COMMAND}" --build "${dir}" --target svgc layoutc
        BYPRODUCTS "${svgc}" "${layoutc}"
        COMMENT "Building svgc and layoutc for this computer"
        USES_TERMINAL VERBATIM)
    set(iconc "${dir}/tools/iconc/iconc${suffix}")
    add_custom_target(lnv_host_iconc
        COMMAND ${clean} "${CMAKE_COMMAND}" --build "${dir}" --target iconc
        BYPRODUCTS "${iconc}"
        COMMENT "Building iconc for this computer"
        USES_TERMINAL VERBATIM)
    add_dependencies(lnv_host_iconc lnv_host_tools)      # never two builds in one folder at a time
    if(NOT LNV_ICONC)
        set(LNV_ICONC "${iconc}" PARENT_SCOPE)
    endif()
    set(LNV_SVGC "${svgc}" PARENT_SCOPE)
    set(LNV_LAYOUTC "${layoutc}" PARENT_SCOPE)
    message(STATUS "Lunivect: svgc and layoutc for this computer are built in ${dir}")
endfunction()
