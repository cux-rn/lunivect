/*
 * Lunivect UI - Phase 2 basic display & action widget tests: Panel, Window, Text, Icon, Button
 * (T2-UI-02 PR 1, RFC-0011 §6, §13).
 * SPDX-License-Identifier: MIT
 */
#include "../ui_derived.h"
#include "lnv_test.h"
#include "test_synth_font.h"
#include "lunivect/render2d.h"
#include "lunivect/ui.h"
#include "lunivect/ui_pro.h"

#include <math.h>
#include <stddef.h>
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
    LNV_CHECK_OK(lnv_node_set_enum(ui, row, LNV_PROP_CROSS_ALIGN, LNV_PROP_CROSS_ALIGN_START)); /* keep intrinsic icon height */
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
    alloc = lnv_allocator_init();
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
    LNV_CHECK_OK(lnv_node_set_enum(ui, t_wrap, LNV_PROP_TEXT_WRAP, LNV_TEXT_WRAP_WORD));

    LNV_CHECK_OK(lnv_node_set_string(ui, t_cap, LNV_PROP_TEXT,
                                     "The quick brown fox jumps over the lazy dog\nSecond line of wrapped text"));
    LNV_CHECK_OK(lnv_node_set_enum(ui, t_cap, LNV_PROP_TEXT_WRAP, LNV_TEXT_WRAP_WORD));
    LNV_CHECK_OK(lnv_node_set_enum(ui, t_cap, LNV_PROP_TEXT_OVERFLOW, LNV_TEXT_OVERFLOW_ELLIPSIS));
    LNV_CHECK_OK(lnv_node_set_int(ui, t_cap, LNV_PROP_MAX_LINES, 1));

    LNV_CHECK_OK(lnv_node_set_string(ui, t_nowrap, LNV_PROP_TEXT, "Short"));
    LNV_CHECK_OK(lnv_node_set_enum(ui, t_nowrap, LNV_PROP_TEXT_WRAP, LNV_TEXT_WRAP_NONE));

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

static LnvColor8 wb_get_color(const LnvUi *ui, LnvNode node, LnvPropId prop)
{
    LnvValue v;
    memset(&v, 0, sizeof(v));
    LNV_CHECK_OK(lnv_node_get(ui, node, prop, &v));
    LNV_CHECK_EQ_U64(v.type, LNV_VALUE_COLOR);
    return v.u.color;
}

