/*
 * Isolated Windows clipboard tests: files and HTML (RFC-0040 §7.3, KI-185). Runs in a window station of its own, see
 * win32_clip_iso_helper.c. Windows itself reads the lists of files that we write (DragQueryFileW).
 * SPDX-License-Identifier: MIT
 */
#if !defined(_WIN32)
typedef int lnv_iso_formats_empty_;
#else

#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#  define NOMINMAX
#endif
#include <windows.h>
#include <shellapi.h>

#include "win32_clip_iso.h"
#include "lunivect/platform.h"
#include "platform_internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

static LnvClipboardItem iso_item_(const char *type, const char *text)
{
    LnvClipboardItem it;
    it.mime_type = type;
    it.data = (const uint8_t *)text;
    it.size = strlen(text);
    return it;
}

/* Whether the platform reads exactly this for `type`; NULL: `result` is not LNV_OK. */
static bool iso_reads_(LnvPlatform *p, const char *type, LnvResult result, const char *text)
{
    uint8_t *data = NULL;
    size_t size = 0u;
    LnvResult r = lnv_platform_clipboard_get_data(p, type, &data, &size);
    bool same = r == result && (r != LNV_OK || (size == strlen(text) && (size == 0u ? data == NULL : memcmp(data, text, size) == 0)));
    if (!same) {
        fprintf(stderr, "%s: result %d, %u bytes '%.*s'\n", type, (int)r, (unsigned)size, (int)size, data != NULL ? (const char *)data : "");
    }
    lnv_platform_clipboard_free(p, data);
    return same;
}

static uint32_t iso_count_(LnvPlatform *p, const char *type)
{
    LnvStrBuf sb;
    uint32_t n = 0u;
    size_t at = 0u;
    lnv_strbuf_init(&sb, NULL);
    if (lnv_platform_clipboard_list_formats(p, &sb, NULL) == LNV_OK) {
        while (at < sb.len) {
            if (strcmp(sb.data + at, type) == 0) ++n;
            at += strlen(sb.data + at) + 1u;
        }
    }
    lnv_strbuf_destroy(&sb);
    return n;
}

static bool iso_native_is_(UINT fmt, const char *text)
{
    bool same = false;
    if (!iso_open_clipboard_retry_()) return false;
    {
        HANDLE h = GetClipboardData(fmt);
        const char *mem = h != NULL ? (const char *)GlobalLock(h) : NULL;
        if (mem != NULL) {
            same = GlobalSize(h) >= strlen(text) && memcmp(mem, text, strlen(text)) == 0;
            if (!same) fprintf(stderr, "format %u: '%.*s'\n", (unsigned)fmt, (int)GlobalSize(h), mem);
            GlobalUnlock(h);
        }
    }
    CloseClipboard();
    return same;
}

