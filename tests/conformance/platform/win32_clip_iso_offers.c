/*
 * Isolated Windows clipboard tests: content that is made when somebody pastes it, and reading on another thread (RFC-0040 §7).
 * Runs in a window station of its own, see win32_clip_iso_helper.c. "Another program" is this one again, started with --peer...;
 * while it runs the suite takes events, as a program does.
 * SPDX-License-Identifier: MIT
 */
#if !defined(_WIN32)
typedef int lnv_iso_offers_empty_;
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

#include <stdlib.h>
#include <string.h>
#include <wchar.h>

/* ==== The other program ============================================================================================ */

static UINT iso_format_(const char *type)
{
    if (strcmp(type, "text") == 0) return CF_UNICODETEXT;
    if (strcmp(type, "dib") == 0) return CF_DIB;
    if (strcmp(type, "dibv5") == 0) return CF_DIBV5;
    if (strcmp(type, "files") == 0) return CF_HDROP;
    return RegisterClipboardFormatA(type);
}

/* What is on the open clipboard, written in a way that can be compared; "-" for nothing. */
static void iso_describe_(const char *type, char *out, size_t cap)
{
    const UINT id = iso_format_(type);
    HANDLE h = GetClipboardData(id);
    const uint8_t *mem = h != NULL ? (const uint8_t *)GlobalLock(h) : NULL;
    const size_t size = h != NULL ? GlobalSize(h) : 0u;
    size_t i;
    (void)snprintf(out, cap, "-");
    if (mem == NULL) return;
    if (id == CF_UNICODETEXT) {
        for (i = 0u; i + 1u < cap && 2u * i + 1u < size && mem[2u * i] != 0u; ++i) out[i] = (char)mem[2u * i];
        out[i] = '\0';
    } else if (id == CF_DIB || id == CF_DIBV5) {
        /* The mask of the red is behind the first 40 bytes. */
        const BITMAPV5HEADER *v5 = (const BITMAPV5HEADER *)(const void *)mem;
        const unsigned red = v5->bV5Compression == BI_BITFIELDS ? (unsigned)v5->bV5RedMask : 0u;
        const int n = snprintf(out, cap, "head%u,bytes%u,first%u,last%u,red%x", (unsigned)mem[0], (unsigned)size, (unsigned)mem[size - 16u],
                               (unsigned)mem[size - 1u], red);
        if (id == CF_DIBV5 && n > 0 && (size_t)n < cap) {
            (void)snprintf(out + n, cap - (size_t)n, ",space%x,intent%u", (unsigned)v5->bV5CSType, (unsigned)v5->bV5Intent);
        }
    } else if (id == CF_HDROP) {
        const UINT n = DragQueryFileA((HDROP)h, 0xFFFFFFFFu, NULL, 0u);
        char name[MAX_PATH] = "";
        (void)DragQueryFileA((HDROP)h, 0u, name, MAX_PATH);
        (void)snprintf(out, cap, "%u:%s", (unsigned)n, name);
    } else {
        for (i = 0u; i + 1u < cap && i < size && mem[i] != 0u; ++i) out[i] = (char)mem[i];
        out[i] = '\0';
        if (size == 1u && mem[0] == 0u) (void)snprintf(out, cap, "(0)");
    }
    GlobalUnlock(h);
}

static DWORD g_peer_wait_;
static const char *g_peer_text_ = "";
static LRESULT CALLBACK iso_peer_proc_(HWND w, UINT m, WPARAM wp, LPARAM lp)
{
    if (m == WM_RENDERFORMAT) {
        const size_t n = strlen(g_peer_text_) + 1u;
        HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE, 2u * n);
        WCHAR *t = h != NULL ? (WCHAR *)GlobalLock(h) : NULL;
        size_t i;
        Sleep(g_peer_wait_);
        if (t == NULL) return 0;
        for (i = 0u; i < n; ++i) t[i] = (WCHAR)g_peer_text_[i];
        GlobalUnlock(h);
        (void)SetClipboardData((UINT)wp, h);
        return 0;
    }
    return DefWindowProcW(w, m, wp, lp);
}

/* peer-paste <type> <expected> | peer-copy <text> | peer-hold <ms> | peer-hold-paste <ms> <expected> | peer-slow <ms> <text>, until it
 * is stopped; with a negative time it never answers. */
static int iso_peer_(int argc, char **argv)
{
    char got[512];
    if (!iso_assert_not_winsta0_()) return 99;
    if (strcmp(argv[1], "--peer-paste") == 0 && argc == 4) {
        ISO_CHECK(iso_open_clipboard_retry_());
        iso_describe_(argv[2], got, sizeof(got));
        CloseClipboard();
        if (strcmp(got, argv[3]) != 0) fprintf(stderr, "peer: %s is '%s', not '%s'\n", argv[2], got, argv[3]);
        return strcmp(got, argv[3]) == 0 ? 0 : 3;
    }
    if (strcmp(argv[1], "--peer-copy") == 0 && argc == 3) {
        const size_t n = strlen(argv[2]) + 1u;
        HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE, 2u * n);
        WCHAR *t = h != NULL ? (WCHAR *)GlobalLock(h) : NULL;
        size_t i;
        ISO_CHECK(t != NULL);
        for (i = 0u; i < n; ++i) t[i] = (WCHAR)argv[2][i];
        GlobalUnlock(h);
        ISO_CHECK(iso_open_clipboard_retry_());
        ISO_CHECK(EmptyClipboard() && SetClipboardData(CF_UNICODETEXT, h) != NULL);
        CloseClipboard();
        return 0;
    }
    if (strcmp(argv[1], "--peer-hold") == 0 && argc == 3) {
        ISO_CHECK(iso_open_clipboard_retry_());
        Sleep((DWORD)atoi(argv[2]));
        CloseClipboard();
        return 0;
    }
    if (strcmp(argv[1], "--peer-hold-paste") == 0 && argc == 4) {
        ISO_CHECK(iso_open_clipboard_retry_());
        Sleep((DWORD)atoi(argv[2]));
        iso_describe_("text", got, sizeof(got));
        CloseClipboard();
        if (strcmp(got, argv[3]) != 0) fprintf(stderr, "peer: text is '%s', not '%s'\n", got, argv[3]);
        return strcmp(got, argv[3]) == 0 ? 0 : 3;
    }
    if (strcmp(argv[1], "--peer-read-all") == 0 && argc == 3) {     /* like a history of the clipboard */
        UINT id = 0u;
        ISO_CHECK(iso_open_clipboard_retry_());
        while ((id = EnumClipboardFormats(id)) != 0u) {
            ISO_CHECK(GetClipboardData(id) != NULL);
            Sleep((DWORD)atoi(argv[2]));
        }
        CloseClipboard();
        return 0;
    }
    if (strcmp(argv[1], "--peer-slow") == 0 && argc == 4) {
        HWND w = CreateWindowExW(0, L"STATIC", L"", 0, 0, 0, 0, 0, HWND_MESSAGE, NULL, NULL, NULL);
        MSG m;
        ISO_CHECK(w != NULL);
        (void)SetWindowLongPtrW(w, GWLP_WNDPROC, (LONG_PTR)iso_peer_proc_);
        g_peer_text_ = argv[3];
        ISO_CHECK(OpenClipboard(w) && EmptyClipboard());
        (void)SetClipboardData(CF_UNICODETEXT, NULL);
        CloseClipboard();
        if (atoi(argv[2]) < 0) Sleep(60000u);
        g_peer_wait_ = (DWORD)atoi(argv[2]);
        while (GetMessageW(&m, NULL, 0u, 0u) > 0) DispatchMessageW(&m);
        return 0;
    }
    return 2;
}

