/*
 * Lunivect tests - Ext::Viewport3D test runner entry point.
 * SPDX-License-Identifier: MIT
 */
#include "lnv_test.h"

LNV_DECLARE_SUITE(viewport3d)

static const LnvTestSuiteRef g_suites[] = {
    LNV_SUITE_REF(viewport3d),
};

int main(int argc, char **argv)
{
    return lnv_test_run(g_suites, sizeof(g_suites) / sizeof(g_suites[0]), argc, argv);
}
