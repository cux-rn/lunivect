# Lunivect examples (T1-APP-01). Small programs that teach one thing each; they use only the
# public API. With tests enabled each one also runs as a smoke test.
# SPDX-License-Identifier: MIT

# hello-quad: App + GPU, one or more windows (needs a display).
if(TARGET Lunivect::App)
    add_executable(hello-quad hello-quad/main.c)
    target_link_libraries(hello-quad PRIVATE Lunivect::App)
    if(WIN32)
        target_compile_definitions(hello-quad PRIVATE _CRT_SECURE_NO_WARNINGS)
    else()
        target_link_libraries(hello-quad PRIVATE m)
    endif()
    lnv_apply_defaults(hello-quad)
    if(LNV_BUILD_TESTS AND TARGET SDL3::SDL3-static)
        # Two windows for 60 frames; "conformance": needs a display (Metal has no software device).
        if(APPLE)
            add_test(NAME example.hello_quad COMMAND hello-quad --windows 2 --frames 60)
        else()
            add_test(NAME example.hello_quad COMMAND hello-quad --windows 2 --frames 60 --software)
        endif()
        set_tests_properties(example.hello_quad PROPERTIES TIMEOUT 120 LABELS "conformance")
    endif()
endif()

# embed-d3d11: a Win32 + D3D11 host lends its device and back buffer; Core + GPU only (no Platform/App).
if(TARGET Lunivect::GPU AND LNV_GPU_D3D11)
    add_executable(embed-d3d11 embed-d3d11/main.c)
    target_link_libraries(embed-d3d11 PRIVATE Lunivect::GPU d3d11 dxgi dxguid user32)
    lnv_apply_defaults(embed-d3d11)
    if(LNV_BUILD_TESTS)
        add_test(NAME example.embed_d3d11 COMMAND embed-d3d11 --frames 60 --software)
        set_tests_properties(example.embed_d3d11 PROPERTIES TIMEOUT 120 LABELS "conformance")   # opens a window
    endif()
endif()

# embed-d3d12: an offscreen D3D12 host records Lunivect's work in its own command list; Core + GPU only.
if(TARGET Lunivect::GPU AND LNV_GPU_D3D12)
    add_executable(embed-d3d12 embed-d3d12/main.c)
    target_link_libraries(embed-d3d12 PRIVATE Lunivect::GPU dxgi dxguid)
    lnv_apply_defaults(embed-d3d12)
    if(LNV_BUILD_TESTS)
        add_test(NAME example.embed_d3d12 COMMAND embed-d3d12 --frames 3 --software)
        set_tests_properties(example.embed_d3d12 PROPERTIES TIMEOUT 120 LABELS "unit")
    endif()
endif()

# embed-vulkan: an offscreen Vulkan host records Lunivect's work in its own command buffer; Core + GPU only.
if(TARGET Lunivect::GPU AND LNV_GPU_VULKAN)
    add_executable(embed-vulkan embed-vulkan/main.c)
    target_link_libraries(embed-vulkan PRIVATE Lunivect::GPU lnv_volk)   # volk: the host's loader
    if(WIN32)
        target_compile_definitions(embed-vulkan PRIVATE _CRT_SECURE_NO_WARNINGS)   # getenv
    else()
        target_link_libraries(embed-vulkan PRIVATE m)
    endif()
    lnv_apply_defaults(embed-vulkan)
    if(LNV_BUILD_TESTS AND NOT ANDROID)
        # Offscreen on lavapipe; LNV_TEST_VK_VALIDATION=1 (CI's plain Linux builds) adds the validation layer.
        add_test(NAME example.embed_vulkan COMMAND embed-vulkan --frames 3 --software)
        set_tests_properties(example.embed_vulkan PROPERTIES TIMEOUT 120 LABELS "unit")
    endif()
endif()

