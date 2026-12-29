/*
 * Lunivect UI - Phase 2 control widgets unit, interaction, semantics & zero-alloc tests
 * (CheckBox, RadioButton, Switch, ProgressBar, Slider, Tooltip; T2-UI-02 PR 2).
 * SPDX-License-Identifier: MIT
 */
#include "../ui_derived.h"
#include "../ui_gpu.h"
#include "lnv_test.h"
#include "test_synth_font.h"
#include "lunivect/core.h"
#include "lunivect/ui.h"
#include "lunivect/ui_workbench.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

typedef struct WcAllocStats {
    uint64_t allocs;
    uint64_t reallocs;
    uint64_t frees;
} WcAllocStats;

static void *wc_alloc(void *user, size_t size, size_t align)
{
    WcAllocStats *s = (WcAllocStats *)user;
    (void)align;
    s->allocs++;
    return malloc(size > 0u ? size : 1u);
}

static void *wc_realloc(void *user, void *ptr, size_t old_size, size_t new_size, size_t align)
{
    WcAllocStats *s = (WcAllocStats *)user;
    (void)old_size;
    (void)align;
    s->reallocs++;
    return realloc(ptr, new_size > 0u ? new_size : 1u);
}

static void wc_free(void *user, void *ptr, size_t size, size_t align)
{
    WcAllocStats *s = (WcAllocStats *)user;
    (void)size;
    (void)align;
    if (ptr != NULL) {
        s->frees++;
        free(ptr);
    }
}

static void wc_step(LnvUi *ui, float w, float h, int64_t t_ns)
{
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    fi.width = w;
    fi.height = h;
    fi.content_scale = 1.0f;
    fi.time_ns = t_ns;
    LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(ui));
}

static void wc_click_node(LnvUi *ui, LnvNode node, int64_t t_ns)
{
    LnvRect b = lnv_node_window_bounds(ui, node);
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.timestamp_ns = t_ns;
    ev.type = LNV_EVENT_POINTER_DOWN;
    ev.u.pointer.pointer_id = 1u;
    ev.u.pointer.button = LNV_BUTTON_LEFT;
    ev.u.pointer.clicks = 1u;
    ev.u.pointer.x = b.x + b.w * 0.5f;
    ev.u.pointer.y = b.y + b.h * 0.5f;
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    ev.type = LNV_EVENT_POINTER_UP;
    ev.timestamp_ns = t_ns + LNV_NS_PER_MS;
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    wc_step(ui, 400.0f, 300.0f, t_ns + 2 * LNV_NS_PER_MS);
}

static void wc_press_key(LnvUi *ui, LnvKey key, int64_t t_ns)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.timestamp_ns = t_ns;
    ev.type = LNV_EVENT_KEY_DOWN;
    ev.u.key.key = key;
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    wc_step(ui, 400.0f, 300.0f, t_ns + LNV_NS_PER_MS);
}

typedef struct WcEventSpy {
    uint32_t changes;
    uint32_t val_changes;
    uint32_t commits;
} WcEventSpy;

static void wc_on_change(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    WcEventSpy *spy = (WcEventSpy *)user;
    (void)ui;
    (void)ev;
    spy->changes++;
}

static void wc_on_val_change(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    WcEventSpy *spy = (WcEventSpy *)user;
    (void)ui;
    (void)ev;
    spy->val_changes++;
}

static void wc_on_commit(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    WcEventSpy *spy = (WcEventSpy *)user;
    (void)ui;
    (void)ev;
    spy->commits++;
}

static void test_checkbox_tristate_and_semantics(void)
{
    WcAllocStats stats;
    LnvAllocator alloc;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvNode root, col, cb;
    LnvSemantics sem;
    WcEventSpy spy;
    bool checked = false, indet = false;
    uint64_t a0;
    int i;

    memset(&stats, 0, sizeof(stats));
    memset(&spy, 0, sizeof(spy));
    alloc = lnv_allocator_init();
    alloc.alloc = wc_alloc;
    alloc.realloc = wc_realloc;
    alloc.free = wc_free;
    alloc.user = &stats;
    cd.allocator = &alloc;

    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_widget_check_box(ui) == LNV_OK);

    root = lnv_ui_root(ui);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COLUMN, &col) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_CHECK_BOX, &cb) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_string(ui, cb, LNV_PROP_TEXT, "Accept terms"));
    LNV_CHECK_OK(lnv_node_on(ui, cb, LNV_UI_EVENT_CHANGE, 0u, wc_on_change, &spy, NULL));
    LNV_CHECK_OK(lnv_node_on(ui, cb, LNV_UI_EVENT_VALUE_CHANGED, 0u, wc_on_val_change, &spy, NULL));
    LNV_CHECK_OK(lnv_node_append(ui, root, col));
    LNV_CHECK_OK(lnv_node_append(ui, col, cb));

    wc_step(ui, 400.0f, 300.0f, 16 * LNV_NS_PER_MS);
    LNV_CHECK_OK(lnv_ui_semantics(ui, cb, &sem));
    LNV_CHECK_EQ_U64(sem.role, LNV_ROLE_CHECKBOX);
    LNV_CHECK(sem.name != NULL && strcmp(sem.name, "Accept terms") == 0);
    LNV_CHECK((sem.states & (LNV_SEM_STATE_CHECKED | LNV_SEM_STATE_MIXED)) == 0u);

    /* Pointer click checks it. */
    wc_click_node(ui, cb, 32 * LNV_NS_PER_MS);
    checked = lnv_node_get_bool(ui, cb, LNV_PROP_CHECKED);
    LNV_CHECK(checked);
    LNV_CHECK((lnv_node_states(ui, cb) & LNV_STATE_CHECKED) != 0u);
    LNV_CHECK_EQ_U64(spy.changes, 1u);
    LNV_CHECK_EQ_U64(spy.val_changes, 1u);

    /* Space unchecks it. */
    wc_press_key(ui, LNV_KEY_SPACE, 48 * LNV_NS_PER_MS);
    checked = lnv_node_get_bool(ui, cb, LNV_PROP_CHECKED);
    LNV_CHECK(!checked);
    LNV_CHECK((lnv_node_states(ui, cb) & LNV_STATE_CHECKED) == 0u);
    LNV_CHECK_EQ_U64(spy.changes, 2u);

    /* Indeterminate exposes MIXED semantic state; clicking clears indeterminate and sets checked. */
    LNV_CHECK_OK(lnv_node_set_bool(ui, cb, LNV_PROP_INDETERMINATE, true));
    wc_step(ui, 400.0f, 300.0f, 64 * LNV_NS_PER_MS);
    LNV_CHECK_OK(lnv_ui_semantics(ui, cb, &sem));
    LNV_CHECK((sem.states & LNV_SEM_STATE_MIXED) != 0u);
    LNV_CHECK((sem.states & LNV_SEM_STATE_CHECKED) == 0u);

    LNV_CHECK_OK(lnv_ui_semantic_action(ui, cb, LNV_SEM_ACTION_CLICK, NULL));
    indet = lnv_node_get_bool(ui, cb, LNV_PROP_INDETERMINATE);
    checked = lnv_node_get_bool(ui, cb, LNV_PROP_CHECKED);
    LNV_CHECK(!indet);
    LNV_CHECK(checked);
    LNV_CHECK_EQ_U64(spy.changes, 3u);

    /* Steady-state Space toggle performs zero heap allocations once caches are warm. */
    wc_press_key(ui, LNV_KEY_SPACE, 80 * LNV_NS_PER_MS);
    wc_press_key(ui, LNV_KEY_SPACE, 96 * LNV_NS_PER_MS);
    a0 = stats.allocs + stats.reallocs;
    for (i = 0; i < 10; ++i) {
        wc_press_key(ui, LNV_KEY_SPACE, (112 + (int64_t)i * 16) * LNV_NS_PER_MS);
    }
    LNV_CHECK_EQ_U64(stats.allocs + stats.reallocs, a0);

    /* Disabled checkbox ignores clicks & Space. */
    LNV_CHECK_OK(lnv_node_set_bool(ui, cb, LNV_PROP_ENABLED, false));
    wc_step(ui, 400.0f, 300.0f, 400 * LNV_NS_PER_MS);
    {
        uint32_t before = spy.changes;
        wc_click_node(ui, cb, 416 * LNV_NS_PER_MS);
        LNV_CHECK_EQ_U64(spy.changes, before);
    }

    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

