# Lunivect tests
# SPDX-License-Identifier: MIT

# ---- Android: fixed on-device asset paths (T1-AND-01 / T7-ANDROID-01) -------------------------
# Android test binaries hardcode fixed read-only device paths at CMake configure time rather than
# reading file paths from environment variables. tools/android/adb_run.py pushes host assets to
# these exact paths (checked by tools/android/test_adb_run.py) and isolates each run's cwd under
# /data/local/tmp/lunivect/runs/<run_id>/ so relative ./golden-out never collides across processes.
if(ANDROID)
    set(LNV_ANDROID_GOLDEN_REF_DIR "/data/local/tmp/lunivect/assets/golden_ref")
    set(LNV_ANDROID_GOLDEN_OUT_DIR "./golden-out")
    set(LNV_ANDROID_GOLDEN_FONT_PATH "/data/local/tmp/lunivect/assets/fonts/IBMPlexSans-Regular.ttf")
    set(LNV_ANDROID_MEDIA_FIXTURES_DIR "/data/local/tmp/lunivect/assets/media_fixtures")
    set(LNV_ANDROID_LAYOUT_DEMO_DIR "/data/local/tmp/lunivect/assets/layout_demo")
    set(LNV_ANDROID_IMAGE_TEST_DATA_DIR "/data/local/tmp/lunivect/assets/image_data")
    set(LNV_ANDROID_TEST_INSPECT_REF_PATH "/data/local/tmp/lunivect/assets/inspect/all_widgets_ref.txt")
    set(LNV_ANDROID_TEST_INSPECT_FONT_PATH "/data/local/tmp/lunivect/assets/fonts/IBMPlexSans-Regular.ttf")
    set(LNV_ANDROID_LAYOUT_TEST_FONT_PATH "/data/local/tmp/lunivect/assets/fonts/IBMPlexSans-Regular.ttf")
endif()

# ---- Unit tests (C17) --------------------------------------------------------------
add_executable(lnv_unit_tests
    unit/test_main.c
    unit/lnv_test_runner.c
    unit/test_base_alloc.c
    unit/test_memory.c
    unit/test_containers.c
    unit/test_text.c
    unit/test_math_thread_time.c
    unit/test_order.c
    unit/test_date.c
    unit/test_fs_context.c
    unit/test_rfc0021_deprecated.c
    unit/test_rfc0021_compat.c
    unit/test_pak.c
    unit/test_jobs.c
    unit/test_undo.c
    unit/test_transfer.c
    unit/test_url.c
    unit/url_rules_windows.c
    unit/url_rules_posix.c
    unit/test_mime.c
    unit/mime_table.c
    unit/test_settings.c
    unit/test_fx01_core.c
    unit/test_path_ops.c
    unit/test_json.c
    unit/test_file_path.c
    unit/file_path_rules_windows.c
    unit/file_path_rules_posix.c
    unit/test_files.c
    unit/test_files_ops.c
    unit/test_files_copy.c
    unit/test_files_tree.c
    unit/files_fixture.c
    unit/files_faults.c
    unit/settings_faults.c)
target_link_libraries(lnv_unit_tests PRIVATE Lunivect::Core)
lnv_apply_defaults(lnv_unit_tests)
if(NOT ANDROID AND NOT IOS)
    target_compile_definitions(lnv_unit_tests PRIVATE LNV_MIME_SAMPLES_DIR="${PROJECT_SOURCE_DIR}")
endif()
if(WIN32)
    target_compile_definitions(lnv_unit_tests PRIVATE _CRT_SECURE_NO_WARNINGS)
else()
    target_link_libraries(lnv_unit_tests PRIVATE m)
endif()

foreach(suite base alloc memory containers text math thread order time date fs pak context job logring diag undo settings fx01 path_ops json file_path url mime files files_ops files_copy files_tree transfer)
    add_test(NAME core.${suite} COMMAND lnv_unit_tests ${suite}.)
    set_tests_properties(core.${suite} PROPERTIES TIMEOUT 120 LABELS "unit")
endforeach()
if(IOS)   # a simulator on a busy machine in the cloud: 103 s and 122 s
    set_tests_properties(core.files_ops PROPERTIES TIMEOUT 400)
endif()

# Number formatting while the process exits under a running thread (its own process: it calls exit()).
add_executable(lnv_numfmt_exit_test unit/numfmt_exit_main.c)
target_link_libraries(lnv_numfmt_exit_test PRIVATE Lunivect::Core)
lnv_apply_defaults(lnv_numfmt_exit_test)
add_test(NAME core.numfmt_exit COMMAND lnv_numfmt_exit_test)
set_tests_properties(core.numfmt_exit PROPERTIES TIMEOUT 60 LABELS "unit")

