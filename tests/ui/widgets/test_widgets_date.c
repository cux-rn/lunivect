/*
 * Lunivect UI tests - the style of dates, Calendar and DateTimePicker (RFC-0041).
 * SPDX-License-Identifier: MIT
 *
 * Nothing here looks at the language or the clock of the computer: `today` is given, the style is the default or one of these.
 */
#include "ui_date_style.h"
#include "ui_internal.h"
#include "lnv_test.h"

#include "lunivect/ui_pickers.h"

#include <stdio.h>
#include <string.h>

/* ==== The style (section 5) ================================================================== */

typedef struct DwUi {
    LnvTrackingAllocator tr;
    LnvContext *ctx;
    LnvUi *ui;
} DwUi;

static bool dw_open(DwUi *f)
{
    LnvContextDesc cd = lnv_context_desc_default();
    LnvUiDesc ud = lnv_ui_desc_default();
    memset(f, 0, sizeof(*f));
    lnv_tracking_allocator_init(&f->tr, lnv_default_allocator());
    cd.allocator = &f->tr.iface;
    cd.flags = LNV_CONTEXT_CHECK_THREAD;
    if (lnv_context_create(&cd, &f->ctx) != LNV_OK || lnv_ui_create(f->ctx, &ud, &f->ui) != LNV_OK) {
        lnv_test_fail(__FILE__, __LINE__, "no UI");
        return false;
    }
    return true;
}

static void dw_close(DwUi *f)
{
    LnvAllocStats st;
    lnv_ui_destroy(f->ui);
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

LNV_TEST_SUITE(ui_widgets_date) = {
    {"ui.widgets.date.style_checks", test_date_style_checks},
    {"ui.widgets.date.style_copy", test_date_style_copy},
};
LNV_TEST_SUITE_COUNT(ui_widgets_date);