static HANDLE iso_start_(const wchar_t *desktop, const char *args)
{
    wchar_t exe[MAX_PATH], cmd[2u * MAX_PATH], desk[256];
    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    if (GetModuleFileNameW(NULL, exe, MAX_PATH) == 0u) return NULL;
    swprintf(cmd, 2u * MAX_PATH, L"\"%ls\" --peer-%hs", exe, args);
    swprintf(desk, 256u, L"%ls", desktop);
    memset(&si, 0, sizeof(si));
    si.cb = (DWORD)sizeof(si);
    si.lpDesktop = desk;
    if (!CreateProcessW(exe, cmd, NULL, NULL, TRUE, 0u, NULL, NULL, &si, &pi)) return NULL;
    CloseHandle(pi.hThread);
    return pi.hProcess;
}

static void iso_stop_(HANDLE process)
{
    (void)TerminateProcess(process, 97u);
    (void)WaitForSingleObject(process, 10000u);
    CloseHandle(process);
}

/* ==== The suite ==================================================================================================== */

typedef struct IsoOffer {
    LnvPlatform *p;
    char asked[256];
    uint32_t releases, provides;
    const char *plain, *html, *bytes, *list;
    const uint8_t *bmp;
    size_t bmp_size;
    const char *fail;
    size_t zeros;                        /* "x-..." is so many bytes of nothing */
    void (*during)(struct IsoOffer *o);
    bool in_it;
    bool late;                           /* it has make_files */
    LnvResult made;                      /* and that says so */
} IsoOffer;

static LnvResult iso_provide_(void *user, const char *type, LnvStrBuf *out)
{
    IsoOffer *o = (IsoOffer *)user;
    const char *text = strcmp(type, "text/plain") == 0 ? o->plain : strcmp(type, "text/html") == 0 ? o->html : strcmp(type, "text/uri-list") == 0 ? o->list : o->bytes;
    const size_t at = strlen(o->asked);
    (void)snprintf(o->asked + at, sizeof(o->asked) - at, "%s;", type);
    o->provides++;
    if (o->during != NULL && !o->in_it) {
        o->in_it = true;
        o->during(o);
        o->in_it = false;
    }
    if (o->fail != NULL && strstr(o->fail, type) != NULL) return LNV_ERR_IO;
    if (o->zeros > 0u && type[0] == 'x') {
        char *block = (char *)calloc(1u, o->zeros);
        const LnvResult r = block != NULL ? lnv_strbuf_append(out, lnv_str_make(block, o->zeros)) : LNV_ERR_OUT_OF_MEMORY;
        free(block);
        return r;
    }
    if (strcmp(type, "image/bmp") == 0) return lnv_strbuf_append(out, lnv_str_make((const char *)o->bmp, o->bmp_size));
    return lnv_strbuf_append_cstr(out, text != NULL ? text : "");
}

static LnvResult iso_make_files_(void *user)
{
    IsoOffer *o = (IsoOffer *)user;
    const size_t at = strlen(o->asked);
    (void)snprintf(o->asked + at, sizeof(o->asked) - at, "make;");
    if (o->during != NULL && !o->in_it) {
        o->in_it = true;
        o->during(o);
        o->in_it = false;
    }
    return o->made;
}

static void iso_release_(void *user)
{
    ((IsoOffer *)user)->releases++;
}

static LnvResult iso_offer_(IsoOffer *o, LnvPlatform *p, const char *const *types, uint32_t n)
{
    LnvDataOffer d = lnv_data_offer_default();
    d.types = types;
    d.type_count = n;
    d.provide = iso_provide_;
    d.release = iso_release_;
    d.user = o;
    if (o->late) d.make_files = iso_make_files_;
    o->p = p;
    return lnv_platform_clipboard_set_offer(p, &d);
}

/* Until somebody else has the clipboard open. With a window: two who open it without one do not keep each other out. */
static bool iso_wait_held_(void)
{
    HWND w = CreateWindowExW(0, L"STATIC", L"", 0, 0, 0, 0, 0, HWND_MESSAGE, NULL, NULL, NULL);
    uint32_t i;
    for (i = 0u; i < 1000u && w != NULL && OpenClipboard(w); ++i) {
        CloseClipboard();
        Sleep(5u);
    }
    if (w != NULL) DestroyWindow(w);
    return w != NULL && i < 1000u;
}

/* Takes events until that program has ended; its exit code, or 1000 after 20 s. */
static DWORD iso_events_until_(LnvPlatform *p, HANDLE process)
{
    const DWORD begin = GetTickCount();
    DWORD code = 1000u;
    LnvEvent ev;
    while (WaitForSingleObject(process, 0u) != WAIT_OBJECT_0 && GetTickCount() - begin < 20000u) {
        while (lnv_platform_poll_event(p, &ev)) {}
        (void)lnv_platform_wait_event(p, 2 * LNV_NS_PER_MS, &ev);
    }
    if (WaitForSingleObject(process, 0u) == WAIT_OBJECT_0) (void)GetExitCodeProcess(process, &code);
    else (void)TerminateProcess(process, 98u);
    CloseHandle(process);
    return code;
}

/* The other program does this while we take events. */
static bool iso_peer_does_(LnvPlatform *p, const wchar_t *desktop, const char *args)
{
    HANDLE process = iso_start_(desktop, args);
    const DWORD code = process != NULL ? iso_events_until_(p, process) : 1001u;
    if (code != 0u) fprintf(stderr, "peer-%s: %u\n", args, (unsigned)code);
    return code == 0u;
}

/* Nobody of us is left: only what Windows has. */
static bool iso_left_behind_(const char *type, const char *expected)
{
    char got[512];
    if (!iso_open_clipboard_retry_()) return false;
    iso_describe_(type, got, sizeof(got));
    CloseClipboard();
    if (strcmp(got, expected) != 0) fprintf(stderr, "%s: '%s', not '%s'\n", type, got, expected);
    return strcmp(got, expected) == 0;
}

static bool iso_own_(LnvPlatform *p, const char *type, const char *expected)
{
    uint8_t *data = NULL;
    size_t size = 0u;
    const LnvResult r = lnv_platform_clipboard_get_data(p, type, &data, &size);
    const bool same = r == LNV_OK && size == strlen(expected) && (size == 0u || memcmp(data, expected, size) == 0);
    if (!same) fprintf(stderr, "%s: result %d, %u bytes\n", type, (int)r, (unsigned)size);
    lnv_platform_clipboard_free(p, data);
    return same;
}

static LnvPlatform *iso_platform_(LnvContext *ctx)
{
    LnvPlatformDesc pd = lnv_platform_desc_default();
    LnvPlatform *p = NULL;
    pd.backend = LNV_PLATFORM_BACKEND_SDL3;
    pd.app_name = "Lunivect isolated offers";
    return lnv_platform_create(ctx, &pd, &p) == LNV_OK ? p : NULL;
}

