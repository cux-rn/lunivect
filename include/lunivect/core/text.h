/*
 * Lunivect Core - strings, UTF-8/UTF-16 encoding, hashing, string interning.
 * SPDX-License-Identifier: MIT
 *
 * This is the encoding layer only. Grapheme clusters, line breaking, bidi etc. belong to
 * the Text module.
 */
#ifndef LUNIVECT_CORE_TEXT_H
#define LUNIVECT_CORE_TEXT_H

#include "lunivect/core/alloc.h"
#include "lunivect/core/containers.h"
#include "lunivect/core/memory.h"

#include <stdarg.h>

LNV_EXTERN_C_BEGIN

/* ---- String views ------------------------------------------------------------- */
/** View of a NUL-terminated string (NULL -> empty view). */
LNV_API LnvStr lnv_str_from_cstr(const char *s);
LNV_API bool lnv_str_eq(LnvStr a, LnvStr b);
/** Byte-wise ordering: <0, 0, >0. */
LNV_API int lnv_str_cmp(LnvStr a, LnvStr b);
LNV_API bool lnv_str_starts_with(LnvStr s, LnvStr prefix);
LNV_API bool lnv_str_ends_with(LnvStr s, LnvStr suffix);
/** @return Byte offset of the first occurrence, or SIZE_MAX. */
LNV_API size_t lnv_str_find(LnvStr s, LnvStr needle);
LNV_API size_t lnv_str_find_char(LnvStr s, char c);
/** Sub-view clamped to the string bounds. */
LNV_API LnvStr lnv_str_slice(LnvStr s, size_t begin, size_t end);

/* ---- Growable string buffer (always NUL-terminated once non-empty) ------------- */
typedef struct LnvStrBuf {
    char *data;        /* NULL until first append */
    size_t len;
    size_t capacity;   /* bytes allocated including the terminator */
    const LnvAllocator *allocator;
} LnvStrBuf;

LNV_API void lnv_strbuf_init(LnvStrBuf *b, const LnvAllocator *allocator);
LNV_API void lnv_strbuf_destroy(LnvStrBuf *b);
LNV_API void lnv_strbuf_clear(LnvStrBuf *b);
LNV_API LnvResult lnv_strbuf_reserve(LnvStrBuf *b, size_t len);
LNV_API LnvResult lnv_strbuf_append(LnvStrBuf *b, LnvStr s);
LNV_API LnvResult lnv_strbuf_append_cstr(LnvStrBuf *b, const char *s);
LNV_API LnvResult lnv_strbuf_append_char(LnvStrBuf *b, char c);
LNV_API LnvResult lnv_strbuf_appendf(LnvStrBuf *b, const char *fmt, ...) LNV_PRINTF_FORMAT(2, 3);
LNV_API LnvResult lnv_strbuf_appendfv(LnvStrBuf *b, const char *fmt, va_list args) LNV_PRINTF_FORMAT(2, 0);
/** Always returns a valid NUL-terminated string ("" when empty). */
LNV_API const char *lnv_strbuf_cstr(const LnvStrBuf *b);
LNV_INLINE LnvStr lnv_strbuf_view(const LnvStrBuf *b) { return lnv_str_make(lnv_strbuf_cstr(b), b->len); }

/* ---- UTF-8 ----------------------------------------------------------------------- */
#define LNV_REPLACEMENT_CHAR 0xFFFDu

/**
 * Decode one code point starting at *offset and advance *offset. Invalid input yields
 * U+FFFD and advances past the maximal invalid subpart (Unicode / WHATWG semantics), so a
 * decoding loop always terminates. Requires *offset < len.
 */
LNV_API uint32_t lnv_utf8_decode(const char *s, size_t len, size_t *offset);
/** Encode `cp` into out (4 bytes available). Surrogates/out-of-range encode U+FFFD. @return bytes written (1..4). */
LNV_API size_t lnv_utf8_encode(uint32_t cp, char out[4]);
/** @return true if valid; otherwise *out_error_offset (may be NULL) receives the first bad byte offset. */
LNV_API bool lnv_utf8_validate(const char *s, size_t len, size_t *out_error_offset);
LNV_API size_t lnv_utf8_count(const char *s, size_t len);
/** Append `s` to `out`, replacing invalid sequences with U+FFFD. */
LNV_API LnvResult lnv_utf8_sanitize(const char *s, size_t len, LnvStrBuf *out);

