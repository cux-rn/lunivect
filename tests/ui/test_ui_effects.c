/*
 * Lunivect UI tests - shadows, filters and frosted glass of controls (T6-FX-10a, RFC-0029 §6.4).
 * SPDX-License-Identifier: MIT
 */
#include "ui_internal.h"
#include "lnv_test.h"
#include "test_synth_font.h"
#include "lunivect/render2d_effects.h"
#include "lunivect/ui_drag.h"
#include "lunivect/ui_pro.h"
#include "lunivect/ui_workbench.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ==== Fixture ================================================================================= */

typedef struct FxUi {
    LnvTrackingAllocator tracker;
    LnvContext *ctx;
    LnvUi *ui;
    LnvNode panel;      /* 100 x 60 at the top left */
    int64_t now;
} FxUi;

static bool fxt_open(FxUi *f)
{
    LnvContextDesc cd = lnv_context_desc_default();
    memset(f, 0, sizeof(*f));
    lnv_tracking_allocator_init(&f->tracker, lnv_default_allocator());
    cd.allocator = &f->tracker.iface;
    if (lnv_context_create(&cd, &f->ctx) != LNV_OK || lnv_ui_create(f->ctx, NULL, &f->ui) != LNV_OK ||
        lnv_ui_register_builtin_widgets(f->ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED) != LNV_OK ||
        lnv_node_create(f->ui, LNV_WIDGET_PANEL, &f->panel) != LNV_OK ||
        lnv_node_append(f->ui, lnv_ui_root(f->ui), f->panel) != LNV_OK) {
        lnv_test_failf(__FILE__, __LINE__, "fixture");
        return false;
    }
    LNV_CHECK_OK(lnv_node_set_length(f->ui, f->panel, LNV_PROP_WIDTH, lnv_length_dp(100.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f->ui, f->panel, LNV_PROP_HEIGHT, lnv_length_dp(60.0f)));
    return true;
}

static void fxt_close(FxUi *f)
{
    LnvAllocStats st;
    lnv_ui_destroy(f->ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(f->ctx), 0u);
    lnv_context_destroy(f->ctx);
    lnv_tracking_allocator_stats(&f->tracker, &st);
    LNV_CHECK_EQ_U64(st.live_count, 0u);
    lnv_tracking_allocator_destroy(&f->tracker);
}

static void fxt_step(FxUi *f, int64_t ms)
{
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    f->now += ms * 1000000LL;
    fi.width = 400.0f;
    fi.height = 300.0f;
    fi.time_ns = f->now;
    LNV_CHECK_OK(lnv_ui_begin_frame(f->ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(f->ui));
}

static uint64_t fxt_allocs(FxUi *f)
{
    LnvAllocStats st;
    lnv_tracking_allocator_stats(&f->tracker, &st);
    return st.total_count;
}

static LnvUiShadow fxt_shadow(float y, float blur, float spread, uint8_t alpha, uint32_t flags)
{
    LnvUiShadow s;
    memset(&s, 0, sizeof(s));
    s.offset = lnv_vec2(0.0f, y);
    s.blur = blur;
    s.spread = spread;
    s.color = lnv_color8(0u, 0u, 0u, alpha);
    s.flags = flags;
    return s;
}

static LnvResult fxt_set_shadows(LnvUi *ui, LnvNode n, const LnvUiShadow *s, uint32_t count)
{
    LnvValue v = lnv_value_shadows(s, count);
    return lnv_node_set(ui, n, LNV_PROP_BOX_SHADOW, &v);
}

static LnvResult fxt_set_filters(LnvUi *ui, LnvNode n, LnvPropId prop, const LnvFilterOp *ops, uint32_t count)
{
    LnvValue v = lnv_value_filters(ops, count);
    return lnv_node_set(ui, n, prop, &v);
}

static uint32_t fxt_flags(const FxUi *f, LnvNode n)
{
    const LnvUiNode_ *p = lnv_ui_get_node_(f->ui, n);
    return p == NULL ? 0xFFu
                     : (uint32_t)p->layout_cache.flags &
                           (LNV_UI_HOT_FLAG_FILTER | LNV_UI_HOT_FLAG_SHADOW | LNV_UI_HOT_FLAG_BACKDROP);
}

/* ==== Values ================================================================================== */

/* One filter of every kind that has parameters. */
static uint32_t fxt_all_filters(LnvFilterOp *ops)
{
    LnvFilterOp m = lnv_filter_blur(0.0f);
    m.kind = LNV_FILTER_MORPHOLOGY;
    m.u.morphology.radius_x = 1.5f;
    m.u.morphology.radius_y = 2.5f;
    ops[0] = lnv_filter_blur(3.0f);
    ops[1] = lnv_filter_drop_shadow(lnv_vec2(1.0f, 2.0f), 4.0f, lnv_color8(1u, 2u, 3u, 4u));
    ops[2] = lnv_filter_inner_shadow(lnv_vec2(-1.0f, 2.0f), 4.0f, lnv_color8(9u, 8u, 7u, 6u));
    ops[3] = lnv_filter_saturate(0.25f);
    ops[4] = m;
    ops[5] = lnv_filter_outline(2.0f, lnv_color8(255u, 0u, 0u, 255u));
    ops[6] = lnv_filter_fade(lnv_vec2(0.0f, 0.0f), lnv_vec2(0.0f, 10.0f));
    ops[7] = lnv_filter_noise(0.5f);
    ops[8] = lnv_filter_bloom(12.0f, 1.5f);
    return 9u;
}

static void test_values(void)
{
    FxUi f;
    LnvValue v;
    LnvNode row = {0u}, sep = {0u};
    LnvUiShadow s[2];
    LnvFilterOp ops[9], want[9];
    uint32_t n, i;
    LNV_REQUIRE(fxt_open(&f));

    /* Defaults: empty, on every control and node. */
    LNV_CHECK_OK(lnv_node_get(f.ui, f.panel, LNV_PROP_BOX_SHADOW, &v));
    LNV_CHECK_EQ_INT(v.type, LNV_VALUE_SHADOWS);
    LNV_CHECK_EQ_INT(v.u.shadows.count, 0u);
    LNV_CHECK(v.u.shadows.items == NULL);
    LNV_CHECK_OK(lnv_node_get(f.ui, f.panel, LNV_PROP_BACKDROP_FILTER, &v));
    LNV_CHECK_EQ_INT(v.type, LNV_VALUE_FILTERS);
    LNV_CHECK_EQ_INT(v.u.filters.count, 0u);
    LNV_CHECK_EQ_INT(lnv_node_value_source(f.ui, f.panel, LNV_PROP_FILTER), LNV_SOURCE_DEFAULT);

    /* The list is copied, and comes back as it was. */
    s[0] = fxt_shadow(1.0f, 2.0f, 3.0f, 40u, 0u);
    s[1] = fxt_shadow(-4.0f, 0.0f, -5.0f, 60u, LNV_UI_SHADOW_INSET);
    LNV_CHECK_OK(fxt_set_shadows(f.ui, f.panel, s, 2u));
    memset(s, 0xEE, sizeof(s));
    LNV_CHECK_OK(lnv_node_get(f.ui, f.panel, LNV_PROP_BOX_SHADOW, &v));
    LNV_CHECK_EQ_INT(v.u.shadows.count, 2u);
    if (v.u.shadows.count == 2u) {
        const LnvUiShadow *g = v.u.shadows.items;
        LNV_CHECK(g[0].offset.y == 1.0f && g[0].blur == 2.0f && g[0].spread == 3.0f && g[0].color.a == 40u && g[0].flags == 0u);
        LNV_CHECK(g[1].offset.y == -4.0f && g[1].spread == -5.0f && g[1].color.a == 60u && g[1].flags == LNV_UI_SHADOW_INSET);
    }
    LNV_CHECK_EQ_INT(lnv_node_value_source(f.ui, f.panel, LNV_PROP_BOX_SHADOW), LNV_SOURCE_LOCAL);

    /* What lnv_node_get returns may be set again, also in part: it is borrowed from what is being replaced. */
    v.u.shadows.items += 1;
    v.u.shadows.count = 1u;
    LNV_CHECK_OK(lnv_node_set(f.ui, f.panel, LNV_PROP_BOX_SHADOW, &v));
    LNV_CHECK_OK(lnv_node_get(f.ui, f.panel, LNV_PROP_BOX_SHADOW, &v));
    LNV_CHECK(v.u.shadows.count == 1u && v.u.shadows.items[0].spread == -5.0f);

    /* Setting the same again does nothing. */
    {
        LnvUiShadow same = v.u.shadows.items[0];
        const LnvUiShadow *before = v.u.shadows.items;
        uint64_t allocs = fxt_allocs(&f);
        LNV_CHECK_OK(fxt_set_shadows(f.ui, f.panel, &same, 1u));
        LNV_CHECK_EQ_U64(fxt_allocs(&f), allocs);
        LNV_CHECK_OK(lnv_node_get(f.ui, f.panel, LNV_PROP_BOX_SHADOW, &v));
        LNV_CHECK(v.u.shadows.items == before);
        same.flags = 0u;
        LNV_CHECK_OK(fxt_set_shadows(f.ui, f.panel, &same, 1u));
        LNV_CHECK_OK(lnv_node_get(f.ui, f.panel, LNV_PROP_BOX_SHADOW, &v));
        LNV_CHECK_EQ_INT(v.u.shadows.items[0].flags, 0u);
    }

    /* An empty list is a value of its own: it hides what a style says. */
    LNV_CHECK_OK(fxt_set_shadows(f.ui, f.panel, NULL, 0u));
    LNV_CHECK_EQ_INT(lnv_node_value_source(f.ui, f.panel, LNV_PROP_BOX_SHADOW), LNV_SOURCE_LOCAL);
    LNV_CHECK_OK(lnv_node_clear(f.ui, f.panel, LNV_PROP_BOX_SHADOW));
    LNV_CHECK_EQ_INT(lnv_node_value_source(f.ui, f.panel, LNV_PROP_BOX_SHADOW), LNV_SOURCE_DEFAULT);

    /* Filters of every kind. */
    n = fxt_all_filters(ops);
    memcpy(want, ops, sizeof(want));
    LNV_CHECK_OK(fxt_set_filters(f.ui, f.panel, LNV_PROP_FILTER, ops, n));
    memset(ops, 0xEE, sizeof(ops));
    LNV_CHECK_OK(lnv_node_get(f.ui, f.panel, LNV_PROP_FILTER, &v));
    LNV_CHECK_EQ_INT(v.u.filters.count, n);
    LNV_CHECK(v.u.filters.count == n && memcmp(v.u.filters.items, want, sizeof(want)) == 0);
    /* Each parameter counts when values are compared. */
    for (i = 0u; i < n; ++i) {
        LnvFilterOp one = want[i];
        LnvValue a = lnv_value_filters(&want[i], 1u), b = lnv_value_filters(&one, 1u);
        LNV_CHECK(lnv_uifx_equals_(&a, &b));
        one.u.reserved[23] = 5.0f;                      /* behind the parameters of every kind */
        LNV_CHECK(lnv_uifx_equals_(&a, &b));
        one.u.reserved[1] += 1.0f;
        LNV_CHECK(!lnv_uifx_equals_(&a, &b));
    }

    /* A Row is a control; a MenuSeparator is a plain node: it has only `filter`. */
    LNV_CHECK_OK(lnv_node_create(f.ui, LNV_WIDGET_ROW, &row));
    LNV_CHECK_OK(fxt_set_shadows(f.ui, row, NULL, 0u));
    LNV_CHECK_OK(lnv_node_create(f.ui, LNV_WIDGET_MENU_SEPARATOR, &sep));
    LNV_CHECK_OK(fxt_set_filters(f.ui, sep, LNV_PROP_FILTER, want, 1u));
    LNV_CHECK_EQ_INT(fxt_set_filters(f.ui, sep, LNV_PROP_BACKDROP_FILTER, want, 1u), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(fxt_set_shadows(f.ui, sep, NULL, 0u), LNV_ERR_INVALID_ARGUMENT);
    lnv_node_destroy(f.ui, row);
    lnv_node_destroy(f.ui, sep);

    /* By name, and what tools read. */
    {
        LnvPropId id = 0u;
        LnvPropertyInfo info;
        LNV_CHECK_OK(lnv_ui_find_property(f.ui, "boxShadow", &id));
        LNV_CHECK_EQ_INT(id, LNV_PROP_BOX_SHADOW);
        LNV_CHECK_OK(lnv_ui_property_info(f.ui, id, &info));
        LNV_CHECK_EQ_INT(info.type, LNV_VALUE_SHADOWS);
        LNV_CHECK_EQ_INT(info.owner, LNV_WIDGET_CONTROL);
        LNV_CHECK_EQ_INT(info.flags, LNV_PROP_AFFECTS_RENDER | LNV_PROP_ANIMATABLE);
        LNV_CHECK_OK(lnv_ui_property_info(f.ui, LNV_PROP_FILTER, &info));
        LNV_CHECK_EQ_INT(info.owner, LNV_WIDGET_NODE);
    }
    fxt_close(&f);
}

static void test_value_errors(void)
{
    FxUi f;
    LnvUiShadow s[LNV_UI_MAX_SHADOWS + 1u];
    LnvFilterOp ops[LNV_CANVAS_MAX_LAYER_FILTERS + 1u];
    LnvValue v;
    uint32_t i;
    LNV_REQUIRE(fxt_open(&f));
    s[0] = fxt_shadow(3.0f, 4.0f, 0.0f, 99u, 0u);
    LNV_CHECK_OK(fxt_set_shadows(f.ui, f.panel, s, 1u));

    for (i = 0u; i < 9u; ++i) {
        LnvUiShadow b[2];
        b[0] = b[1] = fxt_shadow(1.0f, 2.0f, 0.0f, 40u, 0u);
        switch (i) {
        case 0u: b[1].offset.x = (float)NAN; break;
        case 1u: b[1].offset.y = (float)INFINITY; break;
        case 2u: b[1].blur = -0.5f; break;
        case 3u: b[1].blur = (float)NAN; break;
        case 4u: b[1].blur = (float)INFINITY; break;
        case 5u: b[1].spread = (float)NAN; break;
        case 6u: b[1].spread = -(float)INFINITY; break;
        case 7u: b[1].flags = 2u; break;
        default: b[1].flags = 0x80000001u; break;
        }
        LNV_CHECK_EQ_INT(fxt_set_shadows(f.ui, f.panel, b, 2u), LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK_OK(fxt_set_shadows(f.ui, f.panel, b, 1u));
        LNV_CHECK_OK(fxt_set_shadows(f.ui, f.panel, s, 1u));
    }
    LNV_CHECK_EQ_INT(fxt_set_shadows(f.ui, f.panel, NULL, 1u), LNV_ERR_INVALID_ARGUMENT);
    for (i = 0u; i <= LNV_UI_MAX_SHADOWS; ++i) s[i] = fxt_shadow((float)i, 1.0f, 0.0f, 40u, 0u);
    LNV_CHECK_EQ_INT(fxt_set_shadows(f.ui, f.panel, s, LNV_UI_MAX_SHADOWS + 1u), LNV_ERR_LIMIT_EXCEEDED);
    LNV_CHECK_EQ_INT(fxt_set_shadows(f.ui, f.panel, s, UINT32_MAX), LNV_ERR_LIMIT_EXCEEDED);
    LNV_CHECK_OK(lnv_node_get(f.ui, f.panel, LNV_PROP_BOX_SHADOW, &v));
    LNV_CHECK(v.u.shadows.count == 1u && v.u.shadows.items[0].color.a == 99u);   /* the old value is still there */
    LNV_CHECK_OK(fxt_set_shadows(f.ui, f.panel, s, LNV_UI_MAX_SHADOWS));

    /* The other type, and a plain colour. */
    v = lnv_value_filters(NULL, 0u);
    LNV_CHECK_EQ_INT(lnv_node_set(f.ui, f.panel, LNV_PROP_BOX_SHADOW, &v), LNV_ERR_INVALID_ARGUMENT);
    v = lnv_value_color(lnv_color8(1u, 2u, 3u, 4u));
    LNV_CHECK_EQ_INT(lnv_node_set(f.ui, f.panel, LNV_PROP_FILTER, &v), LNV_ERR_INVALID_ARGUMENT);

    for (i = 0u; i < 20u; ++i) {
        LnvFilterOp b[2];
        b[0] = lnv_filter_blur(1.0f);
        b[1] = lnv_filter_blur(2.0f);
        switch (i) {
        case 0u: b[1].u.blur.sigma_x = -1.0f; break;
        case 1u: b[1].u.blur.sigma_y = (float)NAN; break;
        case 2u: b[1].u.blur.tile_mode = 99u; break;
        case 3u: b[1].flags = 1u; break;
        case 4u: b[1].kind = 99u; break;
        case 5u: b[1] = lnv_filter_drop_shadow(lnv_vec2(0.0f, 0.0f), -1.0f, lnv_color8(0u, 0u, 0u, 1u)); break;
        case 6u: b[1] = lnv_filter_saturate((float)INFINITY); break;
        case 7u: b[1] = lnv_filter_outline(-1.0f, lnv_color8(0u, 0u, 0u, 1u)); break;
        case 8u: b[1] = lnv_filter_noise((float)NAN); break;
        case 9u: b[1] = lnv_filter_noise(0.5f); b[1].u.noise.size = -1.0f; break;
        case 10u: b[1] = lnv_filter_fade(lnv_vec2((float)NAN, 0.0f), lnv_vec2(0.0f, 0.0f)); break;
        case 11u: b[1].kind = LNV_FILTER_MORPHOLOGY; b[1].u.morphology.radius_x = 1.0f; b[1].u.morphology.radius_y = -1.0f; break;
        case 13u: b[1] = lnv_filter_bloom((float)NAN, 1.0f); break;
        case 14u: b[1] = lnv_filter_bloom(4.0f, -1.0f); break;
        case 15u: b[1] = lnv_filter_bloom(4.0f, 1.0f); b[1].u.bloom.flags = 2u; break;
        case 12u: { LnvGpuTexture none = {0u}; b[1] = lnv_filter_color_lut(none, LNV_FILTER_LUT_CUBE); break; }
        case 16u: b[1].kind = LNV_FILTER_BLOOM; break;                     /* by hand: nothing names its code */
        case 17u: b[1] = lnv_filter_outline(1.0f, lnv_color8(0u, 0u, 0u, 1u)); b[1].u.outline.code = lnv_filter_bloom_code; break;
        case 18u: { LnvGpuTexture some = {5u}; b[1] = lnv_filter_color_lut(some, LNV_FILTER_LUT_CUBE); b[1].u.lut.code = NULL; break; }
        default: b[1] = lnv_filter_inner_shadow(lnv_vec2(0.0f, 0.0f), 1.0f, lnv_color8(0u, 0u, 0u, 1u));
                 b[1].u.shadow.flags = LNV_FILTER_SHADOW_ONLY; break;
        }
        LNV_CHECK_EQ_INT(fxt_set_filters(f.ui, f.panel, LNV_PROP_FILTER, b, 2u), LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK_EQ_INT(fxt_set_filters(f.ui, f.panel, LNV_PROP_BACKDROP_FILTER, b, 2u), LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK(strstr(lnv_context_last_error(f.ctx), "filter 1") != NULL);
    }
    for (i = 0u; i <= LNV_CANVAS_MAX_LAYER_FILTERS; ++i) ops[i] = lnv_filter_noise(0.1f);
    LNV_CHECK_EQ_INT(fxt_set_filters(f.ui, f.panel, LNV_PROP_FILTER, ops, LNV_CANVAS_MAX_LAYER_FILTERS + 1u), LNV_ERR_LIMIT_EXCEEDED);
    LNV_CHECK_EQ_INT(fxt_set_filters(f.ui, f.panel, LNV_PROP_FILTER, NULL, 1u), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_OK(lnv_node_get(f.ui, f.panel, LNV_PROP_FILTER, &v));
    LNV_CHECK_EQ_INT(v.u.filters.count, 0u);
    LNV_CHECK_OK(fxt_set_filters(f.ui, f.panel, LNV_PROP_FILTER, ops, LNV_CANVAS_MAX_LAYER_FILTERS));

    /* A model has no such values. */
    {
        LnvStore *store = NULL;
        LNV_CHECK_OK(lnv_store_create(f.ctx, NULL, &store));
        v = lnv_value_shadows(s, 1u);
        LNV_CHECK_EQ_INT(lnv_store_set(store, "a", &v), LNV_ERR_INVALID_ARGUMENT);
        v = lnv_value_filters(ops, 1u);
        LNV_CHECK_EQ_INT(lnv_store_set(store, "a", &v), LNV_ERR_INVALID_ARGUMENT);
        lnv_store_destroy(store);
    }
    fxt_close(&f);
}

/* A theme with a shadow for class "card", another one while it is hovered, and glass for class "glass". */
static LnvResult fxt_theme(LnvContext *ctx, LnvTheme *base, uint32_t shadow_count, int64_t transition_ns, LnvTheme **out)
{
    LnvUiShadow s[3], h[1];
    LnvFilterOp glass[2];
    LnvThemeToken tok[1];
    LnvStyleSetter s0[1], s1[1], s2[2];
    LnvStyleRule rules[3];
    LnvThemeDesc td = lnv_theme_desc_default();
    uint32_t i;
    memset(tok, 0, sizeof(tok));
    memset(s0, 0, sizeof(s0));
    memset(s1, 0, sizeof(s1));
    memset(s2, 0, sizeof(s2));
    memset(rules, 0, sizeof(rules));
    for (i = 0u; i < 3u; ++i) s[i] = fxt_shadow(10.0f + (float)i, 4.0f, 0.0f, 100u, 0u);
    h[0] = fxt_shadow(20.0f, 8.0f, 2.0f, 200u, 0u);
    glass[0] = lnv_filter_blur(20.0f);
    glass[1] = lnv_filter_noise(0.02f);
    tok[0].name = "test.shadow";
    tok[0].value = lnv_value_shadows(s, shadow_count);
    s0[0].property = "boxShadow";
    s0[0].token = "test.shadow";
    s0[0].transition_ns = transition_ns;
    s0[0].transition_easing = lnv_easing_preset(LNV_EASE_LINEAR);
    s1[0] = s0[0];
    s1[0].token = NULL;
    s1[0].value = lnv_value_shadows(h, 1u);
    s2[0].property = "backdropFilter";
    s2[0].value = lnv_value_filters(glass, 2u);
    s2[1].property = "filter";
    s2[1].value = lnv_value_filters(glass, 1u);
    rules[0].widget = "Panel";
    rules[0].style_class = "card";
    rules[0].setters = s0;
    rules[0].setter_count = 1u;
    rules[1] = rules[0];
    rules[1].states = LNV_STATE_CHECKED;
    rules[1].setters = s1;
    rules[2] = rules[0];
    rules[2].style_class = "glass";
    rules[2].setters = s2;
    rules[2].setter_count = 2u;
    td.base = base;
    td.tokens = tok;
    td.token_count = 1u;
    td.rules = rules;
    td.rule_count = 3u;
    return lnv_theme_create(ctx, &td, out);
}

static float fxt_y(const FxUi *f, LnvNode n)
{
    LnvValue v;
    if (lnv_node_get(f->ui, n, LNV_PROP_BOX_SHADOW, &v) != LNV_OK || v.u.shadows.count == 0u) return -1.0f;
    return v.u.shadows.items[0].offset.y;
}

static void test_oom(void)
{
    int64_t k;
    int step;
    for (step = 0; step < 4; ++step) {
        bool done = false;
        for (k = 0; k < 400 && !done; ++k) {
            FxUi f;
            LnvUiShadow s[2];
            LnvFilterOp ops[9];
            LnvTheme *th = NULL;
            LnvResult r = LNV_OK;
            uint32_t n = fxt_all_filters(ops);
            LNV_REQUIRE(fxt_open(&f));
            s[0] = fxt_shadow(1.0f, 2.0f, 0.0f, 40u, 0u);
            s[1] = fxt_shadow(2.0f, 2.0f, 0.0f, 40u, 0u);
            if (step == 1) LNV_CHECK_OK(fxt_set_shadows(f.ui, f.panel, s, 1u));
            if (step == 3) {
                LNV_CHECK_OK(fxt_theme(f.ctx, NULL, 2u, 0, &th));
                LNV_CHECK_OK(lnv_ui_set_theme(f.ui, th));
                LNV_CHECK_OK(lnv_node_add_class(f.ui, f.panel, "card"));
            }
            lnv_tracking_allocator_fail_after(&f.tracker, k);
            if (step == 0) r = fxt_set_filters(f.ui, f.panel, LNV_PROP_FILTER, ops, n);
            if (step == 1) r = fxt_set_shadows(f.ui, f.panel, s, 2u);
            if (step == 2) r = fxt_theme(f.ctx, NULL, 2u, 0, &th);
            if (step == 3) r = lnv_ui_update(f.ui);
            lnv_tracking_allocator_fail_after(&f.tracker, -1);
            if (r == LNV_OK) done = true;
            else LNV_CHECK_EQ_INT(r, LNV_ERR_OUT_OF_MEMORY);
            if (step == 0) LNV_CHECK_EQ_INT(fxt_flags(&f, f.panel), done ? LNV_UI_HOT_FLAG_FILTER : 0u);
            if (step == 1) LNV_CHECK_NEAR(fxt_y(&f, f.panel), 1.0f, 0.0f);
            if (step == 2) LNV_CHECK((th != NULL) == done);
            if (step == 3) {
                fxt_step(&f, 16);
                LNV_CHECK_NEAR(fxt_y(&f, f.panel), 10.0f, 0.0f);
                LNV_CHECK_EQ_INT(fxt_flags(&f, f.panel), LNV_UI_HOT_FLAG_SHADOW);
            }
            if (th != NULL) lnv_theme_release(th);
            fxt_close(&f);
        }
        LNV_CHECK(done && k > 1);   /* something did allocate */
    }
}

/* ==== Hot flags =============================================================================== */

static void test_hot_flags(void)
{
    const uint32_t F = LNV_UI_HOT_FLAG_FILTER, S = LNV_UI_HOT_FLAG_SHADOW, B = LNV_UI_HOT_FLAG_BACKDROP;
    FxUi f;
    LnvUiShadow s = fxt_shadow(1.0f, 2.0f, 0.0f, 40u, 0u);
    LnvFilterOp op = lnv_filter_blur(4.0f);
    LnvTheme *th = NULL, *none = NULL, *dark = NULL;
    LnvNode inner = {0u};
    LNV_REQUIRE(fxt_open(&f));
    fxt_step(&f, 16);
    LNV_CHECK_EQ_INT(fxt_flags(&f, f.panel), 0u);

    /* Set and clear, at once and after an update that computes everything again. */
    LNV_CHECK_OK(fxt_set_shadows(f.ui, f.panel, &s, 1u));
    LNV_CHECK_EQ_INT(fxt_flags(&f, f.panel), S);
    LNV_CHECK_OK(fxt_set_filters(f.ui, f.panel, LNV_PROP_FILTER, &op, 1u));
    LNV_CHECK_OK(fxt_set_filters(f.ui, f.panel, LNV_PROP_BACKDROP_FILTER, &op, 1u));
    LNV_CHECK_EQ_INT(fxt_flags(&f, f.panel), F | S | B);
    LNV_CHECK_OK(lnv_node_add_class(f.ui, f.panel, "x"));
    fxt_step(&f, 16);
    LNV_CHECK_EQ_INT(fxt_flags(&f, f.panel), F | S | B);
    LNV_CHECK_OK(fxt_set_shadows(f.ui, f.panel, NULL, 0u));
    LNV_CHECK_EQ_INT(fxt_flags(&f, f.panel), F | B);
    LNV_CHECK_OK(lnv_node_clear(f.ui, f.panel, LNV_PROP_BACKDROP_FILTER));
    LNV_CHECK_EQ_INT(fxt_flags(&f, f.panel), F);
    LNV_CHECK_OK(lnv_node_clear(f.ui, f.panel, LNV_PROP_FILTER));
    LNV_CHECK_OK(lnv_node_clear(f.ui, f.panel, LNV_PROP_BOX_SHADOW));
    LNV_CHECK_EQ_INT(fxt_flags(&f, f.panel), 0u);

    /* Theme, class and state. They are not inherited. */
    LNV_CHECK_OK(lnv_node_create(f.ui, LNV_WIDGET_TEXT, &inner));
    LNV_CHECK_OK(lnv_node_append(f.ui, f.panel, inner));
    LNV_CHECK_OK(fxt_theme(f.ctx, NULL, 2u, 0, &th));
    LNV_CHECK_OK(fxt_theme(f.ctx, NULL, 0u, 0, &none));
    LNV_CHECK_OK(lnv_node_add_class(f.ui, f.panel, "card"));
    fxt_step(&f, 16);
    LNV_CHECK_EQ_INT(fxt_flags(&f, f.panel), 0u);
    LNV_CHECK_OK(lnv_ui_set_theme(f.ui, th));
    fxt_step(&f, 16);
    LNV_CHECK_EQ_INT(fxt_flags(&f, f.panel), S);
    LNV_CHECK_EQ_INT(fxt_flags(&f, inner), 0u);
    LNV_CHECK_NEAR(fxt_y(&f, f.panel), 10.0f, 0.0f);
    LNV_CHECK_EQ_INT(lnv_node_value_source(f.ui, f.panel, LNV_PROP_BOX_SHADOW), LNV_SOURCE_STYLE_CLASS);
    LNV_CHECK_OK(lnv_node_add_class(f.ui, f.panel, "glass"));
    fxt_step(&f, 16);
    LNV_CHECK_EQ_INT(fxt_flags(&f, f.panel), F | S | B);
    LNV_CHECK_OK(lnv_node_remove_class(f.ui, f.panel, "glass"));
    fxt_step(&f, 16);
    LNV_CHECK_EQ_INT(fxt_flags(&f, f.panel), S);
    LNV_CHECK_OK(lnv_ui_set_theme(f.ui, none));             /* a hot reload: the same token, now empty */
    fxt_step(&f, 16);
    LNV_CHECK_EQ_INT(fxt_flags(&f, f.panel), 0u);
    LNV_CHECK_OK(lnv_node_set_state(f.ui, f.panel, LNV_STATE_CHECKED, true));
    fxt_step(&f, 16);
    LNV_CHECK_EQ_INT(fxt_flags(&f, f.panel), S);
    LNV_CHECK_NEAR(fxt_y(&f, f.panel), 20.0f, 0.0f);
    LNV_CHECK_OK(fxt_set_shadows(f.ui, f.panel, NULL, 0u)); /* the empty local list wins */
    LNV_CHECK_EQ_INT(fxt_flags(&f, f.panel), 0u);
    fxt_step(&f, 16);
    LNV_CHECK_EQ_INT(fxt_flags(&f, f.panel), 0u);
    LNV_CHECK_OK(lnv_node_clear(f.ui, f.panel, LNV_PROP_BOX_SHADOW));
    LNV_CHECK_EQ_INT(fxt_flags(&f, f.panel), S);
    LNV_CHECK_OK(lnv_node_set_state(f.ui, f.panel, LNV_STATE_CHECKED, false));
    fxt_step(&f, 16);
    LNV_CHECK_EQ_INT(fxt_flags(&f, f.panel), 0u);

    /* The theme of a subtree. */
    LNV_CHECK_OK(lnv_node_set_theme(f.ui, f.panel, th));
    fxt_step(&f, 16);
    LNV_CHECK_EQ_INT(fxt_flags(&f, f.panel), S);
    LNV_CHECK_OK(lnv_node_set_theme(f.ui, f.panel, NULL));
    fxt_step(&f, 16);
    LNV_CHECK_EQ_INT(fxt_flags(&f, f.panel), 0u);
    LNV_CHECK_OK(lnv_theme_create_builtin(f.ctx, LNV_BUILTIN_THEME_DARK, NULL, &dark));
    LNV_CHECK_OK(lnv_ui_set_theme(f.ui, dark));
    fxt_step(&f, 16);
    LNV_CHECK_EQ_INT(fxt_flags(&f, f.panel), 0u);

    lnv_theme_release(th);
    lnv_theme_release(none);
    lnv_theme_release(dark);
    fxt_close(&f);
}

/* A widget of the application may declare such properties too, with a default that is not empty. */
static void test_custom_widget(void)
{
    FxUi f;
    LnvUiShadow glow = fxt_shadow(0.0f, 6.0f, 1.0f, 77u, 0u);
    LnvFilterOp blur = lnv_filter_blur(2.0f);
    LnvPropertyDesc props[2];
    LnvWidgetClassDesc d;
    LnvWidgetClassId cls = 0u;
    LnvPropId glow_id = 0u, look_id = 0u;
    LnvNode n = {0u};
    LnvValue v;
    LNV_REQUIRE(fxt_open(&f));
    memset(props, 0, sizeof(props));
    props[0].name = "glow";
    props[0].type = LNV_VALUE_SHADOWS;
    props[0].flags = LNV_PROP_AFFECTS_RENDER | LNV_PROP_ANIMATABLE;
    props[0].default_value = lnv_value_shadows(&glow, 1u);
    props[0].min_value = -(float)INFINITY;
    props[0].max_value = (float)INFINITY;
    props[1] = props[0];
    props[1].name = "look";
    props[1].type = LNV_VALUE_FILTERS;
    props[1].default_value = lnv_value_filters(&blur, 1u);
    memset(&d, 0, sizeof(d));
    d.size = (uint32_t)sizeof(d);
    d.name = "Lamp";
    d.base = "Control";
    d.properties = props;
    d.property_count = 2u;
    LNV_CHECK_OK(lnv_ui_register_widget(f.ui, &d, &cls));
    LNV_CHECK_OK(lnv_node_create(f.ui, cls, &n));
    LNV_CHECK_OK(lnv_node_append(f.ui, lnv_ui_root(f.ui), n));
    LNV_CHECK_OK(lnv_ui_find_property(f.ui, "glow", &glow_id));
    LNV_CHECK_OK(lnv_ui_find_property(f.ui, "look", &look_id));
    glow.color.a = 1u;
    blur.u.blur.sigma_x = 9.0f;
    LNV_CHECK_OK(lnv_node_get(f.ui, n, glow_id, &v));
    LNV_CHECK(v.type == LNV_VALUE_SHADOWS && v.u.shadows.count == 1u && v.u.shadows.items[0].color.a == 77u);
    LNV_CHECK_OK(lnv_node_get(f.ui, n, look_id, &v));
    LNV_CHECK(v.type == LNV_VALUE_FILTERS && v.u.filters.count == 1u && v.u.filters.items[0].u.blur.sigma_x == 2.0f);
    fxt_step(&f, 16);
    LNV_CHECK_EQ_INT(fxt_flags(&f, n), 0u);
    fxt_close(&f);
}

/* ==== Animation =============================================================================== */

/* Every value that is shown on the way could have been set. */
static LnvValue fxt_now(const FxUi *f, LnvPropId prop)
{
    LnvValue v;
    memset(&v, 0, sizeof(v));
    LNV_CHECK_OK(lnv_node_get(f->ui, f->panel, prop, &v));
    LNV_CHECK_OK(lnv_uifx_validate_(f->ui, &v));
    return v;
}

static void fxt_check_shadow(const LnvValue *v, uint32_t i, float y, float blur, float spread, int alpha, uint32_t flags,
                             int line)
{
    const LnvUiShadow *s;
    if (v->u.shadows.count <= i) {
        lnv_test_failf(__FILE__, line, "%u shadows only", (unsigned)v->u.shadows.count);
        return;
    }
    s = &v->u.shadows.items[i];
    if (fabsf(s->offset.y - y) > 0.01f || fabsf(s->blur - blur) > 0.01f || fabsf(s->spread - spread) > 0.01f ||
        (int)s->color.a < alpha - 1 || (int)s->color.a > alpha + 1 || s->flags != flags) {
        lnv_test_failf(__FILE__, line, "shadow %u: y %g, blur %g, spread %g, alpha %d, flags %u", (unsigned)i,
                       (double)s->offset.y, (double)s->blur, (double)s->spread, (int)s->color.a, (unsigned)s->flags);
    }
}
#define FXT_SHADOW(v, i, y, blur, spread, alpha, flags) fxt_check_shadow(&(v), i, y, blur, spread, alpha, flags, __LINE__)

typedef struct FxtSeen {
    FxUi *f;
    int count;
    float last_y;        /* of the first shadow in the new value; -1 for none */
} FxtSeen;

static void fxt_on_changed(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    FxtSeen *seen = (FxtSeen *)user;
    const LnvValueChangedEventArgs *args = (const LnvValueChangedEventArgs *)ev->args;
    LNV_UNUSED(ui);
    if (args->property != LNV_PROP_BOX_SHADOW) return;
    seen->count++;
    LNV_CHECK_EQ_INT(args->old_value.type, LNV_VALUE_SHADOWS);
    LNV_CHECK_OK(lnv_uifx_validate_(NULL, &args->old_value));
    seen->last_y = args->new_value.u.shadows.count > 0u ? args->new_value.u.shadows.items[0].offset.y : -1.0f;
}

/* Style transitions, with the layers that one side does not have, and a change of mind on the way. */
static void test_transition(void)
{
    FxUi f;
    LnvTheme *th = NULL, *none = NULL;
    FxtSeen seen;
    LnvValue v;
    uint64_t allocs;
    int i;
    LNV_REQUIRE(fxt_open(&f));
    LNV_CHECK_OK(fxt_theme(f.ctx, NULL, 2u, 100000000LL, &th));
    LNV_CHECK_OK(fxt_theme(f.ctx, NULL, 0u, 100000000LL, &none));
    LNV_CHECK_OK(lnv_ui_set_theme(f.ui, th));
    LNV_CHECK_OK(lnv_node_add_class(f.ui, f.panel, "card"));
    memset(&seen, 0, sizeof(seen));
    seen.f = &f;
    LNV_CHECK_OK(lnv_node_on(f.ui, f.panel, LNV_UI_EVENT_PROPERTY_CHANGED, 0u, fxt_on_changed, &seen, NULL));
    fxt_step(&f, 16);
    fxt_step(&f, 16);
    v = fxt_now(&f, LNV_PROP_BOX_SHADOW);
    LNV_CHECK_EQ_INT(v.u.shadows.count, 2u);

    /* Two layers to one: the second one fades where it is. */
    LNV_CHECK_OK(lnv_node_set_state(f.ui, f.panel, LNV_STATE_CHECKED, true));
    fxt_step(&f, 16);
    v = fxt_now(&f, LNV_PROP_BOX_SHADOW);
    FXT_SHADOW(v, 0u, 10.0f, 4.0f, 0.0f, 100, 0u);
    seen.count = 0;
    fxt_step(&f, 50);
    v = fxt_now(&f, LNV_PROP_BOX_SHADOW);
    LNV_CHECK_EQ_INT(v.u.shadows.count, 2u);
    FXT_SHADOW(v, 0u, 15.0f, 6.0f, 1.0f, 150, 0u);
    FXT_SHADOW(v, 1u, 11.0f, 4.0f, 0.0f, 50, 0u);
    LNV_CHECK_EQ_INT(seen.count, 1);
    LNV_CHECK_NEAR(seen.last_y, 15.0f, 0.01f);
    LNV_CHECK_EQ_INT(fxt_flags(&f, f.panel), LNV_UI_HOT_FLAG_SHADOW);

    /* Back again from there. */
    LNV_CHECK_OK(lnv_node_set_state(f.ui, f.panel, LNV_STATE_CHECKED, false));
    fxt_step(&f, 0);
    v = fxt_now(&f, LNV_PROP_BOX_SHADOW);
    LNV_CHECK_EQ_INT(v.u.shadows.count, 2u);
    FXT_SHADOW(v, 0u, 15.0f, 6.0f, 1.0f, 150, 0u);
    FXT_SHADOW(v, 1u, 11.0f, 4.0f, 0.0f, 50, 0u);
    fxt_step(&f, 50);
    v = fxt_now(&f, LNV_PROP_BOX_SHADOW);
    FXT_SHADOW(v, 0u, 12.5f, 5.0f, 0.5f, 125, 0u);
    FXT_SHADOW(v, 1u, 11.0f, 4.0f, 0.0f, 75, 0u);
    fxt_step(&f, 60);
    v = fxt_now(&f, LNV_PROP_BOX_SHADOW);
    FXT_SHADOW(v, 0u, 10.0f, 4.0f, 0.0f, 100, 0u);
    fxt_step(&f, 16);
    LNV_CHECK(!lnv_ui_needs_frame(f.ui, NULL));

    /* From nothing and to nothing: something is drawn for exactly as long as it takes. */
    LNV_CHECK_OK(lnv_ui_set_theme(f.ui, none));
    fxt_step(&f, 16);
    LNV_CHECK_EQ_INT(fxt_flags(&f, f.panel), 0u);
    LNV_CHECK_OK(lnv_node_set_state(f.ui, f.panel, LNV_STATE_CHECKED, true));
    fxt_step(&f, 0);
    v = fxt_now(&f, LNV_PROP_BOX_SHADOW);
    FXT_SHADOW(v, 0u, 20.0f, 8.0f, 2.0f, 0, 0u);
    fxt_step(&f, 50);
    v = fxt_now(&f, LNV_PROP_BOX_SHADOW);
    FXT_SHADOW(v, 0u, 20.0f, 8.0f, 2.0f, 100, 0u);
    fxt_step(&f, 60);
    v = fxt_now(&f, LNV_PROP_BOX_SHADOW);
    FXT_SHADOW(v, 0u, 20.0f, 8.0f, 2.0f, 200, 0u);
    LNV_CHECK_OK(lnv_node_set_state(f.ui, f.panel, LNV_STATE_CHECKED, false));
    fxt_step(&f, 0);
    fxt_step(&f, 50);
    v = fxt_now(&f, LNV_PROP_BOX_SHADOW);
    FXT_SHADOW(v, 0u, 20.0f, 8.0f, 2.0f, 100, 0u);
    LNV_CHECK_EQ_INT(fxt_flags(&f, f.panel), LNV_UI_HOT_FLAG_SHADOW);
    fxt_step(&f, 60);
    LNV_CHECK_EQ_INT(fxt_flags(&f, f.panel), 0u);
    LNV_CHECK_EQ_INT(fxt_now(&f, LNV_PROP_BOX_SHADOW).u.shadows.count, 0u);
    LNV_CHECK_NEAR(seen.last_y, -1.0f, 0.0f);

    /* Changing one's mind in every frame neither piles up layers nor allocates more and more. */
    LNV_CHECK_OK(lnv_ui_set_theme(f.ui, th));
    fxt_step(&f, 16);
    for (i = 0; i < 40; ++i) {
        LNV_CHECK_OK(lnv_node_set_state(f.ui, f.panel, LNV_STATE_CHECKED, (i & 1) == 0));
        fxt_step(&f, 7);
        LNV_CHECK(fxt_now(&f, LNV_PROP_BOX_SHADOW).u.shadows.count <= 2u);
    }

    /* Without a listener, a step of the animation allocates nothing. */
    lnv_node_destroy(f.ui, f.panel);
    LNV_CHECK_OK(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &f.panel));
    LNV_CHECK_OK(lnv_node_append(f.ui, lnv_ui_root(f.ui), f.panel));
    LNV_CHECK_OK(lnv_node_add_class(f.ui, f.panel, "card"));
    fxt_step(&f, 16);
    LNV_CHECK_OK(lnv_node_set_state(f.ui, f.panel, LNV_STATE_CHECKED, true));
    fxt_step(&f, 16);
    fxt_step(&f, 16);
    allocs = fxt_allocs(&f);
    for (i = 0; i < 4; ++i) fxt_step(&f, 16);
    LNV_CHECK_EQ_U64(fxt_allocs(&f), allocs);
    LNV_CHECK(fxt_y(&f, f.panel) > 15.0f && fxt_y(&f, f.panel) < 20.0f);

    /* Less motion: at once. */
    LNV_CHECK_OK(lnv_node_set_state(f.ui, f.panel, LNV_STATE_CHECKED, false));
    fxt_step(&f, 16);
    lnv_anim_driver_set_reduced_motion(lnv_ui_anim_driver(f.ui), true);
    LNV_CHECK_OK(lnv_node_set_state(f.ui, f.panel, LNV_STATE_CHECKED, true));
    fxt_step(&f, 16);
    LNV_CHECK_NEAR(fxt_y(&f, f.panel), 20.0f, 0.0f);

    /* A node that goes away in the middle. */
    lnv_anim_driver_set_reduced_motion(lnv_ui_anim_driver(f.ui), false);
    LNV_CHECK_OK(lnv_node_set_state(f.ui, f.panel, LNV_STATE_CHECKED, false));
    fxt_step(&f, 16);
    lnv_node_destroy(f.ui, f.panel);
    fxt_step(&f, 16);
    lnv_theme_release(th);
    lnv_theme_release(none);
    fxt_close(&f);
}

/* A state whose shadows cannot be reached step by step ends the transition that is running. */
static void test_transition_jump(void)
{
    FxUi f;
    LnvUiShadow normal = fxt_shadow(10.0f, 4.0f, 0.0f, 100u, 0u), sel = fxt_shadow(20.0f, 4.0f, 0.0f, 100u, 0u), in[8];
    LnvStyleSetter s[3];
    LnvStyleRule rules[3];
    LnvThemeDesc td = lnv_theme_desc_default();
    LnvTheme *th = NULL;
    LnvValue v;
    uint32_t i;
    LNV_REQUIRE(fxt_open(&f));
    memset(s, 0, sizeof(s));
    memset(rules, 0, sizeof(rules));
    for (i = 0u; i < 8u; ++i) in[i] = fxt_shadow(30.0f, 4.0f, 0.0f, 100u, LNV_UI_SHADOW_INSET);
    s[0].value = lnv_value_shadows(&normal, 1u);
    s[1].value = lnv_value_shadows(&sel, 1u);
    s[2].value = lnv_value_shadows(in, 8u);
    for (i = 0u; i < 3u; ++i) {
        s[i].property = "boxShadow";
        s[i].transition_ns = 100000000LL;
        s[i].transition_easing = lnv_easing_preset(LNV_EASE_LINEAR);
        rules[i].widget = "Panel";
        rules[i].setters = &s[i];
        rules[i].setter_count = 1u;
    }
    rules[1].states = LNV_STATE_SELECTED;
    rules[2].states = LNV_STATE_CHECKED;
    td.rules = rules;
    td.rule_count = 3u;
    LNV_CHECK_OK(lnv_theme_create(f.ctx, &td, &th));
    LNV_CHECK_OK(lnv_ui_set_theme(f.ui, th));
    fxt_step(&f, 16);
    LNV_CHECK_OK(lnv_node_set_state(f.ui, f.panel, LNV_STATE_SELECTED, true));
    fxt_step(&f, 0);
    fxt_step(&f, 50);
    LNV_CHECK_NEAR(fxt_y(&f, f.panel), 15.0f, 0.01f);
    LNV_CHECK_OK(lnv_node_set_state(f.ui, f.panel, LNV_STATE_SELECTED, false));
    LNV_CHECK_OK(lnv_node_set_state(f.ui, f.panel, LNV_STATE_CHECKED, true));
    fxt_step(&f, 10);
    v = fxt_now(&f, LNV_PROP_BOX_SHADOW);
    LNV_CHECK_EQ_INT(v.u.shadows.count, 8u);
    FXT_SHADOW(v, 0u, 30.0f, 4.0f, 0.0f, 100, LNV_UI_SHADOW_INSET);
    lnv_theme_release(th);
    fxt_close(&f);
}

static LnvResult fxt_to_shadows(FxUi *f, const LnvUiShadow *s, uint32_t count, LnvEasing easing, LnvAnim *out)
{
    LnvValue v = lnv_value_shadows(s, count);
    return lnv_node_animate_to(f->ui, f->panel, LNV_PROP_BOX_SHADOW, &v, 100000000LL, easing, out);
}

static LnvResult fxt_to_filters(FxUi *f, const LnvFilterOp *ops, uint32_t count, LnvEasing easing)
{
    LnvValue v = lnv_value_filters(ops, count);
    return lnv_node_animate_to(f->ui, f->panel, LNV_PROP_FILTER, &v, 100000000LL, easing, NULL);
}

static void test_animate_shadows(void)
{
    const LnvEasing linear = lnv_easing_preset(LNV_EASE_LINEAR);
    FxUi f;
    LnvUiShadow a[8], b[8];
    LnvAnim anim = {0u};
    LnvAnimValue av;
    LnvAnimDesc ad = lnv_anim_desc_default();
    LnvValue v;
    uint32_t i;
    LNV_REQUIRE(fxt_open(&f));
    fxt_step(&f, 16);
    a[0] = fxt_shadow(4.0f, 6.0f, 1.0f, 200u, 0u);
    b[0] = fxt_shadow(2.0f, 3.0f, 0.0f, 100u, LNV_UI_SHADOW_INSET);
    LNV_CHECK_OK(fxt_set_shadows(f.ui, f.panel, a, 1u));

    /* An outer one does not turn inside out: one goes, one comes. */
    LNV_CHECK_OK(fxt_to_shadows(&f, b, 1u, linear, &anim));
    fxt_step(&f, 0);
    fxt_step(&f, 50);
    v = fxt_now(&f, LNV_PROP_BOX_SHADOW);
    LNV_CHECK_EQ_INT(v.u.shadows.count, 2u);
    FXT_SHADOW(v, 0u, 4.0f, 6.0f, 1.0f, 100, 0u);
    FXT_SHADOW(v, 1u, 2.0f, 3.0f, 0.0f, 50, LNV_UI_SHADOW_INSET);
    LNV_CHECK_OK(lnv_anim_get_value(lnv_ui_anim_driver(f.ui), anim, &av));
    LNV_CHECK_EQ_INT(av.type, LNV_ANIM_VALUE_FLOAT);
    LNV_CHECK_NEAR(av.v.f32, 0.5f, 0.001f);
    fxt_step(&f, 60);
    v = fxt_now(&f, LNV_PROP_BOX_SHADOW);      /* as with every property: over, and the local value shows again */
    LNV_CHECK_EQ_INT(v.u.shadows.count, 1u);
    FXT_SHADOW(v, 0u, 4.0f, 6.0f, 1.0f, 200, 0u);
    lnv_anim_destroy(lnv_ui_anim_driver(f.ui), anim);

    /* Too many layers for that: the end applies from the first step on. */
    for (i = 0u; i < 8u; ++i) {
        a[i] = fxt_shadow((float)i, 2.0f, 0.0f, 90u, 0u);
        b[i] = fxt_shadow((float)i + 0.5f, 2.0f, 0.0f, 80u, LNV_UI_SHADOW_INSET);
    }
    LNV_CHECK_OK(fxt_set_shadows(f.ui, f.panel, a, 8u));
    LNV_CHECK_OK(fxt_to_shadows(&f, b, 8u, linear, NULL));
    fxt_step(&f, 0);
    fxt_step(&f, 50);
    v = fxt_now(&f, LNV_PROP_BOX_SHADOW);
    LNV_CHECK_EQ_INT(v.u.shadows.count, 8u);
    FXT_SHADOW(v, 7u, 7.5f, 2.0f, 0.0f, 80, LNV_UI_SHADOW_INSET);
    fxt_step(&f, 60);
    v = fxt_now(&f, LNV_PROP_BOX_SHADOW);
    FXT_SHADOW(v, 7u, 7.0f, 2.0f, 0.0f, 90, 0u);

    /* An easing that overshoots gives no negative blur and no number that is not one. */
    a[0] = fxt_shadow(0.0f, 10.0f, 3.0e38f, 255u, 0u);
    b[0] = fxt_shadow(10.0f, 1.0f, -3.0e38f, 128u, 0u);
    LNV_CHECK_OK(fxt_set_shadows(f.ui, f.panel, a, 1u));
    LNV_CHECK_OK(fxt_to_shadows(&f, b, 1u, lnv_easing_cubic_bezier(0.5f, -1.5f, 0.5f, 2.5f), NULL));
    fxt_step(&f, 0);
    {
        float lo = 0.0f, hi = 0.0f;
        for (i = 0u; i < 19u; ++i) {
            fxt_step(&f, 5);
            v = fxt_now(&f, LNV_PROP_BOX_SHADOW);
            LNV_REQUIRE(v.u.shadows.count == 1u);
            lo = fminf(lo, v.u.shadows.items[0].offset.y);
            hi = fmaxf(hi, v.u.shadows.items[0].offset.y);
        }
        LNV_CHECK(lo < -2.0f && hi > 12.0f);
    }

    /* An invisible layer without a partner is not worth a layer. */
    fxt_step(&f, 60);
    a[0] = fxt_shadow(4.0f, 6.0f, 1.0f, 200u, 0u);
    a[1] = fxt_shadow(9.0f, 6.0f, 1.0f, 0u, 0u);
    LNV_CHECK_OK(fxt_set_shadows(f.ui, f.panel, a, 2u));
    LNV_CHECK_OK(fxt_to_shadows(&f, a, 1u, linear, NULL));
    fxt_step(&f, 0);
    fxt_step(&f, 50);
    LNV_CHECK_EQ_INT(fxt_now(&f, LNV_PROP_BOX_SHADOW).u.shadows.count, 1u);
    fxt_step(&f, 60);

    /* Where there was nothing, the first step makes the node draw it, and the last one stops that. */
    LNV_CHECK_OK(lnv_node_clear(f.ui, f.panel, LNV_PROP_BOX_SHADOW));
    LNV_CHECK_EQ_INT(fxt_flags(&f, f.panel), 0u);
    LNV_CHECK_OK(fxt_to_shadows(&f, a, 1u, linear, NULL));
    fxt_step(&f, 0);
    fxt_step(&f, 50);
    LNV_CHECK_EQ_INT(fxt_flags(&f, f.panel), LNV_UI_HOT_FLAG_SHADOW);
    fxt_step(&f, 60);
    LNV_CHECK_EQ_INT(fxt_flags(&f, f.panel), 0u);

    /* The very end is the end, colour included. */
    {
        LnvUiFxAnim_ *fx = NULL;
        LnvUiStoredVal_ val;
        LnvValue from = lnv_value_shadows(a, 1u), to = lnv_value_shadows(b, 1u), got;
        a[0].color = lnv_color8(3u, 200u, 77u, 201u);
        b[0] = fxt_shadow(1.0f, 2.0f, 3.0f, 99u, 0u);
        b[0].color = lnv_color8(250u, 7u, 131u, 99u);
        LNV_CHECK_OK(lnv_uifx_anim_create_(f.ui, &from, &to, &fx, &val));
        lnv_uifx_anim_step_(fx, 1.0f, &val);
        lnv_uival_materialize_(f.ui, &val, &got);
        LNV_CHECK(lnv_uifx_equals_(&got, &to));
        lnv_uifx_anim_step_(fx, 0.0f, &val);
        LNV_CHECK(lnv_uifx_equals_(&got, &from));
        lnv_uifx_anim_free_(f.ui, fx);
        lnv_uival_free_(f.ui, &val);
    }

    /* Keyframes hold no lists; a bad end leaves everything as it is. */
    ad.from = lnv_anim_value_f32(0.0f);
    ad.to = lnv_anim_value_f32(1.0f);
    ad.duration_ns = 100000000LL;
    LNV_CHECK_EQ_INT(lnv_node_animate(f.ui, f.panel, LNV_PROP_BOX_SHADOW, &ad, NULL), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_node_animate(f.ui, f.panel, LNV_PROP_FILTER, &ad, NULL), LNV_ERR_INVALID_ARGUMENT);
    b[0].blur = -1.0f;
    LNV_CHECK_EQ_INT(fxt_to_shadows(&f, b, 1u, linear, NULL), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(fxt_to_shadows(&f, b, 9u, linear, NULL), LNV_ERR_LIMIT_EXCEEDED);

    /* One that nobody ever sees: replaced, and then gone with the UI. */
    LNV_CHECK_OK(fxt_to_shadows(&f, a, 1u, linear, NULL));
    LNV_CHECK_OK(fxt_to_shadows(&f, a, 2u, linear, NULL));
    fxt_close(&f);
}

/* RFC-0052: number by number between two of the same effect, from nothing with all of them 0, and no transition between two others. */
static void test_animate_custom_filters(void)
{
    const LnvEasing linear = lnv_easing_preset(LNV_EASE_LINEAR);
    static const LnvFilterEffect other = {(uint32_t)sizeof(LnvFilterEffect), NULL, 0u, 1u, NULL, NULL};
    LnvFilterOp a = lnv_effect_wave(0.0f, 10.0f, 20.0f, 0.0f), b = lnv_effect_wave(0.0f, 30.0f, 40.0f, 12.0f), c, d;
    LnvValue v, w;
    FxUi f;
    LNV_REQUIRE(fxt_open(&f));
    fxt_step(&f, 16);
    a.u.custom.blur = 1.0f;
    b.u.custom.blur = 3.0f;
    LNV_CHECK_OK(fxt_set_filters(f.ui, f.panel, LNV_PROP_FILTER, &a, 1u));
    LNV_CHECK_OK(fxt_to_filters(&f, &b, 1u, linear));
    fxt_step(&f, 0);
    fxt_step(&f, 50);
    v = fxt_now(&f, LNV_PROP_FILTER);
    LNV_REQUIRE(v.u.filters.count == 1u);
    LNV_CHECK(v.u.filters.items[0].u.custom.effect == b.u.custom.effect);
    LNV_CHECK_NEAR(v.u.filters.items[0].u.custom.outset, 20.0f, 0.001f);
    LNV_CHECK_NEAR(v.u.filters.items[0].u.custom.blur, 2.0f, 0.001f);
    LNV_CHECK_NEAR(v.u.filters.items[0].u.custom.params[0], 20.0f, 0.001f);
    LNV_CHECK_NEAR(v.u.filters.items[0].u.custom.params[1], 30.0f, 0.001f);
    LNV_CHECK_NEAR(v.u.filters.items[0].u.custom.params[2], 6.0f, 0.001f);   /* the phase is not cut to one turn */
    fxt_step(&f, 60);
    LNV_CHECK_OK(fxt_to_filters(&f, NULL, 0u, linear));
    fxt_step(&f, 0);
    fxt_step(&f, 50);
    v = fxt_now(&f, LNV_PROP_FILTER);
    LNV_REQUIRE(v.u.filters.count == 1u);
    LNV_CHECK_NEAR(v.u.filters.items[0].u.custom.outset, 10.0f, 0.001f);
    LNV_CHECK_NEAR(v.u.filters.items[0].u.custom.params[0], 5.0f, 0.001f);
    LNV_CHECK_NEAR(v.u.filters.items[0].u.custom.params[1], 10.0f, 0.001f);
    fxt_step(&f, 60);

    /* Another effect or another texture is another thing: at once. */
    c = b;
    c.u.custom.effect = lnv_effect_glitch(0.5f, 1u).u.custom.effect;
    d = b;
    d.u.custom.blur = 0.0f;
    d.u.custom.texture.id = 5u;                   /* there is no device here to check it with */
    LNV_CHECK_OK(fxt_set_filters(f.ui, f.panel, LNV_PROP_FILTER, &b, 1u));
    LNV_CHECK_OK(fxt_to_filters(&f, &c, 1u, linear));
    fxt_step(&f, 0);
    fxt_step(&f, 50);
    v = fxt_now(&f, LNV_PROP_FILTER);
    LNV_REQUIRE(v.u.filters.count == 1u);
    LNV_CHECK(memcmp(v.u.filters.items[0].u.custom.params, c.u.custom.params, sizeof(c.u.custom.params)) == 0);
    LNV_CHECK(v.u.filters.items[0].u.custom.effect == c.u.custom.effect);
    fxt_step(&f, 60);
    LNV_CHECK_OK(fxt_to_filters(&f, &d, 1u, linear));
    fxt_step(&f, 0);
    fxt_step(&f, 50);
    v = fxt_now(&f, LNV_PROP_FILTER);
    LNV_REQUIRE(v.u.filters.count == 1u);
    LNV_CHECK_EQ_U64(v.u.filters.items[0].u.custom.texture.id, 5u);
    LNV_CHECK(v.u.filters.items[0].u.custom.blur == 0.0f);

    /* All that can be set counts when two are compared. */
    v = lnv_value_filters(&a, 1u);
    w = lnv_value_filters(&c, 1u);
    c = a;
    LNV_CHECK(lnv_uifx_equals_(&v, &w));
    c.u.custom.params[15] = 1.0f;
    LNV_CHECK(!lnv_uifx_equals_(&v, &w));
    c = a;
    c.u.custom.flags = LNV_FILTER_CUSTOM_WHOLE;
    LNV_CHECK(!lnv_uifx_equals_(&v, &w));
    c = a;
    c.u.custom.effect = &other;
    LNV_CHECK(!lnv_uifx_equals_(&v, &w));

    /* Without a device what can be checked is checked. */
    LNV_CHECK_EQ_INT(fxt_set_filters(f.ui, f.panel, LNV_PROP_FILTER, &c, 1u), LNV_ERR_INVALID_ARGUMENT);   /* no shaders */
    a.u.custom.outset = 300.0f;
    LNV_CHECK_EQ_INT(fxt_set_filters(f.ui, f.panel, LNV_PROP_FILTER, &a, 1u), LNV_ERR_INVALID_ARGUMENT);
    fxt_close(&f);
}

/* As an application sees it that uses the library as a DLL: another address, the same answer. */
static const void *fxt_far_lut(void) { return lnv_filter_color_lut_code(); }
static const void *fxt_far_outline(void) { return lnv_filter_outline_code(); }
static const void *fxt_far_bloom(void) { return lnv_filter_bloom_code(); }

static void test_filter_code(void)
{
    const LnvGpuTexture lut = {5u};
    LnvFilterOp a[3], b[3];
    LnvValue v, w;
    FxUi f;
    LNV_REQUIRE(fxt_open(&f));
    a[0] = lnv_filter_color_lut(lut, LNV_FILTER_LUT_CURVES);
    a[1] = lnv_filter_outline(2.0f, lnv_color8(1u, 2u, 3u, 255u));
    a[2] = lnv_filter_bloom(4.0f, 1.0f);
    memcpy(b, a, sizeof(b));
    b[0].u.lut.code = fxt_far_lut;
    b[1].u.outline.code = fxt_far_outline;
    b[2].u.bloom.code = fxt_far_bloom;
    v = lnv_value_filters(a, 3u);
    w = lnv_value_filters(b, 3u);
    LNV_CHECK(lnv_uifx_equals_(&v, &w));   /* no transition between two that look the same */
    LNV_CHECK_OK(fxt_set_filters(f.ui, f.panel, LNV_PROP_FILTER, b, 3u));
    b[1].u.outline.flags = LNV_FILTER_OUTLINE_ONLY;   /* the last thing in front of it still counts */
    LNV_CHECK(!lnv_uifx_equals_(&v, &w));
    b[1] = a[1];
    b[2].u.bloom.flags = LNV_FILTER_BLOOM_ONLY;
    LNV_CHECK(!lnv_uifx_equals_(&v, &w));
    b[2] = a[2];
    b[0].u.lut.amount = 0.5f;
    LNV_CHECK(!lnv_uifx_equals_(&v, &w));
    fxt_close(&f);
}

static void test_animate_filters(void)
{
    const LnvEasing linear = lnv_easing_preset(LNV_EASE_LINEAR);
    FxUi f;
    LnvFilterOp a[10], b[10];
    LnvGpuTexture lut;
    LnvValue v;
    const LnvFilterOp *o;
    uint32_t i, k;
    LNV_REQUIRE(fxt_open(&f));
    fxt_step(&f, 16);
    LNV_CHECK_EQ_INT(fxt_all_filters(a), 9u);
    lut.id = 5u;                                  /* there is no device here to check it with */
    a[9] = lnv_filter_color_lut(lut, LNV_FILTER_LUT_CURVES);
    a[9].u.lut.amount = 0.8f;
    a[6].u.fade.from_opacity = 0.0f;
    a[6].u.fade.to_opacity = 0.5f;

    /* To nothing: every step on its way to what it is without effect. */
    LNV_CHECK_OK(fxt_set_filters(f.ui, f.panel, LNV_PROP_FILTER, a, 10u));
    LNV_CHECK_OK(fxt_to_filters(&f, NULL, 0u, linear));
    fxt_step(&f, 0);
    fxt_step(&f, 50);
    v = fxt_now(&f, LNV_PROP_FILTER);
    LNV_REQUIRE(v.u.filters.count == 10u);
    o = v.u.filters.items;
    LNV_CHECK_NEAR(o[0].u.blur.sigma_x, 1.5f, 0.001f);
    LNV_CHECK_NEAR(o[0].u.blur.sigma_y, 1.5f, 0.001f);
    LNV_CHECK_EQ_INT(o[1].u.shadow.color.a, 2);
    LNV_CHECK_NEAR(o[1].u.shadow.sigma, 4.0f, 0.001f);
    LNV_CHECK_NEAR(o[1].u.shadow.offset.y, 2.0f, 0.001f);
    LNV_CHECK_EQ_INT(o[2].u.shadow.color.a, 3);
    LNV_CHECK_NEAR(o[3].u.matrix.m[0], 0.5f * (a[3].u.matrix.m[0] + 1.0f), 0.001f);
    LNV_CHECK_NEAR(o[3].u.matrix.m[1], 0.5f * a[3].u.matrix.m[1], 0.001f);
    LNV_CHECK_NEAR(o[3].u.matrix.m[18], 1.0f, 0.001f);
    LNV_CHECK_NEAR(o[3].u.matrix.m[19], 0.0f, 0.001f);
    LNV_CHECK_NEAR(o[4].u.morphology.radius_x, 0.75f, 0.001f);
    LNV_CHECK_NEAR(o[4].u.morphology.radius_y, 1.25f, 0.001f);
    LNV_CHECK_EQ_INT(o[5].u.outline.color.a, 128);
    LNV_CHECK_NEAR(o[5].u.outline.outer, 2.0f, 0.001f);
    LNV_CHECK_NEAR(o[6].u.fade.from_opacity, 0.5f, 0.001f);
    LNV_CHECK_NEAR(o[6].u.fade.to_opacity, 0.75f, 0.001f);
    LNV_CHECK_NEAR(o[7].u.noise.amount, 0.25f, 0.001f);
    LNV_CHECK_NEAR(o[8].u.bloom.intensity, 0.75f, 0.001f);       /* the light goes out, it does not shrink */
    LNV_CHECK_NEAR(o[8].u.bloom.radius, 12.0f, 0.001f);
    LNV_CHECK_EQ_U64(o[9].u.lut.texture.id, 5u);
    LNV_CHECK_NEAR(o[9].u.lut.amount, 0.4f, 0.001f);
    fxt_step(&f, 60);

    /* The same kinds: number by number; what cannot be halved is that of the end. */
    memcpy(b, a, sizeof(b));
    b[0].u.blur.sigma_x = 7.0f;
    b[0].u.blur.tile_mode = LNV_FILTER_TILE_CLAMP;
    b[1].u.shadow.offset = lnv_vec2(3.0f, 6.0f);
    b[1].u.shadow.sigma = 8.0f;
    b[1].u.shadow.spread = 2.0f;
    b[1].u.shadow.intensity = 3.0f;
    b[1].u.shadow.flags = LNV_FILTER_SHADOW_ONLY;
    b[5].u.outline.outer = 0.0f;
    b[5].u.outline.inner = 4.0f;
    b[6].u.fade.to = lnv_vec2(8.0f, 20.0f);
    b[6].u.fade.from = lnv_vec2(2.0f, 4.0f);
    b[7].u.noise.size = 3.0f;
    b[7].u.noise.seed = 9u;
    b[8] = lnv_filter_bloom(20.0f, 3.5f);
    b[8].u.bloom.threshold = 0.6f;
    b[8].u.bloom.soft_knee = 1.0f;
    b[8].u.bloom.tint = lnv_color8(255u, 255u, 255u, 101u);
    b[8].u.bloom.flags = LNV_FILTER_BLOOM_ONLY;
    b[9].u.lut.texture.id = 6u;
    LNV_CHECK_OK(fxt_to_filters(&f, b, 10u, linear));
    fxt_step(&f, 0);
    fxt_step(&f, 50);
    v = fxt_now(&f, LNV_PROP_FILTER);
    LNV_REQUIRE(v.u.filters.count == 10u);
    o = v.u.filters.items;
    LNV_CHECK_NEAR(o[0].u.blur.sigma_x, 5.0f, 0.001f);
    LNV_CHECK_NEAR(o[0].u.blur.sigma_y, 3.0f, 0.001f);
    LNV_CHECK_EQ_INT(o[0].u.blur.tile_mode, LNV_FILTER_TILE_CLAMP);
    LNV_CHECK_NEAR(o[1].u.shadow.offset.x, 2.0f, 0.001f);
    LNV_CHECK_NEAR(o[1].u.shadow.offset.y, 4.0f, 0.001f);
    LNV_CHECK_NEAR(o[1].u.shadow.sigma, 6.0f, 0.001f);
    LNV_CHECK_NEAR(o[1].u.shadow.spread, 1.0f, 0.001f);
    LNV_CHECK_NEAR(o[1].u.shadow.intensity, 2.0f, 0.001f);
    LNV_CHECK_EQ_INT(o[1].u.shadow.flags, LNV_FILTER_SHADOW_ONLY);
    LNV_CHECK_NEAR(o[5].u.outline.outer, 1.0f, 0.001f);
    LNV_CHECK_NEAR(o[5].u.outline.inner, 2.0f, 0.001f);
    LNV_CHECK_NEAR(o[6].u.fade.from.x, 1.0f, 0.001f);
    LNV_CHECK_NEAR(o[6].u.fade.from.y, 2.0f, 0.001f);
    LNV_CHECK_NEAR(o[6].u.fade.to.x, 4.0f, 0.001f);
    LNV_CHECK_NEAR(o[6].u.fade.to.y, 15.0f, 0.001f);
    LNV_CHECK_NEAR(o[7].u.noise.size, 2.0f, 0.001f);
    LNV_CHECK_EQ_INT(o[7].u.noise.seed, 9u);
    LNV_CHECK_NEAR(o[8].u.bloom.radius, 16.0f, 0.001f);
    LNV_CHECK_NEAR(o[8].u.bloom.intensity, 2.5f, 0.001f);
    LNV_CHECK_NEAR(o[8].u.bloom.threshold, 0.3f, 0.001f);
    LNV_CHECK_NEAR(o[8].u.bloom.soft_knee, 0.75f, 0.001f);
    LNV_CHECK_EQ_INT(o[8].u.bloom.tint.a, 178);
    LNV_CHECK_EQ_INT(o[8].u.bloom.flags, LNV_FILTER_BLOOM_ONLY);
    LNV_CHECK_EQ_U64(o[9].u.lut.texture.id, 6u);
    fxt_step(&f, 60);

    /* Different ones: at once. */
    LNV_CHECK_OK(fxt_set_filters(f.ui, f.panel, LNV_PROP_FILTER, a, 2u));
    for (k = 0u; k < 2u; ++k) {
        LNV_CHECK_OK(fxt_to_filters(&f, &a[1], k == 0u ? 2u : 1u, linear));
        fxt_step(&f, 0);
        fxt_step(&f, 50);
        v = fxt_now(&f, LNV_PROP_FILTER);
        LNV_CHECK_EQ_INT(v.u.filters.count, k == 0u ? 2u : 1u);
        LNV_CHECK_EQ_INT(v.u.filters.items[0].kind, LNV_FILTER_DROP_SHADOW);
        LNV_CHECK_EQ_INT(v.u.filters.items[0].u.shadow.color.a, 4);
        fxt_step(&f, 60);
    }

    /* Sizes stay sizes when the easing overshoots, and a shape does not grow one way and shrink the other. */
    memcpy(b, a, sizeof(b));
    b[0].u.blur.sigma_x = 0.0f;
    b[1].u.shadow.sigma = b[1].u.shadow.intensity = 0.0f;
    a[4].u.morphology.radius_x = 2.0f;
    a[4].u.morphology.radius_y = 0.0f;
    b[4].u.morphology.radius_x = 0.0f;
    b[4].u.morphology.radius_y = -3.0f;
    b[5].u.outline.outer = 0.0f;
    b[7].u.noise.size = 0.0f;
    b[8].u.bloom.radius = b[8].u.bloom.intensity = 0.0f;
    b[3].u.matrix.m[2] = 3.0e38f;
    a[3].u.matrix.m[2] = -3.0e38f;
    LNV_CHECK_OK(fxt_set_filters(f.ui, f.panel, LNV_PROP_FILTER, a, 10u));
    LNV_CHECK_OK(fxt_to_filters(&f, b, 10u, lnv_easing_cubic_bezier(0.5f, -1.5f, 0.5f, 2.5f)));
    fxt_step(&f, 0);
    for (i = 0u; i < 19u; ++i) {
        fxt_step(&f, 5);
        LNV_CHECK_EQ_INT(fxt_now(&f, LNV_PROP_FILTER).u.filters.count, 10u);
    }
    fxt_close(&f);
}

/* Out of memory at every single allocation: nothing half done, nothing lost, and the end still applies. */
static void test_animate_oom(void)
{
    const LnvEasing linear = lnv_easing_preset(LNV_EASE_LINEAR);
    int mode;
    int64_t k;
    for (mode = 0; mode < 2; ++mode) {
        bool done = false;
        for (k = 0; k < 60 && !done; ++k) {
            FxUi f;
            LnvTheme *th = NULL;
            LnvUiShadow a = fxt_shadow(1.0f, 2.0f, 0.0f, 50u, 0u), b = fxt_shadow(3.0f, 4.0f, 0.0f, 90u, 0u);
            LnvResult r;
            LNV_REQUIRE(fxt_open(&f));
            LNV_CHECK_OK(fxt_theme(f.ctx, NULL, 2u, 100000000LL, &th));
            LNV_CHECK_OK(lnv_ui_set_theme(f.ui, th));
            LNV_CHECK_OK(lnv_node_add_class(f.ui, f.panel, "card"));
            fxt_step(&f, 16);
            LNV_CHECK_OK(lnv_node_set_state(f.ui, f.panel, LNV_STATE_CHECKED, true));
            fxt_step(&f, 16);                     /* one is running already */
            fxt_step(&f, 50);
            LNV_CHECK_NEAR(fxt_y(&f, f.panel), 15.0f, 0.01f);
            if (mode == 0) {
                LNV_CHECK_OK(fxt_set_shadows(f.ui, f.panel, &a, 1u));
                lnv_tracking_allocator_fail_after(&f.tracker, k);
                r = fxt_to_shadows(&f, &b, 1u, linear, NULL);
                lnv_tracking_allocator_fail_after(&f.tracker, -1);
                fxt_step(&f, 0);
                fxt_step(&f, 50);
                LNV_CHECK_NEAR(fxt_y(&f, f.panel), r == LNV_OK ? 9.0f : 1.0f, 0.01f);   /* half way from 15 to 3 */
            } else {
                LNV_CHECK_OK(lnv_node_set_state(f.ui, f.panel, LNV_STATE_CHECKED, false));
                lnv_tracking_allocator_fail_after(&f.tracker, k);
                r = lnv_ui_update(f.ui);
                lnv_tracking_allocator_fail_after(&f.tracker, -1);
                fxt_step(&f, 0);
                fxt_step(&f, 110);
                LNV_CHECK_NEAR(fxt_y(&f, f.panel), 10.0f, 0.01f);
            }
            if (r == LNV_OK) done = k > 0;
            else LNV_CHECK_EQ_INT(r, LNV_ERR_OUT_OF_MEMORY);
            {
                LnvAllocStats st;
                lnv_tracking_allocator_stats(&f.tracker, &st);
                if (mode == 1 && done && st.failed_count > 0u) done = false;    /* it went on without the animation */
            }
            lnv_theme_release(th);
            fxt_close(&f);
        }
        LNV_CHECK(done);
    }
}

/* ==== The built-in themes ===================================================================== */

typedef struct FxFloats {
    LnvNode menu, tooltip, dialog, palette, combo, popup;
} FxFloats;

static bool fxt_floats(FxUi *f, FxFloats *w)
{
    static const char *const items[] = {"one", "two"};
    const LnvNode root = lnv_ui_root(f->ui);
    memset(w, 0, sizeof(*w));
    LNV_CHECK_OK(lnv_ui_register_builtin_widgets(f->ui, LNV_WIDGETS_PRO));
    if (lnv_node_create(f->ui, LNV_WIDGET_MENU, &w->menu) != LNV_OK || lnv_node_create(f->ui, LNV_WIDGET_TOOLTIP, &w->tooltip) != LNV_OK ||
        lnv_node_create(f->ui, LNV_WIDGET_DIALOG, &w->dialog) != LNV_OK ||
        lnv_node_create(f->ui, LNV_WIDGET_COMMAND_PALETTE, &w->palette) != LNV_OK ||
        lnv_node_create(f->ui, LNV_WIDGET_COMBO_BOX, &w->combo) != LNV_OK) {
        lnv_test_failf(__FILE__, __LINE__, "%s", lnv_context_last_error(f->ctx));
        return false;
    }
    LNV_CHECK_OK(lnv_node_append(f->ui, root, w->menu));
    LNV_CHECK_OK(lnv_node_append(f->ui, root, w->tooltip));
    LNV_CHECK_OK(lnv_node_append(f->ui, root, w->dialog));
    LNV_CHECK_OK(lnv_node_append(f->ui, root, w->palette));
    LNV_CHECK_OK(lnv_node_append(f->ui, root, w->combo));
    LNV_CHECK_OK(lnv_combo_box_set_items(f->ui, w->combo, items, 2u));
    return true;
}

/* The drop-down list takes its look from the theme when it opens. */
static void fxt_reopen(FxUi *f, FxFloats *w)
{
    LNV_CHECK_OK(lnv_combo_box_set_open(f->ui, w->combo, false));
    fxt_step(f, 16);
    LNV_CHECK_OK(lnv_combo_box_set_open(f->ui, w->combo, true));
    fxt_step(f, 16);
    LNV_REQUIRE(f->ui->popups.count == 1u);
    w->popup = LNV_VEC_AT(&f->ui->popups, LnvUiPopupEntry_, 0u)->content;
}

static void fxt_same_shadow(FxUi *f, LnvNode n, const LnvTheme *th, const char *token)
{
    LnvValue v, want;
    LNV_CHECK_OK(lnv_node_get(f->ui, n, LNV_PROP_BOX_SHADOW, &v));
    LNV_CHECK_OK(lnv_theme_token(th, token, &want));
    LNV_CHECK_EQ_INT(v.u.shadows.count, 2u);
    LNV_CHECK(lnv_uifx_equals_(&v, &want));
}

static void test_builtin_themes(void)
{
    static const LnvBuiltinTheme ids[] = {LNV_BUILTIN_THEME_DARK, LNV_BUILTIN_THEME_LIGHT, LNV_BUILTIN_THEME_HIGH_CONTRAST};
    FxUi f;
    FxFloats w;
    uint32_t t, i;
    LNV_REQUIRE(fxt_open(&f));
    LNV_REQUIRE(fxt_floats(&f, &w));
    for (t = 0u; t < 3u; ++t) {
        const bool hc = ids[t] == LNV_BUILTIN_THEME_HIGH_CONTRAST;
        const uint32_t shadow = hc ? 0u : LNV_UI_HOT_FLAG_SHADOW;
        LnvTheme *th = NULL, *own = NULL;
        LnvThemeDesc td = lnv_theme_desc_default();
        LnvThemeToken tok[2];
        LnvFilterOp blur = lnv_filter_blur(12.0f);
        LnvValue v;
        float y = 0.0f, size = 0.0f;
        uint32_t alpha = 0u;
        LNV_REQUIRE(lnv_theme_create_builtin(f.ctx, ids[t], NULL, &th) == LNV_OK);
        for (i = 1u; i <= 5u; ++i) {
            char name[16];
            (void)snprintf(name, sizeof(name), "shadow.%u", (unsigned)i);
            LNV_REQUIRE(lnv_theme_token(th, name, &v) == LNV_OK && v.type == LNV_VALUE_SHADOWS);
            LNV_REQUIRE(v.u.shadows.count == (hc ? 0u : 2u));
            if (hc) continue;
            /* The key light: lower, softer and darker from step to step; the other one stays close to the box. */
            LNV_CHECK(v.u.shadows.items[0].offset.y > y && v.u.shadows.items[0].blur > size && v.u.shadows.items[0].color.a > alpha);
            y = v.u.shadows.items[0].offset.y;
            size = v.u.shadows.items[0].blur;
            alpha = v.u.shadows.items[0].color.a;
            LNV_CHECK(v.u.shadows.items[1].offset.y == 0.0f && v.u.shadows.items[1].blur <= size);
        }
        LNV_CHECK_OK(lnv_theme_token(th, "material.popup", &v));
        LNV_CHECK(v.type == LNV_VALUE_FILTERS && v.u.filters.count == 0u);
        LNV_CHECK_OK(lnv_theme_token(th, "material.dialog", &v));
        LNV_CHECK(v.type == LNV_VALUE_FILTERS && v.u.filters.count == 0u);
        LNV_CHECK_OK(lnv_theme_token(th, "material.acrylic", &v));
        LNV_CHECK(v.type == LNV_VALUE_FILTERS && v.u.filters.count == (hc ? 0u : 3u));
        if (!hc) {
            LNV_CHECK(v.u.filters.items[0].kind == LNV_FILTER_GAUSSIAN_BLUR && v.u.filters.items[0].u.blur.sigma_x == 20.0f);
            LNV_CHECK(v.u.filters.items[2].kind == LNV_FILTER_NOISE && v.u.filters.items[2].u.noise.amount == 0.02f);
        }

        LNV_CHECK_OK(lnv_ui_set_theme(f.ui, th));
        fxt_reopen(&f, &w);
        LNV_CHECK_EQ_INT(fxt_flags(&f, w.menu), shadow);
        LNV_CHECK_EQ_INT(fxt_flags(&f, w.tooltip), shadow);
        LNV_CHECK_EQ_INT(fxt_flags(&f, w.dialog), shadow);
        LNV_CHECK_EQ_INT(fxt_flags(&f, w.palette), shadow);
        LNV_CHECK_EQ_INT(fxt_flags(&f, w.popup), shadow);
        LNV_CHECK_EQ_INT(fxt_flags(&f, f.panel), 0u);            /* cards stay flat unless they ask for more */
        if (!hc) {
            fxt_same_shadow(&f, w.menu, th, "shadow.3");
            fxt_same_shadow(&f, w.tooltip, th, "shadow.3");
            fxt_same_shadow(&f, w.popup, th, "shadow.3");
            fxt_same_shadow(&f, w.palette, th, "shadow.4");
            fxt_same_shadow(&f, w.dialog, th, "shadow.5");
        }

        /* Two tokens turn everything that pops up into glass, but not the dialogs. */
        memset(tok, 0, sizeof(tok));
        tok[0].name = "material.popup";
        tok[0].value = lnv_value_filters(&blur, 1u);
        tok[1].name = "color.surface.menu";
        tok[1].value = lnv_value_color(lnv_color8(10u, 20u, 30u, 128u));
        td.base = th;
        td.tokens = tok;
        td.token_count = 2u;
        LNV_REQUIRE(lnv_theme_create(f.ctx, &td, &own) == LNV_OK);
        LNV_CHECK_OK(lnv_ui_set_theme(f.ui, own));
        fxt_reopen(&f, &w);
        LNV_CHECK_EQ_INT(fxt_flags(&f, w.menu), shadow | LNV_UI_HOT_FLAG_BACKDROP);
        LNV_CHECK_EQ_INT(fxt_flags(&f, w.tooltip), shadow | LNV_UI_HOT_FLAG_BACKDROP);
        LNV_CHECK_EQ_INT(fxt_flags(&f, w.palette), shadow | LNV_UI_HOT_FLAG_BACKDROP);
        LNV_CHECK_EQ_INT(fxt_flags(&f, w.popup), shadow | LNV_UI_HOT_FLAG_BACKDROP);
        LNV_CHECK_EQ_INT(fxt_flags(&f, w.dialog), shadow);
        for (i = 0u; i < 3u; ++i) {
            const LnvNode n = i == 0u ? w.menu : i == 1u ? w.tooltip : w.popup;
            LNV_CHECK_OK(lnv_node_get(f.ui, n, LNV_PROP_BACKGROUND, &v));
            LNV_CHECK_EQ_INT(v.type == LNV_VALUE_BRUSH ? v.u.brush.color.a : v.u.color.a, 128u);
        }
        lnv_theme_release(own);
        lnv_theme_release(th);
    }
    LNV_CHECK_OK(lnv_combo_box_set_open(f.ui, w.combo, false));
    fxt_step(&f, 16);
    fxt_close(&f);
}

/* ==== Drawing ================================================================================= */

#define FXD_W 128u
#define FXD_H 96u

typedef struct FxDraw {
    LnvTrackingAllocator tracker;
    LnvContext *ctx;
    LnvLogSink sink;
    int warnings;
    int infos;
    int clip_warnings;
    char last[256];
    LnvGpuDevice *dev;
    LnvRender2D *r2d;
    LnvGpuTexture tex;
    LnvGpuBuffer rb;
    LnvTextEngine *te;              /* only with fxd_open_text */
    LnvFontCollection *fc;
    void *ttf;
    LnvUi *ui;
    LnvNode page;                   /* Absolute, the whole window */
    int64_t now;
    float scale;
    LnvRender2DStats st;
    LnvResult draw_result, draw_expected;
    int knob_errors;                /* messages with the name of a class of test_draw_errors */
    void (*before)(LnvCanvas *c);   /* what the application draws around the UI */
    uint32_t before_pops;
    unsigned char px[FXD_W * FXD_H * 4u];
} FxDraw;

static void fxd_log(void *user, const LnvLogRecord *rec)
{
    FxDraw *f = (FxDraw *)user;
    if (rec->message != NULL && rec->level == LNV_LOG_WARN && strstr(rec->message, "clip") != NULL) f->clip_warnings++;
    if (rec->message != NULL && rec->level == LNV_LOG_ERROR && strstr(rec->message, "Knob: ") != NULL) f->knob_errors++;
    if (rec->message == NULL || strncmp(rec->message, "LNV_ERR_", 8) == 0 || strstr(rec->message, "ilter") == NULL) return;   /* also backdropFilter */
    if (rec->level == LNV_LOG_WARN) f->warnings++;
    if (rec->level == LNV_LOG_INFO) f->infos++;
    snprintf(f->last, sizeof(f->last), "%s", rec->message);
}

static void fxd_close(FxDraw *f)
{
    if (f->ui != NULL) lnv_ui_destroy(f->ui);
    if (f->fc != NULL) lnv_font_collection_release(f->fc);
    if (f->te != NULL) lnv_text_engine_destroy(f->te);
    free(f->ttf);
    if (f->dev != NULL) {
        (void)lnv_gpu_wait_idle(f->dev);
        if (f->rb.id != 0u) lnv_gpu_buffer_destroy(f->dev, f->rb);
        if (f->tex.id != 0u) lnv_gpu_texture_destroy(f->dev, f->tex);
        if (f->r2d != NULL) lnv_render2d_destroy(f->r2d);
        lnv_gpu_device_destroy(f->dev);
    }
    if (f->ctx != NULL) {
        LNV_CHECK_EQ_U64(lnv_context_live_objects(f->ctx), 0u);
        lnv_context_destroy(f->ctx);
    }
    lnv_tracking_allocator_destroy(&f->tracker);
}

/* false: no device here, the test is skipped. */
static void fxd_text(FxDraw *f, LnvUiDesc *ud)
{
    LnvFontSource src;
    LnvFontCollectionDesc fcd;
    memset(&src, 0, sizeof(src));
    memset(&fcd, 0, sizeof(fcd));
    LNV_CHECK_OK(lnv_text_engine_create(f->ctx, NULL, &f->te));
    f->ttf = lnv_build_synth_multiscript_ttf("LnvTestSans", &src.data_size);
    src.data = (const uint8_t *)f->ttf;
    fcd.size = (uint32_t)sizeof(fcd);
    fcd.sources = &src;
    fcd.source_count = 1u;
    fcd.flags = LNV_FONT_COLLECTION_NO_SYSTEM;
    LNV_CHECK_OK(lnv_font_collection_create(f->te, &fcd, &f->fc));
    ud->text = f->te;
    ud->fonts = f->fc;
}

static bool fxd_open_with(FxDraw *f, bool text)
{
    LnvContextDesc cd = lnv_context_desc_default();
    LnvGpuDeviceDesc gd = lnv_gpu_device_desc_default();
    LnvGpuTextureDesc td = lnv_gpu_texture_desc_default();
    LnvGpuBufferDesc bd;
    LnvUiDesc ud = lnv_ui_desc_default();
    LnvValue v;
    memset(f, 0, sizeof(*f));
    f->scale = 1.0f;
    lnv_tracking_allocator_init(&f->tracker, lnv_default_allocator());
    f->sink = lnv_log_sink_init();
    f->sink.write = fxd_log;
    f->sink.user = f;
    f->sink.min_level = LNV_LOG_INFO;
    cd.allocator = &f->tracker.iface;
    cd.log = &f->sink;
    if (lnv_context_create(&cd, &f->ctx) != LNV_OK) {
        lnv_test_failf(__FILE__, __LINE__, "context");
        return false;
    }
    gd.backend = LNV_GPU_BACKEND_AUTO;
    gd.flags = LNV_GPU_DEVICE_SOFTWARE;
    if (lnv_gpu_device_create(f->ctx, &gd, &f->dev) != LNV_OK) {
        printf("  SKIP: no software GPU device\n");
        f->dev = NULL;
        fxd_close(f);
        return false;
    }
    td.width = FXD_W;
    td.height = FXD_H;
    td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_COPY_SRC;
    memset(&bd, 0, sizeof(bd));
    bd.size = (uint32_t)sizeof(bd);
    bd.byte_size = (uint64_t)FXD_W * 4u * FXD_H;
    bd.usage = LNV_GPU_BUFFER_COPY_DST;
    bd.memory = LNV_GPU_MEMORY_READBACK;
    LNV_CHECK_OK(lnv_render2d_create(f->dev, NULL, &f->r2d));
    LNV_CHECK_OK(lnv_gpu_texture_create(f->dev, &td, NULL, &f->tex));
    LNV_CHECK_OK(lnv_gpu_buffer_create(f->dev, &bd, NULL, &f->rb));
    ud.render2d = f->r2d;
    if (text) fxd_text(f, &ud);
    LNV_CHECK_OK(lnv_ui_create(f->ctx, &ud, &f->ui));
    LNV_CHECK_OK(lnv_ui_register_builtin_widgets(f->ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED | LNV_WIDGETS_PRO));
    v = lnv_value_brush(lnv_paint_solid(lnv_color8(0u, 0u, 0u, 255u)));
    LNV_CHECK_OK(lnv_node_set(f->ui, lnv_ui_root(f->ui), LNV_PROP_BACKGROUND, &v));
    LNV_CHECK_OK(lnv_node_create(f->ui, LNV_WIDGET_ABSOLUTE, &f->page));
    LNV_CHECK_OK(lnv_node_append(f->ui, lnv_ui_root(f->ui), f->page));
    return true;
}

static bool fxd_open(FxDraw *f)
{
    return fxd_open_with(f, false);
}

/* A panel at (x, y) in `parent`, an Absolute. */
static LnvNode fxd_box(FxDraw *f, LnvNode parent, float x, float y, float w, float h, LnvColor8 bg)
{
    LnvNode n = {0u};
    LnvValue v = lnv_value_brush(lnv_paint_solid(bg));
    LNV_CHECK_OK(lnv_node_create(f->ui, LNV_WIDGET_ABSOLUTE, &n));
    LNV_CHECK_OK(lnv_node_append(f->ui, parent, n));
    LNV_CHECK_OK(lnv_node_set_length(f->ui, n, LNV_PROP_ABSOLUTE_LEFT, lnv_length_dp(x)));
    LNV_CHECK_OK(lnv_node_set_length(f->ui, n, LNV_PROP_ABSOLUTE_TOP, lnv_length_dp(y)));
    LNV_CHECK_OK(lnv_node_set_length(f->ui, n, LNV_PROP_WIDTH, lnv_length_dp(w)));
    LNV_CHECK_OK(lnv_node_set_length(f->ui, n, LNV_PROP_HEIGHT, lnv_length_dp(h)));
    LNV_CHECK_OK(lnv_node_set(f->ui, n, LNV_PROP_BACKGROUND, &v));
    return n;
}

/* One frame on black; the pixels are in f->px. */
static void fxd_frame(FxDraw *f)
{
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    LnvRender2DTarget rt;
    LnvCanvas *c = NULL;
    LnvGpuCommandBuffer *cmd = NULL;
    LnvGpuTextureRegion reg;
    uint32_t i;
    f->now += 16000000LL;
    fi.width = (float)FXD_W / f->scale;
    fi.height = (float)FXD_H / f->scale;
    fi.content_scale = f->scale;
    fi.time_ns = f->now;
    LNV_CHECK_OK(lnv_ui_begin_frame(f->ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(f->ui));
    memset(&rt, 0, sizeof(rt));
    rt.size = (uint32_t)sizeof(rt);
    rt.texture = f->tex;
    rt.content_scale = f->scale;
    rt.load = LNV_GPU_LOAD_CLEAR;
    rt.clear_color = lnv_color8(0u, 0u, 0u, 255u);
    LNV_CHECK_OK(lnv_gpu_begin_frame(f->dev, NULL));
    LNV_CHECK_OK(lnv_render2d_begin(f->r2d, &rt, &c));
    if (f->before != NULL) f->before(c);
    f->draw_result = lnv_ui_draw(f->ui, c);
    LNV_CHECK_EQ_INT(f->draw_result, f->draw_expected);
    if (f->draw_result != f->draw_expected) printf("    %s\n", lnv_context_last_error(f->ctx));
    for (i = 0u; i < f->before_pops; ++i) lnv_canvas_pop(c);
    LNV_CHECK_OK(lnv_render2d_end(f->r2d, c, NULL));
    f->st = lnv_render2d_stats_init();
    lnv_render2d_stats(f->r2d, &f->st);
    LNV_CHECK_OK(lnv_gpu_acquire_command_buffer(f->dev, &cmd));
    memset(&reg, 0, sizeof(reg));
    reg.width = FXD_W;
    reg.height = FXD_H;
    lnv_gpu_cmd_copy_texture_to_buffer(cmd, f->tex, &reg, f->rb, 0u, FXD_W * 4u);
    LNV_CHECK_OK(lnv_gpu_submit(f->dev, cmd));
    LNV_CHECK_OK(lnv_gpu_end_frame(f->dev));
    LNV_CHECK_OK(lnv_gpu_wait_idle(f->dev));
    LNV_CHECK_OK(lnv_gpu_buffer_read(f->dev, f->rb, 0u, f->px, sizeof(f->px)));
}

#define FXD_PX(f, x, y, cr, cg, cb, tol)                                                                        \
    do {                                                                                                        \
        const unsigned char *q_ = &(f)->px[((uint32_t)(y) * FXD_W + (uint32_t)(x)) * 4u];                       \
        int d0_ = (int)q_[0] - (cr), d1_ = (int)q_[1] - (cg), d2_ = (int)q_[2] - (cb);                          \
        if (d0_ > (tol) || -d0_ > (tol) || d1_ > (tol) || -d1_ > (tol) || d2_ > (tol) || -d2_ > (tol)) {        \
            lnv_test_failf(__FILE__, __LINE__, "pixel (%d,%d) = (%d,%d,%d), expected (%d,%d,%d) +/- %d", (int)(x), \
                           (int)(y), q_[0], q_[1], q_[2], (cr), (cg), (cb), (tol));                             \
        }                                                                                                       \
    } while (0)

static LnvUiShadow fxt_hard(float x, float y, float spread, LnvColor8 color, uint32_t flags)
{
    LnvUiShadow s;
    memset(&s, 0, sizeof(s));
    s.offset = lnv_vec2(x, y);
    s.spread = spread;
    s.color = color;
    s.flags = flags;
    return s;
}

static const LnvColor8 K_RED = {255u, 0u, 0u, 255u}, K_GREEN = {0u, 255u, 0u, 255u}, K_BLUE = {0u, 0u, 255u, 255u},
                       K_WHITE = {255u, 255u, 255u, 255u}, K_CLEAR = {0u, 0u, 0u, 0u};

static void test_draw_order(void)
{
    static FxDraw f;
    LnvNode a, b;
    LnvUiShadow s[3];
    LnvValue v;
    if (!fxd_open(&f)) return;

    /* Outside: not under the box, over the parent's background; the first one of the list on top. */
    a = fxd_box(&f, f.page, 40.0f, 30.0f, 40.0f, 30.0f, K_CLEAR);
    s[0] = fxt_hard(0.0f, 0.0f, 4.0f, K_RED, 0u);
    s[1] = fxt_hard(0.0f, 0.0f, 10.0f, K_GREEN, 0u);
    s[2] = fxt_hard(0.0f, 0.0f, 20.0f, K_CLEAR, 0u);
    LNV_CHECK_OK(fxt_set_shadows(f.ui, a, s, 3u));
    fxd_frame(&f);
    FXD_PX(&f, 60, 45, 0, 0, 0, 0);
    FXD_PX(&f, 38, 45, 255, 0, 0, 0);
    FXD_PX(&f, 33, 45, 0, 255, 0, 0);
    FXD_PX(&f, 28, 45, 0, 0, 0, 0);
    FXD_PX(&f, 60, 66, 0, 255, 0, 0);
    LNV_CHECK_EQ_INT(f.st.layers, 0u);
    LNV_CHECK_EQ_INT(f.st.batches, 1u);

    /* The node's own clip does not cut it, the parent's does. */
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, a, LNV_PROP_CLIP, true));
    fxd_frame(&f);
    FXD_PX(&f, 38, 45, 255, 0, 0, 0);
    LNV_CHECK_OK(lnv_node_set_length(f.ui, f.page, LNV_PROP_WIDTH, lnv_length_dp(84.0f)));
    LNV_CHECK_OK(lnv_node_set_enum(f.ui, f.page, LNV_PROP_H_ALIGN, 1u));
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, f.page, LNV_PROP_CLIP, true));
    fxd_frame(&f);
    FXD_PX(&f, 83, 45, 255, 0, 0, 0);
    FXD_PX(&f, 85, 45, 0, 0, 0, 0);
    LNV_CHECK_OK(lnv_node_clear(f.ui, f.page, LNV_PROP_CLIP));
    LNV_CHECK_OK(lnv_node_clear(f.ui, a, LNV_PROP_CLIP));

    /* Inside: over the background, under the border and the children. */
    v = lnv_value_brush(lnv_paint_solid(K_BLUE));
    LNV_CHECK_OK(lnv_node_set(f.ui, a, LNV_PROP_BACKGROUND, &v));
    v = lnv_value_brush(lnv_paint_solid(K_WHITE));
    LNV_CHECK_OK(lnv_node_set(f.ui, a, LNV_PROP_BORDER_BRUSH, &v));
    v = lnv_value_thickness(lnv_thickness_all(2.0f));
    LNV_CHECK_OK(lnv_node_set(f.ui, a, LNV_PROP_BORDER_THICKNESS, &v));
    s[0] = fxt_hard(0.0f, 0.0f, 6.0f, K_GREEN, LNV_UI_SHADOW_INSET);
    s[1] = fxt_hard(0.0f, 0.0f, 10.0f, K_RED, LNV_UI_SHADOW_INSET);
    s[2] = fxt_hard(0.0f, 0.0f, 3.0f, K_RED, 0u);
    LNV_CHECK_OK(fxt_set_shadows(f.ui, a, s, 3u));
    b = fxd_box(&f, a, 2.0f, 20.0f, 30.0f, 4.0f, K_WHITE);
    LNV_CHECK(b.id != 0u);
    fxd_frame(&f);
    FXD_PX(&f, 38, 36, 255, 0, 0, 0);        /* the outer one */
    FXD_PX(&f, 41, 36, 255, 255, 255, 0);    /* border */
    FXD_PX(&f, 44, 36, 0, 255, 0, 0);        /* the first inner one, on top of */
    FXD_PX(&f, 48, 42, 255, 0, 0, 0);        /* the second */
    FXD_PX(&f, 60, 45, 0, 0, 255, 0);        /* background */
    FXD_PX(&f, 60, 53, 255, 255, 255, 0);    /* the child lies over both */
    FXD_PX(&f, 45, 53, 255, 255, 255, 0);

    /* 150 %, round corners and the opacity of the node. */
    LNV_CHECK_OK(lnv_node_clear(f.ui, a, LNV_PROP_BORDER_THICKNESS));
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_CORNER_RADII;
    v.u.radii = lnv_corner_radii(10.0f);
    LNV_CHECK_OK(lnv_node_set(f.ui, a, LNV_PROP_CORNER_RADIUS, &v));
    LNV_CHECK_OK(lnv_node_set_float(f.ui, a, LNV_PROP_OPACITY, 0.5f));
    s[0] = fxt_hard(0.0f, 0.0f, 4.0f, K_RED, 0u);
    LNV_CHECK_OK(fxt_set_shadows(f.ui, a, s, 1u));
    f.scale = 1.5f;
    fxd_frame(&f);                           /* the box is 60..119 x 45..89 */
    FXD_PX(&f, 56, 60, 128, 0, 0, 1);
    FXD_PX(&f, 53, 60, 0, 0, 0, 0);
    FXD_PX(&f, 62, 47, 128, 0, 0, 1);        /* outside of the round corner */
    FXD_PX(&f, 90, 60, 0, 0, 128, 1);
    fxd_close(&f);
}

/* Empty lists, or none at all: the canvas gets exactly the same. */
/* A class of the application has its shadows by default: a node of it that sets nothing itself shows all of them. */
static void test_draw_class_default(void)
{
    static FxDraw f;
    LnvUiShadow s[2];
    LnvPropertyDesc prop;
    LnvWidgetClassDesc d;
    LnvWidgetClassId cls = 0u;
    LnvNode holder = {0u}, n = {0u};
    if (!fxd_open(&f)) return;
    s[0] = fxt_hard(0.0f, 0.0f, 4.0f, K_RED, 0u);
    s[1] = fxt_hard(0.0f, 0.0f, 6.0f, K_GREEN, LNV_UI_SHADOW_INSET);
    memset(&prop, 0, sizeof(prop));
    prop.name = "boxShadow";
    prop.type = LNV_VALUE_SHADOWS;
    prop.flags = LNV_PROP_AFFECTS_RENDER | LNV_PROP_ANIMATABLE;
    prop.default_value = lnv_value_shadows(s, 2u);
    prop.min_value = -(float)INFINITY;
    prop.max_value = (float)INFINITY;
    memset(&d, 0, sizeof(d));
    d.size = (uint32_t)sizeof(d);
    d.name = "Card";
    d.base = "Control";
    d.properties = &prop;
    d.property_count = 1u;
    LNV_CHECK_OK(lnv_ui_register_widget(f.ui, &d, &cls));
    LNV_CHECK_OK(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &holder));
    LNV_CHECK_OK(lnv_node_append(f.ui, fxd_box(&f, f.page, 0.0f, 0.0f, 90.0f, 70.0f, K_CLEAR), holder));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, holder, LNV_PROP_ABSOLUTE_LEFT, lnv_length_dp(40.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, holder, LNV_PROP_ABSOLUTE_TOP, lnv_length_dp(30.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, holder, LNV_PROP_WIDTH, lnv_length_dp(40.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, holder, LNV_PROP_HEIGHT, lnv_length_dp(30.0f)));
    LNV_CHECK_OK(lnv_node_create(f.ui, cls, &n));     /* fills it, and sets nothing by itself */
    LNV_CHECK_OK(lnv_node_append(f.ui, holder, n));
    fxd_frame(&f);
    FXD_PX(&f, 38, 45, 255, 0, 0, 0);
    FXD_PX(&f, 43, 45, 0, 255, 0, 0);
    fxd_close(&f);
}

/* Built with LNV_RENDER2D_FILTERS=OFF: glass is an opaque ground, `filter` does nothing, shadows are there. No error, and
 * each of the two is said once. */
static void test_draw_without_filters(void)
{
    static FxDraw f;
    LnvNode glass, plain;
    LnvFilterOp blur = lnv_filter_blur(8.0f), grey = lnv_filter_saturate(0.0f);
    LnvUiShadow s = fxt_hard(0.0f, 30.0f, 0.0f, K_WHITE, 0u);
    LnvValue v;
    LnvColor8 surface;
    if (lnv_r2d_has_filters_()) return;
    if (!fxd_open(&f)) return;
    (void)fxd_box(&f, f.page, 0.0f, 0.0f, 128.0f, 96.0f, K_RED);
    glass = fxd_box(&f, f.page, 34.0f, 20.0f, 60.0f, 20.0f, lnv_color8(0u, 0u, 0u, 128u));
    LNV_CHECK_OK(fxt_set_filters(f.ui, glass, LNV_PROP_BACKDROP_FILTER, &blur, 1u));
    LNV_CHECK_OK(fxt_set_shadows(f.ui, glass, &s, 1u));
    plain = fxd_box(&f, f.page, 0.0f, 80.0f, 20.0f, 16.0f, K_GREEN);
    LNV_CHECK_OK(fxt_set_filters(f.ui, plain, LNV_PROP_FILTER, &grey, 1u));
    LNV_CHECK_OK(lnv_theme_token(lnv_uistyle_effective_theme_ext_(f.ui, lnv_ui_get_node_(f.ui, glass)), "color.surface", &v));
    surface = v.u.color;
    fxd_frame(&f);
    fxd_frame(&f);
    FXD_PX(&f, 64, 30, surface.r * 127 / 255, surface.g * 127 / 255, surface.b * 127 / 255, 1);
    FXD_PX(&f, 64, 60, 255, 255, 255, 0);
    FXD_PX(&f, 10, 88, 0, 255, 0, 0);
    FXD_PX(&f, 5, 5, 255, 0, 0, 0);
    LNV_CHECK_EQ_INT(f.st.layers + f.st.filter_passes, 0u);
    LNV_CHECK_EQ_INT(f.infos, 2);
    LNV_CHECK_OK(lnv_ui_set_reduced_transparency(f.ui, true));     /* the same picture, and nothing to say about it */
    fxd_frame(&f);
    FXD_PX(&f, 64, 30, surface.r * 127 / 255, surface.g * 127 / 255, surface.b * 127 / 255, 1);
    LNV_CHECK_EQ_INT(f.infos, 2);
    fxd_close(&f);
}

static void test_draw_unused(void)
{
    static FxDraw f;
    static unsigned char want[sizeof(f.px)];
    LnvRender2DStats st;
    LnvNode a, b;
    uint64_t allocs;
    LnvAllocStats as;
    LnvUiShadow s = fxt_shadow(2.0f, 6.0f, 1.0f, 120u, 0u);
    LnvFilterOp op = lnv_filter_blur(3.0f);
    uint32_t i;
    if (!lnv_r2d_has_filters_()) return; /* test_draw_without_filters */
    if (!fxd_open(&f)) return;
    a = fxd_box(&f, f.page, 20.0f, 20.0f, 60.0f, 40.0f, K_BLUE);
    b = fxd_box(&f, a, 10.0f, 10.0f, 20.0f, 20.0f, lnv_color8(255u, 0u, 0u, 100u));
    fxd_frame(&f);
    memcpy(want, f.px, sizeof(want));
    st = f.st;
    LNV_CHECK_OK(fxt_set_shadows(f.ui, a, NULL, 0u));
    LNV_CHECK_OK(fxt_set_filters(f.ui, a, LNV_PROP_FILTER, NULL, 0u));
    LNV_CHECK_OK(fxt_set_filters(f.ui, a, LNV_PROP_BACKDROP_FILTER, NULL, 0u));
    fxd_frame(&f);
    LNV_CHECK(memcmp(want, f.px, sizeof(want)) == 0);
    LNV_CHECK_EQ_INT(f.st.instances, st.instances);
    LNV_CHECK_EQ_INT(f.st.batches, st.batches);
    LNV_CHECK_EQ_U64(f.st.upload_bytes, st.upload_bytes);
    LNV_CHECK_EQ_INT(f.st.layers + f.st.filter_passes, 0u);

    /* One shadow is one more instance, a filter is one layer. Drawing the same again allocates nothing. */
    LNV_CHECK_OK(fxt_set_shadows(f.ui, a, &s, 1u));
    fxd_frame(&f);
    LNV_CHECK_EQ_INT(f.st.instances, st.instances + 1u);
    LNV_CHECK_OK(fxt_set_filters(f.ui, b, LNV_PROP_FILTER, &op, 1u));
    LNV_CHECK_OK(fxt_set_filters(f.ui, b, LNV_PROP_BACKDROP_FILTER, &op, 1u));
    for (i = 0u; i < 4u; ++i) fxd_frame(&f);
    LNV_CHECK_EQ_INT(f.st.layers, 1u);
    lnv_tracking_allocator_stats(&f.tracker, &as);
    allocs = as.total_count;
    for (i = 0u; i < 4u; ++i) fxd_frame(&f);
    lnv_tracking_allocator_stats(&f.tracker, &as);
    LNV_CHECK_EQ_U64(as.total_count, allocs);
    fxd_close(&f);
}

/* RFC-0052: the box that a shader is told is the one of the control, whatever sticks out of it, and what it moves outwards is not cut. */
static void test_draw_custom_filter(void)
{
    static FxDraw f;
    LnvNode a, b, g;
    LnvFilterOp dark = lnv_effect_vignette(1.0f, 0.0f, 1.0f, lnv_color8(0u, 0u, 0u, 255u)), fast = lnv_effect_directional_blur(0.0f, 24.0f);
    LnvFilterOp grey = lnv_filter_saturate(0.0f);
    if (!lnv_r2d_has_filters_()) return;
    if (!fxd_open(&f)) return;
    a = fxd_box(&f, f.page, 20.0f, 20.0f, 40.0f, 40.0f, K_RED);
    b = fxd_box(&f, a, 20.0f, 20.0f, 60.0f, 10.0f, K_GREEN);         /* to x = 100 */
    LNV_CHECK_OK(fxt_set_filters(f.ui, a, LNV_PROP_FILTER, &dark, 1u));
    fxd_frame(&f);
    FXD_PX(&f, 40, 38, 254, 0, 0, 3);                                /* its middle */
    FXD_PX(&f, 21, 21, 3, 0, 0, 3);
    FXD_PX(&f, 95, 45, 0, 0, 0, 1);                                  /* further away than a corner */
    LNV_CHECK_OK(lnv_node_clear(f.ui, a, LNV_PROP_FILTER));
    LNV_CHECK_OK(fxt_set_filters(f.ui, b, LNV_PROP_FILTER, &fast, 1u));   /* 40..99 becomes 28..111, half at the old ends */
    fxd_frame(&f);
    FXD_PX(&f, 100, 45, 0, 125, 0, 8);
    FXD_PX(&f, 106, 45, 0, 58, 0, 8);
    FXD_PX(&f, 114, 45, 0, 0, 0, 0);
    LNV_CHECK_OK(fxt_set_filters(f.ui, a, LNV_PROP_FILTER, &grey, 1u));   /* a layer around it has room for it */
    fxd_frame(&f);
    LNV_CHECK_EQ_INT(f.st.layers, 2u);
    FXD_PX(&f, 106, 45, 41, 41, 41, 8);
    LNV_CHECK_OK(lnv_node_clear(f.ui, a, LNV_PROP_FILTER));
    LNV_CHECK_OK(lnv_node_clear(f.ui, b, LNV_PROP_FILTER));

    /* Behind glass, with the box of the glass. */
    g = fxd_box(&f, f.page, 20.0f, 20.0f, 40.0f, 40.0f, lnv_color8(0u, 0u, 0u, 0u));
    LNV_CHECK_OK(fxt_set_filters(f.ui, g, LNV_PROP_BACKDROP_FILTER, &dark, 1u));
    fxd_frame(&f);
    FXD_PX(&f, 40, 38, 254, 0, 0, 3);
    FXD_PX(&f, 21, 21, 3, 0, 0, 3);
    fxd_close(&f);
}

static void test_draw_filter(void)
{
    static FxDraw f;
    LnvNode a, b, c;
    LnvFilterOp grey = lnv_filter_saturate(0.0f), same = lnv_filter_noise(0.0f), glow;
    LnvUiShadow s;
    LnvValue v;
    if (!lnv_r2d_has_filters_()) return; /* test_draw_without_filters */
    if (!fxd_open(&f)) return;

    /* The whole subtree. 0.213 of red. */
    a = fxd_box(&f, f.page, 20.0f, 20.0f, 40.0f, 40.0f, K_RED);
    b = fxd_box(&f, a, 20.0f, 20.0f, 60.0f, 10.0f, K_GREEN);         /* reaches out of its parent */
    c = fxd_box(&f, f.page, 0.0f, 0.0f, 10.0f, 10.0f, K_RED);
    LNV_CHECK_OK(fxt_set_filters(f.ui, a, LNV_PROP_FILTER, &grey, 1u));
    fxd_frame(&f);
    FXD_PX(&f, 30, 30, 54, 54, 54, 1);
    FXD_PX(&f, 50, 45, 182, 182, 182, 1);
    FXD_PX(&f, 97, 45, 182, 182, 182, 1);                            /* the part outside is there too */
    FXD_PX(&f, 5, 5, 255, 0, 0, 0);                                  /* a sibling is not */
    LNV_CHECK_EQ_INT(f.st.layers, 1u);

    /* The opacity is that of the whole picture: nothing shines through the child. */
    LNV_CHECK_OK(fxt_set_filters(f.ui, a, LNV_PROP_FILTER, &grey, 1u));
    LNV_CHECK_OK(lnv_node_set_float(f.ui, a, LNV_PROP_OPACITY, 0.5f));
    fxd_frame(&f);
    FXD_PX(&f, 30, 30, 27, 27, 27, 1);
    FXD_PX(&f, 50, 45, 91, 91, 91, 1);
    LNV_CHECK_OK(lnv_node_clear(f.ui, a, LNV_PROP_OPACITY));

    /* A child that has been moved away by its transform, and one that is clipped. */
    v.type = LNV_VALUE_TRANSFORM;
    v.u.transform = lnv_mat3_translate(0.0f, 45.0f);
    LNV_CHECK_OK(lnv_node_set(f.ui, b, LNV_PROP_TRANSFORM, &v));
    fxd_frame(&f);
    FXD_PX(&f, 97, 90, 182, 182, 182, 1);
    LNV_CHECK_OK(lnv_node_clear(f.ui, b, LNV_PROP_TRANSFORM));
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, a, LNV_PROP_CLIP, true));
    fxd_frame(&f);
    FXD_PX(&f, 97, 45, 0, 0, 0, 0);
    FXD_PX(&f, 50, 45, 182, 182, 182, 1);
    LNV_CHECK_OK(lnv_node_clear(f.ui, a, LNV_PROP_CLIP));

    /* A shadow far away belongs to the picture; so does what a filter inside carries outwards. */
    s = fxt_hard(-20.0f, 40.0f, 0.0f, K_RED, 0u);
    LNV_CHECK_OK(fxt_set_shadows(f.ui, b, &s, 1u));                  /* 20..79 x 80..89 */
    fxd_frame(&f);
    FXD_PX(&f, 22, 85, 54, 54, 54, 1);
    LNV_CHECK_OK(lnv_node_clear(f.ui, b, LNV_PROP_BOX_SHADOW));
    glow = lnv_filter_drop_shadow(lnv_vec2(-20.0f, 40.0f), 0.0f, K_RED);
    LNV_CHECK_OK(fxt_set_filters(f.ui, b, LNV_PROP_FILTER, &glow, 1u));
    fxd_frame(&f);
    FXD_PX(&f, 22, 85, 54, 54, 54, 1);
    LNV_CHECK_EQ_INT(f.st.layers, 2u);

    /* A filter that changes nothing changes nothing. Values that no screen has room for lose no frame: what has a corner at infinity
     * is not drawn, and the canvas says so. */
    LNV_CHECK_OK(lnv_node_clear(f.ui, b, LNV_PROP_FILTER));
    LNV_CHECK_OK(fxt_set_filters(f.ui, a, LNV_PROP_FILTER, &same, 1u));
    fxd_frame(&f);
    FXD_PX(&f, 30, 30, 255, 0, 0, 0);
    s = fxt_hard(3.0e38f, -3.0e38f, 3.0e38f, K_RED, 0u);
    s.blur = 3.0e38f;
    LNV_CHECK_OK(fxt_set_shadows(f.ui, b, &s, 1u));
    glow = lnv_filter_blur(3.0e38f);
    LNV_CHECK_OK(fxt_set_filters(f.ui, c, LNV_PROP_FILTER, &glow, 1u));
    f.draw_expected = LNV_ERR_LIMIT_EXCEEDED;
    fxd_frame(&f);
    FXD_PX(&f, 30, 30, 255, 0, 0, 0);
    /* The child covers the whole plane now. Vulkan draws it, Direct3D drops a box of that size, with or without effects:
     * only the frame itself is checked, and that the next one is right again. */
    v.u.transform = lnv_mat3_scale(1.0e30f, 1.0e30f);
    LNV_CHECK_OK(lnv_node_set(f.ui, b, LNV_PROP_TRANSFORM, &v));
    fxd_frame(&f);
    s = fxt_hard(3.0e38f, 1.0f, 1.0f, K_RED, 0u);
    LNV_CHECK_OK(fxt_set_shadows(f.ui, b, &s, 1u));
    fxd_frame(&f);
    f.draw_expected = LNV_OK;
    LNV_CHECK_OK(lnv_node_clear(f.ui, b, LNV_PROP_TRANSFORM));
    LNV_CHECK_OK(lnv_node_clear(f.ui, b, LNV_PROP_BOX_SHADOW));
    LNV_CHECK_OK(lnv_node_clear(f.ui, c, LNV_PROP_FILTER));
    fxd_frame(&f);
    FXD_PX(&f, 30, 30, 255, 0, 0, 0);
    FXD_PX(&f, 70, 45, 0, 255, 0, 0);
    LNV_CHECK_EQ_INT(f.warnings, 0);
    fxd_close(&f);
}

/* Light leaves the control that gives it, and the layers around that one do not cut it off. */
static void test_draw_bloom(void)
{
    static FxDraw f;
    static unsigned char alone[sizeof(f.px)];
    LnvNode outer, lamp;
    LnvFilterOp glow = lnv_filter_bloom(12.0f, 30.0f), same = lnv_filter_noise(0.0f);
    const float scales[2] = {1.0f, 1.5f};
    uint32_t i, s;
    int last, worst = 0;
    if (!lnv_r2d_has_filters_()) return; /* test_draw_without_filters */
    if (!fxd_open(&f)) return;
    outer = fxd_box(&f, f.page, 20.0f, 25.0f, 24.0f, 12.0f, K_CLEAR);
    lamp = fxd_box(&f, outer, 0.0f, 0.0f, 24.0f, 12.0f, K_WHITE);
    LNV_CHECK_OK(fxt_set_filters(f.ui, lamp, LNV_PROP_FILTER, &glow, 1u));
    for (s = 0u; s < 2u; ++s) {
        f.scale = scales[s];
        LNV_CHECK_OK(lnv_node_clear(f.ui, outer, LNV_PROP_FILTER));
        fxd_frame(&f);
        FXD_PX(&f, (int)(32.0f * f.scale), (int)(31.0f * f.scale), 255, 255, 255, 0);
        last = 255;                                                  /* it only gets darker on the way out */
        for (i = (uint32_t)(45.0f * f.scale); i < FXD_W; ++i) {
            const unsigned char *q = &f.px[((uint32_t)(31.0f * f.scale) * FXD_W + i) * 4u];
            LNV_CHECK(q[0] == q[1] && q[1] == q[2] && (int)q[0] <= last);
            last = q[0];
        }
        if (s == 0u) LNV_CHECK_EQ_INT(last, 0);
        LNV_CHECK(f.px[((uint32_t)(31.0f * f.scale) * FXD_W + (uint32_t)(50.0f * f.scale)) * 4u] > 20u);
        memcpy(alone, f.px, sizeof(alone));
        LNV_CHECK_OK(fxt_set_filters(f.ui, outer, LNV_PROP_FILTER, &same, 1u));
        fxd_frame(&f);
        LNV_CHECK_EQ_INT(f.st.layers, 2u);
        for (i = 0u; i < sizeof(alone); ++i) {
            int d = abs((int)alone[i] - (int)f.px[i]);
            if (d > worst) worst = d;
        }
    }
    LNV_CHECK_EQ_INT(worst, 0);
    LNV_CHECK_EQ_INT(f.warnings, 0);
    fxd_close(&f);
}

static void fxd_two_layers(LnvCanvas *c)
{
    LnvCanvasLayer l = lnv_canvas_layer_default();
    lnv_canvas_push_layer(c, &l);
    lnv_canvas_push_layer(c, &l);
}

static void test_draw_depth(void)
{
    static FxDraw f;
    LnvFilterOp dim = lnv_filter_gain_offset(0.5f, 0.0f);
    LnvNode n, parent;
    LnvValue r;
    uint32_t i;
    if (!lnv_r2d_has_filters_()) return; /* test_draw_without_filters */
    if (!fxd_open(&f)) return;
    parent = f.page;
    for (i = 0u; i < 9u; ++i) {
        n = fxd_box(&f, parent, 2.0f, 2.0f, 100.0f - 4.0f * (float)i, 80.0f - 4.0f * (float)i, K_WHITE);
        LNV_CHECK_OK(fxt_set_filters(f.ui, n, LNV_PROP_FILTER, &dim, 1u));
        parent = n;
    }
    /* Six halvings; the others are left out, the content is there, and it is said once. */
    fxd_frame(&f);
    fxd_frame(&f);
    LNV_CHECK_EQ_INT(f.st.layers, 6u);
    FXD_PX(&f, 3, 40, 128, 128, 128, 1);
    FXD_PX(&f, 5, 40, 64, 64, 64, 1);
    FXD_PX(&f, 40, 40, 4, 4, 4, 1);
    LNV_CHECK_EQ_INT(f.warnings, 1);
    LNV_CHECK(strstr(f.last, "`filter`") != NULL);

    /* Layers of the application count, and so do round clips inside of each other: they need layers as well. */
    f.before = fxd_two_layers;
    f.before_pops = 2u;
    fxd_frame(&f);
    LNV_CHECK_EQ_INT(f.st.layers, 6u);
    FXD_PX(&f, 40, 40, 16, 16, 16, 1);
    memset(&r, 0, sizeof(r));
    r.type = LNV_VALUE_CORNER_RADII;
    r.u.radii = lnv_corner_radii(3.0f);
    for (n = parent; n.id != 0u && n.id != f.page.id; n = lnv_node_parent(f.ui, n)) {
        LNV_CHECK_OK(lnv_node_set_bool(f.ui, n, LNV_PROP_CLIP, true));
        LNV_CHECK_OK(lnv_node_set(f.ui, n, LNV_PROP_CORNER_RADIUS, &r));
    }
    fxd_frame(&f);                       /* checks that nothing failed */
    LNV_CHECK(f.px[(40u * FXD_W + 40u) * 4u] > 0u);
    LNV_CHECK_EQ_INT(f.warnings, 1);
    fxd_close(&f);
}

static void test_draw_backdrop(void)
{
    static FxDraw f;
    LnvNode glass, inner;
    LnvFilterOp blur = lnv_filter_blur(8.0f), grey = lnv_filter_saturate(0.0f), dim = lnv_filter_gain_offset(0.5f, 0.0f);
    LnvValue v;
    LnvColor8 surface;
    const LnvTheme *th;
    if (!lnv_r2d_has_filters_()) return; /* test_draw_without_filters */
    if (!fxd_open(&f)) return;
    (void)fxd_box(&f, f.page, 0.0f, 0.0f, 64.0f, 96.0f, K_RED);
    (void)fxd_box(&f, f.page, 64.0f, 0.0f, 64.0f, 96.0f, K_BLUE);
    glass = fxd_box(&f, f.page, 34.0f, 20.0f, 60.0f, 50.0f, lnv_color8(255u, 255u, 255u, 128u));
    LNV_CHECK_OK(fxt_set_filters(f.ui, glass, LNV_PROP_BACKDROP_FILTER, &blur, 1u));
    fxd_frame(&f);
    /* The edge between the two is soft behind the glass, and the background lies over it. */
    FXD_PX(&f, 64, 45, 191, 128, 191, 6);
    FXD_PX(&f, 64, 80, 0, 0, 255, 0);
    LNV_CHECK_EQ_INT(f.st.layers, 0u);
    LNV_CHECK(f.st.filter_passes > 0u);

    /* Less transparency: an opaque ground of color.surface below the background, no passes at all. */
    LNV_CHECK(!lnv_ui_reduced_transparency(f.ui));
    LNV_CHECK_OK(lnv_ui_set_reduced_transparency(f.ui, true));
    LNV_CHECK(lnv_ui_reduced_transparency(f.ui));
    LNV_CHECK(lnv_ui_needs_frame(f.ui, NULL));
    v = lnv_value_brush(lnv_paint_solid(lnv_color8(0u, 0u, 0u, 128u)));
    LNV_CHECK_OK(lnv_node_set(f.ui, glass, LNV_PROP_BACKGROUND, &v));
    th = lnv_uistyle_effective_theme_ext_(f.ui, lnv_ui_get_node_(f.ui, glass));
    LNV_CHECK_OK(lnv_theme_token(th, "color.surface", &v));
    surface = v.u.color;
    fxd_frame(&f);
    FXD_PX(&f, 40, 45, surface.r * 127 / 255, surface.g * 127 / 255, surface.b * 127 / 255, 1);
    FXD_PX(&f, 90, 45, surface.r * 127 / 255, surface.g * 127 / 255, surface.b * 127 / 255, 1);
    LNV_CHECK_EQ_INT(f.st.filter_passes, 0u);
    LNV_CHECK_OK(lnv_ui_set_reduced_transparency(f.ui, true));       /* nothing new */
    LNV_CHECK(!lnv_ui_needs_frame(f.ui, NULL));
    LNV_CHECK_OK(lnv_ui_set_reduced_transparency(f.ui, false));
    LNV_CHECK_EQ_INT(lnv_ui_set_reduced_transparency(NULL, true), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK(!lnv_ui_reduced_transparency(NULL));

    /* Inside of a node with a filter, glass sees only that node. */
    v = lnv_value_brush(lnv_paint_solid(K_CLEAR));
    LNV_CHECK_OK(lnv_node_set(f.ui, glass, LNV_PROP_BACKGROUND, &v));
    LNV_CHECK_OK(fxt_set_filters(f.ui, glass, LNV_PROP_BACKDROP_FILTER, NULL, 0u));
    LNV_CHECK_OK(fxt_set_filters(f.ui, glass, LNV_PROP_FILTER, &dim, 1u));
    inner = fxd_box(&f, glass, 0.0f, 0.0f, 20.0f, 20.0f, K_CLEAR);
    LNV_CHECK_OK(fxt_set_filters(f.ui, inner, LNV_PROP_BACKDROP_FILTER, &grey, 1u));
    fxd_frame(&f);
    FXD_PX(&f, 44, 30, 255, 0, 0, 0);
    LNV_CHECK_OK(lnv_node_clear(f.ui, glass, LNV_PROP_FILTER));
    fxd_frame(&f);
    FXD_PX(&f, 44, 30, 54, 54, 54, 1);
    fxd_close(&f);
}

static void fxd_card(LnvUi *ui, LnvNode node, LnvCanvas *canvas, LnvRect bounds, void *user)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, node);
    const LnvRect box = lnv_rect(bounds.x + 20.0f, bounds.y + 10.0f, 40.0f, 30.0f);
    LNV_UNUSED(user);
    lnv_uifx_draw_card_ground_(ui, canvas, n, "shadow.4", "material.popup", box, lnv_corner_radii(0.0f));
    lnv_uifx_draw_card_ground_(ui, canvas, n, "material.popup", "shadow.4", lnv_rect(bounds.x + 70.0f, bounds.y + 10.0f, 20.0f, 20.0f),
                               lnv_corner_radii(0.0f));                       /* wrong types: nothing */
    lnv_uifx_draw_card_ground_(ui, canvas, n, "color.surface", "color.surface", box, lnv_corner_radii(0.0f));
    lnv_uifx_draw_card_ground_(ui, canvas, n, NULL, NULL, box, lnv_corner_radii(0.0f));
}

/* What Toast and PropertyGrid draw by themselves: the shadow and the glass of the tokens. */
static void test_draw_card(void)
{
    static FxDraw f;
    LnvUiShadow hard = fxt_shadow(6.0f, 0.0f, 0.0f, 255u, 0u);
    LnvFilterOp grey = lnv_filter_saturate(0.0f);
    LnvThemeToken tok[3];
    LnvThemeDesc td = lnv_theme_desc_default();
    LnvTheme *th = NULL;
    LnvNode canvas = {0u};
    if (!lnv_r2d_has_filters_()) return; /* test_draw_without_filters */
    if (!fxd_open(&f)) return;
    (void)fxd_box(&f, f.page, 0.0f, 0.0f, 128.0f, 96.0f, K_RED);
    hard.color = K_WHITE;
    memset(tok, 0, sizeof(tok));
    tok[0].name = "shadow.4";
    tok[0].value = lnv_value_shadows(&hard, 1u);
    tok[1].name = "material.popup";
    tok[1].value = lnv_value_filters(&grey, 1u);
    tok[2].name = "color.surface";
    tok[2].value = lnv_value_color(lnv_color8(0u, 0u, 200u, 90u));
    td.tokens = tok;
    td.token_count = 3u;
    LNV_REQUIRE(lnv_theme_create(f.ctx, &td, &th) == LNV_OK);
    LNV_CHECK_OK(lnv_ui_set_theme(f.ui, th));
    lnv_theme_release(th);
    LNV_CHECK_OK(lnv_node_create(f.ui, LNV_WIDGET_CANVAS, &canvas));
    LNV_CHECK_OK(lnv_node_append(f.ui, f.page, canvas));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, canvas, LNV_PROP_WIDTH, lnv_length_dp(100.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, canvas, LNV_PROP_HEIGHT, lnv_length_dp(80.0f)));
    LNV_CHECK_OK(lnv_ui_canvas_set_draw(f.ui, canvas, fxd_card, NULL));
    fxd_frame(&f);
    FXD_PX(&f, 40, 5, 255, 0, 0, 0);
    FXD_PX(&f, 40, 25, 54, 54, 54, 1);        /* grey behind the card */
    FXD_PX(&f, 40, 43, 255, 255, 255, 0);     /* its shadow */
    FXD_PX(&f, 40, 48, 255, 0, 0, 0);
    FXD_PX(&f, 80, 20, 255, 0, 0, 0);         /* the box with the wrong types */
    FXD_PX(&f, 80, 33, 255, 0, 0, 0);
    LNV_CHECK_OK(lnv_ui_set_reduced_transparency(f.ui, true));
    fxd_frame(&f);
    FXD_PX(&f, 40, 25, 0, 0, 200, 0);
    FXD_PX(&f, 40, 43, 255, 255, 255, 0);
    fxd_close(&f);
}

