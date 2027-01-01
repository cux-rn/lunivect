/*
 * Isolated Windows Window Station clipboard test helper (T5-PLAT-01 Part 3a, KI-404).
 * SPDX-License-Identifier: MIT
 *
 * Runs all Win32 clipboard conformance tests inside a process-private Window Station
 * (CreateWindowStationW + SetProcessWindowStation + CreateDesktopW + SetThreadDesktop) and spawns
 * cross-process native Win32 receivers/writers via STARTUPINFO.lpDesktop = "<winsta>\\LnvClipDesk".
 * Every child verifies GetProcessWindowStation() != "WinSta0" BEFORE touching OpenClipboard, so
 * the developer's real system clipboard on WinSta0 is never read or modified.
 */
#if !defined(_WIN32)
int main(void) { return 0; }
#else

#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#  define NOMINMAX
#endif
#include <windows.h>

#include "win32_clip_iso.h"
#include "lunivect/platform.h"
#include "platform_internal.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#define ISO_CUSTOM_LEN_ 4097u
#define ISO_BMP_SIZE_   70u /* 14-byte BITMAPFILEHEADER + 40-byte BITMAPINFOHEADER + 16-byte 2x2 BGRA */

static uint8_t iso_custom_byte_(size_t idx)
{
    if ((idx % 17u) == 0u) return 0x00u; /* embedded NULs throughout payload */
    return (uint8_t)((idx * 37u + 13u) & 0xFFu);
}

static void iso_build_test_bmp_(uint8_t out[ISO_BMP_SIZE_])
{
    static const uint8_t hdr[54] = {
        /* BITMAPFILEHEADER (14 bytes) */
        'B', 'M',
        70u, 0u, 0u, 0u, /* bfSize = 70 */
        0u, 0u, 0u, 0u,  /* reserved */
        54u, 0u, 0u, 0u, /* bfOffBits = 54 */
        /* BITMAPINFOHEADER (40 bytes) */
        40u, 0u, 0u, 0u, /* biSize = 40 */
        2u, 0u, 0u, 0u,  /* biWidth = 2 */
        2u, 0u, 0u, 0u,  /* biHeight = 2 */
        1u, 0u,          /* biPlanes = 1 */
        32u, 0u,         /* biBitCount = 32 */
        0u, 0u, 0u, 0u,  /* biCompression = BI_RGB */
        16u, 0u, 0u, 0u, /* biSizeImage = 16 */
        0u, 0u, 0u, 0u,  /* biXPelsPerMeter */
        0u, 0u, 0u, 0u,  /* biYPelsPerMeter */
        0u, 0u, 0u, 0u,  /* biClrUsed */
        0u, 0u, 0u, 0u   /* biClrImportant */
    };
    static const uint8_t pixels[16] = {
        0x10u, 0x20u, 0x30u, 0xFFu, 0x40u, 0x50u, 0x60u, 0xFFu,
        0x70u, 0x80u, 0x90u, 0xFFu, 0xA0u, 0xB0u, 0xC0u, 0xFFu
    };
    memcpy(out, hdr, 54u);
    memcpy(out + 54u, pixels, 16u);
}

static const uint8_t iso_png_bytes_[16] = {
    0x89u, 0x50u, 0x4Eu, 0x47u, 0x0Du, 0x0Au, 0x1Au, 0x0Au,
    0x00u, 0x00u, 0x00u, 0x0Du, 0x49u, 0x48u, 0x44u, 0x52u
};

static const uint8_t iso_ext_bytes_[5] = {0x11u, 0x22u, 0x33u, 0x44u, 0x55u};

bool iso_assert_not_winsta0_(void)
{
    HWINSTA ws = GetProcessWindowStation();
    wchar_t name[128];
    DWORD needed = 0;
    if (ws == NULL) {
        fprintf(stderr, "win32_clip_iso_helper: GetProcessWindowStation returned NULL\n");
        return false;
    }
    memset(name, 0, sizeof(name));
    if (!GetUserObjectInformationW(ws, UOI_NAME, name, (DWORD)(sizeof(name) - sizeof(wchar_t)), &needed)) {
        fprintf(stderr, "win32_clip_iso_helper: GetUserObjectInformationW failed (err=%lu)\n",
                (unsigned long)GetLastError());
        return false;
    }
    if (name[0] == L'\0' || _wcsicmp(name, L"WinSta0") == 0) {
        fprintf(stderr, "win32_clip_iso_helper: REFUSING to run on interactive WinSta0!\n");
        return false;
    }
    return true;
}

bool iso_enter_private_winsta_(wchar_t out_desktop[256], HWINSTA *out_ws, HDESK *out_desk)
{
    HWINSTA ws;
    HDESK desk;
    wchar_t ws_name[128];
    DWORD needed = 0;
    /* Only administrators may choose the name of a station. Without one, Windows makes it out of the logon session, so two runs of the
     * tests at the same time get the same station, and the same clipboard: the second one waits here until the first has ended. */
    const HANDLE turn = CreateMutexW(NULL, FALSE, L"Local\\LunivectClipboardTests");
    const DWORD got = turn != NULL ? WaitForSingleObject(turn, 100000u) : WAIT_FAILED;

    if (got != WAIT_OBJECT_0 && got != WAIT_ABANDONED) {
        fprintf(stderr, "win32_clip_iso_helper: another run of these tests does not end\n");
        return false;
    }
    ws = CreateWindowStationW(NULL, 0, GENERIC_ALL, NULL);
    if (ws == NULL) {
        fprintf(stderr, "win32_clip_iso_helper: CreateWindowStationW failed (err=%lu)\n",
                (unsigned long)GetLastError());
        return false;
    }
    if (!SetProcessWindowStation(ws)) {
        fprintf(stderr, "win32_clip_iso_helper: SetProcessWindowStation failed (err=%lu)\n",
                (unsigned long)GetLastError());
        CloseWindowStation(ws);
        return false;
    }
    memset(ws_name, 0, sizeof(ws_name));
    if (!GetUserObjectInformationW(ws, UOI_NAME, ws_name, (DWORD)(sizeof(ws_name) - sizeof(wchar_t)), &needed) ||
        ws_name[0] == L'\0' || _wcsicmp(ws_name, L"WinSta0") == 0) {
        fprintf(stderr, "win32_clip_iso_helper: private window station name check failed\n");
        CloseWindowStation(ws);
        return false;
    }
    desk = CreateDesktopW(L"LnvClipDesk", NULL, NULL, 0, GENERIC_ALL, NULL);
    if (desk == NULL) {
        fprintf(stderr, "win32_clip_iso_helper: CreateDesktopW failed (err=%lu)\n",
                (unsigned long)GetLastError());
        CloseWindowStation(ws);
        return false;
    }
    if (!SetThreadDesktop(desk)) {
        fprintf(stderr, "win32_clip_iso_helper: SetThreadDesktop failed (err=%lu)\n",
                (unsigned long)GetLastError());
        CloseDesktop(desk);
        CloseWindowStation(ws);
        return false;
    }
    swprintf(out_desktop, 256u, L"%ls\\LnvClipDesk", ws_name);
    *out_ws = ws;
    *out_desk = desk;
    return true;
}

