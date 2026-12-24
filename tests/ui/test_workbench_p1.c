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
#include "ui_internal.h"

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

/* What is refused and why; nothing of it may change the bindings (T5-PAR-03). */
static void test_wb_keymap_json_refused(void)
{
    static const struct { const char *json; LnvResult result; } cases[] = {
        {"{\"version\":1.0,\"bindings\":[]}", LNV_ERR_INVALID_DATA},
        {"{\"version\":\"1\",\"bindings\":[]}", LNV_ERR_INVALID_DATA},
        {"{\"version\":1}", LNV_ERR_INVALID_DATA},
        {"{\"version\":1,\"bindings\":{}}", LNV_ERR_INVALID_DATA},
        {"{\"version\":1,\"bindings\":[],\"x\":0}", LNV_ERR_INVALID_DATA},
        {"{\"version\":1,\"bindings\":[1]}", LNV_ERR_INVALID_DATA},
        {"{\"version\":1,\"bindings\":[{\"command\":\"a\"}]}", LNV_ERR_INVALID_DATA},
        {"{\"version\":1,\"bindings\":[{\"command\":\"a\",\"keys\":\"Ctrl+A\"}]}", LNV_ERR_INVALID_DATA},
        {"{\"version\":1,\"bindings\":[{\"command\":1,\"keys\":[]}]}", LNV_ERR_INVALID_DATA},
        {"{\"version\":1,\"bindings\":[{\"command\":\"a\",\"keys\":[\"\"]}]}", LNV_ERR_INVALID_DATA},
        {"[]", LNV_ERR_INVALID_DATA},
        {"{\"version\":1,\"bindings\":[],}", LNV_ERR_PARSE},
        {"{\"version\":1,\"bindings\":[[[[[[[[]]]]]]]]}", LNV_ERR_LIMIT_EXCEEDED},
        {"{\"version\":1e999,\"bindings\":[]}", LNV_ERR_LIMIT_EXCEEDED},
        {"{\n  \"version\": 1,\n  \"bindings\" []\n}", LNV_ERR_PARSE},
    };
    static const char with_bom[] = "\xEF\xBB\xBF{\"version\":1,\"bindings\":[{\"command\":\"b\",\"keys\":[\"Ctrl+B\"]}]}";
    WbTestEnv_ env;
    LnvStrBuf before, after;
    LnvKeyChord ch;
    uint32_t i;
    LNV_CHECK(wb_env_init_(&env, false));
    lnv_strbuf_init(&before, lnv_context_allocator(env.ctx));
    lnv_strbuf_init(&after, lnv_context_allocator(env.ctx));
    memset(&ch, 0, sizeof(ch));
    ch.first.key = (LnvKey)'y';
    ch.first.mods = LNV_MOD_CTRL;
    LNV_CHECK_OK(lnv_ui_keymap_set_user(env.ui, "edit.redo", &ch, 1u));
    LNV_CHECK_OK(lnv_ui_keymap_save_json(env.ui, &before));
    for (i = 0u; i <= LNV_ARRAY_COUNT(cases); ++i) {
        if (i < LNV_ARRAY_COUNT(cases)) {
            LNV_CHECK_EQ_INT(lnv_ui_keymap_load_json(env.ui, cases[i].json, strlen(cases[i].json)), cases[i].result);
        } else {   /* one binding too many */
            LnvStrBuf many;
            uint32_t k;
            lnv_strbuf_init(&many, lnv_context_allocator(env.ctx));
            (void)lnv_strbuf_append_cstr(&many, "{\"version\":1,\"bindings\":[");
            for (k = 0u; k <= LNV_KEYMAP_MAX_BINDINGS; ++k) {
                (void)lnv_strbuf_appendf(&many, "%s{\"command\":\"c%u\",\"keys\":[]}", k == 0u ? "" : ",", (unsigned)k);
            }
            LNV_CHECK_OK(lnv_strbuf_append_cstr(&many, "]}"));
            LNV_CHECK_EQ_INT(lnv_ui_keymap_load_json(env.ui, many.data, many.len), LNV_ERR_LIMIT_EXCEEDED);
            lnv_strbuf_destroy(&many);
        }
        lnv_strbuf_clear(&after);
        LNV_CHECK_OK(lnv_ui_keymap_save_json(env.ui, &after));
        LNV_CHECK(strcmp(lnv_strbuf_cstr(&before), lnv_strbuf_cstr(&after)) == 0);
        if (i + 1u == LNV_ARRAY_COUNT(cases)) LNV_CHECK(strstr(lnv_context_last_error(env.ctx), "line 3, column 14") != NULL);
    }
    LNV_CHECK_OK(lnv_ui_keymap_load_json(env.ui, with_bom, sizeof(with_bom) - 1u));
    lnv_strbuf_destroy(&after);
    lnv_strbuf_destroy(&before);
    wb_env_destroy_(&env);
}

/* ---- Round 073 regressions: Blockers #2-#10, Non-blockers #1-#4 & missed mutations ---------- */

static void wb_push_key_rep_(LnvUi *ui, LnvKey key, LnvKeyMods mods, uint32_t scancode,
                             bool repeat, int64_t ts_ns)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_KEY_DOWN;
    ev.timestamp_ns = ts_ns;
    ev.u.key.key = key;
    ev.u.key.mods = mods;
    ev.u.key.scancode = scancode;
    ev.u.key.repeat = repeat;
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
}

static void wb_push_key_up_(LnvUi *ui, LnvKey key, LnvKeyMods mods, uint32_t scancode, int64_t ts_ns)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_KEY_UP;
    ev.timestamp_ns = ts_ns;
    ev.u.key.key = key;
    ev.u.key.mods = mods;
    ev.u.key.scancode = scancode;
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
}

static void test_wb_r73_ime_abandon(void)
{
    WbTestEnv_ env;
    LnvNode tf = {0u}, btn = {0u};
    LnvCommandDesc d;
    LnvCommand c_save = {0u};
    WbExecRec_ rec;
    int64_t ts = 10 * LNV_NS_PER_MS;
    int k;

    LNV_CHECK(wb_env_init_(&env, false));
    wb_focus_window_(env.ui, true, ts);
    wb_pump_frame_(env.ui, ts);

    memset(&rec, 0, sizeof(rec));
    d = lnv_command_desc_default();
    d.name = "file.save";
    d.shortcut.key = (LnvKey)'s';
    d.shortcut.mods = LNV_MOD_CTRL;
    d.execute = wb_rec_exec_;
    d.user = &rec;
    LNV_CHECK_OK(lnv_ui_command_create(env.ui, &d, &c_save));

    LNV_CHECK_OK(lnv_node_create(env.ui, LNV_WIDGET_BUTTON, &btn));
    LNV_CHECK_OK(lnv_node_append(env.ui, lnv_ui_root(env.ui), btn));

    /* Case A: composing in TextField, move focus to button (stale empty TEXT_EDITING dropped). */
    LNV_CHECK_OK(lnv_node_create(env.ui, LNV_WIDGET_TEXT_FIELD, &tf));
    LNV_CHECK_OK(lnv_node_append(env.ui, lnv_ui_root(env.ui), tf));
    LNV_CHECK_OK(lnv_node_focus(env.ui, tf, LNV_FOCUS_PROGRAM));
    ts += 10 * LNV_NS_PER_MS;
    wb_pump_frame_(env.ui, ts);
    {
        LnvEvent ed;
        memset(&ed, 0, sizeof(ed));
        ed.type = LNV_EVENT_TEXT_EDITING;
        ed.timestamp_ns = ts;
        ed.u.editing.text = "ni";
        LNV_CHECK_OK(lnv_ui_push_native_event_viewport_for_app_(env.ui, LNV_VIEWPORT_MAIN, &ed));
    }
    ts += 10 * LNV_NS_PER_MS;
    wb_pump_frame_(env.ui, ts);
    LNV_CHECK_OK(lnv_node_focus(env.ui, btn, LNV_FOCUS_PROGRAM));
    for (k = 0; k < 3; ++k) {
        ts += 10 * LNV_NS_PER_MS;
        wb_push_key_(env.ui, (LnvKey)'s', LNV_MOD_CTRL, 0u, ts);
        wb_pump_frame_(env.ui, ts);
    }
    LNV_CHECK_EQ_U64(rec.count, 3u);

    /* Case B: destroy TextField while composing. */
    rec.count = 0u;
    LNV_CHECK_OK(lnv_node_focus(env.ui, tf, LNV_FOCUS_PROGRAM));
    ts += 10 * LNV_NS_PER_MS;
    wb_pump_frame_(env.ui, ts);
    {
        LnvEvent ed;
        memset(&ed, 0, sizeof(ed));
        ed.type = LNV_EVENT_TEXT_EDITING;
        ed.timestamp_ns = ts;
        ed.u.editing.text = "hao";
        LNV_CHECK_OK(lnv_ui_push_native_event_viewport_for_app_(env.ui, LNV_VIEWPORT_MAIN, &ed));
    }
    ts += 10 * LNV_NS_PER_MS;
    wb_pump_frame_(env.ui, ts);
    lnv_node_destroy(env.ui, tf);
    for (k = 0; k < 3; ++k) {
        ts += 10 * LNV_NS_PER_MS;
        wb_push_key_(env.ui, (LnvKey)'s', LNV_MOD_CTRL, 0u, ts);
        wb_pump_frame_(env.ui, ts);
    }
    LNV_CHECK_EQ_U64(rec.count, 3u);

    wb_env_destroy_(&env);
}

static bool wb_read_px_(LnvGpuDevice *dev, LnvGpuTexture rt, LnvGpuBuffer rb, uint32_t pitch,
                        uint32_t x, uint32_t y, uint8_t out_rgba[4])
{
    LnvGpuCommandBuffer *cmd = NULL;
    LnvGpuTextureRegion reg;
    uint8_t row[256];
    memset(&reg, 0, sizeof(reg));
    reg.width = 64u;
    reg.height = 64u;
    if (lnv_gpu_begin_frame(dev, NULL) != LNV_OK) return false;
    if (lnv_gpu_acquire_command_buffer(dev, &cmd) != LNV_OK) { (void)lnv_gpu_end_frame(dev); return false; }
    lnv_gpu_cmd_copy_texture_to_buffer(cmd, rt, &reg, rb, 0u, pitch);
    if (lnv_gpu_submit(dev, cmd) != LNV_OK) { (void)lnv_gpu_end_frame(dev); return false; }
    if (lnv_gpu_end_frame(dev) != LNV_OK) return false;
    if (lnv_gpu_wait_idle(dev) != LNV_OK) return false;
    if (lnv_gpu_buffer_read(dev, rb, (uint64_t)y * pitch, row, sizeof(row)) != LNV_OK) return false;
    memcpy(out_rgba, row + x * 4u, 4u);
    return true;
}

static void wb_draw_one_frame_(LnvGpuDevice *dev, LnvRender2D *r2d, LnvUi *ui,
                               LnvGpuTexture rt, int64_t time_ns)
{
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    LnvRender2DTarget tgt;
    LnvCanvas *canvas = NULL;
    fi.time_ns = time_ns;
    fi.width = 64.0f;
    fi.height = 64.0f;
    fi.content_scale = 1.0f;
    LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(ui));
    memset(&tgt, 0, sizeof(tgt));
    tgt.size = (uint32_t)sizeof(tgt);
    tgt.texture = rt;
    tgt.content_scale = 1.0f;
    tgt.load = LNV_GPU_LOAD_CLEAR;
    tgt.clear_color = lnv_color8(0u, 0u, 0u, 255u);
    LNV_CHECK_OK(lnv_gpu_begin_frame(dev, NULL));
    LNV_CHECK_OK(lnv_render2d_begin(r2d, &tgt, &canvas));
    LNV_CHECK_OK(lnv_ui_draw(ui, canvas));
    LNV_CHECK_OK(lnv_render2d_end(r2d, canvas, NULL));
    LNV_CHECK_OK(lnv_gpu_end_frame(dev));
}

