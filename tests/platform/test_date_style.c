/*
 * Lunivect Platform - tests: how the systems write dates (RFC-0041 section 4).
 * SPDX-License-Identifier: MIT
 *
 * The conversions are tested on every system with what was measured on Windows 11 (GetLocaleInfoEx) and with glibc 2.39
 * (nl_langinfo_l). What the system under the test says itself may change with its version, so it is only checked for sense.
 */
#if defined(__linux__) && !defined(_POSIX_C_SOURCE)
#  define _POSIX_C_SOURCE 200809L /* setenv */
#endif
#include "lnv_test.h"

#include "date_style.h"
#include "platform_internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- Patterns ------------------------------------------------------------------------------- */

static void test_date_style_letters(void)
{
    static const struct { const char *from, *to; } cases[] = {
        /* Windows, short and long dates */
        {"yyyy/M/d", "yyyy/M/d"},
        {"dd.MM.yyyy", "dd.MM.yyyy"},
        {"yyyy. MM. dd.", "yyyy. MM. dd."},
        {"d.M.yyyy 'г.'", "d.M.yyyy г."},
        {"dddd, MMMM d, yyyy", "dddd, MMMM d, yyyy"},
        {"yyyy'年'M'月'd'日'", "yyyy年M月d日"},
        {"'den 'd MMMM yyyy", "'den' d MMMM yyyy"},
        {"dddd, d' de 'MMMM' de 'yyyy", "dddd, d 'de' MMMM 'de' yyyy"},
        {"'วัน'dddd'ที่' d MMMM yyyy", "วันddddที่ d MMMM yyyy"},
        {"yyyy('e')'ko' MMMM'ren' d('a'), dddd", "yyyy('e')'ko' MMMM'ren' d('a'), dddd"},
        {"yyyy 'm'. MMMM d 'd'., dddd", "yyyy 'm'. MMMM d 'd'., dddd"},
        {"ddd d MMM yy", "dddd d MMMM yyyy"},
        {"gg y/M/d", "yyyy/M/d"},
        {"tt h:mm", "tt h:mm"},
        {"H.mm.ss", "H.mm.ss"},
        {"h:m:s t", "h:mm:ss tt"},
        /* CLDR, as Android, macOS and iOS use it */
        {"M/d/y", "M/d/yyyy"},
        {"d. MMMM y", "d. MMMM yyyy"},
        {"EEEE, d 'de' MMMM 'de' y", "dddd, d 'de' MMMM 'de' yyyy"},
        {"LLLL y 'г'.", "MMMM yyyy г."},
        {"y年M月d日EEEE", "yyyy年M月d日dddd"},
        {"ah:mm", "tth:mm"},
        {"Bh:mm:ss", "tth:mm:ss"},
        {"h:mm\xE2\x80\xAF" "a", "h:mm tt"},                                   /* U+202F since CLDR 42 */
        {"d\xE2\x80\x8F/M\xE2\x80\x8F/y", "d/M/yyyy"},                        /* U+200F in Arabic */
        {"HH:mm 'ч'.", "HH:mm ч."},
        {"h 'o''clock' a", "h 'o''clock' tt"},
        {"kk:mm", "HH:mm"},
        {"K:mm a", "h:mm tt"},
        {"d MMMM y GGGG", "d MMMM yyyy"},
        {"G y. MMMM d.", "yyyy. MMMM d."},
        /* Odd ones */
        {"", ""},
        {"   ", ""},
        {"''", "''"},
        {"'", ""},
        {"'abc", "'abc'"},
        {"d  \xC2\xA0  M", "d M"},
        {"dEEEE", "d dddd"},                                                    /* they must not grow together */
        {"qQ", ""},
    };
    size_t i;
    for (i = 0u; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        LnvDatePat_ p;
        lnv_date_pat_from_letters_(&p, cases[i].from);
        if (strcmp(p.text, cases[i].to) != 0 || p.len != strlen(p.text)) {
            lnv_test_failf(__FILE__, __LINE__, "\"%s\" gives \"%s\", not \"%s\"", cases[i].from, p.text, cases[i].to);
        }
    }
    {   /* 256 bytes, and one more */
        char text[LNV_DATE_STR_MAX_BYTES_ + 2u];
        LnvDatePat_ p;
        memset(text, '-', sizeof(text));
        text[LNV_DATE_STR_MAX_BYTES_] = '\0';
        lnv_date_pat_from_letters_(&p, text);
        LNV_CHECK_EQ_INT(p.len, LNV_DATE_STR_MAX_BYTES_);
        text[LNV_DATE_STR_MAX_BYTES_] = '-';
        text[LNV_DATE_STR_MAX_BYTES_ + 1u] = '\0';
        lnv_date_pat_from_letters_(&p, text);
        LNV_CHECK(p.bad && p.len == 0u && p.text[0] == '\0');
    }
}

