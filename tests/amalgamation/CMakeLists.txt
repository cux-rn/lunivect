# Amalgamated distribution (T1-AMAL-01, 05-context-and-embedding §5.1, 12-build-test-release)
# SPDX-License-Identifier: MIT
#
# At build time tools/amalgamate/amalgamate.py generates the `render2d` profile (Phase 1: Core +
# GPU) into the build tree. Then:
#   - lnv_amal is built only from the generated files: lunivect.c, this platform's GPU backends
#     and the bundled third_party/ glue, with the switches AMALGAMATION.txt documents;
#   - the Core unit tests and the GPU tests are linked against it instead of the module libraries
#     (amal.core.*, amal.gpu.*): the amalgamation passes the same tests as the source tree;
#   - lnv_amal_cpp compiles the same files as C++17;
#   - amal.reproducible generates twice and compares every byte.

find_package(Python3 COMPONENTS Interpreter REQUIRED)
set(_amal_out "${CMAKE_CURRENT_BINARY_DIR}/out")
set(_amal "${_amal_out}/lunivect-${PROJECT_VERSION}-render2d")
file(GLOB_RECURSE _amal_inputs CONFIGURE_DEPENDS
    "${PROJECT_SOURCE_DIR}/include/*.h" "${PROJECT_SOURCE_DIR}/src/core/*" "${PROJECT_SOURCE_DIR}/src/gpu/*"
    "${PROJECT_SOURCE_DIR}/src/render2d/*" "${PROJECT_SOURCE_DIR}/third_party/MANIFEST.json")
set(_amal_sources "${_amal}/lunivect.c")
set(_amal_backend_sources)
if(LNV_GPU_D3D11)
    list(APPEND _amal_backend_sources "${_amal}/backends/lunivect_gpu_d3d11.c")
endif()
if(LNV_GPU_D3D11 OR LNV_GPU_D3D12)
    list(APPEND _amal_backend_sources "${_amal}/backends/lunivect_gpu_dcomp_win32.cpp")
endif()
if(LNV_GPU_VULKAN)
    list(APPEND _amal_backend_sources "${_amal}/backends/lunivect_gpu_vulkan.c")
endif()
if(LNV_GPU_METAL)
    list(APPEND _amal_backend_sources "${_amal}/backends/lunivect_gpu_metal.m")
endif()
set(_amal_glue "${_amal}/third_party/volk_impl.cpp" "${_amal}/third_party/vma_impl.cpp")
add_custom_command(
    OUTPUT ${_amal_sources} ${_amal_backend_sources} ${_amal_glue} "${_amal}/lunivect.h"
    COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/tools/amalgamate/amalgamate.py" --profile render2d
            --out "${_amal_out}" --commit build-tree
    DEPENDS "${PROJECT_SOURCE_DIR}/tools/amalgamate/amalgamate.py" "${PROJECT_SOURCE_DIR}/tools/deps/deps.py" ${_amal_inputs}
    COMMENT "Generating the amalgamated distribution (render2d)"
    VERBATIM)

# The library a user would build from the generated files: include paths and the documented switches only.
add_library(lnv_amal STATIC ${_amal_sources} ${_amal_backend_sources})
target_include_directories(lnv_amal PUBLIC "${_amal}")
if(WIN32)
    target_link_libraries(lnv_amal PUBLIC d3d11 dxgi dxguid)
else()
    find_package(Threads REQUIRED)
    target_link_libraries(lnv_amal PUBLIC Threads::Threads m ${CMAKE_DL_LIBS})   # _GNU_SOURCE: in the generated files
endif()
if(ANDROID)
    target_link_libraries(lnv_amal PUBLIC log)          # what the default sink writes (KI-2297)
