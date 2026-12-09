/*
 * Lunivect UI - Phase 2 basic display & action widget tests: Panel, Window, Text, Icon, Button
 * (T2-UI-02 PR 1, RFC-0011 §6, §13).
 * SPDX-License-Identifier: MIT
 */
#include "lnv_test.h"
#include "lunivect/ui.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

typedef struct WbAllocStats {
    uint64_t allocs;
    uint64_t reallocs;
    uint64_t frees;
} WbAllocStats;

static void *wb_alloc(void *user, size_t size, size_t align)
{
    WbAllocStats *s = (WbAllocStats *)user;
    LNV_UNUSED(align);
    s->allocs++;
    return malloc(size == 0u ? 1u : size);
}

static void *wb_realloc(void *user, void *ptr, size_t old_size, size_t new_size, size_t align)
{
    WbAllocStats *s = (WbAllocStats *)user;
    LNV_UNUSED(old_size);
    LNV_UNUSED(align);
    s->reallocs++;
    return realloc(ptr, new_size == 0u ? 1u : new_size);
}

static void wb_free(void *user, void *ptr, size_t size, size_t align)
{
    WbAllocStats *s = (WbAllocStats *)user;
    LNV_UNUSED(size);
    LNV_UNUSED(align);
    if (ptr != NULL) {
        s->frees++;
        free(ptr);
    }
}

static void wb_step(LnvUi *ui, float w, float h, int64_t t_ns)
{
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    fi.width = w;
    fi.height = h;
    fi.content_scale = 1.0f;
    fi.time_ns = t_ns;
    LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(ui));
}

static void wb_click_cb(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    LNV_UNUSED(ui);
    LNV_UNUSED(ev);
    (*(uint32_t *)user)++;
}

static void wb_cmd_cb(LnvUi *ui, LnvCommand cmd, void *user)
{
    LNV_UNUSED(ui);
    LNV_UNUSED(cmd);
    (*(uint32_t *)user)++;
}