static void test_date_style_strftime(void)
{
    static const struct { const char *from, *to; } cases[] = {
        {"%d.%m.%Y", "dd.MM.yyyy"},   {"%-d.%-m.%y", "d.M.yyyy"},  {"%e %b %Y", "d MMMM yyyy"},   {"%A %e %B %Y", "dddd d MMMM yyyy"},
        {"%Oy/%Om/%Od", "yyyy/MM/dd"}, {"%d/%m/%Ey", "dd/MM/yyyy"}, {"%T", "HH:mm:ss"},            {"%R", "HH:mm"},
        {"%r", "hh:mm:ss tt"},        {"%D", "MM/dd/yyyy"},        {"%F", "yyyy-MM-dd"},          {"%k:%M:%S", "H:mm:ss"},
        {"%l:%M:%S %P %Z", "h:mm:ss tt"}, {"%H%%%n%M%t", "HH% mm"}, {"%Y m. %B %d d.", "yyyy 'm'. MMMM dd 'd'."}, {"%", ""},
        {"%-", ""},                   {"%5", ""},                  {"%x %X %c", ""},              {"%I o'clock", "hh 'o''clock'"},
    };
    size_t i;
    for (i = 0u; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        LnvDatePat_ p;
        lnv_date_pat_from_strftime_(&p, cases[i].from);
        if (strcmp(p.text, cases[i].to) != 0) lnv_test_failf(__FILE__, __LINE__, "\"%s\" gives \"%s\", not \"%s\"", cases[i].from, p.text, cases[i].to);
    }
}

/* ---- A whole style --------------------------------------------------------------------------- */

static bool ds_is(const char *got, const char *want, const char *what)
{
    if (strcmp(got, want) == 0) return true;
    lnv_test_failf(__FILE__, __LINE__, "%s: \"%s\", not \"%s\"", what, got, want);
    return false;
}