static int iso_formats_write_(LnvPlatform *p)
{
    static const char html[] = "<b>\xE4\xB8\xAD</b>";
    static const char block[] =
        "Version:0.9\r\nStartHTML:0000000105\r\nEndHTML:0000000187\r\nStartFragment:0000000141\r\nEndFragment:0000000151\r\n"
        "<html>\r\n<body>\r\n<!--StartFragment--><b>\xE4\xB8\xAD</b><!--EndFragment-->\r\n</body>\r\n</html>";
    static const char list[] = "file:///C:/a%20b.txt\r\nfile:///D:/%E4%B8%AD\r\nfile://nas/share/x\r\n";
    static const char mixed[] = "file:///C:/a.txt\r\nhttps://example.org/\r\n";
    const UINT f_html = RegisterClipboardFormatW(L"HTML Format"), f_list = RegisterClipboardFormatW(L"text/uri-list");
    LnvClipboardItem items[3];
    ISO_CHECK(f_html != 0u && f_list != 0u);
    items[0] = iso_item_("text/html", html);
    items[1] = iso_item_("text/uri-list", list);
    items[2] = iso_item_("text/plain", "plain");
    ISO_CHECK(lnv_platform_clipboard_set_data(p, items, 3u) == LNV_OK);
    ISO_CHECK(iso_native_is_(f_html, block));
    ISO_CHECK(iso_native_is_(f_list, list));
    ISO_CHECK(iso_open_clipboard_retry_());
    {
        static const wchar_t *const want[3] = { L"C:\\a b.txt", L"D:\\\x4E2D", L"\\\\nas\\share\\x" };
        HDROP drop = (HDROP)GetClipboardData(CF_HDROP);
        UINT i, n = drop != NULL ? DragQueryFileW(drop, 0xFFFFFFFFu, NULL, 0u) : 0u;
        for (i = 0u; i < n && i < 3u; ++i) {
            wchar_t path[MAX_PATH] = L"";
            if (DragQueryFileW(drop, i, path, MAX_PATH) == 0u || wcscmp(path, want[i]) != 0) n = 0u;
        }
        CloseClipboard();
        ISO_CHECK(n == 3u);
    }
    /* Read again they are what they were, and each type is there once. */
    ISO_CHECK(iso_reads_(p, "text/html", LNV_OK, html) && iso_reads_(p, "text/html;charset=utf-8", LNV_OK, html));
    ISO_CHECK(iso_reads_(p, "text/uri-list", LNV_OK, list) && iso_reads_(p, "text/plain", LNV_OK, "plain"));
    ISO_CHECK(iso_count_(p, "text/html") == 1u && iso_count_(p, "text/uri-list") == 1u && iso_count_(p, "text/plain") == 1u);
    ISO_CHECK(lnv_platform_clipboard_has_format(p, "text/html") && lnv_platform_clipboard_has_format(p, "text/uri-list"));
    ISO_CHECK(lnv_platform_clipboard_has_format(p, "TEXT/HTML;charset=UTF-8") && !lnv_platform_clipboard_has_format(p, "text/rtf"));

    /* Every line ends in the way of Windows, and none that does so already gets another CR. */
    items[0] = iso_item_("text/plain", "\na\r\nb\n\n\rc\r\n");
    ISO_CHECK(lnv_platform_clipboard_set_data(p, items, 1u) == LNV_OK);
    ISO_CHECK(iso_open_clipboard_retry_());
    {
        HANDLE h = GetClipboardData(CF_UNICODETEXT);
        const wchar_t *text = h != NULL ? (const wchar_t *)GlobalLock(h) : NULL;
        const bool same = text != NULL && wcscmp(text, L"\r\na\r\nb\r\n\r\n\rc\r\n") == 0;
        if (text != NULL) GlobalUnlock(h);
        CloseClipboard();
        ISO_CHECK(same);
    }

    /* A list that has more than files in it is no CF_HDROP. */
    items[0] = iso_item_("text/uri-list", mixed);
    ISO_CHECK(lnv_platform_clipboard_set_data(p, items, 1u) == LNV_OK);
    ISO_CHECK(!IsClipboardFormatAvailable(CF_HDROP) && iso_reads_(p, "text/uri-list", LNV_OK, mixed));
    items[0] = iso_item_("text/uri-list", "# nothing\r\n");
    ISO_CHECK(lnv_platform_clipboard_set_data(p, items, 1u) == LNV_OK);
    ISO_CHECK(!IsClipboardFormatAvailable(CF_HDROP) && iso_reads_(p, "text/uri-list", LNV_OK, "# nothing\r\n"));

    /* Nor is one that is too long for it; that is no reason to refuse the rest. */
    {
        const size_t files = 70000u, line = 17u;
        char *many = (char *)malloc(files * line + 1u);
        LnvResult r;
        size_t i;
        ISO_CHECK(many != NULL);
        for (i = 0u; i < files; ++i) (void)snprintf(many + i * line, line + 1u, "file:///C:/%04x\r\n", (unsigned)(i & 0xFFFFu));
        items[0] = iso_item_("text/uri-list", many);
        items[1] = iso_item_("text/plain", "plain");
        r = lnv_platform_clipboard_set_data(p, items, 2u);
        free(many);
        ISO_CHECK(r == LNV_OK);
        ISO_CHECK(!IsClipboardFormatAvailable(CF_HDROP) && iso_reads_(p, "text/plain", LNV_OK, "plain"));
    }

    /* What is there does not depend on whether somebody has the clipboard open. */
    items[0] = iso_item_("image/png", "\x89PNG");
    items[1] = iso_item_("text/html", "x");
    items[2] = iso_item_("text/uri-list", list);
    ISO_CHECK(lnv_platform_clipboard_set_data(p, items, 3u) == LNV_OK);
    {
        HWND other = CreateWindowExW(0u, L"STATIC", L"", 0u, 0, 0, 0, 0, HWND_MESSAGE, NULL, NULL, NULL);
        bool there = false;
        ISO_CHECK(other != NULL && OpenClipboard(other));
        there = lnv_platform_clipboard_has_format(p, "image/png") && lnv_platform_clipboard_has_format(p, "text/html") &&
                lnv_platform_clipboard_has_format(p, "text/uri-list");
        CloseClipboard();
        DestroyWindow(other);
        ISO_CHECK(there);
    }

    /* Nothing is something, and a page stays a page. */
    items[0] = iso_item_("text/html", "");
    ISO_CHECK(lnv_platform_clipboard_set_data(p, items, 1u) == LNV_OK);
    ISO_CHECK(iso_reads_(p, "text/html", LNV_OK, "") && lnv_platform_clipboard_has_format(p, "text/html"));
    items[0] = iso_item_("text/html", "<html><body class='x'>a</body></html>");
    ISO_CHECK(lnv_platform_clipboard_set_data(p, items, 1u) == LNV_OK);
    ISO_CHECK(iso_reads_(p, "text/html", LNV_OK, "<html><body class='x'>a</body></html>"));
    /* Two names for one format: the first one counts. */
    items[0] = iso_item_("text/html", "one");
    items[1] = iso_item_("text/html;charset=utf-8", "two");
    ISO_CHECK(lnv_platform_clipboard_set_data(p, items, 2u) == LNV_OK);
    ISO_CHECK(iso_reads_(p, "text/html", LNV_OK, "one"));
    return 0;
}