static void test_panel_window_icon_and_semantics(void)
{
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvNode root, win, panel, row, ico1, ico2;
    LnvSemantics sem;
    LnvRect b;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_widget_window(ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_widget_panel(ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_widget_icon(ui) == LNV_OK);

    root = lnv_ui_root(ui);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_WINDOW, &win) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PANEL, &panel) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_ROW, &row) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_ICON, &ico1) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_ICON, &ico2) == LNV_OK);

    LNV_CHECK_OK(lnv_node_set_string(ui, win, LNV_PROP_TITLE, "Main Window"));
    LNV_CHECK_OK(lnv_node_set_enum(ui, row, LNV_PROP_CROSS_ALIGN, 1u)); /* start: keep intrinsic icon height */
    LNV_CHECK_OK(lnv_node_set_string(ui, ico1, LNV_PROP_ICON_NAME, "check"));
    LNV_CHECK_OK(lnv_node_set_string(ui, ico2, LNV_PROP_ICON_NAME, "settings"));
    LNV_CHECK_OK(lnv_node_set_float(ui, ico2, LNV_PROP_ICON_SIZE, 24.0f));

    LNV_CHECK_OK(lnv_node_append(ui, root, win));
    LNV_CHECK_OK(lnv_node_append(ui, win, panel));
    LNV_CHECK_OK(lnv_node_append(ui, panel, row));
    /* Single-content widgets reject a second child. */
    LNV_CHECK_EQ_INT(lnv_node_append(ui, panel, ico1), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_OK(lnv_node_append(ui, row, ico1));
    LNV_CHECK_OK(lnv_node_append(ui, row, ico2));

    wb_step(ui, 400.0f, 300.0f, 16 * LNV_NS_PER_MS);

    /* Window semantics expose title & LNV_ROLE_WINDOW. */
    LNV_CHECK_OK(lnv_ui_semantics(ui, win, &sem));
    LNV_CHECK_EQ_U64(sem.role, LNV_ROLE_WINDOW);
    LNV_CHECK(sem.name != NULL && strcmp(sem.name, "Main Window") == 0);

    /* Icon intrinsic sizing matches iconSize (default 16 dp, custom 24 dp). */
    b = lnv_node_bounds(ui, ico1);
    LNV_CHECK_NEAR(b.w, 16.0f, 1e-3f);
    LNV_CHECK_NEAR(b.h, 16.0f, 1e-3f);
    b = lnv_node_bounds(ui, ico2);
    LNV_CHECK_NEAR(b.w, 24.0f, 1e-3f);
    LNV_CHECK_NEAR(b.h, 24.0f, 1e-3f);

    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

static void test_text_wrap_max_lines_engine_and_zero_alloc(void)
{
    WbAllocStats stats;
    LnvAllocator alloc;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvTextEngine *te = NULL;
    LnvUi *ui = NULL;
    LnvUiDesc ud = lnv_ui_desc_default();
    LnvNode root, col, t_wrap, t_cap, t_nowrap;
    LnvRect b_wrap, b_cap, b_nowrap;
    int i;

    memset(&stats, 0, sizeof(stats));
    memset(&alloc, 0, sizeof(alloc));
    alloc.alloc = wb_alloc;
    alloc.realloc = wb_realloc;
    alloc.free = wb_free;
    alloc.user = &stats;
    cd.allocator = &alloc;

    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_text_engine_create(ctx, NULL, &te) == LNV_OK);
    ud.text = te;
    LNV_REQUIRE(lnv_ui_create(ctx, &ud, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_widget_text(ui) == LNV_OK);

    root = lnv_ui_root(ui);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COLUMN, &col) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TEXT, &t_wrap) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TEXT, &t_cap) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TEXT, &t_nowrap) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(ui, root, col));
    LNV_CHECK_OK(lnv_node_append(ui, col, t_wrap));
    LNV_CHECK_OK(lnv_node_append(ui, col, t_cap));
    LNV_CHECK_OK(lnv_node_append(ui, col, t_nowrap));

    LNV_CHECK_OK(lnv_node_set_length(ui, col, LNV_PROP_WIDTH, lnv_length_dp(120.0f)));
    /* Include an explicit line break so multi-line height > maxLines=1 holds even on platforms
       without system font discovery yet (macOS/Android), while still wrapping words where fonts exist. */
    LNV_CHECK_OK(lnv_node_set_string(ui, t_wrap, LNV_PROP_TEXT,
                                     "The quick brown fox jumps over the lazy dog\nSecond line of wrapped text"));
    LNV_CHECK_OK(lnv_node_set_enum(ui, t_wrap, LNV_PROP_TEXT_WRAP, 1u)); /* word */

    LNV_CHECK_OK(lnv_node_set_string(ui, t_cap, LNV_PROP_TEXT,
                                     "The quick brown fox jumps over the lazy dog\nSecond line of wrapped text"));
    LNV_CHECK_OK(lnv_node_set_enum(ui, t_cap, LNV_PROP_TEXT_WRAP, 1u));
    LNV_CHECK_OK(lnv_node_set_enum(ui, t_cap, LNV_PROP_TEXT_OVERFLOW, 1u)); /* ellipsis */
    LNV_CHECK_OK(lnv_node_set_int(ui, t_cap, LNV_PROP_MAX_LINES, 1));

    LNV_CHECK_OK(lnv_node_set_string(ui, t_nowrap, LNV_PROP_TEXT, "Short"));
    LNV_CHECK_OK(lnv_node_set_enum(ui, t_nowrap, LNV_PROP_TEXT_WRAP, 0u)); /* none */

    wb_step(ui, 400.0f, 300.0f, 16 * LNV_NS_PER_MS);
    b_wrap = lnv_node_bounds(ui, t_wrap);
    b_cap = lnv_node_bounds(ui, t_cap);
    b_nowrap = lnv_node_bounds(ui, t_nowrap);

    LNV_CHECK(b_wrap.h > b_cap.h); /* multi-line wrapped text taller than maxLines=1 */
    LNV_CHECK(b_cap.h > 0.0f && b_nowrap.w > 0.0f && b_nowrap.h > 0.0f);

    /* Inherited fontSize change invalidates cached layout and increases measured height. */
    LNV_CHECK_OK(lnv_node_set_float(ui, root, LNV_PROP_FONT_SIZE, 28.0f));
    wb_step(ui, 400.0f, 300.0f, 32 * LNV_NS_PER_MS);
    LNV_CHECK(lnv_node_bounds(ui, t_nowrap).h > b_nowrap.h);

    /* Steady-state update performs 0 allocations (text layout is cached!). */
    {
        uint64_t a0 = stats.allocs;
        uint64_t r0 = stats.reallocs;
        for (i = 0; i < 10; ++i) {
            wb_step(ui, 400.0f, 300.0f, (48 + i * 16) * LNV_NS_PER_MS);
        }
        LNV_CHECK_EQ_U64(stats.allocs - a0, 0u);
        LNV_CHECK_EQ_U64(stats.reallocs - r0, 0u);
    }

    lnv_ui_destroy(ui);
    lnv_text_engine_destroy(te);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

