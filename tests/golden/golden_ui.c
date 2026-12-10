/*
 * Lunivect tests - Phase 2 UI Widget Golden scenes (task T2-UI-02).
 * SPDX-License-Identifier: MIT
 *
 * Renders deterministic offscreen showcases of Phase 2 built-in widgets across visual states
 * (normal / hover / pressed / disabled / focus-visible) at 1.0x DPI across D3D11 (WARP),
 * Vulkan (lavapipe), and Metal. References live under tests/golden/ref/<backend>/ui_*.png.
 */
#include "golden.h"
#include "lnv_test.h"
#include "test_synth_font.h"
#include "lunivect/core.h"
#include "lunivect/gpu.h"
#include "lunivect/render2d.h"
#include "lunivect/text.h"
#include "lunivect/ui.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define UI_G_W 320u
#define UI_G_H 200u

static bool ui_g_env_on(const char *name)
{
    const char *v = getenv(name);
    return v != NULL && v[0] != '\0' && strcmp(v, "0") != 0;
}

static uint32_t ui_g_device_flags(LnvGpuBackend backend)
{
    uint32_t flags = LNV_GPU_DEVICE_DEBUG;
    if (backend == LNV_GPU_BACKEND_D3D11) {
        if (!ui_g_env_on("LNV_GOLDEN_HARDWARE")) flags |= LNV_GPU_DEVICE_SOFTWARE;
    } else if (backend == LNV_GPU_BACKEND_VULKAN) {
        if (!ui_g_env_on("LNV_GOLDEN_HARDWARE")) flags |= LNV_GPU_DEVICE_SOFTWARE;
        if (!ui_g_env_on("LNV_TEST_VK_VALIDATION")) flags &= ~LNV_GPU_DEVICE_DEBUG;
    }
    return flags;
}

static const char *ui_g_backend_name(LnvGpuBackend backend)
{
    switch (backend) {
    case LNV_GPU_BACKEND_D3D11:  return "d3d11";
    case LNV_GPU_BACKEND_VULKAN: return "vulkan";
    case LNV_GPU_BACKEND_METAL:  return "metal";
    default:                     return "unknown";
    }
}

static LnvNode ui_g_make_btn(LnvUi *ui, uint32_t variant, const char *icon_name, bool disabled)
{
    LnvNode b = {0u}, ico = {0u};
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_BUTTON, &b));
    if (b.id == 0u) return b;
    LNV_CHECK_OK(lnv_node_set_length(ui, b, LNV_PROP_WIDTH, lnv_length_dp(52.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, b, LNV_PROP_HEIGHT, lnv_length_dp(32.0f)));
    LNV_CHECK_OK(lnv_node_set_enum(ui, b, LNV_PROP_VARIANT, variant));
    if (disabled) LNV_CHECK_OK(lnv_node_set_bool(ui, b, LNV_PROP_ENABLED, false));
    if (icon_name != NULL) {
        LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_ICON, &ico));
        if (ico.id != 0u) {
            LNV_CHECK_OK(lnv_node_set_string(ui, ico, LNV_PROP_ICON_NAME, icon_name));
            LNV_CHECK_OK(lnv_node_set_float(ui, ico, LNV_PROP_ICON_SIZE, 16.0f));
            LNV_CHECK_OK(lnv_node_append(ui, b, ico));
        }
    }
    return b;
}

static void ui_g_run_p1_scene(LnvGpuBackend backend)
{
    LnvContext *ctx = NULL;
    LnvGpuDevice *dev = NULL;
    LnvRender2D *r2d = NULL;
    LnvUi *ui = NULL;
    LnvGpuTexture tex = {0u};
    LnvGpuBuffer readback = {0u};
    LnvGpuDeviceDesc gd = lnv_gpu_device_desc_default();
    LnvGpuTextureDesc td;
    LnvGpuBufferDesc bd;
    LnvUiDesc ud = lnv_ui_desc_default();
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    LnvRender2DTarget rt;
    LnvCanvas *canvas = NULL;
    LnvNode root, win, col, panel, icon_row, r_norm, r_hover;
    LnvNode b_hover_target, b_press_target, b_focus_target;
    LnvEvent ev;
    LnvRect bb;
    LnvValue v;
    size_t row_bytes, total_bytes;
    unsigned char *rgba = NULL;
    char msg[256];
    const char *icons[7] = {"check", "plus", "minus", "close", "maximize", "search", "settings"};
    uint32_t i;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    gd.backend = backend;
    gd.flags = ui_g_device_flags(backend);
    LNV_REQUIRE(lnv_gpu_device_create(ctx, &gd, &dev) == LNV_OK);
    LNV_REQUIRE(lnv_render2d_create(dev, NULL, &r2d) == LNV_OK);

    memset(&td, 0, sizeof(td));
    td.size = (uint32_t)sizeof(td);
    td.width = UI_G_W;
    td.height = UI_G_H;
    td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_COPY_SRC;
    LNV_REQUIRE(lnv_gpu_texture_create(dev, &td, NULL, &tex) == LNV_OK);

    row_bytes = ((size_t)UI_G_W * 4u + 255u) & ~(size_t)255u;
    total_bytes = row_bytes * (size_t)UI_G_H;
    memset(&bd, 0, sizeof(bd));
    bd.size = (uint32_t)sizeof(bd);
    bd.byte_size = (uint64_t)total_bytes;
    bd.usage = LNV_GPU_BUFFER_COPY_DST;
    bd.memory = LNV_GPU_MEMORY_READBACK;
    LNV_REQUIRE(lnv_gpu_buffer_create(dev, &bd, NULL, &readback) == LNV_OK);

    ud.render2d = r2d;
    LNV_REQUIRE(lnv_ui_create(ctx, &ud, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_widget_window(ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_widget_panel(ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_widget_icon(ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_widget_button(ui) == LNV_OK);

    root = lnv_ui_root(ui);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_WINDOW, &win) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COLUMN, &col) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PANEL, &panel) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_ROW, &icon_row) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_ROW, &r_norm) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_ROW, &r_hover) == LNV_OK);

    LNV_CHECK_OK(lnv_node_append(ui, root, win));
    LNV_CHECK_OK(lnv_node_append(ui, win, col));
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_THICKNESS;
    v.u.thickness = lnv_thickness_all(10.0f);
    LNV_CHECK_OK(lnv_node_set(ui, col, LNV_PROP_PADDING, &v));
    LNV_CHECK_OK(lnv_node_set_float(ui, col, LNV_PROP_GAP, 8.0f));

    /* Row 0: Panel containing 7 crisp built-in vector Icons. */
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_THICKNESS;
    v.u.thickness = lnv_thickness(10.0f, 6.0f, 10.0f, 6.0f);
    LNV_CHECK_OK(lnv_node_set(ui, panel, LNV_PROP_PADDING, &v));
    LNV_CHECK_OK(lnv_node_set_float(ui, icon_row, LNV_PROP_GAP, 14.0f));
    LNV_CHECK_OK(lnv_node_append(ui, col, panel));
    LNV_CHECK_OK(lnv_node_append(ui, panel, icon_row));
    for (i = 0u; i < 7u; ++i) {
        LnvNode ic = {0u};
        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_ICON, &ic) == LNV_OK);
        LNV_CHECK_OK(lnv_node_set_string(ui, ic, LNV_PROP_ICON_NAME, icons[i]));
        LNV_CHECK_OK(lnv_node_set_float(ui, ic, LNV_PROP_ICON_SIZE, 18.0f));
        LNV_CHECK_OK(lnv_node_append(ui, icon_row, ic));
    }

    /* Row 1: All 4 Button variants (primary, secondary, ghost, danger) in normal state (+ focus-visible on first). */
    LNV_CHECK_OK(lnv_node_set_float(ui, r_norm, LNV_PROP_GAP, 8.0f));
    LNV_CHECK_OK(lnv_node_append(ui, col, r_norm));
    b_focus_target = ui_g_make_btn(ui, 0u, "check", false);
    LNV_CHECK_OK(lnv_node_append(ui, r_norm, b_focus_target));
    LNV_CHECK_OK(lnv_node_append(ui, r_norm, ui_g_make_btn(ui, 1u, "plus", false)));
    LNV_CHECK_OK(lnv_node_append(ui, r_norm, ui_g_make_btn(ui, 2u, "search", false)));
    LNV_CHECK_OK(lnv_node_append(ui, r_norm, ui_g_make_btn(ui, 3u, "close", false)));

    /* Row 2: Hover & Pressed & Disabled showcase. */
    LNV_CHECK_OK(lnv_node_set_float(ui, r_hover, LNV_PROP_GAP, 8.0f));
    LNV_CHECK_OK(lnv_node_append(ui, col, r_hover));
    b_hover_target = ui_g_make_btn(ui, 1u, "settings", false);
    b_press_target = ui_g_make_btn(ui, 0u, "maximize", false);
    LNV_CHECK_OK(lnv_node_append(ui, r_hover, b_hover_target));
    LNV_CHECK_OK(lnv_node_append(ui, r_hover, b_press_target));
    LNV_CHECK_OK(lnv_node_append(ui, r_hover, ui_g_make_btn(ui, 0u, "check", true)));
    LNV_CHECK_OK(lnv_node_append(ui, r_hover, ui_g_make_btn(ui, 1u, "minus", true)));

    /* Frame 1: initial layout + tab-focus b_focus_target. */
    fi.width = (float)UI_G_W;
    fi.height = (float)UI_G_H;
    fi.content_scale = 1.0f;
    fi.time_ns = 16 * LNV_NS_PER_MS;
    LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(ui));

    /* Drive real pointer states: pointer 1 presses b_press_target, pointer 2 hovers b_hover_target. */
    bb = lnv_node_window_bounds(ui, b_press_target);
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_POINTER_DOWN;
    ev.timestamp_ns = 32 * LNV_NS_PER_MS;
    ev.u.pointer.pointer_id = 1u;
    ev.u.pointer.button = LNV_BUTTON_LEFT;
    ev.u.pointer.x = bb.x + bb.w * 0.5f;
    ev.u.pointer.y = bb.y + bb.h * 0.5f;
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    bb = lnv_node_window_bounds(ui, b_hover_target);
    ev.type = LNV_EVENT_POINTER_MOVE;
    ev.u.pointer.pointer_id = 2u;
    ev.u.pointer.x = bb.x + bb.w * 0.5f;
    ev.u.pointer.y = bb.y + bb.h * 0.5f;
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));

    /* Advance past 100ms style transition so hover/press colors settle deterministically, then tab-focus b_focus_target. */
    fi.time_ns = 32 * LNV_NS_PER_MS;
    LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(ui));
    LNV_CHECK_OK(lnv_node_focus(ui, b_focus_target, LNV_FOCUS_TAB));
    fi.time_ns = 300 * LNV_NS_PER_MS;
    LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(ui));

    /* Render & read back. */
    LNV_REQUIRE(lnv_gpu_begin_frame(dev, NULL) == LNV_OK);
    memset(&rt, 0, sizeof(rt));
    rt.size = (uint32_t)sizeof(rt);
    rt.texture = tex;
    rt.load = LNV_GPU_LOAD_CLEAR;
    rt.clear_color = lnv_color8(246u, 247u, 249u, 255u);
    rt.content_scale = 1.0f;
    rt.time_ns = fi.time_ns;
    LNV_REQUIRE(lnv_render2d_begin(r2d, &rt, &canvas) == LNV_OK);
    LNV_CHECK_OK(lnv_ui_draw(ui, canvas));
    LNV_CHECK_OK(lnv_render2d_end(r2d, canvas, NULL));
    {
        LnvGpuCommandBuffer *cmd = NULL;
        LnvGpuTextureRegion reg;
        memset(&reg, 0, sizeof(reg));
        reg.width = UI_G_W;
        reg.height = UI_G_H;
        LNV_REQUIRE(lnv_gpu_acquire_command_buffer(dev, &cmd) == LNV_OK);
        lnv_gpu_cmd_copy_texture_to_buffer(cmd, tex, &reg, readback, 0u, (uint32_t)row_bytes);
        LNV_REQUIRE(lnv_gpu_submit(dev, cmd) == LNV_OK);
    }
    LNV_REQUIRE(lnv_gpu_end_frame(dev) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_wait_idle(dev) == LNV_OK);

    rgba = (unsigned char *)malloc((size_t)UI_G_W * (size_t)UI_G_H * 4u);
    LNV_REQUIRE(rgba != NULL);
    {
        unsigned char *raw = (unsigned char *)malloc(total_bytes);
        uint32_t y;
        LNV_REQUIRE(raw != NULL);
        LNV_REQUIRE(lnv_gpu_buffer_read(dev, readback, 0u, raw, (uint64_t)total_bytes) == LNV_OK);
        for (y = 0u; y < UI_G_H; ++y) {
            memcpy(rgba + (size_t)y * (size_t)UI_G_W * 4u, raw + (size_t)y * row_bytes, (size_t)UI_G_W * 4u);
        }
        free(raw);
    }

    if (!golden_check(ui_g_backend_name(backend), "ui_widgets_p1_100", rgba, UI_G_W, UI_G_H, msg, sizeof(msg))) {
        lnv_test_failf(__FILE__, __LINE__, "%s", msg);
    }
    free(rgba);

    lnv_ui_destroy(ui);
    lnv_gpu_buffer_destroy(dev, readback);
    lnv_gpu_texture_destroy(dev, tex);
    lnv_render2d_destroy(r2d);
    lnv_gpu_device_destroy(dev);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

