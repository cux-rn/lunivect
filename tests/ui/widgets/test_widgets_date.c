/*
 * Lunivect UI tests - the style of dates, Calendar and DateTimePicker (RFC-0041).
 * SPDX-License-Identifier: MIT
 *
 * Nothing here looks at the language or the clock of the computer: `today` is given, the style is the default or one of these.
 */
#include "ui_date_style.h"
#include "ui_internal.h"
#include "lnv_test.h"
#include "test_feature_font.h"

#include "lunivect/gpu.h"
#include "lunivect/render2d.h"
#include "lunivect/ui_pickers.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ==== The style (section 5) ================================================================== */

typedef struct DwUi {
    LnvTrackingAllocator tr;
    LnvContext *ctx;
    LnvGpuDevice *dev;       /* these five only if something is drawn */
    LnvRender2D *r2d;
    LnvTextEngine *te;
    LnvFontCollection *fc;
    LnvGpuTexture tex;
    uint8_t *ttf;
    LnvUi *ui;
    LnvNode node;            /* the control under test */
    LnvPointerType pointer;  /* what dw_pointer sends */
    int64_t t;
    uint32_t changes, commits;
    char at_change[32];      /* its value in onChange */
    uint32_t announced;
    char announcement[64];
} DwUi;

static bool dw_open_ex(DwUi *f, bool gpu)
{
    LnvContextDesc cd = lnv_context_desc_default();
    LnvUiDesc ud = lnv_ui_desc_default();
    memset(f, 0, sizeof(*f));
    lnv_tracking_allocator_init(&f->tr, lnv_default_allocator());
    cd.allocator = &f->tr.iface;
    cd.flags = LNV_CONTEXT_CHECK_THREAD;
    if (lnv_context_create(&cd, &f->ctx) != LNV_OK) {
        lnv_test_fail(__FILE__, __LINE__, "no context");
        return false;
    }
    if (gpu) {
        LnvGpuDeviceDesc gd = lnv_gpu_device_desc_default();
        LnvGpuTextureDesc td;
        LnvFontSource src;
        LnvFontCollectionDesc fcd = lnv_font_collection_desc_default();
        size_t size = 0u;
#if !defined(__APPLE__) && !defined(__ANDROID__)
        gd.flags = LNV_GPU_DEVICE_SOFTWARE;
#endif
        if (lnv_gpu_device_create(f->ctx, &gd, &f->dev) != LNV_OK || lnv_render2d_create(f->dev, NULL, &f->r2d) != LNV_OK) {
            printf("  SKIP: no GPU device\n");
            lnv_gpu_device_destroy(f->dev);
            lnv_context_destroy(f->ctx);
            lnv_tracking_allocator_destroy(&f->tr);
            return false;
        }
        ud.render2d = f->r2d;
        memset(&td, 0, sizeof(td));
        td.size = (uint32_t)sizeof(td);
        td.width = td.height = 256u;
        td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
        td.usage = LNV_GPU_TEXTURE_RENDER_TARGET;
        LNV_CHECK_OK(lnv_gpu_texture_create(f->dev, &td, NULL, &f->tex));
        memset(&src, 0, sizeof(src));
        f->ttf = lnv_build_synth_features_ttf("LnvFeatures", &size);
        src.data = f->ttf;
        src.data_size = size;
        fcd.sources = &src;
        fcd.source_count = 1u;
        fcd.flags = LNV_FONT_COLLECTION_NO_SYSTEM;
        LNV_CHECK_OK(lnv_text_engine_create(f->ctx, NULL, &f->te));
        LNV_CHECK_OK(lnv_font_collection_create(f->te, &fcd, &f->fc));
        ud.text = f->te;
        ud.fonts = f->fc;
    }
    if (lnv_ui_create(f->ctx, &ud, &f->ui) != LNV_OK) {
        lnv_test_fail(__FILE__, __LINE__, "no UI");
        return false;
    }
    return true;
}

static bool dw_open(DwUi *f) { return dw_open_ex(f, false); }

static void dw_close(DwUi *f)
{
    LnvAllocStats st;
    lnv_ui_destroy(f->ui);
    lnv_font_collection_release(f->fc);
    lnv_text_engine_destroy(f->te);
    if (f->dev != NULL) lnv_gpu_texture_destroy(f->dev, f->tex);
    lnv_render2d_destroy(f->r2d);
    lnv_gpu_device_destroy(f->dev);
    free(f->ttf);
    lnv_context_destroy(f->ctx);
    lnv_tracking_allocator_stats(&f->tr, &st);
    LNV_CHECK_EQ_INT(st.live_count, 0);
    lnv_tracking_allocator_destroy(&f->tr);
}

static void test_date_style_checks(void)
{
    static const struct { uint32_t index; const char *text; bool ok; } cases[] = {
        {LNV_DATE_STR_MONTHS_, NULL, false},
        {LNV_DATE_STR_WEEKDAYS_SHORT_ + 6u, "\xC3", false},
        {LNV_DATE_STR_PM_, "", true},
        {LNV_DATE_STR_DATE_, "d.M.yyyy", true},
        {LNV_DATE_STR_DATE_, "", false},
        {LNV_DATE_STR_DATE_, "d.M", false},
        {LNV_DATE_STR_DATE_, "d.M.yy", false},
        {LNV_DATE_STR_DATE_, "d. MMMM yyyy", false},
        {LNV_DATE_STR_DATE_, "dddd d.M.yyyy", false},
        {LNV_DATE_STR_DATE_, "d.M.yyyy d", false},
        {LNV_DATE_STR_DATE_, "d.M.yyyy H", false},
        {LNV_DATE_STR_DATE_, "d.M.yyyy 'x", false},
        {LNV_DATE_STR_MONTH_YEAR_, "yyyy/MM", true},
        {LNV_DATE_STR_MONTH_YEAR_, "MMMM", false},
        {LNV_DATE_STR_MONTH_YEAR_, "d MMMM yyyy", false},
        {LNV_DATE_STR_FULL_DATE_, "dddd d/M/yyyy", true},
        {LNV_DATE_STR_FULL_DATE_, "d MMMM yyyy", false},
        {LNV_DATE_STR_FULL_DATE_, "dddd d MMMM yyyy HH:mm", false},
        {LNV_DATE_STR_TIME_, "tt h:mm", true},
        {LNV_DATE_STR_TIME_, "HH:mm tt", true},
        {LNV_DATE_STR_TIME_, "h:mm", false},
        {LNV_DATE_STR_TIME_, "HH", false},
        {LNV_DATE_STR_TIME_, "HH:mm:ss", false},
        {LNV_DATE_STR_TIME_, "H h:mm tt", false},
        {LNV_DATE_STR_TIME_SECONDS_, "h:mm:ss tt", true},
        {LNV_DATE_STR_TIME_SECONDS_, "HH:mm", false},
    };
    DwUi f;
    char text[LNV_DATE_STR_MAX_BYTES_ + 2u];
    size_t i;
    if (!dw_open(&f)) return;
    for (i = 0u; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        LnvDateStyle style = *lnv_date_style_default();
        const LnvDateStyle *before = lnv_ui_date_style_(f.ui);
        LnvResult r;
        lnv_date_style_set_string_(&style, cases[i].index, cases[i].text);
        r = lnv_ui_set_date_style(f.ui, &style);
        if (r != (cases[i].ok ? LNV_OK : LNV_ERR_INVALID_ARGUMENT)) {
            lnv_test_failf(__FILE__, __LINE__, "string %u = \"%s\": %d", (unsigned)cases[i].index, cases[i].text != NULL ? cases[i].text : "NULL", (int)r);
        }
        if (cases[i].ok) LNV_CHECK(strcmp(lnv_date_style_string_(lnv_ui_date_style_(f.ui), cases[i].index), cases[i].text) == 0);
        else LNV_CHECK(lnv_ui_date_style_(f.ui) == before);
    }
    {
        LnvDateStyle style = *lnv_date_style_default();
        memset(text, 'a', sizeof(text));
        text[LNV_DATE_STR_MAX_BYTES_ + 1u] = '\0';
        style.am = text;
        LNV_CHECK_EQ_INT(lnv_ui_set_date_style(f.ui, &style), LNV_ERR_INVALID_ARGUMENT);
        text[LNV_DATE_STR_MAX_BYTES_] = '\0';
        LNV_CHECK_OK(lnv_ui_set_date_style(f.ui, &style));
        style.first_day_of_week = 7u;
        LNV_CHECK_EQ_INT(lnv_ui_set_date_style(f.ui, &style), LNV_ERR_INVALID_ARGUMENT);
        style.first_day_of_week = LNV_WEEKDAY_SATURDAY;
        style.size = (uint32_t)offsetof(LnvDateStyle, time_seconds);
        LNV_CHECK_EQ_INT(lnv_ui_set_date_style(f.ui, &style), LNV_ERR_INVALID_ARGUMENT);
        style.size = (uint32_t)sizeof(style) + 16u;   /* from a later version */
        LNV_CHECK_OK(lnv_ui_set_date_style(f.ui, &style));
        LNV_CHECK_EQ_INT(lnv_ui_date_style_(f.ui)->first_day_of_week, LNV_WEEKDAY_SATURDAY);
        LNV_CHECK_EQ_INT(lnv_ui_date_style_(f.ui)->size, sizeof(LnvDateStyle));
    }
    LNV_CHECK_EQ_INT(lnv_ui_set_date_style(NULL, NULL), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_OK(lnv_ui_set_date_style(f.ui, NULL));
    LNV_CHECK(lnv_ui_date_style_(f.ui) == lnv_date_style_default());
    dw_close(&f);
}

/* The UI has its own copy, keeps the old one if there is no memory, and does not change while it can only be read. */
static void test_date_style_copy(void)
{
    DwUi f;
    LnvDateStyle style = *lnv_date_style_default();
    char months[12][8], date[16];
    uint32_t i;
    if (!dw_open(&f)) return;
    for (i = 0u; i < 12u; ++i) {
        (void)snprintf(months[i], sizeof(months[i]), "m%u", (unsigned)i);
        style.months[i] = months[i];
    }
    (void)snprintf(date, sizeof(date), "d.M.yyyy");
    style.date = date;
    LNV_CHECK_OK(lnv_ui_set_date_style(f.ui, &style));
    memset(months, 'x', sizeof(months));
    memset(date, 'x', sizeof(date));
    LNV_CHECK(strcmp(lnv_ui_date_style_(f.ui)->months[11], "m11") == 0);
    LNV_CHECK(strcmp(lnv_ui_date_style_(f.ui)->date, "d.M.yyyy") == 0);

    lnv_tracking_allocator_fail_after(&f.tr, 0);
    LNV_CHECK_EQ_INT(lnv_ui_set_date_style(f.ui, lnv_date_style_default()), LNV_ERR_OUT_OF_MEMORY);
    lnv_tracking_allocator_fail_after(&f.tr, -1);
    LNV_CHECK(strcmp(lnv_ui_date_style_(f.ui)->date, "d.M.yyyy") == 0);

    lnv_ui_begin_read_only_(f.ui);
    LNV_CHECK_EQ_INT(lnv_ui_set_date_style(f.ui, NULL), LNV_ERR_PRECONDITION);
    lnv_ui_end_read_only_(f.ui);
    LNV_CHECK(strcmp(lnv_ui_date_style_(f.ui)->date, "d.M.yyyy") == 0);

    /* The two steps that LnvApp takes. */
    LNV_CHECK_OK(lnv_ui_date_style_prepare_(f.ui, NULL, "test"));
    LNV_CHECK_OK(lnv_ui_date_style_prepare_(f.ui, lnv_date_style_default(), "test"));
    LNV_CHECK(strcmp(lnv_ui_date_style_(f.ui)->date, "d.M.yyyy") == 0);
    lnv_ui_date_style_finish_(f.ui, false);
    LNV_CHECK(strcmp(lnv_ui_date_style_(f.ui)->date, "d.M.yyyy") == 0);
    LNV_CHECK_OK(lnv_ui_date_style_prepare_(f.ui, lnv_date_style_default(), "test"));
    lnv_ui_date_style_finish_(f.ui, true);
    LNV_CHECK(strcmp(lnv_ui_date_style_(f.ui)->date, "yyyy-MM-dd") == 0);
    dw_close(&f);   /* frees the style */
}

/* ==== Calendar (section 6) =================================================================== */

#define DW_DAY_(serial) ((serial) + 16u)   /* the number of a day among the virtual children */

static void dw_step(DwUi *f, int64_t dt_ns)
{
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    f->t += dt_ns;
    fi.width = 600.0f;
    fi.height = 500.0f;
    fi.content_scale = 1.0f;
    fi.time_ns = f->t;
    LNV_CHECK_OK(lnv_ui_begin_frame(f->ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(f->ui));
}

static void dw_draw(DwUi *f)
{
    LnvRender2DTarget rt;
    LnvCanvas *canvas = NULL;
    memset(&rt, 0, sizeof(rt));
    rt.size = (uint32_t)sizeof(rt);
    rt.texture = f->tex;
    rt.load = LNV_GPU_LOAD_CLEAR;
    rt.content_scale = 1.0f;
    LNV_REQUIRE(lnv_gpu_begin_frame(f->dev, NULL) == LNV_OK);
    LNV_REQUIRE(lnv_render2d_begin(f->r2d, &rt, &canvas) == LNV_OK);
    LNV_CHECK_OK(lnv_ui_draw(f->ui, canvas));
    LNV_CHECK_OK(lnv_render2d_end(f->r2d, canvas, NULL));
    LNV_CHECK_OK(lnv_gpu_end_frame(f->dev));
}

static void dw_key(DwUi *f, LnvKey key, LnvKeyMods mods)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    f->t += LNV_NS_PER_MS;
    ev.type = LNV_EVENT_KEY_DOWN;
    ev.timestamp_ns = f->t;
    ev.u.key.key = key;
    ev.u.key.mods = mods;
    LNV_CHECK_OK(lnv_ui_push_event(f->ui, &ev));
    ev.type = LNV_EVENT_KEY_UP;
    LNV_CHECK_OK(lnv_ui_push_event(f->ui, &ev));
    dw_step(f, LNV_NS_PER_MS);
}

static void dw_pointer(DwUi *f, LnvEventType type, LnvVec2 at, LnvPointerButton button, float wheel)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    f->t += LNV_NS_PER_MS;
    ev.type = type;
    ev.timestamp_ns = f->t;
    ev.u.pointer.pointer_type = f->pointer;
    ev.u.pointer.x = at.x;
    ev.u.pointer.y = at.y;
    ev.u.pointer.button = button;
    ev.u.pointer.wheel_y = wheel;
    LNV_CHECK_OK(lnv_ui_push_event(f->ui, &ev));
}

static void dw_wheel(DwUi *f, LnvVec2 at, float notches)
{
    dw_pointer(f, LNV_EVENT_POINTER_WHEEL, at, LNV_BUTTON_NONE, notches);
    dw_step(f, LNV_NS_PER_MS);
}

static void dw_click(DwUi *f, LnvVec2 at)
{
    dw_pointer(f, LNV_EVENT_POINTER_MOVE, at, LNV_BUTTON_NONE, 0.0f);
    dw_pointer(f, LNV_EVENT_POINTER_DOWN, at, LNV_BUTTON_LEFT, 0.0f);
    dw_pointer(f, LNV_EVENT_POINTER_UP, at, LNV_BUTTON_LEFT, 0.0f);
    dw_step(f, LNV_NS_PER_MS);
}

static LnvSemanticInfo dw_info(DwUi *f, LnvNode node, uint32_t sub)
{
    LnvSemanticInfo si = lnv_semantic_info_init();
    const LnvResult r = lnv_ui_semantic_info(f->ui, lnv_semantic_id_virtual(node, sub), &si);
    if (r != LNV_OK) {
        lnv_test_failf(__FILE__, __LINE__, "part %u: %d", (unsigned)sub, (int)r);
        si.base.name = "";
    }
    return si;
}

static LnvVec2 dw_middle(DwUi *f, LnvNode node, uint32_t sub)
{
    const LnvRect r = dw_info(f, node, sub).bounds_dip;
    LNV_CHECK(r.w > 0.0f && r.h > 0.0f);
    return lnv_vec2(r.x + r.w * 0.5f, r.y + r.h * 0.5f);
}

static uint32_t dw_day(int32_t year, uint32_t month, uint32_t day)
{
    LnvDate first, d;
    first.year = 1;
    first.month = first.day = 1u;
    d.year = year;
    d.month = (uint8_t)month;
    d.day = (uint8_t)day;
    LNV_CHECK(lnv_date_is_valid(d));
    return DW_DAY_((uint32_t)lnv_date_days_between(first, d));
}

static const char *dw_text(DwUi *f, LnvNode node, LnvPropId prop)
{
    LnvValue v;
    LNV_CHECK_OK(lnv_node_get(f->ui, node, prop, &v));
    LNV_CHECK_EQ_INT(v.type, LNV_VALUE_STRING);
    return v.u.str.ptr != NULL ? v.u.str.ptr : "";
}

/* The current day, which has the focus in the semantics, as 2026-12-25. In the other views the text of the cell. */
static const char *dw_cursor(DwUi *f, LnvNode node)
{
    static char buf[64];
    const uint32_t sub = lnv_ui_semantic_focused(f->ui).sub_id;
    LnvDateTime v;
    LnvDate first;
    first.year = 1;
    first.month = first.day = 1u;
    memset(&v, 0, sizeof(v));
    if (sub < 16u) {
        (void)snprintf(buf, sizeof(buf), "%s", dw_info(f, node, sub).base.name);
        return buf;
    }
    LNV_CHECK_OK(lnv_date_add_days(first, (int32_t)(sub - 16u), &v.date));
    LNV_CHECK_OK(lnv_date_time_to_iso(v, LNV_DATE_PARTS_DATE, buf, sizeof(buf), NULL));
    return buf;
}

#define DW_CHECK_STR(got, want)                                                                                              \
    do {                                                                                                                     \
        const char *g_ = (got), *w_ = (want);                                                                                \
        if (strcmp(g_, w_) != 0) lnv_test_failf(__FILE__, __LINE__, "got \"%s\", expected \"%s\"", g_, w_);                   \
    } while (0)

static void dw_on_change(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    DwUi *f = (DwUi *)user;
    LnvValue v;
    if (ev->type == LNV_UI_EVENT_VALUE_COMMITTED) {
        ++f->commits;
        LNV_CHECK_EQ_INT(f->changes, f->commits);
        return;
    }
    ++f->changes;
    LNV_CHECK_OK(lnv_node_get(ui, f->node, LNV_PROP_DATE, &v));
    (void)snprintf(f->at_change, sizeof(f->at_change), "%s", v.u.str.ptr);
}

static void dw_observe(LnvUi *ui, const LnvSemanticEvent *events, uint32_t count, void *user)
{
    DwUi *f = (DwUi *)user;
    uint32_t i;
    LNV_UNUSED(ui);
    for (i = 0u; i < count; ++i) {
        if (events[i].kind != LNV_SEM_EVENT_LIVE_REGION || events[i].announcement == NULL) continue;
        ++f->announced;
        (void)snprintf(f->announcement, sizeof(f->announcement), "%s", events[i].announcement);
    }
}

/* A calendar at 10, 20 with today = 2026-12-25 (a Friday) and the focus. */
static bool dw_open_calendar_ex(DwUi *f, bool rtl, bool gpu)
{
    LnvNode ab = {0u};
    if (!dw_open_ex(f, gpu)) return false;
    if (lnv_ui_register_builtin_widgets(f->ui, LNV_WIDGETS_LAYOUT) != LNV_OK || lnv_ui_register_widget_calendar(f->ui) != LNV_OK ||
        lnv_node_create(f->ui, LNV_WIDGET_ABSOLUTE, &ab) != LNV_OK || lnv_node_create(f->ui, LNV_WIDGET_CALENDAR, &f->node) != LNV_OK) {
        lnv_test_fail(__FILE__, __LINE__, "no calendar");
        dw_close(f);
        return false;
    }
    LNV_CHECK_OK(lnv_node_append(f->ui, lnv_ui_root(f->ui), ab));
    LNV_CHECK_OK(lnv_node_append(f->ui, ab, f->node));
    LNV_CHECK_OK(lnv_node_set_length(f->ui, f->node, LNV_PROP_ABSOLUTE_LEFT, lnv_length_dp(10.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f->ui, f->node, LNV_PROP_ABSOLUTE_TOP, lnv_length_dp(20.0f)));
    LNV_CHECK_OK(lnv_node_set_enum(f->ui, lnv_ui_root(f->ui), LNV_PROP_DIRECTION, rtl ? 2u : 1u));
    LNV_CHECK_OK(lnv_node_set_string(f->ui, f->node, LNV_PROP_TODAY, "2026-12-25"));
    LNV_CHECK_OK(lnv_node_on(f->ui, f->node, LNV_UI_EVENT_CHANGE, 0u, dw_on_change, f, NULL));
    LNV_CHECK_OK(lnv_node_on(f->ui, f->node, LNV_UI_EVENT_VALUE_COMMITTED, 0u, dw_on_change, f, NULL));
    LNV_CHECK_OK(lnv_ui_set_semantic_observer(f->ui, dw_observe, f));
    dw_step(f, 16 * LNV_NS_PER_MS);
    LNV_CHECK_OK(lnv_node_focus(f->ui, f->node, LNV_FOCUS_TAB));
    dw_step(f, 16 * LNV_NS_PER_MS);
    return true;
}

static bool dw_open_calendar(DwUi *f, bool rtl) { return dw_open_calendar_ex(f, rtl, false); }

/* Every key in every view (section 6.4). `views`: how often Ctrl+Up comes first. The calendar goes back to its days for the
 * result, which shows that the day of the month is kept. */
static void test_calendar_keys(void)
{
    static const struct { const char *from; uint32_t views; bool rtl; LnvKey key; LnvKeyMods mods; const char *want; uint32_t want_views; } cases[] = {
        {"2026-12-25", 0u, false, LNV_KEY_LEFT, 0u, "2026-12-24", 0u},
        {"2026-12-25", 0u, false, LNV_KEY_RIGHT, 0u, "2026-12-26", 0u},
        {"2026-12-25", 0u, true, LNV_KEY_LEFT, 0u, "2026-12-26", 0u},
        {"2026-12-25", 0u, true, LNV_KEY_RIGHT, 0u, "2026-12-24", 0u},
        {"2026-12-25", 0u, false, LNV_KEY_UP, 0u, "2026-12-18", 0u},
        {"2026-12-25", 0u, false, LNV_KEY_DOWN, 0u, "2027-01-01", 0u},
        {"2026-12-01", 0u, false, LNV_KEY_LEFT, 0u, "2026-11-30", 0u},
        {"2026-12-25", 0u, false, LNV_KEY_HOME, 0u, "2026-12-21", 0u},
        {"2026-12-25", 0u, false, LNV_KEY_END, 0u, "2026-12-27", 0u},
        {"2026-12-27", 0u, false, LNV_KEY_END, 0u, "2026-12-27", 0u},
        {"2026-12-02", 0u, true, LNV_KEY_HOME, 0u, "2026-11-30", 0u},
        {"2026-12-25", 0u, false, LNV_KEY_PAGEUP, 0u, "2026-11-25", 0u},
        {"2026-12-25", 0u, false, LNV_KEY_PAGEDOWN, 0u, "2027-01-25", 0u},
        {"2026-03-31", 0u, false, LNV_KEY_PAGEUP, 0u, "2026-02-28", 0u},
        {"2024-02-29", 0u, false, LNV_KEY_PAGEUP, LNV_MOD_SHIFT, "2023-02-28", 0u},
        {"2026-12-25", 0u, false, LNV_KEY_PAGEDOWN, LNV_MOD_SHIFT, "2027-12-25", 0u},
        {"2019-02-03", 0u, false, LNV_KEY_HOME, LNV_MOD_CTRL, "2026-12-25", 0u},
        {"2026-12-24", 0u, false, LNV_KEY_UP, LNV_MOD_CTRL, "2026-12-24", 1u},
        {"2026-12-24", 0u, false, LNV_KEY_DOWN, LNV_MOD_CTRL, "2026-12-24", 0u},
        /* the ends of the calendar */
        {"0001-01-01", 0u, false, LNV_KEY_LEFT, 0u, "0001-01-01", 0u},
        {"0001-01-03", 0u, false, LNV_KEY_UP, 0u, "0001-01-01", 0u},
        {"0001-01-03", 0u, false, LNV_KEY_PAGEUP, 0u, "0001-01-01", 0u},
        {"0001-02-03", 0u, false, LNV_KEY_PAGEUP, 0u, "0001-01-03", 0u},
        {"9999-12-31", 0u, false, LNV_KEY_RIGHT, 0u, "9999-12-31", 0u},
        {"9999-12-30", 0u, false, LNV_KEY_DOWN, 0u, "9999-12-31", 0u},
        {"9999-12-30", 0u, false, LNV_KEY_END, 0u, "9999-12-31", 0u},
        {"9999-06-30", 0u, false, LNV_KEY_PAGEDOWN, LNV_MOD_SHIFT, "9999-12-31", 0u},
        /* months */
        {"2026-12-25", 1u, false, LNV_KEY_LEFT, 0u, "2026-11-25", 1u},
        {"2026-12-25", 1u, true, LNV_KEY_LEFT, 0u, "2027-01-25", 1u},
        {"2026-12-25", 1u, false, LNV_KEY_RIGHT, 0u, "2027-01-25", 1u},
        {"2026-12-25", 1u, false, LNV_KEY_UP, 0u, "2026-09-25", 1u},
        {"2026-12-25", 1u, false, LNV_KEY_DOWN, 0u, "2027-03-25", 1u},
        {"2026-12-25", 1u, false, LNV_KEY_HOME, 0u, "2026-01-25", 1u},
        {"2026-02-25", 1u, false, LNV_KEY_END, 0u, "2026-12-25", 1u},
        {"2026-12-25", 1u, false, LNV_KEY_PAGEUP, 0u, "2025-12-25", 1u},
        {"2026-12-25", 1u, false, LNV_KEY_PAGEDOWN, 0u, "2027-12-25", 1u},
        {"2026-12-25", 1u, false, LNV_KEY_RETURN, 0u, "2026-12-25", 0u},
        {"2026-12-25", 1u, false, LNV_KEY_DOWN, LNV_MOD_CTRL, "2026-12-25", 0u},
        {"2026-12-25", 1u, false, LNV_KEY_UP, LNV_MOD_CTRL, "2026-12-25", 2u},
        /* years: 2016 to 2027 */
        {"2026-12-25", 2u, false, LNV_KEY_LEFT, 0u, "2025-12-25", 2u},
        {"2026-12-25", 2u, false, LNV_KEY_RIGHT, 0u, "2027-12-25", 2u},
        {"2026-12-25", 2u, false, LNV_KEY_UP, 0u, "2023-12-25", 2u},
        {"2026-12-25", 2u, false, LNV_KEY_DOWN, 0u, "2029-12-25", 2u},
        {"2026-12-25", 2u, false, LNV_KEY_HOME, 0u, "2016-12-25", 2u},
        {"2024-02-29", 2u, false, LNV_KEY_END, 0u, "2027-02-28", 2u},
        {"2026-12-25", 2u, false, LNV_KEY_PAGEUP, 0u, "2014-12-25", 2u},
        {"2026-12-25", 2u, false, LNV_KEY_PAGEDOWN, 0u, "2038-12-25", 2u},
        {"2026-12-25", 2u, false, LNV_KEY_SPACE, 0u, "2026-12-25", 1u},
        {"2026-12-25", 2u, false, LNV_KEY_UP, LNV_MOD_CTRL, "2026-12-25", 2u},
        {"0003-05-05", 2u, false, LNV_KEY_HOME, 0u, "0001-01-01", 2u},
        {"9998-05-05", 2u, false, LNV_KEY_END, 0u, "9999-12-31", 2u},
        /* not keys of a calendar */
        {"2026-12-25", 0u, false, LNV_KEY_LEFT, LNV_MOD_ALT, "2026-12-25", 0u},
        {"2026-12-25", 0u, false, LNV_KEY_LEFT, LNV_MOD_CTRL, "2026-12-25", 0u},
        {"2026-12-25", 0u, false, LNV_KEY_RIGHT, LNV_MOD_SHIFT, "2026-12-25", 0u},
    };
    size_t i;
    for (i = 0u; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        DwUi f;
        uint32_t k, views = 0u;
        if (!dw_open_calendar(&f, cases[i].rtl)) return;
        LNV_CHECK_OK(lnv_node_set_string(f.ui, f.node, LNV_PROP_DATE, cases[i].from));
        for (k = 0u; k < cases[i].views; ++k) dw_key(&f, LNV_KEY_UP, LNV_MOD_CTRL);
        dw_key(&f, cases[i].key, cases[i].mods);
        while (views < 3u && lnv_ui_semantic_focused(f.ui).sub_id < 16u) {
            dw_key(&f, LNV_KEY_DOWN, LNV_MOD_CTRL);
            ++views;
        }
        if (strcmp(dw_cursor(&f, f.node), cases[i].want) != 0 || views != cases[i].want_views) {
            lnv_test_failf(__FILE__, __LINE__, "case %u: %s, view %u", (unsigned)i, dw_cursor(&f, f.node), (unsigned)views);
        }
        DW_CHECK_STR(dw_text(&f, f.node, LNV_PROP_DATE), cases[i].from);   /* they only move */
        LNV_CHECK_EQ_INT(f.changes, 0);
        dw_close(&f);
    }
}

/* Choosing raises both events once, with the value in place; what cannot be chosen does nothing. */
static void test_calendar_choose(void)
{
    DwUi f;
    LnvDate d;
    if (!dw_open_calendar(&f, false)) return;
    DW_CHECK_STR(dw_cursor(&f, f.node), "2026-12-25");   /* none is chosen: today */
    dw_key(&f, LNV_KEY_LEFT, 0u);
    dw_key(&f, LNV_KEY_RETURN, 0u);
    LNV_CHECK(f.changes == 1u && f.commits == 1u);
    DW_CHECK_STR(f.at_change, "2026-12-24");
    dw_key(&f, LNV_KEY_SPACE, 0u);   /* the same */
    LNV_CHECK(f.changes == 1u && f.commits == 1u);
    dw_click(&f, dw_middle(&f, f.node, dw_day(2027, 1u, 3u)));   /* a day of the next month turns the page */
    LNV_CHECK(f.changes == 2u && f.commits == 2u);
    DW_CHECK_STR(dw_text(&f, f.node, LNV_PROP_DATE), "2027-01-03");
    DW_CHECK_STR(dw_info(&f, f.node, 2u).base.name, "January 2027");
    LNV_CHECK_OK(lnv_calendar_get_date(f.ui, f.node, &d));
    LNV_CHECK(d.year == 2027 && d.month == 1u && d.day == 3u);

    LNV_CHECK_OK(lnv_node_set_string(f.ui, f.node, LNV_PROP_MIN_DATE, "2027-01-02"));
    LNV_CHECK_OK(lnv_node_set_string(f.ui, f.node, LNV_PROP_MAX_DATE, "2027-01-20"));
    dw_step(&f, LNV_NS_PER_MS);
    dw_click(&f, dw_middle(&f, f.node, dw_day(2027, 1u, 21u)));
    dw_click(&f, dw_middle(&f, f.node, dw_day(2027, 1u, 1u)));
    LNV_CHECK(f.changes == 2u && f.commits == 2u);
    dw_click(&f, dw_middle(&f, f.node, dw_day(2027, 1u, 2u)));
    dw_click(&f, dw_middle(&f, f.node, dw_day(2027, 1u, 20u)));
    LNV_CHECK(f.changes == 4u && f.commits == 4u);
    dw_key(&f, LNV_KEY_RIGHT, 0u);
    DW_CHECK_STR(dw_cursor(&f, f.node), "2027-01-20");   /* the limit */
    dw_key(&f, LNV_KEY_PAGEUP, 0u);
    DW_CHECK_STR(dw_cursor(&f, f.node), "2027-01-02");

    /* Pressed here and released there, or with another button: nothing. */
    dw_pointer(&f, LNV_EVENT_POINTER_DOWN, dw_middle(&f, f.node, dw_day(2027, 1u, 5u)), LNV_BUTTON_LEFT, 0.0f);
    dw_pointer(&f, LNV_EVENT_POINTER_UP, dw_middle(&f, f.node, dw_day(2027, 1u, 6u)), LNV_BUTTON_LEFT, 0.0f);
    dw_pointer(&f, LNV_EVENT_POINTER_DOWN, dw_middle(&f, f.node, dw_day(2027, 1u, 5u)), LNV_BUTTON_RIGHT, 0.0f);
    dw_pointer(&f, LNV_EVENT_POINTER_UP, dw_middle(&f, f.node, dw_day(2027, 1u, 5u)), LNV_BUTTON_RIGHT, 0.0f);
    dw_step(&f, LNV_NS_PER_MS);
    LNV_CHECK_EQ_INT(f.changes, 4);
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, f.node, LNV_PROP_ENABLED, false));
    dw_step(&f, LNV_NS_PER_MS);
    dw_click(&f, dw_middle(&f, f.node, dw_day(2027, 1u, 5u)));
    LNV_CHECK_EQ_INT(f.changes, 4);
    dw_close(&f);
}

