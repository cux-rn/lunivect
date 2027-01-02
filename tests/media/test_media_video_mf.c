/*
 * Lunivect Media - tests: the video decoder of Windows when the system does not answer (KI-364).
 * SPDX-License-Identifier: MIT
 *
 * After a jump the IMFSourceReader of Windows loses a request once in some thousands of times, and never answers it. Here
 * a reader stands between the decoder and the real one that does so when it is told to, holds answers back, or fails.
 */
#include "lnv_test.h"
#include "lunivect/media.h"
#include "lunivect/gpu.h"
#include "media_internal.h"
#include "media_mf_internal.h"
#include <d3d10.h>
#include "lunivect/render2d.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* From test_media_video.c: 30 pictures of 128 x `height`, a key frame every 10, not stored in the order they are shown in. */
uint8_t *lnv_test_win_h264_(uint32_t height, size_t *out_size);

#define FK_PICTURES 30u
#define FK_MS(ms)   ((int64_t)(ms) * 1000000LL)

static const GUID K_FK_IID_UNKNOWN  = { 0x00000000, 0x0000, 0x0000, { 0xc0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46 } };
static const GUID K_FK_IID_CALLBACK = { 0xdeec8d99, 0xfa1d, 0x4d82, { 0x84, 0xc2, 0x2c, 0x89, 0x69, 0x94, 0x48, 0x67 } };
static const GUID K_FK_ASYNC        = { 0x1e3dbeac, 0xbb43, 0x4c35, { 0xb5, 0x07, 0xcd, 0x64, 0x44, 0x64, 0xc9, 0x65 } };

/* ==== The system in between ================================================================== */

/* What several threads touch is atomic. The rest belongs to the thread that decodes. */
typedef struct Fake_ {
    WinMfVidRt_              real;
    int64_t                  answer_ns;   /* how long the decoder waits */
    int64_t                  hurry_ns;    /* and how long for what a jump has made useless */
    HRESULT                  reason;      /* what the device says about itself */
    uint32_t                 in_place;    /* so many pictures may stay in the memory of the decoder. 0: as always */
    WinMfVidRt_             *rt;          /* of the last decoder */
    int64_t                  lost_ns;     /* the limit for a request that is lost; answer_ns is for the others. 0: the same */
    LnvMediaVideoFrame      *victim;      /* is released while a texture is created to move it to */
    ID3D11Texture2D         *made[64];    /* those for copies, if `track` */
    uint32_t                 made_count;
    bool                     track;
    bool                     wide;        /* the first of them is wider than it should be */
    uint32_t                 release_ms;  /* so long takes the system to release a reader */
    int64_t                  spare_ns;    /* so long stay textures for copies that are not needed any more. 0: as always */
    int64_t                  room_ns;     /* so long may the reader take before the pictures leave its places. 0: as always */
    uint32_t                 places;      /* what the decoder says about the number of its places. 0: the truth */
    uint32_t                 steals;      /* somebody else holds so many of them until the reader is gone */
    uint32_t                 steals_after; /* not the first ones */
    struct Leaving_         *leaving;     /* this stands in for the first picture that comes */
    bool                     no_textures; /* there is no memory for a copy of a picture */
    LnvAtomicU32             textures;    /* made for copies */
    LnvAtomicU32             before;      /* so many requests are still answered */
    LnvAtomicU32             lose;        /* then so many readers go silent, each for good */
    LnvAtomicU32             lost;        /* requests that will never be answered */
    LnvAtomicU32             opened, closed;
    LnvAtomicU32             opening;     /* calls that open a reader, also those that are not back yet */
    LnvAtomicU32             open_ms;     /* that takes so long */
    LnvAtomicU32             pass_on_ms;  /* the next piece of the file that was read takes so long to get to the system */
    LnvAtomicU32             counting;    /* calls count only when this is 1; it becomes 1 with the first loss if armed */
    LnvAtomicU32             armed;
    LnvAtomicU32             calls;
    uint32_t                 fail_at;     /* this call fails, counted from 1; 0: none */
    bool                     fail_on;     /* and all that follow */
    bool                     no_memory;   /* the decoder itself has been told so by such a call */
    bool                     hold;        /* requests are kept until fk_let_go_ */
    uint32_t                 device_gone; /* the readers up to this number say so, and later ones that they take no such pictures. 0: not */
    uint32_t                 dead;        /* the readers up to this number fail at everything, as after an error of the file. 0: none */
    IMFSourceReader         *held;
    uint32_t                 refusals;    /* so many jumps are refused as if a request was still open */
    uint32_t                 refused;
    uint32_t                 bad_jumps, bad_reads; /* so many of them fail */
    uint32_t                 good_reads;  /* but not these, which come first */
    uint64_t                 length_100ns; /* what the reader says about the film; 0: the truth */
    LnvTrackingAllocator    *tracker;     /* its allocations fail from the first loss on, after so many more */
    int64_t                  allocations;
    IMFSourceReaderCallback *callback;    /* what the last reader was to answer to; one reference */
    IMFByteStream           *stream;      /* the file as that reader has it, and the first piece that was read; as above */
    IMFAsyncResult          *piece;
    bool                     keep;
    uint32_t                 early_eof_at;      /* inject MF_SOURCE_READERF_ENDOFSTREAM after N samples (KI-2180) */
    uint32_t                 early_eof_readers; /* how many opened readers inject early EOF */
    LONGLONG                 early_eof_pts_100ns; /* if > 0, inject EOF once sample time >= this (persists across readers) */
} Fake_;

static Fake_ g_fk_;

static uint32_t fk_get_(const LnvAtomicU32 *a) { return lnv_atomic_load_u32(a, LNV_ORDER_ACQUIRE); }
static void fk_set_(LnvAtomicU32 *a, uint32_t v) { lnv_atomic_store_u32(a, v, LNV_ORDER_RELEASE); }

static bool fk_fails_(void)
{
    uint32_t n;
    if (fk_get_(&g_fk_.counting) == 0u) return false;
    n = lnv_atomic_fetch_add_u32(&g_fk_.calls, 1u, LNV_ORDER_ACQ_REL) + 1u;
    return g_fk_.fail_at != 0u && (n == g_fk_.fail_at || (g_fk_.fail_on && n > g_fk_.fail_at));
}

typedef struct FakeReader_ {
    IMFSourceReaderVtbl *lpVtbl;
    LONG                 refcount;
    IMFSourceReader     *real;
    bool                 silent;
    uint32_t             number; /* 1: the first one */
} FakeReader_;

static HRESULT STDMETHODCALLTYPE fkr_qi_(IMFSourceReader *This, REFIID riid, void **ppv)
{
    if (ppv == NULL) return E_POINTER;
    *ppv = NULL;
    if (!IsEqualGUID(riid, &K_FK_IID_UNKNOWN)) return E_NOINTERFACE;
    *ppv = This;
    InterlockedIncrement(&((FakeReader_ *)This)->refcount);
    return S_OK;
}
static ULONG STDMETHODCALLTYPE fkr_addref_(IMFSourceReader *This) { return (ULONG)InterlockedIncrement(&((FakeReader_ *)This)->refcount); }
static ULONG STDMETHODCALLTYPE fkr_release_(IMFSourceReader *This)
{
    FakeReader_ *f = (FakeReader_ *)This;
    const ULONG rc = (ULONG)InterlockedDecrement(&f->refcount);
    if (rc == 0u) {
        if (g_fk_.release_ms != 0u) lnv_sleep_ns(FK_MS(g_fk_.release_ms));
        IMFSourceReader_Release(f->real);
        free(f);
        (void)lnv_atomic_fetch_add_u32(&g_fk_.closed, 1u, LNV_ORDER_ACQ_REL);
    }
    return rc;
}
static HRESULT STDMETHODCALLTYPE fkr_get_sel_(IMFSourceReader *This, DWORD i, BOOL *sel) { return IMFSourceReader_GetStreamSelection(((FakeReader_ *)This)->real, i, sel); }
static HRESULT STDMETHODCALLTYPE fkr_set_sel_(IMFSourceReader *This, DWORD i, BOOL sel)
{
    return fk_fails_() ? E_FAIL : IMFSourceReader_SetStreamSelection(((FakeReader_ *)This)->real, i, sel);
}
static HRESULT STDMETHODCALLTYPE fkr_native_(IMFSourceReader *This, DWORD i, DWORD n, IMFMediaType **mt) { return IMFSourceReader_GetNativeMediaType(((FakeReader_ *)This)->real, i, n, mt); }
static HRESULT STDMETHODCALLTYPE fkr_get_mt_(IMFSourceReader *This, DWORD i, IMFMediaType **mt)
{
    return fk_fails_() ? E_FAIL : IMFSourceReader_GetCurrentMediaType(((FakeReader_ *)This)->real, i, mt);
}
static HRESULT STDMETHODCALLTYPE fkr_set_mt_(IMFSourceReader *This, DWORD i, DWORD *res, IMFMediaType *mt)
{
    return fk_fails_() ? E_FAIL : IMFSourceReader_SetCurrentMediaType(((FakeReader_ *)This)->real, i, res, mt);
}
static HRESULT STDMETHODCALLTYPE fkr_set_pos_(IMFSourceReader *This, REFGUID format, REFPROPVARIANT pos)
{
    if (fk_fails_() || ((FakeReader_ *)This)->number <= g_fk_.dead) return E_FAIL;
    if (g_fk_.bad_jumps > 0u) {
        g_fk_.bad_jumps--;
        return E_FAIL;
    }
    if (g_fk_.refusals > 0u) {
        g_fk_.refusals--;
        g_fk_.refused++;
        return MF_E_INVALIDREQUEST;
    }
    return IMFSourceReader_SetCurrentPosition(((FakeReader_ *)This)->real, format, pos);
}
static HRESULT STDMETHODCALLTYPE fkr_read_(IMFSourceReader *This, DWORD i, DWORD ctl, DWORD *act, DWORD *fl, LONGLONG *ts, IMFSample **smp)
{
    FakeReader_ *f = (FakeReader_ *)This;
    if (!f->silent && fk_get_(&g_fk_.lose) > 0u) {
        if (fk_get_(&g_fk_.before) > 0u) {
            (void)lnv_atomic_fetch_sub_u32(&g_fk_.before, 1u, LNV_ORDER_ACQ_REL);
        } else {
            (void)lnv_atomic_fetch_sub_u32(&g_fk_.lose, 1u, LNV_ORDER_ACQ_REL);
            f->silent = true;
            if (fk_get_(&g_fk_.armed) != 0u) {
                fk_set_(&g_fk_.counting, 1u);
                if (g_fk_.tracker != NULL) lnv_tracking_allocator_fail_after(g_fk_.tracker, g_fk_.allocations);
            }
        }
    }
    if (f->silent) {
        (void)lnv_atomic_fetch_add_u32(&g_fk_.lost, 1u, LNV_ORDER_ACQ_REL);
        if (g_fk_.lost_ns != 0) g_fk_.rt->answer_ns = g_fk_.lost_ns;
        if (smp == NULL) return S_OK;
        lnv_sleep_ns(FK_MS(5000)); /* the caller waits in here, and the system would not come back at all */
        return E_ABORT;
    }
    if (fk_fails_()) return E_FAIL;
    if (f->number <= g_fk_.dead) return E_FAIL;
    if (g_fk_.device_gone != 0u) return f->number <= g_fk_.device_gone ? DXGI_ERROR_DEVICE_REMOVED : MF_E_INVALIDMEDIATYPE; /* as Windows 11 */
    if (g_fk_.good_reads > 0u) {
        g_fk_.good_reads--;
    } else if (g_fk_.bad_reads > 0u) {
        g_fk_.bad_reads--;
        return E_FAIL;
    }
    if (g_fk_.hold) {
        g_fk_.held = f->real;
        return S_OK;
    }
    return IMFSourceReader_ReadSample(f->real, i, ctl, act, fl, ts, smp);
}
static HRESULT STDMETHODCALLTYPE fkr_flush_(IMFSourceReader *This, DWORD i) { return IMFSourceReader_Flush(((FakeReader_ *)This)->real, i); }
static HRESULT STDMETHODCALLTYPE fkr_service_(IMFSourceReader *This, DWORD i, REFGUID svc, REFIID riid, LPVOID *ppv) { return IMFSourceReader_GetServiceForStream(((FakeReader_ *)This)->real, i, svc, riid, ppv); }
static HRESULT STDMETHODCALLTYPE fkr_attr_(IMFSourceReader *This, DWORD i, REFGUID attr, PROPVARIANT *v)
{
    HRESULT hr;
    if (fk_fails_()) return E_FAIL;
    hr = IMFSourceReader_GetPresentationAttribute(((FakeReader_ *)This)->real, i, attr, v);
    if (SUCCEEDED(hr) && v->vt == VT_UI8 && g_fk_.length_100ns != 0u) v->uhVal.QuadPart = g_fk_.length_100ns;
    return hr;
}

static IMFSourceReaderVtbl K_FK_READER_VTBL_ = {
    fkr_qi_, fkr_addref_, fkr_release_,
    fkr_get_sel_, fkr_set_sel_, fkr_native_, fkr_get_mt_, fkr_set_mt_, fkr_set_pos_,
    fkr_read_, fkr_flush_, fkr_service_, fkr_attr_
};

