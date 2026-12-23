/*
 * Lunivect Media - Windows Media Foundation video decoder & D3D11 zero-copy backend
 * (T4-MED-02, ADR-0008, RFC-0019 §1.4 & §3.2-3.4).
 * SPDX-License-Identifier: MIT
 *
 *   - Runtime LoadLibraryW delay-loaded mfplat.dll / mfreadwrite.dll (zero static MF imports)
 *   - Per-entry CoInitializeEx(MTA) (STA RPC_E_CHANGED_MODE tolerant) + per-object MFStartup/MFShutdown
 *   - Strictly honors RFC-0019 §1.4: NEVER calls SetMultithreadProtected(TRUE) on host devices;
 *     checks ID3D10Multithread::GetMultithreadProtected() and falls back to CPU upload with
 *     LNV_MEDIA_HW_FALLBACK_DEVICE_NOT_MULTITHREAD if FALSE.
 *   - Hardware capability probe checks ID3D11VideoDevice::GetVideoDecoderProfile + MFT existence.
 */
#include "media_internal.h"

#if defined(LNV_MEDIA_HAS_PLATFORM) && defined(_WIN32)

#include "lunivect/gpu_d3d11.h"

#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
#ifndef COBJMACROS
#  define COBJMACROS
#endif
#include <windows.h>
#include <objbase.h>
#include <d3d11_1.h>
#if defined(__clang__)
#  pragma clang diagnostic push
#  pragma clang diagnostic ignored "-Weverything"
#elif defined(_MSC_VER)
#  pragma warning(push, 0)
#endif
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mferror.h>
#if defined(__clang__)
#  pragma clang diagnostic pop
#elif defined(_MSC_VER)
#  pragma warning(pop)
#endif

/* Local GUID constants (zero static linkage to mfuuid.lib / mfplat.lib). */
static const GUID K_MF_MT_MAJOR_TYPE       = { 0x48eba18e, 0xf8c9, 0x4687, { 0xbf, 0x11, 0x0a, 0x74, 0xc9, 0xf9, 0x6a, 0x8f } };
static const GUID K_MF_MT_SUBTYPE          = { 0xf7e34c9a, 0x42e8, 0x4714, { 0xb7, 0x4b, 0xcb, 0x29, 0xd7, 0x2c, 0x35, 0xe5 } };
static const GUID K_MF_MT_FRAME_SIZE       = { 0x1652c33d, 0xd6b2, 0x4012, { 0xb8, 0x34, 0x72, 0x03, 0x08, 0x49, 0xa3, 0x7d } };
static const GUID K_MF_MT_DEFAULT_STRIDE   = { 0x644b4e48, 0x1e02, 0x4516, { 0xb0, 0xeb, 0xc0, 0x1c, 0xa9, 0xd4, 0x9a, 0xc6 } };
static const GUID K_MF_MEDIATYPE_VIDEO     = { 0x73646976, 0x0000, 0x0010, { 0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71 } };
static const GUID K_MF_VIDEO_NV12          = { 0x3231564e, 0x0000, 0x0010, { 0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71 } };
static const GUID K_MF_VIDEO_H264          = { 0x34363248, 0x0000, 0x0010, { 0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71 } };
static const GUID K_MF_VIDEO_HEVC          = { 0x43564548, 0x0000, 0x0010, { 0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71 } };
static const GUID K_MF_VIDEO_VP90          = { 0x30395056, 0x0000, 0x0010, { 0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71 } };
static const GUID K_MF_VIDEO_VP80          = { 0x30385056, 0x0000, 0x0010, { 0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71 } };
static const GUID K_MF_VIDEO_AV01          = { 0x31305641, 0x0000, 0x0010, { 0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71 } };
static const GUID K_MFT_CAT_VIDEO_DECODER  = { 0xd6c02d4b, 0x6833, 0x45b4, { 0x97, 0x1a, 0x05, 0xa4, 0xb0, 0x4b, 0xab, 0x91 } };
static const GUID K_MF_BYTESTREAM_CTYPE    = { 0xfc358289, 0x3cb6, 0x460c, { 0xa4, 0x24, 0xb6, 0x68, 0x12, 0x60, 0x37, 0x5a } };
static const GUID K_IID_IUNKNOWN_          = { 0x00000000, 0x0000, 0x0000, { 0xc0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46 } };
static const GUID K_IID_IMFBYTESTREAM_     = { 0xad4c1b00, 0x4bf7, 0x422f, { 0x91, 0x75, 0x75, 0x66, 0x93, 0xd9, 0x13, 0x0d } };
static const GUID K_IID_IMFATTRIBUTES_     = { 0x2cd2d921, 0xc447, 0x44a7, { 0xa1, 0x3c, 0x4a, 0xda, 0xbf, 0xc2, 0x47, 0xe3 } };
static const GUID K_IID_IMFDXGIBUFFER_     = { 0xe7174cfa, 0x1c9e, 0x48b1, { 0x88, 0x66, 0x62, 0x62, 0x26, 0xbf, 0xc2, 0x58 } };
#ifndef IMF2DBuffer2_Lock2DSize
#  error "media_video_mf.c requires IMF2DBuffer2_Lock2DSize (COBJMACROS and WINVER >= 0x0602)"
#endif
static const GUID K_IID_IMF2DBUFFER2_      = { 0x33ae5ea6, 0x4316, 0x436f, { 0x8d, 0xdd, 0xd7, 0x3d, 0x22, 0xf8, 0x29, 0xec } };
static const GUID K_IID_ID3D11TEX2D_       = { 0x6f15aaf2, 0xd208, 0x4e89, { 0x9a, 0xb4, 0x48, 0x95, 0x35, 0xd3, 0x4f, 0x9c } };
static const GUID K_GUID_NULL_             = { 0, 0, 0, { 0, 0, 0, 0, 0, 0, 0, 0 } };

#if defined(LNV_HAS_GPU)
static const GUID K_MF_SR_D3D_MANAGER      = { 0xec822da2, 0xe1e9, 0x4b29, { 0xa0, 0xd8, 0x56, 0x3c, 0x71, 0x9f, 0x52, 0x69 } };
static const GUID K_MF_RW_ENABLE_HW        = { 0xa634a91c, 0x822b, 0x41b9, { 0xa4, 0x94, 0x4d, 0xe4, 0x64, 0x36, 0x12, 0xb0 } };
static const GUID K_IID_ID3D11VIDEODEV_    = { 0x10ec4d5b, 0x975a, 0x4689, { 0xb9, 0xe4, 0xd0, 0xaa, 0xc3, 0x0f, 0xe3, 0x33 } };
static const GUID K_IID_ID3D10MT_          = { 0x9b7e4e00, 0x342c, 0x4106, { 0xa1, 0x9f, 0x4f, 0x27, 0x04, 0xf6, 0x89, 0xf0 } };

/* Standard D3D11 DXVA2 decoder profiles (d3d11.h). */
static const GUID K_D3D11_DEC_H264_VLD     = { 0x1b81be68, 0xa0c7, 0x11d3, { 0xb9, 0x84, 0x00, 0xc0, 0x4f, 0x2e, 0x73, 0xc5 } };
static const GUID K_D3D11_DEC_HEVC_MAIN    = { 0x5b11d51b, 0x2f4c, 0x4452, { 0xbc, 0xc3, 0x09, 0xf2, 0xa1, 0x16, 0x0c, 0xc0 } };
static const GUID K_D3D11_DEC_HEVC_MAIN10  = { 0x107af0e0, 0xef1a, 0x4d19, { 0xab, 0xa8, 0x67, 0xa1, 0x63, 0x07, 0x3d, 0x13 } };
static const GUID K_D3D11_DEC_VP9_P0       = { 0x463707f8, 0xa1d0, 0x4585, { 0x87, 0x6d, 0x83, 0xaa, 0x6d, 0x60, 0xb8, 0x9e } };
static const GUID K_D3D11_DEC_VP9_P2       = { 0xa4c749ef, 0x6ecf, 0x48aa, { 0x84, 0x48, 0x50, 0xa7, 0xa1, 0x16, 0x5f, 0xf7 } };
static const GUID K_D3D11_DEC_AV1_P0       = { 0xb8be4ccb, 0xcf53, 0x46ba, { 0x8d, 0x59, 0xd6, 0xb8, 0xa6, 0xda, 0x5d, 0x2a } };
#endif

typedef HRESULT (WINAPI *PFN_V_MFStartup_)(ULONG, DWORD);
typedef HRESULT (WINAPI *PFN_V_MFShutdown_)(void);
typedef HRESULT (WINAPI *PFN_V_MFCreateAttributes_)(IMFAttributes **, UINT32);
typedef HRESULT (WINAPI *PFN_V_MFCreateMediaType_)(IMFMediaType **);
typedef HRESULT (WINAPI *PFN_V_MFCreateAsyncResult_)(IUnknown *, IMFAsyncCallback *, IUnknown *, IMFAsyncResult **);
typedef HRESULT (WINAPI *PFN_V_MFInvokeCallback_)(IMFAsyncResult *);
typedef HRESULT (WINAPI *PFN_V_MFCreateDXGIDeviceManager_)(UINT *, IMFDXGIDeviceManager **);
typedef HRESULT (WINAPI *PFN_V_MFTEnumEx_)(GUID, UINT32, const MFT_REGISTER_TYPE_INFO *,
                                           const MFT_REGISTER_TYPE_INFO *, IMFActivate ***, UINT32 *);
