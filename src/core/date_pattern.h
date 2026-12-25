/*
 * Lunivect Core - internal: the parts of a pattern of LnvDateStyle (RFC-0041 section 3.1).
 * SPDX-License-Identifier: MIT
 * Not installed. Also used by src/platform, which makes such patterns, and by src/ui, which edits a date part by part.
 */
#ifndef LUNIVECT_SRC_CORE_DATE_PATTERN_H
#define LUNIVECT_SRC_CORE_DATE_PATTERN_H

#include "lunivect/core/date.h"
#include "lunivect/core/text.h"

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

LNV_EXTERN_C_END

#endif /* LUNIVECT_SRC_CORE_DATE_PATTERN_H */
