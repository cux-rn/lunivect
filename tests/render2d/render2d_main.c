/*
 * Lunivect Render2D tests entry point.
 * SPDX-License-Identifier: MIT
 */
#include "lnv_test.h"

LNV_DECLARE_SUITE(cube_lut)
#if defined(LNV_TEST_RENDER2D_INTERNAL)
LNV_DECLARE_SUITE(pass_plan)
#endif
LNV_DECLARE_SUITE(render2d_warp)
LNV_DECLARE_SUITE(render2d_color)
LNV_DECLARE_SUITE(render2d_drawing)
LNV_DECLARE_SUITE(render2d_particles)
#if defined(LNV_TEST_D3D11)
LNV_DECLARE_SUITE(render2d_d3d11)
LNV_DECLARE_SUITE(render2d_filters_d3d11)
LNV_DECLARE_SUITE(render2d_strokes_d3d11)
#if defined(LNV_TEST_RENDER2D_INTERNAL)
LNV_DECLARE_SUITE(render2d_kept_d3d11)
LNV_DECLARE_SUITE(render2d_passes_d3d11)
#endif
LNV_DECLARE_SUITE(render2d_fills_d3d11)
LNV_DECLARE_SUITE(render2d_mesh_d3d11)
LNV_DECLARE_SUITE(render2d_blend_d3d11)
LNV_DECLARE_SUITE(render2d_edges_d3d11)
LNV_DECLARE_SUITE(render2d_warp_d3d11)
LNV_DECLARE_SUITE(render2d_errors_d3d11)
LNV_DECLARE_SUITE(render2d_random_d3d11)
LNV_DECLARE_SUITE(render2d_text_ex_d3d11)
LNV_DECLARE_SUITE(render2d_particles_d3d11)
LNV_DECLARE_SUITE(render2d_effects_d3d11)
LNV_DECLARE_SUITE(render2d_color_d3d11)
LNV_DECLARE_SUITE(render2d_drawing_d3d11)
#endif
#if defined(LNV_TEST_D3D12)
LNV_DECLARE_SUITE(render2d_d3d12)
LNV_DECLARE_SUITE(render2d_filters_d3d12)
LNV_DECLARE_SUITE(render2d_strokes_d3d12)
#if defined(LNV_TEST_RENDER2D_INTERNAL)
LNV_DECLARE_SUITE(render2d_kept_d3d12)
LNV_DECLARE_SUITE(render2d_passes_d3d12)
#endif
LNV_DECLARE_SUITE(render2d_fills_d3d12)
LNV_DECLARE_SUITE(render2d_mesh_d3d12)
LNV_DECLARE_SUITE(render2d_blend_d3d12)
LNV_DECLARE_SUITE(render2d_edges_d3d12)
LNV_DECLARE_SUITE(render2d_warp_d3d12)
LNV_DECLARE_SUITE(render2d_errors_d3d12)
LNV_DECLARE_SUITE(render2d_random_d3d12)
LNV_DECLARE_SUITE(render2d_text_ex_d3d12)
LNV_DECLARE_SUITE(render2d_particles_d3d12)
LNV_DECLARE_SUITE(render2d_effects_d3d12)
LNV_DECLARE_SUITE(render2d_color_d3d12)
LNV_DECLARE_SUITE(render2d_drawing_d3d12)
#endif
#if defined(LNV_TEST_VULKAN)
LNV_DECLARE_SUITE(render2d_vulkan)
LNV_DECLARE_SUITE(render2d_filters_vulkan)
LNV_DECLARE_SUITE(render2d_strokes_vulkan)
#if defined(LNV_TEST_RENDER2D_INTERNAL)
LNV_DECLARE_SUITE(render2d_kept_vulkan)
LNV_DECLARE_SUITE(render2d_passes_vulkan)
#endif
LNV_DECLARE_SUITE(render2d_fills_vulkan)
LNV_DECLARE_SUITE(render2d_mesh_vulkan)
LNV_DECLARE_SUITE(render2d_blend_vulkan)
LNV_DECLARE_SUITE(render2d_edges_vulkan)
LNV_DECLARE_SUITE(render2d_warp_vulkan)
LNV_DECLARE_SUITE(render2d_errors_vulkan)
LNV_DECLARE_SUITE(render2d_random_vulkan)
LNV_DECLARE_SUITE(render2d_text_ex_vulkan)
LNV_DECLARE_SUITE(render2d_particles_vulkan)
LNV_DECLARE_SUITE(render2d_effects_vulkan)
LNV_DECLARE_SUITE(render2d_color_vulkan)
LNV_DECLARE_SUITE(render2d_drawing_vulkan)
#endif
#if defined(LNV_TEST_METAL)
LNV_DECLARE_SUITE(render2d_metal)
LNV_DECLARE_SUITE(render2d_filters_metal)
LNV_DECLARE_SUITE(render2d_strokes_metal)
#if defined(LNV_TEST_RENDER2D_INTERNAL)
LNV_DECLARE_SUITE(render2d_kept_metal)
LNV_DECLARE_SUITE(render2d_passes_metal)
#endif
LNV_DECLARE_SUITE(render2d_fills_metal)
LNV_DECLARE_SUITE(render2d_mesh_metal)
LNV_DECLARE_SUITE(render2d_blend_metal)
LNV_DECLARE_SUITE(render2d_edges_metal)
LNV_DECLARE_SUITE(render2d_warp_metal)
LNV_DECLARE_SUITE(render2d_errors_metal)
LNV_DECLARE_SUITE(render2d_random_metal)
LNV_DECLARE_SUITE(render2d_text_ex_metal)
LNV_DECLARE_SUITE(render2d_particles_metal)
LNV_DECLARE_SUITE(render2d_effects_metal)
LNV_DECLARE_SUITE(render2d_color_metal)
LNV_DECLARE_SUITE(render2d_drawing_metal)
#endif
#if defined(LNV_TEST_GLES3)
LNV_DECLARE_SUITE(render2d_filters_gles3)
LNV_DECLARE_SUITE(render2d_strokes_gles3)
#if defined(LNV_TEST_RENDER2D_INTERNAL)
LNV_DECLARE_SUITE(render2d_kept_gles3)
LNV_DECLARE_SUITE(render2d_passes_gles3)
#endif
LNV_DECLARE_SUITE(render2d_fills_gles3)
LNV_DECLARE_SUITE(render2d_mesh_gles3)
LNV_DECLARE_SUITE(render2d_blend_gles3)
LNV_DECLARE_SUITE(render2d_edges_gles3)
LNV_DECLARE_SUITE(render2d_warp_gles3)
LNV_DECLARE_SUITE(render2d_errors_gles3)
LNV_DECLARE_SUITE(render2d_random_gles3)
LNV_DECLARE_SUITE(render2d_text_ex_gles3)
LNV_DECLARE_SUITE(render2d_particles_gles3)
LNV_DECLARE_SUITE(render2d_effects_gles3)
LNV_DECLARE_SUITE(render2d_color_gles3)
LNV_DECLARE_SUITE(render2d_drawing_gles3)
#endif