static void test_date_style_posix(void)
{
    /* D_FMT, D_T_FMT, T_FMT and T_FMT_AMPM of glibc; date, month and year, full date, time, time with seconds. */
    static const struct { const char *name, *d, *dt, *t, *ampm, *want[5]; } cases[] = {
        {"de_DE", "%d.%m.%Y", "%a %d %b %Y %T %Z", "%T", "", {"dd.MM.yyyy", "MMMM yyyy", "dddd, d MMMM yyyy", "HH:mm", "HH:mm:ss"}},
        {"pl_PL", "%d.%m.%Y", "%a, %-d %b %Y, %T", "%T", "", {"dd.MM.yyyy", "MMMM yyyy", "dddd, d MMMM yyyy", "HH:mm", "HH:mm:ss"}},
        {"zh_CN", "%Y年%m月%d日", "%Y年%m月%d日 %A %H时%M分%S秒", "%H时%M分%S秒", "%p %I时%M分%S秒",
         {"yyyy年MM月dd日", "yyyy年M月", "yyyy年M月d日 dddd", "HH时mm分", "HH时mm分ss秒"}},
        {"en_US", "%m/%d/%Y", "%a %d %b %Y %r %Z", "%r", "%I:%M:%S %p", {"MM/dd/yyyy", "MMMM yyyy", "dddd, MMMM d, yyyy", "hh:mm tt", "hh:mm:ss tt"}},
        {"ar_SA", "%A %e %B %Y", "%A %e %B %Y %k:%M:%S", "%k:%M:%S", "%k:%M:%S", {"d/M/yyyy", "MMMM yyyy", "dddd, d MMMM yyyy", "H:mm", "H:mm:ss"}},
        {"ko_KR", "%Y년 %m월 %d일", "%x (%a) %r", "%H시 %M분 %S초", "%p %I시 %M분 %S초",
         {"yyyy년 MM월 dd일", "yyyy년 M월", "yyyy년 M월 d일 dddd", "HH시 mm분", "HH시 mm분 ss초"}},
        {"ja_JP", "%Y年%m月%d日", "%Y年%m月%d日 %H時%M分%S秒", "%H時%M分%S秒", "%p%I時%M分%S秒",
         {"yyyy年MM月dd日", "yyyy年M月", "yyyy年M月d日 dddd", "HH時mm分", "HH時mm分ss秒"}},
        {"sv_SE", "%Y-%m-%d", "%a %e %b %Y %H:%M:%S", "%H:%M:%S", "", {"yyyy-MM-dd", "MMMM yyyy", "dddd, d MMMM yyyy", "HH:mm", "HH:mm:ss"}},
        {"fa_IR", "%Oy/%Om/%Od", "\xE2\x80\xAB%A %Oe %B %Oy\xD8\x8C %OH:%OM:%OS\xE2\x80\xAC", "%OH:%OM:%OS", "",
         {"yyyy/MM/dd", "MMMM yyyy", "dddd, d MMMM yyyy", "HH:mm", "HH:mm:ss"}},
        {"th_TH", "%d/%m/%Ey", "%a %e %b %Ey, %H:%M:%S", "%H:%M:%S", "%I:%M:%S %p", {"dd/MM/yyyy", "MMMM yyyy", "dddd, d MMMM yyyy", "HH:mm", "HH:mm:ss"}},
        {"hu_HU", "%Y-%m-%d", "%Y. %b. %-e., %A, %H:%M:%S %Z", "%H:%M:%S", "%H:%M:%S", {"yyyy-MM-dd", "yyyy MMMM", "yyyy MMMM d, dddd", "HH:mm", "HH:mm:ss"}},
        {"en_GB", "%d/%m/%y", "%a %d %b %Y %T %Z", "%T", "%l:%M:%S %P %Z", {"dd/MM/yyyy", "MMMM yyyy", "dddd, d MMMM yyyy", "HH:mm", "HH:mm:ss"}},
        {"lt_LT", "%Y-%m-%d", "%Y m. %B %d d. %T", "%T", "", {"yyyy-MM-dd", "yyyy MMMM", "yyyy MMMM d, dddd", "HH:mm", "HH:mm:ss"}},
        {"bg_BG", "%e.%m.%Y", "%x (%a) %X", "%k:%M:%S", "", {"d.MM.yyyy", "MMMM yyyy", "dddd, d MMMM yyyy", "H:mm", "H:mm:ss"}},
        /* What a C library without languages says, and one that says nothing. */
        {"C", "%m/%d/%y", "%a %b %e %H:%M:%S %Y", "%H:%M:%S", "%I:%M:%S %p", {"MM/dd/yyyy", "MMMM yyyy", "dddd, MMMM d, yyyy", "HH:mm", "HH:mm:ss"}},
        {"none", "", "", "", "", {"yyyy-MM-dd", "MMMM yyyy", "dddd, d MMMM yyyy", "HH:mm", "HH:mm:ss"}},
        /* Twelve hours without am and pm cannot be told apart. */
        {"half", "%d.%m.%Y", "", "%I:%M:%S", "", {"dd.MM.yyyy", "MMMM yyyy", "dddd, d MMMM yyyy", "HH:mm", "HH:mm:ss"}},
    };
    size_t i;
    for (i = 0u; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        LnvDateRaw_ raw;
        LnvDateStyle style = *lnv_date_style_default();
        LnvStrBuf text;
        lnv_date_raw_init_(&raw, NULL);
        lnv_strbuf_init(&text, NULL);
        lnv_date_raw_set_posix_(&raw, cases[i].d, cases[i].dt, cases[i].t, cases[i].ampm);
        LNV_CHECK_OK(lnv_date_raw_finish_(&raw, &style, &text));
        (void)ds_is(style.date, cases[i].want[0], cases[i].name);
        (void)ds_is(style.month_year, cases[i].want[1], cases[i].name);
        (void)ds_is(style.full_date, cases[i].want[2], cases[i].name);
        (void)ds_is(style.time, cases[i].want[3], cases[i].name);
        (void)ds_is(style.time_seconds, cases[i].want[4], cases[i].name);
        lnv_date_raw_destroy_(&raw);
        lnv_strbuf_destroy(&text);
    }
}

