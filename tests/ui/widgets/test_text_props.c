/*
 * letterSpacing, fontFeatures, fitMode and minFontSize (RFC-0038 §2, T5-OPUS-N).
 * SPDX-License-Identifier: MIT
 */
#include "lnv_test.h"
#include "test_feature_font.h"
#include "test_font_features_cases.h"
#include "lunivect/render2d.h"
#include "lunivect/ui.h"
#include "lunivect/ui_pro.h"
#include "ui_internal.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

typedef struct TpEnv_ {
    LnvTrackingAllocator tr;
    LnvContext *ctx;
    LnvTextEngine *te;
    LnvFontCollection *fc;
    uint8_t *ttf;
    LnvUi *ui;
    LnvNode col; /* a column whose children keep the width that they ask for */
    LnvUiHostServices host;
    LnvRect ime;
    float scale;
    int64_t t;
} TpEnv_;

static LnvResult tp_ime_(void *user, bool enabled, LnvRect caret)
{
    LNV_UNUSED(enabled);
    ((TpEnv_ *)user)->ime = caret;
    return LNV_OK;
}

static bool tp_init_(TpEnv_ *e, bool with_text)
{
    LnvContextDesc cd = lnv_context_desc_default();
    LnvUiDesc ud = lnv_ui_desc_default();
    memset(e, 0, sizeof(*e));
    e->scale = 1.0f;
    lnv_tracking_allocator_init(&e->tr, NULL);
    cd.allocator = &e->tr.iface;
    if (lnv_context_create(&cd, &e->ctx) != LNV_OK) return false;
    if (with_text) {
        LnvFontSource src;
        LnvFontCollectionDesc fcd = lnv_font_collection_desc_default();
        size_t size = 0u;
        memset(&src, 0, sizeof(src));
        if (lnv_text_engine_create(e->ctx, NULL, &e->te) != LNV_OK) return false;
        e->ttf = lnv_build_synth_features_ttf("LnvFeatures", &size);
        src.data = e->ttf;
        src.data_size = size;
        fcd.sources = &src;
        fcd.source_count = 1u;
        fcd.flags = LNV_FONT_COLLECTION_NO_SYSTEM;
        if (lnv_font_collection_create(e->te, &fcd, &e->fc) != LNV_OK) return false;
        ud.text = e->te;
        ud.fonts = e->fc;
    }
    e->host.size = (uint32_t)sizeof(e->host);
    e->host.user = e;
    e->host.set_text_input = tp_ime_;
    ud.host = &e->host;
    if (lnv_ui_create(e->ctx, &ud, &e->ui) != LNV_OK) return false;
    if (lnv_ui_register_builtin_widgets(e->ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED |
                                                   LNV_WIDGETS_PRO) != LNV_OK) return false;
    if (lnv_node_create(e->ui, LNV_WIDGET_COLUMN, &e->col) != LNV_OK) return false;
    LNV_CHECK_OK(lnv_node_set_enum(e->ui, e->col, LNV_PROP_CROSS_ALIGN, LNV_PROP_CROSS_ALIGN_START));
    LNV_CHECK_OK(lnv_node_append(e->ui, lnv_ui_root(e->ui), e->col));
    e->t = 10000000LL;
    return true;
}

static void tp_done_(TpEnv_ *e)
{
    LnvAllocStats st;
    memset(&st, 0, sizeof(st));
    lnv_ui_destroy(e->ui);
    lnv_font_collection_release(e->fc);
    lnv_text_engine_destroy(e->te);
    lnv_context_destroy(e->ctx);
    free(e->ttf);
    lnv_tracking_allocator_stats(&e->tr, &st);
    LNV_CHECK_EQ_U64(st.live_count, 0u);
    lnv_tracking_allocator_destroy(&e->tr);
}

static void tp_pump_dt_(TpEnv_ *e, int64_t dt)
{
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    e->t += dt;
    fi.width = 800.0f;
    fi.height = 600.0f;
    fi.content_scale = e->scale;
    fi.time_ns = e->t;
    LNV_CHECK_OK(lnv_ui_begin_frame(e->ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(e->ui));
}

static void tp_pump_(TpEnv_ *e) { tp_pump_dt_(e, 16000000LL); }

static LnvNode tp_add_(TpEnv_ *e, LnvWidgetClassId cls, LnvPropId text_prop, const char *text)
{
    LnvNode n = {0u};
    LNV_CHECK_OK(lnv_node_create(e->ui, cls, &n));
    if (text != NULL) LNV_CHECK_OK(lnv_node_set_string(e->ui, n, text_prop, text));
    LNV_CHECK_OK(lnv_node_append(e->ui, e->col, n));
    return n;
}

/* What the node asked for, before it was rounded to pixels. */
static LnvVec2 tp_measured_(const TpEnv_ *e, LnvNode node)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(e->ui, node);
    return n != NULL ? n->layout.measured.size : lnv_vec2(-1.0f, -1.0f);
}

static void tp_ptr_(TpEnv_ *e, LnvEventType type, float x, float y)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    e->t += 1000000LL;
    ev.timestamp_ns = e->t;
    ev.type = type;
    ev.u.pointer.pointer_id = 1u;
    ev.u.pointer.clicks = 1u;
    ev.u.pointer.x = x;
    ev.u.pointer.y = y;
    ev.u.pointer.button = type == LNV_EVENT_POINTER_MOVE ? LNV_BUTTON_NONE : LNV_BUTTON_LEFT;
    LNV_CHECK_OK(lnv_ui_push_event(e->ui, &ev));
}