static void ui_g_run_p2_scene(LnvGpuBackend backend)
{
    LnvContext *ctx = NULL;
    LnvGpuDevice *dev = NULL;
    LnvRender2D *r2d = NULL;
    LnvUi *ui = NULL;
    LnvGpuTexture tex = {0u};
    LnvGpuBuffer readback = {0u};
    LnvGpuDeviceDesc gd = lnv_gpu_device_desc_default();
    LnvGpuTextureDesc td;
    LnvGpuBufferDesc bd;
    LnvUiDesc ud = lnv_ui_desc_default();
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    LnvRender2DTarget rt;
    LnvCanvas *canvas = NULL;
    LnvNode root, win, outer, left_col, right_col;
    LnvNode r_cb, r_rb, r_sw, r_pb;
    LnvNode cb_focus, rb_hover, sw_hover, sl1, sl2, vsl, tt, tt_ico;
    LnvEvent ev;
    LnvRect bb;
    LnvValue v;
    size_t row_bytes, total_bytes;
    unsigned char *rgba = NULL;
    char msg[256];

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    gd.backend = backend;
    gd.flags = ui_g_device_flags(backend);
    LNV_REQUIRE(lnv_gpu_device_create(ctx, &gd, &dev) == LNV_OK);
    LNV_REQUIRE(lnv_render2d_create(dev, NULL, &r2d) == LNV_OK);

    memset(&td, 0, sizeof(td));
    td.size = (uint32_t)sizeof(td);
    td.width = UI_G_W;
    td.height = UI_G_H;
    td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_COPY_SRC;
    LNV_REQUIRE(lnv_gpu_texture_create(dev, &td, NULL, &tex) == LNV_OK);

    row_bytes = ((size_t)UI_G_W * 4u + 255u) & ~(size_t)255u;
    total_bytes = row_bytes * (size_t)UI_G_H;
    memset(&bd, 0, sizeof(bd));
    bd.size = (uint32_t)sizeof(bd);
    bd.byte_size = (uint64_t)total_bytes;
    bd.usage = LNV_GPU_BUFFER_COPY_DST;
    bd.memory = LNV_GPU_MEMORY_READBACK;
    LNV_REQUIRE(lnv_gpu_buffer_create(dev, &bd, NULL, &readback) == LNV_OK);

    ud.render2d = r2d;
    LNV_REQUIRE(lnv_ui_create(ctx, &ud, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_widget_window(ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_widget_icon(ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_widget_check_box(ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_widget_radio_button(ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_widget_switch(ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_widget_progress_bar(ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_widget_slider(ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_widget_tooltip(ui) == LNV_OK);

    root = lnv_ui_root(ui);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_WINDOW, &win) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_ROW, &outer) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COLUMN, &left_col) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COLUMN, &right_col) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(ui, root, win));
    LNV_CHECK_OK(lnv_node_append(ui, win, outer));
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_THICKNESS;
    v.u.thickness = lnv_thickness_all(12.0f);
    LNV_CHECK_OK(lnv_node_set(ui, outer, LNV_PROP_PADDING, &v));
    LNV_CHECK_OK(lnv_node_set_float(ui, outer, LNV_PROP_GAP, 16.0f));
    LNV_CHECK_OK(lnv_node_set_length(ui, left_col, LNV_PROP_WIDTH, lnv_length_dp(236.0f)));
    LNV_CHECK_OK(lnv_node_set_float(ui, left_col, LNV_PROP_GAP, 10.0f));
    LNV_CHECK_OK(lnv_node_set_float(ui, right_col, LNV_PROP_GAP, 10.0f));
    LNV_CHECK_OK(lnv_node_set_enum(ui, right_col, LNV_PROP_CROSS_ALIGN, 2u)); /* center */
    LNV_CHECK_OK(lnv_node_append(ui, outer, left_col));
    LNV_CHECK_OK(lnv_node_append(ui, outer, right_col));

    /* Row 0: CheckBoxes (unchecked, checked, indeterminate, disabled checked, focus-visible). */
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_ROW, &r_cb) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_float(ui, r_cb, LNV_PROP_GAP, 14.0f));
    LNV_CHECK_OK(lnv_node_append(ui, left_col, r_cb));
    {
        LnvNode cb0, cb1, cb2, cb3;
        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_CHECK_BOX, &cb0) == LNV_OK);
        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_CHECK_BOX, &cb1) == LNV_OK);
        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_CHECK_BOX, &cb2) == LNV_OK);
        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_CHECK_BOX, &cb3) == LNV_OK);
        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_CHECK_BOX, &cb_focus) == LNV_OK);
        LNV_CHECK_OK(lnv_node_set_bool(ui, cb1, LNV_PROP_CHECKED, true));
        LNV_CHECK_OK(lnv_node_set_bool(ui, cb2, LNV_PROP_INDETERMINATE, true));
        LNV_CHECK_OK(lnv_node_set_bool(ui, cb3, LNV_PROP_CHECKED, true));
        LNV_CHECK_OK(lnv_node_set_bool(ui, cb3, LNV_PROP_ENABLED, false));
        LNV_CHECK_OK(lnv_node_append(ui, r_cb, cb0));
        LNV_CHECK_OK(lnv_node_append(ui, r_cb, cb1));
        LNV_CHECK_OK(lnv_node_append(ui, r_cb, cb2));
        LNV_CHECK_OK(lnv_node_append(ui, r_cb, cb3));
        LNV_CHECK_OK(lnv_node_append(ui, r_cb, cb_focus));
    }

    /* Row 1: RadioButtons (unchecked, checked, hover, disabled checked). */
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_ROW, &r_rb) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_float(ui, r_rb, LNV_PROP_GAP, 14.0f));
    LNV_CHECK_OK(lnv_node_append(ui, left_col, r_rb));
    {
        LnvNode rb0, rb1, rb3;
        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_RADIO_BUTTON, &rb0) == LNV_OK);
        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_RADIO_BUTTON, &rb1) == LNV_OK);
        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_RADIO_BUTTON, &rb_hover) == LNV_OK);
        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_RADIO_BUTTON, &rb3) == LNV_OK);
        LNV_CHECK_OK(lnv_node_set_string(ui, rb1, LNV_PROP_GROUP_NAME, "g1"));
        LNV_CHECK_OK(lnv_node_set_bool(ui, rb1, LNV_PROP_CHECKED, true));
        LNV_CHECK_OK(lnv_node_set_string(ui, rb3, LNV_PROP_GROUP_NAME, "g2"));
        LNV_CHECK_OK(lnv_node_set_bool(ui, rb3, LNV_PROP_CHECKED, true));
        LNV_CHECK_OK(lnv_node_set_bool(ui, rb3, LNV_PROP_ENABLED, false));
        LNV_CHECK_OK(lnv_node_append(ui, r_rb, rb0));
        LNV_CHECK_OK(lnv_node_append(ui, r_rb, rb1));
        LNV_CHECK_OK(lnv_node_append(ui, r_rb, rb_hover));
        LNV_CHECK_OK(lnv_node_append(ui, r_rb, rb3));
    }

    /* Row 2: Switches (off, on, hover off, disabled on). */
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_ROW, &r_sw) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_float(ui, r_sw, LNV_PROP_GAP, 12.0f));
    LNV_CHECK_OK(lnv_node_append(ui, left_col, r_sw));
    {
        LnvNode sw0, sw1, sw3;
        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_SWITCH, &sw0) == LNV_OK);
        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_SWITCH, &sw1) == LNV_OK);
        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_SWITCH, &sw_hover) == LNV_OK);
        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_SWITCH, &sw3) == LNV_OK);
        LNV_CHECK_OK(lnv_node_set_bool(ui, sw1, LNV_PROP_CHECKED, true));
        LNV_CHECK_OK(lnv_node_set_bool(ui, sw3, LNV_PROP_CHECKED, true));
        LNV_CHECK_OK(lnv_node_set_bool(ui, sw3, LNV_PROP_ENABLED, false));
        LNV_CHECK_OK(lnv_node_append(ui, r_sw, sw0));
        LNV_CHECK_OK(lnv_node_append(ui, r_sw, sw1));
        LNV_CHECK_OK(lnv_node_append(ui, r_sw, sw_hover));
        LNV_CHECK_OK(lnv_node_append(ui, r_sw, sw3));
    }

    /* Row 3: ProgressBars (0%, 60%, 100%). */
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_ROW, &r_pb) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_float(ui, r_pb, LNV_PROP_GAP, 8.0f));
    LNV_CHECK_OK(lnv_node_append(ui, left_col, r_pb));
    {
        LnvNode pb0, pb1, pb2;
        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PROGRESS_BAR, &pb0) == LNV_OK);
        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PROGRESS_BAR, &pb1) == LNV_OK);
        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PROGRESS_BAR, &pb2) == LNV_OK);
        LNV_CHECK_OK(lnv_node_set_length(ui, pb0, LNV_PROP_WIDTH, lnv_length_dp(70.0f)));
        LNV_CHECK_OK(lnv_node_set_length(ui, pb1, LNV_PROP_WIDTH, lnv_length_dp(76.0f)));
        LNV_CHECK_OK(lnv_node_set_length(ui, pb2, LNV_PROP_WIDTH, lnv_length_dp(70.0f)));
        LNV_CHECK_OK(lnv_node_set_float(ui, pb0, LNV_PROP_VALUE, 0.0f));
        LNV_CHECK_OK(lnv_node_set_float(ui, pb1, LNV_PROP_VALUE, 60.0f));
        LNV_CHECK_OK(lnv_node_set_float(ui, pb2, LNV_PROP_VALUE, 100.0f));
        LNV_CHECK_OK(lnv_node_append(ui, r_pb, pb0));
        LNV_CHECK_OK(lnv_node_append(ui, r_pb, pb1));
        LNV_CHECK_OK(lnv_node_append(ui, r_pb, pb2));
    }

    /* Row 4-5: Two horizontal Sliders (35% normal, 75% focus-visible). */
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_SLIDER, &sl1) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_SLIDER, &sl2) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(ui, sl1, LNV_PROP_WIDTH, lnv_length_dp(230.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, sl2, LNV_PROP_WIDTH, lnv_length_dp(230.0f)));
    LNV_CHECK_OK(lnv_node_set_float(ui, sl1, LNV_PROP_VALUE, 35.0f));
    LNV_CHECK_OK(lnv_node_set_float(ui, sl2, LNV_PROP_VALUE, 75.0f));
    LNV_CHECK_OK(lnv_node_append(ui, left_col, sl1));
    LNV_CHECK_OK(lnv_node_append(ui, left_col, sl2));

    /* Right column: Vertical Slider (55%) + themed Tooltip box with vector Icon child. */
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_SLIDER, &vsl) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_enum(ui, vsl, LNV_PROP_ORIENTATION, 1u));
    LNV_CHECK_OK(lnv_node_set_length(ui, vsl, LNV_PROP_HEIGHT, lnv_length_dp(120.0f)));
    LNV_CHECK_OK(lnv_node_set_float(ui, vsl, LNV_PROP_VALUE, 55.0f));
    LNV_CHECK_OK(lnv_node_append(ui, right_col, vsl));

    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TOOLTIP, &tt) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_ICON, &tt_ico) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_string(ui, tt_ico, LNV_PROP_ICON_NAME, "info"));
    LNV_CHECK_OK(lnv_node_set_float(ui, tt_ico, LNV_PROP_ICON_SIZE, 16.0f));
    LNV_CHECK_OK(lnv_node_append(ui, tt, tt_ico));
    LNV_CHECK_OK(lnv_node_append(ui, right_col, tt));

    fi.width = (float)UI_G_W;
    fi.height = (float)UI_G_H;
    fi.content_scale = 1.0f;
    fi.time_ns = 16 * LNV_NS_PER_MS;
    LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(ui));

    /* Hover rb_hover and tab-focus sl2 (and cb_focus? focus is unique, so focus sl2 to verify thumb focus ring!). */
    (void)cb_focus;
    (void)sw_hover;
    bb = lnv_node_window_bounds(ui, rb_hover);
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_POINTER_MOVE;
    ev.timestamp_ns = 32 * LNV_NS_PER_MS;
    ev.u.pointer.pointer_id = 1u;
    ev.u.pointer.x = bb.x + bb.w * 0.5f;
    ev.u.pointer.y = bb.y + bb.h * 0.5f;
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    LNV_CHECK_OK(lnv_node_focus(ui, sl2, LNV_FOCUS_TAB));
    fi.time_ns = 32 * LNV_NS_PER_MS;
    LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(ui));

    /* Render & read back. */
    LNV_REQUIRE(lnv_gpu_begin_frame(dev, NULL) == LNV_OK);
    memset(&rt, 0, sizeof(rt));
    rt.size = (uint32_t)sizeof(rt);
    rt.texture = tex;
    rt.load = LNV_GPU_LOAD_CLEAR;
    rt.clear_color = lnv_color8(246u, 247u, 249u, 255u);
    rt.content_scale = 1.0f;
    rt.time_ns = fi.time_ns;
    LNV_REQUIRE(lnv_render2d_begin(r2d, &rt, &canvas) == LNV_OK);
    LNV_CHECK_OK(lnv_ui_draw(ui, canvas));
    LNV_CHECK_OK(lnv_render2d_end(r2d, canvas, NULL));
    {
        LnvGpuCommandBuffer *cmd = NULL;
        LnvGpuTextureRegion reg;
        memset(&reg, 0, sizeof(reg));
        reg.width = UI_G_W;
        reg.height = UI_G_H;
        LNV_REQUIRE(lnv_gpu_acquire_command_buffer(dev, &cmd) == LNV_OK);
        lnv_gpu_cmd_copy_texture_to_buffer(cmd, tex, &reg, readback, 0u, (uint32_t)row_bytes);
        LNV_REQUIRE(lnv_gpu_submit(dev, cmd) == LNV_OK);
    }
    LNV_REQUIRE(lnv_gpu_end_frame(dev) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_wait_idle(dev) == LNV_OK);

    rgba = (unsigned char *)malloc((size_t)UI_G_W * (size_t)UI_G_H * 4u);
    LNV_REQUIRE(rgba != NULL);
    {
        unsigned char *raw = (unsigned char *)malloc(total_bytes);
        uint32_t y;
        LNV_REQUIRE(raw != NULL);
        LNV_REQUIRE(lnv_gpu_buffer_read(dev, readback, 0u, raw, (uint64_t)total_bytes) == LNV_OK);
        for (y = 0u; y < UI_G_H; ++y) {
            memcpy(rgba + (size_t)y * (size_t)UI_G_W * 4u, raw + (size_t)y * row_bytes, (size_t)UI_G_W * 4u);
        }
        free(raw);
    }

    if (!golden_check(ui_g_backend_name(backend), "ui_widgets_p2_100", rgba, UI_G_W, UI_G_H, msg, sizeof(msg))) {
        lnv_test_failf(__FILE__, __LINE__, "%s", msg);
    }
    free(rgba);

    lnv_ui_destroy(ui);
    lnv_gpu_buffer_destroy(dev, readback);
    lnv_gpu_texture_destroy(dev, tex);
    lnv_render2d_destroy(r2d);
    lnv_gpu_device_destroy(dev);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

