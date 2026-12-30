/*
 * Configuration test: "Embed UI into existing program" (04-modules §3, T2-APP-02, RFC-0011 §测试计划).
 * SPDX-License-Identifier: MIT
 *
 * Links ONLY Lunivect::UI (Core + GPU + Render2D + Text + Animation + UI).
 * Must compile and run WITHOUT Lunivect::Platform or Lunivect::App.
 */
#if defined(LNV_HAS_PLATFORM) || defined(LNV_HAS_APP)
#  error "config.embed_ui must not link Lunivect::Platform or Lunivect::App"
#endif

#include "lunivect/ui.h"

#include <stdio.h>
#include <string.h>

typedef struct HostSpy {
    LnvSystemCursor last_cursor;
    uint32_t cursor_calls;
    uint32_t text_input_calls;
    bool text_input_enabled;
    LnvRect text_input_caret;
    uint32_t request_frame_calls;
    uint32_t click_count;
    uint32_t key_count;
    uint32_t post_count;
} HostSpy;

static LnvResult spy_set_cursor(void *user, LnvSystemCursor cursor)
{
    HostSpy *s = (HostSpy *)user;
    s->last_cursor = cursor;
    s->cursor_calls++;
    return LNV_OK;
}

static LnvResult spy_set_text_input(void *user, bool enabled, LnvRect caret)
{
    HostSpy *s = (HostSpy *)user;
    s->text_input_calls++;
    s->text_input_enabled = enabled;
    s->text_input_caret = caret;
    return LNV_OK;
}

static void spy_request_frame(void *user)
{
    HostSpy *s = (HostSpy *)user;
    s->request_frame_calls++;
}

static void spy_on_click(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    LNV_UNUSED(ui);
    LNV_UNUSED(ev);
    ((HostSpy *)user)->click_count++;
}

static void spy_on_key(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    LNV_UNUSED(ui);
    LNV_UNUSED(ev);
    ((HostSpy *)user)->key_count++;
}

static void spy_post_task(LnvUi *ui, void *user)
{
    LNV_UNUSED(ui);
    ((HostSpy *)user)->post_count++;
}

static bool spy_widget_event(const LnvWidgetSelf *self, LnvUiEvent *ev)
{
    if (ev->type == LNV_UI_EVENT_FOCUS_GAINED) {
        (void)lnv_widget_set_text_input(self, true, lnv_rect(4.0f, 4.0f, 2.0f, 20.0f));
    } else if (ev->type == LNV_UI_EVENT_FOCUS_LOST) {
        (void)lnv_widget_set_text_input(self, false, lnv_rect(0.0f, 0.0f, 0.0f, 0.0f));
    }
    return false;
}

static int run_frame(LnvUi *ui, LnvGpuDevice *dev, LnvRender2D *r2d, LnvGpuTexture tex,
                     float width, float height, float scale, int64_t time_ns)
{
    LnvUiFrameInfo fi;
    memset(&fi, 0, sizeof(fi));
    fi.size = (uint32_t)sizeof(fi);
    fi.width = width;
    fi.height = height;
    fi.content_scale = scale;
    fi.time_ns = time_ns;
    if (lnv_ui_begin_frame(ui, &fi) != LNV_OK) return 1;
    if (lnv_ui_update(ui) != LNV_OK) return 1;
    if (dev != NULL && r2d != NULL && tex.id != 0u) {
        LnvRender2DTarget rt;
        LnvCanvas *canvas = NULL;
        LnvResult r;
        if (lnv_gpu_begin_frame(dev, NULL) != LNV_OK) return 1;
        memset(&rt, 0, sizeof(rt));
        rt.size = (uint32_t)sizeof(rt);
        rt.texture = tex;
        rt.load = LNV_GPU_LOAD_CLEAR;
        rt.clear_color = lnv_color8(246u, 247u, 249u, 255u);
        rt.content_scale = scale;
        rt.time_ns = time_ns;
        r = lnv_render2d_begin(r2d, &rt, &canvas);
        if (r == LNV_OK) {
            LnvResult dr = lnv_ui_draw(ui, canvas);
            r = lnv_render2d_end(r2d, canvas, NULL);
            if (r == LNV_OK) r = dr;
        }
        {
            LnvResult er = lnv_gpu_end_frame(dev);
            if (r == LNV_OK) r = er;
        }
        if (r != LNV_OK) return 1;
    }
    return 0;
}

