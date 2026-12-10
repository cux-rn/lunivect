# PoC-8: Dedicated Raw Input thread precise timestamps & rhythm clock mapping (T4-POC-01, ADR-0004).
# Experimental code only; never referenced or copied by src/ (13-repo-layout).
# SPDX-License-Identifier: MIT

if(NOT WIN32)
    message(STATUS "PoC-8 skipped: Windows Raw Input evaluation")
    return()
endif()

add_executable(poc8_raw_input
    poc8_raw_input.cpp)
target_link_libraries(poc8_raw_input PRIVATE
    user32
    winmm)
target_compile_definitions(poc8_raw_input PRIVATE
    UNICODE
    _UNICODE
    WIN32_LEAN_AND_MEAN
    NOMINMAX
    _CRT_SECURE_NO_WARNINGS)
lnv_apply_defaults(poc8_raw_input)
