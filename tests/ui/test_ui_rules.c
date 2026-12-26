/*
 * Lunivect UI tests: how a class of an application looks by itself: LnvWidgetClassDesc.default_rules (RFC-0043 §7), and who wins when
 * the theme says something as well.
 * SPDX-License-Identifier: MIT
 */
#include "lnv_test.h"
#include "lunivect/ui.h"
#include "ui_internal.h"
#include "widgets/picker_ui.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#define RU_GROUPS (LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC)

typedef struct RuLog_ {
    LnvLogSink sink;
    char text[2048];
} RuLog_;

static void ru_log_(void *user, const LnvLogRecord *rec)
{
    RuLog_ *l = (RuLog_ *)user;
    const size_t len = strlen(l->text);
    if (rec->level != LNV_LOG_WARN) return;
    snprintf(l->text + len, sizeof(l->text) - len, "%s\n", rec->message);
}

/* A UI whose warnings are kept. */
static bool ru_open_(PkUi *f, RuLog_ *log)
{
    LnvContextDesc cd = lnv_context_desc_default();
    memset(f, 0, sizeof(*f));
    memset(log, 0, sizeof(*log));
    lnv_tracking_allocator_init(&f->tr, NULL);
    log->sink = lnv_log_sink_init();
    log->sink.write = ru_log_;
    log->sink.user = log;
    log->sink.min_level = LNV_LOG_WARN;
    cd.allocator = &f->tr.iface;
    cd.log = &log->sink;
    if (lnv_context_create(&cd, &f->ctx) != LNV_OK || lnv_ui_create(f->ctx, NULL, &f->ui) != LNV_OK ||
        lnv_ui_register_builtin_widgets(f->ui, RU_GROUPS) != LNV_OK) {
        LNV_CHECK(false);
        return false;
    }
    return true;
}

static LnvValue ru_color_(uint8_t r, uint8_t g, uint8_t b)
{
    LnvValue v;
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_COLOR;
    v.u.color = lnv_color8(r, g, b, 255u);
    return v;
}
static LnvValue ru_float_(float x)
{
    LnvValue v;
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_FLOAT;
    v.u.f = x;
    return v;
}
static LnvValue ru_text_(const char *s)
{
    LnvValue v;
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_STRING;
    v.u.str.ptr = s;
    v.u.str.len = strlen(s);
    return v;
}

static LnvWidgetClassId ru_class_(LnvUi *ui, const char *name, const char *base, const LnvStyleRule *rules, uint32_t count)
{
    LnvWidgetClassDesc d = lnv_widget_class_desc_default();
    LnvWidgetClassId id = 0u;
    d.name = name;
    d.base = base;
    d.content = LNV_CONTENT_MULTIPLE;
    d.focusable = true;
    d.default_rules = rules;
    d.default_rule_count = count;
    LNV_CHECK_OK(lnv_ui_register_widget(ui, &d, &id));
    return id;
}

static LnvNode ru_node_(PkUi *f, LnvWidgetClassId id, LnvNode parent)
{
    LnvNode n = {0u};
    LNV_CHECK_OK(lnv_node_create(f->ui, id, &n));
    LNV_CHECK_OK(lnv_node_append(f->ui, parent.id != 0u ? parent : lnv_ui_root(f->ui), n));
    return n;
}

static LnvColor8 ru_solid_(PkUi *f, LnvNode n, LnvPropId prop)
{
    LnvValue v;
    LNV_CHECK_OK(lnv_node_get(f->ui, n, prop, &v));
    if (v.type == LNV_VALUE_BRUSH && v.u.brush.kind == LNV_PAINT_SOLID) return v.u.brush.color;
    if (v.type == LNV_VALUE_COLOR) return v.u.color;
    LNV_CHECK(false);
    return lnv_color8(0u, 0u, 0u, 0u);
}
static bool ru_same_(LnvColor8 a, LnvColor8 b)
{
    return a.r == b.r && a.g == b.g && a.b == b.b && a.a == b.a;
}
static LnvColor8 ru_token_(const LnvTheme *theme, const char *name)
{
    LnvValue v;
    LNV_CHECK_OK(lnv_theme_token(theme, name, &v));
    LNV_CHECK_EQ_INT(v.type, LNV_VALUE_COLOR);
    return v.u.color;
}

/* ==== The colors follow the theme ============================================================ */

