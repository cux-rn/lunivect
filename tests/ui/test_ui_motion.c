/*
 * Lunivect UI - Enter, exit, move, and shared-element motion tests (T6-FX-10, RFC-0046).
 * SPDX-License-Identifier: MIT
 */
#include "lnv_test.h"
#include "lunivect/ui.h"
#include "lunivect/ui_custom.h"
#include "lunivect/ui_pro.h"
#include "lunivect/ui_widgets.h"
#include "lunivect/ui_workbench.h"
#include "ui_internal.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MOT_FADE   0x01u
#define MOT_UP     0x02u
#define MOT_DOWN   0x04u
#define MOT_LEFT   0x08u
#define MOT_RIGHT  0x10u
#define MOT_SCALE  0x20u
#define MOT_APPEAR 0x40u

static LnvValue mot_dur_(int64_t ns)
{
    LnvValue v;
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_DURATION;
    v.u.duration_ns = ns;
    return v;
}

/* ==== Log capture ============================================================================ */

typedef struct MotLogCap_ {
    uint32_t warn_count;
    char last_msg[256];
} MotLogCap_;

static void mot_log_cb_(void *user, const LnvLogRecord *rec)
{
    MotLogCap_ *cap = (MotLogCap_ *)user;
    if (rec->level == LNV_LOG_WARN) {
        cap->warn_count++;
        if (rec->message != NULL) {
            size_t n = strlen(rec->message);
            if (n >= sizeof(cap->last_msg)) n = sizeof(cap->last_msg) - 1u;
            memcpy(cap->last_msg, rec->message, n);
            cap->last_msg[n] = '\0';
        }
    }
}

/* ==== Test 1: Skeleton properties, enable idempotency, one-time warning, finish & idle ======= */

static void test_motion_skeleton_props_and_enable(void)
{
    LnvTrackingAllocator tracker;
    LnvAllocStats alloc_st;
    MotLogCap_ cap;
    LnvLogSink sink = lnv_log_sink_init();
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvUiDesc ud = lnv_ui_desc_default();
    LnvUi *ui = NULL;
    LnvUi *ui2 = NULL;
    LnvNode box = {0u};
    LnvPropId pid = 0u;
    LnvPropertyInfo info;
    LnvValue v;
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    int64_t deadline = 0;

    lnv_tracking_allocator_init(&tracker, lnv_default_allocator());
    memset(&cap, 0, sizeof(cap));
    sink.write = mot_log_cb_;
    sink.user = &cap;
    sink.min_level = LNV_LOG_WARN;
    cd.allocator = &tracker.iface;
    cd.log = &sink;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);

    /* 1. Verify all 9 Control properties exist with RFC-0046 IDs 200..208, defaults & bounds. */
    LNV_REQUIRE(lnv_ui_create(ctx, &ud, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);

    LNV_CHECK_EQ_U64(LNV_PROP_ENTER_MOTION, 200u);
    LNV_CHECK_EQ_U64(LNV_PROP_EXIT_MOTION, 201u);
    LNV_CHECK_EQ_U64(LNV_PROP_MOVE_MOTION, 202u);
    LNV_CHECK_EQ_U64(LNV_PROP_MOTION_ID, 203u);
    LNV_CHECK_EQ_U64(LNV_PROP_MOTION_DURATION, 204u);
    LNV_CHECK_EQ_U64(LNV_PROP_MOTION_DISTANCE, 205u);
    LNV_CHECK_EQ_U64(LNV_PROP_MOTION_SCALE, 206u);
    LNV_CHECK_EQ_U64(LNV_PROP_MOTION_BOUNCE, 207u);
    LNV_CHECK_EQ_U64(LNV_PROP_MOTION_STAGGER, 208u);

    LNV_CHECK_OK(lnv_ui_find_property(ui, "enterMotion", &pid));
    LNV_CHECK_EQ_U64(pid, LNV_PROP_ENTER_MOTION);
    LNV_CHECK_OK(lnv_ui_property_info(ui, pid, &info));
    LNV_CHECK_EQ_U64(info.type, LNV_VALUE_FLAGS);
    LNV_CHECK_EQ_U64(info.value_name_count, 7u);
    LNV_CHECK_EQ_U64(info.default_value.u.bits, 0u);

    LNV_CHECK_OK(lnv_ui_find_property(ui, "exitMotion", &pid));
    LNV_CHECK_EQ_U64(pid, LNV_PROP_EXIT_MOTION);
    LNV_CHECK_OK(lnv_ui_property_info(ui, pid, &info));
    LNV_CHECK_EQ_U64(info.type, LNV_VALUE_FLAGS);
    LNV_CHECK_EQ_U64(info.value_name_count, 7u);

    LNV_CHECK_OK(lnv_ui_find_property(ui, "moveMotion", &pid));
    LNV_CHECK_EQ_U64(pid, LNV_PROP_MOVE_MOTION);
    LNV_CHECK_OK(lnv_ui_find_property(ui, "motionId", &pid));
    LNV_CHECK_EQ_U64(pid, LNV_PROP_MOTION_ID);
    LNV_CHECK_OK(lnv_ui_find_property(ui, "motionDuration", &pid));
    LNV_CHECK_EQ_U64(pid, LNV_PROP_MOTION_DURATION);
    LNV_CHECK_OK(lnv_ui_find_property(ui, "motionDistance", &pid));
    LNV_CHECK_EQ_U64(pid, LNV_PROP_MOTION_DISTANCE);
    LNV_CHECK_OK(lnv_ui_find_property(ui, "motionScale", &pid));
    LNV_CHECK_EQ_U64(pid, LNV_PROP_MOTION_SCALE);
    LNV_CHECK_OK(lnv_ui_find_property(ui, "motionBounce", &pid));
    LNV_CHECK_EQ_U64(pid, LNV_PROP_MOTION_BOUNCE);
    LNV_CHECK_OK(lnv_ui_find_property(ui, "motionStagger", &pid));
    LNV_CHECK_EQ_U64(pid, LNV_PROP_MOTION_STAGGER);

    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PANEL, &box) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, lnv_ui_root(ui), box) == LNV_OK);

    /* Defaults */
    LNV_CHECK_EQ_INT(lnv_node_get_bool(ui, box, LNV_PROP_MOVE_MOTION), 0);
    LNV_CHECK(fabsf(lnv_node_get_float(ui, box, LNV_PROP_MOTION_DISTANCE) - 16.0f) < 1e-5f);
    LNV_CHECK(fabsf(lnv_node_get_float(ui, box, LNV_PROP_MOTION_SCALE) - 0.92f) < 1e-5f);
    LNV_CHECK(fabsf(lnv_node_get_float(ui, box, LNV_PROP_MOTION_BOUNCE) - 0.0f) < 1e-5f);
    LNV_CHECK_OK(lnv_node_get(ui, box, LNV_PROP_MOTION_DURATION, &v));
    LNV_CHECK_EQ_INT(v.type, LNV_VALUE_DURATION);
    LNV_CHECK(v.u.duration_ns == 0);
    LNV_CHECK_OK(lnv_node_get(ui, box, LNV_PROP_MOTION_STAGGER, &v));
    LNV_CHECK(v.u.duration_ns == 0);

    /* Validation ranges */
    v = lnv_value_flags(MOT_FADE | MOT_UP | MOT_APPEAR);
    LNV_CHECK_OK(lnv_node_set(ui, box, LNV_PROP_ENTER_MOTION, &v));
    LNV_CHECK_OK(lnv_node_set(ui, box, LNV_PROP_EXIT_MOTION, &v)); /* appear accepted on exitMotion */
    v = lnv_value_flags(1u << 7);
    LNV_CHECK_EQ_INT(lnv_node_set(ui, box, LNV_PROP_ENTER_MOTION, &v), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_node_set(ui, box, LNV_PROP_EXIT_MOTION, &v), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_node_set_float(ui, box, LNV_PROP_MOTION_DISTANCE, -1.0f), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_node_set_float(ui, box, LNV_PROP_MOTION_SCALE, -0.1f), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_node_set_float(ui, box, LNV_PROP_MOTION_SCALE, 4.1f), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_OK(lnv_node_set_float(ui, box, LNV_PROP_MOTION_SCALE, 4.0f));
    LNV_CHECK_OK(lnv_node_set_float(ui, box, LNV_PROP_MOTION_SCALE, 0.0f));
    LNV_CHECK_EQ_INT(lnv_node_set_float(ui, box, LNV_PROP_MOTION_BOUNCE, -0.01f), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_node_set_float(ui, box, LNV_PROP_MOTION_BOUNCE, 1.01f), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_OK(lnv_node_set_float(ui, box, LNV_PROP_MOTION_BOUNCE, 1.0f));
    v = mot_dur_(-1);
    LNV_CHECK_EQ_INT(lnv_node_set(ui, box, LNV_PROP_MOTION_DURATION, &v), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_node_set(ui, box, LNV_PROP_MOTION_STAGGER, &v), LNV_ERR_INVALID_ARGUMENT);
    v = mot_dur_(250000000LL);
    LNV_CHECK_OK(lnv_node_set(ui, box, LNV_PROP_MOTION_DURATION, &v));
    LNV_CHECK_OK(lnv_node_set_bool(ui, box, LNV_PROP_MOVE_MOTION, true));
    LNV_CHECK_OK(lnv_node_set_string(ui, box, LNV_PROP_MOTION_ID, "card-1"));

    /* 2. Using motion props without enable_motion logs exactly ONE warning. */
    fi.width = 400.0f;
    fi.height = 300.0f;
    fi.content_scale = 1.0f;
    fi.time_ns = 16000000LL;
    LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(ui));
    LNV_CHECK_EQ_U64(cap.warn_count, 1u);

    /* Setting more motion props and updating again does NOT warn a second time. */
    LNV_CHECK_OK(lnv_node_set_string(ui, box, LNV_PROP_MOTION_ID, "card-2"));
    fi.time_ns += 16000000LL;
    LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(ui));
    LNV_CHECK_EQ_U64(cap.warn_count, 1u);

    /* finish_motion is a safe no-op when disabled or NULL. */
    lnv_ui_finish_motion(NULL);
    lnv_ui_finish_motion(ui);
    LNV_CHECK_EQ_INT(lnv_ui_enable_motion(NULL), LNV_ERR_INVALID_ARGUMENT);

    lnv_ui_destroy(ui);

    /* 3. With lnv_ui_enable_motion: idempotent, zero warnings, idle needs_frame == false. */
    cap.warn_count = 0u;
    LNV_REQUIRE(lnv_ui_create(ctx, &ud, &ui2) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui2, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);
    LNV_CHECK_OK(lnv_ui_enable_motion(ui2));
    LNV_CHECK_OK(lnv_ui_enable_motion(ui2)); /* second call does nothing, returns LNV_OK */

    LNV_REQUIRE(lnv_node_create(ui2, LNV_WIDGET_PANEL, &box) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui2, lnv_ui_root(ui2), box) == LNV_OK);
    v = lnv_value_flags(MOT_FADE);
    LNV_CHECK_OK(lnv_node_set(ui2, box, LNV_PROP_ENTER_MOTION, &v));
    fi.time_ns = 16000000LL;
    LNV_CHECK_OK(lnv_ui_begin_frame(ui2, &fi));
    LNV_CHECK_OK(lnv_ui_update(ui2));
    LNV_CHECK_EQ_U64(cap.warn_count, 0u);

    lnv_ui_finish_motion(ui2);
    fi.time_ns += 16000000LL;
    LNV_CHECK_OK(lnv_ui_begin_frame(ui2, &fi));
    LNV_CHECK_OK(lnv_ui_update(ui2));
    LNV_CHECK(!lnv_ui_needs_frame(ui2, &deadline));
    LNV_CHECK(deadline == INT64_MAX);

    lnv_ui_destroy(ui2);
    lnv_context_destroy(ctx);
    lnv_tracking_allocator_stats(&tracker, &alloc_st);
    LNV_CHECK_EQ_U64(alloc_st.live_count, 0u);
    lnv_tracking_allocator_destroy(&tracker);
}

/* ==== Test 2: RFC-0046 §10 #1 — Randomized differential test (motion ON vs motion OFF) ======= */

#define DIFF_W 192u
#define DIFF_H 128u
#define DIFF_MAX_SLOTS 96u
#define DIFF_MAX_LOG 4096u

typedef struct DiffRec_ {
    uint32_t kind;
    int32_t a;
    int32_t b;
    uint32_t c;
} DiffRec_;

typedef struct DiffNodeMap_ {
    uint64_t handle_id;
    int32_t slot;
} DiffNodeMap_;

typedef struct DiffSide_ DiffSide_;

typedef struct DiffCustomState_ {
    uint32_t magic;
    int32_t slot;
    DiffSide_ *side;
    void *app_buf;
} DiffCustomState_;

struct DiffSide_ {
    LnvUi *ui;
    LnvWidgetClassId custom_cls;
    LnvNode slots[DIFF_MAX_SLOTS];
    bool alive[DIFF_MAX_SLOTS];
    bool is_popup[DIFF_MAX_SLOTS];
    bool is_container[DIFF_MAX_SLOTS];
    bool is_custom[DIFF_MAX_SLOTS];
    uint32_t slot_count;

    DiffNodeMap_ id_map[512];
    uint32_t id_map_count;

    DiffRec_ cb_log[DIFF_MAX_LOG];
    uint32_t cb_count;

    DiffRec_ ev_log[DIFF_MAX_LOG];
    uint32_t ev_count;

    DiffRec_ sem_log[DIFF_MAX_LOG];
    uint32_t sem_count;

    int32_t creating_slot;
};

static void diff_map_add_(DiffSide_ *s, LnvNode h, int32_t slot)
{
    if (h.id == 0u || s->id_map_count >= 512u) return;
    s->id_map[s->id_map_count].handle_id = h.id;
    s->id_map[s->id_map_count].slot = slot;
    s->id_map_count++;
}

static int32_t diff_slot_of_(const DiffSide_ *s, LnvNode h)
{
    uint32_t i;
    if (h.id == 0u) return -1;
    if (h.id == lnv_ui_root(s->ui).id) return 0;
    for (i = s->id_map_count; i > 0u; --i) {
        if (s->id_map[i - 1u].handle_id == h.id) return s->id_map[i - 1u].slot;
    }
    return -2;
}

static void diff_log_push_(DiffRec_ *arr, uint32_t *cnt, uint32_t kind, int32_t a, int32_t b, uint32_t c)
{
    if (*cnt < DIFF_MAX_LOG) {
        arr[*cnt].kind = kind;
        arr[*cnt].a = a;
        arr[*cnt].b = b;
        arr[*cnt].c = c;
        (*cnt)++;
    }
}

static LnvResult diff_custom_init_(const LnvWidgetSelf *self)
{
    DiffSide_ *s = (DiffSide_ *)lnv_ui_widget_user(self->ui, lnv_node_widget(self->ui, self->node));
    DiffCustomState_ *st = (DiffCustomState_ *)self->state;
    st->magic = 0xCAFE1234u;
    st->slot = s->creating_slot;
    st->side = s;
    st->app_buf = malloc(16u);
    if (st->app_buf != NULL) memset(st->app_buf, 0x5A, 16u);
    diff_log_push_(s->cb_log, &s->cb_count, 1u, st->slot, 0, 0u);
    return LNV_OK;
}

static void diff_custom_fini_(const LnvWidgetSelf *self)
{
    DiffCustomState_ *st = (DiffCustomState_ *)self->state;
    DiffSide_ *s = st->side;
    LNV_CHECK_EQ_U64(st->magic, 0xCAFE1234u);
    st->magic = 0xDEADBEEFu;
    free(st->app_buf);
    st->app_buf = NULL;
    diff_log_push_(s->cb_log, &s->cb_count, 2u, st->slot, 0, 0u);
}

static void diff_custom_prop_(const LnvWidgetSelf *self, LnvPropId prop)
{
    const DiffCustomState_ *st = (const DiffCustomState_ *)self->state;
    DiffSide_ *s = st->side;
    LNV_CHECK_EQ_U64(st->magic, 0xCAFE1234u);
    diff_log_push_(s->cb_log, &s->cb_count, 3u, st->slot, (int32_t)prop, 0u);
}

static bool diff_custom_event_(const LnvWidgetSelf *self, LnvUiEvent *ev)
{
    const DiffCustomState_ *st = (const DiffCustomState_ *)self->state;
    DiffSide_ *s = st->side;
    LNV_CHECK_EQ_U64(st->magic, 0xCAFE1234u);
    diff_log_push_(s->cb_log, &s->cb_count, 4u, st->slot, (int32_t)ev->type, 0u);
    return false;
}

static void diff_custom_draw_(const LnvWidgetSelf *self, LnvCanvas *canvas, LnvRect bounds)
{
    const DiffCustomState_ *st = (const DiffCustomState_ *)self->state;
    LnvPaint p;
    /* Must NEVER be called after fini (e.g., while exiting)! */
    LNV_CHECK_EQ_U64(st->magic, 0xCAFE1234u);
    LNV_CHECK(st->app_buf != NULL);
    p = lnv_paint_solid(lnv_color8(60u, 140u, 220u, 255u));
    lnv_canvas_fill_rect(canvas, lnv_rect(2.0f, 2.0f, fmaxf(0.0f, bounds.w - 4.0f), fmaxf(0.0f, bounds.h - 4.0f)), &p);
}

static void diff_ev_cb_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    DiffSide_ *s = (DiffSide_ *)user;
    (void)ui;
    diff_log_push_(s->ev_log, &s->ev_count, ev->type, diff_slot_of_(s, ev->target), diff_slot_of_(s, ev->current), 0u);
}

static void diff_sem_cb_(LnvUi *ui, const LnvSemanticEventV2 *events, uint32_t count, void *user)
{
    DiffSide_ *s = (DiffSide_ *)user;
    uint32_t i;
    (void)ui;
    for (i = 0u; i < count; ++i) {
        diff_log_push_(s->sem_log, &s->sem_count, events[i].base.kind,
                       diff_slot_of_(s, events[i].base.id.node),
                       diff_slot_of_(s, events[i].base.parent_id.node),
                       events[i].base.id.sub_id);
    }
}

static uint32_t diff_rng_(uint32_t *state)
{
    uint32_t x = *state;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    *state = x;
    return x;
}