static void test_radiobutton_groups_and_keyboard(void)
{
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvNode root, col, r1, r2, r3, box_a, box_b, g1, g2, other;
    WcEventSpy spy;
    bool c1 = false, c2 = false, c3 = false;

    memset(&spy, 0, sizeof(spy));
    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_widget_radio_button(ui) == LNV_OK);

    root = lnv_ui_root(ui);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COLUMN, &col) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_RADIO_BUTTON, &r1) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_RADIO_BUTTON, &r2) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_RADIO_BUTTON, &r3) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_bool(ui, r1, LNV_PROP_CHECKED, true));
    LNV_CHECK_OK(lnv_node_set_bool(ui, r2, LNV_PROP_ENABLED, false)); /* disabled middle peer */
    LNV_CHECK_OK(lnv_node_on(ui, col, LNV_UI_EVENT_CHANGE, 0u, wc_on_change, &spy, NULL));

    LNV_CHECK_OK(lnv_node_append(ui, root, col));
    LNV_CHECK_OK(lnv_node_append(ui, col, r1));
    LNV_CHECK_OK(lnv_node_append(ui, col, r2));
    LNV_CHECK_OK(lnv_node_append(ui, col, r3));

    /* Named group across nested containers + independent second named group. */
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_ROW, &box_a) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_ROW, &box_b) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_RADIO_BUTTON, &g1) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_RADIO_BUTTON, &g2) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_RADIO_BUTTON, &other) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_string(ui, g1, LNV_PROP_GROUP_NAME, "mode"));
    LNV_CHECK_OK(lnv_node_set_string(ui, g2, LNV_PROP_GROUP_NAME, "mode"));
    LNV_CHECK_OK(lnv_node_set_string(ui, other, LNV_PROP_GROUP_NAME, "other"));
    LNV_CHECK_OK(lnv_node_set_bool(ui, g1, LNV_PROP_CHECKED, true));
    LNV_CHECK_OK(lnv_node_set_bool(ui, other, LNV_PROP_CHECKED, true));
    LNV_CHECK_OK(lnv_node_append(ui, col, box_a));
    LNV_CHECK_OK(lnv_node_append(ui, col, box_b));
    LNV_CHECK_OK(lnv_node_append(ui, box_a, g1));
    LNV_CHECK_OK(lnv_node_append(ui, box_b, g2));
    LNV_CHECK_OK(lnv_node_append(ui, box_b, other));

    wc_step(ui, 400.0f, 300.0f, 16 * LNV_NS_PER_MS);

    /* Clicking already-checked r1 does not re-emit onChange. */
    wc_click_node(ui, r1, 32 * LNV_NS_PER_MS);
    LNV_CHECK_EQ_U64(spy.changes, 0u);

    /* Arrow DOWN on r1 skips disabled r2 and selects + focuses r3! */
    wc_press_key(ui, LNV_KEY_DOWN, 48 * LNV_NS_PER_MS);
    LNV_CHECK_EQ_U64(lnv_ui_focused(ui).id, r3.id);
    c1 = lnv_node_get_bool(ui, r1, LNV_PROP_CHECKED);
    c2 = lnv_node_get_bool(ui, r2, LNV_PROP_CHECKED);
    c3 = lnv_node_get_bool(ui, r3, LNV_PROP_CHECKED);
    LNV_CHECK(!c1 && !c2 && c3);
    LNV_CHECK_EQ_U64(spy.changes, 1u);

    /* Arrow DOWN again wraps back to r1. */
    wc_press_key(ui, LNV_KEY_DOWN, 64 * LNV_NS_PER_MS);
    LNV_CHECK_EQ_U64(lnv_ui_focused(ui).id, r1.id);
    c1 = lnv_node_get_bool(ui, r1, LNV_PROP_CHECKED);
    c3 = lnv_node_get_bool(ui, r3, LNV_PROP_CHECKED);
    LNV_CHECK(c1 && !c3);

    /* Clicking g2 unchecks g1 across containers but leaves `other` untouched. */
    wc_click_node(ui, g2, 80 * LNV_NS_PER_MS);
    c1 = lnv_node_get_bool(ui, g1, LNV_PROP_CHECKED);
    c2 = lnv_node_get_bool(ui, g2, LNV_PROP_CHECKED);
    c3 = lnv_node_get_bool(ui, other, LNV_PROP_CHECKED);
    LNV_CHECK(!c1 && c2 && c3);

    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