static void test_wb_r73_icon_pixels(void)
{
    WbTestEnv_ env;
    LnvGpuDeviceDesc gdd = lnv_gpu_device_desc_default();
    LnvGpuDevice *dev = NULL;
    LnvRender2DDesc rdesc = lnv_render2d_desc_default();
    LnvRender2D *r2d = NULL;
    LnvUiDesc ud2;
    LnvUi *ui2 = NULL;
    LnvGpuTextureDesc td = lnv_gpu_texture_desc_default();
    LnvGpuTexture rt = {0u};
    LnvGpuBufferDesc bd_rb = lnv_gpu_buffer_desc_default();
    LnvGpuBuffer rb = {0u};
    uint8_t red_px[4 * 4 * 4], blue_px[4 * 4 * 4], white_px[4 * 4 * 4], px[4];
    uint32_t i;
    LnvNode ic = {0u};
    LnvIconDesc id;

    LNV_CHECK(wb_env_init_(&env, false));
    for (i = 0u; i < 16u; ++i) {
        red_px[i * 4u + 0u] = 255u; red_px[i * 4u + 1u] = 0u;   red_px[i * 4u + 2u] = 0u;   red_px[i * 4u + 3u] = 255u;
        blue_px[i * 4u + 0u] = 0u;  blue_px[i * 4u + 1u] = 0u;  blue_px[i * 4u + 2u] = 255u; blue_px[i * 4u + 3u] = 255u;
        white_px[i * 4u + 0u] = 255u; white_px[i * 4u + 1u] = 255u; white_px[i * 4u + 2u] = 255u; white_px[i * 4u + 3u] = 255u;
    }

    /* Limit test: 1,024 custom icons allowed, 1,025th rejected. */
    {
        char nm[32];
        id = lnv_icon_desc_default();
        id.kind = LNV_ICON_BITMAP;
        id.rgba8_pixels = red_px;
        id.width = 4u;
        id.height = 4u;
        for (i = 0u; i < LNV_UI_MAX_CUSTOM_ICONS; ++i) {
            (void)snprintf(nm, sizeof(nm), "lim.%u", (unsigned)i);
            LNV_CHECK_OK(lnv_ui_icon_register(env.ui, nm, &id));
        }
        LNV_CHECK_EQ_INT(lnv_ui_icon_register(env.ui, "lim.over", &id), LNV_ERR_LIMIT_EXCEEDED);
        LNV_CHECK_OK(lnv_ui_icon_unregister(env.ui, "lim.0"));
        LNV_CHECK(!lnv_ui_icon_exists(env.ui, "lim.0"));
    }

#if defined(__APPLE__)
    gdd.flags = 0u;
#else
    gdd.flags = LNV_GPU_DEVICE_SOFTWARE;
#endif
    if (lnv_gpu_device_create(env.ctx, &gdd, &dev) != LNV_OK || dev == NULL) {
        wb_env_destroy_(&env);
        return;
    }
    LNV_CHECK_OK(lnv_render2d_create(dev, &rdesc, &r2d));
    ud2 = lnv_ui_desc_default();
    ud2.render2d = r2d;
    LNV_CHECK_OK(lnv_ui_create(env.ctx, &ud2, &ui2));
    LNV_CHECK_OK(lnv_ui_register_builtin_widgets(ui2, LNV_WIDGETS_BASIC));
    td.width = 64u; td.height = 64u;
    td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_SAMPLED | LNV_GPU_TEXTURE_COPY_SRC;
    LNV_CHECK_OK(lnv_gpu_texture_create(dev, &td, NULL, &rt));
    bd_rb.byte_size = 256u * 64u;
    bd_rb.usage = LNV_GPU_BUFFER_COPY_DST;
    bd_rb.memory = LNV_GPU_MEMORY_READBACK;
    LNV_CHECK_OK(lnv_gpu_buffer_create(dev, &bd_rb, NULL, &rb));

    LNV_CHECK_OK(lnv_node_create(ui2, LNV_WIDGET_ICON, &ic));
    LNV_CHECK_OK(lnv_node_set_float(ui2, ic, LNV_PROP_ICON_SIZE, 64.0f));
    LNV_CHECK_OK(lnv_node_set_string(ui2, ic, LNV_PROP_ICON_NAME, "px.icon"));
    LNV_CHECK_OK(lnv_node_append(ui2, lnv_ui_root(ui2), ic));

    /* 1. Red bitmap: FIRST FRAME ONLY must draw red! */
    id = lnv_icon_desc_default();
    id.kind = LNV_ICON_BITMAP;
    id.rgba8_pixels = red_px;
    id.width = 4u;
    id.height = 4u;
    LNV_CHECK_OK(lnv_ui_icon_register(ui2, "px.icon", &id));
    wb_draw_one_frame_(dev, r2d, ui2, rt, 0LL);
    LNV_CHECK(wb_read_px_(dev, rt, rb, 256u, 32u, 32u, px));
    LNV_CHECK(px[0] > 200u && px[1] < 40u && px[2] < 40u);

    /* 2. Replace with blue bitmap: FIRST FRAME ONLY must draw blue! */
    id.rgba8_pixels = blue_px;
    LNV_CHECK_OK(lnv_ui_icon_register(ui2, "px.icon", &id));
    wb_draw_one_frame_(dev, r2d, ui2, rt, 16 * LNV_NS_PER_MS);
    LNV_CHECK(wb_read_px_(dev, rt, rb, 256u, 32u, 32u, px));
    LNV_CHECK(px[2] > 200u && px[0] < 40u && px[1] < 40u);

    /* 3. Device loss + recover: FIRST FRAME ONLY must draw blue! */
    LNV_CHECK_OK(lnv_gpu_device_simulate_loss(dev));
    LNV_CHECK_OK(lnv_gpu_device_recover(dev));
    wb_draw_one_frame_(dev, r2d, ui2, rt, 32 * LNV_NS_PER_MS);
    LNV_CHECK(wb_read_px_(dev, rt, rb, 256u, 32u, 32u, px));
    LNV_CHECK(px[2] > 200u && px[0] < 40u && px[1] < 40u);

    /* 4. Tintable vs non-tintable bitmap check. */
    id.rgba8_pixels = white_px;
    id.flags = LNV_ICON_FLAG_TINTABLE;
    LNV_CHECK_OK(lnv_ui_icon_register(ui2, "px.icon", &id));
    LNV_CHECK_OK(lnv_node_set_color(ui2, ic, LNV_PROP_FOREGROUND, lnv_color8(0u, 255u, 0u, 255u)));
    wb_draw_one_frame_(dev, r2d, ui2, rt, 48 * LNV_NS_PER_MS);
    LNV_CHECK(wb_read_px_(dev, rt, rb, 256u, 32u, 32u, px));
    LNV_CHECK(px[1] > 200u && px[0] < 40u && px[2] < 40u);

    id.rgba8_pixels = red_px;
    id.flags = 0u;
    LNV_CHECK_OK(lnv_ui_icon_register(ui2, "px.icon", &id));
    wb_draw_one_frame_(dev, r2d, ui2, rt, 64 * LNV_NS_PER_MS);
    LNV_CHECK(wb_read_px_(dev, rt, rb, 256u, 32u, 32u, px));
    LNV_CHECK(px[0] > 200u && px[1] < 40u && px[2] < 40u);

    /* 5. Vector icon pixel draw check. */
    {
        LnvPathVerb verbs[5] = {LNV_PATH_MOVE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO, LNV_PATH_CLOSE};
        LnvVec2 pts[4] = {{0.0f, 0.0f}, {16.0f, 0.0f}, {16.0f, 16.0f}, {0.0f, 16.0f}};
        LnvPathData pd;
        pd.verbs = verbs; pd.verb_count = 5u; pd.points = pts; pd.point_count = 4u;
        id = lnv_icon_desc_default();
        id.kind = LNV_ICON_VECTOR;
        id.path = &pd;
        id.viewbox_width = 16.0f;
        id.viewbox_height = 16.0f;
        LNV_CHECK_OK(lnv_ui_icon_register(ui2, "px.icon", &id));
        LNV_CHECK_OK(lnv_node_set_color(ui2, ic, LNV_PROP_FOREGROUND, lnv_color8(0u, 220u, 255u, 255u)));
        wb_draw_one_frame_(dev, r2d, ui2, rt, 80 * LNV_NS_PER_MS);
        LNV_CHECK(wb_read_px_(dev, rt, rb, 256u, 32u, 32u, px));
        LNV_CHECK(px[1] > 180u && px[2] > 200u && px[0] < 40u);
    }

    lnv_gpu_buffer_destroy(dev, rb);
    lnv_gpu_texture_destroy(dev, rt);
    lnv_ui_destroy(ui2);
    lnv_render2d_destroy(r2d);
    lnv_gpu_device_destroy(dev);
    wb_env_destroy_(&env);
}

static void test_wb_r73_keymap_roundtrip_and_nul(void)
{
    WbTestEnv_ env;
    LnvKeyChord ch[4];
    LnvKeyChord eff[4];
    uint32_t cnt = 0u, i;
    LnvKeybindingOrigin orig = LNV_KEYBINDING_DEFAULT;
    LnvStrBuf sb;
    static const LnvKey k_named[] = {
        LNV_KEY_RETURN, LNV_KEY_ESCAPE, LNV_KEY_BACKSPACE, LNV_KEY_TAB, LNV_KEY_SPACE, LNV_KEY_DELETE,
        LNV_KEY_INSERT, LNV_KEY_HOME, LNV_KEY_END, LNV_KEY_PAGEUP, LNV_KEY_PAGEDOWN,
        LNV_KEY_RIGHT, LNV_KEY_LEFT, LNV_KEY_DOWN, LNV_KEY_UP,
        LNV_KEY_FROM_SCANCODE(LNV_SCANCODE_F1), LNV_KEY_FROM_SCANCODE(LNV_SCANCODE_F12),
        LNV_KEY_FROM_SCANCODE(104u), /* F13 */
        LNV_KEY_FROM_SCANCODE(88u),  /* KP_ENTER */
        (LnvKey)0x00F6u,             /* non-ASCII Ö/ö */
    };

    LNV_CHECK(wb_env_init_(&env, false));
    lnv_strbuf_init(&sb, lnv_context_allocator(env.ctx));

    /* Comma single & two-chord round-trip. */
    memset(ch, 0, sizeof(ch));
    ch[0].first.key = (LnvKey)','; ch[0].first.mods = LNV_MOD_PRIMARY;
    ch[1].first.key = (LnvKey)'k'; ch[1].first.mods = LNV_MOD_PRIMARY;
    ch[1].second.key = (LnvKey)','; ch[1].second.mods = 0u;
    LNV_CHECK_OK(lnv_ui_keymap_set_user(env.ui, "app.settings", ch, 2u));
    LNV_CHECK_OK(lnv_ui_keymap_save_json(env.ui, &sb));
    LNV_CHECK_OK(lnv_ui_keymap_load_json(env.ui, sb.data, sb.len));
    LNV_CHECK_OK(lnv_ui_keymap_get_effective(env.ui, "app.settings", (LnvNode){0u}, eff, 4u, &cnt, &orig));
    LNV_CHECK_EQ_U64(cnt, 2u);
    LNV_CHECK_EQ_U64(eff[0].first.key, (LnvKey)',');
    LNV_CHECK_EQ_U64(eff[1].second.key, (LnvKey)',');

    /* Named, printable ASCII, F13, KP_ENTER, non-ASCII round-trip. */
    for (i = 0u; i < (uint32_t)(sizeof(k_named) / sizeof(k_named[0])); ++i) {
        LnvKeyChord one;
        memset(&one, 0, sizeof(one));
        one.first.key = k_named[i];
        one.first.mods = LNV_MOD_CTRL;
        LNV_CHECK_OK(lnv_ui_keymap_set_user(env.ui, "k.rt", &one, 1u));
        lnv_strbuf_clear(&sb);
        LNV_CHECK_OK(lnv_ui_keymap_save_json(env.ui, &sb));
        LNV_CHECK_OK(lnv_ui_keymap_load_json(env.ui, sb.data, sb.len));
        LNV_CHECK_OK(lnv_ui_keymap_get_effective(env.ui, "k.rt", (LnvNode){0u}, eff, 4u, &cnt, &orig));
        LNV_CHECK_EQ_U64(cnt, 1u);
        LNV_CHECK_EQ_U64(eff[0].first.key, k_named[i]);
    }
    for (i = 0x21u; i <= 0x7Eu; ++i) {
        LnvKeyChord one;
        LnvKey expected = (i >= 'A' && i <= 'Z') ? (LnvKey)(i + ('a' - 'A')) : (LnvKey)i;
        memset(&one, 0, sizeof(one));
        one.first.key = expected;
        one.first.mods = LNV_MOD_CTRL;
        LNV_CHECK_OK(lnv_ui_keymap_set_user(env.ui, "k.rt", &one, 1u));
        lnv_strbuf_clear(&sb);
        LNV_CHECK_OK(lnv_ui_keymap_save_json(env.ui, &sb));
        LNV_CHECK_OK(lnv_ui_keymap_load_json(env.ui, sb.data, sb.len));
        LNV_CHECK_OK(lnv_ui_keymap_get_effective(env.ui, "k.rt", (LnvNode){0u}, eff, 4u, &cnt, &orig));
        LNV_CHECK_EQ_U64(cnt, 1u);
        LNV_CHECK_EQ_U64(eff[0].first.key, expected);
    }

    /* Reset single user binding actually resets it. */
    LNV_CHECK_OK(lnv_ui_keymap_reset_user(env.ui, "k.rt"));
    LNV_CHECK_OK(lnv_ui_keymap_get_effective(env.ui, "k.rt", (LnvNode){0u}, eff, 4u, &cnt, &orig));
    LNV_CHECK_EQ_U64(cnt, 0u);
    LNV_CHECK_EQ_U64(orig, LNV_KEYBINDING_DEFAULT);

    /* Embedded \u0000 in command name and key string must be rejected cleanly. */
    {
        static const char k_nul_cmd[] = "{\"version\":1,\"bindings\":[{\"command\":\"a\\u0000b\",\"keys\":[\"Ctrl+A\"]}]}";
        static const char k_nul_key[] = "{\"version\":1,\"bindings\":[{\"command\":\"ok\",\"keys\":[\"Ctrl+\\u0000\"]}]}";
        static const char k_unk[] = "{\"version\":1,\"bindings\":[{\"command\":\"ok\",\"keys\":[],\"extra\":1}]}";
        static const char k_5[] = "{\"version\":1,\"bindings\":[{\"command\":\"ok\",\"keys\":[\"Ctrl+A\",\"Ctrl+B\",\"Ctrl+C\",\"Ctrl+D\",\"Ctrl+E\"]}]}";
        LNV_CHECK_EQ_INT(lnv_ui_keymap_load_json(env.ui, k_nul_cmd, sizeof(k_nul_cmd) - 1u), LNV_ERR_INVALID_DATA);
        LNV_CHECK_EQ_INT(lnv_ui_keymap_load_json(env.ui, k_nul_key, sizeof(k_nul_key) - 1u), LNV_ERR_INVALID_DATA);
        LNV_CHECK_EQ_INT(lnv_ui_keymap_load_json(env.ui, k_unk, sizeof(k_unk) - 1u), LNV_ERR_INVALID_DATA);
        LNV_CHECK_EQ_INT(lnv_ui_keymap_load_json(env.ui, k_5, sizeof(k_5) - 1u), LNV_ERR_LIMIT_EXCEEDED);
    }

    /* 2,048 commands x 4 chords round-trip must succeed! */
    LNV_CHECK_OK(lnv_ui_keymap_reset_user(env.ui, NULL));
    memset(ch, 0, sizeof(ch));
    ch[0].first.key = (LnvKey)'a'; ch[0].first.mods = LNV_MOD_CTRL;
    ch[1].first.key = (LnvKey)'b'; ch[1].first.mods = LNV_MOD_CTRL;
    ch[2].first.key = (LnvKey)'c'; ch[2].first.mods = LNV_MOD_CTRL;
    ch[3].first.key = (LnvKey)'d'; ch[3].first.mods = LNV_MOD_CTRL;
    for (i = 0u; i < LNV_KEYMAP_MAX_BINDINGS; ++i) {
        char nm[32];
        (void)snprintf(nm, sizeof(nm), "c%u", (unsigned)i);
        LNV_CHECK_OK(lnv_ui_keymap_set_user(env.ui, nm, ch, 4u));
    }
    lnv_strbuf_clear(&sb);
    LNV_CHECK_OK(lnv_ui_keymap_save_json(env.ui, &sb));
    LNV_CHECK_OK(lnv_ui_keymap_load_json(env.ui, sb.data, sb.len));

    /* Format chord separator check. */
    {
        LnvKeyChord fc;
        char fbuf[64];
        size_t flen = 0u;
        memset(&fc, 0, sizeof(fc));
        fc.first.key = (LnvKey)'k'; fc.first.mods = LNV_MOD_CTRL;
        fc.second.key = (LnvKey)'c'; fc.second.mods = LNV_MOD_CTRL;
        LNV_CHECK_OK(lnv_ui_keymap_format_chord(env.ui, fc, fbuf, sizeof(fbuf), &flen));
        LNV_CHECK(strcmp(fbuf, "Ctrl+K, Ctrl+C") == 0);
    }

    lnv_strbuf_destroy(&sb);
    wb_env_destroy_(&env);
}