static void diff_init_side_(DiffSide_ *s, LnvContext *ctx, LnvRender2D *r2d, bool enable_motion)
{
    LnvUiDesc ud = lnv_ui_desc_default();
    LnvWidgetClassDesc cd;
    LnvWidgetCallbacks cbs;
    LnvValue v;
    memset(s, 0, sizeof(*s));
    ud.render2d = r2d;
    LNV_REQUIRE(lnv_ui_create(ctx, &ud, &s->ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(s->ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);
    if (enable_motion) LNV_REQUIRE(lnv_ui_enable_motion(s->ui) == LNV_OK);

    memset(&cd, 0, sizeof(cd));
    memset(&cbs, 0, sizeof(cbs));
    cbs.size = (uint32_t)sizeof(cbs);
    cbs.init = diff_custom_init_;
    cbs.fini = diff_custom_fini_;
    cbs.property_changed = diff_custom_prop_;
    cbs.event = diff_custom_event_;
    cbs.draw = diff_custom_draw_;
    cd.size = (uint32_t)sizeof(cd);
    cd.name = "MotDiffCustom";
    cd.base = "Control";
    cd.content = LNV_CONTENT_NONE;
    cd.semantic_role = LNV_ROLE_GENERIC;
    cd.focusable = true;
    cd.callbacks = &cbs;
    cd.state_size = sizeof(DiffCustomState_);
    cd.state_align = LNV_ALIGNOF(DiffCustomState_);
    cd.user = s;
    LNV_REQUIRE(lnv_ui_register_widget(s->ui, &cd, &s->custom_cls) == LNV_OK);

    LNV_REQUIRE(lnv_ui_set_semantic_observer_v2(s->ui, diff_sem_cb_, s) == LNV_OK);
    v = lnv_value_brush(lnv_paint_solid(lnv_color8(24u, 26u, 30u, 255u)));
    LNV_REQUIRE(lnv_node_set(s->ui, lnv_ui_root(s->ui), LNV_PROP_BACKGROUND, &v) == LNV_OK);

    s->slots[0] = lnv_ui_root(s->ui);
    s->alive[0] = true;
    s->is_container[0] = true;
    s->slot_count = 1u;
    diff_map_add_(s, s->slots[0], 0);
}

static bool diff_check_sem_tree_rec_(const DiffSide_ *a, LnvSemanticId ida,
                                     const DiffSide_ *b, LnvSemanticId idb, uint32_t depth)
{
    LnvSemanticInfo ia = lnv_semantic_info_init();
    LnvSemanticInfo ib = lnv_semantic_info_init();
    LnvSemanticId ca[64], cb[64];
    uint32_t na, nb, i;
    if (depth > 32u) return false;
    if (diff_slot_of_(a, ida.node) != diff_slot_of_(b, idb.node) || ida.sub_id != idb.sub_id) return false;
    if (lnv_ui_semantic_info(a->ui, ida, &ia) != lnv_ui_semantic_info(b->ui, idb, &ib)) return false;
    if (ia.base.role != ib.base.role || ia.base.states != ib.base.states) return false;
    if (fabsf(ia.bounds_dip.x - ib.bounds_dip.x) > 0.01f || fabsf(ia.bounds_dip.y - ib.bounds_dip.y) > 0.01f ||
        fabsf(ia.bounds_dip.w - ib.bounds_dip.w) > 0.01f || fabsf(ia.bounds_dip.h - ib.bounds_dip.h) > 0.01f) {
        return false;
    }
    na = lnv_ui_semantic_children_ex(a->ui, ida, ca, 64u);
    nb = lnv_ui_semantic_children_ex(b->ui, idb, cb, 64u);
    if (na != nb) return false;
    for (i = 0u; i < na && i < 64u; ++i) {
        if (!diff_check_sem_tree_rec_(a, ca[i], b, cb[i], depth + 1u)) return false;
    }
    return true;
}

static bool diff_is_descendant_(const DiffSide_ *s, LnvNode anc, LnvNode cand)
{
    LnvNode cur = cand;
    uint32_t g = 0u;
    while (cur.id != 0u && g++ < 64u) {
        if (cur.id == anc.id) return true;
        cur = lnv_node_parent(s->ui, cur);
    }
    return false;
}

static void diff_draw_to_buf_(LnvGpuDevice *dev, LnvRender2D *r2d, LnvGpuTexture tex, LnvGpuBuffer rb,
                              LnvUi *ui, unsigned char *out_px)
{
    LnvRender2DTarget rt;
    LnvCanvas *c = NULL;
    LnvGpuCommandBuffer *cmd = NULL;
    LnvGpuTextureRegion reg;
    memset(&rt, 0, sizeof(rt));
    rt.size = (uint32_t)sizeof(rt);
    rt.texture = tex;
    rt.content_scale = 1.0f;
    rt.load = LNV_GPU_LOAD_CLEAR;
    rt.clear_color = lnv_color8(0u, 0u, 0u, 255u);
    LNV_CHECK_OK(lnv_gpu_begin_frame(dev, NULL));
    LNV_CHECK_OK(lnv_render2d_begin(r2d, &rt, &c));
    LNV_CHECK_OK(lnv_ui_draw(ui, c));
    LNV_CHECK_OK(lnv_render2d_end(r2d, c, NULL));
    LNV_CHECK_OK(lnv_gpu_acquire_command_buffer(dev, &cmd));
    memset(&reg, 0, sizeof(reg));
    reg.width = DIFF_W;
    reg.height = DIFF_H;
    lnv_gpu_cmd_copy_texture_to_buffer(cmd, tex, &reg, rb, 0u, DIFF_W * 4u);
    LNV_CHECK_OK(lnv_gpu_submit(dev, cmd));
    LNV_CHECK_OK(lnv_gpu_end_frame(dev));
    LNV_CHECK_OK(lnv_gpu_wait_idle(dev));
    LNV_CHECK_OK(lnv_gpu_buffer_read(dev, rb, 0u, out_px, (size_t)DIFF_W * DIFF_H * 4u));
}

static void diff_check_invariants_(DiffSide_ *off, DiffSide_ *on, uint32_t step)
{
    uint32_t i, gx, gy;
    char namebuf[16];

    /* 1. Callbacks (init/fini/property_changed/event), event subs, and semantic notifications match exactly. */
    LNV_CHECK_EQ_U64(off->cb_count, on->cb_count);
    for (i = 0u; i < off->cb_count && i < on->cb_count; ++i) {
        LNV_CHECK(memcmp(&off->cb_log[i], &on->cb_log[i], sizeof(DiffRec_)) == 0);
    }
    LNV_CHECK_EQ_U64(off->ev_count, on->ev_count);
    for (i = 0u; i < off->ev_count && i < on->ev_count; ++i) {
        LNV_CHECK(memcmp(&off->ev_log[i], &on->ev_log[i], sizeof(DiffRec_)) == 0);
    }
    LNV_CHECK_EQ_U64(off->sem_count, on->sem_count);
    for (i = 0u; i < off->sem_count && i < on->sem_count; ++i) {
        LNV_CHECK(memcmp(&off->sem_log[i], &on->sem_log[i], sizeof(DiffRec_)) == 0);
    }
    off->cb_count = on->cb_count = 0u;
    off->ev_count = on->ev_count = 0u;
    off->sem_count = on->sem_count = 0u;

    /* 2. Semantic tree identical. */
    LNV_CHECK(diff_check_sem_tree_rec_(off, lnv_ui_semantic_root(off->ui),
                                       on, lnv_ui_semantic_root(on->ui), 0u));

    /* 3. lnv_node_is_valid, bounds, window_bounds identical for every slot. */
    for (i = 0u; i < off->slot_count; ++i) {
        bool vo = lnv_node_is_valid(off->ui, off->slots[i]);
        bool vn = lnv_node_is_valid(on->ui, on->slots[i]);
        LNV_CHECK_EQ_INT(vo, vn);
        if (!vo) {
            off->alive[i] = false;
            on->alive[i] = false;
            off->is_popup[i] = false;
            on->is_popup[i] = false;
        } else {
            LnvRect bo = lnv_node_bounds(off->ui, off->slots[i]);
            LnvRect bn = lnv_node_bounds(on->ui, on->slots[i]);
            LnvRect wo = lnv_node_window_bounds(off->ui, off->slots[i]);
            LnvRect wn = lnv_node_window_bounds(on->ui, on->slots[i]);
            LNV_CHECK(fabsf(bo.x - bn.x) < 0.01f && fabsf(bo.y - bn.y) < 0.01f &&
                      fabsf(bo.w - bn.w) < 0.01f && fabsf(bo.h - bn.h) < 0.01f);
            LNV_CHECK(fabsf(wo.x - wn.x) < 0.01f && fabsf(wo.y - wn.y) < 0.01f &&
                      fabsf(wo.w - wn.w) < 0.01f && fabsf(wo.h - wn.h) < 0.01f);
        }
    }

    /* 4. lnv_ui_find identical for all logical names. */
    for (i = 0u; i < 16u; ++i) {
        LnvNode fo, fn;
        snprintf(namebuf, sizeof(namebuf), "n%u", i);
        fo = lnv_ui_find(off->ui, lnv_ui_root(off->ui), namebuf);
        fn = lnv_ui_find(on->ui, lnv_ui_root(on->ui), namebuf);
        LNV_CHECK_EQ_INT(diff_slot_of_(off, fo), diff_slot_of_(on, fn));
    }

    /* 5. Hit-test identical across viewport grid. */
    for (gy = 0u; gy < 4u; ++gy) {
        for (gx = 0u; gx < 5u; ++gx) {
            LnvVec2 pt = lnv_vec2((float)(gx * 32u + 10u), (float)(gy * 28u + 10u));
            LnvNode ho = lnv_ui_hit_test(off->ui, pt);
            LnvNode hn = lnv_ui_hit_test(on->ui, pt);
            LNV_CHECK_EQ_INT(diff_slot_of_(off, ho), diff_slot_of_(on, hn));
        }
    }

    /* 6. Focused node and Tab order identical. */
    {
        LnvNode fo = lnv_ui_focused(off->ui);
        LnvNode fn = lnv_ui_focused(on->ui);
        LNV_CHECK_EQ_INT(diff_slot_of_(off, fo), diff_slot_of_(on, fn));
        if ((step % 5u) == 0u) {
            uint32_t k;
            for (k = 0u; k < 8u; ++k) {
                bool mo = lnv_ui_move_focus(off->ui, LNV_FOCUS_NEXT);
                bool mn = lnv_ui_move_focus(on->ui, LNV_FOCUS_NEXT);
                LNV_CHECK_EQ_INT(mo, mn);
                LNV_CHECK_EQ_INT(diff_slot_of_(off, lnv_ui_focused(off->ui)),
                                 diff_slot_of_(on, lnv_ui_focused(on->ui)));
            }
            if (fo.id != 0u) {
                (void)lnv_node_focus(off->ui, fo, LNV_FOCUS_PROGRAM);
                (void)lnv_node_focus(on->ui, fn, LNV_FOCUS_PROGRAM);
            }
            /* Focus traversal emits focus events; keep logs clear for next step. */
            off->ev_count = on->ev_count = 0u;
            off->sem_count = on->sem_count = 0u;
            off->cb_count = on->cb_count = 0u;
        }
    }
}

static void diff_set_random_motion_(DiffSide_ *s, LnvNode n, uint32_t r1, uint32_t r2)
{
    static const char *const k_mids[5] = {"", "m0", "m1", "m2", "m3"};
    LnvValue vf = lnv_value_flags(r1 & 0x7Fu);
    LnvValue vx = lnv_value_flags((r1 >> 7) & 0x7Fu);
    LnvValue vd = mot_dur_((int64_t)((r2 & 3u) * 80LL) * 1000000LL);
    LnvValue vs = mot_dur_((int64_t)(((r2 >> 2) & 3u) * 20LL) * 1000000LL);
    (void)lnv_node_set(s->ui, n, LNV_PROP_ENTER_MOTION, &vf);
    (void)lnv_node_set(s->ui, n, LNV_PROP_EXIT_MOTION, &vx);
    (void)lnv_node_set_bool(s->ui, n, LNV_PROP_MOVE_MOTION, ((r1 >> 14) & 1u) != 0u);
    (void)lnv_node_set_string(s->ui, n, LNV_PROP_MOTION_ID, k_mids[(r1 >> 15) % 5u]);
    (void)lnv_node_set(s->ui, n, LNV_PROP_MOTION_DURATION, &vd);
    (void)lnv_node_set_float(s->ui, n, LNV_PROP_MOTION_DISTANCE, (float)(4u + ((r2 >> 4) & 31u)));
    (void)lnv_node_set_float(s->ui, n, LNV_PROP_MOTION_SCALE, 0.5f + 0.1f * (float)((r2 >> 9) & 15u));
    (void)lnv_node_set_float(s->ui, n, LNV_PROP_MOTION_BOUNCE, 0.1f * (float)((r2 >> 13) % 7u));
    (void)lnv_node_set(s->ui, n, LNV_PROP_MOTION_STAGGER, &vs);
}

static void test_motion_random_diff_vs_disabled(void)
{
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvGpuDeviceDesc gd = lnv_gpu_device_desc_default();
    LnvGpuDevice *dev = NULL;
    LnvRender2D *r2d = NULL;
    LnvGpuTextureDesc td = lnv_gpu_texture_desc_default();
    LnvGpuTexture tex = {0u};
    LnvGpuBufferDesc bd;
    LnvGpuBuffer rb = {0u};
    bool has_gpu = false;
    unsigned char *px_off = NULL;
    unsigned char *px_on = NULL;
    uint32_t seed_idx;

    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    gd.backend = LNV_GPU_BACKEND_AUTO;
    gd.flags = LNV_GPU_DEVICE_SOFTWARE;
    if (lnv_gpu_device_create(ctx, &gd, &dev) == LNV_OK && lnv_render2d_create(dev, NULL, &r2d) == LNV_OK) {
        td.width = DIFF_W;
        td.height = DIFF_H;
        td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
        td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_COPY_SRC;
        memset(&bd, 0, sizeof(bd));
        bd.size = (uint32_t)sizeof(bd);
        bd.byte_size = (uint64_t)DIFF_W * 4u * DIFF_H;
        bd.usage = LNV_GPU_BUFFER_COPY_DST;
        bd.memory = LNV_GPU_MEMORY_READBACK;
        if (lnv_gpu_texture_create(dev, &td, NULL, &tex) == LNV_OK &&
            lnv_gpu_buffer_create(dev, &bd, NULL, &rb) == LNV_OK) {
            px_off = (unsigned char *)malloc((size_t)DIFF_W * DIFF_H * 4u);
            px_on = (unsigned char *)malloc((size_t)DIFF_W * DIFF_H * 4u);
            has_gpu = (px_off != NULL && px_on != NULL);
        }
    }

    for (seed_idx = 0u; seed_idx < 2u; ++seed_idx) {
        DiffSide_ *off = (DiffSide_ *)calloc(1u, sizeof(DiffSide_));
        DiffSide_ *on = (DiffSide_ *)calloc(1u, sizeof(DiffSide_));
        uint32_t rng = 0x46A10001u + seed_idx * 0x9E3779B9u;
        int64_t now_ns = 16000000LL;
        uint32_t step;
        LNV_REQUIRE(off != NULL && on != NULL);
        diff_init_side_(off, ctx, has_gpu ? r2d : NULL, false);
        diff_init_side_(on, ctx, has_gpu ? r2d : NULL, true);

        for (step = 0u; step < 120u; ++step) {
            uint32_t op = diff_rng_(&rng) % 10u;
            uint32_t live_cnt = 0u, i;
            for (i = 1u; i < off->slot_count; ++i) {
                if (off->alive[i]) live_cnt++;
            }
            if (live_cnt < 4u) op = 0u;

            if (op <= 2u && off->slot_count < DIFF_MAX_SLOTS) {
                /* Create & insert a new node into a random container. */
                uint32_t parents[DIFF_MAX_SLOTS];
                uint32_t pcnt = 0u;
                for (i = 0u; i < off->slot_count; ++i) {
                    if (off->alive[i] && off->is_container[i]) parents[pcnt++] = i;
                }
                if (pcnt > 0u) {
                    uint32_t pi = parents[diff_rng_(&rng) % pcnt];
                    uint32_t kind = diff_rng_(&rng) % 5u;
                    uint32_t slot = off->slot_count;
                    uint32_t r1 = diff_rng_(&rng), r2 = diff_rng_(&rng), r3 = diff_rng_(&rng);
                    LnvWidgetClassId w_off = LNV_WIDGET_PANEL, w_on = LNV_WIDGET_PANEL;
                    bool is_cont = false, is_cust = false;
                    LnvNode n_off = {0u}, n_on = {0u};
                    LnvValue bg;
                    char nbuf[16];
                    if (kind == 0u) { w_off = w_on = LNV_WIDGET_ROW; is_cont = true; }
                    else if (kind == 1u) { w_off = w_on = LNV_WIDGET_COLUMN; is_cont = true; }
                    else if (kind == 2u) { w_off = w_on = LNV_WIDGET_STACK; is_cont = true; }
                    else if (kind == 3u) { w_off = w_on = LNV_WIDGET_BUTTON; }
                    else { w_off = off->custom_cls; w_on = on->custom_cls; is_cust = true; }

                    off->creating_slot = (int32_t)slot;
                    on->creating_slot = (int32_t)slot;
                    LNV_REQUIRE(lnv_node_create(off->ui, w_off, &n_off) == LNV_OK);
                    LNV_REQUIRE(lnv_node_create(on->ui, w_on, &n_on) == LNV_OK);

                    off->slots[slot] = n_off; off->alive[slot] = true;
                    off->is_container[slot] = is_cont; off->is_custom[slot] = is_cust;
                    on->slots[slot] = n_on; on->alive[slot] = true;
                    on->is_container[slot] = is_cont; on->is_custom[slot] = is_cust;
                    off->slot_count++; on->slot_count++;
                    diff_map_add_(off, n_off, (int32_t)slot);
                    diff_map_add_(on, n_on, (int32_t)slot);

                    snprintf(nbuf, sizeof(nbuf), "n%u", r3 & 15u);
                    (void)lnv_node_set_name(off->ui, n_off, nbuf);
                    (void)lnv_node_set_name(on->ui, n_on, nbuf);
                    (void)lnv_node_set_length(off->ui, n_off, LNV_PROP_WIDTH, lnv_length_dp((float)(16u + (r3 % 40u))));
                    (void)lnv_node_set_length(on->ui, n_on, LNV_PROP_WIDTH, lnv_length_dp((float)(16u + (r3 % 40u))));
                    (void)lnv_node_set_length(off->ui, n_off, LNV_PROP_HEIGHT, lnv_length_dp((float)(14u + ((r3 >> 6) % 28u))));
                    (void)lnv_node_set_length(on->ui, n_on, LNV_PROP_HEIGHT, lnv_length_dp((float)(14u + ((r3 >> 6) % 28u))));
                    bg = lnv_value_brush(lnv_paint_solid(lnv_color8(
                        (uint8_t)(40u + (r3 & 180u)), (uint8_t)(40u + ((r3 >> 8) & 180u)),
                        (uint8_t)(40u + ((r3 >> 16) & 180u)), 255u)));
                    (void)lnv_node_set(off->ui, n_off, LNV_PROP_BACKGROUND, &bg);
                    (void)lnv_node_set(on->ui, n_on, LNV_PROP_BACKGROUND, &bg);
                    if ((r3 & 1u) != 0u) {
                        (void)lnv_node_set_bool(off->ui, n_off, LNV_PROP_FOCUSABLE, true);
                        (void)lnv_node_set_bool(on->ui, n_on, LNV_PROP_FOCUSABLE, true);
                    }
                    diff_set_random_motion_(off, n_off, r1, r2);
                    diff_set_random_motion_(on, n_on, r1, r2);
                    (void)lnv_node_on(off->ui, n_off, LNV_UI_EVENT_CLICK, 0u, diff_ev_cb_, off, NULL);
                    (void)lnv_node_on(on->ui, n_on, LNV_UI_EVENT_CLICK, 0u, diff_ev_cb_, on, NULL);
                    (void)lnv_node_on(off->ui, n_off, LNV_UI_EVENT_FOCUS_GAINED, 0u, diff_ev_cb_, off, NULL);
                    (void)lnv_node_on(on->ui, n_on, LNV_UI_EVENT_FOCUS_GAINED, 0u, diff_ev_cb_, on, NULL);

                    {
                        LnvNode bef_off = {0u}, bef_on = {0u};
                        if ((r2 & 1u) != 0u) {
                            bef_off = lnv_node_first_child(off->ui, off->slots[pi]);
                            bef_on = lnv_node_first_child(on->ui, on->slots[pi]);
                        }
                        LNV_CHECK_OK(lnv_node_insert_before(off->ui, off->slots[pi], n_off, bef_off));
                        LNV_CHECK_OK(lnv_node_insert_before(on->ui, on->slots[pi], n_on, bef_on));
                    }
                }
            } else if (op == 3u && live_cnt > 2u) {
                /* Destroy a random live non-root node. */
                uint32_t pick = 1u + (diff_rng_(&rng) % (off->slot_count - 1u));
                if (off->alive[pick]) {
                    lnv_node_destroy(off->ui, off->slots[pick]);
                    lnv_node_destroy(on->ui, on->slots[pick]);
                }
            } else if (op == 4u && live_cnt > 0u) {
                /* Toggle visibility. */
                uint32_t pick = 1u + (diff_rng_(&rng) % (off->slot_count - 1u));
                if (off->alive[pick]) {
                    uint32_t vis = diff_rng_(&rng) % 3u;
                    (void)lnv_node_set_enum(off->ui, off->slots[pick], LNV_PROP_VISIBILITY, vis);
                    (void)lnv_node_set_enum(on->ui, on->slots[pick], LNV_PROP_VISIBILITY, vis);
                }
            } else if (op == 5u && live_cnt > 1u) {
                /* Reorder or reparent a non-popup node. */
                uint32_t pick = 1u + (diff_rng_(&rng) % (off->slot_count - 1u));
                if (off->alive[pick] && !off->is_popup[pick]) {
                    uint32_t p = diff_rng_(&rng) % off->slot_count;
                    if (off->alive[p] && off->is_container[p] && !diff_is_descendant_(off, off->slots[pick], off->slots[p])) {
                        if (lnv_node_parent(off->ui, off->slots[pick]).id != off->slots[p].id) {
                            LNV_CHECK_OK(lnv_node_detach(off->ui, off->slots[pick]));
                            LNV_CHECK_OK(lnv_node_detach(on->ui, on->slots[pick]));
                        }
                        {
                            LnvNode bef_off = lnv_node_first_child(off->ui, off->slots[p]);
                            LnvNode bef_on = lnv_node_first_child(on->ui, on->slots[p]);
                            if (bef_off.id == off->slots[pick].id) { bef_off.id = 0u; bef_on.id = 0u; }
                            LNV_CHECK_OK(lnv_node_insert_before(off->ui, off->slots[p], off->slots[pick], bef_off));
                            LNV_CHECK_OK(lnv_node_insert_before(on->ui, on->slots[p], on->slots[pick], bef_on));
                        }
                    }
                }
            } else if (op == 6u) {
                /* Open or close a popup. */
                uint32_t existing_pop = 0u;
                for (i = 1u; i < off->slot_count; ++i) {
                    if (off->alive[i] && off->is_popup[i]) { existing_pop = i; break; }
                }
                if (existing_pop != 0u) {
                    lnv_ui_close_popup(off->ui, off->slots[existing_pop]);
                    lnv_ui_close_popup(on->ui, on->slots[existing_pop]);
                    off->is_popup[existing_pop] = false;
                    on->is_popup[existing_pop] = false;
                    if ((diff_rng_(&rng) & 1u) != 0u) {
                        lnv_node_destroy(off->ui, off->slots[existing_pop]);
                        lnv_node_destroy(on->ui, on->slots[existing_pop]);
                    }
                } else if (off->slot_count < DIFF_MAX_SLOTS) {
                    uint32_t slot = off->slot_count;
                    uint32_t r1 = diff_rng_(&rng), r2 = diff_rng_(&rng);
                    LnvNode po = {0u}, pn = {0u};
                    LnvPopupDesc pd = lnv_popup_desc_default();
                    LnvValue bg = lnv_value_brush(lnv_paint_solid(lnv_color8(200u, 180u, 60u, 255u)));
                    LNV_REQUIRE(lnv_node_create(off->ui, LNV_WIDGET_STACK, &po) == LNV_OK);
                    LNV_REQUIRE(lnv_node_create(on->ui, LNV_WIDGET_STACK, &pn) == LNV_OK);
                    off->slots[slot] = po; off->alive[slot] = true; off->is_popup[slot] = true; off->is_container[slot] = true;
                    on->slots[slot] = pn; on->alive[slot] = true; on->is_popup[slot] = true; on->is_container[slot] = true;
                    off->slot_count++; on->slot_count++;
                    diff_map_add_(off, po, (int32_t)slot);
                    diff_map_add_(on, pn, (int32_t)slot);
                    (void)lnv_node_set_length(off->ui, po, LNV_PROP_WIDTH, lnv_length_dp(60.0f));
                    (void)lnv_node_set_length(on->ui, pn, LNV_PROP_WIDTH, lnv_length_dp(60.0f));
                    (void)lnv_node_set_length(off->ui, po, LNV_PROP_HEIGHT, lnv_length_dp(40.0f));
                    (void)lnv_node_set_length(on->ui, pn, LNV_PROP_HEIGHT, lnv_length_dp(40.0f));
                    (void)lnv_node_set(off->ui, po, LNV_PROP_BACKGROUND, &bg);
                    (void)lnv_node_set(on->ui, pn, LNV_PROP_BACKGROUND, &bg);
                    diff_set_random_motion_(off, po, r1, r2);
                    diff_set_random_motion_(on, pn, r1, r2);
                    (void)lnv_node_on(off->ui, po, LNV_UI_EVENT_POPUP_CLOSED, 0u, diff_ev_cb_, off, NULL);
                    (void)lnv_node_on(on->ui, pn, LNV_UI_EVENT_POPUP_CLOSED, 0u, diff_ev_cb_, on, NULL);
                    pd.placement = LNV_POPUP_CENTER;
                    pd.flags = ((r1 & 1u) ? LNV_POPUP_SCRIM : 0u) | LNV_POPUP_LIGHT_DISMISS;
                    pd.content = po;
                    LNV_CHECK_OK(lnv_ui_open_popup(off->ui, &pd));
                    pd.content = pn;
                    LNV_CHECK_OK(lnv_ui_open_popup(on->ui, &pd));
                }
            } else if (op == 7u && live_cnt > 0u) {
                /* Mutate motion properties or size on a random live node. */
                uint32_t pick = 1u + (diff_rng_(&rng) % (off->slot_count - 1u));
                if (off->alive[pick]) {
                    uint32_t r1 = diff_rng_(&rng), r2 = diff_rng_(&rng);
                    diff_set_random_motion_(off, off->slots[pick], r1, r2);
                    diff_set_random_motion_(on, on->slots[pick], r1, r2);
                    (void)lnv_node_set_length(off->ui, off->slots[pick], LNV_PROP_WIDTH, lnv_length_dp((float)(18u + (r1 % 38u))));
                    (void)lnv_node_set_length(on->ui, on->slots[pick], LNV_PROP_WIDTH, lnv_length_dp((float)(18u + (r1 % 38u))));
                }
            } else {
                /* Send pointer down+up at a random coordinate. */
                LnvEvent ev;
                float px = (float)(diff_rng_(&rng) % DIFF_W);
                float py = (float)(diff_rng_(&rng) % DIFF_H);
                memset(&ev, 0, sizeof(ev));
                ev.type = LNV_EVENT_POINTER_DOWN;
                ev.timestamp_ns = now_ns;
                ev.u.pointer.pointer_id = 1u;
                ev.u.pointer.pointer_type = LNV_POINTER_MOUSE;
                ev.u.pointer.x = px;
                ev.u.pointer.y = py;
                ev.u.pointer.button = LNV_BUTTON_LEFT;
                ev.u.pointer.clicks = 1u;
                (void)lnv_ui_push_event(off->ui, &ev);
                (void)lnv_ui_push_event(on->ui, &ev);
                ev.type = LNV_EVENT_POINTER_UP;
                ev.u.pointer.clicks = 1u;
                (void)lnv_ui_push_event(off->ui, &ev);
                (void)lnv_ui_push_event(on->ui, &ev);
            }

            /* Step clock & update both UIs identically. */
            now_ns += (int64_t)(16u + (diff_rng_(&rng) % 45u)) * 1000000LL;
            {
                LnvUiFrameInfo fi = lnv_ui_frame_info_default();
                fi.width = (float)DIFF_W;
                fi.height = (float)DIFF_H;
                fi.content_scale = 1.0f;
                fi.time_ns = now_ns;
                LNV_CHECK_OK(lnv_ui_begin_frame(off->ui, &fi));
                LNV_CHECK_OK(lnv_ui_begin_frame(on->ui, &fi));
                LNV_CHECK_OK(lnv_ui_update(off->ui));
                LNV_CHECK_OK(lnv_ui_update(on->ui));
            }

            diff_check_invariants_(off, on, step);

            /* Exercise mid-motion draw on `on`, and every 40 steps verify finish_motion pixel-exact parity! */
            if (has_gpu) {
                diff_draw_to_buf_(dev, r2d, tex, rb, on->ui, px_on);
                if (step == 119u || (step % 40u) == 39u) {
                    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
                    lnv_ui_finish_motion(on->ui);
                    now_ns += 16000000LL;
                    fi.width = (float)DIFF_W;
                    fi.height = (float)DIFF_H;
                    fi.content_scale = 1.0f;
                    fi.time_ns = now_ns;
                    LNV_CHECK_OK(lnv_ui_begin_frame(off->ui, &fi));
                    LNV_CHECK_OK(lnv_ui_begin_frame(on->ui, &fi));
                    LNV_CHECK_OK(lnv_ui_update(off->ui));
                    LNV_CHECK_OK(lnv_ui_update(on->ui));
                    diff_check_invariants_(off, on, step);
                    diff_draw_to_buf_(dev, r2d, tex, rb, off->ui, px_off);
                    diff_draw_to_buf_(dev, r2d, tex, rb, on->ui, px_on);
                    LNV_CHECK(memcmp(px_off, px_on, (size_t)DIFF_W * DIFF_H * 4u) == 0);
                }
            }
        }

        lnv_ui_destroy(off->ui);
        lnv_ui_destroy(on->ui);
        free(off);
        free(on);
    }

    free(px_off);
    free(px_on);
    if (rb.id != 0u) lnv_gpu_buffer_destroy(dev, rb);
    if (tex.id != 0u) lnv_gpu_texture_destroy(dev, tex);
    if (r2d != NULL) lnv_render2d_destroy(r2d);
    if (dev != NULL) lnv_gpu_device_destroy(dev);
    lnv_context_destroy(ctx);
}

/* ==== Shared software-GPU pixel fixture for motion formula checks ============================ */

#define MOT_W 256u
#define MOT_H 160u

typedef struct MotDraw_ {
    LnvTrackingAllocator tracker;
    LnvContext *ctx;
    LnvGpuDevice *dev;
    LnvRender2D *r2d;
    LnvGpuTexture tex;
    LnvGpuBuffer rb;
    LnvUi *ui;
    LnvNode page;
    int64_t now_ns;
    float scale;
    unsigned char px[MOT_W * MOT_H * 4u];
} MotDraw_;

static void mot_draw_close_(MotDraw_ *f)
{
    LnvAllocStats st;
    if (f->ui != NULL) lnv_ui_destroy(f->ui);
    if (f->rb.id != 0u) lnv_gpu_buffer_destroy(f->dev, f->rb);
    if (f->tex.id != 0u) lnv_gpu_texture_destroy(f->dev, f->tex);
    if (f->r2d != NULL) lnv_render2d_destroy(f->r2d);
    if (f->dev != NULL) lnv_gpu_device_destroy(f->dev);
    if (f->ctx != NULL) lnv_context_destroy(f->ctx);
    lnv_tracking_allocator_stats(&f->tracker, &st);
    LNV_CHECK_EQ_U64(st.live_count, 0u);
    lnv_tracking_allocator_destroy(&f->tracker);
}

static bool mot_draw_open_(MotDraw_ *f, float scale)
{
    LnvContextDesc cd = lnv_context_desc_default();
    LnvGpuDeviceDesc gd = lnv_gpu_device_desc_default();
    LnvGpuTextureDesc td = lnv_gpu_texture_desc_default();
    LnvGpuBufferDesc bd;
    LnvUiDesc ud = lnv_ui_desc_default();
    LnvValue bg;

    memset(f, 0, sizeof(*f));
    f->scale = scale > 0.0f ? scale : 1.0f;
    lnv_tracking_allocator_init(&f->tracker, lnv_default_allocator());
    cd.allocator = &f->tracker.iface;
    if (lnv_context_create(&cd, &f->ctx) != LNV_OK) return false;
    gd.backend = LNV_GPU_BACKEND_AUTO;
    gd.flags = LNV_GPU_DEVICE_SOFTWARE;
    if (lnv_gpu_device_create(f->ctx, &gd, &f->dev) != LNV_OK) {
        printf("  SKIP: no software GPU device\n");
        mot_draw_close_(f);
        return false;
    }
    td.width = MOT_W;
    td.height = MOT_H;
    td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_COPY_SRC;
    memset(&bd, 0, sizeof(bd));
    bd.size = (uint32_t)sizeof(bd);
    bd.byte_size = (uint64_t)MOT_W * 4u * MOT_H;
    bd.usage = LNV_GPU_BUFFER_COPY_DST;
    bd.memory = LNV_GPU_MEMORY_READBACK;
    LNV_CHECK_OK(lnv_render2d_create(f->dev, NULL, &f->r2d));
    LNV_CHECK_OK(lnv_gpu_texture_create(f->dev, &td, NULL, &f->tex));
    LNV_CHECK_OK(lnv_gpu_buffer_create(f->dev, &bd, NULL, &f->rb));
    ud.render2d = f->r2d;
    LNV_CHECK_OK(lnv_ui_create(f->ctx, &ud, &f->ui));
    LNV_CHECK_OK(lnv_ui_register_builtin_widgets(f->ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED));
    LNV_CHECK_OK(lnv_ui_enable_motion(f->ui));
    bg = lnv_value_brush(lnv_paint_solid(lnv_color8(0u, 0u, 0u, 255u)));
    LNV_CHECK_OK(lnv_node_set(f->ui, lnv_ui_root(f->ui), LNV_PROP_BACKGROUND, &bg));
    LNV_CHECK_OK(lnv_node_create(f->ui, LNV_WIDGET_ABSOLUTE, &f->page));
    LNV_CHECK_OK(lnv_node_append(f->ui, lnv_ui_root(f->ui), f->page));
    return true;
}

static void mot_one_update_(MotDraw_ *f, int64_t dt_ms)
{
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    f->now_ns += dt_ms * 1000000LL;
    fi.width = (float)MOT_W / f->scale;
    fi.height = (float)MOT_H / f->scale;
    fi.content_scale = f->scale;
    fi.time_ns = f->now_ns;
    LNV_CHECK_OK(lnv_ui_begin_frame(f->ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(f->ui));
}

/* As a program does it: the frame after the first picture comes soon (test_motion_slow_first_frame has one that does not). */
static void mot_step_update_(MotDraw_ *f, int64_t dt_ms)
{
    if (dt_ms > 16) {
        mot_one_update_(f, 16);
        dt_ms -= 16;
    }
    mot_one_update_(f, dt_ms);
}

static void mot_draw_frame_(MotDraw_ *f)
{
    LnvRender2DTarget rt;
    LnvCanvas *c = NULL;
    LnvGpuCommandBuffer *cmd = NULL;
    LnvGpuTextureRegion reg;
    memset(&rt, 0, sizeof(rt));
    rt.size = (uint32_t)sizeof(rt);
    rt.texture = f->tex;
    rt.content_scale = f->scale;
    rt.load = LNV_GPU_LOAD_CLEAR;
    rt.clear_color = lnv_color8(0u, 0u, 0u, 255u);
    LNV_CHECK_OK(lnv_gpu_begin_frame(f->dev, NULL));
    LNV_CHECK_OK(lnv_render2d_begin(f->r2d, &rt, &c));
    LNV_CHECK_OK(lnv_ui_draw(f->ui, c));
    LNV_CHECK_OK(lnv_render2d_end(f->r2d, c, NULL));
    LNV_CHECK_OK(lnv_gpu_acquire_command_buffer(f->dev, &cmd));
    memset(&reg, 0, sizeof(reg));
    reg.width = MOT_W;
    reg.height = MOT_H;
    lnv_gpu_cmd_copy_texture_to_buffer(cmd, f->tex, &reg, f->rb, 0u, MOT_W * 4u);
    LNV_CHECK_OK(lnv_gpu_submit(f->dev, cmd));
    LNV_CHECK_OK(lnv_gpu_end_frame(f->dev));
    LNV_CHECK_OK(lnv_gpu_wait_idle(f->dev));
    LNV_CHECK_OK(lnv_gpu_buffer_read(f->dev, f->rb, 0u, f->px, sizeof(f->px)));
}

static void mot_step_and_draw_(MotDraw_ *f, int64_t dt_ms)
{
    mot_step_update_(f, dt_ms);
    mot_draw_frame_(f);
}

static LnvNode mot_box_(MotDraw_ *f, LnvNode parent, float x, float y, float w, float h, LnvColor8 col)
{
    LnvNode n = {0u};
    LnvValue v = lnv_value_brush(lnv_paint_solid(col));
    LNV_CHECK_OK(lnv_node_create(f->ui, LNV_WIDGET_PANEL, &n));
    LNV_CHECK_OK(lnv_node_set_length(f->ui, n, LNV_PROP_ABSOLUTE_LEFT, lnv_length_dp(x)));
    LNV_CHECK_OK(lnv_node_set_length(f->ui, n, LNV_PROP_ABSOLUTE_TOP, lnv_length_dp(y)));
    LNV_CHECK_OK(lnv_node_set_length(f->ui, n, LNV_PROP_WIDTH, lnv_length_dp(w)));
    LNV_CHECK_OK(lnv_node_set_length(f->ui, n, LNV_PROP_HEIGHT, lnv_length_dp(h)));
    LNV_CHECK_OK(lnv_node_set(f->ui, n, LNV_PROP_BACKGROUND, &v));
    LNV_CHECK_OK(lnv_node_append(f->ui, parent, n));
    return n;
}

static const unsigned char *mot_px_(const MotDraw_ *f, int x, int y)
{
    return &f->px[((uint32_t)y * MOT_W + (uint32_t)x) * 4u];
}

/* Find the bounding box of pixels with channel > 128 on the given RGB channel (0/1/2). */
static bool mot_find_bbox_(const MotDraw_ *f, int ch, int *x0, int *y0, int *x1, int *y1)
{
    int x, y;
    bool any = false;
    *x0 = (int)MOT_W; *y0 = (int)MOT_H; *x1 = -1; *y1 = -1;
    for (y = 0; y < (int)MOT_H; ++y) {
        for (x = 0; x < (int)MOT_W; ++x) {
            if (mot_px_(f, x, y)[ch] > 128u) {
                if (x < *x0) *x0 = x;
                if (y < *y0) *y0 = y;
                if (x > *x1) *x1 = x;
                if (y > *y1) *y1 = y;
                any = true;
            }
        }
    }
    return any;
}

static void test_motion_enter_formulas_and_directions(void)
{
    MotDraw_ f;
    LnvNode b_fade, b_up, b_cancel, b_rtl_left, b_scale;
    LnvValue vf, vd;
    LnvEasing decel = lnv_easing_preset(LNV_EASE_DECELERATE);
    float ease_half = lnv_ease_eval(&decel, 0.5f);
    int x0, y0, x1, y1;

    if (!mot_draw_open_(&f, 1.0f)) return;
    /* Prime frame 0 so `f.page` is already shown. */
    mot_step_and_draw_(&f, 16);

    /* 1. Fade-only enter (default 250ms) + slow-first-layout test (update without draw, then draw later). */
    b_fade = mot_box_(&f, f.page, 10.0f, 10.0f, 30.0f, 30.0f, lnv_color8(255u, 0u, 0u, 255u));
    vf = lnv_value_flags(MOT_FADE);
    LNV_CHECK_OK(lnv_node_set(f.ui, b_fade, LNV_PROP_ENTER_MOTION, &vf));

    /* Update at t+16ms WITHOUT draw, then update + draw at t+216ms: first draw must STILL be at t=0 (opacity 0)! */
    mot_step_update_(&f, 16);
    LNV_CHECK(lnv_ui_needs_frame(f.ui, NULL));
    mot_step_and_draw_(&f, 200);
    LNV_CHECK_EQ_INT((int)mot_px_(&f, 25, 25)[0], 0); /* invisible at t=0, slow layout did NOT eat animation */

    /* Halfway: +125ms -> opacity = ease_decel(0.5). */
    mot_step_and_draw_(&f, 125);
    {
        int got = (int)mot_px_(&f, 25, 25)[0];
        int expect = (int)lroundf(255.0f * ease_half);
        LNV_CHECK(abs(got - expect) <= 4);
    }
    /* End: +125ms -> full 255, settled. */
    mot_step_and_draw_(&f, 125);
    LNV_CHECK_EQ_INT((int)mot_px_(&f, 25, 25)[0], 255);
    LNV_CHECK(!lnv_ui_needs_frame(f.ui, NULL));
    lnv_node_destroy(f.ui, b_fade);
    mot_step_and_draw_(&f, 16);

    /* 2. Up direction (starts below by +40, duration 200ms) + hit-test uses FINAL bounds, not drawn position. */
    b_up = mot_box_(&f, f.page, 20.0f, 20.0f, 40.0f, 20.0f, lnv_color8(0u, 255u, 0u, 255u));
    vf = lnv_value_flags(MOT_UP);
    vd = mot_dur_(200000000LL);
    LNV_CHECK_OK(lnv_node_set(f.ui, b_up, LNV_PROP_ENTER_MOTION, &vf));
    LNV_CHECK_OK(lnv_node_set(f.ui, b_up, LNV_PROP_MOTION_DISTANCE, &(LnvValue){LNV_VALUE_FLOAT, {.f = 40.0f}}));
    LNV_CHECK_OK(lnv_node_set(f.ui, b_up, LNV_PROP_MOTION_DURATION, &vd));
    mot_step_and_draw_(&f, 16);
    LNV_CHECK(mot_find_bbox_(&f, 1, &x0, &y0, &x1, &y1));
    LNV_CHECK(abs(y0 - 60) <= 1); /* y=20 + 40 = 60 at t=0 */
    /* Hit-test hits FINAL rect (30, 30), NOT drawn rect (30, 70)! */
    LNV_CHECK_EQ_U64(lnv_ui_hit_test(f.ui, lnv_vec2(30.0f, 30.0f)).id, b_up.id);
    LNV_CHECK(lnv_ui_hit_test(f.ui, lnv_vec2(30.0f, 70.0f)).id != b_up.id);
    /* Halfway (+100ms): y = 20 + 40 * (1 - ease_half). */
    mot_step_and_draw_(&f, 100);
    LNV_CHECK(mot_find_bbox_(&f, 1, &x0, &y0, &x1, &y1));
    LNV_CHECK(abs(y0 - (int)lroundf(20.0f + 40.0f * (1.0f - ease_half))) <= 2);
    lnv_node_destroy(f.ui, b_up);
    mot_step_and_draw_(&f, 16);

    /* 3. Opposite directions cancel out (UP|DOWN and LEFT|RIGHT -> 0 shift). */
    b_cancel = mot_box_(&f, f.page, 50.0f, 50.0f, 24.0f, 24.0f, lnv_color8(0u, 0u, 255u, 255u));
    vf = lnv_value_flags(MOT_UP | MOT_DOWN | MOT_LEFT | MOT_RIGHT);
    LNV_CHECK_OK(lnv_node_set(f.ui, b_cancel, LNV_PROP_ENTER_MOTION, &vf));
    LNV_CHECK_OK(lnv_node_set_float(f.ui, b_cancel, LNV_PROP_MOTION_DISTANCE, 40.0f));
    mot_step_and_draw_(&f, 16);
    LNV_CHECK(mot_find_bbox_(&f, 2, &x0, &y0, &x1, &y1));
    LNV_CHECK(abs(x0 - 50) <= 1 && abs(y0 - 50) <= 1);
    lnv_node_destroy(f.ui, b_cancel);
    mot_step_and_draw_(&f, 16);

    /* 4. RTL does NOT flip left/right: LEFT always starts at +dist (right) and moves left! */
    LNV_CHECK_OK(lnv_node_set_enum(f.ui, f.page, LNV_PROP_DIRECTION, 2u)); /* RTL */
    b_rtl_left = mot_box_(&f, f.page, 80.0f, 40.0f, 30.0f, 20.0f, lnv_color8(255u, 0u, 0u, 255u));
    vf = lnv_value_flags(MOT_LEFT);
    LNV_CHECK_OK(lnv_node_set(f.ui, b_rtl_left, LNV_PROP_ENTER_MOTION, &vf));
    LNV_CHECK_OK(lnv_node_set_float(f.ui, b_rtl_left, LNV_PROP_MOTION_DISTANCE, 30.0f));
    mot_step_and_draw_(&f, 16);
    LNV_CHECK(mot_find_bbox_(&f, 0, &x0, &y0, &x1, &y1));
    LNV_CHECK(abs(x0 - 110) <= 1); /* 80 + 30 = 110, NOT flipped to 50 */
    lnv_node_destroy(f.ui, b_rtl_left);
    LNV_CHECK_OK(lnv_node_set_enum(f.ui, f.page, LNV_PROP_DIRECTION, 1u));
    mot_step_and_draw_(&f, 16);

    /* 5. Scale (motionScale = 0.5 around center): 40x40 at (60,60) starts as 20x20 at (70,70). */
    b_scale = mot_box_(&f, f.page, 60.0f, 60.0f, 40.0f, 40.0f, lnv_color8(0u, 255u, 0u, 255u));
    vf = lnv_value_flags(MOT_SCALE);
    LNV_CHECK_OK(lnv_node_set(f.ui, b_scale, LNV_PROP_ENTER_MOTION, &vf));
    LNV_CHECK_OK(lnv_node_set_float(f.ui, b_scale, LNV_PROP_MOTION_SCALE, 0.5f));
    mot_step_and_draw_(&f, 16);
    LNV_CHECK(mot_find_bbox_(&f, 1, &x0, &y0, &x1, &y1));
    LNV_CHECK(abs(x0 - 70) <= 1 && abs(y0 - 70) <= 1);
    LNV_CHECK(abs((x1 - x0 + 1) - 20) <= 2 && abs((y1 - y0 + 1) - 20) <= 2);

    mot_draw_close_(&f);

    /* 6. HiDPI content_scale = 1.25: 32 DIP offset = 40 physical pixels! */
    if (!mot_draw_open_(&f, 1.25f)) return;
    mot_step_and_draw_(&f, 16);
    b_up = mot_box_(&f, f.page, 16.0f, 16.0f, 32.0f, 16.0f, lnv_color8(0u, 255u, 0u, 255u));
    vf = lnv_value_flags(MOT_UP);
    LNV_CHECK_OK(lnv_node_set(f.ui, b_up, LNV_PROP_ENTER_MOTION, &vf));
    LNV_CHECK_OK(lnv_node_set_float(f.ui, b_up, LNV_PROP_MOTION_DISTANCE, 32.0f));
    mot_step_and_draw_(&f, 16);
    LNV_CHECK(mot_find_bbox_(&f, 1, &x0, &y0, &x1, &y1));
    /* (16 + 32) * 1.25 = 60 px! */
    LNV_CHECK(abs(y0 - 60) <= 2);
    mot_draw_close_(&f);
}

static void test_motion_enter_parent_appear_popup_vis_stagger_reduced(void)
{
    MotDraw_ f;
    LnvNode c_no_appear, c_appear, page2, child_of_page2, vis_box, pop, stag_row, stag_kids[22];
    LnvPopupDesc pd = lnv_popup_desc_default();
    LnvValue vf, vd;
    int64_t deadline = 0;
    uint32_t i;

    if (!mot_draw_open_(&f, 1.0f)) return;

    /* 1. Initial frame (parent NOT previously shown): only `appear` enters! */
    c_no_appear = mot_box_(&f, f.page, 10.0f, 10.0f, 20.0f, 20.0f, lnv_color8(255u, 0u, 0u, 255u));
    c_appear = mot_box_(&f, f.page, 40.0f, 10.0f, 20.0f, 20.0f, lnv_color8(0u, 255u, 0u, 255u));
    vf = lnv_value_flags(MOT_FADE);
    LNV_CHECK_OK(lnv_node_set(f.ui, c_no_appear, LNV_PROP_ENTER_MOTION, &vf));
    vf = lnv_value_flags(MOT_FADE | MOT_APPEAR);
    LNV_CHECK_OK(lnv_node_set(f.ui, c_appear, LNV_PROP_ENTER_MOTION, &vf));
    mot_step_and_draw_(&f, 16);
    LNV_CHECK_EQ_INT((int)mot_px_(&f, 20, 20)[0], 255); /* did NOT enter */
    LNV_CHECK_EQ_INT((int)mot_px_(&f, 50, 20)[1], 0);   /* DID enter (appear) -> opacity 0 at t=0 */
    lnv_ui_finish_motion(f.ui);
    mot_step_and_draw_(&f, 16);
    LNV_CHECK_EQ_INT((int)mot_px_(&f, 50, 20)[1], 255);

    /* 2. Adding a whole new page to already-shown parent: page enters, its child without appear does NOT! */
    LNV_CHECK_OK(lnv_node_create(f.ui, LNV_WIDGET_ABSOLUTE, &page2));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, page2, LNV_PROP_ABSOLUTE_LEFT, lnv_length_dp(80.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, page2, LNV_PROP_ABSOLUTE_TOP, lnv_length_dp(10.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, page2, LNV_PROP_WIDTH, lnv_length_dp(40.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, page2, LNV_PROP_HEIGHT, lnv_length_dp(40.0f)));
    vf = lnv_value_flags(MOT_UP); /* page2 slides up (stays opaque) */
    LNV_CHECK_OK(lnv_node_set(f.ui, page2, LNV_PROP_ENTER_MOTION, &vf));
    LNV_CHECK_OK(lnv_node_append(f.ui, f.page, page2));
    child_of_page2 = mot_box_(&f, page2, 0.0f, 0.0f, 30.0f, 30.0f, lnv_color8(0u, 0u, 255u, 255u));
    vf = lnv_value_flags(MOT_FADE); /* child has fade WITHOUT appear -> must stay opaque (blue visible!) */
    LNV_CHECK_OK(lnv_node_set(f.ui, child_of_page2, LNV_PROP_ENTER_MOTION, &vf));
    mot_step_and_draw_(&f, 16);
    /* Page2 is shifted down by +16 (to y=26..56), child inside is opaque blue (not faded to 0)! */
    LNV_CHECK_EQ_INT((int)mot_px_(&f, 95, 40)[2], 255);
    lnv_ui_finish_motion(f.ui);
    mot_step_and_draw_(&f, 16);

    /* 3. Visibility hidden/collapsed -> visible triggers enter! */
    vis_box = mot_box_(&f, f.page, 140.0f, 10.0f, 30.0f, 30.0f, lnv_color8(255u, 0u, 0u, 255u));
    mot_step_and_draw_(&f, 16);
    vf = lnv_value_flags(MOT_FADE);
    LNV_CHECK_OK(lnv_node_set(f.ui, vis_box, LNV_PROP_ENTER_MOTION, &vf));
    LNV_CHECK_OK(lnv_node_set_enum(f.ui, vis_box, LNV_PROP_VISIBILITY, 1u)); /* hidden */
    mot_step_and_draw_(&f, 16);
    LNV_CHECK_EQ_INT((int)mot_px_(&f, 155, 25)[0], 0);
    LNV_CHECK_OK(lnv_node_set_enum(f.ui, vis_box, LNV_PROP_VISIBILITY, 0u)); /* visible -> enters! */
    mot_step_and_draw_(&f, 16);
    LNV_CHECK_EQ_INT((int)mot_px_(&f, 155, 25)[0], 0); /* opacity 0 at t=0 */
    LNV_CHECK(lnv_ui_needs_frame(f.ui, NULL));
    mot_step_and_draw_(&f, 260);
    LNV_CHECK_EQ_INT((int)mot_px_(&f, 155, 25)[0], 255);

    /* 4. Popup open triggers enter; shifting anchor while open does NOT re-enter! */
    LNV_CHECK_OK(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &pop));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, pop, LNV_PROP_WIDTH, lnv_length_dp(40.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, pop, LNV_PROP_HEIGHT, lnv_length_dp(40.0f)));
    {
        LnvValue bg = lnv_value_brush(lnv_paint_solid(lnv_color8(255u, 255u, 0u, 255u)));
        LNV_CHECK_OK(lnv_node_set(f.ui, pop, LNV_PROP_BACKGROUND, &bg));
    }
    vf = lnv_value_flags(MOT_FADE);
    LNV_CHECK_OK(lnv_node_set(f.ui, pop, LNV_PROP_ENTER_MOTION, &vf));
    pd.content = pop;
    pd.placement = LNV_POPUP_CENTER;
    LNV_CHECK_OK(lnv_ui_open_popup(f.ui, &pd));
    mot_step_and_draw_(&f, 16);
    LNV_CHECK_EQ_INT((int)mot_px_(&f, 128, 80)[0], 0); /* popup fades in from 0 */
    LNV_CHECK(lnv_ui_needs_frame(f.ui, NULL));
    mot_step_and_draw_(&f, 260);
    LNV_CHECK_EQ_INT((int)mot_px_(&f, 128, 80)[0], 255);
    LNV_CHECK(!lnv_ui_needs_frame(f.ui, NULL));
    lnv_ui_close_popup(f.ui, pop);
    lnv_node_destroy(f.ui, pop);
    mot_step_and_draw_(&f, 16);

    /* 5. Stagger + needs_frame deadline + 20-step cap! */
    LNV_CHECK_OK(lnv_node_create(f.ui, LNV_WIDGET_ROW, &stag_row));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, stag_row, LNV_PROP_ABSOLUTE_LEFT, lnv_length_dp(0.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, stag_row, LNV_PROP_ABSOLUTE_TOP, lnv_length_dp(90.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, stag_row, LNV_PROP_WIDTH, lnv_length_dp(240.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, stag_row, LNV_PROP_HEIGHT, lnv_length_dp(20.0f)));
    vd = mot_dur_(100000000LL); /* 100ms stagger */
    LNV_CHECK_OK(lnv_node_set(f.ui, stag_row, LNV_PROP_MOTION_STAGGER, &vd));
    LNV_CHECK_OK(lnv_node_append(f.ui, f.page, stag_row));
    mot_step_and_draw_(&f, 16); /* stag_row is now shown */

    vf = lnv_value_flags(MOT_FADE);
    vd = mot_dur_(20000000LL); /* 20ms duration so kid 0 finishes BEFORE kid 1 starts at 100ms! */
    for (i = 0u; i < 22u; ++i) {
        LnvValue bg = lnv_value_brush(lnv_paint_solid(lnv_color8(0u, 255u, 255u, 255u)));
        LNV_CHECK_OK(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &stag_kids[i]));
        LNV_CHECK_OK(lnv_node_set_length(f.ui, stag_kids[i], LNV_PROP_WIDTH, lnv_length_dp(10.0f)));
        LNV_CHECK_OK(lnv_node_set_length(f.ui, stag_kids[i], LNV_PROP_HEIGHT, lnv_length_dp(20.0f)));
        LNV_CHECK_OK(lnv_node_set(f.ui, stag_kids[i], LNV_PROP_BACKGROUND, &bg));
        LNV_CHECK_OK(lnv_node_set(f.ui, stag_kids[i], LNV_PROP_ENTER_MOTION, &vf));
        LNV_CHECK_OK(lnv_node_set(f.ui, stag_kids[i], LNV_PROP_MOTION_DURATION, &vd));
        LNV_CHECK_OK(lnv_node_append(f.ui, stag_row, stag_kids[i]));
    }
    mot_step_and_draw_(&f, 16);
    {
        int64_t t0 = f.now_ns;
        /* At t0+30ms: kid 0 (0..20ms) is DONE, kid 1 starts at t0+100ms -> ONLY staggered kids waiting! */
        mot_step_and_draw_(&f, 30);
        LNV_CHECK_EQ_INT((int)mot_px_(&f, 5, 100)[1], 255);  /* kid 0 done */
        LNV_CHECK_EQ_INT((int)mot_px_(&f, 15, 100)[1], 0);   /* kid 1 waiting -> invisible */
        LNV_CHECK(!lnv_ui_needs_frame(f.ui, &deadline));
        LNV_CHECK(deadline == t0 + 100000000LL);
        /* At t0 + 20*100ms + 20ms = t0 + 2020ms: kid 21 (clamped at 20 steps!) MUST also be done! */
        mot_step_and_draw_(&f, 1995);
        LNV_CHECK(!lnv_ui_needs_frame(f.ui, &deadline));
        LNV_CHECK(deadline == INT64_MAX);
        LNV_CHECK_EQ_INT((int)mot_px_(&f, 215, 100)[1], 255); /* kid 21 visible */
    }

    /* 6. Reduced motion: non-fade snaps at once; fade-only kept & capped at 150ms! */
    lnv_anim_driver_set_reduced_motion(lnv_ui_anim_driver(f.ui), true);
    {
        LnvNode rm_up = mot_box_(&f, f.page, 10.0f, 120.0f, 20.0f, 20.0f, lnv_color8(255u, 0u, 0u, 255u));
        LnvNode rm_fade = mot_box_(&f, f.page, 50.0f, 120.0f, 20.0f, 20.0f, lnv_color8(0u, 255u, 0u, 255u));
        vf = lnv_value_flags(MOT_UP | MOT_SCALE);
        LNV_CHECK_OK(lnv_node_set(f.ui, rm_up, LNV_PROP_ENTER_MOTION, &vf));
        LNV_CHECK_OK(lnv_node_set_float(f.ui, rm_up, LNV_PROP_MOTION_DISTANCE, 30.0f));
        vf = lnv_value_flags(MOT_FADE | MOT_UP | MOT_SCALE);
        vd = mot_dur_(400000000LL); /* 400ms -> capped to 150ms */
        LNV_CHECK_OK(lnv_node_set(f.ui, rm_fade, LNV_PROP_ENTER_MOTION, &vf));
        LNV_CHECK_OK(lnv_node_set_float(f.ui, rm_fade, LNV_PROP_MOTION_DISTANCE, 30.0f));
        LNV_CHECK_OK(lnv_node_set(f.ui, rm_fade, LNV_PROP_MOTION_DURATION, &vd));
        mot_step_and_draw_(&f, 16);
        LNV_CHECK_EQ_INT((int)mot_px_(&f, 20, 130)[0], 255); /* rm_up snapped immediately at (10,120) */
        LNV_CHECK_EQ_INT((int)mot_px_(&f, 60, 130)[1], 0);   /* rm_fade starts invisible */
        mot_step_and_draw_(&f, 75);
        LNV_CHECK((int)mot_px_(&f, 60, 130)[1] > 80);        /* rm_fade fading IN PLACE (no UP shift!) */
        mot_step_and_draw_(&f, 75);                          /* 150ms total -> DONE! */
        LNV_CHECK_EQ_INT((int)mot_px_(&f, 60, 130)[1], 255);
        LNV_CHECK(!lnv_ui_needs_frame(f.ui, NULL));
    }

    mot_draw_close_(&f);
}

static void test_motion_move_spring_retarget_and_size(void)
{
    MotDraw_ f;
    LnvNode box, panel, child;
    LnvValue vd;
    int x0, y0, x1, y1;

    if (!mot_draw_open_(&f, 1.0f)) return;
    box = mot_box_(&f, f.page, 10.0f, 20.0f, 30.0f, 30.0f, lnv_color8(255u, 0u, 0u, 255u));
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, box, LNV_PROP_MOVE_MOTION, true));
    vd = mot_dur_(350000000LL);
    LNV_CHECK_OK(lnv_node_set(f.ui, box, LNV_PROP_MOTION_DURATION, &vd));
    mot_step_and_draw_(&f, 16); /* prime initial position (10, 20) */
    LNV_CHECK(!lnv_ui_needs_frame(f.ui, NULL));

    /* 1. Move x: 10 -> 110 (critically damped, bounce = 0). */
    LNV_CHECK_OK(lnv_node_set_length(f.ui, box, LNV_PROP_ABSOLUTE_LEFT, lnv_length_dp(110.0f)));
    mot_step_and_draw_(&f, 16);
    LNV_CHECK(lnv_ui_needs_frame(f.ui, NULL));
    LNV_CHECK(mot_find_bbox_(&f, 0, &x0, &y0, &x1, &y1));
    LNV_CHECK(abs(x0 - 10) <= 1); /* starts at old drawn position x=10 */
    /* Hit-test uses FINAL bounds (120, 30), NOT drawn (20, 30)! */
    LNV_CHECK_EQ_U64(lnv_ui_hit_test(f.ui, lnv_vec2(120.0f, 30.0f)).id, box.id);
    LNV_CHECK(lnv_ui_hit_test(f.ui, lnv_vec2(20.0f, 30.0f)).id != box.id);

    /* Formula check at +100ms against lnv_spring_eval. */
    mot_step_and_draw_(&f, 100);
    {
        float omega = 6.28318530718f / 0.35f;
        LnvSpringParams sp = lnv_spring_from_ratio(1.0f, omega * omega);
        LnvSpringSample samp;
        sp.rest_delta = 0.05f;
        sp.rest_velocity = 0.25f;
        lnv_spring_eval(&sp, 10.0f, 110.0f, 0.0f, 0.100, &samp);
        LNV_CHECK(mot_find_bbox_(&f, 0, &x0, &y0, &x1, &y1));
        LNV_CHECK(abs(x0 - (int)lroundf(samp.value)) <= 2);
        LNV_CHECK(x0 <= 110); /* bounce=0 never overshoots */
    }
    lnv_ui_finish_motion(f.ui);
    mot_step_and_draw_(&f, 16);
    LNV_CHECK(mot_find_bbox_(&f, 0, &x0, &y0, &x1, &y1));
    LNV_CHECK(abs(x0 - 110) <= 1);
    LNV_CHECK(!lnv_ui_needs_frame(f.ui, NULL));

    /* 2. Mid-flight retarget continuity: reverse 110 -> 10 -> 180 mid-flight, check C1 continuity! */
    LNV_CHECK_OK(lnv_node_set_length(f.ui, box, LNV_PROP_ABSOLUTE_LEFT, lnv_length_dp(10.0f)));
    mot_step_and_draw_(&f, 16); /* t=0: at 110 */
    mot_step_and_draw_(&f, 16);
    mot_step_and_draw_(&f, 16);
    mot_step_and_draw_(&f, 16); /* t=48ms: moving left fast */
    {
        int x_before_rev, x_at_rev, x_after_rev;
        LNV_CHECK(mot_find_bbox_(&f, 0, &x_before_rev, &y0, &x1, &y1));
        LNV_CHECK(x_before_rev < 95 && x_before_rev > 20);
        /* Reverse target to 180 on this frame! */
        LNV_CHECK_OK(lnv_node_set_length(f.ui, box, LNV_PROP_ABSOLUTE_LEFT, lnv_length_dp(180.0f)));
        mot_step_and_draw_(&f, 16);
        LNV_CHECK(mot_find_bbox_(&f, 0, &x_at_rev, &y0, &x1, &y1));
        /* Velocity was negative right before retarget -> position continues smoothly (no sudden jump right)! */
        LNV_CHECK(x_at_rev <= x_before_rev + 2);
        LNV_CHECK(abs(x_at_rev - x_before_rev) <= 30);
        mot_step_and_draw_(&f, 16);
        LNV_CHECK(mot_find_bbox_(&f, 0, &x_after_rev, &y0, &x1, &y1));
        LNV_CHECK(abs(x_after_rev - x_at_rev) <= 30);
    }
    lnv_ui_finish_motion(f.ui);
    mot_step_and_draw_(&f, 16);

    /* 3. Bounce > 0 (0.5) overshoots target! */
    LNV_CHECK_OK(lnv_node_set_float(f.ui, box, LNV_PROP_MOTION_BOUNCE, 0.5f));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, box, LNV_PROP_ABSOLUTE_LEFT, lnv_length_dp(60.0f)));
    mot_step_and_draw_(&f, 16);
    {
        int min_x = 999;
        int k;
        for (k = 0; k < 25; ++k) {
            mot_step_and_draw_(&f, 16);
            if (mot_find_bbox_(&f, 0, &x0, &y0, &x1, &y1) && x0 < min_x) min_x = x0;
        }
        LNV_CHECK(min_x < 56); /* overshot past 60 toward left! */
    }
    lnv_node_destroy(f.ui, box);
    mot_step_and_draw_(&f, 16);

    /* 4. Size change: background & clip animate intermediate width; child stays at final arranged rect (unscaled)! */
    panel = mot_box_(&f, f.page, 10.0f, 70.0f, 40.0f, 40.0f, lnv_color8(255u, 0u, 0u, 255u));
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, panel, LNV_PROP_MOVE_MOTION, true));
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, panel, LNV_PROP_CLIP, true));
    {
        LnvValue pad0 = lnv_value_thickness(lnv_thickness_all(0.0f));
        LNV_CHECK_OK(lnv_node_set(f.ui, panel, LNV_PROP_PADDING, &pad0));
        LNV_CHECK_OK(lnv_node_set(f.ui, panel, LNV_PROP_BORDER_THICKNESS, &pad0));
    }
    LNV_CHECK_OK(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &child));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, child, LNV_PROP_WIDTH, lnv_length_dp(20.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, child, LNV_PROP_HEIGHT, lnv_length_dp(20.0f)));
    LNV_CHECK_OK(lnv_node_set_enum(f.ui, child, LNV_PROP_H_ALIGN, LNV_PROP_H_ALIGN_END));
    {
        LnvValue bg = lnv_value_brush(lnv_paint_solid(lnv_color8(0u, 255u, 0u, 255u)));
        LNV_CHECK_OK(lnv_node_set(f.ui, child, LNV_PROP_BACKGROUND, &bg));
    }
    LNV_CHECK_OK(lnv_node_append(f.ui, panel, child));
    mot_step_and_draw_(&f, 16);

    /* Expand panel width 40 -> 140! */
    LNV_CHECK_OK(lnv_node_set_length(f.ui, panel, LNV_PROP_WIDTH, lnv_length_dp(140.0f)));
    mot_step_and_draw_(&f, 16); /* t=0: panel draws at 40px wide, green child at x=120..140 is clipped! */
    LNV_CHECK(mot_find_bbox_(&f, 0, &x0, &y0, &x1, &y1));
    LNV_CHECK(abs((x1 - x0 + 1) - 40) <= 2);
    LNV_CHECK(!mot_find_bbox_(&f, 1, &x0, &y0, &x1, &y1)); /* child clipped by intermediate width 40 */

    mot_step_and_draw_(&f, 80); /* mid-way: red panel strictly between 55 and 125 wide */
    LNV_CHECK(mot_find_bbox_(&f, 0, &x0, &y0, &x1, &y1));
    LNV_CHECK((x1 - x0 + 1) > 55 && (x1 - x0 + 1) < 125);

    lnv_ui_finish_motion(f.ui);
    mot_step_and_draw_(&f, 16); /* settled: green child visible at x=130..149 */
    LNV_CHECK(mot_find_bbox_(&f, 1, &x0, &y0, &x1, &y1));
    LNV_CHECK(abs(x0 - 130) <= 2 && abs((x1 - x0 + 1) - 20) <= 2);

    mot_draw_close_(&f);
}