/* The program: any valid day, also outside the limits, in any order, and without events. */
static void test_calendar_values(void)
{
    static const char *const bad[] = {"2026-12-32", "2026-02-29", "25.12.2026", "2026-12-25T10:00", "10:00", " 2026-12-25", "0000-01-01", "x"};
    static const LnvPropId props[] = {LNV_PROP_DATE, LNV_PROP_MIN_DATE, LNV_PROP_MAX_DATE, LNV_PROP_TODAY};
    DwUi f;
    LnvDate d;
    LnvStore *store = NULL;
    LnvBindingDesc bd = lnv_binding_desc_default();
    LnvValue v;
    size_t i, k;
    if (!dw_open_calendar(&f, false)) return;
    for (k = 0u; k < sizeof(props) / sizeof(props[0]); ++k) {
        LNV_CHECK_OK(lnv_node_set_string(f.ui, f.node, props[k], "2026-12-20"));
        for (i = 0u; i < sizeof(bad) / sizeof(bad[0]); ++i) {
            LNV_CHECK_EQ_INT(lnv_node_set_string(f.ui, f.node, props[k], bad[i]), LNV_ERR_INVALID_ARGUMENT);
            DW_CHECK_STR(dw_text(&f, f.node, props[k]), "2026-12-20");
        }
    }
    dw_step(&f, LNV_NS_PER_MS);
    LNV_CHECK((dw_info(&f, f.node, dw_day(2026, 12u, 20u)).base.states & (LNV_SEM_STATE_SELECTED | LNV_SEM_STATE_DISABLED)) == LNV_SEM_STATE_SELECTED);
    LNV_CHECK_OK(lnv_node_set_string(f.ui, f.node, LNV_PROP_DATE, "2030-05-06"));   /* behind maxDate */
    dw_step(&f, LNV_NS_PER_MS);
    DW_CHECK_STR(dw_cursor(&f, f.node), "2030-05-06");
    LNV_CHECK((dw_info(&f, f.node, dw_day(2030, 5u, 6u)).base.states & (LNV_SEM_STATE_SELECTED | LNV_SEM_STATE_DISABLED)) ==
              (LNV_SEM_STATE_SELECTED | LNV_SEM_STATE_DISABLED));
    dw_key(&f, LNV_KEY_LEFT, 0u);
    DW_CHECK_STR(dw_cursor(&f, f.node), "2026-12-20");   /* the only one between the limits */

    /* The limits the wrong way round: nothing can be chosen, but one can look around. */
    LNV_CHECK_OK(lnv_node_set_string(f.ui, f.node, LNV_PROP_MIN_DATE, "2027-12-20"));
    dw_key(&f, LNV_KEY_PAGEUP, 0u);
    DW_CHECK_STR(dw_cursor(&f, f.node), "2026-11-20");
    dw_key(&f, LNV_KEY_RETURN, 0u);
    dw_click(&f, dw_middle(&f, f.node, dw_day(2026, 11u, 11u)));
    LNV_CHECK_EQ_INT(f.changes, 0);
    LNV_CHECK_OK(lnv_node_set_string(f.ui, f.node, LNV_PROP_MIN_DATE, ""));
    LNV_CHECK_OK(lnv_node_set_string(f.ui, f.node, LNV_PROP_MAX_DATE, "2026-10-10"));
    LNV_CHECK_OK(lnv_calendar_set_date(f.ui, f.node, NULL));
    dw_step(&f, LNV_NS_PER_MS);
    DW_CHECK_STR(dw_text(&f, f.node, LNV_PROP_DATE), "");
    DW_CHECK_STR(dw_cursor(&f, f.node), "2026-10-10");   /* none chosen, and today (12-20) is behind the limit */
    LNV_CHECK_OK(lnv_calendar_get_date(f.ui, f.node, &d));
    LNV_CHECK(d.year == 0 && d.month == 0u && d.day == 0u);
    LNV_CHECK_OK(lnv_node_set_string(f.ui, f.node, LNV_PROP_MAX_DATE, ""));
    LNV_CHECK_OK(lnv_node_set_string(f.ui, f.node, LNV_PROP_TODAY, "2026-08-09"));
    dw_step(&f, LNV_NS_PER_MS);
    DW_CHECK_STR(dw_cursor(&f, f.node), "2026-08-09");

    d.year = 2026;
    d.month = 2u;
    d.day = 29u;
    LNV_CHECK_EQ_INT(lnv_calendar_set_date(f.ui, f.node, &d), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_calendar_set_date(f.ui, lnv_ui_root(f.ui), NULL), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_calendar_get_date(f.ui, lnv_ui_root(f.ui), &d), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_calendar_get_date(f.ui, f.node, NULL), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_calendar_set_day_flags(f.ui, lnv_ui_root(f.ui), NULL, NULL), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_calendar_days_changed(f.ui, lnv_ui_root(f.ui)), LNV_ERR_INVALID_ARGUMENT);

    /* Bound both ways. */
    LNV_REQUIRE(lnv_store_create(f.ctx, NULL, &store) == LNV_OK);
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_STRING;
    v.u.str.ptr = "2025-03-04";
    v.u.str.len = 10u;
    LNV_CHECK_OK(lnv_store_set(store, "day", &v));
    bd.path = "day";
    bd.model = lnv_store_model(store);
    bd.mode = LNV_BINDING_TWO_WAY;
    LNV_CHECK_OK(lnv_node_bind(f.ui, f.node, LNV_PROP_DATE, &bd, NULL));
    dw_step(&f, LNV_NS_PER_MS);
    DW_CHECK_STR(dw_cursor(&f, f.node), "2025-03-04");
    LNV_CHECK_EQ_INT(f.changes, 0);
    dw_key(&f, LNV_KEY_RIGHT, 0u);
    dw_key(&f, LNV_KEY_RETURN, 0u);
    LNV_CHECK_EQ_INT(f.changes, 1);
    LNV_CHECK_OK(lnv_store_get(store, "day", &v));
    DW_CHECK_STR(v.u.str.ptr, "2025-03-05");
    v.u.str.ptr = "2025-07-08";
    LNV_CHECK_OK(lnv_store_set(store, "day", &v));
    dw_step(&f, LNV_NS_PER_MS);
    DW_CHECK_STR(dw_cursor(&f, f.node), "2025-07-08");
    LNV_CHECK_EQ_INT(f.changes, 1);
    LNV_CHECK_OK(lnv_node_clear(f.ui, f.node, LNV_PROP_DATE));
    lnv_store_destroy(store);
    dw_close(&f);
}

/* The head: the arrows turn a page of each view and stop at the limits, the title goes up, a cell goes down. */
static void test_calendar_views(void)
{
    uint32_t rtl;
    for (rtl = 0u; rtl < 2u; ++rtl) {
        DwUi f;
        LnvVec2 prev, next, title;
        if (!dw_open_calendar(&f, rtl != 0u)) return;
        prev = dw_middle(&f, f.node, 1u);
        title = dw_middle(&f, f.node, 2u);
        next = dw_middle(&f, f.node, 3u);
        LNV_CHECK((prev.x < title.x) == (rtl == 0u) && (title.x < next.x) == (rtl == 0u));
        dw_click(&f, next);
        DW_CHECK_STR(dw_info(&f, f.node, 2u).base.name, "January 2027");
        DW_CHECK_STR(dw_cursor(&f, f.node), "2027-01-25");
        LNV_CHECK_EQ_INT(f.announced, 1);
        DW_CHECK_STR(f.announcement, "January 2027");
        dw_click(&f, prev);
        dw_click(&f, prev);
        DW_CHECK_STR(dw_cursor(&f, f.node), "2026-11-25");
        dw_key(&f, LNV_KEY_PAGEDOWN, 0u);
        LNV_CHECK_EQ_INT(f.announced, 3);   /* not by the keyboard */
        dw_click(&f, title);
        DW_CHECK_STR(dw_info(&f, f.node, 2u).base.name, "2026");
        DW_CHECK_STR(dw_cursor(&f, f.node), "December");
        dw_click(&f, prev);
        DW_CHECK_STR(dw_info(&f, f.node, 2u).base.name, "2025");
        dw_click(&f, title);
        DW_CHECK_STR(dw_info(&f, f.node, 2u).base.name, "2016 \xE2\x80\x93 2027");
        DW_CHECK_STR(dw_cursor(&f, f.node), "2025");
        dw_click(&f, title);   /* there is nothing above */
        dw_click(&f, next);
        DW_CHECK_STR(dw_info(&f, f.node, 2u).base.name, "2028 \xE2\x80\x93 2039");
        DW_CHECK_STR(dw_cursor(&f, f.node), "2037");
        LNV_CHECK_NEAR(dw_info(&f, f.node, 4u).bounds_dip.x, rtl != 0u ? 178.0f : 10.0f, 0.01f);
        dw_click(&f, dw_middle(&f, f.node, 4u));           /* 2028 */
        DW_CHECK_STR(dw_info(&f, f.node, 2u).base.name, "2028");
        dw_click(&f, dw_middle(&f, f.node, 4u + 1u));      /* February */
        DW_CHECK_STR(dw_cursor(&f, f.node), "2028-02-25");
        LNV_CHECK_EQ_INT(f.changes, 0);

        LNV_CHECK_OK(lnv_node_set_string(f.ui, f.node, LNV_PROP_MIN_DATE, "2028-02-10"));
        LNV_CHECK_OK(lnv_node_set_string(f.ui, f.node, LNV_PROP_MAX_DATE, "2028-03-10"));
        dw_step(&f, LNV_NS_PER_MS);
        LNV_CHECK((dw_info(&f, f.node, 1u).base.states & LNV_SEM_STATE_DISABLED) != 0u);
        LNV_CHECK((dw_info(&f, f.node, 3u).base.states & LNV_SEM_STATE_DISABLED) == 0u);
        dw_click(&f, prev);
        DW_CHECK_STR(dw_cursor(&f, f.node), "2028-02-25");
        dw_click(&f, next);
        DW_CHECK_STR(dw_cursor(&f, f.node), "2028-03-10");
        LNV_CHECK((dw_info(&f, f.node, 3u).base.states & LNV_SEM_STATE_DISABLED) != 0u);
        dw_click(&f, title);
        LNV_CHECK((dw_info(&f, f.node, 4u).base.states & LNV_SEM_STATE_DISABLED) != 0u);   /* January */
        LNV_CHECK((dw_info(&f, f.node, 5u).base.states & LNV_SEM_STATE_DISABLED) == 0u);
        dw_click(&f, dw_middle(&f, f.node, 4u));
        DW_CHECK_STR(dw_info(&f, f.node, 2u).base.name, "2028");
        dw_close(&f);
    }
}

/* A notch of the wheel is a page, only with the focus; a touchpad sends parts of one. */
static void test_calendar_wheel(void)
{
    DwUi f;
    LnvVec2 at;
    int i;
    if (!dw_open_calendar(&f, false)) return;
    at = dw_middle(&f, f.node, 2u);
    dw_wheel(&f, at, 1.0f);
    DW_CHECK_STR(dw_cursor(&f, f.node), "2026-11-25");
    dw_wheel(&f, at, -2.0f);
    DW_CHECK_STR(dw_cursor(&f, f.node), "2027-01-25");
    for (i = 0; i < 9; ++i) dw_wheel(&f, at, 0.1f);
    DW_CHECK_STR(dw_cursor(&f, f.node), "2027-01-25");
    dw_wheel(&f, at, 0.1f);
    DW_CHECK_STR(dw_cursor(&f, f.node), "2026-12-25");
    dw_wheel(&f, at, 0.9f);
    dw_wheel(&f, at, -0.9f);   /* the other way: begins anew */
    DW_CHECK_STR(dw_cursor(&f, f.node), "2026-12-25");
    dw_wheel(&f, at, -0.1f);
    DW_CHECK_STR(dw_cursor(&f, f.node), "2027-01-25");
    dw_wheel(&f, at, 1.0f);
    {
        LnvNode none = {0u};
        LNV_CHECK_OK(lnv_node_focus(f.ui, none, LNV_FOCUS_PROGRAM));
        dw_wheel(&f, at, 1.0f);
        LNV_CHECK_OK(lnv_node_focus(f.ui, f.node, LNV_FOCUS_PROGRAM));
        DW_CHECK_STR(dw_cursor(&f, f.node), "2026-12-25");
        dw_wheel(&f, at, 0.6f);
        LNV_CHECK_OK(lnv_node_focus(f.ui, none, LNV_FOCUS_PROGRAM));   /* half a notch is forgotten */
        LNV_CHECK_OK(lnv_node_focus(f.ui, f.node, LNV_FOCUS_PROGRAM));
        dw_wheel(&f, at, 0.6f);
        DW_CHECK_STR(dw_cursor(&f, f.node), "2026-12-25");
    }
    dw_close(&f);
}

typedef struct DwDays {
    DwUi *f;
    uint32_t calls;
    uint32_t again;          /* call lnv_calendar_days_changed in the first of so many rounds */
    LnvDate first, last;
} DwDays;

static LnvCalendarDayFlags dw_day_flags(void *user, LnvDate date)
{
    DwDays *d = (DwDays *)user;
    LnvUi *ui = d->f->ui;
    if (d->calls++ % 42u == 0u) {
        d->first = date;
        LNV_CHECK_EQ_INT(lnv_node_set_string(ui, d->f->node, LNV_PROP_DATE, "2020-01-01"), LNV_ERR_PRECONDITION);
        LNV_CHECK_EQ_INT(lnv_calendar_set_date(ui, d->f->node, &date), LNV_ERR_PRECONDITION);
        LNV_CHECK_EQ_INT(lnv_calendar_set_day_flags(ui, d->f->node, NULL, NULL), LNV_ERR_PRECONDITION);
        lnv_node_destroy(ui, d->f->node);
        LNV_CHECK(lnv_ui_get_node_(ui, d->f->node) != NULL);
        if (d->again > 0u) {
            --d->again;
            LNV_CHECK_OK(lnv_calendar_days_changed(ui, d->f->node));
        }
    }
    d->last = date;
    return date.day == 24u ? LNV_CALENDAR_DAY_DISABLED | LNV_CALENDAR_DAY_MARKED | 0x100u : 0u;
}

/* The application is asked once for each page, and again when it says so, also from the function itself. */
static void test_calendar_day_flags(void)
{
    DwUi f;
    DwDays days;
    if (!dw_open_calendar(&f, false)) return;
    memset(&days, 0, sizeof(days));
    days.f = &f;
    LNV_CHECK_OK(lnv_calendar_set_day_flags(f.ui, f.node, dw_day_flags, &days));
    dw_step(&f, LNV_NS_PER_MS);
    LNV_CHECK((dw_info(&f, f.node, dw_day(2026, 12u, 24u)).base.states & LNV_SEM_STATE_DISABLED) != 0u);
    LNV_CHECK((dw_info(&f, f.node, dw_day(2026, 12u, 23u)).base.states & LNV_SEM_STATE_DISABLED) == 0u);
    LNV_CHECK_EQ_INT(days.calls, 42);
    LNV_CHECK(days.first.year == 2026 && days.first.month == 11u && days.first.day == 30u);
    LNV_CHECK(days.last.year == 2027 && days.last.month == 1u && days.last.day == 10u);
    dw_click(&f, dw_middle(&f, f.node, dw_day(2026, 12u, 24u)));
    LNV_CHECK_EQ_INT(f.changes, 0);
    dw_key(&f, LNV_KEY_LEFT, 0u);
    DW_CHECK_STR(dw_cursor(&f, f.node), "2026-12-24");   /* one can go there and hear why nothing happens */
    dw_key(&f, LNV_KEY_RETURN, 0u);
    LNV_CHECK_EQ_INT(f.changes, 0);
    dw_key(&f, LNV_KEY_RIGHT, 0u);
    dw_key(&f, LNV_KEY_RETURN, 0u);
    LNV_CHECK_EQ_INT(f.changes, 1);
    LNV_CHECK_EQ_INT(days.calls, 42);
    dw_key(&f, LNV_KEY_PAGEDOWN, 0u);
    dw_key(&f, LNV_KEY_RETURN, 0u);
    LNV_CHECK_EQ_INT(days.calls, 84);

    LNV_CHECK_OK(lnv_calendar_days_changed(f.ui, f.node));
    LNV_CHECK_EQ_INT(days.calls, 84);   /* not at once */
    days.again = 1u;
    dw_key(&f, LNV_KEY_RETURN, 0u);
    (void)dw_info(&f, f.node, dw_day(2027, 1u, 3u));
    (void)dw_info(&f, f.node, dw_day(2027, 1u, 4u));
    LNV_CHECK(days.calls == 126u || days.calls == 168u);   /* the update in dw_key comes in between */
    dw_step(&f, LNV_NS_PER_MS);
    (void)dw_info(&f, f.node, dw_day(2027, 1u, 3u));
    LNV_CHECK_EQ_INT(days.calls, 168);
    LNV_CHECK_OK(lnv_calendar_set_day_flags(f.ui, f.node, NULL, NULL));
    dw_step(&f, LNV_NS_PER_MS);
    LNV_CHECK((dw_info(&f, f.node, dw_day(2027, 1u, 24u)).base.states & LNV_SEM_STATE_DISABLED) == 0u);
    LNV_CHECK_EQ_INT(days.calls, 168);

    /* Destroyed while it waits to ask again. */
    days.again = 1u;
    LNV_CHECK_OK(lnv_calendar_set_day_flags(f.ui, f.node, dw_day_flags, &days));
    (void)dw_info(&f, f.node, dw_day(2027, 1u, 24u));
    lnv_node_destroy(f.ui, f.node);
    dw_step(&f, LNV_NS_PER_MS);
    dw_close(&f);
}

/* The first question comes while the calendar is drawn, and the application says right then that the days have changed. */
static void test_calendar_day_flags_in_draw(void)
{
    DwUi f;
    DwDays days;
    int64_t due = 0;
    uint32_t round;
    if (!dw_open_calendar_ex(&f, false, true)) return;
    memset(&days, 0, sizeof(days));
    days.f = &f;
    days.again = 1u;
    LNV_CHECK_OK(lnv_calendar_set_day_flags(f.ui, f.node, dw_day_flags, &days));
    dw_step(&f, LNV_NS_PER_MS);
    LNV_CHECK_EQ_INT(days.calls, 0);
    for (round = 1u; round <= 2u; ++round) {   /* the same answer for the whole picture, then another picture */
        dw_draw(&f);
        LNV_CHECK_EQ_INT(days.calls, 42u * round);
        LNV_CHECK(lnv_ui_needs_frame(f.ui, &due) == (round == 1u));
        dw_step(&f, LNV_NS_PER_MS);
    }
    dw_draw(&f);
    LNV_CHECK_EQ_INT(days.calls, 84);
    dw_close(&f);
}

/* What a screen reader gets, and the style that the names come from. */
static void test_calendar_semantics(void)
{
    DwUi f;
    LnvSemanticId ids[64];
    LnvSemanticInfo si, other;
    LnvDateStyle style = *lnv_date_style_default();
    LnvUiStringEntry entry = {LNV_UI_STR_TODAY, "Heute"};
    LnvVec2 at;
    uint32_t count;
    if (!dw_open_calendar(&f, false)) return;
    si = lnv_semantic_info_init();
    LNV_CHECK_OK(lnv_ui_semantic_info(f.ui, lnv_semantic_id_node(f.node), &si));
    LNV_CHECK_EQ_INT(si.base.role, LNV_ROLE_LIST);
    DW_CHECK_STR(si.base.name, "December 2026");
    LNV_CHECK(si.row_count == 6u && si.col_count == 7u);
    LNV_CHECK_NEAR(si.bounds_dip.w, 252.0f, 0.01f);
    LNV_CHECK_NEAR(si.bounds_dip.h, 224.0f, 0.01f);
    count = lnv_ui_semantic_children_ex(f.ui, lnv_semantic_id_node(f.node), ids, 64u);
    LNV_CHECK_EQ_INT(count, 45);
    LNV_CHECK(ids[0].sub_id == 1u && ids[1].sub_id == 2u && ids[2].sub_id == 3u && ids[3].sub_id == dw_day(2026, 11u, 30u));
    si = dw_info(&f, f.node, 1u);
    LNV_CHECK_EQ_INT(si.base.role, LNV_ROLE_BUTTON);
    DW_CHECK_STR(si.base.name, "Previous");
    DW_CHECK_STR(dw_info(&f, f.node, 3u).base.name, "Next");
    si = dw_info(&f, f.node, dw_day(2026, 12u, 25u));
    other = dw_info(&f, f.node, dw_day(2026, 12u, 3u));
    LNV_CHECK_EQ_INT(si.base.role, LNV_ROLE_LIST_ITEM);
    DW_CHECK_STR(si.base.name, "Friday, 25 December 2026, Today");   /* still there after the other one */
    DW_CHECK_STR(other.base.name, "Thursday, 3 December 2026");
    LNV_CHECK((si.base.states & LNV_SEM_STATE_FOCUSED) != 0u && (si.base.states & LNV_SEM_STATE_SELECTED) == 0u);
    LNV_CHECK_EQ_INT(other.base.states & LNV_SEM_STATE_FOCUSED, 0);
    LNV_CHECK(si.pos_in_set == 25u && si.set_size == 31u && si.row_index == 4u && si.col_index == 5u);
    LNV_CHECK_NEAR(si.bounds_dip.x, 10.0f + 4.0f * 36.0f, 0.01f);
    LNV_CHECK_NEAR(si.bounds_dip.y, 20.0f + 5.0f * 28.0f, 0.01f);
    LNV_CHECK_EQ_INT(lnv_ui_semantic_info(f.ui, lnv_semantic_id_virtual(f.node, dw_day(2025, 12u, 25u)), &si), LNV_ERR_NOT_FOUND);
    LNV_CHECK_EQ_INT(lnv_ui_semantic_info(f.ui, lnv_semantic_id_virtual(f.node, 4u), &si), LNV_ERR_NOT_FOUND);

    LNV_CHECK_OK(lnv_ui_semantic_action_ex(f.ui, lnv_semantic_id_virtual(f.node, dw_day(2026, 12u, 3u)), LNV_SEM_ACTION_SELECT, NULL));
    LNV_CHECK(f.changes == 1u && f.commits == 1u);
    DW_CHECK_STR(dw_text(&f, f.node, LNV_PROP_DATE), "2026-12-03");
    LNV_CHECK((dw_info(&f, f.node, dw_day(2026, 12u, 3u)).base.states & LNV_SEM_STATE_SELECTED) != 0u);
    LNV_CHECK_OK(lnv_ui_semantic_action_ex(f.ui, lnv_semantic_id_virtual(f.node, 3u), LNV_SEM_ACTION_CLICK, NULL));
    DW_CHECK_STR(dw_info(&f, f.node, 2u).base.name, "January 2027");
    LNV_CHECK_EQ_INT(lnv_ui_semantic_action_ex(f.ui, lnv_semantic_id_virtual(f.node, 3u), LNV_SEM_ACTION_EXPAND, NULL), LNV_ERR_UNSUPPORTED);
    LNV_CHECK_OK(lnv_node_set_string(f.ui, f.node, LNV_PROP_MAX_DATE, "2027-01-20"));
    LNV_CHECK_EQ_INT(lnv_ui_semantic_action_ex(f.ui, lnv_semantic_id_virtual(f.node, 3u), LNV_SEM_ACTION_CLICK, NULL), LNV_ERR_PRECONDITION);
    LNV_CHECK_EQ_INT(lnv_ui_semantic_action_ex(f.ui, lnv_semantic_id_virtual(f.node, dw_day(2027, 1u, 21u)), LNV_SEM_ACTION_CLICK, NULL), LNV_ERR_PRECONDITION);
    at = dw_middle(&f, f.node, dw_day(2027, 1u, 21u));
    LNV_CHECK_EQ_INT(lnv_ui_semantic_hit_test(f.ui, at).sub_id, dw_day(2027, 1u, 21u));

    /* Another style and other built-in strings. The week begins on Sunday then, unless the property says something else. */
    LNV_CHECK_OK(lnv_node_set_string(f.ui, f.node, LNV_PROP_MAX_DATE, ""));
    LNV_CHECK_OK(lnv_node_set_string(f.ui, f.node, LNV_PROP_DATE, "2026-12-25"));
    DW_CHECK_STR(dw_info(&f, f.node, dw_day(2026, 12u, 25u)).base.name, "Friday, 25 December 2026, Today");
    style.month_year = "yyyy/MM";
    style.full_date = "dddd d.M.yyyy";
    style.weekdays[5] = "Freitag";
    style.first_day_of_week = LNV_WEEKDAY_SUNDAY;
    LNV_CHECK_OK(lnv_ui_set_date_style(f.ui, &style));
    LNV_CHECK_OK(lnv_ui_set_string_overrides(f.ui, &entry, 1u));
    dw_step(&f, LNV_NS_PER_MS);
    si = dw_info(&f, f.node, dw_day(2026, 12u, 25u));
    DW_CHECK_STR(si.base.name, "Freitag 25.12.2026, Heute");
    LNV_CHECK_EQ_INT(si.col_index, 6);
    DW_CHECK_STR(dw_info(&f, f.node, 2u).base.name, "2026/12");
    LNV_CHECK_OK(lnv_node_set_enum(f.ui, f.node, LNV_PROP_FIRST_DAY_OF_WEEK, LNV_PROP_FIRST_DAY_OF_WEEK_SATURDAY));
    dw_step(&f, LNV_NS_PER_MS);
    LNV_CHECK_EQ_INT(dw_info(&f, f.node, dw_day(2026, 12u, 25u)).col_index, 7);
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, f.node, LNV_PROP_SHOW_WEEK_NUMBERS, true));
    dw_step(&f, LNV_NS_PER_MS);
    si = lnv_semantic_info_init();
    LNV_CHECK_OK(lnv_ui_semantic_info(f.ui, lnv_semantic_id_node(f.node), &si));
    LNV_CHECK_NEAR(si.bounds_dip.w, 284.0f, 0.01f);

    /* The first and the last month have cells without a day. */
    LNV_CHECK_OK(lnv_node_set_string(f.ui, f.node, LNV_PROP_DATE, "0001-01-01"));   /* a Monday, in the third column */
    dw_step(&f, LNV_NS_PER_MS);
    LNV_CHECK_EQ_INT(lnv_ui_semantic_children_ex(f.ui, lnv_semantic_id_node(f.node), ids, 64u), 43);
    LNV_CHECK_EQ_INT(dw_info(&f, f.node, 16u).col_index, 3);
    LNV_CHECK_OK(lnv_node_set_string(f.ui, f.node, LNV_PROP_DATE, "9999-12-31"));   /* a Friday, in the last one */
    dw_step(&f, LNV_NS_PER_MS);
    LNV_CHECK_EQ_INT(lnv_ui_semantic_children_ex(f.ui, lnv_semantic_id_node(f.node), ids, 64u), 38);
    dw_close(&f);
}

