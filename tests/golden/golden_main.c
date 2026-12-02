/*
 * Lunivect - Golden image tests entry point.
 * Usage: lnv_golden_tests [--list] [prefix ...]
 *   LNV_GOLDEN_UPDATE=1    rewrite the references (review the images before committing them)
 *   LNV_GOLDEN_HARDWARE=1  render on the hardware adapter instead of the software rasterizer
 * SPDX-License-Identifier: MIT
 */
#include "lnv_test.h"

LNV_DECLARE_SUITE(golden_d3d11)

static const LnvTestSuiteRef g_suites[] = {
    LNV_SUITE_REF(golden_d3d11),
};

int main(int argc, char **argv)
{
    return lnv_test_run(g_suites, sizeof(g_suites) / sizeof(g_suites[0]), argc, argv);
}
