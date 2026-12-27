/*
 * Fuzz target: lnv_json_parse (T5-PAR-03, RFC-0039 section 3.1).
 * SPDX-License-Identifier: MIT
 *
 * Input: 1 byte (bits 0-2: flags, bit 3: small limits), then the text.
 * Checks: one allocation at most unless duplicate keys are searched, nothing left behind, an error has a place inside the
 * text, and an accepted text gives the same document again after it was written.
 */
#include "lunivect/core.h"

#include <stdlib.h>
#include <string.h>

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

#define FZ_CHECK(cond) do { if (!(cond)) abort(); } while (0)

typedef struct FzJsonAlloc {
    LnvAllocator iface;
    size_t live;
    uint32_t calls;
} FzJsonAlloc;

static void *fz_alloc(void *user, size_t size, size_t align)
{
    FzJsonAlloc *a = (FzJsonAlloc *)user;
    void *p = lnv_alloc(lnv_default_allocator(), size, align);
    if (p != NULL) { a->live += size; ++a->calls; }
    return p;
}

static void *fz_realloc(void *user, void *p, size_t old_size, size_t new_size, size_t align)
{
    FzJsonAlloc *a = (FzJsonAlloc *)user;
    void *q = lnv_realloc(lnv_default_allocator(), p, old_size, new_size, align);
    if (q != NULL) { a->live += new_size; a->live -= old_size; ++a->calls; }
    return q;
}

static void fz_free(void *user, void *p, size_t size, size_t align)
{
    if (p != NULL) ((FzJsonAlloc *)user)->live -= size;
    lnv_free(lnv_default_allocator(), p, size, align);
}

/* Independent slow exact-decimal/big-int oracle for JSON numbers (KI-1313). */
typedef struct FzNumScan {
    const char *text;
    size_t len, pos;
    bool comments;
} FzNumScan;

static bool fz_next_number(FzNumScan *sc, const char **out_ptr, size_t *out_len)
{
    while (sc->pos < sc->len) {
        const char c = sc->text[sc->pos];
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == ',' || c == ':' || c == '[' || c == ']' ||
            c == '{' || c == '}') {
            ++sc->pos;
        } else if (sc->comments && c == '/' && sc->pos + 1u < sc->len && sc->text[sc->pos + 1u] == '/') {
            sc->pos += 2u;
            while (sc->pos < sc->len && sc->text[sc->pos] != '\n' && sc->text[sc->pos] != '\r') ++sc->pos;
        } else if (sc->comments && c == '/' && sc->pos + 1u < sc->len && sc->text[sc->pos + 1u] == '*') {
            sc->pos += 2u;
            while (sc->pos + 1u < sc->len && !(sc->text[sc->pos] == '*' && sc->text[sc->pos + 1u] == '/')) ++sc->pos;
            sc->pos = sc->pos + 1u < sc->len ? sc->pos + 2u : sc->len;
        } else if (c == '"') {
            for (++sc->pos; sc->pos < sc->len && sc->text[sc->pos] != '"'; ++sc->pos) {
                if (sc->text[sc->pos] == '\\' && sc->pos + 1u < sc->len) ++sc->pos;
            }
            if (sc->pos < sc->len) ++sc->pos;
        } else if (c == '-' || (c >= '0' && c <= '9')) {
            const size_t start = sc->pos;
            while (sc->pos < sc->len) {
                const char x = sc->text[sc->pos];
                if ((x >= '0' && x <= '9') || x == '-' || x == '+' || x == '.' || x == 'e' || x == 'E') ++sc->pos;
                else break;
            }
            *out_ptr = sc->text + start;
            *out_len = sc->pos - start;
            return true;
        } else {
            ++sc->pos;
        }
    }
    return false;
}

