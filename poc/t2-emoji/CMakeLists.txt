# PoC-T2: COLRv1 color emoji evaluation (T2-POC-T2, ADR-0005 decision 4 & 6).
# Experimental code only; never referenced or copied by src/ (13-repo-layout).
# SPDX-License-Identifier: MIT

if(NOT LNV_ENABLE_TEXT)
    message(STATUS "PoC-T2 skipped: LNV_ENABLE_TEXT is OFF")
    return()
endif()

if(WIN32)
    add_executable(poc_t2_emoji
        main.cpp
        colrv1_ft.cpp
        colrv1_dwrite.cpp)
    target_link_libraries(poc_t2_emoji PRIVATE
        lnv_freetype
        lnv_harfbuzz
        dwrite
        d2d1
        windowscodecs
        ole32)
    lnv_apply_defaults(poc_t2_emoji)
endif()