static size_t iso_dropfiles_(uint8_t *block, uint32_t first, bool wide, const wchar_t *names, size_t chars)
{
    size_t i, at = 20u;
    memset(block, 0, 20u);
    memcpy(block, &first, 4u);
    block[16] = wide ? 1u : 0u;
    for (i = 0u; i < chars; ++i) {
        block[at++] = (uint8_t)names[i];
        if (wide) block[at++] = (uint8_t)(names[i] >> 8);
    }
    return at;
}

/* Content of `size` bytes and a record of lengths ("LCL1") that says something else about it, as anybody could write them. */
static bool iso_set_with_lie_(UINT fmt, const char *type, size_t size, uint64_t said, uint16_t type_len)
{
    const UINT f_lengths = RegisterClipboardFormatW(L"Lunivect.ClipboardLengths.v1");
    const uint32_t head[2] = { 0x314C434Cu, 1u };
    const uint16_t entry[2] = { type_len, 0u };
    HGLOBAL block[2];
    uint8_t *mem;
    bool ok;
    block[0] = GlobalAlloc(GHND, size);
    block[1] = GlobalAlloc(GHND, 20u + strlen(type));
    if (block[0] == NULL || block[1] == NULL || !iso_open_clipboard_retry_()) return false;
    mem = (uint8_t *)GlobalLock(block[1]);
    memcpy(mem, head, 8u);
    memcpy(mem + 8u, entry, 4u);
    memcpy(mem + 12u, &said, 8u);
    memcpy(mem + 20u, type, strlen(type));
    GlobalUnlock(block[1]);
    ok = EmptyClipboard() && SetClipboardData(fmt, block[0]) != NULL && SetClipboardData(f_lengths, block[1]) != NULL;
    CloseClipboard();
    return ok;
}

