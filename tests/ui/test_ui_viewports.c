/*
 * Lunivect UI — Multi-Viewport Core Foundation tests (T5-UI-07 Step 3 Part 1, RFC-0023 §2.7.1).
 * Covers secondary viewport lifecycle, hard cap, node-destroy cleanup, mixed-DPI layout & exclusion,
 * viewport-local input routing, focus/Tab scoping, host failure rollback, re-entrancy, IME routing
 * (including 64-byte legacy host backward compatibility), and viewport-aware semantics / V2 observer.
 * SPDX-License-Identifier: MIT
 */
#include "lnv_test.h"
#include "lunivect/ui.h"
#include "ui_internal.h"

#include <math.h>
#include <string.h>

typedef struct VpHostState_ {
    uint32_t create_calls;
    uint32_t destroy_calls;
    uint64_t next_win_id;
    uint64_t last_created_win_id;
    uint64_t last_destroyed_win_id;
    LnvViewportId last_created_vp;
    LnvResult create_result;
    /* Re-entrant test hook: if non-zero, destroy this node inside create_floating_window. */
    LnvUi *reentrant_ui;
    LnvNode reentrant_destroy_node;
    /* IME tracking */
    uint32_t ime_legacy_calls;
    bool ime_legacy_last_enabled;
    LnvRect ime_legacy_last_caret;
    uint32_t ime_vp_calls;
    LnvViewportId ime_vp_last_vp;
    bool ime_vp_last_enabled;
    LnvRect ime_vp_last_caret;
} VpHostState_;

static LnvResult vp_host_create_floating_(void *user, const char *title_utf8, LnvRect placement_hint_dip,
                                          LnvViewportId viewport, uint64_t *out_host_win_id)
{
    VpHostState_ *hs = (VpHostState_ *)user;
    (void)title_utf8;
    (void)placement_hint_dip;
    hs->create_calls++;
    hs->last_created_vp = viewport;
    if (hs->create_result != LNV_OK) {
        return hs->create_result;
    }
    hs->last_created_win_id = ++hs->next_win_id;
    *out_host_win_id = hs->last_created_win_id;
    if (hs->reentrant_ui != NULL && hs->reentrant_destroy_node.id != 0u) {
        LnvNode target = hs->reentrant_destroy_node;
        hs->reentrant_destroy_node.id = 0u;
        lnv_node_destroy(hs->reentrant_ui, target);
    }
    return LNV_OK;
}

static void vp_host_destroy_floating_(void *user, uint64_t host_win_id)
{
    VpHostState_ *hs = (VpHostState_ *)user;
    hs->destroy_calls++;
    hs->last_destroyed_win_id = host_win_id;
}

static LnvResult vp_host_set_text_input_(void *user, bool enabled, LnvRect caret)
{
    VpHostState_ *hs = (VpHostState_ *)user;
    hs->ime_legacy_calls++;
    hs->ime_legacy_last_enabled = enabled;
    hs->ime_legacy_last_caret = caret;
    return LNV_OK;
}

static LnvResult vp_host_set_text_input_vp_(void *user, LnvViewportId viewport, bool enabled, LnvRect caret)
{
    VpHostState_ *hs = (VpHostState_ *)user;
    hs->ime_vp_calls++;
    hs->ime_vp_last_vp = viewport;
    hs->ime_vp_last_enabled = enabled;
    hs->ime_vp_last_caret = caret;
    return LNV_OK;
}

static LnvUiHostServices vp_make_host_(VpHostState_ *hs)
{
    LnvUiHostServices h;
    memset(&h, 0, sizeof(h));
    h.size = (uint32_t)sizeof(LnvUiHostServices);
    h.user = hs;
    h.set_text_input = vp_host_set_text_input_;
    h.create_floating_window = vp_host_create_floating_;
    h.destroy_floating_window = vp_host_destroy_floating_;
    h.set_text_input_viewport = vp_host_set_text_input_vp_;
    return h;
}

static void vp_step_frame_(LnvUi *ui, float w, float h, float scale, int64_t time_ns)
{
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    fi.width = w;
    fi.height = h;
    fi.content_scale = scale;
    fi.time_ns = time_ns;
    LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(ui));
}

/* ==== 1. Lifecycle, 32-Viewport Hard Cap & Automatic Node-Destroy Teardown =================== */

static void test_vp_lifecycle_cap_and_node_destroy(void)
{
    LnvTrackingAllocator tracker;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvUiDesc ud = lnv_ui_desc_default();
    VpHostState_ hs;
    LnvUiHostServices host;
    LnvUi *ui = NULL;
    LnvNode panels[LNV_UI_MAX_VIEWPORTS + 2u];
    LnvViewportId vps[LNV_UI_MAX_VIEWPORTS];
    LnvViewportId vp_extra = LNV_VIEWPORT_MAIN;
    LnvUiViewportMetrics m = lnv_ui_viewport_metrics_default();
    LnvNode container = {0u}, nested_child = {0u};
    uint32_t i;

    memset(&hs, 0, sizeof(hs));
    hs.create_result = LNV_OK;
    host = vp_make_host_(&hs);

    LNV_REQUIRE(lnv_tracking_allocator_init(&tracker, NULL) == LNV_OK);
    cd.allocator = &tracker.iface;
    cd.flags |= LNV_CONTEXT_CHECK_THREAD;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);

    ud.host = &host;
    LNV_REQUIRE(lnv_ui_create(ctx, &ud, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, (LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED | LNV_WIDGETS_PRO)) == LNV_OK);

    LNV_CHECK_EQ_U64(lnv_ui_active_viewport(ui), LNV_VIEWPORT_MAIN);
    /* Reject invalid root (ui->root), invalid metrics, and destroying LNV_VIEWPORT_MAIN. */
    LNV_CHECK_EQ_INT(lnv_ui_viewport_create_(ui, lnv_ui_root(ui), "bad", lnv_rect(0, 0, 100, 100), NULL, &vp_extra),
                     LNV_ERR_PRECONDITION);
    LNV_CHECK_EQ_INT(lnv_ui_viewport_destroy_(ui, LNV_VIEWPORT_MAIN, true), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_ui_viewport_destroy_(ui, 999ull, true), LNV_ERR_NOT_FOUND);
    LNV_CHECK_EQ_INT(lnv_ui_set_active_viewport(ui, 999ull), LNV_ERR_NOT_FOUND);
    {
        LnvUiViewportMetrics bad = lnv_ui_viewport_metrics_default();
        bad.content_scale = 0.0f;
        LNV_CHECK_EQ_INT(lnv_ui_set_viewport_metrics(ui, LNV_VIEWPORT_MAIN, &bad), LNV_ERR_INVALID_ARGUMENT);
        bad.content_scale = NAN;
        LNV_CHECK_EQ_INT(lnv_ui_set_viewport_metrics(ui, LNV_VIEWPORT_MAIN, &bad), LNV_ERR_INVALID_ARGUMENT);
    }

    /* Fill all 32 secondary viewport slots; verify monotonic IDs and hard cap rejection on #33. */
    m.width = 200.0f;
    m.height = 150.0f;
    m.content_scale = 1.5f;
    for (i = 0u; i < LNV_UI_MAX_VIEWPORTS + 2u; ++i) {
        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PANEL, &panels[i]) == LNV_OK);
        LNV_REQUIRE(lnv_node_append(ui, lnv_ui_root(ui), panels[i]) == LNV_OK);
    }
    for (i = 0u; i < LNV_UI_MAX_VIEWPORTS; ++i) {
        LNV_CHECK_OK(lnv_ui_viewport_create_(ui, panels[i], "Float", lnv_rect(10.0f, 10.0f, 200.0f, 150.0f), &m,
                                             &vps[i]));
        LNV_CHECK(vps[i] != LNV_VIEWPORT_MAIN);
        if (i > 0u) LNV_CHECK(vps[i] > vps[i - 1u]);
    }
    LNV_CHECK_EQ_U64(hs.create_calls, LNV_UI_MAX_VIEWPORTS);
    LNV_CHECK_EQ_INT(lnv_ui_viewport_create_(ui, panels[LNV_UI_MAX_VIEWPORTS], "Over",
                                             lnv_rect(0, 0, 100, 100), &m, &vp_extra),
                     LNV_ERR_LIMIT_EXCEEDED);
    LNV_CHECK_EQ_U64(hs.create_calls, LNV_UI_MAX_VIEWPORTS); /* rejected before invoking host */

    /* Active viewport root cannot be reparented or double-registered. */
    LNV_CHECK_EQ_INT(lnv_node_append(ui, panels[LNV_UI_MAX_VIEWPORTS + 1u], panels[0]), LNV_ERR_PRECONDITION);
    LNV_CHECK_EQ_INT(lnv_ui_viewport_create_(ui, panels[0], "Dup", lnv_rect(0, 0, 100, 100), &m, &vp_extra),
                     LNV_ERR_PRECONDITION);

    /* Destroying viewport root via lnv_node_destroy automatically unregisters viewport & notifies host. */
    LNV_CHECK_OK(lnv_ui_set_active_viewport(ui, vps[0]));
    LNV_CHECK_EQ_U64(lnv_ui_active_viewport(ui), vps[0]);
    lnv_node_destroy(ui, panels[0]);
    LNV_CHECK_EQ_U64(hs.destroy_calls, 1u);
    LNV_CHECK_EQ_U64(lnv_ui_active_viewport(ui), LNV_VIEWPORT_MAIN);
    LNV_CHECK_EQ_INT(lnv_ui_set_viewport_metrics(ui, vps[0], &m), LNV_ERR_NOT_FOUND);

    /* Free one more slot and test nested viewport rejection + ancestor-destroy cleanup. */
    LNV_CHECK_OK(lnv_ui_viewport_destroy_(ui, vps[1], true));
    LNV_CHECK_EQ_U64(hs.destroy_calls, 2u);

    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COLUMN, &container) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PANEL, &nested_child) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, lnv_ui_root(ui), container) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, container, nested_child) == LNV_OK);
    LNV_CHECK_OK(lnv_ui_viewport_create_(ui, nested_child, "ChildVP", lnv_rect(0, 0, 120, 80), &m, &vp_extra));
    /* Ancestor `container` cannot also become a secondary viewport root while descendant is one. */
    {
        LnvViewportId dummy = LNV_VIEWPORT_MAIN;
        LNV_CHECK_EQ_INT(lnv_ui_viewport_create_(ui, container, "AncVP", lnv_rect(0, 0, 120, 80), &m, &dummy),
                         LNV_ERR_PRECONDITION);
    }
    /* Destroying ancestor `container` automatically tears down `vp_extra` and notifies host. */
    {
        uint32_t before_d = hs.destroy_calls;
        lnv_node_destroy(ui, container);
        LNV_CHECK_EQ_U64(hs.destroy_calls, before_d + 1u);
        LNV_CHECK_EQ_INT(lnv_ui_set_viewport_metrics(ui, vp_extra, &m), LNV_ERR_NOT_FOUND);
    }

    /* Destroying UI tears down all remaining 30 viewports cleanly with 0 leaks. */
    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(hs.destroy_calls, hs.create_calls);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
    {
        LnvAllocStats stats;
        lnv_tracking_allocator_stats(&tracker, &stats);
        LNV_CHECK_EQ_U64(stats.live_count, 0u);
    }
    lnv_tracking_allocator_destroy(&tracker);
}

/* ==== 2. Mixed-DPI Independent Layout (1.0x / 1.5x / 2.0x) & Main Viewport Exclusion ========= */

static void test_vp_mixed_dpi_layout_and_exclusion(void)
{
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvNode main_col = {0u}, main_box = {0u}, offset_holder = {0u};
    LnvNode vp1_root = {0u}, vp1_px_box = {0u}, vp2_root = {0u}, vp2_px_box = {0u};
    LnvViewportId vp1 = LNV_VIEWPORT_MAIN, vp2 = LNV_VIEWPORT_MAIN;
    LnvUiViewportMetrics m1 = lnv_ui_viewport_metrics_default();
    LnvUiViewportMetrics m2 = lnv_ui_viewport_metrics_default();
    LnvRect r_main, r_vp1, r_vp2;

    cd.flags |= LNV_CONTEXT_CHECK_THREAD;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, (LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED | LNV_WIDGETS_PRO)) == LNV_OK);

    /* Main viewport has a Column with a 30px box + an offset holder containing vp1_root.
       vp1_root is attached inside main's tree (so it inherits theme/bindings) yet excluded from main layout! */
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COLUMN, &main_col) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PANEL, &main_box) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_ABSOLUTE, &offset_holder) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COLUMN, &vp1_root) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PANEL, &vp1_px_box) == LNV_OK);
    /* vp2_root is detached from ui->root (also supported!). */
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COLUMN, &vp2_root) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PANEL, &vp2_px_box) == LNV_OK);

    LNV_CHECK_OK(lnv_node_set_length(ui, main_box, LNV_PROP_WIDTH, lnv_length(30.0f, LNV_UNIT_PX)));
    LNV_CHECK_OK(lnv_node_set_length(ui, main_box, LNV_PROP_HEIGHT, lnv_length(30.0f, LNV_UNIT_PX)));
    LNV_CHECK_OK(lnv_node_set_length(ui, vp1_px_box, LNV_PROP_WIDTH, lnv_length(30.0f, LNV_UNIT_PX)));
    LNV_CHECK_OK(lnv_node_set_length(ui, vp1_px_box, LNV_PROP_HEIGHT, lnv_length(30.0f, LNV_UNIT_PX)));
    LNV_CHECK_OK(lnv_node_set_length(ui, vp2_px_box, LNV_PROP_WIDTH, lnv_length(30.0f, LNV_UNIT_PX)));
    LNV_CHECK_OK(lnv_node_set_length(ui, vp2_px_box, LNV_PROP_HEIGHT, lnv_length(30.0f, LNV_UNIT_PX)));

    LNV_CHECK_OK(lnv_node_set_length(ui, offset_holder, LNV_PROP_WIDTH, lnv_length_dp(300.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, offset_holder, LNV_PROP_HEIGHT, lnv_length_dp(200.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, vp1_root, LNV_PROP_ABSOLUTE_LEFT, lnv_length_dp(120.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, vp1_root, LNV_PROP_ABSOLUTE_TOP, lnv_length_dp(80.0f)));

    LNV_REQUIRE(lnv_node_append(ui, lnv_ui_root(ui), main_col) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, main_col, main_box) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, main_col, offset_holder) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, offset_holder, vp1_root) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, vp1_root, vp1_px_box) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, vp2_root, vp2_px_box) == LNV_OK);

    /* Register vp1 at 1.5x (240x160 DIP) and vp2 at 2.0x (200x120 DIP); main is 1.0x (400x300 DIP). */
    m1.width = 240.0f;
    m1.height = 160.0f;
    m1.content_scale = 1.5f;
    m2.width = 200.0f;
    m2.height = 120.0f;
    m2.content_scale = 2.0f;
    LNV_CHECK_OK(lnv_ui_viewport_create_(ui, vp1_root, "VP1", lnv_rect(0, 0, 240, 160), &m1, &vp1));
    LNV_CHECK_OK(lnv_ui_viewport_create_(ui, vp2_root, "VP2", lnv_rect(0, 0, 200, 120), &m2, &vp2));

    vp_step_frame_(ui, 400.0f, 300.0f, 1.0f, 16 * LNV_NS_PER_MS);

    /* 30px resolves to 30.0dp @ 1.0x, 20.0dp @ 1.5x, 15.0dp @ 2.0x simultaneously in the same LnvUi! */
    r_main = lnv_node_window_bounds(ui, main_box);
    r_vp1 = lnv_node_window_bounds(ui, vp1_px_box);
    r_vp2 = lnv_node_window_bounds(ui, vp2_px_box);
    LNV_CHECK_NEAR(r_main.w, 30.0f, 1e-3f);
    LNV_CHECK_NEAR(r_vp1.w, 20.0f, 1e-3f);
    LNV_CHECK_NEAR(r_vp2.w, 15.0f, 1e-3f);

    /* Viewport-local window bounds must start at (0,0) for vp1 despite offset_holder being at (0,30) + (120,80). */
    LNV_CHECK_NEAR(r_vp1.x, 0.0f, 1e-3f);
    LNV_CHECK_NEAR(r_vp1.y, 0.0f, 1e-3f);
    LNV_CHECK_NEAR(lnv_node_bounds(ui, vp1_root).w, 240.0f, 1e-3f);
    LNV_CHECK_NEAR(lnv_node_bounds(ui, vp1_root).h, 160.0f, 1e-3f);

    /* Dynamically move vp1 onto a 2.0x monitor via lnv_ui_set_viewport_metrics: only vp1 re-snaps to 15dp! */
    m1.content_scale = 2.0f;
    m1.width = 180.0f;
    LNV_CHECK_OK(lnv_ui_set_viewport_metrics(ui, vp1, &m1));
    vp_step_frame_(ui, 400.0f, 300.0f, 1.0f, 32 * LNV_NS_PER_MS);

    LNV_CHECK_NEAR(lnv_node_window_bounds(ui, main_box).w, 30.0f, 1e-3f);
    LNV_CHECK_NEAR(lnv_node_window_bounds(ui, vp1_px_box).w, 15.0f, 1e-3f);
    LNV_CHECK_NEAR(lnv_node_bounds(ui, vp1_root).w, 180.0f, 1e-3f);

    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

/* ==== 3. Input Routing, Cross-Viewport Focus Transfer & Tab Scoping ========================== */

typedef struct VpEvtCounts_ {
    uint32_t clicks;
    uint32_t key_downs;
    uint32_t focus_gained;
    uint32_t focus_lost;
} VpEvtCounts_;

static void vp_on_click_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    (void)ui;
    (void)ev;
    ((VpEvtCounts_ *)user)->clicks++;
}

static void vp_on_key_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    (void)ui;
    (void)ev;
    ((VpEvtCounts_ *)user)->key_downs++;
}

static void vp_on_focus_gained_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    (void)ui;
    (void)ev;
    ((VpEvtCounts_ *)user)->focus_gained++;
}

static void vp_on_focus_lost_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    (void)ui;
    (void)ev;
    ((VpEvtCounts_ *)user)->focus_lost++;
}