static int iso_offers_basic_(LnvPlatform *p, const wchar_t *desktop)
{
    static const char *const types[4] = { "text/html", "text/plain", "text/uri-list", "x-iso/bytes" };
    static const char *const two_big[2] = { "x-iso/bytes", "x-iso/more" };
    static const char *const text_and_bytes[2] = { "text/plain", "x-iso/bytes" };
    IsoOffer o, second;
    uint8_t *data = NULL;
    size_t size = 0u;
    DWORD seq;
    memset(&o, 0, sizeof(o));
    o.html = "<i>h</i>";
    o.plain = "one\ntwo";
    o.list = "file:///C:/a%20b\r\nfile:///D:/c\r\n";
    o.bytes = "raw";
    ISO_CHECK(iso_offer_(&o, p, types, 4u) == LNV_OK);
    ISO_CHECK(o.provides == 0u && o.releases == 0u);
    ISO_CHECK(lnv_platform_clipboard_has_format(p, "text/html") && lnv_platform_clipboard_has_format(p, "x-iso/bytes"));
    ISO_CHECK(IsClipboardFormatAvailable(CF_HDROP) && IsClipboardFormatAvailable(CF_UNICODETEXT) && o.provides == 0u);

    /* Somebody pastes: that one is made, once, and only that one. */
    seq = GetClipboardSequenceNumber();
    ISO_CHECK(iso_peer_does_(p, desktop, "paste text \"one\r\ntwo\""));
    ISO_CHECK(strcmp(o.asked, "text/plain;") == 0);
    ISO_CHECK(iso_peer_does_(p, desktop, "paste text \"one\r\ntwo\"") && o.provides == 1u);
    /* Not even if a program sends the message of Windows itself, as often as it likes. */
    ISO_CHECK(iso_open_clipboard_retry_());
    (void)SendMessageW(GetClipboardOwner(), WM_RENDERFORMAT, CF_UNICODETEXT, 0);
    CloseClipboard();
    ISO_CHECK(o.provides == 1u && iso_own_(p, "text/plain", "one\r\ntwo") && o.provides == 1u);
    ISO_CHECK(iso_peer_does_(p, desktop, "paste files \"2:C:\\a b\""));
    ISO_CHECK(iso_peer_does_(p, desktop, "paste x-iso/bytes raw"));
    ISO_CHECK(strcmp(o.asked, "text/plain;text/uri-list;x-iso/bytes;") == 0 && o.releases == 0u);
    ISO_CHECK(GetClipboardSequenceNumber() == seq);              /* nobody hears of a new clipboard */
    /* We ourselves, in the middle of a call; the list in its other format is made again. */
    ISO_CHECK(iso_own_(p, "text/uri-list", o.list) && o.provides == 4u);
    ISO_CHECK(iso_own_(p, "text/plain", "one\r\ntwo") && o.provides == 4u);
    /* The last format: nobody can ask any more, so it is let go. */
    ISO_CHECK(o.releases == 0u && iso_own_(p, "text/html", "<i>h</i>") && o.provides == 5u && o.releases == 1u);
    ISO_CHECK(iso_peer_does_(p, desktop, "paste x-iso/bytes raw") && iso_own_(p, "text/html", "<i>h</i>") && o.provides == 5u);

    /* What fails stays on offer, and is asked for again. */
    memset(&o, 0, sizeof(o));
    o.fail = "text/html";
    o.plain = "p";
    ISO_CHECK(iso_offer_(&o, p, types, 2u) == LNV_OK);
    ISO_CHECK(iso_peer_does_(p, desktop, "paste \"HTML Format\" -") && iso_peer_does_(p, desktop, "paste \"HTML Format\" -"));
    ISO_CHECK(strcmp(o.asked, "text/html;text/html;") == 0 && IsClipboardFormatAvailable(RegisterClipboardFormatW(L"HTML Format")));
    ISO_CHECK(iso_peer_does_(p, desktop, "paste text p") && o.releases == 0u);
    o.fail = "text/plain";                                       /* that one is made already */
    ISO_CHECK(iso_peer_does_(p, desktop, "paste text p") && o.provides == 3u);

    /* Another program copies something. */
    ISO_CHECK(iso_peer_does_(p, desktop, "copy other") && o.releases == 1u && o.provides == 3u);
    ISO_CHECK(iso_own_(p, "text/plain", "other") && lnv_platform_clipboard_flush(p) == LNV_OK);

    /* We copy something: in all three ways, and then somebody else does. */
    memset(&o, 0, sizeof(o));
    ISO_CHECK(iso_offer_(&o, p, types, 4u) == LNV_OK && lnv_platform_clipboard_set_text(p, "text") == LNV_OK && o.releases == 1u);
    ISO_CHECK(iso_offer_(&o, p, types, 4u) == LNV_OK && lnv_platform_clipboard_clear(p) == LNV_OK && o.releases == 2u);
    memset(&second, 0, sizeof(second));
    second.plain = "second";
    ISO_CHECK(iso_offer_(&o, p, types, 4u) == LNV_OK && iso_offer_(&second, p, types, 2u) == LNV_OK);
    ISO_CHECK(o.releases == 3u && second.releases == 0u && o.provides == 0u);
    ISO_CHECK(iso_peer_does_(p, desktop, "paste text second"));
    ISO_CHECK(lnv_platform_clipboard_clear(p) == LNV_OK && second.releases == 1u);

    /* Content without content is not the same as none. */
    memset(&o, 0, sizeof(o));
    ISO_CHECK(iso_offer_(&o, p, types, 4u) == LNV_OK);
    ISO_CHECK(iso_own_(p, "x-iso/bytes", "") && iso_own_(p, "text/plain", "") && iso_own_(p, "text/html", ""));
    ISO_CHECK(iso_own_(p, "x-iso/bytes", "") && iso_own_(p, "text/uri-list", "") && iso_own_(p, "text/uri-list", ""));
    ISO_CHECK(iso_peer_does_(p, desktop, "paste x-iso/bytes \"(0)\"") && iso_peer_does_(p, desktop, "paste files -"));

    /* A link among the files: it is no list of files for others, but the list is there. */
    ISO_CHECK(lnv_platform_clipboard_clear(p) == LNV_OK && o.releases == 1u);
    memset(&o, 0, sizeof(o));
    o.list = "file:///C:/a\r\nhttps://example.org/\r\n";
    ISO_CHECK(iso_offer_(&o, p, types + 2, 1u) == LNV_OK);
    ISO_CHECK(iso_peer_does_(p, desktop, "paste files -") && iso_own_(p, "text/uri-list", o.list) && o.releases == 0u);

    /* More than anybody gets. */
    ISO_CHECK(lnv_platform_clipboard_clear(p) == LNV_OK && o.releases == 1u);
    memset(&o, 0, sizeof(o));
    o.zeros = (size_t)LNV_CLIPBOARD_MAX_BYTES + 1u;
    ISO_CHECK(iso_offer_(&o, p, types + 3, 1u) == LNV_OK);
    ISO_CHECK(iso_peer_does_(p, desktop, "paste x-iso/bytes -") && o.provides == 1u && o.releases == 0u);
    ISO_CHECK(lnv_platform_clipboard_flush(p) == LNV_OK && o.provides == 2u && o.releases == 0u);
    /* Each of them is allowed, but not both together. */
    ISO_CHECK(lnv_platform_clipboard_clear(p) == LNV_OK && o.releases == 1u);
    memset(&o, 0, sizeof(o));
    o.zeros = 40u * 1024u * 1024u;
    ISO_CHECK(iso_offer_(&o, p, two_big, 2u) == LNV_OK && lnv_platform_clipboard_flush(p) == LNV_OK);
    ISO_CHECK(o.provides == 2u && o.releases == 0u);           /* the second one has not been made */
    /* One byte that is 0 is not the same as nothing, also when there is nothing beside it. */
    ISO_CHECK(lnv_platform_clipboard_clear(p) == LNV_OK && o.releases == 1u);
    memset(&o, 0, sizeof(o));
    o.zeros = 1u;
    ISO_CHECK(iso_offer_(&o, p, text_and_bytes, 2u) == LNV_OK && lnv_platform_clipboard_flush(p) == LNV_OK && o.releases == 1u);
    ISO_CHECK(iso_own_(p, "text/plain", ""));
    ISO_CHECK(lnv_platform_clipboard_get_data(p, "x-iso/bytes", &data, &size) == LNV_OK && size == 1u && data != NULL && data[0] == 0u);
    lnv_platform_clipboard_free(p, data);
    memset(&o, 0, sizeof(o));
    ISO_CHECK(iso_offer_(&o, p, types + 3, 1u) == LNV_OK);

    /* It does not get onto the clipboard: it stays with the application, and nothing half is left. */
    memset(&second, 0, sizeof(second));
    lnv_win32_clip_set_fail_at_for_test_(p, 2u);
    ISO_CHECK(iso_offer_(&second, p, types, 2u) == LNV_ERR_IO);
    lnv_win32_clip_set_fail_at_for_test_(p, 0u);
    ISO_CHECK(second.releases == 0u && second.provides == 0u && o.releases == 1u && CountClipboardFormats() == 0);
    return 0;
}

