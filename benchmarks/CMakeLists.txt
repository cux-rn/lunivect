# Benchmark programs (T1-BENCH-01, docs/performance/02-benchmark-spec.md). The harness is
# tools/bench/bench.py; it runs these and examples/hello-quad.
# SPDX-License-Identifier: MIT

# The "window + device + clear" reference of 01-budget §2: no Lunivect code at all.
if(WIN32)
    add_executable(baseline-d3d11 baseline/baseline_d3d11.c)
    target_link_libraries(baseline-d3d11 PRIVATE d3d11 dxgi dxguid user32)
    target_compile_definitions(baseline-d3d11 PRIVATE _CRT_SECURE_NO_WARNINGS)
    lnv_apply_defaults(baseline-d3d11)
    if(LNV_BUILD_TESTS)
        add_test(NAME bench.baseline_d3d11 COMMAND baseline-d3d11 --frames 30 --software)
        set_tests_properties(bench.baseline_d3d11 PROPERTIES TIMEOUT 60 LABELS "conformance")   # opens a window
    endif()
endif()

# Render2D §11 row 1 CPU record+batch benchmark (10,000 mixed UI primitives + 2,000 A8 glyph quads, 1440p).
if(TARGET Lunivect::Render2D AND (LNV_GPU_D3D11 OR LNV_GPU_VULKAN OR LNV_GPU_METAL))
    add_executable(bench-render2d render2d/bench_render2d.c)
    target_include_directories(bench-render2d PRIVATE ${PROJECT_SOURCE_DIR}/tests/unit)
    target_link_libraries(bench-render2d PRIVATE Lunivect::Render2D)
    if(WIN32)
        target_compile_definitions(bench-render2d PRIVATE _CRT_SECURE_NO_WARNINGS)
    elseif(NOT APPLE)
        target_link_libraries(bench-render2d PRIVATE m)
    endif()
    lnv_apply_defaults(bench-render2d)
    if(LNV_BUILD_TESTS)
        if(APPLE)
            add_test(NAME bench.render2d COMMAND bench-render2d --frames 5 --warmup 2)
        else()
            add_test(NAME bench.render2d COMMAND bench-render2d --frames 5 --warmup 2 --software)
        endif()
        set_tests_properties(bench.render2d PROPERTIES TIMEOUT 120 LABELS "unit")
    endif()
endif()

# Text COLRv1 color glyph rasterization benchmark (T2-TEXT-02, RFC-0008 §7).
if(TARGET Lunivect::Text)
    add_executable(bench-text-color text/bench_text_color.c)
    target_include_directories(bench-text-color PRIVATE ${PROJECT_SOURCE_DIR}/tests/unit)
    target_link_libraries(bench-text-color PRIVATE Lunivect::Text)
    if(WIN32)
        target_compile_definitions(bench-text-color PRIVATE _CRT_SECURE_NO_WARNINGS)
    elseif(NOT APPLE)
        target_link_libraries(bench-text-color PRIVATE m)
    endif()
    lnv_apply_defaults(bench-text-color)
    if(LNV_BUILD_TESTS)
        add_test(NAME bench.text_color COMMAND bench-text-color --synthetic --rounds 1)
        set_tests_properties(bench.text_color PROPERTIES TIMEOUT 60 LABELS "unit")
    endif()
endif()
