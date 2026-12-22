# Manual acceptance programs. They need a person (or take over the mouse), so ctest never runs them.
if(WIN32 AND TARGET Lunivect::GPU AND TARGET Lunivect::Platform AND TARGET SDL3::SDL3-static)
    add_executable(lnv_manual_drag_resize win32_drag_resize.cpp)
    target_link_libraries(lnv_manual_drag_resize PRIVATE Lunivect::Platform Lunivect::GPU d3d11 dxgi dxguid user32 gdi32)
    target_compile_definitions(lnv_manual_drag_resize PRIVATE _CRT_SECURE_NO_WARNINGS)
    lnv_apply_defaults(lnv_manual_drag_resize)
endif()