/* The class says tokens once, and is right in every theme, also in that of a subtree, and with another accent. */
static void test_rules_follow_the_theme(void)
{
    static const LnvStyleSetter box[] = {{.property = "background", .token = "color.surface"},
                                         {.property = "borderBrush", .token = "color.border"}};
    static const LnvStyleSetter focused[] = {{.property = "borderBrush", .token = "color.accent"}};
    static const LnvStyleRule rules[] = {{.setters = box, .setter_count = 2u},
                                         {.states = LNV_STATE_FOCUSED, .setters = focused, .setter_count = 1u}};
    PkUi f;
    LnvTheme *themes[4] = {NULL, NULL, NULL, NULL};
    LnvBuiltinThemeOptions pink = lnv_builtin_theme_options_default();
    LnvNode outer = {0u}, inner = {0u}, none = {0u};
    LnvWidgetClassId id;
    int i;
    if (!pk_open(&f, false)) return;
    LNV_CHECK_OK(lnv_ui_register_builtin_widgets(f.ui, RU_GROUPS));
    pink.accent = lnv_color8(230u, 20u, 120u, 255u);
    LNV_CHECK_OK(lnv_theme_create_builtin(f.ctx, LNV_BUILTIN_THEME_LIGHT, NULL, &themes[0]));
    LNV_CHECK_OK(lnv_theme_create_builtin(f.ctx, LNV_BUILTIN_THEME_DARK, NULL, &themes[1]));
    LNV_CHECK_OK(lnv_theme_create_builtin(f.ctx, LNV_BUILTIN_THEME_HIGH_CONTRAST, NULL, &themes[2]));
    LNV_CHECK_OK(lnv_theme_create_builtin(f.ctx, LNV_BUILTIN_THEME_DARK, &pink, &themes[3]));
    id = ru_class_(f.ui, "RuBox", "Panel", rules, 2u);
    outer = ru_node_(&f, id, none);
    inner = ru_node_(&f, id, outer);
    for (i = 0; i < 4; ++i) {
        const LnvTheme *in = themes[(i + 1) % 4];
        LNV_CHECK_OK(lnv_ui_set_theme(f.ui, themes[i]));
        LNV_CHECK_OK(lnv_node_set_theme(f.ui, inner, themes[(i + 1) % 4]));
        LNV_CHECK_OK(lnv_node_focus(f.ui, none, LNV_FOCUS_PROGRAM));
        pk_step(&f);
        LNV_CHECK(ru_same_(ru_solid_(&f, outer, LNV_PROP_BACKGROUND), ru_token_(themes[i], "color.surface")));
        LNV_CHECK(ru_same_(ru_solid_(&f, outer, LNV_PROP_BORDER_BRUSH), ru_token_(themes[i], "color.border")));
        LNV_CHECK(ru_same_(ru_solid_(&f, inner, LNV_PROP_BACKGROUND), ru_token_(in, "color.surface")));
        LNV_CHECK_OK(lnv_node_focus(f.ui, inner, LNV_FOCUS_PROGRAM));
        pk_step(&f);
        LNV_CHECK(ru_same_(ru_solid_(&f, inner, LNV_PROP_BORDER_BRUSH), ru_token_(in, "color.accent")));
        LNV_CHECK(ru_same_(ru_solid_(&f, outer, LNV_PROP_BORDER_BRUSH), ru_token_(themes[i], "color.border")));
    }
    LNV_CHECK(!ru_same_(ru_token_(themes[1], "color.accent"), ru_token_(themes[3], "color.accent")));
    LNV_CHECK(!ru_same_(ru_token_(themes[0], "color.surface"), ru_token_(themes[1], "color.surface")));
    /* Back to the theme around it. */
    LNV_CHECK_OK(lnv_node_set_theme(f.ui, inner, NULL));
    pk_step(&f);
    LNV_CHECK(ru_same_(ru_solid_(&f, inner, LNV_PROP_BACKGROUND), ru_token_(themes[3], "color.surface")));
    for (i = 0; i < 4; ++i) lnv_theme_release(themes[i]);
    pk_close(&f);
}

/* ==== A token that the theme does not have =================================================== */

static uint32_t ru_count_(const char *text, const char *part)
{
    uint32_t n = 0u;
    for (text = strstr(text, part); text != NULL; text = strstr(text + 1, part)) ++n;
    return n;
}

static void test_rules_missing_token(void)
{
    LnvStyleSetter s[5];
    LnvStyleRule rule;
    PkUi f;
    RuLog_ log;
    LnvTheme *with = NULL, *dark = NULL;
    LnvThemeToken tok[2];
    LnvThemeDesc td = lnv_theme_desc_default();
    LnvNode none = {0u}, n;
    LnvValue v;
    LnvWidgetClassId id;
    memset(s, 0, sizeof(s));
    memset(&rule, 0, sizeof(rule));
    s[0].property = "background"; /* a value besides the token */
    s[0].token = "ru.back";
    s[0].value = ru_color_(1u, 2u, 3u);
    s[1].property = "opacity"; /* nothing besides it */
    s[1].token = "ru.none";
    s[2].property = "fontSize"; /* the token is something else in the theme below */
    s[2].token = "ru.size";
    s[2].value = ru_float_(33.0f);
    s[3].property = "fontWeight"; /* the same, without a value */
    s[3].token = "ru.size";
    s[4].property = "fontFamily";
    s[4].value = ru_text_("Ru Sans");
    rule.setters = s;
    rule.setter_count = 5u;
    if (!ru_open_(&f, &log)) return;
    id = ru_class_(f.ui, "RuMissing", NULL, &rule, 1u);
    n = ru_node_(&f, id, none);
    memset(s, 0xEE, sizeof(s)); /* the class has its own copy */
    pk_step(&f);
    LNV_CHECK(ru_same_(ru_solid_(&f, n, LNV_PROP_BACKGROUND), lnv_color8(1u, 2u, 3u, 255u)));
    LNV_CHECK_OK(lnv_node_get(f.ui, n, LNV_PROP_OPACITY, &v));
    LNV_CHECK(v.u.f == 1.0f);
    LNV_CHECK_OK(lnv_node_get(f.ui, n, LNV_PROP_FONT_SIZE, &v));
    LNV_CHECK(v.u.f == 33.0f);
    LNV_CHECK_OK(lnv_node_get(f.ui, n, LNV_PROP_FONT_FAMILY, &v));
    LNV_CHECK(v.type == LNV_VALUE_STRING && strcmp(v.u.str.ptr, "Ru Sans") == 0);
    /* Said once, with the class and the property; nothing about a token that has a value besides it. */
    if (strcmp(log.text, "style setter for 'RuMissing.opacity' references missing token 'ru.none'; skipped\n"
                         "style setter for 'RuMissing.fontWeight' references missing token 'ru.size'; skipped\n") != 0) {
        printf("%s", log.text);
        LNV_CHECK(false);
    }
    (void)ru_node_(&f, id, none);
    pk_step(&f);
    LNV_CHECK_EQ_U64(ru_count_(log.text, "ru.none"), 1u);
    LNV_CHECK_OK(lnv_theme_create_builtin(f.ctx, LNV_BUILTIN_THEME_DARK, NULL, &dark));
    LNV_CHECK_OK(lnv_ui_set_theme(f.ui, dark));
    pk_step(&f);
    LNV_CHECK_EQ_U64(ru_count_(log.text, "ru.none"), 2u); /* once for each theme */
    LNV_CHECK_EQ_U64(ru_count_(log.text, "ru.back"), 0u);

    memset(tok, 0, sizeof(tok));
    tok[0].name = "ru.back";
    tok[0].value = ru_color_(9u, 8u, 7u);
    tok[1].name = "ru.size";
    tok[1].value = ru_color_(9u, 8u, 7u);
    td.base = dark;
    td.tokens = tok;
    td.token_count = 2u;
    LNV_CHECK_OK(lnv_theme_create(f.ctx, &td, &with));
    log.text[0] = '\0';
    LNV_CHECK_OK(lnv_ui_set_theme(f.ui, with));
    pk_step(&f);
    LNV_CHECK(ru_same_(ru_solid_(&f, n, LNV_PROP_BACKGROUND), lnv_color8(9u, 8u, 7u, 255u)));
    LNV_CHECK_OK(lnv_node_get(f.ui, n, LNV_PROP_FONT_SIZE, &v));
    LNV_CHECK(v.u.f == 33.0f);
    LNV_CHECK_OK(lnv_node_get(f.ui, n, LNV_PROP_FONT_WEIGHT, &v));
    LNV_CHECK(v.u.i == 400);
    LNV_CHECK(strstr(log.text, "'RuMissing.fontWeight' has mismatched/invalid value") != NULL);
    LNV_CHECK(strstr(log.text, "fontSize") == NULL);
    lnv_theme_release(with);
    lnv_theme_release(dark);
    pk_close(&f);
}