typedef struct DwHeard {
    uint32_t kinds[16];
    uint32_t chosen, given_up;   /* the last parts whose SELECTED came and went */
} DwHeard;

static void dw_hear(LnvUi *ui, const LnvSemanticEvent *events, uint32_t count, void *user)
{
    DwHeard *h = (DwHeard *)user;
    uint32_t i;
    LNV_UNUSED(ui);
    for (i = 0u; i < count; ++i) {
        if ((uint32_t)events[i].kind < 16u) ++h->kinds[events[i].kind];
        if (events[i].kind != LNV_SEM_EVENT_STATE_CHANGED) continue;
        if ((events[i].new_states & ~events[i].old_states & LNV_SEM_STATE_SELECTED) != 0u) h->chosen = events[i].id.sub_id;
        if ((events[i].old_states & ~events[i].new_states & LNV_SEM_STATE_SELECTED) != 0u) h->given_up = events[i].id.sub_id;
    }
}

/* What a screen reader hears while the user goes through the pages, and what it reads there. */
static void test_calendar_is_heard(void)
{
    DwUi f;
    DwHeard h;
    LnvSemanticInfo si;
    if (!dw_open_calendar(&f, false)) return;
    memset(&h, 0, sizeof(h));
    LNV_CHECK_OK(lnv_ui_set_semantic_observer(f.ui, dw_hear, &h));
    DW_CHECK_STR(dw_info(&f, f.node, dw_day(2026, 11u, 30u)).base.name, "Monday, 30 November 2026");
    dw_key(&f, LNV_KEY_LEFT, 0u);
    LNV_CHECK(h.kinds[LNV_SEM_EVENT_FOCUS_CHANGED] > 0u);
    LNV_CHECK(h.kinds[LNV_SEM_EVENT_NAME_CHANGED] == 0u && h.kinds[LNV_SEM_EVENT_STRUCTURE_CHANGED] == 0u);
    dw_key(&f, LNV_KEY_PAGEDOWN, 0u);
    LNV_CHECK(h.kinds[LNV_SEM_EVENT_NAME_CHANGED] > 0u && h.kinds[LNV_SEM_EVENT_STRUCTURE_CHANGED] > 0u);
    DW_CHECK_STR(dw_info(&f, f.node, dw_day(2027, 1u, 24u)).base.name, "Sunday, 24 January 2027");
    DW_CHECK_STR(dw_info(&f, f.node, dw_day(2026, 12u, 28u)).base.name, "Monday, 28 December 2026");   /* the first cell */
    dw_key(&f, LNV_KEY_RETURN, 0u);
    LNV_CHECK(h.chosen == dw_day(2027, 1u, 24u) && h.given_up == 0u);
    dw_key(&f, LNV_KEY_RIGHT, 0u);
    dw_key(&f, LNV_KEY_RETURN, 0u);
    LNV_CHECK(h.chosen == dw_day(2027, 1u, 25u) && h.given_up == dw_day(2027, 1u, 24u));

    /* The months of the year, some beyond the limits. */
    LNV_CHECK_OK(lnv_node_set_string(f.ui, f.node, LNV_PROP_MIN_DATE, "2027-01-31"));
    LNV_CHECK_OK(lnv_node_set_string(f.ui, f.node, LNV_PROP_MAX_DATE, "2027-11-01"));
    memset(&h, 0, sizeof(h));
    dw_key(&f, LNV_KEY_UP, LNV_MOD_CTRL);
    LNV_CHECK(h.kinds[LNV_SEM_EVENT_NAME_CHANGED] > 0u && h.kinds[LNV_SEM_EVENT_STRUCTURE_CHANGED] > 0u);
    si = dw_info(&f, f.node, 4u + 10u);
    DW_CHECK_STR(si.base.name, "November");
    LNV_CHECK(si.pos_in_set == 11u && si.set_size == 12u && si.row_index == 4u && si.col_index == 2u);
    LNV_CHECK(si.base.actions != 0u && (si.base.states & (LNV_SEM_STATE_DISABLED | LNV_SEM_STATE_SELECTED)) == 0u);
    si = dw_info(&f, f.node, 4u + 11u);
    LNV_CHECK(si.base.actions == 0u && (si.base.states & LNV_SEM_STATE_DISABLED) != 0u);
    si = dw_info(&f, f.node, 4u);
    LNV_CHECK((si.base.states & LNV_SEM_STATE_DISABLED) == 0u && (si.base.states & LNV_SEM_STATE_SELECTED) != 0u);
    LNV_CHECK((dw_info(&f, f.node, 2u).base.states & LNV_SEM_STATE_DISABLED) == 0u);
    dw_key(&f, LNV_KEY_UP, LNV_MOD_CTRL);   /* the years: the title leads nowhere */
    LNV_CHECK((dw_info(&f, f.node, 2u).base.states & LNV_SEM_STATE_DISABLED) != 0u);
    dw_key(&f, LNV_KEY_DOWN, LNV_MOD_CTRL);
    LNV_CHECK_OK(lnv_ui_semantic_action_ex(f.ui, lnv_semantic_id_virtual(f.node, 4u + 10u), LNV_SEM_ACTION_SELECT, NULL));
    DW_CHECK_STR(dw_info(&f, f.node, dw_day(2027, 11u, 1u)).base.name, "Monday, 1 November 2027");
    DW_CHECK_STR(dw_cursor(&f, f.node), "2027-11-01");

    /* A name that the program has given is not replaced by the title. */
    LNV_CHECK_OK(lnv_node_set_string(f.ui, f.node, LNV_PROP_ACCESSIBLE_NAME, "Departure"));
    dw_step(&f, LNV_NS_PER_MS);
    si = lnv_semantic_info_init();
    LNV_CHECK_OK(lnv_ui_semantic_info(f.ui, lnv_semantic_id_node(f.node), &si));
    DW_CHECK_STR(si.base.name, "Departure");

    /* The next year, and the next twelve: the current cell is in the same place, and says something else. */
    dw_key(&f, LNV_KEY_HOME, 0u);
    LNV_CHECK_OK(lnv_node_set_string(f.ui, f.node, LNV_PROP_MIN_DATE, ""));
    LNV_CHECK_OK(lnv_node_set_string(f.ui, f.node, LNV_PROP_MAX_DATE, ""));
    dw_key(&f, LNV_KEY_UP, LNV_MOD_CTRL);
    memset(&h, 0, sizeof(h));
    dw_key(&f, LNV_KEY_PAGEDOWN, 0u);
    LNV_CHECK_EQ_INT(h.kinds[LNV_SEM_EVENT_FOCUS_CHANGED], 1);
    dw_key(&f, LNV_KEY_UP, LNV_MOD_CTRL);
    memset(&h, 0, sizeof(h));
    dw_key(&f, LNV_KEY_PAGEDOWN, 0u);
    LNV_CHECK_EQ_INT(h.kinds[LNV_SEM_EVENT_FOCUS_CHANGED], 1);

    /* Another style: the calendar has another title, and no value. */
    memset(&h, 0, sizeof(h));
    LNV_CHECK_OK(lnv_ui_set_date_style(f.ui, NULL));
    dw_step(&f, LNV_NS_PER_MS);
    LNV_CHECK_EQ_INT(h.kinds[LNV_SEM_EVENT_NAME_CHANGED], 1);
    LNV_CHECK_EQ_INT(h.kinds[LNV_SEM_EVENT_VALUE_CHANGED], 0);
    dw_close(&f);
}

static LnvCalendarDayFlags dw_ends(void *user, LnvDate date)
{
    DwDays *d = (DwDays *)user;
    LNV_CHECK(lnv_date_is_valid(date));
    if (d->calls++ == 0u) d->first = date;
    d->last = date;
    return 0u;
}

/* The first and the last month there are: nobody is asked about a day before or after them. */
static void test_calendar_ends(void)
{
    static const char *const ends[] = {"0001-01-01", "9999-12-31"};
    DwUi f;
    size_t i;
    if (!dw_open_calendar(&f, false)) return;
    LNV_CHECK_OK(lnv_node_set_enum(f.ui, f.node, LNV_PROP_FIRST_DAY_OF_WEEK, LNV_PROP_FIRST_DAY_OF_WEEK_SATURDAY));
    for (i = 0u; i < 2u; ++i) {
        const uint32_t day = i == 0u ? dw_day(1, 1u, 1u) : dw_day(9999, 12u, 31u);
        DwDays days;
        memset(&days, 0, sizeof(days));
        LNV_CHECK_OK(lnv_node_set_string(f.ui, f.node, LNV_PROP_DATE, ends[i]));
        LNV_CHECK_OK(lnv_calendar_set_day_flags(f.ui, f.node, dw_ends, &days));
        dw_step(&f, LNV_NS_PER_MS);
        DW_CHECK_STR(dw_info(&f, f.node, day).base.name, i == 0u ? "Monday, 1 January 0001" : "Friday, 31 December 9999");
        LNV_CHECK((dw_info(&f, f.node, day).base.states & (LNV_SEM_STATE_SELECTED | LNV_SEM_STATE_DISABLED)) == LNV_SEM_STATE_SELECTED);
        LNV_CHECK_EQ_INT(days.calls, i == 0u ? 40 : 35);
        if (i == 0u) LNV_CHECK(days.first.year == 1 && days.first.month == 1u && days.first.day == 1u);
        else LNV_CHECK(days.last.year == 9999 && days.last.month == 12u && days.last.day == 31u);
        dw_key(&f, i == 0u ? LNV_KEY_LEFT : LNV_KEY_RIGHT, 0u);
        DW_CHECK_STR(dw_cursor(&f, f.node), ends[i]);
    }
    dw_close(&f);
}

/* ---- Out of memory -------------------------------------------------------------------------- */

static void test_calendar_out_of_memory(void)
{
    DwUi f;
    LnvNode made = {0u};
    LnvDate d;
    LnvSemanticInfo si = lnv_semantic_info_init();
    int64_t n;
    bool done = false;
    if (!dw_open_calendar(&f, false)) return;
    for (n = 0; n < 200 && !done; ++n) {
        LnvResult r;
        lnv_tracking_allocator_fail_after(&f.tr, n);
        r = lnv_node_create(f.ui, LNV_WIDGET_CALENDAR, &made);
        lnv_tracking_allocator_fail_after(&f.tr, -1);
        done = r == LNV_OK;
        LNV_CHECK(done || (r == LNV_ERR_OUT_OF_MEMORY && made.id == 0u));
    }
    LNV_CHECK(done && n > 1);
    lnv_node_destroy(f.ui, made);

    /* The names for a screen reader. */
    lnv_tracking_allocator_fail_after(&f.tr, 0);
    LNV_CHECK_EQ_INT(lnv_ui_semantic_info(f.ui, lnv_semantic_id_virtual(f.node, dw_day(2026, 12u, 5u)), &si), LNV_ERR_OUT_OF_MEMORY);
    lnv_tracking_allocator_fail_after(&f.tr, -1);
    DW_CHECK_STR(dw_info(&f, f.node, dw_day(2026, 12u, 5u)).base.name, "Saturday, 5 December 2026");

    LNV_CHECK_OK(lnv_node_set_string(f.ui, f.node, LNV_PROP_DATE, "2026-12-25"));
    dw_step(&f, LNV_NS_PER_MS);
    d.year = 2031;
    d.month = 3u;
    d.day = 4u;
    for (n = 0, done = false; n < 200 && !done; ++n) {
        LnvResult r;
        lnv_tracking_allocator_fail_after(&f.tr, n);
        r = lnv_calendar_set_date(f.ui, f.node, &d);
        lnv_tracking_allocator_fail_after(&f.tr, -1);
        done = r == LNV_OK;
        LNV_CHECK(done || r == LNV_ERR_OUT_OF_MEMORY);
        DW_CHECK_STR(dw_text(&f, f.node, LNV_PROP_DATE), done ? "2031-03-04" : "2026-12-25");
        DW_CHECK_STR(dw_cursor(&f, f.node), done ? "2031-03-04" : "2026-12-25");
    }
    LNV_CHECK(done && n > 1);

    /* The user chooses the 5th: as if not chosen, and no event. */
    dw_key(&f, LNV_KEY_RIGHT, 0u);
    for (n = 0, done = false; n < 200 && !done; ++n) {
        const LnvSemanticId id = lnv_semantic_id_virtual(f.node, dw_day(2031, 3u, 5u));
        lnv_tracking_allocator_fail_after(&f.tr, n);
        (void)lnv_ui_semantic_action_ex(f.ui, id, LNV_SEM_ACTION_CLICK, NULL);
        lnv_tracking_allocator_fail_after(&f.tr, -1);
        done = strcmp(dw_text(&f, f.node, LNV_PROP_DATE), "2031-03-05") == 0;
        LNV_CHECK_EQ_INT(f.changes, done ? 1 : 0);
        LNV_CHECK_OK(lnv_calendar_get_date(f.ui, f.node, &d));
        LNV_CHECK_EQ_INT(d.day, done ? 5 : 4);
    }
    LNV_CHECK(done && n > 1);

    dw_close(&f);
}

/* ---- Handlers that destroy the control ------------------------------------------------------ */

static void dw_destroy_it(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    LNV_UNUSED(ev);
    lnv_node_destroy(ui, *(const LnvNode *)user);
}

static void test_calendar_destroyed_in_a_handler(void)
{
    static const LnvUiEventType types[] = {LNV_UI_EVENT_CHANGE, LNV_UI_EVENT_VALUE_COMMITTED, LNV_UI_EVENT_FOCUS_GAINED, LNV_UI_EVENT_FOCUS_LOST};
    size_t i;
    for (i = 0u; i < sizeof(types) / sizeof(types[0]); ++i) {
        DwUi f;
        LnvNode none = {0u};
        LnvVec2 at;
        if (!dw_open_calendar(&f, false)) return;
        at = dw_middle(&f, f.node, dw_day(2026, 12u, 3u));
        if (types[i] == LNV_UI_EVENT_FOCUS_GAINED) LNV_CHECK_OK(lnv_node_focus(f.ui, none, LNV_FOCUS_PROGRAM));
        LNV_CHECK_OK(lnv_node_on(f.ui, f.node, types[i], 0u, dw_destroy_it, &f.node, NULL));
        if (types[i] == LNV_UI_EVENT_FOCUS_LOST) LNV_CHECK_OK(lnv_node_focus(f.ui, none, LNV_FOCUS_PROGRAM));
        else dw_click(&f, at);
        dw_step(&f, LNV_NS_PER_MS);
        LNV_CHECK(lnv_ui_get_node_(f.ui, f.node) == NULL);
        dw_close(&f);
    }
}

/* ---- Midnight ------------------------------------------------------------------------------- */

static LnvDateTime dw_clock;
static uint32_t dw_clock_reads;

static LnvResult dw_now(LnvDateTime *out_now)
{
    ++dw_clock_reads;
    *out_now = dw_clock;
    return LNV_OK;
}

static void dw_set_clock(int32_t year, uint32_t month, uint32_t day, uint32_t hour, uint32_t minute)
{
    memset(&dw_clock, 0, sizeof(dw_clock));
    dw_clock.date.year = year;
    dw_clock.date.month = (uint8_t)month;
    dw_clock.date.day = (uint8_t)day;
    dw_clock.time.hour = (uint8_t)hour;
    dw_clock.time.minute = (uint8_t)minute;
}

/* `today` follows the clock while the calendar is drawn: the UI asks for a frame at midnight, and not when nobody sees it. */
static void test_calendar_midnight(void)
{
    DwUi f;
    int64_t due = 0;
    int round;
    LnvNode other = {0u};
    if (!dw_open_calendar_ex(&f, false, true)) return;
    f.ui->date_now_for_test = dw_now;
    dw_set_clock(2026, 12u, 31u, 23u, 58u);
    LNV_CHECK_OK(lnv_node_create(f.ui, LNV_WIDGET_CALENDAR, &other));   /* the clock's month, without any property */
    LNV_CHECK_OK(lnv_node_append(f.ui, lnv_ui_get_node_(f.ui, f.node)->parent, other));
    dw_step(&f, LNV_NS_PER_MS);
    LNV_CHECK(strstr(dw_info(&f, other, dw_day(2026, 12u, 31u)).base.name, "Today") != NULL);
    lnv_node_destroy(f.ui, other);
    dw_clock_reads = 0u;
    for (round = 0; round < 6; ++round) {
        bool wants;
        if (round == 1) LNV_CHECK_OK(lnv_node_set_string(f.ui, f.node, LNV_PROP_TODAY, ""));   /* the clock counts from here on */
        if (round == 5) LNV_CHECK_OK(lnv_node_set_enum(f.ui, f.node, LNV_PROP_VISIBILITY, LNV_PROP_VISIBILITY_HIDDEN));
        dw_step(&f, LNV_NS_PER_MS);
        dw_draw(&f);
        due = 0;
        wants = lnv_ui_needs_frame(f.ui, &due);
        if (round == 0) {
            LNV_CHECK(!wants && dw_clock_reads == 0u);   /* `today` is given: nobody looks at the clock */
        } else if (round == 1) {
            DW_CHECK_STR(dw_cursor(&f, f.node), "2026-12-31");
            LNV_CHECK_EQ_INT(due - f.t, 120 * LNV_NS_PER_SEC);
            f.t = due - LNV_NS_PER_MS;
            dw_set_clock(2027, 1u, 1u, 0u, 0u);
        } else if (round == 2) {   /* the timer has come: another day, and an hour before the next midnight */
            DW_CHECK_STR(dw_cursor(&f, f.node), "2027-01-01");
            LNV_CHECK(strstr(dw_info(&f, f.node, dw_day(2027, 1u, 1u)).base.name, "Today") != NULL);
            LNV_CHECK_EQ_INT(due - f.t, 23 * 3600 * LNV_NS_PER_SEC);
            f.t = due - LNV_NS_PER_MS;
            dw_set_clock(2027, 1u, 2u, 0u, 0u);
        } else if (round == 3) {   /* the same month: the names have been made already */
            LNV_CHECK(strstr(dw_info(&f, f.node, dw_day(2027, 1u, 1u)).base.name, "Today") == NULL);
            LNV_CHECK(strstr(dw_info(&f, f.node, dw_day(2027, 1u, 2u)).base.name, "Today") != NULL);
            dw_set_clock(2027, 2u, 3u, 12u, 0u);                    /* the computer has slept for a month */
            LNV_CHECK_OK(lnv_calendar_days_changed(f.ui, f.node));
        } else if (round == 4) {
            dw_key(&f, LNV_KEY_HOME, LNV_MOD_CTRL);                 /* asks for today itself */
            DW_CHECK_STR(dw_cursor(&f, f.node), "2027-02-03");
            f.t = due;
        } else {
            dw_step(&f, LNV_NS_PER_MS);   /* it has lost the focus: one more frame for the styles */
            due = 0;
            LNV_CHECK(!lnv_ui_needs_frame(f.ui, &due));
            LNV_CHECK(due == INT64_MAX);
        }
    }
    dw_close(&f);
}

/* While the pointer moves over the days nothing is allocated. */
static void test_calendar_cost(void)
{
    DwUi f;
    LnvAllocStats st;
    uint64_t made[2] = {0u, 1u};
    uint32_t i, round;
    if (!dw_open_calendar_ex(&f, false, true)) return;
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, f.node, LNV_PROP_SHOW_WEEK_NUMBERS, true));
    for (round = 0u; round < 2u; ++round) {
        for (i = 0u; i < 60u; ++i) {
            dw_pointer(&f, LNV_EVENT_POINTER_MOVE, lnv_vec2(12.0f + 4.0f * (float)i, 30.0f + 3.0f * (float)i), LNV_BUTTON_NONE, 0.0f);
            dw_step(&f, 16 * LNV_NS_PER_MS);
            dw_draw(&f);
        }
        lnv_tracking_allocator_stats(&f.tr, &st);
        made[round] = st.total_count;
    }
    LNV_CHECK_EQ_U64(made[1], made[0]);
    dw_close(&f);
}

/* ==== DateTimePicker (section 7) ============================================================= */

typedef struct DwStyle {
    const char *date, *time, *time_seconds, *am, *pm;
} DwStyle;

static const DwStyle dw_german = {"dd.MM.yyyy", "HH:mm", "HH:mm:ss", "AM", "PM"};
static const DwStyle dw_english = {"M/d/yyyy", "h:mm tt", "h:mm:ss tt", "AM", "PM"};
static const DwStyle dw_chinese = {"yyyy/M/d", "H:mm", "H:mm:ss", "\xE4\xB8\x8A\xE5\x8D\x88", "\xE4\xB8\x8B\xE5\x8D\x88"};
static const DwStyle dw_taiwanese = {"yyyy/M/d", "tth:mm", "tth:mm:ss", "\xE4\xB8\x8A\xE5\x8D\x88", "\xE4\xB8\x8B\xE5\x8D\x88"};
static const DwStyle dw_hungarian = {"yyyy. MM. dd.", "H:mm", "H:mm:ss", "de.", "du."};
static const DwStyle dw_korean = {"yyyy. M. d.", "tt h:mm", "tt h:mm:ss", "\xEC\x98\xA4\xEC\xA0\x84", "\xEC\x98\xA4\xED\x9B\x84"};
static const DwStyle dw_bulgarian = {"d.MM.yyyy '\xD0\xB3'.", "H:mm '\xD1\x87'.", "H:mm:ss '\xD1\x87'.", "\xD0\xBF\xD1\x80.\xD0\xBE\xD0\xB1.", "\xD1\x81\xD0\xBB.\xD0\xBE\xD0\xB1."};

static void dw_set_style(DwUi *f, const DwStyle *s)
{
    LnvDateStyle style = *lnv_date_style_default();
    style.date = s->date;
    style.time = s->time;
    style.time_seconds = s->time_seconds;
    style.am = s->am;
    style.pm = s->pm;
    LNV_CHECK_OK(lnv_ui_set_date_style(f->ui, &style));
}

static void dw_on_picker(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    DwUi *f = (DwUi *)user;
    LnvValue v;
    if (ev->type == LNV_UI_EVENT_VALUE_COMMITTED) {
        ++f->commits;
        return;
    }
    ++f->changes;
    LNV_CHECK_OK(lnv_node_get(ui, f->node, LNV_PROP_DATE_TIME, &v));
    (void)snprintf(f->at_change, sizeof(f->at_change), "%s", v.u.str.ptr);
}

/* A box at 10, 20 with today = 2026-12-25, `value`, and no focus. */
static bool dw_open_picker_ex(DwUi *f, const DwStyle *style, uint32_t parts, const char *value, bool rtl, bool gpu)
{
    LnvNode ab = {0u};
    if (!dw_open_ex(f, gpu)) return false;
    if (lnv_ui_register_builtin_widgets(f->ui, LNV_WIDGETS_LAYOUT) != LNV_OK || lnv_ui_register_widget_date_time_picker(f->ui) != LNV_OK ||
        lnv_node_create(f->ui, LNV_WIDGET_ABSOLUTE, &ab) != LNV_OK || lnv_node_create(f->ui, LNV_WIDGET_DATE_TIME_PICKER, &f->node) != LNV_OK) {
        lnv_test_fail(__FILE__, __LINE__, "no picker");
        dw_close(f);
        return false;
    }
    if (style != NULL) dw_set_style(f, style);
    LNV_CHECK_OK(lnv_node_append(f->ui, lnv_ui_root(f->ui), ab));
    LNV_CHECK_OK(lnv_node_append(f->ui, ab, f->node));
    LNV_CHECK_OK(lnv_node_set_length(f->ui, f->node, LNV_PROP_ABSOLUTE_LEFT, lnv_length_dp(10.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f->ui, f->node, LNV_PROP_ABSOLUTE_TOP, lnv_length_dp(20.0f)));
    LNV_CHECK_OK(lnv_node_set_enum(f->ui, lnv_ui_root(f->ui), LNV_PROP_DIRECTION, rtl ? 2u : 1u));
    LNV_CHECK_OK(lnv_node_set_string(f->ui, f->node, LNV_PROP_TODAY, "2026-12-25"));
    LNV_CHECK_OK(lnv_node_set_enum(f->ui, f->node, LNV_PROP_PARTS, parts));
    LNV_CHECK_OK(lnv_node_set_string(f->ui, f->node, LNV_PROP_DATE_TIME, value));
    LNV_CHECK_OK(lnv_node_on(f->ui, f->node, LNV_UI_EVENT_CHANGE, 0u, dw_on_picker, f, NULL));
    LNV_CHECK_OK(lnv_node_on(f->ui, f->node, LNV_UI_EVENT_VALUE_COMMITTED, 0u, dw_on_picker, f, NULL));
    f->ui->date_now_for_test = dw_now;
    dw_set_clock(2026, 12u, 24u, 9u, 5u);   /* another day than `today` */
    dw_step(f, 16 * LNV_NS_PER_MS);
    return true;
}

static bool dw_open_picker(DwUi *f, const DwStyle *style, uint32_t parts, const char *value)
{
    if (!dw_open_picker_ex(f, style, parts, value, false, false)) return false;
    LNV_CHECK_OK(lnv_node_focus(f->ui, f->node, LNV_FOCUS_TAB));
    dw_step(f, 16 * LNV_NS_PER_MS);
    return true;
}

static void dw_type(DwUi *f, const char *text)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    f->t += LNV_NS_PER_MS;
    ev.type = LNV_EVENT_TEXT_INPUT;
    ev.timestamp_ns = f->t;
    ev.u.text.text = text;
    LNV_CHECK_OK(lnv_ui_push_event(f->ui, &ev));
    dw_step(f, LNV_NS_PER_MS);
}

/* What the user does, one character each: < > ^ v the arrows, U D page up and down, H E home and end, B backspace, \n Return,
 * \033 Escape, \t the focus leaves; everything else is typed. */
static void dw_do(DwUi *f, const char *script)
{
    static const char codes[] = "<>^vUDHEB\n\033";
    static const LnvKey keys[] = {LNV_KEY_LEFT, LNV_KEY_RIGHT, LNV_KEY_UP, LNV_KEY_DOWN, LNV_KEY_PAGEUP, LNV_KEY_PAGEDOWN,
                                  LNV_KEY_HOME, LNV_KEY_END, LNV_KEY_BACKSPACE, LNV_KEY_RETURN, LNV_KEY_ESCAPE};
    while (*script != '\0') {
        const char *k = strchr(codes, *script);
        char c[8] = "";
        size_t len = 0u;
        if (k != NULL) {
            dw_key(f, keys[k - codes], 0u);
            ++script;
            continue;
        }
        if (*script == '\t') {
            LnvNode none = {0u};
            LNV_CHECK_OK(lnv_node_focus(f->ui, none, LNV_FOCUS_PROGRAM));
            dw_step(f, LNV_NS_PER_MS);
            ++script;
            continue;
        }
        do {
            c[len++] = *script++;
        } while (((unsigned char)*script & 0xC0u) == 0x80u && len + 1u < sizeof(c));
        dw_type(f, c);
    }
}