static void tp_click_(TpEnv_ *e, float x, float y)
{
    tp_ptr_(e, LNV_EVENT_POINTER_MOVE, x, y);
    tp_ptr_(e, LNV_EVENT_POINTER_DOWN, x, y);
    tp_ptr_(e, LNV_EVENT_POINTER_UP, x, y);
    tp_pump_dt_(e, 1000000000LL); /* not a double click with the next one */
}

static void tp_key_(TpEnv_ *e, LnvKey key)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    e->t += 1000000LL;
    ev.timestamp_ns = e->t;
    ev.type = LNV_EVENT_KEY_DOWN;
    ev.u.key.key = key;
    LNV_CHECK_OK(lnv_ui_push_event(e->ui, &ev));
    ev.type = LNV_EVENT_KEY_UP;
    LNV_CHECK_OK(lnv_ui_push_event(e->ui, &ev));
    tp_pump_(e);
}

static uint32_t tp_caret_(const TpEnv_ *e, LnvNode node)
{
    LnvSemanticInfo si = lnv_semantic_info_init();
    LNV_CHECK_OK(lnv_ui_semantic_info(e->ui, lnv_semantic_id_node(node), &si));
    LNV_CHECK_EQ_U64(si.text_sel_start, si.text_sel_end);
    return si.text_sel_start;
}

/* ==== letterSpacing ========================================================================== */

