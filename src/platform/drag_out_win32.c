/*
 * Lunivect Platform - native Win32 OLE outgoing drag-and-drop (RFC-0026 §4.2).
 * SPDX-License-Identifier: MIT
 *
 * Pure C17 manual COM vtables (IDataObject, IEnumFORMATETC, IDropSource) with zero __uuidof
 * extensions and zero SDL dependency. Follows the RFC-0026 §4.2 #2 locking protocol strictly:
 *   - COM shell lives on the Win32 process heap (independent of LnvPlatform / LnvAllocator).
 *   - Readers hold CRITICAL_SECTION only while locating format data and copying into an
 *     independent GlobalAlloc(GMEM_MOVEABLE) buffer; payload is never dereferenced after unlock.
 *   - Platform thread unbinds shell->payload = NULL under lock before freeing LnvDragPayload_.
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

#include <limits.h>
#include <stddef.h>
#include <string.h>
#if defined(__cplusplus)
#  include <new>
#endif

/* Explicit GUID constants (avoids __uuidof / C++ extensions). */
static const IID LNV_IID_IUnknown_ = {
    0x00000000u, 0x0000u, 0x0000u, {0xC0u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x46u}
};
static const IID LNV_IID_IDataObject_ = {
    0x0000010Eu, 0x0000u, 0x0000u, {0xC0u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x46u}
};
static const IID LNV_IID_IEnumFORMATETC_ = {
    0x00000103u, 0x0000u, 0x0000u, {0xC0u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x46u}
};
static const IID LNV_IID_IDropSource_ = {
    0x00000121u, 0x0000u, 0x0000u, {0xC0u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x46u}
};

static bool lnv_w32d_guid_eq_(REFIID a, const IID *b)
{
#if defined(__cplusplus)
    return b != NULL && memcmp(&a, b, sizeof(IID)) == 0;
#else
    return a != NULL && b != NULL && memcmp(a, b, sizeof(IID)) == 0;
#endif
}

typedef enum LnvW32DragKind_ {
    LNV_W32D_TEXT_ = 1,
    LNV_W32D_HDROP_ = 2,
    LNV_W32D_MIME_ = 3,
    LNV_W32D_MIME_BMP_DIB_ = 4
} LnvW32DragKind_;

typedef struct LnvW32DragFmtEntry_ {
    FORMATETC fmt;
    LnvW32DragKind_ kind;
    uint32_t mime_index;
} LnvW32DragFmtEntry_;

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
    CRITICAL_SECTION cs;
    LnvDragPayload_ *payload;          /* NULL once unbound on platform thread */
    LnvW32DragFmtEntry_ *entries;      /* allocated on process heap; immutable after init */
    ULONG entry_count;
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

static HGLOBAL lnv_w32d_copy_utf8_as_utf16_hglobal_(const char *utf8, size_t len)
{
    int wlen;
    WCHAR *tmp;
    size_t out_chars = 0u, i;
    HGLOBAL hg;
    WCHAR *dst, *cur;
    if (len == 0u) {
        hg = GlobalAlloc(GMEM_MOVEABLE, sizeof(WCHAR));
        if (hg == NULL) return NULL;
        dst = (WCHAR *)GlobalLock(hg);
        if (dst == NULL) {
            GlobalFree(hg);
            return NULL;
        }
        dst[0] = 0;
        GlobalUnlock(hg);
        return hg;
    }
    if (len > (size_t)INT_MAX) return NULL;
    wlen = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8, (int)len, NULL, 0);
    if (wlen <= 0) return NULL;
    tmp = (WCHAR *)HeapAlloc(GetProcessHeap(), 0, (size_t)wlen * sizeof(WCHAR));
    if (tmp == NULL) return NULL;
    if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8, (int)len, tmp, wlen) != wlen) {
        HeapFree(GetProcessHeap(), 0, tmp);
        return NULL;
    }
    for (i = 0u; i < (size_t)wlen; ++i) {
        size_t step = (tmp[i] == L'\n' && (i == 0u || tmp[i - 1u] != L'\r')) ? 2u : 1u;
        if (lnv_add_overflow_size(out_chars, step, &out_chars)) {
            HeapFree(GetProcessHeap(), 0, tmp);
            return NULL;
        }
    }
    if (lnv_add_overflow_size(out_chars, 1u, &out_chars)) {
        HeapFree(GetProcessHeap(), 0, tmp);
        return NULL;
    }
    hg = GlobalAlloc(GMEM_MOVEABLE, out_chars * sizeof(WCHAR));
    if (hg == NULL) {
        HeapFree(GetProcessHeap(), 0, tmp);
        return NULL;
    }
    dst = (WCHAR *)GlobalLock(hg);
    if (dst == NULL) {
        GlobalFree(hg);
        HeapFree(GetProcessHeap(), 0, tmp);
        return NULL;
    }
    cur = dst;
    for (i = 0u; i < (size_t)wlen; ++i) {
        if (tmp[i] == L'\n' && (i == 0u || tmp[i - 1u] != L'\r')) *cur++ = L'\r';
        *cur++ = tmp[i];
    }
    *cur = 0;
    GlobalUnlock(hg);
    HeapFree(GetProcessHeap(), 0, tmp);
    return hg;
}

