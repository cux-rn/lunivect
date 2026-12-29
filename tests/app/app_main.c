/*
 * Lunivect - App tests entry point (T1-APP-01).
 * Usage: lnv_app_tests [--list] [prefix ...]
 * SPDX-License-Identifier: MIT
 */
#include "lnv_test.h"

LNV_DECLARE_SUITE(app)
LNV_DECLARE_SUITE(app_drag)
LNV_DECLARE_SUITE(app_menu)
LNV_DECLARE_SUITE(app_menu_windows)
LNV_DECLARE_SUITE(app_material)
LNV_DECLARE_SUITE(app_color)
LNV_DECLARE_SUITE(app_ios)

static const LnvTestSuiteRef g_suites[] = {
    LNV_SUITE_REF(app),
    LNV_SUITE_REF(app_drag),
    LNV_SUITE_REF(app_menu),
    LNV_SUITE_REF(app_menu_windows),
    LNV_SUITE_REF(app_material),
    LNV_SUITE_REF(app_color),
    LNV_SUITE_REF(app_ios),
};

int main(int argc, char **argv)
{
    return lnv_test_run(g_suites, sizeof(g_suites) / sizeof(g_suites[0]), argc, argv);
}
