/*
 * Lunivect Platform - how the systems write dates (RFC-0041 section 4).
 * SPDX-License-Identifier: MIT
 *
 * Every system has the names of the months and patterns of its own kind; this file turns them into an LnvDateStyle, always in
 * the Gregorian calendar. The queries at the end need no backend, only Android asks through Java. Nothing here is referenced
 * by the rest of Platform: a program that never calls lnv_platform_date_style does not contain it.
 */
#if defined(__linux__) && !defined(_GNU_SOURCE)
#  define _GNU_SOURCE 1 /* locale_t, _NL_TIME_FIRST_WEEKDAY */
#endif
#include "platform_internal.h"
#include "date_style.h"

#include <string.h>

/* ==== Writing a pattern ================================================================ */

static void lnv_dpat_begin_(LnvDatePat_ *p)
{
    memset(p, 0, sizeof(*p));
}

static void lnv_dpat_put_(LnvDatePat_ *p, const char *s, size_t n)
{
    if (n > LNV_DATE_STR_MAX_BYTES_ - p->len) {
        p->bad = true;
        return;
    }
    memcpy(p->text + p->len, s, n);
    p->len += (uint32_t)n;
}

static void lnv_dpat_unquote_(LnvDatePat_ *p)
{
    if (p->quoted) lnv_dpat_put_(p, "'", 1u);
    p->quoted = false;
}

/* One space is enough, and none at the start. */
static void lnv_dpat_space_(LnvDatePat_ *p)
{
    lnv_dpat_unquote_(p);
    if (p->len > 0u && p->text[p->len - 1u] != ' ') lnv_dpat_put_(p, " ", 1u);
}

static void lnv_dpat_token_(LnvDatePat_ *p, const char *token)
{
    lnv_dpat_unquote_(p);
    if (p->len > 0u && p->text[p->len - 1u] == token[0]) lnv_dpat_space_(p);   /* "d" and "dddd" must not grow together */
    lnv_dpat_put_(p, token, strlen(token));
}

/* The length of an invisible character that only turns the direction of the text, or 0. A control lays out a date by itself. */
static size_t lnv_dpat_mark_(const char *s)
{
    const unsigned char *u = (const unsigned char *)s;
    if (u[0] == 0xD8u && u[1] == 0x9Cu) return 2u;                                              /* U+061C */
    if (u[0] != 0xE2u) return 0u;
    if (u[1] == 0x80u && ((u[2] >= 0x8Eu && u[2] <= 0x8Fu) || (u[2] >= 0xAAu && u[2] <= 0xAEu))) return 3u;   /* U+200E, 200F, 202A..202E */
    return u[1] == 0x81u && u[2] >= 0xA6u && u[2] <= 0xA9u ? 3u : 0u;                           /* U+2066..2069 */
}

/* The character at `*s` as text; `*s` moves behind it. */
static void lnv_dpat_text_(LnvDatePat_ *p, const char **s)
{
    const unsigned char *u = (const unsigned char *)*s;
    const char c = **s;
    size_t n = lnv_dpat_mark_(*s);
    if (n > 0u) {
        *s += n;
    } else if (c == ' ' || (u[0] == 0xC2u && u[1] == 0xA0u) || (u[0] == 0xE2u && u[1] == 0x80u && u[2] == 0xAFu)) {   /* U+00A0, U+202F */
        *s += c == ' ' ? 1 : u[0] == 0xC2u ? 2 : 3;
        lnv_dpat_space_(p);
    } else if (c == '\'') {
        lnv_dpat_put_(p, "''", 2u);
        ++*s;
    } else if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')) {
        if (!p->quoted) lnv_dpat_put_(p, "'", 1u);
        p->quoted = true;
        lnv_dpat_put_(p, (*s)++, 1u);
    } else {
        lnv_dpat_unquote_(p);
        for (n = 1u; ((unsigned char)(*s)[n] & 0xC0u) == 0x80u; ++n) {}
        lnv_dpat_put_(p, *s, n);
        *s += n;
    }
}

static void lnv_dpat_end_(LnvDatePat_ *p)
{
    lnv_dpat_unquote_(p);
    while (p->len > 0u && p->text[p->len - 1u] == ' ') --p->len;
    if (p->bad) p->len = 0u;
    p->text[p->len] = '\0';
}