/* A theme looks only at the token when there is one, and the value can be anything. */
static void test_rules_theme_is_as_before(void)
{
    PkUi f;
    RuLog_ log;
    LnvStyleSetter s[2];
    LnvStyleRule rule;
    LnvThemeDesc td = lnv_theme_desc_default();
    LnvTheme *theme = NULL;
    LnvNode none = {0u}, n;
    LnvValue v;
    if (!ru_open_(&f, &log)) return;
    memset(s, 0xCD, sizeof(s)); /* not read */
    memset(&rule, 0, sizeof(rule));
    s[0].property = "opacity";
    s[0].token = "ru.none";
    s[0].transition_ns = 0;
    s[1].property = "fontSize";
    s[1].token = NULL;
    s[1].value = ru_float_(21.0f);
    s[1].transition_ns = 0;
    rule.setters = s;
    rule.setter_count = 2u;
    td.rules = &rule;
    td.rule_count = 1u;
    LNV_CHECK_OK(lnv_theme_create(f.ctx, &td, &theme));
    LNV_CHECK_OK(lnv_ui_set_theme(f.ui, theme));
    n = ru_node_(&f, LNV_WIDGET_PANEL, none);
    pk_step(&f);
    LNV_CHECK_OK(lnv_node_get(f.ui, n, LNV_PROP_OPACITY, &v));
    LNV_CHECK(v.u.f == 1.0f);
    LNV_CHECK_OK(lnv_node_get(f.ui, n, LNV_PROP_FONT_SIZE, &v));
    LNV_CHECK(v.u.f == 21.0f);
    LNV_CHECK(strcmp(log.text, "style setter for 'opacity' references missing token 'ru.none'; skipped\n") == 0);
    lnv_theme_release(theme);
    pk_close(&f);
}

/* ==== Who wins =============================================================================== */

#define RU_CLASSES 4 /* RuA < RuB < RuC, and RuA < RuD */
#define RU_PROPS 3
#define RU_RULES 24

typedef struct RuRule_ {
    int cls;             /* -1: any; RU_CLASSES: Control, their base */
    int style_class;     /* -1: none */
    LnvStates states;
    uint32_t props;      /* a bit each */
    float value;
} RuRule_;

static const char *const k_ru_names[RU_CLASSES + 1] = {"RuA", "RuB", "RuC", "RuD", "Control"};
static const int k_ru_base[RU_CLASSES] = {RU_CLASSES, 0, 1, 0};
static const char *const k_ru_props[RU_PROPS] = {"fontSize", "letterSpacing", "opacity"};
static const LnvPropId k_ru_ids[RU_PROPS] = {LNV_PROP_FONT_SIZE, LNV_PROP_LETTER_SPACING, LNV_PROP_OPACITY};
static const float k_ru_scale[RU_PROPS] = {100.0f, 1.0f, 1.0f}; /* there is no fontSize below 1 */
static const char *const k_ru_styles[2] = {"one", "two"};

static bool ru_is_a_(int cls, int base)
{
    if (base < 0) return true;
    while (cls != base && cls < RU_CLASSES) cls = k_ru_base[cls];
    return cls == base;
}

/* RFC-0043 §7.3 word for word; -1: nothing. *out_layer: the sort of rule that it is from. */
static float ru_expected_(const RuRule_ *def, int defs, const RuRule_ *theme, int themes, int cls, uint32_t styles, LnvStates states,
                          int prop, int *out_layer)
{
    int layer;
    for (layer = 2; layer >= 0; --layer) {
        const RuRule_ *own = NULL, *last = NULL;
        bool written = false;
        int depth, i;
        for (depth = cls; depth < RU_CLASSES && own == NULL; depth = k_ru_base[depth]) { /* the class nearest to the node */
            for (i = 0; i < defs; ++i) {
                const RuRule_ *r = &def[i];
                if (r->cls != depth || (r->props & (1u << prop)) == 0u || (states & r->states) != r->states) continue;
                if (r->style_class >= 0 && (styles & (1u << r->style_class)) == 0u) continue;
                if ((r->states != 0u ? 2 : r->style_class >= 0 ? 1 : 0) == layer) own = r;
            }
        }
        for (i = 0; i < themes; ++i) {
            const RuRule_ *r = &theme[i];
            if (!ru_is_a_(cls, r->cls) || (r->props & (1u << prop)) == 0u || (states & r->states) != r->states) continue;
            if (r->style_class >= 0 && (styles & (1u << r->style_class)) == 0u) continue;
            if ((r->states != 0u ? 2 : r->style_class >= 0 ? 1 : 0) != layer) continue;
            last = r;
            if (own != NULL && (r->style_class >= 0 || (r->cls >= 0 && ru_is_a_(r->cls, own->cls)))) written = true;
        }
        *out_layer = layer;
        if (own != NULL && !written) return own->value;
        if (last != NULL) return last->value;
    }
    return -1.0f;
}

static uint32_t g_ru_seed;
static uint32_t ru_rand_(uint32_t n)
{
    g_ru_seed = g_ru_seed * 1103515245u + 12345u;
    return (g_ru_seed >> 16) % n;
}

static RuRule_ ru_any_rule_(bool of_theme, float value)
{
    static const LnvStates states[] = {0u, 0u, LNV_STATE_FOCUSED, LNV_STATE_CHECKED, LNV_STATE_FOCUSED | LNV_STATE_CHECKED};
    RuRule_ r;
    r.cls = of_theme ? (int)ru_rand_(RU_CLASSES + 2) - 1 : (int)ru_rand_(RU_CLASSES);
    r.style_class = (int)ru_rand_(4u) - 2;
    if (r.style_class < 0) r.style_class = -1;
    r.states = states[ru_rand_(5u)];
    r.props = 1u + ru_rand_((1u << RU_PROPS) - 1u);
    r.value = value;
    return r;
}

