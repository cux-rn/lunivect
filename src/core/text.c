/*
 * Lunivect Core - string views, string buffer, UTF-8/UTF-16, hashing, interning.
 * SPDX-License-Identifier: MIT
 */
#include "lunivect/core/text.h"
#include "lunivect/core/thread.h"

#include <errno.h>
#include <float.h>
#include <locale.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if defined(__APPLE__)
#  include <xlocale.h>
#endif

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
    if (b == NULL) return;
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
    const uintptr_t first = (uintptr_t)b->data, at = (uintptr_t)s.ptr;
    const bool own = b->data != NULL && at >= first && at - first < b->len; /* the text moves when it grows */
    size_t new_len;
    LnvResult r;
    if (lnv_add_overflow_size(b->len, s.len, &new_len)) return LNV_ERR_OVERFLOW;
    r = lnv_strbuf_reserve(b, new_len);
    if (r != LNV_OK) return r;
    if (own) s.ptr = b->data + (at - first);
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

uint64_t lnv_hash_bytes(const void *data, size_t len, uint64_t seed)
{
    const unsigned char *p = (const unsigned char *)data;
    uint64_t h = seed ^ ((uint64_t)len * 0x9E3779B97F4A7C15ull);
    uint64_t tail = 0;
    size_t i;
    while (len >= 8u) {
        /* The seed has to go through the mixing together with the block. If the blocks are mixed alone, two of them can be
         * chosen whose difference the next block takes away, whatever the seed is. */
        h = lnv_hash_u64(h ^ lnv_text_load_le64_(p));
        p += 8;
        len -= 8u;
    }
    for (i = 0; i < len; ++i) tail |= (uint64_t)p[i] << (8u * i);
    h ^= lnv_hash_u64(tail ^ ((uint64_t)len << 56));
    return lnv_hash_u64(h);
}