static void test_button_variant_theme_and_text_hover_zero_alloc(void)
{
    WbAllocStats stats;
    LnvAllocator alloc;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvTextEngine *te = NULL;
    LnvFontCollection *fc = NULL;
    uint8_t *ttf = NULL;
    size_t ttf_size = 0u;
    LnvUi *ui = NULL;
    LnvUiDesc ud = lnv_ui_desc_default();
    LnvNode root, col, btn_prim, ico, btn_txt;
    LnvTheme *custom = NULL;
    LnvColor8 fg_ico, fg_rest, fg_mid;
    LnvValue bg_v;
    LnvRect bb;
    LnvEvent ev;
    int64_t t_ms;
    int cycle, step;

    memset(&stats, 0, sizeof(stats));
    alloc = lnv_allocator_init();
    alloc.alloc = wb_alloc;
    alloc.realloc = wb_realloc;
    alloc.free = wb_free;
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

    /* 1. Verify Button variant maps to style classes and inherits white foreground to child Icon. */
    ud.text = te;
    ud.fonts = fc;
    LNV_REQUIRE(lnv_ui_create(ctx, &ud, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_widget_button(ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_widget_icon(ui) == LNV_OK);

    root = lnv_ui_root(ui);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COLUMN, &col) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_BUTTON, &btn_prim) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_ICON, &ico) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_BUTTON, &btn_txt) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_string(ui, ico, LNV_PROP_ICON_NAME, "check"));
    LNV_CHECK_OK(lnv_node_set_string(ui, btn_txt, LNV_PROP_TEXT, "Hover Button"));
    LNV_CHECK_OK(lnv_node_append(ui, root, col));
    LNV_CHECK_OK(lnv_node_append(ui, col, btn_prim));
    LNV_CHECK_OK(lnv_node_append(ui, btn_prim, ico));
    LNV_CHECK_OK(lnv_node_append(ui, col, btn_txt));

    /* Default variant is secondary -> no variant class added. */
    LNV_CHECK(!lnv_node_has_class(ui, btn_prim, "primary"));
    LNV_CHECK(!lnv_node_has_class(ui, btn_prim, "secondary"));
    LNV_CHECK(!lnv_node_has_class(ui, btn_prim, "danger"));

    LNV_CHECK_OK(lnv_node_set_enum(ui, btn_prim, LNV_PROP_VARIANT, 0u)); /* primary */
    LNV_CHECK(lnv_node_has_class(ui, btn_prim, "primary"));
    wb_step(ui, 400.0f, 300.0f, 16 * LNV_NS_PER_MS);
    fg_ico = wb_get_color(ui, ico, LNV_PROP_FOREGROUND);
    LNV_CHECK_EQ_U64(fg_ico.r, 255u);
    LNV_CHECK_EQ_U64(fg_ico.g, 255u);
    LNV_CHECK_EQ_U64(fg_ico.b, 255u);

    /* Switching variant removes old class and adds new class; secondary removes all variant classes. */
    LNV_CHECK_OK(lnv_node_set_enum(ui, btn_prim, LNV_PROP_VARIANT, 3u)); /* danger */
    LNV_CHECK(!lnv_node_has_class(ui, btn_prim, "primary"));
    LNV_CHECK(lnv_node_has_class(ui, btn_prim, "danger"));
    LNV_CHECK_OK(lnv_node_set_enum(ui, btn_prim, LNV_PROP_VARIANT, 1u)); /* secondary */
    LNV_CHECK(!lnv_node_has_class(ui, btn_prim, "danger"));
    LNV_CHECK_OK(lnv_node_set_enum(ui, btn_prim, LNV_PROP_VARIANT, 0u)); /* back to primary */

    /* 2. Custom theme overriding Button.primary background + Button:hover foreground transition! */
    {
        LnvStyleSetter s_base[2];
        LnvStyleSetter s_prim[1];
        LnvStyleSetter s_hover[2];
        LnvStyleRule rules[3];
        LnvThemeDesc td;
        memset(s_base, 0, sizeof(s_base));
        memset(s_prim, 0, sizeof(s_prim));
        memset(s_hover, 0, sizeof(s_hover));
        memset(rules, 0, sizeof(rules));
        memset(&td, 0, sizeof(td));

        s_base[0].property = "foreground";
        s_base[0].value.type = LNV_VALUE_COLOR;
        s_base[0].value.u.color = lnv_color8(20u, 20u, 20u, 255u);
        s_base[1].property = "background";
        s_base[1].value.type = LNV_VALUE_BRUSH;
        s_base[1].value.u.brush.kind = LNV_PAINT_SOLID;
        s_base[1].value.u.brush.color = lnv_color8(240u, 240u, 240u, 255u);

        s_prim[0].property = "background";
        s_prim[0].value.type = LNV_VALUE_BRUSH;
        s_prim[0].value.u.brush.kind = LNV_PAINT_SOLID;
        s_prim[0].value.u.brush.color = lnv_color8(18u, 148u, 88u, 255u); /* custom green primary */

        s_hover[0].property = "foreground";
        s_hover[0].value.type = LNV_VALUE_COLOR;
        s_hover[0].value.u.color = lnv_color8(220u, 40u, 40u, 255u);
        s_hover[0].transition_ns = 100LL * LNV_NS_PER_MS;
        s_hover[0].transition_easing = lnv_easing_preset(LNV_EASE_STANDARD);
        s_hover[1].property = "background";
        s_hover[1].value.type = LNV_VALUE_BRUSH;
        s_hover[1].value.u.brush.kind = LNV_PAINT_SOLID;
        s_hover[1].value.u.brush.color = lnv_color8(210u, 220u, 235u, 255u);
        s_hover[1].transition_ns = 100LL * LNV_NS_PER_MS;
        s_hover[1].transition_easing = lnv_easing_preset(LNV_EASE_STANDARD);

        rules[0].widget = "Button";
        rules[0].setters = s_base;
        rules[0].setter_count = 2u;
        rules[1].widget = "Button";
        rules[1].style_class = "primary";
        rules[1].setters = s_prim;
        rules[1].setter_count = 1u;
        rules[2].widget = "Button";
        rules[2].states = LNV_STATE_HOVER;
        rules[2].setters = s_hover;
        rules[2].setter_count = 2u;

        td.size = (uint32_t)sizeof(td);
        td.rules = rules;
        td.rule_count = 3u;
        LNV_REQUIRE(lnv_theme_create(ctx, &td, &custom) == LNV_OK);
    }
    LNV_CHECK_OK(lnv_ui_set_theme(ui, custom));
    wb_step(ui, 400.0f, 300.0f, 32 * LNV_NS_PER_MS);

    LNV_CHECK_OK(lnv_node_get(ui, btn_prim, LNV_PROP_BACKGROUND, &bg_v));
    LNV_CHECK_EQ_U64(bg_v.type, LNV_VALUE_BRUSH);
    LNV_CHECK_EQ_U64(bg_v.u.brush.color.r, 18u);
    LNV_CHECK_EQ_U64(bg_v.u.brush.color.g, 148u);
    LNV_CHECK_EQ_U64(bg_v.u.brush.color.b, 88u);

    /* 3. Warm up hover style set + animation slot, then prove ZERO allocs & ZERO frees across
       repeated hover toggles and every frame of the 100ms foreground transition (layout pointer unchanged!). */
    bb = lnv_node_window_bounds(ui, btn_txt);
    LNV_CHECK(bb.w > 10.0f && bb.h > 10.0f);
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_POINTER_MOVE;
    ev.u.pointer.pointer_id = 1u;
    ev.u.pointer.x = bb.x + bb.w * 0.5f;
    ev.u.pointer.y = bb.y + bb.h * 0.5f;
    ev.timestamp_ns = 48 * LNV_NS_PER_MS;
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    wb_step(ui, 400.0f, 300.0f, 48 * LNV_NS_PER_MS);
    wb_step(ui, 400.0f, 300.0f, 200 * LNV_NS_PER_MS);
    ev.u.pointer.x = 395.0f;
    ev.u.pointer.y = 295.0f;
    ev.timestamp_ns = 216 * LNV_NS_PER_MS;
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    wb_step(ui, 400.0f, 300.0f, 216 * LNV_NS_PER_MS);
    wb_step(ui, 400.0f, 300.0f, 400 * LNV_NS_PER_MS);

    fg_rest = wb_get_color(ui, btn_txt, LNV_PROP_FOREGROUND);
    fg_mid = fg_rest;
    t_ms = 416;
    {
        uint64_t a0 = stats.allocs;
        uint64_t r0 = stats.reallocs;
        uint64_t f0 = stats.frees;
        for (cycle = 0; cycle < 3; ++cycle) {
            ev.u.pointer.x = bb.x + bb.w * 0.5f;
            ev.u.pointer.y = bb.y + bb.h * 0.5f;
            ev.timestamp_ns = t_ms * LNV_NS_PER_MS;
            LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
            for (step = 0; step < 8; ++step) {
                wb_step(ui, 400.0f, 300.0f, t_ms * LNV_NS_PER_MS);
                if (cycle == 0 && step == 3) {
                    fg_mid = wb_get_color(ui, btn_txt, LNV_PROP_FOREGROUND);
                }
                t_ms += 16;
            }
            ev.u.pointer.x = 395.0f;
            ev.u.pointer.y = 295.0f;
            ev.timestamp_ns = t_ms * LNV_NS_PER_MS;
            LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
            for (step = 0; step < 8; ++step) {
                wb_step(ui, 400.0f, 300.0f, t_ms * LNV_NS_PER_MS);
                t_ms += 16;
            }
        }
        LNV_CHECK(fg_mid.r > fg_rest.r); /* foreground transition actually animated */
        LNV_CHECK_EQ_U64(stats.allocs - a0, 0u);
        LNV_CHECK_EQ_U64(stats.reallocs - r0, 0u);
        LNV_CHECK_EQ_U64(stats.frees - f0, 0u);
    }

    /* 4. lnv_ui_set_fonts swaps font collection and re-measures cleanly; old LnvUiDesc size works via LNV_DESC_HAS. */
    LNV_CHECK_OK(lnv_ui_set_fonts(ui, NULL));
    wb_step(ui, 400.0f, 300.0f, (t_ms + 16) * LNV_NS_PER_MS);
    LNV_CHECK_OK(lnv_ui_set_fonts(ui, fc));
    wb_step(ui, 400.0f, 300.0f, (t_ms + 32) * LNV_NS_PER_MS);
    {
        LnvUi *old_ui = NULL;
        LnvUiDesc old_d = lnv_ui_desc_default();
        old_d.size = (uint32_t)offsetof(LnvUiDesc, fonts);
        LNV_CHECK_OK(lnv_ui_create(ctx, &old_d, &old_ui));
        LNV_CHECK_EQ_INT(lnv_ui_set_fonts(old_ui, fc), LNV_ERR_INVALID_ARGUMENT); /* no text engine */
        lnv_ui_destroy(old_ui);
    }

    lnv_theme_release(custom);
    lnv_ui_destroy(ui);
    lnv_font_collection_release(fc);
    free(ttf);
    lnv_text_engine_destroy(te);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