/* It goes after every grapheme cluster, and nowhere in a script whose letters are joined. */
static void test_tp_letter_spacing_clusters(void)
{
    static const struct { const char *text; const char *features; int clusters; } cases[] = {
        {"abc", "", 3},
        {"a b", "", 3},
        {"e\xCC\x81x", "", 2},                                     /* e with a combining acute */
        {"\xD7\xA9\xD7\x9C\xD7\x95\xD7\x9D", "", 4},              /* Hebrew, right to left */
        {"\xD8\xB3\xD9\x84\xD8\xA7\xD9\x85", "", 0},              /* Arabic: joined */
        {"1\xEF\xB8\x8F\xE2\x83\xA3", "", 1},                      /* keycap 1 */
        {"\xE2\x9B\xB9\xEF\xB8\x8F\xE2\x80\x8D\xE2\x99\x80\xEF\xB8\x8F", "", 1}, /* two emoji and a joiner */
        {"fi", "liga=0", 2},
    };
    static const float spacings[] = {4.0f, 0.5f, -2.0f};
    TpEnv_ e;
    size_t i, k;
    LnvNode t;
    LNV_REQUIRE(tp_init_(&e, true));
    t = tp_add_(&e, LNV_WIDGET_TEXT, LNV_PROP_TEXT, "");
    for (i = 0u; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        float w0;
        LNV_CHECK_OK(lnv_node_set_string(e.ui, t, LNV_PROP_TEXT, cases[i].text));
        LNV_CHECK_OK(lnv_node_set_string(e.ui, t, LNV_PROP_FONT_FEATURES, cases[i].features));
        LNV_CHECK_OK(lnv_node_set_float(e.ui, t, LNV_PROP_LETTER_SPACING, 0.0f));
        tp_pump_(&e);
        w0 = tp_measured_(&e, t).x;
        LNV_CHECK(w0 > 5.0f);
        for (k = 0u; k < 3u; ++k) {
            LNV_CHECK_OK(lnv_node_set_float(e.ui, t, LNV_PROP_LETTER_SPACING, spacings[k]));
            tp_pump_(&e);
            LNV_CHECK_NEAR(tp_measured_(&e, t).x, w0 + (float)cases[i].clusters * spacings[k], 0.01f);
        }
    }
    LNV_CHECK_EQ_INT(lnv_node_set_float(e.ui, t, LNV_PROP_LETTER_SPACING, 100.5f), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_node_set_float(e.ui, t, LNV_PROP_LETTER_SPACING, -100.5f), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_node_set_float(e.ui, t, LNV_PROP_LETTER_SPACING, NAN), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_NEAR(lnv_node_get_float(e.ui, t, LNV_PROP_LETTER_SPACING), -2.0f, 1e-6f);
    tp_done_(&e);

    /* Without a text engine, the measurements are counted in code points. */
    LNV_REQUIRE(tp_init_(&e, false));
    t = tp_add_(&e, LNV_WIDGET_TEXT, LNV_PROP_TEXT, "abcd");
    LNV_CHECK_OK(lnv_node_set_float(e.ui, t, LNV_PROP_LETTER_SPACING, 3.0f));
    tp_pump_(&e);
    LNV_CHECK_NEAR(tp_measured_(&e, t).x, 4.0f * 14.0f * 0.55f + 12.0f, 0.01f);
    tp_done_(&e);
}

/* Every widget that draws text with the inherited font asks for more room. The path of each is in widget_*.c. */
static void test_tp_letter_spacing_every_widget(void)
{
    static const struct { LnvWidgetClassId cls; LnvPropId prop; } w[] = {
        {LNV_WIDGET_TEXT, LNV_PROP_TEXT},          {LNV_WIDGET_BUTTON, LNV_PROP_TEXT},
        {LNV_WIDGET_CHECK_BOX, LNV_PROP_TEXT},     {LNV_WIDGET_RADIO_BUTTON, LNV_PROP_TEXT},
        {LNV_WIDGET_SWITCH, LNV_PROP_TEXT},
    };
    int engine;
    for (engine = 0; engine < 2; ++engine) {
        TpEnv_ e;
        LnvNode n[5], rt = {0u};
        float before[6];
        size_t i;
        LnvRichTextSpan span;
        LNV_REQUIRE(tp_init_(&e, engine == 1));
        for (i = 0u; i < 5u; ++i) n[i] = tp_add_(&e, w[i].cls, w[i].prop, "abcd");
        memset(&span, 0, sizeof(span));
        span.text_utf8 = "abcd";
        span.text_len = 4u;
        rt = tp_add_(&e, LNV_WIDGET_RICH_TEXT, LNV_PROP_TEXT, NULL);
        LNV_CHECK_OK(lnv_rich_text_set_spans(e.ui, rt, &span, 1u));
        tp_pump_(&e);
        for (i = 0u; i < 5u; ++i) before[i] = tp_measured_(&e, n[i]).x;
        before[5] = tp_measured_(&e, rt).x;
        LNV_CHECK_OK(lnv_node_set_float(e.ui, e.col, LNV_PROP_LETTER_SPACING, 20.0f));
        tp_pump_(&e);
        for (i = 0u; i < 5u; ++i) LNV_CHECK_NEAR(tp_measured_(&e, n[i]).x, before[i] + 80.0f, 0.01f);
        LNV_CHECK_NEAR(tp_measured_(&e, rt).x, before[5] + (engine == 1 ? 80.0f : 0.0f), 0.01f); /* needs an engine */
        LNV_CHECK_OK(lnv_node_clear(e.ui, e.col, LNV_PROP_LETTER_SPACING));
        tp_pump_(&e);
        for (i = 0u; i < 5u; ++i) LNV_CHECK_NEAR(tp_measured_(&e, n[i]).x, before[i], 0.01f);
        LNV_CHECK_NEAR(tp_measured_(&e, rt).x, before[5], 0.01f);
        tp_done_(&e);
    }
}

/* The caret is where the text is drawn, and a click between two characters puts it there. */
static void test_tp_letter_spacing_caret_and_click(void)
{
    static const char text[] = "0123";
    static const LnvWidgetClassId cls[2] = {LNV_WIDGET_TEXT_FIELD, LNV_WIDGET_TEXT_AREA};
    int engine, c;
    for (engine = 0; engine < 2; ++engine) {
        for (c = 0; c < 2; ++c) {
            TpEnv_ e;
            LnvNode n;
            LnvRect at0;
            float x[5];
            uint32_t i;
            LNV_REQUIRE(tp_init_(&e, engine == 1));
            n = tp_add_(&e, cls[c], LNV_PROP_TEXT, text);
            LNV_CHECK_OK(lnv_node_set_length(e.ui, n, LNV_PROP_WIDTH, lnv_length_dp(400.0f)));
            LNV_CHECK_OK(lnv_node_set_length(e.ui, n, LNV_PROP_HEIGHT, lnv_length_dp(100.0f)));
            LNV_CHECK_OK(lnv_node_set_float(e.ui, n, LNV_PROP_FONT_SIZE, 20.0f));
            LNV_CHECK_OK(lnv_node_set_float(e.ui, n, LNV_PROP_LETTER_SPACING, 15.0f));
            LNV_CHECK_OK(lnv_node_set_string(e.ui, n, LNV_PROP_FONT_FEATURES, "tnum"));
            tp_pump_(&e);
            LNV_CHECK_OK(lnv_node_focus(e.ui, n, LNV_FOCUS_PROGRAM));
            tp_pump_(&e);
            tp_key_(&e, LNV_KEY_HOME);
            LNV_CHECK_EQ_U64(tp_caret_(&e, n), 0u);
            at0 = e.ime;
            x[0] = 0.0f;
            for (i = 1u; i <= 4u; ++i) {
                x[i] = x[i - 1u] + 15.0f + (engine == 1 ? 20.0f * (float)LNV_FEATFONT_TNUM_ADV / 1000.0f : 20.0f * 0.55f);
                tp_key_(&e, LNV_KEY_RIGHT);
                LNV_CHECK_EQ_U64(tp_caret_(&e, n), i);
                LNV_CHECK_NEAR(e.ime.x - at0.x, x[i], 0.05f);
            }
            for (i = 0u; i <= 4u; ++i) {
                float y = at0.y + at0.h * 0.5f;
                tp_click_(&e, at0.x + x[i] + 2.0f, y);
                LNV_CHECK_EQ_U64(tp_caret_(&e, n), i);
                LNV_CHECK_NEAR(e.ime.x - at0.x, x[i], 0.05f);
                if (i > 0u) {
                    tp_click_(&e, at0.x + x[i] - 2.0f, y);
                    LNV_CHECK_EQ_U64(tp_caret_(&e, n), i);
                }
            }
            tp_done_(&e);
        }
    }
}

/* Text that wraps breaks where the wider lines are full, and rectangles of a range are those of the wider text. */
static void test_tp_letter_spacing_wraps_and_rects(void)
{
    TpEnv_ e;
    LnvNode ta, rt;
    LnvRichTextSpan span;
    LnvRect r[4];
    uint32_t total = 0u, lo = 0u, hi = 0u;
    LNV_REQUIRE(tp_init_(&e, true));
    ta = tp_add_(&e, LNV_WIDGET_TEXT_AREA, LNV_PROP_TEXT, "00 00 00 00");
    LNV_CHECK_OK(lnv_node_set_length(e.ui, ta, LNV_PROP_WIDTH, lnv_length_dp(200.0f)));
    LNV_CHECK_OK(lnv_node_set_length(e.ui, ta, LNV_PROP_HEIGHT, lnv_length_dp(200.0f)));
    memset(&span, 0, sizeof(span));
    span.text_utf8 = "0000";
    span.text_len = 4u;
    rt = tp_add_(&e, LNV_WIDGET_RICH_TEXT, LNV_PROP_TEXT, NULL);
    LNV_CHECK_OK(lnv_rich_text_set_spans(e.ui, rt, &span, 1u));
    LNV_CHECK_OK(lnv_node_set_bool(e.ui, rt, LNV_PROP_SELECTABLE, true));
    tp_pump_(&e);
    LNV_CHECK_OK(lnv_ui_semantic_text_unit_range(e.ui, lnv_semantic_id_node(ta), 0u, 0u, &lo, &hi));
    LNV_CHECK_EQ_U64(hi, 11u);
    LNV_CHECK_OK(lnv_node_set_float(e.ui, e.col, LNV_PROP_LETTER_SPACING, 20.0f));
    tp_pump_(&e);
    LNV_CHECK_OK(lnv_ui_semantic_text_unit_range(e.ui, lnv_semantic_id_node(ta), 0u, 0u, &lo, &hi));
    LNV_CHECK_EQ_U64(lo, 0u);
    LNV_CHECK_EQ_U64(hi, 6u); /* "00 00 " */
    memset(r, 0, sizeof(r));
    LNV_CHECK_OK(lnv_ui_semantic_text_rects(e.ui, lnv_semantic_id_node(ta), 0u, 2u, r, 4u, &total));
    LNV_CHECK_EQ_U64(total, 1u);
    LNV_CHECK_NEAR(r[0].w, 2.0f * (14.0f * 0.46f + 20.0f), 0.05f);
    LNV_CHECK_OK(lnv_ui_semantic_text_rects(e.ui, lnv_semantic_id_node(rt), 0u, 2u, r, 4u, &total));
    LNV_CHECK_EQ_U64(total, 1u);
    LNV_CHECK_NEAR(r[0].w, 2.0f * (14.0f * 0.46f + 20.0f), 0.05f);
    tp_done_(&e);
}

/* ==== fontFeatures =========================================================================== */

static float tp_digit_width_(TpEnv_ *e, LnvNode t, char digit)
{
    char s[2];
    s[0] = digit;
    s[1] = '\0';
    LNV_CHECK_OK(lnv_node_set_string(e->ui, t, LNV_PROP_TEXT, s));
    tp_pump_(e);
    return tp_measured_(e, t).x;
}

static void test_tp_features_tnum(void)
{
    TpEnv_ e;
    LnvNode t;
    char d;
    LNV_REQUIRE(tp_init_(&e, true));
    t = tp_add_(&e, LNV_WIDGET_TEXT, LNV_PROP_TEXT, "");
    LNV_CHECK_OK(lnv_node_set_float(e.ui, t, LNV_PROP_FONT_SIZE, 100.0f));
    LNV_CHECK_NEAR(tp_digit_width_(&e, t, '1'), 26.0f, 0.01f);
    LNV_CHECK_NEAR(tp_digit_width_(&e, t, '8'), 62.0f, 0.01f);
    LNV_CHECK_OK(lnv_node_set_string(e.ui, t, LNV_PROP_FONT_FEATURES, " tnum "));
    for (d = '0'; d <= '9'; ++d) LNV_CHECK_NEAR(tp_digit_width_(&e, t, d), 64.0f, 0.01f);
    /* The value picks one of several forms; of two with the same name the later one counts. */
    LNV_CHECK_OK(lnv_node_set_string(e.ui, t, LNV_PROP_TEXT, "a"));
    LNV_CHECK_OK(lnv_node_set_string(e.ui, t, LNV_PROP_FONT_FEATURES, "ss01"));
    tp_pump_(&e);
    LNV_CHECK_NEAR(tp_measured_(&e, t).x, 70.0f, 0.01f);
    LNV_CHECK_OK(lnv_node_set_string(e.ui, t, LNV_PROP_FONT_FEATURES, "ss01=1,ss01=2"));
    tp_pump_(&e);
    LNV_CHECK_NEAR(tp_measured_(&e, t).x, 90.0f, 0.01f);
    LNV_CHECK_OK(lnv_node_set_string(e.ui, t, LNV_PROP_FONT_FEATURES, "ss01=2,ss01=0"));
    tp_pump_(&e);
    LNV_CHECK_NEAR(tp_measured_(&e, t).x, 59.3f, 0.01f);
    tp_done_(&e);
}

/* A mistake leaves the property as it is. */
static void test_tp_features_mistakes(void)
{
    TpEnv_ e;
    LnvNode t;
    LnvValue v;
    size_t i;
    LNV_REQUIRE(tp_init_(&e, true));
    t = tp_add_(&e, LNV_WIDGET_TEXT, LNV_PROP_TEXT, "1");
    LNV_CHECK_OK(lnv_node_set_float(e.ui, t, LNV_PROP_FONT_SIZE, 100.0f));
    for (i = 0u; i < LNV_FONT_FEATURES_CASE_COUNT_; ++i) {
        const LnvFontFeaturesCase_ *c = &lnv_font_features_cases_[i];
        LnvResult r;
        LNV_CHECK_OK(lnv_node_set_string(e.ui, t, LNV_PROP_FONT_FEATURES, "tnum"));
        r = lnv_node_set_string(e.ui, t, LNV_PROP_FONT_FEATURES, c->text);
        if (r != (c->count < 0 ? LNV_ERR_INVALID_ARGUMENT : LNV_OK)) {
            lnv_test_failf(__FILE__, __LINE__, "\"%s\": result %d", c->text, (int)r);
        }
        tp_pump_(&e);
        if (c->count < 0) {
            LNV_CHECK_OK(lnv_node_get(e.ui, t, LNV_PROP_FONT_FEATURES, &v));
            LNV_CHECK(v.u.str.len == 4u && memcmp(v.u.str.ptr, "tnum", 4u) == 0);
            LNV_CHECK_NEAR(tp_measured_(&e, t).x, 64.0f, 0.01f);
        } else {
            LnvUiTextExtView_ view;
            lnv_uitext_ext_view_(e.ui, lnv_ui_get_node_(e.ui, t), &view);
            LNV_CHECK_EQ_U64(view.feature_count, (uint32_t)c->count);
            LNV_CHECK(view.feature_count == 0u || view.features[view.feature_count - 1u].value != 0u ||
                      strstr(c->text, "=0") == c->text + strlen(c->text) - 2u);
        }
    }
    /* A zero byte is not a space. */
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_STRING;
    v.u.str.ptr = "tnum\0";
    v.u.str.len = 5u;
    LNV_CHECK_EQ_INT(lnv_node_set(e.ui, t, LNV_PROP_FONT_FEATURES, &v), LNV_ERR_INVALID_ARGUMENT);
    tp_done_(&e);
}

typedef struct TpChange_ {
    int spacing, features;
    float old_spacing;
    char old_features[16];
} TpChange_;

static void tp_changed_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    const LnvValueChangedEventArgs *a = (const LnvValueChangedEventArgs *)ev->args;
    TpChange_ *c = (TpChange_ *)user;
    LNV_UNUSED(ui);
    if (a->property == LNV_PROP_LETTER_SPACING) {
        c->spacing++;
        c->old_spacing = a->old_value.u.f;
    } else if (a->property == LNV_PROP_FONT_FEATURES) {
        size_t len = a->old_value.u.str.len < 15u ? a->old_value.u.str.len : 15u;
        c->features++;
        if (len > 0u) memcpy(c->old_features, a->old_value.u.str.ptr, len);
        c->old_features[len] = '\0';
    }
}