endif()
if(LNV_GPU_VULKAN)
    # Vulkan: the bundled volk and VMA glue, built from the amalgamation's third_party/.
    add_library(lnv_amal_vulkan_glue STATIC ${_amal_glue})
    target_include_directories(lnv_amal_vulkan_glue SYSTEM PUBLIC "${_amal}/third_party" "${_amal}/third_party/volk"
        "${_amal}/third_party/vma/include" "${_amal}/third_party/vulkan-headers/include")
    target_compile_definitions(lnv_amal_vulkan_glue PUBLIC VK_NO_PROTOTYPES VMA_STATIC_VULKAN_FUNCTIONS=0
        VMA_DYNAMIC_VULKAN_FUNCTIONS=1)
    if(WIN32)
        target_compile_definitions(lnv_amal_vulkan_glue PUBLIC VK_USE_PLATFORM_WIN32_KHR)
    elseif(ANDROID)
        target_compile_definitions(lnv_amal_vulkan_glue PUBLIC VK_USE_PLATFORM_ANDROID_KHR)
        target_link_libraries(lnv_amal_vulkan_glue PUBLIC android)
    else()
        target_compile_definitions(lnv_amal_vulkan_glue PUBLIC VK_USE_PLATFORM_XLIB_KHR VK_USE_PLATFORM_WAYLAND_KHR)
    endif()
    target_link_libraries(lnv_amal_vulkan_glue PUBLIC ${CMAKE_DL_LIBS})
    lnv_apply_third_party_defaults(lnv_amal_vulkan_glue)
    target_compile_definitions(lnv_amal PUBLIC LNV_AMAL_VULKAN=1)
    target_link_libraries(lnv_amal PUBLIC lnv_amal_vulkan_glue)
endif()
if(LNV_GPU_METAL)
    target_link_libraries(lnv_amal PUBLIC "-framework Metal" "-framework QuartzCore" "-framework CoreGraphics" "-framework Foundation")
endif()
lnv_apply_defaults(lnv_amal)

# The same C files as C++17 (compile only), through one wrapper translation unit per file.
# Objective-C backends (.m) are excluded (ADR-0012).
add_custom_target(lnv_amal_generate DEPENDS ${_amal_sources} ${_amal_backend_sources})
set(_amal_cpp)
foreach(_src ${_amal_sources} ${_amal_backend_sources})
    get_filename_component(_ext "${_src}" EXT)
    if(NOT _ext STREQUAL ".m")
        get_filename_component(_name "${_src}" NAME_WE)
        set(_wrapper "${CMAKE_CURRENT_BINARY_DIR}/cpp/${_name}.cpp")
        file(WRITE "${_wrapper}.in" "// Generated: compiles ${_name}.c of the amalgamation as C++17.\n#include \"${_src}\"\n")
        configure_file("${_wrapper}.in" "${_wrapper}" COPYONLY)
        list(APPEND _amal_cpp "${_wrapper}")
    endif()
endforeach()
add_library(lnv_amal_cpp OBJECT ${_amal_cpp})
add_dependencies(lnv_amal_cpp lnv_amal_generate)
target_include_directories(lnv_amal_cpp PRIVATE "${_amal}")
if(LNV_GPU_VULKAN)
    target_link_libraries(lnv_amal_cpp PRIVATE lnv_amal_vulkan_glue)
    target_compile_definitions(lnv_amal_cpp PRIVATE LNV_AMAL_VULKAN=1)
endif()
lnv_apply_defaults(lnv_amal_cpp)

