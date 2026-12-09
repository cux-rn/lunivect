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
#include "lunivect/core.h"
#include "lunivect/gpu.h"
#include "lunivect/render2d.h"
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

#if defined(LNV_GOLDEN_D3D11)
static void test_golden_ui_d3d11_p1(void) { ui_g_run_p1_scene(LNV_GPU_BACKEND_D3D11); }
static void test_golden_ui_d3d11_p2(void) { ui_g_run_p2_scene(LNV_GPU_BACKEND_D3D11); }
LNV_TEST_SUITE(golden_ui_d3d11) = {
    {"golden.d3d11.ui_widgets_p1_100", test_golden_ui_d3d11_p1},
    {"golden.d3d11.ui_widgets_p2_100", test_golden_ui_d3d11_p2},
};
LNV_TEST_SUITE_COUNT(golden_ui_d3d11);
#endif

#if defined(LNV_GOLDEN_VULKAN)
static void test_golden_ui_vulkan_p1(void) { ui_g_run_p1_scene(LNV_GPU_BACKEND_VULKAN); }
static void test_golden_ui_vulkan_p2(void) { ui_g_run_p2_scene(LNV_GPU_BACKEND_VULKAN); }
LNV_TEST_SUITE(golden_ui_vulkan) = {
    {"golden.vulkan.ui_widgets_p1_100", test_golden_ui_vulkan_p1},
    {"golden.vulkan.ui_widgets_p2_100", test_golden_ui_vulkan_p2},
};
LNV_TEST_SUITE_COUNT(golden_ui_vulkan);
#endif

#if defined(LNV_GOLDEN_METAL)
static void test_golden_ui_metal_p1(void) { ui_g_run_p1_scene(LNV_GPU_BACKEND_METAL); }
static void test_golden_ui_metal_p2(void) { ui_g_run_p2_scene(LNV_GPU_BACKEND_METAL); }
LNV_TEST_SUITE(golden_ui_metal) = {
    {"golden.metal.ui_widgets_p1_100", test_golden_ui_metal_p1},
    {"golden.metal.ui_widgets_p2_100", test_golden_ui_metal_p2},
};
LNV_TEST_SUITE_COUNT(golden_ui_metal);
#endif