/* Both are inherited one by one; a value on a child replaces the inherited one, also the empty string. */
static void test_tp_inherit_and_replace(void)
{
    TpEnv_ e;
    LnvNode row, t, other;
    TpChange_ c;
    LNV_REQUIRE(tp_init_(&e, true));
    memset(&c, 0, sizeof(c));
    row = tp_add_(&e, LNV_WIDGET_ROW, LNV_PROP_TEXT, NULL);
    other = tp_add_(&e, LNV_WIDGET_ROW, LNV_PROP_TEXT, NULL);
    LNV_CHECK_OK(lnv_node_create(e.ui, LNV_WIDGET_TEXT, &t));
    LNV_CHECK_OK(lnv_node_set_string(e.ui, t, LNV_PROP_TEXT, "11"));
    LNV_CHECK_OK(lnv_node_append(e.ui, row, t));
    LNV_CHECK_OK(lnv_node_on(e.ui, t, LNV_UI_EVENT_PROPERTY_CHANGED, 0u, tp_changed_, &c, NULL));
    LNV_CHECK_OK(lnv_node_set_float(e.ui, e.col, LNV_PROP_FONT_SIZE, 100.0f));
    tp_pump_(&e);
    LNV_CHECK_NEAR(tp_measured_(&e, t).x, 52.0f, 0.01f);
    memset(&c, 0, sizeof(c));

    LNV_CHECK_OK(lnv_node_set_float(e.ui, e.col, LNV_PROP_LETTER_SPACING, 5.0f));
    LNV_CHECK_OK(lnv_node_set_string(e.ui, row, LNV_PROP_FONT_FEATURES, "tnum"));
    tp_pump_(&e);
    LNV_CHECK_NEAR(tp_measured_(&e, t).x, 138.0f, 0.01f);
    LNV_CHECK_NEAR(lnv_node_get_float(e.ui, t, LNV_PROP_LETTER_SPACING), 5.0f, 1e-6f);
    LNV_CHECK_EQ_INT(c.spacing, 1);
    LNV_CHECK_EQ_INT(c.features, 1);
    LNV_CHECK_NEAR(c.old_spacing, 0.0f, 1e-6f);
    LNV_CHECK(c.old_features[0] == '\0');

    /* Only one of the two changes. */
    LNV_CHECK_OK(lnv_node_set_float(e.ui, e.col, LNV_PROP_LETTER_SPACING, 7.0f));
    tp_pump_(&e);
    LNV_CHECK_NEAR(tp_measured_(&e, t).x, 142.0f, 0.01f);
    LNV_CHECK_EQ_INT(c.spacing, 2);
    LNV_CHECK_EQ_INT(c.features, 1);
    LNV_CHECK_NEAR(c.old_spacing, 5.0f, 1e-6f);

    LNV_CHECK_OK(lnv_node_set_string(e.ui, t, LNV_PROP_FONT_FEATURES, ""));
    tp_pump_(&e);
    LNV_CHECK_NEAR(tp_measured_(&e, t).x, 66.0f, 0.01f);
    LNV_CHECK_EQ_INT(c.features, 2);
    LNV_CHECK(strcmp(c.old_features, "tnum") == 0);
    LNV_CHECK_OK(lnv_node_set_float(e.ui, t, LNV_PROP_LETTER_SPACING, 0.0f));
    tp_pump_(&e);
    LNV_CHECK_NEAR(tp_measured_(&e, t).x, 52.0f, 0.01f);
    LNV_CHECK_OK(lnv_node_set_string(e.ui, t, LNV_PROP_FONT_FEATURES, "ss01=2")); /* does not add to "tnum" */
    tp_pump_(&e);
    LNV_CHECK_NEAR(tp_measured_(&e, t).x, 52.0f, 0.01f);
    LNV_CHECK_OK(lnv_node_clear(e.ui, t, LNV_PROP_FONT_FEATURES));
    LNV_CHECK_OK(lnv_node_clear(e.ui, t, LNV_PROP_LETTER_SPACING));
    tp_pump_(&e);
    LNV_CHECK_NEAR(tp_measured_(&e, t).x, 142.0f, 0.01f);

    /* To another parent. */
    LNV_CHECK_OK(lnv_node_detach(e.ui, t));
    LNV_CHECK_OK(lnv_node_append(e.ui, other, t));
    tp_pump_(&e);
    LNV_CHECK_NEAR(tp_measured_(&e, t).x, 66.0f, 0.01f);
    tp_done_(&e);
}

