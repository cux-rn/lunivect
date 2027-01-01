# Lunivect::Platform - windows, events, input methods, clipboard, file dialogs (T1-PLAT-01, RFC-0002)
# SPDX-License-Identifier: MIT

set(LNV_PLATFORM_SOURCES
    platform.c
    app_id.c
    locale.c
    date_style.c
    system_prefs.c
    tray.c
    drag_out.c
    app_menu.c
    media_controls.c
    hotkeys.c
    single_instance.c
    clipboard_bmp.c
    clip_formats.c
    transfer_unix.c
    clipboard_offer.c
    drop_in.c
    fs_watch.c
    folders.c
    trash.c
    collate.c
    raw_input.c
    window_color.c
    mobile_input.c
    mobile_text.c
    platform_file.c
    mobile_system.c
    mobile_window.c
    backend_host.c)
if(WIN32)
    list(APPEND LNV_PLATFORM_SOURCES raw_input_win32.c win32_formats.c win32_ole.c clipboard_win32.c clipboard_offer_win32.c drop_in_win32.c drag_out_win32.c media_controls_win32.c fs_watch_win32.c trash_win32.c)
elseif(ANDROID)
    list(APPEND LNV_PLATFORM_SOURCES system_prefs_android.c date_style_android.c collate_android.c fs_watch_stub.c window_color_android.c)
elseif(APPLE AND CMAKE_SYSTEM_NAME STREQUAL "iOS")
    list(APPEND LNV_PLATFORM_SOURCES fs_watch_stub.c backend_ios.m ios_keyboard.m ios_pointer.m ios_system.m ios_clipboard.m ios_files.m ios_audio.m clip_types_apple.m media_controls_apple.m window_color_apple.m)
elseif(APPLE)
    list(APPEND LNV_PLATFORM_SOURCES fs_watch_macos.c trash_macos.c)
elseif(UNIX)
    list(APPEND LNV_PLATFORM_SOURCES fs_watch_linux.c dbus_client_linux.c trash_linux.c)
else()
    list(APPEND LNV_PLATFORM_SOURCES fs_watch_stub.c)
endif()
# SDL3 backend wherever third_party/ builds SDL (desktop platforms, LNV_PLATFORM_SDL3).
if(TARGET SDL3::SDL3-static)
    list(APPEND LNV_PLATFORM_SOURCES backend_sdl3.c)
    # Without SDL's fast loops for every pair of pixel formats, its run-length encoding, YUV and software renderer: 380 KB in every
    # program that opens a window. Only the pictures of icons and cursors go through SDL, and the plain loop that stays gives the same pixels
    # (deps.sdl3 looks at them).
    target_compile_definitions(SDL3-static PRIVATE SDL_LEAN_AND_MEAN)
    if(WIN32)
        list(APPEND LNV_PLATFORM_SOURCES system_prefs_win32.c hotkeys_win32.c window_material_win32.c window_color_win32.c)
    elseif(APPLE)
        list(APPEND LNV_PLATFORM_SOURCES clipboard_cocoa.m pasteboard_cocoa.m offer_cocoa.m drop_in_cocoa.m clip_types_apple.m media_controls_apple.m window_color_apple.m window_cocoa.m cursor_cocoa.m system_prefs_cocoa.m drag_out_cocoa.m app_menu_cocoa.m hotkeys_macos.c)
    elseif(UNIX AND NOT ANDROID)
        list(APPEND LNV_PLATFORM_SOURCES dbus_linux_internal.c system_prefs_linux.c media_controls_linux.c x11_hook.c x11_common.c activation_x11.c clipboard_x11.c clipboard_offer_x11.c drop_in_x11.c drag_out_x11.c drag_out_wayland.c clipboard_wayland.c clipboard_offer_wayland.c drop_in_wayland.c hotkeys_x11.c)
    endif()
endif()
# Android GameActivity backend (non-Android builds compile the UNSUPPORTED stub in backend_android.c).
list(APPEND LNV_PLATFORM_SOURCES backend_android.c)
if(ANDROID)
    list(APPEND LNV_PLATFORM_SOURCES android_system.c android_files.c media_controls_android.c)
