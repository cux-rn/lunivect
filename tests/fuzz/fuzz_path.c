/*
 * Fuzz target: lnv_path_normalize.
 * Invariants checked (abort on violation) for every successful normalization:
 *   - output is not longer than input, is valid UTF-8, has no leading '/', no "." or ".."
 *     segments, no empty segments, no backslash or ':';
 *   - normalization is idempotent.
 * SPDX-License-Identifier: MIT
 */
#include "lunivect/core.h"

#include <stdlib.h>
#include <string.h>

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

static void check_segments(const char *p, size_t len)
{
    size_t i = 0;
    while (i < len) {
        size_t start = i, seg;
        while (i < len && p[i] != '/') ++i;
        seg = i - start;
        if (seg == 0) abort();
        if (seg == 1 && p[start] == '.') abort();
        if (seg == 2 && p[start] == '.' && p[start + 1] == '.') abort();
        if (i < len) ++i;
    }
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    char out[LNV_PATH_MAX_BYTES + 1];
    char again[LNV_PATH_MAX_BYTES + 1];
    size_t n = 0, n2 = 0;
    LnvResult r = lnv_path_normalize((const char *)data, size, out, sizeof(out), &n);
    if (r != LNV_OK) {
        if (n != 0) abort();
        return 0;
    }
    if (n == 0 || n > size || out[n] != '\0') abort();
    if (out[0] == '/') abort();
    if (memchr(out, '\\', n) != NULL || memchr(out, ':', n) != NULL) abort();
    if (!lnv_utf8_validate(out, n, NULL)) abort();
    check_segments(out, n);
    if (lnv_path_normalize(out, n, again, sizeof(again), &n2) != LNV_OK) abort();
    if (n2 != n || memcmp(out, again, n) != 0) abort();
    return 0;
}
