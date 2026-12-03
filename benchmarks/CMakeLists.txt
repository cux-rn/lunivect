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