static void test_switch_and_progressbar_and_idle(void)
{
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvNode root, col, sw, pb;
    WcEventSpy spy;
    bool checked = false;
    int64_t deadline = INT64_MAX;
    LnvSemantics sem;

    memset(&spy, 0, sizeof(spy));
    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_widget_switch(ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_widget_progress_bar(ui) == LNV_OK);

    root = lnv_ui_root(ui);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COLUMN, &col) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_SWITCH, &sw) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PROGRESS_BAR, &pb) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_string(ui, sw, LNV_PROP_TEXT, "Dark mode"));
    LNV_CHECK_OK(lnv_node_on(ui, sw, LNV_UI_EVENT_CHANGE, 0u, wc_on_change, &spy, NULL));
    LNV_CHECK_OK(lnv_node_set_float(ui, pb, LNV_PROP_VALUE, 42.0f));
    LNV_CHECK_OK(lnv_node_append(ui, root, col));
    LNV_CHECK_OK(lnv_node_append(ui, col, sw));
    LNV_CHECK_OK(lnv_node_append(ui, col, pb));

    wc_step(ui, 400.0f, 300.0f, 16 * LNV_NS_PER_MS);
    /* Idle when settled! */
    LNV_CHECK(!lnv_ui_needs_frame(ui, &deadline));
    LNV_CHECK(deadline == INT64_MAX);

    LNV_CHECK_OK(lnv_ui_semantics(ui, pb, &sem));
    LNV_CHECK_EQ_U64(sem.role, LNV_ROLE_PROGRESS);
    LNV_CHECK_NEAR(sem.value, 42.0f, 1e-4f);
    LNV_CHECK_NEAR(sem.max_value, 100.0f, 1e-4f);

    /* Clicking Switch toggles and schedules finite 120ms thumb animation, then returns to idle! */
    wc_click_node(ui, sw, 32 * LNV_NS_PER_MS);
    checked = lnv_node_get_bool(ui, sw, LNV_PROP_CHECKED);
    LNV_CHECK(checked);
    LNV_CHECK_EQ_U64(spy.changes, 1u);
    LNV_CHECK(lnv_ui_needs_frame(ui, &deadline));

    /* Advance past 120ms -> Switch finishes animating and UI returns to B-IDLE! */
    wc_step(ui, 400.0f, 300.0f, 200 * LNV_NS_PER_MS);
    LNV_CHECK(!lnv_ui_needs_frame(ui, &deadline));
    LNV_CHECK(deadline == INT64_MAX);

    /* Return key also toggles Switch. */
    wc_press_key(ui, LNV_KEY_RETURN, 216 * LNV_NS_PER_MS);
    checked = lnv_node_get_bool(ui, sw, LNV_PROP_CHECKED);
    LNV_CHECK(!checked);
    LNV_CHECK_EQ_U64(spy.changes, 2u);
    wc_step(ui, 400.0f, 300.0f, 400 * LNV_NS_PER_MS);

    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

typedef struct WcDrawn {
    LnvGpuDevice *dev;
    LnvRender2D *r2d;
    LnvGpuTexture tex;
    LnvUi *ui;
    int64_t t_ns;
} WcDrawn;

/* One frame as an application does it, and then: does the UI want another one now or soon? */
static bool wc_goes_on(WcDrawn *d)
{
    LnvRender2DTarget rt;
    LnvCanvas *cv = NULL;
    int64_t deadline = INT64_MAX;
    d->t_ns += 6 * LNV_NS_PER_MS;
    wc_step(d->ui, 64.0f, 64.0f, d->t_ns);
    LNV_CHECK_OK(lnv_gpu_begin_frame(d->dev, NULL));
    memset(&rt, 0, sizeof(rt));
    rt.size = (uint32_t)sizeof(rt);
    rt.texture = d->tex;
    rt.load = LNV_GPU_LOAD_CLEAR;
    rt.content_scale = 1.0f;
    rt.time_ns = d->t_ns;
    LNV_CHECK_OK(lnv_render2d_begin(d->r2d, &rt, &cv));
    if (cv != NULL) {
        LNV_CHECK_OK(lnv_ui_draw(d->ui, cv));
        LNV_CHECK_OK(lnv_render2d_end(d->r2d, cv, NULL));
    }
    LNV_CHECK_OK(lnv_gpu_end_frame(d->dev));
    if (lnv_ui_needs_frame(d->ui, &deadline)) return true;
    LNV_CHECK(deadline > d->t_ns + 50 * LNV_NS_PER_MS);
    return false;
}

/* What moves asks for every frame, at the rate of the display (KI-2253), a bar without a known end with less motion, too: it
 * still has to say that something is going on (KI-2252). What nobody sees asks for none. */
