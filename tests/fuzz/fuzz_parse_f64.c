/*
 * Fuzz target: C-locale decimal float parsing & formatting (lnv_parse_f64, lnv_format_f64; src/core/text.c).
 * SPDX-License-Identifier: MIT
 *
 * Invariants checked (abort on violation):
 *   - never reads past [data, data + len) (allocated in an exact-sized buffer for ASan);
 *   - LNV_OK always yields a finite double with 1 <= consumed <= len, and 17-digit formatting
 *     round-trips bit-identically (including signed zero);
 *   - LNV_ERR_LIMIT_EXCEEDED always yields +-inf;
 *   - LNV_ERR_INVALID_DATA never yields NaN;
 *   - lnv_format_f64 length-query mode matches exact buffer write and rejects short buffers.
 */
#include "lunivect/core.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

#define ENSURE(cond) do { if (!(cond)) abort(); } while (0)

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    size_t len = size > 4096u ? 4096u : size;
    char *exact = (char *)calloc(len > 0u ? len : 1u, 1u); /* malloc: GCC in release builds warns of the one unused byte */
    double v = 0.0;
    size_t consumed = 0u;
    LnvResult r;

    ENSURE(exact != NULL);
    if (len > 0u) memcpy(exact, data, len);

    r = lnv_parse_f64(exact, len, &v, &consumed);
    if (r == LNV_OK) {
        char buf[64];
        size_t flen = 0u, need = 0u, c2 = 0u;
        double v2 = 0.0;
        int digits = (len > 0u ? (int)((unsigned char)exact[0] % 17u) : 6) + 1;

        ENSURE(consumed >= 1u && consumed <= len);
        ENSURE(isfinite(v));

        ENSURE(lnv_format_f64(v, 17, buf, sizeof(buf), &flen) == LNV_OK);
        ENSURE(flen > 0u && flen < sizeof(buf) && strlen(buf) == flen);
        ENSURE(lnv_parse_f64(buf, flen, &v2, &c2) == LNV_OK);
        ENSURE(c2 == flen);
        ENSURE(v2 == v && signbit(v2) == signbit(v));

        ENSURE(lnv_format_f64(v, digits, NULL, 0u, &need) == LNV_ERR_LIMIT_EXCEEDED);
        ENSURE(need > 0u && need < sizeof(buf));
        ENSURE(lnv_format_f64(v, digits, buf, need, &flen) == LNV_ERR_LIMIT_EXCEEDED);
        ENSURE(flen == need && buf[0] == '\0');
        ENSURE(lnv_format_f64(v, digits, buf, need + 1u, &flen) == LNV_OK);
        ENSURE(flen == need && strlen(buf) == need);
    } else if (r == LNV_ERR_LIMIT_EXCEEDED) {
        ENSURE(isinf(v));
        ENSURE(consumed >= 1u && consumed <= len);
    } else {
        ENSURE(r == LNV_ERR_INVALID_DATA);
        ENSURE(!isnan(v));
    }

    free(exact);
    return 0;
}