/* The request that was held back goes to the system now. */
static void fk_let_go_(void)
{
    IMFSourceReader *r = g_fk_.held;
    g_fk_.held = NULL;
    g_fk_.hold = false;
    if (r != NULL) {
        LNV_CHECK(SUCCEEDED(IMFSourceReader_ReadSample(r, (DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0u, NULL, NULL, NULL, NULL)));
    }
}

/* A sample that takes long to release. The decoder calls nothing else of it. */
typedef struct Leaving_ {
    IMFSampleVtbl *lpVtbl;
    IMFSampleVtbl  vtbl;
    LONG           refcount; /* the first one is that of the test */
    IMFSample     *real;
    uint32_t       takes_ms;
    LnvAtomicU32   in, out;
} Leaving_;

#if defined(LNV_HAS_GPU)
static ULONG STDMETHODCALLTYPE fk_leaving_addref_(IMFSample *This) { return (ULONG)InterlockedIncrement(&((Leaving_ *)This)->refcount); }
static ULONG STDMETHODCALLTYPE fk_leaving_release_(IMFSample *This)
{
    Leaving_ *l = (Leaving_ *)This;
    const ULONG left = (ULONG)InterlockedDecrement(&l->refcount);
    if (left == 1u) {
        fk_set_(&l->in, 1u);
        lnv_sleep_ns(FK_MS(l->takes_ms));
        IMFSample_Release(l->real);
        fk_set_(&l->out, 1u);
    }
    return left;
}
static HRESULT STDMETHODCALLTYPE fk_leaving_duration_(IMFSample *This, LONGLONG *out) { return IMFSample_GetSampleDuration(((Leaving_ *)This)->real, out); }
static HRESULT STDMETHODCALLTYPE fk_leaving_buffer_(IMFSample *This, DWORD i, IMFMediaBuffer **out) { return IMFSample_GetBufferByIndex(((Leaving_ *)This)->real, i, out); }

static void fk_leaving_open_(Leaving_ *l, uint32_t takes_ms)
{
    memset(l, 0, sizeof(*l));
    l->takes_ms = takes_ms;
    l->lpVtbl = &l->vtbl;
    l->vtbl.AddRef = fk_leaving_addref_;
    l->vtbl.Release = fk_leaving_release_;
    l->vtbl.GetSampleDuration = fk_leaving_duration_;
    l->vtbl.GetBufferByIndex = fk_leaving_buffer_;
    l->refcount = 1;
}
#endif

/* Between the reader and the decoder: keeps the first pictures, so that their places are not free any more. */
typedef struct Thief_ {
    IMFSourceReaderCallbackVtbl *lpVtbl;
    LONG                         refcount;
    IMFSourceReaderCallback     *to;
    IMFSample                   *kept[16];
    uint32_t                     count, wants, waits;
    bool                         inject_eof;
    uint32_t                     eof_after;
} Thief_;

static HRESULT STDMETHODCALLTYPE fk_thief_qi_(IMFSourceReaderCallback *This, REFIID iid, void **out)
{
    Thief_ *t = (Thief_ *)This;
    void *known = NULL;
    *out = NULL;
    if (FAILED(IMFSourceReaderCallback_QueryInterface(t->to, iid, &known))) return E_NOINTERFACE; /* it knows the same ones */
    IMFSourceReaderCallback_Release(t->to);
    (void)InterlockedIncrement(&t->refcount);
    *out = This;
    return S_OK;
}
static ULONG STDMETHODCALLTYPE fk_thief_addref_(IMFSourceReaderCallback *This) { return (ULONG)InterlockedIncrement(&((Thief_ *)This)->refcount); }
static ULONG STDMETHODCALLTYPE fk_thief_release_(IMFSourceReaderCallback *This)
{
    Thief_ *t = (Thief_ *)This;
    const ULONG left = (ULONG)InterlockedDecrement(&t->refcount);
    if (left == 0u) {
        for (; t->count > 0u; --t->count) IMFSample_Release(t->kept[t->count - 1u]);
        IMFSourceReaderCallback_Release(t->to);
        free(t);
    }
    return left;
}
static HRESULT STDMETHODCALLTYPE fk_thief_read_(IMFSourceReaderCallback *This, HRESULT hr, DWORD stream, DWORD flags, LONGLONG time, IMFSample *sample)
{
    Thief_ *t = (Thief_ *)This;
    if (SUCCEEDED(hr) && t->inject_eof && sample != NULL) {
        if (g_fk_.early_eof_pts_100ns > 0) {
            if (time >= g_fk_.early_eof_pts_100ns) {
                return IMFSourceReaderCallback_OnReadSample(t->to, S_OK, stream, MF_SOURCE_READERF_ENDOFSTREAM, 0, NULL);
            }
        } else if (t->eof_after == 0u) {
            return IMFSourceReaderCallback_OnReadSample(t->to, S_OK, stream, MF_SOURCE_READERF_ENDOFSTREAM, 0, NULL);
        } else {
            t->eof_after--;
        }
    }
    if (sample != NULL && g_fk_.leaving != NULL) {
        IMFSample_AddRef(sample);
        g_fk_.leaving->real = sample;
        sample = (IMFSample *)g_fk_.leaving;
        g_fk_.leaving = NULL;
    }
    if (sample != NULL && t->waits > 0u) {
        t->waits--;
    } else if (sample != NULL && t->count < t->wants) {
        IMFSample_AddRef(sample);
        t->kept[t->count++] = sample;
    }
    return IMFSourceReaderCallback_OnReadSample(t->to, hr, stream, flags, time, sample);
}
static HRESULT STDMETHODCALLTYPE fk_thief_flush_(IMFSourceReaderCallback *This, DWORD stream) { return IMFSourceReaderCallback_OnFlush(((Thief_ *)This)->to, stream); }
static HRESULT STDMETHODCALLTYPE fk_thief_event_(IMFSourceReaderCallback *This, DWORD stream, IMFMediaEvent *ev) { return IMFSourceReaderCallback_OnEvent(((Thief_ *)This)->to, stream, ev); }
static IMFSourceReaderCallbackVtbl K_FK_THIEF_VTBL_ = {
    fk_thief_qi_, fk_thief_addref_, fk_thief_release_, fk_thief_read_, fk_thief_flush_, fk_thief_event_
};

static HRESULT fk_steal_(IMFAttributes *attrs, bool inject_eof)
{
    Thief_ *t = (Thief_ *)calloc(1u, sizeof(*t));
    HRESULT hr;
    if (t == NULL) return E_OUTOFMEMORY;
    t->lpVtbl = &K_FK_THIEF_VTBL_;
    t->refcount = 1;
    t->wants = g_fk_.steals < 16u ? g_fk_.steals : 16u;
    t->waits = g_fk_.steals_after;
    t->inject_eof = inject_eof;
    t->eof_after = g_fk_.early_eof_at;
    hr = IMFAttributes_GetUnknown(attrs, &K_FK_ASYNC, &K_FK_IID_CALLBACK, (void **)&t->to);
    if (FAILED(hr)) {
        free(t);
        return hr;
    }
    hr = IMFAttributes_SetUnknown(attrs, &K_FK_ASYNC, (IUnknown *)t);
    (void)fk_thief_release_((IMFSourceReaderCallback *)t);
    return hr;
}

static HRESULT WINAPI fk_open_(IMFByteStream *bs, IMFAttributes *attrs, IMFSourceReader **out)
{
    FakeReader_ *f;
    HRESULT hr;
    bool inject_eof = g_fk_.early_eof_readers > 0u && fk_get_(&g_fk_.opened) < g_fk_.early_eof_readers;
    *out = NULL;
    (void)lnv_atomic_fetch_add_u32(&g_fk_.opening, 1u, LNV_ORDER_ACQ_REL);
    if (fk_get_(&g_fk_.open_ms) > 0u) lnv_sleep_ns(FK_MS(fk_get_(&g_fk_.open_ms)));
    if (fk_fails_()) return E_FAIL;
    if (g_fk_.keep && g_fk_.callback == NULL) {
        (void)IMFAttributes_GetUnknown(attrs, &K_FK_ASYNC, &K_FK_IID_CALLBACK, (void **)&g_fk_.callback);
        if (g_fk_.stream != NULL) IMFByteStream_Release(g_fk_.stream);
        IMFByteStream_AddRef(bs);
        g_fk_.stream = bs;
    }
    if (g_fk_.lost_ns != 0) g_fk_.rt->answer_ns = g_fk_.answer_ns;
    if ((g_fk_.steals > 0u || g_fk_.leaving != NULL || inject_eof) && FAILED(fk_steal_(attrs, inject_eof))) return E_FAIL;
    f = (FakeReader_ *)calloc(1u, sizeof(*f));
    if (f == NULL) return E_OUTOFMEMORY;
    hr = g_fk_.real.p_MFCreateSourceReaderFromByteStream(bs, attrs, &f->real);
    if (FAILED(hr)) {
        free(f);
        return hr;
    }
    f->lpVtbl = &K_FK_READER_VTBL_;
    f->refcount = 1;
    f->number = lnv_atomic_fetch_add_u32(&g_fk_.opened, 1u, LNV_ORDER_ACQ_REL) + 1u;
    *out = (IMFSourceReader *)f;
    return S_OK;
}
static HRESULT WINAPI fk_attributes_(IMFAttributes **out, UINT32 n)
{
    if (!fk_fails_()) return g_fk_.real.p_MFCreateAttributes(out, n);
    g_fk_.no_memory = true;
    return E_OUTOFMEMORY;
}
static HRESULT WINAPI fk_media_type_(IMFMediaType **out) { return fk_fails_() ? E_OUTOFMEMORY : g_fk_.real.p_MFCreateMediaType(out); }
static HRESULT WINAPI fk_manager_(UINT *token, IMFDXGIDeviceManager **out) { return fk_fails_() ? E_FAIL : g_fk_.real.p_MFCreateDXGIDeviceManager(token, out); }
static HRESULT WINAPI fk_result_(IUnknown *obj, IMFAsyncCallback *cb, IUnknown *state, IMFAsyncResult **out)
{
    HRESULT hr;
    if (fk_fails_()) return E_OUTOFMEMORY;
    hr = g_fk_.real.p_MFCreateAsyncResult(obj, cb, state, out);
    if (SUCCEEDED(hr) && g_fk_.keep && g_fk_.piece == NULL) { /* the first is read before the reader is back, one after another */
        IMFAsyncResult_AddRef(*out);
        g_fk_.piece = *out;
    }
    return hr;
}
static HRESULT WINAPI fk_reason_(ID3D11Device *device) { return FAILED(g_fk_.reason) ? g_fk_.reason : g_fk_.real.p_device_reason(device); }
static HRESULT WINAPI fk_texture_(ID3D11Device *device, const D3D11_TEXTURE2D_DESC *desc, ID3D11Texture2D **out)
{
    D3D11_TEXTURE2D_DESC td = *desc;
    HRESULT hr;
    if (g_fk_.no_textures) return E_OUTOFMEMORY;
    if (lnv_atomic_fetch_add_u32(&g_fk_.textures, 1u, LNV_ORDER_ACQ_REL) == 0u && g_fk_.wide) td.Width += 16u;
    lnv_media_video_frame_release(g_fk_.victim);
    g_fk_.victim = NULL;
    hr = g_fk_.real.p_texture(device, &td, out);
    if (SUCCEEDED(hr) && g_fk_.track && g_fk_.made_count < sizeof(g_fk_.made) / sizeof(g_fk_.made[0])) {
        ID3D11Texture2D_AddRef(*out);
        g_fk_.made[g_fk_.made_count++] = *out;
    }
    return hr;
}

#if defined(LNV_HAS_GPU)
/* How many of the textures for copies there still are. Not while the decoder makes more of them. */
static uint32_t fk_alive_(void)
{
    uint32_t n, alive = 0u;
    for (n = 0u; n < g_fk_.made_count; ++n) {
        ID3D11Texture2D_AddRef(g_fk_.made[n]);
        if (ID3D11Texture2D_Release(g_fk_.made[n]) > 1u) alive++;
    }
    return alive;
}

static void fk_untrack_(void)
{
    uint32_t n;
    for (n = 0u; n < g_fk_.made_count; ++n) ID3D11Texture2D_Release(g_fk_.made[n]);
    g_fk_.made_count = 0u;
}
#endif
static uint32_t fk_places_(ID3D11Texture2D *tex) { return g_fk_.places != 0u ? g_fk_.places : g_fk_.real.p_places(tex); }
static HRESULT WINAPI fk_invoke_(IMFAsyncResult *ar)
{
    const uint32_t ms = lnv_atomic_exchange_u32(&g_fk_.pass_on_ms, 0u, LNV_ORDER_ACQ_REL);
    if (ms > 0u) lnv_sleep_ns(FK_MS(ms));
    return fk_fails_() ? E_FAIL : g_fk_.real.p_MFInvokeCallback(ar);
}

static void fk_patch_(WinMfVidRt_ *rt, void *user)
{
    (void)user;
    LNV_CHECK_EQ_INT(rt->answer_ns, FK_MS(2000)); /* the real limits: what is documented */
    LNV_CHECK_EQ_INT(rt->hurry_ns, FK_MS(300));
    g_fk_.real = *rt;
    g_fk_.rt = rt;
    rt->answer_ns = g_fk_.answer_ns;
    rt->hurry_ns = g_fk_.hurry_ns;
    rt->p_device_reason = fk_reason_;
    LNV_CHECK_EQ_INT(rt->room_ns, FK_MS(100));
    LNV_CHECK_EQ_U64(rt->in_place, 6u);
    if (g_fk_.in_place != 0u) rt->in_place = g_fk_.in_place;
    if (g_fk_.room_ns != 0) rt->room_ns = g_fk_.room_ns;
    LNV_CHECK_EQ_INT(rt->spare_ns, FK_MS(1000));
    if (g_fk_.spare_ns != 0) rt->spare_ns = g_fk_.spare_ns;
    rt->p_texture = fk_texture_;
    rt->p_places = fk_places_;
    rt->p_MFCreateAttributes = fk_attributes_;
    rt->p_MFCreateMediaType = fk_media_type_;
    rt->p_MFCreateDXGIDeviceManager = fk_manager_;
    rt->p_MFCreateAsyncResult = fk_result_;
    rt->p_MFInvokeCallback = fk_invoke_;
    rt->p_MFCreateSourceReaderFromByteStream = fk_open_;
}

static void fk_begin_(int64_t answer_ns)
{
    memset(&g_fk_, 0, sizeof(g_fk_));
    g_fk_.answer_ns = answer_ns;
    g_fk_.hurry_ns = answer_ns;
    lnv_media_mf_video_patch_for_test_(fk_patch_, NULL);
}

#if defined(LNV_HAS_GPU)
/* For a test that counts the textures for copies: on a busy computer all pictures would leave their places now and then, and
 * textures would be given back before the next picture needs one. */
static void fk_count_copies_(void)
{
    g_fk_.room_ns = FK_MS(60000);
    g_fk_.spare_ns = FK_MS(60000);
}
#endif

/* Only a request that is lost is given up so soon. A busy computer needs more for the others. */
static void fk_begin_losing_(int64_t lost_ns)
{
    fk_begin_(FK_MS(2000));
    g_fk_.lost_ns = lost_ns;
}

/* All decoders are gone. The test itself still has references to so many of the objects that the system shares. */
static void fk_end_but_(uint32_t kept)
{
    int64_t t;
    lnv_media_mf_video_patch_for_test_(NULL, NULL);
    LNV_CHECK_EQ_U64(fk_get_(&g_fk_.opened), fk_get_(&g_fk_.closed));
    if (g_fk_.callback != NULL) IMFSourceReaderCallback_Release(g_fk_.callback);
    if (g_fk_.piece != NULL) IMFAsyncResult_Release(g_fk_.piece);
    if (g_fk_.stream != NULL) IMFByteStream_Release(g_fk_.stream);
    g_fk_.callback = NULL;
    g_fk_.piece = NULL;
    g_fk_.stream = NULL;
    t = lnv_time_now_ns(); /* a thread of the system may need a moment */
    while (lnv_media_mf_shared_for_test_() != kept && lnv_time_now_ns() - t < FK_MS(5000)) lnv_sleep_ns(FK_MS(1));
    LNV_CHECK_EQ_U64(lnv_media_mf_shared_for_test_(), kept);
}
static void fk_end_(void) { fk_end_but_(0u); }

/* From the request after the next `before` ones on, so many readers go silent. */
static void fk_lose_(uint32_t before, uint32_t readers)
{
    fk_set_(&g_fk_.before, before);
    fk_set_(&g_fk_.lose, readers);
}

/* ==== The film =============================================================================== */

typedef struct Film_ {
    LnvTrackingAllocator tracker;
    LnvContext          *ctx;
    uint8_t             *data;
    size_t               size;
    LnvMediaSource      *src;
    int64_t              pts[FK_PICTURES]; /* as a reader that answers gives them; the picture has its number in it */
    int64_t              length[FK_PICTURES];
} Film_;

/* Each reader that is given up is told to the log: count that instead of filling the output of the tests with it. */
static LnvAtomicU32 g_fk_told_;
static LnvAtomicU32 g_fk_waited_ms_; /* what the last one says: how long that was waited for */
static uint32_t     g_fk_waits_[3];  /* the last three; number n is at n % 3 */

static void fk_log_(void *user, const LnvLogRecord *record)
{
    const char *for_ms = strstr(record->message, "has not answered for ");
    (void)user;
    if (for_ms != NULL) {
        fk_set_(&g_fk_waited_ms_, (uint32_t)strtoul(for_ms + sizeof("has not answered for ") - 1u, NULL, 10));
        g_fk_waits_[fk_get_(&g_fk_told_) % 3u] = fk_get_(&g_fk_waited_ms_);
        (void)lnv_atomic_fetch_add_u32(&g_fk_told_, 1u, LNV_ORDER_ACQ_REL);
    } else {
        printf("  %s: %s\n", record->module, record->message);
    }
}

static uint32_t fk_number_(const LnvMediaVideoFrame *f)
{
    LnvMediaVideoCpuPlanes p;
    uint32_t bit, seen = 0u;
    if (lnv_media_video_frame_cpu_planes(f, &p) != LNV_OK) return UINT32_MAX;
    for (bit = 0u; bit < 5u; ++bit) {
        if (p.data[0][p.row_pitch[0] * 52u + 12u + 24u * bit] > 126u) seen |= 1u << bit;
    }
    return seen;
}

static LnvMediaVideoDecoder *fk_decoder_(Film_ *m)
{
    LnvMediaVideoDecoderDesc d = lnv_media_video_decoder_desc_default();
    LnvMediaVideoDecoder *dec = NULL;
    d.prefer_hardware = false;
    LNV_CHECK_OK(lnv_media_video_decoder_create(m->src, &d, &dec));
    return dec;
}

/* The next picture is number `n`; FK_PICTURES: there is none any more. */
static bool fk_next_is_(Film_ *m, LnvMediaVideoDecoder *dec, uint32_t n)
{
    LnvMediaVideoFrame *f = NULL;
    LnvMediaVideoFrameInfo fi;
    const LnvResult r = lnv_media_video_decoder_read_frame(dec, &f);
    bool ok = r == LNV_OK && (f == NULL) == (n >= FK_PICTURES);
    if (ok && f != NULL) {
        LNV_CHECK_OK(lnv_media_video_frame_info(f, &fi));
        ok = fk_number_(f) == n && fi.pts_ns == m->pts[n] && fi.duration_ns == m->length[n];
        if (!ok) printf("  picture %u at %.3f ms, not %u\n", fk_number_(f), (double)fi.pts_ns / 1e6, n);
    } else if (!ok) {
        printf("  read: %d, %s, not picture %u\n", (int)r, f != NULL ? "a picture" : "no picture", n);
    }
    lnv_media_video_frame_release(f);
    return ok;
}

static bool film_open_sized_(Film_ *m, uint32_t height)
{
    static LnvLogSink sink;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvMediaVideoDecoder *dec;
    uint32_t n;
    memset(m, 0, sizeof(*m));
    sink = lnv_log_sink_init();
    sink.write = fk_log_;
    sink.min_level = LNV_LOG_WARN;
    cd.log = &sink;
    LNV_CHECK_OK(lnv_tracking_allocator_init(&m->tracker, NULL));
    cd.allocator = &m->tracker.iface;
    LNV_CHECK_OK(lnv_context_create(&cd, &m->ctx));
    m->data = lnv_test_win_h264_(height, &m->size);
    LNV_CHECK(m->data != NULL);
    if (m->data == NULL || lnv_media_source_open_memory(m->ctx, m->data, m->size, NULL, &m->src) != LNV_OK) return false;
    dec = fk_decoder_(m);
    if (dec == NULL) return false;
    for (n = 0u; n < FK_PICTURES; ++n) {
        LnvMediaVideoFrame *f = NULL;
        LnvMediaVideoFrameInfo fi;
        memset(&fi, 0, sizeof(fi));
        LNV_CHECK_OK(lnv_media_video_decoder_read_frame(dec, &f));
        LNV_CHECK(f != NULL);
        if (f == NULL) break;
        LNV_CHECK_OK(lnv_media_video_frame_info(f, &fi));
        LNV_CHECK_EQ_U64(fk_number_(f), n);
        m->pts[n] = fi.pts_ns;
        m->length[n] = fi.duration_ns;
        lnv_media_video_frame_release(f);
    }
    lnv_media_video_decoder_destroy(dec);
    return n == FK_PICTURES;
}

static bool film_open_(Film_ *m) { return film_open_sized_(m, 64u); }

static void film_close_(Film_ *m)
{
    LnvAllocStats st;
    lnv_media_source_destroy(m->src);
    lnv_context_destroy(m->ctx);
    lnv_tracking_allocator_stats(&m->tracker, &st);
    LNV_CHECK_EQ_U64(st.live_count, 0u);
    lnv_tracking_allocator_destroy(&m->tracker);
    free(m->data);
}

static double fk_ms_since_(int64_t t) { return (double)(lnv_time_now_ns() - t) / 1e6; }

/* ==== Giving up, as the player does it ======================================================= */

typedef struct GiveUp_ {
    uint32_t left;   /* asked so many times before the answer is yes */
    bool     let_go; /* the request that is held goes to the system then */
    int64_t  at_ns;  /* or at this time, and the answer is still no. 0: not */
    uint32_t readers; /* yes as soon as so many have been given up; 0: not */
    bool     held;    /* yes as soon as a request is held; then it goes to the system */
} GiveUp_;

static bool fk_gives_up_(void *user)
{
    GiveUp_ *g = (GiveUp_ *)user;
    if (g->at_ns != 0 && lnv_time_now_ns() >= g->at_ns) {
        g->at_ns = 0;
        fk_let_go_();
    }
    if (g->readers != 0u && fk_get_(&g_fk_told_) >= g->readers) return true;
    if (g->held && g_fk_.held != NULL) {
        fk_let_go_();
        return true;
    }
    if (g->left == UINT32_MAX) return false;
    if (g->left > 0u) {
        g->left--;
        return false;
    }
    if (g->let_go) fk_let_go_();
    return true;
}

/* The next request is given up; nothing answers it but this test. Afterwards the system gets the requests again. */
static IMFSourceReaderCallback *fk_open_request_(LnvMediaVideoDecoder *dec, GiveUp_ *g)
{
    LnvMediaVideoFrame *f = NULL;
    g_fk_.hold = true;
    g->left = 1u;
    LNV_CHECK_EQ_INT(lnv_media_video_decoder_read_frame(dec, &f), LNV_ERR_CANCELLED);
    LNV_CHECK(f == NULL);
    g->left = UINT32_MAX;
    g_fk_.hold = false;
    g_fk_.held = NULL;
    return g_fk_.callback;
}

/* ==== Requests that are never answered ======================================================= */

/* Wherever it happens, the pictures go on as if nothing had been. */
static void test_media_mf_lost_request(void)
{
    static const uint32_t at[] = {0u, 1u, 3u, 10u, 19u, 29u, 30u};
    static const uint32_t to[] = {0u, 13u, 20u}; /* the last one is a key frame */
    static const uint32_t after[] = {0u, 4u};
    static Film_ m;
    uint32_t i, k, n, mode;
    LNV_REQUIRE(film_open_(&m));

    for (i = 0u; i < sizeof(at) / sizeof(at[0]); ++i) { /* from the start on; the last one is that for the end */
        LnvMediaVideoDecoder *dec;
        const int failed = lnv_test_current_failed();
        const int64_t t = lnv_time_now_ns();
        fk_begin_losing_(FK_MS(200));
        dec = fk_decoder_(&m);
        LNV_REQUIRE(dec != NULL);
        fk_lose_(at[i], 1u);
        for (n = 0u; n <= FK_PICTURES; ++n) LNV_CHECK(fk_next_is_(&m, dec, n));
        LNV_CHECK(fk_get_(&g_fk_.lost) >= 1u && fk_get_(&g_fk_.opened) >= 2u);
        LNV_CHECK(fk_next_is_(&m, dec, FK_PICTURES)); /* and stays there */
        lnv_media_video_decoder_destroy(dec);
        fk_end_();
        LNV_CHECK(fk_ms_since_(t) < 8000.0);
        if (lnv_test_current_failed() != failed) printf("  in request %u\n", at[i]);
    }
    for (i = 0u; i < sizeof(to) / sizeof(to[0]); ++i) {
        for (k = 0u; k < sizeof(after) / sizeof(after[0]); ++k) {
            for (mode = 0u; mode < 2u; ++mode) {
                const LnvMediaSeekMode sm = mode == 0u ? LNV_MEDIA_SEEK_EXACT : LNV_MEDIA_SEEK_FAST;
                const uint32_t lands = mode == 0u ? to[i] : to[i] / 10u * 10u;
                const int failed = lnv_test_current_failed();
                LnvMediaVideoDecoder *dec;
                int64_t actual = -1, t;
                fk_begin_losing_(FK_MS(200));
                dec = fk_decoder_(&m);
                LNV_REQUIRE(dec != NULL);
                for (n = 0u; n < 4u; ++n) LNV_CHECK(fk_next_is_(&m, dec, n));
                fk_lose_(after[k], 1u);
                t = lnv_time_now_ns();
                LNV_CHECK_OK(lnv_media_video_decoder_seek(dec, m.pts[to[i]], sm, &actual));
                LNV_CHECK_EQ_INT(actual, m.pts[lands]);
                for (n = lands; n <= FK_PICTURES && n < lands + 6u; ++n) LNV_CHECK(fk_next_is_(&m, dec, n));
                LNV_CHECK(fk_ms_since_(t) < 8000.0);
                LNV_CHECK(fk_get_(&g_fk_.lost) >= 1u);
                LNV_CHECK_OK(lnv_media_video_decoder_seek(dec, m.pts[7], LNV_MEDIA_SEEK_EXACT, NULL)); /* the new reader jumps, too */
                LNV_CHECK(fk_next_is_(&m, dec, 7u) && fk_next_is_(&m, dec, 8u));
                lnv_media_video_decoder_destroy(dec);
                fk_end_();
                if (lnv_test_current_failed() != failed) printf("  in a jump to %u, mode %u, request %u\n", to[i], mode, after[k]);
            }
        }
    }
    { /* a jump as the first thing, and two readers one after the other */
        LnvMediaVideoDecoder *dec;
        fk_begin_losing_(FK_MS(200));
        dec = fk_decoder_(&m);
        LNV_REQUIRE(dec != NULL);
        fk_lose_(0u, 2u);
        LNV_CHECK_OK(lnv_media_video_decoder_seek(dec, m.pts[14], LNV_MEDIA_SEEK_EXACT, NULL));
        LNV_CHECK(fk_next_is_(&m, dec, 14u));
        fk_lose_(3u, 2u);
        for (n = 15u; n <= FK_PICTURES; ++n) LNV_CHECK(fk_next_is_(&m, dec, n));
        LNV_CHECK_EQ_U64(fk_get_(&g_fk_.lose), 0u);
        lnv_media_video_decoder_destroy(dec);
        fk_end_();
    }
    film_close_(&m);
}

/* It may be that no reader answers. That is an error, in time, and not for good. */
static void test_media_mf_no_answer_at_all(void)
{
    static Film_ m;
    LnvMediaVideoDecoder *dec;
    LnvMediaVideoFrame *f = NULL;
    int64_t t;
    uint32_t n, k, told;
    LNV_REQUIRE(film_open_(&m));
    fk_begin_losing_(FK_MS(150));
    dec = fk_decoder_(&m);
    LNV_REQUIRE(dec != NULL);
    for (n = 0u; n < 12u; ++n) LNV_CHECK(fk_next_is_(&m, dec, n));
    for (n = 0u; n < 2u; ++n) {
        fk_lose_(0u, UINT32_MAX);
        told = fk_get_(&g_fk_told_);
        t = lnv_time_now_ns();
        LNV_CHECK_EQ_INT(lnv_media_video_decoder_read_frame(dec, &f), LNV_ERR_IO);
        LNV_CHECK(f == NULL);
        LNV_CHECK_EQ_U64(fk_get_(&g_fk_told_) - told, 3u);
        LNV_CHECK(fk_ms_since_(t) >= 7.0 * 150.0 && fk_ms_since_(t) < 5000.0);
        for (k = 1u; k < 3u; ++k) { /* each one gets twice the time of the last one, up to eight times the limit */
            const uint32_t last = g_fk_waits_[(told + k - 1u) % 3u], now = g_fk_waits_[(told + k) % 3u];
            LNV_CHECK(now == 8u * 150u || now == 2u * last || now == 2u * last + 1u); /* they are whole ms */
        }
    }
    fk_lose_(0u, 0u);
    LNV_CHECK(fk_next_is_(&m, dec, 12u) && fk_next_is_(&m, dec, 13u)); /* where it was */
    fk_lose_(0u, UINT32_MAX);
    LNV_CHECK_EQ_INT(lnv_media_video_decoder_seek(dec, m.pts[25], LNV_MEDIA_SEEK_EXACT, NULL), LNV_ERR_IO);
    fk_lose_(0u, 0u);
    LNV_CHECK_OK(lnv_media_video_decoder_seek(dec, m.pts[24], LNV_MEDIA_SEEK_EXACT, NULL));
    LNV_CHECK(fk_next_is_(&m, dec, 24u) && fk_next_is_(&m, dec, 25u));
    fk_lose_(0u, UINT32_MAX);
    LNV_CHECK_EQ_INT(lnv_media_video_decoder_read_frame(dec, &f), LNV_ERR_IO);
    t = lnv_time_now_ns();
    lnv_media_video_decoder_destroy(dec);
    LNV_CHECK(fk_ms_since_(t) < 1000.0);
    fk_end_();
    film_close_(&m);
}

/* A jump that fails is tried with a new reader, too. If that fails as well, it goes on where it was before. */
static void test_media_mf_jump_that_fails(void)
{
    static Film_ m;
    LnvMediaVideoDecoder *dec;
    LnvMediaVideoFrame *f = NULL;
    GiveUp_ g = {UINT32_MAX, false, 0, 0u, false};
    uint32_t n;
    LNV_REQUIRE(film_open_(&m));
    fk_begin_(FK_MS(2000)); /* nothing is waited for */
    dec = fk_decoder_(&m);
    LNV_REQUIRE(dec != NULL);
    dec->give_up = fk_gives_up_;
    dec->give_up_user = &g;
    g_fk_.bad_jumps = 2u; /* as the first thing: then that is the start */
    LNV_CHECK_EQ_INT(lnv_media_video_decoder_seek(dec, m.pts[25], LNV_MEDIA_SEEK_EXACT, NULL), LNV_ERR_IO);
    for (n = 0u; n < 4u; ++n) LNV_CHECK(fk_next_is_(&m, dec, n));
    g_fk_.bad_jumps = 1u;
    LNV_CHECK_OK(lnv_media_video_decoder_seek(dec, m.pts[25], LNV_MEDIA_SEEK_EXACT, NULL));
    LNV_CHECK(fk_next_is_(&m, dec, 25u) && fk_next_is_(&m, dec, 26u));
    LNV_CHECK_OK(lnv_media_video_decoder_seek(dec, m.pts[3], LNV_MEDIA_SEEK_EXACT, NULL));
    LNV_CHECK(fk_next_is_(&m, dec, 3u));
    g_fk_.bad_jumps = 2u;
    LNV_CHECK_EQ_INT(lnv_media_video_decoder_seek(dec, m.pts[25], LNV_MEDIA_SEEK_EXACT, NULL), LNV_ERR_IO);
    LNV_CHECK(fk_next_is_(&m, dec, 4u) && fk_next_is_(&m, dec, 5u));

    /* The answer to a request that was given up has come, and is dropped for a jump. That picture is not lost. */
    g_fk_.hold = true;
    g.held = true;
    LNV_CHECK_EQ_INT(lnv_media_video_decoder_read_frame(dec, &f), LNV_ERR_CANCELLED);
    g.held = false;
    g_fk_.bad_jumps = 2u;
    LNV_CHECK_EQ_INT(lnv_media_video_decoder_seek(dec, m.pts[25], LNV_MEDIA_SEEK_EXACT, NULL), LNV_ERR_IO);
    LNV_CHECK(fk_next_is_(&m, dec, 6u) && fk_next_is_(&m, dec, 7u));

    /* Nor is the one that an exact jump has decoded already. */
    LNV_CHECK_OK(lnv_media_video_decoder_seek(dec, m.pts[16], LNV_MEDIA_SEEK_EXACT, NULL));
    g_fk_.bad_jumps = 2u;
    LNV_CHECK_EQ_INT(lnv_media_video_decoder_seek(dec, m.pts[25], LNV_MEDIA_SEEK_EXACT, NULL), LNV_ERR_IO);
    LNV_CHECK(fk_next_is_(&m, dec, 16u) && fk_next_is_(&m, dec, 17u));

    /* If the jump does not fail, that one is released. */
    LNV_CHECK_OK(lnv_media_video_decoder_seek(dec, m.pts[5], LNV_MEDIA_SEEK_EXACT, NULL));
    LNV_CHECK_OK(lnv_media_video_decoder_seek(dec, m.pts[16], LNV_MEDIA_SEEK_EXACT, NULL));
    LNV_CHECK(fk_next_is_(&m, dec, 16u) && fk_next_is_(&m, dec, 17u));

    /* Where it was before can also be a jump that was given up: that is still to be done. */
    g_fk_.refusals = UINT32_MAX;
    g.left = 2u;
    LNV_CHECK_EQ_INT(lnv_media_video_decoder_seek(dec, m.pts[25], LNV_MEDIA_SEEK_FAST, NULL), LNV_ERR_CANCELLED);
    g.left = UINT32_MAX;
    g_fk_.refusals = 0u;
    g_fk_.bad_jumps = 2u;
    LNV_CHECK_EQ_INT(lnv_media_video_decoder_seek(dec, m.pts[5], LNV_MEDIA_SEEK_EXACT, NULL), LNV_ERR_IO);
    LNV_CHECK(fk_next_is_(&m, dec, 20u) && fk_next_is_(&m, dec, 21u));

    /* A request that fails is not waited for. */
    n = fk_get_(&g_fk_told_);
    g_fk_.bad_reads = 1u;
    LNV_CHECK_EQ_INT(lnv_media_video_decoder_read_frame(dec, &f), LNV_ERR_INVALID_DATA);
    LNV_CHECK(f == NULL && fk_get_(&g_fk_told_) == n);
    LNV_CHECK(fk_next_is_(&m, dec, 22u));
    lnv_media_video_decoder_destroy(dec);
    fk_end_();
    film_close_(&m);
}

/* Some versions of Windows know a film as shorter than it is, and take no jump behind that. The rest is decoded, also by a
 * reader that is new. */
static void test_media_mf_short_length(void)
{
    static Film_ m;
    LnvMediaVideoDecoder *dec;
    int64_t actual = -1;
    uint32_t n;
    LNV_REQUIRE(film_open_(&m));
    fk_begin_losing_(FK_MS(200));
    dec = fk_decoder_(&m);
    LNV_REQUIRE(dec != NULL);
    g_fk_.length_100ns = (uint64_t)m.pts[12] / 100u;
    LNV_CHECK_OK(lnv_media_video_decoder_seek(dec, m.pts[25], LNV_MEDIA_SEEK_FAST, &actual));
    LNV_CHECK_EQ_INT(actual, m.pts[20]);
    for (n = 20u; n < 23u; ++n) LNV_CHECK(fk_next_is_(&m, dec, n));
    fk_lose_(0u, 1u);
    for (; n <= FK_PICTURES; ++n) LNV_CHECK(fk_next_is_(&m, dec, n));
    LNV_CHECK_OK(lnv_media_video_decoder_seek(dec, m.pts[27], LNV_MEDIA_SEEK_EXACT, &actual));
    LNV_CHECK_EQ_INT(actual, m.pts[27]);
    LNV_CHECK(fk_next_is_(&m, dec, 27u) && fk_next_is_(&m, dec, 28u));
    lnv_media_video_decoder_destroy(dec);
    fk_end_();
    film_close_(&m);
}

/* A reader that says there is a request left is asked again; the system does so for some ms after an answer. */
static void test_media_mf_refused_jump(void)
{
    static Film_ m;
    LnvMediaVideoDecoder *dec;
    LNV_REQUIRE(film_open_(&m));
    fk_begin_(FK_MS(600));
    dec = fk_decoder_(&m);
    LNV_REQUIRE(dec != NULL);
    LNV_CHECK(fk_next_is_(&m, dec, 0u));
    g_fk_.refusals = 3u;
    LNV_CHECK_OK(lnv_media_video_decoder_seek(dec, m.pts[23], LNV_MEDIA_SEEK_EXACT, NULL));
    LNV_CHECK_EQ_U64(g_fk_.refused, 3u);
    LNV_CHECK(fk_next_is_(&m, dec, 23u) && fk_next_is_(&m, dec, 24u));
    LNV_CHECK_EQ_U64(fk_get_(&g_fk_.opened), 1u);
    g_fk_.refusals = UINT32_MAX; /* for good: also the new readers do */
    LNV_CHECK_EQ_INT(lnv_media_video_decoder_seek(dec, m.pts[5], LNV_MEDIA_SEEK_EXACT, NULL), LNV_ERR_IO);
    g_fk_.refusals = 0u;
    LNV_CHECK_OK(lnv_media_video_decoder_seek(dec, m.pts[5], LNV_MEDIA_SEEK_EXACT, NULL));
    LNV_CHECK(fk_next_is_(&m, dec, 5u) && fk_next_is_(&m, dec, 6u));
    lnv_media_video_decoder_destroy(dec);
    fk_end_();
    film_close_(&m);
}

/* ==== Giving up while it waits =============================================================== */

static void test_media_mf_give_up(void)
{
    static Film_ m;
    LnvMediaVideoDecoder *dec;
    LnvMediaVideoFrame *f = NULL;
    GiveUp_ g = {0u, false, 0, 0u, false};
    uint32_t n;
    int64_t t;
    LNV_REQUIRE(film_open_(&m));
    fk_begin_(FK_MS(60000)); /* nothing here may wait for that */
    dec = fk_decoder_(&m);
    LNV_REQUIRE(dec != NULL);
    dec->give_up = fk_gives_up_;
    dec->give_up_user = &g;
    g.left = UINT32_MAX;
    LNV_CHECK(fk_next_is_(&m, dec, 0u) && fk_next_is_(&m, dec, 1u));

    /* The answer comes after that: it is the next picture, and none is lost. */
    g_fk_.hold = true;
    g.left = 2u;
    g.let_go = true;
    t = lnv_time_now_ns();
    LNV_CHECK_EQ_INT(lnv_media_video_decoder_read_frame(dec, &f), LNV_ERR_CANCELLED);
    LNV_CHECK(f == NULL && fk_ms_since_(t) < 1000.0);
    g.left = UINT32_MAX;
    LNV_CHECK(fk_next_is_(&m, dec, 2u) && fk_next_is_(&m, dec, 3u));

    /* Or there is a jump first: it is from before, and not shown any more. */
    g_fk_.hold = true;
    g.left = 2u;
    LNV_CHECK_EQ_INT(lnv_media_video_decoder_read_frame(dec, &f), LNV_ERR_CANCELLED);
    g.left = UINT32_MAX;
    LNV_CHECK_OK(lnv_media_video_decoder_seek(dec, m.pts[21], LNV_MEDIA_SEEK_EXACT, NULL));
    LNV_CHECK(fk_next_is_(&m, dec, 21u) && fk_next_is_(&m, dec, 22u));

    /* The jump is given up, too: while it waits for that answer, and while it waits for its own. */
    g_fk_.hold = true;
    g.left = 2u;
    g.let_go = false;
    LNV_CHECK_EQ_INT(lnv_media_video_decoder_read_frame(dec, &f), LNV_ERR_CANCELLED);
    g.left = 2u;
    LNV_CHECK_EQ_INT(lnv_media_video_decoder_seek(dec, m.pts[5], LNV_MEDIA_SEEK_EXACT, NULL), LNV_ERR_CANCELLED);
    fk_let_go_();
    g.left = UINT32_MAX;
    LNV_CHECK(fk_next_is_(&m, dec, 0u)); /* the jump is still done, to the key frame before that */
    g_fk_.refusals = UINT32_MAX; /* and while the system does not take it */
    g.left = 2u;
    t = lnv_time_now_ns();
    LNV_CHECK_EQ_INT(lnv_media_video_decoder_seek(dec, m.pts[13], LNV_MEDIA_SEEK_EXACT, NULL), LNV_ERR_CANCELLED);
    LNV_CHECK(fk_ms_since_(t) < 1000.0);
    g_fk_.refusals = 0u;
    g.left = UINT32_MAX;
    LNV_CHECK(fk_next_is_(&m, dec, 10u));
    fk_lose_(1u, 1u);
    g.left = 5u;
    t = lnv_time_now_ns();
    LNV_CHECK_EQ_INT(lnv_media_video_decoder_seek(dec, m.pts[15], LNV_MEDIA_SEEK_EXACT, NULL), LNV_ERR_CANCELLED);
    LNV_CHECK(fk_ms_since_(t) < 2000.0);
    t = lnv_time_now_ns();
    lnv_media_video_decoder_destroy(dec); /* with a request that is still open */
    LNV_CHECK(fk_ms_since_(t) < 1000.0);
    LNV_CHECK_EQ_U64(fk_get_(&g_fk_.opened), 1u);
    fk_end_();

    /* The time that a request has waited counts on in the next call, or a slider that is dragged would keep a dead reader. */
    fk_begin_(FK_MS(700));
    dec = fk_decoder_(&m);
    LNV_REQUIRE(dec != NULL);
    dec->give_up = fk_gives_up_;
    dec->give_up_user = &g;
    fk_lose_(0u, 1u);
    t = lnv_time_now_ns();
    while (fk_ms_since_(t) < 5000.0) {
        LnvResult r;
        g.left = 1u;
        r = lnv_media_video_decoder_seek(dec, m.pts[12], LNV_MEDIA_SEEK_FAST, NULL);
        if (r == LNV_OK) break;
        LNV_CHECK_EQ_INT(r, LNV_ERR_CANCELLED);
        if (r != LNV_ERR_CANCELLED) break;
    }
    LNV_CHECK(fk_ms_since_(t) < 4000.0);
    g.left = UINT32_MAX;
    LNV_CHECK(fk_next_is_(&m, dec, 10u));

    /* No new reader for nothing. The next read opens it. */
    fk_lose_(4u, 1u);
    for (n = 11u; n < 15u; ++n) LNV_CHECK(fk_next_is_(&m, dec, n));
    g.readers = fk_get_(&g_fk_told_) + 1u;
    n = fk_get_(&g_fk_.opened);
    LNV_CHECK_EQ_INT(lnv_media_video_decoder_read_frame(dec, &f), LNV_ERR_CANCELLED);
    LNV_CHECK_EQ_U64(fk_get_(&g_fk_.opened), n);

    /* Given up again while that one is still at the pictures that have been shown, and then neither it nor the next one takes
     * a jump. */
    LNV_CHECK_EQ_INT(lnv_media_video_decoder_read_frame(dec, &f), LNV_ERR_CANCELLED);
    LNV_CHECK_EQ_U64(fk_get_(&g_fk_.opened), n + 1u);
    g.readers = 0u;
    g_fk_.bad_jumps = 2u;
    LNV_CHECK_EQ_INT(lnv_media_video_decoder_seek(dec, m.pts[3], LNV_MEDIA_SEEK_EXACT, NULL), LNV_ERR_IO);
    LNV_CHECK(fk_next_is_(&m, dec, 15u) && fk_next_is_(&m, dec, 16u));
    lnv_media_video_decoder_destroy(dec);
    fk_end_();
    film_close_(&m);
}

/* An exact jump gets there and fails while it decodes. That is one that fails, too: it goes on where it was before, and not
 * somewhere between the key frame and the picture that was asked for. */
static void test_media_mf_exact_fails_late(void)
{
    static Film_ m;
    uint32_t k;
    LNV_REQUIRE(film_open_(&m));
    /* A request fails; also with a picture ready, or as the first thing. Three readers go silent. There is no memory for a
     * picture, and the reader is still there. */
    for (k = 0u; k < 5u; ++k) {
        const uint32_t next = k == 1u ? 25u : k == 2u ? 0u : 2u;
        const LnvResult fails = k == 3u ? LNV_ERR_IO : k == 4u ? LNV_ERR_OUT_OF_MEMORY : LNV_ERR_INVALID_DATA;
        LnvMediaVideoDecoder *dec;
        fk_begin_(k == 3u ? FK_MS(150) : FK_MS(2000));
        dec = fk_decoder_(&m);
        LNV_REQUIRE(dec != NULL);
        if (k != 2u) LNV_CHECK(fk_next_is_(&m, dec, 0u) && fk_next_is_(&m, dec, 1u));
        if (k == 1u) LNV_CHECK_OK(lnv_media_video_decoder_seek(dec, m.pts[25], LNV_MEDIA_SEEK_EXACT, NULL));
        if (k == 3u) {
            fk_lose_(3u, 3u);
        } else if (k == 4u) {
            lnv_tracking_allocator_fail_after(&m.tracker, 3);
        } else {
            g_fk_.good_reads = k == 2u ? 4u : 3u;
            g_fk_.bad_reads = 1u;
        }
        LNV_CHECK_EQ_INT(lnv_media_video_decoder_seek(dec, m.pts[18], LNV_MEDIA_SEEK_EXACT, NULL), fails);
        lnv_tracking_allocator_fail_after(&m.tracker, -1);
        LNV_CHECK(fk_next_is_(&m, dec, next) && fk_next_is_(&m, dec, next + 1u));
        lnv_media_video_decoder_destroy(dec);
        fk_end_();
    }
    film_close_(&m);
}

/* A jump away from a request that is lost: it need not be waited for to the end, because its picture is not wanted any more. */
static void test_media_mf_second_jump(void)
{
    static Film_ m;
    LnvMediaVideoDecoder *dec;
    GiveUp_ g = {UINT32_MAX, false, 0, 0u, false};
    uint32_t told;
    int64_t t;
    LNV_REQUIRE(film_open_(&m));
    fk_begin_(FK_MS(60000));
    g_fk_.hurry_ns = FK_MS(300);
    dec = fk_decoder_(&m);
    LNV_REQUIRE(dec != NULL);
    dec->give_up = fk_gives_up_;
    dec->give_up_user = &g;
    LNV_CHECK(fk_next_is_(&m, dec, 0u));
    told = fk_get_(&g_fk_told_);
    fk_lose_(0u, 1u);
    g.left = 2u;
    LNV_CHECK_EQ_INT(lnv_media_video_decoder_seek(dec, m.pts[25], LNV_MEDIA_SEEK_EXACT, NULL), LNV_ERR_CANCELLED);
    g.left = UINT32_MAX;
    t = lnv_time_now_ns();
    LNV_CHECK_OK(lnv_media_video_decoder_seek(dec, m.pts[12], LNV_MEDIA_SEEK_EXACT, NULL));
    LNV_CHECK(fk_ms_since_(t) < 10000.0);
    LNV_CHECK(fk_next_is_(&m, dec, 12u) && fk_next_is_(&m, dec, 13u));
    LNV_CHECK_EQ_U64(fk_get_(&g_fk_.opened), 2u);
    LNV_CHECK_EQ_U64(fk_get_(&g_fk_told_), told); /* it may only have been slow */
    lnv_media_video_decoder_destroy(dec);
    fk_end_();
    film_close_(&m);
}

/* The colours of all films here are gray. Where the size that the pictures are stored in is not known, brightness is taken for
 * colour. */
static bool fk_is_gray_(const LnvMediaVideoFrame *f, uint32_t height)
{
    LnvMediaVideoCpuPlanes p;
    uint32_t x, y;
    if (lnv_media_video_frame_cpu_planes(f, &p) != LNV_OK) return false;
    for (y = 0u; y < height / 2u; ++y) {
        for (x = 0u; x < 128u; ++x) {
            const uint8_t v = p.data[1][p.row_pitch[1] * y + x];
            if (v < 124u || v > 132u) return false;
        }
    }
    return true;
}

static bool fk_next_is_gray_(LnvMediaVideoDecoder *dec, uint32_t n)
{
    LnvMediaVideoFrame *f = NULL;
    const LnvResult r = lnv_media_video_decoder_read_frame(dec, &f);
    const bool ok = r == LNV_OK && f != NULL && fk_number_(f) == n && fk_is_gray_(f, 72u);
    lnv_media_video_frame_release(f);
    return ok;
}

/* A reader stores pictures of 72 lines in 80, and says so with its first answer. That counts, too, when the picture itself is
 * not wanted any more. */
static void test_media_mf_late_size(void)
{
    static Film_ m;
    LnvMediaVideoDecoder *dec;
    GiveUp_ g = {UINT32_MAX, false, 0, 0u, false};
    uint32_t n;
    LNV_REQUIRE(film_open_sized_(&m, 72u));
    fk_begin_(FK_MS(1000));
    dec = fk_decoder_(&m);
    LNV_REQUIRE(dec != NULL);
    dec->give_up = fk_gives_up_;
    dec->give_up_user = &g;
    LNV_CHECK(fk_next_is_gray_(dec, 0u) && fk_next_is_gray_(dec, 1u));
    fk_lose_(0u, 1u);
    g_fk_.hold = true; /* the first request of the next reader */
    g.held = true;
    LNV_CHECK_EQ_INT(lnv_media_video_decoder_seek(dec, m.pts[25], LNV_MEDIA_SEEK_EXACT, NULL), LNV_ERR_CANCELLED);
    LNV_CHECK_EQ_U64(fk_get_(&g_fk_.opened), 2u);
    g.held = false;
    LNV_CHECK_OK(lnv_media_video_decoder_seek(dec, m.pts[12], LNV_MEDIA_SEEK_EXACT, NULL));
    for (n = 12u; n < 16u; ++n) LNV_CHECK(fk_next_is_gray_(dec, n));
    LNV_CHECK_EQ_U64(fk_get_(&g_fk_.opened), 2u);
    lnv_media_video_decoder_destroy(dec);
    fk_end_();
    film_close_(&m);
}

/* When the file fails while the system reads ahead, the next jump is the first to hear of it, and the reader is of no use any
 * more. Another one takes the jump, and nobody notices. */
static void test_media_mf_dead_reader(void)
{
    static Film_ m;
    LnvMediaVideoDecoder *dec;
    GiveUp_ g = {UINT32_MAX, false, 0, 0u, false};
    IMFSourceReaderCallback *cb;
    LNV_REQUIRE(film_open_(&m));
    fk_begin_(FK_MS(2000));
    g_fk_.keep = true;
    dec = fk_decoder_(&m);
    LNV_REQUIRE(dec != NULL && g_fk_.callback != NULL);
    dec->give_up = fk_gives_up_;
    dec->give_up_user = &g;
    LNV_CHECK(fk_next_is_(&m, dec, 0u));
    cb = fk_open_request_(dec, &g); /* a jump that is given up is still to be done, and the reader dies before that */
    g.left = 0u;
    LNV_CHECK_EQ_INT(lnv_media_video_decoder_seek(dec, m.pts[12], LNV_MEDIA_SEEK_FAST, NULL), LNV_ERR_CANCELLED);
    g.left = UINT32_MAX;
    (void)IMFSourceReaderCallback_OnReadSample(cb, S_OK, 0u, 0u, 0, NULL);
    g_fk_.dead = 1u;
    LNV_CHECK(fk_next_is_(&m, dec, 10u) && fk_next_is_(&m, dec, 11u));
    LNV_CHECK_EQ_U64(fk_get_(&g_fk_.opened), 2u);
    g_fk_.dead = 2u;
    LNV_CHECK_OK(lnv_media_video_decoder_seek(dec, m.pts[25], LNV_MEDIA_SEEK_EXACT, NULL));
    LNV_CHECK(fk_next_is_(&m, dec, 25u));
    LNV_CHECK_EQ_U64(fk_get_(&g_fk_.opened), 3u);
    g_fk_.dead = 4u; /* the next one is, too: that is an error, but only once */
    LNV_CHECK_EQ_INT(lnv_media_video_decoder_seek(dec, m.pts[3], LNV_MEDIA_SEEK_EXACT, NULL), LNV_ERR_IO);
    LNV_CHECK_OK(lnv_media_video_decoder_seek(dec, m.pts[14], LNV_MEDIA_SEEK_EXACT, NULL));
    LNV_CHECK(fk_next_is_(&m, dec, 14u) && fk_next_is_(&m, dec, 15u));
    LNV_CHECK_EQ_U64(fk_get_(&g_fk_.opened), 5u);
    lnv_media_video_decoder_destroy(dec);
    fk_end_();
    film_close_(&m);
}

/* Once the device is gone, that is what every call says, until the owner has seen it and makes a new decoder. A new reader
 * on that device would call the film broken, and the player would stop for good. */
static void test_media_mf_device_lost(void)
{
    static Film_ m;
    uint32_t k, n;
    LNV_REQUIRE(film_open_(&m));
    for (k = 0u; k < 2u; ++k) { /* the answer says it, or that to a request from before a jump */
        GiveUp_ g = {UINT32_MAX, false, 0, 0u, false};
        LnvMediaVideoDecoder *dec;
        LnvMediaVideoFrame *f = NULL;
        fk_begin_(FK_MS(2000)); /* nothing is waited for */
        g_fk_.keep = true;
        dec = fk_decoder_(&m);
        LNV_REQUIRE(dec != NULL && g_fk_.callback != NULL);
        dec->give_up = fk_gives_up_;
        dec->give_up_user = &g;
        LNV_CHECK(fk_next_is_(&m, dec, 0u));
        if (k == 1u) {
            (void)IMFSourceReaderCallback_OnReadSample(fk_open_request_(dec, &g), DXGI_ERROR_DEVICE_REMOVED, 0u, 0u, 0, NULL);
        }
        g_fk_.device_gone = 1u;
        for (n = 0u; n < 3u; ++n) {
            LNV_CHECK_EQ_INT(k == 1u || n == 2u ? lnv_media_video_decoder_seek(dec, m.pts[12], LNV_MEDIA_SEEK_EXACT, NULL)
                                                : lnv_media_video_decoder_read_frame(dec, &f), LNV_ERR_DEVICE_LOST);
            LNV_CHECK(f == NULL);
        }
        LNV_CHECK_EQ_INT(lnv_media_video_decoder_read_frame(dec, &f), LNV_ERR_DEVICE_LOST);
        LNV_CHECK_EQ_U64(fk_get_(&g_fk_.opened), 1u);
        lnv_media_video_decoder_destroy(dec);
        fk_end_();
    }
    film_close_(&m);
}

/* ==== The player ============================================================================= */

typedef struct Seen_ {
    uint32_t  errors, seeks;
    LnvResult error;
    int64_t   pts;      /* of the last picture; -1: none */
} Seen_;

static void fk_poll_(LnvMediaPlayer *p, Seen_ *s)
{
    LnvMediaPlayerEvent ev;
    LnvMediaPresentedFrame pf;
    while (lnv_media_player_poll_event(p, &ev)) {
        if (ev.type == LNV_MEDIA_EVENT_ERROR) {
            s->errors++;
            s->error = ev.error;
        }
        if (ev.type == LNV_MEDIA_EVENT_SEEK_COMPLETED) s->seeks++;
    }
    memset(&pf, 0, sizeof(pf));
    if (lnv_media_player_acquire_frame(p, 0, &pf) == LNV_OK && pf.changed) s->pts = pf.pts_ns;
}

static LnvMediaPlayer *fk_player_(Film_ *m, Seen_ *s)
{
    LnvMediaPlayerDesc pd = lnv_media_player_desc_default();
    LnvMediaPlayer *p = NULL;
    memset(s, 0, sizeof(*s));
    s->pts = -1;
    pd.flags = LNV_MEDIA_PLAYER_NO_HARDWARE_VIDEO;
    LNV_CHECK_OK(lnv_media_player_create(m->ctx, &pd, &p));
    if (p != NULL) LNV_CHECK_OK(lnv_media_player_open(p, m->src));
    return p;
}

#define FK_UNTIL(cond, p, s)                                                                    \
    do {                                                                                        \
        const int64_t fk_t_ = lnv_time_now_ns();                                                \
        while (!(cond) && fk_ms_since_(fk_t_) < 5000.0) {                                       \
            fk_poll_(p, s);                                                                     \
            lnv_sleep_ns(FK_MS(1));                                                             \
        }                                                                                       \
        LNV_CHECK(cond);                                                                        \
    } while (0)

static void test_media_mf_player(void)
{
    static Film_ m;
    LnvMediaPlayer *p;
    Seen_ s;
    int64_t t;
    uint32_t k;
    LNV_REQUIRE(film_open_(&m));

    /* It is closed, or changes its track, while the worker waits: at the first picture, or after a jump. */
    for (k = 0u; k < 4u; ++k) {
        fk_begin_(FK_MS(60000));
        if (k < 2u) fk_lose_(0u, UINT32_MAX);
        p = fk_player_(&m, &s);
        LNV_REQUIRE(p != NULL);
        if (k >= 2u) {
            FK_UNTIL(s.pts >= 0, p, &s);
            fk_lose_(0u, UINT32_MAX);
            LNV_CHECK_OK(lnv_media_player_seek(p, m.pts[22], LNV_MEDIA_SEEK_EXACT));
        }
        FK_UNTIL(fk_get_(&g_fk_.lost) > 0u, p, &s);
        t = lnv_time_now_ns();
        if ((k & 1u) != 0u) {
            LNV_CHECK_OK(lnv_media_player_select_video_track(p, UINT32_MAX));
            LNV_CHECK(fk_ms_since_(t) < 1000.0);
        }
        lnv_media_player_destroy(p);
        LNV_CHECK(fk_ms_since_(t) < 1000.0);
        fk_end_();
    }

    /* While a new reader is opened. */
    fk_begin_(FK_MS(50));
    fk_set_(&g_fk_.open_ms, 300u);
    fk_lose_(0u, UINT32_MAX);
    p = fk_player_(&m, &s);
    LNV_REQUIRE(p != NULL);
    FK_UNTIL(fk_get_(&g_fk_.opening) > 1u, p, &s);
    t = lnv_time_now_ns();
    lnv_media_player_destroy(p);
    LNV_CHECK(fk_ms_since_(t) < 1000.0);
    fk_end_();

    /* Lost after a jump: the jump is done all the same. A second one does not wait for the first as long as that would. */
    for (k = 0u; k < 2u; ++k) {
        fk_begin_(k == 1u ? FK_MS(60000) : FK_MS(300));
        g_fk_.hurry_ns = FK_MS(300);
        p = fk_player_(&m, &s);
        LNV_REQUIRE(p != NULL);
        FK_UNTIL(s.pts >= 0, p, &s);
        fk_lose_(0u, 1u);
        t = lnv_time_now_ns();
        LNV_CHECK_OK(lnv_media_player_seek(p, m.pts[22], LNV_MEDIA_SEEK_EXACT));
        if (k == 1u) {
            FK_UNTIL(fk_get_(&g_fk_.lost) > 0u, p, &s);
            LNV_CHECK_OK(lnv_media_player_seek(p, m.pts[14], LNV_MEDIA_SEEK_EXACT));
        }
        FK_UNTIL(s.seeks > 0u && s.pts == m.pts[k == 1u ? 14u : 22u], p, &s);
        LNV_CHECK(fk_ms_since_(t) < 8000.0);
        LNV_CHECK_EQ_U64(s.errors, 0u);
        LNV_CHECK(fk_get_(&g_fk_.opened) >= 2u);
        lnv_media_player_destroy(p);
        fk_end_();
    }

    /* No reader answers: the player says so, and does not try on for ever. */
    fk_begin_(FK_MS(50));
    fk_lose_(0u, UINT32_MAX);
    p = fk_player_(&m, &s);
    LNV_REQUIRE(p != NULL);
    FK_UNTIL(s.errors > 0u, p, &s);
    LNV_CHECK_EQ_INT(s.error, LNV_ERR_IO);
    lnv_media_player_destroy(p);
    fk_end_();
    film_close_(&m);
}

/* ==== Failures while a new reader is opened ================================================== */

/* Every call of the system and every allocation fails once, and from then on. Nothing leaks, nothing hangs, and what is
 * shown afterwards is right. */
static void test_media_mf_failures(void)
{
    static Film_ m;
    uint32_t kind, n;
    LNV_REQUIRE(film_open_(&m));
    for (kind = 0u; kind < 3u; ++kind) { /* one call, all calls from then on, all allocations from then on */
        uint32_t errors = 0u;
        for (n = 0u; n < 200u; n += kind == 1u ? 5u : 1u) {
            LnvMediaVideoDecoder *dec;
            LnvMediaVideoFrame *f = NULL;
            LnvAllocStats before, after;
            LnvResult r;
            uint32_t k, next = 6u;
            bool hit;
            const int failed = lnv_test_current_failed();
            lnv_tracking_allocator_stats(&m.tracker, &before);
            fk_begin_losing_(FK_MS(100));
            dec = fk_decoder_(&m);
            LNV_REQUIRE(dec != NULL);
            LNV_CHECK_OK(lnv_media_video_decoder_seek(dec, m.pts[4], LNV_MEDIA_SEEK_EXACT, NULL));
            LNV_CHECK(fk_next_is_(&m, dec, 4u) && fk_next_is_(&m, dec, 5u));
            fk_set_(&g_fk_.armed, 1u);
            if (kind < 2u) {
                g_fk_.fail_at = n + 1u;
                g_fk_.fail_on = kind == 1u;
            } else {
                g_fk_.tracker = &m.tracker;
                g_fk_.allocations = (int64_t)n;
            }
            fk_lose_(0u, 1u);
            r = lnv_media_video_decoder_read_frame(dec, &f);
            fk_set_(&g_fk_.counting, 0u);
            fk_set_(&g_fk_.armed, 0u);
            lnv_tracking_allocator_fail_after(&m.tracker, -1);
            lnv_tracking_allocator_stats(&m.tracker, &after);
            hit = kind < 2u ? fk_get_(&g_fk_.calls) > n : after.failed_count > before.failed_count;
            if (r == LNV_OK) {
                LNV_CHECK(f != NULL && fk_number_(f) == 6u);
                next = 7u;
            } else {
                LNV_CHECK(hit && f == NULL && r != LNV_ERR_CANCELLED && r != LNV_ERR_TIMEOUT);
                if (kind == 2u || g_fk_.no_memory) LNV_CHECK_EQ_INT(r, LNV_ERR_OUT_OF_MEMORY);
                errors++;
            }
            lnv_media_video_frame_release(f);
            f = NULL;
            /* Without an error the next one comes; after one that one, unless it had arrived and there was no memory for it. */
            LNV_CHECK_OK(lnv_media_video_decoder_read_frame(dec, &f));
            k = f != NULL ? fk_number_(f) : UINT32_MAX;
            LNV_CHECK(k == next || (kind == 2u && r != LNV_OK && k == next + 1u));
            lnv_media_video_frame_release(f);
            LNV_CHECK_OK(lnv_media_video_decoder_seek(dec, m.pts[13], LNV_MEDIA_SEEK_EXACT, NULL));
            LNV_CHECK(fk_next_is_(&m, dec, 13u) && fk_next_is_(&m, dec, 14u));
            lnv_media_video_decoder_destroy(dec);
            fk_end_();
            lnv_tracking_allocator_stats(&m.tracker, &after);
            LNV_CHECK_EQ_U64(after.live_count, before.live_count);
            if (lnv_test_current_failed() != failed) printf("  in failure %u of kind %u, which gave %d\n", n, kind, (int)r);
            if (!hit) break;
        }
        printf("  kind %u: %u places, %u errors\n", kind, n, errors);
        LNV_CHECK(n < 200u && n >= (kind == 2u ? 2u : 5u) && errors > 0u);
    }
    film_close_(&m);
}

/* ==== Answers from other threads, too late =================================================== */

typedef struct Late_ {
    IMFSourceReaderCallback *cb;
    IMFSample               *sample;
    LnvAtomicU32             stop;
    LnvAtomicU32             told;
} Late_;

static void fk_late_thread_(void *user)
{
    Late_ *l = (Late_ *)user;
    while (fk_get_(&l->stop) == 0u) {
        const uint32_t n = lnv_atomic_fetch_add_u32(&l->told, 1u, LNV_ORDER_ACQ_REL);
        if ((n & 3u) == 3u) (void)IMFSourceReaderCallback_OnReadSample(l->cb, E_FAIL, 0u, 0u, 0, NULL);
        else (void)IMFSourceReaderCallback_OnReadSample(l->cb, S_OK, 0u, 0u, 0, (n & 1u) != 0u ? l->sample : NULL);
        (void)IMFSourceReaderCallback_OnFlush(l->cb, 0u);
        if ((n & 63u) == 0u) lnv_sleep_ns(100000);
    }
    IMFSourceReaderCallback_Release(l->cb); /* the last one may be this */
}

typedef HRESULT (WINAPI *PFN_FK_MFCreateSample_)(IMFSample **);

/* A reader that was given up may answer after all, while its successor works and when the decoder is gone. */
static void test_media_mf_late_answers(void)
{
    static Film_ m;
    HMODULE plat = LoadLibraryW(L"mfplat.dll");
    PFN_FK_MFCreateSample_ create_sample = plat != NULL ? (PFN_FK_MFCreateSample_)(void *)GetProcAddress(plat, "MFCreateSample") : NULL;
    uint32_t round;
    LNV_REQUIRE(create_sample != NULL);
    LNV_REQUIRE(film_open_(&m));
    for (round = 0u; round < 6u; ++round) {
        LnvMediaVideoDecoder *dec;
        LnvAllocStats before, after;
        LnvThread *th[2] = {NULL, NULL};
        Late_ l;
        uint32_t n, told;
        memset(&l, 0, sizeof(l));
        lnv_tracking_allocator_stats(&m.tracker, &before);
        fk_begin_losing_(FK_MS(150));
        g_fk_.keep = true;
        dec = fk_decoder_(&m);
        LNV_REQUIRE(dec != NULL);
        LNV_CHECK(g_fk_.callback != NULL);
        LNV_REQUIRE(g_fk_.callback != NULL);
        LNV_REQUIRE(SUCCEEDED(create_sample(&l.sample)));
        LNV_CHECK(fk_next_is_(&m, dec, 0u));
        fk_lose_(0u, 1u);
        LNV_CHECK_OK(lnv_media_video_decoder_seek(dec, m.pts[11], LNV_MEDIA_SEEK_EXACT, NULL));
        LNV_CHECK(fk_get_(&g_fk_.opened) >= 2u);
        l.cb = g_fk_.callback;
        for (n = 0u; n < 2u; ++n) {
            IMFSourceReaderCallback_AddRef(l.cb);
            LNV_CHECK_OK(lnv_thread_create(NULL, fk_late_thread_, &l, "late", &th[n]));
        }
        for (n = 11u; n <= FK_PICTURES; ++n) LNV_CHECK(fk_next_is_(&m, dec, n));
        LNV_CHECK_OK(lnv_media_video_decoder_seek(dec, m.pts[18], LNV_MEDIA_SEEK_EXACT, NULL));
        LNV_CHECK(fk_next_is_(&m, dec, 18u));
        if ((round & 1u) != 0u) { /* and the one that is in use when the decoder goes */
            fk_lose_(0u, UINT32_MAX);
            LNV_CHECK_EQ_INT(lnv_media_video_decoder_seek(dec, m.pts[2], LNV_MEDIA_SEEK_EXACT, NULL), LNV_ERR_IO);
        }
        lnv_media_video_decoder_destroy(dec);
        fk_end_but_(1u);
        told = fk_get_(&l.told);
        for (n = 0u; n < 5000u && fk_get_(&l.told) - told < 200u; ++n) lnv_sleep_ns(FK_MS(1));
        LNV_CHECK(fk_get_(&l.told) - told >= 200u);
        fk_set_(&l.stop, 1u);
        for (n = 0u; n < 2u; ++n) lnv_thread_join(th[n]);
        LNV_CHECK_EQ_U64(IMFSample_Release(l.sample), 0u); /* nobody keeps it */
        LNV_CHECK_EQ_U64(lnv_media_mf_shared_for_test_(), 0u);
        lnv_tracking_allocator_stats(&m.tracker, &after);
        LNV_CHECK_EQ_U64(after.live_count, before.live_count);
    }
    film_close_(&m);
    (void)FreeLibrary(plat);
}

/* The callback, the file, and what was read of it: a thread of the system may let go of them last, some ms after all the rest
 * is gone, also the context and its allocator. */
static void test_media_mf_outlives_all(void)
{
    static Film_ m;
    const int failed = lnv_test_current_failed();
    LnvMediaVideoDecoder *dec;
    IMFSourceReaderCallback *cb;
    IMFByteStream *bs;
    IMFAsyncResult *ar;
    QWORD at;
    LNV_REQUIRE(film_open_(&m));
    fk_begin_(FK_MS(2000));
    g_fk_.keep = true;
    dec = fk_decoder_(&m);
    LNV_REQUIRE(dec != NULL && g_fk_.callback != NULL && g_fk_.piece != NULL && g_fk_.stream != NULL);
    LNV_CHECK(fk_next_is_(&m, dec, 0u) && fk_next_is_(&m, dec, 1u));
    cb = g_fk_.callback;
    bs = g_fk_.stream;
    ar = g_fk_.piece;
    IMFSourceReaderCallback_AddRef(cb);
    IMFByteStream_AddRef(bs);
    IMFAsyncResult_AddRef(ar);
    lnv_media_video_decoder_destroy(dec);
    fk_end_but_(3u);
    film_close_(&m); /* nothing is left in the allocator */
    if (lnv_test_current_failed() != failed) return; /* what follows would write to memory that is gone */
    (void)IMFSourceReaderCallback_OnReadSample(cb, S_OK, 0u, 0u, 0, NULL);
    LNV_CHECK_EQ_U64(IMFSourceReaderCallback_Release(cb), 0u);
    LNV_CHECK(FAILED(IMFByteStream_GetLength(bs, &at)));
    IMFAsyncResult_Release(ar);
    LNV_CHECK_EQ_U64(IMFByteStream_Release(bs), 0u);
    LNV_CHECK_EQ_U64(lnv_media_mf_shared_for_test_(), 0u);
}

/* The same for sound: its decoder gives the system a file, too. */
typedef struct SoundFile_ {
    IMFAsyncCallbackVtbl *lpVtbl; /* what a piece that was read comes to; lives on the stack */
    IMFByteStream        *file;
    IMFAsyncResult       *piece;
    LnvAtomicU32          came;
} SoundFile_;

static HRESULT STDMETHODCALLTYPE fk_piece_qi_(IMFAsyncCallback *This, REFIID iid, void **out)
{
    static const GUID known[2] = {{0x00000000, 0x0000, 0x0000, {0xc0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46}},
                                  {0xa27003cf, 0x2354, 0x4f2a, {0x8d, 0x6a, 0xab, 0x7c, 0xff, 0x15, 0x43, 0x7e}}};
    *out = IsEqualGUID(iid, &known[0]) || IsEqualGUID(iid, &known[1]) ? This : NULL;
    return *out != NULL ? S_OK : E_NOINTERFACE;
}
static ULONG STDMETHODCALLTYPE fk_piece_ref_(IMFAsyncCallback *This) { (void)This; return 1u; }
static HRESULT STDMETHODCALLTYPE fk_piece_parameters_(IMFAsyncCallback *This, DWORD *flags, DWORD *queue)
{
    (void)This; (void)flags; (void)queue;
    return E_NOTIMPL;
}
static HRESULT STDMETHODCALLTYPE fk_piece_invoke_(IMFAsyncCallback *This, IMFAsyncResult *ar)
{
    SoundFile_ *s = (SoundFile_ *)This;
    IMFAsyncResult_AddRef(ar);
    s->piece = ar;
    fk_set_(&s->came, 1u);
    return S_OK;
}
static IMFAsyncCallbackVtbl K_FK_PIECE_VTBL_ = {fk_piece_qi_, fk_piece_ref_, fk_piece_ref_, fk_piece_parameters_, fk_piece_invoke_};

static void fk_sound_file_(IMFByteStream *file, void *user)
{
    SoundFile_ *s = (SoundFile_ *)user;
    if (s->file != NULL) return;
    IMFByteStream_AddRef(file);
    s->file = file;
}

/* KI-1256: threads of the system may still be in its modules when the last decoder is gone. So these stay until the program ends, however
 * often somebody gives back a reference. */
static void test_media_mf_modules_stay(void)
{
    static const wchar_t *const names[2] = {L"mfplat.dll", L"mfreadwrite.dll"};
    LnvMediaVideoDecoder *dec;
    uint32_t i, k;
    Film_ m;
    if (!film_open_(&m)) return;
    dec = fk_decoder_(&m);
    LNV_REQUIRE(dec != NULL);
    lnv_media_video_decoder_destroy(dec);
    fk_end_();
    film_close_(&m);
    for (i = 0u; i < 2u; ++i) {
        HMODULE h = GetModuleHandleW(names[i]);
        LNV_CHECK(h != NULL);
        for (k = 0u; k < 64u && h != NULL; ++k) {
            (void)FreeLibrary(h);
            h = GetModuleHandleW(names[i]);
        }
        if (h == NULL) lnv_test_failf(__FILE__, __LINE__, "%ls is gone after %u times", names[i], (unsigned)k);
    }
}

static void test_media_mf_sound_outlives_all(void)
{
    static const uint8_t frame[13] = {0xFFu, 0xF1u, 0x50u, 0x80u, 0x01u, 0xBFu, 0xFCu, 0x21u, 0x00u, 0x00u, 0x00u, 0x00u, 0x1Cu}; /* silence */
    static uint8_t file[13u * 120u];
    LnvTrackingAllocator tracker;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvMediaSource *src = NULL;
    LnvMediaAudioDecoderDesc ad = lnv_media_audio_decoder_desc_default();
    LnvMediaAudioDecoder *dec = NULL;
    LnvAllocStats st;
    SoundFile_ s;
    HMODULE plat = LoadLibraryW(L"mfplat.dll"); /* the system stays for as long as it has a reference */
    PFN_V_MFStartup_ start = plat != NULL ? (PFN_V_MFStartup_)(void *)GetProcAddress(plat, "MFStartup") : NULL;
    PFN_V_MFShutdown_ stop = plat != NULL ? (PFN_V_MFShutdown_)(void *)GetProcAddress(plat, "MFShutdown") : NULL;
    static float pcm[4096u * 2u];
    BYTE buf[16];
    ULONG got = 0u;
    QWORD at;
    uint32_t n;
    int64_t t;
    for (n = 0u; n < 120u; ++n) memcpy(file + n * 13u, frame, 13u);
    memset(&s, 0, sizeof(s));
    s.lpVtbl = &K_FK_PIECE_VTBL_;
    LNV_REQUIRE(start != NULL && stop != NULL && SUCCEEDED(start(MF_VERSION, MFSTARTUP_LITE)));
    LNV_REQUIRE(lnv_tracking_allocator_init(&tracker, NULL) == LNV_OK);
    cd.allocator = &tracker.iface;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_media_source_open_memory(ctx, file, sizeof(file), NULL, &src) == LNV_OK);
    lnv_media_mf_sound_file_for_test_(fk_sound_file_, &s);
    if (lnv_media_audio_decoder_create(src, &ad, &dec) != LNV_OK) {
        printf("  [skip] no AAC decoder on this system\n");
    } else {
        uint32_t frames = 0u;
        LNV_CHECK_OK(lnv_media_audio_decoder_read_frames(dec, pcm, 1024u, &frames));
        LNV_CHECK(frames > 0u);
        LNV_REQUIRE(s.file != NULL);
        LNV_CHECK(SUCCEEDED(IMFByteStream_BeginRead(s.file, buf, (ULONG)sizeof(buf), (IMFAsyncCallback *)&s, NULL)));
        t = lnv_time_now_ns();
        while (fk_get_(&s.came) == 0u && lnv_time_now_ns() - t < FK_MS(10000)) lnv_sleep_ns(FK_MS(1));
        LNV_REQUIRE(fk_get_(&s.came) != 0u);
        LNV_CHECK(SUCCEEDED(IMFByteStream_EndRead(s.file, s.piece, &got)));
        lnv_media_audio_decoder_destroy(dec);
    }
    lnv_media_mf_sound_file_for_test_(NULL, NULL);
    lnv_media_source_destroy(src);
    lnv_context_destroy(ctx);
    lnv_tracking_allocator_stats(&tracker, &st);
    LNV_CHECK_EQ_U64(st.live_count, 0u); /* nothing is left in the allocator */
    if (s.file != NULL && st.live_count == 0u) { /* if not, what follows would write to memory that is gone */
        LNV_CHECK(FAILED(IMFByteStream_GetLength(s.file, &at)));
        IMFAsyncResult_Release(s.piece);
        IMFByteStream_Release(s.file);
        t = lnv_time_now_ns();
        while (lnv_media_mf_shared_for_test_() != 0u && lnv_time_now_ns() - t < FK_MS(5000)) lnv_sleep_ns(FK_MS(1));
        LNV_CHECK_EQ_U64(lnv_media_mf_shared_for_test_(), 0u);
    }
    lnv_tracking_allocator_destroy(&tracker);
    (void)stop();
    (void)FreeLibrary(plat);
}

