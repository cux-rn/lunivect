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
#include "lunivect/ui_workbench.h"
#include "ui_internal.h"

#include <math.h>
#include <stdio.h>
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
    LnvGpuDevice *dev; /* only for pictures */
    LnvRender2D *r2d;
    LnvUiHostServices host;
    LnvRect ime;
    bool ime_on;
    float scale;
    int64_t t;
} TpEnv_;

static LnvResult tp_ime_(void *user, bool enabled, LnvRect caret)
{
    ((TpEnv_ *)user)->ime_on = enabled;
    ((TpEnv_ *)user)->ime = caret;
    return LNV_OK;
}

static bool tp_init_ex_(TpEnv_ *e, bool with_text, bool with_gpu)
{
    LnvContextDesc cd = lnv_context_desc_default();
    LnvUiDesc ud = lnv_ui_desc_default();
    memset(e, 0, sizeof(*e));
    e->scale = 1.0f;
    lnv_tracking_allocator_init(&e->tr, NULL);
    cd.allocator = &e->tr.iface;
    if (lnv_context_create(&cd, &e->ctx) != LNV_OK) return false;
    if (with_gpu) {
        LnvGpuDeviceDesc dd = lnv_gpu_device_desc_default();
#if defined(__APPLE__) || defined(__ANDROID__)
        dd.flags = 0u;
#else
        dd.flags = LNV_GPU_DEVICE_SOFTWARE;
#endif
        if (lnv_gpu_device_create(e->ctx, &dd, &e->dev) != LNV_OK) {
            lnv_context_destroy(e->ctx);
            lnv_tracking_allocator_destroy(&e->tr);
            return false;
        }
        if (lnv_render2d_create(e->dev, NULL, &e->r2d) != LNV_OK) return false;
        ud.render2d = e->r2d;
    }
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

static bool tp_init_(TpEnv_ *e, bool with_text) { return tp_init_ex_(e, with_text, false); }

static void tp_done_(TpEnv_ *e)
{
    LnvAllocStats st;
    memset(&st, 0, sizeof(st));
    lnv_ui_destroy(e->ui);
    lnv_font_collection_release(e->fc);
    lnv_text_engine_destroy(e->te);
    if (e->r2d != NULL) lnv_render2d_destroy(e->r2d);
    if (e->dev != NULL) lnv_gpu_device_destroy(e->dev);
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

static void tp_size_(TpEnv_ *e, LnvNode n, float w, float h)
{
    LNV_CHECK_OK(lnv_node_set_length(e->ui, n, LNV_PROP_WIDTH, lnv_length_dp(w)));
    LNV_CHECK_OK(lnv_node_set_length(e->ui, n, LNV_PROP_HEIGHT, lnv_length_dp(h)));
}

static LnvResult tp_thickness_(LnvUi *ui, LnvNode n, LnvPropId prop, LnvThickness t)
{
    LnvValue v;
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_THICKNESS;
    v.u.thickness = t;
    return lnv_node_set(ui, n, prop, &v);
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

/* ==== In pictures ============================================================================ */

#define TP_SHOT_W_ 320u
#define TP_SHOT_H_ 160u
#define TP_SHOT_PITCH_ (TP_SHOT_W_ * 4u) /* a multiple of 256 */

static bool tp_shot_(TpEnv_ *e, uint8_t *out)
{
    LnvGpuTextureDesc td;
    LnvGpuBufferDesc bd;
    LnvGpuTexture tex = {0u};
    LnvGpuBuffer rb = {0u};
    LnvRender2DTarget rt;
    LnvCanvas *canvas = NULL;
    LnvGpuCommandBuffer *cmd = NULL;
    LnvGpuTextureRegion reg;
    bool ok;
    memset(&td, 0, sizeof(td));
    td.size = (uint32_t)sizeof(td);
    td.width = TP_SHOT_W_;
    td.height = TP_SHOT_H_;
    td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_COPY_SRC;
    memset(&bd, 0, sizeof(bd));
    bd.size = (uint32_t)sizeof(bd);
    bd.byte_size = (uint64_t)TP_SHOT_PITCH_ * TP_SHOT_H_;
    bd.usage = LNV_GPU_BUFFER_COPY_DST;
    bd.memory = LNV_GPU_MEMORY_READBACK;
    memset(&rt, 0, sizeof(rt));
    memset(&reg, 0, sizeof(reg));
    reg.width = TP_SHOT_W_;
    reg.height = TP_SHOT_H_;
    ok = lnv_gpu_texture_create(e->dev, &td, NULL, &tex) == LNV_OK && lnv_gpu_buffer_create(e->dev, &bd, NULL, &rb) == LNV_OK &&
         lnv_gpu_begin_frame(e->dev, NULL) == LNV_OK;
    rt.size = (uint32_t)sizeof(rt);
    rt.texture = tex;
    rt.load = LNV_GPU_LOAD_CLEAR;
    rt.clear_color = lnv_color8(128u, 128u, 128u, 255u);
    rt.content_scale = 1.0f;
    rt.time_ns = e->t;
    ok = ok && lnv_render2d_begin(e->r2d, &rt, &canvas) == LNV_OK;
    ok = ok && lnv_ui_draw(e->ui, canvas) == LNV_OK && lnv_canvas_error(canvas) == LNV_OK;
    ok = ok && lnv_render2d_end(e->r2d, canvas, NULL) == LNV_OK && lnv_gpu_acquire_command_buffer(e->dev, &cmd) == LNV_OK;
    if (ok) lnv_gpu_cmd_copy_texture_to_buffer(cmd, tex, &reg, rb, 0u, TP_SHOT_PITCH_);
    ok = ok && lnv_gpu_submit(e->dev, cmd) == LNV_OK && lnv_gpu_end_frame(e->dev) == LNV_OK && lnv_gpu_wait_idle(e->dev) == LNV_OK;
    ok = ok && lnv_gpu_buffer_read(e->dev, rb, 0u, out, (uint64_t)TP_SHOT_PITCH_ * TP_SHOT_H_) == LNV_OK;
    lnv_gpu_buffer_destroy(e->dev, rb);
    lnv_gpu_texture_destroy(e->dev, tex);
    return ok;
}

static int tp_largest_difference_(const uint8_t *a, const uint8_t *b, size_t count)
{
    int most = 0;
    size_t i;
    for (i = 0u; i < count; ++i) {
        const int d = abs((int)a[i] - (int)b[i]);
        if (d > most) most = d;
    }
    return most;
}

static uint32_t tp_pg_count_(const LnvPropertySource *s) { LNV_UNUSED(s); return 2u; }

static LnvResult tp_pg_describe_(const LnvPropertySource *s, uint32_t index, LnvPropertyEntry *out)
{
    LNV_UNUSED(s);
    *out = lnv_property_entry_default();
    out->id = index + 1u;
    out->name_utf8 = index == 0u ? "a longer name 1" : "b";
    out->type = LNV_VALUE_STRING;
    return LNV_OK;
}

static LnvResult tp_pg_get_(const LnvPropertySource *s, uint32_t id, LnvValue *out)
{
    LNV_UNUSED(s);
    memset(out, 0, sizeof(*out));
    out->type = LNV_VALUE_STRING;
    out->u.str.ptr = id == 1u ? "111" : "x";
    out->u.str.len = strlen(out->u.str.ptr);
    return LNV_OK;
}

static LnvResult tp_pg_set_(LnvPropertySource *s, uint32_t id, const LnvValue *v)
{
    LNV_UNUSED(s);
    LNV_UNUSED(id);
    LNV_UNUSED(v);
    return LNV_OK;
}

static const LnvPropertySourceVtbl tp_pg_vtbl_ = {
    (uint32_t)sizeof(LnvPropertySourceVtbl), tp_pg_count_, tp_pg_describe_, tp_pg_get_, tp_pg_set_};

/* Every widget with a way of its own to its text: after the first picture it takes the new values up, and looks exactly
 * like one that has had them from the beginning. */
static void test_tp_drawn_in_every_widget(void)
{
    static const struct { const char *name; LnvWidgetClassId cls; LnvPropId prop; } w[] = {
        {"Text", LNV_WIDGET_TEXT, LNV_PROP_TEXT},           {"Button", LNV_WIDGET_BUTTON, LNV_PROP_TEXT},
        {"TextField", LNV_WIDGET_TEXT_FIELD, LNV_PROP_TEXT}, {"TextField, empty", LNV_WIDGET_TEXT_FIELD, LNV_PROP_PLACEHOLDER},
        {"TextArea", LNV_WIDGET_TEXT_AREA, LNV_PROP_TEXT},   {"TextArea, empty", LNV_WIDGET_TEXT_AREA, LNV_PROP_PLACEHOLDER},
        {"SpinBox", LNV_WIDGET_SPIN_BOX, 0u},                {"ComboBox", LNV_WIDGET_COMBO_BOX, LNV_PROP_PLACEHOLDER},
        {"RichText", LNV_WIDGET_RICH_TEXT, 0u},              {"Toast", LNV_WIDGET_TOAST, 0u},
        {"VideoView", LNV_WIDGET_VIDEO_VIEW, 0u},            {"PropertyGrid", LNV_WIDGET_PROPERTY_GRID, 0u},
    };
    const size_t bytes = (size_t)TP_SHOT_PITCH_ * TP_SHOT_H_;
    uint8_t *shot[3];
    size_t i;
    uint32_t k;
    LnvPropertySource source;
    source.vtbl = &tp_pg_vtbl_;
    for (k = 0u; k < 3u; ++k) {
        shot[k] = (uint8_t *)malloc(bytes);
        LNV_REQUIRE(shot[k] != NULL);
    }
    for (i = 0u; i < sizeof(w) / sizeof(w[0]); ++i) {
        for (k = 0u; k < 3u; ++k) { /* without; from the second picture on; from the beginning */
            TpEnv_ e;
            LnvNode n;
            uint32_t frame;
            if (!tp_init_ex_(&e, true, true)) {
                printf("  SKIP: no GPU device on this machine\n");
                for (k = 0u; k < 3u; ++k) free(shot[k]);
                return;
            }
            n = tp_add_(&e, w[i].cls, w[i].prop, w[i].prop != 0u ? "ab 111 cd" : NULL);
            tp_size_(&e, n, 300.0f, 140.0f);
            if (w[i].cls == LNV_WIDGET_SPIN_BOX) {
                LNV_CHECK_OK(lnv_node_set_float(e.ui, n, LNV_PROP_MAX, 5000.0f));
                LNV_CHECK_OK(lnv_node_set_float(e.ui, n, LNV_PROP_VALUE, 1111.0f));
            } else if (w[i].cls == LNV_WIDGET_RICH_TEXT) {
                LnvRichTextSpan span;
                memset(&span, 0, sizeof(span));
                span.text_utf8 = "ab 111 cd";
                span.text_len = 9u;
                LNV_CHECK_OK(lnv_rich_text_set_spans(e.ui, n, &span, 1u));
            } else if (w[i].cls == LNV_WIDGET_TOAST) {
                LnvToastDesc td = lnv_toast_desc_default();
                td.title_utf8 = "ab 111 cd";
                td.message_utf8 = "x";
                td.duration_ms = 0u;
                LNV_CHECK_OK(lnv_toast_host_push(e.ui, n, &td, NULL));
            } else if (w[i].cls == LNV_WIDGET_VIDEO_VIEW) {
                LnvVideoSubtitleCue cue;
                memset(&cue, 0, sizeof(cue));
                cue.utf8 = "ab 111 cd";
                cue.utf8_size = 9u;
                cue.line_percent = -1.0f;
                LNV_CHECK_OK(lnv_video_view_set_subtitle(e.ui, n, &cue, 1u));
            } else if (w[i].cls == LNV_WIDGET_PROPERTY_GRID) {
                LNV_CHECK_OK(lnv_property_grid_set_source(e.ui, n, &source));
            }
            for (frame = 0u; frame < 2u; ++frame) {
                if (k + frame == 2u && k != 0u) {
                    LNV_CHECK_OK(lnv_node_set_float(e.ui, e.col, LNV_PROP_LETTER_SPACING, 3.0f));
                    LNV_CHECK_OK(lnv_node_set_string(e.ui, e.col, LNV_PROP_FONT_FEATURES, "tnum"));
                }
                tp_pump_(&e);
                tp_pump_dt_(&e, 1000000000LL);
                if (!tp_shot_(&e, shot[k])) lnv_test_failf(__FILE__, __LINE__, "%s: no picture", w[i].name);
            }
            if (w[i].cls == LNV_WIDGET_PROPERTY_GRID) LNV_CHECK_OK(lnv_property_grid_set_source(e.ui, n, NULL));
            tp_done_(&e);
        }
        if (tp_largest_difference_(shot[0], shot[2], bytes) < 50) {
            lnv_test_failf(__FILE__, __LINE__, "%s: makes no difference", w[i].name);
        }
        /* The glyphs are elsewhere in the atlas. In the subtitle that is a rounding of 1 in two pixels on a desktop; a phone rounds
         * coordinates more, so this says how much it is and where. */
        if (tp_largest_difference_(shot[1], shot[2], bytes) > 2) {
            size_t at, many = 0u, worst = 0u;
            for (at = 0u; at < bytes; ++at) {
                const int d = abs((int)shot[1][at] - (int)shot[2][at]);
                if (d > 2) ++many;
                if (d > abs((int)shot[1][worst] - (int)shot[2][worst])) worst = at;
            }
            lnv_test_failf(__FILE__, __LINE__, "%s: set later looks different: %u values by more than 2; the most at %u, %u, channel %u: %d and %d", w[i].name, (unsigned)many,
                           (unsigned)(worst % TP_SHOT_PITCH_ / 4u), (unsigned)(worst / TP_SHOT_PITCH_), (unsigned)(worst % 4u), (int)shot[1][worst], (int)shot[2][worst]);
        }
    }
    for (k = 0u; k < 3u; ++k) free(shot[k]);
}

/* What a TextArea remembers of the paragraphs it has shown is of no use with another spacing. */
static void test_tp_letter_spacing_text_area_heights(void)
{
    char text[100u * 12u + 1u];
    static uint8_t shot[TP_SHOT_PITCH_ * TP_SHOT_H_];
    float part[2]; /* of the text in the window, in percent */
    uint32_t i, k;
    for (i = 0u; i < 100u; ++i) memcpy(text + i * 12u, "00 00 00 00\n", 12u);
    text[100u * 12u - 1u] = '\0';
    for (i = 0u; i < 2u; ++i) {
        TpEnv_ e;
        LnvNode ta;
        LnvSemanticInfo si = lnv_semantic_info_init();
        if (!tp_init_ex_(&e, true, true)) { /* lines are laid out when they are drawn */
            printf("  SKIP: no GPU device on this machine\n");
            return;
        }
        ta = tp_add_(&e, LNV_WIDGET_TEXT_AREA, LNV_PROP_TEXT, text);
        tp_size_(&e, ta, 200.0f, 200.0f);
        if (i == 1u) LNV_CHECK_OK(lnv_node_set_float(e.ui, ta, LNV_PROP_LETTER_SPACING, 20.0f)); /* two lines each */
        tp_pump_(&e);
        for (k = 0u; k < 20u; ++k) { /* down, and up again */
            LnvEvent ev;
            memset(&ev, 0, sizeof(ev));
            e.t += 1000000LL;
            ev.timestamp_ns = e.t;
            ev.type = LNV_EVENT_POINTER_WHEEL;
            ev.u.pointer.pointer_id = 1u;
            ev.u.pointer.x = 50.0f;
            ev.u.pointer.y = 50.0f;
            ev.u.pointer.wheel_flags = LNV_WHEEL_PRECISE;
            ev.u.pointer.wheel_unit_dip = 100.0f;
            ev.u.pointer.wheel_y = k < 10u ? -1.0f : 1.0f;
            LNV_CHECK_OK(lnv_ui_push_event(e.ui, &ev));
            tp_pump_(&e);
            LNV_CHECK(tp_shot_(&e, shot));
            if (k == 9u) {
                LNV_CHECK_OK(lnv_ui_semantic_info(e.ui, lnv_semantic_id_node(ta), &si));
                LNV_CHECK(si.scroll_v_percent > 10.0f);
            }
        }
        LNV_CHECK_OK(lnv_node_clear(e.ui, ta, LNV_PROP_LETTER_SPACING));
        for (k = 0u; k < 2u; ++k) {
            tp_pump_(&e);
            LNV_CHECK(tp_shot_(&e, shot));
        }
        LNV_CHECK_OK(lnv_ui_semantic_info(e.ui, lnv_semantic_id_node(ta), &si));
        LNV_CHECK_NEAR(si.scroll_v_percent, 0.0f, 0.0f);
        part[i] = si.scroll_v_view_percent;
        tp_done_(&e);
    }
    LNV_CHECK(part[0] > 5.0f && part[0] < 20.0f);
    LNV_CHECK_NEAR(part[1], part[0], 0.01f);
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

/* A frame without memory for the layout says so, and the next frame has the text. */
static void test_tp_layout_out_of_memory(void)
{
    static const LnvWidgetClassId cls[] = {LNV_WIDGET_TEXT, LNV_WIDGET_BUTTON, LNV_WIDGET_CHECK_BOX, LNV_WIDGET_TEXT_FIELD};
    size_t c;
    for (c = 0u; c < sizeof(cls) / sizeof(cls[0]); ++c) {
        int64_t at;
        bool done = false;
        int failed = 0;
        for (at = 0; at < 200 && !done; ++at) {
            LnvUiFrameInfo fi = lnv_ui_frame_info_default();
            LnvAllocStats st0, st1;
            LnvVec2 want;
            LnvResult r;
            LnvNode t;
            TpEnv_ e;
            LNV_REQUIRE(tp_init_(&e, true));
            t = tp_add_(&e, cls[c], LNV_PROP_TEXT, "11");
            LNV_CHECK_OK(lnv_node_set_float(e.ui, t, LNV_PROP_LETTER_SPACING, 3.0f));
            tp_pump_(&e);
            want = tp_measured_(&e, t);
            LNV_CHECK_OK(lnv_node_set_float(e.ui, t, LNV_PROP_LETTER_SPACING, 1.0f));
            tp_pump_(&e);
            LNV_CHECK_OK(lnv_node_set_float(e.ui, t, LNV_PROP_LETTER_SPACING, 3.0f));
            e.t += 16000000LL;
            fi.width = 800.0f;
            fi.height = 600.0f;
            fi.content_scale = 1.0f;
            fi.time_ns = e.t;
            lnv_tracking_allocator_stats(&e.tr, &st0);
            lnv_tracking_allocator_fail_after(&e.tr, at);
            r = lnv_ui_begin_frame(e.ui, &fi);
            if (r == LNV_OK) r = lnv_ui_update(e.ui);
            lnv_tracking_allocator_fail_after(&e.tr, -1);
            lnv_tracking_allocator_stats(&e.tr, &st1);
            done = st0.failed_count == st1.failed_count;
            if (!done) failed++;
            if (cls[c] != LNV_WIDGET_TEXT_FIELD && r != (done ? LNV_OK : LNV_ERR_OUT_OF_MEMORY)) {
                lnv_test_failf(__FILE__, __LINE__, "class %u, allocation %d: %d", (unsigned)cls[c], (int)at, (int)r);
            }
            tp_pump_(&e);
            if (fabsf(tp_measured_(&e, t).x - want.x) > 0.01f || fabsf(tp_measured_(&e, t).y - want.y) > 0.01f) {
                lnv_test_failf(__FILE__, __LINE__, "class %u, allocation %d: %g wide, not %g", (unsigned)cls[c], (int)at,
                               (double)tp_measured_(&e, t).x, (double)want.x);
            }
            tp_done_(&e);
        }
        LNV_CHECK(done && failed >= 5);
    }
}

/* A TextArea copies its text. If it cannot, nothing has changed, and the same call works as soon as there is memory. */
static void test_tp_text_area_out_of_memory(void)
{
    static const char old_text[] = "old", new_text[] = "a new text that is longer\nand has two lines";
    int existed;
    for (existed = 0; existed < 2; ++existed) {
        int64_t at;
        bool done = false;
        int failed = 0;
        for (at = 0; at < 60 && !done; ++at) {
            const char *before = existed == 1 ? old_text : "";
            LnvResult r;
            LnvNode a;
            TpEnv_ e;
            LNV_REQUIRE(tp_init_(&e, true));
            a = tp_add_(&e, LNV_WIDGET_TEXT_AREA, LNV_PROP_TEXT, existed == 1 ? old_text : NULL);
            tp_pump_(&e);
            lnv_tracking_allocator_fail_after(&e.tr, at);
            r = lnv_node_set_string(e.ui, a, LNV_PROP_TEXT, new_text);
            lnv_tracking_allocator_fail_after(&e.tr, -1);
            done = r == LNV_OK;
            if (!done) {
                failed++;
                LNV_CHECK_EQ_INT(r, LNV_ERR_OUT_OF_MEMORY);
                LNV_CHECK_EQ_INT((int)lnv_node_value_source(e.ui, a, LNV_PROP_TEXT),
                                 existed == 1 ? LNV_SOURCE_LOCAL : LNV_SOURCE_DEFAULT);
            }
            if (strcmp(lnv_node_get_string(e.ui, a, LNV_PROP_TEXT, NULL), done ? new_text : before) != 0) {
                lnv_test_failf(__FILE__, __LINE__, "allocation %d: %d, \"%s\"", (int)at, (int)r,
                               lnv_node_get_string(e.ui, a, LNV_PROP_TEXT, NULL));
            }
            LNV_CHECK_OK(lnv_node_set_string(e.ui, a, LNV_PROP_TEXT, new_text));
            LNV_CHECK(strcmp(lnv_node_get_string(e.ui, a, LNV_PROP_TEXT, NULL), new_text) == 0);
            tp_pump_(&e);
            /* An empty text needs no memory. */
            LNV_CHECK(lnv_node_get_string(e.ui, a, LNV_PROP_TEXT, NULL)[0] != '\0');
            lnv_tracking_allocator_fail_after(&e.tr, 0);
            LNV_CHECK_OK(lnv_node_clear(e.ui, a, LNV_PROP_TEXT));
            lnv_tracking_allocator_fail_after(&e.tr, -1);
            LNV_CHECK(lnv_node_get_string(e.ui, a, LNV_PROP_TEXT, NULL)[0] == '\0');
            tp_done_(&e);
        }
        LNV_CHECK(done && failed >= 2);
    }
}

/* A ComboBox may get its text before it is editable: from a layout it does so if the text is bound. */
static void test_tp_combo_box_text_before_editable(void)
{
    static const char *const items[] = {"red", "green", "blue"};
    int order;
    for (order = 0; order < 4; ++order) {
        LnvNode c, field;
        TpEnv_ e;
        const char *want = order == 3 ? "green" : (order == 2 ? "blue" : "a color");
        LNV_REQUIRE(tp_init_(&e, true));
        c = tp_add_(&e, LNV_WIDGET_COMBO_BOX, LNV_PROP_TEXT, NULL);
        LNV_CHECK_OK(lnv_combo_box_set_items(e.ui, c, items, 3u));
        if (order == 1) LNV_CHECK_OK(lnv_node_set_bool(e.ui, c, LNV_PROP_EDITABLE, true));
        LNV_CHECK_OK(lnv_node_set_string(e.ui, c, LNV_PROP_TEXT, order == 2 ? "blue" : "a color"));
        if (order == 3) LNV_CHECK_OK(lnv_node_set_int(e.ui, c, LNV_PROP_SELECTED_INDEX, 1)); /* later, so it counts */
        if (order != 1) LNV_CHECK_OK(lnv_node_set_bool(e.ui, c, LNV_PROP_EDITABLE, true));
        tp_pump_(&e);
        field = lnv_node_first_child(e.ui, c);
        LNV_REQUIRE(lnv_node_widget(e.ui, field) == LNV_WIDGET_TEXT_FIELD);
        if (strcmp(lnv_node_get_string(e.ui, field, LNV_PROP_TEXT, NULL), want) != 0) {
            lnv_test_failf(__FILE__, __LINE__, "order %d: \"%s\"", order, lnv_node_get_string(e.ui, field, LNV_PROP_TEXT, NULL));
        }
        LNV_CHECK_EQ_INT(lnv_node_get_int(e.ui, c, LNV_PROP_SELECTED_INDEX), order == 2 ? 2 : (order == 3 ? 1 : -1));
        tp_done_(&e);
    }
}

/* A TextArea with a binding that cannot take the text of an application still has the binding. */
static void test_tp_text_area_keeps_its_binding(void)
{
    int64_t at;
    bool done = false;
    int failed = 0;
    for (at = 0; at < 60 && !done; ++at) {
        LnvBindingDesc bd = lnv_binding_desc_default();
        LnvSubscription sub = {0u};
        LnvStore *store = NULL;
        LnvValue v;
        LnvResult r;
        LnvNode a;
        TpEnv_ e;
        LNV_REQUIRE(tp_init_(&e, true));
        LNV_REQUIRE(lnv_store_create(e.ctx, NULL, &store) == LNV_OK);
        memset(&v, 0, sizeof(v));
        v.type = LNV_VALUE_STRING;
        v.u.str.ptr = "from the model";
        v.u.str.len = strlen(v.u.str.ptr);
        LNV_CHECK_OK(lnv_store_set(store, "a", &v));
        a = tp_add_(&e, LNV_WIDGET_TEXT_AREA, LNV_PROP_TEXT, NULL);
        bd.model = lnv_store_model(store);
        bd.path = "a";
        LNV_CHECK_OK(lnv_node_bind(e.ui, a, LNV_PROP_TEXT, &bd, &sub));
        tp_pump_(&e);
        LNV_CHECK_EQ_INT((int)lnv_node_value_source(e.ui, a, LNV_PROP_TEXT), LNV_SOURCE_BINDING);
        lnv_tracking_allocator_fail_after(&e.tr, at);
        r = lnv_node_set_string(e.ui, a, LNV_PROP_TEXT, "a text of the application that is longer");
        lnv_tracking_allocator_fail_after(&e.tr, -1);
        done = r == LNV_OK;
        if (!done) {
            failed++;
            LNV_CHECK_EQ_INT((int)lnv_node_value_source(e.ui, a, LNV_PROP_TEXT), LNV_SOURCE_BINDING);
            LNV_CHECK(strcmp(lnv_node_get_string(e.ui, a, LNV_PROP_TEXT, NULL), "from the model") == 0);
            v.u.str.ptr = "later";
            v.u.str.len = 5u;
            LNV_CHECK_OK(lnv_store_set(store, "a", &v));
            tp_pump_(&e);
            LNV_CHECK(strcmp(lnv_node_get_string(e.ui, a, LNV_PROP_TEXT, NULL), "later") == 0);
        }
        lnv_ui_unsubscribe(e.ui, sub);
        lnv_store_destroy(store);
        tp_done_(&e);
    }
    LNV_CHECK(done && failed >= 2);
}

/* What a TextArea cannot take is no failure of the widget in whose handler that happens. */
static struct {
    LnvTrackingAllocator *tr;
    LnvNode area;
    int64_t at;
    bool clear;
    LnvResult seen;
} tp_nest_;

static void tp_nest_changed_(const LnvWidgetSelf *self, LnvPropId prop)
{
    if (prop != LNV_PROP_OPACITY || tp_nest_.tr == NULL) return;
    lnv_tracking_allocator_fail_after(tp_nest_.tr, tp_nest_.at);
    tp_nest_.seen = tp_nest_.clear ? lnv_node_clear(self->ui, tp_nest_.area, LNV_PROP_TEXT)
                                   : lnv_node_set_string(self->ui, tp_nest_.area, LNV_PROP_TEXT, "a new and longer text");
    lnv_tracking_allocator_fail_after(tp_nest_.tr, -1);
}

static void test_tp_text_area_refusal_is_its_own(void)
{
    static const char themed[] = "a text from the theme that needs room for itself";
    int clear;
    for (clear = 0; clear < 2; ++clear) {
        int refused = 0;
        int64_t at;
        for (at = 0; at < 12; ++at) {
            LnvWidgetCallbacks cb;
            LnvWidgetClassDesc cd;
            LnvWidgetClassId cls = 0u;
            LnvThemeDesc td = lnv_theme_desc_default();
            LnvTheme *theme = NULL;
            LnvStyleSetter set;
            LnvStyleRule rule;
            LnvNode outer;
            TpEnv_ e;
            LNV_REQUIRE(tp_init_(&e, true));
            memset(&cb, 0, sizeof(cb));
            memset(&cd, 0, sizeof(cd));
            memset(&set, 0, sizeof(set));
            memset(&rule, 0, sizeof(rule));
            cb.size = (uint32_t)sizeof(cb);
            cb.property_changed = tp_nest_changed_;
            cd.size = (uint32_t)sizeof(cd);
            cd.name = "Nest";
            cd.callbacks = &cb;
            LNV_REQUIRE(lnv_ui_register_widget(e.ui, &cd, &cls) == LNV_OK);
            set.property = "text";
            set.value.type = LNV_VALUE_STRING;
            set.value.u.str.ptr = themed;
            set.value.u.str.len = sizeof(themed) - 1u;
            rule.widget = "TextArea";
            rule.setters = &set;
            rule.setter_count = 1u;
            td.rules = &rule;
            td.rule_count = 1u;
            LNV_REQUIRE(lnv_theme_create(e.ctx, &td, &theme) == LNV_OK);
            LNV_CHECK_OK(lnv_ui_set_theme(e.ui, theme));
            outer = tp_add_(&e, cls, LNV_PROP_TEXT, NULL);
            tp_nest_.area = tp_add_(&e, LNV_WIDGET_TEXT_AREA, LNV_PROP_TEXT, "old");
            tp_pump_(&e);
            tp_nest_.tr = &e.tr;
            tp_nest_.at = at;
            tp_nest_.clear = clear == 1;
            LNV_CHECK_OK(lnv_node_set_float(e.ui, outer, LNV_PROP_OPACITY, 0.5f));
            tp_nest_.tr = NULL;
            if (tp_nest_.seen != LNV_OK) {
                refused++;
                LNV_CHECK_EQ_INT(tp_nest_.seen, LNV_ERR_OUT_OF_MEMORY);
                LNV_CHECK(strcmp(lnv_node_get_string(e.ui, tp_nest_.area, LNV_PROP_TEXT, NULL), "old") == 0);
                LNV_CHECK_EQ_INT((int)lnv_node_value_source(e.ui, tp_nest_.area, LNV_PROP_TEXT), LNV_SOURCE_LOCAL);
            }
            LNV_CHECK_NEAR(lnv_node_get_float(e.ui, outer, LNV_PROP_OPACITY), 0.5f, 1e-6f);
            LNV_CHECK_EQ_INT(e.ui->prop_refused, LNV_OK);
            lnv_theme_release(theme);
            tp_done_(&e);
        }
        LNV_CHECK(refused >= 1 && refused < 12);
    }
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

/* ==== Lines at the right and in the middle (KI-2101) ========================================= */

/* Every line is where `align` and `rtl` say in the node as it is now, which can be smaller or larger than what the text was
 * measured with. */
static void tp_check_lines_(TpEnv_ *e, LnvNode n, LnvTextAlign align, bool rtl, const char *what, int line)
{
    const float w = lnv_node_bounds(e->ui, n).w;
    LnvUiTextShown_ s;
    LnvTextLine ln;
    uint32_t i;
    float k = align == LNV_TEXT_ALIGN_CENTER ? 0.5f : align == LNV_TEXT_ALIGN_RIGHT ? 1.0f : align == LNV_TEXT_ALIGN_LEFT ? 0.0f
              : (align == LNV_TEXT_ALIGN_END) != rtl ? 1.0f : 0.0f;
    (void)lnv_wb_text_shown_(e->ui, n, &s);
    LNV_CHECK(s.layout != NULL);
    for (i = 0u; s.layout != NULL && lnv_text_layout_line(s.layout, i, &ln); ++i) {
        const float want = fmaxf(0.0f, w - ln.width) * k; /* what does not fit begins at the left */
        const float x = lnv_wb_text_line_x_for_test_(e->ui, n, i);
        if (fabsf(x - want) > 0.51f) { /* the node can be half a pixel smaller than the text */
            lnv_test_failf(__FILE__, line, "%s, align %u, rtl %d, line %u: at %g of %g, expected %g", what, (unsigned)align, (int)rtl, (unsigned)i,
                           (double)x, (double)w, (double)want);
        }
    }
}

static void tp_tracks_(TpEnv_ *e, LnvNode grid, LnvPropId prop, LnvLength size, float least)
{
    LnvGridTrack t;
    LnvValue v;
    memset(&t, 0, sizeof(t));
    memset(&v, 0, sizeof(v));
    t.size = size;
    t.min_size = least;
    t.max_size = INFINITY;
    v.type = LNV_VALUE_TRACKS;
    v.u.tracks.items = &t;
    v.u.tracks.count = 1u;
    LNV_CHECK_OK(lnv_node_set(e->ui, grid, prop, &v));
}

static void test_tp_lines_in_node(void)
{
    static const LnvTextAlign aligns[] = {LNV_TEXT_ALIGN_START, LNV_TEXT_ALIGN_END, LNV_TEXT_ALIGN_LEFT, LNV_TEXT_ALIGN_RIGHT, LNV_TEXT_ALIGN_CENTER};
    static const char *const texts[] = {"0000", "1\n234\n56", "00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00",
                                        "11\n00000000000000000000\n0"};
    size_t a, t;
    int rtl, wraps;
    for (a = 0u; a < LNV_ARRAY_COUNT(aligns); ++a) {
        for (rtl = 0; rtl < 2; ++rtl) {
            for (t = 0u; t < LNV_ARRAY_COUNT(texts); ++t) {
                for (wraps = 0; wraps < 2; ++wraps) {
                    TpEnv_ e;
                    LnvNode grid = {0}, in_grid, plain, other = {0};
                    LNV_REQUIRE(tp_init_(&e, true));
                    if (rtl != 0) LNV_CHECK_OK(lnv_node_set_enum(e.ui, e.col, LNV_PROP_DIRECTION, 2u));
                    LNV_CHECK_OK(lnv_node_create(e.ui, LNV_WIDGET_GRID, &grid));
                    LNV_CHECK_OK(lnv_node_append(e.ui, e.col, grid));
                    LNV_CHECK_OK(lnv_node_set_length(e.ui, grid, LNV_PROP_WIDTH, lnv_length_dp(400.0f)));
                    LNV_CHECK_OK(lnv_node_set_length(e.ui, grid, LNV_PROP_HEIGHT, lnv_length_dp(200.0f)));
                    tp_tracks_(&e, grid, LNV_PROP_COLUMNS, lnv_length_auto(), 0.0f);
                    tp_tracks_(&e, grid, LNV_PROP_ROWS, lnv_length(1.0f, LNV_UNIT_FILL), 0.0f);
                    in_grid = tp_add_(&e, LNV_WIDGET_TEXT, LNV_PROP_TEXT, texts[t]);
                    LNV_CHECK_OK(lnv_node_detach(e.ui, in_grid));
                    LNV_CHECK_OK(lnv_node_append(e.ui, grid, in_grid));
                    plain = tp_add_(&e, LNV_WIDGET_TEXT, LNV_PROP_TEXT, texts[t]);
                    LNV_CHECK_OK(lnv_node_set_enum(e.ui, in_grid, LNV_PROP_TEXT_ALIGN, aligns[a]));
                    LNV_CHECK_OK(lnv_node_set_enum(e.ui, plain, LNV_PROP_TEXT_ALIGN, aligns[a]));
                    if (wraps == 0) {
                        LNV_CHECK_OK(lnv_node_set_enum(e.ui, in_grid, LNV_PROP_TEXT_WRAP, LNV_TEXT_WRAP_NONE));
                        LNV_CHECK_OK(lnv_node_set_enum(e.ui, plain, LNV_PROP_TEXT_WRAP, LNV_TEXT_WRAP_NONE));
                    }
                    tp_pump_(&e);
                    tp_check_lines_(&e, in_grid, aligns[a], rtl != 0, "auto x fill", __LINE__);
                    tp_check_lines_(&e, plain, aligns[a], rtl != 0, "own width in a Column", __LINE__);
                    /* The column gets wider because of something else in it. The text is not measured again for that. */
                    LNV_CHECK_OK(lnv_node_create(e.ui, LNV_WIDGET_STACK, &other));
                    LNV_CHECK_OK(lnv_node_set_length(e.ui, other, LNV_PROP_WIDTH, lnv_length_dp(300.0f)));
                    LNV_CHECK_OK(lnv_node_append(e.ui, grid, other));
                    if (t < 2u) LNV_CHECK_OK(lnv_node_set_length(e.ui, plain, LNV_PROP_WIDTH, lnv_length_dp(150.0f)));
                    tp_pump_(&e);
                    if (t < 2u) LNV_CHECK_NEAR(lnv_node_bounds(e.ui, in_grid).w, 300.0f, 1.0f);
                    tp_check_lines_(&e, in_grid, aligns[a], rtl != 0, "wider column", __LINE__);
                    tp_check_lines_(&e, plain, aligns[a], rtl != 0, "150", __LINE__);
                    LNV_CHECK_OK(lnv_node_set_length(e.ui, other, LNV_PROP_WIDTH, lnv_length_dp(120.0f)));
                    tp_pump_(&e);
                    tp_check_lines_(&e, in_grid, aligns[a], rtl != 0, "smaller column", __LINE__);
                    LNV_CHECK_OK(lnv_node_set_length(e.ui, plain, LNV_PROP_WIDTH, lnv_length_dp(60.0f)));
                    tp_pump_(&e);
                    tp_check_lines_(&e, plain, aligns[a], rtl != 0, "60", __LINE__);
                    tp_done_(&e);
                }
            }
        }
    }
}

/* ---- In the cells of a table ---- */

typedef struct TpTable_ {
    LnvListModel model;
    LnvNode cell[3];
    LnvPropId limit;   /* 0, or a size of the text that is a percentage of the cell */
} TpTable_;

static uint32_t tp_table_count_(const LnvListModel *m) { LNV_UNUSED(m); return 1u; }
static LnvResult tp_table_subscribe_(LnvListModel *m, LnvListModelChangedFn fn, void *user, uint64_t *out_token)
{
    LNV_UNUSED(m); LNV_UNUSED(fn); LNV_UNUSED(user);
    *out_token = 1u;
    return LNV_OK;
}
static void tp_table_unsubscribe_(LnvListModel *m, uint64_t token) { LNV_UNUSED(m); LNV_UNUSED(token); }
static LnvResult tp_table_create_(LnvUi *ui, uint32_t column, void *user, LnvNode *out)
{
    TpTable_ *const t = (TpTable_ *)user;
    static const LnvTextAlign aligns[] = {LNV_TEXT_ALIGN_START, LNV_TEXT_ALIGN_CENTER, LNV_TEXT_ALIGN_END};
    LnvResult r = lnv_node_create(ui, LNV_WIDGET_TEXT, out);
    if (r != LNV_OK) return r;
    LNV_CHECK_OK(lnv_node_set_string(ui, *out, LNV_PROP_TEXT, "0000"));
    LNV_CHECK_OK(lnv_node_set_enum(ui, *out, LNV_PROP_TEXT_ALIGN, aligns[column]));
    if (t->limit != 0u) {
        LNV_CHECK_OK(lnv_node_set_length(ui, *out, t->limit, lnv_length(t->limit == LNV_PROP_MIN_WIDTH ? 60.0f : 80.0f, LNV_UNIT_PERCENT)));
    }
    t->cell[column] = *out;
    return LNV_OK;
}
static void tp_table_bind_(LnvUi *ui, LnvNode n, const LnvListModel *m, uint32_t row, uint32_t col, void *user)
{
    LNV_UNUSED(ui); LNV_UNUSED(n); LNV_UNUSED(m); LNV_UNUSED(row); LNV_UNUSED(col); LNV_UNUSED(user);
}

static void test_tp_lines_in_table(void)
{
    static const LnvPropId limits[] = {0u, LNV_PROP_MIN_WIDTH, LNV_PROP_MAX_WIDTH};
    static const LnvTextAlign aligns[] = {LNV_TEXT_ALIGN_START, LNV_TEXT_ALIGN_CENTER, LNV_TEXT_ALIGN_END};
    size_t k, c;
    int rtl;
    for (k = 0u; k < LNV_ARRAY_COUNT(limits); ++k) {
        for (rtl = 0; rtl < 2; ++rtl) {
            LnvListModelVtbl vt;
            LnvTableCellDelegate dg = lnv_table_cell_delegate_default();
            LnvTableColumnDesc cols[3];
            TpTable_ t;
            TpEnv_ e;
            LnvNode view;
            memset(&vt, 0, sizeof(vt));
            memset(&t, 0, sizeof(t));
            vt.size = (uint32_t)sizeof(vt);
            vt.count = tp_table_count_;
            vt.subscribe = tp_table_subscribe_;
            vt.unsubscribe = tp_table_unsubscribe_;
            t.model.vtbl = &vt;
            t.limit = limits[k];
            LNV_REQUIRE(tp_init_(&e, true));
            view = tp_add_(&e, LNV_WIDGET_TABLE_VIEW, 0u, NULL);
            tp_size_(&e, view, 400.0f, 200.0f);
            if (rtl != 0) LNV_CHECK_OK(lnv_node_set_enum(e.ui, view, LNV_PROP_DIRECTION, 2u));
            for (c = 0u; c < 3u; ++c) {
                cols[c] = lnv_table_column_desc_default();
                cols[c].column_id = (uint32_t)c;
                cols[c].title_utf8 = "0";
                cols[c].width_dip = 116.0f;
                cols[c].align = aligns[c];
            }
            dg.create_cell = tp_table_create_;
            dg.bind_cell = tp_table_bind_;
            dg.user = &t;
            LNV_CHECK_OK(lnv_table_view_set_columns(e.ui, view, cols, 3u));
            LNV_CHECK_OK(lnv_table_view_set_delegate(e.ui, view, &dg));
            LNV_CHECK_OK(lnv_table_view_set_model(e.ui, view, &t.model));
            tp_pump_(&e);
            tp_pump_(&e);
            for (c = 0u; c < 3u; ++c) {
                LNV_REQUIRE(t.cell[c].id != 0u);
                tp_check_lines_(&e, t.cell[c], aligns[c], rtl != 0, limits[k] == 0u ? "cell" : limits[k] == LNV_PROP_MIN_WIDTH ? "cell, least" : "cell, largest", __LINE__);
            }
            LNV_CHECK_NEAR(lnv_node_bounds(e.ui, t.cell[1]).w, limits[k] == LNV_PROP_MIN_WIDTH ? 60.0f : 26.0f, 1.0f);
            tp_done_(&e);
        }
    }
}

/* With fitMode the lines are where the screen reader finds them. One that is too long does not move the shorter ones. */
static void test_tp_lines_fitted(void)
{
    static const LnvTextAlign aligns[] = {LNV_TEXT_ALIGN_START, LNV_TEXT_ALIGN_END, LNV_TEXT_ALIGN_LEFT, LNV_TEXT_ALIGN_RIGHT, LNV_TEXT_ALIGN_CENTER};
    static const uint32_t first[] = {0u, 3u, 24u}, end[] = {2u, 23u, 25u};
    size_t a;
    int rtl;
    for (a = 0u; a < LNV_ARRAY_COUNT(aligns); ++a) {
        for (rtl = 0; rtl < 2; ++rtl) {
            const bool right = aligns[a] == LNV_TEXT_ALIGN_RIGHT || (aligns[a] == LNV_TEXT_ALIGN_START && rtl != 0) || (aligns[a] == LNV_TEXT_ALIGN_END && rtl == 0);
            TpEnv_ e;
            LnvNode n;
            LnvUiTextShown_ s;
            LnvSemanticId id;
            LnvRect b;
            uint32_t i;
            LNV_REQUIRE(tp_init_(&e, true));
            if (rtl != 0) LNV_CHECK_OK(lnv_node_set_enum(e.ui, e.col, LNV_PROP_DIRECTION, 2u));
            n = tp_add_(&e, LNV_WIDGET_TEXT, LNV_PROP_TEXT, "11\n00000000000000000000\n0");
            LNV_CHECK_OK(lnv_node_set_enum(e.ui, n, LNV_PROP_TEXT_ALIGN, aligns[a]));
            LNV_CHECK_OK(lnv_node_set_enum(e.ui, n, LNV_PROP_TEXT_WRAP, LNV_TEXT_WRAP_NONE));
            LNV_CHECK_OK(lnv_node_set_enum(e.ui, n, LNV_PROP_FIT_MODE, LNV_PROP_FIT_MODE_WIDTH));
            LNV_CHECK_OK(lnv_node_set_length(e.ui, n, LNV_PROP_WIDTH, lnv_length_dp(60.0f)));
            tp_pump_(&e);
            LNV_CHECK(lnv_wb_text_shown_(e.ui, n, &s) && !s.fits && s.lines == 3u);
            b = lnv_node_window_bounds(e.ui, n);
            id = lnv_semantic_id_node(n);
            for (i = 0u; i < 3u; ++i) {
                LnvTextLine ln;
                LnvRect r;
                uint32_t total = 0u;
                const float x = lnv_wb_text_line_x_for_test_(e.ui, n, i);
                LNV_REQUIRE(lnv_text_layout_line(s.layout, i, &ln));
                LNV_CHECK_OK(lnv_ui_semantic_text_rects(e.ui, id, first[i], end[i], &r, 1u, &total));
                LNV_CHECK_EQ_U64(total, 1u);
                if (i == 1u) continue; /* the long one */
                LNV_CHECK(ln.width < 30.0f);
                LNV_CHECK_NEAR(r.x - b.x, x, 0.51f);
                LNV_CHECK_NEAR(x, (60.0f - ln.width) * (aligns[a] == LNV_TEXT_ALIGN_CENTER ? 0.5f : right ? 1.0f : 0.0f), 0.51f);
            }
            tp_done_(&e);
        }
    }
}

/* The text breaks and is cut off where the same text at the left is, however large it is. */
static void test_tp_lines_same_breaks(void)
{
    static const char *const words = "00 0 000 00000 0 00 0000 000 0 00 00000000 00 0 000 00 0000 00000 0 0 00 000 0000 0 00 000000 00 0 000";
    static const float sizes[] = {13.0f, 40.3f, 171.7f};
    uint32_t kind, i, l;
    size_t k;
    TpEnv_ e;
    LnvNode n[2];
    LNV_REQUIRE(tp_init_(&e, true));
    n[0] = tp_add_(&e, LNV_WIDGET_TEXT, LNV_PROP_TEXT, words);
    n[1] = tp_add_(&e, LNV_WIDGET_TEXT, LNV_PROP_TEXT, words);
    LNV_CHECK_OK(lnv_node_set_enum(e.ui, n[0], LNV_PROP_TEXT_ALIGN, LNV_TEXT_ALIGN_LEFT));
    LNV_CHECK_OK(lnv_node_set_enum(e.ui, n[1], LNV_PROP_TEXT_ALIGN, LNV_TEXT_ALIGN_RIGHT));
    for (kind = 0u; kind < 4u; ++kind) { /* cut off in one line; words; characters; words in two lines, then cut off */
        for (i = 0u; i < 2u; ++i) {
            LNV_CHECK_OK(lnv_node_set_enum(e.ui, n[i], LNV_PROP_TEXT_WRAP, kind == 0u ? LNV_TEXT_WRAP_NONE : kind == 2u ? LNV_TEXT_WRAP_CHAR : LNV_TEXT_WRAP_WORD));
            LNV_CHECK_OK(lnv_node_set_enum(e.ui, n[i], LNV_PROP_TEXT_OVERFLOW, kind == 0u || kind == 3u ? LNV_TEXT_OVERFLOW_ELLIPSIS : LNV_TEXT_OVERFLOW_CLIP));
            LNV_CHECK_OK(lnv_node_set_int(e.ui, n[i], LNV_PROP_MAX_LINES, kind == 3u ? 2 : 0));
        }
        for (k = 0u; k < LNV_ARRAY_COUNT(sizes); ++k) {
            uint32_t step;
            for (i = 0u; i < 2u; ++i) LNV_CHECK_OK(lnv_node_set_float(e.ui, n[i], LNV_PROP_FONT_SIZE, sizes[k]));
            for (step = 0u; step < 60u; ++step) {
                LnvUiTextShown_ s[2];
                LnvTextLine a, b;
                LNV_CHECK_OK(lnv_node_set_length(e.ui, e.col, LNV_PROP_WIDTH, lnv_length_dp(sizes[k] * (5.0f + 0.713f * (float)step))));
                tp_pump_(&e);
                for (i = 0u; i < 2u; ++i) (void)lnv_wb_text_shown_(e.ui, n[i], &s[i]);
                LNV_REQUIRE(s[0].layout != NULL && s[1].layout != NULL);
                for (l = 0u; l < 200u; ++l) {
                    const bool more[2] = {lnv_text_layout_line(s[0].layout, l, &a), lnv_text_layout_line(s[1].layout, l, &b)};
                    if (more[0] != more[1] || (more[0] && (a.start != b.start || a.end != b.end || fabsf(a.width - b.width) > 0.01f))) {
                        lnv_test_failf(__FILE__, __LINE__, "kind %u, size %g, step %u, line %u: another one", (unsigned)kind, (double)sizes[k], (unsigned)step, (unsigned)l);
                        break;
                    }
                    if (!more[0]) break;
                }
                LNV_CHECK(l > 0u);
            }
        }
    }
    tp_done_(&e);
}

/* The text is laid out once, whatever the node does. */
static void test_tp_lines_cost(void)
{
    TpEnv_ e;
    LnvNode n;
    LNV_REQUIRE(tp_init_(&e, true));
    n = tp_add_(&e, LNV_WIDGET_TEXT, LNV_PROP_TEXT, "00 00");
    LNV_CHECK_OK(lnv_node_set_enum(e.ui, n, LNV_PROP_TEXT_ALIGN, LNV_TEXT_ALIGN_RIGHT));
    e.ui->text_layouts_for_test = 0u;
    tp_pump_(&e);
    LNV_CHECK_OK(lnv_node_set_float(e.ui, n, LNV_PROP_OPACITY, 0.5f));
    tp_pump_(&e);
    LNV_CHECK_OK(lnv_node_set_enum(e.ui, e.col, LNV_PROP_CROSS_ALIGN, LNV_PROP_CROSS_ALIGN_STRETCH));
    tp_pump_(&e);
    LNV_CHECK_NEAR(lnv_node_bounds(e.ui, n).w, 800.0f, 0.0f);
    LNV_CHECK_NEAR(lnv_wb_text_line_x_for_test_(e.ui, n, 0u), 800.0f - tp_measured_(&e, n).x, 0.01f);
    LNV_CHECK_EQ_U64(e.ui->text_layouts_for_test, 1u);
    tp_done_(&e);
}

/* Letters are drawn in the node that they belong to. */
static void test_tp_drawn_in_node(void)
{
    static const LnvWidgetClassId cls[] = {LNV_WIDGET_TEXT, LNV_WIDGET_TOOLTIP};
    const size_t bytes = (size_t)TP_SHOT_PITCH_ * TP_SHOT_H_;
    uint8_t *const with = (uint8_t *)malloc(bytes), *const without = (uint8_t *)malloc(bytes);
    size_t i;
    LNV_REQUIRE(with != NULL && without != NULL);
    for (i = 0u; i < LNV_ARRAY_COUNT(cls); ++i) {
        TpEnv_ e;
        LnvNode n;
        LnvRect r;
        uint32_t x, y, in = 0u, out = 0u;
        if (!tp_init_ex_(&e, true, true)) {
            printf("  SKIP: no GPU device on this machine\n");
            break;
        }
        LNV_CHECK_OK(lnv_node_set_enum(e.ui, e.col, LNV_PROP_DIRECTION, 2u));
        LNV_CHECK_OK(lnv_node_set_length(e.ui, e.col, LNV_PROP_WIDTH, lnv_length_dp(300.0f)));
        n = tp_add_(&e, cls[i], LNV_PROP_TEXT, "0000 0000");
        LNV_CHECK_OK(lnv_node_set_color(e.ui, n, LNV_PROP_FOREGROUND, lnv_color8(255u, 0u, 0u, 255u)));
        tp_pump_(&e);
        LNV_CHECK(tp_shot_(&e, with));
        LNV_CHECK_OK(lnv_node_set_color(e.ui, n, LNV_PROP_FOREGROUND, lnv_color8(255u, 0u, 0u, 0u)));
        tp_pump_(&e);
        LNV_CHECK(tp_shot_(&e, without));
        r = lnv_node_bounds(e.ui, n);
        LNV_CHECK(r.w < 200.0f);
        for (y = 0u; y < TP_SHOT_H_; ++y) {
            for (x = 0u; x < TP_SHOT_W_; ++x) {
                const size_t at = (size_t)y * TP_SHOT_PITCH_ + (size_t)x * 4u;
                if (memcmp(with + at, without + at, 4u) == 0) continue;
                if ((float)x >= r.x - 1.0f && (float)x < r.x + r.w + 1.0f && (float)y >= r.y && (float)y < r.y + r.h) in++;
                else out++;
            }
        }
        if (in < 20u || out != 0u) {
            lnv_test_failf(__FILE__, __LINE__, "widget %d: %u pixels in the node, %u outside", (int)i, (unsigned)in, (unsigned)out);
        }
        tp_done_(&e);
    }
    free(with);
    free(without);
}

/* Texts that widgets draw themselves, in a right-to-left UI: they are seen, in their widget, and gone when they are taken away. */
static void test_tp_drawn_right_to_left(void)
{
    static const char *const names[] = {"short line", "short line, fitMode", "Dialog", "StatusBar", "TextField", "Button"};
    const size_t bytes = (size_t)TP_SHOT_PITCH_ * TP_SHOT_H_;
    uint8_t *const with = (uint8_t *)malloc(bytes), *const without = (uint8_t *)malloc(bytes);
    size_t i;
    LNV_REQUIRE(with != NULL && without != NULL);
    for (i = 0u; i < LNV_ARRAY_COUNT(names); ++i) {
        TpEnv_ e;
        LnvNode n = {0u};
        LnvRect r;
        uint32_t x, y, in = 0u, out = 0u;
        if (!tp_init_ex_(&e, true, true)) {
            printf("  SKIP: no GPU device on this machine\n");
            break;
        }
        LNV_CHECK_OK(lnv_node_set_enum(e.ui, e.col, LNV_PROP_DIRECTION, 2u));
        LNV_CHECK_OK(lnv_node_set_length(e.ui, e.col, LNV_PROP_WIDTH, lnv_length_dp(300.0f)));
        switch (i) {
        case 0u:
        case 1u:
            n = tp_add_(&e, LNV_WIDGET_TEXT, LNV_PROP_TEXT, "11\n00000000000000000000\n0");
            LNV_CHECK_OK(lnv_node_set_enum(e.ui, n, LNV_PROP_TEXT_WRAP, LNV_TEXT_WRAP_NONE));
            LNV_CHECK_OK(lnv_node_set_length(e.ui, n, LNV_PROP_WIDTH, lnv_length_dp(60.0f)));
            if (i == 1u) LNV_CHECK_OK(lnv_node_set_enum(e.ui, n, LNV_PROP_FIT_MODE, LNV_PROP_FIT_MODE_WIDTH));
            break;
        case 2u:
            n = tp_add_(&e, LNV_WIDGET_DIALOG, LNV_PROP_TITLE, "0000");
            LNV_CHECK_OK(lnv_node_set_length(e.ui, n, LNV_PROP_WIDTH, lnv_length_dp(280.0f)));
            break;
        case 3u: {
            LnvStatusSectionDesc d;
            memset(&d, 0, sizeof(d));
            d.section_id = "a";
            d.kind = LNV_STATUS_SECTION_TEXT;
            d.text_utf8 = "0000";
            d.flex = 1.0f;
            d.visible = true;
            n = tp_add_(&e, LNV_WIDGET_STATUS_BAR, 0u, NULL);
            LNV_CHECK_OK(lnv_status_bar_set_sections(e.ui, n, &d, 1u));
            LNV_CHECK_OK(lnv_node_set_length(e.ui, n, LNV_PROP_WIDTH, lnv_length_dp(280.0f)));
            break;
        }
        case 4u: n = tp_add_(&e, LNV_WIDGET_TEXT_FIELD, LNV_PROP_PLACEHOLDER, "0000"); break;
        default:
            n = tp_add_(&e, LNV_WIDGET_BUTTON, LNV_PROP_TEXT, "0000");
            LNV_CHECK_OK(lnv_node_set_length(e.ui, n, LNV_PROP_WIDTH, lnv_length_dp(100.0f)));
            LNV_CHECK_OK(lnv_node_set_length(e.ui, n, LNV_PROP_HEIGHT, lnv_length_dp(30.0f)));
            break;
        }
        tp_pump_(&e);
        LNV_CHECK(tp_shot_(&e, with));
        if (i < 2u) LNV_CHECK_OK(lnv_node_set_color(e.ui, n, LNV_PROP_FOREGROUND, lnv_color8(255u, 0u, 0u, 0u)));
        else if (i == 2u) LNV_CHECK_OK(lnv_node_set_string(e.ui, n, LNV_PROP_TITLE, ""));
        else if (i == 3u) LNV_CHECK_OK(lnv_status_bar_set_text(e.ui, n, "a", ""));
        else LNV_CHECK_OK(lnv_node_set_string(e.ui, n, i == 4u ? LNV_PROP_PLACEHOLDER : LNV_PROP_TEXT, ""));
        tp_pump_(&e);
        LNV_CHECK(tp_shot_(&e, without));
        r = lnv_node_bounds(e.ui, n);
        if (i < 2u) { /* the first line */
            LnvUiTextShown_ s;
            (void)lnv_wb_text_shown_(e.ui, n, &s);
            LNV_CHECK_EQ_U64(s.lines, 3u);
            r.h = floorf(s.font_size);
        }
        for (y = 0u; y < TP_SHOT_H_; ++y) {
            for (x = 0u; x < TP_SHOT_W_; ++x) {
                const size_t at = (size_t)y * TP_SHOT_PITCH_ + (size_t)x * 4u;
                if (memcmp(with + at, without + at, 4u) == 0) continue;
                if ((float)x < r.x - 1.0f || (float)x >= r.x + r.w + 1.0f || (float)y < r.y) out++;
                else if ((float)y < r.y + r.h) in++;
                else if (i >= 2u) out++;
            }
        }
        if (in < 8u || out != 0u) {
            lnv_test_failf(__FILE__, __LINE__, "%s: %u pixels in the node, %u outside", names[i], (unsigned)in, (unsigned)out);
        }
        tp_done_(&e);
    }
    free(with);
    free(without);
}

/* ==== fitMode and minFontSize ================================================================ */

static LnvUiTextShown_ tp_shown_(const TpEnv_ *e, LnvNode node)
{
    LnvUiTextShown_ s;
    memset(&s, 0, sizeof(s));
    if (!lnv_wb_text_shown_(e->ui, node, &s)) {
        s.font_size = -1.0f;
    }
    return s;
}

static LnvNode tp_fit_(TpEnv_ *e, const char *text, float font_size, uint32_t mode, float w, float h)
{
    LnvNode n = tp_add_(e, LNV_WIDGET_TEXT, LNV_PROP_TEXT, text);
    LNV_CHECK_OK(lnv_node_set_float(e->ui, n, LNV_PROP_FONT_SIZE, font_size));
    LNV_CHECK_OK(lnv_node_set_enum(e->ui, n, LNV_PROP_FIT_MODE, mode));
    if (w > 0.0f) LNV_CHECK_OK(lnv_node_set_length(e->ui, n, LNV_PROP_WIDTH, lnv_length_dp(w)));
    if (h > 0.0f) LNV_CHECK_OK(lnv_node_set_length(e->ui, n, LNV_PROP_HEIGHT, lnv_length_dp(h)));
    return n;
}

/* A line of "0000" is 1.84 times the font size wide. */
static void test_tp_fit_width(void)
{
    static const struct { float size, min, w, want; bool fits; } c[] = {
        {40.0f, 8.0f, 200.0f, 40.0f, true},  {40.0f, 8.0f, 74.0f, 40.0f, true},   {40.0f, 8.0f, 73.0f, 39.5f, true},
        {40.0f, 8.0f, 50.0f, 27.0f, true},   {40.0f, 8.0f, 20.0f, 10.5f, true},   {40.0f, 8.0f, 15.0f, 8.0f, true},
        {40.0f, 8.0f, 14.0f, 8.0f, false},   {40.0f, 12.0f, 20.0f, 12.0f, false}, {40.0f, 12.3f, 20.0f, 12.5f, false},
        {40.0f, 50.0f, 20.0f, 40.0f, false}, {40.0f, 40.0f, 20.0f, 40.0f, false}, {40.0f, 39.6f, 20.0f, 40.0f, false},
        {40.0f, 39.5f, 20.0f, 39.5f, false}, {10.3f, 1.0f, 18.0f, 9.5f, true},    {10.3f, 1.0f, 1.0f, 1.0f, false},
        {10.3f, 10.1f, 5.0f, 10.3f, false},
    };
    static const float scales[] = {1.0f, 1.25f, 2.0f};
    size_t i, k;
    for (k = 0u; k < 3u; ++k) {
        TpEnv_ e;
        LnvNode n, plain;
        LNV_REQUIRE(tp_init_(&e, true));
        e.scale = scales[k];
        n = tp_fit_(&e, "0000", 40.0f, LNV_PROP_FIT_MODE_WIDTH, 100.0f, 0.0f);
        plain = tp_fit_(&e, "0000", 40.0f, LNV_PROP_FIT_MODE_NONE, 100.0f, 0.0f);
        LNV_CHECK_OK(lnv_node_set_enum(e.ui, plain, LNV_PROP_TEXT_WRAP, LNV_TEXT_WRAP_NONE));
        for (i = 0u; i < sizeof(c) / sizeof(c[0]); ++i) {
            LnvUiTextShown_ s;
            if (fmodf(c[i].w * scales[k], 1.0f) != 0.0f) continue; /* the box is rounded to pixels */
            LNV_CHECK_OK(lnv_node_set_float(e.ui, n, LNV_PROP_FONT_SIZE, c[i].size));
            LNV_CHECK_OK(lnv_node_set_float(e.ui, plain, LNV_PROP_FONT_SIZE, c[i].size));
            LNV_CHECK_OK(lnv_node_set_float(e.ui, n, LNV_PROP_MIN_FONT_SIZE, c[i].min));
            LNV_CHECK_OK(lnv_node_set_length(e.ui, n, LNV_PROP_WIDTH, lnv_length_dp(c[i].w)));
            LNV_CHECK_OK(lnv_node_set_length(e.ui, plain, LNV_PROP_WIDTH, lnv_length_dp(c[i].w)));
            tp_pump_(&e);
            s = tp_shown_(&e, n);
            if (s.font_size != c[i].want || s.fits != c[i].fits) {
                lnv_test_failf(__FILE__, __LINE__, "scale %g, case %d: size %g, fits %d", (double)scales[k], (int)i,
                               (double)s.font_size, (int)s.fits);
            }
            /* The room that it asks for is that of the size it would like to have. */
            LNV_CHECK_NEAR(tp_measured_(&e, n).x, tp_measured_(&e, plain).x, 1e-4f);
            LNV_CHECK_NEAR(tp_measured_(&e, n).y, tp_measured_(&e, plain).y, 1e-4f);
            LNV_CHECK(!lnv_wb_text_shown_(e.ui, plain, &s) && s.layout != NULL);
        }
        if (scales[k] == 1.25f) {
            tp_done_(&e);
            continue;
        }
        /* The widest line counts, only line breaks in the text make lines, and spacing is not scaled. */
        LNV_CHECK_OK(lnv_node_set_float(e.ui, n, LNV_PROP_FONT_SIZE, 40.0f));
        LNV_CHECK_OK(lnv_node_set_float(e.ui, n, LNV_PROP_MIN_FONT_SIZE, 8.0f));
        LNV_CHECK_OK(lnv_node_set_length(e.ui, n, LNV_PROP_WIDTH, lnv_length_dp(50.0f)));
        LNV_CHECK_OK(lnv_node_set_string(e.ui, n, LNV_PROP_TEXT, "0\n0000\n00"));
        tp_pump_(&e);
        LNV_CHECK_NEAR(tp_shown_(&e, n).font_size, 27.0f, 0.0f);
        LNV_CHECK_EQ_U64(tp_shown_(&e, n).lines, 3u);
        LNV_CHECK_OK(lnv_node_set_string(e.ui, n, LNV_PROP_TEXT, "00 00"));
        tp_pump_(&e);
        LNV_CHECK_EQ_U64(tp_shown_(&e, n).lines, 1u);
        LNV_CHECK_OK(lnv_node_set_string(e.ui, n, LNV_PROP_TEXT, "0000"));
        LNV_CHECK_OK(lnv_node_set_float(e.ui, n, LNV_PROP_LETTER_SPACING, 5.0f));
        tp_pump_(&e);
        LNV_CHECK_NEAR(tp_shown_(&e, n).font_size, 16.0f, 0.0f); /* 30 / 1.84 = 16.3 */
        LNV_CHECK_OK(lnv_node_set_string(e.ui, n, LNV_PROP_TEXT, ""));
        tp_pump_(&e);
        LNV_CHECK(tp_shown_(&e, n).layout == NULL);
        LNV_CHECK_OK(lnv_node_set_string(e.ui, n, LNV_PROP_TEXT, "0000"));
        tp_pump_(&e);
        LNV_CHECK_NEAR(tp_shown_(&e, n).font_size, 16.0f, 0.0f);
        tp_done_(&e);
    }
}

/* What fitMode has to find, by trying every size from the largest one down. */
static float tp_fit_oracle_(const TpEnv_ *e, const char *text, float base, float min, float w, float h, uint32_t wrap,
                            uint32_t max_lines, float spacing, bool both, bool *out_fits)
{
    float size = base;
    for (;;) {
        LnvTextLayoutDesc ld = lnv_text_layout_desc_default();
        LnvTextStyle st;
        LnvTextLayout *tl = NULL;
        LnvTextMetrics m;
        float next = floorf(size * 2.0f) * 0.5f;
        memset(&st, 0, sizeof(st));
        st.font.weight = 400u;
        st.size = size;
        st.letter_spacing = spacing;
        ld.fonts = e->fc;
        ld.text = text;
        ld.text_len = strlen(text);
        ld.styles = &st;
        ld.style_count = 1u;
        ld.wrap = both ? wrap : LNV_TEXT_WRAP_NONE;
        ld.max_width = w;
        ld.max_lines = max_lines;
        LNV_CHECK_OK(lnv_text_layout_create(e->te, &ld, &tl));
        lnv_text_layout_metrics(tl, &m);
        lnv_text_layout_destroy(tl);
        *out_fits = m.width <= w + 1e-3f && (!both || (!m.truncated && m.height <= h + 1e-3f));
        if (*out_fits) return size;
        if (next >= size) next -= 0.5f;
        if (next < min) return size;
        size = next;
    }
}

static uint32_t tp_rand_(uint32_t *s) { *s = *s * 1664525u + 1013904223u; return *s >> 8; }

static void test_tp_fit_search(void)
{
    static const char *const texts[] = {
        "0000", "00 00 00 00 00 00", "1 aaa 22222 b", "0\n00\n000 0000 00000", "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaa",
        "\xD7\xA9\xD7\x9C\xD7\x95\xD7\x9D 12 \xD7\xA9\xD7\x9C", "x\n", "\n\n\n",
        "The quick brown fox jumps over the lazy dog. 0123456789, and then once more from the start.",
    };
    static const uint32_t wraps[3] = {LNV_TEXT_WRAP_WORD, LNV_TEXT_WRAP_CHAR, LNV_TEXT_WRAP_NONE};
    TpEnv_ e;
    LnvNode n;
    uint32_t seed = 12345u, i, most = 0u, total = 0u;
    LNV_REQUIRE(tp_init_(&e, true));
    n = tp_fit_(&e, "", 40.0f, LNV_PROP_FIT_MODE_BOTH, 100.0f, 100.0f);
    for (i = 0u; i < 600u; ++i) {
        const char *text = texts[tp_rand_(&seed) % (sizeof(texts) / sizeof(texts[0]))];
        float base = 4.0f + (float)(tp_rand_(&seed) % 700u) * 0.1f;
        float min = 1.0f + (float)(tp_rand_(&seed) % 200u) * 0.1f;
        float w = (float)(1u + tp_rand_(&seed) % 300u), h = (float)(1u + tp_rand_(&seed) % 200u);
        float spacing = tp_rand_(&seed) % 4u == 0u ? (float)(int32_t)(tp_rand_(&seed) % 13u) - 3.0f : 0.0f;
        uint32_t wrap = wraps[tp_rand_(&seed) % 3u];
        uint32_t max_lines = tp_rand_(&seed) % 3u == 0u ? 1u + tp_rand_(&seed) % 4u : 0u;
        bool both = tp_rand_(&seed) % 4u != 0u, fits = false;
        uint32_t before = e.ui->text_layouts_for_test, made;
        float want;
        LnvUiTextShown_ s;
        LNV_CHECK_OK(lnv_node_set_string(e.ui, n, LNV_PROP_TEXT, text));
        LNV_CHECK_OK(lnv_node_set_float(e.ui, n, LNV_PROP_FONT_SIZE, base));
        LNV_CHECK_OK(lnv_node_set_float(e.ui, n, LNV_PROP_MIN_FONT_SIZE, min));
        LNV_CHECK_OK(lnv_node_set_float(e.ui, n, LNV_PROP_LETTER_SPACING, spacing));
        LNV_CHECK_OK(lnv_node_set_enum(e.ui, n, LNV_PROP_TEXT_WRAP, wrap));
        LNV_CHECK_OK(lnv_node_set_int(e.ui, n, LNV_PROP_MAX_LINES, (int32_t)max_lines));
        LNV_CHECK_OK(lnv_node_set_enum(e.ui, n, LNV_PROP_FIT_MODE, both ? LNV_PROP_FIT_MODE_BOTH : LNV_PROP_FIT_MODE_WIDTH));
        tp_size_(&e, n, w, h);
        tp_pump_(&e);
        s = tp_shown_(&e, n);
        made = e.ui->text_layouts_for_test - before;
        if (made > most) most = made;
        total += made;
        want = tp_fit_oracle_(&e, text, base, min, w, h, wrap, max_lines, spacing, both, &fits);
        if (s.font_size != want || s.fits != fits) {
            lnv_test_failf(__FILE__, __LINE__,
                           "%u: \"%s\" size %g min %g box %g x %g wrap %u lines %u spacing %g both %d: %g (%d), not %g (%d)",
                           i, text, (double)base, (double)min, (double)w, (double)h, wrap, max_lines, (double)spacing,
                           (int)both, (double)s.font_size, (int)s.fits, (double)want, (int)fits);
        }
    }
    /* Of up to 146 sizes. The rest are the measurement, the layout with an ellipsis and one that is made again. */
    if (most > 14u || total > 600u * 7u) {
        lnv_test_failf(__FILE__, __LINE__, "%u layouts for one text, %u for all", most, total);
    }
    tp_done_(&e);
}

/* A box that has just the size the text asked for is rounded to pixels, and may be a little too small then. That is no
 * reason to use a smaller font. */
static void test_tp_fit_own_size(void)
{
    static const float scales[] = {1.0f, 1.25f, 1.5f, 1.75f, 2.0f};
    static const char *const texts[] = {"0000", "00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00", "1\n23\n4"};
    size_t k, i, m;
    for (k = 0u; k < 5u; ++k) {
        TpEnv_ e;
        LnvNode n[2][3], plain[3];
        float size;
        LNV_REQUIRE(tp_init_(&e, true));
        e.scale = scales[k];
        LNV_CHECK_OK(lnv_node_set_length(e.ui, e.col, LNV_PROP_WIDTH, lnv_length_dp(300.0f)));
        for (i = 0u; i < 3u; ++i) {
            for (m = 0u; m < 2u; ++m) {
                n[m][i] = tp_fit_(&e, texts[i], 20.0f, m == 0u ? LNV_PROP_FIT_MODE_WIDTH : LNV_PROP_FIT_MODE_BOTH, 0.0f, 0.0f);
                LNV_CHECK_OK(tp_thickness_(e.ui, n[m][i], LNV_PROP_MARGIN, lnv_thickness(0.3f, 0.7f, 0.0f, 0.1f)));
            }
            plain[i] = tp_fit_(&e, texts[i], 20.0f, LNV_PROP_FIT_MODE_NONE, 0.0f, 0.0f);
        }
        for (size = 11.0f; size < 17.0f; size += 0.37f) {
            for (i = 0u; i < 3u; ++i) {
                LNV_CHECK_OK(lnv_node_set_float(e.ui, n[0][i], LNV_PROP_FONT_SIZE, size));
                LNV_CHECK_OK(lnv_node_set_float(e.ui, n[1][i], LNV_PROP_FONT_SIZE, size));
                LNV_CHECK_OK(lnv_node_set_float(e.ui, plain[i], LNV_PROP_FONT_SIZE, size));
            }
            tp_pump_(&e);
            for (i = 0u; i < 3u; ++i) {
                LnvUiTextShown_ s = tp_shown_(&e, n[1][i]);
                LnvUiTextShown_ p;
                (void)lnv_wb_text_shown_(e.ui, plain[i], &p);
                LNV_CHECK_NEAR(s.font_size, size, 0.0f);
                LNV_CHECK(s.fits);
                LNV_CHECK_EQ_U64(s.lines, p.lines);
                s = tp_shown_(&e, n[0][i]);
                LNV_CHECK(s.fits);
                if (i != 1u) LNV_CHECK_NEAR(s.font_size, size, 0.0f);
                else LNV_CHECK(size < 15.0f || s.font_size < size); /* one line, too long for the 300 there are */
            }
        }
        tp_done_(&e);
    }
}

/* The size depends on the box, not on the boxes before it, and never goes up while the box gets smaller. */
static void test_tp_fit_box_back_and_forth(void)
{
    TpEnv_ e;
    LnvNode n;
    float seen[121];
    int i, round;
    LNV_REQUIRE(tp_init_(&e, true));
    n = tp_fit_(&e, "00 00 1 22 333", 30.0f, LNV_PROP_FIT_MODE_BOTH, 150.0f, 40.0f);
    for (round = 0; round < 3; ++round) {
        for (i = 0; i <= 120; ++i) {
            int at = round == 0 ? 120 - i : (round == 1 ? i : (i * 37) % 121);
            float s;
            tp_size_(&e, n, 40.0f + (float)at, 20.0f + (float)at * 0.25f);
            tp_pump_(&e);
            s = tp_shown_(&e, n).font_size;
            LNV_CHECK_NEAR(s * 2.0f, floorf(s * 2.0f), 0.0f);
            if (round == 0) {
                seen[at] = s;
                if (at < 120) LNV_CHECK(s <= seen[at + 1]);
            } else {
                LNV_CHECK_NEAR(s, seen[at], 0.0f);
            }
        }
    }
    LNV_CHECK(seen[0] < 12.0f && seen[120] > 16.0f);
    tp_done_(&e);
}

/* Nothing is laid out again in a frame in which nothing has changed that matters for it. */
static void test_tp_fit_no_relayout(void)
{
    TpEnv_ e;
    LnvNode n;
    uint32_t before;
    int i;
    LNV_REQUIRE(tp_init_(&e, true));
    n = tp_fit_(&e, "00 00 1 22 333", 30.0f, LNV_PROP_FIT_MODE_BOTH, 100.0f, 40.0f);
    tp_pump_(&e);
    LNV_CHECK(e.ui->text_layouts_for_test > 0u);
    LNV_CHECK(tp_shown_(&e, n).font_size < 30.0f);
    before = e.ui->text_layouts_for_test;
    for (i = 0; i < 5; ++i) tp_pump_(&e);
    LNV_CHECK_OK(lnv_node_set_color(e.ui, n, LNV_PROP_FOREGROUND, lnv_color8(200u, 0u, 0u, 255u)));
    tp_pump_(&e);
    LNV_CHECK_OK(lnv_node_set_float(e.ui, n, LNV_PROP_OPACITY, 0.5f));
    tp_pump_(&e);
    LNV_CHECK_EQ_U64(e.ui->text_layouts_for_test, before);
    /* It moves, or is measured and placed again, with what it has. */
    LNV_CHECK_OK(tp_thickness_(e.ui, e.col, LNV_PROP_PADDING, lnv_thickness(8.0f, 8.0f, 8.0f, 8.0f)));
    LNV_CHECK_OK(lnv_node_set_float(e.ui, n, LNV_PROP_MIN_FONT_SIZE, 7.0f)); /* what it has is above that */
    LNV_CHECK_OK(tp_thickness_(e.ui, n, LNV_PROP_MARGIN, lnv_thickness(0.0f, 5.0f, 0.0f, 0.0f)));
    tp_pump_(&e);
    LNV_CHECK_EQ_U64(e.ui->text_layouts_for_test, before);
    LNV_CHECK_OK(lnv_node_set_enum(e.ui, n, LNV_PROP_TEXT_OVERFLOW, LNV_TEXT_OVERFLOW_ELLIPSIS));
    tp_pump_(&e);
    LNV_CHECK(e.ui->text_layouts_for_test > before); /* the counter works */
    tp_done_(&e);
}

/* What is still too large at the smallest size is cut off as textOverflow says. */
static void test_tp_fit_overflow(void)
{
    TpEnv_ e;
    LnvNode n;
    LnvUiTextShown_ s;
    LnvTextMetrics m;
    LNV_REQUIRE(tp_init_(&e, true));
    n = tp_fit_(&e, "0000 0000 0000 0000 0000 0000", 40.0f, LNV_PROP_FIT_MODE_WIDTH, 60.0f, 30.0f);
    LNV_CHECK_OK(lnv_node_set_float(e.ui, n, LNV_PROP_MIN_FONT_SIZE, 10.0f));
    tp_pump_(&e);
    s = tp_shown_(&e, n);
    LNV_CHECK(!s.fits && s.font_size == 10.0f && s.layout != NULL);
    lnv_text_layout_metrics(s.layout, &m);
    LNV_CHECK(m.width > 100.0f); /* the box cuts it */
    LNV_CHECK_OK(lnv_node_set_enum(e.ui, n, LNV_PROP_TEXT_OVERFLOW, LNV_TEXT_OVERFLOW_ELLIPSIS));
    tp_pump_(&e);
    s = tp_shown_(&e, n);
    lnv_text_layout_metrics(s.layout, &m);
    LNV_CHECK(!s.fits && s.font_size == 10.0f && m.truncated);
    LNV_CHECK(m.width <= 60.0f && m.width > 40.0f && m.line_count == 1u);

    /* Only whole lines are left. */
    LNV_CHECK_OK(lnv_node_set_enum(e.ui, n, LNV_PROP_FIT_MODE, LNV_PROP_FIT_MODE_BOTH));
    tp_size_(&e, n, 60.0f, 30.0f);
    tp_pump_(&e);
    s = tp_shown_(&e, n);
    lnv_text_layout_metrics(s.layout, &m);
    LNV_CHECK(!s.fits && s.font_size == 10.0f && m.truncated);
    LNV_CHECK_EQ_U64(m.line_count, 2u); /* 12 each */
    LNV_CHECK(m.height <= 30.0f && m.width <= 60.0f);
    tp_size_(&e, n, 60.0f, 5.0f);
    tp_pump_(&e);
    LNV_CHECK_EQ_U64(tp_shown_(&e, n).lines, 1u); /* one at least */
    LNV_CHECK_OK(lnv_node_set_int(e.ui, n, LNV_PROP_MAX_LINES, 1));
    tp_size_(&e, n, 60.0f, 100.0f);
    tp_pump_(&e);
    s = tp_shown_(&e, n);
    LNV_CHECK(!s.fits && s.lines == 1u && s.font_size == 10.0f);
    LNV_CHECK_OK(lnv_node_set_enum(e.ui, n, LNV_PROP_TEXT_OVERFLOW, LNV_TEXT_OVERFLOW_CLIP));
    LNV_CHECK_OK(lnv_node_clear(e.ui, n, LNV_PROP_MAX_LINES));
    tp_size_(&e, n, 60.0f, 30.0f);
    tp_pump_(&e);
    LNV_CHECK_EQ_U64(tp_shown_(&e, n).lines, 3u);
    tp_size_(&e, n, 0.0f, 0.0f);
    tp_pump_(&e);
    LNV_CHECK(!tp_shown_(&e, n).fits);

    /* Nothing but the mode is different: a text without wrapping that is too high for the box. */
    LNV_CHECK_OK(lnv_node_set_string(e.ui, n, LNV_PROP_TEXT, "0000"));
    LNV_CHECK_OK(lnv_node_set_enum(e.ui, n, LNV_PROP_TEXT_WRAP, LNV_TEXT_WRAP_NONE));
    LNV_CHECK_OK(lnv_node_set_enum(e.ui, n, LNV_PROP_FIT_MODE, LNV_PROP_FIT_MODE_WIDTH));
    tp_size_(&e, n, 60.0f, 18.0f);
    tp_pump_(&e);
    LNV_CHECK_NEAR(tp_shown_(&e, n).font_size, 32.5f, 0.0f); /* 60 / 1.84 */
    LNV_CHECK_OK(lnv_node_set_enum(e.ui, n, LNV_PROP_FIT_MODE, LNV_PROP_FIT_MODE_BOTH));
    tp_pump_(&e);
    LNV_CHECK_NEAR(tp_shown_(&e, n).font_size, 15.0f, 0.0f); /* 18 / 1.2 */
    LNV_CHECK_OK(lnv_node_set_enum(e.ui, n, LNV_PROP_FIT_MODE, LNV_PROP_FIT_MODE_WIDTH));
    tp_pump_(&e);
    LNV_CHECK_NEAR(tp_shown_(&e, n).font_size, 32.5f, 0.0f);
    tp_done_(&e);

    /* The text asks for the same room whether an ellipsis is allowed or not. */
    {
        uint32_t over;
        LnvVec2 want[2];
        for (over = 0u; over < 2u; ++over) {
            LNV_REQUIRE(tp_init_(&e, true));
            LNV_CHECK_OK(lnv_node_set_length(e.ui, e.col, LNV_PROP_WIDTH, lnv_length_dp(103.0f)));
            n = tp_fit_(&e, "0000 0000 0000 0000", 40.0f, LNV_PROP_FIT_MODE_BOTH, 0.0f, 0.0f);
            LNV_CHECK_OK(lnv_node_set_enum(e.ui, n, LNV_PROP_TEXT_WRAP, LNV_TEXT_WRAP_NONE));
            LNV_CHECK_OK(lnv_node_set_enum(e.ui, n, LNV_PROP_TEXT_OVERFLOW, over));
            tp_pump_(&e);
            want[over] = tp_measured_(&e, n);
            tp_done_(&e);
        }
        LNV_CHECK_NEAR(want[0].x, 103.0f, 0.0f);
        LNV_CHECK_NEAR(want[1].x, want[0].x, 0.0f);
        LNV_CHECK_NEAR(want[1].y, want[0].y, 0.0f);
    }
}

/* Everything that changes the text or its style is taken into account, and switching it off brings the old picture back. */
static void test_tp_fit_follows_changes(void)
{
    int engine;
    for (engine = 0; engine < 2; ++engine) {
        TpEnv_ e;
        LnvNode n;
        float a, b;
        LnvUiTextShown_ s;
        LNV_REQUIRE(tp_init_(&e, engine == 1));
        n = tp_fit_(&e, "0000", 40.0f, LNV_PROP_FIT_MODE_WIDTH, 50.0f, 60.0f);
        tp_pump_(&e);
        a = tp_shown_(&e, n).font_size;
        LNV_CHECK_NEAR(a, engine == 1 ? 27.0f : 22.5f, 0.0f);
        LNV_CHECK_OK(lnv_node_set_string(e.ui, n, LNV_PROP_TEXT, "00000"));
        tp_pump_(&e);
        b = tp_shown_(&e, n).font_size;
        LNV_CHECK(b < a);
        LNV_CHECK_OK(lnv_node_set_string(e.ui, n, LNV_PROP_TEXT, "0000"));
        LNV_CHECK_OK(lnv_node_set_float(e.ui, e.col, LNV_PROP_LETTER_SPACING, 1.0f));
        tp_pump_(&e);
        b = tp_shown_(&e, n).font_size;
        LNV_CHECK(b < a && b > a - 4.0f);
        LNV_CHECK_OK(lnv_node_clear(e.ui, e.col, LNV_PROP_LETTER_SPACING));
        if (engine == 1) {
            LNV_CHECK_OK(lnv_node_set_string(e.ui, n, LNV_PROP_FONT_FEATURES, "tnum"));
            tp_pump_(&e);
            LNV_CHECK_NEAR(tp_shown_(&e, n).font_size, 19.5f, 0.0f); /* 50 / 2.56 */
            LNV_CHECK_OK(lnv_node_clear(e.ui, n, LNV_PROP_FONT_FEATURES));
        }
        LNV_CHECK_OK(lnv_node_set_float(e.ui, n, LNV_PROP_FONT_SIZE, 12.0f));
        tp_pump_(&e);
        LNV_CHECK_NEAR(tp_shown_(&e, n).font_size, 12.0f, 0.0f);
        LNV_CHECK_OK(lnv_node_set_float(e.ui, n, LNV_PROP_FONT_SIZE, 40.0f));
        LNV_CHECK_OK(lnv_node_set_float(e.ui, n, LNV_PROP_MIN_FONT_SIZE, 30.0f));
        tp_pump_(&e);
        s = tp_shown_(&e, n);
        LNV_CHECK(s.font_size == 30.0f && !s.fits);
        LNV_CHECK_OK(lnv_node_set_float(e.ui, n, LNV_PROP_MIN_FONT_SIZE, 8.0f)); /* only the arrange pass */
        tp_pump_(&e);
        s = tp_shown_(&e, n);
        LNV_CHECK(s.font_size == a && s.fits);
        LNV_CHECK_OK(lnv_node_set_enum(e.ui, n, LNV_PROP_FIT_MODE, LNV_PROP_FIT_MODE_BOTH));
        LNV_CHECK_OK(lnv_node_set_float(e.ui, n, LNV_PROP_LINE_HEIGHT, 1.0f));
        tp_pump_(&e);
        b = tp_shown_(&e, n).font_size;
        LNV_CHECK_OK(lnv_node_set_float(e.ui, n, LNV_PROP_LINE_HEIGHT, 3.0f));
        tp_pump_(&e);
        LNV_CHECK(tp_shown_(&e, n).font_size < b);
        LNV_CHECK_OK(lnv_node_clear(e.ui, n, LNV_PROP_FIT_MODE));
        tp_pump_(&e);
        LNV_CHECK(!lnv_wb_text_shown_(e.ui, n, &s));
        LNV_CHECK_NEAR(s.font_size, 40.0f, 0.0f);
        LNV_CHECK_EQ_INT((int)(s.layout != NULL), engine);
        LNV_CHECK_OK(lnv_node_set_enum(e.ui, n, LNV_PROP_FIT_MODE, LNV_PROP_FIT_MODE_WIDTH));
        tp_pump_(&e);
        LNV_CHECK_NEAR(tp_shown_(&e, n).font_size, a, 0.0f);
        LNV_CHECK_EQ_INT(lnv_node_set_float(e.ui, n, LNV_PROP_MIN_FONT_SIZE, 0.5f), LNV_ERR_INVALID_ARGUMENT);
        tp_done_(&e);
    }
}

/* The box of a text that shrinks may change in every frame, for example while its width is animated. */
static void test_tp_fit_animated_box(void)
{
    TpEnv_ e;
    LnvNode n;
    float last = 1000.0f;
    uint32_t before;
    int i;
    LNV_REQUIRE(tp_init_(&e, true));
    n = tp_fit_(&e, "0000", 40.0f, LNV_PROP_FIT_MODE_WIDTH, 74.0f, 0.0f);
    tp_pump_(&e);
    before = e.ui->text_layouts_for_test;
    for (i = 0; i < 40; ++i) {
        float s;
        LNV_CHECK_OK(lnv_node_set_length(e.ui, n, LNV_PROP_WIDTH, lnv_length_dp(74.0f - (float)i)));
        tp_pump_(&e);
        s = tp_shown_(&e, n).font_size;
        LNV_CHECK(s <= last);
        LNV_CHECK_NEAR(s, i == 0 ? 40.0f : floorf((74.0f - (float)i) / 1.84f * 2.0f) * 0.5f, 0.0f);
        last = s;
    }
    LNV_CHECK(e.ui->text_layouts_for_test - before <= 40u * 4u);
    tp_done_(&e);
}

/* Accessibility sees the text where it is drawn. */
static void test_tp_fit_semantics(void)
{
    TpEnv_ e;
    LnvNode n;
    LnvRect r[4], b;
    uint32_t total = 0u, off = 0u, lo = 0u, hi = 0u;
    LnvSemanticId id;
    LNV_REQUIRE(tp_init_(&e, true));
    n = tp_fit_(&e, "0000", 40.0f, LNV_PROP_FIT_MODE_WIDTH, 0.0f, 0.0f);
    id = lnv_semantic_id_node(n);
    LNV_CHECK_OK(tp_thickness_(e.ui, n, LNV_PROP_MARGIN, lnv_thickness(10.0f, 20.0f, 0.0f, 0.0f)));
    LNV_CHECK_OK(tp_thickness_(e.ui, n, LNV_PROP_PADDING, lnv_thickness(5.0f, 7.0f, 3.0f, 2.0f)));
    tp_size_(&e, n, 108.0f, 69.0f); /* 100 x 60 inside */
    LNV_CHECK_OK(lnv_node_set_float(e.ui, n, LNV_PROP_LETTER_SPACING, 11.6f)); /* 100 = 4 * 11.6 + 1.84 * 29.13 */
    LNV_CHECK_OK(lnv_node_set_enum(e.ui, n, LNV_PROP_TEXT_ALIGN, LNV_TEXT_ALIGN_RIGHT));
    tp_pump_(&e);
    LNV_CHECK_NEAR(tp_shown_(&e, n).font_size, 29.0f, 0.0f);
    b = lnv_node_window_bounds(e.ui, n);
    b.x += 5.0f;
    b.y += 7.0f;
    memset(r, 0, sizeof(r));
    LNV_CHECK_OK(lnv_ui_semantic_text_rects(e.ui, id, 1u, 3u, r, 4u, &total));
    LNV_CHECK_EQ_U64(total, 1u);
    LNV_CHECK_NEAR(r[0].w, 2.0f * (29.0f * 0.46f + 11.6f), 0.02f);
    LNV_CHECK_NEAR(r[0].x, b.x + 100.0f - 3.0f * (29.0f * 0.46f + 11.6f), 0.02f);
    LNV_CHECK_NEAR(r[0].y, b.y, 0.02f);
    LNV_CHECK_NEAR(r[0].h, 29.0f * 1.2f, 0.02f);
    LNV_CHECK_OK(lnv_ui_semantic_text_hit_test(e.ui, id, lnv_vec2(r[0].x + 2.0f, b.y + 5.0f), &off));
    LNV_CHECK_EQ_U64(off, 1u);
    LNV_CHECK_OK(lnv_ui_semantic_text_hit_test(e.ui, id, lnv_vec2(b.x + 99.0f, b.y + 5.0f), &off));
    LNV_CHECK_EQ_U64(off, 4u);

    /* Two lines, and a range over both. */
    LNV_CHECK_OK(lnv_node_clear(e.ui, n, LNV_PROP_LETTER_SPACING));
    LNV_CHECK_OK(lnv_node_clear(e.ui, n, LNV_PROP_TEXT_ALIGN));
    LNV_CHECK_OK(lnv_node_set_enum(e.ui, n, LNV_PROP_FIT_MODE, LNV_PROP_FIT_MODE_BOTH));
    LNV_CHECK_OK(lnv_node_set_string(e.ui, n, LNV_PROP_TEXT, "0000 0000"));
    tp_pump_(&e);
    LNV_CHECK_EQ_U64(tp_shown_(&e, n).lines, 2u);
    LNV_CHECK_OK(lnv_ui_semantic_text_rects(e.ui, id, 2u, 7u, r, 4u, &total));
    LNV_CHECK_EQ_U64(total, 2u);
    LNV_CHECK(r[1].y > r[0].y + 10.0f && r[1].x == b.x && r[0].x > b.x + 10.0f);
    LNV_CHECK_OK(lnv_ui_semantic_text_unit_range(e.ui, id, 0u, 6u, &lo, &hi));
    LNV_CHECK(lo == 5u && hi == 9u);
    LNV_CHECK_OK(lnv_ui_semantic_text_unit_range(e.ui, id, 0u, 9u, &lo, &hi));
    LNV_CHECK(lo == 5u && hi == 9u);
    LNV_CHECK_OK(lnv_ui_semantic_text_unit_range(e.ui, id, 1u, 6u, &lo, &hi));
    LNV_CHECK(lo == 0u && hi == 9u); /* the paragraph */
    LNV_CHECK_EQ_INT(lnv_ui_semantic_text_rects(e.ui, id, 0u, 10u, r, 4u, &total), LNV_ERR_INVALID_ARGUMENT);

    /* The part that the ellipsis stands for has no place. */
    LNV_CHECK_OK(lnv_node_set_enum(e.ui, n, LNV_PROP_TEXT_OVERFLOW, LNV_TEXT_OVERFLOW_ELLIPSIS));
    LNV_CHECK_OK(lnv_node_set_float(e.ui, n, LNV_PROP_MIN_FONT_SIZE, 40.0f));
    tp_size_(&e, n, 88.0f, 69.0f);
    tp_pump_(&e);
    LNV_CHECK(!tp_shown_(&e, n).fits && tp_shown_(&e, n).lines == 1u);
    LNV_CHECK_OK(lnv_ui_semantic_text_rects(e.ui, id, 7u, 9u, r, 4u, &total));
    LNV_CHECK_EQ_U64(total, 0u);
    LNV_CHECK_OK(lnv_ui_semantic_text_unit_range(e.ui, id, 0u, 8u, &lo, &hi));
    LNV_CHECK(lo <= 8u && hi == 9u);

    /* A name of its own is another text; that has no lines to go by. */
    LNV_CHECK_OK(lnv_node_set_string(e.ui, n, LNV_PROP_ACCESSIBLE_NAME, "zero"));
    tp_pump_(&e);
    LNV_CHECK_OK(lnv_ui_semantic_text_rects(e.ui, id, 0u, 1u, r, 4u, &total));
    b = lnv_node_window_bounds(e.ui, n);
    LNV_CHECK_EQ_U64(total, 1u);
    LNV_CHECK_NEAR(r[0].w, b.w, 0.01f);
    tp_done_(&e);
}

/* Without memory the frame fails, and the next one with memory has the right picture. */
static void test_tp_fit_out_of_memory(void)
{
    TpEnv_ e;
    LnvNode n;
    int64_t at;
    int failed_frames = 0;
    bool done = false;
    LNV_REQUIRE(tp_init_(&e, true));
    n = tp_fit_(&e, "00 00 00", 40.0f, LNV_PROP_FIT_MODE_BOTH, 60.0f, 60.0f);
    tp_pump_(&e);
    for (at = 0; at < 400 && !done; ++at) {
        LnvUiFrameInfo fi = lnv_ui_frame_info_default();
        LnvAllocStats before, after;
        LnvResult r;
        LnvUiTextShown_ s;
        /* Off and on again, so that everything is allocated anew. */
        LNV_CHECK_OK(lnv_node_set_enum(e.ui, n, LNV_PROP_FIT_MODE, LNV_PROP_FIT_MODE_NONE));
        tp_pump_(&e);
        LNV_CHECK_OK(lnv_node_set_enum(e.ui, n, LNV_PROP_FIT_MODE, LNV_PROP_FIT_MODE_BOTH));
        LNV_CHECK_OK(lnv_node_set_string(e.ui, n, LNV_PROP_TEXT, at % 2 == 0 ? "00 00 00" : "44 44 44"));
        lnv_tracking_allocator_stats(&e.tr, &before);
        lnv_tracking_allocator_fail_after(&e.tr, at);
        e.t += 16000000LL;
        fi.width = 800.0f;
        fi.height = 600.0f;
        fi.content_scale = 1.0f;
        fi.time_ns = e.t;
        r = lnv_ui_begin_frame(e.ui, &fi);
        if (r == LNV_OK) r = lnv_ui_update(e.ui);
        lnv_tracking_allocator_fail_after(&e.tr, -1);
        lnv_tracking_allocator_stats(&e.tr, &after);
        done = after.failed_count == before.failed_count;
        LNV_CHECK(r == LNV_OK || r == LNV_ERR_OUT_OF_MEMORY);
        if (r != LNV_OK) failed_frames++;
        if (done) LNV_CHECK_EQ_INT(r, LNV_OK);
        tp_pump_(&e);
        s = tp_shown_(&e, n);
        if (s.layout == NULL || !s.fits || s.font_size != (at % 2 == 0 ? 25.0f : 24.0f)) {
            lnv_test_failf(__FILE__, __LINE__, "allocation %d: %g", (int)at, (double)s.font_size);
        }
    }
    LNV_CHECK(done);
    LNV_CHECK(failed_frames > 5);
    tp_done_(&e);
}

/* ==== Selecting in a TextField from code (RFC-0043 §18.3) ===================================== */

static LnvTextRange tp_range_(uint32_t start, uint32_t end)
{
    LnvTextRange r;
    r.start_byte = start;
    r.end_byte = end;
    return r;
}

static bool tp_selected_(const TpEnv_ *e, LnvNode n, uint32_t start, uint32_t end)
{
    LnvTextRange r = tp_range_(77u, 77u);
    LNV_CHECK_OK(lnv_text_field_get_selection(e->ui, n, &r));
    return r.start_byte == start && r.end_byte == end;
}

static void tp_types_(TpEnv_ *e, LnvEventType type, const char *text)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    e->t += 1000000LL;
    ev.timestamp_ns = e->t;
    ev.type = type;
    if (type == LNV_EVENT_TEXT_EDITING) ev.u.editing.text = text;
    else ev.u.text.text = text;
    LNV_CHECK_OK(lnv_ui_push_event(e->ui, &ev));
    tp_pump_(e);
}

static const char *tp_text_(const TpEnv_ *e, LnvNode n) { return lnv_node_get_string(e->ui, n, LNV_PROP_TEXT, NULL); }

static uint32_t g_tp_selections; /* that a screen reader has heard of */

static void tp_reader_(LnvUi *ui, const LnvSemanticEvent *events, uint32_t count, void *user)
{
    uint32_t i;
    LNV_UNUSED(ui);
    for (i = 0u; i < count; ++i) {
        if (events[i].kind == LNV_SEM_EVENT_TEXT_SEL_CHANGED && events[i].id.node.id == ((const LnvNode *)user)->id) g_tp_selections++;
    }
}

/* What is around a TextField has to know of a selection from code: a screen reader, and the input method, which shows what it has beside
 * the caret. An unfinished composition is gone from the text at once, and so is the room that it had there. */
static void test_tp_selection_is_told(void)
{
    TpEnv_ e;
    LnvNode field;
    float at;
    LNV_REQUIRE(tp_init_(&e, true));
    field = tp_add_(&e, LNV_WIDGET_TEXT_FIELD, LNV_PROP_TEXT, "abcdef");
    tp_size_(&e, field, 300.0f, 30.0f);
    tp_pump_(&e);
    LNV_CHECK_OK(lnv_node_focus(e.ui, field, LNV_FOCUS_TAB));
    tp_pump_(&e);
    LNV_CHECK_OK(lnv_ui_set_semantic_observer(e.ui, tp_reader_, &field));
    g_tp_selections = 0u;
    LNV_CHECK_OK(lnv_text_field_set_selection(e.ui, field, tp_range_(6u, 6u)));
    tp_pump_(&e);
    LNV_CHECK_EQ_U64(g_tp_selections, 1u);
    at = e.ime.x;
    LNV_CHECK_OK(lnv_text_field_set_selection(e.ui, field, tp_range_(2u, 2u)));
    tp_pump_(&e);
    LNV_CHECK(e.ime.x < at - 5.0f);
    LNV_CHECK_EQ_U64(g_tp_selections, 2u);
    tp_types_(&e, LNV_EVENT_TEXT_EDITING, "\xC3\xA9\xC3\xA9"); /* two letters, four bytes, before the caret that comes */
    LNV_CHECK(lnv_uitf_is_composing_(e.ui, field));
    LNV_CHECK_OK(lnv_text_field_set_selection(e.ui, field, tp_range_(6u, 6u)));
    tp_pump_(&e);
    LNV_CHECK_OK(lnv_text_field_set_selection(e.ui, field, tp_range_(6u, 6u))); /* the text has been measured again in between */
    LNV_CHECK(fabsf(e.ime.x - at) < 0.01f);
    LNV_CHECK_OK(lnv_ui_set_semantic_observer(e.ui, NULL, NULL));
    tp_done_(&e);
}

static void test_tp_select_from_code(void)
{
    static const char text[] = "h\xC3\xA9llo world";     /* 12 bytes */
    TpEnv_ e;
    LnvNode field, other, area;
    LnvTextRange r = {0u, 0u};
    int order;
    for (order = 0; order < 3; ++order) { /* before it has the focus, after that, and before there was a layout */
        LNV_REQUIRE(tp_init_(&e, true));
        other = tp_add_(&e, LNV_WIDGET_BUTTON, LNV_PROP_TEXT, "other");
        field = tp_add_(&e, LNV_WIDGET_TEXT_FIELD, LNV_PROP_TEXT, text);
        LNV_UNUSED(other);
        if (order != 2) tp_pump_(&e);
        LNV_CHECK(tp_selected_(&e, field, 0u, 0u));
        if (order == 1) LNV_CHECK_OK(lnv_node_focus(e.ui, field, LNV_FOCUS_TAB));
        LNV_CHECK_OK(lnv_text_field_set_selection(e.ui, field, tp_range_(0u, UINT32_MAX)));
        if (order == 2) tp_pump_(&e);
        if (order != 1) LNV_CHECK_OK(lnv_node_focus(e.ui, field, LNV_FOCUS_TAB));
        LNV_CHECK(tp_selected_(&e, field, 0u, 12u));
        tp_pump_(&e);
        LNV_CHECK(tp_selected_(&e, field, 0u, 12u));
        tp_types_(&e, LNV_EVENT_TEXT_INPUT, "new");
        LNV_CHECK(strcmp(tp_text_(&e, field), "new") == 0);
        LNV_CHECK(tp_selected_(&e, field, 3u, 3u));
        tp_done_(&e);
    }

    LNV_REQUIRE(tp_init_(&e, true));
    field = tp_add_(&e, LNV_WIDGET_TEXT_FIELD, LNV_PROP_TEXT, text);
    area = tp_add_(&e, LNV_WIDGET_TEXT_AREA, LNV_PROP_TEXT, text);
    tp_size_(&e, field, 60.0f, 30.0f);
    tp_pump_(&e);
    LNV_CHECK_OK(lnv_node_focus(e.ui, field, LNV_FOCUS_TAB));
    /* What cannot be: nothing changes. */
    LNV_CHECK_OK(lnv_text_field_set_selection(e.ui, field, tp_range_(1u, 3u)));
    LNV_CHECK_EQ_INT(lnv_text_field_set_selection(e.ui, field, tp_range_(2u, 3u)), LNV_ERR_INVALID_ARGUMENT); /* within the accent */
    LNV_CHECK_EQ_INT(lnv_text_field_set_selection(e.ui, field, tp_range_(1u, 2u)), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_text_field_set_selection(e.ui, field, tp_range_(4u, 3u)), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_text_field_set_selection(e.ui, field, tp_range_(0u, 13u)), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_text_field_set_selection(e.ui, field, tp_range_(UINT32_MAX, 0u)), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_text_field_set_selection(e.ui, area, tp_range_(0u, 0u)), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_text_field_get_selection(e.ui, area, &r), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_text_field_get_selection(e.ui, field, NULL), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_text_field_get_selection(NULL, field, &r), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_text_field_set_selection(NULL, field, r), LNV_ERR_INVALID_ARGUMENT);
    lnv_ui_begin_read_only_(e.ui);
    LNV_CHECK_EQ_INT(lnv_text_field_set_selection(e.ui, field, tp_range_(0u, 0u)), LNV_ERR_PRECONDITION);
    LNV_CHECK_OK(lnv_text_field_get_selection(e.ui, field, &r));
    lnv_ui_end_read_only_(e.ui);
    LNV_CHECK(tp_selected_(&e, field, 1u, 3u));
    /* The caret is at the end, so that is what is brought into view, and where an input method shows what it has. */
    LNV_CHECK_OK(lnv_text_field_set_selection(e.ui, field, tp_range_(0u, 0u)));
    tp_pump_(&e);
    {
        const float before = e.ime.x;
        const LnvRect box = lnv_node_window_bounds(e.ui, field);
        LNV_CHECK_OK(lnv_text_field_set_selection(e.ui, field, tp_range_(UINT32_MAX, UINT32_MAX)));
        tp_pump_(&e);
        LNV_CHECK(tp_selected_(&e, field, 12u, 12u));
        LNV_CHECK(e.ime.x > before + 20.0f && e.ime.x <= box.x + box.w);
    }
    /* An unfinished composition goes; what is typed then is one step of its own to take back. */
    tp_types_(&e, LNV_EVENT_TEXT_INPUT, "a");
    tp_types_(&e, LNV_EVENT_TEXT_EDITING, "ni");
    LNV_CHECK(lnv_uitf_is_composing_(e.ui, field));
    LNV_CHECK_OK(lnv_text_field_set_selection(e.ui, field, tp_range_(UINT32_MAX, UINT32_MAX)));
    LNV_CHECK(!lnv_uitf_is_composing_(e.ui, field));
    tp_types_(&e, LNV_EVENT_TEXT_INPUT, "b");
    LNV_CHECK(strcmp(tp_text_(&e, field), "h\xC3\xA9llo worldab") == 0);
    {
        LnvEvent ev;
        memset(&ev, 0, sizeof(ev));
        ev.type = LNV_EVENT_KEY_DOWN;
        ev.u.key.key = (LnvKey)'z';
        ev.u.key.mods = LNV_MOD_PRIMARY;
        LNV_CHECK_OK(lnv_ui_push_event(e.ui, &ev));
        tp_pump_(&e);
        LNV_CHECK(strcmp(tp_text_(&e, field), "h\xC3\xA9llo worlda") == 0);
    }
    /* Bytes of the text, not of the dots that are shown. */
    LNV_CHECK_OK(lnv_node_set_string(e.ui, field, LNV_PROP_TEXT, text));
    LNV_CHECK_OK(lnv_node_set_bool(e.ui, field, LNV_PROP_PASSWORD, true));
    LNV_CHECK_OK(lnv_text_field_set_selection(e.ui, field, tp_range_(1u, 3u)));
    tp_types_(&e, LNV_EVENT_TEXT_INPUT, "e");
    LNV_CHECK(strcmp(tp_text_(&e, field), "hello world") == 0);
    /* A TextArea knows the end as well. */
    LNV_CHECK_OK(lnv_text_area_set_selection(e.ui, area, tp_range_(3u, UINT32_MAX)));
    LNV_CHECK_OK(lnv_text_area_get_selection(e.ui, area, &r));
    LNV_CHECK(r.start_byte == 3u && r.end_byte == 12u);
    LNV_CHECK_OK(lnv_text_area_set_selection(e.ui, area, tp_range_(UINT32_MAX, UINT32_MAX)));
    LNV_CHECK_OK(lnv_text_area_get_selection(e.ui, area, &r));
    LNV_CHECK(r.start_byte == 12u && r.end_byte == 12u);
    lnv_node_destroy(e.ui, field);
    LNV_CHECK_EQ_INT(lnv_text_field_get_selection(e.ui, field, &r), LNV_ERR_STALE_HANDLE);
    LNV_CHECK_EQ_INT(lnv_text_field_set_selection(e.ui, field, r), LNV_ERR_STALE_HANDLE);
    tp_done_(&e);
}

/* ==== The focus right after something can be used again (RFC-0043 §18.4) ====================== */

static void tp_command_(LnvUi *ui, LnvCommand command, void *user)
{
    LNV_UNUSED(ui);
    LNV_UNUSED(command);
    LNV_UNUSED(user);
}

static void tp_enable_(TpEnv_ *e, LnvNode n, bool on) { LNV_CHECK_OK(lnv_node_set_bool(e->ui, n, LNV_PROP_ENABLED, on)); }

static bool tp_disabled_(const TpEnv_ *e, LnvNode n) { return (lnv_node_states(e->ui, n) & LNV_STATE_DISABLED) != 0u; }

static void test_tp_focus_after_enabling(void)
{
    TpEnv_ e;
    LnvNode field, away, outer, inner, deep, beside, button, popup;
    LnvPopupDesc pd = lnv_popup_desc_default();
    LnvCommandDesc cd;
    LnvCommand command = {0u};
    LnvValue v;
    LNV_REQUIRE(tp_init_(&e, true));
    away = tp_add_(&e, LNV_WIDGET_BUTTON, LNV_PROP_TEXT, "away");
    field = tp_add_(&e, LNV_WIDGET_TEXT_FIELD, LNV_PROP_TEXT, "");
    outer = tp_add_(&e, LNV_WIDGET_COLUMN, LNV_PROP_TEXT, NULL);
    LNV_CHECK_OK(lnv_node_create(e.ui, LNV_WIDGET_COLUMN, &inner));
    LNV_CHECK_OK(lnv_node_append(e.ui, outer, inner));
    LNV_CHECK_OK(lnv_node_create(e.ui, LNV_WIDGET_TEXT_FIELD, &deep));
    LNV_CHECK_OK(lnv_node_append(e.ui, inner, deep));
    LNV_CHECK_OK(lnv_node_create(e.ui, LNV_WIDGET_BUTTON, &beside));
    LNV_CHECK_OK(lnv_node_append(e.ui, inner, beside));

    /* The control itself: it has all that comes with the focus, at once. */
    tp_enable_(&e, field, false);
    tp_pump_(&e);
    LNV_CHECK(tp_disabled_(&e, field));
    LNV_CHECK_EQ_INT(lnv_node_focus(e.ui, field, LNV_FOCUS_TAB), LNV_ERR_PRECONDITION);
    tp_enable_(&e, field, true);
    LNV_CHECK_OK(lnv_node_focus(e.ui, field, LNV_FOCUS_TAB));
    LNV_CHECK(lnv_node_eq(lnv_ui_focused(e.ui), field) && e.ime_on && !tp_disabled_(&e, field));
    tp_types_(&e, LNV_EVENT_TEXT_INPUT, "a");
    LNV_CHECK(strcmp(tp_text_(&e, field), "a") == 0);
    /* The other way round: it is refused at once. */
    LNV_CHECK_OK(lnv_node_focus(e.ui, away, LNV_FOCUS_TAB));
    tp_enable_(&e, field, false);
    LNV_CHECK_EQ_INT(lnv_node_focus(e.ui, field, LNV_FOCUS_TAB), LNV_ERR_PRECONDITION);

    /* What is around it; both have to be enabled. What is beside it follows with the next update. */
    tp_enable_(&e, outer, false);
    tp_enable_(&e, inner, false);
    tp_pump_(&e);
    LNV_CHECK(tp_disabled_(&e, deep) && tp_disabled_(&e, beside));
    tp_enable_(&e, inner, true);
    LNV_CHECK_EQ_INT(lnv_node_focus(e.ui, deep, LNV_FOCUS_TAB), LNV_ERR_PRECONDITION);
    tp_enable_(&e, inner, false);
    tp_enable_(&e, outer, true);
    LNV_CHECK_EQ_INT(lnv_node_focus(e.ui, deep, LNV_FOCUS_TAB), LNV_ERR_PRECONDITION);
    tp_enable_(&e, inner, true);
    LNV_CHECK_OK(lnv_node_focus(e.ui, deep, LNV_FOCUS_TAB));
    LNV_CHECK(e.ime_on);
    tp_pump_(&e);
    LNV_CHECK(lnv_node_eq(lnv_ui_focused(e.ui), deep));
    LNV_CHECK(!tp_disabled_(&e, outer) && !tp_disabled_(&e, inner) && !tp_disabled_(&e, deep) && !tp_disabled_(&e, beside));

    /* Hidden, and shown again. */
    LNV_CHECK_OK(lnv_node_set_enum(e.ui, outer, LNV_PROP_VISIBILITY, LNV_PROP_VISIBILITY_COLLAPSED));
    LNV_CHECK_EQ_INT(lnv_node_focus(e.ui, beside, LNV_FOCUS_TAB), LNV_ERR_PRECONDITION);
    tp_pump_(&e);
    LNV_CHECK_EQ_INT(lnv_node_focus(e.ui, beside, LNV_FOCUS_TAB), LNV_ERR_PRECONDITION);
    LNV_CHECK_OK(lnv_node_set_enum(e.ui, outer, LNV_PROP_VISIBILITY, LNV_PROP_VISIBILITY_VISIBLE));
    LNV_CHECK_OK(lnv_node_focus(e.ui, beside, LNV_FOCUS_TAB));

    /* A command that cannot be used disables its button whatever `enabled` says. */
    cd = lnv_command_desc_default();
    cd.name = "app.test";
    cd.label = "Test";
    cd.execute = tp_command_;
    LNV_CHECK_OK(lnv_ui_command_create(e.ui, &cd, &command));
    button = tp_add_(&e, LNV_WIDGET_BUTTON, LNV_PROP_TEXT, "command");
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_COMMAND;
    v.u.command = command;
    LNV_CHECK_OK(lnv_node_set(e.ui, button, LNV_PROP_COMMAND, &v));
    lnv_ui_command_set_enabled(e.ui, command, false);
    tp_enable_(&e, button, false);
    tp_pump_(&e);
    tp_enable_(&e, button, true);
    LNV_CHECK_EQ_INT(lnv_node_focus(e.ui, button, LNV_FOCUS_TAB), LNV_ERR_PRECONDITION);
    lnv_ui_command_set_enabled(e.ui, command, true);
    LNV_CHECK_OK(lnv_node_focus(e.ui, button, LNV_FOCUS_TAB));

    /* A popup is disabled with what it belongs to. */
    LNV_CHECK_OK(lnv_node_create(e.ui, LNV_WIDGET_TEXT_FIELD, &popup));
    pd.content = popup;
    pd.anchor = away;
    pd.flags = LNV_POPUP_NO_FOCUS;
    LNV_CHECK_OK(lnv_ui_open_popup(e.ui, &pd));
    tp_enable_(&e, away, false);
    tp_pump_(&e);
    LNV_CHECK(tp_disabled_(&e, popup));
    LNV_CHECK_EQ_INT(lnv_node_focus(e.ui, popup, LNV_FOCUS_TAB), LNV_ERR_PRECONDITION);
    LNV_CHECK(tp_disabled_(&e, popup));
    tp_enable_(&e, away, true);
    LNV_CHECK_OK(lnv_node_focus(e.ui, popup, LNV_FOCUS_TAB));
    lnv_ui_close_popup(e.ui, popup);
    tp_pump_(&e);
    tp_done_(&e);
}

static void test_tp_decorations_props(void)
{
    TpEnv_ e;
    LnvNode txt;
    LnvUiTextShown_ s;
    LnvTextDecorationRect dec;
    uint32_t layouts_before;
    const size_t bytes = (size_t)TP_SHOT_PITCH_ * TP_SHOT_H_;
    uint8_t *px_plain = NULL, *px_deco = NULL, *px_recolor = NULL;
    LnvValue vf;
    bool has_gpu;

    has_gpu = tp_init_ex_(&e, true, true);
    if (!has_gpu) {
        LNV_REQUIRE(tp_init_(&e, true));
    }
    txt = tp_add_(&e, LNV_WIDGET_TEXT, LNV_PROP_TEXT, "Decorated 0000");
    LNV_CHECK_OK(lnv_node_set_float(e.ui, txt, LNV_PROP_FONT_SIZE, 20.0f));
    LNV_CHECK_OK(lnv_node_set_color(e.ui, txt, LNV_PROP_FOREGROUND, lnv_color8(20u, 20u, 20u, 255u)));
    tp_pump_(&e);
    (void)lnv_wb_text_shown_(e.ui, txt, &s);
    LNV_REQUIRE(s.layout != NULL);
    LNV_CHECK_EQ_INT(lnv_text_layout_decoration_count(s.layout), 0u);

    if (has_gpu) {
        px_plain = (uint8_t *)malloc(bytes);
        px_deco = (uint8_t *)malloc(bytes);
        px_recolor = (uint8_t *)malloc(bytes);
        LNV_REQUIRE(px_plain != NULL && px_deco != NULL && px_recolor != NULL);
        LNV_CHECK(tp_shot_(&e, px_plain));
    }

    /* Set textDecoration = underline | overline, textDecorationStyle = wavy. */
    vf = lnv_value_flags(LNV_TEXT_UNDERLINE | LNV_TEXT_OVERLINE);
    LNV_CHECK_OK(lnv_node_set(e.ui, txt, LNV_PROP_TEXT_DECORATION, &vf));
    LNV_CHECK_OK(lnv_node_set_enum(e.ui, txt, LNV_PROP_TEXT_DECORATION_STYLE, LNV_TEXT_DECORATION_WAVY));
    tp_pump_(&e);
    (void)lnv_wb_text_shown_(e.ui, txt, &s);
    LNV_REQUIRE(s.layout != NULL);
    LNV_CHECK_EQ_INT(lnv_text_layout_decoration_count(s.layout), 2u);
    LNV_CHECK(lnv_text_layout_decoration(s.layout, 0u, &dec));
    LNV_CHECK_EQ_INT(dec.style, LNV_TEXT_DECORATION_WAVY);

    if (has_gpu) {
        LNV_CHECK(tp_shot_(&e, px_deco));
        LNV_CHECK(memcmp(px_plain, px_deco, bytes) != 0);
    }

    /* Changing textDecorationColor only repaints (no relayout!). */
    layouts_before = e.ui->text_layouts_for_test;
    LNV_CHECK_OK(lnv_node_set_color(e.ui, txt, LNV_PROP_TEXT_DECORATION_COLOR, lnv_color8(220u, 20u, 20u, 255u)));
    tp_pump_(&e);
    LNV_CHECK_EQ_INT(e.ui->text_layouts_for_test, layouts_before);

    if (has_gpu) {
        LNV_CHECK(tp_shot_(&e, px_recolor));
        LNV_CHECK(memcmp(px_deco, px_recolor, bytes) != 0);
        free(px_plain);
        free(px_deco);
        free(px_recolor);
    }
    tp_done_(&e);
}

/* Justified Text re-layouts when arranged into a narrower/wider box, and stays cached when width is unchanged.
 * RichText also supports textAlign = justify. */
static void test_tp_justify_rearrange(void)
{
    TpEnv_ e;
    LnvNode txt, rt;
    LnvUiTextShown_ s;
    LnvTextLine l0, l1;
    uint32_t layouts_before;
    const char *para = "000 0000 00 00000 000 0000 00 00000 000 0000 00 00000 000 0000 00 00000 000 0000";

    LNV_REQUIRE(tp_init_(&e, true));
    LNV_CHECK_OK(lnv_node_set_enum(e.ui, e.col, LNV_PROP_CROSS_ALIGN, LNV_PROP_CROSS_ALIGN_STRETCH));
    LNV_CHECK_OK(lnv_node_set_length(e.ui, e.col, LNV_PROP_WIDTH, lnv_length_dp(260.0f)));

    txt = tp_add_(&e, LNV_WIDGET_TEXT, LNV_PROP_TEXT, para);
    LNV_CHECK_OK(lnv_node_set_enum(e.ui, txt, LNV_PROP_TEXT_ALIGN, LNV_TEXT_ALIGN_JUSTIFY));
    tp_pump_(&e);
    (void)lnv_wb_text_shown_(e.ui, txt, &s);
    LNV_REQUIRE(s.layout != NULL && s.lines >= 2u);
    LNV_REQUIRE(lnv_text_layout_line(s.layout, 0u, &l0));
    LNV_REQUIRE(lnv_text_layout_line(s.layout, s.lines - 1u, &l1));
    LNV_CHECK_NEAR(l0.width, 260.0f, 0.01f);
    LNV_CHECK(l1.width < 259.0f);

    /* Unchanged width (repaint-only change) causes 0 relayouts. */
    layouts_before = e.ui->text_layouts_for_test;
    LNV_CHECK_OK(lnv_node_set_float(e.ui, txt, LNV_PROP_OPACITY, 0.75f));
    tp_pump_(&e);
    LNV_CHECK_EQ_INT(e.ui->text_layouts_for_test, layouts_before);

    /* Narrower box (260 -> 170): re-layouts to fill 170. */
    LNV_CHECK_OK(lnv_node_set_length(e.ui, e.col, LNV_PROP_WIDTH, lnv_length_dp(170.0f)));
    tp_pump_(&e);
    (void)lnv_wb_text_shown_(e.ui, txt, &s);
    LNV_REQUIRE(s.layout != NULL && s.lines >= 2u);
    LNV_REQUIRE(lnv_text_layout_line(s.layout, 0u, &l0));
    LNV_CHECK_NEAR(l0.width, 170.0f, 0.01f);

    /* Wider box (170 -> 340): re-layouts to fill 340. */
    LNV_CHECK_OK(lnv_node_set_length(e.ui, e.col, LNV_PROP_WIDTH, lnv_length_dp(340.0f)));
    tp_pump_(&e);
    (void)lnv_wb_text_shown_(e.ui, txt, &s);
    LNV_REQUIRE(s.layout != NULL && s.lines >= 2u);
    LNV_REQUIRE(lnv_text_layout_line(s.layout, 0u, &l0));
    LNV_CHECK_NEAR(l0.width, 340.0f, 0.01f);

    /* Arrange-only width mismatch (KI-2101): Text measured in an unconstrained Row, then arranged to flex width. */
    {
        LnvNode row, sib, ft;
        LNV_CHECK_OK(lnv_node_create(e.ui, LNV_WIDGET_ROW, &row));
        LNV_CHECK_OK(lnv_node_set_length(e.ui, row, LNV_PROP_WIDTH, lnv_length_dp(320.0f)));
        LNV_CHECK_OK(lnv_node_append(e.ui, e.col, row));
        LNV_CHECK_OK(lnv_node_create(e.ui, LNV_WIDGET_PANEL, &sib));
        LNV_CHECK_OK(lnv_node_set_length(e.ui, sib, LNV_PROP_WIDTH, lnv_length_dp(120.0f)));
        LNV_CHECK_OK(lnv_node_set_length(e.ui, sib, LNV_PROP_HEIGHT, lnv_length_dp(20.0f)));
        LNV_CHECK_OK(lnv_node_append(e.ui, row, sib));
        LNV_CHECK_OK(lnv_node_create(e.ui, LNV_WIDGET_TEXT, &ft));
        LNV_CHECK_OK(lnv_node_set_string(e.ui, ft, LNV_PROP_TEXT, para));
        LNV_CHECK_OK(lnv_node_set_enum(e.ui, ft, LNV_PROP_TEXT_ALIGN, LNV_TEXT_ALIGN_JUSTIFY));
        LNV_CHECK_OK(lnv_node_set_length(e.ui, ft, LNV_PROP_WIDTH, lnv_length_fill(1.0f)));
        LNV_CHECK_OK(lnv_node_append(e.ui, row, ft));
        tp_pump_(&e);
        (void)lnv_wb_text_shown_(e.ui, ft, &s);
        LNV_REQUIRE(s.layout != NULL && s.lines >= 2u);
        LNV_REQUIRE(lnv_text_layout_line(s.layout, 0u, &l0));
        LNV_CHECK_NEAR(lnv_node_bounds(e.ui, ft).w, 200.0f, 0.5f);
        LNV_CHECK_NEAR(l0.width, lnv_node_bounds(e.ui, ft).w, 0.01f);
    }

    /* Confirm RichText supports textAlign = justify too. */
    {
        LnvRichTextSpan sp[2];
        LnvRect r0, r1;
        uint32_t tot = 0u;
        memset(sp, 0, sizeof(sp));
        sp[0].text_utf8 = "000 0000 00 00000 000 0000 ";
        sp[0].text_len = (uint32_t)strlen(sp[0].text_utf8);
        sp[1].text_utf8 = "00 00000 000 0000 00 00000";
        sp[1].text_len = (uint32_t)strlen(sp[1].text_utf8);
        sp[1].style = LNV_RICH_TEXT_BOLD;
        rt = tp_add_(&e, LNV_WIDGET_RICH_TEXT, 0u, NULL);
        LNV_CHECK_OK(lnv_rich_text_set_spans(e.ui, rt, sp, 2u));
        LNV_CHECK_OK(lnv_node_set_enum(e.ui, rt, LNV_PROP_TEXT_ALIGN, LNV_TEXT_ALIGN_JUSTIFY));
        LNV_CHECK_OK(lnv_node_set_length(e.ui, e.col, LNV_PROP_WIDTH, lnv_length_dp(200.0f)));
        tp_pump_(&e);
        /* Query semantic line 0 range & its rects -> line 0 spans full 200 DIP. */
        {
            uint32_t ls = 0u, le = 0u;
            LnvSemanticId id = lnv_semantic_id_node(rt);
            LNV_CHECK_OK(lnv_ui_semantic_text_unit_range(e.ui, id, 0u, 0u, &ls, &le));
            LNV_CHECK(le > ls && le < sp[0].text_len + sp[1].text_len);
            LNV_CHECK_OK(lnv_ui_semantic_text_rects(e.ui, id, ls, le, &r0, 1u, &tot));
            LNV_REQUIRE(tot >= 1u);
            LNV_CHECK_NEAR(r0.w, 200.0f, 0.5f);
            /* Last line does not stretch to 200. */
            LNV_CHECK_OK(lnv_ui_semantic_text_unit_range(e.ui, id, 0u, sp[0].text_len + sp[1].text_len - 1u, &ls, &le));
            LNV_CHECK_OK(lnv_ui_semantic_text_rects(e.ui, id, ls, le, &r1, 1u, &tot));
            LNV_REQUIRE(tot >= 1u);
            LNV_CHECK(r1.w < 199.0f);
        }
    }
    tp_done_(&e);
}

typedef struct TpClipHost_ {
    char buf[256];
    uint32_t calls;
} TpClipHost_;

static LnvResult tp_clip_set_(void *user, const char *utf8)
{
    TpClipHost_ *c = (TpClipHost_ *)user;
    size_t n = utf8 != NULL ? strlen(utf8) : 0u;
    if (n >= sizeof(c->buf)) n = sizeof(c->buf) - 1u;
    if (n > 0u) memcpy(c->buf, utf8, n);
    c->buf[n] = '\0';
    c->calls++;
    return LNV_OK;
}

typedef struct TpSelSpy_ {
    uint32_t count;
    bool destroy_on_change;
    LnvNode target;
} TpSelSpy_;

static void tp_on_sel_change_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    TpSelSpy_ *s = (TpSelSpy_ *)user;
    LNV_UNUSED(ev);
    s->count++;
    if (s->destroy_on_change && s->target.id != 0u) {
        LnvNode t = s->target;
        s->target.id = 0u;
        (void)lnv_node_destroy(ui, t);
    }
}

static void tp_on_btn_click_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    uint32_t *cnt = (uint32_t *)user;
    LNV_UNUSED(ui); LNV_UNUSED(ev);
    (*cnt)++;
}

static void tp_send_ptr_(TpEnv_ *e, LnvEventType type, float x, float y, uint32_t clicks, LnvKeyMods mods)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    e->t += 16 * LNV_NS_PER_MS;
    ev.timestamp_ns = e->t;
    ev.type = type;
    ev.u.pointer.pointer_id = 1u;
    ev.u.pointer.pointer_type = LNV_POINTER_MOUSE;
    ev.u.pointer.button = (type == LNV_EVENT_POINTER_MOVE) ? LNV_BUTTON_NONE : LNV_BUTTON_LEFT;
    ev.u.pointer.clicks = clicks;
    ev.u.pointer.mods = mods;
    ev.u.pointer.x = x;
    ev.u.pointer.y = y;
    LNV_CHECK_OK(lnv_ui_push_event(e->ui, &ev));
    tp_pump_(e);
}

static void tp_send_key_(TpEnv_ *e, LnvKey key, LnvKeyMods mods)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    e->t += 16 * LNV_NS_PER_MS;
    ev.timestamp_ns = e->t;
    ev.type = LNV_EVENT_KEY_DOWN;
    ev.u.key.key = key;
    ev.u.key.mods = mods;
    LNV_CHECK_OK(lnv_ui_push_event(e->ui, &ev));
    tp_pump_(e);
}

