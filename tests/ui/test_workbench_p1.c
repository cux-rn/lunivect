/*
 * Lunivect UI Workbench PR 1 unit tests (RFC-0028 §1.2-§1.4, §4, §10; T5-WB-01).
 * SPDX-License-Identifier: MIT
 *
 * Covers: LnvCommandDesc legacy size compatibility & tail extensions, radio group mutual
 * exclusion, state/label/icon mutations, get_info/count/enumerate order, re-entrant listeners,
 * custom vector/bitmap icons (override/restore, limits, device recovery), multi-chord keymap,
 * scope overlap/conflicts, two-chord state machine + TEXT_INPUT/AltGr/IME suppression,
 * 4,096-command O(1) index perf, and JSON round-trip with atomic rollback.
 */
#include "lnv_test.h"
#include "lunivect/ui_workbench.h"
#include "lunivect/core/time.h"

#include <math.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

typedef struct WbTestEnv_ {
    LnvTrackingAllocator tr;
    LnvContext *ctx;
    LnvUi *ui;
} WbTestEnv_;

static bool wb_env_init_(WbTestEnv_ *e, bool with_render2d)
{
    LnvContextDesc cd;
    LnvUiDesc ud;
    (void)with_render2d;
    memset(e, 0, sizeof(*e));
    lnv_tracking_allocator_init(&e->tr, NULL);
    cd = lnv_context_desc_default();
    cd.allocator = &e->tr.iface;
    if (lnv_context_create(&cd, &e->ctx) != LNV_OK) {
        lnv_tracking_allocator_destroy(&e->tr);
        return false;
    }
    ud = lnv_ui_desc_default();
    if (lnv_ui_create(e->ctx, &ud, &e->ui) != LNV_OK) {
        lnv_context_destroy(e->ctx);
        lnv_tracking_allocator_destroy(&e->tr);
        return false;
    }
    if (lnv_ui_register_builtin_widgets(e->ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) != LNV_OK) {
        lnv_ui_destroy(e->ui);
        lnv_context_destroy(e->ctx);
        lnv_tracking_allocator_destroy(&e->tr);
        return false;
    }
    return true;
}

static void wb_env_destroy_(WbTestEnv_ *e)
{
    LnvAllocStats st;
    lnv_ui_destroy(e->ui);
    lnv_context_destroy(e->ctx);
    lnv_tracking_allocator_stats(&e->tr, &st);
    LNV_CHECK_EQ_U64(st.live_count, 0u);
    LNV_CHECK_EQ_U64(st.live_bytes, 0u);
    lnv_tracking_allocator_destroy(&e->tr);
}

static void wb_noop_exec_(LnvUi *ui, LnvCommand cmd, void *user)
{
    LNV_UNUSED(ui);
    LNV_UNUSED(cmd);
    if (user != NULL) (*(uint32_t *)user)++;
}

typedef struct WbExecRec_ {
    LnvCommand last_cmd;
    uint32_t count;
} WbExecRec_;

static void wb_rec_exec_(LnvUi *ui, LnvCommand cmd, void *user)
{
    WbExecRec_ *rec = (WbExecRec_ *)user;
    LNV_UNUSED(ui);
    rec->last_cmd = cmd;
    rec->count++;
}

typedef struct WbLegacyCmdDesc_ {
    uint32_t size;
    const char *name;
    const char *label;
    LnvShortcut shortcut;
    LnvNode scope;
    LnvCommandFn execute;
    void *user;
} WbLegacyCmdDesc_;

static void wb_pump_frame_(LnvUi *ui, int64_t time_ns)
{
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    fi.time_ns = time_ns;
    fi.width = 800.0f;
    fi.height = 600.0f;
    fi.content_scale = 1.0f;
    LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(ui));
}

static void wb_push_key_(LnvUi *ui, LnvKey key, LnvKeyMods mods, uint32_t scancode, int64_t ts_ns)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_KEY_DOWN;
    ev.timestamp_ns = ts_ns;
    ev.u.key.key = key;
    ev.u.key.mods = mods;
    ev.u.key.scancode = scancode;
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
}

static void wb_push_text_(LnvUi *ui, const char *utf8, int64_t ts_ns)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_TEXT_INPUT;
    ev.timestamp_ns = ts_ns;
    ev.u.text.text = utf8;
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
}

static void wb_push_editing_(LnvUi *ui, const char *utf8, int64_t ts_ns)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_TEXT_EDITING;
    ev.timestamp_ns = ts_ns;
    ev.u.editing.text = utf8;
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
}

static void wb_focus_window_(LnvUi *ui, bool gained, int64_t ts_ns)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = gained ? LNV_EVENT_WINDOW_FOCUS_GAINED : LNV_EVENT_WINDOW_FOCUS_LOST;
    ev.timestamp_ns = ts_ns;
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
}

typedef struct WbTextLog_ {
    char buf[128];
    size_t len;
    uint32_t count;
} WbTextLog_;

static void wb_on_text_input_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    WbTextLog_ *log = (WbTextLog_ *)user;
    LNV_UNUSED(ui);
    if (ev->input != NULL && ev->input->u.text.text != NULL) {
        size_t sl = strlen(ev->input->u.text.text);
        if (log->len + sl < sizeof(log->buf)) {
            memcpy(log->buf + log->len, ev->input->u.text.text, sl);
            log->len += sl;
            log->buf[log->len] = '\0';
        }
        log->count++;
    }
}

typedef struct WbChordLog_ {
    uint32_t pending_cnt;
    uint32_t cancel_cnt;
    LnvKeyChordCancelReason last_reason;
    LnvKey last_first_key;
} WbChordLog_;

static void wb_on_chord_pending_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    WbChordLog_ *l = (WbChordLog_ *)user;
    const LnvKeyChordEventArgs *a = (const LnvKeyChordEventArgs *)ev->args;
    LNV_UNUSED(ui);
    l->pending_cnt++;
    if (a != NULL) l->last_first_key = a->pending.first.key;
}

static void wb_on_chord_cancelled_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    WbChordLog_ *l = (WbChordLog_ *)user;
    const LnvKeyChordEventArgs *a = (const LnvKeyChordEventArgs *)ev->args;
    LNV_UNUSED(ui);
    l->cancel_cnt++;
    if (a != NULL) l->last_reason = a->reason;
}