# ---- The source tree's tests against the amalgamation ------------------------------------------
# They include the repository's headers (identical declarations); every definition comes from lnv_amal.
set(_amal_tests "${CMAKE_CURRENT_SOURCE_DIR}/..")
add_executable(lnv_amal_unit_tests
    ${_amal_tests}/unit/test_main.c ${_amal_tests}/unit/lnv_test_runner.c ${_amal_tests}/unit/test_base_alloc.c
    ${_amal_tests}/unit/test_memory.c ${_amal_tests}/unit/test_containers.c ${_amal_tests}/unit/test_text.c
    ${_amal_tests}/unit/test_math_thread_time.c ${_amal_tests}/unit/test_date.c ${_amal_tests}/unit/test_fs_context.c
    ${_amal_tests}/unit/test_rfc0021_deprecated.c ${_amal_tests}/unit/test_rfc0021_compat.c
    ${_amal_tests}/unit/test_jobs.c
    ${_amal_tests}/unit/test_pak.c
    ${_amal_tests}/unit/test_undo.c
    ${_amal_tests}/unit/test_order.c
    ${_amal_tests}/unit/test_settings.c
    ${_amal_tests}/unit/test_fx01_core.c
    ${_amal_tests}/unit/test_path_ops.c
    ${_amal_tests}/unit/test_json.c
    ${_amal_tests}/unit/test_file_path.c
    ${_amal_tests}/unit/file_path_rules_windows.c
    ${_amal_tests}/unit/file_path_rules_posix.c
    ${_amal_tests}/unit/test_url.c
    ${_amal_tests}/unit/url_rules_windows.c
    ${_amal_tests}/unit/url_rules_posix.c
    ${_amal_tests}/unit/test_mime.c
    ${_amal_tests}/unit/mime_table.c
    ${_amal_tests}/unit/test_transfer.c
    ${_amal_tests}/unit/test_files.c
    ${_amal_tests}/unit/test_files_ops.c
    ${_amal_tests}/unit/test_files_copy.c
    ${_amal_tests}/unit/test_files_tree.c
    ${_amal_tests}/unit/files_fixture.c
    ${_amal_tests}/unit/files_faults.c
    ${_amal_tests}/unit/settings_faults.c)
target_include_directories(lnv_amal_unit_tests PRIVATE "${PROJECT_SOURCE_DIR}/include")
target_link_libraries(lnv_amal_unit_tests PRIVATE lnv_amal)
lnv_apply_defaults(lnv_amal_unit_tests)
target_compile_definitions(lnv_amal_unit_tests PRIVATE LNV_MIME_SAMPLES_DIR="${PROJECT_SOURCE_DIR}")
foreach(suite base alloc memory containers text math thread order time date fs context job logring diag undo pak settings fx01 path_ops json file_path url mime files files_ops files_copy files_tree transfer)
    add_test(NAME amal.core.${suite} COMMAND lnv_amal_unit_tests ${suite}.)
    set_tests_properties(amal.core.${suite} PROPERTIES TIMEOUT 120 LABELS "unit;amalgamation")
endforeach()
if(IOS)   # a simulator on a busy machine in the cloud: 103 s and 122 s
    set_tests_properties(amal.core.files_ops PROPERTIES TIMEOUT 400)
endif()

add_executable(lnv_amal_gpu_tests
    ${_amal_tests}/gpu/gpu_main.c ${_amal_tests}/gpu/test_backend.c ${_amal_tests}/gpu/test_gpu.c
    ${_amal_tests}/unit/lnv_test_runner.c)
target_include_directories(lnv_amal_gpu_tests PRIVATE "${PROJECT_SOURCE_DIR}/include" "${_amal_tests}/unit")
target_link_libraries(lnv_amal_gpu_tests PRIVATE lnv_amal)
set(_amal_gpu_suites common validate frames)
if(LNV_GPU_D3D11 OR LNV_GPU_VULKAN OR LNV_GPU_METAL)
    target_sources(lnv_amal_gpu_tests PRIVATE ${_amal_tests}/gpu/render_fx.c ${_amal_tests}/gpu/test_render.c)
endif()
if(LNV_GPU_D3D11)
    target_sources(lnv_amal_gpu_tests PRIVATE ${_amal_tests}/gpu/test_d3d11.c)
    target_compile_definitions(lnv_amal_gpu_tests PRIVATE LNV_TEST_D3D11=1)
    target_link_libraries(lnv_amal_gpu_tests PRIVATE user32 d3d12)
    list(APPEND _amal_gpu_suites d3d11)
