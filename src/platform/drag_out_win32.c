/*
 * Lunivect Platform - native Win32 OLE outgoing drag-and-drop (RFC-0026 §4.2, RFC-0040 §6.2).
 * SPDX-License-Identifier: MIT
 *
 * Pure C17 manual COM vtables (IDataObject, IEnumFORMATETC, IDropSource) with zero __uuidof
 * extensions and zero SDL dependency. Follows the RFC-0026 §4.2 #2 locking protocol strictly:
 *   - COM shell lives on the Win32 process heap (independent of LnvPlatform / LnvAllocator).
 *   - Readers hold CRITICAL_SECTION only while locating format data and copying into an
 *     independent GlobalAlloc(GMEM_MOVEABLE) buffer; payload is never dereferenced after unlock.
 *   - Platform thread unbinds shell->payload = NULL under lock before freeing LnvDragPayload_.
 * Content that is made on demand (payload->offer) is different: the application makes it, on the platform thread and without the
 * lock. OLE asks there, since the object is made and given to DoDragDrop there; whoever asks on another thread gets nothing.
 */
#include "platform_internal.h"

#if defined(_WIN32)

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

#include "clipboard_offer.h"
#include "win32_formats.h"
#include "win32_ole.h"

#include <limits.h>
#include <math.h>
#include <stddef.h>
#include <string.h>
#if defined(__cplusplus)
#  include <new>
#endif

#define LNV_W32D_MAX_EXTRA_DATA_ 64u

/* Explicit GUID constants (avoids __uuidof / C++ extensions). */
static const IID LNV_IID_IDataObject_ = {
    0x0000010Eu, 0x0000u, 0x0000u, {0xC0u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x46u}
};
static const IID LNV_IID_IEnumFORMATETC_ = {
    0x00000103u, 0x0000u, 0x0000u, {0xC0u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x46u}
};
static const IID LNV_IID_IDropSource_ = {
    0x00000121u, 0x0000u, 0x0000u, {0xC0u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x46u}
};
static const IID LNV_IID_IDragSourceHelper_ = {
    0xDE5BF786u, 0x477Au, 0x11D2u, {0x83u, 0x9Du, 0x00u, 0xC0u, 0x4Fu, 0xD9u, 0x18u, 0xD0u}
};

#if defined(__cplusplus)
#  define LNV_W32D_REFGUID_(g) (g)
#  define LNV_W32D_ADDREF_UNK_(p) ((p)->AddRef())
#  define LNV_W32D_ADDREF_STM_(p) ((p)->AddRef())
#else
#  define LNV_W32D_REFGUID_(g) (&(g))
#  define LNV_W32D_ADDREF_UNK_(p) ((p)->lpVtbl->AddRef(p))
#  define LNV_W32D_ADDREF_STM_(p) ((p)->lpVtbl->AddRef(p))
#endif

typedef struct LnvW32DragFmtEntry_ {
    FORMATETC fmt;
    LnvW32Kind_ kind;
    uint32_t source;                   /* index in mimes, or one of these */
    HGLOBAL made;                      /* of an offer: its content, once somebody has asked for the type */
    HRESULT failed;                    /* or why there is none; S_OK: nobody has asked */
} LnvW32DragFmtEntry_;
#define LNV_W32D_OF_TEXT_  UINT32_MAX          /* payload->text_utf8 */
#define LNV_W32D_OF_FILES_ (UINT32_MAX - 1u)   /* payload->file_paths */
#define LNV_W32D_OF_OFFER_ 0x10000u            /* and the index in payload->offer */

typedef struct LnvW32ExtraDataItem_ {
    FORMATETC fmt;
    STGMEDIUM med;
} LnvW32ExtraDataItem_;

typedef struct LnvW32DragShell_ LnvW32DragShell_;
typedef struct LnvW32EnumFmt_ LnvW32EnumFmt_;

#if defined(__cplusplus)
struct LnvW32DataObjCpp_ : public IDataObject {
    LnvW32DragShell_ *owner;
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppv) override;
    ULONG STDMETHODCALLTYPE AddRef(void) override;
    ULONG STDMETHODCALLTYPE Release(void) override;
    HRESULT STDMETHODCALLTYPE GetData(FORMATETC *fmt, STGMEDIUM *med) override;
    HRESULT STDMETHODCALLTYPE GetDataHere(FORMATETC *fmt, STGMEDIUM *med) override;
    HRESULT STDMETHODCALLTYPE QueryGetData(FORMATETC *fmt) override;
    HRESULT STDMETHODCALLTYPE GetCanonicalFormatEtc(FORMATETC *in, FORMATETC *out) override;
    HRESULT STDMETHODCALLTYPE SetData(FORMATETC *fmt, STGMEDIUM *med, BOOL fRelease) override;
    HRESULT STDMETHODCALLTYPE EnumFormatEtc(DWORD dir, IEnumFORMATETC **ppenum) override;
    HRESULT STDMETHODCALLTYPE DAdvise(FORMATETC *f, DWORD a, IAdviseSink *s, DWORD *c) override;
    HRESULT STDMETHODCALLTYPE DUnadvise(DWORD c) override;
    HRESULT STDMETHODCALLTYPE EnumDAdvise(IEnumSTATDATA **pp) override;
};

struct LnvW32DropSrcCpp_ : public IDropSource {
    LnvW32DragShell_ *owner;
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppv) override;
    ULONG STDMETHODCALLTYPE AddRef(void) override;
    ULONG STDMETHODCALLTYPE Release(void) override;
    HRESULT STDMETHODCALLTYPE QueryContinueDrag(BOOL fEsc, DWORD grfKeyState) override;
    HRESULT STDMETHODCALLTYPE GiveFeedback(DWORD dwEffect) override;
};

struct LnvW32EnumCpp_ : public IEnumFORMATETC {
    LnvW32EnumFmt_ *owner;
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppv) override;
    ULONG STDMETHODCALLTYPE AddRef(void) override;
    ULONG STDMETHODCALLTYPE Release(void) override;
    HRESULT STDMETHODCALLTYPE Next(ULONG celt, FORMATETC *rgelt, ULONG *pceltFetched) override;
    HRESULT STDMETHODCALLTYPE Skip(ULONG celt) override;
    HRESULT STDMETHODCALLTYPE Reset(void) override;
    HRESULT STDMETHODCALLTYPE Clone(IEnumFORMATETC **ppenum) override;
};
#endif

struct LnvW32DragShell_ {
#if defined(__cplusplus)
    LnvW32DataObjCpp_ data_obj;
    LnvW32DropSrcCpp_ drop_src;
#else
    IDataObject data_obj;
    IDropSource drop_src;
#endif
    LONG ref_count;
    LONG cancel_requested;
    LnvPlatform *platform;             /* only used on its thread, and as long as there is a payload */
    DWORD thread;
    bool begun;                        /* Windows has called back: it is our drag now, and not one of another program */
    bool files;                        /* there are files in it, as far as its types say */
    bool files_wanted;                 /* somebody has asked for the files of the offer */
    LONG given;                        /* somebody has got something of it since the button is up; any thread */
    DWORD feedback;                    /* what the target would do, as far as Windows has told */
    LnvDragOutEventData end;           /* what is known about it; `dropped`: the button is up, and it was not Escape */
    CRITICAL_SECTION cs;
    LnvDragPayload_ *payload;          /* NULL once unbound on platform thread */
    LnvW32DragFmtEntry_ *entries;      /* allocated on process heap; immutable after init */
    ULONG entry_count;
    LnvW32ExtraDataItem_ *extra_items; /* Shell private formats set via IDataObject::SetData */
    ULONG extra_count;
    ULONG extra_cap;
};

struct LnvW32EnumFmt_ {
#if defined(__cplusplus)
    LnvW32EnumCpp_ iface;
#else
    IEnumFORMATETC iface;
#endif
    LONG ref_count;
    ULONG pos;
    ULONG count;
    FORMATETC *items;
};

/* What a format of the drag has in it; NULL: nothing. */
static HGLOBAL lnv_w32d_content_(const LnvDragPayload_ *pl, const LnvW32DragFmtEntry_ *ent)
{
    HGLOBAL hg = NULL;
    if (ent->source == LNV_W32D_OF_TEXT_) {
        if (pl->text_utf8 != NULL) (void)lnv_w32_encode_(NULL, ent->kind, (const uint8_t *)pl->text_utf8, pl->text_bytes - 1u, &hg, NULL);
    } else if (ent->source == LNV_W32D_OF_FILES_) {
        const char *const *paths = (const char *const *)pl->file_paths;
        size_t need = 0u;
        if (pl->conv != NULL && pl->conv->files_encode(paths, pl->file_count, NULL, 0u, &need) == LNV_OK) {
            uint8_t *mem;
            hg = GlobalAlloc(GMEM_MOVEABLE, need);
            mem = hg != NULL ? (uint8_t *)GlobalLock(hg) : NULL;
            if (mem != NULL) {
                (void)pl->conv->files_encode(paths, pl->file_count, mem, need, &need);
                GlobalUnlock(hg);
            } else if (hg != NULL) {
                GlobalFree(hg);
                hg = NULL;
            }
        }
    } else if (ent->source < pl->mime_count) {
        const LnvDragMimeItem_ *mi = &pl->mimes[ent->source];
        (void)lnv_w32_encode_(pl->conv, ent->kind, mi->data, mi->size, &hg, NULL);
    }
    return hg;
}

