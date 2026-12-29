# Lunivect::Ext::Viewport3D - the widget that shows an LnvScene3D (T6-VAL-01, RFC-0024 section 5)
# SPDX-License-Identifier: MIT

set(LNV_VIEWPORT3D_SOURCES viewport3d.c)
list(TRANSFORM LNV_VIEWPORT3D_SOURCES PREPEND "${CMAKE_CURRENT_SOURCE_DIR}/")
set(LNV_VIEWPORT3D_SOURCES ${LNV_VIEWPORT3D_SOURCES} PARENT_SCOPE) # also compiled into liblunivect

function(lnv_viewport3d_setup target)
    target_compile_definitions(${target} PUBLIC LNV_HAS_VIEWPORT3D=1)
    if(NOT WIN32 AND NOT APPLE)
        target_link_libraries(${target} PRIVATE m)
    endif()
endfunction()

add_library(lunivect_ext_viewport3d STATIC ${LNV_VIEWPORT3D_SOURCES})
add_library(Lunivect::Ext::Viewport3D ALIAS lunivect_ext_viewport3d)
set_target_properties(lunivect_ext_viewport3d PROPERTIES
    EXPORT_NAME ExtViewport3D
    OUTPUT_NAME lunivect_ext_viewport3d)
target_link_libraries(lunivect_ext_viewport3d PUBLIC Lunivect::UI Lunivect::Scene3D)
lnv_viewport3d_setup(lunivect_ext_viewport3d)
lnv_apply_defaults(lunivect_ext_viewport3d)

install(TARGETS lunivect_ext_viewport3d EXPORT LunivectTargets
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
