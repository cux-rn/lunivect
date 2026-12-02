/*
 * Fuzz target: UTF-8 decoding / validation / sanitizing / UTF-16 round trip.
 * Invariants checked (abort on violation):
 *   - decoding always terminates and makes progress;
 *   - sanitize() output is always valid UTF-8;
 *   - validate(x) == true  <=>  sanitize(x) == x;
 *   - for valid input, UTF-8 -> UTF-16 -> UTF-8 is the identity.
 * SPDX-License-Identifier: MIT
 */
#include "lunivect/core.h"

#include <stdlib.h>
#include <string.h>

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    const char *s = (const char *)data;
    LnvStrBuf out;
    size_t off = 0, n16 = 0, n8 = 0;
    bool valid = lnv_utf8_validate(s, size, NULL);

    while (off < size) {
        size_t before = off;
        (void)lnv_utf8_decode(s, size, &off);
        if (off <= before || off > size) abort();
    }

    lnv_strbuf_init(&out, NULL);
    if (lnv_utf8_sanitize(s, size, &out) != LNV_OK) abort();
    if (!lnv_utf8_validate(lnv_strbuf_cstr(&out), out.len, NULL)) abort();
    if (valid != (out.len == size && (size == 0 || memcmp(out.data, s, size) == 0))) abort();
    lnv_strbuf_destroy(&out);

    if (valid && size < 4096) {
        uint16_t w[4096];
        char back[4096 * 3];
        if (lnv_utf8_to_utf16(s, size, w, 4096, &n16) != LNV_OK) abort();
        if (lnv_utf16_to_utf8(w, n16, back, sizeof(back), &n8) != LNV_OK) abort();
        if (n8 != size || (size != 0 && memcmp(back, s, size) != 0)) abort();
    }
    return 0;
}
