# lnvl-ls - Core-only Layout v1 Language Server (T4-LSP-01, ADR-0017 §2.3).
# Links ONLY Lunivect::LayoutSyntax (which depends strictly on Lunivect::Core).
# NEVER linked into runtime libraries (liblunivect / Lunivect::Core / UI / Layout).
# SPDX-License-Identifier: MIT

add_library(lnvl_ls_core STATIC
    lnvl_lsp_pos.c
    lnvl_lsp_rpc.c
    lnvl_lsp_features.c
    lnvl_lsp_server.c)
target_include_directories(lnvl_ls_core PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}>)
target_link_libraries(lnvl_ls_core PUBLIC Lunivect::LayoutSyntax lnvl_widgets_json)
if(WIN32)
    target_compile_definitions(lnvl_ls_core PRIVATE _CRT_SECURE_NO_WARNINGS)
else()
    target_link_libraries(lnvl_ls_core PRIVATE m)
endif()
lnv_apply_defaults(lnvl_ls_core)

add_executable(lnvl-ls lnvl_ls_main.c)
target_link_libraries(lnvl-ls PRIVATE lnvl_ls_core)
if(WIN32)
    target_compile_definitions(lnvl-ls PRIVATE _CRT_SECURE_NO_WARNINGS)
endif()
lnv_apply_defaults(lnvl-ls)
install(TARGETS lnvl-ls RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