/* From a style, with a transition. */
static void test_tp_style_and_animation(void)
{
    TpEnv_ e;
    LnvNode t;
    LnvStyleSetter set[2];
    LnvStyleRule rule;
    LnvThemeDesc td = lnv_theme_desc_default();
    LnvTheme *th = NULL;
    LnvValue to;
    float mid;
    LNV_REQUIRE(tp_init_(&e, true));
    memset(set, 0, sizeof(set));
    memset(&rule, 0, sizeof(rule));
    set[0].property = "letterSpacing";
    set[0].value.type = LNV_VALUE_FLOAT;
    set[0].value.u.f = 10.0f;
    set[1].property = "fontFeatures";
    set[1].value.type = LNV_VALUE_STRING;
    set[1].value.u.str.ptr = "tnum";
    set[1].value.u.str.len = 4u;
    rule.widget = "Text";
    rule.style_class = "time";
    rule.setters = set;
    rule.setter_count = 2u;
    td.rules = &rule;
    td.rule_count = 1u;
    LNV_REQUIRE(lnv_theme_create(e.ctx, &td, &th) == LNV_OK);
    LNV_CHECK_OK(lnv_ui_set_theme(e.ui, th));
    lnv_theme_release(th);
    t = tp_add_(&e, LNV_WIDGET_TEXT, LNV_PROP_TEXT, "1");
    LNV_CHECK_OK(lnv_node_set_float(e.ui, t, LNV_PROP_FONT_SIZE, 100.0f));
    tp_pump_(&e);
    LNV_CHECK_NEAR(tp_measured_(&e, t).x, 26.0f, 0.01f);
    LNV_CHECK_OK(lnv_node_add_class(e.ui, t, "time"));
    tp_pump_(&e);
    LNV_CHECK_NEAR(tp_measured_(&e, t).x, 74.0f, 0.01f);

    memset(&to, 0, sizeof(to));
    to.type = LNV_VALUE_FLOAT;
    to.u.f = 30.0f;
    LNV_CHECK_OK(lnv_node_animate_to(e.ui, t, LNV_PROP_LETTER_SPACING, &to, 160 * LNV_NS_PER_MS,
                                     lnv_easing_preset(LNV_EASE_LINEAR), NULL));
    tp_pump_(&e);
    tp_pump_dt_(&e, 80 * LNV_NS_PER_MS);
    mid = tp_measured_(&e, t).x;
    LNV_CHECK(mid > 76.0f && mid < 92.0f);
    tp_done_(&e);
}