endif()
if(LNV_GPU_VULKAN)
    target_sources(lnv_amal_gpu_tests PRIVATE ${_amal_tests}/gpu/test_vulkan.c)
    target_compile_definitions(lnv_amal_gpu_tests PRIVATE LNV_TEST_VULKAN=1)
    if(WIN32)
        target_link_libraries(lnv_amal_gpu_tests PRIVATE user32)
    endif()
    list(APPEND _amal_gpu_suites vulkan)
endif()
if(LNV_GPU_METAL)
    target_sources(lnv_amal_gpu_tests PRIVATE ${_amal_tests}/gpu/test_metal.m)
    target_compile_definitions(lnv_amal_gpu_tests PRIVATE LNV_TEST_METAL=1)
    if(IOS)
        target_link_libraries(lnv_amal_gpu_tests PRIVATE "-framework UIKit" "-framework CoreGraphics")
    else()
        target_link_libraries(lnv_amal_gpu_tests PRIVATE "-framework AppKit")
    endif()
    list(APPEND _amal_gpu_suites metal)
endif()
lnv_apply_defaults(lnv_amal_gpu_tests)
foreach(_t lnv_amal_unit_tests lnv_amal_gpu_tests)
    if(WIN32)
        target_compile_definitions(${_t} PRIVATE _CRT_SECURE_NO_WARNINGS)
    else()
        target_link_libraries(${_t} PRIVATE m)
    endif()
endforeach()
foreach(suite ${_amal_gpu_suites})
    add_test(NAME amal.gpu.${suite} COMMAND lnv_amal_gpu_tests gpu.${suite}.)
    set_tests_properties(amal.gpu.${suite} PROPERTIES TIMEOUT 300 LABELS "unit;amalgamation")
endforeach()

if(LNV_GPU_D3D11 OR LNV_GPU_VULKAN OR LNV_GPU_METAL)
    add_executable(lnv_amal_render2d_tests
        ${_amal_tests}/render2d/render2d_main.c
        ${_amal_tests}/render2d/test_cube_lut.c
        ${_amal_tests}/render2d/test_render2d.c
        ${_amal_tests}/render2d/test_render2d_filters.c
        ${_amal_tests}/render2d/test_render2d_blend.c
        ${_amal_tests}/render2d/test_render2d_edges.c
        ${_amal_tests}/render2d/test_render2d_effects.c
        ${_amal_tests}/render2d/test_render2d_warp.c
        ${_amal_tests}/render2d/test_render2d_color.c
        ${_amal_tests}/render2d/test_drawing.c
        ${_amal_tests}/render2d/test_render2d_fills.c
        ${_amal_tests}/render2d/test_render2d_mesh.c
        ${_amal_tests}/render2d/test_render2d_particles.c
        ${_amal_tests}/render2d/test_render2d_errors.c
        ${_amal_tests}/render2d/test_render2d_random.c
        ${_amal_tests}/render2d/test_render2d_strokes.c
        ${_amal_tests}/render2d/test_render2d_text_ex.c
        ${_amal_tests}/unit/lnv_test_runner.c)
    # src/render2d: test_render2d_particles.c looks into the pool, but calls nothing internal.
    target_include_directories(lnv_amal_render2d_tests PRIVATE "${PROJECT_SOURCE_DIR}/include" "${_amal_tests}/unit"
                                                               "${PROJECT_SOURCE_DIR}/src/render2d")
    target_link_libraries(lnv_amal_render2d_tests PRIVATE lnv_amal)
    if(WIN32)
        target_compile_definitions(lnv_amal_render2d_tests PRIVATE _CRT_SECURE_NO_WARNINGS)
    else()
        target_link_libraries(lnv_amal_render2d_tests PRIVATE m)
    endif()
    set(_amal_r2d_suites)
    if(LNV_GPU_D3D11)
        target_compile_definitions(lnv_amal_render2d_tests PRIVATE LNV_TEST_D3D11=1)
        list(APPEND _amal_r2d_suites d3d11)
    endif()
    if(LNV_GPU_VULKAN)
        target_compile_definitions(lnv_amal_render2d_tests PRIVATE LNV_TEST_VULKAN=1)
        list(APPEND _amal_r2d_suites vulkan)
    endif()
    if(LNV_GPU_METAL)
        target_compile_definitions(lnv_amal_render2d_tests PRIVATE LNV_TEST_METAL=1)
        list(APPEND _amal_r2d_suites metal)
    endif()
    lnv_apply_defaults(lnv_amal_render2d_tests)
    add_test(NAME amal.render2d.cube_lut COMMAND lnv_amal_render2d_tests render2d.cube_lut.)
    add_test(NAME amal.render2d.particles COMMAND lnv_amal_render2d_tests render2d.particles.)
    add_test(NAME amal.render2d.warp COMMAND lnv_amal_render2d_tests render2d.warp. render2d.color. render2d.drawing.)
    set_tests_properties(amal.render2d.cube_lut amal.render2d.particles amal.render2d.warp PROPERTIES TIMEOUT 60 LABELS "unit;amalgamation")
    foreach(suite ${_amal_r2d_suites})
        lnv_add_render2d_tests(lnv_amal_render2d_tests amal.render2d ${suite} "unit;amalgamation")
    endforeach()