int main(void)
{
    LnvContext *ctx = NULL;
    LnvGpuDevice *dev = NULL;
    LnvRender2D *r2d = NULL;
    LnvTextEngine *text = NULL;
    LnvUi *ui = NULL;
    LnvGpuTexture tex = {0u};
    LnvUiHostServices hs;
    LnvUiDesc ud = lnv_ui_desc_default();
    LnvWidgetClassId btn_cls = 0u;
    LnvNode root, col = {0u}, btn = {0u};
    LnvRect b1, b2;
    HostSpy spy;
    int rc = 0;

    memset(&spy, 0, sizeof(spy));
    if (lnv_context_create(NULL, &ctx) != LNV_OK) return 1;
    if (lnv_text_engine_create(ctx, NULL, &text) != LNV_OK) {
        lnv_context_destroy(ctx);
        return 1;
    }

    /* Try software GPU device (falls back to hardware if software unavailable, e.g. Metal). */
    {
        LnvGpuDeviceDesc gd = lnv_gpu_device_desc_default();
        gd.flags = LNV_GPU_DEVICE_SOFTWARE;
        if (lnv_gpu_device_create(ctx, &gd, &dev) != LNV_OK) {
            gd.flags = 0u;
            (void)lnv_gpu_device_create(ctx, &gd, &dev);
        }
        if (dev != NULL) {
            if (lnv_render2d_create(dev, NULL, &r2d) == LNV_OK) {
                LnvGpuTextureDesc td;
                memset(&td, 0, sizeof(td));
                td.size = (uint32_t)sizeof(td);
                td.width = 400u;
                td.height = 300u;
                td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
                td.usage = LNV_GPU_TEXTURE_RENDER_TARGET;
                if (lnv_gpu_texture_create(dev, &td, NULL, &tex) != LNV_OK) {
                    tex.id = 0u;
                }
            }
        }
    }

    memset(&hs, 0, sizeof(hs));
    hs.size = (uint32_t)sizeof(hs);
    hs.user = &spy;
    hs.set_cursor = spy_set_cursor;
    hs.set_text_input = spy_set_text_input;
    hs.request_frame = spy_request_frame;
    ud.render2d = r2d;
    ud.text = text;
    ud.host = &hs;

    if (lnv_ui_create(ctx, &ud, &ui) != LNV_OK ||
        lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT) != LNV_OK) {
        rc = 1;
        goto done;
    }

    {
        static const LnvWidgetCallbacks cb = {
            (uint32_t)sizeof(LnvWidgetCallbacks), NULL, NULL, NULL, NULL, NULL, spy_widget_event, NULL, NULL, NULL,
            NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL
        };
        LnvWidgetClassDesc wd;
        memset(&wd, 0, sizeof(wd));
        wd.size = (uint32_t)sizeof(wd);
        wd.name = "ConfigButton";
        wd.base = "Control";
        wd.content = LNV_CONTENT_NONE;
        wd.focusable = true;
        wd.semantic_role = LNV_ROLE_BUTTON;
        wd.callbacks = &cb;
        if (lnv_ui_register_widget(ui, &wd, &btn_cls) != LNV_OK) {
            rc = 1;
            goto done;
        }
    }

    root = lnv_ui_root(ui);
    if (lnv_node_create(ui, LNV_WIDGET_COLUMN, &col) != LNV_OK ||
        lnv_node_create(ui, btn_cls, &btn) != LNV_OK ||
        lnv_node_append(ui, root, col) != LNV_OK ||
        lnv_node_append(ui, col, btn) != LNV_OK) {
        rc = 1;
        goto done;
    }
    (void)lnv_node_set_length(ui, btn, LNV_PROP_WIDTH, lnv_length_dp(120.0f));
    (void)lnv_node_set_length(ui, btn, LNV_PROP_HEIGHT, lnv_length_dp(40.0f));
    (void)lnv_node_set_enum(ui, btn, LNV_PROP_CURSOR, LNV_CURSOR_POINTER);
    (void)lnv_node_on(ui, btn, LNV_UI_EVENT_CLICK, 0u, spy_on_click, &spy, NULL);
    (void)lnv_node_on(ui, btn, LNV_UI_EVENT_KEY_DOWN, 0u, spy_on_key, &spy, NULL);

    /* Frame 1: initial layout + draw at 1.0x. */
    if (run_frame(ui, dev, r2d, tex, 400.0f, 300.0f, 1.0f, 16 * LNV_NS_PER_MS) != 0) {
        rc = 1;
        goto done;
    }
    b1 = lnv_node_window_bounds(ui, btn);
    if (b1.w < 119.0f || b1.h < 39.0f) {
        fprintf(stderr, "config.embed_ui: bad initial bounds %.1fx%.1f\n", b1.w, b1.h);
        rc = 1;
        goto done;
    }

    /* Frame 2: pointer hover + click + focus + key + posted task. */
    {
        LnvEvent ev;
        memset(&ev, 0, sizeof(ev));
        ev.type = LNV_EVENT_POINTER_MOVE;
        ev.timestamp_ns = 32 * LNV_NS_PER_MS;
        ev.u.pointer.pointer_id = 1u;
        ev.u.pointer.x = b1.x + 10.0f;
        ev.u.pointer.y = b1.y + 10.0f;
        (void)lnv_ui_push_event(ui, &ev);
        ev.type = LNV_EVENT_POINTER_DOWN;
        ev.u.pointer.button = LNV_BUTTON_LEFT;
        ev.u.pointer.clicks = 1u;
        (void)lnv_ui_push_event(ui, &ev);
        ev.type = LNV_EVENT_POINTER_UP;
        (void)lnv_ui_push_event(ui, &ev);
        (void)lnv_node_focus(ui, btn, LNV_FOCUS_PROGRAM);
        memset(&ev, 0, sizeof(ev));
        ev.type = LNV_EVENT_KEY_DOWN;
        ev.timestamp_ns = 32 * LNV_NS_PER_MS;
        ev.u.key.key = LNV_KEY_RETURN;
        (void)lnv_ui_push_event(ui, &ev);
        (void)lnv_ui_post(ui, spy_post_task, &spy);
    }
    if (run_frame(ui, dev, r2d, tex, 400.0f, 300.0f, 1.0f, 32 * LNV_NS_PER_MS) != 0) {
        rc = 1;
        goto done;
    }

    /* Frame 3: DPI scale change (1.0 -> 1.5x) re-snaps layout cleanly. */
    if (run_frame(ui, dev, r2d, tex, 266.0f, 200.0f, 1.5f, 48 * LNV_NS_PER_MS) != 0) {
        rc = 1;
        goto done;
    }
    b2 = lnv_node_window_bounds(ui, btn);
    if (b2.w < 119.0f || spy.click_count != 1u || spy.key_count != 1u || spy.post_count != 1u ||
        spy.last_cursor != LNV_CURSOR_POINTER || !spy.text_input_enabled || spy.request_frame_calls == 0u) {
        fprintf(stderr, "config.embed_ui: failed checks (click=%u key=%u post=%u cur=%u ime=%d req=%u)\n",
                (unsigned)spy.click_count, (unsigned)spy.key_count, (unsigned)spy.post_count,
                (unsigned)spy.last_cursor, (int)spy.text_input_enabled, (unsigned)spy.request_frame_calls);
        rc = 1;
        goto done;
    }

done:
    if (ui != NULL) lnv_ui_destroy(ui);
    if (tex.id != 0u) lnv_gpu_texture_destroy(dev, tex);
    if (r2d != NULL) lnv_render2d_destroy(r2d);
    if (text != NULL) lnv_text_engine_destroy(text);
    if (dev != NULL) lnv_gpu_device_destroy(dev);
    if (lnv_context_live_objects(ctx) != 0u) {
        fprintf(stderr, "config.embed_ui: leaked %llu objects\n", (unsigned long long)lnv_context_live_objects(ctx));
        rc = 1;
    }
    lnv_context_destroy(ctx);
    return rc;
}