/* What is missing or of no use becomes the default, list by list. */
static void test_date_style_fallbacks(void)
{
    const LnvDateStyle *def = lnv_date_style_default();
    LnvDateRaw_ raw;
    LnvDateStyle style = *def;
    LnvStrBuf text;
    uint32_t i;
    char name[LNV_DATE_STR_MAX_BYTES_ + 2u];

    lnv_date_raw_init_(&raw, NULL);
    lnv_strbuf_init(&text, NULL);
    LNV_CHECK_OK(lnv_date_raw_finish_(&raw, &style, &text));   /* nothing at all */
    LNV_CHECK_EQ_INT(style.first_day_of_week, def->first_day_of_week);
    for (i = 0u; i < LNV_DATE_STR_COUNT_; ++i) {
        LNV_CHECK(strcmp(lnv_date_style_string_(&style, i), lnv_date_style_string_(def, i)) == 0);
        LNV_CHECK(lnv_date_style_string_(&style, i) >= text.data && lnv_date_style_string_(&style, i) < text.data + text.len);
    }

    /* Months only with a day; eleven names by themselves are not enough. */
    for (i = 0u; i < 12u; ++i) {
        (void)snprintf(name, sizeof(name), "m%u", (unsigned)i);
        lnv_date_raw_set_(&raw, LNV_DATE_STR_MONTHS_IN_DATE_ + i, name, strlen(name));
        if (i != 5u) lnv_date_raw_set_(&raw, LNV_DATE_STR_MONTHS_ + i, "x", 1u);
    }
    /* Six days of the week. */
    for (i = 0u; i < 6u; ++i) lnv_date_raw_set_(&raw, LNV_DATE_STR_WEEKDAYS_ + i, "d", 1u);
    /* Only one half of the day. */
    lnv_date_raw_set_(&raw, LNV_DATE_STR_AM_, "am", 2u);
    lnv_date_raw_set_(&raw, LNV_DATE_STR_PM_, "", 0u);
    /* A date that is too short, a month with a day, seconds in the time without. */
    lnv_date_raw_set_letters_(&raw, LNV_DATE_STR_DATE_, "yyyy");
    lnv_date_raw_set_letters_(&raw, LNV_DATE_STR_MONTH_YEAR_, "d MMMM y");
    lnv_date_raw_set_letters_(&raw, LNV_DATE_STR_FULL_DATE_, "d MMMM y H");
    lnv_date_raw_set_letters_(&raw, LNV_DATE_STR_TIME_, "h:mm:ss a");
    LNV_CHECK_OK(lnv_date_raw_finish_(&raw, &style, &text));
    LNV_CHECK(strcmp(style.months[3], "m3") == 0 && strcmp(style.months_in_date[11], "m11") == 0);
    LNV_CHECK(strcmp(style.weekdays[0], "Sunday") == 0);
    LNV_CHECK(strcmp(style.am, "AM") == 0 && strcmp(style.pm, "PM") == 0);
    LNV_CHECK(strcmp(style.date, "yyyy/M/d") == 0);
    LNV_CHECK(strcmp(style.month_year, def->month_year) == 0);
    LNV_CHECK(strcmp(style.full_date, "yyyy MMMM d, dddd") == 0);   /* in the order of the date */
    LNV_CHECK(strcmp(style.time, def->time) == 0);

    /* Not UTF-8, too long, with a NUL inside: as good as none. The longest that fits stays. */
    lnv_date_raw_destroy_(&raw);
    lnv_date_raw_init_(&raw, NULL);
    memset(name, 'a', sizeof(name));
    lnv_date_raw_set_(&raw, LNV_DATE_STR_AM_, "  a.m. ", 7u);
    lnv_date_raw_set_(&raw, LNV_DATE_STR_PM_, name, LNV_DATE_STR_MAX_BYTES_);
    lnv_date_raw_set_(&raw, LNV_DATE_STR_PM_, name, LNV_DATE_STR_MAX_BYTES_ + 1u);
    lnv_date_raw_set_(&raw, LNV_DATE_STR_PM_, "\xFF", 1u);
    lnv_date_raw_set_(&raw, LNV_DATE_STR_PM_, "a\0b", 3u);
    lnv_date_raw_set_letters_(&raw, LNV_DATE_STR_TIME_, "a h:mm");
    lnv_date_raw_set_letters_(&raw, LNV_DATE_STR_FULL_DATE_, "y年M月d日");
    LNV_CHECK_OK(lnv_date_raw_finish_(&raw, &style, &text));
    LNV_CHECK(strcmp(style.am, "a.m.") == 0);
    LNV_CHECK(strlen(style.pm) == LNV_DATE_STR_MAX_BYTES_ && strspn(style.pm, "a") == LNV_DATE_STR_MAX_BYTES_);
    (void)ds_is(style.time, "tt h:mm", "time");
    (void)ds_is(style.time_seconds, "tt h:mm:ss", "seconds made from the time");
    (void)ds_is(style.full_date, "yyyy年M月d日 dddd", "the day of the week at the end");

    lnv_date_raw_destroy_(&raw);
    lnv_strbuf_destroy(&text);
}