static void test_motion_move_reparent_and_noslide_cases(void)
{
    MotDraw_ f;
    LnvNode host_a, host_b, card, sv, sv_col, sv_item;
    LnvValue vf;
    int x0, y0, x1, y1;

    if (!mot_draw_open_(&f, 1.0f)) return;
    /* Two containers at (10,10) and (130,60). */
    LNV_CHECK_OK(lnv_node_create(f.ui, LNV_WIDGET_STACK, &host_a));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, host_a, LNV_PROP_ABSOLUTE_LEFT, lnv_length_dp(10.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, host_a, LNV_PROP_ABSOLUTE_TOP, lnv_length_dp(10.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, host_a, LNV_PROP_WIDTH, lnv_length_dp(40.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, host_a, LNV_PROP_HEIGHT, lnv_length_dp(40.0f)));
    LNV_CHECK_OK(lnv_node_append(f.ui, f.page, host_a));

    LNV_CHECK_OK(lnv_node_create(f.ui, LNV_WIDGET_STACK, &host_b));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, host_b, LNV_PROP_ABSOLUTE_LEFT, lnv_length_dp(130.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, host_b, LNV_PROP_ABSOLUTE_TOP, lnv_length_dp(60.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, host_b, LNV_PROP_WIDTH, lnv_length_dp(40.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, host_b, LNV_PROP_HEIGHT, lnv_length_dp(40.0f)));
    LNV_CHECK_OK(lnv_node_append(f.ui, f.page, host_b));

    card = mot_box_(&f, host_a, 0.0f, 0.0f, 30.0f, 30.0f, lnv_color8(0u, 255u, 0u, 255u));
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, card, LNV_PROP_MOVE_MOTION, true));
    vf = lnv_value_flags(MOT_FADE); /* must NOT trigger enter on reparent! */
    LNV_CHECK_OK(lnv_node_set(f.ui, card, LNV_PROP_ENTER_MOTION, &vf));
    mot_step_and_draw_(&f, 16);

    /* 1. Reparent card from host_a -> host_b: starts at old window rect (10,10), opaque, slides to (130,60)! */
    LNV_CHECK_OK(lnv_node_detach(f.ui, card));
    LNV_CHECK_OK(lnv_node_append(f.ui, host_b, card));
    mot_step_and_draw_(&f, 16);
    LNV_CHECK(lnv_ui_needs_frame(f.ui, NULL));
    LNV_CHECK(mot_find_bbox_(&f, 1, &x0, &y0, &x1, &y1));
    LNV_CHECK(abs(x0 - 10) <= 2 && abs(y0 - 10) <= 2); /* starts at old window position, NOT faded to 0 */
    mot_step_and_draw_(&f, 100);
    LNV_CHECK(mot_find_bbox_(&f, 1, &x0, &y0, &x1, &y1));
    LNV_CHECK(x0 > 30 && x0 < 120 && y0 > 20 && y0 < 55); /* mid-flight */
    lnv_ui_finish_motion(f.ui);
    mot_step_and_draw_(&f, 16);
    LNV_CHECK(mot_find_bbox_(&f, 1, &x0, &y0, &x1, &y1));
    LNV_CHECK(abs(x0 - 130) <= 2 && abs(y0 - 60) <= 2);

    /* 2. No-slide: sub-half-pixel move (< 0.5 DIP). */
    LNV_CHECK_OK(lnv_node_set_length(f.ui, host_b, LNV_PROP_ABSOLUTE_LEFT, lnv_length_dp(130.2f)));
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, host_b, LNV_PROP_MOVE_MOTION, true));
    mot_step_and_draw_(&f, 16);
    LNV_CHECK(!lnv_ui_needs_frame(f.ui, NULL));

    /* 3. No-slide: viewport resize frame! */
    {
        LnvUiFrameInfo fi = lnv_ui_frame_info_default();
        LNV_CHECK_OK(lnv_node_set_length(f.ui, host_b, LNV_PROP_ABSOLUTE_LEFT, lnv_length_dp(50.0f)));
        f.now_ns += 16000000LL;
        fi.width = (float)MOT_W - 20.0f; /* viewport resized! */
        fi.height = (float)MOT_H;
        fi.content_scale = 1.0f;
        fi.time_ns = f.now_ns;
        LNV_CHECK_OK(lnv_ui_begin_frame(f.ui, &fi));
        LNV_CHECK_OK(lnv_ui_update(f.ui));
        LNV_CHECK(!lnv_ui_needs_frame(f.ui, NULL));
    }
    mot_step_and_draw_(&f, 16); /* restore full width */

    /* 4. No-slide: ScrollView scrolling does not trigger moveMotion on its content or children! */
    LNV_CHECK_OK(lnv_node_create(f.ui, LNV_WIDGET_SCROLL_VIEW, &sv));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, sv, LNV_PROP_ABSOLUTE_LEFT, lnv_length_dp(10.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, sv, LNV_PROP_ABSOLUTE_TOP, lnv_length_dp(80.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, sv, LNV_PROP_WIDTH, lnv_length_dp(80.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, sv, LNV_PROP_HEIGHT, lnv_length_dp(60.0f)));
    LNV_CHECK_OK(lnv_node_append(f.ui, f.page, sv));
    LNV_CHECK_OK(lnv_node_create(f.ui, LNV_WIDGET_COLUMN, &sv_col));
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, sv_col, LNV_PROP_MOVE_MOTION, true));
    LNV_CHECK_OK(lnv_node_append(f.ui, sv, sv_col));
    sv_item = mot_box_(&f, sv_col, 0.0f, 0.0f, 60.0f, 200.0f, lnv_color8(0u, 0u, 255u, 255u));
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, sv_item, LNV_PROP_MOVE_MOTION, true));
    mot_step_and_draw_(&f, 16);
    {
        LnvValue so;
        memset(&so, 0, sizeof(so));
        so.type = LNV_VALUE_POINT;
        so.u.vec2 = lnv_vec2(0.0f, 40.0f);
        LNV_CHECK_OK(lnv_node_set(f.ui, sv, LNV_PROP_SCROLL_OFFSET, &so));
    }
    mot_step_and_draw_(&f, 16);
    LNV_CHECK_EQ_U64((lnv_ui_get_node_(f.ui, sv_col)->layout.motion_flags & LNV_UI_MOT_ACTIVE), 0u);
    LNV_CHECK_EQ_U64((lnv_ui_get_node_(f.ui, sv_item)->layout.motion_flags & LNV_UI_MOT_ACTIVE), 0u);

    /* 5. No-slide: reduced_motion snaps immediately! */
    lnv_anim_driver_set_reduced_motion(lnv_ui_anim_driver(f.ui), true);
    LNV_CHECK_OK(lnv_node_set_length(f.ui, host_b, LNV_PROP_ABSOLUTE_LEFT, lnv_length_dp(150.0f)));
    mot_step_and_draw_(&f, 16);
    LNV_CHECK_EQ_U64((lnv_ui_get_node_(f.ui, host_b)->layout.motion_flags & LNV_UI_MOT_ACTIVE), 0u);

    mot_draw_close_(&f);
}