static void fz_check_number_bigint(const char *s, size_t len, const LnvJsonValue *v)
{
    uint8_t digits[256];
    size_t nd = 0u, i = 0u, frac_len = 0u;
    bool neg = false, has_frac_or_exp = false, exp_neg = false, overflow = false;
    int64_t exp_val = 0, scale;
    uint32_t limbs[3] = {0u, 0u, 0u}; /* 96-bit unsigned big-int: holds well past UINT64_MAX */
    uint64_t mag = 0u;
    LnvResult want_ri, want_ru, got_ri, got_ru;
    int64_t want_i = 0, got_i = 0;
    uint64_t want_u = 0u, got_u = 0u;

    FZ_CHECK(len > 0u && len < sizeof(digits));
    if (s[i] == '-') { neg = true; ++i; }
    while (i < len && s[i] >= '0' && s[i] <= '9') digits[nd++] = (uint8_t)(s[i++] - '0');
    if (i < len && s[i] == '.') {
        has_frac_or_exp = true;
        ++i;
        while (i < len && s[i] >= '0' && s[i] <= '9') {
            digits[nd++] = (uint8_t)(s[i++] - '0');
            ++frac_len;
        }
    }
    if (i < len && (s[i] == 'e' || s[i] == 'E')) {
        has_frac_or_exp = true;
        ++i;
        if (i < len && (s[i] == '+' || s[i] == '-')) { exp_neg = s[i++] == '-'; }
        while (i < len && s[i] >= '0' && s[i] <= '9') {
            if (exp_val < 10000) exp_val = exp_val * 10 + (int64_t)(s[i] - '0');
            ++i;
        }
        if (exp_neg) exp_val = -exp_val;
    }
    FZ_CHECK(i == len);
    scale = exp_val - (int64_t)frac_len;
    while (nd > 0u && digits[nd - 1u] == 0u) {
        --nd;
        ++scale;
    }
    {
        size_t lead = 0u;
        while (lead < nd && digits[lead] == 0u) ++lead;
        if (lead > 0u) {
            memmove(digits, digits + lead, nd - lead);
            nd -= lead;
        }
    }
    if (nd == 0u) {
        want_ri = LNV_OK;
        want_ru = LNV_OK;
        want_i = 0;
        want_u = 0u;
    } else if (scale < 0) {
        want_ri = LNV_ERR_INVALID_DATA;
        want_ru = LNV_ERR_INVALID_DATA;
    } else {
        size_t k;
        int64_t z;
        for (k = 0u; k < nd && !overflow; ++k) {
            uint64_t carry = digits[k];
            uint32_t j;
            for (j = 0u; j < 3u; ++j) {
                const uint64_t cur = (uint64_t)limbs[j] * 10u + carry;
                limbs[j] = (uint32_t)cur;
                carry = cur >> 32;
            }
            if (carry != 0u) overflow = true;
        }
        for (z = 0; z < scale && !overflow; ++z) {
            uint64_t carry = 0u;
            uint32_t j;
            for (j = 0u; j < 3u; ++j) {
                const uint64_t cur = (uint64_t)limbs[j] * 10u + carry;
                limbs[j] = (uint32_t)cur;
                carry = cur >> 32;
            }
            if (carry != 0u) overflow = true;
        }
        if (limbs[2] != 0u) overflow = true;
        mag = ((uint64_t)limbs[1] << 32) | (uint64_t)limbs[0];
        if (has_frac_or_exp) {
            if (overflow || mag > UINT64_C(9007199254740992)) {
                want_ri = LNV_ERR_OVERFLOW;
                want_ru = LNV_ERR_OVERFLOW;
            } else {
                want_ri = LNV_OK;
                want_i = neg ? -(int64_t)mag : (int64_t)mag;
                want_ru = neg ? LNV_ERR_OVERFLOW : LNV_OK;
                want_u = neg ? 0u : mag;
            }
        } else {
            if (neg) {
                want_ru = LNV_ERR_OVERFLOW;
                if (!overflow && mag <= (uint64_t)INT64_MAX + 1u) {
                    want_ri = LNV_OK;
                    want_i = (int64_t)(0u - mag);
                } else {
                    want_ri = LNV_ERR_OVERFLOW;
                }
            } else {
                if (!overflow) {
                    want_ru = LNV_OK;
                    want_u = mag;
                } else {
                    want_ru = LNV_ERR_OVERFLOW;
                }
                if (!overflow && mag <= (uint64_t)INT64_MAX) {
                    want_ri = LNV_OK;
                    want_i = (int64_t)mag;
                } else {
                    want_ri = LNV_ERR_OVERFLOW;
                }
            }
        }
    }
    got_ri = lnv_json_get_i64(v, &got_i);
    got_ru = lnv_json_get_u64(v, &got_u);
    FZ_CHECK(got_ri == want_ri && got_i == want_i);
    FZ_CHECK(got_ru == want_ru && got_u == want_u);
}