static int fxd_knob_mistake;

/* A widget of an application, green, that does not know its pushes and pops. */
static void fxd_knob_draw(const LnvWidgetSelf *self, LnvCanvas *canvas, LnvRect bounds)
{
    LnvPaint p = lnv_paint_solid(K_GREEN);
    int i;
    LNV_UNUSED(self);
    lnv_canvas_fill_rect(canvas, bounds, &p);
    if (fxd_knob_mistake == 1) {
        lnv_canvas_push_clip_rect(canvas, lnv_rect(0.0f, 0.0f, 1.0f, 1.0f));
        lnv_canvas_push_opacity(canvas, 0.1f);
    }
    if (fxd_knob_mistake == 2) for (i = 0; i < 5; ++i) lnv_canvas_pop(canvas);
    if (fxd_knob_mistake == 3) lnv_canvas_fill_rect(canvas, lnv_rect((float)NAN, 0.0f, 9.0f, 9.0f), &p);
    if (fxd_knob_mistake == 4) lnv_canvas_push_transform(canvas, NULL);
}

static void fxd_knob_canvas(LnvUi *ui, LnvNode node, LnvCanvas *canvas, LnvRect bounds, void *user)
{
    LNV_UNUSED(ui);
    LNV_UNUSED(node);
    LNV_UNUSED(bounds);
    LNV_UNUSED(user);
    if (fxd_knob_mistake == 5) lnv_canvas_push_opacity(canvas, 0.1f);
}

