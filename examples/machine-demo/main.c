/*
 * Four things that are a state machine each: a play button, pull to refresh, a like and a button that sends (RFC-0058). For looking at,
 * not a test.
 * SPDX-License-Identifier: MIT
 *
 * What the states look like and how one becomes the other is in machine-demo.lnvl. Here is only what an application knows: that the
 * music plays, where the finger is, that the answer has come.
 */
#include "lunivect/app.h"
#include "lunivect/layout.h"
#include "lunivect/ui_machine.h"
#include "lunivect/ui_widgets.h"
#include "lunivect/ui_workbench.h"

#include <stdio.h>
#include <string.h>

static const unsigned char demo_layout[] = {
#include "machine-demo.lnvl.inc" /* the bytes of the file: embed.cmake */
};

/* What takes a while in a real program: it is over when the clock says so. */
enum { JOB_PLAY, JOB_REFRESH, JOB_SEND, JOB_COUNT };

typedef struct Demo {
    LnvContext *ctx;
    LnvApp *app;
    LnvWindow *win;
    LnvUi *ui;
    LnvStore *store;
    LnvLayoutDoc *doc;
    LnvLayoutInstance *inst;
    LnvNode pull, send;
    int64_t due_ns[JOB_COUNT]; /* 0: nothing is going on */
    float from_y;              /* where the drag has begun */
    bool held, liked, playing, dark;
} Demo;

static Demo demo;

static void demo_set(const char *path, LnvValue v) { (void)lnv_store_set(demo.store, path, &v); }

static void demo_status(const char *status) { demo_set("player.status", lnv_value_string(status, strlen(status))); }

static void demo_start(uint32_t job, int64_t ms)
{
    demo.due_ns[job] = lnv_time_now_ns() + ms * LNV_NS_PER_MS;
    lnv_window_request_frame(demo.win);
}

static bool demo_checked(const char *id)
{
    LnvValue v = lnv_value_bool(false);
    const LnvNode box = lnv_ui_find(demo.ui, lnv_ui_root(demo.ui), id);
    return lnv_node_get(demo.ui, box, LNV_PROP_CHECKED, &v) == LNV_OK && v.type == LNV_VALUE_BOOL && v.u.b;
}

/* ==== What the layout asks for =============================================================== */

static void on_play(LnvUi *ui, LnvUiEvent *e, void *user)
{
    LNV_UNUSED(ui);
    LNV_UNUSED(e);
    LNV_UNUSED(user);
    if (demo.playing || demo.due_ns[JOB_PLAY] != 0) {
        demo.playing = false;
        demo.due_ns[JOB_PLAY] = 0;
        demo_status("paused");
        return;
    }
    demo_status("loading");
    demo_start(JOB_PLAY, demo_checked("quick") ? 100 : 900);
}

static void on_like(LnvUi *ui, LnvUiEvent *e, void *user)
{
    LNV_UNUSED(ui);
    LNV_UNUSED(e);
    LNV_UNUSED(user);
    demo.liked = !demo.liked;
    demo_set("like.yes", lnv_value_bool(demo.liked));
}

static void on_send(LnvUi *ui, LnvUiEvent *e, void *user)
{
    LNV_UNUSED(e);
    LNV_UNUSED(user);
    (void)lnv_node_machine_fire(ui, demo.send, "send"); /* while it sends no transition takes this: nothing happens */
}

static void on_sending(LnvUi *ui, LnvUiEvent *e, void *user)
{
    LNV_UNUSED(ui);
    LNV_UNUSED(e);
    LNV_UNUSED(user);
    demo_start(JOB_SEND, 1000);
}

static void on_refresh(LnvUi *ui, LnvUiEvent *e, void *user)
{
    LNV_UNUSED(ui);
    LNV_UNUSED(e);
    LNV_UNUSED(user);
    demo_start(JOB_REFRESH, 1200);
}

