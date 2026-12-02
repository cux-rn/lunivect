/*
 * Lunivect Core - string views, string buffer, UTF-8/UTF-16, hashing, interning.
 * SPDX-License-Identifier: MIT
 */
#include "lunivect/core/text.h"

#include <stdio.h>
#include <string.h>

/* ==== String views ================================================================= */

LnvStr lnv_str_from_cstr(const char *s)
{
    return s != NULL ? lnv_str_make(s, strlen(s)) : lnv_str_make("", 0);
}

bool lnv_str_eq(LnvStr a, LnvStr b)
{
    return a.len == b.len && (a.len == 0 || memcmp(a.ptr, b.ptr, a.len) == 0);
}

int lnv_str_cmp(LnvStr a, LnvStr b)
{
    size_t n = a.len < b.len ? a.len : b.len;
    int c = n != 0 ? memcmp(a.ptr, b.ptr, n) : 0;
    if (c != 0) return c;
    return a.len < b.len ? -1 : (a.len > b.len ? 1 : 0);
}

bool lnv_str_starts_with(LnvStr s, LnvStr prefix)
{
    return prefix.len <= s.len && (prefix.len == 0 || memcmp(s.ptr, prefix.ptr, prefix.len) == 0);
}

bool lnv_str_ends_with(LnvStr s, LnvStr suffix)
{
    return suffix.len <= s.len && (suffix.len == 0 || memcmp(s.ptr + (s.len - suffix.len), suffix.ptr, suffix.len) == 0);
}

size_t lnv_str_find(LnvStr s, LnvStr needle)
{
    size_t i;
    if (needle.len == 0) return 0;
    if (needle.len > s.len) return SIZE_MAX;
    for (i = 0; i + needle.len <= s.len; ++i) {
        if (s.ptr[i] == needle.ptr[0] && memcmp(s.ptr + i, needle.ptr, needle.len) == 0) return i;
    }
    return SIZE_MAX;
}

size_t lnv_str_find_char(LnvStr s, char c)
{
    const void *p = s.len != 0 ? memchr(s.ptr, (unsigned char)c, s.len) : NULL;
    return p != NULL ? (size_t)((const char *)p - s.ptr) : SIZE_MAX;
}

LnvStr lnv_str_slice(LnvStr s, size_t begin, size_t end)
{
    if (end > s.len) end = s.len;
    if (begin > end) begin = end;
    return lnv_str_make(s.ptr + begin, end - begin);
}

/* ==== String buffer ================================================================= */

void lnv_strbuf_init(LnvStrBuf *b, const LnvAllocator *allocator)
{
    memset(b, 0, sizeof(*b));
    b->allocator = allocator != NULL ? allocator : lnv_default_allocator();
}

void lnv_strbuf_destroy(LnvStrBuf *b)
{
    if (b->data != NULL) lnv_free(b->allocator, b->data, b->capacity, 1u);
    b->data = NULL;
    b->len = b->capacity = 0;
}

void lnv_strbuf_clear(LnvStrBuf *b)
{
    b->len = 0;
    if (b->data != NULL) b->data[0] = '\0';
}

LnvResult lnv_strbuf_reserve(LnvStrBuf *b, size_t len)
{
    size_t need, cap;
    char *p;
    if (lnv_add_overflow_size(len, 1u, &need)) return LNV_ERR_OVERFLOW;
    if (need <= b->capacity) return LNV_OK;
    cap = b->capacity < 32u ? 32u : b->capacity + b->capacity / 2u;
    if (cap < need) cap = need;
    p = (char *)lnv_realloc(b->allocator, b->data, b->capacity, cap, 1u);
    if (p == NULL) return LNV_ERR_OUT_OF_MEMORY;
    if (b->data == NULL) p[0] = '\0';
    b->data = p;
    b->capacity = cap;
    return LNV_OK;
}

LnvResult lnv_strbuf_append(LnvStrBuf *b, LnvStr s)
{
    size_t new_len;
    LnvResult r;
    if (lnv_add_overflow_size(b->len, s.len, &new_len)) return LNV_ERR_OVERFLOW;
    r = lnv_strbuf_reserve(b, new_len);
    if (r != LNV_OK) return r;
    if (s.len != 0) memcpy(b->data + b->len, s.ptr, s.len);
    b->len = new_len;
    b->data[b->len] = '\0';
    return LNV_OK;
}

LnvResult lnv_strbuf_append_cstr(LnvStrBuf *b, const char *s)
{
    return lnv_strbuf_append(b, lnv_str_from_cstr(s));
}

