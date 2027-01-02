/*
 * Lunivect Core - dates and times of day (design: RFC-0041 section 3).
 * SPDX-License-Identifier: MIT
 *
 * The Gregorian calendar, also before 1582, in the years 1..9999. No time zones and no leap seconds: a date is what is
 * printed in a calendar, not a point in time. Everything is plain arithmetic; only lnv_date_time_now asks the system.
 * @stability experimental
 */
#ifndef LUNIVECT_CORE_DATE_H
#define LUNIVECT_CORE_DATE_H

#include "lunivect/core/base.h"

LNV_EXTERN_C_BEGIN

#define LNV_DATE_MIN_YEAR 1
#define LNV_DATE_MAX_YEAR 9999

/** A day in the Gregorian calendar, also before 1582. All zero: no date. @stability experimental */
typedef struct LnvDate {
    int32_t year;                  /* 1..9999 */
    uint8_t month;                 /* 1..12 */
    uint8_t day;                   /* 1..31 */
} LnvDate;

/** A time of day without a time zone. @stability experimental */
typedef struct LnvTime {
    uint8_t hour;                  /* 0..23 */
    uint8_t minute;                /* 0..59 */
    uint8_t second;                /* 0..59 */
} LnvTime;

/** @stability experimental */
typedef struct LnvDateTime {
    LnvDate date;
    LnvTime time;
} LnvDateTime;

typedef uint32_t LnvWeekday;
#define LNV_WEEKDAY_SUNDAY    0u
#define LNV_WEEKDAY_MONDAY    1u
#define LNV_WEEKDAY_TUESDAY   2u
#define LNV_WEEKDAY_WEDNESDAY 3u
#define LNV_WEEKDAY_THURSDAY  4u
#define LNV_WEEKDAY_FRIDAY    5u
#define LNV_WEEKDAY_SATURDAY  6u

typedef uint32_t LnvDateParts;
#define LNV_DATE_PARTS_DATE    0x1u
#define LNV_DATE_PARTS_TIME    0x2u
#define LNV_DATE_PARTS_SECONDS 0x4u   /* only together with TIME */

/**
 * Whether `date` is a day that exists, in the years 1..9999.
 * @return true if it is.
 * @ownership Value argument.
 * @thread any-thread
 * @stability experimental
 */
LNV_API bool lnv_date_is_valid(LnvDate date);

/**
 * Whether `time` is a time of day. 24:00 and second 60 are not.
 * @return true if it is.
 * @ownership Value argument.
 * @thread any-thread
 * @stability experimental
 */
LNV_API bool lnv_time_is_valid(LnvTime time);

/**
 * The number of days of a month.
 * @return 28..31, or 0 if `year` or `month` is out of range.
 * @ownership Value arguments.
 * @thread any-thread
 * @stability experimental
 */
LNV_API uint32_t lnv_date_days_in_month(int32_t year, uint32_t month);

/**
 * The day of the week.
 * @return LNV_WEEKDAY_*; LNV_WEEKDAY_SUNDAY for a date that is not valid.
 * @ownership Value argument.
 * @thread any-thread
 * @stability experimental
 */
LNV_API LnvWeekday lnv_date_weekday(LnvDate date);

/**
 * The day `days` days after `date`, or before it if `days` is negative.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT (`date` is not valid, `out_date` is NULL), LNV_ERR_LIMIT_EXCEEDED (the
 *         result is not in the years 1..9999). `*out_date` changes only with LNV_OK.
 * @ownership Writes to caller-provided `out_date`.
 * @thread any-thread
 * @stability experimental
 */
LNV_API LnvResult lnv_date_add_days(LnvDate date, int32_t days, LnvDate *out_date);

/**
 * The same day `months` months later, or earlier if `months` is negative. A day that the month does not have becomes its
 * last one: January 31 and one month is February 28 or 29.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED; as lnv_date_add_days.
 * @ownership Writes to caller-provided `out_date`.
 * @thread any-thread
 * @stability experimental
 */
LNV_API LnvResult lnv_date_add_months(LnvDate date, int32_t months, LnvDate *out_date);

/**
 * The order of two points in time. The date counts first; two values without a date are compared by their time.
 * Compare with this and not with memcmp: the structures have padding.
 * @return Less than 0, 0 or greater than 0, as `a` is before, equal to or after `b`.
 * @ownership Value arguments.
 * @thread any-thread
 * @stability experimental
 */
LNV_API int lnv_date_time_compare(LnvDateTime a, LnvDateTime b);

/**
 * The number of days from `from` to `to`; negative if `to` is earlier.
 * @return Days, or 0 if one of the dates is not valid.
 * @ownership Value arguments.
 * @thread any-thread
 * @stability experimental
 */
LNV_API int32_t lnv_date_days_between(LnvDate from, LnvDate to);

/**
 * The week of ISO 8601: weeks begin on Monday, and week 1 is the one with the first Thursday of the year.
 * @param out_year Optional; the year that the week belongs to, which is another one for a few days around New Year.
 * @return 1..53, or 0 if `date` is not valid.
 * @ownership Writes to caller-provided `out_year`.
 * @thread any-thread
 * @stability experimental
 */
LNV_API uint32_t lnv_date_iso_week(LnvDate date, int32_t *out_year);