# embed-gles3: an offscreen OpenGL host (ES 3.0 through EGL, 3.3 through WGL) that Lunivect draws into; Core + GPU only.
set(_lnv_host_gl "")
if(TARGET Lunivect::GPU AND LNV_GPU_GLES3)
    if(WIN32)
        set(_lnv_host_gl opengl32 gdi32 user32)
    elseif(ANDROID)
        set(_lnv_host_gl EGL m)
    else()
        find_path(LNV_EGL_INCLUDE_DIR EGL/egl.h)
        find_library(LNV_EGL_LIBRARY EGL)
        mark_as_advanced(LNV_EGL_INCLUDE_DIR LNV_EGL_LIBRARY)
        if(LNV_EGL_INCLUDE_DIR AND LNV_EGL_LIBRARY)
            set(_lnv_host_gl ${LNV_EGL_LIBRARY} m)
        else()
            message(STATUS "embed-gles3 is left out: there are no EGL headers here (libegl-dev)")
        endif()
    endif()
endif()
if(_lnv_host_gl)
    add_executable(embed-gles3 embed-gles3/main.c)
    target_link_libraries(embed-gles3 PRIVATE Lunivect::GPU ${_lnv_host_gl})
    lnv_apply_defaults(embed-gles3)
    if(LNV_BUILD_TESTS AND NOT ANDROID)
        add_test(NAME example.embed_gles3 COMMAND embed-gles3)
        # 77: no OpenGL 3.3, as on a Windows without a driver for the graphics card.
        set_tests_properties(example.embed_gles3 PROPERTIES TIMEOUT 120 LABELS "unit" SKIP_RETURN_CODE 77
            ENVIRONMENT "LIBGL_ALWAYS_SOFTWARE=1")
    endif()
endif()

# hello-ui: App + UI, pure UI window (callbacks.frame = NULL, needs a display).
if(TARGET Lunivect::App AND TARGET Lunivect::UI)
    add_executable(hello-ui hello-ui/main.c)
    target_link_libraries(hello-ui PRIVATE Lunivect::App)
    if(NOT WIN32)
        target_link_libraries(hello-ui PRIVATE m)
    endif()
    lnv_apply_defaults(hello-ui)
    lnv_test_drag_zero_link(hello-ui)
    if(LNV_BUILD_TESTS AND TARGET SDL3::SDL3-static)
        if(APPLE)
            add_test(NAME example.hello_ui COMMAND hello-ui --frames 10)
        else()
            add_test(NAME example.hello_ui COMMAND hello-ui --frames 10 --software)
        endif()
        set_tests_properties(example.hello_ui PROPERTIES TIMEOUT 120 LABELS "conformance")
    endif()
endif()

# embed-ui: host-driven offscreen UI loop WITHOUT Platform or App (04-modules §3, T2-APP-02).
if(TARGET Lunivect::UI)
    add_executable(embed-ui embed-ui/main.c)
    target_link_libraries(embed-ui PRIVATE Lunivect::UI)
    if(NOT WIN32)
        target_link_libraries(embed-ui PRIVATE m)
    endif()
    lnv_apply_defaults(embed-ui)
    if(LNV_BUILD_TESTS AND NOT ANDROID)
        if(APPLE)
            add_test(NAME example.embed_ui COMMAND embed-ui --frames 3)
        else()
            add_test(NAME example.embed_ui COMMAND embed-ui --frames 3 --software)
        endif()
        set_tests_properties(example.embed_ui PROPERTIES TIMEOUT 120 LABELS "unit")
    endif()
endif()

# widget-test-host: tests of widgets without a window. host.h and host.c are meant to be copied into other projects.
if(TARGET Lunivect::UI AND TARGET Lunivect::Image)
    add_executable(widget-test-host widget-test-host/host_test.c widget-test-host/host.c widget-test-host/host.h)
    target_link_libraries(widget-test-host PRIVATE Lunivect::UI Lunivect::Image)
    if(NOT WIN32)
        target_link_libraries(widget-test-host PRIVATE m)
    endif()
    lnv_apply_defaults(widget-test-host)
    if(LNV_BUILD_TESTS AND NOT ANDROID)
        add_test(NAME example.widget_test_host COMMAND widget-test-host)
        set_tests_properties(example.widget_test_host PROPERTIES TIMEOUT 120 LABELS "unit")
    endif()