static void test_vp_input_routing_focus_and_tab_scoping(void)
{
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvNode main_col = {0u}, main_btn1 = {0u}, main_btn2 = {0u};
    LnvNode sec_col = {0u}, sec_btn1 = {0u}, sec_btn2 = {0u};
    LnvViewportId vp2 = LNV_VIEWPORT_MAIN;
    LnvUiViewportMetrics m2 = lnv_ui_viewport_metrics_default();
    VpEvtCounts_ c_main1, c_sec1;
    LnvEvent ev;

    memset(&c_main1, 0, sizeof(c_main1));
    memset(&c_sec1, 0, sizeof(c_sec1));

    cd.flags |= LNV_CONTEXT_CHECK_THREAD;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, (LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED | LNV_WIDGETS_PRO)) == LNV_OK);

    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COLUMN, &main_col) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_BUTTON, &main_btn1) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_BUTTON, &main_btn2) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COLUMN, &sec_col) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_BUTTON, &sec_btn1) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_BUTTON, &sec_btn2) == LNV_OK);

    LNV_CHECK_OK(lnv_node_set_length(ui, main_btn1, LNV_PROP_WIDTH, lnv_length_dp(100.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, main_btn1, LNV_PROP_HEIGHT, lnv_length_dp(32.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, main_btn2, LNV_PROP_WIDTH, lnv_length_dp(100.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, main_btn2, LNV_PROP_HEIGHT, lnv_length_dp(32.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, sec_btn1, LNV_PROP_WIDTH, lnv_length_dp(100.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, sec_btn1, LNV_PROP_HEIGHT, lnv_length_dp(32.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, sec_btn2, LNV_PROP_WIDTH, lnv_length_dp(100.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, sec_btn2, LNV_PROP_HEIGHT, lnv_length_dp(32.0f)));

    LNV_REQUIRE(lnv_node_append(ui, lnv_ui_root(ui), main_col) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, main_col, main_btn1) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, main_col, main_btn2) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, main_col, sec_col) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, sec_col, sec_btn1) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, sec_col, sec_btn2) == LNV_OK);

    LNV_CHECK_OK(lnv_node_on(ui, main_btn1, LNV_UI_EVENT_CLICK, 0u, vp_on_click_, &c_main1, NULL));
    LNV_CHECK_OK(lnv_node_on(ui, main_btn1, LNV_UI_EVENT_KEY_DOWN, 0u, vp_on_key_, &c_main1, NULL));
    LNV_CHECK_OK(lnv_node_on(ui, main_btn1, LNV_UI_EVENT_FOCUS_GAINED, 0u, vp_on_focus_gained_, &c_main1, NULL));
    LNV_CHECK_OK(lnv_node_on(ui, main_btn1, LNV_UI_EVENT_FOCUS_LOST, 0u, vp_on_focus_lost_, &c_main1, NULL));
    LNV_CHECK_OK(lnv_node_on(ui, sec_btn1, LNV_UI_EVENT_CLICK, 0u, vp_on_click_, &c_sec1, NULL));
    LNV_CHECK_OK(lnv_node_on(ui, sec_btn1, LNV_UI_EVENT_KEY_DOWN, 0u, vp_on_key_, &c_sec1, NULL));
    LNV_CHECK_OK(lnv_node_on(ui, sec_btn1, LNV_UI_EVENT_FOCUS_GAINED, 0u, vp_on_focus_gained_, &c_sec1, NULL));
    LNV_CHECK_OK(lnv_node_on(ui, sec_btn1, LNV_UI_EVENT_FOCUS_LOST, 0u, vp_on_focus_lost_, &c_sec1, NULL));

    m2.width = 200.0f;
    m2.height = 120.0f;
    m2.content_scale = 1.5f;
    LNV_CHECK_OK(lnv_ui_viewport_create_(ui, sec_col, "Sec", lnv_rect(0, 0, 200, 120), &m2, &vp2));
    vp_step_frame_(ui, 300.0f, 200.0f, 1.0f, 16 * LNV_NS_PER_MS);

    /* Reject event targeting unknown viewport. */
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_POINTER_MOVE;
    LNV_CHECK_EQ_INT(lnv_ui_push_event_viewport(ui, 12345ull, &ev), LNV_ERR_NOT_FOUND);

    /* Click (20, 16) in vp2 hits sec_btn1 ONLY (not main_btn1, which is ALSO at (20, 16) in LNV_VIEWPORT_MAIN). */
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_POINTER_DOWN;
    ev.u.pointer.x = 20.0f;
    ev.u.pointer.y = 16.0f;
    ev.u.pointer.button = LNV_BUTTON_LEFT;
    LNV_CHECK_OK(lnv_ui_push_event_viewport(ui, vp2, &ev));
    ev.type = LNV_EVENT_POINTER_UP;
    LNV_CHECK_OK(lnv_ui_push_event_viewport(ui, vp2, &ev));
    vp_step_frame_(ui, 300.0f, 200.0f, 1.0f, 32 * LNV_NS_PER_MS);

    LNV_CHECK_EQ_U64(c_sec1.clicks, 1u);
    LNV_CHECK_EQ_U64(c_main1.clicks, 0u);
    LNV_CHECK_EQ_U64(lnv_ui_focused(ui).id, sec_btn1.id);
    LNV_CHECK_EQ_U64(lnv_ui_active_viewport(ui), vp2);

    /* KEY_DOWN pushed via LNV_VIEWPORT_MAIN still routes to current focused_node (sec_btn1) per RFC §2.7.1 #3. */
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_KEY_DOWN;
    ev.u.key.key = (LnvKey)'A';
    LNV_CHECK_OK(lnv_ui_push_event_viewport(ui, LNV_VIEWPORT_MAIN, &ev));
    vp_step_frame_(ui, 300.0f, 200.0f, 1.0f, 48 * LNV_NS_PER_MS);
    LNV_CHECK_EQ_U64(c_sec1.key_downs, 1u);
    LNV_CHECK_EQ_U64(c_main1.key_downs, 0u);

    /* Tab inside vp2 cycles strictly between sec_btn1 <-> sec_btn2 (never escapes into main_btn1/2). */
    LNV_CHECK(lnv_ui_move_focus(ui, LNV_FOCUS_NEXT));
    LNV_CHECK_EQ_U64(lnv_ui_focused(ui).id, sec_btn2.id);
    LNV_CHECK(lnv_ui_move_focus(ui, LNV_FOCUS_NEXT));
    LNV_CHECK_EQ_U64(lnv_ui_focused(ui).id, sec_btn1.id);

    /* WINDOW_FOCUS_GAINED on LNV_VIEWPORT_MAIN triggers FOCUS_LOST on sec_btn1 and focuses main_btn1. */
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_WINDOW_FOCUS_GAINED;
    LNV_CHECK_OK(lnv_ui_push_event_viewport(ui, LNV_VIEWPORT_MAIN, &ev));
    vp_step_frame_(ui, 300.0f, 200.0f, 1.0f, 64 * LNV_NS_PER_MS);
    LNV_CHECK_EQ_U64(lnv_ui_active_viewport(ui), LNV_VIEWPORT_MAIN);
    LNV_CHECK_EQ_U64(lnv_ui_focused(ui).id, main_btn1.id);
    LNV_CHECK_EQ_U64(c_sec1.focus_lost, 2u); /* 1 from Tab -> sec_btn2, 1 from WINDOW_FOCUS_GAINED on MAIN */
    LNV_CHECK_EQ_U64(c_main1.focus_gained, 1u);

    /* Move focus to main_btn2, switch to vp2 (restores cached sec_btn1!), then back to MAIN (restores main_btn2!). */
    LNV_CHECK(lnv_ui_move_focus(ui, LNV_FOCUS_NEXT));
    LNV_CHECK_EQ_U64(lnv_ui_focused(ui).id, main_btn2.id);
    LNV_CHECK(lnv_ui_move_focus(ui, LNV_FOCUS_NEXT));
    LNV_CHECK_EQ_U64(lnv_ui_focused(ui).id, main_btn1.id); /* proves sec_btn1/2 are excluded from MAIN Tab cycle */
    LNV_CHECK(lnv_ui_move_focus(ui, LNV_FOCUS_NEXT));
    LNV_CHECK_EQ_U64(lnv_ui_focused(ui).id, main_btn2.id);

    LNV_CHECK_OK(lnv_ui_set_active_viewport(ui, vp2));
    LNV_CHECK_EQ_U64(lnv_ui_focused(ui).id, sec_btn1.id);
    LNV_CHECK_OK(lnv_ui_set_active_viewport(ui, LNV_VIEWPORT_MAIN));
    LNV_CHECK_EQ_U64(lnv_ui_focused(ui).id, main_btn2.id);

    /* Queued event for a viewport destroyed before lnv_ui_update is safely dropped. */
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_POINTER_DOWN;
    ev.u.pointer.x = 20.0f;
    ev.u.pointer.y = 16.0f;
    ev.u.pointer.button = LNV_BUTTON_LEFT;
    LNV_CHECK_OK(lnv_ui_push_event_viewport(ui, vp2, &ev));
    LNV_CHECK_OK(lnv_ui_viewport_destroy_(ui, vp2, false));
    vp_step_frame_(ui, 300.0f, 200.0f, 1.0f, 80 * LNV_NS_PER_MS);
    LNV_CHECK_EQ_U64(c_sec1.clicks, 1u);

    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

/* ==== 4. Host Failure Rollback & Re-Entrant Callback Safety (ASan-Verified) ================== */

typedef struct VpReentrantFocusCtx_ {
    LnvUi *ui;
    LnvNode target_vp_root;
    bool fired;
} VpReentrantFocusCtx_;

static void vp_on_focus_lost_destroy_target_vp_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    VpReentrantFocusCtx_ *rc = (VpReentrantFocusCtx_ *)user;
    (void)ev;
    rc->fired = true;
    if (rc->target_vp_root.id != 0u) {
        LnvNode doomed = rc->target_vp_root;
        rc->target_vp_root.id = 0u;
        lnv_node_destroy(ui, doomed);
    }
}

static void test_vp_host_failure_rollback_and_reentrancy(void)
{
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvUiDesc ud = lnv_ui_desc_default();
    VpHostState_ hs;
    LnvUiHostServices host;
    LnvUi *ui = NULL;
    LnvNode main_btn = {0u}, p1 = {0u}, p2 = {0u}, p3 = {0u}, p3_btn = {0u};
    LnvViewportId vp = LNV_VIEWPORT_MAIN;
    LnvUiViewportMetrics m = lnv_ui_viewport_metrics_default();
    VpReentrantFocusCtx_ rctx;

    memset(&hs, 0, sizeof(hs));
    host = vp_make_host_(&hs);

    cd.flags |= LNV_CONTEXT_CHECK_THREAD;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    ud.host = &host;
    LNV_REQUIRE(lnv_ui_create(ctx, &ud, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, (LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED | LNV_WIDGETS_PRO)) == LNV_OK);

    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_BUTTON, &main_btn) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PANEL, &p1) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PANEL, &p2) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COLUMN, &p3) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_BUTTON, &p3_btn) == LNV_OK);

    LNV_REQUIRE(lnv_node_append(ui, lnv_ui_root(ui), main_btn) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, lnv_ui_root(ui), p1) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, lnv_ui_root(ui), p2) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, lnv_ui_root(ui), p3) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, p3, p3_btn) == LNV_OK);

    m.width = 160.0f;
    m.height = 100.0f;
    m.content_scale = 1.0f;

    /* 4a. Host create_floating_window failure rolls back cleanly without marking VIEWPORT_ROOT. */
    hs.create_result = LNV_ERR_UNSUPPORTED;
    LNV_CHECK_EQ_INT(lnv_ui_viewport_create_(ui, p1, "Fail", lnv_rect(0, 0, 160, 100), &m, &vp), LNV_ERR_UNSUPPORTED);
    LNV_CHECK_EQ_U64(vp, LNV_VIEWPORT_MAIN);
    LNV_CHECK_EQ_U64(lnv_ui_node_viewport_(ui, p1), LNV_VIEWPORT_MAIN);
    LNV_CHECK_EQ_U64(hs.destroy_calls, 0u);

    /* 4b. Re-entrant host callback destroys root_node during create_floating_window -> rolls back & destroys host win. */
    hs.create_result = LNV_OK;
    hs.reentrant_ui = ui;
    hs.reentrant_destroy_node = p2;
    LNV_CHECK_EQ_INT(lnv_ui_viewport_create_(ui, p2, "Doomed", lnv_rect(0, 0, 160, 100), &m, &vp),
                     LNV_ERR_STALE_HANDLE);
    LNV_CHECK_EQ_U64(vp, LNV_VIEWPORT_MAIN);
    LNV_CHECK_EQ_U64(hs.destroy_calls, 1u);
    LNV_CHECK_EQ_U64(hs.last_destroyed_win_id, hs.last_created_win_id);
    LNV_CHECK(!lnv_node_is_valid(ui, p2));

    /* 4c. Re-entrant FOCUS_LOST callback destroys target viewport during lnv_ui_set_active_viewport. */
    hs.reentrant_ui = NULL;
    LNV_CHECK_OK(lnv_ui_viewport_create_(ui, p3, "VP3", lnv_rect(0, 0, 160, 100), &m, &vp));
    vp_step_frame_(ui, 300.0f, 200.0f, 1.0f, 16 * LNV_NS_PER_MS);

    LNV_CHECK_OK(lnv_node_focus(ui, main_btn, LNV_FOCUS_PROGRAM));
    rctx.ui = ui;
    rctx.target_vp_root = p3;
    rctx.fired = false;
    LNV_CHECK_OK(lnv_node_on(ui, main_btn, LNV_UI_EVENT_FOCUS_LOST, 0u, vp_on_focus_lost_destroy_target_vp_, &rctx,
                             NULL));

    LNV_CHECK_OK(lnv_ui_set_active_viewport(ui, vp));
    LNV_CHECK(rctx.fired);
    LNV_CHECK(!lnv_node_is_valid(ui, p3));
    LNV_CHECK_EQ_U64(lnv_ui_active_viewport(ui), LNV_VIEWPORT_MAIN);
    LNV_CHECK_EQ_U64(lnv_ui_focused(ui).id, 0u);
    LNV_CHECK_EQ_U64(hs.destroy_calls, 2u);

    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

/* ==== 5. IME Viewport Routing & Legacy 64-Byte Host Backward Compatibility =================== */

static void test_vp_ime_routing_and_legacy_host_compat(void)
{
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;

    cd.flags |= LNV_CONTEXT_CHECK_THREAD;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);

    /* 5a. Modern host with set_text_input_viewport. */
    {
        VpHostState_ hs;
        LnvUiHostServices host;
        LnvUiDesc ud = lnv_ui_desc_default();
        LnvUi *ui = NULL;
        LnvNode sec_col = {0u}, tf_sec = {0u};
        LnvViewportId vp2 = LNV_VIEWPORT_MAIN;
        LnvUiViewportMetrics m2 = lnv_ui_viewport_metrics_default();

        memset(&hs, 0, sizeof(hs));
        hs.create_result = LNV_OK;
        host = vp_make_host_(&hs);
        ud.host = &host;
        LNV_REQUIRE(lnv_ui_create(ctx, &ud, &ui) == LNV_OK);
        LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, (LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED | LNV_WIDGETS_PRO)) == LNV_OK);

        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COLUMN, &sec_col) == LNV_OK);
        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TEXT_FIELD, &tf_sec) == LNV_OK);
        LNV_CHECK_OK(lnv_node_set_length(ui, tf_sec, LNV_PROP_WIDTH, lnv_length_dp(140.0f)));
        LNV_CHECK_OK(lnv_node_set_length(ui, tf_sec, LNV_PROP_HEIGHT, lnv_length_dp(28.0f)));
        LNV_REQUIRE(lnv_node_append(ui, sec_col, tf_sec) == LNV_OK);

        m2.width = 200.0f;
        m2.height = 100.0f;
        m2.content_scale = 1.5f;
        LNV_CHECK_OK(lnv_ui_viewport_create_(ui, sec_col, "IME", lnv_rect(0, 0, 200, 100), &m2, &vp2));
        vp_step_frame_(ui, 300.0f, 200.0f, 1.0f, 16 * LNV_NS_PER_MS);

        LNV_CHECK_OK(lnv_node_focus(ui, tf_sec, LNV_FOCUS_POINTER));
        LNV_CHECK(hs.ime_vp_calls > 0u);
        LNV_CHECK_EQ_U64(hs.ime_vp_last_vp, vp2);
        LNV_CHECK(hs.ime_vp_last_enabled);
        LNV_CHECK_EQ_U64(hs.ime_legacy_calls, 0u);

        /* Switching active viewport back to MAIN turns off IME on vp2. */
        LNV_CHECK_OK(lnv_ui_set_active_viewport(ui, LNV_VIEWPORT_MAIN));
        LNV_CHECK_EQ_U64(hs.ime_vp_last_vp, vp2);
        LNV_CHECK(!hs.ime_vp_last_enabled);

        lnv_ui_destroy(ui);
    }

    /* 5b. Legacy 64-byte host (no set_text_input_viewport): falls back ONLY for LNV_VIEWPORT_MAIN. */
    {
        VpHostState_ hs;
        LnvUiHostServices legacy_host;
        LnvUiDesc ud = lnv_ui_desc_default();
        LnvUi *ui = NULL;
        LnvNode tf_main = {0u}, sec_col = {0u}, tf_sec = {0u};
        LnvViewportId vp2 = LNV_VIEWPORT_MAIN;
        LnvUiViewportMetrics m2 = lnv_ui_viewport_metrics_default();

        memset(&hs, 0, sizeof(hs));
        memset(&legacy_host, 0, sizeof(legacy_host));
        legacy_host.size = (uint32_t)LNV_SIZE_THROUGH(LnvUiHostServices, request_frame);
        legacy_host.user = &hs;
        legacy_host.set_text_input = vp_host_set_text_input_;
        ud.host = &legacy_host;

        LNV_REQUIRE(lnv_ui_create(ctx, &ud, &ui) == LNV_OK);
        LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, (LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED | LNV_WIDGETS_PRO)) == LNV_OK);

        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TEXT_FIELD, &tf_main) == LNV_OK);
        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COLUMN, &sec_col) == LNV_OK);
        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TEXT_FIELD, &tf_sec) == LNV_OK);
        LNV_REQUIRE(lnv_node_append(ui, lnv_ui_root(ui), tf_main) == LNV_OK);
        LNV_REQUIRE(lnv_node_append(ui, sec_col, tf_sec) == LNV_OK);

        m2.width = 200.0f;
        m2.height = 100.0f;
        m2.content_scale = 1.0f;
        LNV_CHECK_OK(lnv_ui_viewport_create_(ui, sec_col, "Legacy", lnv_rect(0, 0, 200, 100), &m2, &vp2));
        vp_step_frame_(ui, 300.0f, 200.0f, 1.0f, 16 * LNV_NS_PER_MS);

        LNV_CHECK_OK(lnv_node_focus(ui, tf_main, LNV_FOCUS_POINTER));
        LNV_CHECK(hs.ime_legacy_calls > 0u);
        LNV_CHECK(hs.ime_legacy_last_enabled);

        {
            uint32_t before_legacy = hs.ime_legacy_calls;
            /* Moving focus to secondary viewport disables MAIN IME, and does NOT falsely enable MAIN IME for vp2. */
            LNV_CHECK_OK(lnv_node_focus(ui, tf_sec, LNV_FOCUS_POINTER));
            LNV_CHECK(hs.ime_legacy_calls >= before_legacy);
            LNV_CHECK(!hs.ime_legacy_last_enabled);
        }

        lnv_ui_destroy(ui);
    }

    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

/* ==== 6. Viewport-Isolated Semantics, LnvSemanticInfo::viewport & V2 Observer ================ */

typedef struct VpSemV2Log_ {
    uint32_t count;
    bool saw_focus_vp2;
    bool saw_name_vp2;
    bool saw_destroy_child_vp2;
    bool saw_destroy_root_vp2;
    LnvNode child_target;
    LnvNode root_target;
    LnvViewportId expected_vp2;
} VpSemV2Log_;