static void test_moving_widgets_ask_for_every_frame(void)
{
    LnvGpuDeviceDesc gd = ui_test_gpu_desc();
    LnvUiDesc ud = lnv_ui_desc_default();
    LnvStatusSectionDesc sd;
    LnvGpuTextureDesc td;
    LnvContext *ctx = NULL;
    WcDrawn d;
    LnvNode col, sw, box, bars[2];
    uint32_t k, i;
    memset(&d, 0, sizeof(d));
    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    if (lnv_gpu_device_create(ctx, &gd, &d.dev) != LNV_OK) {   /* nothing can draw here */
        lnv_context_destroy(ctx);
        return;
    }
    LNV_REQUIRE(lnv_render2d_create(d.dev, NULL, &d.r2d) == LNV_OK);
    memset(&td, 0, sizeof(td));
    td.size = (uint32_t)sizeof(td);
    td.width = td.height = 64u;
    td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    td.usage = LNV_GPU_TEXTURE_RENDER_TARGET;
    LNV_REQUIRE(lnv_gpu_texture_create(d.dev, &td, NULL, &d.tex) == LNV_OK);
    ud.render2d = d.r2d;
    LNV_REQUIRE(lnv_ui_create(ctx, &ud, &d.ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(d.ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED | LNV_WIDGETS_PRO) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(d.ui, LNV_WIDGET_COLUMN, &col) == LNV_OK && lnv_node_append(d.ui, lnv_ui_root(d.ui), col) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(d.ui, LNV_WIDGET_SWITCH, &sw) == LNV_OK && lnv_node_append(d.ui, col, sw) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(d.ui, LNV_WIDGET_COLUMN, &box) == LNV_OK && lnv_node_append(d.ui, col, box) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(d.ui, LNV_WIDGET_PROGRESS_BAR, &bars[0]) == LNV_OK && lnv_node_append(d.ui, box, bars[0]) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(d.ui, LNV_WIDGET_STATUS_BAR, &bars[1]) == LNV_OK && lnv_node_append(d.ui, box, bars[1]) == LNV_OK);
    memset(&sd, 0, sizeof(sd));
    sd.section_id = "p";
    sd.kind = LNV_STATUS_SECTION_PROGRESS;
    sd.visible = true;
    LNV_CHECK_OK(lnv_status_bar_set_sections(d.ui, bars[1], &sd, 1u));
    for (i = 0u; i < 3u; ++i) (void)wc_goes_on(&d);
    LNV_CHECK(!wc_goes_on(&d));

    wc_click_node(d.ui, sw, d.t_ns);   /* 120 ms, and one frame when it is there */
    for (i = 0u; i < 20u; ++i) LNV_CHECK(wc_goes_on(&d));
    for (i = 0u; i < 3u; ++i) (void)wc_goes_on(&d);
    LNV_CHECK(!wc_goes_on(&d));
    lnv_anim_driver_set_reduced_motion(lnv_ui_anim_driver(d.ui), true);
    wc_click_node(d.ui, sw, d.t_ns);
    for (i = 0u; i < 3u; ++i) (void)wc_goes_on(&d);
    LNV_CHECK(!wc_goes_on(&d));

    for (k = 0u; k < 2u; ++k) {
        LnvNode what[3];
        uint32_t w;
        what[0] = bars[k];
        what[1] = box;
        what[2] = col;
        if (k == 0u) LNV_CHECK_OK(lnv_node_set_bool(d.ui, bars[0], LNV_PROP_INDETERMINATE, true));
        else LNV_CHECK_OK(lnv_status_bar_set_progress(d.ui, bars[1], "p", 0.0f, true, true));
        for (i = 0u; i < 60u; ++i) {   /* less motion comes and goes while it is on its way */
            if (i % 20u == 0u) lnv_anim_driver_set_reduced_motion(lnv_ui_anim_driver(d.ui), i != 20u);
            LNV_CHECK(wc_goes_on(&d));
        }
        for (w = 0u; w < 3u; ++w) {   /* hidden and collapsed, itself and what it is in */
            for (i = 1u; i <= 2u; ++i) {
                LNV_CHECK_OK(lnv_node_set_enum(d.ui, what[w], LNV_PROP_VISIBILITY, i));
                (void)wc_goes_on(&d);
                (void)wc_goes_on(&d);
                LNV_CHECK(!wc_goes_on(&d));
                LNV_CHECK_OK(lnv_node_set_enum(d.ui, what[w], LNV_PROP_VISIBILITY, 0u));
                (void)wc_goes_on(&d);
                LNV_CHECK(wc_goes_on(&d));
            }
        }
        if (k == 0u) LNV_CHECK_OK(lnv_node_set_bool(d.ui, bars[0], LNV_PROP_INDETERMINATE, false));
        else LNV_CHECK_OK(lnv_status_bar_set_progress(d.ui, bars[1], "p", 0.5f, false, true));
        for (i = 0u; i < 2u; ++i) (void)wc_goes_on(&d);
        LNV_CHECK(!wc_goes_on(&d));
    }
    LNV_CHECK_OK(lnv_node_set_bool(d.ui, bars[0], LNV_PROP_INDETERMINATE, true));   /* and destroyed while they go on */
    LNV_CHECK_OK(lnv_status_bar_set_progress(d.ui, bars[1], "p", 0.0f, true, true));
    LNV_CHECK(wc_goes_on(&d));
    lnv_node_destroy(d.ui, box);
    (void)wc_goes_on(&d);
    LNV_CHECK(!wc_goes_on(&d));

    lnv_ui_destroy(d.ui);
    lnv_gpu_texture_destroy(d.dev, d.tex);
    lnv_render2d_destroy(d.r2d);
    lnv_gpu_device_destroy(d.dev);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

static void test_slider_drag_keys_step_rtl_and_zero_alloc(void)
{
    WcAllocStats stats;
    LnvAllocator alloc;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvNode root, col, sl, vsl;
    WcEventSpy spy;
    LnvRect b;
    LnvEvent ev;
    float val = 0.0f;
    uint64_t a0;
    int i;

    memset(&stats, 0, sizeof(stats));
    memset(&spy, 0, sizeof(spy));
    alloc = lnv_allocator_init();
    alloc.alloc = wc_alloc;
    alloc.realloc = wc_realloc;
    alloc.free = wc_free;
    alloc.user = &stats;
    cd.allocator = &alloc;

    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_widget_slider(ui) == LNV_OK);

    root = lnv_ui_root(ui);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COLUMN, &col) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_SLIDER, &sl) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_SLIDER, &vsl) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(ui, sl, LNV_PROP_WIDTH, lnv_length_dp(216.0f))); /* usable track = 200 dp */
    LNV_CHECK_OK(lnv_node_set_float(ui, sl, LNV_PROP_STEP, 10.0f));
    LNV_CHECK_OK(lnv_node_set_enum(ui, vsl, LNV_PROP_ORIENTATION, 1u)); /* vertical */
    LNV_CHECK_OK(lnv_node_set_length(ui, vsl, LNV_PROP_HEIGHT, lnv_length_dp(116.0f))); /* usable track = 100 dp */
    LNV_CHECK_OK(lnv_node_on(ui, sl, LNV_UI_EVENT_CHANGE, 0u, wc_on_change, &spy, NULL));
    LNV_CHECK_OK(lnv_node_on(ui, sl, LNV_UI_EVENT_VALUE_COMMITTED, 0u, wc_on_commit, &spy, NULL));
    LNV_CHECK_OK(lnv_node_append(ui, root, col));
    LNV_CHECK_OK(lnv_node_append(ui, col, sl));
    LNV_CHECK_OK(lnv_node_append(ui, col, vsl));

    wc_step(ui, 400.0f, 300.0f, 16 * LNV_NS_PER_MS);
    b = lnv_node_window_bounds(ui, sl);

    /* Pointer down at 25% -> snapped to 30 (nearest step=10), drag to 50% -> 50, pointer up -> 1 commit! */
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_POINTER_DOWN;
    ev.timestamp_ns = 32 * LNV_NS_PER_MS;
    ev.u.pointer.pointer_id = 1u;
    ev.u.pointer.button = LNV_BUTTON_LEFT;
    ev.u.pointer.x = b.x + 8.0f + 54.0f; /* 27% -> 30 */
    ev.u.pointer.y = b.y + b.h * 0.5f;
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    ev.type = LNV_EVENT_POINTER_MOVE;
    ev.timestamp_ns = 40 * LNV_NS_PER_MS;
    ev.u.pointer.x = b.x + 8.0f + 100.0f; /* 50% -> 50 */
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    wc_step(ui, 400.0f, 300.0f, 48 * LNV_NS_PER_MS);
    val = lnv_node_get_float(ui, sl, LNV_PROP_VALUE);
    LNV_CHECK_NEAR(val, 50.0f, 1e-3f);
    LNV_CHECK_EQ_U64(spy.changes, 2u);
    LNV_CHECK_EQ_U64(spy.commits, 0u);

    ev.type = LNV_EVENT_POINTER_UP;
    ev.timestamp_ns = 56 * LNV_NS_PER_MS;
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    wc_step(ui, 400.0f, 300.0f, 64 * LNV_NS_PER_MS);
    LNV_CHECK_EQ_U64(spy.commits, 1u);

    /* Keyboard stepping: RIGHT (+10 -> 60), END (100), HOME (0). */
    wc_press_key(ui, LNV_KEY_RIGHT, 80 * LNV_NS_PER_MS);
    val = lnv_node_get_float(ui, sl, LNV_PROP_VALUE);
    LNV_CHECK_NEAR(val, 60.0f, 1e-3f);
    LNV_CHECK_EQ_U64(spy.commits, 2u);

    wc_press_key(ui, LNV_KEY_END, 96 * LNV_NS_PER_MS);
    val = lnv_node_get_float(ui, sl, LNV_PROP_VALUE);
    LNV_CHECK_NEAR(val, 100.0f, 1e-3f);

    wc_press_key(ui, LNV_KEY_HOME, 112 * LNV_NS_PER_MS);
    val = lnv_node_get_float(ui, sl, LNV_PROP_VALUE);
    LNV_CHECK_NEAR(val, 0.0f, 1e-3f);

    /* Semantic INCREMENT steps by 10. */
    LNV_CHECK_OK(lnv_ui_semantic_action(ui, sl, LNV_SEM_ACTION_INCREMENT, NULL));
    val = lnv_node_get_float(ui, sl, LNV_PROP_VALUE);
    LNV_CHECK_NEAR(val, 10.0f, 1e-3f);

    /* Vertical slider: clicking near top (y = b.y + 8 + 20) sets ~80. */
    {
        LnvRect vb = lnv_node_window_bounds(ui, vsl);
        memset(&ev, 0, sizeof(ev));
        ev.type = LNV_EVENT_POINTER_DOWN;
        ev.timestamp_ns = 128 * LNV_NS_PER_MS;
        ev.u.pointer.pointer_id = 1u;
        ev.u.pointer.button = LNV_BUTTON_LEFT;
        ev.u.pointer.x = vb.x + vb.w * 0.5f;
        ev.u.pointer.y = vb.y + 8.0f + 20.0f;
        LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
        ev.type = LNV_EVENT_POINTER_UP;
        ev.timestamp_ns = 132 * LNV_NS_PER_MS;
        LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
        wc_step(ui, 400.0f, 300.0f, 144 * LNV_NS_PER_MS);
        val = lnv_node_get_float(ui, vsl, LNV_PROP_VALUE);
        LNV_CHECK_NEAR(val, 80.0f, 1e-2f);
    }

    /* RTL flips horizontal LEFT/RIGHT! */
    LNV_CHECK_OK(lnv_node_set_enum(ui, sl, LNV_PROP_DIRECTION, 2u)); /* rtl */
    LNV_CHECK_OK(lnv_node_focus(ui, sl, LNV_FOCUS_PROGRAM));
    wc_step(ui, 400.0f, 300.0f, 160 * LNV_NS_PER_MS);
    wc_press_key(ui, LNV_KEY_LEFT, 176 * LNV_NS_PER_MS); /* RTL LEFT increases -> 20 */
    val = lnv_node_get_float(ui, sl, LNV_PROP_VALUE);
    LNV_CHECK_NEAR(val, 20.0f, 1e-3f);

    /* Zero steady-state heap allocations during 20 frames of slider keyboard & drag interaction. */
    a0 = stats.allocs + stats.reallocs;
    for (i = 0; i < 20; ++i) {
        wc_press_key(ui, (i % 2 == 0) ? LNV_KEY_LEFT : LNV_KEY_RIGHT, (200 + (int64_t)i * 16) * LNV_NS_PER_MS);
    }
    LNV_CHECK_EQ_U64(stats.allocs + stats.reallocs, a0);

    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

