/*
 * Lunivect - Core tests: lists of files that come from other programs (RFC-0040 §3.1).
 * SPDX-License-Identifier: MIT
 */
#include "../../src/core/transfer_internal.h"
#include "lnv_test.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* What `text` gives, as "path|path|" and the number of lines that are of no use. */
static void tr_expect_at(int line, const char *text, size_t size, bool own, const char *want, uint32_t want_skipped)
{
    LnvTransferFiles_ f;
    char got[512];
    size_t at = 0u;
    uint32_t i;
    LnvResult r = lnv_transfer_decode_uri_list_(lnv_default_allocator(), (const uint8_t *)text, size, own, &f);
    got[0] = '\0';
    if (r != LNV_OK) lnv_test_failf(__FILE__, line, "returned %d", (int)r);
    for (i = 0u; i < f.count; ++i) {
        const int n = snprintf(got + at, sizeof(got) - at, "%s|", f.paths[i]);
        if (n < 0 || (size_t)n >= sizeof(got) - at) break;      /* cut off, so it is not `want` */
        at += (size_t)n;
    }
    if (strcmp(got, want) != 0) lnv_test_failf(__FILE__, line, "\"%s\" gives \"%s\", not \"%s\"", text, got, want);
    if (f.skipped != want_skipped) {
        lnv_test_failf(__FILE__, line, "\"%s\" skips %u, not %u", text, (unsigned)f.skipped, (unsigned)want_skipped);
    }
    lnv_transfer_files_free_(lnv_default_allocator(), &f);
    LNV_CHECK(f.paths == NULL && f.block == NULL);
}
#define TR_EXPECT(text, want, skipped)                                            \
    do {                                                                          \
        tr_expect_at(__LINE__, (text), strlen(text), false, (want), (skipped));   \
        tr_expect_at(__LINE__, (text), strlen(text), true, (want), (skipped));    \
    } while (0)

#if defined(_WIN32)
#define TR_C "C:"
#define TR_S "\\"
#else
#define TR_C "/C:"
#define TR_S "/"
#endif

static void test_transfer_decode(void)
{
    static const char elsewhere[] = "file://server/C:/a\r\nfile://server/share/a\r\nfile:////server/share/a";
    TR_EXPECT("", "", 0u);
    TR_EXPECT("file:///C:/a.txt", TR_C TR_S "a.txt|", 0u);
    TR_EXPECT("file:///C:/a%20b\r\nfile:///C:/%C3%A4\r\n", TR_C TR_S "a b|" TR_C TR_S "\xC3\xA4|", 0u);
    TR_EXPECT("\r\n\r\n#file:///C:/a\r\nFILE:///C:/b\nfile:/C:/c\r", TR_C TR_S "b|" TR_C TR_S "c|", 0u);
    TR_EXPECT("file://localhost/C:/a\r\nfile://LocalHost/C:/b", TR_C TR_S "a|" TR_C TR_S "b|", 0u);
    TR_EXPECT("file:///C:/a?version=2\r\nfile:///C:/b#top", TR_C TR_S "a|" TR_C TR_S "b|", 0u);
    /* On another computer, not a file, relative, not a URL at all. */
    tr_expect_at(__LINE__, elsewhere, sizeof(elsewhere) - 1u, false,
#if defined(_WIN32)
                 "", 3u);
#else
                 "//server/share/a|", 2u);
#endif
    TR_EXPECT("http://x/C:/a\r\nfile:C:/a\r\nC:/a\r\nfile:\r\nfile://\r\nfile://localhost", "", 6u);
    /* Escapes that are cut off or wrong, a NUL, and bytes that are not UTF-8. */
    TR_EXPECT("file:///C:/%\r\nfile:///C:/%2\r\nfile:///C:/%g0\r\nfile:///C:/%0g\r\nfile:///C:/a%00b\r\nfile:///C:/%FF", "", 6u);
    /* Some programs end the list with a NUL. */
    tr_expect_at(__LINE__, "file:///C:/a\r\n\0file:///C:/b", 28u, false, TR_C TR_S "a|", 0u);
#if defined(_WIN32)
    TR_EXPECT("file:///home/a\r\nfile:///\r\nfile:///C:\r\nfile:///C:/", "C:\\|", 3u);
    TR_EXPECT("file:///C%3A/a%2Fb", "C:\\a\\b|", 0u);
    /* A stream of a file, and what no file is called: from another program that is not what it looks like. */
    {
        static const char odd[] = "file:///C:/a:x\r\nfile:///C:/a%3Ax\r\nfile:///C:/%3F\r\nfile:///C:/%0A\r\nfile:///C:/%7C\r\nfile:///C:/ok";
        tr_expect_at(__LINE__, odd, sizeof(odd) - 1u, false, "C:\\ok|", 5u);
    }