/* ==== IEnumFORMATETC ========================================================================== */

static HRESULT lnv_w32_enum_create_(const FORMATETC *items, ULONG count, ULONG pos, IEnumFORMATETC **out_enum);

static ULONG lnv_w32_enum_addref_impl_(LnvW32EnumFmt_ *e)
{
    return (ULONG)InterlockedIncrement(&e->ref_count);
}

static ULONG lnv_w32_enum_release_impl_(LnvW32EnumFmt_ *e)
{
    LONG r = InterlockedDecrement(&e->ref_count);
    if (r == 0) {
        if (e->items != NULL) HeapFree(GetProcessHeap(), 0, e->items);
        HeapFree(GetProcessHeap(), 0, e);
    }
    return (ULONG)r;
}

static HRESULT lnv_w32_enum_qi_impl_(LnvW32EnumFmt_ *e, REFIID riid, void **ppv)
{
    if (ppv == NULL) return E_POINTER;
    *ppv = NULL;
    if (lnv_w32_iid_is_(riid, &lnv_w32_iid_unknown_) || lnv_w32_iid_is_(riid, &LNV_IID_IEnumFORMATETC_)) {
        *ppv = &e->iface;
        (void)lnv_w32_enum_addref_impl_(e);
        return S_OK;
    }
    return E_NOINTERFACE;
}

static HRESULT lnv_w32_enum_next_impl_(LnvW32EnumFmt_ *e, ULONG celt, FORMATETC *rgelt, ULONG *pceltFetched)
{
    ULONG fetched = 0u;
    if (rgelt == NULL || (celt > 1u && pceltFetched == NULL)) return E_INVALIDARG;
    while (fetched < celt && e->pos < e->count) {
        rgelt[fetched++] = e->items[e->pos++];
    }
    if (pceltFetched != NULL) *pceltFetched = fetched;
    return fetched == celt ? S_OK : S_FALSE;
}

static HRESULT lnv_w32_enum_skip_impl_(LnvW32EnumFmt_ *e, ULONG celt)
{
    if (celt > e->count - e->pos) {
        e->pos = e->count;
        return S_FALSE;
    }
    e->pos += celt;
    return S_OK;
}

static HRESULT lnv_w32_enum_reset_impl_(LnvW32EnumFmt_ *e)
{
    e->pos = 0u;
    return S_OK;
}

static HRESULT lnv_w32_enum_clone_impl_(LnvW32EnumFmt_ *e, IEnumFORMATETC **ppenum)
{
    if (ppenum == NULL) return E_POINTER;
    return lnv_w32_enum_create_(e->items, e->count, e->pos, ppenum);
}

#if defined(__cplusplus)
HRESULT STDMETHODCALLTYPE LnvW32EnumCpp_::QueryInterface(REFIID riid, void **ppv)
{
    return lnv_w32_enum_qi_impl_(owner, riid, ppv);
}
ULONG STDMETHODCALLTYPE LnvW32EnumCpp_::AddRef(void) { return lnv_w32_enum_addref_impl_(owner); }
ULONG STDMETHODCALLTYPE LnvW32EnumCpp_::Release(void) { return lnv_w32_enum_release_impl_(owner); }
HRESULT STDMETHODCALLTYPE LnvW32EnumCpp_::Next(ULONG celt, FORMATETC *rgelt, ULONG *pceltFetched)
{
    return lnv_w32_enum_next_impl_(owner, celt, rgelt, pceltFetched);
}
HRESULT STDMETHODCALLTYPE LnvW32EnumCpp_::Skip(ULONG celt) { return lnv_w32_enum_skip_impl_(owner, celt); }
HRESULT STDMETHODCALLTYPE LnvW32EnumCpp_::Reset(void) { return lnv_w32_enum_reset_impl_(owner); }
HRESULT STDMETHODCALLTYPE LnvW32EnumCpp_::Clone(IEnumFORMATETC **ppenum)
{
    return lnv_w32_enum_clone_impl_(owner, ppenum);
}
#else
static HRESULT STDMETHODCALLTYPE lnv_w32_enum_qi_(IEnumFORMATETC *self, REFIID riid, void **ppv)
{
    return lnv_w32_enum_qi_impl_((LnvW32EnumFmt_ *)self, riid, ppv);
}
static ULONG STDMETHODCALLTYPE lnv_w32_enum_addref_(IEnumFORMATETC *self)
{
    return lnv_w32_enum_addref_impl_((LnvW32EnumFmt_ *)self);
}
static ULONG STDMETHODCALLTYPE lnv_w32_enum_release_(IEnumFORMATETC *self)
{
    return lnv_w32_enum_release_impl_((LnvW32EnumFmt_ *)self);
}
static HRESULT STDMETHODCALLTYPE lnv_w32_enum_next_(IEnumFORMATETC *self, ULONG celt,
                                                    FORMATETC *rgelt, ULONG *pceltFetched)
{
    return lnv_w32_enum_next_impl_((LnvW32EnumFmt_ *)self, celt, rgelt, pceltFetched);
}
static HRESULT STDMETHODCALLTYPE lnv_w32_enum_skip_(IEnumFORMATETC *self, ULONG celt)
{
    return lnv_w32_enum_skip_impl_((LnvW32EnumFmt_ *)self, celt);
}
static HRESULT STDMETHODCALLTYPE lnv_w32_enum_reset_(IEnumFORMATETC *self)
{
    return lnv_w32_enum_reset_impl_((LnvW32EnumFmt_ *)self);
}
static HRESULT STDMETHODCALLTYPE lnv_w32_enum_clone_(IEnumFORMATETC *self, IEnumFORMATETC **ppenum)
{
    return lnv_w32_enum_clone_impl_((LnvW32EnumFmt_ *)self, ppenum);
}
static IEnumFORMATETCVtbl g_lnv_w32_enum_vtbl_ = {
    lnv_w32_enum_qi_,
    lnv_w32_enum_addref_,
    lnv_w32_enum_release_,
    lnv_w32_enum_next_,
    lnv_w32_enum_skip_,
    lnv_w32_enum_reset_,
    lnv_w32_enum_clone_
};
#endif

static HRESULT lnv_w32_enum_create_(const FORMATETC *items, ULONG count, ULONG pos, IEnumFORMATETC **out_enum)
{
    LnvW32EnumFmt_ *e = (LnvW32EnumFmt_ *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(LnvW32EnumFmt_));
    if (e == NULL) return E_OUTOFMEMORY;
#if defined(__cplusplus)
    new (&e->iface) LnvW32EnumCpp_();
    e->iface.owner = e;
#else
    e->iface.lpVtbl = &g_lnv_w32_enum_vtbl_;
#endif
    e->ref_count = 1;
    e->pos = pos;
    e->count = count;
    if (count > 0u) {
        e->items = (FORMATETC *)HeapAlloc(GetProcessHeap(), 0, (size_t)count * sizeof(FORMATETC));
        if (e->items == NULL) {
            HeapFree(GetProcessHeap(), 0, e);
            return E_OUTOFMEMORY;
        }
        memcpy(e->items, items, (size_t)count * sizeof(FORMATETC));
    }
    *out_enum = &e->iface;
    return S_OK;
}

/* ==== Shell lifetime (process heap) =========================================================== */

static ULONG lnv_w32d_shell_addref_(LnvW32DragShell_ *s)
{
    return (ULONG)InterlockedIncrement(&s->ref_count);
}

static ULONG lnv_w32d_shell_release_(LnvW32DragShell_ *s)
{
    LONG r = InterlockedDecrement(&s->ref_count);
    if (r == 0) {
        ULONG i;
        for (i = 0u; i < s->extra_count; ++i) {
            ReleaseStgMedium(&s->extra_items[i].med);
        }
        if (s->extra_items != NULL) HeapFree(GetProcessHeap(), 0, s->extra_items);
        DeleteCriticalSection(&s->cs);
        if (s->entries != NULL) HeapFree(GetProcessHeap(), 0, s->entries);
        HeapFree(GetProcessHeap(), 0, s);
    }
    return (ULONG)r;
}

/* ==== IDataObject ============================================================================= */

#if !defined(__cplusplus)
static LnvW32DragShell_ *lnv_w32d_from_data_(IDataObject *self)
{
    return (LnvW32DragShell_ *)((uint8_t *)self - offsetof(LnvW32DragShell_, data_obj));
}

static LnvW32DragShell_ *lnv_w32d_from_source_(IDropSource *self)
{
    return (LnvW32DragShell_ *)((uint8_t *)self - offsetof(LnvW32DragShell_, drop_src));
}
#endif

static HRESULT lnv_w32d_do_qi_impl_(LnvW32DragShell_ *s, REFIID riid, void **ppv)
{
    if (ppv == NULL) return E_POINTER;
    *ppv = NULL;
    if (lnv_w32_iid_is_(riid, &lnv_w32_iid_unknown_) || lnv_w32_iid_is_(riid, &LNV_IID_IDataObject_)) {
        *ppv = &s->data_obj;
        lnv_w32d_shell_addref_(s);
        return S_OK;
    }
    return E_NOINTERFACE;
}

