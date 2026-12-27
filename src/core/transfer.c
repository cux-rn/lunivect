/*
 * Lunivect Core - lists of files as "text/uri-list" (RFC 2483), for dragging and the clipboard (RFC-0040).
 * SPDX-License-Identifier: MIT
 */
#include "transfer_internal.h"

#include "url_internal.h"

#include <string.h>

static bool lnv_transfer_uri_is_drive_(const char *path, size_t len)
{
    return len >= 3u &&
           ((path[0] >= 'A' && path[0] <= 'Z') || (path[0] >= 'a' && path[0] <= 'z')) &&
           path[1] == ':' && (path[2] == '\\' || path[2] == '/');
}

static bool lnv_transfer_uri_is_unc_(const char *path, size_t len)
{
    return len >= 3u && path[0] == '\\' && path[1] == '\\';
}

bool lnv_transfer_is_abs_path_(const char *path, size_t len)
{
    return len > 0u &&
           (path[0] == '/' || lnv_transfer_uri_is_drive_(path, len) || lnv_transfer_uri_is_unc_(path, len));
}

LnvResult lnv_transfer_encode_uri_list_(const char *const *paths, uint32_t count, size_t max_bytes,
                                        char *out_buf, size_t out_cap, size_t *out_len)
{
    size_t pos = 0u;
    uint32_t i;

    if (out_len != NULL) *out_len = 0u;
    if (count > 0u && paths == NULL) return LNV_ERR_INVALID_ARGUMENT;

    for (i = 0u; i < count; ++i) {
        const char *fp = paths[i];
        size_t flen = 0u, start, end;
        size_t k;
        bool is_drive;
        bool is_unc;
        LnvStr prefix, rest;
        uint32_t flags;

        if (fp == NULL) return LNV_ERR_INVALID_ARGUMENT;
        while (flen <= LNV_TRANSFER_MAX_PATH_BYTES_ && fp[flen] != '\0') ++flen;
        if (flen == 0u || flen > LNV_TRANSFER_MAX_PATH_BYTES_) return LNV_ERR_INVALID_ARGUMENT;
        if (!lnv_utf8_validate(fp, flen, NULL)) return LNV_ERR_INVALID_ARGUMENT;
        for (k = 0u; k < flen; ++k) {
            unsigned char c = (unsigned char)fp[k];
            if (c < 0x20u || c == 0x7Fu) return LNV_ERR_INVALID_ARGUMENT;
        }
        if (!lnv_transfer_is_abs_path_(fp, flen)) return LNV_ERR_INVALID_ARGUMENT;

        /* Not lnv_url_from_file_path: that would also change the spelling of the path. */
        is_drive = lnv_transfer_uri_is_drive_(fp, flen);
        is_unc = lnv_transfer_uri_is_unc_(fp, flen);
        prefix = is_drive ? LNV_STR("file:///") : LNV_STR("file://");
        start = is_drive || is_unc ? 2u : 0u; /* "C:", where the ':' stays; the two backslashes are in the prefix */
        rest = lnv_str_make(fp + start, flen - start);
        flags = LNV_URL_KEEP_SLASH | (start > 0u ? LNV_URL_BACKSLASH_IS_SLASH_ : 0u);

        /* No more than three times a path, and not near the end of size_t. */
        if (lnv_add_overflow_size(pos, prefix.len + (is_drive ? 2u : 0u) + lnv_url_encode_(rest, flags, NULL) + 2u, &end)) {
            return LNV_ERR_OVERFLOW;
        }
        if (end > max_bytes) return LNV_ERR_LIMIT_EXCEEDED;
        if (out_buf != NULL) {
            if (end >= out_cap) return LNV_ERR_LIMIT_EXCEEDED;
            memcpy(out_buf + pos, prefix.ptr, prefix.len);
            pos += prefix.len;
            if (is_drive) {
                memcpy(out_buf + pos, fp, 2u);
                pos += 2u;
            }
            pos += lnv_url_encode_(rest, flags, out_buf + pos);
            out_buf[pos] = '\r';
            out_buf[pos + 1u] = '\n';
        }
        pos = end;
    }

    if (out_buf != NULL) {
        if (pos + 1u > out_cap) return LNV_ERR_LIMIT_EXCEEDED;
        out_buf[pos] = '\0';
    }
    if (out_len != NULL) *out_len = pos;
    return LNV_OK;
}

/* Whether `s` begins with `word`, which is in lower case. */
static bool lnv_transfer_starts_(const uint8_t *s, size_t n, const char *word)
{
    size_t i;
    for (i = 0u; word[i] != '\0'; ++i) {
        uint8_t c;
        if (i >= n) return false;
        c = s[i];
        if (c >= 'A' && c <= 'Z') c = (uint8_t)(c + 32);
        if (c != (uint8_t)word[i]) return false;
    }
    return true;
}

