# What bench-frame-parts, examples/device-test (iOS) and benchmarks/android share: scenes of an application in a window of LnvApp, and the
# effects of Render2D into a texture (T6-RFC-05, T7-IOS-01).
# SPDX-License-Identifier: MIT

if(TARGET Lunivect::App AND TARGET Lunivect::Ext::Viewport3D)
    add_library(lunivect_frame_bench STATIC EXCLUDE_FROM_ALL bench_arguments.c bench_session.c frame_pace.c frame_scenes.c frame_window.c ../render2d/bench_render2d_filters.c)
    target_include_directories(lunivect_frame_bench PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}" "${CMAKE_CURRENT_SOURCE_DIR}/../render2d")
    target_compile_definitions(lunivect_frame_bench PRIVATE BENCH_FILTERS_LIBRARY=1)
    target_link_libraries(lunivect_frame_bench PUBLIC Lunivect::Ext::Viewport3D Lunivect::App Lunivect::UI Lunivect::Render2D Lunivect::Text)
    if(TARGET lunivect_gallery_ui)
        target_link_libraries(lunivect_frame_bench PUBLIC lunivect_gallery_ui)
    else()      # without LNV_BUILD_APPS
        set(_gallery "${PROJECT_SOURCE_DIR}/apps/gallery")
        target_sources(lunivect_frame_bench PRIVATE "${_gallery}/gallery_pages.c" "${_gallery}/gallery_icons.c" "${_gallery}/gallery_pictures.c")
        target_include_directories(lunivect_frame_bench PUBLIC "${_gallery}")
    endif()
    if(WIN32)
        target_compile_definitions(lunivect_frame_bench PRIVATE _CRT_SECURE_NO_WARNINGS)
    else()
        target_link_libraries(lunivect_frame_bench PRIVATE m)
    endif()
    lnv_apply_defaults(lunivect_frame_bench)
endif()
