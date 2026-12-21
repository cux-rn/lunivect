/*
 * Manual outgoing OS drag-and-drop demo (RFC-0026 §4; Win32 OLE / Cocoa / X11 XDND / Wayland).
 * SPDX-License-Identifier: MIT
 *
 * Usage:
 *   drag-out-demo [path-to-file]
 * Drag inside the top half of the window to drag UTF-8 text into a text editor / browser.
 * Drag inside the bottom half to drag the given file (or this executable itself) into a file manager.
 * Completion events are printed to stdout.
 */
#include "lunivect/app.h"

#include <stdio.h>
#include <string.h>

typedef struct DemoState_ {
    LnvWindow *win;
    const char *file_path;
    bool armed;
    bool started;
    float down_x, down_y;
} DemoState_;

static bool on_event_(void *user, LnvApp *app, const LnvEvent *ev)
{
    DemoState_ *st = (DemoState_ *)user;
    LNV_UNUSED(app);
    if (ev->type == LNV_EVENT_DRAG_OUT_COMPLETE) {
        printf("DRAG_OUT_COMPLETE: drag_id=%llu action=%u result=%d accepted=%d\n",
               (unsigned long long)ev->u.drag_out.drag_id,
               (unsigned)ev->u.drag_out.action,
               (int)ev->u.drag_out.result,
               ev->u.drag_out.accepted ? 1 : 0);
        fflush(stdout);
        return true;
    }
    if (ev->type == LNV_EVENT_POINTER_DOWN && ev->u.pointer.button == LNV_BUTTON_LEFT) {
        st->armed = true;
        st->started = false;
        st->down_x = ev->u.pointer.x;
        st->down_y = ev->u.pointer.y;
    } else if (ev->type == LNV_EVENT_POINTER_UP) {
        st->armed = false;
        st->started = false;
    } else if (ev->type == LNV_EVENT_POINTER_MOVE && st->armed && !st->started) {
        float dx = ev->u.pointer.x - st->down_x;
        float dy = ev->u.pointer.y - st->down_y;
        if (dx * dx + dy * dy >= 36.0f) {
            LnvPlatformWindow *pw = lnv_window_platform(st->win);
            int32_t w = 0, h = 0;
            LnvDragDesc dd = lnv_drag_desc_default();
            uint64_t drag_id = 0ull;
            LnvResult r;
            st->started = true;
            st->armed = false;
            lnv_platform_window_size(pw, &w, &h);
            if (st->down_y < (float)h * 0.5f) {
                dd.text_utf8 = "Hello from Lunivect Drag-and-Drop!\nLine 2.";
                printf("Starting TEXT drag...\n");
            } else {
                const char *files[1];
                files[0] = st->file_path;
                dd.file_paths_utf8 = files;
                dd.file_count = 1u;
                printf("Starting FILE drag: %s\n", st->file_path);
            }
            fflush(stdout);
            r = lnv_platform_start_drag(lnv_app_platform(app), pw, &dd, &drag_id);
            if (r != LNV_OK) {
                printf("start_drag failed: %s\n", lnv_context_last_error(lnv_app_context(app)));
                fflush(stdout);
            }
        }
    }
    return false;
}

static bool on_frame_(void *user, LnvApp *app, const LnvAppFrame *frame)
{
    LnvGpuColorAttachment att;
    LnvGpuRenderPassDesc rp;
    LNV_UNUSED(user);
    LNV_UNUSED(app);
    memset(&att, 0, sizeof(att));
    att.texture = frame->target;
    att.load = LNV_GPU_LOAD_CLEAR;
    att.store = LNV_GPU_STORE_STORE;
    att.clear[0] = 0.14f;
    att.clear[1] = 0.24f;
    att.clear[2] = 0.36f;
    att.clear[3] = 1.0f;
    rp = lnv_gpu_render_pass_desc_default();
    rp.color = &att;
    rp.color_count = 1u;
    lnv_gpu_cmd_begin_render_pass(frame->cmd, &rp);
    lnv_gpu_cmd_end_render_pass(frame->cmd);
    return false;
}

int main(int argc, char **argv)
{
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvAppDesc ad = lnv_app_desc_default();
    LnvApp *app = NULL;
    LnvWindowDesc wd = lnv_window_desc_default();
    DemoState_ st;
    LnvResult r;

    memset(&st, 0, sizeof(st));
    st.file_path = (argc > 1 && argv[1][0] != '\0') ? argv[1] : argv[0];
    if (lnv_context_create(&cd, &ctx) != LNV_OK) return 1;
    ad.app_name = "Lunivect Drag-Out Demo";
    ad.callbacks.user = &st;
    ad.callbacks.event = on_event_;
    ad.callbacks.frame = on_frame_;
    r = lnv_app_create(ctx, &ad, &app);
    if (r != LNV_OK) {
        fprintf(stderr, "lnv_app_create failed: %s\n", lnv_context_last_error(ctx));
        lnv_context_destroy(ctx);
        return 1;
    }
    wd.title = "Drag top=TEXT, bottom=FILE";
    wd.width = 480;
    wd.height = 320;
    r = lnv_window_create(app, &wd, &st.win);
    if (r == LNV_OK) {
        printf("Drag inside top half for TEXT, bottom half for FILE (%s).\n", st.file_path);
        fflush(stdout);
        (void)lnv_app_run(app);
        lnv_window_destroy(st.win);
    }
    lnv_app_destroy(app);
    lnv_context_destroy(ctx);
    return r == LNV_OK ? 0 : 1;
}
