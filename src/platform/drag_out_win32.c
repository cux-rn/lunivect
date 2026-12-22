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
#include <math.h>
#include <stddef.h>
#include <string.h>
#if defined(__cplusplus)
#  include <new>
#endif

#define LNV_W32D_MAX_EXTRA_DATA_ 64u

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
static const CLSID LNV_CLSID_DragDropHelper_ = {
    0x4657278Au, 0x411Bu, 0x11D2u, {0x83u, 0x9Au, 0x00u, 0xC0u, 0x4Fu, 0xD9u, 0x18u, 0xD0u}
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
    LNV_W32D_MIME_BMP_DIB_ = 4,
    LNV_W32D_MIME_BMP_DIB40_ = 5
} LnvW32DragKind_;

typedef struct LnvW32DragFmtEntry_ {
    FORMATETC fmt;
    LnvW32DragKind_ kind;
    uint32_t mime_index;
    uint32_t bmp_bi_size;
    size_t bmp_dib_prefix;
    size_t bmp_off_bits;
} LnvW32DragFmtEntry_;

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
    {
        size_t tmp_bytes = 0u;
        if (lnv_mul_overflow_size((size_t)wlen, sizeof(WCHAR), &tmp_bytes)) return NULL;
        tmp = (WCHAR *)HeapAlloc(GetProcessHeap(), 0, tmp_bytes);
    }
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
    {
        size_t out_bytes = 0u;
        if (lnv_mul_overflow_size(out_chars, sizeof(WCHAR), &out_bytes)) {
            HeapFree(GetProcessHeap(), 0, tmp);
            return NULL;
        }
        hg = GlobalAlloc(GMEM_MOVEABLE, out_bytes);
    }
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