static ULONG fk_refs_(IMFSample *s)
{
    IMFSample_AddRef(s);
    return IMFSample_Release(s);
}

/* An answer that comes after the decoder has given up is dropped, and what it brings with it is released. */
static void test_media_mf_unused_answers(void)
{
    static Film_ m;
    HMODULE plat = LoadLibraryW(L"mfplat.dll");
    PFN_FK_MFCreateSample_ create_sample = plat != NULL ? (PFN_FK_MFCreateSample_)(void *)GetProcAddress(plat, "MFCreateSample") : NULL;
    LnvMediaVideoDecoder *dec;
    IMFSourceReaderCallback *cb;
    IMFSample *sample = NULL;
    GiveUp_ g = {UINT32_MAX, false, 0, 0u, false};
    LNV_REQUIRE(create_sample != NULL && SUCCEEDED(create_sample(&sample)));
    LNV_REQUIRE(film_open_(&m));
    fk_begin_(FK_MS(2000));
    g_fk_.keep = true;
    dec = fk_decoder_(&m);
    LNV_REQUIRE(dec != NULL && g_fk_.callback != NULL);
    dec->give_up = fk_gives_up_;
    dec->give_up_user = &g;
    LNV_CHECK(fk_next_is_(&m, dec, 0u));

    (void)IMFSourceReaderCallback_OnReadSample(g_fk_.callback, S_OK, 0u, 0u, 0, sample); /* nobody has asked */
    LNV_CHECK_EQ_U64(fk_refs_(sample), 1u);

    cb = fk_open_request_(dec, &g); /* two answers to one request: the second one is none */
    (void)IMFSourceReaderCallback_OnReadSample(cb, S_OK, 0u, 0u, 0, NULL);
    (void)IMFSourceReaderCallback_OnReadSample(cb, S_OK, 0u, 0u, 0, sample);
    LNV_CHECK_EQ_U64(fk_refs_(sample), 1u);
    LNV_CHECK(fk_next_is_(&m, dec, 1u));

    cb = fk_open_request_(dec, &g); /* then a jump */
    (void)IMFSourceReaderCallback_OnReadSample(cb, S_OK, 0u, 0u, 0, sample);
    LNV_CHECK_EQ_U64(fk_refs_(sample), 2u);
    LNV_CHECK_OK(lnv_media_video_decoder_seek(dec, m.pts[15], LNV_MEDIA_SEEK_EXACT, NULL));
    LNV_CHECK_EQ_U64(fk_refs_(sample), 1u);
    LNV_CHECK(fk_next_is_(&m, dec, 15u) && fk_next_is_(&m, dec, 16u));
    LNV_CHECK_EQ_U64(fk_get_(&g_fk_.opened), 1u);

    cb = fk_open_request_(dec, &g); /* it was an error: the reader cannot be used any more */
    (void)IMFSourceReaderCallback_OnReadSample(cb, E_FAIL, 0u, 0u, 0, NULL);
    IMFSourceReaderCallback_Release(g_fk_.callback);
    g_fk_.callback = NULL;
    LNV_CHECK_OK(lnv_media_video_decoder_seek(dec, m.pts[5], LNV_MEDIA_SEEK_EXACT, NULL));
    LNV_CHECK(fk_next_is_(&m, dec, 5u) && fk_next_is_(&m, dec, 6u));
    LNV_CHECK_EQ_U64(fk_get_(&g_fk_.opened), 2u);
    LNV_REQUIRE(g_fk_.callback != NULL);

    cb = fk_open_request_(dec, &g); /* and the end */
    (void)IMFSourceReaderCallback_OnReadSample(cb, S_OK, 0u, 0u, 0, sample);
    LNV_CHECK_EQ_U64(fk_refs_(sample), 2u);
    lnv_media_video_decoder_destroy(dec);
    LNV_CHECK_EQ_U64(IMFSample_Release(sample), 0u);
    fk_end_();
    film_close_(&m);
    (void)FreeLibrary(plat);
}