/* ---- Test 1: Legacy desc size, tail fields, radio mutex, enumerate & validation ------------- */

static void test_wb_commands_and_radio(void)
{
    WbTestEnv_ env;
    WbLegacyCmdDesc_ leg;
    LnvCommand c_leg = {0u}, c_bad = {0u}, r1 = {0u}, r2 = {0u}, r3 = {0u}, tog = {0u};
    LnvCommandDesc d;
    LnvCommandInfo info;
    LnvCommand listed[8];
    uint32_t total = 0u;

    LNV_CHECK(wb_env_init_(&env, false));

    /* Legacy ABI caller with pre-RFC-0028 struct size must succeed. */
    memset(&leg, 0, sizeof(leg));
    leg.size = (uint32_t)sizeof(WbLegacyCmdDesc_);
    leg.name = "legacy.cmd";
    leg.label = "Legacy";
    leg.shortcut.key = (LnvKey)'l';
    leg.shortcut.mods = LNV_MOD_CTRL;
    leg.execute = wb_noop_exec_;
    LNV_CHECK_OK(lnv_ui_command_create(env.ui, (const LnvCommandDesc *)&leg, &c_leg));
    info = lnv_command_info_default();
    LNV_CHECK_OK(lnv_ui_command_get_info(env.ui, c_leg, &info));
    LNV_CHECK(strcmp(info.name, "legacy.cmd") == 0);
    LNV_CHECK(info.icon_name == NULL && info.radio_group == NULL && info.category == NULL);
    LNV_CHECK(info.default_second.key == LNV_KEY_UNKNOWN && !info.checkable && !info.checked);

    /* Validation rejections. */
    d = lnv_command_desc_default();
    d.name = "bad.second";
    d.execute = wb_noop_exec_;
    d.shortcut_second.key = (LnvKey)'c';
    LNV_CHECK_EQ_INT(lnv_ui_command_create(env.ui, &d, &c_bad), LNV_ERR_INVALID_ARGUMENT);

    d = lnv_command_desc_default();
    d.name = "bad.radio";
    d.execute = wb_noop_exec_;
    d.radio_group = "align";
    d.checkable = false;
    LNV_CHECK_EQ_INT(lnv_ui_command_create(env.ui, &d, &c_bad), LNV_ERR_INVALID_ARGUMENT);

    d = lnv_command_desc_default();
    d.name = "bad\nctrl";
    d.execute = wb_noop_exec_;
    LNV_CHECK_EQ_INT(lnv_ui_command_create(env.ui, &d, &c_bad), LNV_ERR_INVALID_ARGUMENT);

    /* Radio group mutual exclusion + initial checked on r2 unchecks r1. */
    d = lnv_command_desc_default();
    d.name = "align.left";
    d.label = "&Left";
    d.icon_name = "list";
    d.category = "Align";
    d.checkable = true;
    d.checked = true;
    d.radio_group = "align";
    d.shortcut.key = (LnvKey)'k';
    d.shortcut.mods = LNV_MOD_CTRL;
    d.shortcut_second.key = (LnvKey)'l';
    d.shortcut_second.mods = 0u;
    d.execute = wb_noop_exec_;
    LNV_CHECK_OK(lnv_ui_command_create(env.ui, &d, &r1));
    LNV_CHECK(lnv_ui_command_is_checked(env.ui, r1));

    d.name = "align.center";
    d.label = "&Center";
    d.shortcut_second.key = (LnvKey)'c';
    LNV_CHECK_OK(lnv_ui_command_create(env.ui, &d, &r2));
    LNV_CHECK(!lnv_ui_command_is_checked(env.ui, r1));
    LNV_CHECK(lnv_ui_command_is_checked(env.ui, r2));

    d.name = "align.right";
    d.checked = false;
    d.shortcut_second.key = (LnvKey)'r';
    LNV_CHECK_OK(lnv_ui_command_create(env.ui, &d, &r3));
    LNV_CHECK_OK(lnv_ui_command_set_checked(env.ui, r3, true));
    LNV_CHECK(!lnv_ui_command_is_checked(env.ui, r1));
    LNV_CHECK(!lnv_ui_command_is_checked(env.ui, r2));
    LNV_CHECK(lnv_ui_command_is_checked(env.ui, r3));

    /* Non-checkable rejects set_checked. */
    LNV_CHECK_EQ_INT(lnv_ui_command_set_checked(env.ui, c_leg, true), LNV_ERR_PRECONDITION);

    /* Label & icon mutations. */
    LNV_CHECK_OK(lnv_ui_command_set_label(env.ui, r3, "Align Right"));
    LNV_CHECK_OK(lnv_ui_command_set_icon(env.ui, r3, "settings"));
    info = lnv_command_info_default();
    LNV_CHECK_OK(lnv_ui_command_get_info(env.ui, r3, &info));
    LNV_CHECK(strcmp(info.label, "Align Right") == 0);
    LNV_CHECK(strcmp(info.icon_name, "settings") == 0);
    LNV_CHECK(strcmp(info.category, "Align") == 0);
    LNV_CHECK_OK(lnv_ui_command_set_icon(env.ui, r3, NULL));
    info = lnv_command_info_default();
    LNV_CHECK_OK(lnv_ui_command_get_info(env.ui, r3, &info));
    LNV_CHECK(info.icon_name == NULL);

    /* Toggle checkable command. */
    d = lnv_command_desc_default();
    d.name = "view.minimap";
    d.checkable = true;
    d.checked = false;
    d.execute = wb_noop_exec_;
    LNV_CHECK_OK(lnv_ui_command_create(env.ui, &d, &tog));
    LNV_CHECK_OK(lnv_ui_command_set_checked(env.ui, tog, true));
    LNV_CHECK(lnv_ui_command_is_checked(env.ui, tog));

    /* Enumeration preserves exact registration order even after deleting middle command. */
    lnv_ui_command_destroy(env.ui, r2);
    LNV_CHECK_EQ_U64(lnv_ui_command_count(env.ui), 4u);
    LNV_CHECK_OK(lnv_ui_command_enumerate(env.ui, NULL, 0u, &total));
    LNV_CHECK_EQ_U64(total, 4u);
    LNV_CHECK_OK(lnv_ui_command_enumerate(env.ui, listed, 8u, &total));
    LNV_CHECK_EQ_U64(total, 4u);
    LNV_CHECK_EQ_U64(listed[0].id, c_leg.id);
    LNV_CHECK_EQ_U64(listed[1].id, r1.id);
    LNV_CHECK_EQ_U64(listed[2].id, r3.id);
    LNV_CHECK_EQ_U64(listed[3].id, tog.id);

    wb_env_destroy_(&env);
}