static void test_panel_min_height_baseline_alignment(void)
{
    LnvContext *ctx = NULL;
    LnvTextEngine *te = NULL;
    LnvFontCollection *fc = NULL;
    uint8_t *ttf = NULL;
    size_t ttf_len = 0u;
    LnvUi *ui = NULL;
    LnvNode row = {0u}, panel = {0u}, panel_txt = {0u}, plain_txt = {0u}, btn = {0u}, btn_txt = {0u};
    LnvRect b_panel_txt, b_plain_txt, b_btn_txt;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_text_engine_create(ctx, NULL, &te) == LNV_OK);
    ttf = lnv_build_synth_multiscript_ttf("LnvTestSans", &ttf_len);
    LNV_REQUIRE(ttf != NULL && ttf_len > 0u);
    {
        LnvFontSource src;
        LnvFontCollectionDesc fcd;
        memset(&src, 0, sizeof(src));
        memset(&fcd, 0, sizeof(fcd));
        src.data = ttf;
        src.data_size = ttf_len;
        fcd.size = (uint32_t)sizeof(fcd);
        fcd.sources = &src;
        fcd.source_count = 1u;
        fcd.flags = LNV_FONT_COLLECTION_NO_SYSTEM;
        LNV_REQUIRE(lnv_font_collection_create(te, &fcd, &fc) == LNV_OK);
    }
    {
        LnvUiDesc ud = lnv_ui_desc_default();
        ud.text = te;
        ud.fonts = fc;
        LNV_REQUIRE(lnv_ui_create(ctx, &ud, &ui) == LNV_OK);
    }
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_widget_panel(ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_widget_text(ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_widget_button(ui) == LNV_OK);

    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_ROW, &row) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_enum(ui, row, LNV_PROP_CROSS_ALIGN, 4u)); /* baseline */
    LNV_CHECK_OK(lnv_node_set_float(ui, row, LNV_PROP_GAP, 8.0f));

    /* Panel lays out its child from the top (not vertically centered): minHeight must not shift its baseline. */
    {
        LnvValue pad0;
        memset(&pad0, 0, sizeof(pad0));
        pad0.type = LNV_VALUE_THICKNESS;
        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PANEL, &panel) == LNV_OK);
        LNV_CHECK_OK(lnv_node_set_length(ui, panel, LNV_PROP_MIN_HEIGHT, lnv_length_dp(60.0f)));
        LNV_CHECK_OK(lnv_node_set(ui, panel, LNV_PROP_PADDING, &pad0));
        LNV_CHECK_OK(lnv_node_set(ui, panel, LNV_PROP_BORDER_THICKNESS, &pad0));
        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TEXT, &panel_txt) == LNV_OK);
        LNV_CHECK_OK(lnv_node_set_string(ui, panel_txt, LNV_PROP_TEXT, "PanelLabel"));
        LNV_CHECK_OK(lnv_node_set_float(ui, panel_txt, LNV_PROP_FONT_SIZE, 14.0f));
        LNV_CHECK_OK(lnv_node_append(ui, panel, panel_txt));

        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TEXT, &plain_txt) == LNV_OK);
        LNV_CHECK_OK(lnv_node_set_string(ui, plain_txt, LNV_PROP_TEXT, "PlainLabel"));
        LNV_CHECK_OK(lnv_node_set_float(ui, plain_txt, LNV_PROP_FONT_SIZE, 14.0f));

        /* Button DOES vertically center its child: its baseline offset must align the centered child text with PlainLabel. */
        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_BUTTON, &btn) == LNV_OK);
        LNV_CHECK_OK(lnv_node_set_length(ui, btn, LNV_PROP_MIN_HEIGHT, lnv_length_dp(60.0f)));
        LNV_CHECK_OK(lnv_node_set(ui, btn, LNV_PROP_PADDING, &pad0));
        LNV_CHECK_OK(lnv_node_set(ui, btn, LNV_PROP_BORDER_THICKNESS, &pad0));
        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TEXT, &btn_txt) == LNV_OK);
        LNV_CHECK_OK(lnv_node_set_string(ui, btn_txt, LNV_PROP_TEXT, "ButtonLabel"));
        LNV_CHECK_OK(lnv_node_set_float(ui, btn_txt, LNV_PROP_FONT_SIZE, 14.0f));
        LNV_CHECK_OK(lnv_node_append(ui, btn, btn_txt));
    }

    LNV_CHECK_OK(lnv_node_append(ui, row, panel));
    LNV_CHECK_OK(lnv_node_append(ui, row, plain_txt));
    LNV_CHECK_OK(lnv_node_append(ui, row, btn));
    LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), row));

    wb_step(ui, 400.0f, 200.0f, 16 * LNV_NS_PER_MS);
    b_panel_txt = lnv_node_window_bounds(ui, panel_txt);
    b_plain_txt = lnv_node_window_bounds(ui, plain_txt);
    b_btn_txt = lnv_node_window_bounds(ui, btn_txt);

    /* Identical font & size => equal visual top Y implies equal text baselines. */
    LNV_CHECK(fabsf(b_panel_txt.y - b_plain_txt.y) < 0.5f);
    LNV_CHECK(fabsf(b_btn_txt.y - b_plain_txt.y) < 0.5f);
    LNV_CHECK(b_btn_txt.h < 30.0f && b_btn_txt.y > lnv_node_window_bounds(ui, btn).y + 15.0f);

    lnv_ui_destroy(ui);
    lnv_font_collection_release(fc);
    free(ttf);
    lnv_text_engine_destroy(te);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