#else
    TR_EXPECT("file:///home/a\r\nfile:///", "/home/a|/|", 0u);
#endif
}

static void test_transfer_limits(void)
{
    const LnvAllocator *alloc = lnv_default_allocator();
    static const char line[] = "file:///C:/a\n";
    const size_t each = sizeof(line) - 1u;
    size_t n = ((size_t)LNV_TRANSFER_MAX_FILES + 1u) * each, i, path;
    LnvTransferFiles_ f;
    char *text = (char *)malloc(n + 1u);
    LNV_REQUIRE(text != NULL);
    for (i = 0u; i < n; i += each) memcpy(text + i, line, each);
    LNV_CHECK_OK(lnv_transfer_decode_uri_list_(alloc, (const uint8_t *)text, n - each, false, &f));
    LNV_CHECK_EQ_U64(f.count, LNV_TRANSFER_MAX_FILES);
    LNV_CHECK(strcmp(f.paths[f.count - 1u], TR_C TR_S "a") == 0);
    lnv_transfer_files_free_(alloc, &f);
    LNV_CHECK_EQ_INT(lnv_transfer_decode_uri_list_(alloc, (const uint8_t *)text, n, false, &f), LNV_ERR_LIMIT_EXCEEDED);
    LNV_CHECK(f.paths == NULL && f.count == 0u && f.block == NULL);
    /* The longest path, and one more: that is one line that is of no use, not an error. */
    path = strlen(TR_C TR_S);
    memset(text, 'x', LNV_TRANSFER_MAX_PATH_BYTES_ + 32u);
    memcpy(text, "file:///C:/", 11u);
    n = 11u + LNV_TRANSFER_MAX_PATH_BYTES_ - path;
    LNV_CHECK_OK(lnv_transfer_decode_uri_list_(alloc, (const uint8_t *)text, n, false, &f));
    LNV_CHECK_EQ_U64(f.count, 1u);
    if (f.count == 1u) LNV_CHECK_EQ_U64(strlen(f.paths[0]), LNV_TRANSFER_MAX_PATH_BYTES_);
    lnv_transfer_files_free_(alloc, &f);
    LNV_CHECK_OK(lnv_transfer_decode_uri_list_(alloc, (const uint8_t *)text, n + 1u, false, &f));
    LNV_CHECK_EQ_U64(f.count, 0u);
    LNV_CHECK_EQ_U64(f.skipped, 1u);
#if defined(_WIN32)
    /* KI-1238: 4096-byte drive paths must round-trip encode -> decode and work with file://localhost/ (own = true/false). */
    {
        char *win_path = (char *)malloc(LNV_TRANSFER_MAX_PATH_BYTES_ + 2u);
        char *enc = (char *)malloc(LNV_TRANSFER_MAX_PATH_BYTES_ + 64u);
        const char *one[1];
        size_t enc_len = 0u;
        int own_pass;
        LNV_REQUIRE(win_path != NULL && enc != NULL);
        memset(win_path, 'x', LNV_TRANSFER_MAX_PATH_BYTES_);
        memcpy(win_path, "C:\\", 3u);
        win_path[LNV_TRANSFER_MAX_PATH_BYTES_] = '\0';
        one[0] = win_path;
        LNV_CHECK_OK(lnv_transfer_encode_uri_list_(one, 1u, LNV_TRANSFER_MAX_BYTES, enc, LNV_TRANSFER_MAX_PATH_BYTES_ + 64u, &enc_len));
        for (own_pass = 0; own_pass < 2; ++own_pass) {
            LNV_CHECK_OK(lnv_transfer_decode_uri_list_(alloc, (const uint8_t *)enc, enc_len, own_pass != 0, &f));
            LNV_CHECK_EQ_U64(f.count, 1u);
            LNV_CHECK_EQ_U64(f.skipped, 0u);
            if (f.count == 1u) LNV_CHECK(strcmp(f.paths[0], win_path) == 0);
            lnv_transfer_files_free_(alloc, &f);
        }
        memset(enc, 'y', LNV_TRANSFER_MAX_PATH_BYTES_ + 32u);
        memcpy(enc, "file://localhost/C:/", 20u);
        for (own_pass = 0; own_pass < 2; ++own_pass) {
            const size_t exact = 20u + LNV_TRANSFER_MAX_PATH_BYTES_ - 3u;
            LNV_CHECK_OK(lnv_transfer_decode_uri_list_(alloc, (const uint8_t *)enc, exact, own_pass != 0, &f));
            LNV_CHECK_EQ_U64(f.count, 1u);
            LNV_CHECK_EQ_U64(f.skipped, 0u);
            if (f.count == 1u) LNV_CHECK_EQ_U64(strlen(f.paths[0]), LNV_TRANSFER_MAX_PATH_BYTES_);
            lnv_transfer_files_free_(alloc, &f);
            LNV_CHECK_OK(lnv_transfer_decode_uri_list_(alloc, (const uint8_t *)enc, exact + 1u, own_pass != 0, &f));
            LNV_CHECK_EQ_U64(f.count, 0u);
            LNV_CHECK_EQ_U64(f.skipped, 1u);
        }
        free(enc);
        free(win_path);
    }
#endif
    LNV_CHECK_EQ_INT(lnv_transfer_decode_uri_list_(alloc, (const uint8_t *)text, (size_t)LNV_TRANSFER_MAX_BYTES + 1u, false, &f),
                     LNV_ERR_LIMIT_EXCEEDED);
    free(text);
}