/**
 * Read a date or time in ISO 8601: "2026-12-25", "14:30", "14:30:05", "2026-12-25T14:30" or "2026-12-25T14:30:05". Nothing
 * else is accepted: no spaces, no time zone, no fractions, no years with other than four digits.
 * @param out_parts Optional; what the text had (LNV_DATE_PARTS_*). The other fields of `*out_value` are zero.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT (NULL), LNV_ERR_INVALID_DATA (anything else, a day that does not exist). The
 *         outputs change only with LNV_OK.
 * @ownership Borrows `text` for the call; it need not be NUL-terminated.
 * @thread any-thread
 * @stability experimental
 */
LNV_MUST_CHECK LNV_API LnvResult lnv_date_time_parse(const char *text, size_t len, LnvDateTime *out_value, LnvDateParts *out_parts);

/**
 * Write what lnv_date_time_parse reads; `parts` says which of its forms. 20 bytes are enough for every form.
 * @param buf May be NULL only when `cap` is 0 and `out_len` is not NULL, to ask for the length.
 * @param out_len Optional; the length without the NUL, also with LNV_ERR_LIMIT_EXCEEDED.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT (a part that is asked for is not valid, unknown or no `parts`),
 *         LNV_ERR_LIMIT_EXCEEDED (`cap` is too small; `buf` then is an empty string).
 * @ownership Writes to caller-provided `buf`.
 * @thread any-thread
 * @stability experimental
 */
LNV_API LnvResult lnv_date_time_to_iso(LnvDateTime value, LnvDateParts parts, char *buf, size_t cap, size_t *out_len);

/**
 * The date and time that the clock of the computer shows, in its time zone.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT (NULL), LNV_ERR_IO (the system does not say, or the year is not 1..9999).
 * @ownership Writes to caller-provided `out_now`.
 * @thread any-thread
 * @stability experimental
 */
LNV_API LnvResult lnv_date_time_now(LnvDateTime *out_now);

/**
 * A moment in time as the clock of this computer showed it, in its time zone, or will show it: for LnvFileInfo::modified_ns and the
 * time stamps of other programs. In summer time if that applied on that day, whatever applies today. What is left of a second is cut off.
 * @param unix_ns Nanoseconds since 1970-01-01 00:00 UTC; before that, below 0.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT (`out_value` is NULL), LNV_ERR_IO (the system does not say).
 * @ownership Writes to caller-provided `out_value`, only on LNV_OK.
 * @thread any-thread
 * @stability experimental
 */
LNV_MUST_CHECK LNV_API LnvResult lnv_date_time_from_unix_ns(int64_t unix_ns, LnvDateTime *out_value);

/**
 * How a language writes dates. All strings are UTF-8 and never NULL.
 * The patterns are made of: yyyy (year, four digits), M MM (month), MMMM (its name), d dd (day), dddd (name of the day of
 * the week), H HH (hour 0..23), h hh (hour 1..12), mm (minute), ss (second), tt (am or pm). Two letters always write two
 * digits. Text in '...' stays as it is, '' is one quote; so do all characters that are not ASCII letters.
 * @stability experimental
 */
typedef struct LnvDateStyle {
    uint32_t size;                    /* = sizeof(LnvDateStyle) */
    LnvWeekday first_day_of_week;
    const char *months[12];           /* by itself, as in the title of a calendar */
    const char *months_in_date[12];   /* with a day; Slavic languages have another form there, most others the same */
    const char *weekdays[7];          /* Sunday first */
    const char *weekdays_short[7];    /* for the head of a column: "Mo" */
    const char *am, *pm;
    const char *date;                 /* "d.M.yyyy"; numbers only */
    const char *month_year;           /* "MMMM yyyy" */
    const char *full_date;            /* "dddd, d MMMM yyyy"; has the day of the week */
    const char *time;                 /* "H:mm" or "h:mm tt" */
    const char *time_seconds;         /* "H:mm:ss" */
} LnvDateStyle;

/**
 * The style that is used when nothing else is set: English names, ISO order ("yyyy-MM-dd", "HH:mm"), Monday first.
 * @return Pointer to constant data.
 * @ownership Static; never freed.
 * @thread any-thread
 * @stability experimental
 */
LNV_API const LnvDateStyle *lnv_date_style_default(void);

/**
 * Write `value` after `pattern`, which is one of `style` or of your own ("MMMM d").
 * MMMM takes `months_in_date` if the pattern has a day, otherwise `months`. Digits are always 0..9.
 * @param style NULL: lnv_date_style_default().
 * @param buf May be NULL only when `cap` is 0 and `out_len` is not NULL, to ask for the length.
 * @param out_len Optional; the length without the NUL, also with LNV_ERR_LIMIT_EXCEEDED.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT (the pattern asks for a part that is not valid, has an unknown letter or a quote
 *         that is not closed), LNV_ERR_LIMIT_EXCEEDED (`cap` is too small; `buf` then is an empty string).
 * @ownership Borrows everything for the call; writes to caller-provided `buf`.
 * @thread any-thread
 * @stability experimental
 */
LNV_API LnvResult lnv_date_time_format(LnvDateTime value, const char *pattern, const LnvDateStyle *style,
                                       char *buf, size_t cap, size_t *out_len);

LNV_EXTERN_C_END

#endif /* LUNIVECT_CORE_DATE_H */