static int lnv_w32d_find_entry_(const LnvW32DragShell_ *s, const FORMATETC *fmt)
{
    ULONG i;
    if (fmt == NULL || fmt->dwAspect != DVASPECT_CONTENT || (fmt->tymed & TYMED_HGLOBAL) == 0) return -1;
    for (i = 0u; i < s->entry_count; ++i) {
        if (s->entries[i].fmt.cfFormat == fmt->cfFormat) return (int)i;
    }
    return -1;
}

static int lnv_w32d_find_extra_locked_(const LnvW32DragShell_ *s, const FORMATETC *fmt)
{
    ULONG i;
    if (fmt == NULL) return -1;
    for (i = 0u; i < s->extra_count; ++i) {
        const FORMATETC *ef = &s->extra_items[i].fmt;
        if (ef->cfFormat == fmt->cfFormat &&
            ef->dwAspect == fmt->dwAspect &&
            ef->lindex == fmt->lindex &&
            (ef->tymed & fmt->tymed) != 0) {
            return (int)i;
        }
    }
    return -1;
}

static HGLOBAL lnv_w32d_dup_hglobal_(HGLOBAL src)
{
    SIZE_T sz;
    const void *sp;
    HGLOBAL dst;
    void *dp;
    if (src == NULL) return NULL;
    sz = GlobalSize(src);
    if (sz == 0u) return NULL;
    sp = GlobalLock(src);
    if (sp == NULL) return NULL;
    dst = GlobalAlloc(GMEM_MOVEABLE, sz);
    if (dst == NULL) {
        GlobalUnlock(src);
        return NULL;
    }
    dp = GlobalLock(dst);
    if (dp == NULL) {
        GlobalUnlock(src);
        GlobalFree(dst);
        return NULL;
    }
    memcpy(dp, sp, sz);
    GlobalUnlock(dst);
    GlobalUnlock(src);
    return dst;
}

/* Somebody asks for something that the application makes. It stays until the end of the drag: programs ask several times, some of them
 * with every movement of the mouse. A failure stays as well, except for one of memory. */
static HRESULT lnv_w32d_make_(LnvW32DragShell_ *s, LnvW32DragFmtEntry_ *ent, HGLOBAL *out)
{
    LnvPlatform *p = s->platform;
    LnvClipOffer_ *o;
    uint32_t type;
    if (GetCurrentThreadId() != s->thread) return RPC_E_WRONG_THREAD;
    if (s->payload == NULL || p->in_provide) return DV_E_FORMATETC;      /* it is over, or `provide` looks for messages itself */
    o = s->payload->offer;
    type = ent->source - LNV_W32D_OF_OFFER_;
    if (ent->made == NULL && ent->failed == S_OK) {
        LnvStrBuf content;
        LnvResult r;
        ULONG i;
        lnv_strbuf_init(&content, p->allocator);
        r = lnv_clip_offer_provide_(p, o, type, &content);
        for (i = 0u; i < s->entry_count; ++i) {            /* all formats that it is offered in */
            LnvW32DragFmtEntry_ *e = &s->entries[i];
            const char *why = "";
            LnvResult er = r;
            if (e->source != ent->source || e->made != NULL) continue;
            if (er == LNV_OK) {
                er = lnv_w32_encode_(s->payload->conv, e->kind, (const uint8_t *)content.data, content.len, &e->made, &why);
                if (er != LNV_OK) LNV_LOG_WARNF(p->ctx, "platform", "drag: '%s': %s", o->canon[type], why);
            }
            e->failed = er == LNV_OK ? S_OK : (er == LNV_ERR_OUT_OF_MEMORY ? E_OUTOFMEMORY : E_FAIL);
        }
        lnv_strbuf_destroy(&content);
    }
    if (ent->made == NULL) {
        const HRESULT hr = ent->failed;
        if (hr == E_OUTOFMEMORY) ent->failed = S_OK;
        return hr;
    }
    if (lnv_clip_offer_is_files_(o, type)) {
        s->files_wanted = true;
        /* Before that nobody opens them: Explorer asks for the names when the pointer comes over it. */
        if (s->end.dropped && lnv_clip_offer_files_(p, o) != LNV_OK) return E_FAIL;
    }
    *out = lnv_w32d_dup_hglobal_(ent->made);
    return *out != NULL ? S_OK : E_OUTOFMEMORY;
}

static HRESULT lnv_w32d_do_getdata_impl_(LnvW32DragShell_ *s, FORMATETC *fmt, STGMEDIUM *med)
{
    int idx;
    HGLOBAL hg = NULL;
    HRESULT hr = DV_E_FORMATETC;
    if (fmt == NULL || med == NULL) return E_INVALIDARG;
    memset(med, 0, sizeof(*med));
    idx = lnv_w32d_find_entry_(s, fmt);
    if (idx < 0) {
        HRESULT ehr = DV_E_FORMATETC;
        EnterCriticalSection(&s->cs);
        idx = lnv_w32d_find_extra_locked_(s, fmt);
        if (idx >= 0) {
            const STGMEDIUM *src_med = &s->extra_items[idx].med;
            if (src_med->tymed == TYMED_HGLOBAL) {
                HGLOBAL dup = lnv_w32d_dup_hglobal_(src_med->hGlobal);
                if (dup != NULL) {
                    med->tymed = TYMED_HGLOBAL;
                    med->hGlobal = dup;
                    med->pUnkForRelease = NULL;
                    ehr = S_OK;
                } else {
                    ehr = E_OUTOFMEMORY;
                }
            } else if (src_med->tymed == TYMED_ISTREAM && src_med->pstm != NULL) {
                med->tymed = TYMED_ISTREAM;
                med->pstm = src_med->pstm;
                LNV_W32D_ADDREF_STM_(med->pstm);
                med->pUnkForRelease = NULL;
                ehr = S_OK;
            }
        }
        LeaveCriticalSection(&s->cs);
        return ehr;
    }

    if (s->entries[idx].source >= LNV_W32D_OF_OFFER_ && s->entries[idx].source < LNV_W32D_OF_FILES_) {
        hr = lnv_w32d_make_(s, &s->entries[idx], &hg);
    } else {
        /* RFC-0026 §4.2 #2: copy exclusively inside lock into an independent OS HGLOBAL buffer. */
        EnterCriticalSection(&s->cs);
        if (s->payload != NULL) hg = lnv_w32d_content_(s->payload, &s->entries[idx]);
        LeaveCriticalSection(&s->cs);
    }

    if (hg == NULL) return hr;
    InterlockedExchange(&s->given, 1);
    med->tymed = TYMED_HGLOBAL;
    med->hGlobal = hg;
    med->pUnkForRelease = NULL;
    return S_OK;
}

static HRESULT lnv_w32d_do_setdata_impl_(LnvW32DragShell_ *s, FORMATETC *fmt, STGMEDIUM *med, BOOL fRelease)
{
    STGMEDIUM stored;
    FORMATETC stored_fmt;
    int existing;
    if (fmt == NULL || med == NULL) return E_INVALIDARG;
    if (med->tymed != TYMED_HGLOBAL && med->tymed != TYMED_ISTREAM) return DV_E_TYMED;
    if (med->tymed == TYMED_HGLOBAL && med->hGlobal == NULL) return E_INVALIDARG;
    if (med->tymed == TYMED_ISTREAM && med->pstm == NULL) return E_INVALIDARG;

    memset(&stored, 0, sizeof(stored));
    stored_fmt = *fmt;
    stored_fmt.ptd = NULL;
    stored_fmt.tymed = med->tymed;

    if (fRelease) {
        /* Transfer ownership directly so pUnkForRelease keeps helper bitmap/context alive. */
        stored = *med;
    } else if (med->tymed == TYMED_HGLOBAL) {
        if (med->pUnkForRelease != NULL) {
            stored = *med;
            LNV_W32D_ADDREF_UNK_(stored.pUnkForRelease);
        } else {
            HGLOBAL dup = lnv_w32d_dup_hglobal_(med->hGlobal);
            if (dup == NULL) return E_OUTOFMEMORY;
            stored.tymed = TYMED_HGLOBAL;
            stored.hGlobal = dup;
            stored.pUnkForRelease = NULL;
        }
    } else {
        stored = *med;
        LNV_W32D_ADDREF_STM_(stored.pstm);
        if (stored.pUnkForRelease != NULL) LNV_W32D_ADDREF_UNK_(stored.pUnkForRelease);
    }

    EnterCriticalSection(&s->cs);
    existing = lnv_w32d_find_extra_locked_(s, &stored_fmt);
    if (existing >= 0) {
        STGMEDIUM old = s->extra_items[existing].med;
        s->extra_items[existing].fmt = stored_fmt;
        s->extra_items[existing].med = stored;
        LeaveCriticalSection(&s->cs);
        ReleaseStgMedium(&old);
        return S_OK;
    }
    if (s->extra_count >= LNV_W32D_MAX_EXTRA_DATA_) {
        LeaveCriticalSection(&s->cs);
        if (!fRelease) ReleaseStgMedium(&stored);
        return E_OUTOFMEMORY;
    }
    if (s->extra_count == s->extra_cap) {
        ULONG new_cap = s->extra_cap == 0u ? 8u : (s->extra_cap * 2u);
        LnvW32ExtraDataItem_ *na;
        if (new_cap > LNV_W32D_MAX_EXTRA_DATA_) new_cap = LNV_W32D_MAX_EXTRA_DATA_;
        na = (LnvW32ExtraDataItem_ *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY,
                                               (size_t)new_cap * sizeof(LnvW32ExtraDataItem_));
        if (na == NULL) {
            LeaveCriticalSection(&s->cs);
            if (!fRelease) ReleaseStgMedium(&stored);
            return E_OUTOFMEMORY;
        }
        if (s->extra_items != NULL) {
            memcpy(na, s->extra_items, (size_t)s->extra_count * sizeof(LnvW32ExtraDataItem_));
            HeapFree(GetProcessHeap(), 0, s->extra_items);
        }
        s->extra_items = na;
        s->extra_cap = new_cap;
    }
    s->extra_items[s->extra_count].fmt = stored_fmt;
    s->extra_items[s->extra_count].med = stored;
    s->extra_count++;
    LeaveCriticalSection(&s->cs);
    return S_OK;
}