# The options of the test programs themselves.
if(NOT ANDROID AND NOT IOS)
    find_package(Python3 COMPONENTS Interpreter)
    if(Python3_Interpreter_FOUND)
        add_executable(lnv_runner_probe unit/runner_probe_main.c unit/lnv_test_runner.c)
        target_include_directories(lnv_runner_probe PRIVATE $<TARGET_PROPERTY:Lunivect::Core,INTERFACE_INCLUDE_DIRECTORIES>)
        lnv_apply_defaults(lnv_runner_probe)
        add_test(NAME tests.runner_options
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/unit/test_runner_options.py" $<TARGET_FILE:lnv_runner_probe>)
        set_tests_properties(tests.runner_options PROPERTIES TIMEOUT 120 LABELS "unit")
    endif()
endif()

# What a program does not use of Core is not linked into it (RFC-0039 section 10).
if(NOT ANDROID AND NOT IOS)
    find_package(Python3 COMPONENTS Interpreter)
    if(Python3_Interpreter_FOUND)
        # Two programs from one source: `prefix`_unused, and `prefix`_used with LNV_TEST_USE_ALL_PARTS.
        function(lnv_add_parts_test name prefix source library parts)
            foreach(_part_test unused used)
                set(_map "${CMAKE_CURRENT_BINARY_DIR}/${prefix}_${_part_test}.map")
                add_executable(${prefix}_${_part_test} ${source})
                target_link_libraries(${prefix}_${_part_test} PRIVATE ${library})
                lnv_apply_defaults(${prefix}_${_part_test})
                if(MSVC)
                    target_link_options(${prefix}_${_part_test} PRIVATE "/MAP:${_map}" /INCREMENTAL:NO /OPT:REF)
                elseif(APPLE)
                    target_link_options(${prefix}_${_part_test} PRIVATE "-Wl,-map,${_map}" -Wl,-dead_strip)
                else()
                    target_link_options(${prefix}_${_part_test} PRIVATE "-Wl,-Map=${_map}" -Wl,--gc-sections)
                endif()
            endforeach()
            target_compile_definitions(${prefix}_used PRIVATE LNV_TEST_USE_ALL_PARTS)
            add_test(NAME ${name}
                COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/tools/checks/check_unused_parts.py" --of ${parts}
                        "--functions=$<AND:$<BOOL:${LNV_DEAD_STRIP}>,$<NOT:$<CONFIG:Debug>>>"
                        --unused-map "${CMAKE_CURRENT_BINARY_DIR}/${prefix}_unused.map"
                        --used-map "${CMAKE_CURRENT_BINARY_DIR}/${prefix}_used.map")
            set_tests_properties(${name} PROPERTIES TIMEOUT 60 LABELS "unit")
        endfunction()
        lnv_add_parts_test(core.unused_parts lnv_parts unit/unused_parts_main.c Lunivect::Core core)
        if(TARGET Lunivect::Image)
            lnv_add_parts_test(image.unused_codecs lnv_img_codecs image/unused_codecs_main.c Lunivect::Image image)
        endif()
        if(TARGET Lunivect::Render2D)
            lnv_add_parts_test(render2d.unused_styles lnv_styles render2d/unused_styles_main.c Lunivect::Render2D render2d)
            if(TARGET Lunivect::Text)
                target_compile_definitions(lnv_styles_unused PRIVATE LNV_TEST_WITH_TEXT)
                target_compile_definitions(lnv_styles_used PRIVATE LNV_TEST_WITH_TEXT)
            endif()
            # A drawing without dashes and masks does not bring in what draws them (RFC-0056).
            lnv_add_parts_test(drawing.unused_parts lnv_drawing_parts render2d/unused_drawing_parts_main.c Lunivect::Render2D drawing)
            lnv_add_parts_test(drawing.unused_strokes lnv_drawing_fills render2d/unused_drawing_parts_main.c Lunivect::Render2D drawing_fills)
            target_compile_definitions(lnv_drawing_fills_unused PRIVATE LNV_TEST_USE_FILLS)
            if(TARGET Lunivect::UI AND TARGET Lunivect::Text)
                lnv_add_parts_test(ui.unused_styles lnv_ui_styles render2d/unused_styles_main.c Lunivect::UI ui)
                target_compile_definitions(lnv_ui_styles_unused PRIVATE LNV_TEST_WITH_TEXT LNV_TEST_WITH_UI)
                target_compile_definitions(lnv_ui_styles_used PRIVATE LNV_TEST_WITH_TEXT LNV_TEST_WITH_UI)
            endif()
        endif()
        if(TARGET Lunivect::UI)
            # The groups that lnv_ui_register_builtin_widgets was not asked for are not in the program (KI-2276).
            lnv_add_parts_test(ui.unused_widgets lnv_ui_layout_only ui/unused_widgets_main.c Lunivect::UI ui_layout_only)
            lnv_add_parts_test(ui.unused_widgets_basic lnv_ui_basic_only ui/unused_widgets_main.c Lunivect::UI ui_basic_only)
            target_compile_definitions(lnv_ui_basic_only_unused PRIVATE LNV_TEST_WITH_BASIC)
        endif()
        if(TARGET Lunivect::Ext::Viewport3D)
            # 3D is not in a program with all built-in widgets, and the control is not in one that only draws a scene.
            lnv_add_parts_test(ext.viewport3d.unused lnv_v3d_parts viewport3d/unused_viewport3d_main.c Lunivect::Ext::Viewport3D viewport3d)
            lnv_add_parts_test(ext.viewport3d.unused_control lnv_v3d_scene viewport3d/unused_viewport3d_main.c Lunivect::Ext::Viewport3D viewport3d_control)
            target_compile_definitions(lnv_v3d_scene_unused PRIVATE LNV_TEST_USE_SCENE)
        endif()
        if(TARGET Lunivect::Layout)
            lnv_add_parts_test(layout.unused_machines lnv_lay_machines layout/unused_machines_main.c Lunivect::Layout layout)
            lnv_add_parts_test(layout.unused_checker lnv_lay_binary layout/unused_machines_main.c Lunivect::Layout layout_binary)
            target_compile_definitions(lnv_lay_binary_unused PRIVATE LNV_TEST_ONLY_BINARY)
        endif()
        if(TARGET Lunivect::App AND NOT APPLE)
            # What the bridges of iOS, macOS and Android share is not in a program for Windows or Linux (RFC-0059 section 2).
            lnv_add_parts_test(app.unused_reader lnv_reader app/unused_reader_main.c Lunivect::App app)
            target_sources(lnv_reader_used PRIVATE "${PROJECT_SOURCE_DIR}/src/app/a11y_tree.c" "${PROJECT_SOURCE_DIR}/src/app/a11y_name.c")
            target_include_directories(lnv_reader_used PRIVATE "${PROJECT_SOURCE_DIR}/src/app")
        endif()
        if(TARGET Lunivect::App AND UNIX AND NOT APPLE AND NOT ANDROID)
            # Outgoing drag-and-drop stays out of Linux programs that never call lnv_platform_start_drag (KI-2408).
            lnv_add_parts_test(app.unused_drag_out_linux lnv_linux_drag_out app/unused_drag_out_main.c Lunivect::App linux_drag_out)
        endif()
    endif()
endif()

# ---- C++17 compatibility -------------------------------------------------------------
# All Core sources as one C++ translation unit (also catches static-name clashes that would
# break the amalgamated distribution).
add_library(lnv_core_cpp_unity OBJECT cpp/core_unity.cpp)
target_include_directories(lnv_core_cpp_unity PRIVATE ${PROJECT_SOURCE_DIR}/include)
lnv_apply_defaults(lnv_core_cpp_unity)

add_executable(lnv_header_cpp cpp/header_cpp.cpp cpp/deprecated_silence.cpp)
target_link_libraries(lnv_header_cpp PRIVATE Lunivect::Core)
if(TARGET Lunivect::GPU)
    target_link_libraries(lnv_header_cpp PRIVATE Lunivect::GPU)   # lunivect.h then includes gpu.h
endif()
if(TARGET Lunivect::Render2D)
    target_link_libraries(lnv_header_cpp PRIVATE Lunivect::Render2D)   # and render2d.h
endif()
if(TARGET Lunivect::Platform)
    target_link_libraries(lnv_header_cpp PRIVATE Lunivect::Platform)   # and platform.h
endif()
if(TARGET Lunivect::Image)
    target_link_libraries(lnv_header_cpp PRIVATE Lunivect::Image)      # and image.h
endif()
if(TARGET Lunivect::App)
    target_link_libraries(lnv_header_cpp PRIVATE Lunivect::App)        # and app.h
endif()
if(TARGET Lunivect::Text)
    target_link_libraries(lnv_header_cpp PRIVATE Lunivect::Text)      # and text.h
endif()
if(TARGET Lunivect::Animation)
    target_link_libraries(lnv_header_cpp PRIVATE Lunivect::Animation) # and animation.h
endif()
if(TARGET Lunivect::Audio)
    target_link_libraries(lnv_header_cpp PRIVATE Lunivect::Audio)     # and audio.h
endif()
if(TARGET Lunivect::Media)
    target_link_libraries(lnv_header_cpp PRIVATE Lunivect::Media)     # and media.h
endif()
if(TARGET Lunivect::UI)
    target_link_libraries(lnv_header_cpp PRIVATE Lunivect::UI)        # and ui.h + ui_widgets.h
endif()
if(TARGET Lunivect::Inspect)
    target_link_libraries(lnv_header_cpp PRIVATE Lunivect::Inspect)   # and inspect.h
endif()
if(TARGET Lunivect::Layout)
    target_link_libraries(lnv_header_cpp PRIVATE Lunivect::Layout)    # and layout.h
endif()
if(TARGET Lunivect::Game2D)
    target_link_libraries(lnv_header_cpp PRIVATE Lunivect::Game2D)    # and game2d.h
endif()
if(TARGET Lunivect::Render3D)
    target_link_libraries(lnv_header_cpp PRIVATE Lunivect::Render3D)  # and render3d.h
endif()
if(TARGET Lunivect::Scene3D)
    target_link_libraries(lnv_header_cpp PRIVATE Lunivect::Scene3D)   # and scene3d.h
endif()
if(TARGET Lunivect::Ext::Viewport3D)
    target_link_libraries(lnv_header_cpp PRIVATE Lunivect::Ext::Viewport3D)   # and ext/viewport3d.h
endif()
lnv_apply_defaults(lnv_header_cpp)
add_test(NAME cpp.headers COMMAND lnv_header_cpp)

# ---- 1.0 ABI compile-time struct layout lock (T4S-ABI-01, ADR-0018, RFC-0021) -----------
# Header-only static_assert suites compiled under both C17 and C++17 across all CI presets.
add_executable(lnv_abi_layout_c abi/test_abi_layout.c)
target_link_libraries(lnv_abi_layout_c PRIVATE Lunivect::Core)
lnv_apply_defaults(lnv_abi_layout_c)
add_test(NAME abi.layout.c17 COMMAND lnv_abi_layout_c)
set_tests_properties(abi.layout.c17 PROPERTIES TIMEOUT 30 LABELS "unit")

add_executable(lnv_abi_layout_cpp abi/test_abi_layout_cpp.cpp)
target_link_libraries(lnv_abi_layout_cpp PRIVATE Lunivect::Core)
lnv_apply_defaults(lnv_abi_layout_cpp)
add_test(NAME abi.layout.cpp17 COMMAND lnv_abi_layout_cpp)
set_tests_properties(abi.layout.cpp17 PROPERTIES TIMEOUT 30 LABELS "unit")

# ---- GPU common layer on the CPU test backend -------------------------------------------
if(TARGET Lunivect::GPU)
    add_library(lnv_all_cpp_unity OBJECT cpp/all_unity.cpp)
    target_include_directories(lnv_all_cpp_unity PRIVATE ${PROJECT_SOURCE_DIR}/include)
    if(LNV_GPU_D3D12)
        target_compile_definitions(lnv_all_cpp_unity PRIVATE LNV_UNITY_D3D12=1)
    endif()
    if(LNV_GPU_VULKAN)
        target_compile_definitions(lnv_all_cpp_unity PRIVATE LNV_UNITY_VULKAN=1)
        target_link_libraries(lnv_all_cpp_unity PRIVATE lnv_vma)   # include paths and volk/VMA settings
    endif()
    if(LNV_GPU_GLES3)
        target_compile_definitions(lnv_all_cpp_unity PRIVATE LNV_UNITY_GLES3=1)
    endif()
    if(TARGET SDL3::SDL3-static)
        target_compile_definitions(lnv_all_cpp_unity PRIVATE LNV_UNITY_SDL3=1 LNV_PLATFORM_HAS_SDL3=1)
        target_link_libraries(lnv_all_cpp_unity PRIVATE SDL3::SDL3-static)   # include paths
    endif()
    if(TARGET Lunivect::Image)
        target_compile_definitions(lnv_all_cpp_unity PRIVATE LNV_UNITY_IMAGE=1 LNV_HAS_IMAGE=1)
        target_link_libraries(lnv_all_cpp_unity PRIVATE lnv_wuffs)   # Wuffs' include path (SYSTEM)
    endif()
    if(TARGET Lunivect::App)
        target_compile_definitions(lnv_all_cpp_unity PRIVATE LNV_UNITY_APP=1)
    endif()
    if(TARGET Lunivect::Render2D)
        target_compile_definitions(lnv_all_cpp_unity PRIVATE LNV_UNITY_RENDER2D=1)
    endif()
    if(TARGET Lunivect::Render3D)
        target_compile_definitions(lnv_all_cpp_unity PRIVATE LNV_UNITY_RENDER3D=1)
    endif()
    if(TARGET Lunivect::Scene3D)
        target_compile_definitions(lnv_all_cpp_unity PRIVATE LNV_UNITY_SCENE3D=1)
    endif()
    if(TARGET Lunivect::Ext::ModelImport)
        target_compile_definitions(lnv_all_cpp_unity PRIVATE LNV_UNITY_MODEL_IMPORT=1)
        target_link_libraries(lnv_all_cpp_unity PRIVATE lnv_cgltf)
        if(LNV_ENABLE_IMAGE)
            target_compile_definitions(lnv_all_cpp_unity PRIVATE LNV_MODEL_IMPORT_HAS_IMAGE=1)
        endif()
    endif()
    if(TARGET Lunivect::Ext::Viewport3D)
        target_compile_definitions(lnv_all_cpp_unity PRIVATE LNV_UNITY_VIEWPORT3D=1)
    endif()
    if(TARGET Lunivect::Ext)
        target_compile_definitions(lnv_all_cpp_unity PRIVATE LNV_UNITY_EXT=1)
    endif()
    if(TARGET Lunivect::Text)
        target_compile_definitions(lnv_all_cpp_unity PRIVATE LNV_UNITY_TEXT=1 LNV_HAS_TEXT=1)
        target_link_libraries(lnv_all_cpp_unity PRIVATE lnv_freetype lnv_harfbuzz lnv_sheenbidi lnv_unibreak)
    endif()
    if(TARGET Lunivect::UI)
        target_compile_definitions(lnv_all_cpp_unity PRIVATE LNV_UNITY_UI=1 LNV_HAS_UI=1)
    endif()
    if(TARGET Lunivect::Inspect)
        target_compile_definitions(lnv_all_cpp_unity PRIVATE LNV_UNITY_INSPECT=1 LNV_HAS_INSPECT=1)
    endif()
    if(TARGET Lunivect::Layout)
        target_compile_definitions(lnv_all_cpp_unity PRIVATE LNV_UNITY_LAYOUT=1 LNV_HAS_LAYOUT=1)
        target_include_directories(lnv_all_cpp_unity PRIVATE
            ${PROJECT_SOURCE_DIR}/src/layout/syntax
            ${PROJECT_SOURCE_DIR}/src/layout/sema
            ${PROJECT_SOURCE_DIR}/src/layout/binary)
    endif()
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
    set(_lnv_gpu_suites validate frames common)
    if(LNV_GPU_D3D11 OR LNV_GPU_D3D12 OR LNV_GPU_VULKAN OR LNV_GPU_METAL)
        # Rendering tests shared by the backends (render_fx.h describes the environment switches).
        target_sources(lnv_gpu_tests PRIVATE gpu/render_fx.c gpu/test_render.c)
    endif()
    if(LNV_GPU_D3D11)
        # Real rendering on WARP.
        target_sources(lnv_gpu_tests PRIVATE gpu/test_d3d11.c)
        target_compile_definitions(lnv_gpu_tests PRIVATE LNV_TEST_D3D11=1)
        # d3d12: the embed_removed test plays a host on D3D11On12, whose device it can remove for real.
        target_link_libraries(lnv_gpu_tests PRIVATE user32 d3d12)
        list(APPEND _lnv_gpu_suites d3d11)
    endif()
    if(LNV_GPU_D3D12)
        target_sources(lnv_gpu_tests PRIVATE gpu/test_d3d12.c)
        target_compile_definitions(lnv_gpu_tests PRIVATE LNV_TEST_D3D12=1)
        target_link_libraries(lnv_gpu_tests PRIVATE user32)
        list(APPEND _lnv_gpu_suites d3d12)
    endif()
    if(LNV_GPU_GLES3)
        target_sources(lnv_gpu_tests PRIVATE gpu/test_gles3.c)
        target_compile_definitions(lnv_gpu_tests PRIVATE LNV_TEST_GLES3=1)
        target_include_directories(lnv_gpu_tests PRIVATE ${PROJECT_SOURCE_DIR}/src/gpu/gles3)
        list(APPEND _lnv_gpu_suites gles3)
    endif()
    if(WIN32)
        # ADR-0019 §5.2 gate: verifies pinned DXC 1.9 SM 6.0 DXIL blobs (without dxil.dll) load on
        # WARP and retail D3D12 hardware via CreateGraphicsPipelineState / CreateComputePipelineState.
        add_executable(lnv_d3d12_dxil_smoke gpu/test_d3d12_dxil_smoke.c)
        target_link_libraries(lnv_d3d12_dxil_smoke PRIVATE Lunivect::Core dxgi dxguid)
        lnv_apply_defaults(lnv_d3d12_dxil_smoke)
        add_test(NAME gpu.d3d12.dxil_smoke COMMAND lnv_d3d12_dxil_smoke)
        set_tests_properties(gpu.d3d12.dxil_smoke PROPERTIES TIMEOUT 60 LABELS "unit")
    endif()
    if(LNV_GPU_VULKAN)
        # Real rendering on lavapipe by default; the embed test also plays a Vulkan host (volk).
        target_sources(lnv_gpu_tests PRIVATE gpu/test_vulkan.c)
        target_compile_definitions(lnv_gpu_tests PRIVATE LNV_TEST_VULKAN=1)
        target_link_libraries(lnv_gpu_tests PRIVATE lnv_volk)
        if(WIN32)
            target_link_libraries(lnv_gpu_tests PRIVATE user32)
        endif()
        list(APPEND _lnv_gpu_suites vulkan)
    endif()
    if(WIN32 AND (LNV_GPU_D3D11 OR LNV_GPU_D3D12 OR LNV_GPU_VULKAN))
        # Colour spaces of real swapchains on a window that is never shown (RFC-0055).
        target_sources(lnv_gpu_tests PRIVATE gpu/test_swapchain_color.c)
        target_compile_definitions(lnv_gpu_tests PRIVATE LNV_TEST_SWAPCHAIN_COLOR=1)
        target_link_libraries(lnv_gpu_tests PRIVATE user32)
    endif()
    if(ANDROID AND (LNV_GPU_VULKAN OR LNV_GPU_GLES3))
        # ... and here on an AImageReader.
        target_sources(lnv_gpu_tests PRIVATE gpu/test_swapchain_color.c)
        target_compile_definitions(lnv_gpu_tests PRIVATE LNV_TEST_SWAPCHAIN_COLOR=1)
    endif()
    if(LNV_GPU_METAL)
        target_sources(lnv_gpu_tests PRIVATE gpu/test_metal.m)
        target_compile_definitions(lnv_gpu_tests PRIVATE LNV_TEST_METAL=1)
        # test_metal.m creates an NSWindow/NSView to test the Cocoa swapchain (ADR-0012: GPU library itself does not link AppKit).
        if(IOS)
            target_link_libraries(lnv_gpu_tests PRIVATE "-framework UIKit" "-framework CoreGraphics")
        else()
            target_link_libraries(lnv_gpu_tests PRIVATE "-framework AppKit")
        endif()
        list(APPEND _lnv_gpu_suites metal)
    endif()
    # Golden images (T1-GPU-05): one reference set per backend under golden/ref/<backend>/.
    # The scenes use only the public API, so with LNV_BUILD_SHARED they also run against
    # liblunivect (shared.golden.<backend>), which proves the shared library exports what they use.
    function(lnv_add_golden_tests target library test_prefix out_dir)
        add_executable(${target}
            golden/golden_main.c
            golden/golden.c
            golden/golden_scenes.c
            unit/lnv_test_runner.c)
        target_include_directories(${target} PRIVATE unit)
        target_link_libraries(${target} PRIVATE ${library})
        if(TARGET Lunivect::Render2D)
            target_sources(${target} PRIVATE golden/golden_wide.c golden/golden_render2d.c golden/golden_render2d_styles.c golden/golden_render2d_effects.c
                golden/golden_render2d_wide.c)
            target_compile_definitions(${target} PRIVATE LNV_GOLDEN_RENDER2D=1)
            if(TARGET Lunivect::Image)
                target_compile_definitions(${target} PRIVATE LNV_HAS_IMAGE=1)
            endif()
            if(NOT library STREQUAL "Lunivect::Lunivect")
                target_link_libraries(${target} PRIVATE Lunivect::Render2D)
                target_include_directories(${target} PRIVATE "${CMAKE_SOURCE_DIR}/src/render2d")
                target_compile_definitions(${target} PRIVATE LNV_GOLDEN_HAS_RENDER2D_INTERNAL=1)
            endif()
        endif()
        if(TARGET Lunivect::UI)
            target_sources(${target} PRIVATE golden/golden_ui.c)
            target_compile_definitions(${target} PRIVATE LNV_GOLDEN_UI=1)
            if(NOT library STREQUAL "Lunivect::Lunivect")
                target_link_libraries(${target} PRIVATE Lunivect::UI)
                target_include_directories(${target} PRIVATE "${CMAKE_SOURCE_DIR}/src/ui")
                target_compile_definitions(${target} PRIVATE LNV_GOLDEN_HAS_UI_INTERNAL=1)
            endif()
        endif()
        if(TARGET Lunivect::Game2D)
            target_sources(${target} PRIVATE golden/golden_game2d.c)
            target_compile_definitions(${target} PRIVATE LNV_GOLDEN_GAME2D=1)
            if(NOT library STREQUAL "Lunivect::Lunivect")
                target_link_libraries(${target} PRIVATE Lunivect::Game2D)
            endif()
        endif()
        if(TARGET Lunivect::Render3D)
            target_sources(${target} PRIVATE golden/golden_render3d.c)
            target_compile_definitions(${target} PRIVATE LNV_GOLDEN_RENDER3D=1)
            if(NOT library STREQUAL "Lunivect::Lunivect")
                target_link_libraries(${target} PRIVATE Lunivect::Render3D)
            endif()
        endif()
        if(TARGET Lunivect::Scene3D)
            target_sources(${target} PRIVATE golden/golden_scene3d.c)
            target_compile_definitions(${target} PRIVATE LNV_GOLDEN_SCENE3D=1)
            if(NOT library STREQUAL "Lunivect::Lunivect")
                target_link_libraries(${target} PRIVATE Lunivect::Scene3D)
            endif()
        endif()
        if(TARGET Lunivect::Ext::Viewport3D)
            target_sources(${target} PRIVATE golden/golden_viewport3d.c)
            target_compile_definitions(${target} PRIVATE LNV_GOLDEN_VIEWPORT3D=1)
            if(NOT library STREQUAL "Lunivect::Lunivect")
                target_link_libraries(${target} PRIVATE Lunivect::Ext::Viewport3D)
            endif()
        endif()
        if(TARGET Lunivect::Layout)
            target_sources(${target} PRIVATE golden/golden_machine.c)
            target_compile_definitions(${target} PRIVATE LNV_GOLDEN_MACHINE=1)
            if(NOT library STREQUAL "Lunivect::Lunivect")
                target_link_libraries(${target} PRIVATE Lunivect::Layout)
            endif()
        endif()
        if(TARGET Lunivect::Ext::Svg)
            target_sources(${target} PRIVATE golden/golden_svg.c)
            target_compile_definitions(${target} PRIVATE LNV_GOLDEN_SVG=1)
            if(NOT library STREQUAL "Lunivect::Lunivect")
                target_link_libraries(${target} PRIVATE Lunivect::Ext::Svg)
            endif()
        endif()
        if(TARGET Lunivect::Ext::ModelImport AND LNV_ENABLE_IMAGE)
            target_compile_definitions(${target} PRIVATE LNV_GOLDEN_MODEL_IMPORT=1)
            if(NOT library STREQUAL "Lunivect::Lunivect")
                target_link_libraries(${target} PRIVATE Lunivect::Ext::ModelImport)
            endif()
        endif()
        if(ANDROID)
            target_compile_definitions(${target} PRIVATE
                _CRT_SECURE_NO_WARNINGS
                LNV_GOLDEN_REF_DIR="${LNV_ANDROID_GOLDEN_REF_DIR}"
                LNV_GOLDEN_OUT_DIR="${LNV_ANDROID_GOLDEN_OUT_DIR}"
                LNV_GOLDEN_FONT_PATH="${LNV_ANDROID_GOLDEN_FONT_PATH}")
        else()
            target_compile_definitions(${target} PRIVATE
                _CRT_SECURE_NO_WARNINGS
                LNV_GOLDEN_REF_DIR="${CMAKE_CURRENT_SOURCE_DIR}/golden/ref"
                LNV_GOLDEN_OUT_DIR="${out_dir}"
                LNV_GOLDEN_FONT_PATH="${CMAKE_SOURCE_DIR}/third_party/ibm-plex-sans/packages/plex-sans/fonts/complete/ttf/IBMPlexSans-Regular.ttf")
        endif()
        if(NOT WIN32)
            target_link_libraries(${target} PRIVATE m)
        endif()
        lnv_apply_defaults(${target})
        add_test(NAME ${test_prefix}golden.common COMMAND ${target} golden.compare_rule)
        set_tests_properties(${test_prefix}golden.common PROPERTIES TIMEOUT 60)
        set(_tests ${test_prefix}golden.common)
        set(_wide OFF)
        foreach(_backend d3d11 d3d12 vulkan metal gles3)
            string(TOUPPER ${_backend} _upper)
            if(LNV_GPU_${_upper})
                target_compile_definitions(${target} PRIVATE LNV_GOLDEN_${_upper}=1)
                add_test(NAME ${test_prefix}golden.${_backend} COMMAND ${target} golden.${_backend}.
                    --skip=golden.${_backend}.ui_)
                # The UI scenes are half of the work. With MSVC, ASan and a software Vulkan driver, one half takes up to
                # 200 s on the CI machines.
                set(_entries ${test_prefix}golden.${_backend})
                if(TARGET Lunivect::UI)
                    add_test(NAME ${test_prefix}golden.${_backend}.ui COMMAND ${target} golden.${_backend}.ui_)
                    list(APPEND _entries ${test_prefix}golden.${_backend}.ui)
                endif()
                # The same scenes as in a window with wide colours (golden_wide.h). One backend is enough: what differs is in the
                # shaders and in Render2D.
                if(TARGET Lunivect::Render2D AND test_prefix STREQUAL "" AND NOT ANDROID AND NOT _wide)
                    set(_wide ON)
                    add_test(NAME golden.wide COMMAND ${target} golden.${_backend}.)
                    set_tests_properties(golden.wide PROPERTIES ENVIRONMENT "LNV_GOLDEN_WIDE=1")
                    # And as every frame but the first draws them in a window: small shapes from the atlas, others from kept triangles.
                    add_test(NAME golden.kept COMMAND ${target} golden.${_backend}.)
                    set_tests_properties(golden.kept PROPERTIES ENVIRONMENT "LNV_GOLDEN_KEPT=1")
                    list(APPEND _entries golden.wide golden.kept)
                endif()
                set_tests_properties(${_entries} PROPERTIES TIMEOUT 600)
                list(APPEND _tests ${_entries})
            endif()
        endforeach()
        set_tests_properties(${_tests} PROPERTIES LABELS "golden")
        if(ANDROID)
            # adb_run.py pushes the references and font to the device and copies output back here.
            set_property(TEST ${_tests} APPEND PROPERTY ENVIRONMENT
                "LNV_GOLDEN_REF_DIR=${CMAKE_CURRENT_SOURCE_DIR}/golden/ref"
                "LNV_GOLDEN_OUT_DIR=${out_dir}"
                "LNV_GOLDEN_FONT_PATH=${CMAKE_SOURCE_DIR}/third_party/ibm-plex-sans/packages/plex-sans/fonts/complete/ttf/IBMPlexSans-Regular.ttf")
        endif()
    endfunction()
    if(LNV_GPU_D3D11 OR LNV_GPU_D3D12 OR LNV_GPU_VULKAN OR LNV_GPU_METAL OR LNV_GPU_GLES3)
        lnv_add_golden_tests(lnv_golden_tests Lunivect::GPU "" "${CMAKE_BINARY_DIR}/golden-out")
        if(LNV_BUILD_SHARED)
            lnv_add_golden_tests(lnv_golden_shared_tests Lunivect::Lunivect "shared." "${CMAKE_BINARY_DIR}/golden-out-shared")
            set(_lnv_shared_tests shared.golden.common)
            foreach(_lnv_backend d3d11 d3d12 vulkan metal gles3)
                string(TOUPPER ${_lnv_backend} _lnv_upper)
                if(LNV_GPU_${_lnv_upper})
                    list(APPEND _lnv_shared_tests shared.golden.${_lnv_backend})
                    if(TARGET Lunivect::UI)
                        list(APPEND _lnv_shared_tests shared.golden.${_lnv_backend}.ui)
                    endif()
                endif()
            endforeach()
            if(WIN32)
                # lunivect.dll is in the build root, not next to the test.
                set_property(TEST ${_lnv_shared_tests} PROPERTY ENVIRONMENT_MODIFICATION
                    "PATH=path_list_prepend:$<TARGET_FILE_DIR:lunivect>")
            elseif(ANDROID)
                set_property(TEST ${_lnv_shared_tests} APPEND PROPERTY ENVIRONMENT
                    "LNV_ANDROID_LIBS=$<TARGET_FILE:lunivect>")
            endif()
        endif()
    endif()

    foreach(suite ${_lnv_gpu_suites})
        add_test(NAME gpu.${suite} COMMAND lnv_gpu_tests gpu.${suite}.)
        set_tests_properties(gpu.${suite} PROPERTIES TIMEOUT 300 LABELS "unit")
    endforeach()

    if(APPLE AND NOT IOS)
        # Metal capability probe (T2-MTL-01 PR 1, ADR-0012): inspects Metal device, CAMetalLayer
        # drawable creation, and stage-boundary timestamp counter sampling on macOS runners.
        add_executable(lnv_metal_probe gpu/metal_probe.m)
        target_link_libraries(lnv_metal_probe PRIVATE
            "-framework Metal" "-framework QuartzCore" "-framework AppKit" "-framework Foundation")
        lnv_apply_defaults(lnv_metal_probe)

        # What macOS does where the documentation says nothing. It moves the mouse: started by hand only (macos.yml, `some`).
        add_executable(lnv_macos_facts EXCLUDE_FROM_ALL platform/macos_facts.m)
        target_link_libraries(lnv_macos_facts PRIVATE
            "-framework AppKit" "-framework Metal" "-framework QuartzCore" "-framework Foundation" "-framework ApplicationServices"
            "-framework UniformTypeIdentifiers")
        if(TARGET SDL3::SDL3-static)
            target_compile_definitions(lnv_macos_facts PRIVATE LNV_FACTS_SDL3=1)
            target_link_libraries(lnv_macos_facts PRIVATE SDL3::SDL3-static)
        endif()
    endif()
endif()

# ---- Render2D (T2-R2D-01, RFC-0007) --------------------------------------------------------
# One backend's tests as separate CTest entries. With MSVC, ASan and a software Vulkan, the slowest of them takes about 200 s on the
# CI machines.
function(lnv_add_render2d_tests target name suite labels)
    set(_prefix render2d.${suite})
    set(_entries ${name}_filters.${suite} ${name}_strokes.${suite} ${name}_fills.${suite} ${name}_blends.${suite} ${name}_random.${suite}
        ${name}_together.${suite} ${name}_effects.${suite} ${name}_warp.${suite} ${name}_color.${suite} ${name}_drawing.${suite})
    add_test(NAME ${name}_filters.${suite} COMMAND ${target} ${_prefix}.filter)
    # RFC-0029 section 5
    add_test(NAME ${name}_strokes.${suite} COMMAND ${target} ${_prefix}.style_stroke ${_prefix}.style_curves)
    add_test(NAME ${name}_fills.${suite} COMMAND ${target} ${_prefix}.style_fill ${_prefix}.style_mesh)
    add_test(NAME ${name}_blends.${suite} COMMAND ${target} ${_prefix}.style_blend ${_prefix}.style_edge)
    add_test(NAME ${name}_random.${suite} COMMAND ${target} ${_prefix}.style_random)
    add_test(NAME ${name}_together.${suite} COMMAND ${target} ${_prefix}.style_together)
    add_test(NAME ${name}_effects.${suite} COMMAND ${target} ${_prefix}.effects)   # RFC-0052
    add_test(NAME ${name}_warp.${suite} COMMAND ${target} ${_prefix}.warp)   # RFC-0053
    add_test(NAME ${name}_color.${suite} COMMAND ${target} ${_prefix}.color)   # RFC-0055
    add_test(NAME ${name}_drawing.${suite} COMMAND ${target} ${_prefix}.drawing)   # RFC-0056
    if(NOT name MATCHES "^amal") # looks into Render2D
        add_test(NAME ${name}_kept.${suite} COMMAND ${target} ${_prefix}.kept)
        add_test(NAME ${name}_passes.${suite} COMMAND ${target} ${_prefix}.passes)   # RFC-0029 section 3.8
        list(APPEND _entries ${name}_kept.${suite} ${name}_passes.${suite})
    endif()
    add_test(NAME ${name}.${suite} COMMAND ${target} ${_prefix}. --skip=${_prefix}.filter --skip=${_prefix}.backdrop --skip=${_prefix}.glass
             --skip=${_prefix}.style_stroke --skip=${_prefix}.style_curves --skip=${_prefix}.style_fill --skip=${_prefix}.style_mesh
             --skip=${_prefix}.style_blend --skip=${_prefix}.style_edge --skip=${_prefix}.style_random --skip=${_prefix}.style_together
             --skip=${_prefix}.effects --skip=${_prefix}.warp --skip=${_prefix}.color --skip=${_prefix}.drawing --skip=${_prefix}.kept
             --skip=${_prefix}.passes --skip=${_prefix}.far_corners)
    list(APPEND _entries ${name}.${suite})
    if(LNV_RENDER2D_FILTERS)
        add_test(NAME ${name}_backdrop.${suite} COMMAND ${target} ${_prefix}.backdrop)
        add_test(NAME ${name}_glass.${suite} COMMAND ${target} ${_prefix}.glass)
        list(APPEND _entries ${name}_backdrop.${suite} ${name}_glass.${suite})
    endif()
    set_tests_properties(${_entries} PROPERTIES TIMEOUT 600 LABELS "${labels}")
    # A software device never ends with a corner at infinity, if one gets through to it. Usually this takes a second, with ASan and a
    # software Vulkan ten.
    add_test(NAME ${name}_far_corners.${suite} COMMAND ${target} ${_prefix}.far_corners)
    set_tests_properties(${name}_far_corners.${suite} PROPERTIES TIMEOUT 60 LABELS "${labels}")
endfunction()

if(TARGET Lunivect::Render2D AND (LNV_GPU_D3D11 OR LNV_GPU_VULKAN OR LNV_GPU_METAL))
    add_executable(lnv_render2d_tests
        render2d/render2d_main.c
        render2d/test_cube_lut.c
        render2d/test_pass_plan.c
        render2d/test_render2d.c
        render2d/test_render2d_filters.c
        render2d/test_render2d_blend.c
        render2d/test_render2d_edges.c
        render2d/test_render2d_fills.c
        render2d/test_render2d_mesh.c
        render2d/test_render2d_errors.c
        render2d/test_render2d_random.c
        render2d/test_render2d_kept.c
        render2d/test_render2d_passes.c
        render2d/test_render2d_strokes.c
        render2d/test_render2d_text_ex.c
        render2d/test_render2d_particles.c
        render2d/test_render2d_effects.c
        render2d/test_render2d_warp.c
        render2d/test_render2d_color.c
        render2d/test_drawing.c
        unit/lnv_test_runner.c)
    target_include_directories(lnv_render2d_tests PRIVATE unit "${CMAKE_SOURCE_DIR}/src/render2d")
    target_compile_definitions(lnv_render2d_tests PRIVATE LNV_TEST_RENDER2D_INTERNAL=1)
    if(NOT LNV_RENDER2D_FILTERS)
        target_compile_definitions(lnv_render2d_tests PRIVATE LNV_RENDER2D_HAS_FILTERS=0)
    endif()
    if(TARGET Lunivect::Image)
        target_compile_definitions(lnv_render2d_tests PRIVATE LNV_HAS_IMAGE=1)
    endif()
    if(NOT ANDROID)      # the files are not on the device
        set(_lnv_drawing_corpus "${CMAKE_CURRENT_SOURCE_DIR}/fuzz/corpus/drawing")
        file(GLOB _lnv_drawing_files RELATIVE "${_lnv_drawing_corpus}" CONFIGURE_DEPENDS "${_lnv_drawing_corpus}/*.lnvd")
        list(JOIN _lnv_drawing_files "," _lnv_drawing_files)
        target_compile_definitions(lnv_render2d_tests PRIVATE
            LNV_DRAWING_CORPUS_DIR="${_lnv_drawing_corpus}" LNV_DRAWING_CORPUS_FILES="${_lnv_drawing_files},")
    endif()
    target_link_libraries(lnv_render2d_tests PRIVATE Lunivect::Render2D)
    if(WIN32)
        target_compile_definitions(lnv_render2d_tests PRIVATE _CRT_SECURE_NO_WARNINGS)
    else()
        target_link_libraries(lnv_render2d_tests PRIVATE m)
    endif()
    set(_lnv_r2d_suites)
    if(LNV_GPU_D3D11)
        target_compile_definitions(lnv_render2d_tests PRIVATE LNV_TEST_D3D11=1)
        list(APPEND _lnv_r2d_suites d3d11)
    endif()
    if(LNV_GPU_D3D12)
        target_compile_definitions(lnv_render2d_tests PRIVATE LNV_TEST_D3D12=1)
        list(APPEND _lnv_r2d_suites d3d12)
    endif()
    if(LNV_GPU_VULKAN)
        target_compile_definitions(lnv_render2d_tests PRIVATE LNV_TEST_VULKAN=1)
        list(APPEND _lnv_r2d_suites vulkan)
    endif()
    if(LNV_GPU_METAL)
        target_compile_definitions(lnv_render2d_tests PRIVATE LNV_TEST_METAL=1)
        list(APPEND _lnv_r2d_suites metal)
    endif()
    if(LNV_GPU_GLES3)
        target_compile_definitions(lnv_render2d_tests PRIVATE LNV_TEST_GLES3=1)
        list(APPEND _lnv_r2d_suites gles3)
    endif()
    lnv_apply_defaults(lnv_render2d_tests)
    add_test(NAME render2d.cube_lut COMMAND lnv_render2d_tests render2d.cube_lut. render2d.plan.)
    set_tests_properties(render2d.cube_lut PROPERTIES TIMEOUT 60 LABELS "unit")
    add_test(NAME render2d.particles COMMAND lnv_render2d_tests render2d.particles. render2d.warp. render2d.color. render2d.drawing.)
    set_tests_properties(render2d.particles PROPERTIES TIMEOUT 60 LABELS "unit")
    foreach(suite ${_lnv_r2d_suites})
        lnv_add_render2d_tests(lnv_render2d_tests render2d ${suite} "unit")
    endforeach()
endif()

# ---- Text (T2-TEXT-01, RFC-0008) -----------------------------------------------------------
if(TARGET Lunivect::Text)
    add_executable(lnv_text_tests
        text/text_main.c
        text/test_text.c
        text/test_font_list.c
        text/test_pieces.c
        text/test_system_glyphs.c
        unit/lnv_test_runner.c)
    target_include_directories(lnv_text_tests PRIVATE unit ${PROJECT_SOURCE_DIR}/src/text)
    target_link_libraries(lnv_text_tests PRIVATE Lunivect::Text lnv_harfbuzz lnv_freetype)
    set(_lnv_text_font "${CMAKE_SOURCE_DIR}/third_party/ibm-plex-sans/packages/plex-sans/fonts/complete/ttf/IBMPlexSans-Regular.ttf")
    if(ANDROID)
        target_compile_definitions(lnv_text_tests PRIVATE LNV_GOLDEN_FONT_PATH="${LNV_ANDROID_GOLDEN_FONT_PATH}")
    else()
        target_compile_definitions(lnv_text_tests PRIVATE LNV_GOLDEN_FONT_PATH="${_lnv_text_font}")
    endif()
    if(TARGET Lunivect::Image)
        target_compile_definitions(lnv_text_tests PRIVATE LNV_HAS_IMAGE=1)
    endif()
    if(WIN32)
        target_compile_definitions(lnv_text_tests PRIVATE _CRT_SECURE_NO_WARNINGS)
    elseif(NOT APPLE)
        target_link_libraries(lnv_text_tests PRIVATE m)
    endif()
    lnv_apply_defaults(lnv_text_tests)
    add_test(NAME text.core COMMAND lnv_text_tests text.)
    set_tests_properties(text.core PROPERTIES TIMEOUT 120 LABELS "unit")
    if(ANDROID)
        set_property(TEST text.core APPEND PROPERTY ENVIRONMENT "LNV_GOLDEN_FONT_PATH=${_lnv_text_font}") # adb_run.py copies it
    endif()
    if(LNV_CONFIG_HAS_FONTCONFIG)
        # fontconfig puts the names of the language of the user first, and reads that only once in a program.
        target_compile_definitions(lnv_text_tests PRIVATE LNV_TEST_FONTCONFIG=1)
        add_test(NAME text.fontconfig_zh COMMAND lnv_text_tests text.font_list.fontconfig)
        set_tests_properties(text.fontconfig_zh PROPERTIES TIMEOUT 60 LABELS "unit" ENVIRONMENT "FC_LANG=zh-cn")
    endif()

    add_executable(lnv_text_unicode text/test_unicode_breaks.c)
    target_include_directories(lnv_text_unicode PRIVATE ${PROJECT_SOURCE_DIR}/src/text)
    target_link_libraries(lnv_text_unicode PRIVATE Lunivect::Text lnv_harfbuzz lnv_unibreak)
    if(WIN32)
        target_compile_definitions(lnv_text_unicode PRIVATE _CRT_SECURE_NO_WARNINGS)
    elseif(NOT APPLE)
        target_link_libraries(lnv_text_unicode PRIVATE m)
    endif()
    lnv_apply_defaults(lnv_text_unicode)
endif()

# ---- Platform (T1-PLAT-01/02) -------------------------------------------------------------
# platform.host: the common layer on the host backend, everywhere (no display needed).
# conformance.platform: the SDL3 backend; needs a display (CI: Windows, Linux under Xvfb and weston),
# so it carries the "conformance" label for CI to run it where one exists.
if(TARGET Lunivect::Platform)
    add_executable(lnv_platform_tests platform/platform_main.c platform/test_platform_host.c platform/test_fs_watch.c
        platform/test_clip_formats.c platform/test_clip_offer.c platform/test_transfer_unix.c
        platform/test_date_style.c platform/test_folders.c platform/test_trash.c platform/trash_faults.c platform/test_collate.c platform/test_hotkeys.c platform/test_window_material.c platform/test_window_color.c platform/test_mobile_input.c platform/test_mobile_system.c platform/test_mobile_text.c platform/test_mobile_window.c platform/test_platform_file.c unit/files_fixture.c
        unit/lnv_test_runner.c unit/no_drag_win32.c)
    target_include_directories(lnv_platform_tests PRIVATE unit ${PROJECT_SOURCE_DIR}/src/platform)
    target_link_libraries(lnv_platform_tests PRIVATE Lunivect::Platform)
    if(IOS)
        target_sources(lnv_platform_tests PRIVATE platform/test_ios_files.m)
        target_compile_definitions(lnv_platform_tests PRIVATE LNV_TEST_PLATFORM_IOS=1)
        target_link_libraries(lnv_platform_tests PRIVATE "-framework UIKit" "-framework Foundation")
    endif()
    if(TARGET SDL3::SDL3-static)
        target_sources(lnv_platform_tests PRIVATE conformance/platform/test_platform_sdl3.c conformance/platform/test_hotkeys_sdl3.c)
        if(UNIX AND NOT APPLE AND NOT ANDROID)
            target_sources(lnv_platform_tests PRIVATE conformance/platform/test_x11_transfer.c conformance/platform/test_x11_activation.c conformance/platform/test_wayland_transfer.c)
        endif()
        target_compile_definitions(lnv_platform_tests PRIVATE LNV_TEST_PLATFORM_SDL3=1)
        target_link_libraries(lnv_platform_tests PRIVATE SDL3::SDL3-static)   # the test injects SDL events
        if(TARGET Lunivect::GPU AND (LNV_GPU_D3D11 OR LNV_GPU_VULKAN OR LNV_GPU_METAL))
            target_compile_definitions(lnv_platform_tests PRIVATE LNV_TEST_PLATFORM_GPU=1)
            target_link_libraries(lnv_platform_tests PRIVATE Lunivect::GPU)
        endif()
        if(APPLE AND LNV_GPU_METAL AND TARGET Lunivect::GPU)
            # The other program that the drags go to and come from.
            add_executable(lnv_mac_other platform/mac_other.m)
            target_link_libraries(lnv_mac_other PRIVATE "-framework AppKit" "-framework Foundation")
            # A program that the Finder opens files with.
            add_executable(lnv_mac_opener MACOSX_BUNDLE platform/mac_opener.c)
            set_target_properties(lnv_mac_opener PROPERTIES MACOSX_BUNDLE_GUI_IDENTIFIER org.lunivect.test.opener)
            target_link_libraries(lnv_mac_opener PRIVATE Lunivect::Platform)
            target_sources(lnv_platform_tests PRIVATE conformance/platform/test_window_cocoa.m conformance/platform/test_drag_cocoa.m
                conformance/platform/test_open_cocoa.m)
            target_compile_definitions(lnv_platform_tests PRIVATE LNV_TEST_PLATFORM_COCOA=1 LNV_TEST_MAC_OTHER="$<TARGET_FILE:lnv_mac_other>"
                LNV_TEST_MAC_OPENER="$<TARGET_BUNDLE_DIR:lnv_mac_opener>")
            add_dependencies(lnv_platform_tests lnv_mac_other lnv_mac_opener)
            target_link_libraries(lnv_platform_tests PRIVATE "-framework AppKit" "-framework QuartzCore")
        endif()
    endif()
    if(WIN32)
        target_compile_definitions(lnv_platform_tests PRIVATE _CRT_SECURE_NO_WARNINGS)   # getenv
        target_link_libraries(lnv_platform_tests PRIVATE gdi32 dwmapi)
    else()
        target_link_libraries(lnv_platform_tests PRIVATE m)
    endif()
    lnv_apply_defaults(lnv_platform_tests)
    if(WIN32 AND TARGET SDL3::SDL3-static)
        add_executable(lnv_win32_clip_iso_helper conformance/platform/win32_clip_iso_helper.c
            conformance/platform/win32_clip_iso_formats.c conformance/platform/win32_clip_iso_offers.c conformance/platform/win32_clip_iso_drops.c
            conformance/platform/win32_clip_iso_out.c unit/no_drag_win32.c)
        target_include_directories(lnv_win32_clip_iso_helper PRIVATE ${PROJECT_SOURCE_DIR}/src/platform)
        target_link_libraries(lnv_win32_clip_iso_helper PRIVATE Lunivect::Platform shell32)
        target_compile_definitions(lnv_win32_clip_iso_helper PRIVATE _CRT_SECURE_NO_WARNINGS)
        lnv_apply_defaults(lnv_win32_clip_iso_helper)
        add_dependencies(lnv_platform_tests lnv_win32_clip_iso_helper)
    endif()
    add_test(NAME platform.host COMMAND lnv_platform_tests platform.host.)
    set_tests_properties(platform.host PROPERTIES TIMEOUT 120 LABELS "unit")
    add_test(NAME platform.transfer_unix COMMAND lnv_platform_tests platform.transfer_unix.)
    set_tests_properties(platform.transfer_unix PROPERTIES TIMEOUT 60 LABELS "unit")
    add_test(NAME platform.fswatch COMMAND lnv_platform_tests platform.fswatch.)
    set_tests_properties(platform.fswatch PROPERTIES TIMEOUT 300 LABELS "unit")
    add_test(NAME platform.date_style COMMAND lnv_platform_tests platform.date_style.)
    set_tests_properties(platform.date_style PROPERTIES TIMEOUT 60 LABELS "unit")
    add_test(NAME platform.folders COMMAND lnv_platform_tests platform.folders.)
    set_tests_properties(platform.folders PROPERTIES TIMEOUT 120 LABELS "unit")
    add_test(NAME platform.trash COMMAND lnv_platform_tests platform.trash.)
    set_tests_properties(platform.trash PROPERTIES TIMEOUT 300 LABELS "unit")
    add_test(NAME platform.window_material COMMAND lnv_platform_tests material.)
    set_tests_properties(platform.window_material PROPERTIES TIMEOUT 60 LABELS "unit")
    add_test(NAME platform.window_color COMMAND lnv_platform_tests color.)
    set_tests_properties(platform.window_color PROPERTIES TIMEOUT 60 LABELS "unit")
    add_test(NAME platform.file COMMAND lnv_platform_tests platform.file.)
    set_tests_properties(platform.file PROPERTIES TIMEOUT 120 LABELS "unit")
    add_test(NAME platform.mobile COMMAND lnv_platform_tests mobile.)
    set_tests_properties(platform.mobile PROPERTIES TIMEOUT 60 LABELS "unit")
    add_test(NAME platform.collate COMMAND lnv_platform_tests platform.collate.)
    set_tests_properties(platform.collate PROPERTIES TIMEOUT 120 LABELS "unit")
    add_test(NAME platform.hotkeys COMMAND lnv_platform_tests platform.hotkeys.)
    set_tests_properties(platform.hotkeys PROPERTIES TIMEOUT 60 LABELS "unit")
    if(TARGET SDL3::SDL3-static)
        add_test(NAME conformance.platform COMMAND lnv_platform_tests conformance.platform.)
        set_tests_properties(conformance.platform PROPERTIES TIMEOUT 300 LABELS "conformance")
    endif()
endif()

# ---- Image (T1-IMG-01) ----------------------------------------------------------------------
# Decoded pixels against the reference decoder's hashes (tests/image/data, make_test_images.py).
if(TARGET Lunivect::Image)
    add_executable(lnv_image_tests image/image_main.c image/test_image.c image/test_image_codecs.c image/test_image_color.c image/test_image_anim.c
                   image/test_image_colors.c image/test_image_provider.c unit/lnv_test_runner.c)
    target_include_directories(lnv_image_tests PRIVATE unit)
    target_link_libraries(lnv_image_tests PRIVATE Lunivect::Image)
    if(ANDROID)
        target_compile_definitions(lnv_image_tests PRIVATE LNV_IMAGE_TEST_DATA_DIR="${LNV_ANDROID_IMAGE_TEST_DATA_DIR}")
    else()
        target_compile_definitions(lnv_image_tests PRIVATE LNV_IMAGE_TEST_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/image/data")
    endif()
    if(WIN32)
        target_compile_definitions(lnv_image_tests PRIVATE _CRT_SECURE_NO_WARNINGS)   # fopen
    else()
        target_link_libraries(lnv_image_tests PRIVATE m)
    endif()
    lnv_apply_defaults(lnv_image_tests)
    add_test(NAME image.decode COMMAND lnv_image_tests image.)
    set_tests_properties(image.decode PROPERTIES TIMEOUT 120 LABELS "unit")
    add_test(NAME image.codecs COMMAND lnv_image_tests image_codecs.)
    set_tests_properties(image.codecs PROPERTIES TIMEOUT 120 LABELS "unit")
    add_test(NAME image.anim COMMAND lnv_image_tests image_anim.)
    set_tests_properties(image.anim PROPERTIES TIMEOUT 120 LABELS "unit")
    add_test(NAME image.color COMMAND lnv_image_tests image_color.)
    set_tests_properties(image.color PROPERTIES TIMEOUT 120 LABELS "unit")
    add_test(NAME image.colors COMMAND lnv_image_tests image_colors.)
    set_tests_properties(image.colors PROPERTIES TIMEOUT 120 LABELS "unit")
    add_test(NAME image.provider COMMAND lnv_image_tests image_provider.)
    set_tests_properties(image.provider PROPERTIES TIMEOUT 120 LABELS "unit")
    if(ANDROID)
        set_property(TEST image.decode image.codecs image.anim image.color image.colors image.provider APPEND PROPERTY ENVIRONMENT
            "LNV_IMAGE_TEST_DATA_DIR=${CMAKE_CURRENT_SOURCE_DIR}/image/data")
    endif()
endif()

# ---- Animation (T2-ANIM-01, RFC-0010) -------------------------------------------------------
if(TARGET Lunivect::Animation)
    add_executable(lnv_anim_tests animation/anim_main.c animation/test_animation.c animation/test_timeline.c
                   unit/lnv_test_runner.c)
    target_include_directories(lnv_anim_tests PRIVATE unit)
    target_link_libraries(lnv_anim_tests PRIVATE Lunivect::Animation)
    if(WIN32)
        target_compile_definitions(lnv_anim_tests PRIVATE _CRT_SECURE_NO_WARNINGS)
    else()
        target_link_libraries(lnv_anim_tests PRIVATE m)
    endif()
    lnv_apply_defaults(lnv_anim_tests)
    add_test(NAME anim.core COMMAND lnv_anim_tests anim.)
    set_tests_properties(anim.core PROPERTIES TIMEOUT 120 LABELS "unit")
endif()

# ---- Audio (T3-AUD-01 / T3-AUD-02, RFC-0012, ADR-0013, ADR-0014, ADR-0016) --------------------
if(TARGET Lunivect::Audio)
    add_executable(lnv_audio_tests
        audio/audio_main.c
        audio/test_audio.c
        audio/test_audio_dsp.c
        audio/test_audio_follow.c
        audio/test_audio_session.c
        unit/lnv_test_runner.c)
    target_include_directories(lnv_audio_tests PRIVATE unit "${PROJECT_SOURCE_DIR}/src/audio")
    target_link_libraries(lnv_audio_tests PRIVATE Lunivect::Audio)
    if(LNV_AUDIO_STRETCH)
        target_compile_definitions(lnv_audio_tests PRIVATE LNV_AUDIO_HAS_STRETCH=1)
    endif()
    if(WIN32)
        target_compile_definitions(lnv_audio_tests PRIVATE _CRT_SECURE_NO_WARNINGS)
    else()
        target_link_libraries(lnv_audio_tests PRIVATE m)
    endif()
    lnv_apply_defaults(lnv_audio_tests)
    foreach(suite core bitperfect clock resampler concurrency dsp analysis session)
        add_test(NAME audio.${suite} COMMAND lnv_audio_tests audio.${suite}.)
        set_tests_properties(audio.${suite} PROPERTIES TIMEOUT 120 LABELS "unit")
    endforeach()
    # Two entries: under a sanitizer all of it in one process could come close to the time limit.
    add_test(NAME audio.follow COMMAND lnv_audio_tests audio.follow. --skip=audio.follow.random)
    add_test(NAME audio.follow_random COMMAND lnv_audio_tests audio.follow.random)
    set_tests_properties(audio.follow audio.follow_random PROPERTIES TIMEOUT 120 LABELS "unit")

    # Dedicated C++17 real-time callback safety probe (global operator new/delete + LnvAllocator + log sink).
    add_executable(lnv_audio_rt_probe audio/test_audio_rt_probe.cpp)
    target_link_libraries(lnv_audio_rt_probe PRIVATE Lunivect::Audio)
    if(LNV_AUDIO_STRETCH)
        target_compile_definitions(lnv_audio_rt_probe PRIVATE LNV_AUDIO_HAS_STRETCH=1)
    endif()
    lnv_apply_defaults(lnv_audio_rt_probe)
    add_test(NAME audio.rt_probe COMMAND lnv_audio_rt_probe)
    set_tests_properties(audio.rt_probe PROPERTIES TIMEOUT 60 LABELS "unit")
endif()
# ---- Media (T3-MED-01, RFC-0013, ADR-0015; T4-MED-02/03/04, RFC-0019, ADR-0008) -------------
if(TARGET Lunivect::Media)
    set(_lnv_media_test_srcs
        media/media_main.c
        media/test_media.c
        media/test_media_video.c
        media/test_media_subtitle.c
        media/test_media_player.c
        media/test_media_player_transport.c
        unit/files_fixture.c
        unit/lnv_test_runner.c)
    if(APPLE)
        list(APPEND _lnv_media_test_srcs media/test_media_video_apple.m)
    endif()
    set(_lnv_media_has_mf OFF)
    if(WIN32 AND LNV_MEDIA_PLATFORM AND TARGET Lunivect::Render2D) # its film comes from test_media_video.c, which makes it only then
        set(_lnv_media_has_mf ON)
        list(APPEND _lnv_media_test_srcs media/test_media_video_mf.c)
    endif()
    set(_lnv_media_has_golden OFF)
    if(TARGET Lunivect::Render2D AND (LNV_GPU_D3D11 OR LNV_GPU_VULKAN OR LNV_GPU_METAL) AND NOT ANDROID)
        set(_lnv_media_has_golden ON)
        list(APPEND _lnv_media_test_srcs golden/golden.c)
    endif()
    add_executable(lnv_media_tests ${_lnv_media_test_srcs})
    target_include_directories(lnv_media_tests PRIVATE unit golden ${CMAKE_SOURCE_DIR}/src/media)
    target_link_libraries(lnv_media_tests PRIVATE Lunivect::Media)
    if(LNV_ENABLE_AUDIO)
        target_include_directories(lnv_media_tests PRIVATE ${CMAKE_SOURCE_DIR}/src/audio) # offline test hooks
    endif()
    if(ANDROID)
        target_compile_definitions(lnv_media_tests PRIVATE LNV_MEDIA_FIXTURES_DIR="${LNV_ANDROID_MEDIA_FIXTURES_DIR}")
    else()
        target_compile_definitions(lnv_media_tests PRIVATE LNV_MEDIA_FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/media/fixtures")
    endif()
    if(LNV_MEDIA_PLATFORM)
        target_compile_definitions(lnv_media_tests PRIVATE LNV_TEST_MEDIA_PLATFORM=1)
    endif()
    if(_lnv_media_has_mf)
        target_compile_definitions(lnv_media_tests PRIVATE LNV_TEST_MEDIA_MF=1)
    endif()
    if(LNV_MEDIA_FFMPEG)
        target_compile_definitions(lnv_media_tests PRIVATE LNV_TEST_MEDIA_FFMPEG=1)
    endif()
    if(TARGET Lunivect::Render2D)
        target_link_libraries(lnv_media_tests PRIVATE Lunivect::Render2D)
    endif()
    if(TARGET Lunivect::UI)
        target_link_libraries(lnv_media_tests PRIVATE Lunivect::UI)
    endif()
    if(TARGET lnv_ogg)
        target_link_libraries(lnv_media_tests PRIVATE lnv_ogg)
        target_compile_definitions(lnv_media_tests PRIVATE LNV_TEST_MEDIA_OGG=1)
    endif()
    if(TARGET lnv_opus_test_enc)
        target_link_libraries(lnv_media_tests PRIVATE lnv_opus_test_enc)
        target_compile_definitions(lnv_media_tests PRIVATE LNV_TEST_MEDIA_OPUS=1)
    endif()
    if(TARGET lnv_dav1d)
        target_link_libraries(lnv_media_tests PRIVATE lnv_dav1d)
        target_compile_definitions(lnv_media_tests PRIVATE LNV_TEST_MEDIA_DAV1D=1)
    endif()
    if(_lnv_media_has_golden)
        target_compile_definitions(lnv_media_tests PRIVATE
            LNV_TEST_MEDIA_GOLDEN=1
            LNV_GOLDEN_REF_DIR="${CMAKE_CURRENT_SOURCE_DIR}/golden/ref"
            LNV_GOLDEN_OUT_DIR="${CMAKE_BINARY_DIR}/golden-out")
        foreach(_mbackend d3d11 vulkan metal)
            string(TOUPPER ${_mbackend} _mupper)
            if(LNV_GPU_${_mupper})
                target_compile_definitions(lnv_media_tests PRIVATE LNV_GOLDEN_${_mupper}=1)
            endif()
        endforeach()
    endif()
    if(WIN32)
        target_compile_definitions(lnv_media_tests PRIVATE _CRT_SECURE_NO_WARNINGS)
        target_link_libraries(lnv_media_tests PRIVATE ole32)
    else()
        target_link_libraries(lnv_media_tests PRIVATE m)
    endif()
    if(APPLE)
        target_link_libraries(lnv_media_tests PRIVATE
            "-framework Foundation"
            "-framework AVFoundation"
            "-framework CoreMedia"
            "-framework CoreVideo")
    endif()
    lnv_apply_defaults(lnv_media_tests)
    set(_lnv_media_suites decode metadata platform video subtitle player)
    if(_lnv_media_has_mf)
        list(APPEND _lnv_media_suites mf)
    endif()
    foreach(suite IN LISTS _lnv_media_suites)
        add_test(NAME media.${suite} COMMAND lnv_media_tests media.${suite}.)
        set_tests_properties(media.${suite} PROPERTIES TIMEOUT 120 LABELS "unit")
        if(ANDROID)
            set_property(TEST media.${suite} APPEND PROPERTY ENVIRONMENT
                "LNV_MEDIA_FIXTURES_DIR=${CMAKE_CURRENT_SOURCE_DIR}/media/fixtures")
        endif()
    endforeach()
    # Mostly waiting: 1 minute, but over 2 where timers are late (the macOS machines of the CI).
    set_tests_properties(media.player PROPERTIES TIMEOUT 300)
    if(_lnv_media_has_mf)
        set_tests_properties(media.mf PROPERTIES TIMEOUT 600) # waits for what does not come, too: 80 s, and over 5 minutes on a busy computer
    endif()
    if(_lnv_media_has_golden AND TARGET lnv_dav1d)
        foreach(_mbackend d3d11 vulkan metal)
            string(TOUPPER ${_mbackend} _mupper)
            if(LNV_GPU_${_mupper})
                add_test(NAME media.golden.${_mbackend} COMMAND lnv_media_tests media.golden.${_mbackend})
                set_tests_properties(media.golden.${_mbackend} PROPERTIES TIMEOUT 120 LABELS "golden")
            endif()
        endforeach()
    endif()
    if(LNV_ENABLE_AUDIO)
        add_test(NAME media.feeder COMMAND lnv_media_tests media.feeder.)
        set_tests_properties(media.feeder PROPERTIES TIMEOUT 180 LABELS "unit")
    endif()

    # Optional dynamic FFmpeg ABI 59/57, 61/59, and mismatch-rejection tests (T4S-TEST-01, ADR-0008 §5).
    # Compiles src/media/media_video_ffmpeg.c with LNV_MEDIA_HAS_FFMPEG=1 (runtime dlopen/LoadLibraryExW
    # only; never statically links FFmpeg) against isolated mock shared libraries per ABI pair.
    if(NOT ANDROID AND NOT IOS)
        function(lnv_add_mock_ffmpeg_lib target out_dir role file_major reported_major)
            # Use MODULE (not SHARED) so mock libraries use CMAKE_MODULE_LINKER_FLAGS and never
            # inherit CI's CMAKE_SHARED_LINKER_FLAGS (/MAP:lunivect.map / -Wl,-Map=lunivect.map).
            add_library(${target} MODULE media/mock_ffmpeg_stub.c)
            if(role STREQUAL "avutil")
                target_compile_definitions(${target} PRIVATE MOCK_IS_AVUTIL=1 MOCK_AVUTIL_MAJOR=${reported_major})
            else()
                target_compile_definitions(${target} PRIVATE MOCK_IS_AVCODEC=1 MOCK_AVCODEC_MAJOR=${reported_major})
            endif()
            if(WIN32)
                set_target_properties(${target} PROPERTIES
                    PREFIX ""
                    OUTPUT_NAME "${role}-${file_major}"
                    SUFFIX ".dll"
                    RUNTIME_OUTPUT_DIRECTORY "${out_dir}"
                    LIBRARY_OUTPUT_DIRECTORY "${out_dir}"
                    ARCHIVE_OUTPUT_DIRECTORY "${out_dir}")
            elseif(APPLE)
                set_target_properties(${target} PROPERTIES
                    PREFIX "lib"
                    OUTPUT_NAME "${role}.${file_major}"
                    SUFFIX ".dylib"
                    LIBRARY_OUTPUT_DIRECTORY "${out_dir}")
            else()
                set_target_properties(${target} PROPERTIES
                    PREFIX "lib"
                    OUTPUT_NAME "${role}"
                    SUFFIX ".so.${file_major}"
                    NO_SONAME ON
                    LIBRARY_OUTPUT_DIRECTORY "${out_dir}")
            endif()
            lnv_apply_defaults(${target})
        endfunction()

        function(lnv_add_ffmpeg_abi_case tag expect_avcodec expect_avutil)
            set(_dir "${CMAKE_CURRENT_BINARY_DIR}/ffmpeg_abi_${tag}")
            set(_exe "lnv_test_ffmpeg_abi_${tag}")
            add_executable(${_exe}
                media/test_ffmpeg_abi.c
                "${CMAKE_SOURCE_DIR}/src/media/media_video_ffmpeg.c")
            target_include_directories(${_exe} PRIVATE "${CMAKE_SOURCE_DIR}/src/media")
            target_link_libraries(${_exe} PRIVATE Lunivect::Core)
            target_compile_definitions(${_exe} PRIVATE
                LNV_HAS_MEDIA=1
                LNV_MEDIA_HAS_FFMPEG=1
                LNV_TEST_EXPECT_AVCODEC_MAJOR=${expect_avcodec}
                LNV_TEST_EXPECT_AVUTIL_MAJOR=${expect_avutil})
            if(WIN32)
                target_compile_definitions(${_exe} PRIVATE _CRT_SECURE_NO_WARNINGS)
            elseif(NOT APPLE)
                target_link_libraries(${_exe} PRIVATE dl)
            endif()
            set_target_properties(${_exe} PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${_dir}")
            if(APPLE)
                set_target_properties(${_exe} PROPERTIES BUILD_RPATH "@loader_path")
            elseif(UNIX)
                set_target_properties(${_exe} PROPERTIES BUILD_RPATH "$ORIGIN")
            endif()
            lnv_apply_defaults(${_exe})
            add_test(NAME media.ffmpeg_abi.${tag} COMMAND ${_exe})
            set_tests_properties(media.ffmpeg_abi.${tag} PROPERTIES TIMEOUT 60 LABELS "unit")
            if(APPLE)
                set_tests_properties(media.ffmpeg_abi.${tag} PROPERTIES ENVIRONMENT "DYLD_LIBRARY_PATH=${_dir}")
            elseif(UNIX)
                set_tests_properties(media.ffmpeg_abi.${tag} PROPERTIES ENVIRONMENT "LD_LIBRARY_PATH=${_dir}")
            endif()
        endfunction()

        # Case 1: ABI 59/57 (FFmpeg 5.1) with wrong-major blockers for 61/59 and 60/58 so system FFmpeg is bypassed.
        set(_ff59_dir "${CMAKE_CURRENT_BINARY_DIR}/ffmpeg_abi_59_57")
        lnv_add_mock_ffmpeg_lib(lnv_mock_ff59_u57 "${_ff59_dir}" avutil 57 57)
        lnv_add_mock_ffmpeg_lib(lnv_mock_ff59_c59 "${_ff59_dir}" avcodec 59 59)
        lnv_add_mock_ffmpeg_lib(lnv_mock_ff59_blk_u58 "${_ff59_dir}" avutil 58 99)
        lnv_add_mock_ffmpeg_lib(lnv_mock_ff59_blk_c60 "${_ff59_dir}" avcodec 60 99)
        lnv_add_mock_ffmpeg_lib(lnv_mock_ff59_blk_u59 "${_ff59_dir}" avutil 59 99)
        lnv_add_mock_ffmpeg_lib(lnv_mock_ff59_blk_c61 "${_ff59_dir}" avcodec 61 99)
        lnv_add_ffmpeg_abi_case(59_57 59 57)
        add_dependencies(lnv_test_ffmpeg_abi_59_57
            lnv_mock_ff59_u57 lnv_mock_ff59_c59
            lnv_mock_ff59_blk_u58 lnv_mock_ff59_blk_c60
            lnv_mock_ff59_blk_u59 lnv_mock_ff59_blk_c61)

        # Case 2: ABI 61/59 (FFmpeg 7.1, highest priority pair).
        set(_ff61_dir "${CMAKE_CURRENT_BINARY_DIR}/ffmpeg_abi_61_59")
        lnv_add_mock_ffmpeg_lib(lnv_mock_ff61_u59 "${_ff61_dir}" avutil 59 59)
        lnv_add_mock_ffmpeg_lib(lnv_mock_ff61_c61 "${_ff61_dir}" avcodec 61 61)
        lnv_add_ffmpeg_abi_case(61_59 61 59)
        add_dependencies(lnv_test_ffmpeg_abi_61_59 lnv_mock_ff61_u59 lnv_mock_ff61_c61)

        # Case 3: Major-version mismatch rejection (all 3 pairs report wrong majors).
        set(_ffmm_dir "${CMAKE_CURRENT_BINARY_DIR}/ffmpeg_abi_version_mismatch")
        lnv_add_mock_ffmpeg_lib(lnv_mock_ffmm_u59 "${_ffmm_dir}" avutil 59 59)
        lnv_add_mock_ffmpeg_lib(lnv_mock_ffmm_c61 "${_ffmm_dir}" avcodec 61 60)
        lnv_add_mock_ffmpeg_lib(lnv_mock_ffmm_u58 "${_ffmm_dir}" avutil 58 99)
        lnv_add_mock_ffmpeg_lib(lnv_mock_ffmm_c60 "${_ffmm_dir}" avcodec 60 99)
        lnv_add_mock_ffmpeg_lib(lnv_mock_ffmm_u57 "${_ffmm_dir}" avutil 57 99)
        lnv_add_mock_ffmpeg_lib(lnv_mock_ffmm_c59 "${_ffmm_dir}" avcodec 59 99)
        lnv_add_ffmpeg_abi_case(version_mismatch 0 0)
        add_dependencies(lnv_test_ffmpeg_abi_version_mismatch
            lnv_mock_ffmm_u59 lnv_mock_ffmm_c61
            lnv_mock_ffmm_u58 lnv_mock_ffmm_c60
            lnv_mock_ffmm_u57 lnv_mock_ffmm_c59)

        # Ensure building only `--target lnv_media_tests` (e.g. linux-media-no-audio CI step)
        # also builds the FFmpeg ABI executables matched by `ctest -R '^media\.'`.
        add_dependencies(lnv_media_tests
            lnv_test_ffmpeg_abi_59_57
            lnv_test_ffmpeg_abi_61_59
            lnv_test_ffmpeg_abi_version_mismatch)
    endif()
endif()

# ---- Layout v1 syntax, sema, bytecode, binary & layoutc CLI (T3-LAY-01/02, RFC-0015, Core-only) ----
if(TARGET Lunivect::LayoutSyntax)
    add_executable(lnv_layout_syntax_tests
        layout/layout_syntax_main.c
        layout/test_layout_syntax.c
        unit/lnv_test_runner.c)
    target_include_directories(lnv_layout_syntax_tests PRIVATE unit)
    target_link_libraries(lnv_layout_syntax_tests PRIVATE Lunivect::LayoutSyntax)
    if(WIN32)
        target_compile_definitions(lnv_layout_syntax_tests PRIVATE _CRT_SECURE_NO_WARNINGS)
    else()
        target_link_libraries(lnv_layout_syntax_tests PRIVATE m)
    endif()
    lnv_apply_defaults(lnv_layout_syntax_tests)
    add_test(NAME layout.syntax COMMAND lnv_layout_syntax_tests layout.syntax.)
    set_tests_properties(layout.syntax PROPERTIES TIMEOUT 120 LABELS "unit")

    add_executable(lnv_layout_sema_tests
        layout/layout_sema_main.c
        layout/test_layout_sema.c
        layout/test_layout_machine_sema.c
        unit/lnv_test_runner.c)
    target_include_directories(lnv_layout_sema_tests PRIVATE unit)
    target_link_libraries(lnv_layout_sema_tests PRIVATE Lunivect::LayoutSyntax)
    if(TARGET lnvl_widgets_json)   # T5-UI-12
        target_sources(lnv_layout_sema_tests PRIVATE layout/test_layout_widgets_json.c)
        target_link_libraries(lnv_layout_sema_tests PRIVATE lnvl_widgets_json)
        target_compile_definitions(lnv_layout_sema_tests PRIVATE LNV_TEST_WIDGETS_JSON=1
            LNV_TEST_METADATA_DIR="${CMAKE_SOURCE_DIR}/metadata/widgets")
    endif()
    if(WIN32)
        target_compile_definitions(lnv_layout_sema_tests PRIVATE _CRT_SECURE_NO_WARNINGS)
    else()
        target_link_libraries(lnv_layout_sema_tests PRIVATE m)
    endif()
    lnv_apply_defaults(lnv_layout_sema_tests)
    add_test(NAME layout.sema COMMAND lnv_layout_sema_tests layout.sema.)
    set_tests_properties(layout.sema PROPERTIES TIMEOUT 120 LABELS "unit")

    if(TARGET layoutc AND NOT ANDROID)
        find_package(Python3 COMPONENTS Interpreter)
        if(Python3_Interpreter_FOUND)
            add_test(NAME layout.cli.layoutc
                COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/layout/test_layoutc.py"
                        "$<TARGET_FILE:layoutc>")
            set_tests_properties(layout.cli.layoutc PROPERTIES TIMEOUT 120 LABELS "unit")
        endif()
    endif()
    if(TARGET lnvl_ls_core AND NOT ANDROID)
        add_executable(lnv_layout_lsp_tests
            layout/layout_lsp_main.c
            layout/test_layout_lsp.c
            unit/lnv_test_runner.c)
        target_include_directories(lnv_layout_lsp_tests PRIVATE unit)
        target_link_libraries(lnv_layout_lsp_tests PRIVATE lnvl_ls_core)
        if(WIN32)
            target_compile_definitions(lnv_layout_lsp_tests PRIVATE _CRT_SECURE_NO_WARNINGS)
        else()
            target_link_libraries(lnv_layout_lsp_tests PRIVATE m)
        endif()
        lnv_apply_defaults(lnv_layout_lsp_tests)
        add_test(NAME layout.lsp COMMAND lnv_layout_lsp_tests layout.lsp.)
        set_tests_properties(layout.lsp PROPERTIES TIMEOUT 120 LABELS "unit")

        if(TARGET lnvl-ls)
            find_package(Python3 COMPONENTS Interpreter)
            if(Python3_Interpreter_FOUND)
                add_test(NAME layout.lsp.e2e
                    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/layout/test_lnvl_ls.py"
                            "$<TARGET_FILE:lnvl-ls>")
                set_tests_properties(layout.lsp.e2e PROPERTIES TIMEOUT 120 LABELS "unit")
            endif()
        endif()
    endif()
endif()
# ---- Layout v1 runtime, binding VM, hot reload & dual-path Golden (T3-LAY-03, RFC-0015 §6) ----
if(TARGET Lunivect::Layout)
    add_executable(lnv_layout_runtime_tests
        layout/layout_runtime_main.c
        layout/test_layout_runtime.c
        layout/test_layout_param_binding.c
        layout/test_layout_machine.c
        layout/test_layout_text.c
        layout/test_layout_widgets.c
        unit/lnv_test_runner.c)
    target_include_directories(lnv_layout_runtime_tests PRIVATE unit ${PROJECT_SOURCE_DIR}/src/layout/runtime)
    target_link_libraries(lnv_layout_runtime_tests PRIVATE Lunivect::Layout)
    if(TARGET Lunivect::Inspect)
        target_link_libraries(lnv_layout_runtime_tests PRIVATE Lunivect::Inspect)
        target_compile_definitions(lnv_layout_runtime_tests PRIVATE LNV_TEST_INSPECT=1)
    endif()
    if(TARGET lnvl_widgets_json)   # what lnv_layout_schema_write_json writes, read by the tools
        target_link_libraries(lnv_layout_runtime_tests PRIVATE lnvl_widgets_json)
        target_compile_definitions(lnv_layout_runtime_tests PRIVATE LNV_TEST_WIDGETS_JSON=1)
    endif()
    if(ANDROID)
        target_compile_definitions(lnv_layout_runtime_tests PRIVATE
            LNV_LAYOUT_TEST_FONT_PATH="${LNV_ANDROID_LAYOUT_TEST_FONT_PATH}"
            LNV_LAYOUT_DEMO_DIR="${LNV_ANDROID_LAYOUT_DEMO_DIR}")
    else()
        target_compile_definitions(lnv_layout_runtime_tests PRIVATE
            LNV_LAYOUT_TEST_FONT_PATH="${CMAKE_SOURCE_DIR}/third_party/ibm-plex-sans/packages/plex-sans/fonts/complete/ttf/IBMPlexSans-Regular.ttf"
            LNV_LAYOUT_DEMO_DIR="${CMAKE_SOURCE_DIR}/examples/layout-demo"
            LNV_LAYOUT_FUZZ_CORPUS_DIR="${CMAKE_SOURCE_DIR}/tests/fuzz/corpus/layout_binary")
    endif()
    if(LNV_GPU_D3D11)
        target_compile_definitions(lnv_layout_runtime_tests PRIVATE LNV_TEST_D3D11=1)
    endif()
    if(LNV_GPU_VULKAN)
        target_compile_definitions(lnv_layout_runtime_tests PRIVATE LNV_TEST_VULKAN=1)
    endif()
    if(LNV_GPU_METAL)
        target_compile_definitions(lnv_layout_runtime_tests PRIVATE LNV_TEST_METAL=1)
    endif()
    if(WIN32)
        target_compile_definitions(lnv_layout_runtime_tests PRIVATE _CRT_SECURE_NO_WARNINGS)
    else()
        target_link_libraries(lnv_layout_runtime_tests PRIVATE m)
    endif()
    lnv_apply_defaults(lnv_layout_runtime_tests)
    add_test(NAME layout.runtime COMMAND lnv_layout_runtime_tests layout.runtime.)
    set_tests_properties(layout.runtime PROPERTIES TIMEOUT 180 LABELS "unit")
    if(ANDROID)
        set_property(TEST layout.runtime APPEND PROPERTY ENVIRONMENT
            "LNV_LAYOUT_DEMO_DIR=${CMAKE_SOURCE_DIR}/examples/layout-demo"
            "LNV_LAYOUT_TEST_FONT_PATH=${CMAKE_SOURCE_DIR}/third_party/ibm-plex-sans/packages/plex-sans/fonts/complete/ttf/IBMPlexSans-Regular.ttf")
    endif()
endif()
# ---- App (T1-APP-01) ------------------------------------------------------------------------
# app.args: argument checks, everywhere. app.oom: out-of-memory paths that stop before any window
# exists. conformance.app: the main loop on real windows; needs a display and the SDL3 backend, so it
# carries the "conformance" label like conformance.platform.
if(TARGET Lunivect::App)
    add_executable(lnv_app_tests app/app_main.c app/test_app.c app/test_app_menu_bridge.c
        app/test_app_drag.c app/test_app_menu_windows.c app/test_dock_windows.c app/test_window_material.c app/test_window_color.c app/test_app_ios.c gpu/test_backend.c
        app/test_pipelines.c "${PROJECT_SOURCE_DIR}/src/app/pipelines.c"   # in App on Android only
        unit/files_fixture.c unit/no_drag_win32.c unit/lnv_test_runner.c)
    target_include_directories(lnv_app_tests PRIVATE unit ${CMAKE_SOURCE_DIR}/src/app)
    target_link_libraries(lnv_app_tests PRIVATE Lunivect::App)
    if(TARGET SDL3::SDL3-static)
        target_compile_definitions(lnv_app_tests PRIVATE LNV_TEST_APP_SDL3=1)
        target_link_libraries(lnv_app_tests PRIVATE SDL3::SDL3-static)   # the live-resize test injects an SDL event
    endif()
    if(WIN32)
        target_compile_definitions(lnv_app_tests PRIVATE _CRT_SECURE_NO_WARNINGS)   # getenv, fopen
    else()
        target_link_libraries(lnv_app_tests PRIVATE m)
    endif()
    if(IOS)
        target_sources(lnv_app_tests PRIVATE app/test_a11y_ios.m)
        target_compile_definitions(lnv_app_tests PRIVATE LNV_TEST_APP_IOS=1)
        target_link_libraries(lnv_app_tests PRIVATE "-framework UIKit" "-framework Foundation")
        add_test(NAME a11y.ios COMMAND lnv_app_tests a11y.ios.)
        set_tests_properties(a11y.ios PROPERTIES TIMEOUT 120 LABELS "unit")
    elseif(APPLE)
        target_sources(lnv_app_tests PRIVATE app/test_a11y_macos.m app/test_drag_macos.m app/test_memory_macos.m app/test_menu_macos.m)
        target_compile_definitions(lnv_app_tests PRIVATE LNV_TEST_APP_MACOS=1)
        target_link_libraries(lnv_app_tests PRIVATE "-framework AppKit" "-framework Foundation")
        add_test(NAME a11y.macos COMMAND lnv_app_tests a11y.macos.)
        set_tests_properties(a11y.macos PROPERTIES TIMEOUT 120 LABELS "unit")
    endif()
    lnv_apply_defaults(lnv_app_tests)
    add_test(NAME app.args COMMAND lnv_app_tests app.args)
    set_tests_properties(app.args PROPERTIES TIMEOUT 60 LABELS "unit")
    add_test(NAME app.oom COMMAND lnv_app_tests app.oom.)   # out-of-memory paths that need no display
    set_tests_properties(app.oom PROPERTIES TIMEOUT 60 LABELS "unit")
    add_test(NAME app.dock COMMAND lnv_app_tests app.dock.)
    set_tests_properties(app.dock PROPERTIES TIMEOUT 60 LABELS "unit")
    add_test(NAME app.menu COMMAND lnv_app_tests app.menu.)
    set_tests_properties(app.menu PROPERTIES TIMEOUT 60 LABELS "unit")
    add_test(NAME app.window_material COMMAND lnv_app_tests material.)   # no window
    set_tests_properties(app.window_material PROPERTIES TIMEOUT 60 LABELS "unit")
    add_test(NAME app.window_color COMMAND lnv_app_tests color.)   # no window
    set_tests_properties(app.window_color PROPERTIES TIMEOUT 120 LABELS "unit")
    add_test(NAME app.pipeline_cache COMMAND lnv_app_tests app.pipeline_cache.)   # no window, on every system
    set_tests_properties(app.pipeline_cache PROPERTIES TIMEOUT 60 LABELS "unit")
    add_test(NAME app.ios COMMAND lnv_app_tests app.ios.)   # no window, on every system
    set_tests_properties(app.ios PROPERTIES TIMEOUT 60 LABELS "unit")
    add_test(NAME app.single_instance COMMAND lnv_app_tests app.single_instance_)
    set_tests_properties(app.single_instance PROPERTIES TIMEOUT 60 LABELS "unit")
    if(TARGET SDL3::SDL3-static)
        add_test(NAME conformance.app COMMAND lnv_app_tests conformance.app.)
        set_tests_properties(conformance.app PROPERTIES TIMEOUT 300 LABELS "conformance")
    endif()
    if(WIN32)
        add_executable(lnv_a11y_win32_tests app/test_a11y_win32.cpp unit/lnv_test_runner.c)
        target_include_directories(lnv_a11y_win32_tests PRIVATE unit "${PROJECT_SOURCE_DIR}/src/app")
        target_link_libraries(lnv_a11y_win32_tests PRIVATE Lunivect::App imm32 ole32 oleaut32 user32 uuid)
        target_compile_definitions(lnv_a11y_win32_tests PRIVATE _CRT_SECURE_NO_WARNINGS)
        lnv_apply_defaults(lnv_a11y_win32_tests)
        add_test(NAME a11y.win32 COMMAND lnv_a11y_win32_tests a11y.win32.)
        set_tests_properties(a11y.win32 PROPERTIES TIMEOUT 120 LABELS "unit")
    endif()
endif()

# ---- UI core tests (T2-UI-01, RFC-0011) --------------------------------------------------
if(TARGET Lunivect::UI)
    add_executable(lnv_ui_tests
        ui/ui_main.c
        ui/ui_derived.c
        ui/test_ui_core.c
        ui/test_ui_style.c
        ui/test_ui_anim.c
        ui/test_ui_read_only.c
        ui/test_ui_layout.c
        ui/test_ui_events.c
        ui/test_ui_cursor.c
        ui/test_ui_custom.c
        ui/test_ui_area.c
        ui/test_ui_zoom.c
        ui/test_ui_rows.c
        ui/test_ui_grid.c
        ui/test_ui_kit.c
        ui/test_ui_rules.c
        ui/test_ui_a11y.c
        ui/test_ui_reader.c
        ui/test_ui_shot.c
        "${PROJECT_SOURCE_DIR}/src/app/a11y_shot.c"
        "${PROJECT_SOURCE_DIR}/src/app/a11y_tree.c"
        "${PROJECT_SOURCE_DIR}/src/app/a11y_name.c"
        ui/test_ui_scroll.c
        ui/test_ui_touch.c
        ui/test_ui_motion.c
        ui/test_ui_row_motion.c
        ui/test_ui_effects.c
        ui/test_ui_effect_text.c
        ui/test_ui_animated_image.c
        ui/test_ui_particles.c
        ui/test_ui_tilt.c
        ui/test_ui_glass.c
        ui/test_ui_machine.c
        ui/test_ui_prepare.c
        ui/test_ui_wide_color.c
        ui/test_ui_drawing.c
        ui/test_ui_sticky.c
        ui/test_ui_edge_fade.c
        ui/test_ui_drag.c
        ui/test_ui_reorder.c
        ui/test_ui_reorder_tabs.c
        ui/test_ui_doc_tabs.c
        ui/test_ui_reorder_tree.c
        ui/test_ui_drag_text.c
        ui/test_ui_extra.c
        ui/test_ui_semantics_ex.c
        ui/test_ui_viewports.c
        ui/test_ui_reentrancy_matrix.c
        ui/test_ui_event_invariants.c
        ui/test_workbench_p1.c
        ui/test_workbench_p2.c
        ui/test_menu_bar.c
        ui/test_workbench_p3.c
        ui/test_workbench_p4.c
        ui/widgets/test_widgets_basic.c
        ui/widgets/test_widgets_controls.c
        ui/widgets/test_widgets_media.c
        ui/widgets/test_widgets_extended.c
        ui/widgets/test_widgets_overlays.c
        ui/widgets/test_video_view.c
        ui/widgets/test_widgets_pro.c
        ui/widgets/test_dock.c
        ui/widgets/test_widgets_tiles.c
        ui/widgets/test_widgets_date.c
        ui/widgets/test_widgets_color.c
        ui/widgets/test_widgets_font.c
        ui/widgets/test_widget_reentry.c
        ui/widgets/test_widget_rows.c
        ui/widgets/test_text_props.c
        unit/lnv_test_runner.c)
    target_include_directories(lnv_ui_tests PRIVATE unit "${CMAKE_SOURCE_DIR}/src/ui")
    target_link_libraries(lnv_ui_tests PRIVATE Lunivect::UI)
    if(TARGET Lunivect::Image)
        target_link_libraries(lnv_ui_tests PRIVATE Lunivect::Image)
        target_compile_definitions(lnv_ui_tests PRIVATE LNV_TEST_HAS_IMAGE=1)
    endif()
    lnv_apply_defaults(lnv_ui_tests)
    lnv_test_drag_zero_link(lnv_ui_tests EXPECT_PRESENT)
    add_test(NAME ui.core COMMAND lnv_ui_tests ui.core)
    set_tests_properties(ui.core PROPERTIES TIMEOUT 60 LABELS "unit")
    add_test(NAME ui.style COMMAND lnv_ui_tests ui.style)
    set_tests_properties(ui.style PROPERTIES TIMEOUT 60 LABELS "unit")
    add_test(NAME ui.anim COMMAND lnv_ui_tests ui.anim.)
    set_tests_properties(ui.anim PROPERTIES TIMEOUT 60 LABELS "unit")
    add_test(NAME ui.read_only COMMAND lnv_ui_tests ui.read_only.)
    set_tests_properties(ui.read_only PROPERTIES TIMEOUT 60 LABELS "unit")
    add_test(NAME ui.layout COMMAND lnv_ui_tests ui.layout)
    set_tests_properties(ui.layout PROPERTIES TIMEOUT 60 LABELS "unit")
    add_test(NAME ui.events COMMAND lnv_ui_tests ui.events)
    set_tests_properties(ui.events PROPERTIES TIMEOUT 60 LABELS "unit")
    add_test(NAME ui.binding COMMAND lnv_ui_tests ui.binding)
    set_tests_properties(ui.binding PROPERTIES TIMEOUT 60 LABELS "unit")
    add_test(NAME ui.widgets.basic COMMAND lnv_ui_tests ui.widgets.basic)
    set_tests_properties(ui.widgets.basic PROPERTIES TIMEOUT 60 LABELS "unit")
    add_test(NAME ui.widgets.controls COMMAND lnv_ui_tests ui.widgets.controls)
    set_tests_properties(ui.widgets.controls PROPERTIES TIMEOUT 60 LABELS "unit")
    add_test(NAME ui.widgets.media COMMAND lnv_ui_tests ui.widgets.media)
    set_tests_properties(ui.widgets.media PROPERTIES TIMEOUT 60 LABELS "unit")
    add_test(NAME ui.widgets.extended COMMAND lnv_ui_tests ui.widgets.extended)
    set_tests_properties(ui.widgets.extended PROPERTIES TIMEOUT 60 LABELS "unit")
    add_test(NAME ui.widgets.overlays COMMAND lnv_ui_tests ui.widgets.overlays)
    set_tests_properties(ui.widgets.overlays PROPERTIES TIMEOUT 60 LABELS "unit")
    add_test(NAME ui.widgets.tiles COMMAND lnv_ui_tests ui.widgets.tiles.)
    set_tests_properties(ui.widgets.tiles PROPERTIES TIMEOUT 120 LABELS "unit")
    add_test(NAME ui.widgets.date COMMAND lnv_ui_tests ui.widgets.date.)
    set_tests_properties(ui.widgets.date PROPERTIES TIMEOUT 120 LABELS "unit")
    add_test(NAME ui.widgets.color COMMAND lnv_ui_tests ui.widgets.color.)
    set_tests_properties(ui.widgets.color PROPERTIES TIMEOUT 120 LABELS "unit")
    add_test(NAME ui.widgets.font COMMAND lnv_ui_tests ui.widgets.font.)
    set_tests_properties(ui.widgets.font PROPERTIES TIMEOUT 120 LABELS "unit")
    if(LNV_CONFIG_HAS_FONTCONFIG)
        target_compile_definitions(lnv_ui_tests PRIVATE LNV_TEST_FONTCONFIG=1)
    endif()
    add_test(NAME ui.scroll COMMAND lnv_ui_tests ui.scroll.)
    set_tests_properties(ui.scroll PROPERTIES TIMEOUT 120 LABELS "unit")
    add_test(NAME ui.touch COMMAND lnv_ui_tests ui.touch.)
    set_tests_properties(ui.touch PROPERTIES TIMEOUT 120 LABELS "unit")
    add_test(NAME ui.custom COMMAND lnv_ui_tests ui.custom.)
    set_tests_properties(ui.custom PROPERTIES TIMEOUT 120 LABELS "unit")
    add_test(NAME ui.area COMMAND lnv_ui_tests ui.area.)
    set_tests_properties(ui.area PROPERTIES TIMEOUT 120 LABELS "unit")
    add_test(NAME ui.zoom COMMAND lnv_ui_tests ui.zoom.)
    set_tests_properties(ui.zoom PROPERTIES TIMEOUT 180 LABELS "unit")
    add_test(NAME ui.cursor COMMAND lnv_ui_tests ui.cursor.)
    set_tests_properties(ui.cursor PROPERTIES TIMEOUT 60 LABELS "unit")
    add_test(NAME ui.rows COMMAND lnv_ui_tests ui.rows.)
    set_tests_properties(ui.rows PROPERTIES TIMEOUT 120 LABELS "unit")
    add_test(NAME ui.grid COMMAND lnv_ui_tests ui.grid.)
    set_tests_properties(ui.grid PROPERTIES TIMEOUT 120 LABELS "unit")
    add_test(NAME ui.kit COMMAND lnv_ui_tests ui.kit.)
    set_tests_properties(ui.kit PROPERTIES TIMEOUT 120 LABELS "unit")
    add_test(NAME ui.rules COMMAND lnv_ui_tests ui.rules.)
    set_tests_properties(ui.rules PROPERTIES TIMEOUT 120 LABELS "unit")
    add_test(NAME ui.a11y COMMAND lnv_ui_tests ui.a11y.)
    set_tests_properties(ui.a11y PROPERTIES TIMEOUT 120 LABELS "unit")
    add_test(NAME ui.reader COMMAND lnv_ui_tests ui.reader.)
    set_tests_properties(ui.reader PROPERTIES TIMEOUT 120 LABELS "unit")
    add_test(NAME ui.shot COMMAND lnv_ui_tests ui.shot.)
    set_tests_properties(ui.shot PROPERTIES TIMEOUT 120 LABELS "unit")
    # Once more, with nodes of classes that extend the built-in ones: tests/ui/ui_derived.h.
    add_test(NAME ui.derived COMMAND lnv_ui_tests ui.scroll. ui.touch. ui.reorder. ui.tabs. ui.doc_tabs. ui.widgets.basic. ui.widgets.controls.
             ui.widgets.extended. ui.edge_fade.)
    set_tests_properties(ui.derived PROPERTIES TIMEOUT 300 LABELS "unit" ENVIRONMENT "LNV_TEST_DERIVED=1")
    add_test(NAME ui.invariants COMMAND lnv_ui_tests ui.invariants.)
    set_tests_properties(ui.invariants PROPERTIES TIMEOUT 120 LABELS "unit")
    add_test(NAME ui.video_view COMMAND lnv_ui_tests ui.video_view)
    set_tests_properties(ui.video_view PROPERTIES TIMEOUT 60 LABELS "unit")
    # What the application does to the views from inside their calls takes as long as the rest of ui.pro. With TSan and with
    # MSVC and ASan, all of them in one program took more than 60 s on the CI machines, which was the limit.
    add_test(NAME ui.pro COMMAND lnv_ui_tests ui.pro. --skip=ui.pro.reentry_ --skip=ui.pro.rows_)
    add_test(NAME ui.pro.reentry COMMAND lnv_ui_tests ui.pro.reentry_ ui.pro.rows_)
    set_tests_properties(ui.pro ui.pro.reentry PROPERTIES TIMEOUT 300 LABELS "unit")
    add_test(NAME ui.workbench.p1 COMMAND lnv_ui_tests ui.workbench.)
    set_tests_properties(ui.workbench.p1 PROPERTIES TIMEOUT 60 LABELS "unit")
    add_test(NAME ui.viewports COMMAND lnv_ui_tests ui.viewports.)
    set_tests_properties(ui.viewports PROPERTIES TIMEOUT 60 LABELS "unit")
    add_test(NAME ui.matrix COMMAND lnv_ui_tests ui.matrix.)
    set_tests_properties(ui.matrix PROPERTIES TIMEOUT 60 LABELS "unit")
    add_test(NAME ui.effects COMMAND lnv_ui_tests ui.effects.)
    set_tests_properties(ui.effects PROPERTIES TIMEOUT 120 LABELS "unit")
    add_test(NAME ui.effect_text COMMAND lnv_ui_tests ui.effect_text.)
    set_tests_properties(ui.effect_text PROPERTIES TIMEOUT 120 LABELS "unit")
    add_test(NAME ui.animated_image COMMAND lnv_ui_tests ui.animated_image.)
    set_tests_properties(ui.animated_image PROPERTIES TIMEOUT 120 LABELS "unit")
    add_test(NAME ui.particles COMMAND lnv_ui_tests ui.particles.)
    add_test(NAME ui.tilt COMMAND lnv_ui_tests ui.tilt.)
    add_test(NAME ui.glass COMMAND lnv_ui_tests ui.glass.)
    add_test(NAME ui.wide_color COMMAND lnv_ui_tests ui.wide_color.)
    add_test(NAME ui.prepare COMMAND lnv_ui_tests ui.prepare.)
    add_test(NAME ui.move COMMAND lnv_ui_tests ui.move.)
    add_test(NAME ui.machine COMMAND lnv_ui_tests ui.machine.)   # RFC-0058
    set_tests_properties(ui.particles ui.tilt ui.glass ui.wide_color ui.prepare ui.move ui.machine PROPERTIES TIMEOUT 120 LABELS "unit")
    add_test(NAME ui.sticky COMMAND lnv_ui_tests ui.sticky.)
    set_tests_properties(ui.sticky PROPERTIES TIMEOUT 120 LABELS "unit")
    add_test(NAME ui.edge_fade COMMAND lnv_ui_tests ui.edge_fade.)
    set_tests_properties(ui.edge_fade PROPERTIES TIMEOUT 120 LABELS "unit")
    add_test(NAME ui.motion COMMAND lnv_ui_tests ui.motion.)
    set_tests_properties(ui.motion PROPERTIES TIMEOUT 120 LABELS "unit")
    add_test(NAME ui.drag COMMAND lnv_ui_tests ui.drag.)
    add_test(NAME ui.dock COMMAND lnv_ui_tests ui.dock.)
    set_tests_properties(ui.dock PROPERTIES TIMEOUT 120 LABELS "unit")
    add_test(NAME ui.reorder COMMAND lnv_ui_tests ui.reorder.)
    add_test(NAME ui.tabs COMMAND lnv_ui_tests ui.tabs.)
    add_test(NAME ui.doc_tabs COMMAND lnv_ui_tests ui.doc_tabs.)
    add_test(NAME ui.text_drag COMMAND lnv_ui_tests ui.text_drag.)
    set_tests_properties(ui.drag ui.reorder ui.tabs ui.doc_tabs ui.text_drag PROPERTIES TIMEOUT 120 LABELS "unit")
    add_test(NAME ui.text COMMAND lnv_ui_tests ui.text.)
    set_tests_properties(ui.text PROPERTIES TIMEOUT 120 LABELS "unit")
endif()

# ---- Game2D core tests (T4-G2D-01, RFC-0020) ---------------------------------------------
if(TARGET Lunivect::Game2D)
    add_executable(lnv_game2d_tests
        game2d/g2d_main.c
        game2d/test_game2d.c
        unit/lnv_test_runner.c)
    target_include_directories(lnv_game2d_tests PRIVATE unit)
    target_link_libraries(lnv_game2d_tests PRIVATE Lunivect::Game2D)
    if(LNV_ENABLE_IMAGE)
        target_compile_definitions(lnv_game2d_tests PRIVATE LNV_HAS_IMAGE=1)
    endif()
    if(LNV_GPU_D3D11)
        target_compile_definitions(lnv_game2d_tests PRIVATE LNV_TEST_G2D_D3D11=1)
    endif()
    if(LNV_GPU_D3D12)
        target_compile_definitions(lnv_game2d_tests PRIVATE LNV_TEST_G2D_D3D12=1)
    endif()
    if(LNV_GPU_VULKAN)
        target_compile_definitions(lnv_game2d_tests PRIVATE LNV_TEST_G2D_VULKAN=1)
    endif()
    if(LNV_GPU_METAL)
        target_compile_definitions(lnv_game2d_tests PRIVATE LNV_TEST_G2D_METAL=1)
    endif()
    if(LNV_GPU_GLES3)
        target_compile_definitions(lnv_game2d_tests PRIVATE LNV_TEST_G2D_GLES3=1)
    endif()
    if(WIN32)
        target_compile_definitions(lnv_game2d_tests PRIVATE _CRT_SECURE_NO_WARNINGS)
    else()
        target_link_libraries(lnv_game2d_tests PRIVATE m)
    endif()
    lnv_apply_defaults(lnv_game2d_tests)
    add_test(NAME game2d.core COMMAND lnv_game2d_tests game2d.)
    set_tests_properties(game2d.core PROPERTIES TIMEOUT 120 LABELS "unit")
endif()

# ---- Render3D core tests (T6-R3D-01, RFC-0024) -------------------------------------------
if(TARGET Lunivect::Render3D)
    add_executable(lnv_render3d_tests
        render3d/r3d_main.c
        render3d/test_render3d.c
        unit/lnv_test_runner.c)
    target_include_directories(lnv_render3d_tests PRIVATE unit)
    target_link_libraries(lnv_render3d_tests PRIVATE Lunivect::Render3D)
    if(LNV_GPU_D3D11)
        target_compile_definitions(lnv_render3d_tests PRIVATE LNV_TEST_R3D_D3D11=1)
    endif()
    if(LNV_GPU_D3D12)
        target_compile_definitions(lnv_render3d_tests PRIVATE LNV_TEST_R3D_D3D12=1)
    endif()
    if(LNV_GPU_VULKAN)
        target_compile_definitions(lnv_render3d_tests PRIVATE LNV_TEST_R3D_VULKAN=1)
    endif()
    if(LNV_GPU_METAL)
        target_compile_definitions(lnv_render3d_tests PRIVATE LNV_TEST_R3D_METAL=1)
    endif()
    if(LNV_GPU_GLES3)
        target_compile_definitions(lnv_render3d_tests PRIVATE LNV_TEST_R3D_GLES3=1)
    endif()
    if(WIN32)
        target_compile_definitions(lnv_render3d_tests PRIVATE _CRT_SECURE_NO_WARNINGS)
    else()
        target_link_libraries(lnv_render3d_tests PRIVATE m)
    endif()
    lnv_apply_defaults(lnv_render3d_tests)
    add_test(NAME render3d.core COMMAND lnv_render3d_tests render3d.)
    set_tests_properties(render3d.core PROPERTIES TIMEOUT 360 LABELS "unit")
endif()

if(TARGET Lunivect::Scene3D)
    add_executable(lnv_scene3d_tests
        scene3d/s3d_main.c
        scene3d/test_scene3d.c
        unit/lnv_test_runner.c)
    target_include_directories(lnv_scene3d_tests PRIVATE unit)
    target_link_libraries(lnv_scene3d_tests PRIVATE Lunivect::Scene3D)
    if(LNV_GPU_D3D11)
        target_compile_definitions(lnv_scene3d_tests PRIVATE LNV_TEST_S3D_D3D11=1)
    endif()
    if(LNV_GPU_D3D12)
        target_compile_definitions(lnv_scene3d_tests PRIVATE LNV_TEST_S3D_D3D12=1)
    endif()
    if(LNV_GPU_VULKAN)
        target_compile_definitions(lnv_scene3d_tests PRIVATE LNV_TEST_S3D_VULKAN=1)
    endif()
    if(LNV_GPU_METAL)
        target_compile_definitions(lnv_scene3d_tests PRIVATE LNV_TEST_S3D_METAL=1)
    endif()
    if(WIN32)
        target_compile_definitions(lnv_scene3d_tests PRIVATE _CRT_SECURE_NO_WARNINGS)
    else()
        target_link_libraries(lnv_scene3d_tests PRIVATE m)
    endif()
    lnv_apply_defaults(lnv_scene3d_tests)
    add_test(NAME scene3d.core COMMAND lnv_scene3d_tests scene3d.)
    set_tests_properties(scene3d.core PROPERTIES TIMEOUT 120 LABELS "unit")
endif()

if(TARGET Lunivect::Ext::ModelImport)
    add_executable(lnv_model_import_tests
        unit/lnv_test_runner.c
        scene3d/mi_main.c
        scene3d/test_model_import.c)
    target_include_directories(lnv_model_import_tests PRIVATE unit)
    target_link_libraries(lnv_model_import_tests PRIVATE Lunivect::Ext::ModelImport)
    if(WIN32)
        target_compile_definitions(lnv_model_import_tests PRIVATE _CRT_SECURE_NO_WARNINGS)
    else()
        target_link_libraries(lnv_model_import_tests PRIVATE m)
    endif()
    lnv_apply_defaults(lnv_model_import_tests)
    add_test(NAME ext.model_import COMMAND lnv_model_import_tests ext.model_import.)
    set_tests_properties(ext.model_import PROPERTIES TIMEOUT 120 LABELS "unit")
endif()

if(TARGET Lunivect::Ext::Viewport3D)
    add_executable(lnv_viewport3d_tests
        unit/lnv_test_runner.c
        viewport3d/v3d_main.c
        viewport3d/test_viewport3d.c)
    target_include_directories(lnv_viewport3d_tests PRIVATE unit)
    target_link_libraries(lnv_viewport3d_tests PRIVATE Lunivect::Ext::Viewport3D)
    if(TARGET Lunivect::Layout)
        target_link_libraries(lnv_viewport3d_tests PRIVATE Lunivect::Layout)
        target_compile_definitions(lnv_viewport3d_tests PRIVATE LNV_TEST_HAS_LAYOUT=1)
    endif()
    if(WIN32)
        target_compile_definitions(lnv_viewport3d_tests PRIVATE _CRT_SECURE_NO_WARNINGS)
    else()
        target_link_libraries(lnv_viewport3d_tests PRIVATE m)
    endif()
    lnv_apply_defaults(lnv_viewport3d_tests)
    add_test(NAME ext.viewport3d COMMAND lnv_viewport3d_tests ext.viewport3d.)
    set_tests_properties(ext.viewport3d PROPERTIES TIMEOUT 120 LABELS "unit")
endif()

if(TARGET Lunivect::Ext::Svg)
    add_executable(lnv_svg_tests
        unit/lnv_test_runner.c
        ext/svg_test_main.c
        ext/test_svg.c
        ext/test_svg_paint.c
        ext/test_svg_files.c)
    target_include_directories(lnv_svg_tests PRIVATE unit ext)
    target_link_libraries(lnv_svg_tests PRIVATE Lunivect::Ext::Svg)
    if(WIN32)
        target_compile_definitions(lnv_svg_tests PRIVATE _CRT_SECURE_NO_WARNINGS)
    endif()
    if((TARGET svgc OR LNV_SVGC) AND NOT ANDROID)      # its files are not on the device
        set(_lnv_svg_files ../apps/gallery/svg/landscape.svg ../apps/gallery/svg/icons/star.svg ../apps/gallery/svg/icons/arrow-left.svg)
        lnv_add_svg(lnv_svg_tests HEADER made_icons.h PREFIX made_ FILES ${_lnv_svg_files})
        target_sources(lnv_svg_tests PRIVATE ext/test_svgc.c)
        file(COPY ${_lnv_svg_files} DESTINATION "${CMAKE_CURRENT_BINARY_DIR}/svg-files")
        target_compile_definitions(lnv_svg_tests PRIVATE LNV_TEST_SVGC=1 LNV_SVG_TEST_DIR="${CMAKE_CURRENT_BINARY_DIR}/svg-files")
        # What it makes is C++, too.
        add_library(lnv_svgc_cpp STATIC)
        lnv_add_svg(lnv_svgc_cpp HEADER cpp_icons.h PREFIX cpp_ CURRENT black FILES ${_lnv_svg_files})
        set_source_files_properties("${CMAKE_CURRENT_BINARY_DIR}/lnv_svg/lnv_svgc_cpp/cpp_icons.c" PROPERTIES LANGUAGE CXX)
        target_link_libraries(lnv_svgc_cpp PRIVATE Lunivect::Render2D)
        lnv_apply_defaults(lnv_svgc_cpp)
    endif()
    lnv_apply_defaults(lnv_svg_tests)
    add_test(NAME ext.svg COMMAND lnv_svg_tests ext.svg.)
    set_tests_properties(ext.svg PROPERTIES TIMEOUT 120 LABELS "unit")
    # It reads what strangers have made: nothing in it can open a file, a connection or a program.
    find_package(Python3 COMPONENTS Interpreter)
    if(MSVC)
        get_filename_component(_lnv_link_dir "${CMAKE_LINKER}" DIRECTORY)
        find_program(LNV_SYMBOL_TOOL dumpbin HINTS "${_lnv_link_dir}")
    else()
        set(LNV_SYMBOL_TOOL "${CMAKE_NM}")
        if(CMAKE_C_COMPILER_AR MATCHES "gcc-ar")   # nm by itself sees nothing in the objects of -flto
            string(REPLACE "gcc-ar" "gcc-nm" _lnv_gcc_nm "${CMAKE_C_COMPILER_AR}")
            if(EXISTS "${_lnv_gcc_nm}")
                set(LNV_SYMBOL_TOOL "${_lnv_gcc_nm}")
            endif()
        endif()
    endif()
    if(Python3_Interpreter_FOUND AND LNV_SYMBOL_TOOL AND NOT ANDROID AND NOT IOS)
        add_test(NAME ext.svg.no_files COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/tools/checks/check_svg_symbols.py"
            --library $<TARGET_FILE:lunivect_ext_svg> --nm "${LNV_SYMBOL_TOOL}")
        set_tests_properties(ext.svg.no_files PROPERTIES TIMEOUT 60 LABELS "unit")
    endif()
endif()

if(TARGET svgc AND NOT ANDROID AND NOT IOS)
    find_package(Python3 COMPONENTS Interpreter)
    if(Python3_Interpreter_FOUND)
        add_test(NAME tools.svgc COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/ext/test_svgc.py" "$<TARGET_FILE:svgc>")
        set_tests_properties(tools.svgc PROPERTIES TIMEOUT 120 LABELS "unit")
    endif()
endif()

if(TARGET Lunivect::Inspect)
    add_executable(lnv_inspect_tests
        inspect/inspect_main.c
        inspect/test_inspect.c
        unit/lnv_test_runner.c)
    target_include_directories(lnv_inspect_tests PRIVATE unit)
    target_link_libraries(lnv_inspect_tests PRIVATE Lunivect::Inspect)
    if(ANDROID)
        target_compile_definitions(lnv_inspect_tests PRIVATE
            LNV_TEST_INSPECT_REF_PATH="${LNV_ANDROID_TEST_INSPECT_REF_PATH}"
            LNV_TEST_INSPECT_FONT_PATH="${LNV_ANDROID_TEST_INSPECT_FONT_PATH}")
    else()
        target_compile_definitions(lnv_inspect_tests PRIVATE
            LNV_TEST_INSPECT_REF_PATH="${CMAKE_CURRENT_SOURCE_DIR}/inspect/all_widgets_ref.txt"
            LNV_TEST_INSPECT_FONT_PATH="${CMAKE_SOURCE_DIR}/third_party/ibm-plex-sans/packages/plex-sans/fonts/complete/ttf/IBMPlexSans-Regular.ttf")
    endif()
    if(WIN32)
        target_compile_definitions(lnv_inspect_tests PRIVATE _CRT_SECURE_NO_WARNINGS)
    else()
        target_link_libraries(lnv_inspect_tests PRIVATE m)
    endif()
    lnv_apply_defaults(lnv_inspect_tests)
    add_test(NAME inspect.snapshot COMMAND lnv_inspect_tests inspect.)
    set_tests_properties(inspect.snapshot PROPERTIES TIMEOUT 120 LABELS "unit")
    if(ANDROID)
        set_property(TEST inspect.snapshot APPEND PROPERTY ENVIRONMENT
            "LNV_TEST_INSPECT_REF_PATH=${CMAKE_CURRENT_SOURCE_DIR}/inspect/all_widgets_ref.txt"
            "LNV_TEST_INSPECT_FONT_PATH=${CMAKE_SOURCE_DIR}/third_party/ibm-plex-sans/packages/plex-sans/fonts/complete/ttf/IBMPlexSans-Regular.ttf")
    endif()
endif()

if(TARGET Lunivect::UI)

    # Minimal module-combination test: Embed UI without Platform or App (04-modules §3, T2-APP-02).
    if(NOT ANDROID)
        add_executable(lnv_config_embed_ui configs/embed-ui/main.c)
        target_link_libraries(lnv_config_embed_ui PRIVATE Lunivect::UI)
        if(NOT WIN32)
            target_link_libraries(lnv_config_embed_ui PRIVATE m)
        endif()
        lnv_apply_defaults(lnv_config_embed_ui)
        add_test(NAME config.embed_ui COMMAND lnv_config_embed_ui)
        set_tests_properties(config.embed_ui PROPERTIES TIMEOUT 120 LABELS "unit")
    endif()
    add_test(NAME ui.popup COMMAND lnv_ui_tests ui.popup)
    set_tests_properties(ui.popup PROPERTIES TIMEOUT 60 LABELS "unit")
    add_test(NAME ui.semantics COMMAND lnv_ui_tests ui.semantics)
    set_tests_properties(ui.semantics PROPERTIES TIMEOUT 60 LABELS "unit")
    add_test(NAME ui.semantics.ex COMMAND lnv_ui_tests ui.semantics.ex)
    set_tests_properties(ui.semantics.ex PROPERTIES TIMEOUT 60 LABELS "unit")
    add_test(NAME ui.draw COMMAND lnv_ui_tests ui.draw)
    set_tests_properties(ui.draw PROPERTIES TIMEOUT 60 LABELS "unit")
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
if(TARGET SDL3::SDL3-static)
    # SDL3 builds, links and runs (events only, no display) before the platform backend uses it.
    add_executable(lnv_deps_sdl3_tests deps/test_sdl3_deps.c)
    target_link_libraries(lnv_deps_sdl3_tests PRIVATE SDL3::SDL3-static)
    lnv_apply_defaults(lnv_deps_sdl3_tests)
    add_test(NAME deps.sdl3 COMMAND lnv_deps_sdl3_tests)
    set_tests_properties(deps.sdl3 PROPERTIES TIMEOUT 60 LABELS "unit")
endif()
if(TARGET lnv_harfbuzz)
    # The text stack (T2-DEP-01) builds, links into a C program and runs before the Text module uses it.
    add_executable(lnv_deps_text_tests deps/test_text_deps.c)
    target_link_libraries(lnv_deps_text_tests PRIVATE lnv_freetype lnv_harfbuzz lnv_sheenbidi lnv_unibreak)
    lnv_apply_defaults(lnv_deps_text_tests)
    add_test(NAME deps.text COMMAND lnv_deps_text_tests)
    set_tests_properties(deps.text PROPERTIES TIMEOUT 60 LABELS "unit")
endif()
if(TARGET lnv_miniaudio)
    # The Audio third-party stack (T3-DEP-01) builds, links and runs with null device before Audio uses it.
    set(_lnv_audio_deps_srcs deps/test_audio_deps.c)
    if(TARGET lnv_signalsmith_stretch)
        list(APPEND _lnv_audio_deps_srcs deps/test_audio_deps_stretch.cpp)
    endif()
    add_executable(lnv_deps_audio_tests ${_lnv_audio_deps_srcs})
    target_link_libraries(lnv_deps_audio_tests PRIVATE lnv_miniaudio lnv_speexdsp lnv_kissfft)
    if(TARGET lnv_signalsmith_stretch)
        target_link_libraries(lnv_deps_audio_tests PRIVATE lnv_signalsmith_stretch)
        target_compile_definitions(lnv_deps_audio_tests PRIVATE LNV_DEPS_HAS_STRETCH=1)
    endif()
    if(APPLE)
        target_link_libraries(lnv_deps_audio_tests PRIVATE "-framework CoreFoundation" "-framework CoreAudio" "-framework AudioToolbox")
        if(IOS)
            set_source_files_properties(deps/test_audio_deps.c PROPERTIES COMPILE_OPTIONS "-x;objective-c")
            target_link_libraries(lnv_deps_audio_tests PRIVATE "-framework AVFoundation" "-framework Foundation" "-lobjc")
        endif()
    elseif(UNIX AND NOT ANDROID)
        find_package(Threads REQUIRED)
        target_link_libraries(lnv_deps_audio_tests PRIVATE Threads::Threads ${CMAKE_DL_LIBS} m)
    elseif(ANDROID)
        target_link_libraries(lnv_deps_audio_tests PRIVATE m)
    endif()
    lnv_apply_defaults(lnv_deps_audio_tests)
    add_test(NAME deps.audio COMMAND lnv_deps_audio_tests)
    set_tests_properties(deps.audio PROPERTIES TIMEOUT 60 LABELS "unit")
endif()
if(TARGET lnv_dr_libs)
    # The Media third-party audio codec stack (T3-DEP-01) builds, links and runs before Media uses it.
    add_executable(lnv_deps_media_tests deps/test_media_deps.c)
    target_link_libraries(lnv_deps_media_tests PRIVATE lnv_dr_libs)
    if(TARGET lnv_ogg)
        target_link_libraries(lnv_deps_media_tests PRIVATE lnv_ogg)
        target_compile_definitions(lnv_deps_media_tests PRIVATE LNV_DEPS_HAS_OGG=1)
    endif()
    if(TARGET lnv_opus_test_enc)
        target_link_libraries(lnv_deps_media_tests PRIVATE lnv_opus_test_enc)
        target_compile_definitions(lnv_deps_media_tests PRIVATE LNV_DEPS_HAS_OPUS=1)
    elseif(TARGET lnv_opus)
        target_link_libraries(lnv_deps_media_tests PRIVATE lnv_opus)
        target_compile_definitions(lnv_deps_media_tests PRIVATE LNV_DEPS_HAS_OPUS=1)
    endif()
    if(TARGET lnv_vorbis)
        target_link_libraries(lnv_deps_media_tests PRIVATE lnv_vorbis)
        target_compile_definitions(lnv_deps_media_tests PRIVATE LNV_DEPS_HAS_VORBIS=1)
    endif()
    if(NOT WIN32)
        target_link_libraries(lnv_deps_media_tests PRIVATE m)
    endif()
    lnv_apply_defaults(lnv_deps_media_tests)
    add_test(NAME deps.media COMMAND lnv_deps_media_tests)
    set_tests_properties(deps.media PROPERTIES TIMEOUT 60 LABELS "unit")
endif()

if(TARGET lnv_cgltf)
    # The 3D third-party stack (T6-DEP-01, ADR-0019, ADR-0022): cgltf v1.15 (C17 + C++17) on all
    # platforms, plus D3D12 Memory Allocator v3.3.1 (C++17 + WARP smoke) on Windows.
    add_executable(lnv_deps_3d_tests deps/test_3d_deps.c deps/test_3d_deps_cpp.cpp)
    target_link_libraries(lnv_deps_3d_tests PRIVATE Lunivect::Core lnv_cgltf)
    if(TARGET lnv_d3d12ma)
        target_link_libraries(lnv_deps_3d_tests PRIVATE lnv_d3d12ma dxgi dxguid)
        target_compile_definitions(lnv_deps_3d_tests PRIVATE LNV_DEPS_HAS_D3D12MA=1)
    endif()
    lnv_apply_defaults(lnv_deps_3d_tests)
    add_test(NAME deps.3d COMMAND lnv_deps_3d_tests)
    set_tests_properties(deps.3d PROPERTIES TIMEOUT 60 LABELS "unit")
endif()

# ---- Amalgamated distribution (T1-AMAL-01) -------------------------------------------------------
# tools/amalgamate generates the render2d profile at build time; the Core and GPU tests run against it.
if(TARGET Lunivect::GPU)
    add_subdirectory(amalgamation)
endif()

# ---- liblunivect exports exactly the public API (LNV_BUILD_SHARED, ELF/Mach-O/PE) ------------
# Every function declared LNV_API in the headers of the enabled modules is exported, and nothing
# else is: no internal function, no third-party (volk, VMA) or C++ runtime symbol. Runs on the
# build machine (also for Android builds: it reads the library with the toolchain's nm; Windows PE
# uses dumpbin or llvm-readobj per ADR-0018 §2.3).
if(LNV_BUILD_SHARED)
    file(GLOB _lnv_api_headers "${PROJECT_SOURCE_DIR}/include/lunivect/core/*.h")
    if(LNV_ENABLE_GPU)
        list(APPEND _lnv_api_headers "${PROJECT_SOURCE_DIR}/include/lunivect/gpu.h"
                                     "${PROJECT_SOURCE_DIR}/include/lunivect/backend/gpu.h")
        if(LNV_GPU_D3D11)
            list(APPEND _lnv_api_headers "${PROJECT_SOURCE_DIR}/include/lunivect/gpu_d3d11.h")
        endif()
        if(LNV_GPU_D3D12)
            list(APPEND _lnv_api_headers "${PROJECT_SOURCE_DIR}/include/lunivect/gpu_d3d12.h")
        endif()
        if(LNV_GPU_VULKAN)
            list(APPEND _lnv_api_headers "${PROJECT_SOURCE_DIR}/include/lunivect/gpu_vulkan.h")
        endif()
        if(LNV_GPU_METAL)
            list(APPEND _lnv_api_headers "${PROJECT_SOURCE_DIR}/include/lunivect/gpu_metal.h")
        endif()
        if(LNV_GPU_GLES3)
            list(APPEND _lnv_api_headers "${PROJECT_SOURCE_DIR}/include/lunivect/gpu_gles3.h")
        endif()
    endif()
    if(LNV_ENABLE_RENDER2D)
        list(APPEND _lnv_api_headers "${PROJECT_SOURCE_DIR}/include/lunivect/render2d.h"
                                     "${PROJECT_SOURCE_DIR}/include/lunivect/drawing.h"
                                     "${PROJECT_SOURCE_DIR}/include/lunivect/render2d_effects.h"
                                     "${PROJECT_SOURCE_DIR}/include/lunivect/render2d_particles.h")
    endif()
    if(LNV_ENABLE_PLATFORM)
        list(APPEND _lnv_api_headers "${PROJECT_SOURCE_DIR}/include/lunivect/platform.h"
                                     "${PROJECT_SOURCE_DIR}/include/lunivect/platform_android.h"
                                     "${PROJECT_SOURCE_DIR}/include/lunivect/media_controls.h"
                                     "${PROJECT_SOURCE_DIR}/include/lunivect/fs_watch.h"
                                     "${PROJECT_SOURCE_DIR}/include/lunivect/folders.h"
                                     "${PROJECT_SOURCE_DIR}/include/lunivect/collate.h"
                                     "${PROJECT_SOURCE_DIR}/include/lunivect/hotkeys.h")
    endif()
    if(LNV_ENABLE_IMAGE)
        list(APPEND _lnv_api_headers "${PROJECT_SOURCE_DIR}/include/lunivect/image.h")
        list(APPEND _lnv_api_headers "${PROJECT_SOURCE_DIR}/include/lunivect/image_provider.h")
    endif()
    if(LNV_ENABLE_TEXT)
        list(APPEND _lnv_api_headers "${PROJECT_SOURCE_DIR}/include/lunivect/text.h")
    endif()
    if(LNV_ENABLE_ANIMATION)
        list(APPEND _lnv_api_headers "${PROJECT_SOURCE_DIR}/include/lunivect/animation.h")
    endif()
    if(LNV_ENABLE_AUDIO)
        list(APPEND _lnv_api_headers "${PROJECT_SOURCE_DIR}/include/lunivect/audio.h")
    endif()
    if(LNV_ENABLE_MEDIA)
        list(APPEND _lnv_api_headers "${PROJECT_SOURCE_DIR}/include/lunivect/media.h")
    endif()
    if(LNV_ENABLE_RENDER2D AND LNV_ENABLE_TEXT)
        list(APPEND _lnv_api_headers "${PROJECT_SOURCE_DIR}/include/lunivect/render2d_text.h")
    endif()
    if(LNV_ENABLE_APP)
        list(APPEND _lnv_api_headers "${PROJECT_SOURCE_DIR}/include/lunivect/app.h"
                                     "${PROJECT_SOURCE_DIR}/include/lunivect/platform_ios.h")
    endif()
    if(LNV_ENABLE_UI)
        list(APPEND _lnv_api_headers "${PROJECT_SOURCE_DIR}/include/lunivect/ui.h")
        list(APPEND _lnv_api_headers "${PROJECT_SOURCE_DIR}/include/lunivect/ui_widgets.h")
        list(APPEND _lnv_api_headers "${PROJECT_SOURCE_DIR}/include/lunivect/ui_pro.h")
        list(APPEND _lnv_api_headers "${PROJECT_SOURCE_DIR}/include/lunivect/ui_workbench.h")
        list(APPEND _lnv_api_headers "${PROJECT_SOURCE_DIR}/include/lunivect/ui_custom.h")
        list(APPEND _lnv_api_headers "${PROJECT_SOURCE_DIR}/include/lunivect/ui_drag.h")
        list(APPEND _lnv_api_headers "${PROJECT_SOURCE_DIR}/include/lunivect/ui_machine.h")
        list(APPEND _lnv_api_headers "${PROJECT_SOURCE_DIR}/include/lunivect/ui_pickers.h")
    endif()
    if(LNV_ENABLE_INSPECT)
        list(APPEND _lnv_api_headers "${PROJECT_SOURCE_DIR}/include/lunivect/inspect.h")
    endif()
    if(LNV_ENABLE_LAYOUT)
        list(APPEND _lnv_api_headers "${PROJECT_SOURCE_DIR}/include/lunivect/layout.h")
    endif()
    if(LNV_ENABLE_GAME2D)
        list(APPEND _lnv_api_headers "${PROJECT_SOURCE_DIR}/include/lunivect/game2d.h")
    endif()
    if(LNV_ENABLE_RENDER3D)
        list(APPEND _lnv_api_headers "${PROJECT_SOURCE_DIR}/include/lunivect/render3d.h")
    endif()
    if(LNV_ENABLE_SCENE3D)
        list(APPEND _lnv_api_headers "${PROJECT_SOURCE_DIR}/include/lunivect/scene3d.h")
    endif()
    if(LNV_ENABLE_MODEL_IMPORT)
        list(APPEND _lnv_api_headers "${PROJECT_SOURCE_DIR}/include/lunivect/ext/model_import.h")
    endif()
    if(LNV_ENABLE_VIEWPORT3D)
        list(APPEND _lnv_api_headers "${PROJECT_SOURCE_DIR}/include/lunivect/ext/viewport3d.h")
    endif()
    if(LNV_ENABLE_SVG)
        list(APPEND _lnv_api_headers "${PROJECT_SOURCE_DIR}/include/lunivect/ext/svg.h")
    endif()
    list(JOIN _lnv_api_headers "|" _lnv_api_headers_arg)
    if(WIN32)
        find_program(_lnv_dumpbin NAMES dumpbin)
        find_program(_lnv_llvm_readobj NAMES llvm-readobj)
        if(_lnv_dumpbin)
            add_test(NAME shared.exports COMMAND ${CMAKE_COMMAND} "-DTOOL_KIND=dumpbin" "-DTOOL=${_lnv_dumpbin}"
                     "-DLIB=$<TARGET_FILE:lunivect>" "-DHEADERS=${_lnv_api_headers_arg}"
                     -P "${CMAKE_CURRENT_SOURCE_DIR}/shared/check_exports.cmake")
            set_tests_properties(shared.exports PROPERTIES TIMEOUT 60 LABELS "unit")
        elseif(_lnv_llvm_readobj)
            add_test(NAME shared.exports COMMAND ${CMAKE_COMMAND} "-DTOOL_KIND=llvm-readobj" "-DTOOL=${_lnv_llvm_readobj}"
                     "-DLIB=$<TARGET_FILE:lunivect>" "-DHEADERS=${_lnv_api_headers_arg}"
                     -P "${CMAKE_CURRENT_SOURCE_DIR}/shared/check_exports.cmake")
            set_tests_properties(shared.exports PROPERTIES TIMEOUT 60 LABELS "unit")
        else()
            message(WARNING "Neither dumpbin nor llvm-readobj was found: the shared.exports test is not created.")
        endif()
    elseif(CMAKE_NM)
        add_test(NAME shared.exports COMMAND ${CMAKE_COMMAND} "-DNM=${CMAKE_NM}" "-DLIB=$<TARGET_FILE:lunivect>"
                 "-DHEADERS=${_lnv_api_headers_arg}" -P "${CMAKE_CURRENT_SOURCE_DIR}/shared/check_exports.cmake")
        set_tests_properties(shared.exports PROPERTIES TIMEOUT 60 LABELS "unit")
    else()
        message(WARNING "CMAKE_NM is not set: the shared.exports test is not created.")
    endif()
endif()

# ---- Fuzz targets ---------------------------------------------------------------------
# Each target links the module it exercises (LNV_FUZZ_LIB_<target>).
set(LNV_FUZZ_TARGETS utf8 parse_f64 path path_ops lnvpak settings_json json_read json_write file_path url mime date_text drop_uri_list)
set(LNV_FUZZ_LIB_utf8 Lunivect::Core)
set(LNV_FUZZ_LIB_parse_f64 Lunivect::Core)
set(LNV_FUZZ_LIB_path Lunivect::Core)
set(LNV_FUZZ_LIB_path_ops Lunivect::Core)
set(LNV_FUZZ_LIB_file_path Lunivect::Core)
set(LNV_FUZZ_LIB_url Lunivect::Core)
set(LNV_FUZZ_LIB_mime Lunivect::Core)
set(LNV_FUZZ_LIB_date_text Lunivect::Core)
set(LNV_FUZZ_LIB_settings_json Lunivect::Core)
set(LNV_FUZZ_LIB_json_read Lunivect::Core)      # T5-PAR-03
set(LNV_FUZZ_LIB_json_write Lunivect::Core)
set(LNV_FUZZ_LIB_lnvpak Lunivect::Core)
set(LNV_FUZZ_LIB_drop_uri_list Lunivect::Core)   # T5-REF-01 (RFC-0040)
if(TARGET Lunivect::Image)
    list(APPEND LNV_FUZZ_TARGETS image_png image_jpeg image_gif image_webp image_apng)   # T1-IMG-01, T6-FX-11
    set(LNV_FUZZ_LIB_image_png Lunivect::Image)
    set(LNV_FUZZ_LIB_image_jpeg Lunivect::Image)
    set(LNV_FUZZ_LIB_image_gif Lunivect::Image)
    set(LNV_FUZZ_LIB_image_webp Lunivect::Image)
    set(LNV_FUZZ_LIB_image_apng Lunivect::Image)
    list(APPEND LNV_FUZZ_TARGETS image_color icc)   # T6-REF-01 (RFC-0055)
    set(LNV_FUZZ_LIB_image_color Lunivect::Image)
    set(LNV_FUZZ_LIB_icc Lunivect::Image)
endif()
if(TARGET Lunivect::Platform)
    list(APPEND LNV_FUZZ_TARGETS clipboard_bmp locale_tag date_style dbus_reply single_instance_ipc fs_watch_queue user_dirs collate)  # T5-PLAT-01 / RFC-0032 / RFC-0035 / RFC-0039 / RFC-0041 / RFC-0042 / TR-SEC-01
    list(APPEND LNV_FUZZ_TARGETS clip_html drop_hdrop xdnd_messages)   # T5-REF-01 (RFC-0040)
    set(LNV_FUZZ_LIB_clip_html Lunivect::Platform)
    set(LNV_FUZZ_LIB_drop_hdrop Lunivect::Platform)
    set(LNV_FUZZ_LIB_xdnd_messages Lunivect::Platform)
    set(LNV_FUZZ_LIB_clipboard_bmp Lunivect::Platform)
    set(LNV_FUZZ_LIB_locale_tag Lunivect::Platform)
    set(LNV_FUZZ_LIB_date_style Lunivect::Platform)
    set(LNV_FUZZ_LIB_dbus_reply Lunivect::Platform)
    set(LNV_FUZZ_LIB_single_instance_ipc Lunivect::Platform)
    set(LNV_FUZZ_LIB_fs_watch_queue Lunivect::Platform)
    set(LNV_FUZZ_LIB_user_dirs Lunivect::Platform)
    set(LNV_FUZZ_LIB_collate Lunivect::Platform)
endif()
if(TARGET Lunivect::GPU)
    list(APPEND LNV_FUZZ_TARGETS pipeline_cache)   # RFC-0060
    set(LNV_FUZZ_LIB_pipeline_cache Lunivect::GPU)
endif()
if(TARGET Lunivect::Render2D)
    list(APPEND LNV_FUZZ_TARGETS r2d_path cube_lut particle_homes drawing) # T2-R2D-02, T6-FX-03b, T6-FX-08, T6-PAR-11
    set(LNV_FUZZ_LIB_drawing Lunivect::Core)   # with a canvas of its own
    set(LNV_FUZZ_LIB_r2d_path Lunivect::Render2D)
    set(LNV_FUZZ_LIB_cube_lut Lunivect::Render2D)
    set(LNV_FUZZ_LIB_particle_homes Lunivect::Render2D)
endif()
if(TARGET Lunivect::Ext::Svg)
    list(APPEND LNV_FUZZ_TARGETS svg)                                       # T6-PAR-11
    set(LNV_FUZZ_LIB_svg Lunivect::Ext::Svg)
endif()
if(TARGET Lunivect::Text)
    list(APPEND LNV_FUZZ_TARGETS font text_layout android_fonts_xml)       # T2-TEXT-01, T7-AND-01
    set(LNV_FUZZ_LIB_font Lunivect::Text)
    set(LNV_FUZZ_LIB_text_layout Lunivect::Text)
    set(LNV_FUZZ_LIB_android_fonts_xml Lunivect::Text lnv_harfbuzz)
endif()
if(TARGET Lunivect::UI)
    list(APPEND LNV_FUZZ_TARGETS text_field text_area dock_layout keymap_json machine)   # T2-UI-02, T5-UI-05, T5-UI-07, T5-WB-01, T6-PAR-10
    list(APPEND LNV_FUZZ_TARGETS drop_types ui_drop_input)   # T5-REF-01 (RFC-0040)
    set(LNV_FUZZ_LIB_drop_types Lunivect::UI)
    set(LNV_FUZZ_LIB_ui_drop_input Lunivect::UI)
    set(LNV_FUZZ_LIB_text_field Lunivect::UI)
    set(LNV_FUZZ_LIB_text_area Lunivect::UI)
    set(LNV_FUZZ_LIB_dock_layout Lunivect::UI)
    set(LNV_FUZZ_LIB_keymap_json Lunivect::UI)
    set(LNV_FUZZ_LIB_machine Lunivect::UI)
endif()
if(TARGET Lunivect::Media)
    # T3-MED-01 (ADR-0015 §3, RFC-0013) + T4-MED-02 (ADR-0008, RFC-0019): audio, metadata & video container fuzzers.
    foreach(_mft media_wav media_flac media_mp3 media_ogg_opus media_ogg_vorbis
                 media_meta_id3 media_meta_flac media_meta_ogg media_meta_mp4
                 media_video_container media_subtitle)
        list(APPEND LNV_FUZZ_TARGETS ${_mft})
        set(LNV_FUZZ_LIB_${_mft} Lunivect::Media)
    endforeach()
endif()
if(TARGET Lunivect::LayoutSyntax)
    list(APPEND LNV_FUZZ_TARGETS layout_syntax layout_bind layout_sema_inc)  # T3-LAY-01, T3-LAY-02, T4-LSP-01
    set(LNV_FUZZ_LIB_layout_syntax Lunivect::LayoutSyntax)
    set(LNV_FUZZ_LIB_layout_bind Lunivect::LayoutSyntax)
    set(LNV_FUZZ_LIB_layout_sema_inc Lunivect::LayoutSyntax)
endif()
if(TARGET lnvl_widgets_json)
    list(APPEND LNV_FUZZ_TARGETS widgets_json)               # T5-UI-12 (RFC-0043 §9.4)
    set(LNV_FUZZ_LIB_widgets_json lnvl_widgets_json)
endif()
if(TARGET lnvl_ls_core)
    list(APPEND LNV_FUZZ_TARGETS lnvl_lsp)                   # T4-LSP-01
    set(LNV_FUZZ_LIB_lnvl_lsp lnvl_ls_core)
endif()
if(TARGET Lunivect::Layout)
    list(APPEND LNV_FUZZ_TARGETS layout_binary)              # T3-LAY-03
    set(LNV_FUZZ_LIB_layout_binary Lunivect::Layout)
endif()
if(TARGET lunivect_rhythm_core)
    list(APPEND LNV_FUZZ_TARGETS rhythm_chart)               # T4-VAL-02
    set(LNV_FUZZ_LIB_rhythm_chart lunivect_rhythm_core)
endif()
if(TARGET lunivect_player_demo_core)
    list(APPEND LNV_FUZZ_TARGETS osu_parser)                 # T4-VAL-03
    set(LNV_FUZZ_LIB_osu_parser lunivect_player_demo_core)
endif()
if(TARGET Lunivect::Ext::ModelImport)
    list(APPEND LNV_FUZZ_TARGETS gltf obj)                   # T6-S3D-01
    set(LNV_FUZZ_LIB_gltf Lunivect::Ext::ModelImport)
    set(LNV_FUZZ_LIB_obj Lunivect::Ext::ModelImport)
endif()

# ---- Gallery v1 offscreen page Goldens & 10-window stress test (T2-GAL-01) -----------------
if(TARGET lunivect_gallery_ui AND (LNV_GPU_D3D11 OR LNV_GPU_VULKAN OR LNV_GPU_METAL) AND NOT ANDROID AND NOT IOS)
    add_executable(lnv_gallery_tests
        apps/test_gallery.c
        "${PROJECT_SOURCE_DIR}/src/app/a11y_tree.c"
        "${PROJECT_SOURCE_DIR}/src/app/a11y_name.c"
        golden/golden.c
        unit/lnv_test_runner.c)
    target_include_directories(lnv_gallery_tests PRIVATE unit golden)
    target_link_libraries(lnv_gallery_tests PRIVATE lunivect_gallery_ui)
    target_compile_definitions(lnv_gallery_tests PRIVATE
        _CRT_SECURE_NO_WARNINGS
        LNV_GOLDEN_REF_DIR="${CMAKE_CURRENT_SOURCE_DIR}/golden/ref"
        LNV_GOLDEN_OUT_DIR="${CMAKE_BINARY_DIR}/golden-out"
        LNV_GOLDEN_FONT_PATH="${CMAKE_SOURCE_DIR}/third_party/ibm-plex-sans/packages/plex-sans/fonts/complete/ttf/IBMPlexSans-Regular.ttf")
    if(NOT WIN32)
        target_link_libraries(lnv_gallery_tests PRIVATE m)
    endif()
    foreach(_gbackend d3d11 vulkan metal)
        string(TOUPPER ${_gbackend} _gupper)
        if(LNV_GPU_${_gupper})
            target_compile_definitions(lnv_gallery_tests PRIVATE LNV_GOLDEN_${_gupper}=1)
            add_test(NAME app.gallery.golden.${_gbackend} COMMAND lnv_gallery_tests app.gallery.golden.${_gbackend})
            set_tests_properties(app.gallery.golden.${_gbackend} PROPERTIES TIMEOUT 300 LABELS "golden")
        endif()
    endforeach()
    add_test(NAME app.gallery.system_fonts_smoke COMMAND lnv_gallery_tests app.gallery.system_fonts_smoke)
    set_tests_properties(app.gallery.system_fonts_smoke PROPERTIES TIMEOUT 120 LABELS "unit")
    add_test(NAME app.gallery.pro_widgets_sort_and_property_edit
             COMMAND lnv_gallery_tests app.gallery.pro_widgets_sort_and_property_edit)
    set_tests_properties(app.gallery.pro_widgets_sort_and_property_edit PROPERTIES TIMEOUT 120 LABELS "unit")
    add_test(NAME app.gallery.pro_widgets_hidpi_keyboard_focus_and_interaction
             COMMAND lnv_gallery_tests app.gallery.pro_widgets_hidpi_keyboard_focus_and_interaction)
    set_tests_properties(app.gallery.pro_widgets_hidpi_keyboard_focus_and_interaction PROPERTIES TIMEOUT 120 LABELS "unit")
    add_test(NAME app.gallery.pro_widgets_rtl_text_alignment
             COMMAND lnv_gallery_tests app.gallery.pro_widgets_rtl_text_alignment)
    set_tests_properties(app.gallery.pro_widgets_rtl_text_alignment PROPERTIES TIMEOUT 120 LABELS "golden")
    add_test(NAME app.gallery.header_nav_and_accent_polish
             COMMAND lnv_gallery_tests app.gallery.header_nav_and_accent_polish)
    set_tests_properties(app.gallery.header_nav_and_accent_polish PROPERTIES TIMEOUT 120 LABELS "unit")
    add_test(NAME app.gallery.workbench_page
             COMMAND lnv_gallery_tests app.gallery.workbench_page)
    set_tests_properties(app.gallery.workbench_page PROPERTIES TIMEOUT 120 LABELS "unit")
    add_test(NAME app.gallery.all_is_heard COMMAND lnv_gallery_tests app.gallery.all_is_heard)
    set_tests_properties(app.gallery.all_is_heard PROPERTIES TIMEOUT 120 LABELS "unit")
    add_test(NAME app.gallery.motion_page_smoke
             COMMAND lnv_gallery_tests app.gallery.motion_page_smoke)
    set_tests_properties(app.gallery.motion_page_smoke PROPERTIES TIMEOUT 120 LABELS "unit")
    add_test(NAME app.gallery.motion_machines COMMAND lnv_gallery_tests app.gallery.motion_machines)
    set_tests_properties(app.gallery.motion_machines PROPERTIES TIMEOUT 120 LABELS "unit")
    add_test(NAME app.gallery.color_page COMMAND lnv_gallery_tests app.gallery.color_page)
    set_tests_properties(app.gallery.color_page PROPERTIES TIMEOUT 120 LABELS "unit")
    add_test(NAME app.gallery.svg_page COMMAND lnv_gallery_tests app.gallery.svg_page)
    set_tests_properties(app.gallery.svg_page PROPERTIES TIMEOUT 120 LABELS "unit")
    add_test(NAME app.gallery.3d_page COMMAND lnv_gallery_tests app.gallery.3d_page)
    set_tests_properties(app.gallery.3d_page PROPERTIES TIMEOUT 120 LABELS "unit")
    if(TARGET Lunivect::App AND TARGET SDL3::SDL3-static)
        target_link_libraries(lnv_gallery_tests PRIVATE Lunivect::App)
        target_compile_definitions(lnv_gallery_tests PRIVATE LNV_GALLERY_HAS_APP=1)
        add_test(NAME app.gallery.multi_window_10 COMMAND lnv_gallery_tests app.gallery.multi_window_10)
        set_tests_properties(app.gallery.multi_window_10 PROPERTIES TIMEOUT 180 LABELS "conformance")
    endif()
    lnv_apply_defaults(lnv_gallery_tests)
endif()

# ---- Player Demo headless functional & offscreen Golden tests (T3-VAL-01) ------------------
if(TARGET lunivect_player_demo_core AND (LNV_GPU_D3D11 OR LNV_GPU_VULKAN OR LNV_GPU_METAL) AND NOT ANDROID AND NOT IOS)
    add_executable(lnv_player_demo_tests
        apps/test_player_demo.c
        golden/golden.c
        unit/lnv_test_runner.c)
    target_include_directories(lnv_player_demo_tests PRIVATE unit golden)
    target_link_libraries(lnv_player_demo_tests PRIVATE lunivect_player_demo_core)
    target_compile_definitions(lnv_player_demo_tests PRIVATE
        _CRT_SECURE_NO_WARNINGS
        LNV_GOLDEN_REF_DIR="${CMAKE_CURRENT_SOURCE_DIR}/golden/ref"
        LNV_GOLDEN_OUT_DIR="${CMAKE_BINARY_DIR}/golden-out"
        LNV_GOLDEN_FONT_PATH="${CMAKE_SOURCE_DIR}/third_party/ibm-plex-sans/packages/plex-sans/fonts/complete/ttf/IBMPlexSans-Regular.ttf"
        LNV_MEDIA_FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/media/fixtures")
    if(NOT WIN32)
        target_link_libraries(lnv_player_demo_tests PRIVATE m)
    endif()
    add_test(NAME app.player_demo.functional COMMAND lnv_player_demo_tests app.player_demo.functional)
    set_tests_properties(app.player_demo.functional PROPERTIES TIMEOUT 180 LABELS "unit")
    add_test(NAME app.player_demo.opus_bg_storyboard_osu COMMAND lnv_player_demo_tests app.player_demo.opus_bg_storyboard_osu)
    set_tests_properties(app.player_demo.opus_bg_storyboard_osu PROPERTIES TIMEOUT 180 LABELS "unit")
    add_test(NAME app.player_demo.input_files COMMAND lnv_player_demo_tests
        app.player_demo.osu_audit_regressions
        app.player_demo.locale_numeric_osu)
    set_tests_properties(app.player_demo.input_files PROPERTIES TIMEOUT 60 LABELS "unit")
    add_test(NAME app.player_demo.endurance_short COMMAND lnv_player_demo_tests app.player_demo.endurance_short)
    set_tests_properties(app.player_demo.endurance_short PROPERTIES TIMEOUT 240 LABELS "unit")
    foreach(_pbackend d3d11 vulkan metal)
        string(TOUPPER ${_pbackend} _pupper)
        if(LNV_GPU_${_pupper})
            target_compile_definitions(lnv_player_demo_tests PRIVATE LNV_GOLDEN_${_pupper}=1)
            add_test(NAME app.player_demo.golden.${_pbackend} COMMAND lnv_player_demo_tests app.player_demo.golden.${_pbackend})
            set_tests_properties(app.player_demo.golden.${_pbackend} PROPERTIES TIMEOUT 300 LABELS "golden")
        endif()
    endforeach()
    lnv_apply_defaults(lnv_player_demo_tests)
endif()

# ---- Lunivect Rhythm validation app tests & Goldens (T4-VAL-02) -----------------------------
if(TARGET lunivect_rhythm_core AND TARGET Lunivect::Platform AND NOT ANDROID AND NOT IOS)
    add_executable(lnv_rhythm_tests
        apps/test_rhythm.c
        golden/golden.c
        unit/lnv_test_runner.c)
    target_include_directories(lnv_rhythm_tests PRIVATE unit golden)
    target_link_libraries(lnv_rhythm_tests PRIVATE lunivect_rhythm_core Lunivect::Platform)
    target_compile_definitions(lnv_rhythm_tests PRIVATE
        _CRT_SECURE_NO_WARNINGS
        LNV_GOLDEN_REF_DIR="${CMAKE_CURRENT_SOURCE_DIR}/golden/ref"
        LNV_GOLDEN_OUT_DIR="${CMAKE_BINARY_DIR}/golden-out"
        LNV_GOLDEN_FONT_PATH="${CMAKE_SOURCE_DIR}/third_party/ibm-plex-sans/packages/plex-sans/fonts/complete/ttf/IBMPlexSans-Regular.ttf")
    if(NOT WIN32)
        target_link_libraries(lnv_rhythm_tests PRIVATE m)
    endif()
    add_test(NAME app.rhythm.functional COMMAND lnv_rhythm_tests
        app.rhythm.refresh_rate_position_invariance
        app.rhythm.offline_timestamp_judgment_p99
        app.rhythm.autoplay_and_zero_underruns
        app.rhythm.calibration_and_editor_roundtrip
        app.rhythm.failed_chart_load_keeps_session_consistent)
    set_tests_properties(app.rhythm.functional PROPERTIES TIMEOUT 180 LABELS "unit")
    add_test(NAME app.rhythm.input_files COMMAND lnv_rhythm_tests
        app.rhythm.parser_and_math_audit_regressions
        app.rhythm.locale_numeric_chart_roundtrip)
    set_tests_properties(app.rhythm.input_files PROPERTIES TIMEOUT 60 LABELS "unit")
    foreach(_rbackend d3d11 vulkan metal)
        string(TOUPPER ${_rbackend} _rupper)
        if(LNV_GPU_${_rupper})
            target_compile_definitions(lnv_rhythm_tests PRIVATE LNV_GOLDEN_${_rupper}=1)
            add_test(NAME app.rhythm.golden.${_rbackend} COMMAND lnv_rhythm_tests app.rhythm.golden.${_rbackend})
            set_tests_properties(app.rhythm.golden.${_rbackend} PROPERTIES TIMEOUT 300 LABELS "golden")
        endif()
    endforeach()
    lnv_apply_defaults(lnv_rhythm_tests)
endif()

# ---- Compile & link every C example and layoutc-check every .lnvl pattern in SKILL.md (T2-AI-01, T3-AI-02) --
if(TARGET Lunivect::App AND TARGET Lunivect::Layout AND TARGET Lunivect::Audio AND NOT ANDROID AND NOT IOS AND EXISTS "${PROJECT_SOURCE_DIR}/SKILL.md")
    find_package(Python3 COMPONENTS Interpreter)
    if(Python3_Interpreter_FOUND)
        set(_lnv_skill_dir "${CMAKE_CURRENT_BINARY_DIR}/skill_examples")
        set(_lnv_skill_lnvl_dir "${CMAKE_CURRENT_BINARY_DIR}/skill_lnvl")
        execute_process(
            COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/tools/metagen/extract_skill_examples.py"
                    --skill "${PROJECT_SOURCE_DIR}/SKILL.md" --out "${_lnv_skill_dir}" --out-lnvl "${_lnv_skill_lnvl_dir}"
            RESULT_VARIABLE _lnv_skill_rc)
        if(NOT _lnv_skill_rc EQUAL 0)
            message(FATAL_ERROR "Failed to extract C/.lnvl examples from SKILL.md")
        endif()
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${PROJECT_SOURCE_DIR}/SKILL.md")
        file(GLOB _lnv_skill_sources "${_lnv_skill_dir}/skill_ex_*.c")
        add_executable(lnv_skill_examples ${_lnv_skill_sources} "${_lnv_skill_dir}/skill_examples_main.c")
        target_link_libraries(lnv_skill_examples PRIVATE Lunivect::App)
        if(TARGET Lunivect::Layout)
            target_link_libraries(lnv_skill_examples PRIVATE Lunivect::Layout)
        endif()
        if(TARGET Lunivect::Audio)
            target_link_libraries(lnv_skill_examples PRIVATE Lunivect::Audio)
        endif()
        if(TARGET Lunivect::Media)
            target_link_libraries(lnv_skill_examples PRIVATE Lunivect::Media)
        endif()
        if(WIN32)
            target_compile_definitions(lnv_skill_examples PRIVATE _CRT_SECURE_NO_WARNINGS)
        else()
            target_link_libraries(lnv_skill_examples PRIVATE m)
        endif()
        lnv_apply_defaults(lnv_skill_examples)
        add_test(NAME doc.skill.examples COMMAND lnv_skill_examples)
        set_tests_properties(doc.skill.examples PROPERTIES TIMEOUT 30 LABELS "unit")
        if(TARGET layoutc)
            add_test(NAME doc.skill.lnvl
                COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/tools/metagen/extract_skill_examples.py"
                        --skill "${PROJECT_SOURCE_DIR}/SKILL.md"
                        --out-lnvl "${_lnv_skill_lnvl_dir}"
                        --check-lnvl "$<TARGET_FILE:layoutc>")
            set_tests_properties(doc.skill.lnvl PROPERTIES TIMEOUT 60 LABELS "unit")
        endif()
    endif()
endif()

# ---- Soak test (T7-COMPAT-01): minutes to hours, started by weekly.yml or by hand; only its judgement is a default test ----
if(TARGET Lunivect::App AND TARGET Lunivect::Audio AND TARGET Lunivect::Image AND NOT ANDROID AND NOT IOS)
    add_executable(lnv_soak soak/soak_main.c soak/soak_judge.c soak/soak_process.c)
    target_link_libraries(lnv_soak PRIVATE Lunivect::App Lunivect::Audio Lunivect::Image)
    target_compile_definitions(lnv_soak PRIVATE
        LNV_SOAK_PICTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/image/data" LNV_SOAK_PICTURE="rgba16.png")
    if(WIN32)
        target_compile_definitions(lnv_soak PRIVATE _CRT_SECURE_NO_WARNINGS COBJMACROS)
        target_include_directories(lnv_soak PRIVATE "${PROJECT_SOURCE_DIR}/benchmarks/common")   # bench_vram_win.h
        target_link_libraries(lnv_soak PRIVATE dxgi dxguid user32)
    elseif(NOT APPLE)
        target_link_libraries(lnv_soak PRIVATE m)
    endif()
    lnv_apply_defaults(lnv_soak)
    add_test(NAME soak.judge COMMAND lnv_soak --test-judge)
    set_tests_properties(soak.judge PROPERTIES TIMEOUT 60 LABELS "unit")
endif()

# ---- Compile-only check (C17 + C++17) of every ```c snippet in docs/guides/*.md (T4S-DOC-01) --
if(TARGET Lunivect::App AND TARGET Lunivect::Layout AND TARGET Lunivect::Audio AND NOT ANDROID AND NOT IOS
   AND EXISTS "${PROJECT_SOURCE_DIR}/docs/guides")
    find_package(Python3 COMPONENTS Interpreter)
    if(Python3_Interpreter_FOUND)
        set(_lnv_guides_dir "${CMAKE_CURRENT_BINARY_DIR}/guide_examples")
        file(GLOB _lnv_guide_mds "${PROJECT_SOURCE_DIR}/docs/guides/*.md")
        execute_process(
            COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/tools/docs/extract_guide_examples.py"
                    --guides-dir "${PROJECT_SOURCE_DIR}/docs/guides" --out "${_lnv_guides_dir}"
            RESULT_VARIABLE _lnv_guides_rc)
        if(NOT _lnv_guides_rc EQUAL 0)
            message(FATAL_ERROR "Failed to extract C snippets from docs/guides/")
        endif()
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
            "${PROJECT_SOURCE_DIR}/tools/docs/extract_guide_examples.py" ${_lnv_guide_mds})

        add_library(lnv_guide_examples_c OBJECT "${_lnv_guides_dir}/guide_examples.c")
        add_library(lnv_guide_examples_cpp OBJECT "${_lnv_guides_dir}/guide_examples.cpp")
        foreach(_gt lnv_guide_examples_c lnv_guide_examples_cpp)
            target_link_libraries(${_gt} PRIVATE Lunivect::App Lunivect::Layout Lunivect::Audio)
            target_include_directories(${_gt} PRIVATE "${PROJECT_SOURCE_DIR}/examples/widget-test-host") # host.h, in 07
            if(WIN32)
                target_compile_definitions(${_gt} PRIVATE _CRT_SECURE_NO_WARNINGS)
            endif()
            lnv_apply_defaults(${_gt})
            # icons.h and pictures.h of guide 03, 3.21
            file(GLOB _lnv_guide_icons "${PROJECT_SOURCE_DIR}/apps/gallery/svg/icons/*.svg")
            lnv_add_svg(${_gt} HEADER icons.h PREFIX app_icon_ FILES ${_lnv_guide_icons})
            lnv_add_svg(${_gt} HEADER pictures.h PREFIX app_picture_ FILES "${PROJECT_SOURCE_DIR}/apps/gallery/svg/landscape.svg")
        endforeach()

        if(TARGET Lunivect::Image)
            set(_lnv_guide_run_files
                01-getting-started.md 02-render2d-and-text.md 05-audio-and-clocks.md
                06-embedding.md 07-custom-widgets.md 18-troubleshooting.md)
            execute_process(
                COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/tools/docs/extract_guide_examples.py"
                        --guides-dir "${PROJECT_SOURCE_DIR}/docs/guides"
                        --files ${_lnv_guide_run_files}
                        --out-c "${_lnv_guides_dir}/guide_run_snippets.c"
                RESULT_VARIABLE _lnv_guides_run_rc)
            if(NOT _lnv_guides_run_rc EQUAL 0)
                message(FATAL_ERROR "Failed to extract runnable C snippets from docs/guides/")
            endif()
            add_executable(lnv_guide_examples_run
                "${CMAKE_CURRENT_SOURCE_DIR}/doc/test_guide_examples_run.c"
                "${PROJECT_SOURCE_DIR}/examples/widget-test-host/host.c")
            target_link_libraries(lnv_guide_examples_run PRIVATE
                Lunivect::App Lunivect::Layout Lunivect::Audio Lunivect::Image)
            target_include_directories(lnv_guide_examples_run PRIVATE
                "${_lnv_guides_dir}"
                "${PROJECT_SOURCE_DIR}/examples/widget-test-host")
            if(WIN32)
                target_compile_definitions(lnv_guide_examples_run PRIVATE _CRT_SECURE_NO_WARNINGS)
            else()
                target_link_libraries(lnv_guide_examples_run PRIVATE m)
            endif()
            lnv_apply_defaults(lnv_guide_examples_run)
            add_test(NAME doc.guides.run COMMAND lnv_guide_examples_run)
            set_tests_properties(doc.guides.run PROPERTIES TIMEOUT 60 LABELS "unit")
        endif()

        if(EXISTS "${PROJECT_SOURCE_DIR}/tools/docs/check_guides.py")
            add_test(NAME doc.guides.commands
                COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/tools/docs/check_guides.py"
                        --root "${PROJECT_SOURCE_DIR}")
            set_tests_properties(doc.guides.commands PROPERTIES TIMEOUT 30 LABELS "unit")
        endif()
    endif()
endif()

# ---- AI Evaluation Suite headless verifier & self-test (T3-AI-02) ---------------------------
if(TARGET Lunivect::Layout AND TARGET layoutc AND NOT ANDROID AND EXISTS "${PROJECT_SOURCE_DIR}/tools/ai-eval/eval_harness.c")
    find_package(Python3 COMPONENTS Interpreter)
    if(Python3_Interpreter_FOUND)
        add_executable(lnv_ai_eval_harness "${PROJECT_SOURCE_DIR}/tools/ai-eval/eval_harness.c")
        target_link_libraries(lnv_ai_eval_harness PRIVATE Lunivect::Layout)
        if(TARGET Lunivect::Audio)
            target_link_libraries(lnv_ai_eval_harness PRIVATE Lunivect::Audio)
            target_compile_definitions(lnv_ai_eval_harness PRIVATE LNV_HAS_AUDIO=1)
        endif()
        if(TARGET Lunivect::Media)
            target_link_libraries(lnv_ai_eval_harness PRIVATE Lunivect::Media)
            target_compile_definitions(lnv_ai_eval_harness PRIVATE LNV_HAS_MEDIA=1)
        endif()
        if(WIN32)
            target_compile_definitions(lnv_ai_eval_harness PRIVATE _CRT_SECURE_NO_WARNINGS)
        else()
            target_link_libraries(lnv_ai_eval_harness PRIVATE m)
        endif()
        lnv_apply_defaults(lnv_ai_eval_harness)
        add_test(NAME ai_eval.self_test
            COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/tools/ai-eval/run_eval.py"
                    --self-test
                    --layoutc "$<TARGET_FILE:layoutc>"
                    --harness "$<TARGET_FILE:lnv_ai_eval_harness>"
                    --cc "${CMAKE_C_COMPILER}"
                    --include "${PROJECT_SOURCE_DIR}/include")
        set_tests_properties(ai_eval.self_test PROPERTIES TIMEOUT 180 LABELS "unit")
    endif()
endif()

# ---- Reproducible SDK release packager self-test (T4S-SDK-01, ADR-0018 §4.2-4.3) ------------
if(NOT ANDROID AND NOT IOS AND EXISTS "${PROJECT_SOURCE_DIR}/tools/sdk/test_package_sdk.py")
    find_package(Python3 COMPONENTS Interpreter)
    if(Python3_Interpreter_FOUND)
        add_test(NAME sdk.package.self_test
            COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/tools/sdk/test_package_sdk.py")
        set_tests_properties(sdk.package.self_test PROPERTIES TIMEOUT 60 LABELS "unit")
        if(EXISTS "${PROJECT_SOURCE_DIR}/tools/sdk/test_compare_repro.py")
            add_test(NAME sdk.compare_repro.self_test
                COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/tools/sdk/test_compare_repro.py")
            set_tests_properties(sdk.compare_repro.self_test PROPERTIES TIMEOUT 60 LABELS "unit")
        endif()
        if(EXISTS "${PROJECT_SOURCE_DIR}/tools/sdk/test_check_release_tag.py")
            add_test(NAME sdk.check_release_tag.self_test
                COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/tools/sdk/test_check_release_tag.py")
            set_tests_properties(sdk.check_release_tag.self_test PROPERTIES TIMEOUT 60 LABELS "unit")
        endif()
    endif()
endif()
foreach(t ${LNV_FUZZ_TARGETS})
    # Corpus replay (all compilers): regression test over the checked-in seed corpus.
    add_executable(lnv_fuzz_${t}_replay fuzz/fuzz_${t}.c fuzz/replay_main.c)
    target_link_libraries(lnv_fuzz_${t}_replay PRIVATE ${LNV_FUZZ_LIB_${t}})
    if(t STREQUAL "r2d_path" OR t STREQUAL "drawing")
        target_include_directories(lnv_fuzz_${t}_replay PRIVATE "${CMAKE_SOURCE_DIR}/src/render2d")
    elseif(t STREQUAL "locale_tag" OR t STREQUAL "date_style" OR t STREQUAL "single_instance_ipc" OR t STREQUAL "user_dirs" OR t STREQUAL "collate")
        target_include_directories(lnv_fuzz_${t}_replay PRIVATE "${CMAKE_SOURCE_DIR}/src/platform")
    elseif(t STREQUAL "dbus_reply")
        target_include_directories(lnv_fuzz_${t}_replay PRIVATE "${CMAKE_SOURCE_DIR}/src/platform")
        if(UNIX AND NOT APPLE AND NOT ANDROID AND NOT TARGET SDL3::SDL3-static)
            target_sources(lnv_fuzz_${t}_replay PRIVATE
                "${CMAKE_SOURCE_DIR}/src/platform/dbus_linux_internal.c"
                "${CMAKE_SOURCE_DIR}/src/platform/system_prefs_linux.c"
                "${CMAKE_SOURCE_DIR}/src/platform/media_controls_linux.c")
        endif()
    elseif(t STREQUAL "fs_watch_queue")
        target_include_directories(lnv_fuzz_${t}_replay PRIVATE "${CMAKE_SOURCE_DIR}/src/platform" platform)
    elseif(t STREQUAL "android_fonts_xml")
        target_include_directories(lnv_fuzz_${t}_replay PRIVATE "${CMAKE_SOURCE_DIR}/src/text")
    elseif(t STREQUAL "file_path")
        target_sources(lnv_fuzz_${t}_replay PRIVATE unit/file_path_rules_windows.c unit/file_path_rules_posix.c)
    elseif(t STREQUAL "url")
        target_sources(lnv_fuzz_${t}_replay PRIVATE unit/file_path_rules_windows.c unit/file_path_rules_posix.c
            unit/url_rules_windows.c unit/url_rules_posix.c)
    endif()
    lnv_apply_defaults(lnv_fuzz_${t}_replay)
    if(WIN32)
        target_compile_definitions(lnv_fuzz_${t}_replay PRIVATE _CRT_SECURE_NO_WARNINGS)
    endif()
    set(_lnv_corpus_dir "${CMAKE_CURRENT_SOURCE_DIR}/fuzz/corpus/${t}")
    if(IS_DIRECTORY "${_lnv_corpus_dir}")
        add_test(NAME fuzz.${t}.replay COMMAND lnv_fuzz_${t}_replay "${_lnv_corpus_dir}")
        set_tests_properties(fuzz.${t}.replay PROPERTIES TIMEOUT 180)
    endif()

    if(LNV_FUZZ)
        if(NOT CMAKE_C_COMPILER_ID STREQUAL "Clang")
            message(FATAL_ERROR "LNV_FUZZ requires Clang (libFuzzer).")
        endif()
        add_executable(lnv_fuzz_${t} fuzz/fuzz_${t}.c)
        target_link_libraries(lnv_fuzz_${t} PRIVATE ${LNV_FUZZ_LIB_${t}})
        if(t STREQUAL "r2d_path" OR t STREQUAL "drawing")
            target_include_directories(lnv_fuzz_${t} PRIVATE "${CMAKE_SOURCE_DIR}/src/render2d")
        elseif(t STREQUAL "locale_tag" OR t STREQUAL "date_style" OR t STREQUAL "single_instance_ipc" OR t STREQUAL "user_dirs" OR t STREQUAL "collate")
            target_include_directories(lnv_fuzz_${t} PRIVATE "${CMAKE_SOURCE_DIR}/src/platform")
        elseif(t STREQUAL "dbus_reply")
            target_include_directories(lnv_fuzz_${t} PRIVATE "${CMAKE_SOURCE_DIR}/src/platform")
            if(UNIX AND NOT APPLE AND NOT ANDROID AND NOT TARGET SDL3::SDL3-static)
                target_sources(lnv_fuzz_${t} PRIVATE
                    "${CMAKE_SOURCE_DIR}/src/platform/dbus_linux_internal.c"
                    "${CMAKE_SOURCE_DIR}/src/platform/system_prefs_linux.c"
                    "${CMAKE_SOURCE_DIR}/src/platform/media_controls_linux.c")
            endif()
        elseif(t STREQUAL "fs_watch_queue")
            target_include_directories(lnv_fuzz_${t} PRIVATE "${CMAKE_SOURCE_DIR}/src/platform" platform)
        elseif(t STREQUAL "android_fonts_xml")
            target_include_directories(lnv_fuzz_${t} PRIVATE "${CMAKE_SOURCE_DIR}/src/text")
        elseif(t STREQUAL "file_path")
            target_sources(lnv_fuzz_${t} PRIVATE unit/file_path_rules_windows.c unit/file_path_rules_posix.c)
        elseif(t STREQUAL "url")
            target_sources(lnv_fuzz_${t} PRIVATE unit/file_path_rules_windows.c unit/file_path_rules_posix.c
                unit/url_rules_windows.c unit/url_rules_posix.c)
        endif()
        lnv_apply_defaults(lnv_fuzz_${t})
        target_compile_options(lnv_fuzz_${t} PRIVATE -fsanitize=fuzzer)
        target_link_options(lnv_fuzz_${t} PRIVATE -fsanitize=fuzzer)
    endif()
endforeach()

# ---- Android: custom GameActivity_onCreate compile/link check (RFC-0025 §3.1.1, §10.1) ------
# Compiles backend_android_entry.c with LNV_ANDROID_DEFAULT_ENTRY=0 alongside a custom
# GameActivity_onCreate calling attach_activity_ex(..., lnv_android_entry_default_agdk_ops()).
if(ANDROID AND TARGET lnv_agdk AND TARGET Lunivect::Platform)
    add_library(lnv_android_custom_entry_compile SHARED
        platform/android_custom_entry_compile.c
        ${PROJECT_SOURCE_DIR}/src/platform/backend_android_entry.c)
    set_target_properties(lnv_android_custom_entry_compile PROPERTIES LINKER_LANGUAGE CXX)
    target_compile_definitions(lnv_android_custom_entry_compile PRIVATE
        LNV_PLATFORM_HAS_ANDROID=1
        LNV_ANDROID_DEFAULT_ENTRY=0)
    target_link_libraries(lnv_android_custom_entry_compile PRIVATE
        Lunivect::Platform
        lnv_agdk
        android
        log)
    target_link_options(lnv_android_custom_entry_compile PRIVATE
        "-Wl,-z,max-page-size=16384"
        "-Wl,-u,GameActivity_onCreate")
    lnv_apply_defaults(lnv_android_custom_entry_compile)
endif()

# ---- Android: the device's GPU instead of a software rasterizer ----------------------------
# Android has no software Vulkan driver (lavapipe), so the Vulkan tests and Golden scenes run on
# the device's hardware driver and are compared with the lavapipe references (T1-AND-01).
if(ANDROID)
    get_property(_lnv_all_tests DIRECTORY PROPERTY TESTS)
    set_property(TEST ${_lnv_all_tests} APPEND PROPERTY ENVIRONMENT "LNV_TEST_VK_HARDWARE=1" "LNV_GOLDEN_HARDWARE=1")
endif()

# ---- Every test case is run by one of the entries above --------------------------------------
if(NOT ANDROID AND NOT IOS)
    find_package(Python3 COMPONENTS Interpreter)
    if(Python3_Interpreter_FOUND)
        add_test(NAME tests.registered
            COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/tools/checks/check_registered_tests.py"
                    --ctest "${CMAKE_CTEST_COMMAND}" --build-dir "${PROJECT_BINARY_DIR}" --config "$<CONFIG>")
        set_tests_properties(tests.registered PROPERTIES TIMEOUT 120 LABELS "unit")
    endif()
endif()
