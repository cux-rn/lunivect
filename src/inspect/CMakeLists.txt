# Lunivect::Inspect - read-only UI tree text and JSON snapshots (T5-DEV-01, RFC-0026 §8.0)
# SPDX-License-Identifier: MIT

set(LNV_INSPECT_SOURCES
    inspect.c)
list(TRANSFORM LNV_INSPECT_SOURCES PREPEND "${CMAKE_CURRENT_SOURCE_DIR}/")
set(LNV_INSPECT_SOURCES ${LNV_INSPECT_SOURCES} PARENT_SCOPE) # also compiled into liblunivect (LNV_BUILD_SHARED)

function(lnv_inspect_setup target)
    target_compile_definitions(${target} PUBLIC LNV_HAS_INSPECT=1)
    if(NOT WIN32 AND NOT APPLE)
        target_link_libraries(${target} PRIVATE m)
    endif()
endfunction()

add_library(lunivect_inspect STATIC ${LNV_INSPECT_SOURCES})
add_library(Lunivect::Inspect ALIAS lunivect_inspect)
set_target_properties(lunivect_inspect PROPERTIES EXPORT_NAME Inspect OUTPUT_NAME lunivect_inspect)
target_link_libraries(lunivect_inspect PUBLIC Lunivect::UI)
lnv_inspect_setup(lunivect_inspect)
lnv_apply_defaults(lunivect_inspect)

install(TARGETS lunivect_inspect EXPORT LunivectTargets
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
