/*
 * Lunivect UI style & theme unit tests (T2-UI-01 PR 2, RFC-0011 §8, §14):
 * built-in themes/densities/accent, any-thread theme safety, selector precedence,
 * derived-token override, subtree theme scoping, disabled propagation, style transitions
 * (incl. solid Brush color interpolation + reduced motion), and steady-state zero-alloc proof.
 * SPDX-License-Identifier: MIT
 */
#include "lnv_test.h"
#include "lunivect/ui.h"

#include <math.h>
#include <string.h>

/* ==== Counting allocator wrapper ============================================================= */

typedef struct StyleCountAlloc {
    uint64_t allocs;
    uint64_t reallocs;
    uint64_t frees;
} StyleCountAlloc;

static void *sca_alloc(void *user, size_t size, size_t align)
{
    StyleCountAlloc *s = (StyleCountAlloc *)user;
    void *p = lnv_alloc(lnv_default_allocator(), size, align);
    if (p != NULL) s->allocs++;
    return p;
}

static void *sca_realloc(void *user, void *ptr, size_t old_size, size_t new_size, size_t align)
{
    StyleCountAlloc *s = (StyleCountAlloc *)user;
    void *p = lnv_realloc(lnv_default_allocator(), ptr, old_size, new_size, align);
    if (p != NULL) s->reallocs++;
    return p;
}

static void sca_free(void *user, void *ptr, size_t size, size_t align)
{
    StyleCountAlloc *s = (StyleCountAlloc *)user;
    if (ptr != NULL) s->frees++;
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
    ca.alloc = sca_alloc;
    ca.realloc = sca_realloc;
    ca.free = sca_free;
    ca.user = &cas;

    cd.allocator = &ca;
    cd.flags |= LNV_CONTEXT_CHECK_THREAD;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);

    {
        LnvStyleSetter s_base[2] = {
            {"opacity", tv_float(1.0f), NULL, 100000000LL, lnv_easing_preset(LNV_EASE_LINEAR)},
            {"background", tv_color(lnv_color8(20u, 20u, 20u, 255u)), NULL, 100000000LL,
             lnv_easing_preset(LNV_EASE_LINEAR)},
        };
        LnvStyleSetter s_checked[2] = {
            {"opacity", tv_float(0.5f), NULL, 100000000LL, lnv_easing_preset(LNV_EASE_LINEAR)},
            {"background", tv_color(lnv_color8(220u, 220u, 220u, 255u)), NULL, 100000000LL,
             lnv_easing_preset(LNV_EASE_LINEAR)},
        };
        LnvStyleRule rules[2] = {
            {"Button", NULL, 0u, s_base, 2u},
            {"Button", NULL, LNV_STATE_CHECKED, s_checked, 2u},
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

    /* Reduced motion: style transition completes immediately on the same update without animation. */
    lnv_anim_driver_set_reduced_motion(lnv_ui_anim_driver(ui), true);
    LNV_CHECK_OK(lnv_node_set_state(ui, btn, LNV_STATE_CHECKED, true));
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

LNV_TEST_SUITE(ui_style) = {
    {"ui.style.builtin_themes_and_threads", test_builtin_themes_and_threads},
    {"ui.style.selector_precedence_and_scopes", test_selector_precedence_and_scopes},
    {"ui.style.states_classes_and_disabled", test_states_classes_and_disabled},
    {"ui.style.transitions_reduced_motion_and_zero_alloc", test_transitions_reduced_motion_and_zero_alloc},
};
LNV_TEST_SUITE_COUNT(ui_style);
