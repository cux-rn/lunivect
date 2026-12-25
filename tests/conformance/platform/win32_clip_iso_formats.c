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