void lnv_date_pat_from_letters_(LnvDatePat_ *out, const char *text)
{
    bool quoted = false;
    lnv_dpat_begin_(out);
    while (*text != '\0') {
        const char c = *text;
        const char *token = "";
        size_t n = 1u;
        if (c == '\'' && text[1] == '\'') {
            ++text;
            lnv_dpat_text_(out, &text);
            continue;
        }
        if (c == '\'') {
            quoted = !quoted;
            ++text;
            continue;
        }
        if (quoted || !((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'))) {
            lnv_dpat_text_(out, &text);
            continue;
        }
        while (text[n] == c) ++n;
        text += n;
        switch (c) {
        case 'y': case 'u': case 'r': token = "yyyy"; break;
        case 'M': case 'L': token = n == 1u ? "M" : n == 2u ? "MM" : "MMMM"; break;
        case 'd': token = n == 1u ? "d" : n == 2u ? "dd" : "dddd"; break;     /* Windows: ddd and dddd are the day of the week */
        case 'E': case 'e': case 'c': token = "dddd"; break;
        case 'H': case 'k': token = n == 1u ? "H" : "HH"; break;
        case 'h': case 'K': token = n == 1u ? "h" : "hh"; break;
        case 'm': token = "mm"; break;
        case 's': token = "ss"; break;
        case 't': case 'a': case 'b': case 'B': token = "tt"; break;
        default: break;                                                       /* an era, a time zone: left out */
        }
        if (token[0] != '\0') lnv_dpat_token_(out, token);
    }
    lnv_dpat_end_(out);
}

static void lnv_dpat_strftime_(LnvDatePat_ *out, const char *text, bool nested)
{
    while (*text != '\0') {
        const char *token = "";
        bool short_form = false;
        if (*text != '%') {
            if (*text == '\t' || *text == '\n') {
                lnv_dpat_space_(out);
                ++text;
            } else {
                lnv_dpat_text_(out, &text);
            }
            continue;
        }
        for (++text; *text != '\0' && strchr("-_0^#EO", *text) != NULL; ++text) {
            if (*text == '-') short_form = true;
        }
        switch (*text) {
        case 'Y': case 'y': case 'G': case 'g': token = "yyyy"; break;       /* %Ey counts years in another calendar */
        case 'm': token = short_form ? "M" : "MM"; break;
        case 'B': case 'b': case 'h': token = "MMMM"; break;
        case 'd': token = short_form ? "d" : "dd"; break;
        case 'e': token = "d"; break;
        case 'A': case 'a': token = "dddd"; break;
        case 'H': token = short_form ? "H" : "HH"; break;
        case 'k': token = "H"; break;
        case 'I': token = short_form ? "h" : "hh"; break;
        case 'l': token = "h"; break;
        case 'M': token = "mm"; break;
        case 'S': token = "ss"; break;
        case 'p': case 'P': token = "tt"; break;
        case 'n': case 't': lnv_dpat_space_(out); break;
        case '%': lnv_dpat_put_(out, "%", 1u); break;
        case 'T': if (!nested) lnv_dpat_strftime_(out, "%H:%M:%S", true); break;
        case 'R': if (!nested) lnv_dpat_strftime_(out, "%H:%M", true); break;
        case 'r': if (!nested) lnv_dpat_strftime_(out, "%I:%M:%S %p", true); break;
        case 'D': if (!nested) lnv_dpat_strftime_(out, "%m/%d/%y", true); break;
        case 'F': if (!nested) lnv_dpat_strftime_(out, "%Y-%m-%d", true); break;
        default: break;
        }
        if (*text != '\0') ++text;
        if (token[0] != '\0') lnv_dpat_token_(out, token);
    }
}

void lnv_date_pat_from_strftime_(LnvDatePat_ *out, const char *text)
{
    lnv_dpat_begin_(out);
    lnv_dpat_strftime_(out, text, false);
    lnv_dpat_end_(out);
}

/* ==== What a pattern has ================================================================ */

typedef enum LnvDateOrder_ { LNV_DATE_ORDER_NONE_ = 0, LNV_DATE_ORDER_DMY_, LNV_DATE_ORDER_MDY_, LNV_DATE_ORDER_YMD_ } LnvDateOrder_;

static LnvDateOrder_ lnv_dpat_order_(const char *pattern)
{
    LnvDatePattern_ p;
    LnvStr text;
    LnvDateToken_ token;
    p.at = pattern;
    p.quoted = false;
    while ((token = lnv_date_pattern_next_(&p, &text)) > LNV_DATE_TOKEN_BAD_) {
        if (token == LNV_DATE_TOKEN_YEAR_) return LNV_DATE_ORDER_YMD_;
        if (token == LNV_DATE_TOKEN_MONTH_ || token == LNV_DATE_TOKEN_MONTH_NAME_) return LNV_DATE_ORDER_MDY_;
        if (token == LNV_DATE_TOKEN_DAY_) return LNV_DATE_ORDER_DMY_;
    }
    return LNV_DATE_ORDER_NONE_;
}

/* A pattern made from another: without seconds, with seconds, with the clock of 24 hours, or with short numbers up to the day. */
typedef enum LnvDateEdit_ { LNV_DATE_EDIT_CUT_SECONDS_, LNV_DATE_EDIT_ADD_SECONDS_, LNV_DATE_EDIT_24_HOURS_, LNV_DATE_EDIT_SHORT_, LNV_DATE_EDIT_CUT_DAY_ } LnvDateEdit_;

static void lnv_dpat_edit_(LnvDatePat_ *out, const char *pattern, LnvDateEdit_ edit)
{
    LnvDatePattern_ p;
    LnvStr text;
    LnvDateToken_ token;
    bool skip_text = false;
    p.at = pattern;
    p.quoted = false;
    lnv_dpat_begin_(out);
    while ((token = lnv_date_pattern_next_(&p, &text)) > LNV_DATE_TOKEN_BAD_) {
        char copy[8];
        if (token == LNV_DATE_TOKEN_TEXT_) {
            const char *s = text.ptr;
            while (!skip_text && s < text.ptr + text.len) lnv_dpat_text_(out, &s);
            continue;
        }
        skip_text = false;
        memcpy(copy, text.ptr, text.len);   /* at most four letters */
        copy[text.len] = '\0';
        if (edit == LNV_DATE_EDIT_CUT_DAY_ && token == LNV_DATE_TOKEN_DAY_) break;
        if (edit == LNV_DATE_EDIT_CUT_SECONDS_ && token == LNV_DATE_TOKEN_SECOND_) {
            /* "mm:ss": the sign before it goes too. "mm分ss秒": the word behind it. */
            lnv_dpat_unquote_(out);
            if (out->len > 0u && (out->text[out->len - 1u] == ':' || out->text[out->len - 1u] == '.')) --out->len;
            else skip_text = true;
            continue;
        }
        if (edit == LNV_DATE_EDIT_24_HOURS_ && token == LNV_DATE_TOKEN_HOUR12_) memset(copy, 'H', text.len);
        if (edit == LNV_DATE_EDIT_SHORT_ && (token == LNV_DATE_TOKEN_MONTH_ || token == LNV_DATE_TOKEN_DAY_)) copy[1] = '\0';
        lnv_dpat_token_(out, copy);
        if (edit == LNV_DATE_EDIT_ADD_SECONDS_ && token == LNV_DATE_TOKEN_MINUTE_) lnv_dpat_put_(out, ":ss", 3u);
    }
    lnv_dpat_end_(out);
}

static const char *lnv_dpat_full_(LnvDateOrder_ order)
{
    return order == LNV_DATE_ORDER_YMD_ ? "yyyy MMMM d, dddd" : order == LNV_DATE_ORDER_MDY_ ? "dddd, MMMM d, yyyy" : "dddd, d MMMM yyyy";
}

static const char *lnv_dpat_numbers_(LnvDateOrder_ order)
{
    return order == LNV_DATE_ORDER_YMD_ ? "yyyy/M/d" : order == LNV_DATE_ORDER_MDY_ ? "M/d/yyyy" : "d/M/yyyy";
}

/* ==== Collecting ======================================================================== */

void lnv_date_raw_init_(LnvDateRaw_ *raw, const LnvAllocator *allocator)
{
    memset(raw, 0, sizeof(*raw));
    lnv_strbuf_init(&raw->text, allocator);
    raw->first_day_of_week = LNV_WEEKDAY_MONDAY;
    raw->result = LNV_OK;
}

void lnv_date_raw_destroy_(LnvDateRaw_ *raw)
{
    lnv_strbuf_destroy(&raw->text);
}

void lnv_date_raw_set_(LnvDateRaw_ *raw, uint32_t index, const char *text, size_t len)
{
    const size_t at = raw->text.len;
    while (len > 0u && text[0] == ' ') { ++text; --len; }
    while (len > 0u && text[len - 1u] == ' ') --len;
    if (raw->result != LNV_OK || len == 0u || len > LNV_DATE_STR_MAX_BYTES_ || memchr(text, '\0', len) != NULL || !lnv_utf8_validate(text, len, NULL)) return;
    raw->result = lnv_strbuf_append(&raw->text, lnv_str_make(text, len));
    if (raw->result == LNV_OK) raw->result = lnv_strbuf_append_char(&raw->text, '\0');
    if (raw->result == LNV_OK) raw->at[index] = at + 1u;
}

void lnv_date_raw_set_utf16_(LnvDateRaw_ *raw, uint32_t index, const uint16_t *text, size_t len)
{
    char utf8[LNV_DATE_STR_MAX_BYTES_];
    size_t n = 0u;
    if (lnv_utf16_to_utf8(text, len, utf8, sizeof(utf8), &n) == LNV_OK) lnv_date_raw_set_(raw, index, utf8, n);
}

void lnv_date_raw_set_letters_(LnvDateRaw_ *raw, uint32_t index, const char *text)
{
    LnvDatePat_ p;
    lnv_date_pat_from_letters_(&p, text);
    lnv_date_raw_set_(raw, index, p.text, p.len);
}

void lnv_date_raw_set_posix_(LnvDateRaw_ *raw, const char *d_fmt, const char *d_t_fmt, const char *t_fmt, const char *t_fmt_ampm)
{
    LnvDatePat_ date, other;
    LnvDateOrder_ order;
    bool words = false;
    uint32_t i;

    lnv_date_pat_from_strftime_(&other, strcmp(t_fmt, "%r") == 0 && t_fmt_ampm[0] != '\0' ? t_fmt_ampm : t_fmt);
    lnv_date_raw_set_(raw, LNV_DATE_STR_TIME_SECONDS_, other.text, other.len);

    lnv_date_pat_from_strftime_(&date, d_fmt);
    lnv_date_raw_set_(raw, LNV_DATE_STR_DATE_, date.text, date.len);
    for (i = 0u; i < date.len; ++i) words = words || (unsigned char)date.text[i] >= 0x80u;
    if (words && (lnv_date_pattern_parts_(date.text) & LNV_DATE_HAS_(MONTH)) != 0u) {   /* "yyyy年MM月dd日" is made of words already */
        lnv_dpat_edit_(&other, date.text, LNV_DATE_EDIT_SHORT_);
        lnv_date_raw_set_(raw, LNV_DATE_STR_FULL_DATE_, other.text, other.len);
        lnv_dpat_edit_(&date, other.text, LNV_DATE_EDIT_CUT_DAY_);
        lnv_date_raw_set_(raw, LNV_DATE_STR_MONTH_YEAR_, date.text, date.len);
        return;
    }
    /* With names, many languages have another order than with numbers: Sweden writes 2026-12-25, but fre 25 dec 2026. Not so the
     * United States, whose D_T_FMT has the day first. */
    order = lnv_dpat_order_(date.text);
    lnv_date_pat_from_strftime_(&other, d_t_fmt);
    if (order != LNV_DATE_ORDER_MDY_ && (lnv_date_pattern_parts_(other.text) & LNV_DATE_HAS_(MONTH_NAME)) != 0u) order = lnv_dpat_order_(other.text);
    lnv_date_raw_set_(raw, LNV_DATE_STR_FULL_DATE_, lnv_dpat_full_(order), strlen(lnv_dpat_full_(order)));
    if (order == LNV_DATE_ORDER_YMD_) lnv_date_raw_set_(raw, LNV_DATE_STR_MONTH_YEAR_, "yyyy MMMM", 9u);
}

/* ==== Putting together ================================================================== */

static const char *lnv_dsraw_get_(const LnvDateRaw_ *raw, uint32_t index)
{
    return raw->at[index] != 0u ? raw->text.data + (raw->at[index] - 1u) : NULL;
}

/* `count` strings from `first` on, from the system if it has all of them; else those from `other` on, else the default. */
static void lnv_dsraw_list_(const LnvDateRaw_ *raw, const char *out[LNV_DATE_STR_COUNT_], uint32_t first, uint32_t count, uint32_t other)
{
    const uint32_t from[2] = {first, other};
    uint32_t k, i;
    for (k = 0u; k < 2u; ++k) {
        bool all = true;
        for (i = 0u; i < count; ++i) all = all && lnv_dsraw_get_(raw, from[k] + i) != NULL;
        if (!all) continue;
        for (i = 0u; i < count; ++i) out[first + i] = lnv_dsraw_get_(raw, from[k] + i);
        return;
    }
}

static void lnv_dsraw_time_(const LnvDateRaw_ *raw, const char *out[LNV_DATE_STR_COUNT_], uint32_t index, uint32_t other, LnvDateEdit_ edit, LnvDatePat_ *p)
{
    const char *s = lnv_dsraw_get_(raw, index);
    if (s == NULL && lnv_dsraw_get_(raw, other) != NULL) {
        lnv_dpat_edit_(p, lnv_dsraw_get_(raw, other), edit);
        s = p->text;
    }
    if (s == NULL) return;
    if ((lnv_date_pattern_parts_(s) & (LNV_DATE_HAS_(HOUR12) | LNV_DATE_HAS_(AM_PM))) == LNV_DATE_HAS_(HOUR12)) {
        LnvDatePat_ copy = *p;
        lnv_dpat_edit_(p, s == p->text ? copy.text : s, LNV_DATE_EDIT_24_HOURS_);   /* 1 to 12 alone does not say which half */
        s = p->text;
    }
    if (lnv_date_style_string_ok_(index, s)) out[index] = s;
}

LnvResult lnv_date_raw_finish_(LnvDateRaw_ *raw, LnvDateStyle *out_style, LnvStrBuf *out_text)
{
    const char *s[LNV_DATE_STR_COUNT_];
    size_t at[LNV_DATE_STR_COUNT_];
    LnvDatePat_ time, time_seconds;
    char full[LNV_DATE_STR_MAX_BYTES_ + 8u];
    LnvDateOrder_ order;
    LnvStrBuf text;
    LnvDateStyle style;
    LnvResult r = raw->result;
    uint32_t i;
    if (r != LNV_OK) return r;
    for (i = 0u; i < LNV_DATE_STR_COUNT_; ++i) s[i] = lnv_date_style_string_(lnv_date_style_default(), i);

    lnv_dsraw_list_(raw, s, LNV_DATE_STR_MONTHS_, 12u, LNV_DATE_STR_MONTHS_IN_DATE_);
    lnv_dsraw_list_(raw, s, LNV_DATE_STR_MONTHS_IN_DATE_, 12u, LNV_DATE_STR_MONTHS_);
    lnv_dsraw_list_(raw, s, LNV_DATE_STR_WEEKDAYS_, 7u, LNV_DATE_STR_WEEKDAYS_);
    lnv_dsraw_list_(raw, s, LNV_DATE_STR_WEEKDAYS_SHORT_, 7u, LNV_DATE_STR_WEEKDAYS_SHORT_);
    lnv_dsraw_list_(raw, s, LNV_DATE_STR_AM_, 2u, LNV_DATE_STR_AM_);

    order = lnv_dsraw_get_(raw, LNV_DATE_STR_DATE_) != NULL ? lnv_dpat_order_(lnv_dsraw_get_(raw, LNV_DATE_STR_DATE_)) : LNV_DATE_ORDER_NONE_;
    if (lnv_date_style_string_ok_(LNV_DATE_STR_DATE_, lnv_dsraw_get_(raw, LNV_DATE_STR_DATE_))) s[LNV_DATE_STR_DATE_] = lnv_dsraw_get_(raw, LNV_DATE_STR_DATE_);
    else if (order != LNV_DATE_ORDER_NONE_) s[LNV_DATE_STR_DATE_] = lnv_dpat_numbers_(order);   /* it has names in it */
    if (lnv_date_style_string_ok_(LNV_DATE_STR_MONTH_YEAR_, lnv_dsraw_get_(raw, LNV_DATE_STR_MONTH_YEAR_))) {
        s[LNV_DATE_STR_MONTH_YEAR_] = lnv_dsraw_get_(raw, LNV_DATE_STR_MONTH_YEAR_);
    }
    s[LNV_DATE_STR_FULL_DATE_] = lnv_dpat_full_(order);
    if (lnv_dsraw_get_(raw, LNV_DATE_STR_FULL_DATE_) != NULL) {
        const char *given = lnv_dsraw_get_(raw, LNV_DATE_STR_FULL_DATE_);
        const size_t len = strlen(given);
        memcpy(full, given, len + 1u);
        if (len > 0u && (lnv_date_pattern_parts_(full) & LNV_DATE_HAS_(WEEKDAY)) == 0u) memcpy(full + len, " dddd", 6u);   /* most have it, not all */
        if (lnv_date_style_string_ok_(LNV_DATE_STR_FULL_DATE_, full)) s[LNV_DATE_STR_FULL_DATE_] = full;
    }
    lnv_dpat_begin_(&time);
    lnv_dpat_begin_(&time_seconds);
    lnv_dsraw_time_(raw, s, LNV_DATE_STR_TIME_, LNV_DATE_STR_TIME_SECONDS_, LNV_DATE_EDIT_CUT_SECONDS_, &time);
    lnv_dsraw_time_(raw, s, LNV_DATE_STR_TIME_SECONDS_, LNV_DATE_STR_TIME_, LNV_DATE_EDIT_ADD_SECONDS_, &time_seconds);

    lnv_strbuf_init(&text, out_text->allocator);
    for (i = 0u; i < LNV_DATE_STR_COUNT_ && r == LNV_OK; ++i) {
        at[i] = text.len;
        r = lnv_strbuf_append_cstr(&text, s[i]);
        if (r == LNV_OK) r = lnv_strbuf_append_char(&text, '\0');
    }
    if (r != LNV_OK) {
        lnv_strbuf_destroy(&text);
        return r;
    }
    memset(&style, 0, sizeof(style));
    style.size = out_style->size;
    style.first_day_of_week = raw->first_day_of_week;
    for (i = 0u; i < LNV_DATE_STR_COUNT_; ++i) lnv_date_style_set_string_(&style, i, text.data + at[i]);
    memcpy(out_style, &style, out_style->size < sizeof(style) ? out_style->size : sizeof(style));
    lnv_strbuf_destroy(out_text);
    *out_text = text;
    return LNV_OK;
}

/* ==== Names of glibc locales ============================================================ */

bool lnv_date_posix_locale_(const char *language, const char *lc_time, char *out, size_t cap)
{
    /* Languages whose name is not also that of their usual country. */
    static const char usual[] =
        "ar EG\0be BY\0bn BD\0bs BA\0ca ES\0cs CZ\0cy GB\0da DK\0el GR\0en US\0et EE\0eu ES\0fa IR\0ga IE\0gl ES\0he IL\0hi IN\0hy AM\0ja JP\0"
        "ka GE\0kk KZ\0km KH\0ko KR\0ms MY\0nb NO\0nn NO\0pt BR\0sl SI\0sq AL\0sr RS\0sv SE\0ta IN\0uk UA\0ur PK\0vi VN\0zh CN\0";
    char lang[4] = "", script[5] = "", region[4] = "";
    const char *s = language;
    size_t part, i;
    for (part = 0u; *s != '\0'; ++part) {
        size_t n = 0u;
        while (s[n] != '\0' && s[n] != '-' && s[n] != '_') ++n;
        if (part == 0u && (n < 2u || n > 3u)) return false;
        if (part == 0u) {
            memcpy(lang, s, n);
        } else if (n == 1u) {
            break;                                       /* an extension */
        } else if (n == 4u && region[0] == '\0' && script[0] == '\0' && !(s[0] >= '0' && s[0] <= '9')) {
            memcpy(script, s, n);
        } else if ((n == 2u || (n == 3u && s[0] >= '0' && s[0] <= '9')) && region[0] == '\0') {
            memcpy(region, s, n);
        }
        s += n;
        if (*s != '\0') ++s;
    }
    for (i = 0u; lang[i] != '\0'; ++i) lang[i] = (char)(lang[i] | 0x20);
    for (i = 0u; script[i] != '\0'; ++i) script[i] = (char)(i == 0u ? script[i] & ~0x20 : script[i] | 0x20);
    for (i = 0u; region[i] != '\0'; ++i) region[i] = (char)(region[i] >= 'a' && region[i] <= 'z' ? region[i] - ('a' - 'A') : region[i]);
    if (i == 0u && strcmp(script, "Hant") == 0) memcpy(region, "TW", 3u);
    if (region[0] == '\0' && script[0] == '\0' && lc_time != NULL && strncmp(lc_time, lang, strlen(lang)) == 0 && lc_time[strlen(lang)] == '_') {
        const char *r = lc_time + strlen(lang) + 1u;      /* the user's own region */
        for (i = 0u; i < 3u && r[i] != '\0' && r[i] != '.' && r[i] != '@'; ++i) region[i] = r[i];
        region[i] = '\0';
    }
    for (s = usual; region[0] == '\0' && *s != '\0'; s += 6) {
        if (memcmp(s, lang, 2u) == 0 && lang[2] == '\0') memcpy(region, s + 3, 3u);
    }
    if (region[0] == '\0') {
        for (i = 0u; i < 2u; ++i) region[i] = (char)(lang[i] - ('a' - 'A'));
        region[2] = '\0';
    }
    {
        const char *const modifier = strcmp(script, "Latn") == 0 && strcmp(lang, "sr") == 0 ? "@latin" : "";
        const size_t a = strlen(lang), b = strlen(region), c = strlen(modifier);
        if (a + 1u + b + c + 1u > cap) return false;
        memcpy(out, lang, a);
        out[a] = '_';
        memcpy(out + a + 1u, region, b);
        memcpy(out + a + 1u + b, modifier, c + 1u);
    }
    return true;
}

/* ==== The systems ======================================================================= */

/*
 * lnv_date_ask_: what the system says about `language`, or about the settings of the user if that is NULL. LNV_ERR_NOT_FOUND and
 * LNV_ERR_UNSUPPORTED leave the default. A string that is missing is no error.
 */

#if defined(LNV_PLATFORM_WINDOWS)

#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#  define NOMINMAX
#endif
#include <windows.h>

#define LNV_DATE_WIN_CHARS_ 256

/* `type` is an LCTYPE, or a CALTYPE if `calendar`: Windows then says it for the Gregorian calendar, whatever the language uses. */
static void lnv_date_win_get_(LnvDateRaw_ *raw, uint32_t index, const WCHAR *locale, DWORD type, bool calendar)
{
    WCHAR w[LNV_DATE_WIN_CHARS_];
    const int n = calendar ? GetCalendarInfoEx(locale, CAL_GREGORIAN, NULL, type, w, LNV_DATE_WIN_CHARS_, NULL)
                           : GetLocaleInfoEx(locale, type, w, LNV_DATE_WIN_CHARS_);
    if (n <= 1) return;
    if (index < LNV_DATE_STR_DATE_) {
        lnv_date_raw_set_utf16_(raw, index, (const uint16_t *)w, (size_t)n - 1u);
    } else {
        char utf8[LNV_DATE_WIN_CHARS_ * 3];
        size_t len = 0u;
        if (lnv_utf16_to_utf8((const uint16_t *)w, (size_t)n - 1u, utf8, sizeof(utf8) - 1u, &len) != LNV_OK) return;
        utf8[len] = '\0';
        lnv_date_raw_set_letters_(raw, index, utf8);
    }
}

#define LNV_LOCALE_ICONSTRUCTEDLOCALE_ 0x7Du   /* LOCALE_ICONSTRUCTEDLOCALE, which older headers do not have */

/* Windows answers for every well-formed tag, for a language that it does not have in English. Older versions do not say so. */
static bool lnv_date_win_has_(const char *language)
{
    WCHAR name[LOCALE_NAME_MAX_LENGTH];
    DWORD made_up = 0u;
    uint32_t i = 0u;
    for (; language[i] != '\0' && language[i] != '-' && i + 1u < LOCALE_NAME_MAX_LENGTH; ++i) name[i] = (WCHAR)(unsigned char)language[i];
    name[i] = L'\0';
    return GetLocaleInfoEx(name, LNV_LOCALE_ICONSTRUCTEDLOCALE_ | LOCALE_RETURN_NUMBER, (LPWSTR)(void *)&made_up, (int)(sizeof(made_up) / sizeof(WCHAR))) == 0 ||
           made_up == 0u;
}

static LnvResult lnv_date_ask_(LnvPlatform *platform, const char *language, LnvDateRaw_ *raw)
{
    WCHAR name[LOCALE_NAME_MAX_LENGTH];
    const WCHAR *locale = LOCALE_NAME_USER_DEFAULT;
    DWORD type = 0u, first = 0u;
    bool other;   /* the usual calendar of the language is not the Gregorian one (Saudi Arabia, Iran, Thailand) */
    uint32_t i;
    LNV_UNUSED(platform);
    if (language != NULL) {
        for (i = 0u; language[i] != '\0'; ++i) {
            if (i + 1u >= LOCALE_NAME_MAX_LENGTH) return LNV_ERR_NOT_FOUND;
            name[i] = (WCHAR)(unsigned char)language[i];
        }
        name[i] = L'\0';
        locale = name;
        if (!lnv_date_win_has_(language)) return LNV_ERR_NOT_FOUND;
    }
    if (GetLocaleInfoEx(locale, LOCALE_ICALENDARTYPE | LOCALE_RETURN_NUMBER, (LPWSTR)(void *)&type, (int)(sizeof(type) / sizeof(WCHAR))) == 0) {
        return LNV_ERR_NOT_FOUND;
    }
    other = !(type == CAL_GREGORIAN || type == CAL_GREGORIAN_US || (type >= CAL_GREGORIAN_ME_FRENCH && type <= CAL_GREGORIAN_XLIT_FRENCH));
    if (GetLocaleInfoEx(locale, LOCALE_IFIRSTDAYOFWEEK | LOCALE_RETURN_NUMBER, (LPWSTR)(void *)&first, (int)(sizeof(first) / sizeof(WCHAR))) != 0) {
        raw->first_day_of_week = (first + 1u) % 7u;   /* 0 is Monday there */
    }
    for (i = 0u; i < 12u; ++i) {
        lnv_date_win_get_(raw, LNV_DATE_STR_MONTHS_ + i, locale, CAL_SMONTHNAME1 + i, true);
        lnv_date_win_get_(raw, LNV_DATE_STR_MONTHS_IN_DATE_ + i, locale, (CAL_SMONTHNAME1 + i) | CAL_RETURN_GENITIVE_NAMES, true);
    }
    for (i = 0u; i < 7u; ++i) {   /* CAL_SDAYNAME1 is Monday */
        lnv_date_win_get_(raw, LNV_DATE_STR_WEEKDAYS_ + (i + 1u) % 7u, locale, CAL_SDAYNAME1 + i, true);
        lnv_date_win_get_(raw, LNV_DATE_STR_WEEKDAYS_SHORT_ + (i + 1u) % 7u, locale, CAL_SSHORTESTDAYNAME1 + i, true);
    }
    lnv_date_win_get_(raw, LNV_DATE_STR_AM_, locale, LOCALE_S1159, false);
    lnv_date_win_get_(raw, LNV_DATE_STR_PM_, locale, LOCALE_S2359, false);
    lnv_date_win_get_(raw, LNV_DATE_STR_DATE_, locale, other ? CAL_SSHORTDATE : LOCALE_SSHORTDATE, other);
    lnv_date_win_get_(raw, LNV_DATE_STR_MONTH_YEAR_, locale, other ? CAL_SYEARMONTH : LOCALE_SYEARMONTH, other);
    lnv_date_win_get_(raw, LNV_DATE_STR_FULL_DATE_, locale, other ? CAL_SLONGDATE : LOCALE_SLONGDATE, other);
    lnv_date_win_get_(raw, LNV_DATE_STR_TIME_, locale, LOCALE_SSHORTTIME, false);
    lnv_date_win_get_(raw, LNV_DATE_STR_TIME_SECONDS_, locale, LOCALE_STIMEFORMAT, false);
    return LNV_OK;
}

#elif defined(LNV_PLATFORM_APPLE)

#include <CoreFoundation/CoreFoundation.h>

static void lnv_date_cf_set_(LnvDateRaw_ *raw, uint32_t index, CFTypeRef text)
{
    char utf8[LNV_DATE_STR_MAX_BYTES_ + 1u];
    if (text == NULL || CFGetTypeID(text) != CFStringGetTypeID() || !CFStringGetCString((CFStringRef)text, utf8, (CFIndex)sizeof(utf8), kCFStringEncodingUTF8)) return;
    if (index < LNV_DATE_STR_DATE_) lnv_date_raw_set_(raw, index, utf8, strlen(utf8));
    else lnv_date_raw_set_letters_(raw, index, utf8);
}

/* `count` names, or one if the property is no list. `distinct`: only if no two of them are equal. */
static bool lnv_date_cf_names_(LnvDateRaw_ *raw, uint32_t index, CFIndex count, CFDateFormatterRef formatter, CFStringRef property, bool distinct)
{
    CFTypeRef list = CFDateFormatterCopyProperty(formatter, property);
    bool ok = list != NULL && CFGetTypeID(list) == CFArrayGetTypeID() && CFArrayGetCount((CFArrayRef)list) >= count;
    CFIndex i, k;
    for (i = 0; ok && distinct && i < count; ++i) {
        for (k = 0; k < i; ++k) ok = ok && !CFEqual(CFArrayGetValueAtIndex((CFArrayRef)list, i), CFArrayGetValueAtIndex((CFArrayRef)list, k));
    }
    for (i = 0; ok && i < count; ++i) lnv_date_cf_set_(raw, index + (uint32_t)i, CFArrayGetValueAtIndex((CFArrayRef)list, i));
    if (list != NULL) CFRelease(list);
    return ok;
}

static void lnv_date_cf_pattern_(LnvDateRaw_ *raw, uint32_t index, CFStringRef parts, CFLocaleRef locale)
{
    CFStringRef pattern = CFDateFormatterCreateDateFormatFromTemplate(kCFAllocatorDefault, parts, 0u, locale);
    lnv_date_cf_set_(raw, index, pattern);
    if (pattern != NULL) CFRelease(pattern);
}

/* For a language that it does not have, the system answers with another one. */
static bool lnv_date_cf_has_(CFLocaleRef locale)
{
    CFTypeRef code = CFLocaleGetValue(locale, kCFLocaleLanguageCode);
    CFArrayRef all = CFLocaleCopyAvailableLocaleIdentifiers();   /* "de", "de_DE", "zh_Hans_CN" */
    const CFIndex count = all != NULL ? CFArrayGetCount(all) : 0;
    bool has = all == NULL || code == NULL;
    CFIndex i, n;
    for (i = 0; i < count && !has; ++i) {
        CFStringRef id = (CFStringRef)CFArrayGetValueAtIndex(all, i);
        n = CFStringGetLength((CFStringRef)code);
        has = CFStringHasPrefix(id, (CFStringRef)code) && (CFStringGetLength(id) == n || CFStringGetCharacterAtIndex(id, n) == (UniChar)'_');
    }
    if (all != NULL) CFRelease(all);
    return has;
}

static LnvResult lnv_date_ask_(LnvPlatform *platform, const char *language, LnvDateRaw_ *raw)
{
    /* `user` has the settings of the user, such as the clock of 24 hours; `locale` is the same with the Gregorian calendar. */
    CFLocaleRef user = NULL, locale = NULL;
    CFDateFormatterRef formatter = NULL;
    CFMutableStringRef name = NULL;
    CFCalendarRef calendar = NULL;
    LNV_UNUSED(platform);
    if (language == NULL) {
        user = CFLocaleCopyCurrent();
        if (user != NULL) name = CFStringCreateMutableCopy(kCFAllocatorDefault, 0, CFLocaleGetIdentifier(user));
        calendar = CFCalendarCopyCurrent();
    } else {
        CFStringRef tag = CFStringCreateWithCString(kCFAllocatorDefault, language, kCFStringEncodingASCII);
        CFStringRef id = tag != NULL ? CFLocaleCreateCanonicalLocaleIdentifierFromString(kCFAllocatorDefault, tag) : NULL;
        if (id != NULL) name = CFStringCreateMutableCopy(kCFAllocatorDefault, 0, id);
        if (id != NULL) CFRelease(id);
        if (tag != NULL) CFRelease(tag);
    }
    if (name != NULL) {
        const CFRange at = CFStringFind(name, CFSTR("@"), 0);
        if (at.location != kCFNotFound) CFStringDelete(name, CFRangeMake(at.location, CFStringGetLength(name) - at.location));
        CFStringAppend(name, CFSTR("@calendar=gregorian"));
        locale = CFLocaleCreate(kCFAllocatorDefault, name);
        CFRelease(name);
    }
    if (locale != NULL && language != NULL && !lnv_date_cf_has_(locale)) {
        CFRelease(locale);
        return LNV_ERR_NOT_FOUND;
    }
    if (locale != NULL) formatter = CFDateFormatterCreate(kCFAllocatorDefault, locale, kCFDateFormatterNoStyle, kCFDateFormatterNoStyle);
    if (formatter != NULL) {
        if (calendar == NULL) {
            calendar = CFCalendarCreateWithIdentifier(kCFAllocatorDefault, kCFGregorianCalendar);
            if (calendar != NULL) CFCalendarSetLocale(calendar, locale);
        }
        if (calendar != NULL) raw->first_day_of_week = (LnvWeekday)((CFCalendarGetFirstWeekday(calendar) + 6) % 7);   /* 1 is Sunday */
        (void)lnv_date_cf_names_(raw, LNV_DATE_STR_MONTHS_, 12, formatter, kCFDateFormatterStandaloneMonthSymbols, false);
        (void)lnv_date_cf_names_(raw, LNV_DATE_STR_MONTHS_IN_DATE_, 12, formatter, kCFDateFormatterMonthSymbols, false);
        (void)lnv_date_cf_names_(raw, LNV_DATE_STR_WEEKDAYS_, 7, formatter, kCFDateFormatterStandaloneWeekdaySymbols, false);
        /* One letter if that says which day it is, as in Chinese; not "T" for two days. */
        if (!lnv_date_cf_names_(raw, LNV_DATE_STR_WEEKDAYS_SHORT_, 7, formatter, kCFDateFormatterVeryShortStandaloneWeekdaySymbols, true)) {
            (void)lnv_date_cf_names_(raw, LNV_DATE_STR_WEEKDAYS_SHORT_, 7, formatter, kCFDateFormatterShortStandaloneWeekdaySymbols, false);
        }
        {
            CFTypeRef am = CFDateFormatterCopyProperty(formatter, kCFDateFormatterAMSymbol), pm = CFDateFormatterCopyProperty(formatter, kCFDateFormatterPMSymbol);
            lnv_date_cf_set_(raw, LNV_DATE_STR_AM_, am);
            lnv_date_cf_set_(raw, LNV_DATE_STR_PM_, pm);
            if (am != NULL) CFRelease(am);
            if (pm != NULL) CFRelease(pm);
        }
        lnv_date_cf_pattern_(raw, LNV_DATE_STR_DATE_, CFSTR("yMd"), locale);
        lnv_date_cf_pattern_(raw, LNV_DATE_STR_MONTH_YEAR_, CFSTR("yMMMM"), locale);
        lnv_date_cf_pattern_(raw, LNV_DATE_STR_FULL_DATE_, CFSTR("yMMMMEEEEd"), locale);
        lnv_date_cf_pattern_(raw, LNV_DATE_STR_TIME_, CFSTR("jmm"), user != NULL ? user : locale);
        lnv_date_cf_pattern_(raw, LNV_DATE_STR_TIME_SECONDS_, CFSTR("jmmss"), user != NULL ? user : locale);
        CFRelease(formatter);
    }
    if (calendar != NULL) CFRelease(calendar);
    if (locale != NULL) CFRelease(locale);
    if (user != NULL) CFRelease(user);
    return formatter != NULL ? LNV_OK : LNV_ERR_IO;
}

#elif defined(__ANDROID__)

/* Through Java: see date_style_android.c. */
static LnvResult lnv_date_ask_(LnvPlatform *platform, const char *language, LnvDateRaw_ *raw)
{
    return lnv_android_date_ask_(platform, language, raw);
}

#else

#include <langinfo.h>
#include <locale.h>
#include <stdlib.h>

static void lnv_date_libc_set_(LnvDateRaw_ *raw, uint32_t index, locale_t locale, nl_item item)
{
    const char *s = nl_langinfo_l(item, locale);
    if (s != NULL) lnv_date_raw_set_(raw, index, s, strlen(s));
}

static LnvResult lnv_date_ask_(LnvPlatform *platform, const char *language, LnvDateRaw_ *raw)
{
    static const nl_item months[12] = {MON_1, MON_2, MON_3, MON_4, MON_5, MON_6, MON_7, MON_8, MON_9, MON_10, MON_11, MON_12};
    static const nl_item days[7] = {DAY_1, DAY_2, DAY_3, DAY_4, DAY_5, DAY_6, DAY_7};
    static const nl_item short_days[7] = {ABDAY_1, ABDAY_2, ABDAY_3, ABDAY_4, ABDAY_5, ABDAY_6, ABDAY_7};
    const char *user = getenv("LC_ALL");
    char name[64], base[48];
    const char *modifier;
    size_t n;
    locale_t locale;
    uint32_t i;
    LNV_UNUSED(platform);
    if (user == NULL || user[0] == '\0') user = getenv("LC_TIME");
    if (user == NULL || user[0] == '\0') user = getenv("LANG");
    if (user == NULL) user = "";
    if (language == NULL) {
        if (user[0] == '\0' || strcmp(user, "C") == 0 || strcmp(user, "POSIX") == 0 || strncmp(user, "C.", 2u) == 0) return LNV_OK;   /* English */
        if (strlen(user) >= sizeof(base)) return LNV_ERR_NOT_FOUND;
        memcpy(base, user, strlen(user) + 1u);
    } else if (!lnv_date_posix_locale_(language, user, base, sizeof(base))) {
        return LNV_ERR_NOT_FOUND;
    }
    /* Always the one with UTF-8: "de_DE" alone is Latin-1. */
    n = strcspn(base, ".@");
    modifier = strchr(base, '@');
    if (n + 6u + (modifier != NULL ? strlen(modifier) : 0u) >= sizeof(name)) return LNV_ERR_NOT_FOUND;
    memcpy(name, base, n);
    memcpy(name + n, ".UTF-8", 7u);
    if (modifier != NULL) memcpy(name + n + 6u, modifier, strlen(modifier) + 1u);
    locale = newlocale(LC_TIME_MASK | LC_CTYPE_MASK, name, (locale_t)0);
    if (locale == (locale_t)0) return LNV_ERR_NOT_FOUND;
    for (i = 0u; i < 12u; ++i) {
        lnv_date_libc_set_(raw, LNV_DATE_STR_MONTHS_IN_DATE_ + i, locale, months[i]);
#if defined(ALTMON_1)
        lnv_date_libc_set_(raw, LNV_DATE_STR_MONTHS_ + i, locale, ALTMON_1 + (nl_item)i);   /* by itself; MON_1 goes with a day */
#endif
    }
    for (i = 0u; i < 7u; ++i) {
        lnv_date_libc_set_(raw, LNV_DATE_STR_WEEKDAYS_ + i, locale, days[i]);
        lnv_date_libc_set_(raw, LNV_DATE_STR_WEEKDAYS_SHORT_ + i, locale, short_days[i]);
    }
    lnv_date_libc_set_(raw, LNV_DATE_STR_AM_, locale, AM_STR);
    lnv_date_libc_set_(raw, LNV_DATE_STR_PM_, locale, PM_STR);
    lnv_date_raw_set_posix_(raw, nl_langinfo_l(D_FMT, locale), nl_langinfo_l(D_T_FMT, locale), nl_langinfo_l(T_FMT, locale), nl_langinfo_l(T_FMT_AMPM, locale));
#if defined(__GLIBC__)
    {   /* the first day, counted from 1 on a day that is given as a date: a Sunday or a Monday */
        const uint32_t base_day = (uint32_t)(uintptr_t)nl_langinfo_l(_NL_TIME_WEEK_1STDAY, locale);
        const uint32_t first = (uint32_t)(unsigned char)nl_langinfo_l(_NL_TIME_FIRST_WEEKDAY, locale)[0];
        if (first >= 1u && first <= 7u) raw->first_day_of_week = (first - 1u + (base_day == 19971201u ? 1u : 0u)) % 7u;
    }
#endif
    freelocale(locale);
    return LNV_OK;
}

#endif

/* ==== API =============================================================================== */

/* Letters, digits and '-', as BCP 47 has them. */
static bool lnv_date_language_ok_(const char *language)
{
    size_t n = 0u;
    for (; language[n] != '\0'; ++n) {
        const char c = language[n];
        if (n + 1u >= (size_t)LNV_LOCALE_TAG_MAX_LEN) return false;
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-')) return false;
    }
    return n > 0u && language[0] != '-';
}

LnvResult lnv_platform_date_style(LnvPlatform *platform, const char *language, LnvDateStyle *out_style, LnvStrBuf *out_text)
{
    static const char fn[] = "lnv_platform_date_style";
    LnvDateRaw_ raw;
    LnvResult r, asked;
    LNV_VERIFY_ARG(platform != NULL && out_style != NULL && out_text != NULL);
    r = lnv_platform_enter_pub_(platform, fn);
    if (r != LNV_OK) return r;
    if (!LNV_DESC_HAS(out_style, LnvDateStyle, time_seconds) || (language != NULL && !lnv_date_language_ok_(language))) {
        return lnv_platform_fail_(platform, LNV_ERR_INVALID_ARGUMENT, "%s: %s", fn,
                                  LNV_DESC_HAS(out_style, LnvDateStyle, time_seconds) ? "language is not a BCP 47 tag" : "out_style->size is not set");
    }
    lnv_date_raw_init_(&raw, platform->allocator);
    asked = lnv_date_ask_(platform, language, &raw);
    r = asked;
    if (asked == LNV_OK || asked == LNV_ERR_NOT_FOUND || asked == LNV_ERR_UNSUPPORTED) r = lnv_date_raw_finish_(&raw, out_style, out_text);
    lnv_date_raw_destroy_(&raw);
    if (r != LNV_OK) return lnv_platform_fail_(platform, r, "%s: %s", fn, r == LNV_ERR_OUT_OF_MEMORY ? "out of memory" : "the system does not say");
    if (asked == LNV_ERR_NOT_FOUND) return lnv_platform_fail_(platform, asked, "%s: the system does not know \"%s\"", fn, language != NULL ? language : "the language of the user");
    if (asked == LNV_ERR_UNSUPPORTED) return lnv_platform_fail_(platform, asked, "%s: not supported by the %s backend", fn, platform->be->name);
    return LNV_OK;
}
