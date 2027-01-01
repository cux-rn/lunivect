/*
 * Lunivect - Platform tests entry point: the host backend everywhere, and the SDL3 conformance
 * suite (T1-PLAT-02) where SDL3 is built.
 * Usage: lnv_platform_tests [--list] [prefix ...]
 * SPDX-License-Identifier: MIT
 */
#include "lnv_test.h"

LNV_DECLARE_SUITE(platform_host)
LNV_DECLARE_SUITE(clip_formats)
LNV_DECLARE_SUITE(clip_offer)
LNV_DECLARE_SUITE(transfer_unix)
LNV_DECLARE_SUITE(platform_fswatch)
LNV_DECLARE_SUITE(platform_date_style)
LNV_DECLARE_SUITE(platform_folders)
LNV_DECLARE_SUITE(platform_trash)
LNV_DECLARE_SUITE(platform_collate)
LNV_DECLARE_SUITE(platform_hotkeys)
LNV_DECLARE_SUITE(window_material)
LNV_DECLARE_SUITE(window_color)
LNV_DECLARE_SUITE(mobile_input)
LNV_DECLARE_SUITE(mobile_system)
LNV_DECLARE_SUITE(platform_file)
LNV_DECLARE_SUITE(mobile_text)
LNV_DECLARE_SUITE(mobile_window)
#if defined(LNV_TEST_PLATFORM_IOS)
LNV_DECLARE_SUITE(ios_files)
#endif
#if defined(LNV_TEST_PLATFORM_SDL3)
LNV_DECLARE_SUITE(platform_sdl3)
LNV_DECLARE_SUITE(platform_hotkeys_sdl3)
#  if defined(__linux__) && !defined(__ANDROID__)
LNV_DECLARE_SUITE(x11_transfer)
LNV_DECLARE_SUITE(x11_activation)
LNV_DECLARE_SUITE(wayland_transfer)
#  endif
#endif
#if defined(LNV_TEST_PLATFORM_COCOA)
LNV_DECLARE_SUITE(window_cocoa)
LNV_DECLARE_SUITE(drag_cocoa)
LNV_DECLARE_SUITE(open_cocoa)
#endif

static const LnvTestSuiteRef g_suites[] = {
    LNV_SUITE_REF(platform_host),
    LNV_SUITE_REF(clip_formats),
    LNV_SUITE_REF(clip_offer),
    LNV_SUITE_REF(transfer_unix),
    LNV_SUITE_REF(platform_fswatch),
    LNV_SUITE_REF(platform_date_style),
    LNV_SUITE_REF(platform_folders),
    LNV_SUITE_REF(platform_trash),
    LNV_SUITE_REF(platform_collate),
    LNV_SUITE_REF(platform_hotkeys),
    LNV_SUITE_REF(window_material),
    LNV_SUITE_REF(window_color),
    LNV_SUITE_REF(mobile_input),
    LNV_SUITE_REF(mobile_system),
    LNV_SUITE_REF(platform_file),
    LNV_SUITE_REF(mobile_text),
    LNV_SUITE_REF(mobile_window),
#if defined(LNV_TEST_PLATFORM_IOS)
    LNV_SUITE_REF(ios_files),
#endif
#if defined(LNV_TEST_PLATFORM_SDL3)
    LNV_SUITE_REF(platform_sdl3),
    LNV_SUITE_REF(platform_hotkeys_sdl3),
#  if defined(__linux__) && !defined(__ANDROID__)
    LNV_SUITE_REF(x11_transfer),
    LNV_SUITE_REF(x11_activation),
    LNV_SUITE_REF(wayland_transfer),
#  endif
#endif
#if defined(LNV_TEST_PLATFORM_COCOA)
    LNV_SUITE_REF(window_cocoa),
    LNV_SUITE_REF(drag_cocoa),
    LNV_SUITE_REF(open_cocoa),
#endif
};

int main(int argc, char **argv)
{
    return lnv_test_run(g_suites, sizeof(g_suites) / sizeof(g_suites[0]), argc, argv);
}
