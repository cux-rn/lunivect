/*
 * Lunivect - Golden image tests entry point.
 * Usage: lnv_golden_tests [--list] [prefix ...]
 *   LNV_GOLDEN_UPDATE=1    rewrite the references (review the images before committing them)
 *   LNV_GOLDEN_HARDWARE=1  render on the hardware adapter instead of the software rasterizer
 * SPDX-License-Identifier: MIT
 */
#include "lnv_test.h"

LNV_DECLARE_SUITE(golden_common)
#if defined(LNV_GOLDEN_D3D11)
LNV_DECLARE_SUITE(golden_d3d11)
#  if defined(LNV_GOLDEN_RENDER2D)
LNV_DECLARE_SUITE(golden_render2d_d3d11)
LNV_DECLARE_SUITE(golden_styles_d3d11)
LNV_DECLARE_SUITE(golden_effects_d3d11)
LNV_DECLARE_SUITE(golden_wide_d3d11)
#  endif
#  if defined(LNV_GOLDEN_SVG)
LNV_DECLARE_SUITE(golden_svg_d3d11)
#  endif
#  if defined(LNV_GOLDEN_MACHINE)
LNV_DECLARE_SUITE(golden_machine_d3d11)
#  endif
#  if defined(LNV_GOLDEN_UI)
LNV_DECLARE_SUITE(golden_ui_d3d11)
#  endif
#  if defined(LNV_GOLDEN_GAME2D)
LNV_DECLARE_SUITE(golden_game2d_d3d11)
#  endif
#  if defined(LNV_GOLDEN_RENDER3D)
LNV_DECLARE_SUITE(golden_render3d_d3d11)
#  endif
#  if defined(LNV_GOLDEN_SCENE3D)
LNV_DECLARE_SUITE(golden_scene3d_d3d11)
#  endif
#  if defined(LNV_GOLDEN_VIEWPORT3D)
LNV_DECLARE_SUITE(golden_viewport3d_d3d11)
#  endif
#endif
#if defined(LNV_GOLDEN_D3D12)
LNV_DECLARE_SUITE(golden_d3d12)
#  if defined(LNV_GOLDEN_RENDER2D)
LNV_DECLARE_SUITE(golden_render2d_d3d12)
LNV_DECLARE_SUITE(golden_styles_d3d12)
LNV_DECLARE_SUITE(golden_effects_d3d12)
LNV_DECLARE_SUITE(golden_wide_d3d12)
#  endif
#  if defined(LNV_GOLDEN_SVG)
LNV_DECLARE_SUITE(golden_svg_d3d12)
#  endif
#  if defined(LNV_GOLDEN_MACHINE)
LNV_DECLARE_SUITE(golden_machine_d3d12)
#  endif
#  if defined(LNV_GOLDEN_UI)
LNV_DECLARE_SUITE(golden_ui_d3d12)
#  endif
#  if defined(LNV_GOLDEN_GAME2D)
LNV_DECLARE_SUITE(golden_game2d_d3d12)
#  endif
#  if defined(LNV_GOLDEN_RENDER3D)
LNV_DECLARE_SUITE(golden_render3d_d3d12)
#  endif
#  if defined(LNV_GOLDEN_SCENE3D)
LNV_DECLARE_SUITE(golden_scene3d_d3d12)
#  endif
#  if defined(LNV_GOLDEN_VIEWPORT3D)
LNV_DECLARE_SUITE(golden_viewport3d_d3d12)
#  endif
#endif
#if defined(LNV_GOLDEN_VULKAN)
LNV_DECLARE_SUITE(golden_vulkan)
#  if defined(LNV_GOLDEN_RENDER2D)
LNV_DECLARE_SUITE(golden_render2d_vulkan)
LNV_DECLARE_SUITE(golden_styles_vulkan)
LNV_DECLARE_SUITE(golden_effects_vulkan)
LNV_DECLARE_SUITE(golden_wide_vulkan)
#  endif
#  if defined(LNV_GOLDEN_SVG)
LNV_DECLARE_SUITE(golden_svg_vulkan)
#  endif
#  if defined(LNV_GOLDEN_MACHINE)
LNV_DECLARE_SUITE(golden_machine_vulkan)
#  endif
#  if defined(LNV_GOLDEN_UI)
LNV_DECLARE_SUITE(golden_ui_vulkan)
#  endif
#  if defined(LNV_GOLDEN_GAME2D)
LNV_DECLARE_SUITE(golden_game2d_vulkan)
#  endif
#  if defined(LNV_GOLDEN_RENDER3D)
LNV_DECLARE_SUITE(golden_render3d_vulkan)
#  endif
#  if defined(LNV_GOLDEN_SCENE3D)
LNV_DECLARE_SUITE(golden_scene3d_vulkan)
#  endif
#  if defined(LNV_GOLDEN_VIEWPORT3D)
LNV_DECLARE_SUITE(golden_viewport3d_vulkan)
#  endif
#endif
#if defined(LNV_GOLDEN_METAL)
LNV_DECLARE_SUITE(golden_metal)
#  if defined(LNV_GOLDEN_RENDER2D)
LNV_DECLARE_SUITE(golden_render2d_metal)
LNV_DECLARE_SUITE(golden_styles_metal)
LNV_DECLARE_SUITE(golden_effects_metal)
LNV_DECLARE_SUITE(golden_wide_metal)
#  endif
#  if defined(LNV_GOLDEN_SVG)
LNV_DECLARE_SUITE(golden_svg_metal)
#  endif
#  if defined(LNV_GOLDEN_MACHINE)
LNV_DECLARE_SUITE(golden_machine_metal)
#  endif
#  if defined(LNV_GOLDEN_UI)
LNV_DECLARE_SUITE(golden_ui_metal)
#  endif
#  if defined(LNV_GOLDEN_GAME2D)
LNV_DECLARE_SUITE(golden_game2d_metal)
#  endif
#  if defined(LNV_GOLDEN_RENDER3D)
LNV_DECLARE_SUITE(golden_render3d_metal)
#  endif
#  if defined(LNV_GOLDEN_SCENE3D)
LNV_DECLARE_SUITE(golden_scene3d_metal)
#  endif
#  if defined(LNV_GOLDEN_VIEWPORT3D)
LNV_DECLARE_SUITE(golden_viewport3d_metal)
#  endif
#endif
#if defined(LNV_GOLDEN_GLES3)
LNV_DECLARE_SUITE(golden_gles3)
#  if defined(LNV_GOLDEN_RENDER2D)
LNV_DECLARE_SUITE(golden_render2d_gles3)
LNV_DECLARE_SUITE(golden_styles_gles3)
LNV_DECLARE_SUITE(golden_effects_gles3)
LNV_DECLARE_SUITE(golden_wide_gles3)
#  endif
#  if defined(LNV_GOLDEN_SVG)
LNV_DECLARE_SUITE(golden_svg_gles3)
#  endif
#  if defined(LNV_GOLDEN_MACHINE)
LNV_DECLARE_SUITE(golden_machine_gles3)
#  endif
#  if defined(LNV_GOLDEN_UI)
LNV_DECLARE_SUITE(golden_ui_gles3)
#  endif
#  if defined(LNV_GOLDEN_RENDER3D)
LNV_DECLARE_SUITE(golden_render3d_gles3)
#  endif
#  if defined(LNV_GOLDEN_SCENE3D)
LNV_DECLARE_SUITE(golden_scene3d_gles3)
#  endif
#  if defined(LNV_GOLDEN_VIEWPORT3D)
LNV_DECLARE_SUITE(golden_viewport3d_gles3)
#  endif
#endif