/* ==== Where the values are kept ============================================================== */

static uint32_t tp_live_entries_(const TpEnv_ *e)
{
    const LnvUiTextExtTable_ *t = &e->ui->text_exts;
    uint32_t i, live = 0u;
    for (i = 1u; i < t->count; ++i) live += t->entries[i].refcount > 0u ? 1u : 0u;
    return live;
}

/* Nothing is allocated before the first value, nodes with the same pair share an entry, and the entries go with the
 * nodes. The list of features is read once for each string, not once for each node or frame. */
static void test_tp_shared_entries(void)
{
    enum { N = 300 };
    TpEnv_ e;
    LnvNode n[N];
    uint32_t i, parses;
    LNV_CHECK_EQ_U64(sizeof(LnvUiNode_), sizeof(void *) == 8u ? 328u : sizeof(LnvUiNode_)); /* as before */
    LNV_REQUIRE(tp_init_(&e, true));
    for (i = 0u; i < N; ++i) n[i] = tp_add_(&e, LNV_WIDGET_TEXT, LNV_PROP_TEXT, "1");
    tp_pump_(&e);
    LNV_CHECK(e.ui->text_exts.entries == NULL);

    LNV_CHECK_OK(lnv_node_set_string(e.ui, e.col, LNV_PROP_FONT_FEATURES, "tnum, ss01=2"));
    tp_pump_(&e);
    LNV_CHECK_EQ_U64(tp_live_entries_(&e), 1u);
    LNV_CHECK_EQ_U64(e.ui->text_exts.parses_for_test, 1u);
    for (i = 0u; i < N; ++i) LNV_CHECK_OK(lnv_node_set_float(e.ui, n[i], LNV_PROP_LETTER_SPACING, 0.25f * (float)(i % 50u)));
    tp_pump_(&e);
    LNV_CHECK_EQ_U64(tp_live_entries_(&e), 50u);
    LNV_CHECK_EQ_U64(e.ui->text_exts.parses_for_test, 1u);
    for (i = 0u; i < N; ++i) {
        LNV_CHECK_NEAR(tp_measured_(&e, n[i]).x, 14.0f * 0.64f + 0.25f * (float)(i % 50u), 0.01f);
    }
    /* All different, many of them in entries that were free. */
    for (i = 0u; i < N; ++i) LNV_CHECK_OK(lnv_node_set_float(e.ui, n[i], LNV_PROP_LETTER_SPACING, 40.0f - 0.1f * (float)i));
    tp_pump_(&e);
    LNV_CHECK_EQ_U64(tp_live_entries_(&e), N + 1u);
    for (i = 0u; i < N; ++i) LNV_CHECK_NEAR(tp_measured_(&e, n[i]).x, 14.0f * 0.64f + 40.0f - 0.1f * (float)i, 0.01f);
    parses = e.ui->text_exts.parses_for_test;
    for (i = 0u; i < 10u; ++i) tp_pump_(&e);
    LNV_CHECK_EQ_U64(e.ui->text_exts.parses_for_test, parses);
    LNV_CHECK_EQ_U64(parses, 1u);
    /* Entries that nobody has are used again. */
    for (i = 0u; i < N; ++i) LNV_CHECK_OK(lnv_node_set_float(e.ui, n[i], LNV_PROP_LETTER_SPACING, 60.0f - 0.03f * (float)i));
    tp_pump_(&e);
    LNV_CHECK_EQ_U64(tp_live_entries_(&e), N + 1u);
    LNV_CHECK(e.ui->text_exts.count <= N + 60u);
    for (i = 0u; i < N; ++i) lnv_node_destroy(e.ui, n[i]);
    LNV_CHECK_OK(lnv_node_clear(e.ui, e.col, LNV_PROP_FONT_FEATURES));
    tp_pump_(&e);
    LNV_CHECK_EQ_U64(tp_live_entries_(&e), 0u);
    tp_done_(&e);
}