/* ==== Slow is not lost ======================================================================= */

typedef struct Slow_ {
    const uint8_t *data;
    size_t         size, pos;
    LnvAtomicU32   fails;     /* so many reads fail from now on */
    LnvAtomicU32   sleep_ms;  /* the next read takes so long */
    LnvAtomicU32   slept;
} Slow_;

static int64_t fk_slow_read_(void *user, void *out_buf, size_t bytes)
{
    Slow_ *s = (Slow_ *)user;
    const uint32_t ms = lnv_atomic_exchange_u32(&s->sleep_ms, 0u, LNV_ORDER_ACQ_REL);
    if (ms > 0u) {
        lnv_sleep_ns(FK_MS(ms));
        fk_set_(&g_fk_.pass_on_ms, 150u); /* what has been read is not there yet */
        (void)lnv_atomic_fetch_add_u32(&s->slept, 1u, LNV_ORDER_ACQ_REL);
    }
    if (fk_get_(&s->fails) > 0u) {
        (void)lnv_atomic_fetch_sub_u32(&s->fails, 1u, LNV_ORDER_ACQ_REL);
        return -1;
    }
    if (bytes > s->size - s->pos) bytes = s->size - s->pos;
    memcpy(out_buf, s->data + s->pos, bytes);
    s->pos += bytes;
    return (int64_t)bytes;
}

static int64_t fk_slow_seek_(void *user, int64_t offset, LnvMediaSeekOrigin origin)
{
    Slow_ *s = (Slow_ *)user;
    const int64_t to = offset + (origin == LNV_MEDIA_SEEK_CUR ? (int64_t)s->pos : origin == LNV_MEDIA_SEEK_END ? (int64_t)s->size : 0);
    if (to < 0 || to > (int64_t)s->size) return -1;
    s->pos = (size_t)to;
    return to;
}

static int64_t fk_slow_size_(void *user) { return (int64_t)((Slow_ *)user)->size; }

/* The film is read through `s` from now on. */
static bool fk_slow_source_(Film_ *m, Slow_ *s)
{
    LnvMediaReader mr;
    memset(s, 0, sizeof(*s));
    memset(&mr, 0, sizeof(mr));
    s->data = m->data;
    s->size = m->size;
    mr.size = (uint32_t)sizeof(mr);
    mr.read = fk_slow_read_;
    mr.seek = fk_slow_seek_;
    mr.total_size = fk_slow_size_;
    mr.user = s;
    lnv_media_source_destroy(m->src);
    m->src = NULL;
    LNV_CHECK_OK(lnv_media_source_open_reader(m->ctx, &mr, NULL, &m->src));
    return m->src != NULL;
}

/* A decoder that needs long for a picture gets more time from then on. */
static void test_media_mf_slow_decoder(void)
{
    static Film_ m;
    LnvMediaVideoDecoder *dec;
    GiveUp_ g = {UINT32_MAX, false, 0, 0u, false};
    LnvMediaVideoFrame *f = NULL;
    LNV_REQUIRE(film_open_(&m));
    fk_begin_(FK_MS(1000));
    g_fk_.hurry_ns = FK_MS(100);
    dec = fk_decoder_(&m);
    LNV_REQUIRE(dec != NULL);
    dec->give_up = fk_gives_up_;
    dec->give_up_user = &g;
    LNV_CHECK(fk_next_is_(&m, dec, 0u));
    g_fk_.hold = true;
    g.at_ns = lnv_time_now_ns() + FK_MS(600);
    LNV_CHECK(fk_next_is_(&m, dec, 1u));
    g_fk_.hold = true;
    g.at_ns = lnv_time_now_ns() + FK_MS(1500);
    LNV_CHECK(fk_next_is_(&m, dec, 2u));

    g_fk_.hold = true; /* nor is it given up at once for a jump */
    g.left = 1u;
    LNV_CHECK_EQ_INT(lnv_media_video_decoder_read_frame(dec, &f), LNV_ERR_CANCELLED);
    g.left = UINT32_MAX;
    g.at_ns = lnv_time_now_ns() + FK_MS(500);
    LNV_CHECK_OK(lnv_media_video_decoder_seek(dec, m.pts[14], LNV_MEDIA_SEEK_EXACT, NULL));
    LNV_CHECK(fk_next_is_(&m, dec, 14u));
    LNV_CHECK_EQ_U64(fk_get_(&g_fk_.opened), 1u);
    lnv_media_video_decoder_destroy(dec);
    fk_end_();
    film_close_(&m);
}

/* An answer that nobody takes for a while was not slow, and one that nobody was waiting for says nothing. */
static bool fk_late_look_(Film_ *m)
{
    LnvMediaVideoDecoder *dec;
    LnvMediaVideoFrame *f = NULL;
    GiveUp_ g = {UINT32_MAX, false, 0, 0u, false};
    bool busy = false;
    fk_begin_(FK_MS(1000));
    dec = fk_decoder_(m);
    LNV_CHECK(dec != NULL);
    if (dec == NULL) return true;
    dec->give_up = fk_gives_up_;
    dec->give_up_user = &g;
    LNV_CHECK(fk_next_is_(m, dec, 0u));
    g_fk_.hold = true;
    g.held = true;
    LNV_CHECK_EQ_INT(lnv_media_video_decoder_read_frame(dec, &f), LNV_ERR_CANCELLED);
    g.held = false;
    lnv_sleep_ns(FK_MS(900));
    LNV_CHECK(fk_next_is_(m, dec, 1u));
    fk_lose_(0u, 1u);
    LNV_CHECK(fk_next_is_(m, dec, 2u));
    LNV_CHECK(fk_get_(&g_fk_waited_ms_) >= 1000u);
    if (fk_get_(&g_fk_waited_ms_) >= 3400u) busy = true; /* or it waited four times 900 ms */

    g_fk_.hold = true;
    g.left = 1u;
    LNV_CHECK_EQ_INT(lnv_media_video_decoder_read_frame(dec, &f), LNV_ERR_CANCELLED);
    g.left = UINT32_MAX;
    lnv_sleep_ns(FK_MS(1200));
    fk_let_go_();
    lnv_sleep_ns(FK_MS(300));
    LNV_CHECK(fk_next_is_(m, dec, 3u));
    fk_lose_(0u, 1u);
    LNV_CHECK(fk_next_is_(m, dec, 4u));
    LNV_CHECK(fk_get_(&g_fk_waited_ms_) >= 1000u);
    if (fk_get_(&g_fk_waited_ms_) >= 3400u) busy = true;
    lnv_media_video_decoder_destroy(dec);
    fk_end_();
    return !busy;
}

static void test_media_mf_late_look(void)
{
    static Film_ m;
    uint32_t n = 0u;
    LNV_REQUIRE(film_open_(&m));
    while (n < 4u && !fk_late_look_(&m)) n++; /* a computer that is busy may take as long, but not always */
    LNV_CHECK(n < 4u);
    film_close_(&m);
}

/* A disk or a network that takes longer than the limit: the reader is not given up for that, nor at once after it. */
static void test_media_mf_slow_file(void)
{
    static Film_ m;
    static Slow_ s;
    LnvMediaVideoDecoder *dec;
    int64_t t;
    uint32_t n;
    LNV_REQUIRE(film_open_(&m) && fk_slow_source_(&m, &s));
    fk_begin_(FK_MS(1000));
    dec = fk_decoder_(&m);
    LNV_REQUIRE(dec != NULL);
    LNV_CHECK(fk_next_is_(&m, dec, 0u));
    for (n = 0u; n < 2u; ++n) {
        fk_set_(&s.sleep_ms, 2500u);
        t = lnv_time_now_ns();
        LNV_CHECK_OK(lnv_media_video_decoder_seek(dec, m.pts[n == 0u ? 25u : 3u], LNV_MEDIA_SEEK_EXACT, NULL));
        LNV_CHECK(fk_next_is_(&m, dec, n == 0u ? 25u : 3u));
        LNV_CHECK_EQ_U64(fk_get_(&s.slept), n + 1u);
        LNV_CHECK(fk_ms_since_(t) >= 2400.0);
        LNV_CHECK_EQ_U64(fk_get_(&g_fk_.opened), 1u);
    }
    lnv_media_video_decoder_destroy(dec);
    fk_end_();
    film_close_(&m);
}