static void test_wb_r73_repeat_text_altgr_pending(void)
{
    WbTestEnv_ env;
    LnvCommandDesc d;
    LnvCommand c_kc = {0u}, c_kk = {0u}, c_kcc = {0u}, c_cut = {0u};
    WbExecRec_ r_kc, r_kk, r_kcc, r_cut;
    WbTextLog_ tlog;
    WbChordLog_ clog;
    LnvNode box = {0u};
    int64_t ts = 10 * LNV_NS_PER_MS;
    int i;

    LNV_CHECK(wb_env_init_(&env, false));
    wb_focus_window_(env.ui, true, ts);
    LNV_CHECK_OK(lnv_node_create(env.ui, LNV_WIDGET_BUTTON, &box));
    LNV_CHECK_OK(lnv_node_set_bool(env.ui, box, LNV_PROP_FOCUSABLE, true));
    LNV_CHECK_OK(lnv_node_append(env.ui, lnv_ui_root(env.ui), box));
    LNV_CHECK_OK(lnv_node_focus(env.ui, box, LNV_FOCUS_PROGRAM));

    memset(&r_kc, 0, sizeof(r_kc));
    memset(&r_kk, 0, sizeof(r_kk));
    memset(&r_kcc, 0, sizeof(r_kcc));
    memset(&r_cut, 0, sizeof(r_cut));
    memset(&tlog, 0, sizeof(tlog));
    memset(&clog, 0, sizeof(clog));
    LNV_CHECK_OK(lnv_node_on(env.ui, box, LNV_UI_EVENT_TEXT_INPUT, 0u, wb_on_text_input_, &tlog, NULL));
    LNV_CHECK_OK(lnv_node_on(env.ui, lnv_ui_root(env.ui), LNV_UI_EVENT_KEY_CHORD_PENDING, 0u, wb_on_chord_pending_, &clog, NULL));
    LNV_CHECK_OK(lnv_node_on(env.ui, lnv_ui_root(env.ui), LNV_UI_EVENT_KEY_CHORD_CANCELLED, 0u, wb_on_chord_cancelled_, &clog, NULL));

    d = lnv_command_desc_default();
    d.name = "chord.kc"; d.execute = wb_rec_exec_; d.user = &r_kc;
    d.shortcut.key = (LnvKey)'k'; d.shortcut.mods = LNV_MOD_CTRL;
    d.shortcut_second.key = (LnvKey)'c'; d.shortcut_second.mods = 0u;
    LNV_CHECK_OK(lnv_ui_command_create(env.ui, &d, &c_kc));

    d.name = "chord.kcc"; d.user = &r_kcc;
    d.shortcut_second.key = (LnvKey)'c'; d.shortcut_second.mods = LNV_MOD_CTRL;
    LNV_CHECK_OK(lnv_ui_command_create(env.ui, &d, &c_kcc));

    d.name = "chord.kk"; d.user = &r_kk;
    d.shortcut.key = (LnvKey)'j'; d.shortcut.mods = LNV_MOD_CTRL;
    d.shortcut_second.key = (LnvKey)'j'; d.shortcut_second.mods = LNV_MOD_CTRL;
    LNV_CHECK_OK(lnv_ui_command_create(env.ui, &d, &c_kk));

    d.name = "edit.cut"; d.user = &r_cut;
    d.shortcut.key = (LnvKey)'x'; d.shortcut.mods = LNV_MOD_CTRL;
    d.shortcut_second.key = LNV_KEY_UNKNOWN; d.shortcut_second.mods = 0u;
    LNV_CHECK_OK(lnv_ui_command_create(env.ui, &d, &c_cut));

    /* 1. Held Ctrl+K repeats do NOT cancel; subsequent C fires chord.kc. */
    ts += 10 * LNV_NS_PER_MS;
    wb_push_key_rep_(env.ui, (LnvKey)'k', LNV_MOD_CTRL, 0u, false, ts);
    for (i = 0; i < 5; ++i) {
        ts += 30 * LNV_NS_PER_MS;
        wb_push_key_rep_(env.ui, (LnvKey)'k', LNV_MOD_CTRL, 0u, true, ts);
    }
    ts += 30 * LNV_NS_PER_MS;
    wb_push_key_rep_(env.ui, (LnvKey)'c', 0u, 0u, false, ts);
    wb_push_text_(env.ui, "c", ts);
    for (i = 0; i < 4; ++i) {
        ts += 30 * LNV_NS_PER_MS;
        wb_push_key_rep_(env.ui, (LnvKey)'c', 0u, 0u, true, ts);
        wb_push_text_(env.ui, "c", ts);
    }
    wb_push_key_up_(env.ui, (LnvKey)'c', 0u, 0u, ts + 5 * LNV_NS_PER_MS);
    wb_pump_frame_(env.ui, ts + 10 * LNV_NS_PER_MS);
    LNV_CHECK_EQ_U64(clog.pending_cnt, 1u);
    LNV_CHECK_EQ_U64(clog.cancel_cnt, 0u);
    LNV_CHECK_EQ_U64(r_kc.count, 1u);
    LNV_CHECK_EQ_U64(tlog.count, 0u);

    /* 2. Ctrl+J, Ctrl+J held down fires 0 times until released & pressed again. */
    ts += 50 * LNV_NS_PER_MS;
    wb_push_key_rep_(env.ui, (LnvKey)'j', LNV_MOD_CTRL, 0u, false, ts);
    for (i = 0; i < 3; ++i) {
        ts += 30 * LNV_NS_PER_MS;
        wb_push_key_rep_(env.ui, (LnvKey)'j', LNV_MOD_CTRL, 0u, true, ts);
    }
    wb_pump_frame_(env.ui, ts);
    LNV_CHECK_EQ_U64(r_kk.count, 0u);
    wb_push_key_up_(env.ui, (LnvKey)'j', LNV_MOD_CTRL, 0u, ts + 10 * LNV_NS_PER_MS);
    wb_push_key_rep_(env.ui, (LnvKey)'j', LNV_MOD_CTRL, 0u, false, ts + 20 * LNV_NS_PER_MS);
    wb_pump_frame_(env.ui, ts + 20 * LNV_NS_PER_MS);
    LNV_CHECK_EQ_U64(r_kk.count, 1u);

    /* 3. Emoji TEXT_INPUT 5s after Ctrl+K, Ctrl+C (no KEY_DOWN) must NOT be eaten. */
    ts += 50 * LNV_NS_PER_MS;
    wb_push_key_rep_(env.ui, (LnvKey)'k', LNV_MOD_CTRL, 0u, false, ts);
    wb_push_key_rep_(env.ui, (LnvKey)'c', LNV_MOD_CTRL, 0u, false, ts + 20 * LNV_NS_PER_MS);
    wb_push_key_up_(env.ui, (LnvKey)'c', LNV_MOD_CTRL, 0u, ts + 40 * LNV_NS_PER_MS);
    wb_pump_frame_(env.ui, ts + 50 * LNV_NS_PER_MS);
    LNV_CHECK_EQ_U64(r_kcc.count, 1u);
    wb_push_text_(env.ui, "X", ts + 5000 * LNV_NS_PER_MS);
    wb_pump_frame_(env.ui, ts + 5010 * LNV_NS_PER_MS);
    LNV_CHECK_EQ_U64(tlog.count, 1u);
    LNV_CHECK(strcmp(tlog.buf, "X") == 0);

    /* 4. Pending Ctrl+K followed by AltGr+@ cancels chord and eats '@'. */
    tlog.count = 0u; tlog.len = 0u; tlog.buf[0] = '\0';
    clog.cancel_cnt = 0u; r_kc.count = 0u;
    ts += 6000 * LNV_NS_PER_MS;
    wb_push_key_rep_(env.ui, (LnvKey)'k', LNV_MOD_CTRL, 0u, false, ts);
    wb_pump_frame_(env.ui, ts);
    {
        LnvEvent ag;
        memset(&ag, 0, sizeof(ag));
        ag.type = LNV_EVENT_KEY_DOWN;
        ag.timestamp_ns = ts + 20 * LNV_NS_PER_MS;
        ag.u.key.key = (LnvKey)'q';
        ag.u.key.mods = LNV_MOD_CTRL | LNV_MOD_ALT;
        LNV_CHECK_OK(lnv_ui_push_event(env.ui, &ag));
        wb_push_text_(env.ui, "@", ts + 20 * LNV_NS_PER_MS);
        wb_push_key_up_(env.ui, (LnvKey)'q', LNV_MOD_CTRL | LNV_MOD_ALT, 0u, ts + 40 * LNV_NS_PER_MS);
        wb_push_key_rep_(env.ui, (LnvKey)'c', 0u, 0u, false, ts + 60 * LNV_NS_PER_MS);
    }
    wb_pump_frame_(env.ui, ts + 70 * LNV_NS_PER_MS);
    LNV_CHECK_EQ_U64(clog.cancel_cnt, 1u);
    LNV_CHECK_EQ_U64(clog.last_reason, LNV_KEY_CHORD_CANCEL_MISMATCH);
    LNV_CHECK_EQ_U64(tlog.count, 0u);
    LNV_CHECK_EQ_U64(r_kc.count, 0u);

    /* 5. Pure Shift while pending does NOT cancel; default timeout is 1500 ms; needs_frame reports it. */
    clog.cancel_cnt = 0u;
    ts += 200 * LNV_NS_PER_MS;
    wb_push_key_rep_(env.ui, (LnvKey)'k', LNV_MOD_CTRL, 0u, false, ts);
    wb_pump_frame_(env.ui, ts);
    wb_push_key_rep_(env.ui, LNV_KEY_FROM_SCANCODE(LNV_SCANCODE_LSHIFT), LNV_MOD_SHIFT, LNV_SCANCODE_LSHIFT, false, ts + 10 * LNV_NS_PER_MS);
    wb_pump_frame_(env.ui, ts + 20 * LNV_NS_PER_MS);
    LNV_CHECK_EQ_U64(clog.cancel_cnt, 0u);
    {
        int64_t dl = INT64_MAX;
        (void)lnv_ui_needs_frame(env.ui, &dl);
        LNV_CHECK(dl == ts + 1500 * LNV_NS_PER_MS);
    }

    /* 6. NB#1: chord pressed at t, second key at t+200ms, frame pumped at t+1800ms -> MUST match! */
    r_kc.count = 0u;
    ts += 3000 * LNV_NS_PER_MS;
    wb_push_key_rep_(env.ui, (LnvKey)'k', LNV_MOD_CTRL, 0u, false, ts);
    wb_pump_frame_(env.ui, ts);
    wb_push_key_rep_(env.ui, (LnvKey)'c', 0u, 0u, false, ts + 200 * LNV_NS_PER_MS);
    wb_pump_frame_(env.ui, ts + 1800 * LNV_NS_PER_MS);
    LNV_CHECK_EQ_U64(r_kc.count, 1u);

    wb_env_destroy_(&env);
}

typedef struct WbDestroyOrderLog_ {
    bool destroy_on_created;
    bool destroy_on_checked;
    uint32_t seq_count;
    LnvCommandChangeFlags seq[8];
} WbDestroyOrderLog_;

static void wb_destroy_order_a_(LnvUi *ui, LnvCommand cmd, LnvCommandChangeFlags flags, void *user)
{
    WbDestroyOrderLog_ *l = (WbDestroyOrderLog_ *)user;
    if (l->destroy_on_created && (flags & LNV_COMMAND_CHANGE_CREATED) != 0u) {
        l->destroy_on_created = false;
        lnv_ui_command_destroy(ui, cmd);
    } else if (l->destroy_on_checked && (flags & LNV_COMMAND_CHANGE_CHECKED) != 0u) {
        l->destroy_on_checked = false;
        lnv_ui_command_destroy(ui, cmd);
    }
}

static void wb_destroy_order_b_(LnvUi *ui, LnvCommand cmd, LnvCommandChangeFlags flags, void *user)
{
    WbDestroyOrderLog_ *l = (WbDestroyOrderLog_ *)user;
    LNV_UNUSED(ui);
    LNV_UNUSED(cmd);
    if (l->seq_count < 8u) l->seq[l->seq_count++] = flags;
}

typedef struct WbShortcutCount_ {
    uint32_t count;
    LnvCommand last_cmd;
} WbShortcutCount_;

static void wb_shortcut_only_(LnvUi *ui, LnvCommand cmd, LnvCommandChangeFlags flags, void *user)
{
    WbShortcutCount_ *sc = (WbShortcutCount_ *)user;
    LNV_UNUSED(ui);
    if ((flags & LNV_COMMAND_CHANGE_SHORTCUT) != 0u) {
        sc->count++;
        sc->last_cmd = cmd;
    }
}

