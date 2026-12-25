/*
 * Lunivect Platform - internal: how the systems write dates, turned into an LnvDateStyle (RFC-0041 section 4).
 * SPDX-License-Identifier: MIT
 * Not installed. The conversions are pure functions and unit-tested on every system.
 */
#ifndef LUNIVECT_SRC_PLATFORM_DATE_STYLE_H
#define LUNIVECT_SRC_PLATFORM_DATE_STYLE_H

#include "../core/date_pattern.h"
#include "lunivect/platform.h"

LNV_EXTERN_C_BEGIN

/* A pattern of LnvDateStyle that is being written. Empty: there is none. */
typedef struct LnvDatePat_ {
    char text[LNV_DATE_STR_MAX_BYTES_ + 1u];
    uint32_t len;
    bool quoted;
    bool bad;            /* too long */
} LnvDatePat_;

/*
 * From the letters of Windows ("dd.MM.yyyy", "tt h:mm") and of CLDR, which Android, macOS and iOS use ("d. MMM y", "h:mm a").
 * Years always become four digits. Parts that LnvDateStyle does not know, such as the era, are left out.
 */
void lnv_date_pat_from_letters_(LnvDatePat_ *out, const char *text);
/* From strftime ("%d.%m.%Y"), as in the LC_TIME of glibc. */
void lnv_date_pat_from_strftime_(LnvDatePat_ *out, const char *text);

/* What a system says about one language. A string that it does not have stays empty; then a default takes its place. */
typedef struct LnvDateRaw_ {
    LnvStrBuf text;
    size_t at[LNV_DATE_STR_COUNT_];   /* where the string begins, plus 1; 0: it was not given */
    LnvWeekday first_day_of_week;
    LnvResult result;                 /* the first error (out of memory); later calls do nothing */
} LnvDateRaw_;

void lnv_date_raw_init_(LnvDateRaw_ *raw, const LnvAllocator *allocator);
void lnv_date_raw_destroy_(LnvDateRaw_ *raw);
/* `index` is LNV_DATE_STR_*_. A string that is empty, too long or not UTF-8 is as good as none. */
void lnv_date_raw_set_(LnvDateRaw_ *raw, uint32_t index, const char *text, size_t len);
void lnv_date_raw_set_utf16_(LnvDateRaw_ *raw, uint32_t index, const uint16_t *text, size_t len);
/* The patterns, as lnv_date_pat_from_letters_ takes them. */
void lnv_date_raw_set_letters_(LnvDateRaw_ *raw, uint32_t index, const char *text);
/* All patterns from what glibc has: D_FMT, D_T_FMT, T_FMT, T_FMT_AMPM. There is none for a month or with the day of the week. */
void lnv_date_raw_set_posix_(LnvDateRaw_ *raw, const char *d_fmt, const char *d_t_fmt, const char *t_fmt, const char *t_fmt_ampm);
/* The strings behind each other in `out_text`, and `out_style` pointing there. On error both stay as they were. */
LnvResult lnv_date_raw_finish_(LnvDateRaw_ *raw, LnvDateStyle *out_style, LnvStrBuf *out_text);

/* "de-DE" or "zh" to a name of a glibc locale without its codeset, "de_DE" or "zh_CN". false: no idea. */
bool lnv_date_posix_locale_(const char *language, const char *lc_time, char *out, size_t cap);

#if defined(__ANDROID__)
/* `context` (an android.content.Context) may be NULL: then the clock is the one of the language. */
LnvResult lnv_date_android_jni_(void *jni_env, void *context, const char *language, LnvDateRaw_ *raw);
LnvResult lnv_android_date_ask_(LnvPlatform *platform, const char *language, LnvDateRaw_ *raw);
#endif

LNV_EXTERN_C_END

#endif /* LUNIVECT_SRC_PLATFORM_DATE_STYLE_H */
