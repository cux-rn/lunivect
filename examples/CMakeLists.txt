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

# drag-out-demo: manual outgoing OS drag-and-drop demo (Win32 OLE / macOS Cocoa / Linux X11 & Wayland).
if(TARGET Lunivect::App AND TARGET SDL3::SDL3-static AND NOT ANDROID)
    add_executable(drag-out-demo drag-out-demo/main.c)
    target_link_libraries(drag-out-demo PRIVATE Lunivect::App)
    if(WIN32)
        target_compile_definitions(drag-out-demo PRIVATE _CRT_SECURE_NO_WARNINGS)
    endif()
    lnv_apply_defaults(drag-out-demo)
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