/* RFC-0045 §5 / KI-392: selectable Text, gestures, keyboard, cancel timing, ellipsized copy, public APIs. */
static void test_tp_selectable_rfc0045(void)
{
    TpEnv_ e;
    TpClipHost_ clip;
    LnvUiHostServices host;
    LnvNode txt, btn, btn2, btn_txt, pop, pop_btn, stale;
    LnvTextRange rng;
    LnvRect b;
    LnvSemanticInfo si = lnv_semantic_info_init();
    TpSelSpy_ spy;
    uint32_t btn_clicks = 0u;
    LnvPopupDesc pd;

    memset(&clip, 0, sizeof(clip));
    memset(&host, 0, sizeof(host));
    memset(&spy, 0, sizeof(spy));
    host.size = (uint32_t)sizeof(host);
    host.user = &clip;
    host.set_clipboard_text = tp_clip_set_;

    LNV_REQUIRE(tp_init_(&e, true));
    e.ui->host = host;
    e.ui->has_host = true;

    LNV_CHECK_OK(lnv_node_set_length(e.ui, e.col, LNV_PROP_WIDTH, lnv_length_dp(300.0f)));
    txt = tp_add_(&e, LNV_WIDGET_TEXT, LNV_PROP_TEXT, "alpha beta gamma\ndelta epsilon");
    btn = tp_add_(&e, LNV_WIDGET_BUTTON, LNV_PROP_TEXT, "Other");
    tp_pump_(&e);

    /* 1. Default selectable == false: APIs reject set, get returns {0,0}, cursor is default, not in Tab. */
    LNV_CHECK_OK(lnv_ui_text_get_selection(e.ui, txt, &rng));
    LNV_CHECK(rng.start_byte == 0u && rng.end_byte == 0u);
    LNV_CHECK_EQ_INT(lnv_ui_text_set_selection(e.ui, txt, (LnvTextRange){0u, 5u}), LNV_ERR_PRECONDITION);
    LNV_CHECK_EQ_INT(lnv_ui_text_get_selection(e.ui, btn, &rng), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_ui_text_set_selection(e.ui, btn, (LnvTextRange){0u, 1u}), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_ui_text_copy_selection(e.ui, btn), LNV_ERR_INVALID_ARGUMENT);

    /* 2. Enable selectable: I-beam cursor, focusable, skipped by Tab, semantics exposes selection. */
    LNV_CHECK_OK(lnv_node_set_bool(e.ui, txt, LNV_PROP_SELECTABLE, true));
    LNV_CHECK_OK(lnv_node_on(e.ui, txt, LNV_UI_EVENT_SELECTION_CHANGE, 0u, tp_on_sel_change_, &spy, NULL));
    tp_pump_(&e);
    LNV_CHECK_OK(lnv_ui_semantic_info(e.ui, lnv_semantic_id_node(txt), &si));
    LNV_CHECK_EQ_INT(si.base.role, LNV_ROLE_TEXT);
    LNV_CHECK(si.has_text_selection);
    LNV_CHECK_EQ_INT(lnv_ui_move_focus(e.ui, LNV_FOCUS_NEXT), true);
    LNV_CHECK_EQ_U64(lnv_ui_focused(e.ui).id, btn.id);

    /* 3. Public set_selection validation + {0, UINT32_MAX} + copy_selection (empty no-op & non-empty copy). */
    LNV_CHECK_OK(lnv_ui_text_copy_selection(e.ui, txt));
    LNV_CHECK_EQ_INT(clip.calls, 0u);
    LNV_CHECK_EQ_INT(lnv_ui_text_set_selection(e.ui, txt, (LnvTextRange){5u, 2u}), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_ui_text_set_selection(e.ui, txt, (LnvTextRange){0u, 999u}), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_OK(lnv_ui_text_set_selection(e.ui, txt, (LnvTextRange){0u, UINT32_MAX}));
    LNV_CHECK_OK(lnv_ui_text_get_selection(e.ui, txt, &rng));
    LNV_CHECK(rng.start_byte == 0u && rng.end_byte == 30u);
    LNV_CHECK(spy.count >= 1u);
    LNV_CHECK_OK(lnv_ui_text_copy_selection(e.ui, txt));
    LNV_CHECK_EQ_INT(clip.calls, 1u);
    LNV_CHECK(strcmp(clip.buf, "alpha beta gamma\ndelta epsilon") == 0);

    /* No clipboard host -> LNV_ERR_UNSUPPORTED when selection non-empty. */
    e.ui->has_host = false;
    LNV_CHECK_EQ_INT(lnv_ui_text_copy_selection(e.ui, txt), LNV_ERR_UNSUPPORTED);
    e.ui->has_host = true;

    /* 4. Double-click selects word ("alpha"), double-click+drag extends by word ("alpha beta"). */
    b = lnv_node_window_bounds(e.ui, txt);
    tp_send_ptr_(&e, LNV_EVENT_POINTER_DOWN, b.x + 8.0f, b.y + 6.0f, 2u, 0u);
    LNV_CHECK_OK(lnv_ui_text_get_selection(e.ui, txt, &rng));
    LNV_CHECK(rng.start_byte == 0u && rng.end_byte == 5u);
    tp_send_ptr_(&e, LNV_EVENT_POINTER_MOVE, b.x + 56.0f, b.y + 6.0f, 0u, 0u);
    tp_send_ptr_(&e, LNV_EVENT_POINTER_UP, b.x + 56.0f, b.y + 6.0f, 0u, 0u);
    LNV_CHECK_OK(lnv_ui_text_get_selection(e.ui, txt, &rng));
    LNV_CHECK(rng.start_byte == 0u && rng.end_byte >= 10u);

    /* 5. Triple-click selects paragraph 0 ("alpha beta gamma\n"). */
    tp_send_ptr_(&e, LNV_EVENT_POINTER_DOWN, b.x + 8.0f, b.y + 6.0f, 3u, 0u);
    tp_send_ptr_(&e, LNV_EVENT_POINTER_UP, b.x + 8.0f, b.y + 6.0f, 0u, 0u);
    LNV_CHECK_OK(lnv_ui_text_get_selection(e.ui, txt, &rng));
    LNV_CHECK(rng.start_byte == 0u && rng.end_byte == 17u);

    /* 6. Keyboard: Shift+Right, Shift+Ctrl+Right (word), Shift+End, Shift+Down, Ctrl+A, Ctrl+C. */
    LNV_CHECK_OK(lnv_ui_text_set_selection(e.ui, txt, (LnvTextRange){0u, 0u}));
    LNV_CHECK_OK(lnv_node_focus(e.ui, txt, LNV_FOCUS_POINTER));
    tp_send_key_(&e, LNV_KEY_RIGHT, LNV_MOD_SHIFT);
    LNV_CHECK_OK(lnv_ui_text_get_selection(e.ui, txt, &rng));
    LNV_CHECK(rng.start_byte == 0u && rng.end_byte == 1u);
#if defined(__APPLE__)
    tp_send_key_(&e, LNV_KEY_RIGHT, LNV_MOD_SHIFT | LNV_MOD_ALT);
#else
    tp_send_key_(&e, LNV_KEY_RIGHT, LNV_MOD_SHIFT | LNV_MOD_CTRL);
#endif
    LNV_CHECK_OK(lnv_ui_text_get_selection(e.ui, txt, &rng));
    LNV_CHECK(rng.start_byte == 0u && rng.end_byte >= 5u);
    tp_send_key_(&e, LNV_KEY_END, LNV_MOD_SHIFT);
    LNV_CHECK_OK(lnv_ui_text_get_selection(e.ui, txt, &rng));
    LNV_CHECK(rng.start_byte == 0u && rng.end_byte == 16u);
    tp_send_key_(&e, LNV_KEY_DOWN, LNV_MOD_SHIFT);
    LNV_CHECK_OK(lnv_ui_text_get_selection(e.ui, txt, &rng));
    LNV_CHECK(rng.start_byte == 0u && rng.end_byte > 17u);
    tp_send_key_(&e, (LnvKey)'c', LNV_MOD_PRIMARY);
    LNV_CHECK(clip.calls == 2u && strncmp(clip.buf, "alpha beta gamma\n", 17u) == 0);

    /* 7. Cancel timing: window blur keeps, popup open keeps, same text keeps, new text clears, same-window focus clears. */
    LNV_CHECK_OK(lnv_ui_text_set_selection(e.ui, txt, (LnvTextRange){0u, 5u}));
    {
        LnvEvent wev;
        memset(&wev, 0, sizeof(wev));
        e.t += 16 * LNV_NS_PER_MS;
        wev.timestamp_ns = e.t;
        wev.type = LNV_EVENT_WINDOW_FOCUS_LOST;
        LNV_CHECK_OK(lnv_ui_push_event(e.ui, &wev));
        tp_pump_(&e);
    }
    LNV_CHECK_OK(lnv_ui_text_get_selection(e.ui, txt, &rng));
    LNV_CHECK(rng.start_byte == 0u && rng.end_byte == 5u);

    /* Modal popup opens (e.g. context menu): selection kept so Copy still works! */
    LNV_CHECK_OK(lnv_node_create(e.ui, LNV_WIDGET_PANEL, &pop));
    LNV_CHECK_OK(lnv_node_create(e.ui, LNV_WIDGET_BUTTON, &pop_btn));
    LNV_CHECK_OK(lnv_node_append(e.ui, pop, pop_btn));
    memset(&pd, 0, sizeof(pd));
    pd.size = (uint32_t)sizeof(pd);
    pd.content = pop;
    pd.anchor = txt;
    pd.flags = LNV_POPUP_MODAL;
    LNV_CHECK_OK(lnv_ui_open_popup(e.ui, &pd));
    tp_pump_(&e);
    LNV_CHECK_OK(lnv_ui_text_get_selection(e.ui, txt, &rng));
    LNV_CHECK(rng.start_byte == 0u && rng.end_byte == 5u);
    LNV_CHECK_OK(lnv_ui_text_copy_selection(e.ui, txt));
    LNV_CHECK(strcmp(clip.buf, "alpha") == 0);
    lnv_ui_close_popup(e.ui, pop);
    tp_pump_(&e);
    (void)lnv_node_destroy(e.ui, pop);

    /* Same text re-set keeps selection; different text clears selection. */
    LNV_CHECK_OK(lnv_node_set_string(e.ui, txt, LNV_PROP_TEXT, "alpha beta gamma\ndelta epsilon"));
    tp_pump_(&e);
    LNV_CHECK_OK(lnv_ui_text_get_selection(e.ui, txt, &rng));
    LNV_CHECK(rng.start_byte == 0u && rng.end_byte == 5u);
    LNV_CHECK_OK(lnv_node_set_string(e.ui, txt, LNV_PROP_TEXT, "different text now"));
    tp_pump_(&e);
    LNV_CHECK_OK(lnv_ui_text_get_selection(e.ui, txt, &rng));
    LNV_CHECK(rng.start_byte == 0u && rng.end_byte == 0u);

    /* Focus moving to another control in the same window clears selection. */
    LNV_CHECK_OK(lnv_node_focus(e.ui, txt, LNV_FOCUS_POINTER));
    LNV_CHECK_OK(lnv_ui_text_set_selection(e.ui, txt, (LnvTextRange){0u, 9u}));
    LNV_CHECK_OK(lnv_node_focus(e.ui, btn, LNV_FOCUS_POINTER));
    tp_pump_(&e);
    LNV_CHECK_OK(lnv_ui_text_get_selection(e.ui, txt, &rng));
    LNV_CHECK(rng.start_byte == 0u && rng.end_byte == 0u);

    /* 8. Ellipsized text (ELLIPSIS_MIDDLE): Ctrl+A + copy returns FULL text including omitted middle. */
    LNV_CHECK_OK(lnv_node_set_length(e.ui, txt, LNV_PROP_WIDTH, lnv_length_dp(70.0f)));
    LNV_CHECK_OK(lnv_node_set_enum(e.ui, txt, LNV_PROP_TEXT_WRAP, LNV_TEXT_WRAP_NONE));
    LNV_CHECK_OK(lnv_node_set_enum(e.ui, txt, LNV_PROP_TEXT_OVERFLOW, LNV_TEXT_OVERFLOW_ELLIPSIS_MIDDLE));
    LNV_CHECK_OK(lnv_node_set_string(e.ui, txt, LNV_PROP_TEXT, "prefix_omitted_middle_suffix.txt"));
    tp_pump_(&e);
    LNV_CHECK_OK(lnv_ui_text_set_selection(e.ui, txt, (LnvTextRange){0u, UINT32_MAX}));
    LNV_CHECK_OK(lnv_ui_text_copy_selection(e.ui, txt));
    LNV_CHECK(strcmp(clip.buf, "prefix_omitted_middle_suffix.txt") == 0);

    /* 9. RFC §5 #11: selectable Text inside a Button consumes pointer down so Button is not clicked. */
    LNV_CHECK_OK(lnv_node_create(e.ui, LNV_WIDGET_BUTTON, &btn2));
    LNV_CHECK_OK(lnv_node_create(e.ui, LNV_WIDGET_TEXT, &btn_txt));
    LNV_CHECK_OK(lnv_node_set_string(e.ui, btn_txt, LNV_PROP_TEXT, "SelectMe"));
    LNV_CHECK_OK(lnv_node_set_bool(e.ui, btn_txt, LNV_PROP_SELECTABLE, true));
    LNV_CHECK_OK(lnv_node_append(e.ui, btn2, btn_txt));
    LNV_CHECK_OK(lnv_node_append(e.ui, e.col, btn2));
    LNV_CHECK_OK(lnv_node_on(e.ui, btn2, LNV_UI_EVENT_CLICK, 0u, tp_on_btn_click_, &btn_clicks, NULL));
    tp_pump_(&e);
    b = lnv_node_window_bounds(e.ui, btn_txt);
    tp_send_ptr_(&e, LNV_EVENT_POINTER_DOWN, b.x + 8.0f, b.y + 6.0f, 1u, 0u);
    tp_send_ptr_(&e, LNV_EVENT_POINTER_UP, b.x + 8.0f, b.y + 6.0f, 0u, 0u);
    LNV_CHECK_EQ_INT(btn_clicks, 0u);

    /* 10. Re-entrant destroy inside onSelectionChange + stale handle return codes. */
    stale = txt;
    spy.destroy_on_change = true;
    spy.target = txt;
    LNV_CHECK_OK(lnv_ui_text_set_selection(e.ui, txt, (LnvTextRange){0u, 4u}));
    LNV_CHECK_EQ_INT(lnv_ui_text_get_selection(e.ui, stale, &rng), LNV_ERR_STALE_HANDLE);
    LNV_CHECK_EQ_INT(lnv_ui_text_set_selection(e.ui, stale, (LnvTextRange){0u, 1u}), LNV_ERR_STALE_HANDLE);
    LNV_CHECK_EQ_INT(lnv_ui_text_copy_selection(e.ui, stale), LNV_ERR_STALE_HANDLE);

    tp_done_(&e);
}

/* The text that is being selected changes or can no longer be selected: the button is still down, and that selects nothing more. */
static void test_tp_select_drag_ends(void)
{
    static const char k_long[] = "alpha beta \xE4\xB8\x80\xE4\xB8\x81\xE4\xB8\x83 gamma delta";
    static const char k_other[] = "ab\xE4\xB8\x80\xE4\xB8\x81";
    uint32_t round;
    for (round = 0u; round < 4u; ++round) {
        TpEnv_ e;
        LnvNode txt;
        LnvTextRange rng;
        LnvRect b;
        LnvRichTextSpan sp;
        const bool rich = (round & 1u) != 0u;
        LNV_REQUIRE(tp_init_(&e, true));
        LNV_CHECK_OK(lnv_node_set_length(e.ui, e.col, LNV_PROP_WIDTH, lnv_length_dp(300.0f)));
        memset(&sp, 0, sizeof(sp));
        sp.text_utf8 = k_long;
        sp.text_len = (uint32_t)(sizeof(k_long) - 1u);
        txt = tp_add_(&e, rich ? LNV_WIDGET_RICH_TEXT : LNV_WIDGET_TEXT, LNV_PROP_TEXT, rich ? NULL : k_long);
        if (rich) LNV_CHECK_OK(lnv_rich_text_set_spans(e.ui, txt, &sp, 1u));
        LNV_CHECK_OK(lnv_node_set_bool(e.ui, txt, LNV_PROP_SELECTABLE, true));
        tp_pump_(&e);
        b = lnv_node_window_bounds(e.ui, txt);
        tp_send_ptr_(&e, LNV_EVENT_POINTER_DOWN, b.x + 60.0f, b.y + 6.0f, 2u, 0u); /* by words */
        LNV_CHECK_OK(lnv_ui_text_get_selection(e.ui, txt, &rng));
        LNV_CHECK(rng.start_byte > 0u && rng.end_byte > rng.start_byte);
        if (round >= 2u) {
            LNV_CHECK_OK(lnv_node_set_bool(e.ui, txt, LNV_PROP_SELECTABLE, false));
        } else if (rich) {
            sp.text_utf8 = k_other;
            sp.text_len = (uint32_t)(sizeof(k_other) - 1u);
            LNV_CHECK_OK(lnv_rich_text_set_spans(e.ui, txt, &sp, 1u));
        } else {
            LNV_CHECK_OK(lnv_node_set_string(e.ui, txt, LNV_PROP_TEXT, k_other));
        }
        tp_pump_(&e);
        tp_send_ptr_(&e, LNV_EVENT_POINTER_MOVE, b.x + 4.0f, b.y + 6.0f, 0u, 0u);
        tp_send_ptr_(&e, LNV_EVENT_POINTER_MOVE, b.x + 90.0f, b.y + 6.0f, 0u, 0u);
        LNV_CHECK_OK(lnv_ui_text_get_selection(e.ui, txt, &rng));
        LNV_CHECK_EQ_INT(rng.start_byte, 0u);
        LNV_CHECK_EQ_INT(rng.end_byte, 0u);
        tp_send_ptr_(&e, LNV_EVENT_POINTER_UP, b.x + 90.0f, b.y + 6.0f, 0u, 0u);
        tp_done_(&e);
    }
}

/* A line that is too long begins at the left, the others stay in the middle of the box: each line has its own way to go, and what
 * is under it, what is selected and what a screen reader is told go the same way (lnv_w_text_line_shift_). */
static void test_tp_lines_and_what_belongs_to_them(void)
{
    static const char k_text[] = "00000000000000000000\n00\n0000";
    TpEnv_ e;
    LnvNode txt;
    LnvUiTextShown_ s;
    LnvRect b, r[4];
    uint32_t total = 0u, li;
    const bool has_gpu = tp_init_ex_(&e, true, true);
    if (!has_gpu) LNV_REQUIRE(tp_init_(&e, true));
    LNV_CHECK_OK(lnv_node_set_length(e.ui, e.col, LNV_PROP_WIDTH, lnv_length_dp(90.0f)));
    txt = tp_add_(&e, LNV_WIDGET_TEXT, LNV_PROP_TEXT, k_text);
    LNV_CHECK_OK(lnv_node_set_length(e.ui, txt, LNV_PROP_WIDTH, lnv_length_dp(90.0f)));
    LNV_CHECK_OK(lnv_node_set_enum(e.ui, txt, LNV_PROP_TEXT_ALIGN, LNV_TEXT_ALIGN_CENTER));
    LNV_CHECK_OK(lnv_node_set_enum(e.ui, txt, LNV_PROP_TEXT_WRAP, LNV_TEXT_WRAP_NONE));
    LNV_CHECK_OK(lnv_node_set_bool(e.ui, txt, LNV_PROP_SELECTABLE, true));
    tp_pump_(&e);
    (void)lnv_wb_text_shown_(e.ui, txt, &s);
    LNV_REQUIRE(s.layout != NULL && s.lines == 3u);
    b = lnv_node_window_bounds(e.ui, txt);

    /* a screen reader: the second line */
    LNV_CHECK_OK(lnv_ui_semantic_text_rects(e.ui, lnv_semantic_id_node(txt), 21u, 23u, r, 4u, &total));
    LNV_CHECK_EQ_INT(total, 1u);
    {
        LnvTextLine ln;
        LNV_REQUIRE(lnv_text_layout_line(s.layout, 1u, &ln));
        LNV_CHECK_NEAR(r[0].x, b.x + (b.w - ln.width) * 0.5f, 0.02f);
        LNV_CHECK_NEAR(r[0].w, ln.width, 0.02f);
        LNV_CHECK_OK(lnv_ui_semantic_text_hit_test(e.ui, lnv_semantic_id_node(txt),
                                                   lnv_vec2(b.x + b.w * 0.5f + 1.0f, b.y + ln.baseline - 2.0f), &total));
        LNV_CHECK_EQ_INT(total, 22u);
    }
    LNV_CHECK_OK(lnv_ui_semantic_text_rects(e.ui, lnv_semantic_id_node(txt), 0u, 20u, r, 4u, &total));
    LNV_CHECK_EQ_INT(total, 1u);
    LNV_CHECK_NEAR(r[0].x, b.x, 0.02f);

    /* the mouse: at the left end of the second line, and from there down by the keyboard */
    {
        LnvTextLine l1, l2;
        LnvTextRange rng;
        float x;
        LNV_REQUIRE(lnv_text_layout_line(s.layout, 1u, &l1) && lnv_text_layout_line(s.layout, 2u, &l2));
        x = b.x + (b.w - l1.width) * 0.5f + 1.0f;
        tp_send_ptr_(&e, LNV_EVENT_POINTER_DOWN, x, b.y + l1.baseline - 2.0f, 1u, 0u);
        tp_send_ptr_(&e, LNV_EVENT_POINTER_UP, x, b.y + l1.baseline - 2.0f, 0u, 0u);
        LNV_CHECK_OK(lnv_ui_text_get_selection(e.ui, txt, &rng));
        LNV_CHECK_EQ_INT(rng.start_byte, 21u);
        tp_send_key_(&e, LNV_KEY_DOWN, LNV_MOD_SHIFT);
        LNV_CHECK_OK(lnv_ui_text_get_selection(e.ui, txt, &rng));
        LNV_CHECK_EQ_INT(rng.end_byte, 25u); /* the one in the third line that is right below: "00" is in the middle of "0000" */
        tp_send_key_(&e, LNV_KEY_UP, LNV_MOD_SHIFT);
        tp_send_key_(&e, LNV_KEY_UP, LNV_MOD_SHIFT); /* the first line begins at the left edge of the box */
        LNV_CHECK_OK(lnv_ui_text_get_selection(e.ui, txt, &rng));
        LNV_CHECK_EQ_INT(rng.end_byte, 21u);
        LNV_CHECK_EQ_INT(rng.start_byte, (uint32_t)((b.w - l1.width) * 0.5f / (l1.width * 0.5f) + 0.5f));
        LNV_CHECK_OK(lnv_ui_text_set_selection(e.ui, txt, (LnvTextRange){0u, 0u}));
    }

    if (has_gpu) {
        uint8_t *px = (uint8_t *)malloc((size_t)TP_SHOT_PITCH_ * TP_SHOT_H_);
        LnvValue vf = lnv_value_flags(LNV_TEXT_UNDERLINE);
        LNV_REQUIRE(px != NULL);
        LNV_CHECK_OK(lnv_node_set(e.ui, txt, LNV_PROP_TEXT_DECORATION, &vf));
        LNV_CHECK_OK(lnv_node_set_color(e.ui, txt, LNV_PROP_TEXT_DECORATION_COLOR, lnv_color8(255u, 0u, 0u, 255u)));
        tp_pump_(&e);
        (void)lnv_wb_text_shown_(e.ui, txt, &s);
        LNV_REQUIRE(s.layout != NULL);
        LNV_CHECK(tp_shot_(&e, px));
        for (li = 0u; li < 3u; ++li) {
            LnvTextLine ln;
            float want0, want1;
            int x0 = -1, x1 = -1, x, y;
            LNV_REQUIRE(lnv_text_layout_line(s.layout, li, &ln));
            for (y = (int)(b.y + ln.baseline); y < (int)(b.y + ln.baseline + ln.descent + 2.0f) && y < (int)TP_SHOT_H_; ++y) {
                for (x = 0; x < (int)TP_SHOT_W_; ++x) {
                    const uint8_t *q = px + (size_t)y * TP_SHOT_PITCH_ + (size_t)x * 4u;
                    if (q[0] < 180u || q[1] > 80u || q[2] > 80u) continue;
                    if (x0 < 0 || x < x0) x0 = x;
                    if (x > x1) x1 = x;
                }
            }
            want0 = b.x + fmaxf(b.w - ln.width, 0.0f) * 0.5f;
            want1 = fminf(want0 + ln.width, b.x + b.w);
            LNV_CHECK_NEAR((float)x0, want0, 1.6f);
            LNV_CHECK_NEAR((float)(x1 + 1), want1, 1.6f);
        }
        free(px);
    }
    tp_done_(&e);
}

LNV_TEST_SUITE(ui_text_props) = {
    {"ui.text.letter_spacing_clusters", test_tp_letter_spacing_clusters},
    {"ui.text.letter_spacing_every_widget", test_tp_letter_spacing_every_widget},
    {"ui.text.letter_spacing_caret_and_click", test_tp_letter_spacing_caret_and_click},
    {"ui.text.letter_spacing_wraps_and_rects", test_tp_letter_spacing_wraps_and_rects},
    {"ui.text.letter_spacing_text_area_heights", test_tp_letter_spacing_text_area_heights},
    {"ui.text.drawn_in_every_widget", test_tp_drawn_in_every_widget},
    {"ui.text.features_tnum", test_tp_features_tnum},
    {"ui.text.features_mistakes", test_tp_features_mistakes},
    {"ui.text.inherit_and_replace", test_tp_inherit_and_replace},
    {"ui.text.style_and_animation", test_tp_style_and_animation},
    {"ui.text.shared_entries", test_tp_shared_entries},
    {"ui.text.out_of_memory", test_tp_out_of_memory},
    {"ui.text.layout_out_of_memory", test_tp_layout_out_of_memory},
    {"ui.text.text_area_out_of_memory", test_tp_text_area_out_of_memory},
    {"ui.text.combo_box_text_before_editable", test_tp_combo_box_text_before_editable},
    {"ui.text.text_area_keeps_its_binding", test_tp_text_area_keeps_its_binding},
    {"ui.text.text_area_refusal_is_its_own", test_tp_text_area_refusal_is_its_own},
    {"ui.text.table_full", test_tp_table_full},
    {"ui.text.extreme_spacing", test_tp_extreme_spacing},
    {"ui.text.lines_in_node", test_tp_lines_in_node},
    {"ui.text.lines_in_table", test_tp_lines_in_table},
    {"ui.text.lines_fitted", test_tp_lines_fitted},
    {"ui.text.lines_same_breaks", test_tp_lines_same_breaks},
    {"ui.text.lines_cost", test_tp_lines_cost},
    {"ui.text.drawn_in_node", test_tp_drawn_in_node},
    {"ui.text.drawn_right_to_left", test_tp_drawn_right_to_left},
    {"ui.text.fit_width", test_tp_fit_width},
    {"ui.text.fit_search", test_tp_fit_search},
    {"ui.text.fit_own_size", test_tp_fit_own_size},
    {"ui.text.fit_box_back_and_forth", test_tp_fit_box_back_and_forth},
    {"ui.text.fit_no_relayout", test_tp_fit_no_relayout},
    {"ui.text.fit_overflow", test_tp_fit_overflow},
    {"ui.text.fit_follows_changes", test_tp_fit_follows_changes},
    {"ui.text.fit_animated_box", test_tp_fit_animated_box},
    {"ui.text.fit_semantics", test_tp_fit_semantics},
    {"ui.text.fit_out_of_memory", test_tp_fit_out_of_memory},
    {"ui.text.select_from_code", test_tp_select_from_code},
    {"ui.text.selection_is_told", test_tp_selection_is_told},
    {"ui.text.focus_after_enabling", test_tp_focus_after_enabling},
    {"ui.text.decorations_props", test_tp_decorations_props},
    {"ui.text.justify_rearrange", test_tp_justify_rearrange},
    {"ui.text.selectable_rfc0045", test_tp_selectable_rfc0045},
    {"ui.text.select_drag_ends", test_tp_select_drag_ends},
    {"ui.text.lines_and_what_belongs_to_them", test_tp_lines_and_what_belongs_to_them},
};
LNV_TEST_SUITE_COUNT(ui_text_props);