bool iso_spawn_child_on_desktop_(wchar_t *desktop, const wchar_t *arg, DWORD *out_exit)
{
    wchar_t exe_path[MAX_PATH];
    wchar_t cmdline[MAX_PATH + 64];
    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    DWORD wait_rc, exit_code = 1u;

    if (GetModuleFileNameW(NULL, exe_path, MAX_PATH) == 0u) return false;
    swprintf(cmdline, MAX_PATH + 64u, L"\"%ls\" %ls", exe_path, arg);
    memset(&si, 0, sizeof(si));
    si.cb = (DWORD)sizeof(si);
    si.lpDesktop = desktop;
    memset(&pi, 0, sizeof(pi));
    if (!CreateProcessW(exe_path, cmdline, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi)) {
        fprintf(stderr, "win32_clip_iso_helper: CreateProcessW(%ls) failed (err=%lu)\n",
                arg, (unsigned long)GetLastError());
        return false;
    }
    wait_rc = WaitForSingleObject(pi.hProcess, 30000u);
    if (wait_rc != WAIT_OBJECT_0 || !GetExitCodeProcess(pi.hProcess, &exit_code)) {
        TerminateProcess(pi.hProcess, 98u);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        return false;
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    *out_exit = exit_code;
    return true;
}

bool iso_open_clipboard_retry_(void)
{
    int i;
    for (i = 0; i < 20; ++i) {
        if (OpenClipboard(NULL)) return true;
        Sleep(5);
    }
    return false;
}

bool iso_list_contains_(const LnvStrBuf *sb, const char *needle)
{
    size_t pos = 0u;
    size_t nlen = strlen(needle);
    while (pos < sb->len) {
        const char *e = sb->data + pos;
        size_t avail = sb->len - pos;
        size_t elen = 0u;
        while (elen < avail && e[elen] != '\0') ++elen;
        if (elen == nlen && memcmp(e, needle, nlen) == 0) return true;
        pos += elen + (elen < avail ? 1u : 0u);
    }
    return false;
}

/* ---- Child mode: verify native Win32 clipboard contents from a separate process -------------- */
static int run_recv_verify_(void)
{
    UINT fmt_nodes, fmt_one, fmt_empty, fmt_png, fmt_sidecar;
    uint8_t expected_bmp[ISO_BMP_SIZE_];
    HANDLE hMem;

    if (!iso_assert_not_winsta0_()) return 99;
    iso_build_test_bmp_(expected_bmp);

    fmt_nodes = RegisterClipboardFormatA("application/x-lunivect-nodes");
    fmt_one = RegisterClipboardFormatA("application/x-onebyte");
    fmt_empty = RegisterClipboardFormatA("application/x-empty");
    fmt_png = RegisterClipboardFormatW(L"PNG");
    fmt_sidecar = RegisterClipboardFormatW(L"Lunivect.ClipboardLengths.v1");
    ISO_CHECK(fmt_nodes != 0u && fmt_one != 0u && fmt_empty != 0u && fmt_png != 0u && fmt_sidecar != 0u);

    ISO_CHECK(iso_open_clipboard_retry_());

    /* 1. CF_UNICODETEXT: LF expanded to CRLF + Unicode checkmark U+2713 */
    hMem = GetClipboardData(CF_UNICODETEXT);
    ISO_CHECK(hMem != NULL);
    {
        const WCHAR *ws = (const WCHAR *)GlobalLock(hMem);
        static const WCHAR expect_txt[] = L"Hello\r\nLunivect \x2713";
        ISO_CHECK(ws != NULL);
        ISO_CHECK(wcscmp(ws, expect_txt) == 0);
        GlobalUnlock(hMem);
    }

    /* 2. CF_DIB: exact 56 bytes (70-byte BMP minus 14-byte BITMAPFILEHEADER) */
    hMem = GetClipboardData(CF_DIB);
    ISO_CHECK(hMem != NULL);
    {
        size_t sz = GlobalSize(hMem);
        const uint8_t *dib = (const uint8_t *)GlobalLock(hMem);
        ISO_CHECK(dib != NULL && sz >= ISO_BMP_SIZE_ - 14u);
        ISO_CHECK(memcmp(dib, expected_bmp + 14u, ISO_BMP_SIZE_ - 14u) == 0);
        GlobalUnlock(hMem);
    }

    /* 3. PNG registered format */
    hMem = GetClipboardData(fmt_png);
    ISO_CHECK(hMem != NULL);
    {
        size_t sz = GlobalSize(hMem);
        const uint8_t *raw = (const uint8_t *)GlobalLock(hMem);
        ISO_CHECK(raw != NULL && sz >= sizeof(iso_png_bytes_));
        ISO_CHECK(memcmp(raw, iso_png_bytes_, sizeof(iso_png_bytes_)) == 0);
        GlobalUnlock(hMem);
    }

    /* 4. Custom MIME (4097 bytes with embedded NULs) */
    hMem = GetClipboardData(fmt_nodes);
    ISO_CHECK(hMem != NULL);
    {
        size_t sz = GlobalSize(hMem), k;
        const uint8_t *raw = (const uint8_t *)GlobalLock(hMem);
        ISO_CHECK(raw != NULL && sz == ISO_CUSTOM_LEN_);
        for (k = 0u; k < ISO_CUSTOM_LEN_; ++k) {
            ISO_CHECK(raw[k] == iso_custom_byte_(k));
        }
        GlobalUnlock(hMem);
    }

    /* 5. Custom 1-byte MIME */
    hMem = GetClipboardData(fmt_one);
    ISO_CHECK(hMem != NULL);
    {
        size_t sz = GlobalSize(hMem);
        const uint8_t *raw = (const uint8_t *)GlobalLock(hMem);
        ISO_CHECK(raw != NULL && sz == 1u && raw[0] == 0xA5u);
        GlobalUnlock(hMem);
    }

    /* 6. 0-byte MIME present + sidecar present */
    ISO_CHECK(IsClipboardFormatAvailable(fmt_empty) != 0);
    ISO_CHECK(IsClipboardFormatAvailable(fmt_sidecar) != 0);

    CloseClipboard();
    return 0;
}

/* ---- Child mode: external process takes over clipboard --------------------------------------- */
static int run_writer_takeover_(void)
{
    static const WCHAR ext_txt[] = L"EXTERNAL_OWNER_DATA";
    UINT fmt_ext;
    HWND hwnd;
    HGLOBAL hTxt, hExt;
    void *dst;

    if (!iso_assert_not_winsta0_()) return 99;
    fmt_ext = RegisterClipboardFormatA("application/x-external-owner");
    ISO_CHECK(fmt_ext != 0u);

    hwnd = CreateWindowExW(0, L"STATIC", L"", 0, 0, 0, 0, 0, HWND_MESSAGE, NULL, NULL, NULL);
    ISO_CHECK(hwnd != NULL);

    hTxt = GlobalAlloc(GMEM_MOVEABLE, sizeof(ext_txt));
    hExt = GlobalAlloc(GMEM_MOVEABLE, sizeof(iso_ext_bytes_));
    ISO_CHECK(hTxt != NULL && hExt != NULL);
    dst = GlobalLock(hTxt);
    ISO_CHECK(dst != NULL);
    memcpy(dst, ext_txt, sizeof(ext_txt));
    GlobalUnlock(hTxt);
    dst = GlobalLock(hExt);
    ISO_CHECK(dst != NULL);
    memcpy(dst, iso_ext_bytes_, sizeof(iso_ext_bytes_));
    GlobalUnlock(hExt);

    ISO_CHECK(OpenClipboard(hwnd) != 0);
    ISO_CHECK(EmptyClipboard() != 0);
    ISO_CHECK(SetClipboardData(CF_UNICODETEXT, hTxt) != NULL);
    ISO_CHECK(SetClipboardData(fmt_ext, hExt) != NULL);
    CloseClipboard();
    DestroyWindow(hwnd);
    return 0;
}

/* ---- Child mode: verify external owner's data survived Lunivect destroy ---------------------- */
static int run_recv_external_(void)
{
    static const WCHAR ext_txt[] = L"EXTERNAL_OWNER_DATA";
    UINT fmt_ext;
    HANDLE hMem;

    if (!iso_assert_not_winsta0_()) return 99;
    fmt_ext = RegisterClipboardFormatA("application/x-external-owner");
    ISO_CHECK(fmt_ext != 0u);
    ISO_CHECK(iso_open_clipboard_retry_());

    hMem = GetClipboardData(CF_UNICODETEXT);
    ISO_CHECK(hMem != NULL);
    {
        const WCHAR *ws = (const WCHAR *)GlobalLock(hMem);
        ISO_CHECK(ws != NULL && wcscmp(ws, ext_txt) == 0);
        GlobalUnlock(hMem);
    }
    hMem = GetClipboardData(fmt_ext);
    ISO_CHECK(hMem != NULL);
    {
        size_t sz = GlobalSize(hMem);
        const uint8_t *raw = (const uint8_t *)GlobalLock(hMem);
        ISO_CHECK(raw != NULL && sz == sizeof(iso_ext_bytes_) &&
                  memcmp(raw, iso_ext_bytes_, sizeof(iso_ext_bytes_)) == 0);
        GlobalUnlock(hMem);
    }
    CloseClipboard();
    return 0;
}

/* ---- Suite mode: legacy text clipboard roundtrip in private Window Station ------------------- */
static int run_suite_text_(void)
{
    static const char text[] = "Lunivect \xE2\x9C\x93 \xE5\x89\xAA\xE8\xB4\xB4\xE6\x9D\xBF";
    wchar_t desktop[256];
    HWINSTA ws = NULL;
    HDESK desk = NULL;
    LnvContext *ctx = NULL;
    LnvPlatform *p = NULL;
    LnvPlatformDesc pd = lnv_platform_desc_default();
    LnvStrBuf sb;

    if (!iso_enter_private_winsta_(desktop, &ws, &desk)) return 2;
    ISO_CHECK(iso_assert_not_winsta0_());

    ISO_CHECK(lnv_context_create(NULL, &ctx) == LNV_OK);
    pd.backend = LNV_PLATFORM_BACKEND_SDL3;
    pd.app_name = "Lunivect isolated text clipboard";
    ISO_CHECK(lnv_platform_create(ctx, &pd, &p) == LNV_OK);

    ISO_CHECK(lnv_platform_clipboard_set_text(p, text) == LNV_OK);
    lnv_strbuf_init(&sb, NULL);
    ISO_CHECK(lnv_platform_clipboard_get_text(p, &sb) == LNV_OK);
    ISO_CHECK(strcmp(lnv_strbuf_cstr(&sb), text) == 0);

    /* Standalone LF expands to CRLF on Win32 CF_UNICODETEXT. */
    lnv_strbuf_clear(&sb);
    ISO_CHECK(lnv_platform_clipboard_set_text(p, "line1\nline2") == LNV_OK);
    ISO_CHECK(lnv_platform_clipboard_get_text(p, &sb) == LNV_OK);
    ISO_CHECK(strcmp(lnv_strbuf_cstr(&sb), "line1\r\nline2") == 0);
    lnv_strbuf_destroy(&sb);

    lnv_platform_destroy(p);
    lnv_context_destroy(ctx);
    return 0;
}

/* ---- Suite mode: full multi-format MIME & lifecycle isolation suite -------------------------- */
static int run_suite_mime_(void)
{
    wchar_t desktop[256];
    HWINSTA ws = NULL;
    HDESK desk = NULL;
    DWORD seq0, seq1, child_rc = 1u;
    LnvTrackingAllocator tr;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvPlatformDesc pd = lnv_platform_desc_default();
    LnvContext *ctx = NULL;
    LnvPlatform *p = NULL;
    LnvPlatformCapsEx capex = lnv_platform_caps_ex_default();
    uint8_t expected_bmp[ISO_BMP_SIZE_];
    uint8_t *got = NULL;
    size_t got_sz = 0u;

    if (!iso_enter_private_winsta_(desktop, &ws, &desk)) return 2;
    ISO_CHECK(iso_assert_not_winsta0_());
    iso_build_test_bmp_(expected_bmp);

    /* 1. Never wrote clipboard -> lnv_platform_destroy must NOT change sequence number. */
    seq0 = GetClipboardSequenceNumber();
    ISO_CHECK(lnv_tracking_allocator_init(&tr, lnv_default_allocator()) == LNV_OK);
    cd.allocator = &tr.iface;
    ISO_CHECK(lnv_context_create(&cd, &ctx) == LNV_OK);
    pd.backend = LNV_PLATFORM_BACKEND_SDL3;
    pd.app_name = "Lunivect isolated MIME clipboard";
    ISO_CHECK(lnv_platform_create(ctx, &pd, &p) == LNV_OK);
    ISO_CHECK(lnv_platform_caps_ex(p, &capex) == LNV_OK && capex.clipboard_mime);
    lnv_platform_destroy(p);
    p = NULL;
    seq1 = GetClipboardSequenceNumber();
    ISO_CHECK(seq0 == seq1);

    /* 2. Eager write of 6 formats + poison/free caller buffers + invalid-input atomic rejection. */
    ISO_CHECK(lnv_platform_create(ctx, &pd, &p) == LNV_OK);
    {
        static const char src_txt_lit[] = "Hello\nLunivect \xE2\x9C\x93";
        static const char expect_txt_win[] = "Hello\r\nLunivect \xE2\x9C\x93";
        uint8_t *src_nodes = (uint8_t *)malloc(ISO_CUSTOM_LEN_);
        uint8_t *src_bmp = (uint8_t *)malloc(ISO_BMP_SIZE_);
        uint8_t *src_png = (uint8_t *)malloc(sizeof(iso_png_bytes_));
        char *src_txt = (char *)malloc(sizeof(src_txt_lit));
        uint8_t one_b = 0xA5u;
        size_t k;
        LnvClipboardItem items[6];
        ISO_CHECK(src_nodes != NULL && src_bmp != NULL && src_png != NULL && src_txt != NULL);
        for (k = 0u; k < ISO_CUSTOM_LEN_; ++k) src_nodes[k] = iso_custom_byte_(k);
        memcpy(src_bmp, expected_bmp, ISO_BMP_SIZE_);
        memcpy(src_png, iso_png_bytes_, sizeof(iso_png_bytes_));
        memcpy(src_txt, src_txt_lit, sizeof(src_txt_lit));

        items[0].mime_type = "TEXT/PLAIN; CHARSET=utf-8";
        items[0].data = (const uint8_t *)src_txt;
        items[0].size = sizeof(src_txt_lit) - 1u;
        items[1].mime_type = "image/bmp";
        items[1].data = src_bmp;
        items[1].size = ISO_BMP_SIZE_;
        items[2].mime_type = "image/png";
        items[2].data = src_png;
        items[2].size = sizeof(iso_png_bytes_);
        items[3].mime_type = "application/x-lunivect-nodes";
        items[3].data = src_nodes;
        items[3].size = ISO_CUSTOM_LEN_;
        items[4].mime_type = "application/x-onebyte";
        items[4].data = &one_b;
        items[4].size = 1u;
        items[5].mime_type = "application/x-empty";
        items[5].data = NULL;
        items[5].size = 0u;

        ISO_CHECK(lnv_platform_clipboard_set_data(p, items, 6u) == LNV_OK);

        /* Poison and free caller memory immediately. */
        memset(src_nodes, 0xCC, ISO_CUSTOM_LEN_);
        memset(src_bmp, 0xCC, ISO_BMP_SIZE_);
        memset(src_png, 0xCC, sizeof(iso_png_bytes_));
        memset(src_txt, 'X', sizeof(src_txt_lit));
        free(src_nodes);
        free(src_bmp);
        free(src_png);
        free(src_txt);

        /* Invalid text/plain (NUL or bad UTF-8) and invalid image/bmp must fail BEFORE touching clipboard. */
        seq0 = GetClipboardSequenceNumber();
        {
            static const uint8_t nul_txt[4] = {'a', 0x00u, 'b', 'c'};
            static const uint8_t bad_utf8[2] = {0xFFu, 0xFEu};
            static const uint8_t bad_bmp[4] = {'N', 'O', 'P', 'E'};
            LnvClipboardItem it;
            it.mime_type = "text/plain";
            it.data = nul_txt;
            it.size = sizeof(nul_txt);
            ISO_CHECK(lnv_platform_clipboard_set_data(p, &it, 1u) == LNV_ERR_INVALID_DATA);
            it.mime_type = "text/plain;charset=utf-8";
            it.data = bad_utf8;
            it.size = sizeof(bad_utf8);
            ISO_CHECK(lnv_platform_clipboard_set_data(p, &it, 1u) == LNV_ERR_INVALID_DATA);
            it.mime_type = "image/bmp";
            it.data = bad_bmp;
            it.size = sizeof(bad_bmp);
            ISO_CHECK(lnv_platform_clipboard_set_data(p, &it, 1u) == LNV_ERR_INVALID_DATA);
        }
        ISO_CHECK(GetClipboardSequenceNumber() == seq0);

        /* Same-process readback of all 6 formats + list_formats hides private sidecar. */
        ISO_CHECK(lnv_platform_clipboard_has_format(p, "text/plain;charset=utf-8"));
        ISO_CHECK(lnv_platform_clipboard_has_format(p, "text/plain"));
        ISO_CHECK(lnv_platform_clipboard_has_format(p, "image/bmp"));
        ISO_CHECK(lnv_platform_clipboard_has_format(p, "image/png"));
        ISO_CHECK(lnv_platform_clipboard_has_format(p, "application/x-lunivect-nodes"));
        ISO_CHECK(lnv_platform_clipboard_has_format(p, "application/x-onebyte"));
        ISO_CHECK(lnv_platform_clipboard_has_format(p, "application/x-empty"));
        ISO_CHECK(!lnv_platform_clipboard_has_format(p, "application/x-absent"));

        ISO_CHECK(lnv_platform_clipboard_get_data(p, "text/plain;charset=utf-8", &got, &got_sz) == LNV_OK);
        ISO_CHECK(got != NULL && got_sz == sizeof(expect_txt_win) - 1u &&
                  memcmp(got, expect_txt_win, got_sz) == 0);
        lnv_platform_clipboard_free(p, got);
        got = NULL;

        ISO_CHECK(lnv_platform_clipboard_get_data(p, "image/bmp", &got, &got_sz) == LNV_OK);
        ISO_CHECK(got != NULL && got_sz == ISO_BMP_SIZE_ && memcmp(got, expected_bmp, ISO_BMP_SIZE_) == 0);
        lnv_platform_clipboard_free(p, got);
        got = NULL;

        ISO_CHECK(lnv_platform_clipboard_get_data(p, "image/png", &got, &got_sz) == LNV_OK);
        ISO_CHECK(got != NULL && got_sz == sizeof(iso_png_bytes_) &&
                  memcmp(got, iso_png_bytes_, sizeof(iso_png_bytes_)) == 0);
        lnv_platform_clipboard_free(p, got);
        got = NULL;

        ISO_CHECK(lnv_platform_clipboard_get_data(p, "application/x-lunivect-nodes", &got, &got_sz) == LNV_OK);
        ISO_CHECK(got != NULL && got_sz == ISO_CUSTOM_LEN_);
        for (k = 0u; k < ISO_CUSTOM_LEN_; ++k) ISO_CHECK(got[k] == iso_custom_byte_(k));
        lnv_platform_clipboard_free(p, got);
        got = NULL;

        ISO_CHECK(lnv_platform_clipboard_get_data(p, "application/x-onebyte", &got, &got_sz) == LNV_OK);
        ISO_CHECK(got != NULL && got_sz == 1u && got[0] == 0xA5u);
        lnv_platform_clipboard_free(p, got);
        got = NULL;

        got = (uint8_t *)(uintptr_t)0x1u;
        got_sz = 99u;
        ISO_CHECK(lnv_platform_clipboard_get_data(p, "application/x-empty", &got, &got_sz) == LNV_OK);
        ISO_CHECK(got == NULL && got_sz == 0u);

        {
            LnvStrBuf flist;
            uint32_t fcnt = 0u;
            lnv_strbuf_init(&flist, &tr.iface);
            ISO_CHECK(lnv_platform_clipboard_list_formats(p, &flist, &fcnt) == LNV_OK);
            ISO_CHECK(fcnt >= 6u);
            ISO_CHECK(iso_list_contains_(&flist, "text/plain;charset=utf-8"));
            ISO_CHECK(iso_list_contains_(&flist, "image/bmp"));
            ISO_CHECK(iso_list_contains_(&flist, "image/png"));
            ISO_CHECK(iso_list_contains_(&flist, "application/x-lunivect-nodes"));
            ISO_CHECK(iso_list_contains_(&flist, "application/x-onebyte"));
            ISO_CHECK(iso_list_contains_(&flist, "application/x-empty"));
            ISO_CHECK(!iso_list_contains_(&flist, "Lunivect.ClipboardLengths.v1"));
            lnv_strbuf_destroy(&flist);
        }
    }

    /* Cross-process native Win32 receiver check BEFORE platform destroy. */
    ISO_CHECK(iso_spawn_child_on_desktop_(desktop, L"--recv-verify", &child_rc) && child_rc == 0u);

    /* 3. Destroy platform -> clipboard MUST persist intact for both native receivers & new platforms. */
    lnv_platform_destroy(p);
    p = NULL;
    ISO_CHECK(iso_spawn_child_on_desktop_(desktop, L"--recv-verify", &child_rc) && child_rc == 0u);

    ISO_CHECK(lnv_platform_create(ctx, &pd, &p) == LNV_OK);
    got = (uint8_t *)(uintptr_t)0x1u;
    got_sz = 77u;
    ISO_CHECK(lnv_platform_clipboard_get_data(p, "application/x-empty", &got, &got_sz) == LNV_OK);
    ISO_CHECK(got == NULL && got_sz == 0u);
    ISO_CHECK(lnv_platform_clipboard_get_data(p, "application/x-onebyte", &got, &got_sz) == LNV_OK);
    ISO_CHECK(got != NULL && got_sz == 1u && got[0] == 0xA5u);
    lnv_platform_clipboard_free(p, got);
    got = NULL;

    /* 4. External process takes over clipboard while platform is alive -> destroy must NOT touch it. */
    {
        static const uint8_t mine[3] = {1u, 2u, 3u};
        LnvClipboardItem own = {"application/x-mine", mine, sizeof(mine)};
        ISO_CHECK(lnv_platform_clipboard_set_data(p, &own, 1u) == LNV_OK);
    }
    ISO_CHECK(iso_spawn_child_on_desktop_(desktop, L"--writer-takeover", &child_rc) && child_rc == 0u);
    seq0 = GetClipboardSequenceNumber();
    lnv_platform_destroy(p);
    p = NULL;
    ISO_CHECK(GetClipboardSequenceNumber() == seq0);
    ISO_CHECK(iso_spawn_child_on_desktop_(desktop, L"--recv-external", &child_rc) && child_rc == 0u);

    /* 5. Explicit clear + get_text on non-text clipboard (must return LNV_OK with NO error logged)
     *    + partial SetClipboardData failure must EmptyClipboard() before closing. */
    ISO_CHECK(lnv_platform_create(ctx, &pd, &p) == LNV_OK);
    {
        static const uint8_t only_bin[4] = {0xAAu, 0xBBu, 0xCCu, 0xDDu};
        LnvClipboardItem bin_only = {"application/x-only-bin", only_bin, sizeof(only_bin)};
        LnvStrBuf text_sb;
        ISO_CHECK(lnv_platform_clipboard_set_data(p, &bin_only, 1u) == LNV_OK);
        lnv_context_clear_error(ctx);
        lnv_strbuf_init(&text_sb, &tr.iface);
        ISO_CHECK(lnv_platform_clipboard_get_text(p, &text_sb) == LNV_OK);
        ISO_CHECK(text_sb.len == 0u);
        ISO_CHECK(lnv_context_last_error(ctx)[0] == '\0');
        lnv_strbuf_destroy(&text_sb);
    }
    {
        static const uint8_t p1[3] = {1u, 2u, 3u};
        static const uint8_t p2[3] = {4u, 5u, 6u};
        LnvClipboardItem batch[2] = {
            {"application/x-partial-1", p1, sizeof(p1)},
            {"application/x-partial-2", p2, sizeof(p2)}
        };
        lnv_win32_clip_set_fail_at_for_test_(p, 2u);
        ISO_CHECK(lnv_platform_clipboard_set_data(p, batch, 2u) == LNV_ERR_IO);
        lnv_win32_clip_set_fail_at_for_test_(p, 0u);
        ISO_CHECK(!lnv_platform_clipboard_has_format(p, "application/x-partial-1"));
        ISO_CHECK(!lnv_platform_clipboard_has_format(p, "application/x-partial-2"));
        ISO_CHECK(!lnv_platform_clipboard_has_format(p, "application/x-only-bin"));
    }
    ISO_CHECK(lnv_platform_clipboard_clear(p) == LNV_OK);
    ISO_CHECK(!lnv_platform_clipboard_has_format(p, "text/plain"));
    ISO_CHECK(!lnv_platform_clipboard_has_format(p, "application/x-external-owner"));
    ISO_CHECK(lnv_platform_clipboard_get_data(p, "application/x-external-owner", &got, &got_sz) == LNV_ERR_NOT_FOUND);

    /* 6. Probing unknown MIME formats must NOT register new Win32 clipboard format atoms (35#5, KI-1113). */
    {
        char fbuf[128];
        char probe_prefix[64];
        size_t prefix_len;
        UINT fmt_id;
        uint32_t probe_cnt = 0u, k;
        DWORD pid = GetCurrentProcessId();
        DWORD seq_probe = GetClipboardSequenceNumber();
        snprintf(probe_prefix, sizeof(probe_prefix), "application/x-lnv-unreg-probe-%lu-", (unsigned long)pid);
        prefix_len = strlen(probe_prefix);
        for (k = 0u; k < 64u; ++k) {
            char unknown_mime[96];
            snprintf(unknown_mime, sizeof(unknown_mime), "%s%u", probe_prefix, (unsigned)k);
            ISO_CHECK(!lnv_platform_clipboard_has_format(p, unknown_mime));
            ISO_CHECK(lnv_platform_clipboard_get_data(p, unknown_mime, &got, &got_sz) == LNV_ERR_NOT_FOUND);
        }
        for (fmt_id = 0xC000u; fmt_id <= 0xFFFFu; ++fmt_id) {
            if (GetClipboardFormatNameA(fmt_id, fbuf, (int)sizeof(fbuf)) > 0
                && strncmp(fbuf, probe_prefix, prefix_len) == 0) {
                ++probe_cnt;
            }
        }
        ISO_CHECK(probe_cnt == 0u);
        ISO_CHECK(GetClipboardSequenceNumber() == seq_probe);
    }

    /* 7. Plain-text alias pair (text/plain + text/plain;charset=utf-8): merge if identical,
     *    reject without touching clipboard if differing (35#6). */
    {
        static const uint8_t ok_txt[] = "alias-match";
        static const uint8_t other_txt[] = "alias-diff!";
        LnvClipboardItem same[2] = {
            {"text/plain", ok_txt, sizeof(ok_txt) - 1u},
            {"text/plain;charset=utf-8", ok_txt, sizeof(ok_txt) - 1u}
        };
        LnvClipboardItem diff[2] = {
            {"text/plain", ok_txt, sizeof(ok_txt) - 1u},
            {"text/plain;charset=utf-8", other_txt, sizeof(other_txt) - 1u}
        };
        DWORD seq_before;
        ISO_CHECK(lnv_platform_clipboard_set_data(p, same, 2u) == LNV_OK);
        ISO_CHECK(lnv_platform_clipboard_get_data(p, "text/plain;charset=utf-8", &got, &got_sz) == LNV_OK);
        ISO_CHECK(got != NULL && got_sz == sizeof(ok_txt) - 1u && memcmp(got, ok_txt, got_sz) == 0);
        lnv_platform_clipboard_free(p, got);
        got = NULL;

        seq_before = GetClipboardSequenceNumber();
        ISO_CHECK(lnv_platform_clipboard_set_data(p, diff, 2u) == LNV_ERR_INVALID_ARGUMENT);
        ISO_CHECK(GetClipboardSequenceNumber() == seq_before);
        ISO_CHECK(lnv_platform_clipboard_clear(p) == LNV_OK);
    }

    /* 8. Case-insensitive custom MIME parameter-value lookup & sidecar exact length (41#10 / KI-1046). */
    {
        static const uint8_t payload[] = "CaseOK";
        LnvClipboardItem items[2] = {
            {"application/x-lnv-case;profile=FOO", payload, 6u},
            {"application/x-lnv-case-empty;profile=BAR", payload, 0u},
        };
        ISO_CHECK(lnv_platform_clipboard_set_data(p, items, 2u) == LNV_OK);
        ISO_CHECK(lnv_platform_clipboard_has_format(p, "application/x-lnv-case;profile=foo"));
        got = NULL;
        got_sz = 0u;
        ISO_CHECK(lnv_platform_clipboard_get_data(p, "application/x-lnv-case;profile=foo", &got, &got_sz) == LNV_OK);
        ISO_CHECK(got != NULL && got_sz == 6u && memcmp(got, payload, 6u) == 0);
        lnv_platform_clipboard_free(p, got);
        got = NULL;
        got_sz = 99u;
        ISO_CHECK(lnv_platform_clipboard_has_format(p, "application/x-lnv-case-empty;profile=bar"));
        ISO_CHECK(lnv_platform_clipboard_get_data(p, "application/x-lnv-case-empty;profile=bar", &got, &got_sz) == LNV_OK);
        ISO_CHECK(got_sz == 0u);
        lnv_platform_clipboard_free(p, got);
        got = NULL;
        ISO_CHECK(lnv_platform_clipboard_clear(p) == LNV_OK);
    }
    lnv_platform_destroy(p);
    p = NULL;

    lnv_context_destroy(ctx);
    {
        LnvAllocStats sf;
        lnv_tracking_allocator_stats(&tr, &sf);
        ISO_CHECK(sf.live_bytes == 0u);
    }
    lnv_tracking_allocator_destroy(&tr);
    return 0;
}

bool iso_set_raw_win32_fmt_(UINT fmt, const void *bytes, size_t sz)
{
    HGLOBAL hMem = GlobalAlloc(GMEM_MOVEABLE, sz > 0u ? sz : 1u);
    void *dst;
    if (hMem == NULL) return false;
    dst = GlobalLock(hMem);
    if (dst == NULL) {
        GlobalFree(hMem);
        return false;
    }
    if (sz > 0u) memcpy(dst, bytes, sz);
    else ((uint8_t *)dst)[0] = 0u;
    GlobalUnlock(hMem);
    if (!iso_open_clipboard_retry_()) {
        GlobalFree(hMem);
        return false;
    }
    if (!EmptyClipboard() || SetClipboardData(fmt, hMem) == NULL) {
        CloseClipboard();
        GlobalFree(hMem);
        return false;
    }
    CloseClipboard();
    return true;
}

static void iso_wr_u16_(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8u) & 0xFFu);
}

