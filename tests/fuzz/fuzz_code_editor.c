/*
 * libFuzzer target for CodeEditor piece-tree storage kernel (RFC-0023 §12.2, T5-EXT-01).
 * SPDX-License-Identifier: MIT
 *
 * Drives random sequences of set_text, replace_range, line queries, find_next, and decoration
 * shifts against a naive reference buffer, asserting byte-exact equality, line-start index
 * agreement, AVL invariants, pool accounting, and decoration bounds after every step.
 */
#include "code_editor_buf.h"
#include "lunivect/core/text.h"

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define FUZZ_CE_MAX_DOC_ 32768u
#define FUZZ_CE_MAX_DEC_ 64u

static uint32_t fuzz_u32_le_(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static size_t snap_utf8_start_(const char *ref, size_t len, size_t pos)
{
    if (pos > len) pos = len;
    while (pos < len && ((uint8_t)ref[pos] & 0xC0u) == 0x80u) pos += 1u;
    return pos;
}

static bool ref_is_word_byte_(unsigned char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
           c == '_' || c >= 0x80u;
}

static unsigned char ref_lower_(unsigned char c)
{
    return (c >= 'A' && c <= 'Z') ? (unsigned char)(c + ('a' - 'A')) : c;
}

static bool ref_find_next_(const char *ref, size_t ref_len, const char *needle, size_t nlen,
                           size_t from_pos, uint32_t opts, bool wrap,
                           size_t *out_s, size_t *out_e)
{
    bool cs = (opts & LNV_CODE_BUF_FIND_CASE_SENSITIVE) != 0u;
    bool ww = (opts & LNV_CODE_BUF_FIND_WHOLE_WORD) != 0u;
    size_t pass, i, lo, hi;
    if (nlen == 0u || nlen > ref_len) return false;
    for (pass = 0u; pass < (wrap && from_pos > 0u ? 2u : 1u); ++pass) {
        lo = (pass == 0u) ? from_pos : 0u;
        hi = (pass == 0u) ? (ref_len - nlen + 1u) : from_pos;
        for (i = lo; i < hi && i + nlen <= ref_len; ++i) {
            size_t k;
            bool ok = true;
            for (k = 0u; k < nlen; ++k) {
                unsigned char a = cs ? (unsigned char)ref[i + k] : ref_lower_((unsigned char)ref[i + k]);
                unsigned char b = cs ? (unsigned char)needle[k] : ref_lower_((unsigned char)needle[k]);
                if (a != b) { ok = false; break; }
            }
            if (!ok) continue;
            if (ww) {
                if (i > 0u && ref_is_word_byte_((unsigned char)ref[i - 1u])) continue;
                if (i + nlen < ref_len && ref_is_word_byte_((unsigned char)ref[i + nlen])) continue;
            }
            *out_s = i;
            *out_e = i + nlen;
            return true;
        }
    }
    return false;
}

static void verify_all_(const LnvCodeBuf *buf, const char *ref, size_t ref_len,
                        const LnvCodeBufDecor *decors, uint32_t decor_count)
{
    char *tmp = NULL;
    size_t got_len = 0u;
    uint32_t lines = 1u, li = 0u, i;
    size_t pos, ls = 0u;

    if (lnv_code_buf_verify(buf) != LNV_OK) abort();
    if (lnv_code_buf_byte_length(buf) != (uint64_t)ref_len) abort();

    tmp = (char *)malloc(ref_len + 1u);
    if (tmp == NULL) abort();
    if (lnv_code_buf_get_range(buf, 0u, (uint64_t)ref_len, tmp, ref_len + 1u, &got_len) != LNV_OK) {
        abort();
    }
    if (got_len != ref_len) abort();
    if (ref_len > 0u && memcmp(tmp, ref, ref_len) != 0) abort();
    free(tmp);

    for (pos = 0u; pos < ref_len; ++pos) {
        if (ref[pos] == '\n') lines += 1u;
    }
    if (lnv_code_buf_line_count(buf) != lines) abort();

    for (pos = 0u; pos <= ref_len; ++pos) {
        if (pos == ref_len || ref[pos] == '\n') {
            uint64_t s = 0u;
            uint32_t ol = 0u;
            if (lnv_code_buf_line_start(buf, li, &s) != LNV_OK || s != (uint64_t)ls) abort();
            if (lnv_code_buf_offset_to_line(buf, s, &ol) != LNV_OK || ol != li) abort();
            /* Verify offset_to_line at mid-line and right on '\n' itself. */
            if (pos > ls) {
                size_t mid = ls + (pos - ls) / 2u;
                if (lnv_code_buf_offset_to_line(buf, (uint64_t)mid, &ol) != LNV_OK || ol != li) abort();
                if (pos < ref_len &&
                    (lnv_code_buf_offset_to_line(buf, (uint64_t)pos, &ol) != LNV_OK || ol != li)) {
                    abort();
                }
            }
            li += 1u;
            ls = pos + 1u;
        }
    }

    for (i = 0u; i < decor_count; ++i) {
        if (decors[i].start_byte > (uint64_t)ref_len ||
            decors[i].len_bytes > (uint64_t)ref_len - decors[i].start_byte) {
            abort();
        }
    }
}

static size_t sanitize_utf8_(const uint8_t *in, size_t n, char *out, size_t out_cap)
{
    size_t i, o = 0u;
    for (i = 0u; i < n; ++i) {
        uint8_t b = in[i];
        if (b < 0x80u) {
            if (o + 1u > out_cap) break;
            out[o++] = (char)b;
        } else if (b < 0xC0u) {
            if (o + 1u > out_cap) break;
            out[o++] = '\n';
        } else if (b < 0xE0u) {
            if (o + 1u > out_cap) break;
            out[o++] = '\r';
            if (o + 1u <= out_cap) out[o++] = '\n';
        } else if (b < 0xF0u) {
            if (o + 2u > out_cap) break;
            out[o++] = (char)0xC3u;
            out[o++] = (char)0xA9u;
        } else if (b < 0xF8u) {
            if (o + 3u > out_cap) break;
            out[o++] = (char)0xE4u;
            out[o++] = (char)0xB8u;
            out[o++] = (char)0xADu;
        } else {
            if (o + 4u > out_cap) break;
            out[o++] = (char)0xF0u;
            out[o++] = (char)0x9Fu;
            out[o++] = (char)0x98u;
            out[o++] = (char)0x80u;
        }
    }
    return o;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    LnvCodeBuf buf;
    char *ref;
    size_t ref_len = 0u;
    LnvCodeBufDecor decors[FUZZ_CE_MAX_DEC_];
    uint32_t decor_count = 0u;
    size_t p = 0u;
    uint32_t steps = 0u;
    char ins_buf[512];

    if (data == NULL || size == 0u || size > 65536u) return 0;
    ref = (char *)malloc(FUZZ_CE_MAX_DOC_ + 1u);
    if (ref == NULL) return 0;
    if (lnv_code_buf_init(&buf, lnv_default_allocator()) != LNV_OK) {
        free(ref);
        return 0;
    }

    while (p < size && steps < 256u) {
        uint8_t op = data[p++];
        steps += 1u;
        switch (op % 5u) {
        case 0u: { /* set_text */
            size_t n = 0u, slen;
            if (p >= size) break;
            n = (size_t)data[p++] % 128u;
            if (n > size - p) n = size - p;
            slen = sanitize_utf8_(data + p, n, ins_buf, sizeof(ins_buf));
            p += n;
            if (slen <= FUZZ_CE_MAX_DOC_ && lnv_utf8_validate(ins_buf, slen, NULL)) {
                if (lnv_code_buf_set_text(&buf, ins_buf, slen) != LNV_OK) abort();
                if (slen > 0u) memcpy(ref, ins_buf, slen);
                ref_len = slen;
                decor_count = 0u;
            }
            break;
        }
        case 1u: { /* replace_range */
            uint32_t ra, rb;
            size_t a, b, n, slen;
            if (size - p < 9u) {
                p = size;
                break;
            }
            ra = fuzz_u32_le_(data + p);
            rb = fuzz_u32_le_(data + p + 4u);
            p += 8u;
            n = (size_t)data[p++] % 64u;
            if (n > size - p) n = size - p;
            slen = sanitize_utf8_(data + p, n, ins_buf, sizeof(ins_buf));
            p += n;
            a = snap_utf8_start_(ref, ref_len, (ref_len > 0u) ? (ra % (ref_len + 1u)) : 0u);
            b = snap_utf8_start_(ref, ref_len, (ref_len > 0u) ? (rb % (ref_len + 1u)) : 0u);
            if (a > b) {
                size_t t = a;
                a = b;
                b = t;
            }
            if (ref_len - (b - a) + slen <= FUZZ_CE_MAX_DOC_ &&
                lnv_utf8_validate(ins_buf, slen, NULL)) {
                uint64_t old_len = (uint64_t)(b - a);
                if (lnv_code_buf_replace_range(&buf, (uint64_t)a, (uint64_t)b, ins_buf, slen) != LNV_OK) {
                    abort();
                }
                memmove(ref + a + slen, ref + b, ref_len - b);
                if (slen > 0u) memcpy(ref + a, ins_buf, slen);
                ref_len = ref_len - (b - a) + slen;
                decor_count = lnv_code_decor_shift(decors, decor_count,
                                                   (uint64_t)a, old_len, (uint64_t)slen,
                                                   (uint64_t)ref_len);
            }
            break;
        }
        case 2u: { /* add valid decoration */
            uint32_t ra, rl;
            uint64_t ds, dl;
            if (size - p < 8u || decor_count >= FUZZ_CE_MAX_DEC_ || ref_len == 0u) {
                if (size - p < 8u) p = size;
                break;
            }
            ra = fuzz_u32_le_(data + p);
            rl = fuzz_u32_le_(data + p + 4u);
            p += 8u;
            ds = (uint64_t)(ra % ref_len);
            dl = (uint64_t)(rl % (ref_len - (size_t)ds)) + 1u;
            decors[decor_count].start_byte = ds;
            decors[decor_count].len_bytes = dl;
            decors[decor_count].style_id = 0u;
            decors[decor_count].kind = 0u;
            decors[decor_count].reserved = 0u;
            decor_count += 1u;
            break;
        }
        case 3u: { /* find_next starting mid-document with oracle comparison */
            size_t n, slen, from_pos = 0u, exp_s = 0u, exp_e = 0u;
            uint64_t fs = 0u, fe = 0u;
            bool found = false, exp_found;
            if (size - p < 3u) {
                p = size;
                break;
            }
            from_pos = (ref_len > 0u) ? ((size_t)data[p++] % (ref_len + 1u)) : 0u;
            n = ((size_t)data[p++] % 16u) + 1u;
            if (n > size - p) n = size - p;
            slen = sanitize_utf8_(data + p, n, ins_buf, sizeof(ins_buf));
            p += n;
            if (slen > 0u && lnv_utf8_validate(ins_buf, slen, NULL)) {
                uint32_t opts = (op & 0x10u) ? LNV_CODE_BUF_FIND_CASE_SENSITIVE : 0u;
                bool do_wrap = (op & 0x40u) != 0u;
                if (op & 0x20u) opts |= LNV_CODE_BUF_FIND_WHOLE_WORD;
                if (lnv_code_buf_find_next(&buf, ins_buf, slen, (uint64_t)from_pos, opts, do_wrap,
                                           &fs, &fe, &found) != LNV_OK) {
                    abort();
                }
                exp_found = ref_find_next_(ref, ref_len, ins_buf, slen, from_pos, opts, do_wrap,
                                           &exp_s, &exp_e);
                if (found != exp_found) abort();
                if (found && (fs != (uint64_t)exp_s || fe != (uint64_t)exp_e)) abort();
            }
            break;
        }
        case 4u: { /* raw invalid utf-8 and mid-codepoint rejection test */
            size_t n, bad_off;
            LnvResult r;
            /* Reject split UTF-8 codepoint offset if one exists. */
            for (bad_off = 0u; bad_off < ref_len; ++bad_off) {
                if (((uint8_t)ref[bad_off] & 0xC0u) == 0x80u) {
                    if (lnv_code_buf_replace_range(&buf, (uint64_t)bad_off, (uint64_t)bad_off, "x", 1u) !=
                        LNV_ERR_INVALID_ARGUMENT) {
                        abort();
                    }
                    break;
                }
            }
            if (p >= size) break;
            n = (size_t)data[p++] % 16u;
            if (n > size - p) n = size - p;
            r = lnv_code_buf_replace_range(&buf, 0u, 0u, (const char *)(data + p), n);
            p += n;
            if (r == LNV_OK) {
                if (!lnv_utf8_validate((const char *)(data + p - n), n, NULL)) abort();
                if (ref_len + n <= FUZZ_CE_MAX_DOC_) {
                    memmove(ref + n, ref, ref_len);
                    if (n > 0u) memcpy(ref, data + p - n, n);
                    ref_len += n;
                    decor_count = lnv_code_decor_shift(decors, decor_count, 0u, 0u,
                                                       (uint64_t)n, (uint64_t)ref_len);
                } else {
                    /* Keep oracle in sync by resetting when fuzz input exceeds FUZZ_CE_MAX_DOC_. */
                    (void)lnv_code_buf_set_text(&buf, ref, ref_len);
                }
            }
            break;
        }
        default:
            break;
        }
        verify_all_(&buf, ref, ref_len, decors, decor_count);
    }

    lnv_code_buf_destroy(&buf);
    free(ref);
    return 0;
}