static HRESULT lnv_w32d_do_querygetdata_impl_(LnvW32DragShell_ *s, FORMATETC *fmt)
{
    bool alive;
    if (lnv_w32d_find_entry_(s, fmt) >= 0) {
        EnterCriticalSection(&s->cs);
        alive = (s->payload != NULL);
        LeaveCriticalSection(&s->cs);
        return alive ? S_OK : DV_E_FORMATETC;
    }
    EnterCriticalSection(&s->cs);
    alive = (lnv_w32d_find_extra_locked_(s, fmt) >= 0);
    /* So that our own windows know it again (drop_in_win32.c); it is not in the list for others. */
    if (!alive && fmt != NULL && s->payload != NULL && s->payload->session != NULL) alive = fmt->cfFormat == lnv_w32_own_drag_();
    LeaveCriticalSection(&s->cs);
    return alive ? S_OK : DV_E_FORMATETC;
}

/* What the target has said with IDataObject::SetData; 0: nothing. */
static bool lnv_w32d_told_(LnvW32DragShell_ *s, const WCHAR *name, DWORD *out)
{
    const CLIPFORMAT id = (CLIPFORMAT)RegisterClipboardFormatW(name);
    bool told = false;
    ULONG i;
    *out = DROPEFFECT_NONE;
    EnterCriticalSection(&s->cs);
    for (i = 0u; i < s->extra_count && !told; ++i) {
        const LnvW32ExtraDataItem_ *e = &s->extra_items[i];
        const void *at;
        if (e->fmt.cfFormat != id) continue;
        told = true;                                       /* also if it cannot be read: that is not the same as silence */
        at = e->med.tymed == TYMED_HGLOBAL && GlobalSize(e->med.hGlobal) >= sizeof(*out) ? GlobalLock(e->med.hGlobal) : NULL;
        if (at != NULL) {
            memcpy(out, at, sizeof(*out));
            GlobalUnlock(e->med.hGlobal);
        }
    }
    LeaveCriticalSection(&s->cs);
    return told;
}

static HRESULT lnv_w32d_do_enumfmt_impl_(LnvW32DragShell_ *s, DWORD dir, IEnumFORMATETC **ppenum)
{
    FORMATETC *tmp = NULL;
    ULONG i, total;
    HRESULT hr;
    if (ppenum == NULL) return E_POINTER;
    *ppenum = NULL;
    if (dir != DATADIR_GET) return E_NOTIMPL;
    EnterCriticalSection(&s->cs);
    total = s->entry_count + s->extra_count;
    if (total > 0u) {
        tmp = (FORMATETC *)HeapAlloc(GetProcessHeap(), 0, (size_t)total * sizeof(FORMATETC));
        if (tmp == NULL) {
            LeaveCriticalSection(&s->cs);
            return E_OUTOFMEMORY;
        }
        for (i = 0u; i < s->entry_count; ++i) tmp[i] = s->entries[i].fmt;
        for (i = 0u; i < s->extra_count; ++i) tmp[s->entry_count + i] = s->extra_items[i].fmt;
    }
    LeaveCriticalSection(&s->cs);
    hr = lnv_w32_enum_create_(tmp, total, 0u, ppenum);
    if (tmp != NULL) HeapFree(GetProcessHeap(), 0, tmp);
    return hr;
}

static HRESULT lnv_w32d_ds_qi_impl_(LnvW32DragShell_ *s, REFIID riid, void **ppv)
{
    if (ppv == NULL) return E_POINTER;
    *ppv = NULL;
    if (lnv_w32_iid_is_(riid, &lnv_w32_iid_unknown_) || lnv_w32_iid_is_(riid, &LNV_IID_IDropSource_)) {
        *ppv = &s->drop_src;
        lnv_w32d_shell_addref_(s);
        return S_OK;
    }
    return E_NOINTERFACE;
}

/* Windows calls back while the button is down. */
static void lnv_w32d_goes_on_(LnvW32DragShell_ *s)
{
    if (s->platform == NULL || s->payload == NULL || GetCurrentThreadId() != s->thread) return;
    if (!s->begun) {                   /* only now it is certain that the pointer does not belong to the window any more */
        s->begun = true;
        lnv_platform_drag_emit_cancel_(s->platform, lnv_platform_find_window_(s->platform, s->platform->active_drag_source_wid));
    }
    lnv_platform_drag_frame_(s->platform);
}

static HWND lnv_w32d_src_hwnd_(const LnvPlatformWindow *src)
{
    if (src == NULL || src->surface.window == NULL) return NULL;
    if (src->surface.kind != LNV_NATIVE_SURFACE_WIN32) return NULL;
    return (HWND)src->surface.window;
}

/* The top-level window there; NULL: none. */
static HWND lnv_w32d_window_at_(const LnvPlatform *p, POINT pt)
{
    const HWND there = p->win32_drag_for_test != NULL ? (HWND)p->win32_drag_for_test->window_at((int32_t)pt.x, (int32_t)pt.y) : WindowFromPoint(pt);
    return there != NULL ? GetAncestor(there, GA_ROOT) : NULL;
}

static bool lnv_w32d_is_ours_(const LnvPlatform *p, HWND there)
{
    const LnvPlatformWindow *w;
    for (w = p->windows; w != NULL; w = w->next) {
        if (there == lnv_w32d_src_hwnd_(w)) return true;
    }
    return false;
}

/* The button is released: where that is, before the other program takes its time. */
static void lnv_w32d_where_(LnvW32DragShell_ *s)
{
    const LnvPlatform *p = s->platform;
    const LnvPlatformWindow *src = lnv_platform_find_window_(s->platform, p->active_drag_source_wid);
    const HWND hwnd = src != NULL ? lnv_w32d_src_hwnd_(src) : NULL;
    HWND there;
    bool known;
    POINT pt;
    s->end.dropped = true;
    s->end.outside = false;
    s->end.x = s->end.y = NAN;
    if (p->win32_drag_for_test != NULL) {
        int32_t x = 0, y = 0;
        known = p->win32_drag_for_test->cursor(&x, &y);
        pt.x = x;
        pt.y = y;
    } else {
        known = GetCursorPos(&pt) != FALSE;
    }
    if (!known) return;
    there = lnv_w32d_window_at_(p, pt);
    s->end.outside = there == NULL || !lnv_w32d_is_ours_(p, there);
    if (hwnd != NULL && ScreenToClient(hwnd, &pt)) {
        const float scale = src->scale > 0.0f ? src->scale : 1.0f;
        s->end.x = (float)pt.x / scale;
        s->end.y = (float)pt.y / scale;
    }
}

static HRESULT lnv_w32d_ds_query_continue_impl_(LnvW32DragShell_ *s, BOOL fEsc, DWORD grfKeyState)
{
    if (InterlockedCompareExchange(&s->cancel_requested, 0, 0) != 0 || fEsc) {
        s->begun = true;
        return DRAGDROP_S_CANCEL;
    }
    if ((grfKeyState & (MK_LBUTTON | MK_RBUTTON | MK_MBUTTON)) == 0u) {
        s->begun = true;
        InterlockedExchange(&s->given, 0);      /* who has only looked while the mouse went over it has not taken it */
        if (s->payload != NULL && GetCurrentThreadId() == s->thread) {
            lnv_w32d_where_(s);
            /* Somebody takes it, and has the names of the files already: now they have to be there. */
            if (s->files_wanted && (s->feedback & ~DROPEFFECT_SCROLL) != 0u &&
                lnv_clip_offer_files_(s->platform, s->payload->offer) != LNV_OK) {
                return DRAGDROP_S_CANCEL;
            }
        }
        return DRAGDROP_S_DROP;
    }
    lnv_w32d_goes_on_(s);
    return InterlockedCompareExchange(&s->cancel_requested, 0, 0) != 0 ? DRAGDROP_S_CANCEL : S_OK;   /* the program has ended it now */
}

static HRESULT lnv_w32d_ds_give_feedback_impl_(LnvW32DragShell_ *s, DWORD effect)
{
    s->feedback = effect;
    lnv_w32d_goes_on_(s);
    if (effect != DROPEFFECT_NONE && s->payload != NULL && s->platform->own_drag_moves) {
        (void)SetCursor(LoadCursor(NULL, IDC_ARROW));     /* that of Windows would say that it is copied */
        return S_OK;
    }
    return DRAGDROP_S_USEDEFAULTCURSORS;
}

