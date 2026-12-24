/*
 * Lunivect Core - lists of files as "text/uri-list" (RFC 2483), for dragging and the clipboard (RFC-0040).
 * SPDX-License-Identifier: MIT
 */
#include "transfer_internal.h"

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

static bool lnv_transfer_uri_unreserved_(unsigned char c)
{
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
           c == '-' || c == '.' || c == '_' || c == '~';
}

LnvResult lnv_transfer_encode_uri_list_(const char *const *paths, uint32_t count, size_t max_bytes,
                                        char *out_buf, size_t out_cap, size_t *out_len)
{
    static const char hex[] = "0123456789ABCDEF";
    size_t pos = 0u;
    uint32_t i;

    if (out_len != NULL) *out_len = 0u;
    if (count > 0u && paths == NULL) return LNV_ERR_INVALID_ARGUMENT;

    for (i = 0u; i < count; ++i) {
        const char *fp = paths[i];
        size_t flen = 0u;
        size_t k;
        bool is_drive;
        bool is_unc;
        size_t start_idx = 0u;
        const char *prefix;
        size_t prefix_len;

        if (fp == NULL) return LNV_ERR_INVALID_ARGUMENT;
        while (flen <= LNV_TRANSFER_MAX_PATH_BYTES_ && fp[flen] != '\0') ++flen;
        if (flen == 0u || flen > LNV_TRANSFER_MAX_PATH_BYTES_) return LNV_ERR_INVALID_ARGUMENT;
        if (!lnv_utf8_validate(fp, flen, NULL)) return LNV_ERR_INVALID_ARGUMENT;
        for (k = 0u; k < flen; ++k) {
            unsigned char c = (unsigned char)fp[k];
            if (c < 0x20u || c == 0x7Fu) return LNV_ERR_INVALID_ARGUMENT;
        }
        if (!lnv_transfer_is_abs_path_(fp, flen)) return LNV_ERR_INVALID_ARGUMENT;

        is_drive = lnv_transfer_uri_is_drive_(fp, flen);
        is_unc = lnv_transfer_uri_is_unc_(fp, flen);
        if (is_drive) {
            prefix = "file:///";
            prefix_len = 8u;
            start_idx = 0u;
        } else if (is_unc) {
            prefix = "file://";
            prefix_len = 7u;
            start_idx = 2u;
        } else {
            prefix = "file://";
            prefix_len = 7u;
            start_idx = 0u;
        }

        if (lnv_add_overflow_size(pos, prefix_len, &pos)) return LNV_ERR_OVERFLOW;
        if (pos > max_bytes) return LNV_ERR_LIMIT_EXCEEDED;
        if (out_buf != NULL) {
            if (pos + 1u > out_cap) return LNV_ERR_LIMIT_EXCEEDED;
            memcpy(out_buf + (pos - prefix_len), prefix, prefix_len);
        }

        for (k = start_idx; k < flen; ++k) {
            unsigned char c = (unsigned char)fp[k];
            if ((is_drive || is_unc) && c == '\\') c = '/';
            if (lnv_transfer_uri_unreserved_(c) || c == '/' || (is_drive && k == 1u && c == ':')) {
                if (lnv_add_overflow_size(pos, 1u, &pos)) return LNV_ERR_OVERFLOW;
                if (pos > max_bytes) return LNV_ERR_LIMIT_EXCEEDED;
                if (out_buf != NULL) {
                    if (pos + 1u > out_cap) return LNV_ERR_LIMIT_EXCEEDED;
                    out_buf[pos - 1u] = (char)c;
                }
            } else {
                if (lnv_add_overflow_size(pos, 3u, &pos)) return LNV_ERR_OVERFLOW;
                if (pos > max_bytes) return LNV_ERR_LIMIT_EXCEEDED;
                if (out_buf != NULL) {
                    if (pos + 1u > out_cap) return LNV_ERR_LIMIT_EXCEEDED;
                    out_buf[pos - 3u] = '%';
                    out_buf[pos - 2u] = hex[(c >> 4u) & 0x0Fu];
                    out_buf[pos - 1u] = hex[c & 0x0Fu];
                }
            }
        }

        if (lnv_add_overflow_size(pos, 2u, &pos)) return LNV_ERR_OVERFLOW;
        if (pos > max_bytes) return LNV_ERR_LIMIT_EXCEEDED;
        if (out_buf != NULL) {
            if (pos + 1u > out_cap) return LNV_ERR_LIMIT_EXCEEDED;
            out_buf[pos - 2u] = '\r';
            out_buf[pos - 1u] = '\n';
        }
    }

    if (out_buf != NULL) {
        if (pos + 1u > out_cap) return LNV_ERR_LIMIT_EXCEEDED;
        out_buf[pos] = '\0';
    }
    if (out_len != NULL) *out_len = pos;
    return LNV_OK;
}

static int lnv_transfer_hex_(uint8_t c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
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

/* The path in one line; its length, or 0 if it is not a local file that can be named here. */
static size_t lnv_transfer_uri_path_(const uint8_t *s, size_t n, bool own, char out[LNV_TRANSFER_MAX_PATH_BYTES_ + 1u])
{
    size_t i, len = 0u;
    bool host = false; /* `out` begins with the name of a computer */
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
            int hi = i + 2u < n ? lnv_transfer_hex_(s[i + 1u]) : -1;
            int lo = i + 2u < n ? lnv_transfer_hex_(s[i + 2u]) : -1;
            if (hi < 0 || lo < 0) return 0u;
            c = (uint8_t)(hi * 16 + lo);
            i += 2u;
        }
        if (c == 0u || len >= LNV_TRANSFER_MAX_PATH_BYTES_) return 0u;
        out[len++] = (char)c;
    }
#if defined(_WIN32)
    for (i = 0u; i < len; ++i) {
        if (out[i] == '/') out[i] = '\\';
    }
    if (host && !(lnv_transfer_starts_((const uint8_t *)out, len, "localhost\\") && lnv_transfer_uri_is_drive_(out + 10, len - 10u))) {
        const char *share = (const char *)memchr(out, '\\', len);
        if (share == NULL || share == out || share + 1 == out + len || share[1] == '\\') return 0u;
        if (len + 2u > LNV_TRANSFER_MAX_PATH_BYTES_) return 0u;
        memmove(out + 2, out, len);
        out[0] = out[1] = '\\';
        len += 2u;
    } else {
        size_t skip = host ? 10u : 1u;
        if (!lnv_transfer_uri_is_drive_(out + skip, len - skip)) return 0u;
        len -= skip;
        memmove(out, out + skip, len);
    }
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