bool lnv_transfer_is_windows_name_(const char *path, size_t n)
{
    size_t i;
    for (i = 0u; i < n; ++i) {
        const unsigned char c = (unsigned char)path[i];
        if (c < 0x20u || c == 0x7Fu || c == '"' || c == '*' || c == '<' || c == '>' || c == '?' || c == '|' || (c == ':' && i != 1u)) return false;
    }
    return true;
}

/* The path in one line; its length, or 0 if it is not a local file that can be named here. */
static size_t lnv_transfer_uri_path_(const uint8_t *s, size_t n, bool own, char out[LNV_TRANSFER_MAX_PATH_BYTES_ + 1u])
{
    size_t i, len = 0u;
    bool host = false; /* `raw` begins with the name of a computer */
#if defined(_WIN32)
    /* Room for up to "localhost\\" before prefix stripping, so 4096-byte drive paths are not truncated early. */
    char raw[LNV_TRANSFER_MAX_PATH_BYTES_ + 10u];
    char *const dst = raw;
    const size_t cap = sizeof(raw);
#else
    char *const dst = out;
    const size_t cap = LNV_TRANSFER_MAX_PATH_BYTES_;
#endif
    if (!lnv_transfer_starts_(s, n, "file:")) return 0u;
    s += 5;
    n -= 5u;
    if (n >= 2u && s[0] == '/' && s[1] == '/') {
        s += 2;
        n -= 2u;
#if defined(_WIN32)
        host = own && n > 0u && s[0] != '/';
#else
        LNV_UNUSED(own); /* such a path has no name here */
#endif
        if (!host && lnv_transfer_starts_(s, n, "localhost/")) {
            s += 9;
            n -= 9u;
        }
    }
    if (n == 0u || (s[0] != '/' && !host)) return 0u; /* on another computer, or not absolute */
    for (i = 0u; i < n; ++i) {
        uint8_t c = s[i];
        if (c == '?' || c == '#') break;
        if (c == '%') {
            const int byte = lnv_url_hex_byte_((const char *)s + i + 1u, n - i - 1u);
            if (byte < 0) return 0u;
            c = (uint8_t)byte;
            i += 2u;
        }
        if (c == 0u || len >= cap) return 0u;
        dst[len++] = (char)c;
    }
#if defined(_WIN32)
    for (i = 0u; i < len; ++i) {
        if (raw[i] == '/') raw[i] = '\\';
    }
    if (host && !(lnv_transfer_starts_((const uint8_t *)raw, len, "localhost\\") && lnv_transfer_uri_is_drive_(raw + 10, len - 10u))) {
        const char *share = (const char *)memchr(raw, '\\', len);
        if (share == NULL || share == raw || share + 1 == raw + len || share[1] == '\\') return 0u;
        if (len + 2u > LNV_TRANSFER_MAX_PATH_BYTES_) return 0u;
        out[0] = out[1] = '\\';
        memcpy(out + 2, raw, len);
        len += 2u;
    } else {
        size_t skip = host ? 10u : 1u;
        if (len < skip || !lnv_transfer_uri_is_drive_(raw + skip, len - skip)) return 0u;
        len -= skip;
        if (len > LNV_TRANSFER_MAX_PATH_BYTES_) return 0u;
        memcpy(out, raw + skip, len);
    }
    if (!own && !lnv_transfer_is_windows_name_(out, len)) return 0u;
#endif
    out[len] = '\0';
    return lnv_utf8_validate(out, len, NULL) ? len : 0u;
}