static const LnvTestSuiteRef g_suites[] = {
    LNV_SUITE_REF(golden_common),
#if defined(LNV_GOLDEN_D3D11)
    LNV_SUITE_REF(golden_d3d11),
#  if defined(LNV_GOLDEN_RENDER2D)
    LNV_SUITE_REF(golden_render2d_d3d11),
    LNV_SUITE_REF(golden_styles_d3d11),
    LNV_SUITE_REF(golden_effects_d3d11),
    LNV_SUITE_REF(golden_wide_d3d11),
#  endif
#  if defined(LNV_GOLDEN_SVG)
    LNV_SUITE_REF(golden_svg_d3d11),
#  endif
#  if defined(LNV_GOLDEN_MACHINE)
    LNV_SUITE_REF(golden_machine_d3d11),
#  endif
#  if defined(LNV_GOLDEN_UI)
    LNV_SUITE_REF(golden_ui_d3d11),
#  endif
#  if defined(LNV_GOLDEN_GAME2D)
    LNV_SUITE_REF(golden_game2d_d3d11),
#  endif
#  if defined(LNV_GOLDEN_RENDER3D)
    LNV_SUITE_REF(golden_render3d_d3d11),
#  endif
#  if defined(LNV_GOLDEN_SCENE3D)
    LNV_SUITE_REF(golden_scene3d_d3d11),
#  endif
#  if defined(LNV_GOLDEN_VIEWPORT3D)
    LNV_SUITE_REF(golden_viewport3d_d3d11),
#  endif
#endif
#if defined(LNV_GOLDEN_D3D12)
    LNV_SUITE_REF(golden_d3d12),
#  if defined(LNV_GOLDEN_RENDER2D)
    LNV_SUITE_REF(golden_render2d_d3d12),
    LNV_SUITE_REF(golden_styles_d3d12),
    LNV_SUITE_REF(golden_effects_d3d12),
    LNV_SUITE_REF(golden_wide_d3d12),
#  endif
#  if defined(LNV_GOLDEN_SVG)
    LNV_SUITE_REF(golden_svg_d3d12),
#  endif
#  if defined(LNV_GOLDEN_MACHINE)
    LNV_SUITE_REF(golden_machine_d3d12),
#  endif
#  if defined(LNV_GOLDEN_UI)
    LNV_SUITE_REF(golden_ui_d3d12),
#  endif
#  if defined(LNV_GOLDEN_GAME2D)
    LNV_SUITE_REF(golden_game2d_d3d12),
#  endif
#  if defined(LNV_GOLDEN_RENDER3D)
    LNV_SUITE_REF(golden_render3d_d3d12),
#  endif
#  if defined(LNV_GOLDEN_SCENE3D)
    LNV_SUITE_REF(golden_scene3d_d3d12),
#  endif
#  if defined(LNV_GOLDEN_VIEWPORT3D)
    LNV_SUITE_REF(golden_viewport3d_d3d12),
#  endif
#endif
#if defined(LNV_GOLDEN_VULKAN)
    LNV_SUITE_REF(golden_vulkan),
#  if defined(LNV_GOLDEN_RENDER2D)
    LNV_SUITE_REF(golden_render2d_vulkan),
    LNV_SUITE_REF(golden_styles_vulkan),
    LNV_SUITE_REF(golden_effects_vulkan),
    LNV_SUITE_REF(golden_wide_vulkan),
#  endif
#  if defined(LNV_GOLDEN_SVG)
    LNV_SUITE_REF(golden_svg_vulkan),
#  endif
#  if defined(LNV_GOLDEN_MACHINE)
    LNV_SUITE_REF(golden_machine_vulkan),
#  endif
#  if defined(LNV_GOLDEN_UI)
    LNV_SUITE_REF(golden_ui_vulkan),
#  endif
#  if defined(LNV_GOLDEN_GAME2D)
    LNV_SUITE_REF(golden_game2d_vulkan),
#  endif
#  if defined(LNV_GOLDEN_RENDER3D)
    LNV_SUITE_REF(golden_render3d_vulkan),
#  endif
#  if defined(LNV_GOLDEN_SCENE3D)
    LNV_SUITE_REF(golden_scene3d_vulkan),
#  endif
#  if defined(LNV_GOLDEN_VIEWPORT3D)
    LNV_SUITE_REF(golden_viewport3d_vulkan),
#  endif
#endif
#if defined(LNV_GOLDEN_METAL)
    LNV_SUITE_REF(golden_metal),
#  if defined(LNV_GOLDEN_RENDER2D)
    LNV_SUITE_REF(golden_render2d_metal),
    LNV_SUITE_REF(golden_styles_metal),
    LNV_SUITE_REF(golden_effects_metal),
    LNV_SUITE_REF(golden_wide_metal),
#  endif
#  if defined(LNV_GOLDEN_SVG)
    LNV_SUITE_REF(golden_svg_metal),
#  endif
#  if defined(LNV_GOLDEN_MACHINE)
    LNV_SUITE_REF(golden_machine_metal),
#  endif
#  if defined(LNV_GOLDEN_UI)
    LNV_SUITE_REF(golden_ui_metal),
#  endif
#  if defined(LNV_GOLDEN_GAME2D)
    LNV_SUITE_REF(golden_game2d_metal),
#  endif
#  if defined(LNV_GOLDEN_RENDER3D)
    LNV_SUITE_REF(golden_render3d_metal),
#  endif
#  if defined(LNV_GOLDEN_SCENE3D)
    LNV_SUITE_REF(golden_scene3d_metal),
#  endif
#  if defined(LNV_GOLDEN_VIEWPORT3D)
    LNV_SUITE_REF(golden_viewport3d_metal),
#  endif
#endif
#if defined(LNV_GOLDEN_GLES3)
    LNV_SUITE_REF(golden_gles3),
#  if defined(LNV_GOLDEN_RENDER2D)
    LNV_SUITE_REF(golden_render2d_gles3),
    LNV_SUITE_REF(golden_styles_gles3),
    LNV_SUITE_REF(golden_effects_gles3),
    LNV_SUITE_REF(golden_wide_gles3),
#  endif
#  if defined(LNV_GOLDEN_SVG)
    LNV_SUITE_REF(golden_svg_gles3),
#  endif
#  if defined(LNV_GOLDEN_MACHINE)
    LNV_SUITE_REF(golden_machine_gles3),
#  endif
#  if defined(LNV_GOLDEN_UI)
    LNV_SUITE_REF(golden_ui_gles3),
#  endif
#  if defined(LNV_GOLDEN_RENDER3D)
    LNV_SUITE_REF(golden_render3d_gles3),
#  endif
#  if defined(LNV_GOLDEN_SCENE3D)
    LNV_SUITE_REF(golden_scene3d_gles3),
#  endif
#  if defined(LNV_GOLDEN_VIEWPORT3D)
    LNV_SUITE_REF(golden_viewport3d_gles3),
#  endif
#endif
};

int main(int argc, char **argv)
{
    return lnv_test_run(g_suites, sizeof(g_suites) / sizeof(g_suites[0]), argc, argv);
}