/* Many rules of classes and themes against the text of the RFC. */
static void test_rules_who_wins(void)
{
    int round, used[3][2] = {{0, 0}, {0, 0}, {0, 0}}; /* [sort][0: a default rule, 1: the theme] */
    for (round = 0; round < 250; ++round) {
        PkUi f;
        RuRule_ def[RU_RULES], theme[RU_RULES];
        LnvStyleSetter s[2 * RU_RULES][RU_PROPS];
        LnvStyleRule rules[2 * RU_RULES];
        LnvThemeDesc td = lnv_theme_desc_default();
        LnvTheme *base = NULL, *top = NULL;
        LnvWidgetClassId ids[RU_CLASSES];
        LnvNode none = {0u};
        int defs, themes, i, k, c, split;
        g_ru_seed = (uint32_t)round * 7919u + 1u;
        defs = (int)ru_rand_(10u);
        themes = (int)ru_rand_(10u);
        for (i = 0; i < defs; ++i) def[i] = ru_any_rule_(false, 0.5f + (float)i / 64.0f);
        for (i = 0; i < themes; ++i) theme[i] = ru_any_rule_(true, 0.1f + (float)i / 64.0f);
        memset(s, 0, sizeof(s));
        memset(rules, 0, sizeof(rules));
        for (i = 0; i < defs + themes; ++i) {
            const RuRule_ *r = i < defs ? &def[i] : &theme[i - defs];
            rules[i].widget = r->cls < 0 || (i < defs && ru_rand_(2u) != 0u) ? NULL : k_ru_names[r->cls];
            rules[i].style_class = r->style_class >= 0 ? k_ru_styles[r->style_class] : NULL;
            rules[i].states = r->states;
            rules[i].setters = s[i];
            for (k = 0; k < RU_PROPS; ++k) {
                if ((r->props & (1u << k)) == 0u) continue;
                s[i][rules[i].setter_count].property = k_ru_props[k];
                s[i][rules[i].setter_count++].value = ru_float_(r->value * k_ru_scale[k]);
            }
        }
        if (!pk_open(&f, false)) return;
        LNV_CHECK_OK(lnv_ui_register_builtin_widgets(f.ui, RU_GROUPS));
        for (c = 0; c < RU_CLASSES; ++c) {
            LnvStyleRule own[RU_RULES];
            uint32_t count = 0u;
            for (i = 0; i < defs; ++i) {
                if (def[i].cls == c) own[count++] = rules[i];
            }
            ids[c] = ru_class_(f.ui, k_ru_names[c], k_ru_base[c] < RU_CLASSES ? k_ru_names[k_ru_base[c]] : NULL, own, count);
        }
        split = (int)ru_rand_((uint32_t)themes + 1u); /* a theme on top of another */
        td.rules = rules + defs;
        td.rule_count = (uint32_t)split;
        LNV_CHECK_OK(lnv_theme_create(f.ctx, &td, &base));
        td.base = base;
        td.rules = rules + defs + split;
        td.rule_count = (uint32_t)(themes - split);
        LNV_CHECK_OK(lnv_theme_create(f.ctx, &td, &top));
        LNV_CHECK_OK(lnv_ui_set_theme(f.ui, top));
        for (c = 0; c < RU_CLASSES; ++c) {
            uint32_t styles;
            for (styles = 0u; styles < 4u; ++styles) {
                const LnvStates checked = ru_rand_(2u) != 0u ? LNV_STATE_CHECKED : 0u;
                const bool focus = ru_rand_(2u) != 0u;
                const LnvStates states = checked | (focus ? LNV_STATE_FOCUSED : 0u);
                LnvNode n = ru_node_(&f, ids[c], none);
                for (k = 0; k < 2; ++k) {
                    if ((styles & (1u << k)) != 0u) LNV_CHECK_OK(lnv_node_add_class(f.ui, n, k_ru_styles[k]));
                }
                if (checked != 0u) LNV_CHECK_OK(lnv_node_set_state(f.ui, n, checked, true));
                LNV_CHECK_OK(lnv_node_focus(f.ui, focus ? n : none, LNV_FOCUS_PROGRAM));
                pk_step(&f);
                for (k = 0; k < RU_PROPS; ++k) {
                    static const LnvValueSource of[] = {LNV_SOURCE_STYLE_TYPE, LNV_SOURCE_STYLE_CLASS, LNV_SOURCE_STYLE_STATE};
                    int layer = -1;
                    const float want = ru_expected_(def, defs, theme, themes, c, styles, states, k, &layer);
                    LnvValueSource src;
                    LnvValue v;
                    LNV_CHECK_OK(lnv_node_get(f.ui, n, k_ru_ids[k], &v));
                    src = lnv_node_value_source(f.ui, n, k_ru_ids[k]);
                    if (want < 0.0f ? (src >= LNV_SOURCE_STYLE_TYPE && src <= LNV_SOURCE_STYLE_STATE) : (v.u.f != want * k_ru_scale[k] || src != of[layer])) {
                        printf("round %d: %s, styles %u, states 0x%x, %s: %g from %u instead of %g from %d\n", round, k_ru_names[c],
                               (unsigned)styles, (unsigned)states, k_ru_props[k], (double)v.u.f, (unsigned)src, (double)want, layer);
                        LNV_CHECK(false);
                    }
                    if (want >= 0.0f) used[layer][want < 0.5f]++;
                }
                lnv_node_destroy(f.ui, n);
            }
        }
        lnv_theme_release(base);
        lnv_theme_release(top);
        pk_close(&f);
        if (lnv_test_current_failed()) return;
    }
    for (round = 0; round < 3; ++round) LNV_CHECK(used[round][0] > 100 && used[round][1] > 100);
}