static void test_headless_text_measure_extreme_width_no_ub(void)
{
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvNode root, col, t_tiny, t_cap;
    LnvValue pad0;
    LnvRect bt, bc;

    memset(&pad0, 0, sizeof(pad0));
    pad0.type = LNV_VALUE_THICKNESS;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);
    root = lnv_ui_root(ui);

    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COLUMN, &col) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_enum(ui, col, LNV_PROP_CROSS_ALIGN, 0u)); /* start: keep explicit widths */
    LNV_CHECK_OK(lnv_node_append(ui, root, col));

    /* Case 1: tiny max_width with maxLines = 2 must clamp cleanly to 2 lines (before t_tiny consumes col height). */
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TEXT, &t_cap) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_string(ui, t_cap, LNV_PROP_TEXT, "hello world"));
    LNV_CHECK_OK(lnv_node_set_enum(ui, t_cap, LNV_PROP_TEXT_WRAP, 1u));
    LNV_CHECK_OK(lnv_node_set_int(ui, t_cap, LNV_PROP_MAX_LINES, 2));
    LNV_CHECK_OK(lnv_node_set_length(ui, t_cap, LNV_PROP_WIDTH, lnv_length_dp(1e-40f)));
    LNV_CHECK_OK(lnv_node_set_float(ui, t_cap, LNV_PROP_FONT_SIZE, 14.0f));
    LNV_CHECK_OK(lnv_node_set(ui, t_cap, LNV_PROP_PADDING, &pad0));
    LNV_CHECK_OK(lnv_node_append(ui, col, t_cap));

    /* Case 2: tiny max_width makes float raw_w / norm_max_w overflow to +inf (widget_common.c:408). */
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TEXT, &t_tiny) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_string(ui, t_tiny, LNV_PROP_TEXT, "hello world"));
    LNV_CHECK_OK(lnv_node_set_enum(ui, t_tiny, LNV_PROP_TEXT_WRAP, 1u));
    LNV_CHECK_OK(lnv_node_set_length(ui, t_tiny, LNV_PROP_WIDTH, lnv_length_dp(1e-40f)));
    LNV_CHECK_OK(lnv_node_set_float(ui, t_tiny, LNV_PROP_FONT_SIZE, 14.0f));
    LNV_CHECK_OK(lnv_node_set(ui, t_tiny, LNV_PROP_PADDING, &pad0));
    LNV_CHECK_OK(lnv_node_append(ui, col, t_tiny));

    wb_step(ui, 400.0f, 300.0f, 16 * LNV_NS_PER_MS);
    bt = lnv_node_window_bounds(ui, t_tiny);
    bc = lnv_node_window_bounds(ui, t_cap);
    LNV_CHECK(isfinite(bt.h) && bt.h > 0.0f);
    LNV_CHECK(isfinite(bc.h) && fabsf(bc.h - 2.0f * 14.0f * 1.3f) < 0.5f);

    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