static void test_wb_r73_menu_destroy_order_and_nb(void)
{
    WbTestEnv_ env;
    LnvCommandDesc d;
    LnvCommand c1 = {0u}, c2 = {0u}, c3 = {0u};
    WbDestroyOrderLog_ dlog;
    LnvCommandListenerId la = 0u, lb = 0u;
    WbShortcutCount_ scc;
    LnvNode menu = {0u}, item = {0u};
    LnvShortcut out_sc;
    LnvKeyChord ch;

    LNV_CHECK(wb_env_init_(&env, false));
    LNV_CHECK_OK(lnv_ui_register_builtin_widgets(env.ui, LNV_WIDGETS_EXTENDED));

    /* Blocker #9: menu shortcut reflects rebind, unbind, and two-chord (tested via real MenuItem below). */
    d = lnv_command_desc_default();
    d.name = "file.save";
    d.label = "Save";
    d.shortcut.key = (LnvKey)'s';
    d.shortcut.mods = LNV_MOD_CTRL;
    d.execute = wb_noop_exec_;
    LNV_CHECK_OK(lnv_ui_command_create(env.ui, &d, &c1));
    LNV_CHECK_OK(lnv_node_create(env.ui, LNV_WIDGET_MENU, &menu));
    LNV_CHECK_OK(lnv_node_create(env.ui, LNV_WIDGET_MENU_ITEM, &item));
    {
        LnvValue cv;
        memset(&cv, 0, sizeof(cv));
        cv.type = LNV_VALUE_COMMAND;
        cv.u.command = c1;
        LNV_CHECK_OK(lnv_node_set(env.ui, item, LNV_PROP_COMMAND, &cv));
    }
    LNV_CHECK_OK(lnv_node_append(env.ui, menu, item));
    LNV_CHECK_OK(lnv_node_append(env.ui, lnv_ui_root(env.ui), menu));

    wb_pump_frame_(env.ui, 10 * LNV_NS_PER_MS);
    LNV_CHECK(strcmp(lnv_wmenu_item_displayed_shortcut_(env.ui, item), "Ctrl+S") == 0);
    memset(&ch, 0, sizeof(ch));
    ch.first.key = (LnvKey)'d'; ch.first.mods = LNV_MOD_CTRL;
    LNV_CHECK_OK(lnv_ui_keymap_set_user(env.ui, "file.save", &ch, 1u));
    wb_pump_frame_(env.ui, 20 * LNV_NS_PER_MS);
    LNV_CHECK(strcmp(lnv_wmenu_item_displayed_shortcut_(env.ui, item), "Ctrl+D") == 0);
    LNV_CHECK_OK(lnv_ui_keymap_set_user(env.ui, "file.save", NULL, 0u));
    wb_pump_frame_(env.ui, 30 * LNV_NS_PER_MS);
    LNV_CHECK(strcmp(lnv_wmenu_item_displayed_shortcut_(env.ui, item), "") == 0);
    LNV_CHECK_OK(lnv_ui_keymap_reset_user(env.ui, "file.save"));
    (void)out_sc;

    /* Blocker #10: listener A destroys command inside CREATED -> B must NOT see CREATED after DESTROYED. */
    memset(&dlog, 0, sizeof(dlog));
    dlog.destroy_on_created = true;
    LNV_CHECK_OK(lnv_ui_command_add_listener(env.ui, wb_destroy_order_a_, &dlog, &la));
    LNV_CHECK_OK(lnv_ui_command_add_listener(env.ui, wb_destroy_order_b_, &dlog, &lb));
    d = lnv_command_desc_default();
    d.name = "kill.on.create";
    d.execute = wb_noop_exec_;
    LNV_CHECK_OK(lnv_ui_command_create(env.ui, &d, &c2));
    LNV_CHECK_EQ_U64(dlog.seq_count, 1u);
    LNV_CHECK_EQ_U64(dlog.seq[0], LNV_COMMAND_CHANGE_DESTROYED);

    /* Blocker #10b: listener A destroys checkable command inside CHECKED -> B must NOT see CHECKED after DESTROYED. */
    d = lnv_command_desc_default();
    d.name = "kill.on.check";
    d.checkable = true;
    d.execute = wb_noop_exec_;
    LNV_CHECK_OK(lnv_ui_command_create(env.ui, &d, &c3));
    dlog.seq_count = 0u;
    dlog.destroy_on_checked = true;
    LNV_CHECK_OK(lnv_ui_command_set_checked(env.ui, c3, true));
    LNV_CHECK_EQ_U64(dlog.seq_count, 1u);
    LNV_CHECK_EQ_U64(dlog.seq[0], LNV_COMMAND_CHANGE_DESTROYED);
    lnv_ui_command_remove_listener(env.ui, la);
    lnv_ui_command_remove_listener(env.ui, lb);

    /* NB#4: load_json changing 1 of 3 commands emits SHORTCUT only once. */
    {
        LnvCommand ca = {0u}, cb = {0u}, cc = {0u};
        LnvCommandListenerId ls = 0u;
        static const char k_one[] = "{\"version\":1,\"bindings\":[{\"command\":\"nb.b\",\"keys\":[\"Ctrl+B\"]}]}";
        d = lnv_command_desc_default(); d.execute = wb_noop_exec_;
        d.name = "nb.a"; d.shortcut.key = (LnvKey)'a'; d.shortcut.mods = LNV_MOD_CTRL;
        LNV_CHECK_OK(lnv_ui_command_create(env.ui, &d, &ca));
        d.name = "nb.b"; d.shortcut.key = (LnvKey)'z'; d.shortcut.mods = LNV_MOD_CTRL;
        LNV_CHECK_OK(lnv_ui_command_create(env.ui, &d, &cb));
        d.name = "nb.c"; d.shortcut.key = (LnvKey)'q'; d.shortcut.mods = LNV_MOD_CTRL;
        LNV_CHECK_OK(lnv_ui_command_create(env.ui, &d, &cc));
        LNV_CHECK_OK(lnv_ui_keymap_reset_user(env.ui, NULL));
        memset(&scc, 0, sizeof(scc));
        LNV_CHECK_OK(lnv_ui_command_add_listener(env.ui, wb_shortcut_only_, &scc, &ls));
        LNV_CHECK_OK(lnv_ui_keymap_load_json(env.ui, k_one, sizeof(k_one) - 1u));
        LNV_CHECK_EQ_U64(scc.count, 1u);
        LNV_CHECK_EQ_U64(scc.last_cmd.id, cb.id);
        lnv_ui_command_remove_listener(env.ui, ls);
    }

    /* Missed mutations: get_info smaller size (RFC-0021 §4.2 class 2); radio scope isolation. */
    {
        LnvCommandInfo small_ci;
        LnvNode sc1 = {0u}, sc2 = {0u};
        LnvCommand ra = {0u}, rb = {0u};
        size_t partial_sz = offsetof(LnvCommandInfo, default_second);
        uint8_t *raw;
        size_t bi;
        memset(&small_ci, 0xA5, sizeof(small_ci));
        small_ci.size = 3u;
        LNV_CHECK_EQ_INT(lnv_ui_command_get_info(env.ui, c1, &small_ci), LNV_ERR_INVALID_ARGUMENT);
        memset(&small_ci, 0xA5, sizeof(small_ci));
        small_ci.size = (uint32_t)partial_sz;
        LNV_CHECK_OK(lnv_ui_command_get_info(env.ui, c1, &small_ci));
        LNV_CHECK_EQ_U64(small_ci.size, partial_sz);
        LNV_CHECK(small_ci.name != NULL && strcmp(small_ci.name, "file.save") == 0);
        LNV_CHECK(small_ci.label != NULL && strcmp(small_ci.label, "Save") == 0);
        LNV_CHECK_EQ_U64(small_ci.default_first.key, (LnvKey)'s');
        raw = (uint8_t *)&small_ci;
        for (bi = partial_sz; bi < sizeof(small_ci); ++bi) {
            LNV_CHECK_EQ_U64(raw[bi], 0xA5u);
        }
        LNV_CHECK_OK(lnv_node_create(env.ui, LNV_WIDGET_BUTTON, &sc1));
        LNV_CHECK_OK(lnv_node_create(env.ui, LNV_WIDGET_BUTTON, &sc2));
        LNV_CHECK_OK(lnv_node_append(env.ui, lnv_ui_root(env.ui), sc1));
        LNV_CHECK_OK(lnv_node_append(env.ui, lnv_ui_root(env.ui), sc2));
        d = lnv_command_desc_default();
        d.name = "rad.x"; d.checkable = true; d.checked = true; d.radio_group = "g"; d.execute = wb_noop_exec_;
        d.scope = sc1; LNV_CHECK_OK(lnv_ui_command_create(env.ui, &d, &ra));
        d.scope = sc2; LNV_CHECK_OK(lnv_ui_command_create(env.ui, &d, &rb));
        LNV_CHECK(lnv_ui_command_is_checked(env.ui, ra));
        LNV_CHECK(lnv_ui_command_is_checked(env.ui, rb));
        LNV_CHECK_OK(lnv_ui_command_set_checked(env.ui, rb, false));
        LNV_CHECK_OK(lnv_ui_command_set_checked(env.ui, rb, true));
        LNV_CHECK(lnv_ui_command_is_checked(env.ui, ra));
        LNV_CHECK(lnv_ui_command_is_checked(env.ui, rb));
    }

    /* NB#2: set_enabled does NOT dirty keymap index and takes effect immediately at match time. */
    {
        WbExecRec_ en_rec;
        LnvCommand c_en = {0u};
        
        memset(&en_rec, 0, sizeof(en_rec));
        d = lnv_command_desc_default();
        d.name = "nb2.toggle";
        d.shortcut.key = (LnvKey)'g';
        d.shortcut.mods = LNV_MOD_CTRL;
        d.execute = wb_rec_exec_;
        d.user = &en_rec;
        LNV_CHECK_OK(lnv_ui_command_create(env.ui, &d, &c_en));
        wb_push_key_(env.ui, (LnvKey)'g', LNV_MOD_CTRL, 0u, 100 * LNV_NS_PER_MS);
        wb_pump_frame_(env.ui, 100 * LNV_NS_PER_MS);
        LNV_CHECK_EQ_U64(en_rec.count, 1u);
        LNV_CHECK(!lnv_ui_keymap_is_dirty_(env.ui));
        lnv_ui_command_set_enabled(env.ui, c_en, false);
        LNV_CHECK(!lnv_ui_keymap_is_dirty_(env.ui)); /* must NOT trigger index rebuild! */
        wb_push_key_(env.ui, (LnvKey)'g', LNV_MOD_CTRL, 0u, 110 * LNV_NS_PER_MS);
        wb_pump_frame_(env.ui, 110 * LNV_NS_PER_MS);
        LNV_CHECK_EQ_U64(en_rec.count, 1u);
        lnv_ui_command_set_enabled(env.ui, c_en, true);
        LNV_CHECK(!lnv_ui_keymap_is_dirty_(env.ui));
        wb_push_key_(env.ui, (LnvKey)'g', LNV_MOD_CTRL, 0u, 120 * LNV_NS_PER_MS);
        wb_pump_frame_(env.ui, 120 * LNV_NS_PER_MS);
        LNV_CHECK_EQ_U64(en_rec.count, 2u);
    }

    /* NB#3: OOM during km_rebuild_index_ preserves index_dirty and recovers on next key. */
    {
        WbExecRec_ oom_rec;
        LnvCommand c_oom = {0u};
        
        memset(&oom_rec, 0, sizeof(oom_rec));
        d = lnv_command_desc_default();
        d.name = "nb3.oom";
        d.shortcut.key = (LnvKey)'h';
        d.shortcut.mods = LNV_MOD_CTRL;
        d.execute = wb_rec_exec_;
        d.user = &oom_rec;
        LNV_CHECK_OK(lnv_ui_command_create(env.ui, &d, &c_oom));
        LNV_CHECK(lnv_ui_keymap_is_dirty_(env.ui));
        lnv_tracking_allocator_fail_after(&env.tr, 0);
        wb_push_key_(env.ui, (LnvKey)'h', LNV_MOD_CTRL, 0u, 200 * LNV_NS_PER_MS);
        wb_pump_frame_(env.ui, 200 * LNV_NS_PER_MS);
        LNV_CHECK(lnv_ui_keymap_is_dirty_(env.ui)); /* must STAY dirty after OOM */
        lnv_tracking_allocator_fail_after(&env.tr, -1);
        wb_push_key_(env.ui, (LnvKey)'h', LNV_MOD_CTRL, 0u, 210 * LNV_NS_PER_MS);
        wb_pump_frame_(env.ui, 210 * LNV_NS_PER_MS);
        LNV_CHECK(!lnv_ui_keymap_is_dirty_(env.ui));
        LNV_CHECK_EQ_U64(oom_rec.count, 1u);
    }

    wb_env_destroy_(&env);
}

static const char *wb_get_text_(const LnvUi *ui, LnvNode node)
{
    LnvValue v;
    memset(&v, 0, sizeof(v));
    if (lnv_node_get(ui, node, LNV_PROP_TEXT, &v) != LNV_OK || v.type != LNV_VALUE_STRING || v.u.str.ptr == NULL) {
        return "";
    }
    return v.u.str.ptr;
}

static void wb_set_text_tf_(LnvUi *ui, LnvNode tf, const char *s)
{
    LNV_CHECK_OK(lnv_node_set_string(ui, tf, LNV_PROP_TEXT, s));
}

static void wb_btn_click_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    LNV_UNUSED(ui);
    LNV_UNUSED(ev);
    (*(uint32_t *)user)++;
}