/* Without memory for an entry the text is still laid out with the values that the properties have. */
static void test_tp_out_of_memory(void)
{
    int64_t k;
    bool lost = false;
    for (k = 0; k < 40; ++k) {
        TpEnv_ e;
        LnvNode t;
        LnvValue v;
        float spacing, digit;
        LNV_REQUIRE(tp_init_(&e, true));
        t = tp_add_(&e, LNV_WIDGET_TEXT, LNV_PROP_TEXT, "11");
        tp_pump_(&e);
        lnv_tracking_allocator_fail_after(&e.tr, k);
        (void)lnv_node_set_float(e.ui, e.col, LNV_PROP_LETTER_SPACING, 3.0f);
        (void)lnv_node_set_string(e.ui, t, LNV_PROP_FONT_FEATURES, "tnum,ss01=2");
        lnv_tracking_allocator_fail_after(&e.tr, -1);
        lost = lost || lnv_ui_get_node_(e.ui, t)->layout_cache.text_ext == LNV_UI_TEXT_EXT_LOST;
        tp_pump_(&e);
        spacing = lnv_node_get_float(e.ui, t, LNV_PROP_LETTER_SPACING);
        LNV_CHECK_OK(lnv_node_get(e.ui, t, LNV_PROP_FONT_FEATURES, &v));
        digit = 14.0f * (v.u.str.len > 0u ? 0.64f : 0.26f);
        LNV_CHECK_NEAR(tp_measured_(&e, t).x, 2.0f * (digit + spacing), 0.01f);
        /* And again as soon as there is memory. */
        LNV_CHECK_OK(lnv_node_set_float(e.ui, e.col, LNV_PROP_LETTER_SPACING, 5.0f));
        LNV_CHECK_OK(lnv_node_set_string(e.ui, t, LNV_PROP_FONT_FEATURES, "tnum"));
        tp_pump_(&e);
        LNV_CHECK(lnv_ui_get_node_(e.ui, t)->layout_cache.text_ext != LNV_UI_TEXT_EXT_LOST);
        LNV_CHECK_NEAR(tp_measured_(&e, t).x, 2.0f * (14.0f * 0.64f + 5.0f), 0.01f);
        tp_done_(&e);
    }
    LNV_CHECK(lost);
}

