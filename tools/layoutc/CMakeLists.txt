# layoutc - Core-only Layout v1 CLI compiler, checker, and formatter (T3-LAY-02, RFC-0015 §7).
# Links ONLY Lunivect::LayoutSyntax (which depends strictly on Lunivect::Core).
# SPDX-License-Identifier: MIT

add_executable(layoutc layoutc_main.c)
target_link_libraries(layoutc PRIVATE Lunivect::LayoutSyntax lnvl_widgets_json)
if(WIN32)
    target_compile_definitions(layoutc PRIVATE _CRT_SECURE_NO_WARNINGS)
endif()
lnv_apply_defaults(layoutc)
install(TARGETS layoutc RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