static void test_date_style_locale_names(void)
{
    static const struct { const char *language, *lc_time, *want; } cases[] = {
        {"de-DE", "", "de_DE"},      {"de", "", "de_DE"},             {"de", "de_AT.UTF-8", "de_AT"}, {"de-DE", "de_AT.UTF-8", "de_DE"},
        {"de", "den_XX", "de_DE"},   {"en", "", "en_US"},             {"en", "en_GB@euro", "en_GB"},  {"EN-gb", "", "en_GB"},
        {"zh", "", "zh_CN"},         {"zh-Hans", "", "zh_CN"},        {"zh-Hant", "", "zh_TW"},       {"zh-Hant-HK", "", "zh_HK"},
        {"zh-Hant", "zh_CN.UTF-8", "zh_TW"}, {"sr-Latn-RS", "", "sr_RS@latin"}, {"sr", "", "sr_RS"},   {"pt", "", "pt_BR"},
        {"es-419", "", "es_419"},    {"fil-PH", "", "fil_PH"},        {"ca-valencia", "", "ca_ES"},   {"th-TH-u-ca-buddhist", "", "th_TH"},
        {"zz", "", "zz_ZZ"},         {"a", "", NULL},                 {"abcd", "", NULL},
    };
    size_t i;
    for (i = 0u; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        char out[32] = "?";
        const bool ok = lnv_locale_posix_base_(cases[i].language, cases[i].lc_time, out, sizeof(out));
        if (ok != (cases[i].want != NULL) || (ok && strcmp(out, cases[i].want) != 0)) {
            lnv_test_failf(__FILE__, __LINE__, "%s gives \"%s\"", cases[i].language, ok ? out : "nothing");
        }
    }
    {
        char out[6];
        LNV_CHECK(lnv_locale_posix_base_("de-DE", "", out, 6u));
        LNV_CHECK(!lnv_locale_posix_base_("de-DE", "", out, 5u));
    }
}

/* ---- The system itself ------------------------------------------------------------------------ */

typedef struct DsPlatform {
    LnvTrackingAllocator tr;
    LnvContext *ctx;
    LnvPlatform *p;
} DsPlatform;

static bool ds_open(DsPlatform *f)
{
    LnvContextDesc cd = lnv_context_desc_default();
    LnvPlatformDesc pd = lnv_platform_desc_default();
    memset(f, 0, sizeof(*f));
    lnv_tracking_allocator_init(&f->tr, lnv_default_allocator());
    cd.allocator = &f->tr.iface;
    cd.flags = LNV_CONTEXT_CHECK_THREAD;
    pd.backend = LNV_PLATFORM_BACKEND_HOST;   /* asks the same system as the others, and needs no display */
    if (lnv_context_create(&cd, &f->ctx) != LNV_OK || lnv_platform_create(f->ctx, &pd, &f->p) != LNV_OK) {
        lnv_test_fail(__FILE__, __LINE__, "platform");
        return false;
    }
    return true;
}

static void ds_close(DsPlatform *f)
{
    LnvAllocStats st;
    lnv_platform_destroy(f->p);
    lnv_context_destroy(f->ctx);
    lnv_tracking_allocator_stats(&f->tr, &st);
    LNV_CHECK_EQ_INT(st.live_count, 0);
    lnv_tracking_allocator_destroy(&f->tr);
}