static void iso_bmp_(uint8_t *bmp, uint32_t head, uint32_t compression, size_t size)
{
    const uint32_t v[9] = { (uint32_t)size, 0u, (uint32_t)size - 16u, head, 2u, 2u, 1u | (32u << 16), compression, 16u };
    static const uint8_t masks[16] = { 0, 0, 255, 0, 0, 255, 0, 0, 255, 0, 0, 0, 0, 0, 0, 255 };
    memset(bmp, 0, size);
    bmp[0] = 'B';
    bmp[1] = 'M';
    memcpy(bmp + 2u, v, sizeof(v));
    if (compression == 3u) memcpy(bmp + 54u, masks, head == 40u ? 12u : 16u);
    memset(bmp + size - 16u, 7, 16u);
}

static int iso_offers_bitmaps_(LnvPlatform *p, const wchar_t *desktop)
{
    static const char *const types[1] = { "image/bmp" };
    static const uint32_t kinds[4][2] = { { 40u, 0u }, { 40u, 3u }, { 108u, 3u }, { 124u, 3u } };
    uint32_t i;
    for (i = 0u; i < 4u; ++i) {
        const uint32_t head = kinds[i][0], masks = head == 40u && kinds[i][1] == 3u ? 12u : 0u;
        uint8_t bmp[14u + 124u + 16u + 16u];
        const size_t size = 14u + head + masks + 16u;
        /* Not the same as before in the last one: a block that is not written can still have that in it. */
        const unsigned red = kinds[i][1] != 3u ? 0u : i == 3u ? 0xFFu : 0xFF0000u;
        char want[96];
        IsoOffer o;
        LnvClipboardImage image;
        iso_bmp_(bmp, head, kinds[i][1], size);
        bmp[size - 16u] = 6u;
        if (head >= 108u) bmp[14u + 56u] = 5u;                  /* the color space that it says it has */
        if (red == 0xFFu) {
            bmp[14u + 40u] = bmp[14u + 50u] = 0xFFu;
            bmp[14u + 42u] = bmp[14u + 48u] = 0u;
        }
        memset(&o, 0, sizeof(o));
        o.bmp = bmp;
        o.bmp_size = size;
        ISO_CHECK(iso_offer_(&o, p, types, 1u) == LNV_OK);
        /* CF_DIB as it is, or with a small head; CF_DIBV5 with a large one. */
        (void)snprintf(want, sizeof(want), "paste dib head%u,bytes%u,first6,last7,red%x", (unsigned)(head == 124u ? 40u : head),
                       (unsigned)(head == 124u ? 40u + 12u + 16u : head + masks + 16u), red);
        ISO_CHECK(iso_peer_does_(p, desktop, want));
        (void)snprintf(want, sizeof(want), "paste dibv5 head124,bytes140,first6,last7,red%x,space%x,intent%u", red,
                       head >= 108u ? 5u : (unsigned)LCS_sRGB, head == 124u ? 0u : (unsigned)LCS_GM_IMAGES);
        ISO_CHECK(iso_peer_does_(p, desktop, want));
        ISO_CHECK(o.releases == 1u && o.provides == 2u);
        ISO_CHECK(lnv_platform_clipboard_get_image_rgba8(p, &image) == LNV_OK);
        ISO_CHECK(image.width == 2u && image.height == 2u && image.rgba8[4] == 7u && image.rgba8[5] == 7u && image.rgba8[6] == 7u);
        lnv_platform_clipboard_free(p, image.rgba8);
    }
    return 0;
}

/* ---- In the middle of it ------------------------------------------------------------------------------------------ */