typedef struct UiGCanvasCtx {
    uint32_t calls;
    LnvResult mutate_res;
} UiGCanvasCtx;

static void ui_g_canvas_draw(LnvUi *ui, LnvNode node, LnvCanvas *canvas, LnvRect bounds, void *user)
{
    UiGCanvasCtx *cc = (UiGCanvasCtx *)user;
    LnvPaint bg = lnv_paint_solid(lnv_color8(239u, 246u, 255u, 255u));
    LnvPaint accent = lnv_paint_solid(lnv_color8(37u, 99u, 235u, 255u));
    LnvPaint overflow_red = lnv_paint_solid(lnv_color8(220u, 38u, 38u, 255u));
    LnvStroke st;
    cc->calls++;
    /* Verify read-only contract inside Canvas draw callback (RFC-0011 §6). */
    cc->mutate_res = lnv_node_set_bool(ui, node, LNV_PROP_ENABLED, false);
    lnv_canvas_fill_rect(canvas, bounds, &bg);
    /* Circle extending outside bounds proves Canvas default clip=true clips cleanly! */
    lnv_canvas_fill_ellipse(canvas, lnv_rect(bounds.w - 14.0f, -8.0f, 36.0f, 36.0f), &overflow_red);
    memset(&st, 0, sizeof(st));
    st.width = 2.0f;
    st.cap = LNV_STROKE_CAP_ROUND;
    lnv_canvas_stroke_line(canvas, lnv_vec2(6.0f, bounds.h - 6.0f), lnv_vec2(bounds.w - 6.0f, 6.0f), &st, &accent);
}