/**
 * Strict UTF-8 -> UTF-16. Invalid UTF-8 -> LNV_ERR_INVALID_DATA. *out_len always receives the
 * required length (uint16 units, no terminator). Pass out = NULL to query the length (LNV_OK);
 * a non-NULL `out` that is too small yields LNV_ERR_LIMIT_EXCEEDED (contents unspecified).
 */
LNV_API LnvResult lnv_utf8_to_utf16(const char *s, size_t len, uint16_t *out, size_t out_cap, size_t *out_len);
/** Strict UTF-16 -> UTF-8 (unpaired surrogates -> LNV_ERR_INVALID_DATA). Same buffer contract as above. */
LNV_API LnvResult lnv_utf16_to_utf8(const uint16_t *s, size_t len, char *out, size_t out_cap, size_t *out_len);

/* ---- Hashing (not cryptographic) ------------------------------------------------ */
/** 64-bit finalizer (SplitMix64). */
LNV_INLINE uint64_t lnv_hash_u64(uint64_t x)
{
    x ^= x >> 30; x *= 0xBF58476D1CE4E5B9ull;
    x ^= x >> 27; x *= 0x94D049BB133111EBull;
    x ^= x >> 31;
    return x;
}
/** Hash of a byte range. Use a random seed for maps keyed by untrusted input. */
LNV_API uint64_t lnv_hash_bytes(const void *data, size_t len, uint64_t seed);

/**
 * Update a running Castagnoli CRC32C checksum (polynomial 0x82F63B78, reflected, iSCSI / RFC 3720)
 * with `len` bytes from `data`. Pass `crc = 0u` for the first chunk; the returned value is already
 * finalized so `lnv_crc32c_update(0u, data, len) == lnv_crc32c(data, len)` and multi-chunk streaming
 * equals one-shot computation bit-for-bit. Returns `crc` unchanged if `data == NULL` or `len == 0`.
 *
 * @thread any-thread (pure, stateless)
 * @ownership Borrows `data` for the call.
 * @return Updated CRC32C value.
 * @stability experimental
 */
LNV_API uint32_t lnv_crc32c_update(uint32_t crc, const void *data, size_t len);

/**
 * Compute Castagnoli CRC32C over `len` bytes (`lnv_crc32c("123456789", 9) == 0xE3069283u`).
 * Returns 0u when `data == NULL` or `len == 0`.
 *
 * @thread any-thread (pure, stateless)
 * @ownership Borrows `data` for the call.
 * @return CRC32C value.
 * @stability experimental
 */
LNV_API uint32_t lnv_crc32c(const void *data, size_t len);

/* ---- String interning ------------------------------------------------------------- */
/** Maps equal strings to the same small id (1-based; 0 = none). Not synchronized. */
typedef struct LnvStrIntern {
    LnvArena arena_;
    LnvHashMapU64 map_;   /* hash -> first entry index + 1 */
    LnvVec entries_;      /* LnvStrInternEntry_ */
    uint64_t seed_;
} LnvStrIntern;

LNV_API void lnv_str_intern_init(LnvStrIntern *in, const LnvAllocator *allocator, uint64_t seed);
LNV_API void lnv_str_intern_destroy(LnvStrIntern *in);
/** @param out_id Receives the id (stable for the lifetime of the table). */
LNV_API LnvResult lnv_str_intern(LnvStrIntern *in, LnvStr s, uint32_t *out_id);
/** @return Id or 0 if not interned. */
LNV_API uint32_t lnv_str_intern_find(const LnvStrIntern *in, LnvStr s);
/** @return The string (NUL-terminated storage) or an empty view for an invalid id. */
LNV_API LnvStr lnv_str_intern_get(const LnvStrIntern *in, uint32_t id);
LNV_API uint32_t lnv_str_intern_count(const LnvStrIntern *in);

LNV_EXTERN_C_END

#endif /* LUNIVECT_CORE_TEXT_H */