static void test_slider_second_finger_commits(void)
{
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvNode root, sl;
    WcEventSpy spy;
    LnvRect b;
    LnvEvent ev;

    memset(&spy, 0, sizeof(spy));
    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_widget_slider(ui) == LNV_OK);

    root = lnv_ui_root(ui);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_SLIDER, &sl) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(ui, sl, LNV_PROP_WIDTH, lnv_length_dp(216.0f)));
    LNV_CHECK_OK(lnv_node_set_float(ui, sl, LNV_PROP_STEP, 10.0f));
    LNV_CHECK_OK(lnv_node_on(ui, sl, LNV_UI_EVENT_CHANGE, 0u, wc_on_change, &spy, NULL));
    LNV_CHECK_OK(lnv_node_on(ui, sl, LNV_UI_EVENT_VALUE_COMMITTED, 0u, wc_on_commit, &spy, NULL));
    LNV_CHECK_OK(lnv_node_append(ui, root, sl));
    wc_step(ui, 400.0f, 300.0f, 16 * LNV_NS_PER_MS);
    b = lnv_node_window_bounds(ui, sl);

    /* Finger 1 presses at 50% (value 0 -> 50), then finger 2 presses at the same spot and lifts:
     * finger 1's change must still be committed once. */
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_POINTER_DOWN;
    ev.timestamp_ns = 32 * LNV_NS_PER_MS;
    ev.u.pointer.pointer_id = 1u;
    ev.u.pointer.pointer_type = LNV_POINTER_TOUCH;
    ev.u.pointer.button = LNV_BUTTON_LEFT;
    ev.u.pointer.x = b.x + 8.0f + 100.0f;
    ev.u.pointer.y = b.y + b.h * 0.5f;
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    wc_step(ui, 400.0f, 300.0f, 40 * LNV_NS_PER_MS);
    LNV_CHECK_NEAR(lnv_node_get_float(ui, sl, LNV_PROP_VALUE), 50.0f, 1e-3f);
    LNV_CHECK_EQ_U64(spy.changes, 1u);
    LNV_CHECK_EQ_U64(spy.commits, 0u);

    ev.type = LNV_EVENT_POINTER_DOWN;
    ev.timestamp_ns = 48 * LNV_NS_PER_MS;
    ev.u.pointer.pointer_id = 2u;
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    wc_step(ui, 400.0f, 300.0f, 56 * LNV_NS_PER_MS);
    LNV_CHECK_EQ_U64(spy.changes, 1u);
    LNV_CHECK_EQ_U64(spy.commits, 1u);

    ev.type = LNV_EVENT_POINTER_UP;
    ev.timestamp_ns = 64 * LNV_NS_PER_MS;
    ev.u.pointer.pointer_id = 2u;
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    ev.timestamp_ns = 72 * LNV_NS_PER_MS;
    ev.u.pointer.pointer_id = 1u;
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    wc_step(ui, 400.0f, 300.0f, 80 * LNV_NS_PER_MS);
    LNV_CHECK_EQ_U64(spy.changes, 1u);
    LNV_CHECK_EQ_U64(spy.commits, 1u);

    /* Finger 1 presses at 20% (50 -> 20), finger 2 takes over at 80% (commits 20, changes to 80), then lifts (commits 80). */
    ev.type = LNV_EVENT_POINTER_DOWN;
    ev.timestamp_ns = 96 * LNV_NS_PER_MS;
    ev.u.pointer.pointer_id = 1u;
    ev.u.pointer.x = b.x + 8.0f + 40.0f;
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    wc_step(ui, 400.0f, 300.0f, 104 * LNV_NS_PER_MS);
    LNV_CHECK_NEAR(lnv_node_get_float(ui, sl, LNV_PROP_VALUE), 20.0f, 1e-3f);
    LNV_CHECK_EQ_U64(spy.changes, 2u);
    LNV_CHECK_EQ_U64(spy.commits, 1u);

    ev.type = LNV_EVENT_POINTER_DOWN;
    ev.timestamp_ns = 112 * LNV_NS_PER_MS;
    ev.u.pointer.pointer_id = 2u;
    ev.u.pointer.x = b.x + 8.0f + 160.0f;
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    wc_step(ui, 400.0f, 300.0f, 120 * LNV_NS_PER_MS);
    LNV_CHECK_NEAR(lnv_node_get_float(ui, sl, LNV_PROP_VALUE), 80.0f, 1e-3f);
    LNV_CHECK_EQ_U64(spy.changes, 3u);
    LNV_CHECK_EQ_U64(spy.commits, 2u);

    ev.type = LNV_EVENT_POINTER_UP;
    ev.timestamp_ns = 128 * LNV_NS_PER_MS;
    ev.u.pointer.pointer_id = 2u;
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    wc_step(ui, 400.0f, 300.0f, 136 * LNV_NS_PER_MS);
    LNV_CHECK_EQ_U64(spy.changes, 3u);
    LNV_CHECK_EQ_U64(spy.commits, 3u);

    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