/* The example of the RFC: without the rule of the class, that of the built-in theme for Panel would win. */
static void test_rules_against_the_builtin_theme(void)
{
    LnvStyleSetter back, border;
    LnvStyleRule rules[2], in_theme;
    PkUi f;
    LnvThemeDesc td = lnv_theme_desc_default();
    LnvTheme *light = NULL, *mine = NULL;
    LnvNode none = {0u}, n, plain, sub;
    LnvValue local;
    LnvWidgetClassId id;
    memset(&back, 0, sizeof(back));
    memset(&border, 0, sizeof(border));
    memset(rules, 0, sizeof(rules));
    memset(&in_theme, 0, sizeof(in_theme));
    back.property = border.property = "background";
    back.value = ru_color_(10u, 20u, 30u);
    border.value = ru_color_(40u, 50u, 60u);
    rules[0].setters = &back;
    rules[0].setter_count = 1u;
    rules[1].states = LNV_STATE_FOCUSED;
    rules[1].setters = &border;
    rules[1].setter_count = 1u;
    if (!pk_open(&f, false)) return;
    LNV_CHECK_OK(lnv_ui_register_builtin_widgets(f.ui, RU_GROUPS));
    LNV_CHECK_OK(lnv_theme_create_builtin(f.ctx, LNV_BUILTIN_THEME_LIGHT, NULL, &light));
    LNV_CHECK_OK(lnv_ui_set_theme(f.ui, light));
    id = ru_class_(f.ui, "RuPanel", "Panel", rules, 2u);
    n = ru_node_(&f, id, none);
    sub = ru_node_(&f, ru_class_(f.ui, "RuSub", "RuPanel", NULL, 0u), none); /* has them from its base */
    plain = ru_node_(&f, ru_class_(f.ui, "RuPlain", "Panel", NULL, 0u), none);
    pk_step(&f);
    LNV_CHECK(ru_same_(ru_solid_(&f, n, LNV_PROP_BACKGROUND), lnv_color8(10u, 20u, 30u, 255u)));
    LNV_CHECK(ru_same_(ru_solid_(&f, sub, LNV_PROP_BACKGROUND), lnv_color8(10u, 20u, 30u, 255u)));
    LNV_CHECK(!ru_same_(ru_solid_(&f, plain, LNV_PROP_BACKGROUND), lnv_color8(10u, 20u, 30u, 255u)));

    /* The theme of the application says something about the class: that counts, but not while it has the focus. */
    back.value = ru_color_(70u, 80u, 90u);
    in_theme.widget = "RuPanel";
    in_theme.setters = &back;
    in_theme.setter_count = 1u;
    td.base = light;
    td.rules = &in_theme;
    td.rule_count = 1u;
    LNV_CHECK_OK(lnv_theme_create(f.ctx, &td, &mine));
    LNV_CHECK_OK(lnv_ui_set_theme(f.ui, mine));
    pk_step(&f);
    LNV_CHECK(ru_same_(ru_solid_(&f, n, LNV_PROP_BACKGROUND), lnv_color8(70u, 80u, 90u, 255u)));
    LNV_CHECK(ru_same_(ru_solid_(&f, sub, LNV_PROP_BACKGROUND), lnv_color8(70u, 80u, 90u, 255u)));
    LNV_CHECK_OK(lnv_node_focus(f.ui, n, LNV_FOCUS_PROGRAM));
    pk_step(&f);
    LNV_CHECK(ru_same_(ru_solid_(&f, n, LNV_PROP_BACKGROUND), lnv_color8(40u, 50u, 60u, 255u)));
    /* What the application sets on the node counts more than all of it. */
    memset(&local, 0, sizeof(local));
    local.type = LNV_VALUE_BRUSH;
    local.u.brush = lnv_paint_solid(lnv_color8(1u, 1u, 1u, 255u));
    LNV_CHECK_OK(lnv_node_set(f.ui, n, LNV_PROP_BACKGROUND, &local));
    LNV_CHECK(ru_same_(ru_solid_(&f, n, LNV_PROP_BACKGROUND), lnv_color8(1u, 1u, 1u, 255u)));
    LNV_CHECK_OK(lnv_node_clear(f.ui, n, LNV_PROP_BACKGROUND));
    LNV_CHECK(ru_same_(ru_solid_(&f, n, LNV_PROP_BACKGROUND), lnv_color8(40u, 50u, 60u, 255u)));
    lnv_theme_release(light);
    lnv_theme_release(mine);
    pk_close(&f);
}

/* A class that is registered while nodes with styles are there, properties of its own, and a transition. */
static void test_rules_own_properties(void)
{
    static const char *const letters[] = {"alpha", "beta"};
    LnvPropertyDesc props[2];
    LnvStyleSetter s[3];
    LnvStyleRule rules[2];
    LnvWidgetClassDesc d = lnv_widget_class_desc_default();
    PkUi f;
    LnvNode none = {0u}, n = {0u};
    LnvPropId size = 0u, letter = 0u;
    LnvValue v;
    float last;
    int i, between = 0;
    memset(props, 0, sizeof(props));
    memset(s, 0, sizeof(s));
    memset(rules, 0, sizeof(rules));
    props[0].name = "ruSize";
    props[0].type = LNV_VALUE_FLOAT;
    props[0].flags = LNV_PROP_ANIMATABLE | LNV_PROP_AFFECTS_RENDER;
    props[1].name = "ruLetter";
    props[1].type = LNV_VALUE_ENUM;
    props[1].value_names = letters;
    props[1].value_name_count = 2u;
    s[0].property = "ruSize";
    s[0].value = ru_float_(4.0f);
    s[1].property = "ruLetter";
    s[1].value.type = LNV_VALUE_ENUM;
    s[1].value.u.bits = 1u;
    s[2].property = "ruSize";
    s[2].value = ru_float_(104.0f);
    s[2].transition_ns = 100 * LNV_NS_PER_MS;
    s[2].transition_easing = lnv_easing_steps(2u, LNV_STEP_JUMP_END); /* there is only one value on the way */
    rules[0].setters = s;
    rules[0].setter_count = 2u;
    rules[1].states = LNV_STATE_FOCUSED;
    rules[1].setters = &s[2];
    rules[1].setter_count = 1u;
    if (!pk_open(&f, false)) return;
    LNV_CHECK_OK(lnv_ui_register_builtin_widgets(f.ui, RU_GROUPS));
    (void)ru_node_(&f, LNV_WIDGET_PANEL, none);
    pk_step(&f);
    d.name = "RuOwn";
    d.focusable = true;
    d.properties = props;
    d.property_count = 2u;
    d.default_rules = rules;
    d.default_rule_count = 2u;
    LNV_CHECK_OK(lnv_ui_register_widget(f.ui, &d, NULL));
    LNV_CHECK_OK(lnv_ui_find_property(f.ui, "ruSize", &size));
    LNV_CHECK_OK(lnv_ui_find_property(f.ui, "ruLetter", &letter));
    {
        LnvWidgetClassId id = 0u;
        LNV_CHECK_OK(lnv_ui_find_widget(f.ui, "RuOwn", &id));
        n = ru_node_(&f, id, none);
    }
    pk_step(&f);
    LNV_CHECK_OK(lnv_node_get(f.ui, n, size, &v));
    LNV_CHECK(v.u.f == 4.0f);
    LNV_CHECK_OK(lnv_node_get(f.ui, n, letter, &v));
    LNV_CHECK_EQ_U64(v.u.bits, 1u);
    LNV_CHECK_OK(lnv_node_focus(f.ui, n, LNV_FOCUS_PROGRAM));
    last = 4.0f;
    for (i = 0; i < 100; ++i) {
        pk_step(&f);
        LNV_CHECK_OK(lnv_node_get(f.ui, n, size, &v));
        LNV_CHECK(v.u.f >= last && (v.u.f == 4.0f || v.u.f == 54.0f || v.u.f == 104.0f));
        between += v.u.f == 54.0f;
        last = v.u.f;
    }
    LNV_CHECK(between > 10);
    pk_step(&f);
    pk_step(&f);
    LNV_CHECK_OK(lnv_node_get(f.ui, n, size, &v));
    LNV_CHECK(v.u.f == 104.0f);
    pk_close(&f);
}