/* ==== Step 4 tests: Exit motion (destroy safety, visibility, popups, reversal, reduced) ====== */

typedef struct ExitSafetyCtx_ {
    uint32_t fini_calls;
    uint32_t draw_calls;
    uint32_t canvas_draw_calls;
    bool freed;
    LnvNode watched_destroyed;
    bool live_saw_destroyed;
} ExitSafetyCtx_;

static void exit_custom_fini_(const LnvWidgetSelf *self)
{
    ExitSafetyCtx_ *ctx = (ExitSafetyCtx_ *)lnv_ui_widget_user(self->ui, lnv_node_widget(self->ui, self->node));
    if (ctx == NULL) {
        ExitSafetyCtx_ **p = (ExitSafetyCtx_ **)self->state;
        ctx = *p;
    }
    if (ctx != NULL) ctx->fini_calls++;
}

static LnvResult exit_custom_init_(const LnvWidgetSelf *self)
{
    ExitSafetyCtx_ **p = (ExitSafetyCtx_ **)self->state;
    *p = (ExitSafetyCtx_ *)lnv_ui_widget_user(self->ui, lnv_node_widget(self->ui, self->node));
    return LNV_OK;
}

static void exit_custom_draw_(const LnvWidgetSelf *self, LnvCanvas *canvas, LnvRect bounds)
{
    ExitSafetyCtx_ **p = (ExitSafetyCtx_ **)self->state;
    ExitSafetyCtx_ *ctx = *p;
    (void)canvas;
    (void)bounds;
    if (ctx != NULL) {
        LNV_CHECK(!ctx->freed);
        ctx->draw_calls++;
    }
}

static void exit_live_spy_draw_(const LnvWidgetSelf *self, LnvCanvas *canvas, LnvRect bounds)
{
    ExitSafetyCtx_ **p = (ExitSafetyCtx_ **)self->state;
    ExitSafetyCtx_ *ctx = *p;
    (void)canvas;
    (void)bounds;
    if (ctx != NULL && ctx->watched_destroyed.id != 0u) {
        if (lnv_node_is_valid(self->ui, ctx->watched_destroyed)) ctx->live_saw_destroyed = true;
    }
}

static void exit_canvas_draw_(LnvUi *ui, LnvNode node, LnvCanvas *canvas, LnvRect bounds, void *user)
{
    ExitSafetyCtx_ *ctx = (ExitSafetyCtx_ *)user;
    (void)ui; (void)node; (void)canvas; (void)bounds;
    LNV_CHECK(!ctx->freed);
    ctx->canvas_draw_calls++;
}

typedef struct ExitListModel_ {
    LnvListModel base;
    uint32_t count;
    uint32_t unsub_calls;
    bool freed;
} ExitListModel_;

static uint32_t exit_lm_count_(const LnvListModel *m)
{
    const ExitListModel_ *lm = (const ExitListModel_ *)m;
    LNV_CHECK(!lm->freed);
    return lm->count;
}
static uint64_t exit_lm_key_(const LnvListModel *m, uint32_t idx)
{
    const ExitListModel_ *lm = (const ExitListModel_ *)m;
    LNV_CHECK(!lm->freed);
    return (uint64_t)idx + 1u;
}
static uint32_t exit_lm_vt_(const LnvListModel *m, uint32_t idx)
{
    const ExitListModel_ *lm = (const ExitListModel_ *)m;
    (void)idx;
    LNV_CHECK(!lm->freed);
    return 0u;
}
static LnvResult exit_lm_sub_(LnvListModel *m, LnvListModelChangedFn fn, void *u, uint64_t *tok)
{
    (void)m; (void)fn; (void)u;
    *tok = 1u;
    return LNV_OK;
}
static void exit_lm_unsub_(LnvListModel *m, uint64_t tok)
{
    ExitListModel_ *lm = (ExitListModel_ *)m;
    (void)tok;
    lm->unsub_calls++;
}
static const LnvListModelVtbl g_exit_lm_vtbl_ = {
    (uint32_t)sizeof(LnvListModelVtbl),
    exit_lm_count_,
    exit_lm_key_,
    exit_lm_vt_,
    NULL,
    exit_lm_sub_,
    exit_lm_unsub_,
};

static LnvResult exit_lv_create_(LnvUi *ui, uint32_t vt, void *u, LnvNode *out)
{
    (void)vt; (void)u;
    return lnv_node_create(ui, LNV_WIDGET_TEXT, out);
}
static void exit_lv_bind_(LnvUi *ui, LnvNode item, const LnvListModel *m, uint32_t idx, void *u)
{
    ExitSafetyCtx_ *ctx = (ExitSafetyCtx_ *)u;
    (void)ui; (void)item; (void)m; (void)idx;
    LNV_CHECK(!ctx->freed);
}