/* ---- Test 2: Command listeners & re-entrant destroy / add / remove -------------------------- */

typedef struct WbListenerState_ {
    LnvCommandListenerId self_id;
    LnvCommandListenerId victim_id;
    LnvCommand destroy_target;
    uint32_t events_seen;
    uint32_t destroyed_seen;
    bool read_name_on_destroy;
    bool self_remove;
    bool did_action;
} WbListenerState_;

static void wb_reentrant_listener_(LnvUi *ui, LnvCommand cmd, LnvCommandChangeFlags changed, void *user)
{
    WbListenerState_ *s = (WbListenerState_ *)user;
    s->events_seen++;
    if ((changed & LNV_COMMAND_CHANGE_DESTROYED) != 0u) {
        LnvCommandInfo info = lnv_command_info_default();
        s->destroyed_seen++;
        /* get_info must remain readable during DESTROYED notification (RFC-0028 §1.3). */
        if (lnv_ui_command_get_info(ui, cmd, &info) == LNV_OK && info.name != NULL && info.name[0] != '\0') {
            s->read_name_on_destroy = true;
        }
    }
    if (!s->did_action && s->destroy_target.id != 0u && cmd.id == s->destroy_target.id &&
        (changed & LNV_COMMAND_CHANGE_ENABLED) != 0u) {
        s->did_action = true;
        if (s->victim_id != 0u) lnv_ui_command_remove_listener(ui, s->victim_id);
        if (s->self_remove) lnv_ui_command_remove_listener(ui, s->self_id);
        lnv_ui_command_destroy(ui, cmd);
        /* Double destroy from re-entrancy must be a safe no-op. */
        lnv_ui_command_destroy(ui, cmd);
    }
}

static void test_wb_command_listeners_reentrant(void)
{
    WbTestEnv_ env;
    WbListenerState_ s1, s2, s3;
    LnvCommandDesc d;
    LnvCommand c = {0u};
    LnvCommandListenerId ids[LNV_UI_MAX_COMMAND_LISTENERS];
    LnvCommandListenerId extra = 0u;
    uint32_t i;

    LNV_CHECK(wb_env_init_(&env, false));
    memset(&s1, 0, sizeof(s1));
    memset(&s2, 0, sizeof(s2));
    memset(&s3, 0, sizeof(s3));
    s1.self_remove = true;

    LNV_CHECK_OK(lnv_ui_command_add_listener(env.ui, wb_reentrant_listener_, &s1, &s1.self_id));
    LNV_CHECK_OK(lnv_ui_command_add_listener(env.ui, wb_reentrant_listener_, &s2, &s2.self_id));
    LNV_CHECK_OK(lnv_ui_command_add_listener(env.ui, wb_reentrant_listener_, &s3, &s3.self_id));
    s1.victim_id = s2.self_id;

    d = lnv_command_desc_default();
    d.name = "reent.cmd";
    d.execute = wb_noop_exec_;
    LNV_CHECK_OK(lnv_ui_command_create(env.ui, &d, &c));
    s1.destroy_target = c;

    /* set_enabled triggers s1, which removes s2, removes self, and destroys c twice.
     * Bystander s3 remains subscribed and must still read get_info during DESTROYED. */
    lnv_ui_command_set_enabled(env.ui, c, false);
    LNV_CHECK(s1.did_action);
    LNV_CHECK(s3.read_name_on_destroy);
    LNV_CHECK_EQ_U64(s3.destroyed_seen, 1u);
    LNV_CHECK_EQ_U64(s1.destroyed_seen, 0u); /* s1 removed itself before nested destroy */
    LNV_CHECK_EQ_U64(s2.events_seen, 1u);    /* only CREATED; removed before ENABLED ran for s2 */
    LNV_CHECK_EQ_U64(lnv_ui_command_count(env.ui), 0u);
    lnv_ui_command_remove_listener(env.ui, s3.self_id);

    /* Listener limit (64). */
    for (i = 0u; i < LNV_UI_MAX_COMMAND_LISTENERS; ++i) {
        LNV_CHECK_OK(lnv_ui_command_add_listener(env.ui, wb_reentrant_listener_, &s2, &ids[i]));
    }
    LNV_CHECK_EQ_INT(lnv_ui_command_add_listener(env.ui, wb_reentrant_listener_, &s2, &extra), LNV_ERR_LIMIT_EXCEEDED);
    LNV_CHECK_EQ_U64(extra, 0u);
    for (i = 0u; i < LNV_UI_MAX_COMMAND_LISTENERS; ++i) {
        lnv_ui_command_remove_listener(env.ui, ids[i]);
    }
    wb_env_destroy_(&env);
}

/* ---- Test 3: Custom icon registry (vector & bitmap, override/restore, limits, device loss) -- */

