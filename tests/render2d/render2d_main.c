/*
 * Lunivect Render2D tests entry point.
 * SPDX-License-Identifier: MIT
 */
#include "lnv_test.h"

#if defined(LNV_TEST_D3D11)
LNV_DECLARE_SUITE(render2d_d3d11)
#endif
#if defined(LNV_TEST_VULKAN)
LNV_DECLARE_SUITE(render2d_vulkan)
#endif
#if defined(LNV_TEST_METAL)
LNV_DECLARE_SUITE(render2d_metal)
#endif

static const LnvTestSuiteRef g_suites[] = {
#if defined(LNV_TEST_D3D11)
    LNV_SUITE_REF(render2d_d3d11),
#endif
#if defined(LNV_TEST_VULKAN)
    LNV_SUITE_REF(render2d_vulkan),
#endif
#if defined(LNV_TEST_METAL)
    LNV_SUITE_REF(render2d_metal),
#endif
};

int main(int argc, char **argv)
{
    return lnv_test_run(g_suites, sizeof(g_suites) / sizeof(g_suites[0]), argc, argv);
}
