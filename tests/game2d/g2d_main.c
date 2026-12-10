/*
 * Lunivect Game2D - unit & headless GPU/Audio test runner (T4-G2D-01, RFC-0020).
 * SPDX-License-Identifier: MIT
 */
#include "lnv_test.h"

LNV_DECLARE_SUITE(game2d)

static const LnvTestSuiteRef g_suites[] = {
    LNV_SUITE_REF(game2d),
};

int main(int argc, char **argv)
{
    return lnv_test_run(g_suites, sizeof(g_suites) / sizeof(g_suites[0]), argc, argv);
}