#if defined(__cplusplus)
HRESULT STDMETHODCALLTYPE LnvW32DataObjCpp_::QueryInterface(REFIID riid, void **ppv)
{
    return lnv_w32d_do_qi_impl_(owner, riid, ppv);
}
ULONG STDMETHODCALLTYPE LnvW32DataObjCpp_::AddRef(void) { return lnv_w32d_shell_addref_(owner); }
ULONG STDMETHODCALLTYPE LnvW32DataObjCpp_::Release(void) { return lnv_w32d_shell_release_(owner); }
HRESULT STDMETHODCALLTYPE LnvW32DataObjCpp_::GetData(FORMATETC *fmt, STGMEDIUM *med)
{
    return lnv_w32d_do_getdata_impl_(owner, fmt, med);
}
HRESULT STDMETHODCALLTYPE LnvW32DataObjCpp_::GetDataHere(FORMATETC *fmt, STGMEDIUM *med)
{
    LNV_UNUSED(fmt);
    LNV_UNUSED(med);
    return E_NOTIMPL;
}
HRESULT STDMETHODCALLTYPE LnvW32DataObjCpp_::QueryGetData(FORMATETC *fmt)
{
    return lnv_w32d_do_querygetdata_impl_(owner, fmt);
}
HRESULT STDMETHODCALLTYPE LnvW32DataObjCpp_::GetCanonicalFormatEtc(FORMATETC *in, FORMATETC *out)
{
    LNV_UNUSED(in);
    if (out != NULL) out->ptd = NULL;
    return E_NOTIMPL;
}
HRESULT STDMETHODCALLTYPE LnvW32DataObjCpp_::SetData(FORMATETC *fmt, STGMEDIUM *med, BOOL fRelease)
{
    return lnv_w32d_do_setdata_impl_(owner, fmt, med, fRelease);
}
HRESULT STDMETHODCALLTYPE LnvW32DataObjCpp_::EnumFormatEtc(DWORD dir, IEnumFORMATETC **ppenum)
{
    return lnv_w32d_do_enumfmt_impl_(owner, dir, ppenum);
}
HRESULT STDMETHODCALLTYPE LnvW32DataObjCpp_::DAdvise(FORMATETC *f, DWORD a, IAdviseSink *s, DWORD *c)
{
    LNV_UNUSED(f);
    LNV_UNUSED(a);
    LNV_UNUSED(s);
    LNV_UNUSED(c);
    return OLE_E_ADVISENOTSUPPORTED;
}
HRESULT STDMETHODCALLTYPE LnvW32DataObjCpp_::DUnadvise(DWORD c)
{
    LNV_UNUSED(c);
    return OLE_E_ADVISENOTSUPPORTED;
}
HRESULT STDMETHODCALLTYPE LnvW32DataObjCpp_::EnumDAdvise(IEnumSTATDATA **pp)
{
    LNV_UNUSED(pp);
    return OLE_E_ADVISENOTSUPPORTED;
}

HRESULT STDMETHODCALLTYPE LnvW32DropSrcCpp_::QueryInterface(REFIID riid, void **ppv)
{
    return lnv_w32d_ds_qi_impl_(owner, riid, ppv);
}
ULONG STDMETHODCALLTYPE LnvW32DropSrcCpp_::AddRef(void) { return lnv_w32d_shell_addref_(owner); }
ULONG STDMETHODCALLTYPE LnvW32DropSrcCpp_::Release(void) { return lnv_w32d_shell_release_(owner); }
HRESULT STDMETHODCALLTYPE LnvW32DropSrcCpp_::QueryContinueDrag(BOOL fEsc, DWORD grfKeyState)
{
    return lnv_w32d_ds_query_continue_impl_(owner, fEsc, grfKeyState);
}
HRESULT STDMETHODCALLTYPE LnvW32DropSrcCpp_::GiveFeedback(DWORD dwEffect)
{
    return lnv_w32d_ds_give_feedback_impl_(owner, dwEffect);
}
#else
static HRESULT STDMETHODCALLTYPE lnv_w32d_do_qi_(IDataObject *self, REFIID riid, void **ppv)
{
    return lnv_w32d_do_qi_impl_(lnv_w32d_from_data_(self), riid, ppv);
}
static ULONG STDMETHODCALLTYPE lnv_w32d_do_addref_(IDataObject *self)
{
    return lnv_w32d_shell_addref_(lnv_w32d_from_data_(self));
}
static ULONG STDMETHODCALLTYPE lnv_w32d_do_release_(IDataObject *self)
{
    return lnv_w32d_shell_release_(lnv_w32d_from_data_(self));
}
static HRESULT STDMETHODCALLTYPE lnv_w32d_do_getdata_(IDataObject *self, FORMATETC *fmt, STGMEDIUM *med)
{
    return lnv_w32d_do_getdata_impl_(lnv_w32d_from_data_(self), fmt, med);
}
static HRESULT STDMETHODCALLTYPE lnv_w32d_do_getdatahere_(IDataObject *self, FORMATETC *fmt, STGMEDIUM *med)
{
    LNV_UNUSED(self);
    LNV_UNUSED(fmt);
    LNV_UNUSED(med);
    return E_NOTIMPL;
}
static HRESULT STDMETHODCALLTYPE lnv_w32d_do_querygetdata_(IDataObject *self, FORMATETC *fmt)
{
    return lnv_w32d_do_querygetdata_impl_(lnv_w32d_from_data_(self), fmt);
}
static HRESULT STDMETHODCALLTYPE lnv_w32d_do_getcanonical_(IDataObject *self, FORMATETC *in, FORMATETC *out)
{
    LNV_UNUSED(self);
    LNV_UNUSED(in);
    if (out != NULL) out->ptd = NULL;
    return E_NOTIMPL;
}
static HRESULT STDMETHODCALLTYPE lnv_w32d_do_setdata_(IDataObject *self, FORMATETC *fmt, STGMEDIUM *med, BOOL fRelease)
{
    return lnv_w32d_do_setdata_impl_(lnv_w32d_from_data_(self), fmt, med, fRelease);
}
static HRESULT STDMETHODCALLTYPE lnv_w32d_do_enumfmt_(IDataObject *self, DWORD dir, IEnumFORMATETC **ppenum)
{
    return lnv_w32d_do_enumfmt_impl_(lnv_w32d_from_data_(self), dir, ppenum);
}
static HRESULT STDMETHODCALLTYPE lnv_w32d_do_dadvise_(IDataObject *self, FORMATETC *f, DWORD a, IAdviseSink *s, DWORD *c)
{
    LNV_UNUSED(self);
    LNV_UNUSED(f);
    LNV_UNUSED(a);
    LNV_UNUSED(s);
    LNV_UNUSED(c);
    return OLE_E_ADVISENOTSUPPORTED;
}
static HRESULT STDMETHODCALLTYPE lnv_w32d_do_dunadvise_(IDataObject *self, DWORD c)
{
    LNV_UNUSED(self);
    LNV_UNUSED(c);
    return OLE_E_ADVISENOTSUPPORTED;
}
static HRESULT STDMETHODCALLTYPE lnv_w32d_do_enumdadvise_(IDataObject *self, IEnumSTATDATA **pp)
{
    LNV_UNUSED(self);
    LNV_UNUSED(pp);
    return OLE_E_ADVISENOTSUPPORTED;
}
static IDataObjectVtbl g_lnv_w32d_do_vtbl_ = {
    lnv_w32d_do_qi_,
    lnv_w32d_do_addref_,
    lnv_w32d_do_release_,
    lnv_w32d_do_getdata_,
    lnv_w32d_do_getdatahere_,
    lnv_w32d_do_querygetdata_,
    lnv_w32d_do_getcanonical_,
    lnv_w32d_do_setdata_,
    lnv_w32d_do_enumfmt_,
    lnv_w32d_do_dadvise_,
    lnv_w32d_do_dunadvise_,
    lnv_w32d_do_enumdadvise_
};

static HRESULT STDMETHODCALLTYPE lnv_w32d_ds_qi_(IDropSource *self, REFIID riid, void **ppv)
{
    return lnv_w32d_ds_qi_impl_(lnv_w32d_from_source_(self), riid, ppv);
}
static ULONG STDMETHODCALLTYPE lnv_w32d_ds_addref_(IDropSource *self)
{
    return lnv_w32d_shell_addref_(lnv_w32d_from_source_(self));
}
static ULONG STDMETHODCALLTYPE lnv_w32d_ds_release_(IDropSource *self)
{
    return lnv_w32d_shell_release_(lnv_w32d_from_source_(self));
}
static HRESULT STDMETHODCALLTYPE lnv_w32d_ds_query_continue_(IDropSource *self, BOOL fEsc, DWORD grfKeyState)
{
    return lnv_w32d_ds_query_continue_impl_(lnv_w32d_from_source_(self), fEsc, grfKeyState);
}
static HRESULT STDMETHODCALLTYPE lnv_w32d_ds_give_feedback_(IDropSource *self, DWORD dwEffect)
{
    return lnv_w32d_ds_give_feedback_impl_(lnv_w32d_from_source_(self), dwEffect);
}
static IDropSourceVtbl g_lnv_w32d_ds_vtbl_ = {
    lnv_w32d_ds_qi_,
    lnv_w32d_ds_addref_,
    lnv_w32d_ds_release_,
    lnv_w32d_ds_query_continue_,
    lnv_w32d_ds_give_feedback_
};
#endif

