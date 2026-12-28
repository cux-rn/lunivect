/*
 * Lunivect - GPU tests entry point (common layer, and the built-in backends compiled in).
 * Usage: lnv_gpu_tests [--list] [prefix ...]
 * SPDX-License-Identifier: MIT
 */
#include "lnv_test.h"

LNV_DECLARE_SUITE(gpu_validate)
LNV_DECLARE_SUITE(gpu_frames)
#if defined(LNV_TEST_D3D11)
LNV_DECLARE_SUITE(gpu_d3d11)
LNV_DECLARE_SUITE(gpu_render_d3d11)
#endif
#if defined(LNV_TEST_D3D12)
LNV_DECLARE_SUITE(gpu_d3d12)
LNV_DECLARE_SUITE(gpu_render_d3d12)
#endif
#if defined(LNV_TEST_VULKAN)
LNV_DECLARE_SUITE(gpu_vulkan)
LNV_DECLARE_SUITE(gpu_render_vulkan)
#endif
#if defined(LNV_TEST_SWAPCHAIN_COLOR)
LNV_DECLARE_SUITE(gpu_swapchain_color)
#endif
#if defined(LNV_TEST_METAL)
LNV_DECLARE_SUITE(gpu_metal)
LNV_DECLARE_SUITE(gpu_render_metal)
#endif
#if defined(LNV_TEST_GLES3)
LNV_DECLARE_SUITE(gpu_gles3)
LNV_DECLARE_SUITE(gpu_render_gles3)
#endif

static const LnvTestSuiteRef g_suites[] = {
    LNV_SUITE_REF(gpu_validate),
    LNV_SUITE_REF(gpu_frames),
#if defined(LNV_TEST_D3D11)
    LNV_SUITE_REF(gpu_d3d11),
    LNV_SUITE_REF(gpu_render_d3d11),
#endif
#if defined(LNV_TEST_D3D12)
    LNV_SUITE_REF(gpu_d3d12),
    LNV_SUITE_REF(gpu_render_d3d12),
#endif
#if defined(LNV_TEST_VULKAN)
    LNV_SUITE_REF(gpu_vulkan),
    LNV_SUITE_REF(gpu_render_vulkan),
#endif
#if defined(LNV_TEST_SWAPCHAIN_COLOR)
    LNV_SUITE_REF(gpu_swapchain_color),
#endif
#if defined(LNV_TEST_METAL)
    LNV_SUITE_REF(gpu_metal),
    LNV_SUITE_REF(gpu_render_metal),
#endif
#if defined(LNV_TEST_GLES3)
    LNV_SUITE_REF(gpu_gles3),
    LNV_SUITE_REF(gpu_render_gles3),
#endif
};

int main(int argc, char **argv)
{
    return lnv_test_run(g_suites, sizeof(g_suites) / sizeof(g_suites[0]), argc, argv);
}
