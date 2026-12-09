# lunivect_layout_syntax - Core-only .lnvl v1 lexer, LL(2) parser, lossless green/red CST,
# incremental reparsing, zero-copy AST views & CST formatter (T3-LAY-01, RFC-0015, ADR-0006).
# SPDX-License-Identifier: MIT

add_library(lunivect_layout_syntax STATIC
    lnvl_lexer.c
    lnvl_parser.c
    lnvl_ast.c
    lnvl_format.c)
set_target_properties(lunivect_layout_syntax PROPERTIES
    OUTPUT_NAME lunivect_layout_syntax)
target_include_directories(lunivect_layout_syntax PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}>)
target_link_libraries(lunivect_layout_syntax PUBLIC Lunivect::Core)
lnv_apply_defaults(lunivect_layout_syntax)
