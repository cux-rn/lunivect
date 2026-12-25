/*
 * Fuzz target: what lnv_collator_* does with text before the system sees it (src/platform/collate.c, locale.c).
 * SPDX-License-Identifier: MIT
 *
 * Input: one byte that selects the part, then the text, for two strings with a 0xFF between them if there is one.
 * Invariants checked (abort on violation):
 *   - a language tag: the name for newlocale is NUL-terminated, ends with ".UTF-8" (and "@latin" or the modifier of the user)
 *     and does not depend on what is behind it in the buffer;
 *   - a string is cut at the limit or at most 3 bytes before it, and never in the middle of a character of valid UTF-8;
 *   - in UTF-16 it has as many units as a decoder says that has nothing to do with this one, and none is a lone surrogate;
 *   - with the count of digits before each number, strcmp says the same as a comparison number by number;
 *   - lnv_collator_compare and lnv_collator_sort say the same, forward and backward, and 0 only for identical strings.
 */
#include "collate_internal.h"
#include "platform_internal.h"

#include <stdlib.h>
#include <string.h>

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

#define ENSURE(condition) do { if (!(condition)) abort(); } while (0)

/* A block of its own, so that the sanitizer sees a byte that is read behind it. */
static char *own_copy(const uint8_t *data, size_t size, bool terminate)
{
    char *p = (char *)malloc(size + (terminate ? 1u : 0u) + (size == 0u ? 1u : 0u));
    ENSURE(p != NULL);
    if (size > 0u) memcpy(p, data, size);
    if (terminate) p[size] = '\0';
    return p;
}

static void check_tag(const char *tag, const char *user)
{
    char a[64], b[64], small[12];
    const char *end;
    memset(a, 'A', sizeof(a));
    memset(b, 'B', sizeof(b));
    if (!lnv_locale_tag_ok_(tag)) return;
    if (!lnv_locale_posix_name_(tag, user, a, sizeof(a))) return;
    ENSURE(lnv_locale_posix_name_(tag, user, b, sizeof(b)));
    ENSURE(memchr(a, '\0', sizeof(a)) != NULL && strcmp(a, b) == 0);
    end = strstr(a, ".UTF-8");
    ENSURE(end != NULL && end - a >= 4 && (a[2] == '_' || a[3] == '_') && (end[6] == '\0' || strcmp(end + 6, "@latin") == 0));
    ENSURE(lnv_locale_posix_name_(tag, user, small, sizeof(small)) == (strlen(a) < sizeof(small)));
}

/* From the table of well-formed sequences in the Unicode standard; an ill-formed one ends before the first wrong byte. */
static size_t second_decoder(LnvStr s, bool *out_valid)
{
    const unsigned char *p = (const unsigned char *)s.ptr;
    size_t i = 0u, units = 0u;
    *out_valid = true;
    while (i < s.len) {
        const unsigned c = p[i];
        size_t more = c < 0x80u ? 0u : c >= 0xC2u && c <= 0xDFu ? 1u : c >= 0xE0u && c <= 0xEFu ? 2u : c >= 0xF0u && c <= 0xF4u ? 3u : 4u, k = 0u;
        const unsigned low = c == 0xE0u ? 0xA0u : c == 0xF0u ? 0x90u : 0x80u, high = c == 0xEDu ? 0x9Fu : c == 0xF4u ? 0x8Fu : 0xBFu;
        if (more == 4u) {
            more = 0u;
            *out_valid = false;
        }
        while (k < more && i + 1u + k < s.len && p[i + 1u + k] >= (k == 0u ? low : 0x80u) && p[i + 1u + k] <= (k == 0u ? high : 0xBFu)) ++k;
        if (k < more) *out_valid = false;
        units += more == 3u && k == 3u ? 2u : 1u;
        i += 1u + k;
    }
    return units;
}

static void check_text(LnvStr whole)
{
    const LnvStr s = lnv_collate_cut_(whole);
    uint16_t units[LNV_COLLATE_MAX_BYTES + 1u];
    bool whole_valid, valid;
    size_t n, i;
    ENSURE(s.ptr == whole.ptr && s.len <= whole.len && (whole.len > LNV_COLLATE_MAX_BYTES ? s.len <= LNV_COLLATE_MAX_BYTES && s.len + 3u >= LNV_COLLATE_MAX_BYTES : s.len == whole.len));
    (void)second_decoder(whole, &whole_valid);
    n = second_decoder(s, &valid);
    ENSURE(valid || !whole_valid);
    units[LNV_COLLATE_MAX_BYTES] = 0x1234u;
    ENSURE(lnv_collate_utf16_(s, units) == n && units[LNV_COLLATE_MAX_BYTES] == 0x1234u);
    for (i = 0u; i < n; ++i) {
        if (units[i] >= 0xD800u && units[i] < 0xDC00u) {
            ENSURE(i + 1u < n && units[i + 1u] >= 0xDC00u && units[i + 1u] < 0xE000u);
            ++i;
        } else {
            ENSURE(units[i] < 0xDC00u || units[i] >= 0xE000u);
        }
    }
}