endif()

# ios-app: an Xcode project of its own (docs/guides/09-ios-app.md). Its page can be looked at without iOS.
if(TARGET Lunivect::App AND TARGET Lunivect::UI AND TARGET Lunivect::Image AND NOT IOS AND NOT ANDROID)
    add_executable(ios-app-page ios-app/page_test.c widget-test-host/host.c widget-test-host/host.h)
    target_include_directories(ios-app-page PRIVATE widget-test-host)
    target_link_libraries(ios-app-page PRIVATE Lunivect::App Lunivect::UI Lunivect::Image)
    if(NOT WIN32)
        target_link_libraries(ios-app-page PRIVATE m)
    endif()
    lnv_apply_defaults(ios-app-page)
    if(LNV_BUILD_TESTS)
        add_test(NAME example.ios_app_page COMMAND ios-app-page)
        set_tests_properties(example.ios_app_page PROPERTIES TIMEOUT 120 LABELS "unit")
    endif()
endif()

# android-app: a Gradle project of its own that uses the AAR (docs/guides/10-android-app.md). Here its C code is only compiled.
if(ANDROID AND TARGET Lunivect::App AND TARGET Lunivect::UI AND TARGET Lunivect::Media AND TARGET lnv_agdk)
    add_library(lnv_android_app_examples OBJECT)
    foreach(program hello player permission)
        set_property(SOURCE android-app/${program}/src/main/cpp/main.c APPEND PROPERTY COMPILE_DEFINITIONS "lnv_android_main=lnv_android_main_${program}")
        target_sources(lnv_android_app_examples PRIVATE android-app/${program}/src/main/cpp/main.c)
    endforeach()
    target_link_libraries(lnv_android_app_examples PRIVATE Lunivect::App Lunivect::UI Lunivect::Media lnv_agdk)   # GameActivity.h
    lnv_apply_defaults(lnv_android_app_examples)
endif()

# custom-widget: LogView, a widget of an application for ten million lines, used in a layout, with its test.
if(TARGET Lunivect::Layout)
    add_executable(custom-widget custom-widget/log_view_test.c custom-widget/log_view.c custom-widget/log_view.h
        widget-test-host/host.c widget-test-host/host.h)
    target_link_libraries(custom-widget PRIVATE Lunivect::Layout)
    if(NOT WIN32)
        target_link_libraries(custom-widget PRIVATE m)
    endif()
    lnv_apply_defaults(custom-widget)
    if(LNV_BUILD_TESTS AND NOT ANDROID)
        add_test(NAME example.custom_widget COMMAND custom-widget --res-dir "${CMAKE_CURRENT_SOURCE_DIR}/custom-widget")
        set_tests_properties(example.custom_widget PROPERTIES TIMEOUT 120 LABELS "unit")
    endif()
endif()

# drag-out-demo: manual outgoing OS drag-and-drop demo (Win32 OLE / macOS Cocoa / Linux X11 & Wayland).
if(TARGET Lunivect::App AND TARGET SDL3::SDL3-static AND NOT ANDROID)
    add_executable(drag-out-demo drag-out-demo/main.c)
    target_link_libraries(drag-out-demo PRIVATE Lunivect::App)
    if(WIN32)
        target_compile_definitions(drag-out-demo PRIVATE _CRT_SECURE_NO_WARNINGS)
    endif()
    lnv_apply_defaults(drag-out-demo)
endif()

# material-demo: the materials that the system draws under a window (RFC-0054). For looking at; not a test.
if(TARGET Lunivect::App AND TARGET SDL3::SDL3-static AND NOT ANDROID)
    add_executable(material-demo material-demo/main.c)
    target_link_libraries(material-demo PRIVATE Lunivect::App)
    lnv_apply_defaults(material-demo)
