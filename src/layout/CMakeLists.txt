# Lunivect::LayoutSyntax - Core-only Layout v1 frontend & compiler library (RFC-0015 §1, T3-LAY-01/02).
# Combines syntax/ (lexer, LL(2) parser, lossless green/red CST, formatter),
# sema/ (Core-only metadata tables, semantic analyzer, binding bytecode compiler & verifier),
# and binary/ (.lnvlb v1 field-by-field LE encoder & untrusted decoder/validator).
# Depends strictly on Lunivect::Core (no UI / GPU / Render2D / Text / Animation dependencies).
# SPDX-License-Identifier: MIT

add_library(lunivect_layout_syntax STATIC
    syntax/lnvl_lexer.c
    syntax/lnvl_parser.c
    syntax/lnvl_ast.c
    syntax/lnvl_format.c
    sema/generated/layout_schema_tables.c
    sema/lnvl_bind.c
    sema/lnvl_sema_values.c
    sema/lnvl_sema.c
    binary/lnvl_binary.c)
add_library(Lunivect::LayoutSyntax ALIAS lunivect_layout_syntax)
set_target_properties(lunivect_layout_syntax PROPERTIES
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