/* Every string is there and of use, and a day in the Gregorian calendar is written with its own numbers. */
static void ds_check_sense(const char *language, const LnvDateStyle *s)
{
    LnvDateTime v;
    char text[512];
    uint32_t i, k;
    memset(&v, 0, sizeof(v));
    v.date.year = 2026;
    v.date.month = 12u;
    v.date.day = 25u;
    v.time.hour = 21u;
    v.time.minute = 34u;
    v.time.second = 56u;
    LNV_CHECK(s->first_day_of_week <= LNV_WEEKDAY_SATURDAY);
    for (i = 0u; i < LNV_DATE_STR_COUNT_; ++i) {
        const char *str = lnv_date_style_string_(s, i);
        if (str == NULL || str[0] == '\0' || !lnv_date_style_string_ok_(i, str)) lnv_test_failf(__FILE__, __LINE__, "%s: string %u is \"%s\"", language, (unsigned)i, str);
    }
    for (i = 0u; i < 12u; ++i) {
        for (k = 0u; k < i; ++k) {
            if (strcmp(s->months[i], s->months[k]) == 0) lnv_test_failf(__FILE__, __LINE__, "%s: months %u and %u are both \"%s\"", language, (unsigned)i, (unsigned)k, s->months[i]);
        }
    }
    for (i = 0u; i < 7u; ++i) {
        for (k = 0u; k < i; ++k) {
            if (strcmp(s->weekdays[i], s->weekdays[k]) == 0) lnv_test_failf(__FILE__, __LINE__, "%s: days %u and %u are both \"%s\"", language, (unsigned)i, (unsigned)k, s->weekdays[i]);
        }
    }
    LNV_CHECK(strcmp(s->am, s->pm) != 0);
    LNV_CHECK_OK(lnv_date_time_format(v, s->date, s, text, sizeof(text), NULL));
    if (strstr(text, "2026") == NULL || strstr(text, "12") == NULL || strstr(text, "25") == NULL) lnv_test_failf(__FILE__, __LINE__, "%s: date \"%s\"", language, text);
    LNV_CHECK_OK(lnv_date_time_format(v, s->full_date, s, text, sizeof(text), NULL));
    if (strstr(text, "2026") == NULL || strstr(text, "25") == NULL || strstr(text, s->weekdays[LNV_WEEKDAY_FRIDAY]) == NULL) {
        lnv_test_failf(__FILE__, __LINE__, "%s: full date \"%s\"", language, text);
    }
    LNV_CHECK_OK(lnv_date_time_format(v, s->month_year, s, text, sizeof(text), NULL));
    if (strstr(text, "2026") == NULL) lnv_test_failf(__FILE__, __LINE__, "%s: month \"%s\"", language, text);
    LNV_CHECK_OK(lnv_date_time_format(v, s->time_seconds, s, text, sizeof(text), NULL));
    if (strstr(text, "34") == NULL || strstr(text, "56") == NULL) lnv_test_failf(__FILE__, __LINE__, "%s: time \"%s\"", language, text);
}

