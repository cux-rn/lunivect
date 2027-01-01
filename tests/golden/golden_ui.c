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
#include "test_feature_font.h"
#include "test_named_font.h"
#include "test_synth_font.h"
#include "lunivect/core.h"
#include "lunivect/gpu.h"
#include "lunivect/render2d.h"
#include "golden_wide.h"
#include "lunivect/render2d_text.h"
#include "lunivect/text.h"
#include "lunivect/render2d_effects.h"
#include "lunivect/ui.h"
#include "lunivect/ui_custom.h"
#include "lunivect/ui_drag.h"
#include "lunivect/ui_pickers.h"
#include "lunivect/ui_pro.h"
#include "lunivect/ui_workbench.h"
#if defined(LNV_GOLDEN_HAS_UI_INTERNAL)
#include "ui_internal.h"
#endif

#include <math.h>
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
    if (backend == LNV_GPU_BACKEND_D3D11 || backend == LNV_GPU_BACKEND_D3D12) {
        if (!ui_g_env_on("LNV_GOLDEN_HARDWARE")) flags |= LNV_GPU_DEVICE_SOFTWARE;
    } else if (backend == LNV_GPU_BACKEND_VULKAN) {
        if (!ui_g_env_on("LNV_GOLDEN_HARDWARE")) flags |= LNV_GPU_DEVICE_SOFTWARE;
        if (!ui_g_env_on("LNV_TEST_VK_VALIDATION")) flags &= ~LNV_GPU_DEVICE_DEBUG;
    } else if (backend == LNV_GPU_BACKEND_GLES3) {
        if (!ui_g_env_on("LNV_GOLDEN_HARDWARE")) flags |= LNV_GPU_DEVICE_SOFTWARE;
    }
    return flags;
}

static const char *ui_g_backend_name(LnvGpuBackend backend)
{
    switch (backend) {
    case LNV_GPU_BACKEND_D3D11:  return "d3d11";
    case LNV_GPU_BACKEND_D3D12:  return "d3d12";
    case LNV_GPU_BACKEND_VULKAN: return "vulkan";
    case LNV_GPU_BACKEND_METAL:  return "metal";
    case LNV_GPU_BACKEND_GLES3:  return "gles3";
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
    LNV_CHECK_OK(lnv_node_set_enum(ui, right_col, LNV_PROP_CROSS_ALIGN, LNV_PROP_CROSS_ALIGN_CENTER));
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

static void ui_g_run_rich_text_scene(LnvGpuBackend backend)
{
    const uint32_t W = 420u;
    const uint32_t H = 220u;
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
    LnvRender2DTarget rt_target;
    LnvCanvas *canvas = NULL;
    LnvNode root, win, col, rt_head, rt_body;
    size_t row_bytes, total_bytes;
    unsigned char *rgba = NULL;
    char msg[256];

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
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(
                    ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_PRO) == LNV_OK);

    root = lnv_ui_root(ui);
    LNV_CHECK_OK(lnv_node_set_string(ui, root, LNV_PROP_FONT_FAMILY, "IBM Plex Sans"));
    LNV_CHECK_OK(lnv_node_set_float(ui, root, LNV_PROP_FONT_SIZE, 14.0f));

    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_WINDOW, &win) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(ui, win, LNV_PROP_WIDTH, lnv_length_dp((float)W)));
    LNV_CHECK_OK(lnv_node_set_length(ui, win, LNV_PROP_HEIGHT, lnv_length_dp((float)H)));
    LNV_CHECK_OK(lnv_node_append(ui, root, win));

    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COLUMN, &col) == LNV_OK);
    {
        LnvValue pv;
        memset(&pv, 0, sizeof(pv));
        pv.type = LNV_VALUE_THICKNESS;
        pv.u.thickness = lnv_thickness_all(16.0f);
        LNV_CHECK_OK(lnv_node_set(ui, col, LNV_PROP_PADDING, &pv));
    }
    LNV_CHECK_OK(lnv_node_set_float(ui, col, LNV_PROP_GAP, 12.0f));
    LNV_CHECK_OK(lnv_node_append(ui, win, col));

    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_RICH_TEXT, &rt_head) == LNV_OK);
    {
        LnvRichTextSpan hspans[2];
        memset(hspans, 0, sizeof(hspans));
        hspans[0].text_utf8 = "RichText ";
        hspans[0].text_len = 9u;
        hspans[0].style = LNV_RICH_TEXT_BOLD | LNV_RICH_TEXT_CUSTOM_COLOR;
        hspans[0].color = lnv_color8(28u, 38u, 58u, 255u);
        hspans[0].font_scale = 1.35f;

        hspans[1].text_utf8 = "Showcase";
        hspans[1].text_len = 8u;
        hspans[1].style = LNV_RICH_TEXT_ITALIC | LNV_RICH_TEXT_CUSTOM_COLOR;
        hspans[1].color = lnv_color8(24u, 110u, 210u, 255u);
        hspans[1].font_scale = 1.35f;
        LNV_CHECK_OK(lnv_rich_text_set_spans(ui, rt_head, hspans, 2u));
    }
    LNV_CHECK_OK(lnv_node_append(ui, col, rt_head));

    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_RICH_TEXT, &rt_body) == LNV_OK);
    {
        LnvRichTextSpan bspans[7];
        memset(bspans, 0, sizeof(bspans));
        bspans[0].text_utf8 = "Plain ";
        bspans[0].text_len = 6u;

        bspans[1].text_utf8 = "Bold ";
        bspans[1].text_len = 5u;
        bspans[1].style = LNV_RICH_TEXT_BOLD;

        bspans[2].text_utf8 = "Italic ";
        bspans[2].text_len = 7u;
        bspans[2].style = LNV_RICH_TEXT_ITALIC;

        bspans[3].text_utf8 = "Strike ";
        bspans[3].text_len = 7u;
        bspans[3].style = LNV_RICH_TEXT_STRIKETHROUGH | LNV_RICH_TEXT_CUSTOM_COLOR;
        bspans[3].color = lnv_color8(240u, 110u, 110u, 255u);

        bspans[4].text_utf8 = "Small ";
        bspans[4].text_len = 6u;
        bspans[4].font_scale = 0.85f;

        bspans[5].text_utf8 = "Docs";
        bspans[5].text_len = 4u;
        bspans[5].style = LNV_RICH_TEXT_UNDERLINE;
        bspans[5].link_id = 1u;

        bspans[6].text_utf8 = " / API";
        bspans[6].text_len = 6u;
        bspans[6].link_id = 2u;

        LNV_CHECK_OK(lnv_rich_text_set_spans(ui, rt_body, bspans, 7u));
    }
    LNV_CHECK_OK(lnv_node_append(ui, col, rt_body));

    /* Focus rt_body and tab to first link so link focus ring + selection highlight render. */
    LNV_CHECK_OK(lnv_node_focus(ui, rt_body, LNV_FOCUS_TAB));
    fi.width = (float)W;
    fi.height = (float)H;
    fi.content_scale = 1.0f;
    fi.time_ns = 16 * LNV_NS_PER_MS;
    LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(ui));
    {
        LnvEvent ev;
        uint32_t s_idx;
        memset(&ev, 0, sizeof(ev));
        ev.type = LNV_EVENT_KEY_DOWN;
        ev.timestamp_ns = 20 * LNV_NS_PER_MS;
        ev.u.key.key = LNV_KEY_TAB;
        LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
        for (s_idx = 0u; s_idx < 5u; ++s_idx) {
            memset(&ev, 0, sizeof(ev));
            ev.type = LNV_EVENT_KEY_DOWN;
            ev.timestamp_ns = (21 + (int64_t)s_idx) * LNV_NS_PER_MS;
            ev.u.key.key = LNV_KEY_RIGHT;
            ev.u.key.mods = LNV_MOD_SHIFT;
            LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
        }
    }
    fi.time_ns = 32 * LNV_NS_PER_MS;
    LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(ui));

    LNV_REQUIRE(lnv_gpu_begin_frame(dev, NULL) == LNV_OK);
    memset(&rt_target, 0, sizeof(rt_target));
    rt_target.size = (uint32_t)sizeof(rt_target);
    rt_target.texture = tex;
    rt_target.load = LNV_GPU_LOAD_CLEAR;
    rt_target.clear_color = lnv_color8(20u, 24u, 32u, 255u);
    rt_target.content_scale = 1.0f;
    rt_target.time_ns = fi.time_ns;
    LNV_REQUIRE(lnv_render2d_begin(r2d, &rt_target, &canvas) == LNV_OK);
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

    if (!golden_check(ui_g_backend_name(backend), "ui_rich_text_100", rgba, W, H, msg, sizeof(msg))) {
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

static void ui_g_run_pro_widgets_scene(LnvGpuBackend backend)
{
    const uint32_t W = 440u;
    const uint32_t H = 260u;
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
    LnvRender2DTarget rt_target;
    LnvCanvas *canvas = NULL;
    LnvNode root, win, col, top_row, ta, spin, combo, toast;
    size_t row_bytes, total_bytes;
    unsigned char *rgba = NULL;
    char msg[256];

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
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(
                    ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_PRO) == LNV_OK);

    root = lnv_ui_root(ui);
    LNV_CHECK_OK(lnv_node_set_string(ui, root, LNV_PROP_FONT_FAMILY, "IBM Plex Sans"));
    LNV_CHECK_OK(lnv_node_set_float(ui, root, LNV_PROP_FONT_SIZE, 13.0f));

    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_WINDOW, &win) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(ui, win, LNV_PROP_WIDTH, lnv_length_dp((float)W)));
    LNV_CHECK_OK(lnv_node_set_length(ui, win, LNV_PROP_HEIGHT, lnv_length_dp((float)H)));
    LNV_CHECK_OK(lnv_node_append(ui, root, win));

    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COLUMN, &col) == LNV_OK);
    {
        LnvValue pv;
        memset(&pv, 0, sizeof(pv));
        pv.type = LNV_VALUE_THICKNESS;
        pv.u.thickness = lnv_thickness_all(14.0f);
        LNV_CHECK_OK(lnv_node_set(ui, col, LNV_PROP_PADDING, &pv));
    }
    LNV_CHECK_OK(lnv_node_set_float(ui, col, LNV_PROP_GAP, 10.0f));
    LNV_CHECK_OK(lnv_node_append(ui, win, col));

    /* Row 1: SpinBox + ComboBox */
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_ROW, &top_row) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_float(ui, top_row, LNV_PROP_GAP, 12.0f));
    LNV_CHECK_OK(lnv_node_append(ui, col, top_row));

    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_SPIN_BOX, &spin) == LNV_OK);
    LNV_CHECK_OK(lnv_spin_box_set_range(ui, spin, 0.0, 100.0, 0.5, 1));
    LNV_CHECK_OK(lnv_spin_box_set_value(ui, spin, 5.0));
    LNV_CHECK_OK(lnv_node_append(ui, top_row, spin));

    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COMBO_BOX, &combo) == LNV_OK);
    {
        const char *items[3] = {"Vulkan", "D3D12", "Metal"};
        LNV_CHECK_OK(lnv_combo_box_set_items(ui, combo, items, 3u));
        LNV_CHECK_OK(lnv_node_set_int(ui, combo, LNV_PROP_SELECTED_INDEX, 0));
    }
    LNV_CHECK_OK(lnv_node_append(ui, top_row, combo));

    /* Row 2: TextArea */
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TEXT_AREA, &ta) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(ui, ta, LNV_PROP_WIDTH, lnv_length_dp(412.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, ta, LNV_PROP_HEIGHT, lnv_length_dp(90.0f)));
    LNV_CHECK_OK(lnv_text_area_set_text(
        ui, ta, "Lunivect Phase 5 Pro Widgets\nTextArea line two with selection", 61u));
    LNV_CHECK_OK(lnv_text_area_set_selection(ui, ta, (LnvTextRange){9u, 16u}));
    LNV_CHECK_OK(lnv_node_append(ui, col, ta));

    /* Row 3: Toast */
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TOAST, &toast) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(ui, toast, LNV_PROP_WIDTH, lnv_length_dp(412.0f)));
    {
        LnvToastDesc tdesc = lnv_toast_desc_default();
        tdesc.severity = LNV_TOAST_SUCCESS;
        tdesc.title_utf8 = "Build Complete";
        tdesc.message_utf8 = "All 4 Phase 5 Pro widgets rendered cleanly.";
        LNV_CHECK_OK(lnv_toast_host_push(ui, toast, &tdesc, NULL));
    }
    LNV_CHECK_OK(lnv_node_append(ui, col, toast));

    fi.width = (float)W;
    fi.height = (float)H;
    fi.content_scale = 1.0f;
    fi.time_ns = 16 * LNV_NS_PER_MS;
    LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(ui));

    LNV_REQUIRE(lnv_gpu_begin_frame(dev, NULL) == LNV_OK);
    memset(&rt_target, 0, sizeof(rt_target));
    rt_target.size = (uint32_t)sizeof(rt_target);
    rt_target.texture = tex;
    rt_target.load = LNV_GPU_LOAD_CLEAR;
    rt_target.clear_color = lnv_color8(20u, 24u, 32u, 255u);
    rt_target.content_scale = 1.0f;
    rt_target.time_ns = fi.time_ns;
    LNV_REQUIRE(lnv_render2d_begin(r2d, &rt_target, &canvas) == LNV_OK);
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

    if (!golden_check(ui_g_backend_name(backend), "ui_widgets_pro_100", rgba, W, H, msg, sizeof(msg))) {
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

static void ui_g_run_text_area_wrap_sel_scene(LnvGpuBackend backend, uint32_t mode)
{
    /* mode: 0 = Light, 1 = Dark, 2 = RTL (Light theme + multiscript synth font) */
    const uint32_t W = 320u, H = 170u;
    const char *name = (mode == 1u) ? "ui_text_area_wrap_sel_dark_100"
                     : (mode == 2u) ? "ui_text_area_wrap_sel_rtl_100"
                                    : "ui_text_area_wrap_sel_light_100";
    LnvContext *ctx = NULL;
    LnvGpuDevice *dev = NULL;
    LnvRender2D *r2d = NULL;
    LnvTextEngine *te = NULL;
    LnvFontCollection *fc = NULL;
    LnvTheme *theme = NULL;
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
    LnvRender2DTarget rt_target;
    LnvCanvas *canvas = NULL;
    LnvNode root, win, col, ta;
    size_t row_bytes, total_bytes;
    unsigned char *rgba = NULL;
    char msg[256];

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    gd.backend = backend;
    gd.flags = ui_g_device_flags(backend);
    LNV_REQUIRE(lnv_gpu_device_create(ctx, &gd, &dev) == LNV_OK);
    LNV_REQUIRE(lnv_render2d_create(dev, NULL, &r2d) == LNV_OK);
    LNV_REQUIRE(lnv_text_engine_create(ctx, NULL, &te) == LNV_OK);

    if (mode == 2u) {
        ttf = lnv_build_synth_multiscript_ttf("LnvTestSans", &ttf_size);
        LNV_REQUIRE(ttf != NULL && ttf_size > 0u);
    } else {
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

    row_bytes = (((size_t)W * 4u) + 255u) & ~(size_t)255u;
    total_bytes = row_bytes * (size_t)H;
    memset(&bd, 0, sizeof(bd));
    bd.size = (uint32_t)sizeof(bd);
    bd.byte_size = (uint64_t)total_bytes;
    bd.usage = LNV_GPU_BUFFER_COPY_DST;
    bd.memory = LNV_GPU_MEMORY_READBACK;
    LNV_REQUIRE(lnv_gpu_buffer_create(dev, &bd, NULL, &readback) == LNV_OK);

    if (mode == 1u) {
        LNV_REQUIRE(lnv_theme_create_builtin(ctx, LNV_BUILTIN_THEME_DARK, NULL, &theme) == LNV_OK);
        ud.theme = theme;
    } else {
        LNV_REQUIRE(lnv_theme_create_builtin(ctx, LNV_BUILTIN_THEME_LIGHT, NULL, &theme) == LNV_OK);
        ud.theme = theme;
    }
    ud.render2d = r2d;
    ud.text = te;
    ud.fonts = fc;
    LNV_REQUIRE(lnv_ui_create(ctx, &ud, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(
                    ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_PRO) == LNV_OK);

    root = lnv_ui_root(ui);
    if (mode == 2u) {
        LNV_CHECK_OK(lnv_node_set_enum(ui, root, LNV_PROP_DIRECTION, 2u)); /* RTL */
    }
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_WINDOW, &win) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(ui, win, LNV_PROP_WIDTH, lnv_length_dp((float)W)));
    LNV_CHECK_OK(lnv_node_set_length(ui, win, LNV_PROP_HEIGHT, lnv_length_dp((float)H)));
    LNV_CHECK_OK(lnv_node_append(ui, root, win));

    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COLUMN, &col) == LNV_OK);
    {
        LnvValue pv;
        memset(&pv, 0, sizeof(pv));
        pv.type = LNV_VALUE_THICKNESS;
        pv.u.thickness = lnv_thickness_all(14.0f);
        LNV_CHECK_OK(lnv_node_set(ui, col, LNV_PROP_PADDING, &pv));
    }
    LNV_CHECK_OK(lnv_node_append(ui, win, col));

    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TEXT_AREA, &ta) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(ui, ta, LNV_PROP_WIDTH, lnv_length_dp(210.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, ta, LNV_PROP_HEIGHT, lnv_length_dp(136.0f)));
    LNV_CHECK_OK(lnv_node_set_bool(ui, ta, LNV_PROP_WORD_WRAP, true));
    LNV_CHECK_OK(lnv_node_set_int(ui, ta, LNV_PROP_TAB_SIZE, 4));
    if (mode == 2u) {
        const char *rtl_txt = "\xD8\xA7\xD8\xA8\xD8\xAA \xD7\x90\xD7\x91\xD7\x92 \xD8\xA7\xD8\xA8\xD8\xAA "
                              "RTL wrap test line\n\t\xD8\xA7\xD8\xA8\xD8\xAA \xD7\x90\xD7\x91\xD7\x92";
        LNV_CHECK_OK(lnv_text_area_set_text(ui, ta, rtl_txt, strlen(rtl_txt)));
        LNV_CHECK_OK(lnv_text_area_set_selection(ui, ta, (LnvTextRange){7u, 27u}));
    } else {
        const char *txt = "Wrapped line with selection spanning across a soft wrap boundary!\n"
                          "\tIndented tab line\nShort final line.";
        LNV_CHECK_OK(lnv_text_area_set_text(ui, ta, txt, strlen(txt)));
        LNV_CHECK_OK(lnv_text_area_set_selection(ui, ta, (LnvTextRange){18u, 52u}));
    }
    LNV_CHECK_OK(lnv_node_append(ui, col, ta));
    LNV_CHECK_OK(lnv_node_focus(ui, ta, LNV_FOCUS_TAB));

    fi.width = (float)W;
    fi.height = (float)H;
    fi.content_scale = 1.0f;
    fi.time_ns = 16 * LNV_NS_PER_MS;
    LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(ui));

    LNV_REQUIRE(lnv_gpu_begin_frame(dev, NULL) == LNV_OK);
    memset(&rt_target, 0, sizeof(rt_target));
    rt_target.size = (uint32_t)sizeof(rt_target);
    rt_target.texture = tex;
    rt_target.load = LNV_GPU_LOAD_CLEAR;
    rt_target.clear_color = (mode == 1u) ? lnv_color8(24u, 26u, 32u, 255u) : lnv_color8(242u, 244u, 248u, 255u);
    rt_target.content_scale = 1.0f;
    rt_target.time_ns = fi.time_ns;
    LNV_REQUIRE(lnv_render2d_begin(r2d, &rt_target, &canvas) == LNV_OK);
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

    if (!golden_check(ui_g_backend_name(backend), name, rgba, W, H, msg, sizeof(msg))) {
        lnv_test_failf(__FILE__, __LINE__, "%s", msg);
    }
    free(rgba);

    lnv_ui_destroy(ui);
    lnv_theme_release(theme);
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

static void ui_g_run_combo_toast_scene(LnvGpuBackend backend, uint32_t mode)
{
    /* mode: 0 = Light, 1 = Dark, 2 = RTL (Light theme + multiscript synth font) */
    const uint32_t W = 560u, H = 260u;
    const char *name = (mode == 1u) ? "ui_combo_toast_dark_100"
                     : (mode == 2u) ? "ui_combo_toast_rtl_100"
                                    : "ui_combo_toast_light_100";
    LnvContext *ctx = NULL;
    LnvGpuDevice *dev = NULL;
    LnvRender2D *r2d = NULL;
    LnvTextEngine *te = NULL;
    LnvFontCollection *fc = NULL;
    LnvTheme *theme = NULL;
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
    LnvRender2DTarget rt_target;
    LnvCanvas *canvas = NULL;
    LnvNode root, win, stack, left_col, combo, toast;
    size_t row_bytes, total_bytes;
    unsigned char *rgba = NULL;
    char msg[256];

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    gd.backend = backend;
    gd.flags = ui_g_device_flags(backend);
    LNV_REQUIRE(lnv_gpu_device_create(ctx, &gd, &dev) == LNV_OK);
    LNV_REQUIRE(lnv_render2d_create(dev, NULL, &r2d) == LNV_OK);
    LNV_REQUIRE(lnv_text_engine_create(ctx, NULL, &te) == LNV_OK);

    if (mode == 2u) {
        ttf = lnv_build_synth_multiscript_ttf("LnvTestSans", &ttf_size);
        LNV_REQUIRE(ttf != NULL && ttf_size > 0u);
    } else {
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

    row_bytes = (((size_t)W * 4u) + 255u) & ~(size_t)255u;
    total_bytes = row_bytes * (size_t)H;
    memset(&bd, 0, sizeof(bd));
    bd.size = (uint32_t)sizeof(bd);
    bd.byte_size = (uint64_t)total_bytes;
    bd.usage = LNV_GPU_BUFFER_COPY_DST;
    bd.memory = LNV_GPU_MEMORY_READBACK;
    LNV_REQUIRE(lnv_gpu_buffer_create(dev, &bd, NULL, &readback) == LNV_OK);

    LNV_REQUIRE(lnv_theme_create_builtin(
                    ctx, (mode == 1u) ? LNV_BUILTIN_THEME_DARK : LNV_BUILTIN_THEME_LIGHT, NULL, &theme) == LNV_OK);
    ud.theme = theme;
    ud.render2d = r2d;
    ud.text = te;
    ud.fonts = fc;
    LNV_REQUIRE(lnv_ui_create(ctx, &ud, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(
                    ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_PRO) == LNV_OK);

    root = lnv_ui_root(ui);
    if (mode == 2u) {
        LNV_CHECK_OK(lnv_node_set_enum(ui, root, LNV_PROP_DIRECTION, 2u)); /* RTL */
    }
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_WINDOW, &win) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(ui, win, LNV_PROP_WIDTH, lnv_length_dp((float)W)));
    LNV_CHECK_OK(lnv_node_set_length(ui, win, LNV_PROP_HEIGHT, lnv_length_dp((float)H)));
    LNV_CHECK_OK(lnv_node_append(ui, root, win));

    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_STACK, &stack) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(ui, stack, LNV_PROP_WIDTH, lnv_length_dp((float)W)));
    LNV_CHECK_OK(lnv_node_set_length(ui, stack, LNV_PROP_HEIGHT, lnv_length_dp((float)H)));
    LNV_CHECK_OK(lnv_node_append(ui, win, stack));

    /* Left/leading side (placed on the right in RTL so it does not overlap mirrored left Toasts). */
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COLUMN, &left_col) == LNV_OK);
    {
        LnvValue pv;
        memset(&pv, 0, sizeof(pv));
        pv.type = LNV_VALUE_THICKNESS;
        pv.u.thickness = (mode == 2u) ? lnv_thickness((float)W - 206.0f, 16.0f, 16.0f, 16.0f)
                                      : lnv_thickness_all(16.0f);
        LNV_CHECK_OK(lnv_node_set(ui, left_col, LNV_PROP_PADDING, &pv));
    }
    LNV_CHECK_OK(lnv_node_append(ui, stack, left_col));

    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COMBO_BOX, &combo) == LNV_OK);
    {
        const char *items[6] = {"Vulkan", "D3D12", "Metal", "OpenGL ES", "WebGPU", "Software"};
        LNV_CHECK_OK(lnv_combo_box_set_items(ui, combo, items, 6u));
        LNV_CHECK_OK(lnv_node_set_length(ui, combo, LNV_PROP_WIDTH, lnv_length_dp(190.0f)));
        LNV_CHECK_OK(lnv_node_set_length(ui, combo, LNV_PROP_MAX_DROPDOWN_HEIGHT, lnv_length_dp(160.0f)));
        LNV_CHECK_OK(lnv_node_set_int(ui, combo, LNV_PROP_SELECTED_INDEX, 1));
    }
    LNV_CHECK_OK(lnv_node_append(ui, left_col, combo));

    /* Right/trailing side (mirrored in RTL): Toast stack with title, action button, and close button. */
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TOAST, &toast) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(ui, toast, LNV_PROP_WIDTH, lnv_length_dp((float)W)));
    LNV_CHECK_OK(lnv_node_set_length(ui, toast, LNV_PROP_HEIGHT, lnv_length_dp((float)H)));
    LNV_CHECK_OK(lnv_node_set_enum(ui, toast, LNV_PROP_PLACEMENT, LNV_PROP_PLACEMENT_TOP_RIGHT)); /* topRight (mirrored in RTL) */
    {
        LnvToastDesc d1 = lnv_toast_desc_default();
        LnvToastDesc d2 = lnv_toast_desc_default();
        d1.severity = LNV_TOAST_SUCCESS;
        d1.title_utf8 = (mode == 2u) ? "\xD8\xA7\xD8\xA8\xD8\xAA Build" : "Build Complete";
        d1.message_utf8 = "Shaders compiled cleanly.";
        d1.action_label = "Open Log";
        d1.duration_ms = 0u;
        d1.dismissible = true;
        LNV_CHECK_OK(lnv_toast_host_push(ui, toast, &d1, NULL));

        d2.severity = LNV_TOAST_WARNING;
        d2.title_utf8 = "Cache Warm";
        d2.message_utf8 = "2 pipelines fell back to generic.";
        d2.duration_ms = 0u;
        d2.dismissible = true;
        LNV_CHECK_OK(lnv_toast_host_push(ui, toast, &d2, NULL));
    }
    LNV_CHECK_OK(lnv_node_append(ui, stack, toast));

    /* Lay out once, then open ComboBox dropdown so anchor bounds are exact, then lay out popup. */
    fi.width = (float)W;
    fi.height = (float)H;
    fi.content_scale = 1.0f;
    fi.time_ns = 16 * LNV_NS_PER_MS;
    LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(ui));
    LNV_CHECK_OK(lnv_combo_box_set_open(ui, combo, true));
    fi.time_ns = 32 * LNV_NS_PER_MS;
    LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(ui));

    LNV_REQUIRE(lnv_gpu_begin_frame(dev, NULL) == LNV_OK);
    memset(&rt_target, 0, sizeof(rt_target));
    rt_target.size = (uint32_t)sizeof(rt_target);
    rt_target.texture = tex;
    rt_target.load = LNV_GPU_LOAD_CLEAR;
    rt_target.clear_color = (mode == 1u) ? lnv_color8(24u, 26u, 32u, 255u) : lnv_color8(242u, 244u, 248u, 255u);
    rt_target.content_scale = 1.0f;
    rt_target.time_ns = fi.time_ns;
    LNV_REQUIRE(lnv_render2d_begin(r2d, &rt_target, &canvas) == LNV_OK);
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

    if (!golden_check(ui_g_backend_name(backend), name, rgba, W, H, msg, sizeof(msg))) {
        lnv_test_failf(__FILE__, __LINE__, "%s", msg);
    }
    free(rgba);

    lnv_ui_destroy(ui);
    lnv_theme_release(theme);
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

typedef struct GoldenT506Tree_ {
    LnvTreeModel base;
} GoldenT506Tree_;

static uint32_t gt506_tree_count_(const LnvTreeModel *m, uint64_t parent_id)
{
    LNV_UNUSED(m);
    if (parent_id == LNV_TREE_ROOT_ID) return 3u;
    if (parent_id == 1ull) return 2u;
    return 0u;
}

static uint64_t gt506_tree_id_(const LnvTreeModel *m, uint64_t parent_id, uint32_t idx)
{
    LNV_UNUSED(m);
    if (parent_id == LNV_TREE_ROOT_ID) return (uint64_t)idx + 1ull;
    return 10ull + (uint64_t)idx + 1ull;
}

static bool gt506_tree_has_kids_(const LnvTreeModel *m, uint64_t id)
{
    return gt506_tree_count_(m, id) > 0u;
}

static LnvResult gt506_tree_create_(LnvUi *ui, uint32_t vt, void *user, LnvNode *out_node)
{
    LNV_UNUSED(vt);
    LNV_UNUSED(user);
    return lnv_node_create(ui, LNV_WIDGET_TEXT, out_node);
}

static void gt506_tree_bind_(LnvUi *ui, LnvNode item, const LnvTreeModel *m, uint64_t id,
                             uint32_t depth, bool expanded, bool has_children, void *user)
{
    char buf[32];
    LNV_UNUSED(m);
    LNV_UNUSED(depth);
    LNV_UNUSED(expanded);
    LNV_UNUSED(has_children);
    LNV_UNUSED(user);
    (void)snprintf(buf, sizeof(buf), "Node %llu", (unsigned long long)id);
    (void)lnv_node_set_string(ui, item, LNV_PROP_TEXT, buf);
}

static const LnvTreeModelVtbl gt506_tree_vtbl_ = {
    (uint32_t)sizeof(LnvTreeModelVtbl),
    gt506_tree_count_, gt506_tree_id_, gt506_tree_has_kids_, NULL, NULL, NULL,
};

typedef struct GoldenT506Table_ {
    LnvListModel base;
} GoldenT506Table_;

static uint32_t gt506_tbl_count_(const LnvListModel *m) { LNV_UNUSED(m); return 6u; }

static const LnvListModelVtbl gt506_tbl_vtbl_ = {
    (uint32_t)sizeof(LnvListModelVtbl),
    gt506_tbl_count_, NULL, NULL, NULL, NULL, NULL,
};

static LnvResult gt506_tbl_create_(LnvUi *ui, uint32_t col_id, void *user, LnvNode *out_node)
{
    LNV_UNUSED(col_id);
    LNV_UNUSED(user);
    return lnv_node_create(ui, LNV_WIDGET_TEXT, out_node);
}

static void gt506_tbl_bind_(LnvUi *ui, LnvNode cell, const LnvListModel *m, uint32_t row,
                            uint32_t col_id, void *user)
{
    char buf[32];
    LNV_UNUSED(m);
    LNV_UNUSED(user);
    if (col_id == 1u) (void)snprintf(buf, sizeof(buf), "Item %u", (unsigned)row);
    else (void)snprintf(buf, sizeof(buf), "%.1f", (double)(row + 1u) * 12.5);
    (void)lnv_node_set_string(ui, cell, LNV_PROP_TEXT, buf);
}

static void ui_g_run_t5_06_scene(LnvGpuBackend backend)
{
    const uint32_t W = 640u;
    const uint32_t H = 320u;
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
    LnvRender2DTarget rt_target;
    LnvCanvas *canvas = NULL;
    LnvNode root, win, row, tree, table, pgrid, target_btn;
    GoldenT506Tree_ tmodel;
    LnvTreeViewDelegate tdel;
    GoldenT506Table_ tblmodel;
    LnvTableColumnDesc cols[2];
    LnvTableCellDelegate tbldel;
    LnvPropertySource *psrc = NULL;
    size_t row_bytes, total_bytes;
    unsigned char *rgba = NULL;
    char msg[256];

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

    row_bytes = (((size_t)W * 4u) + 255u) & ~(size_t)255u;
    total_bytes = row_bytes * (size_t)H;
    memset(&bd, 0, sizeof(bd));
    bd.size = (uint32_t)sizeof(bd);
    bd.byte_size = (uint64_t)total_bytes;
    bd.usage = LNV_GPU_BUFFER_COPY_DST;
    bd.memory = LNV_GPU_MEMORY_READBACK;
    LNV_REQUIRE(lnv_gpu_buffer_create(dev, &bd, NULL, &readback) == LNV_OK);

    ud.text = te;
    ud.fonts = fc;
    ud.render2d = r2d;
    LNV_REQUIRE(lnv_ui_create(ctx, &ud, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(
                    ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_PRO) == LNV_OK);
    root = lnv_ui_root(ui);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_WINDOW, &win) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, root, win) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_ROW, &row) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, win, row) == LNV_OK);
    {
        LnvValue pv;
        memset(&pv, 0, sizeof(pv));
        pv.type = LNV_VALUE_THICKNESS;
        pv.u.thickness = lnv_thickness_all(12.0f);
        LNV_CHECK_OK(lnv_node_set(ui, row, LNV_PROP_PADDING, &pv));
    }
    LNV_CHECK_OK(lnv_node_set_float(ui, row, LNV_PROP_GAP, 10.0f));

    /* 1. TreeView */
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TREE_VIEW, &tree) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, row, tree) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(ui, tree, LNV_PROP_WIDTH, lnv_length_dp(180.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, tree, LNV_PROP_HEIGHT, lnv_length_dp(290.0f)));
    tmodel.base.vtbl = &gt506_tree_vtbl_;
    tdel = lnv_tree_view_delegate_default();
    tdel.create_item = gt506_tree_create_;
    tdel.bind_item = gt506_tree_bind_;
    LNV_CHECK_OK(lnv_tree_view_set_delegate(ui, tree, &tdel));
    LNV_CHECK_OK(lnv_tree_view_set_model(ui, tree, &tmodel.base));
    LNV_CHECK_OK(lnv_tree_view_expand(ui, tree, 1ull));
    LNV_CHECK_OK(lnv_tree_view_select_node(ui, tree, 11ull, true));

    /* 2. TableView */
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TABLE_VIEW, &table) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, row, table) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(ui, table, LNV_PROP_WIDTH, lnv_length_dp(200.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, table, LNV_PROP_HEIGHT, lnv_length_dp(290.0f)));
    cols[0] = lnv_table_column_desc_default();
    cols[0].column_id = 1u;
    cols[0].title_utf8 = "Name";
    cols[0].width_dip = 110.0f;
    cols[1] = lnv_table_column_desc_default();
    cols[1].column_id = 2u;
    cols[1].title_utf8 = "Score";
    cols[1].width_dip = 86.0f;
    cols[1].sortable = true;
    LNV_CHECK_OK(lnv_table_view_set_columns(ui, table, cols, 2u));
    tblmodel.base.vtbl = &gt506_tbl_vtbl_;
    tbldel = lnv_table_cell_delegate_default();
    tbldel.create_cell = gt506_tbl_create_;
    tbldel.bind_cell = gt506_tbl_bind_;
    LNV_CHECK_OK(lnv_table_view_set_delegate(ui, table, &tbldel));
    LNV_CHECK_OK(lnv_table_view_set_model(ui, table, &tblmodel.base));
    LNV_CHECK_OK(lnv_table_view_set_selected_row(ui, table, 1u, true));
    LNV_CHECK_OK(lnv_table_view_request_sort(ui, table, 2u, LNV_SORT_ASC, NULL));

    /* 3. PropertyGrid */
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_BUTTON, &target_btn) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_string(ui, target_btn, LNV_PROP_TEXT, "Inspect"));
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PROPERTY_GRID, &pgrid) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, row, pgrid) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(ui, pgrid, LNV_PROP_WIDTH, lnv_length_dp(216.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, pgrid, LNV_PROP_HEIGHT, lnv_length_dp(290.0f)));
    LNV_CHECK_OK(lnv_property_source_from_ui_node(ui, target_btn, &psrc));
    LNV_CHECK_OK(lnv_property_grid_set_source(ui, pgrid, psrc));

    fi.width = (float)W;
    fi.height = (float)H;
    fi.content_scale = 1.0f;
    fi.time_ns = 16 * LNV_NS_PER_MS;
    LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(ui));

    LNV_REQUIRE(lnv_gpu_begin_frame(dev, NULL) == LNV_OK);
    memset(&rt_target, 0, sizeof(rt_target));
    rt_target.size = (uint32_t)sizeof(rt_target);
    rt_target.texture = tex;
    rt_target.load = LNV_GPU_LOAD_CLEAR;
    rt_target.clear_color = lnv_color8(20u, 24u, 32u, 255u);
    rt_target.content_scale = 1.0f;
    rt_target.time_ns = fi.time_ns;
    LNV_REQUIRE(lnv_render2d_begin(r2d, &rt_target, &canvas) == LNV_OK);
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

    if (!golden_check(ui_g_backend_name(backend), "ui_t5_06_100", rgba, W, H, msg, sizeof(msg))) {
        lnv_test_failf(__FILE__, __LINE__, "%s", msg);
    }
    free(rgba);

    LNV_CHECK_OK(lnv_tree_view_set_model(ui, tree, NULL));
    LNV_CHECK_OK(lnv_table_view_set_model(ui, table, NULL));
    LNV_CHECK_OK(lnv_property_grid_set_source(ui, pgrid, NULL));
    lnv_property_source_destroy(psrc);
    (void)lnv_node_destroy(ui, target_btn);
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

typedef struct GoldenPr3PgSrc_ {
    LnvPropertySource base;
} GoldenPr3PgSrc_;

static uint32_t gpr3_pg_count_(const LnvPropertySource *s) { LNV_UNUSED(s); return 4u; }

static LnvResult gpr3_pg_desc_(const LnvPropertySource *s, uint32_t idx, LnvPropertyEntry *out)
{
    LNV_UNUSED(s);
    *out = lnv_property_entry_default();
    out->id = idx + 1u;
    out->group_utf8 = "Material";
    if (idx == 0u) {
        out->name_utf8 = "Segments"; out->type = LNV_VALUE_INT32; out->min_value = 1.0f; out->max_value = 64.0f;
    } else if (idx == 1u) {
        out->name_utf8 = "Opacity"; out->type = LNV_VALUE_FLOAT; out->min_value = 0.0f; out->max_value = 1.0f;
    } else if (idx == 2u) {
        out->name_utf8 = "Tint"; out->type = LNV_VALUE_COLOR;
    } else {
        out->name_utf8 = "Label"; out->type = LNV_VALUE_STRING;
    }
    return LNV_OK;
}

static LnvResult gpr3_pg_get_(const LnvPropertySource *s, uint32_t id, LnvValue *out)
{
    LNV_UNUSED(s);
    memset(out, 0, sizeof(*out));
    if (id == 1u) { out->type = LNV_VALUE_INT32; out->u.i = 16; return LNV_OK; }
    if (id == 2u) { out->type = LNV_VALUE_FLOAT; out->u.f = 0.75f; return LNV_OK; }
    if (id == 3u) { out->type = LNV_VALUE_COLOR; out->u.color = lnv_color8(0x2Fu, 0x6Fu, 0xEBu, 0xFFu); return LNV_OK; }
    if (id == 4u) { out->type = LNV_VALUE_STRING; out->u.str.ptr = "Default"; out->u.str.len = 7u; return LNV_OK; }
    return LNV_ERR_NOT_FOUND;
}

static LnvResult gpr3_pg_set_(LnvPropertySource *s, uint32_t id, const LnvValue *v)
{
    LNV_UNUSED(s); LNV_UNUSED(id); LNV_UNUSED(v);
    return LNV_OK;
}

static const LnvPropertySourceVtbl gpr3_pg_vtbl_ = {
    (uint32_t)sizeof(LnvPropertySourceVtbl),
    gpr3_pg_count_, gpr3_pg_desc_, gpr3_pg_get_, gpr3_pg_set_,
};

static void ui_g_run_pr3_widgets_scene(LnvGpuBackend backend, uint32_t mode)
{
    /* mode: 0 = Light, 1 = Dark, 2 = RTL (Light theme + multiscript synth font) */
    const uint32_t W = 680u, H = 280u;
    const char *name = (mode == 1u) ? "ui_pr3_widgets_dark_100"
                     : (mode == 2u) ? "ui_pr3_widgets_rtl_100"
                                    : "ui_pr3_widgets_light_100";
    LnvContext *ctx = NULL;
    LnvGpuDevice *dev = NULL;
    LnvRender2D *r2d = NULL;
    LnvTextEngine *te = NULL;
    LnvFontCollection *fc = NULL;
    LnvTheme *theme = NULL;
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
    LnvRender2DTarget rt_target;
    LnvCanvas *canvas = NULL;
    LnvNode root, win, row, left_col, tree, rt, table, pgrid;
    GoldenT506Tree_ tmodel;
    LnvTreeViewDelegate tdel;
    GoldenT506Table_ tblmodel;
    LnvTableColumnDesc cols[2];
    LnvTableColumnState csts[2];
    LnvTableCellDelegate tbldel;
    GoldenPr3PgSrc_ psrc;
    LnvRichTextSpan rspans[2];
    size_t row_bytes, total_bytes;
    unsigned char *rgba = NULL;
    char msg[256];

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    gd.backend = backend;
    gd.flags = ui_g_device_flags(backend);
    LNV_REQUIRE(lnv_gpu_device_create(ctx, &gd, &dev) == LNV_OK);
    LNV_REQUIRE(lnv_render2d_create(dev, NULL, &r2d) == LNV_OK);
    LNV_REQUIRE(lnv_text_engine_create(ctx, NULL, &te) == LNV_OK);

    if (mode == 2u) {
        ttf = lnv_build_synth_multiscript_ttf("LnvTestSans", &ttf_size);
        LNV_REQUIRE(ttf != NULL && ttf_size > 0u);
    } else {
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

    row_bytes = (((size_t)W * 4u) + 255u) & ~(size_t)255u;
    total_bytes = row_bytes * (size_t)H;
    memset(&bd, 0, sizeof(bd));
    bd.size = (uint32_t)sizeof(bd);
    bd.byte_size = (uint64_t)total_bytes;
    bd.usage = LNV_GPU_BUFFER_COPY_DST;
    bd.memory = LNV_GPU_MEMORY_READBACK;
    LNV_REQUIRE(lnv_gpu_buffer_create(dev, &bd, NULL, &readback) == LNV_OK);

    LNV_REQUIRE(lnv_theme_create_builtin(
                    ctx, (mode == 1u) ? LNV_BUILTIN_THEME_DARK : LNV_BUILTIN_THEME_LIGHT, NULL, &theme) == LNV_OK);
    ud.theme = theme;
    ud.render2d = r2d;
    ud.text = te;
    ud.fonts = fc;
    LNV_REQUIRE(lnv_ui_create(ctx, &ud, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(
                    ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_PRO) == LNV_OK);

    root = lnv_ui_root(ui);
    if (mode == 2u) {
        LNV_CHECK_OK(lnv_node_set_enum(ui, root, LNV_PROP_DIRECTION, 2u)); /* RTL */
    }
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_WINDOW, &win) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(ui, win, LNV_PROP_WIDTH, lnv_length_dp((float)W)));
    LNV_CHECK_OK(lnv_node_set_length(ui, win, LNV_PROP_HEIGHT, lnv_length_dp((float)H)));
    LNV_CHECK_OK(lnv_node_append(ui, root, win));

    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_ROW, &row) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(ui, row, LNV_PROP_WIDTH, lnv_length_dp((float)W)));
    LNV_CHECK_OK(lnv_node_set_length(ui, row, LNV_PROP_HEIGHT, lnv_length_dp((float)H)));
    {
        LnvValue pv;
        memset(&pv, 0, sizeof(pv));
        pv.type = LNV_VALUE_THICKNESS;
        pv.u.thickness = lnv_thickness_all(12.0f);
        LNV_CHECK_OK(lnv_node_set(ui, row, LNV_PROP_PADDING, &pv));
    }
    LNV_CHECK_OK(lnv_node_set_float(ui, row, LNV_PROP_GAP, 10.0f));
    LNV_CHECK_OK(lnv_node_append(ui, win, row));

    /* Left: TreeView (multi-selected + expanded) + RichText (no-link selectable text). */
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COLUMN, &left_col) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_float(ui, left_col, LNV_PROP_GAP, 8.0f));
    LNV_CHECK_OK(lnv_node_append(ui, row, left_col));

    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TREE_VIEW, &tree) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(ui, tree, LNV_PROP_WIDTH, lnv_length_dp(170.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, tree, LNV_PROP_HEIGHT, lnv_length_dp(178.0f)));
    LNV_CHECK_OK(lnv_node_set_enum(ui, tree, LNV_PROP_SELECTION_MODE, 2u));
    LNV_CHECK_OK(lnv_node_append(ui, left_col, tree));
    memset(&tmodel, 0, sizeof(tmodel));
    tmodel.base.vtbl = &gt506_tree_vtbl_;
    tdel = lnv_tree_view_delegate_default();
    tdel.create_item = gt506_tree_create_;
    tdel.bind_item = gt506_tree_bind_;
    LNV_CHECK_OK(lnv_tree_view_set_delegate(ui, tree, &tdel));
    LNV_CHECK_OK(lnv_tree_view_set_model(ui, tree, &tmodel.base));
    LNV_CHECK_OK(lnv_tree_view_expand(ui, tree, 1ull));
    LNV_CHECK_OK(lnv_tree_view_select_node(ui, tree, 11ull, true));
    LNV_CHECK_OK(lnv_tree_view_select_node(ui, tree, 12ull, false));

    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_RICH_TEXT, &rt) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(ui, rt, LNV_PROP_WIDTH, lnv_length_dp(170.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, rt, LNV_PROP_HEIGHT, lnv_length_dp(70.0f)));
    memset(rspans, 0, sizeof(rspans));
    rspans[0].text_utf8 = "Plain ";
    rspans[0].text_len = 6u;
    rspans[0].style = LNV_RICH_TEXT_BOLD;
    rspans[0].font_scale = 1.0f;
    rspans[1].text_utf8 = "copyable text\nno links here";
    rspans[1].text_len = 27u;
    rspans[1].font_scale = 1.0f;
    LNV_CHECK_OK(lnv_rich_text_set_spans(ui, rt, rspans, 2u));
    LNV_CHECK_OK(lnv_node_append(ui, left_col, rt));

    /* Middle: TableView (reordered columns, sorted, multi-selected). */
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TABLE_VIEW, &table) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(ui, table, LNV_PROP_WIDTH, lnv_length_dp(216.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, table, LNV_PROP_HEIGHT, lnv_length_dp(256.0f)));
    LNV_CHECK_OK(lnv_node_set_enum(ui, table, LNV_PROP_SELECTION_MODE, 2u));
    LNV_CHECK_OK(lnv_node_append(ui, row, table));
    cols[0] = lnv_table_column_desc_default(); cols[0].column_id = 1u; cols[0].title_utf8 = "Name"; cols[0].width_dip = 110.0f;
    cols[1] = lnv_table_column_desc_default(); cols[1].column_id = 2u; cols[1].title_utf8 = "Score"; cols[1].width_dip = 98.0f; cols[1].sortable = true;
    LNV_CHECK_OK(lnv_table_view_set_columns(ui, table, cols, 2u));
    csts[0] = lnv_table_column_state_default(); csts[0].column_id = 2u; csts[0].width_dip = 100.0f;
    csts[1] = lnv_table_column_state_default(); csts[1].column_id = 1u; csts[1].width_dip = 112.0f;
    LNV_CHECK_OK(lnv_table_view_set_column_states(ui, table, csts, 2u));
    memset(&tblmodel, 0, sizeof(tblmodel));
    tblmodel.base.vtbl = &gt506_tbl_vtbl_;
    tbldel = lnv_table_cell_delegate_default();
    tbldel.create_cell = gt506_tbl_create_;
    tbldel.bind_cell = gt506_tbl_bind_;
    LNV_CHECK_OK(lnv_table_view_set_delegate(ui, table, &tbldel));
    LNV_CHECK_OK(lnv_table_view_set_model(ui, table, &tblmodel.base));
    LNV_CHECK_OK(lnv_table_view_set_selected_row(ui, table, 1u, true));
    LNV_CHECK_OK(lnv_table_view_set_selected_row(ui, table, 2u, false));
    LNV_CHECK_OK(lnv_table_view_request_sort(ui, table, 2u, LNV_SORT_ASC, NULL));

    /* Right: PropertyGrid with active inline color hex editor + numeric/slider/string rows. */
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PROPERTY_GRID, &pgrid) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(ui, pgrid, LNV_PROP_WIDTH, lnv_length_dp(250.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, pgrid, LNV_PROP_HEIGHT, lnv_length_dp(256.0f)));
    LNV_CHECK_OK(lnv_node_set_float(ui, pgrid, LNV_PROP_ROW_HEIGHT, 28.0f));
    LNV_CHECK_OK(lnv_node_set_float(ui, pgrid, LNV_PROP_NAME_COLUMN_RATIO, 0.42f));
    LNV_CHECK_OK(lnv_node_append(ui, row, pgrid));
    memset(&psrc, 0, sizeof(psrc));
    psrc.base.vtbl = &gpr3_pg_vtbl_;
    LNV_CHECK_OK(lnv_property_grid_set_source(ui, pgrid, &psrc.base));

    fi.width = (float)W;
    fi.height = (float)H;
    fi.content_scale = 1.0f;
    fi.time_ns = 16 * LNV_NS_PER_MS;
    LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(ui));

    /* Open inline color editor on PropertyGrid row 3 (Tint) via click in value column. */
    {
        LnvRect wb = lnv_node_window_bounds(ui, pgrid);
        float vx = (mode == 2u) ? (wb.x + wb.w * 0.20f) : (wb.x + wb.w * 0.70f);
        float vy = wb.y + 28.0f * 3.0f + 14.0f;
        LnvEvent ev;
        memset(&ev, 0, sizeof(ev));
        ev.type = LNV_EVENT_POINTER_DOWN; ev.timestamp_ns = 28 * LNV_NS_PER_MS;
        ev.u.pointer.x = vx; ev.u.pointer.y = vy; ev.u.pointer.button = LNV_BUTTON_LEFT; ev.u.pointer.pointer_id = 1u;
        LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
        ev.type = LNV_EVENT_POINTER_UP; ev.timestamp_ns = 30 * LNV_NS_PER_MS;
        LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
        fi.time_ns = 36 * LNV_NS_PER_MS;
        LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
        LNV_CHECK_OK(lnv_ui_update(ui));
    }

    /* Select all on no-link RichText so selection highlight renders. After the click: that takes the focus and with it any selection. */
    {
        LnvTextRange all;
        all.start_byte = 0u;
        all.end_byte = UINT32_MAX;
        LNV_CHECK_OK(lnv_ui_text_set_selection(ui, rt, all));
    }

    LNV_REQUIRE(lnv_gpu_begin_frame(dev, NULL) == LNV_OK);
    memset(&rt_target, 0, sizeof(rt_target));
    rt_target.size = (uint32_t)sizeof(rt_target);
    rt_target.texture = tex;
    rt_target.load = LNV_GPU_LOAD_CLEAR;
    rt_target.clear_color = (mode == 1u) ? lnv_color8(24u, 26u, 32u, 255u) : lnv_color8(242u, 244u, 248u, 255u);
    rt_target.content_scale = 1.0f;
    rt_target.time_ns = fi.time_ns;
    LNV_REQUIRE(lnv_render2d_begin(r2d, &rt_target, &canvas) == LNV_OK);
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

    if (!golden_check(ui_g_backend_name(backend), name, rgba, W, H, msg, sizeof(msg))) {
        lnv_test_failf(__FILE__, __LINE__, "%s", msg);
    }
    free(rgba);

    LNV_CHECK_OK(lnv_tree_view_set_model(ui, tree, NULL));
    LNV_CHECK_OK(lnv_table_view_set_model(ui, table, NULL));
    LNV_CHECK_OK(lnv_property_grid_set_source(ui, pgrid, NULL));
    lnv_ui_destroy(ui);
    lnv_theme_release(theme);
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

/* ---- T5-UI-08 Part 1 / KI-400: directional vector icon regression (Light/Dark + LTR/RTL) ---- */

static float ui_g_half_(const unsigned char *p)
{
    const uint32_t h = (uint32_t)p[0] | (uint32_t)p[1] << 8, e = (h >> 10) & 31u, m = h & 1023u;
    const float v = e == 0u ? ldexpf((float)m, -24) : ldexpf((float)(m + 1024u), (int)e - 25);
    return (h & 0x8000u) != 0u ? -v : v;
}

static unsigned char ui_g_byte_(float v) { return (unsigned char)(lnv_clampf(v, 0.0f, 1.0f) * 255.0f + 0.5f); }

/* `wide`: `tex` has half floats, and the picture is twice as wide: on the left what is in 0..1, on the right -0.5..2 (RFC-0055). */
static void ui_g_render_to_(LnvGpuDevice *dev, LnvRender2D *r2d, LnvUi *ui, LnvGpuTexture tex,
                            LnvGpuBuffer readback, uint32_t w, uint32_t h, float scale, size_t row_bytes,
                            size_t total_bytes, int64_t time_ns, bool wide, unsigned char *out_rgba)
{
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    LnvRender2DTarget rt_target;
    LnvCanvas *canvas = NULL;
    unsigned char *raw = NULL;
    uint32_t y;

    fi.width = (float)w / scale;
    fi.height = (float)h / scale;
    fi.content_scale = scale;
    fi.time_ns = time_ns;
    LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(ui));

    LNV_REQUIRE(lnv_gpu_begin_frame(dev, NULL) == LNV_OK);
    memset(&rt_target, 0, sizeof(rt_target));
    rt_target.size = (uint32_t)sizeof(rt_target);
    rt_target.texture = tex;
    rt_target.load = LNV_GPU_LOAD_CLEAR;
    rt_target.clear_color = lnv_color8(20u, 24u, 32u, 255u);
    rt_target.content_scale = scale;
    rt_target.time_ns = fi.time_ns;
    if (wide) {
        rt_target.encoding = LNV_GPU_ENCODING_EXTENDED_SRGB;
        rt_target.headroom = 4.0f;
    }
    LNV_REQUIRE(lnv_render2d_begin(r2d, &rt_target, &canvas) == LNV_OK);
    LNV_CHECK_OK(lnv_ui_draw(ui, canvas));
    LNV_CHECK_EQ_INT(lnv_canvas_error(canvas), LNV_OK);
    LNV_CHECK_OK(lnv_render2d_end(r2d, canvas, NULL));
    {
        LnvGpuCommandBuffer *cmd = NULL;
        LnvGpuTextureRegion reg;
        memset(&reg, 0, sizeof(reg));
        reg.width = w;
        reg.height = h;
        LNV_REQUIRE(lnv_gpu_acquire_command_buffer(dev, &cmd) == LNV_OK);
        lnv_gpu_cmd_copy_texture_to_buffer(cmd, tex, &reg, readback, 0u, (uint32_t)row_bytes);
        LNV_REQUIRE(lnv_gpu_submit(dev, cmd) == LNV_OK);
    }
    LNV_REQUIRE(lnv_gpu_end_frame(dev) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_wait_idle(dev) == LNV_OK);

    raw = (unsigned char *)malloc(total_bytes);
    LNV_REQUIRE(raw != NULL);
    LNV_REQUIRE(lnv_gpu_buffer_read(dev, readback, 0u, raw, (uint64_t)total_bytes) == LNV_OK);
    for (y = 0u; y < h; ++y) {
        const unsigned char *row = raw + (size_t)y * row_bytes;
        uint32_t x, k;
        if (!wide) memcpy(out_rgba + (size_t)y * (size_t)w * 4u, row, (size_t)w * 4u);
        for (x = 0u; wide && x < w; ++x) {
            unsigned char *left = out_rgba + ((size_t)y * w * 2u + x) * 4u, *right = left + (size_t)w * 4u;
            for (k = 0u; k < 4u; ++k) {
                const float v = ui_g_half_(row + (size_t)x * 8u + (size_t)k * 2u);
                left[k] = ui_g_byte_(v);
                right[k] = k == 3u ? left[3] : ui_g_byte_((v + 0.5f) / 2.5f);
            }
        }
    }
    free(raw);
}

static void ui_g_render_scaled_(LnvGpuDevice *dev, LnvRender2D *r2d, LnvUi *ui, LnvGpuTexture tex,
                                LnvGpuBuffer readback, uint32_t w, uint32_t h, float scale, size_t row_bytes,
                                size_t total_bytes, int64_t time_ns, unsigned char *out_rgba)
{
    ui_g_render_to_(dev, r2d, ui, tex, readback, w, h, scale, row_bytes, total_bytes, time_ns, false, out_rgba);
}

static void ui_g_render_offscreen_(LnvGpuDevice *dev, LnvRender2D *r2d, LnvUi *ui, LnvGpuTexture tex,
                                   LnvGpuBuffer readback, uint32_t w, uint32_t h, size_t row_bytes,
                                   size_t total_bytes, int64_t time_ns, unsigned char *out_rgba)
{
    ui_g_render_scaled_(dev, r2d, ui, tex, readback, w, h, 1.0f, row_bytes, total_bytes, time_ns, out_rgba);
}

static uint32_t ui_g_region_non_bg_(const unsigned char *rgba, uint32_t img_w, uint32_t rx, uint32_t ry,
                                    uint32_t rw, uint32_t rh)
{
    /* Sample the top-left corner of the icon sub-rect as local background. */
    const unsigned char *bg = rgba + ((size_t)ry * (size_t)img_w + (size_t)rx) * 4u;
    uint32_t count = 0u;
    uint32_t y, x;
    for (y = ry; y < ry + rh; ++y) {
        for (x = rx; x < rx + rw; ++x) {
            const unsigned char *p = rgba + ((size_t)y * (size_t)img_w + (size_t)x) * 4u;
            int dr = abs((int)p[0] - (int)bg[0]);
            int dg = abs((int)p[1] - (int)bg[1]);
            int db = abs((int)p[2] - (int)bg[2]);
            if (dr > 16 || dg > 16 || db > 16) ++count;
        }
    }
    return count;
}

static uint32_t ui_g_region_diff_px_(const unsigned char *a, const unsigned char *b, uint32_t img_w,
                                     uint32_t rx, uint32_t ry, uint32_t rw, uint32_t rh)
{
    uint32_t diff = 0u;
    uint32_t y, x;
    for (y = ry; y < ry + rh; ++y) {
        for (x = rx; x < rx + rw; ++x) {
            const unsigned char *pa = a + ((size_t)y * (size_t)img_w + (size_t)x) * 4u;
            const unsigned char *pb = b + ((size_t)y * (size_t)img_w + (size_t)x) * 4u;
            if (abs((int)pa[0] - (int)pb[0]) > 12 || abs((int)pa[1] - (int)pb[1]) > 12 ||
                abs((int)pa[2] - (int)pb[2]) > 12) {
                ++diff;
            }
        }
    }
    return diff;
}

/* Verify directional chevron geometry inside [rx, rx+rw) x [ry, ry+rh):
 *   dir 0 = UP    (^): top half horizontal spread < bottom half horizontal spread
 *   dir 1 = DOWN  (v): top half horizontal spread > bottom half horizontal spread
 *   dir 2 = RIGHT (>): left half vertical spread  > right half vertical spread
 *   dir 3 = LEFT  (<): left half vertical spread  < right half vertical spread
 * Rejects inverted chevrons, symmetric fallback squares, and straight divider lines. */
static bool ui_g_check_chevron_dir_(const unsigned char *rgba, uint32_t img_w, uint32_t rx, uint32_t ry,
                                    uint32_t rw, uint32_t rh, int dir)
{
    const unsigned char *bg = rgba + ((size_t)ry * (size_t)img_w + (size_t)rx) * 4u;
    double sum_x = 0.0, sum_y = 0.0;
    uint32_t total = 0u;
    uint32_t y, x;
    double cx, cy;
    double spread_a = 0.0, spread_b = 0.0;
    uint32_t cnt_a = 0u, cnt_b = 0u;

    for (y = ry; y < ry + rh; ++y) {
        for (x = rx; x < rx + rw; ++x) {
            const unsigned char *p = rgba + ((size_t)y * (size_t)img_w + (size_t)x) * 4u;
            if (abs((int)p[0] - (int)bg[0]) > 16 || abs((int)p[1] - (int)bg[1]) > 16 ||
                abs((int)p[2] - (int)bg[2]) > 16) {
                sum_x += (double)x + 0.5;
                sum_y += (double)y + 0.5;
                ++total;
            }
        }
    }
    if (total < 6u) return false;
    cx = sum_x / (double)total;
    cy = sum_y / (double)total;

    for (y = ry; y < ry + rh; ++y) {
        for (x = rx; x < rx + rw; ++x) {
            const unsigned char *p = rgba + ((size_t)y * (size_t)img_w + (size_t)x) * 4u;
            if (abs((int)p[0] - (int)bg[0]) > 16 || abs((int)p[1] - (int)bg[1]) > 16 ||
                abs((int)p[2] - (int)bg[2]) > 16) {
                double px = (double)x + 0.5;
                double py = (double)y + 0.5;
                if (dir == 0 || dir == 1) {
                    if (py < cy) {
                        spread_a += fabs(px - cx);
                        ++cnt_a;
                    } else if (py > cy) {
                        spread_b += fabs(px - cx);
                        ++cnt_b;
                    }
                } else {
                    if (px < cx) {
                        spread_a += fabs(py - cy);
                        ++cnt_a;
                    } else if (px > cx) {
                        spread_b += fabs(py - cy);
                        ++cnt_b;
                    }
                }
            }
        }
    }
    if (cnt_a < 2u || cnt_b < 2u) return false;
    spread_a /= (double)cnt_a;
    spread_b /= (double)cnt_b;
    if (dir == 0) return spread_a + 0.25 < spread_b; /* UP: narrow apex on top, wide legs on bottom */
    if (dir == 1) return spread_a > spread_b + 0.25; /* DOWN: wide legs on top, narrow apex on bottom */
    if (dir == 2) return spread_a > spread_b + 0.25; /* RIGHT: wide legs on left, narrow apex on right */
    return spread_a + 0.25 < spread_b;               /* LEFT: narrow apex on left, wide legs on right */
}

static void gt508_tree_plain_bind_(LnvUi *ui, LnvNode item, const LnvTreeModel *m, uint64_t id,
                                   uint32_t depth, bool expanded, bool has_children, void *user)
{
    char buf[32];
    LNV_UNUSED(m);
    LNV_UNUSED(depth);
    LNV_UNUSED(expanded);
    LNV_UNUSED(has_children);
    LNV_UNUSED(user);
    (void)snprintf(buf, sizeof(buf), "Node %llu", (unsigned long long)id);
    (void)lnv_node_set_string(ui, item, LNV_PROP_TEXT, buf);
}

static void ui_g_run_t5_08_icons_regression(LnvGpuBackend backend)
{
    const uint32_t W = 240u;
    const uint32_t H = 160u;
    LnvContext *ctx = NULL;
    LnvGpuDevice *dev = NULL;
    LnvRender2D *r2d = NULL;
    LnvTextEngine *te = NULL;
    LnvFontCollection *fc = NULL;
    void *ttf = NULL;
    size_t ttf_size = 0u;
    LnvGpuTexture tex = {0u};
    LnvGpuBuffer readback = {0u};
    LnvGpuDeviceDesc gd = lnv_gpu_device_desc_default();
    LnvGpuTextureDesc td;
    LnvGpuBufferDesc bd;
    size_t row_bytes, total_bytes;
    unsigned char *rgba_a = NULL;
    unsigned char *rgba_b = NULL;
    int theme_idx, dir_idx;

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
    row_bytes = (((size_t)W * 4u) + 255u) & ~(size_t)255u;
    total_bytes = row_bytes * (size_t)H;
    memset(&bd, 0, sizeof(bd));
    bd.size = (uint32_t)sizeof(bd);
    bd.byte_size = (uint64_t)total_bytes;
    bd.usage = LNV_GPU_BUFFER_COPY_DST;
    bd.memory = LNV_GPU_MEMORY_READBACK;
    LNV_REQUIRE(lnv_gpu_buffer_create(dev, &bd, NULL, &readback) == LNV_OK);

    rgba_a = (unsigned char *)malloc((size_t)W * (size_t)H * 4u);
    rgba_b = (unsigned char *)malloc((size_t)W * (size_t)H * 4u);
    LNV_REQUIRE(rgba_a != NULL && rgba_b != NULL);

    /* Verify Light(0) & Dark(1) themes x LTR(0) & RTL(1) directions */
    for (theme_idx = 0; theme_idx < 2; ++theme_idx) {
        LnvTheme *theme = NULL;
        LNV_REQUIRE(lnv_theme_create_builtin(
                        ctx, theme_idx == 0 ? LNV_BUILTIN_THEME_LIGHT : LNV_BUILTIN_THEME_DARK, NULL, &theme) ==
                    LNV_OK);
        for (dir_idx = 0; dir_idx < 2; ++dir_idx) {
            LnvUi *ui = NULL;
            LnvUiDesc ud = lnv_ui_desc_default();
            LnvNode root, abs_box, table, pgrid, target_btn, tree, spin;
            GoldenT506Table_ tblmodel;
            LnvTableColumnDesc cols[1];
            LnvTableCellDelegate tbldel;
            LnvPropertySource *psrc = NULL;
            GoldenT506Tree_ tmodel;
            LnvTreeViewDelegate tdel;
            uint32_t dir_enum = (dir_idx == 1) ? 2u : 1u; /* 1=LTR, 2=RTL */
            uint32_t rx_tbl, rx_pg, rx_tree, rx_open;

            ud.text = te;
            ud.fonts = fc;
            ud.render2d = r2d;
            LNV_REQUIRE(lnv_ui_create(ctx, &ud, &ui) == LNV_OK);
            LNV_REQUIRE(lnv_ui_register_builtin_widgets(
                            ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_PRO) == LNV_OK);
            LNV_CHECK_OK(lnv_ui_set_theme(ui, theme));
            root = lnv_ui_root(ui);
            LNV_CHECK_OK(lnv_node_set_enum(ui, root, LNV_PROP_DIRECTION, dir_enum));
            LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_ABSOLUTE, &abs_box) == LNV_OK);
            LNV_REQUIRE(lnv_node_append(ui, root, abs_box) == LNV_OK);
            LNV_CHECK_OK(lnv_node_set_length(ui, abs_box, LNV_PROP_WIDTH, lnv_length_dp((float)W)));
            LNV_CHECK_OK(lnv_node_set_length(ui, abs_box, LNV_PROP_HEIGHT, lnv_length_dp((float)H)));

            /* 1. TableView: ASC vs DESC must render distinct directional chevrons (KI-400) */
            LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TABLE_VIEW, &table) == LNV_OK);
            LNV_REQUIRE(lnv_node_append(ui, abs_box, table) == LNV_OK);
            LNV_CHECK_OK(lnv_node_set_length(ui, table, LNV_PROP_WIDTH, lnv_length_dp(180.0f)));
            LNV_CHECK_OK(lnv_node_set_length(ui, table, LNV_PROP_HEIGHT, lnv_length_dp(90.0f)));
            cols[0] = lnv_table_column_desc_default();
            cols[0].column_id = 1u;
            cols[0].title_utf8 = "Score";
            cols[0].width_dip = 120.0f;
            cols[0].sortable = true;
            LNV_CHECK_OK(lnv_table_view_set_columns(ui, table, cols, 1u));
            tblmodel.base.vtbl = &gt506_tbl_vtbl_;
            tbldel = lnv_table_cell_delegate_default();
            tbldel.create_cell = gt506_tbl_create_;
            tbldel.bind_cell = gt506_tbl_bind_;
            LNV_CHECK_OK(lnv_table_view_set_delegate(ui, table, &tbldel));
            LNV_CHECK_OK(lnv_table_view_set_model(ui, table, &tblmodel.base));

            LNV_CHECK_OK(lnv_table_view_request_sort(ui, table, 1u, LNV_SORT_ASC, NULL));
            ui_g_render_offscreen_(dev, r2d, ui, tex, readback, W, H, row_bytes, total_bytes, 16 * LNV_NS_PER_MS,
                                   rgba_a);
            LNV_CHECK_OK(lnv_table_view_request_sort(ui, table, 1u, LNV_SORT_DESC, NULL));
            ui_g_render_offscreen_(dev, r2d, ui, tex, readback, W, H, row_bytes, total_bytes, 32 * LNV_NS_PER_MS,
                                   rgba_b);

            rx_tbl = (dir_idx == 0) ? 100u : 56u; /* all of the arrow */
            LNV_CHECK(ui_g_region_non_bg_(rgba_a, W, rx_tbl, 6u, 18u, 18u) >= 6u);
            LNV_CHECK(ui_g_region_non_bg_(rgba_b, W, rx_tbl, 6u, 18u, 18u) >= 6u);
            LNV_CHECK(ui_g_region_diff_px_(rgba_a, rgba_b, W, rx_tbl, 6u, 18u, 18u) >= 8u);
            LNV_CHECK(ui_g_check_chevron_dir_(rgba_a, W, rx_tbl, 6u, 18u, 18u, 0)); /* ASC = UP */
            LNV_CHECK(ui_g_check_chevron_dir_(rgba_b, W, rx_tbl, 6u, 18u, 18u, 1)); /* DESC = DOWN */
            LNV_CHECK_OK(lnv_table_view_set_model(ui, table, NULL));
            lnv_node_destroy(ui, table);

            /* 2. PropertyGrid: expanded vs collapsed must render distinct directional chevrons (KI-400) */
            LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_BUTTON, &target_btn) == LNV_OK);
            LNV_CHECK_OK(lnv_node_set_string(ui, target_btn, LNV_PROP_TEXT, "Inspect"));
            LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PROPERTY_GRID, &pgrid) == LNV_OK);
            LNV_REQUIRE(lnv_node_append(ui, abs_box, pgrid) == LNV_OK);
            LNV_CHECK_OK(lnv_node_set_length(ui, pgrid, LNV_PROP_WIDTH, lnv_length_dp(180.0f)));
            LNV_CHECK_OK(lnv_node_set_length(ui, pgrid, LNV_PROP_HEIGHT, lnv_length_dp(120.0f)));
            LNV_CHECK_OK(lnv_property_source_from_ui_node(ui, target_btn, &psrc));
            LNV_CHECK_OK(lnv_property_grid_set_source(ui, pgrid, psrc));

            ui_g_render_offscreen_(dev, r2d, ui, tex, readback, W, H, row_bytes, total_bytes, 48 * LNV_NS_PER_MS,
                                   rgba_a);
            LNV_CHECK_OK(lnv_property_grid_toggle_group(ui, pgrid, "Button"));
            ui_g_render_offscreen_(dev, r2d, ui, tex, readback, W, H, row_bytes, total_bytes, 64 * LNV_NS_PER_MS,
                                   rgba_b);

            rx_pg = (dir_idx == 0) ? 4u : 158u;
            LNV_CHECK(ui_g_region_non_bg_(rgba_a, W, rx_pg, 5u, 18u, 18u) >= 6u);
            LNV_CHECK(ui_g_region_non_bg_(rgba_b, W, rx_pg, 5u, 18u, 18u) >= 6u);
            LNV_CHECK(ui_g_region_diff_px_(rgba_a, rgba_b, W, rx_pg, 5u, 18u, 18u) >= 8u);
            LNV_CHECK(ui_g_check_chevron_dir_(rgba_a, W, rx_pg, 5u, 18u, 18u, 1)); /* expanded = DOWN */
            LNV_CHECK(ui_g_check_chevron_dir_(rgba_b, W, rx_pg, 5u, 18u, 18u, dir_idx == 0 ? 2 : 3)); /* LTR=R, RTL=L */
            LNV_CHECK_OK(lnv_property_grid_set_source(ui, pgrid, NULL));
            lnv_property_source_destroy(psrc);
            lnv_node_destroy(ui, pgrid);
            lnv_node_destroy(ui, target_btn);

            /* 3. TreeView: built-in vector disclosure chevron toggled via real pointer click */
            LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TREE_VIEW, &tree) == LNV_OK);
            LNV_REQUIRE(lnv_node_append(ui, abs_box, tree) == LNV_OK);
            LNV_CHECK_OK(lnv_node_set_length(ui, tree, LNV_PROP_WIDTH, lnv_length_dp(180.0f)));
            LNV_CHECK_OK(lnv_node_set_length(ui, tree, LNV_PROP_HEIGHT, lnv_length_dp(120.0f)));
            tmodel.base.vtbl = &gt506_tree_vtbl_;
            tdel = lnv_tree_view_delegate_default();
            tdel.create_item = gt506_tree_create_;
            tdel.bind_item = gt508_tree_plain_bind_;
            LNV_CHECK_OK(lnv_tree_view_set_delegate(ui, tree, &tdel));
            LNV_CHECK_OK(lnv_tree_view_set_model(ui, tree, &tmodel.base));

            /* Node 1 collapsed vs expanded via real pointer click; Node 2 (leaf) has empty disclosure gutter */
            ui_g_render_offscreen_(dev, r2d, ui, tex, readback, W, H, row_bytes, total_bytes, 80 * LNV_NS_PER_MS,
                                   rgba_a);
            {
                LnvEvent pev;
                LnvRect twb = lnv_node_window_bounds(ui, tree);
                float click_x = (dir_idx == 0) ? (twb.x + 12.0f) : (twb.x + twb.w - 12.0f);
                float click_y = twb.y + 14.0f;
                memset(&pev, 0, sizeof(pev));
                pev.type = LNV_EVENT_POINTER_DOWN;
                pev.timestamp_ns = 90 * LNV_NS_PER_MS;
                pev.u.pointer.x = click_x;
                pev.u.pointer.y = click_y;
                pev.u.pointer.button = LNV_BUTTON_LEFT;
                LNV_CHECK_OK(lnv_ui_push_event(ui, &pev));
                pev.type = LNV_EVENT_POINTER_UP;
                pev.timestamp_ns = 91 * LNV_NS_PER_MS;
                LNV_CHECK_OK(lnv_ui_push_event(ui, &pev));
            }
            ui_g_render_offscreen_(dev, r2d, ui, tex, readback, W, H, row_bytes, total_bytes, 96 * LNV_NS_PER_MS,
                                   rgba_b);

            /* The five rows of the expanded tree need a scrollbar; right-to-left rows begin beside it. */
            rx_tree = (dir_idx == 0) ? 6u : 156u;
            rx_open = (dir_idx == 0) ? 6u : 148u;
            LNV_CHECK(ui_g_region_non_bg_(rgba_a, W, rx_tree, 5u, 16u, 18u) >= 6u);
            LNV_CHECK(ui_g_region_non_bg_(rgba_b, W, rx_open, 5u, 16u, 18u) >= 6u);
            LNV_CHECK(ui_g_region_diff_px_(rgba_a, rgba_b, W, rx_tree, 5u, 16u, 18u) >= 8u);
            LNV_CHECK(ui_g_check_chevron_dir_(rgba_a, W, rx_tree, 5u, 16u, 18u, dir_idx == 0 ? 2 : 3)); /* collapsed */
            LNV_CHECK(ui_g_check_chevron_dir_(rgba_b, W, rx_open, 5u, 16u, 18u, 1));                    /* expanded */
            /* Row 1 in rgba_a is Node 2 (leaf): disclosure gutter must stay empty */
            LNV_CHECK_EQ_U64(ui_g_region_non_bg_(rgba_a, W, rx_tree, 33u, 16u, 18u), 0u);
            LNV_CHECK_OK(lnv_tree_view_set_model(ui, tree, NULL));
            lnv_node_destroy(ui, tree);

            /* 4. SpinBox: built-in up/down stepper chevrons sampled strictly inside icon interior
             * (excluding border & separator lines at x=98/22 and y=16) and checked for UP vs DOWN direction */
            LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_SPIN_BOX, &spin) == LNV_OK);
            LNV_REQUIRE(lnv_node_append(ui, abs_box, spin) == LNV_OK);
            LNV_CHECK_OK(lnv_node_set_length(ui, spin, LNV_PROP_WIDTH, lnv_length_dp(120.0f)));
            LNV_CHECK_OK(lnv_node_set_length(ui, spin, LNV_PROP_HEIGHT, lnv_length_dp(32.0f)));
            ui_g_render_offscreen_(dev, r2d, ui, tex, readback, W, H, row_bytes, total_bytes, 112 * LNV_NS_PER_MS,
                                   rgba_a);
            {
                uint32_t bx = (dir_idx == 0) ? 98u : 0u;
                uint32_t sx = bx + 4u; /* 14x12 interior avoids sep_x, mid_y(16), and 1px outer border */
                LNV_CHECK(ui_g_check_chevron_dir_(rgba_a, W, sx, 2u, 14u, 12u, 0));  /* upper = UP */
                LNV_CHECK(ui_g_check_chevron_dir_(rgba_a, W, sx, 18u, 14u, 12u, 1)); /* lower = DOWN */
            }
            lnv_node_destroy(ui, spin);

            lnv_ui_destroy(ui);
        }
        lnv_theme_release(theme);
    }

    free(rgba_a);
    free(rgba_b);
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

/* KI-2251: a ProgressBar that has only just begun stays inside of its round track. No reference picture: without a value nothing
 * but the track differs from the background, and with one nothing else may differ either. */
static void ui_g_run_progress_begun(LnvGpuBackend backend)
{
    enum { W = 128, H = 64 };
    static const float begun[3] = {1.0f, 3.0f, 12.0f};   /* of 100 DIP; the track is 20 high */
    static unsigned char empty[W * H * 4], rgba[W * H * 4];
    const size_t row_bytes = 512u, total_bytes = row_bytes * (size_t)H;
    LnvContext *ctx = NULL;
    LnvGpuDevice *dev = NULL;
    LnvRender2D *r2d = NULL;
    LnvGpuDeviceDesc gd = lnv_gpu_device_desc_default();
    LnvGpuTextureDesc td;
    LnvGpuBufferDesc bd;
    LnvGpuTexture tex = {0u};
    LnvGpuBuffer readback = {0u};
    uint32_t rtl, k, i;
    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    gd.backend = backend;
    gd.flags = ui_g_device_flags(backend);
    LNV_REQUIRE(lnv_gpu_device_create(ctx, &gd, &dev) == LNV_OK);
    LNV_REQUIRE(lnv_render2d_create(dev, NULL, &r2d) == LNV_OK);
    memset(&td, 0, sizeof(td));
    td.size = (uint32_t)sizeof(td);
    td.width = W;
    td.height = H;
    td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_COPY_SRC;
    LNV_REQUIRE(lnv_gpu_texture_create(dev, &td, NULL, &tex) == LNV_OK);
    memset(&bd, 0, sizeof(bd));
    bd.size = (uint32_t)sizeof(bd);
    bd.byte_size = (uint64_t)total_bytes;
    bd.usage = LNV_GPU_BUFFER_COPY_DST;
    bd.memory = LNV_GPU_MEMORY_READBACK;
    LNV_REQUIRE(lnv_gpu_buffer_create(dev, &bd, NULL, &readback) == LNV_OK);
    for (rtl = 0u; rtl < 2u; ++rtl) {
        LnvUiDesc ud = lnv_ui_desc_default();
        LnvUi *ui = NULL;
        LnvNode page, bar;
        ud.render2d = r2d;
        LNV_REQUIRE(lnv_ui_create(ctx, &ud, &ui) == LNV_OK);
        LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);
        LNV_CHECK_OK(lnv_node_set_enum(ui, lnv_ui_root(ui), LNV_PROP_DIRECTION, rtl + 1u));
        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_ABSOLUTE, &page) == LNV_OK && lnv_node_append(ui, lnv_ui_root(ui), page) == LNV_OK);
        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PROGRESS_BAR, &bar) == LNV_OK && lnv_node_append(ui, page, bar) == LNV_OK);
        LNV_CHECK_OK(lnv_node_set_length(ui, bar, LNV_PROP_ABSOLUTE_LEFT, lnv_length_dp(14.0f)));
        LNV_CHECK_OK(lnv_node_set_length(ui, bar, LNV_PROP_ABSOLUTE_TOP, lnv_length_dp(22.0f)));
        LNV_CHECK_OK(lnv_node_set_length(ui, bar, LNV_PROP_WIDTH, lnv_length_dp(100.0f)));
        LNV_CHECK_OK(lnv_node_set_length(ui, bar, LNV_PROP_HEIGHT, lnv_length_dp(20.0f)));
        ui_g_render_offscreen_(dev, r2d, ui, tex, readback, W, H, row_bytes, total_bytes, 16 * LNV_NS_PER_MS, empty);
        for (k = 0u; k < 3u; ++k) {
            uint32_t drawn = 0u, outside = 0u;
            LNV_CHECK_OK(lnv_node_set_float(ui, bar, LNV_PROP_VALUE, begun[k]));
            ui_g_render_offscreen_(dev, r2d, ui, tex, readback, W, H, row_bytes, total_bytes, (int64_t)(k + 2u) * 16 * LNV_NS_PER_MS, rgba);
            for (i = 0u; i < (uint32_t)(W * H); ++i) {
                const unsigned char *was = empty + (size_t)i * 4u, *is = rgba + (size_t)i * 4u;
                if (memcmp(was, is, 4u) == 0) continue;
                ++drawn;
                if (memcmp(was, empty, 4u) == 0) ++outside;   /* the background, as in the corner of the picture */
            }
            LNV_CHECK_EQ_U64(outside, 0u);
            LNV_CHECK(drawn >= 8u);
        }
        lnv_ui_destroy(ui);
    }
    lnv_gpu_buffer_destroy(dev, readback);
    lnv_gpu_texture_destroy(dev, tex);
    lnv_render2d_destroy(r2d);
    lnv_gpu_device_destroy(dev);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

static void ui_g_make_dock_pane_(LnvUi *ui, const char *heading, const char *body, LnvColor8 bg_col, LnvNode *out_box)
{
    LnvNode box, col, t1, t2;
    LnvValue pv;
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PANEL, &box) == LNV_OK);
    memset(&pv, 0, sizeof(pv));
    pv.type = LNV_VALUE_BRUSH;
    pv.u.brush = lnv_paint_solid(bg_col);
    LNV_CHECK_OK(lnv_node_set(ui, box, LNV_PROP_BACKGROUND, &pv));
    memset(&pv, 0, sizeof(pv));
    pv.type = LNV_VALUE_THICKNESS;
    pv.u.thickness = lnv_thickness_all(10.0f);
    LNV_CHECK_OK(lnv_node_set(ui, box, LNV_PROP_PADDING, &pv));

    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COLUMN, &col) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, box, col) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_float(ui, col, LNV_PROP_GAP, 4.0f));

    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TEXT, &t1) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, col, t1) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_string(ui, t1, LNV_PROP_TEXT, heading));

    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TEXT, &t2) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, col, t2) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_string(ui, t2, LNV_PROP_TEXT, body));
    *out_box = box;
}

/* The scrollbars of all scrolling widgets are drawn by ui_scrollbar.c: an overlay bar with the pointer at it, classic
 * bars in both directions with their corner, and a classic bar inside a rounded border. mode 1: dark, right to left. */
static void ui_g_run_scrollbars_scene(LnvGpuBackend backend, uint32_t mode)
{
    const uint32_t W = 480u, H = 180u;
    const size_t row_bytes = (size_t)W * 4u + 128u, total_bytes = row_bytes * (size_t)H; /* 256-byte rows */
    LnvContext *ctx = NULL;
    LnvGpuDevice *dev = NULL;
    LnvRender2D *r2d = NULL;
    LnvTextEngine *te = NULL;
    LnvTheme *theme = NULL;
    LnvUi *ui = NULL;
    LnvGpuDeviceDesc gd = lnv_gpu_device_desc_default();
    LnvGpuTextureDesc td;
    LnvGpuBufferDesc bd;
    LnvGpuTexture tex = {0u};
    LnvGpuBuffer readback = {0u};
    LnvUiDesc ud = lnv_ui_desc_default();
    LnvNode abs_box;
    LnvEvent ev;
    unsigned char *rgba;
    char msg[512];
    uint32_t i, k;

    LNV_REQUIRE(row_bytes % 256u == 0u);
    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    gd.backend = backend;
    gd.flags = ui_g_device_flags(backend);
    LNV_REQUIRE(lnv_gpu_device_create(ctx, &gd, &dev) == LNV_OK);
    LNV_REQUIRE(lnv_render2d_create(dev, NULL, &r2d) == LNV_OK);
    LNV_REQUIRE(lnv_text_engine_create(ctx, NULL, &te) == LNV_OK);
    memset(&td, 0, sizeof(td));
    td.size = (uint32_t)sizeof(td);
    td.width = W;
    td.height = H;
    td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_COPY_SRC;
    LNV_REQUIRE(lnv_gpu_texture_create(dev, &td, NULL, &tex) == LNV_OK);
    memset(&bd, 0, sizeof(bd));
    bd.size = (uint32_t)sizeof(bd);
    bd.byte_size = (uint64_t)total_bytes;
    bd.usage = LNV_GPU_BUFFER_COPY_DST;
    bd.memory = LNV_GPU_MEMORY_READBACK;
    LNV_REQUIRE(lnv_gpu_buffer_create(dev, &bd, NULL, &readback) == LNV_OK);
    ud.render2d = r2d;
    ud.text = te;
    LNV_REQUIRE(lnv_ui_create(ctx, &ud, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED |
                                                        LNV_WIDGETS_PRO) == LNV_OK);
    if (mode == 1u) {
        LNV_REQUIRE(lnv_theme_create_builtin(ctx, LNV_BUILTIN_THEME_DARK, NULL, &theme) == LNV_OK);
        LNV_CHECK_OK(lnv_ui_set_theme(ui, theme));
        lnv_theme_release(theme);
        LNV_CHECK_OK(lnv_node_set_enum(ui, lnv_ui_root(ui), LNV_PROP_DIRECTION, 2u));
    }
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_ABSOLUTE, &abs_box) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, lnv_ui_root(ui), abs_box) == LNV_OK);
    for (i = 0u; i < 3u; ++i) {
        LnvNode view = {0u}, column = {0u};
        LNV_REQUIRE(lnv_node_create(ui, i < 2u ? LNV_WIDGET_SCROLL_VIEW : LNV_WIDGET_TEXT_AREA, &view) == LNV_OK);
        LNV_CHECK_OK(lnv_node_set_length(ui, view, LNV_PROP_ABSOLUTE_LEFT, lnv_length_dp(10.0f + 160.0f * (float)i)));
        LNV_CHECK_OK(lnv_node_set_length(ui, view, LNV_PROP_ABSOLUTE_TOP, lnv_length_dp(10.0f)));
        LNV_CHECK_OK(lnv_node_set_length(ui, view, LNV_PROP_WIDTH, lnv_length_dp(140.0f)));
        LNV_CHECK_OK(lnv_node_set_length(ui, view, LNV_PROP_HEIGHT, lnv_length_dp(160.0f)));
        LNV_CHECK_OK(lnv_node_set_enum(ui, view, LNV_PROP_SCROLL_BAR_STYLE,
                                       i == 0u ? LNV_PROP_SCROLL_BAR_STYLE_OVERLAY : LNV_PROP_SCROLL_BAR_STYLE_CLASSIC));
        LNV_REQUIRE(lnv_node_append(ui, abs_box, view) == LNV_OK);
        if (i == 2u) {
            LNV_CHECK_OK(lnv_node_set_bool(ui, view, LNV_PROP_WORD_WRAP, false));
            LNV_CHECK_OK(lnv_node_set_enum(ui, view, LNV_PROP_SCROLL_BAR_VISIBILITY, 1u));
            continue;
        }
        LNV_CHECK_OK(lnv_node_set_enum(ui, view, LNV_PROP_SCROLL_X, LNV_PROP_SCROLL_X_AUTO));
        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COLUMN, &column) == LNV_OK);
        LNV_CHECK_OK(lnv_node_set_float(ui, column, LNV_PROP_GAP, 4.0f));
        LNV_CHECK_OK(lnv_node_set_length(ui, column, LNV_PROP_WIDTH, lnv_length_dp(260.0f)));
        for (k = 0u; k < 16u; ++k) {
            LnvNode row = {0u};
            LnvValue v;
            memset(&v, 0, sizeof(v));
            v.type = LNV_VALUE_BRUSH;
            v.u.brush.kind = LNV_PAINT_SOLID;
            v.u.brush.color = lnv_color8((uint8_t)(60u + k * 10u), 120u, (uint8_t)(220u - k * 10u), 255u);
            LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_STACK, &row) == LNV_OK);
            LNV_CHECK_OK(lnv_node_set(ui, row, LNV_PROP_BACKGROUND, &v));
            LNV_CHECK_OK(lnv_node_set_length(ui, row, LNV_PROP_HEIGHT, lnv_length_dp(18.0f)));
            LNV_REQUIRE(lnv_node_append(ui, column, row) == LNV_OK);
        }
        LNV_REQUIRE(lnv_node_append(ui, view, column) == LNV_OK);
        if (i == 1u) {
            LnvValue v;
            memset(&v, 0, sizeof(v));
            v.type = LNV_VALUE_POINT;
            v.u.vec2 = lnv_vec2(40.0f, 80.0f);
            LNV_CHECK_OK(lnv_node_set(ui, view, LNV_PROP_SCROLL_OFFSET, &v));
        }
    }
    rgba = (unsigned char *)malloc((size_t)W * (size_t)H * 4u);
    LNV_REQUIRE(rgba != NULL);
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_POINTER_MOVE;
    ev.u.pointer.pointer_id = 1u;
    ev.u.pointer.x = 145.0f;
    for (i = 0u; i < 20u; ++i) { /* until the bar has faded in and grown under the pointer */
        ev.timestamp_ns = (int64_t)(i + 1u) * 16 * LNV_NS_PER_MS;
        ev.u.pointer.y = 60.0f + (float)(i & 1u);
        LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
        ui_g_render_offscreen_(dev, r2d, ui, tex, readback, W, H, row_bytes, total_bytes, ev.timestamp_ns, rgba);
    }
    if (!golden_check(ui_g_backend_name(backend), mode == 1u ? "ui_scrollbars_dark_rtl_100" : "ui_scrollbars_light_100",
                      rgba, W, H, msg, sizeof(msg))) {
        lnv_test_failf(__FILE__, __LINE__, "%s", msg);
    }
    free(rgba);
    lnv_ui_destroy(ui);
    lnv_text_engine_destroy(te);
    lnv_gpu_buffer_destroy(dev, readback);
    lnv_gpu_texture_destroy(dev, tex);
    lnv_render2d_destroy(r2d);
    lnv_gpu_device_destroy(dev);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

/* A wall of covers with two lines below each (RFC-0037 §6), which goes on behind a translucent bar (§5): seen in the
 * middle, with one of them selected. mode 1: dark, from right to left. */
typedef struct UiGCovers_ {
    LnvListModel base;
} UiGCovers_;

static uint32_t ui_g_covers_count_(const LnvListModel *m)
{
    LNV_UNUSED(m);
    return 500u;
}

static LnvResult ui_g_covers_subscribe_(LnvListModel *m, LnvListModelChangedFn cb, void *user, uint64_t *out_token)
{
    LNV_UNUSED(m);
    LNV_UNUSED(cb);
    LNV_UNUSED(user);
    *out_token = 1u;
    return LNV_OK;
}

static void ui_g_covers_unsubscribe_(LnvListModel *m, uint64_t token)
{
    LNV_UNUSED(m);
    LNV_UNUSED(token);
}

static const LnvListModelVtbl g_ui_g_covers_vtbl_ = {
    (uint32_t)sizeof(LnvListModelVtbl), ui_g_covers_count_, NULL, NULL, NULL, ui_g_covers_subscribe_, ui_g_covers_unsubscribe_,
};

static LnvResult ui_g_cover_create_(LnvUi *ui, uint32_t view_type, void *user, LnvNode *out_node)
{
    uint32_t i;
    LNV_UNUSED(view_type);
    LNV_UNUSED(user);
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_COLUMN, out_node));
    for (i = 0u; i < 3u; ++i) {
        LnvNode part = {0u};
        LNV_CHECK_OK(lnv_node_create(ui, i == 0u ? LNV_WIDGET_STACK : LNV_WIDGET_TEXT, &part));
        if (i == 0u) LNV_CHECK_OK(lnv_node_set_length(ui, part, LNV_PROP_HEIGHT, lnv_length(1.0f, LNV_UNIT_FILL)));
        else LNV_CHECK_OK(lnv_node_set_float(ui, part, LNV_PROP_FONT_SIZE, i == 1u ? 13.0f : 11.0f));
        LNV_CHECK_OK(lnv_node_append(ui, *out_node, part));
    }
    return LNV_OK;
}

static void ui_g_cover_bind_(LnvUi *ui, LnvNode item, const LnvListModel *model, uint32_t index, void *user)
{
    LnvNode part = lnv_node_first_child(ui, item);
    LnvValue v;
    char text[32];
    LNV_UNUSED(model);
    LNV_UNUSED(user);
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_BRUSH;
    v.u.brush = lnv_paint_solid(lnv_color8((uint8_t)(50u + index * 53u % 180u), (uint8_t)(60u + index * 29u % 150u),
                                           (uint8_t)(90u + index * 17u % 150u), 255u));
    LNV_CHECK_OK(lnv_node_set(ui, part, LNV_PROP_BACKGROUND, &v));
    part = lnv_node_next_sibling(ui, part);
    (void)snprintf(text, sizeof(text), "Album %u", (unsigned)index);
    LNV_CHECK_OK(lnv_node_set_string(ui, part, LNV_PROP_TEXT, text));
    part = lnv_node_next_sibling(ui, part);
    (void)snprintf(text, sizeof(text), "Artist %u", (unsigned)(index % 7u));
    LNV_CHECK_OK(lnv_node_set_string(ui, part, LNV_PROP_TEXT, text));
}

static void ui_g_run_cover_wall_scene(LnvGpuBackend backend, uint32_t mode)
{
    const uint32_t W = 480u, H = 320u;
    const size_t row_bytes = (size_t)W * 4u + 128u, total_bytes = row_bytes * (size_t)H; /* 256-byte rows */
    LnvContext *ctx = NULL;
    LnvGpuDevice *dev = NULL;
    LnvRender2D *r2d = NULL;
    LnvTextEngine *te = NULL;
    LnvFontCollection *fc = NULL;
    LnvTheme *theme = NULL;
    LnvUi *ui = NULL;
    LnvGpuDeviceDesc gd = lnv_gpu_device_desc_default();
    LnvGpuTextureDesc td;
    LnvGpuBufferDesc bd;
    LnvGpuTexture tex = {0u};
    LnvGpuBuffer readback = {0u};
    LnvUiDesc ud = lnv_ui_desc_default();
    LnvListViewDelegate del = lnv_list_view_delegate_default();
    UiGCovers_ model;
    LnvNode layers, list = {0u}, bar = {0u};
    LnvValue v;
    unsigned char *rgba;
    void *ttf = NULL;
    size_t ttf_size = 0u;
    char msg[512];
    uint32_t i, picked = 62u;

    LNV_REQUIRE(row_bytes % 256u == 0u);
    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    gd.backend = backend;
    gd.flags = ui_g_device_flags(backend);
    LNV_REQUIRE(lnv_gpu_device_create(ctx, &gd, &dev) == LNV_OK);
    LNV_REQUIRE(lnv_render2d_create(dev, NULL, &r2d) == LNV_OK);
    LNV_REQUIRE(lnv_text_engine_create(ctx, NULL, &te) == LNV_OK);
    {
        FILE *fp = fopen(LNV_GOLDEN_FONT_PATH, "rb");
        long fsz = 0;
        LnvFontSource src;
        LnvFontCollectionDesc fcd;
        LNV_REQUIRE(fp != NULL);
        LNV_REQUIRE(fseek(fp, 0, SEEK_END) == 0);
        fsz = ftell(fp);
        LNV_REQUIRE(fsz > 0 && fseek(fp, 0, SEEK_SET) == 0);
        ttf_size = (size_t)fsz;
        ttf = malloc(ttf_size);
        LNV_REQUIRE(ttf != NULL);
        LNV_REQUIRE(fread(ttf, 1u, ttf_size, fp) == ttf_size);
        fclose(fp);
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
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED) == LNV_OK);
    LNV_REQUIRE(lnv_theme_create_builtin(ctx, mode == 1u ? LNV_BUILTIN_THEME_DARK : LNV_BUILTIN_THEME_LIGHT, NULL, &theme) == LNV_OK);
    LNV_CHECK_OK(lnv_ui_set_theme(ui, theme));
    lnv_theme_release(theme);
    if (mode == 1u) LNV_CHECK_OK(lnv_node_set_enum(ui, lnv_ui_root(ui), LNV_PROP_DIRECTION, 2u));

    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_ABSOLUTE, &layers) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, lnv_ui_root(ui), layers) == LNV_OK);
    for (i = 0u; i < 2u; ++i) {
        LnvNode *n = i == 0u ? &list : &bar;
        LNV_REQUIRE(lnv_node_create(ui, i == 0u ? LNV_WIDGET_LIST_VIEW : LNV_WIDGET_STACK, n) == LNV_OK);
        LNV_CHECK_OK(lnv_node_set_length(ui, *n, LNV_PROP_ABSOLUTE_LEFT, lnv_length_dp(0.0f)));
        LNV_CHECK_OK(lnv_node_set_length(ui, *n, LNV_PROP_ABSOLUTE_TOP, lnv_length_dp(i == 0u ? 0.0f : 272.0f)));
        LNV_CHECK_OK(lnv_node_set_length(ui, *n, LNV_PROP_WIDTH, lnv_length_dp((float)W)));
        LNV_CHECK_OK(lnv_node_set_length(ui, *n, LNV_PROP_HEIGHT, lnv_length_dp(i == 0u ? (float)H : 48.0f)));
        LNV_REQUIRE(lnv_node_append(ui, layers, *n) == LNV_OK);
    }
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_BRUSH;
    v.u.brush = lnv_paint_solid(mode == 1u ? lnv_color8(20u, 24u, 32u, 190u) : lnv_color8(255u, 255u, 255u, 190u));
    LNV_CHECK_OK(lnv_node_set(ui, bar, LNV_PROP_BACKGROUND, &v));
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_THICKNESS;
    v.u.thickness = lnv_thickness(12.0f, 12.0f, 12.0f, 60.0f);
    LNV_CHECK_OK(lnv_node_set(ui, list, LNV_PROP_CONTENT_INSETS, &v));
    LNV_CHECK_OK(lnv_node_set_float(ui, list, LNV_PROP_MIN_TILE_EXTENT, 90.0f)); /* four of 100 */
    LNV_CHECK_OK(lnv_node_set_float(ui, list, LNV_PROP_CROSS_GAP, 16.0f));
    LNV_CHECK_OK(lnv_node_set_float(ui, list, LNV_PROP_GAP, 14.0f));
    LNV_CHECK_OK(lnv_node_set_float(ui, list, LNV_PROP_TILE_ASPECT, 1.0f));
    LNV_CHECK_OK(lnv_node_set_float(ui, list, LNV_PROP_ITEM_EXTENT, 36.0f));
    LNV_CHECK_OK(lnv_node_set_enum(ui, list, LNV_PROP_SCROLL_BAR_VISIBILITY, 1u));
    memset(&model, 0, sizeof(model));
    model.base.vtbl = &g_ui_g_covers_vtbl_;
    del.create_item = ui_g_cover_create_;
    del.bind_item = ui_g_cover_bind_;
    LNV_CHECK_OK(lnv_list_view_set_delegate(ui, list, &del));
    LNV_CHECK_OK(lnv_list_view_set_model(ui, list, &model.base));
    LNV_CHECK_OK(lnv_list_view_set_selection(ui, list, &picked, 1u));
    LNV_CHECK_OK(lnv_list_view_scroll_to_index(ui, list, picked, LNV_LIST_SCROLL_CENTER, false));

    rgba = (unsigned char *)malloc((size_t)W * (size_t)H * 4u);
    LNV_REQUIRE(rgba != NULL);
    for (i = 0u; i < 3u; ++i) {
        ui_g_render_offscreen_(dev, r2d, ui, tex, readback, W, H, row_bytes, total_bytes, (int64_t)(i + 1u) * 16 * LNV_NS_PER_MS, rgba);
    }
    if (!golden_check(ui_g_backend_name(backend), mode == 1u ? "ui_cover_wall_dark_rtl_100" : "ui_cover_wall_light_100",
                      rgba, W, H, msg, sizeof(msg))) {
        lnv_test_failf(__FILE__, __LINE__, "%s", msg);
    }
    free(rgba);
    LNV_CHECK_OK(lnv_list_view_set_model(ui, list, NULL));
    lnv_ui_destroy(ui);
    lnv_font_collection_release(fc);
    lnv_text_engine_destroy(te);
    free(ttf);
    lnv_gpu_buffer_destroy(dev, readback);
    lnv_gpu_texture_destroy(dev, tex);
    lnv_render2d_destroy(r2d);
    lnv_gpu_device_destroy(dev);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

/* ==== Text properties (RFC-0038): 0 letterSpacing, 1 fontFeatures, 2 fitMode ================== */

static LnvNode ui_g_text_box_(LnvUi *ui, LnvNode layers, LnvWidgetClassId widget, const char *text, LnvRect box, float size)
{
    LnvNode n = {0u};
    LnvValue v;
    LNV_CHECK_OK(lnv_node_create(ui, widget, &n));
    LNV_CHECK_OK(lnv_node_append(ui, layers, n));
    LNV_CHECK_OK(lnv_node_set_length(ui, n, LNV_PROP_ABSOLUTE_LEFT, lnv_length_dp(box.x)));
    LNV_CHECK_OK(lnv_node_set_length(ui, n, LNV_PROP_ABSOLUTE_TOP, lnv_length_dp(box.y)));
    LNV_CHECK_OK(lnv_node_set_length(ui, n, LNV_PROP_WIDTH, lnv_length_dp(box.w)));
    LNV_CHECK_OK(lnv_node_set_length(ui, n, LNV_PROP_HEIGHT, lnv_length_dp(box.h)));
    LNV_CHECK_OK(lnv_node_set_string(ui, n, LNV_PROP_TEXT, text));
    LNV_CHECK_OK(lnv_node_set_float(ui, n, LNV_PROP_FONT_SIZE, size));
    if (widget == LNV_WIDGET_TEXT) {
        memset(&v, 0, sizeof(v));
        v.type = LNV_VALUE_BRUSH;
        v.u.brush = lnv_paint_solid(lnv_color8(205u, 220u, 240u, 255u));
        LNV_CHECK_OK(lnv_node_set(ui, n, LNV_PROP_BACKGROUND, &v));
    }
    return n;
}

static void ui_g_text_props_content_(LnvUi *ui, LnvNode layers, uint32_t mode)
{
    LnvNode n;
    uint32_t i;
    if (mode == 0u) {
        static const float spacing[3] = {0.0f, 4.0f, -1.0f};
        for (i = 0u; i < 3u; ++i) {
            n = ui_g_text_box_(ui, layers, LNV_WIDGET_TEXT, "Letter spacing", lnv_rect(6.0f, 6.0f + 26.0f * (float)i, 210.0f, 22.0f), 16.0f);
            LNV_CHECK_OK(lnv_node_set_float(ui, n, LNV_PROP_LETTER_SPACING, spacing[i]));
        }
        /* "fi" is one glyph without spacing and two with it. */
        (void)ui_g_text_box_(ui, layers, LNV_WIDGET_TEXT, "fish", lnv_rect(222.0f, 6.0f, 92.0f, 34.0f), 26.0f);
        n = ui_g_text_box_(ui, layers, LNV_WIDGET_TEXT, "fish", lnv_rect(222.0f, 46.0f, 92.0f, 34.0f), 26.0f);
        LNV_CHECK_OK(lnv_node_set_float(ui, n, LNV_PROP_LETTER_SPACING, 3.0f));
        n = ui_g_text_box_(ui, layers, LNV_WIDGET_TEXT, "In the middle and on more than one line", lnv_rect(6.0f, 90.0f, 210.0f, 64.0f), 14.0f);
        LNV_CHECK_OK(lnv_node_set_float(ui, n, LNV_PROP_LETTER_SPACING, 2.0f));
        LNV_CHECK_OK(lnv_node_set_enum(ui, n, LNV_PROP_TEXT_WRAP, LNV_TEXT_WRAP_WORD));
        LNV_CHECK_OK(lnv_node_set_enum(ui, n, LNV_PROP_TEXT_ALIGN, LNV_TEXT_ALIGN_CENTER));
        n = ui_g_text_box_(ui, layers, LNV_WIDGET_BUTTON, "PLAY", lnv_rect(222.0f, 90.0f, 92.0f, 32.0f), 14.0f);
        LNV_CHECK_OK(lnv_node_set_float(ui, n, LNV_PROP_LETTER_SPACING, 3.0f));
        n = ui_g_text_box_(ui, layers, LNV_WIDGET_TEXT_FIELD, "A field", lnv_rect(6.0f, 162.0f, 210.0f, 32.0f), 14.0f);
        LNV_CHECK_OK(lnv_node_set_float(ui, n, LNV_PROP_LETTER_SPACING, 5.0f));
    } else if (mode == 1u) {
        static const struct { const char *text; const char *features; } rows[9] = {
            {"0123456789", ""}, {"0123456789", "tnum"}, {"1111111111", ""}, {"1111111111", "tnum"},
            {"fi1fi", ""}, {"fi1fi", "liga=0"}, {"aaa", ""}, {"aaa", "ss01"}, {"aaa", "ss01=2, tnum"},
        };
        for (i = 0u; i < 9u; ++i) {
            const LnvRect box = i < 4u ? lnv_rect(6.0f, 6.0f + 32.0f * (float)i, 308.0f, 28.0f)
                                       : lnv_rect(6.0f + 104.0f * (float)((i - 4u) % 3u), 134.0f + 32.0f * (float)((i - 4u) / 3u), 100.0f, 28.0f);
            n = ui_g_text_box_(ui, layers, LNV_WIDGET_TEXT, rows[i].text, box, 22.0f);
            LNV_CHECK_OK(lnv_node_set_string(ui, n, LNV_PROP_FONT_FEATURES, rows[i].features));
        }
    } else {
        static const float width[4] = {308.0f, 180.0f, 110.0f, 60.0f};
        static const LnvVec2 both[3] = {{150.0f, 50.0f}, {80.0f, 50.0f}, {66.0f, 50.0f}};
        for (i = 0u; i < 4u; ++i) {
            n = ui_g_text_box_(ui, layers, LNV_WIDGET_TEXT, "The title of a long track", lnv_rect(6.0f, 6.0f + 34.0f * (float)i, width[i], 30.0f), 22.0f);
            LNV_CHECK_OK(lnv_node_set_enum(ui, n, LNV_PROP_FIT_MODE, LNV_PROP_FIT_MODE_WIDTH));
            LNV_CHECK_OK(lnv_node_set_float(ui, n, LNV_PROP_MIN_FONT_SIZE, 9.0f));
            LNV_CHECK_OK(lnv_node_set_enum(ui, n, LNV_PROP_TEXT_OVERFLOW, LNV_TEXT_OVERFLOW_ELLIPSIS));
        }
        for (i = 0u; i < 3u; ++i) {
            n = ui_g_text_box_(ui, layers, LNV_WIDGET_TEXT, "The title of a long track", lnv_rect(i == 0u ? 6.0f : i == 1u ? 162.0f : 248.0f, 144.0f, both[i].x, both[i].y), 22.0f);
            LNV_CHECK_OK(lnv_node_set_enum(ui, n, LNV_PROP_FIT_MODE, LNV_PROP_FIT_MODE_BOTH));
            LNV_CHECK_OK(lnv_node_set_enum(ui, n, LNV_PROP_TEXT_WRAP, LNV_TEXT_WRAP_WORD));
            LNV_CHECK_OK(lnv_node_set_enum(ui, n, LNV_PROP_TEXT_ALIGN, LNV_TEXT_ALIGN_CENTER));
            LNV_CHECK_OK(lnv_node_set_enum(ui, n, LNV_PROP_TEXT_OVERFLOW, LNV_TEXT_OVERFLOW_ELLIPSIS));
            LNV_CHECK_OK(lnv_node_set_float(ui, n, LNV_PROP_MIN_FONT_SIZE, i == 2u ? 18.0f : 9.0f));
        }
    }
}

static void ui_g_run_text_props_scene(LnvGpuBackend backend, uint32_t mode)
{
    static const char *const names[3] = {"ui_letter_spacing_100", "ui_font_features_100", "ui_text_fit_100"};
    const size_t row_bytes = (size_t)UI_G_W * 4u, total_bytes = row_bytes * (size_t)UI_G_H;
    LnvContext *ctx = NULL;
    LnvGpuDevice *dev = NULL;
    LnvRender2D *r2d = NULL;
    LnvTextEngine *te = NULL;
    LnvFontCollection *fc = NULL;
    LnvTheme *theme = NULL;
    LnvUi *ui = NULL;
    LnvGpuDeviceDesc gd = lnv_gpu_device_desc_default();
    LnvGpuTextureDesc td;
    LnvGpuBufferDesc bd;
    LnvGpuTexture tex = {0u};
    LnvGpuBuffer readback = {0u};
    LnvUiDesc ud = lnv_ui_desc_default();
    LnvFontSource src;
    LnvFontCollectionDesc fcd;
    LnvNode layers = {0u};
    unsigned char *rgba;
    void *ttf = NULL;
    size_t ttf_size = 0u;
    char msg[512];
    int64_t frame;

    LNV_REQUIRE(row_bytes % 256u == 0u);
    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    gd.backend = backend;
    gd.flags = ui_g_device_flags(backend);
    LNV_REQUIRE(lnv_gpu_device_create(ctx, &gd, &dev) == LNV_OK);
    LNV_REQUIRE(lnv_render2d_create(dev, NULL, &r2d) == LNV_OK);
    LNV_REQUIRE(lnv_text_engine_create(ctx, NULL, &te) == LNV_OK);
    if (mode == 1u) {
        ttf = lnv_build_synth_features_ttf("LnvFeatures", &ttf_size);
    } else {
        FILE *fp = fopen(LNV_GOLDEN_FONT_PATH, "rb");
        long fsz;
        LNV_REQUIRE(fp != NULL);
        LNV_REQUIRE(fseek(fp, 0, SEEK_END) == 0);
        fsz = ftell(fp);
        LNV_REQUIRE(fsz > 0 && fseek(fp, 0, SEEK_SET) == 0);
        ttf_size = (size_t)fsz;
        ttf = malloc(ttf_size);
        LNV_REQUIRE(ttf != NULL && fread(ttf, 1u, ttf_size, fp) == ttf_size);
        fclose(fp);
    }
    LNV_REQUIRE(ttf != NULL);
    memset(&src, 0, sizeof(src));
    memset(&fcd, 0, sizeof(fcd));
    src.data = (const uint8_t *)ttf;
    src.data_size = ttf_size;
    fcd.size = (uint32_t)sizeof(fcd);
    fcd.sources = &src;
    fcd.source_count = 1u;
    fcd.flags = LNV_FONT_COLLECTION_NO_SYSTEM;
    LNV_REQUIRE(lnv_font_collection_create(te, &fcd, &fc) == LNV_OK);
    memset(&td, 0, sizeof(td));
    td.size = (uint32_t)sizeof(td);
    td.width = UI_G_W;
    td.height = UI_G_H;
    td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_COPY_SRC;
    LNV_REQUIRE(lnv_gpu_texture_create(dev, &td, NULL, &tex) == LNV_OK);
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
    LNV_REQUIRE(lnv_theme_create_builtin(ctx, LNV_BUILTIN_THEME_LIGHT, NULL, &theme) == LNV_OK);
    LNV_CHECK_OK(lnv_ui_set_theme(ui, theme));
    lnv_theme_release(theme);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_ABSOLUTE, &layers) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, lnv_ui_root(ui), layers) == LNV_OK);
    ui_g_text_props_content_(ui, layers, mode);

    rgba = (unsigned char *)malloc(total_bytes);
    LNV_REQUIRE(rgba != NULL);
    for (frame = 1; frame <= 2; ++frame) {
        ui_g_render_offscreen_(dev, r2d, ui, tex, readback, UI_G_W, UI_G_H, row_bytes, total_bytes, frame * 16 * LNV_NS_PER_MS, rgba);
    }
    if (!golden_check(ui_g_backend_name(backend), names[mode], rgba, UI_G_W, UI_G_H, msg, sizeof(msg))) {
        lnv_test_failf(__FILE__, __LINE__, "%s", msg);
    }
    free(rgba);
    lnv_ui_destroy(ui);
    lnv_font_collection_release(fc);
    lnv_text_engine_destroy(te);
    free(ttf);
    lnv_gpu_buffer_destroy(dev, readback);
    lnv_gpu_texture_destroy(dev, tex);
    lnv_render2d_destroy(r2d);
    lnv_gpu_device_destroy(dev);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

/* ==== Shadows, filters and frosted glass on controls (T6-FX-10a, RFC-0029 §6.4) =============== */

static void ui_g_fx_fill_(LnvUi *ui, LnvNode n, LnvPropId prop, LnvColor8 color)
{
    LnvValue v;
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_BRUSH;
    v.u.brush = lnv_paint_solid(color);
    LNV_CHECK_OK(lnv_node_set(ui, n, prop, &v));
}

static LnvNode ui_g_fx_card_(LnvUi *ui, LnvNode parent, LnvRect box, float radius, const LnvTheme *th, const char *background)
{
    LnvNode n = {0u};
    LnvValue v;
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_PANEL, &n));
    LNV_CHECK_OK(lnv_node_append(ui, parent, n));
    LNV_CHECK_OK(lnv_node_set_length(ui, n, LNV_PROP_ABSOLUTE_LEFT, lnv_length_dp(box.x)));
    LNV_CHECK_OK(lnv_node_set_length(ui, n, LNV_PROP_ABSOLUTE_TOP, lnv_length_dp(box.y)));
    LNV_CHECK_OK(lnv_node_set_length(ui, n, LNV_PROP_WIDTH, lnv_length_dp(box.w)));
    LNV_CHECK_OK(lnv_node_set_length(ui, n, LNV_PROP_HEIGHT, lnv_length_dp(box.h)));
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_CORNER_RADII;
    v.u.radii = lnv_corner_radii(radius);
    LNV_CHECK_OK(lnv_node_set(ui, n, LNV_PROP_CORNER_RADIUS, &v));
    LNV_CHECK_OK(lnv_theme_token(th, background, &v));
    ui_g_fx_fill_(ui, n, LNV_PROP_BACKGROUND, v.u.color);
    return n;
}

static LnvUiShadow ui_g_fx_shadow_(float x, float y, float blur, float spread, LnvColor8 color, uint32_t flags)
{
    LnvUiShadow s;
    memset(&s, 0, sizeof(s));
    s.offset = lnv_vec2(x, y);
    s.blur = blur;
    s.spread = spread;
    s.color = color;
    s.flags = flags;
    return s;
}

static void ui_g_fx_token_(LnvUi *ui, LnvNode n, LnvPropId prop, const LnvTheme *th, const char *token)
{
    LnvValue v;
    LNV_CHECK_OK(lnv_theme_token(th, token, &v));
    LNV_CHECK_OK(lnv_node_set(ui, n, prop, &v));
}

static void ui_g_fx_content_(LnvUi *ui, LnvNode page, const LnvTheme *th)
{
    static const char *const lines[4] = {"Text behind the menu runs on", "under the glass and is blurred,", "but the shadow of the menu lies", "on top of it like any other."};
    static const char *const items[3] = {"Open", "Rename", "Delete"};
    const LnvColor8 black = lnv_color8(0u, 0u, 0u, 170u), red = lnv_color8(235u, 60u, 50u, 255u), blue = lnv_color8(40u, 90u, 235u, 255u);
    LnvUiShadow sh[3];
    LnvFilterOp ops[2];
    LnvValue v;
    LnvNode a, b, c;
    uint32_t i;

    /* Two layers outside; inside, over a coloured background; a negative spread with one corner only slightly round. */
    a = ui_g_fx_card_(ui, page, lnv_rect(20.0f, 16.0f, 84.0f, 48.0f), 8.0f, th, "color.surface");
    ui_g_fx_token_(ui, a, LNV_PROP_BOX_SHADOW, th, "shadow.3");
    a = ui_g_fx_card_(ui, page, lnv_rect(124.0f, 16.0f, 84.0f, 48.0f), 12.0f, th, "color.accent");
    sh[0] = ui_g_fx_shadow_(0.0f, 3.0f, 8.0f, 1.0f, black, LNV_UI_SHADOW_INSET);
    sh[1] = ui_g_fx_shadow_(0.0f, -2.0f, 0.0f, 0.0f, lnv_color8(255u, 255u, 255u, 110u), LNV_UI_SHADOW_INSET);
    sh[2] = ui_g_fx_shadow_(3.0f, 3.0f, 0.0f, 0.0f, red, 0u);
    v = lnv_value_shadows(sh, 3u);
    LNV_CHECK_OK(lnv_node_set(ui, a, LNV_PROP_BOX_SHADOW, &v));
    a = ui_g_fx_card_(ui, page, lnv_rect(228.0f, 16.0f, 84.0f, 48.0f), 0.0f, th, "color.surface");
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_CORNER_RADII;
    v.u.radii.top_left = 20.0f;
    v.u.radii.bottom_right = 4.0f;
    LNV_CHECK_OK(lnv_node_set(ui, a, LNV_PROP_CORNER_RADIUS, &v));
    sh[0] = ui_g_fx_shadow_(0.0f, 14.0f, 10.0f, -9.0f, black, 0u);
    v = lnv_value_shadows(sh, 1u);
    LNV_CHECK_OK(lnv_node_set(ui, a, LNV_PROP_BOX_SHADOW, &v));

    /* A card that clips what is in it, but not its own shadow. */
    a = ui_g_fx_card_(ui, page, lnv_rect(332.0f, 16.0f, 52.0f, 48.0f), 18.0f, th, "color.surface");
    LNV_CHECK_OK(lnv_node_set_bool(ui, a, LNV_PROP_CLIP, true));
    ui_g_fx_token_(ui, a, LNV_PROP_BOX_SHADOW, th, "shadow.5");
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_ABSOLUTE, &c));
    LNV_CHECK_OK(lnv_node_append(ui, a, c));
    b = ui_g_fx_card_(ui, c, lnv_rect(0.0f, 0.0f, 80.0f, 22.0f), 0.0f, th, "color.accent");
    ui_g_fx_token_(ui, b, LNV_PROP_BOX_SHADOW, th, "shadow.2");

    /* The shadow of a card ends where the scroll area does. */
    a = ui_g_fx_card_(ui, page, lnv_rect(16.0f, 92.0f, 92.0f, 64.0f), 0.0f, th, "color.surfaceSubtle");
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_SCROLL_VIEW, &b));
    LNV_CHECK_OK(lnv_node_append(ui, a, b));
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_ABSOLUTE, &c));
    LNV_CHECK_OK(lnv_node_append(ui, b, c));
    LNV_CHECK_OK(lnv_node_set_length(ui, c, LNV_PROP_HEIGHT, lnv_length_dp(200.0f)));
    a = ui_g_fx_card_(ui, c, lnv_rect(10.0f, 24.0f, 60.0f, 54.0f), 8.0f, th, "color.surface");
    ui_g_fx_token_(ui, a, LNV_PROP_BOX_SHADOW, th, "shadow.5");
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_POINT;
    v.u.vec2 = lnv_vec2(0.0f, 14.0f);
    LNV_CHECK_OK(lnv_node_set(ui, b, LNV_PROP_SCROLL_OFFSET, &v));

    /* A subtree without colour, half as strong; the opacity belongs to all of it at once. */
    a = ui_g_fx_card_(ui, page, lnv_rect(124.0f, 92.0f, 84.0f, 64.0f), 8.0f, th, "color.surface");
    LNV_CHECK_OK(lnv_node_set_float(ui, a, LNV_PROP_OPACITY, 0.6f));
    ops[0] = lnv_filter_saturate(0.0f);
    v = lnv_value_filters(ops, 1u);
    LNV_CHECK_OK(lnv_node_set(ui, a, LNV_PROP_FILTER, &v));
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_ABSOLUTE, &c));
    LNV_CHECK_OK(lnv_node_append(ui, a, c));
    b = ui_g_fx_card_(ui, c, lnv_rect(8.0f, 8.0f, 40.0f, 30.0f), 4.0f, th, "color.accent");
    ui_g_fx_fill_(ui, b, LNV_PROP_BACKGROUND, red);
    b = ui_g_fx_card_(ui, c, lnv_rect(30.0f, 22.0f, 44.0f, 32.0f), 4.0f, th, "color.accent");
    ui_g_fx_fill_(ui, b, LNV_PROP_BACKGROUND, blue);

    /* A filter in a filter: the inner box is blurred, and the outline follows what comes out. */
    a = ui_g_fx_card_(ui, page, lnv_rect(228.0f, 92.0f, 84.0f, 64.0f), 0.0f, th, "color.surface");
    ui_g_fx_fill_(ui, a, LNV_PROP_BACKGROUND, lnv_color8(0u, 0u, 0u, 0u));
    ui_g_fx_fill_(ui, a, LNV_PROP_BORDER_BRUSH, lnv_color8(0u, 0u, 0u, 0u));
    ops[0] = lnv_filter_outline(2.0f, red);
    ops[1] = lnv_filter_drop_shadow(lnv_vec2(4.0f, 6.0f), 3.0f, black);
    v = lnv_value_filters(ops, 2u);
    LNV_CHECK_OK(lnv_node_set(ui, a, LNV_PROP_FILTER, &v));
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_ABSOLUTE, &c));
    LNV_CHECK_OK(lnv_node_append(ui, a, c));
    (void)ui_g_fx_card_(ui, c, lnv_rect(6.0f, 6.0f, 34.0f, 34.0f), 17.0f, th, "color.accent");
    b = ui_g_fx_card_(ui, c, lnv_rect(46.0f, 14.0f, 28.0f, 28.0f), 4.0f, th, "color.accent");
    ops[0] = lnv_filter_blur(2.5f);
    v = lnv_value_filters(ops, 1u);
    LNV_CHECK_OK(lnv_node_set(ui, b, LNV_PROP_FILTER, &v));

    /* A menu of frosted glass over text and colours. */
    for (i = 0u; i < 4u; ++i) {
        LnvNode t = ui_g_text_box_(ui, page, LNV_WIDGET_TEXT, lines[i], lnv_rect(20.0f, 176.0f + 26.0f * (float)i, 280.0f, 24.0f), 18.0f);
        LNV_CHECK_OK(lnv_node_clear(ui, t, LNV_PROP_BACKGROUND));
    }
    b = ui_g_fx_card_(ui, page, lnv_rect(216.0f, 190.0f, 40.0f, 60.0f), 4.0f, th, "color.accent");
    ui_g_fx_fill_(ui, b, LNV_PROP_BACKGROUND, red);
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_MENU, &a));
    LNV_CHECK_OK(lnv_node_append(ui, page, a));
    LNV_CHECK_OK(lnv_node_set_length(ui, a, LNV_PROP_ABSOLUTE_LEFT, lnv_length_dp(120.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, a, LNV_PROP_ABSOLUTE_TOP, lnv_length_dp(182.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, a, LNV_PROP_WIDTH, lnv_length_dp(120.0f)));
    for (i = 0u; i < 3u; ++i) {
        LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_MENU_ITEM, &c));
        LNV_CHECK_OK(lnv_node_set_string(ui, c, LNV_PROP_TEXT, items[i]));
        LNV_CHECK_OK(lnv_node_append(ui, a, c));
    }
}

static void ui_g_bloom_on_(LnvUi *ui, LnvNode n, LnvFilterOp op)
{
    LnvValue v = lnv_value_filters(&op, 1u);
    LNV_CHECK_OK(lnv_node_set(ui, n, LNV_PROP_FILTER, &v));
}

/* The same things on the page and on a dark panel: light shows on what is dark, in either theme. */
static void ui_g_bloom_content_(LnvUi *ui, LnvNode page, const LnvTheme *th)
{
    const LnvColor8 night = lnv_color8(16u, 18u, 30u, 255u), white = lnv_color8(255u, 255u, 255u, 255u);
    const LnvValue pink = lnv_value_color(lnv_color8(255u, 90u, 170u, 255u));
    LnvFilterOp op;
    LnvNode n, c;
    uint32_t i;
    n = ui_g_fx_card_(ui, page, lnv_rect(0.0f, 100.0f, 400.0f, 100.0f), 0.0f, th, "color.surface");
    ui_g_fx_fill_(ui, n, LNV_PROP_BACKGROUND, night);
    ui_g_fx_fill_(ui, n, LNV_PROP_BORDER_BRUSH, night);
    for (i = 0u; i < 2u; ++i) {
        const float y = 100.0f * (float)i;
        n = ui_g_text_box_(ui, page, LNV_WIDGET_TEXT, "Neon", lnv_rect(20.0f, y + 26.0f, 92.0f, 40.0f), 32.0f);
        LNV_CHECK_OK(lnv_node_clear(ui, n, LNV_PROP_BACKGROUND));
        LNV_CHECK_OK(lnv_node_set(ui, n, LNV_PROP_FOREGROUND, &pink));
        ui_g_bloom_on_(ui, n, lnv_filter_bloom(16.0f, 2.5f));

        n = ui_g_text_box_(ui, page, LNV_WIDGET_BUTTON, "Start", lnv_rect(136.0f, y + 32.0f, 72.0f, 32.0f), 14.0f);
        LNV_CHECK_OK(lnv_node_set_enum(ui, n, LNV_PROP_VARIANT, 0u));
        op = lnv_filter_bloom(20.0f, 1.5f);
        op.u.bloom.tint = lnv_color8(120u, 170u, 255u, 255u);
        ui_g_bloom_on_(ui, n, op);

        LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_PROGRESS_BAR, &n));
        LNV_CHECK_OK(lnv_node_append(ui, page, n));
        LNV_CHECK_OK(lnv_node_set_length(ui, n, LNV_PROP_ABSOLUTE_LEFT, lnv_length_dp(236.0f)));
        LNV_CHECK_OK(lnv_node_set_length(ui, n, LNV_PROP_ABSOLUTE_TOP, lnv_length_dp(y + 30.0f)));
        LNV_CHECK_OK(lnv_node_set_length(ui, n, LNV_PROP_WIDTH, lnv_length_dp(140.0f)));
        LNV_CHECK_OK(lnv_node_set_float(ui, n, LNV_PROP_VALUE, 60.0f));
        ui_g_bloom_on_(ui, n, lnv_filter_bloom(8.0f, 3.0f));

        /* Only what is brighter than the threshold: the white box gives light, the blue one does not. */
        n = ui_g_fx_card_(ui, page, lnv_rect(236.0f, y + 54.0f, 140.0f, 30.0f), 6.0f, th, "color.accent");
        ui_g_fx_fill_(ui, n, LNV_PROP_BACKGROUND, lnv_color8(30u, 50u, 110u, 255u));
        ui_g_fx_fill_(ui, n, LNV_PROP_BORDER_BRUSH, lnv_color8(30u, 50u, 110u, 255u));
        LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_ABSOLUTE, &c));
        LNV_CHECK_OK(lnv_node_append(ui, n, c));
        c = ui_g_fx_card_(ui, c, lnv_rect(60.0f, 10.0f, 18.0f, 10.0f), 3.0f, th, "color.accent");
        ui_g_fx_fill_(ui, c, LNV_PROP_BACKGROUND, white);
        ui_g_fx_fill_(ui, c, LNV_PROP_BORDER_BRUSH, white);
        op = lnv_filter_bloom(12.0f, 3.0f);
        op.u.bloom.threshold = 0.7f;
        op.u.bloom.soft_knee = 0.2f;
        ui_g_bloom_on_(ui, n, op);
    }
}

/* ---- a drag (RFC-0040 §3.4, §4.3) ---- */

#define UI_G_DRAG_ROW 26.0f

/* Between two rows of a list; the list with the title is a column of texts with a widget class of its own. */
static bool ui_g_drag_place_(const LnvWidgetSelf *self, LnvVec2 pt, LnvDropPlace *out, LnvRect *out_mark)
{
    float row = floorf(pt.y / UI_G_DRAG_ROW + 0.5f);
    LNV_UNUSED(self);
    out->where = LNV_DROP_BEFORE;
    out->index = (uint32_t)row;
    *out_mark = lnv_rect(6.0f, row * UI_G_DRAG_ROW, 128.0f, 0.0f);
    return true;
}

typedef struct UiGDrag {
    LnvUiDragDesc desc;
    LnvPointerType pointer;
    LnvVec2 from, to;
    bool foreign;                /* of another program: nothing is pressed here */
} UiGDrag;

static void ui_g_drag_prepare_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    LNV_CHECK_OK(lnv_ui_start_drag(ui, ev->current, &((UiGDrag *)user)->desc));
}

static LnvNode ui_g_drag_panel_(LnvUi *ui, LnvNode page, LnvWidgetClassId widget, LnvRect r, const LnvTheme *th, uint32_t rows,
                                const char *const *text)
{
    LnvNode n = ui_g_fx_card_(ui, page, r, 8.0f, th, "color.surface"), list;
    LnvValue v;
    uint32_t i;
    LNV_CHECK_OK(lnv_theme_token(th, "color.border", &v));
    ui_g_fx_fill_(ui, n, LNV_PROP_BORDER_BRUSH, v.u.color);
    LNV_CHECK_OK(lnv_node_create(ui, widget, &list));
    LNV_CHECK_OK(lnv_node_append(ui, n, list));
    LNV_CHECK_OK(lnv_node_set_length(ui, list, LNV_PROP_WIDTH, lnv_length_dp(r.w)));
    LNV_CHECK_OK(lnv_node_set_length(ui, list, LNV_PROP_HEIGHT, lnv_length_dp(r.h)));
    for (i = 0u; i < rows; ++i) {
        LnvNode t = ui_g_text_box_(ui, list, LNV_WIDGET_TEXT, text[i],
                                   lnv_rect(12.0f, UI_G_DRAG_ROW * (float)i + 4.0f, r.w - 16.0f, 18.0f), 13.0f);
        LNV_CHECK_OK(lnv_node_clear(ui, t, LNV_PROP_BACKGROUND));
    }
    return list;
}

/* What is dragged is on the left and what would take it on the right; `mode`: a line between two rows with several
 * things and moving, a whole control that would copy, and a node of its own over nothing, below a finger. */
static void ui_g_drag_content_(LnvUi *ui, LnvNode page, const LnvTheme *th, uint32_t mode, UiGDrag *d)
{
    static const char *const from[4] = {"Morning", "", "Seven Hills", "Night Train"};
    static const char *const to[3] = {"First", "Second", "Third"};
    static const char *const label[1] = {"Playlist"};
    static LnvWidgetCallbacks cb;
    LnvWidgetClassDesc cd;
    LnvWidgetClassId rows = 0u;
    LnvNode source, target, own, t;
    LnvValue v;
    cb = lnv_widget_callbacks_init();
    cb.drop_place = ui_g_drag_place_;
    memset(&cd, 0, sizeof(cd));
    cd.size = (uint32_t)sizeof(cd);
    cd.name = "GoldenRows";
    cd.base = "Absolute";
    cd.content = LNV_CONTENT_MULTIPLE;
    cd.callbacks = &cb;
    LNV_REQUIRE(lnv_ui_register_widget(ui, &cd, &rows) == LNV_OK);
    (void)ui_g_drag_panel_(ui, page, LNV_WIDGET_ABSOLUTE, lnv_rect(16.0f, 16.0f, 140.0f, 112.0f), th, 4u, from);
    source = ui_g_fx_card_(ui, page, lnv_rect(20.0f, 44.0f, 132.0f, 26.0f), 6.0f, th, "color.list.selected");
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_ABSOLUTE, &t));
    LNV_CHECK_OK(lnv_node_append(ui, source, t));
    t = ui_g_text_box_(ui, t, LNV_WIDGET_TEXT, "Harbour", lnv_rect(7.0f, 3.0f, 120.0f, 18.0f), 13.0f);
    LNV_CHECK_OK(lnv_node_clear(ui, t, LNV_PROP_BACKGROUND));
    LNV_CHECK_OK(lnv_node_on(ui, source, LNV_UI_EVENT_DRAG_PREPARE, 0u, ui_g_drag_prepare_, d, NULL));
    target = ui_g_drag_panel_(ui, page, mode == 0u ? rows : LNV_WIDGET_ABSOLUTE, lnv_rect(200.0f, 16.0f, 140.0f, 112.0f), th,
                              mode == 0u ? 3u : 1u, mode == 0u ? to : label);
    if (mode == 1u) target = lnv_node_parent(ui, target); /* the card itself, with its corners */
    LNV_CHECK_OK(lnv_node_set_string(ui, target, LNV_PROP_DROP_TYPES, "app/track"));
    d->desc = lnv_ui_drag_desc_default();
    d->desc.local_type = "app/track";
    d->pointer = LNV_POINTER_MOUSE;
    d->from = lnv_vec2(40.0f, 56.0f);
    d->to = lnv_vec2(250.0f, 70.0f);
    if (mode == 0u) d->desc.count = 12u;
    if (mode == 1u) d->desc.allowed = LNV_DRAG_ACTION_COPY;
    if (mode == 2u) {
        d->pointer = LNV_POINTER_TOUCH;
        d->to = lnv_vec2(178.0f, 118.0f);
        LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_BUTTON, &own));
        LNV_CHECK_OK(lnv_node_set_string(ui, own, LNV_PROP_TEXT, "Harbour"));
        LNV_CHECK_OK(lnv_node_set_float(ui, own, LNV_PROP_FONT_SIZE, 13.0f));
        memset(&v, 0, sizeof(v));
        v.type = LNV_VALUE_CORNER_RADII;
        v.u.radii = lnv_corner_radii(14.0f);
        LNV_CHECK_OK(lnv_node_set(ui, own, LNV_PROP_CORNER_RADIUS, &v));
        d->desc.preview = own;
        d->desc.hotspot = lnv_vec2(20.0f, 14.0f);
    }
}

/* ---- a tab of a DockSpace (RFC-0023 §2.7) ---- */

/* `mode`: over the marks of a group; along its own tabs; at the edge of the window; over the marks, from right to left. */
static void ui_g_dock_drag_content_(LnvUi *ui, LnvNode page, uint32_t mode, UiGDrag *d)
{
    static const struct {
        const char *id, *title, *beside;
        LnvDockDropZone zone;
    } panels[6] = {
        {"main", "main.c", NULL, LNV_DOCK_DROP_CENTER},       {"notes", "notes.md", "main", LNV_DOCK_DROP_CENTER},
        {"todo", "todo.txt", "main", LNV_DOCK_DROP_CENTER},   {"files", "Files", "main", LNV_DOCK_DROP_LEFT},
        {"search", "Search", "files", LNV_DOCK_DROP_CENTER},  {"output", "Output", "main", LNV_DOCK_DROP_BOTTOM},
    };
    LnvNode dock;
    uint32_t i;
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_DOCK_SPACE, &dock) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(ui, page, dock));
    LNV_CHECK_OK(lnv_node_set_length(ui, dock, LNV_PROP_WIDTH, lnv_length_dp(480.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, dock, LNV_PROP_HEIGHT, lnv_length_dp(320.0f)));
    for (i = 0u; i < 6u; ++i) {
        LnvDockPanelDesc desc = lnv_dock_panel_desc_default();
        LnvNode text;
        desc.panel_id = panels[i].id;
        desc.title_utf8 = panels[i].title;
        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_ABSOLUTE, &desc.content) == LNV_OK);
        text = ui_g_text_box_(ui, desc.content, LNV_WIDGET_TEXT, panels[i].title, lnv_rect(10.0f, 8.0f, 120.0f, 20.0f), 13.0f);
        LNV_CHECK_OK(lnv_node_clear(ui, text, LNV_PROP_BACKGROUND));
        LNV_REQUIRE(lnv_dock_space_add_panel(ui, dock, &desc, panels[i].beside, panels[i].zone, i == 3u ? 0.35f : i == 5u ? 0.3f : 0.5f) == LNV_OK);
    }
    LNV_CHECK_OK(lnv_dock_space_activate_panel(ui, dock, "main"));
    d->pointer = LNV_POINTER_MOUSE;
    d->from = lnv_vec2(mode == 3u ? 465.0f : 190.0f, 12.0f);              /* main.c */
    if (mode == 0u) d->to = lnv_vec2(84.0f + 36.0f, 174.0f);             /* right of Files */
    if (mode == 1u) d->to = lnv_vec2(310.0f, 15.0f);                     /* behind notes.md */
    if (mode == 2u) d->to = lnv_vec2(460.0f, 174.0f);                    /* at the right of everything */
    if (mode == 3u) d->to = lnv_vec2(84.0f - 36.0f, 174.0f);
}

/* ---- rows that change places (RFC-0040 §5) ---- */

static const char *const ui_g_tracks_[12] = {"Morning", "Harbour", "Seven Hills", "Night Train", "Paper Boat", "Snow",
                                             "Ferry", "Lantern", "Old Town", "Rain", "Far Field", "Home"};

static uint32_t ui_g_track_count_(const LnvListModel *m) { LNV_UNUSED(m); return 12u; }
static uint64_t ui_g_track_key_(const LnvListModel *m, uint32_t row) { LNV_UNUSED(m); return (uint64_t)row + 1u; }
static LnvResult ui_g_track_subscribe_(LnvListModel *m, LnvListModelChangedFn fn, void *user, uint64_t *out_token)
{
    LNV_UNUSED(m);
    LNV_UNUSED(fn);
    LNV_UNUSED(user);
    *out_token = 1u;
    return LNV_OK;
}
static void ui_g_track_unsubscribe_(LnvListModel *m, uint64_t token) { LNV_UNUSED(m); LNV_UNUSED(token); }

static LnvResult ui_g_track_create_(LnvUi *ui, uint32_t type, void *user, LnvNode *out)
{
    LnvThickness pad;
    LnvValue v;
    LnvResult r = lnv_node_create(ui, LNV_WIDGET_TEXT, out);
    LNV_UNUSED(type);
    LNV_UNUSED(user);
    if (r != LNV_OK) return r;
    memset(&pad, 0, sizeof(pad));
    pad.left = 8.0f;
    pad.top = 4.0f;
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_THICKNESS;
    v.u.thickness = pad;
    LNV_CHECK_OK(lnv_node_set(ui, *out, LNV_PROP_PADDING, &v));
    return lnv_node_set_float(ui, *out, LNV_PROP_FONT_SIZE, 13.0f);
}

static void ui_g_track_bind_(LnvUi *ui, LnvNode item, const LnvListModel *m, uint32_t row, void *user)
{
    LNV_UNUSED(m);
    LNV_UNUSED(user);
    LNV_CHECK_OK(lnv_node_set_string(ui, item, LNV_PROP_TEXT, ui_g_tracks_[row]));
}

static void ui_g_track_cell_(LnvUi *ui, LnvNode cell, const LnvListModel *m, uint32_t row, uint32_t column_id, void *user)
{
    char text[8];
    LNV_UNUSED(m);
    LNV_UNUSED(user);
    (void)snprintf(text, sizeof(text), "%u:%02u", 2u + row % 3u, (row * 17u) % 60u);
    LNV_CHECK_OK(lnv_node_set_string(ui, cell, LNV_PROP_TEXT, column_id == 1u ? ui_g_tracks_[row] : text));
}

/* `mode`: one row of a list, one tile of a grid, and three rows of a table. The line is where they would go. */
static void ui_g_reorder_content_(LnvUi *ui, LnvNode page, uint32_t mode, UiGDrag *d)
{
    static LnvListModelVtbl vtbl;
    static LnvListModel model;
    LnvNode list;
    memset(&vtbl, 0, sizeof(vtbl));
    vtbl.size = (uint32_t)sizeof(vtbl);
    vtbl.count = ui_g_track_count_;
    vtbl.item_key = ui_g_track_key_;
    vtbl.subscribe = ui_g_track_subscribe_;
    vtbl.unsubscribe = ui_g_track_unsubscribe_;
    model.vtbl = &vtbl;
    LNV_REQUIRE(lnv_node_create(ui, mode == 2u ? LNV_WIDGET_TABLE_VIEW : LNV_WIDGET_LIST_VIEW, &list) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(ui, page, list));
    LNV_CHECK_OK(lnv_node_set_length(ui, list, LNV_PROP_ABSOLUTE_LEFT, lnv_length_dp(16.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, list, LNV_PROP_ABSOLUTE_TOP, lnv_length_dp(12.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, list, LNV_PROP_WIDTH, lnv_length_dp(mode == 0u ? 180.0f : 320.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, list, LNV_PROP_HEIGHT, lnv_length_dp(160.0f)));
    LNV_CHECK_OK(lnv_node_set_bool(ui, list, LNV_PROP_CAN_REORDER, true));
    LNV_CHECK_OK(lnv_node_set_enum(ui, list, LNV_PROP_SELECTION_MODE, 2u));
    if (mode == 2u) {
        LnvTableCellDelegate dg = lnv_table_cell_delegate_default();
        LnvTableColumnDesc cols[2];
        cols[0] = cols[1] = lnv_table_column_desc_default();
        cols[0].column_id = 1u;
        cols[0].title_utf8 = "Title";
        cols[0].width_dip = 180.0f;
        cols[1].column_id = 2u;
        cols[1].title_utf8 = "Length";
        cols[1].width_dip = 100.0f;
        dg.create_cell = ui_g_track_create_;
        dg.bind_cell = ui_g_track_cell_;
        LNV_CHECK_OK(lnv_table_view_set_columns(ui, list, cols, 2u));
        LNV_CHECK_OK(lnv_table_view_set_delegate(ui, list, &dg));
        LNV_CHECK_OK(lnv_table_view_set_model(ui, list, &model));
        LNV_CHECK_OK(lnv_node_set_float(ui, list, LNV_PROP_ROW_HEIGHT, 26.0f));
        LNV_CHECK_OK(lnv_table_view_set_selected_row(ui, list, 0u, true));
        LNV_CHECK_OK(lnv_table_view_set_selected_row(ui, list, 1u, false));
        LNV_CHECK_OK(lnv_table_view_set_selected_row(ui, list, 3u, false));
        d->from = lnv_vec2(60.0f, 71.0f);
        d->to = lnv_vec2(100.0f, 122.0f);
    } else {
        LnvListViewDelegate dg = lnv_list_view_delegate_default();
        dg.create_item = ui_g_track_create_;
        dg.bind_item = ui_g_track_bind_;
        LNV_CHECK_OK(lnv_list_view_set_delegate(ui, list, &dg));
        LNV_CHECK_OK(lnv_list_view_set_model(ui, list, &model));
        LNV_CHECK_OK(lnv_node_set_float(ui, list, LNV_PROP_ITEM_EXTENT, mode == 0u ? 26.0f : 48.0f));
        if (mode == 1u) LNV_CHECK_OK(lnv_node_set_float(ui, list, LNV_PROP_MIN_TILE_EXTENT, 100.0f));
        d->from = mode == 0u ? lnv_vec2(40.0f, 50.0f) : lnv_vec2(140.0f, 40.0f);
        d->to = mode == 0u ? lnv_vec2(70.0f, 114.0f) : lnv_vec2(218.0f, 92.0f);
    }
}

/* Morning, Harbour (Seven Hills, Night Train (Paper Boat)), Snow, Ferry; ids are the places in ui_g_tracks_ plus one. */
static uint32_t ui_g_node_count_(const LnvTreeModel *m, uint64_t id)
{
    LNV_UNUSED(m);
    return id == LNV_TREE_ROOT_ID ? 4u : id == 2u ? 2u : id == 4u ? 1u : 0u;
}
static uint64_t ui_g_node_child_(const LnvTreeModel *m, uint64_t id, uint32_t index)
{
    static const uint64_t top[4] = {1u, 2u, 6u, 7u};
    LNV_UNUSED(m);
    return id == LNV_TREE_ROOT_ID ? top[index] : id == 2u ? 3u + (uint64_t)index : 5u;
}
static bool ui_g_node_has_children_(const LnvTreeModel *m, uint64_t id) { LNV_UNUSED(m); return id == 2u || id == 4u; }
static LnvResult ui_g_node_subscribe_(LnvTreeModel *m, LnvTreeModelChangedFn fn, void *user, uint64_t *out_token)
{
    LNV_UNUSED(m);
    LNV_UNUSED(fn);
    LNV_UNUSED(user);
    *out_token = 1u;
    return LNV_OK;
}
static void ui_g_node_unsubscribe_(LnvTreeModel *m, uint64_t token) { LNV_UNUSED(m); LNV_UNUSED(token); }

static void ui_g_node_bind_(LnvUi *ui, LnvNode item, const LnvTreeModel *m, uint64_t id, uint32_t depth, bool expanded, bool has_children,
                            void *user)
{
    LNV_UNUSED(m);
    LNV_UNUSED(depth);
    LNV_UNUSED(expanded);
    LNV_UNUSED(has_children);
    LNV_UNUSED(user);
    LNV_CHECK_OK(lnv_node_set_string(ui, item, LNV_PROP_TEXT, ui_g_tracks_[id - 1u]));
}

/* `mode`: a node with all that is below it goes in between, a node goes into another one, and a tab is moved in its bar, also from right
 * to left. */
static void ui_g_reorder_nodes_(LnvUi *ui, LnvNode page, uint32_t mode, UiGDrag *d)
{
    static LnvTreeModelVtbl vtbl;
    static LnvTreeModel model;
    LnvNode n;
    uint32_t i;
    LNV_REQUIRE(lnv_node_create(ui, mode < 2u ? LNV_WIDGET_TREE_VIEW : LNV_WIDGET_TAB_VIEW, &n) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(ui, page, n));
    LNV_CHECK_OK(lnv_node_set_length(ui, n, LNV_PROP_ABSOLUTE_LEFT, lnv_length_dp(16.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, n, LNV_PROP_ABSOLUTE_TOP, lnv_length_dp(12.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, n, LNV_PROP_WIDTH, lnv_length_dp(mode < 2u ? 220.0f : 328.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, n, LNV_PROP_HEIGHT, lnv_length_dp(mode < 2u ? 160.0f : 96.0f)));
    LNV_CHECK_OK(lnv_node_set_bool(ui, n, LNV_PROP_CAN_REORDER, true));
    if (mode < 2u) {
        LnvTreeViewDelegate dg = lnv_tree_view_delegate_default();
        memset(&vtbl, 0, sizeof(vtbl));
        vtbl.size = (uint32_t)sizeof(vtbl);
        vtbl.child_count = ui_g_node_count_;
        vtbl.child_id = ui_g_node_child_;
        vtbl.has_children = ui_g_node_has_children_;
        vtbl.subscribe = ui_g_node_subscribe_;
        vtbl.unsubscribe = ui_g_node_unsubscribe_;
        model.vtbl = &vtbl;
        dg.create_item = ui_g_track_create_;
        dg.bind_item = ui_g_node_bind_;
        LNV_CHECK_OK(lnv_tree_view_set_delegate(ui, n, &dg));
        LNV_CHECK_OK(lnv_tree_view_set_model(ui, n, &model));
        LNV_CHECK_OK(lnv_node_set_float(ui, n, LNV_PROP_ITEM_EXTENT, 26.0f));
        LNV_CHECK_OK(lnv_tree_view_expand(ui, n, 2u));
        LNV_CHECK_OK(lnv_tree_view_expand(ui, n, 4u));
        if (mode == 1u) LNV_CHECK_OK(lnv_node_set_enum(ui, n, LNV_PROP_DROP_PLACES, LNV_PROP_DROP_PLACES_BOTH));
        d->from = mode == 0u ? lnv_vec2(90.0f, 104.0f) : lnv_vec2(70.0f, 26.0f);
        d->to = mode == 0u ? lnv_vec2(116.0f, 60.0f) : lnv_vec2(120.0f, 156.0f);
        return;
    }
    if (mode == 3u) LNV_CHECK_OK(lnv_node_set_enum(ui, n, LNV_PROP_DIRECTION, 2u));
    for (i = 0u; i < 3u; ++i) {
        LnvNode tab;
        LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_PANEL, &tab));
        LNV_CHECK_OK(lnv_node_set_string(ui, tab, LNV_PROP_TAB_VIEW_TITLE, ui_g_tracks_[i]));
        LNV_CHECK_OK(lnv_node_set_bool(ui, tab, LNV_PROP_TAB_VIEW_CLOSABLE, i != 2u));
        LNV_CHECK_OK(lnv_node_append(ui, n, tab));
    }
    d->from = mode == 2u ? lnv_vec2(50.0f, 28.0f) : lnv_vec2(290.0f, 28.0f);
    d->to = mode == 2u ? lnv_vec2(172.0f, 30.0f) : lnv_vec2(170.0f, 30.0f);
}

static void ui_g_drag_event_(LnvUi *ui, const UiGDrag *d, LnvEventType type, LnvVec2 at, int64_t time_ns)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = type;
    ev.timestamp_ns = time_ns;
    ev.u.pointer.pointer_type = d->pointer;
    ev.u.pointer.button = type == LNV_EVENT_POINTER_MOVE ? LNV_BUTTON_NONE : LNV_BUTTON_LEFT;
    ev.u.pointer.x = at.x;
    ev.u.pointer.y = at.y;
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
}

/* A TextField above a TextArea, both with a selection. `mode` 0: text of another program is over the area, which shows where it would go;
 * 1: what is selected in the area is over the field. */
static void ui_g_text_drag_content_(LnvUi *ui, LnvNode page, uint32_t mode, UiGDrag *d)
{
    static const char field[] = "Evening drive", area[] = "The night train leaves at nine, and\nnobody knows where it will stop.";
    LnvTextRange sel = {4u, 15u};
    uint32_t i;
    for (i = 0u; i < 2u; ++i) {
        LnvNode n;
        LNV_REQUIRE(lnv_node_create(ui, i == 0u ? LNV_WIDGET_TEXT_FIELD : LNV_WIDGET_TEXT_AREA, &n) == LNV_OK);
        LNV_CHECK_OK(lnv_node_append(ui, page, n));
        LNV_CHECK_OK(lnv_node_set_string(ui, n, LNV_PROP_TEXT, i == 0u ? field : area));
        LNV_CHECK_OK(lnv_node_set_length(ui, n, LNV_PROP_ABSOLUTE_LEFT, lnv_length_dp(16.0f)));
        LNV_CHECK_OK(lnv_node_set_length(ui, n, LNV_PROP_ABSOLUTE_TOP, lnv_length_dp(i == 0u ? 12.0f : 60.0f)));
        LNV_CHECK_OK(lnv_node_set_length(ui, n, LNV_PROP_WIDTH, lnv_length_dp(288.0f)));
        LNV_CHECK_OK(lnv_node_set_length(ui, n, LNV_PROP_HEIGHT, lnv_length_dp(i == 0u ? 32.0f : 76.0f)));
        if (i == 0u) continue;
        LNV_CHECK_OK(lnv_text_area_set_selection(ui, n, sel));
        if (mode == 0u) LNV_CHECK_OK(lnv_node_focus(ui, n, LNV_FOCUS_POINTER));
    }
    d->foreign = mode == 0u;
    d->from = lnv_vec2(84.0f, 76.0f);
    d->to = mode == 0u ? lnv_vec2(132.0f, 94.0f) : lnv_vec2(84.0f, 29.0f);
}

/* Text of another program is over `d->to`. */
static void ui_g_drag_foreign_(LnvUi *ui, const UiGDrag *d)
{
    static const char *const types[] = {"text/plain"};
    LnvDropInput in = lnv_drop_input_default();
    LnvDropReply reply;
    in.phase = LNV_DROP_PHASE_OVER;
    in.position = d->to;
    in.allowed = LNV_DRAG_ACTION_COPY;
    in.types = types;
    in.type_count = 1u;
    LNV_CHECK_OK(lnv_ui_drop_input(ui, LNV_VIEWPORT_MAIN, &in, &reply));
    LNV_CHECK_EQ_U64(reply.action, LNV_DRAG_ACTION_COPY);
}

/* ---- days (RFC-0041 §6) ---- */

static LnvCalendarDayFlags ui_g_day_flags_(void *user, LnvDate date)
{
    LNV_UNUSED(user);
    if (date.month != 12u) return 0u;
    if (date.day == 9u || date.day == 23u) return LNV_CALENDAR_DAY_MARKED;
    if (date.day == 15u) return LNV_CALENDAR_DAY_RANGE_START;
    if (date.day == 18u) return LNV_CALENDAR_DAY_RANGE_END;
    if (date.day == 16u || date.day == 17u) return LNV_CALENDAR_DAY_IN_RANGE;
    return date.day == 5u || date.day == 6u ? LNV_CALENDAR_DAY_DISABLED : 0u;
}

/* A month with everything that a day can be; beside it a year and 12 years, which ui_g_calendar_clicks_ opens. */
static void ui_g_calendar_content_(LnvUi *ui, LnvNode page, LnvNode out_calendars[3])
{
    static const LnvRect at[3] = {{16.0f, 16.0f, 284.0f, 224.0f}, {324.0f, 12.0f, 260.0f, 112.0f}, {324.0f, 132.0f, 260.0f, 112.0f}};
    uint32_t i;
    for (i = 0u; i < 3u; ++i) {
        LnvNode n;
        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_CALENDAR, &n) == LNV_OK);
        LNV_CHECK_OK(lnv_node_append(ui, page, n));
        LNV_CHECK_OK(lnv_node_set_length(ui, n, LNV_PROP_ABSOLUTE_LEFT, lnv_length_dp(at[i].x)));
        LNV_CHECK_OK(lnv_node_set_length(ui, n, LNV_PROP_ABSOLUTE_TOP, lnv_length_dp(at[i].y)));
        LNV_CHECK_OK(lnv_node_set_length(ui, n, LNV_PROP_WIDTH, lnv_length_dp(at[i].w)));
        LNV_CHECK_OK(lnv_node_set_length(ui, n, LNV_PROP_HEIGHT, lnv_length_dp(at[i].h)));
        LNV_CHECK_OK(lnv_node_set_string(ui, n, LNV_PROP_TODAY, "2026-12-25"));
        LNV_CHECK_OK(lnv_node_set_string(ui, n, LNV_PROP_DATE, i == 0u ? "2026-12-11" : "2025-03-25"));
        LNV_CHECK_OK(lnv_node_set_string(ui, n, LNV_PROP_MIN_DATE, "2018-01-01"));
        LNV_CHECK_OK(lnv_node_set_string(ui, n, LNV_PROP_MAX_DATE, i == 1u ? "2025-10-31" : "2027-01-07"));
        out_calendars[i] = n;
    }
    LNV_CHECK_OK(lnv_node_set_bool(ui, out_calendars[0], LNV_PROP_SHOW_WEEK_NUMBERS, true));
    LNV_CHECK_OK(lnv_calendar_set_day_flags(ui, out_calendars[0], ui_g_day_flags_, NULL));
}

/* On the titles: once for the months, twice for the years. Then the pointer rests on a day of the month. */
static void ui_g_calendar_clicks_(LnvUi *ui, const LnvNode calendars[3], int64_t time_ns)
{
    const LnvRect month = lnv_node_window_bounds(ui, calendars[0]);
    LnvEvent ev;
    uint32_t i;
    memset(&ev, 0, sizeof(ev));
    ev.timestamp_ns = time_ns;
    ev.u.pointer.pointer_type = LNV_POINTER_MOUSE;
    ev.u.pointer.button = LNV_BUTTON_LEFT;
    for (i = 1u; i < 4u; ++i) {
        const LnvRect r = lnv_node_window_bounds(ui, calendars[i == 1u ? 1u : 2u]);
        ev.u.pointer.x = r.x + r.w * 0.5f;
        ev.u.pointer.y = r.y + 4.0f;
        ev.type = LNV_EVENT_POINTER_DOWN;
        LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
        ev.type = LNV_EVENT_POINTER_UP;
        LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    }
    ev.type = LNV_EVENT_POINTER_MOVE;
    ev.u.pointer.button = LNV_BUTTON_NONE;
    ev.u.pointer.x = month.x + 158.0f;
    ev.u.pointer.y = month.y + 154.0f;
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
}

/* The keyboard is a week behind the chosen day. */
static void ui_g_calendar_keys_(LnvUi *ui, LnvNode calendar, int64_t time_ns)
{
    LnvEvent ev;
    LNV_CHECK_OK(lnv_node_focus(ui, calendar, LNV_FOCUS_TAB));
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_KEY_DOWN;
    ev.timestamp_ns = time_ns;
    ev.u.key.key = LNV_KEY_DOWN;
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
}

/* ---- dates and times (RFC-0041 §7) ---- */

/* The three `parts`, no value, a value that cannot be changed, a box that is too narrow, and one with its popup open below. */
static LnvNode ui_g_date_time_content_(LnvUi *ui, LnvNode page)
{
    static const struct { LnvRect at; uint32_t parts; const char *value; bool enabled; } boxes[7] = {
        {{16.0f, 16.0f, 0.0f, 0.0f}, LNV_PROP_PARTS_DATE_TIME, "2026-12-11T14:30", true},
        {{296.0f, 16.0f, 0.0f, 0.0f}, LNV_PROP_PARTS_DATE, "2026-12-05", true},
        {{446.0f, 16.0f, 0.0f, 0.0f}, LNV_PROP_PARTS_TIME, "09:05", true},
        {{296.0f, 66.0f, 0.0f, 0.0f}, LNV_PROP_PARTS_DATE, "", true},
        {{446.0f, 66.0f, 0.0f, 0.0f}, LNV_PROP_PARTS_TIME, "09:05", false},
        {{296.0f, 116.0f, 110.0f, 0.0f}, LNV_PROP_PARTS_DATE_TIME, "2026-12-11T14:30", true},
        {{296.0f, 166.0f, 250.0f, 34.0f}, LNV_PROP_PARTS_DATE_TIME, "2026-12-11T14:30", true},
    };
    LnvNode first = {0u};
    uint32_t i;
    for (i = 0u; i < 7u; ++i) {
        LnvNode n;
        if (lnv_node_create(ui, LNV_WIDGET_DATE_TIME_PICKER, &n) != LNV_OK) return first;
        LNV_CHECK_OK(lnv_node_append(ui, page, n));
        LNV_CHECK_OK(lnv_node_set_length(ui, n, LNV_PROP_ABSOLUTE_LEFT, lnv_length_dp(boxes[i].at.x)));
        LNV_CHECK_OK(lnv_node_set_length(ui, n, LNV_PROP_ABSOLUTE_TOP, lnv_length_dp(boxes[i].at.y)));
        if (boxes[i].at.w > 0.0f) LNV_CHECK_OK(lnv_node_set_length(ui, n, LNV_PROP_WIDTH, lnv_length_dp(boxes[i].at.w)));
        LNV_CHECK_OK(lnv_node_set_enum(ui, n, LNV_PROP_PARTS, boxes[i].parts));
        LNV_CHECK_OK(lnv_node_set_string(ui, n, LNV_PROP_DATE_TIME, boxes[i].value));
        LNV_CHECK_OK(lnv_node_set_string(ui, n, LNV_PROP_TODAY, "2026-12-25"));
        LNV_CHECK_OK(lnv_node_set_bool(ui, n, LNV_PROP_ENABLED, boxes[i].enabled));
        if (i == 0u) first = n;
    }
    return first;
}

/* The first opens its popup, whose time gets the focus; the others stay as they are. */
static void ui_g_date_time_keys_(LnvUi *ui, LnvNode box, int64_t time_ns)
{
    LnvEvent ev;
    LNV_CHECK_OK(lnv_node_focus(ui, box, LNV_FOCUS_TAB));
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_KEY_DOWN;
    ev.timestamp_ns = time_ns;
    ev.u.key.key = LNV_KEY_DOWN;
    ev.u.key.mods = LNV_MOD_ALT;
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    ev.u.key.key = LNV_KEY_TAB;
    ev.u.key.mods = 0u;
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
}

/* ---- colors (RFC-0041 section 8) ---- */

static LnvNode ui_g_color_node_(LnvUi *ui, LnvNode page, LnvWidgetClassId widget, float x, float y, LnvColor8 color, bool alpha)
{
    static const LnvColor8 swatches[14] = {
        {0u, 0u, 0u, 255u}, {255u, 255u, 255u, 255u}, {239u, 68u, 68u, 255u}, {249u, 115u, 22u, 255u}, {234u, 179u, 8u, 255u},
        {34u, 197u, 94u, 255u}, {20u, 184u, 166u, 255u}, {59u, 130u, 246u, 255u}, {99u, 102u, 241u, 255u}, {168u, 85u, 247u, 255u},
        {236u, 72u, 153u, 255u}, {59u, 130u, 246u, 128u}, {236u, 72u, 153u, 64u}, {0u, 0u, 0u, 0u},
    };
    LnvNode n = {0u};
    if (lnv_node_create(ui, widget, &n) != LNV_OK) return n;
    LNV_CHECK_OK(lnv_node_append(ui, page, n));
    LNV_CHECK_OK(lnv_node_set_length(ui, n, LNV_PROP_ABSOLUTE_LEFT, lnv_length_dp(x)));
    LNV_CHECK_OK(lnv_node_set_length(ui, n, LNV_PROP_ABSOLUTE_TOP, lnv_length_dp(y)));
    LNV_CHECK_OK(lnv_node_set_bool(ui, n, LNV_PROP_SHOW_ALPHA, alpha));
    LNV_CHECK_OK(lnv_node_set_color(ui, n, LNV_PROP_COLOR, color));
    if (alpha) LNV_CHECK_OK(lnv_color_picker_set_swatches(ui, n, swatches, 14u));
    return n;
}

/* A panel with everything, whose hue has the keyboard; three buttons, and the last one has opened its panel. */
static LnvNode ui_g_color_content_(LnvUi *ui, LnvNode page)
{
    LnvNode n;
    (void)ui_g_color_node_(ui, page, LNV_WIDGET_COLOR_WELL, 272.0f, 12.0f, lnv_color8(59u, 130u, 246u, 128u), true);
    n = ui_g_color_node_(ui, page, LNV_WIDGET_COLOR_WELL, 328.0f, 12.0f, lnv_color8(239u, 68u, 68u, 255u), false);
    LNV_CHECK_OK(lnv_node_set_bool(ui, n, LNV_PROP_ENABLED, false));
    n = ui_g_color_node_(ui, page, LNV_WIDGET_COLOR_WELL, 384.0f, 12.0f, lnv_color8(20u, 120u, 90u, 255u), false);
    LNV_CHECK_OK(lnv_node_set_bool(ui, n, LNV_PROP_OPEN, true));
    return ui_g_color_node_(ui, page, LNV_WIDGET_COLOR_PICKER, 12.0f, 12.0f, lnv_color8(168u, 85u, 247u, 200u), true);
}

static void ui_g_color_keys_(LnvUi *ui, LnvNode picker, int64_t time_ns)
{
    LnvEvent ev;
    LNV_CHECK_OK(lnv_node_focus(ui, picker, LNV_FOCUS_TAB));
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_KEY_DOWN;
    ev.timestamp_ns = time_ns;
    ev.u.key.key = LNV_KEY_TAB;   /* from the plane to the hue */
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
}

/* ---- fonts (RFC-0041 section 9) ---- */

/* One chosen, one that is not here, one disabled without any; the first is open. */
static LnvNode ui_g_font_content_(LnvUi *ui, LnvNode page)   /* in the dark picture it is being typed into: ui_g_font_keys_ */
{
    static const char *const families[3] = {"Blocks", "Not installed", ""};
    LnvNode first = {0u};
    uint32_t i;
    for (i = 0u; i < 3u; ++i) {
        LnvNode n;
        if (lnv_node_create(ui, LNV_WIDGET_FONT_PICKER, &n) != LNV_OK) return first;
        LNV_CHECK_OK(lnv_node_append(ui, page, n));
        LNV_CHECK_OK(lnv_node_set_length(ui, n, LNV_PROP_ABSOLUTE_LEFT, lnv_length_dp(i == 0u ? 12.0f : 232.0f)));
        LNV_CHECK_OK(lnv_node_set_length(ui, n, LNV_PROP_ABSOLUTE_TOP, lnv_length_dp(i == 2u ? 56.0f : 12.0f)));
        LNV_CHECK_OK(lnv_node_set_length(ui, n, LNV_PROP_WIDTH, lnv_length_dp(i == 0u ? 208.0f : 156.0f)));
        LNV_CHECK_OK(lnv_node_set_string(ui, n, LNV_PROP_FAMILY, families[i]));
        LNV_CHECK_OK(lnv_node_set_string(ui, n, LNV_PROP_PLACEHOLDER, "Font"));
        LNV_CHECK_OK(lnv_node_set_bool(ui, n, LNV_PROP_ENABLED, i != 2u));
#if defined(LNV_GOLDEN_HAS_UI_INTERNAL)
        lnv_wfont_no_threads_for_test_(ui, n, 60000 * LNV_NS_PER_MS);   /* all of the previews in the next frame */
#endif
        if (i == 0u) first = n;
    }
    return first;
}

static void ui_g_font_keys_(LnvUi *ui, LnvNode picker, int64_t time_ns)
{
    LnvEvent ev;
    LNV_CHECK_OK(lnv_node_focus(ui, picker, LNV_FOCUS_TAB));
    memset(&ev, 0, sizeof(ev));
    ev.timestamp_ns = time_ns;
    ev.type = LNV_EVENT_KEY_DOWN;
    ev.u.key.key = (LnvKey)'a';
#if defined(__APPLE__)
    ev.u.key.mods = LNV_MOD_SUPER;
#else
    ev.u.key.mods = LNV_MOD_CTRL;
#endif
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    memset(&ev, 0, sizeof(ev));
    ev.timestamp_ns = time_ns;
    ev.type = LNV_EVENT_TEXT_INPUT;
    ev.u.text.text = "pl";
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
}

/* The font at `path`, and others that are made of it or of nothing: letters that are boxes, and pictures instead of letters. */
static uint32_t ui_g_font_sources_(const void *ttf, uint8_t *out_made[3], LnvFontSource *sources)
{
    static const LnvTestFontName names[2] = {{1u, 0x0409u, "Pictures"}, {1u, 0x0409u, "Plex again"}};
    uint32_t i;
    size_t sizes[3] = {0u, 0u, 0u};
    out_made[0] = lnv_build_synth_multiscript_ttf("Blocks", &sizes[0]);
    out_made[1] = lnv_test_font_renamed((const uint8_t *)ttf, &names[0], 1u, LNV_TEST_FONT_SYMBOL_PANOSE, &sizes[1]);
    out_made[2] = lnv_test_font_renamed((const uint8_t *)ttf, &names[1], 1u, 0u, &sizes[2]);
    for (i = 0u; i < 3u; ++i) {
        sources[i + 1u].data = out_made[i];
        sources[i + 1u].data_size = sizes[i];
    }
    return 4u;
}

/* ---- a widget of an application that scrolls (RFC-0043 section 4) ---- */

#define UI_G_ROW 24.0
#define UI_G_COLUMN 60.0

typedef struct UiGArea {
    LnvScrollContent content;
    float left, top;            /* these do not scroll */
} UiGArea;

static LnvMeasureResult ui_g_area_measure_(const LnvWidgetSelf *self, LnvConstraints c)
{
    LnvNode child = lnv_node_first_child(self->ui, self->node);
    LnvConstraints room = c;
    LnvMeasureResult r;
    room.min_width = room.min_height = 0.0f;
    for (; child.id != 0u; child = lnv_node_next_sibling(self->ui, child)) (void)lnv_widget_measure_child(self, child, room);
    r.size = lnv_vec2(c.min_width, c.min_height);
    r.baseline = NAN;
    return r;
}

/* The children stand in the first column, one in each row from the one in the middle of the content on. */
static void ui_g_area_arrange_(const LnvWidgetSelf *self, LnvRect box)
{
    const UiGArea *a = *(UiGArea *const *)self->state;
    LnvScrollContent c = a != NULL ? a->content : lnv_scroll_content_default();
    LnvScrollState s = lnv_scroll_state_init();
    LnvNode child = lnv_node_first_child(self->ui, self->node);
    double row = floor(c.height * 0.5 / UI_G_ROW);
    if (a != NULL) c.area = lnv_rect(box.x + a->left, box.y + a->top, box.w - a->left, box.h - a->top);
    LNV_CHECK_OK(lnv_scroll_area_set_content(self->ui, self->node, &c, NULL));
    LNV_CHECK_OK(lnv_scroll_area_state(self->ui, self->node, &s));
    for (; child.id != 0u; child = lnv_node_next_sibling(self->ui, child), row += 1.0) {
        lnv_widget_arrange_child(self, child, lnv_rect(s.view.x + (float)(6.0 - s.x), s.view.y + (float)(row * UI_G_ROW - s.y),
                                                       100.0f, (float)UI_G_ROW));
    }
}

static void ui_g_area_draw_(const LnvWidgetSelf *self, LnvCanvas *canvas, LnvRect bounds)
{
    const UiGArea *a = *(UiGArea *const *)self->state;
    LnvScrollState s = lnv_scroll_state_init();
    const LnvPaint fixed = lnv_paint_solid(lnv_color8(59u, 130u, 246u, 110u));
    double at;
    (void)bounds;
    LNV_CHECK_OK(lnv_scroll_area_state(self->ui, self->node, &s));
    if (a == NULL) return;
    lnv_canvas_push_clip_rect(canvas, s.view);
    for (at = floor(s.y / UI_G_ROW); at * UI_G_ROW - s.y < (double)s.view.h; at += 1.0) {
        for (double x = floor(s.x / UI_G_COLUMN); x * UI_G_COLUMN - s.x < (double)s.view.w; x += 1.0) {
            const double odd = fabs(fmod(at + x, 2.0));
            const LnvPaint p = lnv_paint_solid(odd > 0.5 ? lnv_color8(236u, 72u, 153u, 60u) : lnv_color8(20u, 184u, 166u, 90u));
            if (at < 0.0 || x < 0.0 || x * UI_G_COLUMN >= a->content.width) continue;
            lnv_canvas_fill_rect(canvas, lnv_rect(s.view.x + (float)(x * UI_G_COLUMN - s.x), s.view.y + (float)(at * UI_G_ROW - s.y),
                                                  (float)UI_G_COLUMN - 2.0f, (float)UI_G_ROW - 2.0f), &p);
        }
    }
    lnv_canvas_pop(canvas);
    /* A head for each column, and one for each row, which go along in one direction only. */
    if (a->left > 0.0f) {
        lnv_canvas_push_clip_rect(canvas, lnv_rect(s.view.x, s.view.y - a->top, s.view.w, a->top));
        for (at = floor(s.x / UI_G_COLUMN); at * UI_G_COLUMN - s.x < (double)s.view.w; at += 1.0) {
            lnv_canvas_fill_rect(canvas, lnv_rect(s.view.x + (float)(at * UI_G_COLUMN - s.x), s.view.y - a->top, (float)UI_G_COLUMN - 2.0f,
                                                  a->top - 2.0f), &fixed);
        }
        lnv_canvas_pop(canvas);
        lnv_canvas_push_clip_rect(canvas, lnv_rect(s.view.x - a->left, s.view.y, a->left, s.view.h));
        for (at = floor(s.y / UI_G_ROW); at * UI_G_ROW - s.y < (double)s.view.h; at += 1.0) {
            lnv_canvas_fill_rect(canvas, lnv_rect(s.view.x - a->left, s.view.y + (float)(at * UI_G_ROW - s.y), a->left - 2.0f,
                                                  (float)UI_G_ROW - 2.0f), &fixed);
        }
        lnv_canvas_pop(canvas);
    }
}

/* One with heads and bars that have room of their own, in the middle of a content that is 1e12 DIP high; one whose content goes on
 * below something that floats over it, with bars over the content. */
static void ui_g_area_content_(LnvUi *ui, LnvNode page, UiGArea areas[2], LnvNode out_nodes[2])
{
    static const char *const names[] = {"Alpha", "Beta", "Gamma", "Delta", "Epsilon"};
    static LnvWidgetCallbacks cb;
    LnvWidgetClassDesc d = lnv_widget_class_desc_default();
    LnvWidgetClassId id = 0u;
    LnvValue v;
    uint32_t i, k;
    LNV_REQUIRE(lnv_ui_register_widget_scroll_area(ui) == LNV_OK);
    cb = lnv_widget_callbacks_init();
    cb.measure = ui_g_area_measure_;
    cb.arrange = ui_g_area_arrange_;
    cb.draw = ui_g_area_draw_;
    d.name = "GoldenArea";
    d.base = "ScrollArea";
    d.content = LNV_CONTENT_MULTIPLE;
    d.callbacks = &cb;
    d.state_size = sizeof(UiGArea *);
    d.state_align = LNV_ALIGNOF(UiGArea *);
    LNV_REQUIRE(lnv_ui_register_widget(ui, &d, &id) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_string(ui, lnv_ui_root(ui), LNV_PROP_FONT_FAMILY, "IBM Plex Sans"));
    for (i = 0u; i < 2u; ++i) {
        LnvNode n;
        void *state = NULL;
        LNV_REQUIRE(lnv_node_create(ui, id, &n) == LNV_OK);
        out_nodes[i] = n;
        areas[i].content = lnv_scroll_content_default();
        areas[i].content.width = i == 0u ? 600.0 : 150.0;
        areas[i].content.height = i == 0u ? 1e12 : 480.0;
        areas[i].left = i == 0u ? 40.0f : 0.0f;
        areas[i].top = i == 0u ? 20.0f : 0.0f;
        LNV_REQUIRE(lnv_node_widget_state(ui, n, id, &state) == LNV_OK && state != NULL);
        *(UiGArea **)state = &areas[i];
        LNV_CHECK_OK(lnv_node_append(ui, page, n));
        LNV_CHECK_OK(lnv_node_set_length(ui, n, LNV_PROP_ABSOLUTE_LEFT, lnv_length_dp(i == 0u ? 12.0f : 220.0f)));
        LNV_CHECK_OK(lnv_node_set_length(ui, n, LNV_PROP_ABSOLUTE_TOP, lnv_length_dp(12.0f)));
        LNV_CHECK_OK(lnv_node_set_length(ui, n, LNV_PROP_WIDTH, lnv_length_dp(i == 0u ? 196.0f : 128.0f)));
        LNV_CHECK_OK(lnv_node_set_length(ui, n, LNV_PROP_HEIGHT, lnv_length_dp(176.0f)));
        LNV_CHECK_OK(lnv_node_set_enum(ui, n, LNV_PROP_SCROLL_BAR_STYLE, i == 0u ? LNV_PROP_SCROLL_BAR_STYLE_CLASSIC
                                                                                 : LNV_PROP_SCROLL_BAR_STYLE_OVERLAY));
        memset(&v, 0, sizeof(v));
        v.type = LNV_VALUE_THICKNESS;
        v.u.thickness = i == 0u ? lnv_thickness(1.0f, 1.0f, 1.0f, 1.0f) : lnv_thickness(0.0f, 36.0f, 0.0f, 0.0f);
        LNV_CHECK_OK(lnv_node_set(ui, n, i == 0u ? LNV_PROP_BORDER_THICKNESS : LNV_PROP_CONTENT_INSETS, &v));
        for (k = 0u; k < LNV_ARRAY_COUNT(names); ++k) {
            LnvNode text;
            LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TEXT, &text) == LNV_OK);
            LNV_CHECK_OK(lnv_node_set_string(ui, text, LNV_PROP_TEXT, names[k]));
            LNV_CHECK_OK(lnv_node_append(ui, n, text));
        }
    }
}

/* Half a row and half a column out of the way; and the pointer at the bar of the other one. */
static void ui_g_area_scroll_(LnvUi *ui, const LnvNode nodes[2], int64_t time_ns)
{
    const LnvRect r = lnv_node_window_bounds(ui, nodes[1]);
    LnvEvent ev;
    LNV_CHECK_OK(lnv_scroll_area_scroll_to(ui, nodes[0], 30.0, 0.5e12 - 40.0 / 3.0, false));
    LNV_CHECK_OK(lnv_scroll_area_scroll_to(ui, nodes[1], NAN, 204.0, false));
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_POINTER_MOVE;
    ev.timestamp_ns = time_ns;
    ev.u.pointer.pointer_type = LNV_POINTER_MOUSE;
    ev.u.pointer.button = LNV_BUTTON_NONE;
    ev.u.pointer.x = r.x + r.w - 5.0f;
    ev.u.pointer.y = r.y + 150.0f;
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
}

/* Cards of a class that says by itself how it looks, in three themes at once: as it is, selected, disabled, and a class that is made
 * from it. Only the class has colors; the themes of the parts know nothing of it. */
static void ui_g_rules_content_(LnvContext *ctx, LnvUi *ui, LnvNode page)
{
    static const LnvBuiltinTheme kinds[3] = {LNV_BUILTIN_THEME_LIGHT, LNV_BUILTIN_THEME_DARK, LNV_BUILTIN_THEME_HIGH_CONTRAST};
    static const char *const texts[4] = {"as it is", "selected", "disabled", "made from it"};
    LnvStyleSetter card[6], chip[3], side, selected[2], disabled;
    LnvStyleRule card_rules[3], chip_rule, side_rule;
    LnvWidgetClassDesc d = lnv_widget_class_desc_default();
    LnvWidgetClassId side_id = 0u, card_id = 0u, chip_id = 0u;
    uint32_t i, k;

    memset(card, 0, sizeof(card));
    memset(chip, 0, sizeof(chip));
    memset(card_rules, 0, sizeof(card_rules));
    memset(&chip_rule, 0, sizeof(chip_rule));
    memset(&side, 0, sizeof(side));
    memset(selected, 0, sizeof(selected));
    memset(&disabled, 0, sizeof(disabled));
    memset(&side_rule, 0, sizeof(side_rule));
    side.property = "background";
    side.token = "color.surfaceSubtle";
    side_rule.setters = &side;
    side_rule.setter_count = 1u;
    selected[0].property = "background";
    selected[0].token = "color.list.selected";
    selected[1].property = "borderBrush";
    selected[1].token = "color.accent";
    disabled.property = "foreground";
    disabled.token = "color.textDisabled";
    card[0].property = "background";
    card[0].token = "color.surface";
    card[1].property = "borderBrush";
    card[1].token = "color.border";
    card[2].property = "borderThickness";
    card[2].value.type = LNV_VALUE_THICKNESS;
    card[2].value.u.thickness = lnv_thickness(1.0f, 1.0f, 1.0f, 1.0f);
    card[3].property = "cornerRadius";
    card[3].token = "radius.md";
    card[4].property = "padding";
    card[4].value.type = LNV_VALUE_THICKNESS;
    card[4].value.u.thickness = lnv_thickness(8.0f, 4.0f, 8.0f, 4.0f);
    card[5].property = "foreground";
    card[5].token = "color.text";
    card_rules[0].setters = card;
    card_rules[0].setter_count = 6u;
    card_rules[1].states = LNV_STATE_SELECTED;
    card_rules[1].setters = selected;
    card_rules[1].setter_count = 2u;
    card_rules[2].states = LNV_STATE_DISABLED;
    card_rules[2].setters = &disabled;
    card_rules[2].setter_count = 1u;
    chip[0].property = "background";
    chip[0].token = "color.accent";
    chip[1].property = "foreground";
    chip[1].token = "color.accentText";
    chip[2].property = "cornerRadius";
    chip[2].token = "radius.chip"; /* no theme has it */
    chip[2].value.type = LNV_VALUE_CORNER_RADII;
    chip[2].value.u.radii = lnv_corner_radii(12.0f);
    chip_rule.setters = chip;
    chip_rule.setter_count = 3u;

    d.base = "Panel";
    d.content = LNV_CONTENT_SINGLE;
    d.name = "GoldenSide";
    d.default_rules = &side_rule;
    d.default_rule_count = 1u;
    LNV_REQUIRE(lnv_ui_register_widget(ui, &d, &side_id) == LNV_OK);
    d.name = "GoldenCard";
    d.default_rules = card_rules;
    d.default_rule_count = 3u;
    LNV_REQUIRE(lnv_ui_register_widget(ui, &d, &card_id) == LNV_OK);
    d.name = "GoldenChip";
    d.base = "GoldenCard";
    d.default_rules = &chip_rule;
    d.default_rule_count = 1u;
    LNV_REQUIRE(lnv_ui_register_widget(ui, &d, &chip_id) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_string(ui, lnv_ui_root(ui), LNV_PROP_FONT_FAMILY, "IBM Plex Sans"));
    for (i = 0u; i < 3u; ++i) {
        LnvTheme *own = NULL;
        LnvNode part, all;
        LNV_REQUIRE(lnv_node_create(ui, side_id, &part) == LNV_OK);
        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_ABSOLUTE, &all) == LNV_OK);
        LNV_REQUIRE(lnv_theme_create_builtin(ctx, kinds[i], NULL, &own) == LNV_OK);
        if (i > 0u) LNV_CHECK_OK(lnv_node_set_theme(ui, part, own)); /* the first has that of the window */
        lnv_theme_release(own);
        LNV_CHECK_OK(lnv_node_set_length(ui, part, LNV_PROP_ABSOLUTE_LEFT, lnv_length_dp(140.0f * (float)i)));
        LNV_CHECK_OK(lnv_node_set_length(ui, part, LNV_PROP_ABSOLUTE_TOP, lnv_length_dp(0.0f)));
        LNV_CHECK_OK(lnv_node_set_length(ui, part, LNV_PROP_WIDTH, lnv_length_dp(140.0f)));
        LNV_CHECK_OK(lnv_node_set_length(ui, part, LNV_PROP_HEIGHT, lnv_length_dp(180.0f)));
        LNV_CHECK_OK(lnv_node_append(ui, part, all));
        LNV_CHECK_OK(lnv_node_append(ui, page, part));
        for (k = 0u; k < 4u; ++k) {
            LnvNode n, text;
            LNV_REQUIRE(lnv_node_create(ui, k < 3u ? card_id : chip_id, &n) == LNV_OK);
            LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TEXT, &text) == LNV_OK);
            LNV_CHECK_OK(lnv_node_set_string(ui, text, LNV_PROP_TEXT, texts[k]));
            LNV_CHECK_OK(lnv_node_set_length(ui, n, LNV_PROP_ABSOLUTE_LEFT, lnv_length_dp(12.0f)));
            LNV_CHECK_OK(lnv_node_set_length(ui, n, LNV_PROP_ABSOLUTE_TOP, lnv_length_dp(12.0f + 40.0f * (float)k)));
            LNV_CHECK_OK(lnv_node_set_length(ui, n, LNV_PROP_WIDTH, lnv_length_dp(116.0f)));
            LNV_CHECK_OK(lnv_node_set_length(ui, n, LNV_PROP_HEIGHT, lnv_length_dp(32.0f)));
            if (k == 1u) LNV_CHECK_OK(lnv_node_set_state(ui, n, LNV_STATE_SELECTED, true));
            if (k == 2u) LNV_CHECK_OK(lnv_node_set_bool(ui, n, LNV_PROP_ENABLED, false));
            LNV_CHECK_OK(lnv_node_append(ui, n, text));
            LNV_CHECK_OK(lnv_node_append(ui, all, n));
        }
    }
}

static void ui_g_text_ojd_content_(LnvUi *ui, LnvNode page)
{
    LnvNode col = {0u}, row = {0u}, t = {0u};
    LnvValue pv;
    uint32_t i;

    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COLUMN, &col) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(ui, col, LNV_PROP_WIDTH, lnv_length_dp(520.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, col, LNV_PROP_HEIGHT, lnv_length_dp(360.0f)));
    pv.type = LNV_VALUE_THICKNESS;
    pv.u.thickness = lnv_thickness_all(14.0f);
    LNV_CHECK_OK(lnv_node_set(ui, col, LNV_PROP_PADDING, &pv));
    LNV_CHECK_OK(lnv_node_set_float(ui, col, LNV_PROP_GAP, 8.0f));
    LNV_CHECK_OK(lnv_node_set_string(ui, col, LNV_PROP_FONT_FAMILY, "IBM Plex Sans"));
    LNV_REQUIRE(lnv_node_append(ui, page, col) == LNV_OK);

    /* 1. Three ellipsis modes: End, Start, Middle. */
    {
        static const struct { const char *lbl; LnvTextOverflow ov; } ovs[3] = {
            {"End:", LNV_TEXT_OVERFLOW_ELLIPSIS},
            {"Start:", LNV_TEXT_OVERFLOW_ELLIPSIS_START},
            {"Middle:", LNV_TEXT_OVERFLOW_ELLIPSIS_MIDDLE},
        };
        for (i = 0u; i < 3u; ++i) {
            LnvNode lbl = {0u};
            LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_ROW, &row) == LNV_OK);
            LNV_CHECK_OK(lnv_node_set_float(ui, row, LNV_PROP_GAP, 8.0f));
            LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TEXT, &lbl) == LNV_OK);
            LNV_CHECK_OK(lnv_node_set_string(ui, lbl, LNV_PROP_TEXT, ovs[i].lbl));
            LNV_CHECK_OK(lnv_node_set_float(ui, lbl, LNV_PROP_FONT_SIZE, 12.0f));
            LNV_CHECK_OK(lnv_node_set_length(ui, lbl, LNV_PROP_WIDTH, lnv_length_dp(52.0f)));
            LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TEXT, &t) == LNV_OK);
            LNV_CHECK_OK(lnv_node_set_string(ui, t, LNV_PROP_TEXT,
                "/users/design/projects/lunivect/docs/rfc/0045-text-overflow-justify-decorations.md"));
            LNV_CHECK_OK(lnv_node_set_float(ui, t, LNV_PROP_FONT_SIZE, 13.0f));
            LNV_CHECK_OK(lnv_node_set_length(ui, t, LNV_PROP_WIDTH, lnv_length_dp(280.0f)));
            LNV_CHECK_OK(lnv_node_set_enum(ui, t, LNV_PROP_TEXT_WRAP, LNV_TEXT_WRAP_NONE));
            LNV_CHECK_OK(lnv_node_set_enum(ui, t, LNV_PROP_TEXT_OVERFLOW, ovs[i].ov));
            LNV_REQUIRE(lnv_node_append(ui, row, lbl) == LNV_OK);
            LNV_REQUIRE(lnv_node_append(ui, row, t) == LNV_OK);
            LNV_REQUIRE(lnv_node_append(ui, col, row) == LNV_OK);
        }
    }

    /* 2. Justified paragraph (soft-wrapped lines flush to 460 DIP, last line at start). */
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TEXT, &t) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_string(ui, t, LNV_PROP_TEXT,
        "Justified typography aligns soft-wrapped lines cleanly to both left and right edges while keeping the final line of each paragraph aligned at start."));
    LNV_CHECK_OK(lnv_node_set_float(ui, t, LNV_PROP_FONT_SIZE, 13.0f));
    LNV_CHECK_OK(lnv_node_set_length(ui, t, LNV_PROP_WIDTH, lnv_length_dp(460.0f)));
    LNV_CHECK_OK(lnv_node_set_enum(ui, t, LNV_PROP_TEXT_ALIGN, LNV_TEXT_ALIGN_JUSTIFY));
    LNV_REQUIRE(lnv_node_append(ui, col, t) == LNV_OK);

    /* 3. All 6 decoration styles across underline, strikethrough, and overline. */
    {
        static const struct { const char *txt; uint32_t dec; LnvTextDecorationStyle st; LnvColor8 col; } decs[6] = {
            {"Solid",  LNV_TEXT_UNDERLINE, LNV_TEXT_DECORATION_SOLID,  {30u, 41u, 59u, 255u}},
            {"Dotted", LNV_TEXT_UNDERLINE, LNV_TEXT_DECORATION_DOTTED, {37u, 99u, 235u, 255u}},
            {"Thick",  LNV_TEXT_UNDERLINE, LNV_TEXT_DECORATION_THICK,  {15u, 118u, 110u, 255u}},
            {"Wavy",   LNV_TEXT_UNDERLINE, LNV_TEXT_DECORATION_WAVY,   {220u, 38u, 38u, 255u}},
            {"Dashed", LNV_TEXT_UNDERLINE, LNV_TEXT_DECORATION_DASHED, {147u, 51u, 234u, 255u}},
            {"Double", LNV_TEXT_UNDERLINE, LNV_TEXT_DECORATION_DOUBLE, {22u, 163u, 74u, 255u}},
        };
        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_ROW, &row) == LNV_OK);
        LNV_CHECK_OK(lnv_node_set_float(ui, row, LNV_PROP_GAP, 14.0f));
        for (i = 0u; i < 6u; ++i) {
            LnvValue vf = lnv_value_flags(decs[i].dec);
            LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TEXT, &t) == LNV_OK);
            LNV_CHECK_OK(lnv_node_set_string(ui, t, LNV_PROP_TEXT, decs[i].txt));
            LNV_CHECK_OK(lnv_node_set_float(ui, t, LNV_PROP_FONT_SIZE, 15.0f));
            LNV_CHECK_OK(lnv_node_set(ui, t, LNV_PROP_TEXT_DECORATION, &vf));
            LNV_CHECK_OK(lnv_node_set_enum(ui, t, LNV_PROP_TEXT_DECORATION_STYLE, decs[i].st));
            LNV_CHECK_OK(lnv_node_set_color(ui, t, LNV_PROP_TEXT_DECORATION_COLOR, decs[i].col));
            LNV_REQUIRE(lnv_node_append(ui, row, t) == LNV_OK);
        }
        LNV_REQUIRE(lnv_node_append(ui, col, row) == LNV_OK);

        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_ROW, &row) == LNV_OK);
        LNV_CHECK_OK(lnv_node_set_float(ui, row, LNV_PROP_GAP, 16.0f));
        {
            static const struct { const char *txt; uint32_t dec; LnvTextDecorationStyle st; LnvColor8 col; } pos3[3] = {
                {"Strikethrough", LNV_TEXT_STRIKETHROUGH, LNV_TEXT_DECORATION_SOLID, {180u, 83u, 9u, 255u}},
                {"Overline",      LNV_TEXT_OVERLINE,      LNV_TEXT_DECORATION_SOLID, {37u, 99u, 235u, 255u}},
                {"Over+Under",    LNV_TEXT_OVERLINE | LNV_TEXT_UNDERLINE, LNV_TEXT_DECORATION_DOUBLE, {220u, 38u, 38u, 255u}},
            };
            for (i = 0u; i < 3u; ++i) {
                LnvValue vf = lnv_value_flags(pos3[i].dec);
                LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TEXT, &t) == LNV_OK);
                LNV_CHECK_OK(lnv_node_set_string(ui, t, LNV_PROP_TEXT, pos3[i].txt));
                LNV_CHECK_OK(lnv_node_set_float(ui, t, LNV_PROP_FONT_SIZE, 15.0f));
                LNV_CHECK_OK(lnv_node_set(ui, t, LNV_PROP_TEXT_DECORATION, &vf));
                LNV_CHECK_OK(lnv_node_set_enum(ui, t, LNV_PROP_TEXT_DECORATION_STYLE, pos3[i].st));
                LNV_CHECK_OK(lnv_node_set_color(ui, t, LNV_PROP_TEXT_DECORATION_COLOR, pos3[i].col));
                LNV_REQUIRE(lnv_node_append(ui, row, t) == LNV_OK);
            }
        }
        LNV_REQUIRE(lnv_node_append(ui, col, row) == LNV_OK);
    }

    /* 4. Selectable Text with active selection highlight. */
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TEXT, &t) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_string(ui, t, LNV_PROP_TEXT, "Selectable Text highlights the chosen span cleanly."));
    LNV_CHECK_OK(lnv_node_set_float(ui, t, LNV_PROP_FONT_SIZE, 14.0f));
    LNV_CHECK_OK(lnv_node_set_bool(ui, t, LNV_PROP_SELECTABLE, true));
    LNV_CHECK_OK(lnv_ui_text_set_selection(ui, t, (LnvTextRange){11u, 37u}));
    LNV_REQUIRE(lnv_node_append(ui, col, t) == LNV_OK);
}

/* EffectText (RFC-0048 §3): a gradient, outlines, the four ways to appear half done, and a line that runs. */
static LnvNode ui_g_effect_text_(LnvUi *ui, LnvNode col, const char *text, float size, uint32_t mode, float reveal)
{
    LnvNode t = {0u};
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_EFFECT_TEXT, &t));
    LNV_CHECK_OK(lnv_node_set_string(ui, t, LNV_PROP_TEXT, text));
    LNV_CHECK_OK(lnv_node_set_float(ui, t, LNV_PROP_FONT_SIZE, size));
    LNV_CHECK_OK(lnv_node_set_enum(ui, t, LNV_PROP_TEXT_REVEAL_MODE, mode));
    LNV_CHECK_OK(lnv_node_set_float(ui, t, LNV_PROP_TEXT_REVEAL, reveal));
    LNV_CHECK_OK(lnv_node_append(ui, col, t));
    return t;
}

static void ui_g_text_effects_content_(LnvUi *ui, LnvNode page)
{
    static const LnvGradientStop warm[3] = {{0.0f, {251u, 191u, 36u, 255u}}, {0.5f, {244u, 63u, 94u, 255u}}, {1.0f, {96u, 165u, 250u, 255u}}};
    static const LnvGradientStop sky[2] = {{0.0f, {14u, 165u, 233u, 255u}}, {1.0f, {253u, 224u, 71u, 255u}}};
    LnvPaint paint = lnv_paint_solid(lnv_color8(0u, 0u, 0u, 255u));
    LnvNode col = {0u}, box = {0u}, t;
    LnvValue v;
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COLUMN, &col) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, page, col) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_float(ui, col, LNV_PROP_GAP, 10.0f));
    v = lnv_value_thickness(lnv_thickness(16.0f, 12.0f, 16.0f, 12.0f));
    LNV_CHECK_OK(lnv_node_set(ui, col, LNV_PROP_PADDING, &v));
    LNV_CHECK_OK(lnv_node_set_length(ui, col, LNV_PROP_WIDTH, lnv_length_dp(432.0f)));

    t = ui_g_effect_text_(ui, col, "Gradient title", 40.0f, LNV_PROP_TEXT_REVEAL_MODE_TYPE, 1.0f);
    paint.kind = LNV_PAINT_LINEAR_GRADIENT;
    paint.p1 = lnv_vec2(280.0f, 0.0f);
    paint.stops = warm;
    paint.stop_count = 3u;
    v = lnv_value_brush(paint);
    LNV_CHECK_OK(lnv_node_set(ui, t, LNV_PROP_TEXT_PAINT, &v));

    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_ROW, &box) == LNV_OK);
    paint.p1 = lnv_vec2(400.0f, 0.0f);
    paint.stops = sky;
    paint.stop_count = 2u;
    v = lnv_value_brush(paint);
    LNV_CHECK_OK(lnv_node_set(ui, box, LNV_PROP_BACKGROUND, &v));
    v = lnv_value_thickness(lnv_thickness(12.0f, 8.0f, 12.0f, 8.0f));
    LNV_CHECK_OK(lnv_node_set(ui, box, LNV_PROP_PADDING, &v));
    LNV_REQUIRE(lnv_node_append(ui, col, box) == LNV_OK);
    t = ui_g_effect_text_(ui, box, "Subtitles over anything", 26.0f, LNV_PROP_TEXT_REVEAL_MODE_TYPE, 1.0f);
    LNV_CHECK_OK(lnv_node_set_color(ui, t, LNV_PROP_FOREGROUND, lnv_color8(255u, 255u, 255u, 255u)));
    LNV_CHECK_OK(lnv_node_set_float(ui, t, LNV_PROP_TEXT_OUTLINE_WIDTH, 2.5f));

    t = ui_g_effect_text_(ui, col, "Typed as far as this", 18.0f, LNV_PROP_TEXT_REVEAL_MODE_TYPE, 0.7f);
    LNV_CHECK_OK(lnv_node_set_color(ui, t, LNV_PROP_TEXT_REST_COLOR, lnv_color8(128u, 128u, 128u, 90u)));
    t = ui_g_effect_text_(ui, col, "Letters fade in", 18.0f, LNV_PROP_TEXT_REVEAL_MODE_FADE, 0.6f);
    v = lnv_value_flags(LNV_TEXT_UNDERLINE);
    LNV_CHECK_OK(lnv_node_set(ui, t, LNV_PROP_TEXT_DECORATION, &v));
    LNV_CHECK_OK(lnv_node_set_enum(ui, t, LNV_PROP_TEXT_DECORATION_STYLE, LNV_TEXT_DECORATION_WAVY));
    (void)ui_g_effect_text_(ui, col, "Letters rise one by one", 22.0f, LNV_PROP_TEXT_REVEAL_MODE_RISE, 0.55f);

    /* Two centred lines, the second one half sung. */
    t = ui_g_effect_text_(ui, col, "Sing the first line\nand then the second", 22.0f, LNV_PROP_TEXT_REVEAL_MODE_WIPE, 0.72f);
    LNV_CHECK_OK(lnv_node_set_length(ui, t, LNV_PROP_WIDTH, lnv_length_dp(400.0f)));
    LNV_CHECK_OK(lnv_node_set_enum(ui, t, LNV_PROP_TEXT_ALIGN, LNV_TEXT_ALIGN_CENTER));
    LNV_CHECK_OK(lnv_node_set_color(ui, t, LNV_PROP_FOREGROUND, lnv_color8(250u, 204u, 21u, 255u)));
    LNV_CHECK_OK(lnv_node_set_color(ui, t, LNV_PROP_TEXT_REST_COLOR, lnv_color8(226u, 232u, 240u, 255u)));
    LNV_CHECK_OK(lnv_node_set_float(ui, t, LNV_PROP_TEXT_OUTLINE_WIDTH, 1.5f));
    LNV_CHECK_OK(lnv_node_set_color(ui, t, LNV_PROP_TEXT_OUTLINE_COLOR, lnv_color8(30u, 64u, 175u, 255u)));

    t = ui_g_effect_text_(ui, col, "A title that is much too long for the place it has got", 16.0f, LNV_PROP_TEXT_REVEAL_MODE_TYPE, 1.0f);
    LNV_CHECK_OK(lnv_node_set_length(ui, t, LNV_PROP_WIDTH, lnv_length_dp(220.0f)));
    LNV_CHECK_OK(lnv_node_set_enum(ui, t, LNV_PROP_TEXT_WRAP, LNV_TEXT_WRAP_NONE));
    LNV_CHECK_OK(lnv_node_set_bool(ui, t, LNV_PROP_MARQUEE, true));
}

/* Pictures that move, stopped at the second frame, which changes only a part of the first one. */
typedef struct UiGMoving {
    uint8_t px[24u * 16u * 4u];
    uint32_t frame;
} UiGMoving;

static LnvResult ui_g_moving_next_(void *user, bool restart, LnvUiFrame *out)
{
    UiGMoving *m = (UiGMoving *)user;
    uint32_t x, y;
    if (restart) m->frame = 0u;
    if (m->frame > 1u) return LNV_ERR_NOT_FOUND;
    memset(out, 0, sizeof(*out));
    out->pixels = m->px;
    out->row_pitch = 24u * 4u;
    out->dirty_x = m->frame == 0u ? 0u : 6u;
    out->dirty_y = m->frame == 0u ? 0u : 4u;
    out->dirty_width = m->frame == 0u ? 24u : 12u;
    out->dirty_height = m->frame == 0u ? 16u : 8u;
    out->duration_ns = (m->frame == 0u ? 100LL : 60000LL) * LNV_NS_PER_MS;
    for (y = out->dirty_y; y < out->dirty_y + out->dirty_height; ++y) {
        for (x = out->dirty_x; x < out->dirty_x + out->dirty_width; ++x) {
            uint8_t *q = m->px + (y * 24u + x) * 4u;
            q[0] = m->frame == 0u ? (uint8_t)(20u + x * 4u) : 244u;
            q[1] = m->frame == 0u ? (uint8_t)(90u + y * 8u) : (uint8_t)(40u + (x - 6u) * 14u);
            q[2] = m->frame == 0u ? 200u : 60u;
            q[3] = m->frame == 0u || (x + y) % 2u == 0u ? 255u : 110u;
        }
    }
    m->frame++;
    return LNV_OK;
}

static void ui_g_moving_content_(LnvUi *ui, LnvNode page, UiGMoving m[3])
{
    static const uint32_t fits[3] = {LNV_PROP_FIT_CONTAIN, LNV_PROP_FIT_COVER, LNV_PROP_FIT_FILL};
    LnvNode row = {0u};
    LnvValue v = lnv_value_thickness(lnv_thickness_all(12.0f));
    uint32_t i;
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_ROW, &row) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set(ui, row, LNV_PROP_PADDING, &v));
    LNV_CHECK_OK(lnv_node_set_float(ui, row, LNV_PROP_GAP, 12.0f));
    LNV_REQUIRE(lnv_node_append(ui, page, row) == LNV_OK);
    for (i = 0u; i < 3u; ++i) {
        LnvNode n = {0u};
        LnvUiFrames f;
        memset(&f, 0, sizeof(f));
        f.size = (uint32_t)sizeof(f);
        f.user = &m[i];
        f.width = 24u;
        f.height = 16u;
        f.next = ui_g_moving_next_;
        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_ANIMATED_IMAGE, &n) == LNV_OK);
        LNV_CHECK_OK(lnv_node_set_length(ui, n, LNV_PROP_WIDTH, lnv_length_dp(96.0f)));
        LNV_CHECK_OK(lnv_node_set_length(ui, n, LNV_PROP_HEIGHT, lnv_length_dp(80.0f)));
        LNV_CHECK_OK(lnv_node_set_enum(ui, n, LNV_PROP_FIT, fits[i]));
        if (i == 2u) {
            v = lnv_value_color(lnv_color8(255u, 200u, 120u, 200u));
            LNV_CHECK_OK(lnv_node_set(ui, n, LNV_PROP_TINT, &v));
        }
        LNV_CHECK_OK(lnv_node_append(ui, row, n));
        LNV_CHECK_OK(lnv_animated_image_set_frames(ui, n, &f));
    }
}

/* Two groups in a view that is scrolled until the second header pushes the first one out. */
static void ui_g_sticky_content_(LnvUi *ui, LnvNode page, LnvNode *out_view)
{
    static const char *const texts[2][5] = {{"Network", "Wi-Fi", "Bluetooth", "Proxy", "VPN"}, {"Display", "Brightness", "Night light", "Scale", "Refresh rate"}};
    LnvNode view = {0u}, all = {0u};
    uint32_t g, i;
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_SCROLL_VIEW, &view) == LNV_OK);
    *out_view = view;
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COLUMN, &all) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(ui, view, LNV_PROP_WIDTH, lnv_length_dp(220.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, view, LNV_PROP_HEIGHT, lnv_length_dp(150.0f)));
    LNV_REQUIRE(lnv_node_append(ui, page, view) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, view, all) == LNV_OK);
    for (g = 0u; g < 2u; ++g) {
        LnvNode group = {0u};
        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COLUMN, &group) == LNV_OK);
        LNV_REQUIRE(lnv_node_append(ui, all, group) == LNV_OK);
        for (i = 0u; i < 5u; ++i) {
            LnvNode row = {0u}, t = {0u};
            LnvValue v = lnv_value_thickness(lnv_thickness(10.0f, 5.0f, 10.0f, 5.0f));
            LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PANEL, &row) == LNV_OK);
            LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TEXT, &t) == LNV_OK);
            LNV_CHECK_OK(lnv_node_set(ui, row, LNV_PROP_PADDING, &v));
            v = lnv_value_brush(lnv_paint_solid(i == 0u ? lnv_color8(37u, 99u, 235u, 255u) : lnv_color8(248u, 250u, 252u, 255u)));
            LNV_CHECK_OK(lnv_node_set(ui, row, LNV_PROP_BACKGROUND, &v));
            v = lnv_value_color(i == 0u ? lnv_color8(255u, 255u, 255u, 255u) : lnv_color8(30u, 41u, 59u, 255u));
            LNV_CHECK_OK(lnv_node_set(ui, t, LNV_PROP_FOREGROUND, &v));
            LNV_CHECK_OK(lnv_node_set_length(ui, row, LNV_PROP_HEIGHT, lnv_length_dp(30.0f)));
            LNV_CHECK_OK(lnv_node_set_string(ui, t, LNV_PROP_TEXT, texts[g][i]));
            if (i == 0u) LNV_CHECK_OK(lnv_node_set_enum(ui, row, LNV_PROP_STICKY, LNV_PROP_STICKY_TOP));
            LNV_REQUIRE(lnv_node_append(ui, row, t) == LNV_OK);
            LNV_REQUIRE(lnv_node_append(ui, group, row) == LNV_OK);
        }
    }
}

/* Particles (RFC-0051 §5): the 4 presets (confetti, snow, sparks, dust) plus dot-formed text. */
static void ui_g_particles_card_(LnvContext *ctx, LnvUi *ui, LnvNode page, float x, float y, float w, float h,
                                 const char *label, LnvParticles *pool)
{
    LnvNode card = {0u}, pv = {0u}, lbl = {0u};
    LnvValue bg = lnv_value_brush(lnv_paint_solid(lnv_color8(22u, 26u, 38u, 255u)));
    LnvValue bd = lnv_value_brush(lnv_paint_solid(lnv_color8(52u, 60u, 82u, 255u)));
    LnvValue th = lnv_value_thickness(lnv_thickness(1.0f, 1.0f, 1.0f, 1.0f));
    LnvValue cr;
    LNV_UNUSED(ctx);
    memset(&cr, 0, sizeof(cr));
    cr.type = LNV_VALUE_CORNER_RADII;
    cr.u.radii = lnv_corner_radii(8.0f);

    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_STACK, &card) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(ui, card, LNV_PROP_ABSOLUTE_LEFT, lnv_length_dp(x)));
    LNV_CHECK_OK(lnv_node_set_length(ui, card, LNV_PROP_ABSOLUTE_TOP, lnv_length_dp(y)));
    LNV_CHECK_OK(lnv_node_set_length(ui, card, LNV_PROP_WIDTH, lnv_length_dp(w)));
    LNV_CHECK_OK(lnv_node_set_length(ui, card, LNV_PROP_HEIGHT, lnv_length_dp(h)));
    LNV_CHECK_OK(lnv_node_set(ui, card, LNV_PROP_BACKGROUND, &bg));
    LNV_CHECK_OK(lnv_node_set(ui, card, LNV_PROP_BORDER_BRUSH, &bd));
    LNV_CHECK_OK(lnv_node_set(ui, card, LNV_PROP_BORDER_THICKNESS, &th));
    LNV_CHECK_OK(lnv_node_set(ui, card, LNV_PROP_CORNER_RADIUS, &cr));
    LNV_CHECK_OK(lnv_node_set_bool(ui, card, LNV_PROP_CLIP, true));
    LNV_REQUIRE(lnv_node_append(ui, page, card) == LNV_OK);

    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PARTICLE_VIEW, &pv) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(ui, pv, LNV_PROP_WIDTH, lnv_length_dp(w)));
    LNV_CHECK_OK(lnv_node_set_length(ui, pv, LNV_PROP_HEIGHT, lnv_length_dp(h)));
    LNV_CHECK_OK(lnv_node_set_bool(ui, pv, LNV_PROP_PLAYING, false));
    LNV_CHECK_OK(lnv_particle_view_set(ui, pv, pool, true));
    LNV_REQUIRE(lnv_node_append(ui, card, pv) == LNV_OK);

    if (label != NULL) {
        LnvValue pad = lnv_value_thickness(lnv_thickness(10.0f, 6.0f, 0.0f, 0.0f));
        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TEXT, &lbl) == LNV_OK);
        LNV_CHECK_OK(lnv_node_set_string(ui, lbl, LNV_PROP_TEXT, label));
        LNV_CHECK_OK(lnv_node_set_float(ui, lbl, LNV_PROP_FONT_SIZE, 12.0f));
        LNV_CHECK_OK(lnv_node_set_color(ui, lbl, LNV_PROP_FOREGROUND, lnv_color8(180u, 192u, 215u, 220u)));
        LNV_CHECK_OK(lnv_node_set(ui, lbl, LNV_PROP_MARGIN, &pad));
        LNV_REQUIRE(lnv_node_append(ui, card, lbl) == LNV_OK);
    }
}

static void ui_g_particles_content_(LnvContext *ctx, LnvUi *ui, LnvTextEngine *te, LnvFontCollection *fc, LnvNode page)
{
    LnvValue root_bg = lnv_value_brush(lnv_paint_solid(lnv_color8(14u, 17u, 26u, 255u)));
    LnvParticleStyle ps;
    LnvParticles *pool = NULL;
    const int64_t sec = 1000LL * LNV_NS_PER_MS;

    LNV_CHECK_OK(lnv_node_set(ui, lnv_ui_root(ui), LNV_PROP_BACKGROUND, &root_bg));

    /* 1. Confetti */
    ps = lnv_particle_style_confetti();
    LNV_REQUIRE(lnv_particles_create(ctx, 256u, 101u, &ps, &pool) == LNV_OK);
    lnv_particles_burst(pool, lnv_vec2(130.0f, 95.0f), 90u);
    lnv_particles_advance(pool, sec / 2);
    ui_g_particles_card_(ctx, ui, page, 16.0f, 16.0f, 256.0f, 110.0f, "Confetti", pool);

    /* 2. Snow */
    ps = lnv_particle_style_snow();
    ps.area = lnv_rect(0.0f, 0.0f, 256.0f, 4.0f);
    LNV_REQUIRE(lnv_particles_create(ctx, 512u, 102u, &ps, &pool) == LNV_OK);
    lnv_particles_advance(pool, 6LL * sec);
    ui_g_particles_card_(ctx, ui, page, 288.0f, 16.0f, 256.0f, 110.0f, "Snow", pool);

    /* 3. Sparks */
    ps = lnv_particle_style_sparks();
    LNV_REQUIRE(lnv_particles_create(ctx, 256u, 103u, &ps, &pool) == LNV_OK);
    lnv_particles_burst(pool, lnv_vec2(130.0f, 92.0f), 85u);
    lnv_particles_advance(pool, 240LL * LNV_NS_PER_MS);
    ui_g_particles_card_(ctx, ui, page, 16.0f, 138.0f, 256.0f, 110.0f, "Sparks", pool);

    /* 4. Dust */
    ps = lnv_particle_style_dust();
    ps.area = lnv_rect(8.0f, 8.0f, 240.0f, 94.0f);
    ps.rate = 32.0f;
    ps.size_min = 3.0f;
    ps.size_max = 7.0f;
    ps.colors[0] = lnv_color8(255u, 238u, 195u, 190u);
    ps.colors[1] = lnv_color8(190u, 220u, 255u, 165u);
    LNV_REQUIRE(lnv_particles_create(ctx, 512u, 104u, &ps, &pool) == LNV_OK);
    lnv_particles_advance(pool, 6LL * sec);
    ui_g_particles_card_(ctx, ui, page, 288.0f, 138.0f, 256.0f, 110.0f, "Dust", pool);

    /* 5. Dot-formed text via lnv_particle_homes_from_text */
    {
        LnvTextStyle ts[2];
        LnvTextStyleRun sp[2];
        LnvTextLayoutDesc ld = lnv_text_layout_desc_default();
        LnvTextLayout *ly = NULL;
        LnvParticleHome homes[2048];
        uint32_t hcount = 0u;
        memset(ts, 0, sizeof(ts));
        ts[0].font.family = "IBM Plex Sans";
        ts[0].size = 76.0f;
        ts[0].color = lnv_color8(56u, 189u, 248u, 255u);
        ts[1].font.family = "IBM Plex Sans";
        ts[1].size = 76.0f;
        ts[1].color = lnv_color8(250u, 204u, 21u, 255u);
        sp[0].start = 0u; sp[0].end = 4u; sp[0].style = 0u;
        sp[1].start = 4u; sp[1].end = 8u; sp[1].style = 1u;
        ld.fonts = fc;
        ld.text = "LUNIVECT";
        ld.text_len = 8u;
        ld.styles = ts;
        ld.style_count = 2u;
        ld.runs = sp;
        ld.run_count = 2u;
        LNV_REQUIRE(lnv_text_layout_create(te, &ld, &ly) == LNV_OK);
        LNV_REQUIRE(lnv_particle_homes_from_text(te, ly, lnv_vec2(72.0f, 12.0f), 3.0f, homes, 2048u, &hcount) == LNV_OK);
        lnv_text_layout_destroy(ly);

        ps = lnv_particle_style_default();
        ps.size_min = ps.size_max = 2.6f;
        ps.home_time = 0.5f;
        LNV_REQUIRE(lnv_particles_create(ctx, 2048u, 105u, &ps, &pool) == LNV_OK);
        LNV_REQUIRE(lnv_particles_set_homes(pool, homes, hcount) == LNV_OK);
        ui_g_particles_card_(ctx, ui, page, 16.0f, 260.0f, 528.0f, 104.0f, NULL, pool);
    }
}

/* A card with a cover, a title and a button. */
static LnvNode ui_g_tilt_card_(LnvUi *ui, LnvNode parent, const char *title, LnvColor8 from, LnvColor8 to)
{
    LnvNode card = {0u}, text = {0u}, button = {0u};
    LnvGradientStop stops[2];
    LnvPaint p = lnv_paint_solid(from);
    LnvUiShadow shadow;
    LnvValue v;
    memset(&shadow, 0, sizeof(shadow));
    shadow.offset = lnv_vec2(0.0f, 6.0f);
    shadow.blur = 14.0f;
    shadow.color = lnv_color8(20u, 24u, 60u, 110u);
    stops[0].offset = 0.0f;
    stops[0].color = from;
    stops[1].offset = 1.0f;
    stops[1].color = to;
    p.kind = LNV_PAINT_LINEAR_GRADIENT;
    p.p0 = lnv_vec2(0.0f, 0.0f);
    p.p1 = lnv_vec2(120.0f, 150.0f);
    p.stops = stops;
    p.stop_count = 2u;
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_ABSOLUTE, &card));
    LNV_CHECK_OK(lnv_node_set_length(ui, card, LNV_PROP_WIDTH, lnv_length_dp(120.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, card, LNV_PROP_HEIGHT, lnv_length_dp(150.0f)));
    v = lnv_value_brush(p);
    LNV_CHECK_OK(lnv_node_set(ui, card, LNV_PROP_BACKGROUND, &v));
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_CORNER_RADII;
    v.u.radii = lnv_corner_radii(12.0f);
    LNV_CHECK_OK(lnv_node_set(ui, card, LNV_PROP_CORNER_RADIUS, &v));
    v = lnv_value_shadows(&shadow, 1u);
    LNV_CHECK_OK(lnv_node_set(ui, card, LNV_PROP_BOX_SHADOW, &v));
    LNV_CHECK_OK(lnv_node_append(ui, parent, card));
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_TEXT, &text));
    LNV_CHECK_OK(lnv_node_set_string(ui, text, LNV_PROP_TEXT, title));
    LNV_CHECK_OK(lnv_node_set_float(ui, text, LNV_PROP_FONT_SIZE, 18.0f));
    LNV_CHECK_OK(lnv_node_set_color(ui, text, LNV_PROP_FOREGROUND, lnv_color8(255u, 255u, 255u, 255u)));
    LNV_CHECK_OK(lnv_node_set_length(ui, text, LNV_PROP_ABSOLUTE_LEFT, lnv_length_dp(14.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, text, LNV_PROP_ABSOLUTE_TOP, lnv_length_dp(12.0f)));
    LNV_CHECK_OK(lnv_node_append(ui, card, text));
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_BUTTON, &button));
    LNV_CHECK_OK(lnv_node_set_string(ui, button, LNV_PROP_TEXT, "Play"));
    LNV_CHECK_OK(lnv_node_set_length(ui, button, LNV_PROP_ABSOLUTE_LEFT, lnv_length_dp(14.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, button, LNV_PROP_ABSOLUTE_TOP, lnv_length_dp(106.0f)));
    LNV_CHECK_OK(lnv_node_append(ui, card, button));
    return card;
}

/* Covers in a row, each with its reflection, and one that is being turned over (RFC-0053 §3, §4). */
static void ui_g_tilt_content_(LnvUi *ui, LnvNode page)
{
    static const struct { float x, y, turn_x, turn_y; const char *title; LnvColor8 from, to; } cards[4] = {
        {18.0f, 28.0f, 0.0f, -42.0f, "Dawn", {250u, 140u, 90u, 255u}, {150u, 50u, 130u, 255u}},
        {128.0f, 28.0f, 0.0f, 0.0f, "Lagoon", {40u, 170u, 190u, 255u}, {30u, 60u, 150u, 255u}},
        {238.0f, 28.0f, 0.0f, 42.0f, "Moss", {150u, 190u, 60u, 255u}, {30u, 100u, 80u, 255u}},
        {344.0f, 60.0f, 12.0f, 142.0f, "Front", {90u, 90u, 100u, 255u}, {40u, 40u, 50u, 255u}},
    };
    const LnvFilterOp fade = lnv_filter_fade(lnv_vec2(0.0f, 60.0f), lnv_vec2(0.0f, 150.0f));
    uint32_t i;
    for (i = 0u; i < 4u; ++i) {
        LnvNode tilt = {0u}, mirror = {0u};
        LnvValue v;
        LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_TILT_VIEW, &tilt));
        LNV_CHECK_OK(lnv_node_set_length(ui, tilt, LNV_PROP_ABSOLUTE_LEFT, lnv_length_dp(cards[i].x)));
        LNV_CHECK_OK(lnv_node_set_length(ui, tilt, LNV_PROP_ABSOLUTE_TOP, lnv_length_dp(cards[i].y)));
        LNV_CHECK_OK(lnv_node_set_float(ui, tilt, LNV_PROP_ROTATE_X, cards[i].turn_x));
        LNV_CHECK_OK(lnv_node_set_float(ui, tilt, LNV_PROP_ROTATE_Y, cards[i].turn_y));
        LNV_CHECK_OK(lnv_node_set_float(ui, tilt, LNV_PROP_PERSPECTIVE, 500.0f));
        LNV_CHECK_OK(lnv_node_append(ui, page, tilt));
        (void)ui_g_tilt_card_(ui, tilt, cards[i].title, cards[i].from, cards[i].to);
        if (i == 3u) {
            (void)ui_g_tilt_card_(ui, tilt, "Back", lnv_color8(230u, 90u, 120u, 255u), lnv_color8(120u, 40u, 160u, 255u));
            continue;
        }
        LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_MIRROR_VIEW, &mirror));
        LNV_CHECK_OK(lnv_node_set_length(ui, mirror, LNV_PROP_ABSOLUTE_LEFT, lnv_length_dp(cards[i].x)));
        LNV_CHECK_OK(lnv_node_set_length(ui, mirror, LNV_PROP_ABSOLUTE_TOP, lnv_length_dp(cards[i].y + 156.0f)));
        memset(&v, 0, sizeof(v));
        v.type = LNV_VALUE_TRANSFORM;
        v.u.transform = lnv_mat3_scale(1.0f, -1.0f);
        LNV_CHECK_OK(lnv_node_set(ui, mirror, LNV_PROP_TRANSFORM, &v));
        v = lnv_value_filters(&fade, 1u);
        LNV_CHECK_OK(lnv_node_set(ui, mirror, LNV_PROP_FILTER, &v));
        LNV_CHECK_OK(lnv_node_append(ui, page, mirror));
        LNV_CHECK_OK(lnv_mirror_view_set_source(ui, mirror, tilt));
    }
}

static LnvNode ui_g_glass_box_(LnvUi *ui, LnvNode parent, LnvWidgetClassId cls, LnvRect at, float radius)
{
    LnvNode n = {0u};
    LnvValue v;
    LNV_CHECK_OK(lnv_node_create(ui, cls, &n));
    LNV_CHECK_OK(lnv_node_set_length(ui, n, LNV_PROP_ABSOLUTE_LEFT, lnv_length_dp(at.x)));
    LNV_CHECK_OK(lnv_node_set_length(ui, n, LNV_PROP_ABSOLUTE_TOP, lnv_length_dp(at.y)));
    LNV_CHECK_OK(lnv_node_set_length(ui, n, LNV_PROP_WIDTH, lnv_length_dp(at.w)));
    LNV_CHECK_OK(lnv_node_set_length(ui, n, LNV_PROP_HEIGHT, lnv_length_dp(at.h)));
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_CORNER_RADII;
    v.u.radii = lnv_corner_radii(radius);
    LNV_CHECK_OK(lnv_node_set(ui, n, LNV_PROP_CORNER_RADIUS, &v));
    LNV_CHECK_OK(lnv_node_append(ui, parent, n));
    return n;
}

static LnvNode ui_g_glass_text_(LnvUi *ui, LnvNode parent, float x, float y, float size, const char *text)
{
    LnvNode n = {0u};
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_TEXT, &n));
    LNV_CHECK_OK(lnv_node_set_string(ui, n, LNV_PROP_TEXT, text));
    LNV_CHECK_OK(lnv_node_set_float(ui, n, LNV_PROP_FONT_SIZE, size));
    LNV_CHECK_OK(lnv_node_set_length(ui, n, LNV_PROP_ABSOLUTE_LEFT, lnv_length_dp(x)));
    LNV_CHECK_OK(lnv_node_set_length(ui, n, LNV_PROP_ABSOLUTE_TOP, lnv_length_dp(y)));
    LNV_CHECK_OK(lnv_node_append(ui, parent, n));
    return n;
}

/* A button of glass: a GlassView with a ghost button that fills it. */
static LnvNode ui_g_glass_button_(LnvUi *ui, LnvNode parent, LnvRect at, const char *icon, const char *text)
{
    const LnvNode piece = ui_g_glass_box_(ui, parent, LNV_WIDGET_GLASS_VIEW, at, 0.5f * at.h);
    LnvNode button = ui_g_glass_box_(ui, piece, LNV_WIDGET_BUTTON, lnv_rect(0.0f, 0.0f, at.w, at.h), 0.5f * at.h);
    LNV_CHECK_OK(lnv_node_set_enum(ui, button, LNV_PROP_VARIANT, LNV_PROP_VARIANT_GHOST));
    if (text != NULL) LNV_CHECK_OK(lnv_node_set_string(ui, button, LNV_PROP_TEXT, text));
    if (icon != NULL) {
        LnvNode n = {0u};
        LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_ICON, &n));
        LNV_CHECK_OK(lnv_node_set_string(ui, n, LNV_PROP_ICON_NAME, icon));
        LNV_CHECK_OK(lnv_node_set_float(ui, n, LNV_PROP_ICON_SIZE, 20.0f));
        LNV_CHECK_OK(lnv_node_append(ui, button, n));
    }
    return piece;
}

/* A card, a toolbar of pieces that flow together, a clear button and a magnifying glass, over something with many colours (RFC-0054). */
static void ui_g_glass_content_(LnvUi *ui, LnvNode page)
{
    static const struct { LnvRect at; LnvColor8 c; } spots[10] = {
        {{-40.0f, -50.0f, 200.0f, 200.0f}, {250u, 120u, 90u, 255u}}, {{120.0f, 20.0f, 130.0f, 130.0f}, {255u, 214u, 90u, 255u}},
        {{230.0f, -60.0f, 180.0f, 180.0f}, {70u, 200u, 190u, 255u}}, {{380.0f, 50.0f, 140.0f, 140.0f}, {240u, 70u, 150u, 255u}},
        {{20.0f, 130.0f, 110.0f, 110.0f}, {255u, 255u, 255u, 255u}}, {{140.0f, 150.0f, 170.0f, 170.0f}, {90u, 60u, 200u, 255u}},
        {{300.0f, 150.0f, 100.0f, 100.0f}, {20u, 20u, 40u, 255u}}, {{60.0f, 240.0f, 130.0f, 130.0f}, {60u, 190u, 90u, 255u}},
        {{390.0f, 230.0f, 160.0f, 160.0f}, {250u, 160u, 40u, 255u}}, {{250.0f, 260.0f, 90.0f, 90.0f}, {230u, 240u, 255u, 255u}},
    };
    const LnvFilterOp larger = lnv_effect_magnify(lnv_vec2(42.0f, 42.0f), lnv_vec2(42.0f, 42.0f), 42.0f, 1.8f);
    LnvGradientStop stops[2] = {{0.0f, {30u, 60u, 170u, 255u}}, {1.0f, {200u, 90u, 60u, 255u}}};
    LnvPaint p = lnv_paint_solid(stops[0].color);
    LnvNode n, bar;
    LnvValue v;
    uint32_t i;
    p.kind = LNV_PAINT_LINEAR_GRADIENT;
    p.p1 = lnv_vec2(480.0f, 320.0f);
    p.stops = stops;
    p.stop_count = 2u;
    n = ui_g_glass_box_(ui, page, LNV_WIDGET_ABSOLUTE, lnv_rect(0.0f, 0.0f, 480.0f, 320.0f), 0.0f);
    v = lnv_value_brush(p);
    LNV_CHECK_OK(lnv_node_set(ui, n, LNV_PROP_BACKGROUND, &v));
    for (i = 0u; i < 10u; ++i) {
        n = ui_g_glass_box_(ui, page, LNV_WIDGET_ABSOLUTE, spots[i].at, 0.5f * spots[i].at.w);
        v = lnv_value_brush(lnv_paint_solid(spots[i].c));
        LNV_CHECK_OK(lnv_node_set(ui, n, LNV_PROP_BACKGROUND, &v));
    }
    n = ui_g_glass_text_(ui, page, 300.0f, 192.0f, 15.0f, "The quick brown fox");
    LNV_CHECK_OK(lnv_node_set_color(ui, n, LNV_PROP_FOREGROUND, lnv_color8(255u, 255u, 255u, 255u)));

    n = ui_g_glass_box_(ui, page, LNV_WIDGET_GLASS_VIEW, lnv_rect(24.0f, 24.0f, 240.0f, 132.0f), 26.0f);
    n = ui_g_glass_box_(ui, n, LNV_WIDGET_ABSOLUTE, lnv_rect(0.0f, 0.0f, 240.0f, 132.0f), 0.0f);
    (void)ui_g_glass_text_(ui, n, 20.0f, 16.0f, 22.0f, "Lisbon");
    (void)ui_g_glass_text_(ui, n, 20.0f, 52.0f, 14.0f, "Clear until the evening, then");
    (void)ui_g_glass_text_(ui, n, 20.0f, 72.0f, 14.0f, "a little rain from the west");
    (void)ui_g_glass_text_(ui, n, 20.0f, 98.0f, 12.0f, "High 24, low 15");

    bar = ui_g_glass_box_(ui, page, LNV_WIDGET_GLASS_VIEW, lnv_rect(90.0f, 256.0f, 300.0f, 44.0f), 0.0f);
    LNV_CHECK_OK(lnv_node_set_bool(ui, bar, LNV_PROP_GLASS_GROUP, true));
    LNV_CHECK_OK(lnv_node_set_float(ui, bar, LNV_PROP_GLASS_MERGE, 16.0f));
    n = ui_g_glass_box_(ui, bar, LNV_WIDGET_ABSOLUTE, lnv_rect(0.0f, 0.0f, 300.0f, 44.0f), 0.0f);
    (void)ui_g_glass_button_(ui, n, lnv_rect(0.0f, 0.0f, 44.0f, 44.0f), "chevron-left", NULL);
    (void)ui_g_glass_button_(ui, n, lnv_rect(50.0f, 0.0f, 44.0f, 44.0f), "plus", NULL);
    (void)ui_g_glass_button_(ui, n, lnv_rect(100.0f, 0.0f, 44.0f, 44.0f), "search", NULL);
    (void)ui_g_glass_button_(ui, n, lnv_rect(180.0f, 0.0f, 112.0f, 44.0f), NULL, "Share");

    n = ui_g_glass_button_(ui, page, lnv_rect(396.0f, 84.0f, 60.0f, 60.0f), "settings", NULL);
    LNV_CHECK_OK(lnv_node_set_enum(ui, n, LNV_PROP_GLASS_STYLE, LNV_PROP_GLASS_STYLE_CLEAR));

    n = ui_g_glass_box_(ui, page, LNV_WIDGET_ABSOLUTE, lnv_rect(330.0f, 160.0f, 84.0f, 84.0f), 42.0f);
    v = lnv_value_filters(&larger, 1u);
    LNV_CHECK_OK(lnv_node_set(ui, n, LNV_PROP_BACKDROP_FILTER, &v));
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_THICKNESS;
    v.u.thickness.left = v.u.thickness.top = v.u.thickness.right = v.u.thickness.bottom = 1.5f;
    LNV_CHECK_OK(lnv_node_set(ui, n, LNV_PROP_BORDER_THICKNESS, &v));
    v = lnv_value_brush(lnv_paint_solid(lnv_color8(255u, 255u, 255u, 200u)));
    LNV_CHECK_OK(lnv_node_set(ui, n, LNV_PROP_BORDER_BRUSH, &v));
}

/* Colors beyond sRGB in tokens and properties (RFC-0055 §4.6), and below them the same things in the nearest colors that sRGB has. The
 * button and the bar are alike in both: the button has the accent of the theme as its background, the bar draws the nearest one. */
static void ui_g_wide_content_(LnvContext *ctx, LnvUi *ui, LnvNode page, LnvTheme *base)
{
    const LnvColor accent = lnv_color_p3(1.0f, 0.3f, 0.1f, 1.0f), green = lnv_color_p3(0.0f, 1.0f, 0.2f, 1.0f);
    const LnvColor glare = lnv_color_light(lnv_color_p3(1.0f, 0.9f, 0.7f, 1.0f), 3.0f);
    const LnvFilterOp frost = lnv_filter_blur(5.0f);
    LnvThemeDesc td = lnv_theme_desc_default();
    LnvThemeToken tok;
    LnvTheme *theme = NULL;
    uint32_t row;
    memset(&tok, 0, sizeof(tok));
    tok.name = "color.accent";
    tok.value = lnv_value_color_wide(accent);
    td.base = base;
    td.tokens = &tok;
    td.token_count = 1u;
    LNV_REQUIRE(lnv_theme_create(ctx, &td, &theme) == LNV_OK);
    LNV_CHECK_OK(lnv_ui_set_theme(ui, theme));
    lnv_theme_release(theme);
    for (row = 0u; row < 2u; ++row) {
        const bool wide = row == 0u;
        const float y = wide ? 10.0f : 106.0f;
        LnvWideStop stops[3];
        LnvGradientStop near8[3];
        LnvPaint p = lnv_paint_solid(lnv_color8(0u, 0u, 0u, 0u));
        LnvValue v, edge;
        LnvNode n;
        uint32_t i;

        n = ui_g_glass_box_(ui, page, LNV_WIDGET_ABSOLUTE, lnv_rect(10.0f, y, 56.0f, 36.0f), 8.0f);
        v = wide ? lnv_value_color_wide(accent) : lnv_value_brush(lnv_paint_solid(lnv_color_fit_srgb8(accent)));
        LNV_CHECK_OK(lnv_node_set(ui, n, LNV_PROP_BACKGROUND, &v));
        edge = wide ? lnv_value_brush(lnv_paint_wide(green)) : lnv_value_brush(lnv_paint_solid(lnv_color_fit_srgb8(green)));
        LNV_CHECK_OK(lnv_node_set(ui, n, LNV_PROP_BORDER_BRUSH, &edge));
        memset(&v, 0, sizeof(v));
        v.type = LNV_VALUE_THICKNESS;
        v.u.thickness.left = v.u.thickness.top = v.u.thickness.right = v.u.thickness.bottom = 3.0f;
        LNV_CHECK_OK(lnv_node_set(ui, n, LNV_PROP_BORDER_THICKNESS, &v));

        stops[0] = lnv_wide_stop(0.0f, accent);
        stops[1] = lnv_wide_stop(0.6f, glare);
        stops[2] = lnv_wide_stop(1.0f, green);
        for (i = 0u; i < 3u; ++i) near8[i] = stops[i].stop;
        p.kind = LNV_PAINT_LINEAR_GRADIENT;
        p.p1 = lnv_vec2(96.0f, 0.0f);
        p.stops = near8;
        p.stop_count = 3u;
        if (wide) p = lnv_paint_wide_stops(p, stops, 3u);
        n = ui_g_glass_box_(ui, page, LNV_WIDGET_ABSOLUTE, lnv_rect(76.0f, y, 96.0f, 36.0f), 8.0f);
        v = lnv_value_brush(p);
        LNV_CHECK_OK(lnv_node_set(ui, n, LNV_PROP_BACKGROUND, &v));

        n = ui_g_glass_text_(ui, page, 10.0f, y + 44.0f, 24.0f, "Quick brown fox");
        v = wide ? lnv_value_color_wide(accent) : lnv_value_color(lnv_color_fit_srgb8(accent));
        LNV_CHECK_OK(lnv_node_set(ui, n, LNV_PROP_FOREGROUND, &v));

        n = ui_g_glass_box_(ui, page, LNV_WIDGET_ABSOLUTE, lnv_rect(184.0f, y, 50.0f, 50.0f), 25.0f);
        v = wide ? lnv_value_color_wide(glare) : lnv_value_brush(lnv_paint_solid(lnv_color_fit_srgb8(glare)));
        LNV_CHECK_OK(lnv_node_set(ui, n, LNV_PROP_BACKGROUND, &v));
        n = ui_g_glass_box_(ui, page, LNV_WIDGET_ABSOLUTE, lnv_rect(206.0f, y + 22.0f, 44.0f, 44.0f), 10.0f);
        v = lnv_value_filters(&frost, 1u);
        LNV_CHECK_OK(lnv_node_set(ui, n, LNV_PROP_BACKDROP_FILTER, &v));
        v = lnv_value_brush(lnv_paint_solid(lnv_color8(255u, 255u, 255u, 30u)));
        LNV_CHECK_OK(lnv_node_set(ui, n, LNV_PROP_BACKGROUND, &v));

        n = ui_g_glass_box_(ui, page, LNV_WIDGET_BUTTON, lnv_rect(256.0f, y, 56.0f, 30.0f), 6.0f);
        LNV_CHECK_OK(lnv_node_set_enum(ui, n, LNV_PROP_VARIANT, LNV_PROP_VARIANT_PRIMARY));
        LNV_CHECK_OK(lnv_node_set_string(ui, n, LNV_PROP_TEXT, "Save"));
        n = ui_g_glass_box_(ui, page, LNV_WIDGET_PROGRESS_BAR, lnv_rect(256.0f, y + 44.0f, 56.0f, 8.0f), 4.0f);
        LNV_CHECK_OK(lnv_node_set_float(ui, n, LNV_PROP_VALUE, 60.0f));
    }
}

/* KI-2253: at 165 frames per second every frame of what moves is another picture: the knob of a Switch, and the parts without a known
 * end of a ProgressBar and a StatusBar. No reference picture: only one frame is compared with the one before. */
static void ui_g_run_every_frame(LnvGpuBackend backend)
{
    enum { W = 128, H = 96 };
    static unsigned char was[W * H * 4], is[W * H * 4];
    static const uint32_t top[4] = {0u, 32u, 64u, 96u};   /* one under the other */
    const size_t row_bytes = 512u, total_bytes = row_bytes * (size_t)H;
    LnvContext *ctx = NULL;
    LnvGpuDevice *dev = NULL;
    LnvRender2D *r2d = NULL;
    LnvGpuDeviceDesc gd = lnv_gpu_device_desc_default();
    LnvUiDesc ud = lnv_ui_desc_default();
    LnvStatusSectionDesc sd;
    LnvGpuTextureDesc td;
    LnvGpuBufferDesc bd;
    LnvGpuTexture tex = {0u};
    LnvGpuBuffer readback = {0u};
    LnvUi *ui = NULL;
    LnvNode page, sw, bar, status;
    LnvEvent ev;
    int64_t t = 0;
    uint32_t frame, k;
    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    gd.backend = backend;
    gd.flags = ui_g_device_flags(backend);
    LNV_REQUIRE(lnv_gpu_device_create(ctx, &gd, &dev) == LNV_OK);
    LNV_REQUIRE(lnv_render2d_create(dev, NULL, &r2d) == LNV_OK);
    memset(&td, 0, sizeof(td));
    td.size = (uint32_t)sizeof(td);
    td.width = W;
    td.height = H;
    td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_COPY_SRC;
    LNV_REQUIRE(lnv_gpu_texture_create(dev, &td, NULL, &tex) == LNV_OK);
    memset(&bd, 0, sizeof(bd));
    bd.size = (uint32_t)sizeof(bd);
    bd.byte_size = (uint64_t)total_bytes;
    bd.usage = LNV_GPU_BUFFER_COPY_DST;
    bd.memory = LNV_GPU_MEMORY_READBACK;
    LNV_REQUIRE(lnv_gpu_buffer_create(dev, &bd, NULL, &readback) == LNV_OK);
    ud.render2d = r2d;
    LNV_REQUIRE(lnv_ui_create(ctx, &ud, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED | LNV_WIDGETS_PRO) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_ABSOLUTE, &page) == LNV_OK && lnv_node_append(ui, lnv_ui_root(ui), page) == LNV_OK);
    sw = ui_g_glass_box_(ui, page, LNV_WIDGET_SWITCH, lnv_rect(8.0f, 4.0f, 60.0f, 24.0f), 0.0f);
    bar = ui_g_glass_box_(ui, page, LNV_WIDGET_PROGRESS_BAR, lnv_rect(8.0f, 40.0f, 112.0f, 12.0f), 0.0f);
    status = ui_g_glass_box_(ui, page, LNV_WIDGET_STATUS_BAR, lnv_rect(0.0f, 66.0f, 128.0f, 28.0f), 0.0f);
    memset(&sd, 0, sizeof(sd));
    sd.section_id = "p";
    sd.kind = LNV_STATUS_SECTION_PROGRESS;
    sd.visible = true;
    LNV_CHECK_OK(lnv_status_bar_set_sections(ui, status, &sd, 1u));
    LNV_CHECK_OK(lnv_status_bar_set_progress(ui, status, "p", 0.0f, true, true));
    LNV_CHECK_OK(lnv_node_set_bool(ui, bar, LNV_PROP_INDETERMINATE, true));
    for (frame = 0u; frame < 24u; ++frame) {
        t += 1000000000LL / 165LL;
        if (frame == 3u) {
            memset(&ev, 0, sizeof(ev));
            ev.type = LNV_EVENT_POINTER_DOWN;
            ev.timestamp_ns = t;
            ev.u.pointer.x = 24.0f;
            ev.u.pointer.y = 16.0f;
            ev.u.pointer.button = LNV_BUTTON_LEFT;
            LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
            ev.type = LNV_EVENT_POINTER_UP;
            LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
        }
        ui_g_render_offscreen_(dev, r2d, ui, tex, readback, W, H, row_bytes, total_bytes, t, is);
        LNV_CHECK(lnv_ui_needs_frame(ui, NULL));
        for (k = frame < 5u ? 1u : 0u; k < 3u && frame > 0u; ++k) {   /* the click was in frame 3, the knob is there after 20 more */
            LNV_CHECK(memcmp(was + (size_t)top[k] * row_bytes, is + (size_t)top[k] * row_bytes, (size_t)(top[k + 1u] - top[k]) * row_bytes) != 0);
        }
        memcpy(was, is, sizeof(was));
    }
    LNV_CHECK(lnv_node_get_bool(ui, sw, LNV_PROP_CHECKED));
    lnv_ui_destroy(ui);
    lnv_gpu_buffer_destroy(dev, readback);
    lnv_gpu_texture_destroy(dev, tex);
    lnv_render2d_destroy(r2d);
    lnv_gpu_device_destroy(dev);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

/* KI-2252: with less motion a bar without a known end keeps its part in the middle and only goes faint and strong again. With
 * a value, without one, that disabled, and the two sections of a status bar. */
static void ui_g_calm_content_(LnvUi *ui, LnvNode page)
{
    LnvStatusSectionDesc sd[2];
    LnvNode n;
    uint32_t k;
    lnv_anim_driver_set_reduced_motion(lnv_ui_anim_driver(ui), true);
    for (k = 0u; k < 3u; ++k) {
        n = ui_g_glass_box_(ui, page, LNV_WIDGET_PROGRESS_BAR, lnv_rect(20.0f, 16.0f + 24.0f * (float)k, 280.0f, 12.0f), 6.0f);
        LNV_CHECK_OK(lnv_node_set_float(ui, n, LNV_PROP_VALUE, 35.0f));
        LNV_CHECK_OK(lnv_node_set_bool(ui, n, LNV_PROP_INDETERMINATE, k != 0u));
        LNV_CHECK_OK(lnv_node_set_bool(ui, n, LNV_PROP_ENABLED, k != 2u));
    }
    n = ui_g_glass_box_(ui, page, LNV_WIDGET_STATUS_BAR, lnv_rect(0.0f, 100.0f, 320.0f, 28.0f), 0.0f);
    memset(sd, 0, sizeof(sd));
    sd[0].section_id = "copy";
    sd[1].section_id = "scan";
    sd[0].kind = sd[1].kind = LNV_STATUS_SECTION_PROGRESS;
    sd[0].visible = sd[1].visible = true;
    LNV_CHECK_OK(lnv_status_bar_set_sections(ui, n, sd, 2u));
    LNV_CHECK_OK(lnv_status_bar_set_progress(ui, n, "copy", 0.35f, false, true));
    LNV_CHECK_OK(lnv_status_bar_set_progress(ui, n, "scan", 0.0f, true, true));
}

static void ui_g_run_effects_scene(LnvGpuBackend backend, uint32_t mode)
{
    static const struct { const char *name; uint32_t w, h; float scale; LnvBuiltinTheme theme; bool reduced; } modes[49] = {
        {"ui_effects_light_100", 400u, 296u, 1.0f, LNV_BUILTIN_THEME_LIGHT, false},
        {"ui_effects_dark_150", 600u, 444u, 1.5f, LNV_BUILTIN_THEME_DARK, false},
        {"ui_effects_reduced_100", 400u, 296u, 1.0f, LNV_BUILTIN_THEME_DARK, true},
        {"ui_bloom_light_100", 400u, 200u, 1.0f, LNV_BUILTIN_THEME_LIGHT, false},
        {"ui_bloom_dark_150", 600u, 300u, 1.5f, LNV_BUILTIN_THEME_DARK, false},
        {"ui_drag_line_light_100", 400u, 144u, 1.0f, LNV_BUILTIN_THEME_LIGHT, false},
        {"ui_drag_target_dark_150", 600u, 216u, 1.5f, LNV_BUILTIN_THEME_DARK, false},
        {"ui_drag_nowhere_contrast_100", 400u, 144u, 1.0f, LNV_BUILTIN_THEME_HIGH_CONTRAST, false},
        {"ui_reorder_list_light_100", 360u, 184u, 1.0f, LNV_BUILTIN_THEME_LIGHT, false},
        {"ui_reorder_grid_dark_150", 540u, 276u, 1.5f, LNV_BUILTIN_THEME_DARK, false},
        {"ui_reorder_rows_contrast_100", 360u, 184u, 1.0f, LNV_BUILTIN_THEME_HIGH_CONTRAST, false},
        {"ui_calendar_light_100", 600u, 256u, 1.0f, LNV_BUILTIN_THEME_LIGHT, false},
        {"ui_calendar_dark_150", 900u, 384u, 1.5f, LNV_BUILTIN_THEME_DARK, false},
        {"ui_calendar_contrast_100", 600u, 256u, 1.0f, LNV_BUILTIN_THEME_HIGH_CONTRAST, false},
        {"ui_calendar_rtl_100", 600u, 256u, 1.0f, LNV_BUILTIN_THEME_LIGHT, false},
        {"ui_date_time_picker_light_100", 562u, 360u, 1.0f, LNV_BUILTIN_THEME_LIGHT, false},
        {"ui_date_time_picker_dark_150", 843u, 540u, 1.5f, LNV_BUILTIN_THEME_DARK, false},
        {"ui_date_time_picker_contrast_100", 562u, 360u, 1.0f, LNV_BUILTIN_THEME_HIGH_CONTRAST, false},
        {"ui_date_time_picker_rtl_100", 562u, 360u, 1.0f, LNV_BUILTIN_THEME_LIGHT, false},
        {"ui_color_picker_light_100", 652u, 316u, 1.0f, LNV_BUILTIN_THEME_LIGHT, false},
        {"ui_color_picker_dark_150", 978u, 474u, 1.5f, LNV_BUILTIN_THEME_DARK, false},
        {"ui_color_picker_contrast_100", 652u, 316u, 1.0f, LNV_BUILTIN_THEME_HIGH_CONTRAST, false},
        {"ui_color_picker_rtl_100", 652u, 316u, 1.0f, LNV_BUILTIN_THEME_LIGHT, false},
        {"ui_font_picker_light_100", 400u, 200u, 1.0f, LNV_BUILTIN_THEME_LIGHT, false},
        {"ui_font_picker_dark_150", 600u, 300u, 1.5f, LNV_BUILTIN_THEME_DARK, false},
        {"ui_reorder_tree_light_100", 300u, 184u, 1.0f, LNV_BUILTIN_THEME_LIGHT, false},
        {"ui_reorder_tree_into_dark_150", 450u, 276u, 1.5f, LNV_BUILTIN_THEME_DARK, false},
        {"ui_reorder_tabs_light_100", 360u, 120u, 1.0f, LNV_BUILTIN_THEME_LIGHT, false},
        {"ui_reorder_tabs_rtl_contrast_100", 360u, 120u, 1.0f, LNV_BUILTIN_THEME_HIGH_CONTRAST, false},
        {"ui_scroll_area_light_100", 360u, 200u, 1.0f, LNV_BUILTIN_THEME_LIGHT, false},
        {"ui_scroll_area_dark_150", 540u, 300u, 1.5f, LNV_BUILTIN_THEME_DARK, false},
        {"ui_scroll_area_contrast_100", 360u, 200u, 1.0f, LNV_BUILTIN_THEME_HIGH_CONTRAST, false},
        {"ui_default_rules_100", 420u, 180u, 1.0f, LNV_BUILTIN_THEME_LIGHT, false},
        {"ui_text_drop_light_100", 320u, 148u, 1.0f, LNV_BUILTIN_THEME_LIGHT, false},
        {"ui_text_drag_dark_150", 480u, 222u, 1.5f, LNV_BUILTIN_THEME_DARK, false},
        {"ui_text_overflow_justify_deco", 520u, 360u, 1.0f, LNV_BUILTIN_THEME_LIGHT, false},
        {"ui_text_effects_dark_125", 540u, 460u, 1.25f, LNV_BUILTIN_THEME_DARK, false},
        {"ui_animated_image_dark_125", 420u, 130u, 1.25f, LNV_BUILTIN_THEME_DARK, false},
        {"ui_sticky_light_125", 280u, 190u, 1.25f, LNV_BUILTIN_THEME_LIGHT, false},
        {"ui_particles_dark_100", 560u, 380u, 1.0f, LNV_BUILTIN_THEME_DARK, false},
        {"ui_tilt_light_125", 600u, 400u, 1.25f, LNV_BUILTIN_THEME_LIGHT, false},
        {"ui_glass_light_125", 600u, 400u, 1.25f, LNV_BUILTIN_THEME_LIGHT, false},
        {"ui_glass_dark_100", 480u, 320u, 1.0f, LNV_BUILTIN_THEME_DARK, false},
        {"ui_wide_accent", 320u, 200u, 1.0f, LNV_BUILTIN_THEME_DARK, false},
        {"ui_progress_calm_125", 400u, 170u, 1.25f, LNV_BUILTIN_THEME_LIGHT, false},
        {"ui_dock_drag_light_125", 600u, 400u, 1.25f, LNV_BUILTIN_THEME_LIGHT, false},
        {"ui_dock_drag_dark_100", 480u, 320u, 1.0f, LNV_BUILTIN_THEME_DARK, false},
        {"ui_dock_drag_contrast_100", 480u, 320u, 1.0f, LNV_BUILTIN_THEME_HIGH_CONTRAST, false},
        {"ui_dock_drag_rtl_100", 480u, 320u, 1.0f, LNV_BUILTIN_THEME_LIGHT, false},
    };
    const uint32_t w = modes[mode].w, h = modes[mode].h;
    const bool drags = (mode >= 5u && mode < 11u) || (mode >= 25u && mode < 29u) || mode == 33u || mode == 34u || mode >= 45u;
    const bool scrolls = mode >= 29u && mode < 32u, rules = mode == 32u;
    const bool wide = mode == 43u;
    const size_t row_bytes = ((size_t)w * (wide ? 8u : 4u) + 255u) & ~(size_t)255u, total_bytes = row_bytes * (size_t)h;
    LnvContext *ctx = NULL;
    LnvGpuDevice *dev = NULL;
    LnvRender2D *r2d = NULL;
    LnvTextEngine *te = NULL;
    LnvFontCollection *fc = NULL;
    LnvTheme *base = NULL, *theme = NULL;
    LnvThemeDesc thd = lnv_theme_desc_default();
    LnvThemeToken tok[2];
    LnvUi *ui = NULL;
    LnvGpuDeviceDesc gd = lnv_gpu_device_desc_default();
    LnvGpuTextureDesc td;
    LnvGpuBufferDesc bd;
    LnvGpuTexture tex = {0u};
    LnvGpuBuffer readback = {0u};
    LnvUiDesc ud = lnv_ui_desc_default();
    LnvFontCollectionDesc fcd;
    LnvNode page = {0u};
    unsigned char *rgba;
    void *ttf;
    size_t ttf_size;
    char msg[512];
    int64_t frame, now;
    UiGDrag drag;
    LnvFontSource sources[4];
    uint8_t *made[3] = {NULL, NULL, NULL};
    LnvNode calendars[3], box = {0u};
    UiGArea areas[2];
    UiGMoving moving[3];

    memset(&drag, 0, sizeof(drag));
    memset(moving, 0, sizeof(moving));
    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    gd.backend = backend;
    gd.flags = ui_g_device_flags(backend);
    LNV_REQUIRE(lnv_gpu_device_create(ctx, &gd, &dev) == LNV_OK);
    LNV_REQUIRE(lnv_render2d_create(dev, NULL, &r2d) == LNV_OK);
    LNV_REQUIRE(lnv_text_engine_create(ctx, NULL, &te) == LNV_OK);
    {
        FILE *fp = fopen(LNV_GOLDEN_FONT_PATH, "rb");
        long fsz;
        LNV_REQUIRE(fp != NULL && fseek(fp, 0, SEEK_END) == 0);
        fsz = ftell(fp);
        LNV_REQUIRE(fsz > 0 && fseek(fp, 0, SEEK_SET) == 0);
        ttf_size = (size_t)fsz;
        ttf = malloc(ttf_size);
        LNV_REQUIRE(ttf != NULL && fread(ttf, 1u, ttf_size, fp) == ttf_size);
        fclose(fp);
    }
    memset(sources, 0, sizeof(sources));
    memset(&fcd, 0, sizeof(fcd));
    sources[0].data = (const uint8_t *)ttf;
    sources[0].data_size = ttf_size;
    fcd.size = (uint32_t)sizeof(fcd);
    fcd.sources = sources;
    fcd.source_count = mode >= 23u && !drags && !scrolls && !rules ? ui_g_font_sources_(ttf, made, sources) : 1u;
    fcd.flags = LNV_FONT_COLLECTION_NO_SYSTEM;
    LNV_REQUIRE(lnv_font_collection_create(te, &fcd, &fc) == LNV_OK);
    memset(&td, 0, sizeof(td));
    td.size = (uint32_t)sizeof(td);
    td.width = w;
    td.height = h;
    td.format = wide ? LNV_GPU_FORMAT_RGBA16_FLOAT : LNV_GPU_FORMAT_RGBA8_UNORM;
    td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_COPY_SRC;
    LNV_REQUIRE(lnv_gpu_texture_create(dev, &td, NULL, &tex) == LNV_OK);
    memset(&bd, 0, sizeof(bd));
    bd.size = (uint32_t)sizeof(bd);
    bd.byte_size = (uint64_t)total_bytes;
    bd.usage = LNV_GPU_BUFFER_COPY_DST;
    bd.memory = LNV_GPU_MEMORY_READBACK;
    LNV_REQUIRE(lnv_gpu_buffer_create(dev, &bd, NULL, &readback) == LNV_OK);

    /* The two tokens that turn the menus of an application into glass. */
    LNV_REQUIRE(lnv_theme_create_builtin(ctx, modes[mode].theme, NULL, &base) == LNV_OK);
    memset(tok, 0, sizeof(tok));
    tok[0].name = "material.popup";
    LNV_CHECK_OK(lnv_theme_token(base, "material.acrylic", &tok[0].value));
    tok[1].name = "color.surface.menu";
    LNV_CHECK_OK(lnv_theme_token(base, "color.surface.menu", &tok[1].value));
    tok[1].value.u.color.a = 150u;
    thd.base = base;
    thd.tokens = tok;
    thd.token_count = 2u;
    LNV_REQUIRE(lnv_theme_create(ctx, &thd, &theme) == LNV_OK);
    lnv_theme_release(base);

    ud.render2d = r2d;
    ud.text = te;
    ud.fonts = fc;
    LNV_REQUIRE(lnv_ui_create(ctx, &ud, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED |
                                                        (mode >= 8u ? LNV_WIDGETS_PRO : 0u)) == LNV_OK);
    LNV_CHECK_OK(lnv_ui_set_theme(ui, theme));
    LNV_CHECK_OK(lnv_ui_set_reduced_transparency(ui, modes[mode].reduced));
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_ABSOLUTE, &page) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, lnv_ui_root(ui), page) == LNV_OK);
    if (mode < 3u) ui_g_fx_content_(ui, page, theme);
    else if (mode < 5u) ui_g_bloom_content_(ui, page, theme);
    else if (scrolls) ui_g_area_content_(ui, page, areas, calendars);
    else if (rules) ui_g_rules_content_(ctx, ui, page);
    else if (mode == 35u) ui_g_text_ojd_content_(ui, page);
    else if (mode == 36u) {
        LNV_REQUIRE(lnv_ui_register_widget_effect_text(ui) == LNV_OK);
        ui_g_text_effects_content_(ui, page);
    } else if (mode == 37u) {
        LNV_REQUIRE(lnv_ui_register_widget_animated_image(ui) == LNV_OK);
        ui_g_moving_content_(ui, page, moving);
    } else if (mode == 38u) {
        ui_g_sticky_content_(ui, page, &box);
    } else if (mode == 39u) {
        LNV_REQUIRE(lnv_ui_register_widget_particle_view(ui) == LNV_OK);
        ui_g_particles_content_(ctx, ui, te, fc, page);
    } else if (mode == 40u) {
        LNV_REQUIRE(lnv_ui_register_widget_tilt_view(ui) == LNV_OK);
        LNV_REQUIRE(lnv_ui_register_widget_mirror_view(ui) == LNV_OK);
        ui_g_tilt_content_(ui, page);
    } else if (mode == 41u || mode == 42u) {
        LNV_REQUIRE(lnv_ui_register_widget_glass_view(ui) == LNV_OK);
        ui_g_glass_content_(ui, page);
    } else if (wide) {
        ui_g_wide_content_(ctx, ui, page, theme);
    } else if (mode == 44u) {
        ui_g_calm_content_(ui, page);
    } else if (mode >= 45u) {
        if (mode == 48u) LNV_CHECK_OK(lnv_node_set_enum(ui, lnv_ui_root(ui), LNV_PROP_DIRECTION, 2u));
        ui_g_dock_drag_content_(ui, page, mode - 45u, &drag);
    } else if (mode >= 23u && !drags) {
        LNV_REQUIRE(lnv_ui_register_widget_font_picker(ui) == LNV_OK);
        LNV_CHECK_OK(lnv_node_set_string(ui, lnv_ui_root(ui), LNV_PROP_FONT_FAMILY, "IBM Plex Sans"));
        LNV_CHECK_OK(lnv_node_set_string(ui, lnv_ui_root(ui), LNV_PROP_LANG, "en"));
        box = ui_g_font_content_(ui, page);
    } else if (mode >= 19u && !drags) {
        LNV_REQUIRE(lnv_ui_register_widget_color_well(ui) == LNV_OK);
        if (mode == 22u) LNV_CHECK_OK(lnv_node_set_enum(ui, lnv_ui_root(ui), LNV_PROP_DIRECTION, 2u));
        box = ui_g_color_content_(ui, page);
    } else if (mode >= 15u && !drags) {
        LnvDateStyle style = *lnv_date_style_default();
        style.date = "M/d/yyyy";
        style.time = "h:mm tt";
        LNV_CHECK_OK(lnv_ui_set_date_style(ui, &style));
        LNV_REQUIRE(lnv_ui_register_widget_date_time_picker(ui) == LNV_OK);
        if (mode == 18u) LNV_CHECK_OK(lnv_node_set_enum(ui, lnv_ui_root(ui), LNV_PROP_DIRECTION, 2u));
        box = ui_g_date_time_content_(ui, page);
    } else if (mode >= 11u && !drags) {
        LNV_REQUIRE(lnv_ui_register_widget_calendar(ui) == LNV_OK);
        if (mode == 14u) LNV_CHECK_OK(lnv_node_set_enum(ui, lnv_ui_root(ui), LNV_PROP_DIRECTION, 2u));
        ui_g_calendar_content_(ui, page, calendars);
        /* Cover ISO week numbers when the week begins on Sunday (KI-2119). */
        if (mode == 12u) {
            LNV_CHECK_OK(lnv_node_set_enum(ui, calendars[0], LNV_PROP_FIRST_DAY_OF_WEEK, LNV_PROP_FIRST_DAY_OF_WEEK_SUNDAY));
        }
    } else {
        LNV_CHECK_OK(lnv_ui_enable_drag_drop(ui, NULL));
        if (mode < 8u) ui_g_drag_content_(ui, page, theme, mode - 5u, &drag);
        else if (mode < 11u) ui_g_reorder_content_(ui, page, mode - 8u, &drag);
        else if (mode < 29u) ui_g_reorder_nodes_(ui, page, mode - 25u, &drag);
        else ui_g_text_drag_content_(ui, page, mode - 33u, &drag);
    }
    lnv_theme_release(theme);

    rgba = (unsigned char *)malloc((size_t)w * (size_t)h * (wide ? 8u : 4u));
    LNV_REQUIRE(rgba != NULL);
    for (frame = 1; frame <= (drags || mode == 23u || mode == 24u ? 5 : mode < 5u ? 2 : 3); ++frame) {
        now = frame * 16 * LNV_NS_PER_MS + (frame > 2 ? 600 * LNV_NS_PER_MS : 0); /* a finger has to rest first */
        if (mode == 36u && frame == 3) now += 1700 * LNV_NS_PER_MS; /* and the line that runs */
        if (mode == 44u && frame == 3) now = 1250 * LNV_NS_PER_MS;  /* on the way back from the faintest */
        if (mode >= 15u && mode < 19u && frame == 2) ui_g_date_time_keys_(ui, box, now);
        if (mode >= 19u && mode < 23u && frame == 2) ui_g_color_keys_(ui, box, now);
        if (mode >= 11u && mode < 15u && frame == 2) ui_g_calendar_clicks_(ui, calendars, now);
        if (mode >= 11u && mode < 15u && frame == 3) ui_g_calendar_keys_(ui, calendars[0], now);
        if (scrolls && frame == 2) ui_g_area_scroll_(ui, calendars, now);
        if (mode == 38u && frame == 2) LNV_CHECK_OK(lnv_scroll_view_scroll_to(ui, box, lnv_vec2(0.0f, 134.0f), false));
        if (drags && frame == 2 && !drag.foreign) ui_g_drag_event_(ui, &drag, LNV_EVENT_POINTER_DOWN, drag.from, now);
        if (mode == 23u && frame == 2) LNV_CHECK_OK(lnv_node_set_bool(ui, box, LNV_PROP_OPEN, true));
        if (mode == 24u && frame == 2) ui_g_font_keys_(ui, box, now);
        if (drags && frame == 4 && drag.foreign) ui_g_drag_foreign_(ui, &drag);
        else if (drags && frame == 4) ui_g_drag_event_(ui, &drag, LNV_EVENT_POINTER_MOVE, drag.to, now);
        ui_g_render_to_(dev, r2d, ui, tex, readback, w, h, modes[mode].scale, row_bytes, total_bytes, now, wide, rgba);
    }
    if (!golden_check(ui_g_backend_name(backend), modes[mode].name, rgba, wide ? w * 2u : w, h, msg, sizeof(msg))) {
        lnv_test_failf(__FILE__, __LINE__, "%s", msg);
    }
    free(rgba);
    lnv_ui_destroy(ui);
    lnv_font_collection_release(fc);
    lnv_text_engine_destroy(te);
    free(ttf);
    for (frame = 0; frame < 3; ++frame) free(made[frame]);
    lnv_gpu_buffer_destroy(dev, readback);
    lnv_gpu_texture_destroy(dev, tex);
    lnv_render2d_destroy(r2d);
    lnv_gpu_device_destroy(dev);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

static void ui_g_run_dock_space_scene(LnvGpuBackend backend)
{
    const uint32_t W = 640u, H = 400u;
    LnvContext *ctx = NULL;
    LnvGpuDevice *dev = NULL;
    LnvRender2D *r2d = NULL;
    LnvTextEngine *te = NULL;
    LnvFontCollection *fc = NULL;
    void *ttf = NULL;
    size_t ttf_size = 0u;
    LnvGpuTexture tex = {0u};
    LnvGpuBuffer readback = {0u};
    LnvGpuDeviceDesc gd = lnv_gpu_device_desc_default();
    LnvGpuTextureDesc td;
    LnvGpuBufferDesc bd;
    LnvUi *ui = NULL;
    LnvUiDesc ud = lnv_ui_desc_default();
    LnvNode root, win, dock, p_ed = {0u}, p_out = {0u}, p_ins = {0u}, p_con = {0u};
    LnvDockPanelDesc dp;
    LnvValue pv;
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    LnvRender2DTarget rt_target;
    LnvCanvas *canvas = NULL;
    size_t row_bytes, total_bytes;
    unsigned char *rgba = NULL;
    char msg[512];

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

    row_bytes = (((size_t)W * 4u) + 255u) & ~(size_t)255u;
    total_bytes = row_bytes * (size_t)H;
    memset(&bd, 0, sizeof(bd));
    bd.size = (uint32_t)sizeof(bd);
    bd.byte_size = (uint64_t)total_bytes;
    bd.usage = LNV_GPU_BUFFER_COPY_DST;
    bd.memory = LNV_GPU_MEMORY_READBACK;
    LNV_REQUIRE(lnv_gpu_buffer_create(dev, &bd, NULL, &readback) == LNV_OK);

    ud.text = te;
    ud.fonts = fc;
    ud.render2d = r2d;
    LNV_REQUIRE(lnv_ui_create(ctx, &ud, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(
                    ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_PRO) == LNV_OK);
    root = lnv_ui_root(ui);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_WINDOW, &win) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, root, win) == LNV_OK);

    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_DOCK_SPACE, &dock) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, win, dock) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(ui, dock, LNV_PROP_WIDTH, lnv_length_dp((float)W)));
    LNV_CHECK_OK(lnv_node_set_length(ui, dock, LNV_PROP_HEIGHT, lnv_length_dp((float)H)));
    /* Exercise non-zero padding + borderThickness visually (no double inset deduction). */
    memset(&pv, 0, sizeof(pv));
    pv.type = LNV_VALUE_THICKNESS;
    pv.u.thickness = lnv_thickness_all(8.0f);
    LNV_CHECK_OK(lnv_node_set(ui, dock, LNV_PROP_PADDING, &pv));
    pv.u.thickness = lnv_thickness_all(1.0f);
    LNV_CHECK_OK(lnv_node_set(ui, dock, LNV_PROP_BORDER_THICKNESS, &pv));
    memset(&pv, 0, sizeof(pv));
    pv.type = LNV_VALUE_BRUSH;
    pv.u.brush = lnv_paint_solid(lnv_color8(180u, 188u, 200u, 255u));
    LNV_CHECK_OK(lnv_node_set(ui, dock, LNV_PROP_BORDER_BRUSH, &pv));

    ui_g_make_dock_pane_(ui, "Editor", "main.c - active center tab", lnv_color8(255u, 255u, 255u, 255u), &p_ed);
    ui_g_make_dock_pane_(ui, "Outline", "Symbols tree", lnv_color8(250u, 251u, 253u, 255u), &p_out);
    ui_g_make_dock_pane_(ui, "Inspector", "Pinned properties (no close)", lnv_color8(245u, 248u, 252u, 255u), &p_ins);
    ui_g_make_dock_pane_(ui, "Console", "Build output ready", lnv_color8(248u, 249u, 251u, 255u), &p_con);

    dp = lnv_dock_panel_desc_default();
    dp.panel_id = "editor";
    dp.title_utf8 = "Editor";
    dp.content = p_ed;
    dp.closable = true;
    LNV_CHECK_OK(lnv_dock_space_add_panel(ui, dock, &dp, NULL, LNV_DOCK_DROP_CENTER, 0.5f));

    dp = lnv_dock_panel_desc_default();
    dp.panel_id = "outline";
    dp.title_utf8 = "Outline";
    dp.content = p_out;
    dp.closable = true;
    LNV_CHECK_OK(lnv_dock_space_add_panel(ui, dock, &dp, "editor", LNV_DOCK_DROP_CENTER, 0.5f));

    dp = lnv_dock_panel_desc_default();
    dp.panel_id = "inspector";
    dp.title_utf8 = "Inspector";
    dp.content = p_ins;
    dp.closable = false;
    LNV_CHECK_OK(lnv_dock_space_add_panel(ui, dock, &dp, "editor", LNV_DOCK_DROP_RIGHT, 0.34f));

    dp = lnv_dock_panel_desc_default();
    dp.panel_id = "console";
    dp.title_utf8 = "Console";
    dp.content = p_con;
    dp.closable = true;
    LNV_CHECK_OK(lnv_dock_space_add_panel(ui, dock, &dp, "editor", LNV_DOCK_DROP_BOTTOM, 0.32f));

    LNV_CHECK_OK(lnv_dock_space_activate_panel(ui, dock, "editor"));

    fi.width = (float)W;
    fi.height = (float)H;
    fi.content_scale = 1.0f;
    fi.time_ns = 16 * LNV_NS_PER_MS;
    LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(ui));

    LNV_REQUIRE(lnv_gpu_begin_frame(dev, NULL) == LNV_OK);
    memset(&rt_target, 0, sizeof(rt_target));
    rt_target.size = (uint32_t)sizeof(rt_target);
    rt_target.texture = tex;
    rt_target.load = LNV_GPU_LOAD_CLEAR;
    rt_target.clear_color = lnv_color8(230u, 234u, 240u, 255u);
    rt_target.content_scale = 1.0f;
    rt_target.time_ns = fi.time_ns;
    LNV_REQUIRE(lnv_render2d_begin(r2d, &rt_target, &canvas) == LNV_OK);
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

    if (!golden_check(ui_g_backend_name(backend), "ui_dock_space_100", rgba, W, H, msg, sizeof(msg))) {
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

#if defined(LNV_GOLDEN_HAS_UI_INTERNAL)
static void ui_g_run_multi_viewport_scene(LnvGpuBackend backend)
{
    /* Composite 480x180: left 240x180 = LNV_VIEWPORT_MAIN (240x180 DIP @ 1.0x),
     * right 240x180 = secondary viewport (160x120 DIP @ 1.5x) from the same LnvUi. */
    const uint32_t HALF_W = 240u, H = 180u;
    const uint32_t FULL_W = HALF_W * 2u;
    LnvContext *ctx = NULL;
    LnvGpuDevice *dev = NULL;
    LnvRender2D *r2d = NULL;
    LnvTextEngine *te = NULL;
    LnvFontCollection *fc = NULL;
    LnvTheme *dark = NULL;
    void *ttf = NULL;
    size_t ttf_size = 0u;
    LnvUi *ui = NULL;
    LnvGpuTexture tex_main = {0u}, tex_vp2 = {0u};
    LnvGpuBuffer rb_main = {0u}, rb_vp2 = {0u};
    LnvGpuDeviceDesc gd = lnv_gpu_device_desc_default();
    LnvGpuTextureDesc td;
    LnvGpuBufferDesc bd;
    LnvUiDesc ud = lnv_ui_desc_default();
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    LnvUiViewportMetrics vm2 = lnv_ui_viewport_metrics_default();
    LnvViewportId vp2 = LNV_VIEWPORT_MAIN;
    LnvRender2DTarget rt_target;
    LnvCanvas *canvas = NULL;
    LnvNode root, win, col, title, btn_row, b1, b2, bar1;
    LnvNode vp_root, vp_col, vp_title, vp_btn, vp_bar, vp_tf;
    LnvValue pv;
    size_t row_bytes, total_bytes;
    unsigned char *rgba = NULL;
    unsigned char *raw_main = NULL, *raw_vp2 = NULL;
    char msg[256];
    uint32_t y;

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
    td.width = HALF_W;
    td.height = H;
    td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_COPY_SRC;
    LNV_REQUIRE(lnv_gpu_texture_create(dev, &td, NULL, &tex_main) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_texture_create(dev, &td, NULL, &tex_vp2) == LNV_OK);

    row_bytes = (((size_t)HALF_W * 4u) + 255u) & ~(size_t)255u;
    total_bytes = row_bytes * (size_t)H;
    memset(&bd, 0, sizeof(bd));
    bd.size = (uint32_t)sizeof(bd);
    bd.byte_size = (uint64_t)total_bytes;
    bd.usage = LNV_GPU_BUFFER_COPY_DST;
    bd.memory = LNV_GPU_MEMORY_READBACK;
    LNV_REQUIRE(lnv_gpu_buffer_create(dev, &bd, NULL, &rb_main) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_buffer_create(dev, &bd, NULL, &rb_vp2) == LNV_OK);

    LNV_REQUIRE(lnv_theme_create_builtin(ctx, LNV_BUILTIN_THEME_DARK, NULL, &dark) == LNV_OK);
    ud.text = te;
    ud.fonts = fc;
    ud.render2d = r2d;
    ud.theme = dark;
    LNV_REQUIRE(lnv_ui_create(ctx, &ud, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(
                    ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);

    /* Main viewport tree (240x180 DIP @ 1.0x). */
    root = lnv_ui_root(ui);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_WINDOW, &win) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(ui, win, LNV_PROP_WIDTH, lnv_length_dp(240.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, win, LNV_PROP_HEIGHT, lnv_length_dp(180.0f)));
    LNV_CHECK_OK(lnv_node_append(ui, root, win));

    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COLUMN, &col) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_float(ui, col, LNV_PROP_GAP, 10.0f));
    memset(&pv, 0, sizeof(pv));
    pv.type = LNV_VALUE_THICKNESS;
    pv.u.thickness = lnv_thickness_all(14.0f);
    LNV_CHECK_OK(lnv_node_set(ui, col, LNV_PROP_PADDING, &pv));
    LNV_CHECK_OK(lnv_node_append(ui, win, col));

    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TEXT, &title) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_string(ui, title, LNV_PROP_TEXT, "Main Viewport (1.0x)"));
    LNV_CHECK_OK(lnv_node_set_float(ui, title, LNV_PROP_FONT_SIZE, 15.0f));
    LNV_CHECK_OK(lnv_node_append(ui, col, title));

    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_ROW, &btn_row) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_float(ui, btn_row, LNV_PROP_GAP, 8.0f));
    LNV_CHECK_OK(lnv_node_append(ui, col, btn_row));

    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_BUTTON, &b1) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_enum(ui, b1, LNV_PROP_VARIANT, 0u));
    LNV_CHECK_OK(lnv_node_set_string(ui, b1, LNV_PROP_TEXT, "Primary"));
    LNV_CHECK_OK(lnv_node_append(ui, btn_row, b1));

    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_BUTTON, &b2) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_enum(ui, b2, LNV_PROP_VARIANT, 1u));
    LNV_CHECK_OK(lnv_node_set_string(ui, b2, LNV_PROP_TEXT, "Cancel"));
    LNV_CHECK_OK(lnv_node_append(ui, btn_row, b2));

    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PANEL, &bar1) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(ui, bar1, LNV_PROP_WIDTH, lnv_length_dp(120.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, bar1, LNV_PROP_HEIGHT, lnv_length_dp(18.0f)));
    memset(&pv, 0, sizeof(pv));
    pv.type = LNV_VALUE_CORNER_RADII;
    pv.u.radii = lnv_corner_radii(4.0f);
    LNV_CHECK_OK(lnv_node_set(ui, bar1, LNV_PROP_CORNER_RADIUS, &pv));
    memset(&pv, 0, sizeof(pv));
    pv.type = LNV_VALUE_BRUSH;
    pv.u.brush = lnv_paint_solid(lnv_color8(47u, 111u, 237u, 255u));
    LNV_CHECK_OK(lnv_node_set(ui, bar1, LNV_PROP_BACKGROUND, &pv));
    LNV_CHECK_OK(lnv_node_append(ui, col, bar1));

    /* Attached subtree promoted to secondary viewport vp2 (160x120 DIP @ 1.5x = 240x180 px).
     * Because vp_root is a child of col, this also visually proves main-viewport exclusion. */
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PANEL, &vp_root) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(ui, vp_root, LNV_PROP_WIDTH, lnv_length_dp(160.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, vp_root, LNV_PROP_HEIGHT, lnv_length_dp(120.0f)));
    memset(&pv, 0, sizeof(pv));
    pv.type = LNV_VALUE_BRUSH;
    pv.u.brush = lnv_paint_solid(lnv_color8(34u, 38u, 48u, 255u));
    LNV_CHECK_OK(lnv_node_set(ui, vp_root, LNV_PROP_BACKGROUND, &pv));
    memset(&pv, 0, sizeof(pv));
    pv.type = LNV_VALUE_BRUSH;
    pv.u.brush = lnv_paint_solid(lnv_color8(82u, 138u, 244u, 255u));
    LNV_CHECK_OK(lnv_node_set(ui, vp_root, LNV_PROP_BORDER_BRUSH, &pv));
    memset(&pv, 0, sizeof(pv));
    pv.type = LNV_VALUE_THICKNESS;
    pv.u.thickness = lnv_thickness_all(2.0f);
    LNV_CHECK_OK(lnv_node_set(ui, vp_root, LNV_PROP_BORDER_THICKNESS, &pv));
    LNV_CHECK_OK(lnv_node_append(ui, col, vp_root));

    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COLUMN, &vp_col) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_float(ui, vp_col, LNV_PROP_GAP, 6.0f));
    memset(&pv, 0, sizeof(pv));
    pv.type = LNV_VALUE_THICKNESS;
    pv.u.thickness = lnv_thickness_all(8.0f);
    LNV_CHECK_OK(lnv_node_set(ui, vp_col, LNV_PROP_PADDING, &pv));
    LNV_CHECK_OK(lnv_node_append(ui, vp_root, vp_col));

    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TEXT, &vp_title) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_string(ui, vp_title, LNV_PROP_TEXT, "Float (1.5x)"));
    LNV_CHECK_OK(lnv_node_set_float(ui, vp_title, LNV_PROP_FONT_SIZE, 13.0f));
    LNV_CHECK_OK(lnv_node_append(ui, vp_col, vp_title));

    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_BUTTON, &vp_btn) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_enum(ui, vp_btn, LNV_PROP_VARIANT, 0u));
    LNV_CHECK_OK(lnv_node_set_string(ui, vp_btn, LNV_PROP_TEXT, "Apply"));
    LNV_CHECK_OK(lnv_node_append(ui, vp_col, vp_btn));

    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PANEL, &vp_bar) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(ui, vp_bar, LNV_PROP_WIDTH, lnv_length_dp(80.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, vp_bar, LNV_PROP_HEIGHT, lnv_length_dp(12.0f)));
    memset(&pv, 0, sizeof(pv));
    pv.type = LNV_VALUE_CORNER_RADII;
    pv.u.radii = lnv_corner_radii(3.0f);
    LNV_CHECK_OK(lnv_node_set(ui, vp_bar, LNV_PROP_CORNER_RADIUS, &pv));
    memset(&pv, 0, sizeof(pv));
    pv.type = LNV_VALUE_BRUSH;
    pv.u.brush = lnv_paint_solid(lnv_color8(66u, 184u, 131u, 255u));
    LNV_CHECK_OK(lnv_node_set(ui, vp_bar, LNV_PROP_BACKGROUND, &pv));
    LNV_CHECK_OK(lnv_node_append(ui, vp_col, vp_bar));

    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TEXT_FIELD, &vp_tf) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(ui, vp_tf, LNV_PROP_WIDTH, lnv_length_dp(136.0f)));
    LNV_CHECK_OK(lnv_node_set_string(ui, vp_tf, LNV_PROP_TEXT, "HiDPI 1.5x"));
    LNV_CHECK_OK(lnv_node_append(ui, vp_col, vp_tf));

    vm2.width = 160.0f;
    vm2.height = 120.0f;
    vm2.content_scale = 1.5f;
    LNV_REQUIRE(lnv_ui_viewport_create_(
                    ui, vp_root, "Float (1.5x)", lnv_rect(100.0f, 100.0f, 160.0f, 120.0f), &vm2, &vp2) == LNV_OK);

    fi.width = (float)HALF_W;
    fi.height = (float)H;
    fi.content_scale = 1.0f;
    fi.time_ns = 16 * LNV_NS_PER_MS;
    LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(ui));
    /* Focus vp_btn via keyboard so the 1.5x viewport shows a crisp dual-layer focus ring. */
    LNV_CHECK_OK(lnv_ui_set_active_viewport(ui, vp2));
    LNV_CHECK_OK(lnv_node_focus(ui, vp_btn, LNV_FOCUS_TAB));
    fi.time_ns = 32 * LNV_NS_PER_MS;
    LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(ui));

    LNV_REQUIRE(lnv_gpu_begin_frame(dev, NULL) == LNV_OK);

    memset(&rt_target, 0, sizeof(rt_target));
    rt_target.size = (uint32_t)sizeof(rt_target);
    rt_target.texture = tex_main;
    rt_target.load = LNV_GPU_LOAD_CLEAR;
    rt_target.clear_color = lnv_color8(24u, 26u, 32u, 255u);
    rt_target.content_scale = 1.0f;
    rt_target.time_ns = fi.time_ns;
    LNV_REQUIRE(lnv_render2d_begin(r2d, &rt_target, &canvas) == LNV_OK);
    LNV_CHECK_OK(lnv_ui_draw_viewport(ui, LNV_VIEWPORT_MAIN, canvas));
    LNV_CHECK_EQ_INT(lnv_canvas_error(canvas), LNV_OK);
    LNV_CHECK_OK(lnv_render2d_end(r2d, canvas, NULL));

    rt_target.texture = tex_vp2;
    rt_target.clear_color = lnv_color8(34u, 38u, 48u, 255u);
    rt_target.content_scale = 1.5f;
    LNV_REQUIRE(lnv_render2d_begin(r2d, &rt_target, &canvas) == LNV_OK);
    LNV_CHECK_OK(lnv_ui_draw_viewport(ui, vp2, canvas));
    LNV_CHECK_EQ_INT(lnv_canvas_error(canvas), LNV_OK);
    LNV_CHECK_OK(lnv_render2d_end(r2d, canvas, NULL));

    {
        LnvGpuCommandBuffer *cmd = NULL;
        LnvGpuTextureRegion reg;
        memset(&reg, 0, sizeof(reg));
        reg.width = HALF_W;
        reg.height = H;
        LNV_REQUIRE(lnv_gpu_acquire_command_buffer(dev, &cmd) == LNV_OK);
        lnv_gpu_cmd_copy_texture_to_buffer(cmd, tex_main, &reg, rb_main, 0u, (uint32_t)row_bytes);
        lnv_gpu_cmd_copy_texture_to_buffer(cmd, tex_vp2, &reg, rb_vp2, 0u, (uint32_t)row_bytes);
        LNV_REQUIRE(lnv_gpu_submit(dev, cmd) == LNV_OK);
    }
    LNV_REQUIRE(lnv_gpu_end_frame(dev) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_wait_idle(dev) == LNV_OK);

    rgba = (unsigned char *)malloc((size_t)FULL_W * (size_t)H * 4u);
    raw_main = (unsigned char *)malloc(total_bytes);
    raw_vp2 = (unsigned char *)malloc(total_bytes);
    LNV_REQUIRE(rgba != NULL && raw_main != NULL && raw_vp2 != NULL);
    LNV_REQUIRE(lnv_gpu_buffer_read(dev, rb_main, 0u, raw_main, (uint64_t)total_bytes) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_buffer_read(dev, rb_vp2, 0u, raw_vp2, (uint64_t)total_bytes) == LNV_OK);
    for (y = 0u; y < H; ++y) {
        memcpy(rgba + (size_t)y * (size_t)FULL_W * 4u,
               raw_main + (size_t)y * row_bytes, (size_t)HALF_W * 4u);
        memcpy(rgba + ((size_t)y * (size_t)FULL_W + (size_t)HALF_W) * 4u,
               raw_vp2 + (size_t)y * row_bytes, (size_t)HALF_W * 4u);
    }
    free(raw_main);
    free(raw_vp2);

    if (!golden_check(ui_g_backend_name(backend), "ui_multi_viewport_100", rgba, FULL_W, H, msg, sizeof(msg))) {
        lnv_test_failf(__FILE__, __LINE__, "%s", msg);
    }
    free(rgba);

    lnv_ui_destroy(ui);
    lnv_theme_release(dark);
    lnv_font_collection_release(fc);
    free(ttf);
    lnv_text_engine_destroy(te);
    lnv_gpu_buffer_destroy(dev, rb_main);
    lnv_gpu_buffer_destroy(dev, rb_vp2);
    lnv_gpu_texture_destroy(dev, tex_main);
    lnv_gpu_texture_destroy(dev, tex_vp2);
    lnv_render2d_destroy(r2d);
    lnv_gpu_device_destroy(dev);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}
#endif

static void ui_g_wb_noop_cmd_(LnvUi *ui, LnvCommand cmd, void *user)
{
    LNV_UNUSED(ui);
    LNV_UNUSED(cmd);
    LNV_UNUSED(user);
}

static void ui_g_run_workbench_chrome_scene(LnvGpuBackend backend, uint32_t variant)
{
    /* variant: 0=Light 100% LTR, 1=Dark 100% LTR, 2=Light 150% LTR, 3=Light 100% RTL (text buttons). */
    const float dip_w = 360.0f;
    const float dip_h = 120.0f;
    const float scale = (variant == 2u) ? 1.5f : 1.0f;
    const uint32_t W = (uint32_t)(dip_w * scale);
    const uint32_t H = (uint32_t)(dip_h * scale);
    const char *scene_name = (variant == 1u) ? "ui_workbench_chrome_dark"
                           : (variant == 2u) ? "ui_workbench_chrome_150"
                           : (variant == 3u) ? "ui_workbench_chrome_rtl"
                                             : "ui_workbench_chrome";
    LnvContext *ctx = NULL;
    LnvTheme *theme = NULL;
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
    LnvRender2DTarget rt_target;
    LnvCanvas *canvas = NULL;
    LnvNode root, col, spacer, tb, sb;
    LnvCommand c[14];
    LnvCommandDesc cd;
    LnvToolBarItemDesc tbi[15];
    LnvStatusSectionDesc sbs[4];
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

    row_bytes = (((size_t)W * 4u) + 255u) & ~(size_t)255u;
    total_bytes = row_bytes * (size_t)H;
    memset(&bd, 0, sizeof(bd));
    bd.size = (uint32_t)sizeof(bd);
    bd.byte_size = (uint64_t)total_bytes;
    bd.usage = LNV_GPU_BUFFER_COPY_DST;
    bd.memory = LNV_GPU_MEMORY_READBACK;
    LNV_REQUIRE(lnv_gpu_buffer_create(dev, &bd, NULL, &readback) == LNV_OK);

    if (variant == 1u) {
        LNV_REQUIRE(lnv_theme_create_builtin(ctx, LNV_BUILTIN_THEME_DARK, NULL, &theme) == LNV_OK);
        ud.theme = theme;
    } else if (variant != 0u) {
        LNV_REQUIRE(lnv_theme_create_builtin(ctx, LNV_BUILTIN_THEME_LIGHT, NULL, &theme) == LNV_OK);
        ud.theme = theme;
    }
    ud.render2d = r2d;
    ud.text = te;
    ud.fonts = fc;
    LNV_REQUIRE(lnv_ui_create(ctx, &ud, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(
                    ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED | LNV_WIDGETS_PRO) == LNV_OK);

    root = lnv_ui_root(ui);
    if (variant == 3u) {
        LNV_CHECK_OK(lnv_node_set_enum(ui, root, LNV_PROP_DIRECTION, 2u)); /* RTL */
    }
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COLUMN, &col) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TOOL_BAR, &tb) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PANEL, &spacer) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_STATUS_BAR, &sb) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(ui, spacer, LNV_PROP_HEIGHT, lnv_length_dp(62.0f)));
    LNV_CHECK_OK(lnv_node_set_enum(ui, tb, LNV_PROP_DISPLAY_MODE,
                                   (variant == 3u) ? LNV_TOOLBAR_DISPLAY_TEXT_ONLY : LNV_TOOLBAR_DISPLAY_ICON_ONLY));
    LNV_CHECK_OK(lnv_node_append(ui, col, tb));
    LNV_CHECK_OK(lnv_node_append(ui, col, spacer));
    LNV_CHECK_OK(lnv_node_append(ui, col, sb));
    LNV_CHECK_OK(lnv_node_append(ui, root, col));

    {
        static const char *k_names[14] = {
            "wb.new", "wb.open", "wb.save", "wb.bold", "wb.undo", "wb.redo", "wb.find",
            "wb.cut", "wb.copy", "wb.paste", "wb.play", "wb.stop", "wb.cfg", "wb.help"
        };
        static const char *k_rtl_labels[5] = { "New", "Save", "Run", "Grid", "Cut" };
        static const char *k_icons[14] = {
            "plus", "settings", "list", "check", "chevron-left", "chevron-right", "search",
            "close", "info", "warning", "palette", "layers", "sliders", "code"
        };
        memset(tbi, 0, sizeof(tbi));
        if (variant == 3u) {
            for (i = 0u; i < 5u; ++i) {
                cd = lnv_command_desc_default();
                cd.execute = ui_g_wb_noop_cmd_;
                cd.name = k_names[i];
                cd.label = k_rtl_labels[i];
                cd.icon_name = NULL;
                cd.checkable = (i == 3u);
                cd.checked = (i == 3u);
                LNV_CHECK_OK(lnv_ui_command_create(ui, &cd, &c[i]));
                tbi[i].kind = LNV_TOOLBAR_ITEM_COMMAND;
                tbi[i].command_name = k_names[i];
            }
            LNV_CHECK_OK(lnv_tool_bar_set_items(ui, tb, tbi, 5u));
        } else {
            for (i = 0u; i < 14u; ++i) {
                cd = lnv_command_desc_default();
                cd.execute = ui_g_wb_noop_cmd_;
                cd.name = k_names[i];
                cd.label = k_names[i];
                cd.icon_name = k_icons[i];
                cd.checkable = (i == 3u);
                cd.checked = (i == 3u);
                LNV_CHECK_OK(lnv_ui_command_create(ui, &cd, &c[i]));
                if (i == 5u) lnv_ui_command_set_enabled(ui, c[i], false);
            }
            for (i = 0u; i < 4u; ++i) {
                tbi[i].kind = LNV_TOOLBAR_ITEM_COMMAND;
                tbi[i].command_name = k_names[i];
            }
            tbi[4].kind = LNV_TOOLBAR_ITEM_SEPARATOR;
            for (i = 4u; i < 14u; ++i) {
                tbi[i + 1u].kind = LNV_TOOLBAR_ITEM_COMMAND;
                tbi[i + 1u].command_name = k_names[i];
            }
            LNV_CHECK_OK(lnv_tool_bar_set_items(ui, tb, tbi, 15u));
        }
    }

    memset(sbs, 0, sizeof(sbs));
    sbs[0].section_id = "msg"; sbs[0].kind = LNV_STATUS_SECTION_TEXT;
    sbs[0].text_utf8 = "Ready"; sbs[0].align = LNV_STATUS_ALIGN_START; sbs[0].priority = 10; sbs[0].visible = true;
    sbs[1].section_id = "sp"; sbs[1].kind = LNV_STATUS_SECTION_TEXT;
    sbs[1].text_utf8 = ""; sbs[1].flex = 1.0f; sbs[1].visible = true;
    sbs[2].section_id = "prog"; sbs[2].kind = LNV_STATUS_SECTION_PROGRESS;
    sbs[2].text_utf8 = "Sync"; sbs[2].align = LNV_STATUS_ALIGN_END; sbs[2].priority = 8; sbs[2].visible = true;
    sbs[3].section_id = "enc"; sbs[3].kind = LNV_STATUS_SECTION_TEXT;
    sbs[3].text_utf8 = "UTF-8"; sbs[3].align = LNV_STATUS_ALIGN_END; sbs[3].priority = 9; sbs[3].visible = true;
    LNV_CHECK_OK(lnv_status_bar_set_sections(ui, sb, sbs, 4u));
    LNV_CHECK_OK(lnv_status_bar_set_progress(ui, sb, "prog", 0.6f, false, true));

    fi.width = dip_w;
    fi.height = dip_h;
    fi.content_scale = scale;
    fi.time_ns = 16000000LL;
    LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(ui));

    LNV_REQUIRE(lnv_gpu_begin_frame(dev, NULL) == LNV_OK);
    memset(&rt_target, 0, sizeof(rt_target));
    rt_target.size = (uint32_t)sizeof(rt_target);
    rt_target.texture = tex;
    rt_target.load = LNV_GPU_LOAD_CLEAR;
    rt_target.clear_color = (variant == 1u) ? lnv_color8(24u, 26u, 32u, 255u) : lnv_color8(240u, 242u, 246u, 255u);
    rt_target.content_scale = scale;
    rt_target.time_ns = fi.time_ns;
    LNV_REQUIRE(lnv_render2d_begin(r2d, &rt_target, &canvas) == LNV_OK);
    LNV_CHECK_OK(lnv_ui_draw(ui, canvas));
    LNV_CHECK_OK(lnv_render2d_end(r2d, canvas, NULL));
    {
        LnvGpuCommandBuffer *cmd = NULL;
        LnvGpuTextureRegion reg;
        LNV_REQUIRE(lnv_gpu_acquire_command_buffer(dev, &cmd) == LNV_OK);
        memset(&reg, 0, sizeof(reg));
        reg.width = W;
        reg.height = H;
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
        LNV_REQUIRE(lnv_gpu_buffer_read(dev, readback, 0u, raw, total_bytes) == LNV_OK);
        for (y = 0u; y < H; ++y) {
            memcpy(rgba + (size_t)y * (size_t)W * 4u, raw + (size_t)y * row_bytes, (size_t)W * 4u);
        }
        free(raw);
    }

    if (!golden_check(ui_g_backend_name(backend), scene_name, rgba, W, H, msg, sizeof(msg))) {
        lnv_test_failf(__FILE__, __LINE__, "%s", msg);
    }
    free(rgba);

    lnv_ui_destroy(ui);
    if (theme != NULL) lnv_theme_release(theme);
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

static void ui_g_run_command_palette_scene(LnvGpuBackend backend, uint32_t variant)
{
    /* variant: 0=Light 100% LTR, 1=Dark 100% LTR, 2=Light 100% RTL. */
    const uint32_t W = 640u;
    const uint32_t H = 280u;
    const char *scene_name = (variant == 1u) ? "ui_command_palette_dark"
                           : (variant == 2u) ? "ui_command_palette_rtl"
                                             : "ui_command_palette";
    LnvContext *ctx = NULL;
    LnvTheme *theme = NULL;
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
    LnvRender2DTarget rt_target;
    LnvCanvas *canvas = NULL;
    LnvNode root, pal;
    LnvCommand c[5];
    LnvCommandDesc cd;
    LnvKeyChord ch;
    size_t row_bytes, total_bytes;
    unsigned char *rgba = NULL;
    char msg[256];
    uint32_t i;

    static const char *k_names[5] = { "cmd.save", "cmd.saveas", "cmd.autosave", "cmd.find", "cmd.dis" };
    static const char *k_labels[5] = { "&Save File", "Save As...", "Auto Save", "Save Workspace", "Save Disabled" };
    static const char *k_cats[5] = { "File", "File", "Settings", "Workspace", "File" };
    static const char *k_icons[5] = { "check", "list", "settings", "search", "warning" };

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

    row_bytes = (((size_t)W * 4u) + 255u) & ~(size_t)255u;
    total_bytes = row_bytes * (size_t)H;
    memset(&bd, 0, sizeof(bd));
    bd.size = (uint32_t)sizeof(bd);
    bd.byte_size = (uint64_t)total_bytes;
    bd.usage = LNV_GPU_BUFFER_COPY_DST;
    bd.memory = LNV_GPU_MEMORY_READBACK;
    LNV_REQUIRE(lnv_gpu_buffer_create(dev, &bd, NULL, &readback) == LNV_OK);

    LNV_REQUIRE(lnv_theme_create_builtin(ctx, (variant == 1u) ? LNV_BUILTIN_THEME_DARK : LNV_BUILTIN_THEME_LIGHT,
                                         NULL, &theme) == LNV_OK);
    ud.theme = theme;
    ud.render2d = r2d;
    ud.text = te;
    ud.fonts = fc;
    LNV_REQUIRE(lnv_ui_create(ctx, &ud, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(
                    ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED | LNV_WIDGETS_PRO) == LNV_OK);

    root = lnv_ui_root(ui);
    if (variant == 2u) {
        LNV_CHECK_OK(lnv_node_set_enum(ui, root, LNV_PROP_DIRECTION, 2u)); /* RTL */
    }
    for (i = 0u; i < 5u; ++i) {
        cd = lnv_command_desc_default();
        cd.execute = ui_g_wb_noop_cmd_;
        cd.name = k_names[i];
        cd.label = k_labels[i];
        cd.category = k_cats[i];
        cd.icon_name = k_icons[i];
        LNV_CHECK_OK(lnv_ui_command_create(ui, &cd, &c[i]));
        if (i == 4u) lnv_ui_command_set_enabled(ui, c[i], false);
    }
    memset(&ch, 0, sizeof(ch));
    ch.first.key = (LnvKey)'s'; ch.first.mods = LNV_MOD_CTRL;
    LNV_CHECK_OK(lnv_ui_keymap_set_user(ui, "cmd.save", &ch, 1u));
    ch.first.mods = LNV_MOD_CTRL | LNV_MOD_SHIFT;
    LNV_CHECK_OK(lnv_ui_keymap_set_user(ui, "cmd.saveas", &ch, 1u));

    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COMMAND_PALETTE, &pal) == LNV_OK);
    fi.width = (float)W; fi.height = (float)H; fi.content_scale = 1.0f; fi.time_ns = 16000000LL;
    LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(ui));
    LNV_CHECK_OK(lnv_command_palette_open(ui, pal, LNV_VIEWPORT_MAIN, "save"));
    fi.time_ns = 32000000LL;
    LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(ui));

    LNV_REQUIRE(lnv_gpu_begin_frame(dev, NULL) == LNV_OK);
    memset(&rt_target, 0, sizeof(rt_target));
    rt_target.size = (uint32_t)sizeof(rt_target);
    rt_target.texture = tex;
    rt_target.load = LNV_GPU_LOAD_CLEAR;
    rt_target.clear_color = (variant == 1u) ? lnv_color8(24u, 26u, 32u, 255u) : lnv_color8(240u, 242u, 246u, 255u);
    rt_target.content_scale = 1.0f;
    rt_target.time_ns = fi.time_ns;
    LNV_REQUIRE(lnv_render2d_begin(r2d, &rt_target, &canvas) == LNV_OK);
    LNV_CHECK_OK(lnv_ui_draw(ui, canvas));
    LNV_CHECK_OK(lnv_render2d_end(r2d, canvas, NULL));
    {
        LnvGpuCommandBuffer *cmd = NULL;
        LnvGpuTextureRegion reg;
        LNV_REQUIRE(lnv_gpu_acquire_command_buffer(dev, &cmd) == LNV_OK);
        memset(&reg, 0, sizeof(reg));
        reg.width = W; reg.height = H;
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
        LNV_REQUIRE(lnv_gpu_buffer_read(dev, readback, 0u, raw, total_bytes) == LNV_OK);
        for (y = 0u; y < H; ++y) {
            memcpy(rgba + (size_t)y * (size_t)W * 4u, raw + (size_t)y * row_bytes, (size_t)W * 4u);
        }
        free(raw);
    }

    if (!golden_check(ui_g_backend_name(backend), scene_name, rgba, W, H, msg, sizeof(msg))) {
        lnv_test_failf(__FILE__, __LINE__, "%s", msg);
    }
    free(rgba);
    LNV_CHECK_OK(lnv_command_palette_close(ui, pal));
    lnv_node_destroy(ui, pal);
    lnv_ui_destroy(ui);
    if (theme != NULL) lnv_theme_release(theme);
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

static void ui_g_run_doc_tabs_scene(LnvGpuBackend backend)
{
    const uint32_t W = 640u;
    const uint32_t H = 360u;
    LnvContext *ctx = NULL;
    LnvTheme *theme = NULL;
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
    LnvRender2DTarget rt_target;
    LnvCanvas *canvas = NULL;
    LnvNode root, col, tv, dock;
    LnvEvent ev;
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

    row_bytes = (((size_t)W * 4u) + 255u) & ~(size_t)255u;
    total_bytes = row_bytes * (size_t)H;
    memset(&bd, 0, sizeof(bd));
    bd.size = (uint32_t)sizeof(bd);
    bd.byte_size = (uint64_t)total_bytes;
    bd.usage = LNV_GPU_BUFFER_COPY_DST;
    bd.memory = LNV_GPU_MEMORY_READBACK;
    LNV_REQUIRE(lnv_gpu_buffer_create(dev, &bd, NULL, &readback) == LNV_OK);

    LNV_REQUIRE(lnv_theme_create_builtin(ctx, LNV_BUILTIN_THEME_LIGHT, NULL, &theme) == LNV_OK);
    ud.theme = theme;
    ud.render2d = r2d;
    ud.text = te;
    ud.fonts = fc;
    LNV_REQUIRE(lnv_ui_create(ctx, &ud, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(
                    ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED | LNV_WIDGETS_PRO) == LNV_OK);

    root = lnv_ui_root(ui);
    LNV_CHECK_OK(lnv_node_set_string(ui, root, LNV_PROP_FONT_FAMILY, "IBM Plex Sans"));
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COLUMN, &col) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_float(ui, col, LNV_PROP_GAP, 8.0f));
    {
        LnvValue pv;
        memset(&pv, 0, sizeof(pv));
        pv.type = LNV_VALUE_THICKNESS;
        pv.u.thickness = lnv_thickness_all(10.0f);
        LNV_CHECK_OK(lnv_node_set(ui, col, LNV_PROP_PADDING, &pv));
    }
    LNV_CHECK_OK(lnv_node_append(ui, root, col));

    /* Top: TabView (MRU mode) showing pinned, pinned+dirty, closable+dirty, normal, and unclosable+dirty tabs. */
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TAB_VIEW, &tv) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(ui, tv, LNV_PROP_WIDTH, lnv_length_dp(620.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, tv, LNV_PROP_HEIGHT, lnv_length_dp(224.0f)));
    LNV_CHECK_OK(lnv_node_set_enum(ui, tv, LNV_PROP_TAB_SWITCH_MODE, LNV_PROP_TAB_SWITCH_MODE_MRU));
    LNV_CHECK_OK(lnv_node_append(ui, col, tv));
    {
        static const struct {
            const char *title;
            const char *icon;
            bool closable;
            bool pinned;
            bool dirty;
        } k_tabs[5] = {
            {"styles.lnvl", "palette", true,  false, true},
            {"README.md",   "info",    true,  true,  false},
            {"main.c",      "code",    true,  true,  true},
            {"notes.md",    "list",    true,  false, false},
            {"log.txt",     "grid",    false, false, true},
        };
        for (i = 0u; i < 5u; ++i) {
            LnvNode p = {0u};
            LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PANEL, &p) == LNV_OK);
            LNV_CHECK_OK(lnv_node_set_string(ui, p, LNV_PROP_TAB_VIEW_TITLE, k_tabs[i].title));
            LNV_CHECK_OK(lnv_node_set_string(ui, p, LNV_PROP_TAB_VIEW_ICON_NAME, k_tabs[i].icon));
            LNV_CHECK_OK(lnv_node_set_bool(ui, p, LNV_PROP_TAB_VIEW_CLOSABLE, k_tabs[i].closable));
            if (k_tabs[i].pinned) LNV_CHECK_OK(lnv_node_set_bool(ui, p, LNV_PROP_TAB_VIEW_PINNED, true));
            if (k_tabs[i].dirty) LNV_CHECK_OK(lnv_node_set_bool(ui, p, LNV_PROP_TAB_VIEW_DIRTY, true));
            LNV_CHECK_OK(lnv_node_append(ui, tv, p));
        }
        /* Visit main.c (2) then styles.lnvl (0) so MRU Ctrl+Tab highlights main.c (index 1). */
        LNV_CHECK_OK(lnv_node_set_int(ui, tv, LNV_PROP_SELECTED_INDEX, 2));
    }

    /* Bottom: DockSpace showing pinned, pinned+dirty, dirty+active, and right-split Output panel. */
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_DOCK_SPACE, &dock) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(ui, dock, LNV_PROP_WIDTH, lnv_length_dp(620.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, dock, LNV_PROP_HEIGHT, lnv_length_dp(108.0f)));
    LNV_CHECK_OK(lnv_node_append(ui, col, dock));
    {
        static const struct {
            const char *id;
            const char *title;
            bool pinned;
            bool dirty;
            LnvDockDropZone zone;
            const char *anchor;
        } k_panels[4] = {
            {"spec",  "Spec",   true,  false, LNV_DOCK_DROP_CENTER, NULL},
            {"app_c", "app.c",  true,  true,  LNV_DOCK_DROP_CENTER, "spec"},
            {"ui_c",  "ui.c",   false, true,  LNV_DOCK_DROP_CENTER, "spec"},
            {"out",   "Output", false, false, LNV_DOCK_DROP_RIGHT,  "spec"},
        };
        for (i = 0u; i < 4u; ++i) {
            LnvNode body = {0u}, txt = {0u};
            LnvDockPanelDesc pd = lnv_dock_panel_desc_default();
            LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PANEL, &body) == LNV_OK);
            LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TEXT, &txt) == LNV_OK);
            LNV_CHECK_OK(lnv_node_set_string(ui, txt, LNV_PROP_TEXT, k_panels[i].title));
            LNV_CHECK_OK(lnv_node_append(ui, body, txt));
            pd.panel_id = k_panels[i].id;
            pd.title_utf8 = k_panels[i].title;
            pd.content = body;
            pd.pinned = k_panels[i].pinned;
            pd.dirty = k_panels[i].dirty;
            LNV_CHECK_OK(lnv_dock_space_add_panel(ui, dock, &pd, k_panels[i].anchor, k_panels[i].zone, 0.30f));
        }
        LNV_CHECK_OK(lnv_dock_space_activate_panel(ui, dock, "ui_c"));
    }

    fi.width = (float)W; fi.height = (float)H; fi.content_scale = 1.0f; fi.time_ns = 16000000LL;
    LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(ui));

    /* Switch TabView to styles.lnvl (0), focus TabView, hold Ctrl+Tab past 150ms so MRU popup renders! */
    LNV_CHECK_OK(lnv_node_set_int(ui, tv, LNV_PROP_SELECTED_INDEX, 0));
    LNV_CHECK_OK(lnv_node_focus(ui, tv, LNV_FOCUS_PROGRAM));
    fi.time_ns = 32000000LL;
    LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(ui));

    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_KEY_DOWN;
    ev.timestamp_ns = fi.time_ns;
    ev.u.key.key = LNV_KEY_TAB;
    ev.u.key.mods = LNV_MOD_CTRL;
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    fi.time_ns = 200000000LL; /* 168ms > 150ms delay -> MRU popup open */
    LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(ui));

    LNV_REQUIRE(lnv_gpu_begin_frame(dev, NULL) == LNV_OK);
    memset(&rt_target, 0, sizeof(rt_target));
    rt_target.size = (uint32_t)sizeof(rt_target);
    rt_target.texture = tex;
    rt_target.load = LNV_GPU_LOAD_CLEAR;
    rt_target.clear_color = lnv_color8(240u, 242u, 246u, 255u);
    rt_target.content_scale = 1.0f;
    rt_target.time_ns = fi.time_ns;
    LNV_REQUIRE(lnv_render2d_begin(r2d, &rt_target, &canvas) == LNV_OK);
    LNV_CHECK_OK(lnv_ui_draw(ui, canvas));
    LNV_CHECK_OK(lnv_render2d_end(r2d, canvas, NULL));
    {
        LnvGpuCommandBuffer *cmd = NULL;
        LnvGpuTextureRegion reg;
        LNV_REQUIRE(lnv_gpu_acquire_command_buffer(dev, &cmd) == LNV_OK);
        memset(&reg, 0, sizeof(reg));
        reg.width = W; reg.height = H;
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
        LNV_REQUIRE(lnv_gpu_buffer_read(dev, readback, 0u, raw, total_bytes) == LNV_OK);
        for (y = 0u; y < H; ++y) {
            memcpy(rgba + (size_t)y * (size_t)W * 4u, raw + (size_t)y * row_bytes, (size_t)W * 4u);
        }
        free(raw);
    }

    if (!golden_check(ui_g_backend_name(backend), "ui_doc_tabs", rgba, W, H, msg, sizeof(msg))) {
        lnv_test_failf(__FILE__, __LINE__, "%s", msg);
    }
    free(rgba);
    lnv_ui_destroy(ui);
    if (theme != NULL) lnv_theme_release(theme);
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

typedef struct UiGFadeListModel_ {
    LnvListModel base;
    uint32_t count;
} UiGFadeListModel_;

static uint32_t ui_g_fade_lm_count_(const LnvListModel *m) { return ((const UiGFadeListModel_ *)m)->count; }
static LnvResult ui_g_fade_lm_sub_(LnvListModel *m, LnvListModelChangedFn fn, void *u, uint64_t *tok)
{
    (void)m; (void)fn; (void)u;
    if (tok != NULL) *tok = 1u;
    return LNV_OK;
}
static void ui_g_fade_lm_unsub_(LnvListModel *m, uint64_t tok) { (void)m; (void)tok; }
static const LnvListModelVtbl g_ui_g_fade_lm_vtbl_ = {
    (uint32_t)sizeof(LnvListModelVtbl), ui_g_fade_lm_count_, NULL, NULL, NULL, ui_g_fade_lm_sub_, ui_g_fade_lm_unsub_
};

static LnvResult ui_g_fade_lv_create_(LnvUi *ui, uint32_t vt, void *u, LnvNode *out)
{
    LnvNode row, txt;
    (void)vt; (void)u;
    if (lnv_node_create(ui, LNV_WIDGET_ROW, &row) != LNV_OK) return LNV_ERR_OUT_OF_MEMORY;
    if (lnv_node_create(ui, LNV_WIDGET_TEXT, &txt) != LNV_OK) { lnv_node_destroy(ui, row); return LNV_ERR_OUT_OF_MEMORY; }
    (void)lnv_node_append(ui, row, txt);
    *out = row;
    return LNV_OK;
}

static void ui_g_fade_lv_bind_(LnvUi *ui, LnvNode item, const LnvListModel *m, uint32_t idx, void *u)
{
    LnvNode txt = lnv_node_first_child(ui, item);
    LnvValue bg;
    char label[32];
    (void)m; (void)u;
    bg = lnv_value_brush(lnv_paint_solid((idx & 1u) != 0u ? lnv_color8(236u, 242u, 250u, 255u) : lnv_color8(255u, 255u, 255u, 255u)));
    (void)lnv_node_set(ui, item, LNV_PROP_BACKGROUND, &bg);
    (void)snprintf(label, sizeof(label), "Item %02u", (unsigned)(idx + 1u));
    if (txt.id != 0u) (void)lnv_node_set_string(ui, txt, LNV_PROP_TEXT, label);
}

static LnvResult ui_g_fade_tb_create_(LnvUi *ui, uint32_t col_id, void *u, LnvNode *out)
{
    (void)col_id; (void)u;
    return lnv_node_create(ui, LNV_WIDGET_TEXT, out);
}

static void ui_g_fade_tb_bind_(LnvUi *ui, LnvNode cell, const LnvListModel *m, uint32_t row, uint32_t col_id, void *u)
{
    char label[24];
    (void)m; (void)u;
    (void)snprintf(label, sizeof(label), "R%02u-C%u", (unsigned)(row + 1u), (unsigned)col_id);
    (void)lnv_node_set_string(ui, cell, LNV_PROP_TEXT, label);
}

static LnvMeasureResult ui_g_fade_area_measure_(const LnvWidgetSelf *self, LnvConstraints c)
{
    LnvMeasureResult r;
    (void)self;
    r.size = lnv_vec2(isfinite(c.max_width) ? c.max_width : 120.0f, isfinite(c.max_height) ? c.max_height : 90.0f);
    r.baseline = NAN;
    return r;
}

static void ui_g_fade_area_arrange_(const LnvWidgetSelf *self, LnvRect box)
{
    LnvScrollContent sc = lnv_scroll_content_default();
    sc.area = lnv_rect(box.x, box.y + 18.0f, box.w, fmaxf(0.0f, box.h - 18.0f));
    sc.width = (double)box.w;
    sc.height = 240.0;
    LNV_CHECK_OK(lnv_scroll_area_set_content(self->ui, self->node, &sc, NULL));
}

static void ui_g_fade_area_draw_(const LnvWidgetSelf *self, LnvCanvas *canvas, LnvRect bounds)
{
    LnvScrollState st = lnv_scroll_state_init();
    LnvPaint hdr = lnv_paint_solid(lnv_color8(37u, 99u, 235u, 255u));
    int i;
    lnv_canvas_fill_rect(canvas, lnv_rect(1.0f, 1.0f, fmaxf(0.0f, bounds.w - 2.0f), 17.0f), &hdr);
    if (lnv_scroll_area_state(self->ui, self->node, &st) != LNV_OK) return;
    if (lnv_scroll_area_push_view(self->ui, self->node, canvas) != LNV_OK) return;
    for (i = 0; i < 12; ++i) {
        LnvPaint p = lnv_paint_solid((i & 1) ? lnv_color8(20u, 184u, 166u, 255u) : lnv_color8(245u, 158u, 11u, 255u));
        lnv_canvas_fill_rect(canvas, lnv_rect(st.view.x + 4.0f, st.view.y + (float)(i * 20.0 - st.y) + 2.0f,
                                              fmaxf(0.0f, st.view.w - 8.0f), 16.0f), &p);
    }
    lnv_canvas_pop(canvas);
}

static void ui_g_run_edge_fade_scene(LnvGpuBackend backend)
{
    const uint32_t W = 420u, H = 216u;
    const size_t row_bytes = ((size_t)W * 4u + 255u) & ~(size_t)255u;
    const size_t total_bytes = row_bytes * (size_t)H;
    LnvContext *ctx = NULL;
    LnvGpuDevice *dev = NULL;
    LnvRender2D *r2d = NULL;
    LnvTextEngine *te = NULL;
    LnvFontCollection *fc = NULL;
    LnvTheme *theme = NULL;
    LnvUi *ui = NULL;
    LnvGpuDeviceDesc gd = lnv_gpu_device_desc_default();
    LnvGpuTextureDesc td;
    LnvGpuBufferDesc bd;
    LnvGpuTexture tex = {0u};
    LnvGpuBuffer readback = {0u};
    LnvUiDesc ud = lnv_ui_desc_default();
    LnvFontSource src;
    LnvFontCollectionDesc fcd;
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    LnvRender2DTarget rt_target;
    LnvCanvas *canvas = NULL;
    LnvNode page = {0u}, sv = {0u}, sv_col = {0u}, sa = {0u}, lv = {0u}, tb = {0u}, ta = {0u};
    LnvWidgetClassId sa_cid = 0u;
    UiGFadeListModel_ lm;
    LnvListViewDelegate ldel = lnv_list_view_delegate_default();
    LnvTableCellDelegate bdel = lnv_table_cell_delegate_default();
    LnvTableColumnDesc cols[3];
    LnvValue v;
    void *ttf = NULL;
    size_t ttf_size = 0u;
    unsigned char *rgba = NULL;
    char msg[512];
    int i;
    uint32_t sel_idx = 5u;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    gd.backend = backend;
    gd.flags = ui_g_device_flags(backend);
    LNV_REQUIRE(lnv_gpu_device_create(ctx, &gd, &dev) == LNV_OK);
    LNV_REQUIRE(lnv_render2d_create(dev, NULL, &r2d) == LNV_OK);
    LNV_REQUIRE(lnv_text_engine_create(ctx, NULL, &te) == LNV_OK);
    {
        FILE *fp = fopen(LNV_GOLDEN_FONT_PATH, "rb");
        long fsz;
        LNV_REQUIRE(fp != NULL && fseek(fp, 0, SEEK_END) == 0);
        fsz = ftell(fp);
        LNV_REQUIRE(fsz > 0 && fseek(fp, 0, SEEK_SET) == 0);
        ttf_size = (size_t)fsz;
        ttf = malloc(ttf_size);
        LNV_REQUIRE(ttf != NULL && fread(ttf, 1u, ttf_size, fp) == ttf_size);
        fclose(fp);
    }
    memset(&src, 0, sizeof(src));
    memset(&fcd, 0, sizeof(fcd));
    src.data = (const uint8_t *)ttf;
    src.data_size = ttf_size;
    fcd.size = (uint32_t)sizeof(fcd);
    fcd.sources = &src;
    fcd.source_count = 1u;
    fcd.flags = LNV_FONT_COLLECTION_NO_SYSTEM;
    LNV_REQUIRE(lnv_font_collection_create(te, &fcd, &fc) == LNV_OK);

    memset(&td, 0, sizeof(td));
    td.size = (uint32_t)sizeof(td);
    td.width = W; td.height = H;
    td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_COPY_SRC;
    LNV_REQUIRE(lnv_gpu_texture_create(dev, &td, NULL, &tex) == LNV_OK);
    memset(&bd, 0, sizeof(bd));
    bd.size = (uint32_t)sizeof(bd);
    bd.byte_size = (uint64_t)total_bytes;
    bd.usage = LNV_GPU_BUFFER_COPY_DST;
    bd.memory = LNV_GPU_MEMORY_READBACK;
    LNV_REQUIRE(lnv_gpu_buffer_create(dev, &bd, NULL, &readback) == LNV_OK);

    LNV_REQUIRE(lnv_theme_create_builtin(ctx, LNV_BUILTIN_THEME_LIGHT, NULL, &theme) == LNV_OK);
    ud.render2d = r2d;
    ud.text = te;
    ud.fonts = fc;
    LNV_REQUIRE(lnv_ui_create(ctx, &ud, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED | LNV_WIDGETS_PRO) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_widget_scroll_area(ui) == LNV_OK);
    LNV_CHECK_OK(lnv_ui_set_theme(ui, theme));
    LNV_CHECK_OK(lnv_node_set_string(ui, lnv_ui_root(ui), LNV_PROP_FONT_FAMILY, "IBM Plex Sans"));

    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_ABSOLUTE, &page) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, lnv_ui_root(ui), page) == LNV_OK);

    /* 1. ScrollView (middle: both top & bottom fade; border + classic scrollbar stay crisp). */
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_SCROLL_VIEW, &sv) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(ui, page, sv));
    LNV_CHECK_OK(lnv_node_set_length(ui, sv, LNV_PROP_ABSOLUTE_LEFT, lnv_length_dp(10.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, sv, LNV_PROP_ABSOLUTE_TOP, lnv_length_dp(10.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, sv, LNV_PROP_WIDTH, lnv_length_dp(126.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, sv, LNV_PROP_HEIGHT, lnv_length_dp(94.0f)));
    v = lnv_value_brush(lnv_paint_solid(lnv_color8(255u, 255u, 255u, 255u)));
    LNV_CHECK_OK(lnv_node_set(ui, sv, LNV_PROP_BACKGROUND, &v));
    v = lnv_value_thickness(lnv_thickness_all(1.0f));
    LNV_CHECK_OK(lnv_node_set(ui, sv, LNV_PROP_BORDER_THICKNESS, &v));
    v = lnv_value_brush(lnv_paint_solid(lnv_color8(180u, 190u, 205u, 255u)));
    LNV_CHECK_OK(lnv_node_set(ui, sv, LNV_PROP_BORDER_BRUSH, &v));
    LNV_CHECK_OK(lnv_node_set_enum(ui, sv, LNV_PROP_SCROLL_BAR_STYLE, LNV_PROP_SCROLL_BAR_STYLE_CLASSIC));
    LNV_CHECK_OK(lnv_node_set_float(ui, sv, LNV_PROP_EDGE_FADE, 22.0f));
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COLUMN, &sv_col) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_float(ui, sv_col, LNV_PROP_GAP, 4.0f));
    LNV_CHECK_OK(lnv_node_append(ui, sv, sv_col));
    for (i = 0; i < 12; ++i) {
        LnvNode band = {0u};
        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PANEL, &band) == LNV_OK);
        LNV_CHECK_OK(lnv_node_set_length(ui, band, LNV_PROP_HEIGHT, lnv_length_dp(16.0f)));
        v = lnv_value_brush(lnv_paint_solid((i & 1) ? lnv_color8(99u, 102u, 241u, 255u) : lnv_color8(236u, 72u, 153u, 255u)));
        LNV_CHECK_OK(lnv_node_set(ui, band, LNV_PROP_BACKGROUND, &v));
        LNV_CHECK_OK(lnv_node_append(ui, sv_col, band));
    }

    /* 2. Custom ScrollArea (at start y=0: top crisp, bottom fades, custom header crisp). */
    {
        LnvWidgetCallbacks cb = lnv_widget_callbacks_init();
        LnvWidgetClassDesc d = lnv_widget_class_desc_default();
        cb.measure = ui_g_fade_area_measure_;
        cb.arrange = ui_g_fade_area_arrange_;
        cb.draw = ui_g_fade_area_draw_;
        d.name = "GoldenFadeArea";
        d.base = "ScrollArea";
        d.callbacks = &cb;
        LNV_REQUIRE(lnv_ui_register_widget(ui, &d, &sa_cid) == LNV_OK);
    }
    LNV_REQUIRE(lnv_node_create(ui, sa_cid, &sa) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(ui, page, sa));
    LNV_CHECK_OK(lnv_node_set_length(ui, sa, LNV_PROP_ABSOLUTE_LEFT, lnv_length_dp(10.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, sa, LNV_PROP_ABSOLUTE_TOP, lnv_length_dp(112.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, sa, LNV_PROP_WIDTH, lnv_length_dp(126.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, sa, LNV_PROP_HEIGHT, lnv_length_dp(94.0f)));
    LNV_CHECK_OK(lnv_node_set_enum(ui, sa, LNV_PROP_SCROLL_BAR_STYLE, LNV_PROP_SCROLL_BAR_STYLE_CLASSIC));
    LNV_CHECK_OK(lnv_node_set_float(ui, sa, LNV_PROP_EDGE_FADE, 22.0f));

    /* 3. ListView (middle: rows + selection fade together in one layer). */
    lm.base.vtbl = &g_ui_g_fade_lm_vtbl_;
    lm.count = 20u;
    ldel.create_item = ui_g_fade_lv_create_;
    ldel.bind_item = ui_g_fade_lv_bind_;
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_LIST_VIEW, &lv) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(ui, page, lv));
    LNV_CHECK_OK(lnv_node_set_length(ui, lv, LNV_PROP_ABSOLUTE_LEFT, lnv_length_dp(146.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, lv, LNV_PROP_ABSOLUTE_TOP, lnv_length_dp(10.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, lv, LNV_PROP_WIDTH, lnv_length_dp(126.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, lv, LNV_PROP_HEIGHT, lnv_length_dp(196.0f)));
    LNV_CHECK_OK(lnv_node_set_float(ui, lv, LNV_PROP_ITEM_EXTENT, 22.0f));
    LNV_CHECK_OK(lnv_node_set_float(ui, lv, LNV_PROP_EDGE_FADE, 24.0f));
    LNV_CHECK_OK(lnv_list_view_set_delegate(ui, lv, &ldel));
    LNV_CHECK_OK(lnv_list_view_set_model(ui, lv, &lm.base));
    LNV_CHECK_OK(lnv_list_view_set_selection(ui, lv, &sel_idx, 1u));

    /* 4. TableView (middle: crisp sticky header above faded body). */
    for (i = 0; i < 3; ++i) {
        cols[i] = lnv_table_column_desc_default();
        cols[i].column_id = (uint32_t)(i + 1);
        cols[i].title_utf8 = i == 0 ? "Col A" : i == 1 ? "Col B" : "Col C";
        cols[i].width_dip = 68.0f;
    }
    bdel.create_cell = ui_g_fade_tb_create_;
    bdel.bind_cell = ui_g_fade_tb_bind_;
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TABLE_VIEW, &tb) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(ui, page, tb));
    LNV_CHECK_OK(lnv_node_set_length(ui, tb, LNV_PROP_ABSOLUTE_LEFT, lnv_length_dp(282.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, tb, LNV_PROP_ABSOLUTE_TOP, lnv_length_dp(10.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, tb, LNV_PROP_WIDTH, lnv_length_dp(128.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, tb, LNV_PROP_HEIGHT, lnv_length_dp(94.0f)));
    LNV_CHECK_OK(lnv_node_set_float(ui, tb, LNV_PROP_ROW_HEIGHT, 20.0f));
    LNV_CHECK_OK(lnv_node_set_float(ui, tb, LNV_PROP_HEADER_HEIGHT, 22.0f));
    LNV_CHECK_OK(lnv_node_set_float(ui, tb, LNV_PROP_EDGE_FADE, 20.0f));
    LNV_CHECK_OK(lnv_table_view_set_columns(ui, tb, cols, 3u));
    LNV_CHECK_OK(lnv_table_view_set_delegate(ui, tb, &bdel));
    LNV_CHECK_OK(lnv_table_view_set_model(ui, tb, &lm.base));

    /* 5. TextArea (middle: faded lines top & bottom, crisp border + scrollbar). */
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TEXT_AREA, &ta) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(ui, page, ta));
    LNV_CHECK_OK(lnv_node_set_length(ui, ta, LNV_PROP_ABSOLUTE_LEFT, lnv_length_dp(282.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, ta, LNV_PROP_ABSOLUTE_TOP, lnv_length_dp(112.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, ta, LNV_PROP_WIDTH, lnv_length_dp(128.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, ta, LNV_PROP_HEIGHT, lnv_length_dp(94.0f)));
    LNV_CHECK_OK(lnv_node_set_enum(ui, ta, LNV_PROP_SCROLL_BAR_STYLE, LNV_PROP_SCROLL_BAR_STYLE_CLASSIC));
    LNV_CHECK_OK(lnv_node_set_float(ui, ta, LNV_PROP_EDGE_FADE, 20.0f));
    {
        static const char k_txt[] =
            "Line 01 alpha\nLine 02 beta\nLine 03 gamma\nLine 04 delta\nLine 05 epsilon\n"
            "Line 06 zeta\nLine 07 eta\nLine 08 theta\nLine 09 iota\nLine 10 kappa\n"
            "Line 11 lambda\nLine 12 mu\n";
        LNV_CHECK_OK(lnv_text_area_set_text(ui, ta, k_txt, sizeof(k_txt) - 1u));
    }

    fi.width = (float)W; fi.height = (float)H; fi.content_scale = 1.0f; fi.time_ns = 16000000LL;
    LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(ui));

    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_POINT;
    v.u.vec2 = lnv_vec2(0.0f, 56.0f);
    LNV_CHECK_OK(lnv_node_set(ui, sv, LNV_PROP_SCROLL_OFFSET, &v));
    v.u.vec2 = lnv_vec2(0.0f, 66.0f);
    LNV_CHECK_OK(lnv_node_set(ui, lv, LNV_PROP_SCROLL_OFFSET, &v));
    v.u.vec2 = lnv_vec2(30.0f, 50.0f);
    LNV_CHECK_OK(lnv_node_set(ui, tb, LNV_PROP_SCROLL_OFFSET, &v));
    LNV_CHECK_OK(lnv_text_area_scroll_to_line(ui, ta, 4u));

    fi.time_ns = 32000000LL;
    LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(ui));

    LNV_REQUIRE(lnv_gpu_begin_frame(dev, NULL) == LNV_OK);
    memset(&rt_target, 0, sizeof(rt_target));
    rt_target.size = (uint32_t)sizeof(rt_target);
    rt_target.texture = tex;
    rt_target.load = LNV_GPU_LOAD_CLEAR;
    rt_target.clear_color = lnv_color8(240u, 242u, 246u, 255u);
    rt_target.content_scale = 1.0f;
    rt_target.time_ns = fi.time_ns;
    LNV_REQUIRE(lnv_render2d_begin(r2d, &rt_target, &canvas) == LNV_OK);
    LNV_CHECK_OK(lnv_ui_draw(ui, canvas));
    LNV_CHECK_OK(lnv_render2d_end(r2d, canvas, NULL));
    {
        LnvGpuCommandBuffer *cmd = NULL;
        LnvGpuTextureRegion reg;
        LNV_REQUIRE(lnv_gpu_acquire_command_buffer(dev, &cmd) == LNV_OK);
        memset(&reg, 0, sizeof(reg));
        reg.width = W; reg.height = H;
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

    if (!golden_check(ui_g_backend_name(backend), "ui_edge_fade_light_100", rgba, W, H, msg, sizeof(msg))) {
        lnv_test_failf(__FILE__, __LINE__, "%s", msg);
    }
    free(rgba);
    LNV_CHECK_OK(lnv_list_view_set_model(ui, lv, NULL));
    LNV_CHECK_OK(lnv_table_view_set_model(ui, tb, NULL));
    lnv_ui_destroy(ui);
    lnv_theme_release(theme);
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

/* RFC-0046 §10 #7: motion golden scenes (half-enter, half-exit, half-resize, half-fly; Light & Dark each). */
static void ui_g_run_motion_scene(LnvGpuBackend backend, uint32_t variant)
{
    static const char *const k_names[8] = {
        "ui_motion_enter_light", "ui_motion_enter_dark",
        "ui_motion_exit_light",  "ui_motion_exit_dark",
        "ui_motion_resize_light","ui_motion_resize_dark",
        "ui_motion_fly_light",   "ui_motion_fly_dark",
    };
    const uint32_t W = 384u, H = 224u;
    const bool dark = (variant & 1u) != 0u;
    const uint32_t kind = variant / 2u; /* 0=enter, 1=exit, 2=resize, 3=fly */
    LnvContext *ctx = NULL;
    LnvGpuDevice *dev = NULL;
    LnvRender2D *r2d = NULL;
    LnvTextEngine *te = NULL;
    LnvFontCollection *fc = NULL;
    LnvTheme *theme = NULL;
    LnvUi *ui = NULL;
    LnvGpuTexture tex = {0u};
    LnvGpuBuffer readback = {0u};
    LnvGpuDeviceDesc gd = lnv_gpu_device_desc_default();
    LnvGpuTextureDesc td;
    LnvGpuBufferDesc bd;
    LnvUiDesc ud = lnv_ui_desc_default();
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    LnvNode root, page;
    void *ttf = NULL;
    size_t ttf_size = 0u, row_bytes = (((size_t)W * 4u) + 255u) & ~(size_t)255u, total_bytes = row_bytes * (size_t)H;
    unsigned char *rgba = NULL;
    char msg[256];
    LnvColor8 clear_col = dark ? lnv_color8(24u, 26u, 32u, 255u) : lnv_color8(242u, 244u, 248u, 255u);
    LnvColor8 c_acc = dark ? lnv_color8(86u, 156u, 255u, 255u) : lnv_color8(37u, 99u, 235u, 255u);
    LnvColor8 c_teal = dark ? lnv_color8(45u, 212u, 191u, 255u) : lnv_color8(13u, 148u, 136u, 255u);
    LnvColor8 c_rose = dark ? lnv_color8(251u, 113u, 133u, 255u) : lnv_color8(225u, 29u, 72u, 255u);
    LnvColor8 c_amber = dark ? lnv_color8(251u, 191u, 36u, 255u) : lnv_color8(217u, 119u, 6u, 255u);
    LnvValue v_dur, v_stag, v_rad, v_true = lnv_value_bool(true);
    int64_t now = 1000000000LL;

    memset(&v_dur, 0, sizeof(v_dur)); v_dur.type = LNV_VALUE_DURATION; v_dur.u.duration_ns = 300000000LL;
    memset(&v_stag, 0, sizeof(v_stag)); v_stag.type = LNV_VALUE_DURATION; v_stag.u.duration_ns = 50000000LL;
    memset(&v_rad, 0, sizeof(v_rad)); v_rad.type = LNV_VALUE_CORNER_RADII; v_rad.u.radii = lnv_corner_radii(10.0f);

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    gd.backend = backend; gd.flags = ui_g_device_flags(backend);
    LNV_REQUIRE(lnv_gpu_device_create(ctx, &gd, &dev) == LNV_OK);
    LNV_REQUIRE(lnv_render2d_create(dev, NULL, &r2d) == LNV_OK);
    LNV_REQUIRE(lnv_text_engine_create(ctx, NULL, &te) == LNV_OK);
    {
        FILE *fp = fopen(LNV_GOLDEN_FONT_PATH, "rb");
        long fsz;
        LNV_REQUIRE(fp != NULL && fseek(fp, 0, SEEK_END) == 0);
        fsz = ftell(fp);
        LNV_REQUIRE(fsz > 0 && fseek(fp, 0, SEEK_SET) == 0);
        ttf_size = (size_t)fsz;
        ttf = malloc(ttf_size);
        LNV_REQUIRE(ttf != NULL && fread(ttf, 1u, ttf_size, fp) == ttf_size);
        fclose(fp);
    }
    {
        LnvFontSource src; LnvFontCollectionDesc fcd;
        memset(&src, 0, sizeof(src)); memset(&fcd, 0, sizeof(fcd));
        src.data = (const uint8_t *)ttf; src.data_size = ttf_size;
        fcd.size = (uint32_t)sizeof(fcd); fcd.sources = &src; fcd.source_count = 1u; fcd.flags = LNV_FONT_COLLECTION_NO_SYSTEM;
        LNV_REQUIRE(lnv_font_collection_create(te, &fcd, &fc) == LNV_OK);
    }
    memset(&td, 0, sizeof(td));
    td.size = (uint32_t)sizeof(td); td.width = W; td.height = H;
    td.format = LNV_GPU_FORMAT_RGBA8_UNORM; td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_COPY_SRC;
    LNV_REQUIRE(lnv_gpu_texture_create(dev, &td, NULL, &tex) == LNV_OK);
    memset(&bd, 0, sizeof(bd));
    bd.size = (uint32_t)sizeof(bd); bd.byte_size = (uint64_t)total_bytes;
    bd.usage = LNV_GPU_BUFFER_COPY_DST; bd.memory = LNV_GPU_MEMORY_READBACK;
    LNV_REQUIRE(lnv_gpu_buffer_create(dev, &bd, NULL, &readback) == LNV_OK);

    LNV_REQUIRE(lnv_theme_create_builtin(ctx, dark ? LNV_BUILTIN_THEME_DARK : LNV_BUILTIN_THEME_LIGHT, NULL, &theme) == LNV_OK);
    ud.theme = theme; ud.render2d = r2d; ud.text = te; ud.fonts = fc;
    LNV_REQUIRE(lnv_ui_create(ctx, &ud, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);
    LNV_REQUIRE(lnv_ui_enable_motion(ui) == LNV_OK);

    root = lnv_ui_root(ui);
    LNV_CHECK_OK(lnv_node_set_string(ui, root, LNV_PROP_FONT_FAMILY, "IBM Plex Sans"));
    LNV_CHECK_OK(lnv_node_set_float(ui, root, LNV_PROP_FONT_SIZE, 13.0f));
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_ABSOLUTE, &page) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(ui, page, LNV_PROP_WIDTH, lnv_length_dp((float)W)));
    LNV_CHECK_OK(lnv_node_set_length(ui, page, LNV_PROP_HEIGHT, lnv_length_dp((float)H)));
    LNV_CHECK_OK(lnv_node_append(ui, root, page));

#define MOT_G_FRAME_(dt_ms) do { \
    LnvRender2DTarget rt_; LnvCanvas *cv_ = NULL; \
    now += (int64_t)(dt_ms) * LNV_NS_PER_MS; \
    fi.width = (float)W; fi.height = (float)H; fi.content_scale = 1.0f; fi.time_ns = now; \
    LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi)); \
    LNV_CHECK_OK(lnv_ui_update(ui)); \
    memset(&rt_, 0, sizeof(rt_)); \
    rt_.size = (uint32_t)sizeof(rt_); rt_.texture = tex; rt_.load = LNV_GPU_LOAD_CLEAR; \
    rt_.clear_color = clear_col; rt_.content_scale = 1.0f; rt_.time_ns = now; \
    LNV_REQUIRE(lnv_gpu_begin_frame(dev, NULL) == LNV_OK); \
    LNV_REQUIRE(lnv_render2d_begin(r2d, &rt_, &cv_) == LNV_OK); \
    LNV_CHECK_OK(lnv_ui_draw(ui, cv_)); \
    LNV_CHECK_OK(lnv_render2d_end(r2d, cv_, NULL)); \
    LNV_REQUIRE(lnv_gpu_end_frame(dev) == LNV_OK); \
    LNV_REQUIRE(lnv_gpu_wait_idle(dev) == LNV_OK); \
} while (0)

    if (kind == 0u) {
        /* Half-enter: 3 staggered cards sliding up + scaling + fading into a visible Row. */
        LnvNode row = {0u}, hdr = {0u};
        LnvColor8 cols[3] = {c_acc, c_teal, c_amber};
        static const char *const k_lbl[3] = {"Card 1", "Card 2", "Card 3"};
        LnvValue vf = lnv_value_flags(0x23u); /* fade | up | scale */
        int i;
        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TEXT, &hdr) == LNV_OK);
        LNV_CHECK_OK(lnv_node_set_string(ui, hdr, LNV_PROP_TEXT, "Half-Enter (Staggered fade+up+scale)"));
        LNV_CHECK_OK(lnv_node_set_length(ui, hdr, LNV_PROP_ABSOLUTE_LEFT, lnv_length_dp(20.0f)));
        LNV_CHECK_OK(lnv_node_set_length(ui, hdr, LNV_PROP_ABSOLUTE_TOP, lnv_length_dp(18.0f)));
        LNV_CHECK_OK(lnv_node_append(ui, page, hdr));

        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_ROW, &row) == LNV_OK);
        LNV_CHECK_OK(lnv_node_set_length(ui, row, LNV_PROP_ABSOLUTE_LEFT, lnv_length_dp(20.0f)));
        LNV_CHECK_OK(lnv_node_set_length(ui, row, LNV_PROP_ABSOLUTE_TOP, lnv_length_dp(60.0f)));
        LNV_CHECK_OK(lnv_node_set_float(ui, row, LNV_PROP_GAP, 14.0f));
        LNV_CHECK_OK(lnv_node_set(ui, row, LNV_PROP_MOTION_STAGGER, &v_stag));
        LNV_CHECK_OK(lnv_node_append(ui, page, row));
        MOT_G_FRAME_(16);

        for (i = 0; i < 3; ++i) {
            LnvNode c = {0u}, t = {0u};
            LnvValue bg = lnv_value_brush(lnv_paint_solid(cols[i]));
            LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PANEL, &c) == LNV_OK);
            LNV_CHECK_OK(lnv_node_set_length(ui, c, LNV_PROP_WIDTH, lnv_length_dp(104.0f)));
            LNV_CHECK_OK(lnv_node_set_length(ui, c, LNV_PROP_HEIGHT, lnv_length_dp(116.0f)));
            LNV_CHECK_OK(lnv_node_set(ui, c, LNV_PROP_BACKGROUND, &bg));
            LNV_CHECK_OK(lnv_node_set(ui, c, LNV_PROP_CORNER_RADIUS, &v_rad));
            LNV_CHECK_OK(lnv_node_set(ui, c, LNV_PROP_ENTER_MOTION, &vf));
            LNV_CHECK_OK(lnv_node_set(ui, c, LNV_PROP_MOTION_DURATION, &v_dur));
            LNV_CHECK_OK(lnv_node_set_float(ui, c, LNV_PROP_MOTION_DISTANCE, 36.0f));
            LNV_CHECK_OK(lnv_node_set_float(ui, c, LNV_PROP_MOTION_SCALE, 0.80f));
            LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TEXT, &t) == LNV_OK);
            LNV_CHECK_OK(lnv_node_set_string(ui, t, LNV_PROP_TEXT, k_lbl[i]));
            LNV_CHECK_OK(lnv_node_set_color(ui, t, LNV_PROP_FOREGROUND, lnv_color8(255u, 255u, 255u, 255u)));
            LNV_CHECK_OK(lnv_node_append(ui, c, t));
            LNV_CHECK_OK(lnv_node_append(ui, row, c));
        }
        MOT_G_FRAME_(16);  /* anchor at t=0 */
        MOT_G_FRAME_(16);
        MOT_G_FRAME_(114); /* halfway through staggered enter! */
    } else if (kind == 1u) {
        /* Half-exit: destroyed card fading/sliding down below live sibling + closed popup with scrim half faded. */
        LnvNode hdr = {0u}, bye = {0u}, live = {0u}, pop = {0u}, bt = {0u}, lt = {0u}, pt = {0u};
        LnvValue vf_dn = lnv_value_flags(0x05u); /* fade | down */
        LnvValue vf_sc = lnv_value_flags(0x21u); /* fade | scale */
        LnvValue bg_r = lnv_value_brush(lnv_paint_solid(c_rose));
        LnvValue bg_a = lnv_value_brush(lnv_paint_solid(c_acc));
        LnvValue bg_t = lnv_value_brush(lnv_paint_solid(c_teal));
        LnvPopupDesc pd = lnv_popup_desc_default();

        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TEXT, &hdr) == LNV_OK);
        LNV_CHECK_OK(lnv_node_set_string(ui, hdr, LNV_PROP_TEXT, "Half-Exit (Destroyed card + popup scrim)"));
        LNV_CHECK_OK(lnv_node_set_length(ui, hdr, LNV_PROP_ABSOLUTE_LEFT, lnv_length_dp(20.0f)));
        LNV_CHECK_OK(lnv_node_set_length(ui, hdr, LNV_PROP_ABSOLUTE_TOP, lnv_length_dp(18.0f)));
        LNV_CHECK_OK(lnv_node_append(ui, page, hdr));

        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PANEL, &bye) == LNV_OK);
        LNV_CHECK_OK(lnv_node_set_length(ui, bye, LNV_PROP_ABSOLUTE_LEFT, lnv_length_dp(24.0f)));
        LNV_CHECK_OK(lnv_node_set_length(ui, bye, LNV_PROP_ABSOLUTE_TOP, lnv_length_dp(60.0f)));
        LNV_CHECK_OK(lnv_node_set_length(ui, bye, LNV_PROP_WIDTH, lnv_length_dp(140.0f)));
        LNV_CHECK_OK(lnv_node_set_length(ui, bye, LNV_PROP_HEIGHT, lnv_length_dp(90.0f)));
        LNV_CHECK_OK(lnv_node_set(ui, bye, LNV_PROP_BACKGROUND, &bg_r));
        LNV_CHECK_OK(lnv_node_set(ui, bye, LNV_PROP_CORNER_RADIUS, &v_rad));
        LNV_CHECK_OK(lnv_node_set(ui, bye, LNV_PROP_EXIT_MOTION, &vf_dn));
        LNV_CHECK_OK(lnv_node_set(ui, bye, LNV_PROP_MOTION_DURATION, &v_dur));
        LNV_CHECK_OK(lnv_node_set_float(ui, bye, LNV_PROP_MOTION_DISTANCE, 44.0f));
        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TEXT, &bt) == LNV_OK);
        LNV_CHECK_OK(lnv_node_set_string(ui, bt, LNV_PROP_TEXT, "Exiting Card"));
        LNV_CHECK_OK(lnv_node_set_color(ui, bt, LNV_PROP_FOREGROUND, lnv_color8(255u, 255u, 255u, 255u)));
        LNV_CHECK_OK(lnv_node_append(ui, bye, bt));
        LNV_CHECK_OK(lnv_node_append(ui, page, bye));

        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PANEL, &live) == LNV_OK);
        LNV_CHECK_OK(lnv_node_set_length(ui, live, LNV_PROP_ABSOLUTE_LEFT, lnv_length_dp(106.0f)));
        LNV_CHECK_OK(lnv_node_set_length(ui, live, LNV_PROP_ABSOLUTE_TOP, lnv_length_dp(96.0f)));
        LNV_CHECK_OK(lnv_node_set_length(ui, live, LNV_PROP_WIDTH, lnv_length_dp(120.0f)));
        LNV_CHECK_OK(lnv_node_set_length(ui, live, LNV_PROP_HEIGHT, lnv_length_dp(84.0f)));
        LNV_CHECK_OK(lnv_node_set(ui, live, LNV_PROP_BACKGROUND, &bg_a));
        LNV_CHECK_OK(lnv_node_set(ui, live, LNV_PROP_CORNER_RADIUS, &v_rad));
        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TEXT, &lt) == LNV_OK);
        LNV_CHECK_OK(lnv_node_set_string(ui, lt, LNV_PROP_TEXT, "Live Sibling"));
        LNV_CHECK_OK(lnv_node_set_color(ui, lt, LNV_PROP_FOREGROUND, lnv_color8(255u, 255u, 255u, 255u)));
        LNV_CHECK_OK(lnv_node_append(ui, live, lt));
        LNV_CHECK_OK(lnv_node_append(ui, page, live));

        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PANEL, &pop) == LNV_OK);
        LNV_CHECK_OK(lnv_node_set_length(ui, pop, LNV_PROP_WIDTH, lnv_length_dp(120.0f)));
        LNV_CHECK_OK(lnv_node_set_length(ui, pop, LNV_PROP_HEIGHT, lnv_length_dp(58.0f)));
        LNV_CHECK_OK(lnv_node_set(ui, pop, LNV_PROP_BACKGROUND, &bg_t));
        LNV_CHECK_OK(lnv_node_set(ui, pop, LNV_PROP_CORNER_RADIUS, &v_rad));
        LNV_CHECK_OK(lnv_node_set(ui, pop, LNV_PROP_EXIT_MOTION, &vf_sc));
        LNV_CHECK_OK(lnv_node_set(ui, pop, LNV_PROP_MOTION_DURATION, &v_dur));
        LNV_CHECK_OK(lnv_node_set_float(ui, pop, LNV_PROP_MOTION_SCALE, 0.75f));
        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TEXT, &pt) == LNV_OK);
        LNV_CHECK_OK(lnv_node_set_string(ui, pt, LNV_PROP_TEXT, "Closing Popup"));
        LNV_CHECK_OK(lnv_node_set_color(ui, pt, LNV_PROP_FOREGROUND, lnv_color8(255u, 255u, 255u, 255u)));
        LNV_CHECK_OK(lnv_node_append(ui, pop, pt));
        pd.content = pop; pd.anchor = live; pd.placement = LNV_POPUP_END; pd.offset = lnv_vec2(14.0f, -32.0f); pd.flags = LNV_POPUP_SCRIM;
        LNV_CHECK_OK(lnv_ui_open_popup(ui, &pd));
        MOT_G_FRAME_(16);

        lnv_node_destroy(ui, bye);
        lnv_ui_close_popup(ui, pop);
        MOT_G_FRAME_(16);  /* anchor at t=0 */
        MOT_G_FRAME_(16);
        MOT_G_FRAME_(149); /* halfway through exit! */
    } else if (kind == 2u) {
        /* Half-resize: card smoothly springing from 120x64 to 300x132 with unscaled inner children. */
        LnvNode hdr = {0u}, card = {0u}, inner = {0u}, t1 = {0u}, t2 = {0u}, badge = {0u};
        LnvValue bg_a = lnv_value_brush(lnv_paint_solid(c_acc));
        LnvValue bg_am = lnv_value_brush(lnv_paint_solid(c_amber));
        LnvValue pad;
        memset(&pad, 0, sizeof(pad)); pad.type = LNV_VALUE_THICKNESS; pad.u.thickness = lnv_thickness_all(14.0f);

        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TEXT, &hdr) == LNV_OK);
        LNV_CHECK_OK(lnv_node_set_string(ui, hdr, LNV_PROP_TEXT, "Half-Resize (Spring box, unscaled children)"));
        LNV_CHECK_OK(lnv_node_set_length(ui, hdr, LNV_PROP_ABSOLUTE_LEFT, lnv_length_dp(20.0f)));
        LNV_CHECK_OK(lnv_node_set_length(ui, hdr, LNV_PROP_ABSOLUTE_TOP, lnv_length_dp(18.0f)));
        LNV_CHECK_OK(lnv_node_append(ui, page, hdr));

        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PANEL, &card) == LNV_OK);
        LNV_CHECK_OK(lnv_node_set_length(ui, card, LNV_PROP_ABSOLUTE_LEFT, lnv_length_dp(36.0f)));
        LNV_CHECK_OK(lnv_node_set_length(ui, card, LNV_PROP_ABSOLUTE_TOP, lnv_length_dp(56.0f)));
        LNV_CHECK_OK(lnv_node_set_length(ui, card, LNV_PROP_WIDTH, lnv_length_dp(120.0f)));
        LNV_CHECK_OK(lnv_node_set_length(ui, card, LNV_PROP_HEIGHT, lnv_length_dp(64.0f)));
        LNV_CHECK_OK(lnv_node_set(ui, card, LNV_PROP_BACKGROUND, &bg_a));
        LNV_CHECK_OK(lnv_node_set(ui, card, LNV_PROP_CORNER_RADIUS, &v_rad));
        LNV_CHECK_OK(lnv_node_set(ui, card, LNV_PROP_PADDING, &pad));
        LNV_CHECK_OK(lnv_node_set(ui, card, LNV_PROP_CLIP, &v_true));
        LNV_CHECK_OK(lnv_node_set(ui, card, LNV_PROP_MOVE_MOTION, &v_true));
        LNV_CHECK_OK(lnv_node_set(ui, card, LNV_PROP_MOTION_DURATION, &v_dur));
        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COLUMN, &inner) == LNV_OK);
        LNV_CHECK_OK(lnv_node_set_float(ui, inner, LNV_PROP_GAP, 8.0f));
        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TEXT, &t1) == LNV_OK);
        LNV_CHECK_OK(lnv_node_set_string(ui, t1, LNV_PROP_TEXT, "Resizing Panel"));
        LNV_CHECK_OK(lnv_node_set_color(ui, t1, LNV_PROP_FOREGROUND, lnv_color8(255u, 255u, 255u, 255u)));
        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TEXT, &t2) == LNV_OK);
        LNV_CHECK_OK(lnv_node_set_string(ui, t2, LNV_PROP_TEXT, "Children stay crisp & unscaled while box grows."));
        LNV_CHECK_OK(lnv_node_set_color(ui, t2, LNV_PROP_FOREGROUND, lnv_color8(230u, 240u, 255u, 255u)));
        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PANEL, &badge) == LNV_OK);
        LNV_CHECK_OK(lnv_node_set_length(ui, badge, LNV_PROP_WIDTH, lnv_length_dp(64.0f)));
        LNV_CHECK_OK(lnv_node_set_length(ui, badge, LNV_PROP_HEIGHT, lnv_length_dp(20.0f)));
        LNV_CHECK_OK(lnv_node_set(ui, badge, LNV_PROP_BACKGROUND, &bg_am));
        LNV_CHECK_OK(lnv_node_append(ui, inner, t1));
        LNV_CHECK_OK(lnv_node_append(ui, inner, t2));
        LNV_CHECK_OK(lnv_node_append(ui, inner, badge));
        LNV_CHECK_OK(lnv_node_append(ui, card, inner));
        LNV_CHECK_OK(lnv_node_append(ui, page, card));
        MOT_G_FRAME_(16);

        LNV_CHECK_OK(lnv_node_set_length(ui, card, LNV_PROP_WIDTH, lnv_length_dp(300.0f)));
        LNV_CHECK_OK(lnv_node_set_length(ui, card, LNV_PROP_HEIGHT, lnv_length_dp(132.0f)));
        MOT_G_FRAME_(16);  /* anchor at t=0 */
        MOT_G_FRAME_(16);
        MOT_G_FRAME_(69);  /* halfway through spring resize! */
    } else {
        /* Half-fly: shared-element cover art flying & scaling over content + tab underline flying between tabs. */
        LnvNode hdr = {0u}, old_c = {0u}, new_c = {0u}, mid = {0u}, t1 = {0u}, t2 = {0u}, ct = {0u};
        LnvValue bg_r = lnv_value_brush(lnv_paint_solid(c_rose));
        LnvValue bg_t = lnv_value_brush(lnv_paint_solid(c_teal));
        LnvValue bg_a = lnv_value_brush(lnv_paint_solid(c_acc));

        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TEXT, &hdr) == LNV_OK);
        LNV_CHECK_OK(lnv_node_set_string(ui, hdr, LNV_PROP_TEXT, "Half-Fly (Shared-element cover + tab line)"));
        LNV_CHECK_OK(lnv_node_set_length(ui, hdr, LNV_PROP_ABSOLUTE_LEFT, lnv_length_dp(20.0f)));
        LNV_CHECK_OK(lnv_node_set_length(ui, hdr, LNV_PROP_ABSOLUTE_TOP, lnv_length_dp(16.0f)));
        LNV_CHECK_OK(lnv_node_append(ui, page, hdr));

        /* Midground surface that the flying cover passes OVER! */
        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PANEL, &mid) == LNV_OK);
        LNV_CHECK_OK(lnv_node_set_length(ui, mid, LNV_PROP_ABSOLUTE_LEFT, lnv_length_dp(116.0f)));
        LNV_CHECK_OK(lnv_node_set_length(ui, mid, LNV_PROP_ABSOLUTE_TOP, lnv_length_dp(68.0f)));
        LNV_CHECK_OK(lnv_node_set_length(ui, mid, LNV_PROP_WIDTH, lnv_length_dp(130.0f)));
        LNV_CHECK_OK(lnv_node_set_length(ui, mid, LNV_PROP_HEIGHT, lnv_length_dp(120.0f)));
        LNV_CHECK_OK(lnv_node_set(ui, mid, LNV_PROP_BACKGROUND, &bg_t));
        LNV_CHECK_OK(lnv_node_set(ui, mid, LNV_PROP_CORNER_RADIUS, &v_rad));
        LNV_CHECK_OK(lnv_node_append(ui, page, mid));

        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PANEL, &old_c) == LNV_OK);
        LNV_CHECK_OK(lnv_node_set_length(ui, old_c, LNV_PROP_ABSOLUTE_LEFT, lnv_length_dp(24.0f)));
        LNV_CHECK_OK(lnv_node_set_length(ui, old_c, LNV_PROP_ABSOLUTE_TOP, lnv_length_dp(76.0f)));
        LNV_CHECK_OK(lnv_node_set_length(ui, old_c, LNV_PROP_WIDTH, lnv_length_dp(52.0f)));
        LNV_CHECK_OK(lnv_node_set_length(ui, old_c, LNV_PROP_HEIGHT, lnv_length_dp(52.0f)));
        LNV_CHECK_OK(lnv_node_set(ui, old_c, LNV_PROP_BACKGROUND, &bg_r));
        LNV_CHECK_OK(lnv_node_set_string(ui, old_c, LNV_PROP_MOTION_ID, "g-cover"));
        LNV_CHECK_OK(lnv_node_append(ui, page, old_c));

        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PANEL, &t1) == LNV_OK);
        LNV_CHECK_OK(lnv_node_set_length(ui, t1, LNV_PROP_ABSOLUTE_LEFT, lnv_length_dp(24.0f)));
        LNV_CHECK_OK(lnv_node_set_length(ui, t1, LNV_PROP_ABSOLUTE_TOP, lnv_length_dp(44.0f)));
        LNV_CHECK_OK(lnv_node_set_length(ui, t1, LNV_PROP_WIDTH, lnv_length_dp(72.0f)));
        LNV_CHECK_OK(lnv_node_set_length(ui, t1, LNV_PROP_HEIGHT, lnv_length_dp(5.0f)));
        LNV_CHECK_OK(lnv_node_set(ui, t1, LNV_PROP_BACKGROUND, &bg_a));
        LNV_CHECK_OK(lnv_node_set_string(ui, t1, LNV_PROP_MOTION_ID, "g-tab"));
        LNV_CHECK_OK(lnv_node_append(ui, page, t1));

        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PANEL, &t2) == LNV_OK);
        LNV_CHECK_OK(lnv_node_set_length(ui, t2, LNV_PROP_ABSOLUTE_LEFT, lnv_length_dp(240.0f)));
        LNV_CHECK_OK(lnv_node_set_length(ui, t2, LNV_PROP_ABSOLUTE_TOP, lnv_length_dp(44.0f)));
        LNV_CHECK_OK(lnv_node_set_length(ui, t2, LNV_PROP_WIDTH, lnv_length_dp(96.0f)));
        LNV_CHECK_OK(lnv_node_set_length(ui, t2, LNV_PROP_HEIGHT, lnv_length_dp(5.0f)));
        LNV_CHECK_OK(lnv_node_set(ui, t2, LNV_PROP_BACKGROUND, &bg_a));
        LNV_CHECK_OK(lnv_node_set_string(ui, t2, LNV_PROP_MOTION_ID, "g-tab"));
        LNV_CHECK_OK(lnv_node_set_enum(ui, t2, LNV_PROP_VISIBILITY, 2u));
        LNV_CHECK_OK(lnv_node_append(ui, page, t2));
        MOT_G_FRAME_(16);

        lnv_node_destroy(ui, old_c);
        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PANEL, &new_c) == LNV_OK);
        LNV_CHECK_OK(lnv_node_set_length(ui, new_c, LNV_PROP_ABSOLUTE_LEFT, lnv_length_dp(240.0f)));
        LNV_CHECK_OK(lnv_node_set_length(ui, new_c, LNV_PROP_ABSOLUTE_TOP, lnv_length_dp(82.0f)));
        LNV_CHECK_OK(lnv_node_set_length(ui, new_c, LNV_PROP_WIDTH, lnv_length_dp(120.0f)));
        LNV_CHECK_OK(lnv_node_set_length(ui, new_c, LNV_PROP_HEIGHT, lnv_length_dp(100.0f)));
        LNV_CHECK_OK(lnv_node_set(ui, new_c, LNV_PROP_BACKGROUND, &bg_r));
        LNV_CHECK_OK(lnv_node_set(ui, new_c, LNV_PROP_CORNER_RADIUS, &v_rad));
        LNV_CHECK_OK(lnv_node_set_string(ui, new_c, LNV_PROP_MOTION_ID, "g-cover"));
        LNV_CHECK_OK(lnv_node_set(ui, new_c, LNV_PROP_MOTION_DURATION, &v_dur));
        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TEXT, &ct) == LNV_OK);
        LNV_CHECK_OK(lnv_node_set_string(ui, ct, LNV_PROP_TEXT, "Hero"));
        LNV_CHECK_OK(lnv_node_set_color(ui, ct, LNV_PROP_FOREGROUND, lnv_color8(255u, 255u, 255u, 255u)));
        LNV_CHECK_OK(lnv_node_append(ui, new_c, ct));
        LNV_CHECK_OK(lnv_node_append(ui, page, new_c));

        LNV_CHECK_OK(lnv_node_set_enum(ui, t1, LNV_PROP_VISIBILITY, 2u));
        LNV_CHECK_OK(lnv_node_set_enum(ui, t2, LNV_PROP_VISIBILITY, 0u));
        LNV_CHECK_OK(lnv_node_set(ui, t2, LNV_PROP_MOTION_DURATION, &v_dur));
        MOT_G_FRAME_(16);  /* anchor at t=0 */
        MOT_G_FRAME_(16);
        MOT_G_FRAME_(69);  /* mid-flight! */
    }
#undef MOT_G_FRAME_

    {
        LnvGpuCommandBuffer *cmd = NULL;
        LnvGpuTextureRegion reg;
        LNV_REQUIRE(lnv_gpu_begin_frame(dev, NULL) == LNV_OK);
        LNV_REQUIRE(lnv_gpu_acquire_command_buffer(dev, &cmd) == LNV_OK);
        memset(&reg, 0, sizeof(reg)); reg.width = W; reg.height = H;
        lnv_gpu_cmd_copy_texture_to_buffer(cmd, tex, &reg, readback, 0u, (uint32_t)row_bytes);
        LNV_REQUIRE(lnv_gpu_submit(dev, cmd) == LNV_OK);
        LNV_REQUIRE(lnv_gpu_end_frame(dev) == LNV_OK);
        LNV_REQUIRE(lnv_gpu_wait_idle(dev) == LNV_OK);
    }
    rgba = (unsigned char *)malloc((size_t)W * (size_t)H * 4u);
    LNV_REQUIRE(rgba != NULL);
    {
        unsigned char *raw = (unsigned char *)malloc(total_bytes);
        uint32_t y;
        LNV_REQUIRE(raw != NULL);
        LNV_REQUIRE(lnv_gpu_buffer_read(dev, readback, 0u, raw, total_bytes) == LNV_OK);
        for (y = 0u; y < H; ++y) memcpy(rgba + (size_t)y * (size_t)W * 4u, raw + (size_t)y * row_bytes, (size_t)W * 4u);
        free(raw);
    }
    if (!golden_check(ui_g_backend_name(backend), k_names[variant], rgba, W, H, msg, sizeof(msg))) {
        lnv_test_failf(__FILE__, __LINE__, "%s", msg);
    }
    free(rgba);
    lnv_ui_destroy(ui);
    lnv_theme_release(theme);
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

#if defined(LNV_GOLDEN_D3D11)
static void test_golden_ui_d3d11_p1(void) { ui_g_run_p1_scene(LNV_GPU_BACKEND_D3D11); }
static void test_golden_ui_d3d11_p2(void) { ui_g_run_p2_scene(LNV_GPU_BACKEND_D3D11); }
static void test_golden_ui_d3d11_p3(void) { ui_g_run_p3_text_scene(LNV_GPU_BACKEND_D3D11); }
static void test_golden_ui_d3d11_real_font(void) { ui_g_run_real_font_scene(LNV_GPU_BACKEND_D3D11); }
static void test_golden_ui_d3d11_video_view(void) { ui_g_run_video_view_scene(LNV_GPU_BACKEND_D3D11); }
static void test_golden_ui_d3d11_rich_text(void) { ui_g_run_rich_text_scene(LNV_GPU_BACKEND_D3D11); }
static void test_golden_ui_d3d11_pro(void) { ui_g_run_pro_widgets_scene(LNV_GPU_BACKEND_D3D11); }
static void test_golden_ui_d3d11_t5_06(void) { ui_g_run_t5_06_scene(LNV_GPU_BACKEND_D3D11); }
static void test_golden_ui_d3d11_scrollbars_light(void) { ui_g_run_scrollbars_scene(LNV_GPU_BACKEND_D3D11, 0u); }
static void test_golden_ui_d3d11_progress_begun(void) { ui_g_run_progress_begun(LNV_GPU_BACKEND_D3D11); }
static void test_golden_ui_d3d11_every_frame(void) { ui_g_run_every_frame(LNV_GPU_BACKEND_D3D11); }
static void test_golden_ui_d3d11_scrollbars_dark(void) { ui_g_run_scrollbars_scene(LNV_GPU_BACKEND_D3D11, 1u); }
static void test_golden_ui_d3d11_cover_wall_light(void) { ui_g_run_cover_wall_scene(LNV_GPU_BACKEND_D3D11, 0u); }
static void test_golden_ui_d3d11_cover_wall_dark(void) { ui_g_run_cover_wall_scene(LNV_GPU_BACKEND_D3D11, 1u); }
static void test_golden_ui_d3d11_letter_spacing(void) { ui_g_run_text_props_scene(LNV_GPU_BACKEND_D3D11, 0u); }
static void test_golden_ui_d3d11_font_features(void) { ui_g_run_text_props_scene(LNV_GPU_BACKEND_D3D11, 1u); }
static void test_golden_ui_d3d11_text_fit(void) { ui_g_run_text_props_scene(LNV_GPU_BACKEND_D3D11, 2u); }
static void test_golden_ui_d3d11_effects_light(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_D3D11, 0u); }
static void test_golden_ui_d3d11_effects_dark(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_D3D11, 1u); }
static void test_golden_ui_d3d11_effects_reduced(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_D3D11, 2u); }
static void test_golden_ui_d3d11_bloom_light(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_D3D11, 3u); }
static void test_golden_ui_d3d11_bloom_dark(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_D3D11, 4u); }
static void test_golden_ui_d3d11_drag_line(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_D3D11, 5u); }
static void test_golden_ui_d3d11_drag_target(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_D3D11, 6u); }
static void test_golden_ui_d3d11_drag_nowhere(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_D3D11, 7u); }
static void test_golden_ui_d3d11_reorder_list(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_D3D11, 8u); }
static void test_golden_ui_d3d11_reorder_grid(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_D3D11, 9u); }
static void test_golden_ui_d3d11_reorder_rows(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_D3D11, 10u); }
static void test_golden_ui_d3d11_calendar_light(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_D3D11, 11u); }
static void test_golden_ui_d3d11_calendar_dark(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_D3D11, 12u); }
static void test_golden_ui_d3d11_calendar_contrast(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_D3D11, 13u); }
static void test_golden_ui_d3d11_calendar_rtl(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_D3D11, 14u); }
static void test_golden_ui_d3d11_date_time_picker_light(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_D3D11, 15u); }
static void test_golden_ui_d3d11_date_time_picker_dark(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_D3D11, 16u); }
static void test_golden_ui_d3d11_date_time_picker_contrast(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_D3D11, 17u); }
static void test_golden_ui_d3d11_date_time_picker_rtl(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_D3D11, 18u); }
static void test_golden_ui_d3d11_color_picker_light(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_D3D11, 19u); }
static void test_golden_ui_d3d11_color_picker_dark(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_D3D11, 20u); }
static void test_golden_ui_d3d11_color_picker_contrast(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_D3D11, 21u); }
static void test_golden_ui_d3d11_color_picker_rtl(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_D3D11, 22u); }
#if defined(LNV_GOLDEN_HAS_UI_INTERNAL)
static void test_golden_ui_d3d11_font_picker_light(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_D3D11, 23u); }
static void test_golden_ui_d3d11_font_picker_dark(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_D3D11, 24u); }
#endif
static void test_golden_ui_d3d11_reorder_tree(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_D3D11, 25u); }
static void test_golden_ui_d3d11_reorder_tree_into(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_D3D11, 26u); }
static void test_golden_ui_d3d11_reorder_tabs(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_D3D11, 27u); }
static void test_golden_ui_d3d11_reorder_tabs_rtl(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_D3D11, 28u); }
static void test_golden_ui_d3d11_scroll_area_light(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_D3D11, 29u); }
static void test_golden_ui_d3d11_scroll_area_dark(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_D3D11, 30u); }
static void test_golden_ui_d3d11_scroll_area_contrast(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_D3D11, 31u); }
static void test_golden_ui_d3d11_default_rules(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_D3D11, 32u); }
static void test_golden_ui_d3d11_text_drop(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_D3D11, 33u); }
static void test_golden_ui_d3d11_text_drag(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_D3D11, 34u); }
static void test_golden_ui_d3d11_text_ojd(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_D3D11, 35u); }
static void test_golden_ui_d3d11_text_effects(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_D3D11, 36u); }
static void test_golden_ui_d3d11_animated_image(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_D3D11, 37u); }
static void test_golden_ui_d3d11_sticky(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_D3D11, 38u); }
static void test_golden_ui_d3d11_particles(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_D3D11, 39u); }
static void test_golden_ui_d3d11_tilt(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_D3D11, 40u); }
static void test_golden_ui_d3d11_glass_light(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_D3D11, 41u); }
static void test_golden_ui_d3d11_glass_dark(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_D3D11, 42u); }
static void test_golden_ui_d3d11_dock_drag_light(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_D3D11, 45u); }
static void test_golden_ui_d3d11_dock_drag_dark(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_D3D11, 46u); }
static void test_golden_ui_d3d11_dock_drag_contrast(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_D3D11, 47u); }
static void test_golden_ui_d3d11_dock_drag_rtl(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_D3D11, 48u); }
static void test_golden_ui_d3d11_wide(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_D3D11, 43u); }
static void test_golden_ui_d3d11_progress_calm(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_D3D11, 44u); }
static void test_golden_ui_d3d11_t5_08_icons(void) { ui_g_run_t5_08_icons_regression(LNV_GPU_BACKEND_D3D11); }
static void test_golden_ui_d3d11_dock_space(void) { ui_g_run_dock_space_scene(LNV_GPU_BACKEND_D3D11); }
static void test_golden_ui_d3d11_ta_light(void) { ui_g_run_text_area_wrap_sel_scene(LNV_GPU_BACKEND_D3D11, 0u); }
static void test_golden_ui_d3d11_ta_dark(void) { ui_g_run_text_area_wrap_sel_scene(LNV_GPU_BACKEND_D3D11, 1u); }
static void test_golden_ui_d3d11_ta_rtl(void) { ui_g_run_text_area_wrap_sel_scene(LNV_GPU_BACKEND_D3D11, 2u); }
static void test_golden_ui_d3d11_ct_light(void) { ui_g_run_combo_toast_scene(LNV_GPU_BACKEND_D3D11, 0u); }
static void test_golden_ui_d3d11_ct_dark(void) { ui_g_run_combo_toast_scene(LNV_GPU_BACKEND_D3D11, 1u); }
static void test_golden_ui_d3d11_ct_rtl(void) { ui_g_run_combo_toast_scene(LNV_GPU_BACKEND_D3D11, 2u); }
static void test_golden_ui_d3d11_pr3_light(void) { ui_g_run_pr3_widgets_scene(LNV_GPU_BACKEND_D3D11, 0u); }
static void test_golden_ui_d3d11_pr3_dark(void) { ui_g_run_pr3_widgets_scene(LNV_GPU_BACKEND_D3D11, 1u); }
static void test_golden_ui_d3d11_pr3_rtl(void) { ui_g_run_pr3_widgets_scene(LNV_GPU_BACKEND_D3D11, 2u); }
#if defined(LNV_GOLDEN_HAS_UI_INTERNAL)
static void test_golden_ui_d3d11_multi_viewport(void) { ui_g_run_multi_viewport_scene(LNV_GPU_BACKEND_D3D11); }
#endif
static void test_golden_ui_d3d11_workbench_chrome(void) { ui_g_run_workbench_chrome_scene(LNV_GPU_BACKEND_D3D11, 0u); }
static void test_golden_ui_d3d11_workbench_chrome_dark(void) { ui_g_run_workbench_chrome_scene(LNV_GPU_BACKEND_D3D11, 1u); }
static void test_golden_ui_d3d11_workbench_chrome_150(void) { ui_g_run_workbench_chrome_scene(LNV_GPU_BACKEND_D3D11, 2u); }
static void test_golden_ui_d3d11_workbench_chrome_rtl(void) { ui_g_run_workbench_chrome_scene(LNV_GPU_BACKEND_D3D11, 3u); }
static void test_golden_ui_d3d11_command_palette(void) { ui_g_run_command_palette_scene(LNV_GPU_BACKEND_D3D11, 0u); }
static void test_golden_ui_d3d11_command_palette_dark(void) { ui_g_run_command_palette_scene(LNV_GPU_BACKEND_D3D11, 1u); }
static void test_golden_ui_d3d11_command_palette_rtl(void) { ui_g_run_command_palette_scene(LNV_GPU_BACKEND_D3D11, 2u); }
static void test_golden_ui_d3d11_doc_tabs(void) { ui_g_run_doc_tabs_scene(LNV_GPU_BACKEND_D3D11); }
static void test_golden_ui_d3d11_edge_fade(void) { ui_g_run_edge_fade_scene(LNV_GPU_BACKEND_D3D11); }
static void test_golden_ui_d3d11_motion_enter_light(void) { ui_g_run_motion_scene(LNV_GPU_BACKEND_D3D11, 0u); }
static void test_golden_ui_d3d11_motion_enter_dark(void) { ui_g_run_motion_scene(LNV_GPU_BACKEND_D3D11, 1u); }
static void test_golden_ui_d3d11_motion_exit_light(void) { ui_g_run_motion_scene(LNV_GPU_BACKEND_D3D11, 2u); }
static void test_golden_ui_d3d11_motion_exit_dark(void) { ui_g_run_motion_scene(LNV_GPU_BACKEND_D3D11, 3u); }
static void test_golden_ui_d3d11_motion_resize_light(void) { ui_g_run_motion_scene(LNV_GPU_BACKEND_D3D11, 4u); }
static void test_golden_ui_d3d11_motion_resize_dark(void) { ui_g_run_motion_scene(LNV_GPU_BACKEND_D3D11, 5u); }
static void test_golden_ui_d3d11_motion_fly_light(void) { ui_g_run_motion_scene(LNV_GPU_BACKEND_D3D11, 6u); }
static void test_golden_ui_d3d11_motion_fly_dark(void) { ui_g_run_motion_scene(LNV_GPU_BACKEND_D3D11, 7u); }
LNV_TEST_SUITE(golden_ui_d3d11) = {
    {"golden.d3d11.ui_widgets_p1_100", test_golden_ui_d3d11_p1},
    {"golden.d3d11.ui_widgets_p2_100", test_golden_ui_d3d11_p2},
    {"golden.d3d11.ui_widgets_p3_text_100", test_golden_ui_d3d11_p3},
    {"golden.d3d11.ui_widgets_real_font_100", test_golden_ui_d3d11_real_font},
    {"golden.d3d11.ui_video_view_100", test_golden_ui_d3d11_video_view},
    {"golden.d3d11.ui_rich_text_100", test_golden_ui_d3d11_rich_text},
    {"golden.d3d11.ui_widgets_pro_100", test_golden_ui_d3d11_pro},
    {"golden.d3d11.ui_t5_06_100", test_golden_ui_d3d11_t5_06},
    {"golden.d3d11.ui_t5_08_icons_regression", test_golden_ui_d3d11_t5_08_icons},
    {"golden.d3d11.ui_scrollbars_light", test_golden_ui_d3d11_scrollbars_light},
    {"golden.d3d11.ui_progress_begun", test_golden_ui_d3d11_progress_begun},
    {"golden.d3d11.ui_every_frame", test_golden_ui_d3d11_every_frame},
    {"golden.d3d11.ui_scrollbars_dark_rtl", test_golden_ui_d3d11_scrollbars_dark},
    {"golden.d3d11.ui_cover_wall_light", test_golden_ui_d3d11_cover_wall_light},
    {"golden.d3d11.ui_cover_wall_dark_rtl", test_golden_ui_d3d11_cover_wall_dark},
    {"golden.d3d11.ui_letter_spacing", test_golden_ui_d3d11_letter_spacing},
    {"golden.d3d11.ui_font_features", test_golden_ui_d3d11_font_features},
    {"golden.d3d11.ui_text_fit", test_golden_ui_d3d11_text_fit},
    {"golden.d3d11.ui_effects_light", test_golden_ui_d3d11_effects_light},
    {"golden.d3d11.ui_effects_dark", test_golden_ui_d3d11_effects_dark},
    {"golden.d3d11.ui_effects_reduced", test_golden_ui_d3d11_effects_reduced},
    {"golden.d3d11.ui_bloom_light", test_golden_ui_d3d11_bloom_light},
    {"golden.d3d11.ui_bloom_dark", test_golden_ui_d3d11_bloom_dark},
    {"golden.d3d11.ui_drag_line", test_golden_ui_d3d11_drag_line},
    {"golden.d3d11.ui_drag_target", test_golden_ui_d3d11_drag_target},
    {"golden.d3d11.ui_drag_nowhere", test_golden_ui_d3d11_drag_nowhere},
    {"golden.d3d11.ui_reorder_list", test_golden_ui_d3d11_reorder_list},
    {"golden.d3d11.ui_reorder_grid", test_golden_ui_d3d11_reorder_grid},
    {"golden.d3d11.ui_reorder_rows", test_golden_ui_d3d11_reorder_rows},
    {"golden.d3d11.ui_calendar_light", test_golden_ui_d3d11_calendar_light},
    {"golden.d3d11.ui_calendar_dark", test_golden_ui_d3d11_calendar_dark},
    {"golden.d3d11.ui_calendar_contrast", test_golden_ui_d3d11_calendar_contrast},
    {"golden.d3d11.ui_calendar_rtl", test_golden_ui_d3d11_calendar_rtl},
    {"golden.d3d11.ui_date_time_picker_light", test_golden_ui_d3d11_date_time_picker_light},
    {"golden.d3d11.ui_date_time_picker_dark", test_golden_ui_d3d11_date_time_picker_dark},
    {"golden.d3d11.ui_date_time_picker_contrast", test_golden_ui_d3d11_date_time_picker_contrast},
    {"golden.d3d11.ui_date_time_picker_rtl", test_golden_ui_d3d11_date_time_picker_rtl},
    {"golden.d3d11.ui_color_picker_light", test_golden_ui_d3d11_color_picker_light},
    {"golden.d3d11.ui_color_picker_dark", test_golden_ui_d3d11_color_picker_dark},
    {"golden.d3d11.ui_color_picker_contrast", test_golden_ui_d3d11_color_picker_contrast},
    {"golden.d3d11.ui_color_picker_rtl", test_golden_ui_d3d11_color_picker_rtl},
#if defined(LNV_GOLDEN_HAS_UI_INTERNAL)
    {"golden.d3d11.ui_font_picker_light", test_golden_ui_d3d11_font_picker_light},
    {"golden.d3d11.ui_font_picker_dark", test_golden_ui_d3d11_font_picker_dark},
#endif
    {"golden.d3d11.ui_reorder_tree", test_golden_ui_d3d11_reorder_tree},
    {"golden.d3d11.ui_reorder_tree_into", test_golden_ui_d3d11_reorder_tree_into},
    {"golden.d3d11.ui_reorder_tabs", test_golden_ui_d3d11_reorder_tabs},
    {"golden.d3d11.ui_reorder_tabs_rtl", test_golden_ui_d3d11_reorder_tabs_rtl},
    {"golden.d3d11.ui_scroll_area_light", test_golden_ui_d3d11_scroll_area_light},
    {"golden.d3d11.ui_scroll_area_dark", test_golden_ui_d3d11_scroll_area_dark},
    {"golden.d3d11.ui_scroll_area_contrast", test_golden_ui_d3d11_scroll_area_contrast},
    {"golden.d3d11.ui_default_rules", test_golden_ui_d3d11_default_rules},
    {"golden.d3d11.ui_text_drop", test_golden_ui_d3d11_text_drop},
    {"golden.d3d11.ui_text_drag", test_golden_ui_d3d11_text_drag},
    {"golden.d3d11.ui_text_overflow_justify_deco", test_golden_ui_d3d11_text_ojd},
    {"golden.d3d11.ui_text_effects_dark_125", test_golden_ui_d3d11_text_effects},
    {"golden.d3d11.ui_animated_image_dark_125", test_golden_ui_d3d11_animated_image},
    {"golden.d3d11.ui_sticky_light_125", test_golden_ui_d3d11_sticky},
    {"golden.d3d11.ui_particles_dark_100", test_golden_ui_d3d11_particles},
    {"golden.d3d11.ui_tilt_light_125", test_golden_ui_d3d11_tilt},
    {"golden.d3d11.ui_glass_light_125", test_golden_ui_d3d11_glass_light},
    {"golden.d3d11.ui_glass_dark_100", test_golden_ui_d3d11_glass_dark},
    {"golden.d3d11.ui_dock_drag_light_125", test_golden_ui_d3d11_dock_drag_light},
    {"golden.d3d11.ui_dock_drag_dark_100", test_golden_ui_d3d11_dock_drag_dark},
    {"golden.d3d11.ui_dock_drag_contrast_100", test_golden_ui_d3d11_dock_drag_contrast},
    {"golden.d3d11.ui_dock_drag_rtl_100", test_golden_ui_d3d11_dock_drag_rtl},
    {"golden.d3d11.ui_wide_accent", test_golden_ui_d3d11_wide},
    {"golden.d3d11.ui_progress_calm_125", test_golden_ui_d3d11_progress_calm},
    {"golden.d3d11.ui_dock_space_100", test_golden_ui_d3d11_dock_space},
    {"golden.d3d11.ui_text_area_wrap_sel_light_100", test_golden_ui_d3d11_ta_light},
    {"golden.d3d11.ui_text_area_wrap_sel_dark_100", test_golden_ui_d3d11_ta_dark},
    {"golden.d3d11.ui_text_area_wrap_sel_rtl_100", test_golden_ui_d3d11_ta_rtl},
    {"golden.d3d11.ui_combo_toast_light_100", test_golden_ui_d3d11_ct_light},
    {"golden.d3d11.ui_combo_toast_dark_100", test_golden_ui_d3d11_ct_dark},
    {"golden.d3d11.ui_combo_toast_rtl_100", test_golden_ui_d3d11_ct_rtl},
    {"golden.d3d11.ui_pr3_widgets_light_100", test_golden_ui_d3d11_pr3_light},
    {"golden.d3d11.ui_pr3_widgets_dark_100", test_golden_ui_d3d11_pr3_dark},
    {"golden.d3d11.ui_pr3_widgets_rtl_100", test_golden_ui_d3d11_pr3_rtl},
#if defined(LNV_GOLDEN_HAS_UI_INTERNAL)
    {"golden.d3d11.ui_multi_viewport_100", test_golden_ui_d3d11_multi_viewport},
#endif
    {"golden.d3d11.ui_workbench_chrome", test_golden_ui_d3d11_workbench_chrome},
    {"golden.d3d11.ui_workbench_chrome_dark", test_golden_ui_d3d11_workbench_chrome_dark},
    {"golden.d3d11.ui_workbench_chrome_150", test_golden_ui_d3d11_workbench_chrome_150},
    {"golden.d3d11.ui_workbench_chrome_rtl", test_golden_ui_d3d11_workbench_chrome_rtl},
    {"golden.d3d11.ui_command_palette", test_golden_ui_d3d11_command_palette},
    {"golden.d3d11.ui_command_palette_dark", test_golden_ui_d3d11_command_palette_dark},
    {"golden.d3d11.ui_command_palette_rtl", test_golden_ui_d3d11_command_palette_rtl},
    {"golden.d3d11.ui_doc_tabs", test_golden_ui_d3d11_doc_tabs},
    {"golden.d3d11.ui_edge_fade", test_golden_ui_d3d11_edge_fade},
    {"golden.d3d11.ui_motion_enter_light", test_golden_ui_d3d11_motion_enter_light},
    {"golden.d3d11.ui_motion_enter_dark", test_golden_ui_d3d11_motion_enter_dark},
    {"golden.d3d11.ui_motion_exit_light", test_golden_ui_d3d11_motion_exit_light},
    {"golden.d3d11.ui_motion_exit_dark", test_golden_ui_d3d11_motion_exit_dark},
    {"golden.d3d11.ui_motion_resize_light", test_golden_ui_d3d11_motion_resize_light},
    {"golden.d3d11.ui_motion_resize_dark", test_golden_ui_d3d11_motion_resize_dark},
    {"golden.d3d11.ui_motion_fly_light", test_golden_ui_d3d11_motion_fly_light},
    {"golden.d3d11.ui_motion_fly_dark", test_golden_ui_d3d11_motion_fly_dark},
};
LNV_TEST_SUITE_COUNT(golden_ui_d3d11);
#endif

#if defined(LNV_GOLDEN_D3D12)
static void test_golden_ui_d3d12_p1(void) { ui_g_run_p1_scene(LNV_GPU_BACKEND_D3D12); }
static void test_golden_ui_d3d12_p2(void) { ui_g_run_p2_scene(LNV_GPU_BACKEND_D3D12); }
static void test_golden_ui_d3d12_p3(void) { ui_g_run_p3_text_scene(LNV_GPU_BACKEND_D3D12); }
static void test_golden_ui_d3d12_real_font(void) { ui_g_run_real_font_scene(LNV_GPU_BACKEND_D3D12); }
static void test_golden_ui_d3d12_video_view(void) { ui_g_run_video_view_scene(LNV_GPU_BACKEND_D3D12); }
static void test_golden_ui_d3d12_rich_text(void) { ui_g_run_rich_text_scene(LNV_GPU_BACKEND_D3D12); }
static void test_golden_ui_d3d12_pro(void) { ui_g_run_pro_widgets_scene(LNV_GPU_BACKEND_D3D12); }
static void test_golden_ui_d3d12_t5_06(void) { ui_g_run_t5_06_scene(LNV_GPU_BACKEND_D3D12); }
static void test_golden_ui_d3d12_scrollbars_light(void) { ui_g_run_scrollbars_scene(LNV_GPU_BACKEND_D3D12, 0u); }
static void test_golden_ui_d3d12_scrollbars_dark(void) { ui_g_run_scrollbars_scene(LNV_GPU_BACKEND_D3D12, 1u); }
static void test_golden_ui_d3d12_cover_wall_light(void) { ui_g_run_cover_wall_scene(LNV_GPU_BACKEND_D3D12, 0u); }
static void test_golden_ui_d3d12_cover_wall_dark(void) { ui_g_run_cover_wall_scene(LNV_GPU_BACKEND_D3D12, 1u); }
static void test_golden_ui_d3d12_letter_spacing(void) { ui_g_run_text_props_scene(LNV_GPU_BACKEND_D3D12, 0u); }
static void test_golden_ui_d3d12_font_features(void) { ui_g_run_text_props_scene(LNV_GPU_BACKEND_D3D12, 1u); }
static void test_golden_ui_d3d12_text_fit(void) { ui_g_run_text_props_scene(LNV_GPU_BACKEND_D3D12, 2u); }
static void test_golden_ui_d3d12_effects_light(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_D3D12, 0u); }
static void test_golden_ui_d3d12_effects_dark(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_D3D12, 1u); }
static void test_golden_ui_d3d12_effects_reduced(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_D3D12, 2u); }
static void test_golden_ui_d3d12_bloom_light(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_D3D12, 3u); }
static void test_golden_ui_d3d12_bloom_dark(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_D3D12, 4u); }
static void test_golden_ui_d3d12_drag_line(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_D3D12, 5u); }
static void test_golden_ui_d3d12_drag_target(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_D3D12, 6u); }
static void test_golden_ui_d3d12_drag_nowhere(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_D3D12, 7u); }
static void test_golden_ui_d3d12_reorder_list(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_D3D12, 8u); }
static void test_golden_ui_d3d12_reorder_grid(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_D3D12, 9u); }
static void test_golden_ui_d3d12_reorder_rows(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_D3D12, 10u); }
static void test_golden_ui_d3d12_calendar_light(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_D3D12, 11u); }
static void test_golden_ui_d3d12_calendar_dark(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_D3D12, 12u); }
static void test_golden_ui_d3d12_calendar_contrast(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_D3D12, 13u); }
static void test_golden_ui_d3d12_calendar_rtl(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_D3D12, 14u); }
static void test_golden_ui_d3d12_date_time_picker_light(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_D3D12, 15u); }
static void test_golden_ui_d3d12_date_time_picker_dark(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_D3D12, 16u); }
static void test_golden_ui_d3d12_date_time_picker_contrast(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_D3D12, 17u); }
static void test_golden_ui_d3d12_date_time_picker_rtl(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_D3D12, 18u); }
static void test_golden_ui_d3d12_color_picker_light(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_D3D12, 19u); }
static void test_golden_ui_d3d12_color_picker_dark(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_D3D12, 20u); }
static void test_golden_ui_d3d12_color_picker_contrast(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_D3D12, 21u); }
static void test_golden_ui_d3d12_color_picker_rtl(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_D3D12, 22u); }
#if defined(LNV_GOLDEN_HAS_UI_INTERNAL)
static void test_golden_ui_d3d12_font_picker_light(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_D3D12, 23u); }
static void test_golden_ui_d3d12_font_picker_dark(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_D3D12, 24u); }
#endif
static void test_golden_ui_d3d12_reorder_tree(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_D3D12, 25u); }
static void test_golden_ui_d3d12_reorder_tree_into(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_D3D12, 26u); }
static void test_golden_ui_d3d12_reorder_tabs(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_D3D12, 27u); }
static void test_golden_ui_d3d12_reorder_tabs_rtl(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_D3D12, 28u); }
static void test_golden_ui_d3d12_scroll_area_light(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_D3D12, 29u); }
static void test_golden_ui_d3d12_scroll_area_dark(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_D3D12, 30u); }
static void test_golden_ui_d3d12_scroll_area_contrast(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_D3D12, 31u); }
static void test_golden_ui_d3d12_default_rules(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_D3D12, 32u); }
static void test_golden_ui_d3d12_text_drop(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_D3D12, 33u); }
static void test_golden_ui_d3d12_text_drag(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_D3D12, 34u); }
static void test_golden_ui_d3d12_text_ojd(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_D3D12, 35u); }
static void test_golden_ui_d3d12_text_effects(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_D3D12, 36u); }
static void test_golden_ui_d3d12_animated_image(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_D3D12, 37u); }
static void test_golden_ui_d3d12_sticky(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_D3D12, 38u); }
static void test_golden_ui_d3d12_particles(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_D3D12, 39u); }
static void test_golden_ui_d3d12_tilt(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_D3D12, 40u); }
static void test_golden_ui_d3d12_glass_light(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_D3D12, 41u); }
static void test_golden_ui_d3d12_glass_dark(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_D3D12, 42u); }
static void test_golden_ui_d3d12_dock_drag_light(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_D3D12, 45u); }
static void test_golden_ui_d3d12_dock_drag_dark(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_D3D12, 46u); }
static void test_golden_ui_d3d12_dock_drag_contrast(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_D3D12, 47u); }
static void test_golden_ui_d3d12_dock_drag_rtl(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_D3D12, 48u); }
static void test_golden_ui_d3d12_wide(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_D3D12, 43u); }
static void test_golden_ui_d3d12_progress_calm(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_D3D12, 44u); }
static void test_golden_ui_d3d12_progress_begun(void) { ui_g_run_progress_begun(LNV_GPU_BACKEND_D3D12); }
static void test_golden_ui_d3d12_every_frame(void) { ui_g_run_every_frame(LNV_GPU_BACKEND_D3D12); }
static void test_golden_ui_d3d12_t5_08_icons(void) { ui_g_run_t5_08_icons_regression(LNV_GPU_BACKEND_D3D12); }
static void test_golden_ui_d3d12_dock_space(void) { ui_g_run_dock_space_scene(LNV_GPU_BACKEND_D3D12); }
static void test_golden_ui_d3d12_ta_light(void) { ui_g_run_text_area_wrap_sel_scene(LNV_GPU_BACKEND_D3D12, 0u); }
static void test_golden_ui_d3d12_ta_dark(void) { ui_g_run_text_area_wrap_sel_scene(LNV_GPU_BACKEND_D3D12, 1u); }
static void test_golden_ui_d3d12_ta_rtl(void) { ui_g_run_text_area_wrap_sel_scene(LNV_GPU_BACKEND_D3D12, 2u); }
static void test_golden_ui_d3d12_ct_light(void) { ui_g_run_combo_toast_scene(LNV_GPU_BACKEND_D3D12, 0u); }
static void test_golden_ui_d3d12_ct_dark(void) { ui_g_run_combo_toast_scene(LNV_GPU_BACKEND_D3D12, 1u); }
static void test_golden_ui_d3d12_ct_rtl(void) { ui_g_run_combo_toast_scene(LNV_GPU_BACKEND_D3D12, 2u); }
static void test_golden_ui_d3d12_pr3_light(void) { ui_g_run_pr3_widgets_scene(LNV_GPU_BACKEND_D3D12, 0u); }
static void test_golden_ui_d3d12_pr3_dark(void) { ui_g_run_pr3_widgets_scene(LNV_GPU_BACKEND_D3D12, 1u); }
static void test_golden_ui_d3d12_pr3_rtl(void) { ui_g_run_pr3_widgets_scene(LNV_GPU_BACKEND_D3D12, 2u); }
#if defined(LNV_GOLDEN_HAS_UI_INTERNAL)
static void test_golden_ui_d3d12_multi_viewport(void) { ui_g_run_multi_viewport_scene(LNV_GPU_BACKEND_D3D12); }
#endif
static void test_golden_ui_d3d12_workbench_chrome(void) { ui_g_run_workbench_chrome_scene(LNV_GPU_BACKEND_D3D12, 0u); }
static void test_golden_ui_d3d12_workbench_chrome_dark(void) { ui_g_run_workbench_chrome_scene(LNV_GPU_BACKEND_D3D12, 1u); }
static void test_golden_ui_d3d12_workbench_chrome_150(void) { ui_g_run_workbench_chrome_scene(LNV_GPU_BACKEND_D3D12, 2u); }
static void test_golden_ui_d3d12_workbench_chrome_rtl(void) { ui_g_run_workbench_chrome_scene(LNV_GPU_BACKEND_D3D12, 3u); }
static void test_golden_ui_d3d12_command_palette(void) { ui_g_run_command_palette_scene(LNV_GPU_BACKEND_D3D12, 0u); }
static void test_golden_ui_d3d12_command_palette_dark(void) { ui_g_run_command_palette_scene(LNV_GPU_BACKEND_D3D12, 1u); }
static void test_golden_ui_d3d12_command_palette_rtl(void) { ui_g_run_command_palette_scene(LNV_GPU_BACKEND_D3D12, 2u); }
static void test_golden_ui_d3d12_doc_tabs(void) { ui_g_run_doc_tabs_scene(LNV_GPU_BACKEND_D3D12); }
static void test_golden_ui_d3d12_edge_fade(void) { ui_g_run_edge_fade_scene(LNV_GPU_BACKEND_D3D12); }
static void test_golden_ui_d3d12_motion_enter_light(void) { ui_g_run_motion_scene(LNV_GPU_BACKEND_D3D12, 0u); }
static void test_golden_ui_d3d12_motion_enter_dark(void) { ui_g_run_motion_scene(LNV_GPU_BACKEND_D3D12, 1u); }
static void test_golden_ui_d3d12_motion_exit_light(void) { ui_g_run_motion_scene(LNV_GPU_BACKEND_D3D12, 2u); }
static void test_golden_ui_d3d12_motion_exit_dark(void) { ui_g_run_motion_scene(LNV_GPU_BACKEND_D3D12, 3u); }
static void test_golden_ui_d3d12_motion_resize_light(void) { ui_g_run_motion_scene(LNV_GPU_BACKEND_D3D12, 4u); }
static void test_golden_ui_d3d12_motion_resize_dark(void) { ui_g_run_motion_scene(LNV_GPU_BACKEND_D3D12, 5u); }
static void test_golden_ui_d3d12_motion_fly_light(void) { ui_g_run_motion_scene(LNV_GPU_BACKEND_D3D12, 6u); }
static void test_golden_ui_d3d12_motion_fly_dark(void) { ui_g_run_motion_scene(LNV_GPU_BACKEND_D3D12, 7u); }
LNV_TEST_SUITE(golden_ui_d3d12) = {
    {"golden.d3d12.ui_widgets_p1_100", test_golden_ui_d3d12_p1},
    {"golden.d3d12.ui_widgets_p2_100", test_golden_ui_d3d12_p2},
    {"golden.d3d12.ui_widgets_p3_text_100", test_golden_ui_d3d12_p3},
    {"golden.d3d12.ui_widgets_real_font_100", test_golden_ui_d3d12_real_font},
    {"golden.d3d12.ui_video_view_100", test_golden_ui_d3d12_video_view},
    {"golden.d3d12.ui_rich_text_100", test_golden_ui_d3d12_rich_text},
    {"golden.d3d12.ui_widgets_pro_100", test_golden_ui_d3d12_pro},
    {"golden.d3d12.ui_t5_06_100", test_golden_ui_d3d12_t5_06},
    {"golden.d3d12.ui_t5_08_icons_regression", test_golden_ui_d3d12_t5_08_icons},
    {"golden.d3d12.ui_scrollbars_light", test_golden_ui_d3d12_scrollbars_light},
    {"golden.d3d12.ui_scrollbars_dark_rtl", test_golden_ui_d3d12_scrollbars_dark},
    {"golden.d3d12.ui_cover_wall_light", test_golden_ui_d3d12_cover_wall_light},
    {"golden.d3d12.ui_cover_wall_dark_rtl", test_golden_ui_d3d12_cover_wall_dark},
    {"golden.d3d12.ui_letter_spacing", test_golden_ui_d3d12_letter_spacing},
    {"golden.d3d12.ui_font_features", test_golden_ui_d3d12_font_features},
    {"golden.d3d12.ui_text_fit", test_golden_ui_d3d12_text_fit},
    {"golden.d3d12.ui_effects_light", test_golden_ui_d3d12_effects_light},
    {"golden.d3d12.ui_effects_dark", test_golden_ui_d3d12_effects_dark},
    {"golden.d3d12.ui_effects_reduced", test_golden_ui_d3d12_effects_reduced},
    {"golden.d3d12.ui_bloom_light", test_golden_ui_d3d12_bloom_light},
    {"golden.d3d12.ui_bloom_dark", test_golden_ui_d3d12_bloom_dark},
    {"golden.d3d12.ui_drag_line", test_golden_ui_d3d12_drag_line},
    {"golden.d3d12.ui_drag_target", test_golden_ui_d3d12_drag_target},
    {"golden.d3d12.ui_drag_nowhere", test_golden_ui_d3d12_drag_nowhere},
    {"golden.d3d12.ui_reorder_list", test_golden_ui_d3d12_reorder_list},
    {"golden.d3d12.ui_reorder_grid", test_golden_ui_d3d12_reorder_grid},
    {"golden.d3d12.ui_reorder_rows", test_golden_ui_d3d12_reorder_rows},
    {"golden.d3d12.ui_calendar_light", test_golden_ui_d3d12_calendar_light},
    {"golden.d3d12.ui_calendar_dark", test_golden_ui_d3d12_calendar_dark},
    {"golden.d3d12.ui_calendar_contrast", test_golden_ui_d3d12_calendar_contrast},
    {"golden.d3d12.ui_calendar_rtl", test_golden_ui_d3d12_calendar_rtl},
    {"golden.d3d12.ui_date_time_picker_light", test_golden_ui_d3d12_date_time_picker_light},
    {"golden.d3d12.ui_date_time_picker_dark", test_golden_ui_d3d12_date_time_picker_dark},
    {"golden.d3d12.ui_date_time_picker_contrast", test_golden_ui_d3d12_date_time_picker_contrast},
    {"golden.d3d12.ui_date_time_picker_rtl", test_golden_ui_d3d12_date_time_picker_rtl},
    {"golden.d3d12.ui_color_picker_light", test_golden_ui_d3d12_color_picker_light},
    {"golden.d3d12.ui_color_picker_dark", test_golden_ui_d3d12_color_picker_dark},
    {"golden.d3d12.ui_color_picker_contrast", test_golden_ui_d3d12_color_picker_contrast},
    {"golden.d3d12.ui_color_picker_rtl", test_golden_ui_d3d12_color_picker_rtl},
#if defined(LNV_GOLDEN_HAS_UI_INTERNAL)
    {"golden.d3d12.ui_font_picker_light", test_golden_ui_d3d12_font_picker_light},
    {"golden.d3d12.ui_font_picker_dark", test_golden_ui_d3d12_font_picker_dark},
#endif
    {"golden.d3d12.ui_reorder_tree", test_golden_ui_d3d12_reorder_tree},
    {"golden.d3d12.ui_reorder_tree_into", test_golden_ui_d3d12_reorder_tree_into},
    {"golden.d3d12.ui_reorder_tabs", test_golden_ui_d3d12_reorder_tabs},
    {"golden.d3d12.ui_reorder_tabs_rtl", test_golden_ui_d3d12_reorder_tabs_rtl},
    {"golden.d3d12.ui_scroll_area_light", test_golden_ui_d3d12_scroll_area_light},
    {"golden.d3d12.ui_scroll_area_dark", test_golden_ui_d3d12_scroll_area_dark},
    {"golden.d3d12.ui_scroll_area_contrast", test_golden_ui_d3d12_scroll_area_contrast},
    {"golden.d3d12.ui_default_rules", test_golden_ui_d3d12_default_rules},
    {"golden.d3d12.ui_text_drop", test_golden_ui_d3d12_text_drop},
    {"golden.d3d12.ui_text_drag", test_golden_ui_d3d12_text_drag},
    {"golden.d3d12.ui_text_overflow_justify_deco", test_golden_ui_d3d12_text_ojd},
    {"golden.d3d12.ui_text_effects_dark_125", test_golden_ui_d3d12_text_effects},
    {"golden.d3d12.ui_animated_image_dark_125", test_golden_ui_d3d12_animated_image},
    {"golden.d3d12.ui_sticky_light_125", test_golden_ui_d3d12_sticky},
    {"golden.d3d12.ui_particles_dark_100", test_golden_ui_d3d12_particles},
    {"golden.d3d12.ui_tilt_light_125", test_golden_ui_d3d12_tilt},
    {"golden.d3d12.ui_glass_light_125", test_golden_ui_d3d12_glass_light},
    {"golden.d3d12.ui_glass_dark_100", test_golden_ui_d3d12_glass_dark},
    {"golden.d3d12.ui_dock_drag_light_125", test_golden_ui_d3d12_dock_drag_light},
    {"golden.d3d12.ui_dock_drag_dark_100", test_golden_ui_d3d12_dock_drag_dark},
    {"golden.d3d12.ui_dock_drag_contrast_100", test_golden_ui_d3d12_dock_drag_contrast},
    {"golden.d3d12.ui_dock_drag_rtl_100", test_golden_ui_d3d12_dock_drag_rtl},
    {"golden.d3d12.ui_wide_accent", test_golden_ui_d3d12_wide},
    {"golden.d3d12.ui_progress_calm_125", test_golden_ui_d3d12_progress_calm},
    {"golden.d3d12.ui_progress_begun", test_golden_ui_d3d12_progress_begun},
    {"golden.d3d12.ui_every_frame", test_golden_ui_d3d12_every_frame},
    {"golden.d3d12.ui_dock_space_100", test_golden_ui_d3d12_dock_space},
    {"golden.d3d12.ui_text_area_wrap_sel_light_100", test_golden_ui_d3d12_ta_light},
    {"golden.d3d12.ui_text_area_wrap_sel_dark_100", test_golden_ui_d3d12_ta_dark},
    {"golden.d3d12.ui_text_area_wrap_sel_rtl_100", test_golden_ui_d3d12_ta_rtl},
    {"golden.d3d12.ui_combo_toast_light_100", test_golden_ui_d3d12_ct_light},
    {"golden.d3d12.ui_combo_toast_dark_100", test_golden_ui_d3d12_ct_dark},
    {"golden.d3d12.ui_combo_toast_rtl_100", test_golden_ui_d3d12_ct_rtl},
    {"golden.d3d12.ui_pr3_widgets_light_100", test_golden_ui_d3d12_pr3_light},
    {"golden.d3d12.ui_pr3_widgets_dark_100", test_golden_ui_d3d12_pr3_dark},
    {"golden.d3d12.ui_pr3_widgets_rtl_100", test_golden_ui_d3d12_pr3_rtl},
#if defined(LNV_GOLDEN_HAS_UI_INTERNAL)
    {"golden.d3d12.ui_multi_viewport_100", test_golden_ui_d3d12_multi_viewport},
#endif
    {"golden.d3d12.ui_workbench_chrome", test_golden_ui_d3d12_workbench_chrome},
    {"golden.d3d12.ui_workbench_chrome_dark", test_golden_ui_d3d12_workbench_chrome_dark},
    {"golden.d3d12.ui_workbench_chrome_150", test_golden_ui_d3d12_workbench_chrome_150},
    {"golden.d3d12.ui_workbench_chrome_rtl", test_golden_ui_d3d12_workbench_chrome_rtl},
    {"golden.d3d12.ui_command_palette", test_golden_ui_d3d12_command_palette},
    {"golden.d3d12.ui_command_palette_dark", test_golden_ui_d3d12_command_palette_dark},
    {"golden.d3d12.ui_command_palette_rtl", test_golden_ui_d3d12_command_palette_rtl},
    {"golden.d3d12.ui_doc_tabs", test_golden_ui_d3d12_doc_tabs},
    {"golden.d3d12.ui_edge_fade", test_golden_ui_d3d12_edge_fade},
    {"golden.d3d12.ui_motion_enter_light", test_golden_ui_d3d12_motion_enter_light},
    {"golden.d3d12.ui_motion_enter_dark", test_golden_ui_d3d12_motion_enter_dark},
    {"golden.d3d12.ui_motion_exit_light", test_golden_ui_d3d12_motion_exit_light},
    {"golden.d3d12.ui_motion_exit_dark", test_golden_ui_d3d12_motion_exit_dark},
    {"golden.d3d12.ui_motion_resize_light", test_golden_ui_d3d12_motion_resize_light},
    {"golden.d3d12.ui_motion_resize_dark", test_golden_ui_d3d12_motion_resize_dark},
    {"golden.d3d12.ui_motion_fly_light", test_golden_ui_d3d12_motion_fly_light},
    {"golden.d3d12.ui_motion_fly_dark", test_golden_ui_d3d12_motion_fly_dark},
};
LNV_TEST_SUITE_COUNT(golden_ui_d3d12);
#endif

#if defined(LNV_GOLDEN_VULKAN)
static void test_golden_ui_vulkan_p1(void) { ui_g_run_p1_scene(LNV_GPU_BACKEND_VULKAN); }
static void test_golden_ui_vulkan_p2(void) { ui_g_run_p2_scene(LNV_GPU_BACKEND_VULKAN); }
static void test_golden_ui_vulkan_p3(void) { ui_g_run_p3_text_scene(LNV_GPU_BACKEND_VULKAN); }
static void test_golden_ui_vulkan_real_font(void) { ui_g_run_real_font_scene(LNV_GPU_BACKEND_VULKAN); }
static void test_golden_ui_vulkan_video_view(void) { ui_g_run_video_view_scene(LNV_GPU_BACKEND_VULKAN); }
static void test_golden_ui_vulkan_rich_text(void) { ui_g_run_rich_text_scene(LNV_GPU_BACKEND_VULKAN); }
static void test_golden_ui_vulkan_pro(void) { ui_g_run_pro_widgets_scene(LNV_GPU_BACKEND_VULKAN); }
static void test_golden_ui_vulkan_t5_06(void) { ui_g_run_t5_06_scene(LNV_GPU_BACKEND_VULKAN); }
static void test_golden_ui_vulkan_scrollbars_light(void) { ui_g_run_scrollbars_scene(LNV_GPU_BACKEND_VULKAN, 0u); }
static void test_golden_ui_vulkan_progress_begun(void) { ui_g_run_progress_begun(LNV_GPU_BACKEND_VULKAN); }
static void test_golden_ui_vulkan_every_frame(void) { ui_g_run_every_frame(LNV_GPU_BACKEND_VULKAN); }
static void test_golden_ui_vulkan_scrollbars_dark(void) { ui_g_run_scrollbars_scene(LNV_GPU_BACKEND_VULKAN, 1u); }
static void test_golden_ui_vulkan_cover_wall_light(void) { ui_g_run_cover_wall_scene(LNV_GPU_BACKEND_VULKAN, 0u); }
static void test_golden_ui_vulkan_cover_wall_dark(void) { ui_g_run_cover_wall_scene(LNV_GPU_BACKEND_VULKAN, 1u); }
static void test_golden_ui_vulkan_letter_spacing(void) { ui_g_run_text_props_scene(LNV_GPU_BACKEND_VULKAN, 0u); }
static void test_golden_ui_vulkan_font_features(void) { ui_g_run_text_props_scene(LNV_GPU_BACKEND_VULKAN, 1u); }
static void test_golden_ui_vulkan_text_fit(void) { ui_g_run_text_props_scene(LNV_GPU_BACKEND_VULKAN, 2u); }
static void test_golden_ui_vulkan_effects_light(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_VULKAN, 0u); }
static void test_golden_ui_vulkan_effects_dark(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_VULKAN, 1u); }
static void test_golden_ui_vulkan_effects_reduced(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_VULKAN, 2u); }
static void test_golden_ui_vulkan_bloom_light(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_VULKAN, 3u); }
static void test_golden_ui_vulkan_bloom_dark(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_VULKAN, 4u); }
static void test_golden_ui_vulkan_drag_line(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_VULKAN, 5u); }
static void test_golden_ui_vulkan_drag_target(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_VULKAN, 6u); }
static void test_golden_ui_vulkan_drag_nowhere(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_VULKAN, 7u); }
static void test_golden_ui_vulkan_reorder_list(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_VULKAN, 8u); }
static void test_golden_ui_vulkan_reorder_grid(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_VULKAN, 9u); }
static void test_golden_ui_vulkan_reorder_rows(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_VULKAN, 10u); }
static void test_golden_ui_vulkan_calendar_light(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_VULKAN, 11u); }
static void test_golden_ui_vulkan_calendar_dark(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_VULKAN, 12u); }
static void test_golden_ui_vulkan_calendar_contrast(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_VULKAN, 13u); }
static void test_golden_ui_vulkan_calendar_rtl(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_VULKAN, 14u); }
static void test_golden_ui_vulkan_date_time_picker_light(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_VULKAN, 15u); }
static void test_golden_ui_vulkan_date_time_picker_dark(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_VULKAN, 16u); }
static void test_golden_ui_vulkan_date_time_picker_contrast(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_VULKAN, 17u); }
static void test_golden_ui_vulkan_date_time_picker_rtl(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_VULKAN, 18u); }
static void test_golden_ui_vulkan_color_picker_light(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_VULKAN, 19u); }
static void test_golden_ui_vulkan_color_picker_dark(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_VULKAN, 20u); }
static void test_golden_ui_vulkan_color_picker_contrast(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_VULKAN, 21u); }
static void test_golden_ui_vulkan_color_picker_rtl(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_VULKAN, 22u); }
#if defined(LNV_GOLDEN_HAS_UI_INTERNAL)
static void test_golden_ui_vulkan_font_picker_light(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_VULKAN, 23u); }
static void test_golden_ui_vulkan_font_picker_dark(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_VULKAN, 24u); }
#endif
static void test_golden_ui_vulkan_reorder_tree(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_VULKAN, 25u); }
static void test_golden_ui_vulkan_reorder_tree_into(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_VULKAN, 26u); }
static void test_golden_ui_vulkan_reorder_tabs(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_VULKAN, 27u); }
static void test_golden_ui_vulkan_reorder_tabs_rtl(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_VULKAN, 28u); }
static void test_golden_ui_vulkan_scroll_area_light(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_VULKAN, 29u); }
static void test_golden_ui_vulkan_scroll_area_dark(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_VULKAN, 30u); }
static void test_golden_ui_vulkan_scroll_area_contrast(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_VULKAN, 31u); }
static void test_golden_ui_vulkan_default_rules(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_VULKAN, 32u); }
static void test_golden_ui_vulkan_text_drop(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_VULKAN, 33u); }
static void test_golden_ui_vulkan_text_drag(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_VULKAN, 34u); }
static void test_golden_ui_vulkan_text_ojd(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_VULKAN, 35u); }
static void test_golden_ui_vulkan_text_effects(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_VULKAN, 36u); }
static void test_golden_ui_vulkan_animated_image(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_VULKAN, 37u); }
static void test_golden_ui_vulkan_sticky(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_VULKAN, 38u); }
static void test_golden_ui_vulkan_particles(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_VULKAN, 39u); }
static void test_golden_ui_vulkan_tilt(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_VULKAN, 40u); }
static void test_golden_ui_vulkan_glass_light(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_VULKAN, 41u); }
static void test_golden_ui_vulkan_glass_dark(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_VULKAN, 42u); }
static void test_golden_ui_vulkan_dock_drag_light(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_VULKAN, 45u); }
static void test_golden_ui_vulkan_dock_drag_dark(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_VULKAN, 46u); }
static void test_golden_ui_vulkan_dock_drag_contrast(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_VULKAN, 47u); }
static void test_golden_ui_vulkan_dock_drag_rtl(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_VULKAN, 48u); }
static void test_golden_ui_vulkan_wide(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_VULKAN, 43u); }
static void test_golden_ui_vulkan_progress_calm(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_VULKAN, 44u); }
static void test_golden_ui_vulkan_t5_08_icons(void) { ui_g_run_t5_08_icons_regression(LNV_GPU_BACKEND_VULKAN); }
static void test_golden_ui_vulkan_dock_space(void) { ui_g_run_dock_space_scene(LNV_GPU_BACKEND_VULKAN); }
static void test_golden_ui_vulkan_ta_light(void) { ui_g_run_text_area_wrap_sel_scene(LNV_GPU_BACKEND_VULKAN, 0u); }
static void test_golden_ui_vulkan_ta_dark(void) { ui_g_run_text_area_wrap_sel_scene(LNV_GPU_BACKEND_VULKAN, 1u); }
static void test_golden_ui_vulkan_ta_rtl(void) { ui_g_run_text_area_wrap_sel_scene(LNV_GPU_BACKEND_VULKAN, 2u); }
static void test_golden_ui_vulkan_ct_light(void) { ui_g_run_combo_toast_scene(LNV_GPU_BACKEND_VULKAN, 0u); }
static void test_golden_ui_vulkan_ct_dark(void) { ui_g_run_combo_toast_scene(LNV_GPU_BACKEND_VULKAN, 1u); }
static void test_golden_ui_vulkan_ct_rtl(void) { ui_g_run_combo_toast_scene(LNV_GPU_BACKEND_VULKAN, 2u); }
static void test_golden_ui_vulkan_pr3_light(void) { ui_g_run_pr3_widgets_scene(LNV_GPU_BACKEND_VULKAN, 0u); }
static void test_golden_ui_vulkan_pr3_dark(void) { ui_g_run_pr3_widgets_scene(LNV_GPU_BACKEND_VULKAN, 1u); }
static void test_golden_ui_vulkan_pr3_rtl(void) { ui_g_run_pr3_widgets_scene(LNV_GPU_BACKEND_VULKAN, 2u); }
#if defined(LNV_GOLDEN_HAS_UI_INTERNAL)
static void test_golden_ui_vulkan_multi_viewport(void) { ui_g_run_multi_viewport_scene(LNV_GPU_BACKEND_VULKAN); }
#endif
static void test_golden_ui_vulkan_workbench_chrome(void) { ui_g_run_workbench_chrome_scene(LNV_GPU_BACKEND_VULKAN, 0u); }
static void test_golden_ui_vulkan_workbench_chrome_dark(void) { ui_g_run_workbench_chrome_scene(LNV_GPU_BACKEND_VULKAN, 1u); }
static void test_golden_ui_vulkan_workbench_chrome_150(void) { ui_g_run_workbench_chrome_scene(LNV_GPU_BACKEND_VULKAN, 2u); }
static void test_golden_ui_vulkan_workbench_chrome_rtl(void) { ui_g_run_workbench_chrome_scene(LNV_GPU_BACKEND_VULKAN, 3u); }
static void test_golden_ui_vulkan_command_palette(void) { ui_g_run_command_palette_scene(LNV_GPU_BACKEND_VULKAN, 0u); }
static void test_golden_ui_vulkan_command_palette_dark(void) { ui_g_run_command_palette_scene(LNV_GPU_BACKEND_VULKAN, 1u); }
static void test_golden_ui_vulkan_command_palette_rtl(void) { ui_g_run_command_palette_scene(LNV_GPU_BACKEND_VULKAN, 2u); }
static void test_golden_ui_vulkan_doc_tabs(void) { ui_g_run_doc_tabs_scene(LNV_GPU_BACKEND_VULKAN); }
static void test_golden_ui_vulkan_edge_fade(void) { ui_g_run_edge_fade_scene(LNV_GPU_BACKEND_VULKAN); }
static void test_golden_ui_vulkan_motion_enter_light(void) { ui_g_run_motion_scene(LNV_GPU_BACKEND_VULKAN, 0u); }
static void test_golden_ui_vulkan_motion_enter_dark(void) { ui_g_run_motion_scene(LNV_GPU_BACKEND_VULKAN, 1u); }
static void test_golden_ui_vulkan_motion_exit_light(void) { ui_g_run_motion_scene(LNV_GPU_BACKEND_VULKAN, 2u); }
static void test_golden_ui_vulkan_motion_exit_dark(void) { ui_g_run_motion_scene(LNV_GPU_BACKEND_VULKAN, 3u); }
static void test_golden_ui_vulkan_motion_resize_light(void) { ui_g_run_motion_scene(LNV_GPU_BACKEND_VULKAN, 4u); }
static void test_golden_ui_vulkan_motion_resize_dark(void) { ui_g_run_motion_scene(LNV_GPU_BACKEND_VULKAN, 5u); }
static void test_golden_ui_vulkan_motion_fly_light(void) { ui_g_run_motion_scene(LNV_GPU_BACKEND_VULKAN, 6u); }
static void test_golden_ui_vulkan_motion_fly_dark(void) { ui_g_run_motion_scene(LNV_GPU_BACKEND_VULKAN, 7u); }
LNV_TEST_SUITE(golden_ui_vulkan) = {
    {"golden.vulkan.ui_widgets_p1_100", test_golden_ui_vulkan_p1},
    {"golden.vulkan.ui_widgets_p2_100", test_golden_ui_vulkan_p2},
    {"golden.vulkan.ui_widgets_p3_text_100", test_golden_ui_vulkan_p3},
    {"golden.vulkan.ui_widgets_real_font_100", test_golden_ui_vulkan_real_font},
    {"golden.vulkan.ui_video_view_100", test_golden_ui_vulkan_video_view},
    {"golden.vulkan.ui_rich_text_100", test_golden_ui_vulkan_rich_text},
    {"golden.vulkan.ui_widgets_pro_100", test_golden_ui_vulkan_pro},
    {"golden.vulkan.ui_t5_06_100", test_golden_ui_vulkan_t5_06},
    {"golden.vulkan.ui_t5_08_icons_regression", test_golden_ui_vulkan_t5_08_icons},
    {"golden.vulkan.ui_scrollbars_light", test_golden_ui_vulkan_scrollbars_light},
    {"golden.vulkan.ui_progress_begun", test_golden_ui_vulkan_progress_begun},
    {"golden.vulkan.ui_every_frame", test_golden_ui_vulkan_every_frame},
    {"golden.vulkan.ui_scrollbars_dark_rtl", test_golden_ui_vulkan_scrollbars_dark},
    {"golden.vulkan.ui_cover_wall_light", test_golden_ui_vulkan_cover_wall_light},
    {"golden.vulkan.ui_cover_wall_dark_rtl", test_golden_ui_vulkan_cover_wall_dark},
    {"golden.vulkan.ui_letter_spacing", test_golden_ui_vulkan_letter_spacing},
    {"golden.vulkan.ui_font_features", test_golden_ui_vulkan_font_features},
    {"golden.vulkan.ui_text_fit", test_golden_ui_vulkan_text_fit},
    {"golden.vulkan.ui_effects_light", test_golden_ui_vulkan_effects_light},
    {"golden.vulkan.ui_effects_dark", test_golden_ui_vulkan_effects_dark},
    {"golden.vulkan.ui_effects_reduced", test_golden_ui_vulkan_effects_reduced},
    {"golden.vulkan.ui_bloom_light", test_golden_ui_vulkan_bloom_light},
    {"golden.vulkan.ui_bloom_dark", test_golden_ui_vulkan_bloom_dark},
    {"golden.vulkan.ui_drag_line", test_golden_ui_vulkan_drag_line},
    {"golden.vulkan.ui_drag_target", test_golden_ui_vulkan_drag_target},
    {"golden.vulkan.ui_drag_nowhere", test_golden_ui_vulkan_drag_nowhere},
    {"golden.vulkan.ui_reorder_list", test_golden_ui_vulkan_reorder_list},
    {"golden.vulkan.ui_reorder_grid", test_golden_ui_vulkan_reorder_grid},
    {"golden.vulkan.ui_reorder_rows", test_golden_ui_vulkan_reorder_rows},
    {"golden.vulkan.ui_calendar_light", test_golden_ui_vulkan_calendar_light},
    {"golden.vulkan.ui_calendar_dark", test_golden_ui_vulkan_calendar_dark},
    {"golden.vulkan.ui_calendar_contrast", test_golden_ui_vulkan_calendar_contrast},
    {"golden.vulkan.ui_calendar_rtl", test_golden_ui_vulkan_calendar_rtl},
    {"golden.vulkan.ui_date_time_picker_light", test_golden_ui_vulkan_date_time_picker_light},
    {"golden.vulkan.ui_date_time_picker_dark", test_golden_ui_vulkan_date_time_picker_dark},
    {"golden.vulkan.ui_date_time_picker_contrast", test_golden_ui_vulkan_date_time_picker_contrast},
    {"golden.vulkan.ui_date_time_picker_rtl", test_golden_ui_vulkan_date_time_picker_rtl},
    {"golden.vulkan.ui_color_picker_light", test_golden_ui_vulkan_color_picker_light},
    {"golden.vulkan.ui_color_picker_dark", test_golden_ui_vulkan_color_picker_dark},
    {"golden.vulkan.ui_color_picker_contrast", test_golden_ui_vulkan_color_picker_contrast},
    {"golden.vulkan.ui_color_picker_rtl", test_golden_ui_vulkan_color_picker_rtl},
#if defined(LNV_GOLDEN_HAS_UI_INTERNAL)
    {"golden.vulkan.ui_font_picker_light", test_golden_ui_vulkan_font_picker_light},
    {"golden.vulkan.ui_font_picker_dark", test_golden_ui_vulkan_font_picker_dark},
#endif
    {"golden.vulkan.ui_reorder_tree", test_golden_ui_vulkan_reorder_tree},
    {"golden.vulkan.ui_reorder_tree_into", test_golden_ui_vulkan_reorder_tree_into},
    {"golden.vulkan.ui_reorder_tabs", test_golden_ui_vulkan_reorder_tabs},
    {"golden.vulkan.ui_reorder_tabs_rtl", test_golden_ui_vulkan_reorder_tabs_rtl},
    {"golden.vulkan.ui_scroll_area_light", test_golden_ui_vulkan_scroll_area_light},
    {"golden.vulkan.ui_scroll_area_dark", test_golden_ui_vulkan_scroll_area_dark},
    {"golden.vulkan.ui_scroll_area_contrast", test_golden_ui_vulkan_scroll_area_contrast},
    {"golden.vulkan.ui_default_rules", test_golden_ui_vulkan_default_rules},
    {"golden.vulkan.ui_text_drop", test_golden_ui_vulkan_text_drop},
    {"golden.vulkan.ui_text_drag", test_golden_ui_vulkan_text_drag},
    {"golden.vulkan.ui_text_overflow_justify_deco", test_golden_ui_vulkan_text_ojd},
    {"golden.vulkan.ui_text_effects_dark_125", test_golden_ui_vulkan_text_effects},
    {"golden.vulkan.ui_animated_image_dark_125", test_golden_ui_vulkan_animated_image},
    {"golden.vulkan.ui_sticky_light_125", test_golden_ui_vulkan_sticky},
    {"golden.vulkan.ui_particles_dark_100", test_golden_ui_vulkan_particles},
    {"golden.vulkan.ui_tilt_light_125", test_golden_ui_vulkan_tilt},
    {"golden.vulkan.ui_glass_light_125", test_golden_ui_vulkan_glass_light},
    {"golden.vulkan.ui_glass_dark_100", test_golden_ui_vulkan_glass_dark},
    {"golden.vulkan.ui_dock_drag_light_125", test_golden_ui_vulkan_dock_drag_light},
    {"golden.vulkan.ui_dock_drag_dark_100", test_golden_ui_vulkan_dock_drag_dark},
    {"golden.vulkan.ui_dock_drag_contrast_100", test_golden_ui_vulkan_dock_drag_contrast},
    {"golden.vulkan.ui_dock_drag_rtl_100", test_golden_ui_vulkan_dock_drag_rtl},
    {"golden.vulkan.ui_wide_accent", test_golden_ui_vulkan_wide},
    {"golden.vulkan.ui_progress_calm_125", test_golden_ui_vulkan_progress_calm},
    {"golden.vulkan.ui_dock_space_100", test_golden_ui_vulkan_dock_space},
    {"golden.vulkan.ui_text_area_wrap_sel_light_100", test_golden_ui_vulkan_ta_light},
    {"golden.vulkan.ui_text_area_wrap_sel_dark_100", test_golden_ui_vulkan_ta_dark},
    {"golden.vulkan.ui_text_area_wrap_sel_rtl_100", test_golden_ui_vulkan_ta_rtl},
    {"golden.vulkan.ui_combo_toast_light_100", test_golden_ui_vulkan_ct_light},
    {"golden.vulkan.ui_combo_toast_dark_100", test_golden_ui_vulkan_ct_dark},
    {"golden.vulkan.ui_combo_toast_rtl_100", test_golden_ui_vulkan_ct_rtl},
    {"golden.vulkan.ui_pr3_widgets_light_100", test_golden_ui_vulkan_pr3_light},
    {"golden.vulkan.ui_pr3_widgets_dark_100", test_golden_ui_vulkan_pr3_dark},
    {"golden.vulkan.ui_pr3_widgets_rtl_100", test_golden_ui_vulkan_pr3_rtl},
#if defined(LNV_GOLDEN_HAS_UI_INTERNAL)
    {"golden.vulkan.ui_multi_viewport_100", test_golden_ui_vulkan_multi_viewport},
#endif
    {"golden.vulkan.ui_workbench_chrome", test_golden_ui_vulkan_workbench_chrome},
    {"golden.vulkan.ui_workbench_chrome_dark", test_golden_ui_vulkan_workbench_chrome_dark},
    {"golden.vulkan.ui_workbench_chrome_150", test_golden_ui_vulkan_workbench_chrome_150},
    {"golden.vulkan.ui_workbench_chrome_rtl", test_golden_ui_vulkan_workbench_chrome_rtl},
    {"golden.vulkan.ui_command_palette", test_golden_ui_vulkan_command_palette},
    {"golden.vulkan.ui_command_palette_dark", test_golden_ui_vulkan_command_palette_dark},
    {"golden.vulkan.ui_command_palette_rtl", test_golden_ui_vulkan_command_palette_rtl},
    {"golden.vulkan.ui_doc_tabs", test_golden_ui_vulkan_doc_tabs},
    {"golden.vulkan.ui_edge_fade", test_golden_ui_vulkan_edge_fade},
    {"golden.vulkan.ui_motion_enter_light", test_golden_ui_vulkan_motion_enter_light},
    {"golden.vulkan.ui_motion_enter_dark", test_golden_ui_vulkan_motion_enter_dark},
    {"golden.vulkan.ui_motion_exit_light", test_golden_ui_vulkan_motion_exit_light},
    {"golden.vulkan.ui_motion_exit_dark", test_golden_ui_vulkan_motion_exit_dark},
    {"golden.vulkan.ui_motion_resize_light", test_golden_ui_vulkan_motion_resize_light},
    {"golden.vulkan.ui_motion_resize_dark", test_golden_ui_vulkan_motion_resize_dark},
    {"golden.vulkan.ui_motion_fly_light", test_golden_ui_vulkan_motion_fly_light},
    {"golden.vulkan.ui_motion_fly_dark", test_golden_ui_vulkan_motion_fly_dark},
};
LNV_TEST_SUITE_COUNT(golden_ui_vulkan);
#endif

#if defined(LNV_GOLDEN_METAL)
static void test_golden_ui_metal_p1(void) { ui_g_run_p1_scene(LNV_GPU_BACKEND_METAL); }
static void test_golden_ui_metal_p2(void) { ui_g_run_p2_scene(LNV_GPU_BACKEND_METAL); }
static void test_golden_ui_metal_p3(void) { ui_g_run_p3_text_scene(LNV_GPU_BACKEND_METAL); }
static void test_golden_ui_metal_real_font(void) { ui_g_run_real_font_scene(LNV_GPU_BACKEND_METAL); }
static void test_golden_ui_metal_video_view(void) { ui_g_run_video_view_scene(LNV_GPU_BACKEND_METAL); }
static void test_golden_ui_metal_rich_text(void) { ui_g_run_rich_text_scene(LNV_GPU_BACKEND_METAL); }
static void test_golden_ui_metal_pro(void) { ui_g_run_pro_widgets_scene(LNV_GPU_BACKEND_METAL); }
static void test_golden_ui_metal_t5_06(void) { ui_g_run_t5_06_scene(LNV_GPU_BACKEND_METAL); }
static void test_golden_ui_metal_scrollbars_light(void) { ui_g_run_scrollbars_scene(LNV_GPU_BACKEND_METAL, 0u); }
static void test_golden_ui_metal_scrollbars_dark(void) { ui_g_run_scrollbars_scene(LNV_GPU_BACKEND_METAL, 1u); }
static void test_golden_ui_metal_cover_wall_light(void) { ui_g_run_cover_wall_scene(LNV_GPU_BACKEND_METAL, 0u); }
static void test_golden_ui_metal_cover_wall_dark(void) { ui_g_run_cover_wall_scene(LNV_GPU_BACKEND_METAL, 1u); }
static void test_golden_ui_metal_letter_spacing(void) { ui_g_run_text_props_scene(LNV_GPU_BACKEND_METAL, 0u); }
static void test_golden_ui_metal_font_features(void) { ui_g_run_text_props_scene(LNV_GPU_BACKEND_METAL, 1u); }
static void test_golden_ui_metal_text_fit(void) { ui_g_run_text_props_scene(LNV_GPU_BACKEND_METAL, 2u); }
static void test_golden_ui_metal_effects_light(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_METAL, 0u); }
static void test_golden_ui_metal_effects_dark(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_METAL, 1u); }
static void test_golden_ui_metal_effects_reduced(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_METAL, 2u); }
static void test_golden_ui_metal_bloom_light(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_METAL, 3u); }
static void test_golden_ui_metal_bloom_dark(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_METAL, 4u); }
static void test_golden_ui_metal_drag_line(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_METAL, 5u); }
static void test_golden_ui_metal_drag_target(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_METAL, 6u); }
static void test_golden_ui_metal_drag_nowhere(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_METAL, 7u); }
static void test_golden_ui_metal_reorder_list(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_METAL, 8u); }
static void test_golden_ui_metal_reorder_grid(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_METAL, 9u); }
static void test_golden_ui_metal_reorder_rows(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_METAL, 10u); }
static void test_golden_ui_metal_calendar_light(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_METAL, 11u); }
static void test_golden_ui_metal_calendar_dark(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_METAL, 12u); }
static void test_golden_ui_metal_calendar_contrast(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_METAL, 13u); }
static void test_golden_ui_metal_calendar_rtl(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_METAL, 14u); }
static void test_golden_ui_metal_date_time_picker_light(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_METAL, 15u); }
static void test_golden_ui_metal_date_time_picker_dark(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_METAL, 16u); }
static void test_golden_ui_metal_date_time_picker_contrast(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_METAL, 17u); }
static void test_golden_ui_metal_date_time_picker_rtl(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_METAL, 18u); }
static void test_golden_ui_metal_color_picker_light(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_METAL, 19u); }
static void test_golden_ui_metal_color_picker_dark(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_METAL, 20u); }
static void test_golden_ui_metal_color_picker_contrast(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_METAL, 21u); }
static void test_golden_ui_metal_color_picker_rtl(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_METAL, 22u); }
#if defined(LNV_GOLDEN_HAS_UI_INTERNAL)
static void test_golden_ui_metal_font_picker_light(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_METAL, 23u); }
static void test_golden_ui_metal_font_picker_dark(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_METAL, 24u); }
#endif
static void test_golden_ui_metal_reorder_tree(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_METAL, 25u); }
static void test_golden_ui_metal_reorder_tree_into(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_METAL, 26u); }
static void test_golden_ui_metal_reorder_tabs(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_METAL, 27u); }
static void test_golden_ui_metal_reorder_tabs_rtl(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_METAL, 28u); }
static void test_golden_ui_metal_scroll_area_light(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_METAL, 29u); }
static void test_golden_ui_metal_scroll_area_dark(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_METAL, 30u); }
static void test_golden_ui_metal_scroll_area_contrast(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_METAL, 31u); }
static void test_golden_ui_metal_default_rules(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_METAL, 32u); }
static void test_golden_ui_metal_text_drop(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_METAL, 33u); }
static void test_golden_ui_metal_text_drag(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_METAL, 34u); }
static void test_golden_ui_metal_text_ojd(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_METAL, 35u); }
static void test_golden_ui_metal_text_effects(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_METAL, 36u); }
static void test_golden_ui_metal_animated_image(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_METAL, 37u); }
static void test_golden_ui_metal_sticky(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_METAL, 38u); }
static void test_golden_ui_metal_particles(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_METAL, 39u); }
static void test_golden_ui_metal_tilt(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_METAL, 40u); }
static void test_golden_ui_metal_glass_light(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_METAL, 41u); }
static void test_golden_ui_metal_glass_dark(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_METAL, 42u); }
static void test_golden_ui_metal_dock_drag_light(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_METAL, 45u); }
static void test_golden_ui_metal_dock_drag_dark(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_METAL, 46u); }
static void test_golden_ui_metal_dock_drag_contrast(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_METAL, 47u); }
static void test_golden_ui_metal_dock_drag_rtl(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_METAL, 48u); }
static void test_golden_ui_metal_wide(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_METAL, 43u); }
static void test_golden_ui_metal_progress_calm(void) { ui_g_run_effects_scene(LNV_GPU_BACKEND_METAL, 44u); }
static void test_golden_ui_metal_progress_begun(void) { ui_g_run_progress_begun(LNV_GPU_BACKEND_METAL); }
static void test_golden_ui_metal_every_frame(void) { ui_g_run_every_frame(LNV_GPU_BACKEND_METAL); }
static void test_golden_ui_metal_t5_08_icons(void) { ui_g_run_t5_08_icons_regression(LNV_GPU_BACKEND_METAL); }
static void test_golden_ui_metal_dock_space(void) { ui_g_run_dock_space_scene(LNV_GPU_BACKEND_METAL); }
static void test_golden_ui_metal_ta_light(void) { ui_g_run_text_area_wrap_sel_scene(LNV_GPU_BACKEND_METAL, 0u); }
static void test_golden_ui_metal_ta_dark(void) { ui_g_run_text_area_wrap_sel_scene(LNV_GPU_BACKEND_METAL, 1u); }
static void test_golden_ui_metal_ta_rtl(void) { ui_g_run_text_area_wrap_sel_scene(LNV_GPU_BACKEND_METAL, 2u); }
static void test_golden_ui_metal_ct_light(void) { ui_g_run_combo_toast_scene(LNV_GPU_BACKEND_METAL, 0u); }
static void test_golden_ui_metal_ct_dark(void) { ui_g_run_combo_toast_scene(LNV_GPU_BACKEND_METAL, 1u); }
static void test_golden_ui_metal_ct_rtl(void) { ui_g_run_combo_toast_scene(LNV_GPU_BACKEND_METAL, 2u); }
static void test_golden_ui_metal_pr3_light(void) { ui_g_run_pr3_widgets_scene(LNV_GPU_BACKEND_METAL, 0u); }
static void test_golden_ui_metal_pr3_dark(void) { ui_g_run_pr3_widgets_scene(LNV_GPU_BACKEND_METAL, 1u); }
static void test_golden_ui_metal_pr3_rtl(void) { ui_g_run_pr3_widgets_scene(LNV_GPU_BACKEND_METAL, 2u); }
#if defined(LNV_GOLDEN_HAS_UI_INTERNAL)
static void test_golden_ui_metal_multi_viewport(void) { ui_g_run_multi_viewport_scene(LNV_GPU_BACKEND_METAL); }
#endif
static void test_golden_ui_metal_workbench_chrome(void) { ui_g_run_workbench_chrome_scene(LNV_GPU_BACKEND_METAL, 0u); }
static void test_golden_ui_metal_workbench_chrome_dark(void) { ui_g_run_workbench_chrome_scene(LNV_GPU_BACKEND_METAL, 1u); }
static void test_golden_ui_metal_workbench_chrome_150(void) { ui_g_run_workbench_chrome_scene(LNV_GPU_BACKEND_METAL, 2u); }
static void test_golden_ui_metal_workbench_chrome_rtl(void) { ui_g_run_workbench_chrome_scene(LNV_GPU_BACKEND_METAL, 3u); }
static void test_golden_ui_metal_command_palette(void) { ui_g_run_command_palette_scene(LNV_GPU_BACKEND_METAL, 0u); }
static void test_golden_ui_metal_command_palette_dark(void) { ui_g_run_command_palette_scene(LNV_GPU_BACKEND_METAL, 1u); }
static void test_golden_ui_metal_command_palette_rtl(void) { ui_g_run_command_palette_scene(LNV_GPU_BACKEND_METAL, 2u); }
static void test_golden_ui_metal_doc_tabs(void) { ui_g_run_doc_tabs_scene(LNV_GPU_BACKEND_METAL); }
static void test_golden_ui_metal_edge_fade(void) { ui_g_run_edge_fade_scene(LNV_GPU_BACKEND_METAL); }
static void test_golden_ui_metal_motion_enter_light(void) { ui_g_run_motion_scene(LNV_GPU_BACKEND_METAL, 0u); }
static void test_golden_ui_metal_motion_enter_dark(void) { ui_g_run_motion_scene(LNV_GPU_BACKEND_METAL, 1u); }
static void test_golden_ui_metal_motion_exit_light(void) { ui_g_run_motion_scene(LNV_GPU_BACKEND_METAL, 2u); }
static void test_golden_ui_metal_motion_exit_dark(void) { ui_g_run_motion_scene(LNV_GPU_BACKEND_METAL, 3u); }
static void test_golden_ui_metal_motion_resize_light(void) { ui_g_run_motion_scene(LNV_GPU_BACKEND_METAL, 4u); }
static void test_golden_ui_metal_motion_resize_dark(void) { ui_g_run_motion_scene(LNV_GPU_BACKEND_METAL, 5u); }
static void test_golden_ui_metal_motion_fly_light(void) { ui_g_run_motion_scene(LNV_GPU_BACKEND_METAL, 6u); }
static void test_golden_ui_metal_motion_fly_dark(void) { ui_g_run_motion_scene(LNV_GPU_BACKEND_METAL, 7u); }
LNV_TEST_SUITE(golden_ui_metal) = {
    {"golden.metal.ui_widgets_p1_100", test_golden_ui_metal_p1},
    {"golden.metal.ui_widgets_p2_100", test_golden_ui_metal_p2},
    {"golden.metal.ui_widgets_p3_text_100", test_golden_ui_metal_p3},
    {"golden.metal.ui_widgets_real_font_100", test_golden_ui_metal_real_font},
    {"golden.metal.ui_video_view_100", test_golden_ui_metal_video_view},
    {"golden.metal.ui_rich_text_100", test_golden_ui_metal_rich_text},
    {"golden.metal.ui_widgets_pro_100", test_golden_ui_metal_pro},
    {"golden.metal.ui_t5_06_100", test_golden_ui_metal_t5_06},
    {"golden.metal.ui_t5_08_icons_regression", test_golden_ui_metal_t5_08_icons},
    {"golden.metal.ui_scrollbars_light", test_golden_ui_metal_scrollbars_light},
    {"golden.metal.ui_scrollbars_dark_rtl", test_golden_ui_metal_scrollbars_dark},
    {"golden.metal.ui_cover_wall_light", test_golden_ui_metal_cover_wall_light},
    {"golden.metal.ui_cover_wall_dark_rtl", test_golden_ui_metal_cover_wall_dark},
    {"golden.metal.ui_letter_spacing", test_golden_ui_metal_letter_spacing},
    {"golden.metal.ui_font_features", test_golden_ui_metal_font_features},
    {"golden.metal.ui_text_fit", test_golden_ui_metal_text_fit},
    {"golden.metal.ui_effects_light", test_golden_ui_metal_effects_light},
    {"golden.metal.ui_effects_dark", test_golden_ui_metal_effects_dark},
    {"golden.metal.ui_effects_reduced", test_golden_ui_metal_effects_reduced},
    {"golden.metal.ui_bloom_light", test_golden_ui_metal_bloom_light},
    {"golden.metal.ui_bloom_dark", test_golden_ui_metal_bloom_dark},
    {"golden.metal.ui_drag_line", test_golden_ui_metal_drag_line},
    {"golden.metal.ui_drag_target", test_golden_ui_metal_drag_target},
    {"golden.metal.ui_drag_nowhere", test_golden_ui_metal_drag_nowhere},
    {"golden.metal.ui_reorder_list", test_golden_ui_metal_reorder_list},
    {"golden.metal.ui_reorder_grid", test_golden_ui_metal_reorder_grid},
    {"golden.metal.ui_reorder_rows", test_golden_ui_metal_reorder_rows},
    {"golden.metal.ui_calendar_light", test_golden_ui_metal_calendar_light},
    {"golden.metal.ui_calendar_dark", test_golden_ui_metal_calendar_dark},
    {"golden.metal.ui_calendar_contrast", test_golden_ui_metal_calendar_contrast},
    {"golden.metal.ui_calendar_rtl", test_golden_ui_metal_calendar_rtl},
    {"golden.metal.ui_date_time_picker_light", test_golden_ui_metal_date_time_picker_light},
    {"golden.metal.ui_date_time_picker_dark", test_golden_ui_metal_date_time_picker_dark},
    {"golden.metal.ui_date_time_picker_contrast", test_golden_ui_metal_date_time_picker_contrast},
    {"golden.metal.ui_date_time_picker_rtl", test_golden_ui_metal_date_time_picker_rtl},
    {"golden.metal.ui_color_picker_light", test_golden_ui_metal_color_picker_light},
    {"golden.metal.ui_color_picker_dark", test_golden_ui_metal_color_picker_dark},
    {"golden.metal.ui_color_picker_contrast", test_golden_ui_metal_color_picker_contrast},
    {"golden.metal.ui_color_picker_rtl", test_golden_ui_metal_color_picker_rtl},
#if defined(LNV_GOLDEN_HAS_UI_INTERNAL)
    {"golden.metal.ui_font_picker_light", test_golden_ui_metal_font_picker_light},
    {"golden.metal.ui_font_picker_dark", test_golden_ui_metal_font_picker_dark},
#endif
    {"golden.metal.ui_reorder_tree", test_golden_ui_metal_reorder_tree},
    {"golden.metal.ui_reorder_tree_into", test_golden_ui_metal_reorder_tree_into},
    {"golden.metal.ui_reorder_tabs", test_golden_ui_metal_reorder_tabs},
    {"golden.metal.ui_reorder_tabs_rtl", test_golden_ui_metal_reorder_tabs_rtl},
    {"golden.metal.ui_scroll_area_light", test_golden_ui_metal_scroll_area_light},
    {"golden.metal.ui_scroll_area_dark", test_golden_ui_metal_scroll_area_dark},
    {"golden.metal.ui_scroll_area_contrast", test_golden_ui_metal_scroll_area_contrast},
    {"golden.metal.ui_default_rules", test_golden_ui_metal_default_rules},
    {"golden.metal.ui_text_drop", test_golden_ui_metal_text_drop},
    {"golden.metal.ui_text_drag", test_golden_ui_metal_text_drag},
    {"golden.metal.ui_text_overflow_justify_deco", test_golden_ui_metal_text_ojd},
    {"golden.metal.ui_text_effects_dark_125", test_golden_ui_metal_text_effects},
    {"golden.metal.ui_animated_image_dark_125", test_golden_ui_metal_animated_image},
    {"golden.metal.ui_sticky_light_125", test_golden_ui_metal_sticky},
    {"golden.metal.ui_particles_dark_100", test_golden_ui_metal_particles},
    {"golden.metal.ui_tilt_light_125", test_golden_ui_metal_tilt},
    {"golden.metal.ui_glass_light_125", test_golden_ui_metal_glass_light},
    {"golden.metal.ui_glass_dark_100", test_golden_ui_metal_glass_dark},
    {"golden.metal.ui_dock_drag_light_125", test_golden_ui_metal_dock_drag_light},
    {"golden.metal.ui_dock_drag_dark_100", test_golden_ui_metal_dock_drag_dark},
    {"golden.metal.ui_dock_drag_contrast_100", test_golden_ui_metal_dock_drag_contrast},
    {"golden.metal.ui_dock_drag_rtl_100", test_golden_ui_metal_dock_drag_rtl},
    {"golden.metal.ui_wide_accent", test_golden_ui_metal_wide},
    {"golden.metal.ui_progress_calm_125", test_golden_ui_metal_progress_calm},
    {"golden.metal.ui_progress_begun", test_golden_ui_metal_progress_begun},
    {"golden.metal.ui_every_frame", test_golden_ui_metal_every_frame},
    {"golden.metal.ui_dock_space_100", test_golden_ui_metal_dock_space},
    {"golden.metal.ui_text_area_wrap_sel_light_100", test_golden_ui_metal_ta_light},
    {"golden.metal.ui_text_area_wrap_sel_dark_100", test_golden_ui_metal_ta_dark},
    {"golden.metal.ui_text_area_wrap_sel_rtl_100", test_golden_ui_metal_ta_rtl},
    {"golden.metal.ui_combo_toast_light_100", test_golden_ui_metal_ct_light},
    {"golden.metal.ui_combo_toast_dark_100", test_golden_ui_metal_ct_dark},
    {"golden.metal.ui_combo_toast_rtl_100", test_golden_ui_metal_ct_rtl},
    {"golden.metal.ui_pr3_widgets_light_100", test_golden_ui_metal_pr3_light},
    {"golden.metal.ui_pr3_widgets_dark_100", test_golden_ui_metal_pr3_dark},
    {"golden.metal.ui_pr3_widgets_rtl_100", test_golden_ui_metal_pr3_rtl},
#if defined(LNV_GOLDEN_HAS_UI_INTERNAL)
    {"golden.metal.ui_multi_viewport_100", test_golden_ui_metal_multi_viewport},
#endif
    {"golden.metal.ui_workbench_chrome", test_golden_ui_metal_workbench_chrome},
    {"golden.metal.ui_workbench_chrome_dark", test_golden_ui_metal_workbench_chrome_dark},
    {"golden.metal.ui_workbench_chrome_150", test_golden_ui_metal_workbench_chrome_150},
    {"golden.metal.ui_workbench_chrome_rtl", test_golden_ui_metal_workbench_chrome_rtl},
    {"golden.metal.ui_command_palette", test_golden_ui_metal_command_palette},
    {"golden.metal.ui_command_palette_dark", test_golden_ui_metal_command_palette_dark},
    {"golden.metal.ui_command_palette_rtl", test_golden_ui_metal_command_palette_rtl},
    {"golden.metal.ui_doc_tabs", test_golden_ui_metal_doc_tabs},
    {"golden.metal.ui_edge_fade", test_golden_ui_metal_edge_fade},
    {"golden.metal.ui_motion_enter_light", test_golden_ui_metal_motion_enter_light},
    {"golden.metal.ui_motion_enter_dark", test_golden_ui_metal_motion_enter_dark},
    {"golden.metal.ui_motion_exit_light", test_golden_ui_metal_motion_exit_light},
    {"golden.metal.ui_motion_exit_dark", test_golden_ui_metal_motion_exit_dark},
    {"golden.metal.ui_motion_resize_light", test_golden_ui_metal_motion_resize_light},
    {"golden.metal.ui_motion_resize_dark", test_golden_ui_metal_motion_resize_dark},
    {"golden.metal.ui_motion_fly_light", test_golden_ui_metal_motion_fly_light},
    {"golden.metal.ui_motion_fly_dark", test_golden_ui_metal_motion_fly_dark},
};
LNV_TEST_SUITE_COUNT(golden_ui_metal);
#endif

#if defined(LNV_GOLDEN_GLES3)
static bool ui_g_gles3_skip_(const char *scene_name)
{
    static int state = -1;
    if (ui_g_env_on("LNV_TEST_GLES3_REQUIRED")) return false;
    if (state < 0) {
        LnvContext *ctx = NULL;
        LnvGpuDevice *dev = NULL;
        LnvGpuDeviceDesc gd = lnv_gpu_device_desc_default();
        LnvResult res;
        if (lnv_context_create(NULL, &ctx) != LNV_OK) return false;
        gd.backend = LNV_GPU_BACKEND_GLES3;
        gd.flags = ui_g_device_flags(LNV_GPU_BACKEND_GLES3);
        res = lnv_gpu_device_create(ctx, &gd, &dev);
        if (res != LNV_OK && res == LNV_ERR_UNSUPPORTED) {
            printf("  SKIP golden.gles3.%s (GL 3.3 unavailable; set LNV_TEST_GLES3_REQUIRED=1 to fail): %s\n",
                   scene_name, lnv_context_last_error(ctx));
            state = 1;
        } else {
            state = 0;
        }
        if (dev != NULL) lnv_gpu_device_destroy(dev);
        lnv_context_destroy(ctx);
    } else if (state == 1) {
        printf("  SKIP golden.gles3.%s (GL 3.3 unavailable)\n", scene_name);
    }
    return state == 1;
}
static void test_golden_ui_gles3_p1(void) { if (!ui_g_gles3_skip_("ui_widgets_p1_100")) ui_g_run_p1_scene(LNV_GPU_BACKEND_GLES3); }
static void test_golden_ui_gles3_p2(void) { if (!ui_g_gles3_skip_("ui_widgets_p2_100")) ui_g_run_p2_scene(LNV_GPU_BACKEND_GLES3); }
static void test_golden_ui_gles3_p3(void) { if (!ui_g_gles3_skip_("ui_widgets_p3_text_100")) ui_g_run_p3_text_scene(LNV_GPU_BACKEND_GLES3); }
static void test_golden_ui_gles3_real_font(void) { if (!ui_g_gles3_skip_("ui_widgets_real_font_100")) ui_g_run_real_font_scene(LNV_GPU_BACKEND_GLES3); }
static void test_golden_ui_gles3_video_view(void) { if (!ui_g_gles3_skip_("ui_video_view_100")) ui_g_run_video_view_scene(LNV_GPU_BACKEND_GLES3); }
static void test_golden_ui_gles3_rich_text(void) { if (!ui_g_gles3_skip_("ui_rich_text_100")) ui_g_run_rich_text_scene(LNV_GPU_BACKEND_GLES3); }
static void test_golden_ui_gles3_pro(void) { if (!ui_g_gles3_skip_("ui_widgets_pro_100")) ui_g_run_pro_widgets_scene(LNV_GPU_BACKEND_GLES3); }
static void test_golden_ui_gles3_t5_06(void) { if (!ui_g_gles3_skip_("ui_t5_06_100")) ui_g_run_t5_06_scene(LNV_GPU_BACKEND_GLES3); }
static void test_golden_ui_gles3_scrollbars_light(void) { if (!ui_g_gles3_skip_("ui_scrollbars_light_100")) ui_g_run_scrollbars_scene(LNV_GPU_BACKEND_GLES3, 0u); }
static void test_golden_ui_gles3_scrollbars_dark(void) { if (!ui_g_gles3_skip_("ui_scrollbars_dark_rtl_100")) ui_g_run_scrollbars_scene(LNV_GPU_BACKEND_GLES3, 1u); }
static void test_golden_ui_gles3_cover_wall_light(void) { if (!ui_g_gles3_skip_("ui_cover_wall_light_100")) ui_g_run_cover_wall_scene(LNV_GPU_BACKEND_GLES3, 0u); }
static void test_golden_ui_gles3_cover_wall_dark(void) { if (!ui_g_gles3_skip_("ui_cover_wall_dark_rtl_100")) ui_g_run_cover_wall_scene(LNV_GPU_BACKEND_GLES3, 1u); }
static void test_golden_ui_gles3_letter_spacing(void) { if (!ui_g_gles3_skip_("ui_letter_spacing_100")) ui_g_run_text_props_scene(LNV_GPU_BACKEND_GLES3, 0u); }
static void test_golden_ui_gles3_font_features(void) { if (!ui_g_gles3_skip_("ui_font_features_100")) ui_g_run_text_props_scene(LNV_GPU_BACKEND_GLES3, 1u); }
static void test_golden_ui_gles3_text_fit(void) { if (!ui_g_gles3_skip_("ui_text_fit_100")) ui_g_run_text_props_scene(LNV_GPU_BACKEND_GLES3, 2u); }
static void test_golden_ui_gles3_effects_light(void) { if (!ui_g_gles3_skip_("ui_effects_light_100")) ui_g_run_effects_scene(LNV_GPU_BACKEND_GLES3, 0u); }
static void test_golden_ui_gles3_effects_dark(void) { if (!ui_g_gles3_skip_("ui_effects_dark_150")) ui_g_run_effects_scene(LNV_GPU_BACKEND_GLES3, 1u); }
static void test_golden_ui_gles3_effects_reduced(void) { if (!ui_g_gles3_skip_("ui_effects_reduced_100")) ui_g_run_effects_scene(LNV_GPU_BACKEND_GLES3, 2u); }
static void test_golden_ui_gles3_bloom_light(void) { if (!ui_g_gles3_skip_("ui_bloom_light_100")) ui_g_run_effects_scene(LNV_GPU_BACKEND_GLES3, 3u); }
static void test_golden_ui_gles3_bloom_dark(void) { if (!ui_g_gles3_skip_("ui_bloom_dark_150")) ui_g_run_effects_scene(LNV_GPU_BACKEND_GLES3, 4u); }
static void test_golden_ui_gles3_drag_line(void) { if (!ui_g_gles3_skip_("ui_drag_line_light_100")) ui_g_run_effects_scene(LNV_GPU_BACKEND_GLES3, 5u); }
static void test_golden_ui_gles3_drag_target(void) { if (!ui_g_gles3_skip_("ui_drag_target_dark_150")) ui_g_run_effects_scene(LNV_GPU_BACKEND_GLES3, 6u); }
static void test_golden_ui_gles3_drag_nowhere(void) { if (!ui_g_gles3_skip_("ui_drag_nowhere_contrast_100")) ui_g_run_effects_scene(LNV_GPU_BACKEND_GLES3, 7u); }
static void test_golden_ui_gles3_reorder_list(void) { if (!ui_g_gles3_skip_("ui_reorder_list_light_100")) ui_g_run_effects_scene(LNV_GPU_BACKEND_GLES3, 8u); }
static void test_golden_ui_gles3_reorder_grid(void) { if (!ui_g_gles3_skip_("ui_reorder_grid_dark_150")) ui_g_run_effects_scene(LNV_GPU_BACKEND_GLES3, 9u); }
static void test_golden_ui_gles3_reorder_rows(void) { if (!ui_g_gles3_skip_("ui_reorder_rows_contrast_100")) ui_g_run_effects_scene(LNV_GPU_BACKEND_GLES3, 10u); }
static void test_golden_ui_gles3_calendar_light(void) { if (!ui_g_gles3_skip_("ui_calendar_light_100")) ui_g_run_effects_scene(LNV_GPU_BACKEND_GLES3, 11u); }
static void test_golden_ui_gles3_calendar_dark(void) { if (!ui_g_gles3_skip_("ui_calendar_dark_150")) ui_g_run_effects_scene(LNV_GPU_BACKEND_GLES3, 12u); }
static void test_golden_ui_gles3_calendar_contrast(void) { if (!ui_g_gles3_skip_("ui_calendar_contrast_100")) ui_g_run_effects_scene(LNV_GPU_BACKEND_GLES3, 13u); }
static void test_golden_ui_gles3_calendar_rtl(void) { if (!ui_g_gles3_skip_("ui_calendar_rtl_100")) ui_g_run_effects_scene(LNV_GPU_BACKEND_GLES3, 14u); }
static void test_golden_ui_gles3_date_time_picker_light(void) { if (!ui_g_gles3_skip_("ui_date_time_picker_light_100")) ui_g_run_effects_scene(LNV_GPU_BACKEND_GLES3, 15u); }
static void test_golden_ui_gles3_date_time_picker_dark(void) { if (!ui_g_gles3_skip_("ui_date_time_picker_dark_150")) ui_g_run_effects_scene(LNV_GPU_BACKEND_GLES3, 16u); }
static void test_golden_ui_gles3_date_time_picker_contrast(void) { if (!ui_g_gles3_skip_("ui_date_time_picker_contrast_100")) ui_g_run_effects_scene(LNV_GPU_BACKEND_GLES3, 17u); }
static void test_golden_ui_gles3_date_time_picker_rtl(void) { if (!ui_g_gles3_skip_("ui_date_time_picker_rtl_100")) ui_g_run_effects_scene(LNV_GPU_BACKEND_GLES3, 18u); }
static void test_golden_ui_gles3_color_picker_light(void) { if (!ui_g_gles3_skip_("ui_color_picker_light_100")) ui_g_run_effects_scene(LNV_GPU_BACKEND_GLES3, 19u); }
static void test_golden_ui_gles3_color_picker_dark(void) { if (!ui_g_gles3_skip_("ui_color_picker_dark_150")) ui_g_run_effects_scene(LNV_GPU_BACKEND_GLES3, 20u); }
static void test_golden_ui_gles3_color_picker_contrast(void) { if (!ui_g_gles3_skip_("ui_color_picker_contrast_100")) ui_g_run_effects_scene(LNV_GPU_BACKEND_GLES3, 21u); }
static void test_golden_ui_gles3_color_picker_rtl(void) { if (!ui_g_gles3_skip_("ui_color_picker_rtl_100")) ui_g_run_effects_scene(LNV_GPU_BACKEND_GLES3, 22u); }
#if defined(LNV_GOLDEN_HAS_UI_INTERNAL)
static void test_golden_ui_gles3_font_picker_light(void) { if (!ui_g_gles3_skip_("ui_font_picker_light_100")) ui_g_run_effects_scene(LNV_GPU_BACKEND_GLES3, 23u); }
static void test_golden_ui_gles3_font_picker_dark(void) { if (!ui_g_gles3_skip_("ui_font_picker_dark_150")) ui_g_run_effects_scene(LNV_GPU_BACKEND_GLES3, 24u); }
#endif
static void test_golden_ui_gles3_reorder_tree(void) { if (!ui_g_gles3_skip_("ui_reorder_tree_light_100")) ui_g_run_effects_scene(LNV_GPU_BACKEND_GLES3, 25u); }
static void test_golden_ui_gles3_reorder_tree_into(void) { if (!ui_g_gles3_skip_("ui_reorder_tree_into_dark_150")) ui_g_run_effects_scene(LNV_GPU_BACKEND_GLES3, 26u); }
static void test_golden_ui_gles3_reorder_tabs(void) { if (!ui_g_gles3_skip_("ui_reorder_tabs_light_100")) ui_g_run_effects_scene(LNV_GPU_BACKEND_GLES3, 27u); }
static void test_golden_ui_gles3_reorder_tabs_rtl(void) { if (!ui_g_gles3_skip_("ui_reorder_tabs_rtl_contrast_100")) ui_g_run_effects_scene(LNV_GPU_BACKEND_GLES3, 28u); }
static void test_golden_ui_gles3_scroll_area_light(void) { if (!ui_g_gles3_skip_("ui_scroll_area_light_100")) ui_g_run_effects_scene(LNV_GPU_BACKEND_GLES3, 29u); }
static void test_golden_ui_gles3_scroll_area_dark(void) { if (!ui_g_gles3_skip_("ui_scroll_area_dark_150")) ui_g_run_effects_scene(LNV_GPU_BACKEND_GLES3, 30u); }
static void test_golden_ui_gles3_scroll_area_contrast(void) { if (!ui_g_gles3_skip_("ui_scroll_area_contrast_100")) ui_g_run_effects_scene(LNV_GPU_BACKEND_GLES3, 31u); }
static void test_golden_ui_gles3_default_rules(void) { if (!ui_g_gles3_skip_("ui_default_rules_100")) ui_g_run_effects_scene(LNV_GPU_BACKEND_GLES3, 32u); }
static void test_golden_ui_gles3_text_drop(void) { if (!ui_g_gles3_skip_("ui_text_drop_light_100")) ui_g_run_effects_scene(LNV_GPU_BACKEND_GLES3, 33u); }
static void test_golden_ui_gles3_text_drag(void) { if (!ui_g_gles3_skip_("ui_text_drag_dark_150")) ui_g_run_effects_scene(LNV_GPU_BACKEND_GLES3, 34u); }
static void test_golden_ui_gles3_text_ojd(void) { if (!ui_g_gles3_skip_("ui_text_overflow_justify_deco")) ui_g_run_effects_scene(LNV_GPU_BACKEND_GLES3, 35u); }
static void test_golden_ui_gles3_text_effects(void) { if (!ui_g_gles3_skip_("ui_text_effects_dark_125")) ui_g_run_effects_scene(LNV_GPU_BACKEND_GLES3, 36u); }
static void test_golden_ui_gles3_animated_image(void) { if (!ui_g_gles3_skip_("ui_animated_image_dark_125")) ui_g_run_effects_scene(LNV_GPU_BACKEND_GLES3, 37u); }
static void test_golden_ui_gles3_sticky(void) { if (!ui_g_gles3_skip_("ui_sticky_light_125")) ui_g_run_effects_scene(LNV_GPU_BACKEND_GLES3, 38u); }
static void test_golden_ui_gles3_particles(void) { if (!ui_g_gles3_skip_("ui_particles_dark_100")) ui_g_run_effects_scene(LNV_GPU_BACKEND_GLES3, 39u); }
static void test_golden_ui_gles3_tilt(void) { if (!ui_g_gles3_skip_("ui_tilt_light_125")) ui_g_run_effects_scene(LNV_GPU_BACKEND_GLES3, 40u); }
static void test_golden_ui_gles3_glass_light(void) { if (!ui_g_gles3_skip_("ui_glass_light_125")) ui_g_run_effects_scene(LNV_GPU_BACKEND_GLES3, 41u); }
static void test_golden_ui_gles3_glass_dark(void) { if (!ui_g_gles3_skip_("ui_glass_dark_100")) ui_g_run_effects_scene(LNV_GPU_BACKEND_GLES3, 42u); }
static void test_golden_ui_gles3_dock_drag_light(void) { if (!ui_g_gles3_skip_("ui_dock_drag_light_125")) ui_g_run_effects_scene(LNV_GPU_BACKEND_GLES3, 45u); }
static void test_golden_ui_gles3_dock_drag_dark(void) { if (!ui_g_gles3_skip_("ui_dock_drag_dark_100")) ui_g_run_effects_scene(LNV_GPU_BACKEND_GLES3, 46u); }
static void test_golden_ui_gles3_dock_drag_contrast(void) { if (!ui_g_gles3_skip_("ui_dock_drag_contrast_100")) ui_g_run_effects_scene(LNV_GPU_BACKEND_GLES3, 47u); }
static void test_golden_ui_gles3_dock_drag_rtl(void) { if (!ui_g_gles3_skip_("ui_dock_drag_rtl_100")) ui_g_run_effects_scene(LNV_GPU_BACKEND_GLES3, 48u); }
static void test_golden_ui_gles3_wide(void) { if (!ui_g_gles3_skip_("ui_wide_accent")) ui_g_run_effects_scene(LNV_GPU_BACKEND_GLES3, 43u); }
static void test_golden_ui_gles3_progress_calm(void) { if (!ui_g_gles3_skip_("ui_progress_calm_125")) ui_g_run_effects_scene(LNV_GPU_BACKEND_GLES3, 44u); }
static void test_golden_ui_gles3_progress_begun(void) { if (!ui_g_gles3_skip_("ui_progress_begun")) ui_g_run_progress_begun(LNV_GPU_BACKEND_GLES3); }
static void test_golden_ui_gles3_every_frame(void) { if (!ui_g_gles3_skip_("ui_every_frame")) ui_g_run_every_frame(LNV_GPU_BACKEND_GLES3); }
static void test_golden_ui_gles3_t5_08_icons(void) { if (!ui_g_gles3_skip_("ui_t5_08_icons_regression")) ui_g_run_t5_08_icons_regression(LNV_GPU_BACKEND_GLES3); }
static void test_golden_ui_gles3_dock_space(void) { if (!ui_g_gles3_skip_("ui_dock_space_100")) ui_g_run_dock_space_scene(LNV_GPU_BACKEND_GLES3); }
static void test_golden_ui_gles3_ta_light(void) { if (!ui_g_gles3_skip_("ui_text_area_wrap_sel_light_100")) ui_g_run_text_area_wrap_sel_scene(LNV_GPU_BACKEND_GLES3, 0u); }
static void test_golden_ui_gles3_ta_dark(void) { if (!ui_g_gles3_skip_("ui_text_area_wrap_sel_dark_100")) ui_g_run_text_area_wrap_sel_scene(LNV_GPU_BACKEND_GLES3, 1u); }
static void test_golden_ui_gles3_ta_rtl(void) { if (!ui_g_gles3_skip_("ui_text_area_wrap_sel_rtl_100")) ui_g_run_text_area_wrap_sel_scene(LNV_GPU_BACKEND_GLES3, 2u); }
static void test_golden_ui_gles3_ct_light(void) { if (!ui_g_gles3_skip_("ui_combo_toast_light_100")) ui_g_run_combo_toast_scene(LNV_GPU_BACKEND_GLES3, 0u); }
static void test_golden_ui_gles3_ct_dark(void) { if (!ui_g_gles3_skip_("ui_combo_toast_dark_100")) ui_g_run_combo_toast_scene(LNV_GPU_BACKEND_GLES3, 1u); }
static void test_golden_ui_gles3_ct_rtl(void) { if (!ui_g_gles3_skip_("ui_combo_toast_rtl_100")) ui_g_run_combo_toast_scene(LNV_GPU_BACKEND_GLES3, 2u); }
static void test_golden_ui_gles3_pr3_light(void) { if (!ui_g_gles3_skip_("ui_pr3_widgets_light_100")) ui_g_run_pr3_widgets_scene(LNV_GPU_BACKEND_GLES3, 0u); }
static void test_golden_ui_gles3_pr3_dark(void) { if (!ui_g_gles3_skip_("ui_pr3_widgets_dark_100")) ui_g_run_pr3_widgets_scene(LNV_GPU_BACKEND_GLES3, 1u); }
static void test_golden_ui_gles3_pr3_rtl(void) { if (!ui_g_gles3_skip_("ui_pr3_widgets_rtl_100")) ui_g_run_pr3_widgets_scene(LNV_GPU_BACKEND_GLES3, 2u); }
#if defined(LNV_GOLDEN_HAS_UI_INTERNAL)
static void test_golden_ui_gles3_multi_viewport(void) { if (!ui_g_gles3_skip_("ui_multi_viewport_100")) ui_g_run_multi_viewport_scene(LNV_GPU_BACKEND_GLES3); }
#endif
static void test_golden_ui_gles3_workbench_chrome(void) { if (!ui_g_gles3_skip_("ui_workbench_chrome")) ui_g_run_workbench_chrome_scene(LNV_GPU_BACKEND_GLES3, 0u); }
static void test_golden_ui_gles3_workbench_chrome_dark(void) { if (!ui_g_gles3_skip_("ui_workbench_chrome_dark")) ui_g_run_workbench_chrome_scene(LNV_GPU_BACKEND_GLES3, 1u); }
static void test_golden_ui_gles3_workbench_chrome_150(void) { if (!ui_g_gles3_skip_("ui_workbench_chrome_150")) ui_g_run_workbench_chrome_scene(LNV_GPU_BACKEND_GLES3, 2u); }
static void test_golden_ui_gles3_workbench_chrome_rtl(void) { if (!ui_g_gles3_skip_("ui_workbench_chrome_rtl")) ui_g_run_workbench_chrome_scene(LNV_GPU_BACKEND_GLES3, 3u); }
static void test_golden_ui_gles3_command_palette(void) { if (!ui_g_gles3_skip_("ui_command_palette")) ui_g_run_command_palette_scene(LNV_GPU_BACKEND_GLES3, 0u); }
static void test_golden_ui_gles3_command_palette_dark(void) { if (!ui_g_gles3_skip_("ui_command_palette_dark")) ui_g_run_command_palette_scene(LNV_GPU_BACKEND_GLES3, 1u); }
static void test_golden_ui_gles3_command_palette_rtl(void) { if (!ui_g_gles3_skip_("ui_command_palette_rtl")) ui_g_run_command_palette_scene(LNV_GPU_BACKEND_GLES3, 2u); }
static void test_golden_ui_gles3_doc_tabs(void) { if (!ui_g_gles3_skip_("ui_doc_tabs")) ui_g_run_doc_tabs_scene(LNV_GPU_BACKEND_GLES3); }
static void test_golden_ui_gles3_edge_fade(void) { if (!ui_g_gles3_skip_("ui_edge_fade_light_100")) ui_g_run_edge_fade_scene(LNV_GPU_BACKEND_GLES3); }
static void test_golden_ui_gles3_motion_enter_light(void) { if (!ui_g_gles3_skip_("ui_motion_enter_light")) ui_g_run_motion_scene(LNV_GPU_BACKEND_GLES3, 0u); }
static void test_golden_ui_gles3_motion_enter_dark(void) { if (!ui_g_gles3_skip_("ui_motion_enter_dark")) ui_g_run_motion_scene(LNV_GPU_BACKEND_GLES3, 1u); }
static void test_golden_ui_gles3_motion_exit_light(void) { if (!ui_g_gles3_skip_("ui_motion_exit_light")) ui_g_run_motion_scene(LNV_GPU_BACKEND_GLES3, 2u); }
static void test_golden_ui_gles3_motion_exit_dark(void) { if (!ui_g_gles3_skip_("ui_motion_exit_dark")) ui_g_run_motion_scene(LNV_GPU_BACKEND_GLES3, 3u); }
static void test_golden_ui_gles3_motion_resize_light(void) { if (!ui_g_gles3_skip_("ui_motion_resize_light")) ui_g_run_motion_scene(LNV_GPU_BACKEND_GLES3, 4u); }
static void test_golden_ui_gles3_motion_resize_dark(void) { if (!ui_g_gles3_skip_("ui_motion_resize_dark")) ui_g_run_motion_scene(LNV_GPU_BACKEND_GLES3, 5u); }
static void test_golden_ui_gles3_motion_fly_light(void) { if (!ui_g_gles3_skip_("ui_motion_fly_light")) ui_g_run_motion_scene(LNV_GPU_BACKEND_GLES3, 6u); }
static void test_golden_ui_gles3_motion_fly_dark(void) { if (!ui_g_gles3_skip_("ui_motion_fly_dark")) ui_g_run_motion_scene(LNV_GPU_BACKEND_GLES3, 7u); }
LNV_TEST_SUITE(golden_ui_gles3) = {
    {"golden.gles3.ui_widgets_p1_100", test_golden_ui_gles3_p1},
    {"golden.gles3.ui_widgets_p2_100", test_golden_ui_gles3_p2},
    {"golden.gles3.ui_widgets_p3_text_100", test_golden_ui_gles3_p3},
    {"golden.gles3.ui_widgets_real_font_100", test_golden_ui_gles3_real_font},
    {"golden.gles3.ui_video_view_100", test_golden_ui_gles3_video_view},
    {"golden.gles3.ui_rich_text_100", test_golden_ui_gles3_rich_text},
    {"golden.gles3.ui_widgets_pro_100", test_golden_ui_gles3_pro},
    {"golden.gles3.ui_t5_06_100", test_golden_ui_gles3_t5_06},
    {"golden.gles3.ui_t5_08_icons_regression", test_golden_ui_gles3_t5_08_icons},
    {"golden.gles3.ui_scrollbars_light", test_golden_ui_gles3_scrollbars_light},
    {"golden.gles3.ui_scrollbars_dark_rtl", test_golden_ui_gles3_scrollbars_dark},
    {"golden.gles3.ui_cover_wall_light", test_golden_ui_gles3_cover_wall_light},
    {"golden.gles3.ui_cover_wall_dark_rtl", test_golden_ui_gles3_cover_wall_dark},
    {"golden.gles3.ui_letter_spacing", test_golden_ui_gles3_letter_spacing},
    {"golden.gles3.ui_font_features", test_golden_ui_gles3_font_features},
    {"golden.gles3.ui_text_fit", test_golden_ui_gles3_text_fit},
    {"golden.gles3.ui_effects_light", test_golden_ui_gles3_effects_light},
    {"golden.gles3.ui_effects_dark", test_golden_ui_gles3_effects_dark},
    {"golden.gles3.ui_effects_reduced", test_golden_ui_gles3_effects_reduced},
    {"golden.gles3.ui_bloom_light", test_golden_ui_gles3_bloom_light},
    {"golden.gles3.ui_bloom_dark", test_golden_ui_gles3_bloom_dark},
    {"golden.gles3.ui_drag_line", test_golden_ui_gles3_drag_line},
    {"golden.gles3.ui_drag_target", test_golden_ui_gles3_drag_target},
    {"golden.gles3.ui_drag_nowhere", test_golden_ui_gles3_drag_nowhere},
    {"golden.gles3.ui_reorder_list", test_golden_ui_gles3_reorder_list},
    {"golden.gles3.ui_reorder_grid", test_golden_ui_gles3_reorder_grid},
    {"golden.gles3.ui_reorder_rows", test_golden_ui_gles3_reorder_rows},
    {"golden.gles3.ui_calendar_light", test_golden_ui_gles3_calendar_light},
    {"golden.gles3.ui_calendar_dark", test_golden_ui_gles3_calendar_dark},
    {"golden.gles3.ui_calendar_contrast", test_golden_ui_gles3_calendar_contrast},
    {"golden.gles3.ui_calendar_rtl", test_golden_ui_gles3_calendar_rtl},
    {"golden.gles3.ui_date_time_picker_light", test_golden_ui_gles3_date_time_picker_light},
    {"golden.gles3.ui_date_time_picker_dark", test_golden_ui_gles3_date_time_picker_dark},
    {"golden.gles3.ui_date_time_picker_contrast", test_golden_ui_gles3_date_time_picker_contrast},
    {"golden.gles3.ui_date_time_picker_rtl", test_golden_ui_gles3_date_time_picker_rtl},
    {"golden.gles3.ui_color_picker_light", test_golden_ui_gles3_color_picker_light},
    {"golden.gles3.ui_color_picker_dark", test_golden_ui_gles3_color_picker_dark},
    {"golden.gles3.ui_color_picker_contrast", test_golden_ui_gles3_color_picker_contrast},
    {"golden.gles3.ui_color_picker_rtl", test_golden_ui_gles3_color_picker_rtl},
#if defined(LNV_GOLDEN_HAS_UI_INTERNAL)
    {"golden.gles3.ui_font_picker_light", test_golden_ui_gles3_font_picker_light},
    {"golden.gles3.ui_font_picker_dark", test_golden_ui_gles3_font_picker_dark},
#endif
    {"golden.gles3.ui_reorder_tree", test_golden_ui_gles3_reorder_tree},
    {"golden.gles3.ui_reorder_tree_into", test_golden_ui_gles3_reorder_tree_into},
    {"golden.gles3.ui_reorder_tabs", test_golden_ui_gles3_reorder_tabs},
    {"golden.gles3.ui_reorder_tabs_rtl", test_golden_ui_gles3_reorder_tabs_rtl},
    {"golden.gles3.ui_scroll_area_light", test_golden_ui_gles3_scroll_area_light},
    {"golden.gles3.ui_scroll_area_dark", test_golden_ui_gles3_scroll_area_dark},
    {"golden.gles3.ui_scroll_area_contrast", test_golden_ui_gles3_scroll_area_contrast},
    {"golden.gles3.ui_default_rules", test_golden_ui_gles3_default_rules},
    {"golden.gles3.ui_text_drop", test_golden_ui_gles3_text_drop},
    {"golden.gles3.ui_text_drag", test_golden_ui_gles3_text_drag},
    {"golden.gles3.ui_text_overflow_justify_deco", test_golden_ui_gles3_text_ojd},
    {"golden.gles3.ui_text_effects_dark_125", test_golden_ui_gles3_text_effects},
    {"golden.gles3.ui_animated_image_dark_125", test_golden_ui_gles3_animated_image},
    {"golden.gles3.ui_sticky_light_125", test_golden_ui_gles3_sticky},
    {"golden.gles3.ui_particles_dark_100", test_golden_ui_gles3_particles},
    {"golden.gles3.ui_tilt_light_125", test_golden_ui_gles3_tilt},
    {"golden.gles3.ui_glass_light_125", test_golden_ui_gles3_glass_light},
    {"golden.gles3.ui_glass_dark_100", test_golden_ui_gles3_glass_dark},
    {"golden.gles3.ui_dock_drag_light_125", test_golden_ui_gles3_dock_drag_light},
    {"golden.gles3.ui_dock_drag_dark_100", test_golden_ui_gles3_dock_drag_dark},
    {"golden.gles3.ui_dock_drag_contrast_100", test_golden_ui_gles3_dock_drag_contrast},
    {"golden.gles3.ui_dock_drag_rtl_100", test_golden_ui_gles3_dock_drag_rtl},
    {"golden.gles3.ui_wide_accent", test_golden_ui_gles3_wide},
    {"golden.gles3.ui_progress_calm_125", test_golden_ui_gles3_progress_calm},
    {"golden.gles3.ui_progress_begun", test_golden_ui_gles3_progress_begun},
    {"golden.gles3.ui_every_frame", test_golden_ui_gles3_every_frame},
    {"golden.gles3.ui_dock_space_100", test_golden_ui_gles3_dock_space},
    {"golden.gles3.ui_text_area_wrap_sel_light_100", test_golden_ui_gles3_ta_light},
    {"golden.gles3.ui_text_area_wrap_sel_dark_100", test_golden_ui_gles3_ta_dark},
    {"golden.gles3.ui_text_area_wrap_sel_rtl_100", test_golden_ui_gles3_ta_rtl},
    {"golden.gles3.ui_combo_toast_light_100", test_golden_ui_gles3_ct_light},
    {"golden.gles3.ui_combo_toast_dark_100", test_golden_ui_gles3_ct_dark},
    {"golden.gles3.ui_combo_toast_rtl_100", test_golden_ui_gles3_ct_rtl},
    {"golden.gles3.ui_pr3_widgets_light_100", test_golden_ui_gles3_pr3_light},
    {"golden.gles3.ui_pr3_widgets_dark_100", test_golden_ui_gles3_pr3_dark},
    {"golden.gles3.ui_pr3_widgets_rtl_100", test_golden_ui_gles3_pr3_rtl},
#if defined(LNV_GOLDEN_HAS_UI_INTERNAL)
    {"golden.gles3.ui_multi_viewport_100", test_golden_ui_gles3_multi_viewport},
#endif
    {"golden.gles3.ui_workbench_chrome", test_golden_ui_gles3_workbench_chrome},
    {"golden.gles3.ui_workbench_chrome_dark", test_golden_ui_gles3_workbench_chrome_dark},
    {"golden.gles3.ui_workbench_chrome_150", test_golden_ui_gles3_workbench_chrome_150},
    {"golden.gles3.ui_workbench_chrome_rtl", test_golden_ui_gles3_workbench_chrome_rtl},
    {"golden.gles3.ui_command_palette", test_golden_ui_gles3_command_palette},
    {"golden.gles3.ui_command_palette_dark", test_golden_ui_gles3_command_palette_dark},
    {"golden.gles3.ui_command_palette_rtl", test_golden_ui_gles3_command_palette_rtl},
    {"golden.gles3.ui_doc_tabs", test_golden_ui_gles3_doc_tabs},
    {"golden.gles3.ui_edge_fade", test_golden_ui_gles3_edge_fade},
    {"golden.gles3.ui_motion_enter_light", test_golden_ui_gles3_motion_enter_light},
    {"golden.gles3.ui_motion_enter_dark", test_golden_ui_gles3_motion_enter_dark},
    {"golden.gles3.ui_motion_exit_light", test_golden_ui_gles3_motion_exit_light},
    {"golden.gles3.ui_motion_exit_dark", test_golden_ui_gles3_motion_exit_dark},
    {"golden.gles3.ui_motion_resize_light", test_golden_ui_gles3_motion_resize_light},
    {"golden.gles3.ui_motion_resize_dark", test_golden_ui_gles3_motion_resize_dark},
    {"golden.gles3.ui_motion_fly_light", test_golden_ui_gles3_motion_fly_light},
    {"golden.gles3.ui_motion_fly_dark", test_golden_ui_gles3_motion_fly_dark},
};
LNV_TEST_SUITE_COUNT(golden_ui_gles3);
#endif