LnvResult lnv_strbuf_append_char(LnvStrBuf *b, char c)
{
    return lnv_strbuf_append(b, lnv_str_make(&c, 1u));
}

LnvResult lnv_strbuf_appendfv(LnvStrBuf *b, const char *fmt, va_list args)
{
    va_list copy;
    int n;
    LnvResult r;
    va_copy(copy, args);
    n = vsnprintf(NULL, 0, fmt, copy);
    va_end(copy);
    if (n < 0) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_strbuf_reserve(b, b->len + (size_t)n);
    if (r != LNV_OK) return r;
    (void)vsnprintf(b->data + b->len, (size_t)n + 1u, fmt, args);
    b->len += (size_t)n;
    return LNV_OK;
}

LnvResult lnv_strbuf_appendf(LnvStrBuf *b, const char *fmt, ...)
{
    va_list args;
    LnvResult r;
    va_start(args, fmt);
    r = lnv_strbuf_appendfv(b, fmt, args);
    va_end(args);
    return r;
}

const char *lnv_strbuf_cstr(const LnvStrBuf *b)
{
    return b->data != NULL ? b->data : "";
}

/* ==== UTF-8 ========================================================================= */

uint32_t lnv_utf8_decode(const char *str, size_t len, size_t *offset)
{
    const unsigned char *s = (const unsigned char *)str;
    size_t i = *offset;
    uint32_t b0, cp;
    size_t need, k;
    unsigned char lower = 0x80, upper = 0xBF;

    LNV_ASSERT(i < len);
    b0 = s[i];
    if (b0 < 0x80u) { *offset = i + 1u; return b0; }
    if (b0 >= 0xC2u && b0 <= 0xDFu) { need = 1; cp = b0 & 0x1Fu; }
    else if (b0 >= 0xE0u && b0 <= 0xEFu) {
        need = 2; cp = b0 & 0x0Fu;
        if (b0 == 0xE0u) lower = 0xA0;
        if (b0 == 0xEDu) upper = 0x9F;   /* excludes surrogates */
    } else if (b0 >= 0xF0u && b0 <= 0xF4u) {
        need = 3; cp = b0 & 0x07u;
        if (b0 == 0xF0u) lower = 0x90;
        if (b0 == 0xF4u) upper = 0x8F;   /* <= U+10FFFF */
    } else {
        *offset = i + 1u;                /* 0x80..0xC1, 0xF5..0xFF */
        return LNV_REPLACEMENT_CHAR;
    }
    for (k = 1; k <= need; ++k) {
        unsigned char c;
        if (i + k >= len) { *offset = len; return LNV_REPLACEMENT_CHAR; }   /* truncated */
        c = s[i + k];
        if (c < lower || c > upper) { *offset = i + k; return LNV_REPLACEMENT_CHAR; }  /* do not consume c */
        lower = 0x80; upper = 0xBF;
        cp = (cp << 6) | (uint32_t)(c & 0x3Fu);
    }
    *offset = i + need + 1u;
    return cp;
}

size_t lnv_utf8_encode(uint32_t cp, char out[4])
{
    if (cp >= 0xD800u && cp <= 0xDFFFu) cp = LNV_REPLACEMENT_CHAR;
    if (cp > 0x10FFFFu) cp = LNV_REPLACEMENT_CHAR;
    if (cp < 0x80u) { out[0] = (char)cp; return 1; }
    if (cp < 0x800u) {
        out[0] = (char)(0xC0u | (cp >> 6));
        out[1] = (char)(0x80u | (cp & 0x3Fu));
        return 2;
    }
    if (cp < 0x10000u) {
        out[0] = (char)(0xE0u | (cp >> 12));
        out[1] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
        out[2] = (char)(0x80u | (cp & 0x3Fu));
        return 3;
    }
    out[0] = (char)(0xF0u | (cp >> 18));
    out[1] = (char)(0x80u | ((cp >> 12) & 0x3Fu));
    out[2] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
    out[3] = (char)(0x80u | (cp & 0x3Fu));
    return 4;
}

/* True if the sequence at `start` decoded to U+FFFD because it was invalid (not a literal U+FFFD). */
static bool lnv_utf8_was_invalid_(const char *s, size_t start, size_t end, uint32_t cp)
{
    return cp == LNV_REPLACEMENT_CHAR &&
           !(end - start == 3u && (unsigned char)s[start] == 0xEFu && (unsigned char)s[start + 1] == 0xBFu &&
             (unsigned char)s[start + 2] == 0xBDu);
}

