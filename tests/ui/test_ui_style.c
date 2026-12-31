/*
 * Lunivect UI style & theme unit tests (T2-UI-01 PR 2, RFC-0011 §8, §14):
 * built-in themes/densities/accent, any-thread theme safety, selector precedence,
 * derived-token override, subtree theme scoping, disabled propagation, style transitions
 * (incl. solid Brush color interpolation + reduced motion), and steady-state zero-alloc proof.
 * SPDX-License-Identifier: MIT
 */
#include "lnv_test.h"
#include "lunivect/ui.h"
#include "lunivect/ui_custom.h"
#include "lunivect/ui_pro.h"
#include "lunivect/ui_widgets.h"
#include "ui_internal.h"
#include "widgets/widget_common.h"

#include <math.h>
#include <string.h>

/* ==== Counting allocator wrapper ============================================================= */

typedef struct StyleCountAlloc {
    uint64_t allocs;
    uint64_t reallocs;
    uint64_t frees;
    uint64_t live_bytes;
} StyleCountAlloc;

static void *sca_alloc(void *user, size_t size, size_t align)
{
    StyleCountAlloc *s = (StyleCountAlloc *)user;
    void *p = lnv_alloc(lnv_default_allocator(), size, align);
    if (p != NULL) {
        s->allocs++;
        s->live_bytes += size;
    }
    return p;
}

static void *sca_realloc(void *user, void *ptr, size_t old_size, size_t new_size, size_t align)
{
    StyleCountAlloc *s = (StyleCountAlloc *)user;
    void *p = lnv_realloc(lnv_default_allocator(), ptr, old_size, new_size, align);
    if (p != NULL) {
        s->reallocs++;
        s->live_bytes = s->live_bytes - old_size + new_size;
    }
    return p;
}

static void sca_free(void *user, void *ptr, size_t size, size_t align)
{
    StyleCountAlloc *s = (StyleCountAlloc *)user;
    if (ptr != NULL) {
        s->frees++;
        s->live_bytes -= size;
    }
    lnv_free(lnv_default_allocator(), ptr, size, align);
}

/* ==== Helpers ================================================================================ */

static LnvValue tv_none(void)
{
    LnvValue v;
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_NONE;
    return v;
}

static LnvValue tv_float(float f)
{
    LnvValue v;
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_FLOAT;
    v.u.f = f;
    return v;
}

static LnvValue tv_color(LnvColor8 c)
{
    LnvValue v;
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_COLOR;
    v.u.color = c;
    return v;
}

static LnvResult register_styled_widgets(LnvUi *ui, LnvWidgetClassId *out_panel, LnvWidgetClassId *out_btn)
{
    LnvWidgetClassDesc pd, bd;
    LnvResult r;

    memset(&pd, 0, sizeof(pd));
    pd.size = (uint32_t)sizeof(pd);
    pd.name = "Panel";
    pd.base = "Control";
    pd.content = LNV_CONTENT_MULTIPLE;
    r = lnv_ui_register_widget(ui, &pd, out_panel);
    if (r != LNV_OK) return r;

    memset(&bd, 0, sizeof(bd));
    bd.size = (uint32_t)sizeof(bd);
    bd.name = "Button";
    bd.base = "Control";
    bd.content = LNV_CONTENT_SINGLE;
    bd.focusable = true;
    return lnv_ui_register_widget(ui, &bd, out_btn);
}

/* ==== 1. Built-in Themes, Densities, Custom Accent & Any-Thread Safety ======================= */

typedef struct ThemeThreadArg {
    LnvContext *ctx;
    LnvTheme *shared_theme;
    LnvResult create_res;
    LnvResult token_res;
    float font_size;
} ThemeThreadArg;

static void theme_worker_fn(void *user)
{
    ThemeThreadArg *a = (ThemeThreadArg *)user;
    LnvTheme *local = NULL;
    LnvValue v;
    lnv_theme_retain(a->shared_theme);
    a->token_res = lnv_theme_token(a->shared_theme, "font.size", &v);
    if (a->token_res == LNV_OK && v.type == LNV_VALUE_FLOAT) a->font_size = v.u.f;
    a->create_res = lnv_theme_create_builtin(a->ctx, LNV_BUILTIN_THEME_DARK, NULL, &local);
    if (local != NULL) lnv_theme_release(local);
    lnv_theme_release(a->shared_theme);
}

static void test_builtin_themes_and_threads(void)
{
    LnvContext *ctx = NULL, *ctx2 = NULL;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvTheme *light = NULL, *dark = NULL, *hc = NULL, *compact = NULL, *comfortable = NULL, *accented = NULL;
    LnvTheme *bad = NULL;
    LnvBuiltinThemeOptions opts;
    LnvValue v;
    LnvUi *ui = NULL;
    LnvThread *t1 = NULL, *t2 = NULL;
    ThemeThreadArg a1, a2;

    cd.flags |= LNV_CONTEXT_CHECK_THREAD;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_context_create(&cd, &ctx2) == LNV_OK);

    /* Invalid built-in theme / options rejected. */
    LNV_CHECK_EQ_INT(lnv_theme_create_builtin(ctx, 99u, NULL, &bad), LNV_ERR_INVALID_ARGUMENT);
    opts = lnv_builtin_theme_options_default();
    opts.size = 4u;
    LNV_CHECK_EQ_INT(lnv_theme_create_builtin(ctx, LNV_BUILTIN_THEME_LIGHT, &opts, &bad), LNV_ERR_INVALID_ARGUMENT);
    opts = lnv_builtin_theme_options_default();
    opts.density = 9u;
    LNV_CHECK_EQ_INT(lnv_theme_create_builtin(ctx, LNV_BUILTIN_THEME_LIGHT, &opts, &bad), LNV_ERR_INVALID_ARGUMENT);

    /* Light, Dark, High Contrast + 3 densities. */
    LNV_REQUIRE(lnv_theme_create_builtin(ctx, LNV_BUILTIN_THEME_LIGHT, NULL, &light) == LNV_OK);
    LNV_REQUIRE(lnv_theme_create_builtin(ctx, LNV_BUILTIN_THEME_DARK, NULL, &dark) == LNV_OK);
    LNV_REQUIRE(lnv_theme_create_builtin(ctx, LNV_BUILTIN_THEME_HIGH_CONTRAST, NULL, &hc) == LNV_OK);

    LNV_CHECK_OK(lnv_theme_token(light, "control.height", &v));
    LNV_CHECK_EQ_U64(v.type, LNV_VALUE_LENGTH);
    LNV_CHECK_NEAR(v.u.length.value, 28.0f, 1e-5f);
    LNV_CHECK_EQ_U64(v.u.length.unit, LNV_UNIT_DP);

    opts = lnv_builtin_theme_options_default();
    opts.density = LNV_DENSITY_COMPACT;
    LNV_REQUIRE(lnv_theme_create_builtin(ctx, LNV_BUILTIN_THEME_DARK, &opts, &compact) == LNV_OK);
    LNV_CHECK_OK(lnv_theme_token(compact, "control.height", &v));
    LNV_CHECK_NEAR(v.u.length.value, 24.0f, 1e-5f);

    opts.density = LNV_DENSITY_COMFORTABLE;
    LNV_REQUIRE(lnv_theme_create_builtin(ctx, LNV_BUILTIN_THEME_LIGHT, &opts, &comfortable) == LNV_OK);
    LNV_CHECK_OK(lnv_theme_token(comfortable, "control.height", &v));
    LNV_CHECK_NEAR(v.u.length.value, 36.0f, 1e-5f);

    /* Dark vs Light background differs; High Contrast has distinct border. */
    {
        LnvValue bg_l, bg_d, bg_h;
        LNV_CHECK_OK(lnv_theme_token(light, "window.background", &bg_l));
        LNV_CHECK_OK(lnv_theme_token(dark, "window.background", &bg_d));
        LNV_CHECK_OK(lnv_theme_token(hc, "window.background", &bg_h));
        LNV_CHECK(bg_l.u.color.r > 200u);
        LNV_CHECK(bg_d.u.color.r < 40u);
        LNV_CHECK_EQ_U64(bg_h.u.color.r, 0u);
    }

    /* Custom accent overrides accent tokens + chooses high-contrast accentText. */
    opts = lnv_builtin_theme_options_default();
    opts.accent = lnv_color8(245u, 235u, 120u, 255u); /* bright yellow -> black text */
    LNV_REQUIRE(lnv_theme_create_builtin(ctx, LNV_BUILTIN_THEME_DARK, &opts, &accented) == LNV_OK);
    LNV_CHECK_OK(lnv_theme_token(accented, "color.accent", &v));
    LNV_CHECK_EQ_U64(v.u.color.r, 245u);
    LNV_CHECK_EQ_U64(v.u.color.g, 235u);
    LNV_CHECK_OK(lnv_theme_token(accented, "color.accentText", &v));
    LNV_CHECK_EQ_U64(v.u.color.r, 0u);
    LNV_CHECK_EQ_U64(v.u.color.g, 0u);
    LNV_CHECK_EQ_U64(v.u.color.b, 0u);
    LNV_CHECK_EQ_INT(lnv_theme_token(accented, "no.such.token", &v), LNV_ERR_NOT_FOUND);

    /* Any-thread safety: two worker threads create, query, retain, and release themes concurrently. */
    memset(&a1, 0, sizeof(a1));
    memset(&a2, 0, sizeof(a2));
    a1.ctx = ctx;
    a1.shared_theme = light;
    a2.ctx = ctx;
    a2.shared_theme = compact;
    LNV_REQUIRE(lnv_thread_create(NULL, theme_worker_fn, &a1, "th_w1", &t1) == LNV_OK);
    LNV_REQUIRE(lnv_thread_create(NULL, theme_worker_fn, &a2, "th_w2", &t2) == LNV_OK);
    lnv_thread_join(t1);
    lnv_thread_join(t2);
    LNV_CHECK_OK(a1.create_res);
    LNV_CHECK_OK(a1.token_res);
    LNV_CHECK_NEAR(a1.font_size, 14.0f, 1e-5f);
    LNV_CHECK_OK(a2.create_res);
    LNV_CHECK_OK(a2.token_res);
    LNV_CHECK_NEAR(a2.font_size, 13.0f, 1e-5f);

    /* Cross-context theme rejected. */
    LNV_REQUIRE(lnv_ui_create(ctx2, NULL, &ui) == LNV_OK);
    LNV_CHECK_EQ_INT(lnv_ui_set_theme(ui, dark), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_node_set_theme(ui, lnv_ui_root(ui), dark), LNV_ERR_INVALID_ARGUMENT);
    {
        LnvThemeDesc td = lnv_theme_desc_default();
        td.base = dark;
        LNV_CHECK_EQ_INT(lnv_theme_create(ctx2, &td, &bad), LNV_ERR_INVALID_ARGUMENT);
    }
    lnv_ui_destroy(ui);

    lnv_theme_release(accented);
    lnv_theme_release(comfortable);
    lnv_theme_release(compact);
    lnv_theme_release(hc);
    lnv_theme_release(dark);
    lnv_theme_release(light);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx2), 0u);
    lnv_context_destroy(ctx2);
    lnv_context_destroy(ctx);
}

/* ==== 2. Selector Precedence, Derived-Token Override, Subtree Scope & Bad-Setter Tolerance === */

static void test_selector_precedence_and_scopes(void)
{
    LnvContext *ctx = NULL;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvUi *ui = NULL;
    LnvWidgetClassId panel_id = 0u, btn_id = 0u;
    LnvNode root, panel = {0u}, btn = {0u}, btn2 = {0u};
    LnvTheme *base_th = NULL, *derived_th = NULL, *sub_th = NULL;
    LnvValue v;

    cd.flags |= LNV_CONTEXT_CHECK_THREAD;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(register_styled_widgets(ui, &panel_id, &btn_id) == LNV_OK);

    root = lnv_ui_root(ui);
    LNV_REQUIRE(lnv_node_create(ui, panel_id, &panel) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, btn_id, &btn) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, btn_id, &btn2) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, root, panel) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, panel, btn) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, root, btn2) == LNV_OK);

    /* Built-in Default Light theme automatically styles Root, Panel, and Button! */
    LNV_CHECK_OK(lnv_ui_update(ui));
    LNV_CHECK_EQ_U64(lnv_node_value_source(ui, btn, LNV_PROP_BACKGROUND), LNV_SOURCE_STYLE_TYPE);
    LNV_CHECK_OK(lnv_node_get(ui, btn, LNV_PROP_MIN_HEIGHT, &v));
    LNV_CHECK_NEAR(v.u.length.value, 28.0f, 1e-5f);

    /* Adding "primary" class promotes btn background to STYLE_CLASS with color.accent. */
    LNV_CHECK_OK(lnv_node_add_class(ui, btn, "primary"));
    LNV_CHECK(lnv_node_has_class(ui, btn, "primary"));
    LNV_CHECK_OK(lnv_ui_update(ui));
    LNV_CHECK_EQ_U64(lnv_node_value_source(ui, btn, LNV_PROP_BACKGROUND), LNV_SOURCE_STYLE_CLASS);
    LNV_CHECK_OK(lnv_node_get(ui, btn, LNV_PROP_BACKGROUND, &v));
    LNV_CHECK_EQ_U64(v.u.brush.kind, LNV_PAINT_SOLID);
    LNV_CHECK_EQ_U64(v.u.brush.color.r, 37u); /* Light theme color.accent #2563EB */
    LNV_CHECK_EQ_U64(v.u.brush.color.g, 99u);
    LNV_CHECK_EQ_U64(v.u.brush.color.b, 235u);

    /* Custom base + derived theme:
       - Base defines token "my.color" = red and rule Control -> foreground = token("my.color")
         plus invalid/unknown setters (skipped with warning, theme still succeeds).
       - Derived overrides "my.color" = green, adds multi-class rule Button.primary.large,
         and adds state rule Button:checked (beats class rule). */
    {
        LnvThemeToken base_tokens[1] = {
            {"my.color", tv_color(lnv_color8(200u, 10u, 10u, 255u))},
        };
        LnvStyleSetter s_ctrl[4] = {
            {"foreground", tv_none(), "my.color", 0, lnv_easing_preset(LNV_EASE_LINEAR)},
            {"opacity", tv_float(0.9f), NULL, 0, lnv_easing_preset(LNV_EASE_LINEAR)},
            {"noSuchProperty", tv_float(1.0f), NULL, 0, lnv_easing_preset(LNV_EASE_LINEAR)},
            {"opacity", tv_color(lnv_color8(1u, 2u, 3u, 255u)), NULL, 0, lnv_easing_preset(LNV_EASE_LINEAR)},
        };
        LnvStyleSetter s_bad_tok[1] = {
            {"foreground", tv_none(), "missing.token", 0, lnv_easing_preset(LNV_EASE_LINEAR)},
        };
        LnvStyleRule base_rules[3] = {
            {"Control", NULL, 0u, s_ctrl, 4u},
            {"Button", NULL, 0u, s_bad_tok, 1u},
            {"GhostWidget", NULL, 0u, s_ctrl, 1u},
        };
        LnvThemeDesc td = lnv_theme_desc_default();
        td.tokens = base_tokens;
        td.token_count = 1u;
        td.rules = base_rules;
        td.rule_count = 3u;
        LNV_REQUIRE(lnv_theme_create(ctx, &td, &base_th) == LNV_OK);
    }
    {
        LnvThemeToken drv_tokens[1] = {
            {"my.color", tv_color(lnv_color8(10u, 180u, 20u, 255u))},
        };
        LnvStyleSetter s_cls[1] = {
            {"opacity", tv_float(0.75f), NULL, 0, lnv_easing_preset(LNV_EASE_LINEAR)},
        };
        LnvStyleSetter s_state[1] = {
            {"opacity", tv_float(0.5f), NULL, 0, lnv_easing_preset(LNV_EASE_LINEAR)},
        };
        LnvStyleRule drv_rules[2] = {
            {"Button", "primary.large", 0u, s_cls, 1u},
            {"Button", NULL, LNV_STATE_CHECKED, s_state, 1u},
        };
        LnvThemeDesc td = lnv_theme_desc_default();
        td.base = base_th;
        td.tokens = drv_tokens;
        td.token_count = 1u;
        td.rules = drv_rules;
        td.rule_count = 2u;
        LNV_REQUIRE(lnv_theme_create(ctx, &td, &derived_th) == LNV_OK);
    }

    LNV_CHECK_OK(lnv_ui_set_theme(ui, derived_th));
    LNV_CHECK_OK(lnv_ui_update(ui));

    /* Base rule on "Control" matched subclass "Button" AND resolved derived token "my.color" = green! */
    LNV_CHECK_OK(lnv_node_get(ui, btn, LNV_PROP_FOREGROUND, &v));
    LNV_CHECK_EQ_U64(v.u.color.r, 10u);
    LNV_CHECK_EQ_U64(v.u.color.g, 180u);
    LNV_CHECK_EQ_U64(v.u.color.b, 20u);
    /* Only "primary" attached so far -> multi-class "primary.large" does NOT match yet -> 0.9 from Control. */
    LNV_CHECK_NEAR(lnv_node_get_float(ui, btn, LNV_PROP_OPACITY), 0.9f, 1e-5f);
    LNV_CHECK_EQ_U64(lnv_node_value_source(ui, btn, LNV_PROP_OPACITY), LNV_SOURCE_STYLE_TYPE);

    /* Add "large" -> "primary.large" matches -> STYLE_CLASS (0.75) beats STYLE_TYPE (0.9). */
    LNV_CHECK_OK(lnv_node_add_class(ui, btn, "large"));
    LNV_CHECK_OK(lnv_ui_update(ui));
    LNV_CHECK_NEAR(lnv_node_get_float(ui, btn, LNV_PROP_OPACITY), 0.75f, 1e-5f);
    LNV_CHECK_EQ_U64(lnv_node_value_source(ui, btn, LNV_PROP_OPACITY), LNV_SOURCE_STYLE_CLASS);

    /* Set CHECKED -> STYLE_STATE (0.5) beats STYLE_CLASS (0.75). */
    LNV_CHECK_OK(lnv_node_set_state(ui, btn, LNV_STATE_CHECKED, true));
    LNV_CHECK_OK(lnv_ui_update(ui));
    LNV_CHECK_NEAR(lnv_node_get_float(ui, btn, LNV_PROP_OPACITY), 0.5f, 1e-5f);
    LNV_CHECK_EQ_U64(lnv_node_value_source(ui, btn, LNV_PROP_OPACITY), LNV_SOURCE_STYLE_STATE);

    /* LOCAL (0.25) beats STYLE_STATE (0.5); clear reverts to STYLE_STATE (0.5). */
    LNV_CHECK_OK(lnv_node_set_float(ui, btn, LNV_PROP_OPACITY, 0.25f));
    LNV_CHECK_NEAR(lnv_node_get_float(ui, btn, LNV_PROP_OPACITY), 0.25f, 1e-5f);
    LNV_CHECK_EQ_U64(lnv_node_value_source(ui, btn, LNV_PROP_OPACITY), LNV_SOURCE_LOCAL);
    LNV_CHECK_OK(lnv_node_clear(ui, btn, LNV_PROP_OPACITY));
    LNV_CHECK_NEAR(lnv_node_get_float(ui, btn, LNV_PROP_OPACITY), 0.5f, 1e-5f);
    LNV_CHECK_EQ_U64(lnv_node_value_source(ui, btn, LNV_PROP_OPACITY), LNV_SOURCE_STYLE_STATE);

    /* Subtree theme scope on `panel`: overrides "my.color" to blue ONLY for panel & btn, not btn2! */
    {
        LnvThemeToken sub_tokens[1] = {
            {"my.color", tv_color(lnv_color8(15u, 25u, 240u, 255u))},
        };
        LnvThemeDesc td = lnv_theme_desc_default();
        td.base = derived_th;
        td.tokens = sub_tokens;
        td.token_count = 1u;
        LNV_REQUIRE(lnv_theme_create(ctx, &td, &sub_th) == LNV_OK);
    }
    LNV_CHECK_OK(lnv_node_set_theme(ui, panel, sub_th));
    LNV_CHECK_OK(lnv_ui_update(ui));
    LNV_CHECK_OK(lnv_node_get(ui, btn, LNV_PROP_FOREGROUND, &v));
    LNV_CHECK_EQ_U64(v.u.color.b, 240u);
    LNV_CHECK_OK(lnv_node_get(ui, btn2, LNV_PROP_FOREGROUND, &v));
    LNV_CHECK_EQ_U64(v.u.color.g, 180u); /* unaffected outside subtree */

    /* Clear subtree theme scope -> reverts to derived_th (green). */
    LNV_CHECK_OK(lnv_node_set_theme(ui, panel, NULL));
    LNV_CHECK_OK(lnv_ui_update(ui));
    LNV_CHECK_OK(lnv_node_get(ui, btn, LNV_PROP_FOREGROUND, &v));
    LNV_CHECK_EQ_U64(v.u.color.g, 180u);

    lnv_theme_release(sub_th);
    lnv_theme_release(derived_th);
    lnv_theme_release(base_th);
    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

