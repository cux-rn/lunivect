# PoC-T1: Text stack integration prototype (T2-POC-T1).
# Experimental code only; never referenced or copied by src/ (13-repo-layout).
# SPDX-License-Identifier: MIT

if(NOT LNV_ENABLE_TEXT)
    message(STATUS "PoC-T1 skipped: LNV_ENABLE_TEXT is OFF")
    return()
endif()

# 1. UAX #14 / UAX #29 conformance test runner (pure C17, cross-platform).
add_executable(poc_t1_unicode poc_unicode.c)
target_link_libraries(poc_t1_unicode PRIVATE lnv_unibreak)
lnv_apply_defaults(poc_t1_unicode)

# 2. HarfBuzz built with FreeType glue (hb-ft) solely for PoC-T1 Question 4 comparison.
add_library(poc_t1_hb_with_ft STATIC
    "${CMAKE_SOURCE_DIR}/third_party/harfbuzz/src/harfbuzz.cc")
target_include_directories(poc_t1_hb_with_ft SYSTEM PUBLIC
    "${CMAKE_SOURCE_DIR}/third_party/harfbuzz/src")
target_compile_definitions(poc_t1_hb_with_ft PRIVATE HAVE_FREETYPE)
target_link_libraries(poc_t1_hb_with_ft PUBLIC lnv_freetype)
if(MSVC)
    target_compile_options(poc_t1_hb_with_ft PRIVATE /bigobj /GR-)
else()
    target_compile_options(poc_t1_hb_with_ft PRIVATE -fno-exceptions -fno-rtti -fno-threadsafe-statics)
endif()
if(NOT WIN32)
    target_compile_definitions(poc_t1_hb_with_ft PRIVATE HAVE_PTHREAD)
    target_link_libraries(poc_t1_hb_with_ft PUBLIC Threads::Threads)
endif()
lnv_apply_third_party_defaults(poc_t1_hb_with_ft)

# 3. Main PoC-T1 text pipeline, DirectWrite fallback/comparator, benchmarks and experiments.
if(WIN32)
    add_executable(poc_t1_text
        main.cpp
        dwrite_fallback.cpp
        text_pipeline.cpp)
    target_link_libraries(poc_t1_text PRIVATE
        lnv_freetype
        poc_t1_hb_with_ft
        lnv_sheenbidi
        lnv_unibreak
        dwrite
        d2d1
        windowscodecs
        ole32)
    lnv_apply_defaults(poc_t1_text)
endif()