static void test_headless_text_field_hit_test_extreme_x_no_ub(void)
{
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvNode root, tf;
    LnvEvent ev;
    LnvRect btf;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);
    root = lnv_ui_root(ui);

    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TEXT_FIELD, &tf) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_string(ui, tf, LNV_PROP_TEXT, "abcdef"));
    LNV_CHECK_OK(lnv_node_set_float(ui, tf, LNV_PROP_FONT_SIZE, 14.0f));
    LNV_CHECK_OK(lnv_node_set_length(ui, tf, LNV_PROP_WIDTH, lnv_length_dp(120.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, tf, LNV_PROP_HEIGHT, lnv_length_dp(32.0f)));
    LNV_CHECK_OK(lnv_node_append(ui, root, tf));

    wb_step(ui, 400.0f, 300.0f, 16 * LNV_NS_PER_MS);
    btf = lnv_node_window_bounds(ui, tf);

    /* Capture pointer inside TextField, then drag to +1e20f (widget_text_field.c:660). */
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_POINTER_DOWN;
    ev.timestamp_ns = 32 * LNV_NS_PER_MS;
    ev.u.pointer.pointer_id = 1u;
    ev.u.pointer.button = LNV_BUTTON_LEFT;
    ev.u.pointer.clicks = 1u;
    ev.u.pointer.x = btf.x + btf.w * 0.5f;
    ev.u.pointer.y = btf.y + btf.h * 0.5f;
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    ev.type = LNV_EVENT_POINTER_MOVE;
    ev.timestamp_ns = 34 * LNV_NS_PER_MS;
    ev.u.pointer.x = 1e20f;
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    ev.type = LNV_EVENT_POINTER_UP;
    ev.timestamp_ns = 36 * LNV_NS_PER_MS;
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    wb_step(ui, 400.0f, 300.0f, 36 * LNV_NS_PER_MS);

    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

static void test_headless_text_area_hit_test_extreme_x_no_ub(void)
{
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvNode root, ta;
    LnvEvent ev;
    LnvRect bta;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_PRO) == LNV_OK);
    root = lnv_ui_root(ui);

    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TEXT_AREA, &ta) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_string(ui, ta, LNV_PROP_TEXT, "abcdef\nghi"));
    LNV_CHECK_OK(lnv_node_set_float(ui, ta, LNV_PROP_FONT_SIZE, 14.0f));
    LNV_CHECK_OK(lnv_node_set_length(ui, ta, LNV_PROP_WIDTH, lnv_length_dp(120.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, ta, LNV_PROP_HEIGHT, lnv_length_dp(80.0f)));
    LNV_CHECK_OK(lnv_node_append(ui, root, ta));

    wb_step(ui, 400.0f, 300.0f, 16 * LNV_NS_PER_MS);
    bta = lnv_node_window_bounds(ui, ta);

    /* Capture pointer inside TextArea, drag to -1e20f (widget_text_area.c:1063), then +1e20f + Down (:1302). */
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_POINTER_DOWN;
    ev.timestamp_ns = 32 * LNV_NS_PER_MS;
    ev.u.pointer.pointer_id = 1u;
    ev.u.pointer.button = LNV_BUTTON_LEFT;
    ev.u.pointer.clicks = 1u;
    ev.u.pointer.x = bta.x + bta.w * 0.5f;
    ev.u.pointer.y = bta.y + 8.0f;
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    ev.type = LNV_EVENT_POINTER_MOVE;
    ev.timestamp_ns = 34 * LNV_NS_PER_MS;
    ev.u.pointer.x = -1e20f;
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    ev.timestamp_ns = 36 * LNV_NS_PER_MS;
    ev.u.pointer.x = 1e20f;
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    ev.type = LNV_EVENT_POINTER_UP;
    ev.timestamp_ns = 38 * LNV_NS_PER_MS;
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    ev.type = LNV_EVENT_KEY_DOWN;
    ev.timestamp_ns = 40 * LNV_NS_PER_MS;
    ev.u.key.key = LNV_KEY_DOWN;
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    wb_step(ui, 400.0f, 300.0f, 40 * LNV_NS_PER_MS);

    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

static void check_enum_prop_value_(const LnvUi *ui, LnvPropId prop, uint32_t ordinal, const char *expected_name)
{
    LnvPropertyInfo info;
    memset(&info, 0, sizeof(info));
    LNV_CHECK_OK(lnv_ui_property_info(ui, prop, &info));
    LNV_CHECK_EQ_INT(info.type, LNV_VALUE_ENUM);
    LNV_REQUIRE(info.value_names != NULL && ordinal < info.value_name_count);
    LNV_CHECK(strcmp(info.value_names[ordinal], expected_name) == 0);
}

static void test_enum_property_ordinals_match_c_constants(void)
{
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvUiDesc ud = lnv_ui_desc_default();

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, &ud, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(
                    ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED | LNV_WIDGETS_PRO) == LNV_OK);

    /* TextWrap -> LnvTextWrap (note: 0 is word, 2 is none). */
    check_enum_prop_value_(ui, LNV_PROP_TEXT_WRAP, LNV_TEXT_WRAP_WORD, "word");
    check_enum_prop_value_(ui, LNV_PROP_TEXT_WRAP, LNV_TEXT_WRAP_CHAR, "character");
    check_enum_prop_value_(ui, LNV_PROP_TEXT_WRAP, LNV_TEXT_WRAP_NONE, "none");

    /* TextAlign -> LnvTextAlign (justify=5 has no C constant in text.h). */
    check_enum_prop_value_(ui, LNV_PROP_TEXT_ALIGN, LNV_TEXT_ALIGN_START, "start");
    check_enum_prop_value_(ui, LNV_PROP_TEXT_ALIGN, LNV_TEXT_ALIGN_END, "end");
    check_enum_prop_value_(ui, LNV_PROP_TEXT_ALIGN, LNV_TEXT_ALIGN_LEFT, "left");
    check_enum_prop_value_(ui, LNV_PROP_TEXT_ALIGN, LNV_TEXT_ALIGN_RIGHT, "right");
    check_enum_prop_value_(ui, LNV_PROP_TEXT_ALIGN, LNV_TEXT_ALIGN_CENTER, "center");
    check_enum_prop_value_(ui, LNV_PROP_TEXT_ALIGN, 5u, "justify");

    /* TextOverflow -> LnvTextOverflow. */
    check_enum_prop_value_(ui, LNV_PROP_TEXT_OVERFLOW, LNV_TEXT_OVERFLOW_CLIP, "clip");
    check_enum_prop_value_(ui, LNV_PROP_TEXT_OVERFLOW, LNV_TEXT_OVERFLOW_ELLIPSIS, "ellipsis");

    /* FontStyle -> LnvFontStyle. */
    check_enum_prop_value_(ui, LNV_PROP_FONT_STYLE, LNV_FONT_STYLE_NORMAL, "normal");
    check_enum_prop_value_(ui, LNV_PROP_FONT_STYLE, LNV_FONT_STYLE_ITALIC, "italic");
    check_enum_prop_value_(ui, LNV_PROP_FONT_STYLE, LNV_FONT_STYLE_OBLIQUE, "oblique");

    /* Direction -> LnvTextDirection (inherit=0 inherits parent node's direction). */
    check_enum_prop_value_(ui, LNV_PROP_DIRECTION, LNV_TEXT_DIRECTION_AUTO, "inherit");
    check_enum_prop_value_(ui, LNV_PROP_DIRECTION, LNV_TEXT_DIRECTION_LTR, "ltr");
    check_enum_prop_value_(ui, LNV_PROP_DIRECTION, LNV_TEXT_DIRECTION_RTL, "rtl");

    /* AccessibleLiveRegion -> LnvLiveRegion. */
    check_enum_prop_value_(ui, LNV_PROP_ACCESSIBLE_LIVE_REGION, LNV_LIVE_OFF, "off");
    check_enum_prop_value_(ui, LNV_PROP_ACCESSIBLE_LIVE_REGION, LNV_LIVE_POLITE, "polite");
    check_enum_prop_value_(ui, LNV_PROP_ACCESSIBLE_LIVE_REGION, LNV_LIVE_ASSERTIVE, "assertive");

    /* WindowChrome -> LnvWindowHit (none maps to CLIENT=0). */
    check_enum_prop_value_(ui, LNV_PROP_WINDOW_CHROME, LNV_WINDOW_HIT_CLIENT, "none");
    check_enum_prop_value_(ui, LNV_PROP_WINDOW_CHROME, LNV_WINDOW_HIT_CAPTION, "caption");
    check_enum_prop_value_(ui, LNV_PROP_WINDOW_CHROME, LNV_WINDOW_HIT_MINIMIZE, "minimize");
    check_enum_prop_value_(ui, LNV_PROP_WINDOW_CHROME, LNV_WINDOW_HIT_MAXIMIZE, "maximize");
    check_enum_prop_value_(ui, LNV_PROP_WINDOW_CHROME, LNV_WINDOW_HIT_CLOSE, "close");

    /* Cursor -> LnvSystemCursor. */
    check_enum_prop_value_(ui, LNV_PROP_CURSOR, LNV_CURSOR_DEFAULT, "default");
    check_enum_prop_value_(ui, LNV_PROP_CURSOR, LNV_CURSOR_TEXT, "text");
    check_enum_prop_value_(ui, LNV_PROP_CURSOR, LNV_CURSOR_WAIT, "wait");
    check_enum_prop_value_(ui, LNV_PROP_CURSOR, LNV_CURSOR_CROSSHAIR, "crosshair");
    check_enum_prop_value_(ui, LNV_PROP_CURSOR, LNV_CURSOR_PROGRESS, "progress");
    check_enum_prop_value_(ui, LNV_PROP_CURSOR, LNV_CURSOR_RESIZE_NWSE, "resizeNwse");
    check_enum_prop_value_(ui, LNV_PROP_CURSOR, LNV_CURSOR_RESIZE_NESW, "resizeNesw");
    check_enum_prop_value_(ui, LNV_PROP_CURSOR, LNV_CURSOR_RESIZE_EW, "resizeEw");
    check_enum_prop_value_(ui, LNV_PROP_CURSOR, LNV_CURSOR_RESIZE_NS, "resizeNs");
    check_enum_prop_value_(ui, LNV_PROP_CURSOR, LNV_CURSOR_MOVE, "move");
    check_enum_prop_value_(ui, LNV_PROP_CURSOR, LNV_CURSOR_NOT_ALLOWED, "notAllowed");
    check_enum_prop_value_(ui, LNV_PROP_CURSOR, LNV_CURSOR_POINTER, "pointer");
    check_enum_prop_value_(ui, LNV_PROP_CURSOR, LNV_CURSOR_HIDDEN, "hidden");
    check_enum_prop_value_(ui, LNV_PROP_CURSOR, LNV_CURSOR_GRAB, "grab");
    check_enum_prop_value_(ui, LNV_PROP_CURSOR, LNV_CURSOR_GRABBING, "grabbing");

    /* VideoView sampling -> LnvCanvasSampling (in render2d.h); must be registered via LNV_WIDGETS_EXTENDED. */
    {
        LnvPropertyInfo samp_info;
        memset(&samp_info, 0, sizeof(samp_info));
        LNV_REQUIRE(lnv_ui_property_info(ui, LNV_PROP_SAMPLING, &samp_info) == LNV_OK);
        check_enum_prop_value_(ui, LNV_PROP_SAMPLING, LNV_CANVAS_SAMPLING_LINEAR, "linear");
        check_enum_prop_value_(ui, LNV_PROP_SAMPLING, LNV_CANVAS_SAMPLING_NEAREST, "nearest");
    }

    lnv_ui_destroy(ui);
    lnv_context_destroy(ctx);
}