LnvResult lnv_transfer_decode_uri_list_(const LnvAllocator *alloc, const uint8_t *data, size_t size, bool own,
                                        LnvTransferFiles_ *out)
{
    char path[LNV_TRANSFER_MAX_PATH_BYTES_ + 1u];
    size_t bytes = 0u;
    int pass;
    memset(out, 0, sizeof(*out));
    if (size > LNV_TRANSFER_MAX_BYTES) return LNV_ERR_LIMIT_EXCEEDED;
    for (pass = 0; pass < 2; ++pass) {
        const char **paths = (const char **)out->block;
        char *text = NULL;
        size_t at = 0u;
        uint32_t count = 0u, skipped = 0u;
        if (pass == 1) text = (char *)out->block + (size_t)out->count * sizeof(char *);
        while (at < size && data[at] != 0u) {
            size_t end = at, len;
            while (end < size && data[end] != 0u && data[end] != '\r' && data[end] != '\n') end++;
            if (end > at && data[at] != '#') {
                len = lnv_transfer_uri_path_(data + at, end - at, own, path);
                if (len == 0u) {
                    skipped++;
                } else if (pass == 0) {
                    bytes += len + 1u; /* no more than 3 bytes of `data` give one of these */
                    if (++count > LNV_TRANSFER_MAX_FILES || bytes > LNV_TRANSFER_MAX_FILE_BYTES_) {
                        return LNV_ERR_LIMIT_EXCEEDED;
                    }
                } else {
                    memcpy(text, path, len + 1u);
                    paths[count++] = text;
                    text += len + 1u;
                }
            }
            at = end < size && data[end] != 0u ? end + 1u : end;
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

void lnv_transfer_files_free_(const LnvAllocator *alloc, LnvTransferFiles_ *files)
{
    if (files->block != NULL) lnv_free(alloc, files->block, files->block_size, LNV_ALIGNOF(char *));
    memset(files, 0, sizeof(*files));
}

static bool lnv_transfer_mime_is_tchar_(unsigned char c)
{
    if ((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')) return true;
    switch (c) {
    case '!': case '#': case '$': case '%': case '&': case '\'': case '*':
    case '+': case '-': case '.': case '^': case '_': case '`': case '|': case '~':
        return true;
    default:
        return false;
    }
}

static char lnv_transfer_mime_lower_(unsigned char c)
{
    return (c >= 'A' && c <= 'Z') ? (char)(c - 'A' + 'a') : (char)c;
}

bool lnv_transfer_mime_canonicalize_(const char *mime, char out[LNV_TRANSFER_MAX_TYPE_LEN + 1u], size_t *out_len)
{
    size_t len = 0u, i = 0u, w = 0u, start;
    if (mime == NULL || out == NULL) return false;
    while (len <= LNV_TRANSFER_MAX_TYPE_LEN && mime[len] != '\0') ++len;
    if (len == 0u || len > LNV_TRANSFER_MAX_TYPE_LEN) return false;

    /* <type> */
    start = i;
    while (i < len && lnv_transfer_mime_is_tchar_((unsigned char)mime[i])) {
        out[w++] = lnv_transfer_mime_lower_((unsigned char)mime[i++]);
    }
    if (i == start || i >= len || mime[i] != '/') return false;
    out[w++] = '/';
    ++i;

    /* <subtype> */
    start = i;
    while (i < len && lnv_transfer_mime_is_tchar_((unsigned char)mime[i])) {
        out[w++] = lnv_transfer_mime_lower_((unsigned char)mime[i++]);
    }
    if (i == start) return false;

    /* Zero or more ";[ ]<key>=<value>" parameters (RFC-0026 §3.1) */
    while (i < len) {
        if (mime[i] != ';') return false;
        out[w++] = ';';
        ++i;
        if (i < len && mime[i] == ' ') ++i; /* optional single space 0x20 stripped in canonical form */

        /* <key>: non-empty tchar, lowercased */
        start = i;
        while (i < len && lnv_transfer_mime_is_tchar_((unsigned char)mime[i])) {
            out[w++] = lnv_transfer_mime_lower_((unsigned char)mime[i++]);
        }
        if (i == start || i >= len || mime[i] != '=') return false;
        out[w++] = '=';
        ++i;

        /* <value>: non-empty visible ASCII 0x21..0x7E excluding ';', case preserved */
        start = i;
        while (i < len) {
            unsigned char c = (unsigned char)mime[i];
            if (c == ';') break;
            if (c < 0x21u || c > 0x7Eu) return false;
            out[w++] = (char)c;
            ++i;
        }
        if (i == start) return false;
    }

    out[w] = '\0';
    if (out_len != NULL) *out_len = w;
    return true;
}

bool lnv_transfer_utf8_sanitized_fits_(const uint8_t *s, size_t len, size_t max_bytes, size_t *out_len)
{
    size_t i = 0u, out = 0u;
    if (len > max_bytes) return false;
    while (i < len) {
        size_t start = i, add;
        uint32_t cp;
        if (s[i] < 0x80u) {
            ++i;
            add = 1u;
        } else {
            cp = lnv_utf8_decode((const char *)s, len, &i);
            if (cp == LNV_REPLACEMENT_CHAR &&
                !(i - start == 3u && s[start] == 0xEFu && s[start + 1u] == 0xBFu && s[start + 2u] == 0xBDu)) {
                add = 3u;
            } else {
                add = i - start;
            }
        }
        if (add > max_bytes - out) return false;
        out += add;
    }
    if (out_len != NULL) *out_len = out;
    return true;
}