typedef HRESULT (WINAPI *PFN_V_MFCreateSourceReaderFromByteStream_)(IMFByteStream *, IMFAttributes *, IMFSourceReader **);

typedef struct WinVComScope_ {
    bool need_uninit;
} WinVComScope_;

static bool win_vcom_enter_(WinVComScope_ *s)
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

static void win_vcom_leave_(WinVComScope_ *s)
{
    if (s->need_uninit) {
        CoUninitialize();
        s->need_uninit = false;
    }
}

typedef struct WinMfVidRt_ {
    HMODULE                                   h_mfplat;
    HMODULE                                   h_mfreadwrite;
    PFN_V_MFStartup_                          p_MFStartup;
    PFN_V_MFShutdown_                         p_MFShutdown;
    PFN_V_MFCreateAttributes_                 p_MFCreateAttributes;
    PFN_V_MFCreateMediaType_                  p_MFCreateMediaType;
    PFN_V_MFCreateAsyncResult_                p_MFCreateAsyncResult;
    PFN_V_MFInvokeCallback_                   p_MFInvokeCallback;
    PFN_V_MFCreateDXGIDeviceManager_          p_MFCreateDXGIDeviceManager;
    PFN_V_MFTEnumEx_                          p_MFTEnumEx;
    PFN_V_MFCreateSourceReaderFromByteStream_ p_MFCreateSourceReaderFromByteStream;
    bool                                      started;
} WinMfVidRt_;