static void test_wb_r75_repeat_widgets_and_nb1(void)
{
    WbTestEnv_ env;
    LnvNode tf = {0u}, btn = {0u}, menu = {0u}, mi = {0u};
    LnvCommandDesc d;
    LnvCommand c_cut = {0u}, c_del = {0u}, c_ent = {0u}, c_all = {0u}, c_kc = {0u}, c_kbs = {0u};
#if defined(__APPLE__)
    const LnvKeyMods select_all = LNV_MOD_SUPER; /* the text field takes Command+A there and leaves Ctrl+A alone */
#else
    const LnvKeyMods select_all = LNV_MOD_CTRL;
#endif
    WbExecRec_ r_cut, r_del, r_ent, r_all, r_kc, r_kbs;
    WbChordLog_ clog;
    uint32_t btn_clicks = 0u;
    int64_t ts = 10 * LNV_NS_PER_MS;
    int i;

    LNV_CHECK(wb_env_init_(&env, false));
    LNV_CHECK_OK(lnv_ui_register_builtin_widgets(env.ui, LNV_WIDGETS_EXTENDED));
    wb_focus_window_(env.ui, true, ts);

    LNV_CHECK_OK(lnv_node_create(env.ui, LNV_WIDGET_TEXT_FIELD, &tf));
    LNV_CHECK_OK(lnv_node_append(env.ui, lnv_ui_root(env.ui), tf));

    LNV_CHECK_OK(lnv_node_create(env.ui, LNV_WIDGET_BUTTON, &btn));
    LNV_CHECK_OK(lnv_node_set_bool(env.ui, btn, LNV_PROP_FOCUSABLE, true));
    LNV_CHECK_OK(lnv_node_append(env.ui, lnv_ui_root(env.ui), btn));

    LNV_CHECK_OK(lnv_node_create(env.ui, LNV_WIDGET_MENU, &menu));
    LNV_CHECK_OK(lnv_node_create(env.ui, LNV_WIDGET_MENU_ITEM, &mi));
    LNV_CHECK_OK(lnv_node_set_string(env.ui, mi, LNV_PROP_TEXT, "Item"));
    LNV_CHECK_OK(lnv_node_append(env.ui, menu, mi));

    memset(&clog, 0, sizeof(clog));
    LNV_CHECK_OK(lnv_node_on(env.ui, lnv_ui_root(env.ui), LNV_UI_EVENT_KEY_CHORD_CANCELLED, 0u, wb_on_chord_cancelled_, &clog, NULL));
    LNV_CHECK_OK(lnv_node_on(env.ui, btn, LNV_UI_EVENT_CLICK, 0u, wb_btn_click_, &btn_clicks, NULL));

    memset(&r_cut, 0, sizeof(r_cut));
    memset(&r_del, 0, sizeof(r_del));
    memset(&r_ent, 0, sizeof(r_ent));
    memset(&r_all, 0, sizeof(r_all));
    memset(&r_kc, 0, sizeof(r_kc));
    memset(&r_kbs, 0, sizeof(r_kbs));

    d = lnv_command_desc_default();
    d.execute = wb_rec_exec_;
    d.name = "c.cut"; d.user = &r_cut;
    d.shortcut.key = (LnvKey)'k'; d.shortcut.mods = LNV_MOD_CTRL;
    d.shortcut_second.key = (LnvKey)'x'; d.shortcut_second.mods = LNV_MOD_CTRL;
    LNV_CHECK_OK(lnv_ui_command_create(env.ui, &d, &c_cut));

    d.name = "c.del"; d.user = &r_del;
    d.shortcut_second.key = LNV_KEY_DELETE; d.shortcut_second.mods = 0u;
    LNV_CHECK_OK(lnv_ui_command_create(env.ui, &d, &c_del));

    d.name = "c.ent"; d.user = &r_ent;
    d.shortcut_second.key = LNV_KEY_RETURN; d.shortcut_second.mods = 0u;
    LNV_CHECK_OK(lnv_ui_command_create(env.ui, &d, &c_ent));

    d.name = "c.kc"; d.user = &r_kc;
    d.shortcut_second.key = (LnvKey)'c'; d.shortcut_second.mods = 0u;
    LNV_CHECK_OK(lnv_ui_command_create(env.ui, &d, &c_kc));

    d.name = "c.kbs"; d.user = &r_kbs;
    d.shortcut_second.key = LNV_KEY_BACKSPACE; d.shortcut_second.mods = 0u;
    LNV_CHECK_OK(lnv_ui_command_create(env.ui, &d, &c_kbs));

    d.name = "c.all"; d.user = &r_all;
    d.shortcut.key = (LnvKey)'a'; d.shortcut.mods = select_all;
    d.shortcut_second.key = LNV_KEY_UNKNOWN; d.shortcut_second.mods = 0u;
    LNV_CHECK_OK(lnv_ui_command_create(env.ui, &d, &c_all));

    /* 1. TextField selected "important": Ctrl+K Ctrl+X + 5 repeats must NOT cut text. */
    wb_set_text_tf_(env.ui, tf, "important");
    LNV_CHECK_OK(lnv_node_focus(env.ui, tf, LNV_FOCUS_PROGRAM));
    wb_pump_frame_(env.ui, ts);
    ts += 10 * LNV_NS_PER_MS;
    wb_push_key_(env.ui, (LnvKey)'a', select_all, 0u, ts);
    wb_pump_frame_(env.ui, ts);
    ts += 10 * LNV_NS_PER_MS;
    wb_push_key_rep_(env.ui, (LnvKey)'k', LNV_MOD_CTRL, 0u, false, ts);
    wb_push_key_rep_(env.ui, (LnvKey)'x', LNV_MOD_CTRL, 0u, false, ts + 10 * LNV_NS_PER_MS);
    for (i = 0; i < 5; ++i) {
        wb_push_key_rep_(env.ui, (LnvKey)'x', LNV_MOD_CTRL, 0u, true, ts + (20 + i * 20) * LNV_NS_PER_MS);
    }
    wb_push_key_up_(env.ui, (LnvKey)'x', LNV_MOD_CTRL, 0u, ts + 140 * LNV_NS_PER_MS);
    ts += 150 * LNV_NS_PER_MS;
    wb_pump_frame_(env.ui, ts);
    LNV_CHECK_EQ_U64(r_cut.count, 1u);
    LNV_CHECK(strcmp(wb_get_text_(env.ui, tf), "important") == 0);

    /* 2. TextField selected "important": Ctrl+K Delete + 5 repeats must NOT delete text. */
    wb_set_text_tf_(env.ui, tf, "important");
    wb_pump_frame_(env.ui, ts);
    ts += 10 * LNV_NS_PER_MS;
    wb_push_key_(env.ui, (LnvKey)'a', select_all, 0u, ts);
    wb_pump_frame_(env.ui, ts);
    ts += 10 * LNV_NS_PER_MS;
    wb_push_key_rep_(env.ui, (LnvKey)'k', LNV_MOD_CTRL, 0u, false, ts);
    wb_push_key_rep_(env.ui, LNV_KEY_DELETE, 0u, 0u, false, ts + 10 * LNV_NS_PER_MS);
    for (i = 0; i < 5; ++i) {
        wb_push_key_rep_(env.ui, LNV_KEY_DELETE, 0u, 0u, true, ts + (20 + i * 20) * LNV_NS_PER_MS);
    }
    wb_push_key_up_(env.ui, LNV_KEY_DELETE, 0u, 0u, ts + 140 * LNV_NS_PER_MS);
    ts += 150 * LNV_NS_PER_MS;
    wb_pump_frame_(env.ui, ts);
    LNV_CHECK_EQ_U64(r_del.count, 1u);
    LNV_CHECK(strcmp(wb_get_text_(env.ui, tf), "important") == 0);

    /* 3. TextField "important": Ctrl+K Backspace (bound, 2nd chord before widget) + 5 repeats. */
    wb_set_text_tf_(env.ui, tf, "important");
    wb_pump_frame_(env.ui, ts);
    ts += 10 * LNV_NS_PER_MS;
    wb_push_key_rep_(env.ui, (LnvKey)'k', LNV_MOD_CTRL, 0u, false, ts);
    wb_push_key_rep_(env.ui, LNV_KEY_BACKSPACE, 0u, 0u, false, ts + 10 * LNV_NS_PER_MS);
    for (i = 0; i < 5; ++i) {
        wb_push_key_rep_(env.ui, LNV_KEY_BACKSPACE, 0u, 0u, true, ts + (20 + i * 20) * LNV_NS_PER_MS);
    }
    wb_push_key_up_(env.ui, LNV_KEY_BACKSPACE, 0u, 0u, ts + 140 * LNV_NS_PER_MS);
    ts += 150 * LNV_NS_PER_MS;
    wb_pump_frame_(env.ui, ts);
    LNV_CHECK_EQ_U64(r_kbs.count, 1u);
    LNV_CHECK(strcmp(wb_get_text_(env.ui, tf), "important") == 0);

    /* 4. Unbound mismatch cancel (Ctrl+K Backspace after destroying c_kbs) + 5 repeats. */
    lnv_ui_command_destroy(env.ui, c_kbs);
    clog.cancel_cnt = 0u;
    wb_set_text_tf_(env.ui, tf, "important");
    wb_pump_frame_(env.ui, ts);
    ts += 10 * LNV_NS_PER_MS;
    wb_push_key_rep_(env.ui, (LnvKey)'k', LNV_MOD_CTRL, 0u, false, ts);
    wb_push_key_rep_(env.ui, LNV_KEY_BACKSPACE, 0u, 0u, false, ts + 10 * LNV_NS_PER_MS);
    for (i = 0; i < 5; ++i) {
        wb_push_key_rep_(env.ui, LNV_KEY_BACKSPACE, 0u, 0u, true, ts + (20 + i * 20) * LNV_NS_PER_MS);
    }
    wb_push_key_up_(env.ui, LNV_KEY_BACKSPACE, 0u, 0u, ts + 140 * LNV_NS_PER_MS);
    ts += 150 * LNV_NS_PER_MS;
    wb_pump_frame_(env.ui, ts);
    LNV_CHECK_EQ_U64(clog.cancel_cnt, 1u);
    LNV_CHECK(strcmp(wb_get_text_(env.ui, tf), "important") == 0);

    /* 5. Button focused: Ctrl+K Enter + 5 repeats must NOT click button. */
    LNV_CHECK_OK(lnv_node_focus(env.ui, btn, LNV_FOCUS_PROGRAM));
    ts += 10 * LNV_NS_PER_MS;
    wb_pump_frame_(env.ui, ts);
    btn_clicks = 0u;
    wb_push_key_rep_(env.ui, (LnvKey)'k', LNV_MOD_CTRL, 0u, false, ts);
    wb_push_key_rep_(env.ui, LNV_KEY_RETURN, 0u, 0u, false, ts + 10 * LNV_NS_PER_MS);
    for (i = 0; i < 5; ++i) {
        wb_push_key_rep_(env.ui, LNV_KEY_RETURN, 0u, 0u, true, ts + (20 + i * 20) * LNV_NS_PER_MS);
    }
    wb_push_key_up_(env.ui, LNV_KEY_RETURN, 0u, 0u, ts + 140 * LNV_NS_PER_MS);
    ts += 150 * LNV_NS_PER_MS;
    wb_pump_frame_(env.ui, ts);
    LNV_CHECK_EQ_U64(r_ent.count, 1u);
    LNV_CHECK_EQ_U64(btn_clicks, 0u);

    /* 6. Open menu: Ctrl+K then held Esc must cancel chord once and KEEP menu open. */
    clog.cancel_cnt = 0u;
    LNV_CHECK_OK(lnv_menu_open(env.ui, menu, btn, LNV_POPUP_BELOW, lnv_vec2(0.0f, 0.0f)));
    ts += 20 * LNV_NS_PER_MS;
    wb_pump_frame_(env.ui, ts);
    LNV_CHECK(lnv_uipop_is_open_(env.ui, menu));
    wb_push_key_rep_(env.ui, (LnvKey)'k', LNV_MOD_CTRL, 0u, false, ts + 10 * LNV_NS_PER_MS);
    wb_push_key_rep_(env.ui, LNV_KEY_ESCAPE, 0u, 0u, false, ts + 20 * LNV_NS_PER_MS);
    for (i = 0; i < 5; ++i) {
        wb_push_key_rep_(env.ui, LNV_KEY_ESCAPE, 0u, 0u, true, ts + (30 + i * 20) * LNV_NS_PER_MS);
    }
    wb_push_key_up_(env.ui, LNV_KEY_ESCAPE, 0u, 0u, ts + 150 * LNV_NS_PER_MS);
    ts += 160 * LNV_NS_PER_MS;
    wb_pump_frame_(env.ui, ts);
    LNV_CHECK_EQ_U64(clog.cancel_cnt, 1u);
    LNV_CHECK(lnv_uipop_is_open_(env.ui, menu));
    lnv_menu_close(env.ui, menu);

    /* 7. NB#1: Ctrl+K then 1.6s stall then select all on same frame -> cancel timeout, TextField selects all. */
    clog.cancel_cnt = 0u;
    r_all.count = 0u;
    wb_set_text_tf_(env.ui, tf, "hello");
    LNV_CHECK_OK(lnv_node_focus(env.ui, tf, LNV_FOCUS_PROGRAM));
    ts += 50 * LNV_NS_PER_MS;
    wb_pump_frame_(env.ui, ts);
    wb_push_key_rep_(env.ui, (LnvKey)'k', LNV_MOD_CTRL, 0u, false, ts);
    wb_pump_frame_(env.ui, ts);
    ts += 1800 * LNV_NS_PER_MS;
    wb_push_key_rep_(env.ui, (LnvKey)'a', select_all, 0u, false, ts);
    wb_push_key_up_(env.ui, (LnvKey)'a', select_all, 0u, ts + 5 * LNV_NS_PER_MS);
    wb_push_key_rep_(env.ui, (LnvKey)'z', 0u, 0u, false, ts + 10 * LNV_NS_PER_MS);
    wb_push_text_(env.ui, "Z", ts + 10 * LNV_NS_PER_MS);
    wb_pump_frame_(env.ui, ts + 20 * LNV_NS_PER_MS);
    LNV_CHECK_EQ_U64(clog.cancel_cnt, 1u);
    LNV_CHECK_EQ_U64(r_all.count, 0u);
    LNV_CHECK(strcmp(wb_get_text_(env.ui, tf), "Z") == 0);

    wb_env_destroy_(&env);
}

static void test_wb_r75_icon_atlas_and_plus_chords(void)
{
    WbTestEnv_ env;
    LnvGpuDeviceDesc gdd = lnv_gpu_device_desc_default();
    LnvGpuDevice *dev = NULL;
    LnvRender2DDesc rdesc = lnv_render2d_desc_default();
    LnvRender2D *r2d = NULL;
    LnvUiDesc ud2;
    LnvUi *ui2 = NULL;
    LnvGpuTextureDesc td = lnv_gpu_texture_desc_default();
    LnvGpuTexture rt = {0u};
    LnvGpuBufferDesc bd_rb = lnv_gpu_buffer_desc_default();
    LnvGpuBuffer rb = {0u};
    LnvNode ic = {0u};
    uint8_t *big_px = NULL;
    uint8_t px[4];
    size_t big_sz = 256u * 256u * 4u;
    uint32_t i;

    LNV_CHECK(wb_env_init_(&env, false));

    /* Blocker #3: two-chord round-trips including '+', ',', ' ' in 1st and 2nd strokes. */
    {
        static const LnvKey k_ch[] = {(LnvKey)'+', (LnvKey)',', LNV_KEY_SPACE, (LnvKey)'a'};
        static const LnvKeyMods k_md[] = {0u, LNV_MOD_CTRL};
        size_t a, b, ma, mb;
        LnvStrBuf sb;
        LnvKeyChord eff[4];
        uint32_t cnt = 0u;
        LnvKeybindingOrigin orig = LNV_KEYBINDING_DEFAULT;
        lnv_strbuf_init(&sb, lnv_context_allocator(env.ctx));
        for (a = 0u; a < 4u; ++a) {
            for (ma = 0u; ma < 2u; ++ma) {
                for (b = 0u; b < 4u; ++b) {
                    for (mb = 0u; mb < 2u; ++mb) {
                        LnvKeyChord ch;
                        memset(&ch, 0, sizeof(ch));
                        ch.first.key = k_ch[a];
                        ch.first.mods = k_md[ma];
                        ch.second.key = k_ch[b];
                        ch.second.mods = k_md[mb];
                        LNV_CHECK_OK(lnv_ui_keymap_set_user(env.ui, "plus.rt", &ch, 1u));
                        lnv_strbuf_clear(&sb);
                        LNV_CHECK_OK(lnv_ui_keymap_save_json(env.ui, &sb));
                        LNV_CHECK_OK(lnv_ui_keymap_load_json(env.ui, sb.data, sb.len));
                        LNV_CHECK_OK(lnv_ui_keymap_get_effective(env.ui, "plus.rt", (LnvNode){0u}, eff, 4u, &cnt, &orig));
                        LNV_CHECK_EQ_U64(cnt, 1u);
                        LNV_CHECK_EQ_U64(eff[0].first.key, ch.first.key);
                        LNV_CHECK_EQ_U64(eff[0].second.key, ch.second.key);
                    }
                }
            }
        }
        /* Explicit raw JSON check for legacy "Ctrl++, A" and "+, A" syntax. */
        {
            static const char k_legacy_plus[] = "{\"version\":1,\"bindings\":[{\"command\":\"plus.rt\",\"keys\":[\"Ctrl++, A\"]}]}";
            static const char k_bare_plus[] = "{\"version\":1,\"bindings\":[{\"command\":\"plus.rt\",\"keys\":[\"+, A\"]}]}";
            LNV_CHECK_OK(lnv_ui_keymap_load_json(env.ui, k_legacy_plus, sizeof(k_legacy_plus) - 1u));
            LNV_CHECK_OK(lnv_ui_keymap_get_effective(env.ui, "plus.rt", (LnvNode){0u}, eff, 4u, &cnt, &orig));
            LNV_CHECK_EQ_U64(cnt, 1u);
            LNV_CHECK_EQ_U64(eff[0].first.key, (LnvKey)'+');
            LNV_CHECK_EQ_U64(eff[0].first.mods, LNV_MOD_CTRL);
            LNV_CHECK_EQ_U64(eff[0].second.key, (LnvKey)'a');
            LNV_CHECK_OK(lnv_ui_keymap_load_json(env.ui, k_bare_plus, sizeof(k_bare_plus) - 1u));
            LNV_CHECK_OK(lnv_ui_keymap_get_effective(env.ui, "plus.rt", (LnvNode){0u}, eff, 4u, &cnt, &orig));
            LNV_CHECK_EQ_U64(cnt, 1u);
            LNV_CHECK_EQ_U64(eff[0].first.key, (LnvKey)'+');
            LNV_CHECK_EQ_U64(eff[0].first.mods, 0u);
            LNV_CHECK_EQ_U64(eff[0].second.key, (LnvKey)'a');
        }
        lnv_strbuf_destroy(&sb);
    }

    /* Blocker #2: register 200 x 256x256 bitmaps, use only #199 -> frame 1 green AND app image succeeds. */
#if defined(__APPLE__)
    gdd.flags = 0u;
#else
    gdd.flags = LNV_GPU_DEVICE_SOFTWARE;
#endif
    if (lnv_gpu_device_create(env.ctx, &gdd, &dev) == LNV_OK && dev != NULL) {
        LnvIconDesc id;
        LnvRender2DImage app_img = {0u};
        LnvRender2DImageDesc ad;
        big_px = (uint8_t *)lnv_alloc(lnv_context_allocator(env.ctx), big_sz, 1u);
        LNV_CHECK(big_px != NULL);
        LNV_CHECK_OK(lnv_render2d_create(dev, &rdesc, &r2d));
        ud2 = lnv_ui_desc_default();
        ud2.render2d = r2d;
        LNV_CHECK_OK(lnv_ui_create(env.ctx, &ud2, &ui2));
        LNV_CHECK_OK(lnv_ui_register_builtin_widgets(ui2, LNV_WIDGETS_BASIC));
        td.width = 64u; td.height = 64u;
        td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
        td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_SAMPLED | LNV_GPU_TEXTURE_COPY_SRC;
        LNV_CHECK_OK(lnv_gpu_texture_create(dev, &td, NULL, &rt));
        bd_rb.byte_size = 256u * 64u;
        bd_rb.usage = LNV_GPU_BUFFER_COPY_DST;
        bd_rb.memory = LNV_GPU_MEMORY_READBACK;
        LNV_CHECK_OK(lnv_gpu_buffer_create(dev, &bd_rb, NULL, &rb));

        id = lnv_icon_desc_default();
        id.kind = LNV_ICON_BITMAP;
        id.rgba8_pixels = big_px;
        id.width = 256u;
        id.height = 256u;
        for (i = 0u; i < 200u; ++i) {
            char nm[32];
            uint32_t p;
            uint8_t g = (i == 199u) ? 255u : 0u;
            uint8_t rr = (i == 199u) ? 0u : 255u;
            for (p = 0u; p < 256u * 256u; ++p) {
                big_px[p * 4u + 0u] = rr;
                big_px[p * 4u + 1u] = g;
                big_px[p * 4u + 2u] = 0u;
                big_px[p * 4u + 3u] = 255u;
            }
            (void)snprintf(nm, sizeof(nm), "big.%u", (unsigned)i);
            LNV_CHECK_OK(lnv_ui_icon_register(ui2, nm, &id));
        }

        LNV_CHECK_OK(lnv_node_create(ui2, LNV_WIDGET_ICON, &ic));
        LNV_CHECK_OK(lnv_node_set_float(ui2, ic, LNV_PROP_ICON_SIZE, 64.0f));
        LNV_CHECK_OK(lnv_node_set_string(ui2, ic, LNV_PROP_ICON_NAME, "big.199"));
        LNV_CHECK_OK(lnv_node_append(ui2, lnv_ui_root(ui2), ic));

        wb_draw_one_frame_(dev, r2d, ui2, rt, 0LL);
        LNV_CHECK(wb_read_px_(dev, rt, rb, 256u, 32u, 32u, px));
        LNV_CHECK(px[1] > 200u && px[0] < 40u && px[2] < 40u);

        ad = lnv_render2d_image_desc_default();
        ad.width = 64u;
        ad.height = 64u;
        ad.format = LNV_RENDER2D_IMAGE_RGBA8;
        ad.pixels = big_px;
        ad.row_pitch = 64u * 4u;
        LNV_CHECK_OK(lnv_render2d_image_create(r2d, &ad, &app_img));
        lnv_render2d_image_destroy(r2d, app_img);

        lnv_gpu_buffer_destroy(dev, rb);
        lnv_gpu_texture_destroy(dev, rt);
        lnv_ui_destroy(ui2);
        lnv_render2d_destroy(r2d);
        lnv_free(lnv_context_allocator(env.ctx), big_px, big_sz, 1u);
        lnv_gpu_device_destroy(dev);
    }

    wb_env_destroy_(&env);
}