static void vp_sem_v2_obs_(LnvUi *ui, const LnvSemanticEventV2 *events, uint32_t count, void *user)
{
    VpSemV2Log_ *log = (VpSemV2Log_ *)user;
    uint32_t i;
    (void)ui;
    for (i = 0u; i < count; ++i) {
        LNV_CHECK_EQ_U64(events[i].size, sizeof(LnvSemanticEventV2));
        log->count++;
        if (events[i].base.kind == LNV_SEM_EVENT_FOCUS_CHANGED && events[i].viewport == log->expected_vp2) {
            log->saw_focus_vp2 = true;
        }
        if (events[i].base.kind == LNV_SEM_EVENT_NAME_CHANGED && events[i].base.id.node.id == log->child_target.id &&
            events[i].viewport == log->expected_vp2) {
            log->saw_name_vp2 = true;
        }
        if (events[i].base.kind == LNV_SEM_EVENT_NODE_DESTROYED &&
            events[i].base.id.node.id == log->child_target.id && events[i].viewport == log->expected_vp2) {
            log->saw_destroy_child_vp2 = true;
        }
        if (events[i].base.kind == LNV_SEM_EVENT_NODE_DESTROYED &&
            events[i].base.id.node.id == log->root_target.id && events[i].viewport == log->expected_vp2) {
            log->saw_destroy_root_vp2 = true;
        }
    }
}

static void test_vp_semantics_and_v2_observer(void)
{
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvNode main_btn = {0u}, sec_panel = {0u}, sec_btn = {0u};
    LnvViewportId vp2 = LNV_VIEWPORT_MAIN;
    LnvUiViewportMetrics m2 = lnv_ui_viewport_metrics_default();
    LnvSemanticId main_root_sem, vp2_root_sem, children[8];
    uint32_t child_cnt;
    LnvSemanticInfo info = lnv_semantic_info_init();
    VpSemV2Log_ log;

    cd.flags |= LNV_CONTEXT_CHECK_THREAD;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, (LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED | LNV_WIDGETS_PRO)) == LNV_OK);

    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_BUTTON, &main_btn) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PANEL, &sec_panel) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_BUTTON, &sec_btn) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_string(ui, main_btn, LNV_PROP_TEXT, "MainBtn"));
    LNV_CHECK_OK(lnv_node_set_string(ui, sec_panel, LNV_PROP_ACCESSIBLE_NAME, "FloatPanel"));
    LNV_CHECK_OK(lnv_node_set_string(ui, sec_btn, LNV_PROP_TEXT, "SecBtn"));

    LNV_REQUIRE(lnv_node_append(ui, lnv_ui_root(ui), main_btn) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, lnv_ui_root(ui), sec_panel) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, sec_panel, sec_btn) == LNV_OK);

    m2.width = 200.0f;
    m2.height = 120.0f;
    m2.content_scale = 1.0f;
    LNV_CHECK_OK(lnv_ui_viewport_create_(ui, sec_panel, "SemVP", lnv_rect(0, 0, 200, 120), &m2, &vp2));
    vp_step_frame_(ui, 300.0f, 200.0f, 1.0f, 16 * LNV_NS_PER_MS);

    main_root_sem = lnv_ui_semantic_root_for_viewport(ui, LNV_VIEWPORT_MAIN);
    vp2_root_sem = lnv_ui_semantic_root_for_viewport(ui, vp2);
    LNV_CHECK_EQ_U64(main_root_sem.node.id, lnv_ui_root(ui).id);
    LNV_CHECK_EQ_U64(vp2_root_sem.node.id, sec_panel.id);
    LNV_CHECK_EQ_U64(lnv_ui_semantic_root_for_viewport(ui, 777ull).node.id, 0u);

    /* Main viewport semantic tree excludes sec_panel / sec_btn; vp2 root parent is {0}. */
    child_cnt = lnv_ui_semantic_children_ex(ui, main_root_sem, children, 8u);
    LNV_CHECK_EQ_U64(child_cnt, 1u);
    LNV_CHECK_EQ_U64(children[0].node.id, main_btn.id);
    LNV_CHECK_EQ_U64(lnv_ui_semantic_parent(ui, vp2_root_sem).node.id, 0u);

    child_cnt = lnv_ui_semantic_children_ex(ui, vp2_root_sem, children, 8u);
    LNV_CHECK_EQ_U64(child_cnt, 1u);
    LNV_CHECK_EQ_U64(children[0].node.id, sec_btn.id);

    /* Query owning viewport via lnv_ui_semantic_viewport and LnvSemanticInfo::viewport. */
    LNV_CHECK_EQ_U64(lnv_ui_semantic_viewport(ui, lnv_semantic_id_node(main_btn)), LNV_VIEWPORT_MAIN);
    LNV_CHECK_EQ_U64(lnv_ui_semantic_viewport(ui, lnv_semantic_id_node(sec_btn)), vp2);
    LNV_CHECK_OK(lnv_ui_semantic_info(ui, lnv_semantic_id_node(sec_btn), &info));
    LNV_CHECK_EQ_U64(info.viewport, vp2);

    /* Backward compatibility: pre-viewport caller passing size == offsetof(..., viewport) still succeeds! */
    {
        LnvSemanticInfo old_info;
        memset(&old_info, 0, sizeof(old_info));
        old_info.size = (uint32_t)LNV_SIZE_THROUGH(LnvSemanticInfo, col_count);
        LNV_CHECK_OK(lnv_ui_semantic_info(ui, lnv_semantic_id_node(sec_btn), &old_info));
        LNV_CHECK_EQ_U64(old_info.size, (uint32_t)LNV_SIZE_THROUGH(LnvSemanticInfo, col_count));
        LNV_CHECK_EQ_U64(old_info.base.role, LNV_ROLE_BUTTON);
    }

    /* V2 observer receives viewport-tagged FOCUS_CHANGED, NAME_CHANGED, and NODE_DESTROYED (child & root). */
    memset(&log, 0, sizeof(log));
    log.child_target = sec_btn;
    log.root_target = sec_panel;
    log.expected_vp2 = vp2;
    LNV_CHECK_OK(lnv_ui_set_semantic_observer_v2(ui, vp_sem_v2_obs_, &log));

    LNV_CHECK_OK(lnv_node_focus(ui, sec_btn, LNV_FOCUS_PROGRAM));
    LNV_CHECK_OK(lnv_node_set_string(ui, sec_btn, LNV_PROP_ACCESSIBLE_NAME, "RenamedSecBtn"));
    vp_step_frame_(ui, 300.0f, 200.0f, 1.0f, 32 * LNV_NS_PER_MS);
    LNV_CHECK(log.saw_focus_vp2);
    LNV_CHECK(log.saw_name_vp2);

    lnv_node_destroy(ui, sec_btn);
    vp_step_frame_(ui, 300.0f, 200.0f, 1.0f, 48 * LNV_NS_PER_MS);
    LNV_CHECK(log.saw_destroy_child_vp2);

    lnv_node_destroy(ui, sec_panel);
    vp_step_frame_(ui, 300.0f, 200.0f, 1.0f, 64 * LNV_NS_PER_MS);
    LNV_CHECK(log.saw_destroy_root_vp2);

    LNV_CHECK_OK(lnv_ui_set_semantic_observer_v2(ui, NULL, NULL));
    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

/* ==== 7. Re-Entrant Create Unique IDs, Burned-ID Stale Events & Host Pair Check (KI-175) ===== */

typedef struct VpRecHostCtx_ {
    LnvUi *ui;
    LnvNode inner_root;
    LnvViewportId inner_vp;
    LnvResult inner_res;
    bool trigger_recursive;
    bool destroy_root_on_create;
    LnvNode root_to_destroy;
    uint32_t create_calls;
    uint32_t destroy_calls;
    uint64_t created_ids[8];
    uint64_t destroyed_ids[8];
    LnvViewportId seen_vp_ids[8];
    uint64_t next_win_id;
} VpRecHostCtx_;

static LnvResult vp_rec_create_cb_(void *user, const char *title, LnvRect hint, LnvViewportId vp_id,
                                   uint64_t *out_win_id)
{
    VpRecHostCtx_ *hc = (VpRecHostCtx_ *)user;
    uint64_t wid = ++hc->next_win_id;
    (void)title;
    (void)hint;
    if (hc->create_calls < 8u) {
        hc->created_ids[hc->create_calls] = wid;
        hc->seen_vp_ids[hc->create_calls] = vp_id;
    }
    hc->create_calls++;
    *out_win_id = wid;

    if (hc->trigger_recursive) {
        LnvUiViewportMetrics m = lnv_ui_viewport_metrics_default();
        m.width = 160.0f;
        m.height = 100.0f;
        m.content_scale = 1.5f;
        hc->trigger_recursive = false;
        hc->inner_res = lnv_ui_viewport_create_(hc->ui, hc->inner_root, "Inner", lnv_rect(0, 0, 160, 100), &m,
                                                &hc->inner_vp);
    }
    if (hc->destroy_root_on_create) {
        hc->destroy_root_on_create = false;
        lnv_node_destroy(hc->ui, hc->root_to_destroy);
    }
    return LNV_OK;
}

static void vp_rec_destroy_cb_(void *user, uint64_t host_win_id)
{
    VpRecHostCtx_ *hc = (VpRecHostCtx_ *)user;
    if (hc->destroy_calls < 8u) {
        hc->destroyed_ids[hc->destroy_calls] = host_win_id;
    }
    hc->destroy_calls++;
}

static void test_vp_reentrant_create_unique_ids_and_pair_validation(void)
{
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvUiDesc ud = lnv_ui_desc_default();
    LnvUiHostServices host;
    VpRecHostCtx_ hc;
    LnvNode r1, r2, r3, r4;
    LnvUiViewportMetrics m = lnv_ui_viewport_metrics_default();
    LnvViewportId vp_outer = LNV_VIEWPORT_MAIN, vp_rolled = LNV_VIEWPORT_MAIN, vp_after = LNV_VIEWPORT_MAIN;
    LnvViewportId burned_id;
    LnvEvent ev;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);

    /* Unpaired host callbacks (create without destroy) must be rejected at create time. */
    memset(&host, 0, sizeof(host));
    host.size = (uint32_t)sizeof(host);
    host.create_floating_window = vp_rec_create_cb_;
    host.destroy_floating_window = NULL;
    ud.host = &host;
    LNV_CHECK_EQ_INT(lnv_ui_create(ctx, &ud, &ui), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK(ui == NULL);

    /* Paired host callbacks: recursive create of two unrelated roots must produce distinct IDs. */
    memset(&hc, 0, sizeof(hc));
    hc.next_win_id = 100ull;
    host.user = &hc;
    host.destroy_floating_window = vp_rec_destroy_cb_;
    LNV_REQUIRE(lnv_ui_create(ctx, &ud, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(
                    ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED | LNV_WIDGETS_PRO) == LNV_OK);
    hc.ui = ui;

    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PANEL, &r1) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PANEL, &r2) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PANEL, &r3) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PANEL, &r4) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, lnv_ui_root(ui), r1) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, lnv_ui_root(ui), r2) == LNV_OK);

    m.width = 200.0f;
    m.height = 120.0f;
    m.content_scale = 1.0f;
    hc.inner_root = r2;
    hc.trigger_recursive = true;
    LNV_CHECK_OK(lnv_ui_viewport_create_(ui, r1, "Outer", lnv_rect(0, 0, 200, 120), &m, &vp_outer));
    LNV_CHECK_OK(hc.inner_res);
    LNV_CHECK(vp_outer != LNV_VIEWPORT_MAIN);
    LNV_CHECK(hc.inner_vp != LNV_VIEWPORT_MAIN);
    LNV_CHECK(vp_outer != hc.inner_vp);
    LNV_CHECK_EQ_U64(hc.create_calls, 2u);
    LNV_CHECK(hc.seen_vp_ids[0] != hc.seen_vp_ids[1]);

    /* Close each viewport once; each paired host window must be destroyed exactly once. */
    LNV_CHECK_OK(lnv_ui_viewport_destroy_(ui, vp_outer, true));
    LNV_CHECK_OK(lnv_ui_viewport_destroy_(ui, hc.inner_vp, true));
    LNV_CHECK_EQ_U64(hc.destroy_calls, 2u);
    LNV_CHECK_EQ_U64(hc.destroyed_ids[0], 101ull);
    LNV_CHECK_EQ_U64(hc.destroyed_ids[1], 102ull);
    LNV_CHECK_EQ_INT(lnv_ui_viewport_destroy_(ui, vp_outer, true), LNV_ERR_NOT_FOUND);
    LNV_CHECK_EQ_INT(lnv_ui_viewport_destroy_(ui, hc.inner_vp, true), LNV_ERR_NOT_FOUND);

    /* Rollback on re-entrant root destruction burns the allocated ID; subsequent create must not reuse it. */
    hc.destroy_root_on_create = true;
    hc.root_to_destroy = r3;
    LNV_CHECK_EQ_INT(lnv_ui_viewport_create_(ui, r3, "Rolled", lnv_rect(0, 0, 200, 120), &m, &vp_rolled),
                     LNV_ERR_STALE_HANDLE);
    LNV_CHECK_EQ_U64(hc.create_calls, 3u);
    LNV_CHECK_EQ_U64(hc.destroy_calls, 3u);
    LNV_CHECK_EQ_U64(hc.destroyed_ids[2], 103ull);
    burned_id = hc.seen_vp_ids[2];

    LNV_CHECK_OK(lnv_ui_viewport_create_(ui, r4, "AfterRollback", lnv_rect(0, 0, 200, 120), &m, &vp_after));
    LNV_CHECK(vp_after != burned_id);

    /* Stale event carrying the burned ID must be rejected or dropped safely without affecting vp_after. */
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_POINTER_MOVE;
    ev.u.pointer.x = 10.0f;
    ev.u.pointer.y = 10.0f;
    LNV_CHECK_EQ_INT(lnv_ui_push_event_viewport(ui, burned_id, &ev), LNV_ERR_NOT_FOUND);

    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(hc.destroy_calls, 4u);
    LNV_CHECK_EQ_U64(hc.destroyed_ids[3], 104ull);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

/* ==== 8. Teardown Re-Entrancy & Ancestor Reparent Nesting Guards (KI-175) ==================== */

typedef struct VpTeardownHostCtx_ {
    LnvUi *ui;
    LnvNode target_node;
    LnvResult retry_create_res;
    bool attempt_create_on_destroy;
    uint32_t create_calls;
    uint32_t destroy_calls;
    uint64_t next_win_id;
} VpTeardownHostCtx_;

static LnvResult vp_td_create_cb_(void *user, const char *title, LnvRect hint, LnvViewportId vp_id,
                                  uint64_t *out_win_id)
{
    VpTeardownHostCtx_ *tc = (VpTeardownHostCtx_ *)user;
    (void)title;
    (void)hint;
    (void)vp_id;
    tc->create_calls++;
    *out_win_id = ++tc->next_win_id;
    return LNV_OK;
}

static void vp_td_destroy_cb_(void *user, uint64_t host_win_id)
{
    VpTeardownHostCtx_ *tc = (VpTeardownHostCtx_ *)user;
    (void)host_win_id;
    tc->destroy_calls++;
    if (tc->attempt_create_on_destroy) {
        LnvUiViewportMetrics m = lnv_ui_viewport_metrics_default();
        LnvViewportId dummy = LNV_VIEWPORT_MAIN;
        m.width = 120.0f;
        m.height = 80.0f;
        m.content_scale = 1.0f;
        tc->attempt_create_on_destroy = false;
        tc->retry_create_res =
            lnv_ui_viewport_create_(tc->ui, tc->target_node, "ReReg", lnv_rect(0, 0, 120, 80), &m, &dummy);
    }
}

static void test_vp_teardown_reentrancy_and_ancestor_nesting(void)
{
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvUiDesc ud = lnv_ui_desc_default();
    LnvUiHostServices host;
    VpTeardownHostCtx_ tc;
    LnvNode holder, vp1_root, sibling_in_holder, vp2_root, unrelated;
    LnvUiViewportMetrics m = lnv_ui_viewport_metrics_default();
    LnvViewportId vp1 = LNV_VIEWPORT_MAIN, vp2 = LNV_VIEWPORT_MAIN;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    memset(&tc, 0, sizeof(tc));
    memset(&host, 0, sizeof(host));
    host.size = (uint32_t)sizeof(host);
    host.user = &tc;
    host.create_floating_window = vp_td_create_cb_;
    host.destroy_floating_window = vp_td_destroy_cb_;
    ud.host = &host;
    LNV_REQUIRE(lnv_ui_create(ctx, &ud, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(
                    ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED | LNV_WIDGETS_PRO) == LNV_OK);
    tc.ui = ui;

    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COLUMN, &holder) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PANEL, &vp1_root) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PANEL, &sibling_in_holder) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COLUMN, &vp2_root) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PANEL, &unrelated) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, lnv_ui_root(ui), holder) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, holder, vp1_root) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, holder, sibling_in_holder) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, lnv_ui_root(ui), vp2_root) == LNV_OK);

    m.width = 200.0f;
    m.height = 120.0f;
    m.content_scale = 1.0f;
    LNV_CHECK_OK(lnv_ui_viewport_create_(ui, vp1_root, "VP1", lnv_rect(0, 0, 200, 120), &m, &vp1));
    LNV_CHECK_OK(lnv_ui_viewport_create_(ui, vp2_root, "VP2", lnv_rect(0, 0, 200, 120), &m, &vp2));

    /* Moving a plain ancestor (`holder`) that contains an active viewport root (`vp1_root`) under another
       active viewport (`vp2_root`) must be rejected by BOTH public reparent and internal attach. */
    LNV_CHECK_EQ_INT(lnv_node_append(ui, vp2_root, holder), LNV_ERR_PRECONDITION);
    LNV_CHECK_EQ_INT(lnv_uitree_attach_internal_(ui, vp2_root, holder), LNV_ERR_PRECONDITION);
    LNV_CHECK_EQ_INT(lnv_uitree_attach_internal_(ui, vp2_root, vp1_root), LNV_ERR_PRECONDITION);

    /* Destroying `holder`: destroy_floating_window trying to create a viewport on a node inside the
       destroying subtree (`sibling_in_holder`) must be rejected with LNV_ERR_PRECONDITION. */
    tc.target_node = sibling_in_holder;
    tc.attempt_create_on_destroy = true;
    tc.retry_create_res = LNV_OK;
    lnv_node_destroy(ui, holder);
    LNV_CHECK_EQ_INT(tc.retry_create_res, LNV_ERR_PRECONDITION);
    LNV_CHECK_EQ_U64(tc.create_calls, 2u);
    LNV_CHECK_EQ_U64(tc.destroy_calls, 1u);

    /* Destroying the UI: destroy_floating_window trying to create a viewport on an unrelated node must
       be rejected so teardown terminates cleanly and every host window is released 1-to-1. */
    tc.target_node = unrelated;
    tc.attempt_create_on_destroy = true;
    tc.retry_create_res = LNV_OK;
    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_INT(tc.retry_create_res, LNV_ERR_PRECONDITION);
    LNV_CHECK_EQ_U64(tc.create_calls, 2u);
    LNV_CHECK_EQ_U64(tc.destroy_calls, 2u);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

/* ==== 9. Cross-Viewport Pointer Capture & Popup Isolation (KI-175) =========================== */

typedef struct VpPtrLog_ {
    uint32_t moves;
    uint32_t cancels;
    uint32_t ups;
    float last_x;
    float last_y;
} VpPtrLog_;

static void vp_ptr_ev_cb_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    VpPtrLog_ *pl = (VpPtrLog_ *)user;
    (void)ui;
    if (ev->type == LNV_UI_EVENT_POINTER_MOVE) {
        pl->moves++;
        pl->last_x = ev->position.x;
        pl->last_y = ev->position.y;
    } else if (ev->type == LNV_UI_EVENT_POINTER_CANCEL) {
        pl->cancels++;
    } else if (ev->type == LNV_UI_EVENT_POINTER_UP) {
        pl->ups++;
    }
}