/* Castagnoli CRC32C lookup table (reflected polynomial 0x82F63B78, read-only constant). */
static const uint32_t lnv_crc32c_table_[256] = {
    0x00000000u, 0xF26B8303u, 0xE13B70F7u, 0x1350F3F4u, 0xC79A971Fu, 0x35F1141Cu, 0x26A1E7E8u, 0xD4CA64EBu,
    0x8AD958CFu, 0x78B2DBCCu, 0x6BE22838u, 0x9989AB3Bu, 0x4D43CFD0u, 0xBF284CD3u, 0xAC78BF27u, 0x5E133C24u,
    0x105EC76Fu, 0xE235446Cu, 0xF165B798u, 0x030E349Bu, 0xD7C45070u, 0x25AFD373u, 0x36FF2087u, 0xC494A384u,
    0x9A879FA0u, 0x68EC1CA3u, 0x7BBCEF57u, 0x89D76C54u, 0x5D1D08BFu, 0xAF768BBCu, 0xBC267848u, 0x4E4DFB4Bu,
    0x20BD8EDEu, 0xD2D60DDDu, 0xC186FE29u, 0x33ED7D2Au, 0xE72719C1u, 0x154C9AC2u, 0x061C6936u, 0xF477EA35u,
    0xAA64D611u, 0x580F5512u, 0x4B5FA6E6u, 0xB93425E5u, 0x6DFE410Eu, 0x9F95C20Du, 0x8CC531F9u, 0x7EAEB2FAu,
    0x30E349B1u, 0xC288CAB2u, 0xD1D83946u, 0x23B3BA45u, 0xF779DEAEu, 0x05125DADu, 0x1642AE59u, 0xE4292D5Au,
    0xBA3A117Eu, 0x4851927Du, 0x5B016189u, 0xA96AE28Au, 0x7DA08661u, 0x8FCB0562u, 0x9C9BF696u, 0x6EF07595u,
    0x417B1DBCu, 0xB3109EBFu, 0xA0406D4Bu, 0x522BEE48u, 0x86E18AA3u, 0x748A09A0u, 0x67DAFA54u, 0x95B17957u,
    0xCBA24573u, 0x39C9C670u, 0x2A993584u, 0xD8F2B687u, 0x0C38D26Cu, 0xFE53516Fu, 0xED03A29Bu, 0x1F682198u,
    0x5125DAD3u, 0xA34E59D0u, 0xB01EAA24u, 0x42752927u, 0x96BF4DCCu, 0x64D4CECFu, 0x77843D3Bu, 0x85EFBE38u,
    0xDBFC821Cu, 0x2997011Fu, 0x3AC7F2EBu, 0xC8AC71E8u, 0x1C661503u, 0xEE0D9600u, 0xFD5D65F4u, 0x0F36E6F7u,
    0x61C69362u, 0x93AD1061u, 0x80FDE395u, 0x72966096u, 0xA65C047Du, 0x5437877Eu, 0x4767748Au, 0xB50CF789u,
    0xEB1FCBADu, 0x197448AEu, 0x0A24BB5Au, 0xF84F3859u, 0x2C855CB2u, 0xDEEEDFB1u, 0xCDBE2C45u, 0x3FD5AF46u,
    0x7198540Du, 0x83F3D70Eu, 0x90A324FAu, 0x62C8A7F9u, 0xB602C312u, 0x44694011u, 0x5739B3E5u, 0xA55230E6u,
    0xFB410CC2u, 0x092A8FC1u, 0x1A7A7C35u, 0xE811FF36u, 0x3CDB9BDDu, 0xCEB018DEu, 0xDDE0EB2Au, 0x2F8B6829u,
    0x82F63B78u, 0x709DB87Bu, 0x63CD4B8Fu, 0x91A6C88Cu, 0x456CAC67u, 0xB7072F64u, 0xA457DC90u, 0x563C5F93u,
    0x082F63B7u, 0xFA44E0B4u, 0xE9141340u, 0x1B7F9043u, 0xCFB5F4A8u, 0x3DDE77ABu, 0x2E8E845Fu, 0xDCE5075Cu,
    0x92A8FC17u, 0x60C37F14u, 0x73938CE0u, 0x81F80FE3u, 0x55326B08u, 0xA759E80Bu, 0xB4091BFFu, 0x466298FCu,
    0x1871A4D8u, 0xEA1A27DBu, 0xF94AD42Fu, 0x0B21572Cu, 0xDFEB33C7u, 0x2D80B0C4u, 0x3ED04330u, 0xCCBBC033u,
    0xA24BB5A6u, 0x502036A5u, 0x4370C551u, 0xB11B4652u, 0x65D122B9u, 0x97BAA1BAu, 0x84EA524Eu, 0x7681D14Du,
    0x2892ED69u, 0xDAF96E6Au, 0xC9A99D9Eu, 0x3BC21E9Du, 0xEF087A76u, 0x1D63F975u, 0x0E330A81u, 0xFC588982u,
    0xB21572C9u, 0x407EF1CAu, 0x532E023Eu, 0xA145813Du, 0x758FE5D6u, 0x87E466D5u, 0x94B49521u, 0x66DF1622u,
    0x38CC2A06u, 0xCAA7A905u, 0xD9F75AF1u, 0x2B9CD9F2u, 0xFF56BD19u, 0x0D3D3E1Au, 0x1E6DCDEEu, 0xEC064EEDu,
    0xC38D26C4u, 0x31E6A5C7u, 0x22B65633u, 0xD0DDD530u, 0x0417B1DBu, 0xF67C32D8u, 0xE52CC12Cu, 0x1747422Fu,
    0x49547E0Bu, 0xBB3FFD08u, 0xA86F0EFCu, 0x5A048DFFu, 0x8ECEE914u, 0x7CA56A17u, 0x6FF599E3u, 0x9D9E1AE0u,
    0xD3D3E1ABu, 0x21B862A8u, 0x32E8915Cu, 0xC083125Fu, 0x144976B4u, 0xE622F5B7u, 0xF5720643u, 0x07198540u,
    0x590AB964u, 0xAB613A67u, 0xB831C993u, 0x4A5A4A90u, 0x9E902E7Bu, 0x6CFBAD78u, 0x7FAB5E8Cu, 0x8DC0DD8Fu,
    0xE330A81Au, 0x115B2B19u, 0x020BD8EDu, 0xF0605BEEu, 0x24AA3F05u, 0xD6C1BC06u, 0xC5914FF2u, 0x37FACCF1u,
    0x69E9F0D5u, 0x9B8273D6u, 0x88D28022u, 0x7AB90321u, 0xAE7367CAu, 0x5C18E4C9u, 0x4F48173Du, 0xBD23943Eu,
    0xF36E6F75u, 0x0105EC76u, 0x12551F82u, 0xE03E9C81u, 0x34F4F86Au, 0xC69F7B69u, 0xD5CF889Du, 0x27A40B9Eu,
    0x79B737BAu, 0x8BDCB4B9u, 0x988C474Du, 0x6AE7C44Eu, 0xBE2DA0A5u, 0x4C4623A6u, 0x5F16D052u, 0xAD7D5351u
};