endif()
list(TRANSFORM LNV_PLATFORM_SOURCES PREPEND "${CMAKE_CURRENT_SOURCE_DIR}/")
set(LNV_PLATFORM_SOURCES ${LNV_PLATFORM_SOURCES} PARENT_SCOPE)   # also compiled into liblunivect (LNV_BUILD_SHARED)

# Settings of the Platform sources, for the static module library and for liblunivect.
# `sdl_link` is how SDL3 is linked: the static module library links SDL3::SDL3-static across both
# build and install interfaces (ADR-0018 §3.2, KI-024: LunivectConfig.cmake loads the private
# pinned SDL3 3.4.22 from lib/lunivect-deps/sdl3 before importing LunivectTargets.cmake);
# liblunivect embeds SDL3 statically with all SDL symbols hidden.
function(lnv_platform_setup target sdl_link)
    target_compile_definitions(${target} PUBLIC LNV_HAS_PLATFORM=1)
    if(WIN32)
        target_link_libraries(${target} PRIVATE ole32 shell32 advapi32)
    elseif(APPLE AND NOT CMAKE_SYSTEM_NAME STREQUAL "iOS")
        target_link_libraries(${target} PRIVATE "-framework CoreServices" "-framework CoreFoundation" "-framework Foundation" "-lobjc")
    elseif(APPLE)
        target_compile_definitions(${target} PRIVATE LNV_PLATFORM_HAS_IOS=1)
        target_link_libraries(${target} PRIVATE "-framework AVFoundation" "-framework CoreFoundation" "-framework CoreGraphics" "-framework Foundation" "-framework QuartzCore"
            "-framework UIKit" "-framework UniformTypeIdentifiers" "-lobjc")
    elseif(UNIX AND NOT ANDROID)
        target_link_libraries(${target} PRIVATE ${CMAKE_DL_LIBS})
    endif()
    if(TARGET SDL3::SDL3-static)
        target_compile_definitions(${target} PRIVATE LNV_PLATFORM_HAS_SDL3=1)
        target_link_libraries(${target} PRIVATE ${sdl_link})
        if(WIN32)
            target_link_libraries(${target} PRIVATE comctl32 dwmapi gdi32 dxgi dxguid)
        elseif(APPLE)
            target_link_libraries(${target} PRIVATE "-framework AppKit" "-framework Carbon" "-framework CoreFoundation" "-framework IOKit" "-weak_framework UniformTypeIdentifiers")
        endif()
    endif()
    if(ANDROID AND TARGET lnv_agdk)
        target_compile_definitions(${target} PRIVATE LNV_PLATFORM_HAS_ANDROID=1)
        target_link_libraries(${target} PRIVATE lnv_agdk android log)
    endif()
endfunction()

add_library(lunivect_platform STATIC ${LNV_PLATFORM_SOURCES})
add_library(Lunivect::Platform ALIAS lunivect_platform)
set_target_properties(lunivect_platform PROPERTIES EXPORT_NAME Platform OUTPUT_NAME lunivect_platform)
target_link_libraries(lunivect_platform PUBLIC Lunivect::Core)
lnv_platform_setup(lunivect_platform "$<BUILD_INTERFACE:SDL3::SDL3-static>;$<INSTALL_INTERFACE:SDL3::SDL3-static>")
lnv_apply_defaults(lunivect_platform)

if(ANDROID AND TARGET lnv_agdk)
    option(LNV_ANDROID_DEFAULT_ENTRY "Export GameActivity_onCreate from Lunivect::AndroidEntry" ON)
    add_library(lunivect_android_entry STATIC backend_android_entry.c)
    add_library(Lunivect::AndroidEntry ALIAS lunivect_android_entry)
    target_compile_definitions(lunivect_android_entry PRIVATE
        LNV_PLATFORM_HAS_ANDROID=1
        LNV_ANDROID_DEFAULT_ENTRY=$<BOOL:${LNV_ANDROID_DEFAULT_ENTRY}>)
    target_link_libraries(lunivect_android_entry PUBLIC Lunivect::Platform PRIVATE lnv_agdk)
    lnv_apply_defaults(lunivect_android_entry)
    install(TARGETS lunivect_android_entry EXPORT LunivectTargets
        ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR})
endif()

install(TARGETS lunivect_platform EXPORT LunivectTargets
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
