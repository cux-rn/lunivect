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
    ev.u.pointer.pointer_type = LNV_POINTER_MOUSE;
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
    if (!dw_open_calendar_ex(&f, false, true)) return;
    f.ui->date_now_for_test = dw_now;
    dw_clock_reads = 0u;
    dw_set_clock(2026, 12u, 31u, 23u, 58u);
    for (round = 0; round < 5; ++round) {
        bool wants;
        if (round == 1) LNV_CHECK_OK(lnv_node_set_string(f.ui, f.node, LNV_PROP_TODAY, ""));   /* the clock counts from here on */
        if (round == 4) LNV_CHECK_OK(lnv_node_set_enum(f.ui, f.node, LNV_PROP_VISIBILITY, LNV_PROP_VISIBILITY_HIDDEN));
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
        } else if (round == 2) {   /* the timer has come: another day, and the next midnight */
            DW_CHECK_STR(dw_cursor(&f, f.node), "2027-01-01");
            LNV_CHECK(strstr(dw_info(&f, f.node, dw_day(2027, 1u, 1u)).base.name, "Today") != NULL);
            LNV_CHECK_EQ_INT(due - f.t, 24 * 3600 * LNV_NS_PER_SEC);
            dw_set_clock(2027, 2u, 3u, 12u, 0u);                    /* the computer has slept for a month */
            LNV_CHECK_OK(lnv_calendar_days_changed(f.ui, f.node));
        } else if (round == 3) {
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

LNV_TEST_SUITE(ui_widgets_date) = {
    {"ui.widgets.date.style_checks", test_date_style_checks},
    {"ui.widgets.date.style_copy", test_date_style_copy},
    {"ui.widgets.date.calendar_keys", test_calendar_keys},
    {"ui.widgets.date.calendar_choose", test_calendar_choose},
    {"ui.widgets.date.calendar_values", test_calendar_values},
    {"ui.widgets.date.calendar_views", test_calendar_views},
    {"ui.widgets.date.calendar_wheel", test_calendar_wheel},
    {"ui.widgets.date.calendar_day_flags", test_calendar_day_flags},
    {"ui.widgets.date.calendar_semantics", test_calendar_semantics},
    {"ui.widgets.date.calendar_out_of_memory", test_calendar_out_of_memory},
    {"ui.widgets.date.calendar_destroyed_in_a_handler", test_calendar_destroyed_in_a_handler},
    {"ui.widgets.date.calendar_midnight", test_calendar_midnight},
    {"ui.widgets.date.calendar_cost", test_calendar_cost},
};
LNV_TEST_SUITE_COUNT(ui_widgets_date);
