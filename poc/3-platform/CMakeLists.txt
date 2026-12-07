# PoC-3: Platform layer evaluation — SDL3 3.4.22 vs minimal native Win32 (T2-POC-3, ADR-0004).
# Experimental code only; never referenced or copied by src/ (13-repo-layout).
# SPDX-License-Identifier: MIT

if(NOT WIN32)
    message(STATUS "PoC-3 skipped: Windows-only comparison")
    return()
endif()

add_executable(poc3_win32
    poc3_win32.cpp)
target_link_libraries(poc3_win32 PRIVATE
    user32
    gdi32
    imm32
    dwmapi)
target_compile_definitions(poc3_win32 PRIVATE
    UNICODE
    _UNICODE
    WIN32_LEAN_AND_MEAN
    NOMINMAX
    _CRT_SECURE_NO_WARNINGS)
lnv_apply_defaults(poc3_win32)

if(TARGET SDL3::SDL3-static)
    add_executable(poc3_sdl3
        poc3_sdl3.cpp)
    target_link_libraries(poc3_sdl3 PRIVATE
        SDL3::SDL3-static
        user32
        gdi32
        imm32
        dwmapi
        comctl32)
    target_compile_definitions(poc3_sdl3 PRIVATE
        UNICODE
        _UNICODE
        WIN32_LEAN_AND_MEAN
        NOMINMAX
        _CRT_SECURE_NO_WARNINGS)
    lnv_apply_defaults(poc3_sdl3)
else()
    message(STATUS "PoC-3: poc3_sdl3 skipped (SDL3::SDL3-static not built)")
endif()
