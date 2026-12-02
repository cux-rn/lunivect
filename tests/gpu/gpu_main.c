/*
 * Lunivect - GPU common layer tests entry point.
 * Usage: lnv_gpu_tests [--list] [prefix ...]
 * SPDX-License-Identifier: MIT
 */
#include "lnv_test.h"

LNV_DECLARE_SUITE(gpu_validate)
LNV_DECLARE_SUITE(gpu_frames)
#if defined(LNV_TEST_D3D11)
LNV_DECLARE_SUITE(gpu_d3d11)
#endif

static const LnvTestSuiteRef g_suites[] = {
    LNV_SUITE_REF(gpu_validate),
    LNV_SUITE_REF(gpu_frames),
#if defined(LNV_TEST_D3D11)
    LNV_SUITE_REF(gpu_d3d11),
#endif
};

int main(int argc, char **argv)
{
    return lnv_test_run(g_suites, sizeof(g_suites) / sizeof(g_suites[0]), argc, argv);
}