static void on_calm(LnvUi *ui, LnvUiEvent *e, void *user)
{
    LNV_UNUSED(e);
    LNV_UNUSED(user);
    lnv_anim_driver_set_reduced_motion(lnv_ui_anim_driver(ui), demo_checked("calm"));
}

static void on_theme(LnvUi *ui, LnvUiEvent *e, void *user)
{
    LnvTheme *theme = NULL;
    LNV_UNUSED(ui);
    LNV_UNUSED(e);
    LNV_UNUSED(user);
    demo.dark = !demo.dark;
    if (lnv_theme_create_builtin(demo.ctx, demo.dark ? LNV_BUILTIN_THEME_DARK : LNV_BUILTIN_THEME_LIGHT, NULL, &theme) != LNV_OK) return;
    (void)lnv_app_set_theme(demo.app, theme);
    lnv_theme_release(theme);
    (void)lnv_layout_apply_patch(demo.inst, demo.doc, NULL); /* `theme "…"` in a layout is what it was when the layout was applied */
}

/* The finger or the mouse on the list: how far it is pulled, and whether it is held. */
static void on_pull(LnvUi *ui, LnvUiEvent *e, void *user)
{
    const LnvPointerEventData *p;
    const char *state = lnv_node_machine_state(ui, demo.pull);
    LNV_UNUSED(user);
    if (e->type == LNV_UI_EVENT_POINTER_CANCEL || e->input == NULL) {
        demo.held = false;
        demo_set("pull.held", lnv_value_bool(false));
        return;
    }
    p = &e->input->u.pointer;
    switch (e->type) {
    case LNV_UI_EVENT_POINTER_DOWN:
        if (state == NULL || strcmp(state, "busy") == 0 || strcmp(state, "done") == 0) return;
        if (lnv_node_capture_pointer(ui, demo.pull, p->pointer_id) != LNV_OK) return;
        demo.held = true;
        demo.from_y = p->y;
        break;
    case LNV_UI_EVENT_POINTER_MOVE:
        break;
    default:
        if (!demo.held) return;
        demo.held = false;
        demo_set("pull.held", lnv_value_bool(false));
        return;
    }
    if (!demo.held) return;
    demo_set("pull.held", lnv_value_bool(true));
    demo_set("pull.distance", lnv_value_float(p->y > demo.from_y ? 0.6f * (p->y - demo.from_y) : 0.0f));
}

/* ==== The program ============================================================================ */

static void demo_over(uint32_t job)
{
    switch (job) {
    case JOB_PLAY:
        demo.playing = !demo_checked("broken");
        demo_status(demo.playing ? "playing" : "failed");
        break;
    case JOB_REFRESH:
        (void)lnv_node_machine_fire(demo.ui, demo.pull, "refreshed");
        break;
    default:
        (void)lnv_node_machine_fire(demo.ui, demo.send, demo_checked("offline") ? "lost" : "sent");
        break;
    }
}

static bool demo_on_frame(void *user, LnvApp *app, const LnvAppFrame *fr)
{
    const int64_t now = lnv_time_now_ns();
    LnvRender2DTarget rt;
    LnvCanvas *canvas = NULL;
    bool waits = false;
    uint32_t i;
    LNV_UNUSED(user);
    for (i = 0u; i < JOB_COUNT; ++i) {
        if (demo.due_ns[i] != 0 && now >= demo.due_ns[i]) {
            demo.due_ns[i] = 0;
            demo_over(i);
        }
        waits = waits || demo.due_ns[i] != 0;
    }
    memset(&rt, 0, sizeof(rt)); /* the layout covers all of it */
    rt.size = (uint32_t)sizeof(rt);
    rt.texture = fr->target;
    rt.load = LNV_GPU_LOAD_CLEAR;
    rt.content_scale = fr->scale;
    rt.time_ns = fr->present_time_ns;
    if (lnv_render2d_begin(lnv_app_render2d(app), &rt, &canvas) == LNV_OK) (void)lnv_render2d_end(lnv_app_render2d(app), canvas, fr->cmd);
    return waits;
}