/* A mistake in the drawing of one widget costs neither the window nor the widgets beside, in or after it (RFC-0029 §5.6). */
static void test_draw_errors(void)
{
    static const LnvResult want[6] = {LNV_OK, LNV_ERR_PRECONDITION, LNV_ERR_PRECONDITION, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION};
    static FxDraw f;
    static LnvWidgetCallbacks cb;
    LnvWidgetClassDesc d = lnv_widget_class_desc_default();
    LnvWidgetClassId cls = 0u;
    LnvNode turned, knob = {0u}, canvas = {0u};
    LnvValue v = lnv_value_float(0.5f);
    int frame;
    if (!fxd_open(&f)) return;
    cb = lnv_widget_callbacks_init();
    cb.draw = fxd_knob_draw;
    d.name = "Knob";
    d.base = "Absolute";
    d.content = LNV_CONTENT_MULTIPLE;
    d.callbacks = &cb;
    LNV_CHECK_OK(lnv_ui_register_widget(f.ui, &d, &cls));
    turned = fxd_box(&f, f.page, 10.0f, 10.0f, 100.0f, 80.0f, K_BLUE);
    LNV_CHECK_OK(lnv_node_set(f.ui, turned, LNV_PROP_OPACITY, &v));      /* it is on the stack while the widget draws */
    LNV_CHECK_OK(lnv_node_create(f.ui, cls, &knob));
    LNV_CHECK_OK(lnv_node_append(f.ui, turned, knob));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, knob, LNV_PROP_ABSOLUTE_LEFT, lnv_length_dp(10.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, knob, LNV_PROP_ABSOLUTE_TOP, lnv_length_dp(10.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, knob, LNV_PROP_WIDTH, lnv_length_dp(40.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, knob, LNV_PROP_HEIGHT, lnv_length_dp(40.0f)));
    (void)fxd_box(&f, knob, 20.0f, 20.0f, 10.0f, 10.0f, K_RED);
    (void)fxd_box(&f, turned, 60.0f, 10.0f, 20.0f, 20.0f, K_WHITE);
    LNV_CHECK_OK(lnv_node_create(f.ui, LNV_WIDGET_CANVAS, &canvas));
    LNV_CHECK_OK(lnv_node_append(f.ui, turned, canvas));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, canvas, LNV_PROP_WIDTH, lnv_length_dp(5.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, canvas, LNV_PROP_HEIGHT, lnv_length_dp(5.0f)));
    LNV_CHECK_OK(lnv_ui_canvas_set_draw(f.ui, canvas, fxd_knob_canvas, NULL));
    (void)fxd_box(&f, turned, 60.0f, 50.0f, 20.0f, 20.0f, K_RED);
    (void)fxd_box(&f, f.page, 112.0f, 10.0f, 10.0f, 10.0f, K_WHITE);
    for (fxd_knob_mistake = 0; fxd_knob_mistake < 6; ++fxd_knob_mistake) {
        const bool named = fxd_knob_mistake >= 1 && fxd_knob_mistake <= 4;
        f.draw_expected = want[fxd_knob_mistake];
        f.knob_errors = 0;
        for (frame = 0; frame < 3; ++frame) {
            fxd_frame(&f);
            FXD_PX(&f, 5, 5, 0, 0, 0, 0);
            FXD_PX(&f, 14, 50, 0, 0, 128, 1);          /* every box with half of its own colour, whatever the widget does */
            FXD_PX(&f, 25, 25, 0, 128, 64, 1);
            FXD_PX(&f, 45, 45, 128, 64, 32, 1);        /* in it */
            FXD_PX(&f, 75, 25, 128, 128, 192, 1);      /* after it */
            FXD_PX(&f, 75, 65, 128, 0, 64, 1);
            FXD_PX(&f, 116, 15, 255, 255, 255, 0);
        }
        LNV_CHECK_EQ_INT(f.knob_errors, named ? 1 : 0);   /* with its name, once */
    }
    fxd_close(&f);
}