static void ui_g_run_p3_text_scene(LnvGpuBackend backend)
{
    const uint32_t W = 360u, H = 240u;
    LnvContext *ctx = NULL;
    LnvGpuDevice *dev = NULL;
    LnvRender2D *r2d = NULL;
    LnvTextEngine *te = NULL;
    LnvFontCollection *fc = NULL;
    uint8_t *ttf = NULL;
    size_t ttf_size = 0u;
    LnvUi *ui = NULL;
    LnvGpuTexture tex = {0u};
    LnvGpuBuffer readback = {0u};
    LnvRender2DImage img = {0u};
    LnvGpuDeviceDesc gd = lnv_gpu_device_desc_default();
    LnvGpuTextureDesc td;
    LnvGpuBufferDesc bd;
    LnvUiDesc ud = lnv_ui_desc_default();
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    LnvRender2DTarget rt;
    LnvCanvas *canvas = NULL;
    LnvNode root, win, col, title, btn_row, b1, b2, b3, ctrl_row, cb, rb, sw;
    LnvNode tf_row, tf_main, tf_ph, media_row, im_contain, im_cover, cv;
    UiGCanvasCtx cv_ctx;
    LnvValue v;
    LnvEvent ev;
    uint32_t iw = 0u, ih = 0u;
    size_t row_bytes, total_bytes;
    unsigned char *rgba = NULL;
    char msg[256];

    memset(&cv_ctx, 0, sizeof(cv_ctx));
    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    gd.backend = backend;
    gd.flags = ui_g_device_flags(backend);
    LNV_REQUIRE(lnv_gpu_device_create(ctx, &gd, &dev) == LNV_OK);
    LNV_REQUIRE(lnv_render2d_create(dev, NULL, &r2d) == LNV_OK);
    LNV_REQUIRE(lnv_text_engine_create(ctx, NULL, &te) == LNV_OK);

    /* Deterministic repo test font (identical across Windows / Linux / macOS / Android). */
    ttf = lnv_build_synth_multiscript_ttf("LnvTestSans", &ttf_size);
    LNV_REQUIRE(ttf != NULL && ttf_size > 0u);
    {
        LnvFontSource src;
        LnvFontCollectionDesc fcd;
        memset(&src, 0, sizeof(src));
        memset(&fcd, 0, sizeof(fcd));
        src.data = ttf;
        src.data_size = ttf_size;
        fcd.size = (uint32_t)sizeof(fcd);
        fcd.sources = &src;
        fcd.source_count = 1u;
        fcd.flags = LNV_FONT_COLLECTION_NO_SYSTEM;
        LNV_REQUIRE(lnv_font_collection_create(te, &fcd, &fc) == LNV_OK);
    }

    /* Create a 32x16 4-quadrant RGBA test image and verify lnv_render2d_image_size! */
    {
        uint8_t px[32u * 16u * 4u];
        uint32_t x, y;
        LnvRender2DImageDesc id;
        for (y = 0u; y < 16u; ++y) {
            for (x = 0u; x < 32u; ++x) {
                uint8_t *p = &px[(y * 32u + x) * 4u];
                bool right = x >= 16u;
                bool bot = y >= 8u;
                p[0] = (!right && !bot) ? 239u : (right && bot ? 34u : 59u);
                p[1] = (!right && bot) ? 197u : (right && !bot ? 130u : 68u);
                p[2] = (right && !bot) ? 246u : ((!right && bot) ? 94u : 68u);
                p[3] = 255u;
            }
        }
        memset(&id, 0, sizeof(id));
        id.size = (uint32_t)sizeof(id);
        id.width = 32u;
        id.height = 16u;
        id.format = LNV_RENDER2D_IMAGE_RGBA8;
        id.pixels = px;
        id.row_pitch = 32u * 4u;
        LNV_REQUIRE(lnv_render2d_image_create(r2d, &id, &img) == LNV_OK);
        LNV_CHECK_OK(lnv_render2d_image_size(r2d, img, &iw, &ih));
        LNV_CHECK_EQ_U64(iw, 32u);
        LNV_CHECK_EQ_U64(ih, 16u);
    }

    memset(&td, 0, sizeof(td));
    td.size = (uint32_t)sizeof(td);
    td.width = W;
    td.height = H;
    td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_COPY_SRC;
    LNV_REQUIRE(lnv_gpu_texture_create(dev, &td, NULL, &tex) == LNV_OK);

    row_bytes = ((size_t)W * 4u + 255u) & ~(size_t)255u;
    total_bytes = row_bytes * (size_t)H;
    memset(&bd, 0, sizeof(bd));
    bd.size = (uint32_t)sizeof(bd);
    bd.byte_size = (uint64_t)total_bytes;
    bd.usage = LNV_GPU_BUFFER_COPY_DST;
    bd.memory = LNV_GPU_MEMORY_READBACK;
    LNV_REQUIRE(lnv_gpu_buffer_create(dev, &bd, NULL, &readback) == LNV_OK);

    ud.render2d = r2d;
    ud.text = te;
    ud.fonts = fc;
    LNV_REQUIRE(lnv_ui_create(ctx, &ud, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);

    root = lnv_ui_root(ui);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_WINDOW, &win) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COLUMN, &col) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(ui, root, win));
    LNV_CHECK_OK(lnv_node_append(ui, win, col));
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_THICKNESS;
    v.u.thickness = lnv_thickness_all(10.0f);
    LNV_CHECK_OK(lnv_node_set(ui, col, LNV_PROP_PADDING, &v));
    LNV_CHECK_OK(lnv_node_set_float(ui, col, LNV_PROP_GAP, 8.0f));

    /* Row 0: Text widget. */
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TEXT, &title) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_string(ui, title, LNV_PROP_TEXT, "Lunivect UI Widgets"));
    LNV_CHECK_OK(lnv_node_set_float(ui, title, LNV_PROP_FONT_SIZE, 16.0f));
    LNV_CHECK_OK(lnv_node_append(ui, col, title));

    /* Row 1: Text-bearing Buttons (primary / secondary / danger). */
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_ROW, &btn_row) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_float(ui, btn_row, LNV_PROP_GAP, 8.0f));
    LNV_CHECK_OK(lnv_node_append(ui, col, btn_row));
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_BUTTON, &b1) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_BUTTON, &b2) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_BUTTON, &b3) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_enum(ui, b1, LNV_PROP_VARIANT, 0u));
    LNV_CHECK_OK(lnv_node_set_string(ui, b1, LNV_PROP_TEXT, "Save"));
    LNV_CHECK_OK(lnv_node_set_string(ui, b2, LNV_PROP_TEXT, "Cancel"));
    LNV_CHECK_OK(lnv_node_set_enum(ui, b3, LNV_PROP_VARIANT, 3u));
    LNV_CHECK_OK(lnv_node_set_string(ui, b3, LNV_PROP_TEXT, "Delete"));
    LNV_CHECK_OK(lnv_node_append(ui, btn_row, b1));
    LNV_CHECK_OK(lnv_node_append(ui, btn_row, b2));
    LNV_CHECK_OK(lnv_node_append(ui, btn_row, b3));

    /* Row 2: Text-bearing CheckBox, RadioButton, Switch. */
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_ROW, &ctrl_row) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_float(ui, ctrl_row, LNV_PROP_GAP, 12.0f));
    LNV_CHECK_OK(lnv_node_append(ui, col, ctrl_row));
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_CHECK_BOX, &cb) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_RADIO_BUTTON, &rb) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_SWITCH, &sw) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_bool(ui, cb, LNV_PROP_CHECKED, true));
    LNV_CHECK_OK(lnv_node_set_string(ui, cb, LNV_PROP_TEXT, "Opt"));
    LNV_CHECK_OK(lnv_node_set_bool(ui, rb, LNV_PROP_CHECKED, true));
    LNV_CHECK_OK(lnv_node_set_string(ui, rb, LNV_PROP_TEXT, "One"));
    LNV_CHECK_OK(lnv_node_set_bool(ui, sw, LNV_PROP_CHECKED, true));
    LNV_CHECK_OK(lnv_node_set_string(ui, sw, LNV_PROP_TEXT, "On"));
    LNV_CHECK_OK(lnv_node_append(ui, ctrl_row, cb));
    LNV_CHECK_OK(lnv_node_append(ui, ctrl_row, rb));
    LNV_CHECK_OK(lnv_node_append(ui, ctrl_row, sw));

    /* Row 3: TextField with text+selection+caret & TextField with placeholder. */
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_ROW, &tf_row) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_float(ui, tf_row, LNV_PROP_GAP, 8.0f));
    LNV_CHECK_OK(lnv_node_append(ui, col, tf_row));
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TEXT_FIELD, &tf_main) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TEXT_FIELD, &tf_ph) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(ui, tf_main, LNV_PROP_WIDTH, lnv_length_dp(166.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, tf_ph, LNV_PROP_WIDTH, lnv_length_dp(166.0f)));
    LNV_CHECK_OK(lnv_node_set_string(ui, tf_main, LNV_PROP_TEXT, "Hello UI"));
    LNV_CHECK_OK(lnv_node_set_string(ui, tf_ph, LNV_PROP_PLACEHOLDER, "Search..."));
    LNV_CHECK_OK(lnv_node_append(ui, tf_row, tf_main));
    LNV_CHECK_OK(lnv_node_append(ui, tf_row, tf_ph));

    /* Row 4: Image (contain + cover) + Canvas with custom clipped draw callback. */
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_ROW, &media_row) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_float(ui, media_row, LNV_PROP_GAP, 10.0f));
    LNV_CHECK_OK(lnv_node_append(ui, col, media_row));
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_IMAGE, &im_contain) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_IMAGE, &im_cover) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_CANVAS, &cv) == LNV_OK);
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_IMAGE;
    v.u.image = img;
    LNV_CHECK_OK(lnv_node_set(ui, im_contain, LNV_PROP_SOURCE, &v));
    LNV_CHECK_OK(lnv_node_set_enum(ui, im_contain, LNV_PROP_FIT, 0u)); /* contain */
    LNV_CHECK_OK(lnv_node_set_length(ui, im_contain, LNV_PROP_WIDTH, lnv_length_dp(80.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, im_contain, LNV_PROP_HEIGHT, lnv_length_dp(44.0f)));
    LNV_CHECK_OK(lnv_node_set(ui, im_cover, LNV_PROP_SOURCE, &v));
    LNV_CHECK_OK(lnv_node_set_enum(ui, im_cover, LNV_PROP_FIT, 1u)); /* cover */
    LNV_CHECK_OK(lnv_node_set_length(ui, im_cover, LNV_PROP_WIDTH, lnv_length_dp(60.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, im_cover, LNV_PROP_HEIGHT, lnv_length_dp(44.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, cv, LNV_PROP_WIDTH, lnv_length_dp(120.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, cv, LNV_PROP_HEIGHT, lnv_length_dp(44.0f)));
    LNV_CHECK_OK(lnv_ui_canvas_set_draw(ui, cv, ui_g_canvas_draw, &cv_ctx));
    LNV_CHECK_OK(lnv_node_append(ui, media_row, im_contain));
    LNV_CHECK_OK(lnv_node_append(ui, media_row, im_cover));
    LNV_CHECK_OK(lnv_node_append(ui, media_row, cv));

    /* Frame 1 + focus tf_main and select trailing "UI" so selection highlight + caret render deterministically! */
    fi.width = (float)W;
    fi.height = (float)H;
    fi.content_scale = 1.0f;
    fi.time_ns = 16 * LNV_NS_PER_MS;
    LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(ui));

    LNV_CHECK_OK(lnv_node_focus(ui, tf_main, LNV_FOCUS_PROGRAM));
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_KEY_DOWN;
    ev.timestamp_ns = 32 * LNV_NS_PER_MS;
    ev.u.key.key = LNV_KEY_END;
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    ev.u.key.key = LNV_KEY_LEFT;
    ev.u.key.mods = LNV_MOD_SHIFT;
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    fi.time_ns = 32 * LNV_NS_PER_MS;
    LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(ui));

    LNV_REQUIRE(lnv_gpu_begin_frame(dev, NULL) == LNV_OK);
    memset(&rt, 0, sizeof(rt));
    rt.size = (uint32_t)sizeof(rt);
    rt.texture = tex;
    rt.load = LNV_GPU_LOAD_CLEAR;
    rt.clear_color = lnv_color8(246u, 247u, 249u, 255u);
    rt.content_scale = 1.0f;
    rt.time_ns = fi.time_ns;
    LNV_REQUIRE(lnv_render2d_begin(r2d, &rt, &canvas) == LNV_OK);
    LNV_CHECK_OK(lnv_ui_draw(ui, canvas));
    LNV_CHECK_OK(lnv_render2d_end(r2d, canvas, NULL));
    LNV_CHECK_EQ_U64(cv_ctx.calls, 1u);
    LNV_CHECK_EQ_INT(cv_ctx.mutate_res, LNV_ERR_PRECONDITION);
    {
        LnvGpuCommandBuffer *cmd = NULL;
        LnvGpuTextureRegion reg;
        memset(&reg, 0, sizeof(reg));
        reg.width = W;
        reg.height = H;
        LNV_REQUIRE(lnv_gpu_acquire_command_buffer(dev, &cmd) == LNV_OK);
        lnv_gpu_cmd_copy_texture_to_buffer(cmd, tex, &reg, readback, 0u, (uint32_t)row_bytes);
        LNV_REQUIRE(lnv_gpu_submit(dev, cmd) == LNV_OK);
    }
    LNV_REQUIRE(lnv_gpu_end_frame(dev) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_wait_idle(dev) == LNV_OK);

    rgba = (unsigned char *)malloc((size_t)W * (size_t)H * 4u);
    LNV_REQUIRE(rgba != NULL);
    {
        unsigned char *raw = (unsigned char *)malloc(total_bytes);
        uint32_t y;
        LNV_REQUIRE(raw != NULL);
        LNV_REQUIRE(lnv_gpu_buffer_read(dev, readback, 0u, raw, (uint64_t)total_bytes) == LNV_OK);
        for (y = 0u; y < H; ++y) {
            memcpy(rgba + (size_t)y * (size_t)W * 4u, raw + (size_t)y * row_bytes, (size_t)W * 4u);
        }
        free(raw);
    }

    if (!golden_check(ui_g_backend_name(backend), "ui_widgets_p3_text_100", rgba, W, H, msg, sizeof(msg))) {
        lnv_test_failf(__FILE__, __LINE__, "%s", msg);
    }
    free(rgba);

    lnv_ui_destroy(ui);
    lnv_render2d_image_destroy(r2d, img);
    /* Destroyed image handle must return LNV_ERR_STALE_HANDLE from lnv_render2d_image_size. */
    LNV_CHECK_EQ_INT(lnv_render2d_image_size(r2d, img, &iw, &ih), LNV_ERR_STALE_HANDLE);
    LNV_CHECK_EQ_U64(iw, 0u);
    LNV_CHECK_EQ_U64(ih, 0u);
    lnv_font_collection_release(fc);
    free(ttf);
    lnv_text_engine_destroy(te);
    lnv_gpu_buffer_destroy(dev, readback);
    lnv_gpu_texture_destroy(dev, tex);
    lnv_render2d_destroy(r2d);
    lnv_gpu_device_destroy(dev);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

static void ui_g_run_real_font_scene(LnvGpuBackend backend)
{
    const uint32_t W = 420u, H = 260u;
    LnvContext *ctx = NULL;
    LnvGpuDevice *dev = NULL;
    LnvRender2D *r2d = NULL;
    LnvTextEngine *te = NULL;
    LnvFontCollection *fc = NULL;
    void *ttf = NULL;
    size_t ttf_size = 0u;
    LnvUi *ui = NULL;
    LnvGpuTexture tex = {0u};
    LnvGpuBuffer readback = {0u};
    LnvGpuDeviceDesc gd = lnv_gpu_device_desc_default();
    LnvGpuTextureDesc td;
    LnvGpuBufferDesc bd;
    LnvUiDesc ud = lnv_ui_desc_default();
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    LnvRender2DTarget rt;
    LnvCanvas *canvas = NULL;
    LnvNode root, col, title, sub, btn_row, ctrl_row, tf1, tf2;
    size_t row_bytes, total_bytes;
    unsigned char *rgba = NULL;
    char msg[256];

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    gd.backend = backend;
    gd.flags = ui_g_device_flags(backend);
    LNV_REQUIRE(lnv_gpu_device_create(ctx, &gd, &dev) == LNV_OK);
    LNV_REQUIRE(lnv_render2d_create(dev, NULL, &r2d) == LNV_OK);
    LNV_REQUIRE(lnv_text_engine_create(ctx, NULL, &te) == LNV_OK);

    /* Load vendored OFL-1.1 IBM Plex Sans Regular for real-typeface human visual inspection. */
    {
        FILE *fp = fopen(LNV_GOLDEN_FONT_PATH, "rb");
        long fsz = 0;
        LNV_REQUIRE(fp != NULL);
        LNV_REQUIRE(fseek(fp, 0, SEEK_END) == 0);
        fsz = ftell(fp);
        LNV_REQUIRE(fsz > 0 && fseek(fp, 0, SEEK_SET) == 0);
        ttf_size = (size_t)fsz;
        ttf = malloc(ttf_size);
        LNV_REQUIRE(ttf != NULL);
        LNV_REQUIRE(fread(ttf, 1u, ttf_size, fp) == ttf_size);
        fclose(fp);
    }
    LNV_REQUIRE(ttf != NULL && ttf_size > 0u);
    {
        LnvFontSource src;
        LnvFontCollectionDesc fcd;
        memset(&src, 0, sizeof(src));
        memset(&fcd, 0, sizeof(fcd));
        src.data = (const uint8_t *)ttf;
        src.data_size = ttf_size;
        fcd.size = (uint32_t)sizeof(fcd);
        fcd.sources = &src;
        fcd.source_count = 1u;
        fcd.flags = LNV_FONT_COLLECTION_NO_SYSTEM;
        LNV_REQUIRE(lnv_font_collection_create(te, &fcd, &fc) == LNV_OK);
    }

    memset(&td, 0, sizeof(td));
    td.size = (uint32_t)sizeof(td);
    td.width = W;
    td.height = H;
    td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_COPY_SRC;
    LNV_REQUIRE(lnv_gpu_texture_create(dev, &td, NULL, &tex) == LNV_OK);

    row_bytes = (((size_t)W * 4u) + 255u) & ~(size_t)255u;
    total_bytes = row_bytes * (size_t)H;
    memset(&bd, 0, sizeof(bd));
    bd.size = (uint32_t)sizeof(bd);
    bd.byte_size = (uint64_t)total_bytes;
    bd.usage = LNV_GPU_BUFFER_COPY_DST;
    bd.memory = LNV_GPU_MEMORY_READBACK;
    LNV_REQUIRE(lnv_gpu_buffer_create(dev, &bd, NULL, &readback) == LNV_OK);

    ud.render2d = r2d;
    ud.text = te;
    ud.fonts = fc;
    LNV_REQUIRE(lnv_ui_create(ctx, &ud, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);

    root = lnv_ui_root(ui);
    LNV_CHECK_OK(lnv_node_set_string(ui, root, LNV_PROP_FONT_FAMILY, "IBM Plex Sans"));
    LNV_CHECK_OK(lnv_node_set_float(ui, root, LNV_PROP_FONT_SIZE, 14.0f));

    {
        LnvNode win;
        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_WINDOW, &win) == LNV_OK);
        LNV_CHECK_OK(lnv_node_set_length(ui, win, LNV_PROP_WIDTH, lnv_length_dp((float)W)));
        LNV_CHECK_OK(lnv_node_set_length(ui, win, LNV_PROP_HEIGHT, lnv_length_dp((float)H)));
        LNV_CHECK_OK(lnv_node_append(ui, root, win));

        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COLUMN, &col) == LNV_OK);
        LNV_CHECK_OK(lnv_node_set_float(ui, col, LNV_PROP_GAP, 8.0f));
        {
            LnvValue pv;
            memset(&pv, 0, sizeof(pv));
            pv.type = LNV_VALUE_THICKNESS;
            pv.u.thickness = lnv_thickness_all(12.0f);
            LNV_CHECK_OK(lnv_node_set(ui, col, LNV_PROP_PADDING, &pv));
        }
        LNV_CHECK_OK(lnv_node_append(ui, win, col));
    }

    /* Heading + crisp body copy. */
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TEXT, &title) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_string(ui, title, LNV_PROP_TEXT, "Lunivect Real-Font Visual Check"));
    LNV_CHECK_OK(lnv_node_set_float(ui, title, LNV_PROP_FONT_SIZE, 18.0f));
    LNV_CHECK_OK(lnv_node_append(ui, col, title));

    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TEXT, &sub) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_string(ui, sub, LNV_PROP_TEXT, "Sphinx of black quartz, judge my vow. 0123456789"));
    LNV_CHECK_OK(lnv_node_set_float(ui, sub, LNV_PROP_FONT_SIZE, 13.0f));
    LNV_CHECK_OK(lnv_node_set_color(ui, sub, LNV_PROP_FOREGROUND, lnv_color8(90u, 98u, 110u, 255u)));
    LNV_CHECK_OK(lnv_node_append(ui, col, sub));

    /* 4 Button variants with real typography. */
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_ROW, &btn_row) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_float(ui, btn_row, LNV_PROP_GAP, 8.0f));
    LNV_CHECK_OK(lnv_node_append(ui, col, btn_row));
    {
        static const char *const labels[4] = {"Primary", "Secondary", "Ghost", "Danger"};
        static const uint32_t vars[4] = {0u, 1u, 2u, 3u};
        int i;
        for (i = 0; i < 4; ++i) {
            LnvNode b;
            LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_BUTTON, &b) == LNV_OK);
            LNV_CHECK_OK(lnv_node_set_enum(ui, b, LNV_PROP_VARIANT, vars[i]));
            LNV_CHECK_OK(lnv_node_set_string(ui, b, LNV_PROP_TEXT, labels[i]));
            LNV_CHECK_OK(lnv_node_append(ui, btn_row, b));
        }
    }

    /* Controls row: CheckBox, RadioButton, Switch. */
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_ROW, &ctrl_row) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_float(ui, ctrl_row, LNV_PROP_GAP, 14.0f));
    LNV_CHECK_OK(lnv_node_append(ui, col, ctrl_row));
    {
        LnvNode cb, rb, sw;
        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_CHECK_BOX, &cb) == LNV_OK);
        LNV_CHECK_OK(lnv_node_set_string(ui, cb, LNV_PROP_TEXT, "Enable sync"));
        LNV_CHECK_OK(lnv_node_set_bool(ui, cb, LNV_PROP_CHECKED, true));
        LNV_CHECK_OK(lnv_node_append(ui, ctrl_row, cb));

        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_RADIO_BUTTON, &rb) == LNV_OK);
        LNV_CHECK_OK(lnv_node_set_string(ui, rb, LNV_PROP_TEXT, "Native DPI"));
        LNV_CHECK_OK(lnv_node_set_bool(ui, rb, LNV_PROP_CHECKED, true));
        LNV_CHECK_OK(lnv_node_append(ui, ctrl_row, rb));

        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_SWITCH, &sw) == LNV_OK);
        LNV_CHECK_OK(lnv_node_set_string(ui, sw, LNV_PROP_TEXT, "Dark"));
        LNV_CHECK_OK(lnv_node_set_bool(ui, sw, LNV_PROP_CHECKED, true));
        LNV_CHECK_OK(lnv_node_append(ui, ctrl_row, sw));
    }

    /* Slider + ProgressBar. */
    {
        LnvNode sl, pb;
        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_SLIDER, &sl) == LNV_OK);
        LNV_CHECK_OK(lnv_node_set_length(ui, sl, LNV_PROP_WIDTH, lnv_length_dp(396.0f)));
        LNV_CHECK_OK(lnv_node_set_float(ui, sl, LNV_PROP_VALUE, 64.0f));
        LNV_CHECK_OK(lnv_node_append(ui, col, sl));

        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PROGRESS_BAR, &pb) == LNV_OK);
        LNV_CHECK_OK(lnv_node_set_length(ui, pb, LNV_PROP_WIDTH, lnv_length_dp(396.0f)));
        LNV_CHECK_OK(lnv_node_set_float(ui, pb, LNV_PROP_VALUE, 72.0f));
        LNV_CHECK_OK(lnv_node_append(ui, col, pb));
    }

    /* Two TextFields: focused with real text + placeholder. */
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TEXT_FIELD, &tf1) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(ui, tf1, LNV_PROP_WIDTH, lnv_length_dp(396.0f)));
    LNV_CHECK_OK(lnv_node_set_string(ui, tf1, LNV_PROP_TEXT, "IBM Plex Sans (OFL-1.1) — Ready"));
    LNV_CHECK_OK(lnv_node_append(ui, col, tf1));

    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TEXT_FIELD, &tf2) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(ui, tf2, LNV_PROP_WIDTH, lnv_length_dp(396.0f)));
    LNV_CHECK_OK(lnv_node_set_string(ui, tf2, LNV_PROP_PLACEHOLDER, "Search widgets and properties..."));
    LNV_CHECK_OK(lnv_node_append(ui, col, tf2));

    fi.width = (float)W;
    fi.height = (float)H;
    fi.content_scale = 1.0f;
    fi.time_ns = 16 * LNV_NS_PER_MS;
    LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(ui));
    LNV_CHECK_OK(lnv_node_focus(ui, tf1, LNV_FOCUS_PROGRAM));
    {
        LnvEvent ev;
        memset(&ev, 0, sizeof(ev));
        ev.type = LNV_EVENT_KEY_DOWN;
        ev.timestamp_ns = 32 * LNV_NS_PER_MS;
        ev.u.key.key = LNV_KEY_END;
        LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    }
    fi.time_ns = 32 * LNV_NS_PER_MS;
    LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(ui));

    LNV_REQUIRE(lnv_gpu_begin_frame(dev, NULL) == LNV_OK);
    memset(&rt, 0, sizeof(rt));
    rt.size = (uint32_t)sizeof(rt);
    rt.texture = tex;
    rt.load = LNV_GPU_LOAD_CLEAR;
    rt.clear_color = lnv_color8(248u, 249u, 251u, 255u);
    rt.content_scale = 1.0f;
    rt.time_ns = fi.time_ns;
    LNV_REQUIRE(lnv_render2d_begin(r2d, &rt, &canvas) == LNV_OK);
    LNV_CHECK_OK(lnv_ui_draw(ui, canvas));
    LNV_CHECK_OK(lnv_render2d_end(r2d, canvas, NULL));
    {
        LnvGpuCommandBuffer *cmd = NULL;
        LnvGpuTextureRegion reg;
        memset(&reg, 0, sizeof(reg));
        reg.width = W;
        reg.height = H;
        LNV_REQUIRE(lnv_gpu_acquire_command_buffer(dev, &cmd) == LNV_OK);
        lnv_gpu_cmd_copy_texture_to_buffer(cmd, tex, &reg, readback, 0u, (uint32_t)row_bytes);
        LNV_REQUIRE(lnv_gpu_submit(dev, cmd) == LNV_OK);
    }
    LNV_REQUIRE(lnv_gpu_end_frame(dev) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_wait_idle(dev) == LNV_OK);

    rgba = (unsigned char *)malloc((size_t)W * (size_t)H * 4u);
    LNV_REQUIRE(rgba != NULL);
    {
        unsigned char *raw = (unsigned char *)malloc(total_bytes);
        uint32_t y;
        LNV_REQUIRE(raw != NULL);
        LNV_REQUIRE(lnv_gpu_buffer_read(dev, readback, 0u, raw, (uint64_t)total_bytes) == LNV_OK);
        for (y = 0u; y < H; ++y) {
            memcpy(rgba + (size_t)y * (size_t)W * 4u, raw + (size_t)y * row_bytes, (size_t)W * 4u);
        }
        free(raw);
    }

    if (!golden_check(ui_g_backend_name(backend), "ui_widgets_real_font_100", rgba, W, H, msg, sizeof(msg))) {
        lnv_test_failf(__FILE__, __LINE__, "%s", msg);
    }
    free(rgba);

    lnv_ui_destroy(ui);
    lnv_font_collection_release(fc);
    free(ttf);
    lnv_text_engine_destroy(te);
    lnv_gpu_buffer_destroy(dev, readback);
    lnv_gpu_texture_destroy(dev, tex);
    lnv_render2d_destroy(r2d);
    lnv_gpu_device_destroy(dev);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

