/*
 * Fuzz target: BCP-47 locale text-direction & POSIX/CSV locale converters (RFC-0026 §6.1, KI-297).
 * SPDX-License-Identifier: MIT
 *
 * Invariants checked (abort on violation):
 *   - always terminates and returns strictly LNV_LOCALE_DIRECTION_LTR or LNV_LOCALE_DIRECTION_RTL;
 *   - deterministic across repeated calls;
 *   - invariant under ASCII case folding and '-' <-> '_' separator substitution;
 *   - bounded scan never reads past LNV_LOCALE_TAG_MAX_LEN bytes;
 *   - POSIX conversion outputs valid NUL-terminated BCP-47 tags < LNV_LOCALE_TAG_MAX_LEN bytes;
 *   - POSIX env list & BCP-47 CSV parsers respect 64 tags / 4 KiB caps and NUL termination.
 */
#include "platform_internal.h"

#include <stdlib.h>
#include <string.h>

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    size_t cap = size <= 512u ? size : 512u;
    char buf[513];
    char flipped[513];
    char alt_sep[513];
    char posix_out[LNV_LOCALE_TAG_MAX_LEN];
    size_t posix_len = 0u;
    size_t i;
    LnvLocaleTextDirection d1, d2, dc, ds;
    LnvStrBuf sb;
    uint32_t cnt = 0u;
    bool explicit_c = false;

    if (cap > 0u) memcpy(buf, data, cap);
    buf[cap] = '\0';

    d1 = lnv_locale_text_direction(buf);
    d2 = lnv_locale_text_direction(buf);
    if (d1 != LNV_LOCALE_DIRECTION_LTR && d1 != LNV_LOCALE_DIRECTION_RTL) abort();
    if (d1 != d2) abort();

    for (i = 0u; i < cap; ++i) {
        unsigned char c = (unsigned char)buf[i];
        if (c >= 'a' && c <= 'z') flipped[i] = (char)(c - 'a' + 'A');
        else if (c >= 'A' && c <= 'Z') flipped[i] = (char)(c - 'A' + 'a');
        else flipped[i] = (char)c;

        if (c == '-') alt_sep[i] = '_';
        else if (c == '_') alt_sep[i] = '-';
        else alt_sep[i] = (char)c;
    }
    flipped[cap] = '\0';
    alt_sep[cap] = '\0';

    dc = lnv_locale_text_direction(flipped);
    ds = lnv_locale_text_direction(alt_sep);
    if (dc != d1) abort();
    if (ds != d1) abort();

    if (cap >= (size_t)LNV_LOCALE_TAG_MAX_LEN) {
        char exact[LNV_LOCALE_TAG_MAX_LEN];
        LnvLocaleTextDirection de;
        memcpy(exact, data, (size_t)LNV_LOCALE_TAG_MAX_LEN);
        de = lnv_locale_text_direction(exact);
        if (de != LNV_LOCALE_DIRECTION_LTR && de != LNV_LOCALE_DIRECTION_RTL) abort();
    }

    /* POSIX single-tag converter invariants. */
    if (lnv_locale_posix_to_bcp47_(buf, posix_out, &posix_len)) {
        LnvLocaleTextDirection dp;
        if (posix_len == 0u || posix_len >= (size_t)LNV_LOCALE_TAG_MAX_LEN) abort();
        if (posix_out[posix_len] != '\0') abort();
        dp = lnv_locale_text_direction(posix_out);
        if (dp != LNV_LOCALE_DIRECTION_LTR && dp != LNV_LOCALE_DIRECTION_RTL) abort();
    }

    /* POSIX env & BCP-47 CSV list parser bounds invariants. */
    lnv_strbuf_init(&sb, NULL);
    if (lnv_locale_from_posix_env_(buf, NULL, NULL, "en_US.UTF-8", &sb, &cnt, &explicit_c) != LNV_OK) abort();
    if (cnt > LNV_LOCALE_MAX_TAGS || sb.len > (size_t)LNV_LOCALE_MAX_BYTES) abort();
    if (sb.len > 0u && sb.data[sb.len - 1u] != '\0') abort();
    lnv_strbuf_clear(&sb);
    if (lnv_locale_from_bcp47_csv_(buf, &sb, &cnt, true) != LNV_OK) abort();
    if (cnt > LNV_LOCALE_MAX_TAGS || sb.len > (size_t)LNV_LOCALE_MAX_BYTES) abort();
    if (sb.len > 0u && sb.data[sb.len - 1u] != '\0') abort();
    lnv_strbuf_destroy(&sb);

    return 0;
}