/* ==== 3. Node States, Class Validation & Subtree Disabled Propagation ======================== */

static void test_states_classes_and_disabled(void)
{
    LnvContext *ctx = NULL;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvUi *ui = NULL;
    LnvWidgetClassId panel_id = 0u, btn_id = 0u;
    LnvNode root, panel = {0u}, btn = {0u};

    cd.flags |= LNV_CONTEXT_CHECK_THREAD;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(register_styled_widgets(ui, &panel_id, &btn_id) == LNV_OK);

    root = lnv_ui_root(ui);
    LNV_REQUIRE(lnv_node_create(ui, panel_id, &panel) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, btn_id, &btn) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, root, panel) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, panel, btn) == LNV_OK);

    /* Reject UI-managed & reserved state bits; allow CHECKED/SELECTED/INVALID/CUSTOM. */
    LNV_CHECK_EQ_INT(lnv_node_set_state(ui, btn, LNV_STATE_HOVER, true), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_node_set_state(ui, btn, LNV_STATE_PRESSED, true), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_node_set_state(ui, btn, LNV_STATE_FOCUSED, true), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_node_set_state(ui, btn, LNV_STATE_FOCUS_VISIBLE, true), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_node_set_state(ui, btn, LNV_STATE_DISABLED, true), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_node_set_state(ui, btn, 0x0100u, true), LNV_ERR_INVALID_ARGUMENT);

    LNV_CHECK_OK(lnv_node_set_state(ui, btn, LNV_STATE_CHECKED | LNV_STATE_CUSTOM_FIRST, true));
    LNV_CHECK_EQ_U64(lnv_node_states(ui, btn), LNV_STATE_CHECKED | LNV_STATE_CUSTOM_FIRST);
    LNV_CHECK_OK(lnv_node_set_state(ui, btn, LNV_STATE_CHECKED, false));
    LNV_CHECK_EQ_U64(lnv_node_states(ui, btn), LNV_STATE_CUSTOM_FIRST);

    /* Class name validation & idempotence. */
    LNV_CHECK_EQ_INT(lnv_node_add_class(ui, btn, NULL), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_node_add_class(ui, btn, ""), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_node_add_class(ui, btn, "bad name"), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_node_add_class(ui, btn, "bad.name"), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_node_add_class(ui, btn, "\xFF"), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_OK(lnv_node_add_class(ui, btn, "pill"));
    LNV_CHECK_OK(lnv_node_add_class(ui, btn, "pill")); /* idempotent */
    LNV_CHECK(lnv_node_has_class(ui, btn, "pill"));
    LNV_CHECK_OK(lnv_node_remove_class(ui, btn, "pill"));
    LNV_CHECK_OK(lnv_node_remove_class(ui, btn, "pill")); /* idempotent */
    LNV_CHECK(!lnv_node_has_class(ui, btn, "pill"));

    /* Disabling parent propagates LNV_STATE_DISABLED to child & applies built-in Button:disabled rule! */
    LNV_CHECK_OK(lnv_ui_update(ui));
    LNV_CHECK_NEAR(lnv_node_get_float(ui, btn, LNV_PROP_OPACITY), 1.0f, 1e-5f);
    LNV_CHECK_OK(lnv_node_set_bool(ui, panel, LNV_PROP_ENABLED, false));
    LNV_CHECK_OK(lnv_ui_update(ui));
    LNV_CHECK((lnv_node_states(ui, panel) & LNV_STATE_DISABLED) != 0u);
    LNV_CHECK((lnv_node_states(ui, btn) & LNV_STATE_DISABLED) != 0u);
    LNV_CHECK_NEAR(lnv_node_get_float(ui, btn, LNV_PROP_OPACITY), 0.6f, 1e-5f);

    /* Re-enabling parent clears LNV_STATE_DISABLED and restores opacity to 1.0. */
    LNV_CHECK_OK(lnv_node_set_bool(ui, panel, LNV_PROP_ENABLED, true));
    LNV_CHECK_OK(lnv_ui_update(ui));
    LNV_CHECK((lnv_node_states(ui, btn) & LNV_STATE_DISABLED) == 0u);
    LNV_CHECK_NEAR(lnv_node_get_float(ui, btn, LNV_PROP_OPACITY), 1.0f, 1e-5f);

    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

/* ==== 4. Style Transitions (Solid Brush & Scalar), Reduced Motion & Zero Steady-State Allocs = */

static void test_transitions_reduced_motion_and_zero_alloc(void)
{
    StyleCountAlloc cas;
    LnvAllocator ca;
    LnvContext *ctx = NULL;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvUi *ui = NULL;
    LnvTheme *th = NULL;
    LnvWidgetClassId panel_id = 0u, btn_id = 0u;
    LnvNode btn = {0u};
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    LnvValue v;
    uint64_t allocs_before, reallocs_before;

    memset(&cas, 0, sizeof(cas));
    memset(&ca, 0, sizeof(ca));
    ca = lnv_allocator_init();
    ca.alloc = sca_alloc;
    ca.realloc = sca_realloc;
    ca.free = sca_free;
    ca.user = &cas;

    cd.allocator = &ca;
    cd.flags |= LNV_CONTEXT_CHECK_THREAD;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);

    {
        LnvStyleSetter s_base[4] = {
            {"opacity", tv_float(1.0f), NULL, 100000000LL, lnv_easing_preset(LNV_EASE_LINEAR)},
            {"background", tv_color(lnv_color8(20u, 20u, 20u, 255u)), NULL, 100000000LL,
             lnv_easing_preset(LNV_EASE_LINEAR)},
            {"foreground", tv_color(lnv_color8(10u, 10u, 10u, 255u)), NULL, 100000000LL,
             lnv_easing_preset(LNV_EASE_LINEAR)},
            {"width", lnv_value_length(lnv_length_dp(100.0f)), NULL, 100000000LL,
             lnv_easing_preset(LNV_EASE_LINEAR)},
        };
        LnvStyleSetter s_checked[4] = {
            {"opacity", tv_float(0.5f), NULL, 100000000LL, lnv_easing_preset(LNV_EASE_LINEAR)},
            {"background", tv_color(lnv_color8(220u, 220u, 220u, 255u)), NULL, 100000000LL,
             lnv_easing_preset(LNV_EASE_LINEAR)},
            {"foreground", tv_color(lnv_color8(210u, 210u, 210u, 255u)), NULL, 100000000LL,
             lnv_easing_preset(LNV_EASE_LINEAR)},
            {"width", lnv_value_length(lnv_length_dp(200.0f)), NULL, 100000000LL,
             lnv_easing_preset(LNV_EASE_LINEAR)},
        };
        LnvStyleRule rules[2] = {
            {"Button", NULL, 0u, s_base, 4u},
            {"Button", NULL, LNV_STATE_CHECKED, s_checked, 4u},
        };
        LnvThemeDesc td = lnv_theme_desc_default();
        td.rules = rules;
        td.rule_count = 2u;
        LNV_REQUIRE(lnv_theme_create(ctx, &td, &th) == LNV_OK);
    }

    {
        LnvUiDesc ud = lnv_ui_desc_default();
        ud.theme = th;
        LNV_REQUIRE(lnv_ui_create(ctx, &ud, &ui) == LNV_OK);
    }
    LNV_REQUIRE(register_styled_widgets(ui, &panel_id, &btn_id) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, btn_id, &btn) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, lnv_ui_root(ui), btn) == LNV_OK);

    /* Initial warm-up frame: base style applied (slots created, theme compiled). */
    fi.width = 800.0f;
    fi.height = 600.0f;
    fi.content_scale = 1.0f;
    fi.time_ns = 1000000000LL;
    LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(ui));
    LNV_CHECK_NEAR(lnv_node_get_float(ui, btn, LNV_PROP_OPACITY), 1.0f, 1e-5f);
    LNV_CHECK_OK(lnv_node_get(ui, btn, LNV_PROP_BACKGROUND, &v));
    LNV_CHECK_EQ_U64(v.u.brush.color.r, 20u);

    /* First transition cycle (verifies smooth interpolation + warms LnvAnimDriver's lazy buffers). */
    LNV_CHECK_OK(lnv_node_set_state(ui, btn, LNV_STATE_CHECKED, true));
    LNV_CHECK_OK(lnv_ui_update(ui));
    /* At t=0ms of transition: animation layer holds old value (1.0 / rgb=20) so no 1-frame jump. */
    LNV_CHECK(lnv_ui_needs_frame(ui, NULL));
    LNV_CHECK_EQ_U64(lnv_node_value_source(ui, btn, LNV_PROP_OPACITY), LNV_SOURCE_ANIMATION);
    LNV_CHECK_NEAR(lnv_node_get_float(ui, btn, LNV_PROP_OPACITY), 1.0f, 1e-4f);

    /* Advance 50ms -> halfway through linear transition! */
    fi.time_ns += 50000000LL;
    LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(ui));
    LNV_CHECK_NEAR(lnv_node_get_float(ui, btn, LNV_PROP_OPACITY), 0.75f, 1e-3f);
    LNV_CHECK_OK(lnv_node_get(ui, btn, LNV_PROP_BACKGROUND, &v));
    LNV_CHECK(v.u.brush.kind == LNV_PAINT_SOLID && v.u.brush.color.r > 60u && v.u.brush.color.r < 210u);

    /* Advance another 50ms -> transition completes, animation layer clears, STYLE_STATE shines through. */
    fi.time_ns += 50000000LL;
    LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(ui));
    LNV_CHECK_EQ_U64(lnv_node_value_source(ui, btn, LNV_PROP_OPACITY), LNV_SOURCE_STYLE_STATE);
    LNV_CHECK_NEAR(lnv_node_get_float(ui, btn, LNV_PROP_OPACITY), 0.5f, 1e-5f);
    LNV_CHECK_OK(lnv_node_get(ui, btn, LNV_PROP_BACKGROUND, &v));
    LNV_CHECK_EQ_U64(v.u.brush.color.r, 220u);
    LNV_CHECK(!lnv_ui_needs_frame(ui, NULL));

    /* Return to unchecked before measuring steady-state zero allocations. */
    LNV_CHECK_OK(lnv_node_set_state(ui, btn, LNV_STATE_CHECKED, false));
    LNV_CHECK_OK(lnv_ui_update(ui));
    fi.time_ns += 100000000LL;
    LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(ui));
    LNV_CHECK_NEAR(lnv_node_get_float(ui, btn, LNV_PROP_OPACITY), 1.0f, 1e-5f);

    /* Steady state: 5 full ON/OFF state transition cycles MUST allocate ZERO heap bytes (RFC-0011 §14). */
    allocs_before = cas.allocs;
    reallocs_before = cas.reallocs;
    {
        uint32_t cyc;
        for (cyc = 0u; cyc < 5u; ++cyc) {
            LNV_CHECK_OK(lnv_node_set_state(ui, btn, LNV_STATE_CHECKED, true));
            LNV_CHECK_OK(lnv_ui_update(ui));
            fi.time_ns += 50000000LL;
            LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
            LNV_CHECK_OK(lnv_ui_update(ui));
            LNV_CHECK_NEAR(lnv_node_get_float(ui, btn, LNV_PROP_OPACITY), 0.75f, 1e-3f);
            fi.time_ns += 50000000LL;
            LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
            LNV_CHECK_OK(lnv_ui_update(ui));
            LNV_CHECK_NEAR(lnv_node_get_float(ui, btn, LNV_PROP_OPACITY), 0.5f, 1e-5f);

            LNV_CHECK_OK(lnv_node_set_state(ui, btn, LNV_STATE_CHECKED, false));
            LNV_CHECK_OK(lnv_ui_update(ui));
            fi.time_ns += 50000000LL;
            LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
            LNV_CHECK_OK(lnv_ui_update(ui));
            LNV_CHECK_NEAR(lnv_node_get_float(ui, btn, LNV_PROP_OPACITY), 0.75f, 1e-3f);
            fi.time_ns += 50000000LL;
            LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
            LNV_CHECK_OK(lnv_ui_update(ui));
            LNV_CHECK_NEAR(lnv_node_get_float(ui, btn, LNV_PROP_OPACITY), 1.0f, 1e-5f);
        }
    }
    LNV_CHECK_EQ_U64(cas.allocs - allocs_before, 0u);
    LNV_CHECK_EQ_U64(cas.reallocs - reallocs_before, 0u);

    /* Reduced motion (RFC-0046 §7 amending RFC-0011 §8): color, brush, and opacity transitions keep
       running, while all other properties (such as width) snap immediately on the same update. */
    lnv_anim_driver_set_reduced_motion(lnv_ui_anim_driver(ui), true);
    LNV_CHECK_OK(lnv_node_set_state(ui, btn, LNV_STATE_CHECKED, true));
    LNV_CHECK_OK(lnv_ui_update(ui));
    /* Width snaps immediately (no animation). */
    LNV_CHECK_EQ_U64(lnv_node_value_source(ui, btn, LNV_PROP_WIDTH), LNV_SOURCE_STYLE_STATE);
    LNV_CHECK_OK(lnv_node_get(ui, btn, LNV_PROP_WIDTH, &v));
    LNV_CHECK_NEAR(v.u.length.value, 200.0f, 1e-4f);
    /* Opacity, background (brush), and foreground (color) continue transitioning! */
    LNV_CHECK(lnv_ui_needs_frame(ui, NULL));
    LNV_CHECK_EQ_U64(lnv_node_value_source(ui, btn, LNV_PROP_OPACITY), LNV_SOURCE_ANIMATION);
    LNV_CHECK_EQ_U64(lnv_node_value_source(ui, btn, LNV_PROP_BACKGROUND), LNV_SOURCE_ANIMATION);
    LNV_CHECK_EQ_U64(lnv_node_value_source(ui, btn, LNV_PROP_FOREGROUND), LNV_SOURCE_ANIMATION);
    fi.time_ns += 50000000LL;
    LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(ui));
    LNV_CHECK_NEAR(lnv_node_get_float(ui, btn, LNV_PROP_OPACITY), 0.75f, 1e-3f);
    LNV_CHECK_OK(lnv_node_get(ui, btn, LNV_PROP_BACKGROUND, &v));
    LNV_CHECK(v.u.brush.kind == LNV_PAINT_SOLID && v.u.brush.color.r > 60u && v.u.brush.color.r < 210u);
    LNV_CHECK_OK(lnv_node_get(ui, btn, LNV_PROP_FOREGROUND, &v));
    LNV_CHECK(v.type == LNV_VALUE_COLOR && v.u.color.r > 50u && v.u.color.r < 190u);
    fi.time_ns += 50000000LL;
    LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(ui));
    LNV_CHECK_EQ_U64(lnv_node_value_source(ui, btn, LNV_PROP_OPACITY), LNV_SOURCE_STYLE_STATE);
    LNV_CHECK_NEAR(lnv_node_get_float(ui, btn, LNV_PROP_OPACITY), 0.5f, 1e-5f);
    LNV_CHECK(!lnv_ui_needs_frame(ui, NULL));
    lnv_anim_driver_set_reduced_motion(lnv_ui_anim_driver(ui), false);

    /* Explicit lnv_node_animate is NOT clobbered by a state transition. */
    {
        LnvValue to_val = tv_float(0.2f);
        LNV_CHECK_OK(lnv_node_animate_to(ui, btn, LNV_PROP_OPACITY, &to_val, 200000000LL,
                                         lnv_easing_preset(LNV_EASE_LINEAR), NULL));
        LNV_CHECK_OK(lnv_node_set_state(ui, btn, LNV_STATE_CHECKED, false));
        fi.time_ns += 100000000LL;
        LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
        LNV_CHECK_OK(lnv_ui_update(ui));
        LNV_CHECK_EQ_U64(lnv_node_value_source(ui, btn, LNV_PROP_OPACITY), LNV_SOURCE_ANIMATION);
        LNV_CHECK_NEAR(lnv_node_get_float(ui, btn, LNV_PROP_OPACITY), 0.35f, 1e-3f);
    }

    lnv_theme_release(th);
    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