static void test_motion_exit_destroy_safety_and_order(void)
{
    MotDraw_ f;
    LnvNode box_a, box_b, holder, cust, cnv, lv, spy, p_nest, c_nest;
    LnvWidgetClassDesc cd;
    LnvWidgetCallbacks cbs, spy_cbs;
    LnvWidgetClassId cust_cls = 0u, spy_cls = 0u;
    ExitSafetyCtx_ ectx;
    LnvValue vf, vd, bg;
    LnvEasing accel = lnv_easing_preset(LNV_EASE_ACCELERATE);
    float ease_half = lnv_ease_eval(&accel, 0.5f);

    if (!mot_draw_open_(&f, 1.0f)) return;
    memset(&ectx, 0, sizeof(ectx));

    memset(&cbs, 0, sizeof(cbs));
    cbs.size = (uint32_t)sizeof(cbs);
    cbs.init = exit_custom_init_;
    cbs.fini = exit_custom_fini_;
    cbs.draw = exit_custom_draw_;
    memset(&cd, 0, sizeof(cd));
    cd.size = (uint32_t)sizeof(cd);
    cd.name = "MotExitCustom";
    cd.base = "Control";
    cd.content = LNV_CONTENT_SINGLE;
    cd.semantic_role = LNV_ROLE_GENERIC;
    cd.callbacks = &cbs;
    cd.state_size = sizeof(ExitSafetyCtx_ *);
    cd.state_align = LNV_ALIGNOF(ExitSafetyCtx_ *);
    cd.user = &ectx;
    LNV_REQUIRE(lnv_ui_register_widget(f.ui, &cd, &cust_cls) == LNV_OK);

    memset(&spy_cbs, 0, sizeof(spy_cbs));
    spy_cbs.size = (uint32_t)sizeof(spy_cbs);
    spy_cbs.init = exit_custom_init_;
    spy_cbs.draw = exit_live_spy_draw_;
    cd.name = "MotExitSpy";
    cd.content = LNV_CONTENT_NONE;
    cd.callbacks = &spy_cbs;
    LNV_REQUIRE(lnv_ui_register_widget(f.ui, &cd, &spy_cls) == LNV_OK);

    /* 1. Destroyed box fades & slides UP, drawn BELOW live sibling B, handle invalid immediately! */
    box_a = mot_box_(&f, f.page, 20.0f, 50.0f, 40.0f, 30.0f, lnv_color8(255u, 0u, 0u, 255u));
    LNV_CHECK_OK(lnv_node_set_name(f.ui, box_a, "bye"));
    vf = lnv_value_flags(MOT_FADE | MOT_UP);
    vd = mot_dur_(200000000LL);
    LNV_CHECK_OK(lnv_node_set(f.ui, box_a, LNV_PROP_EXIT_MOTION, &vf));
    LNV_CHECK_OK(lnv_node_set(f.ui, box_a, LNV_PROP_MOTION_DURATION, &vd));
    LNV_CHECK_OK(lnv_node_set_float(f.ui, box_a, LNV_PROP_MOTION_DISTANCE, 30.0f));
    /* Overlapping live sibling B (blue) at (40, 50, 40, 30) — added BEFORE box_a is even higher in z,
       and after destroy box_a MUST draw BELOW B! */
    box_b = mot_box_(&f, f.page, 40.0f, 50.0f, 40.0f, 30.0f, lnv_color8(0u, 0u, 255u, 255u));
    /* Live spy widget that checks whether destroyed handle is visible during draw. */
    LNV_CHECK_OK(lnv_node_create(f.ui, spy_cls, &spy));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, spy, LNV_PROP_ABSOLUTE_LEFT, lnv_length_dp(0.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, spy, LNV_PROP_ABSOLUTE_TOP, lnv_length_dp(0.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, spy, LNV_PROP_WIDTH, lnv_length_dp(4.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, spy, LNV_PROP_HEIGHT, lnv_length_dp(4.0f)));
    LNV_CHECK_OK(lnv_node_append(f.ui, f.page, spy));
    mot_step_and_draw_(&f, 16);

    lnv_node_destroy(f.ui, box_a);
    LNV_CHECK(!lnv_node_is_valid(f.ui, box_a));
    LNV_CHECK_EQ_U64(lnv_ui_find(f.ui, lnv_ui_root(f.ui), "bye").id, 0u);
    ectx.watched_destroyed = box_a;

    /* t=0: still opaque red at non-overlapped (25, 65), and blue live B covers overlap (50, 65)! */
    mot_step_and_draw_(&f, 16);
    LNV_CHECK(lnv_ui_needs_frame(f.ui, NULL));
    LNV_CHECK(!ectx.live_saw_destroyed);
    LNV_CHECK_EQ_INT((int)mot_px_(&f, 25, 65)[0], 255);
    LNV_CHECK_EQ_INT((int)mot_px_(&f, 50, 65)[2], 255);
    LNV_CHECK_EQ_INT((int)mot_px_(&f, 50, 65)[0], 0);
    /* Hit-test at (25, 65) must NOT hit destroyed box_a! */
    LNV_CHECK(lnv_ui_hit_test(f.ui, lnv_vec2(25.0f, 65.0f)).id != box_a.id);

    /* t=100ms (halfway): moved UP by 30 * ease_accel(0.5), opacity = 1 - ease_accel(0.5)! */
    mot_step_and_draw_(&f, 100);
    {
        int expect_y = (int)lroundf(50.0f - 30.0f * ease_half);
        int expect_r = (int)lroundf(255.0f * (1.0f - ease_half));
        int got_r = (int)mot_px_(&f, 25, expect_y + 10)[0];
        LNV_CHECK(abs(got_r - expect_r) <= 5);
        LNV_CHECK(!ectx.live_saw_destroyed);
    }

    /* t=200ms: exit complete, red pixels completely gone, settled! */
    mot_step_and_draw_(&f, 110);
    LNV_CHECK_EQ_INT((int)mot_px_(&f, 25, 65)[0], 0);
    LNV_CHECK_EQ_INT((int)mot_px_(&f, 25, 35)[0], 0);
    LNV_CHECK(!lnv_ui_needs_frame(f.ui, NULL));
    ectx.watched_destroyed.id = 0u;
    lnv_node_destroy(f.ui, box_b);
    mot_step_and_draw_(&f, 16);

    /* 2. App safety: custom widget & Canvas fini/disconnect IMMEDIATELY; no draw calls during exit! */
    LNV_CHECK_OK(lnv_node_create(f.ui, cust_cls, &cust));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, cust, LNV_PROP_ABSOLUTE_LEFT, lnv_length_dp(10.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, cust, LNV_PROP_ABSOLUTE_TOP, lnv_length_dp(10.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, cust, LNV_PROP_WIDTH, lnv_length_dp(40.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, cust, LNV_PROP_HEIGHT, lnv_length_dp(30.0f)));
    bg = lnv_value_brush(lnv_paint_solid(lnv_color8(0u, 255u, 0u, 255u)));
    LNV_CHECK_OK(lnv_node_set(f.ui, cust, LNV_PROP_BACKGROUND, &bg));
    vf = lnv_value_flags(MOT_FADE);
    LNV_CHECK_OK(lnv_node_set(f.ui, cust, LNV_PROP_EXIT_MOTION, &vf));
    LNV_CHECK_OK(lnv_node_append(f.ui, f.page, cust));

    LNV_CHECK_OK(lnv_node_create(f.ui, LNV_WIDGET_CANVAS, &cnv));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, cnv, LNV_PROP_ABSOLUTE_LEFT, lnv_length_dp(70.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, cnv, LNV_PROP_ABSOLUTE_TOP, lnv_length_dp(10.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, cnv, LNV_PROP_WIDTH, lnv_length_dp(40.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, cnv, LNV_PROP_HEIGHT, lnv_length_dp(30.0f)));
    LNV_CHECK_OK(lnv_node_set(f.ui, cnv, LNV_PROP_BACKGROUND, &bg));
    LNV_CHECK_OK(lnv_node_set(f.ui, cnv, LNV_PROP_EXIT_MOTION, &vf));
    LNV_CHECK_OK(lnv_ui_canvas_set_draw(f.ui, cnv, exit_canvas_draw_, &ectx));
    LNV_CHECK_OK(lnv_node_append(f.ui, f.page, cnv));

    /* ListView with heap-allocated model that app frees immediately after lnv_node_destroy! */
    {
        ExitListModel_ *lm = (ExitListModel_ *)calloc(1u, sizeof(*lm));
        LnvListViewDelegate del = lnv_list_view_delegate_default();
        LNV_REQUIRE(lm != NULL);
        lm->base.vtbl = &g_exit_lm_vtbl_;
        lm->count = 8u;
        del.create_item = exit_lv_create_;
        del.bind_item = exit_lv_bind_;
        del.user = &ectx;
        LNV_CHECK_OK(lnv_node_create(f.ui, LNV_WIDGET_LIST_VIEW, &lv));
        LNV_CHECK_OK(lnv_node_set_length(f.ui, lv, LNV_PROP_ABSOLUTE_LEFT, lnv_length_dp(130.0f)));
        LNV_CHECK_OK(lnv_node_set_length(f.ui, lv, LNV_PROP_ABSOLUTE_TOP, lnv_length_dp(10.0f)));
        LNV_CHECK_OK(lnv_node_set_length(f.ui, lv, LNV_PROP_WIDTH, lnv_length_dp(50.0f)));
        LNV_CHECK_OK(lnv_node_set_length(f.ui, lv, LNV_PROP_HEIGHT, lnv_length_dp(40.0f)));
        LNV_CHECK_OK(lnv_node_set_float(f.ui, lv, LNV_PROP_ITEM_EXTENT, 16.0f));
        LNV_CHECK_OK(lnv_node_set(f.ui, lv, LNV_PROP_BACKGROUND, &bg));
        LNV_CHECK_OK(lnv_node_set(f.ui, lv, LNV_PROP_EXIT_MOTION, &vf));
        LNV_CHECK_OK(lnv_list_view_set_delegate(f.ui, lv, &del));
        LNV_CHECK_OK(lnv_list_view_set_model(f.ui, lv, &lm->base));
        LNV_CHECK_OK(lnv_node_append(f.ui, f.page, lv));
        mot_step_and_draw_(&f, 16);
        LNV_CHECK_EQ_U64(ectx.draw_calls, 1u);
        LNV_CHECK_EQ_U64(ectx.canvas_draw_calls, 1u);

        lnv_node_destroy(f.ui, cust);
        lnv_node_destroy(f.ui, cnv);
        lnv_node_destroy(f.ui, lv);
        LNV_CHECK_EQ_U64(ectx.fini_calls, 1u); /* fini ran IMMEDIATELY before return */
        LNV_CHECK_EQ_U64(lm->unsub_calls, 1u); /* ListView unsubscribed model IMMEDIATELY! */
        lm->freed = true;
        free(lm); /* app frees model immediately after destroy! */
        ectx.freed = true; /* simulate app immediately freeing its state/user memory! */
    }
    mot_step_and_draw_(&f, 16);
    LNV_CHECK(lnv_ui_needs_frame(f.ui, NULL));
    LNV_CHECK_EQ_INT((int)mot_px_(&f, 25, 25)[1], 255); /* background still draws while exiting */
    LNV_CHECK_EQ_INT((int)mot_px_(&f, 85, 25)[1], 255);
    LNV_CHECK_EQ_INT((int)mot_px_(&f, 155, 25)[1], 255);
    LNV_CHECK_EQ_U64(ectx.draw_calls, 1u);        /* custom draw NOT called after destroy! */
    LNV_CHECK_EQ_U64(ectx.canvas_draw_calls, 1u); /* canvas draw NOT called after destroy! */
    mot_step_and_draw_(&f, 200);
    LNV_CHECK(!lnv_ui_needs_frame(f.ui, NULL));

    /* 3. Parent destroyed while child is mid-exit + nested exit ends immediately + theme switch! */
    LNV_CHECK_OK(lnv_node_create(f.ui, LNV_WIDGET_STACK, &holder));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, holder, LNV_PROP_ABSOLUTE_LEFT, lnv_length_dp(10.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, holder, LNV_PROP_ABSOLUTE_TOP, lnv_length_dp(60.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, holder, LNV_PROP_WIDTH, lnv_length_dp(50.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, holder, LNV_PROP_HEIGHT, lnv_length_dp(40.0f)));
    LNV_CHECK_OK(lnv_node_set(f.ui, holder, LNV_PROP_EXIT_MOTION, &vf));
    LNV_CHECK_OK(lnv_node_append(f.ui, f.page, holder));
    c_nest = mot_box_(&f, holder, 0.0f, 0.0f, 30.0f, 30.0f, lnv_color8(255u, 0u, 0u, 255u));
    LNV_CHECK_OK(lnv_node_set(f.ui, c_nest, LNV_PROP_EXIT_MOTION, &vf));
    mot_step_and_draw_(&f, 16);

    lnv_node_destroy(f.ui, c_nest); /* c_nest starts exiting under holder */
    mot_step_and_draw_(&f, 16);
    LNV_CHECK(lnv_ui_needs_frame(f.ui, NULL));
    lnv_node_destroy(f.ui, holder); /* holder starts exiting -> nested c_nest exit MUST end immediately! */
    mot_step_and_draw_(&f, 16);
    /* Theme change mid-exit! */
    {
        LnvTheme *th = NULL;
        LNV_CHECK_OK(lnv_theme_create_builtin(f.ctx, LNV_BUILTIN_THEME_DARK, NULL, &th));
        LNV_CHECK_OK(lnv_ui_set_theme(f.ui, th));
        lnv_theme_release(th);
    }
    mot_step_and_draw_(&f, 16);
    /* Leave p_nest mid-exit at mot_draw_close_ to verify lnv_ui_destroy reclaims exiting subtrees with 0 leaks! */
    p_nest = mot_box_(&f, f.page, 120.0f, 10.0f, 30.0f, 30.0f, lnv_color8(255u, 0u, 0u, 255u));
    LNV_CHECK_OK(lnv_node_set(f.ui, p_nest, LNV_PROP_EXIT_MOTION, &vf));
    mot_step_and_draw_(&f, 16);
    lnv_node_destroy(f.ui, p_nest);
    mot_step_and_draw_(&f, 16);

    mot_draw_close_(&f); /* asserts st.live_count == 0u! */
}

static void test_motion_exit_visibility_popup_reversal_and_reduced(void)
{
    MotDraw_ f;
    LnvNode box, pop;
    LnvPopupDesc pd = lnv_popup_desc_default();
    LnvValue vf, vd, bg;

    if (!mot_draw_open_(&f, 1.0f)) return;
    box = mot_box_(&f, f.page, 30.0f, 30.0f, 40.0f, 40.0f, lnv_color8(255u, 0u, 0u, 255u));
    vf = lnv_value_flags(MOT_FADE);
    vd = mot_dur_(200000000LL);
    LNV_CHECK_OK(lnv_node_set(f.ui, box, LNV_PROP_ENTER_MOTION, &vf));
    LNV_CHECK_OK(lnv_node_set(f.ui, box, LNV_PROP_EXIT_MOTION, &vf));
    LNV_CHECK_OK(lnv_node_set(f.ui, box, LNV_PROP_MOTION_DURATION, &vd));
    mot_step_and_draw_(&f, 16);

    /* 1. Visibility -> collapsed fades out from pre-collapse rect; mid-exit -> visible reverses smoothly! */
    LNV_CHECK_OK(lnv_node_set_enum(f.ui, box, LNV_PROP_VISIBILITY, 2u)); /* collapsed */
    mot_step_and_draw_(&f, 16);
    LNV_CHECK(lnv_ui_needs_frame(f.ui, NULL));
    LNV_CHECK_EQ_INT((int)mot_px_(&f, 50, 50)[0], 255); /* t=0 of exit */

    mot_step_and_draw_(&f, 100); /* halfway through 200ms exit */
    {
        LnvEasing accel = lnv_easing_preset(LNV_EASE_ACCELERATE);
        int mid_r = (int)mot_px_(&f, 50, 50)[0];
        int expect_rev = (int)lroundf(255.0f * (1.0f - lnv_ease_eval(&accel, 116.0f / 200.0f)));
        int r1, r2;
        LNV_CHECK(mid_r > 100 && mid_r < 220);
        /* Reverse back to visible! Must start at current exit p(116ms) (NOT jump to 0!) and finish in shortened time! */
        LNV_CHECK_OK(lnv_node_set_enum(f.ui, box, LNV_PROP_VISIBILITY, 0u));
        mot_step_and_draw_(&f, 16);
        r1 = (int)mot_px_(&f, 50, 50)[0];
        LNV_CHECK(abs(r1 - expect_rev) <= 5);
        mot_step_and_draw_(&f, 30);
        r2 = (int)mot_px_(&f, 50, 50)[0];
        LNV_CHECK(r2 > r1 + 20);
        mot_step_and_draw_(&f, 80); /* total 110ms since reversal < 200ms full duration -> already settled! */
        LNV_CHECK_EQ_INT((int)mot_px_(&f, 50, 50)[0], 255);
        LNV_CHECK(!lnv_ui_needs_frame(f.ui, NULL));
    }

    /* 2. Destroy mid-visibility-exit continues smoothly from current alpha to completion! */
    LNV_CHECK_OK(lnv_node_set_enum(f.ui, box, LNV_PROP_VISIBILITY, 1u)); /* hidden */
    mot_step_and_draw_(&f, 16);
    mot_step_and_draw_(&f, 100);
    {
        int mid_r = (int)mot_px_(&f, 50, 50)[0];
        LNV_CHECK(mid_r > 40 && mid_r < 220);
        lnv_node_destroy(f.ui, box);
        LNV_CHECK(!lnv_node_is_valid(f.ui, box));
        mot_step_and_draw_(&f, 16);
        LNV_CHECK((int)mot_px_(&f, 50, 50)[0] > 10 && (int)mot_px_(&f, 50, 50)[0] <= mid_r);
        mot_step_and_draw_(&f, 120);
        LNV_CHECK_EQ_INT((int)mot_px_(&f, 50, 50)[0], 0);
        LNV_CHECK(!lnv_ui_needs_frame(f.ui, NULL));
    }

    /* 3. Popup close with scrim fades both popup AND scrim! */
    LNV_CHECK_OK(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &pop));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, pop, LNV_PROP_WIDTH, lnv_length_dp(40.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, pop, LNV_PROP_HEIGHT, lnv_length_dp(40.0f)));
    bg = lnv_value_brush(lnv_paint_solid(lnv_color8(0u, 255u, 0u, 255u)));
    LNV_CHECK_OK(lnv_node_set(f.ui, pop, LNV_PROP_BACKGROUND, &bg));
    LNV_CHECK_OK(lnv_node_set(f.ui, pop, LNV_PROP_EXIT_MOTION, &vf));
    LNV_CHECK_OK(lnv_node_set(f.ui, pop, LNV_PROP_MOTION_DURATION, &vd));
    pd.content = pop;
    pd.placement = LNV_POPUP_CENTER;
    pd.flags = LNV_POPUP_SCRIM;
    LNV_CHECK_OK(lnv_ui_open_popup(f.ui, &pd));
    mot_step_and_draw_(&f, 16);
    LNV_CHECK_EQ_INT((int)mot_px_(&f, 128, 80)[1], 255);

    lnv_ui_close_popup(f.ui, pop);
    mot_step_and_draw_(&f, 16);
    LNV_CHECK(lnv_ui_needs_frame(f.ui, NULL));
    LNV_CHECK_EQ_INT((int)mot_px_(&f, 128, 80)[1], 255);
    mot_step_and_draw_(&f, 100);
    LNV_CHECK((int)mot_px_(&f, 128, 80)[1] > 40 && (int)mot_px_(&f, 128, 80)[1] < 220);
    mot_step_and_draw_(&f, 120);
    LNV_CHECK_EQ_INT((int)mot_px_(&f, 128, 80)[1], 0);
    LNV_CHECK(!lnv_ui_needs_frame(f.ui, NULL));
    lnv_node_destroy(f.ui, pop);
    mot_step_and_draw_(&f, 16);

    /* 4. Reduced motion exit: non-fade snaps at once; fade capped at 150ms! */
    lnv_anim_driver_set_reduced_motion(lnv_ui_anim_driver(f.ui), true);
    {
        LnvNode r1 = mot_box_(&f, f.page, 10.0f, 10.0f, 30.0f, 30.0f, lnv_color8(255u, 0u, 0u, 255u));
        LnvNode r2 = mot_box_(&f, f.page, 60.0f, 10.0f, 30.0f, 30.0f, lnv_color8(0u, 255u, 0u, 255u));
        LnvValue v_up = lnv_value_flags(MOT_UP);
        LnvValue v_fu = lnv_value_flags(MOT_FADE | MOT_UP);
        LnvValue d400 = mot_dur_(400000000LL);
        LNV_CHECK_OK(lnv_node_set(f.ui, r1, LNV_PROP_EXIT_MOTION, &v_up));
        LNV_CHECK_OK(lnv_node_set(f.ui, r2, LNV_PROP_EXIT_MOTION, &v_fu));
        LNV_CHECK_OK(lnv_node_set(f.ui, r2, LNV_PROP_MOTION_DURATION, &d400));
        mot_step_and_draw_(&f, 16);
        lnv_node_destroy(f.ui, r1);
        lnv_node_destroy(f.ui, r2);
        mot_step_and_draw_(&f, 16);
        LNV_CHECK_EQ_INT((int)mot_px_(&f, 25, 25)[0], 0);   /* r1 snapped immediately */
        LNV_CHECK_EQ_INT((int)mot_px_(&f, 75, 25)[1], 255); /* r2 fades in place */
        mot_step_and_draw_(&f, 155);                        /* capped at 150ms -> gone! */
        LNV_CHECK_EQ_INT((int)mot_px_(&f, 75, 25)[1], 0);
        LNV_CHECK(!lnv_ui_needs_frame(f.ui, NULL));
    }

    mot_draw_close_(&f);
}

static void test_motion_shared_element_fly(void)
{
    MotDraw_ f;
    LnvNode card_old, cover_old, barrier, clip_host, cover_new, child_new;
    LnvNode t1, t2, o1, o2, n1, n2;
    LnvValue vf, vd, vclip, vop;
    int x0, y0, x1, y1;

    if (!mot_draw_open_(&f, 1.0f)) return;
    vf = lnv_value_flags(MOT_FADE);
    vd = mot_dur_(300000000LL);

    /* 1. Old cover (red 30x30 at 10,10) inside exiting green parent (exitMotion=fade);
       barrier (blue) covers middle of viewport so we prove fly draws at TOP of viewport! */
    LNV_CHECK_OK(lnv_node_create(f.ui, LNV_WIDGET_ABSOLUTE, &card_old));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, card_old, LNV_PROP_ABSOLUTE_LEFT, lnv_length_dp(0.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, card_old, LNV_PROP_ABSOLUTE_TOP, lnv_length_dp(0.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, card_old, LNV_PROP_WIDTH, lnv_length_dp(60.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, card_old, LNV_PROP_HEIGHT, lnv_length_dp(60.0f)));
    {
        LnvValue bg = lnv_value_brush(lnv_paint_solid(lnv_color8(0u, 200u, 0u, 255u)));
        LNV_CHECK_OK(lnv_node_set(f.ui, card_old, LNV_PROP_BACKGROUND, &bg));
    }
    LNV_CHECK_OK(lnv_node_append(f.ui, f.page, card_old));
    LNV_CHECK_OK(lnv_node_set(f.ui, card_old, LNV_PROP_EXIT_MOTION, &vf));
    LNV_CHECK_OK(lnv_node_set(f.ui, card_old, LNV_PROP_MOTION_DURATION, &vd));
    cover_old = mot_box_(&f, card_old, 10.0f, 10.0f, 30.0f, 30.0f, lnv_color8(255u, 0u, 0u, 255u));
    LNV_CHECK_OK(lnv_node_set_string(f.ui, cover_old, LNV_PROP_MOTION_ID, "cover"));

    LNV_CHECK_OK(lnv_node_create(f.ui, LNV_WIDGET_ABSOLUTE, &barrier));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, barrier, LNV_PROP_ABSOLUTE_LEFT, lnv_length_dp(65.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, barrier, LNV_PROP_ABSOLUTE_TOP, lnv_length_dp(0.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, barrier, LNV_PROP_WIDTH, lnv_length_dp(50.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, barrier, LNV_PROP_HEIGHT, lnv_length_dp(160.0f)));
    {
        LnvValue bg = lnv_value_brush(lnv_paint_solid(lnv_color8(0u, 0u, 255u, 255u)));
        LNV_CHECK_OK(lnv_node_set(f.ui, barrier, LNV_PROP_BACKGROUND, &bg));
    }
    LNV_CHECK_OK(lnv_node_append(f.ui, f.page, barrier));
    mot_step_and_draw_(&f, 16);
    LNV_CHECK_EQ_INT((int)mot_px_(&f, 25, 25)[0], 255); /* red cover_old visible */

    /* In ONE update: destroy card_old, create clip_host (tiny clip + opacity 0.25) holding cover_new (120,60, 80x60)
       with same motionId="cover" AND enterMotion=fade (must NOT run!) + yellow inner child that scales with cover! */
    lnv_node_destroy(f.ui, card_old);
    LNV_CHECK_OK(lnv_node_create(f.ui, LNV_WIDGET_ABSOLUTE, &clip_host));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, clip_host, LNV_PROP_ABSOLUTE_LEFT, lnv_length_dp(120.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, clip_host, LNV_PROP_ABSOLUTE_TOP, lnv_length_dp(60.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, clip_host, LNV_PROP_WIDTH, lnv_length_dp(80.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, clip_host, LNV_PROP_HEIGHT, lnv_length_dp(60.0f)));
    vclip = lnv_value_bool(true);
    vop = lnv_value_float(0.25f);
    LNV_CHECK_OK(lnv_node_set(f.ui, clip_host, LNV_PROP_CLIP, &vclip));
    LNV_CHECK_OK(lnv_node_set(f.ui, clip_host, LNV_PROP_OPACITY, &vop));
    LNV_CHECK_OK(lnv_node_append(f.ui, f.page, clip_host));

    LNV_CHECK_OK(lnv_node_create(f.ui, LNV_WIDGET_ABSOLUTE, &cover_new));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, cover_new, LNV_PROP_ABSOLUTE_LEFT, lnv_length_dp(0.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, cover_new, LNV_PROP_ABSOLUTE_TOP, lnv_length_dp(0.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, cover_new, LNV_PROP_WIDTH, lnv_length_dp(80.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, cover_new, LNV_PROP_HEIGHT, lnv_length_dp(60.0f)));
    {
        LnvValue bg = lnv_value_brush(lnv_paint_solid(lnv_color8(255u, 0u, 0u, 255u)));
        LNV_CHECK_OK(lnv_node_set(f.ui, cover_new, LNV_PROP_BACKGROUND, &bg));
    }
    LNV_CHECK_OK(lnv_node_append(f.ui, clip_host, cover_new));
    LNV_CHECK_OK(lnv_node_set_string(f.ui, cover_new, LNV_PROP_MOTION_ID, "cover"));
    LNV_CHECK_OK(lnv_node_set(f.ui, cover_new, LNV_PROP_ENTER_MOTION, &vf));
    LNV_CHECK_OK(lnv_node_set(f.ui, cover_new, LNV_PROP_MOTION_DURATION, &vd));
    child_new = mot_box_(&f, cover_new, 20.0f, 15.0f, 40.0f, 30.0f, lnv_color8(255u, 255u, 0u, 255u));
    (void)child_new;

    /* t=0: flying cover starts at old window rect (10,10,30,30) at FULL opacity (no enter fade, no 0.25 ancestor op,
       NOT clipped by clip_host at x=120), with scaled yellow center child! */
    mot_step_and_draw_(&f, 16);
    LNV_CHECK(lnv_ui_needs_frame(f.ui, NULL));
    LNV_CHECK(mot_find_bbox_(&f, 0, &x0, &y0, &x1, &y1));
    LNV_CHECK(abs(x0 - 10) <= 2 && abs(y0 - 10) <= 2);
    LNV_CHECK(abs((x1 - x0 + 1) - 30) <= 2 && abs((y1 - y0 + 1) - 30) <= 2);
    LNV_CHECK_EQ_INT((int)mot_px_(&f, 14, 14)[0], 255); /* full red (ancestor opacity 0.25 ignored!) */
    LNV_CHECK_EQ_INT((int)mot_px_(&f, 25, 25)[1], 255); /* yellow child scaled into center of 30x30! */

    /* t=110ms: mid-flight OVER the blue barrier (x in 65..115), size scaled between 30x30 and 80x60,
       AND cover_old is NOT drawn at (14,14) inside the still-fading green card_old! */
    mot_step_and_draw_(&f, 110);
    LNV_CHECK(mot_find_bbox_(&f, 0, &x0, &y0, &x1, &y1));
    LNV_CHECK(x0 > 20 && x0 < 110);
    LNV_CHECK((x1 - x0 + 1) > 35 && (x1 - x0 + 1) < 76);
    LNV_CHECK_EQ_INT((int)mot_px_(&f, 14, 14)[0], 0); /* cover_old hidden inside exiting green card_old! */
    LNV_CHECK((int)mot_px_(&f, 14, 14)[1] > 40);      /* green card_old itself IS still fading out! */

    /* Settle: back inside clip_host with ancestor opacity 0.25 -> red ~64 at (125, 65)! */
    mot_step_and_draw_(&f, 1500);
    LNV_CHECK(!lnv_ui_needs_frame(f.ui, NULL));
    LNV_CHECK((int)mot_px_(&f, 125, 65)[0] >= 55 && (int)mot_px_(&f, 125, 65)[0] <= 75);

    lnv_node_destroy(f.ui, barrier);
    lnv_node_destroy(f.ui, clip_host);
    mot_step_and_draw_(&f, 16);

    /* 2. Tab underline via visibility toggle (collapsed <-> visible) with same motionId="tab-line"! */
    t1 = mot_box_(&f, f.page, 10.0f, 100.0f, 40.0f, 8.0f, lnv_color8(255u, 0u, 0u, 255u));
    t2 = mot_box_(&f, f.page, 110.0f, 100.0f, 40.0f, 8.0f, lnv_color8(255u, 0u, 0u, 255u));
    LNV_CHECK_OK(lnv_node_set_string(f.ui, t1, LNV_PROP_MOTION_ID, "tab-line"));
    LNV_CHECK_OK(lnv_node_set(f.ui, t1, LNV_PROP_EXIT_MOTION, &vf));
    LNV_CHECK_OK(lnv_node_set_string(f.ui, t2, LNV_PROP_MOTION_ID, "tab-line"));
    LNV_CHECK_OK(lnv_node_set_enum(f.ui, t2, LNV_PROP_VISIBILITY, 2u)); /* collapsed */
    mot_step_and_draw_(&f, 16);
    LNV_CHECK_EQ_INT((int)mot_px_(&f, 25, 104)[0], 255);
    LNV_CHECK_EQ_INT((int)mot_px_(&f, 125, 104)[0], 0);

    LNV_CHECK_OK(lnv_node_set_enum(f.ui, t1, LNV_PROP_VISIBILITY, 2u));
    LNV_CHECK_OK(lnv_node_set_enum(f.ui, t2, LNV_PROP_VISIBILITY, 0u));
    mot_step_and_draw_(&f, 16);  /* t=0: at t1's x=10 */
    mot_step_and_draw_(&f, 120); /* mid-flight: x strictly between 15 and 105, and t1 did NOT leave an exit at x=12! */
    LNV_CHECK(mot_find_bbox_(&f, 0, &x0, &y0, &x1, &y1));
    LNV_CHECK(x0 > 20 && x0 < 105);
    LNV_CHECK_EQ_INT((int)mot_px_(&f, 12, 104)[0], 0);
    mot_step_and_draw_(&f, 1500);
    LNV_CHECK(!lnv_ui_needs_frame(f.ui, NULL));
    LNV_CHECK_EQ_INT((int)mot_px_(&f, 125, 104)[0], 255);
    lnv_node_destroy(f.ui, t1);
    lnv_node_destroy(f.ui, t2);
    mot_step_and_draw_(&f, 16);

    /* 3. Tie-breakers: 2 old leaving -> take LAST leaving; 2 new entering -> take FIRST entering! */
    o1 = mot_box_(&f, f.page, 10.0f, 10.0f, 20.0f, 20.0f, lnv_color8(255u, 0u, 0u, 255u));
    o2 = mot_box_(&f, f.page, 10.0f, 80.0f, 20.0f, 20.0f, lnv_color8(255u, 0u, 0u, 255u));
    LNV_CHECK_OK(lnv_node_set_string(f.ui, o1, LNV_PROP_MOTION_ID, "dup"));
    LNV_CHECK_OK(lnv_node_set_string(f.ui, o2, LNV_PROP_MOTION_ID, "dup"));
    mot_step_and_draw_(&f, 16);

    lnv_node_destroy(f.ui, o1);
    lnv_node_destroy(f.ui, o2); /* o2 is LAST leaving (y=80)! */
    n1 = mot_box_(&f, f.page, 150.0f, 80.0f, 20.0f, 20.0f, lnv_color8(255u, 0u, 0u, 255u)); /* FIRST entering */
    n2 = mot_box_(&f, f.page, 150.0f, 10.0f, 20.0f, 20.0f, lnv_color8(0u, 255u, 0u, 255u)); /* SECOND entering */
    LNV_CHECK_OK(lnv_node_set_string(f.ui, n1, LNV_PROP_MOTION_ID, "dup"));
    LNV_CHECK_OK(lnv_node_set_string(f.ui, n2, LNV_PROP_MOTION_ID, "dup"));
    mot_step_and_draw_(&f, 16); /* t=0: n1 (red) starts at o2 (10,80); n2 (green) is directly at (150,10)! */
    LNV_CHECK_EQ_INT((int)mot_px_(&f, 20, 90)[0], 255);
    LNV_CHECK_EQ_INT((int)mot_px_(&f, 160, 20)[1], 255);
    mot_step_and_draw_(&f, 1500);
    LNV_CHECK(!lnv_ui_needs_frame(f.ui, NULL));
    lnv_node_destroy(f.ui, n1);
    lnv_node_destroy(f.ui, n2);
    mot_step_and_draw_(&f, 16);

    /* 4. Reduced motion: fly snaps immediately (neither enters nor exits nor flies)! */
    lnv_anim_driver_set_reduced_motion(lnv_ui_anim_driver(f.ui), true);
    o1 = mot_box_(&f, f.page, 10.0f, 10.0f, 20.0f, 20.0f, lnv_color8(255u, 0u, 0u, 255u));
    LNV_CHECK_OK(lnv_node_set_string(f.ui, o1, LNV_PROP_MOTION_ID, "dup"));
    LNV_CHECK_OK(lnv_node_set(f.ui, o1, LNV_PROP_EXIT_MOTION, &vf));
    mot_step_and_draw_(&f, 16);
    lnv_node_destroy(f.ui, o1);
    n1 = mot_box_(&f, f.page, 150.0f, 80.0f, 20.0f, 20.0f, lnv_color8(255u, 0u, 0u, 255u));
    LNV_CHECK_OK(lnv_node_set_string(f.ui, n1, LNV_PROP_MOTION_ID, "dup"));
    LNV_CHECK_OK(lnv_node_set(f.ui, n1, LNV_PROP_ENTER_MOTION, &vf));
    mot_step_and_draw_(&f, 16);
    LNV_CHECK(!lnv_ui_needs_frame(f.ui, NULL));
    LNV_CHECK_EQ_INT((int)mot_px_(&f, 20, 20)[0], 0);
    LNV_CHECK_EQ_INT((int)mot_px_(&f, 160, 90)[0], 255);

    mot_draw_close_(&f);
}

/* RFC-0046 §10 #4: allocation failure at every motion allocation snaps cleanly, keeps tree valid, and leaks 0 bytes. */
static void test_motion_oom_falls_back_cleanly(void)
{
    int64_t fail_at;
    LnvValue vf = lnv_value_flags(MOT_FADE | MOT_UP);
    LnvValue vm = lnv_value_bool(true);
    LnvValue vd = mot_dur_(200000000LL);

    for (fail_at = 0; fail_at < 60; ++fail_at) {
        LnvTrackingAllocator trk;
        LnvAllocStats st;
        LnvContextDesc cd = lnv_context_desc_default();
        LnvContext *ctx = NULL;
        LnvUi *ui = NULL;
        LnvUiFrameInfo fi = lnv_ui_frame_info_default();
        LnvNode col = {0u}, a = {0u}, b = {0u}, c = {0u}, d = {0u};

        LNV_REQUIRE(lnv_tracking_allocator_init(&trk, lnv_default_allocator()) == LNV_OK);
        cd.allocator = &trk.iface;
        LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
        LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
        LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);
        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COLUMN, &col) == LNV_OK);
        LNV_REQUIRE(lnv_node_append(ui, lnv_ui_root(ui), col) == LNV_OK);
        fi.width = 200.0f; fi.height = 200.0f; fi.content_scale = 1.0f; fi.time_ns = 1000000000LL;
        LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
        LNV_CHECK_OK(lnv_ui_update(ui));

        /* Inject OOM starting from lnv_ui_enable_motion through enter, move, exit, and fly! */
        lnv_tracking_allocator_fail_after(&trk, fail_at);
        {
            LnvResult er = lnv_ui_enable_motion(ui);
            if (er == LNV_OK) {
                lnv_tracking_allocator_fail_after(&trk, -1);
                LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PANEL, &a) == LNV_OK);
                LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PANEL, &b) == LNV_OK);
                LNV_CHECK_OK(lnv_node_set_length(ui, a, LNV_PROP_HEIGHT, lnv_length_dp(20.0f)));
                LNV_CHECK_OK(lnv_node_set_length(ui, b, LNV_PROP_HEIGHT, lnv_length_dp(20.0f)));
                LNV_CHECK_OK(lnv_node_set(ui, a, LNV_PROP_ENTER_MOTION, &vf));
                LNV_CHECK_OK(lnv_node_set(ui, a, LNV_PROP_EXIT_MOTION, &vf));
                LNV_CHECK_OK(lnv_node_set(ui, a, LNV_PROP_MOVE_MOTION, &vm));
                LNV_CHECK_OK(lnv_node_set_string(ui, a, LNV_PROP_MOTION_ID, "k1"));
                LNV_CHECK_OK(lnv_node_set(ui, b, LNV_PROP_MOVE_MOTION, &vm));
                LNV_CHECK_OK(lnv_node_set(ui, b, LNV_PROP_MOTION_DURATION, &vd));
                LNV_CHECK_OK(lnv_node_append(ui, col, a));
                LNV_CHECK_OK(lnv_node_append(ui, col, b));

                /* Re-arm OOM for motion allocations during update/enter/move/exit/fly. */
                lnv_tracking_allocator_fail_after(&trk, fail_at);
                fi.time_ns += 16000000LL;
                (void)lnv_ui_begin_frame(ui, &fi);
                (void)lnv_ui_update(ui);

                /* Destroy `a`, reorder/add `c` with same motionId="k1" and `d`. */
                lnv_tracking_allocator_fail_after(&trk, -1);
                if (lnv_node_create(ui, LNV_WIDGET_PANEL, &c) == LNV_OK) {
                    (void)lnv_node_set_length(ui, c, LNV_PROP_HEIGHT, lnv_length_dp(30.0f));
                    (void)lnv_node_set_string(ui, c, LNV_PROP_MOTION_ID, "k1");
                    (void)lnv_node_append(ui, col, c);
                }
                if (lnv_node_create(ui, LNV_WIDGET_PANEL, &d) == LNV_OK) {
                    (void)lnv_node_set_length(ui, d, LNV_PROP_HEIGHT, lnv_length_dp(15.0f));
                    (void)lnv_node_set(ui, d, LNV_PROP_ENTER_MOTION, &vf);
                    (void)lnv_node_append(ui, col, d);
                }
                lnv_tracking_allocator_fail_after(&trk, fail_at);
                lnv_node_destroy(ui, a);
                LNV_CHECK(!lnv_node_is_valid(ui, a));
                fi.time_ns += 16000000LL;
                (void)lnv_ui_begin_frame(ui, &fi);
                (void)lnv_ui_update(ui);
                fi.time_ns += 500000000LL;
                (void)lnv_ui_begin_frame(ui, &fi);
                (void)lnv_ui_update(ui);
                lnv_ui_finish_motion(ui);
            } else {
                LNV_CHECK_EQ_INT(er, LNV_ERR_OUT_OF_MEMORY);
            }
        }
        lnv_tracking_allocator_fail_after(&trk, -1);
        lnv_ui_destroy(ui);
        lnv_context_destroy(ctx);
        lnv_tracking_allocator_stats(&trk, &st);
        LNV_CHECK_EQ_U64(st.live_count, 0u);
        lnv_tracking_allocator_destroy(&trk);
    }
}