static uint32_t fxd_count(const FxDraw *f, LnvColor8 color)
{
    uint32_t i, n = 0u;
    for (i = 0u; i < FXD_W * FXD_H; ++i) {
        const unsigned char *q = &f->px[i * 4u];
        if (q[0] == color.r && q[1] == color.g && q[2] == color.b) ++n;
    }
    return n;
}

/* The name that PropertyGrid shows in full, and the corners of a palette whose theme says nothing about them. */
static void test_draw_own_cards(void)
{
    static FxDraw f;
    const LnvColor8 menu = lnv_color8(10u, 200u, 30u, 255u), under = lnv_color8(250u, 10u, 240u, 255u);
    LnvUiShadow hard = fxt_shadow(3.0f, 0.0f, 0.0f, 255u, 0u);
    LnvThemeToken tok[2];
    LnvThemeDesc td = lnv_theme_desc_default();
    LnvTheme *th = NULL;
    LnvPropertySource *src = NULL;
    LnvNode grid = {0u}, palette = {0u};
    LnvEvent ev;
    LnvRect r;
    int32_t row = -1;
    bool shown = false;
    uint32_t y;
    if (!fxd_open_with(&f, true)) return;
    LNV_CHECK_OK(lnv_node_set_string(f.ui, lnv_ui_root(f.ui), LNV_PROP_FONT_FAMILY, "LnvTestSans"));
    hard.color = under;
    memset(tok, 0, sizeof(tok));
    tok[0].name = "shadow.3";
    tok[0].value = lnv_value_shadows(&hard, 1u);
    tok[1].name = "color.surface.menu";
    tok[1].value = lnv_value_color(menu);
    td.tokens = tok;
    td.token_count = 2u;
    LNV_REQUIRE(lnv_theme_create(f.ctx, &td, &th) == LNV_OK);
    LNV_CHECK_OK(lnv_ui_set_theme(f.ui, th));
    lnv_theme_release(th);

    LNV_CHECK_OK(lnv_node_create(f.ui, LNV_WIDGET_PROPERTY_GRID, &grid));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, grid, LNV_PROP_WIDTH, lnv_length_dp((float)FXD_W)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, grid, LNV_PROP_HEIGHT, lnv_length_dp((float)FXD_H)));
    LNV_CHECK_OK(lnv_node_set_float(f.ui, grid, LNV_PROP_NAME_COLUMN_RATIO, 0.3f));
    LNV_CHECK_OK(lnv_property_source_from_ui_node(f.ui, f.page, &src));
    LNV_CHECK_OK(lnv_property_grid_set_source(f.ui, grid, src));
    LNV_CHECK_OK(lnv_node_append(f.ui, f.page, grid));
    fxd_frame(&f);
    LNV_CHECK_EQ_INT(fxd_count(&f, under), 0u);
    for (y = 6u; y < 60u && !shown; y += 8u) {
        memset(&ev, 0, sizeof(ev));
        ev.type = LNV_EVENT_POINTER_MOVE;
        ev.u.pointer.pointer_id = 1u;
        ev.u.pointer.x = 12.0f;
        ev.u.pointer.y = (float)y;
        LNV_CHECK_OK(lnv_ui_push_event(f.ui, &ev));
        fxd_frame(&f);
        shown = fxd_count(&f, menu) > 100u;
    }
    LNV_CHECK(shown);
    LNV_CHECK(lnv_wpg_hover_tip_for_test_(f.ui, grid, &row, NULL, NULL, NULL));
    LNV_CHECK(fxd_count(&f, under) >= 24u);
    LNV_CHECK_OK(lnv_property_grid_set_source(f.ui, grid, NULL));
    lnv_property_source_destroy(src);
    lnv_node_destroy(f.ui, grid);

    LNV_CHECK_OK(lnv_node_create(f.ui, LNV_WIDGET_COMMAND_PALETTE, &palette));
    LNV_CHECK_OK(lnv_command_palette_open(f.ui, palette, LNV_VIEWPORT_MAIN, ""));
    fxd_frame(&f);
    r = lnv_node_window_bounds(f.ui, palette);
    LNV_REQUIRE(r.x >= 0.0f && r.y >= 0.0f && r.x + r.w <= (float)FXD_W && r.w > 20.0f && r.h > 6.0f);
    FXD_PX(&f, r.x + r.w * 0.5f, r.y + 3.0f, menu.r, menu.g, menu.b, 0);
    y = ((uint32_t)(r.y + 1.0f) * FXD_W + (uint32_t)(r.x + 1.0f)) * 4u;
    LNV_CHECK(f.px[y] != menu.r || f.px[y + 1u] != menu.g || f.px[y + 2u] != menu.b);
    LNV_CHECK_OK(lnv_command_palette_close(f.ui, palette));
    fxd_close(&f);
}