static void test_vp_pointer_capture_and_popup_isolation(void)
{
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvNode main_btn, vp2_root, vp2_btn, vp3_root, vp3_btn, pop_box;
    LnvUiViewportMetrics m2 = lnv_ui_viewport_metrics_default();
    LnvViewportId vp2 = LNV_VIEWPORT_MAIN, vp3 = LNV_VIEWPORT_MAIN;
    VpPtrLog_ main_log, vp2_log, vp3_log;
    LnvEvent ev;
    LnvPopupDesc pd;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(
                    ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED | LNV_WIDGETS_PRO) == LNV_OK);

    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_BUTTON, &main_btn) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(ui, main_btn, LNV_PROP_WIDTH, lnv_length_dp(100.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, main_btn, LNV_PROP_HEIGHT, lnv_length_dp(40.0f)));
    LNV_REQUIRE(lnv_node_append(ui, lnv_ui_root(ui), main_btn) == LNV_OK);

    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COLUMN, &vp2_root) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_BUTTON, &vp2_btn) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(ui, vp2_btn, LNV_PROP_WIDTH, lnv_length_dp(100.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, vp2_btn, LNV_PROP_HEIGHT, lnv_length_dp(40.0f)));
    LNV_REQUIRE(lnv_node_append(ui, vp2_root, vp2_btn) == LNV_OK);

    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COLUMN, &vp3_root) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_BUTTON, &vp3_btn) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(ui, vp3_btn, LNV_PROP_WIDTH, lnv_length_dp(100.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, vp3_btn, LNV_PROP_HEIGHT, lnv_length_dp(40.0f)));
    LNV_REQUIRE(lnv_node_append(ui, vp3_root, vp3_btn) == LNV_OK);

    memset(&main_log, 0, sizeof(main_log));
    memset(&vp2_log, 0, sizeof(vp2_log));
    memset(&vp3_log, 0, sizeof(vp3_log));
    LNV_CHECK_OK(lnv_node_on(ui, main_btn, LNV_UI_EVENT_POINTER_MOVE, LNV_PHASE_BUBBLE, vp_ptr_ev_cb_, &main_log, NULL));
    LNV_CHECK_OK(lnv_node_on(ui, main_btn, LNV_UI_EVENT_POINTER_CANCEL, LNV_PHASE_BUBBLE, vp_ptr_ev_cb_, &main_log, NULL));
    LNV_CHECK_OK(lnv_node_on(ui, main_btn, LNV_UI_EVENT_POINTER_UP, LNV_PHASE_BUBBLE, vp_ptr_ev_cb_, &main_log, NULL));
    LNV_CHECK_OK(lnv_node_on(ui, vp2_btn, LNV_UI_EVENT_POINTER_MOVE, LNV_PHASE_BUBBLE, vp_ptr_ev_cb_, &vp2_log, NULL));
    LNV_CHECK_OK(lnv_node_on(ui, vp2_btn, LNV_UI_EVENT_POINTER_CANCEL, LNV_PHASE_BUBBLE, vp_ptr_ev_cb_, &vp2_log, NULL));
    LNV_CHECK_OK(lnv_node_on(ui, vp3_btn, LNV_UI_EVENT_POINTER_MOVE, LNV_PHASE_BUBBLE, vp_ptr_ev_cb_, &vp3_log, NULL));

    m2.width = 200.0f;
    m2.height = 160.0f;
    m2.content_scale = 2.0f;
    LNV_CHECK_OK(lnv_ui_viewport_create_(ui, vp2_root, "VP2", lnv_rect(0, 0, 200, 160), &m2, &vp2));
    vp_step_frame_(ui, 300.0f, 200.0f, 1.0f, 16 * LNV_NS_PER_MS);

    /* Press & capture pointer_id=1 on main_btn in LNV_VIEWPORT_MAIN (1.0x). */
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_POINTER_DOWN;
    ev.u.pointer.pointer_id = 1u;
    ev.u.pointer.button = LNV_BUTTON_LEFT;
    ev.u.pointer.x = 20.0f;
    ev.u.pointer.y = 15.0f;
    LNV_CHECK_OK(lnv_ui_push_event_viewport(ui, LNV_VIEWPORT_MAIN, &ev));
    vp_step_frame_(ui, 300.0f, 200.0f, 1.0f, 32 * LNV_NS_PER_MS);
    LNV_CHECK_OK(lnv_node_capture_pointer(ui, main_btn, 1u));

    /* Same pointer_id=1 moves in vp2 (2.0x DIP): must NOT feed vp2 DIP into main_btn! */
    ev.type = LNV_EVENT_POINTER_MOVE;
    ev.u.pointer.x = 55.0f;
    ev.u.pointer.y = 25.0f;
    LNV_CHECK_OK(lnv_ui_push_event_viewport(ui, vp2, &ev));
    vp_step_frame_(ui, 300.0f, 200.0f, 1.0f, 48 * LNV_NS_PER_MS);
    LNV_CHECK_EQ_U64(main_log.moves, 0u);
    LNV_CHECK_EQ_U64(vp2_log.moves, 1u);

    /* Late WINDOW_FOCUS_LOST on vp2 must NOT cancel main_btn's capture in MAIN! */
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_WINDOW_FOCUS_LOST;
    LNV_CHECK_OK(lnv_ui_push_event_viewport(ui, vp2, &ev));
    vp_step_frame_(ui, 300.0f, 200.0f, 1.0f, 64 * LNV_NS_PER_MS);
    LNV_CHECK_EQ_U64(main_log.cancels, 0u);

    /* Subsequent move on MAIN still delivers to main_btn capture (outside button rect!). */
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_POINTER_MOVE;
    ev.u.pointer.pointer_id = 1u;
    ev.u.pointer.x = 250.0f;
    ev.u.pointer.y = 180.0f;
    LNV_CHECK_OK(lnv_ui_push_event_viewport(ui, LNV_VIEWPORT_MAIN, &ev));
    vp_step_frame_(ui, 300.0f, 200.0f, 1.0f, 80 * LNV_NS_PER_MS);
    LNV_CHECK_EQ_U64(main_log.moves, 1u);
    LNV_CHECK_NEAR(main_log.last_x, 250.0f, 0.5f);

    /* Capture pointer_id=1 in vp2, then destroy vp2 and reuse pointer_id=1 in vp3: no stale leak. */
    LNV_CHECK_OK(lnv_node_capture_pointer(ui, vp2_btn, 1u));
    LNV_CHECK_OK(lnv_ui_viewport_destroy_(ui, vp2, false));
    LNV_CHECK_OK(lnv_ui_viewport_create_(ui, vp3_root, "VP3", lnv_rect(0, 0, 200, 160), &m2, &vp3));
    vp_step_frame_(ui, 300.0f, 200.0f, 1.0f, 96 * LNV_NS_PER_MS);
    ev.type = LNV_EVENT_POINTER_MOVE;
    ev.u.pointer.pointer_id = 1u;
    ev.u.pointer.x = 25.0f;
    ev.u.pointer.y = 15.0f;
    LNV_CHECK_OK(lnv_ui_push_event_viewport(ui, vp3, &ev));
    vp_step_frame_(ui, 300.0f, 200.0f, 1.0f, 112 * LNV_NS_PER_MS);
    LNV_CHECK_EQ_U64(vp2_log.moves, 1u); /* dead vp2 did not receive vp3 move */
    LNV_CHECK_EQ_U64(vp3_log.moves, 1u);

    /* Popup anchored inside vp3: hit-test must belong to vp3 (matching draw), NOT LNV_VIEWPORT_MAIN. */
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_BUTTON, &pop_box) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(ui, pop_box, LNV_PROP_WIDTH, lnv_length_dp(80.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, pop_box, LNV_PROP_HEIGHT, lnv_length_dp(40.0f)));
    pd = lnv_popup_desc_default();
    pd.content = pop_box;
    pd.anchor = vp3_btn;
    pd.placement = LNV_POPUP_BELOW;
    pd.flags = LNV_POPUP_LIGHT_DISMISS | LNV_POPUP_NO_FOCUS;
    LNV_CHECK_OK(lnv_ui_open_popup(ui, &pd));
    vp_step_frame_(ui, 300.0f, 200.0f, 1.0f, 128 * LNV_NS_PER_MS);

    /* Popup opens below vp3_btn (y in [40, 80], x in [0, 80]): vp3 hits pop_box, MAIN does not! */
    LNV_CHECK_EQ_U64(lnv_uiev_hit_test_viewport_(ui, vp3, lnv_vec2(20.0f, 55.0f)).id, pop_box.id);
    LNV_CHECK(lnv_uiev_hit_test_viewport_(ui, LNV_VIEWPORT_MAIN, lnv_vec2(20.0f, 55.0f)).id != pop_box.id);

    /* Destroying vp3 closes popups belonging to vp3. */
    LNV_CHECK_OK(lnv_ui_viewport_destroy_(ui, vp3, false));
    LNV_CHECK(!lnv_uipop_is_open_(ui, pop_box));

    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

/* ==== 10. set_viewport_metrics Immutability During Layout/Draw (KI-175) ====================== */

typedef struct VpImmutProbe_ {
    LnvViewportId target_vp;
    LnvResult measure_res;
    LnvResult arrange_res;
    uint32_t measure_calls;
    uint32_t arrange_calls;
} VpImmutProbe_;

static LnvMeasureResult vp_immut_measure_(const LnvWidgetSelf *self, LnvConstraints c)
{
    VpImmutProbe_ *p = (VpImmutProbe_ *)lnv_node_user(self->ui, self->node);
    (void)c;
    if (p != NULL) {
        LnvUiViewportMetrics m = lnv_ui_viewport_metrics_default();
        m.width = 400.0f;
        m.height = 300.0f;
        m.content_scale = 2.0f;
        p->measure_calls++;
        p->measure_res = lnv_ui_set_viewport_metrics(self->ui, p->target_vp, &m);
    }
    {
        LnvMeasureResult mr;
        mr.size = lnv_vec2(60.0f, 30.0f);
        mr.baseline = 0.0f;
        return mr;
    }
}

static void vp_immut_arrange_(const LnvWidgetSelf *self, LnvRect content_rect)
{
    VpImmutProbe_ *p = (VpImmutProbe_ *)lnv_node_user(self->ui, self->node);
    (void)content_rect;
    if (p != NULL) {
        LnvUiViewportMetrics m = lnv_ui_viewport_metrics_default();
        m.width = 400.0f;
        m.height = 300.0f;
        m.content_scale = 2.0f;
        p->arrange_calls++;
        p->arrange_res = lnv_ui_set_viewport_metrics(self->ui, p->target_vp, &m);
    }
}

static void test_vp_set_metrics_immutable_during_layout(void)
{
    LnvWidgetCallbacks cbs;
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvWidgetClassDesc cd;
    LnvWidgetClassId probe_cls = 0u;
    LnvNode vp_root, probe, px_box;
    LnvUiViewportMetrics m = lnv_ui_viewport_metrics_default();
    LnvViewportId vp2 = LNV_VIEWPORT_MAIN;
    VpImmutProbe_ st;
    LnvRect r;

    memset(&cbs, 0, sizeof(cbs));
    cbs.size = (uint32_t)sizeof(cbs);
    cbs.measure = vp_immut_measure_;
    cbs.arrange = vp_immut_arrange_;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(
                    ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED | LNV_WIDGETS_PRO) == LNV_OK);

    memset(&cd, 0, sizeof(cd));
    cd.size = (uint32_t)sizeof(cd);
    cd.name = "VpImmutProbe";
    cd.base = "Node";
    cd.callbacks = &cbs;
    LNV_REQUIRE(lnv_ui_register_widget(ui, &cd, &probe_cls) == LNV_OK);

    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COLUMN, &vp_root) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, probe_cls, &probe) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PANEL, &px_box) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(ui, px_box, LNV_PROP_WIDTH, lnv_length(30.0f, LNV_UNIT_PX)));
    LNV_CHECK_OK(lnv_node_set_length(ui, px_box, LNV_PROP_HEIGHT, lnv_length(30.0f, LNV_UNIT_PX)));
    LNV_REQUIRE(lnv_node_append(ui, vp_root, probe) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, vp_root, px_box) == LNV_OK);

    m.width = 200.0f;
    m.height = 120.0f;
    m.content_scale = 1.0f;
    LNV_CHECK_OK(lnv_ui_viewport_create_(ui, vp_root, "ImmutVP", lnv_rect(0, 0, 200, 120), &m, &vp2));

    memset(&st, 0, sizeof(st));
    st.target_vp = vp2;
    st.measure_res = LNV_OK;
    st.arrange_res = LNV_OK;
    lnv_node_set_user(ui, probe, &st);

    vp_step_frame_(ui, 300.0f, 200.0f, 1.0f, 16 * LNV_NS_PER_MS);
    LNV_CHECK(st.measure_calls >= 1u);
    LNV_CHECK(st.arrange_calls >= 1u);
    LNV_CHECK_EQ_INT(st.measure_res, LNV_ERR_PRECONDITION);
    LNV_CHECK_EQ_INT(st.arrange_res, LNV_ERR_PRECONDITION);

    /* px_box must still have been laid out consistently at 1.0x (30px = 30dp), not mixed with 2.0x! */
    r = lnv_node_window_bounds(ui, px_box);
    LNV_CHECK_NEAR(r.w, 30.0f, 0.5f);

    /* Calling set_viewport_metrics outside layout succeeds and takes effect on the next frame (30px @ 2.0x = 15dp). */
    m.content_scale = 2.0f;
    LNV_CHECK_OK(lnv_ui_set_viewport_metrics(ui, vp2, &m));
    vp_step_frame_(ui, 300.0f, 200.0f, 1.0f, 32 * LNV_NS_PER_MS);
    r = lnv_node_window_bounds(ui, px_box);
    LNV_CHECK_NEAR(r.w, 15.0f, 0.5f);

    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

/* ==== 11. Popup Viewport Ownership, Focus/IME, Nested Submenu & Escape Isolation (KI-177) ==== */