static void test_tooltip_widget_and_hover_popup(void)
{
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvNode root, col, btn, explicit_tt, sem_children[8];
    LnvRect bb;
    LnvEvent ev;
    LnvSemantics sem;
    int64_t deadline = INT64_MAX;
    uint32_t sc, i;
    bool found_tt = false;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_widget_button(ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_widget_tooltip(ui) == LNV_OK);

    root = lnv_ui_root(ui);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COLUMN, &col) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_BUTTON, &btn) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_string(ui, btn, LNV_PROP_TEXT, "Save"));
    LNV_CHECK_OK(lnv_node_set_string(ui, btn, LNV_PROP_TOOL_TIP, "Save current document"));
    LNV_CHECK_OK(lnv_node_append(ui, root, col));
    LNV_CHECK_OK(lnv_node_append(ui, col, btn));

    /* Explicit Tooltip widget exposes LNV_ROLE_TOOLTIP & text name. */
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TOOLTIP, &explicit_tt) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_string(ui, explicit_tt, LNV_PROP_TEXT, "Inline hint"));
    LNV_CHECK_OK(lnv_ui_semantics(ui, explicit_tt, &sem));
    LNV_CHECK_EQ_U64(sem.role, LNV_ROLE_TOOLTIP);
    LNV_CHECK(sem.name != NULL && strcmp(sem.name, "Inline hint") == 0);
    lnv_node_destroy(ui, explicit_tt);

    wc_step(ui, 400.0f, 300.0f, 16 * LNV_NS_PER_MS);
    bb = lnv_node_window_bounds(ui, btn);

    /* Hover btn -> schedules 500ms tooltip deadline without immediately opening popup. */
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_POINTER_MOVE;
    ev.timestamp_ns = 32 * LNV_NS_PER_MS;
    ev.u.pointer.pointer_id = 1u;
    ev.u.pointer.x = bb.x + bb.w * 0.5f;
    ev.u.pointer.y = bb.y + bb.h * 0.5f;
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    wc_step(ui, 400.0f, 300.0f, 32 * LNV_NS_PER_MS);
    /* Advance past Button's 100ms hover style transition so only the 500ms tooltip deadline remains. */
    wc_step(ui, 400.0f, 300.0f, 150 * LNV_NS_PER_MS);

    LNV_CHECK(!lnv_ui_needs_frame(ui, &deadline));
    LNV_CHECK(deadline == 532 * LNV_NS_PER_MS);

    /* Advance past 500ms -> built-in Tooltip popup opens in overlay & semantic tree without stealing focus! */
    wc_step(ui, 400.0f, 300.0f, 540 * LNV_NS_PER_MS);
    LNV_CHECK_EQ_U64(lnv_ui_focused(ui).id, 0u);
    sc = lnv_ui_semantic_children(ui, root, sem_children, 8u);
    for (i = 0u; i < sc && i < 8u; ++i) {
        if (lnv_ui_semantics(ui, sem_children[i], &sem) == LNV_OK && sem.role == LNV_ROLE_TOOLTIP &&
            sem.name != NULL && strcmp(sem.name, "Save current document") == 0) {
            found_tt = true;
        }
    }
    LNV_CHECK(found_tt);

    /* Moving pointer away dismisses the Tooltip popup cleanly. */
    ev.type = LNV_EVENT_POINTER_MOVE;
    ev.timestamp_ns = 600 * LNV_NS_PER_MS;
    ev.u.pointer.x = 390.0f;
    ev.u.pointer.y = 290.0f;
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    wc_step(ui, 400.0f, 300.0f, 600 * LNV_NS_PER_MS);
    found_tt = false;
    sc = lnv_ui_semantic_children(ui, root, sem_children, 8u);
    for (i = 0u; i < sc && i < 8u; ++i) {
        if (lnv_ui_semantics(ui, sem_children[i], &sem) == LNV_OK && sem.role == LNV_ROLE_TOOLTIP) {
            found_tt = true;
        }
    }
    LNV_CHECK(!found_tt);

    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