/* Every question that can be asked about a value. Nesting is limited, so recursion is fine here. */
static uint32_t fz_walk(const LnvJsonValue *v, uint32_t depth, FzNumScan *scan)
{
    uint32_t i, total = 1;
    bool b;
    int64_t n;
    uint64_t u;
    double d;
    LnvStr s;
    const char *c;
    const LnvResult rs = lnv_json_get_string(v, &s);
    FZ_CHECK(depth <= LNV_JSON_DEFAULT_MAX_DEPTH + 1u);
    FZ_CHECK((lnv_json_get_bool(v, &b) == LNV_OK) == (lnv_json_type(v) == LNV_JSON_BOOL));
    FZ_CHECK((rs == LNV_OK) == (lnv_json_type(v) == LNV_JSON_STRING));
    FZ_CHECK(s.ptr != NULL && s.ptr[s.len] == '\0' && lnv_utf8_validate(s.ptr, s.len, NULL));
    if (lnv_json_get_cstr(v, &c) == LNV_OK) FZ_CHECK(rs == LNV_OK && strlen(c) == s.len);
    if (lnv_json_get_i64(v, &n) == LNV_OK && n >= 0) FZ_CHECK(lnv_json_get_u64(v, &u) == LNV_OK && u == (uint64_t)n);
    if (lnv_json_type(v) == LNV_JSON_INTEGER || lnv_json_type(v) == LNV_JSON_DOUBLE) {
        const char *np = NULL;
        size_t nl = 0u;
        FZ_CHECK(lnv_json_get_f64(v, &d) == LNV_OK && d - d == 0.0);
        FZ_CHECK(fz_next_number(scan, &np, &nl));
        fz_check_number_bigint(np, nl, v);
    }
    for (i = 0; i < lnv_json_count(v); ++i) {
        const LnvJsonValue *item = lnv_json_at(v, i);
        FZ_CHECK(item != NULL);
        if (lnv_json_type(v) == LNV_JSON_OBJECT) {
            const LnvStr key = lnv_json_key_at(v, i);
            FZ_CHECK(key.ptr[key.len] == '\0');
            if (i < 64u && strlen(key.ptr) == key.len) FZ_CHECK(lnv_json_find(v, key.ptr) >= item);   /* the last one with it */
        }
        total += fz_walk(item, depth + 1u, scan);
    }
    FZ_CHECK(lnv_json_at(v, i) == NULL);
    return total;
}

static void fz_write(const LnvJsonDoc *doc, uint32_t indent, LnvStrBuf *out)
{
    LnvJsonWriter w;
    FZ_CHECK(lnv_json_writer_init(&w, out, indent) == LNV_OK);
    FZ_CHECK(lnv_json_write_value(&w, lnv_json_root(doc)) == LNV_OK);
    FZ_CHECK(lnv_json_writer_finish(&w) == LNV_OK);
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    FzJsonAlloc a;
    LnvJsonParseDesc desc = lnv_json_parse_desc_default();
    LnvJsonDoc *doc = NULL, *again = NULL;
    LnvJsonError e;
    LnvResult r;
    if (size == 0u || size > (1u << 20)) return 0;
    memset(&a, 0, sizeof(a));
    a.iface = lnv_allocator_init();
    a.iface.alloc = fz_alloc;
    a.iface.realloc = fz_realloc;
    a.iface.free = fz_free;
    a.iface.user = &a;
    desc.flags = data[0] & 7u;
    if ((data[0] & 8u) != 0u) {
        desc.max_bytes = 4096u;
        desc.max_depth = 4u;
        desc.max_values = 16u;
    }
    r = lnv_json_parse(&a.iface, (const char *)data + 1, size - 1u, &desc, &doc, &e);
    FZ_CHECK((r == LNV_OK) == (doc != NULL) && e.message != NULL);
    if ((desc.flags & LNV_JSON_REJECT_DUPLICATE_KEYS) == 0u) FZ_CHECK(a.calls <= 1u);
    if (r != LNV_OK) {
        FZ_CHECK(r == LNV_ERR_PARSE || r == LNV_ERR_LIMIT_EXCEEDED || r == LNV_ERR_INVALID_DATA);
        FZ_CHECK(e.message[0] != '\0' && e.offset <= size - 1u && a.live == 0u);
        FZ_CHECK((e.line == 0u) == (e.column == 0u) && (e.line != 0u || size - 1u > desc.max_bytes));
        return 0;
    }
    {
        FzNumScan scan;
        const char *extra_p = NULL;
        size_t extra_l = 0u;
        scan.text = (const char *)data + 1;
        scan.len = size - 1u;
        scan.pos = 0u;
        scan.comments = (desc.flags & LNV_JSON_ALLOW_COMMENTS) != 0u;
        FZ_CHECK(a.live <= 64u + 16u * (size_t)fz_walk(lnv_json_root(doc), 1u, &scan) * 2u + size);
        FZ_CHECK(!fz_next_number(&scan, &extra_p, &extra_l));
    }
    if ((data[0] & 8u) == 0u) {
        LnvStrBuf compact, pretty, copy;
        lnv_strbuf_init(&compact, NULL);
        lnv_strbuf_init(&pretty, NULL);
        lnv_strbuf_init(&copy, NULL);
        fz_write(doc, 0u, &compact);
        fz_write(doc, data[0] >> 5, &pretty);
        desc.flags &= LNV_JSON_REJECT_DUPLICATE_KEYS;
        FZ_CHECK(lnv_json_parse(NULL, pretty.data, pretty.len, &desc, &again, NULL) == LNV_OK);
        fz_write(again, 0u, &copy);
        FZ_CHECK(copy.len == compact.len && memcmp(copy.data, compact.data, copy.len) == 0);
        lnv_json_doc_destroy(again);
        lnv_strbuf_destroy(&compact);
        lnv_strbuf_destroy(&pretty);
        lnv_strbuf_destroy(&copy);
    }
    lnv_json_doc_destroy(doc);
    FZ_CHECK(a.live == 0u);
    return 0;
}