static LnvPlatformWindow *g_iso_window_;
static int g_iso_bad_;
#define ISO_NOTE(cond)                                                                                   \
    do {                                                                                                 \
        if (!(cond)) {                                                                                   \
            fprintf(stderr, "win32_clip_iso_helper FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);        \
            g_iso_bad_ = 1;                                                                              \
        }                                                                                                \
    } while (0)

/* `provide` must not touch the clipboard, nor the platform; and a window lives until it is over. */
static void iso_misbehave_(IsoOffer *o)
{
    LnvPlatform *p = o->p;
    LnvStrBuf sb;
    LnvEvent ev;
    LnvDragDesc drag = lnv_drag_desc_default();
    uint64_t id = 0u;
    lnv_strbuf_init(&sb, NULL);
    drag.text_utf8 = "x";
    ISO_NOTE(lnv_platform_clipboard_set_text(p, "x") == LNV_ERR_PRECONDITION);
    ISO_NOTE(lnv_platform_clipboard_get_text(p, &sb) == LNV_ERR_PRECONDITION);
    ISO_NOTE(lnv_platform_clipboard_clear(p) == LNV_ERR_PRECONDITION);
    ISO_NOTE(lnv_platform_clipboard_flush(p) == LNV_ERR_PRECONDITION);
    ISO_NOTE(!lnv_platform_clipboard_has_format(p, "text/plain"));
    ISO_NOTE(lnv_platform_clipboard_list_formats(p, &sb, NULL) == LNV_ERR_PRECONDITION);
    ISO_NOTE(!lnv_platform_poll_event(p, &ev) && !lnv_platform_wait_event(p, 0, &ev));
    if (g_iso_window_ != NULL) {
        ISO_NOTE(lnv_platform_start_drag(p, g_iso_window_, &drag, &id) == LNV_ERR_PRECONDITION);
        lnv_platform_window_destroy(g_iso_window_);
        ISO_NOTE(p->windows == g_iso_window_);
    }
    lnv_platform_destroy(p);
    lnv_strbuf_destroy(&sb);
}

/* Somebody else empties the clipboard while the content is being made. */
static void iso_take_away_(IsoOffer *o)
{
    LNV_UNUSED(o);
    if (iso_open_clipboard_retry_()) {
        (void)EmptyClipboard();
        CloseClipboard();
    }
}

/* A program that answers messages while it makes content: whoever asks then gets nothing. */
static void iso_asks_itself_(IsoOffer *o)
{
    char got[64];
    LNV_UNUSED(o);
    iso_describe_("text", got, sizeof(got));
    ISO_NOTE(strcmp(got, "-") == 0);
}

/* Files that are only made when somebody pastes them. */
static int iso_offers_files_(LnvPlatform *p, const wchar_t *desktop)
{
    static const char *const types[2] = { "text/uri-list", "text/plain" };
    IsoOffer o;
    LnvEvent ev;
    int i;
    ISO_CHECK(lnv_platform_clipboard_clear(p) == LNV_OK);
    memset(&o, 0, sizeof(o));
    o.late = true;
    o.list = "file:///C:/a%20b\r\n";
    o.plain = "p";
    ISO_CHECK(iso_offer_(&o, p, types, 2u) == LNV_OK);
    ISO_CHECK(iso_peer_does_(p, desktop, "paste text p") && strcmp(o.asked, "text/plain;") == 0);
    ISO_CHECK(iso_peer_does_(p, desktop, "paste files \"1:C:\\a b\""));
    ISO_CHECK(strcmp(o.asked, "text/plain;text/uri-list;make;") == 0 && o.releases == 0u);
    /* In the other format as well, but they are there already. */
    ISO_CHECK(iso_own_(p, "text/uri-list", o.list) && strcmp(o.asked, "text/plain;text/uri-list;make;text/uri-list;") == 0 && o.releases == 1u);

    /* They cannot be made. */
    memset(&o, 0, sizeof(o));
    o.late = true;
    o.made = LNV_ERR_IO;
    o.list = "file:///C:/a%20b\r\n";
    o.plain = "p";
    ISO_CHECK(iso_offer_(&o, p, types, 2u) == LNV_OK);
    ISO_CHECK(iso_peer_does_(p, desktop, "paste files -") && iso_peer_does_(p, desktop, "paste files -"));
    ISO_CHECK(strcmp(o.asked, "text/uri-list;make;text/uri-list;") == 0 && o.releases == 0u);
    ISO_CHECK(lnv_platform_clipboard_flush(p) == LNV_OK && iso_peer_does_(p, desktop, "paste files -") && iso_peer_does_(p, desktop, "paste text p"));
    ISO_CHECK(lnv_platform_clipboard_clear(p) == LNV_OK && o.releases == 1u);

    /* Before the program ends they have to be there; without names there are none. */
    for (i = 0; i < 2; ++i) {
        memset(&o, 0, sizeof(o));
        o.late = true;
        o.list = i == 0 ? "file:///C:/a%20b\r\n" : "";
        ISO_CHECK(iso_offer_(&o, p, types, 1u) == LNV_OK && lnv_platform_clipboard_flush(p) == LNV_OK && o.releases == (i == 0 ? 1u : 0u));
        ISO_CHECK(strcmp(o.asked, i == 0 ? "text/uri-list;make;" : "text/uri-list;") == 0);
        ISO_CHECK(iso_peer_does_(p, desktop, i == 0 ? "paste files \"1:C:\\a b\"" : "paste files -"));
        ISO_CHECK(lnv_platform_clipboard_clear(p) == LNV_OK && o.releases == 1u);
    }

    /* What it must not do in the middle of it; and somebody else empties the clipboard. */
    memset(&o, 0, sizeof(o));
    o.late = true;
    o.list = "file:///C:/a%20b\r\n";
    o.during = iso_misbehave_;
    ISO_CHECK(iso_offer_(&o, p, types, 1u) == LNV_OK && iso_peer_does_(p, desktop, "paste files \"1:C:\\a b\"") && g_iso_bad_ == 0);
    ISO_CHECK(strcmp(o.asked, "text/uri-list;make;") == 0);
    ISO_CHECK(lnv_platform_clipboard_clear(p) == LNV_OK && o.releases == 1u);
    memset(&o, 0, sizeof(o));
    o.late = true;
    o.list = "file:///C:/a%20b\r\n";
    o.during = iso_take_away_;
    ISO_CHECK(iso_offer_(&o, p, types, 1u) == LNV_OK && lnv_platform_clipboard_flush(p) == LNV_OK);
    ISO_CHECK(strcmp(o.asked, "text/uri-list;") == 0 && o.releases == 1u && CountClipboardFormats() == 0);   /* nobody wants them any more */
    while (lnv_platform_poll_event(p, &ev)) {}
    return 0;
}

static const wchar_t *g_iso_steal_desktop_;

/* Another process takes the clipboard without pumping our thread's messages, leaving WM_DESTROYCLIPBOARD queued. */
static bool iso_peer_steals_no_pump_(const wchar_t *desktop)
{
    HANDLE peer = iso_start_(desktop, "copy stolen");
    DWORD code = 1u;
    if (peer == NULL) return false;
    if (WaitForSingleObject(peer, 10000u) == WAIT_OBJECT_0) (void)GetExitCodeProcess(peer, &code);
    else (void)TerminateProcess(peer, 98u);
    CloseHandle(peer);
    return code == 0u;
}

static void iso_peer_steals_during_(IsoOffer *o)
{
    LNV_UNUSED(o);
    ISO_NOTE(iso_peer_steals_no_pump_(g_iso_steal_desktop_));
}

static int iso_offers_in_the_middle_(LnvPlatform *p, const wchar_t *desktop)
{
    static const char *const types[2] = { "text/plain", "x-iso/bytes" };
    static const char *const file_types[2] = { "text/uri-list", "text/plain" };
    LnvPlatformWindowDesc wd = lnv_platform_window_desc_default();
    LnvEvent ev;
    IsoOffer o;
    memset(&o, 0, sizeof(o));
    o.plain = "calm";
    o.during = iso_misbehave_;
    wd.flags |= LNV_PLATFORM_WINDOW_HIDDEN;
    ISO_CHECK(lnv_platform_window_create(p, &wd, &g_iso_window_) == LNV_OK);
    ISO_CHECK(iso_offer_(&o, p, types, 2u) == LNV_OK);
    ISO_CHECK(iso_peer_does_(p, desktop, "paste text calm"));
    ISO_CHECK(o.provides == 1u && g_iso_bad_ == 0);
    while (lnv_platform_poll_event(p, &ev)) {}
    ISO_CHECK(p->windows == NULL);
    g_iso_window_ = NULL;

    /* The clipboard is gone when the content is there: let go of it after that, not in the middle. */
    ISO_CHECK(lnv_platform_clipboard_clear(p) == LNV_OK && o.releases == 1u);
    memset(&o, 0, sizeof(o));
    o.during = iso_take_away_;
    ISO_CHECK(iso_offer_(&o, p, types, 2u) == LNV_OK);
    ISO_CHECK(lnv_platform_clipboard_flush(p) == LNV_OK);
    ISO_CHECK(o.provides == 1u && o.releases == 1u && CountClipboardFormats() == 0);
    ISO_CHECK(iso_offer_(&o, p, types, 2u) == LNV_OK && lnv_platform_clipboard_clear(p) == LNV_OK && o.releases == 2u);

    /* KI-1229: another process stole the clipboard before flush (WM_DESTROYCLIPBOARD not yet pumped):
     * flush must not call provide/make_files and must release the offer immediately. */
    memset(&o, 0, sizeof(o));
    o.late = true;
    o.list = "file:///C:/a%20b\r\n";
    o.plain = "p";
    ISO_CHECK(iso_offer_(&o, p, file_types, 2u) == LNV_OK);
    ISO_CHECK(iso_peer_steals_no_pump_(desktop));
    ISO_CHECK(lnv_platform_clipboard_flush(p) == LNV_OK);
    ISO_CHECK(o.provides == 0u && o.asked[0] == '\0' && o.releases == 1u);
    while (lnv_platform_poll_event(p, &ev)) {}
    ISO_CHECK(o.releases == 1u);

    /* KI-1229: another process steals the clipboard during provide inside flush:
     * skip make_files and later formats, and release immediately. */
    g_iso_steal_desktop_ = desktop;
    memset(&o, 0, sizeof(o));
    o.late = true;
    o.list = "file:///C:/a%20b\r\n";
    o.plain = "p";
    o.during = iso_peer_steals_during_;
    ISO_CHECK(iso_offer_(&o, p, file_types, 2u) == LNV_OK);
    ISO_CHECK(lnv_platform_clipboard_flush(p) == LNV_OK);
    ISO_CHECK(g_iso_bad_ == 0 && strcmp(o.asked, "text/uri-list;") == 0 && o.provides == 1u && o.releases == 1u);
    while (lnv_platform_poll_event(p, &ev)) {}
    ISO_CHECK(o.releases == 1u);
    g_iso_steal_desktop_ = NULL;

    memset(&o, 0, sizeof(o));
    o.bytes = "b";
    o.plain = "late";
    o.during = iso_asks_itself_;
    ISO_CHECK(iso_offer_(&o, p, types, 2u) == LNV_OK);
    ISO_CHECK(iso_own_(p, "x-iso/bytes", "b") && g_iso_bad_ == 0 && strcmp(o.asked, "x-iso/bytes;") == 0);
    ISO_CHECK(iso_peer_does_(p, desktop, "paste text late") && o.releases == 1u);
    return 0;
}

/* ---- The end ------------------------------------------------------------------------------------------------------- */

/* We copy again while a program reads one type after the other. That it still has the clipboard open is no reason to give up. */
static int iso_offers_read_meanwhile_(LnvPlatform *p, const wchar_t *desktop)
{
    char names[24][16];
    const char *types[24];
    LnvResult r = LNV_ERR_BUSY;
    uint32_t i, k;
    for (i = 0u; i < 24u; ++i) {
        (void)snprintf(names[i], sizeof(names[i]), "x-iso/n%u", (unsigned)i);
        types[i] = names[i];
    }
    /* More than once, because a machine that is busy can stop that program for longer than we wait. */
    for (k = 0u; k < 5u && r == LNV_ERR_BUSY; ++k) {
        IsoOffer o;
        HANDLE peer;
        LnvEvent ev;
        const DWORD begin = GetTickCount();
        memset(&o, 0, sizeof(o));
        o.bytes = "n";
        ISO_CHECK(iso_offer_(&o, p, types, 24u) == LNV_OK);
        peer = iso_start_(desktop, "read-all 10");
        ISO_CHECK(peer != NULL);
        while (o.provides == 0u && GetTickCount() - begin < 20000u) (void)lnv_platform_wait_event(p, 2 * LNV_NS_PER_MS, &ev);
        ISO_CHECK(o.provides > 0u && o.provides < 24u);
        r = lnv_platform_clipboard_set_text(p, "again");
        ISO_CHECK(r == LNV_OK || r == LNV_ERR_BUSY);
        ISO_CHECK(iso_events_until_(p, peer) == 0u && o.provides == 24u && o.releases == 1u);
    }
    ISO_CHECK(r == LNV_OK && iso_own_(p, "text/plain", "again"));

    /* But whoever takes his time does not stop us for as long as he likes. */
    {
        IsoOffer o;
        HANDLE peer;
        LnvEvent ev;
        DWORD begin = GetTickCount();
        memset(&o, 0, sizeof(o));
        o.bytes = "n";
        ISO_CHECK(iso_offer_(&o, p, types, 24u) == LNV_OK);
        peer = iso_start_(desktop, "read-all 100");
        ISO_CHECK(peer != NULL);
        while (o.provides == 0u && GetTickCount() - begin < 20000u) (void)lnv_platform_wait_event(p, 2 * LNV_NS_PER_MS, &ev);
        ISO_CHECK(o.provides > 0u && o.provides < 24u);
        begin = GetTickCount();
        r = lnv_platform_clipboard_set_text(p, "again");
        begin = GetTickCount() - begin;
        iso_stop_(peer);                                        /* it would need 2.4 s, and we 1 s and 12 tries */
        if (r != LNV_ERR_BUSY || begin >= 1900u) fprintf(stderr, "copying while somebody reads slowly: %d after %u ms\n", (int)r, (unsigned)begin);
        ISO_CHECK(r == LNV_ERR_BUSY && begin < 1900u && o.releases == 0u);
        ISO_CHECK(lnv_platform_clipboard_clear(p) == LNV_OK && o.releases == 1u);
    }
    return 0;
}

static int iso_offers_end_(LnvContext *ctx, const wchar_t *desktop)
{
    static const char *const types[4] = { "text/html", "text/plain", "x-iso/bytes", "x-iso/none" };
    LnvPlatform *p;
    IsoOffer o, second;
    HANDLE peer;
    DWORD t;

    /* Made on request: everything but what fails, and with that it is over. */
    p = iso_platform_(ctx);
    ISO_CHECK(p != NULL);
    memset(&o, 0, sizeof(o));
    o.plain = "kept";
    o.html = "h";
    o.bytes = "bytes";
    ISO_CHECK(iso_offer_(&o, p, types, 3u) == LNV_OK && iso_peer_does_(p, desktop, "paste text kept"));
    ISO_CHECK(lnv_platform_clipboard_flush(p) == LNV_OK);
    ISO_CHECK(strcmp(o.asked, "text/plain;text/html;x-iso/bytes;") == 0 && o.releases == 1u);
    ISO_CHECK(lnv_platform_clipboard_flush(p) == LNV_OK && o.provides == 3u);
    lnv_platform_destroy(p);
    ISO_CHECK(o.provides == 3u && iso_left_behind_("text", "kept") && iso_left_behind_("x-iso/bytes", "bytes"));

    /* The platform goes: the same by itself. Content without content survives, too. */
    p = iso_platform_(ctx);
    ISO_CHECK(p != NULL);
    memset(&o, 0, sizeof(o));
    o.plain = "again";
    o.fail = "text/html";
    ISO_CHECK(iso_offer_(&o, p, types, 4u) == LNV_OK);
    lnv_platform_destroy(p);
    ISO_CHECK(o.releases == 1u && o.provides == 4u);
    ISO_CHECK(iso_left_behind_("text", "again") && iso_left_behind_("HTML Format", "-") && iso_left_behind_("x-iso/none", "(0)"));
    p = iso_platform_(ctx);
    ISO_CHECK(p != NULL && iso_own_(p, "x-iso/none", "") && !lnv_platform_clipboard_has_format(p, "text/html"));

    /* Somebody has the clipboard open and waits for us at that moment. */
    memset(&o, 0, sizeof(o));
    o.plain = "waited for";
    ISO_CHECK(iso_offer_(&o, p, types, 3u) == LNV_OK);
    peer = iso_start_(desktop, "hold-paste 250 \"waited for\"");
    ISO_CHECK(peer != NULL);
    ISO_CHECK(iso_wait_held_());
    t = GetTickCount();
    lnv_platform_destroy(p);
    t = GetTickCount() - t;
    ISO_CHECK(WaitForSingleObject(peer, 10000u) == WAIT_OBJECT_0);
    {
        DWORD code = 1u;
        ISO_CHECK(GetExitCodeProcess(peer, &code) && code == 0u);
    }
    CloseHandle(peer);
    printf("destroying while somebody waits for content: %u ms\n", (unsigned)t);
    ISO_CHECK(t < 5000u && o.releases == 1u && iso_left_behind_("text", "waited for") && iso_left_behind_("x-iso/bytes", "(0)"));

    /* Somebody has it open for longer than we want to wait: it is lost, but nothing hangs. */
    p = iso_platform_(ctx);
    ISO_CHECK(p != NULL);
    memset(&o, 0, sizeof(o));
    o.plain = "lost";
    ISO_CHECK(iso_offer_(&o, p, types, 2u) == LNV_OK);
    peer = iso_start_(desktop, "hold 8000");
    ISO_CHECK(peer != NULL);
    ISO_CHECK(iso_wait_held_());
    ISO_CHECK(lnv_platform_clipboard_flush(p) == LNV_ERR_BUSY && o.releases == 0u);
    memset(&second, 0, sizeof(second));
    ISO_CHECK(iso_offer_(&second, p, types, 1u) == LNV_ERR_BUSY && second.releases == 0u && o.releases == 0u);
    t = GetTickCount();
    lnv_platform_destroy(p);
    t = GetTickCount() - t;
    iso_stop_(peer);
    printf("destroying while somebody holds the clipboard: %u ms\n", (unsigned)t);
    ISO_CHECK(t < 6000u && o.releases == 1u);
    return 0;
}

/* ==== Reading ====================================================================================================== */

typedef struct IsoRead {
    char log[512];
    uint32_t runs;
    size_t size;
} IsoRead;

static void iso_read_fn_(void *user, LnvResult result, const char *type, const uint8_t *data, size_t size)
{
    IsoRead *rd = (IsoRead *)user;
    const size_t at = strlen(rd->log);
    (void)snprintf(rd->log + at, sizeof(rd->log) - at, "%s:%d:%.*s;", type, (int)result, (int)(size < 60u ? size : 60u),
                   data != NULL ? (const char *)data : "");
    rd->runs++;
    rd->size = size;
}

typedef struct IsoPolls {
    uint32_t count;
    int64_t worst_ns;                    /* the longest call */
} IsoPolls;

/* Takes events as a program does that draws all the time, until `runs` reads have ended. */
static bool iso_poll_until_(LnvPlatform *p, const IsoRead *rd, uint32_t runs, uint32_t ms, IsoPolls *polls)
{
    const DWORD begin = GetTickCount();
    LnvEvent ev;
    while (rd->runs < runs && GetTickCount() - begin < ms) {
        const int64_t t = lnv_time_now_ns();
        int64_t took;
        while (lnv_platform_poll_event(p, &ev)) {}
        took = lnv_time_now_ns() - t;
        if (polls != NULL) {
            polls->count++;
            if (took > polls->worst_ns) polls->worst_ns = took;
        }
        Sleep(1u);
    }
    return rd->runs >= runs;
}

static bool iso_wait_for_copy_(DWORD seq)
{
    uint32_t i;
    for (i = 0u; i < 1000u && GetClipboardSequenceNumber() == seq; ++i) Sleep(5u);
    while (!OpenClipboard(NULL)) Sleep(5u);                     /* it may be in the middle of it */
    CloseClipboard();
    return i < 1000u;
}

static int iso_reads_basic_(LnvPlatform *p, const wchar_t *desktop)
{
    static const char *const types[3] = { "text/plain", "x-iso/a", "x-iso/b" };
    const LnvClipboardItem items[3] = {
        { "x-iso/a", (const uint8_t *)"A", 1u }, { "text/html", (const uint8_t *)"<b>", 3u }, { "x-iso/none", NULL, 0u }
    };
    IsoRead rd;
    IsoOffer o;
    IsoPolls polls;
    LnvEvent ev;
    uint64_t id = 0u;
    memset(&rd, 0, sizeof(rd));
    ISO_CHECK(lnv_platform_clipboard_set_data(p, items, 3u) == LNV_OK);
    ISO_CHECK(lnv_platform_clipboard_read_async(p, "text/html", iso_read_fn_, &rd, &id) == LNV_OK && id != 0u);
    ISO_CHECK(lnv_platform_clipboard_read_async(p, "x-iso/*", iso_read_fn_, &rd, NULL) == LNV_OK);
    ISO_CHECK(lnv_platform_clipboard_read_async(p, "x-iso/none", iso_read_fn_, &rd, NULL) == LNV_OK);
    ISO_CHECK(lnv_platform_clipboard_read_async(p, "text/plain", iso_read_fn_, &rd, NULL) == LNV_OK);
    ISO_CHECK(rd.runs == 0u && iso_poll_until_(p, &rd, 4u, 10000u, NULL));
    if (strcmp(rd.log, "text/html:0:<b>;x-iso/a:0:A;x-iso/none:0:;text/plain:-3:;") != 0) fprintf(stderr, "log %s\n", rd.log);
    ISO_CHECK(strcmp(rd.log, "text/html:0:<b>;x-iso/a:0:A;x-iso/none:0:;text/plain:-3:;") == 0);
    ISO_CHECK(lnv_platform_clipboard_cancel_read(p, id) == LNV_ERR_NOT_FOUND);

    /* A wait without an end ends for it. */
    memset(&rd, 0, sizeof(rd));
    ISO_CHECK(lnv_platform_clipboard_read_async(p, "x-iso/a", iso_read_fn_, &rd, NULL) == LNV_OK);
    while (rd.runs == 0u) (void)lnv_platform_wait_event(p, -1, &ev);

    /* Our own offer: the thread asks this window, which answers when it takes events. */
    memset(&o, 0, sizeof(o));
    o.plain = "own";
    o.bytes = "x";
    memset(&rd, 0, sizeof(rd));
    ISO_CHECK(iso_offer_(&o, p, types, 3u) == LNV_OK);
    ISO_CHECK(lnv_platform_clipboard_read_async(p, "text/*", iso_read_fn_, &rd, NULL) == LNV_OK);
    ISO_CHECK(iso_poll_until_(p, &rd, 1u, 10000u, NULL) && strcmp(rd.log, "text/plain:0:own;") == 0 && o.provides == 1u);
    /* It has the clipboard open and waits for us while we want to have it. */
    ISO_CHECK(lnv_platform_clipboard_read_async(p, "x-iso/a", iso_read_fn_, &rd, NULL) == LNV_OK);
    Sleep(50u);
    ISO_CHECK(iso_own_(p, "x-iso/b", "x") && lnv_platform_clipboard_flush(p) == LNV_OK);
    ISO_CHECK(iso_poll_until_(p, &rd, 2u, 10000u, NULL) && o.releases == 1u);

    /* Somebody who has it open does not let go. */
    memset(&rd, 0, sizeof(rd));
    memset(&polls, 0, sizeof(polls));
    {
        HANDLE peer = iso_start_(desktop, "hold 8000");
        ISO_CHECK(peer != NULL);
        ISO_CHECK(iso_wait_held_());
        ISO_CHECK(lnv_platform_clipboard_read_async(p, "x-iso/a", iso_read_fn_, &rd, NULL) == LNV_OK);
        ISO_CHECK(iso_poll_until_(p, &rd, 1u, 10000u, &polls) && strcmp(rd.log, "x-iso/a:-13:;") == 0);
        iso_stop_(peer);
    }
    return 0;
}

static int iso_reads_slow_(LnvPlatform *p, const wchar_t *desktop)
{
    static const LnvClipboardItem text_and_picture[2] = { { "text/plain", (const uint8_t *)"t", 1u }, { "image/png", (const uint8_t *)"P", 1u } };
    DWORD seq = GetClipboardSequenceNumber(), t;
    IsoRead rd, rest, middle;
    IsoPolls polls;
    LnvEvent ev;
    uint64_t first = 0u, middle_id = 0u;
    uint32_t i;
    int64_t took;
    HANDLE peer = iso_start_(desktop, "slow 700 molasses");
    ISO_CHECK(peer != NULL && iso_wait_for_copy_(seq));
    memset(&rd, 0, sizeof(rd));
    memset(&polls, 0, sizeof(polls));
    took = lnv_time_now_ns();
    ISO_CHECK(lnv_platform_clipboard_read_async(p, "text/plain", iso_read_fn_, &rd, NULL) == LNV_OK);
    took = lnv_time_now_ns() - took;
    t = GetTickCount();
    ISO_CHECK(iso_poll_until_(p, &rd, 1u, 20000u, &polls));
    t = GetTickCount() - t;
    printf("a program that needs 700 ms: the content came after %u ms; the call took %.2f ms, the longest of %u polls %.2f ms\n", (unsigned)t,
           (double)took / 1e6, (unsigned)polls.count, (double)polls.worst_ns / 1e6);
    ISO_CHECK(strcmp(rd.log, "text/plain:0:molasses;") == 0 && t >= 500u);
    /* RFC-0040 §15 wants 16 ms; the machine that runs the tests can be busy, so only a real wait fails here. */
    ISO_CHECK(took < 200 * LNV_NS_PER_MS && polls.worst_ns < 200 * LNV_NS_PER_MS && polls.count > 5u);
    iso_stop_(peer);

    /* Somebody has the clipboard open for a moment: that is waited for. */
    ISO_CHECK(lnv_platform_clipboard_set_data(p, text_and_picture, 2u) == LNV_OK);
    peer = iso_start_(desktop, "hold 300");
    ISO_CHECK(peer != NULL && iso_wait_held_());
    memset(&rd, 0, sizeof(rd));
    ISO_CHECK(lnv_platform_clipboard_read_async(p, "image/*", iso_read_fn_, &rd, NULL) == LNV_OK);   /* not the text, which is first */
    ISO_CHECK(iso_poll_until_(p, &rd, 1u, 5000u, NULL) && strcmp(rd.log, "image/png:0:P;") == 0);
    iso_stop_(peer);

    /* Cancelled while it waits: told at once. Those behind it still get theirs. */
    seq = GetClipboardSequenceNumber();
    peer = iso_start_(desktop, "slow 700 syrup");
    ISO_CHECK(peer != NULL && iso_wait_for_copy_(seq));
    memset(&rd, 0, sizeof(rd));
    memset(&rest, 0, sizeof(rest));
    ISO_CHECK(lnv_platform_clipboard_read_async(p, "text/plain", iso_read_fn_, &rd, &first) == LNV_OK);
    for (i = 0u; i < 7u; ++i) {
        ISO_CHECK(lnv_platform_clipboard_read_async(p, i == 3u ? "x/none" : "text/plain", iso_read_fn_, &rest, i == 1u ? &middle_id : NULL) == LNV_OK);
    }
    ISO_CHECK(lnv_platform_clipboard_read_async(p, "text/plain", iso_read_fn_, &rest, NULL) == LNV_ERR_LIMIT_EXCEEDED);
    Sleep(100u);
    ISO_CHECK(lnv_platform_clipboard_cancel_read(p, first) == LNV_OK);
    t = GetTickCount();
    (void)lnv_platform_wait_event(p, 5 * LNV_NS_PER_SEC, &ev);    /* ends for it */
    ISO_CHECK(rd.runs == 1u && strcmp(rd.log, "text/plain:-19:;") == 0 && GetTickCount() - t < 400u);
    /* One in the middle that has not begun. */
    memset(&middle, 0, sizeof(middle));
    ISO_CHECK(lnv_platform_clipboard_read_async(p, "text/plain", iso_read_fn_, &middle, &first) == LNV_OK);
    ISO_CHECK(lnv_platform_clipboard_cancel_read(p, middle_id) == LNV_OK && lnv_platform_clipboard_cancel_read(p, middle_id) == LNV_ERR_NOT_FOUND);
    ISO_CHECK(iso_poll_until_(p, &rest, 1u, 400u, NULL) && strcmp(rest.log, "text/plain:-19:;") == 0);
    ISO_CHECK(iso_poll_until_(p, &rest, 7u, 20000u, NULL) && iso_poll_until_(p, &middle, 1u, 20000u, NULL) && rd.runs == 1u);
    ISO_CHECK(strcmp(rest.log, "text/plain:-19:;text/plain:0:syrup;text/plain:0:syrup;x/none:-3:;"
                               "text/plain:0:syrup;text/plain:0:syrup;text/plain:0:syrup;") == 0);
    ISO_CHECK(strcmp(middle.log, "text/plain:0:syrup;") == 0);
    /* The content is there already, but nobody has been told: too late for it. */
    memset(&rd, 0, sizeof(rd));
    ISO_CHECK(lnv_platform_clipboard_read_async(p, "text/plain", iso_read_fn_, &rd, &first) == LNV_OK);
    Sleep(300u);
    ISO_CHECK(lnv_platform_clipboard_cancel_read(p, first) == LNV_OK && iso_poll_until_(p, &rd, 1u, 5000u, NULL));
    Sleep(50u);
    while (lnv_platform_poll_event(p, &ev)) {}
    ISO_CHECK(rd.runs == 1u && strcmp(rd.log, "text/plain:-19:;") == 0);
    iso_stop_(peer);
    return 0;
}

static int iso_reads_end_(LnvContext *ctx, LnvPlatform *p, const wchar_t *desktop)
{
    IsoRead rd;
    LnvPlatform *q;
    DWORD seq = GetClipboardSequenceNumber(), t;
    HANDLE peer;
    /* 64 MiB and one byte. */
    {
        const size_t big = (size_t)LNV_CLIPBOARD_MAX_BYTES + 1u;
        char *block = (char *)calloc(1u, big);
        ISO_CHECK(block != NULL && iso_set_raw_win32_fmt_(RegisterClipboardFormatW(L"x-iso/big"), block, big));
        free(block);
        memset(&rd, 0, sizeof(rd));
        ISO_CHECK(lnv_platform_clipboard_read_async(p, "x-iso/big", iso_read_fn_, &rd, NULL) == LNV_OK);
        ISO_CHECK(iso_poll_until_(p, &rd, 1u, 10000u, NULL) && strcmp(rd.log, "x-iso/big:-9:;") == 0);
        ISO_CHECK(lnv_platform_clipboard_clear(p) == LNV_OK);
    }
    /* A program that never answers: the platform does not wait for it. */
    seq = GetClipboardSequenceNumber();
    peer = iso_start_(desktop, "slow -1 never");
    ISO_CHECK(peer != NULL && iso_wait_for_copy_(seq));
    memset(&rd, 0, sizeof(rd));
    ISO_CHECK(lnv_platform_clipboard_read_async(p, "text/plain", iso_read_fn_, &rd, NULL) == LNV_OK);
    ISO_CHECK(lnv_platform_clipboard_read_async(p, "text/plain", iso_read_fn_, &rd, NULL) == LNV_OK);
    Sleep(200u);
    ISO_CHECK(rd.runs == 0u);
    t = GetTickCount();
    lnv_platform_destroy(p);
    t = GetTickCount() - t;
    printf("destroying while a program does not answer: %u ms\n", (unsigned)t);
    ISO_CHECK(rd.runs == 2u && strcmp(rd.log, "text/plain:-19:;text/plain:-19:;") == 0 && t < 3000u);
    /* The next platform is not disturbed by the thread of the last one, which is still waiting. */
    q = iso_platform_(ctx);
    ISO_CHECK(q != NULL);
    memset(&rd, 0, sizeof(rd));
    ISO_CHECK(lnv_platform_clipboard_read_async(q, "text/plain", iso_read_fn_, &rd, NULL) == LNV_OK);
    iso_stop_(peer);                                            /* now both get an answer: nothing */
    ISO_CHECK(iso_poll_until_(q, &rd, 1u, 20000u, NULL));
    ISO_CHECK(strcmp(rd.log, "text/plain:0:") != 0);
    lnv_platform_destroy(q);
    /* The answer comes when the platform is gone, and there is no other one. */
    seq = GetClipboardSequenceNumber();
    peer = iso_start_(desktop, "slow 400 late");
    ISO_CHECK(peer != NULL && iso_wait_for_copy_(seq));
    q = iso_platform_(ctx);
    memset(&rd, 0, sizeof(rd));
    ISO_CHECK(q != NULL && lnv_platform_clipboard_read_async(q, "text/plain", iso_read_fn_, &rd, NULL) == LNV_OK);
    Sleep(100u);
    lnv_platform_destroy(q);
    ISO_CHECK(rd.runs == 1u && strcmp(rd.log, "text/plain:-19:;") == 0);
    Sleep(800u);
    ISO_CHECK(rd.runs == 1u);
    iso_stop_(peer);
    return 0;
}

/* ================================================================================================================== */

/* The other programs end with this one, whatever happens to it. */
static bool iso_end_together_(void)
{
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limit;
    HANDLE job = CreateJobObjectW(NULL, NULL);     /* stays open until the process ends: that is the point */
    memset(&limit, 0, sizeof(limit));
    limit.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    return job != NULL && SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limit, (DWORD)sizeof(limit)) &&
           AssignProcessToJobObject(job, GetCurrentProcess());
}

static int iso_offers_suite_(bool reads)
{
    wchar_t desktop[256];
    HWINSTA ws = NULL;
    HDESK desk = NULL;
    LnvTrackingAllocator tr;
    LnvAllocStats left;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvPlatform *p;
    int rc;
    if (!iso_enter_private_winsta_(desktop, &ws, &desk)) return 2;
    ISO_CHECK(iso_assert_not_winsta0_() && iso_end_together_());
    ISO_CHECK(lnv_tracking_allocator_init(&tr, lnv_default_allocator()) == LNV_OK);
    cd.allocator = &tr.iface;
    ISO_CHECK(lnv_context_create(&cd, &ctx) == LNV_OK);
    p = iso_platform_(ctx);
    ISO_CHECK(p != NULL);
    if (reads) {
        rc = iso_reads_basic_(p, desktop);
        if (rc == 0) rc = iso_reads_slow_(p, desktop);
        if (rc == 0) rc = iso_reads_end_(ctx, p, desktop);
        else lnv_platform_destroy(p);
    } else {
        rc = iso_offers_basic_(p, desktop);
        if (rc == 0) rc = iso_offers_bitmaps_(p, desktop);
        if (rc == 0) rc = iso_offers_files_(p, desktop);
        if (rc == 0) rc = iso_offers_in_the_middle_(p, desktop);
        if (rc == 0) rc = iso_offers_read_meanwhile_(p, desktop);
        lnv_platform_destroy(p);
        if (rc == 0) rc = iso_offers_end_(ctx, desktop);
    }
    ISO_CHECK(rc == 0);
    lnv_context_destroy(ctx);
    lnv_tracking_allocator_stats(&tr, &left);
    ISO_CHECK(left.live_bytes == 0u);
    lnv_tracking_allocator_destroy(&tr);
    return 0;
}

bool iso_run_offers_(int argc, char **argv, int *out_rc)
{
    if (strncmp(argv[1], "--peer-", 7u) == 0) *out_rc = iso_peer_(argc, argv);
    else if (strcmp(argv[1], "--suite-offers") == 0) *out_rc = iso_offers_suite_(false);
    else if (strcmp(argv[1], "--suite-reads") == 0) *out_rc = iso_offers_suite_(true);
    else return false;
    return true;
}

#endif /* _WIN32 */