static void test_vp_popup_viewport_ownership_focus_ime_and_escape(void)
{
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    VpHostState_ hs;
    LnvUiHostServices host;
    LnvUiDesc ud = lnv_ui_desc_default();
    LnvNode root, main_btn1, main_btn2, vp_b_root, b_anchor;
    LnvNode pop_a, pop_a_btn, pop_b, pop_b_tf, sub_b, sub_b_btn, modal_b, modal_b_btn;
    LnvUiViewportMetrics m = lnv_ui_viewport_metrics_default();
    LnvViewportId vp_b = LNV_VIEWPORT_MAIN;
    LnvPopupDesc pd;
    LnvEvent ev;
    LnvSemanticId sem_children[16];
    uint32_t sc, i;
    bool found_pop_a = false, found_pop_b = false, found_sub_b = false;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    memset(&hs, 0, sizeof(hs));
    host = vp_make_host_(&hs);
    ud.host = &host;
    LNV_REQUIRE(lnv_ui_create(ctx, &ud, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(
                    ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED | LNV_WIDGETS_PRO) == LNV_OK);

    root = lnv_ui_root(ui);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_BUTTON, &main_btn1) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_BUTTON, &main_btn2) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(ui, main_btn1, LNV_PROP_WIDTH, lnv_length_dp(80.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, main_btn1, LNV_PROP_HEIGHT, lnv_length_dp(30.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, main_btn2, LNV_PROP_WIDTH, lnv_length_dp(80.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, main_btn2, LNV_PROP_HEIGHT, lnv_length_dp(30.0f)));
    LNV_REQUIRE(lnv_node_append(ui, root, main_btn1) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, root, main_btn2) == LNV_OK);

    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COLUMN, &vp_b_root) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_BUTTON, &b_anchor) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(ui, b_anchor, LNV_PROP_WIDTH, lnv_length_dp(80.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, b_anchor, LNV_PROP_HEIGHT, lnv_length_dp(30.0f)));
    LNV_REQUIRE(lnv_node_append(ui, vp_b_root, b_anchor) == LNV_OK);

    m.width = 240.0f;
    m.height = 180.0f;
    m.content_scale = 1.5f;
    LNV_CHECK_OK(lnv_ui_viewport_create_(ui, vp_b_root, "VP_B", lnv_rect(10, 10, 240, 180), &m, &vp_b));
    vp_step_frame_(ui, 400.0f, 300.0f, 1.0f, 16 * LNV_NS_PER_MS);

    /* Open popup A on MAIN and focusable popup B (containing a TextField) on vp_b (NO LNV_POPUP_NO_FOCUS!). */
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COLUMN, &pop_a) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_BUTTON, &pop_a_btn) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(ui, pop_a_btn, LNV_PROP_WIDTH, lnv_length_dp(70.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, pop_a_btn, LNV_PROP_HEIGHT, lnv_length_dp(28.0f)));
    LNV_REQUIRE(lnv_node_append(ui, pop_a, pop_a_btn) == LNV_OK);

    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COLUMN, &pop_b) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TEXT_FIELD, &pop_b_tf) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(ui, pop_b_tf, LNV_PROP_WIDTH, lnv_length_dp(120.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, pop_b_tf, LNV_PROP_HEIGHT, lnv_length_dp(30.0f)));
    LNV_REQUIRE(lnv_node_append(ui, pop_b, pop_b_tf) == LNV_OK);

    pd = lnv_popup_desc_default();
    pd.content = pop_a;
    pd.anchor = main_btn1;
    pd.placement = LNV_POPUP_BELOW;
    pd.flags = LNV_POPUP_LIGHT_DISMISS;
    LNV_CHECK_OK(lnv_ui_open_popup(ui, &pd));

    pd = lnv_popup_desc_default();
    pd.content = pop_b;
    pd.anchor = b_anchor;
    pd.placement = LNV_POPUP_BELOW;
    pd.flags = LNV_POPUP_LIGHT_DISMISS;
    LNV_CHECK_OK(lnv_ui_open_popup(ui, &pd));
    vp_step_frame_(ui, 400.0f, 300.0f, 1.0f, 32 * LNV_NS_PER_MS);

    /* Focusing TextField inside pop_b must preserve vp_b as active viewport and route IME to vp_b! */
    LNV_CHECK_EQ_U64(lnv_ui_node_viewport_(ui, pop_b), vp_b);
    LNV_CHECK_EQ_U64(lnv_ui_node_viewport_(ui, pop_b_tf), vp_b);
    LNV_CHECK_OK(lnv_node_focus(ui, pop_b_tf, LNV_FOCUS_POINTER));
    LNV_CHECK_EQ_U64(lnv_ui_active_viewport(ui), vp_b);
    LNV_CHECK_EQ_U64(lnv_ui_focused(ui).id, pop_b_tf.id);
    LNV_CHECK(hs.ime_vp_calls >= 1u);
    LNV_CHECK_EQ_U64(hs.ime_vp_last_vp, vp_b);
    LNV_CHECK(hs.ime_vp_last_enabled);

    /* Open nested submenu anchored to pop_b_tf inside pop_b: must inherit vp_b (not MAIN)! */
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COLUMN, &sub_b) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_BUTTON, &sub_b_btn) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(ui, sub_b_btn, LNV_PROP_WIDTH, lnv_length_dp(90.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, sub_b_btn, LNV_PROP_HEIGHT, lnv_length_dp(28.0f)));
    LNV_REQUIRE(lnv_node_append(ui, sub_b, sub_b_btn) == LNV_OK);

    pd = lnv_popup_desc_default();
    pd.content = sub_b;
    pd.anchor = pop_b_tf;
    pd.placement = LNV_POPUP_END;
    pd.flags = LNV_POPUP_LIGHT_DISMISS;
    LNV_CHECK_OK(lnv_ui_open_popup(ui, &pd));
    vp_step_frame_(ui, 400.0f, 300.0f, 1.0f, 48 * LNV_NS_PER_MS);

    LNV_CHECK_EQ_U64(lnv_ui_node_viewport_(ui, sub_b), vp_b);
    LNV_CHECK_EQ_U64(lnv_ui_node_viewport_(ui, sub_b_btn), vp_b);
    LNV_CHECK_EQ_U64(lnv_ui_semantic_viewport(ui, lnv_semantic_id_node(sub_b_btn)), vp_b);
    LNV_CHECK_EQ_U64(lnv_ui_semantic_parent(ui, lnv_semantic_id_node(pop_b)).node.id, vp_b_root.id);
    LNV_CHECK_EQ_U64(lnv_ui_semantic_parent(ui, lnv_semantic_id_node(sub_b)).node.id, vp_b_root.id);

    /* Semantics children: MAIN root only lists pop_a; vp_b root lists pop_b & sub_b (never mixed). */
    sc = lnv_ui_semantic_children_ex(ui, lnv_semantic_id_node(root), sem_children, 16u);
    for (i = 0u; i < sc && i < 16u; ++i) {
        if (sem_children[i].node.id == pop_a.id || sem_children[i].node.id == pop_a_btn.id) found_pop_a = true;
        LNV_CHECK(sem_children[i].node.id != pop_b.id && sem_children[i].node.id != pop_b_tf.id);
        LNV_CHECK(sem_children[i].node.id != sub_b.id && sem_children[i].node.id != sub_b_btn.id);
    }
    LNV_CHECK(found_pop_a);

    sc = lnv_ui_semantic_children_ex(ui, lnv_semantic_id_node(vp_b_root), sem_children, 16u);
    for (i = 0u; i < sc && i < 16u; ++i) {
        if (sem_children[i].node.id == pop_b.id || sem_children[i].node.id == pop_b_tf.id) found_pop_b = true;
        if (sem_children[i].node.id == sub_b.id || sem_children[i].node.id == sub_b_btn.id) found_sub_b = true;
        LNV_CHECK(sem_children[i].node.id != pop_a.id && sem_children[i].node.id != pop_a_btn.id);
    }
    LNV_CHECK(found_pop_b && found_sub_b);

    /* Activate A (MAIN): first Esc closes pop_a (leaving pop_b & sub_b open); second Esc in A does NOT close B! */
    LNV_CHECK_OK(lnv_node_focus(ui, main_btn1, LNV_FOCUS_POINTER));
    LNV_CHECK_EQ_U64(lnv_ui_active_viewport(ui), LNV_VIEWPORT_MAIN);
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_KEY_DOWN;
    ev.u.key.key = LNV_KEY_ESCAPE;
    LNV_CHECK_OK(lnv_ui_push_event_viewport(ui, LNV_VIEWPORT_MAIN, &ev));
    vp_step_frame_(ui, 400.0f, 300.0f, 1.0f, 64 * LNV_NS_PER_MS);
    LNV_CHECK(!lnv_uipop_is_open_(ui, pop_a));
    LNV_CHECK(lnv_uipop_is_open_(ui, pop_b));
    LNV_CHECK(lnv_uipop_is_open_(ui, sub_b));

    LNV_CHECK_OK(lnv_ui_push_event_viewport(ui, LNV_VIEWPORT_MAIN, &ev));
    vp_step_frame_(ui, 400.0f, 300.0f, 1.0f, 80 * LNV_NS_PER_MS);
    LNV_CHECK(lnv_uipop_is_open_(ui, pop_b));
    LNV_CHECK(lnv_uipop_is_open_(ui, sub_b));

    /* Switch back to B: Esc closes sub_b first, then pop_b. */
    LNV_CHECK_OK(lnv_node_focus(ui, pop_b_tf, LNV_FOCUS_POINTER));
    LNV_CHECK_EQ_U64(lnv_ui_active_viewport(ui), vp_b);
    LNV_CHECK_OK(lnv_ui_push_event_viewport(ui, vp_b, &ev));
    vp_step_frame_(ui, 400.0f, 300.0f, 1.0f, 96 * LNV_NS_PER_MS);
    LNV_CHECK(!lnv_uipop_is_open_(ui, sub_b));
    LNV_CHECK(lnv_uipop_is_open_(ui, pop_b));

    LNV_CHECK_OK(lnv_ui_push_event_viewport(ui, vp_b, &ev));
    vp_step_frame_(ui, 400.0f, 300.0f, 1.0f, 112 * LNV_NS_PER_MS);
    LNV_CHECK(!lnv_uipop_is_open_(ui, pop_b));

    /* Modal popup in B traps Tab in B, NOT in A (MAIN)! */
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COLUMN, &modal_b) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_BUTTON, &modal_b_btn) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(ui, modal_b_btn, LNV_PROP_WIDTH, lnv_length_dp(70.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, modal_b_btn, LNV_PROP_HEIGHT, lnv_length_dp(28.0f)));
    LNV_REQUIRE(lnv_node_append(ui, modal_b, modal_b_btn) == LNV_OK);
    pd = lnv_popup_desc_default();
    pd.content = modal_b;
    pd.anchor = b_anchor;
    pd.placement = LNV_POPUP_BELOW;
    pd.flags = LNV_POPUP_MODAL;
    LNV_CHECK_OK(lnv_ui_open_popup(ui, &pd));
    vp_step_frame_(ui, 400.0f, 300.0f, 1.0f, 128 * LNV_NS_PER_MS);
    LNV_CHECK_EQ_U64(lnv_ui_active_viewport(ui), vp_b);
    LNV_CHECK_EQ_U64(lnv_ui_focused(ui).id, modal_b_btn.id);

    /* Focus main_btn1 in MAIN: Tab in MAIN must move to main_btn2, not get hijacked by modal_b! */
    LNV_CHECK_OK(lnv_node_focus(ui, main_btn1, LNV_FOCUS_POINTER));
    LNV_CHECK_EQ_U64(lnv_ui_active_viewport(ui), LNV_VIEWPORT_MAIN);
    LNV_CHECK(lnv_ui_move_focus(ui, LNV_FOCUS_NEXT));
    LNV_CHECK_EQ_U64(lnv_ui_focused(ui).id, main_btn2.id);

    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

/* ==== 12. Destroy Callback Re-entrant Focus Transfer to Viewport C (KI-177) ================== */

typedef struct VpFocusToCCtx_ {
    LnvUi *ui;
    LnvNode target_c_btn;
    bool fired;
} VpFocusToCCtx_;

static void vp_on_popup_closed_focus_c_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    VpFocusToCCtx_ *c = (VpFocusToCCtx_ *)user;
    LNV_UNUSED(ui);
    LNV_UNUSED(ev);
    c->fired = true;
    (void)lnv_node_focus(c->ui, c->target_c_btn, LNV_FOCUS_PROGRAM);
}

static void test_vp_destroy_reentrant_focus_transfer_to_c(void)
{
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvNode vp_b_root, b_tf, pop_b, vp_c_root, c_btn;
    LnvUiViewportMetrics m = lnv_ui_viewport_metrics_default();
    LnvViewportId vp_b = LNV_VIEWPORT_MAIN, vp_c = LNV_VIEWPORT_MAIN;
    LnvPopupDesc pd;
    VpFocusToCCtx_ fctx;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(
                    ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED | LNV_WIDGETS_PRO) == LNV_OK);

    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COLUMN, &vp_b_root) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TEXT_FIELD, &b_tf) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(ui, b_tf, LNV_PROP_WIDTH, lnv_length_dp(100.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, b_tf, LNV_PROP_HEIGHT, lnv_length_dp(28.0f)));
    LNV_REQUIRE(lnv_node_append(ui, vp_b_root, b_tf) == LNV_OK);

    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COLUMN, &vp_c_root) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_BUTTON, &c_btn) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(ui, c_btn, LNV_PROP_WIDTH, lnv_length_dp(80.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, c_btn, LNV_PROP_HEIGHT, lnv_length_dp(28.0f)));
    LNV_REQUIRE(lnv_node_append(ui, vp_c_root, c_btn) == LNV_OK);

    m.width = 200.0f;
    m.height = 140.0f;
    m.content_scale = 1.0f;
    LNV_CHECK_OK(lnv_ui_viewport_create_(ui, vp_b_root, "VP_B", lnv_rect(0, 0, 200, 140), &m, &vp_b));
    LNV_CHECK_OK(lnv_ui_viewport_create_(ui, vp_c_root, "VP_C", lnv_rect(220, 0, 200, 140), &m, &vp_c));
    vp_step_frame_(ui, 400.0f, 300.0f, 1.0f, 16 * LNV_NS_PER_MS);

    LNV_CHECK_OK(lnv_node_focus(ui, b_tf, LNV_FOCUS_POINTER));
    LNV_CHECK_EQ_U64(lnv_ui_active_viewport(ui), vp_b);

    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PANEL, &pop_b) == LNV_OK);
    pd = lnv_popup_desc_default();
    pd.content = pop_b;
    pd.anchor = b_tf;
    pd.placement = LNV_POPUP_BELOW;
    pd.flags = LNV_POPUP_LIGHT_DISMISS | LNV_POPUP_NO_FOCUS;
    LNV_CHECK_OK(lnv_ui_open_popup(ui, &pd));

    fctx.ui = ui;
    fctx.target_c_btn = c_btn;
    fctx.fired = false;
    LNV_CHECK_OK(lnv_node_on(ui, pop_b, LNV_UI_EVENT_POPUP_CLOSED, 0u, vp_on_popup_closed_focus_c_, &fctx, NULL));

    /* Closing vp_b fires POPUP_CLOSED which moves focus to c_btn in vp_c; destroy must preserve vp_c & c_btn! */
    LNV_CHECK_OK(lnv_ui_viewport_destroy_(ui, vp_b, true));
    LNV_CHECK(fctx.fired);
    LNV_CHECK_EQ_U64(lnv_ui_active_viewport(ui), vp_c);
    LNV_CHECK_EQ_U64(lnv_ui_focused(ui).id, c_btn.id);

    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

/* ==== 13. Initial WINDOW_FOCUS_GAINED on Already-Active Viewport (KI-178 / test_app:1188) ==== */

static void test_vp_window_focus_gained_same_active_no_spurious_focus(void)
{
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvNode root, btn;
    LnvEvent ev;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);

    root = lnv_ui_root(ui);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_BUTTON, &btn) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(ui, btn, LNV_PROP_WIDTH, lnv_length_dp(80.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, btn, LNV_PROP_HEIGHT, lnv_length_dp(30.0f)));
    LNV_REQUIRE(lnv_node_append(ui, root, btn) == LNV_OK);
    vp_step_frame_(ui, 240.0f, 180.0f, 1.0f, 16 * LNV_NS_PER_MS);
    LNV_CHECK_EQ_U64(lnv_ui_focused(ui).id, 0u);

    /* OS delivers WINDOW_FOCUS_GAINED for already-active MAIN while nothing is focused: must NOT invent focus! */
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_WINDOW_FOCUS_GAINED;
    LNV_CHECK_OK(lnv_ui_push_event_viewport(ui, LNV_VIEWPORT_MAIN, &ev));
    vp_step_frame_(ui, 240.0f, 180.0f, 1.0f, 32 * LNV_NS_PER_MS);
    LNV_CHECK_EQ_U64(lnv_ui_active_viewport(ui), LNV_VIEWPORT_MAIN);
    LNV_CHECK_EQ_U64(lnv_ui_focused(ui).id, 0u);

    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

/* ==== 14. Stale TEXT_INPUT/TEXT_EDITING must drop instead of falling back to unfocused root (KI-182) ==== */

typedef struct VpTextSpy_ {
    int root_text_hits;
    int root_edit_hits;
} VpTextSpy_;

static void vp_root_text_spy_cb_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    VpTextSpy_ *s = (VpTextSpy_ *)user;
    LNV_UNUSED(ui);
    if (ev->type == LNV_UI_EVENT_TEXT_INPUT) s->root_text_hits++;
    else if (ev->type == LNV_UI_EVENT_TEXT_EDITING) s->root_edit_hits++;
}

static bool vp_tf_equals_(LnvUi *ui, LnvNode tf, const char *expected)
{
    LnvValue v;
    memset(&v, 0, sizeof(v));
    if (lnv_node_get(ui, tf, LNV_PROP_TEXT, &v) != LNV_OK) return false;
    if (v.type != LNV_VALUE_STRING) return false;
    if (expected == NULL || expected[0] == '\0') return v.u.str.len == 0u;
    return v.u.str.len == strlen(expected) && memcmp(v.u.str.ptr, expected, v.u.str.len) == 0;
}

static void test_vp_stale_text_input_root_and_cross_viewport_drop(void)
{
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvUiDesc ud = lnv_ui_desc_default();
    VpHostState_ hs;
    LnvUiHostServices host;
    LnvNode root, tf_a, tf_b;
    LnvViewportId vp_a = LNV_VIEWPORT_MAIN;
    LnvUiViewportMetrics m = lnv_ui_viewport_metrics_default();
    LnvEvent ev;
    VpTextSpy_ root_spy;

    memset(&hs, 0, sizeof(hs));
    memset(&root_spy, 0, sizeof(root_spy));
    host = vp_make_host_(&hs);
    ud.host = &host;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, &ud, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);

    root = lnv_ui_root(ui);
    /* Secondary viewport A whose root ITSELF is a TextField (tf_a), plus main viewport TextField tf_b. */
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TEXT_FIELD, &tf_a) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(ui, tf_a, LNV_PROP_WIDTH, lnv_length_dp(160.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, tf_a, LNV_PROP_HEIGHT, lnv_length_dp(28.0f)));
    LNV_REQUIRE(lnv_node_append(ui, root, tf_a) == LNV_OK);

    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TEXT_FIELD, &tf_b) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(ui, tf_b, LNV_PROP_WIDTH, lnv_length_dp(160.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, tf_b, LNV_PROP_HEIGHT, lnv_length_dp(28.0f)));
    LNV_REQUIRE(lnv_node_append(ui, root, tf_b) == LNV_OK);

    LNV_CHECK_OK(lnv_node_on(ui, tf_a, LNV_UI_EVENT_TEXT_INPUT, LNV_HANDLER_PREVIEW, vp_root_text_spy_cb_, &root_spy, NULL));
    LNV_CHECK_OK(lnv_node_on(ui, tf_a, LNV_UI_EVENT_TEXT_EDITING, LNV_HANDLER_PREVIEW, vp_root_text_spy_cb_, &root_spy, NULL));

    m.width = 200.0f;
    m.height = 120.0f;
    m.content_scale = 1.0f;
    LNV_REQUIRE(lnv_ui_viewport_create_(ui, tf_a, "vp_a", lnv_rect(10.0f, 10.0f, 200.0f, 120.0f), &m, &vp_a) == LNV_OK);
    vp_step_frame_(ui, 320.0f, 240.0f, 1.0f, 16 * LNV_NS_PER_MS);

    /* 1. Focus tf_a in vp_a, enqueue TEXT_INPUT & TEXT_EDITING for vp_a, then switch to MAIN/tf_b
     *    BEFORE lnv_ui_update: stale events MUST be dropped (delivered to NEITHER tf_a root NOR tf_b). */
    LNV_CHECK_OK(lnv_node_focus(ui, tf_a, LNV_FOCUS_POINTER));
    vp_step_frame_(ui, 320.0f, 240.0f, 1.0f, 32 * LNV_NS_PER_MS);
    root_spy.root_text_hits = 0;
    root_spy.root_edit_hits = 0;

    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_TEXT_EDITING;
    ev.timestamp_ns = 40 * LNV_NS_PER_MS;
    ev.u.editing.text = "stale_pre";
    LNV_CHECK_OK(lnv_ui_push_event_viewport(ui, vp_a, &ev));
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_TEXT_INPUT;
    ev.timestamp_ns = 41 * LNV_NS_PER_MS;
    ev.u.text.text = "stale_a";
    LNV_CHECK_OK(lnv_ui_push_event_viewport(ui, vp_a, &ev));

    /* Switch active viewport & focus to MAIN (tf_b) BEFORE lnv_ui_update drains the queue! */
    LNV_CHECK_OK(lnv_ui_set_active_viewport(ui, LNV_VIEWPORT_MAIN));
    LNV_CHECK_OK(lnv_node_focus(ui, tf_b, LNV_FOCUS_POINTER));
    vp_step_frame_(ui, 320.0f, 240.0f, 1.0f, 48 * LNV_NS_PER_MS);

    LNV_CHECK_EQ_INT(root_spy.root_text_hits, 0);
    LNV_CHECK_EQ_INT(root_spy.root_edit_hits, 0);
    LNV_CHECK(vp_tf_equals_(ui, tf_a, ""));
    LNV_CHECK(vp_tf_equals_(ui, tf_b, ""));

    /* 2. Late TEXT_INPUT pushed to inactive secondary vp_a (whose root is tf_a) while tf_b is focused:
     *    MUST be dropped (delivered to NEITHER tf_a NOR tf_b). */
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_TEXT_INPUT;
    ev.timestamp_ns = 60 * LNV_NS_PER_MS;
    ev.u.text.text = "late_inactive_a";
    LNV_CHECK_OK(lnv_ui_push_event_viewport(ui, vp_a, &ev));
    vp_step_frame_(ui, 320.0f, 240.0f, 1.0f, 64 * LNV_NS_PER_MS);
    LNV_CHECK_EQ_INT(root_spy.root_text_hits, 0);
    LNV_CHECK(vp_tf_equals_(ui, tf_a, ""));
    LNV_CHECK(vp_tf_equals_(ui, tf_b, ""));

    /* 3. Direct embedded global-focus routing preserved (RFC-0023 §2.7.1):
     *    With tf_a focused in vp_a and MAIN focused, calling lnv_ui_push_event(ui, TEXT_INPUT)
     *    routes to the single global focused_node (tf_a). */
    LNV_CHECK_OK(lnv_node_focus(ui, tf_a, LNV_FOCUS_POINTER));
    vp_step_frame_(ui, 320.0f, 240.0f, 1.0f, 80 * LNV_NS_PER_MS);
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_TEXT_INPUT;
    ev.timestamp_ns = 90 * LNV_NS_PER_MS;
    ev.u.text.text = "global_ok";
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    vp_step_frame_(ui, 320.0f, 240.0f, 1.0f, 96 * LNV_NS_PER_MS);
    LNV_CHECK(vp_tf_equals_(ui, tf_a, "global_ok"));
    LNV_CHECK(vp_tf_equals_(ui, tf_b, ""));

    LNV_CHECK_OK(lnv_ui_viewport_destroy_(ui, vp_a, true));
    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

/* ==== PR C (34#1, 34#4, 34#5, 34#6, 34#7) regression tests ==================================== */

typedef struct VpPrCHook_ {
    LnvUi *ui;
    LnvViewportId destroy_vp;
    LnvViewportId create_vp;
    LnvNode hover_node;
    LnvNode press_node;
    LnvNode check_a;
    LnvNode check_b;
    uint64_t trigger_destroy_win_id;
    uint32_t fired;
    uint32_t ptr_down_hits;
    bool check_a_teardown;
    bool check_b_teardown;
    LnvResult retry_res;
    bool create_on_up;
} VpPrCHook_;