static void test_wb_r75_menu_text_m5_m8_and_ime(void)
{
    WbTestEnv_ env;
    LnvNode tf = {0u}, btn = {0u}, menu = {0u}, item = {0u};
    LnvCommandDesc d;
    LnvCommand c_save = {0u};
    WbExecRec_ r_save;
    WbTextLog_ tlog;
    LnvKeyChord ch;
    LnvValue cv;
    int64_t ts = 10 * LNV_NS_PER_MS;

    LNV_CHECK(wb_env_init_(&env, false));
    LNV_CHECK_OK(lnv_ui_register_builtin_widgets(env.ui, LNV_WIDGETS_EXTENDED));
    wb_focus_window_(env.ui, true, ts);

    LNV_CHECK_OK(lnv_node_create(env.ui, LNV_WIDGET_TEXT_FIELD, &tf));
    LNV_CHECK_OK(lnv_node_append(env.ui, lnv_ui_root(env.ui), tf));
    LNV_CHECK_OK(lnv_node_create(env.ui, LNV_WIDGET_BUTTON, &btn));
    LNV_CHECK_OK(lnv_node_set_bool(env.ui, btn, LNV_PROP_FOCUSABLE, true));
    LNV_CHECK_OK(lnv_node_append(env.ui, lnv_ui_root(env.ui), btn));

    memset(&r_save, 0, sizeof(r_save));
    d = lnv_command_desc_default();
    d.name = "file.save";
    d.label = "Save";
    d.shortcut.key = (LnvKey)'s';
    d.shortcut.mods = LNV_MOD_CTRL;
    d.execute = wb_rec_exec_;
    d.user = &r_save;
    LNV_CHECK_OK(lnv_ui_command_create(env.ui, &d, &c_save));

    /* Blocker #5a: real MenuItem displayed shortcut text for default, rebind, unbind, two-chord. */
    LNV_CHECK_OK(lnv_node_create(env.ui, LNV_WIDGET_MENU, &menu));
    LNV_CHECK_OK(lnv_node_create(env.ui, LNV_WIDGET_MENU_ITEM, &item));
    memset(&cv, 0, sizeof(cv));
    cv.type = LNV_VALUE_COMMAND;
    cv.u.command = c_save;
    LNV_CHECK_OK(lnv_node_set(env.ui, item, LNV_PROP_COMMAND, &cv));
    LNV_CHECK_OK(lnv_node_append(env.ui, menu, item));
    LNV_CHECK_OK(lnv_node_append(env.ui, lnv_ui_root(env.ui), menu));

    wb_pump_frame_(env.ui, ts);
    LNV_CHECK(strcmp(lnv_wmenu_item_displayed_shortcut_(env.ui, item), "Ctrl+S") == 0);

    memset(&ch, 0, sizeof(ch));
    ch.first.key = (LnvKey)'d'; ch.first.mods = LNV_MOD_CTRL;
    LNV_CHECK_OK(lnv_ui_keymap_set_user(env.ui, "file.save", &ch, 1u));
    ts += 10 * LNV_NS_PER_MS;
    wb_pump_frame_(env.ui, ts);
    LNV_CHECK(strcmp(lnv_wmenu_item_displayed_shortcut_(env.ui, item), "Ctrl+D") == 0);

    LNV_CHECK_OK(lnv_ui_keymap_set_user(env.ui, "file.save", NULL, 0u));
    ts += 10 * LNV_NS_PER_MS;
    wb_pump_frame_(env.ui, ts);
    LNV_CHECK(strcmp(lnv_wmenu_item_displayed_shortcut_(env.ui, item), "") == 0);

    memset(&ch, 0, sizeof(ch));
    ch.first.key = (LnvKey)'k'; ch.first.mods = LNV_MOD_CTRL;
    ch.second.key = (LnvKey)'c'; ch.second.mods = LNV_MOD_CTRL;
    LNV_CHECK_OK(lnv_ui_keymap_set_user(env.ui, "file.save", &ch, 1u));
    ts += 10 * LNV_NS_PER_MS;
    wb_pump_frame_(env.ui, ts);
    LNV_CHECK(strcmp(lnv_wmenu_item_displayed_shortcut_(env.ui, item), "Ctrl+K, Ctrl+C") == 0);

    LNV_CHECK_OK(lnv_ui_keymap_reset_user(env.ui, "file.save"));

    /* Blocker #5b: IME composing actively blocks shortcut until composition ends. */
    LNV_CHECK_OK(lnv_node_focus(env.ui, tf, LNV_FOCUS_PROGRAM));
    ts += 10 * LNV_NS_PER_MS;
    wb_pump_frame_(env.ui, ts);
    r_save.count = 0u;
    {
        LnvEvent ed;
        memset(&ed, 0, sizeof(ed));
        ed.type = LNV_EVENT_TEXT_EDITING;
        ed.timestamp_ns = ts;
        ed.u.editing.text = "ni";
        LNV_CHECK_OK(lnv_ui_push_event(env.ui, &ed));
        wb_pump_frame_(env.ui, ts);
        wb_push_key_(env.ui, (LnvKey)'s', LNV_MOD_CTRL, 0u, ts + 5 * LNV_NS_PER_MS);
        wb_pump_frame_(env.ui, ts + 5 * LNV_NS_PER_MS);
        LNV_CHECK_EQ_U64(r_save.count, 0u);
        ed.u.editing.text = "";
        ed.timestamp_ns = ts + 10 * LNV_NS_PER_MS;
        LNV_CHECK_OK(lnv_ui_push_event(env.ui, &ed));
        wb_pump_frame_(env.ui, ts + 10 * LNV_NS_PER_MS);
        wb_push_key_(env.ui, (LnvKey)'s', LNV_MOD_CTRL, 0u, ts + 15 * LNV_NS_PER_MS);
        wb_pump_frame_(env.ui, ts + 15 * LNV_NS_PER_MS);
        ts += 20 * LNV_NS_PER_MS;
        LNV_CHECK_EQ_U64(r_save.count, 1u);
    }

    /* M5: composition on tf -> focus btn -> return to same tf -> Ctrl+S MUST fire (session gen changed). */
    r_save.count = 0u;
    ts += 50 * LNV_NS_PER_MS;
    {
        LnvEvent ed;
        memset(&ed, 0, sizeof(ed));
        ed.type = LNV_EVENT_TEXT_EDITING;
        ed.timestamp_ns = ts;
        ed.u.editing.text = "ni";
        LNV_CHECK_OK(lnv_ui_push_native_event_viewport_for_app_(env.ui, LNV_VIEWPORT_MAIN, &ed));
        wb_pump_frame_(env.ui, ts);
        LNV_CHECK_OK(lnv_node_focus(env.ui, btn, LNV_FOCUS_PROGRAM));
        wb_pump_frame_(env.ui, ts + 10 * LNV_NS_PER_MS);
        LNV_CHECK_OK(lnv_node_focus(env.ui, tf, LNV_FOCUS_PROGRAM));
        wb_pump_frame_(env.ui, ts + 20 * LNV_NS_PER_MS);
        wb_push_key_(env.ui, (LnvKey)'s', LNV_MOD_CTRL, 0u, ts + 30 * LNV_NS_PER_MS);
        wb_pump_frame_(env.ui, ts + 30 * LNV_NS_PER_MS);
        LNV_CHECK_EQ_U64(r_save.count, 1u);
    }

    /* M8: timestamp_ns == 0: KEY_UP must clear text suppression so subsequent TEXT_INPUT delivers. */
    wb_set_text_tf_(env.ui, tf, "");
    memset(&ch, 0, sizeof(ch));
    ch.first.key = (LnvKey)'k'; ch.first.mods = LNV_MOD_CTRL;
    ch.second.key = (LnvKey)'c'; ch.second.mods = LNV_MOD_CTRL;
    LNV_CHECK_OK(lnv_ui_keymap_set_user(env.ui, "file.save", &ch, 1u));
    r_save.count = 0u;
    wb_push_key_rep_(env.ui, (LnvKey)'k', LNV_MOD_CTRL, 0u, false, 0);
    wb_push_key_rep_(env.ui, (LnvKey)'c', LNV_MOD_CTRL, 0u, false, 0);
    wb_push_key_up_(env.ui, (LnvKey)'c', LNV_MOD_CTRL, 0u, 0);
    wb_pump_frame_(env.ui, ts + 40 * LNV_NS_PER_MS);
    LNV_CHECK_EQ_U64(r_save.count, 1u);
    wb_push_text_(env.ui, "X", 0);
    wb_pump_frame_(env.ui, ts + 50 * LNV_NS_PER_MS);
    LNV_CHECK(strcmp(wb_get_text_(env.ui, tf), "X") == 0);
    (void)tlog;

    wb_env_destroy_(&env);
}

/* ==== Round 079 follow-ups (PR #421 3rd re-review #1-#7 + N5/N7/N9/N14/N16/P9/P10) ==== */

typedef struct Wb79CancelCtx_ {
    LnvNode move_to;
    uint32_t cancel_count;
} Wb79CancelCtx_;

static void wb79_cancel_cb_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    Wb79CancelCtx_ *c = (Wb79CancelCtx_ *)user;
    LNV_UNUSED(ev);
    c->cancel_count++;
    if (c->move_to.id != 0u) {
        (void)lnv_node_focus(ui, c->move_to, LNV_FOCUS_PROGRAM);
    }
}

typedef struct Wb79LogCtx_ {
    uint32_t error_count;
} Wb79LogCtx_;

static void wb79_log_sink_(void *user, const LnvLogRecord *rec)
{
    Wb79LogCtx_ *lc = (Wb79LogCtx_ *)user;
    if (rec != NULL && rec->level >= LNV_LOG_ERROR) {
        lc->error_count++;
    }
}

static void wb79_focus_exec_(LnvUi *ui, LnvCommand cmd, void *user)
{
    LNV_UNUSED(cmd);
    LNV_CHECK_OK(lnv_node_focus(ui, *(const LnvNode *)user, LNV_FOCUS_PROGRAM));
}