/* A look-up texture is checked with the device that the UI draws with. */
/* The card of the palette has the corners of its node, like the shadow and the glass that lie under it: 8 if nobody says
 * anything, and none if a theme wants it so. */
static void test_draw_palette_corners(void)
{
    static FxDraw f;
    static const float radius[] = {-1.0f, 0.0f, 3.0f};
    const LnvColor8 menu = lnv_color8(10u, 200u, 30u, 255u);
    uint32_t k;
    for (k = 0u; k < 3u; ++k) {
        LnvThemeToken tok;
        LnvStyleSetter set;
        LnvStyleRule rule;
        LnvThemeDesc td = lnv_theme_desc_default();
        LnvTheme *th = NULL;
        LnvNode palette = {0u};
        LnvCornerRadii got;
        LnvValue v;
        LnvRect r;
        uint32_t x, corner = 0u;
        if (!fxd_open_with(&f, true)) return;
        LNV_CHECK_OK(lnv_node_set_string(f.ui, lnv_ui_root(f.ui), LNV_PROP_FONT_FAMILY, "LnvTestSans"));
        memset(&tok, 0, sizeof(tok));
        tok.name = "color.surface.menu";
        tok.value = lnv_value_color(menu);
        td.tokens = &tok;
        td.token_count = 1u;
        memset(&set, 0, sizeof(set));
        set.property = "cornerRadius";
        set.value.type = LNV_VALUE_CORNER_RADII;
        set.value.u.radii = lnv_corner_radii(radius[k]);
        memset(&rule, 0, sizeof(rule));
        rule.widget = "CommandPalette";
        rule.setters = &set;
        rule.setter_count = 1u;
        td.rules = &rule;
        td.rule_count = radius[k] >= 0.0f ? 1u : 0u;
        LNV_REQUIRE(lnv_theme_create(f.ctx, &td, &th) == LNV_OK);
        LNV_CHECK_OK(lnv_ui_set_theme(f.ui, th));
        lnv_theme_release(th);
        LNV_CHECK_OK(lnv_node_create(f.ui, LNV_WIDGET_COMMAND_PALETTE, &palette));
        LNV_CHECK_OK(lnv_command_palette_open(f.ui, palette, LNV_VIEWPORT_MAIN, ""));
        fxd_frame(&f);
        LNV_CHECK_OK(lnv_node_get(f.ui, palette, LNV_PROP_CORNER_RADIUS, &v));
        got = v.u.radii;
        LNV_CHECK(got.top_left == (k == 0u ? 8.0f : radius[k]));
        r = lnv_node_window_bounds(f.ui, palette);
        LNV_REQUIRE(r.x >= 0.0f && r.y >= 0.0f && r.x + r.w <= (float)FXD_W && r.w > 20.0f && r.h > 6.0f);
        for (x = 0u; x < 8u; ++x) {      /* how much of the second row of the card is missing on the left */
            const unsigned char *q = &f.px[(((uint32_t)r.y + 1u) * FXD_W + (uint32_t)r.x + x) * 4u];
            if (q[0] == 0u && q[1] == 0u && q[2] == 0u) corner++;
        }
        LNV_CHECK(k == 0u ? corner >= 2u : k == 1u ? corner == 0u : corner <= 1u);
        LNV_CHECK_OK(lnv_command_palette_close(f.ui, palette));
        fxd_close(&f);
    }
}