static void test_wb_custom_icons(void)
{
    WbTestEnv_ env;
    LnvPathVerb verbs[4] = {LNV_PATH_MOVE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO, LNV_PATH_CLOSE};
    LnvVec2 pts[3] = {{2.0f, 2.0f}, {14.0f, 8.0f}, {2.0f, 14.0f}};
    LnvPathData pd;
    LnvIconDesc id;
    uint8_t rgba[4 * 4 * 4];
    uint32_t i;

    LNV_CHECK(wb_env_init_(&env, false));
    LNV_CHECK(lnv_ui_icon_exists(env.ui, "close"));
    LNV_CHECK(!lnv_ui_icon_exists(env.ui, "app.custom.tri"));

    /* Register custom vector icon & mutate caller buffers to confirm deep copy. */
    pd.verbs = verbs;
    pd.verb_count = 4u;
    pd.points = pts;
    pd.point_count = 3u;
    id = lnv_icon_desc_default();
    id.kind = LNV_ICON_VECTOR;
    id.path = &pd;
    id.viewbox_width = 16.0f;
    id.viewbox_height = 16.0f;
    LNV_CHECK_OK(lnv_ui_icon_register(env.ui, "app.custom.tri", &id));
    pts[0].x = -999.0f;
    LNV_CHECK(lnv_ui_icon_exists(env.ui, "app.custom.tri"));

    /* Override built-in "close" with tintable bitmap, then unregister to restore built-in. */
    for (i = 0u; i < 16u; ++i) {
        rgba[i * 4u + 0u] = 255u;
        rgba[i * 4u + 1u] = 80u;
        rgba[i * 4u + 2u] = 40u;
        rgba[i * 4u + 3u] = 255u;
    }
    id = lnv_icon_desc_default();
    id.kind = LNV_ICON_BITMAP;
    id.flags = LNV_ICON_FLAG_TINTABLE;
    id.rgba8_pixels = rgba;
    id.width = 4u;
    id.height = 4u;
    LNV_CHECK_OK(lnv_ui_icon_register(env.ui, "close", &id));
    LNV_CHECK(lnv_ui_icon_exists(env.ui, "close"));
    LNV_CHECK_OK(lnv_ui_icon_unregister(env.ui, "close"));
    LNV_CHECK(lnv_ui_icon_exists(env.ui, "close")); /* built-in restored */

    /* Reject bad dimensions, invalid flags, invalid viewbox, bad names. */
    id.width = LNV_UI_MAX_ICON_BITMAP_DIM + 1u;
    LNV_CHECK_EQ_INT(lnv_ui_icon_register(env.ui, "bad.big", &id), LNV_ERR_LIMIT_EXCEEDED);
    id.width = 4u;
    id.flags = LNV_ICON_FLAG_STROKE; /* vector-only flag on bitmap */
    LNV_CHECK_EQ_INT(lnv_ui_icon_register(env.ui, "bad.flag", &id), LNV_ERR_INVALID_ARGUMENT);
    id = lnv_icon_desc_default();
    id.kind = LNV_ICON_VECTOR;
    id.path = &pd;
    id.viewbox_width = NAN;
    LNV_CHECK_EQ_INT(lnv_ui_icon_register(env.ui, "bad.vb", &id), LNV_ERR_INVALID_ARGUMENT);
    id.viewbox_width = 16.0f;
    LNV_CHECK_EQ_INT(lnv_ui_icon_register(env.ui, "bad\tname", &id), LNV_ERR_INVALID_ARGUMENT);

    /* Real draw smoke (with Icon widget) if a GPU device can be created on this host. */
    {
        LnvGpuDeviceDesc gdd = lnv_gpu_device_desc_default();
        LnvGpuDevice *dev = NULL;
#if defined(__APPLE__)
        gdd.flags = 0u;
#else
        gdd.flags = LNV_GPU_DEVICE_SOFTWARE;
#endif
        if (lnv_gpu_device_create(env.ctx, &gdd, &dev) == LNV_OK && dev != NULL) {
            LnvRender2DDesc rdesc = lnv_render2d_desc_default();
            LnvRender2D *r2d = NULL;
            if (lnv_render2d_create(dev, &rdesc, &r2d) == LNV_OK && r2d != NULL) {
                LnvUiDesc ud2 = lnv_ui_desc_default();
                LnvUi *ui2 = NULL;
                LnvGpuTextureDesc td = lnv_gpu_texture_desc_default();
                LnvGpuTexture rt = {0u};
                td.width = 64u;
                td.height = 64u;
                td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
                td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_SAMPLED;
                ud2.render2d = r2d;
                if (lnv_ui_create(env.ctx, &ud2, &ui2) == LNV_OK &&
                    lnv_gpu_texture_create(dev, &td, NULL, &rt) == LNV_OK) {
                    LnvNode ic = {0u};
                    LnvIconDesc bd = lnv_icon_desc_default();
                    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
                    LnvRender2DTarget tgt;
                    LnvCanvas *canvas = NULL;
                    bd.kind = LNV_ICON_BITMAP;
                    bd.rgba8_pixels = rgba;
                    bd.width = 4u;
                    bd.height = 4u;
                    LNV_CHECK_OK(lnv_ui_register_builtin_widgets(ui2, LNV_WIDGETS_BASIC));
                    LNV_CHECK_OK(lnv_ui_icon_register(ui2, "bmp.test", &bd));
                    LNV_CHECK_OK(lnv_node_create(ui2, LNV_WIDGET_ICON, &ic));
                    LNV_CHECK_OK(lnv_node_set_string(ui2, ic, LNV_PROP_ICON_NAME, "bmp.test"));
                    LNV_CHECK_OK(lnv_node_append(ui2, lnv_ui_root(ui2), ic));
                    fi.width = 64.0f;
                    fi.height = 64.0f;
                    fi.content_scale = 1.0f;
                    LNV_CHECK_OK(lnv_ui_begin_frame(ui2, &fi));
                    LNV_CHECK_OK(lnv_ui_update(ui2));
                    memset(&tgt, 0, sizeof(tgt));
                    tgt.size = (uint32_t)sizeof(tgt);
                    tgt.texture = rt;
                    tgt.content_scale = 1.0f;
                    tgt.load = LNV_GPU_LOAD_CLEAR;
                    tgt.clear_color = lnv_color8(0u, 0u, 0u, 255u);
                    if (lnv_gpu_begin_frame(dev, NULL) == LNV_OK) {
                        if (lnv_render2d_begin(r2d, &tgt, &canvas) == LNV_OK) {
                            LNV_CHECK_OK(lnv_ui_draw(ui2, canvas));
                            LNV_CHECK_OK(lnv_render2d_end(r2d, canvas, NULL));
                        }
                        LNV_CHECK_OK(lnv_gpu_end_frame(dev));
                    }
                    /* Simulate device loss -> next draw must lazily re-upload bitmap without error. */
                    (void)lnv_gpu_device_simulate_loss(dev);
                    LNV_CHECK_OK(lnv_gpu_device_recover(dev));
                    fi.time_ns = 16000000LL;
                    LNV_CHECK_OK(lnv_ui_begin_frame(ui2, &fi));
                    LNV_CHECK_OK(lnv_ui_update(ui2));
                    if (lnv_gpu_begin_frame(dev, NULL) == LNV_OK) {
                        if (lnv_render2d_begin(r2d, &tgt, &canvas) == LNV_OK) {
                            LNV_CHECK_OK(lnv_ui_draw(ui2, canvas));
                            LNV_CHECK_OK(lnv_render2d_end(r2d, canvas, NULL));
                        }
                        LNV_CHECK_OK(lnv_gpu_end_frame(dev));
                    }
                    lnv_gpu_texture_destroy(dev, rt);
                }
                lnv_ui_destroy(ui2);
                lnv_render2d_destroy(r2d);
            }
            lnv_gpu_device_destroy(dev);
        }
    }

    wb_env_destroy_(&env);
}