static void test_wb_r79_followups(void)
{
    WbTestEnv_ env;
    LnvNode tf1 = {0u}, tf2 = {0u}, btn = {0u};
    LnvCommand c_cut = {0u}, c_save = {0u}, c_a = {0u}, c_b = {0u};
    WbExecRec_ r_cut = {{0u}, 0u}, r_save = {{0u}, 0u};
    LnvCommandDesc cd;
    LnvKeyChord ch;
    int64_t ts = 1000 * LNV_NS_PER_MS;

    LNV_CHECK(wb_env_init_(&env, false));
    LNV_CHECK_OK(lnv_ui_register_builtin_widgets(env.ui, LNV_WIDGETS_EXTENDED | LNV_WIDGETS_PRO));
    LNV_CHECK_OK(lnv_node_create(env.ui, LNV_WIDGET_TEXT_FIELD, &tf1));
    LNV_CHECK_OK(lnv_node_create(env.ui, LNV_WIDGET_TEXT_FIELD, &tf2));
    LNV_CHECK_OK(lnv_node_create(env.ui, LNV_WIDGET_BUTTON, &btn));
    LNV_CHECK_OK(lnv_node_append(env.ui, lnv_ui_root(env.ui), tf1));
    LNV_CHECK_OK(lnv_node_append(env.ui, lnv_ui_root(env.ui), tf2));
    LNV_CHECK_OK(lnv_node_append(env.ui, lnv_ui_root(env.ui), btn));

    cd = lnv_command_desc_default();
    cd.name = "ed.cut"; cd.label = "Cut"; cd.execute = wb_rec_exec_; cd.user = &r_cut;
    LNV_CHECK_OK(lnv_ui_command_create(env.ui, &cd, &c_cut));
    cd.name = "file.sv"; cd.label = "Save"; cd.shortcut.key = (LnvKey)'s'; cd.shortcut.mods = LNV_MOD_CTRL;
    cd.execute = wb_rec_exec_; cd.user = &r_save;
    LNV_CHECK_OK(lnv_ui_command_create(env.ui, &cd, &c_save));

    /* #1: Modifier press while holding chord second stroke must NOT clear repeat suppression. */
    memset(&ch, 0, sizeof(ch));
    ch.first.key = (LnvKey)'k'; ch.first.mods = LNV_MOD_CTRL;
    ch.second.key = (LnvKey)'x'; ch.second.mods = LNV_MOD_CTRL;
    LNV_CHECK_OK(lnv_ui_keymap_set_user(env.ui, "ed.cut", &ch, 1u));
    wb_set_text_tf_(env.ui, tf1, "hello");
    LNV_CHECK_OK(lnv_node_focus(env.ui, tf1, LNV_FOCUS_PROGRAM));
    wb_pump_frame_(env.ui, ts);
    wb_push_key_rep_(env.ui, (LnvKey)'k', LNV_MOD_CTRL, 0u, false, ts);
    wb_push_key_rep_(env.ui, (LnvKey)'x', LNV_MOD_CTRL, 0u, false, ts + 5 * LNV_NS_PER_MS);
    wb_push_key_rep_(env.ui, LNV_KEY_UNKNOWN, LNV_MOD_SHIFT, LNV_SCANCODE_LSHIFT, false, ts + 8 * LNV_NS_PER_MS);
    wb_push_key_rep_(env.ui, (LnvKey)'x', 0u, 0u, true, ts + 12 * LNV_NS_PER_MS);
    wb_push_text_(env.ui, "x", ts + 12 * LNV_NS_PER_MS);
    wb_pump_frame_(env.ui, ts + 15 * LNV_NS_PER_MS);
    LNV_CHECK_EQ_U64(r_cut.count, 1u);
    LNV_CHECK(strcmp(wb_get_text_(env.ui, tf1), "hello") == 0);

    /* #2: Suppression MUST end on release + fresh press (so Backspace repeats normally afterwards). */
    ts += 100 * LNV_NS_PER_MS;
    memset(&ch, 0, sizeof(ch));
    ch.first.key = (LnvKey)'k'; ch.first.mods = LNV_MOD_CTRL;
    ch.second.key = LNV_KEY_BACKSPACE; ch.second.mods = 0u;
    LNV_CHECK_OK(lnv_ui_keymap_set_user(env.ui, "ed.cut", &ch, 1u));
    wb_set_text_tf_(env.ui, tf1, "ABCD");
    wb_pump_frame_(env.ui, ts);
    r_cut.count = 0u;
    wb_push_key_rep_(env.ui, LNV_KEY_END, 0u, 0u, false, ts);
    wb_push_key_rep_(env.ui, (LnvKey)'k', LNV_MOD_CTRL, 0u, false, ts + 2 * LNV_NS_PER_MS);
    wb_push_key_rep_(env.ui, LNV_KEY_BACKSPACE, 0u, 0u, false, ts + 5 * LNV_NS_PER_MS);
    wb_push_key_up_(env.ui, LNV_KEY_BACKSPACE, 0u, 0u, ts + 10 * LNV_NS_PER_MS);
    wb_push_key_rep_(env.ui, LNV_KEY_BACKSPACE, 0u, 0u, false, ts + 15 * LNV_NS_PER_MS);
    wb_push_key_rep_(env.ui, LNV_KEY_BACKSPACE, 0u, 0u, true, ts + 20 * LNV_NS_PER_MS);
    wb_pump_frame_(env.ui, ts + 25 * LNV_NS_PER_MS);
    LNV_CHECK_EQ_U64(r_cut.count, 1u);
    LNV_CHECK(strcmp(wb_get_text_(env.ui, tf1), "AB") == 0);

    /* #3: Open popup Menu updates BOTH shortcut label AND measured width when keymap changes. */
    {
        LnvNode menu = {0u}, item = {0u};
        LnvValue cv;
        float w_short, w_long;
        ts += 100 * LNV_NS_PER_MS;
        LNV_CHECK_OK(lnv_node_create(env.ui, LNV_WIDGET_MENU, &menu));
        LNV_CHECK_OK(lnv_node_create(env.ui, LNV_WIDGET_MENU_ITEM, &item));
        LNV_CHECK_OK(lnv_node_set_string(env.ui, item, LNV_PROP_TEXT, "Save"));
        memset(&cv, 0, sizeof(cv));
        cv.type = LNV_VALUE_COMMAND;
        cv.u.command = c_save;
        LNV_CHECK_OK(lnv_node_set(env.ui, item, LNV_PROP_COMMAND, &cv));
        LNV_CHECK_OK(lnv_node_append(env.ui, menu, item));
        LNV_CHECK_OK(lnv_menu_open(env.ui, menu, (LnvNode){0u}, 0u, lnv_vec2(10.0f, 10.0f)));
        wb_pump_frame_(env.ui, ts);
        w_short = lnv_node_window_bounds(env.ui, menu).w;
        memset(&ch, 0, sizeof(ch));
        ch.first.key = (LnvKey)'k'; ch.first.mods = LNV_MOD_CTRL | LNV_MOD_SHIFT | LNV_MOD_ALT;
        ch.second.key = (LnvKey)'m'; ch.second.mods = LNV_MOD_CTRL | LNV_MOD_SHIFT | LNV_MOD_ALT;
        LNV_CHECK_OK(lnv_ui_keymap_set_user(env.ui, "file.sv", &ch, 1u));
        ts += 10 * LNV_NS_PER_MS;
        wb_pump_frame_(env.ui, ts);
        w_long = lnv_node_window_bounds(env.ui, menu).w;
        LNV_CHECK(strcmp(lnv_wmenu_item_displayed_shortcut_(env.ui, item),
                         "Ctrl+Alt+Shift+K, Ctrl+Alt+Shift+M") == 0);
        LNV_CHECK(w_long > w_short + 20.0f);
        lnv_menu_close(env.ui, menu);
        lnv_node_destroy(env.ui, menu);
        LNV_CHECK_OK(lnv_ui_keymap_reset_user(env.ui, "file.sv"));
    }

    /* #7: CANCELLED callback moving focus must route the triggering key to the NEW focused node. */
    {
        Wb79CancelCtx_ cc;
        LnvSubscription csub = {0u};
        memset(&cc, 0, sizeof(cc));
        cc.move_to = tf2;
        ts += 200 * LNV_NS_PER_MS;
        wb_set_text_tf_(env.ui, tf1, "AB");
        wb_set_text_tf_(env.ui, tf2, "XY");
        LNV_CHECK_OK(lnv_node_focus(env.ui, tf2, LNV_FOCUS_PROGRAM));
        wb_push_key_rep_(env.ui, LNV_KEY_END, 0u, 0u, false, ts);
        wb_pump_frame_(env.ui, ts);
        ts += 10 * LNV_NS_PER_MS;
        LNV_CHECK_OK(lnv_node_focus(env.ui, tf1, LNV_FOCUS_PROGRAM));
        LNV_CHECK_OK(lnv_ui_keymap_set_chord_timeout_ms(env.ui, 200u));
        LNV_CHECK_OK(lnv_node_on(env.ui, lnv_ui_root(env.ui), LNV_UI_EVENT_KEY_CHORD_CANCELLED,
                                 LNV_ROUTING_DIRECT, wb79_cancel_cb_, &cc, &csub));
        wb_pump_frame_(env.ui, ts);
        wb_push_key_rep_(env.ui, (LnvKey)'k', LNV_MOD_CTRL, 0u, false, ts);
        wb_pump_frame_(env.ui, ts);
        /* Advance past 200 ms deadline and push Backspace -> triggers CANCELLED which focuses tf2. */
        ts += 250 * LNV_NS_PER_MS;
        wb_push_key_rep_(env.ui, LNV_KEY_BACKSPACE, 0u, 0u, false, ts);
        wb_pump_frame_(env.ui, ts);
        LNV_CHECK_EQ_U64(cc.cancel_count, 1u);
        LNV_CHECK(strcmp(wb_get_text_(env.ui, tf1), "AB") == 0);
        LNV_CHECK(strcmp(wb_get_text_(env.ui, tf2), "X") == 0);
        LNV_CHECK_OK(lnv_ui_keymap_set_chord_timeout_ms(env.ui, 1500u));
        cc.move_to.id = 0u;
    }

    /* N5: IME composition node destroyed -> composing cleared, shortcut fires. */
    {
        LnvNode tmp_tf = {0u};
        ts += 200 * LNV_NS_PER_MS;
        r_save.count = 0u;
        LNV_CHECK_OK(lnv_node_create(env.ui, LNV_WIDGET_TEXT_FIELD, &tmp_tf));
        LNV_CHECK_OK(lnv_node_append(env.ui, lnv_ui_root(env.ui), tmp_tf));
        LNV_CHECK_OK(lnv_node_focus(env.ui, tmp_tf, LNV_FOCUS_PROGRAM));
        wb_pump_frame_(env.ui, ts);
        wb_push_editing_(env.ui, "ni", ts);
        wb_pump_frame_(env.ui, ts);
        lnv_node_destroy(env.ui, tmp_tf);
        LNV_CHECK_OK(lnv_node_focus(env.ui, btn, LNV_FOCUS_PROGRAM));
        wb_pump_frame_(env.ui, ts + 10 * LNV_NS_PER_MS);
        wb_push_key_(env.ui, (LnvKey)'s', LNV_MOD_CTRL, 0u, ts + 15 * LNV_NS_PER_MS);
        wb_pump_frame_(env.ui, ts + 15 * LNV_NS_PER_MS);
        ts += 20 * LNV_NS_PER_MS;
        LNV_CHECK_EQ_U64(r_save.count, 1u);
    }

    /* N7: TEXT_INPUT arriving > 50 ms after suppressed chord MUST be delivered. */
    {
        ts += 200 * LNV_NS_PER_MS;
        memset(&ch, 0, sizeof(ch));
        ch.first.key = (LnvKey)'k'; ch.first.mods = LNV_MOD_CTRL;
        ch.second.key = (LnvKey)'c'; ch.second.mods = LNV_MOD_CTRL;
        LNV_CHECK_OK(lnv_ui_keymap_set_user(env.ui, "file.sv", &ch, 1u));
        wb_set_text_tf_(env.ui, tf1, "");
        LNV_CHECK_OK(lnv_node_focus(env.ui, tf1, LNV_FOCUS_PROGRAM));
        wb_pump_frame_(env.ui, ts);
        wb_push_key_rep_(env.ui, (LnvKey)'k', LNV_MOD_CTRL, 0u, false, ts);
        wb_push_key_rep_(env.ui, (LnvKey)'c', LNV_MOD_CTRL, 0u, false, ts + 5 * LNV_NS_PER_MS);
        wb_push_text_(env.ui, "Z", ts + 70 * LNV_NS_PER_MS);
        wb_pump_frame_(env.ui, ts + 75 * LNV_NS_PER_MS);
        LNV_CHECK(strcmp(wb_get_text_(env.ui, tf1), "Z") == 0);
    }

    /* A chord that jumps to a search box: its second key must not be typed there, held down or not. */
    {
        LnvCommand c_find = {0u};
        ts += 200 * LNV_NS_PER_MS;
        wb_set_text_tf_(env.ui, tf2, "");
        cd = lnv_command_desc_default();
        cd.name = "ed.find"; cd.label = "Find"; cd.execute = wb79_focus_exec_; cd.user = &tf2;
        LNV_CHECK_OK(lnv_ui_command_create(env.ui, &cd, &c_find));
        memset(&ch, 0, sizeof(ch));
        ch.first.key = (LnvKey)'k'; ch.first.mods = LNV_MOD_CTRL;
        ch.second.key = (LnvKey)'f';
        LNV_CHECK_OK(lnv_ui_keymap_set_user(env.ui, "ed.find", &ch, 1u));
        LNV_CHECK_OK(lnv_node_focus(env.ui, tf1, LNV_FOCUS_PROGRAM));
        wb_pump_frame_(env.ui, ts);
        wb_push_key_rep_(env.ui, (LnvKey)'k', LNV_MOD_CTRL, 0u, false, ts);
        wb_push_key_rep_(env.ui, (LnvKey)'f', 0u, 0u, false, ts + 2 * LNV_NS_PER_MS);
        wb_push_text_(env.ui, "f", ts + 2 * LNV_NS_PER_MS);
        wb_push_key_rep_(env.ui, (LnvKey)'f', 0u, 0u, true, ts + 40 * LNV_NS_PER_MS);
        wb_push_text_(env.ui, "f", ts + 40 * LNV_NS_PER_MS);
        wb_pump_frame_(env.ui, ts + 45 * LNV_NS_PER_MS);
        LNV_CHECK_EQ_U64(lnv_ui_focused(env.ui).id, tf2.id);
        LNV_CHECK(strcmp(wb_get_text_(env.ui, tf2), "") == 0);
        wb_push_key_up_(env.ui, (LnvKey)'f', 0u, 0u, ts + 50 * LNV_NS_PER_MS);
        wb_push_key_rep_(env.ui, (LnvKey)'f', 0u, 0u, false, ts + 60 * LNV_NS_PER_MS);
        wb_push_text_(env.ui, "f", ts + 60 * LNV_NS_PER_MS);
        wb_pump_frame_(env.ui, ts + 65 * LNV_NS_PER_MS);
        LNV_CHECK(strcmp(wb_get_text_(env.ui, tf2), "f") == 0);
    }

    /* N14: The window losing focus ends text suppression at once. */
    {
        ts += 200 * LNV_NS_PER_MS;
        wb_set_text_tf_(env.ui, tf2, "");
        LNV_CHECK_OK(lnv_node_focus(env.ui, tf1, LNV_FOCUS_PROGRAM));
        wb_pump_frame_(env.ui, ts);
        wb_push_key_rep_(env.ui, (LnvKey)'k', LNV_MOD_CTRL, 0u, false, ts);
        wb_push_key_rep_(env.ui, (LnvKey)'c', LNV_MOD_CTRL, 0u, false, ts + 2 * LNV_NS_PER_MS);
        wb_pump_frame_(env.ui, ts + 3 * LNV_NS_PER_MS);
        LNV_CHECK_OK(lnv_node_focus(env.ui, tf2, LNV_FOCUS_PROGRAM));
        wb_focus_window_(env.ui, false, ts + 4 * LNV_NS_PER_MS);
        wb_focus_window_(env.ui, true, ts + 4 * LNV_NS_PER_MS);
        wb_push_text_(env.ui, "Q", ts + 4 * LNV_NS_PER_MS);
        wb_pump_frame_(env.ui, ts + 6 * LNV_NS_PER_MS);
        LNV_CHECK(strcmp(wb_get_text_(env.ui, tf2), "Q") == 0);
    }

    /* N16: Same-length distinct command names compare full bytes (not just length). */
    {
        LnvKeyChord ca, cb, eff[4];
        uint32_t cnt = 0u;
        LnvKeybindingOrigin orig = LNV_KEYBINDING_DEFAULT;
        cd = lnv_command_desc_default();
        cd.name = "cmd.ab"; cd.label = "AB"; cd.execute = wb_noop_exec_;
        LNV_CHECK_OK(lnv_ui_command_create(env.ui, &cd, &c_a));
        cd.name = "cmd.cd"; cd.label = "CD"; cd.execute = wb_noop_exec_;
        LNV_CHECK_OK(lnv_ui_command_create(env.ui, &cd, &c_b));
        memset(&ca, 0, sizeof(ca)); memset(&cb, 0, sizeof(cb));
        ca.first.key = (LnvKey)'1'; ca.first.mods = LNV_MOD_CTRL;
        cb.first.key = (LnvKey)'2'; cb.first.mods = LNV_MOD_CTRL;
        LNV_CHECK_OK(lnv_ui_keymap_set_user(env.ui, "cmd.ab", &ca, 1u));
        LNV_CHECK_OK(lnv_ui_keymap_set_user(env.ui, "cmd.cd", &cb, 1u));
        LNV_CHECK_OK(lnv_ui_keymap_get_effective(env.ui, "cmd.ab", (LnvNode){0u}, eff, 4u, &cnt, &orig));
        LNV_CHECK_EQ_U64(cnt, 1u);
        LNV_CHECK_EQ_U64(eff[0].first.key, (LnvKey)'1');
        LNV_CHECK_OK(lnv_ui_keymap_get_effective(env.ui, "cmd.cd", (LnvNode){0u}, eff, 4u, &cnt, &orig));
        LNV_CHECK_EQ_U64(cnt, 1u);
        LNV_CHECK_EQ_U64(eff[0].first.key, (LnvKey)'2');
    }

    wb_env_destroy_(&env);

    /* GPU tests for #4 (eviction), #5 (no log spam), #6 (vector->bitmap & builtin chevron), P9, P10, N9. */
    {
        Wb79LogCtx_ lctx;
        LnvLogSink sink;
        LnvContextDesc ctxd;
        LnvContext *gctx = NULL;
        LnvGpuDeviceDesc gdd = lnv_gpu_device_desc_default();
        LnvGpuDevice *dev = NULL;
        LnvRender2DDesc rdesc = lnv_render2d_desc_default();
        LnvRender2D *r2d = NULL;
        LnvUiDesc ud;
        LnvUi *ui = NULL;
        LnvGpuTextureDesc td = lnv_gpu_texture_desc_default();
        LnvGpuTexture rt = {0u};
        LnvGpuBufferDesc bd = lnv_gpu_buffer_desc_default();
        LnvGpuBuffer rb = {0u};
        LnvNode ic = {0u}, cb_node = {0u};
        uint8_t big_px[256u * 256u * 4u];
        uint8_t small_px[4u * 4u * 4u];
        uint8_t out_px[4];
        LnvIconDesc id;
        uint32_t i;

        memset(&lctx, 0, sizeof(lctx));
        memset(&sink, 0, sizeof(sink));
        sink.size = (uint32_t)sizeof(sink);
        sink.write = wb79_log_sink_;
        sink.user = &lctx;
        sink.min_level = LNV_LOG_ERROR;
        ctxd = lnv_context_desc_default();
        ctxd.log = &sink;
        LNV_CHECK_OK(lnv_context_create(&ctxd, &gctx));
#if defined(__APPLE__)
        gdd.flags = 0u;
#else
        gdd.flags = LNV_GPU_DEVICE_SOFTWARE;
#endif
        if (lnv_gpu_device_create(gctx, &gdd, &dev) != LNV_OK || dev == NULL) {
            lnv_context_destroy(gctx);
            return;
        }
        LNV_CHECK_OK(lnv_render2d_create(dev, &rdesc, &r2d));
        ud = lnv_ui_desc_default();
        ud.render2d = r2d;
        LNV_CHECK_OK(lnv_ui_create(gctx, &ud, &ui));
        LNV_CHECK_OK(lnv_ui_register_builtin_widgets(
            ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED | LNV_WIDGETS_PRO));
        td.width = 64u; td.height = 64u;
        td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
        td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_SAMPLED | LNV_GPU_TEXTURE_COPY_SRC;
        LNV_CHECK_OK(lnv_gpu_texture_create(dev, &td, NULL, &rt));
        bd.byte_size = 256u * 64u;
        bd.usage = LNV_GPU_BUFFER_COPY_DST;
        bd.memory = LNV_GPU_MEMORY_READBACK;
        LNV_CHECK_OK(lnv_gpu_buffer_create(dev, &bd, NULL, &rb));

        LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_ICON, &ic));
        LNV_CHECK_OK(lnv_node_set_float(ui, ic, LNV_PROP_ICON_SIZE, 64.0f));
        LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), ic));

        for (i = 0u; i < 4u * 4u; ++i) {
            small_px[i * 4u + 0u] = 20u; small_px[i * 4u + 1u] = 220u;
            small_px[i * 4u + 2u] = 40u; small_px[i * 4u + 3u] = 255u;
        }

        /* #4: 28 distinct 256x256 icons cycled through one Icon widget must evict unused ones & succeed! */
        for (i = 0u; i < 28u; ++i) {
            char nm[32];
            uint32_t p;
            uint8_t cr = (uint8_t)(i == 27u ? 240u : 20u + (i * 7u) % 200u);
            uint8_t cg = (uint8_t)(i == 27u ? 10u : 40u);
            uint8_t cb_v = (uint8_t)(i == 27u ? 10u : 200u);
            for (p = 0u; p < 256u * 256u; ++p) {
                big_px[p * 4u + 0u] = cr; big_px[p * 4u + 1u] = cg;
                big_px[p * 4u + 2u] = cb_v; big_px[p * 4u + 3u] = 255u;
            }
            (void)snprintf(nm, sizeof(nm), "big.%u", (unsigned)i);
            id = lnv_icon_desc_default();
            id.kind = LNV_ICON_BITMAP;
            id.rgba8_pixels = big_px;
            id.width = 256u; id.height = 256u;
            LNV_CHECK_OK(lnv_ui_icon_register(ui, nm, &id));
            LNV_CHECK_OK(lnv_node_set_string(ui, ic, LNV_PROP_ICON_NAME, nm));
            wb_draw_one_frame_(dev, r2d, ui, rt, (int64_t)i * 16 * LNV_NS_PER_MS);
        }
        LNV_CHECK(wb_read_px_(dev, rt, rb, 256u, 32u, 32u, out_px));
        LNV_CHECK(out_px[0] > 200u && out_px[1] < 40u && out_px[2] < 40u);

        /* #4b: App's own 256x256 image creation must succeed after stale icon eviction. */
        {
            LnvRender2DImage app_img = {0u};
            LnvRender2DImageDesc ad = lnv_render2d_image_desc_default();
            ad.width = 256u; ad.height = 256u;
            ad.format = LNV_RENDER2D_IMAGE_RGBA8;
            ad.pixels = big_px; ad.row_pitch = 256u * 4u;
            LNV_CHECK_OK(lnv_render2d_image_create(r2d, &ad, &app_img));
            lnv_render2d_image_destroy(r2d, app_img);
        }

        /* #5 + P9: Fill atlas so a giant icon fails, verify no per-frame log spam AND small icon still draws! */
        {
            LnvNode row = {0u}, ic_fail = {0u}, ic_ok = {0u};
            LnvRender2DImage hold[28];
            uint32_t hcnt = 0u, errs_after_first = 0u;
            LnvRender2DImageDesc hd = lnv_render2d_image_desc_default();
            hd.width = 256u; hd.height = 256u;
            hd.format = LNV_RENDER2D_IMAGE_RGBA8;
            hd.pixels = big_px; hd.row_pitch = 256u * 4u;
            while (hcnt < 28u && lnv_render2d_image_create(r2d, &hd, &hold[hcnt]) == LNV_OK) {
                hcnt++;
            }
            lnv_node_destroy(ui, ic);
            LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_ROW, &row));
            LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_ICON, &ic_fail));
            LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_ICON, &ic_ok));
            LNV_CHECK_OK(lnv_node_set_float(ui, ic_fail, LNV_PROP_ICON_SIZE, 16.0f));
            LNV_CHECK_OK(lnv_node_set_float(ui, ic_ok, LNV_PROP_ICON_SIZE, 48.0f));
            id = lnv_icon_desc_default();
            id.kind = LNV_ICON_BITMAP; id.rgba8_pixels = big_px; id.width = 256u; id.height = 256u;
            LNV_CHECK_OK(lnv_ui_icon_register(ui, "fail.big", &id));
            id.rgba8_pixels = small_px; id.width = 4u; id.height = 4u;
            LNV_CHECK_OK(lnv_ui_icon_register(ui, "ok.small", &id));
            LNV_CHECK_OK(lnv_node_set_string(ui, ic_fail, LNV_PROP_ICON_NAME, "fail.big"));
            LNV_CHECK_OK(lnv_node_set_string(ui, ic_ok, LNV_PROP_ICON_NAME, "ok.small"));
            LNV_CHECK_OK(lnv_node_append(ui, row, ic_fail));
            LNV_CHECK_OK(lnv_node_append(ui, row, ic_ok));
            LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), row));

            wb_draw_one_frame_(dev, r2d, ui, rt, 600 * LNV_NS_PER_MS);
            errs_after_first = lctx.error_count;
            for (i = 0u; i < 8u; ++i) {
                wb_draw_one_frame_(dev, r2d, ui, rt, (620 + (int64_t)i * 16) * LNV_NS_PER_MS);
            }
            /* #5: ZERO extra error logs across 8 subsequent frames while failed icon waits. */
            LNV_CHECK_EQ_U64(lctx.error_count, errs_after_first);
            /* P9: small icon still drew green! */
            LNV_CHECK(wb_read_px_(dev, rt, rb, 256u, 36u, 24u, out_px));
            LNV_CHECK(out_px[1] > 180u && out_px[0] < 60u);

            while (hcnt > 0u) {
                lnv_render2d_image_destroy(r2d, hold[--hcnt]);
            }
            lnv_node_destroy(ui, row);
        }

        /* #6a: Replacing an active VECTOR icon with a same-name BITMAP icon draws bitmap on FIRST frame! */
        {
            LnvPathVerb verbs[5] = {LNV_PATH_MOVE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO, LNV_PATH_CLOSE};
            LnvVec2 pts[4] = {{0.0f, 0.0f}, {16.0f, 0.0f}, {16.0f, 16.0f}, {0.0f, 16.0f}};
            LnvPathData pd = {verbs, 5u, pts, 4u};
            uint8_t mag_px[4u * 4u * 4u];
            for (i = 0u; i < 16u; ++i) {
                mag_px[i * 4u + 0u] = 240u; mag_px[i * 4u + 1u] = 10u;
                mag_px[i * 4u + 2u] = 240u; mag_px[i * 4u + 3u] = 255u;
            }
            LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_ICON, &ic));
            LNV_CHECK_OK(lnv_node_set_float(ui, ic, LNV_PROP_ICON_SIZE, 64.0f));
            LNV_CHECK_OK(lnv_node_set_string(ui, ic, LNV_PROP_ICON_NAME, "swap.vb"));
            LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), ic));
            id = lnv_icon_desc_default();
            id.kind = LNV_ICON_VECTOR; id.path = &pd; id.viewbox_width = 16.0f; id.viewbox_height = 16.0f;
            LNV_CHECK_OK(lnv_ui_icon_register(ui, "swap.vb", &id));
            wb_draw_one_frame_(dev, r2d, ui, rt, 900 * LNV_NS_PER_MS);
            /* Replace vector with magenta bitmap */
            id = lnv_icon_desc_default();
            id.kind = LNV_ICON_BITMAP; id.rgba8_pixels = mag_px; id.width = 4u; id.height = 4u;
            LNV_CHECK_OK(lnv_ui_icon_register(ui, "swap.vb", &id));
            wb_draw_one_frame_(dev, r2d, ui, rt, 916 * LNV_NS_PER_MS);
            LNV_CHECK(wb_read_px_(dev, rt, rb, 256u, 32u, 32u, out_px));
            LNV_CHECK(out_px[0] > 200u && out_px[2] > 200u && out_px[1] < 40u);
        }

        /* #6b: Built-in chevron-down overridden by bitmap on ComboBox is marked needed in measure! */
        {
            uint8_t cyan_px[4u * 4u * 4u];
            for (i = 0u; i < 16u; ++i) {
                cyan_px[i * 4u + 0u] = 10u; cyan_px[i * 4u + 1u] = 240u;
                cyan_px[i * 4u + 2u] = 240u; cyan_px[i * 4u + 3u] = 255u;
            }
            lnv_node_destroy(ui, ic);
            LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_COMBO_BOX, &cb_node));
            LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), cb_node));
            id = lnv_icon_desc_default();
            id.kind = LNV_ICON_BITMAP; id.rgba8_pixels = cyan_px; id.width = 4u; id.height = 4u;
            LNV_CHECK_OK(lnv_ui_icon_register(ui, "chevron-down", &id));
            /* Before draw, measure + prepare_render MUST have cleared DIRTY_RENDER fallback need. */
            {
                LnvUiFrameInfo fi = lnv_ui_frame_info_default();
                LnvRender2DTarget tgt;
                LnvCanvas *canvas = NULL;
                fi.width = 64.0f; fi.height = 64.0f; fi.content_scale = 1.0f; fi.time_ns = 950 * LNV_NS_PER_MS;
                LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
                LNV_CHECK_OK(lnv_ui_update(ui));
                memset(&tgt, 0, sizeof(tgt));
                tgt.size = (uint32_t)sizeof(tgt); tgt.texture = rt; tgt.content_scale = 1.0f;
                tgt.load = LNV_GPU_LOAD_CLEAR; tgt.clear_color = lnv_color8(0u, 0u, 0u, 255u);
                LNV_CHECK_OK(lnv_gpu_begin_frame(dev, NULL));
                LNV_CHECK_OK(lnv_render2d_begin(r2d, &tgt, &canvas));
                LNV_CHECK_OK(lnv_ui_draw(ui, canvas));
                LNV_CHECK_OK(lnv_render2d_end(r2d, canvas, NULL));
                LNV_CHECK_OK(lnv_gpu_end_frame(dev));
                LNV_CHECK_OK(lnv_gpu_wait_idle(dev));
                /* Because chevron-down was pre-uploaded in prepare_render, draw() did NOT need fallback DIRTY_RENDER. */
                LNV_CHECK((ui->tree_dirty & LNV_UI_DIRTY_RENDER) == 0u);
            }
            lnv_node_destroy(ui, cb_node);
        }

        /* N9 + P10: Direct fallback upload in lnv_ui_icon_draw_ sets LNV_UI_DIRTY_RENDER and marks needed_gpu. */
        {
            LnvRender2DTarget tgt;
            LnvCanvas *canvas = NULL;
            id = lnv_icon_desc_default();
            id.kind = LNV_ICON_BITMAP; id.rgba8_pixels = small_px; id.width = 4u; id.height = 4u;
            LNV_CHECK_OK(lnv_ui_icon_register(ui, "direct.fb", &id));
            ui->tree_dirty &= ~LNV_UI_DIRTY_RENDER;
            memset(&tgt, 0, sizeof(tgt));
            tgt.size = (uint32_t)sizeof(tgt); tgt.texture = rt; tgt.content_scale = 1.0f;
            tgt.load = LNV_GPU_LOAD_CLEAR; tgt.clear_color = lnv_color8(0u, 0u, 0u, 255u);
            LNV_CHECK_OK(lnv_gpu_begin_frame(dev, NULL));
            LNV_CHECK_OK(lnv_render2d_begin(r2d, &tgt, &canvas));
            lnv_ui_icon_draw_(ui, canvas, "direct.fb", lnv_rect(0.0f, 0.0f, 16.0f, 16.0f), lnv_color8(255u, 255u, 255u, 255u));
            LNV_CHECK_OK(lnv_render2d_end(r2d, canvas, NULL));
            LNV_CHECK_OK(lnv_gpu_end_frame(dev));
            LNV_CHECK_OK(lnv_gpu_wait_idle(dev));
            LNV_CHECK((ui->tree_dirty & LNV_UI_DIRTY_RENDER) != 0u);
        }

        lnv_gpu_buffer_destroy(dev, rb);
        lnv_gpu_texture_destroy(dev, rt);
        lnv_ui_destroy(ui);
        lnv_render2d_destroy(r2d);
        lnv_gpu_device_destroy(dev);
        lnv_context_destroy(gctx);
    }
}