/* What a screen reader reads, with the current part in brackets if the box has the focus; "_" is a part without a number. */
static const char *dw_shown(DwUi *f, LnvNode node)
{
    static char buf[256];
    LnvSemanticInfo si = lnv_semantic_info_init();
    const char *s;
    size_t n = 0u, at;
    LNV_CHECK_OK(lnv_ui_semantic_info(f->ui, lnv_semantic_id_node(node), &si));
    s = si.base.value_text;
    if (s == NULL || strlen(s) >= 200u) return "(no text)";
    LNV_CHECK(si.has_text_selection);
    for (at = 0u;; ++at) {
        const bool focused = (si.base.states & LNV_SEM_STATE_FOCUSED) != 0u;
        if (focused && at == si.text_sel_end) buf[n++] = ']';
        if (focused && at == si.text_sel_start) buf[n++] = '[';
        if (s[at] == '\0') break;
        if (strncmp(s + at, "\xE2\x80\x93", 3u) == 0) {
            buf[n++] = '_';
            at += 2u;
        } else {
            buf[n++] = s[at];
        }
    }
    buf[n] = '\0';
    return buf;
}

typedef struct DwCase {
    const DwStyle *style;
    uint32_t parts;
    const char *value, *script, *shown, *want;
    uint32_t changes, commits;
} DwCase;

static void dw_run_cases(const DwCase *cases, size_t count)
{
    size_t i;
    for (i = 0u; i < count; ++i) {
        const DwCase *c = &cases[i];
        DwUi f;
        const char *shown, *value;
        if (!dw_open_picker(&f, c->style, c->parts, c->value)) return;
        dw_do(&f, c->script);
        shown = dw_shown(&f, f.node);
        value = dw_text(&f, f.node, LNV_PROP_DATE_TIME);
        if (strcmp(shown, c->shown) != 0 || strcmp(value, c->want) != 0 || f.changes != c->changes || f.commits != c->commits) {
            lnv_test_failf(__FILE__, __LINE__, "case %u \"%s\" in %s: shows \"%s\" (\"%s\"), is \"%s\" (\"%s\"), %u changes (%u), %u commits (%u)",
                           (unsigned)i, c->script, c->style->date, shown, c->shown, value, c->want, (unsigned)f.changes, (unsigned)c->changes,
                           (unsigned)f.commits, (unsigned)c->commits);
        }
        dw_close(&f);
    }
}

#define DW_D LNV_PROP_PARTS_DATE
#define DW_T LNV_PROP_PARTS_TIME
#define DW_B LNV_PROP_PARTS_DATE_TIME

/* Every kind of style: the parts, their order, and the text around them (section 3.1). */
static void test_picker_styles(void)
{
    static const DwCase cases[] = {
        {&dw_german, DW_D, "2026-12-05", "", "[05].12.2026", "2026-12-05", 0u, 0u},
        {&dw_german, DW_D, "2026-12-05", ">", "05.[12].2026", "2026-12-05", 0u, 0u},
        {&dw_german, DW_D, "2026-12-05", ">>>>", "05.12.[2026]", "2026-12-05", 0u, 0u},
        {&dw_german, DW_D, "2026-12-05", ">><", "05.[12].2026", "2026-12-05", 0u, 0u},
        {&dw_german, DW_D, "2026-12-05", "<", "[05].12.2026", "2026-12-05", 0u, 0u},
        {&dw_german, DW_B, "2026-12-05T09:07", ">>>", "05.12.2026  [09]:07", "2026-12-05T09:07", 0u, 0u},
        {&dw_german, DW_T, "09:07", ">", "09:[07]", "09:07", 0u, 0u},
        {&dw_german, DW_D, "0007-01-02", "", "[02].01.0007", "0007-01-02", 0u, 0u},
        {&dw_german, DW_B, "", "", "[_]._._  _:_", "", 0u, 0u},
        {&dw_english, DW_B, "2026-01-05T14:30", "", "[1]/5/2026  2:30 PM", "2026-01-05T14:30", 0u, 0u},
        {&dw_english, DW_T, "00:05", "", "[12]:05 AM", "00:05", 0u, 0u},
        {&dw_english, DW_T, "12:05", ">>", "12:05 [PM]", "12:05", 0u, 0u},
        {&dw_english, DW_T, "", ">>", "_:_ [_]", "", 0u, 0u},
        {&dw_chinese, DW_B, "2026-01-05T09:30", ">>>", "2026/1/5  [9]:30", "2026-01-05T09:30", 0u, 0u},
        {&dw_hungarian, DW_B, "2026-01-05T09:30", ">>", "2026. 01. [05].  9:30", "2026-01-05T09:30", 0u, 0u},
        {&dw_korean, DW_B, "2026-01-05T14:30", ">>>", "2026. 1. 5.  [\xEC\x98\xA4\xED\x9B\x84] 2:30", "2026-01-05T14:30", 0u, 0u},
        {&dw_korean, DW_B, "2026-01-05T14:30", ">>>>", "2026. 1. 5.  \xEC\x98\xA4\xED\x9B\x84 [2]:30", "2026-01-05T14:30", 0u, 0u},
        {&dw_bulgarian, DW_B, "2026-01-05T14:30", ">>>>>", "5.01.2026 \xD0\xB3.  14:[30] \xD1\x87.", "2026-01-05T14:30", 0u, 0u},
    };
    dw_run_cases(cases, sizeof(cases) / sizeof(cases[0]));
}

/* Digits, separators, Return, Escape, and the focus that leaves (section 7.3). */
static void test_picker_typing(void)
{
    static const DwCase cases[] = {
        /* a part that can still get longer waits; the property does not know of it */
        {&dw_german, DW_D, "2026-12-25", "3", "[3].12.2026", "2026-12-25", 0u, 0u},
        {&dw_german, DW_D, "2026-12-25", "3\033", "[25].12.2026", "2026-12-25", 0u, 0u},
        {&dw_german, DW_D, "2026-12-25", "3\n", "[03].12.2026", "2026-12-03", 1u, 1u},
        {&dw_german, DW_D, "2026-12-25", "3\t", "03.12.2026", "2026-12-03", 1u, 1u},
        {&dw_german, DW_D, "2026-12-25", "3>", "03.[12].2026", "2026-12-03", 1u, 0u},
        {&dw_german, DW_D, "2026-12-25", "3>\t", "03.12.2026", "2026-12-03", 1u, 1u},
        {&dw_german, DW_D, "2026-12-25", "3>\n\n\t", "03.12.2026", "2026-12-03", 1u, 1u},
        /* one that cannot is complete */
        {&dw_german, DW_D, "2026-12-25", "4", "04.[12].2026", "2026-12-04", 1u, 0u},
        {&dw_german, DW_D, "2026-12-25", "04", "04.[12].2026", "2026-12-04", 1u, 0u},
        {&dw_german, DW_D, "2026-12-25", "31", "31.[12].2026", "2026-12-31", 1u, 0u},
        {&dw_german, DW_D, "2026-12-25", ">13", "25.03.[2026]", "2026-03-25", 1u, 0u},
        {&dw_german, DW_D, "2026-12-25", ">1", "25.[1].2026", "2026-12-25", 0u, 0u},
        {&dw_german, DW_D, "2026-12-25", "25\t", "25.12.2026", "2026-12-25", 0u, 0u},
        /* zero is no day, month or year */
        {&dw_german, DW_D, "2026-12-25", "00", "[25].12.2026", "2026-12-25", 0u, 0u},
        {&dw_german, DW_D, "2026-12-25", "0\n", "[25].12.2026", "2026-12-25", 0u, 0u},
        {&dw_german, DW_D, "2026-12-25", ">>0000", "25.12.[2026]", "2026-12-25", 0u, 0u},
        /* separators */
        {&dw_german, DW_D, "2026-12-25", "5.", "05.[12].2026", "2026-12-05", 1u, 0u},
        {&dw_german, DW_D, "2026-12-25", "05.", "05.[12].2026", "2026-12-05", 1u, 0u},
        {&dw_german, DW_D, "2026-12-25", "05..", "05.12.[2026]", "2026-12-05", 1u, 0u},
        {&dw_german, DW_D, "2026-12-25", "051.", "05.01.[2026]", "2026-01-05", 2u, 0u},      /* the dot belongs to the 1 */
        {&dw_german, DW_D, "2026-12-25", "05B.", "05._.[2026]", "2026-12-05", 1u, 0u},
        {&dw_german, DW_D, "2026-12-25", "32", "[2].12.2026", "2026-12-25", 0u, 0u},
        {&dw_german, DW_D, "2026-12-25", "3.", "03.[12].2026", "2026-12-03", 1u, 0u},
        {&dw_german, DW_D, "2026-12-25", "05^.", "05.01.[2026]", "2026-01-05", 2u, 1u},      /* the dot belongs to the month */
        {&dw_german, DW_D, "2026-12-25", "5/3-2027", "05.03.[2027]", "2027-03-05", 3u, 0u},
        {&dw_german, DW_D, "2026-12-25", "x,", "[25].12.2026", "2026-12-25", 0u, 0u},
        /* years with two digits are at most 20 years ahead */
        {&dw_german, DW_D, "2026-12-25", ">>27\n", "25.12.[2027]", "2027-12-25", 1u, 1u},
        {&dw_german, DW_D, "2026-12-25", ">>46\n", "25.12.[2046]", "2046-12-25", 1u, 1u},
        {&dw_german, DW_D, "2026-12-25", ">>47\n", "25.12.[1947]", "1947-12-25", 1u, 1u},
        {&dw_german, DW_D, "2026-12-25", ">>5\t", "25.12.2005", "2005-12-25", 1u, 1u},
        {&dw_german, DW_D, "2026-12-25", ">>850\n", "25.12.[0850]", "0850-12-25", 1u, 1u},
        /* a day that the month does not have waits for the month and the year, and is the last day in the end */
        {&dw_german, DW_D, "2026-02-10", "31", "31.[02].2026", "2026-02-10", 0u, 0u},
        {&dw_german, DW_D, "2026-02-10", "31.01", "31.01.[2026]", "2026-01-31", 1u, 0u},
        {&dw_german, DW_D, "2026-02-10", "31\n", "28.[02].2026", "2026-02-28", 1u, 1u},
        {&dw_german, DW_D, "2026-02-10", "31\t", "28.02.2026", "2026-02-28", 1u, 1u},
        {&dw_german, DW_D, "2026-02-10", "31\033", "10.[02].2026", "2026-02-10", 0u, 0u},
        {&dw_german, DW_D, "2026-02-10", "29.2.2028", "29.02.[2028]", "2028-02-29", 1u, 0u},
        /* without a value */
        {&dw_german, DW_D, "", "05012027", "05.01.[2027]", "2027-01-05", 1u, 0u},
        {&dw_german, DW_D, "", "05012027\t", "05.01.2027", "2027-01-05", 1u, 1u},
        {&dw_german, DW_D, "", "0501", "05.01.[_]", "", 0u, 0u},
        {&dw_german, DW_D, "", "0501\n", "05.01.[_]", "", 0u, 0u},
        {&dw_german, DW_D, "", "0501\t", "_._._", "", 0u, 0u},
        {&dw_german, DW_D, "", "0501\033", "_._.[_]", "", 0u, 0u},
        /* removing a part, and typing over it */
        {&dw_german, DW_D, "2026-12-25", "B", "[_].12.2026", "2026-12-25", 0u, 0u},
        {&dw_german, DW_D, "2026-12-25", "B\t", "25.12.2026", "2026-12-25", 0u, 0u},
        {&dw_german, DW_D, "2026-12-25", "B\n", "[_].12.2026", "2026-12-25", 0u, 0u},
        {&dw_german, DW_D, "2026-12-25", "B\033", "[25].12.2026", "2026-12-25", 0u, 0u},
        {&dw_german, DW_D, "2026-12-25", "3B", "[_].12.2026", "2026-12-25", 0u, 0u},
        {&dw_german, DW_D, "2026-12-25", "B7", "07.[12].2026", "2026-12-07", 1u, 0u},
        {&dw_german, DW_D, "2026-12-25", "B>B>B\t", "25.12.2026", "2026-12-25", 0u, 0u},
        /* the time */
        {&dw_german, DW_T, "14:30", "9", "09:[30]", "09:30", 1u, 0u},
        {&dw_german, DW_T, "14:30", "2359", "23:[59]", "23:59", 2u, 0u},
        {&dw_german, DW_T, "14:30", "25", "05:[30]", "05:30", 1u, 0u},
        {&dw_german, DW_T, "14:30", "0000", "00:[00]", "00:00", 2u, 0u},
        {&dw_german, DW_T, "14:30", ">6", "14:[06]", "14:06", 1u, 0u},
        {&dw_german, DW_B, "2026-12-25T14:30", "1.2.2027 9:15", "01.02.2027  09:[15]", "2027-02-01T09:15", 5u, 0u},
        /* of a clock with 12 hours */
        {&dw_english, DW_T, "14:30", "12", "12:[30] PM", "12:30", 1u, 0u},
        {&dw_english, DW_T, "02:30", "12", "12:[30] AM", "00:30", 1u, 0u},
        {&dw_english, DW_T, "14:30", "0:", "12:[30] PM", "12:30", 1u, 0u},
        {&dw_english, DW_T, "14:30", "13", "3:[30] PM", "15:30", 1u, 0u},
        {&dw_english, DW_T, "12:30", "5", "5:[30] PM", "17:30", 1u, 0u},
        {&dw_english, DW_T, "14:30", "1a", "[1]:30 AM", "01:30", 1u, 0u},
        {&dw_english, DW_T, "14:30", "a", "[2]:30 AM", "02:30", 1u, 0u},
        {&dw_english, DW_T, "14:30", "A", "[2]:30 AM", "02:30", 1u, 0u},
        {&dw_english, DW_T, "02:30", "p\n", "[2]:30 PM", "14:30", 1u, 1u},
        {&dw_english, DW_T, "14:30", "5a", "5:[30] AM", "05:30", 2u, 0u},
        {&dw_english, DW_T, "14:30", ">>9", "2:30 [PM]", "14:30", 0u, 0u},
        {&dw_english, DW_T, "14:30", ">>x", "2:30 [PM]", "14:30", 0u, 0u},
        {&dw_english, DW_T, "", "1130p", "11:30 [PM]", "23:30", 1u, 0u},
        {&dw_korean, DW_T, "14:30", "a", "[\xEC\x98\xA4\xEC\xA0\x84] 2:30", "02:30", 1u, 0u},
        {&dw_korean, DW_T, "14:30", "\xEC\x98\xA4", "[\xEC\x98\xA4\xED\x9B\x84] 2:30", "14:30", 0u, 0u},   /* both begin with it */
        {&dw_taiwanese, DW_T, "02:30", "\xE4\xB8\x8B", "[\xE4\xB8\x8B\xE5\x8D\x88]2:30", "14:30", 1u, 0u},
        {&dw_taiwanese, DW_T, "14:30", "\xE4\xB8\x8A", "[\xE4\xB8\x8A\xE5\x8D\x88]2:30", "02:30", 1u, 0u},
        {&dw_bulgarian, DW_T, "14:30", "a", "[14]:30 \xD1\x87.", "14:30", 0u, 0u},
    };
    dw_run_cases(cases, sizeof(cases) / sizeof(cases[0]));
}

/* Steps change one part, go round, and carry nothing over. */
static void test_picker_steps(void)
{
    static const DwCase cases[] = {
        {&dw_german, DW_D, "2026-12-25", "^", "[26].12.2026", "2026-12-26", 1u, 1u},
        {&dw_german, DW_D, "2026-12-25", "vv", "[23].12.2026", "2026-12-23", 2u, 2u},
        {&dw_german, DW_D, "2026-12-31", "^", "[01].12.2026", "2026-12-01", 1u, 1u},
        {&dw_german, DW_D, "2026-02-01", "v", "[28].02.2026", "2026-02-28", 1u, 1u},
        {&dw_german, DW_D, "2026-12-25", ">^", "25.[01].2026", "2026-01-25", 1u, 1u},
        {&dw_german, DW_D, "2026-01-31", ">^", "28.[02].2026", "2026-02-28", 1u, 1u},
        {&dw_german, DW_D, "2024-02-29", ">>^", "28.02.[2025]", "2025-02-28", 1u, 1u},
        {&dw_german, DW_D, "9999-02-28", ">>^", "28.02.[0001]", "0001-02-28", 1u, 1u},
        {&dw_german, DW_D, "2026-12-25", "U", "[01].12.2026", "2026-12-01", 1u, 1u},
        {&dw_german, DW_D, "2026-12-25", "D", "[18].12.2026", "2026-12-18", 1u, 1u},
        {&dw_german, DW_D, "2026-12-25", ">U", "25.[03].2026", "2026-03-25", 1u, 1u},
        {&dw_german, DW_D, "2026-12-25", ">>D", "25.12.[2016]", "2016-12-25", 1u, 1u},
        {&dw_german, DW_D, "2026-12-25", "H", "[01].12.2026", "2026-12-01", 1u, 1u},
        {&dw_german, DW_D, "2026-02-25", "E", "[28].02.2026", "2026-02-28", 1u, 1u},
        {&dw_german, DW_D, "2026-12-25", ">E", "25.[12].2026", "2026-12-25", 0u, 0u},
        {&dw_german, DW_T, "23:59", "^", "[00]:59", "00:59", 1u, 1u},
        {&dw_german, DW_T, "14:59", ">^", "14:[00]", "14:00", 1u, 1u},
        {&dw_german, DW_T, "14:59", "D", "[08]:59", "08:59", 1u, 1u},
        {&dw_german, DW_T, "14:59", ">U", "14:[09]", "14:09", 1u, 1u},
        {&dw_german, DW_T, "14:59", "H", "[00]:59", "00:59", 1u, 1u},
        {&dw_english, DW_T, "23:59", "^", "[12]:59 PM", "12:59", 1u, 1u},
        {&dw_english, DW_T, "00:59", "v", "[11]:59 AM", "11:59", 1u, 1u},
        {&dw_english, DW_T, "14:59", ">>^", "2:59 [AM]", "02:59", 1u, 1u},
        {&dw_english, DW_T, "14:59", ">>v", "2:59 [AM]", "02:59", 1u, 1u},
        {&dw_english, DW_T, "14:59", ">>H", "2:59 [AM]", "02:59", 1u, 1u},
        {&dw_english, DW_T, "02:59", ">>E", "2:59 [PM]", "14:59", 1u, 1u},
        /* first to today and now, then on; what has been typed stays */
        {&dw_german, DW_D, "", "^", "[25].12.2026", "2026-12-25", 1u, 1u},
        {&dw_german, DW_D, "", "^^", "[26].12.2026", "2026-12-26", 2u, 2u},
        {&dw_german, DW_D, "", "5.^", "05.[12].2026", "2026-12-05", 1u, 1u},
        {&dw_german, DW_D, "", "312<<v", "[27].02.2026", "2026-02-27", 1u, 1u},
        {&dw_german, DW_T, "", "v", "[09]:05", "09:05", 1u, 1u},
        {&dw_german, DW_B, "", ">>^", "25.12.[2026]  09:05", "2026-12-25T09:05", 1u, 1u},
        /* a step takes what has been typed with it */
        {&dw_german, DW_D, "2026-12-25", "3^", "[04].12.2026", "2026-12-04", 1u, 1u},
        {&dw_german, DW_D, "2026-12-25", "4<^", "[05].12.2026", "2026-12-05", 2u, 1u},
        {&dw_german, DW_D, "2026-12-25", "4^", "04.[01].2026", "2026-01-04", 2u, 1u},
        {&dw_german, DW_D, "2026-12-25", "B^", "[25].12.2026", "2026-12-25", 0u, 0u},
    };
    dw_run_cases(cases, sizeof(cases) / sizeof(cases[0]));
}

/* minDateTime and maxDateTime, allowEmpty, showSeconds. */
static void test_picker_limits(void)
{
    static const struct {
        uint32_t parts;
        const char *value, *min, *max;
        bool empty, seconds;
        const char *script, *want;
        uint32_t changes, commits;
    } cases[] = {
        {DW_D, "2026-12-15", "2026-12-10", "2026-12-20", false, false, "25", "2026-12-15", 0u, 0u},     /* waits for the rest */
        {DW_D, "2026-12-15", "2026-12-10", "2026-12-20", false, false, "25\n", "2026-12-20", 1u, 1u},
        {DW_D, "2026-12-15", "2026-12-10", "2027-12-20", false, false, "5.1.2027", "2027-01-05", 1u, 0u},
        {DW_D, "2026-12-20", "2026-12-10", "2026-12-20", false, false, "^", "2026-12-20", 0u, 0u},
        {DW_D, "2026-12-20", "2026-12-10", "2026-12-20", false, false, "H", "2026-12-10", 1u, 1u},
        {DW_D, "2026-12-30", "2026-12-10", "2026-12-20", false, false, "\t", "2026-12-30", 0u, 0u},     /* the program's own is left alone */
        {DW_D, "2026-12-30", "2026-12-10", "2026-12-20", false, false, "B\t", "2026-12-30", 0u, 0u},    /* ... also when an edit is given up */
        {DW_D, "2026-12-30", "2026-12-10", "2026-12-20", false, false, "^", "2026-12-20", 1u, 1u},
        {DW_D, "2026-12-15", "2026-12-20", "2026-12-10", true, false, "^3\nB>B>B\t", "2026-12-15", 0u, 0u},
        {DW_D, "", "2026-12-20", "2026-12-10", false, false, "^\t", "", 0u, 0u},
        {DW_D, "", "2027-01-10", "", false, false, "^", "2027-01-10", 1u, 1u},
        {DW_B, "2026-12-25T14:30", "", "2026-12-25", false, false, ">>>E", "2026-12-25T23:30", 1u, 1u},  /* a day alone: to its end */
        {DW_B, "2026-12-25T14:30", "", "2026-12-25", false, false, "^", "2026-12-25T23:59", 1u, 1u},
        {DW_B, "2026-12-25T14:30", "2026-12-25", "", false, false, ">>>H>H", "2026-12-25T00:00", 2u, 2u},
        {DW_B, "2026-12-25T14:30", "2026-12-25T14:00", "2026-12-25T15:00", false, false, ">>>^", "2026-12-25T15:00", 1u, 1u},
        {DW_T, "14:30", "08:00", "18:00", false, false, "23\n", "18:00", 1u, 1u},
        {DW_D, "2026-12-15", "", "", true, false, "B>B>B\t", "", 1u, 1u},
        {DW_D, "2026-12-15", "", "", true, false, "B>B>B\n", "", 1u, 1u},
        {DW_D, "2026-12-15", "", "", true, false, "B>B\t", "2026-12-15", 0u, 0u},
        {DW_T, "14:30", "", "", false, true, ">>^", "14:30:01", 1u, 1u},
        {DW_T, "14:30:59", "", "", false, true, ">>^", "14:30:00", 1u, 1u},
        {DW_T, "14:30:07", "", "", false, true, ">>U", "14:30:17", 1u, 1u},
        {DW_D, "2026-12-15", "2026-12-20", "2026-12-20", false, false, "^", "2026-12-20", 1u, 1u},      /* one day is a day */
        {DW_T, "14:30:07", "", "", false, true, "9", "09:30:07", 1u, 0u},
        {DW_T, "14:30:07", "", "", false, false, "9", "09:30", 1u, 0u},
    };
    size_t i;
    for (i = 0u; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        DwUi f;
        const char *value;
        if (!dw_open_picker(&f, &dw_german, cases[i].parts, cases[i].value)) return;
        LNV_CHECK_OK(lnv_node_set_string(f.ui, f.node, LNV_PROP_MIN_DATE_TIME, cases[i].min));
        LNV_CHECK_OK(lnv_node_set_string(f.ui, f.node, LNV_PROP_MAX_DATE_TIME, cases[i].max));
        LNV_CHECK_OK(lnv_node_set_bool(f.ui, f.node, LNV_PROP_ALLOW_EMPTY, cases[i].empty));
        LNV_CHECK_OK(lnv_node_set_bool(f.ui, f.node, LNV_PROP_SHOW_SECONDS, cases[i].seconds));
        dw_do(&f, cases[i].script);
        value = dw_text(&f, f.node, LNV_PROP_DATE_TIME);
        if (strcmp(value, cases[i].want) != 0 || f.changes != cases[i].changes || f.commits != cases[i].commits) {
            lnv_test_failf(__FILE__, __LINE__, "case %u \"%s\": \"%s\", expected \"%s\"; %u changes (%u), %u commits (%u)", (unsigned)i, cases[i].script,
                           value, cases[i].want, (unsigned)f.changes, (unsigned)cases[i].changes, (unsigned)f.commits, (unsigned)cases[i].commits);
        }
        dw_close(&f);
    }
}

/* From right to left: the time is on the left of the date, both as they always are, and the arrows follow the screen. */
static void test_picker_right_to_left(void)
{
    static const struct { const char *script, *shown; } cases[] = {
        {"", "[25].12.2026  14:30"}, {">", "25.[12].2026  14:30"}, {">>>", "25.12.[2026]  14:30"},
        {"<", "25.12.2026  14:[30]"}, {"<<", "25.12.2026  [14]:30"}, {"<<<", "25.12.2026  [14]:30"},
        {"4", "04.[12].2026  14:30"},           /* typing goes on in the order of reading */
        {">>2027", "25.12.2027  [14]:30"},
    };
    size_t i;
    for (i = 0u; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        DwUi f;
        if (!dw_open_picker_ex(&f, &dw_german, DW_B, "2026-12-25T14:30", true, false)) return;
        LNV_CHECK_OK(lnv_node_focus(f.ui, f.node, LNV_FOCUS_TAB));
        dw_step(&f, LNV_NS_PER_MS);
        dw_do(&f, cases[i].script);
        DW_CHECK_STR(dw_shown(&f, f.node), cases[i].shown);
        dw_close(&f);
    }
}

