/*
 * Lunivect Core - dates and times of day (RFC-0041 section 3).
 * SPDX-License-Identifier: MIT
 */
#include "lunivect/core/date.h"
#include "lunivect/core/time.h"
#include "date_pattern.h"
#include "os.h"

#include <string.h>

#define DATE_LAST_ORDINAL_ 3652058   /* 9999-12-31, counted from 0001-01-01 = 0 */

/* ==== Arithmetic ====================================================================== */

uint32_t lnv_date_days_in_month(int32_t year, uint32_t month)
{
    static const uint8_t days[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    if (year < LNV_DATE_MIN_YEAR || year > LNV_DATE_MAX_YEAR || month < 1u || month > 12u) return 0u;
    if (month == 2u && year % 4 == 0 && (year % 100 != 0 || year % 400 == 0)) return 29u;
    return days[month - 1u];
}

bool lnv_date_is_valid(LnvDate date)
{
    return date.day >= 1u && date.day <= lnv_date_days_in_month(date.year, date.month);
}

bool lnv_time_is_valid(LnvTime time)
{
    return time.hour < 24u && time.minute < 60u && time.second < 60u;
}

/* Days since 0001-01-01, a Monday. Years are counted from March, so that the leap day is the last one. */
static int32_t date_ordinal_(LnvDate date)
{
    const int32_t year = date.month > 2u ? date.year : date.year - 1;
    const int32_t month = (int32_t)date.month + (date.month > 2u ? -3 : 9);
    return year * 365 + year / 4 - year / 100 + year / 400 + (153 * month + 2) / 5 + (int32_t)date.day - 307;
}

static LnvDate date_from_ordinal_(int32_t n)
{
    LnvDate date;
    int32_t day = n + 306, year, month;   /* since March 1 of the year 0 */
    const int32_t era = day / 146097;     /* 400 years */
    day -= era * 146097;
    year = (day - day / 1460 + day / 36524 - day / 146096) / 365;
    day -= year * 365 + year / 4 - year / 100;
    month = (5 * day + 2) / 153;
    memset(&date, 0, sizeof(date));
    date.day = (uint8_t)(day - (153 * month + 2) / 5 + 1);
    date.month = (uint8_t)(month < 10 ? month + 3 : month - 9);
    date.year = year + era * 400 + (month < 10 ? 0 : 1);
    return date;
}

LnvWeekday lnv_date_weekday(LnvDate date)
{
    return lnv_date_is_valid(date) ? (LnvWeekday)((date_ordinal_(date) + 1) % 7) : LNV_WEEKDAY_SUNDAY;
}

LnvResult lnv_date_add_days(LnvDate date, int32_t days, LnvDate *out_date)
{
    int64_t n;
    if (out_date == NULL || !lnv_date_is_valid(date)) return LNV_ERR_INVALID_ARGUMENT;
    n = (int64_t)date_ordinal_(date) + days;
    if (n < 0 || n > DATE_LAST_ORDINAL_) return LNV_ERR_LIMIT_EXCEEDED;
    *out_date = date_from_ordinal_((int32_t)n);
    return LNV_OK;
}

LnvResult lnv_date_add_months(LnvDate date, int32_t months, LnvDate *out_date)
{
    int64_t n;
    uint32_t last;
    if (out_date == NULL || !lnv_date_is_valid(date)) return LNV_ERR_INVALID_ARGUMENT;
    n = (int64_t)(date.year - LNV_DATE_MIN_YEAR) * 12 + (date.month - 1) + months;
    if (n < 0 || n >= (int64_t)(LNV_DATE_MAX_YEAR - LNV_DATE_MIN_YEAR + 1) * 12) return LNV_ERR_LIMIT_EXCEEDED;
    date.year = (int32_t)(n / 12) + LNV_DATE_MIN_YEAR;
    date.month = (uint8_t)(n % 12 + 1);
    last = lnv_date_days_in_month(date.year, date.month);
    if (date.day > last) date.day = (uint8_t)last;
    *out_date = date;
    return LNV_OK;
}

int lnv_date_time_compare(LnvDateTime a, LnvDateTime b)
{
    const int32_t x[6] = {a.date.year, a.date.month, a.date.day, a.time.hour, a.time.minute, a.time.second};
    const int32_t y[6] = {b.date.year, b.date.month, b.date.day, b.time.hour, b.time.minute, b.time.second};
    int i;
    for (i = 0; i < 6; ++i) {
        if (x[i] != y[i]) return x[i] < y[i] ? -1 : 1;
    }
    return 0;
}

int32_t lnv_date_days_between(LnvDate from, LnvDate to)
{
    return lnv_date_is_valid(from) && lnv_date_is_valid(to) ? date_ordinal_(to) - date_ordinal_(from) : 0;
}

uint32_t lnv_date_iso_week(LnvDate date, int32_t *out_year)
{
    int32_t n;
    LnvDate thursday, first;
    if (!lnv_date_is_valid(date)) return 0u;
    n = date_ordinal_(date);
    thursday = date_from_ordinal_(n - n % 7 + 3);   /* in the calendar: 0001-01-01 is a Monday, 9999-12-31 a Friday */
    first = thursday;
    first.month = 1u;
    first.day = 1u;
    if (out_year != NULL) *out_year = thursday.year;
    return (uint32_t)((date_ordinal_(thursday) - date_ordinal_(first)) / 7 + 1);
}

/* ==== What the system says ============================================================ */

#if defined(LNV_PLATFORM_WINDOWS)
static void date_from_system_(const SYSTEMTIME *st, LnvDateTime *out)
{
    out->date.year = st->wYear;
    out->date.month = (uint8_t)st->wMonth;
    out->date.day = (uint8_t)st->wDay;
    out->time.hour = (uint8_t)st->wHour;
    out->time.minute = (uint8_t)st->wMinute;
    out->time.second = (uint8_t)st->wSecond;
}
#else
static void date_from_tm_(const struct tm *tm, LnvDateTime *out)
{
    out->date.year = tm->tm_year + 1900;
    out->date.month = (uint8_t)(tm->tm_mon + 1);
    out->date.day = (uint8_t)tm->tm_mday;
    out->time.hour = (uint8_t)tm->tm_hour;
    out->time.minute = (uint8_t)tm->tm_min;
    out->time.second = (uint8_t)(tm->tm_sec > 59 ? 59 : tm->tm_sec);   /* a leap second */
}
#endif

LnvResult lnv_date_time_from_unix_ns(int64_t unix_ns, LnvDateTime *out_value)
{
    LnvDateTime v;
    /* The second it is in: division alone goes towards 0, which is the next one before 1970. */
    const int64_t sec = unix_ns / LNV_NS_PER_SEC - (unix_ns % LNV_NS_PER_SEC < 0 ? 1 : 0);
    if (out_value == NULL) return LNV_ERR_INVALID_ARGUMENT;
    memset(&v, 0, sizeof(v));
    {
#if defined(LNV_PLATFORM_WINDOWS)
        /* A FILETIME counts 100 ns from 1601 in UTC. The rules of the year that the moment is in, not of this year. */
        const uint64_t ticks = (uint64_t)((sec + INT64_C(11644473600)) * 10000000);
        FILETIME ft;
        SYSTEMTIME utc, st;
        ft.dwLowDateTime = (DWORD)(ticks & 0xFFFFFFFFu);
        ft.dwHighDateTime = (DWORD)(ticks >> 32);
        if (!FileTimeToSystemTime(&ft, &utc) || !SystemTimeToTzSpecificLocalTimeEx(NULL, &utc, &st)) return LNV_ERR_IO;
        date_from_system_(&st, &v);
#else
        const time_t t = (time_t)sec;
        struct tm tm;
        if ((int64_t)t != sec) return LNV_ERR_IO;   /* a time_t of 32 bits */
        tzset();
        if (localtime_r(&t, &tm) == NULL) return LNV_ERR_IO;
        date_from_tm_(&tm, &v);
#endif
    }
    if (!lnv_date_is_valid(v.date) || !lnv_time_is_valid(v.time)) return LNV_ERR_IO;
    *out_value = v;
    return LNV_OK;
}

LnvResult lnv_date_time_now(LnvDateTime *out_now)
{
    LnvDateTime now;
    if (out_now == NULL) return LNV_ERR_INVALID_ARGUMENT;
    memset(&now, 0, sizeof(now));
    {
#if defined(LNV_PLATFORM_WINDOWS)
        SYSTEMTIME st;
        GetLocalTime(&st);
        date_from_system_(&st, &now);
#else
        struct timespec ts;
        struct tm tm;
        if (clock_gettime(CLOCK_REALTIME, &ts) != 0) return LNV_ERR_IO;
        tzset();   /* localtime_r alone need not see that the time zone was changed */
        if (localtime_r(&ts.tv_sec, &tm) == NULL || tm.tm_year > LNV_DATE_MAX_YEAR - 1900) return LNV_ERR_IO;
        date_from_tm_(&tm, &now);
#endif
    }
    if (!lnv_date_is_valid(now.date) || !lnv_time_is_valid(now.time)) return LNV_ERR_IO;
    *out_now = now;
    return LNV_OK;
}

/* ==== Text ============================================================================ */

/* A text that may be longer than its buffer: the length counts on. */
typedef struct LnvDateOut_ {
    char *buf;
    size_t cap, len;
} LnvDateOut_;

static void date_put_(LnvDateOut_ *o, const char *s, size_t n)
{
    if (o->len < o->cap && n < o->cap - o->len) memcpy(o->buf + o->len, s, n);
    o->len = n > SIZE_MAX - 1u - o->len ? SIZE_MAX - 1u : o->len + n;
}

/* At least `digits` digits, at most 4. */
static void date_put_number_(LnvDateOut_ *o, uint32_t value, uint32_t digits)
{
    char text[4];
    uint32_t i = 4u;
    do {
        text[--i] = (char)('0' + value % 10u);
        value /= 10u;
    } while (i > 0u && (value > 0u || 4u - i < digits));
    date_put_(o, text + i, 4u - i);
}

static bool date_buffer_ok_(const char *buf, size_t cap, const size_t *out_len)
{
    return buf != NULL || (cap == 0u && out_len != NULL);
}

static LnvResult date_finish_(const LnvDateOut_ *o, size_t *out_len)
{
    const bool fits = o->len < o->cap;
    if (o->cap > 0u) o->buf[fits ? o->len : 0u] = '\0';
    if (out_len != NULL) *out_len = o->len;
    return fits ? LNV_OK : LNV_ERR_LIMIT_EXCEEDED;
}

/* `count` digits at `*at`, after `before` if that is not 0. */
static bool date_read_(const char *text, size_t len, size_t *at, char before, uint32_t count, uint32_t *out)
{
    if (before != '\0') {
        if (*at >= len || text[*at] != before) return false;
        ++*at;
    }
    if (len - *at < count) return false;
    for (*out = 0u; count > 0u; --count, ++*at) {
        if (text[*at] < '0' || text[*at] > '9') return false;
        *out = *out * 10u + (uint32_t)(text[*at] - '0');
    }
    return true;
}

LnvResult lnv_date_time_parse(const char *text, size_t len, LnvDateTime *out_value, LnvDateParts *out_parts)
{
    LnvDateTime v;
    LnvDateParts parts = 0u;
    size_t at = 0u;
    uint32_t a = 0u, b = 0u, c = 0u;
    if (text == NULL || out_value == NULL) return LNV_ERR_INVALID_ARGUMENT;
    memset(&v, 0, sizeof(v));
    if (len >= 10u) {
        if (!date_read_(text, len, &at, '\0', 4u, &a) || !date_read_(text, len, &at, '-', 2u, &b) || !date_read_(text, len, &at, '-', 2u, &c)) {
            return LNV_ERR_INVALID_DATA;
        }
        v.date.year = (int32_t)a;
        v.date.month = (uint8_t)b;
        v.date.day = (uint8_t)c;
        if (!lnv_date_is_valid(v.date)) return LNV_ERR_INVALID_DATA;
        parts = LNV_DATE_PARTS_DATE;
    }
    if (parts == 0u || at < len) {
        if (!date_read_(text, len, &at, parts != 0u ? 'T' : '\0', 2u, &a) || !date_read_(text, len, &at, ':', 2u, &b)) return LNV_ERR_INVALID_DATA;
        parts |= LNV_DATE_PARTS_TIME;
        c = 0u;
        if (at < len) {
            if (!date_read_(text, len, &at, ':', 2u, &c) || at < len) return LNV_ERR_INVALID_DATA;
            parts |= LNV_DATE_PARTS_SECONDS;
        }
        v.time.hour = (uint8_t)a;
        v.time.minute = (uint8_t)b;
        v.time.second = (uint8_t)c;
        if (!lnv_time_is_valid(v.time)) return LNV_ERR_INVALID_DATA;
    }
    *out_value = v;
    if (out_parts != NULL) *out_parts = parts;
    return LNV_OK;
}

LnvResult lnv_date_time_to_iso(LnvDateTime value, LnvDateParts parts, char *buf, size_t cap, size_t *out_len)
{
    const LnvDateParts known = LNV_DATE_PARTS_DATE | LNV_DATE_PARTS_TIME | LNV_DATE_PARTS_SECONDS;
    const bool date = (parts & LNV_DATE_PARTS_DATE) != 0u, time = (parts & LNV_DATE_PARTS_TIME) != 0u;
    LnvDateOut_ o;
    if (!date_buffer_ok_(buf, cap, out_len) || (parts & ~known) != 0u || (!date && !time) || (!time && (parts & LNV_DATE_PARTS_SECONDS) != 0u) ||
        (date && !lnv_date_is_valid(value.date)) || (time && !lnv_time_is_valid(value.time))) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    o.buf = buf;
    o.cap = cap;
    o.len = 0u;
    if (date) {
        date_put_number_(&o, (uint32_t)value.date.year, 4u);
        date_put_(&o, "-", 1u);
        date_put_number_(&o, value.date.month, 2u);
        date_put_(&o, "-", 1u);
        date_put_number_(&o, value.date.day, 2u);
        if (time) date_put_(&o, "T", 1u);
    }
    if (time) {
        date_put_number_(&o, value.time.hour, 2u);
        date_put_(&o, ":", 1u);
        date_put_number_(&o, value.time.minute, 2u);
        if ((parts & LNV_DATE_PARTS_SECONDS) != 0u) {
            date_put_(&o, ":", 1u);
            date_put_number_(&o, value.time.second, 2u);
        }
    }
    return date_finish_(&o, out_len);
}

/* ==== How a language writes dates ===================================================== */

const LnvDateStyle *lnv_date_style_default(void)
{
    static const LnvDateStyle style = {
        (uint32_t)sizeof(LnvDateStyle),
        LNV_WEEKDAY_MONDAY,
        {"January", "February", "March", "April", "May", "June", "July", "August", "September", "October", "November", "December"},
        {"January", "February", "March", "April", "May", "June", "July", "August", "September", "October", "November", "December"},
        {"Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday"},
        {"Su", "Mo", "Tu", "We", "Th", "Fr", "Sa"},
        "AM", "PM",
        "yyyy-MM-dd",
        "MMMM yyyy",
        "dddd, d MMMM yyyy",
        "HH:mm",
        "HH:mm:ss",
    };
    return &style;
}

static bool date_is_letter_(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

LnvDateToken_ lnv_date_pattern_next_(LnvDatePattern_ *p, LnvStr *out_text)
{
    static const struct { char letter; uint8_t count, token; } tokens[] = {
        {'y', 4u, LNV_DATE_TOKEN_YEAR_},  {'M', 1u, LNV_DATE_TOKEN_MONTH_},  {'M', 2u, LNV_DATE_TOKEN_MONTH_},   {'M', 4u, LNV_DATE_TOKEN_MONTH_NAME_},
        {'d', 1u, LNV_DATE_TOKEN_DAY_},   {'d', 2u, LNV_DATE_TOKEN_DAY_},    {'d', 4u, LNV_DATE_TOKEN_WEEKDAY_}, {'H', 1u, LNV_DATE_TOKEN_HOUR_},
        {'H', 2u, LNV_DATE_TOKEN_HOUR_},  {'h', 1u, LNV_DATE_TOKEN_HOUR12_}, {'h', 2u, LNV_DATE_TOKEN_HOUR12_},  {'m', 2u, LNV_DATE_TOKEN_MINUTE_},
        {'s', 2u, LNV_DATE_TOKEN_SECOND_}, {'t', 2u, LNV_DATE_TOKEN_AM_PM_},
    };
    const char *begin;
    size_t i, n = 1u;
    if (*p->at == '\'' && p->at[1] != '\'') {   /* a quote opens or closes; two of them are one that is written */
        p->quoted = !p->quoted;
        ++p->at;
        return lnv_date_pattern_next_(p, out_text);
    }
    begin = p->at;
    if (*begin == '\0') return p->quoted ? LNV_DATE_TOKEN_BAD_ : LNV_DATE_TOKEN_END_;
    if (*begin == '\'') {
        p->at += 2;
        *out_text = lnv_str_make(begin, 1u);
        return LNV_DATE_TOKEN_TEXT_;
    }
    if (p->quoted || !date_is_letter_(*begin)) {
        while (begin[n] != '\0' && begin[n] != '\'' && (p->quoted || !date_is_letter_(begin[n]))) ++n;
        p->at = begin + n;
        *out_text = lnv_str_make(begin, n);
        return LNV_DATE_TOKEN_TEXT_;
    }
    while (begin[n] == *begin) ++n;
    for (i = 0u; i < sizeof(tokens) / sizeof(tokens[0]); ++i) {
        if (tokens[i].letter == *begin && tokens[i].count == n) {
            p->at = begin + n;
            *out_text = lnv_str_make(begin, n);
            return tokens[i].token;
        }
    }
    return LNV_DATE_TOKEN_BAD_;
}

uint32_t lnv_date_pattern_parts_(const char *pattern)
{
    LnvDatePattern_ p;
    LnvStr text;
    LnvDateToken_ token;
    uint32_t parts = 0u;
    p.at = pattern;
    p.quoted = false;
    while ((token = lnv_date_pattern_next_(&p, &text)) != LNV_DATE_TOKEN_END_) {
        if (token == LNV_DATE_TOKEN_BAD_ || (parts & (1u << token)) != 0u) return 0u;
        if (token != LNV_DATE_TOKEN_TEXT_) parts |= 1u << token;
    }
    return parts;
}

const char *lnv_date_style_string_(const LnvDateStyle *style, uint32_t index)
{
    const char *s;
    memcpy(&s, (const char *)style + offsetof(LnvDateStyle, months) + index * sizeof(s), sizeof(s));
    return s;
}

void lnv_date_style_set_string_(LnvDateStyle *style, uint32_t index, const char *s)
{
    memcpy((char *)style + offsetof(LnvDateStyle, months) + index * sizeof(s), &s, sizeof(s));
}

bool lnv_date_style_string_ok_(uint32_t index, const char *s)
{
    const uint32_t month = LNV_DATE_HAS_(MONTH) | LNV_DATE_HAS_(MONTH_NAME), time = LNV_DATE_HAS_(HOUR) | LNV_DATE_HAS_(MINUTE);
    const size_t len = s != NULL ? strnlen(s, LNV_DATE_STR_MAX_BYTES_ + 1u) : 0u;
    uint32_t parts;
    if (s == NULL || len > LNV_DATE_STR_MAX_BYTES_ || !lnv_utf8_validate(s, len, NULL)) return false;
    if (index < LNV_DATE_STR_DATE_) return true;
    parts = lnv_date_pattern_parts_(s);
    if (index == LNV_DATE_STR_DATE_) return parts == (LNV_DATE_HAS_(YEAR) | LNV_DATE_HAS_(MONTH) | LNV_DATE_HAS_(DAY));
    if (index == LNV_DATE_STR_MONTH_YEAR_) return (parts & ~month) == LNV_DATE_HAS_(YEAR) && (parts & month) != 0u;
    if (index == LNV_DATE_STR_FULL_DATE_) {
        return (parts & ~month) == (LNV_DATE_HAS_(YEAR) | LNV_DATE_HAS_(DAY) | LNV_DATE_HAS_(WEEKDAY)) && (parts & month) != 0u;
    }
    if (index == LNV_DATE_STR_TIME_SECONDS_) {
        if ((parts & LNV_DATE_HAS_(SECOND)) == 0u) return false;
        parts &= ~LNV_DATE_HAS_(SECOND);
    }
    /* The clock of 24 hours needs no "am", but may have it. */
    return parts == time || parts == (time | LNV_DATE_HAS_(AM_PM)) || parts == (LNV_DATE_HAS_(HOUR12) | LNV_DATE_HAS_(MINUTE) | LNV_DATE_HAS_(AM_PM));
}

LnvResult lnv_date_time_format(LnvDateTime value, const char *pattern, const LnvDateStyle *style, char *buf, size_t cap, size_t *out_len)
{
    LnvDatePattern_ p;
    LnvDateOut_ o;
    LnvStr text = lnv_str_make(NULL, 0u);
    LnvDateToken_ token;
    bool has_day = false;
    if (style == NULL) style = lnv_date_style_default();
    if (pattern == NULL || !date_buffer_ok_(buf, cap, out_len) || !LNV_DESC_HAS(style, LnvDateStyle, time_seconds)) return LNV_ERR_INVALID_ARGUMENT;

    /* Look before writing: nothing changes if the pattern is wrong. */
    p.at = pattern;
    p.quoted = false;
    while ((token = lnv_date_pattern_next_(&p, &text)) != LNV_DATE_TOKEN_END_) {
        const char *name = "";
        if (token == LNV_DATE_TOKEN_BAD_) return LNV_ERR_INVALID_ARGUMENT;
        if (token >= LNV_DATE_TOKEN_YEAR_ && !(token < LNV_DATE_TOKEN_HOUR_ ? lnv_date_is_valid(value.date) : lnv_time_is_valid(value.time))) {
            return LNV_ERR_INVALID_ARGUMENT;
        }
        if (token == LNV_DATE_TOKEN_DAY_) has_day = true;
        if (token == LNV_DATE_TOKEN_MONTH_NAME_ && style->months[value.date.month - 1u] == NULL) name = NULL;
        if (token == LNV_DATE_TOKEN_MONTH_NAME_ && style->months_in_date[value.date.month - 1u] == NULL) name = NULL;
        if (token == LNV_DATE_TOKEN_WEEKDAY_) name = style->weekdays[lnv_date_weekday(value.date)];
        if (token == LNV_DATE_TOKEN_AM_PM_) name = value.time.hour < 12u ? style->am : style->pm;
        if (name == NULL) return LNV_ERR_INVALID_ARGUMENT;
    }

    o.buf = buf;
    o.cap = cap;
    o.len = 0u;
    p.at = pattern;
    p.quoted = false;
    while ((token = lnv_date_pattern_next_(&p, &text)) != LNV_DATE_TOKEN_END_) {
        const uint32_t digits = (uint32_t)text.len;
        switch (token) {
        case LNV_DATE_TOKEN_YEAR_: date_put_number_(&o, (uint32_t)value.date.year, 4u); break;
        case LNV_DATE_TOKEN_MONTH_: date_put_number_(&o, value.date.month, digits); break;
        case LNV_DATE_TOKEN_MONTH_NAME_: text = lnv_str_from_cstr((has_day ? style->months_in_date : style->months)[value.date.month - 1u]); break;
        case LNV_DATE_TOKEN_DAY_: date_put_number_(&o, value.date.day, digits); break;
        case LNV_DATE_TOKEN_WEEKDAY_: text = lnv_str_from_cstr(style->weekdays[lnv_date_weekday(value.date)]); break;
        case LNV_DATE_TOKEN_HOUR_: date_put_number_(&o, value.time.hour, digits); break;
        case LNV_DATE_TOKEN_HOUR12_: date_put_number_(&o, value.time.hour % 12u == 0u ? 12u : value.time.hour % 12u, digits); break;
        case LNV_DATE_TOKEN_MINUTE_: date_put_number_(&o, value.time.minute, digits); break;
        case LNV_DATE_TOKEN_SECOND_: date_put_number_(&o, value.time.second, digits); break;
        case LNV_DATE_TOKEN_AM_PM_: text = lnv_str_from_cstr(value.time.hour < 12u ? style->am : style->pm); break;
        default: break;
        }
        if (token == LNV_DATE_TOKEN_TEXT_ || token == LNV_DATE_TOKEN_MONTH_NAME_ || token == LNV_DATE_TOKEN_WEEKDAY_ || token == LNV_DATE_TOKEN_AM_PM_) {
            date_put_(&o, text.ptr, text.len);
        }
    }
    return date_finish_(&o, out_len);
}