/* ==== What is refused ======================================================================== */

static void test_rules_refused(void)
{
    static const char *const letters[] = {"alpha", "beta"};
    PkUi f;
    int step;
    if (!pk_open(&f, false)) return;
    LNV_CHECK_OK(lnv_ui_register_builtin_widgets(f.ui, RU_GROUPS));
    for (step = 0; step < 17; ++step) {
        LnvWidgetClassDesc d = lnv_widget_class_desc_default();
        LnvPropertyDesc props[2];
        LnvStyleSetter s[2];
        LnvStyleRule rules[2];
        char many[40 * 3 + 1];
        LnvWidgetClassId id = 77u;
        LnvResult want = LNV_ERR_INVALID_ARGUMENT, r;
        const char *say = NULL, *text;
        const size_t classes = f.ui->classes.count, had = f.ui->props.count;
        const uint64_t live = lnv_context_live_objects(f.ctx);
        LnvAllocStats before, after;
        int i;
        memset(props, 0, sizeof(props));
        memset(s, 0, sizeof(s));
        memset(rules, 0, sizeof(rules));
        for (i = 0; i < 40; ++i) memcpy(many + 3 * i, ".aa", 3u);
        many[120] = '\0';
        props[0].name = "ruFresh";
        props[0].type = LNV_VALUE_FLOAT;
        props[0].max_value = 10.0f;
        props[1].name = "ruLetter";
        props[1].type = LNV_VALUE_ENUM;
        props[1].value_names = letters;
        props[1].value_name_count = 2u;
        s[0].property = "opacity";
        s[0].value = ru_float_(0.5f);
        s[1].property = "ruFresh";
        s[1].value = ru_float_(5.0f);
        rules[0].setters = s;
        rules[0].setter_count = 2u;
        rules[1] = rules[0];
        rules[1].widget = "RuBad";
        d.name = "RuBad";
        d.properties = props;
        d.property_count = 2u;
        d.default_rules = rules;
        d.default_rule_count = 2u;
        switch (step) {
        case 0: rules[1].widget = "Panel"; say = "default_rules[1] is for 'Panel'"; break;
        case 1: d.default_rules = NULL; say = "default_rules is NULL"; break;
        case 2: rules[1].setters = NULL; say = "setters of default_rules[1] is NULL"; break;
        case 3: s[1].property = NULL; say = "setters[1] of default_rules[0] has no property"; break;
        case 4: s[1].property = "ruNone"; say = "default_rules[0] sets 'ruNone', which is no property of this class"; break;
        case 5: s[1].property = "wrap"; say = "default_rules[0] sets 'wrap', which is no property of this class"; break; /* that of Text */
        case 6: s[1].value.type = LNV_VALUE_NONE; say = "neither a token nor a value for 'ruFresh'"; break;
        case 7: s[1].value = ru_color_(1u, 2u, 3u); say = "value in default_rules of property 'ruFresh' has the type"; break;
        case 8: s[1].value = ru_float_(11.0f); say = "value in default_rules of property 'ruFresh' is 11, not within 0 to 10"; break;
        case 9:
            s[1].property = "ruLetter";
            s[1].value.type = LNV_VALUE_ENUM;
            s[1].value.u.bits = 2u;
            say = "value in default_rules of property 'ruLetter' is 0x2, but there are only 2 value_names";
            break;
        case 10: s[0].value = ru_float_(7.0f); say = "value in default_rules of property 'opacity' is 7, not within 0 to 1"; break;
        case 11: s[1].transition_ns = -1; say = "transition of 'ruFresh'"; break;
        case 12: /* also when there is a token */
            s[1].token = "color.accent";
            s[1].value = ru_color_(1u, 2u, 3u);
            say = "'ruFresh'";
            break;
        case 13:
            s[1].transition_ns = 5;
            memset(&s[1].transition_easing, 0xFF, sizeof(s[1].transition_easing));
            say = "transition of 'ruFresh'";
            break;
        case 14: rules[1].style_class = many; say = "32 style classes"; want = LNV_ERR_LIMIT_EXCEEDED; break;
        case 15: rules[1].style_class = "\xC3"; say = "style_class"; break;
        default: d.default_rule_count = LNV_THEME_MAX_RULES + 1u; say = "65536 default_rules"; want = LNV_ERR_LIMIT_EXCEEDED; break;
        }
        (void)lnv_context_fail(f.ctx, LNV_ERR_IO, "%s", "nothing was said");
        lnv_tracking_allocator_stats(&f.tr, &before);
        r = lnv_ui_register_widget(f.ui, &d, &id);
        lnv_tracking_allocator_stats(&f.tr, &after);
        text = lnv_context_last_error(f.ctx);
        if (r != want || strstr(text, say) == NULL || strstr(text, "'RuBad'") == NULL) {
            printf("step %d: %d, %s\n", step, (int)r, text);
            LNV_CHECK(false);
        }
        LNV_CHECK_EQ_U64(id, 0u);
        LNV_CHECK_EQ_U64(f.ui->classes.count, classes);
        LNV_CHECK_EQ_U64(f.ui->props.count, had);
        LNV_CHECK_EQ_U64(f.ui->default_rules, 0u);
        LNV_CHECK_EQ_U64(lnv_context_live_objects(f.ctx), live);
        LNV_CHECK_EQ_U64(after.live_bytes, before.live_bytes);
    }
    pk_close(&f);
}