/* The properties and the two functions. */
static void test_picker_values(void)
{
    static const struct { uint32_t parts; const char *text; LnvResult r; } texts[] = {
        {DW_D, "2026-12-25", LNV_OK}, {DW_D, "2026-12-25T14:30:05", LNV_OK}, {DW_D, "", LNV_OK},
        {DW_D, "14:30", LNV_ERR_INVALID_ARGUMENT}, {DW_D, "2026-13-25", LNV_ERR_INVALID_ARGUMENT}, {DW_D, "x", LNV_ERR_INVALID_ARGUMENT},
        {DW_T, "14:30", LNV_OK}, {DW_T, "14:30:05", LNV_OK}, {DW_T, "2026-12-25T14:30", LNV_OK},
        {DW_T, "2026-12-25", LNV_ERR_INVALID_ARGUMENT}, {DW_T, "24:00", LNV_ERR_INVALID_ARGUMENT},
        {DW_B, "2026-12-25T14:30", LNV_OK}, {DW_B, "2026-12-25", LNV_ERR_INVALID_ARGUMENT}, {DW_B, "14:30", LNV_ERR_INVALID_ARGUMENT},
    };
    DwUi f;
    LnvDateTime v, got;
    LnvNode other = {0u};
    bool has = true;
    size_t i;
    if (!dw_open_picker_ex(&f, &dw_german, DW_D, "", false, false)) return;
    for (i = 0u; i < sizeof(texts) / sizeof(texts[0]); ++i) {
        LNV_CHECK_OK(lnv_node_set_string(f.ui, f.node, LNV_PROP_DATE_TIME, ""));
        LNV_CHECK_OK(lnv_node_set_enum(f.ui, f.node, LNV_PROP_PARTS, texts[i].parts));
        LNV_CHECK_EQ_INT(lnv_node_set_string(f.ui, f.node, LNV_PROP_DATE_TIME, texts[i].text), texts[i].r);
        DW_CHECK_STR(dw_text(&f, f.node, LNV_PROP_DATE_TIME), texts[i].r == LNV_OK ? texts[i].text : "");
    }
    LNV_CHECK_EQ_INT(lnv_node_set_string(f.ui, f.node, LNV_PROP_MAX_DATE_TIME, "14:30"), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_OK(lnv_node_set_string(f.ui, f.node, LNV_PROP_MAX_DATE_TIME, "2026-12-25"));
    LNV_CHECK_EQ_INT(lnv_node_set_string(f.ui, f.node, LNV_PROP_TODAY, "2026-12-25T10:00"), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_OK(lnv_node_set_string(f.ui, f.node, LNV_PROP_MAX_DATE_TIME, ""));

    /* The longest text fits all `parts`, in any order; one that lacks a part is no value then. */
    LNV_CHECK_OK(lnv_node_set_string(f.ui, f.node, LNV_PROP_DATE_TIME, "2026-12-25T14:30:05"));
    LNV_CHECK_OK(lnv_node_set_enum(f.ui, f.node, LNV_PROP_PARTS, DW_T));
    DW_CHECK_STR(dw_shown(&f, f.node), "14:30");
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, f.node, LNV_PROP_SHOW_SECONDS, true));
    DW_CHECK_STR(dw_shown(&f, f.node), "14:30:05");
    LNV_CHECK_OK(lnv_node_set_enum(f.ui, f.node, LNV_PROP_PARTS, DW_D));
    DW_CHECK_STR(dw_shown(&f, f.node), "25.12.2026");
    LNV_CHECK_OK(lnv_node_set_string(f.ui, f.node, LNV_PROP_DATE_TIME, "2026-12-25"));
    LNV_CHECK_OK(lnv_node_set_enum(f.ui, f.node, LNV_PROP_PARTS, DW_T));
    DW_CHECK_STR(dw_shown(&f, f.node), "_:_:_");
    LNV_CHECK_OK(lnv_date_time_picker_get_value(f.ui, f.node, &got, &has));
    LNV_CHECK(!has);
    LNV_CHECK_OK(lnv_node_set_enum(f.ui, f.node, LNV_PROP_PARTS, DW_D));
    DW_CHECK_STR(dw_shown(&f, f.node), "25.12.2026");

    memset(&v, 0, sizeof(v));
    v.date.year = 2027;
    v.date.month = 1u;
    v.date.day = 2u;
    v.time.hour = 77u;   /* not shown: ignored */
    LNV_CHECK_OK(lnv_date_time_picker_set_value(f.ui, f.node, &v));
    DW_CHECK_STR(dw_text(&f, f.node, LNV_PROP_DATE_TIME), "2027-01-02");
    LNV_CHECK_OK(lnv_node_set_enum(f.ui, f.node, LNV_PROP_PARTS, DW_B));
    LNV_CHECK_EQ_INT(lnv_date_time_picker_set_value(f.ui, f.node, &v), LNV_ERR_INVALID_ARGUMENT);
    v.time.hour = 0u;
    LNV_CHECK_OK(lnv_date_time_picker_set_value(f.ui, f.node, &v));
    DW_CHECK_STR(dw_text(&f, f.node, LNV_PROP_DATE_TIME), "2027-01-02T00:00:00");
    LNV_CHECK_OK(lnv_node_set_enum(f.ui, f.node, LNV_PROP_PARTS, DW_T));
    LNV_CHECK_OK(lnv_date_time_picker_get_value(f.ui, f.node, &got, &has));
    LNV_CHECK(has && got.date.year == 0 && got.date.day == 0u && got.time.hour == 0u);   /* midnight is a value */
    LNV_CHECK_OK(lnv_date_time_picker_set_value(f.ui, f.node, NULL));
    LNV_CHECK_OK(lnv_date_time_picker_get_value(f.ui, f.node, &got, &has));
    LNV_CHECK(!has);

    /* Before `parts` has been set, a text for other parts is taken and is no value yet; one that is no date is refused. */
    LNV_CHECK_OK(lnv_node_create(f.ui, LNV_WIDGET_DATE_TIME_PICKER, &other));
    LNV_CHECK_OK(lnv_node_set_string(f.ui, other, LNV_PROP_DATE_TIME, "14:30"));
    LNV_CHECK_OK(lnv_node_set_string(f.ui, other, LNV_PROP_MIN_DATE_TIME, "08:00"));
    LNV_CHECK_EQ_INT(lnv_node_set_string(f.ui, other, LNV_PROP_MAX_DATE_TIME, "1:5"), LNV_ERR_INVALID_ARGUMENT);
    DW_CHECK_STR(dw_shown(&f, other), "_._._");
    LNV_CHECK_OK(lnv_node_set_enum(f.ui, other, LNV_PROP_PARTS, DW_T));
    DW_CHECK_STR(dw_shown(&f, other), "14:30");
    LNV_CHECK_EQ_INT(lnv_node_set_string(f.ui, other, LNV_PROP_DATE_TIME, "2026-12-25"), LNV_ERR_INVALID_ARGUMENT);
    lnv_node_destroy(f.ui, other);

    LNV_CHECK_OK(lnv_node_create(f.ui, LNV_WIDGET_CALENDAR, &other));
    LNV_CHECK_EQ_INT(lnv_date_time_picker_set_value(f.ui, other, &v), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_date_time_picker_get_value(f.ui, other, &got, &has), LNV_ERR_INVALID_ARGUMENT);
    lnv_node_destroy(f.ui, other);
    LNV_CHECK_EQ_INT(lnv_date_time_picker_set_value(f.ui, other, &v), LNV_ERR_STALE_HANDLE);
    LNV_CHECK_EQ_INT(lnv_date_time_picker_get_value(f.ui, other, &got, &has), LNV_ERR_STALE_HANDLE);
    lnv_ui_begin_read_only_(f.ui);
    LNV_CHECK_EQ_INT(lnv_date_time_picker_set_value(f.ui, f.node, &v), LNV_ERR_PRECONDITION);
    LNV_CHECK_OK(lnv_date_time_picker_get_value(f.ui, f.node, &got, &has));
    lnv_ui_end_read_only_(f.ui);
    LNV_CHECK_EQ_INT(f.changes + f.commits, 0);   /* the program raises no events */
    dw_close(&f);
}

/* The program writes while the user types. */
static void dw_round_minutes(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    LnvDateTime v;
    bool has;
    LNV_UNUSED(user);
    LNV_CHECK_OK(lnv_date_time_picker_get_value(ui, ev->target, &v, &has));
    v.time.minute = (uint8_t)(v.time.minute / 15u * 15u);
    LNV_CHECK_OK(lnv_date_time_picker_set_value(ui, ev->target, &v));
}

static void test_picker_program_writes(void)
{
    DwUi f;
    if (!dw_open_picker(&f, &dw_german, DW_T, "14:30")) return;
    dw_do(&f, "1");
    DW_CHECK_STR(dw_shown(&f, f.node), "[1]:30");
    LNV_CHECK_OK(lnv_node_set_string(f.ui, f.node, LNV_PROP_DATE_TIME, "14:30"));   /* the same: the user goes on */
    DW_CHECK_STR(dw_shown(&f, f.node), "[1]:30");
    LNV_CHECK_OK(lnv_node_set_string(f.ui, f.node, LNV_PROP_DATE_TIME, "16:45"));
    DW_CHECK_STR(dw_shown(&f, f.node), "[16]:45");
    dw_do(&f, "\t");
    DW_CHECK_STR(dw_text(&f, f.node, LNV_PROP_DATE_TIME), "16:45");
    LNV_CHECK_EQ_INT(f.changes + f.commits, 0);

    /* It rounds what the user enters: the user has still finished with it once. */
    LNV_CHECK_OK(lnv_node_on(f.ui, f.node, LNV_UI_EVENT_CHANGE, 0u, dw_round_minutes, NULL, NULL));
    LNV_CHECK_OK(lnv_node_focus(f.ui, f.node, LNV_FOCUS_TAB));
    dw_do(&f, ">22");
    DW_CHECK_STR(dw_shown(&f, f.node), "16:[15]");
    LNV_CHECK_EQ_INT(f.commits, 0);
    dw_do(&f, "\t");
    LNV_CHECK_EQ_INT(f.commits, 1);
    LNV_CHECK_OK(lnv_node_focus(f.ui, f.node, LNV_FOCUS_TAB));
    dw_do(&f, "\t");
    LNV_CHECK_EQ_INT(f.commits, 1);
    dw_close(&f);
}

/* ---- The popup (section 7.4) ---------------------------------------------------------------- */

static bool dw_is_open(DwUi *f) { return f->ui->popups.count != 0u; }

/* The calendar and the time in the popup. */
static LnvNode dw_in_popup(DwUi *f, LnvWidgetClassId widget)
{
    LnvNode n = {0u};
    const LnvUiNode_ *column;
    if (!dw_is_open(f)) return n;
    n = LNV_VEC_AT(&f->ui->popups, LnvUiPopupEntry_, 0u)->content;
    column = lnv_ui_get_node_(f->ui, lnv_ui_get_node_(f->ui, n)->first_child);
    for (n = column->first_child; n.id != 0u; n = lnv_ui_get_node_(f->ui, n)->next_sibling) {
        if (lnv_ui_get_node_(f->ui, n)->widget_id == widget) return n;
    }
    return n;
}

static LnvVec2 dw_button(DwUi *f)
{
    const LnvRect r = lnv_node_window_bounds(f->ui, f->node);
    return lnv_vec2(r.x + r.w - 10.0f, r.y + r.h * 0.5f);
}

static void dw_check(DwUi *f, int line, const char *want, bool open, uint32_t changes, uint32_t commits)
{
    const char *value = dw_text(f, f->node, LNV_PROP_DATE_TIME);
    LnvValue v;
    LNV_CHECK_OK(lnv_node_get(f->ui, f->node, LNV_PROP_OPEN, &v));
    if (strcmp(value, want) != 0 || dw_is_open(f) != open || v.u.b != open || f->changes != changes || f->commits != commits) {
        lnv_test_failf(__FILE__, line, "\"%s\" (\"%s\"), open %d %d (%d), %u changes (%u), %u commits (%u)", value, want, (int)dw_is_open(f), (int)v.u.b, (int)open,
                       (unsigned)f->changes, (unsigned)changes, (unsigned)f->commits, (unsigned)commits);
    }
}
#define DW_CHECK_BOX(want, open, changes, commits) dw_check(&f, __LINE__, want, open, changes, commits)

static void test_picker_popup_date(void)
{
    static const struct { LnvKey key; LnvKeyMods mods; bool opens; } keys[] = {
        {LNV_KEY_FROM_SCANCODE(LNV_SCANCODE_F1 + 3u), 0u, true}, {LNV_KEY_DOWN, LNV_MOD_ALT, true}, {LNV_KEY_UP, LNV_MOD_ALT, true},
        {LNV_KEY_DOWN, LNV_MOD_CTRL, false}, {LNV_KEY_FROM_SCANCODE(LNV_SCANCODE_F1 + 3u), LNV_MOD_ALT, false},
    };
    DwUi f;
    LnvNode cal;
    size_t i;
    if (!dw_open_picker(&f, &dw_german, DW_D, "2026-12-25")) return;
    LNV_CHECK_EQ_INT(dw_in_popup(&f, LNV_WIDGET_CALENDAR).id, 0);
    for (i = 0u; i < sizeof(keys) / sizeof(keys[0]); ++i) {   /* the same key closes it again */
        dw_key(&f, keys[i].key, keys[i].mods);
        DW_CHECK_BOX("2026-12-25", keys[i].opens, 0u, 0u);
        if (!keys[i].opens) continue;
        dw_key(&f, keys[i].key, keys[i].mods);
        DW_CHECK_BOX("2026-12-25", false, 0u, 0u);
        LNV_CHECK_EQ_INT(f.ui->focused_node.id, f.node.id);
    }

    /* A value of the program that is beyond a limit comes back as it was. */
    LNV_CHECK_OK(lnv_node_set_string(f.ui, f.node, LNV_PROP_MAX_DATE_TIME, "2026-12-20"));
    dw_key(&f, keys[0].key, 0u);
    dw_key(&f, LNV_KEY_ESCAPE, 0u);
    DW_CHECK_BOX("2026-12-25", false, 0u, 0u);
    LNV_CHECK_OK(lnv_node_set_string(f.ui, f.node, LNV_PROP_MAX_DATE_TIME, ""));

    /* The button, twice; then Escape; then a click outside. */
    dw_click(&f, dw_button(&f));
    DW_CHECK_BOX("2026-12-25", true, 0u, 0u);
    cal = dw_in_popup(&f, LNV_WIDGET_CALENDAR);
    LNV_CHECK_EQ_INT(f.ui->focused_node.id, cal.id);
    LNV_CHECK_EQ_INT(dw_in_popup(&f, LNV_WIDGET_DATE_TIME_PICKER).id, 0);
    DW_CHECK_STR(dw_cursor(&f, cal), "2026-12-25");
    dw_click(&f, dw_button(&f));
    DW_CHECK_BOX("2026-12-25", false, 0u, 0u);
    dw_click(&f, dw_button(&f));
    dw_key(&f, LNV_KEY_PAGEUP, 0u);
    dw_key(&f, LNV_KEY_UP, LNV_MOD_CTRL);
    dw_key(&f, LNV_KEY_ESCAPE, 0u);
    DW_CHECK_BOX("2026-12-25", false, 0u, 0u);
    dw_click(&f, dw_button(&f));
    DW_CHECK_STR(dw_cursor(&f, cal), "2026-12-25");   /* the days, and those around the value, every time */
    dw_click(&f, lnv_vec2(580.0f, 480.0f));
    DW_CHECK_BOX("2026-12-25", false, 0u, 0u);
    LNV_CHECK_OK(lnv_node_focus(f.ui, f.node, LNV_FOCUS_TAB));   /* the click has taken it away */

    /* The same day closes it and is no change; another one is one. */
    dw_key(&f, LNV_KEY_DOWN, LNV_MOD_ALT);
    dw_key(&f, LNV_KEY_RETURN, 0u);
    DW_CHECK_BOX("2026-12-25", false, 0u, 0u);
    dw_key(&f, LNV_KEY_DOWN, LNV_MOD_ALT);
    dw_click(&f, dw_middle(&f, cal, dw_day(2026, 12u, 3u)));
    DW_CHECK_BOX("2026-12-03", false, 1u, 1u);
    DW_CHECK_STR(f.at_change, "2026-12-03");
    dw_key(&f, LNV_KEY_DOWN, LNV_MOD_ALT);
    LNV_CHECK((dw_info(&f, cal, dw_day(2026, 12u, 3u)).base.states & LNV_SEM_STATE_SELECTED) != 0u);
    LNV_CHECK((dw_info(&f, cal, dw_day(2026, 12u, 25u)).base.states & LNV_SEM_STATE_SELECTED) == 0u);
    DW_CHECK_STR(dw_text(&f, cal, LNV_PROP_DATE), "");   /* it has nothing of its own */

    /* What had been typed before it opened is not taken back by Escape. */
    dw_key(&f, LNV_KEY_ESCAPE, 0u);
    dw_do(&f, "7");
    DW_CHECK_BOX("2026-12-07", false, 2u, 1u);
    dw_key(&f, LNV_KEY_DOWN, LNV_MOD_ALT);
    DW_CHECK_BOX("2026-12-07", true, 2u, 2u);
    dw_key(&f, LNV_KEY_ESCAPE, 0u);
    DW_CHECK_BOX("2026-12-07", false, 2u, 2u);

    /* Limits, the first day and the week numbers go to the calendar, also while it is open. */
    LNV_CHECK_OK(lnv_node_set_string(f.ui, f.node, LNV_PROP_MIN_DATE_TIME, "2026-12-05"));
    dw_key(&f, LNV_KEY_DOWN, LNV_MOD_ALT);
    LNV_CHECK((dw_info(&f, cal, dw_day(2026, 12u, 4u)).base.states & LNV_SEM_STATE_DISABLED) != 0u);
    LNV_CHECK((dw_info(&f, cal, dw_day(2026, 12u, 5u)).base.states & LNV_SEM_STATE_DISABLED) == 0u);
    LNV_CHECK((dw_info(&f, cal, dw_day(2026, 12u, 9u)).base.states & LNV_SEM_STATE_DISABLED) == 0u);
    LNV_CHECK_OK(lnv_node_set_string(f.ui, f.node, LNV_PROP_MAX_DATE_TIME, "2026-12-08"));
    LNV_CHECK_OK(lnv_node_set_enum(f.ui, f.node, LNV_PROP_FIRST_DAY_OF_WEEK, LNV_PROP_FIRST_DAY_OF_WEEK_WEDNESDAY));
    dw_step(&f, LNV_NS_PER_MS);
    LNV_CHECK_EQ_INT(dw_info(&f, cal, dw_day(2026, 12u, 2u)).col_index, 1);
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, f.node, LNV_PROP_SHOW_WEEK_NUMBERS, true));
    LNV_CHECK_OK(lnv_node_set_string(f.ui, f.node, LNV_PROP_TODAY, "2026-12-06"));
    dw_step(&f, LNV_NS_PER_MS);
    LNV_CHECK((dw_info(&f, cal, dw_day(2026, 12u, 9u)).base.states & LNV_SEM_STATE_DISABLED) != 0u);
    LNV_CHECK_EQ_INT(dw_info(&f, cal, dw_day(2026, 12u, 2u)).col_index, 1);
    LNV_CHECK(strstr(dw_info(&f, cal, dw_day(2026, 12u, 6u)).base.name, "Today") != NULL);
    LNV_CHECK_NEAR(lnv_node_window_bounds(f.ui, cal).w, 284.0f, 0.01f);
    LNV_CHECK_OK(lnv_node_set_string(f.ui, f.node, LNV_PROP_DATE_TIME, "2027-03-04"));
    DW_CHECK_STR(dw_cursor(&f, cal), "2027-03-04");
    dw_close(&f);
}

static void test_picker_popup_date_time(void)
{
    DwUi f;
    LnvNode cal, time;
    LnvVec2 other_day;
    if (!dw_open_picker(&f, &dw_german, DW_B, "2026-12-25T14:30")) return;
    dw_key(&f, LNV_KEY_DOWN, LNV_MOD_ALT);
    cal = dw_in_popup(&f, LNV_WIDGET_CALENDAR);
    time = dw_in_popup(&f, LNV_WIDGET_DATE_TIME_PICKER);
    LNV_REQUIRE(cal.id != 0u && time.id != 0u);
    DW_CHECK_STR(dw_shown(&f, time), "14:30");

    /* The day that is chosen already, in a page that shows it at the edge: its month comes back. */
    dw_click(&f, dw_middle(&f, cal, dw_day(2027, 1u, 3u)));
    DW_CHECK_BOX("2027-01-03T14:30", true, 1u, 0u);
    dw_key(&f, LNV_KEY_PAGEUP, 0u);
    DW_CHECK_STR(dw_info(&f, cal, 2u).base.name, "December 2026");
    dw_click(&f, dw_middle(&f, cal, dw_day(2027, 1u, 3u)));
    DW_CHECK_STR(dw_info(&f, cal, 2u).base.name, "January 2027");
    dw_key(&f, LNV_KEY_ESCAPE, 0u);
    DW_CHECK_BOX("2026-12-25T14:30", false, 2u, 0u);
    f.changes = 0u;
    dw_key(&f, LNV_KEY_DOWN, LNV_MOD_ALT);

    /* Two days and the time: one commit, at the end. */
    other_day = dw_middle(&f, cal, dw_day(2026, 12u, 3u));
    dw_click(&f, other_day);
    DW_CHECK_BOX("2026-12-03T14:30", true, 1u, 0u);
    dw_click(&f, dw_middle(&f, cal, dw_day(2026, 12u, 4u)));
    DW_CHECK_BOX("2026-12-04T14:30", true, 2u, 0u);
    dw_key(&f, LNV_KEY_TAB, 0u);
    LNV_CHECK_EQ_INT(f.ui->focused_node.id, time.id);
    dw_do(&f, "^");
    DW_CHECK_BOX("2026-12-04T15:30", true, 3u, 0u);
    DW_CHECK_STR(dw_shown(&f, time), "[15]:30");
    DW_CHECK_STR(dw_shown(&f, f.node), "04.12.2026  15:30");
    DW_CHECK_STR(dw_text(&f, time, LNV_PROP_DATE_TIME), "");   /* it has nothing of its own */
    dw_key(&f, LNV_KEY_TAB, LNV_MOD_SHIFT);
    LNV_CHECK_EQ_INT(f.ui->focused_node.id, cal.id);
    dw_key(&f, LNV_KEY_TAB, LNV_MOD_SHIFT);
    LNV_CHECK_EQ_INT(f.ui->focused_node.id, f.node.id);
    DW_CHECK_BOX("2026-12-04T15:30", false, 3u, 1u);

    /* Digits that are still being typed when it closes count, and Return closes it. */
    dw_key(&f, LNV_KEY_DOWN, LNV_MOD_ALT);
    dw_key(&f, LNV_KEY_TAB, 0u);
    dw_do(&f, "1");
    dw_click(&f, lnv_vec2(580.0f, 480.0f));
    DW_CHECK_BOX("2026-12-04T01:30", false, 4u, 2u);
    LNV_CHECK_OK(lnv_node_focus(f.ui, f.node, LNV_FOCUS_TAB));
    dw_key(&f, LNV_KEY_DOWN, LNV_MOD_ALT);
    dw_key(&f, LNV_KEY_TAB, 0u);
    dw_do(&f, "2\n");
    DW_CHECK_BOX("2026-12-04T02:30", false, 5u, 3u);

    /* Escape: first the digits, then everything, without a commit. */
    dw_key(&f, LNV_KEY_DOWN, LNV_MOD_ALT);
    dw_click(&f, other_day);
    dw_key(&f, LNV_KEY_TAB, 0u);
    dw_do(&f, "1");
    dw_key(&f, LNV_KEY_ESCAPE, 0u);
    DW_CHECK_STR(dw_shown(&f, time), "[02]:30");
    DW_CHECK_BOX("2026-12-03T02:30", true, 6u, 3u);
    dw_key(&f, LNV_KEY_ESCAPE, 0u);
    DW_CHECK_BOX("2026-12-04T02:30", false, 7u, 3u);
    DW_CHECK_STR(f.at_change, "2026-12-04T02:30");
    dw_key(&f, LNV_KEY_DOWN, LNV_MOD_ALT);
    dw_key(&f, LNV_KEY_ESCAPE, 0u);
    DW_CHECK_BOX("2026-12-04T02:30", false, 7u, 3u);

    /* There and back: nothing to commit. */
    dw_key(&f, LNV_KEY_DOWN, LNV_MOD_ALT);
    dw_click(&f, other_day);
    dw_click(&f, dw_middle(&f, cal, dw_day(2026, 12u, 4u)));
    dw_click(&f, dw_button(&f));
    DW_CHECK_BOX("2026-12-04T02:30", false, 9u, 3u);

    /* The program writes while it is open: Escape goes back to that. */
    dw_key(&f, LNV_KEY_DOWN, LNV_MOD_ALT);
    dw_click(&f, other_day);
    LNV_CHECK_OK(lnv_node_set_string(f.ui, f.node, LNV_PROP_DATE_TIME, "2026-12-10T08:00"));
    DW_CHECK_STR(dw_shown(&f, time), "08:00");
    DW_CHECK_STR(dw_cursor(&f, cal), "2026-12-10");
    dw_key(&f, LNV_KEY_ESCAPE, 0u);
    DW_CHECK_BOX("2026-12-10T08:00", false, 10u, 3u);
    dw_key(&f, LNV_KEY_DOWN, LNV_MOD_ALT);
    LNV_CHECK_OK(lnv_node_set_string(f.ui, f.node, LNV_PROP_DATE_TIME, "2026-12-11T08:00"));
    dw_click(&f, other_day);
    dw_key(&f, LNV_KEY_ESCAPE, 0u);
    DW_CHECK_BOX("2026-12-11T08:00", false, 12u, 3u);

    /* Without a value: a day takes the time that it is, and the time takes today. */
    LNV_CHECK_OK(lnv_node_set_string(f.ui, f.node, LNV_PROP_DATE_TIME, ""));
    dw_key(&f, LNV_KEY_DOWN, LNV_MOD_ALT);
    DW_CHECK_STR(dw_cursor(&f, cal), "2026-12-25");
    DW_CHECK_STR(dw_shown(&f, time), "_:_");
    dw_click(&f, other_day);
    DW_CHECK_BOX("2026-12-03T09:05", true, 13u, 3u);
    dw_key(&f, LNV_KEY_ESCAPE, 0u);
    DW_CHECK_BOX("", false, 14u, 3u);
    dw_key(&f, LNV_KEY_DOWN, LNV_MOD_ALT);
    dw_key(&f, LNV_KEY_TAB, 0u);
    dw_do(&f, "0715\n");
    DW_CHECK_BOX("2026-12-25T07:15", false, 15u, 4u);

    /* showSeconds and the limits reach the time. */
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, f.node, LNV_PROP_SHOW_SECONDS, true));
    LNV_CHECK_OK(lnv_node_set_string(f.ui, f.node, LNV_PROP_MAX_DATE_TIME, "2026-12-25T07:20"));
    dw_key(&f, LNV_KEY_DOWN, LNV_MOD_ALT);
    dw_key(&f, LNV_KEY_TAB, 0u);
    DW_CHECK_STR(dw_shown(&f, time), "[07]:15:00");
    dw_do(&f, "^");
    DW_CHECK_STR(dw_shown(&f, time), "[07]:20:00");
    DW_CHECK_BOX("2026-12-25T07:20:00", true, 16u, 4u);
    {   /* also while it is open: the time gets narrower, and wider again */
        const float wide = lnv_node_window_bounds(f.ui, time).w;
        LNV_CHECK_OK(lnv_node_set_bool(f.ui, f.node, LNV_PROP_SHOW_SECONDS, false));
        dw_step(&f, LNV_NS_PER_MS);
        DW_CHECK_STR(dw_shown(&f, time), "[07]:20");
        DW_CHECK_STR(dw_shown(&f, f.node), "25.12.2026  07:20");
        LNV_CHECK(lnv_node_window_bounds(f.ui, time).w < wide);
        LNV_CHECK_OK(lnv_node_set_bool(f.ui, f.node, LNV_PROP_SHOW_SECONDS, true));
        dw_step(&f, LNV_NS_PER_MS);
        LNV_CHECK_NEAR(lnv_node_window_bounds(f.ui, time).w, wide, 0.01f);
    }
    dw_close(&f);
}

/* `open` from the program, other `parts`, disabled, and the ways out of a popup that nobody asked for. */
static void test_picker_open_property(void)
{
    DwUi f;
    LnvNode button = {0u};
    if (!dw_open_picker_ex(&f, &dw_german, DW_B, "2026-12-25T14:30", false, false)) return;
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, f.node, LNV_PROP_OPEN, true));
    dw_step(&f, LNV_NS_PER_MS);
    DW_CHECK_BOX("2026-12-25T14:30", true, 0u, 0u);
    dw_click(&f, dw_middle(&f, dw_in_popup(&f, LNV_WIDGET_CALENDAR), dw_day(2026, 12u, 3u)));
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, f.node, LNV_PROP_OPEN, false));
    DW_CHECK_BOX("2026-12-03T14:30", false, 1u, 1u);

    LNV_CHECK_OK(lnv_node_set_bool(f.ui, f.node, LNV_PROP_OPEN, true));
    LNV_CHECK_OK(lnv_node_set_enum(f.ui, f.node, LNV_PROP_PARTS, DW_D));   /* closes, and has another content the next time */
    DW_CHECK_BOX("2026-12-03T14:30", false, 1u, 1u);
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, f.node, LNV_PROP_OPEN, true));
    dw_step(&f, LNV_NS_PER_MS);
    LNV_CHECK(dw_is_open(&f) && dw_in_popup(&f, LNV_WIDGET_DATE_TIME_PICKER).id == 0u);
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, f.node, LNV_PROP_OPEN, false));

    LNV_CHECK_OK(lnv_node_set_enum(f.ui, f.node, LNV_PROP_PARTS, DW_T));   /* nothing to open */
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, f.node, LNV_PROP_OPEN, true));
    LNV_CHECK(!dw_is_open(&f));
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, f.node, LNV_PROP_OPEN, false));
    LNV_CHECK_OK(lnv_node_set_enum(f.ui, f.node, LNV_PROP_PARTS, DW_D));

    /* Set before the box is in the tree, as a layout does. */
    LNV_CHECK_OK(lnv_node_create(f.ui, LNV_WIDGET_DATE_TIME_PICKER, &button));
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, button, LNV_PROP_OPEN, true));
    LNV_CHECK_OK(lnv_node_append(f.ui, lnv_ui_get_node_(f.ui, f.node)->parent, button));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, button, LNV_PROP_ABSOLUTE_LEFT, lnv_length_dp(150.0f)));
    dw_step(&f, LNV_NS_PER_MS);
    LNV_CHECK(dw_is_open(&f));
    if (dw_is_open(&f)) {
        LNV_CHECK_NEAR(lnv_node_window_bounds(f.ui, LNV_VEC_AT(&f.ui->popups, LnvUiPopupEntry_, 0u)->content).x, 150.0f, 0.01f);
    }
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, button, LNV_PROP_OPEN, false));

    /* Tab leaves the calendar for what is behind the box. */
    LNV_CHECK_OK(lnv_node_focus(f.ui, f.node, LNV_FOCUS_TAB));
    dw_key(&f, LNV_KEY_DOWN, LNV_MOD_ALT);
    dw_key(&f, LNV_KEY_TAB, 0u);
    LNV_CHECK(!dw_is_open(&f));
    LNV_CHECK_EQ_INT(f.ui->focused_node.id, button.id);

    LNV_CHECK_OK(lnv_node_set_bool(f.ui, f.node, LNV_PROP_ENABLED, false));
    dw_step(&f, LNV_NS_PER_MS);
    dw_click(&f, dw_button(&f));
    LNV_CHECK(!dw_is_open(&f));
    LNV_CHECK_EQ_INT(f.changes, 1);
    LNV_CHECK_EQ_INT(f.commits, 1);
    lnv_node_destroy(f.ui, f.node);   /* with the popup that it has */
    dw_step(&f, LNV_NS_PER_MS);
    dw_close(&f);
}