/* The macro, the function of the same name and the functions of the groups do the same (KI-2276). */
static void test_groups_of_widgets(void)
{
    static const struct {
        uint32_t group;
        LnvResult (*of_its_own)(LnvUi *);
        const char *first, *last;
    } groups[4] = {{LNV_WIDGETS_LAYOUT, lnv_ui_register_layout_widgets, "Row", "ScrollView"},
                   {LNV_WIDGETS_BASIC, lnv_ui_register_basic_widgets, "Panel", "TextField"},
                   {LNV_WIDGETS_EXTENDED, lnv_ui_register_extended_widgets, "SplitView", "VideoView"}, /* not ListView: ComboBox brings it into the last group */
                   {LNV_WIDGETS_PRO, lnv_ui_register_pro_widgets, "TextArea", "MenuBar"}};
    LnvResult (*const pointer)(LnvUi *, uint32_t) = lnv_ui_register_builtin_widgets; /* no "(" after it: the function */
    uint32_t way, i, k, evaluated = 0u;
    for (way = 0u; way < 5u; ++way) {
        for (i = 0u; i < 4u; ++i) {
            const LnvContextDesc cd = lnv_context_desc_default();
            const uint32_t group = groups[i].group;
            LnvContext *ctx = NULL;
            LnvUi *ui = NULL;
            LnvWidgetClassId id = 0u;
            LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
            LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
            LNV_CHECK_OK(lnv_ui_register_builtin_widgets(ui, 0u));
            LNV_CHECK_EQ_INT(lnv_ui_register_builtin_widgets(ui, group | 0x10u), LNV_ERR_INVALID_ARGUMENT);
            LNV_CHECK_EQ_INT((lnv_ui_register_builtin_widgets)(ui, group | 0x80000000u), LNV_ERR_INVALID_ARGUMENT);
            for (k = 0u; k < 4u; ++k) LNV_CHECK_EQ_INT(lnv_ui_find_widget(ui, groups[k].first, &id), LNV_ERR_NOT_FOUND); /* nothing was registered */
            for (k = 0u; k < 2u; ++k) { /* the second time everything is there already */
                switch (way) {
                case 0u: LNV_CHECK_OK(lnv_ui_register_builtin_widgets(ui, group)); break;
                case 1u: LNV_CHECK_OK((lnv_ui_register_builtin_widgets)(ui, group)); break;
                case 2u: LNV_CHECK_OK(pointer(ui, group)); break;
                case 3u: LNV_CHECK_OK(groups[i].of_its_own(ui)); break;
                default: LNV_CHECK_OK(lnv_ui_register_builtin_widgets((++evaluated, ui), group)); break; /* its arguments once each */
                }
            }
            for (k = 0u; k < 4u; ++k) {
                const LnvResult want = k == i ? LNV_OK : LNV_ERR_NOT_FOUND;
                LNV_CHECK_EQ_INT(lnv_ui_find_widget(ui, groups[k].first, &id), want);
                LNV_CHECK_EQ_INT(lnv_ui_find_widget(ui, groups[k].last, &id), want);
            }
            lnv_ui_destroy(ui);
            lnv_context_destroy(ctx);
        }
    }
    LNV_CHECK_EQ_U64(evaluated, 8u);
}