static bool win_mfv_open_(WinMfVidRt_ *rt)
{
    memset(rt, 0, sizeof(*rt));
    rt->h_mfplat = LoadLibraryExW(L"mfplat.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    rt->h_mfreadwrite = LoadLibraryExW(L"mfreadwrite.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (rt->h_mfplat == NULL || rt->h_mfreadwrite == NULL) goto fail;
    rt->p_MFStartup = (PFN_V_MFStartup_)(void *)GetProcAddress(rt->h_mfplat, "MFStartup");
    rt->p_MFShutdown = (PFN_V_MFShutdown_)(void *)GetProcAddress(rt->h_mfplat, "MFShutdown");
    rt->p_MFCreateAttributes = (PFN_V_MFCreateAttributes_)(void *)GetProcAddress(rt->h_mfplat, "MFCreateAttributes");
    rt->p_MFCreateMediaType = (PFN_V_MFCreateMediaType_)(void *)GetProcAddress(rt->h_mfplat, "MFCreateMediaType");
    rt->p_MFCreateAsyncResult = (PFN_V_MFCreateAsyncResult_)(void *)GetProcAddress(rt->h_mfplat, "MFCreateAsyncResult");
    rt->p_MFInvokeCallback = (PFN_V_MFInvokeCallback_)(void *)GetProcAddress(rt->h_mfplat, "MFInvokeCallback");
    rt->p_MFCreateDXGIDeviceManager = (PFN_V_MFCreateDXGIDeviceManager_)(void *)GetProcAddress(rt->h_mfplat, "MFCreateDXGIDeviceManager");
    rt->p_MFTEnumEx = (PFN_V_MFTEnumEx_)(void *)GetProcAddress(rt->h_mfplat, "MFTEnumEx");
    rt->p_MFCreateSourceReaderFromByteStream =
        (PFN_V_MFCreateSourceReaderFromByteStream_)(void *)GetProcAddress(rt->h_mfreadwrite, "MFCreateSourceReaderFromByteStream");
    if (rt->p_MFStartup == NULL || rt->p_MFShutdown == NULL || rt->p_MFCreateAttributes == NULL ||
        rt->p_MFCreateMediaType == NULL || rt->p_MFCreateAsyncResult == NULL ||
        rt->p_MFInvokeCallback == NULL || rt->p_MFCreateSourceReaderFromByteStream == NULL) {
        goto fail;
    }
    if (FAILED(rt->p_MFStartup(MF_VERSION, MFSTARTUP_LITE))) goto fail;
    rt->started = true;
    return true;
fail:
    if (rt->h_mfreadwrite != NULL) FreeLibrary(rt->h_mfreadwrite);
    if (rt->h_mfplat != NULL) FreeLibrary(rt->h_mfplat);
    memset(rt, 0, sizeof(*rt));
    return false;
}

static void win_mfv_close_(WinMfVidRt_ *rt)
{
    if (rt->started && rt->p_MFShutdown != NULL) {
        rt->p_MFShutdown();
    }
    if (rt->h_mfreadwrite != NULL) FreeLibrary(rt->h_mfreadwrite);
    if (rt->h_mfplat != NULL) FreeLibrary(rt->h_mfplat);
    memset(rt, 0, sizeof(*rt));
}

static const GUID *win_mf_video_subtype_(LnvMediaCodec codec)
{
    switch (codec) {
        case LNV_MEDIA_CODEC_H264: return &K_MF_VIDEO_H264;
        case LNV_MEDIA_CODEC_HEVC: return &K_MF_VIDEO_HEVC;
        case LNV_MEDIA_CODEC_VP9:  return &K_MF_VIDEO_VP90;
        case LNV_MEDIA_CODEC_VP8:  return &K_MF_VIDEO_VP80;
        case LNV_MEDIA_CODEC_AV1:  return &K_MF_VIDEO_AV01;
        default: return NULL;
    }
}

static bool win_mf_has_video_mft_(WinMfVidRt_ *rt, const GUID *subtype)
{
    MFT_REGISTER_TYPE_INFO in_type;
    IMFActivate **acts = NULL;
    UINT32 count = 0u, i;
    HRESULT hr;
    if (rt->p_MFTEnumEx == NULL || subtype == NULL) return false;
    in_type.guidMajorType = K_MF_MEDIATYPE_VIDEO;
    in_type.guidSubtype = *subtype;
    hr = rt->p_MFTEnumEx(K_MFT_CAT_VIDEO_DECODER,
                         MFT_ENUM_FLAG_SYNCMFT | MFT_ENUM_FLAG_ASYNCMFT | MFT_ENUM_FLAG_LOCALMFT |
                         MFT_ENUM_FLAG_HARDWARE | MFT_ENUM_FLAG_SORTANDFILTER,
                         &in_type, NULL, &acts, &count);
    if (FAILED(hr)) return false;
    for (i = 0u; i < count; ++i) {
        if (acts[i] != NULL) IMFActivate_Release(acts[i]);
    }
    if (acts != NULL) CoTaskMemFree(acts);
    return count > 0u;
}

#if defined(LNV_HAS_GPU)
static bool win_d3d11_is_mt_protected_(ID3D11Device *d3d)
{
    ID3D10Multithread *mt = NULL;
    BOOL prot = FALSE;
    if (d3d == NULL) return false;
    if (SUCCEEDED(ID3D11Device_QueryInterface(d3d, &K_IID_ID3D10MT_, (void **)&mt)) && mt != NULL) {
        prot = ID3D10Multithread_GetMultithreadProtected(mt);
        ID3D10Multithread_Release(mt);
    }
    return prot != FALSE;
}

static bool win_d3d11_has_dxva_profile_(ID3D11Device *d3d, LnvMediaCodec codec, uint32_t bit_depth)
{
    ID3D11VideoDevice *vdev = NULL;
    UINT count = 0u, i;
    const GUID *want = NULL;
    bool found = false;

    if (d3d == NULL) return false;
    if (codec == LNV_MEDIA_CODEC_H264 && bit_depth <= 8u) want = &K_D3D11_DEC_H264_VLD;
    else if (codec == LNV_MEDIA_CODEC_HEVC) want = (bit_depth > 8u) ? &K_D3D11_DEC_HEVC_MAIN10 : &K_D3D11_DEC_HEVC_MAIN;
    else if (codec == LNV_MEDIA_CODEC_VP9)  want = (bit_depth > 8u) ? &K_D3D11_DEC_VP9_P2 : &K_D3D11_DEC_VP9_P0;
    else if (codec == LNV_MEDIA_CODEC_AV1)  want = &K_D3D11_DEC_AV1_P0;
    else return false;

    if (FAILED(ID3D11Device_QueryInterface(d3d, &K_IID_ID3D11VIDEODEV_, (void **)&vdev)) || vdev == NULL) {
        return false;
    }
    count = ID3D11VideoDevice_GetVideoDecoderProfileCount(vdev);
    for (i = 0u; i < count; ++i) {
        GUID prof;
        memset(&prof, 0, sizeof(prof));
        if (SUCCEEDED(ID3D11VideoDevice_GetVideoDecoderProfile(vdev, i, &prof))) {
            if (IsEqualGUID(&prof, want)) {
                found = true;
                break;
            }
        }
    }
    ID3D11VideoDevice_Release(vdev);
    return found;
}
#endif /* LNV_HAS_GPU */

void lnv_media_mf_video_probe_caps_(LnvContext *ctx, const LnvGpuDevice *gpu,
                                    const LnvMediaVideoCapsQuery *query,
                                    LnvMediaVideoCaps *out_caps)
{
    WinVComScope_ com;
    WinMfVidRt_ rt;
    const GUID *sub = win_mf_video_subtype_(query->codec);
    uint32_t bd = query->bit_depth != 0u ? query->bit_depth : 8u;
    bool has_mft = false;
    bool has_dxva = false;
    bool mt_ok = false;
    bool nv12_ok = false;

    (void)ctx;
    if (sub == NULL) return;
    if (!win_vcom_enter_(&com)) return;
    if (win_mfv_open_(&rt)) {
        has_mft = win_mf_has_video_mft_(&rt, sub);
        win_mfv_close_(&rt);
    }
    win_vcom_leave_(&com);

#if defined(LNV_HAS_GPU)
    if (gpu != NULL && lnv_gpu_device_backend(gpu) == LNV_GPU_BACKEND_D3D11) {
        ID3D11Device *d3d = lnv_gpu_d3d11_device(gpu);
        LnvGpuCaps gcaps = lnv_gpu_caps_init();
        if (lnv_gpu_device_caps(gpu, &gcaps) == LNV_OK) {
            nv12_ok = gcaps.external_texture_nv12;
        }
        mt_ok = win_d3d11_is_mt_protected_(d3d);
        if (has_mft && d3d != NULL) {
            has_dxva = win_d3d11_has_dxva_profile_(d3d, query->codec, bd);
        }
    }
#else
    (void)gpu;
    (void)bd;
#endif

    if (has_mft) {
        if (query->codec != LNV_MEDIA_CODEC_AV1 || has_dxva) {
            out_caps->software_supported = true;
            if (out_caps->preferred_layer == LNV_MEDIA_LAYER_NONE) {
                out_caps->preferred_layer = LNV_MEDIA_LAYER_PLATFORM;
                out_caps->max_width = 4096u;
                out_caps->max_height = 4096u;
                out_caps->max_bit_depth = (query->codec == LNV_MEDIA_CODEC_H264 || query->codec == LNV_MEDIA_CODEC_VP8) ? 8u : 10u;
                snprintf(out_caps->detail, sizeof(out_caps->detail), "%s", "mf-sw");
            }
        }
        if (has_dxva && mt_ok && nv12_ok) {
            out_caps->hardware_supported = true;
            out_caps->zero_copy_supported = true;
            out_caps->preferred_layer = LNV_MEDIA_LAYER_PLATFORM;
            out_caps->max_width = 4096u;
            out_caps->max_height = 4096u;
            out_caps->max_bit_depth = (query->codec == LNV_MEDIA_CODEC_H264) ? 8u : 10u;
            snprintf(out_caps->detail, sizeof(out_caps->detail), "%s", "mf-d3d11-dxva");
        }
    }
}

/* ---- Minimal COM IMFByteStream around LnvMediaReader_ for MF video -------------------------- */

/* Media Foundation may keep the stream (and call it from its work queues) after the decoder is
 * destroyed, so the stream owns copies of the MF entry points it calls and is detached from the
 * reader before the decoder releases it: calls after that fail with MF_E_SHUTDOWN (as KI-066). */
typedef struct MfvByteStream_ {
    IMFByteStreamVtbl         *lpVtbl;
    IMFAttributesVtbl         *attrVtbl;
    LONG                       refcount;
    const LnvAllocator        *alloc;
    LnvMediaReader_           *reader;   /* NULL once detached */
    PFN_V_MFCreateAsyncResult_ p_MFCreateAsyncResult;
    PFN_V_MFInvokeCallback_    p_MFInvokeCallback;
    CRITICAL_SECTION           cs;
    QWORD                      pos;
    bool                       closed;
    int64_t                   edts_at; /* the type of the box to hide, or 0 */
} MfvByteStream_;

static void mfv_detach_(MfvByteStream_ *s)
{
    if (s == NULL) return;
    EnterCriticalSection(&s->cs);
    s->closed = true;
    s->reader = NULL;
    LeaveCriticalSection(&s->cs);
}

static HRESULT STDMETHODCALLTYPE mfvbs_qi_(IMFByteStream *This, REFIID riid, void **ppv)
{
    MfvByteStream_ *s = (MfvByteStream_ *)This;
    if (ppv == NULL) return E_POINTER;
    if (IsEqualGUID(riid, &K_IID_IUNKNOWN_) || IsEqualGUID(riid, &K_IID_IMFBYTESTREAM_)) {
        *ppv = This;
        InterlockedIncrement(&s->refcount);
        return S_OK;
    }
    if (IsEqualGUID(riid, &K_IID_IMFATTRIBUTES_)) {
        *ppv = &s->attrVtbl;
        InterlockedIncrement(&s->refcount);
        return S_OK;
    }
    *ppv = NULL;
    return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE mfvbs_addref_(IMFByteStream *This)
{
    return (ULONG)InterlockedIncrement(&((MfvByteStream_ *)This)->refcount);
}

static ULONG STDMETHODCALLTYPE mfvbs_release_(IMFByteStream *This)
{
    MfvByteStream_ *s = (MfvByteStream_ *)This;
    ULONG rc = (ULONG)InterlockedDecrement(&s->refcount);
    if (rc == 0u) {
        const LnvAllocator *alloc = s->alloc;
        DeleteCriticalSection(&s->cs);
        lnv_free(alloc, s, sizeof(*s), LNV_ALIGNOF(MfvByteStream_));
    }
    return rc;
}

static HRESULT STDMETHODCALLTYPE mfvbs_get_caps_(IMFByteStream *This, DWORD *caps)
{
    MfvByteStream_ *s = (MfvByteStream_ *)This;
    bool seekable;
    if (caps == NULL) return E_POINTER;
    EnterCriticalSection(&s->cs);
    if (s->closed || s->reader == NULL) {
        LeaveCriticalSection(&s->cs);
        return MF_E_SHUTDOWN;
    }
    seekable = s->reader->is_seekable;
    LeaveCriticalSection(&s->cs);
    *caps = MFBYTESTREAM_IS_READABLE | (seekable ? MFBYTESTREAM_IS_SEEKABLE : 0u);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE mfvbs_get_len_(IMFByteStream *This, QWORD *len)
{
    MfvByteStream_ *s = (MfvByteStream_ *)This;
    int64_t sz;
    if (len == NULL) return E_POINTER;
    EnterCriticalSection(&s->cs);
    if (s->closed || s->reader == NULL) {
        LeaveCriticalSection(&s->cs);
        return MF_E_SHUTDOWN;
    }
    sz = lnv_mr_size_(s->reader);
    LeaveCriticalSection(&s->cs);
    if (sz < 0) return E_FAIL;
    *len = (QWORD)sz;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE mfvbs_set_len_(IMFByteStream *This, QWORD len) { (void)This; (void)len; return E_NOTIMPL; }

static HRESULT STDMETHODCALLTYPE mfvbs_get_pos_(IMFByteStream *This, QWORD *pos)
{
    MfvByteStream_ *s = (MfvByteStream_ *)This;
    if (pos == NULL) return E_POINTER;
    EnterCriticalSection(&s->cs);
    if (s->closed) {
        LeaveCriticalSection(&s->cs);
        return MF_E_SHUTDOWN;
    }
    *pos = s->pos;
    LeaveCriticalSection(&s->cs);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE mfvbs_set_pos_(IMFByteStream *This, QWORD pos)
{
    MfvByteStream_ *s = (MfvByteStream_ *)This;
    int64_t r;
    EnterCriticalSection(&s->cs);
    if (s->closed || s->reader == NULL) {
        LeaveCriticalSection(&s->cs);
        return MF_E_SHUTDOWN;
    }
    r = lnv_mf_stream_seek_(s->reader, s->pos, (int64_t)pos, false);
    if (r >= 0) s->pos = (QWORD)r;
    LeaveCriticalSection(&s->cs);
    return r >= 0 ? S_OK : E_FAIL;
}

static HRESULT STDMETHODCALLTYPE mfvbs_is_eof_(IMFByteStream *This, BOOL *eof)
{
    MfvByteStream_ *s = (MfvByteStream_ *)This;
    int64_t sz;
    if (eof == NULL) return E_POINTER;
    EnterCriticalSection(&s->cs);
    if (s->closed || s->reader == NULL) {
        LeaveCriticalSection(&s->cs);
        return MF_E_SHUTDOWN;
    }
    sz = lnv_mr_size_(s->reader);
    *eof = (sz >= 0 && (int64_t)s->pos >= sz) ? TRUE : FALSE;
    LeaveCriticalSection(&s->cs);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE mfvbs_read_(IMFByteStream *This, BYTE *pb, ULONG cb, ULONG *pcb)
{
    MfvByteStream_ *s = (MfvByteStream_ *)This;
    int64_t got;
    if (pb == NULL || pcb == NULL) return E_POINTER;
    EnterCriticalSection(&s->cs);
    if (s->closed || s->reader == NULL) {
        *pcb = 0u;
        LeaveCriticalSection(&s->cs);
        return MF_E_SHUTDOWN;
    }
    got = lnv_mr_read_at_(s->reader, (int64_t)s->pos, pb, cb);
    if (got > 0 && s->edts_at > 0) { /* see win_mf_picture_time_ */
        int64_t k;
        for (k = 0; k < 4; ++k) {
            int64_t at = s->edts_at + k - (int64_t)s->pos;
            if (at >= 0 && at < got) pb[at] = (BYTE)"free"[k];
        }
    }
    if (got >= 0) {
        s->pos += (QWORD)got;
        *pcb = (ULONG)got;
    } else {
        *pcb = 0u;
    }
    LeaveCriticalSection(&s->cs);
    return got >= 0 ? S_OK : E_FAIL;
}

typedef struct MfvReadToken_ {
    IUnknownVtbl *lpVtbl;
    LONG          refcount;
    const LnvAllocator *alloc;
    ULONG         read_bytes;
} MfvReadToken_;

static HRESULT STDMETHODCALLTYPE mfvrt_qi_(IUnknown *This, REFIID riid, void **ppv)
{
    if (ppv == NULL) return E_POINTER;
    if (IsEqualGUID(riid, &K_IID_IUNKNOWN_)) {
        *ppv = This;
        InterlockedIncrement(&((MfvReadToken_ *)This)->refcount);
        return S_OK;
    }
    *ppv = NULL;
    return E_NOINTERFACE;
}
static ULONG STDMETHODCALLTYPE mfvrt_addref_(IUnknown *This) { return (ULONG)InterlockedIncrement(&((MfvReadToken_ *)This)->refcount); }
static ULONG STDMETHODCALLTYPE mfvrt_release_(IUnknown *This)
{
    MfvReadToken_ *t = (MfvReadToken_ *)This;
    ULONG rc = (ULONG)InterlockedDecrement(&t->refcount);
    if (rc == 0u) lnv_free(t->alloc, t, sizeof(*t), LNV_ALIGNOF(MfvReadToken_));
    return rc;
}
static IUnknownVtbl K_MFV_TOKEN_VTBL_ = { mfvrt_qi_, mfvrt_addref_, mfvrt_release_ };

static HRESULT STDMETHODCALLTYPE mfvbs_begin_read_(IMFByteStream *This, BYTE *pb, ULONG cb,
                                                   IMFAsyncCallback *cbk, IUnknown *state)
{
    MfvByteStream_ *s = (MfvByteStream_ *)This;
    ULONG got = 0u;
    HRESULT hr = mfvbs_read_(This, pb, cb, &got);
    MfvReadToken_ *tok;
    IMFAsyncResult *ar = NULL;
    if (FAILED(hr)) return hr;
    tok = (MfvReadToken_ *)lnv_alloc(s->alloc, sizeof(*tok), LNV_ALIGNOF(MfvReadToken_));
    if (tok == NULL) return E_OUTOFMEMORY;
    tok->lpVtbl = &K_MFV_TOKEN_VTBL_;
    tok->refcount = 1;
    tok->alloc = s->alloc;
    tok->read_bytes = got;
    hr = s->p_MFCreateAsyncResult((IUnknown *)tok, cbk, state, &ar);
    IUnknown_Release((IUnknown *)tok);
    if (FAILED(hr)) return hr;
    (void)IMFAsyncResult_SetStatus(ar, S_OK);
    /* Always dispatch asynchronously: invoking the callback inside BeginRead re-enters the MF
     * source before it has stored its pending-read state (KI-066). */
    if (cbk != NULL) hr = s->p_MFInvokeCallback(ar);
    IMFAsyncResult_Release(ar);
    return hr;
}

static HRESULT STDMETHODCALLTYPE mfvbs_end_read_(IMFByteStream *This, IMFAsyncResult *ar, ULONG *pcb)
{
    IUnknown *obj = NULL;
    (void)This;
    if (ar == NULL || pcb == NULL) return E_POINTER;
    if (SUCCEEDED(IMFAsyncResult_GetObject(ar, &obj)) && obj != NULL) {
        *pcb = ((MfvReadToken_ *)obj)->read_bytes;
        IUnknown_Release(obj);
        return S_OK;
    }
    *pcb = 0u;
    return E_FAIL;
}

static HRESULT STDMETHODCALLTYPE mfvbs_write_(IMFByteStream *t, const BYTE *b, ULONG c, ULONG *w) { (void)t; (void)b; (void)c; (void)w; return E_NOTIMPL; }
static HRESULT STDMETHODCALLTYPE mfvbs_begin_write_(IMFByteStream *t, const BYTE *b, ULONG c, IMFAsyncCallback *cb, IUnknown *s) { (void)t; (void)b; (void)c; (void)cb; (void)s; return E_NOTIMPL; }
static HRESULT STDMETHODCALLTYPE mfvbs_end_write_(IMFByteStream *t, IMFAsyncResult *r, ULONG *w) { (void)t; (void)r; (void)w; return E_NOTIMPL; }
static HRESULT STDMETHODCALLTYPE mfvbs_seek_(IMFByteStream *This, MFBYTESTREAM_SEEK_ORIGIN origin, LONGLONG off,
                                             DWORD flags, QWORD *out_pos)
{
    MfvByteStream_ *s = (MfvByteStream_ *)This;
    int64_t r;
    (void)flags;
    EnterCriticalSection(&s->cs);
    if (s->closed || s->reader == NULL) {
        LeaveCriticalSection(&s->cs);
        return MF_E_SHUTDOWN;
    }
    r = lnv_mf_stream_seek_(s->reader, s->pos, (int64_t)off, origin == msoCurrent);
    if (r >= 0) {
        s->pos = (QWORD)r;
        if (out_pos != NULL) *out_pos = s->pos;
    }
    LeaveCriticalSection(&s->cs);
    return r >= 0 ? S_OK : E_FAIL;
}
static HRESULT STDMETHODCALLTYPE mfvbs_flush_(IMFByteStream *t) { (void)t; return S_OK; }
static HRESULT STDMETHODCALLTYPE mfvbs_close_(IMFByteStream *t) { mfv_detach_((MfvByteStream_ *)t); return S_OK; }

static IMFByteStreamVtbl K_MFV_BS_VTBL_ = {
    mfvbs_qi_, mfvbs_addref_, mfvbs_release_,
    mfvbs_get_caps_, mfvbs_get_len_, mfvbs_set_len_,
    mfvbs_get_pos_, mfvbs_set_pos_, mfvbs_is_eof_,
    mfvbs_read_, mfvbs_begin_read_, mfvbs_end_read_,
    mfvbs_write_, mfvbs_begin_write_, mfvbs_end_write_,
    mfvbs_seek_, mfvbs_flush_, mfvbs_close_
};

static MfvByteStream_ *mfv_attr_owner_(IMFAttributes *This)
{
    return (MfvByteStream_ *)((uint8_t *)This - offsetof(MfvByteStream_, attrVtbl));
}
static HRESULT STDMETHODCALLTYPE mfva_qi_(IMFAttributes *This, REFIID riid, void **ppv) { return mfvbs_qi_((IMFByteStream *)mfv_attr_owner_(This), riid, ppv); }
static ULONG STDMETHODCALLTYPE mfva_addref_(IMFAttributes *This) { return mfvbs_addref_((IMFByteStream *)mfv_attr_owner_(This)); }
static ULONG STDMETHODCALLTYPE mfva_release_(IMFAttributes *This) { return mfvbs_release_((IMFByteStream *)mfv_attr_owner_(This)); }
static HRESULT STDMETHODCALLTYPE mfva_get_str_len_(IMFAttributes *This, REFGUID k, UINT32 *len)
{
    (void)This;
    if (IsEqualGUID(k, &K_MF_BYTESTREAM_CTYPE) && len != NULL) { *len = 9u; return S_OK; }
    return MF_E_ATTRIBUTENOTFOUND;
}
static HRESULT STDMETHODCALLTYPE mfva_get_str_(IMFAttributes *This, REFGUID k, LPWSTR buf, UINT32 cch, UINT32 *len)
{
    static const wchar_t k_mp4[] = L"video/mp4";
    (void)This;
    if (IsEqualGUID(k, &K_MF_BYTESTREAM_CTYPE)) {
        if (cch < 10u) return HRESULT_FROM_WIN32(ERROR_INSUFFICIENT_BUFFER);
        memcpy(buf, k_mp4, sizeof(k_mp4));
        if (len != NULL) *len = 9u;
        return S_OK;
    }
    return MF_E_ATTRIBUTENOTFOUND;
}
/* Fill IMFAttributesVtbl safely (only GetStringLength/GetString are queried by MF source resolver). */
static HRESULT STDMETHODCALLTYPE mfva_get_item_(IMFAttributes *t, REFGUID k, PROPVARIANT *v) { (void)t; (void)k; (void)v; return MF_E_ATTRIBUTENOTFOUND; }
static HRESULT STDMETHODCALLTYPE mfva_get_item_type_(IMFAttributes *t, REFGUID k, MF_ATTRIBUTE_TYPE *v) { (void)t; (void)k; (void)v; return MF_E_ATTRIBUTENOTFOUND; }
static HRESULT STDMETHODCALLTYPE mfva_cmp_item_(IMFAttributes *t, REFGUID k, REFPROPVARIANT v, BOOL *r) { (void)t; (void)k; (void)v; if (r) *r = FALSE; return S_OK; }
static HRESULT STDMETHODCALLTYPE mfva_cmp_(IMFAttributes *t, IMFAttributes *o, MF_ATTRIBUTES_MATCH_TYPE m, BOOL *r) { (void)t; (void)o; (void)m; if (r) *r = FALSE; return S_OK; }
static HRESULT STDMETHODCALLTYPE mfva_get_u32_(IMFAttributes *t, REFGUID k, UINT32 *v) { (void)t; (void)k; (void)v; return MF_E_ATTRIBUTENOTFOUND; }
static HRESULT STDMETHODCALLTYPE mfva_get_u64_(IMFAttributes *t, REFGUID k, UINT64 *v) { (void)t; (void)k; (void)v; return MF_E_ATTRIBUTENOTFOUND; }
static HRESULT STDMETHODCALLTYPE mfva_get_dbl_(IMFAttributes *t, REFGUID k, double *v) { (void)t; (void)k; (void)v; return MF_E_ATTRIBUTENOTFOUND; }
static HRESULT STDMETHODCALLTYPE mfva_get_guid_(IMFAttributes *t, REFGUID k, GUID *v) { (void)t; (void)k; (void)v; return MF_E_ATTRIBUTENOTFOUND; }
static HRESULT STDMETHODCALLTYPE mfva_get_astr_(IMFAttributes *t, REFGUID k, LPWSTR *v, UINT32 *l)
{
    (void)t;
    if (IsEqualGUID(k, &K_MF_BYTESTREAM_CTYPE) && v != NULL) {
        LPWSTR s = (LPWSTR)CoTaskMemAlloc(10u * sizeof(wchar_t));
        if (s == NULL) return E_OUTOFMEMORY;
        memcpy(s, L"video/mp4", 10u * sizeof(wchar_t));
        *v = s;
        if (l != NULL) *l = 9u;
        return S_OK;
    }
    return MF_E_ATTRIBUTENOTFOUND;
}
static HRESULT STDMETHODCALLTYPE mfva_get_blen_(IMFAttributes *t, REFGUID k, UINT32 *l) { (void)t; (void)k; (void)l; return MF_E_ATTRIBUTENOTFOUND; }
static HRESULT STDMETHODCALLTYPE mfva_get_blob_(IMFAttributes *t, REFGUID k, UINT8 *b, UINT32 sz, UINT32 *l) { (void)t; (void)k; (void)b; (void)sz; (void)l; return MF_E_ATTRIBUTENOTFOUND; }
static HRESULT STDMETHODCALLTYPE mfva_get_ablob_(IMFAttributes *t, REFGUID k, UINT8 **b, UINT32 *l) { (void)t; (void)k; (void)b; (void)l; return MF_E_ATTRIBUTENOTFOUND; }
static HRESULT STDMETHODCALLTYPE mfva_get_unk_(IMFAttributes *t, REFGUID k, REFIID riid, LPVOID *ppv) { (void)t; (void)k; (void)riid; (void)ppv; return MF_E_ATTRIBUTENOTFOUND; }
static HRESULT STDMETHODCALLTYPE mfva_set_item_(IMFAttributes *t, REFGUID k, REFPROPVARIANT v) { (void)t; (void)k; (void)v; return E_NOTIMPL; }
static HRESULT STDMETHODCALLTYPE mfva_del_item_(IMFAttributes *t, REFGUID k) { (void)t; (void)k; return E_NOTIMPL; }
static HRESULT STDMETHODCALLTYPE mfva_del_all_(IMFAttributes *t) { (void)t; return E_NOTIMPL; }
static HRESULT STDMETHODCALLTYPE mfva_set_u32_(IMFAttributes *t, REFGUID k, UINT32 v) { (void)t; (void)k; (void)v; return E_NOTIMPL; }
static HRESULT STDMETHODCALLTYPE mfva_set_u64_(IMFAttributes *t, REFGUID k, UINT64 v) { (void)t; (void)k; (void)v; return E_NOTIMPL; }
static HRESULT STDMETHODCALLTYPE mfva_set_dbl_(IMFAttributes *t, REFGUID k, double v) { (void)t; (void)k; (void)v; return E_NOTIMPL; }
static HRESULT STDMETHODCALLTYPE mfva_set_guid_(IMFAttributes *t, REFGUID k, REFGUID v) { (void)t; (void)k; (void)v; return E_NOTIMPL; }
static HRESULT STDMETHODCALLTYPE mfva_set_str_(IMFAttributes *t, REFGUID k, LPCWSTR v) { (void)t; (void)k; (void)v; return E_NOTIMPL; }
static HRESULT STDMETHODCALLTYPE mfva_set_blob_(IMFAttributes *t, REFGUID k, const UINT8 *b, UINT32 sz) { (void)t; (void)k; (void)b; (void)sz; return E_NOTIMPL; }
static HRESULT STDMETHODCALLTYPE mfva_set_unk_(IMFAttributes *t, REFGUID k, IUnknown *u) { (void)t; (void)k; (void)u; return E_NOTIMPL; }
static HRESULT STDMETHODCALLTYPE mfva_lock_(IMFAttributes *t) { (void)t; return S_OK; }
static HRESULT STDMETHODCALLTYPE mfva_unlock_(IMFAttributes *t) { (void)t; return S_OK; }
static HRESULT STDMETHODCALLTYPE mfva_get_cnt_(IMFAttributes *t, UINT32 *c) { (void)t; if (c) *c = 1u; return S_OK; }
static HRESULT STDMETHODCALLTYPE mfva_get_by_idx_(IMFAttributes *t, UINT32 i, GUID *k, PROPVARIANT *v) { (void)t; (void)i; (void)k; (void)v; return E_NOTIMPL; }
static HRESULT STDMETHODCALLTYPE mfva_copy_all_(IMFAttributes *t, IMFAttributes *d) { (void)t; (void)d; return S_OK; }

static IMFAttributesVtbl K_MFV_ATTR_VTBL_ = {
    mfva_qi_, mfva_addref_, mfva_release_,
    mfva_get_item_, mfva_get_item_type_, mfva_cmp_item_, mfva_cmp_,
    mfva_get_u32_, mfva_get_u64_, mfva_get_dbl_, mfva_get_guid_,
    mfva_get_str_len_, mfva_get_str_, mfva_get_astr_,
    mfva_get_blen_, mfva_get_blob_, mfva_get_ablob_, mfva_get_unk_,
    mfva_set_item_, mfva_del_item_, mfva_del_all_,
    mfva_set_u32_, mfva_set_u64_, mfva_set_dbl_, mfva_set_guid_,
    mfva_set_str_, mfva_set_blob_, mfva_set_unk_,
    mfva_lock_, mfva_unlock_, mfva_get_cnt_, mfva_get_by_idx_, mfva_copy_all_
};

/* ---- GPU Zero-Copy Surface Wrapper ---------------------------------------------------------- */

typedef struct WinMfGpuSurface_ {
    const LnvAllocator *alloc;
    ID3D11Texture2D    *tex;
    UINT                subresource_index;
} WinMfGpuSurface_;

static void win_mf_gpu_frame_release_(LnvMediaVideoFrame *frame)
{
    WinMfGpuSurface_ *surf = (WinMfGpuSurface_ *)frame->gpu_native;
    if (surf != NULL) {
        if (surf->tex != NULL) {
            ID3D11Texture2D_Release(surf->tex);
            surf->tex = NULL;
        }
        lnv_free(surf->alloc, surf, sizeof(*surf), LNV_ALIGNOF(WinMfGpuSurface_));
        frame->gpu_native = NULL;
    }
}

LnvResult lnv_media_mf_frame_copy_d3d11_(const LnvMediaVideoFrame *frame, LnvGpuDevice *gpu,
                                         struct ID3D11Texture2D *dst_nv12)
{
#if defined(LNV_HAS_GPU)
    WinMfGpuSurface_ *surf;
    ID3D11DeviceContext *dctx;
    if (frame == NULL || gpu == NULL || dst_nv12 == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (!frame->info.is_gpu_backed || frame->gpu_native == NULL) return LNV_ERR_UNSUPPORTED;
    if (lnv_gpu_device_backend(gpu) != LNV_GPU_BACKEND_D3D11) return LNV_ERR_UNSUPPORTED;
    if (lnv_gpu_device_is_lost(gpu)) return LNV_ERR_DEVICE_LOST;
    if (frame->info.gpu_generation != lnv_gpu_device_generation(gpu)) return LNV_ERR_DEVICE_LOST;
    surf = (WinMfGpuSurface_ *)frame->gpu_native;
    dctx = lnv_gpu_d3d11_context(gpu);
    if (dctx == NULL || surf->tex == NULL) return LNV_ERR_DEVICE_LOST;
    ID3D11DeviceContext_CopySubresourceRegion(dctx, (ID3D11Resource *)dst_nv12, 0u, 0u, 0u, 0u,
                                              (ID3D11Resource *)surf->tex, surf->subresource_index, NULL);
    return LNV_OK;
#else
    (void)frame; (void)gpu; (void)dst_nv12;
    return LNV_ERR_UNSUPPORTED;
#endif
}

/* ---- MF Video Decoder Instance -------------------------------------------------------------- */

typedef struct WinMfVidImpl_ {
    WinMfVidRt_          rt;
    IMFDXGIDeviceManager *dxgi_mgr;
    MfvByteStream_       *bs;
    IMFSourceReader      *reader;
    DWORD                 stream_idx;
    uint32_t              coded_w;
    uint32_t              coded_h;
    int32_t               default_stride;
    bool                  using_dxva;
    uint64_t              gpu_gen;
    LnvMediaVideoFrame   *pending_frame;

    const LnvMediaVideoSampleTable_ *table;
    int64_t               time_shift; /* what Media Foundation adds to the times in the table */
    bool                  shift_known;
} WinMfVidImpl_;

#define LNV_MFV_ROUNDING_NS 1000LL /* the times of Media Foundation are cut to 100 ns */

static bool win_mf_has_picture_at_(const LnvMediaVideoSampleTable_ *t, int64_t at_ns)
{
    uint32_t i;
    for (i = 0u; i < t->count; ++i) {
        int64_t d = t->samples[i].pts_ns - at_ns;
        if (d >= -LNV_MFV_ROUNDING_NS && d <= LNV_MFV_ROUNDING_NS) return true;
    }
    return false;
}

/* The time of a picture in the file. The versions of Windows disagree about edit lists: a picture at 40 ms whose edit
 * starts there is at 40 (Windows 11), at 80 (Server 2022) or at 0 (Server 2025), and what is below 0 is cut to 0. So
 * the byte stream hides the edit list, and what is left is the same for all pictures: the time without the edit, or
 * what has passed since the first picture. Whichever of them is that of a picture is right. It need not be the first
 * one, which may have been left out because it cannot be decoded. */
static int64_t win_mf_picture_time_(WinMfVidImpl_ *im, LONGLONG time_100ns)
{
    const LONGLONG limit = INT64_MAX / 400; /* as in the table */
    int64_t raw_ns = time_100ns > 0 ? (int64_t)(time_100ns < limit ? time_100ns : limit) * 100LL : 0;
    if (!im->shift_known) {
        const LnvMediaVideoSampleTable_ *t = im->table;
        if (t->count == 0u) im->time_shift = 0;
        else if (win_mf_has_picture_at_(t, raw_ns + t->shift_ns)) im->time_shift = -t->shift_ns;
        else if (win_mf_has_picture_at_(t, raw_ns + t->earliest_ns)) im->time_shift = -t->earliest_ns;
        else im->time_shift = raw_ns - t->earliest_ns;
        im->shift_known = true;
    }
    return raw_ns - im->time_shift;
}

static HRESULT win_mf_open_reader_(WinMfVidImpl_ *im, LnvMediaVideoDecoder *dec, bool enable_dxva)
{
    IMFAttributes *attrs = NULL;
    IMFMediaType *out_mt = NULL;
    IMFMediaType *cur_mt = NULL;
    UINT64 fsize = 0u;
    UINT32 stride_u32 = 0u;
    HRESULT hr;

    im->bs = (MfvByteStream_ *)lnv_alloc(dec->alloc, sizeof(*im->bs), LNV_ALIGNOF(MfvByteStream_));
    if (im->bs == NULL) return E_OUTOFMEMORY;
    memset(im->bs, 0, sizeof(*im->bs));
    im->bs->lpVtbl = &K_MFV_BS_VTBL_;
    im->bs->attrVtbl = &K_MFV_ATTR_VTBL_;
    im->bs->refcount = 1;
    im->bs->alloc = dec->alloc;
    im->bs->reader = &dec->source->reader;
    im->bs->edts_at = im->table->edts_at;
    im->bs->p_MFCreateAsyncResult = im->rt.p_MFCreateAsyncResult;
    im->bs->p_MFInvokeCallback = im->rt.p_MFInvokeCallback;
    InitializeCriticalSection(&im->bs->cs);

    hr = im->rt.p_MFCreateAttributes(&attrs, 4u);
    if (FAILED(hr)) return hr;

#if defined(LNV_HAS_GPU)
    if (enable_dxva && dec->gpu != NULL && im->rt.p_MFCreateDXGIDeviceManager != NULL) {
        ID3D11Device *d3d = lnv_gpu_d3d11_device(dec->gpu);
        UINT token = 0u;
        if (d3d != NULL) {
            hr = im->rt.p_MFCreateDXGIDeviceManager(&token, &im->dxgi_mgr);
            if (SUCCEEDED(hr) && im->dxgi_mgr != NULL) {
                hr = IMFDXGIDeviceManager_ResetDevice(im->dxgi_mgr, (IUnknown *)d3d, token);
                if (SUCCEEDED(hr)) {
                    (void)IMFAttributes_SetUnknown(attrs, &K_MF_SR_D3D_MANAGER, (IUnknown *)im->dxgi_mgr);
                    (void)IMFAttributes_SetUINT32(attrs, &K_MF_RW_ENABLE_HW, 1u);
                    im->using_dxva = true;
                    im->gpu_gen = lnv_gpu_device_generation(dec->gpu);
                } else {
                    IMFDXGIDeviceManager_Release(im->dxgi_mgr);
                    im->dxgi_mgr = NULL;
                }
            }
        }
    }
#else
    (void)enable_dxva;
#endif

    hr = im->rt.p_MFCreateSourceReaderFromByteStream((IMFByteStream *)im->bs, attrs, &im->reader);
    IMFAttributes_Release(attrs);
    if (FAILED(hr)) return hr;

    /* Select the requested video track index rather than hardcoding FIRST_VIDEO_STREAM (12#18). */
    {
        DWORD sidx = 0u;
        uint32_t vid_seen = 0u;
        bool found_stream = false;
        for (sidx = 0u; sidx < LNV_MEDIA_MAX_TRACKS * 2u; ++sidx) {
            IMFMediaType *nmt = NULL;
            GUID major;
            HRESULT ghr = IMFSourceReader_GetNativeMediaType(im->reader, sidx, 0u, &nmt);
            if (ghr == MF_E_INVALIDSTREAMNUMBER) break;
            if (FAILED(ghr) || nmt == NULL) continue;
            memset(&major, 0, sizeof(major));
            if (SUCCEEDED(IMFMediaType_GetGUID(nmt, &K_MF_MT_MAJOR_TYPE, &major)) &&
                memcmp(&major, &K_MF_MEDIATYPE_VIDEO, sizeof(GUID)) == 0) {
                if (vid_seen == dec->track_index) {
                    im->stream_idx = sidx;
                    found_stream = true;
                    IMFMediaType_Release(nmt);
                    break;
                }
                vid_seen++;
            }
            IMFMediaType_Release(nmt);
        }
        if (!found_stream) return MF_E_INVALIDSTREAMNUMBER;
    }
    (void)IMFSourceReader_SetStreamSelection(im->reader, (DWORD)MF_SOURCE_READER_ALL_STREAMS, FALSE);
    hr = IMFSourceReader_SetStreamSelection(im->reader, im->stream_idx, TRUE);
    if (FAILED(hr)) return hr;

    hr = im->rt.p_MFCreateMediaType(&out_mt);
    if (FAILED(hr)) return hr;
    (void)IMFMediaType_SetGUID(out_mt, &K_MF_MT_MAJOR_TYPE, &K_MF_MEDIATYPE_VIDEO);
    (void)IMFMediaType_SetGUID(out_mt, &K_MF_MT_SUBTYPE, &K_MF_VIDEO_NV12);
    hr = IMFSourceReader_SetCurrentMediaType(im->reader, im->stream_idx, NULL, out_mt);
    IMFMediaType_Release(out_mt);
    if (FAILED(hr)) return hr;

    hr = IMFSourceReader_GetCurrentMediaType(im->reader, im->stream_idx, &cur_mt);
    if (SUCCEEDED(hr) && cur_mt != NULL) {
        if (SUCCEEDED(IMFMediaType_GetUINT64(cur_mt, &K_MF_MT_FRAME_SIZE, &fsize))) {
            im->coded_w = (uint32_t)(fsize >> 32);
            im->coded_h = (uint32_t)(fsize & 0xFFFFFFFFu);
        }
        if (SUCCEEDED(IMFMediaType_GetUINT32(cur_mt, &K_MF_MT_DEFAULT_STRIDE, &stride_u32))) {
            im->default_stride = (int32_t)stride_u32;
        }
        IMFMediaType_Release(cur_mt);
    }
    if (im->coded_w == 0u) im->coded_w = dec->track.width;
    if (im->coded_h == 0u) im->coded_h = dec->track.height;
    return S_OK;
}

static LnvResult win_mf_read_frame_(LnvMediaVideoDecoder *dec, LnvMediaVideoFrame **out_frame)
{
    WinMfVidImpl_ *im = (WinMfVidImpl_ *)dec->impl;
    WinVComScope_ com;
    LnvResult res = LNV_OK;

    *out_frame = NULL;
    if (im->pending_frame != NULL) {
        *out_frame = im->pending_frame;
        im->pending_frame = NULL;
        return LNV_OK;
    }
    if (!win_vcom_enter_(&com)) return LNV_ERR_IO;

    for (;;) {
        DWORD sflags = 0u;
        LONGLONG ts_100ns = 0;
        LONGLONG dur_100ns = 0;
        int64_t pts_ns;
        IMFSample *sample = NULL;
        IMFMediaBuffer *buf = NULL;
        HRESULT hr;

        hr = IMFSourceReader_ReadSample(im->reader, im->stream_idx, 0u, NULL, &sflags, &ts_100ns, &sample);
        if (FAILED(hr)) {
            res = (hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET)
                ? LNV_ERR_DEVICE_LOST : LNV_ERR_INVALID_DATA;
            break;
        }
        if ((sflags & MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED) != 0u) {
            IMFMediaType *mt = NULL;
            if (SUCCEEDED(IMFSourceReader_GetCurrentMediaType(im->reader, im->stream_idx, &mt)) && mt != NULL) {
                UINT64 fsize = 0u;
                UINT32 st = 0u;
                if (SUCCEEDED(IMFMediaType_GetUINT64(mt, &K_MF_MT_FRAME_SIZE, &fsize))) {
                    im->coded_w = (uint32_t)(fsize >> 32);
                    im->coded_h = (uint32_t)(fsize & 0xFFFFFFFFu);
                }
                if (SUCCEEDED(IMFMediaType_GetUINT32(mt, &K_MF_MT_DEFAULT_STRIDE, &st))) {
                    im->default_stride = (int32_t)st;
                } else {
                    im->default_stride = 0;
                }
                IMFMediaType_Release(mt);
            }
        }
        if ((sflags & MF_SOURCE_READERF_ENDOFSTREAM) != 0u) {
            if (sample != NULL) IMFSample_Release(sample);
            res = LNV_OK;
            break;
        }
        if (sample == NULL) continue;

        pts_ns = win_mf_picture_time_(im, ts_100ns);
        (void)IMFSample_GetSampleDuration(sample, &dur_100ns);
        hr = IMFSample_GetBufferByIndex(sample, 0u, &buf);
        if (FAILED(hr) || buf == NULL) {
            IMFSample_Release(sample);
            res = LNV_ERR_INVALID_DATA;
            break;
        }

        /* 1. Try DXVA zero-copy D3D11 surface path when DXGI Device Manager is active. */
        if (im->using_dxva) {
            IMFDXGIBuffer *dxgi_buf = NULL;
            if (SUCCEEDED(IMFMediaBuffer_QueryInterface(buf, &K_IID_IMFDXGIBUFFER_, (void **)&dxgi_buf)) && dxgi_buf != NULL) {
                ID3D11Texture2D *tex = NULL;
                UINT subidx = 0u;
                if (SUCCEEDED(IMFDXGIBuffer_GetResource(dxgi_buf, &K_IID_ID3D11TEX2D_, (void **)&tex)) && tex != NULL &&
                    SUCCEEDED(IMFDXGIBuffer_GetSubresourceIndex(dxgi_buf, &subidx))) {
                    uint32_t gw = 0u, gh = 0u;
                    LnvMediaVideoFrame *f;
                    WinMfGpuSurface_ *surf;
                    if (!lnv_media_nv12_clamp_dims_(dec->track.width, dec->track.height,
                                                    im->coded_w, im->coded_h, &gw, &gh)) {
                        ID3D11Texture2D_Release(tex);
                        IMFDXGIBuffer_Release(dxgi_buf);
                        IMFMediaBuffer_Release(buf);
                        IMFSample_Release(sample);
                        res = LNV_ERR_INVALID_DATA;
                        break;
                    }
                    f = (LnvMediaVideoFrame *)lnv_alloc(dec->alloc, sizeof(*f), LNV_ALIGNOF(LnvMediaVideoFrame));
                    surf = (WinMfGpuSurface_ *)lnv_alloc(dec->alloc, sizeof(*surf), LNV_ALIGNOF(WinMfGpuSurface_));
                    if (f == NULL || surf == NULL) {
                        if (f != NULL) lnv_free(dec->alloc, f, sizeof(*f), LNV_ALIGNOF(LnvMediaVideoFrame));
                        if (surf != NULL) lnv_free(dec->alloc, surf, sizeof(*surf), LNV_ALIGNOF(WinMfGpuSurface_));
                        ID3D11Texture2D_Release(tex);
                        IMFDXGIBuffer_Release(dxgi_buf);
                        IMFMediaBuffer_Release(buf);
                        IMFSample_Release(sample);
                        res = LNV_ERR_OUT_OF_MEMORY;
                        break;
                    }
                    memset(f, 0, sizeof(*f));
                    lnv_atomic_store_u32(&f->refcount, 1u, LNV_ORDER_RELAXED);
                    f->alloc = dec->alloc;
                    f->info.pts_ns = pts_ns;
                    f->info.duration_ns = dur_100ns > 0 ? (int64_t)dur_100ns * 100LL : 0;
                    f->info.width = gw;
                    f->info.height = gh;
                    f->info.display_width = (dec->track.display_width == dec->track.width) ? gw : dec->track.display_width;
                    f->info.display_height = (dec->track.display_height == dec->track.height) ? gh : dec->track.display_height;
                    f->info.layout = LNV_YUV_LAYOUT_NV12;
                    f->info.color_space = dec->track.color_space;
                    f->info.is_gpu_backed = true;
                    f->info.gpu_generation = im->gpu_gen;
                    surf->alloc = dec->alloc;
                    surf->tex = tex; /* takes ownership of GetResource ref */
                    surf->subresource_index = subidx;
                    f->gpu_native = surf;
                    f->release_fn = win_mf_gpu_frame_release_;
                    *out_frame = f;

                    IMFDXGIBuffer_Release(dxgi_buf);
                    IMFMediaBuffer_Release(buf);
                    IMFSample_Release(sample);
                    res = LNV_OK;
                    break;
                }
                if (tex != NULL) ID3D11Texture2D_Release(tex);
                IMFDXGIBuffer_Release(dxgi_buf);
            }
        }

        /* 2. CPU NV12 buffer path (IMF2DBuffer2::Lock2DSize or flat IMFMediaBuffer::Lock, KI-109). */
        {
            uint32_t w = 0u, h = 0u;
            uint32_t cw, ch;
            uint32_t pw[3];
            uint32_t ph[3];
            uint32_t pbpp[3] = { 1u, 2u, 0u };
            uint8_t *dst_p[3] = { NULL, NULL, NULL };
            uint32_t dst_pitch[3] = { 0u, 0u, 0u };
            LnvMediaVideoFrameInfo fi;
            LnvMediaVideoFrame *f;
            IMF2DBuffer2 *buf2d2 = NULL;
            bool locked_2d2 = false;
            bool locked_flat = false;
            bool have_span = false;
            BYTE *scan0 = NULL;
            LONG pitch = 0;
            size_t src_len = 0u;

            if (!lnv_media_nv12_clamp_dims_(dec->track.width, dec->track.height,
                                            im->coded_w, im->coded_h, &w, &h)) {
                IMFMediaBuffer_Release(buf);
                IMFSample_Release(sample);
                res = LNV_ERR_INVALID_DATA;
                break;
            }
            cw = (w + 1u) / 2u;
            ch = (h + 1u) / 2u;
            pw[0] = w;  pw[1] = cw; pw[2] = 0u;
            ph[0] = h;  ph[1] = ch; ph[2] = 0u;

            memset(&fi, 0, sizeof(fi));
            fi.pts_ns = pts_ns;
            fi.duration_ns = dur_100ns > 0 ? (int64_t)dur_100ns * 100LL : 0;
            fi.width = w;
            fi.height = h;
            fi.display_width = (dec->track.display_width == dec->track.width) ? w : dec->track.display_width;
            fi.display_height = (dec->track.display_height == dec->track.height) ? h : dec->track.display_height;
            fi.layout = LNV_YUV_LAYOUT_NV12;
            fi.color_space = dec->track.color_space;
            fi.is_gpu_backed = false;
            fi.gpu_generation = 0u;

            if (SUCCEEDED(IMFMediaBuffer_QueryInterface(buf, &K_IID_IMF2DBUFFER2_, (void **)&buf2d2)) && buf2d2 != NULL) {
                BYTE *buf_start = NULL;
                DWORD buf_len = 0u;
                if (SUCCEEDED(IMF2DBuffer2_Lock2DSize(buf2d2, MF2DBuffer_LockFlags_Read,
                                                      &scan0, &pitch, &buf_start, &buf_len))) {
                    locked_2d2 = true;
                    if (scan0 != NULL && buf_start != NULL &&
                        lnv_media_nv12_subspan_((const uint8_t *)buf_start, (size_t)buf_len,
                                                (const uint8_t *)scan0, &src_len)) {
                        have_span = true;
                    }
                } else {
                    IMF2DBuffer2_Release(buf2d2);
                    buf2d2 = NULL;
                }
            }
            if (!locked_2d2) {
                DWORD max_len = 0u;
                DWORD cur_len = 0u;
                hr = IMFMediaBuffer_Lock(buf, &scan0, &max_len, &cur_len);
                if (SUCCEEDED(hr)) {
                    locked_flat = true;
                    if (scan0 != NULL) {
                        src_len = (size_t)cur_len;
                        if (im->default_stride != 0) {
                            pitch = (LONG)im->default_stride;
                            have_span = true;
                        } else if (im->coded_w <= (uint32_t)INT32_MAX) {
                            pitch = (LONG)im->coded_w;
                            have_span = true;
                        }
                    }
                }
            }

            if (!have_span ||
                !lnv_media_nv12_validate_src_((const uint8_t *)scan0, src_len,
                                              (int32_t)pitch, im->coded_h, w, h, NULL)) {
                res = LNV_ERR_INVALID_DATA;
            } else {
                f = lnv_media_video_frame_alloc_cpu_(dec->alloc, &fi, pw, ph, pbpp, 2u, dst_p, dst_pitch);
                if (f == NULL) {
                    res = LNV_ERR_OUT_OF_MEMORY;
                } else if (!lnv_media_nv12_copy_checked_((const uint8_t *)scan0, src_len,
                                                         (int32_t)pitch, im->coded_h, w, h,
                                                         dst_p[0], dst_pitch[0],
                                                         dst_p[1], dst_pitch[1])) {
                    lnv_media_video_frame_release(f);
                    res = LNV_ERR_INVALID_DATA;
                } else {
                    *out_frame = f;
                    res = LNV_OK;
                }
            }

            if (locked_2d2) {
                (void)IMF2DBuffer2_Unlock2D(buf2d2);
                IMF2DBuffer2_Release(buf2d2);
            } else if (locked_flat) {
                (void)IMFMediaBuffer_Unlock(buf);
            }
            IMFMediaBuffer_Release(buf);
            IMFSample_Release(sample);
            break;
        }
    }

    win_vcom_leave_(&com);
    return res;
}

static LnvResult win_mf_seek_(LnvMediaVideoDecoder *dec, int64_t target_ns, LnvMediaSeekMode mode,
                              int64_t *out_actual_ns)
{
    WinMfVidImpl_ *im = (WinMfVidImpl_ *)dec->impl;
    WinVComScope_ com;
    PROPVARIANT pv;
    HRESULT hr;
    int64_t key_ns, raw_ns;
    bool cut = false;
    uint32_t i, key = 0u;

    if (im->pending_frame != NULL) {
        lnv_media_video_frame_release(im->pending_frame);
        im->pending_frame = NULL;
    }
    for (i = 0u; i < im->table->count; ++i) {
        const LnvMediaVideoSample_ *s = &im->table->samples[i];
        if (s->is_keyframe && s->pts_ns <= target_ns) key = i;
    }
    key_ns = im->table->count > 0u ? im->table->samples[key].pts_ns : target_ns;
    if (!im->shift_known) {
        LnvMediaVideoFrame *f = NULL;
        LnvResult r = win_mf_read_frame_(dec, &f);
        lnv_media_video_frame_release(f);
        if (r != LNV_OK) return r;
    }
    if (!win_vcom_enter_(&com)) return LNV_ERR_IO;

    raw_ns = key_ns + im->time_shift + LNV_MFV_ROUNDING_NS;
    if (raw_ns < 0) raw_ns = 0;
    /* A position behind the length is refused, and the length may be that of the edit list, which starts later. */
    PropVariantInit(&pv);
    hr = IMFSourceReader_GetPresentationAttribute(im->reader, (DWORD)MF_SOURCE_READER_MEDIASOURCE, &MF_PD_DURATION, &pv);
    if (SUCCEEDED(hr) && pv.vt == VT_UI8 && pv.uhVal.QuadPart < (ULONGLONG)(raw_ns / 100LL)) {
        raw_ns = (int64_t)pv.uhVal.QuadPart * 100LL;
        cut = true;
    }
    (void)PropVariantClear(&pv);
    PropVariantInit(&pv);
    pv.vt = VT_I8;
    pv.hVal.QuadPart = raw_ns / 100LL;
    hr = IMFSourceReader_SetCurrentPosition(im->reader, &K_GUID_NULL_, &pv);
    (void)PropVariantClear(&pv);
    win_vcom_leave_(&com);
    if (FAILED(hr)) return LNV_ERR_IO;

    if (mode == LNV_MEDIA_SEEK_FAST && !cut) {
        if (out_actual_ns != NULL) *out_actual_ns = key_ns;
        return LNV_OK;
    }
    if (mode == LNV_MEDIA_SEEK_FAST) target_ns = key_ns; /* it begins with an earlier picture: go on from there */

    /* EXACT seek: decode & discard until pts >= target_ns. */
    {
        LnvMediaVideoFrame *last = NULL;
        for (;;) {
            LnvMediaVideoFrame *f = NULL;
            LnvResult r = win_mf_read_frame_(dec, &f);
            if (r != LNV_OK) {
                if (last != NULL) lnv_media_video_frame_release(last);
                return r;
            }
            if (f == NULL) {
                im->pending_frame = last;
                if (out_actual_ns != NULL) *out_actual_ns = (last != NULL) ? last->info.pts_ns : target_ns;
                return LNV_OK;
            }
            if (f->info.pts_ns >= target_ns - LNV_MFV_ROUNDING_NS) {
                if (last != NULL) lnv_media_video_frame_release(last);
                im->pending_frame = f;
                if (out_actual_ns != NULL) *out_actual_ns = f->info.pts_ns;
                return LNV_OK;
            }
            if (last != NULL) lnv_media_video_frame_release(last);
            last = f;
        }
    }
}

static void win_mf_destroy_(LnvMediaVideoDecoder *dec)
{
    WinMfVidImpl_ *im = (WinMfVidImpl_ *)dec->impl;
    WinVComScope_ com;
    if (im == NULL) return;
    if (im->pending_frame != NULL) {
        lnv_media_video_frame_release(im->pending_frame);
        im->pending_frame = NULL;
    }
    mfv_detach_(im->bs); /* MF may still hold the stream after the reader is released */
    if (win_vcom_enter_(&com)) {
        if (im->reader != NULL) IMFSourceReader_Release(im->reader);
        if (im->dxgi_mgr != NULL) IMFDXGIDeviceManager_Release(im->dxgi_mgr);
        if (im->bs != NULL) IMFByteStream_Release((IMFByteStream *)im->bs);
        win_mfv_close_(&im->rt);
        win_vcom_leave_(&com);
    }
    lnv_free(dec->alloc, im, sizeof(*im), LNV_ALIGNOF(WinMfVidImpl_));
    dec->impl = NULL;
}

static const LnvMediaVideoDecoderVtbl_ K_LNV_MF_VID_VTBL_ = {
    win_mf_read_frame_,
    win_mf_seek_,
    win_mf_destroy_
};

LnvResult lnv_media_mf_video_create_(LnvMediaVideoDecoder *dec, const LnvMediaVideoDecoderDesc *desc)
{
    WinMfVidImpl_ *im;
    WinVComScope_ com;
    bool want_hw = desc->prefer_hardware;
    bool try_dxva = false;
    LnvMediaHwFallbackReason fb = LNV_MEDIA_HW_FALLBACK_NONE;
    HRESULT hr;

    if (strcmp(dec->source->container_name, "mp4") != 0) {
        return lnv_context_fail(dec->ctx, LNV_ERR_UNSUPPORTED,
                                "media/mf: container '%s' is not supported by Media Foundation video decoder",
                                dec->source->container_name);
    }

    if (want_hw) {
        if (desc->gpu == NULL) {
            fb = LNV_MEDIA_HW_FALLBACK_NO_GPU;
#if defined(LNV_HAS_GPU)
        } else if (lnv_gpu_device_backend(desc->gpu) != LNV_GPU_BACKEND_D3D11) {
            fb = LNV_MEDIA_HW_FALLBACK_API_MISMATCH;
        } else {
            ID3D11Device *d3d = lnv_gpu_d3d11_device(desc->gpu);
            if (!win_d3d11_is_mt_protected_(d3d)) {
                /* RFC-0019 §1.4: NEVER mutate host device's multithread protection; fall back to CPU upload. */
                fb = LNV_MEDIA_HW_FALLBACK_DEVICE_NOT_MULTITHREAD;
            } else {
                try_dxva = true;
            }
        }
#else
        } else {
            fb = LNV_MEDIA_HW_FALLBACK_NO_GPU;
        }
#endif
    }

    if (!try_dxva && want_hw && !desc->allow_software_fallback) {
        return lnv_context_fail(dec->ctx, LNV_ERR_UNSUPPORTED,
                                "media/mf: hardware video decode unavailable (reason=%u) and software fallback disabled",
                                (unsigned)fb);
    }

    im = (WinMfVidImpl_ *)lnv_alloc(dec->alloc, sizeof(*im), LNV_ALIGNOF(WinMfVidImpl_));
    if (im == NULL) return LNV_ERR_OUT_OF_MEMORY;
    memset(im, 0, sizeof(*im));
    im->table = &dec->source->video_tables[dec->track_index];

    if (!win_vcom_enter_(&com)) {
        lnv_free(dec->alloc, im, sizeof(*im), LNV_ALIGNOF(WinMfVidImpl_));
        return LNV_ERR_UNSUPPORTED;
    }
    if (!win_mfv_open_(&im->rt)) {
        win_vcom_leave_(&com);
        lnv_free(dec->alloc, im, sizeof(*im), LNV_ALIGNOF(WinMfVidImpl_));
        return lnv_context_fail(dec->ctx, LNV_ERR_UNSUPPORTED, "media/mf: Media Foundation unavailable");
    }

    hr = win_mf_open_reader_(im, dec, try_dxva);
    if (FAILED(hr) && try_dxva && desc->allow_software_fallback) {
        /* Fallback to software MF reader when DXVA initialization fails. */
        if (im->reader != NULL) { IMFSourceReader_Release(im->reader); im->reader = NULL; }
        if (im->dxgi_mgr != NULL) { IMFDXGIDeviceManager_Release(im->dxgi_mgr); im->dxgi_mgr = NULL; }
        if (im->bs != NULL) {
            mfv_detach_(im->bs);
            IMFByteStream_Release((IMFByteStream *)im->bs);
            im->bs = NULL;
        }
        im->using_dxva = false;
        fb = LNV_MEDIA_HW_FALLBACK_DRIVER_ERROR;
        hr = win_mf_open_reader_(im, dec, false);
    }
    win_vcom_leave_(&com);

    if (FAILED(hr)) {
        dec->impl = im;
        win_mf_destroy_(dec);
        return lnv_context_fail(dec->ctx, LNV_ERR_UNSUPPORTED,
                                "media/mf: IMFSourceReader failed (HRESULT 0x%08lX)", (unsigned long)hr);
    }

    dec->vtbl = &K_LNV_MF_VID_VTBL_;
    dec->impl = im;
    dec->decode_info.active_layer = LNV_MEDIA_LAYER_PLATFORM;
    dec->decode_info.hardware_active = im->using_dxva;
    dec->decode_info.zero_copy_active = im->using_dxva;
    dec->decode_info.fallback_reason = im->using_dxva ? LNV_MEDIA_HW_FALLBACK_NONE : fb;
    snprintf(dec->decode_info.detail, sizeof(dec->decode_info.detail), "%s",
             im->using_dxva ? "mf-d3d11-dxva" : "mf-sw");
    return LNV_OK;
}

#else /* !WIN32 || !LNV_MEDIA_HAS_PLATFORM */

void lnv_media_mf_video_probe_caps_(LnvContext *ctx, const LnvGpuDevice *gpu,
                                    const LnvMediaVideoCapsQuery *query,
                                    LnvMediaVideoCaps *out_caps)
{
    (void)ctx;
    (void)gpu;
    (void)query;
    (void)out_caps;
}

LnvResult lnv_media_mf_video_create_(LnvMediaVideoDecoder *dec, const LnvMediaVideoDecoderDesc *desc)
{
    (void)desc;
    return lnv_context_fail(dec->ctx, LNV_ERR_UNSUPPORTED,
                            "media: platform video decoder for this OS is scheduled in T4-MED-04");
}

#endif /* LNV_MEDIA_HAS_PLATFORM && _WIN32 */
