/*
 * Fuzz target: OS/locale date & time pattern converters and LnvDateStyle assembly (src/platform/date_style.c).
 * SPDX-License-Identifier: MIT
 *
 * Invariants checked (abort on violation):
 *   - zero crashes, UB, out-of-bounds reads, or heap leaks under LnvTrackingAllocator;
 *   - lnv_date_pat_from_letters_ and lnv_date_pat_from_strftime_ always keep len <= LNV_DATE_STR_MAX_BYTES_
 *     and NUL-terminate text[len];
 *   - lnv_date_raw_finish_ produces valid NUL-terminated UTF-8 strings for every slot of LnvDateStyle,
 *     and every resulting pattern formats cleanly with lnv_date_time_format.
 */
#include "date_style.h"

#include <stdlib.h>
#include <string.h>

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

#define ENSURE(cond) do { if (!(cond)) abort(); } while (0)

static void check_pat(const LnvDatePat_ *p)
{
    ENSURE(p->len <= LNV_DATE_STR_MAX_BYTES_);
    ENSURE(p->text[p->len] == '\0');
    ENSURE(strlen(p->text) == p->len);
}

static char *dup_cstr(const uint8_t *p, size_t n)
{
    char *s = (char *)malloc(n + 1u);
    ENSURE(s != NULL);
    if (n > 0u) memcpy(s, p, n);
    s[n] = '\0';
    return s;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    enum { MAX_PARTS = 16 };
    const uint8_t *parts[MAX_PARTS];
    size_t lens[MAX_PARTS];
    size_t nparts = 0u, pos = 0u, cap = size > 4096u ? 4096u : size;
    LnvTrackingAllocator tr;
    LnvAllocStats ast;
    LnvDateRaw_ raw;
    LnvDatePat_ pat;
    LnvDateStyle style = *lnv_date_style_default();
    LnvStrBuf out_text;
    LnvDateTime sample;
    char *c0 = NULL, *c1 = NULL, *c2 = NULL, *c3 = NULL;
    uint32_t i;

    while (pos < cap && nparts < MAX_PARTS) {
        const uint8_t *sep = (const uint8_t *)memchr(data + pos, 0xFF, cap - pos);
        size_t len = sep != NULL ? (size_t)(sep - (data + pos)) : (cap - pos);
        parts[nparts] = data + pos;
        lens[nparts] = len;
        nparts++;
        pos += len + (sep != NULL ? 1u : 0u);
    }
    if (nparts == 0u) {
        parts[0] = (const uint8_t *)"";
        lens[0] = 0u;
        nparts = 1u;
    }

    c0 = dup_cstr(parts[0], lens[0]);
    c1 = dup_cstr(nparts > 1u ? parts[1] : parts[0], nparts > 1u ? lens[1] : lens[0]);
    c2 = dup_cstr(nparts > 2u ? parts[2] : parts[0], nparts > 2u ? lens[2] : lens[0]);
    c3 = dup_cstr(nparts > 3u ? parts[3] : parts[0], nparts > 3u ? lens[3] : lens[0]);

    lnv_date_pat_from_letters_(&pat, c0);
    check_pat(&pat);
    lnv_date_pat_from_strftime_(&pat, c0);
    check_pat(&pat);

    ENSURE(lnv_tracking_allocator_init(&tr, lnv_default_allocator()) == LNV_OK);
    lnv_date_raw_init_(&raw, &tr.iface);
    lnv_strbuf_init(&out_text, &tr.iface);

    for (i = 0u; i < nparts; ++i) {
        uint32_t slot = i % LNV_DATE_STR_COUNT_;
        lnv_date_raw_set_(&raw, slot, (const char *)parts[i], lens[i]);
        if (lens[i] >= 2u) {
            uint16_t u16[128];
            size_t u16_n = lens[i] / 2u;
            if (u16_n > 128u) u16_n = 128u;
            memcpy(u16, parts[i], u16_n * sizeof(uint16_t));
            lnv_date_raw_set_utf16_(&raw, (slot + 1u) % LNV_DATE_STR_COUNT_, u16, u16_n);
        }
    }

    lnv_date_raw_set_letters_(&raw, LNV_DATE_STR_DATE_, c0);
    lnv_date_raw_set_letters_(&raw, LNV_DATE_STR_MONTH_YEAR_, c1);
    lnv_date_raw_set_letters_(&raw, LNV_DATE_STR_FULL_DATE_, c2);
    lnv_date_raw_set_letters_(&raw, LNV_DATE_STR_TIME_, c3);
    lnv_date_raw_set_letters_(&raw, LNV_DATE_STR_TIME_SECONDS_, c0);

    if (size > 0u && (data[0] & 1u) != 0u) {
        lnv_date_raw_set_posix_(&raw, c0, c1, c2, c3);
    }

    ENSURE(lnv_date_raw_finish_(&raw, &style, &out_text) == LNV_OK);

    memset(&sample, 0, sizeof(sample));
    sample.date.year = 2027;
    sample.date.month = 1u;
    sample.date.day = 2u;
    sample.time.hour = 15u;
    sample.time.minute = 4u;
    sample.time.second = 5u;

    for (i = 0u; i < LNV_DATE_STR_COUNT_; ++i) {
        const char *s = lnv_date_style_string_(&style, i);
        ENSURE(s != NULL);
        ENSURE(lnv_utf8_validate(s, strlen(s), NULL));
        if (i >= LNV_DATE_STR_DATE_) {
            char fmt[512];
            size_t flen = 0u;
            LnvResult fr = lnv_date_time_format(sample, s, &style, fmt, sizeof(fmt), &flen);
            ENSURE(fr == LNV_OK || fr == LNV_ERR_LIMIT_EXCEEDED);
        }
    }

    lnv_date_raw_destroy_(&raw);
    lnv_strbuf_destroy(&out_text);
    lnv_tracking_allocator_stats(&tr, &ast);
    lnv_tracking_allocator_destroy(&tr);
    ENSURE(ast.live_bytes == 0u);

    free(c0);
    free(c1);
    free(c2);
    free(c3);
    return 0;
}