static void test_date_style_system(void)
{
    static const char *const languages[] = {
        "en-US", "en-GB", "zh-CN", "zh-TW", "ja-JP", "ko-KR", "de-DE", "fr-FR", "pl-PL", "ru-RU", "cs-CZ", "ar-SA", "ar-EG", "fa-IR",
        "he-IL", "th-TH", "hi-IN", "sv-SE", "hu-HU", "tr-TR", "es-ES", "pt-BR", "vi-VN", "lt-LT", "bg-BG", "de", "zh-Hans", "zh-Hant",
    };
    DsPlatform f;
    LnvStrBuf text;
    LnvDateStyle style;
    size_t i, known = 0u;
    LnvResult r;
    if (!ds_open(&f)) return;
    lnv_strbuf_init(&text, NULL);
    for (i = 0u; i < sizeof(languages) / sizeof(languages[0]); ++i) {
        memset(&style, 0xEE, sizeof(style));
        style.size = (uint32_t)sizeof(style);
        r = lnv_platform_date_style(f.p, languages[i], &style, &text);
        if (r == LNV_OK) ++known;
        else if (r != LNV_ERR_NOT_FOUND && r != LNV_ERR_UNSUPPORTED) lnv_test_failf(__FILE__, __LINE__, "%s: %d", languages[i], (int)r);
        if (r != LNV_OK) LNV_CHECK(strcmp(style.date, "yyyy-MM-dd") == 0 && strcmp(style.months[0], "January") == 0);
        ds_check_sense(languages[i], &style);
        if (r == LNV_OK && strcmp(languages[i], "de-DE") == 0) LNV_CHECK(strcmp(style.months[4], "Mai") == 0 && style.first_day_of_week == LNV_WEEKDAY_MONDAY);
        if (r == LNV_OK && strcmp(languages[i], "pl-PL") == 0) LNV_CHECK(strcmp(style.months[1], "luty") == 0 && strcmp(style.months_in_date[1], "lutego") == 0);
        if (r == LNV_OK && strcmp(languages[i], "en-US") == 0) LNV_CHECK(strcmp(style.months[4], "May") == 0 && style.first_day_of_week == LNV_WEEKDAY_SUNDAY);
    }
    style.size = (uint32_t)sizeof(style);
    r = lnv_platform_date_style(f.p, NULL, &style, &text);   /* the settings of the user */
    LNV_CHECK(r == LNV_OK || r == LNV_ERR_NOT_FOUND || r == LNV_ERR_UNSUPPORTED);
    ds_check_sense("the user", &style);
#if defined(LNV_PLATFORM_WINDOWS) || defined(LNV_PLATFORM_APPLE)
    LNV_CHECK_EQ_INT(known, sizeof(languages) / sizeof(languages[0]));   /* these systems have all of them */
#elif defined(__ANDROID__)
    LNV_CHECK_EQ_INT(known, 0);                                          /* the host backend has no Java */
    LNV_CHECK_EQ_INT(r, LNV_ERR_UNSUPPORTED);
#else
    printf("  %u of %u languages are installed\n", (unsigned)known, (unsigned)(sizeof(languages) / sizeof(languages[0])));
#endif
#if !defined(__ANDROID__)
    for (i = 0u; i < 2u; ++i) {   /* Windows, ICU and Apple answer for a language that they do not have with another one */
        r = lnv_platform_date_style(f.p, i == 0u ? "zz-ZZ" : "zz", &style, &text);
        LNV_CHECK_EQ_INT(r, LNV_ERR_NOT_FOUND);
        LNV_CHECK(strcmp(style.date, "yyyy-MM-dd") == 0 && strcmp(style.months[0], "January") == 0);
    }
#endif
#if defined(LNV_PLATFORM_APPLE)
    r = lnv_platform_date_style(f.p, "und", &style, &text);
    LNV_CHECK_EQ_INT(r, LNV_ERR_NOT_FOUND);
    LNV_CHECK(strcmp(style.date, "yyyy-MM-dd") == 0 && strcmp(style.months[0], "January") == 0);
#endif
#if defined(LNV_PLATFORM_WINDOWS)
    LNV_CHECK_OK(lnv_platform_date_style(f.p, "de-JP", &style, &text));   /* a known language where it is not at home */
    LNV_CHECK(strcmp(style.months[4], "Mai") == 0);
#endif
    lnv_strbuf_destroy(&text);
    ds_close(&f);
}

#if defined(__linux__) && !defined(__ANDROID__)
/* The variables that say which language the user has. "C" is English and no error. */
static void test_date_style_environment(void)
{
    static const char *const vars[3] = {"LC_ALL", "LC_TIME", "LANG"};
    static const struct { const char *value[3]; LnvResult want; } cases[] = {
        {{NULL, NULL, NULL}, LNV_OK},      {{"C", "zz_ZZ.UTF-8", "zz_ZZ.UTF-8"}, LNV_OK}, {{"", "POSIX", "zz_ZZ.UTF-8"}, LNV_OK},
        {{"", "", "C.UTF-8"}, LNV_OK},     {{"zz_ZZ.UTF-8", "C", "C"}, LNV_ERR_NOT_FOUND}, {{NULL, "zz_ZZ", "C"}, LNV_ERR_NOT_FOUND},
        {{NULL, NULL, "zz_ZZ@latin"}, LNV_ERR_NOT_FOUND},
    };
    char saved[3][256];
    bool had[3];
    DsPlatform f;
    LnvStrBuf text;
    LnvDateStyle style;
    size_t i, k;
    if (!ds_open(&f)) return;
    lnv_strbuf_init(&text, NULL);
    for (k = 0u; k < 3u; ++k) {
        const char *v = getenv(vars[k]);
        had[k] = v != NULL;
        (void)snprintf(saved[k], sizeof(saved[k]), "%s", v != NULL ? v : "");
    }
    for (i = 0u; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        for (k = 0u; k < 3u; ++k) {
            if (cases[i].value[k] != NULL) (void)setenv(vars[k], cases[i].value[k], 1);
            else (void)unsetenv(vars[k]);
        }
        style.size = (uint32_t)sizeof(style);
        LNV_CHECK_EQ_INT(lnv_platform_date_style(f.p, NULL, &style, &text), cases[i].want);
        LNV_CHECK(strcmp(style.date, "yyyy-MM-dd") == 0);
    }
    for (k = 0u; k < 3u; ++k) {
        if (had[k]) (void)setenv(vars[k], saved[k], 1);
        else (void)unsetenv(vars[k]);
    }
    lnv_strbuf_destroy(&text);
    ds_close(&f);
}
#endif