static LnvResult demo_icon(const char *name, const LnvPathVerb *verbs, uint32_t verb_count, const LnvVec2 *points, uint32_t point_count, float stroke)
{
    LnvPathData path;
    LnvIconDesc d;
    memset(&d, 0, sizeof(d));
    path.verbs = verbs;
    path.verb_count = verb_count;
    path.points = points;
    path.point_count = point_count;
    d.size = (uint32_t)sizeof(d);
    d.kind = LNV_ICON_VECTOR;
    d.flags = stroke > 0.0f ? LNV_ICON_FLAG_STROKE : 0u;
    d.path = &path;
    d.viewbox_width = d.viewbox_height = 24.0f;
    d.stroke_width = stroke;
    return lnv_ui_icon_register(demo.ui, name, &d);
}

static LnvResult demo_icons(void)
{
    static const LnvPathVerb play_v[] = {LNV_PATH_MOVE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO, LNV_PATH_CLOSE};
    static const LnvVec2 play_p[] = {{7.0f, 4.5f}, {20.0f, 12.0f}, {7.0f, 19.5f}};
    static const LnvPathVerb pause_v[] = {LNV_PATH_MOVE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO, LNV_PATH_CLOSE,
                                          LNV_PATH_MOVE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO, LNV_PATH_CLOSE};
    static const LnvVec2 pause_p[] = {{6.0f, 5.0f},  {10.0f, 5.0f}, {10.0f, 19.0f}, {6.0f, 19.0f},
                                      {14.0f, 5.0f}, {18.0f, 5.0f}, {18.0f, 19.0f}, {14.0f, 19.0f}};
    static const LnvPathVerb heart_v[] = {LNV_PATH_MOVE_TO, LNV_PATH_CUBIC_TO, LNV_PATH_CUBIC_TO, LNV_PATH_CUBIC_TO, LNV_PATH_CUBIC_TO, LNV_PATH_CLOSE};
    static const LnvVec2 heart_p[] = {{12.0f, 20.5f}, {5.0f, 15.5f}, {2.5f, 12.0f}, {2.5f, 8.7f}, {2.5f, 3.0f}, {9.5f, 2.0f}, {12.0f, 7.0f},
                                      {14.5f, 2.0f},  {21.5f, 3.0f}, {21.5f, 8.7f}, {21.5f, 12.0f}, {19.0f, 15.5f}, {12.0f, 20.5f}};
    /* three quarters of a circle */
    static const LnvPathVerb ring_v[] = {LNV_PATH_MOVE_TO, LNV_PATH_CUBIC_TO, LNV_PATH_CUBIC_TO, LNV_PATH_CUBIC_TO};
    static const LnvVec2 ring_p[] = {{12.0f, 3.0f}, {16.97f, 3.0f}, {21.0f, 7.03f}, {21.0f, 12.0f}, {21.0f, 16.97f},
                                     {16.97f, 21.0f}, {12.0f, 21.0f}, {7.03f, 21.0f}, {3.0f, 16.97f}, {3.0f, 12.0f}};
    LnvResult r = demo_icon("demo.play", play_v, 4u, play_p, 3u, 0.0f);
    if (r == LNV_OK) r = demo_icon("demo.pause", pause_v, 10u, pause_p, 8u, 0.0f);
    if (r == LNV_OK) r = demo_icon("demo.heart", heart_v, 6u, heart_p, 13u, 0.0f);
    if (r == LNV_OK) r = demo_icon("demo.ring", ring_v, 4u, ring_p, 10u, 2.5f);
    return r;
}

