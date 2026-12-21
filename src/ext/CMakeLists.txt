# Lunivect::Ext - optional Phase 5 extension widgets (RFC-0023 §12, T5-EXT-01)
# SPDX-License-Identifier: MIT

set(LNV_EXT_SOURCES
    ext_register.c
    code_editor_buf.c)
list(TRANSFORM LNV_EXT_SOURCES PREPEND "${CMAKE_CURRENT_SOURCE_DIR}/")
set(LNV_EXT_SOURCES ${LNV_EXT_SOURCES} PARENT_SCOPE) # also compiled into liblunivect

function(lnv_ext_setup target)
    target_compile_definitions(${target} PUBLIC LNV_HAS_EXT=1)
endfunction()

add_library(lunivect_ext STATIC ${LNV_EXT_SOURCES})
add_library(Lunivect::Ext ALIAS lunivect_ext)
set_target_properties(lunivect_ext PROPERTIES
    EXPORT_NAME Ext
    OUTPUT_NAME lunivect_ext)
target_link_libraries(lunivect_ext PUBLIC Lunivect::UI)
lnv_ext_setup(lunivect_ext)
lnv_apply_defaults(lunivect_ext)

install(TARGETS lunivect_ext EXPORT LunivectTargets
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