/* A model that answers at once, from inside the write of the control. */
typedef struct DwAnswer {
    LnvModel model;
    DwUi *f;
    char at[32];
    bool open, keep_open, deny_open, correct;
    int leave;   /* 1: close the popup, 2: take the focus, 3: destroy the control */
} DwAnswer;

static LnvResult dw_answer_get(LnvModel *model, const char *path, LnvValue *out)
{
    const DwAnswer *a = (const DwAnswer *)(void *)model;
    *out = strcmp(path, "open") == 0 ? lnv_value_bool(a->open) : lnv_value_string(a->at, strlen(a->at));
    return LNV_OK;
}

static LnvResult dw_answer_set(LnvModel *model, const char *path, const LnvValue *value)
{
    DwAnswer *a = (DwAnswer *)(void *)model;
    if (strcmp(path, "open") == 0) {
        a->open = value->u.b;
        if (a->keep_open && !a->open) {
            a->keep_open = false;
            LNV_CHECK_OK(lnv_node_set_bool(a->f->ui, a->f->node, LNV_PROP_OPEN, true));
        } else if (a->deny_open && a->open) {
            a->deny_open = false;
            LNV_CHECK_OK(lnv_node_set_bool(a->f->ui, a->f->node, LNV_PROP_OPEN, false));
        }
        return LNV_OK;
    }
    (void)snprintf(a->at, sizeof(a->at), "%.*s", (int)value->u.str.len, value->u.str.ptr);
    if (a->correct) {
        a->correct = false;
        LNV_CHECK_OK(lnv_node_set_string(a->f->ui, a->f->node, LNV_PROP_DATE_TIME, "2026-12-31T09:00"));
    }
    if (a->leave != 0) {
        const LnvNode none = {0u};
        const int leave = a->leave;
        a->leave = 0;
        if (leave == 1) LNV_CHECK_OK(lnv_node_set_bool(a->f->ui, a->f->node, LNV_PROP_OPEN, false));
        if (leave == 2) LNV_CHECK_OK(lnv_node_focus(a->f->ui, none, LNV_FOCUS_PROGRAM));
        if (leave == 3) lnv_node_destroy(a->f->ui, a->f->node);
    }
    return LNV_OK;
}

static LnvResult dw_answer_subscribe(LnvModel *model, const char *path, LnvModelChangedFn fn, void *user, uint64_t *out_token)
{
    LNV_UNUSED(model);
    LNV_UNUSED(path);
    LNV_UNUSED(fn);
    LNV_UNUSED(user);
    *out_token = 1u;
    return LNV_OK;
}

static void dw_answer_unsubscribe(LnvModel *model, uint64_t token)
{
    LNV_UNUSED(model);
    LNV_UNUSED(token);
}

static const LnvModelVtbl dw_answer_vtbl = {(uint32_t)sizeof(LnvModelVtbl), dw_answer_get, dw_answer_set, dw_answer_subscribe, dw_answer_unsubscribe};

/* What it writes is the program's: Escape leaves it alone (section 7.4), and `open` says what is there. */
static void test_picker_model_answers_at_once(void)
{
    DwUi f;
    DwAnswer a;
    LnvBindingDesc bd = lnv_binding_desc_default();
    memset(&a, 0, sizeof(a));
    a.model.vtbl = &dw_answer_vtbl;
    a.f = &f;
    (void)snprintf(a.at, sizeof(a.at), "2026-12-25T14:30");
    if (!dw_open_picker(&f, &dw_german, DW_B, "2026-12-25T14:30")) return;
    bd.model = &a.model;
    bd.mode = LNV_BINDING_TWO_WAY;
    bd.path = "at";
    LNV_CHECK_OK(lnv_node_bind(f.ui, f.node, LNV_PROP_DATE_TIME, &bd, NULL));
    bd.path = "open";
    LNV_CHECK_OK(lnv_node_bind(f.ui, f.node, LNV_PROP_OPEN, &bd, NULL));

    dw_key(&f, LNV_KEY_DOWN, LNV_MOD_ALT);
    a.correct = true;
    dw_do(&f, ">\n");
    DW_CHECK_BOX("2026-12-31T09:00", true, 1u, 0u);
    dw_do(&f, "\033");
    DW_CHECK_BOX("2026-12-31T09:00", false, 1u, 0u);

    dw_key(&f, LNV_KEY_DOWN, LNV_MOD_ALT);
    a.keep_open = true;
    dw_do(&f, "\033");
    DW_CHECK_BOX("2026-12-31T09:00", true, 1u, 0u);
    dw_do(&f, "\033");
    DW_CHECK_BOX("2026-12-31T09:00", false, 1u, 0u);

    /* The user has finished something, whatever has become of it: in the box, and in the popup. */
    a.correct = true;
    dw_do(&f, "^");
    DW_CHECK_BOX("2026-12-31T09:00", false, 2u, 1u);
    dw_key(&f, LNV_KEY_DOWN, LNV_MOD_ALT);
    a.correct = true;
    dw_do(&f, "<\n");
    DW_CHECK_BOX("2026-12-31T09:00", true, 3u, 1u);
    dw_key(&f, LNV_KEY_DOWN, LNV_MOD_ALT);
    DW_CHECK_BOX("2026-12-31T09:00", false, 3u, 2u);
    dw_close(&f);
}

/* When a two-way `open` model refuses close by writing open=true back, do not commit and keep the undo baseline (KI-1295). */
static void test_picker_open_kept_by_model(void)
{
    DwUi f;
    DwAnswer a;
    LnvBindingDesc bd = lnv_binding_desc_default();
    memset(&a, 0, sizeof(a));
    a.model.vtbl = &dw_answer_vtbl;
    a.f = &f;
    (void)snprintf(a.at, sizeof(a.at), "2026-12-25T14:30");
    if (!dw_open_picker(&f, &dw_german, DW_B, "2026-12-25T14:30")) return;
    bd.model = &a.model;
    bd.mode = LNV_BINDING_TWO_WAY;
    bd.path = "at";
    LNV_CHECK_OK(lnv_node_bind(f.ui, f.node, LNV_PROP_DATE_TIME, &bd, NULL));
    bd.path = "open";
    LNV_CHECK_OK(lnv_node_bind(f.ui, f.node, LNV_PROP_OPEN, &bd, NULL));

    /* 1. Edit in popup, Escape refused by model -> stays open, no commit, then Escape allowed -> reverts to original base. */
    dw_key(&f, LNV_KEY_DOWN, LNV_MOD_ALT);
    dw_do(&f, ">\n");
    DW_CHECK_BOX("2026-12-26T14:30", true, 1u, 0u);
    a.keep_open = true;
    dw_do(&f, "\033");
    DW_CHECK_BOX("2026-12-26T14:30", true, 1u, 0u);
    dw_do(&f, "\033");
    DW_CHECK_BOX("2026-12-25T14:30", false, 2u, 0u);

    /* 2. Edit in popup, Enter refused by model -> stays open, no commit yet, then Enter allowed -> commits once. */
    dw_key(&f, LNV_KEY_DOWN, LNV_MOD_ALT);
    dw_do(&f, ">\n");
    DW_CHECK_BOX("2026-12-26T14:30", true, 3u, 0u);
    a.keep_open = true;
    dw_key(&f, LNV_KEY_DOWN, LNV_MOD_ALT);
    DW_CHECK_BOX("2026-12-26T14:30", true, 3u, 0u);
    dw_key(&f, LNV_KEY_DOWN, LNV_MOD_ALT);
    DW_CHECK_BOX("2026-12-26T14:30", false, 3u, 1u);

    dw_close(&f);
}

static char dw_order[8];

static void dw_note_order(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    const size_t len = strlen(dw_order);
    LNV_UNUSED(ui);
    LNV_UNUSED(user);
    if (len + 1u >= sizeof(dw_order)) return;
    dw_order[len] = ev->type == LNV_UI_EVENT_CHANGE ? 'c' : 'v';
    dw_order[len + 1u] = '\0';
}

/* A model that ends the editing from inside the write: onValueCommitted still comes once, and after onChange. */
static void test_picker_model_ends_the_editing(void)
{
    int leave;
    for (leave = 1; leave <= 3; ++leave) {
        DwUi f;
        DwAnswer a;
        LnvBindingDesc bd = lnv_binding_desc_default();
        memset(&a, 0, sizeof(a));
        a.model.vtbl = &dw_answer_vtbl;
        a.f = &f;
        (void)snprintf(a.at, sizeof(a.at), "2026-12-25T14:30");
        if (!dw_open_picker(&f, &dw_german, DW_B, "2026-12-25T14:30")) return;
        bd.model = &a.model;
        bd.mode = LNV_BINDING_TWO_WAY;
        bd.path = "at";
        LNV_CHECK_OK(lnv_node_bind(f.ui, f.node, LNV_PROP_DATE_TIME, &bd, NULL));
        LNV_CHECK_OK(lnv_node_on(f.ui, f.node, LNV_UI_EVENT_CHANGE, 0u, dw_note_order, NULL, NULL));
        LNV_CHECK_OK(lnv_node_on(f.ui, f.node, LNV_UI_EVENT_VALUE_COMMITTED, 0u, dw_note_order, NULL, NULL));
        dw_order[0] = '\0';
        if (leave == 1) dw_key(&f, LNV_KEY_DOWN, LNV_MOD_ALT);
        a.leave = leave;
        dw_do(&f, leave == 1 ? ">\n" : "^");
        DW_CHECK_STR(dw_order, leave == 3 ? "" : "cv");
        if (leave != 3) {   /* nothing of it is left for the next change */
            LNV_CHECK_OK(lnv_node_focus(f.ui, f.node, LNV_FOCUS_TAB));
            dw_do(&f, "^");
            DW_CHECK_STR(dw_order, "cvcv");
        }
        dw_close(&f);
    }
}

/* A change that there was no memory for is none: what the program writes later is not the user's to finish. */
static void test_picker_failed_write(void)
{
    DwUi f;
    int64_t left;
    uint32_t failed = 0u;
    for (left = 0; left < 12; ++left) {
        if (!dw_open_picker(&f, &dw_german, DW_B, "2026-12-25T14:30")) return;
        dw_key(&f, LNV_KEY_DOWN, LNV_MOD_ALT);
        dw_do(&f, ">");
        lnv_tracking_allocator_fail_after(&f.tr, left);
        dw_do(&f, "\n");   /* the day in the popup, which is finished when that closes */
        lnv_tracking_allocator_fail_after(&f.tr, -1);
        if (f.changes == 0) {
            ++failed;
            LNV_CHECK_OK(lnv_node_set_string(f.ui, f.node, LNV_PROP_DATE_TIME, "2026-01-01T00:00"));
            dw_key(&f, LNV_KEY_DOWN, LNV_MOD_ALT);
            DW_CHECK_BOX("2026-01-01T00:00", false, 0u, 0u);
        }
        dw_close(&f);
    }
    LNV_CHECK(failed > 0u);
}

/* `open = true` that is refused leaves nothing behind. */
static void test_picker_open_refused(void)
{
    DwUi f;
    int64_t left;
    LnvResult r = LNV_ERR_OUT_OF_MEMORY;
    for (left = 0; r == LNV_ERR_OUT_OF_MEMORY; ++left) {
        if (!dw_open_picker(&f, &dw_german, DW_B, "2026-12-25T14:30")) return;
        lnv_tracking_allocator_fail_after(&f.tr, left);
        r = lnv_node_set_bool(f.ui, f.node, LNV_PROP_OPEN, true);
        lnv_tracking_allocator_fail_after(&f.tr, -1);
        DW_CHECK_BOX("2026-12-25T14:30", r == LNV_OK, 0u, 0u);
        if (r != LNV_OK) dw_key(&f, LNV_KEY_DOWN, LNV_MOD_ALT);
        DW_CHECK_BOX("2026-12-25T14:30", true, 0u, 0u);
        dw_do(&f, "\033");
        DW_CHECK_BOX("2026-12-25T14:30", false, 0u, 0u);
        dw_close(&f);
    }
    LNV_CHECK_OK(r);
    LNV_CHECK(left > 5);
}

static void dw_only_time(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    LNV_UNUSED(user);
    LNV_CHECK_OK(lnv_node_set_enum(ui, ev->target, LNV_PROP_PARTS, DW_T));
}

/* What the program does to the box and to the popup between two openings. */
static void test_picker_opens_what_there_is(void)
{
    DwUi f;
    if (!dw_open_picker(&f, &dw_german, DW_B, "2026-12-25T14:30")) return;
    dw_key(&f, LNV_KEY_DOWN, LNV_MOD_ALT);
    lnv_node_destroy(f.ui, LNV_VEC_AT(&f.ui->popups, LnvUiPopupEntry_, 0u)->content);
    dw_step(&f, LNV_NS_PER_MS);
    DW_CHECK_BOX("2026-12-25T14:30", false, 0u, 0u);
    dw_key(&f, LNV_KEY_DOWN, LNV_MOD_ALT);
    DW_CHECK_BOX("2026-12-25T14:30", true, 0u, 0u);
    dw_do(&f, "\033");

    LNV_CHECK_OK(lnv_node_on(f.ui, f.node, LNV_UI_EVENT_VALUE_COMMITTED, 0u, dw_only_time, NULL, NULL));
    dw_do(&f, "3");
    dw_key(&f, LNV_KEY_DOWN, LNV_MOD_ALT);
    LNV_CHECK_EQ_INT(f.commits, 1);
    LNV_CHECK(!dw_is_open(&f));
    dw_close(&f);
}

/* The function for the days, set before the calendar is there and while it is. */
static LnvCalendarDayFlags dw_no_even_days(void *user, LnvDate date)
{
    ++*(uint32_t *)user;
    return date.day % 2u == 0u ? LNV_CALENDAR_DAY_DISABLED : 0u;
}

static void test_picker_day_flags(void)
{
    DwUi f;
    LnvNode cal;
    uint32_t asked = 0u, before, other = 0u;
    if (!dw_open_picker(&f, &dw_german, DW_D, "2026-12-25")) return;
    LNV_CHECK_OK(lnv_calendar_set_day_flags(f.ui, f.node, dw_no_even_days, &asked));
    LNV_CHECK_OK(lnv_calendar_days_changed(f.ui, f.node));
    LNV_CHECK_EQ_INT(asked, 0);
    dw_key(&f, LNV_KEY_DOWN, LNV_MOD_ALT);
    cal = dw_in_popup(&f, LNV_WIDGET_CALENDAR);
    LNV_CHECK((dw_info(&f, cal, dw_day(2026, 12u, 4u)).base.states & LNV_SEM_STATE_DISABLED) != 0u);
    dw_click(&f, dw_middle(&f, cal, dw_day(2026, 12u, 4u)));
    DW_CHECK_BOX("2026-12-25", true, 0u, 0u);
    before = asked;
    LNV_CHECK_OK(lnv_calendar_days_changed(f.ui, f.node));
    (void)dw_info(&f, cal, dw_day(2026, 12u, 4u));
    LNV_CHECK_EQ_INT(asked, before + 42u);
    LNV_CHECK_OK(lnv_calendar_set_day_flags(f.ui, f.node, dw_no_even_days, &other));   /* the same function for someone else */
    (void)dw_info(&f, cal, dw_day(2026, 12u, 4u));
    LNV_CHECK(asked == before + 42u && other == 42u);
    LNV_CHECK_OK(lnv_calendar_set_day_flags(f.ui, f.node, NULL, NULL));
    dw_click(&f, dw_middle(&f, cal, dw_day(2026, 12u, 4u)));
    DW_CHECK_BOX("2026-12-04", false, 1u, 1u);
    dw_close(&f);
}

/* The buttons of a time: one step, and more while they are held. */
static void test_picker_stepper(void)
{
    DwUi f;
    LnvVec2 up, down;
    if (!dw_open_picker_ex(&f, &dw_german, DW_T, "14:30", false, false)) return;
    up = dw_middle(&f, f.node, 1u);
    down = dw_middle(&f, f.node, 2u);
    LNV_CHECK(up.y < down.y);
    dw_click(&f, up);
    DW_CHECK_BOX("15:30", false, 1u, 1u);
    LNV_CHECK_EQ_INT(f.ui->focused_node.id, f.node.id);
    dw_pointer(&f, LNV_EVENT_POINTER_DOWN, down, LNV_BUTTON_LEFT, 0.0f);
    dw_step(&f, LNV_NS_PER_MS);
    DW_CHECK_BOX("14:30", false, 2u, 2u);
    dw_step(&f, 390 * LNV_NS_PER_MS);
    DW_CHECK_BOX("14:30", false, 2u, 2u);
    dw_step(&f, 20 * LNV_NS_PER_MS);
    DW_CHECK_BOX("13:30", false, 3u, 3u);
    dw_step(&f, 60 * LNV_NS_PER_MS);
    DW_CHECK_BOX("12:30", false, 4u, 4u);
    dw_pointer(&f, LNV_EVENT_POINTER_MOVE, lnv_vec2(500.0f, 400.0f), LNV_BUTTON_NONE, 0.0f);   /* waits while the pointer is away */
    dw_step(&f, LNV_NS_PER_MS);
    dw_step(&f, 60 * LNV_NS_PER_MS);
    dw_step(&f, 60 * LNV_NS_PER_MS);
    DW_CHECK_BOX("12:30", false, 4u, 4u);
    dw_pointer(&f, LNV_EVENT_POINTER_MOVE, down, LNV_BUTTON_NONE, 0.0f);
    dw_step(&f, LNV_NS_PER_MS);
    dw_step(&f, 60 * LNV_NS_PER_MS);
    DW_CHECK_BOX("11:30", false, 5u, 5u);
    dw_pointer(&f, LNV_EVENT_POINTER_UP, down, LNV_BUTTON_LEFT, 0.0f);
    dw_step(&f, LNV_NS_PER_MS);
    dw_step(&f, 600 * LNV_NS_PER_MS);
    DW_CHECK_BOX("11:30", false, 5u, 5u);

    /* The other one repeats too, until the focus goes or the box is disabled, although the button is still held. */
    {
        LnvNode none = {0u};
        dw_pointer(&f, LNV_EVENT_POINTER_DOWN, up, LNV_BUTTON_LEFT, 0.0f);
        dw_step(&f, LNV_NS_PER_MS);
        dw_step(&f, 410 * LNV_NS_PER_MS);
        DW_CHECK_BOX("13:30", false, 7u, 7u);
        LNV_CHECK_OK(lnv_node_focus(f.ui, none, LNV_FOCUS_PROGRAM));
        dw_step(&f, 60 * LNV_NS_PER_MS);
        dw_step(&f, 60 * LNV_NS_PER_MS);
        dw_pointer(&f, LNV_EVENT_POINTER_UP, up, LNV_BUTTON_LEFT, 0.0f);
        DW_CHECK_BOX("13:30", false, 7u, 7u);
        LNV_CHECK_OK(lnv_node_focus(f.ui, f.node, LNV_FOCUS_PROGRAM));
        dw_do(&f, "vv");
        DW_CHECK_BOX("11:30", false, 9u, 9u);
        f.changes = f.commits = 5u;
    }

    /* The wheel: whole notches, only with the focus. */
    dw_wheel(&f, up, 1.0f);
    dw_wheel(&f, up, 0.1f);
    DW_CHECK_BOX("12:30", false, 6u, 6u);
    dw_wheel(&f, up, -1.0f);
    DW_CHECK_BOX("11:30", false, 7u, 7u);
    f.changes = f.commits = 5u;
    dw_wheel(&f, up, 0.5f);
    DW_CHECK_BOX("11:30", false, 5u, 5u);
    dw_wheel(&f, up, 0.5f);
    DW_CHECK_BOX("12:30", false, 6u, 6u);
    dw_wheel(&f, up, -2.0f);
    DW_CHECK_BOX("10:30", false, 7u, 7u);
    dw_do(&f, "\t");
    dw_wheel(&f, up, 1.0f);
    DW_CHECK_BOX("10:30", false, 7u, 7u);
    dw_close(&f);
}

/* A click chooses the nearest part, also where the text does not have enough room. */
static void test_picker_pointer(void)
{
    static const struct { bool rtl; float x; const char *shown; } cases[] = {
        {false, 1.0f, "[25].12.2026  14:30"}, {false, 60.0f, "25.12.[2026]  14:30"}, {false, 300.0f, "25.12.2026  14:[30]"},
        {true, 40.0f, "25.12.2026  [14]:30"}, {true, 160.0f, "25.12.[2026]  14:30"},
    };
    size_t i;
    for (i = 0u; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        DwUi f;
        if (!dw_open_picker_ex(&f, &dw_german, DW_B, "2026-12-25T14:30", cases[i].rtl, false)) return;
        LNV_CHECK_OK(lnv_node_set_length(f.ui, f.node, LNV_PROP_WIDTH, lnv_length_dp(cases[i].rtl ? 200.0f : 400.0f)));
        dw_step(&f, LNV_NS_PER_MS);
        dw_click(&f, lnv_vec2(lnv_node_window_bounds(f.ui, f.node).x + cases[i].x, 37.0f));
        DW_CHECK_STR(dw_shown(&f, f.node), cases[i].shown);
        dw_do(&f, "\t");
        DW_CHECK_BOX("2026-12-25T14:30", false, 0u, 0u);
        dw_close(&f);
    }
}

/* A press on another part takes the digits that are in the first one along. */
static void test_picker_pointer_while_typing(void)
{
    DwUi f;
    if (!dw_open_picker(&f, &dw_german, DW_D, "2026-12-25")) return;
    dw_do(&f, "3");
    DW_CHECK_BOX("2026-12-25", false, 0u, 0u);
    dw_click(&f, lnv_vec2(70.0f, 37.0f));
    DW_CHECK_STR(dw_shown(&f, f.node), "03.12.[2026]");
    DW_CHECK_BOX("2026-12-03", false, 1u, 0u);
    dw_close(&f);
}

/* What is missing comes from the clock, and from the day that the program calls today if there is one. */
static void test_picker_begins_with_now(void)
{
    static const struct { const DwStyle *style; uint32_t parts, hour; bool given; const char *script, *want; } cases[] = {
        {&dw_english, DW_T, 15u, false, "5^", "17:45:30"},   /* the hour is typed, the rest and "PM" are from the clock */
        {&dw_english, DW_T, 12u, false, "5^", "17:45:30"},
        {&dw_english, DW_T, 11u, false, "5^", "05:45:30"},
        {&dw_english, DW_T, 15u, false, "^", "15:45:30"},
        {&dw_english, DW_T, 15u, false, ">>>a<<<^", "03:45:30"},   /* only "AM" is typed */
        {&dw_english, DW_T, 3u, false, ">>>p<<<^", "15:45:30"},
        {&dw_german, DW_D, 15u, false, "^", "2031-05-06"},
        {&dw_german, DW_D, 15u, true, "^", "2026-12-25"},
        {&dw_german, DW_B, 15u, false, "7^", "2031-05-07T15:45:30"},
        {&dw_german, DW_B, 15u, true, "^", "2026-12-25T15:45:30"},
    };
    size_t i;
    for (i = 0u; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        DwUi f;
        LnvNode box = {0u}, parent;
        if (!dw_open_picker(&f, cases[i].style, cases[i].parts, "")) return;
        dw_set_clock(2031, 5u, 6u, cases[i].hour, 45u);
        dw_clock.time.second = 30u;
        parent = lnv_ui_get_node_(f.ui, f.node)->parent;
        LNV_CHECK_OK(lnv_node_create(f.ui, LNV_WIDGET_DATE_TIME_PICKER, &box));   /* one that has never had a `today` */
        LNV_CHECK_OK(lnv_node_append(f.ui, parent, box));
        LNV_CHECK_OK(lnv_node_set_enum(f.ui, box, LNV_PROP_PARTS, cases[i].parts));
        LNV_CHECK_OK(lnv_node_set_bool(f.ui, box, LNV_PROP_SHOW_SECONDS, true));
        if (cases[i].given) LNV_CHECK_OK(lnv_node_set_string(f.ui, box, LNV_PROP_TODAY, "2026-12-25"));
        dw_step(&f, LNV_NS_PER_MS);
        LNV_CHECK_OK(lnv_node_focus(f.ui, box, LNV_FOCUS_TAB));
        dw_do(&f, cases[i].script);
        DW_CHECK_STR(dw_text(&f, box, LNV_PROP_DATE_TIME), cases[i].want);
        dw_close(&f);
    }
}

/* ---- Text input, semantics, layout ---------------------------------------------------------- */

typedef struct DwHost {
    LnvTextInputConfig cfg;
    uint32_t calls;
} DwHost;

static LnvResult dw_text_input(void *user, LnvViewportId viewport, const LnvTextInputConfig *cfg)
{
    DwHost *h = (DwHost *)user;
    LNV_UNUSED(viewport);
    h->cfg = *cfg;
    ++h->calls;
    return LNV_OK;
}

/* The keyboard on the screen gets digits, and it is told where the current part is. */
static void test_picker_text_input(void)
{
    DwUi f;
    DwHost h;
    float day_x;
    memset(&h, 0, sizeof(h));
    if (!dw_open_picker_ex(&f, &dw_german, DW_D, "2026-12-25", false, false)) return;
    f.ui->host.set_text_input_ex = dw_text_input;
    f.ui->host.user = &h;
    f.ui->has_host = true;
    LNV_CHECK_OK(lnv_node_focus(f.ui, f.node, LNV_FOCUS_TAB));
    dw_step(&f, LNV_NS_PER_MS);
    LNV_CHECK(h.calls > 0u && h.cfg.enabled);
    LNV_CHECK_EQ_INT(h.cfg.kind, LNV_TEXT_INPUT_NUMBER);
    day_x = h.cfg.caret_dip.x;
    LNV_CHECK(day_x > 10.0f && h.cfg.caret_dip.w > 0.0f);
    dw_do(&f, ">");
    LNV_CHECK(h.cfg.caret_dip.x > day_x);
    dw_do(&f, "\t");
    LNV_CHECK(!h.cfg.enabled);
    {   /* it has no focus now, and asks for nothing when its value changes */
        const uint32_t calls = h.calls;
        LNV_CHECK_OK(lnv_node_set_string(f.ui, f.node, LNV_PROP_DATE_TIME, "2026-01-02"));
        dw_step(&f, LNV_NS_PER_MS);
        LNV_CHECK_EQ_INT(h.calls, calls);
        LNV_CHECK(!h.cfg.enabled);
    }
    dw_close(&f);
}

/* The box is wide enough for all parts. In one that is not, the current part is moved into it. */
static void test_picker_current_part_is_in_the_box(void)
{
    static const DwStyle *const styles[] = {&dw_english, &dw_german, &dw_hungarian, &dw_bulgarian};
    static const uint32_t shapes[] = {DW_D, DW_T, DW_B};
    static const float widths[] = {600.0f, 0.0f, 80.0f};   /* 0: its own */
    size_t s, p, w;
    int part;
    for (s = 0u; s < 4u; ++s) {
        for (p = 0u; p < 3u; ++p) {
            float wide_x[8];
            DwUi f;
            DwHost h;
            memset(&h, 0, sizeof(h));
            if (!dw_open_picker_ex(&f, styles[s], shapes[p], "2026-12-28T22:58", false, false)) return;
            f.ui->host.set_text_input_ex = dw_text_input;
            f.ui->host.user = &h;
            f.ui->has_host = true;
            for (w = 0u; w < 3u; ++w) {
                LnvNode none = {0u};
                float right;
                LNV_CHECK_OK(lnv_node_set_length(f.ui, f.node, LNV_PROP_WIDTH, widths[w] > 0.0f ? lnv_length_dp(widths[w]) : lnv_length_auto()));
                dw_step(&f, LNV_NS_PER_MS);
                right = lnv_node_window_bounds(f.ui, f.node).w - (shapes[p] == DW_T ? 22.0f : 28.0f);
                LNV_CHECK_OK(lnv_node_focus(f.ui, none, LNV_FOCUS_PROGRAM));
                LNV_CHECK_OK(lnv_node_focus(f.ui, f.node, LNV_FOCUS_TAB));
                for (part = 0; part < 6; ++part) {
                    LnvRect c = h.cfg.caret_dip;
                    c.x -= lnv_node_window_bounds(f.ui, f.node).x;
                    if (w == 0u) wide_x[part] = c.x;
                    if (w == 1u) LNV_CHECK_NEAR(c.x, wide_x[part], 0.01f);
                    if (c.x < 0.0f || c.w < 5.0f || c.x + c.w > right) {
                        lnv_test_failf(__FILE__, __LINE__, "style %u, parts %u, width %.0f, part %d: at %.1f + %.1f of %.1f", (unsigned)s, (unsigned)shapes[p],
                                       (double)widths[w], part, (double)c.x, (double)c.w, (double)right);
                    }
                    dw_key(&f, LNV_KEY_RIGHT, 0u);
                }
            }
            dw_close(&f);
        }
    }
}