static void ui_g_fill_video_nv12_(uint8_t *y_plane, uint8_t *uv_plane, uint32_t w, uint32_t h)
{
    /* BT.709 limited-range 6-bar test pattern with white inner border & center crosshair so
     * contain / cover / fill / none / scaleDown and rounded-rect clipping are unmistakable. */
    static const uint8_t k_y[6] = {205u, 173u, 152u, 114u,  76u,  44u};
    static const uint8_t k_u[6] = { 16u,  42u, 166u, 102u, 224u, 240u};
    static const uint8_t k_v[6] = {138u,  26u,  16u, 240u, 212u, 118u};
    uint32_t x, y;
    for (y = 0u; y < h; ++y) {
        for (x = 0u; x < w; ++x) {
            bool border = (x < 3u || x + 3u >= w || y < 3u || y + 3u >= h);
            bool cross = (x == w / 2u || y == h / 2u);
            if (border) {
                y_plane[y * w + x] = 235u;
            } else if (cross) {
                y_plane[y * w + x] = 16u;
            } else {
                uint32_t bar = (x * 6u) / w;
                if (bar > 5u) bar = 5u;
                y_plane[y * w + x] = k_y[bar];
            }
        }
    }
    for (y = 0u; y < h / 2u; ++y) {
        for (x = 0u; x < w / 2u; ++x) {
            bool border = (x < 2u || x + 2u >= w / 2u || y < 2u || y + 2u >= h / 2u);
            uint32_t bar = (x * 6u) / (w / 2u);
            if (bar > 5u) bar = 5u;
            uv_plane[(y * (w / 2u) + x) * 2u + 0u] = border ? 128u : k_u[bar];
            uv_plane[(y * (w / 2u) + x) * 2u + 1u] = border ? 128u : k_v[bar];
        }
    }
}