/* A clip with round corners inside of others takes a layer, and there are only so many. A widget that clips by itself
 * must not cost the whole frame then. */
static void test_draw_depth_of_widgets(void)
{
    static const LnvWidgetClassId k_classes[] = {LNV_WIDGET_PROGRESS_BAR, LNV_WIDGET_VIDEO_VIEW};
    static FxDraw f;
    uint32_t k, i;
    for (k = 0u; k < 2u; ++k) {
        LnvNode parent, n = {0u};
        LnvValue r;
        if (!fxd_open(&f)) return;
        memset(&r, 0, sizeof(r));
        r.type = LNV_VALUE_CORNER_RADII;
        r.u.radii = lnv_corner_radii(20.0f);
        n = fxd_box(&f, f.page, 0.0f, 0.0f, 120.0f, 90.0f, K_CLEAR);    /* as long as there are layers, corners are round */
        LNV_CHECK_OK(lnv_node_set_bool(f.ui, n, LNV_PROP_CLIP, true));
        LNV_CHECK_OK(lnv_node_set(f.ui, n, LNV_PROP_CORNER_RADIUS, &r));
        (void)fxd_box(&f, n, 0.0f, 0.0f, 120.0f, 90.0f, K_RED);
        fxd_frame(&f);
        FXD_PX(&f, 2, 2, 0, 0, 0, 0);
        FXD_PX(&f, 60, 2, 255, 0, 0, 0);
        lnv_node_destroy(f.ui, n);
        r.u.radii = lnv_corner_radii(6.0f);
        parent = f.page;
        for (i = 0u; i < 10u; ++i) {
            n = fxd_box(&f, parent, 1.0f, 1.0f, 110.0f - 2.0f * (float)i, 90.0f - 2.0f * (float)i, K_BLUE);
            LNV_CHECK_OK(lnv_node_set_bool(f.ui, n, LNV_PROP_CLIP, true));
            LNV_CHECK_OK(lnv_node_set(f.ui, n, LNV_PROP_CORNER_RADIUS, &r));
            parent = n;
        }
        LNV_CHECK_OK(lnv_node_create(f.ui, k_classes[k], &n));
        LNV_CHECK_OK(lnv_node_append(f.ui, parent, n));
        LNV_CHECK_OK(lnv_node_set_length(f.ui, n, LNV_PROP_ABSOLUTE_LEFT, lnv_length_dp(10.0f)));
        LNV_CHECK_OK(lnv_node_set_length(f.ui, n, LNV_PROP_ABSOLUTE_TOP, lnv_length_dp(10.0f)));
        LNV_CHECK_OK(lnv_node_set_length(f.ui, n, LNV_PROP_WIDTH, lnv_length_dp(60.0f)));
        LNV_CHECK_OK(lnv_node_set_length(f.ui, n, LNV_PROP_HEIGHT, lnv_length_dp(20.0f)));
        LNV_CHECK_OK(lnv_node_set(f.ui, n, LNV_PROP_CORNER_RADIUS, &r));
        if (k == 0u) {
            LNV_CHECK_OK(lnv_node_set_bool(f.ui, n, LNV_PROP_INDETERMINATE, true));
        } else {
            LnvValue pad = lnv_value_thickness(lnv_thickness_all(2.0f));
            LNV_CHECK_OK(lnv_node_set(f.ui, n, LNV_PROP_PADDING, &pad));
        }
        fxd_frame(&f);                   /* checks that nothing failed */
        fxd_frame(&f);
        FXD_PX(&f, 60, 70, 0, 0, 255, 0);
        fxd_close(&f);
    }
}

