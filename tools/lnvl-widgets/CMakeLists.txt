# lnvl-widgets - reads the files of `layoutc --widgets` and `lnvl-ls --widgets` (RFC-0043 §9.4).
# Links ONLY Lunivect::LayoutSyntax (which depends strictly on Lunivect::Core). Only for the tools: a program has the widgets
# themselves (lnv_layout_schema_create) and never reads such a file.
# SPDX-License-Identifier: MIT

add_library(lnvl_widgets_json STATIC lnvl_widgets_json.c)
target_include_directories(lnvl_widgets_json PUBLIC $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}>)
target_link_libraries(lnvl_widgets_json PUBLIC Lunivect::LayoutSyntax)
if(WIN32)
    target_compile_definitions(lnvl_widgets_json PRIVATE _CRT_SECURE_NO_WARNINGS)
endif()
lnv_apply_defaults(lnvl_widgets_json)