static HGLOBAL lnv_w32d_copy_hdrop_hglobal_(const LnvDragPayload_ *pl)
{
    size_t total_wchars = 1u; /* trailing double-NUL */
    uint32_t i;
    HGLOBAL hg;
    uint8_t *buf;
    DROPFILES *df;
    WCHAR *cur;
    for (i = 0u; i < pl->file_count; ++i) {
        size_t ulen = strlen(pl->file_paths[i]);
        int wl;
        if (ulen > (size_t)INT_MAX) return NULL;
        wl = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, pl->file_paths[i], (int)ulen, NULL, 0);
        if (wl <= 0) return NULL;
        if (lnv_add_overflow_size(total_wchars, (size_t)wl + 1u, &total_wchars)) return NULL;
    }
    {
        size_t wbytes = 0u, alloc_sz = 0u;
        if (lnv_mul_overflow_size(total_wchars, sizeof(WCHAR), &wbytes) ||
            lnv_add_overflow_size(sizeof(DROPFILES), wbytes, &alloc_sz)) {
            return NULL;
        }
        hg = GlobalAlloc(GMEM_MOVEABLE, alloc_sz);
    }
    if (hg == NULL) return NULL;
    buf = (uint8_t *)GlobalLock(hg);
    if (buf == NULL) {
        GlobalFree(hg);
        return NULL;
    }
    df = (DROPFILES *)buf;
    memset(df, 0, sizeof(*df));
    df->pFiles = (DWORD)sizeof(DROPFILES);
    df->fWide = TRUE;
    cur = (WCHAR *)(buf + sizeof(DROPFILES));
    for (i = 0u; i < pl->file_count; ++i) {
        size_t ulen = strlen(pl->file_paths[i]);
        int wl = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, pl->file_paths[i], (int)ulen,
                                     cur, (int)total_wchars);
        if (wl <= 0) {
            GlobalUnlock(hg);
            GlobalFree(hg);
            return NULL;
        }
        cur += wl;
        *cur++ = 0;
        total_wchars -= (size_t)wl + 1u;
    }
    *cur = 0;
    GlobalUnlock(hg);
    return hg;
}