/* ---- Test 4: Keymap multi-chord, unbind, deferred reg, conflicts & scope precedence --------- */

static void test_wb_keymap_chords_scopes_conflicts(void)
{
    WbTestEnv_ env;
    LnvNode outer = {0u}, inner = {0u}, sibling = {0u};
    LnvCommandDesc d;
    LnvCommand c_save = {0u}, c_outer = {0u}, c_inner = {0u}, c_sib = {0u}, c_def = {0u};
    WbExecRec_ rec_save, rec_outer, rec_inner, rec_sib, rec_def;
    LnvKeyChord chords[4];
    LnvKeyChord eff[4];
    uint32_t cnt = 0u, ctot = 0u;
    LnvKeybindingOrigin orig = LNV_KEYBINDING_DEFAULT;
    LnvKeybindingConflict cf[8];
    LnvStrBuf json;

    LNV_CHECK(wb_env_init_(&env, false));
    memset(&rec_save, 0, sizeof(rec_save));
    memset(&rec_outer, 0, sizeof(rec_outer));
    memset(&rec_inner, 0, sizeof(rec_inner));
    memset(&rec_sib, 0, sizeof(rec_sib));
    memset(&rec_def, 0, sizeof(rec_def));

    LNV_CHECK_OK(lnv_node_create(env.ui, LNV_WIDGET_COLUMN, &outer));
    LNV_CHECK_OK(lnv_node_create(env.ui, LNV_WIDGET_BUTTON, &inner));
    LNV_CHECK_OK(lnv_node_create(env.ui, LNV_WIDGET_BUTTON, &sibling));
    LNV_CHECK_OK(lnv_node_set_bool(env.ui, outer, LNV_PROP_FOCUSABLE, true));
    LNV_CHECK_OK(lnv_node_set_bool(env.ui, inner, LNV_PROP_FOCUSABLE, true));
    LNV_CHECK_OK(lnv_node_set_bool(env.ui, sibling, LNV_PROP_FOCUSABLE, true));
    LNV_CHECK_OK(lnv_node_append(env.ui, lnv_ui_root(env.ui), outer));
    LNV_CHECK_OK(lnv_node_append(env.ui, outer, inner));
    LNV_CHECK_OK(lnv_node_append(env.ui, lnv_ui_root(env.ui), sibling));
    wb_pump_frame_(env.ui, 1000000LL);
    LNV_CHECK_OK(lnv_node_focus(env.ui, inner, LNV_FOCUS_PROGRAM));

    /* Set override for a command NOT YET registered; must persist across save_json and activate on create. */
    memset(chords, 0, sizeof(chords));
    chords[0].first.key = (LnvKey)'u';
    chords[0].first.mods = LNV_MOD_PRIMARY;
    LNV_CHECK_OK(lnv_ui_keymap_set_user(env.ui, "future.cmd", chords, 1u));
    lnv_strbuf_init(&json, lnv_context_allocator(env.ctx));
    LNV_CHECK_OK(lnv_ui_keymap_save_json(env.ui, &json));
    LNV_CHECK(strstr(json.data, "future.cmd") != NULL);
    lnv_strbuf_destroy(&json);

    d = lnv_command_desc_default();
    d.name = "future.cmd";
    d.execute = wb_rec_exec_;
    d.user = &rec_def;
    LNV_CHECK_OK(lnv_ui_command_create(env.ui, &d, &c_def));
    wb_push_key_(env.ui, (LnvKey)'u', LNV_MOD_PRIMARY, 0u, 2000000LL);
    wb_pump_frame_(env.ui, 2000000LL);
    LNV_CHECK_EQ_U64(rec_def.count, 1u);

    /* Explicit unbind (count == 0) suppresses default shortcut. */
    d = lnv_command_desc_default();
    d.name = "file.save";
    d.shortcut.key = (LnvKey)'s';
    d.shortcut.mods = LNV_MOD_PRIMARY;
    d.execute = wb_rec_exec_;
    d.user = &rec_save;
    LNV_CHECK_OK(lnv_ui_command_create(env.ui, &d, &c_save));
    LNV_CHECK_OK(lnv_ui_keymap_set_user(env.ui, "file.save", NULL, 0u));
    LNV_CHECK_OK(lnv_ui_keymap_get_effective(env.ui, "file.save", (LnvNode){0u}, eff, 4u, &cnt, &orig));
    LNV_CHECK_EQ_U64(cnt, 0u);
    LNV_CHECK_EQ_U64(orig, LNV_KEYBINDING_USER_UNBIND);
    wb_push_key_(env.ui, (LnvKey)'s', LNV_MOD_PRIMARY, 0u, 3000000LL);
    wb_pump_frame_(env.ui, 3000000LL);
    LNV_CHECK_EQ_U64(rec_save.count, 0u);

    /* Up to 4 chords allowed; 5 rejected. */
    memset(chords, 0, sizeof(chords));
    chords[0].first.key = (LnvKey)'1'; chords[0].first.mods = LNV_MOD_CTRL;
    chords[1].first.key = (LnvKey)'2'; chords[1].first.mods = LNV_MOD_CTRL;
    chords[2].first.key = (LnvKey)'3'; chords[2].first.mods = LNV_MOD_CTRL;
    chords[3].first.key = (LnvKey)'4'; chords[3].first.mods = LNV_MOD_CTRL;
    LNV_CHECK_OK(lnv_ui_keymap_set_user(env.ui, "file.save", chords, 4u));
    LNV_CHECK_EQ_INT(lnv_ui_keymap_set_user(env.ui, "file.save", chords, 5u), LNV_ERR_LIMIT_EXCEEDED);
    wb_push_key_(env.ui, (LnvKey)'4', LNV_MOD_CTRL, 0u, 4000000LL);
    wb_pump_frame_(env.ui, 4000000LL);
    LNV_CHECK_EQ_U64(rec_save.count, 1u);

    /* Scope priority: inner beats outer; sibling does NOT conflict with inner. */
    d = lnv_command_desc_default();
    d.name = "scope.outer"; d.scope = outer;
    d.shortcut.key = (LnvKey)'r'; d.shortcut.mods = LNV_MOD_CTRL;
    d.execute = wb_rec_exec_; d.user = &rec_outer;
    LNV_CHECK_OK(lnv_ui_command_create(env.ui, &d, &c_outer));

    d.name = "scope.inner"; d.scope = inner; d.user = &rec_inner;
    LNV_CHECK_OK(lnv_ui_command_create(env.ui, &d, &c_inner));

    d.name = "scope.sibling"; d.scope = sibling; d.user = &rec_sib;
    LNV_CHECK_OK(lnv_ui_command_create(env.ui, &d, &c_sib));

    wb_push_key_(env.ui, (LnvKey)'r', LNV_MOD_CTRL, 0u, 5000000LL);
    wb_pump_frame_(env.ui, 5000000LL);
    LNV_CHECK_EQ_U64(rec_inner.count, 1u);
    LNV_CHECK_EQ_U64(rec_outer.count, 0u);
    LNV_CHECK_EQ_U64(rec_sib.count, 0u);

    /* Conflict check: querying Ctrl+R in sibling reports ONLY sibling (not inner/outer!). */
    memset(chords, 0, sizeof(chords));
    chords[0].first.key = (LnvKey)'r'; chords[0].first.mods = LNV_MOD_CTRL;
    LNV_CHECK_OK(lnv_ui_keymap_find_conflicts(env.ui, chords[0], sibling, cf, 8u, &ctot));
    LNV_CHECK_EQ_U64(ctot, 1u);
    LNV_CHECK_EQ_U64(cf[0].kind, LNV_KEY_CONFLICT_EXACT);
    LNV_CHECK(strcmp(cf[0].command_name, "scope.sibling") == 0);

    /* Single-stroke vs two-chord prefix conflict in same scope. */
    chords[0].first.key = (LnvKey)'r'; chords[0].first.mods = LNV_MOD_CTRL;
    chords[0].second.key = (LnvKey)'x'; chords[0].second.mods = 0u;
    LNV_CHECK_OK(lnv_ui_keymap_find_conflicts(env.ui, chords[0], outer, cf, 8u, &ctot));
    LNV_CHECK(ctot >= 2u); /* outer + inner exact single vs prefix */
    LNV_CHECK_EQ_U64(cf[0].kind, LNV_KEY_CONFLICT_PREFIX);

    wb_env_destroy_(&env);
}

