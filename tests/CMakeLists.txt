# Lunivect tests
# SPDX-License-Identifier: MIT

# ---- Unit tests (C17) --------------------------------------------------------------
add_executable(lnv_unit_tests
    unit/test_main.c
    unit/lnv_test_runner.c
    unit/test_base_alloc.c
    unit/test_memory.c
    unit/test_containers.c
    unit/test_text.c
    unit/test_math_thread_time.c
    unit/test_fs_context.c
    unit/test_jobs.c)
target_link_libraries(lnv_unit_tests PRIVATE Lunivect::Core)
lnv_apply_defaults(lnv_unit_tests)
if(WIN32)
    target_compile_definitions(lnv_unit_tests PRIVATE _CRT_SECURE_NO_WARNINGS)
else()
    target_link_libraries(lnv_unit_tests PRIVATE m)
endif()

foreach(suite base alloc memory containers text math thread time fs context job logring diag)
    add_test(NAME core.${suite} COMMAND lnv_unit_tests ${suite}.)
    set_tests_properties(core.${suite} PROPERTIES TIMEOUT 120 LABELS "unit")
endforeach()

# ---- C++17 compatibility -------------------------------------------------------------
# All Core sources as one C++ translation unit (also catches static-name clashes that would
# break the amalgamated distribution).
add_library(lnv_core_cpp_unity OBJECT cpp/core_unity.cpp)
target_include_directories(lnv_core_cpp_unity PRIVATE ${PROJECT_SOURCE_DIR}/include)
lnv_apply_defaults(lnv_core_cpp_unity)

add_executable(lnv_header_cpp cpp/header_cpp.cpp)
target_link_libraries(lnv_header_cpp PRIVATE Lunivect::Core)
if(TARGET Lunivect::GPU)
    target_link_libraries(lnv_header_cpp PRIVATE Lunivect::GPU)   # lunivect.h then includes gpu.h
endif()
lnv_apply_defaults(lnv_header_cpp)
add_test(NAME cpp.headers COMMAND lnv_header_cpp)

# ---- GPU common layer on the CPU test backend -------------------------------------------
if(TARGET Lunivect::GPU)
    add_library(lnv_all_cpp_unity OBJECT cpp/all_unity.cpp)
    target_include_directories(lnv_all_cpp_unity PRIVATE ${PROJECT_SOURCE_DIR}/include)
    lnv_apply_defaults(lnv_all_cpp_unity)

    add_executable(lnv_gpu_tests
        gpu/gpu_main.c
        gpu/test_backend.c
        gpu/test_gpu.c
        unit/lnv_test_runner.c)
    target_include_directories(lnv_gpu_tests PRIVATE unit)
    target_link_libraries(lnv_gpu_tests PRIVATE Lunivect::GPU)
    lnv_apply_defaults(lnv_gpu_tests)
    if(WIN32)
        target_compile_definitions(lnv_gpu_tests PRIVATE _CRT_SECURE_NO_WARNINGS)
    endif()
    set(_lnv_gpu_suites validate frames)
    if(LNV_GPU_D3D11)
        # Real rendering on WARP; shaders compiled at test time with d3dcompiler_47.dll.
        target_sources(lnv_gpu_tests PRIVATE gpu/test_d3d11.c)
        target_compile_definitions(lnv_gpu_tests PRIVATE LNV_TEST_D3D11=1)
        target_link_libraries(lnv_gpu_tests PRIVATE user32)
        list(APPEND _lnv_gpu_suites d3d11)
    endif()
    # Golden images (T1-GPU-05): one reference set per backend under golden/ref/<backend>/.
    if(LNV_GPU_D3D11)
        add_executable(lnv_golden_tests
            golden/golden_main.c
            golden/golden.c
            golden/golden_scenes.c
            unit/lnv_test_runner.c)
        target_include_directories(lnv_golden_tests PRIVATE unit)
        target_link_libraries(lnv_golden_tests PRIVATE Lunivect::GPU)
        target_compile_definitions(lnv_golden_tests PRIVATE
            _CRT_SECURE_NO_WARNINGS
            LNV_GOLDEN_REF_DIR="${CMAKE_CURRENT_SOURCE_DIR}/golden/ref"
            LNV_GOLDEN_OUT_DIR="${CMAKE_BINARY_DIR}/golden-out")
        lnv_apply_defaults(lnv_golden_tests)
        add_test(NAME golden.d3d11 COMMAND lnv_golden_tests golden.)
        set_tests_properties(golden.d3d11 PROPERTIES TIMEOUT 300 LABELS "golden")
    endif()

    foreach(suite ${_lnv_gpu_suites})
        add_test(NAME gpu.${suite} COMMAND lnv_gpu_tests gpu.${suite}.)
        set_tests_properties(gpu.${suite} PROPERTIES TIMEOUT 300 LABELS "unit")
    endforeach()
endif()

# ---- Third-party libraries (T1-DEP-01) --------------------------------------------------
# volk and VMA compile, link and run on every platform and sanitizer configuration before the
# Vulkan backend (T1-GPU-03) uses them. No Vulkan driver is needed.
if(TARGET lnv_vma)
    add_executable(lnv_deps_vulkan_tests deps/test_vulkan_deps.c)
    target_link_libraries(lnv_deps_vulkan_tests PRIVATE lnv_vma)
    lnv_apply_defaults(lnv_deps_vulkan_tests)
    add_test(NAME deps.vulkan COMMAND lnv_deps_vulkan_tests)
    set_tests_properties(deps.vulkan PROPERTIES TIMEOUT 60 LABELS "unit")
endif()

# ---- Fuzz targets ---------------------------------------------------------------------
set(LNV_FUZZ_TARGETS utf8 path)
foreach(t ${LNV_FUZZ_TARGETS})
    # Corpus replay (all compilers): regression test over the checked-in seed corpus.
    add_executable(lnv_fuzz_${t}_replay fuzz/fuzz_${t}.c fuzz/replay_main.c)
    target_link_libraries(lnv_fuzz_${t}_replay PRIVATE Lunivect::Core)
    lnv_apply_defaults(lnv_fuzz_${t}_replay)
    if(WIN32)
        target_compile_definitions(lnv_fuzz_${t}_replay PRIVATE _CRT_SECURE_NO_WARNINGS)
    endif()
    file(GLOB _lnv_corpus "${CMAKE_CURRENT_SOURCE_DIR}/fuzz/corpus/${t}/*")
    if(_lnv_corpus)
        add_test(NAME fuzz.${t}.replay COMMAND lnv_fuzz_${t}_replay ${_lnv_corpus})
    endif()

    if(LNV_FUZZ)
        if(NOT CMAKE_C_COMPILER_ID STREQUAL "Clang")
            message(FATAL_ERROR "LNV_FUZZ requires Clang (libFuzzer).")
        endif()
        add_executable(lnv_fuzz_${t} fuzz/fuzz_${t}.c)
        target_link_libraries(lnv_fuzz_${t} PRIVATE Lunivect::Core)
        lnv_apply_defaults(lnv_fuzz_${t})
        target_compile_options(lnv_fuzz_${t} PRIVATE -fsanitize=fuzzer)
        target_link_options(lnv_fuzz_${t} PRIVATE -fsanitize=fuzzer)
    endif()
endforeach()
