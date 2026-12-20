/*
 * Fuzz target: BCP-47 locale text-direction helper (`lnv_locale_text_direction`, RFC-0026 §6.1).
 * SPDX-License-Identifier: MIT
 *
 * Invariants checked (abort on violation):
 *   - always terminates and returns strictly LNV_LOCALE_DIRECTION_LTR or LNV_LOCALE_DIRECTION_RTL;
 *   - deterministic across repeated calls;
 *   - invariant under ASCII case folding;
 *   - invariant under '-' <-> '_' separator substitution;
 *   - bounded scan never reads past LNV_LOCALE_TAG_MAX_LEN bytes.
 */
#include "lunivect/platform.h"

#include <stdlib.h>
#include <string.h>

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    size_t cap = size <= 512u ? size : 512u;
    char buf[513];
    char flipped[513];
    char alt_sep[513];
    size_t i;
    LnvLocaleTextDirection d1, d2, dc, ds;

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

    /* Also exercise non-NUL-terminated 256-byte window boundary when cap >= 256. */
    if (cap >= (size_t)LNV_LOCALE_TAG_MAX_LEN) {
        char exact[LNV_LOCALE_TAG_MAX_LEN];
        LnvLocaleTextDirection de;
        memcpy(exact, data, (size_t)LNV_LOCALE_TAG_MAX_LEN);
        de = lnv_locale_text_direction(exact);
        if (de != LNV_LOCALE_DIRECTION_LTR && de != LNV_LOCALE_DIRECTION_RTL) abort();
    }

    return 0;
}