/* ---- Test 5: Two-chord state machine, TEXT_INPUT suppression, AltGr & IME ------------------- */

static void test_wb_keymap_two_chord_altgr_ime(void)
{
    WbTestEnv_ env;
    LnvNode sink_node = {0u};
    WbTextLog_ tlog;
    WbChordLog_ clog;
    WbExecRec_ rec_single, rec_chord;
    LnvCommandDesc d;
    LnvCommand c_single = {0u}, c_chord = {0u};
    LnvCommand c_altgr = {0u};
    WbExecRec_ rec_altgr;

    LNV_CHECK(wb_env_init_(&env, false));
    memset(&tlog, 0, sizeof(tlog));
    memset(&clog, 0, sizeof(clog));
    memset(&rec_single, 0, sizeof(rec_single));
    memset(&rec_chord, 0, sizeof(rec_chord));
    memset(&rec_altgr, 0, sizeof(rec_altgr));

    LNV_CHECK_OK(lnv_node_create(env.ui, LNV_WIDGET_BUTTON, &sink_node));
    LNV_CHECK_OK(lnv_node_set_bool(env.ui, sink_node, LNV_PROP_FOCUSABLE, true));
    LNV_CHECK_OK(lnv_node_append(env.ui, lnv_ui_root(env.ui), sink_node));
    LNV_CHECK_OK(lnv_node_on(env.ui, sink_node, LNV_UI_EVENT_TEXT_INPUT, 0u, wb_on_text_input_, &tlog, NULL));
    LNV_CHECK_OK(lnv_node_on(env.ui, lnv_ui_root(env.ui), LNV_UI_EVENT_KEY_CHORD_PENDING, 0u,
                             wb_on_chord_pending_, &clog, NULL));
    LNV_CHECK_OK(lnv_node_on(env.ui, lnv_ui_root(env.ui), LNV_UI_EVENT_KEY_CHORD_CANCELLED, 0u,
                             wb_on_chord_cancelled_, &clog, NULL));
    wb_pump_frame_(env.ui, 1000000LL);
    wb_focus_window_(env.ui, true, 1000000LL);
    LNV_CHECK_OK(lnv_node_focus(env.ui, sink_node, LNV_FOCUS_PROGRAM));
    LNV_CHECK_OK(lnv_ui_keymap_set_chord_timeout_ms(env.ui, 300u));

    /* Same-scope coexistence: Ctrl+K (single) and Ctrl+K, C (two-chord) -> Ctrl+K enters PENDING. */
    d = lnv_command_desc_default();
    d.name = "single.k";
    d.shortcut.key = (LnvKey)'k'; d.shortcut.mods = LNV_MOD_CTRL;
    d.execute = wb_rec_exec_; d.user = &rec_single;
    LNV_CHECK_OK(lnv_ui_command_create(env.ui, &d, &c_single));

    d.name = "chord.kc";
    d.shortcut_second.key = (LnvKey)'c'; d.shortcut_second.mods = 0u;
    d.user = &rec_chord;
    LNV_CHECK_OK(lnv_ui_command_create(env.ui, &d, &c_chord));

    /* 1. Match Ctrl+K, C with trailing TEXT_INPUT "c" -> command runs, "c" suppressed! */
    wb_push_key_(env.ui, (LnvKey)'k', LNV_MOD_CTRL, 0u, 10 * LNV_NS_PER_MS);
    wb_push_key_(env.ui, (LnvKey)'c', 0u, 0u, 20 * LNV_NS_PER_MS);
    wb_push_text_(env.ui, "c", 21 * LNV_NS_PER_MS);
    wb_pump_frame_(env.ui, 25 * LNV_NS_PER_MS);
    LNV_CHECK_EQ_U64(clog.pending_cnt, 1u);
    LNV_CHECK_EQ_U64(rec_single.count, 0u);
    LNV_CHECK_EQ_U64(rec_chord.count, 1u);
    LNV_CHECK_EQ_U64(tlog.count, 0u);

    /* 2. Mismatch Ctrl+K, Z with trailing TEXT_INPUT "z" -> cancelled(MISMATCH), "z" suppressed! */
    wb_push_key_(env.ui, (LnvKey)'k', LNV_MOD_CTRL, 0u, 50 * LNV_NS_PER_MS);
    wb_push_key_(env.ui, (LnvKey)'z', 0u, 0u, 60 * LNV_NS_PER_MS);
    wb_push_text_(env.ui, "z", 61 * LNV_NS_PER_MS);
    wb_pump_frame_(env.ui, 65 * LNV_NS_PER_MS);
    LNV_CHECK_EQ_U64(clog.last_reason, LNV_KEY_CHORD_CANCEL_MISMATCH);
    LNV_CHECK_EQ_U64(tlog.count, 0u);

    /* 3. Next normal key text is NOT suppressed. */
    wb_push_key_(env.ui, (LnvKey)'a', 0u, 0u, 70 * LNV_NS_PER_MS);
    wb_push_text_(env.ui, "a", 71 * LNV_NS_PER_MS);
    wb_pump_frame_(env.ui, 75 * LNV_NS_PER_MS);
    LNV_CHECK_EQ_U64(tlog.count, 1u);
    LNV_CHECK(strcmp(tlog.buf, "a") == 0);

    /* 4. Escape cancels pending chord. */
    wb_push_key_(env.ui, (LnvKey)'k', LNV_MOD_CTRL, 0u, 80 * LNV_NS_PER_MS);
    wb_push_key_(env.ui, LNV_KEY_ESCAPE, 0u, 0u, 85 * LNV_NS_PER_MS);
    wb_pump_frame_(env.ui, 90 * LNV_NS_PER_MS);
    LNV_CHECK_EQ_U64(clog.last_reason, LNV_KEY_CHORD_CANCEL_ESCAPE);

    /* 5. Timeout cancels pending chord after 300ms. */
    wb_push_key_(env.ui, (LnvKey)'k', LNV_MOD_CTRL, 0u, 100 * LNV_NS_PER_MS);
    wb_pump_frame_(env.ui, 150 * LNV_NS_PER_MS);
    LNV_CHECK_EQ_U64(clog.last_reason, LNV_KEY_CHORD_CANCEL_ESCAPE); /* still pending */
    wb_pump_frame_(env.ui, 450 * LNV_NS_PER_MS);
    LNV_CHECK_EQ_U64(clog.last_reason, LNV_KEY_CHORD_CANCEL_TIMEOUT);

    /* 6. Window focus loss cancels pending chord. */
    wb_push_key_(env.ui, (LnvKey)'k', LNV_MOD_CTRL, 0u, 500 * LNV_NS_PER_MS);
    wb_focus_window_(env.ui, false, 510 * LNV_NS_PER_MS);
    wb_pump_frame_(env.ui, 520 * LNV_NS_PER_MS);
    LNV_CHECK_EQ_U64(clog.last_reason, LNV_KEY_CHORD_CANCEL_FOCUS);
    wb_focus_window_(env.ui, true, 530 * LNV_NS_PER_MS);

    /* 7. IME composition suppresses shortcuts and cancels pending chord. */
    wb_push_key_(env.ui, (LnvKey)'k', LNV_MOD_CTRL, 0u, 540 * LNV_NS_PER_MS);
    wb_push_editing_(env.ui, "ni", 545 * LNV_NS_PER_MS);
    wb_push_key_(env.ui, (LnvKey)'c', 0u, 0u, 550 * LNV_NS_PER_MS);
    wb_push_editing_(env.ui, "", 555 * LNV_NS_PER_MS);
    wb_pump_frame_(env.ui, 560 * LNV_NS_PER_MS);
    LNV_CHECK_EQ_U64(clog.last_reason, LNV_KEY_CHORD_CANCEL_IME);
    LNV_CHECK_EQ_U64(rec_chord.count, 1u);

    /* 8. Polish (AltGr+A -> 'ą') and German (AltGr+Q -> '@') Ctrl+Alt shortcuts suppressed! */
    d = lnv_command_desc_default();
    d.name = "altgr.a";
    d.shortcut.key = (LnvKey)'a'; d.shortcut.mods = LNV_MOD_CTRL | LNV_MOD_ALT;
    d.execute = wb_rec_exec_; d.user = &rec_altgr;
    LNV_CHECK_OK(lnv_ui_command_create(env.ui, &d, &c_altgr));

    wb_push_key_(env.ui, (LnvKey)'a', LNV_MOD_CTRL | LNV_MOD_ALT, 0u, 600 * LNV_NS_PER_MS);
    wb_push_text_(env.ui, "\xC4\x85", 601 * LNV_NS_PER_MS); /* 'ą' */
    wb_push_key_(env.ui, (LnvKey)'a', LNV_MOD_CTRL | LNV_MOD_ALT, 0u, 610 * LNV_NS_PER_MS);
    wb_push_text_(env.ui, "@", 611 * LNV_NS_PER_MS); /* German AltGr text-producing event */
    wb_pump_frame_(env.ui, 620 * LNV_NS_PER_MS);
    LNV_CHECK_EQ_U64(rec_altgr.count, 0u);
    LNV_CHECK_EQ_U64(tlog.count, 3u);

    /* Real Ctrl+Alt+A WITHOUT trailing TEXT_INPUT must still execute! */
    wb_push_key_(env.ui, (LnvKey)'a', LNV_MOD_CTRL | LNV_MOD_ALT, 0u, 630 * LNV_NS_PER_MS);
    wb_pump_frame_(env.ui, 640 * LNV_NS_PER_MS);
    LNV_CHECK_EQ_U64(rec_altgr.count, 1u);

    wb_env_destroy_(&env);
}