/* A finger that uses the buttons and the calendar needs no keyboard on the screen, not even when the popup closes and the
 * box has the focus again. A mouse has a keyboard next to it, which must work then. */
static void test_picker_no_keyboard_for_buttons(void)
{
    uint32_t i;
    for (i = 0u; i < 2u; ++i) {
        const bool finger = i == 1u;
        DwUi f;
        DwHost h;
        LnvRect r;
        memset(&h, 0, sizeof(h));
        if (!dw_open_picker_ex(&f, &dw_german, DW_D, "2026-12-25", false, false)) return;
        f.ui->host.set_text_input_ex = dw_text_input;
        f.ui->host.user = &h;
        f.ui->has_host = true;
        f.pointer = finger ? LNV_POINTER_TOUCH : LNV_POINTER_MOUSE;
        r = lnv_node_window_bounds(f.ui, f.node);
        dw_click(&f, dw_button(&f));
        LNV_CHECK(dw_is_open(&f));
        LNV_CHECK(!h.cfg.enabled);
        dw_click(&f, dw_middle(&f, dw_in_popup(&f, LNV_WIDGET_CALENDAR), dw_day(2026, 12u, 3u)));
        LNV_CHECK(!dw_is_open(&f));
        DW_CHECK_BOX("2026-12-03", false, 1u, 1u);
        LNV_CHECK(f.ui->focused_node.id == f.node.id);
        LNV_CHECK(h.cfg.enabled == !finger);

        /* A press on a part asks for it, also if that part is the current one already. */
        h.cfg.enabled = false;
        dw_click(&f, lnv_vec2(r.x + 10.0f, r.y + 12.0f));
        LNV_CHECK(h.cfg.enabled);
        dw_click(&f, dw_button(&f));
        LNV_CHECK(dw_is_open(&f));
        dw_do(&f, "\033");
        LNV_CHECK(!dw_is_open(&f) && h.cfg.enabled == !finger);
        dw_do(&f, "^");   /* there is a real keyboard */
        LNV_CHECK(h.cfg.enabled);
        dw_close(&f);

        /* The two buttons of a time. */
        memset(&h, 0, sizeof(h));
        if (!dw_open_picker_ex(&f, &dw_german, DW_T, "14:30", false, false)) return;
        f.ui->host.set_text_input_ex = dw_text_input;
        f.ui->host.user = &h;
        f.ui->has_host = true;
        f.pointer = finger ? LNV_POINTER_TOUCH : LNV_POINTER_MOUSE;
        dw_click(&f, dw_middle(&f, f.node, 1u));
        DW_CHECK_BOX("15:30", false, 1u, 1u);
        LNV_CHECK(h.cfg.enabled == !finger);
        dw_click(&f, lnv_vec2(20.0f, 37.0f));
        LNV_CHECK(h.cfg.enabled);
        dw_click(&f, dw_middle(&f, f.node, 2u));   /* the keyboard is there already: it stays, and nothing moves */
        DW_CHECK_BOX("14:30", false, 2u, 2u);
        LNV_CHECK(h.cfg.enabled);
        dw_do(&f, "\t");
        LNV_CHECK(!h.cfg.enabled);
        LNV_CHECK_OK(lnv_node_focus(f.ui, f.node, LNV_FOCUS_TAB));
        LNV_CHECK(h.cfg.enabled);
        dw_close(&f);
    }
}

static uint32_t dw_sem_seen[32];

static void dw_count_events(LnvUi *ui, const LnvSemanticEvent *events, uint32_t count, void *user)
{
    uint32_t i;
    LNV_UNUSED(ui);
    for (i = 0u; i < count; ++i) {
        if (events[i].id.node.id == ((const DwUi *)user)->node.id && events[i].id.sub_id == 0u && (uint32_t)events[i].kind < 32u) ++dw_sem_seen[events[i].kind];
    }
}

static void test_picker_semantics(void)
{
    DwUi f;
    LnvSemanticInfo si = lnv_semantic_info_init();
    LnvSemanticId id;
    LnvValue v;
    LnvSemanticId ids[4];
    if (!dw_open_picker(&f, &dw_german, DW_D, "2026-12-25")) return;
    id = lnv_semantic_id_node(f.node);
    LNV_CHECK_OK(lnv_ui_set_semantic_observer(f.ui, dw_count_events, &f));
    LNV_CHECK_OK(lnv_ui_semantic_info(f.ui, id, &si));
    LNV_CHECK_EQ_INT(si.base.role, LNV_ROLE_TEXT_FIELD);
    LNV_CHECK_EQ_INT(si.base.actions & (LNV_SEM_ACTION_EXPAND | LNV_SEM_ACTION_COLLAPSE | LNV_SEM_ACTION_SET_VALUE | LNV_SEM_ACTION_FOCUS),
                     LNV_SEM_ACTION_EXPAND | LNV_SEM_ACTION_COLLAPSE | LNV_SEM_ACTION_SET_VALUE | LNV_SEM_ACTION_FOCUS);
    LNV_CHECK((si.base.states & LNV_SEM_STATE_EXPANDED) == 0u);
    LNV_CHECK_EQ_INT(lnv_ui_semantic_children_ex(f.ui, id, ids, 4u), 0);
    memset(dw_sem_seen, 0, sizeof(dw_sem_seen));
    dw_do(&f, ">");
    LNV_CHECK(dw_sem_seen[LNV_SEM_EVENT_TEXT_SEL_CHANGED] > 0u);
    memset(dw_sem_seen, 0, sizeof(dw_sem_seen));
    dw_do(&f, "^");
    LNV_CHECK(dw_sem_seen[LNV_SEM_EVENT_VALUE_CHANGED] > 0u);
    DW_CHECK_BOX("2026-01-25", false, 1u, 1u);

    memset(dw_sem_seen, 0, sizeof(dw_sem_seen));
    LNV_CHECK_OK(lnv_ui_semantic_action_ex(f.ui, id, LNV_SEM_ACTION_EXPAND, NULL));
    dw_step(&f, LNV_NS_PER_MS);
    LNV_CHECK(dw_sem_seen[LNV_SEM_EVENT_STATE_CHANGED] > 0u);
    memset(dw_sem_seen, 0, sizeof(dw_sem_seen));
    LNV_CHECK(dw_is_open(&f));
    LNV_CHECK_OK(lnv_ui_semantic_info(f.ui, id, &si));
    LNV_CHECK((si.base.states & LNV_SEM_STATE_EXPANDED) != 0u);
    LNV_CHECK_OK(lnv_ui_semantic_action_ex(f.ui, id, LNV_SEM_ACTION_COLLAPSE, NULL));
    dw_step(&f, LNV_NS_PER_MS);
    LNV_CHECK(!dw_is_open(&f));
    LNV_CHECK(dw_sem_seen[LNV_SEM_EVENT_STATE_CHANGED] > 0u);

    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_STRING;
    v.u.str.ptr = "2026-07-08";
    v.u.str.len = 10u;
    LNV_CHECK_OK(lnv_ui_semantic_action_ex(f.ui, id, LNV_SEM_ACTION_SET_VALUE, &v));
    DW_CHECK_BOX("2026-07-08", false, 2u, 2u);
    v.u.str.ptr = "08.07.2026";
    LNV_CHECK(lnv_ui_semantic_action_ex(f.ui, id, LNV_SEM_ACTION_SET_VALUE, &v) != LNV_OK);
    v.u.str.len = 0u;
    LNV_CHECK(lnv_ui_semantic_action_ex(f.ui, id, LNV_SEM_ACTION_SET_VALUE, &v) != LNV_OK);   /* allowEmpty is false */
    v.u.str.ptr = NULL;
    v.u.str.len = 1u;
    LNV_CHECK(lnv_ui_semantic_action_ex(f.ui, id, LNV_SEM_ACTION_SET_VALUE, &v) != LNV_OK);
    v.u.str.ptr = "2026-07-09";
    v.u.str.len = 10u;
    v.type = LNV_VALUE_FLOAT;
    LNV_CHECK(lnv_ui_semantic_action_ex(f.ui, id, LNV_SEM_ACTION_SET_VALUE, &v) != LNV_OK);
    v.type = LNV_VALUE_STRING;
    DW_CHECK_BOX("2026-07-08", false, 2u, 2u);

    /* While the popup is open the user has not finished, whoever makes the value. */
    LNV_CHECK_OK(lnv_ui_semantic_action_ex(f.ui, id, LNV_SEM_ACTION_EXPAND, NULL));
    v.u.str.ptr = "2026-07-09";
    v.u.str.len = 10u;
    LNV_CHECK_OK(lnv_ui_semantic_action_ex(f.ui, id, LNV_SEM_ACTION_SET_VALUE, &v));
    DW_CHECK_BOX("2026-07-09", true, 3u, 2u);
    LNV_CHECK_OK(lnv_ui_semantic_action_ex(f.ui, id, LNV_SEM_ACTION_COLLAPSE, NULL));
    dw_step(&f, LNV_NS_PER_MS);
    DW_CHECK_BOX("2026-07-09", false, 3u, 3u);

    /* A time has its two buttons. */
    LNV_CHECK_OK(lnv_node_set_enum(f.ui, f.node, LNV_PROP_PARTS, DW_T));
    LNV_CHECK_OK(lnv_node_set_string(f.ui, f.node, LNV_PROP_DATE_TIME, "14:30"));
    dw_step(&f, LNV_NS_PER_MS);
    LNV_CHECK_OK(lnv_ui_semantic_info(f.ui, id, &si));
    LNV_CHECK_EQ_INT(si.base.actions & (LNV_SEM_ACTION_EXPAND | LNV_SEM_ACTION_COLLAPSE), 0);
    memset(ids, 0, sizeof(ids));
    LNV_CHECK_EQ_INT(lnv_ui_semantic_children_ex(f.ui, id, ids, 4u), 2);
    LNV_CHECK(ids[0].node.id == f.node.id && ids[0].sub_id == 1u && ids[1].node.id == f.node.id && ids[1].sub_id == 2u);
    LNV_CHECK_EQ_INT(dw_info(&f, f.node, 1u).base.role, LNV_ROLE_BUTTON);
    DW_CHECK_STR(dw_info(&f, f.node, 1u).base.name, "Increment");
    DW_CHECK_STR(dw_info(&f, f.node, 2u).base.name, "Decrement");
    LNV_CHECK_OK(lnv_ui_semantic_action_ex(f.ui, lnv_semantic_id_virtual(f.node, 2u), LNV_SEM_ACTION_CLICK, NULL));
    DW_CHECK_BOX("13:30", false, 4u, 4u);
    LNV_CHECK_EQ_INT(lnv_ui_semantic_hit_test(f.ui, dw_middle(&f, f.node, 2u)).sub_id, 2);
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, f.node, LNV_PROP_ENABLED, false));
    dw_step(&f, LNV_NS_PER_MS);
    LNV_CHECK(lnv_ui_semantic_action_ex(f.ui, lnv_semantic_id_virtual(f.node, 2u), LNV_SEM_ACTION_CLICK, NULL) != LNV_OK);
    LNV_CHECK(lnv_ui_semantic_action_ex(f.ui, id, LNV_SEM_ACTION_SET_VALUE, &v) != LNV_OK);
    DW_CHECK_BOX("13:30", false, 4u, 4u);
    dw_close(&f);
}

/* The box is as wide as its longest value, so it does not change while the user types. */
static void test_picker_size(void)
{
    static const uint32_t parts[] = {DW_D, DW_T, DW_B};
    DwUi f;
    size_t i;
    if (!dw_open_picker_ex(&f, &dw_english, DW_D, "", false, false)) return;
    for (i = 0u; i < 3u; ++i) {
        LnvRect before, after;
        LNV_CHECK_OK(lnv_node_set_string(f.ui, f.node, LNV_PROP_DATE_TIME, ""));
        LNV_CHECK_OK(lnv_node_set_enum(f.ui, f.node, LNV_PROP_PARTS, parts[i]));
        dw_step(&f, LNV_NS_PER_MS);
        before = lnv_node_window_bounds(f.ui, f.node);
        LNV_CHECK_OK(lnv_node_set_string(f.ui, f.node, LNV_PROP_DATE_TIME, "2026-12-28T22:58:58"));
        dw_step(&f, LNV_NS_PER_MS);
        after = lnv_node_window_bounds(f.ui, f.node);
        LNV_CHECK_NEAR(before.w, after.w, 0.01f);
        LNV_CHECK_NEAR(before.h, 34.0f, 0.01f);
        LNV_CHECK(before.w >= 90.0f && before.w < 260.0f);
    }
    dw_set_style(&f, &dw_bulgarian);   /* another style, another size */
    {
        const float was = lnv_node_window_bounds(f.ui, f.node).w;
        dw_step(&f, LNV_NS_PER_MS);
        LNV_CHECK(lnv_node_window_bounds(f.ui, f.node).w != was);
        DW_CHECK_STR(dw_shown(&f, f.node), "28.12.2026 \xD0\xB3.  22:58 \xD1\x87.");
    }
    dw_close(&f);
}

static void test_picker_out_of_memory(void)
{
    DwUi f;
    LnvNode made = {0u};
    LnvNode none = {0u};
    int64_t n;
    uint32_t by_user;
    bool done = false;
    if (!dw_open_picker(&f, &dw_german, DW_B, "2026-12-25T14:30")) return;
    for (n = 0; n < 300 && !done; ++n) {
        LnvResult r;
        lnv_tracking_allocator_fail_after(&f.tr, n);
        r = lnv_node_create(f.ui, LNV_WIDGET_DATE_TIME_PICKER, &made);
        lnv_tracking_allocator_fail_after(&f.tr, -1);
        done = r == LNV_OK;
        LNV_CHECK(done || (r == LNV_ERR_OUT_OF_MEMORY && made.id == 0u));
    }
    LNV_CHECK(done && n > 1);
    lnv_node_destroy(f.ui, made);

    /* Opening, by the program and by the user: the property says what is so, and it works the next time. */
    LNV_CHECK_OK(lnv_node_create(f.ui, LNV_WIDGET_DATE_TIME_PICKER, &made));
    LNV_CHECK_OK(lnv_node_append(f.ui, lnv_ui_get_node_(f.ui, f.node)->parent, made));
    dw_step(&f, LNV_NS_PER_MS);
    for (by_user = 0u; by_user < 2u; ++by_user) {
        const LnvNode node = by_user != 0u ? made : f.node;
        for (n = 0, done = false; n < 2000 && !done; ++n) {
            LnvResult r;
            LnvValue v;
            lnv_tracking_allocator_fail_after(&f.tr, n);
            r = by_user != 0u ? lnv_ui_semantic_action_ex(f.ui, lnv_semantic_id_node(node), LNV_SEM_ACTION_EXPAND, NULL)
                              : lnv_node_set_bool(f.ui, node, LNV_PROP_OPEN, true);
            lnv_tracking_allocator_fail_after(&f.tr, -1);
            done = r == LNV_OK;
            LNV_CHECK(done || r == LNV_ERR_OUT_OF_MEMORY);
            LNV_CHECK_OK(lnv_node_get(f.ui, node, LNV_PROP_OPEN, &v));
            LNV_CHECK_EQ_INT(v.u.b, done);
            LNV_CHECK_EQ_INT(dw_is_open(&f), done);
        }
        LNV_CHECK(done && n > 1);
        dw_step(&f, LNV_NS_PER_MS);
        LNV_CHECK(dw_is_open(&f));
        dw_key(&f, LNV_KEY_ESCAPE, 0u);
        DW_CHECK_BOX("2026-12-25T14:30", false, 0u, 0u);
    }
    lnv_node_destroy(f.ui, made);
    LNV_CHECK_OK(lnv_node_focus(f.ui, f.node, LNV_FOCUS_TAB));

    /* A step that cannot be written has not been made. */
    for (n = 0, done = false; n < 300 && !done; ++n) {
        LnvValue v;
        memset(&v, 0, sizeof(v));
        v.type = LNV_VALUE_STRING;
        v.u.str.ptr = "2031-03-04T05:06";
        v.u.str.len = 16u;
        lnv_tracking_allocator_fail_after(&f.tr, n);
        (void)lnv_ui_semantic_action_ex(f.ui, lnv_semantic_id_node(f.node), LNV_SEM_ACTION_SET_VALUE, &v);
        lnv_tracking_allocator_fail_after(&f.tr, -1);
        done = strcmp(dw_text(&f, f.node, LNV_PROP_DATE_TIME), v.u.str.ptr) == 0;
        DW_CHECK_BOX(done ? "2031-03-04T05:06" : "2026-12-25T14:30", false, done ? 1u : 0u, done ? 1u : 0u);
        DW_CHECK_STR(dw_shown(&f, f.node), done ? "[04].03.2031  05:06" : "[25].12.2026  14:30");
    }
    LNV_CHECK(done && n > 1);
    LNV_CHECK_OK(lnv_node_focus(f.ui, none, LNV_FOCUS_PROGRAM));
    dw_close(&f);
}

/* A handler destroys the control, in every place where one can run. */
static void test_picker_destroyed_in_a_handler(void)
{
    static const struct { LnvUiEventType type; bool popup; const char *script; } cases[] = {
        {LNV_UI_EVENT_CHANGE, false, "^"}, {LNV_UI_EVENT_VALUE_COMMITTED, false, "^"},
        {LNV_UI_EVENT_CHANGE, false, "42"}, {LNV_UI_EVENT_CHANGE, false, "3."}, {LNV_UI_EVENT_CHANGE, false, "3>"},
        {LNV_UI_EVENT_CHANGE, false, "3\n"}, {LNV_UI_EVENT_VALUE_COMMITTED, false, "3\n"},
        {LNV_UI_EVENT_CHANGE, false, "3\t"}, {LNV_UI_EVENT_VALUE_COMMITTED, false, "3\t"}, {LNV_UI_EVENT_FOCUS_LOST, false, "3\t"},
        {LNV_UI_EVENT_CHANGE, true, "<\n"}, {LNV_UI_EVENT_VALUE_COMMITTED, true, "<\n\033"}, {LNV_UI_EVENT_CHANGE, true, "<\n\033"},
    };
    static const uint32_t parts[] = {DW_D, DW_B};
    size_t i, p;
    for (p = 0u; p < 2u; ++p) {
        for (i = 0u; i < sizeof(cases) / sizeof(cases[0]); ++i) {
            DwUi f;
            if (!dw_open_picker(&f, &dw_german, parts[p], "2026-12-25T14:30")) return;
            LNV_CHECK_OK(lnv_node_on(f.ui, f.node, cases[i].type, 0u, dw_destroy_it, &f.node, NULL));
            if (cases[i].popup) dw_key(&f, LNV_KEY_DOWN, LNV_MOD_ALT);
            if (lnv_ui_get_node_(f.ui, f.node) != NULL) dw_do(&f, cases[i].script);
            dw_step(&f, LNV_NS_PER_MS);
            if (cases[i].type == LNV_UI_EVENT_VALUE_COMMITTED && cases[i].popup && parts[p] == DW_B) LNV_CHECK(lnv_ui_get_node_(f.ui, f.node) != NULL);   /* Escape: no commit */
            else LNV_CHECK(lnv_ui_get_node_(f.ui, f.node) == NULL);
            LNV_CHECK(!dw_is_open(&f));
            dw_close(&f);
        }
    }
    /* While digits are typed in the time of the popup, and it closes. */
    {
        DwUi f;
        if (!dw_open_picker(&f, &dw_german, DW_B, "2026-12-25T14:30")) return;
        LNV_CHECK_OK(lnv_node_on(f.ui, f.node, LNV_UI_EVENT_CHANGE, 0u, dw_destroy_it, &f.node, NULL));
        dw_key(&f, LNV_KEY_DOWN, LNV_MOD_ALT);
        dw_key(&f, LNV_KEY_TAB, 0u);
        dw_do(&f, "1");
        dw_click(&f, lnv_vec2(580.0f, 480.0f));
        LNV_CHECK(lnv_ui_get_node_(f.ui, f.node) == NULL && !dw_is_open(&f));
        dw_close(&f);
    }
}

/* The buttons of the time from a screen reader: one step each, and none if the box is disabled. */
static void test_picker_semantic_buttons(void)
{
    DwUi f;
    if (!dw_open_picker(&f, &dw_german, DW_T, "14:30")) return;
    LNV_CHECK_OK(lnv_ui_semantic_action_ex(f.ui, lnv_semantic_id_virtual(f.node, 1u), LNV_SEM_ACTION_CLICK, NULL));
    DW_CHECK_STR(dw_text(&f, f.node, LNV_PROP_DATE_TIME), "15:30");
    LNV_CHECK_OK(lnv_ui_semantic_action_ex(f.ui, lnv_semantic_id_virtual(f.node, 2u), LNV_SEM_ACTION_CLICK, NULL));
    DW_CHECK_STR(dw_text(&f, f.node, LNV_PROP_DATE_TIME), "14:30");
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, f.node, LNV_PROP_ENABLED, false));
    dw_step(&f, LNV_NS_PER_MS);
    LNV_CHECK(lnv_ui_semantic_action_ex(f.ui, lnv_semantic_id_virtual(f.node, 1u), LNV_SEM_ACTION_CLICK, NULL) != LNV_OK);
    DW_CHECK_STR(dw_text(&f, f.node, LNV_PROP_DATE_TIME), "14:30");
    dw_close(&f);
}

/* A screen reader hears of a value when there is another one to read, not when the user goes from part to part. */
static void test_picker_is_heard(void)
{
    DwUi f;
    DwHeard h;
    if (!dw_open_picker(&f, &dw_german, DW_D, "2026-12-25")) return;
    dw_step(&f, LNV_NS_PER_MS);
    memset(&h, 0, sizeof(h));
    LNV_CHECK_OK(lnv_ui_set_semantic_observer(f.ui, dw_hear, &h));
    dw_do(&f, ">");
    LNV_CHECK_EQ_INT(h.kinds[LNV_SEM_EVENT_VALUE_CHANGED], 0);
    dw_do(&f, "^");
    LNV_CHECK_EQ_INT(h.kinds[LNV_SEM_EVENT_VALUE_CHANGED], 1);
    LNV_CHECK_OK(lnv_ui_set_date_style(f.ui, NULL));
    dw_step(&f, LNV_NS_PER_MS);
    LNV_CHECK_EQ_INT(h.kinds[LNV_SEM_EVENT_VALUE_CHANGED], 2);
    LNV_CHECK_EQ_INT(h.kinds[LNV_SEM_EVENT_NAME_CHANGED], 0);
    dw_close(&f);
}

/* A day alone as maxDateTime means its last second. */
static void test_picker_last_second(void)
{
    DwUi f;
    if (!dw_open_picker(&f, &dw_german, DW_B, "2026-12-25T23:59:58")) return;
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, f.node, LNV_PROP_SHOW_SECONDS, true));
    LNV_CHECK_OK(lnv_node_set_string(f.ui, f.node, LNV_PROP_DATE_TIME, "2026-12-25T23:59:58"));
    LNV_CHECK_OK(lnv_node_set_string(f.ui, f.node, LNV_PROP_MAX_DATE_TIME, "2026-12-25"));
    dw_do(&f, ">>>>>^");
    DW_CHECK_STR(dw_text(&f, f.node, LNV_PROP_DATE_TIME), "2026-12-25T23:59:59");
    dw_close(&f);
}

/* Another style while the calendar is shown; the first day of all as the limit; limits that exclude each other. */
static void test_calendar_names_and_limits(void)
{
    DwUi f;
    LnvDateStyle style = *lnv_date_style_default();
    if (!dw_open_calendar(&f, false)) return;
    DW_CHECK_STR(dw_info(&f, f.node, dw_day(2026, 12u, 25u)).base.name, "Friday, 25 December 2026, Today");
    style.months_in_date[11] = "Dezember";
    LNV_CHECK_OK(lnv_ui_set_date_style(f.ui, &style));
    dw_step(&f, LNV_NS_PER_MS);
    DW_CHECK_STR(dw_info(&f, f.node, dw_day(2026, 12u, 25u)).base.name, "Friday, 25 Dezember 2026, Today");

    LNV_CHECK_OK(lnv_node_set_string(f.ui, f.node, LNV_PROP_MIN_DATE, "2026-12-20"));
    LNV_CHECK_OK(lnv_node_set_string(f.ui, f.node, LNV_PROP_MAX_DATE, "2026-12-10"));
    dw_key(&f, LNV_KEY_RIGHT, 0u);
    DW_CHECK_STR(dw_cursor(&f, f.node), "2026-12-26");
    dw_key(&f, LNV_KEY_RETURN, 0u);
    LNV_CHECK_EQ_INT(f.changes, 0);

    LNV_CHECK_OK(lnv_node_set_string(f.ui, f.node, LNV_PROP_MIN_DATE, ""));
    LNV_CHECK_OK(lnv_node_set_string(f.ui, f.node, LNV_PROP_MAX_DATE, "0001-01-01"));
    dw_step(&f, LNV_NS_PER_MS);
    DW_CHECK_STR(dw_cursor(&f, f.node), "0001-01-01");
    dw_close(&f);
}

/* Drawing the same again allocates nothing, with the popup too. */
static void test_picker_cost(void)
{
    DwUi f;
    LnvAllocStats st;
    uint64_t made[2] = {0u, 1u};
    uint32_t i, round;
    if (!dw_open_picker_ex(&f, &dw_german, DW_B, "2026-12-25T14:30", false, true)) return;
    LNV_CHECK_OK(lnv_node_focus(f.ui, f.node, LNV_FOCUS_TAB));
    dw_key(&f, LNV_KEY_DOWN, LNV_MOD_ALT);
    for (round = 0u; round < 2u; ++round) {
        for (i = 0u; i < 60u; ++i) {
            dw_pointer(&f, LNV_EVENT_POINTER_MOVE, lnv_vec2(12.0f + 4.0f * (float)i, 22.0f + 6.0f * (float)i), LNV_BUTTON_NONE, 0.0f);
            dw_step(&f, 16 * LNV_NS_PER_MS);
            dw_draw(&f);
        }
        lnv_tracking_allocator_stats(&f.tr, &st);
        made[round] = st.total_count;
    }
    LNV_CHECK_EQ_U64(made[1], made[0]);
    dw_close(&f);
}

/* Unicode decimal digits (Arabic-Indic, Extended Arabic-Indic/Persian, Fullwidth, 4-byte) and case-folded AM/PM initials. */
static void test_picker_unicode_typing(void)
{
    static const DwStyle dw_vi_upper = {"dd/MM/yyyy", "h:mm tt", "h:mm:ss tt", "SA", "CH"};
    static const DwStyle dw_vi_lower = {"dd/MM/yyyy", "h:mm tt", "h:mm:ss tt", "sa", "ch"};
    static const DwStyle dw_empty_ap = {"dd/MM/yyyy", "h:mm tt", "h:mm:ss tt", "", ""};
    static const DwCase cases[] = {
        /* Arabic-Indic digits: "03" + "12" + "2027" */
        {&dw_german, DW_D, "2026-12-25",
         "\xD9\xA0\xD9\xA3\xD9\xA1\xD9\xA2\xD9\xA2\xD9\xA0\xD9\xA2\xD9\xA7",
         "03.12.[2027]", "2027-12-03", 2u, 0u},
        /* Extended Arabic-Indic (Persian) digits: "15" + "07" + "2030" */
        {&dw_german, DW_D, "2026-12-25",
         "\xDB\xB1\xDB\xB5\xDB\xB0\xDB\xB7\xDB\xB2\xDB\xB0\xDB\xB3\xDB\xB0",
         "15.07.[2030]", "2030-07-15", 3u, 0u},
        /* Fullwidth digits: "04" + "09" + "2028" */
        {&dw_german, DW_D, "2026-12-25",
         "\xEF\xBC\x90\xEF\xBC\x94\xEF\xBC\x90\xEF\xBC\x99\xEF\xBC\x92\xEF\xBC\x90\xEF\xBC\x92\xEF\xBC\x98",
         "04.09.[2028]", "2028-09-04", 3u, 0u},
        /* Non-BMP 4-byte Mathematical Bold digits: "05" (U+1D7CE + 0,5) */
        {&dw_german, DW_D, "2026-12-25",
         "\xF0\x9D\x9F\x8E\xF0\x9D\x9F\x93",
         "05.[12].2026", "2026-12-05", 1u, 0u},
        /* Adjacent non-digits (U+065F, U+066A, U+FF1A) must be ignored */
        {&dw_german, DW_D, "2026-12-25",
         "\xD9\x9F\xD9\xAA\xEF\xBC\x9A",
         "[25].12.2026", "2026-12-25", 0u, 0u},
        /* Vietnamese SA/CH: lowercase "s" and "c" match uppercase style */
        {&dw_vi_upper, DW_T, "14:30", "s", "[2]:30 SA", "02:30", 1u, 0u},
        {&dw_vi_upper, DW_T, "02:30", "c", "[2]:30 CH", "14:30", 1u, 0u},
        {&dw_vi_upper, DW_T, "14:30", "S", "[2]:30 SA", "02:30", 1u, 0u},
        {&dw_vi_upper, DW_T, "02:30", "C", "[2]:30 CH", "14:30", 1u, 0u},
        /* Lowercase style matched by uppercase "S" and "C" */
        {&dw_vi_lower, DW_T, "14:30", "S", "[2]:30 sa", "02:30", 1u, 0u},
        {&dw_vi_lower, DW_T, "02:30", "C", "[2]:30 ch", "14:30", 1u, 0u},
        /* Empty am/pm strings do not falsely match arbitrary letters, while a/p fallback still works */
        {&dw_empty_ap, DW_T, "14:30", "x", "[2]:30 ", "14:30", 0u, 0u},
        {&dw_empty_ap, DW_T, "14:30", "a", "[2]:30 ", "02:30", 1u, 0u},
    };
    dw_run_cases(cases, sizeof(cases) / sizeof(cases[0]));
}