static void test_transfer_oom(void)
{
    LnvTrackingAllocator t;
    LnvAllocStats st;
    LnvTransferFiles_ f;
    static const char text[] = "file:///C:/a\nfile:///C:/b";
    LNV_CHECK_OK(lnv_tracking_allocator_init(&t, lnv_default_allocator()));
    lnv_tracking_allocator_fail_after(&t, 0);
    LNV_CHECK_EQ_INT(lnv_transfer_decode_uri_list_(&t.iface, (const uint8_t *)text, sizeof(text) - 1u, false, &f), LNV_ERR_OUT_OF_MEMORY);
    LNV_CHECK(f.paths == NULL && f.count == 0u && f.skipped == 0u);
    lnv_tracking_allocator_fail_after(&t, -1);
    LNV_CHECK_OK(lnv_transfer_decode_uri_list_(&t.iface, (const uint8_t *)text, sizeof(text) - 1u, false, &f));
    LNV_CHECK_EQ_U64(f.count, 2u);
    lnv_transfer_files_free_(&t.iface, &f);
    lnv_tracking_allocator_stats(&t, &st);
    LNV_CHECK_EQ_U64(st.live_count, 0u);
    lnv_tracking_allocator_destroy(&t);
}

/* What this program has written it can read again, also where a path begins with the name of a computer. */
static void test_transfer_round_trip(void)
{
#if defined(_WIN32)
    static const char *const paths[] = { "C:\\a b.txt", "\\\\server\\share\\a #1.txt", "\\\\localhost\\share\\a", "\\\\s\\t",
                                         "\\\\?\\C:\\a" };
#else
    static const char *const paths[] = { "/a b.txt", "/", "//a" };
#endif
    const uint32_t count = (uint32_t)(sizeof(paths) / sizeof(paths[0]));
    LnvTransferFiles_ f;
    char text[512];
    size_t len;
    uint32_t i;
    LNV_CHECK_OK(lnv_transfer_encode_uri_list_(paths, count, sizeof(text), text, sizeof(text), &len));
    LNV_CHECK_OK(lnv_transfer_decode_uri_list_(lnv_default_allocator(), (const uint8_t *)text, len, true, &f));
    LNV_CHECK_EQ_U64(f.count, count);
    LNV_CHECK_EQ_U64(f.skipped, 0u);
    for (i = 0u; i < f.count && i < count; ++i) LNV_CHECK(strcmp(f.paths[i], paths[i]) == 0);
    lnv_transfer_files_free_(lnv_default_allocator(), &f);
#if defined(_WIN32)
    {
        /* Without a share, with an empty one, and a drive of this computer after all. */
        static const char bad[] = "file://server\r\nfile://server/\r\nfile://server//a\r\nfile://%2Fa/b\r\nfile://?/b\r\n"
                                  "file://LocalHost/c%3a/a";
        static char far_too_long[LNV_TRANSFER_MAX_PATH_BYTES_ + 32u];
        tr_expect_at(__LINE__, bad, sizeof(bad) - 1u, true, "c:\\a|", 5u);
        /* The two backslashes count too. */
        memset(far_too_long, 'a', sizeof(far_too_long));
        memcpy(far_too_long, "file://s/", 9u);
        LNV_CHECK_OK(lnv_transfer_decode_uri_list_(lnv_default_allocator(), (const uint8_t *)far_too_long,
                                                   7u + LNV_TRANSFER_MAX_PATH_BYTES_ - 2u, true, &f));
        LNV_CHECK_EQ_U64(f.count, 1u);
        if (f.count == 1u) LNV_CHECK_EQ_U64(strlen(f.paths[0]), LNV_TRANSFER_MAX_PATH_BYTES_);
        lnv_transfer_files_free_(lnv_default_allocator(), &f);
        tr_expect_at(__LINE__, far_too_long, 7u + LNV_TRANSFER_MAX_PATH_BYTES_ - 1u, true, "", 1u);
    }
#endif
}