/* ==== 5. Gradient Brush State Toggle Zero-Alloc Proof ======================================== */

static void test_gradient_brush_state_zero_alloc(void)
{
    StyleCountAlloc cas;
    LnvAllocator ca;
    LnvContext *ctx = NULL;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvUi *ui = NULL;
    LnvTheme *th = NULL;
    LnvWidgetClassId panel_id = 0u, btn_id = 0u;
    LnvNode btn = {0u};
    LnvValue v;
    uint64_t allocs_before, reallocs_before;
    uint32_t i;

    memset(&cas, 0, sizeof(cas));
    memset(&ca, 0, sizeof(ca));
    ca = lnv_allocator_init();
    ca.alloc = sca_alloc;
    ca.realloc = sca_realloc;
    ca.free = sca_free;
    ca.user = &cas;

    cd.allocator = &ca;
    cd.flags |= LNV_CONTEXT_CHECK_THREAD;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);

    {
        LnvGradientStop base_stops[3] = {
            {0.0f, {20u, 30u, 40u, 255u}},
            {0.5f, {60u, 90u, 120u, 255u}},
            {1.0f, {10u, 15u, 20u, 255u}},
        };
        LnvGradientStop state_stops[3] = {
            {0.0f, {250u, 80u, 40u, 255u}},
            {0.5f, {240u, 180u, 60u, 255u}},
            {1.0f, {220u, 240u, 90u, 255u}},
        };
        LnvValue b_base, b_state;
        LnvStyleSetter s_base[1], s_state[1];
        LnvStyleRule rules[2];
        LnvThemeDesc td = lnv_theme_desc_default();

        memset(&b_base, 0, sizeof(b_base));
        b_base.type = LNV_VALUE_BRUSH;
        b_base.u.brush.kind = LNV_PAINT_LINEAR_GRADIENT;
        b_base.u.brush.p0 = lnv_vec2(0.0f, 0.0f);
        b_base.u.brush.p1 = lnv_vec2(1.0f, 1.0f);
        b_base.u.brush.stops = base_stops;
        b_base.u.brush.stop_count = 3u;
        b_base.u.brush.spread = LNV_GRADIENT_PAD;

        memset(&b_state, 0, sizeof(b_state));
        b_state.type = LNV_VALUE_BRUSH;
        b_state.u.brush.kind = LNV_PAINT_RADIAL_GRADIENT;
        b_state.u.brush.p0 = lnv_vec2(0.5f, 0.5f);
        b_state.u.brush.radius = 0.8f;
        b_state.u.brush.stops = state_stops;
        b_state.u.brush.stop_count = 3u;
        b_state.u.brush.spread = LNV_GRADIENT_PAD;

        s_base[0].property = "background";
        s_base[0].value = b_base;
        s_base[0].token = NULL;
        s_base[0].transition_ns = 0;
        s_base[0].transition_easing = lnv_easing_preset(LNV_EASE_LINEAR);

        s_state[0].property = "background";
        s_state[0].value = b_state;
        s_state[0].token = NULL;
        s_state[0].transition_ns = 0;
        s_state[0].transition_easing = lnv_easing_preset(LNV_EASE_LINEAR);

        rules[0].widget = "Button";
        rules[0].style_class = NULL;
        rules[0].states = 0u;
        rules[0].setters = s_base;
        rules[0].setter_count = 1u;

        rules[1].widget = "Button";
        rules[1].style_class = NULL;
        rules[1].states = LNV_STATE_CHECKED;
        rules[1].setters = s_state;
        rules[1].setter_count = 1u;

        td.rules = rules;
        td.rule_count = 2u;
        LNV_REQUIRE(lnv_theme_create(ctx, &td, &th) == LNV_OK);
    }

    {
        LnvUiDesc ud = lnv_ui_desc_default();
        ud.theme = th;
        LNV_REQUIRE(lnv_ui_create(ctx, &ud, &ui) == LNV_OK);
    }
    LNV_REQUIRE(register_styled_widgets(ui, &panel_id, &btn_id) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, btn_id, &btn) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, lnv_ui_root(ui), btn) == LNV_OK);

    /* Warm up both style sets (base linear gradient + checked radial gradient). */
    LNV_CHECK_OK(lnv_ui_update(ui));
    LNV_CHECK_OK(lnv_node_get(ui, btn, LNV_PROP_BACKGROUND, &v));
    LNV_CHECK_EQ_U64(v.u.brush.kind, LNV_PAINT_LINEAR_GRADIENT);
    LNV_CHECK_EQ_U64(v.u.brush.stop_count, 3u);
    LNV_CHECK_EQ_U64(v.u.brush.stops[0].color.r, 20u);

    LNV_CHECK_OK(lnv_node_set_state(ui, btn, LNV_STATE_CHECKED, true));
    LNV_CHECK_OK(lnv_ui_update(ui));
    LNV_CHECK_OK(lnv_node_get(ui, btn, LNV_PROP_BACKGROUND, &v));
    LNV_CHECK_EQ_U64(v.u.brush.kind, LNV_PAINT_RADIAL_GRADIENT);
    LNV_CHECK_EQ_U64(v.u.brush.stop_count, 3u);
    LNV_CHECK_EQ_U64(v.u.brush.stops[0].color.r, 250u);

    LNV_CHECK_OK(lnv_node_set_state(ui, btn, LNV_STATE_CHECKED, false));
    LNV_CHECK_OK(lnv_ui_update(ui));

    /* Steady state: 10 back-and-forth gradient state switches MUST allocate ZERO heap bytes! */
    allocs_before = cas.allocs;
    reallocs_before = cas.reallocs;
    for (i = 0u; i < 10u; ++i) {
        LNV_CHECK_OK(lnv_node_set_state(ui, btn, LNV_STATE_CHECKED, true));
        LNV_CHECK_OK(lnv_ui_update(ui));
        LNV_CHECK_OK(lnv_node_get(ui, btn, LNV_PROP_BACKGROUND, &v));
        LNV_CHECK_EQ_U64(v.u.brush.kind, LNV_PAINT_RADIAL_GRADIENT);
        LNV_CHECK_EQ_U64(v.u.brush.stops[0].color.r, 250u);

        LNV_CHECK_OK(lnv_node_set_state(ui, btn, LNV_STATE_CHECKED, false));
        LNV_CHECK_OK(lnv_ui_update(ui));
        LNV_CHECK_OK(lnv_node_get(ui, btn, LNV_PROP_BACKGROUND, &v));
        LNV_CHECK_EQ_U64(v.u.brush.kind, LNV_PAINT_LINEAR_GRADIENT);
        LNV_CHECK_EQ_U64(v.u.brush.stops[0].color.r, 20u);
    }
    LNV_CHECK_EQ_U64(cas.allocs - allocs_before, 0u);
    LNV_CHECK_EQ_U64(cas.reallocs - reallocs_before, 0u);

    lnv_theme_release(th);
    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

/* ==== 6. 10,000-Node Themed Mixed Tree Memory Budget (<= 512 B/node) ========================= */

static void test_themed_10k_node_memory_budget(void)
{
    StyleCountAlloc cas;
    LnvAllocator ca;
    LnvContext *ctx = NULL;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvUi *ui = NULL;
    LnvWidgetClassId row_id = 0u, col_id = 0u, text_id = 0u, btn_id = 0u;
    LnvWidgetClassDesc wd;
    LnvNode root;
    uint64_t bytes_before, bytes_after, per_node;
    uint32_t i, j, created = 0u;

    memset(&cas, 0, sizeof(cas));
    memset(&ca, 0, sizeof(ca));
    ca = lnv_allocator_init();
    ca.alloc = sca_alloc;
    ca.realloc = sca_realloc;
    ca.free = sca_free;
    ca.user = &cas;

    cd.allocator = &ca;
    cd.flags |= LNV_CONTEXT_CHECK_THREAD;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    /* Uses built-in Default Light theme automatically. */
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);

    memset(&wd, 0, sizeof(wd));
    wd.size = (uint32_t)sizeof(wd);
    wd.base = "Control";
    wd.content = LNV_CONTENT_MULTIPLE;
    wd.name = "Row";
    LNV_REQUIRE(lnv_ui_register_widget(ui, &wd, &row_id) == LNV_OK);
    wd.name = "Column";
    LNV_REQUIRE(lnv_ui_register_widget(ui, &wd, &col_id) == LNV_OK);
    wd.content = LNV_CONTENT_NONE;
    wd.name = "Text";
    LNV_REQUIRE(lnv_ui_register_widget(ui, &wd, &text_id) == LNV_OK);
    wd.content = LNV_CONTENT_SINGLE;
    wd.focusable = true;
    wd.name = "Button";
    LNV_REQUIRE(lnv_ui_register_widget(ui, &wd, &btn_id) == LNV_OK);

    root = lnv_ui_root(ui);
    LNV_CHECK_OK(lnv_node_set_float(ui, root, LNV_PROP_FONT_SIZE, 15.0f));
    LNV_CHECK_OK(lnv_node_set_color(ui, root, LNV_PROP_FOREGROUND, lnv_color8(24u, 28u, 36u, 255u)));
    LNV_CHECK_OK(lnv_node_set_string(ui, root, LNV_PROP_FONT_FAMILY, "Inter"));
    LNV_CHECK_OK(lnv_node_set_string(ui, root, LNV_PROP_LANG, "zh-CN"));
    LNV_CHECK_OK(lnv_node_set_enum(ui, root, LNV_PROP_DIRECTION, 1u));

    bytes_before = cas.live_bytes;
    /* 200 Columns * (1 Row + 24 Text + 24 Button, half primary) = 10,000 themed nodes. */
    for (i = 0u; i < 200u; ++i) {
        LnvNode col = {0u}, row = {0u};
        LNV_REQUIRE(lnv_node_create(ui, col_id, &col) == LNV_OK);
        LNV_REQUIRE(lnv_node_append(ui, root, col) == LNV_OK);
        created++;
        LNV_REQUIRE(lnv_node_create(ui, row_id, &row) == LNV_OK);
        LNV_REQUIRE(lnv_node_append(ui, col, row) == LNV_OK);
        created++;
        for (j = 0u; j < 48u; ++j) {
            LnvNode leaf = {0u};
            LnvWidgetClassId cid = (j & 1u) == 0u ? text_id : btn_id;
            LNV_REQUIRE(lnv_node_create(ui, cid, &leaf) == LNV_OK);
            if (cid == btn_id && (j & 2u) != 0u) {
                LNV_REQUIRE(lnv_node_add_class(ui, leaf, "primary") == LNV_OK);
            }
            LNV_REQUIRE(lnv_node_append(ui, row, leaf) == LNV_OK);
            created++;
        }
    }
    LNV_CHECK_EQ_U64(created, 10000u);
    LNV_CHECK_OK(lnv_ui_update(ui));

    /* Spot-check themed Button & primary Button + inherited Text values. */
    {
        LnvNode col = lnv_node_first_child(ui, root);
        LnvNode row = lnv_node_first_child(ui, col);
        LnvNode txt = lnv_node_first_child(ui, row);
        LnvNode btn0 = lnv_node_next_sibling(ui, txt);
        LnvNode txt1 = lnv_node_next_sibling(ui, btn0);
        LnvNode btn1 = lnv_node_next_sibling(ui, txt1);
        LnvValue v;
        LNV_CHECK_NEAR(lnv_node_get_float(ui, txt, LNV_PROP_FONT_SIZE), 15.0f, 1e-5f);
        LNV_CHECK_EQ_U64(lnv_node_value_source(ui, txt, LNV_PROP_FONT_SIZE), LNV_SOURCE_INHERITED);
        LNV_CHECK_OK(lnv_node_get(ui, btn0, LNV_PROP_MIN_HEIGHT, &v));
        LNV_CHECK_NEAR(v.u.length.value, 28.0f, 1e-5f);
        LNV_CHECK_EQ_U64(lnv_node_value_source(ui, btn0, LNV_PROP_MIN_HEIGHT), LNV_SOURCE_STYLE_TYPE);
        LNV_CHECK_OK(lnv_node_get(ui, btn1, LNV_PROP_BACKGROUND, &v));
        LNV_CHECK_EQ_U64(v.u.brush.color.r, 37u); /* Light theme color.accent #2563EB */
        LNV_CHECK_EQ_U64(lnv_node_value_source(ui, btn1, LNV_PROP_BACKGROUND), LNV_SOURCE_STYLE_CLASS);
    }

    bytes_after = cas.live_bytes;
    per_node = (bytes_after - bytes_before) / (uint64_t)created;
    LNV_CHECK(per_node <= 512u);

    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

/* ==== 7. Style Cache Refcounting & GC (Theme Churn, Widget Registration, Post-GC 0-Alloc) ==== */

static void test_cache_gc_themes_registry_and_zero_alloc(void)
{
    StyleCountAlloc cas;
    LnvAllocator alloc;
    LnvContextDesc cdesc = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvUiDesc ud = lnv_ui_desc_default();
    LnvWidgetClassId panel_cls = 0u, btn_cls = 0u, extra_cls = 0u;
    LnvNode root, btn;
    LnvValue v;
    uint64_t bytes_round5 = 0u, bytes_round100 = 0u;
    uint64_t bytes_before_gc = 0u, bytes_after_gc = 0u, bytes_after_restyle = 0u;
    uint32_t r_idx;

    memset(&cas, 0, sizeof(cas));
    memset(&alloc, 0, sizeof(alloc));
    alloc = lnv_allocator_init();
    alloc.alloc = sca_alloc;
    alloc.realloc = sca_realloc;
    alloc.free = sca_free;
    alloc.user = &cas;
    cdesc.allocator = &alloc;

    LNV_REQUIRE(lnv_context_create(&cdesc, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, &ud, &ui) == LNV_OK);
    LNV_REQUIRE(register_styled_widgets(ui, &panel_cls, &btn_cls) == LNV_OK);

    root = lnv_ui_root(ui);
    LNV_REQUIRE(lnv_node_create(ui, btn_cls, &btn) == LNV_OK);
    LNV_REQUIRE(lnv_node_add_class(ui, btn, "primary") == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, root, btn) == LNV_OK);
    LNV_CHECK_OK(lnv_ui_update(ui));

    /* 1. 100 rounds of newly created themes + update + release old theme: live bytes must plateau! */
    for (r_idx = 0u; r_idx < 100u; ++r_idx) {
        LnvBuiltinThemeOptions opt = lnv_builtin_theme_options_default();
        LnvTheme *t = NULL;
        LnvBuiltinTheme which = (r_idx & 1u) ? LNV_BUILTIN_THEME_DARK : LNV_BUILTIN_THEME_LIGHT;
        opt.accent = lnv_color8((uint8_t)(40u + (r_idx % 100u)), 100u, 220u, 255u);
        LNV_REQUIRE(lnv_theme_create_builtin(ctx, which, &opt, &t) == LNV_OK);
        LNV_CHECK_OK(lnv_ui_set_theme(ui, t));
        lnv_theme_release(t);
        LNV_CHECK_OK(lnv_ui_update(ui));
        if (r_idx == 5u) bytes_round5 = cas.live_bytes;
    }
    bytes_round100 = cas.live_bytes;
    LNV_CHECK(bytes_round100 <= bytes_round5);

    /* 2. Warm multiple state combinations on current theme, then register a new widget & update:
          - Unreferenced old-registry style sets (ref_count == 0) MUST be reclaimed immediately;
          - Live node's referenced old-registry style set MUST remain valid (no UAF under ASan);
          - Once live node transitions to new registry version, old style set & compiled theme are reclaimed. */
    LNV_CHECK_OK(lnv_node_set_state(ui, btn, LNV_STATE_CHECKED, true));
    LNV_CHECK_OK(lnv_ui_update(ui));
    LNV_CHECK_OK(lnv_node_set_state(ui, btn, LNV_STATE_SELECTED, true));
    LNV_CHECK_OK(lnv_ui_update(ui));
    LNV_CHECK_OK(lnv_node_set_state(ui, btn, LNV_STATE_CHECKED | LNV_STATE_SELECTED, false));
    LNV_CHECK_OK(lnv_ui_update(ui));

    {
        LnvWidgetClassDesc extra;
        memset(&extra, 0, sizeof(extra));
        extra.size = (uint32_t)sizeof(extra);
        extra.name = "ExtraCard";
        extra.base = "Control";
        extra.content = LNV_CONTENT_SINGLE;
        LNV_REQUIRE(lnv_ui_register_widget(ui, &extra, &extra_cls) == LNV_OK);
    }
    bytes_before_gc = cas.live_bytes;
    LNV_CHECK_OK(lnv_ui_update(ui));
    bytes_after_gc = cas.live_bytes;
    LNV_CHECK(bytes_after_gc < bytes_before_gc);

    /* Live `btn` still references its old-version style set safely until re-styled! */
    LNV_CHECK_OK(lnv_node_get(ui, btn, LNV_PROP_BACKGROUND, &v));
    LNV_CHECK_EQ_U64(v.type, LNV_VALUE_BRUSH);

    /* Re-style `btn` onto the new registry version -> old compiled theme & old normal set are reclaimed! */
    LNV_CHECK_OK(lnv_node_set_state(ui, btn, LNV_STATE_CHECKED, true));
    LNV_CHECK_OK(lnv_ui_update(ui));
    LNV_CHECK_OK(lnv_node_set_state(ui, btn, LNV_STATE_CHECKED, false));
    LNV_CHECK_OK(lnv_ui_update(ui));
    bytes_after_restyle = cas.live_bytes;
    LNV_CHECK(bytes_after_restyle < bytes_before_gc);

    /* 3. After GC, active-theme style sets with ref_count == 0 stay cached -> toggling state is ZERO alloc! */
    cas.allocs = 0u;
    cas.reallocs = 0u;
    cas.frees = 0u;
    for (r_idx = 0u; r_idx < 10u; ++r_idx) {
        LNV_CHECK_OK(lnv_node_set_state(ui, btn, LNV_STATE_CHECKED, true));
        LNV_CHECK_OK(lnv_ui_update(ui));
        LNV_CHECK_OK(lnv_node_set_state(ui, btn, LNV_STATE_CHECKED, false));
        LNV_CHECK_OK(lnv_ui_update(ui));
    }
    LNV_CHECK_EQ_U64(cas.allocs, 0u);
    LNV_CHECK_EQ_U64(cas.reallocs, 0u);
    LNV_CHECK_EQ_U64(cas.frees, 0u);

    /* 4. Theme rule with > 32 style classes is rejected with LNV_ERR_LIMIT_EXCEEDED (#84 follow-up). */
    {
        LnvThemeDesc bad_td = lnv_theme_desc_default();
        LnvStyleRule bad_rule;
        LnvTheme *bad_th = NULL;
        memset(&bad_rule, 0, sizeof(bad_rule));
        bad_rule.widget = "Button";
        bad_rule.style_class =
            "c0 c1 c2 c3 c4 c5 c6 c7 c8 c9 c10 c11 c12 c13 c14 c15 "
            "c16 c17 c18 c19 c20 c21 c22 c23 c24 c25 c26 c27 c28 c29 c30 c31 c32";
        bad_td.rules = &bad_rule;
        bad_td.rule_count = 1u;
        LNV_CHECK_EQ_INT(lnv_theme_create(ctx, &bad_td, &bad_th), LNV_ERR_LIMIT_EXCEEDED);
        LNV_CHECK(bad_th == NULL);
    }

    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