static int iso_formats_read_(LnvPlatform *p)
{
    static const char chrome[] =
        "Version:0.9\r\nStartHTML:0000000141\r\nEndHTML:0000000223\r\nStartFragment:0000000177\r\nEndFragment:0000000187\r\n"
        "SourceURL:https://example.org/page\r\n<html>\r\n<body>\r\n<!--StartFragment--><i>x</i>\xC3\xA4<!--EndFragment-->\r\n</body>\r\n</html>";
    static const char too_long[] = "Version:0.9\r\nStartHTML:0000000105\r\nEndHTML:0000099999\r\nStartFragment:0000000105\r\nEndFragment:0000099999\r\n<b>x</b>";
    static const wchar_t names[] = L"C:\\one.txt\0D:\\two\0\\\\nas\\s\\three\0relative\0";       /* and one more NUL from the literal */
    static const wchar_t narrow[] = L"C:\\n.txt\0";
    static const wchar_t bad_text[] = { L'a', 0xD800, L'b', 0 };
    uint8_t block[512];
    size_t n;
    const UINT f_html = RegisterClipboardFormatW(L"HTML Format");

    ISO_CHECK(iso_set_raw_win32_fmt_(f_html, chrome, sizeof(chrome)));
    ISO_CHECK(iso_reads_(p, "text/html", LNV_OK, "<i>x</i>\xC3\xA4"));
    ISO_CHECK(iso_set_raw_win32_fmt_(f_html, too_long, sizeof(too_long)));
    ISO_CHECK(iso_reads_(p, "text/html", LNV_ERR_INVALID_DATA, NULL));
    ISO_CHECK(lnv_platform_clipboard_has_format(p, "text/html"));
    /* Without "HTML Format" a program may have used the type as a name. */
    ISO_CHECK(iso_set_raw_win32_fmt_(RegisterClipboardFormatW(L"text/html"), "<b>\xFF\0x", 6u));
    ISO_CHECK(iso_reads_(p, "text/html", LNV_OK, "<b>\xEF\xBF\xBD"));

    n = iso_dropfiles_(block, 20u, true, names, sizeof(names) / sizeof(names[0]));
    ISO_CHECK(iso_set_raw_win32_fmt_(CF_HDROP, block, n));
    ISO_CHECK(iso_reads_(p, "text/uri-list", LNV_OK, "file:///C:/one.txt\r\nfile:///D:/two\r\nfile://nas/s/three\r\n"));
    ISO_CHECK(iso_count_(p, "text/uri-list") == 1u && lnv_platform_clipboard_has_format(p, "text/uri-list"));
    n = iso_dropfiles_(block, 20u, false, narrow, sizeof(narrow) / sizeof(narrow[0]));
    ISO_CHECK(iso_set_raw_win32_fmt_(CF_HDROP, block, n));
    ISO_CHECK(iso_reads_(p, "text/uri-list", LNV_OK, "file:///C:/n.txt\r\n"));
    n = iso_dropfiles_(block, 20u, true, L"\0", 1u);
    ISO_CHECK(iso_set_raw_win32_fmt_(CF_HDROP, block, n));
    ISO_CHECK(iso_reads_(p, "text/uri-list", LNV_OK, ""));
    n = iso_dropfiles_(block, 0x7FFFFFFFu, true, names, 4u);
    ISO_CHECK(iso_set_raw_win32_fmt_(CF_HDROP, block, n));
    ISO_CHECK(iso_reads_(p, "text/uri-list", LNV_ERR_INVALID_DATA, NULL));

    {
        const UINT f_raw = RegisterClipboardFormatW(L"x/raw");
        uint8_t *data = NULL;
        ISO_CHECK(iso_set_with_lie_(f_raw, "x/raw", 64u, 7u, 5u));
        ISO_CHECK(lnv_platform_clipboard_get_data(p, "x/raw", &data, &n) == LNV_OK && n == 7u);
        lnv_platform_clipboard_free(p, data);
        ISO_CHECK(iso_set_with_lie_(f_raw, "x/raw", 64u, 1u << 20u, 5u));          /* more than there is */
        ISO_CHECK(lnv_platform_clipboard_get_data(p, "x/raw", &data, &n) == LNV_OK && n >= 64u && n < 1024u);
        lnv_platform_clipboard_free(p, data);
        ISO_CHECK(iso_set_with_lie_(f_raw, "x/raw", 64u, 7u, 0xFFFFu));            /* a name that is longer than the record */
        ISO_CHECK(lnv_platform_clipboard_get_data(p, "x/raw", &data, &n) == LNV_OK && n >= 64u && n < 1024u);
        lnv_platform_clipboard_free(p, data);
    }

    /* Whoever has it promises two formats, and then only has the second one. */
    {
        HWND other = CreateWindowExW(0u, L"STATIC", L"", 0u, 0, 0, 0, 0, HWND_MESSAGE, NULL, NULL, NULL);
        HGLOBAL second = GlobalAlloc(GHND, 16u);
        bool there;
        ISO_CHECK(other != NULL && second != NULL && OpenClipboard(other) && EmptyClipboard());
        memcpy(GlobalLock(second), "second", 7u);
        GlobalUnlock(second);
        (void)SetClipboardData(CF_UNICODETEXT, NULL);
        there = SetClipboardData(CF_TEXT, second) != NULL;
        CloseClipboard();
        there = there && iso_reads_(p, "text/plain", LNV_OK, "second");
        DestroyWindow(other);
        ISO_CHECK(there);
    }

    ISO_CHECK(iso_set_raw_win32_fmt_(CF_UNICODETEXT, bad_text, sizeof(bad_text)));
    ISO_CHECK(iso_reads_(p, "text/plain", LNV_OK, "a\xEF\xBF\xBD" "b"));
    ISO_CHECK(iso_set_raw_win32_fmt_(CF_TEXT, "ansi", 5u));
    ISO_CHECK(iso_reads_(p, "text/plain;charset=utf-8", LNV_OK, "ansi"));
    /* The type as a name again: nobody who reads CF_UNICODETEXT finds it, but it is listed, so it can be read. */
    ISO_CHECK(iso_set_raw_win32_fmt_(RegisterClipboardFormatW(L"text/plain"), "by name", 7u));
    ISO_CHECK(iso_count_(p, "text/plain") == 1u && iso_reads_(p, "text/plain", LNV_OK, "by name"));
    ISO_CHECK(iso_set_raw_win32_fmt_(RegisterClipboardFormatW(L"image/png"), "\x89PNG", 4u));
    ISO_CHECK(iso_count_(p, "image/png") == 1u && iso_reads_(p, "image/png", LNV_OK, "\x89PNG"));
    return 0;
}