/* There are fewer than 65535 entries. Whoever comes too late has none, and is laid out with the values of the properties. */
static void test_tp_table_full(void)
{
    TpEnv_ e;
    LnvNode t;
    uint32_t count = 0u, i;
    float s;
    LNV_REQUIRE(tp_init_(&e, true));
    t = tp_add_(&e, LNV_WIDGET_TEXT, LNV_PROP_TEXT, "11");
    while (count < 70000u && lnv_uitext_ext_acquire_(e.ui, 1.0f + 0.001f * (float)count, 0u) != LNV_UI_TEXT_EXT_LOST) count++;
    LNV_CHECK_EQ_U64(count, 65534u);
    for (s = -3.0f; s < 0.0f; s += 1.0f) { /* one after the other, and none is taken for another */
        LNV_CHECK_OK(lnv_node_set_float(e.ui, t, LNV_PROP_LETTER_SPACING, s));
        tp_pump_(&e);
        LNV_CHECK_EQ_U64(lnv_ui_get_node_(e.ui, t)->layout_cache.text_ext, LNV_UI_TEXT_EXT_LOST);
        LNV_CHECK_NEAR(tp_measured_(&e, t).x, 2.0f * (14.0f * 0.26f + s), 0.01f);
    }
    LNV_CHECK_OK(lnv_node_set_string(e.ui, t, LNV_PROP_FONT_FEATURES, "tnum"));
    tp_pump_(&e);
    LNV_CHECK_NEAR(tp_measured_(&e, t).x, 2.0f * (14.0f * 0.64f - 1.0f), 0.01f);
    LNV_CHECK_OK(lnv_node_clear(e.ui, t, LNV_PROP_FONT_FEATURES));
    for (i = 0u; i < 65534u; ++i) lnv_uitext_ext_release_(e.ui, (uint16_t)(i + 1u));
    LNV_CHECK_OK(lnv_node_set_float(e.ui, t, LNV_PROP_LETTER_SPACING, 9.0f));
    tp_pump_(&e);
    LNV_CHECK(lnv_ui_get_node_(e.ui, t)->layout_cache.text_ext != LNV_UI_TEXT_EXT_LOST);
    LNV_CHECK_NEAR(tp_measured_(&e, t).x, 2.0f * (14.0f * 0.26f + 9.0f), 0.01f);
    tp_done_(&e);
}

/* The largest and the smallest spacing, where characters lie on top of each other or run backwards. */
static void test_tp_extreme_spacing(void)
{
    static const LnvWidgetClassId cls[] = {LNV_WIDGET_TEXT, LNV_WIDGET_BUTTON, LNV_WIDGET_TEXT_FIELD, LNV_WIDGET_TEXT_AREA};
    int engine;
    for (engine = 0; engine < 2; ++engine) {
        TpEnv_ e;
        LnvNode n[4], rt;
        LnvRichTextSpan span;
        uint32_t i, k;
        LNV_REQUIRE(tp_init_(&e, engine == 1));
        for (i = 0u; i < 4u; ++i) {
            n[i] = tp_add_(&e, cls[i], LNV_PROP_TEXT, "ab cd fi\n\xD7\xA9\xD7\x9C 12");
            LNV_CHECK_OK(lnv_node_set_length(e.ui, n[i], LNV_PROP_WIDTH, lnv_length_dp(90.0f)));
        }
        memset(&span, 0, sizeof(span));
        span.text_utf8 = "ab cd fi 12";
        span.text_len = 11u;
        rt = tp_add_(&e, LNV_WIDGET_RICH_TEXT, LNV_PROP_TEXT, NULL);
        LNV_CHECK_OK(lnv_rich_text_set_spans(e.ui, rt, &span, 1u));
        for (k = 0u; k < 4u; ++k) {
            static const float s[4] = {-100.0f, 100.0f, -8.0f, -7.7f};
            LNV_CHECK_OK(lnv_node_set_float(e.ui, e.col, LNV_PROP_LETTER_SPACING, s[k]));
            tp_pump_(&e);
            for (i = 0u; i < 5u; ++i) {
                LnvNode node = i < 4u ? n[i] : rt;
                LnvRect b = lnv_node_window_bounds(e.ui, node);
                LnvRect r[8];
                LnvVec2 m = tp_measured_(&e, node);
                uint32_t total = 0u, off = 0u;
                float x;
                LNV_CHECK(m.x >= 0.0f && m.y >= 0.0f && isfinite(m.x) && isfinite(m.y));
                (void)lnv_ui_semantic_text_rects(e.ui, lnv_semantic_id_node(node), 0u, 8u, r, 8u, &total);
                for (x = -20.0f; x < 120.0f; x += 13.0f) {
                    (void)lnv_ui_semantic_text_hit_test(e.ui, lnv_semantic_id_node(node), lnv_vec2(b.x + x, b.y + 5.0f), &off);
                    LNV_CHECK(off <= 16u);
                }
                if (i >= 2u) {
                    tp_click_(&e, b.x + 30.0f, b.y + 8.0f);
                    tp_key_(&e, LNV_KEY_END);
                    tp_key_(&e, LNV_KEY_LEFT);
                    tp_key_(&e, LNV_KEY_DOWN);
                }
            }
        }
        tp_done_(&e);
    }
}

LNV_TEST_SUITE(ui_text_props) = {
    {"ui.text.letter_spacing_clusters", test_tp_letter_spacing_clusters},
    {"ui.text.letter_spacing_every_widget", test_tp_letter_spacing_every_widget},
    {"ui.text.letter_spacing_caret_and_click", test_tp_letter_spacing_caret_and_click},
    {"ui.text.letter_spacing_wraps_and_rects", test_tp_letter_spacing_wraps_and_rects},
    {"ui.text.features_tnum", test_tp_features_tnum},
    {"ui.text.features_mistakes", test_tp_features_mistakes},
    {"ui.text.inherit_and_replace", test_tp_inherit_and_replace},
    {"ui.text.style_and_animation", test_tp_style_and_animation},
    {"ui.text.shared_entries", test_tp_shared_entries},
    {"ui.text.out_of_memory", test_tp_out_of_memory},
    {"ui.text.table_full", test_tp_table_full},
    {"ui.text.extreme_spacing", test_tp_extreme_spacing},
};
LNV_TEST_SUITE_COUNT(ui_text_props);