static void ui_g_run_video_view_scene(LnvGpuBackend backend)
{
    const uint32_t W = 640u, H = 400u;
    const uint32_t VW = 128u, VH = 72u;
    LnvContext *ctx = NULL;
    LnvGpuDevice *dev = NULL;
    LnvRender2D *r2d = NULL;
    LnvTextEngine *te = NULL;
    LnvFontCollection *fc = NULL;
    void *ttf = NULL;
    size_t ttf_size = 0u;
    LnvUi *ui = NULL;
    LnvGpuTexture tex = {0u}, y_tex = {0u}, uv_tex = {0u};
    LnvGpuBuffer readback = {0u};
    LnvGpuDeviceDesc gd = lnv_gpu_device_desc_default();
    LnvGpuTextureDesc td;
    LnvGpuBufferDesc bd;
    LnvUiDesc ud = lnv_ui_desc_default();
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    LnvRender2DTarget rt;
    LnvCanvas *canvas = NULL;
    LnvNode root, win, col, top_row, hero;
    LnvGpuYuvFrame frame;
    uint8_t y_px[128 * 72];
    uint8_t uv_px[64 * 36 * 2];
    size_t row_bytes, total_bytes;
    unsigned char *rgba = NULL;
    char msg[256];
    uint32_t i;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    gd.backend = backend;
    gd.flags = ui_g_device_flags(backend);
    LNV_REQUIRE(lnv_gpu_device_create(ctx, &gd, &dev) == LNV_OK);
    LNV_REQUIRE(lnv_render2d_create(dev, NULL, &r2d) == LNV_OK);
    LNV_REQUIRE(lnv_text_engine_create(ctx, NULL, &te) == LNV_OK);

    {
        FILE *fp = fopen(LNV_GOLDEN_FONT_PATH, "rb");
        long fsz = 0;
        LNV_REQUIRE(fp != NULL);
        LNV_REQUIRE(fseek(fp, 0, SEEK_END) == 0);
        fsz = ftell(fp);
        LNV_REQUIRE(fsz > 0 && fseek(fp, 0, SEEK_SET) == 0);
        ttf_size = (size_t)fsz;
        ttf = malloc(ttf_size);
        LNV_REQUIRE(ttf != NULL);
        LNV_REQUIRE(fread(ttf, 1u, ttf_size, fp) == ttf_size);
        fclose(fp);
    }
    {
        LnvFontSource src;
        LnvFontCollectionDesc fcd;
        memset(&src, 0, sizeof(src));
        memset(&fcd, 0, sizeof(fcd));
        src.data = (const uint8_t *)ttf;
        src.data_size = ttf_size;
        fcd.size = (uint32_t)sizeof(fcd);
        fcd.sources = &src;
        fcd.source_count = 1u;
        fcd.flags = LNV_FONT_COLLECTION_NO_SYSTEM;
        LNV_REQUIRE(lnv_font_collection_create(te, &fcd, &fc) == LNV_OK);
    }

    memset(&td, 0, sizeof(td));
    td.size = (uint32_t)sizeof(td);
    td.width = W;
    td.height = H;
    td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_COPY_SRC;
    LNV_REQUIRE(lnv_gpu_texture_create(dev, &td, NULL, &tex) == LNV_OK);

    ui_g_fill_video_nv12_(y_px, uv_px, VW, VH);
    {
        LnvGpuTextureData init_y = {y_px, VW};
        LnvGpuTextureData init_uv = {uv_px, VW};
        td.width = VW;
        td.height = VH;
        td.format = LNV_GPU_FORMAT_R8_UNORM;
        td.usage = LNV_GPU_TEXTURE_SAMPLED | LNV_GPU_TEXTURE_COPY_DST;
        LNV_REQUIRE(lnv_gpu_texture_create(dev, &td, &init_y, &y_tex) == LNV_OK);

        td.width = VW / 2u;
        td.height = VH / 2u;
        td.format = LNV_GPU_FORMAT_RG8_UNORM;
        LNV_REQUIRE(lnv_gpu_texture_create(dev, &td, &init_uv, &uv_tex) == LNV_OK);
    }

    row_bytes = (((size_t)W * 4u) + 255u) & ~(size_t)255u;
    total_bytes = row_bytes * (size_t)H;
    memset(&bd, 0, sizeof(bd));
    bd.size = (uint32_t)sizeof(bd);
    bd.byte_size = (uint64_t)total_bytes;
    bd.usage = LNV_GPU_BUFFER_COPY_DST;
    bd.memory = LNV_GPU_MEMORY_READBACK;
    LNV_REQUIRE(lnv_gpu_buffer_create(dev, &bd, NULL, &readback) == LNV_OK);

    ud.render2d = r2d;
    ud.text = te;
    ud.fonts = fc;
    LNV_REQUIRE(lnv_ui_create(ctx, &ud, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED) ==
                LNV_OK);

    root = lnv_ui_root(ui);
    LNV_CHECK_OK(lnv_node_set_string(ui, root, LNV_PROP_FONT_FAMILY, "IBM Plex Sans"));
    LNV_CHECK_OK(lnv_node_set_float(ui, root, LNV_PROP_FONT_SIZE, 12.0f));

    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_WINDOW, &win) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(ui, win, LNV_PROP_WIDTH, lnv_length_dp((float)W)));
    LNV_CHECK_OK(lnv_node_set_length(ui, win, LNV_PROP_HEIGHT, lnv_length_dp((float)H)));
    {
        LnvValue bv;
        memset(&bv, 0, sizeof(bv));
        bv.type = LNV_VALUE_BRUSH;
        bv.u.brush = lnv_paint_solid(lnv_color8(20u, 24u, 32u, 255u));
        LNV_CHECK_OK(lnv_node_set(ui, win, LNV_PROP_BACKGROUND, &bv));
    }
    LNV_CHECK_OK(lnv_node_append(ui, root, win));

    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COLUMN, &col) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_float(ui, col, LNV_PROP_GAP, 12.0f));
    {
        LnvValue pv;
        memset(&pv, 0, sizeof(pv));
        pv.type = LNV_VALUE_THICKNESS;
        pv.u.thickness = lnv_thickness_all(14.0f);
        LNV_CHECK_OK(lnv_node_set(ui, col, LNV_PROP_PADDING, &pv));
    }
    LNV_CHECK_OK(lnv_node_append(ui, win, col));

    memset(&frame, 0, sizeof(frame));
    frame.size = (uint32_t)sizeof(frame);
    frame.layout = LNV_YUV_LAYOUT_NV12;
    frame.color_space.matrix = LNV_COLOR_MATRIX_BT709;
    frame.color_space.range = LNV_COLOR_RANGE_LIMITED;
    frame.color_space.transfer = LNV_COLOR_TRANSFER_SDR_SRGB;
    frame.width = VW;
    frame.height = VH;
    frame.plane_count = 2u;
    frame.planes[0] = y_tex;
    frame.planes[1] = uv_tex;

    /* Top row: 5 VideoView fit modes (contain, cover, fill, none, scaleDown) with rounded-rect clip. */
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_ROW, &top_row) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_float(ui, top_row, LNV_PROP_GAP, 8.0f));
    LNV_CHECK_OK(lnv_node_append(ui, col, top_row));
    {
        static const char *const k_fit_labels[5] = {"contain", "cover", "fill", "none", "scaleDown"};
        for (i = 0u; i < 5u; ++i) {
            LnvNode card, lbl, vv;
            LnvValue crv;
            LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COLUMN, &card) == LNV_OK);
            LNV_CHECK_OK(lnv_node_set_float(ui, card, LNV_PROP_GAP, 4.0f));
            LNV_CHECK_OK(lnv_node_append(ui, top_row, card));

            LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TEXT, &lbl) == LNV_OK);
            LNV_CHECK_OK(lnv_node_set_string(ui, lbl, LNV_PROP_TEXT, k_fit_labels[i]));
            LNV_CHECK_OK(lnv_node_set_color(ui, lbl, LNV_PROP_FOREGROUND, lnv_color8(210u, 218u, 232u, 255u)));
            LNV_CHECK_OK(lnv_node_append(ui, card, lbl));

            LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_VIDEO_VIEW, &vv) == LNV_OK);
            LNV_CHECK_OK(lnv_node_set_length(ui, vv, LNV_PROP_WIDTH, lnv_length_dp(116.0f)));
            LNV_CHECK_OK(lnv_node_set_length(ui, vv, LNV_PROP_HEIGHT, lnv_length_dp(96.0f)));
            {
                LnvValue bv;
                memset(&bv, 0, sizeof(bv));
                bv.type = LNV_VALUE_BRUSH;
                bv.u.brush = lnv_paint_solid(lnv_color8(10u, 12u, 16u, 255u));
                LNV_CHECK_OK(lnv_node_set(ui, vv, LNV_PROP_BACKGROUND, &bv));
            }
            memset(&crv, 0, sizeof(crv));
            crv.type = LNV_VALUE_CORNER_RADII;
            crv.u.radii = lnv_corner_radii(10.0f);
            LNV_CHECK_OK(lnv_node_set(ui, vv, LNV_PROP_CORNER_RADIUS, &crv));
            LNV_CHECK_OK(lnv_node_set_enum(ui, vv, LNV_PROP_FIT, i));
            LNV_CHECK_OK(lnv_video_view_set_frame(ui, vv, &frame, VW, VH));
            LNV_CHECK_OK(lnv_node_append(ui, card, vv));
        }
    }

    /* Bottom hero: rounded VideoView with border + styled subtitle pills (top line + bottom default). */
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_VIDEO_VIEW, &hero) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(ui, hero, LNV_PROP_WIDTH, lnv_length_dp(612.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, hero, LNV_PROP_HEIGHT, lnv_length_dp(242.0f)));
    {
        LnvValue bv;
        memset(&bv, 0, sizeof(bv));
        bv.type = LNV_VALUE_BRUSH;
        bv.u.brush = lnv_paint_solid(lnv_color8(12u, 14u, 20u, 255u));
        LNV_CHECK_OK(lnv_node_set(ui, hero, LNV_PROP_BACKGROUND, &bv));
        bv.u.brush = lnv_paint_solid(lnv_color8(72u, 130u, 236u, 255u));
        LNV_CHECK_OK(lnv_node_set(ui, hero, LNV_PROP_BORDER_BRUSH, &bv));
    }
    {
        LnvValue btv, crv;
        memset(&btv, 0, sizeof(btv));
        btv.type = LNV_VALUE_THICKNESS;
        btv.u.thickness = lnv_thickness_all(2.0f);
        LNV_CHECK_OK(lnv_node_set(ui, hero, LNV_PROP_BORDER_THICKNESS, &btv));
        memset(&crv, 0, sizeof(crv));
        crv.type = LNV_VALUE_CORNER_RADII;
        crv.u.radii = lnv_corner_radii(16.0f);
        LNV_CHECK_OK(lnv_node_set(ui, hero, LNV_PROP_CORNER_RADIUS, &crv));
    }
    LNV_CHECK_OK(lnv_node_set_enum(ui, hero, LNV_PROP_FIT, 1u)); /* cover */
    LNV_CHECK_OK(lnv_node_set_color(ui, hero, LNV_PROP_TINT, lnv_color8(220u, 224u, 232u, 255u)));
    LNV_CHECK_OK(lnv_node_set_float(ui, hero, LNV_PROP_SUBTITLE_FONT_SIZE, 18.0f));
    LNV_CHECK_OK(lnv_node_set_float(ui, hero, LNV_PROP_SUBTITLE_MARGIN_BOTTOM, 18.0f));
    LNV_CHECK_OK(lnv_video_view_set_frame(ui, hero, &frame, VW, VH));
    {
        LnvVideoSubtitleSpan spans[3];
        LnvVideoSubtitleCue cues[2];
        static const char k_main[] = "VideoView: Bold, Italic & Highlighted Subtitle";
        static const char k_top[]  = "Chapter 1 - NV12 BT.709 Overlay";
        memset(spans, 0, sizeof(spans));
        spans[0].byte_offset = 11u;
        spans[0].byte_len = 4u;
        spans[0].style_flags = LNV_VIDEO_SUB_STYLE_BOLD;
        spans[1].byte_offset = 17u;
        spans[1].byte_len = 6u;
        spans[1].style_flags = LNV_VIDEO_SUB_STYLE_ITALIC | LNV_VIDEO_SUB_STYLE_UNDERLINE;
        spans[2].byte_offset = 26u;
        spans[2].byte_len = 11u;
        spans[2].style_flags = LNV_VIDEO_SUB_STYLE_BOLD | LNV_VIDEO_SUB_STYLE_COLOR;
        spans[2].color = lnv_color8(255u, 224u, 64u, 255u);

        memset(cues, 0, sizeof(cues));
        cues[0].utf8 = k_top;
        cues[0].utf8_size = (uint32_t)(sizeof(k_top) - 1u);
        cues[0].align = 1u; /* start */
        cues[0].line_percent = 8.0f;

        cues[1].utf8 = k_main;
        cues[1].utf8_size = (uint32_t)(sizeof(k_main) - 1u);
        cues[1].spans = spans;
        cues[1].span_count = 3u;
        cues[1].align = 0u; /* center */
        cues[1].line_percent = -1.0f;

        LNV_CHECK_OK(lnv_video_view_set_subtitle(ui, hero, cues, 2u));
    }
    LNV_CHECK_OK(lnv_node_append(ui, col, hero));

    fi.width = (float)W;
    fi.height = (float)H;
    fi.content_scale = 1.0f;
    fi.time_ns = 16 * LNV_NS_PER_MS;
    LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(ui));

    LNV_REQUIRE(lnv_gpu_begin_frame(dev, NULL) == LNV_OK);
    memset(&rt, 0, sizeof(rt));
    rt.size = (uint32_t)sizeof(rt);
    rt.texture = tex;
    rt.load = LNV_GPU_LOAD_CLEAR;
    rt.clear_color = lnv_color8(20u, 24u, 32u, 255u);
    rt.content_scale = 1.0f;
    rt.time_ns = fi.time_ns;
    LNV_REQUIRE(lnv_render2d_begin(r2d, &rt, &canvas) == LNV_OK);
    LNV_CHECK_OK(lnv_ui_draw(ui, canvas));
    LNV_CHECK_EQ_INT(lnv_canvas_error(canvas), LNV_OK);
    LNV_CHECK_OK(lnv_render2d_end(r2d, canvas, NULL));
    {
        LnvGpuCommandBuffer *cmd = NULL;
        LnvGpuTextureRegion reg;
        memset(&reg, 0, sizeof(reg));
        reg.width = W;
        reg.height = H;
        LNV_REQUIRE(lnv_gpu_acquire_command_buffer(dev, &cmd) == LNV_OK);
        lnv_gpu_cmd_copy_texture_to_buffer(cmd, tex, &reg, readback, 0u, (uint32_t)row_bytes);
        LNV_REQUIRE(lnv_gpu_submit(dev, cmd) == LNV_OK);
    }
    LNV_REQUIRE(lnv_gpu_end_frame(dev) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_wait_idle(dev) == LNV_OK);

    rgba = (unsigned char *)malloc((size_t)W * (size_t)H * 4u);
    LNV_REQUIRE(rgba != NULL);
    {
        unsigned char *raw = (unsigned char *)malloc(total_bytes);
        uint32_t y;
        LNV_REQUIRE(raw != NULL);
        LNV_REQUIRE(lnv_gpu_buffer_read(dev, readback, 0u, raw, (uint64_t)total_bytes) == LNV_OK);
        for (y = 0u; y < H; ++y) {
            memcpy(rgba + (size_t)y * (size_t)W * 4u, raw + (size_t)y * row_bytes, (size_t)W * 4u);
        }
        free(raw);
    }

    if (!golden_check(ui_g_backend_name(backend), "ui_video_view_100", rgba, W, H, msg, sizeof(msg))) {
        lnv_test_failf(__FILE__, __LINE__, "%s", msg);
    }
    free(rgba);

    lnv_ui_destroy(ui);
    lnv_font_collection_release(fc);
    free(ttf);
    lnv_text_engine_destroy(te);
    lnv_gpu_buffer_destroy(dev, readback);
    lnv_gpu_texture_destroy(dev, uv_tex);
    lnv_gpu_texture_destroy(dev, y_tex);
    lnv_gpu_texture_destroy(dev, tex);
    lnv_render2d_destroy(r2d);
    lnv_gpu_device_destroy(dev);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

