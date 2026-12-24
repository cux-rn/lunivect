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
static void tr_expect_at(int line, const char *text, size_t size, const char *want, uint32_t want_skipped)
{
    LnvTransferFiles_ f;
    char got[512];
    size_t at = 0u;
    uint32_t i;
    LnvResult r = lnv_transfer_decode_uri_list_(lnv_default_allocator(), (const uint8_t *)text, size, &f);
    got[0] = '\0';
    if (r != LNV_OK) lnv_test_failf(__FILE__, line, "returned %d", (int)r);
    for (i = 0u; i < f.count; ++i) at += (size_t)snprintf(got + at, sizeof(got) - at, "%s|", f.paths[i]);
    if (strcmp(got, want) != 0) lnv_test_failf(__FILE__, line, "\"%s\" gives \"%s\", not \"%s\"", text, got, want);
    if (f.skipped != want_skipped) {
        lnv_test_failf(__FILE__, line, "\"%s\" skips %u, not %u", text, (unsigned)f.skipped, (unsigned)want_skipped);
    }
    lnv_transfer_files_free_(lnv_default_allocator(), &f);
    LNV_CHECK(f.paths == NULL && f.block == NULL);
}
#define TR_EXPECT(text, want, skipped) tr_expect_at(__LINE__, (text), strlen(text), (want), (skipped))

#if defined(_WIN32)
#define TR_C "C:"
#define TR_S "\\"
#else
#define TR_C "/C:"
#define TR_S "/"
#endif

static void test_transfer_decode(void)
{
    TR_EXPECT("", "", 0u);
    TR_EXPECT("file:///C:/a.txt", TR_C TR_S "a.txt|", 0u);
    TR_EXPECT("file:///C:/a%20b\r\nfile:///C:/%C3%A4\r\n", TR_C TR_S "a b|" TR_C TR_S "\xC3\xA4|", 0u);
    TR_EXPECT("\r\n\r\n#file:///C:/a\r\nFILE:///C:/b\nfile:/C:/c\r", TR_C TR_S "b|" TR_C TR_S "c|", 0u);
    TR_EXPECT("file://localhost/C:/a\r\nfile://LocalHost/C:/b", TR_C TR_S "a|" TR_C TR_S "b|", 0u);
    TR_EXPECT("file:///C:/a?version=2\r\nfile:///C:/b#top", TR_C TR_S "a|" TR_C TR_S "b|", 0u);
    /* On another computer, not a file, relative, not a URL at all. */
    TR_EXPECT("file://server/C:/a\r\nhttp://x/C:/a\r\nfile:C:/a\r\nC:/a\r\nfile:\r\nfile://\r\nfile://localhost", "", 7u);
    /* Escapes that are cut off or wrong, a NUL, and bytes that are not UTF-8. */
    TR_EXPECT("file:///C:/%\r\nfile:///C:/%2\r\nfile:///C:/%g0\r\nfile:///C:/%0g\r\nfile:///C:/a%00b\r\nfile:///C:/%FF", "", 6u);
    /* Some programs end the list with a NUL. */
    tr_expect_at(__LINE__, "file:///C:/a\r\n\0file:///C:/b", 28u, TR_C TR_S "a|", 0u);
#if defined(_WIN32)
    TR_EXPECT("file:///home/a\r\nfile:///\r\nfile:///C:\r\nfile:///C:/", "C:\\|", 3u);
    TR_EXPECT("file:///C%3A/a%2Fb", "C:\\a\\b|", 0u);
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
    LNV_CHECK_OK(lnv_transfer_decode_uri_list_(alloc, (const uint8_t *)text, n - each, &f));
    LNV_CHECK_EQ_U64(f.count, LNV_TRANSFER_MAX_FILES);
    LNV_CHECK(strcmp(f.paths[f.count - 1u], TR_C TR_S "a") == 0);
    lnv_transfer_files_free_(alloc, &f);
    LNV_CHECK_EQ_INT(lnv_transfer_decode_uri_list_(alloc, (const uint8_t *)text, n, &f), LNV_ERR_LIMIT_EXCEEDED);
    LNV_CHECK(f.paths == NULL && f.count == 0u && f.block == NULL);
    /* The longest path, and one more: that is one line that is of no use, not an error. */
    path = strlen(TR_C TR_S);
    memset(text, 'x', LNV_TRANSFER_MAX_PATH_BYTES_ + 32u);
    memcpy(text, "file:///C:/", 11u);
    n = 11u + LNV_TRANSFER_MAX_PATH_BYTES_ - path;
#if defined(_WIN32)
    n--; /* the slash before the drive counts while it is read */
#endif
    LNV_CHECK_OK(lnv_transfer_decode_uri_list_(alloc, (const uint8_t *)text, n, &f));
    LNV_CHECK_EQ_U64(f.count, 1u);
    lnv_transfer_files_free_(alloc, &f);
    LNV_CHECK_OK(lnv_transfer_decode_uri_list_(alloc, (const uint8_t *)text, n + 1u, &f));
    LNV_CHECK_EQ_U64(f.count, 0u);
    LNV_CHECK_EQ_U64(f.skipped, 1u);
    LNV_CHECK_EQ_INT(lnv_transfer_decode_uri_list_(alloc, (const uint8_t *)text, (size_t)LNV_TRANSFER_MAX_BYTES + 1u, &f),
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
    LNV_CHECK_EQ_INT(lnv_transfer_decode_uri_list_(&t.iface, (const uint8_t *)text, sizeof(text) - 1u, &f), LNV_ERR_OUT_OF_MEMORY);
    LNV_CHECK(f.paths == NULL && f.count == 0u && f.skipped == 0u);
    lnv_tracking_allocator_fail_after(&t, -1);
    LNV_CHECK_OK(lnv_transfer_decode_uri_list_(&t.iface, (const uint8_t *)text, sizeof(text) - 1u, &f));
    LNV_CHECK_EQ_U64(f.count, 2u);
    lnv_transfer_files_free_(&t.iface, &f);
    lnv_tracking_allocator_stats(&t, &st);
    LNV_CHECK_EQ_U64(st.live_count, 0u);
    lnv_tracking_allocator_destroy(&t);
}

LNV_TEST_SUITE(transfer) = {
    {"transfer.decode", test_transfer_decode},
    {"transfer.limits", test_transfer_limits},
    {"transfer.oom", test_transfer_oom},
};
LNV_TEST_SUITE_COUNT(transfer);