static void test_radiobutton_large_group_and_text_hover_zero_alloc(void)
{
    WcAllocStats stats;
    LnvAllocator alloc;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvTextEngine *te = NULL;
    LnvFontCollection *fc = NULL;
    uint8_t *ttf = NULL;
    size_t ttf_size = 0u;
    LnvUi *ui = NULL;
    LnvUiDesc ud = lnv_ui_desc_default();
    LnvNode root, col, radios[100], cb, rb, sw, tt;
    LnvTheme *hover_theme = NULL;
    uint32_t i, checked_cnt;
    int64_t t_ms;

    memset(&stats, 0, sizeof(stats));
    alloc = lnv_allocator_init();
    alloc.alloc = wc_alloc;
    alloc.realloc = wc_realloc;
    alloc.free = wc_free;
    alloc.user = &stats;
    cd.allocator = &alloc;

    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_text_engine_create(ctx, NULL, &te) == LNV_OK);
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

    ud.text = te;
    ud.fonts = fc;
    LNV_REQUIRE(lnv_ui_create(ctx, &ud, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_widget_check_box(ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_widget_radio_button(ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_widget_switch(ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_widget_tooltip(ui) == LNV_OK);

    /* 1. 100-item RadioButton group: select #10 then #90 -> only #90 checked; arrow keys reach #100! */
    root = lnv_ui_root(ui);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COLUMN, &col) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(ui, root, col));
    for (i = 0u; i < 100u; ++i) {
        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_RADIO_BUTTON, &radios[i]) == LNV_OK);
        LNV_CHECK_OK(lnv_node_set_string(ui, radios[i], LNV_PROP_GROUP_NAME, "hundred"));
        LNV_CHECK_OK(lnv_node_append(ui, col, radios[i]));
    }
    wc_step(ui, 400.0f, 3000.0f, 16 * LNV_NS_PER_MS);

    LNV_CHECK_OK(lnv_node_set_bool(ui, radios[9], LNV_PROP_CHECKED, true));
    LNV_CHECK_OK(lnv_node_set_bool(ui, radios[89], LNV_PROP_CHECKED, true));
    checked_cnt = 0u;
    for (i = 0u; i < 100u; ++i) {
        if (lnv_node_get_bool(ui, radios[i], LNV_PROP_CHECKED)) checked_cnt++;
    }
    LNV_CHECK_EQ_U64(checked_cnt, 1u);
    LNV_CHECK(!lnv_node_get_bool(ui, radios[9], LNV_PROP_CHECKED));
    LNV_CHECK(lnv_node_get_bool(ui, radios[89], LNV_PROP_CHECKED));

    /* Focus #90 and press DOWN 10 times -> reaches and selects #100 (index 99). */
    LNV_CHECK_OK(lnv_node_focus(ui, radios[89], LNV_FOCUS_PROGRAM));
    t_ms = 32;
    for (i = 0u; i < 10u; ++i) {
        wc_press_key(ui, LNV_KEY_DOWN, t_ms * LNV_NS_PER_MS);
        t_ms += 16;
    }
    LNV_CHECK_EQ_U64(lnv_ui_focused(ui).id, radios[99].id);
    checked_cnt = 0u;
    for (i = 0u; i < 100u; ++i) {
        if (lnv_node_get_bool(ui, radios[i], LNV_PROP_CHECKED)) checked_cnt++;
    }
    LNV_CHECK_EQ_U64(checked_cnt, 1u);
    LNV_CHECK(lnv_node_get_bool(ui, radios[99], LNV_PROP_CHECKED));

    /* 2. CheckBox, RadioButton, Switch, Tooltip text hover + foreground transition: ZERO allocs & ZERO frees! */
    lnv_node_destroy(ui, col);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COLUMN, &col) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_CHECK_BOX, &cb) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_RADIO_BUTTON, &rb) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_SWITCH, &sw) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TOOLTIP, &tt) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_string(ui, cb, LNV_PROP_TEXT, "Check label"));
    LNV_CHECK_OK(lnv_node_set_string(ui, rb, LNV_PROP_TEXT, "Radio label"));
    LNV_CHECK_OK(lnv_node_set_string(ui, sw, LNV_PROP_TEXT, "Switch label"));
    LNV_CHECK_OK(lnv_node_set_string(ui, tt, LNV_PROP_TEXT, "Tooltip label"));
    LNV_CHECK_OK(lnv_node_append(ui, root, col));
    LNV_CHECK_OK(lnv_node_append(ui, col, cb));
    LNV_CHECK_OK(lnv_node_append(ui, col, rb));
    LNV_CHECK_OK(lnv_node_append(ui, col, sw));
    LNV_CHECK_OK(lnv_node_append(ui, col, tt));

    {
        LnvStyleSetter s_fg[1];
        LnvStyleRule rule;
        LnvThemeDesc td;
        memset(s_fg, 0, sizeof(s_fg));
        memset(&rule, 0, sizeof(rule));
        memset(&td, 0, sizeof(td));
        s_fg[0].property = "foreground";
        s_fg[0].value.type = LNV_VALUE_COLOR;
        s_fg[0].value.u.color = lnv_color8(37u, 99u, 235u, 255u);
        s_fg[0].transition_ns = 80LL * LNV_NS_PER_MS;
        s_fg[0].transition_easing = lnv_easing_preset(LNV_EASE_STANDARD);
        rule.widget = "Control";
        rule.states = LNV_STATE_HOVER;
        rule.setters = s_fg;
        rule.setter_count = 1u;
        td.size = (uint32_t)sizeof(td);
        td.rules = &rule;
        td.rule_count = 1u;
        LNV_REQUIRE(lnv_theme_create(ctx, &td, &hover_theme) == LNV_OK);
    }
    LNV_CHECK_OK(lnv_ui_set_theme(ui, hover_theme));
    wc_step(ui, 400.0f, 300.0f, t_ms * LNV_NS_PER_MS);
    t_ms += 16;

    {
        LnvNode targets[4];
        LnvEvent ev;
        uint32_t pass, ti, s;
        uint64_t a0 = 0u, r0 = 0u, f0 = 0u;
        targets[0] = cb;
        targets[1] = rb;
        targets[2] = sw;
        targets[3] = tt;
        memset(&ev, 0, sizeof(ev));
        ev.type = LNV_EVENT_POINTER_MOVE;
        ev.u.pointer.pointer_id = 1u;
        /* Pass 0 warms hover style sets & animation slots; passes 1..2 verify 0 allocs / 0 frees! */
        for (pass = 0u; pass < 3u; ++pass) {
            if (pass == 1u) {
                a0 = stats.allocs;
                r0 = stats.reallocs;
                f0 = stats.frees;
            }
            for (ti = 0u; ti < 4u; ++ti) {
                LnvRect b = lnv_node_window_bounds(ui, targets[ti]);
                ev.u.pointer.x = b.x + b.w * 0.5f;
                ev.u.pointer.y = b.y + b.h * 0.5f;
                ev.timestamp_ns = t_ms * LNV_NS_PER_MS;
                LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
                for (s = 0u; s < 6u; ++s) {
                    wc_step(ui, 400.0f, 300.0f, t_ms * LNV_NS_PER_MS);
                    t_ms += 16;
                }
            }
            ev.u.pointer.x = 395.0f;
            ev.u.pointer.y = 295.0f;
            ev.timestamp_ns = t_ms * LNV_NS_PER_MS;
            LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
            for (s = 0u; s < 6u; ++s) {
                wc_step(ui, 400.0f, 300.0f, t_ms * LNV_NS_PER_MS);
                t_ms += 16;
            }
        }
        LNV_CHECK_EQ_U64(stats.allocs - a0, 0u);
        LNV_CHECK_EQ_U64(stats.reallocs - r0, 0u);
        LNV_CHECK_EQ_U64(stats.frees - f0, 0u);
    }

    lnv_theme_release(hover_theme);
    lnv_ui_destroy(ui);
    lnv_font_collection_release(fc);
    free(ttf);
    lnv_text_engine_destroy(te);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

LNV_TEST_SUITE(ui_widgets_controls) = {
    {"ui.widgets.controls.checkbox_tristate_and_semantics", test_checkbox_tristate_and_semantics},
    {"ui.widgets.controls.radiobutton_groups_and_keyboard", test_radiobutton_groups_and_keyboard},
    {"ui.widgets.controls.switch_and_progressbar_and_idle", test_switch_and_progressbar_and_idle},
    {"ui.widgets.controls.moving_ask_for_every_frame", test_moving_widgets_ask_for_every_frame},
    {"ui.widgets.controls.slider_drag_keys_step_rtl_and_zero_alloc", test_slider_drag_keys_step_rtl_and_zero_alloc},
    {"ui.widgets.controls.slider_second_finger_commits", test_slider_second_finger_commits},
    {"ui.widgets.controls.tooltip_widget_and_hover_popup", test_tooltip_widget_and_hover_popup},
    {"ui.widgets.controls.radiobutton_large_group_and_text_hover_zero_alloc", test_radiobutton_large_group_and_text_hover_zero_alloc},
};
LNV_TEST_SUITE_COUNT(ui_widgets_controls);