#if defined(LNV_GOLDEN_D3D11)
static void test_golden_ui_d3d11_p1(void) { ui_g_run_p1_scene(LNV_GPU_BACKEND_D3D11); }
static void test_golden_ui_d3d11_p2(void) { ui_g_run_p2_scene(LNV_GPU_BACKEND_D3D11); }
static void test_golden_ui_d3d11_p3(void) { ui_g_run_p3_text_scene(LNV_GPU_BACKEND_D3D11); }
static void test_golden_ui_d3d11_real_font(void) { ui_g_run_real_font_scene(LNV_GPU_BACKEND_D3D11); }
static void test_golden_ui_d3d11_video_view(void) { ui_g_run_video_view_scene(LNV_GPU_BACKEND_D3D11); }
LNV_TEST_SUITE(golden_ui_d3d11) = {
    {"golden.d3d11.ui_widgets_p1_100", test_golden_ui_d3d11_p1},
    {"golden.d3d11.ui_widgets_p2_100", test_golden_ui_d3d11_p2},
    {"golden.d3d11.ui_widgets_p3_text_100", test_golden_ui_d3d11_p3},
    {"golden.d3d11.ui_widgets_real_font_100", test_golden_ui_d3d11_real_font},
    {"golden.d3d11.ui_video_view_100", test_golden_ui_d3d11_video_view},
};
LNV_TEST_SUITE_COUNT(golden_ui_d3d11);
#endif

