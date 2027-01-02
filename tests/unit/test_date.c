/*
 * Lunivect Core - tests: dates and times of day (RFC-0041 section 3).
 * SPDX-License-Identifier: MIT
 *
 * The reference counts days one by one and knows nothing but the lengths of the months.
 */
#if !defined(_WIN32) && !defined(__APPLE__) && !defined(_GNU_SOURCE)
#  define _GNU_SOURCE 1 /* localtime_r */
#endif

#include "lnv_test.h"

#include "lunivect/core.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define DATE_COUNT 3652059   /* 0001-01-01 .. 9999-12-31 */

static LnvDate dt_date(int32_t year, uint32_t month, uint32_t day)
{
    LnvDate d;
    memset(&d, 0, sizeof(d));
    d.year = year;
    d.month = (uint8_t)month;
    d.day = (uint8_t)day;
    return d;
}

static LnvDateTime dt_full(int32_t year, uint32_t month, uint32_t day, uint32_t hour, uint32_t minute, uint32_t second)
{
    LnvDateTime v;
    memset(&v, 0, sizeof(v));
    v.date = dt_date(year, month, day);
    v.time.hour = (uint8_t)hour;
    v.time.minute = (uint8_t)minute;
    v.time.second = (uint8_t)second;
    return v;
}

static bool dt_same(LnvDate a, LnvDate b) { return a.year == b.year && a.month == b.month && a.day == b.day; }