uint32_t lnv_crc32c_update(uint32_t crc, const void *data, size_t len)
{
    const uint8_t *p = (const uint8_t *)data;
    uint32_t c;
    size_t i;
    if (data == NULL || len == 0u) return crc;
    c = ~crc;
    for (i = 0u; i < len; ++i) {
        c = lnv_crc32c_table_[(c ^ (uint32_t)p[i]) & 0xFFu] ^ (c >> 8);
    }
    return ~c;
}

uint32_t lnv_crc32c(const void *data, size_t len)
{
    return lnv_crc32c_update(0u, data, len);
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
    if (in == NULL) return;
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
    uint64_t h;
    uint64_t head;
    uint32_t id;
    LnvStrInternEntry_ e;
    LnvResult r;
    if (out_id != NULL) *out_id = 0u;
    LNV_VERIFY_ARG(in != NULL && out_id != NULL && (s.ptr != NULL || s.len == 0u));
    h = lnv_hash_bytes(s.ptr, s.len, in->seed_);
    id = lnv_intern_lookup_(in, s, h, &head);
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

/* ==== Locale-independent floating-point parsing & formatting (OQ-7) ================ */

/*
 * The C locale is created once and kept for the life of the process, on purpose. It used to be
 * freed by an atexit handler, but exit() runs those handlers while other threads (and later
 * atexit handlers) may still be parsing or formatting with it: a use after free.
 */
#if defined(_WIN32)
static LnvOnce   lnv_numfmt_c_locale_once_ = LNV_ONCE_INIT;
static _locale_t lnv_numfmt_c_locale_      = NULL;

static void lnv_numfmt_c_locale_init_(void *user)
{
    (void)user;
    lnv_numfmt_c_locale_ = _create_locale(LC_NUMERIC, "C");
}

static _locale_t lnv_numfmt_get_c_locale_(void)
{
    lnv_once(&lnv_numfmt_c_locale_once_, lnv_numfmt_c_locale_init_, NULL);
    return lnv_numfmt_c_locale_;
}
#elif !(defined(__ANDROID__) && __ANDROID_API__ < 26)
static LnvOnce  lnv_numfmt_c_locale_once_ = LNV_ONCE_INIT;
static locale_t lnv_numfmt_c_locale_      = (locale_t)0;

static void lnv_numfmt_c_locale_init_(void *user)
{
    (void)user;
    lnv_numfmt_c_locale_ = newlocale(LC_NUMERIC_MASK, "C", (locale_t)0);
}

static locale_t lnv_numfmt_get_c_locale_(void)
{
    lnv_once(&lnv_numfmt_c_locale_once_, lnv_numfmt_c_locale_init_, NULL);
    return lnv_numfmt_c_locale_;
}
#endif

static double lnv_numfmt_strtod_c_(const char *zstr, char **out_end)
{
    int saved_errno = errno;
#if defined(_WIN32)
    {
        _locale_t loc = lnv_numfmt_get_c_locale_();
        errno = saved_errno;
        return (loc != NULL) ? _strtod_l(zstr, out_end, loc) : strtod(zstr, out_end);
    }
#elif defined(__ANDROID__) && __ANDROID_API__ < 26
    {
        const struct lconv *lc = localeconv();
        char dp = (lc != NULL && lc->decimal_point != NULL && lc->decimal_point[0] != '\0')
                      ? lc->decimal_point[0] : '.';
        errno = saved_errno;
        if (dp == '.') {
            return strtod(zstr, out_end);
        }
        {
            char tmp[128];
            char *tmp_end = NULL;
            size_t i = 0u;
            double v;
            while (zstr[i] != '\0' && i + 1u < sizeof(tmp)) {
                tmp[i] = (zstr[i] == '.') ? dp : zstr[i];
                i++;
            }
            tmp[i] = '\0';
            v = strtod(tmp, &tmp_end);
            if (out_end != NULL) {
                size_t consumed = (tmp_end != NULL) ? (size_t)(tmp_end - tmp) : 0u;
                *out_end = (char *)(uintptr_t)((uintptr_t)zstr + consumed);
            }
            return v;
        }
    }
#else
    {
        locale_t loc = lnv_numfmt_get_c_locale_();
        errno = saved_errno;
        return (loc != (locale_t)0) ? strtod_l(zstr, out_end, loc) : strtod(zstr, out_end);
    }
#endif
}

LnvResult lnv_parse_f64(const char *str, size_t len, double *out_value, size_t *out_consumed)
{
    char tmp[128];
    size_t i = 0u;
    size_t tok_len;
    bool has_digits = false;
    bool neg = false;
    bool seen_nonzero = false;
    bool fast_ok = true;
    uint64_t mantissa = 0u;
    size_t sig_digits = 0u;
    size_t trailing_zeros = 0u;
    int64_t frac_digits = 0;
    int64_t exp_val = 0;
    char *endp = NULL;
    double v;

    if (out_consumed != NULL) *out_consumed = 0u;
    if (out_value != NULL) *out_value = 0.0;
    if (str == NULL || out_value == NULL) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    if (len == 0u) {
        return LNV_ERR_INVALID_DATA;
    }

    /* Scan strict C-locale decimal float prefix: [+|-] (digits [. digits] | . digits) [(e|E) [+|-] digits]. */
    if (str[i] == '+' || str[i] == '-') {
        neg = (str[i] == '-');
        i++;
    }
    while (i < len && str[i] >= '0' && str[i] <= '9') {
        unsigned d = (unsigned)(str[i] - '0');
        has_digits = true;
        if (d == 0u) {
            if (seen_nonzero) trailing_zeros++;
        } else {
            seen_nonzero = true;
            if (fast_ok) {
                if (trailing_zeros > 0u) {
                    if (sig_digits + trailing_zeros + 1u > 15u) {
                        fast_ok = false;
                    } else {
                        while (trailing_zeros > 0u) {
                            mantissa *= 10u;
                            sig_digits++;
                            trailing_zeros--;
                        }
                    }
                }
                if (fast_ok) {
                    if (sig_digits >= 15u) {
                        fast_ok = false;
                    } else {
                        mantissa = mantissa * 10u + (uint64_t)d;
                        sig_digits++;
                    }
                }
            }
        }
        i++;
    }
    if (i < len && str[i] == '.') {
        i++;
        while (i < len && str[i] >= '0' && str[i] <= '9') {
            unsigned d = (unsigned)(str[i] - '0');
            has_digits = true;
            frac_digits++;
            if (d == 0u) {
                if (seen_nonzero) trailing_zeros++;
            } else {
                seen_nonzero = true;
                if (fast_ok) {
                    if (trailing_zeros > 0u) {
                        if (sig_digits + trailing_zeros + 1u > 15u) {
                            fast_ok = false;
                        } else {
                            while (trailing_zeros > 0u) {
                                mantissa *= 10u;
                                sig_digits++;
                                trailing_zeros--;
                            }
                        }
                    }
                    if (fast_ok) {
                        if (sig_digits >= 15u) {
                            fast_ok = false;
                        } else {
                            mantissa = mantissa * 10u + (uint64_t)d;
                            sig_digits++;
                        }
                    }
                }
            }
            i++;
        }
    }
    if (!has_digits) {
        return LNV_ERR_INVALID_DATA;
    }
    if (i < len && (str[i] == 'e' || str[i] == 'E')) {
        size_t exp_pos = i + 1u;
        size_t exp_digits = 0u;
        bool exp_neg = false;
        int64_t exp_abs = 0;
        if (exp_pos < len && (str[exp_pos] == '+' || str[exp_pos] == '-')) {
            exp_neg = (str[exp_pos] == '-');
            exp_pos++;
        }
        while (exp_pos < len && str[exp_pos] >= '0' && str[exp_pos] <= '9') {
            if (exp_abs < 1000000) {
                exp_abs = exp_abs * 10 + (int64_t)(str[exp_pos] - '0');
            }
            exp_pos++;
            exp_digits++;
        }
        if (exp_digits > 0u) {
            i = exp_pos;
            exp_val = exp_neg ? -exp_abs : exp_abs;
        }
    }

    tok_len = i;
    if (tok_len >= sizeof(tmp)) {
        return LNV_ERR_INVALID_DATA;
    }

#if defined(FLT_EVAL_METHOD) && (FLT_EVAL_METHOD == 0)
    /* Clinger (1990) exact fast path: <= 15 significant digits and |dec_exp| <= 22.
     * Both mantissa (< 2^53) and 10^|dec_exp| (<= 10^22) are exact in IEEE 754 binary64,
     * so a single mul/div produces the exact correctly-rounded result matching strtod. */
    static const double k_pow10[23] = {
        1e0,  1e1,  1e2,  1e3,  1e4,  1e5,  1e6,  1e7,
        1e8,  1e9,  1e10, 1e11, 1e12, 1e13, 1e14, 1e15,
        1e16, 1e17, 1e18, 1e19, 1e20, 1e21, 1e22
    };
    if (!seen_nonzero) {
        if (out_consumed != NULL) *out_consumed = tok_len;
        *out_value = neg ? -0.0 : 0.0;
        return LNV_OK;
    }
    if (fast_ok) {
        int64_t dec_exp = (int64_t)trailing_zeros - frac_digits + exp_val;
        if (dec_exp >= -22 && dec_exp <= 22) {
            double dm = (double)mantissa;
            if (dec_exp > 0) {
                v = dm * k_pow10[dec_exp];
            } else if (dec_exp < 0) {
                v = dm / k_pow10[-dec_exp];
            } else {
                v = dm;
            }
            if (neg) v = -v;
            if (out_consumed != NULL) *out_consumed = tok_len;
            *out_value = v;
            return LNV_OK;
        }
    }
#endif

    memcpy(tmp, str, tok_len);
    tmp[tok_len] = '\0';

    errno = 0;
    v = lnv_numfmt_strtod_c_(tmp, &endp);
    if (endp == NULL || endp == tmp) {
        return LNV_ERR_INVALID_DATA;
    }
    if (out_consumed != NULL) {
        *out_consumed = (size_t)(endp - tmp);
    }
    if ((errno == ERANGE && (v == HUGE_VAL || v == -HUGE_VAL)) || isinf(v)) {
        *out_value = v;
        return LNV_ERR_LIMIT_EXCEEDED;
    }
    if (isnan(v)) {
        *out_value = 0.0;
        if (out_consumed != NULL) *out_consumed = 0u;
        return LNV_ERR_INVALID_DATA;
    }
    *out_value = v;
    return LNV_OK;
}

LnvResult lnv_format_f64(double value, int significant_digits, char *buf, size_t cap, size_t *out_len)
{
    char tmp[64];
    int n;

    if (out_len != NULL) *out_len = 0u;
    if (!isfinite(value) || significant_digits < 1 || significant_digits > 17) {
        if (buf != NULL && cap > 0u) buf[0] = '\0';
        return LNV_ERR_INVALID_ARGUMENT;
    }
    if (buf == NULL && (cap > 0u || out_len == NULL)) {
        return LNV_ERR_INVALID_ARGUMENT;
    }

#if defined(_WIN32)
    {
        _locale_t loc = lnv_numfmt_get_c_locale_();
        if (loc != NULL) {
            n = _snprintf_s_l(tmp, sizeof(tmp), _TRUNCATE, "%.*g", loc, significant_digits, value);
        } else {
            n = snprintf(tmp, sizeof(tmp), "%.*g", significant_digits, value);
        }
    }
#elif defined(__ANDROID__) && __ANDROID_API__ < 26
    {
        const struct lconv *lc;
        char dp;
        n = snprintf(tmp, sizeof(tmp), "%.*g", significant_digits, value);
        lc = localeconv();
        dp = (lc != NULL && lc->decimal_point != NULL && lc->decimal_point[0] != '\0')
                 ? lc->decimal_point[0] : '.';
        if (n > 0 && (size_t)n < sizeof(tmp) && dp != '.') {
            int k;
            for (k = 0; k < n; k++) {
                if (tmp[k] == dp) tmp[k] = '.';
            }
        }
    }
#else
    {
        locale_t loc = lnv_numfmt_get_c_locale_();
        locale_t prev = (loc != (locale_t)0) ? uselocale(loc) : (locale_t)0;
        n = snprintf(tmp, sizeof(tmp), "%.*g", significant_digits, value);
        if (prev != (locale_t)0) {
            (void)uselocale(prev);
        }
    }
#endif

    if (n <= 0 || (size_t)n >= sizeof(tmp)) {
        if (buf != NULL && cap > 0u) buf[0] = '\0';
        return LNV_ERR_INVALID_DATA;
    }
    if (out_len != NULL) {
        *out_len = (size_t)n;
    }
    if (buf == NULL || cap < (size_t)n + 1u) {
        if (buf != NULL && cap > 0u) buf[0] = '\0';
        return LNV_ERR_LIMIT_EXCEEDED;
    }
    memcpy(buf, tmp, (size_t)n + 1u);
    return LNV_OK;
}