/* What could not be read for a moment is no reason to stay broken: a jump goes on. */
static void test_media_mf_read_error(void)
{
    static Film_ m;
    static Slow_ s;
    LnvMediaVideoDecoder *dec;
    uint32_t n;
    LNV_REQUIRE(film_open_(&m) && fk_slow_source_(&m, &s));
    dec = fk_decoder_(&m);
    LNV_REQUIRE(dec != NULL);
    LNV_CHECK(fk_next_is_(&m, dec, 0u));
    for (n = 0u; n < 3u; ++n) {
        LnvMediaVideoFrame *f = NULL;
        LnvResult r;
        fk_set_(&s.fails, 1u);
        r = lnv_media_video_decoder_seek(dec, m.pts[25], LNV_MEDIA_SEEK_EXACT, NULL);
        while (r == LNV_OK) {
            r = lnv_media_video_decoder_read_frame(dec, &f);
            if (f == NULL) break;
            lnv_media_video_frame_release(f);
        }
        LNV_CHECK(r != LNV_OK && fk_get_(&s.fails) == 0u);
        LNV_CHECK_OK(lnv_media_video_decoder_seek(dec, m.pts[4u + n], LNV_MEDIA_SEEK_EXACT, NULL));
        LNV_CHECK(fk_next_is_(&m, dec, 4u + n) && fk_next_is_(&m, dec, 5u + n));
    }
    lnv_media_video_decoder_destroy(dec);
    film_close_(&m);
}

/* ==== Pictures in the memory of the GPU ====================================================== */

/* A new reader takes the same device, the pictures of the old one can still be used and released, and in the end nothing holds
 * the device. What the pictures on the GPU show is not looked at here. */
static void test_media_mf_lost_request_d3d11(void)
{
#if !defined(LNV_HAS_GPU)
    printf("  [skip] no GPU module\n");
#else
    static Film_ m;
    LnvGpuDeviceDesc dd = lnv_gpu_device_desc_default();
    LnvGpuDevice *gpu = NULL;
    LnvMediaVideoDecoderDesc d = lnv_media_video_decoder_desc_default();
    const char *hw = getenv("LNV_TEST_D3D11_HARDWARE");
    ULONG refs = 0u;
    uint32_t round;
    LNV_REQUIRE(film_open_(&m));
    dd.backend = LNV_GPU_BACKEND_D3D11;
    if (hw == NULL || hw[0] == '\0' || strcmp(hw, "0") == 0) dd.flags |= LNV_GPU_DEVICE_SOFTWARE;
    LNV_REQUIRE(lnv_gpu_device_create(m.ctx, &dd, &gpu) == LNV_OK);
    d.prefer_hardware = true;
    d.gpu = gpu;
    for (round = 0u; round < 4u; ++round) {
        LnvMediaVideoDecoder *dec = NULL;
        LnvMediaVideoDecodeInfo di;
        LnvMediaVideoFrame *f[8];
        LnvMediaVideoFrameInfo fi;
        ID3D11Device *dev = lnv_gpu_d3d11_device(gpu);
        ULONG now;
        uint32_t n;
        bool on_gpu = false;
        memset(f, 0, sizeof(f));
        fk_begin_losing_(FK_MS(500));
        LNV_REQUIRE(lnv_media_video_decoder_create(m.src, &d, &dec) == LNV_OK);
        LNV_CHECK_OK(lnv_media_video_decoder_info(dec, &di));
        LNV_CHECK_OK(lnv_media_video_decoder_seek(dec, m.pts[11], LNV_MEDIA_SEEK_EXACT, NULL));
        for (n = 0u; n < 8u; ++n) {
            if (n == 4u) fk_lose_(0u, 1u);
            LNV_CHECK_OK(lnv_media_video_decoder_read_frame(dec, &f[n]));
            LNV_CHECK(f[n] != NULL);
            if (f[n] == NULL) continue;
            LNV_CHECK_OK(lnv_media_video_frame_info(f[n], &fi));
            LNV_CHECK_EQ_INT(fi.pts_ns, m.pts[11u + n]);
            if (n == 0u) on_gpu = fi.is_gpu_backed;
            LNV_CHECK(fi.is_gpu_backed == on_gpu);
            if (!on_gpu) LNV_CHECK_EQ_U64(fk_number_(f[n]), 11u + n);
        }
        if (round == 0u) printf("  detail='%s' hw=%d, pictures on the GPU: %d\n", di.detail, di.hardware_active ? 1 : 0, on_gpu ? 1 : 0);
        LNV_CHECK_EQ_U64(fk_get_(&g_fk_.lose), 0u);
        LNV_CHECK(fk_get_(&g_fk_.opened) >= 2u);
        lnv_media_video_decoder_destroy(dec);
        fk_end_();
        for (n = 0u; n < 8u; ++n) lnv_media_video_frame_release(f[n]);
        (void)lnv_gpu_wait_idle(gpu);
        ID3D11Device_AddRef(dev);
        now = ID3D11Device_Release(dev);
        if (round == 1u) refs = now; /* the first one may leave something that is kept for the next */
        if (round > 1u) LNV_CHECK_EQ_U64(now, refs);
    }
    lnv_gpu_device_destroy(gpu);
    film_close_(&m);
#endif
}

/* The system does not always say that the device is lost, but the device does. */
static void test_media_mf_device_reason(void)
{
#if !defined(LNV_HAS_GPU)
    printf("  [skip] no GPU module\n");
#else
    static Film_ m;
    LnvGpuDeviceDesc dd = lnv_gpu_device_desc_default();
    LnvGpuDevice *gpu = NULL;
    LnvMediaVideoDecoderDesc d = lnv_media_video_decoder_desc_default();
    uint32_t k, n;
    LNV_REQUIRE(film_open_(&m));
    dd.backend = LNV_GPU_BACKEND_D3D11;
    dd.flags |= LNV_GPU_DEVICE_SOFTWARE;
    LNV_REQUIRE(lnv_gpu_device_create(m.ctx, &dd, &gpu) == LNV_OK);
    d.prefer_hardware = true;
    d.gpu = gpu;
    for (k = 0u; k < 3u; ++k) { /* a request fails, is not answered, or a jump fails */
        LnvMediaVideoDecoder *dec = NULL;
        LnvMediaVideoDecodeInfo di;
        LnvMediaVideoFrame *f = NULL;
        fk_begin_losing_(FK_MS(300));
        LNV_REQUIRE(lnv_media_video_decoder_create(m.src, &d, &dec) == LNV_OK);
        LNV_CHECK_OK(lnv_media_video_decoder_info(dec, &di));
        LNV_CHECK_OK(lnv_media_video_decoder_read_frame(dec, &f));
        lnv_media_video_frame_release(f);
        f = NULL;
        if (di.hardware_active) {
            g_fk_.reason = DXGI_ERROR_DRIVER_INTERNAL_ERROR;
            g_fk_.bad_reads = k == 0u ? 1u : 0u;
            g_fk_.bad_jumps = k == 2u ? 1u : 0u;
            if (k == 1u) fk_lose_(0u, UINT32_MAX);
            for (n = 0u; n < 2u; ++n) {
                LNV_CHECK_EQ_INT(k == 2u ? lnv_media_video_decoder_seek(dec, m.pts[12], LNV_MEDIA_SEEK_EXACT, NULL)
                                         : lnv_media_video_decoder_read_frame(dec, &f), LNV_ERR_DEVICE_LOST);
                LNV_CHECK(f == NULL);
            }
            LNV_CHECK_EQ_U64(fk_get_(&g_fk_.opened), 1u);
        } else {
            printf("  [skip] '%s'\n", di.detail);
        }
        lnv_media_video_decoder_destroy(dec);
        fk_end_();
    }
    lnv_gpu_device_destroy(gpu);
    film_close_(&m);
#endif
}

/* Each call in turn fails while a decoder on the GPU is created. Then it is one without the GPU, and nothing is left of the
 * first try. */
static void test_media_mf_fallback(void)
{
#if !defined(LNV_HAS_GPU)
    printf("  [skip] no GPU module\n");
#else
    static Film_ m;
    LnvGpuDeviceDesc dd = lnv_gpu_device_desc_default();
    LnvGpuDevice *gpu = NULL;
    LnvMediaVideoDecoderDesc d = lnv_media_video_decoder_desc_default();
    uint32_t n, without = 0u;
    bool hit = true;
    LNV_REQUIRE(film_open_(&m));
    dd.backend = LNV_GPU_BACKEND_D3D11;
    dd.flags |= LNV_GPU_DEVICE_SOFTWARE;
    LNV_REQUIRE(lnv_gpu_device_create(m.ctx, &dd, &gpu) == LNV_OK);
    d.prefer_hardware = true;
    d.gpu = gpu;
    for (n = 1u; n < 50u && hit; ++n) {
        LnvMediaVideoDecoder *dec = NULL;
        LnvMediaVideoDecodeInfo di;
        LnvMediaVideoFrame *f = NULL;
        LnvMediaVideoFrameInfo fi;
        fk_begin_(FK_MS(2000));
        g_fk_.fail_at = n;
        fk_set_(&g_fk_.counting, 1u);
        LNV_CHECK_OK(lnv_media_video_decoder_create(m.src, &d, &dec));
        fk_set_(&g_fk_.counting, 0u);
        hit = fk_get_(&g_fk_.calls) >= n;
        LNV_REQUIRE(dec != NULL);
        LNV_CHECK_OK(lnv_media_video_decoder_info(dec, &di));
        if (!di.hardware_active) without++;
        LNV_CHECK_OK(lnv_media_video_decoder_read_frame(dec, &f));
        LNV_CHECK(f != NULL && lnv_media_video_frame_info(f, &fi) == LNV_OK && fi.is_gpu_backed == di.hardware_active);
        lnv_media_video_frame_release(f);
        lnv_media_video_decoder_destroy(dec);
        fk_end_();
    }
    printf("  %u calls, %u decoders without the GPU\n", n - 1u, without);
    LNV_CHECK(without >= 3u && !hit);
    lnv_gpu_device_destroy(gpu);
    film_close_(&m);
#endif
}

/* ==== What the pictures show ================================================================= */

/* The pictures of the film as they are without a GPU, all 30. */
static bool film_software_(Film_ *m, LnvMediaVideoFrame *out[FK_PICTURES])
{
    LnvMediaVideoDecoder *dec = fk_decoder_(m);
    uint32_t n;
    memset(out, 0, sizeof(out[0]) * FK_PICTURES);
    if (dec == NULL) return false;
    for (n = 0u; n < FK_PICTURES; ++n) {
        if (lnv_media_video_decoder_read_frame(dec, &out[n]) != LNV_OK || out[n] == NULL || fk_number_(out[n]) != n) break;
    }
    lnv_media_video_decoder_destroy(dec);
    return n == FK_PICTURES;
}

static bool fk_same_planes_(const LnvMediaVideoFrame *want, const uint8_t *y, uint32_t y_pitch, const uint8_t *uv, uint32_t uv_pitch)
{
    LnvMediaVideoCpuPlanes p;
    uint32_t i;
    if (lnv_media_video_frame_cpu_planes(want, &p) != LNV_OK || p.plane_count != 2u) return false;
    for (i = 0u; i < p.height[0]; ++i) {
        if (memcmp(p.data[0] + (size_t)i * p.row_pitch[0], y + (size_t)i * y_pitch, p.width[0]) != 0) return false;
    }
    for (i = 0u; i < p.height[1]; ++i) {
        if (memcmp(p.data[1] + (size_t)i * p.row_pitch[1], uv + (size_t)i * uv_pitch, (size_t)p.width[1] * 2u) != 0) return false;
    }
    return true;
}

/* In the memory of the CPU each picture has always been a copy. */
static void test_media_mf_pictures_software(void)
{
    static Film_ m;
    static LnvMediaVideoFrame *want[FK_PICTURES], *f[FK_PICTURES];
    uint32_t n;
    LNV_REQUIRE(film_open_sized_(&m, 72u));
    LNV_REQUIRE(film_software_(&m, want) && film_software_(&m, f));
    for (n = 0u; n < FK_PICTURES; ++n) {
        LnvMediaVideoCpuPlanes p;
        LNV_CHECK_OK(lnv_media_video_frame_cpu_planes(f[n], &p));
        LNV_CHECK(fk_same_planes_(want[n], p.data[0], p.row_pitch[0], p.data[1], p.row_pitch[1]));
        LNV_CHECK(n == 0u || !fk_same_planes_(want[n - 1u], p.data[0], p.row_pitch[0], p.data[1], p.row_pitch[1]));
    }
    for (n = 0u; n < FK_PICTURES; ++n) {
        lnv_media_video_frame_release(want[n]);
        lnv_media_video_frame_release(f[n]);
    }
    film_close_(&m);
}

#if defined(LNV_HAS_GPU)
/* The software device of the system; LNV_TEST_D3D11_HARDWARE=1: the GPU. */
static LnvGpuDevice *fk_gpu_(LnvContext *ctx)
{
    LnvGpuDeviceDesc dd = lnv_gpu_device_desc_default();
    LnvGpuDevice *gpu = NULL;
    const char *hw = getenv("LNV_TEST_D3D11_HARDWARE");
    dd.backend = LNV_GPU_BACKEND_D3D11;
    if (hw == NULL || hw[0] == '\0' || strcmp(hw, "0") == 0) dd.flags |= LNV_GPU_DEVICE_SOFTWARE;
    LNV_CHECK_OK(lnv_gpu_device_create(ctx, &dd, &gpu));
    return gpu;
}

static LnvMediaVideoDecoder *fk_gpu_decoder_(Film_ *m, LnvGpuDevice *gpu)
{
    LnvMediaVideoDecoderDesc d = lnv_media_video_decoder_desc_default();
    LnvMediaVideoDecoder *dec = NULL;
    d.prefer_hardware = true;
    d.gpu = gpu;
    LNV_CHECK_OK(lnv_media_video_decoder_create(m->src, &d, &dec));
    return dec;
}

/* Reads pictures back, the way that a player takes them. */
typedef struct Back_ {
    LnvGpuDevice    *gpu;
    ID3D11Texture2D *mid, *staging;
    uint32_t         on_gpu; /* so many of them were */
} Back_;

static bool back_open_(Back_ *b, LnvGpuDevice *gpu, const LnvMediaVideoFrame *like)
{
    D3D11_TEXTURE2D_DESC td;
    LnvMediaVideoFrameInfo fi;
    memset(b, 0, sizeof(*b));
    memset(&td, 0, sizeof(td));
    b->gpu = gpu;
    if (lnv_media_video_frame_info(like, &fi) != LNV_OK) return false;
    td.Width = fi.width;
    td.Height = fi.height;
    td.MipLevels = 1u;
    td.ArraySize = 1u;
    td.Format = DXGI_FORMAT_NV12;
    td.SampleDesc.Count = 1u;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    if (FAILED(ID3D11Device_CreateTexture2D(lnv_gpu_d3d11_device(gpu), &td, NULL, &b->mid))) return false;
    td.Usage = D3D11_USAGE_STAGING;
    td.BindFlags = 0u;
    td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    return SUCCEEDED(ID3D11Device_CreateTexture2D(lnv_gpu_d3d11_device(gpu), &td, NULL, &b->staging));
}

static void back_close_(Back_ *b)
{
    if (b->mid != NULL) ID3D11Texture2D_Release(b->mid);
    if (b->staging != NULL) ID3D11Texture2D_Release(b->staging);
}

/* Whether every byte of the picture is right. */
static bool back_same_(Back_ *b, const LnvMediaVideoFrame *f, const LnvMediaVideoFrame *want)
{
    ID3D11DeviceContext *dctx = lnv_gpu_d3d11_context(b->gpu);
    D3D11_MAPPED_SUBRESOURCE at;
    D3D11_TEXTURE2D_DESC td;
    LnvMediaVideoFrameInfo fi, wi;
    bool same;
    if (f == NULL || lnv_media_video_frame_info(f, &fi) != LNV_OK || lnv_media_video_frame_info(want, &wi) != LNV_OK) return false;
    if (fi.pts_ns != wi.pts_ns || fi.width != wi.width || fi.height != wi.height) return false;
    if (!fi.is_gpu_backed) {
        LnvMediaVideoCpuPlanes p;
        return lnv_media_video_frame_cpu_planes(f, &p) == LNV_OK && fk_same_planes_(want, p.data[0], p.row_pitch[0], p.data[1], p.row_pitch[1]);
    }
    b->on_gpu++;
    if (lnv_media_mf_frame_copy_d3d11_(f, b->gpu, b->mid) != LNV_OK) return false;
    ID3D11DeviceContext_CopyResource(dctx, (ID3D11Resource *)b->staging, (ID3D11Resource *)b->mid);
    if (FAILED(ID3D11DeviceContext_Map(dctx, (ID3D11Resource *)b->staging, 0u, D3D11_MAP_READ, 0u, &at))) return false;
    ID3D11Texture2D_GetDesc(b->staging, &td);
    same = fk_same_planes_(want, (const uint8_t *)at.pData, at.RowPitch, (const uint8_t *)at.pData + (size_t)at.RowPitch * td.Height, at.RowPitch);
    ID3D11DeviceContext_Unmap(dctx, (ID3D11Resource *)b->staging, 0u);
    return same;
}
#endif

/* The application keeps every picture of the film. None changes, also not when the decoder is gone. */
static void test_media_mf_pictures_kept(void)
{
#if !defined(LNV_HAS_GPU)
    printf("  [skip] no GPU module\n");
#else
    static const uint32_t height[] = {64u, 72u, 64u}; /* the second one is stored with eight more lines */
    static Film_ m;
    static LnvMediaVideoFrame *want[FK_PICTURES], *f[FK_PICTURES];
    uint32_t round;
    for (round = 0u; round < 3u; ++round) {
        LnvMediaVideoDecoder *dec;
        LnvMediaVideoDecodeInfo di;
        LnvGpuDevice *gpu;
        Back_ b;
        uint32_t n, k, wrong = 0u;
        LNV_REQUIRE(film_open_sized_(&m, height[round]) && film_software_(&m, want));
        gpu = fk_gpu_(m.ctx);
        LNV_REQUIRE(gpu != NULL && back_open_(&b, gpu, want[0]));
        fk_begin_(FK_MS(2000));
        dec = fk_gpu_decoder_(&m, gpu);
        LNV_REQUIRE(dec != NULL);
        LNV_CHECK_OK(lnv_media_video_decoder_info(dec, &di));
        memset(f, 0, sizeof(f));
        for (n = 0u; n < FK_PICTURES; ++n) {
            LNV_CHECK_OK(lnv_media_video_decoder_read_frame(dec, &f[n]));
            if (n % 7u != 0u && n + 1u != FK_PICTURES) continue;
            for (k = 0u; k <= n; ++k) if (!back_same_(&b, f[k], want[k])) wrong++;
        }
        LNV_CHECK_EQ_U64(wrong, 0u);
        LNV_CHECK_EQ_U64(fk_get_(&g_fk_.opened), 1u);
        lnv_media_video_decoder_destroy(dec);
        for (n = 0u; n < FK_PICTURES; ++n) if (!back_same_(&b, f[n], want[n])) wrong++;
        LNV_CHECK_EQ_U64(wrong, 0u);
        fk_end_();
        printf("  %u lines, detail='%s': %u of %u looks at pictures on the GPU were wrong\n", height[round], di.detail, wrong, b.on_gpu);
        for (n = 0u; n < FK_PICTURES; ++n) lnv_media_video_frame_release(f[n * 7u % FK_PICTURES]);
        for (n = 0u; n < FK_PICTURES; ++n) lnv_media_video_frame_release(want[n]);
        back_close_(&b);
        lnv_gpu_device_destroy(gpu);
        film_close_(&m);
    }
#endif
}

/* A queue, as in the player. As long as it holds no more than the decoder has places for, nothing is copied. */
#if defined(LNV_HAS_GPU)
/* The references to the device, which should be `want`: what has been released may be there for a while. */
static ULONG fk_device_refs_(LnvGpuDevice *gpu, ULONG want)
{
    ID3D11Device *d = lnv_gpu_d3d11_device(gpu);
    const int64_t t = lnv_time_now_ns();
    ULONG refs, first = 0u;
    for (;;) {
        ID3D11Device_AddRef(d);
        refs = ID3D11Device_Release(d);
        if (first == 0u) first = refs;
        if (refs == want || fk_ms_since_(t) >= 10000.0) break;
        lnv_sleep_ns(FK_MS(1));
        if (fk_ms_since_(t) >= 3000.0) (void)lnv_gpu_wait_idle(gpu);
    }
    if (first != want) printf("  %lu references to the device instead of %lu; after %.1f ms %lu\n", (unsigned long)first, (unsigned long)want, fk_ms_since_(t), (unsigned long)refs);
    return refs;
}
#endif

static void test_media_mf_pictures_queue(void)
{
#if !defined(LNV_HAS_GPU)
    printf("  [skip] no GPU module\n");
#else
    static const uint32_t holds[] = {1u, 6u, 7u, 16u};
    static Film_ m;
    static LnvMediaVideoFrame *want[FK_PICTURES];
    LnvGpuDevice *gpu;
    Back_ b;
    ULONG refs, now;
    uint32_t i, n, k;
    LNV_REQUIRE(film_open_sized_(&m, 72u) && film_software_(&m, want));
    gpu = fk_gpu_(m.ctx);
    LNV_REQUIRE(gpu != NULL && back_open_(&b, gpu, want[0]));
    ID3D11Device_AddRef(lnv_gpu_d3d11_device(gpu));
    refs = ID3D11Device_Release(lnv_gpu_d3d11_device(gpu));
    for (k = 0u; k < 3u; ++k) { /* without the GPU, and twice with it */
        for (i = 0u; i < sizeof(holds) / sizeof(holds[0]); ++i) {
            LnvMediaVideoFrame *q[16];
            uint32_t shows[16], head = 0u, count = 0u, wrong = 0u, next = 0u;
            LnvMediaVideoDecoder *dec;
            fk_begin_losing_(FK_MS(400));
            fk_count_copies_();
            g_fk_.places = 24u; /* or they leave with each jump: the software device does not say how many there are */
            dec = k == 0u ? fk_decoder_(&m) : fk_gpu_decoder_(&m, gpu);
            LNV_REQUIRE(dec != NULL);
            for (n = 0u; n < 60u; ++n) {
                LnvMediaVideoFrame *f = NULL;
                if (n == 20u && fk_get_(&g_fk_.opened) == 1u) LNV_CHECK(k == 0u || holds[i] <= 6u ? fk_get_(&g_fk_.textures) == 0u : fk_get_(&g_fk_.textures) > 0u);
                if (n == 40u && fk_get_(&g_fk_.opened) == 1u) LNV_CHECK(holds[i] > 6u || fk_get_(&g_fk_.textures) <= 2u); /* the jump holds two more */
                if (n == 20u) { /* what is in the queue is still shown after a jump, and after a reader that is given up */
                    LNV_CHECK_OK(lnv_media_video_decoder_seek(dec, m.pts[4], LNV_MEDIA_SEEK_EXACT, NULL));
                    next = 4u;
                }
                if (n == 40u) fk_lose_(0u, 1u);
                if (next == FK_PICTURES) {
                    LNV_CHECK_OK(lnv_media_video_decoder_seek(dec, m.pts[0], LNV_MEDIA_SEEK_FAST, NULL));
                    next = 0u;
                }
                if (count == holds[i]) {
                    if (!back_same_(&b, q[head], want[shows[head]])) wrong++;
                    lnv_media_video_frame_release(q[head]);
                    head = (head + 1u) % 16u;
                    count--;
                }
                LNV_CHECK_OK(lnv_media_video_decoder_read_frame(dec, &f));
                LNV_CHECK(f != NULL);
                if (f == NULL) break;
                shows[(head + count) % 16u] = next++;
                q[(head + count++) % 16u] = f;
            }
            LNV_CHECK_EQ_U64(wrong, 0u);
            LNV_CHECK(fk_get_(&g_fk_.opened) >= 2u); /* more if it was slow: then more is copied, too */
            LNV_CHECK(fk_get_(&g_fk_.opened) > 2u || fk_get_(&g_fk_.textures) <= holds[i]);
            lnv_media_video_decoder_destroy(dec);
            while (count > 0u) {
                if (!back_same_(&b, q[head], want[shows[head]])) wrong++;
                lnv_media_video_frame_release(q[head]);
                head = (head + 1u) % 16u;
                count--;
            }
            LNV_CHECK_EQ_U64(wrong, 0u);
            fk_end_();
        }
        (void)lnv_gpu_wait_idle(gpu);
        now = fk_device_refs_(gpu, refs);
        LNV_CHECK(k == 0u || now <= refs);
        refs = now;
    }
    LNV_CHECK(b.on_gpu > 0u);
    for (n = 0u; n < FK_PICTURES; ++n) lnv_media_video_frame_release(want[n]);
    back_close_(&b);
    lnv_gpu_device_destroy(gpu);
    film_close_(&m);
#endif
}

/* A decoder with fewer places than expected does not answer while they are all in use. The pictures are moved away then, and
 * it goes on: it is not taken for dead. */