static int iso_formats_suite_(void)
{
    wchar_t desktop[256];
    HWINSTA ws = NULL;
    HDESK desk = NULL;
    LnvTrackingAllocator tr;
    LnvAllocStats left;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvPlatformDesc pd = lnv_platform_desc_default();
    LnvContext *ctx = NULL;
    LnvPlatform *p = NULL;
    int rc;
    if (!iso_enter_private_winsta_(desktop, &ws, &desk)) return 2;
    ISO_CHECK(iso_assert_not_winsta0_());
    ISO_CHECK(lnv_tracking_allocator_init(&tr, lnv_default_allocator()) == LNV_OK);
    cd.allocator = &tr.iface;
    ISO_CHECK(lnv_context_create(&cd, &ctx) == LNV_OK);
    pd.backend = LNV_PLATFORM_BACKEND_SDL3;
    pd.app_name = "Lunivect isolated formats";
    ISO_CHECK(lnv_platform_create(ctx, &pd, &p) == LNV_OK);
    /* Two platforms: neither reading nor writing may need that the other has been done before. */
    rc = iso_formats_read_(p);
    lnv_platform_destroy(p);
    p = NULL;
    if (rc == 0) {
        ISO_CHECK(lnv_platform_create(ctx, &pd, &p) == LNV_OK);
        rc = iso_formats_write_(p);
        lnv_platform_destroy(p);
    }
    lnv_context_destroy(ctx);
    lnv_tracking_allocator_stats(&tr, &left);
    ISO_CHECK(rc != 0 || left.live_bytes == 0u);
    lnv_tracking_allocator_destroy(&tr);
    return rc;
}

bool iso_run_formats_(const char *mode, int *out_rc)
{
    if (strcmp(mode, "--suite-formats") != 0) return false;
    *out_rc = iso_formats_suite_();
    return true;
}

#endif /* _WIN32 */