/* ---- Test 6: JSON round-trip, atomic rollback & 4,096-command O(1) index -------------------- */

static void test_wb_keymap_json_and_scale(void)
{
    WbTestEnv_ env;
    LnvKeyChord ch[2];
    LnvKeyChord eff[4];
    uint32_t cnt = 0u, i;
    LnvKeybindingOrigin orig = LNV_KEYBINDING_DEFAULT;
    LnvStrBuf sb1, sb2;
    LnvCommand cmds[128];
    uint32_t exec_cnt = 0u;
    int64_t t0, t1;
    char name_buf[32];

    LNV_CHECK(wb_env_init_(&env, false));
    memset(ch, 0, sizeof(ch));
    ch[0].first.key = (LnvKey)'y'; ch[0].first.mods = LNV_MOD_PRIMARY;
    ch[1].first.key = (LnvKey)'z'; ch[1].first.mods = LNV_MOD_PRIMARY | LNV_MOD_SHIFT;
    LNV_CHECK_OK(lnv_ui_keymap_set_user(env.ui, "edit.redo", ch, 2u));
    LNV_CHECK_OK(lnv_ui_keymap_set_user(env.ui, "file.save", NULL, 0u));

    lnv_strbuf_init(&sb1, lnv_context_allocator(env.ctx));
    lnv_strbuf_init(&sb2, lnv_context_allocator(env.ctx));
    LNV_CHECK_OK(lnv_ui_keymap_save_json(env.ui, &sb1));
    LNV_CHECK_OK(lnv_ui_keymap_load_json(env.ui, sb1.data, sb1.len));
    LNV_CHECK_OK(lnv_ui_keymap_save_json(env.ui, &sb2));
    LNV_CHECK_EQ_U64(sb1.len, sb2.len);
    LNV_CHECK(memcmp(sb1.data, sb2.data, sb1.len) == 0);

    /* Malformed / unsupported version / duplicate command / duplicate keys must rollback atomically. */
    {
        static const char *const k_bad[] = {
            "{\"version\":2,\"bindings\":[]}",
            "{\"version\":1,\"bindings\":[{\"command\":\"a\",\"keys\":[\"Ctrl+A\"]},{\"command\":\"a\",\"keys\":[\"Ctrl+B\"]}]}",
            "{\"version\":1,\"bindings\":[{\"command\":\"a\",\"command\":\"b\",\"keys\":[]}]}",
            "{\"version\":1,\"bindings\":[{\"command\":\"a\",\"keys\":[\"Bogus+Key\"]}]}",
            "{\"version\":1,\"bindings\":[{\"command\":\"a\",\"keys\":[\"Ctrl+A, Ctrl+B, Ctrl+C\"]}]}",
            ""
        };
        for (i = 0u; i < (uint32_t)(sizeof(k_bad) / sizeof(k_bad[0])); ++i) {
            LNV_CHECK(lnv_ui_keymap_load_json(env.ui, k_bad[i], strlen(k_bad[i])) != LNV_OK);
            LNV_CHECK_OK(lnv_ui_keymap_get_effective(env.ui, "edit.redo", (LnvNode){0u}, eff, 4u, &cnt, &orig));
            LNV_CHECK_EQ_U64(cnt, 2u);
            LNV_CHECK_EQ_U64(orig, LNV_KEYBINDING_USER_OVERRIDE);
        }
    }
    lnv_strbuf_destroy(&sb2);
    lnv_strbuf_destroy(&sb1);

    /* 4,096 commands scale + O(1) index lookup sanity. */
    for (i = 0u; i < LNV_UI_MAX_COMMANDS; ++i) {
        LnvCommandDesc d = lnv_command_desc_default();
        LnvCommand h = {0u};
        (void)snprintf(name_buf, sizeof(name_buf), "bench.cmd.%u", (unsigned)i);
        d.name = name_buf;
        d.execute = wb_noop_exec_;
        d.user = &exec_cnt;
        if (i < 12u) {
            d.shortcut.key = LNV_KEY_FROM_SCANCODE(LNV_SCANCODE_F1 + i);
            d.shortcut.mods = LNV_MOD_CTRL | LNV_MOD_ALT;
        }
        LNV_CHECK_OK(lnv_ui_command_create(env.ui, &d, &h));
        if (i < 128u) cmds[i] = h;
    }
    LNV_CHECK_EQ_U64(lnv_ui_command_count(env.ui), LNV_UI_MAX_COMMANDS);
    {
        LnvCommandDesc d = lnv_command_desc_default();
        LnvCommand extra = {0u};
        d.name = "bench.overflow";
        d.execute = wb_noop_exec_;
        LNV_CHECK_EQ_INT(lnv_ui_command_create(env.ui, &d, &extra), LNV_ERR_LIMIT_EXCEEDED);
    }
    t0 = lnv_time_now_ns();
    for (i = 0u; i < 500u; ++i) {
        wb_push_key_(env.ui, LNV_KEY_FROM_SCANCODE(LNV_SCANCODE_F1 + (i % 12u)),
                     LNV_MOD_CTRL | LNV_MOD_ALT, 0u, (int64_t)(i + 1u) * 1000LL);
        wb_pump_frame_(env.ui, (int64_t)(i + 1u) * 1000LL);
    }
    t1 = lnv_time_now_ns();
    LNV_CHECK_EQ_U64(exec_cnt, 500u);
    printf("[wb-km] 4096 cmds, 500 key dispatches: %.2f ms\n", (double)(t1 - t0) / 1e6);
    (void)cmds;

    wb_env_destroy_(&env);
}

LNV_TEST_SUITE(ui_workbench_p1) = {
    {"ui.workbench.commands_and_radio", test_wb_commands_and_radio},
    {"ui.workbench.command_listeners_reentrant", test_wb_command_listeners_reentrant},
    {"ui.workbench.custom_icons", test_wb_custom_icons},
    {"ui.workbench.keymap_chords_scopes_conflicts", test_wb_keymap_chords_scopes_conflicts},
    {"ui.workbench.keymap_two_chord_altgr_ime", test_wb_keymap_two_chord_altgr_ime},
    {"ui.workbench.keymap_json_and_scale", test_wb_keymap_json_and_scale},
};
LNV_TEST_SUITE_COUNT(ui_workbench_p1);