static VpPrCHook_ g_prC_hook_;

static LnvResult prC_create_float_(void *user, const char *title_utf8, LnvRect hint,
                                   LnvViewportId viewport, uint64_t *out_host_win_id)
{
    VpHostState_ *hs = (VpHostState_ *)user;
    (void)title_utf8;
    (void)hint;
    hs->create_calls++;
    hs->last_created_vp = viewport;
    hs->last_created_win_id = ++hs->next_win_id;
    *out_host_win_id = hs->last_created_win_id;
    return LNV_OK;
}

static void prC_destroy_float_(void *user, uint64_t host_win_id)
{
    VpHostState_ *hs = (VpHostState_ *)user;
    hs->destroy_calls++;
    hs->last_destroyed_win_id = host_win_id;
    if (g_prC_hook_.ui != NULL && g_prC_hook_.trigger_destroy_win_id != 0u &&
        host_win_id == g_prC_hook_.trigger_destroy_win_id) {
        LnvUi *ui = g_prC_hook_.ui;
        g_prC_hook_.trigger_destroy_win_id = 0u;
        g_prC_hook_.fired++;
        if (g_prC_hook_.hover_node.id != 0u) {
            ui->hovered_node = g_prC_hook_.hover_node;
        }
        if (g_prC_hook_.check_a.id != 0u) {
            const LnvUiNode_ *na = lnv_ui_get_node_(ui, g_prC_hook_.check_a);
            const LnvUiNode_ *nb = lnv_ui_get_node_(ui, g_prC_hook_.check_b);
            LnvUiViewportMetrics m = lnv_ui_viewport_metrics_default();
            LnvViewportId dummy = LNV_VIEWPORT_MAIN;
            m.width = 100.0f;
            m.height = 80.0f;
            m.content_scale = 1.0f;
            g_prC_hook_.check_a_teardown = (na != NULL && (na->flags & LNV_UI_NODE_FLAG_TEARDOWN) != 0u);
            g_prC_hook_.check_b_teardown = (nb != NULL && (nb->flags & LNV_UI_NODE_FLAG_TEARDOWN) != 0u);
            g_prC_hook_.retry_res =
                lnv_ui_viewport_create_(ui, g_prC_hook_.check_a, "retry", lnv_rect(0, 0, 100, 80), &m, &dummy);
        }
    }
}

static void prC_destroy_vp_cb_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    VpPrCHook_ *hk = (VpPrCHook_ *)user;
    (void)ev;
    if (hk->destroy_vp != LNV_VIEWPORT_MAIN && lnv_ui_viewport_exists_(ui, hk->destroy_vp)) {
        LnvViewportId vp = hk->destroy_vp;
        hk->destroy_vp = LNV_VIEWPORT_MAIN;
        hk->fired++;
        (void)lnv_ui_viewport_destroy_(ui, vp, true);
    }
    if (hk->create_on_up && hk->press_node.id != 0u) {
        LnvUiViewportMetrics m = lnv_ui_viewport_metrics_default();
        hk->create_on_up = false;
        m.width = 120.0f;
        m.height = 80.0f;
        m.content_scale = 1.0f;
        LNV_CHECK_OK(lnv_ui_viewport_create_(ui, hk->press_node, "vp_new", lnv_rect(0, 0, 120, 80), &m, &hk->create_vp));
        LNV_CHECK_OK(lnv_node_capture_pointer(ui, hk->press_node, 7u));
    }
    if (hk->hover_node.id != 0u) {
        ui->hovered_node = hk->hover_node;
    }
}

static void prC_count_ptr_down_cb_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    VpPrCHook_ *hk = (VpPrCHook_ *)user;
    (void)ui;
    (void)ev;
    hk->ptr_down_hits++;
}

typedef struct VpPrCFocusRefocus_ {
    LnvNode target;
    bool fired;
} VpPrCFocusRefocus_;

static void prC_focus_lost_refocus_cb_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    VpPrCFocusRefocus_ *fr = (VpPrCFocusRefocus_ *)user;
    (void)ev;
    if (!fr->fired) {
        fr->fired = true;
        (void)lnv_node_focus(ui, fr->target, LNV_FOCUS_PROGRAM);
    }
}

static void test_vp_prC_pointer_down_reentrancy(void)
{
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvUiDesc ud = lnv_ui_desc_default();
    VpHostState_ hs;
    LnvUiHostServices host;
    LnvNode main_btn, vp_a_root, vp_a_btn, vp_b_root, vp_b_btn;
    LnvUiViewportMetrics m = lnv_ui_viewport_metrics_default();
    LnvViewportId vp_a = LNV_VIEWPORT_MAIN, vp_b = LNV_VIEWPORT_MAIN;
    VpPrCHook_ hk_a, hk_b;
    LnvEvent ev;
    uint32_t i;

    memset(&hs, 0, sizeof(hs));
    host = vp_make_host_(&hs);
    ud.host = &host;
    m.width = 160.0f;
    m.height = 120.0f;
    m.content_scale = 1.0f;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, &ud, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);

    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_BUTTON, &main_btn) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(ui, main_btn, LNV_PROP_WIDTH, lnv_length_dp(100.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, main_btn, LNV_PROP_HEIGHT, lnv_length_dp(40.0f)));
    LNV_REQUIRE(lnv_node_append(ui, lnv_ui_root(ui), main_btn) == LNV_OK);

    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COLUMN, &vp_a_root) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_BUTTON, &vp_a_btn) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(ui, vp_a_btn, LNV_PROP_WIDTH, lnv_length_dp(100.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, vp_a_btn, LNV_PROP_HEIGHT, lnv_length_dp(40.0f)));
    LNV_REQUIRE(lnv_node_append(ui, vp_a_root, vp_a_btn) == LNV_OK);
    LNV_REQUIRE(lnv_ui_viewport_create_(ui, vp_a_root, "vp_a", lnv_rect(0, 0, 160, 120), &m, &vp_a) == LNV_OK);

    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COLUMN, &vp_b_root) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_BUTTON, &vp_b_btn) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(ui, vp_b_btn, LNV_PROP_WIDTH, lnv_length_dp(100.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, vp_b_btn, LNV_PROP_HEIGHT, lnv_length_dp(40.0f)));
    LNV_REQUIRE(lnv_node_append(ui, vp_b_root, vp_b_btn) == LNV_OK);
    LNV_REQUIRE(lnv_ui_viewport_create_(ui, vp_b_root, "vp_b", lnv_rect(0, 0, 160, 120), &m, &vp_b) == LNV_OK);

    memset(&hk_a, 0, sizeof(hk_a));
    hk_a.destroy_vp = vp_a;
    LNV_CHECK_OK(lnv_node_on(ui, main_btn, LNV_UI_EVENT_FOCUS_LOST, LNV_PHASE_BUBBLE, prC_destroy_vp_cb_, &hk_a, NULL));
    LNV_CHECK_OK(lnv_node_on(ui, vp_a_btn, LNV_UI_EVENT_POINTER_DOWN, LNV_PHASE_BUBBLE, prC_count_ptr_down_cb_, &hk_a, NULL));

    memset(&hk_b, 0, sizeof(hk_b));
    hk_b.destroy_vp = vp_b;
    LNV_CHECK_OK(lnv_node_on(ui, vp_b_btn, LNV_UI_EVENT_POINTER_ENTER, LNV_PHASE_BUBBLE, prC_destroy_vp_cb_, &hk_b, NULL));
    LNV_CHECK_OK(lnv_node_on(ui, vp_b_btn, LNV_UI_EVENT_POINTER_DOWN, LNV_PHASE_BUBBLE, prC_count_ptr_down_cb_, &hk_b, NULL));

    vp_step_frame_(ui, 300.0f, 200.0f, 1.0f, 16 * LNV_NS_PER_MS);
    LNV_CHECK_OK(lnv_node_focus(ui, main_btn, LNV_FOCUS_PROGRAM));

    /* Subcase A: FOCUS_LOST destroys vp_a during POINTER_DOWN -> abort press, no stuck PRESSED. */
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_POINTER_DOWN;
    ev.u.pointer.pointer_id = 1u;
    ev.u.pointer.button = LNV_BUTTON_LEFT;
    ev.u.pointer.x = 20.0f;
    ev.u.pointer.y = 20.0f;
    ev.timestamp_ns = 20 * LNV_NS_PER_MS;
    LNV_CHECK_OK(lnv_ui_push_event_viewport(ui, vp_a, &ev));
    vp_step_frame_(ui, 300.0f, 200.0f, 1.0f, 32 * LNV_NS_PER_MS);

    LNV_CHECK_EQ_U64(hk_a.fired, 1u);
    LNV_CHECK(!lnv_ui_viewport_exists_(ui, vp_a));
    LNV_CHECK_EQ_U64(hk_a.ptr_down_hits, 0u);
    LNV_CHECK((lnv_node_states(ui, vp_a_btn) & LNV_STATE_PRESSED) == 0u);
    LNV_CHECK(ui->active_viewport != vp_a);
    for (i = 0u; i < LNV_UI_MAX_ACTIVE_POINTERS; ++i) {
        LNV_CHECK(!(ui->pointers[i].active && ui->pointers[i].viewport == vp_a));
    }

    /* Subcase B: POINTER_ENTER (update_hover_) destroys vp_b during POINTER_DOWN -> abort press. */
    ev.timestamp_ns = 40 * LNV_NS_PER_MS;
    LNV_CHECK_OK(lnv_ui_push_event_viewport(ui, vp_b, &ev));
    vp_step_frame_(ui, 300.0f, 200.0f, 1.0f, 48 * LNV_NS_PER_MS);

    LNV_CHECK_EQ_U64(hk_b.fired, 1u);
    LNV_CHECK(!lnv_ui_viewport_exists_(ui, vp_b));
    LNV_CHECK_EQ_U64(hk_b.ptr_down_hits, 0u);
    LNV_CHECK((lnv_node_states(ui, vp_b_btn) & LNV_STATE_PRESSED) == 0u);
    LNV_CHECK(ui->active_viewport != vp_b);
    for (i = 0u; i < LNV_UI_MAX_ACTIVE_POINTERS; ++i) {
        LNV_CHECK(!(ui->pointers[i].active && ui->pointers[i].viewport == vp_b));
    }

    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

static bool prC_sticky_ime_event_(const LnvWidgetSelf *self, LnvUiEvent *ev)
{
    if (ev->type == LNV_UI_EVENT_FOCUS_GAINED) {
        lnv_widget_set_text_input(self, true, lnv_rect(4.0f, 4.0f, 2.0f, 16.0f));
        return true;
    }
    /* Intentionally do NOT call lnv_widget_set_text_input(false) on FOCUS_LOST. */
    return false;
}

static const LnvWidgetCallbacks g_prC_sticky_ime_cb_ = {
    (uint32_t)sizeof(LnvWidgetCallbacks),
    NULL, NULL, NULL, NULL, NULL, prC_sticky_ime_event_,
    NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL,
};

static void test_vp_prC_focus_lost_reentrant_ime(void)
{
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvUiDesc ud = lnv_ui_desc_default();
    VpHostState_ hs;
    LnvUiHostServices host;
    LnvNode main_btn, vp_a_root, tf1, tf2;
    LnvUiViewportMetrics m = lnv_ui_viewport_metrics_default();
    LnvViewportId vp_a = LNV_VIEWPORT_MAIN;
    VpPrCFocusRefocus_ fr;

    memset(&hs, 0, sizeof(hs));
    host = vp_make_host_(&hs);
    ud.host = &host;
    m.width = 200.0f;
    m.height = 120.0f;
    m.content_scale = 1.0f;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, &ud, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);

    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_BUTTON, &main_btn) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, lnv_ui_root(ui), main_btn) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COLUMN, &vp_a_root) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TEXT_FIELD, &tf1) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TEXT_FIELD, &tf2) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(ui, tf1, LNV_PROP_WIDTH, lnv_length_dp(120.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, tf1, LNV_PROP_HEIGHT, lnv_length_dp(28.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, tf2, LNV_PROP_WIDTH, lnv_length_dp(120.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, tf2, LNV_PROP_HEIGHT, lnv_length_dp(28.0f)));
    LNV_REQUIRE(lnv_node_append(ui, vp_a_root, tf1) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, vp_a_root, tf2) == LNV_OK);
    LNV_REQUIRE(lnv_ui_viewport_create_(ui, vp_a_root, "vp_a", lnv_rect(0, 0, 200, 120), &m, &vp_a) == LNV_OK);

    vp_step_frame_(ui, 300.0f, 200.0f, 1.0f, 16 * LNV_NS_PER_MS);
    LNV_CHECK_OK(lnv_node_focus(ui, tf1, LNV_FOCUS_PROGRAM));
    LNV_CHECK(lnv_ui_viewport_find_const_(ui, vp_a)->ime_active);
    LNV_CHECK(hs.ime_vp_last_vp == vp_a && hs.ime_vp_last_enabled);

    /* FOCUS_LOST on tf1 re-entrantly focuses tf2 in the same viewport vp_a;
     * outer cross-viewport focus move to main_btn must NOT turn off vp_a's new IME. */
    memset(&fr, 0, sizeof(fr));
    fr.target = tf2;
    LNV_CHECK_OK(lnv_node_on(ui, tf1, LNV_UI_EVENT_FOCUS_LOST, LNV_PHASE_BUBBLE, prC_focus_lost_refocus_cb_, &fr, NULL));
    LNV_CHECK_OK(lnv_node_focus(ui, main_btn, LNV_FOCUS_PROGRAM));

    LNV_CHECK(fr.fired);
    LNV_CHECK_EQ_U64(ui->focused_node.id, tf2.id);
    LNV_CHECK(lnv_ui_viewport_find_const_(ui, vp_a)->ime_active);
    LNV_CHECK(hs.ime_vp_last_vp == vp_a && hs.ime_vp_last_enabled);

    /* Subcase B (PR #336 review #3): custom editable control in vp_a leaves IME active on
     * FOCUS_LOST, and callback re-entrantly focuses a non-IME button in a 3rd viewport vp_b.
     * Outer lnv_node_focus must close vp_a's stale IME because !vp_a.ime_wanted. */
    {
        LnvWidgetClassDesc wd;
        LnvWidgetClassId sticky_cls = 0u;
        LnvNode sticky = {0u}, vp_b_root = {0u}, vp_b_btn = {0u};
        LnvViewportId vp_b = LNV_VIEWPORT_MAIN;
        VpPrCFocusRefocus_ fr2;

        memset(&wd, 0, sizeof(wd));
        wd.size = (uint32_t)sizeof(wd);
        wd.name = "PrCStickyIme";
        wd.base = "Control";
        wd.content = LNV_CONTENT_NONE;
        wd.semantic_role = LNV_ROLE_TEXT_FIELD;
        wd.focusable = true;
        wd.callbacks = &g_prC_sticky_ime_cb_;
        LNV_REQUIRE(lnv_ui_register_widget(ui, &wd, &sticky_cls) == LNV_OK);
        LNV_REQUIRE(lnv_node_create(ui, sticky_cls, &sticky) == LNV_OK);
        LNV_CHECK_OK(lnv_node_set_length(ui, sticky, LNV_PROP_WIDTH, lnv_length_dp(80.0f)));
        LNV_CHECK_OK(lnv_node_set_length(ui, sticky, LNV_PROP_HEIGHT, lnv_length_dp(24.0f)));
        LNV_REQUIRE(lnv_node_append(ui, vp_a_root, sticky) == LNV_OK);

        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COLUMN, &vp_b_root) == LNV_OK);
        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_BUTTON, &vp_b_btn) == LNV_OK);
        LNV_REQUIRE(lnv_node_append(ui, vp_b_root, vp_b_btn) == LNV_OK);
        LNV_REQUIRE(lnv_ui_viewport_create_(ui, vp_b_root, "vp_b", lnv_rect(220, 0, 200, 120), &m, &vp_b) == LNV_OK);

        vp_step_frame_(ui, 300.0f, 200.0f, 1.0f, 32 * LNV_NS_PER_MS);
        LNV_CHECK_OK(lnv_node_focus(ui, sticky, LNV_FOCUS_PROGRAM));
        LNV_CHECK(lnv_ui_viewport_find_const_(ui, vp_a)->ime_active);

        memset(&fr2, 0, sizeof(fr2));
        fr2.target = vp_b_btn;
        LNV_CHECK_OK(lnv_node_on(ui, sticky, LNV_UI_EVENT_FOCUS_LOST, 0u, prC_focus_lost_refocus_cb_, &fr2, NULL));
        LNV_CHECK_OK(lnv_node_focus(ui, main_btn, LNV_FOCUS_PROGRAM));

        LNV_CHECK(fr2.fired);
        LNV_CHECK_EQ_U64(ui->focused_node.id, vp_b_btn.id);
        LNV_CHECK(!lnv_ui_viewport_find_const_(ui, vp_a)->ime_active);
        LNV_CHECK(hs.ime_vp_last_vp == vp_a && !hs.ime_vp_last_enabled);
    }

    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

static void test_vp_prC_detach_finalize_ime_gen_and_hover(void)
{
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvUiDesc ud = lnv_ui_desc_default();
    VpHostState_ hs;
    LnvUiHostServices host;
    LnvNode main_btn, vp_a_root, vp_b_root, vp_b_btn;
    LnvUiViewportMetrics m = lnv_ui_viewport_metrics_default();
    LnvViewportId vp_a = LNV_VIEWPORT_MAIN, vp_b = LNV_VIEWPORT_MAIN;
    LnvUiViewportDetached_ det_a, det_b;
    uint64_t gen0;
    LnvEvent ev;

    memset(&hs, 0, sizeof(hs));
    memset(&g_prC_hook_, 0, sizeof(g_prC_hook_));
    host = vp_make_host_(&hs);
    host.create_floating_window = prC_create_float_;
    host.destroy_floating_window = prC_destroy_float_;
    ud.host = &host;
    m.width = 160.0f;
    m.height = 120.0f;
    m.content_scale = 1.0f;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, &ud, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);

    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_BUTTON, &main_btn) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(ui, main_btn, LNV_PROP_WIDTH, lnv_length_dp(100.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, main_btn, LNV_PROP_HEIGHT, lnv_length_dp(40.0f)));
    LNV_REQUIRE(lnv_node_append(ui, lnv_ui_root(ui), main_btn) == LNV_OK);

    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COLUMN, &vp_a_root) == LNV_OK);
    LNV_REQUIRE(lnv_ui_viewport_create_(ui, vp_a_root, "vp_a", lnv_rect(0, 0, 160, 120), &m, &vp_a) == LNV_OK);

    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COLUMN, &vp_b_root) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_BUTTON, &vp_b_btn) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(ui, vp_b_btn, LNV_PROP_WIDTH, lnv_length_dp(100.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, vp_b_btn, LNV_PROP_HEIGHT, lnv_length_dp(40.0f)));
    LNV_REQUIRE(lnv_node_append(ui, vp_b_root, vp_b_btn) == LNV_OK);
    LNV_REQUIRE(lnv_ui_viewport_create_(ui, vp_b_root, "vp_b", lnv_rect(0, 0, 160, 120), &m, &vp_b) == LNV_OK);

    vp_step_frame_(ui, 300.0f, 200.0f, 1.0f, 16 * LNV_NS_PER_MS);
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_POINTER_MOVE;
    ev.u.pointer.pointer_id = 1u;
    ev.u.pointer.x = 20.0f;
    ev.u.pointer.y = 20.0f;
    ev.timestamp_ns = 20 * LNV_NS_PER_MS;
    LNV_CHECK_OK(lnv_ui_push_event_viewport(ui, vp_b, &ev));
    vp_step_frame_(ui, 300.0f, 200.0f, 1.0f, 32 * LNV_NS_PER_MS);
    LNV_CHECK_EQ_U64(ui->hovered_node.id, vp_b_btn.id);

    gen0 = ui->ime_session_gen;
    LNV_CHECK(lnv_ui_viewport_detach_no_callbacks_(ui, vp_a, &det_a));
    LNV_CHECK(lnv_ui_viewport_detach_no_callbacks_(ui, vp_b, &det_b));
    LNV_CHECK_EQ_U64(ui->ime_session_gen, gen0 + 2u);

    g_prC_hook_.ui = ui;
    g_prC_hook_.trigger_destroy_win_id = det_a.host_win_id;
    g_prC_hook_.hover_node = main_btn;
    lnv_ui_viewport_finalize_detached_(ui, &det_a, true);
    lnv_ui_viewport_finalize_detached_(ui, &det_b, true);
    LNV_CHECK_EQ_U64(g_prC_hook_.fired, 1u);
    LNV_CHECK_EQ_U64(ui->hovered_node.id, main_btn.id);

    memset(&g_prC_hook_, 0, sizeof(g_prC_hook_));
    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

