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
    char asked[256];                     /* for which types */
    void (*in_provide)(struct IsoOut *o);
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
    ISO_NOTE(o->provided == 5u + 1u);                           /* the list goes into two formats */
    ISO_NOTE(strcmp(o->asked, "text/plain;text/html;application/x-iso;application/x-nothing;text/uri-list;text/uri-list;") == 0);
    /* What goes wrong can go well the next time. */
    ISO_NOTE(iso_out_get_(o->data, id_half) != S_OK && iso_out_get_(o->data, id_half) != S_OK && o->provided == 8u);
    ISO_NOTE(iso_out_get_(o->data, id_big) != S_OK && o->provided == 9u);
    ISO_NOTE(iso_out_get_(o->data, CF_DIB) == DV_E_FORMATETC && o->provided == 9u);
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
    ISO_CHECK(iso_out_get_(kept, CF_UNICODETEXT) != S_OK && o->provided == 9u);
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
    offer.size -= 1u;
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

static int iso_out_in_provide_(IsoOut *o)
{
    static const char *const types[] = { "text/plain", "application/x-iso" };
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
    return 0;
}

/* ==== Who deletes the original ====================================================================================== */

static DWORD g_iso_effect_;
static void iso_script_ends_(IsoOut *o)
{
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
        /* RFC-0040 §3.3: only if both say so. */
        { DROPEFFECT_MOVE, DROPEFFECT_MOVE, ISO_NOT_SET, 3u, LNV_DRAG_ACTION_MOVE, true },
        { DROPEFFECT_MOVE, DROPEFFECT_NONE, ISO_NOT_SET, 3u, LNV_DRAG_ACTION_MOVE, false },
        { DROPEFFECT_NONE, DROPEFFECT_MOVE, ISO_NOT_SET, 3u, LNV_DRAG_ACTION_MOVE, false },
        { DROPEFFECT_NONE, DROPEFFECT_NONE, ISO_NOT_SET, 3u, LNV_DRAG_ACTION_NONE, false },
        { DROPEFFECT_MOVE, ISO_NOT_SET, ISO_NOT_SET, 3u, LNV_DRAG_ACTION_MOVE, false },
        { DROPEFFECT_COPY, DROPEFFECT_MOVE, ISO_NOT_SET, 3u, LNV_DRAG_ACTION_MOVE, false },
        { DROPEFFECT_MOVE, DROPEFFECT_COPY, ISO_NOT_SET, 3u, LNV_DRAG_ACTION_MOVE, false },
        { DROPEFFECT_MOVE, DROPEFFECT_MOVE, DROPEFFECT_MOVE, 3u, LNV_DRAG_ACTION_MOVE, true },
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
    };
    uint32_t i;
    LnvDragDesc desc = lnv_drag_desc_default();
    LnvDragOutEventData end;
    desc.text_utf8 = "x";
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

static void iso_script_short_(IsoOut *o)
{
    o->hr = DRAGDROP_S_DROP;
    o->effect = DROPEFFECT_MOVE;
    iso_out_set_(o->data, L"Performed DropEffect", 2u, 1u);     /* no DWORD */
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
    o->script = iso_script_cancelled_;
    ISO_CHECK(iso_out_start_(o, &desc, LNV_OK) == 0 && iso_out_ended_(o, &end));
    ISO_CHECK(!end.accepted && end.action == LNV_DRAG_ACTION_NONE && !end.remove_source && end.result == LNV_OK);
    o->script = iso_script_fails_;
    ISO_CHECK(iso_out_start_(o, &desc, LNV_OK) == 0 && iso_out_ended_(o, &end));
    ISO_CHECK(!end.accepted && end.action == LNV_DRAG_ACTION_NONE && !end.remove_source && end.result == LNV_ERR_IO);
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

static POINTL iso_out_at_(const LnvPlatformWindow *w, LONG x, LONG y)
{
    POINT c = { 0, 0 };
    POINTL pt;
    (void)ClientToScreen((HWND)w->surface.window, &c);
    pt.x = c.x + x;
    pt.y = c.y + y;
    return pt;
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
    o.p->win32_do_drag_for_test = iso_out_drag_;
    o.w[0] = iso_out_window_(o.p);
    o.w[1] = iso_out_window_(o.p);
    ISO_CHECK(o.w[0] != NULL && o.w[1] != NULL);
    rc = iso_out_refused_(&o);
    if (rc == 0) rc = iso_out_content_(&o);
    if (rc == 0) rc = iso_out_in_provide_(&o);
    if (rc == 0) rc = iso_out_moved_(&o);
    if (rc == 0) rc = iso_out_not_moved_(&o);
    if (rc == 0) rc = iso_out_without_memory_(&o, &tr);
    if (rc == 0) rc = iso_out_home_(&o);
    ISO_CHECK(rc == 0 && g_iso_out_bad_ == 0);
    lnv_platform_window_destroy(o.w[1]);
    lnv_platform_window_destroy(o.w[0]);
    lnv_platform_destroy(o.p);
    lnv_context_destroy(ctx);
    lnv_tracking_allocator_stats(&tr, &left);
    ISO_CHECK(left.live_bytes == 0u);
    lnv_tracking_allocator_destroy(&tr);
    OleUninitialize();
    return 0;
}

bool iso_run_out_(const char *mode, int *out_rc)
{
    if (strcmp(mode, "--suite-out") != 0) return false;
    *out_rc = iso_out_suite_();
    return true;
}

#endif /* _WIN32 */
