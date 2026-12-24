/*
 * Lunivect Core - natural order of names (RFC-0039 section 5.3).
 * SPDX-License-Identifier: MIT
 */
#include "lunivect/core/text.h"

#include <string.h>

/* The digits from `at` on, without zeros in front; `*at` moves behind them. */
static LnvStr text_natural_number_(LnvStr s, size_t *at)
{
    size_t begin;
    while (*at < s.len && s.ptr[*at] == '0') ++*at;
    begin = *at;
    while (*at < s.len && s.ptr[*at] >= '0' && s.ptr[*at] <= '9') ++*at;
    return lnv_str_make(s.ptr + begin, *at - begin);
}

int lnv_str_cmp_natural(LnvStr a, LnvStr b)
{
    size_t i = 0u, k = 0u;
    while (i < a.len && k < b.len) {
        unsigned char x = (unsigned char)a.ptr[i], y = (unsigned char)b.ptr[k];
        if (x >= '0' && x <= '9' && y >= '0' && y <= '9') {
            const LnvStr m = text_natural_number_(a, &i), n = text_natural_number_(b, &k);
            const int c = m.len != n.len ? (m.len < n.len ? -1 : 1) : lnv_str_cmp(m, n);
            if (c != 0) return c;
            continue;
        }
        if (x >= 'A' && x <= 'Z') x = (unsigned char)(x + ('a' - 'A'));
        if (y >= 'A' && y <= 'Z') y = (unsigned char)(y + ('a' - 'A'));
        if (x != y) return x < y ? -1 : 1;
        ++i;
        ++k;
    }
    if (i < a.len) return 1;
    if (k < b.len) return -1;
    return lnv_str_cmp(a, b);
}