/* ==== T5-QA-01 Regressions ================================================================== */

/* [10#14] Fail every allocation of the frame that compiles a theme with class rules. A rule whose setters cannot
   be allocated must release its class names too: nothing may be left allocated after lnv_ui_destroy. */
static void test_compile_theme_oom_sweep(void)
{
    int64_t step;
    bool done = false;
    for (step = 0; step < 4096 && !done; ++step) {
        LnvTrackingAllocator tracker;
        LnvContextDesc cd = lnv_context_desc_default();
        LnvContext *ctx = NULL;
        LnvTheme *th = NULL;
        LnvUi *ui = NULL;
        LnvWidgetClassId panel_id = 0u, btn_id = 0u;
        LnvNode btn = {0u};
        LnvResult r;

        lnv_tracking_allocator_init(&tracker, NULL);
        cd.allocator = &tracker.iface;
        LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
        {
            LnvStyleSetter s_pill[2] = {
                {"opacity", tv_float(0.5f), NULL, 0, lnv_easing_preset(LNV_EASE_LINEAR)},
                {"background", tv_color(lnv_color8(10u, 20u, 30u, 255u)), NULL, 0, lnv_easing_preset(LNV_EASE_LINEAR)},
            };
            LnvStyleSetter s_wide[1] = {
                {"opacity", tv_float(0.25f), NULL, 0, lnv_easing_preset(LNV_EASE_LINEAR)},
            };
            LnvStyleRule rules[2] = {
                {"Button", "pill wide", 0u, s_pill, 2u},
                {NULL, "wide", LNV_STATE_CHECKED, s_wide, 1u},
            };
            LnvThemeDesc td = lnv_theme_desc_default();
            td.rules = rules;
            td.rule_count = 2u;
            LNV_REQUIRE(lnv_theme_create(ctx, &td, &th) == LNV_OK);
        }
        {
            LnvUiDesc ud = lnv_ui_desc_default();
            ud.theme = th;
            LNV_REQUIRE(lnv_ui_create(ctx, &ud, &ui) == LNV_OK);
        }
        LNV_REQUIRE(register_styled_widgets(ui, &panel_id, &btn_id) == LNV_OK);
        LNV_REQUIRE(lnv_node_create(ui, btn_id, &btn) == LNV_OK);
        LNV_REQUIRE(lnv_node_add_class(ui, btn, "pill") == LNV_OK);
        LNV_REQUIRE(lnv_node_add_class(ui, btn, "wide") == LNV_OK);
        LNV_REQUIRE(lnv_node_append(ui, lnv_ui_root(ui), btn) == LNV_OK);

        lnv_tracking_allocator_fail_after(&tracker, step);
        r = lnv_ui_update(ui);
        lnv_tracking_allocator_fail_after(&tracker, -1);
        done = (r == LNV_OK);
        LNV_CHECK(r == LNV_OK || r == LNV_ERR_OUT_OF_MEMORY);

        LNV_CHECK_OK(lnv_ui_update(ui));
        /* [N1] After a frame where theme/style compilation failed on OOM, the next successful update
           must still apply the pending style to every child node (btn opacity == 0.5f). */
        {
            LnvValue ov;
            LNV_CHECK_OK(lnv_node_get(ui, btn, LNV_PROP_OPACITY, &ov));
            LNV_CHECK_EQ_INT(ov.type, LNV_VALUE_FLOAT);
            LNV_CHECK(fabsf(ov.u.f - 0.5f) < 1e-5f);
        }

        lnv_ui_destroy(ui);
        lnv_theme_release(th);
        LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
        lnv_context_destroy(ctx);
        {
            LnvAllocStats stats;
            lnv_tracking_allocator_stats(&tracker, &stats);
            LNV_CHECK_EQ_U64(stats.live_count, 0u);
        }
        lnv_tracking_allocator_destroy(&tracker);
    }
    LNV_CHECK(done);
}

static double style_srgb_lin_(uint8_t c)
{
    double u = (double)c / 255.0;
    return (u <= 0.03928) ? (u / 12.92) : pow((u + 0.055) / 1.055, 2.4);
}

static double style_contrast_ratio_(LnvColor8 a, LnvColor8 b)
{
    double la = 0.2126 * style_srgb_lin_(a.r) + 0.7152 * style_srgb_lin_(a.g) + 0.0722 * style_srgb_lin_(a.b);
    double lb = 0.2126 * style_srgb_lin_(b.r) + 0.7152 * style_srgb_lin_(b.g) + 0.0722 * style_srgb_lin_(b.b);
    double hi = (la > lb) ? la : lb;
    double lo = (la > lb) ? lb : la;
    return (hi + 0.05) / (lo + 0.05);
}

/* T5-UI-08 Part 2: Built-in Dark/Light/HighContrast themes satisfy WCAG AA text/accent contrast
 * (including interactive hover/pressed states for primary and danger buttons) and distinct 3-tier
 * surface hierarchy (window.background != color.surface != color.surfaceSubtle). */
static void test_builtin_theme_wcag_and_hierarchy(void)
{
    LnvContextDesc cdesc = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    static const LnvBuiltinTheme themes[3] = {
        LNV_BUILTIN_THEME_DARK, LNV_BUILTIN_THEME_LIGHT, LNV_BUILTIN_THEME_HIGH_CONTRAST
    };
    static const char *const classes[3] = {"primary", "danger", "selected"};
    size_t i, c;

    LNV_REQUIRE(lnv_context_create(&cdesc, &ctx) == LNV_OK);
    for (i = 0u; i < 3u; ++i) {
        LnvTheme *th = NULL;
        LnvValue bg, surf, surf_h, sub, txt, muted, acc, acc_h, acc_p, acc_txt, dng, dng_h, dng_p, ring, sel, ring_w, mono;
        LnvUi *ui = NULL;
        LnvWidgetClassId panel_id = 0u, btn_id = 0u;
        LnvUiFrameInfo fi = lnv_ui_frame_info_default();

        LNV_REQUIRE(lnv_theme_create_builtin(ctx, themes[i], NULL, &th) == LNV_OK);
        LNV_CHECK_OK(lnv_theme_token(th, "window.background", &bg));
        LNV_CHECK_OK(lnv_theme_token(th, "color.surface", &surf));
        LNV_CHECK_OK(lnv_theme_token(th, "color.surfaceHover", &surf_h));
        LNV_CHECK_OK(lnv_theme_token(th, "color.surfaceSubtle", &sub));
        LNV_CHECK_OK(lnv_theme_token(th, "color.text", &txt));
        LNV_CHECK_OK(lnv_theme_token(th, "color.textMuted", &muted));
        LNV_CHECK_OK(lnv_theme_token(th, "color.accent", &acc));
        LNV_CHECK_OK(lnv_theme_token(th, "color.accentHover", &acc_h));
        LNV_CHECK_OK(lnv_theme_token(th, "color.accentPressed", &acc_p));
        LNV_CHECK_OK(lnv_theme_token(th, "color.accentText", &acc_txt));
        LNV_CHECK_OK(lnv_theme_token(th, "color.danger", &dng));
        LNV_CHECK_OK(lnv_theme_token(th, "color.dangerHover", &dng_h));
        LNV_CHECK_OK(lnv_theme_token(th, "color.dangerPressed", &dng_p));
        LNV_CHECK_OK(lnv_theme_token(th, "color.focusRing", &ring));
        LNV_CHECK_OK(lnv_theme_token(th, "color.list.selected", &sel));
        LNV_CHECK_OK(lnv_theme_token(th, "focus.ringWidth", &ring_w));
        LNV_CHECK_OK(lnv_theme_token(th, "font.mono", &mono));
        LNV_CHECK(ring_w.type == LNV_VALUE_FLOAT);
        if (themes[i] == LNV_BUILTIN_THEME_HIGH_CONTRAST) {
            /* High-contrast focus ring must remain thick and unmistakable. */
            LNV_CHECK(ring_w.u.f >= 2.0f && ring_w.u.f <= 3.5f);
        } else {
            /* Dark/Light single crisp 1-2px focus ring. */
            LNV_CHECK(ring_w.u.f >= 1.0f && ring_w.u.f <= 2.0f);
        }
        LNV_CHECK(mono.type == LNV_VALUE_STRING && mono.u.str.ptr != NULL && mono.u.str.len > 0u);

        /* WCAG AA/AAA text, accent, danger (default/hover/pressed) & focus ring contrast floors. */
        LNV_CHECK(style_contrast_ratio_(txt.u.color, bg.u.color) >= 7.0);
        LNV_CHECK(style_contrast_ratio_(txt.u.color, surf.u.color) >= 7.0);
        LNV_CHECK(style_contrast_ratio_(txt.u.color, sub.u.color) >= 7.0);
        LNV_CHECK(style_contrast_ratio_(muted.u.color, surf.u.color) >= 4.5);
        LNV_CHECK(style_contrast_ratio_(muted.u.color, sub.u.color) >= 4.5);
        LNV_CHECK(style_contrast_ratio_(txt.u.color, sel.u.color) >= 4.5);
        LNV_CHECK(style_contrast_ratio_(acc_txt.u.color, acc.u.color) >= 4.5);
        LNV_CHECK(style_contrast_ratio_(acc_txt.u.color, acc_h.u.color) >= 4.5);
        LNV_CHECK(style_contrast_ratio_(acc_txt.u.color, acc_p.u.color) >= 4.5);
        LNV_CHECK(style_contrast_ratio_(acc_txt.u.color, dng.u.color) >= 4.5);
        LNV_CHECK(style_contrast_ratio_(acc_txt.u.color, dng_h.u.color) >= 4.5);
        LNV_CHECK(style_contrast_ratio_(acc_txt.u.color, dng_p.u.color) >= 4.5);
        LNV_CHECK(style_contrast_ratio_(ring.u.color, surf.u.color) >= 3.0);

        /* Also verify actual resolved Button.primary / Button.danger rules in default, hover, pressed. */
        {
            LnvUiDesc ud = lnv_ui_desc_default();
            ud.theme = th;
            LNV_REQUIRE(lnv_ui_create(ctx, &ud, &ui) == LNV_OK);
        }
        LNV_REQUIRE(register_styled_widgets(ui, &panel_id, &btn_id) == LNV_OK);
        lnv_anim_driver_set_reduced_motion(lnv_ui_anim_driver(ui), true);
        fi.width = 200.0f;
        fi.height = 120.0f;
        fi.content_scale = 1.0f;
        fi.time_ns = 1000000000LL;
        for (c = 0u; c < 3u; ++c) {
            LnvNode btn = {0u};
            LnvValue fg_v, bg_v;
            LnvEvent ev;
            LNV_REQUIRE(lnv_node_create(ui, btn_id, &btn) == LNV_OK);
            LNV_CHECK_OK(lnv_node_add_class(ui, btn, classes[c]));
            LNV_CHECK_OK(lnv_node_set_length(ui, btn, LNV_PROP_WIDTH, lnv_length_dp(120.0f)));
            LNV_CHECK_OK(lnv_node_set_length(ui, btn, LNV_PROP_HEIGHT, lnv_length_dp(32.0f)));
            LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), btn));

            /* Default state */
            fi.time_ns += 16000000LL;
            LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
            LNV_CHECK_OK(lnv_ui_update(ui));
            LNV_CHECK_OK(lnv_node_get(ui, btn, LNV_PROP_FOREGROUND, &fg_v));
            LNV_CHECK_OK(lnv_node_get(ui, btn, LNV_PROP_BACKGROUND, &bg_v));
            LNV_CHECK(fg_v.type == LNV_VALUE_COLOR);
            LNV_CHECK(bg_v.type == LNV_VALUE_BRUSH && bg_v.u.brush.kind == LNV_PAINT_SOLID);
            LNV_CHECK(style_contrast_ratio_(fg_v.u.color, bg_v.u.brush.color) >= 4.5);

            /* Hover state (settle color/brush transitions, which keep running under reduced motion per RFC-0046 §7). */
            memset(&ev, 0, sizeof(ev));
            ev.type = LNV_EVENT_POINTER_MOVE;
            ev.u.pointer.x = 20.0f;
            ev.u.pointer.y = 16.0f;
            LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
            fi.time_ns += 16000000LL;
            LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
            LNV_CHECK_OK(lnv_ui_update(ui));
            fi.time_ns += 500000000LL;
            LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
            LNV_CHECK_OK(lnv_ui_update(ui));
            LNV_CHECK((lnv_node_states(ui, btn) & LNV_STATE_HOVER) != 0u);
            LNV_CHECK_OK(lnv_node_get(ui, btn, LNV_PROP_FOREGROUND, &fg_v));
            LNV_CHECK_OK(lnv_node_get(ui, btn, LNV_PROP_BACKGROUND, &bg_v));
            LNV_CHECK(fg_v.type == LNV_VALUE_COLOR);
            LNV_CHECK(bg_v.type == LNV_VALUE_BRUSH && bg_v.u.brush.kind == LNV_PAINT_SOLID);
            LNV_CHECK(style_contrast_ratio_(fg_v.u.color, bg_v.u.brush.color) >= 4.5);
            if (strcmp(classes[c], "selected") == 0) {
                /* Selected hover must remain visibly distinct from unselected hover and from default selected. */
                LnvColor8 hc = bg_v.u.brush.color;
                LNV_CHECK(hc.r != surf_h.u.color.r || hc.g != surf_h.u.color.g || hc.b != surf_h.u.color.b);
                LNV_CHECK(hc.r != sel.u.color.r || hc.g != sel.u.color.g || hc.b != sel.u.color.b);
            }

            /* Pressed state */
            memset(&ev, 0, sizeof(ev));
            ev.type = LNV_EVENT_POINTER_DOWN;
            ev.u.pointer.x = 20.0f;
            ev.u.pointer.y = 16.0f;
            ev.u.pointer.button = LNV_BUTTON_LEFT;
            LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
            fi.time_ns += 16000000LL;
            LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
            LNV_CHECK_OK(lnv_ui_update(ui));
            fi.time_ns += 500000000LL;
            LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
            LNV_CHECK_OK(lnv_ui_update(ui));
            LNV_CHECK((lnv_node_states(ui, btn) & LNV_STATE_PRESSED) != 0u);
            LNV_CHECK_OK(lnv_node_get(ui, btn, LNV_PROP_FOREGROUND, &fg_v));
            LNV_CHECK_OK(lnv_node_get(ui, btn, LNV_PROP_BACKGROUND, &bg_v));
            LNV_CHECK(fg_v.type == LNV_VALUE_COLOR);
            LNV_CHECK(bg_v.type == LNV_VALUE_BRUSH && bg_v.u.brush.kind == LNV_PAINT_SOLID);
            LNV_CHECK(style_contrast_ratio_(fg_v.u.color, bg_v.u.brush.color) >= 4.5);

            /* Release & clean up pointer state before next button class */
            memset(&ev, 0, sizeof(ev));
            ev.type = LNV_EVENT_POINTER_UP;
            ev.u.pointer.x = 20.0f;
            ev.u.pointer.y = 16.0f;
            ev.u.pointer.button = LNV_BUTTON_LEFT;
            LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
            lnv_node_destroy(ui, btn);
        }
        lnv_ui_destroy(ui);

        /* Dark & Light must maintain distinct canvas -> surface -> surfaceSubtle elevation steps. */
        if (themes[i] != LNV_BUILTIN_THEME_HIGH_CONTRAST) {
            LNV_CHECK(bg.u.color.r != surf.u.color.r || bg.u.color.g != surf.u.color.g || bg.u.color.b != surf.u.color.b);
            LNV_CHECK(surf.u.color.r != sub.u.color.r || surf.u.color.g != sub.u.color.g || surf.u.color.b != sub.u.color.b);
        }
        lnv_theme_release(th);
    }
    lnv_context_destroy(ctx);
}

/* ==== What property_changed asks for while the styles are worked out (KI-2011) ================ */

enum { SM_CLASS, SM_STATE, SM_CHILD, SM_PARENT, SM_BEFORE, SM_COUNT, SM_AWAY, SM_TOGGLE, SM_NOTHING, SM_DESTROY, SM_NO_MODEL };