/* ==== What the review of batch 16 found ====================================================== */

static uint32_t mot_active_(const MotDraw_ *f, LnvNode n)
{
    const LnvUiNode_ *p = lnv_ui_get_node_(f->ui, n);
    return p != NULL ? (uint32_t)(p->layout.motion_flags & LNV_UI_MOT_ACTIVE) : 0u;
}

/* A popup that is closed and opened again before the next frame has not gone anywhere: nothing of it may stay behind. */
static void test_motion_popup_closed_and_opened_at_once(void)
{
    MotDraw_ f;
    LnvPopupDesc pd = lnv_popup_desc_default();
    LnvValue vf = lnv_value_flags(MOT_FADE), bg;
    LnvNode pop = {0u};
    int bright;

    if (!mot_draw_open_(&f, 1.0f)) return;
    LNV_CHECK_OK(lnv_node_create(f.ui, LNV_WIDGET_STACK, &pop));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, pop, LNV_PROP_WIDTH, lnv_length_dp(60.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, pop, LNV_PROP_HEIGHT, lnv_length_dp(40.0f)));
    bg = lnv_value_brush(lnv_paint_solid(lnv_color8(200u, 0u, 0u, 255u)));
    LNV_CHECK_OK(lnv_node_set(f.ui, pop, LNV_PROP_BACKGROUND, &bg));
    bg = lnv_value_brush(lnv_paint_solid(lnv_color8(255u, 255u, 255u, 255u)));
    LNV_CHECK_OK(lnv_node_set(f.ui, lnv_ui_root(f.ui), LNV_PROP_BACKGROUND, &bg));
    LNV_CHECK_OK(lnv_node_set(f.ui, pop, LNV_PROP_EXIT_MOTION, &vf));
    pd.placement = LNV_POPUP_CENTER;
    pd.flags = LNV_POPUP_SCRIM;
    pd.content = pop;
    LNV_CHECK_OK(lnv_ui_open_popup(f.ui, &pd));
    mot_step_and_draw_(&f, 16);
    bright = (int)mot_px_(&f, 5, 5)[1];
    LNV_CHECK(bright < 250); /* the scrim */

    lnv_ui_close_popup(f.ui, pop);
    LNV_CHECK_OK(lnv_ui_open_popup(f.ui, &pd));
    mot_step_and_draw_(&f, 16);
    LNV_CHECK_EQ_INT((int)mot_px_(&f, 5, 5)[1], bright); /* one scrim, not two */
    LNV_CHECK(!lnv_ui_needs_frame(f.ui, NULL));

    /* Closed, and its content put into the page at once: drawn there and nowhere else. */
    lnv_ui_close_popup(f.ui, pop);
    LNV_CHECK_OK(lnv_node_append(f.ui, f.page, pop));
    mot_step_and_draw_(&f, 16);
    LNV_CHECK_EQ_INT((int)mot_px_(&f, 5, 5)[0], 200);
    LNV_CHECK_EQ_INT((int)mot_px_(&f, 5, 5)[1], 0);
    LNV_CHECK_EQ_INT((int)mot_px_(&f, 128, 80)[1], 255);
    LNV_CHECK(!lnv_ui_needs_frame(f.ui, NULL));
    mot_draw_close_(&f);
}

/* The place of a node that flies is in the window, that of one that moves is in its parent. */
static void test_motion_fly_of_a_node_that_also_moves(void)
{
    MotDraw_ f;
    LnvNode a, host = {0u}, b;
    int x0, y0, x1, y1, before;

    if (!mot_draw_open_(&f, 1.0f)) return;
    a = mot_box_(&f, f.page, 10.0f, 10.0f, 20.0f, 20.0f, lnv_color8(255u, 0u, 0u, 255u));
    LNV_CHECK_OK(lnv_node_set_string(f.ui, a, LNV_PROP_MOTION_ID, "one"));
    LNV_CHECK_OK(lnv_node_create(f.ui, LNV_WIDGET_ABSOLUTE, &host));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, host, LNV_PROP_ABSOLUTE_LEFT, lnv_length_dp(120.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, host, LNV_PROP_ABSOLUTE_TOP, lnv_length_dp(100.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, host, LNV_PROP_WIDTH, lnv_length_dp(130.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, host, LNV_PROP_HEIGHT, lnv_length_dp(50.0f)));
    LNV_CHECK_OK(lnv_node_append(f.ui, f.page, host));
    mot_step_and_draw_(&f, 16);

    lnv_node_destroy(f.ui, a);
    b = mot_box_(&f, host, 40.0f, 10.0f, 20.0f, 20.0f, lnv_color8(255u, 0u, 0u, 255u));
    LNV_CHECK_OK(lnv_node_set_string(f.ui, b, LNV_PROP_MOTION_ID, "one"));
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, b, LNV_PROP_MOVE_MOTION, true));
    mot_step_and_draw_(&f, 16);
    mot_step_and_draw_(&f, 16);
    mot_step_and_draw_(&f, 80);
    LNV_CHECK(mot_find_bbox_(&f, 0, &x0, &y0, &x1, &y1));
    LNV_CHECK(x0 > 40 && x0 < 155);
    before = x0;

    LNV_CHECK_OK(lnv_node_set_length(f.ui, b, LNV_PROP_ABSOLUTE_LEFT, lnv_length_dp(60.0f)));
    mot_step_and_draw_(&f, 1);
    LNV_CHECK(mot_find_bbox_(&f, 0, &x0, &y0, &x1, &y1));
    LNV_CHECK(abs(x0 - before) <= 3); /* it goes on from where it is */
    mot_step_and_draw_(&f, 2000);
    LNV_CHECK(mot_find_bbox_(&f, 0, &x0, &y0, &x1, &y1));
    LNV_CHECK_EQ_INT(x0, 180);
    LNV_CHECK_EQ_INT(y0, 110);
    LNV_CHECK(!lnv_ui_needs_frame(f.ui, NULL));
    LNV_CHECK_EQ_U64(mot_active_(&f, b), 0u);
    mot_draw_close_(&f);
}

/* What a view scrolls does not slide, also if the application has derived the view. */
static void test_motion_rows_of_a_derived_class(void)
{
    static const char *const bases[2] = {"ScrollView", "ScrollArea"};
    int i;
    for (i = 0; i < 2; ++i) {
        MotDraw_ f;
        LnvNode view = {0u}, col = {0u};
        LnvWidgetClassDesc cd = lnv_widget_class_desc_default();
        LnvWidgetClassId cls = 0u;
        LnvValue off;
        if (!mot_draw_open_(&f, 1.0f)) return;
        memset(&off, 0, sizeof(off));
        off.type = LNV_VALUE_POINT;
        off.u.vec2 = lnv_vec2(0.0f, 40.0f);
        LNV_CHECK_OK(lnv_ui_register_widget_scroll_area(f.ui));
        cd.name = "MotView";
        cd.base = bases[i];
        cd.content = LNV_CONTENT_MULTIPLE;
        cd.flags = LNV_WIDGET_CLASS_EXTENDS_BASE;
        LNV_CHECK_OK(lnv_ui_register_widget(f.ui, &cd, &cls));
        LNV_CHECK_OK(lnv_node_create(f.ui, cls, &view));
        LNV_CHECK_OK(lnv_node_set_length(f.ui, view, LNV_PROP_WIDTH, lnv_length_dp(80.0f)));
        LNV_CHECK_OK(lnv_node_set_length(f.ui, view, LNV_PROP_HEIGHT, lnv_length_dp(60.0f)));
        LNV_CHECK_OK(lnv_node_append(f.ui, f.page, view));
        LNV_CHECK_OK(lnv_node_create(f.ui, LNV_WIDGET_COLUMN, &col));
        LNV_CHECK_OK(lnv_node_set_bool(f.ui, col, LNV_PROP_MOVE_MOTION, true));
        LNV_CHECK_OK(lnv_node_append(f.ui, view, col));
        (void)mot_box_(&f, col, 0.0f, 0.0f, 60.0f, 200.0f, lnv_color8(0u, 0u, 255u, 255u));
        mot_step_and_draw_(&f, 16);
        if (i == 0) LNV_CHECK_OK(lnv_node_set(f.ui, view, LNV_PROP_SCROLL_OFFSET, &off));
        else LNV_CHECK_OK(lnv_scroll_area_scroll_to(f.ui, view, 0.0, 40.0, false));
        mot_step_and_draw_(&f, 16);
        LNV_CHECK_EQ_U64(mot_active_(&f, col), 0u);
        mot_draw_close_(&f);
    }
}

/* It waits for the first picture, but not for ever: that window may be minimised, and the others would be drawn all the time. */
static void test_motion_never_drawn_comes_to_its_end(void)
{
    MotDraw_ f;
    LnvValue vf = lnv_value_flags(MOT_FADE);
    LnvNode a, b;
    int i;

    if (!mot_draw_open_(&f, 1.0f)) return;
    a = mot_box_(&f, f.page, 10.0f, 10.0f, 20.0f, 20.0f, lnv_color8(255u, 0u, 0u, 255u));
    LNV_CHECK_OK(lnv_node_set(f.ui, a, LNV_PROP_EXIT_MOTION, &vf));
    mot_step_and_draw_(&f, 16);
    lnv_node_destroy(f.ui, a);
    b = mot_box_(&f, f.page, 50.0f, 10.0f, 20.0f, 20.0f, lnv_color8(0u, 255u, 0u, 255u));
    LNV_CHECK_OK(lnv_node_set(f.ui, b, LNV_PROP_ENTER_MOTION, &vf));
    mot_step_update_(&f, 16);
    LNV_CHECK(lnv_ui_needs_frame(f.ui, NULL));
    for (i = 0; i < 100; ++i) mot_step_update_(&f, 30);
    LNV_CHECK(!lnv_ui_needs_frame(f.ui, NULL));
    mot_draw_frame_(&f);
    LNV_CHECK_EQ_INT((int)mot_px_(&f, 60, 20)[1], 255);
    LNV_CHECK_EQ_INT((int)mot_px_(&f, 20, 20)[0], 0);
    mot_draw_close_(&f);
}

/* The frame that builds a page takes long. Its time was taken before that, and the motion must not have run off meanwhile. */
static void test_motion_slow_first_frame(void)
{
    MotDraw_ f;
    LnvValue vf = lnv_value_flags(MOT_FADE);
    LnvNode a, b, c;
    int x;

    if (!mot_draw_open_(&f, 1.0f)) return;
    a = mot_box_(&f, f.page, 10.0f, 10.0f, 20.0f, 20.0f, lnv_color8(255u, 0u, 0u, 255u));
    LNV_CHECK_OK(lnv_node_set(f.ui, a, LNV_PROP_EXIT_MOTION, &vf));
    c = mot_box_(&f, f.page, 10.0f, 100.0f, 20.0f, 20.0f, lnv_color8(0u, 0u, 255u, 255u));
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, c, LNV_PROP_MOVE_MOTION, true));
    mot_step_and_draw_(&f, 16);

    lnv_node_destroy(f.ui, a);
    b = mot_box_(&f, f.page, 50.0f, 10.0f, 20.0f, 20.0f, lnv_color8(0u, 255u, 0u, 255u));
    LNV_CHECK_OK(lnv_node_set(f.ui, b, LNV_PROP_ENTER_MOTION, &vf));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, c, LNV_PROP_ABSOLUTE_LEFT, lnv_length_dp(200.0f)));
    mot_step_and_draw_(&f, 16);
    mot_one_update_(&f, 2000);
    mot_draw_frame_(&f);
    LNV_CHECK((int)mot_px_(&f, 60, 20)[1] > 0 && (int)mot_px_(&f, 60, 20)[1] < 128);
    LNV_CHECK((int)mot_px_(&f, 20, 20)[0] > 128 && (int)mot_px_(&f, 20, 20)[0] < 255);
    for (x = 0; x < (int)MOT_W && mot_px_(&f, x, 110)[2] < 128u; ++x) {
    }
    LNV_CHECK(x > 10 && x < 60);
    mot_step_and_draw_(&f, 2000);
    LNV_CHECK(!lnv_ui_needs_frame(f.ui, NULL));
    mot_draw_close_(&f);
}

typedef struct MotClick_ {
    LnvNode victim;
    uint32_t clicks;
} MotClick_;

static void mot_click_destroys_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    MotClick_ *mc = (MotClick_ *)user;
    (void)ev;
    mc->clicks++;
    lnv_node_destroy(ui, mc->victim);
    lnv_ui_finish_motion(ui);
}

/* In a handler, destroying is only noted down for later. The end of the exit must not come before it. */
static void test_motion_finished_in_the_handler_that_destroys(void)
{
    MotDraw_ f;
    LnvWidgetClassDesc cd = lnv_widget_class_desc_default();
    LnvWidgetCallbacks cbs;
    LnvWidgetClassId cls = 0u;
    ExitSafetyCtx_ ectx;
    MotClick_ mc;
    LnvValue vf = lnv_value_flags(MOT_FADE);
    LnvNode btn, inner = {0u};
    LnvEvent ev;

    if (!mot_draw_open_(&f, 1.0f)) return;
    memset(&ectx, 0, sizeof(ectx));
    memset(&mc, 0, sizeof(mc));
    memset(&cbs, 0, sizeof(cbs));
    cbs.size = (uint32_t)sizeof(cbs);
    cbs.init = exit_custom_init_;
    cbs.fini = exit_custom_fini_;
    cd.name = "MotCounted";
    cd.callbacks = &cbs;
    cd.state_size = sizeof(void *);
    cd.user = &ectx;
    LNV_CHECK_OK(lnv_ui_register_widget(f.ui, &cd, &cls));
    btn = mot_box_(&f, f.page, 10.0f, 10.0f, 40.0f, 40.0f, lnv_color8(255u, 0u, 0u, 255u));
    mc.victim = mot_box_(&f, f.page, 100.0f, 10.0f, 40.0f, 40.0f, lnv_color8(0u, 255u, 0u, 255u));
    LNV_CHECK_OK(lnv_node_set(f.ui, mc.victim, LNV_PROP_EXIT_MOTION, &vf));
    LNV_CHECK_OK(lnv_node_create(f.ui, cls, &inner));
    LNV_CHECK_OK(lnv_node_append(f.ui, mc.victim, inner));
    LNV_CHECK_OK(lnv_node_on(f.ui, btn, LNV_UI_EVENT_CLICK, 0u, mot_click_destroys_, &mc, NULL));
    mot_step_and_draw_(&f, 16);

    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_POINTER_DOWN;
    ev.u.pointer.x = 30.0f;
    ev.u.pointer.y = 30.0f;
    ev.u.pointer.button = LNV_BUTTON_LEFT;
    LNV_CHECK_OK(lnv_ui_push_event(f.ui, &ev));
    ev.type = LNV_EVENT_POINTER_UP;
    LNV_CHECK_OK(lnv_ui_push_event(f.ui, &ev));
    mot_step_and_draw_(&f, 16);
    LNV_CHECK_EQ_U64(mc.clicks, 1u);
    LNV_CHECK_EQ_U64(ectx.fini_calls, 1u);
    LNV_CHECK(!lnv_node_is_valid(f.ui, mc.victim));
    LNV_CHECK_EQ_INT((int)mot_px_(&f, 120, 30)[1], 0);
    LNV_CHECK(!lnv_ui_needs_frame(f.ui, NULL));
    mot_draw_close_(&f); /* nothing may be left allocated */
}

/* A view that shows one page at a time hides the others itself. For the motions that is as if their visibility changed. */
static void test_motion_pages_of_a_tab_view(void)
{
    MotDraw_ f;
    LnvNode tabs = {0u}, page[2], thing[2];
    LnvValue vf = lnv_value_flags(MOT_FADE);
    LnvRect r;
    int i, x, y, mid;

    if (!mot_draw_open_(&f, 1.0f)) return;
    LNV_CHECK_OK(lnv_node_create(f.ui, LNV_WIDGET_TAB_VIEW, &tabs));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, tabs, LNV_PROP_WIDTH, lnv_length_dp(200.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, tabs, LNV_PROP_HEIGHT, lnv_length_dp(150.0f)));
    LNV_CHECK_OK(lnv_node_append(f.ui, f.page, tabs));
    for (i = 0; i < 2; ++i) {
        LNV_CHECK_OK(lnv_node_create(f.ui, LNV_WIDGET_ABSOLUTE, &page[i]));
        LNV_CHECK_OK(lnv_node_append(f.ui, tabs, page[i]));
        thing[i] = mot_box_(&f, page[i], i == 0 ? 20.0f : 130.0f, 20.0f, 30.0f, 30.0f, lnv_color8(255u, 0u, 0u, 255u));
    }
    LNV_CHECK_OK(lnv_node_set(f.ui, page[1], LNV_PROP_ENTER_MOTION, &vf));
    LNV_CHECK_OK(lnv_node_set_int(f.ui, tabs, LNV_PROP_SELECTED_INDEX, 0));
    mot_step_and_draw_(&f, 16);
    mot_step_and_draw_(&f, 1000);
    LNV_CHECK(!lnv_ui_needs_frame(f.ui, NULL));

    for (i = 0; i < 3; ++i) { /* it fades in each time, not only when it has been laid out for the first time */
        LNV_CHECK_OK(lnv_node_set_int(f.ui, tabs, LNV_PROP_SELECTED_INDEX, 1));
        mot_step_and_draw_(&f, 16);
        LNV_CHECK_EQ_U64(mot_active_(&f, page[1]), 1u);
        mot_step_and_draw_(&f, 1000);
        LNV_CHECK_EQ_U64(mot_active_(&f, page[1]), 0u);
        LNV_CHECK_OK(lnv_node_set_int(f.ui, tabs, LNV_PROP_SELECTED_INDEX, 0));
        mot_step_and_draw_(&f, 16);
        LNV_CHECK(!lnv_ui_needs_frame(f.ui, NULL));
    }

    /* What both of them have goes over from the one to the other. */
    r = lnv_node_window_bounds(f.ui, thing[0]);
    x = (int)(r.x + r.w * 0.5f);
    y = (int)(r.y + r.h * 0.5f);
    LNV_CHECK_EQ_INT((int)mot_px_(&f, x, y)[0], 255);
    LNV_CHECK_EQ_INT((int)mot_px_(&f, x, y)[1], 0);
    for (i = 0; i < 2; ++i) LNV_CHECK_OK(lnv_node_set_string(f.ui, thing[i], LNV_PROP_MOTION_ID, "thing"));
    mot_step_and_draw_(&f, 16);
    LNV_CHECK_OK(lnv_node_set_int(f.ui, tabs, LNV_PROP_SELECTED_INDEX, 1));
    mot_step_and_draw_(&f, 16);
    LNV_CHECK_EQ_INT((int)mot_px_(&f, x, y)[0], 255);
    LNV_CHECK_EQ_INT((int)mot_px_(&f, x, y)[1], 0);
    mot_step_and_draw_(&f, 80);
    mid = (int)mot_px_(&f, x + 110, y)[1];
    LNV_CHECK(mid > 200); /* not there yet: the light page */
    mot_step_and_draw_(&f, 1000);
    LNV_CHECK_EQ_INT((int)mot_px_(&f, x + 110, y)[0], 255);
    LNV_CHECK_EQ_INT((int)mot_px_(&f, x + 110, y)[1], 0);
    LNV_CHECK(!lnv_ui_needs_frame(f.ui, NULL));
    mot_draw_close_(&f);
}