static HGLOBAL lnv_w32d_copy_bytes_hglobal_(const uint8_t *src, size_t size)
{
    size_t alloc_sz = size > 0u ? size : 1u;
    HGLOBAL hg = GlobalAlloc(GMEM_MOVEABLE, alloc_sz);
    void *dst;
    if (hg == NULL) return NULL;
    dst = GlobalLock(hg);
    if (dst == NULL) {
        GlobalFree(hg);
        return NULL;
    }
    if (size > 0u) memcpy(dst, src, size);
    else ((uint8_t *)dst)[0] = 0u;
    GlobalUnlock(hg);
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
    if (lnv_w32d_guid_eq_(riid, &LNV_IID_IUnknown_) || lnv_w32d_guid_eq_(riid, &LNV_IID_IEnumFORMATETC_)) {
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
    if (lnv_w32d_guid_eq_(riid, &LNV_IID_IUnknown_) || lnv_w32d_guid_eq_(riid, &LNV_IID_IDataObject_)) {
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

static HRESULT lnv_w32d_do_getdata_impl_(LnvW32DragShell_ *s, FORMATETC *fmt, STGMEDIUM *med)
{
    int idx;
    HGLOBAL hg = NULL;
    if (fmt == NULL || med == NULL) return E_INVALIDARG;
    memset(med, 0, sizeof(*med));
    idx = lnv_w32d_find_entry_(s, fmt);
    if (idx < 0) return DV_E_FORMATETC;

    /* RFC-0026 §4.2 #2: copy exclusively inside lock into an independent OS HGLOBAL buffer. */
    EnterCriticalSection(&s->cs);
    if (s->payload != NULL) {
        const LnvDragPayload_ *pl = s->payload;
        const LnvW32DragFmtEntry_ *ent = &s->entries[idx];
        switch (ent->kind) {
        case LNV_W32D_TEXT_:
            if (pl->text_utf8 != NULL) {
                hg = lnv_w32d_copy_utf8_as_utf16_hglobal_(pl->text_utf8, pl->text_bytes - 1u);
            } else if (ent->mime_index < pl->mime_count) {
                const LnvDragMimeItem_ *mi = &pl->mimes[ent->mime_index];
                hg = lnv_w32d_copy_utf8_as_utf16_hglobal_(mi->data != NULL ? (const char *)mi->data : "", mi->size);
            }
            break;
        case LNV_W32D_HDROP_:
            hg = lnv_w32d_copy_hdrop_hglobal_(pl);
            break;
        case LNV_W32D_MIME_:
            if (ent->mime_index < pl->mime_count) {
                const LnvDragMimeItem_ *mi = &pl->mimes[ent->mime_index];
                hg = lnv_w32d_copy_bytes_hglobal_(mi->data, mi->size);
            }
            break;
        case LNV_W32D_MIME_BMP_DIB_:
            if (ent->mime_index < pl->mime_count) {
                const LnvDragMimeItem_ *mi = &pl->mimes[ent->mime_index];
                if (mi->size > 14u && mi->data[0] == 'B' && mi->data[1] == 'M') {
                    hg = lnv_w32d_copy_bytes_hglobal_(mi->data + 14u, mi->size - 14u);
                }
            }
            break;
        default:
            break;
        }
    }
    LeaveCriticalSection(&s->cs);

    if (hg == NULL) return DV_E_FORMATETC;
    med->tymed = TYMED_HGLOBAL;
    med->hGlobal = hg;
    med->pUnkForRelease = NULL;
    return S_OK;
}

static HRESULT lnv_w32d_do_querygetdata_impl_(LnvW32DragShell_ *s, FORMATETC *fmt)
{
    bool alive;
    if (lnv_w32d_find_entry_(s, fmt) < 0) return DV_E_FORMATETC;
    EnterCriticalSection(&s->cs);
    alive = (s->payload != NULL);
    LeaveCriticalSection(&s->cs);
    return alive ? S_OK : DV_E_FORMATETC;
}

static HRESULT lnv_w32d_do_enumfmt_impl_(LnvW32DragShell_ *s, DWORD dir, IEnumFORMATETC **ppenum)
{
    FORMATETC *tmp = NULL;
    ULONG i;
    HRESULT hr;
    if (ppenum == NULL) return E_POINTER;
    *ppenum = NULL;
    if (dir != DATADIR_GET) return E_NOTIMPL;
    if (s->entry_count > 0u) {
        tmp = (FORMATETC *)HeapAlloc(GetProcessHeap(), 0, (size_t)s->entry_count * sizeof(FORMATETC));
        if (tmp == NULL) return E_OUTOFMEMORY;
        for (i = 0u; i < s->entry_count; ++i) tmp[i] = s->entries[i].fmt;
    }
    hr = lnv_w32_enum_create_(tmp, s->entry_count, 0u, ppenum);
    if (tmp != NULL) HeapFree(GetProcessHeap(), 0, tmp);
    return hr;
}

static HRESULT lnv_w32d_ds_qi_impl_(LnvW32DragShell_ *s, REFIID riid, void **ppv)
{
    if (ppv == NULL) return E_POINTER;
    *ppv = NULL;
    if (lnv_w32d_guid_eq_(riid, &LNV_IID_IUnknown_) || lnv_w32d_guid_eq_(riid, &LNV_IID_IDropSource_)) {
        *ppv = &s->drop_src;
        lnv_w32d_shell_addref_(s);
        return S_OK;
    }
    return E_NOINTERFACE;
}

static HRESULT lnv_w32d_ds_query_continue_impl_(LnvW32DragShell_ *s, BOOL fEsc, DWORD grfKeyState)
{
    if (InterlockedCompareExchange(&s->cancel_requested, 0, 0) != 0 || fEsc) {
        return DRAGDROP_S_CANCEL;
    }
    if ((grfKeyState & (MK_LBUTTON | MK_RBUTTON | MK_MBUTTON)) == 0u) {
        return DRAGDROP_S_DROP;
    }
    return S_OK;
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
    LNV_UNUSED(fmt);
    LNV_UNUSED(med);
    LNV_UNUSED(fRelease);
    return E_NOTIMPL;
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
    LNV_UNUSED(dwEffect);
    return DRAGDROP_S_USEDEFAULTCURSORS;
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
    LNV_UNUSED(self);
    LNV_UNUSED(fmt);
    LNV_UNUSED(med);
    LNV_UNUSED(fRelease);
    return E_NOTIMPL;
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
    LNV_UNUSED(self);
    LNV_UNUSED(dwEffect);
    return DRAGDROP_S_USEDEFAULTCURSORS;
}
static IDropSourceVtbl g_lnv_w32d_ds_vtbl_ = {
    lnv_w32d_ds_qi_,
    lnv_w32d_ds_addref_,
    lnv_w32d_ds_release_,
    lnv_w32d_ds_query_continue_,
    lnv_w32d_ds_give_feedback_
};
#endif

static LnvW32DragShell_ *lnv_w32d_shell_create_(LnvDragPayload_ *pl)
{
    LnvW32DragShell_ *s;
    ULONG max_entries = 1u + 1u + pl->mime_count;
    bool has_text = (pl->text_utf8 != NULL);
    uint32_t i;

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
    InitializeCriticalSection(&s->cs);
    s->payload = pl;
    s->entries = (LnvW32DragFmtEntry_ *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY,
                                                  (size_t)max_entries * sizeof(LnvW32DragFmtEntry_));
    if (s->entries == NULL) {
        lnv_w32d_shell_release_(s);
        return NULL;
    }
    if (has_text) {
        LnvW32DragFmtEntry_ *e = &s->entries[s->entry_count++];
        e->fmt.cfFormat = CF_UNICODETEXT;
        e->fmt.dwAspect = DVASPECT_CONTENT;
        e->fmt.lindex = -1;
        e->fmt.tymed = TYMED_HGLOBAL;
        e->kind = LNV_W32D_TEXT_;
    }
    if (pl->file_count > 0u) {
        LnvW32DragFmtEntry_ *e = &s->entries[s->entry_count++];
        e->fmt.cfFormat = CF_HDROP;
        e->fmt.dwAspect = DVASPECT_CONTENT;
        e->fmt.lindex = -1;
        e->fmt.tymed = TYMED_HGLOBAL;
        e->kind = LNV_W32D_HDROP_;
    }
    for (i = 0u; i < pl->mime_count; ++i) {
        const char *m = pl->mimes[i].canon_mime;
        LnvW32DragFmtEntry_ *e;
        if (!has_text && lnv_platform_mime_is_plain_utf8_(m)) {
            has_text = true;
            e = &s->entries[s->entry_count++];
            e->fmt.cfFormat = CF_UNICODETEXT;
            e->fmt.dwAspect = DVASPECT_CONTENT;
            e->fmt.lindex = -1;
            e->fmt.tymed = TYMED_HGLOBAL;
            e->kind = LNV_W32D_TEXT_;
            e->mime_index = i;
        } else if (strcmp(m, "image/png") == 0) {
            UINT cf = RegisterClipboardFormatA("PNG");
            if (cf != 0u) {
                e = &s->entries[s->entry_count++];
                e->fmt.cfFormat = (CLIPFORMAT)cf;
                e->fmt.dwAspect = DVASPECT_CONTENT;
                e->fmt.lindex = -1;
                e->fmt.tymed = TYMED_HGLOBAL;
                e->kind = LNV_W32D_MIME_;
                e->mime_index = i;
            }
        } else if (strcmp(m, "image/bmp") == 0) {
            if (pl->mimes[i].size > 14u && pl->mimes[i].data[0] == 'B' && pl->mimes[i].data[1] == 'M') {
                e = &s->entries[s->entry_count++];
                e->fmt.cfFormat = CF_DIB;
                e->fmt.dwAspect = DVASPECT_CONTENT;
                e->fmt.lindex = -1;
                e->fmt.tymed = TYMED_HGLOBAL;
                e->kind = LNV_W32D_MIME_BMP_DIB_;
                e->mime_index = i;
            }
        } else {
            UINT cf = RegisterClipboardFormatA(m);
            if (cf != 0u) {
                e = &s->entries[s->entry_count++];
                e->fmt.cfFormat = (CLIPFORMAT)cf;
                e->fmt.dwAspect = DVASPECT_CONTENT;
                e->fmt.lindex = -1;
                e->fmt.tymed = TYMED_HGLOBAL;
                e->kind = LNV_W32D_MIME_;
                e->mime_index = i;
            }
        }
    }
    return s;
}

static void lnv_w32d_shell_unbind_(LnvW32DragShell_ *s)
{
    if (s == NULL) return;
    EnterCriticalSection(&s->cs);
    s->payload = NULL;
    LeaveCriticalSection(&s->cs);
}

static DWORD lnv_w32d_actions_to_effects_(LnvDragAction mask)
{
    DWORD eff = DROPEFFECT_NONE;
    if ((mask & LNV_DRAG_ACTION_COPY) != 0u) eff |= DROPEFFECT_COPY;
    if ((mask & LNV_DRAG_ACTION_MOVE) != 0u) eff |= DROPEFFECT_MOVE;
    if ((mask & LNV_DRAG_ACTION_LINK) != 0u) eff |= DROPEFFECT_LINK;
    return eff;
}

static LnvDragAction lnv_w32d_effect_to_action_(DWORD eff)
{
    if ((eff & DROPEFFECT_MOVE) != 0u) return LNV_DRAG_ACTION_MOVE;
    if ((eff & DROPEFFECT_LINK) != 0u) return LNV_DRAG_ACTION_LINK;
    if ((eff & DROPEFFECT_COPY) != 0u) return LNV_DRAG_ACTION_COPY;
    return LNV_DRAG_ACTION_NONE;
}

LnvResult lnv_win32_start_drag_(LnvPlatform *p, LnvPlatformWindow *src, uint64_t drag_id,
                                LnvDragPayload_ *payload, bool *out_is_sync)
{
    APTTYPE apt_type = APTTYPE_CURRENT;
    APTTYPEQUALIFIER apt_qual = APTTYPEQUALIFIER_NONE;
    HRESULT apt_hr;
    bool did_ole_init = false;
    LnvW32DragShell_ *shell;
    DWORD allowed_eff;
    DWORD out_eff = DROPEFFECT_NONE;
    HRESULT hr;
    LnvDragAction accepted_action = LNV_DRAG_ACTION_NONE;
    LnvResult complete_rc = LNV_OK;
    bool accepted = false;

    LNV_UNUSED(src);
    if (out_is_sync != NULL) *out_is_sync = true;

    apt_hr = CoGetApartmentType(&apt_type, &apt_qual);
    if (apt_hr == CO_E_NOTINITIALIZED) {
        HRESULT ihr = OleInitialize(NULL);
        if (FAILED(ihr)) {
            return lnv_platform_fail_(p, LNV_ERR_PRECONDITION,
                                      "lnv_platform_start_drag: OleInitialize failed (0x%08lx)", (unsigned long)ihr);
        }
        did_ole_init = true;
    } else if (SUCCEEDED(apt_hr)) {
        if (apt_type != APTTYPE_STA && apt_type != APTTYPE_MAINSTA) {
            return lnv_platform_fail_(p, LNV_ERR_PRECONDITION,
                                      "lnv_platform_start_drag: COM apartment must be STA (not MTA)");
        }
    }

    shell = lnv_w32d_shell_create_(payload);
    if (shell == NULL) {
        if (did_ole_init) OleUninitialize();
        return lnv_platform_fail_(p, LNV_ERR_OUT_OF_MEMORY, "lnv_platform_start_drag: out of memory");
    }
    allowed_eff = lnv_w32d_actions_to_effects_(payload->allowed_actions);

    p->in_drag_modal = true;
    p->win32_drag_shell = shell;
    hr = DoDragDrop(&shell->data_obj, &shell->drop_src, allowed_eff, &out_eff);
    p->win32_drag_shell = NULL;
    p->in_drag_modal = false;

    /* Unbind payload under lock BEFORE freeing on platform thread (RFC-0026 §4.2 #2). */
    lnv_w32d_shell_unbind_(shell);
    lnv_w32d_shell_release_(shell);
    if (did_ole_init) OleUninitialize();

    if (hr == DRAGDROP_S_DROP) {
        accepted_action = lnv_w32d_effect_to_action_(out_eff);
        accepted = (accepted_action != LNV_DRAG_ACTION_NONE);
        complete_rc = LNV_OK;
    } else if (hr == DRAGDROP_S_CANCEL) {
        accepted_action = LNV_DRAG_ACTION_NONE;
        accepted = false;
        complete_rc = LNV_OK;
    } else {
        complete_rc = LNV_ERR_IO;
    }
    lnv_platform_drag_finish_(p, drag_id, accepted_action, complete_rc, accepted);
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
    return payload != NULL ? lnv_w32d_shell_create_(payload) : NULL;
}

void lnv_win32_drag_unbind_shell_for_test_(void *shell)
{
    lnv_w32d_shell_unbind_((LnvW32DragShell_ *)shell);
}

void lnv_win32_drag_release_shell_for_test_(void *shell)
{
    if (shell != NULL) lnv_w32d_shell_release_((LnvW32DragShell_ *)shell);
}

#endif /* _WIN32 */
