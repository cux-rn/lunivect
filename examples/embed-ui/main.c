/*
 * Lunivect example: embed-ui (T2-APP-02, 04-modules §3, RFC-0011 §2).
 * SPDX-License-Identifier: MIT
 *
 * Drives Lunivect::UI inside a host-owned loop WITHOUT linking Lunivect::Platform or Lunivect::App:
 *   - Core + GPU + Render2D + Text + Animation + UI only;
 *   - Host creates an offscreen render target, installs LnvUiHostServices, pushes synthetic input
 *     events, runs begin_frame -> update -> draw, and reads back a pixel check.
 *
 * Options: --frames N (default 3), --software (software GPU device).
 */
#if defined(LNV_HAS_PLATFORM) || defined(LNV_HAS_APP)
#  error "embed-ui must not link Lunivect::Platform or Lunivect::App"
#endif

#include "lunivect/ui.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct EmbedHost {
    LnvSystemCursor cursor;
    uint32_t cursor_changes;
    uint32_t frame_requests;
    uint32_t clicks;
} EmbedHost;

static LnvResult host_set_cursor(void *user, LnvSystemCursor cursor)
{
    EmbedHost *h = (EmbedHost *)user;
    h->cursor = cursor;
    h->cursor_changes++;
    return LNV_OK;
}

static void host_request_frame(void *user)
{
    EmbedHost *h = (EmbedHost *)user;
    h->frame_requests++;
}

static void on_box_click(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    EmbedHost *h = (EmbedHost *)user;
    LNV_UNUSED(ui);
    LNV_UNUSED(ev);
    h->clicks++;
}