static void lnv_w32d_add_entry_(LnvW32DragShell_ *s, UINT id, LnvW32Kind_ kind, uint32_t source)
{
    LnvW32DragFmtEntry_ *e;
    ULONG i;
    for (i = 0u; i < s->entry_count; ++i) {
        if (s->entries[i].fmt.cfFormat == (CLIPFORMAT)id) return;
    }
    e = &s->entries[s->entry_count++];
    e->fmt.cfFormat = (CLIPFORMAT)id;
    e->fmt.dwAspect = DVASPECT_CONTENT;
    e->fmt.lindex = -1;
    e->fmt.tymed = TYMED_HGLOBAL;
    e->kind = kind;
    e->source = source;
}

/* The types that the application makes; they come last, so what is there already is taken first. */
static LnvResult lnv_w32d_add_offer_(LnvPlatform *p, LnvW32DragShell_ *s, const LnvClipOffer_ *o)
{
    uint32_t i, k;
    for (i = 0u; i < o->offer.type_count; ++i) {
        LnvW32Format_ fmts[LNV_W32_FORMATS_PER_TYPE_];
        const uint32_t n = lnv_w32_formats_of_(o->canon[i], fmts);
        if (n == 0u) {
            return lnv_platform_fail_(p, LNV_ERR_IO, "lnv_platform_start_drag: Windows has no room for the name '%s'", o->canon[i]);
        }
        for (k = 0u; k < n; ++k) lnv_w32d_add_entry_(s, fmts[k].id, fmts[k].kind, LNV_W32D_OF_OFFER_ + i);
    }
    return LNV_OK;
}

static LnvW32DragShell_ *lnv_w32d_shell_create_(LnvPlatform *p, LnvDragPayload_ *pl, LnvResult *out_err)
{
    LnvW32DragShell_ *s;
    size_t max_entries = 2u;
    size_t mime_slots = 0u;
    size_t entries_bytes = 0u;
    uint32_t i, k, n;
    const uint32_t offered = pl->offer != NULL ? pl->offer->offer.type_count : 0u;     /* at most 64 */

    if (out_err != NULL) *out_err = LNV_ERR_OUT_OF_MEMORY;
    if (lnv_mul_overflow_size((size_t)pl->mime_count + offered, LNV_W32_FORMATS_PER_TYPE_, &mime_slots) ||
        lnv_add_overflow_size(max_entries, mime_slots, &max_entries) ||
        lnv_mul_overflow_size(max_entries, sizeof(LnvW32DragFmtEntry_), &entries_bytes)) {
        return NULL;
    }
    s = (LnvW32DragShell_ *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(LnvW32DragShell_));
    if (s == NULL) return NULL;
#if defined(__cplusplus)
    new (&s->data_obj) LnvW32DataObjCpp_();
    s->data_obj.owner = s;
    new (&s->drop_src) LnvW32DropSrcCpp_();
    s->drop_src.owner = s;
#else
    s->data_obj.lpVtbl = &g_lnv_w32d_do_vtbl_;
    s->drop_src.lpVtbl = &g_lnv_w32d_ds_vtbl_;
#endif
    s->ref_count = 1;
    s->platform = p;
    s->thread = GetCurrentThreadId();
    InitializeCriticalSection(&s->cs);
    s->payload = pl;
    s->entries = (LnvW32DragFmtEntry_ *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, entries_bytes);
    if (s->entries == NULL) {
        lnv_w32d_shell_release_(s);
        return NULL;
    }
    if (pl->text_utf8 != NULL) lnv_w32d_add_entry_(s, CF_UNICODETEXT, LNV_W32_TEXT_, LNV_W32D_OF_TEXT_);
    if (pl->file_count > 0u) lnv_w32d_add_entry_(s, CF_HDROP, LNV_W32_FILES_, LNV_W32D_OF_FILES_);
    for (i = 0u; i < pl->mime_count; ++i) {
        const LnvDragMimeItem_ *mi = &pl->mimes[i];
        LnvW32Format_ fmts[LNV_W32_FORMATS_PER_TYPE_];
        n = lnv_w32_formats_of_(mi->canon_mime, fmts);
        for (k = 0u; k < n; ++k) {
            LnvW32Kind_ kind = fmts[k].kind;
            if (kind == LNV_W32_DIBV5_ || kind == LNV_W32_DIB_) {
                /* Nobody makes CF_DIB from CF_DIBV5 in a drag, so there are both (41#16); the other way round nothing is gained. */
                const char *why = NULL;
                uint32_t head = 0u;
                LnvResult br = lnv_clip_bmp_inspect_(mi->data, mi->size, &head, NULL, NULL, &why);
                if (br != LNV_OK) {
                    if (p != NULL) (void)lnv_platform_fail_(p, br, "lnv_platform_start_drag: image/bmp: %s", why);
                    if (out_err != NULL) *out_err = br;
                    lnv_w32d_shell_release_(s);
                    return NULL;
                }
                if (kind == LNV_W32_DIBV5_ && head < 124u) continue;
            } else if (kind == LNV_W32_FILES_) {
                HGLOBAL hg = NULL;                                 /* only if the list has nothing else in it */
                if (lnv_w32_encode_(pl->conv, kind, mi->data, mi->size, &hg, NULL) != LNV_OK) continue;
                GlobalFree(hg);
            } else if (kind == LNV_W32_HTML_ && pl->conv == NULL) {
                continue;
            }
            lnv_w32d_add_entry_(s, fmts[k].id, kind, i);
        }
    }
    s->files = pl->file_count > 0u;
    for (i = 0u; i < pl->mime_count; ++i) s->files = s->files || strcmp(pl->mimes[i].canon_mime, "text/uri-list") == 0;
    for (i = 0u; i < offered; ++i) s->files = s->files || lnv_clip_offer_is_files_(pl->offer, i);
    if (pl->offer != NULL) {
        const LnvResult r = lnv_w32d_add_offer_(p, s, pl->offer);
        if (r != LNV_OK) {
            if (out_err != NULL) *out_err = r;
            lnv_w32d_shell_release_(s);
            return NULL;
        }
    }
    return s;
}

static void lnv_w32d_shell_unbind_(LnvW32DragShell_ *s)
{
    ULONG i;
    if (s == NULL) return;
    EnterCriticalSection(&s->cs);
    s->payload = NULL;
    LeaveCriticalSection(&s->cs);
    for (i = 0u; i < s->entry_count; ++i) {                 /* somebody can keep the object for longer than the drag */
        if (s->entries[i].made != NULL) GlobalFree(s->entries[i].made);
        s->entries[i].made = NULL;
    }
}

static LnvDragAction lnv_w32d_effect_to_action_(DWORD eff)
{
    if ((eff & DROPEFFECT_MOVE) != 0u) return LNV_DRAG_ACTION_MOVE;
    if ((eff & DROPEFFECT_LINK) != 0u) return LNV_DRAG_ACTION_LINK;
    if ((eff & DROPEFFECT_COPY) != 0u) return LNV_DRAG_ACTION_COPY;
    return LNV_DRAG_ACTION_NONE;
}

/* What has become of the content, after the button was released over somebody. A target can move files itself, as Explorer does; then
 * the source must not delete anything. Only if both what DoDragDrop returns and what the target has told the object are "moved", it has
 * to: https://learn.microsoft.com/en-us/windows/win32/shell/datascenarios#handling-optimized-move-operations
 * That is a rule of the shell, for files. Programs that take text or pictures can be older than it, or not know it, and tell the object
 * nothing; there the rule of OLE is all there is: DROPEFFECT_MOVE means that the source has to delete it. */
static LnvDragAction lnv_w32d_outcome_(LnvW32DragShell_ *s, LnvDragAction allowed, DWORD effect, bool *out_remove)
{
    DWORD performed, logical;
    const bool told = lnv_w32d_told_(s, L"Performed DropEffect", &performed);
    LnvDragAction action = lnv_w32d_effect_to_action_(effect);
    bool moved;
    (void)lnv_w32d_told_(s, L"Logical Performed DropEffect", &logical);            /* what the user sees */
    moved = action == LNV_DRAG_ACTION_MOVE || lnv_w32d_effect_to_action_(performed) == LNV_DRAG_ACTION_MOVE ||
            lnv_w32d_effect_to_action_(logical) == LNV_DRAG_ACTION_MOVE;
    if (moved && (allowed & LNV_DRAG_ACTION_MOVE) == 0u) {
        *out_remove = false;
        return LNV_DRAG_ACTION_COPY;                       /* a mistake of that program */
    }
    /* Whoever has asked for nothing since the drop has nothing, whatever it returns. Browsers read everything when the drag comes in, and
     * answer "moved" for a page that does not want it. */
    if (!told && !s->files && InterlockedCompareExchange(&s->given, 0, 0) != 0) performed = effect;
    *out_remove = (effect & ~DROPEFFECT_SCROLL) == DROPEFFECT_MOVE && (performed & ~DROPEFFECT_SCROLL) == DROPEFFECT_MOVE;
    if (moved) return LNV_DRAG_ACTION_MOVE;
    if (action == LNV_DRAG_ACTION_NONE) action = lnv_w32d_effect_to_action_(logical);
    if (action == LNV_DRAG_ACTION_NONE) action = lnv_w32d_effect_to_action_(performed);
    return action;
}