static LnvResult demo_build(void)
{
    static const struct {
        const char *name;
        LnvUiHandlerFn fn;
    } handlers[] = {{"onPlay", on_play},       {"onLike", on_like}, {"onSend", on_send}, {"onSending", on_sending},
                    {"onRefresh", on_refresh}, {"onCalm", on_calm}, {"onTheme", on_theme}};
    static const uint32_t pointer[] = {LNV_UI_EVENT_POINTER_DOWN, LNV_UI_EVENT_POINTER_MOVE, LNV_UI_EVENT_POINTER_UP, LNV_UI_EVENT_POINTER_CANCEL};
    LnvLayoutInstantiateDesc id = lnv_layout_instantiate_desc_default();
    LnvLayoutDiagList *diags = NULL;
    uint32_t i;
    LnvResult r = demo_icons();
    if (r == LNV_OK) r = lnv_layout_enable_machines(demo.ui); /* once, before a layout with a machine in it is loaded */
    for (i = 0u; i < LNV_ARRAY_COUNT(handlers) && r == LNV_OK; ++i) r = lnv_ui_register_handler(demo.ui, handlers[i].name, handlers[i].fn, NULL);
    if (r == LNV_OK) r = lnv_store_create(demo.ctx, NULL, &demo.store);
    if (r != LNV_OK) return r;
    demo.liked = true;
    demo_status("paused");
    demo_set("like.yes", lnv_value_bool(true));
    demo_set("pull.held", lnv_value_bool(false));
    demo_set("pull.distance", lnv_value_float(0.0f));

    r = lnv_layout_load_text(demo.ctx, (const char *)demo_layout, sizeof(demo_layout), NULL, &demo.doc, &diags);
    for (i = 0u; i < lnv_layout_diag_count(diags); ++i) {
        LnvLayoutDiag d;
        if (lnv_layout_diag_get(diags, i, &d) == LNV_OK) fprintf(stderr, "machine-demo.lnvl:%u:%u: %s: %s\n", d.line, d.column, d.code, d.message);
    }
    lnv_layout_diag_list_destroy(diags);
    id.model = lnv_store_model(demo.store);
    if (r == LNV_OK) r = lnv_layout_instantiate(demo.ui, demo.doc, &id, &demo.inst);
    if (r != LNV_OK) return r;
    demo.pull = lnv_ui_find(demo.ui, lnv_ui_root(demo.ui), "pull");
    demo.send = lnv_ui_find(demo.ui, lnv_ui_root(demo.ui), "send");
    for (i = 0u; i < LNV_ARRAY_COUNT(pointer) && r == LNV_OK; ++i) r = lnv_node_on(demo.ui, demo.pull, pointer[i], 0u, on_pull, NULL, NULL);
    return r;
}

int main(void)
{
    LnvAppDesc ad = lnv_app_desc_default();
    LnvWindowDesc wd = lnv_window_desc_default();
    LnvResult r;
    if (lnv_context_create(NULL, &demo.ctx) != LNV_OK) return 1;
    ad.app_name = "Lunivect machine-demo";
    ad.callbacks.frame = demo_on_frame;
    r = lnv_app_create(demo.ctx, &ad, &demo.app);
    if (r == LNV_OK) {
        wd.title = "动画状态机";
        wd.width = 760;
        wd.height = 860;
        wd.min_width = 560;
        wd.min_height = 480;
        wd.ui = true;
        r = lnv_window_create(demo.app, &wd, &demo.win);
    }
    if (r == LNV_OK) {
        demo.ui = lnv_window_ui(demo.win);
        r = lnv_ui_register_builtin_widgets(demo.ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC);
    }
    if (r == LNV_OK) r = demo_build();
    if (r == LNV_OK) r = lnv_app_run(demo.app);
    if (r != LNV_OK) fprintf(stderr, "machine-demo: %s: %s\n", lnv_result_name(r), lnv_context_last_error(demo.ctx));
    lnv_layout_instance_destroy(demo.inst); /* before the UI, which the window has */
    lnv_window_destroy(demo.win);
    lnv_app_destroy(demo.app);
    lnv_layout_doc_release(demo.doc);
    lnv_store_destroy(demo.store);
    lnv_context_destroy(demo.ctx);
    return r == LNV_OK ? 0 : 1;
}