static HRESULT lnv_w32d_do_getdata_impl_(LnvW32DragShell_ *s, FORMATETC *fmt, STGMEDIUM *med)
{
    int idx;
    HGLOBAL hg = NULL;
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
                if (mi->data != NULL && ent->bmp_off_bits <= mi->size &&
                    14u + ent->bmp_dib_prefix <= mi->size) {
                    size_t pixel_sz = mi->size - ent->bmp_off_bits;
                    size_t compact_sz = 0u;
                    if (!lnv_add_overflow_size(ent->bmp_dib_prefix, pixel_sz, &compact_sz) && compact_sz > 0u) {
                        HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE, compact_sz);
                        if (h != NULL) {
                            uint8_t *dst = (uint8_t *)GlobalLock(h);
                            if (dst != NULL) {
                                memcpy(dst, mi->data + 14u, ent->bmp_dib_prefix);
                                if (pixel_sz > 0u) {
                                    memcpy(dst + ent->bmp_dib_prefix, mi->data + ent->bmp_off_bits, pixel_sz);
                                }
                                GlobalUnlock(h);
                                hg = h;
                            } else {
                                GlobalFree(h);
                            }
                        }
                    }
                }
            }
            break;
        case LNV_W32D_MIME_BMP_DIB40_:
            if (ent->mime_index < pl->mime_count) {
                const LnvDragMimeItem_ *mi = &pl->mimes[ent->mime_index];
                if (mi->data != NULL && ent->bmp_off_bits <= mi->size &&
                    ent->bmp_bi_size >= 124u && ent->bmp_bi_size <= ent->bmp_dib_prefix &&
                    14u + ent->bmp_dib_prefix <= mi->size) {
                    const uint8_t *dib = mi->data + 14u;
                    uint32_t bi_comp = (uint32_t)dib[16] | ((uint32_t)dib[17] << 8u) |
                                       ((uint32_t)dib[18] << 16u) | ((uint32_t)dib[19] << 24u);
                    size_t mask_sz = (bi_comp == BI_BITFIELDS) ? 12u : (bi_comp == 6u ? 16u : 0u);
                    size_t pal_sz = ent->bmp_dib_prefix - (size_t)ent->bmp_bi_size;
                    size_t pixel_sz = mi->size - ent->bmp_off_bits;
                    size_t hdr_sz = 0u, compact_sz = 0u;
                    if (!lnv_add_overflow_size(40u, mask_sz, &hdr_sz) &&
                        !lnv_add_overflow_size(hdr_sz, pal_sz, &hdr_sz) &&
                        !lnv_add_overflow_size(hdr_sz, pixel_sz, &compact_sz) &&
                        compact_sz > 0u) {
                        HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE, compact_sz);
                        if (h != NULL) {
                            uint8_t *dst = (uint8_t *)GlobalLock(h);
                            if (dst != NULL) {
                                size_t off = 40u;
                                memcpy(dst, dib, 40u);
                                dst[0] = 40u; dst[1] = 0u; dst[2] = 0u; dst[3] = 0u;
                                if (mask_sz > 0u) {
                                    memcpy(dst + off, dib + 40u, mask_sz);
                                    off += mask_sz;
                                }
                                if (pal_sz > 0u) {
                                    memcpy(dst + off, dib + ent->bmp_bi_size, pal_sz);
                                    off += pal_sz;
                                }
                                if (pixel_sz > 0u) {
                                    memcpy(dst + off, mi->data + ent->bmp_off_bits, pixel_sz);
                                }
                                GlobalUnlock(h);
                                hg = h;
                            } else {
                                GlobalFree(h);
                            }
                        }
                    }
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
    LeaveCriticalSection(&s->cs);
    return alive ? S_OK : DV_E_FORMATETC;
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

static LnvW32DragShell_ *lnv_w32d_shell_create_(LnvPlatform *p, LnvDragPayload_ *pl, LnvResult *out_err)
{
    LnvW32DragShell_ *s;
    size_t max_entries = 2u;
    size_t mime_slots = 0u;
    size_t entries_bytes = 0u;
    bool has_text = (pl->text_utf8 != NULL);
    uint32_t i;

    if (out_err != NULL) *out_err = LNV_ERR_OUT_OF_MEMORY;
    if (lnv_mul_overflow_size((size_t)pl->mime_count, 2u, &mime_slots) ||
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
    InitializeCriticalSection(&s->cs);
    s->payload = pl;
    s->entries = (LnvW32DragFmtEntry_ *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, entries_bytes);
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
        if (lnv_platform_mime_is_plain_utf8_(m)) {
            if (!has_text) {
                has_text = true;
                e = &s->entries[s->entry_count++];
                e->fmt.cfFormat = CF_UNICODETEXT;
                e->fmt.dwAspect = DVASPECT_CONTENT;
                e->fmt.lindex = -1;
                e->fmt.tymed = TYMED_HGLOBAL;
                e->kind = LNV_W32D_TEXT_;
                e->mime_index = i;
            }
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
            uint32_t bi_size = 0u;
            size_t dib_prefix = 0u;
            size_t bf_off_bits = 0u;
            LnvResult br = lnv_drag_bmp_inspect_(p, pl->mimes[i].data, pl->mimes[i].size,
                                                 "lnv_platform_start_drag", &bi_size,
                                                 &dib_prefix, &bf_off_bits);
            if (br != LNV_OK) {
                if (out_err != NULL) *out_err = br;
                lnv_w32d_shell_release_(s);
                return NULL;
            }
            e = &s->entries[s->entry_count++];
            e->fmt.cfFormat = (CLIPFORMAT)(bi_size >= 124u ? CF_DIBV5 : CF_DIB);
            e->fmt.dwAspect = DVASPECT_CONTENT;
            e->fmt.lindex = -1;
            e->fmt.tymed = TYMED_HGLOBAL;
            e->kind = LNV_W32D_MIME_BMP_DIB_;
            e->mime_index = i;
            e->bmp_bi_size = bi_size;
            e->bmp_dib_prefix = dib_prefix;
            e->bmp_off_bits = bf_off_bits;
            /* DoDragDrop does not synthesize CF_DIB from CF_DIBV5; advertise both (41#16). */
            if (bi_size >= 124u) {
                e = &s->entries[s->entry_count++];
                e->fmt.cfFormat = (CLIPFORMAT)CF_DIB;
                e->fmt.dwAspect = DVASPECT_CONTENT;
                e->fmt.lindex = -1;
                e->fmt.tymed = TYMED_HGLOBAL;
                e->kind = LNV_W32D_MIME_BMP_DIB40_;
                e->mime_index = i;
                e->bmp_bi_size = bi_size;
                e->bmp_dib_prefix = dib_prefix;
                e->bmp_off_bits = bf_off_bits;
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

static HWND lnv_w32d_src_hwnd_(const LnvPlatformWindow *src)
{
    if (src == NULL || src->surface.window == NULL) return NULL;
    if (src->surface.kind != LNV_NATIVE_SURFACE_WIN32) return NULL;
    return (HWND)src->surface.window;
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
    hr = CoCreateInstance(LNV_W32D_REFGUID_(LNV_CLSID_DragDropHelper_), NULL, CLSCTX_INPROC_SERVER,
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
    LnvDragAction accepted_action = LNV_DRAG_ACTION_NONE;
    LnvResult complete_rc = LNV_OK;
    bool accepted = false;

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
    init_buttons = lnv_w32d_query_logical_buttons_();
    allowed_eff = lnv_w32d_actions_to_effects_(payload->allowed_actions);

    lnv_platform_drag_emit_cancel_(p, src);
    p->in_drag_modal = true;
    p->win32_drag_shell = shell;
    hr = DoDragDrop(&shell->data_obj, &shell->drop_src, allowed_eff, &out_eff);
    p->win32_drag_shell = NULL;
    p->in_drag_modal = false;

    /* Unbind payload under lock BEFORE freeing on platform thread (RFC-0026 §4.2 #2). */
    lnv_w32d_shell_unbind_(shell);
    lnv_w32d_shell_release_(shell);
    if (did_ole_init) OleUninitialize();

    /* DoDragDrop swallows WM_*BUTTONUP; synthesize release on src window if button is already up. */
    now_buttons = lnv_w32d_query_logical_buttons_();
    (void)lnv_w32d_post_released_buttons_(src_hwnd, init_buttons, now_buttons);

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