bool lnv_utf8_validate(const char *s, size_t len, size_t *out_error_offset)
{
    size_t i = 0;
    while (i < len) {
        size_t start = i;
        uint32_t cp;
        if ((unsigned char)s[i] < 0x80u) { ++i; continue; }
        cp = lnv_utf8_decode(s, len, &i);
        if (lnv_utf8_was_invalid_(s, start, i, cp)) {
            if (out_error_offset != NULL) *out_error_offset = start;
            return false;
        }
    }
    return true;
}

size_t lnv_utf8_count(const char *s, size_t len)
{
    size_t i = 0, n = 0;
    while (i < len) { (void)lnv_utf8_decode(s, len, &i); ++n; }
    return n;
}

LnvResult lnv_utf8_sanitize(const char *s, size_t len, LnvStrBuf *out)
{
    size_t i = 0, run_start = 0;
    LnvResult r;
    while (i < len) {
        size_t start = i;
        uint32_t cp;
        if ((unsigned char)s[i] < 0x80u) { ++i; continue; }
        cp = lnv_utf8_decode(s, len, &i);
        if (lnv_utf8_was_invalid_(s, start, i, cp)) {
            r = lnv_strbuf_append(out, lnv_str_make(s + run_start, start - run_start));
            if (r != LNV_OK) return r;
            r = lnv_strbuf_append(out, LNV_STR("\xEF\xBF\xBD"));
            if (r != LNV_OK) return r;
            run_start = i;
        }
    }
    return lnv_strbuf_append(out, lnv_str_make(s + run_start, len - run_start));
}

LnvResult lnv_utf8_to_utf16(const char *s, size_t len, uint16_t *out, size_t out_cap, size_t *out_len)
{
    size_t i = 0, n = 0;
    while (i < len) {
        size_t start = i;
        uint32_t cp = lnv_utf8_decode(s, len, &i);
        size_t units = cp >= 0x10000u ? 2u : 1u;
        if (lnv_utf8_was_invalid_(s, start, i, cp)) { if (out_len) *out_len = 0; return LNV_ERR_INVALID_DATA; }
        if (out != NULL && n + units <= out_cap) {
            if (units == 1u) {
                out[n] = (uint16_t)cp;
            } else {
                cp -= 0x10000u;
                out[n] = (uint16_t)(0xD800u + (cp >> 10));
                out[n + 1u] = (uint16_t)(0xDC00u + (cp & 0x3FFu));
            }
        }
        n += units;
    }
    if (out_len != NULL) *out_len = n;
    return (out != NULL && n > out_cap) ? LNV_ERR_LIMIT_EXCEEDED : LNV_OK;
}

LnvResult lnv_utf16_to_utf8(const uint16_t *s, size_t len, char *out, size_t out_cap, size_t *out_len)
{
    size_t i = 0, n = 0;
    char buf[4];
    while (i < len) {
        uint32_t cp = s[i++];
        size_t k;
        if (cp >= 0xD800u && cp <= 0xDBFFu) {
            if (i >= len || s[i] < 0xDC00u || s[i] > 0xDFFFu) { if (out_len) *out_len = 0; return LNV_ERR_INVALID_DATA; }
            cp = 0x10000u + ((cp - 0xD800u) << 10) + (uint32_t)(s[i++] - 0xDC00u);
        } else if (cp >= 0xDC00u && cp <= 0xDFFFu) {
            if (out_len) *out_len = 0;
            return LNV_ERR_INVALID_DATA;
        }
        k = lnv_utf8_encode(cp, buf);
        if (out != NULL && n + k <= out_cap) memcpy(out + n, buf, k);
        n += k;
    }
    if (out_len != NULL) *out_len = n;
    return (out != NULL && n > out_cap) ? LNV_ERR_LIMIT_EXCEEDED : LNV_OK;
}

/* ==== Hashing ======================================================================= */

static uint64_t lnv_text_load_le64_(const unsigned char *p)
{
    return (uint64_t)p[0] | ((uint64_t)p[1] << 8) | ((uint64_t)p[2] << 16) | ((uint64_t)p[3] << 24) |
           ((uint64_t)p[4] << 32) | ((uint64_t)p[5] << 40) | ((uint64_t)p[6] << 48) | ((uint64_t)p[7] << 56);
}

static uint64_t lnv_text_rotl64_(uint64_t x, unsigned r)
{
    return (x << r) | (x >> (64u - r));
}