static void iso_wr_u32_(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8u) & 0xFFu);
    p[2] = (uint8_t)((v >> 16u) & 0xFFu);
    p[3] = (uint8_t)((v >> 24u) & 0xFFu);
}

/* ---- Suite mode: image clipboard BMP roundtrip + external CF_DIB / malformed DIB bounds ------ */
static int run_suite_image_(void)
{
    static const uint8_t src_rgba[3 * 2 * 4] = {
        /* top row */
        255u, 10u,  20u,  255u,   30u, 255u, 40u,  128u,   50u, 60u, 255u, 0u,
        /* bottom row */
        11u,  22u,  33u,  44u,    55u, 66u,  77u,  88u,    99u, 110u, 121u, 255u
    };
    wchar_t desktop[256];
    HWINSTA ws = NULL;
    HDESK desk = NULL;
    LnvTrackingAllocator tr;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvPlatformDesc pd = lnv_platform_desc_default();
    LnvContext *ctx = NULL;
    LnvPlatform *p = NULL;
    LnvClipboardImage img;

    if (!iso_enter_private_winsta_(desktop, &ws, &desk)) return 2;
    ISO_CHECK(iso_assert_not_winsta0_());

    ISO_CHECK(lnv_tracking_allocator_init(&tr, lnv_default_allocator()) == LNV_OK);
    cd.allocator = &tr.iface;
    ISO_CHECK(lnv_context_create(&cd, &ctx) == LNV_OK);
    pd.backend = LNV_PLATFORM_BACKEND_SDL3;
    pd.app_name = "Lunivect isolated image clipboard";
    ISO_CHECK(lnv_platform_create(ctx, &pd, &p) == LNV_OK);

    /* 1. set_image_rgba8 -> same-process get_image_rgba8 bit-exact roundtrip (incl. 0 & straight alpha). */
    ISO_CHECK(lnv_platform_clipboard_set_image_rgba8(p, 3u, 2u, src_rgba) == LNV_OK);
    ISO_CHECK(lnv_platform_clipboard_get_image_rgba8(p, &img) == LNV_OK);
    ISO_CHECK(img.width == 3u && img.height == 2u && img.rgba8 != NULL);
    ISO_CHECK(memcmp(img.rgba8, src_rgba, sizeof(src_rgba)) == 0);
    lnv_platform_clipboard_free(p, img.rgba8);

    /* 2. Persistence across lnv_platform_destroy on Windows (eager CF_DIBV5). */
    lnv_platform_destroy(p);
    p = NULL;
    ISO_CHECK(lnv_platform_create(ctx, &pd, &p) == LNV_OK);
    ISO_CHECK(lnv_platform_clipboard_get_image_rgba8(p, &img) == LNV_OK);
    ISO_CHECK(img.width == 3u && img.height == 2u && img.rgba8 != NULL);
    ISO_CHECK(memcmp(img.rgba8, src_rgba, sizeof(src_rgba)) == 0);
    lnv_platform_clipboard_free(p, img.rgba8);

    /* 3. External Win32 CF_DIB (24bpp odd width 3x2, bottom-up) decodes bit-exact with A=255. */
    {
        uint8_t dib24[40 + 24];
        static const uint8_t rows[24] = {
            3u, 2u, 1u,  6u, 5u, 4u,  9u, 8u, 7u,  0xAAu, 0xBBu, 0xCCu,
            13u, 12u, 11u,  16u, 15u, 14u,  19u, 18u, 17u,  0xDDu, 0xEEu, 0xFFu
        };
        static const uint8_t expect[24] = {
            11u, 12u, 13u, 255u,  14u, 15u, 16u, 255u,  17u, 18u, 19u, 255u,
            1u,  2u,  3u,  255u,  4u,  5u,  6u,  255u,  7u,  8u,  9u,  255u
        };
        memset(dib24, 0, sizeof(dib24));
        iso_wr_u32_(dib24 + 0u, 40u);
        iso_wr_u32_(dib24 + 4u, 3u);
        iso_wr_u32_(dib24 + 8u, 2u);
        iso_wr_u16_(dib24 + 12u, 1u);
        iso_wr_u16_(dib24 + 14u, 24u);
        iso_wr_u32_(dib24 + 16u, BI_RGB);
        iso_wr_u32_(dib24 + 20u, 24u);
        memcpy(dib24 + 40u, rows, 24u);
        ISO_CHECK(iso_set_raw_win32_fmt_(CF_DIB, dib24, sizeof(dib24)));
        ISO_CHECK(lnv_platform_clipboard_get_image_rgba8(p, &img) == LNV_OK);
        ISO_CHECK(img.width == 3u && img.height == 2u && img.rgba8 != NULL);
        ISO_CHECK(memcmp(img.rgba8, expect, sizeof(expect)) == 0);
        lnv_platform_clipboard_free(p, img.rgba8);
    }

    /* 4. External Win32 CF_DIB (40B + 12B BI_BITFIELDS RGBA masks, top-down) decodes with A=255. */
    {
        uint8_t dib_bf[40 + 12 + 4];
        memset(dib_bf, 0, sizeof(dib_bf));
        iso_wr_u32_(dib_bf + 0u, 40u);
        iso_wr_u32_(dib_bf + 4u, 1u);
        iso_wr_u32_(dib_bf + 8u, (uint32_t)(-1));
        iso_wr_u16_(dib_bf + 12u, 1u);
        iso_wr_u16_(dib_bf + 14u, 32u);
        iso_wr_u32_(dib_bf + 16u, BI_BITFIELDS);
        iso_wr_u32_(dib_bf + 20u, 4u);
        iso_wr_u32_(dib_bf + 40u, 0x000000FFu);
        iso_wr_u32_(dib_bf + 44u, 0x0000FF00u);
        iso_wr_u32_(dib_bf + 48u, 0x00FF0000u);
        dib_bf[52] = 0x11u; dib_bf[53] = 0x22u; dib_bf[54] = 0x33u; dib_bf[55] = 0x44u;
        ISO_CHECK(iso_set_raw_win32_fmt_(CF_DIB, dib_bf, sizeof(dib_bf)));
        ISO_CHECK(lnv_platform_clipboard_get_image_rgba8(p, &img) == LNV_OK);
        ISO_CHECK(img.width == 1u && img.height == 1u && img.rgba8 != NULL);
        ISO_CHECK(img.rgba8[0] == 0x11u && img.rgba8[1] == 0x22u && img.rgba8[2] == 0x33u && img.rgba8[3] == 0xFFu);
        lnv_platform_clipboard_free(p, img.rgba8);
    }

    /* 5. External PNG-only clipboard -> get_image_rgba8 returns LNV_ERR_UNSUPPORTED. */
    {
        UINT fmt_png = RegisterClipboardFormatW(L"PNG");
        ISO_CHECK(fmt_png != 0u);
        ISO_CHECK(iso_set_raw_win32_fmt_(fmt_png, iso_png_bytes_, sizeof(iso_png_bytes_)));
        img.width = 7u; img.height = 7u; img.rgba8 = (uint8_t *)(uintptr_t)0x1u;
        ISO_CHECK(lnv_platform_clipboard_get_image_rgba8(p, &img) == LNV_ERR_UNSUPPORTED);
        ISO_CHECK(img.width == 0u && img.height == 0u && img.rgba8 == NULL);
    }

    /* 6. Malformed external CF_DIB bounds checks (deferred PR #319 fix in clipboard_win32.c):
     *    must reject cleanly with LNV_ERR_INVALID_DATA instead of silently clamping bfOffBits. */
    {
        uint8_t bad[64];
        uint8_t *raw = NULL;
        size_t raw_sz = 0u;

        /* 6a. Truncated DIB (< 40 bytes) */
        memset(bad, 0, 20u);
        ISO_CHECK(iso_set_raw_win32_fmt_(CF_DIB, bad, 20u));
        ISO_CHECK(lnv_platform_clipboard_get_data(p, "image/bmp", &raw, &raw_sz) == LNV_ERR_INVALID_DATA);
        ISO_CHECK(lnv_platform_clipboard_get_image_rgba8(p, &img) == LNV_ERR_INVALID_DATA);

        /* 6b. 40B BI_BITFIELDS truncated mid-mask (44 bytes < 52 bytes) */
        memset(bad, 0, 44u);
        iso_wr_u32_(bad + 0u, 40u);
        iso_wr_u32_(bad + 4u, 1u);
        iso_wr_u32_(bad + 8u, 1u);
        iso_wr_u16_(bad + 12u, 1u);
        iso_wr_u16_(bad + 14u, 32u);
        iso_wr_u32_(bad + 16u, BI_BITFIELDS);
        ISO_CHECK(iso_set_raw_win32_fmt_(CF_DIB, bad, 44u));
        ISO_CHECK(lnv_platform_clipboard_get_data(p, "image/bmp", &raw, &raw_sz) == LNV_ERR_INVALID_DATA);
        ISO_CHECK(lnv_platform_clipboard_get_image_rgba8(p, &img) == LNV_ERR_INVALID_DATA);

        /* 6c. 40B BI_RGB 8bpp with huge biClrUsed exceeding payload */
        memset(bad, 0, 56u);
        iso_wr_u32_(bad + 0u, 40u);
        iso_wr_u32_(bad + 4u, 2u);
        iso_wr_u32_(bad + 8u, 2u);
        iso_wr_u16_(bad + 12u, 1u);
        iso_wr_u16_(bad + 14u, 8u);
        iso_wr_u32_(bad + 16u, BI_RGB);
        iso_wr_u32_(bad + 32u, 0x00FFFFFFu);
        ISO_CHECK(iso_set_raw_win32_fmt_(CF_DIB, bad, 56u));
        ISO_CHECK(lnv_platform_clipboard_get_data(p, "image/bmp", &raw, &raw_sz) == LNV_ERR_INVALID_DATA);

        /* 6d. 40B BI_RGB 32bpp with biClrUsed = 1000 exceeding remaining 16 bytes */
        memset(bad, 0, 56u);
        iso_wr_u32_(bad + 0u, 40u);
        iso_wr_u32_(bad + 4u, 2u);
        iso_wr_u32_(bad + 8u, 2u);
        iso_wr_u16_(bad + 12u, 1u);
        iso_wr_u16_(bad + 14u, 32u);
        iso_wr_u32_(bad + 16u, BI_RGB);
        iso_wr_u32_(bad + 32u, 1000u);
        ISO_CHECK(iso_set_raw_win32_fmt_(CF_DIB, bad, 56u));
        ISO_CHECK(lnv_platform_clipboard_get_data(p, "image/bmp", &raw, &raw_sz) == LNV_ERR_INVALID_DATA);

        /* 6e. 40B BI_RGB with invalid biBitCount = 7 */
        memset(bad, 0, 56u);
        iso_wr_u32_(bad + 0u, 40u);
        iso_wr_u32_(bad + 4u, 2u);
        iso_wr_u32_(bad + 8u, 2u);
        iso_wr_u16_(bad + 12u, 1u);
        iso_wr_u16_(bad + 14u, 7u);
        iso_wr_u32_(bad + 16u, BI_RGB);
        ISO_CHECK(iso_set_raw_win32_fmt_(CF_DIB, bad, 56u));
        ISO_CHECK(lnv_platform_clipboard_get_data(p, "image/bmp", &raw, &raw_sz) == LNV_ERR_INVALID_DATA);
    }

    /* 7. BMP with 16-byte gap between header and pixels (bfOffBits > compact_off) must be
     *    compacted when writing CF_DIB and record compact exact size in sidecar (PR #328 review);
     *    40B BITMAPINFOHEADER + BI_BITFIELDS with bfOffBits == 54 (< 66) must fail INVALID_DATA. */
    {
        uint8_t gap_bmp[14 + 40 + 16 + 24];
        static const uint8_t rows[24] = {
            3u, 2u, 1u,  6u, 5u, 4u,  9u, 8u, 7u,  0x00u, 0x00u, 0x00u,
            13u, 12u, 11u,  16u, 15u, 14u,  19u, 18u, 17u,  0x00u, 0x00u, 0x00u
        };
        static const uint8_t expect[24] = {
            11u, 12u, 13u, 255u,  14u, 15u, 16u, 255u,  17u, 18u, 19u, 255u,
            1u,  2u,  3u,  255u,  4u,  5u,  6u,  255u,  7u,  8u,  9u,  255u
        };
        LnvClipboardItem it;
        HANDLE hMem;
        uint8_t *raw = NULL;
        size_t raw_sz = 0u;

        memset(gap_bmp, 0, sizeof(gap_bmp));
        gap_bmp[0] = (uint8_t)'B';
        gap_bmp[1] = (uint8_t)'M';
        iso_wr_u32_(gap_bmp + 2u, (uint32_t)sizeof(gap_bmp));
        iso_wr_u32_(gap_bmp + 10u, 14u + 40u + 16u); /* bfOffBits = 70 (16-byte gap after 40B header) */
        iso_wr_u32_(gap_bmp + 14u, 40u);
        iso_wr_u32_(gap_bmp + 18u, 3u);
        iso_wr_u32_(gap_bmp + 22u, 2u);
        iso_wr_u16_(gap_bmp + 26u, 1u);
        iso_wr_u16_(gap_bmp + 28u, 24u);
        iso_wr_u32_(gap_bmp + 30u, BI_RGB);
        iso_wr_u32_(gap_bmp + 34u, 24u);
        memset(gap_bmp + 54u, 0x5Au, 16u); /* 16-byte gap filler that must be stripped */
        memcpy(gap_bmp + 70u, rows, 24u);

        it.mime_type = "image/bmp";
        it.data = gap_bmp;
        it.size = sizeof(gap_bmp);
        ISO_CHECK(lnv_platform_clipboard_set_data(p, &it, 1u) == LNV_OK);

        /* Inspect raw CF_DIB directly via Win32: first pixel row must begin immediately at offset 40. */
        ISO_CHECK(iso_open_clipboard_retry_());
        hMem = GetClipboardData(CF_DIB);
        ISO_CHECK(hMem != NULL);
        {
            size_t dib_mem_sz = GlobalSize(hMem);
            const uint8_t *dib_ptr = (const uint8_t *)GlobalLock(hMem);
            ISO_CHECK(dib_ptr != NULL && dib_mem_sz >= 40u + 24u);
            ISO_CHECK(memcmp(dib_ptr + 40u, rows, 24u) == 0);
            GlobalUnlock(hMem);
        }
        CloseClipboard();

        /* Compact BMP readback via get_data (sidecar records 78B, not 94B) and get_image_rgba8. */
        ISO_CHECK(lnv_platform_clipboard_get_data(p, "image/bmp", &raw, &raw_sz) == LNV_OK);
        ISO_CHECK(raw != NULL && raw_sz == 14u + 40u + 24u);
        ISO_CHECK(raw[10] == 54u && raw[11] == 0u && raw[12] == 0u && raw[13] == 0u);
        ISO_CHECK(memcmp(raw + 54u, rows, 24u) == 0);
        lnv_platform_clipboard_free(p, raw);

        ISO_CHECK(lnv_platform_clipboard_get_image_rgba8(p, &img) == LNV_OK);
        ISO_CHECK(img.width == 3u && img.height == 2u && img.rgba8 != NULL);
        ISO_CHECK(memcmp(img.rgba8, expect, sizeof(expect)) == 0);
        lnv_platform_clipboard_free(p, img.rgba8);

        /* 40B BITMAPINFOHEADER + BI_BITFIELDS with bfOffBits == 54 (missing 12B mask table) -> INVALID_DATA. */
        {
            uint8_t bad_bf[14 + 40 + 16];
            memset(bad_bf, 0, sizeof(bad_bf));
            bad_bf[0] = (uint8_t)'B';
            bad_bf[1] = (uint8_t)'M';
            iso_wr_u32_(bad_bf + 2u, (uint32_t)sizeof(bad_bf));
            iso_wr_u32_(bad_bf + 10u, 54u); /* < compact_off = 66 */
            iso_wr_u32_(bad_bf + 14u, 40u);
            iso_wr_u32_(bad_bf + 18u, 2u);
            iso_wr_u32_(bad_bf + 22u, 2u);
            iso_wr_u16_(bad_bf + 26u, 1u);
            iso_wr_u16_(bad_bf + 28u, 32u);
            iso_wr_u32_(bad_bf + 30u, BI_BITFIELDS);
            iso_wr_u32_(bad_bf + 34u, 16u);
            it.mime_type = "image/bmp";
            it.data = bad_bf;
            it.size = sizeof(bad_bf);
            ISO_CHECK(lnv_platform_clipboard_set_data(p, &it, 1u) == LNV_ERR_INVALID_DATA);
        }
    }

    /* 8. Empty clipboard -> LNV_ERR_NOT_FOUND */
    ISO_CHECK(lnv_platform_clipboard_clear(p) == LNV_OK);
    ISO_CHECK(lnv_platform_clipboard_get_image_rgba8(p, &img) == LNV_ERR_NOT_FOUND);
    ISO_CHECK(img.width == 0u && img.height == 0u && img.rgba8 == NULL);

    lnv_platform_destroy(p);
    lnv_context_destroy(ctx);
    {
        LnvAllocStats sf;
        lnv_tracking_allocator_stats(&tr, &sf);
        ISO_CHECK(sf.live_bytes == 0u);
    }
    lnv_tracking_allocator_destroy(&tr);
    return 0;
}

int main(int argc, char **argv)
{
    if (argc < 2) {
        fprintf(stderr, "usage: win32_clip_iso_helper <--suite-text|--suite-mime|--suite-image|--recv-verify|--writer-takeover|--recv-external>\n");
        return 2;
    }
    if (strcmp(argv[1], "--suite-text") == 0) return run_suite_text_();
    if (strcmp(argv[1], "--suite-mime") == 0) return run_suite_mime_();
    if (strcmp(argv[1], "--suite-image") == 0) return run_suite_image_();
    if (strcmp(argv[1], "--recv-verify") == 0) return run_recv_verify_();
    if (strcmp(argv[1], "--writer-takeover") == 0) return run_writer_takeover_();
    if (strcmp(argv[1], "--recv-external") == 0) return run_recv_external_();
    {
        int rc = 0;
        if (iso_run_formats_(argv[1], &rc) || iso_run_offers_(argc, argv, &rc) || iso_run_drops_(argv[1], &rc) ||
            iso_run_out_(argv[1], &rc)) {
            return rc;
        }
    }
    fprintf(stderr, "win32_clip_iso_helper: unknown mode '%s'\n", argv[1]);
    return 2;
}

#endif /* _WIN32 */