typedef struct DsThread {
    LnvPlatform *p;
    LnvResult r;
} DsThread;

static void ds_other_thread(void *arg)
{
    DsThread *t = (DsThread *)arg;
    LnvDateStyle style = *lnv_date_style_default();
    LnvStrBuf text;
    lnv_strbuf_init(&text, NULL);
    t->r = lnv_platform_date_style(t->p, NULL, &style, &text);
    lnv_strbuf_destroy(&text);
}

static void test_date_style_errors(void)
{
    static const char *const bad[] = {
        "", "-", "-de", "de-", "en--US", "123", "a", "de_DE", "de DE", "de/DE", "de.UTF-8", "d\xC3\xA9",
        "1234567890", "en-123456789", "x-private",
    };
    DsPlatform f;
    LnvStrBuf text;
    LnvDateStyle style = *lnv_date_style_default(), before;
    char tag[LNV_LOCALE_TAG_MAX_LEN + 1u];
    size_t i;
    int64_t n;
    bool done = false;
    if (!ds_open(&f)) return;
    lnv_strbuf_init(&text, &f.tr.iface);
    LNV_CHECK_OK(lnv_strbuf_append_cstr(&text, "keep"));
    before = style;
    for (i = 0u; i < sizeof(bad) / sizeof(bad[0]); ++i) LNV_CHECK_EQ_INT(lnv_platform_date_style(f.p, bad[i], &style, &text), LNV_ERR_INVALID_ARGUMENT);
    memset(tag, 'a', sizeof(tag));
    tag[LNV_LOCALE_TAG_MAX_LEN] = '\0';
    LNV_CHECK_EQ_INT(lnv_platform_date_style(f.p, tag, &style, &text), LNV_ERR_INVALID_ARGUMENT);
    style.size = (uint32_t)offsetof(LnvDateStyle, time_seconds);
    LNV_CHECK_EQ_INT(lnv_platform_date_style(f.p, NULL, &style, &text), LNV_ERR_INVALID_ARGUMENT);
    style.size = 0u;
    LNV_CHECK_EQ_INT(lnv_platform_date_style(f.p, NULL, &style, &text), LNV_ERR_INVALID_ARGUMENT);
    style.size = before.size;
    LNV_CHECK(memcmp(&style, &before, sizeof(style)) == 0 && strcmp(lnv_strbuf_cstr(&text), "keep") == 0);
    {
        DsThread t;
        LnvThread *thread = NULL;
        t.p = f.p;
        t.r = LNV_OK;
        LNV_CHECK_OK(lnv_thread_create(NULL, ds_other_thread, &t, "date-style", &thread));
        if (thread != NULL) lnv_thread_join(thread);
        LNV_CHECK_EQ_INT(t.r, LNV_ERR_WRONG_THREAD);
    }
    /* Out of memory at every allocation in turn: the outputs stay. */
    for (n = 0; n < 64 && !done; ++n) {
        LnvResult r;
        lnv_tracking_allocator_fail_after(&f.tr, n);
        r = lnv_platform_date_style(f.p, "de-DE", &style, &text);
        lnv_tracking_allocator_fail_after(&f.tr, -1);
        done = r != LNV_ERR_OUT_OF_MEMORY;
        if (!done) LNV_CHECK(memcmp(&style, &before, sizeof(style)) == 0 && strcmp(lnv_strbuf_cstr(&text), "keep") == 0);
    }
    LNV_CHECK(done && n > 1 && strcmp(lnv_strbuf_cstr(&text), "keep") != 0);
    ds_check_sense("de-DE", &style);
    lnv_strbuf_destroy(&text);
    ds_close(&f);
}

LNV_TEST_SUITE(platform_date_style) = {
    {"platform.date_style.letters", test_date_style_letters},
    {"platform.date_style.strftime", test_date_style_strftime},
    {"platform.date_style.posix", test_date_style_posix},
    {"platform.date_style.fallbacks", test_date_style_fallbacks},
    {"platform.date_style.locale_names", test_date_style_locale_names},
    {"platform.date_style.system", test_date_style_system},
#if defined(__linux__) && !defined(__ANDROID__)
    {"platform.date_style.environment", test_date_style_environment},
#endif
    {"platform.date_style.errors", test_date_style_errors},
};
LNV_TEST_SUITE_COUNT(platform_date_style);
