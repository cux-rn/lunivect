/*
 * Lunivect - App tests entry point (T1-APP-01).
 * Usage: lnv_app_tests [--list] [prefix ...]
 * SPDX-License-Identifier: MIT
 */
#include "lnv_test.h"

LNV_DECLARE_SUITE(app)

static const LnvTestSuiteRef g_suites[] = {
    LNV_SUITE_REF(app),
};

int main(int argc, char **argv)
{
    return lnv_test_run(g_suites, sizeof(g_suites) / sizeof(g_suites[0]), argc, argv);
}