endif()

# dock-demo: the tabs of a DockSpace, which are dragged (RFC-0023 §2.7). For looking at; not a test.
if(TARGET Lunivect::App AND TARGET SDL3::SDL3-static AND NOT ANDROID)
    add_executable(dock-demo dock-demo/main.c)
    target_link_libraries(dock-demo PRIVATE Lunivect::App)
    lnv_apply_defaults(dock-demo)
endif()

# color-demo: a window with the colours and the light of its display (RFC-0055). For looking at; not a test.
if(TARGET Lunivect::App AND TARGET SDL3::SDL3-static AND NOT ANDROID)
    add_executable(color-demo color-demo/main.c)
    target_link_libraries(color-demo PRIVATE Lunivect::App)
    if(NOT WIN32)
        target_link_libraries(color-demo PRIVATE m)
    endif()
    lnv_apply_defaults(color-demo)
endif()

# svg-demo: SVG files that are dropped on the window, and what was left out of them (RFC-0056). For looking at; not a test.
if(TARGET Lunivect::App AND TARGET Lunivect::Ext::Svg AND TARGET SDL3::SDL3-static AND NOT ANDROID)
    add_executable(svg-demo svg-demo/main.c)
    target_link_libraries(svg-demo PRIVATE Lunivect::App Lunivect::Ext::Svg)
    if(NOT WIN32)
        target_link_libraries(svg-demo PRIVATE m)
    endif()
    lnv_apply_defaults(svg-demo)
endif()

# model-viewer: a glTF or OBJ file that is dropped on the window, in a Viewport3D (RFC-0024). For looking at; not a test.
if(TARGET Lunivect::App AND TARGET Lunivect::Ext::Viewport3D AND TARGET Lunivect::Ext::ModelImport AND TARGET SDL3::SDL3-static AND NOT ANDROID)
    add_executable(model-viewer model-viewer/main.c)
    target_link_libraries(model-viewer PRIVATE Lunivect::App Lunivect::Ext::Viewport3D Lunivect::Ext::ModelImport)
    if(NOT WIN32)
        target_link_libraries(model-viewer PRIVATE m)
    endif()
    lnv_apply_defaults(model-viewer)
endif()