typedef struct StyleMark_ {
    int what;
    LnvNode target;
    int calls;
    LnvResult result;
} StyleMark_;

static StyleMark_ style_mark_;

static void style_mark_changed_(const LnvWidgetSelf *self, LnvPropId prop)
{
    if (prop != LNV_PROP_OPACITY) return;
    style_mark_.calls++;
    switch (style_mark_.what) {
    case SM_CLASS: (void)lnv_node_add_class(self->ui, self->node, "x"); break;
    case SM_STATE: (void)lnv_node_set_state(self->ui, self->node, LNV_STATE_CHECKED, true); break;
    case SM_CHILD:
    case SM_PARENT:
    case SM_BEFORE: (void)lnv_node_add_class(self->ui, style_mark_.target, "x"); break;
    case SM_AWAY: (void)lnv_node_append(self->ui, style_mark_.target, self->node); break;
    case SM_DESTROY: lnv_node_destroy(self->ui, style_mark_.target); break;
    case SM_NO_MODEL:
        style_mark_.result = lnv_node_widget(self->ui, style_mark_.target) == LNV_WIDGET_LIST_VIEW
                                 ? lnv_list_view_set_model(self->ui, style_mark_.target, NULL)
                             : lnv_node_widget(self->ui, style_mark_.target) == LNV_WIDGET_TREE_VIEW
                                 ? lnv_tree_view_set_model(self->ui, style_mark_.target, NULL)
                                 : lnv_table_view_set_model(self->ui, style_mark_.target, NULL);
        break;
    case SM_TOGGLE:
        if (lnv_node_has_class(self->ui, self->node, "x")) (void)lnv_node_remove_class(self->ui, self->node, "x");
        else (void)lnv_node_add_class(self->ui, self->node, "x");
        break;
    default: break;
    }
}

static int style_warnings_;

static void style_count_warnings_(void *user, const LnvLogRecord *rec)
{
    LNV_UNUSED(user);
    if (rec->level == LNV_LOG_WARN && strstr(rec->message, "styles") != NULL) style_warnings_++;
}

/* The allocation that style_fail_at_ counts down to fails, and only that one; -1: none. */
static int64_t style_fail_at_ = -1;

static bool style_fails_(void) { return style_fail_at_ >= 0 && style_fail_at_-- == 0; }

static void *style_alloc_(void *user, size_t size, size_t align)
{
    LNV_UNUSED(user);
    return style_fails_() ? NULL : lnv_alloc(lnv_default_allocator(), size, align);
}

static void *style_realloc_(void *user, void *ptr, size_t old_size, size_t new_size, size_t align)
{
    LNV_UNUSED(user);
    return style_fails_() ? NULL : lnv_realloc(lnv_default_allocator(), ptr, old_size, new_size, align);
}

static void style_free_(void *user, void *ptr, size_t size, size_t align)
{
    LNV_UNUSED(user);
    lnv_free(lnv_default_allocator(), ptr, size, align);
}

typedef struct StyleMarkUi_ {
    LnvAllocator memory;
    LnvTrackingAllocator tr;
    LnvLogSink sink;
    LnvContext *ctx;
    LnvTheme *theme;
    LnvUi *ui;
    LnvNode parent, before, mark, child;
} StyleMarkUi_;

/* "Marker" is told of its opacity by the theme; a node with the class "x", or checked, has 0.25. */
static bool style_mark_open_(StyleMarkUi_ *f)
{
    LnvContextDesc cd = lnv_context_desc_default();
    LnvUiDesc ud = lnv_ui_desc_default();
    static LnvWidgetCallbacks cb;
    LnvWidgetClassDesc wd;
    LnvWidgetClassId id = 0u;
    LnvValue primary, yes;
    LnvStyleSetter half[1], quarter[1], variant[1], checked[1];
    LnvStyleRule rules[9];
    LnvThemeDesc td = lnv_theme_desc_default();
    memset(f, 0, sizeof(*f));
    style_fail_at_ = -1;
    f->memory = lnv_allocator_init();
    f->memory.alloc = style_alloc_;
    f->memory.realloc = style_realloc_;
    f->memory.free = style_free_;
    lnv_tracking_allocator_init(&f->tr, &f->memory);
    f->sink = lnv_log_sink_init();
    f->sink.write = style_count_warnings_;
    f->sink.min_level = LNV_LOG_WARN;
    style_warnings_ = 0;
    cd.allocator = &f->tr.iface;
    cd.log = &f->sink;
    if (lnv_context_create(&cd, &f->ctx) != LNV_OK) return false;
    primary = tv_none();
    primary.type = LNV_VALUE_ENUM; /* 0, the first one in widgets.def */
    yes = tv_none();
    yes.type = LNV_VALUE_BOOL;
    yes.u.b = true;
    memset(half, 0, sizeof(half));
    memset(quarter, 0, sizeof(quarter));
    memset(variant, 0, sizeof(variant));
    memset(checked, 0, sizeof(checked));
    memset(rules, 0, sizeof(rules));
    half[0].property = "opacity";
    half[0].value = tv_float(0.5f);
    quarter[0].property = "opacity";
    quarter[0].value = tv_float(0.25f);
    variant[0].property = "variant";
    variant[0].value = primary;
    checked[0].property = "checked";
    checked[0].value = yes;
    rules[0].widget = "Marker";
    rules[0].setters = half;
    rules[1].style_class = "x";
    rules[1].setters = quarter;
    rules[2].widget = "Marker";
    rules[2].states = LNV_STATE_CHECKED;
    rules[2].setters = quarter;
    rules[3].widget = "Button";
    rules[3].setters = variant;
    rules[4].widget = "Button";
    rules[4].style_class = "primary";
    rules[4].setters = quarter;
    rules[5].widget = "CheckBox";
    rules[5].setters = checked;
    rules[6].widget = "CheckBox";
    rules[6].states = LNV_STATE_CHECKED;
    rules[6].setters = quarter;
    rules[7].widget = "RadioButton";
    rules[7].setters = checked;
    rules[8].widget = "RadioButton";
    rules[8].states = LNV_STATE_CHECKED;
    rules[8].setters = quarter;
    {
        size_t i;
        for (i = 0u; i < 9u; ++i) rules[i].setter_count = 1u;
    }
    td.rules = rules;
    td.rule_count = 9u;
    if (lnv_theme_create(f->ctx, &td, &f->theme) != LNV_OK) return false;
    ud.theme = f->theme;
    if (lnv_ui_create(f->ctx, &ud, &f->ui) != LNV_OK) return false;
    if (lnv_ui_register_builtin_widgets(f->ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) != LNV_OK) return false;
    memset(&wd, 0, sizeof(wd));
    wd.size = (uint32_t)sizeof(wd);
    wd.name = "Marker";
    wd.base = "Control";
    wd.content = LNV_CONTENT_MULTIPLE;
    memset(&cb, 0, sizeof(cb));
    cb.size = (uint32_t)sizeof(cb);
    cb.property_changed = style_mark_changed_;
    wd.callbacks = &cb;
    if (lnv_ui_register_widget(f->ui, &wd, &id) != LNV_OK) return false;
    if (lnv_node_create(f->ui, LNV_WIDGET_COLUMN, &f->parent) != LNV_OK) return false;
    if (lnv_node_create(f->ui, LNV_WIDGET_PANEL, &f->before) != LNV_OK) return false;
    if (lnv_node_create(f->ui, id, &f->mark) != LNV_OK) return false;
    if (lnv_node_create(f->ui, LNV_WIDGET_COLUMN, &f->child) != LNV_OK) return false;
    return lnv_node_append(f->ui, lnv_ui_root(f->ui), f->parent) == LNV_OK &&
           lnv_node_append(f->ui, f->parent, f->before) == LNV_OK &&
           lnv_node_append(f->ui, f->parent, f->mark) == LNV_OK && lnv_node_append(f->ui, f->mark, f->child) == LNV_OK;
}

static void style_mark_close_(StyleMarkUi_ *f)
{
    LnvAllocStats st;
    lnv_ui_destroy(f->ui);
    lnv_theme_release(f->theme);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(f->ctx), 0u);
    lnv_context_destroy(f->ctx);
    lnv_tracking_allocator_stats(&f->tr, &st);
    LNV_CHECK_EQ_U64(st.live_count, 0u);
    lnv_tracking_allocator_destroy(&f->tr);
}

static float style_opacity_(const StyleMarkUi_ *f, LnvNode n)
{
    LnvValue v = tv_none();
    LNV_CHECK_OK(lnv_node_get(f->ui, n, LNV_PROP_OPACITY, &v));
    return v.type == LNV_VALUE_FLOAT ? v.u.f : -1.0f;
}

/* property_changed may change states and classes of any node. The first frame shows the styles for them, and nothing
 * is left to do for another frame. */
static void test_marks_while_styling(void)
{
    static const LnvWidgetClassId k_builtin[3] = {LNV_WIDGET_BUTTON, LNV_WIDGET_CHECK_BOX, LNV_WIDGET_RADIO_BUTTON};
    StyleMarkUi_ f;
    int64_t when;
    int what, i;
    for (what = 0; what < SM_COUNT; ++what) {
        LnvNode target;
        LNV_REQUIRE(style_mark_open_(&f));
        target = what == SM_CHILD ? f.child : what == SM_PARENT ? f.parent : what == SM_BEFORE ? f.before : f.mark;
        memset(&style_mark_, 0, sizeof(style_mark_));
        style_mark_.what = what;
        style_mark_.target = target;
        LNV_CHECK_OK(lnv_ui_update(f.ui));
        if (fabsf(style_opacity_(&f, target) - 0.25f) > 1e-6f) {
            lnv_test_failf(__FILE__, __LINE__, "case %d: the opacity is %g", what, (double)style_opacity_(&f, target));
        }
        LNV_CHECK_EQ_INT(style_mark_.calls, target.id == f.mark.id ? 2 : 1);
        LNV_CHECK(!lnv_ui_needs_frame(f.ui, &when));
        LNV_CHECK_EQ_INT(style_warnings_, 0);
        style_mark_close_(&f);
    }
    {                              /* it goes to another parent: the one after it has its turn all the same */
        LnvNode after = {0u};
        LNV_REQUIRE(style_mark_open_(&f));
        LNV_CHECK_OK(lnv_node_create(f.ui, LNV_WIDGET_CHECK_BOX, &after));
        LNV_CHECK_OK(lnv_node_append(f.ui, f.parent, after));
        memset(&style_mark_, 0, sizeof(style_mark_));
        style_mark_.what = SM_AWAY;
        style_mark_.target = lnv_ui_root(f.ui);
        LNV_CHECK_OK(lnv_ui_update(f.ui));
        LNV_CHECK_EQ_U64(lnv_node_parent(f.ui, f.mark).id, lnv_ui_root(f.ui).id);
        LNV_CHECK_NEAR(style_opacity_(&f, f.mark), 0.5f, 1e-6f);
        LNV_CHECK_NEAR(style_opacity_(&f, after), 0.25f, 1e-6f);
        LNV_CHECK(!lnv_ui_needs_frame(f.ui, &when));
        style_mark_close_(&f);
    }
    for (i = 0; i < 3; ++i) {      /* `variant` and `checked` in a rule of the theme */
        LnvNode n = {0u};
        LNV_REQUIRE(style_mark_open_(&f));
        style_mark_.what = SM_NOTHING;
        LNV_CHECK_OK(lnv_node_create(f.ui, k_builtin[i], &n));
        LNV_CHECK_OK(lnv_node_append(f.ui, lnv_ui_root(f.ui), n));
        LNV_CHECK_OK(lnv_ui_update(f.ui));
        if (fabsf(style_opacity_(&f, n) - 0.25f) > 1e-6f) {
            lnv_test_failf(__FILE__, __LINE__, "widget %d: the opacity is %g", i, (double)style_opacity_(&f, n));
        }
        LNV_CHECK(!lnv_ui_needs_frame(f.ui, &when));
        style_mark_close_(&f);
    }
}

static uint8_t style_direction_(const StyleMarkUi_ *f, LnvNode n)
{
    return lnv_ui_get_node_(f->ui, n)->layout_cache.direction;
}

/* property_changed may also move the node itself. It has the values of its new place in the first frame, and so have the
 * nodes that were behind it (KI-2021). */
static void test_moves_while_styling(void)
{
    StyleMarkUi_ f;
    int64_t when;
    int i;
    for (i = 0; i < 2; ++i) {      /* to another parent; the second time the theme disables it as well */
        LnvStyleSetter set[2];
        LnvStyleRule rule;
        LnvThemeDesc td = lnv_theme_desc_default();
        LnvTheme *th = NULL;
        LnvNode other = {0u};
        LNV_REQUIRE(style_mark_open_(&f));
        memset(set, 0, sizeof(set));
        memset(&rule, 0, sizeof(rule));
        set[0].property = "opacity";
        set[0].value = tv_float(0.75f);
        set[1].property = "enabled";
        set[1].value.type = LNV_VALUE_BOOL; /* false */
        rule.widget = "Marker";
        rule.setters = set;
        rule.setter_count = i == 0 ? 1u : 2u;
        td.rules = &rule;
        td.rule_count = 1u;
        LNV_REQUIRE(lnv_theme_create(f.ctx, &td, &th) == LNV_OK);
        LNV_CHECK_OK(lnv_node_set_theme(f.ui, f.mark, th));
        lnv_theme_release(th);
        LNV_CHECK_OK(lnv_node_create(f.ui, LNV_WIDGET_COLUMN, &other));
        LNV_CHECK_OK(lnv_node_insert_before(f.ui, lnv_ui_root(f.ui), other, f.parent)); /* it has had its turn */
        LNV_CHECK_OK(lnv_node_set_enum(f.ui, other, LNV_PROP_DIRECTION, 2u));
        memset(&style_mark_, 0, sizeof(style_mark_));
        style_mark_.what = SM_AWAY;
        style_mark_.target = other;
        LNV_CHECK_OK(lnv_ui_update(f.ui));
        LNV_CHECK_EQ_U64(lnv_node_parent(f.ui, f.mark).id, other.id);
        LNV_CHECK_NEAR(style_opacity_(&f, f.mark), 0.75f, 1e-6f);
        LNV_CHECK_EQ_INT(style_direction_(&f, f.mark), 2);
        LNV_CHECK_EQ_INT(style_direction_(&f, f.child), 2);
        LNV_CHECK_EQ_INT((lnv_node_states(f.ui, f.child) & LNV_STATE_DISABLED) != 0u, i);
        LNV_CHECK(!lnv_ui_needs_frame(f.ui, &when));
        style_mark_close_(&f);
    }
    {                              /* behind the nodes that were behind it */
        LnvNode after = {0u}, inner = {0u};
        LNV_REQUIRE(style_mark_open_(&f));
        LNV_CHECK_OK(lnv_node_create(f.ui, LNV_WIDGET_COLUMN, &after));
        LNV_CHECK_OK(lnv_node_create(f.ui, LNV_WIDGET_COLUMN, &inner));
        LNV_CHECK_OK(lnv_node_append(f.ui, after, inner));
        LNV_CHECK_OK(lnv_node_append(f.ui, f.parent, after));
        memset(&style_mark_, 0, sizeof(style_mark_));
        style_mark_.what = SM_NOTHING;
        LNV_CHECK_OK(lnv_node_set_bool(f.ui, f.parent, LNV_PROP_ENABLED, false));
        LNV_CHECK_OK(lnv_ui_update(f.ui));
        LNV_CHECK((lnv_node_states(f.ui, inner) & LNV_STATE_DISABLED) != 0u);
        style_mark_.what = SM_AWAY;
        style_mark_.target = f.parent;
        LNV_CHECK_OK(lnv_node_set_bool(f.ui, f.parent, LNV_PROP_ENABLED, true));
        LNV_CHECK_OK(lnv_node_set_enum(f.ui, f.parent, LNV_PROP_DIRECTION, 2u));
        LNV_CHECK_OK(lnv_node_add_class(f.ui, f.mark, "x"));
        LNV_CHECK_OK(lnv_ui_update(f.ui));
        LNV_CHECK_EQ_U64(lnv_node_next_sibling(f.ui, after).id, f.mark.id);
        LNV_CHECK_EQ_INT(style_direction_(&f, f.mark), 2);
        LNV_CHECK_EQ_INT(style_direction_(&f, after), 2);
        LNV_CHECK_EQ_INT(style_direction_(&f, inner), 2);
        LNV_CHECK((lnv_node_states(f.ui, inner) & LNV_STATE_DISABLED) == 0u);
        LNV_CHECK(!lnv_ui_needs_frame(f.ui, &when));
        style_mark_close_(&f);
    }
}

/* A widget and a theme that never agree: each update ends, there is one warning, and it goes on when they do. */
static void test_marks_that_never_settle(void)
{
    StyleMarkUi_ f;
    int64_t when;
    int i;
    LNV_REQUIRE(style_mark_open_(&f));
    memset(&style_mark_, 0, sizeof(style_mark_));
    style_mark_.what = SM_TOGGLE;
    for (i = 0; i < 3; ++i) {
        const int before = style_mark_.calls;
        LNV_CHECK_OK(lnv_ui_update(f.ui));
        LNV_CHECK(style_mark_.calls > before && style_mark_.calls - before < 20);
        LNV_CHECK(lnv_ui_needs_frame(f.ui, &when));
        LNV_CHECK_EQ_INT(style_warnings_, 1);
    }
    style_mark_.what = SM_CLASS;
    LNV_CHECK_OK(lnv_ui_update(f.ui));
    LNV_CHECK_OK(lnv_ui_update(f.ui));
    LNV_CHECK(!lnv_ui_needs_frame(f.ui, &when));
    LNV_CHECK_NEAR(style_opacity_(&f, f.mark), 0.25f, 1e-6f);
    style_mark_close_(&f);
}