static void test_media_mf_pictures_in_the_way(void)
{
#if !defined(LNV_HAS_GPU)
    printf("  [skip] no GPU module\n");
#else
    static Film_ m;
    static LnvMediaVideoFrame *want[FK_PICTURES], *f[FK_PICTURES];
    LnvMediaVideoDecoder *dec;
    LnvGpuDevice *gpu;
    Back_ b;
    uint32_t n, told, first;
    LNV_REQUIRE(film_open_(&m) && film_software_(&m, want));
    gpu = fk_gpu_(m.ctx);
    LNV_REQUIRE(gpu != NULL && back_open_(&b, gpu, want[0]));
    fk_begin_(FK_MS(2000));
    g_fk_.in_place = 1000u;
    told = fk_get_(&g_fk_told_);
    dec = fk_gpu_decoder_(&m, gpu);
    LNV_REQUIRE(dec != NULL);
    for (n = 0u; n < FK_PICTURES; ++n) LNV_CHECK_OK(lnv_media_video_decoder_read_frame(dec, &f[n]));
    for (n = 0u; n < FK_PICTURES; ++n) LNV_CHECK(back_same_(&b, f[n], want[n]));
    first = fk_get_(&g_fk_.textures);
    LNV_CHECK(first >= 3u);
    for (n = 0u; n < FK_PICTURES; ++n) lnv_media_video_frame_release(f[n]);
    LNV_CHECK_OK(lnv_media_video_decoder_seek(dec, m.pts[0], LNV_MEDIA_SEEK_FAST, NULL));
    for (n = 0u; n < FK_PICTURES; ++n) LNV_CHECK_OK(lnv_media_video_decoder_read_frame(dec, &f[n]));
    for (n = 0u; n < FK_PICTURES; ++n) LNV_CHECK(back_same_(&b, f[n], want[n]));
    printf("  %u pictures were moved, then %u\n", first, fk_get_(&g_fk_.textures) - first);
    LNV_CHECK_EQ_U64(fk_get_(&g_fk_.opened), 1u);
    LNV_CHECK_EQ_U64(fk_get_(&g_fk_told_), told);
    lnv_media_video_decoder_destroy(dec);
    fk_end_();
    for (n = 0u; n < FK_PICTURES; ++n) {
        lnv_media_video_frame_release(f[n]);
        lnv_media_video_frame_release(want[n]);
    }
    back_close_(&b);
    lnv_gpu_device_destroy(gpu);
    film_close_(&m);
#endif
}

/* The application releases a picture on its thread while the one that decodes is about to move it. */
static void test_media_mf_pictures_released_meanwhile(void)
{
#if !defined(LNV_HAS_GPU)
    printf("  [skip] no GPU module\n");
#else
    static Film_ m;
    static LnvMediaVideoFrame *want[FK_PICTURES];
    LnvMediaVideoFrame *f[9];
    LnvMediaVideoDecoder *dec;
    LnvGpuDevice *gpu;
    Back_ b;
    uint32_t n;
    LNV_REQUIRE(film_open_(&m) && film_software_(&m, want));
    gpu = fk_gpu_(m.ctx);
    LNV_REQUIRE(gpu != NULL && back_open_(&b, gpu, want[0]));
    fk_begin_(FK_MS(2000));
    fk_count_copies_();
    dec = fk_gpu_decoder_(&m, gpu);
    LNV_REQUIRE(dec != NULL);
    for (n = 0u; n < 6u; ++n) LNV_CHECK_OK(lnv_media_video_decoder_read_frame(dec, &f[n]));
    LNV_CHECK_EQ_U64(fk_get_(&g_fk_.textures), 0u);
    g_fk_.victim = f[0];
    f[0] = NULL;
    LNV_CHECK_OK(lnv_media_video_decoder_read_frame(dec, &f[6]));
    LNV_CHECK(g_fk_.victim == NULL); /* it was released right then, and no other one had to be moved */
    LNV_CHECK_EQ_U64(fk_get_(&g_fk_.textures), 1u);
    LNV_CHECK_OK(lnv_media_video_decoder_read_frame(dec, &f[7])); /* the texture is there for the next one */
    LNV_CHECK_EQ_U64(fk_get_(&g_fk_.textures), 1u);
    LNV_CHECK_OK(lnv_media_video_decoder_read_frame(dec, &f[8]));
    LNV_CHECK_EQ_U64(fk_get_(&g_fk_.textures), 2u);
    for (n = 1u; n < 9u; ++n) LNV_CHECK(back_same_(&b, f[n], want[n]));
    lnv_media_video_decoder_destroy(dec);
    for (n = 1u; n < 9u; ++n) {
        LNV_CHECK(back_same_(&b, f[n], want[n]));
        lnv_media_video_frame_release(f[n]);
    }
    fk_end_();

    fk_begin_(FK_MS(2000)); /* a texture that has another size is not taken for the next one */
    fk_count_copies_();
    g_fk_.places = 24u;
    g_fk_.wide = true;
    dec = fk_gpu_decoder_(&m, gpu);
    LNV_REQUIRE(dec != NULL);
    for (n = 0u; n < 7u; ++n) LNV_CHECK_OK(lnv_media_video_decoder_read_frame(dec, &f[n]));
    LNV_CHECK_EQ_U64(fk_get_(&g_fk_.textures), 1u);
    lnv_media_video_frame_release(f[0]);
    LNV_CHECK_OK(lnv_media_video_decoder_read_frame(dec, &f[7]));
    LNV_CHECK_EQ_U64(fk_get_(&g_fk_.textures), 2u);
    lnv_media_video_decoder_destroy(dec);
    for (n = 1u; n < 8u; ++n) {
        LNV_CHECK(back_same_(&b, f[n], want[n]));
        lnv_media_video_frame_release(f[n]);
    }
    fk_end_();
    for (n = 0u; n < FK_PICTURES; ++n) lnv_media_video_frame_release(want[n]);
    back_close_(&b);
    lnv_gpu_device_destroy(gpu);
    film_close_(&m);
#endif
}

/* An answer takes long, but not because of the pictures that the application holds. They have been moved to be on the safe side;
 * after that as many may stay in place as before. */
static void test_media_mf_pictures_slow_answer(void)
{
#if !defined(LNV_HAS_GPU)
    printf("  [skip] no GPU module\n");
#else
    static Film_ m;
    LnvGpuDevice *gpu;
    uint32_t tries, n;
    bool fine = false;
    LNV_REQUIRE(film_open_(&m));
    gpu = fk_gpu_(m.ctx);
    LNV_REQUIRE(gpu != NULL);
    for (tries = 0u; tries < 4u && !fine; ++tries) { /* a busy computer has slow answers of its own */
        LnvMediaVideoFrame *f[10];
        GiveUp_ g = {UINT32_MAX, false, 0, 0u, false};
        LnvMediaVideoDecoder *dec;
        uint32_t first;
        fk_begin_(FK_MS(3000));
        dec = fk_gpu_decoder_(&m, gpu);
        LNV_REQUIRE(dec != NULL);
        dec->give_up = fk_gives_up_;
        dec->give_up_user = &g;
        for (n = 0u; n < 4u; ++n) LNV_CHECK_OK(lnv_media_video_decoder_read_frame(dec, &f[n]));
        g_fk_.hold = true;
        g.at_ns = lnv_time_now_ns() + FK_MS(400);
        LNV_CHECK_OK(lnv_media_video_decoder_read_frame(dec, &f[4]));
        first = fk_get_(&g_fk_.textures);
        for (n = 5u; n < 10u; ++n) LNV_CHECK_OK(lnv_media_video_decoder_read_frame(dec, &f[n]));
        LNV_CHECK(first >= 4u);
        fine = first == 4u && fk_get_(&g_fk_.textures) == 4u;
        lnv_media_video_decoder_destroy(dec);
        for (n = 0u; n < 10u; ++n) lnv_media_video_frame_release(f[n]);
        fk_end_();
    }
    LNV_CHECK(fine);
    lnv_gpu_device_destroy(gpu);
    film_close_(&m);
#endif
}

/* The decoder says how many places it has. Fewer pictures stay there if there are not enough for six. */
static void test_media_mf_pictures_few_places(void)
{
#if !defined(LNV_HAS_GPU)
    printf("  [skip] no GPU module\n");
#else
    static const uint32_t places[] = {1u, 24u, 10u, 9u, 6u, 5u, 4u, 2u}; /* the film needs two of them, and two are left free */
    static const uint32_t moved[] = {2u, 2u, 2u, 3u, 6u, 7u, 8u, 8u};
    static Film_ m;
    static LnvMediaVideoFrame *want[FK_PICTURES];
    LnvMediaVideoFrame *f[8];
    LnvGpuDevice *gpu;
    Back_ b;
    uint32_t i, n;
    LNV_REQUIRE(film_open_(&m) && film_software_(&m, want));
    LNV_CHECK_EQ_U64(m.src->video_tables[0].kept_pictures, 2u);
    gpu = fk_gpu_(m.ctx);
    LNV_REQUIRE(gpu != NULL && back_open_(&b, gpu, want[0]));
    for (i = 0u; i < sizeof(places) / sizeof(places[0]); ++i) {
        LnvMediaVideoDecoder *dec;
        const int failed = lnv_test_current_failed();
        fk_begin_(FK_MS(2000));
        g_fk_.places = places[i];
        fk_count_copies_();
        dec = fk_gpu_decoder_(&m, gpu);
        LNV_REQUIRE(dec != NULL);
        for (n = 0u; n < 8u; ++n) LNV_CHECK_OK(lnv_media_video_decoder_read_frame(dec, &f[n]));
        LNV_CHECK_EQ_U64(fk_get_(&g_fk_.textures), moved[i]);
        for (n = 0u; n < 8u; ++n) LNV_CHECK(back_same_(&b, f[n], want[n]));
        for (n = 0u; n < 8u; ++n) lnv_media_video_frame_release(f[n]);
        lnv_media_video_decoder_destroy(dec);
        fk_end_();
        if (lnv_test_current_failed() != failed) printf("  with %u places\n", places[i]);
    }
    for (i = 1u; i <= 3u; i += 2u) { /* what the real decoder says: that comes from the texture */
        D3D11_TEXTURE2D_DESC td;
        ID3D11Texture2D *tex = NULL;
        memset(&td, 0, sizeof(td));
        td.Width = td.Height = 16u;
        td.MipLevels = 1u;
        td.ArraySize = i;
        td.Format = DXGI_FORMAT_R8_UNORM;
        td.SampleDesc.Count = 1u;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        LNV_REQUIRE(SUCCEEDED(ID3D11Device_CreateTexture2D(lnv_gpu_d3d11_device(gpu), &td, NULL, &tex)));
        LNV_CHECK_EQ_U64(g_fk_.real.p_places(tex), i);
        ID3D11Texture2D_Release(tex);
    }
    m.src->video_tables[0].kept_pictures = 0u; /* not known: then it could be sixteen */
    fk_begin_(FK_MS(2000));
    g_fk_.places = 21u;
    fk_count_copies_();
    {
        LnvMediaVideoDecoder *dec = fk_gpu_decoder_(&m, gpu);
        LNV_REQUIRE(dec != NULL);
        for (n = 0u; n < 8u; ++n) LNV_CHECK_OK(lnv_media_video_decoder_read_frame(dec, &f[n]));
        LNV_CHECK_EQ_U64(fk_get_(&g_fk_.textures), 5u);
        for (n = 0u; n < 8u; ++n) lnv_media_video_frame_release(f[n]);
        lnv_media_video_decoder_destroy(dec);
    }
    fk_end_();
    for (n = 0u; n < FK_PICTURES; ++n) lnv_media_video_frame_release(want[n]);
    back_close_(&b);
    lnv_gpu_device_destroy(gpu);
    film_close_(&m);
#endif
}

/* The decoder has far fewer places than it says, only what it needs to decode at all. The application keeps every picture.
 * Decoding goes on with the same reader, each picture stays right, and closing does not wait. */
static void test_media_mf_pictures_stolen_places(void)
{
#if !defined(LNV_HAS_GPU)
    printf("  [skip] no GPU module\n");
#else
    static Film_ m;
    static LnvMediaVideoFrame *want[FK_PICTURES], *f[FK_PICTURES];
    LnvGpuDevice *gpu;
    Back_ b;
    uint32_t steals, n, tries = 0u;
    LNV_REQUIRE(film_open_(&m) && film_software_(&m, want));
    gpu = fk_gpu_(m.ctx);
    LNV_REQUIRE(gpu != NULL && back_open_(&b, gpu, want[0]));
    for (steals = 4u; steals <= 7u; ++steals) {
        LnvMediaVideoDecoder *dec;
        const uint32_t told = fk_get_(&g_fk_told_);
        const int failed = lnv_test_current_failed();
        uint32_t slow = 0u, wrong = 0u;
        int64_t t;
        fk_begin_(FK_MS(2000));
        g_fk_.steals = steals;
        dec = fk_gpu_decoder_(&m, gpu);
        LNV_REQUIRE(dec != NULL);
        for (n = 0u; n < FK_PICTURES; ++n) {
            t = lnv_time_now_ns();
            LNV_CHECK_OK(lnv_media_video_decoder_read_frame(dec, &f[n]));
            if (fk_ms_since_(t) > 90.0) slow++;
        }
        for (n = 0u; n < FK_PICTURES; ++n) if (!back_same_(&b, f[n], want[n])) wrong++;
        t = lnv_time_now_ns();
        lnv_media_video_decoder_destroy(dec);
        printf("  %u taken: %u waits for room, %u copies, closed in %.0f ms\n", steals, slow, fk_get_(&g_fk_.textures), fk_ms_since_(t));
        LNV_CHECK(fk_ms_since_(t) < 5000.0);
        LNV_CHECK(slow < 10u || tries < 2u); /* it learns: after a few times there is no need to wait */
        LNV_CHECK_EQ_U64(wrong, 0u);
        LNV_CHECK_EQ_U64(fk_get_(&g_fk_.opened), 1u);
        LNV_CHECK_EQ_U64(fk_get_(&g_fk_told_), told);
        for (n = 0u; n < FK_PICTURES; ++n) lnv_media_video_frame_release(f[n]);
        fk_end_();
        if (lnv_test_current_failed() != failed) printf("  with %u places taken\n", steals);
        if (slow >= 10u && tries++ < 2u) steals--; /* or the computer is busy: once more */
    }
    for (n = 0u; n < FK_PICTURES; ++n) lnv_media_video_frame_release(want[n]);
    back_close_(&b);
    lnv_gpu_device_destroy(gpu);
    film_close_(&m);
#endif
}

/* After a jump the reader decodes ahead at once. If it runs out of places then, it waits with a lock that every call to it needs,
 * and nothing would make room any more. So when it is not known how many there are, a jump leaves no picture in one. */
static void test_media_mf_pictures_jump_makes_room(void)
{
#if !defined(LNV_HAS_GPU)
    printf("  [skip] no GPU module\n");
#else
    static const uint32_t places[] = {1u, 24u}, copies[] = {5u, 0u};
    static Film_ m;
    static LnvMediaVideoFrame *want[FK_PICTURES];
    LnvGpuDevice *gpu;
    Back_ b;
    uint32_t i, n;
    LNV_REQUIRE(film_open_(&m) && film_software_(&m, want));
    gpu = fk_gpu_(m.ctx);
    LNV_REQUIRE(gpu != NULL && back_open_(&b, gpu, want[0]));
    for (i = 0u; i < 2u; ++i) {
        LnvMediaVideoFrame *f[6];
        LnvMediaVideoDecoder *dec;
        fk_begin_(FK_MS(2000));
        g_fk_.places = places[i];
        fk_count_copies_();
        dec = fk_gpu_decoder_(&m, gpu);
        LNV_REQUIRE(dec != NULL);
        for (n = 0u; n < 5u; ++n) LNV_CHECK_OK(lnv_media_video_decoder_read_frame(dec, &f[n]));
        LNV_CHECK_EQ_U64(fk_get_(&g_fk_.textures), 0u);
        LNV_CHECK_OK(lnv_media_video_decoder_seek(dec, m.pts[10], LNV_MEDIA_SEEK_FAST, NULL));
        LNV_CHECK_OK(lnv_media_video_decoder_read_frame(dec, &f[5]));
        LNV_CHECK_EQ_U64(fk_get_(&g_fk_.textures), copies[i]);
        for (n = 0u; n < 6u; ++n) LNV_CHECK(back_same_(&b, f[n], want[n < 5u ? n : 10u]));
        lnv_media_video_decoder_destroy(dec);
        for (n = 0u; n < 6u; ++n) lnv_media_video_frame_release(f[n]);
        fk_end_();
    }
    for (n = 0u; n < FK_PICTURES; ++n) lnv_media_video_frame_release(want[n]);
    back_close_(&b);
    lnv_gpu_device_destroy(gpu);
    film_close_(&m);
#endif
}

/* The host has the lock of its device, and another thread releases pictures, as the worker of the player does with its own lock
 * held after a jump. The host may ask the player for a picture then: if to release one waited for the device, both would wait
 * for each other. */
#if defined(LNV_HAS_GPU)
typedef struct Host_ {
    ID3D10Multithread *mt;
    LnvAtomicU32       has, leaves;
    LnvAtomicU32       had_enough;
} Host_;

static void fk_host_(void *user)
{
    Host_ *h = (Host_ *)user;
    const int64_t t = lnv_time_now_ns();
    ID3D10Multithread_Enter(h->mt);
    fk_set_(&h->has, 1u);
    while (fk_get_(&h->leaves) == 0u && fk_ms_since_(t) < 5000.0) lnv_sleep_ns(FK_MS(1));
    if (fk_get_(&h->leaves) == 0u) fk_set_(&h->had_enough, 1u);
    ID3D10Multithread_Leave(h->mt);
}
#endif

static void test_media_mf_pictures_released_without_device(void)
{
#if !defined(LNV_HAS_GPU)
    printf("  [skip] no GPU module\n");
#else
    static const GUID mt_id = {0x9b7e4e00, 0x342c, 0x4106, {0xa1, 0x9f, 0x4f, 0x27, 0x04, 0xf6, 0x89, 0xf0}};
    static Film_ m;
    LnvMediaVideoFrame *f[24];
    LnvMediaVideoDecoder *dec;
    LnvGpuDevice *gpu;
    LnvThread *th = NULL;
    Host_ h;
    uint32_t n;
    LNV_REQUIRE(film_open_(&m));
    gpu = fk_gpu_(m.ctx);
    LNV_REQUIRE(gpu != NULL);
    memset(&h, 0, sizeof(h));
    LNV_REQUIRE(SUCCEEDED(ID3D11Device_QueryInterface(lnv_gpu_d3d11_device(gpu), &mt_id, (void **)&h.mt)));
    fk_begin_(FK_MS(2000));
    dec = fk_gpu_decoder_(&m, gpu);
    LNV_REQUIRE(dec != NULL);
    for (n = 0u; n < 24u; ++n) LNV_CHECK_OK(lnv_media_video_decoder_read_frame(dec, &f[n]));
    LNV_CHECK(fk_get_(&g_fk_.textures) >= 18u);
    LNV_REQUIRE(lnv_thread_create(lnv_context_allocator(m.ctx), fk_host_, &h, "host", &th) == LNV_OK);
    while (fk_get_(&h.has) == 0u) lnv_sleep_ns(FK_MS(1));
    for (n = 0u; n < 24u; ++n) lnv_media_video_frame_release(f[n]);
    fk_set_(&h.leaves, 1u);
    lnv_thread_join(th);
    LNV_CHECK_EQ_U64(fk_get_(&h.had_enough), 0u);
    LNV_CHECK_OK(lnv_media_video_decoder_seek(dec, m.pts[0], LNV_MEDIA_SEEK_FAST, NULL));
    for (n = 0u; n < 24u; ++n) LNV_CHECK_OK(lnv_media_video_decoder_read_frame(dec, &f[n]));
    lnv_media_video_decoder_destroy(dec);
    for (n = 0u; n < 24u; ++n) lnv_media_video_frame_release(f[n]);
    fk_end_();
    ID3D10Multithread_Release(h.mt);
    lnv_gpu_device_destroy(gpu);
    film_close_(&m);
#endif
}

/* A thread is just releasing a picture when the decoder is destroyed, and the computer does not let it go on for a while. The
 * code that it is in belongs to Media Foundation, which may be unloaded with the last decoder: that has to wait. */
#if defined(LNV_HAS_GPU)
static void fk_release_(void *user) { lnv_media_video_frame_release((LnvMediaVideoFrame *)user); }
#endif

static void test_media_mf_pictures_leaving(void)
{
#if !defined(LNV_HAS_GPU)
    printf("  [skip] no GPU module\n");
#else
    static const wchar_t *const names[] = {L"mfplat.dll", L"mfreadwrite.dll", L"msmpeg2vdec.dll"};
    static Film_ m;
    HMODULE stay[3]; /* so that it is a failure, and not a crash */
    LnvMediaVideoFrame *f[5];
    LnvMediaVideoDecoder *dec;
    LnvGpuDevice *gpu;
    LnvThread *th = NULL;
    Leaving_ l;
    int64_t t;
    uint32_t n;
    LNV_REQUIRE(film_open_(&m));
    gpu = fk_gpu_(m.ctx);
    LNV_REQUIRE(gpu != NULL);
    for (n = 0u; n < 3u; ++n) stay[n] = LoadLibraryW(names[n]);
    fk_leaving_open_(&l, 1500u);
    fk_begin_(FK_MS(2000));
    g_fk_.leaving = &l;
    dec = fk_gpu_decoder_(&m, gpu);
    LNV_REQUIRE(dec != NULL);
    for (n = 0u; n < 5u; ++n) LNV_CHECK_OK(lnv_media_video_decoder_read_frame(dec, &f[n]));
    LNV_CHECK_EQ_U64(fk_get_(&g_fk_.textures), 0u);
    LNV_CHECK_EQ_INT(l.refcount, 2);
    LNV_REQUIRE(lnv_thread_create(lnv_context_allocator(m.ctx), fk_release_, f[0], "release", &th) == LNV_OK);
    t = lnv_time_now_ns();
    while (fk_get_(&l.in) == 0u && fk_ms_since_(t) < 5000.0) lnv_sleep_ns(FK_MS(1));
    LNV_CHECK_EQ_U64(fk_get_(&l.in), 1u);
    lnv_media_video_decoder_destroy(dec);
    LNV_CHECK_EQ_U64(fk_get_(&l.out), 1u);
    printf("  destroyed after %.0f ms\n", fk_ms_since_(t));
    lnv_thread_join(th);
    for (n = 1u; n < 5u; ++n) lnv_media_video_frame_release(f[n]);
    fk_end_();
    for (n = 0u; n < 3u; ++n) if (stay[n] != NULL) (void)FreeLibrary(stay[n]);
    lnv_gpu_device_destroy(gpu);
    film_close_(&m);
#endif
}

/* The application copies a picture on its thread, and that has to wait for the device. The place is not free before it is done,
 * even if the picture is moved or released meanwhile. */
#if defined(LNV_HAS_GPU)
typedef struct Copy_ {
    Back_                    *b;
    const LnvMediaVideoFrame *f, *want;
    bool                      same;
} Copy_;

static void fk_copy_(void *user)
{
    Copy_ *c = (Copy_ *)user;
    c->same = back_same_(c->b, c->f, c->want);
}
#endif

static void test_media_mf_pictures_copied_slowly(void)
{
#if !defined(LNV_HAS_GPU)
    printf("  [skip] no GPU module\n");
#else
    static const GUID mt_id = {0x9b7e4e00, 0x342c, 0x4106, {0xa1, 0x9f, 0x4f, 0x27, 0x04, 0xf6, 0x89, 0xf0}};
    static Film_ m;
    static LnvMediaVideoFrame *want[FK_PICTURES];
    LnvMediaVideoFrame *f = NULL;
    LnvMediaVideoDecoder *dec;
    LnvGpuDevice *gpu;
    LnvThread *th[2] = {NULL, NULL};
    Leaving_ l;
    Back_ b;
    Copy_ c;
    Host_ h;
    int64_t t;
    uint32_t n;
    LNV_REQUIRE(film_open_(&m) && film_software_(&m, want));
    gpu = fk_gpu_(m.ctx);
    LNV_REQUIRE(gpu != NULL && back_open_(&b, gpu, want[0]));
    memset(&h, 0, sizeof(h));
    LNV_REQUIRE(SUCCEEDED(ID3D11Device_QueryInterface(lnv_gpu_d3d11_device(gpu), &mt_id, (void **)&h.mt)));
    fk_leaving_open_(&l, 0u);
    fk_begin_(FK_MS(2000));
    g_fk_.leaving = &l;
    dec = fk_gpu_decoder_(&m, gpu);
    LNV_REQUIRE(dec != NULL);
    LNV_CHECK_OK(lnv_media_video_decoder_read_frame(dec, &f));
    LNV_CHECK_EQ_INT(l.refcount, 2);
    LNV_REQUIRE(lnv_thread_create(lnv_context_allocator(m.ctx), fk_host_, &h, "host", &th[0]) == LNV_OK);
    while (fk_get_(&h.has) == 0u) lnv_sleep_ns(FK_MS(1));
    memset(&c, 0, sizeof(c));
    c.b = &b;
    c.f = f;
    c.want = want[0];
    LNV_REQUIRE(lnv_thread_create(lnv_context_allocator(m.ctx), fk_copy_, &c, "copy", &th[1]) == LNV_OK);
    t = lnv_time_now_ns();
    while (InterlockedCompareExchange(&l.refcount, 0, 0) != 3 && fk_ms_since_(t) < 4000.0) lnv_sleep_ns(FK_MS(1));
    LNV_CHECK_EQ_INT(InterlockedCompareExchange(&l.refcount, 0, 0), 3);
    fk_set_(&h.leaves, 1u);
    for (n = 0u; n < 2u; ++n) lnv_thread_join(th[n]);
    LNV_CHECK(c.same);
    LNV_CHECK_EQ_INT(l.refcount, 2);
    lnv_media_video_frame_release(f);
    LNV_CHECK_EQ_INT(l.refcount, 1);
    lnv_media_video_decoder_destroy(dec);
    fk_end_();
    for (n = 0u; n < FK_PICTURES; ++n) lnv_media_video_frame_release(want[n]);
    ID3D10Multithread_Release(h.mt);
    back_close_(&b);
    lnv_gpu_device_destroy(gpu);
    film_close_(&m);
#endif
}

/* The decoder is destroyed while the application is copying a picture on another thread: the code that the sample is released
 * with goes with the decoder, so it waits for the copy. There is no memory to move pictures, so nothing else needs the device. */
#if defined(LNV_HAS_GPU)
typedef struct Close_ {
    LnvMediaVideoDecoder *dec;
    LnvAtomicU32          closed;
} Close_;

static void fk_close_(void *user)
{
    Close_ *c = (Close_ *)user;
    lnv_media_video_decoder_destroy(c->dec);
    fk_set_(&c->closed, 1u);
}
#endif