static bool is_digit(LnvStr s, size_t i) { return i < s.len && s.ptr[i] >= '0' && s.ptr[i] <= '9'; }

/*
 * Character by character, and a number as one of them. A number and another character are in the order of a digit and that
 * character; which digit that is matters for none, because none is between two digits.
 */
static int second_compare(LnvStr a, LnvStr b)
{
    size_t i = 0u, k = 0u;
    while (i < a.len && k < b.len) {
        if (is_digit(a, i) && is_digit(b, k)) {
            size_t m = 0u, n = 0u, d;
            while (a.ptr[i] == '0' && is_digit(a, i + 1u)) ++i;
            while (b.ptr[k] == '0' && is_digit(b, k + 1u)) ++k;
            while (is_digit(a, i + m)) ++m;
            while (is_digit(b, k + n)) ++n;
            if (m != n) return m < n ? -1 : 1;
            for (d = 0u; d < m; ++d) {
                if (a.ptr[i + d] != b.ptr[k + d]) return a.ptr[i + d] < b.ptr[k + d] ? -1 : 1;
            }
            i += m;
            k += n;
        } else {
            const unsigned char x = a.ptr[i] != '\0' ? (unsigned char)a.ptr[i] : 1u, y = b.ptr[k] != '\0' ? (unsigned char)b.ptr[k] : 1u;
            if (x != y) return x < y ? -1 : 1;
            ++i;
            ++k;
        }
    }
    return (i < a.len) - (k < b.len);
}

static int sign_of(int x) { return (x > 0) - (x < 0); }

static void check_numbers(LnvStr a, LnvStr b)
{
    char x[LNV_COLLATE_SPELLED_MAX_ + 1u], y[LNV_COLLATE_SPELLED_MAX_ + 1u];
    size_t n, m;   /* not in one expression with strlen, which a compiler may call first */
    x[LNV_COLLATE_SPELLED_MAX_] = y[LNV_COLLATE_SPELLED_MAX_] = '#';
    a = lnv_collate_cut_(a);
    b = lnv_collate_cut_(b);
    n = lnv_collate_spell_numbers_(a, 0u, x);
    m = lnv_collate_spell_numbers_(b, 0u, y);
    ENSURE(n == strlen(x) && m == strlen(y));
    ENSURE(x[LNV_COLLATE_SPELLED_MAX_] == '#' && y[LNV_COLLATE_SPELLED_MAX_] == '#');
    ENSURE(sign_of(strcmp(x, y)) == second_compare(a, b));
    n = lnv_collate_spell_numbers_(a, LNV_COLLATE_DIGITS_AS_TEXT, x);
    ENSURE(n == a.len && strlen(x) == a.len);
}

static void check_order(uint32_t flags, LnvStr a, LnvStr b)
{
    LnvCollatorDesc d = lnv_collator_desc_default();
    LnvCollator *c = NULL;
    LnvStr items[3];
    uint32_t order[3], rank[3];
    int r;
    d.flags = flags;
    d.language = "zh-CN";
    if (lnv_collator_create(&d, &c) != LNV_OK) return;   /* Android: there is no Java here */
    r = sign_of(lnv_collator_compare(c, a, b));
    items[0] = b;
    items[1] = a;
    items[2] = b;
    ENSURE((r == 0) == lnv_str_eq(a, b) && sign_of(lnv_collator_compare(c, b, a)) == -r && lnv_collator_compare(c, a, a) == 0);
    ENSURE(lnv_collator_sort(c, items, 3u, order, rank) == LNV_OK && rank[0] == rank[2] && sign_of((int)rank[1] - (int)rank[0]) == r);
    ENSURE(order[0] == (r < 0 ? 1u : 0u) && order[2] == (r > 0 ? 1u : 2u));
    lnv_collator_destroy(c);
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    const uint8_t *between;
    size_t first, second;
    char *a, *b;
    uint8_t part;
    if (size == 0u) return 0;
    part = data[0];
    ++data;
    --size;
    between = size > 0u ? (const uint8_t *)memchr(data, 0xFF, size) : NULL;
    first = between != NULL ? (size_t)(between - data) : size;
    second = between != NULL ? size - first - 1u : 0u;
    a = own_copy(data, first, part % 4u == 0u);
    b = own_copy(between != NULL ? between + 1 : data, second, part % 4u == 0u);
    if (part % 4u == 0u) {
        check_tag(a, second > 0u ? b : NULL);
    } else if (part % 4u == 1u) {
        check_text(lnv_str_make(a, first));
        check_text(lnv_str_make(b, second));
    } else if (part % 4u == 2u) {
        check_numbers(lnv_str_make(a, first), lnv_str_make(b, second));
    } else {
        check_order(part & 4u ? LNV_COLLATE_DIGITS_AS_TEXT : 0u, lnv_str_make(a, first), lnv_str_make(b, second));
    }
    free(a);
    free(b);
    return 0;
}