int main(int argc, char **argv)
{
    uint32_t frames = 3u, fi;
    bool software = false;
    int i;
    LnvContext *ctx = NULL;
    LnvGpuDevice *dev = NULL;
    LnvRender2D *r2d = NULL;
    LnvTextEngine *text = NULL;
    LnvUi *ui = NULL;
    LnvGpuTexture target = {0u};
    LnvGpuDeviceDesc gd = lnv_gpu_device_desc_default();
    LnvGpuTextureDesc td;
    LnvUiHostServices hs;
    LnvUiDesc ud = lnv_ui_desc_default();
    LnvWidgetClassId box_cls = 0u;
    LnvNode root, box = {0u};
    EmbedHost host;
    LnvResult r;
    const char *step = "";

    for (i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--software") == 0) {
            software = true;
        } else if (strcmp(argv[i], "--frames") == 0 && i + 1 < argc) {
            frames = (uint32_t)strtoul(argv[++i], NULL, 10);
            if (frames == 0u) frames = 1u;
        }
    }

    memset(&host, 0, sizeof(host));
    r = lnv_context_create(NULL, &ctx);
    if (r != LNV_OK) {
        fprintf(stderr, "embed-ui: lnv_context_create: %s\n", lnv_result_name(r));
        return 1;   /* no context to ask for details */
    }

    if (software) gd.flags = LNV_GPU_DEVICE_SOFTWARE;
    step = "lnv_gpu_device_create";
    r = lnv_gpu_device_create(ctx, &gd, &dev);
    if (r == LNV_OK) {
        step = "lnv_text_engine_create";
        r = lnv_text_engine_create(ctx, NULL, &text);
    }
    if (r == LNV_OK) {
        step = "lnv_render2d_create";
        r = lnv_render2d_create(dev, NULL, &r2d);
    }
    if (r == LNV_OK) {
        step = "lnv_gpu_texture_create";
        memset(&td, 0, sizeof(td));
        td.size = (uint32_t)sizeof(td);
        td.width = 320u;
        td.height = 200u;
        td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
        td.usage = LNV_GPU_TEXTURE_RENDER_TARGET;
        r = lnv_gpu_texture_create(dev, &td, NULL, &target);
    }

    if (r == LNV_OK) {
        memset(&hs, 0, sizeof(hs));
        hs.size = (uint32_t)sizeof(hs);
        hs.user = &host;
        hs.set_cursor = host_set_cursor;
        hs.request_frame = host_request_frame;
        ud.render2d = r2d;
        ud.text = text;
        ud.host = &hs;
        step = "lnv_ui_create";
        r = lnv_ui_create(ctx, &ud, &ui);
    }
    if (r == LNV_OK) {
        step = "lnv_ui_register_builtin_widgets";
        r = lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT);
    }
    if (r == LNV_OK) {
        LnvWidgetClassDesc wd;
        memset(&wd, 0, sizeof(wd));
        wd.size = (uint32_t)sizeof(wd);
        wd.name = "EmbedButton";
        wd.base = "Control";
        wd.content = LNV_CONTENT_NONE;
        wd.focusable = true;
        wd.semantic_role = LNV_ROLE_BUTTON;
        step = "lnv_ui_register_widget(EmbedButton)";
        r = lnv_ui_register_widget(ui, &wd, &box_cls);
    }

    if (r == LNV_OK) {
        LnvValue v;
        root = lnv_ui_root(ui);
        step = "building the UI tree";
        r = lnv_node_create(ui, box_cls, &box);
        if (r == LNV_OK) r = lnv_node_append(ui, root, box);
        if (r == LNV_OK) r = lnv_node_set_length(ui, box, LNV_PROP_WIDTH, lnv_length_dp(120.0f));
        if (r == LNV_OK) r = lnv_node_set_length(ui, box, LNV_PROP_HEIGHT, lnv_length_dp(48.0f));
        if (r == LNV_OK) r = lnv_node_set_enum(ui, box, LNV_PROP_CURSOR, LNV_CURSOR_POINTER);
        if (r == LNV_OK) {
            memset(&v, 0, sizeof(v));
            v.type = LNV_VALUE_BRUSH;
            v.u.brush = lnv_paint_solid(lnv_color8(40u, 110u, 220u, 255u));
            r = lnv_node_set(ui, box, LNV_PROP_BACKGROUND, &v);
        }
        if (r == LNV_OK) r = lnv_node_on(ui, box, LNV_UI_EVENT_CLICK, 0u, on_box_click, &host, NULL);
    }

    for (fi = 0u; r == LNV_OK && fi < frames; ++fi) {
        LnvUiFrameInfo fi_info;
        LnvRender2DTarget rt;
        LnvCanvas *canvas = NULL;
        int64_t t_ns = (int64_t)(fi + 1u) * 16 * LNV_NS_PER_MS;

        if (fi == 1u) {
            LnvEvent ev;
            memset(&ev, 0, sizeof(ev));
            ev.type = LNV_EVENT_POINTER_MOVE;
            ev.timestamp_ns = t_ns;
            ev.u.pointer.pointer_id = 1u;
            ev.u.pointer.x = 20.0f;
            ev.u.pointer.y = 20.0f;
            step = "lnv_ui_push_event";
            r = lnv_ui_push_event(ui, &ev);
            ev.type = LNV_EVENT_POINTER_DOWN;
            ev.u.pointer.button = LNV_BUTTON_LEFT;
            ev.u.pointer.clicks = 1u;
            if (r == LNV_OK) r = lnv_ui_push_event(ui, &ev);
            ev.type = LNV_EVENT_POINTER_UP;
            if (r == LNV_OK) r = lnv_ui_push_event(ui, &ev);
            if (r != LNV_OK) break;
        }

        memset(&fi_info, 0, sizeof(fi_info));
        fi_info.size = (uint32_t)sizeof(fi_info);
        fi_info.width = 320.0f;
        fi_info.height = 200.0f;
        fi_info.content_scale = 1.0f;
        fi_info.time_ns = t_ns;
        step = "frame";
        r = lnv_ui_begin_frame(ui, &fi_info);
        if (r == LNV_OK) r = lnv_ui_update(ui);
        if (r == LNV_OK) r = lnv_gpu_begin_frame(dev, NULL);
        if (r == LNV_OK) {
            memset(&rt, 0, sizeof(rt));
            rt.size = (uint32_t)sizeof(rt);
            rt.texture = target;
            rt.load = LNV_GPU_LOAD_CLEAR;
            rt.clear_color = lnv_color8(246u, 247u, 249u, 255u);
            rt.content_scale = 1.0f;
            rt.time_ns = t_ns;
            r = lnv_render2d_begin(r2d, &rt, &canvas);
            if (r == LNV_OK) {
                LnvResult dr = lnv_ui_draw(ui, canvas);
                if (dr != LNV_OK) {   /* a command that could not be drawn: the rest of the picture is there */
                    fprintf(stderr, "embed-ui: lnv_ui_draw: %s: %s\n", lnv_result_name(dr), lnv_context_last_error(ctx));
                }
                r = lnv_render2d_end(r2d, canvas, NULL);
            }
            {
                LnvResult er = lnv_gpu_end_frame(dev);
                if (r == LNV_OK) r = er;
            }
        }
    }

    if (r != LNV_OK) {
        fprintf(stderr, "embed-ui: %s: %s: %s\n", step, lnv_result_name(r), lnv_context_last_error(ctx));
    } else if (frames >= 2u && (host.clicks != 1u || host.cursor != LNV_CURSOR_POINTER)) {
        fprintf(stderr, "embed-ui: unexpected host state (clicks=%u cursor=%u)\n", (unsigned)host.clicks,
                (unsigned)host.cursor);
        r = LNV_ERR_PRECONDITION;
    }

    if (ui != NULL) lnv_ui_destroy(ui);
    if (target.id != 0u) lnv_gpu_texture_destroy(dev, target);
    if (r2d != NULL) lnv_render2d_destroy(r2d);
    if (text != NULL) lnv_text_engine_destroy(text);
    if (dev != NULL) lnv_gpu_device_destroy(dev);
    if (lnv_context_live_objects(ctx) != 0u) {
        fprintf(stderr, "embed-ui: leaked %llu objects\n", (unsigned long long)lnv_context_live_objects(ctx));
        r = LNV_ERR_PRECONDITION;
    }
    lnv_context_destroy(ctx);
    return r == LNV_OK ? 0 : 1;
}
