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

LNV_TEST_SUITE(ui_viewports) = {
    {"ui.viewports.lifecycle_cap_and_node_destroy", test_vp_lifecycle_cap_and_node_destroy},
    {"ui.viewports.mixed_dpi_layout_and_exclusion", test_vp_mixed_dpi_layout_and_exclusion},
    {"ui.viewports.input_routing_focus_and_tab_scoping", test_vp_input_routing_focus_and_tab_scoping},
    {"ui.viewports.host_failure_rollback_and_reentrancy", test_vp_host_failure_rollback_and_reentrancy},
    {"ui.viewports.ime_routing_and_legacy_host_compat", test_vp_ime_routing_and_legacy_host_compat},
    {"ui.viewports.semantics_and_v2_observer", test_vp_semantics_and_v2_observer},
};
LNV_TEST_SUITE_COUNT(ui_viewports);