/* The name of a style class is held as long as a compiled theme needs it, and no longer: the count does not grow with the themes. */
static void test_rules_strings_are_given_back(void)
{
    PkUi f;
    LnvStyleSetter s;
    LnvStyleRule rule;
    LnvWidgetClassDesc d = lnv_widget_class_desc_default();
    LnvWidgetClassId id = 0u;
    LnvNode none = {0u}, n;
    uint32_t str = 0u, held = 0u;
    int i;
    memset(&s, 0, sizeof(s));
    memset(&rule, 0, sizeof(rule));
    s.property = "opacity";
    s.value = ru_float_(0.5f);
    rule.style_class = "ruTagged";
    rule.setters = &s;
    rule.setter_count = 1u;
    d.name = "RuTags";
    d.default_rules = &rule;
    d.default_rule_count = 1u;
    if (!pk_open(&f, false)) return;
    LNV_CHECK_OK(lnv_ui_register_builtin_widgets(f.ui, RU_GROUPS));
    { /* a theme that has nothing for anybody leaves nothing: pk_close looks */
        LnvStyleRule other = rule;
        LnvThemeDesc td = lnv_theme_desc_default();
        LnvTheme *th = NULL;
        other.widget = "RuNobody";
        td.rules = &other;
        td.rule_count = 1u;
        LNV_CHECK_OK(lnv_theme_create(f.ctx, &td, &th));
        LNV_CHECK_OK(lnv_ui_set_theme(f.ui, th));
        lnv_theme_release(th);
        pk_step(&f);
    }
    (void)lnv_context_fail(f.ctx, LNV_ERR_IO, "%s", "from before");
    LNV_CHECK_OK(lnv_ui_register_widget(f.ui, &d, &id));
    LNV_CHECK(strcmp(lnv_context_last_error(f.ctx), "from before") == 0); /* nothing was wrong */
    n = ru_node_(&f, id, none);
    LNV_CHECK_OK(lnv_node_add_class(f.ui, n, "ruTagged"));
    LNV_CHECK_OK(lnv_uival_intern_(&f.ui->strings, "ruTagged", 8u, &str));
    for (i = 0; i < 40; ++i) {
        LnvValue v;
        LnvTheme *th = NULL;
        LNV_CHECK_OK(lnv_theme_create_builtin(f.ctx, i % 2 == 0 ? LNV_BUILTIN_THEME_DARK : LNV_BUILTIN_THEME_LIGHT, NULL, &th));
        LNV_CHECK_OK(lnv_ui_set_theme(f.ui, th));
        lnv_theme_release(th);
        pk_step(&f);
        pk_step(&f);
        LNV_CHECK_OK(lnv_node_get(f.ui, n, LNV_PROP_OPACITY, &v));
        LNV_CHECK(v.u.f == 0.5f);
        if (i == 10) held = f.ui->strings.entries[str].refcount;
    }
    LNV_CHECK(held >= 3u); /* the node, a theme, and this */
    LNV_CHECK(f.ui->strings.entries[str].refcount <= held + 1u);
    lnv_uival_str_release_(&f.ui->strings, str);
    pk_close(&f);
}

/* A structure from before the fields: what is behind it is not read. */
static void test_rules_old_size(void)
{
    PkUi f;
    LnvWidgetClassDesc d;
    if (!pk_open(&f, false)) return;
    memset(&d, 0xFF, sizeof(d));
    memset(&d, 0, offsetof(LnvWidgetClassDesc, flags));
    d.size = (uint32_t)offsetof(LnvWidgetClassDesc, flags);
    d.name = "RuOld";
    LNV_CHECK_OK(lnv_ui_register_widget(f.ui, &d, NULL));
    d.flags = 0u;
    d.size = (uint32_t)offsetof(LnvWidgetClassDesc, default_rule_count);
    d.name = "RuAlmost";
    LNV_CHECK_OK(lnv_ui_register_widget(f.ui, &d, NULL));
    LNV_CHECK_EQ_U64(f.ui->default_rules, 0u);
    pk_close(&f);
}