#if defined(LNV_GOLDEN_VULKAN)
static void test_golden_ui_vulkan_p1(void) { ui_g_run_p1_scene(LNV_GPU_BACKEND_VULKAN); }
static void test_golden_ui_vulkan_p2(void) { ui_g_run_p2_scene(LNV_GPU_BACKEND_VULKAN); }
static void test_golden_ui_vulkan_p3(void) { ui_g_run_p3_text_scene(LNV_GPU_BACKEND_VULKAN); }
static void test_golden_ui_vulkan_real_font(void) { ui_g_run_real_font_scene(LNV_GPU_BACKEND_VULKAN); }
static void test_golden_ui_vulkan_video_view(void) { ui_g_run_video_view_scene(LNV_GPU_BACKEND_VULKAN); }
LNV_TEST_SUITE(golden_ui_vulkan) = {
    {"golden.vulkan.ui_widgets_p1_100", test_golden_ui_vulkan_p1},
    {"golden.vulkan.ui_widgets_p2_100", test_golden_ui_vulkan_p2},
    {"golden.vulkan.ui_widgets_p3_text_100", test_golden_ui_vulkan_p3},
    {"golden.vulkan.ui_widgets_real_font_100", test_golden_ui_vulkan_real_font},
    {"golden.vulkan.ui_video_view_100", test_golden_ui_vulkan_video_view},
};
LNV_TEST_SUITE_COUNT(golden_ui_vulkan);
#endif

#if defined(LNV_GOLDEN_METAL)
static void test_golden_ui_metal_p1(void) { ui_g_run_p1_scene(LNV_GPU_BACKEND_METAL); }
static void test_golden_ui_metal_p2(void) { ui_g_run_p2_scene(LNV_GPU_BACKEND_METAL); }
static void test_golden_ui_metal_p3(void) { ui_g_run_p3_text_scene(LNV_GPU_BACKEND_METAL); }
static void test_golden_ui_metal_real_font(void) { ui_g_run_real_font_scene(LNV_GPU_BACKEND_METAL); }
static void test_golden_ui_metal_video_view(void) { ui_g_run_video_view_scene(LNV_GPU_BACKEND_METAL); }
LNV_TEST_SUITE(golden_ui_metal) = {
    {"golden.metal.ui_widgets_p1_100", test_golden_ui_metal_p1},
    {"golden.metal.ui_widgets_p2_100", test_golden_ui_metal_p2},
    {"golden.metal.ui_widgets_p3_text_100", test_golden_ui_metal_p3},
    {"golden.metal.ui_widgets_real_font_100", test_golden_ui_metal_real_font},
    {"golden.metal.ui_video_view_100", test_golden_ui_metal_video_view},
};
LNV_TEST_SUITE_COUNT(golden_ui_metal);
#endif