# machine-demo: a play button, pull to refresh, a like and a submit button, each a state machine in a layout (RFC-0058). For looking at;
# not a test. The layout is in the program: embed.cmake writes it as an array.
if(TARGET Lunivect::App AND TARGET Lunivect::Layout AND TARGET SDL3::SDL3-static AND NOT ANDROID)
    set(_machine_demo "${CMAKE_CURRENT_SOURCE_DIR}/machine-demo")
    set(_machine_inc "${CMAKE_CURRENT_BINARY_DIR}/machine-demo-gen/machine-demo.lnvl.inc")
    add_custom_command(OUTPUT "${_machine_inc}"
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${CMAKE_CURRENT_BINARY_DIR}/machine-demo-gen"
        COMMAND "${CMAKE_COMMAND}" "-DIN=${_machine_demo}/machine-demo.lnvl" "-DOUT=${_machine_inc}" -P "${_machine_demo}/embed.cmake"
        DEPENDS "${_machine_demo}/machine-demo.lnvl" "${_machine_demo}/embed.cmake"
        VERBATIM)
    add_executable(machine-demo machine-demo/main.c "${_machine_inc}")
    target_include_directories(machine-demo PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/machine-demo-gen")
    target_link_libraries(machine-demo PRIVATE Lunivect::App Lunivect::Layout)
    if(NOT WIN32)
        target_link_libraries(machine-demo PRIVATE m)
    endif()
    lnv_apply_defaults(machine-demo)
endif()

# photo-folder: the pictures of a folder, with everything that a program on a desktop needs around them: files, settings, undo, the trash, a
# hotkey. Meant for reading. Everything but the window is a library, and the test goes through all of it without one.
if(TARGET Lunivect::App AND TARGET Lunivect::Layout AND TARGET Lunivect::Image AND TARGET SDL3::SDL3-static AND NOT ANDROID)
    set(_photo_folder "${CMAKE_CURRENT_SOURCE_DIR}/photo-folder")
    set(_photo_inc "${CMAKE_CURRENT_BINARY_DIR}/photo-folder-gen/photo-folder.lnvl.inc")
    add_custom_command(OUTPUT "${_photo_inc}"
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${CMAKE_CURRENT_BINARY_DIR}/photo-folder-gen"
        COMMAND "${CMAKE_COMMAND}" "-DIN=${_photo_folder}/photo-folder.lnvl" "-DOUT=${_photo_inc}" -P "${CMAKE_CURRENT_SOURCE_DIR}/machine-demo/embed.cmake"
        DEPENDS "${_photo_folder}/photo-folder.lnvl" "${CMAKE_CURRENT_SOURCE_DIR}/machine-demo/embed.cmake"
        VERBATIM)
    add_library(lunivect_photo_folder STATIC photo-folder/photos.c "${_photo_inc}")
    target_include_directories(lunivect_photo_folder PUBLIC photo-folder PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/photo-folder-gen")
    target_link_libraries(lunivect_photo_folder PUBLIC Lunivect::Layout Lunivect::Platform Lunivect::Image)
    lnv_apply_defaults(lunivect_photo_folder)
    # Its name, its version and its icon. `cmake --install <build> --component photo-folder --prefix <folder>` makes what others can run.
    lnv_add_app(photo-folder
        SOURCES photo-folder/main.c
        ID org.lunivect.photofolder  NAME "图片文件夹"  VERSION 1.0.0
        ICON photo-folder/photo-folder.svg  COPYRIGHT "2027 The Lunivect authors"  DEVELOPER "Lunivect"  LICENSE MIT
        DESCRIPTION "看一个文件夹里的图片"  CATEGORY Graphics  FILE_TYPES png jpg jpeg webp gif
        INSTALL_EXCLUDE_FROM_ALL)
    target_link_libraries(photo-folder PRIVATE lunivect_photo_folder Lunivect::App)
    lnv_apply_defaults(photo-folder)
    if(LNV_BUILD_TESTS)
        set(_lnv_tests "${PROJECT_SOURCE_DIR}/tests")
        add_executable(lnv_photo_folder_tests "${_lnv_tests}/apps/test_photo_folder.c" "${_lnv_tests}/golden/golden.c" "${_lnv_tests}/unit/files_fixture.c"
            "${_lnv_tests}/unit/lnv_test_runner.c")
        target_include_directories(lnv_photo_folder_tests PRIVATE "${_lnv_tests}/unit" "${_lnv_tests}/golden")
        target_link_libraries(lnv_photo_folder_tests PRIVATE lunivect_photo_folder)
        target_compile_definitions(lnv_photo_folder_tests PRIVATE _CRT_SECURE_NO_WARNINGS
            LNV_GOLDEN_REF_DIR="${_lnv_tests}/golden/ref" LNV_GOLDEN_OUT_DIR="${CMAKE_BINARY_DIR}/golden-out")
        # WARP, lavapipe (or llvmpipe), and the graphics card of a Mac.
        if(LNV_GPU_D3D11 OR LNV_GPU_METAL OR (LNV_GPU_VULKAN AND NOT WIN32))
            target_compile_definitions(lnv_photo_folder_tests PRIVATE LNV_PHOTO_FOLDER_DRAWS=1)
        endif()
        if(NOT WIN32)
            target_link_libraries(lnv_photo_folder_tests PRIVATE m)
        endif()
        lnv_apply_defaults(lnv_photo_folder_tests)
        add_test(NAME example.photo_folder COMMAND lnv_photo_folder_tests photo_folder.)
        set_tests_properties(example.photo_folder PROPERTIES TIMEOUT 120 LABELS "unit")
    endif()
endif()

# device-test: what a phone or a tablet does with Lunivect, for people who have the device but no computer with it (T7-IOS-01). On iOS
# tools/ios/package_app.py makes the application of it, on Android the Gradle project in device-test/android; elsewhere the program is there
# to be compiled, and tests/apps/test_device_test.c draws its pages.
if(TARGET Lunivect::App AND TARGET Lunivect::Layout AND TARGET Lunivect::Audio AND TARGET Lunivect::Media)
    set(_device_test "${CMAKE_CURRENT_SOURCE_DIR}/device-test")
    set(_device_inc "${CMAKE_CURRENT_BINARY_DIR}/device-test-gen/device-test.lnvl.inc")
    add_custom_command(OUTPUT "${_device_inc}"
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${CMAKE_CURRENT_BINARY_DIR}/device-test-gen"
        COMMAND "${CMAKE_COMMAND}" "-DIN=${_device_test}/device-test.lnvl" "-DOUT=${_device_inc}" -P "${CMAKE_CURRENT_SOURCE_DIR}/machine-demo/embed.cmake"
        DEPENDS "${_device_test}/device-test.lnvl" "${CMAKE_CURRENT_SOURCE_DIR}/machine-demo/embed.cmake"
        VERBATIM)
    add_library(lunivect_device_test STATIC device-test/pages.c device-test/typing.c device-test/system.c device-test/sound.c
        device-test/color.c device-test/film.c device-test/voice.c device-test/desk.c device-test/report.c "${_device_inc}")
    target_include_directories(lunivect_device_test PUBLIC device-test PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/device-test-gen")
    target_link_libraries(lunivect_device_test PUBLIC Lunivect::Layout Lunivect::Platform Lunivect::Audio Lunivect::Media)
    if(WIN32)
        target_compile_definitions(lunivect_device_test PRIVATE _CRT_SECURE_NO_WARNINGS)
    else()
        target_link_libraries(lunivect_device_test PRIVATE m)
    endif()
    lnv_apply_defaults(lunivect_device_test)
    set(_device_program device-test/main.c device-test/measure.c device-test/typing_steps.c device-test/typing_delete.c device-test/typing_probe.c
        device-test/system_steps.c device-test/sound_steps.c device-test/color_steps.c device-test/voice_steps.c)
    if(ANDROID AND TARGET Lunivect::AndroidEntry AND TARGET lunivect_frame_bench)
        # What GameActivity's Java side loads. The entry and what Java calls are not called from C: they are kept by name.
        add_library(lnv_device_test SHARED ${_device_program} device-test/device_android.c device-test/film_android.c)
        target_link_libraries(lnv_device_test PRIVATE lunivect_device_test lunivect_frame_bench Lunivect::App Lunivect::AndroidEntry lnv_agdk
            android log mediandk m)
        target_link_options(lnv_device_test PRIVATE "-Wl,-u,GameActivity_onCreate"
            "-Wl,-u,Java_com_google_androidgamesdk_GameActivity_initializeNativeCode" "-Wl,-u,JNI_OnLoad" "-Wl,-z,max-page-size=16384")
        lnv_apply_defaults(lnv_device_test)
    elseif((IOS OR TARGET SDL3::SDL3-static) AND NOT ANDROID AND TARGET lunivect_frame_bench)
        add_executable(device-test ${_device_program})
        target_link_libraries(device-test PRIVATE lunivect_device_test lunivect_frame_bench Lunivect::App)
        if(IOS)
            target_sources(device-test PRIVATE device-test/device_ios.m device-test/device_apple.m device-test/film_apple.m device-test/plain_ios.m)
            set_source_files_properties(device-test/device_ios.m device-test/device_apple.m device-test/film_apple.m device-test/plain_ios.m
                PROPERTIES COMPILE_OPTIONS "-fno-objc-arc")
            target_link_libraries(device-test PRIVATE "-framework UIKit" "-framework QuartzCore" "-framework Foundation" "-framework CoreGraphics"
                "-framework AVFoundation" "-framework CoreMedia" "-framework CoreVideo" "-framework VideoToolbox")
        else()
            target_sources(device-test PRIVATE device-test/desk_program.c device-test/device_other.c)
        endif()
        if(APPLE AND NOT IOS)
            # tools/macos/package_mac.py makes the application for somebody with a Mac of it.
            target_sources(device-test PRIVATE device-test/device_macos.m device-test/device_apple.m device-test/film_apple.m)
            set_source_files_properties(device-test/device_macos.m device-test/device_apple.m device-test/film_apple.m PROPERTIES COMPILE_OPTIONS "-fno-objc-arc")
            target_link_libraries(device-test PRIVATE "-framework AppKit" "-framework QuartzCore" "-framework Foundation" "-framework CoreGraphics"
                "-framework AVFoundation" "-framework CoreMedia" "-framework CoreVideo" "-framework VideoToolbox" "-framework MediaPlayer")
        endif()
        lnv_apply_defaults(device-test)
    endif()
    if(LNV_BUILD_TESTS AND NOT ANDROID)
        set(_lnv_tests "${PROJECT_SOURCE_DIR}/tests")
        add_executable(lnv_device_test_tests "${_lnv_tests}/apps/test_device_test.c" device-test/voice_steps.c device-test/color_steps.c "${_lnv_tests}/golden/golden.c"
            "${_lnv_tests}/unit/files_fixture.c" "${_lnv_tests}/unit/lnv_test_runner.c"
            "${PROJECT_SOURCE_DIR}/src/app/a11y_name.c" "${PROJECT_SOURCE_DIR}/src/app/a11y_tree.c"      # in App, but not on a desktop
            "${PROJECT_SOURCE_DIR}/benchmarks/app/bench_arguments.c" "${PROJECT_SOURCE_DIR}/benchmarks/app/frame_pace.c")
        target_include_directories(lnv_device_test_tests PRIVATE "${PROJECT_SOURCE_DIR}/benchmarks/app" "${_lnv_tests}/unit" "${_lnv_tests}/golden" "${PROJECT_SOURCE_DIR}/src/app")
        target_link_libraries(lnv_device_test_tests PRIVATE lunivect_device_test)
        target_compile_definitions(lnv_device_test_tests PRIVATE _CRT_SECURE_NO_WARNINGS
            LNV_GOLDEN_REF_DIR="${_lnv_tests}/golden/ref" LNV_GOLDEN_OUT_DIR="${CMAKE_BINARY_DIR}/golden-out")
        if(LNV_GPU_D3D11)
            target_compile_definitions(lnv_device_test_tests PRIVATE LNV_DEVICE_TEST_DRAWS=1)    # a device in software, on every Windows
        endif()
        if(NOT WIN32)
            target_link_libraries(lnv_device_test_tests PRIVATE m)
        endif()
        lnv_apply_defaults(lnv_device_test_tests)
        add_test(NAME example.device_test COMMAND lnv_device_test_tests device_test.)
        set_tests_properties(example.device_test PROPERTIES TIMEOUT 120 LABELS "unit")
    endif()
endif()
# layout-demo: Layout v1 dual-path (.lnvl + .lnvlb) loader, bindings, and hot reload (T3-LAY-03).
if(TARGET Lunivect::Layout)
    add_executable(layout-demo layout-demo/main.c)
    target_link_libraries(layout-demo PRIVATE Lunivect::Layout)
    if(NOT WIN32)
        target_link_libraries(layout-demo PRIVATE m)
    endif()
    lnv_apply_defaults(layout-demo)
    lnv_test_drag_zero_link(layout-demo READS_LAYOUTS)
    if(LNV_BUILD_TESTS AND NOT ANDROID)
        add_test(NAME example.layout_demo
            COMMAND layout-demo --res-dir "${CMAKE_CURRENT_SOURCE_DIR}/layout-demo")
        set_tests_properties(example.layout_demo PROPERTIES TIMEOUT 60 LABELS "unit")
    endif()
endif()
