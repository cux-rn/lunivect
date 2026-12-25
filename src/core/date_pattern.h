/*
 * Lunivect Core - internal: the parts of a pattern of LnvDateStyle (RFC-0041 section 3.1).
 * SPDX-License-Identifier: MIT
 * Not installed. Also used by src/platform, which makes such patterns, and by src/ui, which edits a date part by part.
 */
#ifndef LUNIVECT_SRC_CORE_DATE_PATTERN_H
#define LUNIVECT_SRC_CORE_DATE_PATTERN_H

#include "lunivect/core/date.h"
#include "lunivect/core/text.h"

#include <stddef.h>
#include <string.h>

LNV_EXTERN_C_BEGIN

typedef uint32_t LnvDateToken_;
#define LNV_DATE_TOKEN_END_        0u
#define LNV_DATE_TOKEN_BAD_        1u    /* an unknown letter, or a quote that is not closed */
#define LNV_DATE_TOKEN_TEXT_       2u
#define LNV_DATE_TOKEN_YEAR_       3u    /* yyyy */
#define LNV_DATE_TOKEN_MONTH_      4u    /* M, MM */
#define LNV_DATE_TOKEN_MONTH_NAME_ 5u    /* MMMM */
#define LNV_DATE_TOKEN_DAY_        6u    /* d, dd */
#define LNV_DATE_TOKEN_WEEKDAY_    7u    /* dddd */
#define LNV_DATE_TOKEN_HOUR_       8u    /* H, HH */
#define LNV_DATE_TOKEN_HOUR12_     9u    /* h, hh */
#define LNV_DATE_TOKEN_MINUTE_     10u   /* mm */
#define LNV_DATE_TOKEN_SECOND_     11u   /* ss */
#define LNV_DATE_TOKEN_AM_PM_      12u   /* tt */

/* Where in a pattern lnv_date_pattern_next_ goes on. Begin with {pattern, false}. */
typedef struct LnvDatePattern_ {
    const char *at;
    bool quoted;
} LnvDatePattern_;

/*
 * The next part. `*out_text` is the part as it is in the pattern: the letters, or for TEXT what is written, which may come in
 * several pieces. After END and BAD it stays where it is.
 */
LnvDateToken_ lnv_date_pattern_next_(LnvDatePattern_ *p, LnvStr *out_text);

/*
 * Which parts a pattern has: bit 1 << LNV_DATE_TOKEN_*_, without TEXT. 0 if the pattern is wrong, has a part twice, or has none.
 */
#define LNV_DATE_HAS_(token) (1u << LNV_DATE_TOKEN_##token##_)
uint32_t lnv_date_pattern_parts_(const char *pattern);

/* The strings of LnvDateStyle, which are all its members from `months` on, by number. */
#define LNV_DATE_STR_MONTHS_         0u
#define LNV_DATE_STR_MONTHS_IN_DATE_ 12u
#define LNV_DATE_STR_WEEKDAYS_       24u   /* Sunday first */
#define LNV_DATE_STR_WEEKDAYS_SHORT_ 31u
#define LNV_DATE_STR_AM_             38u
#define LNV_DATE_STR_PM_             39u
#define LNV_DATE_STR_DATE_           40u
#define LNV_DATE_STR_MONTH_YEAR_     41u
#define LNV_DATE_STR_FULL_DATE_      42u
#define LNV_DATE_STR_TIME_           43u
#define LNV_DATE_STR_TIME_SECONDS_   44u
#define LNV_DATE_STR_COUNT_          45u
#define LNV_DATE_STR_MAX_BYTES_      256u  /* of one string, without the NUL */

LNV_STATIC_ASSERT(offsetof(LnvDateStyle, time_seconds) == offsetof(LnvDateStyle, months) + LNV_DATE_STR_TIME_SECONDS_ * sizeof(const char *),
                  "LnvDateStyle: the strings lie one behind the other");

LNV_INLINE const char *lnv_date_style_string_(const LnvDateStyle *style, uint32_t index)
{
    const char *s;
    memcpy(&s, (const char *)style + offsetof(LnvDateStyle, months) + index * sizeof(s), sizeof(s));
    return s;
}

LNV_INLINE void lnv_date_style_set_string_(LnvDateStyle *style, uint32_t index, const char *s)
{
    memcpy((char *)style + offsetof(LnvDateStyle, months) + index * sizeof(s), &s, sizeof(s));
}

/*
 * Whether `s` can stand as string `index`: UTF-8 that is not too long, and a pattern with the parts that it needs and no others.
 * A name may be empty.
 */
bool lnv_date_style_string_ok_(uint32_t index, const char *s);

LNV_EXTERN_C_END

#endif /* LUNIVECT_SRC_CORE_DATE_PATTERN_H */