static uint32_t ref_month_days(int32_t year, uint32_t month)
{
    static const uint8_t days[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    const bool leap = (year % 4 == 0 && year % 100 != 0) || year % 400 == 0;
    return month == 2u && leap ? 29u : days[month - 1u];
}

static void ref_next(LnvDate *d)
{
    if (d->day < ref_month_days(d->year, d->month)) {
        ++d->day;
        return;
    }
    d->day = 1u;
    if (++d->month > 12u) {
        d->month = 1u;
        ++d->year;
    }
}

/* Every day there is: its place in the calendar, the day of the week, the ISO week, and as text and back. */
static void test_date_every_day(void)
{
    const LnvDate first = dt_date(1, 1u, 1u), last = dt_date(9999, 12u, 31u);
    LnvDate d = first;
    uint32_t weekday = LNV_WEEKDAY_MONDAY, week = 0u;
    int32_t n, week_year = 0;
    for (n = 0; n < DATE_COUNT; ++n) {
        LnvDate got = dt_date(0, 0u, 0u);
        LnvDateTime value, back;
        LnvDateParts parts = 0u;
        char text[16];
        char want[24];
        size_t len = 0u;
        int32_t year = 0;
        if (weekday == LNV_WEEKDAY_MONDAY) {   /* the week with January 4 is the first one of its year */
            if (d.month == 12u && d.day >= 29u) { week = 1u; week_year = d.year + 1; }
            else if (d.month == 1u && d.day <= 4u) { week = 1u; week_year = d.year; }
            else ++week;
        }
        memset(&value, 0, sizeof(value));
        value.date = d;
        (void)snprintf(want, sizeof(want), "%04d-%02u-%02u", (int)d.year, (unsigned)d.month, (unsigned)d.day);
        if (!lnv_date_is_valid(d) || lnv_date_weekday(d) != weekday || lnv_date_days_between(first, d) != n ||
            lnv_date_days_between(last, d) != n - (DATE_COUNT - 1) || lnv_date_add_days(first, n, &got) != LNV_OK || !dt_same(got, d) ||
            lnv_date_add_days(d, -n, &got) != LNV_OK || !dt_same(got, first) || lnv_date_iso_week(d, &year) != week || year != week_year ||
            lnv_date_time_to_iso(value, LNV_DATE_PARTS_DATE, text, sizeof(text), &len) != LNV_OK || len != 10u || strcmp(text, want) != 0 ||
            lnv_date_time_parse(text, len, &back, &parts) != LNV_OK || parts != LNV_DATE_PARTS_DATE || lnv_date_time_compare(back, value) != 0) {
            lnv_test_failf(__FILE__, __LINE__, "day %d, %s: weekday %u, week %u of %d", (int)n, want, (unsigned)lnv_date_weekday(d),
                           (unsigned)lnv_date_iso_week(d, NULL), (int)year);
            return;
        }
        ref_next(&d);
        weekday = weekday == LNV_WEEKDAY_SATURDAY ? LNV_WEEKDAY_SUNDAY : weekday + 1u;
    }
    LNV_CHECK(d.year == 10000 && d.month == 1u && d.day == 1u);
    LNV_CHECK(!lnv_date_is_valid(d));
}

static void test_date_not_valid(void)
{
    static const int32_t years[] = {INT32_MIN, -1, 0, 1, 1899, 1900, 2000, 2026, 9999, 10000, INT32_MAX};
    size_t i;
    uint32_t month, day;
    for (i = 0u; i < sizeof(years) / sizeof(years[0]); ++i) {
        const bool year_ok = years[i] >= LNV_DATE_MIN_YEAR && years[i] <= LNV_DATE_MAX_YEAR;
        for (month = 0u; month <= 255u; ++month) {
            const uint32_t days = year_ok && month >= 1u && month <= 12u ? ref_month_days(years[i], month) : 0u;
            LNV_CHECK_EQ_INT(lnv_date_days_in_month(years[i], month), days);
            for (day = 0u; day <= 255u; ++day) {
                if (lnv_date_is_valid(dt_date(years[i], month, day)) != (day >= 1u && day <= days)) {
                    lnv_test_failf(__FILE__, __LINE__, "%d-%u-%u", (int)years[i], (unsigned)month, (unsigned)day);
                    return;
                }
            }
        }
        LNV_CHECK_EQ_INT(lnv_date_days_in_month(years[i], UINT32_MAX), 0);
        LNV_CHECK_EQ_INT(lnv_date_days_in_month(years[i], 256u + 1u), 0);
    }
    for (i = 0u; i < 256u; ++i) {
        LnvTime t;
        t.hour = (uint8_t)i; t.minute = 0u; t.second = 0u;
        LNV_CHECK_EQ_INT(lnv_time_is_valid(t), i < 24u);
        t.hour = 23u; t.minute = (uint8_t)i;
        LNV_CHECK_EQ_INT(lnv_time_is_valid(t), i < 60u);
        t.minute = 59u; t.second = (uint8_t)i;
        LNV_CHECK_EQ_INT(lnv_time_is_valid(t), i < 60u);
    }
    {
        const LnvDate bad = dt_date(2026, 2u, 29u), good = dt_date(2026, 2u, 28u);
        LnvDate out = dt_date(7, 7u, 7u);
        int32_t year = 7;
        LNV_CHECK_EQ_INT(lnv_date_weekday(bad), LNV_WEEKDAY_SUNDAY);
        LNV_CHECK_EQ_INT(lnv_date_iso_week(bad, &year), 0);
        LNV_CHECK_EQ_INT(year, 7);
        LNV_CHECK_EQ_INT(lnv_date_days_between(bad, good), 0);
        LNV_CHECK_EQ_INT(lnv_date_days_between(good, bad), 0);
        LNV_CHECK_EQ_INT(lnv_date_add_days(bad, 0, &out), LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK_EQ_INT(lnv_date_add_months(bad, 0, &out), LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK_EQ_INT(lnv_date_add_days(good, 1, NULL), LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK_EQ_INT(lnv_date_add_months(good, 1, NULL), LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK(dt_same(out, dt_date(7, 7u, 7u)));
    }
}

static void test_date_add(void)
{
    static const int32_t starts[] = {1, 1895, 1899, 1999, 9994};
    size_t i;
    LnvDate out = dt_date(7, 7u, 7u);
    /* Months: the reference walks from one month to the next. */
    for (i = 0u; i < sizeof(starts) / sizeof(starts[0]); ++i) {
        LnvDate d = dt_date(starts[i], 1u, 1u);
        int n;
        for (n = 0; n < 5 * 366; ++n, ref_next(&d)) {
            LnvDate step = d;
            int months, back;
            for (months = 0; months <= 60; ++months) {
                LnvDate want = step, got = dt_date(0, 0u, 0u);
                const LnvResult r = lnv_date_add_months(d, months, &got);
                if (step.year > 9999) {
                    if (r != LNV_ERR_LIMIT_EXCEEDED) { lnv_test_failf(__FILE__, __LINE__, "%d months: %d", months, (int)r); return; }
                } else {
                    if (want.day > ref_month_days(want.year, want.month)) want.day = (uint8_t)ref_month_days(want.year, want.month);
                    if (r != LNV_OK || !dt_same(got, want)) {
                        lnv_test_failf(__FILE__, __LINE__, "%d-%d-%d and %d months: %d-%d-%d", (int)d.year, d.month, d.day, months,
                                       (int)got.year, got.month, got.day);
                        return;
                    }
                }
                if (++step.month > 12u) { step.month = 1u; ++step.year; }
            }
            step = d;
            for (back = 0; back <= 60; ++back) {
                LnvDate want = step, got = dt_date(0, 0u, 0u);
                const LnvResult r = lnv_date_add_months(d, -back, &got);
                if (step.year < 1) {
                    if (r != LNV_ERR_LIMIT_EXCEEDED) { lnv_test_failf(__FILE__, __LINE__, "%d months: %d", -back, (int)r); return; }
                } else {
                    if (want.day > ref_month_days(want.year, want.month)) want.day = (uint8_t)ref_month_days(want.year, want.month);
                    if (r != LNV_OK || !dt_same(got, want)) {
                        lnv_test_failf(__FILE__, __LINE__, "%d-%d-%d and %d months: %d-%d-%d", (int)d.year, d.month, d.day, -back,
                                       (int)got.year, got.month, got.day);
                        return;
                    }
                }
                if (--step.month < 1u) { step.month = 12u; --step.year; }
            }
        }
    }
    LNV_CHECK_OK(lnv_date_add_months(dt_date(1, 1u, 31u), 9998 * 12 + 11, &out));
    LNV_CHECK(dt_same(out, dt_date(9999, 12u, 31u)));
    LNV_CHECK_OK(lnv_date_add_months(dt_date(9999, 12u, 31u), -(9998 * 12 + 11), &out));
    LNV_CHECK(dt_same(out, dt_date(1, 1u, 31u)));
    LNV_CHECK_OK(lnv_date_add_months(dt_date(2000, 2u, 29u), -1200, &out));
    LNV_CHECK(dt_same(out, dt_date(1900, 2u, 28u)));

    /* The ends of the calendar and of int32_t; the output stays as it was. */
    out = dt_date(7, 7u, 7u);
    LNV_CHECK_EQ_INT(lnv_date_add_days(dt_date(9999, 12u, 31u), 1, &out), LNV_ERR_LIMIT_EXCEEDED);
    LNV_CHECK_EQ_INT(lnv_date_add_days(dt_date(1, 1u, 1u), -1, &out), LNV_ERR_LIMIT_EXCEEDED);
    LNV_CHECK_EQ_INT(lnv_date_add_days(dt_date(1, 1u, 1u), DATE_COUNT, &out), LNV_ERR_LIMIT_EXCEEDED);
    LNV_CHECK_EQ_INT(lnv_date_add_days(dt_date(9999, 12u, 31u), INT32_MAX, &out), LNV_ERR_LIMIT_EXCEEDED);
    LNV_CHECK_EQ_INT(lnv_date_add_days(dt_date(1, 1u, 1u), INT32_MIN, &out), LNV_ERR_LIMIT_EXCEEDED);
    LNV_CHECK_EQ_INT(lnv_date_add_months(dt_date(9999, 12u, 1u), 1, &out), LNV_ERR_LIMIT_EXCEEDED);
    LNV_CHECK_EQ_INT(lnv_date_add_months(dt_date(1, 1u, 31u), -1, &out), LNV_ERR_LIMIT_EXCEEDED);
    LNV_CHECK_EQ_INT(lnv_date_add_months(dt_date(9999, 12u, 31u), INT32_MAX, &out), LNV_ERR_LIMIT_EXCEEDED);
    LNV_CHECK_EQ_INT(lnv_date_add_months(dt_date(1, 1u, 1u), INT32_MIN, &out), LNV_ERR_LIMIT_EXCEEDED);
    LNV_CHECK(dt_same(out, dt_date(7, 7u, 7u)));
}

static void test_date_iso_week(void)
{
    /* From the calendars of these years. */
    static const struct { int32_t year; uint8_t month, day; uint32_t week; int32_t week_year; } cases[] = {
        {2004, 12, 31, 53u, 2004}, {2005, 1, 1, 53u, 2004}, {2005, 1, 2, 53u, 2004}, {2005, 1, 3, 1u, 2005}, {2007, 1, 1, 1u, 2007},
        {2007, 12, 30, 52u, 2007}, {2007, 12, 31, 1u, 2008}, {2008, 12, 28, 52u, 2008}, {2008, 12, 29, 1u, 2009}, {2010, 1, 3, 53u, 2009},
        {2020, 12, 31, 53u, 2020}, {2021, 1, 4, 1u, 2021}, {2026, 12, 25, 52u, 2026}, {2027, 1, 1, 53u, 2026},
    };
    size_t i;
    for (i = 0u; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        int32_t year = 0;
        const LnvDate d = dt_date(cases[i].year, cases[i].month, cases[i].day);
        LNV_CHECK_EQ_INT(lnv_date_iso_week(d, &year), cases[i].week);
        LNV_CHECK_EQ_INT(year, cases[i].week_year);
        LNV_CHECK_EQ_INT(lnv_date_iso_week(d, NULL), cases[i].week);
    }
    LNV_CHECK_EQ_INT(lnv_date_weekday(dt_date(2026, 12u, 25u)), LNV_WEEKDAY_FRIDAY);
    LNV_CHECK_EQ_INT(lnv_date_weekday(dt_date(2000, 1u, 1u)), LNV_WEEKDAY_SATURDAY);
    LNV_CHECK_EQ_INT(lnv_date_weekday(dt_date(1970, 1u, 1u)), LNV_WEEKDAY_THURSDAY);
}

static void test_date_compare(void)
{
    /* In order; each field decides once, and an earlier field wins over all later ones. */
    const LnvDateTime list[] = {
        dt_full(0, 0u, 0u, 0u, 0u, 0u), dt_full(0, 0u, 0u, 0u, 0u, 59u), dt_full(0, 0u, 0u, 0u, 1u, 0u), dt_full(0, 0u, 0u, 23u, 0u, 0u),
        dt_full(1, 1u, 1u, 0u, 0u, 0u), dt_full(2025, 12u, 31u, 23u, 59u, 59u), dt_full(2026, 1u, 31u, 23u, 59u, 59u),
        dt_full(2026, 2u, 1u, 23u, 59u, 59u), dt_full(2026, 2u, 2u, 1u, 59u, 59u), dt_full(2026, 2u, 2u, 2u, 1u, 59u),
        dt_full(2026, 2u, 2u, 2u, 2u, 1u), dt_full(2026, 2u, 2u, 2u, 2u, 2u), dt_full(9999, 12u, 31u, 23u, 59u, 59u),
    };
    const size_t n = sizeof(list) / sizeof(list[0]);
    size_t i, k;
    for (i = 0u; i < n; ++i) {
        for (k = 0u; k < n; ++k) {
            const int c = lnv_date_time_compare(list[i], list[k]);
            if ((c > 0) - (c < 0) != (i > k) - (i < k)) lnv_test_failf(__FILE__, __LINE__, "%d and %d: %d", (int)i, (int)k, c);
        }
    }
    {   /* the padding is not looked at */
        LnvDateTime a, b;
        memset(&a, 0x00, sizeof(a));
        memset(&b, 0xFF, sizeof(b));
        a.date.year = b.date.year = 2026;
        a.date.month = b.date.month = 12u;
        a.date.day = b.date.day = 25u;
        a.time.hour = b.time.hour = 14u;
        a.time.minute = b.time.minute = 30u;
        a.time.second = b.time.second = 5u;
        LNV_CHECK_EQ_INT(lnv_date_time_compare(a, b), 0);
    }
}

static void test_date_iso_text(void)
{
    static const struct { const char *text; LnvDateParts parts; int32_t year; uint8_t month, day, hour, minute, second; } good[] = {
        {"2026-12-25", LNV_DATE_PARTS_DATE, 2026, 12, 25, 0, 0, 0},
        {"0001-01-01", LNV_DATE_PARTS_DATE, 1, 1, 1, 0, 0, 0},
        {"2024-02-29", LNV_DATE_PARTS_DATE, 2024, 2, 29, 0, 0, 0},
        {"14:30", LNV_DATE_PARTS_TIME, 0, 0, 0, 14, 30, 0},
        {"00:00", LNV_DATE_PARTS_TIME, 0, 0, 0, 0, 0, 0},
        {"23:59:59", LNV_DATE_PARTS_TIME | LNV_DATE_PARTS_SECONDS, 0, 0, 0, 23, 59, 59},
        {"2026-12-25T14:30", LNV_DATE_PARTS_DATE | LNV_DATE_PARTS_TIME, 2026, 12, 25, 14, 30, 0},
        {"9999-12-31T23:59:59", LNV_DATE_PARTS_DATE | LNV_DATE_PARTS_TIME | LNV_DATE_PARTS_SECONDS, 9999, 12, 31, 23, 59, 59},
    };
    static const char *const bad[] = {
        "", " ", "2026", "2026-12", "2026-12-", "2026-12-2", "2026-12-255", "2026-1-25", "2026-12-5", "26-12-25", "02026-12-25",
        "+2026-12-25", "-2026-12-25", "2026/12/25", "2026.12.25", "20261225", " 2026-12-25", "2026-12-25 ", "2026-12-25\n",
        "2026-00-01", "2026-13-01", "2026-01-00", "2026-01-32", "2026-02-29", "1900-02-29", "0000-01-01", "2026-12-25T", "2026-12-25T14",
        "2026-12-25T14:3", "2026-12-25 14:30", "2026-12-25t14:30", "2026-12-25T14:30:", "2026-12-25T14:30:5", "2026-12-25T14:30:05Z",
        "2026-12-25T14:30Z", "2026-12-25T14:30+09:00", "2026-12-25T14:30:05.5", "2026-12-25T14:30:05,5", "2026-12-25T24:00",
        "2026-12-25T14:60", "2026-12-25T14:30:60", "24:00", "14:60", "14:30:60", "1:30", "14:3", "14-30", "T14:30", "14:30:", "14:30:5",
        "1430", "aaaa-bb-cc", "2o26-12-25", "2026-12-2/", "2026-12-2:", "14:3/", "/4:30", ":4:30", "2026-12-25-01", "2026-12-25T14:30:05T",
    };
    size_t i, k;
    for (i = 0u; i < sizeof(good) / sizeof(good[0]); ++i) {
        const size_t len = strlen(good[i].text);
        LnvDateTime v;
        LnvDateParts parts = 0u;
        char buf[24], exact[24];
        size_t out_len = 0u;
        memset(&v, 0xFF, sizeof(v));
        LNV_CHECK_OK(lnv_date_time_parse(good[i].text, len, &v, &parts));
        LNV_CHECK_EQ_INT(parts, good[i].parts);
        LNV_CHECK(dt_same(v.date, dt_date(good[i].year, good[i].month, good[i].day)));
        LNV_CHECK(v.time.hour == good[i].hour && v.time.minute == good[i].minute && v.time.second == good[i].second);
        LNV_CHECK_OK(lnv_date_time_parse(good[i].text, len, &v, NULL));
        LNV_CHECK_OK(lnv_date_time_to_iso(v, parts, buf, sizeof(buf), &out_len));
        LNV_CHECK(out_len == len && strcmp(buf, good[i].text) == 0);
        /* The buffer: just enough, one byte too small, none. */
        memset(buf, 'x', sizeof(buf));
        LNV_CHECK_OK(lnv_date_time_to_iso(v, parts, buf, len + 1u, NULL));
        LNV_CHECK(strcmp(buf, good[i].text) == 0 && buf[len + 1u] == 'x');
        memset(buf, 'x', sizeof(buf));
        out_len = 0u;
        LNV_CHECK_EQ_INT(lnv_date_time_to_iso(v, parts, buf, len, &out_len), LNV_ERR_LIMIT_EXCEEDED);
        LNV_CHECK(out_len == len && buf[0] == '\0' && buf[len] == 'x');
        out_len = 0u;
        LNV_CHECK_EQ_INT(lnv_date_time_to_iso(v, parts, NULL, 0u, &out_len), LNV_ERR_LIMIT_EXCEEDED);
        LNV_CHECK_EQ_INT(out_len, len);
        /* The text need not end, and what comes behind it is not read. */
        memcpy(exact, good[i].text, len);
        exact[len] = '7';
        LNV_CHECK_OK(lnv_date_time_parse(exact, len, &v, NULL));
        LNV_CHECK_EQ_INT(lnv_date_time_parse(exact, len + 1u, &v, NULL), LNV_ERR_INVALID_DATA);
        exact[len] = '\0';
        LNV_CHECK_EQ_INT(lnv_date_time_parse(exact, len + 1u, &v, NULL), LNV_ERR_INVALID_DATA);
    }
    for (i = 0u; i < sizeof(bad) / sizeof(bad[0]); ++i) {
        LnvDateTime v = dt_full(7, 7u, 7u, 7u, 7u, 7u);
        LnvDateParts parts = 77u;
        const LnvResult r = lnv_date_time_parse(bad[i], strlen(bad[i]), &v, &parts);
        if (r != LNV_ERR_INVALID_DATA || parts != 77u || lnv_date_time_compare(v, dt_full(7, 7u, 7u, 7u, 7u, 7u)) != 0) {
            lnv_test_failf(__FILE__, __LINE__, "\"%s\": %d", bad[i], (int)r);
        }
    }
    {   /* one byte changed: only another digit can still be right */
        const char *text = "2026-12-25T14:30:05";
        char buf[24];
        for (i = 0u; text[i] != '\0'; ++i) {
            for (k = 0u; k < 256u; ++k) {
                LnvDateTime v;
                char again[24];
                memcpy(buf, text, strlen(text) + 1u);
                buf[i] = (char)k;
                if (lnv_date_time_parse(buf, strlen(text), &v, NULL) != LNV_OK) continue;
                LNV_CHECK_OK(lnv_date_time_to_iso(v, 7u, again, sizeof(again), NULL));
                LNV_CHECK(memcmp(buf, again, strlen(text)) == 0);
            }
        }
    }
    {
        LnvDateTime v = dt_full(2026, 12u, 25u, 14u, 30u, 5u);
        LnvDateTime bad_date = v, bad_time = v;
        char buf[24] = "keep";
        size_t len = 77u;
        bad_date.date.day = 32u;
        bad_time.time.second = 60u;
        LNV_CHECK_EQ_INT(lnv_date_time_parse(NULL, 0u, &v, NULL), LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK_EQ_INT(lnv_date_time_parse("14:30", 5u, NULL, NULL), LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK_EQ_INT(lnv_date_time_to_iso(v, 0u, buf, sizeof(buf), &len), LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK_EQ_INT(lnv_date_time_to_iso(v, LNV_DATE_PARTS_SECONDS, buf, sizeof(buf), &len), LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK_EQ_INT(lnv_date_time_to_iso(v, LNV_DATE_PARTS_DATE | LNV_DATE_PARTS_SECONDS, buf, sizeof(buf), &len), LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK_EQ_INT(lnv_date_time_to_iso(v, 8u | LNV_DATE_PARTS_DATE, buf, sizeof(buf), &len), LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK_EQ_INT(lnv_date_time_to_iso(bad_date, LNV_DATE_PARTS_DATE, buf, sizeof(buf), &len), LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK_EQ_INT(lnv_date_time_to_iso(bad_time, LNV_DATE_PARTS_TIME, buf, sizeof(buf), &len), LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK_EQ_INT(lnv_date_time_to_iso(v, LNV_DATE_PARTS_DATE, NULL, 0u, NULL), LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK_EQ_INT(lnv_date_time_to_iso(v, LNV_DATE_PARTS_DATE, NULL, 24u, &len), LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK_EQ_INT(len, 77);
        LNV_CHECK(strcmp(buf, "keep") == 0);
        /* A part that is not asked for may be anything. */
        LNV_CHECK_OK(lnv_date_time_to_iso(bad_date, LNV_DATE_PARTS_TIME, buf, sizeof(buf), NULL));
        LNV_CHECK(strcmp(buf, "14:30") == 0);
        LNV_CHECK_OK(lnv_date_time_to_iso(bad_time, LNV_DATE_PARTS_DATE, buf, sizeof(buf), NULL));
        LNV_CHECK(strcmp(buf, "2026-12-25") == 0);
    }
}

/* In buffers of exactly the size that is given, so that the sanitizer sees a byte too many. */
static void test_date_exact_buffers(void)
{
    static const char iso[] = "2026-12-25T14:30:05";
    static const char pattern[] = "dddd, d. MMMM yyyy HH:mm:ss 'o''clock'";
    const LnvDateTime v = dt_full(2026, 12u, 25u, 14u, 30u, 5u);
    char whole[64];
    size_t len = 0u, cap;
    for (cap = 1u; cap < sizeof(iso); ++cap) {
        char *text = (char *)malloc(cap);
        LnvDateTime got;
        if (text == NULL) { LNV_CHECK(text != NULL); return; }
        memcpy(text, iso, cap);
        LNV_CHECK_EQ_INT(lnv_date_time_parse(text, cap, &got, NULL), cap == 10u || cap == 16u || cap == 19u ? LNV_OK : LNV_ERR_INVALID_DATA);
        free(text);
    }
    LNV_CHECK_OK(lnv_date_time_format(v, pattern, NULL, whole, sizeof(whole), &len));
    for (cap = 1u; cap <= len + 1u; ++cap) {
        char *buf = (char *)malloc(cap);
        size_t out_len = 0u;
        if (buf == NULL) { LNV_CHECK(buf != NULL); return; }
        LNV_CHECK_EQ_INT(lnv_date_time_format(v, pattern, NULL, buf, cap, &out_len), cap > len ? LNV_OK : LNV_ERR_LIMIT_EXCEEDED);
        LNV_CHECK_EQ_INT(out_len, len);
        LNV_CHECK(strcmp(buf, cap > len ? whole : "") == 0);
        free(buf);
    }
}

static bool dt_local(const time_t *t, struct tm *out)
{
#if defined(_WIN32)
    return localtime_s(out, t) == 0;
#else
    return localtime_r(t, out) != NULL;
#endif
}

/* The clock of the C library, read before and after. */
static void test_date_now(void)
{
    int tries;
    LNV_CHECK_EQ_INT(lnv_date_time_now(NULL), LNV_ERR_INVALID_ARGUMENT);
    for (tries = 0; tries < 3; ++tries) {   /* the clock may be set, or summer time begin, just now */
        LnvDateTime bounds[2], now;
        int i;
        memset(&now, 0, sizeof(now));
        for (i = 0; i < 2; ++i) {
            const time_t t = time(NULL);
            struct tm tm;
            LNV_REQUIRE(dt_local(&t, &tm));
            bounds[i] = dt_full(tm.tm_year + 1900, (uint32_t)tm.tm_mon + 1u, (uint32_t)tm.tm_mday, (uint32_t)tm.tm_hour,
                                (uint32_t)tm.tm_min, tm.tm_sec > 59 ? 59u : (uint32_t)tm.tm_sec);
            if (i == 0) LNV_REQUIRE(lnv_date_time_now(&now) == LNV_OK);
        }
        LNV_CHECK(lnv_date_is_valid(now.date) && lnv_time_is_valid(now.time));
        /* time() may read a clock that is a tick behind. */
        if (lnv_date_time_compare(bounds[0], now) <= 0 && lnv_date_time_compare(now, bounds[1]) <= 0) return;
        lnv_sleep_ns(20 * LNV_NS_PER_MS);
    }
    lnv_test_fail(__FILE__, __LINE__, "lnv_date_time_now is not the local time");
}

/* Seconds of `v` since 1970 if it were in UTC, by plain arithmetic. */
static int64_t dt_seconds(LnvDateTime v)
{
    const LnvDate epoch = {1970, 1u, 1u};
    return (int64_t)lnv_date_days_between(epoch, v.date) * 86400 + v.time.hour * 3600 + v.time.minute * 60 + v.time.second;
}

static void test_date_from_unix(void)
{
    static const int64_t at[] = {0, INT64_C(951782400), INT64_C(1782864000), INT64_C(1798761600), INT64_C(-86400), INT64_C(-1000000007),
                                 INT64_C(-9000000000), INT64_C(9000000000)};   /* 2000-02-29, 2026-07-01, 2027-01-01, before 1970, 1684, 2255 */
    LnvDateTime a, b;
    size_t i;
    LNV_CHECK_EQ_INT(lnv_date_time_from_unix_ns(0, NULL), LNV_ERR_INVALID_ARGUMENT);
    for (i = 0u; i < LNV_ARRAY_COUNT(at); ++i) {
        int64_t off;
        LNV_REQUIRE(lnv_date_time_from_unix_ns(at[i] * LNV_NS_PER_SEC, &a) == LNV_OK);
        off = dt_seconds(a) - at[i];   /* the time zone; before about 1900 a place had its own time, with seconds */
        if (off < -14 * 3600 || off > 15 * 3600 || (at[i] >= 0 && off % 900 != 0)) {
            lnv_test_failf(__FILE__, __LINE__, "%lld is off by %lld s", (long long)at[i], (long long)off);
        }
        /* All of a second is that second, before 1970 too, and the next one is the next. */
        LNV_REQUIRE(lnv_date_time_from_unix_ns(at[i] * LNV_NS_PER_SEC + LNV_NS_PER_SEC - 1, &b) == LNV_OK);
        LNV_CHECK_EQ_INT(lnv_date_time_compare(a, b), 0);
        LNV_REQUIRE(lnv_date_time_from_unix_ns((at[i] + 1) * LNV_NS_PER_SEC, &b) == LNV_OK);
        LNV_CHECK(dt_seconds(b) == dt_seconds(a) + 1);
    }
    LNV_CHECK_OK(lnv_date_time_from_unix_ns(INT64_MIN, &a));
    LNV_CHECK_EQ_INT(a.date.year, 1677);
    LNV_CHECK_OK(lnv_date_time_from_unix_ns(INT64_MAX, &a));
    LNV_CHECK_EQ_INT(a.date.year, 2262);
    for (i = 0u; i < 3u; ++i) {   /* and now is now */
        LnvDateTime now;
        const time_t t = time(NULL);
        LNV_REQUIRE(lnv_date_time_from_unix_ns((int64_t)t * LNV_NS_PER_SEC, &a) == LNV_OK && lnv_date_time_now(&now) == LNV_OK);
        if (dt_seconds(now) - dt_seconds(a) >= 0 && dt_seconds(now) - dt_seconds(a) <= 2) return;
        lnv_sleep_ns(20 * LNV_NS_PER_MS);   /* the clock was set, or summer time began, just now */
    }
    lnv_test_fail(__FILE__, __LINE__, "the present moment is not the local time");
}

#if !defined(_WIN32)
/* Summer time is that of the day asked for. */
static void test_date_from_unix_summer(void)
{
    const char *old = getenv("TZ");
    char keep[128] = "";
    LnvDateTime v;
    if (old != NULL) (void)snprintf(keep, sizeof(keep), "%s", old);
    LNV_REQUIRE(setenv("TZ", "CET-1CEST,M3.5.0,M10.5.0/3", 1) == 0);
    LNV_CHECK_OK(lnv_date_time_from_unix_ns(INT64_C(1782864000) * LNV_NS_PER_SEC, &v));   /* 2026-07-01 00:00 UTC */
    LNV_CHECK_EQ_INT(v.time.hour, 2);
    LNV_CHECK_OK(lnv_date_time_from_unix_ns(INT64_C(1798761600) * LNV_NS_PER_SEC, &v));   /* 2027-01-01 00:00 UTC */
    LNV_CHECK_EQ_INT(v.time.hour, 1);
    LNV_CHECK_EQ_INT(v.date.year, 2027);
    if (old != NULL) LNV_CHECK(setenv("TZ", keep, 1) == 0);
    else LNV_CHECK(unsetenv("TZ") == 0);
    tzset();
}
#endif

static bool dt_format_is(LnvDateTime v, const char *pattern, const LnvDateStyle *style, const char *want)
{
    char buf[256];
    size_t len = 0u, need = 0u;
    const LnvResult r = lnv_date_time_format(v, pattern, style, buf, sizeof(buf), &len);
    if (r != LNV_OK || strcmp(buf, want) != 0 || len != strlen(want)) {
        lnv_test_failf(__FILE__, __LINE__, "\"%s\": %d \"%s\", not \"%s\"", pattern, (int)r, r == LNV_OK ? buf : "", want);
        return false;
    }
    /* The buffer: just enough, one byte too small, none. */
    memset(buf, 'x', sizeof(buf));
    if (lnv_date_time_format(v, pattern, style, buf, len + 1u, NULL) != LNV_OK || strcmp(buf, want) != 0 || buf[len + 1u] != 'x') {
        lnv_test_failf(__FILE__, __LINE__, "\"%s\": exact buffer", pattern);
        return false;
    }
    memset(buf, 'x', sizeof(buf));
    if (len > 0u && (lnv_date_time_format(v, pattern, style, buf, len, &need) != LNV_ERR_LIMIT_EXCEEDED || need != len || buf[0] != '\0' || buf[len] != 'x')) {
        lnv_test_failf(__FILE__, __LINE__, "\"%s\": small buffer", pattern);
        return false;
    }
    need = 77u;
    if (lnv_date_time_format(v, pattern, style, NULL, 0u, &need) != LNV_ERR_LIMIT_EXCEEDED || need != len) {
        lnv_test_failf(__FILE__, __LINE__, "\"%s\": no buffer", pattern);
        return false;
    }
    return true;
}

static void test_date_format(void)
{
    const LnvDateTime v = dt_full(2026, 3u, 5u, 14u, 7u, 9u);
    LnvDateStyle style = *lnv_date_style_default();
    static const char *const bad[] = {
        "y", "yy", "yyy", "yyyyy", "MMM", "MMMMM", "ddd", "ddddd", "HHH", "hhh", "m", "mmm", "s", "sss", "t", "ttt", "Y", "D", "S", "T",
        "a", "z", "A", "Z", "yyyy-MM-ddTHH:mm", "'", "'abc", "yyyy'", "'''", "d 'of", "yyyyMMMMM",
    };
    uint32_t hour;
    size_t i;

    /* Every token, by itself and between others. */
    LNV_CHECK(dt_format_is(v, "yyyy", NULL, "2026"));
    LNV_CHECK(dt_format_is(v, "M", NULL, "3"));
    LNV_CHECK(dt_format_is(v, "MM", NULL, "03"));
    LNV_CHECK(dt_format_is(v, "MMMM", NULL, "March"));
    LNV_CHECK(dt_format_is(v, "d", NULL, "5"));
    LNV_CHECK(dt_format_is(v, "dd", NULL, "05"));
    LNV_CHECK(dt_format_is(v, "dddd", NULL, "Thursday"));
    LNV_CHECK(dt_format_is(v, "H", NULL, "14"));
    LNV_CHECK(dt_format_is(v, "HH", NULL, "14"));
    LNV_CHECK(dt_format_is(v, "h", NULL, "2"));
    LNV_CHECK(dt_format_is(v, "hh", NULL, "02"));
    LNV_CHECK(dt_format_is(v, "mm", NULL, "07"));
    LNV_CHECK(dt_format_is(v, "ss", NULL, "09"));
    LNV_CHECK(dt_format_is(v, "tt", NULL, "PM"));
    LNV_CHECK(dt_format_is(v, "", NULL, ""));
    LNV_CHECK(dt_format_is(v, "yyyyMMdd", NULL, "20260305"));
    LNV_CHECK(dt_format_is(v, "HHmmss", NULL, "140709"));
    LNV_CHECK(dt_format_is(v, "dddd, d MMMM yyyy", NULL, "Thursday, 5 March 2026"));
    LNV_CHECK(dt_format_is(dt_full(7, 12u, 31u, 0u, 0u, 0u), "yyyy-M-d", NULL, "0007-12-31"));

    /* Text: quotes, digits, and everything that is not an ASCII letter. */
    LNV_CHECK(dt_format_is(v, "d 'de' MMMM 'de' yyyy", NULL, "5 de March de 2026"));
    LNV_CHECK(dt_format_is(v, "''d''", NULL, "'5'"));
    LNV_CHECK(dt_format_is(v, "h 'o''clock'", NULL, "2 o'clock"));
    LNV_CHECK(dt_format_is(v, "'d'''d", NULL, "d'5"));
    LNV_CHECK(dt_format_is(v, "'yyyy' 1 [@`{", NULL, "yyyy 1 [@`{"));
    LNV_CHECK(dt_format_is(v, "yyyy\xE5\xB9\xB4M\xE6\x9C\x88" "d\xE6\x97\xA5", NULL, "2026\xE5\xB9\xB4" "3\xE6\x9C\x88" "5\xE6\x97\xA5"));
    LNV_CHECK(dt_format_is(v, "yyyy'\xE5\xB9\xB4'M'\xE6\x9C\x88'", NULL, "2026\xE5\xB9\xB4" "3\xE6\x9C\x88"));

    for (i = 0u; i < sizeof(bad) / sizeof(bad[0]); ++i) {
        char buf[16] = "keep";
        size_t len = 77u;
        const LnvResult r = lnv_date_time_format(v, bad[i], NULL, buf, sizeof(buf), &len);
        if (r != LNV_ERR_INVALID_ARGUMENT || len != 77u || strcmp(buf, "keep") != 0) {
            lnv_test_failf(__FILE__, __LINE__, "\"%s\": %d", bad[i], (int)r);
        }
    }

    /* The clock of twelve hours: 12 comes before 1, at midnight and at noon. */
    for (hour = 0u; hour < 24u; ++hour) {
        char want[24];
        (void)snprintf(want, sizeof(want), "%u:07 %s|%02u|%02u", hour % 12u == 0u ? 12u : hour % 12u, hour < 12u ? "AM" : "PM",
                       hour % 12u == 0u ? 12u : hour % 12u, hour);
        LNV_CHECK(dt_format_is(dt_full(0, 0u, 0u, hour, 7u, 0u), "h:mm tt|hh|HH", NULL, want));
    }

    /* Only the parts that the pattern has need to be valid. */
    {
        LnvDateTime no_date = v, no_time = v;
        char buf[64];
        no_date.date.day = 0u;
        no_time.time.minute = 60u;
        LNV_CHECK(dt_format_is(no_date, "H:mm:ss", NULL, "14:07:09"));
        LNV_CHECK(dt_format_is(no_time, "yyyy-MM-dd", NULL, "2026-03-05"));
        LNV_CHECK(dt_format_is(no_date, "'x'", NULL, "x"));
        LNV_CHECK_EQ_INT(lnv_date_time_format(no_date, "yyyy", NULL, buf, sizeof(buf), NULL), LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK_EQ_INT(lnv_date_time_format(no_date, "dddd", NULL, buf, sizeof(buf), NULL), LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK_EQ_INT(lnv_date_time_format(no_time, "HH", NULL, buf, sizeof(buf), NULL), LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK_EQ_INT(lnv_date_time_format(no_time, "tt", NULL, buf, sizeof(buf), NULL), LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK_EQ_INT(lnv_date_time_format(v, NULL, NULL, buf, sizeof(buf), NULL), LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK_EQ_INT(lnv_date_time_format(v, "yyyy", NULL, NULL, 0u, NULL), LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK_EQ_INT(lnv_date_time_format(v, "yyyy", NULL, NULL, 4u, NULL), LNV_ERR_INVALID_ARGUMENT);
    }

    /* The two forms of a month: the day of the week is no day. */
    style.months[2] = "marzec";
    style.months_in_date[2] = "marca";
    style.weekdays[4] = "czwartek";
    style.am = "rano";
    style.pm = "\xE5\x8D\x88\xE5\xBE\x8C";
    LNV_CHECK(dt_format_is(v, "MMMM yyyy", &style, "marzec 2026"));
    LNV_CHECK(dt_format_is(v, "d MMMM yyyy", &style, "5 marca 2026"));
    LNV_CHECK(dt_format_is(v, "MMMM dd", &style, "marca 05"));
    LNV_CHECK(dt_format_is(v, "dddd, MMMM", &style, "czwartek, marzec"));
    LNV_CHECK(dt_format_is(v, "'d' MMMM", &style, "d marzec"));
    LNV_CHECK(dt_format_is(v, "tt h:mm", &style, "\xE5\x8D\x88\xE5\xBE\x8C 2:07"));
    LNV_CHECK(dt_format_is(dt_full(0, 0u, 0u, 11u, 59u, 0u), "tt", &style, "rano"));
    {
        char buf[64];
        style.am = style.weekdays[3] = style.months[3] = style.months_in_date[4] = NULL;   /* Wednesday, April, May */
        LNV_CHECK_EQ_INT(lnv_date_time_format(dt_full(0, 0u, 0u, 1u, 0u, 0u), "tt", &style, buf, sizeof(buf), NULL), LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK_OK(lnv_date_time_format(dt_full(0, 0u, 0u, 12u, 0u, 0u), "tt", &style, buf, sizeof(buf), NULL));
        LNV_CHECK_EQ_INT(lnv_date_time_format(dt_full(2026, 3u, 4u, 0u, 0u, 0u), "dddd", &style, buf, sizeof(buf), NULL), LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK_OK(lnv_date_time_format(v, "dddd", &style, buf, sizeof(buf), NULL));
        LNV_CHECK_EQ_INT(lnv_date_time_format(dt_full(2026, 4u, 5u, 0u, 0u, 0u), "MMMM", &style, buf, sizeof(buf), NULL), LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK_EQ_INT(lnv_date_time_format(dt_full(2026, 5u, 5u, 0u, 0u, 0u), "d MMMM", &style, buf, sizeof(buf), NULL), LNV_ERR_INVALID_ARGUMENT);
        style.size = (uint32_t)offsetof(LnvDateStyle, time_seconds);
        LNV_CHECK_EQ_INT(lnv_date_time_format(v, "yyyy", &style, buf, sizeof(buf), NULL), LNV_ERR_INVALID_ARGUMENT);
        style.size = (uint32_t)sizeof(LnvDateStyle) + 8u;   /* a later version */
        LNV_CHECK_OK(lnv_date_time_format(v, "yyyy", &style, buf, sizeof(buf), NULL));
    }
}

static void test_date_default_style(void)
{
    const LnvDateStyle *s = lnv_date_style_default();
    const LnvDateTime v = dt_full(2026, 12u, 25u, 14u, 30u, 5u);
    uint32_t i;
    char want[32];
    LNV_CHECK(s == lnv_date_style_default());
    LNV_CHECK_EQ_INT(s->size, sizeof(LnvDateStyle));
    LNV_CHECK_EQ_INT(s->first_day_of_week, LNV_WEEKDAY_MONDAY);
    LNV_CHECK(dt_format_is(v, s->date, s, "2026-12-25"));
    LNV_CHECK(dt_format_is(v, s->month_year, s, "December 2026"));
    LNV_CHECK(dt_format_is(v, s->full_date, s, "Friday, 25 December 2026"));
    LNV_CHECK(dt_format_is(v, s->time, s, "14:30"));
    LNV_CHECK(dt_format_is(v, s->time_seconds, s, "14:30:05"));
    /* The C library knows the English names too. */
    for (i = 0u; i < 12u; ++i) {
        struct tm tm;
        memset(&tm, 0, sizeof(tm));
        tm.tm_year = 126;
        tm.tm_mon = (int)i;
        tm.tm_mday = 1;
        LNV_CHECK(strftime(want, sizeof(want), "%B", &tm) > 0u && strcmp(s->months[i], want) == 0 && strcmp(s->months_in_date[i], want) == 0);
    }
    for (i = 0u; i < 7u; ++i) {
        struct tm tm;
        memset(&tm, 0, sizeof(tm));
        tm.tm_wday = (int)i;
        LNV_CHECK(strftime(want, sizeof(want), "%A", &tm) > 0u && strcmp(s->weekdays[i], want) == 0);
        want[2] = '\0';
        LNV_CHECK(strcmp(s->weekdays_short[i], want) == 0);
    }
}

LNV_TEST_SUITE(date) = {
    {"date.every_day", test_date_every_day},
    {"date.not_valid", test_date_not_valid},
    {"date.add", test_date_add},
    {"date.iso_week", test_date_iso_week},
    {"date.compare", test_date_compare},
    {"date.iso_text", test_date_iso_text},
    {"date.exact_buffers", test_date_exact_buffers},
    {"date.now", test_date_now},
    {"date.from_unix", test_date_from_unix},
#if !defined(_WIN32)
    {"date.from_unix_summer", test_date_from_unix_summer},
#endif
    {"date.format", test_date_format},
    {"date.default_style", test_date_default_style},
};
LNV_TEST_SUITE_COUNT(date);
