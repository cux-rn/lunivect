/*
 * Isolated Windows tests: drags of other programs over our windows (RFC-0040 §6). Runs in a window station of its own, see
 * win32_clip_iso_helper.c. Nothing is dragged and no mouse is moved: the tests call the IDropTarget of a window as OLE does, with an
 * IDataObject that is also from here and can lie.
 * SPDX-License-Identifier: MIT
 */
#if !defined(_WIN32)
typedef int lnv_iso_drops_empty_;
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

/* ==== The content of another program ================================================================================ */

typedef struct IsoItem {
    UINT format;
    const void *bytes;
    size_t size;
    uint32_t lie;
} IsoItem;

#define ISO_LIE_FAILS     1u             /* GetData fails */
#define ISO_LIE_NOTHING   2u             /* it succeeds without anything */
#define ISO_LIE_TYMED     3u             /* it gives a stream instead of memory */
#define ISO_LIE_ASPECT    4u             /* it lists it as an icon */
#define ISO_LIE_STREAM    5u             /* it lists it as a stream */
#define ISO_LIE_DEVICE    6u             /* it lists it for a device, which the caller has to free */
#define ISO_LIE_BIG       7u             /* 64 MiB and one more byte */

#define ISO_SILENT 9999u

typedef struct IsoData {
    IDataObject iface;                   /* first */
    LONG refs;
    const IsoItem *items;
    uint32_t count;
    bool endless, no_list, deaf;         /* deaf: it does not want to know what has become of its content */
    uint32_t gets;
    DWORD performed, logical;            /* what the target has said; ISO_SILENT: nothing */
    IDropTarget *second;                 /* somebody drags something else while we fetch */
    LnvPlatformWindow *closes;           /* the application closes this one while we fetch */
    LnvPlatform *p;
} IsoData;

typedef struct IsoEnum {
    IEnumFORMATETC iface;                /* first */
    LONG refs;
    IsoData *from;
    uint32_t at;
} IsoEnum;

static LONG g_iso_enums_;                /* that nobody has released */

/* A program can want to know when its content is not needed any more: then ReleaseStgMedium leaves the memory to this one. */
typedef struct IsoMedium {
    IUnknown iface;                      /* first */
    HGLOBAL mem;
} IsoMedium;

static LONG g_iso_media_;                /* that nobody has released */

static HRESULT STDMETHODCALLTYPE iso_me_qi_(IUnknown *self, REFIID riid, void **ppv)
{
    LNV_UNUSED(self);
    LNV_UNUSED(riid);
    *ppv = NULL;
    return E_NOINTERFACE;
}
static ULONG STDMETHODCALLTYPE iso_me_addref_(IUnknown *self)
{
    LNV_UNUSED(self);
    return 2u;
}
static ULONG STDMETHODCALLTYPE iso_me_release_(IUnknown *self)
{
    IsoMedium *m = (IsoMedium *)self;
    (void)GlobalFree(m->mem);
    free(m);
    g_iso_media_--;
    return 0u;
}
static IUnknownVtbl g_iso_medium_vtbl_ = { iso_me_qi_, iso_me_addref_, iso_me_release_ };