/* Without memory in the first or in a later round: the next update does the rest. */
static void test_marks_while_styling_oom(void)
{
    int64_t step;
    bool done = false;
    for (step = 0; step < 200 && !done; ++step) {
        StyleMarkUi_ f;
        LnvNode n = {0u};
        LnvResult r;
        LNV_REQUIRE(style_mark_open_(&f));
        memset(&style_mark_, 0, sizeof(style_mark_));
        style_mark_.what = SM_STATE;
        LNV_CHECK_OK(lnv_node_create(f.ui, LNV_WIDGET_CHECK_BOX, &n));
        LNV_CHECK_OK(lnv_node_append(f.ui, f.child, n));
        lnv_tracking_allocator_fail_after(&f.tr, step);
        r = lnv_ui_update(f.ui);
        lnv_tracking_allocator_fail_after(&f.tr, -1);
        LNV_CHECK(r == LNV_OK || r == LNV_ERR_OUT_OF_MEMORY);
        done = r == LNV_OK;
        LNV_CHECK_OK(lnv_ui_update(f.ui));
        if (fabsf(style_opacity_(&f, f.mark) - 0.25f) > 1e-6f || fabsf(style_opacity_(&f, n) - 0.25f) > 1e-6f) {
            lnv_test_failf(__FILE__, __LINE__, "step %d: %g and %g", (int)step, (double)style_opacity_(&f, f.mark),
                           (double)style_opacity_(&f, n));
        }
        style_mark_close_(&f);
    }
    LNV_CHECK(done && step > 3);
}

/* A node that is enabled again, by the application or by the theme, and there is no memory for its new style: the next
 * update enables its children as well. */
static void test_enabled_again_oom(void)
{
    int by_theme;
    for (by_theme = 0; by_theme < 2; ++by_theme) {
        int64_t step;
        bool done = false;
        for (step = 0; step < 200 && !done; ++step) {
            LnvStyleSetter off[1], dim[1];
            LnvStyleRule rules[2];
            LnvThemeDesc td = lnv_theme_desc_default();
            LnvTheme *th = NULL;
            StyleMarkUi_ f;
            LnvResult r;
            LNV_REQUIRE(style_mark_open_(&f));
            memset(&style_mark_, 0, sizeof(style_mark_));
            style_mark_.what = SM_NOTHING;
            memset(off, 0, sizeof(off));
            memset(dim, 0, sizeof(dim));
            memset(rules, 0, sizeof(rules));
            off[0].property = "enabled";
            off[0].value.type = LNV_VALUE_BOOL; /* false */
            dim[0].property = "opacity";
            dim[0].value = tv_float(0.125f);
            rules[0].style_class = "off";
            rules[0].setters = off;
            rules[0].setter_count = 1u;
            rules[1].widget = "Marker";
            rules[1].states = LNV_STATE_DISABLED;
            rules[1].setters = dim;
            rules[1].setter_count = 1u;
            td.rules = rules;
            td.rule_count = 2u;
            LNV_REQUIRE(lnv_theme_create(f.ctx, &td, &th) == LNV_OK);
            LNV_CHECK_OK(lnv_node_set_theme(f.ui, f.mark, th));
            lnv_theme_release(th);
            if (by_theme != 0) LNV_CHECK_OK(lnv_node_add_class(f.ui, f.mark, "off"));
            else LNV_CHECK_OK(lnv_node_set_bool(f.ui, f.mark, LNV_PROP_ENABLED, false));
            LNV_CHECK_OK(lnv_ui_update(f.ui));
            LNV_CHECK_NEAR(style_opacity_(&f, f.mark), 0.125f, 1e-6f);
            LNV_CHECK((lnv_node_states(f.ui, f.child) & LNV_STATE_DISABLED) != 0u);
            if (by_theme != 0) LNV_CHECK_OK(lnv_node_remove_class(f.ui, f.mark, "off"));
            else LNV_CHECK_OK(lnv_node_set_bool(f.ui, f.mark, LNV_PROP_ENABLED, true));
            lnv_tracking_allocator_fail_after(&f.tr, step);
            r = lnv_ui_update(f.ui);
            lnv_tracking_allocator_fail_after(&f.tr, -1);
            LNV_CHECK(r == LNV_OK || r == LNV_ERR_OUT_OF_MEMORY);
            done = r == LNV_OK;
            LNV_CHECK_OK(lnv_ui_update(f.ui));
            LNV_CHECK_NEAR(style_opacity_(&f, f.mark), 1.0f, 1e-6f);
            if ((lnv_node_states(f.ui, f.child) & LNV_STATE_DISABLED) != 0u) {
                lnv_test_failf(__FILE__, __LINE__, "by the theme: %d, step %d: the child is disabled", by_theme, (int)step);
            }
            style_mark_close_(&f);
        }
        LNV_CHECK(done && step > 1);
    }
}

/* ==== Rows that are made and filled during layout (KI-2041) =================================== */

enum { SR_LIST, SR_TREE, SR_TABLE, SR_KINDS };

typedef struct StyleRows_ {
    LnvListModel list;
    LnvTreeModel tree;
    LnvListModelChangedFn list_changed;
    LnvTreeModelChangedFn tree_changed;
    void *changed_user;
    LnvWidgetClassId what;            /* in a panel, which is the row */
    LnvNode last;
    bool mark;                        /* bind gives `what` the class "x" */
    LnvNode gone;                     /* bind destroys it */
    uint32_t count;                   /* of rows */
} StyleRows_;

static StyleRows_ style_rows_;

static uint32_t style_rows_count_(const LnvListModel *model)
{
    LNV_UNUSED(model);
    return style_rows_.count;
}

static LnvResult style_rows_sub_(LnvListModel *model, LnvListModelChangedFn fn, void *user, uint64_t *out_token)
{
    LNV_UNUSED(model);
    style_rows_.list_changed = fn;
    style_rows_.changed_user = user;
    *out_token = 1u;
    return LNV_OK;
}

static void style_rows_unsub_(LnvListModel *model, uint64_t token)
{
    LNV_UNUSED(model);
    LNV_UNUSED(token);
}

static uint32_t style_tree_count_(const LnvTreeModel *model, uint64_t parent_id)
{
    LNV_UNUSED(model);
    return parent_id == 0u ? style_rows_.count : 0u;
}

static uint64_t style_tree_id_(const LnvTreeModel *model, uint64_t parent_id, uint32_t index)
{
    LNV_UNUSED(model);
    LNV_UNUSED(parent_id);
    return index + 1u;
}

static bool style_tree_has_(const LnvTreeModel *model, uint64_t node_id)
{
    LNV_UNUSED(model);
    return node_id == 0u;
}

static LnvResult style_tree_sub_(LnvTreeModel *model, LnvTreeModelChangedFn fn, void *user, uint64_t *out_token)
{
    LNV_UNUSED(model);
    style_rows_.tree_changed = fn;
    style_rows_.changed_user = user;
    *out_token = 1u;
    return LNV_OK;
}

static void style_tree_unsub_(LnvTreeModel *model, uint64_t token)
{
    LNV_UNUSED(model);
    LNV_UNUSED(token);
}

static LnvResult style_rows_create_(LnvUi *ui, uint32_t view_type, void *user, LnvNode *out_node)
{
    LnvResult r = lnv_node_create(ui, LNV_WIDGET_PANEL, out_node);
    LNV_UNUSED(view_type);
    LNV_UNUSED(user);
    style_rows_.last.id = 0u;
    if (r == LNV_OK) r = lnv_node_create(ui, style_rows_.what, &style_rows_.last);
    if (r == LNV_OK) r = lnv_node_append(ui, *out_node, style_rows_.last);
    if (r != LNV_OK) {
        lnv_node_destroy(ui, style_rows_.last);
        lnv_node_destroy(ui, *out_node);
        out_node->id = 0u;
    }
    return r;
}

static void style_rows_fill_(LnvUi *ui)
{
    if (style_rows_.mark) (void)lnv_node_add_class(ui, style_rows_.last, "x");
    if (style_rows_.gone.id != 0u) lnv_node_destroy(ui, style_rows_.gone);
}

static void style_rows_bind_(LnvUi *ui, LnvNode node, const LnvListModel *model, uint32_t index, void *user)
{
    LNV_UNUSED(node);
    LNV_UNUSED(model);
    LNV_UNUSED(index);
    LNV_UNUSED(user);
    style_rows_fill_(ui);
}

static void style_tree_bind_(LnvUi *ui, LnvNode node, const LnvTreeModel *model, uint64_t id, uint32_t depth, bool expanded,
                             bool has_children, void *user)
{
    LNV_UNUSED(node);
    LNV_UNUSED(model);
    LNV_UNUSED(id);
    LNV_UNUSED(depth);
    LNV_UNUSED(expanded);
    LNV_UNUSED(has_children);
    LNV_UNUSED(user);
    style_rows_fill_(ui);
}

static void style_cell_bind_(LnvUi *ui, LnvNode node, const LnvListModel *model, uint32_t row, uint32_t column, void *user)
{
    LNV_UNUSED(node);
    LNV_UNUSED(model);
    LNV_UNUSED(row);
    LNV_UNUSED(column);
    LNV_UNUSED(user);
    style_rows_fill_(ui);
}

/* A view (a table with one column); its rows have a `what` in them. */
static LnvNode style_rows_open_(StyleMarkUi_ *f, int kind, LnvWidgetClassId what, uint32_t count)
{
    static const LnvListModelVtbl k_list = {(uint32_t)sizeof(LnvListModelVtbl), style_rows_count_, NULL, NULL, NULL,
                                            style_rows_sub_, style_rows_unsub_};
    static const LnvTreeModelVtbl k_tree = {(uint32_t)sizeof(LnvTreeModelVtbl), style_tree_count_, style_tree_id_,
                                            style_tree_has_, NULL, style_tree_sub_, style_tree_unsub_};
    static const LnvWidgetClassId k_view[SR_KINDS] = {LNV_WIDGET_LIST_VIEW, LNV_WIDGET_TREE_VIEW, LNV_WIDGET_TABLE_VIEW};
    LnvNode view = {0u};
    memset(&style_rows_, 0, sizeof(style_rows_));
    style_rows_.list.vtbl = &k_list;
    style_rows_.tree.vtbl = &k_tree;
    style_rows_.what = what;
    style_rows_.count = count;
    LNV_CHECK_OK(lnv_ui_register_builtin_widgets(f->ui, LNV_WIDGETS_EXTENDED | LNV_WIDGETS_PRO));
    LNV_CHECK_OK(lnv_node_create(f->ui, k_view[kind], &view));
    LNV_CHECK_OK(lnv_node_set_length(f->ui, view, LNV_PROP_HEIGHT, lnv_length_dp(100.0f)));
    LNV_CHECK_OK(lnv_node_append(f->ui, lnv_ui_root(f->ui), view));
    if (kind == SR_LIST) {
        LnvListViewDelegate del = lnv_list_view_delegate_default();
        del.create_item = style_rows_create_;
        del.bind_item = style_rows_bind_;
        LNV_CHECK_OK(lnv_node_set_float(f->ui, view, LNV_PROP_ITEM_EXTENT, 20.0f));
        LNV_CHECK_OK(lnv_list_view_set_delegate(f->ui, view, &del));
        LNV_CHECK_OK(lnv_list_view_set_model(f->ui, view, &style_rows_.list));
    } else if (kind == SR_TREE) {
        LnvTreeViewDelegate del = lnv_tree_view_delegate_default();
        del.create_item = style_rows_create_;
        del.bind_item = style_tree_bind_;
        LNV_CHECK_OK(lnv_tree_view_set_delegate(f->ui, view, &del));
        LNV_CHECK_OK(lnv_tree_view_set_model(f->ui, view, &style_rows_.tree));
    } else {
        LnvTableCellDelegate del = lnv_table_cell_delegate_default();
        LnvTableColumnDesc col = lnv_table_column_desc_default();
        del.create_cell = style_rows_create_;
        del.bind_cell = style_cell_bind_;
        col.column_id = 1u;
        LNV_CHECK_OK(lnv_table_view_set_columns(f->ui, view, &col, 1u));
        LNV_CHECK_OK(lnv_table_view_set_delegate(f->ui, view, &del));
        LNV_CHECK_OK(lnv_table_view_set_model(f->ui, view, &style_rows_.list));
    }
    return view;
}

static LnvResult style_rows_frame_(StyleMarkUi_ *f)
{
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    fi.width = 200.0f;
    fi.height = 200.0f;
    LNV_CHECK_OK(lnv_ui_begin_frame(f->ui, &fi));
    return lnv_ui_update(f->ui);
}

static void style_rows_changed_(int kind)
{
    if (kind == SR_TREE) {
        LnvTreeChange tc;
        memset(&tc, 0, sizeof(tc));
        tc.kind = LNV_TREE_CHANGE_NODE_UPDATE;
        tc.count = 1u;
        style_rows_.tree_changed(style_rows_.changed_user, &tc);
    } else {
        LnvListChange lc;
        memset(&lc, 0, sizeof(lc));
        lc.kind = LNV_LIST_CHANGE_UPDATE;
        lc.count = 1u;
        style_rows_.list_changed(style_rows_.changed_user, &lc);
    }
}

/* What property_changed does with a row while its styles are worked out, and what bind does with a part of it, is there in
 * the same frame. */
static void test_marks_in_rows(void)
{
    static const LnvWidgetClassId k_what[4] = {LNV_WIDGET_BUTTON, LNV_WIDGET_CHECK_BOX, LNV_WIDGET_RADIO_BUTTON, LNV_WIDGET_PANEL};
    int kind, i;
    for (kind = 0; kind < SR_KINDS; ++kind) {
        for (i = 0; i < 4; ++i) {
            StyleMarkUi_ f;
            int64_t when;
            LNV_REQUIRE(style_mark_open_(&f));
            style_mark_.what = SM_NOTHING;
            (void)style_rows_open_(&f, kind, k_what[i], 1u);
            LNV_CHECK_OK(style_rows_frame_(&f));
            LNV_REQUIRE(style_rows_.last.id != 0u);
            if (i == 3) {
                LNV_CHECK_NEAR(style_opacity_(&f, style_rows_.last), 1.0f, 1e-6f);
                LNV_CHECK_OK(style_rows_frame_(&f));
                style_rows_.mark = true;
                style_rows_changed_(kind);
                LNV_CHECK_OK(style_rows_frame_(&f));
            }
            if (fabsf(style_opacity_(&f, style_rows_.last) - 0.25f) > 1e-6f) {
                lnv_test_failf(__FILE__, __LINE__, "view %d, widget %d: the opacity is %g", kind, i,
                               (double)style_opacity_(&f, style_rows_.last));
            }
            LNV_CHECK_OK(style_rows_frame_(&f));
            LNV_CHECK_NEAR(style_opacity_(&f, style_rows_.last), 0.25f, 1e-6f);
            LNV_CHECK(!lnv_ui_needs_frame(f.ui, &when));
            LNV_CHECK_EQ_INT(style_warnings_, 0);
            style_mark_close_(&f);
        }
    }
}

/* property_changed of something in a row takes the view away, or its model: a list refuses that, as in bind. Or bind takes
 * the view away, or what the view is in. */
static void test_marks_in_rows_that_go(void)
{
    int kind, what;
    for (kind = 0; kind < 2 * SR_KINDS; ++kind) {
        StyleMarkUi_ f;
        LnvNode view;
        LNV_REQUIRE(style_mark_open_(&f));
        style_mark_.what = SM_NOTHING;
        view = style_rows_open_(&f, kind % SR_KINDS, LNV_WIDGET_BUTTON, 3u);
        LNV_CHECK_OK(lnv_node_append(f.ui, f.parent, view));
        style_rows_.gone = kind < SR_KINDS ? view : f.parent;
        LNV_CHECK_OK(style_rows_frame_(&f));
        LNV_CHECK(!lnv_node_is_valid(f.ui, view));
        LNV_CHECK_OK(style_rows_frame_(&f));
        style_mark_close_(&f);
    }
    for (kind = 0; kind < SR_KINDS; ++kind) {
        for (what = SM_DESTROY; what <= SM_NO_MODEL; ++what) {
            StyleMarkUi_ f;
            LNV_REQUIRE(style_mark_open_(&f));
            style_mark_.what = SM_NOTHING;
            LNV_CHECK_OK(lnv_ui_update(f.ui));
            memset(&style_mark_, 0, sizeof(style_mark_));
            style_mark_.target = style_rows_open_(&f, kind, lnv_node_widget(f.ui, f.mark), 3u);
            style_mark_.what = what;
            LNV_CHECK_OK(style_rows_frame_(&f));
            LNV_CHECK(style_mark_.calls > 0);
            LNV_CHECK_EQ_INT(lnv_node_is_valid(f.ui, style_mark_.target), what == SM_NO_MODEL);
            LNV_CHECK_EQ_INT(style_mark_.result, what == SM_NO_MODEL && kind == SR_LIST ? LNV_ERR_PRECONDITION : LNV_OK);
            style_mark_.what = SM_NOTHING;
            LNV_CHECK_OK(style_rows_frame_(&f));
            LNV_CHECK_OK(style_rows_frame_(&f));
            style_mark_close_(&f);
        }
    }
}

/* And without memory: the update says so, or the row is right; the next one does the rest. */
static void test_marks_in_rows_oom(void)
{
    int kind;
    for (kind = 0; kind < SR_KINDS; ++kind) {
        bool done = false;
        int step, late = 0;
        for (step = 0; step < 400 && !done; ++step) {
            StyleMarkUi_ f;
            LnvResult r;
            LNV_REQUIRE(style_mark_open_(&f));
            style_mark_.what = SM_NOTHING;
            (void)style_rows_open_(&f, kind, LNV_WIDGET_BUTTON, 1u);
            style_fail_at_ = step;
            r = style_rows_frame_(&f);
            done = style_fail_at_ >= 0;
            style_fail_at_ = -1;
            LNV_CHECK(r == LNV_OK || r == LNV_ERR_OUT_OF_MEMORY);
            if (style_rows_.last.id != 0u && lnv_node_is_valid(f.ui, style_rows_.last) &&
                !lnv_node_has_class(f.ui, style_rows_.last, "primary")) {
                late++;
                if (r == LNV_OK) lnv_test_failf(__FILE__, __LINE__, "view %d, step %d: no class, and no error", kind, step);
            }
            LNV_CHECK_OK(style_rows_frame_(&f));
            LNV_REQUIRE(style_rows_.last.id != 0u && lnv_node_is_valid(f.ui, style_rows_.last)); /* KI-2042 */
            if (fabsf(style_opacity_(&f, style_rows_.last) - 0.25f) > 1e-6f) {
                lnv_test_failf(__FILE__, __LINE__, "view %d, step %d: the opacity is %g", kind, step,
                               (double)style_opacity_(&f, style_rows_.last));
            }
            style_mark_close_(&f);
        }
        LNV_CHECK(done && late > 0);
    }
}

