/*
 * A program that draws with Render2D, text as well, but with nothing of RFC-0029 section 5. render2d.unused_styles looks into its
 * link map: the functions for dashes, patterns, blend modes ... and their shaders must not be in it. With LNV_TEST_USE_ALL_PARTS
 * it uses them, which proves that the check can see them. ui.unused_styles is the same with all built-in widgets registered
 * (LNV_TEST_WITH_UI). Nobody runs these programs.
 * SPDX-License-Identifier: MIT
 */
#include "lunivect/core.h"
#include "lunivect/gpu.h"
#include "lunivect/render2d.h"
#include "lunivect/drawing.h"
#include "lunivect/render2d_effects.h"
#include "lunivect/render2d_particles.h"
#if defined(LNV_TEST_WITH_TEXT)
#include "lunivect/render2d_text.h"
#endif
#if defined(LNV_TEST_WITH_UI)
#include "lunivect/ui.h"
#include "lunivect/ui_machine.h"
#include "lunivect/ui_widgets.h"
#include "lunivect/ui_workbench.h"
#endif

int main(int argc, char **argv)
{
    int r = lnv_version() == 0u;
    LnvRender2D *r2d = NULL;
    LnvCanvas *c = NULL;
    LnvPaint paint = lnv_paint_solid(lnv_color8(0u, 0u, 0u, 255u));
    LnvStroke stroke = {0};
    LnvCanvasLayer layer = lnv_canvas_layer_default();
    LnvRect rect = lnv_rect(0.0f, 0.0f, 10.0f, 10.0f);
    const LnvRender2DImage no_image = {0u};
    LNV_UNUSED(argv);
    stroke.width = (float)argc;
    r += (int)lnv_render2d_create(NULL, NULL, &r2d);
    r += (int)lnv_render2d_begin(r2d, NULL, &c);
    lnv_canvas_push_layer(c, &layer);
    lnv_canvas_fill_rect(c, rect, &paint);
    lnv_canvas_stroke_rounded_rect(c, rect, lnv_corner_radii(2.0f), &stroke, &paint);
    lnv_canvas_stroke_line(c, lnv_vec2(0.0f, 0.0f), lnv_vec2(10.0f, 10.0f), &stroke, &paint);
    lnv_canvas_fill_path(c, NULL, LNV_FILL_NONZERO, &paint);
    lnv_canvas_stroke_path(c, NULL, &stroke, &paint);
    lnv_canvas_pop(c);
    lnv_canvas_draw_image(c, no_image, NULL, rect, paint.color, LNV_CANVAS_SAMPLING_LINEAR);
#if defined(LNV_TEST_WITH_TEXT)
    /* Every program with text has these. */
    lnv_canvas_draw_text_layout(c, NULL, lnv_vec2(0.0f, 0.0f));
    lnv_canvas_draw_text_decorations(c, NULL, lnv_vec2(0.0f, 0.0f), paint.color);
#endif
#if defined(LNV_TEST_WITH_UI)
    r += (int)(lnv_ui_register_builtin_widgets)(NULL, LNV_WIDGETS_LAYOUT);   /* the function: it has all groups */
    r += (int)lnv_ui_icon_register(NULL, NULL, NULL);
#endif
#if defined(LNV_TEST_USE_ALL_PARTS)
#if defined(LNV_TEST_WITH_TEXT)
    {
        const LnvTextDrawDesc text = lnv_text_draw_desc_default();
        uint32_t thc = 0u;
        lnv_canvas_draw_text_layout_ex(c, NULL, lnv_vec2(0.0f, 0.0f), &text);
        r += (int)lnv_particle_homes_from_text(NULL, NULL, lnv_vec2(0.0f, 0.0f), 4.0f, NULL, 0u, &thc);
    }
#endif
#if defined(LNV_TEST_WITH_UI)
    r += (int)lnv_ui_register_widget_effect_text(NULL);
    r += (int)lnv_ui_register_widget_animated_image(NULL);
    r += (int)lnv_ui_register_widget_particle_view(NULL);
    r += (int)lnv_ui_register_widget_tilt_view(NULL);
    r += (int)lnv_ui_register_widget_glass_view(NULL);
    r += (int)lnv_ui_register_widget_mirror_view(NULL);
    r += (int)lnv_ui_register_widget(NULL, NULL, NULL);
    {
        const LnvNode none = {0u};
        r += (int)lnv_node_set_machine(NULL, none, NULL);
        r += (int)lnv_video_view_set_frame(NULL, none, NULL, 0u, 0u);
    }
#endif
    {
        LnvCanvasShape shape = lnv_canvas_shape_rect(rect);
        LnvCanvasStroke dashed = lnv_canvas_stroke_default(2.0f);
        LnvCanvasPaint ink = lnv_canvas_paint_from(paint);
        const LnvColor8 colors[4] = {{0u, 0u, 0u, 255u}, {0u, 0u, 0u, 255u}, {0u, 0u, 0u, 255u}, {0u, 0u, 0u, 255u}};
        const LnvInsets widths = {1.0f, 1.0f, 2.0f, 2.0f};
        LnvCanvasBorder border = lnv_canvas_border_default(rect, widths, colors[0]);
        LnvCanvasMeshGradient mesh = lnv_canvas_mesh_gradient_default(rect, 2u, 2u, colors);
        lnv_canvas_stroke_shape(c, &shape, &dashed, &ink);
        lnv_canvas_fill_shape(c, &shape, &ink);
        lnv_canvas_draw_mesh_gradient(c, &mesh);
        lnv_canvas_stroke_curves(c, NULL, 0u);
        layer.blend = LNV_CANVAS_BLEND_OVERLAY;
        lnv_canvas_push_blend_layer(c, &layer);
        {
            const LnvGpuTexture table = {0u};
            LnvFilterOp effect[4];
            effect[0] = lnv_effect_vignette(0.5f, 0.5f, 0.5f, colors[0]);
            effect[1] = lnv_filter_color_lut(table, LNV_FILTER_LUT_CUBE);
            effect[2] = lnv_filter_outline(2.0f, colors[0]);
            effect[3] = lnv_filter_bloom(8.0f, 1.0f);
            layer.filters = effect;
            layer.filter_count = 4u;
            lnv_canvas_push_layer(c, &layer);
            lnv_canvas_pop(c);
        }
        {
            const LnvCanvasWarp warp = lnv_canvas_warp_default();
            lnv_canvas_push_warp_layer(c, &layer, &warp);
            lnv_canvas_pop(c);
        }
        {
            LnvRender2DImage hdr;
            r += (int)lnv_render2d_image_create_hdr(r2d, NULL, 1.0f, &hdr);
        }
        {
            LnvRender2DImage image;
            LnvDrawing *drawing = NULL;
            r += (int)lnv_drawing_create(NULL, NULL, &drawing);
            r += (int)lnv_render2d_image_from_drawing(r2d, drawing, &image);
            lnv_canvas_draw_drawing(c, drawing, rect, NULL);
        }
        lnv_canvas_draw_yuv(c, NULL, rect, colors[0], LNV_CANVAS_SAMPLING_LINEAR);
        lnv_canvas_push_edge_fade(c, rect, border.widths);
        lnv_canvas_draw_border(c, &border);
        lnv_canvas_pop(c);
        lnv_canvas_pop(c);
        {
            LnvParticles *pt = NULL;
            LnvParticleStyle ps = lnv_particle_style_default();
            uint32_t hc = 0u;
            r += (int)lnv_particles_create(NULL, 8u, 1u, &ps, &pt);
            lnv_particles_draw(pt, c, lnv_vec2(0.0f, 0.0f));
            lnv_particles_destroy(pt);
            r += (int)lnv_particle_homes_from_path(NULL, LNV_FILL_NONZERO, 4.0f, colors[0], NULL, 0u, &hc);
            r += (int)lnv_particle_homes_from_pixels(NULL, 0u, 0u, 0u, rect, 4.0f, NULL, 0u, &hc);
        }
    }
#endif
    r += (int)lnv_render2d_end(r2d, c, NULL);
    lnv_render2d_destroy(r2d);
    return r;
}