LNV_TEST_SUITE(ui_workbench_p1) = {
    {"ui.workbench.commands_and_radio", test_wb_commands_and_radio},
    {"ui.workbench.command_listeners_reentrant", test_wb_command_listeners_reentrant},
    {"ui.workbench.custom_icons", test_wb_custom_icons},
    {"ui.workbench.keymap_chords_scopes_conflicts", test_wb_keymap_chords_scopes_conflicts},
    {"ui.workbench.keymap_two_chord_altgr_ime", test_wb_keymap_two_chord_altgr_ime},
    {"ui.workbench.keymap_json_and_scale", test_wb_keymap_json_and_scale},
    {"ui.workbench.keymap_json_refused", test_wb_keymap_json_refused},
    {"ui.workbench.r73_ime_abandon", test_wb_r73_ime_abandon},
    {"ui.workbench.r73_icon_pixels", test_wb_r73_icon_pixels},
    {"ui.workbench.r73_keymap_roundtrip_and_nul", test_wb_r73_keymap_roundtrip_and_nul},
    {"ui.workbench.r73_repeat_text_altgr_pending", test_wb_r73_repeat_text_altgr_pending},
    {"ui.workbench.r73_menu_destroy_order_and_nb", test_wb_r73_menu_destroy_order_and_nb},
    {"ui.workbench.r75_repeat_widgets_and_nb1", test_wb_r75_repeat_widgets_and_nb1},
    {"ui.workbench.r75_icon_atlas_and_plus_chords", test_wb_r75_icon_atlas_and_plus_chords},
    {"ui.workbench.r75_menu_text_m5_m8_and_ime", test_wb_r75_menu_text_m5_m8_and_ime},
    {"ui.workbench.r79_followups", test_wb_r79_followups},
};
LNV_TEST_SUITE_COUNT(ui_workbench_p1);