bool lnv_win32_window_covered_(const LnvPlatformWindow *w, LnvVec2 at, bool *out_ours)
{
    const HWND own = lnv_w32d_src_hwnd_(w);
    const float scale = (own != NULL && w->scale > 0.0f && isfinite(w->scale)) ? w->scale : 1.0f;
    double px, py;
    HWND there;
    POINT pt;
    *out_ours = false;
    if (own == NULL || !isfinite(at.x) || !isfinite(at.y)) return false;
    px = floor((double)at.x * (double)scale);
    py = floor((double)at.y * (double)scale);
    if (!isfinite(px) || !isfinite(py)) return false;
    if (px < (double)LONG_MIN) px = (double)LONG_MIN;
    else if (px > (double)LONG_MAX) px = (double)LONG_MAX;
    if (py < (double)LONG_MIN) py = (double)LONG_MIN;
    else if (py > (double)LONG_MAX) py = (double)LONG_MAX;
    pt.x = (LONG)px;
    pt.y = (LONG)py;
    if (!ClientToScreen(own, &pt)) return false;
    there = lnv_w32d_window_at_(w->platform, pt);
    if (there == NULL) return false;
    *out_ours = lnv_w32d_is_ours_(w->platform, there);
    return there != GetAncestor(own, GA_ROOT);
}

/* ---- The timer --------------------------------------------------------------------------------------------------------
 * While the mouse rests, Windows calls back only now and then; but it hands out the messages of the thread during DoDragDrop, those of
 * timers among them. */

#define LNV_W32D_TIMER_PROP_ L"Lunivect.Drag"

static void CALLBACK lnv_w32d_tick_(HWND hwnd, UINT msg, UINT_PTR id, DWORD time)
{
    LnvW32DragShell_ *s = (LnvW32DragShell_ *)GetPropW(hwnd, LNV_W32D_TIMER_PROP_);
    LNV_UNUSED(msg);
    LNV_UNUSED(time);
    if (s != NULL && (UINT_PTR)s == id) lnv_w32d_goes_on_(s);      /* a late message can come when the drag is over */
}

static void lnv_w32d_timer_(LnvW32DragShell_ *s, HWND hwnd, bool on)
{
    if (hwnd == NULL) return;
    if (!on) {
        (void)KillTimer(hwnd, (UINT_PTR)s);
        (void)RemovePropW(hwnd, LNV_W32D_TIMER_PROP_);
    } else if (SetPropW(hwnd, LNV_W32D_TIMER_PROP_, (HANDLE)s)) {
        (void)SetTimer(hwnd, (UINT_PTR)s, USER_TIMER_MINIMUM, lnv_w32d_tick_);   /* without it there are fewer frames */
    }
}

static void lnv_w32d_clamp_hotspot_(int32_t hx_dip, int32_t hy_dip, float eff_scale,
                                    uint32_t w, uint32_t h, LONG *out_x, LONG *out_y)
{
    double hxd = floor((double)hx_dip * (double)eff_scale + 0.5);
    double hyd = floor((double)hy_dip * (double)eff_scale + 0.5);
    double max_x = (double)(w > 0u ? w - 1u : 0u);
    double max_y = (double)(h > 0u ? h - 1u : 0u);
    if (!isfinite(hxd) || hxd < 0.0) hxd = 0.0;
    else if (hxd > max_x) hxd = max_x;
    if (!isfinite(hyd) || hyd < 0.0) hyd = 0.0;
    else if (hyd > max_y) hyd = max_y;
    *out_x = (LONG)hxd;
    *out_y = (LONG)hyd;
}

static HRESULT lnv_w32d_attach_preview_(LnvW32DragShell_ *s, const LnvDragPayload_ *pl, float scale)
{
    IDragSourceHelper *helper = NULL;
    BITMAPINFO bi;
    void *bits = NULL;
    HBITMAP hbmp = NULL;
    SHDRAGIMAGE shdi;
    uint32_t w, h, y, x;
    float eff_scale = (scale > 0.0f && isfinite(scale)) ? scale : 1.0f;
    LONG hx, hy;
    HRESULT hr;

    if (s == NULL || pl == NULL || pl->preview_rgba8 == NULL || pl->preview_w == 0u || pl->preview_h == 0u) {
        return S_OK;
    }
    hr = CoCreateInstance(LNV_W32D_REFGUID_(lnv_w32_clsid_drag_drop_helper_), NULL, CLSCTX_INPROC_SERVER,
                          LNV_W32D_REFGUID_(LNV_IID_IDragSourceHelper_), (void **)&helper);
    if (FAILED(hr) || helper == NULL) return FAILED(hr) ? hr : E_FAIL;

    w = pl->preview_w;
    h = pl->preview_h;
    memset(&bi, 0, sizeof(bi));
    bi.bmiHeader.biSize = (DWORD)sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = (LONG)w;
    bi.bmiHeader.biHeight = (LONG)h; /* bottom-up DIB for widest IDragSourceHelper compatibility */
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    hbmp = CreateDIBSection(NULL, &bi, DIB_RGB_COLORS, &bits, NULL, 0u);
    if (hbmp == NULL || bits == NULL) {
        if (hbmp != NULL) DeleteObject(hbmp);
#if defined(__cplusplus)
        helper->Release();
#else
        helper->lpVtbl->Release(helper);
#endif
        return E_OUTOFMEMORY;
    }

    for (y = 0u; y < h; ++y) {
        const uint8_t *src_row = pl->preview_rgba8 + (size_t)y * (size_t)w * 4u;
        uint8_t *dst_row = (uint8_t *)bits + (size_t)(h - 1u - y) * (size_t)w * 4u;
        for (x = 0u; x < w; ++x) {
            uint32_t r = src_row[x * 4u + 0u];
            uint32_t g = src_row[x * 4u + 1u];
            uint32_t b = src_row[x * 4u + 2u];
            uint32_t a = src_row[x * 4u + 3u];
            dst_row[x * 4u + 0u] = (uint8_t)((b * a + 127u) / 255u);
            dst_row[x * 4u + 1u] = (uint8_t)((g * a + 127u) / 255u);
            dst_row[x * 4u + 2u] = (uint8_t)((r * a + 127u) / 255u);
            dst_row[x * 4u + 3u] = (uint8_t)a;
        }
    }

    lnv_w32d_clamp_hotspot_(pl->preview_hotspot_x_dip, pl->preview_hotspot_y_dip, eff_scale, w, h, &hx, &hy);

    memset(&shdi, 0, sizeof(shdi));
    shdi.sizeDragImage.cx = (LONG)w;
    shdi.sizeDragImage.cy = (LONG)h;
    shdi.ptOffset.x = hx;
    shdi.ptOffset.y = hy;
    shdi.hbmpDragImage = hbmp;
    shdi.crColorKey = CLR_NONE;

#if defined(__cplusplus)
    hr = helper->InitializeFromBitmap(&shdi, &s->data_obj);
    helper->Release();
#else
    hr = helper->lpVtbl->InitializeFromBitmap(helper, &shdi, &s->data_obj);
    helper->lpVtbl->Release(helper);
#endif
    if (FAILED(hr)) {
        DeleteObject(hbmp);
    }
    return hr;
}

static uint32_t lnv_w32d_query_logical_buttons_(void)
{
    uint32_t mask = 0u;
    bool swap = GetSystemMetrics(SM_SWAPBUTTON) != 0;
    if ((GetAsyncKeyState(swap ? VK_RBUTTON : VK_LBUTTON) & 0x8000) != 0) mask |= MK_LBUTTON;
    if ((GetAsyncKeyState(swap ? VK_LBUTTON : VK_RBUTTON) & 0x8000) != 0) mask |= MK_RBUTTON;
    if ((GetAsyncKeyState(VK_MBUTTON) & 0x8000) != 0) mask |= MK_MBUTTON;
    return mask;
}

