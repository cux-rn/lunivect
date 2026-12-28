/*
 * Lunivect UI - Enter, exit, move, and shared-element motion tests (T6-FX-10, RFC-0046).
 * SPDX-License-Identifier: MIT
 */
#include "lnv_test.h"
#include "lunivect/ui.h"
#include "lunivect/ui_custom.h"
#include "lunivect/ui_widgets.h"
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

static void diff_ev_cb_(LnvUi *ui, const LnvUiEvent *ev, void *user)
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

LNV_TEST_SUITE(ui_motion) = {
    {"ui.motion.skeleton_props_and_enable", test_motion_skeleton_props_and_enable},
    {"ui.motion.random_diff_vs_disabled", test_motion_random_diff_vs_disabled},
};
LNV_TEST_SUITE_COUNT(ui_motion);
