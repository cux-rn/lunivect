/*
 * Lunivect UI core tests entry point (T2-UI-01, RFC-0011).
 * SPDX-License-Identifier: MIT
 */
#include "lnv_test.h"

LNV_DECLARE_SUITE(ui_core)
LNV_DECLARE_SUITE(ui_style)
LNV_DECLARE_SUITE(ui_layout)

static const LnvTestSuiteRef g_suites[] = {
    LNV_SUITE_REF(ui_core),
    LNV_SUITE_REF(ui_style),
    LNV_SUITE_REF(ui_layout),
};

int main(int argc, char **argv)
{
    return lnv_test_run(g_suites, sizeof(g_suites) / sizeof(g_suites[0]), argc, argv);
}