LNV_TEST_SUITE(ui_widgets_basic) = {
    {"ui.widgets.basic.panel_window_icon_and_semantics", test_panel_window_icon_and_semantics},
    {"ui.widgets.basic.text_wrap_max_lines_engine_and_zero_alloc", test_text_wrap_max_lines_engine_and_zero_alloc},
    {"ui.widgets.basic.button_keyboard_pointer_command_and_variants", test_button_keyboard_pointer_command_and_variants},
    {"ui.widgets.basic.button_variant_theme_and_text_hover_zero_alloc", test_button_variant_theme_and_text_hover_zero_alloc},
    {"ui.widgets.basic.panel_min_height_baseline_alignment", test_panel_min_height_baseline_alignment},
    {"ui.widgets.basic.headless_text_measure_extreme_width_no_ub", test_headless_text_measure_extreme_width_no_ub},
    {"ui.widgets.basic.headless_text_field_hit_test_extreme_x_no_ub", test_headless_text_field_hit_test_extreme_x_no_ub},
    {"ui.widgets.basic.headless_text_area_hit_test_extreme_x_no_ub", test_headless_text_area_hit_test_extreme_x_no_ub},
    {"ui.widgets.basic.enum_property_ordinals_match_c_constants", test_enum_property_ordinals_match_c_constants},
    {"ui.widgets.basic.groups_of_widgets", test_groups_of_widgets},
};
LNV_TEST_SUITE_COUNT(ui_widgets_basic);