/* Every allocation fails once: while the rules are copied, and while the first frame turns them into styles. */
static void test_rules_out_of_memory(void)
{
    LnvGradientStop stops[2];
    LnvStyleSetter s[5];
    LnvStyleRule rules[3];
    LnvPropertyDesc prop;
    LnvEventDesc event;
    int phase;
    memset(stops, 0, sizeof(stops));
    stops[1].offset = 1.0f;
    stops[1].color = lnv_color8(255u, 0u, 0u, 255u);
    memset(s, 0, sizeof(s));
    memset(rules, 0, sizeof(rules));
    memset(&prop, 0, sizeof(prop));
    memset(&event, 0, sizeof(event));
    s[0].property = "background";
    s[0].token = "ru.none";
    s[0].value.type = LNV_VALUE_BRUSH;
    s[0].value.u.brush = lnv_paint_solid(lnv_color8(0u, 0u, 0u, 0u));
    s[0].value.u.brush.kind = LNV_PAINT_LINEAR_GRADIENT;
    s[0].value.u.brush.p1 = lnv_vec2(1.0f, 1.0f);
    s[0].value.u.brush.stops = stops;
    s[0].value.u.brush.stop_count = 2u;
    s[1].property = "fontFamily";
    s[1].token = "ru.none";
    s[1].value = ru_text_("A family, another one, and a third");
    s[2].property = "borderBrush";
    s[2].token = "color.border";
    s[3].property = "ruFresh";
    s[3].value = ru_text_("a text of its own");
    s[4].property = "opacity";
    s[4].token = "ru.none"; /* nothing is left of this rule */
    rules[0].setters = s;
    rules[0].setter_count = 3u;
    rules[1].widget = "RuMemory";
    rules[1].style_class = "one.two";
    rules[1].setters = &s[3];
    rules[1].setter_count = 1u;
    rules[2].style_class = "three";
    rules[2].setters = &s[4];
    rules[2].setter_count = 1u;
    prop.name = "ruFresh";
    prop.type = LNV_VALUE_STRING;
    event.name = "onRu";
    for (phase = 0; phase < 2; ++phase) {
        int64_t step;
        bool done = false;
        for (step = 0; step < 400 && !done; ++step) {
            LnvWidgetClassDesc d = lnv_widget_class_desc_default();
            LnvUiFrameInfo fi = lnv_ui_frame_info_default();
            PkUi f;
            LnvWidgetClassId id = 0u;
            LnvNode n = {0u};
            LnvPropId fresh = 0u;
            LnvValue v;
            LnvResult r;
            size_t classes, had, events;
            uint64_t live;
            if (!pk_open(&f, false)) return;
            LNV_CHECK_OK(lnv_ui_register_builtin_widgets(f.ui, RU_GROUPS));
            classes = f.ui->classes.count;
            had = f.ui->props.count;
            events = f.ui->events.count;
            live = lnv_context_live_objects(f.ctx);
            d.name = "RuMemory";
            d.properties = &prop;
            d.property_count = 1u;
            d.events = &event;
            d.event_count = 1u;
            d.default_rules = rules;
            d.default_rule_count = 3u;
            if (phase == 0) lnv_tracking_allocator_fail_after(&f.tr, step);
            r = lnv_ui_register_widget(f.ui, &d, &id);
            lnv_tracking_allocator_fail_after(&f.tr, -1);
            if (r != LNV_OK) {
                LNV_CHECK_EQ_INT(r, LNV_ERR_OUT_OF_MEMORY);
                LNV_CHECK(id == 0u && f.ui->default_rules == 0u && lnv_context_live_objects(f.ctx) == live);
                LNV_CHECK(f.ui->classes.count == classes && f.ui->props.count == had && f.ui->events.count == events);
                LNV_CHECK_OK(lnv_ui_register_widget(f.ui, &d, &id)); /* and now there is some */
            }
            LNV_CHECK_EQ_U64(f.ui->default_rules, 3u);
            LNV_REQUIRE(lnv_node_create(f.ui, id, &n) == LNV_OK);
            LNV_CHECK_OK(lnv_node_append(f.ui, lnv_ui_root(f.ui), n));
            LNV_CHECK_OK(lnv_node_add_class(f.ui, n, "one"));
            LNV_CHECK_OK(lnv_node_add_class(f.ui, n, "two"));
            if (phase == 1) {
                f.t += LNV_NS_PER_MS;
                fi.time_ns = f.t;
                LNV_CHECK_OK(lnv_ui_begin_frame(f.ui, &fi));
                lnv_tracking_allocator_fail_after(&f.tr, step);
                r = lnv_ui_update(f.ui);
                lnv_tracking_allocator_fail_after(&f.tr, -1);
            }
            done = r == LNV_OK;
            pk_step(&f);
            LNV_CHECK_OK(lnv_ui_find_property(f.ui, "ruFresh", &fresh));
            LNV_CHECK_OK(lnv_node_get(f.ui, n, fresh, &v));
            LNV_CHECK(v.type == LNV_VALUE_STRING && strcmp(v.u.str.ptr, "a text of its own") == 0);
            LNV_CHECK_OK(lnv_node_get(f.ui, n, LNV_PROP_BACKGROUND, &v));
            LNV_CHECK(v.type == LNV_VALUE_BRUSH && v.u.brush.kind == LNV_PAINT_LINEAR_GRADIENT && v.u.brush.stop_count == 2u);
            pk_close(&f);
            if (lnv_test_current_failed()) {
                printf("phase %d, step %d\n", phase, (int)step);
                return;
            }
        }
        LNV_CHECK(done && step > (phase == 0 ? 20 : 5));
    }
}

/* A class that begins with nothing, not even a font, can say what its children inherit. */
static void test_rules_inherited(void)
{
    static LnvStyleSetter s[1];
    static LnvStyleRule rule;
    PkUi f;
    RuLog_ log;
    LnvNode box, kid;
    LnvValue v;
    if (!ru_open_(&f, &log)) return;
    s[0].property = "fontSize";
    s[0].value = ru_float_(31.0f);
    rule.setters = s;
    rule.setter_count = 1u;
    box = ru_node_(&f, ru_class_(f.ui, "RuBox", "Node", &rule, 1u), lnv_ui_root(f.ui));
    LNV_CHECK(!lnv_uireg_class_has_prop_(f.ui, lnv_uireg_class_by_name_(f.ui, "RuBox")->slot, LNV_PROP_FONT_SIZE));
    kid = ru_node_(&f, LNV_WIDGET_TEXT, box);
    pk_step(&f);
    LNV_CHECK_OK(lnv_node_get(f.ui, kid, LNV_PROP_FONT_SIZE, &v));
    LNV_CHECK(v.u.f == 31.0f);
    LNV_CHECK(log.text[0] == '\0');
    pk_close(&f);
}

LNV_TEST_SUITE(ui_rules) = {
    {"ui.rules.follow_the_theme", test_rules_follow_the_theme},
    {"ui.rules.missing_token", test_rules_missing_token},
    {"ui.rules.theme_is_as_before", test_rules_theme_is_as_before},
    {"ui.rules.who_wins", test_rules_who_wins},
    {"ui.rules.against_the_builtin_theme", test_rules_against_the_builtin_theme},
    {"ui.rules.own_properties", test_rules_own_properties},
    {"ui.rules.inherited", test_rules_inherited},
    {"ui.rules.refused", test_rules_refused},
    {"ui.rules.strings_are_given_back", test_rules_strings_are_given_back},
    {"ui.rules.old_size", test_rules_old_size},
    {"ui.rules.out_of_memory", test_rules_out_of_memory},
};
LNV_TEST_SUITE_COUNT(ui_rules);