/* The same in a tree that is not upright: there a clip with square corners takes a layer as well (KI-2012). */
static void test_draw_depth_rotated(void)
{
    static FxDraw f;
    uint32_t round, i;
    for (round = 0u; round < 2u; ++round) {
        LnvNode parent, n = {0u}, turned;
        LnvValue r, v;
        if (!fxd_open(&f)) return;
        memset(&r, 0, sizeof(r));
        r.type = LNV_VALUE_CORNER_RADII;
        r.u.radii = lnv_corner_radii(6.0f);
        memset(&v, 0, sizeof(v));
        v.type = LNV_VALUE_TRANSFORM;
        v.u.transform = lnv_mat3_rotate(0.7853982f);                      /* 45 degrees around the middle, (64, 48) */
        turned = fxd_box(&f, f.page, 24.0f, 8.0f, 80.0f, 80.0f, K_CLEAR);
        LNV_CHECK_OK(lnv_node_set(f.ui, turned, LNV_PROP_TRANSFORM, &v));
        parent = turned;
        for (i = 0u; i < 9u; ++i) {                      /* the ninth is the first without a layer */
            n = fxd_box(&f, parent, i == 0u ? 0.0f : 2.0f, i == 0u ? 0.0f : 2.0f, 80.0f - 4.0f * (float)i, 80.0f - 4.0f * (float)i,
                        K_BLUE);
            LNV_CHECK_OK(lnv_node_set_bool(f.ui, n, LNV_PROP_CLIP, true));
            if (round != 0u) LNV_CHECK_OK(lnv_node_set(f.ui, n, LNV_PROP_CORNER_RADIUS, &r));
            parent = n;
        }
        fxd_frame(&f);
        LNV_CHECK_EQ_INT(f.clip_warnings, 0);            /* nine clips take eight layers */
        FXD_PX(&f, 64, 48, 0, 0, 255, 0);
        for (; i < 12u; ++i) {
            n = fxd_box(&f, parent, 2.0f, 2.0f, 80.0f - 4.0f * (float)i, 80.0f - 4.0f * (float)i, K_BLUE);
            LNV_CHECK_OK(lnv_node_set_bool(f.ui, n, LNV_PROP_CLIP, true));
            if (round != 0u) LNV_CHECK_OK(lnv_node_set(f.ui, n, LNV_PROP_CORNER_RADIUS, &r));
            parent = n;
        }
        /* The last is 36 wide, so 50.9 from corner to corner: x from 38.5 to 89.5, y from 22.5 to 73.5. */
        (void)fxd_box(&f, parent, -60.0f, -60.0f, 156.0f, 156.0f, K_RED);
        fxd_frame(&f);                                   /* checks that nothing failed */
        fxd_frame(&f);
        FXD_PX(&f, 64, 48, 255, 0, 0, 0);
        /* What is too large is cut at the box around the clip, and at the clips further out that have a layer. */
        FXD_PX(&f, 48, 32, 255, 0, 0, 0);
        FXD_PX(&f, 36, 48, 0, 0, 255, 0);
        FXD_PX(&f, 64, 20, 0, 0, 255, 0);
        FXD_PX(&f, 40, 24, 0, 0, 255, 0);
        LNV_CHECK_EQ_INT(f.clip_warnings, 1);
        fxd_close(&f);
    }
}

static void fxd_all_layers(LnvCanvas *c)
{
    LnvCanvasLayer l = lnv_canvas_layer_default();
    uint32_t i;
    for (i = 0u; i < LNV_CANVAS_MAX_LAYER_DEPTH; ++i) lnv_canvas_push_layer(c, &l);
}

/* A clip that needs no layer is exact without one. */
static void test_draw_depth_without_layers(void)
{
    static FxDraw f;
    LnvNode outer, square, round;
    LnvValue r;
    if (!fxd_open(&f)) return;
    memset(&r, 0, sizeof(r));
    r.type = LNV_VALUE_CORNER_RADII;
    r.u.radii = lnv_corner_radii(20.0f);
    f.before = fxd_all_layers;
    f.before_pops = LNV_CANVAS_MAX_LAYER_DEPTH;
    outer = fxd_box(&f, f.page, 0.0f, 0.0f, 120.0f, 90.0f, K_CLEAR);
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, outer, LNV_PROP_CLIP, true));
    LNV_CHECK_OK(lnv_node_set(f.ui, outer, LNV_PROP_CORNER_RADIUS, &r));      /* the first that is round */
    (void)fxd_box(&f, outer, 0.0f, 0.0f, 120.0f, 90.0f, K_RED);
    square = fxd_box(&f, outer, 20.0f, 20.0f, 60.0f, 60.0f, K_CLEAR);
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, square, LNV_PROP_CLIP, true));       /* upright */
    (void)fxd_box(&f, square, 0.0f, 0.0f, 100.0f, 100.0f, K_BLUE);
    fxd_frame(&f);
    LNV_CHECK_EQ_INT(f.clip_warnings, 0);
    FXD_PX(&f, 2, 2, 0, 0, 0, 0);
    FXD_PX(&f, 60, 2, 255, 0, 0, 0);
    FXD_PX(&f, 78, 78, 0, 0, 255, 0);
    FXD_PX(&f, 82, 78, 255, 0, 0, 0);
    round = fxd_box(&f, square, 0.0f, 0.0f, 50.0f, 50.0f, K_CLEAR);
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, round, LNV_PROP_CLIP, true));
    LNV_CHECK_OK(lnv_node_set(f.ui, round, LNV_PROP_CORNER_RADIUS, &r));      /* the second */
    (void)fxd_box(&f, round, 0.0f, 0.0f, 100.0f, 100.0f, K_GREEN);
    fxd_frame(&f);
    LNV_CHECK_EQ_INT(f.clip_warnings, 1);
    FXD_PX(&f, 21, 21, 0, 255, 0, 0);
    FXD_PX(&f, 68, 68, 0, 255, 0, 0);
    FXD_PX(&f, 72, 68, 0, 0, 255, 0);
    fxd_close(&f);
}

/* No layer is left, and one clip that is not upright is open already: the next needs one. */
static void fxd_no_layers(LnvCanvas *c)
{
    const LnvMat3 turn = lnv_mat3_rotate(0.05f);
    fxd_all_layers(c);
    lnv_canvas_push_transform(c, &turn);
    lnv_canvas_push_clip_rect(c, lnv_rect(-50.0f, -50.0f, 300.0f, 300.0f));
}

static uint32_t fxd_rows(const LnvListModel *model)
{
    LNV_UNUSED(model);
    return 3u;
}

static LnvResult fxd_subscribe(LnvListModel *model, LnvListModelChangedFn fn, void *user, uint64_t *out_token)
{
    LNV_UNUSED(model);
    LNV_UNUSED(fn);
    LNV_UNUSED(user);
    *out_token = 1u;
    return LNV_OK;
}

static void fxd_unsubscribe(LnvListModel *model, uint64_t token)
{
    LNV_UNUSED(model);
    LNV_UNUSED(token);
}

static uint32_t fxd_tree_rows(const LnvTreeModel *model, uint64_t parent_id)
{
    LNV_UNUSED(model);
    return parent_id == 0u ? 2u : 0u;
}

static uint64_t fxd_tree_row(const LnvTreeModel *model, uint64_t parent_id, uint32_t index)
{
    LNV_UNUSED(model);
    return parent_id * 2u + index + 1u;
}

static bool fxd_tree_leaf(const LnvTreeModel *model, uint64_t node_id)
{
    LNV_UNUSED(model);
    LNV_UNUSED(node_id);
    return false;
}

static const LnvListModelVtbl k_fxd_list_vtbl = {(uint32_t)sizeof(LnvListModelVtbl), fxd_rows, NULL, NULL, NULL, fxd_subscribe,
                                                 fxd_unsubscribe};
static const LnvTreeModelVtbl k_fxd_tree_vtbl = {(uint32_t)sizeof(LnvTreeModelVtbl), fxd_tree_rows, fxd_tree_row, fxd_tree_leaf,
                                                 NULL, NULL, NULL};
static LnvListModel fxd_list_ = {&k_fxd_list_vtbl};
static LnvTreeModel fxd_tree_ = {&k_fxd_tree_vtbl};

/* Something that each of the widgets that clip has to clip. */
static LnvNode fxd_clipping(FxDraw *f, uint32_t cls, LnvRender2DImage *image)
{
    LnvUi *ui = f->ui;
    LnvNode n = {0u}, child = {0u};
    LnvRender2DImageDesc id = lnv_render2d_image_desc_default();
    LnvTableColumnDesc col = lnv_table_column_desc_default();
    LnvDockPanelDesc pd = lnv_dock_panel_desc_default();
    LnvToastDesc td = lnv_toast_desc_default();
    LnvRichTextSpan span;
    LnvValue v;
    LNV_CHECK_OK(lnv_node_create(ui, cls, &n));
    if (cls == LNV_WIDGET_COMMAND_PALETTE) {
        LNV_CHECK_OK(lnv_command_palette_open(ui, n, LNV_VIEWPORT_MAIN, ""));
        return n;
    }
    LNV_CHECK_OK(lnv_node_append(ui, f->page, n));
    LNV_CHECK_OK(lnv_node_set_length(ui, n, LNV_PROP_ABSOLUTE_LEFT, lnv_length_dp(10.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, n, LNV_PROP_ABSOLUTE_TOP, lnv_length_dp(10.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, n, LNV_PROP_WIDTH, lnv_length_dp(100.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, n, LNV_PROP_HEIGHT, lnv_length_dp(cls == LNV_WIDGET_TEXT ? 6.0f : 70.0f)));
    switch (cls) {
    case LNV_WIDGET_IMAGE:
        id.width = 4u;
        id.height = 2u;
        LNV_CHECK_OK(lnv_render2d_image_create(f->r2d, &id, image));
        memset(&v, 0, sizeof(v));
        v.type = LNV_VALUE_IMAGE;
        v.u.image = *image;
        LNV_CHECK_OK(lnv_node_set(ui, n, LNV_PROP_SOURCE, &v));
        LNV_CHECK_OK(lnv_node_set_enum(ui, n, LNV_PROP_FIT, 1u /* cover */));
        break;
    case LNV_WIDGET_TEXT:
        LNV_CHECK_OK(lnv_node_set_string(ui, n, LNV_PROP_TEXT, "abc"));
        break;
    case LNV_WIDGET_RICH_TEXT:
        memset(&span, 0, sizeof(span));
        span.text_utf8 = "abc";
        span.text_len = 3u;
        LNV_CHECK_OK(lnv_rich_text_set_spans(ui, n, &span, 1u));
        break;
    case LNV_WIDGET_TABLE_VIEW:
        col.column_id = 1u;
        LNV_CHECK_OK(lnv_table_view_set_columns(ui, n, &col, 1u));
        LNV_CHECK_OK(lnv_table_view_set_model(ui, n, &fxd_list_));
        break;
    case LNV_WIDGET_TREE_VIEW:
        LNV_CHECK_OK(lnv_tree_view_set_model(ui, n, &fxd_tree_));
        break;
    case LNV_WIDGET_TOAST:
        td.title_utf8 = "abc";
        td.message_utf8 = "abc";
        LNV_CHECK_OK(lnv_toast_host_push(ui, n, &td, NULL));
        break;
    case LNV_WIDGET_DOCK_SPACE:
        LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_PANEL, &child));
        pd.panel_id = "p";
        pd.content = child;
        LNV_CHECK_OK(lnv_dock_space_add_panel(ui, n, &pd, NULL, LNV_DOCK_DROP_CENTER, 0.5f));
        break;
    case LNV_WIDGET_SCROLL_VIEW:
        LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_PANEL, &child));
        LNV_CHECK_OK(lnv_node_append(ui, n, child));
        LNV_CHECK_OK(lnv_node_set_length(ui, child, LNV_PROP_HEIGHT, lnv_length_dp(300.0f)));
        LNV_CHECK_OK(lnv_node_set_enum(ui, n, LNV_PROP_SCROLL_BAR_STYLE, 1u /* classic */)); /* the children have their own clip */
        break;
    default:
        break;
    }
    return n;
}

static void test_draw_depth_of_clipping_widgets(void)
{
    static const uint32_t k_classes[] = {
        LNV_WIDGET_TEXT,      LNV_WIDGET_IMAGE,         LNV_WIDGET_SCROLL_VIEW, LNV_WIDGET_TEXT_FIELD, LNV_WIDGET_TEXT_AREA,
        LNV_WIDGET_RICH_TEXT, LNV_WIDGET_PROPERTY_GRID, LNV_WIDGET_TREE_VIEW,   LNV_WIDGET_TABLE_VIEW, LNV_WIDGET_TAB_VIEW,
        LNV_WIDGET_TOAST,     LNV_WIDGET_DOCK_SPACE,    LNV_WIDGET_PROGRESS_BAR, LNV_WIDGET_VIDEO_VIEW, LNV_WIDGET_COMMAND_PALETTE,
    };
    static FxDraw f;
    uint32_t k;
    for (k = 0u; k < (uint32_t)(sizeof(k_classes) / sizeof(k_classes[0])); ++k) {
        LnvRender2DImage image = {0u};
        LnvNode n;
        if (!fxd_open_with(&f, true)) return;
        LNV_CHECK_OK(lnv_node_set_string(f.ui, lnv_ui_root(f.ui), LNV_PROP_FONT_FAMILY, "LnvTestSans"));
        f.before = fxd_no_layers;
        f.before_pops = LNV_CANVAS_MAX_LAYER_DEPTH + 2u;
        fxd_frame(&f);
        LNV_CHECK_EQ_INT(f.clip_warnings, 0);
        n = fxd_clipping(&f, k_classes[k], &image);
        if (k_classes[k] == LNV_WIDGET_PROGRESS_BAR) LNV_CHECK_OK(lnv_node_set_bool(f.ui, n, LNV_PROP_INDETERMINATE, true));
        fxd_frame(&f);
        fxd_frame(&f);
        if (f.draw_result != LNV_OK || f.clip_warnings != 1) {
            lnv_test_failf(__FILE__, __LINE__, "class %u: %s, %d warnings", (unsigned)k_classes[k], lnv_result_name(f.draw_result),
                           f.clip_warnings);
        }
        if (k_classes[k] == LNV_WIDGET_COMMAND_PALETTE) LNV_CHECK_OK(lnv_command_palette_close(f.ui, n));
        lnv_node_destroy(f.ui, n);
        if (image.id != 0u) lnv_render2d_image_destroy(f.r2d, image);
        fxd_close(&f);
    }
}

