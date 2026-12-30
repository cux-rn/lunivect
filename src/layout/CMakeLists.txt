# Lunivect Layout v1 module (RFC-0015, T3-LAY-01/02/03).
# - Lunivect::LayoutSyntax (Core-only): syntax/, sema/, binary/ (no UI/GPU/Render2D/Text/Animation deps).
# - Lunivect::Layout (depends on Lunivect::UI): runtime loader, bounded binding VM, differential hot reload.
# SPDX-License-Identifier: MIT

set(LNV_LAYOUT_SYNTAX_SOURCES
    syntax/lnvl_lexer.c
    syntax/lnvl_parser.c
    syntax/lnvl_ast.c
    syntax/lnvl_format.c
    sema/generated/layout_schema_tables.c
    sema/lnvl_schema_app.c
    sema/lnvl_schema_json.c
    sema/lnvl_bind.c
    sema/lnvl_sema_values.c
    sema/lnvl_sema_machine.c
    sema/lnvl_sema.c
    binary/lnvl_binary.c)

# The check of state machines reads a few lines of a layout: small matters more than fast.
set_source_files_properties(${CMAKE_CURRENT_SOURCE_DIR}/sema/lnvl_sema_machine.c PROPERTIES COMPILE_OPTIONS
    "$<$<AND:$<C_COMPILER_ID:MSVC>,$<CONFIG:Release>>:/Os>;$<$<AND:$<C_COMPILER_ID:GNU,Clang,AppleClang>,$<CONFIG:Release>>:-Os>")
add_library(lunivect_layout_syntax STATIC ${LNV_LAYOUT_SYNTAX_SOURCES})
add_library(Lunivect::LayoutSyntax ALIAS lunivect_layout_syntax)
set_target_properties(lunivect_layout_syntax PROPERTIES
    EXPORT_NAME LayoutSyntax
    OUTPUT_NAME lunivect_layout_syntax)
target_include_directories(lunivect_layout_syntax PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/syntax>
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/sema>
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/binary>)
target_link_libraries(lunivect_layout_syntax PUBLIC Lunivect::Core)
if(NOT WIN32)
    target_link_libraries(lunivect_layout_syntax PRIVATE m)
endif()
lnv_apply_defaults(lunivect_layout_syntax)
install(TARGETS lunivect_layout_syntax EXPORT LunivectTargets
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})

if(LNV_ENABLE_LAYOUT AND TARGET Lunivect::UI)
    set(LNV_LAYOUT_RUNTIME_SOURCES
        runtime/layout_doc.c
        runtime/layout_schema.c
        runtime/layout_vm.c
        runtime/layout_runtime.c)

    set(_lnv_layout_all ${LNV_LAYOUT_SYNTAX_SOURCES} ${LNV_LAYOUT_RUNTIME_SOURCES})
    list(TRANSFORM _lnv_layout_all PREPEND "${CMAKE_CURRENT_SOURCE_DIR}/")
    set(LNV_LAYOUT_SOURCES ${_lnv_layout_all} PARENT_SCOPE)

    function(lnv_layout_setup target)
        target_compile_definitions(${target} PUBLIC LNV_HAS_LAYOUT=1)
        if(NOT WIN32 AND NOT APPLE)
            target_link_libraries(${target} PRIVATE m)
        endif()
    endfunction()

    add_library(lunivect_layout STATIC ${LNV_LAYOUT_RUNTIME_SOURCES})
    add_library(Lunivect::Layout ALIAS lunivect_layout)
    set_target_properties(lunivect_layout PROPERTIES
        EXPORT_NAME Layout
        OUTPUT_NAME lunivect_layout)
    target_link_libraries(lunivect_layout PUBLIC Lunivect::UI Lunivect::LayoutSyntax)
    lnv_layout_setup(lunivect_layout)
    lnv_apply_defaults(lunivect_layout)

    install(TARGETS lunivect_layout EXPORT LunivectTargets
        ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
        LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
        RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
else()
    set(LNV_LAYOUT_SOURCES "" PARENT_SCOPE)
endif()