endif()

add_test(NAME amal.reproducible
    COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/tools/amalgamate/amalgamate.py" --profile render2d --check-reproducible)
set_tests_properties(amal.reproducible PROPERTIES TIMEOUT 120 LABELS "unit;amalgamation")

add_test(NAME amal.reproducible.core
    COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/tools/amalgamate/amalgamate.py" --profile core --check-reproducible)
set_tests_properties(amal.reproducible.core PROPERTIES TIMEOUT 120 LABELS "unit;amalgamation")

add_test(NAME amal.reproducible.ui
    COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/tools/amalgamate/amalgamate.py" --profile ui --check-reproducible)
set_tests_properties(amal.reproducible.ui PROPERTIES TIMEOUT 240 LABELS "unit;amalgamation")

add_test(NAME amal.reproducible.full
    COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/tools/amalgamate/amalgamate.py" --profile full --check-reproducible)
set_tests_properties(amal.reproducible.full PROPERTIES TIMEOUT 240 LABELS "unit;amalgamation")

# ---- `full` profile amalgamation (all 11 1.0 stable modules, T4S-SDK-01, ADR-0018 §4.1) --------
if(LNV_ENABLE_APP AND LNV_ENABLE_AUDIO)
    set(_amal_full_out "${CMAKE_CURRENT_BINARY_DIR}/out-full")
    set(_amal_full "${_amal_full_out}/lunivect-${PROJECT_VERSION}-full")
    file(GLOB_RECURSE _amal_full_inputs CONFIGURE_DEPENDS
        "${PROJECT_SOURCE_DIR}/include/*.h"
        "${PROJECT_SOURCE_DIR}/src/core/*"
        "${PROJECT_SOURCE_DIR}/src/image/*"
        "${PROJECT_SOURCE_DIR}/src/platform/*"
        "${PROJECT_SOURCE_DIR}/src/gpu/*"
        "${PROJECT_SOURCE_DIR}/src/render2d/*"
        "${PROJECT_SOURCE_DIR}/src/text/*"
        "${PROJECT_SOURCE_DIR}/src/animation/*"
        "${PROJECT_SOURCE_DIR}/src/ui/*"
        "${PROJECT_SOURCE_DIR}/src/inspect/*"
        "${PROJECT_SOURCE_DIR}/src/layout/*"
        "${PROJECT_SOURCE_DIR}/src/app/*"
        "${PROJECT_SOURCE_DIR}/src/audio/*"
        "${PROJECT_SOURCE_DIR}/third_party/MANIFEST.json")
    set(_amal_full_c "${_amal_full}/lunivect.c")
    set(_amal_full_backends)
    if(LNV_GPU_D3D11)
        list(APPEND _amal_full_backends "${_amal_full}/backends/lunivect_gpu_d3d11.c")
    endif()
    if(LNV_GPU_D3D11 OR LNV_GPU_D3D12)
        list(APPEND _amal_full_backends "${_amal_full}/backends/lunivect_gpu_dcomp_win32.cpp")
    endif()
    if(LNV_GPU_VULKAN)
        list(APPEND _amal_full_backends "${_amal_full}/backends/lunivect_gpu_vulkan.c")
    endif()
    if(LNV_GPU_METAL)
        list(APPEND _amal_full_backends "${_amal_full}/backends/lunivect_gpu_metal.m")
    endif()
    if(TARGET SDL3::SDL3-static)
        list(APPEND _amal_full_backends "${_amal_full}/backends/lunivect_platform_sdl3.c")
        if(APPLE)
            list(APPEND _amal_full_backends
                "${_amal_full}/backends/lunivect_platform_clipboard_cocoa.m"
                "${_amal_full}/backends/lunivect_platform_pasteboard_cocoa.m"
                "${_amal_full}/backends/lunivect_platform_offer_cocoa.m"
                "${_amal_full}/backends/lunivect_platform_drop_in_cocoa.m"
                "${_amal_full}/backends/lunivect_platform_clip_types_apple.m"
                "${_amal_full}/backends/lunivect_platform_media_controls_apple.m"
                "${_amal_full}/backends/lunivect_platform_window_color_apple.m"
                "${_amal_full}/backends/lunivect_platform_window_cocoa.m"
                "${_amal_full}/backends/lunivect_platform_cursor_cocoa.m"
                "${_amal_full}/backends/lunivect_platform_system_prefs_cocoa.m"
                "${_amal_full}/backends/lunivect_platform_drag_out_cocoa.m"
                "${_amal_full}/backends/lunivect_platform_app_menu_cocoa.m"
                "${_amal_full}/backends/lunivect_platform_hotkeys_macos.c")
        endif()
    endif()
    if(APPLE AND NOT IOS)
        list(APPEND _amal_full_backends "${_amal_full}/backends/lunivect_app_a11y_macos.m")
    endif()
    if(IOS)
        list(APPEND _amal_full_backends "${_amal_full}/backends/lunivect_platform_ios.m"
            "${_amal_full}/backends/lunivect_platform_ios_keyboard.m" "${_amal_full}/backends/lunivect_platform_ios_pointer.m"
            "${_amal_full}/backends/lunivect_platform_ios_system.m" "${_amal_full}/backends/lunivect_platform_ios_clipboard.m"
            "${_amal_full}/backends/lunivect_platform_ios_files.m" "${_amal_full}/backends/lunivect_platform_clip_types_apple.m"
            "${_amal_full}/backends/lunivect_platform_ios_audio.m" "${_amal_full}/backends/lunivect_audio_session_ios.m"
            "${_amal_full}/backends/lunivect_platform_media_controls_apple.m" "${_amal_full}/backends/lunivect_app_a11y_ios.m"
            "${_amal_full}/backends/lunivect_platform_window_color_apple.m")
    endif()
    if(WIN32)
        list(APPEND _amal_full_backends
            "${_amal_full}/backends/lunivect_text_win.cpp"
            "${_amal_full}/backends/lunivect_app_a11y_win32.cpp")
    endif()

    add_custom_command(
        OUTPUT ${_amal_full_c} ${_amal_full_backends} "${_amal_full}/lunivect.h"
        COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/tools/amalgamate/amalgamate.py" --profile full
                --out "${_amal_full_out}" --commit build-tree
        DEPENDS "${PROJECT_SOURCE_DIR}/tools/amalgamate/amalgamate.py"
                "${PROJECT_SOURCE_DIR}/tools/deps/deps.py"
                ${_amal_full_inputs}
        COMMENT "Generating the amalgamated distribution (full)"
        VERBATIM)
    add_custom_target(lnv_amal_full_generate DEPENDS ${_amal_full_c} ${_amal_full_backends} "${_amal_full}/lunivect.h")

    add_library(lnv_amal_full STATIC ${_amal_full_c} ${_amal_full_backends})
    target_include_directories(lnv_amal_full PUBLIC "${_amal_full}")
    target_include_directories(lnv_amal_full SYSTEM PRIVATE
        "${_amal_full}/third_party/wuffs/release/c"
        "${_amal_full}/third_party/miniaudio"
        "${_amal_full}/third_party/speexdsp/include"
        "${_amal_full}/third_party/speexdsp/libspeexdsp"
        "${_amal_full}/third_party/lnv_speexdsp_compat"
        "${_amal_full}/third_party/lnv_speexdsp_compat/speex"
        "${_amal_full}/third_party/kissfft")
    if(NOT MSVC)
        set(_amal_full_flags "-ffp-contract=off")
        if(IOS)
            list(APPEND _amal_full_flags "-x" "objective-c")   # miniaudio speaks to AVAudioSession there
        endif()
        set_source_files_properties("${_amal_full_c}" PROPERTIES COMPILE_OPTIONS "${_amal_full_flags}")
    endif()
    if(IOS)
        target_compile_definitions(lnv_amal_full PRIVATE LNV_PLATFORM_HAS_IOS=1)
    endif()
    target_link_libraries(lnv_amal_full PUBLIC lnv_freetype lnv_harfbuzz lnv_sheenbidi lnv_unibreak)
    if(TARGET SDL3::SDL3-static)
        target_compile_definitions(lnv_amal_full PUBLIC LNV_AMAL_SDL3=1)
        target_link_libraries(lnv_amal_full PUBLIC SDL3::SDL3-static)
    endif()
    if(LNV_GPU_VULKAN)
        target_compile_definitions(lnv_amal_full PUBLIC LNV_AMAL_VULKAN=1)
        target_link_libraries(lnv_amal_full PUBLIC lnv_amal_vulkan_glue)
    endif()
    if(WIN32)
        target_link_libraries(lnv_amal_full PUBLIC d3d11 dxgi dxguid dwrite comctl32 dwmapi gdi32 ole32 oleaut32 uuid)
    elseif(IOS)
        target_link_libraries(lnv_amal_full PUBLIC
            "-framework UIKit" "-framework AVFoundation" "-framework UniformTypeIdentifiers"
            "-framework Metal" "-framework QuartzCore" "-framework Foundation"
            "-framework CoreFoundation" "-framework CoreGraphics" "-framework CoreText" "-framework CoreAudio" "-framework AudioToolbox")
    elseif(APPLE)
        target_link_libraries(lnv_amal_full PUBLIC
            "-framework AppKit" "-framework Carbon" "-weak_framework UniformTypeIdentifiers"
            "-framework Metal" "-framework QuartzCore" "-framework Foundation"
            "-framework CoreFoundation" "-framework CoreGraphics" "-framework CoreText" "-framework CoreAudio" "-framework AudioToolbox")
    else()
        find_package(Threads REQUIRED)
        target_link_libraries(lnv_amal_full PUBLIC Threads::Threads m ${CMAKE_DL_LIBS})
        if(ANDROID)
            target_link_libraries(lnv_amal_full PUBLIC android log)
        endif()
        if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
            find_package(Fontconfig QUIET)
            if(TARGET Fontconfig::Fontconfig)
                target_compile_definitions(lnv_amal_full PRIVATE LNV_TEXT_HAS_FONTCONFIG=1)
                target_link_libraries(lnv_amal_full PUBLIC Fontconfig::Fontconfig)
            endif()
        endif()
    endif()
    lnv_apply_defaults(lnv_amal_full)

    # Compile the generated `full` lunivect.c as C++17 to prove C17 + C++17 cleanliness across all 11 modules.
    set(_amal_full_cpp_wrap "${CMAKE_CURRENT_BINARY_DIR}/cpp-full/lunivect_full.cpp")
    file(WRITE "${_amal_full_cpp_wrap}.in"
        "// Generated: compiles the `full` amalgamation lunivect.c as C++17.\n#include \"${_amal_full_c}\"\n")
    configure_file("${_amal_full_cpp_wrap}.in" "${_amal_full_cpp_wrap}" COPYONLY)
    if(IOS)
        set_source_files_properties("${_amal_full_cpp_wrap}" PROPERTIES COMPILE_OPTIONS "-x;objective-c++")
    endif()
    add_library(lnv_amal_full_cpp OBJECT "${_amal_full_cpp_wrap}")
    add_dependencies(lnv_amal_full_cpp lnv_amal_full_generate)
    target_include_directories(lnv_amal_full_cpp PRIVATE "${_amal_full}")
    target_include_directories(lnv_amal_full_cpp SYSTEM PRIVATE
        "${_amal_full}/third_party/wuffs/release/c"
        "${_amal_full}/third_party/miniaudio"
        "${_amal_full}/third_party/speexdsp/include"
        "${_amal_full}/third_party/speexdsp/libspeexdsp"
        "${_amal_full}/third_party/lnv_speexdsp_compat"
        "${_amal_full}/third_party/lnv_speexdsp_compat/speex"
        "${_amal_full}/third_party/kissfft")
    target_link_libraries(lnv_amal_full_cpp PRIVATE lnv_freetype lnv_harfbuzz lnv_sheenbidi lnv_unibreak)
    if(LNV_GPU_VULKAN)
        target_compile_definitions(lnv_amal_full_cpp PRIVATE LNV_AMAL_VULKAN=1)
        target_link_libraries(lnv_amal_full_cpp PRIVATE lnv_amal_vulkan_glue)
    endif()
    if(TARGET SDL3::SDL3-static)
        target_compile_definitions(lnv_amal_full_cpp PRIVATE LNV_AMAL_SDL3=1)
        target_link_libraries(lnv_amal_full_cpp PRIVATE SDL3::SDL3-static)
    endif()
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        if(TARGET Fontconfig::Fontconfig)
            target_compile_definitions(lnv_amal_full_cpp PRIVATE LNV_TEXT_HAS_FONTCONFIG=1)
            target_link_libraries(lnv_amal_full_cpp PRIVATE Fontconfig::Fontconfig)
        endif()
    endif()
    lnv_apply_defaults(lnv_amal_full_cpp)

    add_executable(lnv_amal_full_smoke test_amal_full.c)
    target_link_libraries(lnv_amal_full_smoke PRIVATE lnv_amal_full)
    if(WIN32)
        target_compile_definitions(lnv_amal_full_smoke PRIVATE _CRT_SECURE_NO_WARNINGS)
    else()
        target_link_libraries(lnv_amal_full_smoke PRIVATE m)
    endif()
    lnv_apply_defaults(lnv_amal_full_smoke)
    add_test(NAME amal.full.smoke COMMAND lnv_amal_full_smoke)
    set_tests_properties(amal.full.smoke PROPERTIES TIMEOUT 120 LABELS "unit;amalgamation")
endif()

if(ANDROID)
    get_property(_lnv_amal_tests DIRECTORY PROPERTY TESTS)
    set_property(TEST ${_lnv_amal_tests} APPEND PROPERTY ENVIRONMENT "LNV_TEST_VK_HARDWARE=1" "LNV_GOLDEN_HARDWARE=1")
endif()