static void test_button_keyboard_pointer_command_and_variants(void)
{
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvNode root, col, btn_txt, btn_child, ico;
    LnvCommand cmd = {0u};
    LnvCommandDesc cd = lnv_command_desc_default();
    LnvValue v;
    LnvEvent ev;
    LnvRect bb;
    LnvSemantics sem;
    uint32_t click_cnt = 0u, cmd_cnt = 0u;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_widget_button(ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_widget_icon(ui) == LNV_OK);

    cd.name = "test.action";
    cd.execute = wb_cmd_cb;
    cd.user = &cmd_cnt;
    LNV_REQUIRE(lnv_ui_command_create(ui, &cd, &cmd) == LNV_OK);

    root = lnv_ui_root(ui);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COLUMN, &col) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_BUTTON, &btn_txt) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_BUTTON, &btn_child) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_ICON, &ico) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(ui, root, col));
    LNV_CHECK_OK(lnv_node_append(ui, col, btn_txt));
    LNV_CHECK_OK(lnv_node_append(ui, col, btn_child));
    LNV_CHECK_OK(lnv_node_append(ui, btn_child, ico));

    LNV_CHECK_OK(lnv_node_set_string(ui, btn_txt, LNV_PROP_TEXT, "Save"));
    LNV_CHECK_OK(lnv_node_set_enum(ui, btn_txt, LNV_PROP_VARIANT, 0u)); /* primary */
    LNV_CHECK_OK(lnv_node_on(ui, btn_txt, LNV_UI_EVENT_CLICK, 0u, wb_click_cb, &click_cnt, NULL));

    LNV_CHECK_OK(lnv_node_set_string(ui, ico, LNV_PROP_ICON_NAME, "check"));
    LNV_CHECK_OK(lnv_node_set_length(ui, btn_child, LNV_PROP_WIDTH, lnv_length_dp(40.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, btn_child, LNV_PROP_HEIGHT, lnv_length_dp(32.0f)));
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_COMMAND;
    v.u.command = cmd;
    LNV_CHECK_OK(lnv_node_set(ui, btn_child, LNV_PROP_COMMAND, &v));

    wb_step(ui, 400.0f, 300.0f, 16 * LNV_NS_PER_MS);

    /* Semantics: Button has LNV_ROLE_BUTTON, name="Save", CLICK|FOCUS actions. */
    LNV_CHECK_OK(lnv_ui_semantics(ui, btn_txt, &sem));
    LNV_CHECK_EQ_U64(sem.role, LNV_ROLE_BUTTON);
    LNV_CHECK(sem.name != NULL && strcmp(sem.name, "Save") == 0);
    LNV_CHECK((sem.actions & (LNV_SEM_ACTION_CLICK | LNV_SEM_ACTION_FOCUS)) ==
              (LNV_SEM_ACTION_CLICK | LNV_SEM_ACTION_FOCUS));

    /* Keyboard activation: focus btn_txt, press Space and Return -> 2 clicks! */
    LNV_CHECK_OK(lnv_node_focus(ui, btn_txt, LNV_FOCUS_TAB));
    LNV_CHECK((lnv_node_states(ui, btn_txt) & LNV_STATE_FOCUS_VISIBLE) != 0u);
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_KEY_DOWN;
    ev.timestamp_ns = 20 * LNV_NS_PER_MS;
    ev.u.key.key = LNV_KEY_SPACE;
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    ev.u.key.key = LNV_KEY_RETURN;
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    wb_step(ui, 400.0f, 300.0f, 20 * LNV_NS_PER_MS);
    LNV_CHECK_EQ_U64(click_cnt, 2u);

    /* Pointer click on Icon child inside btn_child -> captures on btn_child and executes bound command! */
    bb = lnv_node_window_bounds(ui, btn_child);
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_POINTER_DOWN;
    ev.timestamp_ns = 30 * LNV_NS_PER_MS;
    ev.u.pointer.pointer_id = 1u;
    ev.u.pointer.button = LNV_BUTTON_LEFT;
    ev.u.pointer.clicks = 1u;
    ev.u.pointer.x = bb.x + bb.w * 0.5f;
    ev.u.pointer.y = bb.y + bb.h * 0.5f;
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    ev.type = LNV_EVENT_POINTER_UP;
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    wb_step(ui, 400.0f, 300.0f, 30 * LNV_NS_PER_MS);
    LNV_CHECK_EQ_U64(cmd_cnt, 1u);

    /* Disabling bound command disables btn_child and blocks keyboard Space activation! */
    lnv_ui_command_set_enabled(ui, cmd, false);
    wb_step(ui, 400.0f, 300.0f, 40 * LNV_NS_PER_MS);
    LNV_CHECK((lnv_node_states(ui, btn_child) & LNV_STATE_DISABLED) != 0u);
    LNV_CHECK_EQ_INT(lnv_ui_semantic_action(ui, btn_child, LNV_SEM_ACTION_CLICK, NULL), LNV_ERR_PRECONDITION);
    LNV_CHECK_EQ_U64(cmd_cnt, 1u);

    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

LNV_TEST_SUITE(ui_widgets_basic) = {
    {"ui.widgets.basic.panel_window_icon_and_semantics", test_panel_window_icon_and_semantics},
    {"ui.widgets.basic.text_wrap_max_lines_engine_and_zero_alloc", test_text_wrap_max_lines_engine_and_zero_alloc},
    {"ui.widgets.basic.button_keyboard_pointer_command_and_variants", test_button_keyboard_pointer_command_and_variants},
};
LNV_TEST_SUITE_COUNT(ui_widgets_basic);