static HRESULT STDMETHODCALLTYPE iso_en_qi_(IEnumFORMATETC *self, REFIID riid, void **ppv)
{
    LNV_UNUSED(self);
    LNV_UNUSED(riid);
    *ppv = NULL;
    return E_NOINTERFACE;
}
static ULONG STDMETHODCALLTYPE iso_en_addref_(IEnumFORMATETC *self)
{
    return (ULONG)++((IsoEnum *)self)->refs;
}
static ULONG STDMETHODCALLTYPE iso_en_release_(IEnumFORMATETC *self)
{
    IsoEnum *e = (IsoEnum *)self;
    const LONG left = --e->refs;
    if (left == 0) {
        free(e);
        g_iso_enums_--;
    }
    return (ULONG)left;
}
static HRESULT STDMETHODCALLTYPE iso_en_next_(IEnumFORMATETC *self, ULONG n, FORMATETC *out, ULONG *got)
{
    IsoEnum *e = (IsoEnum *)self;
    const IsoItem *it;
    if (got != NULL) *got = 0u;
    if (n != 1u || out == NULL) return E_INVALIDARG;
    if (e->from->endless) it = &e->from->items[0];
    else if (e->at < e->from->count) it = &e->from->items[e->at];
    else return S_FALSE;
    e->at++;
    memset(out, 0, sizeof(*out));
    out->cfFormat = (CLIPFORMAT)it->format;
    out->dwAspect = it->lie == ISO_LIE_ASPECT ? (DWORD)DVASPECT_ICON : (DWORD)DVASPECT_CONTENT;
    out->lindex = -1;
    out->tymed = it->lie == ISO_LIE_STREAM ? (DWORD)TYMED_ISTREAM : (DWORD)TYMED_HGLOBAL;
    if (it->lie == ISO_LIE_DEVICE) out->ptd = (DVTARGETDEVICE *)CoTaskMemAlloc(64u);
    if (got != NULL) *got = 1u;
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE iso_en_skip_(IEnumFORMATETC *self, ULONG n)
{
    LNV_UNUSED(self);
    LNV_UNUSED(n);
    return E_NOTIMPL;
}
static HRESULT STDMETHODCALLTYPE iso_en_reset_(IEnumFORMATETC *self)
{
    LNV_UNUSED(self);
    return E_NOTIMPL;
}
static HRESULT STDMETHODCALLTYPE iso_en_clone_(IEnumFORMATETC *self, IEnumFORMATETC **out)
{
    LNV_UNUSED(self);
    *out = NULL;
    return E_NOTIMPL;
}
static IEnumFORMATETCVtbl g_iso_enum_vtbl_ = {
    iso_en_qi_, iso_en_addref_, iso_en_release_, iso_en_next_, iso_en_skip_, iso_en_reset_, iso_en_clone_
};

static HRESULT STDMETHODCALLTYPE iso_do_qi_(IDataObject *self, REFIID riid, void **ppv)
{
    LNV_UNUSED(self);
    LNV_UNUSED(riid);
    *ppv = NULL;
    return E_NOINTERFACE;
}
static ULONG STDMETHODCALLTYPE iso_do_addref_(IDataObject *self)
{
    return (ULONG)++((IsoData *)self)->refs;
}
static ULONG STDMETHODCALLTYPE iso_do_release_(IDataObject *self)
{
    return (ULONG)--((IsoData *)self)->refs;       /* it lives on the stack */
}
static HRESULT STDMETHODCALLTYPE iso_do_get_(IDataObject *self, FORMATETC *f, STGMEDIUM *m)
{
    IsoData *d = (IsoData *)self;
    uint32_t i;
    memset(m, 0, sizeof(*m));
    for (i = 0u; i < d->count && d->items[i].format != f->cfFormat; ++i) {}
    if (i == d->count) return DV_E_FORMATETC;                   /* Windows looks for a picture of the drag */
    d->gets++;
    if (d->closes != NULL) lnv_platform_window_destroy(d->closes);
    d->closes = NULL;
    if (d->second != NULL) {
        DWORD effect = DROPEFFECT_COPY;
        POINTL pt = { 5, 5 };
        if (IDropTarget_DragEnter(d->second, self, MK_LBUTTON, pt, &effect) != S_OK || effect != DROPEFFECT_NONE) d->gets = 1000u;
        effect = DROPEFFECT_COPY;
        if (IDropTarget_DragOver(d->second, MK_LBUTTON, pt, &effect) != S_OK || effect != DROPEFFECT_NONE) d->gets = 1000u;
        if (IDropTarget_Drop(d->second, self, MK_LBUTTON, pt, &effect) != S_OK || effect != DROPEFFECT_NONE) d->gets = 1000u;
        if (IDropTarget_DragLeave(d->second) != S_OK) d->gets = 1000u;
    }
    if (f->tymed != (DWORD)TYMED_HGLOBAL || f->lindex != -1 || f->dwAspect != (DWORD)DVASPECT_CONTENT || f->ptd != NULL) return DV_E_FORMATETC;
    for (i = 0u; i < d->count; ++i) {
        const IsoItem *it = &d->items[i];
        const size_t size = it->lie == ISO_LIE_BIG ? (size_t)LNV_CLIPBOARD_MAX_BYTES + 1u : it->size;
        void *mem;
        if (it->format != f->cfFormat) continue;
        if (it->lie == ISO_LIE_FAILS) return E_FAIL;
        if (it->lie == ISO_LIE_TYMED) {
            m->tymed = (DWORD)TYMED_ISTREAM;
            return CreateStreamOnHGlobal(NULL, TRUE, &m->pstm);
        }
        m->tymed = (DWORD)TYMED_HGLOBAL;
        if (it->lie == ISO_LIE_NOTHING) return S_OK;
        m->hGlobal = GlobalAlloc(GHND, size);
        mem = m->hGlobal != NULL && size > 0u ? GlobalLock(m->hGlobal) : NULL;
        if (mem != NULL) {
            if (it->lie == ISO_LIE_BIG) memset(mem, 'b', size);
            else memcpy(mem, it->bytes, size);
            GlobalUnlock(m->hGlobal);
        }
        if (m->hGlobal != NULL && i % 2u == 0u) {               /* the others belong to whoever has asked */
            IsoMedium *own = (IsoMedium *)malloc(sizeof(*own));
            if (own == NULL) return E_OUTOFMEMORY;
            own->iface.lpVtbl = &g_iso_medium_vtbl_;
            own->mem = m->hGlobal;
            m->pUnkForRelease = &own->iface;
            g_iso_media_++;
        }
        return m->hGlobal != NULL ? S_OK : E_OUTOFMEMORY;
    }
    return DV_E_FORMATETC;
}
static HRESULT STDMETHODCALLTYPE iso_do_get_here_(IDataObject *self, FORMATETC *f, STGMEDIUM *m)
{
    LNV_UNUSED(self);
    LNV_UNUSED(f);
    LNV_UNUSED(m);
    return E_NOTIMPL;
}
static HRESULT STDMETHODCALLTYPE iso_do_query_(IDataObject *self, FORMATETC *f)
{
    LNV_UNUSED(self);
    LNV_UNUSED(f);
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE iso_do_canonical_(IDataObject *self, FORMATETC *in, FORMATETC *out)
{
    LNV_UNUSED(self);
    LNV_UNUSED(in);
    out->ptd = NULL;
    return E_NOTIMPL;
}
static HRESULT STDMETHODCALLTYPE iso_do_set_(IDataObject *self, FORMATETC *f, STGMEDIUM *m, BOOL release)
{
    IsoData *d = (IsoData *)self;
    const DWORD *value;
    if (d->deaf) return E_NOTIMPL;
    if (!release || f->tymed != (DWORD)TYMED_HGLOBAL || f->dwAspect != (DWORD)DVASPECT_CONTENT || f->lindex != -1 ||
        m->tymed != (DWORD)TYMED_HGLOBAL || GlobalSize(m->hGlobal) < sizeof(DWORD)) {
        return E_INVALIDARG;
    }
    value = (const DWORD *)GlobalLock(m->hGlobal);
    if (f->cfFormat == (CLIPFORMAT)RegisterClipboardFormatW(L"Performed DropEffect")) d->performed = *value;
    if (f->cfFormat == (CLIPFORMAT)RegisterClipboardFormatW(L"Logical Performed DropEffect")) d->logical = *value;
    GlobalUnlock(m->hGlobal);
    ReleaseStgMedium(m);
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE iso_do_enum_(IDataObject *self, DWORD dir, IEnumFORMATETC **out)
{
    IsoData *d = (IsoData *)self;
    IsoEnum *e;
    *out = NULL;
    if (dir != (DWORD)DATADIR_GET || d->no_list) return E_NOTIMPL;
    e = (IsoEnum *)calloc(1u, sizeof(*e));
    if (e == NULL) return E_OUTOFMEMORY;
    e->iface.lpVtbl = &g_iso_enum_vtbl_;
    e->refs = 1;
    e->from = d;
    g_iso_enums_++;
    *out = &e->iface;
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE iso_do_advise_(IDataObject *self, FORMATETC *f, DWORD a, IAdviseSink *s, DWORD *c)
{
    LNV_UNUSED(self);
    LNV_UNUSED(f);
    LNV_UNUSED(a);
    LNV_UNUSED(s);
    LNV_UNUSED(c);
    return OLE_E_ADVISENOTSUPPORTED;
}
static HRESULT STDMETHODCALLTYPE iso_do_unadvise_(IDataObject *self, DWORD c)
{
    LNV_UNUSED(self);
    LNV_UNUSED(c);
    return OLE_E_ADVISENOTSUPPORTED;
}
static HRESULT STDMETHODCALLTYPE iso_do_enum_advise_(IDataObject *self, IEnumSTATDATA **out)
{
    LNV_UNUSED(self);
    *out = NULL;
    return OLE_E_ADVISENOTSUPPORTED;
}
static IDataObjectVtbl g_iso_data_vtbl_ = {
    iso_do_qi_, iso_do_addref_, iso_do_release_, iso_do_get_, iso_do_get_here_, iso_do_query_, iso_do_canonical_, iso_do_set_,
    iso_do_enum_, iso_do_advise_, iso_do_unadvise_, iso_do_enum_advise_
};

static IsoData iso_data_(const IsoItem *items, uint32_t count)
{
    IsoData d;
    memset(&d, 0, sizeof(d));
    d.iface.lpVtbl = &g_iso_data_vtbl_;
    d.refs = 1;
    d.items = items;
    d.count = count;
    d.performed = d.logical = ISO_SILENT;
    return d;
}

/* ==== Who receives =================================================================================================== */

typedef struct IsoDrops {
    LnvPlatform *p;
    LnvPlatformWindow *w[2];
    IDropTarget *t[2];
    char log[1024];                      /* the last OVER, and everything after it */
    uint32_t overs, leaves, drops;
    LnvDropInput last;                   /* pointers in it are gone */
    LnvDragAction answer, done;
    const char *want;                    /* the type; NULL: the first one */
    uint32_t want_index;                 /* when `want` is "" */
    void (*during)(struct IsoDrops *o, const LnvDropInput *in);
} IsoDrops;

static void iso_note_(IsoDrops *o, const char *text)
{
    const size_t at = strlen(o->log);
    (void)snprintf(o->log + at, sizeof(o->log) - at, "%s", text);
}

static void iso_on_drop_(void *user, const LnvDropInput *in, LnvDropReply *out)
{
    IsoDrops *o = (IsoDrops *)user;
    char text[256];
    uint32_t i;
    o->last = *in;
    if (o->during != NULL) o->during(o, in);
    if (in->phase == LNV_DROP_PHASE_LEAVE) {
        o->leaves++;
        iso_note_(o, "leave;");
        out->action = LNV_DRAG_ACTION_COPY;                     /* nobody listens */
        return;
    }
    if (in->phase == LNV_DROP_PHASE_OVER) {
        o->overs++;
        o->log[0] = '\0';
        for (i = 0u; i < in->type_count; ++i) {
            iso_note_(o, in->types[i]);
            iso_note_(o, " ");
        }
        out->action = o->answer;
        for (i = 0u; o->want != NULL && i < in->type_count; ++i) {
            if (strcmp(in->types[i], o->want) == 0) out->type = i;
        }
        if (o->want != NULL && o->want[0] == '\0') out->type = o->want_index;
        return;
    }
    o->drops++;
    (void)snprintf(text, sizeof(text), "| %s:%d:%.*s", in->type, (int)in->result, (int)(in->data_size < 100u ? in->data_size : 100u),
                   in->data != NULL ? (const char *)in->data : "");
    iso_note_(o, text);
    for (i = 0u; i < in->file_count; ++i) {
        iso_note_(o, " [");
        iso_note_(o, in->files[i]);
        iso_note_(o, "]");
    }
    if (in->skipped > 0u) {
        (void)snprintf(text, sizeof(text), " -%u", (unsigned)in->skipped);
        iso_note_(o, text);
    }
    out->action = o->done;
}

static HWND iso_hwnd_(const LnvPlatformWindow *w)
{
    return (HWND)w->surface.window;
}

static POINTL iso_at_(const IsoDrops *o, LONG x, LONG y)
{
    POINT c = { 0, 0 };
    POINTL pt;
    (void)ClientToScreen(iso_hwnd_(o->w[0]), &c);
    pt.x = c.x + x;
    pt.y = c.y + y;
    return pt;
}

/* A whole drag to the first window. Its effect; `d` is left as it was. */
static DWORD iso_drag_(IsoDrops *o, IsoData *d, DWORD offered)
{
    DWORD effect = offered;
    const POINTL pt = iso_at_(o, 20, 10);
    o->log[0] = '\0';
    if (IDropTarget_DragEnter(o->t[0], &d->iface, MK_LBUTTON, pt, &effect) != S_OK) return 99u;
    effect = offered;
    if (IDropTarget_Drop(o->t[0], &d->iface, 0u, pt, &effect) != S_OK || d->refs != 1) return 98u;
    return effect;
}

static bool iso_logged_(const IsoDrops *o, const char *expected)
{
    if (strcmp(o->log, expected) != 0) fprintf(stderr, "log '%s'\nnot '%s'\n", o->log, expected);
    return strcmp(o->log, expected) == 0;
}

static LnvPlatformWindow *iso_window_(LnvPlatform *p)
{
    LnvPlatformWindowDesc wd = lnv_platform_window_desc_default();
    LnvPlatformWindow *w = NULL;
    wd.flags |= LNV_PLATFORM_WINDOW_HIDDEN;
    wd.width = 200;
    wd.height = 100;
    return lnv_platform_window_create(p, &wd, &w) == LNV_OK ? w : NULL;
}

/* ==== The suite ===================================================================================================== */

static int iso_drops_basic_(IsoDrops *o)
{
    static const WCHAR text[] = L"a\x00E9";
    const IsoItem items[1] = { { CF_UNICODETEXT, text, sizeof(text), 0u } };
    IsoData d = iso_data_(items, 1u);
    DWORD effect = DROPEFFECT_COPY | DROPEFFECT_MOVE;
    POINTL pt = iso_at_(o, 30, 40);
    const float f = lnv_sdl_win32_pixels_per_dip_(o->w[0]);
    o->answer = LNV_DRAG_ACTION_MOVE;
    o->done = LNV_DRAG_ACTION_MOVE;
    ISO_CHECK(IDropTarget_DragEnter(o->t[0], &d.iface, MK_LBUTTON | MK_SHIFT, pt, &effect) == S_OK && effect == DROPEFFECT_MOVE);
    ISO_CHECK(o->last.phase == LNV_DROP_PHASE_OVER && o->last.window_id == lnv_platform_window_id(o->w[0]));
    ISO_CHECK(o->last.position.x == 30.0f / f && o->last.position.y == 40.0f / f && o->last.mods == LNV_MOD_SHIFT);
    ISO_CHECK(o->last.allowed == (LNV_DRAG_ACTION_COPY | LNV_DRAG_ACTION_MOVE) && o->last.proposed == LNV_DRAG_ACTION_NONE);
    ISO_CHECK(o->last.size == sizeof(LnvDropInput) && o->last.session == NULL && iso_logged_(o, "text/plain "));
    effect = DROPEFFECT_COPY;
    ISO_CHECK(IDropTarget_DragOver(o->t[0], MK_LBUTTON | MK_CONTROL | MK_ALT, iso_at_(o, -3, 0), &effect) == S_OK);
    ISO_CHECK(effect == DROPEFFECT_MOVE && o->last.mods == (LNV_MOD_CTRL | LNV_MOD_ALT) && o->last.position.x == -3.0f / f);
    ISO_CHECK(IDropTarget_DragLeave(o->t[0]) == S_OK && o->leaves == 1u && o->overs == 2u && d.gets == 0u);
    ISO_CHECK(IDropTarget_DragLeave(o->t[0]) == S_OK && o->leaves == 1u);       /* once is enough */
    effect = DROPEFFECT_COPY;
    ISO_CHECK(IDropTarget_DragOver(o->t[0], MK_LBUTTON, pt, &effect) == S_OK && effect == DROPEFFECT_NONE && o->overs == 2u);

    ISO_CHECK(iso_drag_(o, &d, DROPEFFECT_COPY | DROPEFFECT_MOVE) == DROPEFFECT_MOVE);
    ISO_CHECK(iso_logged_(o, "text/plain | text/plain:0:a\xC3\xA9") && o->overs == 4u && o->drops == 1u && o->leaves == 1u && d.gets == 1u);
    ISO_CHECK(d.performed == DROPEFFECT_MOVE && d.logical == ISO_SILENT);        /* a text we have: the other program deletes its own */
    effect = DROPEFFECT_COPY;                                   /* it is over */
    ISO_CHECK(IDropTarget_Drop(o->t[0], &d.iface, 0u, pt, &effect) == S_OK && effect == DROPEFFECT_NONE && o->drops == 1u && d.gets == 1u);

    /* Answers that are none. */
    d.performed = ISO_SILENT;
    ISO_CHECK(iso_drag_(o, &d, DROPEFFECT_COPY) == DROPEFFECT_NONE && iso_logged_(o, "text/plain leave;") && d.gets == 1u);
    o->answer = LNV_DRAG_ACTION_COPY;
    ISO_CHECK(iso_drag_(o, &d, DROPEFFECT_COPY) == DROPEFFECT_NONE && o->drops == 2u && d.gets == 2u);   /* what was done says "moved" */
    ISO_CHECK(d.performed == ISO_SILENT);
    o->answer = LNV_DRAG_ACTION_COPY | LNV_DRAG_ACTION_MOVE;
    ISO_CHECK(iso_drag_(o, &d, DROPEFFECT_COPY | DROPEFFECT_MOVE) == DROPEFFECT_NONE && o->drops == 2u);
    o->answer = LNV_DRAG_ACTION_LINK;
    o->done = LNV_DRAG_ACTION_LINK;
    ISO_CHECK(iso_drag_(o, &d, DROPEFFECT_LINK) == DROPEFFECT_LINK && o->last.allowed == LNV_DRAG_ACTION_LINK);
    ISO_CHECK(d.performed == DROPEFFECT_LINK);
    o->want = "";
    o->want_index = 1u;                                         /* there is one */
    ISO_CHECK(iso_drag_(o, &d, DROPEFFECT_LINK) == DROPEFFECT_NONE && o->drops == 3u);
    o->want = NULL;
    o->overs = 0u;
    ISO_CHECK(iso_drag_(o, &d, DROPEFFECT_SCROLL) == DROPEFFECT_NONE && o->overs == 0u);   /* nothing is allowed: no reason to ask */

    /* From one window to the other without a good-bye. */
    o->answer = o->done = LNV_DRAG_ACTION_COPY;
    o->leaves = 0u;
    effect = DROPEFFECT_COPY;
    ISO_CHECK(IDropTarget_DragEnter(o->t[0], &d.iface, MK_LBUTTON, pt, &effect) == S_OK && effect == DROPEFFECT_COPY && o->leaves == 0u);
    ISO_CHECK(IDropTarget_DragEnter(o->t[1], &d.iface, MK_LBUTTON, pt, &effect) == S_OK && effect == DROPEFFECT_COPY && o->leaves == 1u);
    ISO_CHECK(o->last.window_id == lnv_platform_window_id(o->w[1]));
    ISO_CHECK(IDropTarget_DragOver(o->t[0], MK_LBUTTON, pt, &effect) == S_OK && effect == DROPEFFECT_NONE);
    ISO_CHECK(IDropTarget_DragLeave(o->t[0]) == S_OK && o->leaves == 1u);
    ISO_CHECK(IDropTarget_DragLeave(o->t[1]) == S_OK && o->leaves == 2u && d.refs == 1);

    ISO_CHECK(IDropTarget_DragEnter(o->t[0], NULL, 0u, pt, &effect) == E_INVALIDARG);
    ISO_CHECK(IDropTarget_DragEnter(o->t[0], &d.iface, 0u, pt, NULL) == E_INVALIDARG);
    ISO_CHECK(IDropTarget_DragOver(o->t[0], 0u, pt, NULL) == E_INVALIDARG);
    ISO_CHECK(IDropTarget_Drop(o->t[0], NULL, 0u, pt, &effect) == E_INVALIDARG && IDropTarget_Drop(o->t[0], &d.iface, 0u, pt, NULL) == E_INVALIDARG);
    return 0;
}

/* ==== The picture of the drag ======================================================================================= */

typedef struct IsoPicture {
    IDropTargetHelper iface;
    int32_t refs;
    char log[128];                       /* E(nter), O(ver), L(eave), D(rop); the effect */
    HWND hwnd;
    POINT at;
    const IDataObject *data;
} IsoPicture;

static void iso_pic_note_(IDropTargetHelper *self, const char *what, DWORD effect, const POINT *at)
{
    IsoPicture *d = (IsoPicture *)self;
    const size_t n = strlen(d->log);
    (void)snprintf(d->log + n, sizeof(d->log) - n, effect == ISO_SILENT ? "%s " : "%s%u ", what, (unsigned)effect);
    if (at != NULL) d->at = *at;
}
static HRESULT STDMETHODCALLTYPE iso_pic_qi_(IDropTargetHelper *self, REFIID riid, void **out)
{
    LNV_UNUSED(self);
    LNV_UNUSED(riid);
    *out = NULL;
    return E_NOINTERFACE;
}
static ULONG STDMETHODCALLTYPE iso_pic_addref_(IDropTargetHelper *self) { return (ULONG)++((IsoPicture *)self)->refs; }
static ULONG STDMETHODCALLTYPE iso_pic_release_(IDropTargetHelper *self) { return (ULONG)--((IsoPicture *)self)->refs; }
static HRESULT STDMETHODCALLTYPE iso_pic_enter_(IDropTargetHelper *self, HWND hwnd, IDataObject *data, POINT *at, DWORD effect)
{
    iso_pic_note_(self, "E", effect, at);
    ((IsoPicture *)self)->hwnd = hwnd;
    ((IsoPicture *)self)->data = data;
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE iso_pic_leave_(IDropTargetHelper *self)
{
    iso_pic_note_(self, "L", ISO_SILENT, NULL);
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE iso_pic_over_(IDropTargetHelper *self, POINT *at, DWORD effect)
{
    iso_pic_note_(self, "O", effect, at);
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE iso_pic_drop_(IDropTargetHelper *self, IDataObject *data, POINT *at, DWORD effect)
{
    iso_pic_note_(self, "D", effect, at);
    ((IsoPicture *)self)->data = data;
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE iso_pic_show_(IDropTargetHelper *self, BOOL show)
{
    LNV_UNUSED(self);
    LNV_UNUSED(show);
    return S_OK;
}
static IDropTargetHelperVtbl g_iso_pic_vtbl_ = {
    iso_pic_qi_, iso_pic_addref_, iso_pic_release_, iso_pic_enter_, iso_pic_leave_, iso_pic_over_, iso_pic_drop_, iso_pic_show_
};

static bool iso_pic_said_(IsoPicture *pic, const char *want)
{
    const bool same = strcmp(pic->log, want) == 0;
    if (!same) fprintf(stderr, "picture '%s'\nnot '%s'\n", pic->log, want);
    pic->log[0] = '\0';
    return same;
}

static IsoPicture g_iso_pic_;
static void iso_pic_gone_before_(IsoDrops *o, const LnvDropInput *in)
{
    LNV_UNUSED(o);
    if (in->phase == LNV_DROP_PHASE_DROP && strstr(g_iso_pic_.log, "D") == NULL) strcat(g_iso_pic_.log, "late ");
}
static void iso_pic_close_(IsoDrops *o, const LnvDropInput *in)
{
    if (in->phase == LNV_DROP_PHASE_OVER) lnv_platform_window_destroy(o->w[1]);
}

/* Windows only shows it over a window that says what goes on (KI-2160). */
static int iso_drops_picture_(IsoDrops *o)
{
    static const WCHAR text[] = L"a";
    const IsoItem items[1] = { { CF_UNICODETEXT, text, sizeof(text), 0u } };
    IsoData d = iso_data_(items, 1u);
    IsoPicture *pic = &g_iso_pic_;
    LnvEvent ev;
    DWORD effect = DROPEFFECT_COPY | DROPEFFECT_MOVE;
    POINTL pt = iso_at_(o, 30, 40), to = iso_at_(o, 31, 42);
    memset(pic, 0, sizeof(*pic));
    pic->iface.lpVtbl = &g_iso_pic_vtbl_;
    pic->refs = 2;
    lnv_win32_drop_picture_for_test_(o->p, &pic->iface);
    o->w[1] = iso_window_(o->p);
    ISO_CHECK(o->w[1] != NULL && o->w[1] != o->w[0]);
    o->t[1] = (IDropTarget *)lnv_win32_drop_target_for_test_(o->w[1]);
    o->want = NULL;
    o->answer = o->done = LNV_DRAG_ACTION_MOVE;
    ISO_CHECK(IDropTarget_DragEnter(o->t[0], &d.iface, MK_LBUTTON, pt, &effect) == S_OK && effect == DROPEFFECT_MOVE);
    ISO_CHECK(pic->hwnd == iso_hwnd_(o->w[0]) && pic->data == &d.iface && pic->at.x == pt.x && pic->at.y == pt.y && iso_pic_said_(pic, "E2 "));
    o->answer = LNV_DRAG_ACTION_NONE;                           /* it is shown there, too */
    ISO_CHECK(IDropTarget_DragOver(o->t[0], MK_LBUTTON, to, &effect) == S_OK && pic->at.x == to.x && pic->at.y == to.y);
    ISO_CHECK(IDropTarget_DragLeave(o->t[0]) == S_OK && iso_pic_said_(pic, "O0 L "));
    ISO_CHECK(IDropTarget_DragLeave(o->t[0]) == S_OK && iso_pic_said_(pic, ""));
    ISO_CHECK(IDropTarget_DragOver(o->t[0], MK_LBUTTON, to, &effect) == S_OK);                    /* it is not there */
    ISO_CHECK(IDropTarget_Drop(o->t[0], &d.iface, 0u, to, &effect) == S_OK && iso_pic_said_(pic, ""));

    o->answer = LNV_DRAG_ACTION_MOVE;
    o->during = iso_pic_gone_before_;                           /* what the application does then can take long */
    pic->data = NULL;
    ISO_CHECK(iso_drag_(o, &d, DROPEFFECT_MOVE) == DROPEFFECT_MOVE && pic->data == &d.iface && iso_pic_said_(pic, "E2 D2 "));
    o->during = NULL;

    effect = DROPEFFECT_MOVE;                                   /* no good-bye, and then the window goes */
    ISO_CHECK(IDropTarget_DragEnter(o->t[0], &d.iface, MK_LBUTTON, pt, &effect) == S_OK);
    ISO_CHECK(IDropTarget_DragEnter(o->t[1], &d.iface, MK_LBUTTON, pt, &effect) == S_OK);
    ISO_CHECK(pic->hwnd == iso_hwnd_(o->w[1]) && iso_pic_said_(pic, "E2 L E2 "));
    o->during = iso_pic_close_;
    ISO_CHECK(IDropTarget_DragOver(o->t[1], MK_LBUTTON, pt, &effect) == S_OK);
    o->during = NULL;
    while (lnv_platform_poll_event(o->p, &ev)) {}
    ISO_CHECK(iso_pic_said_(pic, "O2 L "));
    o->w[1] = NULL;
    o->t[1] = NULL;

    ISO_CHECK(d.refs == 1 && pic->refs == 2);
    lnv_win32_drop_picture_for_test_(o->p, NULL);
    ISO_CHECK(pic->refs == 1 && iso_drag_(o, &d, DROPEFFECT_MOVE) == DROPEFFECT_MOVE);
    effect = DROPEFFECT_MOVE;
    ISO_CHECK(IDropTarget_DragEnter(o->t[0], &d.iface, MK_LBUTTON, pt, &effect) == S_OK);
    ISO_CHECK(IDropTarget_DragOver(o->t[0], MK_LBUTTON, pt, &effect) == S_OK && IDropTarget_DragLeave(o->t[0]) == S_OK);
    lnv_win32_drop_picture_for_test_(o->p, &pic->iface);         /* the platform gives it back */
    return 0;
}

/* `names` with two NULs at the end. */
static size_t iso_hdrop_(uint8_t *out, uint32_t offset, const WCHAR *names, size_t chars)
{
    DROPFILES head;
    memset(&head, 0, sizeof(head));
    head.pFiles = offset;
    head.fWide = TRUE;
    memcpy(out, &head, sizeof(head));
    memcpy(out + sizeof(head), names, chars * sizeof(WCHAR));
    return sizeof(head) + chars * sizeof(WCHAR);
}

static int iso_drops_formats_(IsoDrops *o)
{
    static const WCHAR text[] = L"x\r\ny";
    static const WCHAR names[] = L"C:\\a b\0\\\\pc\\share\\c\0\\\\?\\D:\\d\0";
    static const char html[] = "Version:0.9\r\nStartHTML:000000053\r\nEndHTML:000000061\r\n<b>h</b>";
    static const char list[] = "file:///C:/x\r\nfile://pc/share/y\r\nhttps://example.org/\r\n";
    uint8_t drop[256];
    const UINT id_html = RegisterClipboardFormatW(L"HTML Format"), id_png = RegisterClipboardFormatW(L"PNG");
    const UINT id_list = RegisterClipboardFormatW(L"text/uri-list"), id_own = RegisterClipboardFormatW(L"Application/X-Iso");
    const UINT id_utf8 = RegisterClipboardFormatW(L"text/plain;charset=utf-8"), id_name = RegisterClipboardFormatW(L"FileNameW");
    IsoItem items[11], reversed[11];
    IsoItem lists[2];
    IsoData d = iso_data_(items, 11u);
    uint32_t i;
    memset(items, 0, sizeof(items));
    items[0].format = id_name;                                  /* stands for nothing */
    items[1].format = CF_TEXT;
    items[2].format = id_utf8;
    items[3].format = id_html;
    items[3].bytes = html;
    items[3].size = sizeof(html);
    items[4].format = CF_UNICODETEXT;
    items[4].bytes = text;
    items[4].size = sizeof(text);
    items[5].format = id_png;
    items[5].bytes = "PNG";
    items[5].size = 3u;
    items[6].format = id_list;
    items[6].bytes = list;
    items[6].size = sizeof(list) - 1u;
    items[7].format = CF_HDROP;
    items[7].bytes = drop;
    items[7].size = iso_hdrop_(drop, (uint32_t)sizeof(DROPFILES), names, sizeof(names) / sizeof(names[0]));
    items[8].format = id_own;
    items[8].bytes = "o\0n";
    items[8].size = 3u;
    items[9].format = id_own;
    items[10].format = CF_BITMAP;
    o->answer = o->done = LNV_DRAG_ACTION_COPY;
    o->want = "text/plain";
    ISO_CHECK(iso_drag_(o, &d, 7u) == DROPEFFECT_COPY);
    ISO_CHECK(iso_logged_(o, "text/plain text/html image/png text/uri-list application/x-iso | text/plain:0:x\r\ny"));
    ISO_CHECK(o->last.allowed == (LNV_DRAG_ACTION_COPY | LNV_DRAG_ACTION_MOVE | LNV_DRAG_ACTION_LINK) && d.performed == DROPEFFECT_COPY);
    o->want = "text/html";
    ISO_CHECK(iso_drag_(o, &d, 7u) == DROPEFFECT_COPY && strstr(o->log, "| text/html:0:<b>h</b>") != NULL);
    o->want = "image/png";
    ISO_CHECK(iso_drag_(o, &d, 7u) == DROPEFFECT_COPY && strstr(o->log, "| image/png:0:PNG") != NULL);
    o->want = "application/x-iso";
    ISO_CHECK(iso_drag_(o, &d, 7u) == DROPEFFECT_COPY && o->last.data_size == 3u);
    /* The files, not the list of URLs. */
    o->want = "text/uri-list";
    ISO_CHECK(iso_drag_(o, &d, 7u) == DROPEFFECT_COPY);
    ISO_CHECK(strstr(o->log, "| text/uri-list:0:file:///C:/a%20b\r\nfile://pc/share/c\r\n [C:\\a b] [\\\\pc\\share\\c] -1") != NULL);
    /* Moved: the application does it, and the other program must not delete them. */
    o->answer = o->done = LNV_DRAG_ACTION_MOVE;
    ISO_CHECK(iso_drag_(o, &d, 7u) == DROPEFFECT_COPY && d.performed == DROPEFFECT_NONE && d.logical == DROPEFFECT_MOVE);
    ISO_CHECK(strstr(o->log, " [C:\\a b]") != NULL);
    d.performed = d.logical = ISO_SILENT;
    d.deaf = true;
    ISO_CHECK(iso_drag_(o, &d, 7u) == DROPEFFECT_COPY && d.performed == ISO_SILENT);
    d.deaf = false;
    /* KI-1218: optimized move applies only when text/uri-list is actually taken, not when another offered format is moved. */
    d.performed = d.logical = ISO_SILENT;
    o->want = "text/plain";
    ISO_CHECK(iso_drag_(o, &d, 7u) == DROPEFFECT_MOVE && d.performed == DROPEFFECT_MOVE && d.logical == ISO_SILENT);
    d.performed = d.logical = ISO_SILENT;
    o->want = "text/html";
    ISO_CHECK(iso_drag_(o, &d, 7u) == DROPEFFECT_MOVE && d.performed == DROPEFFECT_MOVE && d.logical == ISO_SILENT);
    o->want = "text/uri-list";
    ISO_CHECK(iso_drag_(o, &d, DROPEFFECT_COPY) == DROPEFFECT_NONE);
    d.performed = d.logical = ISO_SILENT;
    o->answer = LNV_DRAG_ACTION_MOVE;
    o->done = LNV_DRAG_ACTION_NONE;                             /* it has not been able to */
    ISO_CHECK(iso_drag_(o, &d, 7u) == DROPEFFECT_NONE && d.performed == ISO_SILENT && d.logical == ISO_SILENT);
    o->answer = o->done = LNV_DRAG_ACTION_COPY;
    /* The same if they are listed the other way round. */
    for (i = 0u; i < 11u; ++i) reversed[i] = items[10u - i];
    d = iso_data_(reversed, 11u);
    ISO_CHECK(iso_drag_(o, &d, 7u) == DROPEFFECT_COPY && strstr(o->log, "| text/uri-list:0:file:///C:/a%20b\r\n") != NULL);
    o->want = "text/plain";
    ISO_CHECK(iso_drag_(o, &d, 7u) == DROPEFFECT_COPY && strstr(o->log, "| text/plain:0:x\r\ny") != NULL);
    o->want = "text/uri-list";
    /* Only the list: nothing on another computer. */
    lists[0] = items[6];
    d = iso_data_(lists, 1u);
    ISO_CHECK(iso_drag_(o, &d, 7u) == DROPEFFECT_COPY);
    if (strstr(o->log, " [C:\\x] -2") == NULL) fprintf(stderr, "log '%s'\n", o->log);
    ISO_CHECK(strstr(o->log, " [C:\\x] -2") != NULL && o->last.file_count == 1u && o->last.skipped == 2u);
    o->want = NULL;

    /* More types than anybody needs, and a list that never ends. */
    {
        IsoItem many[80];
        memset(many, 0, sizeof(many));
        for (i = 0u; i < 80u; ++i) {
            char name[32];
            (void)snprintf(name, sizeof(name), "x-iso/t%u", (unsigned)i);
            many[i].format = RegisterClipboardFormatA(name);
            many[i].bytes = "1";
            many[i].size = 1u;
        }
        d = iso_data_(many, 80u);
        ISO_CHECK(iso_drag_(o, &d, DROPEFFECT_COPY) == DROPEFFECT_COPY && o->last.type_count == LNV_TRANSFER_MAX_TYPES);
        d.endless = true;
        ISO_CHECK(iso_drag_(o, &d, DROPEFFECT_COPY) == DROPEFFECT_COPY && o->last.type_count == 1u);
        d.endless = false;
        d.no_list = true;
        o->overs = 0u;
        ISO_CHECK(iso_drag_(o, &d, DROPEFFECT_COPY) == DROPEFFECT_NONE && o->overs == 0u);
    }
    ISO_CHECK(g_iso_enums_ == 0);
    return 0;
}

static int iso_drops_lies_(IsoDrops *o)
{
    static const WCHAR open_text[] = { 'o', 'p', 'e', 'n' };     /* no NUL; and half a character is cut off */
    static const WCHAR broken[] = { 'a', 0xD800u, 'b', 0u };
    static const char html_far[] = "Version:0.9\r\nStartHTML:000000053\r\nEndHTML:000099999\r\n<b>h</b>";
    static const char html_minus[] = "Version:0.9\r\nStartHTML:-00000055\r\nEndHTML:-00000001\r\n<b>h</b>";
    static const char html_none[] = "<b>no head</b>";
    static const WCHAR open_names[] = L"C:\\whole\0C:\\cut o";
    const UINT id_html = RegisterClipboardFormatW(L"HTML Format"), id_own = RegisterClipboardFormatW(L"x-iso/own");
    uint8_t drop[128], far_drop[128];
    const size_t drop_size = iso_hdrop_(drop, (uint32_t)sizeof(DROPFILES), open_names, sizeof(open_names) / sizeof(open_names[0]) - 1u);
    const size_t far_size = iso_hdrop_(far_drop, 0xFFFFFFF0u, open_names, 4u);
    struct {
        IsoItem item;
        int result;
        const char *content;                                     /* what is behind the last ':' */
    } cases[] = {
        { { CF_UNICODETEXT, open_text, sizeof(open_text) - 1u, 0u }, LNV_OK, "ope" },
        { { CF_UNICODETEXT, broken, sizeof(broken), 0u }, LNV_OK, "a\xEF\xBF\xBD" "b" },
        { { CF_UNICODETEXT, "", 0u, 0u }, LNV_OK, "" },
        { { CF_UNICODETEXT, open_text, 0u, ISO_LIE_FAILS }, LNV_ERR_IO, "" },
        { { CF_UNICODETEXT, open_text, 0u, ISO_LIE_NOTHING }, LNV_ERR_IO, "" },
        { { CF_UNICODETEXT, open_text, 0u, ISO_LIE_TYMED }, LNV_ERR_IO, "" },
        { { 0u, html_far, sizeof(html_far), 0u }, LNV_ERR_INVALID_DATA, "" },
        { { 0u, html_minus, sizeof(html_minus), 0u }, LNV_ERR_INVALID_DATA, "" },
        { { 0u, html_none, sizeof(html_none), 0u }, LNV_ERR_INVALID_DATA, "" },
        { { CF_HDROP, drop, 0u, 0u }, LNV_OK, "file:///C:/whole\r\n [C:\\whole] -1" },
        { { CF_HDROP, far_drop, 0u, 0u }, LNV_ERR_INVALID_DATA, "" },
        { { CF_HDROP, drop, 7u, 0u }, LNV_ERR_INVALID_DATA, "" },
        { { CF_DIB, "short", 5u, 0u }, LNV_ERR_INVALID_DATA, "" },
        { { 1u, "", 0u, ISO_LIE_BIG }, LNV_ERR_LIMIT_EXCEEDED, "" },
        { { 1u, "abc", 3u, ISO_LIE_DEVICE }, LNV_OK, "abc" },
    };
    uint32_t i;
    IsoData d;
    o->answer = o->done = LNV_DRAG_ACTION_COPY;
    for (i = 0u; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        const char *at;
        if (cases[i].item.format == 0u) cases[i].item.format = id_html;
        if (cases[i].item.format == 1u) cases[i].item.format = id_own;
        if (cases[i].item.format == CF_HDROP && cases[i].item.size == 0u) cases[i].item.size = cases[i].item.bytes == drop ? drop_size : far_size;
        d = iso_data_(&cases[i].item, 1u);
        o->drops = 0u;
        /* Whatever the application says: what it has not got it cannot have taken, and to say so could make that program delete it. */
        ISO_CHECK(iso_drag_(o, &d, DROPEFFECT_COPY) == (DWORD)(cases[i].result == LNV_OK ? DROPEFFECT_COPY : DROPEFFECT_NONE));
        at = strchr(o->log, '|');
        at = at != NULL ? strchr(at, ':') : NULL;
        at = at != NULL ? strchr(at + 1, ':') : NULL;
        if (at == NULL || strcmp(at + 1, cases[i].content) != 0 || (int)o->last.result != cases[i].result) {
            fprintf(stderr, "case %u: '%s', result %d, not %d '%s'\n", (unsigned)i, o->log, (int)o->last.result, cases[i].result, cases[i].content);
            ISO_CHECK(false);
        }
        ISO_CHECK(o->drops == 1u && (o->last.result == LNV_OK || (o->last.data == NULL && o->last.data_size == 0u && o->last.file_count == 0u)));
    }
    for (i = ISO_LIE_ASPECT; i <= ISO_LIE_STREAM; ++i) {
        IsoItem it = { CF_UNICODETEXT, broken, sizeof(broken), 0u };
        it.lie = i;
        d = iso_data_(&it, 1u);
        ISO_CHECK(iso_drag_(o, &d, DROPEFFECT_COPY) == DROPEFFECT_NONE && d.gets == 0u);
    }
    ISO_CHECK(g_iso_enums_ == 0 && g_iso_media_ == 0);
    return 0;
}

/* ---- What the application must not do, and what it may ------------------------------------------------------------- */

static int g_iso_bad_drop_;
#define ISO_DROP_NOTE(cond)                                                                              \
    do {                                                                                                 \
        if (!(cond)) {                                                                                   \
            fprintf(stderr, "win32_clip_iso_helper FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);        \
            g_iso_bad_drop_ = 1;                                                                         \
        }                                                                                                \
    } while (0)

static void iso_drop_misbehaves_(IsoDrops *o, const LnvDropInput *in)
{
    LnvDragDesc drag = lnv_drag_desc_default();
    LnvEvent ev;
    LnvStrBuf sb;
    uint64_t id = 0u;
    drag.text_utf8 = "x";
    ISO_DROP_NOTE(!lnv_platform_poll_event(o->p, &ev) && !lnv_platform_wait_event(o->p, 0, &ev));
    ISO_DROP_NOTE(lnv_platform_start_drag(o->p, o->w[0], &drag, &id) == LNV_ERR_PRECONDITION);
    ISO_DROP_NOTE(lnv_platform_set_drop_handler(o->p, NULL, NULL) == LNV_ERR_PRECONDITION);
    lnv_platform_destroy(o->p);
    lnv_strbuf_init(&sb, NULL);
    ISO_DROP_NOTE(lnv_platform_clipboard_set_text(o->p, "from the handler") == LNV_OK);   /* why not */
    ISO_DROP_NOTE(lnv_platform_clipboard_get_text(o->p, &sb) == LNV_OK && sb.len == 16u);
    lnv_strbuf_destroy(&sb);
    if (in->phase == LNV_DROP_PHASE_DROP) {
        lnv_platform_window_destroy(o->w[0]);
        ISO_DROP_NOTE(lnv_platform_window_id(o->w[0]) == in->window_id);
    }
}

/* At the last OVER before the drop. */
static void iso_drop_closes_(IsoDrops *o, const LnvDropInput *in)
{
    if (in->phase == LNV_DROP_PHASE_OVER && o->overs == 1u) lnv_platform_window_destroy(o->w[0]);
}

static IsoDrops *g_iso_timer_;
static IsoData *g_iso_timer_data_;
static void CALLBACK iso_timer_(HWND hwnd, UINT msg, UINT_PTR id, DWORD now)
{
    DWORD effect = DROPEFFECT_COPY;
    LNV_UNUSED(hwnd);
    LNV_UNUSED(msg);
    LNV_UNUSED(now);
    KillTimer(NULL, id);
    (void)IDropTarget_DragEnter(g_iso_timer_->t[1], &g_iso_timer_data_->iface, MK_LBUTTON, iso_at_(g_iso_timer_, 1, 1), &effect);
    (void)IDropTarget_DragLeave(g_iso_timer_->t[1]);
}

static int iso_drops_in_the_middle_(IsoDrops *o)
{
    static const WCHAR text[] = L"mid";
    const IsoItem items[1] = { { CF_UNICODETEXT, text, sizeof(text), 0u } };
    IsoData d = iso_data_(items, 1u);
    IDropTarget *old;
    LnvEvent ev;
    DWORD effect = DROPEFFECT_COPY;
    int64_t t;
    HWND hwnd;

    /* A wait ends, because something may have changed. */
    o->answer = o->done = LNV_DRAG_ACTION_COPY;
    while (lnv_platform_poll_event(o->p, &ev)) {}
    g_iso_timer_ = o;
    g_iso_timer_data_ = &d;
    o->overs = 0u;
    ISO_CHECK(SetTimer(NULL, 0u, 20u, iso_timer_) != 0u);
    t = lnv_time_now_ns();
    while (o->overs == 0u && lnv_platform_wait_event(o->p, 10 * LNV_NS_PER_SEC, &ev)) {}
    ISO_CHECK(o->overs == 1u && lnv_time_now_ns() - t < 5 * LNV_NS_PER_SEC);

    /* Another drag begins while a slow program gives its content: it is refused, and the first one ends as it should. */
    d.second = o->t[1];
    ISO_CHECK(iso_drag_(o, &d, DROPEFFECT_COPY) == DROPEFFECT_COPY && d.gets == 1u && iso_logged_(o, "text/plain | text/plain:0:mid"));
    d.second = NULL;

    /* The window goes with the drop, but not before OLE is done with it. Somebody else still has its target. */
    old = o->t[0];
    IDropTarget_AddRef(old);
    hwnd = iso_hwnd_(o->w[0]);
    o->during = iso_drop_misbehaves_;
    ISO_CHECK(iso_drag_(o, &d, DROPEFFECT_COPY) == DROPEFFECT_COPY && g_iso_bad_drop_ == 0 && IsWindow(hwnd));
    o->during = NULL;
    /* It is still there for Windows, but not for the application. */
    o->overs = o->leaves = o->drops = 0u;
    effect = DROPEFFECT_COPY;
    ISO_CHECK(IDropTarget_DragEnter(old, &d.iface, MK_LBUTTON, iso_at_(o, 1, 1), &effect) == S_OK && effect == DROPEFFECT_NONE);
    effect = DROPEFFECT_COPY;
    ISO_CHECK(IDropTarget_Drop(old, &d.iface, MK_LBUTTON, iso_at_(o, 1, 1), &effect) == S_OK && effect == DROPEFFECT_NONE);
    ISO_CHECK(o->overs == 0u && o->leaves == 0u && o->drops == 0u);
    while (lnv_platform_poll_event(o->p, &ev)) {}
    ISO_CHECK(!IsWindow(hwnd));
    o->overs = o->leaves = 0u;
    o->w[0] = o->w[1];                                          /* for the place */
    ISO_CHECK(IDropTarget_DragEnter(old, &d.iface, MK_LBUTTON, iso_at_(o, 1, 1), &effect) == S_OK && effect == DROPEFFECT_NONE);
    ISO_CHECK(IDropTarget_DragLeave(old) == S_OK && o->overs == 0u && o->leaves == 0u && IDropTarget_Release(old) == 0u);

    /* A window that is closed while something is over it. */
    o->w[0] = iso_window_(o->p);
    ISO_CHECK(o->w[0] != NULL);
    o->t[0] = (IDropTarget *)lnv_win32_drop_target_for_test_(o->w[0]);   /* it came after the handler */
    ISO_CHECK(o->t[0] != NULL);
    effect = DROPEFFECT_COPY;
    ISO_CHECK(IDropTarget_DragEnter(o->t[0], &d.iface, MK_LBUTTON, iso_at_(o, 1, 1), &effect) == S_OK && effect == DROPEFFECT_COPY);
    lnv_platform_window_destroy(o->w[0]);
    ISO_CHECK(o->leaves == 0u);
    o->w[0] = o->w[1];
    o->t[0] = o->t[1];
    ISO_CHECK(iso_drag_(o, &d, DROPEFFECT_COPY) == DROPEFFECT_COPY && o->leaves == 0u && d.refs == 1);

    /* Or when the drop has come, but not its content. Then there is a drag over another window before we look for messages. */
    o->w[0] = iso_window_(o->p);
    ISO_CHECK(o->w[0] != NULL);
    o->t[0] = (IDropTarget *)lnv_win32_drop_target_for_test_(o->w[0]);
    ISO_CHECK(o->t[0] != NULL);
    o->during = iso_drop_closes_;
    o->overs = o->drops = d.gets = 0u;
    ISO_CHECK(iso_drag_(o, &d, DROPEFFECT_COPY) == DROPEFFECT_NONE && o->overs == 2u && o->drops == 0u && o->leaves == 0u && d.gets == 0u);
    o->during = NULL;
    o->w[0] = o->w[1];
    o->t[0] = o->t[1];
    ISO_CHECK(iso_drag_(o, &d, DROPEFFECT_COPY) == DROPEFFECT_COPY && o->leaves == 0u && d.refs == 1);
    while (lnv_platform_poll_event(o->p, &ev)) {}

    /* Or while that program makes the content: it waits in Windows, and an application can do much there. */
    o->w[0] = iso_window_(o->p);
    ISO_CHECK(o->w[0] != NULL);
    o->t[0] = (IDropTarget *)lnv_win32_drop_target_for_test_(o->w[0]);
    ISO_CHECK(o->t[0] != NULL);
    o->drops = o->leaves = d.gets = 0u;
    d.closes = o->w[0];
    ISO_CHECK(iso_drag_(o, &d, DROPEFFECT_COPY) == DROPEFFECT_NONE && d.gets == 1u && o->drops == 0u && o->leaves == 0u);
    o->w[0] = o->w[1];
    o->t[0] = o->t[1];
    while (lnv_platform_poll_event(o->p, &ev)) {}
    ISO_CHECK(g_iso_enums_ == 0 && g_iso_media_ == 0);
    return 0;
}

static int iso_drops_on_and_off_(LnvPlatform *p)
{
    IsoDrops o, other;
    IUnknown *unknown = NULL;
    IDropTarget *target = NULL;
    HWND hwnd;
    LnvPlatformWindow *w = iso_window_(p), *child = NULL;
    LnvPlatformWindowDesc wd = lnv_platform_window_desc_default();
    static const WCHAR text[] = L"on";
    const IsoItem items[1] = { { CF_UNICODETEXT, text, sizeof(text), 0u } };
    IsoData d = iso_data_(items, 1u);
    memset(&o, 0, sizeof(o));
    memset(&other, 0, sizeof(other));
    ISO_CHECK(w != NULL && lnv_win32_drop_target_for_test_(w) == NULL);
    hwnd = iso_hwnd_(w);
    ISO_CHECK(lnv_platform_set_drop_handler(p, NULL, NULL) == LNV_OK);
    ISO_CHECK(lnv_platform_set_drop_handler(NULL, iso_on_drop_, &o) == LNV_ERR_INVALID_ARGUMENT);
    ISO_CHECK(lnv_platform_set_drop_handler(p, iso_on_drop_, &o) == LNV_OK);
    o.p = p;
    o.w[0] = w;
    o.t[0] = (IDropTarget *)lnv_win32_drop_target_for_test_(w);
    ISO_CHECK(o.t[0] != NULL && RegisterDragDrop(hwnd, o.t[0]) == DRAGDROP_E_ALREADYREGISTERED);
    ISO_CHECK(IDropTarget_QueryInterface(o.t[0], &IID_IUnknown, (void **)&unknown) == S_OK && (void *)unknown == (void *)o.t[0]);
    ISO_CHECK(IDropTarget_QueryInterface(o.t[0], &IID_IDropTarget, (void **)&target) == S_OK && target == o.t[0]);
    IUnknown_Release(unknown);
    IDropTarget_Release(target);
    ISO_CHECK(IDropTarget_QueryInterface(o.t[0], &IID_IDataObject, (void **)&target) == E_NOINTERFACE && target == NULL);
    ISO_CHECK(IDropTarget_QueryInterface(o.t[0], &IID_IDropTarget, NULL) == E_POINTER);

    /* Somebody else is to be told from now on. */
    o.answer = o.done = other.answer = other.done = LNV_DRAG_ACTION_COPY;
    ISO_CHECK(iso_drag_(&o, &d, DROPEFFECT_COPY) == DROPEFFECT_COPY && o.drops == 1u);
    ISO_CHECK(lnv_platform_set_drop_handler(p, iso_on_drop_, &other) == LNV_OK && lnv_win32_drop_target_for_test_(w) == (void *)o.t[0]);
    ISO_CHECK(iso_drag_(&o, &d, DROPEFFECT_COPY) == DROPEFFECT_COPY && o.drops == 1u && other.drops == 1u);

    /* KI-1225: NULL fn while a drop target is registered must be treated as refuse without crashing. */
    lnv_win32_drop_clear_fn_for_test_(p);
    ISO_CHECK(iso_drag_(&o, &d, DROPEFFECT_COPY) == DROPEFFECT_NONE && o.drops == 1u && other.drops == 1u);
    {
        DWORD eff = DROPEFFECT_COPY;
        POINTL pt = iso_at_(&o, 10, 10);
        ISO_CHECK(IDropTarget_DragEnter(o.t[0], &d.iface, MK_LBUTTON, pt, &eff) == S_OK && eff == DROPEFFECT_NONE);
        eff = DROPEFFECT_COPY;
        ISO_CHECK(IDropTarget_DragOver(o.t[0], MK_LBUTTON, pt, &eff) == S_OK && eff == DROPEFFECT_NONE);
        eff = DROPEFFECT_COPY;
        ISO_CHECK(IDropTarget_Drop(o.t[0], &d.iface, 0u, pt, &eff) == S_OK && eff == DROPEFFECT_NONE);
        ISO_CHECK(IDropTarget_DragLeave(o.t[0]) == S_OK);
    }
    ISO_CHECK(lnv_platform_set_drop_handler(p, iso_on_drop_, &other) == LNV_OK);

    /* A child goes with its parent. */
    wd.flags |= LNV_PLATFORM_WINDOW_HIDDEN;
    wd.parent = w;
    ISO_CHECK(lnv_platform_window_create(p, &wd, &child) == LNV_OK && lnv_win32_drop_target_for_test_(child) != NULL);

    /* Off: SDL has its own again, as long as there is a window. */
    ISO_CHECK(lnv_platform_set_drop_handler(p, NULL, NULL) == LNV_OK && lnv_win32_drop_target_for_test_(w) == NULL);
    ISO_CHECK(RevokeDragDrop(hwnd) == S_OK && RevokeDragDrop(hwnd) == DRAGDROP_E_NOTREGISTERED);
    ISO_CHECK(lnv_platform_set_drop_handler(p, iso_on_drop_, &o) == LNV_OK);   /* and on */
    ISO_CHECK(lnv_win32_drop_target_for_test_(w) != NULL && lnv_win32_drop_target_for_test_(child) != NULL);
    lnv_platform_window_destroy(w);
    lnv_platform_window_destroy(child);

    /* The last window cannot be registered: an error, and nothing has changed. */
    ISO_CHECK(lnv_platform_set_drop_handler(p, NULL, NULL) == LNV_OK);
    w = iso_window_(p);
    child = iso_window_(p);                                     /* this one comes first */
    ISO_CHECK(w != NULL && child != NULL && p->windows == child);
    hwnd = iso_hwnd_(w);
    w->surface.window = (void *)(uintptr_t)3u;                  /* there is no such window */
    ISO_CHECK(lnv_platform_set_drop_handler(p, iso_on_drop_, &o) == LNV_ERR_IO);
    ISO_CHECK(p->drop_in == NULL && p->drop_window == NULL && lnv_win32_drop_target_for_test_(child) == NULL);
    w->surface.window = (void *)hwnd;
    ISO_CHECK(RevokeDragDrop(iso_hwnd_(child)) == S_OK);        /* SDL has its own again */
    ISO_CHECK(lnv_platform_set_drop_handler(p, iso_on_drop_, &o) == LNV_OK && lnv_win32_drop_target_for_test_(w) != NULL);
    ISO_CHECK(lnv_platform_set_drop_handler(p, NULL, NULL) == LNV_OK);
    lnv_platform_window_destroy(w);
    lnv_platform_window_destroy(child);
    return 0;
}

static int iso_drops_without_memory_(LnvPlatform *p, LnvTrackingAllocator *tr)
{
    IsoDrops o;
    LnvAllocStats before, after;
    LnvResult r = LNV_ERR_OUT_OF_MEMORY;
    static const WCHAR names[] = L"C:\\one\0C:\\two\0";
    uint8_t drop[128];
    IsoItem item;
    IsoData d;
    int n, failed = 0;
    memset(&o, 0, sizeof(o));
    o.p = p;
    o.w[0] = iso_window_(p);
    ISO_CHECK(o.w[0] != NULL);
    lnv_tracking_allocator_fail_after(tr, 0);
    ISO_CHECK(lnv_platform_set_drop_handler(p, iso_on_drop_, &o) == LNV_ERR_OUT_OF_MEMORY && lnv_win32_drop_target_for_test_(o.w[0]) == NULL);
    lnv_tracking_allocator_fail_after(tr, -1);
    ISO_CHECK(lnv_platform_set_drop_handler(p, iso_on_drop_, &o) == LNV_OK);
    o.t[0] = (IDropTarget *)lnv_win32_drop_target_for_test_(o.w[0]);
    o.answer = o.done = LNV_DRAG_ACTION_COPY;
    memset(&item, 0, sizeof(item));
    item.format = CF_HDROP;
    item.bytes = drop;
    item.size = iso_hdrop_(drop, (uint32_t)sizeof(DROPFILES), names, sizeof(names) / sizeof(names[0]));
    d = iso_data_(&item, 1u);
    for (n = 0; n < 16 && r != LNV_OK; ++n) {
        DWORD effect;
        lnv_tracking_allocator_stats(tr, &before);
        lnv_tracking_allocator_fail_after(tr, n);
        effect = iso_drag_(&o, &d, DROPEFFECT_COPY);
        ISO_CHECK(effect == (DWORD)(o.last.result == LNV_OK ? DROPEFFECT_COPY : DROPEFFECT_NONE));
        lnv_tracking_allocator_fail_after(tr, -1);
        lnv_tracking_allocator_stats(tr, &after);
        ISO_CHECK(after.live_bytes == before.live_bytes);
        r = o.last.result;
        ISO_CHECK(r == LNV_OK || (r == LNV_ERR_OUT_OF_MEMORY && o.last.file_count == 0u && o.last.data_size == 0u));
        failed += r != LNV_OK;
    }
    ISO_CHECK(r == LNV_OK && failed >= 2 && o.last.file_count == 2u);
    ISO_CHECK(lnv_platform_set_drop_handler(p, NULL, NULL) == LNV_OK);
    lnv_platform_window_destroy(o.w[0]);
    return 0;
}

static int iso_drops_suite_(void)
{
    wchar_t desktop[256];
    HWINSTA ws = NULL;
    HDESK desk = NULL;
    LnvTrackingAllocator tr;
    LnvAllocStats left;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvPlatformDesc pd = lnv_platform_desc_default();
    IsoDrops o;
    int rc;
    if (!iso_enter_private_winsta_(desktop, &ws, &desk)) return 2;
    ISO_CHECK(iso_assert_not_winsta0_());
    ISO_CHECK(lnv_tracking_allocator_init(&tr, lnv_default_allocator()) == LNV_OK);
    cd.allocator = &tr.iface;
    pd.backend = LNV_PLATFORM_BACKEND_SDL3;
    pd.app_name = "Lunivect isolated drops";
    memset(&o, 0, sizeof(o));
    ISO_CHECK(lnv_context_create(&cd, &ctx) == LNV_OK && lnv_platform_create(ctx, &pd, &o.p) == LNV_OK);
    rc = iso_drops_on_and_off_(o.p);
    if (rc == 0) rc = iso_drops_without_memory_(o.p, &tr);
    o.w[0] = iso_window_(o.p);
    ISO_CHECK(rc == 0 && o.w[0] != NULL && lnv_platform_set_drop_handler(o.p, iso_on_drop_, &o) == LNV_OK);
    o.w[1] = iso_window_(o.p);
    ISO_CHECK(o.w[1] != NULL);
    o.t[0] = (IDropTarget *)lnv_win32_drop_target_for_test_(o.w[0]);
    o.t[1] = (IDropTarget *)lnv_win32_drop_target_for_test_(o.w[1]);
    ISO_CHECK(o.t[0] != NULL && o.t[1] != NULL);
    rc = iso_drops_basic_(&o);
    if (rc == 0) rc = iso_drops_formats_(&o);
    if (rc == 0) rc = iso_drops_lies_(&o);
    if (rc == 0) rc = iso_drops_in_the_middle_(&o);
    if (rc == 0) rc = iso_drops_picture_(&o);
    ISO_CHECK(rc == 0);
    lnv_platform_window_destroy(o.w[0]);
    lnv_platform_destroy(o.p);                                  /* with the handler still on */
    lnv_context_destroy(ctx);
    lnv_tracking_allocator_stats(&tr, &left);
    ISO_CHECK(left.live_bytes == 0u && g_iso_pic_.refs == 0);
    lnv_tracking_allocator_destroy(&tr);
    return 0;
}

bool iso_run_drops_(const char *mode, int *out_rc)
{
    if (strcmp(mode, "--suite-drops") != 0) return false;
    *out_rc = iso_drops_suite_();
    return true;
}

#endif /* _WIN32 */