/* ==== A button whose `variant` is a style class, and no memory (KI-2019) ======================= */

enum { SV_PRIMARY, SV_SECONDARY, SV_GHOST, SV_DANGER };

static LnvValue tv_variant_(uint32_t v)
{
    LnvValue val = tv_none();
    val.type = LNV_VALUE_ENUM;
    val.u.bits = v;
    return val;
}

/* The class, and nothing but the class, that the button has for `variant`. */
static void style_check_variant_(const LnvUi *ui, LnvNode n, uint32_t v, const char *what, int step)
{
    static const char *const k_class[4] = {"primary", NULL, "ghost", "danger"};
    uint32_t i;
    LnvValue now = tv_none();
    LNV_CHECK_OK(lnv_node_get(ui, n, LNV_PROP_VARIANT, &now));
    if (now.u.bits != v) lnv_test_failf(__FILE__, __LINE__, "%s, step %d: the variant is %u, not %u", what, step, now.u.bits, v);
    for (i = 0u; i < 4u; ++i) {
        if (k_class[i] != NULL && lnv_node_has_class(ui, n, k_class[i]) != (i == v)) {
            lnv_test_failf(__FILE__, __LINE__, "%s, step %d: the class %s is %s", what, step, k_class[i], i == v ? "gone" : "there");
        }
    }
}

/* lnv_node_set and lnv_node_clear do all or nothing, whichever allocation fails, and also if every one does. */
static void test_variant_set_oom(void)
{
    static const uint32_t k_from[4] = {SV_SECONDARY, SV_GHOST, SV_GHOST, SV_GHOST};
    static const uint32_t k_to[4] = {SV_GHOST, SV_DANGER, SV_SECONDARY, SV_PRIMARY};
    int what, all, step;
    for (what = 0; what < 8; ++what) {
        const bool clear = what % 4 == 3;            /* to what the theme says */
        const bool crowded = what >= 4;              /* no room for another class */
        const uint32_t from = k_from[what % 4], to = k_to[what % 4];
        for (all = 0; all < 2; ++all) {
            bool done = false;
            for (step = 0; step < 40 && !done; ++step) {
                StyleMarkUi_ f;
                LnvNode n = {0u};
                LnvValue v = tv_variant_(from);
                LnvResult r;
                LNV_REQUIRE(style_mark_open_(&f));
                style_mark_.what = SM_NOTHING;
                LNV_CHECK_OK(lnv_node_create(f.ui, LNV_WIDGET_BUTTON, &n));
                LNV_CHECK_OK(lnv_node_set(f.ui, n, LNV_PROP_VARIANT, &v));
                if (crowded) {
                    LNV_CHECK_OK(lnv_node_add_class(f.ui, n, "a"));
                    if (from == SV_SECONDARY) LNV_CHECK_OK(lnv_node_add_class(f.ui, n, "b"));
                }
                LNV_CHECK_OK(lnv_node_append(f.ui, lnv_ui_root(f.ui), n));
                LNV_CHECK_OK(lnv_ui_update(f.ui));
                style_check_variant_(f.ui, n, from, "before", what);

                v = tv_variant_(to);
                if (all == 1) lnv_tracking_allocator_fail_after(&f.tr, step);
                else style_fail_at_ = step;
                r = clear ? lnv_node_clear(f.ui, n, LNV_PROP_VARIANT) : lnv_node_set(f.ui, n, LNV_PROP_VARIANT, &v);
                done = all == 1 ? r == LNV_OK : style_fail_at_ >= 0;
                lnv_tracking_allocator_fail_after(&f.tr, -1);
                style_fail_at_ = -1;
                LNV_CHECK(r == LNV_OK || r == LNV_ERR_OUT_OF_MEMORY);
                LNV_CHECK(!done || r == LNV_OK);
                style_check_variant_(f.ui, n, r == LNV_OK ? to : from, clear ? "clear" : "set", what * 100 + step);
                if (r != LNV_OK) LNV_CHECK_EQ_INT(lnv_node_value_source(f.ui, n, LNV_PROP_VARIANT), LNV_SOURCE_LOCAL);
                LNV_CHECK_OK(clear ? lnv_node_clear(f.ui, n, LNV_PROP_VARIANT) : lnv_node_set(f.ui, n, LNV_PROP_VARIANT, &v));
                LNV_CHECK_OK(lnv_ui_update(f.ui));
                style_check_variant_(f.ui, n, to, "again", what * 100 + step);
                if (crowded) LNV_CHECK(lnv_node_has_class(f.ui, n, "a"));
                style_mark_close_(&f);
            }
            LNV_CHECK(done);
        }
    }
}

/* A class of the application whose buttons are primary ones from the start: without memory there is no button. */
static void test_variant_of_class_oom(void)
{
    static const char *const k_names[4] = {"primary", "secondary", "ghost", "danger"};
    LnvPropertyDesc p;
    LnvWidgetClassDesc wd;
    LnvWidgetClassId id = 0u;
    StyleMarkUi_ f;
    int step;
    bool done = false;
    LNV_REQUIRE(style_mark_open_(&f));
    memset(&p, 0, sizeof(p));
    p.name = "variant";
    p.type = LNV_VALUE_ENUM;
    p.default_value = tv_variant_(SV_DANGER);
    p.value_names = k_names;
    p.value_name_count = 4u;
    p.min_value = -INFINITY;
    p.max_value = INFINITY;
    memset(&wd, 0, sizeof(wd));
    wd.size = (uint32_t)sizeof(wd);
    wd.name = "StopButton";
    wd.base = "Button";
    wd.properties = &p;
    wd.property_count = 1u;
    LNV_REQUIRE(lnv_ui_register_widget(f.ui, &wd, &id) == LNV_OK);
    for (step = 0; step < 40 && !done; ++step) {
        LnvNode n = {0u};
        LnvResult r;
        style_fail_at_ = step;
        r = lnv_node_create(f.ui, id, &n);
        done = style_fail_at_ >= 0;
        style_fail_at_ = -1;
        if (r == LNV_OK) {
            style_check_variant_(f.ui, n, SV_DANGER, "class", step);
            lnv_node_destroy(f.ui, n);
        } else {
            LNV_CHECK_EQ_INT(r, LNV_ERR_OUT_OF_MEMORY);
            LNV_CHECK_EQ_U64(n.id, 0u);
        }
    }
    LNV_CHECK(done && step > 1);
    style_mark_close_(&f);
}

/* A binding is gone with lnv_node_clear, also if the button keeps its value: that is a local one then. */
static void test_variant_clear_bound_oom(void)
{
    bool done = false;
    int step, refused = 0;
    for (step = 0; step < 40 && !done; ++step) {
        LnvBindingDesc bd = lnv_binding_desc_default();
        LnvValue v = tv_variant_(SV_GHOST);
        LnvStore *store = NULL;
        StyleMarkUi_ f;
        LnvNode n = {0u};
        LnvResult r;
        LNV_REQUIRE(style_mark_open_(&f));
        style_mark_.what = SM_NOTHING;
        LNV_REQUIRE(lnv_store_create(f.ctx, NULL, &store) == LNV_OK);
        LNV_CHECK_OK(lnv_store_set(store, "v", &v));
        LNV_CHECK_OK(lnv_node_create(f.ui, LNV_WIDGET_BUTTON, &n));
        LNV_CHECK_OK(lnv_node_append(f.ui, lnv_ui_root(f.ui), n));
        bd.model = lnv_store_model(store);
        bd.path = "v";
        LNV_CHECK_OK(lnv_node_bind(f.ui, n, LNV_PROP_VARIANT, &bd, NULL));
        LNV_CHECK_OK(lnv_ui_update(f.ui));
        LNV_CHECK_EQ_INT(lnv_node_value_source(f.ui, n, LNV_PROP_VARIANT), LNV_SOURCE_BINDING);
        style_check_variant_(f.ui, n, SV_GHOST, "bound", step);
        LNV_CHECK_OK(lnv_node_add_class(f.ui, n, "a")); /* no room for another class */
        style_fail_at_ = step;
        r = lnv_node_clear(f.ui, n, LNV_PROP_VARIANT);
        done = style_fail_at_ >= 0;
        style_fail_at_ = -1;
        if (r != LNV_OK) {
            refused++;
            LNV_CHECK_EQ_INT(lnv_node_value_source(f.ui, n, LNV_PROP_VARIANT), LNV_SOURCE_LOCAL);
            v = tv_variant_(SV_DANGER);
            LNV_CHECK_OK(lnv_store_set(store, "v", &v));
            LNV_CHECK_OK(lnv_ui_update(f.ui));
            style_check_variant_(f.ui, n, SV_GHOST, "kept", step);
        }
        lnv_store_destroy(store);
        style_mark_close_(&f);
    }
    LNV_CHECK(done && refused > 0);
}

static void style_count_variants_(LnvUi *ui, LnvUiEvent *event, void *user)
{
    LNV_UNUSED(ui);
    if (((const LnvValueChangedEventArgs *)event->args)->property == LNV_PROP_VARIANT) ++*(int *)user;
}

/* A rule of the theme: lnv_ui_update says that there was no memory, or everything is right already. The next one does it. */
static void test_variant_in_theme_oom(void)
{
    int what, all, step;
    for (what = 0; what < 3; ++what) {
        for (all = 0; all < 2; ++all) {
            bool done = false;
            int refused = 0;
            for (step = 0; step < 200 && !done; ++step) {
                StyleMarkUi_ f;
                LnvNode box = {0u}, n = {0u}, label = {0u};
                int told = 0;
                LnvResult r;
                int64_t when;
                LNV_REQUIRE(style_mark_open_(&f));
                style_mark_.what = SM_NOTHING;
                LNV_CHECK_OK(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &box));
                LNV_CHECK_OK(lnv_node_append(f.ui, lnv_ui_root(f.ui), box));
                LNV_CHECK_OK(lnv_node_create(f.ui, LNV_WIDGET_BUTTON, &n));
                LNV_CHECK_OK(lnv_node_create(f.ui, LNV_WIDGET_TEXT, &label));
                LNV_CHECK_OK(lnv_node_append(f.ui, n, label));
                if (what == 1) {                     /* the children know what they inherit all the same */
                    LNV_CHECK_OK(lnv_node_set_float(f.ui, box, LNV_PROP_FONT_SIZE, 20.0f));
                }
                LNV_CHECK_OK(lnv_node_on(f.ui, n, LNV_UI_EVENT_PROPERTY_CHANGED, 0u, style_count_variants_, &told, NULL));
                LNV_CHECK_OK(lnv_ui_update(f.ui));
                LNV_CHECK_OK(lnv_node_append(f.ui, box, n));
                if (all == 1) lnv_tracking_allocator_fail_after(&f.tr, step);
                else style_fail_at_ = step;
                r = lnv_ui_update(f.ui);
                done = all == 1 ? r == LNV_OK : style_fail_at_ >= 0;
                LNV_CHECK(r == LNV_OK || r == LNV_ERR_OUT_OF_MEMORY);
                if (r == LNV_OK) {
                    style_check_variant_(f.ui, n, SV_PRIMARY, "at once", step);
                } else {
                    LNV_CHECK(lnv_ui_needs_frame(f.ui, &when));
                    if (!lnv_node_has_class(f.ui, n, "primary")) refused++;
                    if (all == 1) { /* still none, or only an event has been lost, which nobody sends again (KI-2045) */
                        r = lnv_ui_update(f.ui);
                        if (r == LNV_OK) style_check_variant_(f.ui, n, SV_PRIMARY, "without the event", step);
                        else LNV_CHECK_EQ_INT(r, LNV_ERR_OUT_OF_MEMORY);
                    }
                }
                lnv_tracking_allocator_fail_after(&f.tr, -1);
                style_fail_at_ = -1;
                if (what == 2) {                     /* the application has its own idea in the meantime */
                    LnvValue ghost = tv_variant_(SV_GHOST);
                    LNV_CHECK_OK(lnv_node_set(f.ui, n, LNV_PROP_VARIANT, &ghost));
                }
                LNV_CHECK_OK(lnv_ui_update(f.ui));
                style_check_variant_(f.ui, n, what == 2 ? SV_GHOST : SV_PRIMARY, "later", step);
                LNV_CHECK_NEAR(style_opacity_(&f, n), what == 2 ? 1.0f : 0.25f, 1e-6f);
                LNV_CHECK_NEAR(lnv_node_get_float(f.ui, label, LNV_PROP_FONT_SIZE), lnv_node_get_float(f.ui, box, LNV_PROP_FONT_SIZE), 0.0f);
                LNV_CHECK(!lnv_ui_needs_frame(f.ui, &when));
                LNV_CHECK_EQ_INT(style_warnings_, 0);
                /* the event is lost if there was no memory for it, but none comes twice */
                LNV_CHECK(told <= (what == 2 ? 2 : 1) && (!done || told == (what == 2 ? 2 : 1)));
                LNV_CHECK_EQ_INT(lnv_ui_get_node_(f.ui, n)->flags & LNV_UI_NODE_FLAG_TELL_STYLE, 0);
                style_mark_close_(&f);
            }
            LNV_CHECK(done && refused > 0);
        }
    }
}

typedef struct StyleSwap_ {
    LnvTheme *next;
    bool of_node;
    int heard;
    LnvResult without_memory, with_memory;
} StyleSwap_;

static void style_on_swap_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    StyleSwap_ *s = (StyleSwap_ *)user;
    s->heard++;
    style_fail_at_ = 0;
    s->without_memory = s->of_node ? lnv_node_set_theme(ui, ev->target, s->next) : lnv_ui_set_theme(ui, s->next);
    style_fail_at_ = -1;
    if (s->without_memory == LNV_OK) return;
    LNV_CHECK(lnv_ui_effective_theme_(ui, ev->target) != s->next);
    s->with_memory = s->of_node ? lnv_node_set_theme(ui, ev->target, s->next) : lnv_ui_set_theme(ui, s->next);
}

/* A theme that is taken away in a handler stays until that returns; without the memory to note it down nothing changes. */
static void test_theme_kept_without_memory(void)
{
    int of_node;
    for (of_node = 0; of_node < 2; ++of_node) {
        StyleMarkUi_ f;
        StyleSwap_ s;
        LnvTheme *first = NULL;
        LNV_REQUIRE(style_mark_open_(&f));
        memset(&s, 0, sizeof(s));
        s.of_node = of_node == 1;
        LNV_CHECK_OK(lnv_theme_create_builtin(f.ctx, LNV_BUILTIN_THEME_DARK, NULL, &s.next));
        LNV_CHECK_OK(lnv_theme_create_builtin(f.ctx, LNV_BUILTIN_THEME_LIGHT, NULL, &first));
        LNV_CHECK_OK(s.of_node ? lnv_node_set_theme(f.ui, f.mark, first) : lnv_ui_set_theme(f.ui, first));
        lnv_theme_release(first);
        LNV_CHECK_OK(lnv_node_set_bool(f.ui, f.mark, LNV_PROP_FOCUSABLE, true));
        LNV_CHECK_OK(lnv_node_on(f.ui, f.mark, LNV_UI_EVENT_FOCUS_GAINED, 0u, style_on_swap_, &s, NULL));
        LNV_CHECK_OK(lnv_node_focus(f.ui, f.mark, LNV_FOCUS_TAB));
        LNV_CHECK_EQ_INT(s.heard, 1);
        LNV_CHECK_EQ_INT(s.without_memory, LNV_ERR_OUT_OF_MEMORY);
        LNV_CHECK_OK(s.with_memory);
        LNV_CHECK(lnv_ui_effective_theme_(f.ui, f.mark) == s.next);
        LNV_CHECK_EQ_U64(f.ui->old_themes.count, 0u);
        lnv_theme_release(s.next);
        style_mark_close_(&f);
    }
}

/* Both edges of a node are rounded, so it can be up to a pixel of the display smaller than its text. That is not cut off: the
 * last letter would lose a piece. */
static void test_text_clip(void)
{
    static const float scales[] = {1.0f, 1.25f, 1.5f, 2.0f, 3.0f};
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    size_t i;
    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    ui->has_frame = true;
    for (i = 0u; i < LNV_ARRAY_COUNT(scales); ++i) {
        const float pixel = 1.0f / scales[i];
        LnvUiTextCache_ tc;
        memset(&tc, 0, sizeof(tc));
        tc.measured_w = 100.0f;
        tc.measured_h = 20.0f;
        ui->frame.content_scale = scales[i];
        LNV_CHECK(!lnv_w_text_too_large_(ui, &tc, lnv_rect(0.0f, 0.0f, 100.0f, 20.0f)));
        LNV_CHECK(!lnv_w_text_too_large_(ui, &tc, lnv_rect(0.0f, 0.0f, 100.0f - pixel, 20.0f - pixel)));
        LNV_CHECK(lnv_w_text_too_large_(ui, &tc, lnv_rect(0.0f, 0.0f, 100.0f - 1.5f * pixel, 20.0f)));
        LNV_CHECK(lnv_w_text_too_large_(ui, &tc, lnv_rect(0.0f, 0.0f, 100.0f, 20.0f - 1.5f * pixel)));
        /* In another window it is a pixel of that window. */
        ui->frame.content_scale = scales[LNV_ARRAY_COUNT(scales) - 1u - i];
        ui->in_draw = true;
        ui->draw_active_scale = scales[i];
        LNV_CHECK(!lnv_w_text_too_large_(ui, &tc, lnv_rect(0.0f, 0.0f, 100.0f - pixel, 20.0f)));
        LNV_CHECK(lnv_w_text_too_large_(ui, &tc, lnv_rect(0.0f, 0.0f, 100.0f - 1.5f * pixel, 20.0f)));
        ui->in_draw = false;
        ui->draw_active_scale = 0.0f;
    }
    lnv_ui_destroy(ui);
    lnv_context_destroy(ctx);
}