static void test_media_mf_destroyed_while_copied(void)
{
#if !defined(LNV_HAS_GPU)
    printf("  [skip] no GPU module\n");
#else
    static const GUID mt_id = {0x9b7e4e00, 0x342c, 0x4106, {0xa1, 0x9f, 0x4f, 0x27, 0x04, 0xf6, 0x89, 0xf0}};
    static Film_ m;
    static LnvMediaVideoFrame *want[FK_PICTURES];
    LnvMediaVideoFrame *f = NULL;
    LnvGpuDevice *gpu;
    LnvThread *th[3] = {NULL, NULL, NULL};
    Leaving_ l;
    Back_ b;
    Close_ z;
    Copy_ c;
    Host_ h;
    int64_t t;
    uint32_t n;
    LNV_REQUIRE(film_open_(&m) && film_software_(&m, want));
    gpu = fk_gpu_(m.ctx);
    LNV_REQUIRE(gpu != NULL && back_open_(&b, gpu, want[0]));
    memset(&h, 0, sizeof(h));
    LNV_REQUIRE(SUCCEEDED(ID3D11Device_QueryInterface(lnv_gpu_d3d11_device(gpu), &mt_id, (void **)&h.mt)));
    fk_leaving_open_(&l, 0u);
    fk_begin_(FK_MS(2000));
    g_fk_.leaving = &l;
    memset(&z, 0, sizeof(z));
    z.dec = fk_gpu_decoder_(&m, gpu);
    LNV_REQUIRE(z.dec != NULL);
    LNV_CHECK_OK(lnv_media_video_decoder_read_frame(z.dec, &f));
    g_fk_.no_textures = true;
    LNV_REQUIRE(lnv_thread_create(lnv_context_allocator(m.ctx), fk_host_, &h, "host", &th[0]) == LNV_OK);
    while (fk_get_(&h.has) == 0u) lnv_sleep_ns(FK_MS(1));
    memset(&c, 0, sizeof(c));
    c.b = &b;
    c.f = f;
    c.want = want[0];
    LNV_REQUIRE(lnv_thread_create(lnv_context_allocator(m.ctx), fk_copy_, &c, "copy", &th[1]) == LNV_OK);
    t = lnv_time_now_ns();
    while (InterlockedCompareExchange(&l.refcount, 0, 0) != 3 && fk_ms_since_(t) < 2000.0) lnv_sleep_ns(FK_MS(1));
    LNV_CHECK_EQ_INT(InterlockedCompareExchange(&l.refcount, 0, 0), 3);
    LNV_REQUIRE(lnv_thread_create(lnv_context_allocator(m.ctx), fk_close_, &z, "close", &th[2]) == LNV_OK);
    t = lnv_time_now_ns();
    while (fk_get_(&z.closed) == 0u && fk_ms_since_(t) < 1000.0) lnv_sleep_ns(FK_MS(1));
    LNV_CHECK_EQ_U64(fk_get_(&z.closed), 0u);
    fk_set_(&h.leaves, 1u);
    for (n = 0u; n < 3u; ++n) lnv_thread_join(th[n]);
    LNV_CHECK_EQ_U64(fk_get_(&h.had_enough), 0u);
    LNV_CHECK(c.same);
    LNV_CHECK_EQ_INT(l.refcount, 1);
    lnv_media_video_frame_release(f);
    LNV_CHECK_EQ_INT(l.refcount, 1);
    fk_end_();
    for (n = 0u; n < FK_PICTURES; ++n) lnv_media_video_frame_release(want[n]);
    ID3D10Multithread_Release(h.mt);
    back_close_(&b);
    lnv_gpu_device_destroy(gpu);
    film_close_(&m);
#endif
}

/* There was no memory to move a picture, and to release the reader takes so long that the pictures give up their places. The
 * reader is done before the thread that lets go of them is: the decoder waits for that, too. */
static void test_media_mf_pictures_let_go_slowly(void)
{
#if !defined(LNV_HAS_GPU)
    printf("  [skip] no GPU module\n");
#else
    static Film_ m;
    LnvMediaVideoFrame *f[3];
    LnvMediaVideoDecoder *dec;
    LnvGpuDevice *gpu;
    Leaving_ l;
    uint32_t n;
    LNV_REQUIRE(film_open_(&m));
    gpu = fk_gpu_(m.ctx);
    LNV_REQUIRE(gpu != NULL);
    fk_leaving_open_(&l, 1500u);
    fk_begin_(FK_MS(2000));
    g_fk_.leaving = &l;
    dec = fk_gpu_decoder_(&m, gpu);
    LNV_REQUIRE(dec != NULL);
    for (n = 0u; n < 3u; ++n) LNV_CHECK_OK(lnv_media_video_decoder_read_frame(dec, &f[n]));
    g_fk_.no_textures = true;
    g_fk_.release_ms = 1400u;
    lnv_media_video_decoder_destroy(dec);
    LNV_CHECK_EQ_U64(fk_get_(&l.in), 1u);
    LNV_CHECK_EQ_U64(fk_get_(&l.out), 1u);
    while (fk_get_(&l.out) == 0u) lnv_sleep_ns(FK_MS(1));
    for (n = 0u; n < 3u; ++n) lnv_media_video_frame_release(f[n]);
    fk_end_();
    lnv_gpu_device_destroy(gpu);
    film_close_(&m);
#endif
}

/* The memory of pictures that were copied and are gone is given back, soon if no more of it is needed. */
static void test_media_mf_pictures_give_memory_back(void)
{
#if !defined(LNV_HAS_GPU)
    printf("  [skip] no GPU module\n");
#else
    static Film_ m;
    LnvMediaVideoFrame *f[24], *more = NULL;
    LnvMediaVideoDecoder *dec;
    LnvGpuDevice *gpu;
    uint32_t n, k;
    LNV_REQUIRE(film_open_(&m));
    gpu = fk_gpu_(m.ctx);
    LNV_REQUIRE(gpu != NULL);
    for (k = 0u; k < 2u; ++k) { /* still in use, or not needed for a while */
        fk_begin_(FK_MS(2000));
        fk_count_copies_();
        g_fk_.places = 24u;
        g_fk_.track = true;
        if (k == 1u) g_fk_.spare_ns = 1;
        dec = fk_gpu_decoder_(&m, gpu);
        LNV_REQUIRE(dec != NULL);
        for (n = 0u; n < 24u; ++n) LNV_CHECK_OK(lnv_media_video_decoder_read_frame(dec, &f[n]));
        LNV_CHECK_EQ_U64(fk_alive_(), 18u);
        for (n = 2u; n < 24u; ++n) lnv_media_video_frame_release(f[n]); /* the first two have been moved, too */
        LNV_CHECK_EQ_U64(fk_alive_(), 18u); /* until the decoder is called: this thread might not wait for the device */
        if (k == 0u) lnv_media_mf_video_tidy_(dec);
        else LNV_CHECK_OK(lnv_media_video_decoder_read_frame(dec, &more));
        LNV_CHECK_EQ_U64(fk_alive_(), k == 0u ? 2u + 4u : 2u);
        lnv_media_video_frame_release(more);
        more = NULL;
        lnv_media_video_decoder_destroy(dec);
        for (n = 0u; n < 2u; ++n) { /* nobody needs the textures any more, so each goes with its picture */
            LNV_CHECK_EQ_U64(fk_alive_(), 2u - n);
            lnv_media_video_frame_release(f[n]);
        }
        LNV_CHECK_EQ_U64(fk_alive_(), 0u);
        fk_untrack_();
        fk_end_();
    }
    for (k = 0u; k < 2u; ++k) { /* a texture that was made for a picture which was released meanwhile: the same */
        fk_begin_(FK_MS(2000));
        fk_count_copies_();
        g_fk_.places = 24u;
        g_fk_.track = true;
        if (k == 1u) g_fk_.spare_ns = 1;
        dec = fk_gpu_decoder_(&m, gpu);
        LNV_REQUIRE(dec != NULL);
        for (n = 0u; n < 6u; ++n) LNV_CHECK_OK(lnv_media_video_decoder_read_frame(dec, &f[n]));
        g_fk_.victim = f[0];
        LNV_CHECK_OK(lnv_media_video_decoder_read_frame(dec, &f[0]));
        LNV_CHECK_EQ_U64(fk_get_(&g_fk_.textures), 1u);
        lnv_sleep_ns(FK_MS(1));
        lnv_media_mf_video_tidy_(dec);
        LNV_CHECK_EQ_U64(fk_alive_(), k == 0u ? 1u : 0u);
        for (n = 0u; n < 6u; ++n) lnv_media_video_frame_release(f[n]);
        LNV_CHECK_EQ_U64(fk_alive_(), k == 0u ? 1u : 0u);
        lnv_media_video_decoder_destroy(dec); /* with no picture left that could need it */
        LNV_CHECK_EQ_U64(fk_alive_(), 0u);
        fk_untrack_();
        fk_end_();
    }
    { /* a player with a long queue has shown everything, and has nothing to decode */
        LnvMediaPlayerDesc pd = lnv_media_player_desc_default();
        LnvMediaPlayer *p = NULL;
        LnvMediaPresentedFrame pf;
        LnvMediaPlayerEvent ev;
        bool ended = false;
        int64_t t = lnv_time_now_ns();
        fk_begin_(FK_MS(2000));
        fk_count_copies_();
        g_fk_.places = 24u;
        g_fk_.track = true;
        g_fk_.spare_ns = FK_MS(200);
        pd.gpu = gpu;
        pd.video_frame_queue_count = 16u;
        LNV_CHECK_OK(lnv_media_player_create(m.ctx, &pd, &p));
        LNV_REQUIRE(p != NULL);
        LNV_CHECK_OK(lnv_media_player_open(p, m.src));
        while (fk_get_(&g_fk_.textures) < 4u && fk_ms_since_(t) < 30000.0) lnv_sleep_ns(FK_MS(1)); /* it fills the queue */
        LNV_CHECK(fk_get_(&g_fk_.textures) >= 4u);
        LNV_CHECK_OK(lnv_media_player_play(p));
        t = lnv_time_now_ns();
        while (!ended && fk_ms_since_(t) < 30000.0) {
            LNV_REQUIRE(lnv_gpu_begin_frame(gpu, NULL) == LNV_OK);
            LNV_CHECK_OK(lnv_media_player_acquire_frame(p, 0, &pf));
            LNV_CHECK_OK(lnv_gpu_end_frame(gpu));
            while (lnv_media_player_poll_event(p, &ev)) if (ev.type == LNV_MEDIA_EVENT_ENDED) ended = true;
            lnv_sleep_ns(FK_MS(2));
        }
        LNV_CHECK(ended);
        t = lnv_time_now_ns();
        while (fk_alive_() > 1u && fk_ms_since_(t) < 10000.0) lnv_sleep_ns(FK_MS(5)); /* the last picture stays */
        printf("  %u textures, %u of them left %.0f ms after the end\n", fk_get_(&g_fk_.textures), fk_alive_(), fk_ms_since_(t));
        LNV_CHECK(fk_alive_() <= 1u);
        lnv_media_player_destroy(p);
        fk_untrack_();
        fk_end_();
    }
    lnv_gpu_device_destroy(gpu);
    film_close_(&m);
#endif
}

/* The decoder has fewer places than it says, and there is no memory to move the pictures that the application holds. Whether
 * the reader still answers or not, it can be released: that does not wait for ever for a place. */
static void test_media_mf_pictures_no_way_out(void)
{
#if !defined(LNV_HAS_GPU)
    printf("  [skip] no GPU module\n");
#else
    static Film_ m;
    LnvMediaVideoFrame *f[24];
    LnvMediaVideoDecoder *dec;
    LnvGpuDevice *gpu;
    uint32_t steals, n, more = 0u;
    LNV_REQUIRE(film_open_(&m));
    gpu = fk_gpu_(m.ctx);
    LNV_REQUIRE(gpu != NULL);
    for (steals = 1u; steals <= 5u; ++steals) {
        uint32_t none = 0u, other = 0u;
        double closed;
        int64_t t = lnv_time_now_ns();
        fk_begin_(FK_MS(300));
        g_fk_.steals = steals;
        g_fk_.steals_after = 6u; /* those that the application gets */
        g_fk_.places = 24u;
        g_fk_.no_textures = true;
        dec = fk_gpu_decoder_(&m, gpu);
        LNV_REQUIRE(dec != NULL);
        memset(f, 0, sizeof(f));
        for (n = 0u; n < 24u && fk_ms_since_(t) < 10000.0; ++n) { /* a busy computer needs a new reader for each */
            const int64_t begin = lnv_time_now_ns();
            const LnvResult r = lnv_media_video_decoder_read_frame(dec, &f[n]);
            LNV_CHECK(fk_ms_since_(begin) < 30000.0);
            LNV_CHECK((r == LNV_OK) == (f[n] != NULL));
            if (r == LNV_ERR_OUT_OF_MEMORY) none++;
            else if (r != LNV_OK) other++;
        }
        t = lnv_time_now_ns();
        lnv_media_video_decoder_destroy(dec);
        closed = fk_ms_since_(t);
        LNV_CHECK(closed < 5000.0);
        printf("  %u taken: %u times no memory, %u other errors, %u readers, closed in %.0f ms\n", steals, none, other,
               fk_get_(&g_fk_.opened), closed);
        if (fk_get_(&g_fk_.opened) > 1u) more++;
        for (n = 0u; n < 24u; ++n) lnv_media_video_frame_release(f[n]);
        fk_end_();
    }
    LNV_CHECK(more > 0u); /* or this test tests nothing */
    lnv_gpu_device_destroy(gpu);
    film_close_(&m);
#endif
}

/* There is no memory for a copy: that is an error, and no picture is shown for another. */
static void test_media_mf_pictures_no_memory(void)
{
#if !defined(LNV_HAS_GPU)
    printf("  [skip] no GPU module\n");
#else
    static Film_ m;
    static LnvMediaVideoFrame *want[FK_PICTURES];
    LnvMediaVideoFrame *f[6], *more = NULL;
    LnvMediaVideoDecoder *dec;
    LnvMediaVideoDecodeInfo di;
    LnvGpuDevice *gpu;
    Back_ b;
    uint32_t n, k;
    LNV_REQUIRE(film_open_(&m) && film_software_(&m, want));
    gpu = fk_gpu_(m.ctx);
    LNV_REQUIRE(gpu != NULL && back_open_(&b, gpu, want[0]));
    for (k = 0u; k < 12u; ++k) { /* the decoder still works on when it is closed: not every time. The last time the device is lost */
        const int failed = lnv_test_current_failed();
        uint32_t wrong = 0u;
        int64_t t;
        fk_begin_(FK_MS(2000));
        dec = fk_gpu_decoder_(&m, gpu);
        LNV_REQUIRE(dec != NULL);
        LNV_CHECK_OK(lnv_media_video_decoder_info(dec, &di));
        for (n = 0u; n < 6u; ++n) LNV_CHECK_OK(lnv_media_video_decoder_read_frame(dec, &f[n]));
        if (di.hardware_active && fk_get_(&g_fk_.textures) == 0u) {
            g_fk_.no_textures = true;
            LNV_CHECK_EQ_INT(lnv_media_video_decoder_read_frame(dec, &more), LNV_ERR_OUT_OF_MEMORY);
            LNV_CHECK(more == NULL);
            g_fk_.no_textures = false;
            LNV_CHECK_OK(lnv_media_video_decoder_read_frame(dec, &more));
            LNV_CHECK(back_same_(&b, more, want[7]));
            lnv_media_video_frame_release(more);
            more = NULL;
            g_fk_.no_textures = true;
            if (k == 11u) {
                lnv_media_video_frame_release(f[5]); /* one place is free, so the reader is the first to fail */
                g_fk_.reason = DXGI_ERROR_DEVICE_HUNG;
                g_fk_.bad_reads = 1u;
                LNV_CHECK_EQ_INT(lnv_media_video_decoder_read_frame(dec, &more), LNV_ERR_DEVICE_LOST);
                LNV_CHECK(more == NULL);
                f[5] = NULL;
            }
        }
        t = lnv_time_now_ns();
        lnv_media_video_decoder_destroy(dec);
        LNV_CHECK(fk_ms_since_(t) < 5000.0);
        for (n = 0u; n < 6u; ++n) {
            if (f[n] != NULL && !back_same_(&b, f[n], want[n])) wrong++;
            lnv_media_video_frame_release(f[n]);
        }
        LNV_CHECK_EQ_U64(wrong, 0u);
        fk_end_();
        if (lnv_test_current_failed() != failed) printf("  in round %u\n", k);
    }
    for (n = 0u; n < FK_PICTURES; ++n) lnv_media_video_frame_release(want[n]);
    back_close_(&b);
    lnv_gpu_device_destroy(gpu);
    film_close_(&m);
#endif
}

/* One thread decodes, another one looks at the pictures and releases them, while the first one moves them. A host may hold the
 * lock of its device while it does so. */
#if defined(LNV_HAS_GPU)
#define FK_WORK 12u
typedef struct Work_ {
    LnvMediaVideoDecoder *dec;
    Film_                *m;
    LnvMutex              mtx;
    LnvCondVar            cv;
    LnvMediaVideoFrame   *q[FK_WORK];
    uint32_t              shows[FK_WORK], head, count, total;
    bool                  done;
} Work_;

static void fk_work_(void *user)
{
    Work_ *w = (Work_ *)user;
    uint32_t n;
    for (n = 0u; n < w->total; ++n) {
        LnvMediaVideoFrame *f = NULL;
        if (n > 0u && n % FK_PICTURES == 0u) LNV_CHECK_OK(lnv_media_video_decoder_seek(w->dec, w->m->pts[0], LNV_MEDIA_SEEK_FAST, NULL));
        LNV_CHECK_OK(lnv_media_video_decoder_read_frame(w->dec, &f));
        if (f == NULL) break;
        lnv_mutex_lock(&w->mtx);
        while (w->count == FK_WORK) lnv_cond_wait(&w->cv, &w->mtx);
        w->q[(w->head + w->count) % FK_WORK] = f;
        w->shows[(w->head + w->count++) % FK_WORK] = n % FK_PICTURES;
        lnv_cond_broadcast(&w->cv);
        lnv_mutex_unlock(&w->mtx);
    }
    lnv_mutex_lock(&w->mtx);
    w->done = true;
    lnv_cond_broadcast(&w->cv);
    lnv_mutex_unlock(&w->mtx);
}
#endif

static void test_media_mf_pictures_threads(void)
{
#if !defined(LNV_HAS_GPU)
    printf("  [skip] no GPU module\n");
#else
    static Film_ m;
    static LnvMediaVideoFrame *want[FK_PICTURES];
    static Work_ w;
    LnvThread *th = NULL;
    LnvGpuDevice *gpu;
    Back_ b;
    static const GUID mt_id = {0x9b7e4e00, 0x342c, 0x4106, {0xa1, 0x9f, 0x4f, 0x27, 0x04, 0xf6, 0x89, 0xf0}};
    ID3D10Multithread *mt = NULL;
    uint32_t n, seen = 0u, wrong = 0u;
    LNV_REQUIRE(film_open_(&m) && film_software_(&m, want));
    gpu = fk_gpu_(m.ctx);
    LNV_REQUIRE(gpu != NULL && back_open_(&b, gpu, want[0]));
    LNV_REQUIRE(SUCCEEDED(ID3D11Device_QueryInterface(lnv_gpu_d3d11_device(gpu), &mt_id, (void **)&mt)));
    fk_begin_(FK_MS(2000));
    memset(&w, 0, sizeof(w));
    w.dec = fk_gpu_decoder_(&m, gpu);
    LNV_REQUIRE(w.dec != NULL);
    w.dec->gpu = NULL; /* as the player does: its worker decodes */
    w.m = &m;
    w.total = 20u * FK_PICTURES;
    LNV_REQUIRE(lnv_mutex_init(&w.mtx) == LNV_OK && lnv_cond_init(&w.cv) == LNV_OK);
    LNV_REQUIRE(lnv_thread_create(lnv_context_allocator(m.ctx), fk_work_, &w, "decode", &th) == LNV_OK);
    for (;;) {
        LnvMediaVideoFrame *f;
        uint32_t i, shows;
        bool full;
        lnv_mutex_lock(&w.mtx);
        full = seen % 4u == 0u; /* then it moves pictures for certain while this one has the device */
        while (w.count < (full ? FK_WORK : 1u) && !w.done) lnv_cond_wait(&w.cv, &w.mtx);
        if (w.count == 0u) {
            lnv_mutex_unlock(&w.mtx);
            break;
        }
        i = seen % 3u == 0u ? w.count - 1u : 0u; /* sometimes the newest one: it does not leave in the order it came */
        f = w.q[(w.head + i) % FK_WORK];
        shows = w.shows[(w.head + i) % FK_WORK];
        for (; i > 0u; --i) {
            w.q[(w.head + i) % FK_WORK] = w.q[(w.head + i - 1u) % FK_WORK];
            w.shows[(w.head + i) % FK_WORK] = w.shows[(w.head + i - 1u) % FK_WORK];
        }
        w.head = (w.head + 1u) % FK_WORK;
        w.count--;
        lnv_cond_broadcast(&w.cv);
        lnv_mutex_unlock(&w.mtx);
        ID3D10Multithread_Enter(mt);
        if (full) lnv_sleep_ns(FK_MS(1)); /* the other thread gets as far as it can without the device */
        if (!back_same_(&b, f, want[shows])) wrong++;
        ID3D10Multithread_Leave(mt);
        lnv_media_video_frame_release(f);
        seen++;
    }
    lnv_thread_join(th);
    LNV_CHECK_EQ_U64(seen, w.total);
    LNV_CHECK_EQ_U64(wrong, 0u);
    lnv_cond_destroy(&w.cv);
    lnv_mutex_destroy(&w.mtx);
    w.dec->gpu = gpu;
    lnv_media_video_decoder_destroy(w.dec);
    fk_end_();
    for (n = 0u; n < FK_PICTURES; ++n) lnv_media_video_frame_release(want[n]);
    ID3D10Multithread_Release(mt);
    back_close_(&b);
    lnv_gpu_device_destroy(gpu);
    film_close_(&m);
#endif
}

#if defined(LNV_HAS_GPU)
/* Draws pictures, and gives what is on the screen then. */
typedef struct Screen_ {
    LnvGpuDevice *gpu;
    LnvRender2D  *r2d;
    LnvGpuTexture target, y, uv;
    LnvGpuBuffer  back;
    uint32_t      w, h, pitch;
} Screen_;

static bool screen_open_(Screen_ *s, LnvGpuDevice *gpu, uint32_t w, uint32_t h)
{
    LnvGpuTextureDesc td;
    LnvGpuBufferDesc bd;
    memset(s, 0, sizeof(*s));
    memset(&td, 0, sizeof(td));
    memset(&bd, 0, sizeof(bd));
    s->gpu = gpu;
    s->w = w;
    s->h = h;
    s->pitch = (w * 4u + LNV_GPU_COPY_PITCH_ALIGNMENT - 1u) / LNV_GPU_COPY_PITCH_ALIGNMENT * LNV_GPU_COPY_PITCH_ALIGNMENT;
    td.size = (uint32_t)sizeof(td);
    td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    td.width = w;
    td.height = h;
    td.mip_levels = 1u;
    td.sample_count = 1u;
    td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_COPY_SRC;
    bd.size = (uint32_t)sizeof(bd);
    bd.byte_size = (uint64_t)s->pitch * h;
    bd.usage = LNV_GPU_BUFFER_COPY_DST;
    bd.memory = LNV_GPU_MEMORY_READBACK;
    if (lnv_render2d_create(gpu, NULL, &s->r2d) != LNV_OK || lnv_gpu_texture_create(gpu, &td, NULL, &s->target) != LNV_OK ||
        lnv_gpu_buffer_create(gpu, &bd, NULL, &s->back) != LNV_OK) return false;
    td.format = LNV_GPU_FORMAT_R8_UNORM;
    td.usage = LNV_GPU_TEXTURE_SAMPLED | LNV_GPU_TEXTURE_COPY_DST;
    if (lnv_gpu_texture_create(gpu, &td, NULL, &s->y) != LNV_OK) return false;
    td.format = LNV_GPU_FORMAT_RG8_UNORM;
    td.width = w / 2u;
    td.height = h / 2u;
    return lnv_gpu_texture_create(gpu, &td, NULL, &s->uv) == LNV_OK;
}

static void screen_close_(Screen_ *s)
{
    lnv_gpu_buffer_destroy(s->gpu, s->back);
    lnv_gpu_texture_destroy(s->gpu, s->uv);
    lnv_gpu_texture_destroy(s->gpu, s->y);
    lnv_gpu_texture_destroy(s->gpu, s->target);
    lnv_render2d_destroy(s->r2d);
}

/* In an open frame, which it ends. */
static void screen_draw_(Screen_ *s, const LnvGpuYuvFrame *yf, uint8_t *out)
{
    LnvRender2DTarget t;
    LnvGpuCommandBuffer *cmd = NULL;
    LnvGpuTextureRegion reg;
    LnvCanvas *cv = NULL;
    memset(&t, 0, sizeof(t));
    memset(&reg, 0, sizeof(reg));
    t.size = (uint32_t)sizeof(t);
    t.texture = s->target;
    t.load = LNV_GPU_LOAD_CLEAR;
    t.clear_color = lnv_color8(200u, 0u, 0u, 255u);
    t.content_scale = 1.0f;
    reg.width = s->w;
    reg.height = s->h;
    LNV_REQUIRE(lnv_render2d_begin(s->r2d, &t, &cv) == LNV_OK);
    lnv_canvas_draw_yuv(cv, yf, lnv_rect(0.0f, 0.0f, (float)s->w, (float)s->h), lnv_color8(255u, 255u, 255u, 255u), LNV_CANVAS_SAMPLING_NEAREST);
    LNV_CHECK_OK(lnv_render2d_end(s->r2d, cv, NULL));
    LNV_REQUIRE(lnv_gpu_acquire_command_buffer(s->gpu, &cmd) == LNV_OK);
    lnv_gpu_cmd_copy_texture_to_buffer(cmd, s->target, &reg, s->back, 0u, s->pitch);
    LNV_CHECK_OK(lnv_gpu_submit(s->gpu, cmd));
    LNV_CHECK_OK(lnv_gpu_end_frame(s->gpu));
    LNV_CHECK_OK(lnv_gpu_wait_idle(s->gpu));
    LNV_CHECK_OK(lnv_gpu_buffer_read(s->gpu, s->back, 0u, out, (uint64_t)s->pitch * s->h));
}

