/*
 * Fuzz target: lnv_date_time_parse, lnv_date_time_to_iso and lnv_date_time_format (RFC-0041 section 13.1).
 * SPDX-License-Identifier: MIT
 *
 * Invariants checked (abort on violation):
 *   - what is accepted as a date is valid, and written again it is the same text, byte for byte;
 *   - a pattern gives the same length with every buffer, and never writes behind it;
 *   - the output has nothing that is neither in the pattern nor in the style: no NUL before its end.
 */
#include "lunivect/core.h"

#include <stdlib.h>
#include <string.h>

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

#define ENSURE(condition) do { if (!(condition)) abort(); } while (0)

static void check_text(const char *text, size_t len)
{
    LnvDateTime v;
    LnvDateParts parts = 0u;
    char again[20];
    size_t n = 0u;
    if (lnv_date_time_parse(text, len, &v, &parts) != LNV_OK) return;
    ENSURE((parts & LNV_DATE_PARTS_DATE) != 0u ? lnv_date_is_valid(v.date) : v.date.year == 0 && v.date.month == 0u && v.date.day == 0u);
    ENSURE(lnv_time_is_valid(v.time));
    ENSURE(lnv_date_time_to_iso(v, parts, again, sizeof(again), &n) == LNV_OK && n == len && memcmp(again, text, len) == 0);
}

static void check_pattern(const char *pattern)
{
    LnvDateTime v;
    size_t need = 0u, len = 0u;
    char *exact;
    LnvResult r;
    memset(&v, 0, sizeof(v));
    v.date.year = 987;
    v.date.month = 9u;
    v.date.day = 30u;
    v.time.hour = 21u;
    v.time.minute = 5u;
    v.time.second = 59u;
    r = lnv_date_time_format(v, pattern, NULL, NULL, 0u, &need);
    if (r == LNV_ERR_INVALID_ARGUMENT) {
        char small[4] = "abc";
        ENSURE(lnv_date_time_format(v, pattern, NULL, small, sizeof(small), &len) == r && strcmp(small, "abc") == 0);
        return;
    }
    ENSURE(r == LNV_ERR_LIMIT_EXCEEDED && need <= 9u * strlen(pattern));   /* "September" for one letter would be the most */
    exact = (char *)malloc(need + 1u);                                     /* the sanitizer watches the end of it */
    ENSURE(exact != NULL);
    ENSURE(lnv_date_time_format(v, pattern, NULL, exact, need + 1u, &len) == LNV_OK && len == need && strlen(exact) == need);
    if (need > 0u) ENSURE(lnv_date_time_format(v, pattern, NULL, exact, need, &len) == LNV_ERR_LIMIT_EXCEEDED && len == need && exact[0] == '\0');
    free(exact);
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    char *copy;
    if (size > 4096u) return 0;
    copy = (char *)malloc(size + 1u);
    if (copy == NULL) return 0;
    if (size > 0u) memcpy(copy, data, size);
    copy[size] = '\0';
    check_text(copy, size);
    check_pattern(copy);
    free(copy);
    return 0;
}