static void test_motion_panels_of_a_dock_space(void)
{
    static const char *const ids[2] = {"a", "b"};
    MotDraw_ f;
    LnvNode dock = {0u}, content[2], thing[2];
    const LnvValue vf = lnv_value_flags(MOT_FADE);
    int i, red;

    if (!mot_draw_open_(&f, 1.0f)) return;
    LNV_CHECK_OK(lnv_ui_register_builtin_widgets(f.ui, LNV_WIDGETS_PRO));
    LNV_CHECK_OK(lnv_node_create(f.ui, LNV_WIDGET_DOCK_SPACE, &dock));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, dock, LNV_PROP_WIDTH, lnv_length_dp(200.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, dock, LNV_PROP_HEIGHT, lnv_length_dp(150.0f)));
    LNV_CHECK_OK(lnv_node_append(f.ui, f.page, dock));
    for (i = 0; i < 2; ++i) {
        LnvDockPanelDesc pd = lnv_dock_panel_desc_default();
        LNV_CHECK_OK(lnv_node_create(f.ui, LNV_WIDGET_ABSOLUTE, &content[i]));
        LNV_CHECK_OK(lnv_node_set(f.ui, content[i], LNV_PROP_ENTER_MOTION, &vf));
        LNV_CHECK_OK(lnv_node_set(f.ui, content[i], LNV_PROP_EXIT_MOTION, &vf));
        thing[i] = mot_box_(&f, content[i], i == 0 ? 20.0f : 130.0f, 20.0f, 30.0f, 30.0f, lnv_color8(255u, 0u, 0u, 255u));
        pd.panel_id = ids[i];
        pd.content = content[i];
        LNV_CHECK_OK(lnv_dock_space_add_panel(f.ui, dock, &pd, i == 0 ? NULL : ids[0], LNV_DOCK_DROP_CENTER, 0.5f));
    }
    LNV_CHECK_OK(lnv_dock_space_activate_panel(f.ui, dock, ids[0]));
    mot_step_and_draw_(&f, 16);
    mot_step_and_draw_(&f, 1000);
    LNV_CHECK(!lnv_ui_needs_frame(f.ui, NULL));
    for (i = 1; i < 5; ++i) { /* each time that the one takes the place of the other: it comes, and the other goes */
        const LnvRect b = lnv_node_window_bounds(f.ui, thing[(i + 1) & 1]);
        const int x = (int)(b.x + b.w * 0.5f), y = (int)(b.y + b.h * 0.5f);
        LNV_CHECK_EQ_INT((int)mot_px_(&f, x, y)[0], 255);
        LNV_CHECK_EQ_INT((int)mot_px_(&f, x, y)[1], 0);
        LNV_CHECK_OK(lnv_dock_space_activate_panel(f.ui, dock, ids[i & 1]));
        mot_step_and_draw_(&f, 16);
        LNV_CHECK_EQ_U64(mot_active_(&f, content[i & 1]), 1u);
        mot_step_and_draw_(&f, 30);
        red = (int)mot_px_(&f, x, y)[1];
        LNV_CHECK(red > 0 && red < 200); /* a part of it is still there */
        mot_step_and_draw_(&f, 1000);
        LNV_CHECK_EQ_U64(mot_active_(&f, content[i & 1]), 0u);
        LNV_CHECK((int)mot_px_(&f, x, y)[1] > 200);
    }
    mot_draw_close_(&f);
}

/* On its way in one container it is put into another one, where it does not slide: into a view, whose rows do not. */
static void test_motion_moving_into_a_view(void)
{
    MotDraw_ f;
    LnvNode view = {0u}, box;

    if (!mot_draw_open_(&f, 1.0f)) return;
    LNV_CHECK_OK(lnv_node_create(f.ui, LNV_WIDGET_SCROLL_VIEW, &view));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, view, LNV_PROP_ABSOLUTE_LEFT, lnv_length_dp(150.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, view, LNV_PROP_ABSOLUTE_TOP, lnv_length_dp(20.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, view, LNV_PROP_WIDTH, lnv_length_dp(80.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, view, LNV_PROP_HEIGHT, lnv_length_dp(60.0f)));
    LNV_CHECK_OK(lnv_node_append(f.ui, f.page, view));
    box = mot_box_(&f, f.page, 0.0f, 100.0f, 30.0f, 30.0f, lnv_color8(255u, 0u, 0u, 255u));
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, box, LNV_PROP_MOVE_MOTION, true));
    mot_step_and_draw_(&f, 16);
    LNV_CHECK_OK(lnv_node_set_length(f.ui, box, LNV_PROP_ABSOLUTE_LEFT, lnv_length_dp(100.0f)));
    mot_step_and_draw_(&f, 16);
    mot_step_and_draw_(&f, 80);
    LNV_CHECK_EQ_U64(mot_active_(&f, box), 1u);
    LNV_CHECK_OK(lnv_node_detach(f.ui, box));
    LNV_CHECK_OK(lnv_node_append(f.ui, view, box));
    mot_step_and_draw_(&f, 16);
    LNV_CHECK_EQ_U64(mot_active_(&f, box), 0u);
    LNV_CHECK_EQ_INT((int)mot_px_(&f, 165, 35)[0], 255);
    LNV_CHECK_EQ_INT((int)mot_px_(&f, 165, 35)[1], 0);
    mot_draw_close_(&f);
}

static void mot_cmd_(LnvUi *ui, LnvCommand cmd, void *user)
{
    (void)ui;
    (void)cmd;
    (void)user;
}

/* A page is destroyed and fades out. All that is on it fades with it: the first picture is the one from before. */
static void mot_fill_(LnvUi *ui, LnvWidgetClassId id, LnvNode n)
{
    static const char *const words[3] = {"First", "Second", "Third"};
    LnvNode ch = {0u};
    LnvValue v;
    int i;
    switch (id) {
    case LNV_WIDGET_COMBO_BOX:
        LNV_CHECK_OK(lnv_combo_box_set_items(ui, n, words, 3u));
        LNV_CHECK_OK(lnv_node_set_int(ui, n, LNV_PROP_SELECTED_INDEX, 1));
        break;
    case LNV_WIDGET_TAB_VIEW:
        for (i = 0; i < 2; ++i) {
            LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_TEXT, &ch));
            LNV_CHECK_OK(lnv_node_set_string(ui, ch, LNV_PROP_TEXT, words[i]));
            LNV_CHECK_OK(lnv_node_set_string(ui, ch, LNV_PROP_TAB_VIEW_TITLE, words[i]));
            LNV_CHECK_OK(lnv_node_append(ui, n, ch));
        }
        break;
    case LNV_WIDGET_MENU:
    case LNV_WIDGET_SPLIT_VIEW:
    case LNV_WIDGET_SCROLL_VIEW:
        for (i = 0; i < (id == LNV_WIDGET_SCROLL_VIEW ? 1 : 2); ++i) {
            LNV_CHECK_OK(lnv_node_create(ui, id == LNV_WIDGET_MENU ? LNV_WIDGET_MENU_ITEM : LNV_WIDGET_TEXT, &ch));
            LNV_CHECK_OK(lnv_node_set_string(ui, ch, LNV_PROP_TEXT, words[i]));
            if (id == LNV_WIDGET_SCROLL_VIEW) LNV_CHECK_OK(lnv_node_set_length(ui, ch, LNV_PROP_HEIGHT, lnv_length_dp(300.0f)));
            LNV_CHECK_OK(lnv_node_append(ui, n, ch));
        }
        break;
    case LNV_WIDGET_STATUS_BAR: {
        LnvStatusSectionDesc sec;
        memset(&sec, 0, sizeof(sec));
        sec.section_id = "one";
        sec.text_utf8 = words[0];
        sec.visible = true;
        LNV_CHECK_OK(lnv_status_bar_set_sections(ui, n, &sec, 1u));
        break;
    }
    case LNV_WIDGET_TOOL_BAR: {
        LnvToolBarItemDesc it[3];
        LnvCommandDesc cd = lnv_command_desc_default();
        LnvCommand cmd;
        memset(it, 0, sizeof(it));
        cd.name = "file.first";
        cd.label = words[0];
        cd.execute = mot_cmd_;
        LNV_CHECK_OK(lnv_ui_command_create(ui, &cd, &cmd));
        it[0].kind = LNV_TOOLBAR_ITEM_COMMAND;
        it[0].command_name = cd.name;
        it[1].kind = LNV_TOOLBAR_ITEM_SEPARATOR;
        it[2] = it[0];
        LNV_CHECK_OK(lnv_node_set_enum(ui, n, LNV_PROP_DISPLAY_MODE, LNV_TOOLBAR_DISPLAY_TEXT_ONLY));
        LNV_CHECK_OK(lnv_tool_bar_set_items(ui, n, it, 3u));
        break;
    }
    case LNV_WIDGET_TEXT_AREA:
    case LNV_WIDGET_TEXT_FIELD:
    case LNV_WIDGET_TEXT:
    case LNV_WIDGET_BUTTON:
    case LNV_WIDGET_CHECK_BOX:
    case LNV_WIDGET_RADIO_BUTTON:
    case LNV_WIDGET_SWITCH: LNV_CHECK_OK(lnv_node_set_string(ui, n, LNV_PROP_TEXT, words[2])); break;
    case LNV_WIDGET_PROGRESS_BAR: LNV_CHECK_OK(lnv_node_set_float(ui, n, LNV_PROP_VALUE, 0.5f)); break;
    case LNV_WIDGET_ICON: LNV_CHECK_OK(lnv_node_set_string(ui, n, LNV_PROP_ICON_NAME, "check")); break;
    case LNV_WIDGET_DIALOG: LNV_CHECK_OK(lnv_node_set_string(ui, n, LNV_PROP_TITLE, words[0])); break;
    case LNV_WIDGET_COLOR_WELL:
    case LNV_WIDGET_COLOR_PICKER:
        memset(&v, 0, sizeof(v));
        v.type = LNV_VALUE_COLOR;
        v.u.color = lnv_color8(200u, 60u, 30u, 255u);
        LNV_CHECK_OK(lnv_node_set(ui, n, LNV_PROP_COLOR, &v));
        break;
    default: break;
    }
}

static void test_motion_leaves_as_it_looked(void)
{
    static const LnvWidgetClassId ids[] = {
        LNV_WIDGET_TEXT,       LNV_WIDGET_BUTTON,    LNV_WIDGET_ICON,        LNV_WIDGET_CHECK_BOX, LNV_WIDGET_RADIO_BUTTON,
        LNV_WIDGET_SWITCH,     LNV_WIDGET_SLIDER,    LNV_WIDGET_SCROLL_VIEW, LNV_WIDGET_DIALOG,    LNV_WIDGET_TEXT_FIELD,
        LNV_WIDGET_TEXT_AREA,  LNV_WIDGET_SPIN_BOX,  LNV_WIDGET_COMBO_BOX,   LNV_WIDGET_TAB_VIEW,  LNV_WIDGET_SPLIT_VIEW,
        LNV_WIDGET_MENU,       LNV_WIDGET_CALENDAR,  LNV_WIDGET_DATE_TIME_PICKER, LNV_WIDGET_COLOR_WELL,
        LNV_WIDGET_COLOR_PICKER, LNV_WIDGET_TOOL_BAR, LNV_WIDGET_STATUS_BAR, LNV_WIDGET_PROGRESS_BAR,
    };
    size_t i;
    for (i = 0u; i < LNV_ARRAY_COUNT(ids); ++i) {
        MotDraw_ f;
        LnvUiDesc ud = lnv_ui_desc_default();
        LnvTextEngine *te = NULL;
        LnvNode page = {0u}, n = {0u};
        LnvValue vf = lnv_value_flags(MOT_FADE), bg = lnv_value_brush(lnv_paint_solid(lnv_color8(240u, 240u, 240u, 255u)));
        unsigned char *was;
        size_t k, off = 0u, drawn = 0u;

        if (!mot_draw_open_(&f, 1.0f)) return;
        lnv_ui_destroy(f.ui); /* once more, with text */
        f.ui = NULL;
        LNV_CHECK_OK(lnv_text_engine_create(f.ctx, NULL, &te));
        ud.render2d = f.r2d;
        ud.text = te;
        LNV_REQUIRE(lnv_ui_create(f.ctx, &ud, &f.ui) == LNV_OK);
        LNV_CHECK_OK(lnv_ui_register_builtin_widgets(f.ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED | LNV_WIDGETS_PRO));
        LNV_CHECK_OK(lnv_ui_register_widget_calendar(f.ui));
        LNV_CHECK_OK(lnv_ui_register_widget_date_time_picker(f.ui));
        LNV_CHECK_OK(lnv_ui_register_widget_color_well(f.ui)); /* and the picker with it */
        LNV_CHECK_OK(lnv_ui_enable_motion(f.ui));
        LNV_CHECK_OK(lnv_node_create(f.ui, LNV_WIDGET_STACK, &page));
        LNV_CHECK_OK(lnv_node_set(f.ui, page, LNV_PROP_BACKGROUND, &bg));
        LNV_CHECK_OK(lnv_node_set(f.ui, page, LNV_PROP_EXIT_MOTION, &vf));
        LNV_CHECK_OK(lnv_node_append(f.ui, lnv_ui_root(f.ui), page));
        LNV_CHECK_OK(lnv_node_create(f.ui, ids[i], &n));
        mot_fill_(f.ui, ids[i], n);
        LNV_CHECK_OK(lnv_node_append(f.ui, page, n));
        mot_step_and_draw_(&f, 16);
        mot_step_and_draw_(&f, 1000);
        was = (unsigned char *)malloc(sizeof(f.px));
        LNV_REQUIRE(was != NULL);
        memcpy(was, f.px, sizeof(f.px));
        lnv_node_destroy(f.ui, page);
        mot_step_and_draw_(&f, 16);
        for (k = 0u; k < sizeof(f.px); ++k) {
            if (f.px[k] != was[k]) off++;
            if (was[k] < 200u) drawn++;
        }
        LNV_CHECK(drawn > 0u); /* else there is nothing to compare */
        LNV_CHECK_EQ_U64(off, 0u);
        if (off != 0u || drawn == 0u) printf("  class %u\n", (unsigned)ids[i]);
        mot_step_and_draw_(&f, 1000);
        LNV_CHECK(!lnv_ui_needs_frame(f.ui, NULL));
        free(was);
        lnv_ui_destroy(f.ui);
        f.ui = NULL;
        lnv_text_engine_destroy(te);
        mot_draw_close_(&f);
    }
}

/* ==== The same calls with motions and without ================================================ */

/* Two user interfaces get the same random calls, one of them with motions. In both the application sees the same all the time, and when
 * nothing has happened for a while they look the same as well, and nothing is left. */
#define RM_NODES 40
#define RM_FIRST 1u
#define RM_RUNS 24u
#define RM_FRAMES 48
#define RM_BOXES 7u /* so many of g_rm_classes can have children */

static const LnvWidgetClassId g_rm_classes[] = {
    LNV_WIDGET_ROW,        LNV_WIDGET_COLUMN,     LNV_WIDGET_STACK,      LNV_WIDGET_ABSOLUTE,  LNV_WIDGET_SCROLL_VIEW, LNV_WIDGET_TAB_VIEW,
    LNV_WIDGET_PANEL,      LNV_WIDGET_BUTTON,     LNV_WIDGET_CHECK_BOX,  LNV_WIDGET_SLIDER,    LNV_WIDGET_SWITCH,      LNV_WIDGET_PROGRESS_BAR,
    LNV_WIDGET_TEXT_FIELD, LNV_WIDGET_SPIN_BOX,   LNV_WIDGET_COMBO_BOX,  LNV_WIDGET_TEXT_AREA, LNV_WIDGET_SPLIT_VIEW,  LNV_WIDGET_MENU,
    LNV_WIDGET_TOOL_BAR,   LNV_WIDGET_STATUS_BAR, LNV_WIDGET_DIALOG,     0u, /* a class of the application */
};

typedef struct RmSide_ {
    MotDraw_ d;
    LnvNode node[RM_NODES];
    uint32_t cls[RM_NODES]; /* index of g_rm_classes */
    bool popup[RM_NODES];
    LnvTheme *theme[2];
    LnvWidgetClassId own;
    uint32_t inits, finis;
} RmSide_;

/* What a class of the application has: gone with lnv_node_destroy, motions or not. */
typedef struct RmOwn_ {
    RmSide_ *side;
    char *buffer;
} RmOwn_;

static LnvResult rm_own_init_(const LnvWidgetSelf *self)
{
    RmOwn_ *o = (RmOwn_ *)self->state;
    o->side = (RmSide_ *)lnv_ui_widget_user(self->ui, lnv_node_widget(self->ui, self->node));
    o->buffer = (char *)malloc(16u);
    if (o->buffer == NULL) return LNV_ERR_OUT_OF_MEMORY;
    o->side->inits++;
    return LNV_OK;
}

static void rm_own_fini_(const LnvWidgetSelf *self)
{
    RmOwn_ *o = (RmOwn_ *)self->state;
    o->side->finis++;
    free(o->buffer);
    o->buffer = NULL;
}

static void rm_own_draw_(const LnvWidgetSelf *self, LnvCanvas *canvas, LnvRect bounds)
{
    const LnvPaint p = lnv_paint_solid(lnv_color8(90u, 30u, 160u, 255u));
    RmOwn_ *o = (RmOwn_ *)self->state;
    LNV_CHECK(o->buffer != NULL);
    if (o->buffer != NULL) o->buffer[0] = 1;
    bounds.w *= 0.5f;
    lnv_canvas_fill_rect(canvas, bounds, &p);
}

static uint32_t rm_next_(uint32_t *s)
{
    *s ^= *s << 13;
    *s ^= *s >> 17;
    *s ^= *s << 5;
    return *s;
}

static bool rm_open_(RmSide_ *s, bool motions)
{
    LnvWidgetCallbacks cb;
    LnvUiDesc ud = lnv_ui_desc_default();
    LnvWidgetClassDesc cd = lnv_widget_class_desc_default();
    const LnvValue bg = lnv_value_brush(lnv_paint_solid(lnv_color8(0u, 0u, 0u, 255u)));
    LnvUi *ui = NULL;
    if (!mot_draw_open_(&s->d, 1.0f)) return false;
    lnv_ui_destroy(s->d.ui); /* once more, with all classes */
    s->d.ui = NULL;
    ud.render2d = s->d.r2d;
    LNV_CHECK_OK(lnv_ui_create(s->d.ctx, &ud, &ui));
    s->d.ui = ui;
    LNV_CHECK_OK(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED | LNV_WIDGETS_PRO));
    if (motions) LNV_CHECK_OK(lnv_ui_enable_motion(ui));
    memset(&cb, 0, sizeof(cb));
    cb.size = (uint32_t)sizeof(cb);
    cb.init = rm_own_init_;
    cb.fini = rm_own_fini_;
    cb.draw = rm_own_draw_;
    cd.name = "RandomOwn";
    cd.callbacks = &cb;
    cd.state_size = sizeof(RmOwn_);
    cd.user = s;
    LNV_CHECK_OK(lnv_ui_register_widget(ui, &cd, &s->own));
    LNV_CHECK_OK(lnv_theme_create_builtin(s->d.ctx, LNV_BUILTIN_THEME_LIGHT, NULL, &s->theme[0]));
    LNV_CHECK_OK(lnv_theme_create_builtin(s->d.ctx, LNV_BUILTIN_THEME_DARK, NULL, &s->theme[1]));
    LNV_CHECK_OK(lnv_node_set(ui, lnv_ui_root(ui), LNV_PROP_BACKGROUND, &bg));
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_ABSOLUTE, &s->d.page));
    LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), s->d.page));
    return true;
}

static void rm_close_(RmSide_ *s)
{
    lnv_theme_release(s->theme[0]);
    lnv_theme_release(s->theme[1]);
    lnv_ui_destroy(s->d.ui);
    s->d.ui = NULL;
    LNV_CHECK_EQ_U64(s->inits, s->finis);
    mot_draw_close_(&s->d);
}

static bool rm_is_(const RmSide_ *s, uint32_t i) { return lnv_node_is_valid(s->d.ui, s->node[i]); }

/* A box to put something into; the page if there is none at `i`. */
static LnvNode rm_box_(const RmSide_ *s, uint32_t i) { return rm_is_(s, i) && s->cls[i] < RM_BOXES ? s->node[i] : s->d.page; }

static void rm_motions_(LnvUi *ui, LnvNode n, uint32_t a, uint32_t b)
{
    static const char *const ids[3] = {"a", "b", "c"};
    LnvValue v = lnv_value_flags(a & 0x7Fu);
    if ((a & 0x100u) != 0u) LNV_CHECK_OK(lnv_node_set(ui, n, LNV_PROP_ENTER_MOTION, &v));
    v = lnv_value_flags((a >> 9) & 0x3Fu);
    if ((a & 0x8000u) != 0u) LNV_CHECK_OK(lnv_node_set(ui, n, LNV_PROP_EXIT_MOTION, &v));
    LNV_CHECK_OK(lnv_node_set_bool(ui, n, LNV_PROP_MOVE_MOTION, (a & 0x10000u) != 0u));
    if ((a & 0x60000u) == 0u) LNV_CHECK_OK(lnv_node_set_string(ui, n, LNV_PROP_MOTION_ID, ids[b % 3u]));
    v = mot_dur_((int64_t)(1u + (b >> 4) % 400u) * LNV_NS_PER_MS);
    if ((a & 0x80000u) != 0u) LNV_CHECK_OK(lnv_node_set(ui, n, LNV_PROP_MOTION_DURATION, &v));
    v = mot_dur_(30 * LNV_NS_PER_MS);
    if ((a & 0x300000u) == 0u) LNV_CHECK_OK(lnv_node_set(ui, n, LNV_PROP_MOTION_STAGGER, &v));
    if ((a & 0x400000u) != 0u) LNV_CHECK_OK(lnv_node_set_float(ui, n, LNV_PROP_MOTION_BOUNCE, 0.4f));
}

static void rm_add_(RmSide_ *s, uint32_t i, uint32_t cls, LnvNode parent, uint32_t a, uint32_t b)
{
    const LnvValue bg = lnv_value_brush(lnv_paint_solid(lnv_color8((uint8_t)b, (uint8_t)(b >> 8), (uint8_t)(b >> 16), 255u)));
    LnvUi *ui = s->d.ui;
    LnvNode n = {0u};
    LNV_CHECK_OK(lnv_node_create(ui, g_rm_classes[cls] != 0u ? g_rm_classes[cls] : s->own, &n));
    s->node[i] = n;
    s->cls[i] = cls;
    s->popup[i] = false;
    LNV_CHECK_OK(lnv_node_set_length(ui, n, LNV_PROP_WIDTH, lnv_length_dp((float)(20u + a % 60u))));
    LNV_CHECK_OK(lnv_node_set_length(ui, n, LNV_PROP_HEIGHT, lnv_length_dp((float)(14u + (a >> 8) % 60u))));
    LNV_CHECK_OK(lnv_node_set_length(ui, n, LNV_PROP_ABSOLUTE_LEFT, lnv_length_dp((float)((a >> 4) % 150u))));
    LNV_CHECK_OK(lnv_node_set_length(ui, n, LNV_PROP_ABSOLUTE_TOP, lnv_length_dp((float)((a >> 12) % 90u))));
    if ((a & 0x100000u) != 0u) LNV_CHECK_OK(lnv_node_set(ui, n, LNV_PROP_BACKGROUND, &bg));
    if ((a & 0x200000u) != 0u) LNV_CHECK_OK(lnv_node_set_float(ui, n, LNV_PROP_OPACITY, 0.5f));
    if ((a & 0x400000u) != 0u) LNV_CHECK_OK(lnv_node_set_bool(ui, n, LNV_PROP_CLIP, true));
    rm_motions_(ui, n, b, a);
    if (a % 9u == 0u) return; /* a tree of its own for now */
    if ((b & 0x1000000u) != 0u && lnv_node_first_child(ui, parent).id != 0u) {
        (void)lnv_node_insert_before(ui, parent, n, lnv_node_first_child(ui, parent)); /* refused: it can have only one */
    } else {
        (void)lnv_node_append(ui, parent, n);
    }
}

/* One call, or a few that belong together: the same for both. */
static void rm_do_(RmSide_ *s, uint32_t what, uint32_t a, uint32_t b, uint32_t c)
{
    LnvUi *ui = s->d.ui;
    uint32_t i = a % RM_NODES;
    LnvNode n = s->node[i], to = rm_box_(s, b % RM_NODES), up;
    LnvPopupDesc pd = lnv_popup_desc_default();
    LnvValue v;
    if (what < 5u) {
        for (i = 0u; i < RM_NODES && rm_is_(s, i); ++i) {}
        if (i < RM_NODES) rm_add_(s, i, a % (uint32_t)LNV_ARRAY_COUNT(g_rm_classes), to, b, c);
        return;
    }
    if (what == 15u) {
        if (c % 8u == 0u) lnv_ui_finish_motion(ui);
        else if (c % 8u == 1u) LNV_CHECK_OK(lnv_ui_set_theme(ui, s->theme[b & 1u]));
        return;
    }
    if (!rm_is_(s, i)) return;
    switch (what) {
    case 5u:
    case 6u: lnv_node_destroy(ui, n); break;
    case 7u:
    case 8u: LNV_CHECK_OK(lnv_node_set_enum(ui, n, LNV_PROP_VISIBILITY, b % 3u)); break;
    case 9u: /* into another box, or out */
        for (up = to; up.id != 0u && up.id != n.id; up = lnv_node_parent(ui, up)) {}
        if (up.id != 0u) break;
        if (s->popup[i]) lnv_ui_close_popup(ui, n);
        s->popup[i] = false;
        LNV_CHECK_OK(lnv_node_detach(ui, n));
        if ((c & 7u) != 0u) (void)lnv_node_append(ui, to, n);
        break;
    case 10u:
        if (s->popup[i]) {
            lnv_ui_close_popup(ui, n);
            s->popup[i] = false;
            if ((b & 3u) == 0u) break;
            if ((b & 3u) == 1u) {
                lnv_node_destroy(ui, n);
                break;
            }
        }
        LNV_CHECK_OK(lnv_node_detach(ui, n));
        pd.content = n;
        pd.placement = LNV_POPUP_CENTER;
        pd.flags = (b & 4u) != 0u ? LNV_POPUP_SCRIM : 0u;
        s->popup[i] = lnv_ui_open_popup(ui, &pd) == LNV_OK;
        break;
    case 11u:
        LNV_CHECK_OK(lnv_node_set_length(ui, n, LNV_PROP_WIDTH, lnv_length_dp((float)(20u + b % 80u))));
        LNV_CHECK_OK(lnv_node_set_length(ui, n, LNV_PROP_ABSOLUTE_LEFT, lnv_length_dp((float)(c % 150u))));
        break;
    case 12u:
        if (g_rm_classes[s->cls[i]] == LNV_WIDGET_TAB_VIEW) {
            (void)lnv_node_set_int(ui, n, LNV_PROP_SELECTED_INDEX, (int32_t)(b % 4u));
        } else if (g_rm_classes[s->cls[i]] == LNV_WIDGET_SCROLL_VIEW) {
            memset(&v, 0, sizeof(v));
            v.type = LNV_VALUE_POINT;
            v.u.vec2 = lnv_vec2(0.0f, (float)(b % 60u));
            LNV_CHECK_OK(lnv_node_set(ui, n, LNV_PROP_SCROLL_OFFSET, &v));
        }
        break;
    case 13u: LNV_CHECK_OK(lnv_node_set_theme(ui, n, (b & 2u) != 0u ? s->theme[b & 1u] : NULL)); break;
    default: rm_motions_(ui, n, b, c); break;
    }
}