/* The encoder as it was before it shared the characters with lnv_url_append_encoded: what other programs get stays the same. */
static bool tr_before_is_drive(const char *path, size_t len)
{
    return len >= 3u && ((path[0] >= 'A' && path[0] <= 'Z') || (path[0] >= 'a' && path[0] <= 'z')) && path[1] == ':' && (path[2] == '\\' || path[2] == '/');
}

static bool tr_before_unreserved(unsigned char c)
{
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
           c == '-' || c == '.' || c == '_' || c == '~';
}

static LnvResult tr_before_encode(const char *const *paths, uint32_t count, size_t max_bytes,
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

        is_drive = tr_before_is_drive(fp, flen);
        is_unc = flen >= 3u && fp[0] == '\\' && fp[1] == '\\';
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
            if (tr_before_unreserved(c) || c == '/' || (is_drive && k == 1u && c == ':')) {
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

static void test_transfer_same_bytes(void)
{
    static const char *const pieces[] = { "/", "\\", "C:", "c", ":", "\\\\", "?", "a", "Z", "0", "-._~", " ", "%", "#", "&", "\xE5\x9B\xBE", "\xFF", "\x01", "\x7F", "!$'()*+,;=@[]", "\"<>^`{|}" };
    uint64_t state = 7u;
    unsigned i, good = 0u;
    for (i = 0u; i < 200000u; ++i) {
        char text[3][96], now[1024], before[1024];
        const char *paths[3];
        const uint32_t count = i % 4u;
        const size_t cap = i % 5u == 0u ? i / 5u % 300u + 1u : sizeof(now), max = i % 7u == 0u ? i / 7u % 300u : sizeof(now);
        size_t now_len = 1u, before_len = 2u, k;
        LnvResult a, b;
        for (k = 0u; k < 3u; ++k) {
            static const char *const starts[] = { "/", "C:\\", "\\\\s\\", "d:/", "" };
            unsigned n;
            state = state * 6364136223846793005ull + 1442695040888963407ull;
            (void)snprintf(text[k], sizeof(text[k]), "%s", starts[(state >> 40) % 5u]);
            for (n = (unsigned)(state >> 50) % 6u; n > 0u; --n) {
                state = state * 6364136223846793005ull + 1442695040888963407ull;
                {
                    const size_t at = strlen(text[k]);
                    (void)snprintf(text[k] + at, sizeof(text[k]) - at, "%s", pieces[(state >> 40) % LNV_ARRAY_COUNT(pieces)]);
                }
            }
            paths[k] = text[k];
        }
        memset(now, 0, sizeof(now));
        memset(before, 0, sizeof(before));
        a = lnv_transfer_encode_uri_list_(paths, count, max, i % 3u != 0u ? now : NULL, cap, &now_len);
        b = tr_before_encode(paths, count, max, i % 3u != 0u ? before : NULL, cap, &before_len);
        if (a != b || now_len != before_len || (a == LNV_OK && strcmp(now, before) != 0)) {
            lnv_test_failf(__FILE__, __LINE__, "%u: %s, \"%s\", before %s, \"%s\"", i, lnv_result_name(a), now, lnv_result_name(b), before);
        }
        good += a == LNV_OK && count > 0u;
    }
    LNV_CHECK(good > 20000u);
}

LNV_TEST_SUITE(transfer) = {
    {"transfer.same_bytes", test_transfer_same_bytes},
    {"transfer.round_trip", test_transfer_round_trip},
    {"transfer.decode", test_transfer_decode},
    {"transfer.limits", test_transfer_limits},
    {"transfer.oom", test_transfer_oom},
};
LNV_TEST_SUITE_COUNT(transfer);