/* The time box inside a DateTimePicker popup has a built-in accessible name ("Time") that follows string overrides (KI-2119). */
static void test_picker_popup_time_name(void)
{
    DwUi f;
    LnvNode time;
    LnvSemanticInfo si = lnv_semantic_info_init();
    if (!dw_open_picker(&f, &dw_german, DW_B, "2026-12-25T14:30")) return;
    /* Outer picker without accessibleName keeps an empty name. */
    LNV_CHECK_OK(lnv_ui_semantic_info(f.ui, lnv_semantic_id_node(f.node), &si));
    LNV_CHECK(si.base.name == NULL || si.base.name[0] == '\0');

    LNV_CHECK_OK(lnv_node_set_bool(f.ui, f.node, LNV_PROP_OPEN, true));
    dw_step(&f, LNV_NS_PER_MS);
    time = dw_in_popup(&f, LNV_WIDGET_DATE_TIME_PICKER);
    LNV_REQUIRE(time.id != 0u);
    si = lnv_semantic_info_init();
    LNV_CHECK_OK(lnv_ui_semantic_info(f.ui, lnv_semantic_id_node(time), &si));
    LNV_CHECK(si.base.name != NULL && strcmp(si.base.name, "Time") == 0);
    {
        const LnvUiStringEntry ov = {LNV_UI_STR_TIME, "Uhrzeit"};
        LNV_CHECK_OK(lnv_ui_set_string_overrides(f.ui, &ov, 1u));
        si = lnv_semantic_info_init();
        LNV_CHECK_OK(lnv_ui_semantic_info(f.ui, lnv_semantic_id_node(time), &si));
        LNV_CHECK(si.base.name != NULL && strcmp(si.base.name, "Uhrzeit") == 0);
        LNV_CHECK_OK(lnv_ui_set_string_overrides(f.ui, NULL, 0u));
        si = lnv_semantic_info_init();
        LNV_CHECK_OK(lnv_ui_semantic_info(f.ui, lnv_semantic_id_node(time), &si));
        LNV_CHECK(si.base.name != NULL && strcmp(si.base.name, "Time") == 0);
    }
    dw_close(&f);
}

/* Destroying DateTimePicker mid-edit or while owing a commit does not emit events or write bound models (KI-1200). */
static void test_picker_destroyed_while_typing(void)
{
    uint32_t i;
    for (i = 0u; i < 4u; ++i) {
        const bool via_parent = (i & 1u) != 0u;
        const bool stepped = (i & 2u) != 0u;
        DwUi f;
        LnvStore *store = NULL;
        LnvBindingDesc bd = lnv_binding_desc_default();
        LnvValue v;
        if (!dw_open_picker(&f, &dw_german, DW_D, "2026-12-25")) return;
        LNV_REQUIRE(lnv_store_create(f.ctx, NULL, &store) == LNV_OK);
        memset(&v, 0, sizeof(v));
        v.type = LNV_VALUE_STRING;
        v.u.str.ptr = "2026-12-25";
        v.u.str.len = 10u;
        LNV_CHECK_OK(lnv_store_set(store, "dt", &v));
        bd.model = lnv_store_model(store);
        bd.path = "dt";
        bd.mode = LNV_BINDING_TWO_WAY;
        LNV_CHECK_OK(lnv_node_bind(f.ui, f.node, LNV_PROP_DATE_TIME, &bd, NULL));
        dw_step(&f, LNV_NS_PER_MS);
        f.changes = f.commits = 0u;
        if (stepped) {
            dw_type(&f, "03"); /* completes the day segment -> changes=1, owes commit on blur */
            LNV_CHECK_EQ_INT(f.changes, 1u);
            LNV_CHECK_EQ_INT(f.commits, 0u);
            f.changes = f.commits = 0u;
        } else {
            dw_type(&f, "3");
            LNV_CHECK_EQ_INT(f.changes, 0u);
            LNV_CHECK_EQ_INT(f.commits, 0u);
        }
        lnv_node_destroy(f.ui, via_parent ? lnv_node_parent(f.ui, f.node) : f.node);
        LNV_CHECK_EQ_INT(f.changes, 0u);
        LNV_CHECK_EQ_INT(f.commits, 0u);
        memset(&v, 0, sizeof(v));
        LNV_CHECK_OK(lnv_store_get(store, "dt", &v));
        LNV_CHECK(v.type == LNV_VALUE_STRING && strcmp(v.u.str.ptr, stepped ? "2026-12-03" : "2026-12-25") == 0);
        dw_step(&f, LNV_NS_PER_MS);
        LNV_CHECK_EQ_INT(f.changes, 0u);
        LNV_CHECK_EQ_INT(f.commits, 0u);
        lnv_store_destroy(store);
        dw_close(&f);
    }
    /* Sanity: normal blur still commits typed digits. */
    {
        DwUi f;
        if (!dw_open_picker(&f, &dw_german, DW_D, "2026-12-25")) return;
        f.changes = f.commits = 0u;
        dw_type(&f, "3");
        LNV_CHECK_OK(lnv_node_focus(f.ui, (LnvNode){0u}, LNV_FOCUS_PROGRAM));
        LNV_CHECK_EQ_INT(f.changes, 1u);
        LNV_CHECK_EQ_INT(f.commits, 1u);
        LNV_CHECK(strcmp(dw_text(&f, f.node, LNV_PROP_DATE_TIME), "2026-12-03") == 0);
        dw_close(&f);
    }
}

/* KI-1298: two-digit year expansion across century boundary and "00". */
static void test_picker_two_digit_year(void)
{
    static const struct {
        const char *today;
        const char *init;
        const char *keys;
        const char *want;
        uint32_t changes;
        uint32_t commits;
    } cases[] = {
        /* Century wrap forward: 2090 + "05" -> 2105, "10" -> 2110, "11" -> 2011, "00" -> 2100. */
        {"2090-06-15", "2090-06-15", ">>05\n", "2105-06-15", 1u, 1u},
        {"2090-06-15", "2090-06-15", ">>10\n", "2110-06-15", 1u, 1u},
        {"2090-06-15", "2090-06-15", ">>11\n", "2011-06-15", 1u, 1u},
        {"2090-06-15", "2090-06-15", ">>00\n", "2100-06-15", 1u, 1u},
        /* Year 2000 via "00" in 2026. */
        {"2026-06-15", "2026-06-15", ">>00\n", "2000-06-15", 1u, 1u},
        /* Near LNV_DATE_MAX_YEAR (9999): cannot wrap past 9999. */
        {"9990-06-15", "9990-06-15", ">>05\n", "9905-06-15", 1u, 1u},
        /* Four zeros remain invalid. */
        {"2026-06-15", "2026-06-15", ">>0000\n", "2026-06-15", 0u, 0u},
        /* Year 0000 via "00" when today is 0050 is invalid (below LNV_DATE_MIN_YEAR). */
        {"0050-06-15", "0050-06-15", ">>00\n", "0050-06-15", 0u, 0u},
    };
    size_t i;
    for (i = 0u; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        DwUi f;
        if (!dw_open_picker(&f, &dw_german, DW_D, cases[i].init)) return;
        LNV_CHECK_OK(lnv_node_set_string(f.ui, f.node, LNV_PROP_TODAY, cases[i].today));
        dw_step(&f, LNV_NS_PER_MS);
        f.changes = f.commits = 0u;
        dw_do(&f, cases[i].keys);
        DW_CHECK_STR(dw_text(&f, f.node, LNV_PROP_DATE_TIME), cases[i].want);
        LNV_CHECK_EQ_INT(f.changes, cases[i].changes);
        LNV_CHECK_EQ_INT(f.commits, cases[i].commits);
        dw_close(&f);
    }
}

typedef struct DwExpSpy_ {
    uint32_t expanded_added;
    bool last_expanded;
} DwExpSpy_;

static void dw_watch_expanded_(LnvUi *ui, const LnvSemanticEvent *events, uint32_t count, void *user)
{
    DwExpSpy_ *s = (DwExpSpy_ *)user;
    uint32_t i;
    LNV_UNUSED(ui);
    for (i = 0u; i < count; ++i) {
        if (events[i].kind != LNV_SEM_EVENT_STATE_CHANGED) continue;
        if ((events[i].new_states & LNV_SEM_STATE_EXPANDED) != 0u) {
            s->expanded_added++;
            s->last_expanded = true;
        } else if ((events[i].old_states & LNV_SEM_STATE_EXPANDED) != 0u) {
            s->last_expanded = false;
        }
    }
}

/* KI-1299: model denying open=true must not notify EXPANDED or try to focus closed popup. */
static void test_picker_open_denied_by_model(void)
{
    DwUi f;
    DwAnswer a;
    DwExpSpy_ spy;
    LnvBindingDesc bd = lnv_binding_desc_default();
    memset(&a, 0, sizeof(a));
    memset(&spy, 0, sizeof(spy));
    a.model.vtbl = &dw_answer_vtbl;
    a.f = &f;
    (void)snprintf(a.at, sizeof(a.at), "2026-12-25");
    if (!dw_open_picker(&f, &dw_german, DW_D, "2026-12-25")) return;
    bd.model = &a.model;
    bd.mode = LNV_BINDING_TWO_WAY;
    bd.path = "open";
    LNV_CHECK_OK(lnv_node_bind(f.ui, f.node, LNV_PROP_OPEN, &bd, NULL));
    LNV_CHECK_OK(lnv_ui_set_semantic_observer(f.ui, dw_watch_expanded_, &spy));

    lnv_context_clear_error(f.ctx);
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, f.node, LNV_PROP_ENABLED, false));
    dw_step(&f, LNV_NS_PER_MS);
    memset(&spy, 0, sizeof(spy));
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, f.node, LNV_PROP_ENABLED, true));
    LNV_CHECK_OK(lnv_node_focus(f.ui, f.node, LNV_FOCUS_TAB));
    a.deny_open = true;
    dw_key(&f, LNV_KEY_DOWN, LNV_MOD_ALT);
    DW_CHECK_BOX("2026-12-25", false, 0u, 0u);
    LNV_CHECK_EQ_INT(f.ui->popups.count, 0u);
    LNV_CHECK_EQ_U64(f.ui->focused_node.id, f.node.id);
    LNV_CHECK_EQ_INT(spy.expanded_added, 0u);
    LNV_CHECK(!spy.last_expanded);
    LNV_CHECK_EQ_INT(lnv_context_last_error(f.ctx)[0], '\0');

    LNV_CHECK_OK(lnv_ui_set_semantic_observer(f.ui, NULL, NULL));
    dw_close(&f);
}

/* KI-1302: Calendar midnight timer wakes 1h before midnight when >1h remains so DST spring-forward rolls over on time. */
static void test_calendar_midnight_dst_spring(void)
{
    DwUi f;
    int64_t due = 0;
    if (!dw_open_calendar_ex(&f, false, true)) return;
    f.ui->date_now_for_test = dw_now;

    /* 1. DST spring-forward (23-hour) day: draw at 00:30 -> timer set for 22.5h (23:00 - 00:30),
     *    which after the +1h spring jump lands right at next-day 00:00. */
    dw_set_clock(2027, 3u, 14u, 0u, 30u);
    LNV_CHECK_OK(lnv_node_set_string(f.ui, f.node, LNV_PROP_TODAY, ""));
    dw_step(&f, LNV_NS_PER_MS);
    dw_draw(&f);
    LNV_CHECK(!lnv_ui_needs_frame(f.ui, &due));
    LNV_CHECK_EQ_INT(due - f.t, (22 * 3600 + 30 * 60) * LNV_NS_PER_SEC);
    /* Advance monotonic clock by 22h30m across the 23h spring-forward day -> local time is 2027-03-15 00:00. */
    f.t += (22 * 3600 + 30 * 60) * LNV_NS_PER_SEC - LNV_NS_PER_MS;
    dw_set_clock(2027, 3u, 15u, 0u, 0u);
    dw_step(&f, LNV_NS_PER_MS);
    dw_draw(&f);
    LNV_CHECK(strstr(dw_info(&f, f.node, dw_day(2027, 3u, 14u)).base.name, "Today") == NULL);
    LNV_CHECK(strstr(dw_info(&f, f.node, dw_day(2027, 3u, 15u)).base.name, "Today") != NULL);

    /* 2. Normal 24-hour day: at 00:00 timer waits 23h -> wakes at 23:00 -> re-arms for 1h -> rolls over at 00:00. */
    LNV_CHECK(!lnv_ui_needs_frame(f.ui, &due));
    LNV_CHECK_EQ_INT(due - f.t, 23 * 3600 * LNV_NS_PER_SEC);
    f.t = due - LNV_NS_PER_MS;
    dw_set_clock(2027, 3u, 15u, 23u, 0u);
    dw_step(&f, LNV_NS_PER_MS);
    dw_draw(&f);
    LNV_CHECK(strstr(dw_info(&f, f.node, dw_day(2027, 3u, 15u)).base.name, "Today") != NULL);
    LNV_CHECK(!lnv_ui_needs_frame(f.ui, &due));
    LNV_CHECK_EQ_INT(due - f.t, 3600 * LNV_NS_PER_SEC);
    f.t = due - LNV_NS_PER_MS;
    dw_set_clock(2027, 3u, 16u, 0u, 0u);
    dw_step(&f, LNV_NS_PER_MS);
    dw_draw(&f);
    LNV_CHECK(strstr(dw_info(&f, f.node, dw_day(2027, 3u, 15u)).base.name, "Today") == NULL);
    LNV_CHECK(strstr(dw_info(&f, f.node, dw_day(2027, 3u, 16u)).base.name, "Today") != NULL);

    dw_close(&f);
}

/* KI-1303: lnv_date_time_picker_set_value ignores unshown parts (seconds, date, time) before validation. */
static void test_picker_set_value_ignores_unshown(void)
{
    /* 1. parts=time, showSeconds=false: garbage date and garbage second ignored. */
    {
        DwUi f;
        LnvDateTime in = {{99999, 99u, 99u}, {10u, 30u, 99u}};
        LnvDateTime got;
        bool has = false;
        if (!dw_open_picker(&f, &dw_german, DW_T, "")) return;
        LNV_CHECK_OK(lnv_date_time_picker_set_value(f.ui, f.node, &in));
        DW_CHECK_STR(dw_text(&f, f.node, LNV_PROP_DATE_TIME), "10:30");
        LNV_CHECK_OK(lnv_date_time_picker_get_value(f.ui, f.node, &got, &has));
        LNV_CHECK(has && got.time.hour == 10u && got.time.minute == 30u && got.time.second == 0u);
        /* With showSeconds=true, invalid second=99 is still rejected. */
        LNV_CHECK_OK(lnv_node_set_bool(f.ui, f.node, LNV_PROP_SHOW_SECONDS, true));
        LNV_CHECK_EQ_INT(lnv_date_time_picker_set_value(f.ui, f.node, &in), LNV_ERR_INVALID_ARGUMENT);
        dw_close(&f);
    }

    /* 2. parts=dateTime, showSeconds=false: garbage second ignored, invalid date still rejected. */
    {
        DwUi f;
        LnvDateTime in = {{2026, 6u, 15u}, {14u, 45u, 99u}};
        LnvDateTime bad = {{2026, 2u, 30u}, {14u, 45u, 0u}};
        if (!dw_open_picker(&f, &dw_german, DW_B, "")) return;
        LNV_CHECK_OK(lnv_date_time_picker_set_value(f.ui, f.node, &in));
        DW_CHECK_STR(dw_text(&f, f.node, LNV_PROP_DATE_TIME), "2026-06-15T14:45");
        LNV_CHECK_EQ_INT(lnv_date_time_picker_set_value(f.ui, f.node, &bad), LNV_ERR_INVALID_ARGUMENT);
        dw_close(&f);
    }

    /* 3. parts=date: garbage time ignored. */
    {
        DwUi f;
        LnvDateTime in = {{2026, 12u, 25u}, {99u, 99u, 99u}};
        if (!dw_open_picker(&f, &dw_german, DW_D, "")) return;
        LNV_CHECK_OK(lnv_date_time_picker_set_value(f.ui, f.node, &in));
        DW_CHECK_STR(dw_text(&f, f.node, LNV_PROP_DATE_TIME), "2026-12-25");
        dw_close(&f);
    }
}

typedef struct DwClip_ {
    const char *text;
    LnvUi *destroy_ui;
    LnvNode destroy_node;
} DwClip_;

static LnvResult dw_clip_get_(void *user, LnvStrBuf *io_text)
{
    DwClip_ *c = (DwClip_ *)user;
    if (c->destroy_ui != NULL && c->destroy_node.id != 0u) {
        LnvNode n = c->destroy_node;
        c->destroy_node.id = 0u;
        lnv_node_destroy(c->destroy_ui, n);
    }
    if (c->text == NULL) return LNV_ERR_UNSUPPORTED;
    return lnv_strbuf_append(io_text, lnv_str_make(c->text, strlen(c->text)));
}

static void dw_paste(DwUi *f, DwClip_ *clip, const char *text)
{
    clip->text = text;
    dw_key(f, (LnvKey)'v', LNV_MOD_PRIMARY);
}

/* KI-2119 #2: Ctrl+V / Cmd+V pastes ISO or current-style date/time; unrecognized text is a no-op. */
static void test_picker_paste(void)
{
    /* 1. German style: ISO, current style (single and double space), invalid/wrong-part no-op, pending draft kept. */
    {
        DwUi f;
        DwClip_ clip;
        memset(&clip, 0, sizeof(clip));
        if (!dw_open_picker(&f, &dw_german, DW_D, "2026-12-25")) return;
        f.ui->has_host = true;
        f.ui->host.user = &clip;
        f.ui->host.get_clipboard_text = dw_clip_get_;

        dw_paste(&f, &clip, "  2027-03-15\n");
        DW_CHECK_STR(dw_text(&f, f.node, LNV_PROP_DATE_TIME), "2027-03-15");
        LNV_CHECK_EQ_INT(f.changes, 1);
        LNV_CHECK_EQ_INT(f.commits, 1);

        dw_paste(&f, &clip, "04.07.2028");
        DW_CHECK_STR(dw_text(&f, f.node, LNV_PROP_DATE_TIME), "2028-07-04");
        LNV_CHECK_EQ_INT(f.changes, 2);
        LNV_CHECK_EQ_INT(f.commits, 2);

        /* Start typing a partial digit, then paste invalid text: value and pending draft must stay untouched. */
        dw_do(&f, "1");
        DW_CHECK_STR(dw_shown(&f, f.node), "[1].07.2028");
        dw_paste(&f, &clip, "not a date");
        DW_CHECK_STR(dw_text(&f, f.node, LNV_PROP_DATE_TIME), "2028-07-04");
        DW_CHECK_STR(dw_shown(&f, f.node), "[1].07.2028");
        dw_paste(&f, &clip, "2028-02-30");
        DW_CHECK_STR(dw_text(&f, f.node, LNV_PROP_DATE_TIME), "2028-07-04");
        dw_paste(&f, &clip, "14:30");
        DW_CHECK_STR(dw_text(&f, f.node, LNV_PROP_DATE_TIME), "2028-07-04");
        dw_paste(&f, &clip, "3/5/2029");
        DW_CHECK_STR(dw_text(&f, f.node, LNV_PROP_DATE_TIME), "2028-07-04");
        LNV_CHECK_EQ_INT(f.changes, 2);
        LNV_CHECK_EQ_INT(f.commits, 2);

        /* Limits clamp pasted values. */
        LNV_CHECK_OK(lnv_node_set_string(f.ui, f.node, LNV_PROP_MAX_DATE_TIME, "2028-12-31"));
        dw_paste(&f, &clip, "2030-01-01");
        DW_CHECK_STR(dw_text(&f, f.node, LNV_PROP_DATE_TIME), "2028-12-31");
        dw_close(&f);
    }

    /* 2. English 12-hour style (M/d/yyyy, h:mm tt) and Korean prefix AM/PM (tt h:mm) and Bulgarian literals. */
    {
        DwUi f;
        DwClip_ clip;
        memset(&clip, 0, sizeof(clip));
        if (!dw_open_picker(&f, &dw_english, DW_B, "2026-01-05T09:00")) return;
        f.ui->has_host = true;
        f.ui->host.user = &clip;
        f.ui->host.get_clipboard_text = dw_clip_get_;

        dw_paste(&f, &clip, "3/5/2027 2:30 PM");
        DW_CHECK_STR(dw_text(&f, f.node, LNV_PROP_DATE_TIME), "2027-03-05T14:30");
        dw_paste(&f, &clip, "11/9/2027  12:05 am");
        DW_CHECK_STR(dw_text(&f, f.node, LNV_PROP_DATE_TIME), "2027-11-09T00:05");
        dw_paste(&f, &clip, "2027-08-20T18:45");
        DW_CHECK_STR(dw_text(&f, f.node, LNV_PROP_DATE_TIME), "2027-08-20T18:45");
        dw_paste(&f, &clip, "3/5/2027 13:00 PM"); /* invalid 12-hour value */
        DW_CHECK_STR(dw_text(&f, f.node, LNV_PROP_DATE_TIME), "2027-08-20T18:45");
        dw_close(&f);
    }

    {
        DwUi f;
        DwClip_ clip;
        memset(&clip, 0, sizeof(clip));
        if (!dw_open_picker(&f, &dw_korean, DW_B, "2026-01-05T09:00")) return;
        f.ui->has_host = true;
        f.ui->host.user = &clip;
        f.ui->host.get_clipboard_text = dw_clip_get_;

        dw_paste(&f, &clip, "2027. 3. 5. \xEC\x98\xA4\xED\x9B\x84 2:30");
        DW_CHECK_STR(dw_text(&f, f.node, LNV_PROP_DATE_TIME), "2027-03-05T14:30");
        dw_close(&f);
    }

    {
        DwUi f;
        DwClip_ clip;
        memset(&clip, 0, sizeof(clip));
        if (!dw_open_picker(&f, &dw_bulgarian, DW_B, "2026-01-05T09:00")) return;
        f.ui->has_host = true;
        f.ui->host.user = &clip;
        f.ui->host.get_clipboard_text = dw_clip_get_;

        dw_paste(&f, &clip, "5.03.2027 \xD0\xB3.  14:30 \xD1\x87.");
        DW_CHECK_STR(dw_text(&f, f.node, LNV_PROP_DATE_TIME), "2027-03-05T14:30");
        dw_close(&f);
    }

    /* 3. Time-only with seconds + node destroyed during host clipboard callback. */
    {
        DwUi f;
        DwClip_ clip;
        memset(&clip, 0, sizeof(clip));
        if (!dw_open_picker(&f, &dw_german, DW_T, "08:00")) return;
        LNV_CHECK_OK(lnv_node_set_bool(f.ui, f.node, LNV_PROP_SHOW_SECONDS, true));
        f.ui->has_host = true;
        f.ui->host.user = &clip;
        f.ui->host.get_clipboard_text = dw_clip_get_;

        dw_paste(&f, &clip, "14:35:09");
        DW_CHECK_STR(dw_text(&f, f.node, LNV_PROP_DATE_TIME), "14:35:09");
        dw_paste(&f, &clip, "2027-03-15"); /* date-only rejected by time picker */
        DW_CHECK_STR(dw_text(&f, f.node, LNV_PROP_DATE_TIME), "14:35:09");

        clip.destroy_ui = f.ui;
        clip.destroy_node = f.node;
        dw_paste(&f, &clip, "16:20:00");
        dw_close(&f);
    }
}

LNV_TEST_SUITE(ui_widgets_date) = {
    {"ui.widgets.date.style_checks", test_date_style_checks},
    {"ui.widgets.date.style_copy", test_date_style_copy},
    {"ui.widgets.date.calendar_keys", test_calendar_keys},
    {"ui.widgets.date.calendar_choose", test_calendar_choose},
    {"ui.widgets.date.calendar_values", test_calendar_values},
    {"ui.widgets.date.calendar_views", test_calendar_views},
    {"ui.widgets.date.calendar_wheel", test_calendar_wheel},
    {"ui.widgets.date.calendar_day_flags", test_calendar_day_flags},
    {"ui.widgets.date.calendar_day_flags_in_draw", test_calendar_day_flags_in_draw},
    {"ui.widgets.date.calendar_semantics", test_calendar_semantics},
    {"ui.widgets.date.calendar_is_heard", test_calendar_is_heard},
    {"ui.widgets.date.calendar_ends", test_calendar_ends},
    {"ui.widgets.date.calendar_out_of_memory", test_calendar_out_of_memory},
    {"ui.widgets.date.calendar_destroyed_in_a_handler", test_calendar_destroyed_in_a_handler},
    {"ui.widgets.date.calendar_midnight", test_calendar_midnight},
    {"ui.widgets.date.calendar_cost", test_calendar_cost},
    {"ui.widgets.date.picker_styles", test_picker_styles},
    {"ui.widgets.date.picker_typing", test_picker_typing},
    {"ui.widgets.date.picker_steps", test_picker_steps},
    {"ui.widgets.date.picker_limits", test_picker_limits},
    {"ui.widgets.date.picker_right_to_left", test_picker_right_to_left},
    {"ui.widgets.date.picker_values", test_picker_values},
    {"ui.widgets.date.picker_program_writes", test_picker_program_writes},
    {"ui.widgets.date.picker_popup_date", test_picker_popup_date},
    {"ui.widgets.date.picker_popup_date_time", test_picker_popup_date_time},
    {"ui.widgets.date.picker_open_property", test_picker_open_property},
    {"ui.widgets.date.picker_model_answers_at_once", test_picker_model_answers_at_once},
    {"ui.widgets.date.picker_open_kept_by_model", test_picker_open_kept_by_model},
    {"ui.widgets.date.picker_model_ends_the_editing", test_picker_model_ends_the_editing},
    {"ui.widgets.date.picker_failed_write", test_picker_failed_write},
    {"ui.widgets.date.picker_open_refused", test_picker_open_refused},
    {"ui.widgets.date.picker_opens_what_there_is", test_picker_opens_what_there_is},
    {"ui.widgets.date.picker_day_flags", test_picker_day_flags},
    {"ui.widgets.date.picker_stepper", test_picker_stepper},
    {"ui.widgets.date.picker_pointer", test_picker_pointer},
    {"ui.widgets.date.picker_pointer_while_typing", test_picker_pointer_while_typing},
    {"ui.widgets.date.picker_begins_with_now", test_picker_begins_with_now},
    {"ui.widgets.date.picker_current_part_is_in_the_box", test_picker_current_part_is_in_the_box},
    {"ui.widgets.date.picker_text_input", test_picker_text_input},
    {"ui.widgets.date.picker_no_keyboard_for_buttons", test_picker_no_keyboard_for_buttons},
    {"ui.widgets.date.picker_semantics", test_picker_semantics},
    {"ui.widgets.date.picker_size", test_picker_size},
    {"ui.widgets.date.picker_out_of_memory", test_picker_out_of_memory},
    {"ui.widgets.date.picker_destroyed_in_a_handler", test_picker_destroyed_in_a_handler},
    {"ui.widgets.date.picker_cost", test_picker_cost},
    {"ui.widgets.date.picker_semantic_buttons", test_picker_semantic_buttons},
    {"ui.widgets.date.picker_is_heard", test_picker_is_heard},
    {"ui.widgets.date.picker_last_second", test_picker_last_second},
    {"ui.widgets.date.calendar_names_and_limits", test_calendar_names_and_limits},
    {"ui.widgets.date.picker_unicode_typing", test_picker_unicode_typing},
    {"ui.widgets.date.picker_popup_time_name", test_picker_popup_time_name},
    {"ui.widgets.date.picker_destroyed_while_typing", test_picker_destroyed_while_typing},
    {"ui.widgets.date.picker_two_digit_year", test_picker_two_digit_year},
    {"ui.widgets.date.picker_open_denied_by_model", test_picker_open_denied_by_model},
    {"ui.widgets.date.calendar_midnight_dst_spring", test_calendar_midnight_dst_spring},
    {"ui.widgets.date.picker_set_value_ignores_unshown", test_picker_set_value_ignores_unshown},
    {"ui.widgets.date.picker_paste", test_picker_paste},
};
LNV_TEST_SUITE_COUNT(ui_widgets_date);