static void test_vp_prC_pointer_up_reentrancy(void)
{
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvUiDesc ud = lnv_ui_desc_default();
    VpHostState_ hs;
    LnvUiHostServices host;
    LnvNode main_btn, vp_a_root, vp_a_btn, new_btn, vp_c_root, vp_c_btn;
    LnvUiViewportMetrics m = lnv_ui_viewport_metrics_default();
    LnvViewportId vp_a = LNV_VIEWPORT_MAIN, vp_c = LNV_VIEWPORT_MAIN;
    VpPrCHook_ hk_up, hk_clk;
    LnvEvent ev;

    memset(&hs, 0, sizeof(hs));
    host = vp_make_host_(&hs);
    ud.host = &host;
    m.width = 160.0f;
    m.height = 120.0f;
    m.content_scale = 1.0f;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, &ud, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);

    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_BUTTON, &main_btn) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(ui, main_btn, LNV_PROP_WIDTH, lnv_length_dp(100.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, main_btn, LNV_PROP_HEIGHT, lnv_length_dp(40.0f)));
    LNV_REQUIRE(lnv_node_append(ui, lnv_ui_root(ui), main_btn) == LNV_OK);

    /* Subcase A: POINTER_UP destroys vp_a, creates new viewport, and reuses pointer slot 0. */
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COLUMN, &vp_a_root) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_BUTTON, &vp_a_btn) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(ui, vp_a_btn, LNV_PROP_WIDTH, lnv_length_dp(100.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, vp_a_btn, LNV_PROP_HEIGHT, lnv_length_dp(40.0f)));
    LNV_REQUIRE(lnv_node_append(ui, vp_a_root, vp_a_btn) == LNV_OK);
    LNV_REQUIRE(lnv_ui_viewport_create_(ui, vp_a_root, "vp_a", lnv_rect(0, 0, 160, 120), &m, &vp_a) == LNV_OK);

    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_BUTTON, &new_btn) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(ui, new_btn, LNV_PROP_WIDTH, lnv_length_dp(100.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, new_btn, LNV_PROP_HEIGHT, lnv_length_dp(40.0f)));

    memset(&hk_up, 0, sizeof(hk_up));
    hk_up.destroy_vp = vp_a;
    hk_up.create_on_up = true;
    hk_up.press_node = new_btn;
    LNV_CHECK_OK(lnv_node_on(ui, vp_a_btn, LNV_UI_EVENT_POINTER_UP, LNV_PHASE_BUBBLE, prC_destroy_vp_cb_, &hk_up, NULL));

    vp_step_frame_(ui, 300.0f, 200.0f, 1.0f, 16 * LNV_NS_PER_MS);
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_POINTER_DOWN;
    ev.u.pointer.pointer_id = 7u;
    ev.u.pointer.button = LNV_BUTTON_LEFT;
    ev.u.pointer.x = 10.0f;
    ev.u.pointer.y = 10.0f;
    ev.timestamp_ns = 20 * LNV_NS_PER_MS;
    LNV_CHECK_OK(lnv_ui_push_event_viewport(ui, vp_a, &ev));
    ev.type = LNV_EVENT_POINTER_UP;
    ev.timestamp_ns = 24 * LNV_NS_PER_MS;
    LNV_CHECK_OK(lnv_ui_push_event_viewport(ui, vp_a, &ev));
    vp_step_frame_(ui, 300.0f, 200.0f, 1.0f, 32 * LNV_NS_PER_MS);

    LNV_CHECK_EQ_U64(hk_up.fired, 1u);
    LNV_CHECK(!lnv_ui_viewport_exists_(ui, vp_a));
    LNV_CHECK(lnv_ui_viewport_exists_(ui, hk_up.create_vp));
    LNV_CHECK(ui->pointers[0].active && ui->pointers[0].viewport == hk_up.create_vp &&
              ui->pointers[0].capture_node.id == new_btn.id);

    /* Subcase B: CLICK destroys vp_c and hovers main_btn -> outer POINTER_UP must not clear hover. */
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COLUMN, &vp_c_root) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_BUTTON, &vp_c_btn) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(ui, vp_c_btn, LNV_PROP_WIDTH, lnv_length_dp(100.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, vp_c_btn, LNV_PROP_HEIGHT, lnv_length_dp(40.0f)));
    LNV_REQUIRE(lnv_node_append(ui, vp_c_root, vp_c_btn) == LNV_OK);
    LNV_REQUIRE(lnv_ui_viewport_create_(ui, vp_c_root, "vp_c", lnv_rect(0, 0, 160, 120), &m, &vp_c) == LNV_OK);

    memset(&hk_clk, 0, sizeof(hk_clk));
    hk_clk.destroy_vp = vp_c;
    hk_clk.hover_node = main_btn;
    LNV_CHECK_OK(lnv_node_on(ui, vp_c_btn, LNV_UI_EVENT_CLICK, LNV_PHASE_BUBBLE, prC_destroy_vp_cb_, &hk_clk, NULL));

    vp_step_frame_(ui, 300.0f, 200.0f, 1.0f, 80 * LNV_NS_PER_MS);
    ev.type = LNV_EVENT_POINTER_DOWN;
    ev.u.pointer.pointer_id = 8u;
    ev.timestamp_ns = 84 * LNV_NS_PER_MS;
    LNV_CHECK_OK(lnv_ui_push_event_viewport(ui, vp_c, &ev));
    ev.type = LNV_EVENT_POINTER_UP;
    ev.timestamp_ns = 88 * LNV_NS_PER_MS;
    LNV_CHECK_OK(lnv_ui_push_event_viewport(ui, vp_c, &ev));
    vp_step_frame_(ui, 300.0f, 200.0f, 1.0f, 96 * LNV_NS_PER_MS);

    LNV_CHECK_EQ_U64(hk_clk.fired, 1u);
    LNV_CHECK(!lnv_ui_viewport_exists_(ui, vp_c));
    LNV_CHECK_EQ_U64(ui->hovered_node.id, main_btn.id);

    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

static void test_vp_prC_node_destroy_wide_fanout_teardown(void)
{
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvUiDesc ud = lnv_ui_desc_default();
    VpHostState_ hs;
    LnvUiHostServices host;
    LnvNode holder, first_child = {0u}, last_child = {0u}, leaf = {0u};
    LnvUiViewportMetrics m = lnv_ui_viewport_metrics_default();
    LnvViewportId vp = LNV_VIEWPORT_MAIN;
    uint32_t i;

    memset(&hs, 0, sizeof(hs));
    memset(&g_prC_hook_, 0, sizeof(g_prC_hook_));
    host = vp_make_host_(&hs);
    host.create_floating_window = prC_create_float_;
    host.destroy_floating_window = prC_destroy_float_;
    ud.host = &host;
    m.width = 120.0f;
    m.height = 80.0f;
    m.content_scale = 1.0f;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, &ud, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);

    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COLUMN, &holder) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, lnv_ui_root(ui), holder) == LNV_OK);
    for (i = 0u; i < 275u; ++i) {
        LnvNode ch = {0u};
        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PANEL, &ch) == LNV_OK);
        LNV_REQUIRE(lnv_node_append(ui, holder, ch) == LNV_OK);
        if (i == 0u) first_child = ch;
        if (i == 274u) last_child = ch;
    }
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PANEL, &leaf) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, last_child, leaf) == LNV_OK);

    LNV_REQUIRE(lnv_ui_viewport_create_(ui, first_child, "vp_first", lnv_rect(0, 0, 120, 80), &m, &vp) == LNV_OK);
    g_prC_hook_.ui = ui;
    g_prC_hook_.trigger_destroy_win_id = hs.last_created_win_id;
    g_prC_hook_.check_a = last_child;
    g_prC_hook_.check_b = leaf;

    lnv_node_destroy(ui, holder);
    LNV_CHECK_EQ_U64(g_prC_hook_.fired, 1u);
    LNV_CHECK(g_prC_hook_.check_a_teardown);
    LNV_CHECK(g_prC_hook_.check_b_teardown);
    LNV_CHECK_EQ_INT(g_prC_hook_.retry_res, LNV_ERR_PRECONDITION);

    memset(&g_prC_hook_, 0, sizeof(g_prC_hook_));
    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

/* KI-1116: secondary viewport dirty bits must be cleared after lnv_ui_update so an idle
 * floating auxiliary window stops triggering lnv_ui_needs_frame on every loop iteration. */
static void test_ki1116_viewport_dirty_cleared_after_update(void)
{
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvNode vp_root = {0u}, child = {0u};
    LnvUiViewportMetrics m = lnv_ui_viewport_metrics_default();
    LnvViewportId vp = LNV_VIEWPORT_MAIN;
    int64_t dl = INT64_MAX;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COLUMN, &vp_root) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PANEL, &child) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, vp_root, child) == LNV_OK);

    m.width = 200.0f;
    m.height = 120.0f;
    m.content_scale = 1.0f;
    LNV_REQUIRE(lnv_ui_viewport_create_(ui, vp_root, "KI1116", lnv_rect(0, 0, 200, 120), &m, &vp) == LNV_OK);
    LNV_CHECK(lnv_ui_needs_frame(ui, &dl));

    vp_step_frame_(ui, 300.0f, 200.0f, 1.0f, 16 * LNV_NS_PER_MS);
    LNV_CHECK(!lnv_ui_needs_frame(ui, &dl));

    /* Dirtying a node inside the secondary viewport triggers a frame, then clears cleanly. */
    LNV_CHECK_OK(lnv_node_set_length(ui, child, LNV_PROP_WIDTH, lnv_length_dp(80.0f)));
    LNV_CHECK(lnv_ui_needs_frame(ui, &dl));
    vp_step_frame_(ui, 300.0f, 200.0f, 1.0f, 32 * LNV_NS_PER_MS);
    LNV_CHECK(!lnv_ui_needs_frame(ui, &dl));

    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

/* ==== Popup layout order, scale re-measure, viewport root rejection & anchor destroy ======= */

static uint32_t g_vp_pop_measures_ = 0u;

static LnvMeasureResult vp_pop_count_measure_(const LnvWidgetSelf *self, LnvConstraints c)
{
    LnvMeasureResult m;
    LNV_UNUSED(self);
    LNV_UNUSED(c);
    g_vp_pop_measures_++;
    m.size = lnv_vec2(33.3f, 21.7f);
    m.baseline = NAN;
    return m;
}

static LnvWidgetClassId vp_pop_register_counter_(LnvUi *ui)
{
    static LnvWidgetCallbacks cb;
    LnvWidgetClassDesc d;
    LnvWidgetClassId id = 0u;
    cb = lnv_widget_callbacks_init();
    cb.measure = vp_pop_count_measure_;
    memset(&d, 0, sizeof(d));
    d.size = (uint32_t)sizeof(d);
    d.name = "VpPopupCountMeasure";
    d.callbacks = &cb;
    LNV_CHECK_OK(lnv_ui_register_widget(ui, &d, &id));
    return id;
}

static void test_popup_in_viewport_tracks_anchor(void)
{
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvNode ab = {0u}, an = {0u}, pop = {0u};
    LnvValue mv;
    LnvUiViewportMetrics m = lnv_ui_viewport_metrics_default();
    LnvViewportId vp = LNV_VIEWPORT_MAIN;
    LnvPopupDesc pd = lnv_popup_desc_default();
    LnvWidgetClassId cls;
    LnvRect a, b, a2, b2;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);
    cls = vp_pop_register_counter_(ui);

    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_ABSOLUTE, &ab) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), ab));
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PANEL, &an) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(ui, an, LNV_PROP_WIDTH, lnv_length_dp(40.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, an, LNV_PROP_HEIGHT, lnv_length_dp(20.0f)));
    memset(&mv, 0, sizeof(mv));
    mv.type = LNV_VALUE_THICKNESS;
    mv.u.thickness.left = 200.0f;
    mv.u.thickness.top = 100.0f;
    LNV_CHECK_OK(lnv_node_set(ui, an, LNV_PROP_MARGIN, &mv));
    LNV_CHECK_OK(lnv_node_append(ui, ab, an));

    m.width = 400.0f;
    m.height = 300.0f;
    m.content_scale = 1.0f;
    LNV_CHECK_OK(lnv_ui_viewport_create_(ui, ab, "VP", lnv_rect(0, 0, 400, 300), &m, &vp));

    LNV_REQUIRE(lnv_node_create(ui, cls, &pop) == LNV_OK);
    pd.content = pop;
    pd.anchor = an;
    pd.placement = LNV_POPUP_BELOW;
    LNV_CHECK_OK(lnv_ui_open_popup(ui, &pd));

    vp_step_frame_(ui, 400.0f, 300.0f, 1.0f, 16 * LNV_NS_PER_MS);
    a = lnv_node_window_bounds(ui, an);
    b = lnv_node_window_bounds(ui, pop);
    LNV_CHECK_NEAR(b.x, a.x, 1.0f);
    LNV_CHECK_NEAR(b.y, a.y + a.h, 1.0f);

    LNV_CHECK_OK(lnv_node_set_length(ui, an, LNV_PROP_HEIGHT, lnv_length_dp(60.0f)));
    vp_step_frame_(ui, 400.0f, 300.0f, 1.0f, 32 * LNV_NS_PER_MS);
    a2 = lnv_node_window_bounds(ui, an);
    b2 = lnv_node_window_bounds(ui, pop);
    LNV_CHECK_NEAR(b2.y, a2.y + a2.h, 1.0f);

    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

static void test_popup_remeasures_on_scale_change(void)
{
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvNode col = {0u}, in_tree = {0u}, pop = {0u};
    LnvPopupDesc pd = lnv_popup_desc_default();
    LnvWidgetClassId cls;
    uint32_t before;
    LnvRect r2;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);
    cls = vp_pop_register_counter_(ui);

    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COLUMN, &col) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), col));
    LNV_REQUIRE(lnv_node_create(ui, cls, &in_tree) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(ui, col, in_tree));

    LNV_REQUIRE(lnv_node_create(ui, cls, &pop) == LNV_OK);
    pd.content = pop;
    pd.placement = LNV_POPUP_CENTER;
    LNV_CHECK_OK(lnv_ui_open_popup(ui, &pd));

    g_vp_pop_measures_ = 0u;
    vp_step_frame_(ui, 400.0f, 300.0f, 1.0f, 16 * LNV_NS_PER_MS);
    before = g_vp_pop_measures_;
    vp_step_frame_(ui, 400.0f, 300.0f, 1.5f, 32 * LNV_NS_PER_MS);
    r2 = lnv_node_window_bounds(ui, pop);
    LNV_CHECK_EQ_U64(g_vp_pop_measures_ - before, 2u);
    LNV_CHECK_NEAR(r2.w * 1.5f, roundf(r2.w * 1.5f), 0.01f);
    LNV_CHECK_NEAR(r2.x * 1.5f, roundf(r2.x * 1.5f), 0.01f);

    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

static void test_popup_rejects_viewport_root(void)
{
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvNode vr1 = {0u}, vr2 = {0u};
    LnvUiViewportMetrics m = lnv_ui_viewport_metrics_default();
    LnvViewportId vp1 = LNV_VIEWPORT_MAIN, vp2 = LNV_VIEWPORT_MAIN;
    LnvPopupDesc pd = lnv_popup_desc_default();

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_ABSOLUTE, &vr1) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), vr1));
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_ABSOLUTE, &vr2) == LNV_OK);

    m.width = 200.0f;
    m.height = 160.0f;
    m.content_scale = 1.0f;
    LNV_CHECK_OK(lnv_ui_viewport_create_(ui, vr1, "VP1", lnv_rect(0, 0, 200, 160), &m, &vp1));
    LNV_CHECK_OK(lnv_ui_viewport_create_(ui, vr2, "VP2", lnv_rect(0, 0, 200, 160), &m, &vp2));

    pd.content = vr1;
    LNV_CHECK_EQ_INT(lnv_ui_open_popup(ui, &pd), LNV_ERR_PRECONDITION);
    pd.content = vr2;
    LNV_CHECK_EQ_INT(lnv_ui_open_popup(ui, &pd), LNV_ERR_PRECONDITION);

    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

static void test_popup_anchor_destroyed_keeps_viewport_dir(void)
{
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvNode vr = {0u}, an = {0u}, pop = {0u};
    LnvUiViewportMetrics m = lnv_ui_viewport_metrics_default();
    LnvViewportId vp = LNV_VIEWPORT_MAIN;
    LnvPopupDesc pd = lnv_popup_desc_default();
    LnvValue v;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);

    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_ABSOLUTE, &vr) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), vr));
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PANEL, &an) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(ui, vr, an));
    m.width = 400.0f;
    m.height = 300.0f;
    m.content_scale = 1.0f;
    LNV_CHECK_OK(lnv_ui_viewport_create_(ui, vr, "VP", lnv_rect(0, 0, 400, 300), &m, &vp));
    LNV_CHECK_OK(lnv_node_set_enum(ui, vr, LNV_PROP_DIRECTION, 2u));

    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PANEL, &pop) == LNV_OK);
    pd.content = pop;
    pd.anchor = an;
    LNV_CHECK_OK(lnv_ui_open_popup(ui, &pd));
    vp_step_frame_(ui, 400.0f, 300.0f, 1.0f, 16 * LNV_NS_PER_MS);

    LNV_CHECK_OK(lnv_node_get(ui, pop, LNV_PROP_DIRECTION, &v));
    LNV_CHECK_EQ_U64(v.u.bits, 2u);
    lnv_node_destroy(ui, an);
    vp_step_frame_(ui, 400.0f, 300.0f, 1.0f, 32 * LNV_NS_PER_MS);
    LNV_CHECK_OK(lnv_node_get(ui, pop, LNV_PROP_DIRECTION, &v));
    LNV_CHECK_EQ_U64(v.u.bits, 2u);

    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