/* A widget can ask whether it is drawn with a theme of high contrast, wherever in the UI that is (RFC-0043 §18.7). */
static bool style_is_loud_(const LnvUi *ui, LnvNode node)
{
    LnvValue v;
    return lnv_node_theme_token(ui, node, "theme.highContrast", &v) == LNV_OK && v.type == LNV_VALUE_BOOL && v.u.b;
}

static void test_high_contrast_token(void)
{
    static const LnvBuiltinTheme which[3] = {LNV_BUILTIN_THEME_LIGHT, LNV_BUILTIN_THEME_DARK, LNV_BUILTIN_THEME_HIGH_CONTRAST};
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvTheme *th[3] = {NULL, NULL, NULL}, *own = NULL, *loud = NULL;
    LnvThemeDesc td = lnv_theme_desc_default();
    LnvThemeToken token;
    LnvNode outer = {0u}, inner = {0u};
    LnvWidgetClassId panel_id = 0u, btn_id = 0u;
    uint32_t i;
    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(register_styled_widgets(ui, &panel_id, &btn_id) == LNV_OK);
    LNV_CHECK_OK(lnv_node_create(ui, panel_id, &outer));
    LNV_CHECK_OK(lnv_node_create(ui, btn_id, &inner));
    LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), outer));
    LNV_CHECK_OK(lnv_node_append(ui, outer, inner));
    for (i = 0u; i < 3u; ++i) {
        LnvValue v;
        LNV_REQUIRE(lnv_theme_create_builtin(ctx, which[i], NULL, &th[i]) == LNV_OK);
        LNV_CHECK_OK(lnv_theme_token(th[i], "theme.highContrast", &v));
        LNV_CHECK(v.type == LNV_VALUE_BOOL && v.u.b == (i == 2u));
        LNV_CHECK_OK(lnv_ui_set_theme(ui, th[i]));
        LNV_CHECK(style_is_loud_(ui, inner) == (i == 2u));
    }
    /* Only a part of the UI has it. */
    LNV_CHECK_OK(lnv_ui_set_theme(ui, th[0]));
    LNV_CHECK_OK(lnv_node_set_theme(ui, outer, th[2]));
    LNV_CHECK(style_is_loud_(ui, inner) && !style_is_loud_(ui, lnv_ui_root(ui)));
    LNV_CHECK_OK(lnv_node_set_theme(ui, outer, NULL));
    LNV_CHECK(!style_is_loud_(ui, inner));
    /* Themes of the application: one that says nothing of it, one that builds on ours, one that says so itself. */
    LNV_REQUIRE(lnv_theme_create(ctx, &td, &own) == LNV_OK);
    LNV_CHECK_OK(lnv_ui_set_theme(ui, own));
    LNV_CHECK(!style_is_loud_(ui, inner));
    td.base = th[2];
    LNV_REQUIRE(lnv_theme_create(ctx, &td, &loud) == LNV_OK);
    LNV_CHECK_OK(lnv_ui_set_theme(ui, loud));
    LNV_CHECK(style_is_loud_(ui, inner));
    lnv_theme_release(loud);
    memset(&token, 0, sizeof(token));
    token.name = "theme.highContrast";
    token.value.type = LNV_VALUE_BOOL;
    token.value.u.b = true;
    td.base = th[1];
    td.tokens = &token;
    td.token_count = 1u;
    LNV_REQUIRE(lnv_theme_create(ctx, &td, &loud) == LNV_OK);
    LNV_CHECK_OK(lnv_ui_set_theme(ui, loud));
    LNV_CHECK(style_is_loud_(ui, inner));
    lnv_ui_destroy(ui);
    lnv_theme_release(loud);
    lnv_theme_release(own);
    for (i = 0u; i < 3u; ++i) lnv_theme_release(th[i]);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

typedef struct StyleSwapSemCtx_ {
    LnvTheme *next_theme;
    LnvNode scope_node;
    LnvPropId trigger_prop;
    int calls;
} StyleSwapSemCtx_;

static StyleSwapSemCtx_ style_swap_sem_;

static void style_swap_sem_observer_(LnvUi *ui, const LnvSemanticEvent *events, uint32_t count, void *user)
{
    LNV_UNUSED(ui);
    LNV_UNUSED(events);
    LNV_UNUSED(count);
    LNV_UNUSED(user);
}

static void style_swap_sem_prop_changed_(const LnvWidgetSelf *self, LnvPropId prop)
{
    if (prop != style_swap_sem_.trigger_prop || style_swap_sem_.next_theme == NULL) return;
    style_swap_sem_.calls++;
    if (style_swap_sem_.scope_node.id != 0u) {
        LNV_CHECK_OK(lnv_node_set_theme(self->ui, style_swap_sem_.scope_node, style_swap_sem_.next_theme));
    } else {
        LNV_CHECK_OK(lnv_ui_set_theme(self->ui, style_swap_sem_.next_theme));
    }
    style_swap_sem_.next_theme = NULL;
}

/* KI-1257: Swapping the sole-referenced theme from property_changed during style reconcile must not release the
 * borrowed theme before reconcile unwinds, even when a semantic observer triggers a property notification. */
static void test_theme_swap_during_reconcile_with_semantics(void)
{
    int mode;
    for (mode = 0; mode < 3; ++mode) {
        LnvTrackingAllocator tr;
        LnvContextDesc cd = lnv_context_desc_default();
        LnvUiDesc ud = lnv_ui_desc_default();
        LnvThemeDesc td1 = lnv_theme_desc_default();
        LnvThemeDesc td2 = lnv_theme_desc_default();
        LnvStyleSetter s1, s2;
        LnvStyleRule r1, r2;
        LnvWidgetClassDesc wd;
        LnvWidgetCallbacks cb;
        LnvContext *ctx = NULL;
        LnvUi *ui = NULL;
        LnvTheme *t1 = NULL, *t2 = NULL;
        LnvWidgetClassId wid = 0u;
        LnvNode box = {0u}, w = {0u}, child = {0u}, after = {0u}, none = {0u};
        LnvValue v = tv_none();
        LnvAllocStats st;

        lnv_tracking_allocator_init(&tr, NULL);
        cd.allocator = &tr.iface;
        LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);

        memset(&s1, 0, sizeof(s1));
        memset(&r1, 0, sizeof(r1));
        if (mode == 1) {
            s1.property = "accessibleHidden";
            s1.value.type = LNV_VALUE_ENUM;
            s1.value.u.bits = LNV_PROP_ACCESSIBLE_HIDDEN_SELF;
        } else {
            s1.property = "visibility";
            s1.value.type = LNV_VALUE_ENUM;
            s1.value.u.bits = LNV_PROP_VISIBILITY_HIDDEN;
        }
        r1.widget = "Swapper";
        r1.setters = &s1;
        r1.setter_count = 1u;
        td1.rules = &r1;
        td1.rule_count = 1u;
        LNV_REQUIRE(lnv_theme_create(ctx, &td1, &t1) == LNV_OK);

        memset(&s2, 0, sizeof(s2));
        memset(&r2, 0, sizeof(r2));
        s2.property = "opacity";
        s2.value = tv_float(0.5f);
        r2.widget = "Panel";
        r2.setters = &s2;
        r2.setter_count = 1u;
        td2.rules = &r2;
        td2.rule_count = 1u;
        LNV_REQUIRE(lnv_theme_create(ctx, &td2, &t2) == LNV_OK);

        if (mode != 2) ud.theme = t1;
        LNV_REQUIRE(lnv_ui_create(ctx, &ud, &ui) == LNV_OK);
        LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);
        LNV_REQUIRE(lnv_ui_set_semantic_observer(ui, style_swap_sem_observer_, NULL) == LNV_OK);

        memset(&wd, 0, sizeof(wd));
        wd.size = (uint32_t)sizeof(wd);
        wd.name = "Swapper";
        wd.base = "Control";
        wd.content = LNV_CONTENT_MULTIPLE;
        memset(&cb, 0, sizeof(cb));
        cb.size = (uint32_t)sizeof(cb);
        cb.property_changed = style_swap_sem_prop_changed_;
        wd.callbacks = &cb;
        LNV_REQUIRE(lnv_ui_register_widget(ui, &wd, &wid) == LNV_OK);

        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COLUMN, &box) == LNV_OK);
        LNV_REQUIRE(lnv_node_create(ui, wid, &w) == LNV_OK);
        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PANEL, &child) == LNV_OK);
        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PANEL, &after) == LNV_OK);
        LNV_REQUIRE(lnv_node_append(ui, lnv_ui_root(ui), box) == LNV_OK);
        LNV_REQUIRE(lnv_node_append(ui, box, w) == LNV_OK);
        LNV_REQUIRE(lnv_node_append(ui, w, child) == LNV_OK);
        LNV_REQUIRE(lnv_node_append(ui, box, after) == LNV_OK);

        if (mode == 2) LNV_REQUIRE(lnv_node_set_theme(ui, box, t1) == LNV_OK);
        /* Drop the caller's ref so ui (or box) holds the sole ref to t1. */
        lnv_theme_release(t1);
        t1 = NULL;

        memset(&style_swap_sem_, 0, sizeof(style_swap_sem_));
        style_swap_sem_.next_theme = t2;
        style_swap_sem_.scope_node = mode == 2 ? box : none;
        style_swap_sem_.trigger_prop = mode == 1 ? LNV_PROP_ACCESSIBLE_HIDDEN : LNV_PROP_VISIBILITY;

        LNV_CHECK_OK(lnv_ui_update(ui));
        LNV_CHECK_EQ_INT(style_swap_sem_.calls, 1);

        LNV_CHECK_OK(lnv_node_get(ui, child, LNV_PROP_OPACITY, &v));
        LNV_CHECK_NEAR(v.u.f, 0.5f, 1e-6f);
        LNV_CHECK_OK(lnv_node_get(ui, after, LNV_PROP_OPACITY, &v));
        LNV_CHECK_NEAR(v.u.f, 0.5f, 1e-6f);

        lnv_ui_destroy(ui);
        lnv_theme_release(t2);
        LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
        lnv_context_destroy(ctx);
        lnv_tracking_allocator_stats(&tr, &st);
        LNV_CHECK_EQ_U64(st.live_count, 0u);
        lnv_tracking_allocator_destroy(&tr);
    }
}

/* ==== Text as large as the user wants it ====================================================== */

typedef struct FontTold_ {
    int times;
    float old;
} FontTold_;

static void font_told_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    FontTold_ *t = (FontTold_ *)user;
    const LnvValueChangedEventArgs *a = (const LnvValueChangedEventArgs *)ev->args;
    LNV_UNUSED(ui);
    if (a->property != LNV_PROP_FONT_SIZE) return;
    t->times += 1;
    t->old = a->old_value.u.f;
}

static void font_frame_(LnvUi *ui)
{
    static int64_t ms;
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    fi.width = 800.0f;
    fi.height = 600.0f;
    fi.content_scale = 1.0f;
    ms += 16;
    fi.time_ns = ms * LNV_NS_PER_MS;
    LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(ui));
}

static void test_font_scale(void)
{
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvUiDesc ud = lnv_ui_desc_default();
    LnvNode root, column, text, large, later;
    FontTold_ told = {0, 0.0f};
    float h, w, before_large;
    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, &ud, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);
    root = lnv_ui_root(ui);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COLUMN, &column) == LNV_OK && lnv_node_append(ui, root, column) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TEXT, &text) == LNV_OK && lnv_node_append(ui, column, text) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TEXT, &large) == LNV_OK && lnv_node_append(ui, column, large) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_enum(ui, column, LNV_PROP_CROSS_ALIGN, 1u));
    LNV_CHECK_OK(lnv_node_set_string(ui, text, LNV_PROP_TEXT, "Abcdefghij"));
    LNV_CHECK_OK(lnv_node_set_string(ui, large, LNV_PROP_TEXT, "Abcdefghij"));
    LNV_CHECK_OK(lnv_node_set_float(ui, large, LNV_PROP_FONT_SIZE, 20.0f));
    LNV_CHECK_OK(lnv_node_on(ui, text, LNV_UI_EVENT_PROPERTY_CHANGED, 0u, font_told_, &told, NULL));
    font_frame_(ui);
    font_frame_(ui);
    told.times = 0;
    LNV_CHECK_NEAR(lnv_ui_font_scale(ui), 1.0f, 0.0f);
    w = lnv_node_bounds(ui, text).w;
    h = lnv_node_bounds(ui, text).h;
    before_large = lnv_node_bounds(ui, large).w;
    LNV_CHECK(w > 10.0f && before_large > w);

    /* Inherited and set on the node: once each. The property says what it was set to, and nobody hears of a change. */
    LNV_CHECK_OK(lnv_ui_set_font_scale(ui, 1.5f));
    LNV_CHECK_NEAR(lnv_ui_font_scale(ui), 1.5f, 0.0f);
    LNV_CHECK(lnv_ui_needs_frame(ui, NULL));
    font_frame_(ui);
    LNV_CHECK_NEAR(lnv_node_bounds(ui, text).w, 1.5f * w, 1.0f);
    LNV_CHECK_NEAR(lnv_node_bounds(ui, text).h, 1.5f * h, 1.0f);
    LNV_CHECK_NEAR(lnv_node_bounds(ui, large).w, 1.5f * before_large, 1.0f);
    LNV_CHECK_NEAR(lnv_node_get_float(ui, text, LNV_PROP_FONT_SIZE), 14.0f, 1e-5f);
    LNV_CHECK_NEAR(lnv_node_get_float(ui, large, LNV_PROP_FONT_SIZE), 20.0f, 1e-5f);
    LNV_CHECK_EQ_INT(told.times, 0);

    /* What comes later has it, too, and what is set to another size. */
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TEXT, &later) == LNV_OK && lnv_node_append(ui, column, later) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_string(ui, later, LNV_PROP_TEXT, "Abcdefghij"));
    LNV_CHECK_OK(lnv_node_set_float(ui, column, LNV_PROP_FONT_SIZE, 20.0f));
    font_frame_(ui);
    font_frame_(ui);
    LNV_CHECK_NEAR(lnv_node_bounds(ui, later).w, 1.5f * before_large, 1.0f);
    LNV_CHECK_NEAR(lnv_node_bounds(ui, text).w, 1.5f * before_large, 1.0f);
    LNV_CHECK_EQ_INT(told.times, 1);
    LNV_CHECK_NEAR(told.old, 14.0f, 1e-4f);

    /* And back again. */
    LNV_CHECK_OK(lnv_node_clear(ui, column, LNV_PROP_FONT_SIZE));
    LNV_CHECK_OK(lnv_ui_set_font_scale(ui, 1.0f));
    font_frame_(ui);
    font_frame_(ui);
    LNV_CHECK_NEAR(lnv_node_bounds(ui, text).w, w, 0.01f);
    LNV_CHECK_NEAR(lnv_node_bounds(ui, large).w, before_large, 0.01f);
    LNV_CHECK_OK(lnv_ui_set_font_scale(ui, 1.0f));
    LNV_CHECK(!lnv_ui_needs_frame(ui, NULL));

    LNV_CHECK_OK(lnv_ui_set_font_scale(ui, 100.0f));
    LNV_CHECK_NEAR(lnv_ui_font_scale(ui), 3.0f, 0.0f);
    LNV_CHECK_OK(lnv_ui_set_font_scale(ui, 0.001f));
    LNV_CHECK_NEAR(lnv_ui_font_scale(ui), 0.5f, 0.0f);
    LNV_CHECK_EQ_INT(lnv_ui_set_font_scale(ui, 0.0f), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_ui_set_font_scale(ui, NAN), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_ui_set_font_scale(NULL, 1.0f), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_NEAR(lnv_ui_font_scale(NULL), 1.0f, 0.0f);
    lnv_ui_destroy(ui);
    lnv_context_destroy(ctx);
}

LNV_TEST_SUITE(ui_style) = {
    {"ui.style.font_scale", test_font_scale},
    {"ui.style.text_clip", test_text_clip},
    {"ui.style.builtin_themes_and_threads", test_builtin_themes_and_threads},
    {"ui.style.selector_precedence_and_scopes", test_selector_precedence_and_scopes},
    {"ui.style.states_classes_and_disabled", test_states_classes_and_disabled},
    {"ui.style.theme_kept_without_memory", test_theme_kept_without_memory},
    {"ui.style.transitions_reduced_motion_and_zero_alloc", test_transitions_reduced_motion_and_zero_alloc},
    {"ui.style.gradient_brush_state_zero_alloc", test_gradient_brush_state_zero_alloc},
    {"ui.style.themed_10k_node_memory_budget", test_themed_10k_node_memory_budget},
    {"ui.style.cache_gc_themes_registry_and_zero_alloc", test_cache_gc_themes_registry_and_zero_alloc},
    {"ui.style.compile_theme_oom_sweep", test_compile_theme_oom_sweep},
    {"ui.style.builtin_theme_wcag_and_hierarchy", test_builtin_theme_wcag_and_hierarchy},
    {"ui.style.marks_while_styling", test_marks_while_styling},
    {"ui.style.moves_while_styling", test_moves_while_styling},
    {"ui.style.marks_that_never_settle", test_marks_that_never_settle},
    {"ui.style.marks_while_styling_oom", test_marks_while_styling_oom},
    {"ui.style.enabled_again_oom", test_enabled_again_oom},
    {"ui.style.marks_in_rows", test_marks_in_rows},
    {"ui.style.marks_in_rows_that_go", test_marks_in_rows_that_go},
    {"ui.style.marks_in_rows_oom", test_marks_in_rows_oom},
    {"ui.style.variant_set_oom", test_variant_set_oom},
    {"ui.style.variant_clear_bound_oom", test_variant_clear_bound_oom},
    {"ui.style.variant_of_class_oom", test_variant_of_class_oom},
    {"ui.style.variant_in_theme_oom", test_variant_in_theme_oom},
    {"ui.style.high_contrast_token", test_high_contrast_token},
    {"ui.style.theme_swap_during_reconcile_with_semantics", test_theme_swap_during_reconcile_with_semantics},
};
LNV_TEST_SUITE_COUNT(ui_style);