static const LnvTestSuiteRef g_suites[] = {
    LNV_SUITE_REF(cube_lut),
#if defined(LNV_TEST_RENDER2D_INTERNAL)
    LNV_SUITE_REF(pass_plan),
#endif
    LNV_SUITE_REF(render2d_particles),
    LNV_SUITE_REF(render2d_warp),
    LNV_SUITE_REF(render2d_color),
    LNV_SUITE_REF(render2d_drawing),
#if defined(LNV_TEST_D3D11)
    LNV_SUITE_REF(render2d_d3d11),
    LNV_SUITE_REF(render2d_filters_d3d11),
    LNV_SUITE_REF(render2d_strokes_d3d11),
#if defined(LNV_TEST_RENDER2D_INTERNAL)
    LNV_SUITE_REF(render2d_kept_d3d11),
    LNV_SUITE_REF(render2d_passes_d3d11),
#endif
    LNV_SUITE_REF(render2d_fills_d3d11),
    LNV_SUITE_REF(render2d_mesh_d3d11),
    LNV_SUITE_REF(render2d_blend_d3d11),
    LNV_SUITE_REF(render2d_edges_d3d11),
    LNV_SUITE_REF(render2d_warp_d3d11),
    LNV_SUITE_REF(render2d_errors_d3d11),
    LNV_SUITE_REF(render2d_random_d3d11),
    LNV_SUITE_REF(render2d_text_ex_d3d11),
    LNV_SUITE_REF(render2d_particles_d3d11),
    LNV_SUITE_REF(render2d_effects_d3d11),
    LNV_SUITE_REF(render2d_color_d3d11),
    LNV_SUITE_REF(render2d_drawing_d3d11),
#endif
#if defined(LNV_TEST_D3D12)
    LNV_SUITE_REF(render2d_d3d12),
    LNV_SUITE_REF(render2d_filters_d3d12),
    LNV_SUITE_REF(render2d_strokes_d3d12),
#if defined(LNV_TEST_RENDER2D_INTERNAL)
    LNV_SUITE_REF(render2d_kept_d3d12),
    LNV_SUITE_REF(render2d_passes_d3d12),
#endif
    LNV_SUITE_REF(render2d_fills_d3d12),
    LNV_SUITE_REF(render2d_mesh_d3d12),
    LNV_SUITE_REF(render2d_blend_d3d12),
    LNV_SUITE_REF(render2d_edges_d3d12),
    LNV_SUITE_REF(render2d_warp_d3d12),
    LNV_SUITE_REF(render2d_errors_d3d12),
    LNV_SUITE_REF(render2d_random_d3d12),
    LNV_SUITE_REF(render2d_text_ex_d3d12),
    LNV_SUITE_REF(render2d_particles_d3d12),
    LNV_SUITE_REF(render2d_effects_d3d12),
    LNV_SUITE_REF(render2d_color_d3d12),
    LNV_SUITE_REF(render2d_drawing_d3d12),
#endif
#if defined(LNV_TEST_VULKAN)
    LNV_SUITE_REF(render2d_vulkan),
    LNV_SUITE_REF(render2d_filters_vulkan),
    LNV_SUITE_REF(render2d_strokes_vulkan),
#if defined(LNV_TEST_RENDER2D_INTERNAL)
    LNV_SUITE_REF(render2d_kept_vulkan),
    LNV_SUITE_REF(render2d_passes_vulkan),
#endif
    LNV_SUITE_REF(render2d_fills_vulkan),
    LNV_SUITE_REF(render2d_mesh_vulkan),
    LNV_SUITE_REF(render2d_blend_vulkan),
    LNV_SUITE_REF(render2d_edges_vulkan),
    LNV_SUITE_REF(render2d_warp_vulkan),
    LNV_SUITE_REF(render2d_errors_vulkan),
    LNV_SUITE_REF(render2d_random_vulkan),
    LNV_SUITE_REF(render2d_text_ex_vulkan),
    LNV_SUITE_REF(render2d_particles_vulkan),
    LNV_SUITE_REF(render2d_effects_vulkan),
    LNV_SUITE_REF(render2d_color_vulkan),
    LNV_SUITE_REF(render2d_drawing_vulkan),
#endif
#if defined(LNV_TEST_METAL)
    LNV_SUITE_REF(render2d_metal),
    LNV_SUITE_REF(render2d_filters_metal),
    LNV_SUITE_REF(render2d_strokes_metal),
#if defined(LNV_TEST_RENDER2D_INTERNAL)
    LNV_SUITE_REF(render2d_kept_metal),
    LNV_SUITE_REF(render2d_passes_metal),
#endif
    LNV_SUITE_REF(render2d_fills_metal),
    LNV_SUITE_REF(render2d_mesh_metal),
    LNV_SUITE_REF(render2d_blend_metal),
    LNV_SUITE_REF(render2d_edges_metal),
    LNV_SUITE_REF(render2d_warp_metal),
    LNV_SUITE_REF(render2d_errors_metal),
    LNV_SUITE_REF(render2d_random_metal),
    LNV_SUITE_REF(render2d_text_ex_metal),
    LNV_SUITE_REF(render2d_particles_metal),
    LNV_SUITE_REF(render2d_effects_metal),
    LNV_SUITE_REF(render2d_color_metal),
    LNV_SUITE_REF(render2d_drawing_metal),
#endif
#if defined(LNV_TEST_GLES3)
    LNV_SUITE_REF(render2d_filters_gles3),
    LNV_SUITE_REF(render2d_strokes_gles3),
#if defined(LNV_TEST_RENDER2D_INTERNAL)
    LNV_SUITE_REF(render2d_kept_gles3),
    LNV_SUITE_REF(render2d_passes_gles3),
#endif
    LNV_SUITE_REF(render2d_fills_gles3),
    LNV_SUITE_REF(render2d_mesh_gles3),
    LNV_SUITE_REF(render2d_blend_gles3),
    LNV_SUITE_REF(render2d_edges_gles3),
    LNV_SUITE_REF(render2d_warp_gles3),
    LNV_SUITE_REF(render2d_errors_gles3),
    LNV_SUITE_REF(render2d_random_gles3),
    LNV_SUITE_REF(render2d_text_ex_gles3),
    LNV_SUITE_REF(render2d_particles_gles3),
    LNV_SUITE_REF(render2d_effects_gles3),
    LNV_SUITE_REF(render2d_color_gles3),
    LNV_SUITE_REF(render2d_drawing_gles3),
#endif
};

int main(int argc, char **argv)
{
    return lnv_test_run(g_suites, sizeof(g_suites) / sizeof(g_suites[0]), argc, argv);
}