typedef struct PopBlurDestroyCtx_ {
    LnvNode victim;
    uint32_t calls;
    uint32_t depth_seen;
} PopBlurDestroyCtx_;

static void pop_blur_destroy_cb_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    PopBlurDestroyCtx_ *b = (PopBlurDestroyCtx_ *)user;
    LNV_UNUSED(ev);
    b->calls++;
    b->depth_seen = ui->callback_depth;
    lnv_node_destroy(ui, b->victim);
}

static void test_popup_close_focus_lost_destroys_content(void)
{
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvNode panel = {0u}, tf = {0u};
    LnvPopupDesc pd = lnv_popup_desc_default();
    PopBlurDestroyCtx_ b;

    memset(&b, 0, sizeof(b));
    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PANEL, &panel) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TEXT_FIELD, &tf) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(ui, panel, tf));
    pd.content = panel;
    pd.flags = LNV_POPUP_LIGHT_DISMISS;
    LNV_CHECK_OK(lnv_ui_open_popup(ui, &pd));
    vp_step_frame_(ui, 400.0f, 300.0f, 1.0f, 16 * LNV_NS_PER_MS);
    LNV_CHECK_OK(lnv_node_focus(ui, tf, LNV_FOCUS_PROGRAM));
    b.victim = panel;
    LNV_CHECK_OK(lnv_node_on(ui, tf, LNV_UI_EVENT_FOCUS_LOST, 0u, pop_blur_destroy_cb_, &b, NULL));
    lnv_ui_close_popup(ui, panel);
    LNV_CHECK_EQ_U64(b.calls, 1u);
    LNV_CHECK(b.depth_seen > 0u);
    LNV_CHECK(!lnv_node_is_valid(ui, panel));
    vp_step_frame_(ui, 400.0f, 300.0f, 1.0f, 32 * LNV_NS_PER_MS);

    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

static void test_shared_grid_converges_in_popup_and_viewport(void)
{
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvNode g_main = {0u}, c_main = {0u}, c_main2 = {0u}, g_pop = {0u}, c_pop = {0u};
    LnvGridTrack cols[2];
    LnvValue tv;
    LnvPopupDesc pd = lnv_popup_desc_default();

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);

    memset(cols, 0, sizeof(cols));
    cols[0].size = lnv_length_auto();
    cols[0].min_size = 0.0f;
    cols[0].max_size = INFINITY;
    cols[0].shared_group = "shared_col_vp";
    cols[1].size = lnv_length_auto();
    cols[1].min_size = 0.0f;
    cols[1].max_size = INFINITY;
    memset(&tv, 0, sizeof(tv));
    tv.type = LNV_VALUE_TRACKS;
    tv.u.tracks.items = cols;
    tv.u.tracks.count = 2u;

    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_GRID, &g_main) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set(ui, g_main, LNV_PROP_COLUMNS, &tv));
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PANEL, &c_main) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(ui, c_main, LNV_PROP_WIDTH, lnv_length_dp(40.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, c_main, LNV_PROP_HEIGHT, lnv_length_dp(20.0f)));
    LNV_CHECK_OK(lnv_node_append(ui, g_main, c_main));
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PANEL, &c_main2) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_int(ui, c_main2, LNV_PROP_GRID_COLUMN, 1));
    LNV_CHECK_OK(lnv_node_set_length(ui, c_main2, LNV_PROP_WIDTH, lnv_length_dp(20.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, c_main2, LNV_PROP_HEIGHT, lnv_length_dp(20.0f)));
    LNV_CHECK_OK(lnv_node_append(ui, g_main, c_main2));
    LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), g_main));

    tv.u.tracks.count = 1u;
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_GRID, &g_pop) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set(ui, g_pop, LNV_PROP_COLUMNS, &tv));
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PANEL, &c_pop) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(ui, c_pop, LNV_PROP_WIDTH, lnv_length_dp(120.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, c_pop, LNV_PROP_HEIGHT, lnv_length_dp(20.0f)));
    LNV_CHECK_OK(lnv_node_append(ui, g_pop, c_pop));
    pd.content = g_pop;
    pd.placement = LNV_POPUP_CENTER;
    LNV_CHECK_OK(lnv_ui_open_popup(ui, &pd));

    vp_step_frame_(ui, 400.0f, 300.0f, 1.0f, 16 * LNV_NS_PER_MS);
    LNV_CHECK_NEAR(lnv_node_bounds(ui, c_main2).x, 120.0f, 1.0f);
    /* Widening the popup grid child must re-invalidate the main-tree grid sharing the group. */
    LNV_CHECK_OK(lnv_node_set_length(ui, c_pop, LNV_PROP_WIDTH, lnv_length_dp(160.0f)));
    vp_step_frame_(ui, 400.0f, 300.0f, 1.0f, 32 * LNV_NS_PER_MS);
    LNV_CHECK_NEAR(lnv_node_bounds(ui, c_main2).x, 160.0f, 1.0f);
    /* Dirtying ONLY the main grid must still keep the popup grid's 160dp width after reset. */
    LNV_CHECK_OK(lnv_node_set_length(ui, c_main, LNV_PROP_WIDTH, lnv_length_dp(50.0f)));
    vp_step_frame_(ui, 400.0f, 300.0f, 1.0f, 48 * LNV_NS_PER_MS);
    LNV_CHECK_NEAR(lnv_node_bounds(ui, c_main2).x, 160.0f, 1.0f);
    /* Without the popup the column is as wide as the main grid needs, whether the popup is closed or destroyed. */
    lnv_ui_close_popup(ui, g_pop);
    vp_step_frame_(ui, 400.0f, 300.0f, 1.0f, 64 * LNV_NS_PER_MS);
    LNV_CHECK_NEAR(lnv_node_bounds(ui, c_main2).x, 50.0f, 1.0f);
    LNV_CHECK_OK(lnv_ui_open_popup(ui, &pd));
    vp_step_frame_(ui, 400.0f, 300.0f, 1.0f, 80 * LNV_NS_PER_MS);
    LNV_CHECK_NEAR(lnv_node_bounds(ui, c_main2).x, 160.0f, 1.0f);
    lnv_node_destroy(ui, g_pop);
    vp_step_frame_(ui, 400.0f, 300.0f, 1.0f, 96 * LNV_NS_PER_MS);
    LNV_CHECK_NEAR(lnv_node_bounds(ui, c_main2).x, 50.0f, 1.0f);

    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

/* What waits for a size asks for no frames meanwhile: the main tree and its popups before the first lnv_ui_begin_frame, with a
 * viewport that has its size already. */
static void test_vp_without_a_main_frame(void)
{
    LnvContext *ctx = NULL;
    LnvUiDesc ud = lnv_ui_desc_default();
    LnvUiViewportMetrics m = lnv_ui_viewport_metrics_default();
    LnvPopupDesc pd = lnv_popup_desc_default();
    LnvUiHostServices host;
    VpHostState_ hs;
    LnvUi *ui = NULL;
    LnvNode panel = {0u}, content = {0u};
    LnvViewportId vp = LNV_VIEWPORT_MAIN;
    int pass, i;
    memset(&hs, 0, sizeof(hs));
    host = vp_make_host_(&hs);
    ud.host = &host;
    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, &ud, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_PANEL, &content));
    LNV_CHECK_OK(lnv_node_set_length(ui, content, LNV_PROP_HEIGHT, lnv_length_dp(30.0f)));
    pd.content = content;
    LNV_CHECK_OK(lnv_ui_open_popup(ui, &pd));
    for (pass = 0; pass < 2; ++pass) { /* with nothing to lay out, and with a viewport */
        for (i = 0; i < 4; ++i) LNV_CHECK_OK(lnv_ui_update(ui));
        LNV_CHECK(!lnv_ui_needs_frame(ui, NULL));
        if (pass == 1) break;
        LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_PANEL, &panel));
        LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), panel));
        m.width = 200.0f;
        m.height = 100.0f;
        LNV_CHECK_OK(lnv_ui_viewport_create_(ui, panel, "First", lnv_rect(0.0f, 0.0f, 200.0f, 100.0f), &m, &vp));
    }
    LNV_CHECK_NEAR(lnv_node_bounds(ui, panel).w, 200.0f, 0.01f);
    LNV_CHECK_NEAR(lnv_node_bounds(ui, content).h, 0.0f, 0.01f);
    vp_step_frame_(ui, 400.0f, 300.0f, 1.0f, 16 * LNV_NS_PER_MS);
    LNV_CHECK_NEAR(lnv_node_bounds(ui, content).h, 30.0f, 0.01f);
    vp_step_frame_(ui, 400.0f, 300.0f, 1.0f, 32 * LNV_NS_PER_MS);
    LNV_CHECK(!lnv_ui_needs_frame(ui, NULL));
    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

typedef struct VpSubDestroyLog_ {
    LnvSemanticEventV2 evs[16];
    uint32_t count;
} VpSubDestroyLog_;

static void vp_sub_destroy_obs_(LnvUi *ui, const LnvSemanticEventV2 *events, uint32_t count, void *user)
{
    VpSubDestroyLog_ *log = (VpSubDestroyLog_ *)user;
    uint32_t i;
    (void)ui;
    for (i = 0u; i < count; ++i) {
        if (events[i].base.kind == LNV_SEM_EVENT_NODE_DESTROYED && log->count < 16u) {
            log->evs[log->count++] = events[i];
        }
    }
}

static struct {
    LnvNode rescue_target;
    bool armed;
    bool tried;
    LnvResult append_res;
    LnvResult detach_res;
} g_vp_sub_rescue_;

static uint32_t vp_sub_vparts_(const LnvWidgetSelf *self, uint32_t *out_ids, uint32_t max)
{
    if (g_vp_sub_rescue_.armed && !g_vp_sub_rescue_.tried) {
        g_vp_sub_rescue_.tried = true;
        g_vp_sub_rescue_.append_res = lnv_node_append(self->ui, lnv_ui_root(self->ui), g_vp_sub_rescue_.rescue_target);
        g_vp_sub_rescue_.detach_res = lnv_node_detach(self->ui, g_vp_sub_rescue_.rescue_target);
    }
    if (out_ids != NULL && max > 0u) out_ids[0] = 1u;
    return 1u;
}

/* KI-1265: Destroying a subtree must notify NODE_DESTROYED for all descendants before unlinking or marking
 * DESTROYING so descendant events keep their pre-destroy parent_id and owning secondary viewport, while
 * callbacks still cannot detach or reparent any tearing-down descendant. */
static void test_vp_destroy_subtree_descendant_semantics(void)
{
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvWidgetClassDesc wd;
    LnvWidgetCallbacks cb;
    LnvWidgetClassId wcls = 0u;
    LnvNode vp_root = {0u}, p = {0u}, c = {0u}, w = {0u}, d = {0u};
    LnvViewportId vp2 = LNV_VIEWPORT_MAIN;
    LnvUiViewportMetrics m2 = lnv_ui_viewport_metrics_default();
    VpSubDestroyLog_ log;
    uint32_t cnt_p = 0u, cnt_c = 0u, cnt_w = 0u, cnt_wv = 0u, cnt_d = 0u;
    uint32_t i;

    cd.flags |= LNV_CONTEXT_CHECK_THREAD;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);

    memset(&g_vp_sub_rescue_, 0, sizeof(g_vp_sub_rescue_));
    cb = lnv_widget_callbacks_init();
    cb.semantic_virtual_children = vp_sub_vparts_;
    wd = lnv_widget_class_desc_default();
    wd.name = "VpSubParts";
    wd.callbacks = &cb;
    LNV_REQUIRE(lnv_ui_register_widget(ui, &wd, &wcls) == LNV_OK);

    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COLUMN, &vp_root) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COLUMN, &p) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_BUTTON, &c) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, wcls, &w) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_BUTTON, &d) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_string(ui, vp_root, LNV_PROP_ACCESSIBLE_NAME, "VpRoot"));
    LNV_CHECK_OK(lnv_node_set_string(ui, p, LNV_PROP_ACCESSIBLE_NAME, "SubPanel"));
    LNV_CHECK_OK(lnv_node_set_string(ui, c, LNV_PROP_TEXT, "SubBtn"));
    LNV_CHECK_OK(lnv_node_set_string(ui, d, LNV_PROP_TEXT, "SiblingBtn"));

    LNV_REQUIRE(lnv_node_append(ui, lnv_ui_root(ui), vp_root) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, vp_root, p) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, p, c) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, p, w) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, vp_root, d) == LNV_OK);

    m2.width = 200.0f;
    m2.height = 120.0f;
    m2.content_scale = 1.0f;
    LNV_REQUIRE(lnv_ui_viewport_create_(ui, vp_root, "SubVP", lnv_rect(0, 0, 200, 120), &m2, &vp2) == LNV_OK);
    vp_step_frame_(ui, 300.0f, 200.0f, 1.0f, 16 * LNV_NS_PER_MS);

    memset(&log, 0, sizeof(log));
    LNV_REQUIRE(lnv_ui_set_semantic_observer_v2(ui, vp_sub_destroy_obs_, &log) == LNV_OK);

    /* Destroy subtree P inside secondary viewport vp2; callback tries to rescue C and must fail. */
    g_vp_sub_rescue_.rescue_target = c;
    g_vp_sub_rescue_.armed = true;
    lnv_node_destroy(ui, p);
    vp_step_frame_(ui, 300.0f, 200.0f, 1.0f, 32 * LNV_NS_PER_MS);

    LNV_CHECK(g_vp_sub_rescue_.tried);
    LNV_CHECK_EQ_INT(g_vp_sub_rescue_.append_res, LNV_ERR_STALE_HANDLE);
    LNV_CHECK_EQ_INT(g_vp_sub_rescue_.detach_res, LNV_ERR_STALE_HANDLE);
    for (i = 0u; i < log.count; ++i) {
        const LnvSemanticEventV2 *e = &log.evs[i];
        if (e->base.id.node.id == p.id && e->base.id.sub_id == 0u) {
            cnt_p++;
            LNV_CHECK_EQ_U64(e->viewport, vp2);
            LNV_CHECK_EQ_U64(e->base.parent_id.node.id, vp_root.id);
        } else if (e->base.id.node.id == c.id && e->base.id.sub_id == 0u) {
            cnt_c++;
            LNV_CHECK_EQ_U64(e->viewport, vp2);
            LNV_CHECK_EQ_U64(e->base.parent_id.node.id, p.id);
        } else if (e->base.id.node.id == w.id && e->base.id.sub_id == 0u) {
            cnt_w++;
            LNV_CHECK_EQ_U64(e->viewport, vp2);
            LNV_CHECK_EQ_U64(e->base.parent_id.node.id, p.id);
        } else if (e->base.id.node.id == w.id && e->base.id.sub_id == 1u) {
            cnt_wv++;
            LNV_CHECK_EQ_U64(e->viewport, vp2);
            LNV_CHECK_EQ_U64(e->base.parent_id.node.id, w.id);
        }
    }
    LNV_CHECK_EQ_U64(cnt_p, 1u);
    LNV_CHECK_EQ_U64(cnt_c, 1u);
    LNV_CHECK_EQ_U64(cnt_w, 1u);
    LNV_CHECK_EQ_U64(cnt_wv, 1u);

    /* Destroy the secondary viewport root itself: remaining child D must also keep vp2 and parent vp_root. */
    log.count = 0u;
    lnv_node_destroy(ui, vp_root);
    vp_step_frame_(ui, 300.0f, 200.0f, 1.0f, 48 * LNV_NS_PER_MS);
    for (i = 0u; i < log.count; ++i) {
        const LnvSemanticEventV2 *e = &log.evs[i];
        if (e->base.id.node.id == d.id && e->base.id.sub_id == 0u) {
            cnt_d++;
            LNV_CHECK_EQ_U64(e->viewport, vp2);
            LNV_CHECK_EQ_U64(e->base.parent_id.node.id, vp_root.id);
        }
    }
    LNV_CHECK_EQ_U64(cnt_d, 1u);

    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

LNV_TEST_SUITE(ui_viewports) = {
    {"ui.viewports.without_a_main_frame", test_vp_without_a_main_frame},
    {"ui.viewports.lifecycle_cap_and_node_destroy", test_vp_lifecycle_cap_and_node_destroy},
    {"ui.viewports.mixed_dpi_layout_and_exclusion", test_vp_mixed_dpi_layout_and_exclusion},
    {"ui.viewports.input_routing_focus_and_tab_scoping", test_vp_input_routing_focus_and_tab_scoping},
    {"ui.viewports.host_failure_rollback_and_reentrancy", test_vp_host_failure_rollback_and_reentrancy},
    {"ui.viewports.ime_routing_and_legacy_host_compat", test_vp_ime_routing_and_legacy_host_compat},
    {"ui.viewports.semantics_and_v2_observer", test_vp_semantics_and_v2_observer},
    {"ui.viewports.reentrant_create_unique_ids_and_pair_validation", test_vp_reentrant_create_unique_ids_and_pair_validation},
    {"ui.viewports.teardown_reentrancy_and_ancestor_nesting", test_vp_teardown_reentrancy_and_ancestor_nesting},
    {"ui.viewports.pointer_capture_and_popup_isolation", test_vp_pointer_capture_and_popup_isolation},
    {"ui.viewports.set_metrics_immutable_during_layout", test_vp_set_metrics_immutable_during_layout},
    {"ui.viewports.popup_viewport_ownership_focus_ime_and_escape", test_vp_popup_viewport_ownership_focus_ime_and_escape},
    {"ui.viewports.destroy_reentrant_focus_transfer_to_c", test_vp_destroy_reentrant_focus_transfer_to_c},
    {"ui.viewports.window_focus_gained_same_active_no_spurious_focus", test_vp_window_focus_gained_same_active_no_spurious_focus},
    {"ui.viewports.stale_text_input_root_and_cross_viewport_drop", test_vp_stale_text_input_root_and_cross_viewport_drop},
    {"ui.viewports.prC_pointer_down_reentrancy", test_vp_prC_pointer_down_reentrancy},
    {"ui.viewports.prC_focus_lost_reentrant_ime", test_vp_prC_focus_lost_reentrant_ime},
    {"ui.viewports.prC_detach_finalize_ime_gen_and_hover", test_vp_prC_detach_finalize_ime_gen_and_hover},
    {"ui.viewports.prC_pointer_up_reentrancy", test_vp_prC_pointer_up_reentrancy},
    {"ui.viewports.prC_node_destroy_wide_fanout_teardown", test_vp_prC_node_destroy_wide_fanout_teardown},
    {"ui.viewports.ki1116_viewport_dirty_cleared_after_update", test_ki1116_viewport_dirty_cleared_after_update},
    {"ui.viewports.popup_in_viewport_tracks_anchor", test_popup_in_viewport_tracks_anchor},
    {"ui.viewports.popup_remeasures_on_scale_change", test_popup_remeasures_on_scale_change},
    {"ui.viewports.popup_rejects_viewport_root", test_popup_rejects_viewport_root},
    {"ui.viewports.popup_anchor_destroyed_keeps_viewport_dir", test_popup_anchor_destroyed_keeps_viewport_dir},
    {"ui.viewports.popup_close_focus_lost_destroys_content", test_popup_close_focus_lost_destroys_content},
    {"ui.viewports.shared_grid_converges_in_popup_and_viewport", test_shared_grid_converges_in_popup_and_viewport},
    {"ui.viewports.destroy_subtree_descendant_semantics", test_vp_destroy_subtree_descendant_semantics},
};
LNV_TEST_SUITE_COUNT(ui_viewports);
