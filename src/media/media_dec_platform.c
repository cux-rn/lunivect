/*
 * Lunivect Media - Layer 3 platform native audio decoders (Win MF, macOS AudioToolbox, Android NDK).
 * SPDX-License-Identifier: MIT
 *
 *   - Windows: runtime LoadLibraryW delay-loaded Media Foundation (IMFSourceReader + custom IMFByteStream),
 *              per-entry CoInitializeEx(MTA)/CoUninitialize (RFC-0013 §3.5, STA RPC_E_CHANGED_MODE tolerant),
 *              per-object paired MFStartup/MFShutdown (PR #109 #2, zero global state);
 *   - macOS:   AudioToolbox (AudioFileOpenWithCallbacks + ExtAudioFileWrapAudioFileID, ADR-0015);
 *   - Android: NDK AMediaExtractor + AMediaCodec (API 28+ AMediaDataSource via dlsym, API 26-27 fd-only);
 *   - Linux:   explicitly reports unsupported (ADR-0015 §1).
 */
#include "media_internal.h"

#if defined(LNV_MEDIA_HAS_PLATFORM) && defined(_WIN32)
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  ifndef COBJMACROS
#    define COBJMACROS
#  endif
#  include <windows.h>
#  include <objbase.h>
#  if defined(__clang__)
#    pragma clang diagnostic push
#    pragma clang diagnostic ignored "-Weverything"
#  elif defined(_MSC_VER)
#    pragma warning(push, 0)
#  endif
#  include <mfapi.h>
#  include <mfidl.h>
#  include <mfreadwrite.h>
#  include <mferror.h>
#  if defined(__clang__)
#    pragma clang diagnostic pop
#  elif defined(_MSC_VER)
#    pragma warning(pop)
#  endif

/* Local GUID constants (avoids static linkage to mfuuid.lib / mfplat.lib). */
static const GUID K_LNV_MF_MT_MAJOR_TYPE       = { 0x48eba18e, 0xf8c9, 0x4687, { 0xbf, 0x11, 0x0a, 0x74, 0xc9, 0xf9, 0x6a, 0x8f } };
static const GUID K_LNV_MF_MT_SUBTYPE          = { 0xf7e34c9a, 0x42e8, 0x4714, { 0xb7, 0x4b, 0xcb, 0x29, 0xd7, 0x2c, 0x35, 0xe5 } };
static const GUID K_LNV_MF_MT_AUDIO_BITS       = { 0xf2deb57f, 0x40fa, 0x4764, { 0xaa, 0x33, 0xed, 0x4f, 0x2d, 0x1f, 0xf6, 0x69 } };
static const GUID K_LNV_MF_MT_AUDIO_CHANNELS   = { 0x37e48bf5, 0x645e, 0x4c5b, { 0x89, 0xde, 0xad, 0xa9, 0xe2, 0x9b, 0x69, 0x6a } };
static const GUID K_LNV_MF_MT_AUDIO_RATE       = { 0x5faeeae7, 0x0290, 0x4c31, { 0x9e, 0x8a, 0xc5, 0x34, 0xf6, 0x8d, 0x9d, 0xba } };
static const GUID K_LNV_MF_MEDIATYPE_AUDIO     = { 0x73647561, 0x0000, 0x0010, { 0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71 } };
static const GUID K_LNV_MFAUDIO_PCM            = { 0x00000001, 0x0000, 0x0010, { 0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71 } };
static const GUID K_LNV_MFAUDIO_FLOAT          = { 0x00000003, 0x0000, 0x0010, { 0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71 } };
static const GUID K_LNV_MFAUDIO_AAC            = { 0x00001610, 0x0000, 0x0010, { 0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71 } };
static const GUID K_LNV_MFAUDIO_ALAC           = { 0x00006c61, 0x0000, 0x0010, { 0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71 } };
static const GUID K_LNV_MFT_CAT_AUDIO_DECODER  = { 0x9ea73fb4, 0xef7a, 0x4559, { 0x8d, 0x5d, 0x71, 0x9d, 0x8f, 0x04, 0x26, 0xc7 } };
static const GUID K_LNV_IID_IUNKNOWN           = { 0x00000000, 0x0000, 0x0000, { 0xc0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46 } };
static const GUID K_LNV_IID_IMFBYTESTREAM      = { 0xad4c1b00, 0x4bf7, 0x422f, { 0x91, 0x75, 0x75, 0x66, 0x93, 0xd9, 0x13, 0x0d } };
static const GUID K_LNV_IID_IMFATTRIBUTES      = { 0x2cd2d921, 0xc447, 0x44a7, { 0xa1, 0x3c, 0x4a, 0xda, 0xbf, 0xc2, 0x47, 0xe3 } };
static const GUID K_LNV_MF_BYTESTREAM_CTYPE    = { 0xfc358289, 0x3cb6, 0x460c, { 0xa4, 0x24, 0xb6, 0x68, 0x12, 0x60, 0x37, 0x5a } };

typedef HRESULT (WINAPI *PFN_MFStartup_)(ULONG, DWORD);
typedef HRESULT (WINAPI *PFN_MFShutdown_)(void);
typedef HRESULT (WINAPI *PFN_MFCreateMediaType_)(IMFMediaType **);
typedef HRESULT (WINAPI *PFN_MFCreateAsyncResult_)(IUnknown *, IMFAsyncCallback *, IUnknown *, IMFAsyncResult **);
typedef HRESULT (WINAPI *PFN_MFInvokeCallback_)(IMFAsyncResult *);
typedef HRESULT (WINAPI *PFN_MFTEnumEx_)(GUID, UINT32, const MFT_REGISTER_TYPE_INFO *,
                                         const MFT_REGISTER_TYPE_INFO *, IMFActivate ***, UINT32 *);
typedef HRESULT (WINAPI *PFN_MFCreateSourceReaderFromByteStream_)(IMFByteStream *, IMFAttributes *, IMFSourceReader **);

typedef struct WinComScope_ {
    bool need_uninit;
} WinComScope_;

/* RFC-0013 §3.5: enter COM MTA on every MF entry point; accept STA (RPC_E_CHANGED_MODE)
 * without pairing CoUninitialize so decoders remain safe across arbitrary threads. */
static bool win_com_enter_(WinComScope_ *s)
{
    HRESULT hr = CoInitializeEx(NULL, COINIT_MULTITHREADED);
    if (hr == S_OK || hr == S_FALSE) {
        s->need_uninit = true;
        return true;
    }
    if (hr == RPC_E_CHANGED_MODE) {
        s->need_uninit = false;
        return true;
    }
    s->need_uninit = false;
    return false;
}

static void win_com_leave_(WinComScope_ *s)
{
    if (s->need_uninit) {
        CoUninitialize();
        s->need_uninit = false;
    }
}

typedef struct WinMfRuntime_ {
    HMODULE                                h_mfplat;
    HMODULE                                h_mfreadwrite;
    PFN_MFStartup_                         p_MFStartup;
    PFN_MFShutdown_                        p_MFShutdown;
    PFN_MFCreateMediaType_                 p_MFCreateMediaType;
    PFN_MFCreateAsyncResult_               p_MFCreateAsyncResult;
    PFN_MFInvokeCallback_                  p_MFInvokeCallback;
    PFN_MFTEnumEx_                         p_MFTEnumEx;
    PFN_MFCreateSourceReaderFromByteStream_ p_MFCreateSourceReaderFromByteStream;
    bool                                   mf_started;
} WinMfRuntime_;