/* The application sees the same: which nodes there are, and where; its class has been told the same. */
static bool rm_equal_(const RmSide_ *s, uint32_t run, int frame)
{
    uint32_t i;
    for (i = 0u; i < RM_NODES; ++i) {
        const LnvRect a = lnv_node_window_bounds(s[0].d.ui, s[0].node[i]), b = lnv_node_window_bounds(s[1].d.ui, s[1].node[i]);
        if (rm_is_(&s[0], i) == rm_is_(&s[1], i) && s[0].finis == s[1].finis && memcmp(&a, &b, sizeof(a)) == 0) continue;
        lnv_test_failf(__FILE__, __LINE__, "run %u, frame %d, node %u: %g,%g %g x %g, without motions %g,%g %g x %g; %u and %u have ended",
                       (unsigned)run, frame, (unsigned)i, (double)b.x, (double)b.y, (double)b.w, (double)b.h, (double)a.x, (double)a.y,
                       (double)a.w, (double)a.h, (unsigned)s[1].finis, (unsigned)s[0].finis);
        return false;
    }
    return true;
}

/* All motions have had the time to end. */
static bool rm_settled_(RmSide_ *s, uint32_t run, int frame)
{
    uint32_t side, k, differ = 0u, first = 0u;
    for (k = 0u; k < 6u; ++k) {
        for (side = 0u; side < 2u; ++side) {
            mot_one_update_(&s[side].d, k < 2u ? 16 : 1500);
            mot_draw_frame_(&s[side].d);
        }
    }
    for (k = 0u; k < (uint32_t)sizeof(s[0].d.px); ++k) {
        if (s[0].d.px[k] == s[1].d.px[k]) continue;
        if (differ++ == 0u) first = k / 4u;
    }
    if (differ == 0u && !lnv_ui_needs_frame(s[1].d.ui, NULL)) return true;
    lnv_test_failf(__FILE__, __LINE__, "run %u, frame %d: %u bytes differ, the first at %u,%u; needs a frame: %d", (unsigned)run, frame,
                   (unsigned)differ, (unsigned)(first % (uint32_t)MOT_W), (unsigned)(first / (uint32_t)MOT_W),
                   (int)lnv_ui_needs_frame(s[1].d.ui, NULL));
    return false;
}

static void test_motion_random_calls(void)
{
    uint32_t run;
    for (run = RM_FIRST; run < RM_FIRST + RM_RUNS; ++run) {
        RmSide_ *s = (RmSide_ *)calloc(2u, sizeof(*s));
        uint32_t rng = run * 2654435761u | 1u;
        bool good = true;
        int frame;
        LNV_REQUIRE(s != NULL);
        if (!rm_open_(&s[0], false)) {
            free(s);
            return;
        }
        LNV_REQUIRE(rm_open_(&s[1], true));
        for (frame = 0; frame < RM_FRAMES && good; ++frame) {
            uint32_t calls = rm_next_(&rng) % 7u;
            const int dt = 1 + (int)(rm_next_(&rng) % 90u);
            while (calls-- > 0u) {
                const uint32_t what = rm_next_(&rng) % 16u, a = rm_next_(&rng), b = rm_next_(&rng), c = rm_next_(&rng);
                rm_do_(&s[0], what, a, b, c);
                rm_do_(&s[1], what, a, b, c);
            }
            mot_one_update_(&s[0].d, dt);
            mot_one_update_(&s[1].d, dt);
            if ((frame & 1) == 0) mot_draw_frame_(&s[1].d);
            good = rm_equal_(s, run, frame) && (frame % 12 != 11 || rm_settled_(s, run, frame));
        }
        rm_close_(&s[0]);
        rm_close_(&s[1]);
        free(s);
    }
}

/* `fini` of a class of the application, and handlers of the application, end all motions while a node is made ready for its exit. */
typedef struct MotFin_ {
    uint32_t finis;
    bool ends;
} MotFin_;

static LnvResult mot_fin_init_(const LnvWidgetSelf *self)
{
    *(MotFin_ **)self->state = (MotFin_ *)lnv_ui_widget_user(self->ui, lnv_node_widget(self->ui, self->node));
    return LNV_OK;
}

static void mot_fin_fini_(const LnvWidgetSelf *self)
{
    MotFin_ *c = self->state != NULL ? *(MotFin_ **)self->state : NULL;
    LNV_CHECK(c != NULL); /* else it has had its fini already */
    if (c == NULL) return;
    c->finis++;
    if (c->ends) lnv_ui_finish_motion(self->ui);
}

static LnvNode mot_fin_node_(MotDraw_ *f, MotFin_ *c)
{
    LnvWidgetClassDesc cd = lnv_widget_class_desc_default();
    LnvWidgetCallbacks cb;
    LnvWidgetClassId id = 0u;
    LnvNode n = {0u};
    memset(&cb, 0, sizeof(cb));
    cb.size = (uint32_t)sizeof(cb);
    cb.init = mot_fin_init_;
    cb.fini = mot_fin_fini_;
    cd.name = "MotFin";
    cd.callbacks = &cb;
    cd.state_size = sizeof(MotFin_ *);
    cd.user = c;
    LNV_CHECK_OK(lnv_ui_register_widget(f->ui, &cd, &id));
    LNV_CHECK_OK(lnv_node_create(f->ui, id, &n));
    LNV_CHECK_OK(lnv_node_set_length(f->ui, n, LNV_PROP_WIDTH, lnv_length_dp(40.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f->ui, n, LNV_PROP_HEIGHT, lnv_length_dp(40.0f)));
    return n;
}

static void test_motion_finished_in_fini(void)
{
    const LnvValue vf = lnv_value_flags(MOT_FADE);
    int child;
    for (child = 0; child < 2; ++child) {
        MotDraw_ f;
        MotFin_ c;
        LnvNode n, top;
        size_t before;
        if (!mot_draw_open_(&f, 1.0f)) return;
        memset(&c, 0, sizeof(c));
        c.ends = true;
        before = lnv_handle_table_count(&f.ui->nodes);
        n = mot_fin_node_(&f, &c);
        top = n;
        if (child != 0) {
            top = mot_box_(&f, f.page, 10.0f, 10.0f, 50.0f, 50.0f, lnv_color8(255u, 0u, 0u, 255u));
            LNV_CHECK_OK(lnv_node_append(f.ui, top, n));
        } else {
            LNV_CHECK_OK(lnv_node_append(f.ui, f.page, n));
        }
        LNV_CHECK_OK(lnv_node_set(f.ui, top, LNV_PROP_EXIT_MOTION, &vf));
        mot_step_and_draw_(&f, 16);
        lnv_node_destroy(f.ui, top);
        LNV_CHECK_EQ_U64(c.finis, 1u);
        mot_step_and_draw_(&f, 16);
        LNV_CHECK_EQ_U64(lnv_handle_table_count(&f.ui->nodes), before);
        LNV_CHECK(!lnv_ui_needs_frame(f.ui, NULL));
        mot_draw_close_(&f);
        LNV_CHECK_EQ_U64(c.finis, 1u);
    }
}

static void mot_ends_all_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    LNV_UNUSED(ev);
    (*(int *)user)++;
    lnv_ui_finish_motion(ui);
}

static void test_motion_finished_by_a_submenu_that_closes(void)
{
    MotDraw_ f;
    LnvValue v = lnv_value_flags(MOT_FADE);
    LnvNode menu = {0u}, item = {0u}, sub = {0u}, in_sub = {0u};
    LnvEvent ev;
    int told = 0;
    size_t with_all;
    if (!mot_draw_open_(&f, 1.0f)) return;
    LNV_CHECK_OK(lnv_ui_register_builtin_widgets(f.ui, LNV_WIDGETS_EXTENDED));
    LNV_CHECK_OK(lnv_node_create(f.ui, LNV_WIDGET_MENU, &menu));
    LNV_CHECK_OK(lnv_node_create(f.ui, LNV_WIDGET_MENU_ITEM, &item));
    LNV_CHECK_OK(lnv_node_create(f.ui, LNV_WIDGET_MENU, &sub));
    LNV_CHECK_OK(lnv_node_create(f.ui, LNV_WIDGET_MENU_ITEM, &in_sub));
    LNV_CHECK_OK(lnv_node_append(f.ui, menu, item));
    LNV_CHECK_OK(lnv_node_append(f.ui, sub, in_sub));
    LNV_CHECK_OK(lnv_node_set(f.ui, menu, LNV_PROP_EXIT_MOTION, &v));
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_NODE;
    v.u.node = sub;
    LNV_CHECK_OK(lnv_node_set(f.ui, item, LNV_PROP_SUBMENU, &v));
    LNV_CHECK_OK(lnv_node_on(f.ui, sub, LNV_UI_EVENT_POPUP_CLOSED, 0u, mot_ends_all_, &told, NULL));
    LNV_CHECK_OK(lnv_node_append(f.ui, f.page, menu)); /* one that is always there */
    mot_step_and_draw_(&f, 16);
    LNV_CHECK_OK(lnv_node_focus(f.ui, item, LNV_FOCUS_PROGRAM));
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_KEY_DOWN;
    ev.u.key.key = LNV_KEY_RIGHT;
    LNV_CHECK_OK(lnv_ui_push_event(f.ui, &ev));
    mot_step_and_draw_(&f, 16);
    LNV_CHECK_EQ_U64(f.ui->popups.count, 1u);
    with_all = lnv_handle_table_count(&f.ui->nodes);
    lnv_node_destroy(f.ui, menu);
    mot_step_and_draw_(&f, 16);
    LNV_CHECK_EQ_INT(told, 1);
    LNV_CHECK_EQ_U64(f.ui->popups.count, 0u);
    LNV_CHECK_EQ_U64(lnv_handle_table_count(&f.ui->nodes), with_all - 2u); /* the menu and its item */
    mot_draw_close_(&f); /* and nothing leaks */
}

/* Many nodes are destroyed in a handler and there is no memory for the list of them: all nodes are looked through, and one that is
 * on its way out already must not be taken apart again. */
#define MOT_MANY 40
typedef struct MotMany_ {
    LnvNode node[MOT_MANY];
    MotDraw_ *f;
    int calls;
} MotMany_;

static void mot_destroy_many_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    MotMany_ *c = (MotMany_ *)user;
    int i;
    LNV_UNUSED(ev);
    c->calls++;
    lnv_tracking_allocator_fail_after(&c->f->tracker, 0);
    for (i = 0; i < MOT_MANY; ++i) lnv_node_destroy(ui, c->node[i]);
    lnv_tracking_allocator_fail_after(&c->f->tracker, -1);
}

static void test_motion_no_memory_to_destroy_while_one_leaves(void)
{
    MotDraw_ f;
    MotFin_ c;
    MotMany_ many;
    const LnvValue vf = lnv_value_flags(MOT_FADE);
    LnvNode n, button;
    LnvEvent ev;
    size_t before;
    int i;
    if (!mot_draw_open_(&f, 1.0f)) return;
    memset(&c, 0, sizeof(c));
    memset(&many, 0, sizeof(many));
    many.f = &f;
    button = mot_box_(&f, f.page, 100.0f, 10.0f, 40.0f, 40.0f, lnv_color8(255u, 0u, 0u, 255u));
    LNV_CHECK_OK(lnv_node_on(f.ui, button, LNV_UI_EVENT_CLICK, 0u, mot_destroy_many_, &many, NULL));
    before = lnv_handle_table_count(&f.ui->nodes);
    n = mot_fin_node_(&f, &c);
    LNV_CHECK_OK(lnv_node_set(f.ui, n, LNV_PROP_EXIT_MOTION, &vf));
    LNV_CHECK_OK(lnv_node_append(f.ui, f.page, n));
    for (i = 0; i < MOT_MANY; ++i) many.node[i] = mot_box_(&f, f.page, 100.0f, 60.0f, 10.0f, 10.0f, lnv_color8(0u, 255u, 0u, 255u));
    mot_step_and_draw_(&f, 16);
    lnv_node_destroy(f.ui, n);
    LNV_CHECK_EQ_U64(c.finis, 1u);
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_POINTER_DOWN;
    ev.u.pointer.x = 120.0f;
    ev.u.pointer.y = 30.0f;
    ev.u.pointer.button = LNV_BUTTON_LEFT;
    LNV_CHECK_OK(lnv_ui_push_event(f.ui, &ev));
    ev.type = LNV_EVENT_POINTER_UP;
    LNV_CHECK_OK(lnv_ui_push_event(f.ui, &ev));
    mot_step_and_draw_(&f, 16);
    LNV_CHECK_EQ_INT(many.calls, 1);
    LNV_CHECK_EQ_U64(c.finis, 1u);
    mot_step_and_draw_(&f, 17);
    mot_step_and_draw_(&f, 1000);
    LNV_CHECK_EQ_U64(c.finis, 1u);
    LNV_CHECK_EQ_U64(lnv_handle_table_count(&f.ui->nodes), before);
    mot_draw_close_(&f);
}

/* RFC-0046 §7: between the first picture and the second one no more than one frame counts, also if the first frame is updated twice. */
static void test_motion_first_frame_updated_twice(void)
{
    const LnvValue vf = lnv_value_flags(MOT_FADE);
    int draws;
    for (draws = 0; draws < 2; ++draws) {
        MotDraw_ f;
        LnvNode goes, comes;
        if (!mot_draw_open_(&f, 1.0f)) return;
        goes = mot_box_(&f, f.page, 10.0f, 10.0f, 20.0f, 20.0f, lnv_color8(255u, 0u, 0u, 255u));
        LNV_CHECK_OK(lnv_node_set(f.ui, goes, LNV_PROP_EXIT_MOTION, &vf));
        mot_step_and_draw_(&f, 16);
        lnv_node_destroy(f.ui, goes);
        comes = mot_box_(&f, f.page, 50.0f, 10.0f, 20.0f, 20.0f, lnv_color8(0u, 255u, 0u, 255u));
        LNV_CHECK_OK(lnv_node_set(f.ui, comes, LNV_PROP_ENTER_MOTION, &vf));
        mot_one_update_(&f, 16);
        mot_draw_frame_(&f);
        mot_one_update_(&f, 0); /* what has come up to be done in the meantime, at the same time */
        if (draws != 0) mot_draw_frame_(&f);
        mot_one_update_(&f, 2000);
        mot_draw_frame_(&f);
        LNV_CHECK((int)mot_px_(&f, 60, 20)[1] < 128); /* still at its beginning */
        LNV_CHECK((int)mot_px_(&f, 20, 20)[0] > 128);
        mot_draw_close_(&f);
    }
}

/* Nothing has happened for some seconds. Then the program destroys a node, or closes a popup, before the next frame begins: the time
 * that is known then is that of the last frame. */
static void test_motion_leaves_after_some_idle_seconds(void)
{
    const LnvValue vf = lnv_value_flags(MOT_FADE);
    int popup;
    for (popup = 0; popup < 2; ++popup) {
        MotDraw_ f;
        LnvNode a;
        int x0, y0, x1, y1, k;
        if (!mot_draw_open_(&f, 1.0f)) return;
        a = mot_box_(&f, f.page, 10.0f, 10.0f, 40.0f, 40.0f, lnv_color8(255u, 0u, 0u, 255u));
        LNV_CHECK_OK(lnv_node_set(f.ui, a, LNV_PROP_EXIT_MOTION, &vf));
        if (popup != 0) {
            LnvPopupDesc pd = lnv_popup_desc_default();
            LNV_CHECK_OK(lnv_node_detach(f.ui, a));
            pd.content = a;
            pd.placement = LNV_POPUP_CENTER;
            LNV_CHECK_OK(lnv_ui_open_popup(f.ui, &pd));
        }
        mot_step_and_draw_(&f, 16);
        mot_step_and_draw_(&f, 16);
        LNV_CHECK(!lnv_ui_needs_frame(f.ui, NULL));
        f.now_ns += 5 * LNV_NS_PER_SEC;
        if (popup != 0) lnv_ui_close_popup(f.ui, a);
        else lnv_node_destroy(f.ui, a);
        for (k = 0; k < 2; ++k) {
            mot_one_update_(&f, k * 16);
            mot_draw_frame_(&f);
            LNV_CHECK(mot_find_bbox_(&f, 0, &x0, &y0, &x1, &y1));
        }
        mot_step_and_draw_(&f, 1000);
        LNV_CHECK(!mot_find_bbox_(&f, 0, &x0, &y0, &x1, &y1));
        LNV_CHECK(!lnv_ui_needs_frame(f.ui, NULL));
        mot_draw_close_(&f);
    }
}

/* What changes while something is under way goes on from there: a move with its speed, an enter that turns into an exit with what is
 * left of the time. */
static void test_motion_changes_on_the_way(void)
{
    const LnvValue vf = lnv_value_flags(MOT_FADE);
    MotDraw_ f;
    LnvPopupDesc pd = lnv_popup_desc_default();
    LnvNode a, b, pop;
    int x[4], x0, y0, x1, y1, seen;

    if (!mot_draw_open_(&f, 1.0f)) return;
    a = mot_box_(&f, f.page, 10.0f, 10.0f, 20.0f, 20.0f, lnv_color8(255u, 0u, 0u, 255u));
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, a, LNV_PROP_MOVE_MOTION, true));
    mot_step_and_draw_(&f, 16);
    LNV_CHECK_OK(lnv_node_set_length(f.ui, a, LNV_PROP_ABSOLUTE_LEFT, lnv_length_dp(110.0f)));
    mot_step_and_draw_(&f, 16);
    mot_step_and_draw_(&f, 50);
    LNV_CHECK(mot_find_bbox_(&f, 0, &x[0], &y0, &x1, &y1));
    mot_step_and_draw_(&f, 10);
    LNV_CHECK(mot_find_bbox_(&f, 0, &x[1], &y0, &x1, &y1));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, a, LNV_PROP_ABSOLUTE_LEFT, lnv_length_dp(200.0f)));
    mot_step_and_draw_(&f, 1);
    LNV_CHECK(mot_find_bbox_(&f, 0, &x[2], &y0, &x1, &y1));
    mot_step_and_draw_(&f, 10);
    LNV_CHECK(mot_find_bbox_(&f, 0, &x[3], &y0, &x1, &y1));
    LNV_CHECK(x[1] - x[0] >= 4);
    LNV_CHECK(x[3] - x[2] >= x[1] - x[0] - 1); /* from rest it would be one or two */
    lnv_node_destroy(f.ui, a);

    /* A popup that is closed, opened again and made wider at once, while it grows: it goes to its new size. */
    pop = mot_box_(&f, f.page, 0.0f, 0.0f, 40.0f, 30.0f, lnv_color8(0u, 0u, 255u, 255u));
    LNV_CHECK_OK(lnv_node_detach(f.ui, pop));
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, pop, LNV_PROP_MOVE_MOTION, true));
    pd.content = pop;
    pd.placement = LNV_POPUP_CENTER;
    LNV_CHECK_OK(lnv_ui_open_popup(f.ui, &pd));
    mot_step_and_draw_(&f, 16);
    LNV_CHECK_OK(lnv_node_set_length(f.ui, pop, LNV_PROP_WIDTH, lnv_length_dp(80.0f)));
    mot_step_and_draw_(&f, 16);
    mot_step_and_draw_(&f, 50);
    lnv_ui_close_popup(f.ui, pop);
    LNV_CHECK_OK(lnv_ui_open_popup(f.ui, &pd));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, pop, LNV_PROP_WIDTH, lnv_length_dp(180.0f)));
    mot_step_and_draw_(&f, 16);
    mot_step_and_draw_(&f, 300);
    LNV_CHECK(mot_find_bbox_(&f, 2, &x0, &y0, &x1, &y1));
    LNV_CHECK(x1 - x0 > 160);
    lnv_ui_close_popup(f.ui, pop);
    lnv_node_destroy(f.ui, pop);

    b = mot_box_(&f, f.page, 100.0f, 100.0f, 20.0f, 20.0f, lnv_color8(0u, 255u, 0u, 255u));
    LNV_CHECK_OK(lnv_node_set(f.ui, b, LNV_PROP_ENTER_MOTION, &vf));
    LNV_CHECK_OK(lnv_node_set(f.ui, b, LNV_PROP_EXIT_MOTION, &vf));
    mot_step_and_draw_(&f, 16);
    mot_step_and_draw_(&f, 40);
    seen = (int)mot_px_(&f, 110, 110)[1];
    LNV_CHECK(seen > 40 && seen < 180);
    lnv_node_destroy(f.ui, b);
    mot_step_and_draw_(&f, 16);
    LNV_CHECK((int)mot_px_(&f, 110, 110)[1] > seen / 2);
    mot_step_and_draw_(&f, seen * 150 / 255 + 20);
    LNV_CHECK_EQ_INT((int)mot_px_(&f, 110, 110)[1], 0);
    LNV_CHECK(!lnv_ui_needs_frame(f.ui, NULL));
    mot_draw_close_(&f);
}

/* A window goes while something in it fades: nothing of it is left, and it does not wait for anybody to draw it. */
static void test_motion_window_goes_with_its_exits(void)
{
    const LnvValue vf = lnv_value_flags(MOT_FADE);
    MotDraw_ f;
    LnvUiViewportMetrics vm = lnv_ui_viewport_metrics_default();
    LnvViewportId vp = 0u;
    LnvNode own = {0u}, in;
    size_t before;
    if (!mot_draw_open_(&f, 1.0f)) return;
    vm.width = vm.height = 100.0f;
    vm.content_scale = 1.0f;
    LNV_CHECK_OK(lnv_node_create(f.ui, LNV_WIDGET_ABSOLUTE, &own));
    LNV_CHECK_OK(lnv_node_append(f.ui, f.page, own));
    LNV_REQUIRE(lnv_ui_viewport_create_(f.ui, own, "Two", lnv_rect(0.0f, 0.0f, 100.0f, 100.0f), &vm, &vp) == LNV_OK);
    before = lnv_handle_table_count(&f.ui->nodes);
    in = mot_box_(&f, own, 10.0f, 10.0f, 20.0f, 20.0f, lnv_color8(255u, 0u, 0u, 255u));
    LNV_CHECK_OK(lnv_node_set(f.ui, in, LNV_PROP_EXIT_MOTION, &vf));
    mot_step_and_draw_(&f, 16);
    lnv_node_destroy(f.ui, in);
    LNV_CHECK_EQ_U64(lnv_handle_table_count(&f.ui->nodes), before + 1u); /* its picture */
    LNV_CHECK_OK(lnv_ui_viewport_destroy_(f.ui, vp, false));
    LNV_CHECK_EQ_U64(lnv_handle_table_count(&f.ui->nodes), before);
    mot_draw_close_(&f);
}

LNV_TEST_SUITE(ui_motion) = {
    {"ui.motion.window_goes_with_its_exits", test_motion_window_goes_with_its_exits},
    {"ui.motion.changes_on_the_way", test_motion_changes_on_the_way},
    {"ui.motion.skeleton_props_and_enable", test_motion_skeleton_props_and_enable},
    {"ui.motion.random_diff_vs_disabled", test_motion_random_diff_vs_disabled},
    {"ui.motion.enter_formulas_and_directions", test_motion_enter_formulas_and_directions},
    {"ui.motion.enter_parent_appear_popup_vis_stagger_reduced", test_motion_enter_parent_appear_popup_vis_stagger_reduced},
    {"ui.motion.move_spring_retarget_and_size", test_motion_move_spring_retarget_and_size},
    {"ui.motion.move_reparent_and_noslide_cases", test_motion_move_reparent_and_noslide_cases},
    {"ui.motion.exit_destroy_safety_and_order", test_motion_exit_destroy_safety_and_order},
    {"ui.motion.exit_visibility_popup_reversal_and_reduced", test_motion_exit_visibility_popup_reversal_and_reduced},
    {"ui.motion.shared_element_fly", test_motion_shared_element_fly},
    {"ui.motion.oom_falls_back_cleanly", test_motion_oom_falls_back_cleanly},
    {"ui.motion.popup_closed_and_opened_at_once", test_motion_popup_closed_and_opened_at_once},
    {"ui.motion.fly_of_a_node_that_also_moves", test_motion_fly_of_a_node_that_also_moves},
    {"ui.motion.rows_of_a_derived_class", test_motion_rows_of_a_derived_class},
    {"ui.motion.pages_of_a_tab_view", test_motion_pages_of_a_tab_view},
    {"ui.motion.panels_of_a_dock_space", test_motion_panels_of_a_dock_space},
    {"ui.motion.moving_into_a_view", test_motion_moving_into_a_view},
    {"ui.motion.leaves_as_it_looked", test_motion_leaves_as_it_looked},
    {"ui.motion.random_calls", test_motion_random_calls},
    {"ui.motion.never_drawn_comes_to_its_end", test_motion_never_drawn_comes_to_its_end},
    {"ui.motion.slow_first_frame", test_motion_slow_first_frame},
    {"ui.motion.finished_in_the_handler_that_destroys", test_motion_finished_in_the_handler_that_destroys},
    {"ui.motion.finished_in_fini", test_motion_finished_in_fini},
    {"ui.motion.finished_by_a_submenu_that_closes", test_motion_finished_by_a_submenu_that_closes},
    {"ui.motion.no_memory_to_destroy_while_one_leaves", test_motion_no_memory_to_destroy_while_one_leaves},
    {"ui.motion.first_frame_updated_twice", test_motion_first_frame_updated_twice},
    {"ui.motion.leaves_after_some_idle_seconds", test_motion_leaves_after_some_idle_seconds},
};
LNV_TEST_SUITE_COUNT(ui_motion);
