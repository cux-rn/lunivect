/*
 * Isolated Windows tests: drags that this program gives to Windows (RFC-0040 §6.2). Runs in a window station of its own, see
 * win32_clip_iso_helper.c. Nothing is dragged and no mouse is moved: instead of DoDragDrop a function of this file runs, which plays
 * Windows and the other program.
 * SPDX-License-Identifier: MIT
 */
#if !defined(_WIN32)
typedef int lnv_iso_out_empty_;
#else

#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#  define NOMINMAX
#endif
#ifndef COBJMACROS
#  define COBJMACROS
#endif
#include <windows.h>
#include <ole2.h>
#include <shlobj.h>

#include "win32_clip_iso.h"
#include "lunivect/platform.h"
#include "drop_in.h"

#include <stdlib.h>
#include <math.h>
#include <string.h>

#define ISO_ALL_EFFECTS (DROPEFFECT_COPY | DROPEFFECT_MOVE | DROPEFFECT_LINK)
#define ISO_NOT_SET 9999u

/* Inside the functions that Windows calls nothing can be returned. */
static int g_iso_out_bad_;
#define ISO_NOTE(cond)                                                                                   \
    do {                                                                                                 \
        if (!(cond)) {                                                                                   \
            fprintf(stderr, "win32_clip_iso_helper FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);        \
            g_iso_out_bad_ = 1;                                                                          \
        }                                                                                                \
    } while (0)

typedef struct IsoOut {
    LnvPlatform *p;
    LnvPlatformWindow *w[2];
    IDropTarget *t[2];
    uint64_t id;                         /* of the drag */
    /* What Windows and the other program do. */
    void (*script)(struct IsoOut *o);
    IDataObject *data;
    IDropSource *source;
    HRESULT hr;
    DWORD allowed, effect;
    uint32_t drags;
    DWORD performed, logical;            /* what iso_script_says_ tells the source */
    /* The offer. */
    uint32_t provided, released;
    char asked[256];                     /* for which types, and "make" for the files */
    void (*in_provide)(struct IsoOut *o);
    LnvResult makes;                     /* what make_files says */
    /* LnvDropFn */
    LnvDropInput last;
    LnvDragAction answer;
    uint32_t overs, leaves, drops;
    void (*during)(struct IsoOut *o, const LnvDropInput *in);
} IsoOut;

static IsoOut *g_iso_out_;

static int32_t iso_out_drag_(void *data, void *source, uint32_t allowed, uint32_t *out_effect)
{
    IsoOut *o = g_iso_out_;
    o->data = (IDataObject *)data;
    o->source = (IDropSource *)source;
    o->allowed = (DWORD)allowed;
    o->effect = DROPEFFECT_NONE;
    o->hr = DRAGDROP_S_CANCEL;
    o->drags++;
    ISO_NOTE(o->id != 0u);                                      /* who wants to cancel it needs the number now */
    if (o->script != NULL) o->script(o);
    *out_effect = (uint32_t)o->effect;
    return (int32_t)o->hr;
}

/* The desktop of this station: nothing lies on it but our two windows, and the mouse is where the test says. */
static POINT g_iso_mouse_;
static bool g_iso_no_mouse_;
static uint32_t g_iso_window_at_calls_;
static int32_t g_iso_window_at_x_, g_iso_window_at_y_;
static void *iso_out_window_at_(int32_t x, int32_t y)
{
    int i;
    g_iso_window_at_calls_++;
    g_iso_window_at_x_ = x;
    g_iso_window_at_y_ = y;
    for (i = 1; i >= 0; --i) {
        const HWND hwnd = g_iso_out_->w[i] != NULL ? (HWND)g_iso_out_->w[i]->surface.window : NULL;
        RECT r;
        POINT pt;
        pt.x = x;
        pt.y = y;
        if (hwnd != NULL && GetWindowRect(hwnd, &r) && PtInRect(&r, pt)) return hwnd;
    }
    return NULL;
}
static bool iso_out_cursor_(int32_t *x, int32_t *y)
{
    *x = (int32_t)g_iso_mouse_.x;
    *y = (int32_t)g_iso_mouse_.y;
    return !g_iso_no_mouse_;
}
static const LnvWin32DragForTest_ iso_out_windows_ = { iso_out_drag_, iso_out_window_at_, iso_out_cursor_ };

/* ==== The offer ===================================================================================================== */

static LnvResult iso_out_provide_(void *user, const char *type, LnvStrBuf *out)
{
    IsoOut *o = (IsoOut *)user;
    const size_t at = strlen(o->asked);
    o->provided++;
    (void)snprintf(o->asked + at, sizeof(o->asked) - at, "%s;", type);
    if (o->in_provide != NULL) o->in_provide(o);
    if (strcmp(type, "text/plain") == 0) return lnv_strbuf_append(out, lnv_str_from_cstr("a\nb"));
    if (strcmp(type, "text/html") == 0) return lnv_strbuf_append(out, lnv_str_from_cstr("<b>h</b>"));
    if (strcmp(type, "text/uri-list") == 0) return lnv_strbuf_append(out, lnv_str_from_cstr("file:///C:/a%20b\r\n"));
    if (strcmp(type, "application/x-iso") == 0) return lnv_strbuf_append(out, lnv_str_make("o\0n", 3u));
    if (strcmp(type, "application/x-nothing") == 0) return LNV_OK;
    if (strcmp(type, "application/x-half") == 0) (void)lnv_strbuf_append(out, lnv_str_from_cstr("half"));
    if (strcmp(type, "application/x-big") == 0) {
        static const char block[4096] = { 'b' };
        LnvResult r = LNV_OK;
        while (r == LNV_OK && out->len <= (size_t)LNV_TRANSFER_MAX_BYTES) r = lnv_strbuf_append(out, lnv_str_make(block, sizeof(block)));
        return r;
    }
    return LNV_ERR_IO;
}

static void iso_out_release_(void *user)
{
    IsoOut *o = (IsoOut *)user;
    o->released++;
}

static LnvResult iso_out_make_files_(void *user)
{
    IsoOut *o = (IsoOut *)user;
    const size_t at = strlen(o->asked);
    (void)snprintf(o->asked + at, sizeof(o->asked) - at, "make;");
    if (o->in_provide != NULL) o->in_provide(o);
    return o->makes;
}

static LnvDataOffer iso_out_offer_(IsoOut *o, const char *const *types, uint32_t count)
{
    LnvDataOffer offer = lnv_data_offer_default();
    offer.types = types;
    offer.type_count = count;
    offer.provide = iso_out_provide_;
    offer.release = iso_out_release_;
    offer.user = o;
    return offer;
}

/* ==== The other program ============================================================================================= */

static FORMATETC iso_out_format_(UINT id)
{
    FORMATETC f;
    memset(&f, 0, sizeof(f));
    f.cfFormat = (CLIPFORMAT)id;
    f.dwAspect = (DWORD)DVASPECT_CONTENT;
    f.lindex = -1;
    f.tymed = (DWORD)TYMED_HGLOBAL;
    return f;
}

/* Whether the content of a format is this (and perhaps more, blocks are rounded up). */
static bool iso_out_has_(IDataObject *data, UINT id, const void *want, size_t size)
{
    FORMATETC f = iso_out_format_(id);
    STGMEDIUM m;
    bool same = false;
    memset(&m, 0, sizeof(m));
    if (IDataObject_QueryGetData(data, &f) != S_OK || IDataObject_GetData(data, &f, &m) != S_OK) return false;
    if (m.tymed == (DWORD)TYMED_HGLOBAL && m.hGlobal != NULL && GlobalSize(m.hGlobal) >= size) {
        const void *mem = GlobalLock(m.hGlobal);
        same = mem != NULL && memcmp(mem, want, size) == 0;
        GlobalUnlock(m.hGlobal);
    }
    ReleaseStgMedium(&m);
    return same;
}

static HRESULT iso_out_get_(IDataObject *data, UINT id)
{
    FORMATETC f = iso_out_format_(id);
    STGMEDIUM m;
    HRESULT hr;
    memset(&m, 0, sizeof(m));
    hr = IDataObject_GetData(data, &f, &m);
    if (hr == S_OK) ReleaseStgMedium(&m);
    return hr;
}

static void iso_out_set_(IDataObject *data, const WCHAR *name, DWORD value, size_t size)
{
    FORMATETC f = iso_out_format_(RegisterClipboardFormatW(name));
    STGMEDIUM m;
    void *mem;
    memset(&m, 0, sizeof(m));
    m.tymed = (DWORD)TYMED_HGLOBAL;
    m.hGlobal = GlobalAlloc(GHND, size);
    mem = m.hGlobal != NULL ? GlobalLock(m.hGlobal) : NULL;
    ISO_NOTE(mem != NULL);
    if (mem == NULL) return;
    memcpy(mem, &value, size < sizeof(value) ? size : sizeof(value));
    GlobalUnlock(m.hGlobal);
    ISO_NOTE(IDataObject_SetData(data, &f, &m, TRUE) == S_OK);
}

/* It lets go over another program, which says what is written in `o`. */
static void iso_script_says_(IsoOut *o)
{
    o->hr = DRAGDROP_S_DROP;
    if (o->performed != ISO_NOT_SET) iso_out_set_(o->data, L"Performed DropEffect", o->performed, 4u);
    if (o->logical != ISO_NOT_SET) iso_out_set_(o->data, L"Logical Performed DropEffect", o->logical, 4u);
}

/* The event at the end of the drag; there must be exactly one. */
static bool iso_out_ended_(IsoOut *o, LnvDragOutEventData *out)
{
    LnvEvent ev;
    uint32_t n = 0u;
    while (lnv_platform_poll_event(o->p, &ev)) {
        if (ev.type != LNV_EVENT_DRAG_OUT_COMPLETE) continue;
        *out = ev.u.drag_out;
        ++n;
    }
    return n == 1u;
}

static int iso_out_start_(IsoOut *o, const LnvDragDesc *desc, LnvResult want)
{
    const uint32_t drags = o->drags;
    LnvResult r;
    o->id = 0u;
    r = lnv_platform_start_drag(o->p, o->w[0], desc, &o->id);
    if (r != want) fprintf(stderr, "start: %s, not %s\n", lnv_result_name(r), lnv_result_name(want));
    ISO_CHECK(r == want && (o->id != 0u) == (want == LNV_OK) && o->drags == drags + (want == LNV_OK ? 1u : 0u));
    ISO_CHECK(g_iso_out_bad_ == 0);
    return 0;
}

/* ==== Content ======================================================================================================= */

static IDataObject *g_iso_kept_;

static void iso_script_reads_(IsoOut *o)
{
    static const UINT standard[] = { CF_UNICODETEXT, CF_HDROP };
    static const char html[] = "Version:0.9";
    const UINT id_html = RegisterClipboardFormatW(L"HTML Format"), id_own = RegisterClipboardFormatA("application/x-iso");
    const UINT id_list = RegisterClipboardFormatA("text/uri-list"), id_nothing = RegisterClipboardFormatA("application/x-nothing");
    const UINT id_half = RegisterClipboardFormatA("application/x-half"), id_big = RegisterClipboardFormatA("application/x-big");
    const UINT want[] = { CF_UNICODETEXT, id_html, CF_HDROP, id_list, id_own, id_nothing, id_half, id_big };
    IEnumFORMATETC *e = NULL;
    FORMATETC f;
    ULONG got;
    uint32_t n = 0u, i;
    /* The names are there without anything being made, in the order of the offer. */
    ISO_NOTE(IDataObject_EnumFormatEtc(o->data, (DWORD)DATADIR_GET, &e) == S_OK);
    while (e != NULL && IEnumFORMATETC_Next(e, 1u, &f, &got) == S_OK) {
        ISO_NOTE(n < 8u && f.cfFormat == (CLIPFORMAT)want[n < 8u ? n : 0u]);
        ISO_NOTE(IDataObject_QueryGetData(o->data, &f) == S_OK);
        ++n;
    }
    if (e != NULL) IEnumFORMATETC_Release(e);
    ISO_NOTE(n == 8u && o->provided == 0u);
    for (i = 0u; i < 2u; ++i) {                                 /* twice, but it is made once */
        ISO_NOTE(iso_out_has_(o->data, CF_UNICODETEXT, L"a\r\nb", 10u));
        ISO_NOTE(iso_out_has_(o->data, id_html, html, sizeof(html) - 1u));
        ISO_NOTE(iso_out_has_(o->data, id_own, "o\0n", 3u));
        ISO_NOTE(iso_out_has_(o->data, id_nothing, "", 1u));
        ISO_NOTE(iso_out_get_(o->data, standard[1]) == S_OK);
        ISO_NOTE(iso_out_has_(o->data, id_list, "file:///C:/a%20b\r\n", 18u));
    }
    ISO_NOTE(o->provided == 5u);                                /* the list goes into two formats at once */
    ISO_NOTE(strcmp(o->asked, "text/plain;text/html;application/x-iso;application/x-nothing;text/uri-list;") == 0);
    /* What goes wrong stays so: some programs ask with every movement. */
    ISO_NOTE(iso_out_get_(o->data, id_half) == E_FAIL && iso_out_get_(o->data, id_half) == E_FAIL && o->provided == 6u);
    ISO_NOTE(iso_out_get_(o->data, id_big) == E_FAIL && iso_out_get_(o->data, id_big) == E_FAIL && o->provided == 7u);
    ISO_NOTE(iso_out_get_(o->data, CF_DIB) == DV_E_FORMATETC && o->provided == 7u);
    IDataObject_AddRef(o->data);
    g_iso_kept_ = o->data;
    o->hr = DRAGDROP_S_DROP;
    o->effect = DROPEFFECT_COPY;
}

static void iso_script_text_(IsoOut *o)
{
    ISO_NOTE(iso_out_has_(o->data, CF_UNICODETEXT, L"mine", 10u));
    ISO_NOTE(iso_out_has_(o->data, RegisterClipboardFormatA("application/x-iso"), "own", 3u));
    ISO_NOTE(iso_out_has_(o->data, RegisterClipboardFormatW(L"HTML Format"), "Version:0.9", 11u) && strcmp(o->asked, "text/html;") == 0);
}

/* Explorer has asked again 2.2 s after a drag was cancelled. Nothing of the application is left then. */
static bool iso_out_late_(IsoOut *o, IDataObject *kept)
{
    static const UINT ids[] = { CF_UNICODETEXT, CF_HDROP, CF_DIB };
    const uint32_t provided = o->provided;
    FORMATETC f;
    uint32_t i;
    bool nothing = true;
    for (i = 0u; i < 3u; ++i) {
        f = iso_out_format_(ids[i]);
        nothing = nothing && iso_out_get_(kept, ids[i]) == DV_E_FORMATETC && IDataObject_QueryGetData(kept, &f) == DV_E_FORMATETC;
    }
    f = iso_out_format_(RegisterClipboardFormatA("text/uri-list"));
    return nothing && iso_out_get_(kept, f.cfFormat) == DV_E_FORMATETC && o->provided == provided;
}

static int iso_out_content_(IsoOut *o)
{
    static const char *const types[] = { "text/plain", "text/html", "text/plain;charset=utf-8", "text/uri-list", "application/x-iso",
                                         "application/x-nothing", "application/x-half", "application/x-big" };
    LnvDataOffer offer = iso_out_offer_(o, types, 8u);
    LnvDragDesc desc = lnv_drag_desc_default();
    LnvDragOutEventData end;
    LnvClipboardItem own;
    IDataObject *kept;
    o->script = iso_script_reads_;
    o->provided = o->released = 0u;
    o->asked[0] = '\0';
    desc.allowed_actions = LNV_DRAG_ACTION_COPY | LNV_DRAG_ACTION_MOVE;
    desc.offer = &offer;
    ISO_CHECK(iso_out_start_(o, &desc, LNV_OK) == 0);
    ISO_CHECK(o->released == 1u && o->allowed == (DROPEFFECT_COPY | DROPEFFECT_MOVE));
    ISO_CHECK(iso_out_ended_(o, &end) && end.drag_id == o->id && end.accepted && end.action == LNV_DRAG_ACTION_COPY && !end.remove_source);
    /* That program has kept the object for longer than the drag. */
    kept = g_iso_kept_;
    ISO_CHECK(iso_out_late_(o, kept) && o->provided == 7u);
    ISO_CHECK(IDataObject_Release(kept) == 0u && o->released == 1u);

    /* What is there already comes first. */
    memset(&own, 0, sizeof(own));
    own.mime_type = "application/x-iso";
    own.data = (const uint8_t *)"own";
    own.size = 3u;
    desc.text_utf8 = "mine";
    desc.mime_items = &own;
    desc.mime_count = 1u;
    o->script = iso_script_text_;
    o->asked[0] = '\0';
    o->released = 0u;
    ISO_CHECK(iso_out_start_(o, &desc, LNV_OK) == 0);
    ISO_CHECK(o->released == 1u && iso_out_ended_(o, &end) && !end.accepted && end.action == LNV_DRAG_ACTION_NONE && end.result == LNV_OK);
    offer.release = NULL;                                       /* it need not have one */
    o->asked[0] = '\0';
    ISO_CHECK(iso_out_start_(o, &desc, LNV_OK) == 0 && iso_out_ended_(o, &end) && o->released == 1u);
    return 0;
}

static int iso_out_refused_(IsoOut *o)
{
    static const char *const types[] = { "text/plain", "text/plain" };
    static const char *const bad[] = { "no type" };
    const char *many[LNV_TRANSFER_MAX_TYPES + 1u];
    LnvDataOffer offer = iso_out_offer_(o, types, 1u);
    LnvDragDesc desc = lnv_drag_desc_default();
    LnvDragOutEventData end;
    uint32_t i;
    o->script = NULL;
    o->released = 0u;
    desc.offer = &offer;
    offer.size = (uint32_t)LNV_SIZE_THROUGH(LnvDataOffer, user) - 1u;
    ISO_CHECK(iso_out_start_(o, &desc, LNV_ERR_INVALID_ARGUMENT) == 0);
    offer = iso_out_offer_(o, types, 0u);
    ISO_CHECK(iso_out_start_(o, &desc, LNV_ERR_INVALID_ARGUMENT) == 0);
    offer = iso_out_offer_(o, NULL, 1u);
    ISO_CHECK(iso_out_start_(o, &desc, LNV_ERR_INVALID_ARGUMENT) == 0);
    offer = iso_out_offer_(o, types, 1u);
    offer.provide = NULL;
    ISO_CHECK(iso_out_start_(o, &desc, LNV_ERR_INVALID_ARGUMENT) == 0);
    offer = iso_out_offer_(o, types, 2u);
    ISO_CHECK(iso_out_start_(o, &desc, LNV_ERR_INVALID_ARGUMENT) == 0);
    offer = iso_out_offer_(o, bad, 1u);
    ISO_CHECK(iso_out_start_(o, &desc, LNV_ERR_INVALID_ARGUMENT) == 0);
    for (i = 0u; i <= LNV_TRANSFER_MAX_TYPES; ++i) many[i] = "a/b";
    offer = iso_out_offer_(o, many, LNV_TRANSFER_MAX_TYPES + 1u);
    ISO_CHECK(iso_out_start_(o, &desc, LNV_ERR_LIMIT_EXCEEDED) == 0);
    /* The rest is still checked, and something has to be dragged. */
    offer = iso_out_offer_(o, types, 1u);
    desc.allowed_actions = 0x80u;
    ISO_CHECK(iso_out_start_(o, &desc, LNV_ERR_INVALID_ARGUMENT) == 0);
    desc = lnv_drag_desc_default();
    desc.session = o;
    ISO_CHECK(iso_out_start_(o, &desc, LNV_ERR_INVALID_ARGUMENT) == 0);
    ISO_CHECK(o->released == 0u);
    /* A program that does not know the new fields: what is behind its structure is something else. */
    desc = lnv_drag_desc_default();
    desc.text_utf8 = "old";
    desc.offer = (const LnvDataOffer *)(uintptr_t)16u;
    desc.session = (void *)(uintptr_t)16u;
    desc.size = (uint32_t)LNV_SIZE_THROUGH(LnvDragDesc, preview_hotspot_y_dip);
    ISO_CHECK(iso_out_start_(o, &desc, LNV_OK) == 0);
    ISO_CHECK(iso_out_ended_(o, &end) && end.drag_id == o->id && !end.accepted && !end.remove_source && end.result == LNV_OK);
    return 0;
}

/* ==== While content is made ========================================================================================= */

static void iso_provide_misbehaves_(IsoOut *o)
{
    LnvDragDesc desc = lnv_drag_desc_default();
    LnvStrBuf sb;
    LnvEvent ev;
    uint64_t id = 0u;
    o->in_provide = NULL;
    desc.text_utf8 = "x";
    ISO_NOTE(!lnv_platform_poll_event(o->p, &ev) && !lnv_platform_wait_event(o->p, 0, &ev));
    ISO_NOTE(lnv_platform_start_drag(o->p, o->w[0], &desc, &id) == LNV_ERR_PRECONDITION);
    ISO_NOTE(lnv_platform_clipboard_set_text(o->p, "no") == LNV_ERR_PRECONDITION);
    lnv_strbuf_init(&sb, NULL);
    ISO_NOTE(lnv_platform_clipboard_get_text(o->p, &sb) == LNV_ERR_PRECONDITION);
    lnv_strbuf_destroy(&sb);
    lnv_platform_window_destroy(o->w[1]);
    ISO_NOTE(IsWindow((HWND)o->w[1]->surface.window));          /* later */
    /* Windows can bring another question while it looks for messages. */
    ISO_NOTE(iso_out_get_(o->data, RegisterClipboardFormatA("application/x-iso")) != S_OK && o->provided == 1u);
}

static DWORD WINAPI iso_out_other_thread_(LPVOID user)
{
    IsoOut *o = (IsoOut *)user;
    return iso_out_get_(o->data, CF_UNICODETEXT) == S_OK ? 1u : 0u;
}

static void iso_script_asks_(IsoOut *o)
{
    LnvDragDesc desc = lnv_drag_desc_default();
    LnvEvent ev;
    uint64_t id = 0u;
    DWORD got = 9u;
    HANDLE thread;
    desc.text_utf8 = "x";
    ISO_NOTE(lnv_platform_start_drag(o->p, o->w[0], &desc, &id) == LNV_ERR_BUSY && id == 0u);
    ISO_NOTE(lnv_platform_cancel_drag(o->p, o->id + 1u) == LNV_ERR_NOT_FOUND);
    ISO_NOTE(!lnv_platform_wait_event(o->p, LNV_NS_PER_SEC, &ev) || ev.type != LNV_EVENT_DRAG_OUT_COMPLETE);
    /* `provide` belongs to this thread. */
    thread = CreateThread(NULL, 0u, iso_out_other_thread_, o, 0u, NULL);
    ISO_NOTE(thread != NULL && WaitForSingleObject(thread, 20000u) == WAIT_OBJECT_0 && GetExitCodeThread(thread, &got) && got == 0u);
    if (thread != NULL) CloseHandle(thread);
    ISO_NOTE(o->provided == 0u);
    ISO_NOTE(iso_out_has_(o->data, CF_UNICODETEXT, L"a\r\nb", 10u) && o->provided == 1u);
    ISO_NOTE(iso_out_has_(o->data, RegisterClipboardFormatA("application/x-iso"), "o\0n", 3u) && o->provided == 2u);
}

static LnvPlatformWindow *iso_out_window_(LnvPlatform *p)
{
    LnvPlatformWindowDesc wd = lnv_platform_window_desc_default();
    LnvPlatformWindow *w = NULL;
    wd.flags |= LNV_PLATFORM_WINDOW_HIDDEN;
    wd.width = 200;
    wd.height = 100;
    return lnv_platform_window_create(p, &wd, &w) == LNV_OK ? w : NULL;
}

/* There was no memory for it, and the next time there is. */
static LnvResult g_iso_first_;
static LnvResult iso_out_provide_second_(void *user, const char *type, LnvStrBuf *out)
{
    const LnvResult first = g_iso_first_;
    g_iso_first_ = LNV_OK;
    return first != LNV_OK ? first : iso_out_provide_(user, type, out);
}
static void iso_script_asks_twice_(IsoOut *o)
{
    g_iso_first_ = LNV_ERR_OUT_OF_MEMORY;
    ISO_NOTE(iso_out_get_(o->data, CF_HDROP) == E_OUTOFMEMORY && g_iso_first_ == LNV_OK && o->provided == 0u);
    ISO_NOTE(iso_out_get_(o->data, CF_HDROP) == S_OK && iso_out_get_(o->data, RegisterClipboardFormatA("text/uri-list")) == S_OK);
    ISO_NOTE(o->provided == 1u);
}

static int iso_out_in_provide_(IsoOut *o)
{
    static const char *const types[] = { "text/plain", "application/x-iso" };
    static const char *const files = "text/uri-list";
    LnvDataOffer offer = iso_out_offer_(o, types, 2u);
    LnvDragDesc desc = lnv_drag_desc_default();
    LnvDragOutEventData end;
    const HWND second = (HWND)o->w[1]->surface.window;
    desc.offer = &offer;
    o->provided = 0u;
    o->in_provide = iso_provide_misbehaves_;
    o->script = iso_script_asks_;
    ISO_CHECK(iso_out_start_(o, &desc, LNV_OK) == 0);
    ISO_CHECK(iso_out_ended_(o, &end) && !IsWindow(second));
    o->w[1] = iso_out_window_(o->p);
    ISO_CHECK(o->w[1] != NULL);
    offer.types = &files;
    offer.type_count = 1u;
    offer.provide = iso_out_provide_second_;
    o->provided = 0u;
    o->in_provide = NULL;
    o->script = iso_script_asks_twice_;
    ISO_CHECK(iso_out_start_(o, &desc, LNV_OK) == 0 && iso_out_ended_(o, &end));
    return 0;
}

/* ==== Who deletes the original ====================================================================================== */

static DWORD g_iso_effect_;
static UINT g_iso_takes_;                /* the format that the other program takes; 0: none */
static bool g_iso_looks_;                /* and it does before the button is released, not afterwards, as browsers do */
static void iso_script_ends_(IsoOut *o)
{
    if (g_iso_takes_ != 0u && g_iso_looks_) ISO_NOTE(iso_out_get_(o->data, g_iso_takes_) == S_OK);
    ISO_NOTE(IDropSource_QueryContinueDrag(o->source, FALSE, 0u) == DRAGDROP_S_DROP);
    if (g_iso_takes_ != 0u && !g_iso_looks_) ISO_NOTE(iso_out_get_(o->data, g_iso_takes_) == S_OK);
    iso_script_says_(o);
    o->effect = g_iso_effect_;
}

static int iso_out_moved_(IsoOut *o)
{
    static const struct {
        DWORD effect, performed, logical;
        LnvDragAction allowed, action;
        bool remove;
    } k[] = {
        /* RFC-0040 §3.3: with files, only if both say so; iso_out_who_deletes_ has the rest. */
        { DROPEFFECT_MOVE, DROPEFFECT_MOVE, ISO_NOT_SET, 3u, LNV_DRAG_ACTION_MOVE, true },
        { DROPEFFECT_MOVE, DROPEFFECT_NONE, ISO_NOT_SET, 3u, LNV_DRAG_ACTION_MOVE, false },
        { DROPEFFECT_NONE, DROPEFFECT_MOVE, ISO_NOT_SET, 3u, LNV_DRAG_ACTION_MOVE, false },
        { DROPEFFECT_NONE, DROPEFFECT_NONE, ISO_NOT_SET, 3u, LNV_DRAG_ACTION_NONE, false },
        { DROPEFFECT_MOVE, ISO_NOT_SET, ISO_NOT_SET, 3u, LNV_DRAG_ACTION_MOVE, false },
        { DROPEFFECT_COPY, DROPEFFECT_MOVE, ISO_NOT_SET, 3u, LNV_DRAG_ACTION_MOVE, false },
        { DROPEFFECT_MOVE, DROPEFFECT_COPY, ISO_NOT_SET, 3u, LNV_DRAG_ACTION_MOVE, false },
        { DROPEFFECT_MOVE, DROPEFFECT_MOVE, DROPEFFECT_MOVE, 3u, LNV_DRAG_ACTION_MOVE, true },
        /* As measured with Explorer on Windows 11, on the same drive and from one drive to another: the original is gone already. */
        { DROPEFFECT_NONE, DROPEFFECT_MOVE, DROPEFFECT_MOVE, 3u, LNV_DRAG_ACTION_MOVE, false },
        /* The other program has moved the files itself, and says what the user sees. */
        { DROPEFFECT_NONE, DROPEFFECT_NONE, DROPEFFECT_MOVE, 3u, LNV_DRAG_ACTION_MOVE, false },
        { DROPEFFECT_COPY, DROPEFFECT_NONE, DROPEFFECT_MOVE, 3u, LNV_DRAG_ACTION_MOVE, false },
        { DROPEFFECT_NONE, ISO_NOT_SET, DROPEFFECT_COPY, 3u, LNV_DRAG_ACTION_COPY, false },
        /* Nothing was moved. */
        { DROPEFFECT_COPY, ISO_NOT_SET, ISO_NOT_SET, 3u, LNV_DRAG_ACTION_COPY, false },
        { DROPEFFECT_COPY, DROPEFFECT_COPY, DROPEFFECT_COPY, 3u, LNV_DRAG_ACTION_COPY, false },
        { DROPEFFECT_LINK, DROPEFFECT_LINK, ISO_NOT_SET, 7u, LNV_DRAG_ACTION_LINK, false },
        { DROPEFFECT_NONE, DROPEFFECT_COPY, ISO_NOT_SET, 3u, LNV_DRAG_ACTION_COPY, false },
        /* It must not be moved. A program that says so all the same does not make us delete anything. */
        { DROPEFFECT_MOVE, DROPEFFECT_MOVE, DROPEFFECT_MOVE, 1u, LNV_DRAG_ACTION_COPY, false },
        { DROPEFFECT_NONE, DROPEFFECT_MOVE, ISO_NOT_SET, 1u, LNV_DRAG_ACTION_COPY, false },
        { DROPEFFECT_MOVE | DROPEFFECT_COPY, DROPEFFECT_MOVE, ISO_NOT_SET, 3u, LNV_DRAG_ACTION_MOVE, false },
        { DROPEFFECT_LINK, DROPEFFECT_LINK, ISO_NOT_SET, 5u, LNV_DRAG_ACTION_LINK, false },
        { DROPEFFECT_NONE, ISO_NOT_SET, ISO_NOT_SET, 1u, LNV_DRAG_ACTION_NONE, false },
        /* That it scrolls says nothing about it. */
        { DROPEFFECT_MOVE | DROPEFFECT_SCROLL, DROPEFFECT_MOVE | DROPEFFECT_SCROLL, ISO_NOT_SET, 3u, LNV_DRAG_ACTION_MOVE, true },
        { DROPEFFECT_SCROLL, DROPEFFECT_SCROLL, DROPEFFECT_SCROLL, 3u, LNV_DRAG_ACTION_NONE, false },
        { DROPEFFECT_SCROLL | DROPEFFECT_COPY, ISO_NOT_SET, ISO_NOT_SET, 3u, LNV_DRAG_ACTION_COPY, false },
    };
    uint32_t i;
    LnvDragDesc desc = lnv_drag_desc_default();
    LnvDragOutEventData end;
    static const char *const paths[] = { "C:\\x" };
    desc.file_paths_utf8 = paths;
    desc.file_count = 1u;
    g_iso_takes_ = CF_HDROP;
    for (i = 0u; i < sizeof(k) / sizeof(k[0]); ++i) {
        o->script = iso_script_ends_;
        g_iso_effect_ = k[i].effect;
        o->performed = k[i].performed;
        o->logical = k[i].logical;
        desc.allowed_actions = k[i].allowed;
        ISO_CHECK(iso_out_start_(o, &desc, LNV_OK) == 0 && iso_out_ended_(o, &end));
        if (end.action != k[i].action || end.remove_source != k[i].remove || end.accepted != (k[i].action != LNV_DRAG_ACTION_NONE) ||
            end.result != LNV_OK) {
            fprintf(stderr, "case %u: action %u, remove %d, accepted %d, %s\n", (unsigned)i, (unsigned)end.action, (int)end.remove_source,
                    (int)end.accepted, lnv_result_name(end.result));
            ISO_CHECK(false);
        }
    }
    return 0;
}

/* Files are moved by the rules of the shell: both the effect that DoDragDrop returns and "Performed DropEffect" have to be "moved". WordPad
 * and its like take text, return DROPEFFECT_MOVE and tell the object nothing; then that is enough. What it tells counts all the same. */
static int iso_out_who_deletes_(IsoOut *o)
{
    static const char *const paths[] = { "C:\\x" };
    static const char *const text_types[] = { "text/plain", "text/html" }, *const list_types[] = { "text/plain", "text/uri-list" };
    static const LnvClipboardItem html = { "text/html", (const uint8_t *)"<b>h</b>", 8u };
    static const LnvClipboardItem list = { "text/uri-list", (const uint8_t *)"file:///C:/x", 12u };
    static const LnvClipboardItem links = { "text/uri-list", (const uint8_t *)"https://a.example/", 18u };
    enum { TEXT, HTML, OFFER, FILES, TEXT_AND_FILES, LIST, LINKS, OFFER_LIST, CONTENTS };
    static const DWORD effects[] = { DROPEFFECT_MOVE, DROPEFFECT_MOVE | DROPEFFECT_SCROLL, DROPEFFECT_NONE, DROPEFFECT_COPY,
                                     DROPEFFECT_MOVE | DROPEFFECT_COPY, DROPEFFECT_LINK };
    static const struct {
        DWORD performed;
        bool text, files;                /* whether the source deletes it, if DROPEFFECT_MOVE was returned */
    } told[] = {
        { ISO_NOT_SET, true, false },
        { DROPEFFECT_NONE, false, false },
        { DROPEFFECT_MOVE, true, true },
        { DROPEFFECT_MOVE | DROPEFFECT_SCROLL, true, true },
        { DROPEFFECT_COPY, false, false },
        { DROPEFFECT_MOVE | DROPEFFECT_COPY, false, false },
    };
    uint32_t c, e, t, way;
    o->script = iso_script_ends_;
    o->logical = ISO_NOT_SET;
    for (c = 0u; c < CONTENTS; ++c) {
        const bool files = c >= FILES;
        for (e = 0u; e < sizeof(effects) / sizeof(effects[0]); ++e) {
            for (t = 0u; t < sizeof(told) / sizeof(told[0]); ++t) {
                /* 1: it must not be moved; 2: nobody has asked for any of it; 3: only before the button was released */
                for (way = 0u; way < 4u; ++way) {
                    LnvDragDesc desc = lnv_drag_desc_default();
                    LnvDataOffer offer = iso_out_offer_(o, c == OFFER_LIST ? list_types : text_types, 2u);
                    LnvDragOutEventData end;
                    bool want = e < 2u && (files ? told[t].files : told[t].text);
                    if (way == 1u || (way >= 2u && told[t].performed == ISO_NOT_SET)) want = false;
                    g_iso_looks_ = way == 3u;
                    desc.allowed_actions = way == 1u ? LNV_DRAG_ACTION_COPY | LNV_DRAG_ACTION_LINK : 7u;
                    if (c == TEXT || c == TEXT_AND_FILES) desc.text_utf8 = "x";
                    if (c == FILES || c == TEXT_AND_FILES) {
                        desc.file_paths_utf8 = paths;
                        desc.file_count = 1u;
                    }
                    if (c == HTML) desc.mime_items = &html;
                    if (c == LIST) desc.mime_items = &list;
                    if (c == LINKS) desc.mime_items = &links;
                    if (desc.mime_items != NULL) desc.mime_count = 1u;
                    if (c == LINKS) desc.text_utf8 = "x";
                    if (c == OFFER || c == OFFER_LIST) desc.offer = &offer;
                    g_iso_takes_ = way == 2u ? 0u : (c == HTML ? RegisterClipboardFormatW(L"HTML Format") :
                                                     (c == FILES || c == LIST ? CF_HDROP : CF_UNICODETEXT));
                    g_iso_effect_ = effects[e];
                    o->performed = told[t].performed;
                    ISO_CHECK(iso_out_start_(o, &desc, LNV_OK) == 0 && iso_out_ended_(o, &end));
                    if (end.remove_source != want || (want && end.action != LNV_DRAG_ACTION_MOVE)) {
                        fprintf(stderr, "content %u, effect 0x%lx, told 0x%lx, way %u: action %u, remove %d\n", (unsigned)c,
                                (unsigned long)effects[e], (unsigned long)told[t].performed, (unsigned)way, (unsigned)end.action,
                                (int)end.remove_source);
                        ISO_CHECK(false);
                    }
                }
            }
        }
    }
    g_iso_takes_ = 0u;
    g_iso_looks_ = false;
    return 0;
}

static void iso_script_short_(IsoOut *o)
{
    ISO_NOTE(iso_out_get_(o->data, CF_UNICODETEXT) == S_OK);
    o->hr = DRAGDROP_S_DROP;
    o->effect = DROPEFFECT_MOVE;
    iso_out_set_(o->data, L"Performed DropEffect", 2u, 1u);     /* no DWORD */
}
/* It says something, but not where or how it should: that is not silence. */
static void iso_script_odd_(IsoOut *o)
{
    FORMATETC f = iso_out_format_(RegisterClipboardFormatW(L"Performed DropEffect"));
    STGMEDIUM m;
    memset(&m, 0, sizeof(m));
    ISO_NOTE(iso_out_get_(o->data, CF_UNICODETEXT) == S_OK);
    o->hr = DRAGDROP_S_DROP;
    o->effect = DROPEFFECT_MOVE;
    if (o->performed == 0u) {
        m.tymed = (DWORD)TYMED_ISTREAM;
        ISO_NOTE(CreateStreamOnHGlobal(NULL, TRUE, &m.pstm) == S_OK);
    } else {
        f.lindex = 0;
        m.tymed = (DWORD)TYMED_HGLOBAL;
        m.hGlobal = GlobalAlloc(GHND, 4u);
    }
    f.tymed = m.tymed;
    ISO_NOTE(IDataObject_SetData(o->data, &f, &m, TRUE) == S_OK);
}
static void iso_script_cancelled_(IsoOut *o)
{
    iso_out_set_(o->data, L"Performed DropEffect", DROPEFFECT_MOVE, 4u);
    o->effect = DROPEFFECT_MOVE;                                /* it is not to be looked at */
}
static void iso_script_fails_(IsoOut *o)
{
    iso_script_cancelled_(o);
    o->hr = E_UNEXPECTED;
}

static int iso_out_not_moved_(IsoOut *o)
{
    LnvDragDesc desc = lnv_drag_desc_default();
    LnvDragOutEventData end;
    desc.text_utf8 = "x";
    desc.allowed_actions = LNV_DRAG_ACTION_MOVE;
    o->script = iso_script_short_;
    ISO_CHECK(iso_out_start_(o, &desc, LNV_OK) == 0 && iso_out_ended_(o, &end));
    ISO_CHECK(end.accepted && end.action == LNV_DRAG_ACTION_MOVE && !end.remove_source);
    o->script = iso_script_odd_;
    for (o->performed = 0u; o->performed < 2u; ++o->performed) {
        ISO_CHECK(iso_out_start_(o, &desc, LNV_OK) == 0 && iso_out_ended_(o, &end));
        ISO_CHECK(end.accepted && end.action == LNV_DRAG_ACTION_MOVE && !end.remove_source);
    }
    o->performed = ISO_NOT_SET;
    o->script = iso_script_cancelled_;
    ISO_CHECK(iso_out_start_(o, &desc, LNV_OK) == 0 && iso_out_ended_(o, &end));
    ISO_CHECK(!end.accepted && end.action == LNV_DRAG_ACTION_NONE && !end.remove_source && end.result == LNV_OK);
    o->script = iso_script_fails_;
    ISO_CHECK(iso_out_start_(o, &desc, LNV_OK) == 0 && iso_out_ended_(o, &end));
    ISO_CHECK(!end.accepted && end.action == LNV_DRAG_ACTION_NONE && !end.remove_source && end.result == LNV_ERR_IO);
    return 0;
}

/* ==== Files that are made late ====================================================================================== */

static HRESULT g_iso_release_;                                  /* what the source has said when the button was released */
static DWORD g_iso_feedback_;                                   /* what the target would do at last */
static uint32_t g_iso_asks_[2];                                 /* how often the files are asked for, before and after the release */
static bool g_iso_list_asks_;                                   /* in the format of the browsers */
static void iso_script_files_(IsoOut *o)
{
    const UINT id = g_iso_list_asks_ ? RegisterClipboardFormatA("text/uri-list") : CF_HDROP;
    uint32_t i;
    ISO_NOTE(IDropSource_QueryContinueDrag(o->source, FALSE, MK_LBUTTON) == S_OK);
    ISO_NOTE(IDropSource_GiveFeedback(o->source, 7u) == DRAGDROP_S_USEDEFAULTCURSORS);
    for (i = 0u; i < g_iso_asks_[0]; ++i) ISO_NOTE(iso_out_get_(o->data, id) == S_OK);
    ISO_NOTE(strstr(o->asked, "make") == NULL);                 /* the pointer only comes past */
    ISO_NOTE(IDropSource_GiveFeedback(o->source, g_iso_feedback_) == DRAGDROP_S_USEDEFAULTCURSORS);
    g_iso_release_ = IDropSource_QueryContinueDrag(o->source, FALSE, 0u);
    o->hr = g_iso_release_;
    if (g_iso_release_ != DRAGDROP_S_DROP) return;
    for (i = 0u; i < g_iso_asks_[1]; ++i) ISO_NOTE(iso_out_get_(o->data, id) == (o->makes == LNV_OK ? S_OK : E_FAIL));
    if ((g_iso_feedback_ & ~DROPEFFECT_SCROLL) != 0u) o->effect = DROPEFFECT_COPY;
}

static void iso_script_files_escape_(IsoOut *o)
{
    ISO_NOTE(iso_out_get_(o->data, CF_HDROP) == S_OK);
    ISO_NOTE(IDropSource_GiveFeedback(o->source, DROPEFFECT_COPY) == DRAGDROP_S_USEDEFAULTCURSORS);
    ISO_NOTE(IDropSource_QueryContinueDrag(o->source, TRUE, MK_LBUTTON) == DRAGDROP_S_CANCEL);
}

static void iso_script_text_only_(IsoOut *o)
{
    ISO_NOTE(iso_out_get_(o->data, CF_UNICODETEXT) == S_OK);
    ISO_NOTE(IDropSource_GiveFeedback(o->source, DROPEFFECT_COPY) == DRAGDROP_S_USEDEFAULTCURSORS);
    ISO_NOTE(IDropSource_QueryContinueDrag(o->source, FALSE, 0u) == DRAGDROP_S_DROP);
    o->hr = DRAGDROP_S_DROP;
    o->effect = DROPEFFECT_COPY;
}

/* Everything that must not be done while the files are made. */
static void iso_make_misbehaves_(IsoOut *o)
{
    LnvDragDesc desc = lnv_drag_desc_default();
    LnvEvent ev;
    uint64_t id = 0u;
    const LnvPlatformWindow *w = o->w[1];
    if (strstr(o->asked, "make") == NULL) return;
    desc.text_utf8 = "x";
    ISO_NOTE(!lnv_platform_poll_event(o->p, &ev) && !lnv_platform_wait_event(o->p, 0, &ev));
    ISO_NOTE(lnv_platform_start_drag(o->p, o->w[0], &desc, &id) == LNV_ERR_PRECONDITION);
    ISO_NOTE(lnv_platform_clipboard_set_text(o->p, "no") == LNV_ERR_PRECONDITION);
    ISO_NOTE(iso_out_get_(o->data, CF_HDROP) == DV_E_FORMATETC);
    lnv_platform_window_destroy(o->w[1]);
    ISO_NOTE(IsWindow((HWND)w->surface.window));
}

static int iso_out_files_(IsoOut *o)
{
    static const char *const types[] = { "text/uri-list", "text/plain" };
    static const struct {
        uint32_t before, after;                                 /* the questions */
        DWORD feedback;
        LnvResult makes;
        bool list;
        const char *asked;
        HRESULT release;
        LnvDragAction action;
        LnvResult result;
    } k[] = {
        /* As Explorer does it. */
        { 4u, 7u, DROPEFFECT_COPY | DROPEFFECT_SCROLL, LNV_OK, false, "text/uri-list;make;", DRAGDROP_S_DROP, LNV_DRAG_ACTION_COPY, LNV_OK },
        { 1u, 0u, DROPEFFECT_MOVE, LNV_OK, true, "text/uri-list;make;", DRAGDROP_S_DROP, LNV_DRAG_ACTION_COPY, LNV_OK },
        /* Who asks only when it was dropped. */
        { 0u, 3u, DROPEFFECT_COPY, LNV_OK, false, "text/uri-list;make;", DRAGDROP_S_DROP, LNV_DRAG_ACTION_COPY, LNV_OK },
        { 0u, 0u, DROPEFFECT_COPY, LNV_OK, false, "", DRAGDROP_S_DROP, LNV_DRAG_ACTION_COPY, LNV_OK },
        /* It was dropped where nobody wants it. */
        { 2u, 0u, DROPEFFECT_NONE, LNV_OK, false, "text/uri-list;", DRAGDROP_S_DROP, LNV_DRAG_ACTION_NONE, LNV_OK },
        { 2u, 0u, DROPEFFECT_SCROLL, LNV_OK, false, "text/uri-list;", DRAGDROP_S_DROP, LNV_DRAG_ACTION_NONE, LNV_OK },
        /* It cannot make them. */
        { 1u, 0u, DROPEFFECT_COPY, LNV_ERR_IO, false, "text/uri-list;make;", DRAGDROP_S_CANCEL, LNV_DRAG_ACTION_NONE, LNV_ERR_IO },
        { 0u, 2u, DROPEFFECT_COPY, LNV_ERR_OUT_OF_MEMORY, false, "text/uri-list;make;", DRAGDROP_S_DROP, LNV_DRAG_ACTION_NONE,
          LNV_ERR_OUT_OF_MEMORY },
    };
    LnvDataOffer offer = iso_out_offer_(o, types, 2u);
    LnvDragDesc desc = lnv_drag_desc_default();
    LnvDragOutEventData end;
    uint32_t i;
    offer.make_files = iso_out_make_files_;
    desc.offer = &offer;
    desc.allowed_actions = LNV_DRAG_ACTION_COPY | LNV_DRAG_ACTION_MOVE;
    o->released = 0u;
    for (i = 0u; i < sizeof(k) / sizeof(k[0]); ++i) {
        o->script = iso_script_files_;
        o->asked[0] = '\0';
        o->makes = k[i].makes;
        g_iso_asks_[0] = k[i].before;
        g_iso_asks_[1] = k[i].after;
        g_iso_feedback_ = k[i].feedback;
        g_iso_list_asks_ = k[i].list;
        ISO_CHECK(iso_out_start_(o, &desc, LNV_OK) == 0 && iso_out_ended_(o, &end));
        if (strcmp(o->asked, k[i].asked) != 0 || g_iso_release_ != k[i].release || end.action != k[i].action || end.result != k[i].result ||
            end.accepted != (k[i].action != LNV_DRAG_ACTION_NONE) || end.remove_source || end.dropped != (k[i].result == LNV_OK)) {
            fprintf(stderr, "case %u: '%s', 0x%08lx, action %u, dropped %d, %s\n", (unsigned)i, o->asked, (unsigned long)g_iso_release_,
                    (unsigned)end.action, (int)end.dropped, lnv_result_name(end.result));
            ISO_CHECK(false);
        }
        ISO_CHECK(o->released == i + 1u);
    }
    o->makes = LNV_OK;
    o->asked[0] = '\0';
    o->script = iso_script_files_escape_;
    ISO_CHECK(iso_out_start_(o, &desc, LNV_OK) == 0 && iso_out_ended_(o, &end) && !end.dropped && strcmp(o->asked, "text/uri-list;") == 0);
    o->asked[0] = '\0';
    o->script = iso_script_text_only_;
    ISO_CHECK(iso_out_start_(o, &desc, LNV_OK) == 0 && iso_out_ended_(o, &end) && end.accepted && strcmp(o->asked, "text/plain;") == 0);

    /* Before the release and after it. */
    for (i = 0u; i < 2u; ++i) {
        const HWND second = (HWND)o->w[1]->surface.window;
        o->script = iso_script_files_;
        o->asked[0] = '\0';
        o->in_provide = iso_make_misbehaves_;
        g_iso_asks_[0] = i == 0u ? 1u : 0u;
        g_iso_asks_[1] = 1u;
        g_iso_feedback_ = DROPEFFECT_COPY;
        g_iso_list_asks_ = false;
        ISO_CHECK(iso_out_start_(o, &desc, LNV_OK) == 0 && iso_out_ended_(o, &end) && end.accepted && !IsWindow(second));
        ISO_CHECK(strcmp(o->asked, "text/uri-list;make;") == 0);
        o->in_provide = NULL;
        o->w[1] = iso_out_window_(o->p);
        ISO_CHECK(o->w[1] != NULL);
    }

    /* A program from before that: what is behind its structure is something else. */
    offer.size = (uint32_t)LNV_SIZE_THROUGH(LnvDataOffer, user);
    offer.make_files = (LnvResult (*)(void *))(uintptr_t)16u;
    o->asked[0] = '\0';
    ISO_CHECK(iso_out_start_(o, &desc, LNV_OK) == 0 && iso_out_ended_(o, &end) && end.accepted && strcmp(o->asked, "text/uri-list;") == 0);
    return 0;
}

static POINTL iso_out_at_(const LnvPlatformWindow *w, LONG x, LONG y)
{
    POINT c = { 0, 0 };
    POINTL pt;
    (void)ClientToScreen((HWND)w->surface.window, &c);
    pt.x = c.x + x;
    pt.y = c.y + y;
    return pt;
}

/* ==== Where it was released ========================================================================================= */

static bool g_iso_moves_on_;
static void iso_script_release_(IsoOut *o)
{
    ISO_NOTE(IDropSource_QueryContinueDrag(o->source, FALSE, MK_LBUTTON) == S_OK);
    ISO_NOTE(IDropSource_QueryContinueDrag(o->source, FALSE, 0u) == DRAGDROP_S_DROP);
    if (g_iso_moves_on_) g_iso_mouse_.x = g_iso_mouse_.y = 9000;     /* while the other program copies files */
    o->hr = DRAGDROP_S_DROP;
}

static bool iso_near_(float a, float b) { return a - b < 0.6f && b - a < 0.6f; }

static int iso_out_where_(IsoOut *o)
{
    LnvDragDesc desc = lnv_drag_desc_default();
    LnvDragOutEventData end;
    const float scale = lnv_platform_window_content_scale(o->w[0]);
    POINTL pt;
    desc.text_utf8 = "x";
    ISO_CHECK(lnv_platform_window_set_position(o->w[0], 50, 60) == LNV_OK && lnv_platform_window_set_position(o->w[1], 700, 60) == LNV_OK);
    o->script = iso_script_release_;
    g_iso_moves_on_ = true;
    /* Over nothing, left of and above the window that it comes from. */
    pt = iso_out_at_(o->w[0], (LONG)(-20.0f * scale), (LONG)(-40.0f * scale));
    g_iso_mouse_.x = pt.x;
    g_iso_mouse_.y = pt.y;
    ISO_CHECK(iso_out_start_(o, &desc, LNV_OK) == 0 && iso_out_ended_(o, &end));
    ISO_CHECK(end.dropped && end.outside && !end.accepted && end.result == LNV_OK && iso_near_(end.x, -20.0f) && iso_near_(end.y, -40.0f));
    /* Over the other one, which does not want it. */
    pt = iso_out_at_(o->w[1], 5, 5);
    g_iso_mouse_.x = pt.x;
    g_iso_mouse_.y = pt.y;
    ISO_CHECK(iso_out_start_(o, &desc, LNV_OK) == 0 && iso_out_ended_(o, &end));
    ISO_CHECK(end.dropped && !end.outside && !end.accepted && end.x > 200.0f);
    g_iso_no_mouse_ = true;
    ISO_CHECK(iso_out_start_(o, &desc, LNV_OK) == 0 && iso_out_ended_(o, &end));
    ISO_CHECK(end.dropped && !end.outside && isnan(end.x) && isnan(end.y));
    g_iso_no_mouse_ = false;
    o->script = NULL;                                           /* cancelled */
    ISO_CHECK(iso_out_start_(o, &desc, LNV_OK) == 0 && iso_out_ended_(o, &end) && !end.dropped && !end.outside);
    /* KI-1222: non-finite and out-of-LONG-range coordinates must not trigger float-cast-overflow UB. */
    {
        bool ours = true;
        g_iso_window_at_calls_ = 0u;
        ISO_CHECK(!lnv_win32_window_covered_(o->w[0], lnv_vec2(NAN, 0.0f), &ours) && !ours);
        ours = true;
        ISO_CHECK(!lnv_win32_window_covered_(o->w[0], lnv_vec2(0.0f, INFINITY), &ours) && !ours);
        ours = true;
        ISO_CHECK(!lnv_win32_window_covered_(o->w[0], lnv_vec2(-INFINITY, NAN), &ours) && !ours);
        ISO_CHECK(g_iso_window_at_calls_ == 0u);
        ISO_CHECK(lnv_platform_window_set_position(o->w[0], -100, -100) == LNV_OK);
        g_iso_window_at_calls_ = 0u;
        ours = true;
        ISO_CHECK(!lnv_win32_window_covered_(o->w[0], lnv_vec2(1e20f, 1e20f), &ours) && !ours);
        ISO_CHECK(g_iso_window_at_calls_ == 1u && g_iso_window_at_x_ > 0 && g_iso_window_at_y_ > 0);
        ISO_CHECK(lnv_platform_window_set_position(o->w[0], 50, 60) == LNV_OK);
        g_iso_window_at_calls_ = 0u;
        ours = true;
        ISO_CHECK(!lnv_win32_window_covered_(o->w[0], lnv_vec2(-1e20f, -1e20f), &ours) && !ours);
        ISO_CHECK(g_iso_window_at_calls_ == 1u && g_iso_window_at_x_ < 0 && g_iso_window_at_y_ < 0);
    }
    return 0;
}

/* ==== Another program is dragging something ========================================================================= */

static void iso_script_busy_(IsoOut *o) { o->hr = E_FAIL; }
static void iso_script_fails_late_(IsoOut *o)
{
    ISO_NOTE(o->w[0]->pointer_buttons_down != 0u);              /* until Windows calls back it can still say no */
    ISO_NOTE(IDropSource_QueryContinueDrag(o->source, FALSE, MK_LBUTTON) == S_OK);
    ISO_NOTE(o->w[0]->pointer_buttons_down == 0u);
    ISO_NOTE(IDropSource_GiveFeedback(o->source, DROPEFFECT_NONE) == DRAGDROP_S_USEDEFAULTCURSORS);
    o->hr = E_FAIL;
}
static void iso_script_feedback_first_(IsoOut *o)
{
    ISO_NOTE(IDropSource_GiveFeedback(o->source, 7u) == DRAGDROP_S_USEDEFAULTCURSORS && o->w[0]->pointer_buttons_down == 0u);
    o->hr = E_FAIL;
}

/* The user has let go or given up, and then the other program goes wrong: that was a drag. */
static void iso_script_fails_at_last_(IsoOut *o)
{
    ISO_NOTE(IDropSource_QueryContinueDrag(o->source, FALSE, 0u) == DRAGDROP_S_DROP);
    o->hr = E_FAIL;
}
static void iso_script_fails_after_escape_(IsoOut *o)
{
    ISO_NOTE(IDropSource_QueryContinueDrag(o->source, TRUE, MK_LBUTTON) == DRAGDROP_S_CANCEL);
    o->hr = E_FAIL;
}

/* How many events of each kind are waiting. */
static void iso_out_count_(IsoOut *o, uint32_t *cancels, uint32_t *ends, LnvResult *result)
{
    LnvEvent ev;
    *cancels = *ends = 0u;
    while (lnv_platform_poll_event(o->p, &ev)) {
        if (ev.type == LNV_EVENT_POINTER_CANCEL) ++*cancels;
        if (ev.type != LNV_EVENT_DRAG_OUT_COMPLETE) continue;
        ++*ends;
        *result = ev.u.drag_out.result;
    }
}

static int iso_out_busy_(IsoOut *o)
{
    static const char *const types[] = { "text/plain" };
    LnvDataOffer offer = iso_out_offer_(o, types, 1u);
    LnvDragDesc desc = lnv_drag_desc_default();
    MSG msg;
    const HWND hwnd = (HWND)o->w[0]->surface.window;
    uint32_t cancels, ends;
    LnvResult result = LNV_OK;
    int i;
    for (i = 0; i < 3; ++i) {
        uint64_t id = 7u;
        const uint32_t drags = o->drags;
        desc = lnv_drag_desc_default();
        desc.text_utf8 = "x";                                   /* a program from before the offers */
        if (i == 1) desc.offer = &offer;
        if (i == 2) desc.session = o;
        o->released = 0u;
        o->id = 1u;
        while (PeekMessageW(&msg, hwnd, WM_MOUSEFIRST, WM_MOUSELAST, PM_REMOVE)) {}
        /* Nobody hears anything of it, and the pointer still belongs to the window. */
        o->w[0]->pointer_buttons_down = LNV_BUTTON_MASK(LNV_BUTTON_LEFT);
        o->w[0]->drag_suppressed_buttons = 0u;
        o->script = iso_script_busy_;
        ISO_CHECK(lnv_platform_start_drag(o->p, o->w[0], &desc, &id) == LNV_ERR_BUSY && id == 0u && o->drags == drags + 1u);
        ISO_CHECK(o->released == 0u && o->w[0]->pointer_buttons_down != 0u && o->w[0]->drag_suppressed_buttons == 0u);
        ISO_CHECK(!PeekMessageW(&msg, hwnd, WM_MOUSEFIRST, WM_MOUSELAST, PM_REMOVE));
        iso_out_count_(o, &cancels, &ends, &result);
        ISO_CHECK(cancels == 0u && ends == 0u);
        /* It has begun: then it has an end. */
        o->script = i == 0 ? iso_script_feedback_first_ : iso_script_fails_late_;
        ISO_CHECK(iso_out_start_(o, &desc, LNV_OK) == 0);
        iso_out_count_(o, &cancels, &ends, &result);
        ISO_CHECK(cancels == 1u && ends == 1u && result == LNV_ERR_IO && o->released == (i == 1 ? 1u : 0u));
        o->script = i == 0 ? iso_script_fails_at_last_ : iso_script_fails_after_escape_;
        ISO_CHECK(iso_out_start_(o, &desc, LNV_OK) == 0);
        iso_out_count_(o, &cancels, &ends, &result);
        ISO_CHECK(ends == 1u && result == LNV_ERR_IO);
        /* Also if it is over before Windows has called back. */
        o->w[0]->pointer_buttons_down = LNV_BUTTON_MASK(LNV_BUTTON_LEFT);
        o->script = NULL;
        ISO_CHECK(iso_out_start_(o, &desc, LNV_OK) == 0);
        iso_out_count_(o, &cancels, &ends, &result);
        ISO_CHECK(cancels == 1u && ends == 1u && result == LNV_OK);
        while (PeekMessageW(&msg, hwnd, WM_MOUSEFIRST, WM_MOUSELAST, PM_REMOVE)) {}
        o->w[0]->drag_suppressed_buttons = 0u;
    }
    return 0;
}

/* ==== Over our own windows ========================================================================================== */

static void iso_out_on_drop_(void *user, const LnvDropInput *in, LnvDropReply *out)
{
    IsoOut *o = (IsoOut *)user;
    o->last = *in;
    if (in->phase == LNV_DROP_PHASE_OVER) o->overs++;
    if (in->phase == LNV_DROP_PHASE_LEAVE) o->leaves++;
    if (in->phase == LNV_DROP_PHASE_DROP) o->drops++;
    if (o->during != NULL) o->during(o, in);
    out->action = o->answer;
}

static char g_iso_session_[4];

/* Out of the first window, into the second, back, and dropped in the first. */
static void iso_script_home_(IsoOut *o)
{
    DWORD effect = o->allowed;
    const POINTL a = iso_out_at_(o->w[0], 10, 10), b = iso_out_at_(o->w[1], 20, 30);
    ISO_NOTE(IDropSource_QueryContinueDrag(o->source, FALSE, MK_LBUTTON) == S_OK);
    ISO_NOTE(IDropTarget_DragEnter(o->t[1], o->data, MK_LBUTTON, b, &effect) == S_OK && effect == DROPEFFECT_MOVE);
    ISO_NOTE(o->last.session == (void *)g_iso_session_ && o->last.window_id == lnv_platform_window_id(o->w[1]));
    ISO_NOTE(o->last.allowed == (LNV_DRAG_ACTION_COPY | LNV_DRAG_ACTION_MOVE));   /* also for files: the content is here */
    ISO_NOTE(o->last.type_count == 2u && strcmp(o->last.types[0], "text/uri-list") == 0 && strcmp(o->last.types[1], "text/plain") == 0);
    effect = o->allowed;
    ISO_NOTE(IDropTarget_DragOver(o->t[1], MK_LBUTTON | MK_SHIFT, b, &effect) == S_OK && effect == DROPEFFECT_MOVE);
    ISO_NOTE(o->last.session == (void *)g_iso_session_ && o->last.mods == LNV_MOD_SHIFT);
    ISO_NOTE(IDropSource_GiveFeedback(o->source, effect) == DRAGDROP_S_USEDEFAULTCURSORS);
    ISO_NOTE(IDropTarget_DragLeave(o->t[1]) == S_OK && o->leaves == 1u && o->last.session == (void *)g_iso_session_);
    effect = o->allowed;
    ISO_NOTE(IDropTarget_DragEnter(o->t[0], o->data, MK_LBUTTON, a, &effect) == S_OK && effect == DROPEFFECT_MOVE);
    ISO_NOTE(IDropSource_QueryContinueDrag(o->source, FALSE, 0u) == DRAGDROP_S_DROP);
    effect = o->allowed;
    ISO_NOTE(IDropTarget_Drop(o->t[0], o->data, 0u, a, &effect) == S_OK && effect == DROPEFFECT_MOVE);
    ISO_NOTE(o->drops == 1u && o->last.phase == LNV_DROP_PHASE_DROP && o->last.session == (void *)g_iso_session_);
    ISO_NOTE(o->last.result == LNV_OK && o->last.data == NULL && o->last.data_size == 0u && o->last.file_count == 0u);
    ISO_NOTE(o->provided == 0u);                                /* nobody has to make it for that */
    o->hr = DRAGDROP_S_DROP;
    o->effect = effect;
}

/* Something else is dragged over us while our own drag runs. There is one mouse, but who knows. */
static void iso_script_stranger_(IsoOut *o)
{
    DWORD effect = DROPEFFECT_COPY;
    const POINTL a = iso_out_at_(o->w[0], 10, 10);
    IDataObject *other = NULL;
    ISO_NOTE(lnv_platform_clipboard_set_text(o->p, "other") == LNV_OK);
    ISO_NOTE(OleGetClipboard(&other) == S_OK && other != NULL);  /* an object of Windows */
    if (other == NULL) return;
    o->overs = 0u;
    ISO_NOTE(IDropTarget_DragEnter(o->t[0], other, MK_LBUTTON, a, &effect) == S_OK && effect == DROPEFFECT_COPY);
    ISO_NOTE(o->overs == 1u && o->last.session == NULL);
    ISO_NOTE(IDropTarget_DragLeave(o->t[0]) == S_OK && o->last.session == NULL);
    IDataObject_Release(other);
}

static void iso_script_old_(IsoOut *o)
{
    DWORD effect = o->allowed;
    const POINTL a = iso_out_at_(o->w[0], 10, 10);
    ISO_NOTE(IDropTarget_DragEnter(o->t[0], o->data, MK_LBUTTON, a, &effect) == S_OK && effect == DROPEFFECT_COPY);
    ISO_NOTE(o->last.session == NULL && o->last.type_count == 1u);
    effect = o->allowed;
    ISO_NOTE(IDropTarget_Drop(o->t[0], o->data, 0u, a, &effect) == S_OK && effect == DROPEFFECT_COPY);
    ISO_NOTE(o->last.data_size == 5u && o->drops == 1u);
    o->hr = DRAGDROP_S_DROP;
    o->effect = effect;
}

static void iso_out_cancels_(IsoOut *o, const LnvDropInput *in)
{
    if (in->phase == LNV_DROP_PHASE_OVER) ISO_NOTE(lnv_platform_cancel_drag(o->p, o->id) == LNV_OK);
}

static void iso_script_cancel_(IsoOut *o)
{
    DWORD effect = o->allowed;
    ISO_NOTE(IDropSource_QueryContinueDrag(o->source, FALSE, MK_LBUTTON) == S_OK);
    ISO_NOTE(IDropTarget_DragEnter(o->t[0], o->data, MK_LBUTTON, iso_out_at_(o->w[0], 1, 1), &effect) == S_OK);
    ISO_NOTE(IDropSource_QueryContinueDrag(o->source, FALSE, MK_LBUTTON) == DRAGDROP_S_CANCEL);
    ISO_NOTE(IDropTarget_DragLeave(o->t[0]) == S_OK);
}

static void iso_out_closes_(IsoOut *o, const LnvDropInput *in)
{
    if (in->phase == LNV_DROP_PHASE_OVER && o->overs == 1u) lnv_platform_window_destroy(o->w[0]);
}

static int iso_out_home_(IsoOut *o)
{
    static const char *const types[] = { "text/uri-list", "text/plain" };
    LnvDataOffer offer = iso_out_offer_(o, types, 2u);
    LnvDragDesc desc = lnv_drag_desc_default();
    LnvDragOutEventData end;
    ISO_CHECK(lnv_platform_set_drop_handler(o->p, iso_out_on_drop_, o) == LNV_OK);
    o->t[0] = (IDropTarget *)lnv_win32_drop_target_for_test_(o->w[0]);
    o->t[1] = (IDropTarget *)lnv_win32_drop_target_for_test_(o->w[1]);
    ISO_CHECK(o->t[0] != NULL && o->t[1] != NULL);
    desc.allowed_actions = LNV_DRAG_ACTION_COPY | LNV_DRAG_ACTION_MOVE;
    desc.offer = &offer;
    desc.session = g_iso_session_;
    o->script = iso_script_home_;
    o->answer = LNV_DRAG_ACTION_MOVE;
    o->provided = o->released = o->overs = o->leaves = o->drops = 0u;
    ISO_CHECK(iso_out_start_(o, &desc, LNV_OK) == 0);
    ISO_CHECK(iso_out_ended_(o, &end) && end.accepted && end.action == LNV_DRAG_ACTION_MOVE && o->released == 1u);
    o->script = iso_script_stranger_;
    o->answer = LNV_DRAG_ACTION_COPY;
    ISO_CHECK(iso_out_start_(o, &desc, LNV_OK) == 0 && iso_out_ended_(o, &end) && !end.accepted);

    /* Without a session it is a drag like any other. */
    desc = lnv_drag_desc_default();
    desc.text_utf8 = "plain";
    o->script = iso_script_old_;
    o->drops = 0u;
    ISO_CHECK(iso_out_start_(o, &desc, LNV_OK) == 0);
    ISO_CHECK(iso_out_ended_(o, &end) && end.accepted && end.action == LNV_DRAG_ACTION_COPY && !end.remove_source);

    /* Cancelled by the program, in a handler; and because the window is closed from which it comes. */
    o->during = iso_out_cancels_;
    o->script = iso_script_cancel_;
    ISO_CHECK(iso_out_start_(o, &desc, LNV_OK) == 0 && iso_out_ended_(o, &end) && !end.accepted && end.result == LNV_OK);
    o->during = iso_out_closes_;
    o->overs = 0u;
    ISO_CHECK(iso_out_start_(o, &desc, LNV_OK) == 0 && iso_out_ended_(o, &end) && !end.accepted && end.result == LNV_OK);
    o->during = NULL;
    o->w[0] = iso_out_window_(o->p);
    ISO_CHECK(o->w[0] != NULL && lnv_platform_set_drop_handler(o->p, NULL, NULL) == LNV_OK);
    return 0;
}

/* Our window moves what no other program may move: Windows hears one action that is allowed, and the arrow stays for no longer than that. */
static void iso_script_own_moves_(IsoOut *o)
{
    DWORD effect = o->allowed;
    const POINTL b = iso_out_at_(o->w[1], 20, 30);
    ISO_NOTE(o->allowed == (DROPEFFECT_COPY | DROPEFFECT_LINK));
    ISO_NOTE(IDropSource_QueryContinueDrag(o->source, FALSE, MK_LBUTTON) == S_OK);
    ISO_NOTE(IDropTarget_DragEnter(o->t[1], o->data, MK_LBUTTON, b, &effect) == S_OK && effect == DROPEFFECT_COPY);
    ISO_NOTE(IDropSource_GiveFeedback(o->source, effect) == S_OK);
    ISO_NOTE(IDropTarget_DragLeave(o->t[1]) == S_OK && IDropSource_GiveFeedback(o->source, DROPEFFECT_COPY) == DRAGDROP_S_USEDEFAULTCURSORS);
    effect = o->allowed;
    ISO_NOTE(IDropTarget_DragEnter(o->t[1], o->data, MK_LBUTTON, b, &effect) == S_OK);
    effect = o->allowed;
    ISO_NOTE(IDropTarget_DragOver(o->t[1], MK_LBUTTON, b, &effect) == S_OK && effect == DROPEFFECT_COPY);
    ISO_NOTE(IDropSource_QueryContinueDrag(o->source, FALSE, 0u) == DRAGDROP_S_DROP);
    effect = o->allowed;
    ISO_NOTE(IDropTarget_Drop(o->t[1], o->data, 0u, b, &effect) == S_OK && effect == DROPEFFECT_COPY);
    o->hr = DRAGDROP_S_DROP;
    o->effect = effect;
}

static void iso_out_closes_other_(IsoOut *o, const LnvDropInput *in)
{
    if (in->phase == LNV_DROP_PHASE_OVER) lnv_platform_window_destroy(o->w[1]);
}

static void iso_script_own_moves_closed_(IsoOut *o)
{
    DWORD effect = o->allowed;
    IDropTarget *t = o->t[1];
    IDropTarget_AddRef(t);
    ISO_NOTE(IDropTarget_DragEnter(t, o->data, MK_LBUTTON, iso_out_at_(o->w[1], 20, 30), &effect) == S_OK);
    ISO_NOTE(IDropTarget_DragLeave(t) == S_OK);
    ISO_NOTE(IDropSource_GiveFeedback(o->source, DROPEFFECT_COPY) == DRAGDROP_S_USEDEFAULTCURSORS);     /* another program copies it */
    IDropTarget_Release(t);
}

static int iso_out_own_moves_(IsoOut *o)
{
    static const char *const types[] = { "text/plain" };
    LnvDataOffer offer = iso_out_offer_(o, types, 1u);
    LnvDragDesc desc = lnv_drag_desc_default();
    LnvDragOutEventData end;
    ISO_CHECK(lnv_platform_set_drop_handler(o->p, iso_out_on_drop_, o) == LNV_OK);
    o->t[1] = (IDropTarget *)lnv_win32_drop_target_for_test_(o->w[1]);
    desc.allowed_actions = LNV_DRAG_ACTION_COPY | LNV_DRAG_ACTION_LINK;
    desc.offer = &offer;
    desc.session = g_iso_session_;
    o->answer = LNV_DRAG_ACTION_MOVE;
    o->script = iso_script_own_moves_;
    ISO_CHECK(iso_out_start_(o, &desc, LNV_OK) == 0);
    ISO_CHECK(iso_out_ended_(o, &end) && end.accepted && end.action == LNV_DRAG_ACTION_COPY && !end.remove_source);
    o->script = iso_script_own_moves_closed_;
    o->during = iso_out_closes_other_;
    ISO_CHECK(iso_out_start_(o, &desc, LNV_OK) == 0 && iso_out_ended_(o, &end) && !end.accepted);
    o->during = NULL;
    o->w[1] = iso_out_window_(o->p);
    ISO_CHECK(o->w[1] != NULL && lnv_platform_set_drop_handler(o->p, NULL, NULL) == LNV_OK);
    return 0;
}

/* ==== Without memory ================================================================================================ */

static int iso_out_without_memory_(IsoOut *o, LnvTrackingAllocator *tr)
{
    static const char *const types[] = { "text/plain", "application/x-iso" };
    static const char *const files[] = { "C:/one", "C:/two" };
    LnvDataOffer offer = iso_out_offer_(o, types, 2u);
    LnvDragDesc desc = lnv_drag_desc_default();
    LnvDragOutEventData end;
    LnvClipboardItem item;
    LnvAllocStats before, after;
    LnvResult r = LNV_ERR_OUT_OF_MEMORY;
    uint8_t pixels[16];
    LnvPlatformIcon icon;
    int n, failed = 0;
    memset(&item, 0, sizeof(item));
    memset(pixels, 1, sizeof(pixels));
    memset(&icon, 0, sizeof(icon));
    icon.width = icon.height = 2u;
    icon.rgba8 = pixels;
    item.mime_type = "application/x-other";
    item.data = pixels;
    item.size = 3u;
    desc.file_paths_utf8 = files;
    desc.file_count = 2u;
    desc.mime_items = &item;
    desc.mime_count = 1u;
    desc.preview_icon = &icon;
    desc.offer = &offer;
    desc.session = o;
    o->script = NULL;
    o->released = 0u;
    for (n = 0; n < 40 && r != LNV_OK; ++n) {
        lnv_tracking_allocator_stats(tr, &before);
        lnv_tracking_allocator_fail_after(tr, n);
        o->id = 0u;
        r = lnv_platform_start_drag(o->p, o->w[0], &desc, &o->id);
        lnv_tracking_allocator_fail_after(tr, -1);
        lnv_tracking_allocator_stats(tr, &after);
        if (r == LNV_OK) break;
        ISO_CHECK(r == LNV_ERR_OUT_OF_MEMORY && o->id == 0u && o->released == 0u && after.live_bytes == before.live_bytes);
        ++failed;
    }
    ISO_CHECK(r == LNV_OK && failed >= 8 && o->released == 1u && iso_out_ended_(o, &end));
    return 0;
}

/* ==== Frames while Windows holds the thread ========================================================================= */

static uint32_t g_iso_lives_;
static bool g_iso_live_cancels_;
static void iso_out_live_(void *user, LnvPlatform *p, uint32_t window_id)
{
    IsoOut *o = (IsoOut *)user;
    LnvEvent ev;
    LnvDragDesc desc = lnv_drag_desc_default();
    uint64_t id = 0u;
    const int64_t t = lnv_time_now_ns();
    g_iso_lives_++;
    ISO_NOTE(p == o->p && window_id == lnv_platform_window_id(o->w[0]));
    ISO_NOTE(!lnv_platform_in_callback_(p));                    /* everything is allowed in here, as during a resize */
    while (lnv_platform_poll_event(p, &ev)) {}
    ISO_NOTE(!lnv_platform_wait_event(p, 2000 * LNV_NS_PER_MS, &ev) && lnv_time_now_ns() - t < 1000 * LNV_NS_PER_MS);
    desc.text_utf8 = "x";
    ISO_NOTE(lnv_platform_start_drag(p, o->w[0], &desc, &id) == LNV_ERR_BUSY);
    if (g_iso_live_cancels_) ISO_NOTE(lnv_platform_cancel_drag(p, o->id) == LNV_OK);
}

static uint32_t iso_lives_since_(uint32_t *before)
{
    const uint32_t n = g_iso_lives_ - *before;
    *before = g_iso_lives_;
    return n;
}

static void iso_script_frames_(IsoOut *o)
{
    const POINTL pt = iso_out_at_(o->w[1], 10, 10);
    DWORD effect = o->allowed;
    uint32_t n = g_iso_lives_, all = g_iso_lives_, i;
    const int64_t from = lnv_time_now_ns();
    ISO_NOTE(IDropSource_QueryContinueDrag(o->source, FALSE, MK_LBUTTON) == S_OK && iso_lives_since_(&n) == 1u);
    Sleep(6);
    ISO_NOTE(IDropSource_GiveFeedback(o->source, DROPEFFECT_NONE) == DRAGDROP_S_USEDEFAULTCURSORS && iso_lives_since_(&n) == 1u);
    Sleep(6);
    ISO_NOTE(IDropTarget_DragEnter(o->t[1], o->data, MK_LBUTTON, pt, &effect) == S_OK);
    n = g_iso_lives_;
    Sleep(6);
    ISO_NOTE(IDropTarget_DragOver(o->t[1], MK_LBUTTON, pt, &effect) == S_OK && iso_lives_since_(&n) == 1u);
    ISO_NOTE(IDropTarget_DragLeave(o->t[1]) == S_OK);
    for (i = 0u; i < 2000u; ++i) (void)IDropSource_GiveFeedback(o->source, DROPEFFECT_NONE);     /* not each time */
    ISO_NOTE((int64_t)(g_iso_lives_ - all) <= (lnv_time_now_ns() - from) / (4 * LNV_NS_PER_MS) + 1);
    Sleep(6);
    n = g_iso_lives_;
    ISO_NOTE(IDropSource_QueryContinueDrag(o->source, FALSE, 0u) == DRAGDROP_S_DROP && iso_lives_since_(&n) == 0u);
    ISO_NOTE(IDropSource_QueryContinueDrag(o->source, TRUE, MK_LBUTTON) == DRAGDROP_S_CANCEL && iso_lives_since_(&n) == 0u);
    g_iso_live_cancels_ = true;                                 /* the program ends it in there: now, not with the next question */
    ISO_NOTE(IDropSource_QueryContinueDrag(o->source, FALSE, MK_LBUTTON) == DRAGDROP_S_CANCEL && iso_lives_since_(&n) == 1u);
    g_iso_live_cancels_ = false;
}

/* The mouse rests, and Windows only hands out the messages of the thread. How many there were in 300 ms. */
static uint32_t iso_out_pump_(void)
{
    const uint32_t n = g_iso_lives_;
    const int64_t until = lnv_time_now_ns() + 300 * LNV_NS_PER_MS;
    MSG msg;
    while (lnv_time_now_ns() < until) {
        (void)MsgWaitForMultipleObjects(0u, NULL, FALSE, 20u, QS_ALLINPUT);
        while (PeekMessageW(&msg, NULL, 0u, 0u, PM_REMOVE)) (void)DispatchMessageW(&msg);
    }
    return g_iso_lives_ - n;
}

/* COM can bring a question from another thread. No frame is drawn there, and the application is not asked. */
static DWORD WINAPI iso_out_other_source_(LPVOID user)
{
    IsoOut *o = (IsoOut *)user;
    const uint32_t n = g_iso_lives_;
    Sleep(6);
    if (IDropSource_QueryContinueDrag(o->source, FALSE, MK_LBUTTON) != S_OK) return 1u;
    if (IDropSource_GiveFeedback(o->source, DROPEFFECT_COPY) != DRAGDROP_S_USEDEFAULTCURSORS || g_iso_lives_ != n) return 2u;
    return IDropSource_QueryContinueDrag(o->source, FALSE, 0u) == DRAGDROP_S_DROP ? 0u : 3u;
}

static void iso_script_rests_(IsoOut *o)
{
    DWORD got = 9u;
    HANDLE thread = CreateThread(NULL, 0u, iso_out_other_source_, o, 0u, NULL);
    ISO_NOTE(thread != NULL && WaitForSingleObject(thread, 20000u) == WAIT_OBJECT_0 && GetExitCodeThread(thread, &got) && got == 0u);
    if (thread != NULL) CloseHandle(thread);
    ISO_NOTE(GetPropW((HWND)o->w[0]->surface.window, L"Lunivect.Drag") != NULL);
    ISO_NOTE(iso_out_pump_() >= 6u);                            /* every 15.6 ms on an idle computer */
}
/* The application looks for messages while it makes content or answers: no frame in the middle of that. */
static void iso_out_pumps_(IsoOut *o)
{
    LNV_UNUSED(o);
    ISO_NOTE(iso_out_pump_() == 0u);
}
static void iso_out_pumps_over_(IsoOut *o, const LnvDropInput *in)
{
    LNV_UNUSED(in);
    iso_out_pumps_(o);
}
static void iso_script_pumps_(IsoOut *o)
{
    DWORD effect = o->allowed;
    ISO_NOTE(iso_out_get_(o->data, CF_UNICODETEXT) == S_OK);
    o->during = iso_out_pumps_over_;
    ISO_NOTE(IDropTarget_DragEnter(o->t[1], o->data, MK_LBUTTON, iso_out_at_(o->w[1], 10, 10), &effect) == S_OK);
    o->during = NULL;
    ISO_NOTE(IDropTarget_DragLeave(o->t[1]) == S_OK);
}

static void iso_script_rests_old_(IsoOut *o)
{
    LNV_UNUSED(o);
    ISO_NOTE(iso_out_pump_() == 0u);
}

static void iso_script_no_frames_(IsoOut *o)
{
    const uint32_t n = g_iso_lives_;
    int i;
    for (i = 0; i < 3; ++i) {
        ISO_NOTE(IDropSource_QueryContinueDrag(o->source, FALSE, MK_LBUTTON) == S_OK);
        ISO_NOTE(IDropSource_GiveFeedback(o->source, DROPEFFECT_NONE) == DRAGDROP_S_USEDEFAULTCURSORS);
        Sleep(6);
    }
    ISO_NOTE(g_iso_lives_ == n);
}

static int iso_out_frames_(IsoOut *o)
{
    static const char *const types[] = { "text/plain" };
    LnvDragDesc desc = lnv_drag_desc_default();
    LnvDataOffer offer = iso_out_offer_(o, types, 1u);
    LnvDragOutEventData end;
    MSG msg;
    const HWND hwnd = (HWND)o->w[0]->surface.window;
    uint32_t i;
    ISO_CHECK(lnv_platform_set_drop_handler(o->p, iso_out_on_drop_, o) == LNV_OK);
    o->t[1] = (IDropTarget *)lnv_win32_drop_target_for_test_(o->w[1]);
    ISO_CHECK(lnv_platform_set_live_resize_callback(o->p, iso_out_live_, o) == LNV_OK);
    desc.text_utf8 = "x";
    o->script = iso_script_no_frames_;                          /* it does not know that this can happen */
    ISO_CHECK(iso_out_start_(o, &desc, LNV_OK) == 0 && iso_out_ended_(o, &end));
    o->script = iso_script_frames_;
    desc.session = o;
    ISO_CHECK(iso_out_start_(o, &desc, LNV_OK) == 0 && iso_out_ended_(o, &end));
    desc.session = NULL;
    desc.offer = &offer;
    ISO_CHECK(iso_out_start_(o, &desc, LNV_OK) == 0 && iso_out_ended_(o, &end) && end.result == LNV_OK && !end.accepted);
    o->script = iso_script_rests_;
    ISO_CHECK(iso_out_start_(o, &desc, LNV_OK) == 0 && iso_out_ended_(o, &end));
    ISO_CHECK(GetPropW(hwnd, L"Lunivect.Drag") == NULL && iso_out_pump_() == 0u);
    desc.text_utf8 = NULL;
    o->provided = 0u;
    o->in_provide = iso_out_pumps_;
    o->script = iso_script_pumps_;
    ISO_CHECK(iso_out_start_(o, &desc, LNV_OK) == 0 && iso_out_ended_(o, &end) && o->provided == 1u);
    o->in_provide = NULL;
    desc.text_utf8 = "x";
    desc.offer = NULL;
    o->script = iso_script_rests_old_;
    ISO_CHECK(iso_out_start_(o, &desc, LNV_OK) == 0 && iso_out_ended_(o, &end));
    desc.offer = &offer;
    ISO_CHECK(lnv_platform_set_live_resize_callback(o->p, NULL, NULL) == LNV_OK && lnv_platform_set_drop_handler(o->p, NULL, NULL) == LNV_OK);
    o->script = iso_script_no_frames_;
    ISO_CHECK(iso_out_start_(o, &desc, LNV_OK) == 0 && iso_out_ended_(o, &end));

    /* DoDragDrop follows the mouse, and takes away the messages about the buttons that are released during it. */
    o->script = NULL;
    o->w[0]->last_pointer_type = LNV_POINTER_TOUCH;
    ISO_CHECK(iso_out_start_(o, &desc, LNV_ERR_UNSUPPORTED) == 0);
    desc.offer = NULL;
    ISO_CHECK(iso_out_start_(o, &desc, LNV_OK) == 0 && iso_out_ended_(o, &end));                 /* as before */
    desc.session = o;
    o->w[0]->last_pointer_type = LNV_POINTER_PEN;
    ISO_CHECK(iso_out_start_(o, &desc, LNV_ERR_UNSUPPORTED) == 0);
    o->w[0]->last_pointer_type = LNV_POINTER_MOUSE;
    for (i = 0u; i < 3u; ++i) {
        static const UINT up[3] = { WM_LBUTTONUP, WM_RBUTTONUP, WM_MBUTTONUP };
        const LnvPointerButton button = i == 0u ? LNV_BUTTON_LEFT : (i == 1u ? LNV_BUTTON_RIGHT : LNV_BUTTON_MIDDLE);
        while (PeekMessageW(&msg, hwnd, WM_MOUSEFIRST, WM_MOUSELAST, PM_REMOVE)) {}
        o->w[0]->pointer_buttons_down = LNV_BUTTON_MASK(button);
        ISO_CHECK(iso_out_start_(o, &desc, LNV_OK) == 0);
        ISO_CHECK(PeekMessageW(&msg, hwnd, WM_MOUSEFIRST, WM_MOUSELAST, PM_REMOVE) && msg.message == up[i]);
        ISO_CHECK(!PeekMessageW(&msg, hwnd, WM_MOUSEFIRST, WM_MOUSELAST, PM_REMOVE));
        o->w[0]->pointer_buttons_down = 0u;
        ISO_CHECK(iso_out_ended_(o, &end));
    }
    return 0;
}

static int iso_out_many_(IsoOut *o)
{
    static char names[LNV_TRANSFER_MAX_TYPES][24];
    const char *types[LNV_TRANSFER_MAX_TYPES];
    LnvDragDesc desc = lnv_drag_desc_default();
    LnvDataOffer offer;
    LnvDragOutEventData end;
    uint32_t i;
    for (i = 0u; i < LNV_TRANSFER_MAX_TYPES; ++i) {
        (void)snprintf(names[i], sizeof(names[i]), "application/x-iso-%u", (unsigned)i);
        types[i] = names[i];
    }
    offer = iso_out_offer_(o, types, LNV_TRANSFER_MAX_TYPES);
    desc.offer = &offer;
    o->script = NULL;
    ISO_CHECK(iso_out_start_(o, &desc, LNV_OK) == 0 && iso_out_ended_(o, &end));
    return 0;
}

/* ==== Somebody keeps the object, also when the platform is gone ===================================================== */

static IDropSource *g_iso_kept_source_;
static void iso_script_keeps_(IsoOut *o)
{
    ISO_NOTE(iso_out_get_(o->data, CF_HDROP) == S_OK);
    IDataObject_AddRef(o->data);
    IDropSource_AddRef(o->source);
    g_iso_kept_ = o->data;
    g_iso_kept_source_ = o->source;
}

static int iso_out_kept_(IsoOut *o)
{
    static const char *const types[] = { "text/uri-list", "application/x-iso" };
    LnvDataOffer offer = iso_out_offer_(o, types, 2u);
    LnvDragDesc desc = lnv_drag_desc_default();
    LnvDragOutEventData end;
    offer.make_files = iso_out_make_files_;
    desc.offer = &offer;
    desc.text_utf8 = "text";
    o->script = iso_script_keeps_;
    o->asked[0] = '\0';
    ISO_CHECK(iso_out_start_(o, &desc, LNV_OK) == 0 && iso_out_ended_(o, &end));
    ISO_CHECK(iso_out_late_(o, g_iso_kept_) && strcmp(o->asked, "text/uri-list;") == 0);
    return 0;
}

/* ==== KI-1224: COM-only STA thread without prior OleInitialize ======================================================= */

static void iso_script_ole_ready_(IsoOut *o)
{
    HRESULT probe = OleInitialize(NULL);
    LNV_UNUSED(o);
    if (SUCCEEDED(probe)) OleUninitialize();
    /* S_FALSE proves lnv_win32_start_drag_ called OleInitialize on this COM-only STA thread. */
    ISO_NOTE(probe == S_FALSE);
}

static int iso_out_ole_sta_(void)
{
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvPlatformDesc pd = lnv_platform_desc_default();
    LnvPlatformWindowDesc wd = lnv_platform_window_desc_default();
    LnvDragDesc desc = lnv_drag_desc_default();
    LnvDragOutEventData end;
    IsoOut local;
    APTTYPE apt = APTTYPE_CURRENT;
    APTTYPEQUALIFIER qual = APTTYPEQUALIFIER_NONE;
    HRESULT probe;
    uint32_t sdl_ole = 0u;
    memset(&local, 0, sizeof(local));
    g_iso_out_ = &local;
    /* Start with COM STA initialized, OLE uninitialized (cOleInits == 0). */
    ISO_CHECK(CoInitializeEx(NULL, COINIT_APARTMENTTHREADED) == S_OK);
    ISO_CHECK(CoGetApartmentType(&apt, &qual) == S_OK && (apt == APTTYPE_STA || apt == APTTYPE_MAINSTA));
    probe = OleInitialize(NULL);
    if (SUCCEEDED(probe)) OleUninitialize();
    ISO_CHECK(probe == S_OK);
    pd.backend = LNV_PLATFORM_BACKEND_SDL3;
    ISO_CHECK(lnv_context_create(&cd, &ctx) == LNV_OK && lnv_platform_create(ctx, &pd, &local.p) == LNV_OK);
    /* Unwind SDL3's own OleInitialize (simulating WIN_VideoInit's OleInitialize failing or external STA host). */
    while (sdl_ole < 8u) {
        probe = OleInitialize(NULL);
        if (SUCCEEDED(probe)) OleUninitialize();
        if (probe == S_OK) break;
        OleUninitialize();
        sdl_ole++;
    }
    ISO_CHECK(CoGetApartmentType(&apt, &qual) == S_OK && (apt == APTTYPE_STA || apt == APTTYPE_MAINSTA));
    probe = OleInitialize(NULL);
    if (SUCCEEDED(probe)) OleUninitialize();
    ISO_CHECK(probe == S_OK);
    local.p->win32_drag_for_test = &iso_out_windows_;
    wd.flags |= LNV_PLATFORM_WINDOW_HIDDEN;
    wd.width = 64;
    wd.height = 64;
    ISO_CHECK(lnv_platform_window_create(local.p, &wd, &local.w[0]) == LNV_OK);
    desc.text_utf8 = "ole-sta";
    local.script = iso_script_ole_ready_;
    ISO_CHECK(iso_out_start_(&local, &desc, LNV_OK) == 0 && iso_out_ended_(&local, &end));
    /* OleUninitialize must restore this thread's OLE refcount back to 0 on exit. */
    probe = OleInitialize(NULL);
    if (SUCCEEDED(probe)) OleUninitialize();
    ISO_CHECK(probe == S_OK);
    while (sdl_ole-- > 0u) ISO_CHECK(SUCCEEDED(OleInitialize(NULL)));
    lnv_platform_window_destroy(local.w[0]);
    lnv_platform_destroy(local.p);
    lnv_context_destroy(ctx);
    CoUninitialize();
    g_iso_out_ = NULL;
    return 0;
}

/* ==== The suite ===================================================================================================== */

static int iso_out_suite_(void)
{
    wchar_t desktop[256];
    HWINSTA ws = NULL;
    HDESK desk = NULL;
    LnvTrackingAllocator tr;
    LnvAllocStats left;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvPlatformDesc pd = lnv_platform_desc_default();
    IsoOut o;
    int rc;
    if (!iso_enter_private_winsta_(desktop, &ws, &desk)) return 2;
    ISO_CHECK(iso_assert_not_winsta0_());
    ISO_CHECK(OleInitialize(NULL) == S_OK);
    ISO_CHECK(lnv_tracking_allocator_init(&tr, lnv_default_allocator()) == LNV_OK);
    cd.allocator = &tr.iface;
    pd.backend = LNV_PLATFORM_BACKEND_SDL3;
    pd.app_name = "Lunivect isolated drags";
    memset(&o, 0, sizeof(o));
    g_iso_out_ = &o;
    ISO_CHECK(lnv_context_create(&cd, &ctx) == LNV_OK && lnv_platform_create(ctx, &pd, &o.p) == LNV_OK);
    o.p->win32_drag_for_test = &iso_out_windows_;
    o.w[0] = iso_out_window_(o.p);
    o.w[1] = iso_out_window_(o.p);
    ISO_CHECK(o.w[0] != NULL && o.w[1] != NULL);
    rc = iso_out_refused_(&o);
    if (rc == 0) rc = iso_out_content_(&o);
    if (rc == 0) rc = iso_out_in_provide_(&o);
    if (rc == 0) rc = iso_out_moved_(&o);
    if (rc == 0) rc = iso_out_who_deletes_(&o);
    if (rc == 0) rc = iso_out_not_moved_(&o);
    if (rc == 0) rc = iso_out_without_memory_(&o, &tr);
    if (rc == 0) rc = iso_out_home_(&o);
    if (rc == 0) rc = iso_out_own_moves_(&o);
    if (rc == 0) rc = iso_out_frames_(&o);
    if (rc == 0) rc = iso_out_many_(&o);
    if (rc == 0) rc = iso_out_files_(&o);
    if (rc == 0) rc = iso_out_where_(&o);
    if (rc == 0) rc = iso_out_busy_(&o);
    if (rc == 0) rc = iso_out_kept_(&o);
    ISO_CHECK(rc == 0 && g_iso_out_bad_ == 0);
    lnv_platform_window_destroy(o.w[1]);
    lnv_platform_window_destroy(o.w[0]);
    lnv_platform_destroy(o.p);
    lnv_context_destroy(ctx);
    ISO_CHECK(iso_out_late_(&o, g_iso_kept_) && IDropSource_QueryContinueDrag(g_iso_kept_source_, FALSE, 0u) == DRAGDROP_S_DROP);
    ISO_CHECK(IDropSource_GiveFeedback(g_iso_kept_source_, 7u) == DRAGDROP_S_USEDEFAULTCURSORS);
    ISO_CHECK(IDropSource_QueryContinueDrag(g_iso_kept_source_, FALSE, MK_LBUTTON) == S_OK);
    ISO_CHECK(IDropSource_Release(g_iso_kept_source_) == 1u && IDataObject_Release(g_iso_kept_) == 0u);
    lnv_tracking_allocator_stats(&tr, &left);
    ISO_CHECK(left.live_bytes == 0u);
    lnv_tracking_allocator_destroy(&tr);
    OleUninitialize();
    ISO_CHECK(iso_out_ole_sta_() == 0);
    return 0;
}

bool iso_run_out_(const char *mode, int *out_rc)
{
    if (strcmp(mode, "--suite-out") != 0) return false;
    *out_rc = iso_out_suite_();
    return true;
}

#endif /* _WIN32 */
