/*
 * Lunivect Platform - HTML, files and bitmaps as Windows passes them between programs (RFC-0040 §7.3).
 * SPDX-License-Identifier: MIT
 *
 * https://learn.microsoft.com/windows/win32/dataxchg/html-clipboard-format
 * https://learn.microsoft.com/windows/win32/api/shlobj_core/ns-shlobj_core-dropfiles
 */
#include "clip_formats.h"

#include <stdio.h>
#include <string.h>

#if defined(_WIN32)
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include <windows.h>
#endif

static uint32_t lnv_clip_u32_(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

/* ==== HTML Format ================================================================================================= */

#define LNV_CLIP_HTML_HEAD_BYTES_ 105u          /* what lnv_clip_html_encode_ writes before the document */
#define LNV_CLIP_HTML_MAX_LINES_  64u           /* of a head */

static const char lnv_clip_html_open_[] = "<!--StartFragment-->";
static const char lnv_clip_html_close_[] = "<!--EndFragment-->";
static const char lnv_clip_html_before_[] = "<html>\r\n<body>\r\n";
static const char lnv_clip_html_after_[] = "\r\n</body>\r\n</html>";

typedef struct LnvClipHtmlHead_ {
    int64_t html[2], fragment[2];               /* -1: not there */
    size_t size;                                /* of the head */
} LnvClipHtmlHead_;

/* A number at the end of a line, or -1. */
static int64_t lnv_clip_html_number_(const uint8_t *s, size_t n)
{
    int64_t v = 0;
    size_t i = 0u, digits = 0u;
    while (i < n && s[i] == ' ') ++i;
    for (; i < n && s[i] >= '0' && s[i] <= '9'; ++i, ++digits) {
        v = v * 10 + (s[i] - '0');
        if (v > (int64_t)UINT32_MAX) return -1;
    }
    while (i < n && s[i] == ' ') ++i;
    return digits > 0u && i == n ? v : -1;
}

static void lnv_clip_html_head_(const uint8_t *data, size_t size, LnvClipHtmlHead_ *h)
{
    static const char *const keys[4] = { "StartHTML", "EndHTML", "StartFragment", "EndFragment" };
    int64_t values[4] = { -1, -1, -1, -1 };
    size_t at = 0u;
    uint32_t line, k;
    /* What is said to be the document can look like more of the head. */
    for (line = 0u; line < LNV_CLIP_HTML_MAX_LINES_ && (int64_t)at != values[0] && (int64_t)at != values[2]; ++line) {
        size_t colon = at, end;
        while (colon < size && ((data[colon] >= 'A' && data[colon] <= 'Z') || (data[colon] >= 'a' && data[colon] <= 'z'))) ++colon;
        if (colon == at || colon >= size || data[colon] != ':') break;   /* the document begins, or something else is wrong */
        end = colon + 1u;
        while (end < size && data[end] != '\r' && data[end] != '\n' && data[end] != 0u) ++end;
        for (k = 0u; k < 4u; ++k) {
            if (colon - at == strlen(keys[k]) && memcmp(data + at, keys[k], colon - at) == 0) {
                values[k] = lnv_clip_html_number_(data + colon + 1u, end - colon - 1u);
            }
        }
        if (end < size && data[end] == '\r') ++end;
        if (end < size && data[end] == '\n') ++end;
        at = end;
    }
    h->html[0] = values[0];
    h->html[1] = values[1];
    h->fragment[0] = values[2];
    h->fragment[1] = values[3];
    h->size = at;
}

static bool lnv_clip_html_fits_(const int64_t range[2], size_t from, size_t size)
{
    return range[0] >= (int64_t)from && range[1] >= range[0] && (uint64_t)range[1] <= (uint64_t)size;
}

static bool lnv_clip_is_(const uint8_t *s, size_t n, const char *text)
{
    return n == strlen(text) && memcmp(s, text, n) == 0;
}

LnvResult lnv_clip_html_find_(const uint8_t *data, size_t size, LnvClipHtml_ *out)
{
    const size_t open = sizeof(lnv_clip_html_open_) - 1u, close = sizeof(lnv_clip_html_close_) - 1u;
    LnvClipHtmlHead_ h;
    size_t a, b, c, d;
    memset(out, 0, sizeof(*out));
    lnv_clip_html_head_(data, size, &h);
    if (!lnv_clip_html_fits_(h.fragment, h.size, size)) {
        if (!lnv_clip_html_fits_(h.html, h.size, size)) return LNV_ERR_INVALID_DATA;
        out->at[0] = (size_t)h.html[0];
        out->len[0] = (size_t)(h.html[1] - h.html[0]);
        return LNV_OK;
    }
    b = (size_t)h.fragment[0];
    c = (size_t)h.fragment[1];
    out->at[0] = b;
    out->len[0] = c - b;
    if (!lnv_clip_html_fits_(h.html, h.size, size) || h.html[0] > h.fragment[0] || h.html[1] < h.fragment[1]) return LNV_OK;
    a = (size_t)h.html[0];
    d = (size_t)h.html[1];
    if (b - a >= open && memcmp(data + b - open, lnv_clip_html_open_, open) == 0 &&
        d - c >= close && memcmp(data + c, lnv_clip_html_close_, close) == 0) {
        size_t before = b - a - open, after = d - c - close;
        if (lnv_clip_is_(data + a, before, lnv_clip_html_before_) && lnv_clip_is_(data + c + close, after, lnv_clip_html_after_)) {
            return LNV_OK;
        }
        out->at[0] = a;
        out->len[0] = before;
        out->at[1] = b;
        out->len[1] = c - b;
        out->at[2] = c + close;
        out->len[2] = after;
        return LNV_OK;
    }
    out->at[0] = a;
    out->len[0] = d - a;
    return LNV_OK;
}

LnvResult lnv_clip_html_decode_(const uint8_t *data, size_t size, LnvStrBuf *out)
{
    LnvClipHtml_ h;
    const size_t begin = out->len;
    LnvResult r = lnv_clip_html_find_(data, size, &h);
    size_t lens[3] = { 0u, 0u, 0u };
    size_t raw_total = 0u, san_total = 0u;
    uint32_t parts = 0u, i;
    /* Check total raw and sanitized length across all parts before allocating in `out`. */
    for (i = 0u; i < 3u && r == LNV_OK; ++i) {
        const uint8_t *part = data + h.at[i];
        const size_t rem = LNV_TRANSFER_MAX_BYTES - raw_total;
        const size_t scan = h.len[i] > rem ? rem + 1u : h.len[i];
        const uint8_t *nul = scan > 0u ? (const uint8_t *)memchr(part, 0, scan) : NULL;
        const size_t n = nul != NULL ? (size_t)(nul - part) : scan;
        size_t san = 0u;
        if (n > rem || !lnv_transfer_utf8_sanitized_fits_(part, n, LNV_TRANSFER_MAX_BYTES - san_total, &san)) {
            r = LNV_ERR_LIMIT_EXCEEDED;
            break;
        }
        raw_total += n;
        san_total += san;
        lens[parts++] = n;
        if (nul != NULL) break;
    }
    for (i = 0u; i < parts && r == LNV_OK; ++i) {
        if (lens[i] > 0u) r = lnv_utf8_sanitize((const char *)(data + h.at[i]), lens[i], out);
    }
    if (r == LNV_OK && out->len - begin > LNV_TRANSFER_MAX_BYTES) r = LNV_ERR_LIMIT_EXCEEDED;
    if (r != LNV_OK && out->data != NULL) {
        out->len = begin;
        out->data[begin] = '\0';
    }
    return r;
}

static bool lnv_clip_html_tag_at_(const uint8_t *s, size_t n, const char *tag)
{
    size_t i;
    for (i = 0u; tag[i] != '\0'; ++i) {
        uint8_t c;
        if (i >= n) return false;
        c = s[i];
        if (c >= 'A' && c <= 'Z') c = (uint8_t)(c + 32);
        if (c != (uint8_t)tag[i]) return false;
    }
    return i < n && (s[i] == '>' || s[i] == '/' || s[i] == ' ' || s[i] == '\t' || s[i] == '\r' || s[i] == '\n');
}

/* Where the content of <body> begins and ends; false: there is none, it is a part of a page. */
static bool lnv_clip_html_body_(const uint8_t *html, size_t size, size_t *from, size_t *to)
{
    size_t i, begin = 0u;
    for (i = 0u; i < size && begin == 0u; ++i) {
        uint8_t quote = 0u;
        if (html[i] != '<' || !lnv_clip_html_tag_at_(html + i, size - i, "<body")) continue;
        for (; i < size; ++i) {
            if (quote != 0u) {
                if (html[i] == quote) quote = 0u;
            } else if (html[i] == '"' || html[i] == '\'') {
                quote = html[i];
            } else if (html[i] == '>') {
                begin = i + 1u;
                break;
            }
        }
    }
    if (begin == 0u) return false;
    *from = begin;
    *to = size;
    for (i = size; i > begin; --i) {
        if (html[i - 1u] == '<' && lnv_clip_html_tag_at_(html + i - 1u, size - i + 1u, "</body")) {
            *to = i - 1u;
            break;
        }
    }
    return true;
}

LnvResult lnv_clip_html_encode_(const uint8_t *html, size_t size, LnvStrBuf *out)
{
    const size_t open = sizeof(lnv_clip_html_open_) - 1u, close = sizeof(lnv_clip_html_close_) - 1u;
    const size_t begin = out->len;
    char head[LNV_CLIP_HTML_HEAD_BYTES_ + 32u];
    size_t from = 0u, to = size, start, end, total;
    bool page;
    LnvResult r;
    int n;
    if (size > LNV_TRANSFER_MAX_BYTES) return LNV_ERR_LIMIT_EXCEEDED;
    page = size > 0u && lnv_clip_html_body_(html, size, &from, &to);
    start = LNV_CLIP_HTML_HEAD_BYTES_ + (page ? from : sizeof(lnv_clip_html_before_) - 1u) + open;
    end = start + (to - from);
    total = end + close + (page ? size - to : sizeof(lnv_clip_html_after_) - 1u);
    n = snprintf(head, sizeof(head),
                 "Version:0.9\r\nStartHTML:%010u\r\nEndHTML:%010u\r\nStartFragment:%010u\r\nEndFragment:%010u\r\n",
                 (unsigned)LNV_CLIP_HTML_HEAD_BYTES_, (unsigned)total, (unsigned)start, (unsigned)end);
    LNV_ASSERT(n == (int)LNV_CLIP_HTML_HEAD_BYTES_);
    if (n != (int)LNV_CLIP_HTML_HEAD_BYTES_) return LNV_ERR_INVALID_DATA;
    r = lnv_strbuf_append(out, lnv_str_make(head, LNV_CLIP_HTML_HEAD_BYTES_));
    if (r == LNV_OK) r = lnv_strbuf_append(out, page ? lnv_str_make((const char *)html, from) : LNV_STR("<html>\r\n<body>\r\n"));
    if (r == LNV_OK) r = lnv_strbuf_append(out, lnv_str_make(lnv_clip_html_open_, open));
    if (r == LNV_OK && to > from) r = lnv_strbuf_append(out, lnv_str_make((const char *)html + from, to - from));
    if (r == LNV_OK) r = lnv_strbuf_append(out, lnv_str_make(lnv_clip_html_close_, close));
    if (r == LNV_OK && page && size > to) r = lnv_strbuf_append(out, lnv_str_make((const char *)html + to, size - to));
    if (r == LNV_OK && !page) r = lnv_strbuf_append(out, LNV_STR("\r\n</body>\r\n</html>"));
    if (r == LNV_OK) r = lnv_strbuf_append(out, lnv_str_make("", 1u));   /* some readers take it as a string */
    if (r != LNV_OK && out->data != NULL) {
        out->len = begin;
        out->data[begin] = '\0';
    }
    return r;
}

/* ==== DROPFILES =================================================================================================== */

#define LNV_CLIP_DROPFILES_BYTES_ 20u           /* DWORD pFiles; POINT pt; BOOL fNC; BOOL fWide */

static bool lnv_clip_is_slash_(char c)
{
    return c == '\\' || c == '/';
}

/* Whether s[at..end) is this name, in any case. */
static bool lnv_clip_is_share_(const char *s, size_t at, size_t end, const char *name)
{
    size_t i;
    for (i = 0u; name[i] != '\0'; ++i) {
        if (at + i >= end || (char)(s[at + i] | 0x20) != name[i]) return false;
    }
    return at + i == end;
}

/* X:\... or X:/..., or \\server\share...; not \\?\ and \\.\, which open devices and skip the checks of Windows, for which '/' is as
 * good as '\' there: no computer has a name that begins like that. \\server\pipe\... is no file either, but another program that listens.
 * \\server\IPC$\... means the same, and in \\;LanmanRedirector\server\pipe\... the first name is not that of the server. */
static bool lnv_clip_is_file_path_(const char *s, size_t n)
{
    size_t at = 2u, end;
    if (!lnv_transfer_is_windows_name_(s, n)) return false;
    if (n >= 3u && ((s[0] >= 'A' && s[0] <= 'Z') || (s[0] >= 'a' && s[0] <= 'z')) && s[1] == ':' && lnv_clip_is_slash_(s[2])) {
        return true;
    }
    if (n < 5u || s[0] != '\\' || s[1] != '\\' || lnv_clip_is_slash_(s[2]) || s[2] == '.' || s[2] == ';') return false;
    while (at < n && !lnv_clip_is_slash_(s[at])) ++at;
    if (at < n) ++at;
    for (end = at; end < n && !lnv_clip_is_slash_(s[end]);) ++end;
    return end > at && !lnv_clip_is_share_(s, at, end, "pipe") && !lnv_clip_is_share_(s, at, end, "mailslot") &&
           !lnv_clip_is_share_(s, at, end, "ipc$");
}

/* One string of the block as UTF-8: its length, or 0 if it cannot be used. */
static size_t lnv_clip_file_name_(const uint8_t *data, size_t chars, bool wide, char out[LNV_TRANSFER_MAX_PATH_BYTES_ + 1u])
{
    uint16_t units[LNV_TRANSFER_MAX_PATH_BYTES_];
    size_t i, len = 0u;
    if (chars > LNV_TRANSFER_MAX_PATH_BYTES_) return 0u;
    if (wide) {
        for (i = 0u; i < chars; ++i) units[i] = (uint16_t)(data[2u * i] | ((uint16_t)data[2u * i + 1u] << 8));
    } else {
#if defined(_WIN32)
        const int n = MultiByteToWideChar(CP_ACP, MB_ERR_INVALID_CHARS, (const char *)data, (int)chars, (WCHAR *)units,
                                          (int)LNV_TRANSFER_MAX_PATH_BYTES_);
        if (n <= 0) return 0u;
        chars = (size_t)n;
#else
        for (i = 0u; i < chars; ++i) {
            if (data[i] >= 0x80u) return 0u;    /* the code page is known only on Windows */
            units[i] = data[i];
        }
#endif
    }
    if (lnv_utf16_to_utf8(units, chars, out, LNV_TRANSFER_MAX_PATH_BYTES_, &len) != LNV_OK) return 0u;
    out[len] = '\0';
    return lnv_clip_is_file_path_(out, len) ? len : 0u;
}

LnvResult lnv_clip_files_decode_(const LnvAllocator *alloc, const uint8_t *data, size_t size, LnvTransferFiles_ *out)
{
    char path[LNV_TRANSFER_MAX_PATH_BYTES_ + 1u];
    size_t bytes = 0u, first, unit;
    int pass;
    memset(out, 0, sizeof(*out));
    if (size < LNV_CLIP_DROPFILES_BYTES_) return LNV_ERR_INVALID_DATA;
    if (size > LNV_TRANSFER_MAX_BYTES) return LNV_ERR_LIMIT_EXCEEDED;
    first = lnv_clip_u32_(data);
    unit = lnv_clip_u32_(data + 16u) != 0u ? 2u : 1u;
    if (first < LNV_CLIP_DROPFILES_BYTES_ || first > size) return LNV_ERR_INVALID_DATA;
    for (pass = 0; pass < 2; ++pass) {
        const char **paths = (const char **)out->block;
        char *text = pass == 1 ? (char *)out->block + (size_t)out->count * sizeof(char *) : NULL;
        size_t at = first;
        uint32_t count = 0u, skipped = 0u;
        for (;;) {
            size_t chars = 0u, len;
            const size_t rest = (size - at) / unit;
            while (chars < rest && (data[at + chars * unit] != 0u || (unit == 2u && data[at + chars * unit + 1u] != 0u))) ++chars;
            if (chars == 0u) break;             /* the empty string at the end, or the end of the block */
            if (chars == rest) {                /* cut off: this could be the name of another file */
                ++skipped;
                break;
            }
            len = lnv_clip_file_name_(data + at, chars, unit == 2u, path);
            if (len == 0u) {
                ++skipped;
            } else if (pass == 0) {
                bytes += len + 1u;
                if (++count > LNV_TRANSFER_MAX_FILES || bytes > LNV_TRANSFER_MAX_FILE_BYTES_) return LNV_ERR_LIMIT_EXCEEDED;
            } else {
                memcpy(text, path, len + 1u);
                paths[count++] = text;
                text += len + 1u;
            }
            at += (chars + 1u) * unit;
        }
        out->skipped = skipped;
        if (pass == 1 || count == 0u) break;
        out->count = count;
        out->block_size = (size_t)count * sizeof(char *) + bytes;
        out->block = lnv_alloc(alloc, out->block_size, LNV_ALIGNOF(char *));
        if (out->block == NULL) {
            memset(out, 0, sizeof(*out));
            return LNV_ERR_OUT_OF_MEMORY;
        }
    }
    out->paths = (const char *const *)out->block;
    return LNV_OK;
}

LnvResult lnv_clip_files_encode_(const char *const *paths, uint32_t count, uint8_t *out, size_t cap, size_t *out_size)
{
    size_t pos = LNV_CLIP_DROPFILES_BYTES_;
    uint32_t i;
    *out_size = 0u;
    if (out != NULL) {
        if (cap < LNV_CLIP_DROPFILES_BYTES_) return LNV_ERR_LIMIT_EXCEEDED;
        memset(out, 0, LNV_CLIP_DROPFILES_BYTES_);
        out[0] = (uint8_t)LNV_CLIP_DROPFILES_BYTES_;
        out[16] = 1u;
    }
    for (i = 0u; i < count; ++i) {
        const char *path = paths[i];
        const size_t len = strlen(path);
        size_t at = 0u;
        if (len == 0u) return LNV_ERR_INVALID_ARGUMENT;
        while (at < len) {
            const size_t from = at;
            uint16_t units[2];
            size_t n, k;
            uint32_t cp = lnv_utf8_decode(path, len, &at);
            if (cp == '/') cp = '\\';
            if (cp == LNV_REPLACEMENT_CHAR && !(at - from == 3u && memcmp(path + from, "\xEF\xBF\xBD", 3u) == 0)) return LNV_ERR_INVALID_DATA;
            n = cp >= 0x10000u ? 2u : 1u;
            units[0] = n == 2u ? (uint16_t)(0xD7C0u + (cp >> 10)) : (uint16_t)cp;
            units[1] = (uint16_t)(0xDC00u + (cp & 0x3FFu));
            for (k = 0u; k < n; ++k, pos += 2u) {
                if (out == NULL) continue;
                if (cap - pos < 2u) return LNV_ERR_LIMIT_EXCEEDED;
                out[pos] = (uint8_t)units[k];
                out[pos + 1u] = (uint8_t)(units[k] >> 8);
            }
        }
        if (out != NULL) {
            if (cap - pos < 2u) return LNV_ERR_LIMIT_EXCEEDED;
            out[pos] = out[pos + 1u] = 0u;
        }
        pos += 2u;
        if (pos > LNV_TRANSFER_MAX_BYTES) return LNV_ERR_LIMIT_EXCEEDED;
    }
    if (out != NULL) {
        if (cap - pos < 2u) return LNV_ERR_LIMIT_EXCEEDED;
        out[pos] = out[pos + 1u] = 0u;
    }
    *out_size = pos + 2u;
    return LNV_OK;
}

/* ==== Bitmaps ===================================================================================================== */

LnvResult lnv_clip_dib_prefix_(const uint8_t *dib, size_t size, uint32_t *out_head, size_t *out_prefix, const char **out_why)
{
    uint32_t head, bits, compression, used;
    size_t masks = 0u, colors = 0u, prefix;
    const char *why = NULL;
    if (out_why != NULL) *out_why = "";
    if (dib == NULL || size < 40u) {
        if (out_why != NULL) *out_why = "too small for a bitmap";
        return LNV_ERR_INVALID_DATA;
    }
    head = lnv_clip_u32_(dib);
    bits = lnv_clip_u32_(dib + 12u) >> 16;
    compression = lnv_clip_u32_(dib + 16u);
    used = lnv_clip_u32_(dib + 32u);
    colors = used;
    if (head < 40u || (size_t)head > size) {
        why = "wrong size of the head";
    } else if (compression <= 2u) {             /* BI_RGB, BI_RLE8, BI_RLE4 */
        if (bits == 1u || bits == 2u || bits == 4u || bits == 8u) {
            if (used == 0u) colors = (size_t)1u << bits;
        } else if (bits != 16u && bits != 24u && bits != 32u) {
            why = "wrong number of bits";
        }
    } else if (compression == 3u) {             /* BI_BITFIELDS: in the head from 52 bytes on, else after it */
        if (head == 40u) masks = 12u;
        else if (head < 52u) why = "no room for the masks";
    } else if (compression == 6u) {             /* BI_ALPHABITFIELDS */
        if (head == 40u) masks = 16u;
        else if (head < 56u) why = "no room for the masks";
    } else if (compression != 4u && compression != 5u) {   /* BI_JPEG, BI_PNG */
        why = "unknown compression";
    }
    if (why == NULL && (lnv_mul_overflow_size(colors, 4u, &colors) || lnv_add_overflow_size(colors, masks, &prefix) ||
                        prefix > size - (size_t)head)) {
        why = "more colors than there are bytes";
    }
    if (why != NULL) {
        if (out_why != NULL) *out_why = why;
        return LNV_ERR_INVALID_DATA;
    }
    if (out_head != NULL) *out_head = head;
    if (out_prefix != NULL) *out_prefix = (size_t)head + masks + colors;
    return LNV_OK;
}

LnvResult lnv_clip_bmp_inspect_(const uint8_t *bmp, size_t size, uint32_t *out_head, size_t *out_prefix, size_t *out_pixels,
                                const char **out_why)
{
    size_t prefix = 0u, pixels;
    LnvResult r;
    if (bmp == NULL || size < 54u || bmp[0] != 'B' || bmp[1] != 'M') {
        if (out_why != NULL) *out_why = "no BMP file";
        return LNV_ERR_INVALID_DATA;
    }
    r = lnv_clip_dib_prefix_(bmp + 14u, size - 14u, out_head, &prefix, out_why);
    if (r != LNV_OK) return r;
    pixels = lnv_clip_u32_(bmp + 10u);
    if (pixels < 14u + prefix || pixels > size) {
        if (out_why != NULL) *out_why = "wrong offset of the pixels";
        return LNV_ERR_INVALID_DATA;
    }
    if (out_prefix != NULL) *out_prefix = prefix;
    if (out_pixels != NULL) *out_pixels = pixels;
    return LNV_OK;
}

/* ================================================================================================================== */

const LnvClipConv_ *lnv_clip_conv_(void)
{
#if defined(_WIN32)
    static const LnvClipConv_ conv = { lnv_clip_html_decode_,  lnv_clip_html_encode_,        lnv_clip_files_decode_,
                                       lnv_clip_files_encode_, lnv_transfer_decode_uri_list_, lnv_transfer_encode_uri_list_ };
#else   /* the others are for the formats of Windows */
    static const LnvClipConv_ conv = { NULL, NULL, NULL, NULL, lnv_transfer_decode_uri_list_, lnv_transfer_encode_uri_list_ };
#endif
    return &conv;
}