static void test_draw_lut(void)
{
    static FxDraw f;
    static const unsigned char texels[2][4] = {{255u, 255u, 255u, 0u}, {0u, 0u, 0u, 255u}};   /* negative; alpha stays */
    LnvGpuTextureDesc td = lnv_gpu_texture_desc_default();
    LnvGpuTextureData init;
    LnvGpuTexture lut = {0u};
    LnvFilterOp op;
    LnvNode a;
    if (!lnv_r2d_has_filters_()) return; /* test_draw_without_filters */
    if (!fxd_open(&f)) return;
    a = fxd_box(&f, f.page, 20.0f, 20.0f, 40.0f, 40.0f, K_RED);
    td.width = 2u;
    td.height = 1u;
    td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    td.usage = LNV_GPU_TEXTURE_SAMPLED;
    memset(&init, 0, sizeof(init));
    init.data = texels;
    init.row_pitch = 8u;
    LNV_CHECK_OK(lnv_gpu_texture_create(f.dev, &td, &init, &lut));
    op = lnv_filter_color_lut(f.tex, LNV_FILTER_LUT_CURVES);                 /* not SAMPLED */
    LNV_CHECK_EQ_INT(fxt_set_filters(f.ui, a, LNV_PROP_FILTER, &op, 1u), LNV_ERR_INVALID_ARGUMENT);
    op = lnv_filter_color_lut(lut, LNV_FILTER_LUT_CURVES);
    LNV_CHECK_OK(fxt_set_filters(f.ui, a, LNV_PROP_FILTER, &op, 1u));
    fxd_frame(&f);
    FXD_PX(&f, 40, 40, 0, 255, 255, 1);
    LNV_CHECK_OK(lnv_node_clear(f.ui, a, LNV_PROP_FILTER));
    lnv_gpu_texture_destroy(f.dev, lut);
    LNV_CHECK(fxt_set_filters(f.ui, a, LNV_PROP_FILTER, &op, 1u) != LNV_OK);
    fxd_frame(&f);
    FXD_PX(&f, 40, 40, 255, 0, 0, 0);
    fxd_close(&f);
}

/* An animation started after the step of the frame shows at once what it begins with (KI-2010). */

typedef struct FxBegin_ {
    FxUi *f;
    int what;          /* 0: from here to 0.2; 1: 0.3 to 0.9; 2: that later; 3: later, and 0.3 until then; 4: that, paused;
                        * over before it begins: 5: reduced motion, 6: no duration, 7: an absolute start long ago */
    bool done;
    float last;        /* the value of the last event */
    int events, gaps;  /* gaps: the old value of an event was not the last one */
} FxBegin_;

static void fxt_begin_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    FxBegin_ *b = (FxBegin_ *)user;
    const LnvValueChangedEventArgs *a = (const LnvValueChangedEventArgs *)ev->args;
    const LnvEasing linear = lnv_easing_preset(LNV_EASE_LINEAR);
    if (a->property == LNV_PROP_BOX_SHADOW && !b->done) {
        LnvUiShadow s = fxt_shadow(60.0f, 0.0f, 0.0f, 255u, 0u);
        b->done = true;
        LNV_CHECK_OK(fxt_to_shadows(b->f, &s, 1u, linear, NULL));
    }
    if (a->property != LNV_PROP_OPACITY) return;
    b->events++;
    if (fabsf(a->old_value.u.f - b->last) > 1e-4f) b->gaps++;
    b->last = a->new_value.u.f;
    if (b->done || a->new_value.u.f > 0.51f) return;
    b->done = true;
    if (b->what == 0) {
        LnvValue to = lnv_value_float(0.2f);
        LNV_CHECK_OK(lnv_node_animate_to(ui, b->f->panel, LNV_PROP_OPACITY, &to, 100000000LL, linear, NULL));
    } else {
        LnvAnimDesc d = lnv_anim_desc_default();
        d.from = lnv_anim_value_f32(0.3f);
        d.to = lnv_anim_value_f32(0.9f);
        d.duration_ns = 100000000LL;
        d.easing = linear;
        d.delay_ns = b->what == 2 || b->what == 3 ? 60000000LL : 0;
        d.fill_mode = b->what == 3 ? LNV_ANIM_FILL_BACKWARDS : LNV_ANIM_FILL_NONE;
        if (b->what == 4) d.flags |= LNV_ANIM_START_PAUSED;
        if (b->what == 5) lnv_anim_driver_set_reduced_motion(lnv_ui_anim_driver(ui), true);
        if (b->what == 6) d.duration_ns = 0;
        if (b->what == 7) d.flags |= LNV_ANIM_ABSOLUTE_CLOCK;
        if (b->what == 7) d.start_time_ns = b->f->now - 500000000LL;
        LNV_CHECK_OK(lnv_node_animate(ui, b->f->panel, LNV_PROP_OPACITY, &d, NULL));
    }
}

static void test_animation_begins_at_once(void)
{
    static const float k_first[8] = {0.5f, 0.3f, 1.0f, 0.3f, 1.0f, 1.0f, 1.0f, 1.0f}; /* in the frame in which it is started */
    static const float k_later[8] = {0.35f, 0.6f, 1.0f, 0.3f, 1.0f, 1.0f, 1.0f, 1.0f}; /* 50 ms later */
    FxBegin_ b;
    FxUi f;
    int what;
    for (what = 0; what < 8; ++what) {
        LnvValue to = lnv_value_float(0.0f);
        LNV_REQUIRE(fxt_open(&f));
        memset(&b, 0, sizeof(b));
        b.f = &f;
        b.what = what;
        b.last = 1.0f;
        fxt_step(&f, 16);
        LNV_CHECK_OK(lnv_node_on(f.ui, f.panel, LNV_UI_EVENT_PROPERTY_CHANGED, LNV_ROUTING_DIRECT, fxt_begin_, &b, NULL));
        LNV_CHECK_OK(lnv_node_animate_to(f.ui, f.panel, LNV_PROP_OPACITY, &to, 100000000LL,
                                         lnv_easing_preset(LNV_EASE_LINEAR), NULL));
        fxt_step(&f, 0);
        fxt_step(&f, 50);
        LNV_CHECK(b.done);
        if (fabsf(fxt_now(&f, LNV_PROP_OPACITY).u.f - k_first[what]) > 1e-3f) {
            lnv_test_failf(__FILE__, __LINE__, "case %d begins with %g", what, (double)fxt_now(&f, LNV_PROP_OPACITY).u.f);
        }
        fxt_step(&f, 50);
        if (fabsf(fxt_now(&f, LNV_PROP_OPACITY).u.f - k_later[what]) > 1e-3f) {
            lnv_test_failf(__FILE__, __LINE__, "case %d goes on with %g", what, (double)fxt_now(&f, LNV_PROP_OPACITY).u.f);
        }
        fxt_step(&f, 200);
        LNV_CHECK_NEAR(b.last, 1.0f, 1e-4f);
        LNV_CHECK_EQ_INT(b.gaps, 0);
        fxt_close(&f);
    }
    {
        LnvUiShadow s = fxt_shadow(20.0f, 0.0f, 0.0f, 255u, 0u);
        LNV_REQUIRE(fxt_open(&f));
        fxt_step(&f, 16);
        LNV_CHECK_OK(fxt_set_shadows(f.ui, f.panel, &s, 1u));
        fxt_step(&f, 0);
        memset(&b, 0, sizeof(b));
        b.f = &f;
        b.done = true;
        LNV_CHECK_OK(lnv_node_on(f.ui, f.panel, LNV_UI_EVENT_PROPERTY_CHANGED, LNV_ROUTING_DIRECT, fxt_begin_, &b, NULL));
        s.offset.y = 40.0f;
        LNV_CHECK_OK(fxt_to_shadows(&f, &s, 1u, lnv_easing_preset(LNV_EASE_LINEAR), NULL));
        fxt_step(&f, 0);
        b.done = false;
        fxt_step(&f, 50);
        LNV_CHECK(b.done);
        LNV_CHECK_NEAR(fxt_y(&f, f.panel), 30.0f, 0.01f);
        fxt_step(&f, 50);
        LNV_CHECK_NEAR(fxt_y(&f, f.panel), 45.0f, 0.01f);
        fxt_close(&f);
    }
    {                                        /* one that waits takes the place of one that runs: the layout knows it too */
        LnvAnimDesc d = lnv_anim_desc_default();
        LNV_REQUIRE(fxt_open(&f));
        fxt_step(&f, 16);
        d.from = lnv_anim_value_f32(100.0f);
        d.to = lnv_anim_value_f32(40.0f);
        d.duration_ns = 100000000LL;
        d.easing = lnv_easing_preset(LNV_EASE_LINEAR);
        LNV_CHECK_OK(lnv_node_animate(f.ui, f.panel, LNV_PROP_WIDTH, &d, NULL));
        fxt_step(&f, 50);
        LNV_CHECK_NEAR(lnv_node_bounds(f.ui, f.panel).w, 70.0f, 0.01f);
        d.delay_ns = 1000000000LL;
        LNV_CHECK_OK(lnv_node_animate(f.ui, f.panel, LNV_PROP_WIDTH, &d, NULL));
        fxt_step(&f, 16);
        LNV_CHECK_NEAR(lnv_node_bounds(f.ui, f.panel).w, 100.0f, 0.01f);
        fxt_close(&f);
    }
}

/* ==== The picture of a drag (ui_drag_draw.c) ================================================== */

static void fxd_drag_start(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    LnvUiDragDesc d = lnv_ui_drag_desc_default();
    LNV_UNUSED(user);
    d.local_type = "app/card";
    LNV_CHECK_OK(lnv_ui_start_drag(ui, ev->current, &d));
}

static void fxd_pointer(FxDraw *f, LnvEventType type, float x, float y)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = type;
    ev.timestamp_ns = f->now;
    ev.u.pointer.pointer_type = LNV_POINTER_MOUSE;
    ev.u.pointer.button = type == LNV_EVENT_POINTER_MOVE ? LNV_BUTTON_NONE : LNV_BUTTON_LEFT;
    ev.u.pointer.clicks = 1u;
    ev.u.pointer.x = x;
    ev.u.pointer.y = y;
    LNV_CHECK_OK(lnv_ui_push_event(f->ui, &ev));
    fxd_frame(f);
}

/* The picture shows the source as it is laid out: a transform of its own neither moves it out of its frame nor makes it
 * another size than lnv_ui_draw_drag_image tells the system. */
static void test_drag_picture_of_transformed(void)
{
    static FxDraw f;
    int way;
    for (way = 0; way < 4; ++way) {
        LnvNode card;
        LnvValue v;
        LnvVec2 size, hotspot;
        if (!fxd_open(&f)) return;
        LNV_CHECK_OK(lnv_ui_enable_drag_drop(f.ui, NULL));
        card = fxd_box(&f, f.page, 10.0f, 10.0f, 40.0f, 40.0f, K_GREEN);
        memset(&v, 0, sizeof(v));
        v.type = LNV_VALUE_TRANSFORM;
        v.u.transform = way == 1 ? lnv_mat3_scale(2.0f, 2.0f) : way == 2 ? lnv_mat3_rotate(0.785398f) : lnv_mat3_translate(15.0f, 0.0f);
        if (way != 0) LNV_CHECK_OK(lnv_node_set(f.ui, card, LNV_PROP_TRANSFORM, &v));
        LNV_CHECK_OK(lnv_node_on(f.ui, card, LNV_UI_EVENT_DRAG_PREPARE, 0u, fxd_drag_start, NULL, NULL));
        fxd_frame(&f);
        fxd_pointer(&f, LNV_EVENT_POINTER_DOWN, way == 3 ? 45.0f : 30.0f, 30.0f); /* its middle */
        fxd_pointer(&f, LNV_EVENT_POINTER_MOVE, 95.0f, 60.0f);
        LNV_CHECK_OK(lnv_ui_draw_drag_image(f.ui, NULL, &size, &hotspot));
        LNV_CHECK(size.x == 40.0f && size.y == 40.0f);
        LNV_CHECK_NEAR(hotspot.x, 20.0f, 0.01f);
        LNV_CHECK_NEAR(hotspot.y, 20.0f, 0.01f);
        /* 40 x 40 around the pointer; the sign of the action is at the bottom right corner. */
        FXD_PX(&f, 77, 42, 0, 217, 0, 3);
        FXD_PX(&f, 113, 42, 0, 217, 0, 3);
        FXD_PX(&f, 77, 78, 0, 217, 0, 3);
        FXD_PX(&f, 95, 60, 0, 217, 0, 3);
        FXD_PX(&f, 117, 42, 0, 0, 0, 3);
        FXD_PX(&f, 95, 38, 0, 0, 0, 3);
        FXD_PX(&f, 77, 84, 0, 0, 0, 3);
        fxd_close(&f);
    }
}

static bool g_fxd_drop_vertical_;

static bool fxd_custom_drop_place(const LnvWidgetSelf *self, LnvVec2 at, LnvDropPlace *out, LnvRect *out_mark)
{
    LNV_UNUSED(self);
    LNV_UNUSED(at);
    out->where = LNV_DROP_BEFORE;
    out->index = 1u;
    /* Non-degenerate rectangle with positive width and height, per ui.h drop_place contract. */
    *out_mark = g_fxd_drop_vertical_ ? lnv_rect(38.0f, 4.0f, 4.0f, 64.0f) : lnv_rect(4.0f, 34.0f, 72.0f, 4.0f);
    return true;
}

static void fxd_drag_start_no_preview(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    LnvUiDragDesc d = lnv_ui_drag_desc_default();
    LNV_UNUSED(user);
    d.local_type = "app/card";
    d.flags = LNV_UI_DRAG_NO_PREVIEW;
    LNV_CHECK_OK(lnv_ui_start_drag(ui, ev->current, &d));
}

/* KI-1221: a custom widget returning LNV_DROP_BEFORE with a non-degenerate mark rectangle must still
 * get its insertion line drawn, while TabView's own lifted-tab mark must not draw an extra line. */
static void test_drag_custom_drop_place_line(void)
{
    static FxDraw f;
    static const LnvColor8 K_MAGENTA = { 255u, 0u, 255u, 255u };
    int pass;
    for (pass = 0; pass < 2; ++pass) {
        LnvWidgetCallbacks cb = lnv_widget_callbacks_init();
        LnvWidgetClassDesc cd;
        LnvWidgetClassId cid = 0u;
        LnvThemeDesc td = lnv_theme_desc_default();
        LnvThemeToken tok;
        LnvTheme *theme = NULL;
        LnvNode card, target;
        g_fxd_drop_vertical_ = pass == 1;
        if (!fxd_open(&f)) return;
        LNV_CHECK_OK(lnv_ui_enable_drag_drop(f.ui, NULL));
        memset(&tok, 0, sizeof(tok));
        tok.name = "drag.lineColor";
        tok.value.type = LNV_VALUE_COLOR;
        tok.value.u.color = K_MAGENTA;
        td.tokens = &tok;
        td.token_count = 1u;
        LNV_REQUIRE(lnv_theme_create(f.ctx, &td, &theme) == LNV_OK);
        LNV_CHECK_OK(lnv_ui_set_theme(f.ui, theme));
        lnv_theme_release(theme);
        cb.drop_place = fxd_custom_drop_place;
        memset(&cd, 0, sizeof(cd));
        cd.size = (uint32_t)sizeof(cd);
        cd.name = "TestCustomDropLine";
        cd.base = "Panel";
        cd.callbacks = &cb;
        LNV_CHECK_OK(lnv_ui_register_widget(f.ui, &cd, &cid));
        card = fxd_box(&f, f.page, 8.0f, 8.0f, 20.0f, 20.0f, K_GREEN);
        LNV_CHECK_OK(lnv_node_on(f.ui, card, LNV_UI_EVENT_DRAG_PREPARE, 0u, fxd_drag_start_no_preview, NULL, NULL));
        LNV_CHECK_OK(lnv_node_create(f.ui, cid, &target));
        LNV_CHECK_OK(lnv_node_set_length(f.ui, target, LNV_PROP_ABSOLUTE_LEFT, lnv_length_dp(40.0f)));
        LNV_CHECK_OK(lnv_node_set_length(f.ui, target, LNV_PROP_ABSOLUTE_TOP, lnv_length_dp(12.0f)));
        LNV_CHECK_OK(lnv_node_set_length(f.ui, target, LNV_PROP_WIDTH, lnv_length_dp(80.0f)));
        LNV_CHECK_OK(lnv_node_set_length(f.ui, target, LNV_PROP_HEIGHT, lnv_length_dp(72.0f)));
        {
            LnvValue bg = lnv_value_brush(lnv_paint_solid(lnv_color8(0u, 0u, 0u, 255u)));
            LNV_CHECK_OK(lnv_node_set(f.ui, target, LNV_PROP_BACKGROUND, &bg));
        }
        LNV_CHECK_OK(lnv_node_set_string(f.ui, target, LNV_PROP_DROP_TYPES, "app/card"));
        LNV_CHECK_OK(lnv_node_append(f.ui, f.page, target));
        fxd_frame(&f);
        fxd_pointer(&f, LNV_EVENT_POINTER_DOWN, 18.0f, 18.0f);
        fxd_pointer(&f, LNV_EVENT_POINTER_MOVE, 80.0f, 48.0f);
        /* Horizontal line at (44..116, 47..49); vertical line at (79..81, 16..80), inside 128x96. */
        FXD_PX(&f, 80, 48, 255, 0, 255, 4);
        if (pass == 0) {
            FXD_PX(&f, 60, 48, 255, 0, 255, 4);
            FXD_PX(&f, 80, 30, 0, 0, 0, 4);
        } else {
            FXD_PX(&f, 80, 30, 255, 0, 255, 4);
            FXD_PX(&f, 60, 48, 0, 0, 0, 4);
        }
        fxd_pointer(&f, LNV_EVENT_POINTER_UP, 80.0f, 48.0f);
        fxd_close(&f);
    }
    /* TabView reordering draws the lifted tab itself (own_mark == true), so no magenta insertion line is drawn. */
    {
        LnvThemeDesc td = lnv_theme_desc_default();
        LnvThemeToken tok;
        LnvTheme *theme = NULL;
        LnvNode tv, p0, p1;
        LnvRect b;
        int x, y, x0, y0, x1, y1, magenta = 0;
        if (!fxd_open(&f)) return;
        LNV_CHECK_OK(lnv_ui_enable_drag_drop(f.ui, NULL));
        memset(&tok, 0, sizeof(tok));
        tok.name = "drag.lineColor";
        tok.value.type = LNV_VALUE_COLOR;
        tok.value.u.color = K_MAGENTA;
        td.tokens = &tok;
        td.token_count = 1u;
        LNV_REQUIRE(lnv_theme_create(f.ctx, &td, &theme) == LNV_OK);
        LNV_CHECK_OK(lnv_ui_set_theme(f.ui, theme));
        lnv_theme_release(theme);
        LNV_CHECK_OK(lnv_node_create(f.ui, LNV_WIDGET_TAB_VIEW, &tv));
        LNV_CHECK_OK(lnv_node_set_length(f.ui, tv, LNV_PROP_ABSOLUTE_LEFT, lnv_length_dp(4.0f)));
        LNV_CHECK_OK(lnv_node_set_length(f.ui, tv, LNV_PROP_ABSOLUTE_TOP, lnv_length_dp(4.0f)));
        LNV_CHECK_OK(lnv_node_set_length(f.ui, tv, LNV_PROP_WIDTH, lnv_length_dp(120.0f)));
        LNV_CHECK_OK(lnv_node_set_length(f.ui, tv, LNV_PROP_HEIGHT, lnv_length_dp(84.0f)));
        LNV_CHECK_OK(lnv_node_set_bool(f.ui, tv, LNV_PROP_CAN_REORDER, true));
        LNV_CHECK_OK(lnv_node_append(f.ui, f.page, tv));
        LNV_CHECK_OK(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &p0));
        LNV_CHECK_OK(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &p1));
        LNV_CHECK_OK(lnv_node_set_string(f.ui, p0, LNV_PROP_TAB_VIEW_TITLE, "A"));
        LNV_CHECK_OK(lnv_node_set_string(f.ui, p1, LNV_PROP_TAB_VIEW_TITLE, "B"));
        LNV_CHECK_OK(lnv_node_append(f.ui, tv, p0));
        LNV_CHECK_OK(lnv_node_append(f.ui, tv, p1));
        fxd_frame(&f);
        b = lnv_node_window_bounds(f.ui, tv);
        fxd_pointer(&f, LNV_EVENT_POINTER_DOWN, b.x + 12.0f, b.y + 16.0f);
        fxd_pointer(&f, LNV_EVENT_POINTER_MOVE, b.x + 60.0f, b.y + 16.0f);
        x0 = (int)b.x < 0 ? 0 : (int)b.x;
        y0 = (int)b.y < 0 ? 0 : (int)b.y;
        x1 = (int)(b.x + b.w) > (int)FXD_W ? (int)FXD_W : (int)(b.x + b.w);
        y1 = (int)(b.y + b.h) > (int)FXD_H ? (int)FXD_H : (int)(b.y + b.h);
        for (y = y0; y < y1; ++y) {
            for (x = x0; x < x1; ++x) {
                const uint8_t *px = &f.px[((size_t)y * (size_t)FXD_W + (size_t)x) * 4u];
                if (px[0] > 240u && px[1] < 20u && px[2] > 240u) magenta++;
            }
        }
        LNV_CHECK_EQ_U64((uint64_t)magenta, 0u);
        fxd_pointer(&f, LNV_EVENT_POINTER_UP, b.x + 60.0f, b.y + 16.0f);
        fxd_close(&f);
    }
}

LNV_TEST_SUITE(ui_effects) = {
    {"ui.drag.picture_of_transformed", test_drag_picture_of_transformed},
    {"ui.drag.custom_drop_place_line", test_drag_custom_drop_place_line},
    {"ui.effects.values", test_values},
    {"ui.effects.value_errors", test_value_errors},
    {"ui.effects.oom", test_oom},
    {"ui.effects.hot_flags", test_hot_flags},
    {"ui.effects.custom_widget", test_custom_widget},
    {"ui.effects.transition", test_transition},
    {"ui.effects.transition_jump", test_transition_jump},
    {"ui.effects.animate_shadows", test_animate_shadows},
    {"ui.effects.animation_begins_at_once", test_animation_begins_at_once},
    {"ui.effects.filter_code", test_filter_code},
    {"ui.effects.animate_filters", test_animate_filters},
    {"ui.effects.animate_custom_filters", test_animate_custom_filters},
    {"ui.effects.animate_oom", test_animate_oom},
    {"ui.effects.builtin_themes", test_builtin_themes},
    {"ui.effects.draw_order", test_draw_order},
    {"ui.effects.draw_class_default", test_draw_class_default},
    {"ui.effects.draw_without_filters", test_draw_without_filters},
    {"ui.effects.draw_unused", test_draw_unused},
    {"ui.effects.draw_filter", test_draw_filter},
    {"ui.effects.draw_custom_filter", test_draw_custom_filter},
    {"ui.effects.draw_bloom", test_draw_bloom},
    {"ui.effects.draw_depth", test_draw_depth},
    {"ui.effects.draw_backdrop", test_draw_backdrop},
    {"ui.effects.draw_card", test_draw_card},
    {"ui.effects.draw_errors", test_draw_errors},
    {"ui.effects.draw_own_cards", test_draw_own_cards},
    {"ui.effects.draw_palette_corners", test_draw_palette_corners},
    {"ui.effects.draw_depth_of_widgets", test_draw_depth_of_widgets},
    {"ui.effects.draw_depth_rotated", test_draw_depth_rotated},
    {"ui.effects.draw_depth_without_layers", test_draw_depth_without_layers},
    {"ui.effects.draw_depth_of_clipping_widgets", test_draw_depth_of_clipping_widgets},
    {"ui.effects.draw_lut", test_draw_lut},
};
LNV_TEST_SUITE_COUNT(ui_effects);