uint64_t lnv_hash_bytes(const void *data, size_t len, uint64_t seed)
{
    const unsigned char *p = (const unsigned char *)data;
    uint64_t h = seed ^ ((uint64_t)len * 0x9E3779B97F4A7C15ull);
    uint64_t tail = 0;
    size_t i;
    while (len >= 8u) {
        h ^= lnv_hash_u64(lnv_text_load_le64_(p));
        h = lnv_text_rotl64_(h, 27) * 0x9E3779B97F4A7C15ull + 0x632BE59BD9B4E019ull;
        p += 8;
        len -= 8u;
    }
    for (i = 0; i < len; ++i) tail |= (uint64_t)p[i] << (8u * i);
    h ^= lnv_hash_u64(tail ^ ((uint64_t)len << 56));
    return lnv_hash_u64(h);
}

/* ==== String interning ============================================================== */

typedef struct LnvStrInternEntry_ {
    const char *ptr;
    size_t len;
    uint64_t hash;
    uint32_t next;   /* next entry index + 1 with the same hash bucket key; 0 = end */
} LnvStrInternEntry_;

void lnv_str_intern_init(LnvStrIntern *in, const LnvAllocator *allocator, uint64_t seed)
{
    const LnvAllocator *a = allocator != NULL ? allocator : lnv_default_allocator();
    lnv_arena_init(&in->arena_, a, 16u * 1024u, 0);
    lnv_hashmap_u64_init(&in->map_, a);
    lnv_vec_init(&in->entries_, a, sizeof(LnvStrInternEntry_), LNV_ALIGNOF(LnvStrInternEntry_));
    in->seed_ = seed;
}

void lnv_str_intern_destroy(LnvStrIntern *in)
{
    lnv_vec_destroy(&in->entries_);
    lnv_hashmap_u64_destroy(&in->map_);
    lnv_arena_destroy(&in->arena_);
}

static uint32_t lnv_intern_lookup_(const LnvStrIntern *in, LnvStr s, uint64_t h, uint64_t *out_head)
{
    uint64_t head = 0;
    uint32_t idx;
    if (!lnv_hashmap_u64_get(&in->map_, h, &head)) head = 0;
    if (out_head != NULL) *out_head = head;
    for (idx = (uint32_t)head; idx != 0;) {
        const LnvStrInternEntry_ *e = LNV_VEC_AT(&in->entries_, const LnvStrInternEntry_, idx - 1u);
        if (e->hash == h && lnv_str_eq(lnv_str_make(e->ptr, e->len), s)) return idx;
        idx = e->next;
    }
    return 0;
}

LnvResult lnv_str_intern(LnvStrIntern *in, LnvStr s, uint32_t *out_id)
{
    uint64_t h = lnv_hash_bytes(s.ptr, s.len, in->seed_);
    uint64_t head;
    uint32_t id = lnv_intern_lookup_(in, s, h, &head);
    LnvStrInternEntry_ e;
    LnvResult r;
    if (id != 0) { *out_id = id; return LNV_OK; }
    if (in->entries_.count >= 0xFFFFFFFEu) return LNV_ERR_LIMIT_EXCEEDED;
    e.ptr = lnv_arena_strndup(&in->arena_, s.ptr, s.len);
    if (e.ptr == NULL) return LNV_ERR_OUT_OF_MEMORY;
    e.len = s.len;
    e.hash = h;
    e.next = (uint32_t)head;
    r = lnv_vec_push(&in->entries_, &e);
    if (r != LNV_OK) return r;
    id = (uint32_t)in->entries_.count;
    r = lnv_hashmap_u64_set(&in->map_, h, id);
    if (r != LNV_OK) { (void)lnv_vec_pop(&in->entries_, NULL); return r; }
    *out_id = id;
    return LNV_OK;
}

uint32_t lnv_str_intern_find(const LnvStrIntern *in, LnvStr s)
{
    return lnv_intern_lookup_(in, s, lnv_hash_bytes(s.ptr, s.len, in->seed_), NULL);
}

LnvStr lnv_str_intern_get(const LnvStrIntern *in, uint32_t id)
{
    const LnvStrInternEntry_ *e;
    if (id == 0 || id > in->entries_.count) return lnv_str_make("", 0);
    e = LNV_VEC_AT(&in->entries_, const LnvStrInternEntry_, id - 1u);
    return lnv_str_make(e->ptr, e->len);
}

uint32_t lnv_str_intern_count(const LnvStrIntern *in)
{
    return (uint32_t)in->entries_.count;
}