static bool win_mf_open_(WinMfRuntime_ *rt)
{
    HRESULT hr;
    memset(rt, 0, sizeof(*rt));

    rt->h_mfplat = LoadLibraryExW(L"mfplat.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    rt->h_mfreadwrite = LoadLibraryExW(L"mfreadwrite.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (rt->h_mfplat == NULL || rt->h_mfreadwrite == NULL) {
        goto fail;
    }
    rt->p_MFStartup = (PFN_MFStartup_)(void *)GetProcAddress(rt->h_mfplat, "MFStartup");
    rt->p_MFShutdown = (PFN_MFShutdown_)(void *)GetProcAddress(rt->h_mfplat, "MFShutdown");
    rt->p_MFCreateMediaType = (PFN_MFCreateMediaType_)(void *)GetProcAddress(rt->h_mfplat, "MFCreateMediaType");
    rt->p_MFCreateAsyncResult = (PFN_MFCreateAsyncResult_)(void *)GetProcAddress(rt->h_mfplat, "MFCreateAsyncResult");
    rt->p_MFInvokeCallback = (PFN_MFInvokeCallback_)(void *)GetProcAddress(rt->h_mfplat, "MFInvokeCallback");
    rt->p_MFTEnumEx = (PFN_MFTEnumEx_)(void *)GetProcAddress(rt->h_mfplat, "MFTEnumEx");
    rt->p_MFCreateSourceReaderFromByteStream =
        (PFN_MFCreateSourceReaderFromByteStream_)(void *)GetProcAddress(rt->h_mfreadwrite, "MFCreateSourceReaderFromByteStream");
    if (rt->p_MFStartup == NULL || rt->p_MFShutdown == NULL || rt->p_MFCreateMediaType == NULL
        || rt->p_MFCreateAsyncResult == NULL || rt->p_MFInvokeCallback == NULL
        || rt->p_MFCreateSourceReaderFromByteStream == NULL) {
        goto fail;
    }

    /* PR #109 non-blocking #2: per-object paired MFStartup/MFShutdown (OS refcounts internally, zero global state). */
    hr = rt->p_MFStartup(MF_VERSION, MFSTARTUP_LITE);
    if (FAILED(hr)) goto fail;
    rt->mf_started = true;
    return true;

fail:
    if (rt->h_mfreadwrite != NULL) FreeLibrary(rt->h_mfreadwrite);
    if (rt->h_mfplat != NULL) FreeLibrary(rt->h_mfplat);
    memset(rt, 0, sizeof(*rt));
    return false;
}

static void win_mf_close_(WinMfRuntime_ *rt)
{
    if (rt->mf_started && rt->p_MFShutdown != NULL) {
        rt->p_MFShutdown();
    }
    if (rt->h_mfreadwrite != NULL) FreeLibrary(rt->h_mfreadwrite);
    if (rt->h_mfplat != NULL) FreeLibrary(rt->h_mfplat);
    memset(rt, 0, sizeof(*rt));
}

static bool win_mf_has_decoder_(WinMfRuntime_ *rt, const GUID *subtype)
{
    MFT_REGISTER_TYPE_INFO in_type;
    IMFActivate **acts = NULL;
    UINT32 count = 0u;
    HRESULT hr;
    UINT32 i;
    if (rt->p_MFTEnumEx == NULL) return false;
    in_type.guidMajorType = K_LNV_MF_MEDIATYPE_AUDIO;
    in_type.guidSubtype   = *subtype;
    hr = rt->p_MFTEnumEx(K_LNV_MFT_CAT_AUDIO_DECODER,
                         MFT_ENUM_FLAG_SYNCMFT | MFT_ENUM_FLAG_LOCALMFT | MFT_ENUM_FLAG_SORTANDFILTER,
                         &in_type, NULL, &acts, &count);
    if (FAILED(hr)) return false;
    for (i = 0u; i < count; i++) {
        if (acts[i] != NULL) IMFActivate_Release(acts[i]);
    }
    if (acts != NULL) CoTaskMemFree(acts);
    return count > 0u;
}

typedef struct WinMfAlacPatch_ {
    int64_t  btrt_at;     /* offset of `btrt` type -> "free", or 0 */
    int64_t  alac_sz_at;  /* offset of `alac` 32-bit size -> alac_new_sz, or 0 */
    uint32_t alac_new_sz;
    int64_t  stsd_sz_at;  /* offset of `stsd` 32-bit size -> stsd_new_sz, or 0 */
    uint32_t stsd_new_sz;
} WinMfAlacPatch_;

/* Minimal COM IMFByteStream + IMFAttributes wrapper around LnvMediaReader_ (zero global state). */
typedef struct LnvMfByteStream_ {
    IMFByteStreamVtbl        *lpVtbl;
    IMFAttributesVtbl        *attrVtbl; /* secondary interface for content-type hint */
    LONG                      refcount;
    LnvMediaReader_          *reader;
    PFN_MFCreateAsyncResult_  p_MFCreateAsyncResult;
    PFN_MFInvokeCallback_     p_MFInvokeCallback;
    const wchar_t            *mime_w;
    CRITICAL_SECTION          cs;
    QWORD                     pos;
    bool                      closed;
    int64_t                   trak_at; /* see lnv_mp4_stream_read_ */
    uint64_t                  base_offset; /* KI-326: byte slice start for exact ADTS packet seeks */
    WinMfAlacPatch_           alac_patch; /* KI-389 */
} LnvMfByteStream_;

static void mfbs_detach_(LnvMfByteStream_ *s)
{
    if (s == NULL) return;
    EnterCriticalSection(&s->cs);
    s->closed = true;
    s->reader = NULL;
    LeaveCriticalSection(&s->cs);
}

static HRESULT STDMETHODCALLTYPE mfbs_qi_(IMFByteStream *This, REFIID riid, void **ppv)
{
    LnvMfByteStream_ *s = (LnvMfByteStream_ *)This;
    if (ppv == NULL) return E_POINTER;
    if (IsEqualGUID(riid, &K_LNV_IID_IUNKNOWN) || IsEqualGUID(riid, &K_LNV_IID_IMFBYTESTREAM)) {
        *ppv = This;
        InterlockedIncrement(&s->refcount);
        return S_OK;
    }
    if (IsEqualGUID(riid, &K_LNV_IID_IMFATTRIBUTES)) {
        *ppv = &s->attrVtbl;
        InterlockedIncrement(&s->refcount);
        return S_OK;
    }
    *ppv = NULL;
    return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE mfbs_addref_(IMFByteStream *This)
{
    LnvMfByteStream_ *s = (LnvMfByteStream_ *)This;
    return (ULONG)InterlockedIncrement(&s->refcount);
}

static ULONG STDMETHODCALLTYPE mfbs_release_(IMFByteStream *This)
{
    LnvMfByteStream_ *s = (LnvMfByteStream_ *)This;
    ULONG rc = (ULONG)InterlockedDecrement(&s->refcount);
    if (rc == 0u) {
        DeleteCriticalSection(&s->cs);
        lnv_media_mf_shared_free_(s);
    }
    return rc;
}

static HRESULT STDMETHODCALLTYPE mfbs_get_caps_(IMFByteStream *This, DWORD *pdwCaps)
{
    LnvMfByteStream_ *s = (LnvMfByteStream_ *)This;
    bool seekable;
    if (pdwCaps == NULL) return E_POINTER;
    EnterCriticalSection(&s->cs);
    if (s->closed || s->reader == NULL) {
        LeaveCriticalSection(&s->cs);
        return MF_E_SHUTDOWN;
    }
    seekable = s->reader->is_seekable;
    LeaveCriticalSection(&s->cs);
    *pdwCaps = MFBYTESTREAM_IS_READABLE | (seekable ? MFBYTESTREAM_IS_SEEKABLE : 0u);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE mfbs_get_len_(IMFByteStream *This, QWORD *pqwLen)
{
    LnvMfByteStream_ *s = (LnvMfByteStream_ *)This;
    int64_t sz;
    if (pqwLen == NULL) return E_POINTER;
    EnterCriticalSection(&s->cs);
    if (s->closed || s->reader == NULL) {
        LeaveCriticalSection(&s->cs);
        return MF_E_SHUTDOWN;
    }
    sz = lnv_mr_size_(s->reader);
    LeaveCriticalSection(&s->cs);
    if (sz < 0) return E_FAIL;
    *pqwLen = ((uint64_t)sz > s->base_offset) ? ((uint64_t)sz - s->base_offset) : 0u;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE mfbs_set_len_(IMFByteStream *This, QWORD qwLen)
{
    (void)This; (void)qwLen;
    return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE mfbs_get_pos_(IMFByteStream *This, QWORD *pqwPos)
{
    LnvMfByteStream_ *s = (LnvMfByteStream_ *)This;
    if (pqwPos == NULL) return E_POINTER;
    EnterCriticalSection(&s->cs);
    if (s->closed) {
        LeaveCriticalSection(&s->cs);
        return MF_E_SHUTDOWN;
    }
    *pqwPos = s->pos;
    LeaveCriticalSection(&s->cs);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE mfbs_set_pos_(IMFByteStream *This, QWORD qwPos)
{
    LnvMfByteStream_ *s = (LnvMfByteStream_ *)This;
    int64_t r;
    EnterCriticalSection(&s->cs);
    if (s->closed || s->reader == NULL) {
        LeaveCriticalSection(&s->cs);
        return MF_E_SHUTDOWN;
    }
    if (qwPos > (QWORD)INT64_MAX - s->base_offset) {
        LeaveCriticalSection(&s->cs);
        return E_FAIL;
    }
    r = lnv_mf_stream_seek_(s->reader, s->base_offset + s->pos, (int64_t)(s->base_offset + qwPos), false);
    if (r >= (int64_t)s->base_offset) s->pos = (QWORD)((uint64_t)r - s->base_offset);
    else r = -1;
    LeaveCriticalSection(&s->cs);
    return r >= 0 ? S_OK : E_FAIL;
}

static HRESULT STDMETHODCALLTYPE mfbs_is_eos_(IMFByteStream *This, BOOL *pfEnd)
{
    LnvMfByteStream_ *s = (LnvMfByteStream_ *)This;
    int64_t sz;
    if (pfEnd == NULL) return E_POINTER;
    EnterCriticalSection(&s->cs);
    if (s->closed || s->reader == NULL) {
        LeaveCriticalSection(&s->cs);
        return MF_E_SHUTDOWN;
    }
    sz = lnv_mr_size_(s->reader);
    {
        uint64_t vlen = (sz >= 0 && (uint64_t)sz > s->base_offset) ? ((uint64_t)sz - s->base_offset) : 0u;
        *pfEnd = (sz >= 0 && (uint64_t)s->pos >= vlen) ? TRUE : FALSE;
    }
    LeaveCriticalSection(&s->cs);
    return S_OK;
}

static void win_mf_patch_4_(uint8_t *buf, int64_t got, int64_t pos, int64_t at, const uint8_t bytes[4])
{
    uint32_t i;
    if (at <= 0 || at <= pos - 4 || at - pos >= got) return;
    for (i = 0u; i < 4u; ++i) {
        const int64_t k = at + (int64_t)i - pos;
        if (k >= 0 && k < got) buf[k] = bytes[i];
    }
}

static HRESULT STDMETHODCALLTYPE mfbs_read_(IMFByteStream *This, BYTE *pb, ULONG cb, ULONG *pcbRead)
{
    LnvMfByteStream_ *s = (LnvMfByteStream_ *)This;
    int64_t got;
    if (pcbRead == NULL) return E_POINTER;
    EnterCriticalSection(&s->cs);
    if (s->closed || s->reader == NULL) {
        *pcbRead = 0u;
        LeaveCriticalSection(&s->cs);
        return MF_E_SHUTDOWN;
    }
    got = lnv_mp4_stream_read_(s->reader, s->base_offset + s->pos, pb, (size_t)cb, s->trak_at);
    if (got > 0 && s->alac_patch.btrt_at > 0) {
        static const uint8_t k_free[4] = { 'f', 'r', 'e', 'e' };
        win_mf_patch_4_(pb, got, (int64_t)s->pos, s->alac_patch.btrt_at, k_free);
        if (s->alac_patch.alac_sz_at > 0) {
            uint8_t be[4];
            be[0] = (uint8_t)(s->alac_patch.alac_new_sz >> 24);
            be[1] = (uint8_t)(s->alac_patch.alac_new_sz >> 16);
            be[2] = (uint8_t)(s->alac_patch.alac_new_sz >> 8);
            be[3] = (uint8_t)(s->alac_patch.alac_new_sz);
            win_mf_patch_4_(pb, got, (int64_t)s->pos, s->alac_patch.alac_sz_at, be);
        }
        if (s->alac_patch.stsd_sz_at > 0) {
            uint8_t be[4];
            be[0] = (uint8_t)(s->alac_patch.stsd_new_sz >> 24);
            be[1] = (uint8_t)(s->alac_patch.stsd_new_sz >> 16);
            be[2] = (uint8_t)(s->alac_patch.stsd_new_sz >> 8);
            be[3] = (uint8_t)(s->alac_patch.stsd_new_sz);
            win_mf_patch_4_(pb, got, (int64_t)s->pos, s->alac_patch.stsd_sz_at, be);
        }
    }
    if (got >= 0) {
        s->pos += (QWORD)got;
        *pcbRead = (ULONG)got;
    } else {
        *pcbRead = 0u;
    }
    LeaveCriticalSection(&s->cs);
    return got >= 0 ? S_OK : E_FAIL;
}

typedef struct MfReadState_ {
    IUnknownVtbl *lpVtbl;
    LONG          refcount;
    ULONG         bytes_read;
} MfReadState_;

static HRESULT STDMETHODCALLTYPE mfrs_qi_(IUnknown *This, REFIID riid, void **ppv)
{
    if (ppv == NULL) return E_POINTER;
    if (IsEqualGUID(riid, &K_LNV_IID_IUNKNOWN)) {
        *ppv = This;
        InterlockedIncrement(&((MfReadState_ *)This)->refcount);
        return S_OK;
    }
    *ppv = NULL;
    return E_NOINTERFACE;
}
static ULONG STDMETHODCALLTYPE mfrs_addref_(IUnknown *This) { return (ULONG)InterlockedIncrement(&((MfReadState_ *)This)->refcount); }
static ULONG STDMETHODCALLTYPE mfrs_release_(IUnknown *This)
{
    MfReadState_ *rs = (MfReadState_ *)This;
    ULONG rc = (ULONG)InterlockedDecrement(&rs->refcount);
    if (rc == 0u) lnv_media_mf_shared_free_(rs);
    return rc;
}
static IUnknownVtbl g_mfrs_vtbl_ = { mfrs_qi_, mfrs_addref_, mfrs_release_ };

static HRESULT STDMETHODCALLTYPE mfbs_begin_read_(IMFByteStream *This, BYTE *pb, ULONG cb,
                                                  IMFAsyncCallback *pCb, IUnknown *pUnkState)
{
    LnvMfByteStream_ *s = (LnvMfByteStream_ *)This;
    ULONG got = 0u;
    HRESULT hr = mfbs_read_(This, pb, cb, &got);
    MfReadState_ *st;
    IMFAsyncResult *ar = NULL;
    if (FAILED(hr)) return hr;
    st = (MfReadState_ *)lnv_media_mf_shared_alloc_(sizeof(*st));
    if (st == NULL) return E_OUTOFMEMORY;
    st->lpVtbl = &g_mfrs_vtbl_;
    st->refcount = 1;
    st->bytes_read = got;
    hr = s->p_MFCreateAsyncResult((IUnknown *)st, pCb, pUnkState, &ar);
    mfrs_release_((IUnknown *)st);
    if (FAILED(hr)) return hr;
    IMFAsyncResult_SetStatus(ar, S_OK);
    /* KI-066: dispatch callback asynchronously via MFInvokeCallback; invoking pCb synchronously
     * inside BeginRead re-enters MF source resolvers (e.g. mfmkvsrcsnk.dll) before they finish
     * storing pending-read state and causes an access violation on malformed ADTS inputs. */
    if (pCb != NULL) hr = s->p_MFInvokeCallback(ar);
    IMFAsyncResult_Release(ar);
    return hr;
}

static HRESULT STDMETHODCALLTYPE mfbs_end_read_(IMFByteStream *This, IMFAsyncResult *pRes, ULONG *pcbRead)
{
    IUnknown *obj = NULL;
    HRESULT hr;
    (void)This;
    if (pRes == NULL || pcbRead == NULL) return E_POINTER;
    *pcbRead = 0u;
    hr = IMFAsyncResult_GetObject(pRes, &obj);
    if (SUCCEEDED(hr) && obj != NULL) {
        *pcbRead = ((MfReadState_ *)obj)->bytes_read;
        IUnknown_Release(obj);
    }
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE mfbs_write_(IMFByteStream *This, const BYTE *pb, ULONG cb, ULONG *pcbW)
{ (void)This; (void)pb; (void)cb; (void)pcbW; return E_NOTIMPL; }
static HRESULT STDMETHODCALLTYPE mfbs_begin_write_(IMFByteStream *This, const BYTE *pb, ULONG cb, IMFAsyncCallback *cbk, IUnknown *st)
{ (void)This; (void)pb; (void)cb; (void)cbk; (void)st; return E_NOTIMPL; }
static HRESULT STDMETHODCALLTYPE mfbs_end_write_(IMFByteStream *This, IMFAsyncResult *r, ULONG *pcbW)
{ (void)This; (void)r; (void)pcbW; return E_NOTIMPL; }
static HRESULT STDMETHODCALLTYPE mfbs_seek_(IMFByteStream *This, MFBYTESTREAM_SEEK_ORIGIN orig,
                                            LONGLONG off, DWORD flags, QWORD *pqwCur)
{
    LnvMfByteStream_ *s = (LnvMfByteStream_ *)This;
    int64_t r;
    (void)flags;
    EnterCriticalSection(&s->cs);
    if (s->closed || s->reader == NULL) {
        LeaveCriticalSection(&s->cs);
        return MF_E_SHUTDOWN;
    }
    if (orig == msoCurrent) {
        r = lnv_mf_stream_seek_(s->reader, s->base_offset + s->pos, (int64_t)off, true);
    } else if (off < 0 || (uint64_t)off > (uint64_t)INT64_MAX - s->base_offset) {
        r = -1;
    } else {
        r = lnv_mf_stream_seek_(s->reader, s->base_offset + s->pos, (int64_t)(s->base_offset + (uint64_t)off), false);
    }
    if (r >= (int64_t)s->base_offset) {
        s->pos = (QWORD)((uint64_t)r - s->base_offset);
        if (pqwCur != NULL) *pqwCur = s->pos;
    } else {
        r = -1;
    }
    LeaveCriticalSection(&s->cs);
    return r >= 0 ? S_OK : E_FAIL;
}
static HRESULT STDMETHODCALLTYPE mfbs_flush_(IMFByteStream *This) { (void)This; return S_OK; }
static HRESULT STDMETHODCALLTYPE mfbs_close_(IMFByteStream *This) { mfbs_detach_((LnvMfByteStream_ *)This); return S_OK; }

static IMFByteStreamVtbl g_mfbs_vtbl_ = {
    mfbs_qi_, mfbs_addref_, mfbs_release_,
    mfbs_get_caps_, mfbs_get_len_, mfbs_set_len_, mfbs_get_pos_, mfbs_set_pos_, mfbs_is_eos_,
    mfbs_read_, mfbs_begin_read_, mfbs_end_read_,
    mfbs_write_, mfbs_begin_write_, mfbs_end_write_,
    mfbs_seek_, mfbs_flush_, mfbs_close_
};

/* Minimal IMFAttributes shim returning MF_BYTESTREAM_CONTENT_TYPE ("audio/mp4" or "audio/aac"). */
static LnvMfByteStream_ *mfa_parent_(IMFAttributes *This)
{
    return (LnvMfByteStream_ *)((uint8_t *)This - offsetof(LnvMfByteStream_, attrVtbl));
}
static HRESULT STDMETHODCALLTYPE mfa_qi_(IMFAttributes *T, REFIID r, void **p) { return mfbs_qi_((IMFByteStream *)mfa_parent_(T), r, p); }
static ULONG STDMETHODCALLTYPE mfa_ar_(IMFAttributes *T) { return mfbs_addref_((IMFByteStream *)mfa_parent_(T)); }
static ULONG STDMETHODCALLTYPE mfa_rl_(IMFAttributes *T) { return mfbs_release_((IMFByteStream *)mfa_parent_(T)); }
static HRESULT STDMETHODCALLTYPE mfa_get_str_len_(IMFAttributes *T, REFGUID k, UINT32 *len)
{
    LnvMfByteStream_ *s = mfa_parent_(T);
    if (IsEqualGUID(k, &K_LNV_MF_BYTESTREAM_CTYPE) && s->mime_w != NULL) {
        *len = (UINT32)wcslen(s->mime_w);
        return S_OK;
    }
    return MF_E_ATTRIBUTENOTFOUND;
}
static HRESULT STDMETHODCALLTYPE mfa_get_str_(IMFAttributes *T, REFGUID k, LPWSTR buf, UINT32 cap, UINT32 *len)
{
    LnvMfByteStream_ *s = mfa_parent_(T);
    if (IsEqualGUID(k, &K_LNV_MF_BYTESTREAM_CTYPE) && s->mime_w != NULL) {
        UINT32 n = (UINT32)wcslen(s->mime_w);
        if (cap <= n) return HRESULT_FROM_WIN32(ERROR_INSUFFICIENT_BUFFER);
        memcpy(buf, s->mime_w, ((size_t)n + 1u) * sizeof(wchar_t));
        if (len != NULL) *len = n;
        return S_OK;
    }
    return MF_E_ATTRIBUTENOTFOUND;
}
static HRESULT STDMETHODCALLTYPE mfa_notfound_1_(IMFAttributes *T, REFGUID k, PROPVARIANT *v) { (void)T; (void)k; (void)v; return MF_E_ATTRIBUTENOTFOUND; }
static HRESULT STDMETHODCALLTYPE mfa_notfound_2_(IMFAttributes *T, REFGUID k, MF_ATTRIBUTE_TYPE *t) { (void)T; (void)k; (void)t; return MF_E_ATTRIBUTENOTFOUND; }
static HRESULT STDMETHODCALLTYPE mfa_notfound_3_(IMFAttributes *T, REFGUID k, REFPROPVARIANT v, BOOL *b) { (void)T; (void)k; (void)v; (void)b; return MF_E_ATTRIBUTENOTFOUND; }
static HRESULT STDMETHODCALLTYPE mfa_notfound_4_(IMFAttributes *T, IMFAttributes *o, MF_ATTRIBUTES_MATCH_TYPE m, BOOL *b) { (void)T; (void)o; (void)m; (void)b; return E_NOTIMPL; }
static HRESULT STDMETHODCALLTYPE mfa_notfound_u32_(IMFAttributes *T, REFGUID k, UINT32 *v) { (void)T; (void)k; (void)v; return MF_E_ATTRIBUTENOTFOUND; }
static HRESULT STDMETHODCALLTYPE mfa_notfound_u64_(IMFAttributes *T, REFGUID k, UINT64 *v) { (void)T; (void)k; (void)v; return MF_E_ATTRIBUTENOTFOUND; }
static HRESULT STDMETHODCALLTYPE mfa_notfound_dbl_(IMFAttributes *T, REFGUID k, double *v) { (void)T; (void)k; (void)v; return MF_E_ATTRIBUTENOTFOUND; }
static HRESULT STDMETHODCALLTYPE mfa_notfound_guid_(IMFAttributes *T, REFGUID k, GUID *v) { (void)T; (void)k; (void)v; return MF_E_ATTRIBUTENOTFOUND; }
static HRESULT STDMETHODCALLTYPE mfa_notfound_astr_(IMFAttributes *T, REFGUID k, LPWSTR *v, UINT32 *l) { (void)T; (void)k; (void)v; (void)l; return MF_E_ATTRIBUTENOTFOUND; }
static HRESULT STDMETHODCALLTYPE mfa_notfound_blob_(IMFAttributes *T, REFGUID k, UINT8 *b, UINT32 s, UINT32 *o) { (void)T; (void)k; (void)b; (void)s; (void)o; return MF_E_ATTRIBUTENOTFOUND; }
static HRESULT STDMETHODCALLTYPE mfa_notfound_ablob_(IMFAttributes *T, REFGUID k, UINT8 **b, UINT32 *s) { (void)T; (void)k; (void)b; (void)s; return MF_E_ATTRIBUTENOTFOUND; }
static HRESULT STDMETHODCALLTYPE mfa_notfound_unk_(IMFAttributes *T, REFGUID k, REFIID r, LPVOID *p) { (void)T; (void)k; (void)r; (void)p; return MF_E_ATTRIBUTENOTFOUND; }
static HRESULT STDMETHODCALLTYPE mfa_ro_1_(IMFAttributes *T, REFGUID k, REFPROPVARIANT v) { (void)T; (void)k; (void)v; return E_NOTIMPL; }
static HRESULT STDMETHODCALLTYPE mfa_ro_del_(IMFAttributes *T, REFGUID k) { (void)T; (void)k; return E_NOTIMPL; }
static HRESULT STDMETHODCALLTYPE mfa_ro_clr_(IMFAttributes *T) { (void)T; return E_NOTIMPL; }
static HRESULT STDMETHODCALLTYPE mfa_ro_u32_(IMFAttributes *T, REFGUID k, UINT32 v) { (void)T; (void)k; (void)v; return E_NOTIMPL; }
static HRESULT STDMETHODCALLTYPE mfa_ro_u64_(IMFAttributes *T, REFGUID k, UINT64 v) { (void)T; (void)k; (void)v; return E_NOTIMPL; }
static HRESULT STDMETHODCALLTYPE mfa_ro_dbl_(IMFAttributes *T, REFGUID k, double v) { (void)T; (void)k; (void)v; return E_NOTIMPL; }
static HRESULT STDMETHODCALLTYPE mfa_ro_guid_(IMFAttributes *T, REFGUID k, REFGUID v) { (void)T; (void)k; (void)v; return E_NOTIMPL; }
static HRESULT STDMETHODCALLTYPE mfa_ro_str_(IMFAttributes *T, REFGUID k, LPCWSTR v) { (void)T; (void)k; (void)v; return E_NOTIMPL; }
static HRESULT STDMETHODCALLTYPE mfa_ro_blob_(IMFAttributes *T, REFGUID k, const UINT8 *b, UINT32 s) { (void)T; (void)k; (void)b; (void)s; return E_NOTIMPL; }
static HRESULT STDMETHODCALLTYPE mfa_ro_unk_(IMFAttributes *T, REFGUID k, IUnknown *u) { (void)T; (void)k; (void)u; return E_NOTIMPL; }
static HRESULT STDMETHODCALLTYPE mfa_lock_(IMFAttributes *T) { (void)T; return S_OK; }
static HRESULT STDMETHODCALLTYPE mfa_cnt_(IMFAttributes *T, UINT32 *c) { (void)T; *c = 1u; return S_OK; }
static HRESULT STDMETHODCALLTYPE mfa_idx_(IMFAttributes *T, UINT32 i, GUID *g, PROPVARIANT *v) { (void)T; (void)i; (void)g; (void)v; return E_NOTIMPL; }
static HRESULT STDMETHODCALLTYPE mfa_copy_(IMFAttributes *T, IMFAttributes *d) { (void)T; (void)d; return E_NOTIMPL; }

static IMFAttributesVtbl g_mfa_vtbl_ = {
    mfa_qi_, mfa_ar_, mfa_rl_,
    mfa_notfound_1_, mfa_notfound_2_, mfa_notfound_3_, mfa_notfound_4_,
    mfa_notfound_u32_, mfa_notfound_u64_, mfa_notfound_dbl_, mfa_notfound_guid_,
    mfa_get_str_len_, mfa_get_str_, mfa_notfound_astr_,
    mfa_notfound_u32_, mfa_notfound_blob_, mfa_notfound_ablob_, mfa_notfound_unk_,
    mfa_ro_1_, mfa_ro_del_, mfa_ro_clr_, mfa_ro_u32_, mfa_ro_u64_, mfa_ro_dbl_,
    mfa_ro_guid_, mfa_ro_str_, mfa_ro_blob_, mfa_ro_unk_,
    mfa_lock_, mfa_lock_, mfa_cnt_, mfa_idx_, mfa_copy_
};

#define LNV_MF_NO_SEEK UINT64_MAX
/* The first AAC packet after a jump lacks its overlap with the packet before it, so decoding starts two
 * packets early (1024 frames each, 2048 for HE-AAC). */
#define LNV_MF_AAC_PREROLL_FRAMES 4096u
/* Closer than this to the first sample (two of the longest packets), reading from the start is as fast as a jump. */
#define LNV_MF_FROM_START_FRAMES 8192u
/* If the edit list leaves out more than this at the start, the first read begins with a jump, too. */
#define LNV_MF_LONG_CUT_FRAMES 262144u
/* With SBR (HE-AAC) the sound comes out of the decoder of Windows this much later than the packets say, in frames of the
 * lower rate (measured, KI-365). That of macOS takes it into account itself. */
#define LNV_MF_SBR_LATENCY_CORE_FRAMES 481u
/* KI-326: cap ADTS seek table at 16,384 points (4.5 hours at 1 point/s; 256 KiB), matching MP3. */
#define LNV_MF_MAX_ADTS_POINTS 16384u
/* KI-325: cap MP4 stts run table at 65,536 entries (~2 MiB) for untrusted files. */
#define LNV_MF_MAX_STTS_RUNS   65536u

typedef struct WinMfAdtsPoint_ {
    uint64_t byte_offset;
    uint64_t frame_index;
} WinMfAdtsPoint_;

typedef struct WinMfSttsRun_ {
    uint64_t start_dts;
    uint64_t start_frame;
    uint32_t count;
    uint32_t delta_ticks;
    uint32_t pkt_frames;
} WinMfSttsRun_;

typedef struct WinMfDecImpl_ {
    WinMfRuntime_     rt;
    IMFSourceReader  *reader;
    LnvMfByteStream_ *bs;
    uint32_t          bytes_per_frame;
    uint64_t          latency;           /* frames that the decoder is late by */
    uint64_t          tail_rem;          /* so many it still keeps at the end: silence takes their place */
    uint64_t          delay;             /* frames before the first one that is played, as the decoder gives them */
    uint64_t          skip_delay_rem;
    uint64_t          seek_raw_frame;    /* seek target, encoder delay included, until the first sample after it */
    uint64_t          max_output_frames; /* 0 = unlimited */
    uint64_t          emitted_frames;
    bool              eof;
    uint8_t          *buf;
    size_t            buf_cap;
    size_t            buf_head;
    size_t            buf_len;
    int64_t  time_shift;  /* see win_mf_find_shift_ */
    bool     shift_known;
    WinMfAlacPatch_ alac_patch; /* KI-389: hide trailing `btrt` in ALAC sample entry */
    WinMfAdtsPoint_ *adts_points; /* KI-326: seek table for raw ADTS `.aac`, built on first seek */
    uint32_t         adts_count;
    uint32_t         adts_cap;
    uint64_t         adts_total_frames;
    bool             adts_has_total;
    WinMfSttsRun_   *stts_runs;   /* KI-325: non-NULL only when MP4 `stts` has timestamp gaps */
    uint32_t         stts_count;
    uint32_t         stts_timescale;
    int64_t          stts_shift_ticks;
    bool             stts_loaded;
} WinMfDecImpl_;

static bool win_mf_mp4_box_(LnvMediaReader_ *r, int64_t pos, int64_t end,
                            uint8_t out_type[4], int64_t *out_pay, int64_t *out_next)
{
    uint8_t h[16];
    uint32_t sz32;
    uint64_t sz64;
    int64_t hlen = 8;
    if (pos < 0 || end < pos || end - pos < 8) return false;
    if (!lnv_mr_read_exact_at_(r, pos, h, 8u)) return false;
    sz32 = lnv_media_rd_u32be_(h);
    memcpy(out_type, h + 4, 4u);
    if (sz32 == 1u) {
        if (end - pos < 16 || !lnv_mr_read_exact_at_(r, pos + 8, h + 8, 8u)) return false;
        sz64 = lnv_media_rd_u64be_(h + 8);
        hlen = 16;
        if (sz64 < 16ULL || sz64 > (uint64_t)(end - pos)) return false;
    } else if (sz32 == 0u) {
        sz64 = (uint64_t)(end - pos);
    } else {
        if (sz32 < 8u || (int64_t)sz32 > end - pos) return false;
        sz64 = (uint64_t)sz32;
    }
    *out_pay = pos + hlen;
    *out_next = pos + (int64_t)sz64;
    return true;
}

static bool win_mf_mp4_find_child_(LnvMediaReader_ *r, int64_t start, int64_t end, const char fcc[4],
                                   uint32_t *io_boxes, int64_t *out_pay, int64_t *out_end)
{
    int64_t pos = start;
    while (pos + 8 <= end && *io_boxes < LNV_MEDIA_MAX_BOX_SCAN) {
        uint8_t t[4];
        int64_t pay = 0, next = 0;
        (*io_boxes)++;
        if (!win_mf_mp4_box_(r, pos, end, t, &pay, &next)) break;
        if (memcmp(t, fcc, 4u) == 0) {
            *out_pay = pay;
            *out_end = next;
            return true;
        }
        pos = next;
    }
    return false;
}

/* KI-389: Windows Media Foundation rejects a `btrt` box after the inner `alac` config box in `.mp4` ALAC.
 * Rewrite `btrt` to `free`; when `btrt` sits at the end of `alac` and `stsd`, also trim `alac` and `stsd`
 * sizes so `free` becomes a valid sibling box inside `stbl` and `alac` carries only the magic cookie. */
static WinMfAlacPatch_ win_mf_find_alac_btrt_(LnvMediaReader_ *r, int64_t trak_at)
{
    WinMfAlacPatch_ out;
    int64_t fsz, pay = 0, end = 0, stsd_pos = 0, pos;
    uint8_t t[4], sh[8];
    uint32_t boxes = 0u, entries, e;
    memset(&out, 0, sizeof(out));
    if (r == NULL || !r->is_seekable || trak_at < 4) return out;
    fsz = lnv_mr_size_(r);
    if (fsz < 16 || trak_at - 4 + 8 > fsz) return out;
    if (!win_mf_mp4_box_(r, trak_at - 4, fsz, t, &pay, &end) || memcmp(t, "trak", 4u) != 0) return out;
    if (!win_mf_mp4_find_child_(r, pay, end, "mdia", &boxes, &pay, &end)) return out;
    if (!win_mf_mp4_find_child_(r, pay, end, "minf", &boxes, &pay, &end)) return out;
    if (!win_mf_mp4_find_child_(r, pay, end, "stbl", &boxes, &pay, &end)) return out;
    if (!win_mf_mp4_find_child_(r, pay, end, "stsd", &boxes, &pay, &end)) return out;
    stsd_pos = pay - 8;
    if (end - pay < 8 || !lnv_mr_read_exact_at_(r, pay, sh, 8u)) return out;
    entries = lnv_media_rd_u32be_(sh + 4);
    if (entries > 16u) entries = 16u;
    pos = pay + 8;
    for (e = 0u; e < entries && pos + 8 <= end && boxes < LNV_MEDIA_MAX_BOX_SCAN; ++e) {
        int64_t epay = 0, enext = 0;
        boxes++;
        if (!win_mf_mp4_box_(r, pos, end, t, &epay, &enext)) break;
        if (memcmp(t, "alac", 4u) == 0 && enext - epay >= 28) {
            uint8_t eh[10];
            uint32_t ver = 0u, cboxes = 0u;
            int64_t hdr_pay, cpos;
            if (lnv_mr_read_exact_at_(r, epay, eh, 10u) && sh[0] == 0u) {
                ver = lnv_media_rd_u16be_(eh + 8);
            }
            hdr_pay = (ver == 1u) ? 44 : (ver == 2u ? 64 : 28);
            cpos = epay + hdr_pay;
            while (cpos + 8 <= enext && cboxes < 64u && boxes < LNV_MEDIA_MAX_BOX_SCAN) {
                int64_t cpay = 0, cnext = 0;
                cboxes++;
                boxes++;
                if (!win_mf_mp4_box_(r, cpos, enext, t, &cpay, &cnext)) break;
                if (memcmp(t, "btrt", 4u) == 0) {
                    const int64_t btrt_sz = cnext - cpos;
                    const int64_t alac_sz = enext - pos;
                    const int64_t stsd_sz = end - stsd_pos;
                    out.btrt_at = cpos + 4;
                    if (cnext == enext && enext == end && epay == pos + 8 && stsd_pos >= 0 &&
                        btrt_sz >= 8 && alac_sz > btrt_sz + hdr_pay + 8 && stsd_sz > btrt_sz + 16 &&
                        alac_sz <= (int64_t)UINT32_MAX && stsd_sz <= (int64_t)UINT32_MAX) {
                        uint8_t stsd_hdr[8];
                        if (lnv_mr_read_exact_at_(r, stsd_pos, stsd_hdr, 8u) &&
                            memcmp(stsd_hdr + 4, "stsd", 4u) == 0 && lnv_media_rd_u32be_(stsd_hdr) >= 8u) {
                            out.alac_sz_at = pos;
                            out.alac_new_sz = (uint32_t)(alac_sz - btrt_sz);
                            out.stsd_sz_at = stsd_pos;
                            out.stsd_new_sz = (uint32_t)(stsd_sz - btrt_sz);
                        }
                    }
                    return out;
                }
                cpos = cnext;
            }
        }
        pos = enext;
    }
    return out;
}

static void win_mf_close_reader_(WinMfDecImpl_ *imp)
{
    if (imp->bs != NULL) mfbs_detach_(imp->bs); /* the source may hold the stream longer than the reader lives */
    if (imp->reader != NULL) IMFSourceReader_Release(imp->reader);
    if (imp->bs != NULL) IMFByteStream_Release((IMFByteStream *)imp->bs);
    imp->reader = NULL;
    imp->bs = NULL;
}

static void (*win_mf_seen_)(IMFByteStream *file, void *user);
static void *win_mf_seen_user_;

void lnv_media_mf_sound_file_for_test_(void (*seen)(IMFByteStream *file, void *user), void *user)
{
    win_mf_seen_ = seen;
    win_mf_seen_user_ = user;
}

/* A reader at `base_offset` of the file that gives PCM in the format of `dec->output_spec`. */
static LnvResult win_mf_open_reader_at_(LnvMediaAudioDecoder *dec, WinMfDecImpl_ *imp, uint64_t base_offset)
{
    LnvMfByteStream_ *bs = (LnvMfByteStream_ *)lnv_media_mf_shared_alloc_(sizeof(*bs));
    IMFMediaType *req_mt = NULL;
    HRESULT hr;

    if (bs == NULL) return LNV_ERR_OUT_OF_MEMORY;
    bs->lpVtbl = &g_mfbs_vtbl_;
    bs->attrVtbl = &g_mfa_vtbl_;
    bs->refcount = 1;
    bs->reader = &dec->source->reader;
    bs->p_MFCreateAsyncResult = imp->rt.p_MFCreateAsyncResult;
    bs->p_MFInvokeCallback = imp->rt.p_MFInvokeCallback;
    bs->mime_w = dec->source->is_adts_aac ? L"audio/aac" : L"audio/mp4";
    bs->trak_at = dec->source->mp4_info.trak_at;
    bs->base_offset = base_offset;
    bs->alac_patch = imp->alac_patch;
    InitializeCriticalSection(&bs->cs);
    imp->bs = bs;
    if (win_mf_seen_ != NULL) win_mf_seen_((IMFByteStream *)bs, win_mf_seen_user_);
    if (!dec->source->reader.is_seekable) (void)lnv_mf_stream_seek_(&dec->source->reader, 0u, 0, false);

    hr = imp->rt.p_MFCreateSourceReaderFromByteStream((IMFByteStream *)bs, NULL, &imp->reader);
    if (FAILED(hr)) {
        win_mf_close_reader_(imp);
        return LNV_ERR_INVALID_DATA;
    }
    hr = imp->rt.p_MFCreateMediaType(&req_mt);
    if (SUCCEEDED(hr)) {
        bool is_f32 = (dec->output_spec.format == LNV_AUDIO_FMT_F32);
        UINT32 bits = lnv_media_bits_per_sample_(dec->output_spec.format);
        IMFMediaType_SetGUID(req_mt, &K_LNV_MF_MT_MAJOR_TYPE, &K_LNV_MF_MEDIATYPE_AUDIO);
        IMFMediaType_SetGUID(req_mt, &K_LNV_MF_MT_SUBTYPE, is_f32 ? &K_LNV_MFAUDIO_FLOAT : &K_LNV_MFAUDIO_PCM);
        IMFMediaType_SetUINT32(req_mt, &K_LNV_MF_MT_AUDIO_BITS, bits);
        hr = IMFSourceReader_SetCurrentMediaType(imp->reader, (DWORD)MF_SOURCE_READER_FIRST_AUDIO_STREAM, NULL, req_mt);
        IMFMediaType_Release(req_mt);
    }
    if (FAILED(hr)) {
        win_mf_close_reader_(imp);
        return LNV_ERR_UNSUPPORTED;
    }
    return LNV_OK;
}

static LnvResult win_mf_open_reader_(LnvMediaAudioDecoder *dec, WinMfDecImpl_ *imp)
{
    return win_mf_open_reader_at_(dec, imp, 0u);
}

/* ==== KI-326: Raw ADTS `.aac` header scanner & seek table ==================================== */

static bool win_mf_parse_adts_hdr_(const uint8_t h[7], uint32_t *out_frame_len, uint32_t *out_blocks)
{
    uint32_t sr_idx, hdr_len, flen;
    if (h[0] != 0xFFu || (h[1] & 0xF6u) != 0xF0u) return false;
    sr_idx = (uint32_t)((h[2] >> 2) & 0x0Fu);
    if (sr_idx >= 13u) return false;
    hdr_len = (h[1] & 0x01u) != 0u ? 7u : 9u;
    flen = (((uint32_t)(h[3] & 0x03u)) << 11) | ((uint32_t)h[4] << 3) | ((uint32_t)(h[5] >> 5));
    if (flen < hdr_len) return false;
    *out_frame_len = flen;
    *out_blocks = (uint32_t)(h[6] & 0x03u) + 1u;
    return true;
}

static uint32_t win_mf_adts_spb_(const LnvMediaAudioDecoder *dec)
{
    if (dec->native_spec.sample_rate > 0u && dec->output_spec.sample_rate == 2u * dec->native_spec.sample_rate) {
        return 2048u;
    }
    return 1024u;
}

/* Scan ADTS packet headers from `(start_off, start_frame)`. When `build_table` is true, scans to EOF and
 * populates `imp->adts_points` (capped at LNV_MF_MAX_ADTS_POINTS, doubling stride in place when full; OOM
 * simply discards the table without failing). Always returns the last packet starting at or before `want_frame`. */
static LnvResult win_mf_scan_adts_(LnvMediaAudioDecoder *dec, WinMfDecImpl_ *imp,
                                   uint64_t start_off, uint64_t start_frame, uint64_t want_frame,
                                   bool build_table, uint64_t *out_pkt_off, uint64_t *out_pkt_frame)
{
    LnvMediaReader_ *r = &dec->source->reader;
    const int64_t fsz_i = lnv_mr_size_(r);
    const uint64_t fsz = fsz_i > 0 ? (uint64_t)fsz_i : 0u;
    const uint32_t spb = win_mf_adts_spb_(dec);
    uint64_t stride_frames = dec->output_spec.sample_rate >= spb ? (uint64_t)dec->output_spec.sample_rate : (uint64_t)spb;
    uint64_t next_record = start_frame;
    uint64_t pos = start_off;
    uint64_t frame = start_frame;
    uint64_t best_off = start_off;
    uint64_t best_frame = start_frame;
    bool locked = false;
    bool table_oom = false;
    uint8_t buf[4096];
    uint64_t buf_off = 0u;
    size_t buf_len = 0u;

    *out_pkt_off = start_off;
    *out_pkt_frame = start_frame;
    if (!r->is_seekable || fsz < 7u || start_off >= fsz) return LNV_OK;

    while (pos + 7u <= fsz) {
        uint8_t h[10];
        uint32_t flen = 0u, blocks = 0u;
        size_t need = (fsz - pos >= 10u) ? 10u : 7u;
        if (pos < buf_off || pos + need > buf_off + buf_len) {
            size_t want_bytes = (fsz - pos < sizeof(buf)) ? (size_t)(fsz - pos) : sizeof(buf);
            int64_t got = lnv_mr_read_at_(r, (int64_t)pos, buf, want_bytes);
            if (got < 0) return LNV_ERR_IO;
            if ((size_t)got < 7u) break;
            buf_off = pos;
            buf_len = (size_t)got;
            if (need > buf_len) need = buf_len;
        }
        memcpy(h, buf + (size_t)(pos - buf_off), need);

        if (win_mf_parse_adts_hdr_(h, &flen, &blocks) && (uint64_t)flen <= fsz - pos) {
            bool valid = true;
            if (!locked && pos + (uint64_t)flen + 7u <= fsz) {
                /* Confirm the following sync word when resyncing so random 0xFF 0xF1 in junk does not lock. */
                uint8_t nh[7];
                uint32_t nlen = 0u, nblk = 0u;
                const uint64_t next_pos = pos + (uint64_t)flen;
                if (next_pos >= buf_off && next_pos + 7u <= buf_off + buf_len) {
                    memcpy(nh, buf + (size_t)(next_pos - buf_off), 7u);
                    valid = win_mf_parse_adts_hdr_(nh, &nlen, &nblk) && (uint64_t)nlen <= fsz - next_pos;
                } else {
                    int64_t ngot = lnv_mr_read_at_(r, (int64_t)next_pos, nh, 7u);
                    if (ngot < 0) return LNV_ERR_IO;
                    valid = (ngot == 7) && win_mf_parse_adts_hdr_(nh, &nlen, &nblk) && (uint64_t)nlen <= fsz - next_pos;
                }
            }
            if (valid) {
                const uint64_t step_frames = (uint64_t)blocks * (uint64_t)spb;
                locked = true;
                if (frame <= want_frame) {
                    best_off = pos;
                    best_frame = frame;
                }
                if (build_table && !table_oom && (imp->adts_count == 0u || frame >= next_record)) {
                    if (imp->adts_count == LNV_MF_MAX_ADTS_POINTS) {
                        uint32_t k;
                        for (k = 0u; k < LNV_MF_MAX_ADTS_POINTS / 2u; ++k) {
                            imp->adts_points[k] = imp->adts_points[k * 2u];
                        }
                        imp->adts_count = LNV_MF_MAX_ADTS_POINTS / 2u;
                        if (stride_frames <= UINT64_MAX / 2u) stride_frames *= 2u;
                    }
                    if (imp->adts_count == imp->adts_cap) {
                        uint32_t ncap = imp->adts_cap == 0u ? 64u : imp->adts_cap * 2u;
                        size_t obytes, nbytes;
                        WinMfAdtsPoint_ *npts;
                        if (ncap > LNV_MF_MAX_ADTS_POINTS) ncap = LNV_MF_MAX_ADTS_POINTS;
                        obytes = (size_t)imp->adts_cap * sizeof(WinMfAdtsPoint_);
                        if (ncap <= imp->adts_cap ||
                            lnv_mul_overflow_size((size_t)ncap, sizeof(WinMfAdtsPoint_), &nbytes)) {
                            table_oom = true;
                        } else {
                            npts = (WinMfAdtsPoint_ *)lnv_realloc(dec->alloc, imp->adts_points, obytes, nbytes,
                                                                  LNV_ALIGNOF(WinMfAdtsPoint_));
                            if (npts == NULL) {
                                table_oom = true;
                            } else {
                                imp->adts_points = npts;
                                imp->adts_cap = ncap;
                            }
                        }
                    }
                    if (!table_oom) {
                        imp->adts_points[imp->adts_count].byte_offset = pos;
                        imp->adts_points[imp->adts_count].frame_index = frame;
                        imp->adts_count++;
                        next_record = (frame <= UINT64_MAX - stride_frames) ? (frame + stride_frames) : UINT64_MAX;
                    }
                }
                pos += (uint64_t)flen;
                if (frame > LNV_MEDIA_MAX_TOTAL_FRAMES - step_frames) {
                    frame = LNV_MEDIA_MAX_TOTAL_FRAMES;
                    break;
                }
                frame += step_frames;
                if (!build_table && frame > want_frame) break;
                continue;
            }
        }

        locked = false;
        if (need >= 10u) {
            uint64_t id3_sz = 0u;
            if (lnv_media_peek_id3v2_size_(h, &id3_sz, NULL) && id3_sz > 0u && id3_sz <= fsz - pos) {
                pos += id3_sz;
                continue;
            }
        }
        pos += 1u;
    }

    if (build_table) {
        if (table_oom && imp->adts_points != NULL) {
            lnv_free(dec->alloc, imp->adts_points, (size_t)imp->adts_cap * sizeof(WinMfAdtsPoint_),
                     LNV_ALIGNOF(WinMfAdtsPoint_));
            imp->adts_points = NULL;
            imp->adts_count = 0u;
            imp->adts_cap = 0u;
        }
        imp->adts_total_frames = frame;
        imp->adts_has_total = true;
    }
    *out_pkt_off = best_off;
    *out_pkt_frame = best_frame;
    return LNV_OK;
}

static LnvResult win_mf_adts_seek_(LnvMediaAudioDecoder *dec, WinMfDecImpl_ *imp,
                                   uint64_t target_frame, uint64_t *out_actual)
{
    WinComScope_ com;
    LnvResult r = LNV_OK;
    uint64_t raw_target, want_start;
    uint64_t pkt_off = dec->source->audio_start_offset, pkt_frame = 0u;

    if (target_frame == 0u) {
        if (!win_com_enter_(&com)) return LNV_ERR_IO;
        win_mf_close_reader_(imp);
        r = win_mf_open_reader_at_(dec, imp, 0u);
        win_com_leave_(&com);
        if (r == LNV_ERR_INVALID_DATA) r = LNV_ERR_IO;
        if (r != LNV_OK) return r;
        imp->buf_head = 0u;
        imp->buf_len = 0u;
        imp->skip_delay_rem = imp->delay;
        imp->seek_raw_frame = LNV_MF_NO_SEEK;
        imp->tail_rem = imp->latency;
        imp->emitted_frames = 0u;
        imp->eof = false;
        if (out_actual != NULL) *out_actual = 0u;
        return LNV_OK;
    }

    raw_target = target_frame < (uint64_t)INT64_MAX - imp->delay ? target_frame + imp->delay : (uint64_t)INT64_MAX;
    want_start = raw_target > LNV_MF_AAC_PREROLL_FRAMES ? raw_target - LNV_MF_AAC_PREROLL_FRAMES : 0u;

    if (imp->adts_points == NULL) {
        r = win_mf_scan_adts_(dec, imp, dec->source->audio_start_offset, 0u, want_start, true, &pkt_off, &pkt_frame);
        if (r != LNV_OK) {
            if (imp->adts_points != NULL) {
                lnv_free(dec->alloc, imp->adts_points, (size_t)imp->adts_cap * sizeof(WinMfAdtsPoint_),
                         LNV_ALIGNOF(WinMfAdtsPoint_));
                imp->adts_points = NULL;
                imp->adts_count = 0u;
                imp->adts_cap = 0u;
            }
            if (win_com_enter_(&com)) {
                win_mf_close_reader_(imp);
                win_com_leave_(&com);
            }
            imp->eof = false;
            return r;
        }
    } else {
        uint32_t lo = 0u, hi = imp->adts_count;
        while (lo + 1u < hi) {
            uint32_t mid = lo + (hi - lo) / 2u;
            if (imp->adts_points[mid].frame_index <= want_start) lo = mid;
            else hi = mid;
        }
        r = win_mf_scan_adts_(dec, imp, imp->adts_points[lo].byte_offset, imp->adts_points[lo].frame_index,
                              want_start, false, &pkt_off, &pkt_frame);
        if (r != LNV_OK) {
            if (win_com_enter_(&com)) {
                win_mf_close_reader_(imp);
                win_com_leave_(&com);
            }
            imp->eof = false;
            return r;
        }
    }

    if (imp->adts_has_total && target_frame >= imp->adts_total_frames) {
        imp->buf_head = 0u;
        imp->buf_len = 0u;
        imp->tail_rem = 0u;
        imp->emitted_frames = imp->adts_total_frames;
        imp->eof = true;
        if (out_actual != NULL) *out_actual = imp->adts_total_frames;
        return LNV_OK;
    }

    if (!win_com_enter_(&com)) return LNV_ERR_IO;
    win_mf_close_reader_(imp);
    r = win_mf_open_reader_at_(dec, imp, pkt_off);
    win_com_leave_(&com);
    if (r == LNV_ERR_INVALID_DATA) r = LNV_ERR_IO;
    imp->eof = false;
    if (r != LNV_OK) return r;

    imp->buf_head = 0u;
    imp->buf_len = 0u;
    imp->skip_delay_rem = raw_target > pkt_frame ? raw_target - pkt_frame : 0u;
    imp->seek_raw_frame = LNV_MF_NO_SEEK;
    imp->tail_rem = imp->latency;
    imp->emitted_frames = target_frame;
    if (out_actual != NULL) *out_actual = target_frame;
    return LNV_OK;
}

/* A sample time in frames. The nearest one, because times are cut to 100 ns. */
static uint64_t win_mf_time_to_frames_(const LnvMediaAudioDecoder *dec, LONGLONG ts)
{
    uint64_t half_frames = 0u;
    if (ts <= 0) return 0u;
    (void)lnv_media_mul_div_u64_((uint64_t)ts, (uint64_t)dec->output_spec.sample_rate * 2u, 10000000ULL, &half_frames);
    return half_frames / 2u + (half_frames & 1u);
}

/* ==== KI-325: MP4 `stts` sample-table time <-> frame conversion ============================== */

static uint64_t win_mf_hns_to_ticks_(LONGLONG ts, uint32_t timescale)
{
    uint64_t half = 0u;
    if (ts <= 0 || timescale == 0u) return 0u;
    (void)lnv_media_mul_div_u64_((uint64_t)ts, (uint64_t)timescale * 2u, 10000000ULL, &half);
    return half / 2u + (half & 1u);
}

static uint64_t win_mf_ticks_to_hns_(uint64_t ticks, uint32_t timescale)
{
    uint64_t hns = 0u;
    if (timescale == 0u) return 0u;
    if (!lnv_media_mul_div_u64_(ticks, 10000000ULL, (uint64_t)timescale, &hns) || hns > (uint64_t)INT64_MAX) {
        return (uint64_t)INT64_MAX;
    }
    return hns;
}

static uint32_t win_mf_read_alac_frame_len_(LnvMediaReader_ *r, int64_t stbl_pay, int64_t stbl_end)
{
    int64_t pay = 0, end = 0, pos;
    uint8_t t[4], sh[8];
    uint32_t boxes = 0u, entries, e;
    if (!win_mf_mp4_find_child_(r, stbl_pay, stbl_end, "stsd", &boxes, &pay, &end)) return 4096u;
    if (end - pay < 8 || !lnv_mr_read_exact_at_(r, pay, sh, 8u)) return 4096u;
    entries = lnv_media_rd_u32be_(sh + 4);
    if (entries > 16u) entries = 16u;
    pos = pay + 8;
    for (e = 0u; e < entries && pos + 8 <= end && boxes < LNV_MEDIA_MAX_BOX_SCAN; ++e) {
        int64_t epay = 0, enext = 0;
        boxes++;
        if (!win_mf_mp4_box_(r, pos, end, t, &epay, &enext)) break;
        if (memcmp(t, "alac", 4u) == 0 && enext - epay >= 28) {
            uint8_t eh[10];
            uint32_t ver = 0u, cboxes = 0u;
            int64_t hdr_pay, cpos;
            if (lnv_mr_read_exact_at_(r, epay, eh, 10u) && sh[0] == 0u) ver = lnv_media_rd_u16be_(eh + 8);
            hdr_pay = (ver == 1u) ? 44 : (ver == 2u ? 64 : 28);
            cpos = epay + hdr_pay;
            while (cpos + 8 <= enext && cboxes < 64u && boxes < LNV_MEDIA_MAX_BOX_SCAN) {
                int64_t cpay = 0, cnext = 0;
                cboxes++;
                boxes++;
                if (!win_mf_mp4_box_(r, cpos, enext, t, &cpay, &cnext)) break;
                if (memcmp(t, "alac", 4u) == 0 && cnext - cpay >= 8) {
                    uint8_t cfg[8];
                    if (lnv_mr_read_exact_at_(r, cpay, cfg, 8u)) {
                        uint32_t flen = lnv_media_rd_u32be_(cfg + 4);
                        if (flen > 0u && flen <= 65536u) return flen;
                    }
                }
                cpos = cnext;
            }
        }
        pos = enext;
    }
    return 4096u;
}

/* Load the audio track's `stts` table once when it contains timestamp gaps (delta != decoded packet frames). The last
 * packet of nearly every file is shorter than the others; nothing begins behind it, so that is none.
 * Normal contiguous M4A files keep stts_runs == NULL with zero memory overhead. */
static void win_mf_load_stts_(LnvMediaAudioDecoder *dec, WinMfDecImpl_ *imp)
{
    LnvMediaReader_ *r = &dec->source->reader;
    const int64_t trak_at = dec->source->mp4_info.trak_at;
    int64_t fsz, pay = 0, end = 0, stbl_pay = 0, stbl_end = 0;
    uint8_t t[4], sh[8];
    uint32_t boxes = 0u, n, i, timescale, out_sr, pkt_cap;
    bool is_aac, has_gap = false;
    uint8_t part[64][8];
    size_t bytes;
    WinMfSttsRun_ *runs;
    uint64_t cur_dts = 0u, cur_frame = 0u;

    if (imp->stts_loaded) return;
    if (dec->source->is_adts_aac || !dec->source->mp4_info.valid || !r->is_seekable || trak_at < 4) {
        imp->stts_loaded = true;
        return;
    }
    fsz = lnv_mr_size_(r);
    if (fsz < 16 || trak_at - 4 + 8 > fsz) return;
    if (!win_mf_mp4_box_(r, trak_at - 4, fsz, t, &pay, &end) || memcmp(t, "trak", 4u) != 0) return;
    if (!win_mf_mp4_find_child_(r, pay, end, "mdia", &boxes, &pay, &end)) return;
    if (!win_mf_mp4_find_child_(r, pay, end, "minf", &boxes, &pay, &end)) return;
    if (!win_mf_mp4_find_child_(r, pay, end, "stbl", &boxes, &stbl_pay, &stbl_end)) return;
    if (!win_mf_mp4_find_child_(r, stbl_pay, stbl_end, "stts", &boxes, &pay, &end)) return;
    if (end - pay < 8 || !lnv_mr_read_exact_at_(r, pay, sh, 8u)) return;
    n = lnv_media_rd_u32be_(sh + 4);
    if (n == 0u || n > LNV_MF_MAX_STTS_RUNS || (int64_t)n * 8 > end - (pay + 8)) {
        imp->stts_loaded = true;
        return;
    }

    out_sr = dec->output_spec.sample_rate;
    timescale = dec->source->mp4_info.timescale != 0u ? dec->source->mp4_info.timescale : out_sr;
    if (out_sr == 0u || timescale == 0u) return;

    is_aac = (dec->source->mp4_info.audio_codec == LNV_MEDIA_CODEC_AAC);
    if (is_aac) {
        pkt_cap = 1024u;
        if ((dec->source->mp4_info.sbr_core_rate != 0u && out_sr == 2u * dec->source->mp4_info.sbr_core_rate) ||
            (dec->native_spec.sample_rate > 0u && out_sr == 2u * dec->native_spec.sample_rate)) {
            pkt_cap = 2048u;
        }
    } else {
        pkt_cap = win_mf_read_alac_frame_len_(r, stbl_pay, stbl_end);
    }

    if (lnv_mul_overflow_size((size_t)n, sizeof(WinMfSttsRun_), &bytes)) return;
    runs = (WinMfSttsRun_ *)lnv_alloc(dec->alloc, bytes, LNV_ALIGNOF(WinMfSttsRun_));
    if (runs == NULL) return;

    for (i = 0u; i < n; ++i) {
        const uint8_t *eb = part[i % 64u];
        uint32_t cnt, delta, pf;
        uint64_t df = 0u, span_dts, span_frames;
        if (i % 64u == 0u &&
            !lnv_mr_read_exact_at_(r, pay + 8 + (int64_t)i * 8, part[0], (size_t)(n - i < 64u ? n - i : 64u) * 8u)) {
            lnv_free(dec->alloc, runs, bytes, LNV_ALIGNOF(WinMfSttsRun_));
            return;
        }
        cnt = lnv_media_rd_u32be_(eb);
        delta = lnv_media_rd_u32be_(eb + 4);
        (void)lnv_media_mul_div_u64_((uint64_t)delta, (uint64_t)out_sr, (uint64_t)timescale, &df);
        if (is_aac) {
            pf = pkt_cap;
        } else {
            pf = (df > 0u && df <= (uint64_t)pkt_cap) ? (uint32_t)df : pkt_cap;
        }
        if ((df != (uint64_t)pf || delta == 0u) && cnt > (i + 1u == n ? 1u : 0u)) has_gap = true;
        runs[i].start_dts = cur_dts;
        runs[i].start_frame = cur_frame;
        runs[i].count = cnt;
        runs[i].delta_ticks = delta;
        runs[i].pkt_frames = pf;
        span_dts = (uint64_t)cnt * (uint64_t)delta;
        span_frames = (uint64_t)cnt * (uint64_t)pf;
        cur_dts = (span_dts <= UINT64_MAX - cur_dts) ? (cur_dts + span_dts) : UINT64_MAX;
        cur_frame = (span_frames <= UINT64_MAX - cur_frame) ? (cur_frame + span_frames) : UINT64_MAX;
    }

    imp->stts_loaded = true;
    if (!has_gap) {
        lnv_free(dec->alloc, runs, bytes, LNV_ALIGNOF(WinMfSttsRun_));
        return;
    }
    imp->stts_runs = runs;
    imp->stts_count = n;
    imp->stts_timescale = timescale;
}

static uint64_t win_mf_stts_frame_to_ticks_(const WinMfDecImpl_ *imp, uint64_t raw_frame)
{
    uint32_t lo = 0u, hi = imp->stts_count;
    const WinMfSttsRun_ *r;
    uint64_t k, add;
    while (lo + 1u < hi) {
        uint32_t mid = lo + (hi - lo) / 2u;
        if (imp->stts_runs[mid].start_frame <= raw_frame) lo = mid;
        else hi = mid;
    }
    r = &imp->stts_runs[lo];
    if (raw_frame <= r->start_frame || r->pkt_frames == 0u) return r->start_dts;
    k = (raw_frame - r->start_frame) / (uint64_t)r->pkt_frames;
    if (k > (uint64_t)r->count) k = (uint64_t)r->count;
    add = k * (uint64_t)r->delta_ticks;
    return (add <= UINT64_MAX - r->start_dts) ? (r->start_dts + add) : UINT64_MAX;
}

static uint64_t win_mf_stts_ticks_to_frame_(const WinMfDecImpl_ *imp, uint64_t dts_ticks)
{
    uint32_t lo = 0u, hi = imp->stts_count;
    const WinMfSttsRun_ *r;
    uint64_t rem, k, add;
    while (lo + 1u < hi) {
        uint32_t mid = lo + (hi - lo) / 2u;
        if (imp->stts_runs[mid].start_dts <= dts_ticks) lo = mid;
        else hi = mid;
    }
    r = &imp->stts_runs[lo];
    if (dts_ticks <= r->start_dts || r->delta_ticks == 0u) return r->start_frame;
    rem = dts_ticks - r->start_dts;
    k = (rem + (uint64_t)(r->delta_ticks / 2u)) / (uint64_t)r->delta_ticks;
    if (k > (uint64_t)r->count) k = (uint64_t)r->count;
    add = k * (uint64_t)r->pkt_frames;
    return (add <= UINT64_MAX - r->start_frame) ? (r->start_frame + add) : UINT64_MAX;
}

/* By how much the times of the source are ahead of the frames that the packets hold. An edit list that leaves out
 * the encoder delay is ignored by some versions of Windows (0), subtracted by others (Server 2025: -delay) and
 * added by others (Server 2022: +delay). Times below zero are cut to zero, so the first time above it counts. */
static void win_mf_find_shift_(LnvMediaAudioDecoder *dec, WinMfDecImpl_ *imp)
{
    uint64_t frames = 0u;
    int64_t shift = 0;
    int64_t shift_ticks = 0;
    uint32_t k;
    if (imp->shift_known) return;
    win_mf_load_stts_(dec, imp); /* the shift is measured with it, so no later than that */
    win_mf_close_reader_(imp);
    /* The start of the file may be out of reach while the target is not: then go on without, and try again next time. */
    if (win_mf_open_reader_(dec, imp) != LNV_OK) return;
    for (k = 0u; k < 64u; k++) {
        DWORD sidx = 0, flags = 0, len = 0u;
        LONGLONG ts = 0;
        IMFSample *sample = NULL;
        HRESULT hr = IMFSourceReader_ReadSample(imp->reader, (DWORD)MF_SOURCE_READER_FIRST_AUDIO_STREAM, 0, &sidx,
                                                &flags, &ts, &sample);
        if (FAILED(hr)) return;
        if (sample != NULL) {
            (void)IMFSample_GetTotalLength(sample, &len);
            IMFSample_Release(sample);
        }
        if (len == 0u || (flags & MF_SOURCE_READERF_ENDOFSTREAM) != 0u) return;
        if (k > 0u && ts > 0) {
            if (imp->stts_runs != NULL) {
                const uint64_t exp_ticks = win_mf_stts_frame_to_ticks_(imp, frames);
                const uint64_t got_ticks = win_mf_hns_to_ticks_(ts, imp->stts_timescale);
                shift_ticks = (int64_t)got_ticks - (int64_t)exp_ticks;
            }
            shift = (int64_t)win_mf_time_to_frames_(dec, ts) - (int64_t)frames;
            break;
        }
        frames += (uint64_t)(len / imp->bytes_per_frame);
        if (ts == 0 && k > 0u) {
            shift = -(int64_t)(imp->delay - imp->latency); /* if all that is read is left out */
            if (imp->stts_runs != NULL) {
                shift_ticks = -(int64_t)win_mf_stts_frame_to_ticks_(imp, imp->delay - imp->latency);
            }
        }
    }
    imp->time_shift = shift;
    imp->stts_shift_ticks = shift_ticks;
    imp->shift_known = true;
}

static LnvResult win_mf_read_frames_(LnvMediaAudioDecoder *dec, void *out_pcm,
                                     uint32_t max_frames, uint32_t *out_read)
{
    WinMfDecImpl_ *imp = (WinMfDecImpl_ *)dec->impl;
    uint32_t bpf = imp->bytes_per_frame;
    uint32_t written = 0u;
    uint8_t *dst = (uint8_t *)out_pcm;
    WinComScope_ com;
    LnvResult res = LNV_OK;

    *out_read = 0u;
    if (imp->reader == NULL && !imp->eof) return LNV_ERR_IO; /* the last seek failed */
    if (!win_com_enter_(&com)) {
        return LNV_ERR_IO;
    }
    while (written < max_frames) {
        if (imp->max_output_frames > 0u && imp->emitted_frames >= imp->max_output_frames) {
            imp->eof = true;
            break;
        }
        if (imp->buf_len >= (size_t)bpf) {
            uint32_t avail_frames = (uint32_t)(imp->buf_len / (size_t)bpf);
            if (imp->skip_delay_rem > 0u) {
                uint32_t drop = (uint32_t)(imp->skip_delay_rem < avail_frames ? imp->skip_delay_rem : avail_frames);
                imp->buf_head += (size_t)drop * (size_t)bpf;
                imp->buf_len  -= (size_t)drop * (size_t)bpf;
                imp->skip_delay_rem -= drop;
                continue;
            }
            {
                uint32_t take = max_frames - written;
                if (take > avail_frames) take = avail_frames;
                if (imp->max_output_frames > 0u) {
                    uint64_t rem_allowed = imp->max_output_frames - imp->emitted_frames;
                    if ((uint64_t)take > rem_allowed) take = (uint32_t)rem_allowed;
                }
                memcpy(dst + (size_t)written * (size_t)bpf, imp->buf + imp->buf_head, (size_t)take * (size_t)bpf);
                imp->buf_head += (size_t)take * (size_t)bpf;
                imp->buf_len  -= (size_t)take * (size_t)bpf;
                written += take;
                imp->emitted_frames += take;
            }
            continue;
        }
        if (imp->eof) {
            uint64_t take = imp->skip_delay_rem < imp->tail_rem ? imp->skip_delay_rem : imp->tail_rem;
            imp->skip_delay_rem -= take;
            imp->tail_rem -= take;
            take = imp->tail_rem < max_frames - written ? imp->tail_rem : max_frames - written;
            if (imp->max_output_frames > 0u && take > imp->max_output_frames - imp->emitted_frames) {
                take = imp->max_output_frames - imp->emitted_frames;
            }
            if (take == 0u) break;
            memset(dst + (size_t)written * (size_t)bpf, 0, (size_t)take * (size_t)bpf);
            imp->tail_rem -= take;
            imp->emitted_frames += take;
            written += (uint32_t)take;
            continue;
        }

        {
            DWORD sidx = 0, flags = 0;
            LONGLONG ts = 0;
            IMFSample *sample = NULL;
            IMFMediaBuffer *mbuf = NULL;
            HRESULT hr = IMFSourceReader_ReadSample(imp->reader, (DWORD)MF_SOURCE_READER_FIRST_AUDIO_STREAM,
                                                    0, &sidx, &flags, &ts, &sample);
            if (FAILED(hr)) {
                res = LNV_ERR_IO;
                goto done;
            }
            if ((flags & MF_SOURCE_READERF_ENDOFSTREAM) != 0u || sample == NULL) {
                if (sample != NULL) IMFSample_Release(sample);
                imp->eof = true;
                continue;
            }
            if (imp->seek_raw_frame != LNV_MF_NO_SEEK) {
                /* The source jumps to a packet before the target; only the sample time tells to which one. */
                uint64_t landed_u;
                if (imp->stts_runs != NULL) {
                    int64_t dt = (int64_t)win_mf_hns_to_ticks_(ts, imp->stts_timescale) - imp->stts_shift_ticks;
                    landed_u = win_mf_stts_ticks_to_frame_(imp, dt > 0 ? (uint64_t)dt : 0u);
                } else {
                    int64_t landed = (int64_t)win_mf_time_to_frames_(dec, ts) - imp->time_shift;
                    landed_u = landed > 0 ? (uint64_t)landed : 0u;
                }
                imp->skip_delay_rem = imp->seek_raw_frame > landed_u ? imp->seek_raw_frame - landed_u : 0u;
                imp->seek_raw_frame = LNV_MF_NO_SEEK;
            }
            hr = IMFSample_ConvertToContiguousBuffer(sample, &mbuf);
            if (SUCCEEDED(hr) && mbuf != NULL) {
                BYTE *raw = NULL;
                DWORD cur_len = 0u;
                if (SUCCEEDED(IMFMediaBuffer_Lock(mbuf, &raw, NULL, &cur_len)) && cur_len > 0u) {
                    if (imp->buf_len == 0u) imp->buf_head = 0u;
                    else if (imp->buf_head > 0u) {
                        memmove(imp->buf, imp->buf + imp->buf_head, imp->buf_len);
                        imp->buf_head = 0u;
                    }
                    if (imp->buf_len + (size_t)cur_len > imp->buf_cap) {
                        size_t ncap = imp->buf_cap == 0u ? 16384u : imp->buf_cap * 2u;
                        uint8_t *nb;
                        while (ncap < imp->buf_len + (size_t)cur_len) ncap *= 2u;
                        nb = (uint8_t *)lnv_realloc(dec->alloc, imp->buf, imp->buf_cap, ncap, 16u);
                        if (nb == NULL) {
                            IMFMediaBuffer_Unlock(mbuf);
                            IMFMediaBuffer_Release(mbuf);
                            IMFSample_Release(sample);
                            res = LNV_ERR_OUT_OF_MEMORY;
                            goto done;
                        }
                        imp->buf = nb;
                        imp->buf_cap = ncap;
                    }
                    memcpy(imp->buf + imp->buf_len, raw, (size_t)cur_len);
                    imp->buf_len += (size_t)cur_len;
                    IMFMediaBuffer_Unlock(mbuf);
                }
                IMFMediaBuffer_Release(mbuf);
            }
            IMFSample_Release(sample);
        }
    }

    *out_read = written;
done:
    win_com_leave_(&com);
    return res;
}

static LnvResult win_mf_seek_(LnvMediaAudioDecoder *dec, uint64_t target_frame,
                              LnvMediaSeekMode mode, uint64_t *out_actual)
{
    WinMfDecImpl_ *imp = (WinMfDecImpl_ *)dec->impl;
    WinComScope_ com;
    HRESULT hr;
    LnvResult r;
    PROPVARIANT var;
    uint64_t sr = dec->output_spec.sample_rate > 0u ? (uint64_t)dec->output_spec.sample_rate : 48000u;
    uint64_t preroll = dec->source->track.codec == LNV_MEDIA_CODEC_AAC ? LNV_MF_AAC_PREROLL_FRAMES : 0u;
    uint64_t total = lnv_media_out_frames_(dec, lnv_media_sound_frames_(dec->source));
    uint64_t hns = 0u;
    uint64_t raw_target;
    uint64_t start;
    bool jumps = false;
    (void)mode;

    if (dec->source->is_adts_aac) {
        return win_mf_adts_seek_(dec, imp, target_frame, out_actual);
    }

    if (total > 0u && target_frame >= total) {
        /* Media Foundation fails for a position at or behind the end. */
        imp->buf_len = 0u;
        imp->tail_rem = 0u;
        imp->emitted_frames = total;
        imp->eof = true;
        if (out_actual != NULL) *out_actual = total;
        return LNV_OK;
    }
    raw_target = target_frame < (uint64_t)INT64_MAX - imp->delay ? target_frame + imp->delay : (uint64_t)INT64_MAX;
    start = raw_target > preroll ? raw_target - preroll : 0u;

    if (!win_com_enter_(&com)) {
        return LNV_ERR_IO;
    }
    win_mf_find_shift_(dec, imp);
    /* A reader that has been read from may wait for ever after a jump: its next sample request can get lost
     * (KI-315). One that is new does not, and it takes only a few milliseconds. */
    win_mf_close_reader_(imp);
    r = win_mf_open_reader_(dec, imp);
    if (r == LNV_ERR_INVALID_DATA) r = LNV_ERR_IO; /* it could be opened before: now it cannot be read */
    if (r == LNV_OK) {
        if (imp->stts_runs != NULL) {
            jumps = start >= LNV_MF_FROM_START_FRAMES;
            if (jumps) {
                uint64_t want_ticks = win_mf_stts_frame_to_ticks_(imp, start);
                if (imp->stts_shift_ticks < 0) {
                    uint64_t sub = (uint64_t)(-imp->stts_shift_ticks);
                    want_ticks = want_ticks > sub ? want_ticks - sub : 0u;
                } else {
                    uint64_t add = (uint64_t)imp->stts_shift_ticks;
                    want_ticks = (add <= UINT64_MAX - want_ticks) ? (want_ticks + add) : UINT64_MAX;
                }
                hns = win_mf_ticks_to_hns_(want_ticks, imp->stts_timescale);
            }
        } else {
            if (imp->time_shift < 0) start = start > (uint64_t)-imp->time_shift ? start - (uint64_t)-imp->time_shift : 0u;
            else start += (uint64_t)imp->time_shift;
            jumps = start >= LNV_MF_FROM_START_FRAMES;
        }
    }
    if (jumps) {
        /* Windows Server 2022 measures the length without what the edit list leaves out, but not the times of the
         * samples, and refuses a position behind that length. The nearest one is good enough: what lies between is
         * read and dropped. */
        PropVariantInit(&var);
        hr = IMFSourceReader_GetPresentationAttribute(imp->reader, (DWORD)MF_SOURCE_READER_MEDIASOURCE, &MF_PD_DURATION, &var);
        if (SUCCEEDED(hr) && var.vt == VT_UI8) {
            if (imp->stts_runs != NULL) {
                uint64_t margin_hns = 0u, max_hns;
                (void)lnv_media_mul_div_u64_(LNV_MF_AAC_PREROLL_FRAMES, 10000000ULL, sr, &margin_hns);
                max_hns = var.uhVal.QuadPart > margin_hns ? (uint64_t)var.uhVal.QuadPart - margin_hns : 0u;
                if (hns > max_hns) hns = max_hns;
                jumps = hns > 0u;
            } else {
                uint64_t length = win_mf_time_to_frames_(dec, (LONGLONG)var.uhVal.QuadPart);
                length = length > LNV_MF_AAC_PREROLL_FRAMES ? length - LNV_MF_AAC_PREROLL_FRAMES : 0u;
                if (start > length) start = length;
                jumps = start >= LNV_MF_FROM_START_FRAMES;
            }
        }
        PropVariantClear(&var);
    }
    if (jumps) {
        if (imp->stts_runs == NULL) {
            if (!lnv_media_mul_div_u64_(start, 10000000ULL, sr, &hns) || hns > (uint64_t)INT64_MAX) hns = (uint64_t)INT64_MAX;
        }
        PropVariantInit(&var);
        var.vt = VT_I8;
        var.hVal.QuadPart = (LONGLONG)hns;
        hr = IMFSourceReader_SetCurrentPosition(imp->reader, &GUID_NULL, &var);
        PropVariantClear(&var);
        if (FAILED(hr)) {
            win_mf_close_reader_(imp);
            r = LNV_ERR_IO;
        }
    }
    win_com_leave_(&com);
    imp->eof = false;
    if (r != LNV_OK) return r;

    imp->buf_head = 0u;
    imp->buf_len = 0u;
    imp->skip_delay_rem = jumps ? 0u : raw_target;
    imp->seek_raw_frame = jumps ? raw_target : LNV_MF_NO_SEEK;
    imp->tail_rem = imp->latency;
    imp->emitted_frames = target_frame;
    if (out_actual != NULL) *out_actual = target_frame;
    return LNV_OK;
}

static void win_mf_destroy_(LnvMediaAudioDecoder *dec)
{
    WinMfDecImpl_ *imp = (WinMfDecImpl_ *)dec->impl;
    WinComScope_ com;
    if (imp == NULL) return;
    (void)win_com_enter_(&com);
    win_mf_close_reader_(imp);
    if (imp->adts_points != NULL) {
        lnv_free(dec->alloc, imp->adts_points, (size_t)imp->adts_cap * sizeof(WinMfAdtsPoint_),
                 LNV_ALIGNOF(WinMfAdtsPoint_));
    }
    if (imp->stts_runs != NULL) {
        lnv_free(dec->alloc, imp->stts_runs, (size_t)imp->stts_count * sizeof(WinMfSttsRun_),
                 LNV_ALIGNOF(WinMfSttsRun_));
    }
    if (imp->buf != NULL) lnv_free(dec->alloc, imp->buf, imp->buf_cap, 16u);
    win_mf_close_(&imp->rt);
    win_com_leave_(&com);
    lnv_free(dec->alloc, imp, sizeof(*imp), LNV_ALIGNOF(WinMfDecImpl_));
    dec->impl = NULL;
}

static const LnvMediaAudioDecoderVtbl_ g_win_mf_vtbl_ = {
    win_mf_read_frames_,
    win_mf_seek_,
    win_mf_destroy_
};

#endif /* LNV_MEDIA_HAS_PLATFORM && _WIN32 */

#if defined(LNV_MEDIA_HAS_PLATFORM) && defined(__APPLE__)
#  include <AudioToolbox/AudioToolbox.h>

typedef struct MacAtDecImpl_ {
    AudioFileID    af;
    ExtAudioFileRef ext;
    uint32_t       bytes_per_frame;
    uint64_t       delay;             /* frames before the first one that is played */
    uint64_t       max_output_frames; /* 0 = unlimited */
    uint64_t       emitted_frames;
    bool           at_end;            /* nothing more until the next jump */
} MacAtDecImpl_;

static OSStatus mac_af_read_(void *inClientData, SInt64 inPosition, UInt32 requestCount,
                             void *buffer, UInt32 *actualCount)
{
    LnvMediaSource *src = (LnvMediaSource *)inClientData;
    int64_t got;
    if (inPosition < 0) return kAudioFilePositionError;
    got = lnv_mp4_stream_read_(&src->reader, (uint64_t)inPosition, buffer, (size_t)requestCount, src->mp4_info.trak_at);
    if (got < 0) return kAudioFileUnspecifiedError;
    *actualCount = (UInt32)got;
    return noErr;
}

static SInt64 mac_af_size_(void *inClientData)
{
    int64_t sz = lnv_mr_size_(&((LnvMediaSource *)inClientData)->reader);
    return sz >= 0 ? (SInt64)sz : 0;
}

static LnvResult mac_at_read_frames_(LnvMediaAudioDecoder *dec, void *out_pcm,
                                     uint32_t max_frames, uint32_t *out_read)
{
    MacAtDecImpl_ *imp = (MacAtDecImpl_ *)dec->impl;
    uint32_t want = max_frames;
    AudioBufferList abl;
    UInt32 num_frames;
    OSStatus st;

    *out_read = 0u;
    if (imp->at_end) return LNV_OK;
    if (imp->max_output_frames > 0u) {
        if (imp->emitted_frames >= imp->max_output_frames) return LNV_OK;
        if ((uint64_t)want > imp->max_output_frames - imp->emitted_frames) {
            want = (uint32_t)(imp->max_output_frames - imp->emitted_frames);
        }
    }
    abl.mNumberBuffers = 1u;
    abl.mBuffers[0].mNumberChannels = dec->output_spec.channels;
    abl.mBuffers[0].mDataByteSize = want * imp->bytes_per_frame;
    abl.mBuffers[0].mData = out_pcm;
    num_frames = want;
    st = ExtAudioFileRead(imp->ext, &num_frames, &abl);
    if (st != noErr) return LNV_ERR_IO;
    imp->emitted_frames += num_frames;
    *out_read = (uint32_t)num_frames;
    return LNV_OK;
}

/* Go to a frame of what is played. */
static LnvResult mac_at_go_(MacAtDecImpl_ *imp, uint64_t frame)
{
    const OSStatus st = ExtAudioFileSeek(imp->ext, (SInt64)(frame + imp->delay));
    /* Behind the end, if the file says that more is to be left out than there is. */
    imp->at_end = st == kExtAudioFileError_InvalidSeek;
    return st == noErr || imp->at_end ? LNV_OK : LNV_ERR_IO;
}

/* Of a file that does not say it (raw ADTS): the system reads all of it to know, so this is only for who wants to go behind the end. */
static uint64_t mac_at_length_(const LnvMediaAudioDecoder *dec, const MacAtDecImpl_ *imp)
{
    SInt64 frames = 0;
    UInt32 size = (UInt32)sizeof(frames);
    if (ExtAudioFileGetProperty(imp->ext, kExtAudioFileProperty_FileLengthFrames, &size, &frames) != noErr || frames <= 0) return 0u;
    return (uint64_t)frames > imp->delay ? lnv_media_out_frames_(dec, (uint64_t)frames - imp->delay) : 0u;
}

static LnvResult mac_at_seek_(LnvMediaAudioDecoder *dec, uint64_t target_frame,
                              LnvMediaSeekMode mode, uint64_t *out_actual)
{
    MacAtDecImpl_ *imp = (MacAtDecImpl_ *)dec->impl;
    uint64_t total = lnv_media_out_frames_(dec, lnv_media_sound_frames_(dec->source));
    (void)mode;
    if (total == 0u) {
        const int64_t bytes = lnv_mr_size_(&dec->source->reader);      /* no packet is that small */
        if (bytes > 0 && target_frame / 1024u > (uint64_t)bytes) total = mac_at_length_(dec, imp);
    }
    if (total > 0u && target_frame >= total) {
        /* The last packet can hold more than what the track says. */
        target_frame = total;
        imp->at_end = true;
    } else {
        LnvResult r;
        if (target_frame > (uint64_t)INT64_MAX - imp->delay) target_frame = (uint64_t)INT64_MAX - imp->delay;
        r = mac_at_go_(imp, target_frame);
        if (r != LNV_OK) return r;
        if (imp->at_end) {
            total = mac_at_length_(dec, imp);
            if (total > 0u && target_frame > total) target_frame = total;
        }
    }
    imp->emitted_frames = target_frame;
    if (out_actual != NULL) *out_actual = target_frame;
    return LNV_OK;
}

static void mac_at_free_(const LnvAllocator *alloc, MacAtDecImpl_ *imp)
{
    if (imp->ext != NULL) ExtAudioFileDispose(imp->ext);
    if (imp->af != NULL) AudioFileClose(imp->af);
    lnv_free(alloc, imp, sizeof(*imp), LNV_ALIGNOF(MacAtDecImpl_));
}

static void mac_at_destroy_(LnvMediaAudioDecoder *dec)
{
    if (dec->impl == NULL) return;
    mac_at_free_(dec->alloc, (MacAtDecImpl_ *)dec->impl);
    dec->impl = NULL;
}

static const LnvMediaAudioDecoderVtbl_ g_mac_at_vtbl_ = {
    mac_at_read_frames_,
    mac_at_seek_,
    mac_at_destroy_
};

static bool mac_has_decoder_(UInt32 fmt_id)
{
    UInt32 prop_sz = 0u;
    OSStatus st = AudioFormatGetPropertyInfo(kAudioFormatProperty_Decoders, sizeof(fmt_id), &fmt_id, &prop_sz);
    return (st == noErr && prop_sz > 0u);
}
#endif /* LNV_MEDIA_HAS_PLATFORM && __APPLE__ */

#if defined(LNV_MEDIA_HAS_PLATFORM) && defined(__ANDROID__)
#  include <android/api-level.h>
#  include <media/NdkMediaCodec.h>
#  include <media/NdkMediaExtractor.h>
#  include <media/NdkMediaFormat.h>
#endif

/* ==== Public Layer 3 Runtime Probing & Creation ============================================== */

void lnv_media_platform_probe_caps_(LnvContext *ctx, LnvMediaCodecCaps *out_aac, LnvMediaCodecCaps *out_alac)
{
    (void)ctx;
    out_aac->codec = LNV_MEDIA_CODEC_AAC;
    out_alac->codec = LNV_MEDIA_CODEC_ALAC;

#if !defined(LNV_MEDIA_HAS_PLATFORM)
    out_aac->layer = LNV_MEDIA_LAYER_NONE;
    out_aac->supported = false;
    snprintf(out_aac->detail, sizeof(out_aac->detail), "%s", "disabled (LNV_MEDIA_PLATFORM=OFF)");
    out_alac->layer = LNV_MEDIA_LAYER_NONE;
    out_alac->supported = false;
    snprintf(out_alac->detail, sizeof(out_alac->detail), "%s", "disabled (LNV_MEDIA_PLATFORM=OFF)");
#elif defined(_WIN32)
    {
        WinComScope_ com;
        WinMfRuntime_ rt;
        if (!win_com_enter_(&com) || !win_mf_open_(&rt)) {
            win_com_leave_(&com);
            out_aac->layer = LNV_MEDIA_LAYER_PLATFORM;
            out_aac->supported = false;
            snprintf(out_aac->detail, sizeof(out_aac->detail), "%s", "mf:unavailable (no mfplat.dll)");
            out_alac->layer = LNV_MEDIA_LAYER_PLATFORM;
            out_alac->supported = false;
            snprintf(out_alac->detail, sizeof(out_alac->detail), "%s", "mf:unavailable (no mfplat.dll)");
            return;
        }
        out_aac->layer = LNV_MEDIA_LAYER_PLATFORM;
        out_aac->supported = win_mf_has_decoder_(&rt, &K_LNV_MFAUDIO_AAC);
        out_aac->supports_integer_passthrough = false;
        out_aac->supports_custom_reader = out_aac->supported;
        out_aac->supports_fd_reader = out_aac->supported;
        snprintf(out_aac->detail, sizeof(out_aac->detail), "%s",
                 out_aac->supported ? "win-mf (delay-loaded IMFSourceReader)" : "win-mf:aac-mft-missing");

        out_alac->layer = LNV_MEDIA_LAYER_PLATFORM;
        out_alac->supported = win_mf_has_decoder_(&rt, &K_LNV_MFAUDIO_ALAC);
        out_alac->supports_integer_passthrough = out_alac->supported;
        out_alac->supports_custom_reader = out_alac->supported;
        out_alac->supports_fd_reader = out_alac->supported;
        snprintf(out_alac->detail, sizeof(out_alac->detail), "%s",
                 out_alac->supported ? "win-mf (delay-loaded ALAC)" : "win-mf:alac-mft-missing");
        win_mf_close_(&rt);
        win_com_leave_(&com);
    }
#elif defined(__APPLE__)
    out_aac->layer = LNV_MEDIA_LAYER_PLATFORM;
    out_aac->supported = mac_has_decoder_(kAudioFormatMPEG4AAC);
    out_aac->supports_integer_passthrough = false;
    out_aac->supports_custom_reader = out_aac->supported;
    out_aac->supports_fd_reader = out_aac->supported;
    snprintf(out_aac->detail, sizeof(out_aac->detail), "%s",
             out_aac->supported ? "macos-audiotoolbox (ExtAudioFile)" : "macos-audiotoolbox:unavailable");

    out_alac->layer = LNV_MEDIA_LAYER_PLATFORM;
    out_alac->supported = mac_has_decoder_(kAudioFormatAppleLossless);
    out_alac->supports_integer_passthrough = out_alac->supported;
    out_alac->supports_custom_reader = out_alac->supported;
    out_alac->supports_fd_reader = out_alac->supported;
    snprintf(out_alac->detail, sizeof(out_alac->detail), "%s",
             out_alac->supported ? "macos-audiotoolbox (ALAC integer)" : "macos-audiotoolbox:unavailable");
#elif defined(__ANDROID__)
    {
        int api = android_get_device_api_level();
        /* Android platform audio decoder is not yet implemented (KI-141); report honestly. */
        out_aac->layer = LNV_MEDIA_LAYER_PLATFORM;
        out_aac->supported = false;
        out_aac->supports_integer_passthrough = false;
        out_aac->supports_custom_reader = false;
        out_aac->supports_fd_reader = false;
        snprintf(out_aac->detail, sizeof(out_aac->detail), "android-api%d:aac-not-implemented", api);

        out_alac->layer = LNV_MEDIA_LAYER_PLATFORM;
        out_alac->supported = false;
        out_alac->supports_integer_passthrough = false;
        out_alac->supports_custom_reader = false;
        out_alac->supports_fd_reader = false;
        snprintf(out_alac->detail, sizeof(out_alac->detail), "android-api%d:alac-unavailable", api);
    }
#else
    /* Linux desktop without Layer 4 FFmpeg (ADR-0015 §1). */
    out_aac->layer = LNV_MEDIA_LAYER_NONE;
    out_aac->supported = false;
    snprintf(out_aac->detail, sizeof(out_aac->detail), "%s", "linux:no-platform-decoder");
    out_alac->layer = LNV_MEDIA_LAYER_NONE;
    out_alac->supported = false;
    snprintf(out_alac->detail, sizeof(out_alac->detail), "%s", "linux:no-platform-decoder");
#endif
}

LnvResult lnv_media_platform_probe_(LnvMediaSource *src)
{
    LnvMediaCodecCaps aac_caps, alac_caps;
    LnvMediaCodec codec = src->is_adts_aac ? LNV_MEDIA_CODEC_AAC : src->mp4_info.audio_codec;
    bool supported;

    memset(&aac_caps, 0, sizeof(aac_caps));
    memset(&alac_caps, 0, sizeof(alac_caps));
    lnv_media_platform_probe_caps_(src->ctx, &aac_caps, &alac_caps);
    supported = (codec == LNV_MEDIA_CODEC_ALAC) ? alac_caps.supported : aac_caps.supported;

    if (!supported) {
        (void)lnv_context_fail(src->ctx, LNV_ERR_UNSUPPORTED,
                              "media: platform decoder unavailable for %s (%s)",
                              codec == LNV_MEDIA_CODEC_ALAC ? "ALAC" : "AAC",
                              codec == LNV_MEDIA_CODEC_ALAC ? alac_caps.detail : aac_caps.detail);
        return LNV_ERR_UNSUPPORTED;
    }

    memset(&src->track, 0, sizeof(src->track));
    src->track.track_index = 0u;
    src->track.kind = LNV_MEDIA_TRACK_AUDIO;
    src->track.codec = codec;
    src->track.backend_layer = LNV_MEDIA_LAYER_PLATFORM;
    src->track.is_seekable = src->reader.is_seekable;
    if (src->mp4_info.valid) {
        src->track.native_spec.sample_rate = src->mp4_info.sample_rate;
        src->track.native_spec.channels = src->mp4_info.channels;
        if (codec == LNV_MEDIA_CODEC_ALAC) {
            src->track.native_spec.format = src->mp4_info.bits_per_sample <= 16u ? LNV_AUDIO_FMT_S16 : LNV_AUDIO_FMT_S32;
            src->track.native_spec.valid_bits = src->mp4_info.bits_per_sample;
            src->track.is_bitperfect_capable = alac_caps.supports_integer_passthrough;
        } else {
            src->track.native_spec.format = LNV_AUDIO_FMT_F32;
            src->track.native_spec.valid_bits = 32u;
            src->track.is_bitperfect_capable = false;
        }
        src->track.total_frames = src->mp4_info.total_frames;
        src->track.duration_ns = lnv_media_frames_to_ns_(src->track.total_frames, src->track.native_spec.sample_rate);
        snprintf(src->track.container_name, sizeof(src->track.container_name), "%s", "mp4");
    } else {
        /* Parse the 7-byte ADTS AAC frame header (ISO/IEC 14496-3) for real sample rate & channels (KI-142). */
        static const uint32_t k_adts_sr[13] = {
            96000u, 88200u, 64000u, 48000u, 44100u, 32000u, 24000u,
            22050u, 16000u, 12000u, 11025u, 8000u, 7350u
        };
        static const uint32_t k_adts_ch[8] = { 0u, 1u, 2u, 3u, 4u, 5u, 6u, 8u };
        uint32_t sr = 44100u;
        uint32_t ch = 2u;
        int64_t saved = lnv_mr_tell_(&src->reader);
        uint8_t ah[7];
        if (lnv_mr_seek_(&src->reader, (int64_t)src->audio_start_offset, LNV_MEDIA_SEEK_SET) >= 0 &&
            lnv_mr_read_exact_(&src->reader, ah, 7u) &&
            ah[0] == 0xFFu && (ah[1] & 0xF6u) == 0xF0u) {
            uint32_t sr_idx = (uint32_t)((ah[2] >> 2) & 0x0Fu);
            uint32_t ch_cfg = (uint32_t)(((ah[2] & 0x01u) << 2) | ((ah[3] >> 6) & 0x03u));
            if (sr_idx < 13u) sr = k_adts_sr[sr_idx];
            if (ch_cfg < 8u && k_adts_ch[ch_cfg] > 0u) ch = k_adts_ch[ch_cfg];
        }
        if (saved >= 0) (void)lnv_mr_seek_(&src->reader, saved, LNV_MEDIA_SEEK_SET);

        src->track.native_spec.format = LNV_AUDIO_FMT_F32;
        src->track.native_spec.sample_rate = sr;
        src->track.native_spec.channels = ch;
        src->track.native_spec.valid_bits = 32u;
        snprintf(src->track.container_name, sizeof(src->track.container_name), "%s", "adts");
    }
    src->track_count = 1u;
    return LNV_OK;
}

LnvResult lnv_media_platform_create_(LnvMediaAudioDecoder *dec)
{
#if defined(LNV_MEDIA_HAS_PLATFORM) && defined(_WIN32)
    WinComScope_ com;
    WinMfDecImpl_ *imp = NULL;
    LnvResult res = LNV_OK;

    if (!win_com_enter_(&com)) {
        return LNV_ERR_UNSUPPORTED;
    }
    imp = (WinMfDecImpl_ *)lnv_alloc(dec->alloc, sizeof(*imp), LNV_ALIGNOF(WinMfDecImpl_));
    if (imp == NULL) {
        res = LNV_ERR_OUT_OF_MEMORY;
        goto win_fail;
    }
    memset(imp, 0, sizeof(*imp));
    if (!win_mf_open_(&imp->rt)) {
        res = LNV_ERR_UNSUPPORTED;
        goto win_fail;
    }
    if (dec->source->mp4_info.valid && dec->source->mp4_info.audio_codec == LNV_MEDIA_CODEC_ALAC) {
        imp->alac_patch = win_mf_find_alac_btrt_(&dec->source->reader, dec->source->mp4_info.trak_at);
    }

    res = win_mf_open_reader_(dec, imp);
    if (res != LNV_OK) goto win_fail;

    /* Read back the negotiated MF output media type so output_spec & bytes_per_frame match real PCM (KI-142). */
    {
        IMFMediaType *cur_mt = NULL;
        if (SUCCEEDED(IMFSourceReader_GetCurrentMediaType(imp->reader, (DWORD)MF_SOURCE_READER_FIRST_AUDIO_STREAM,
                                                          &cur_mt)) && cur_mt != NULL) {
            UINT32 mf_sr = 0u, mf_ch = 0u;
            bool has_sr = SUCCEEDED(IMFMediaType_GetUINT32(cur_mt, &K_LNV_MF_MT_AUDIO_RATE, &mf_sr)) && mf_sr > 0u;
            bool has_ch = SUCCEEDED(IMFMediaType_GetUINT32(cur_mt, &K_LNV_MF_MT_AUDIO_CHANNELS, &mf_ch)) && mf_ch > 0u;
            IMFMediaType_Release(cur_mt);
            if (has_sr || has_ch) {
                uint32_t sr = has_sr ? (uint32_t)mf_sr : dec->output_spec.sample_rate;
                uint32_t ch = has_ch ? (uint32_t)mf_ch : dec->output_spec.channels;
                res = lnv_media_validate_audio_params_(dec->ctx, ch, sr, 0u);
                if (res != LNV_OK) goto win_fail;
                dec->output_spec.sample_rate = sr;
                dec->output_spec.channels = ch;
            }
        }
    }

    imp->bytes_per_frame = lnv_media_bytes_per_sample_(dec->output_spec.format) * dec->output_spec.channels;
    imp->seek_raw_frame = LNV_MF_NO_SEEK;
    if (dec->source->track.codec == LNV_MEDIA_CODEC_AAC) {
        uint32_t core = dec->source->mp4_info.sbr_core_rate;
        if (core == 0u && dec->output_spec.sample_rate == 2u * dec->native_spec.sample_rate) core = dec->native_spec.sample_rate;
        if (core != 0u) imp->latency = (uint64_t)LNV_MF_SBR_LATENCY_CORE_FRAMES * dec->output_spec.sample_rate / core;
    }
    imp->tail_rem = imp->latency;
    imp->delay = imp->latency;
    if (dec->source->mp4_info.has_gapless) {
        imp->delay += lnv_media_out_frames_(dec, dec->source->mp4_info.encoder_delay);
        imp->max_output_frames = lnv_media_out_frames_(dec, dec->source->mp4_info.original_samples);
    }
    imp->skip_delay_rem = imp->delay;
    dec->vtbl = &g_win_mf_vtbl_;
    dec->impl = imp;
    win_com_leave_(&com);
    if (imp->skip_delay_rem > LNV_MF_LONG_CUT_FRAMES) (void)win_mf_seek_(dec, 0u, LNV_MEDIA_SEEK_EXACT, NULL);
    return LNV_OK;

win_fail:
    if (imp != NULL) {
        win_mf_close_reader_(imp);
        win_mf_close_(&imp->rt);
        lnv_free(dec->alloc, imp, sizeof(*imp), LNV_ALIGNOF(WinMfDecImpl_));
    }
    win_com_leave_(&com);
    return res;

#elif defined(LNV_MEDIA_HAS_PLATFORM) && defined(__APPLE__)
    MacAtDecImpl_ *imp = (MacAtDecImpl_ *)lnv_alloc(dec->alloc, sizeof(*imp), LNV_ALIGNOF(MacAtDecImpl_));
    AudioStreamBasicDescription asbd;
    UInt32 asbd_size = sizeof(asbd);
    OSStatus st;
    if (imp == NULL) return LNV_ERR_OUT_OF_MEMORY;
    memset(imp, 0, sizeof(*imp));

    /* ADR-0015 §1: AudioFileOpenWithCallbacks -> ExtAudioFileWrapAudioFileID. */
    st = AudioFileOpenWithCallbacks(dec->source, mac_af_read_, NULL, mac_af_size_, NULL,
                                    dec->source->is_adts_aac ? kAudioFileAAC_ADTSType : kAudioFileM4AType,
                                    &imp->af);
    if (st == noErr) st = ExtAudioFileWrapAudioFileID(imp->af, false, &imp->ext);
    if (st != noErr) {
        mac_at_free_(dec->alloc, imp);
        return LNV_ERR_INVALID_DATA;
    }
    if (!dec->source->is_adts_aac) {
        /* All the frames of the track, please, and we leave out what the file says (KI-372). Without this, AudioToolbox
         * goes by the edit list, or without one leaves out 2112 frames, which is what many encoders add. */
        AudioFilePacketTableInfo all;
        memset(&all, 0, sizeof(all)); /* no valid frames: leave their number as it is */
        st = ExtAudioFileSetProperty(imp->ext, kExtAudioFileProperty_PacketTable, sizeof(all), &all);
        if (st != noErr) {
            mac_at_free_(dec->alloc, imp);
            return LNV_ERR_UNSUPPORTED;
        }
    }
    /* HE-AAC need not say in the header of the track that it has twice that rate. ExtAudioFileSeek counts in frames of
     * the rate found here, so take it as it is. */
    memset(&asbd, 0, sizeof(asbd));
    st = ExtAudioFileGetProperty(imp->ext, kExtAudioFileProperty_FileDataFormat, &asbd_size, &asbd);
    if (st == noErr && asbd.mSampleRate >= 1.0 && asbd.mSampleRate <= 1.0e6 &&
        lnv_media_validate_audio_params_(dec->ctx, dec->output_spec.channels, (uint32_t)asbd.mSampleRate, 0u) == LNV_OK) {
        dec->output_spec.sample_rate = (uint32_t)asbd.mSampleRate;
    }
    memset(&asbd, 0, sizeof(asbd));
    asbd.mSampleRate = (Float64)dec->output_spec.sample_rate;
    asbd.mFormatID = kAudioFormatLinearPCM;
    asbd.mChannelsPerFrame = dec->output_spec.channels;
    asbd.mBitsPerChannel = lnv_media_bits_per_sample_(dec->output_spec.format);
    asbd.mBytesPerFrame = lnv_media_bytes_per_sample_(dec->output_spec.format) * dec->output_spec.channels;
    asbd.mFramesPerPacket = 1u;
    asbd.mBytesPerPacket = asbd.mBytesPerFrame;
    asbd.mFormatFlags = (dec->output_spec.format == LNV_AUDIO_FMT_F32)
        ? (kAudioFormatFlagIsFloat | kAudioFormatFlagIsPacked)
        : (kAudioFormatFlagIsSignedInteger | kAudioFormatFlagIsPacked);
    st = ExtAudioFileSetProperty(imp->ext, kExtAudioFileProperty_ClientDataFormat, sizeof(asbd), &asbd);
    if (st != noErr) {
        mac_at_free_(dec->alloc, imp);
        return LNV_ERR_UNSUPPORTED;
    }
    imp->bytes_per_frame = asbd.mBytesPerFrame;
    if (dec->source->mp4_info.has_gapless) {
        imp->delay = lnv_media_out_frames_(dec, dec->source->mp4_info.encoder_delay);
        imp->max_output_frames = lnv_media_out_frames_(dec, dec->source->mp4_info.original_samples);
    }
    if (imp->delay > 0u && mac_at_go_(imp, 0u) != LNV_OK) {
        mac_at_free_(dec->alloc, imp);
        return LNV_ERR_IO;
    }
    dec->vtbl = &g_mac_at_vtbl_;
    dec->impl = imp;
    return LNV_OK;

#else
    (void)dec;
    return LNV_ERR_UNSUPPORTED;
#endif
}