static uint32_t lnv_w32d_post_released_buttons_(HWND hwnd, uint32_t init_mask, uint32_t now_mask)
{
    uint32_t released = init_mask & ~now_mask;
    uint32_t posted = 0u;
    POINT pt;
    WPARAM wp;
    LPARAM lp;
    if (released == 0u || hwnd == NULL || !IsWindow(hwnd)) return 0u;
    memset(&pt, 0, sizeof(pt));
    if (GetCursorPos(&pt)) (void)ScreenToClient(hwnd, &pt);
    wp = (WPARAM)(now_mask & (MK_LBUTTON | MK_RBUTTON | MK_MBUTTON));
    if ((GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0) wp |= MK_CONTROL;
    if ((GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0) wp |= MK_SHIFT;
    lp = MAKELPARAM((short)pt.x, (short)pt.y);
    if ((released & MK_LBUTTON) != 0u && PostMessageW(hwnd, WM_LBUTTONUP, wp, lp)) posted |= MK_LBUTTON;
    if ((released & MK_RBUTTON) != 0u && PostMessageW(hwnd, WM_RBUTTONUP, wp, lp)) posted |= MK_RBUTTON;
    if ((released & MK_MBUTTON) != 0u && PostMessageW(hwnd, WM_MBUTTONUP, wp, lp)) posted |= MK_MBUTTON;
    return posted;
}

/* The buttons that were pressed as far as the application knows. If one is up by now, DoDragDrop takes away the message that says so. */
static uint32_t lnv_w32d_known_buttons_(const LnvPlatformWindow *src)
{
    uint32_t mask = 0u;
    if ((src->pointer_buttons_down & LNV_BUTTON_MASK(LNV_BUTTON_LEFT)) != 0u) mask |= MK_LBUTTON;
    if ((src->pointer_buttons_down & LNV_BUTTON_MASK(LNV_BUTTON_RIGHT)) != 0u) mask |= MK_RBUTTON;
    if ((src->pointer_buttons_down & LNV_BUTTON_MASK(LNV_BUTTON_MIDDLE)) != 0u) mask |= MK_MBUTTON;
    return mask;
}

LnvResult lnv_win32_start_drag_(LnvPlatform *p, LnvPlatformWindow *src, uint64_t drag_id,
                                LnvDragPayload_ *payload, bool *out_is_sync)
{
    APTTYPE apt_type = APTTYPE_CURRENT;
    APTTYPEQUALIFIER apt_qual = APTTYPEQUALIFIER_NONE;
    HRESULT apt_hr;
    bool did_ole_init = false;
    LnvW32DragShell_ *shell;
    HWND src_hwnd;
    uint32_t init_buttons;
    uint32_t now_buttons;
    DWORD allowed_eff;
    DWORD out_eff = DROPEFFECT_NONE;
    HRESULT hr;
    LnvDragOutEventData end;
    const bool is_new = payload->offer != NULL || payload->session != NULL;
    bool begun;

    memset(&end, 0, sizeof(end));
    end.drag_id = drag_id;
    if (out_is_sync != NULL) *out_is_sync = true;
    /* DoDragDrop follows the mouse: with a finger or a pen it would let go at once. Not for the log: App asks each time. */
    if (is_new && src->last_pointer_type != LNV_POINTER_MOUSE) return LNV_ERR_UNSUPPORTED;

    apt_hr = CoGetApartmentType(&apt_type, &apt_qual);
    if (SUCCEEDED(apt_hr) && apt_type != APTTYPE_STA && apt_type != APTTYPE_MAINSTA) {
        return lnv_platform_fail_(p, LNV_ERR_PRECONDITION,
                                  "lnv_platform_start_drag: COM apartment must be STA (not MTA)");
    }
    /* Always pair OleInitialize/OleUninitialize (ref-counted): COM-only STA via CoInitializeEx does not
     * initialize OLE drag-and-drop, and SDL3's WIN_VideoInit ignores OleInitialize failures. */
    {
        HRESULT ihr = OleInitialize(NULL);
        if (FAILED(ihr)) {
            return lnv_platform_fail_(p, LNV_ERR_PRECONDITION,
                                      "lnv_platform_start_drag: OleInitialize failed (0x%08lx)", (unsigned long)ihr);
        }
        did_ole_init = true;
    }

    {
        LnvResult shell_err = LNV_ERR_OUT_OF_MEMORY;
        shell = lnv_w32d_shell_create_(p, payload, &shell_err);
        if (shell == NULL) {
            if (did_ole_init) OleUninitialize();
            if (shell_err == LNV_ERR_OUT_OF_MEMORY) {
                return lnv_platform_fail_(p, LNV_ERR_OUT_OF_MEMORY, "lnv_platform_start_drag: out of memory");
            }
            return shell_err;
        }
    }
    if (payload->preview_rgba8 != NULL) {
        float scale = (src != NULL && src->scale > 0.0f) ? src->scale : 1.0f;
        (void)lnv_w32d_attach_preview_(shell, payload, scale);
    }
    src_hwnd = lnv_w32d_src_hwnd_(src);
    init_buttons = lnv_w32d_query_logical_buttons_() | lnv_w32d_known_buttons_(src);
    allowed_eff = lnv_w32_effects_of_(payload->allowed_actions);

    p->in_drag_modal = true;
    p->own_drag_moves = false;
    p->drag_frame_ns = 0;
    p->win32_drag_shell = shell;
    if (is_new) lnv_w32d_timer_(shell, src_hwnd, true);
    if (p->win32_drag_for_test != NULL) {
        uint32_t eff = 0u;
        hr = (HRESULT)p->win32_drag_for_test->do_drag(&shell->data_obj, &shell->drop_src, (uint32_t)allowed_eff, &eff);
        out_eff = (DWORD)eff;
    } else {
        hr = DoDragDrop(&shell->data_obj, &shell->drop_src, allowed_eff, &out_eff);
    }
    if (is_new) lnv_w32d_timer_(shell, src_hwnd, false);
    p->win32_drag_shell = NULL;
    p->in_drag_modal = false;
    begun = shell->begun;
    src = lnv_platform_find_window_(p, p->active_drag_source_wid);               /* NULL: the application has closed it meanwhile */
    if (payload->offer != NULL && payload->offer->files_result != LNV_OK) {
        end.result = payload->offer->files_result;                               /* as if nothing was dropped */
    } else if (hr == DRAGDROP_S_DROP) {
        end = shell->end;
        end.drag_id = drag_id;
        end.action = lnv_w32d_outcome_(shell, payload->allowed_actions, out_eff, &end.remove_source);
        end.accepted = end.action != LNV_DRAG_ACTION_NONE;
    } else if (hr != DRAGDROP_S_CANCEL) {
        end.result = LNV_ERR_IO;
    }

    /* Unbind payload under lock BEFORE freeing on platform thread (RFC-0026 §4.2 #2). */
    lnv_w32d_shell_unbind_(shell);
    lnv_w32d_shell_release_(shell);
    if (did_ole_init) OleUninitialize();

    /* Another program drags something, or hangs while it does. Not for the log if App asks: it goes on asking. */
    if (hr == E_FAIL && !begun) {
        return is_new ? LNV_ERR_BUSY : lnv_platform_fail_(p, LNV_ERR_BUSY, "lnv_platform_start_drag: another program is dragging something");
    }

    /* DoDragDrop swallows WM_*BUTTONUP; synthesize release on src window if button is already up. */
    now_buttons = lnv_w32d_query_logical_buttons_();
    (void)lnv_w32d_post_released_buttons_(src_hwnd, init_buttons, now_buttons);
    lnv_platform_drag_emit_cancel_(p, src);                                      /* it was over before Windows has asked for anything */
    lnv_platform_drag_end_(p, &end);
    return LNV_OK;
}

LnvResult lnv_win32_cancel_drag_(LnvPlatform *p, uint64_t drag_id)
{
    LnvW32DragShell_ *shell;
    if (p == NULL || p->active_drag_id != drag_id || p->win32_drag_shell == NULL) {
        return LNV_ERR_NOT_FOUND;
    }
    shell = (LnvW32DragShell_ *)p->win32_drag_shell;
    InterlockedExchange(&shell->cancel_requested, 1);
    return LNV_OK;
}

void lnv_win32_cleanup_drag_(LnvPlatform *p, uint64_t drag_id)
{
    LNV_UNUSED(drag_id);
    if (p != NULL && p->win32_drag_shell != NULL) {
        LnvW32DragShell_ *shell = (LnvW32DragShell_ *)p->win32_drag_shell;
        InterlockedExchange(&shell->cancel_requested, 1);
        lnv_w32d_shell_unbind_(shell);
    }
}

void *lnv_win32_drag_create_shell_for_test_(LnvDragPayload_ *payload)
{
    return payload != NULL ? lnv_w32d_shell_create_(NULL, payload, NULL) : NULL;
}

void lnv_win32_drag_unbind_shell_for_test_(void *shell)
{
    lnv_w32d_shell_unbind_((LnvW32DragShell_ *)shell);
}

void lnv_win32_drag_release_shell_for_test_(void *shell)
{
    if (shell != NULL) lnv_w32d_shell_release_((LnvW32DragShell_ *)shell);
}

int32_t lnv_win32_drag_attach_preview_for_test_(void *shell, const LnvDragPayload_ *payload,
                                                float scale, uint32_t *out_extra_count)
{
    LnvW32DragShell_ *s = (LnvW32DragShell_ *)shell;
    HRESULT hr = E_INVALIDARG;
    if (s == NULL || payload == NULL) return (int32_t)hr;
    hr = lnv_w32d_attach_preview_(s, payload, scale);
    if (out_extra_count != NULL) {
        EnterCriticalSection(&s->cs);
        *out_extra_count = (uint32_t)s->extra_count;
        LeaveCriticalSection(&s->cs);
    }
    return (int32_t)hr;
}

void lnv_win32_drag_clamp_hotspot_for_test_(int32_t hx_dip, int32_t hy_dip, float scale,
                                            uint32_t w, uint32_t h,
                                            int32_t *out_x, int32_t *out_y)
{
    LONG x = 0, y = 0;
    lnv_w32d_clamp_hotspot_(hx_dip, hy_dip, scale, w, h, &x, &y);
    if (out_x != NULL) *out_x = (int32_t)x;
    if (out_y != NULL) *out_y = (int32_t)y;
}

uint32_t lnv_win32_drag_post_released_buttons_for_test_(void *hwnd, uint32_t init_mask, uint32_t now_mask)
{
    return lnv_w32d_post_released_buttons_((HWND)hwnd, init_mask, now_mask);
}

#endif /* _WIN32 */