static void screen_draw_cpu_(Screen_ *s, const LnvMediaVideoFrame *f, uint8_t *out)
{
    LnvMediaVideoFrameInfo fi;
    LnvMediaVideoCpuPlanes p;
    LnvGpuYuvFrame yf;
    LnvGpuTextureRegion reg;
    LNV_REQUIRE(lnv_media_video_frame_info(f, &fi) == LNV_OK && lnv_media_video_frame_cpu_planes(f, &p) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_begin_frame(s->gpu, NULL) == LNV_OK);
    memset(&reg, 0, sizeof(reg));
    reg.width = s->w;
    reg.height = s->h;
    LNV_CHECK_OK(lnv_gpu_texture_update(s->gpu, s->y, &reg, p.data[0], p.row_pitch[0]));
    reg.width = s->w / 2u;
    reg.height = s->h / 2u;
    LNV_CHECK_OK(lnv_gpu_texture_update(s->gpu, s->uv, &reg, p.data[1], p.row_pitch[1]));
    memset(&yf, 0, sizeof(yf));
    yf.size = (uint32_t)sizeof(yf);
    yf.planes[0] = s->y;
    yf.planes[1] = s->uv;
    yf.plane_count = 2u;
    yf.layout = LNV_YUV_LAYOUT_NV12;
    yf.color_space = fi.color_space;
    yf.width = fi.width;
    yf.height = fi.height;
    screen_draw_(s, &yf, out);
}
#endif

/* What the player shows is the picture of that time, with a short queue and with a long one, also after jumps. */
static void test_media_mf_pictures_player(void)
{
#if !defined(LNV_HAS_GPU)
    printf("  [skip] no GPU module\n");
#else
    static const uint32_t queue[] = {0u, 16u};
    static Film_ m;
    static LnvMediaVideoFrame *want[FK_PICTURES];
    static uint8_t *drawn[FK_PICTURES];
    LnvGpuDevice *gpu;
    Screen_ sc;
    uint8_t *now;
    size_t bytes;
    uint32_t n, i;
    LNV_REQUIRE(film_open_sized_(&m, 72u) && film_software_(&m, want));
    gpu = fk_gpu_(m.ctx);
    LNV_REQUIRE(gpu != NULL && screen_open_(&sc, gpu, 128u, 72u));
    bytes = (size_t)sc.pitch * sc.h;
    now = (uint8_t *)malloc(bytes);
    LNV_REQUIRE(now != NULL);
    for (n = 0u; n < FK_PICTURES; ++n) {
        drawn[n] = (uint8_t *)malloc(bytes);
        LNV_REQUIRE(drawn[n] != NULL);
        screen_draw_cpu_(&sc, want[n], drawn[n]);
        LNV_CHECK(n == 0u || memcmp(drawn[n], drawn[n - 1u], bytes) != 0);
    }
    for (i = 0u; i < 2u; ++i) {
        LnvMediaPlayerDesc pd = lnv_media_player_desc_default();
        LnvMediaPlayer *p = NULL;
        uint32_t shown = 0u, wrong = 0u, zero_copy = 0u, jumps = 0u, errors = 0u;
        const int64_t begin = lnv_time_now_ns();
        pd.gpu = gpu;
        pd.video_frame_queue_count = queue[i];
        fk_begin_(FK_MS(2000));
        fk_count_copies_();
        g_fk_.places = 24u;
        LNV_CHECK_OK(lnv_media_player_create(m.ctx, &pd, &p));
        LNV_REQUIRE(p != NULL);
        LNV_CHECK_OK(lnv_media_player_open(p, m.src));
        LNV_CHECK_OK(lnv_media_player_play(p));
        while (shown < 60u && lnv_time_now_ns() - begin < FK_MS(40000)) {
            LnvMediaPlayerEvent ev;
            LnvMediaPresentedFrame pf;
            while (lnv_media_player_poll_event(p, &ev)) {
                if (ev.type == LNV_MEDIA_EVENT_ERROR) errors++;
                if (ev.type != LNV_MEDIA_EVENT_ENDED) continue; /* a busy computer leaves so many out */
                LNV_CHECK_OK(lnv_media_player_seek(p, 0, LNV_MEDIA_SEEK_EXACT));
                LNV_CHECK_OK(lnv_media_player_play(p));
            }
            memset(&pf, 0, sizeof(pf));
            LNV_REQUIRE(lnv_gpu_begin_frame(gpu, NULL) == LNV_OK);
            LNV_CHECK_OK(lnv_media_player_acquire_frame(p, 0, &pf));
            for (n = 0u; n < FK_PICTURES && m.pts[n] != pf.pts_ns; ++n) {}
            LNV_CHECK(!pf.has_frame || n < FK_PICTURES);
            if (!pf.has_frame || !pf.changed || n == FK_PICTURES) {
                LNV_CHECK_OK(lnv_gpu_end_frame(gpu));
                lnv_sleep_ns(FK_MS(2));
                continue;
            }
            if (pf.zero_copy) zero_copy++;
            screen_draw_(&sc, &pf.yuv, now);
            if (memcmp(now, drawn[n], bytes) != 0) wrong++;
            shown++;
            if (shown % 12u == 0u) { /* before the end comes */
                LNV_CHECK_OK(lnv_media_player_seek(p, m.pts[jumps++ % 2u == 0u ? 3u : 0u], LNV_MEDIA_SEEK_EXACT));
            }
        }
        printf("  queue %u: %u pictures, %u wrong, %u without the CPU, %u textures for copies\n", queue[i], shown, wrong, zero_copy,
               fk_get_(&g_fk_.textures));
        LNV_CHECK(queue[i] != 0u || fk_get_(&g_fk_.opened) > 1u || fk_get_(&g_fk_.textures) <= 2u); /* as most players are: only jumps may need a copy */
        lnv_media_player_destroy(p);
        fk_end_();
        LNV_CHECK_EQ_U64(shown, 60u);
        LNV_CHECK_EQ_U64(wrong, 0u);
        LNV_CHECK_EQ_U64(errors, 0u);
    }
    for (n = 0u; n < FK_PICTURES; ++n) {
        free(drawn[n]);
        lnv_media_video_frame_release(want[n]);
    }
    free(now);
    screen_close_(&sc);
    lnv_gpu_device_destroy(gpu);
    film_close_(&m);
#endif
}

/* The application holds pictures while the device is lost, the decoder is closed and the device recovers. They are of no use
 * any more, but can be asked about and released, and then nothing holds the old device. */
static void test_media_mf_pictures_device_lost(void)
{
#if !defined(LNV_HAS_GPU)
    printf("  [skip] no GPU module\n");
#else
    static Film_ m;
    static LnvMediaVideoFrame *want[FK_PICTURES];
    LnvMediaVideoFrame *f[9], *more = NULL;
    LnvMediaVideoDecoder *dec;
    LnvMediaVideoFrameInfo fi;
    LnvGpuDevice *gpu;
    ID3D11Device *old;
    ID3D11Texture2D *dst;
    Back_ b;
    uint32_t n;
    ULONG left;
    int64_t t;
    LNV_REQUIRE(film_open_(&m) && film_software_(&m, want));
    gpu = fk_gpu_(m.ctx);
    LNV_REQUIRE(gpu != NULL && back_open_(&b, gpu, want[0]));
    fk_begin_(FK_MS(2000));
    dec = fk_gpu_decoder_(&m, gpu);
    LNV_REQUIRE(dec != NULL);
    for (n = 0u; n < 9u; ++n) LNV_CHECK_OK(lnv_media_video_decoder_read_frame(dec, &f[n]));
    for (n = 0u; n < 9u; ++n) LNV_CHECK(back_same_(&b, f[n], want[n]));
    old = lnv_gpu_d3d11_device(gpu);
    ID3D11Device_AddRef(old);
    dst = b.mid;
    LNV_CHECK_OK(lnv_gpu_device_simulate_loss(gpu));
    LNV_CHECK_EQ_INT(lnv_media_video_decoder_read_frame(dec, &more), LNV_ERR_DEVICE_LOST);
    LNV_CHECK(more == NULL);
    for (n = 0u; n < 9u; ++n) LNV_CHECK_EQ_INT(lnv_media_mf_frame_copy_d3d11_(f[n], gpu, dst), LNV_ERR_DEVICE_LOST);
    t = lnv_time_now_ns();
    lnv_media_video_decoder_destroy(dec);
    LNV_CHECK(fk_ms_since_(t) < 5000.0);
    fk_end_();
    back_close_(&b);
    LNV_CHECK_OK(lnv_gpu_device_recover(gpu));
    LNV_REQUIRE(back_open_(&b, gpu, want[0]));
    for (n = 0u; n < 9u; ++n) {
        LNV_CHECK_EQ_INT(lnv_media_mf_frame_copy_d3d11_(f[n], gpu, b.mid), LNV_ERR_DEVICE_LOST); /* not of this device */
        LNV_CHECK(lnv_media_video_frame_info(f[n], &fi) == LNV_OK && fi.pts_ns == m.pts[n]);
        lnv_media_video_frame_release(f[n]);
    }
    left = ID3D11Device_Release(old);
    LNV_CHECK_EQ_U64(left, 0u);
    for (n = 0u; n < FK_PICTURES; ++n) lnv_media_video_frame_release(want[n]);
    back_close_(&b);
    lnv_gpu_device_destroy(gpu);
    film_close_(&m);
#endif
}

/* ==== The real one =========================================================================== */

typedef struct Apartment_ {
    Film_ *m;
    bool   sta, ok;
} Apartment_;

static void fk_apartment_thread_(void *user)
{
    Apartment_ *a = (Apartment_ *)user;
    LnvMediaVideoDecoder *dec;
    uint32_t n;
    bool ok = !a->sta || SUCCEEDED(CoInitializeEx(NULL, COINIT_APARTMENTTHREADED));
    dec = fk_decoder_(a->m);
    if (dec != NULL) {
        for (n = 0u; n < 5u; ++n) ok = fk_next_is_(a->m, dec, n) && ok;
        for (n = 0u; n < 20u; ++n) {
            const uint32_t to = n * 7u % FK_PICTURES;
            ok = lnv_media_video_decoder_seek(dec, a->m->pts[to], LNV_MEDIA_SEEK_EXACT, NULL) == LNV_OK && ok;
            ok = fk_next_is_(a->m, dec, to) && ok;
        }
        lnv_media_video_decoder_destroy(dec);
    } else {
        ok = false;
    }
    if (a->sta) CoUninitialize();
    a->ok = ok;
}

/* On threads of either kind of COM: the answers come from others, and nothing here handles messages meanwhile. */
static void test_media_mf_apartments(void)
{
    static Film_ m;
    uint32_t i;
    LNV_REQUIRE(film_open_(&m));
    for (i = 0u; i < 2u; ++i) {
        Apartment_ a = {NULL, false, false};
        LnvThread *th = NULL;
        a.m = &m;
        a.sta = i == 0u;
        LNV_CHECK_OK(lnv_thread_create(NULL, fk_apartment_thread_, &a, "apartment", &th));
        lnv_thread_join(th);
        LNV_CHECK(a.ok);
    }
    film_close_(&m);
}

/* The decoder looks after itself every 10 ms while it waits, but an answer wakes it at once. */
static void test_media_mf_wakes_at_once(void)
{
    static Film_ m;
    LnvMediaVideoDecoder *dec;
    double best[FK_PICTURES], all = 1e9;
    uint32_t pass, n;
    LNV_REQUIRE(film_open_(&m));
    dec = fk_decoder_(&m);
    LNV_REQUIRE(dec != NULL);
    for (n = 0u; n < FK_PICTURES; ++n) best[n] = 1e9;
    for (pass = 0u; pass < 60u && all >= 5.0 * FK_PICTURES; ++pass) { /* the computer may have other things to do: the best of each */
        for (n = 0u, all = 0.0; n < FK_PICTURES; ++n) {
            const int64_t t = lnv_time_now_ns();
            LNV_CHECK(fk_next_is_(&m, dec, n));
            if (fk_ms_since_(t) < best[n]) best[n] = fk_ms_since_(t);
            all += best[n];
        }
        LNV_CHECK_OK(lnv_media_video_decoder_seek(dec, m.pts[0], LNV_MEDIA_SEEK_FAST, NULL));
    }
    printf("  %.1f ms for %u pictures\n", all, FK_PICTURES);
    LNV_CHECK(all < 5.0 * FK_PICTURES);
    lnv_media_video_decoder_destroy(dec);
    film_close_(&m);
}

/* [KI-1247] Odd-width/height video on Windows D3D11 DXVA zero-copy must round the NV12 transit
   texture and CopySubresourceRegion box up to even dimensions, keep true odd fi->width/height,
   and draw only the visible odd rectangle without leaking padding row/column. */
static void test_media_mf_odd_dimensions_d3d11_zero_copy(void)
{
#if !defined(LNV_HAS_GPU)
    printf("  [skip] no GPU module\n");
#else
    static const uint32_t dims[3][2] = { { 127u, 71u }, { 128u, 71u }, { 127u, 72u } };
    static Film_ m;
    static LnvMediaVideoFrame *want[FK_PICTURES];
    LnvGpuDevice *gpu;
    Screen_ sc;
    uint8_t *ref_px = NULL, *got_px = NULL;
    size_t bytes;
    uint32_t c, n;

    LNV_REQUIRE(film_open_sized_(&m, 72u) && film_software_(&m, want));
    gpu = fk_gpu_(m.ctx);
    LNV_REQUIRE(gpu != NULL && screen_open_(&sc, gpu, 128u, 72u));
    bytes = (size_t)sc.pitch * sc.h;
    ref_px = (uint8_t *)malloc(bytes);
    got_px = (uint8_t *)malloc(bytes);
    LNV_REQUIRE(ref_px != NULL && got_px != NULL);
    screen_draw_cpu_(&sc, want[0], ref_px);

    for (c = 0u; c < 3u; ++c) {
        const uint32_t w = dims[c][0], h = dims[c][1];
        LnvMediaPlayerDesc pd = lnv_media_player_desc_default();
        LnvMediaPlayer *p = NULL;
        LnvMediaPresentedFrame pf;
        LnvGpuTextureDesc td;
        LnvRender2DTarget rt;
        LnvGpuCommandBuffer *cmd = NULL;
        LnvGpuTextureRegion reg;
        LnvCanvas *cv = NULL;
        uint32_t y, x, bad_vis = 0u, bad_pad = 0u;

        m.src->video_tracks[0].width = w;
        m.src->video_tracks[0].height = h;
        m.src->video_tracks[0].display_width = w;
        m.src->video_tracks[0].display_height = h;

        pd.gpu = gpu;
        pd.flags = LNV_MEDIA_PLAYER_MANUAL;
        LNV_CHECK_OK(lnv_media_player_create(m.ctx, &pd, &p));
        LNV_REQUIRE(p != NULL);
        LNV_CHECK_OK(lnv_media_player_open(p, m.src));
        LNV_CHECK_OK(lnv_media_player_step_manual(p, 1u, 0u));

        memset(&pf, 0, sizeof(pf));
        LNV_REQUIRE(lnv_gpu_begin_frame(gpu, NULL) == LNV_OK);
        LNV_CHECK_EQ_INT(lnv_media_player_acquire_frame(p, 0, &pf), LNV_OK);
        if (pf.has_frame) {
            LNV_CHECK(pf.zero_copy);
            LNV_CHECK_EQ_INT(pf.yuv.width, w);
            LNV_CHECK_EQ_INT(pf.yuv.height, h);
            LNV_CHECK_EQ_INT(pf.display_width, w);
            LNV_CHECK_EQ_INT(pf.display_height, h);
            LNV_CHECK_OK(lnv_gpu_texture_desc(gpu, pf.yuv.planes[0], &td));
            LNV_CHECK_EQ_INT(td.width, (w + 1u) & ~1u);
            LNV_CHECK_EQ_INT(td.height, (h + 1u) & ~1u);

            /* Draw visible [0, w) x [0, h) onto 128x72 red-cleared target and verify pixel match. */
            memset(&rt, 0, sizeof(rt));
            rt.size = (uint32_t)sizeof(rt);
            rt.texture = sc.target;
            rt.load = LNV_GPU_LOAD_CLEAR;
            rt.clear_color = lnv_color8(200u, 0u, 0u, 255u);
            rt.content_scale = 1.0f;
            LNV_REQUIRE(lnv_render2d_begin(sc.r2d, &rt, &cv) == LNV_OK);
            lnv_canvas_draw_yuv(cv, &pf.yuv, lnv_rect(0.0f, 0.0f, (float)w, (float)h),
                                lnv_color8(255u, 255u, 255u, 255u), LNV_CANVAS_SAMPLING_NEAREST);
            LNV_CHECK_OK(lnv_render2d_end(sc.r2d, cv, NULL));
            memset(&reg, 0, sizeof(reg));
            reg.width = sc.w;
            reg.height = sc.h;
            LNV_REQUIRE(lnv_gpu_acquire_command_buffer(gpu, &cmd) == LNV_OK);
            lnv_gpu_cmd_copy_texture_to_buffer(cmd, sc.target, &reg, sc.back, 0u, sc.pitch);
            LNV_CHECK_OK(lnv_gpu_submit(gpu, cmd));
            LNV_CHECK_OK(lnv_gpu_end_frame(gpu));
            LNV_CHECK_OK(lnv_gpu_wait_idle(gpu));
            LNV_CHECK_OK(lnv_gpu_buffer_read(gpu, sc.back, 0u, got_px, (uint64_t)sc.pitch * sc.h));

            for (y = 0u; y < sc.h; ++y) {
                for (x = 0u; x < sc.w; ++x) {
                    const uint8_t *g = got_px + (size_t)y * sc.pitch + (size_t)x * 4u;
                    const uint8_t *r = ref_px + (size_t)y * sc.pitch + (size_t)x * 4u;
                    if (x < w && y < h) {
                        if (memcmp(g, r, 4u) != 0) bad_vis++;
                    } else {
                        if (g[0] != 200u || g[1] != 0u || g[2] != 0u || g[3] != 255u) bad_pad++;
                    }
                }
            }
            LNV_CHECK_EQ_INT(bad_vis, 0u);
            LNV_CHECK_EQ_INT(bad_pad, 0u);
        } else {
            LNV_CHECK_OK(lnv_gpu_end_frame(gpu));
            LNV_CHECK(pf.has_frame);
        }
        lnv_media_player_destroy(p);
    }

    for (n = 0u; n < FK_PICTURES; ++n) lnv_media_video_frame_release(want[n]);
    free(got_px);
    free(ref_px);
    screen_close_(&sc);
    lnv_gpu_device_destroy(gpu);
    film_close_(&m);
#endif
}

/* KI-2180: when Media Foundation reports MF_SOURCE_READERF_ENDOFSTREAM before the last picture in the
 * container's sample table, reopen a fresh reader and ask once; if the second reader also says EOF, accept it. */
static void test_media_mf_early_eof(void)
{
    static Film_ m;
    LnvMediaVideoDecoder *dec;
    LnvMediaVideoFrame *f = NULL;
    uint32_t n;
    LNV_REQUIRE(film_open_(&m));

    /* 1. Reader #1 gives a spurious ENDOFSTREAM at picture 14 -> reader #2 recovers 14..29, real EOF opens no #3. */
    fk_begin_(FK_MS(2000));
    g_fk_.early_eof_at = 14u;
    g_fk_.early_eof_readers = 1u;
    dec = fk_decoder_(&m);
    LNV_REQUIRE(dec != NULL);
    for (n = 0u; n <= FK_PICTURES; ++n) LNV_CHECK(fk_next_is_(&m, dec, n));
    LNV_CHECK_EQ_U64(fk_get_(&g_fk_.opened), 2u);
    lnv_media_video_decoder_destroy(dec);
    fk_end_();

    /* 2. Persistent early EOF (truncated/corrupt stream at pts[14]): retries ONCE ONLY (opened == 2), then accepts EOF. */
    fk_begin_(FK_MS(2000));
    g_fk_.early_eof_pts_100ns = m.pts[14] / 100LL;
    g_fk_.early_eof_readers = 10u;
    dec = fk_decoder_(&m);
    LNV_REQUIRE(dec != NULL);
    for (n = 0u; n < 14u; ++n) LNV_CHECK(fk_next_is_(&m, dec, n));
    LNV_CHECK_OK(lnv_media_video_decoder_read_frame(dec, &f));
    LNV_CHECK(f == NULL);
    LNV_CHECK_EQ_U64(fk_get_(&g_fk_.opened), 2u);
    /* A second read_frame after confirmed EOF must not reopen a 3rd reader. */
    LNV_CHECK_OK(lnv_media_video_decoder_read_frame(dec, &f));
    LNV_CHECK(f == NULL);
    LNV_CHECK_EQ_U64(fk_get_(&g_fk_.opened), 2u);
    lnv_media_video_decoder_destroy(dec);
    fk_end_();

    /* 3. Spurious ENDOFSTREAM right after a seek (before any frame from the seek): recovers with reader #2. */
    fk_begin_(FK_MS(2000));
    g_fk_.early_eof_at = 1u; /* allow initial shift_known read (frame 0), then inject EOF right after seek */
    g_fk_.early_eof_readers = 1u;
    dec = fk_decoder_(&m);
    LNV_REQUIRE(dec != NULL);
    LNV_CHECK_OK(lnv_media_video_decoder_seek(dec, m.pts[15], LNV_MEDIA_SEEK_EXACT, NULL));
    for (n = 15u; n <= FK_PICTURES; ++n) LNV_CHECK(fk_next_is_(&m, dec, n));
    LNV_CHECK_EQ_U64(fk_get_(&g_fk_.opened), 2u);
    lnv_media_video_decoder_destroy(dec);
    fk_end_();

    film_close_(&m);
}

LNV_TEST_SUITE(media_mf) = {
    {"media.mf.lost_request", test_media_mf_lost_request},
    {"media.mf.no_answer_at_all", test_media_mf_no_answer_at_all},
    {"media.mf.jump_that_fails", test_media_mf_jump_that_fails},
    {"media.mf.short_length", test_media_mf_short_length},
    {"media.mf.refused_jump", test_media_mf_refused_jump},
    {"media.mf.give_up", test_media_mf_give_up},
    {"media.mf.exact_fails_late", test_media_mf_exact_fails_late},
    {"media.mf.second_jump", test_media_mf_second_jump},
    {"media.mf.late_size", test_media_mf_late_size},
    {"media.mf.dead_reader", test_media_mf_dead_reader},
    {"media.mf.device_lost", test_media_mf_device_lost},
    {"media.mf.player", test_media_mf_player},
    {"media.mf.failures", test_media_mf_failures},
    {"media.mf.late_answers", test_media_mf_late_answers},
    {"media.mf.outlives_all", test_media_mf_outlives_all},
    {"media.mf.sound_outlives_all", test_media_mf_sound_outlives_all},
    {"media.mf.modules_stay", test_media_mf_modules_stay},
    {"media.mf.unused_answers", test_media_mf_unused_answers},
    {"media.mf.slow_decoder", test_media_mf_slow_decoder},
    {"media.mf.late_look", test_media_mf_late_look},
    {"media.mf.slow_file", test_media_mf_slow_file},
    {"media.mf.read_error", test_media_mf_read_error},
    {"media.mf.lost_request_d3d11", test_media_mf_lost_request_d3d11},
    {"media.mf.device_reason", test_media_mf_device_reason},
    {"media.mf.pictures_software", test_media_mf_pictures_software},
    {"media.mf.pictures_kept", test_media_mf_pictures_kept},
    {"media.mf.pictures_queue", test_media_mf_pictures_queue},
    {"media.mf.pictures_player", test_media_mf_pictures_player},
    {"media.mf.pictures_device_lost", test_media_mf_pictures_device_lost},
    {"media.mf.pictures_in_the_way", test_media_mf_pictures_in_the_way},
    {"media.mf.pictures_released_meanwhile", test_media_mf_pictures_released_meanwhile},
    {"media.mf.pictures_slow_answer", test_media_mf_pictures_slow_answer},
    {"media.mf.pictures_few_places", test_media_mf_pictures_few_places},
    {"media.mf.pictures_stolen_places", test_media_mf_pictures_stolen_places},
    {"media.mf.pictures_jump_makes_room", test_media_mf_pictures_jump_makes_room},
    {"media.mf.pictures_released_without_device", test_media_mf_pictures_released_without_device},
    {"media.mf.pictures_leaving", test_media_mf_pictures_leaving},
    {"media.mf.pictures_copied_slowly", test_media_mf_pictures_copied_slowly},
    {"media.mf.destroyed_while_copied", test_media_mf_destroyed_while_copied},
    {"media.mf.pictures_let_go_slowly", test_media_mf_pictures_let_go_slowly},
    {"media.mf.pictures_give_memory_back", test_media_mf_pictures_give_memory_back},
    {"media.mf.pictures_no_memory", test_media_mf_pictures_no_memory},
    {"media.mf.pictures_no_way_out", test_media_mf_pictures_no_way_out},
    {"media.mf.pictures_threads", test_media_mf_pictures_threads},
    {"media.mf.fallback", test_media_mf_fallback},
    {"media.mf.apartments", test_media_mf_apartments},
    {"media.mf.wakes_at_once", test_media_mf_wakes_at_once},
    {"media.mf.odd_dimensions_d3d11_zero_copy", test_media_mf_odd_dimensions_d3d11_zero_copy},
    {"media.mf.early_eof", test_media_mf_early_eof},
};
LNV_TEST_SUITE_COUNT(media_mf);
