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
 *   - The reader works asynchronously, so that waiting for a picture has an end. One that does not answer is replaced
 *     (KI-364).
 */
#include "media_internal.h"

#if defined(LNV_MEDIA_HAS_PLATFORM) && defined(_WIN32)

#include "media_mf_internal.h"
#include "lunivect/core/thread.h"

/* Local GUID constants (zero static linkage to mfuuid.lib / mfplat.lib). */
static const GUID K_MF_MT_MAJOR_TYPE       = { 0x48eba18e, 0xf8c9, 0x4687, { 0xbf, 0x11, 0x0a, 0x74, 0xc9, 0xf9, 0x6a, 0x8f } };
static const GUID K_MF_MT_SUBTYPE          = { 0xf7e34c9a, 0x42e8, 0x4714, { 0xb7, 0x4b, 0xcb, 0x29, 0xd7, 0x2c, 0x35, 0xe5 } };
static const GUID K_MF_MT_FRAME_SIZE       = { 0x1652c33d, 0xd6b2, 0x4012, { 0xb8, 0x34, 0x72, 0x03, 0x08, 0x49, 0xa3, 0x7d } };
static const GUID K_MF_MT_DEFAULT_STRIDE   = { 0x644b4e48, 0x1e02, 0x4516, { 0xb0, 0xeb, 0xc0, 0x1c, 0xa9, 0xd4, 0x9a, 0xc6 } };
static const GUID K_MF_MEDIATYPE_VIDEO     = { 0x73646976, 0x0000, 0x0010, { 0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71 } };
static const GUID K_MF_VIDEO_NV12          = { 0x3231564e, 0x0000, 0x0010, { 0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71 } };
static const GUID K_MF_VIDEO_P010          = { 0x30313050, 0x0000, 0x0010, { 0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71 } };
#define LNV_MF_PRIMARIES_DISPLAY_P3 13u   /* MFVideoPrimaries_Display_P3: not in older headers */
static const GUID K_MF_MT_PRIMARIES        = { 0xdbfbe4d7, 0x0740, 0x4ee0, { 0x81, 0x92, 0x85, 0x0a, 0xb0, 0xe2, 0x19, 0x35 } };
static const GUID K_MF_MT_TRANSFER         = { 0x5fb0fce9, 0xbe5c, 0x4935, { 0xa8, 0x11, 0xec, 0x83, 0x8f, 0x8e, 0xed, 0x93 } };
static const GUID K_MF_MT_YUV_MATRIX       = { 0x3e23d450, 0x2c75, 0x4d25, { 0xa0, 0x0e, 0xb9, 0x16, 0x70, 0xd1, 0x23, 0x27 } };
static const GUID K_MF_MT_NOMINAL_RANGE    = { 0xc21b8ee5, 0xb956, 0x4071, { 0x8d, 0xaf, 0x32, 0x5e, 0xdf, 0x5c, 0xab, 0x11 } };
static const GUID K_MF_MT_MAX_CONTENT      = { 0x50253128, 0xc110, 0x4de4, { 0x98, 0xae, 0x46, 0xa3, 0x24, 0xfa, 0xe6, 0xda } };
static const GUID K_MF_MT_MAX_MASTERING    = { 0xd6c6b997, 0x272f, 0x4ca1, { 0x8d, 0x00, 0x80, 0x42, 0x11, 0x1a, 0x0f, 0xf6 } };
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
static const GUID K_IID_READER_CALLBACK_  = { 0xdeec8d99, 0xfa1d, 0x4d82, { 0x84, 0xc2, 0x2c, 0x89, 0x69, 0x94, 0x48, 0x67 } };
static const GUID K_MF_SR_ASYNC_CALLBACK  = { 0x1e3dbeac, 0xbb43, 0x4c35, { 0xb5, 0x07, 0xcd, 0x64, 0x44, 0x64, 0xc9, 0x65 } };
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

/* Pictures that take long come from slow decoders, so the first one is not short; a lost request is a still picture for so
 * long. The second one is for the answer to a request from before a jump, which is not needed any more: a new reader is ready
 * in some 50 ms. */
#define LNV_MFV_ANSWER_NS 2000000000LL
#define LNV_MFV_HURRY_NS  300000000LL

static void (*win_mfv_patch_)(WinMfVidRt_ *rt, void *user);
static void *win_mfv_patch_user_;

void lnv_media_mf_video_patch_for_test_(void (*patch)(WinMfVidRt_ *rt, void *user), void *user)
{
    win_mfv_patch_ = patch;
    win_mfv_patch_user_ = user;
}

/* The decoder has a fixed number of places for pictures, and uses one again as soon as its sample is released. So a picture
 * keeps its sample. But the application must not hold all of the places. On Windows 11 there are nine for the smallest H.264
 * films, eight more than the pictures that the film refers to; MF_SA_MINIMUM_OUTPUT_SAMPLE_COUNT changes nothing. With eight
 * of nine held, the reader does not answer any more. With seven of ten it goes on answering, but IMFSourceReader::Release
 * never returns. With six held both were fine for all of 15 films (NVIDIA). With the software device of the system there is an
 * error after a second instead. So only the newest pictures stay in their places, and the others are copied to textures of our
 * own. All of them are before the reader is released.
 *
 * How many may stay depends on what the decoder needs for itself (win_mf_may_stay_). Where that is not known, and there are too
 * few, the reader does not answer: after a tenth of a second all of them are copied, it goes on, and fewer stay from then on. */
#define LNV_MFV_IN_PLACE 6u          /* what a player holds that queues 4 pictures: those, the one it shows, the next one */
#define LNV_MFV_ROOM_NS  100000000LL /* so long without an answer: the pictures may be in the way */
#define LNV_MFV_ROOMED_NS 20000000LL /* if it answers so soon when they are not, they were */
#define LNV_MFV_LET_GO_NS 1000000000LL /* so long may releasing a reader take before the pictures give up their places */
#define LNV_MFV_SPARES   4u           /* so many textures of pictures that are gone wait for the next ones */
#define LNV_MFV_SPARE_NS 1000000000LL /* and for so long after the last one that was needed */

static HRESULT WINAPI mfv_device_reason_(ID3D11Device *device) { return ID3D11Device_GetDeviceRemovedReason(device); }

static HRESULT WINAPI mfv_texture_(ID3D11Device *device, const D3D11_TEXTURE2D_DESC *desc, ID3D11Texture2D **out)
{
    return ID3D11Device_CreateTexture2D(device, desc, NULL, out);
}

/* An H.264 decoder on a GPU has all of its places in one texture. Others have a texture for each, and do not say how many. */
static uint32_t mfv_places_(ID3D11Texture2D *tex)
{
    D3D11_TEXTURE2D_DESC td;
    ID3D11Texture2D_GetDesc(tex, &td);
    return td.ArraySize;
}

static bool win_mfv_open_(WinMfVidRt_ *rt)
{
    memset(rt, 0, sizeof(*rt));
    rt->h_mfplat = (HMODULE)lnv_media_mf_module_(L"mfplat.dll");
    rt->h_mfreadwrite = (HMODULE)lnv_media_mf_module_(L"mfreadwrite.dll");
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
    rt->answer_ns = LNV_MFV_ANSWER_NS;
    rt->hurry_ns = LNV_MFV_HURRY_NS;
    rt->p_device_reason = mfv_device_reason_;
    rt->p_texture = mfv_texture_;
    rt->p_places = mfv_places_;
    rt->room_ns = LNV_MFV_ROOM_NS;
    rt->spare_ns = LNV_MFV_SPARE_NS;
    rt->in_place = LNV_MFV_IN_PLACE;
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

static LnvAtomicU32 mf_shared_count_;

uint32_t lnv_media_mf_shared_for_test_(void)
{
    return lnv_atomic_load_u32(&mf_shared_count_, LNV_ORDER_ACQUIRE);
}

void *lnv_media_mf_shared_alloc_(size_t size)
{
    void *p = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, size);
    if (p != NULL) (void)lnv_atomic_fetch_add_u32(&mf_shared_count_, 1u, LNV_ORDER_RELAXED);
    return p;
}

void *lnv_media_mf_module_(const wchar_t *name)
{
    HMODULE m = LoadLibraryExW(name, NULL, LOAD_LIBRARY_SEARCH_SYSTEM32), same = NULL;
    if (m != NULL && !GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_PIN | GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS, (LPCWSTR)(const void *)m, &same)) {
        FreeLibrary(m);
        m = NULL;
    }
    return m;
}

void lnv_media_mf_shared_free_(void *p)
{
    (void)HeapFree(GetProcessHeap(), 0u, p);
    (void)lnv_atomic_fetch_sub_u32(&mf_shared_count_, 1u, LNV_ORDER_RELEASE);
}

/* Media Foundation may keep the stream (and call it from its work queues) after the decoder is
 * destroyed, so the stream owns copies of the MF entry points it calls and is detached from the
 * reader before the decoder releases it: calls after that fail with MF_E_SHUTDOWN (as KI-066). */
typedef struct MfvByteStream_ {
    IMFByteStreamVtbl         *lpVtbl;
    IMFAttributesVtbl         *attrVtbl;
    LONG                       refcount;
    LnvMediaReader_           *reader;   /* NULL once detached */
    PFN_V_MFCreateAsyncResult_ p_MFCreateAsyncResult;
    PFN_V_MFInvokeCallback_    p_MFInvokeCallback;
    CRITICAL_SECTION           cs;
    QWORD                      pos;
    bool                       closed;
    int64_t                    trak_at; /* see lnv_mp4_stream_read_ */
    LnvAtomicU32               reading;  /* 1 while the file is read, which may take long */
    LnvAtomicU64               read_ns;  /* when that was done last */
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
        DeleteCriticalSection(&s->cs);
        lnv_media_mf_shared_free_(s);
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
    lnv_atomic_store_u32(&s->reading, 1u, LNV_ORDER_RELEASE);
    got = lnv_mp4_stream_read_(s->reader, s->pos, pb, cb, s->trak_at);
    lnv_atomic_store_u64(&s->read_ns, (uint64_t)lnv_time_now_ns(), LNV_ORDER_RELEASE);
    lnv_atomic_store_u32(&s->reading, 0u, LNV_ORDER_RELEASE);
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
    if (rc == 0u) lnv_media_mf_shared_free_(t);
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
    tok = (MfvReadToken_ *)lnv_media_mf_shared_alloc_(sizeof(*tok));
    if (tok == NULL) return E_OUTOFMEMORY;
    tok->lpVtbl = &K_MFV_TOKEN_VTBL_;
    tok->refcount = 1;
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

/* ---- What a reader answers to ---------------------------------------------------------------- */

/* The reader calls this on threads of the system, and holds a reference. It is a new one for each reader: what one that
 * was given up says later does not get into the pictures of the next one, nor into memory that is gone. */
typedef struct MfvInbox_ {
    IMFSourceReaderCallbackVtbl *lpVtbl;
    LONG                         refcount;
    LnvMutex                     mtx;      /* for what follows, but only the thread that decodes changes `asked` */
    LnvCondVar                   cv;
    bool                         asked;    /* there is a request, answered or not. Never again after the end */
    int64_t                      asked_ns;
    bool                         answered;
    int64_t                      answered_ns;
    HRESULT                      hr;
    DWORD                        flags;
    LONGLONG                     time_100ns;
    IMFSample                   *sample;   /* or NULL */
} MfvInbox_;

static HRESULT STDMETHODCALLTYPE mfvib_qi_(IMFSourceReaderCallback *This, REFIID riid, void **ppv)
{
    if (ppv == NULL) return E_POINTER;
    if (IsEqualGUID(riid, &K_IID_IUNKNOWN_) || IsEqualGUID(riid, &K_IID_READER_CALLBACK_)) {
        *ppv = This;
        InterlockedIncrement(&((MfvInbox_ *)This)->refcount);
        return S_OK;
    }
    *ppv = NULL;
    return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE mfvib_addref_(IMFSourceReaderCallback *This)
{
    return (ULONG)InterlockedIncrement(&((MfvInbox_ *)This)->refcount);
}

static ULONG STDMETHODCALLTYPE mfvib_release_(IMFSourceReaderCallback *This)
{
    MfvInbox_ *in = (MfvInbox_ *)This;
    const ULONG rc = (ULONG)InterlockedDecrement(&in->refcount);
    if (rc == 0u) {
        if (in->sample != NULL) IMFSample_Release(in->sample);
        lnv_cond_destroy(&in->cv);
        lnv_mutex_destroy(&in->mtx);
        lnv_media_mf_shared_free_(in);
    }
    return rc;
}

static HRESULT STDMETHODCALLTYPE mfvib_on_sample_(IMFSourceReaderCallback *This, HRESULT hr, DWORD stream, DWORD flags,
                                                  LONGLONG time_100ns, IMFSample *sample)
{
    MfvInbox_ *in = (MfvInbox_ *)This;
    (void)stream;
    lnv_mutex_lock(&in->mtx);
    if (in->asked && !in->answered) {
        in->answered = true;
        in->answered_ns = lnv_time_now_ns();
        in->hr = hr;
        in->flags = flags;
        in->time_100ns = time_100ns;
        in->sample = sample;
        if (sample != NULL) IMFSample_AddRef(sample);
        lnv_cond_signal(&in->cv);
    }
    lnv_mutex_unlock(&in->mtx);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE mfvib_on_flush_(IMFSourceReaderCallback *This, DWORD stream) { (void)This; (void)stream; return S_OK; }
static HRESULT STDMETHODCALLTYPE mfvib_on_event_(IMFSourceReaderCallback *This, DWORD stream, IMFMediaEvent *ev)
{
    (void)This; (void)stream; (void)ev;
    return S_OK;
}

static IMFSourceReaderCallbackVtbl K_MFV_INBOX_VTBL_ = {
    mfvib_qi_, mfvib_addref_, mfvib_release_, mfvib_on_sample_, mfvib_on_flush_, mfvib_on_event_
};

static MfvInbox_ *mfv_inbox_create_(void)
{
    MfvInbox_ *in = (MfvInbox_ *)lnv_media_mf_shared_alloc_(sizeof(*in));
    if (in == NULL) return NULL;
    if (lnv_mutex_init(&in->mtx) != LNV_OK) goto fail;
    if (lnv_cond_init(&in->cv) != LNV_OK) {
        lnv_mutex_destroy(&in->mtx);
        goto fail;
    }
    in->lpVtbl = &K_MFV_INBOX_VTBL_;
    in->refcount = 1;
    return in;
fail:
    lnv_media_mf_shared_free_(in);
    return NULL;
}

/* The end of a request: takes the answer, if there is one. The caller owns its sample. */
typedef struct MfvAnswer_ {
    HRESULT    hr;
    DWORD      flags;
    LONGLONG   time_100ns;
    IMFSample *sample;
} MfvAnswer_;

static void mfv_inbox_take_locked_(MfvInbox_ *in, MfvAnswer_ *out)
{
    out->hr = in->hr;
    out->flags = in->flags;
    out->time_100ns = in->time_100ns;
    out->sample = in->sample;
    in->sample = NULL;
    in->asked = false;
    in->answered = false;
}

/* The decoder's reference goes. The reader may still have one, and call. */
static void mfv_inbox_close_(MfvInbox_ *in)
{
    MfvAnswer_ last;
    lnv_mutex_lock(&in->mtx);
    mfv_inbox_take_locked_(in, &last);
    lnv_mutex_unlock(&in->mtx);
    if (last.sample != NULL) IMFSample_Release(last.sample);
    (void)mfvib_release_((IMFSourceReaderCallback *)in);
}

/* ---- GPU Zero-Copy Surface Wrapper ---------------------------------------------------------- */

/* What a decoder shares with the pictures on the GPU that it has given out, which may live longer. */
typedef struct MfvPlaces_ {
    LnvAtomicU32             refcount;
    const LnvAllocator      *alloc;
    PFN_V_Texture_           p_texture;
    int64_t                  spare_ns;
    /* For what follows and for all of the surfaces: pictures are released on any thread. Nothing of the system is called with
     * it, only references are taken: a host may use the lock of the device around calls to us. */
    LnvMutex                 mtx;
    struct WinMfGpuSurface_ *first; /* the pictures that are in a place of the decoder, the oldest one first */
    struct WinMfGpuSurface_ *last;
    uint32_t                 count;
    uint32_t                 leaving; /* so many samples are with threads that will release them any moment */
    struct WinMfGpuSurface_ *spare;   /* what is left of pictures that are gone and had a texture of our own: by `next` */
    uint32_t                 spares;
    bool                     closed;  /* the decoder is gone */
    /* Only for the thread that decodes: */
    ID3D11Texture2D         *unused;   /* made for a picture that was released meanwhile */
    int64_t                  moved_ns; /* when the last picture was moved */
} MfvPlaces_;

typedef struct WinMfGpuSurface_ {
    MfvPlaces_              *home;
    struct WinMfGpuSurface_ *prev, *next; /* only with a sample, or as a spare one */
    IMFSample               *sample;      /* keeps the place. NULL: the texture is our own, or no decoder writes to it any more */
    ID3D11Texture2D         *tex;
    uint32_t                 subresource_index;
    bool                     own;
} WinMfGpuSurface_;

static MfvPlaces_ *mfv_places_create_(const LnvAllocator *alloc, const WinMfVidRt_ *rt)
{
    MfvPlaces_ *h = (MfvPlaces_ *)lnv_alloc(alloc, sizeof(*h), LNV_ALIGNOF(MfvPlaces_));
    if (h == NULL) return NULL;
    memset(h, 0, sizeof(*h));
    if (lnv_mutex_init(&h->mtx) != LNV_OK) {
        lnv_free(alloc, h, sizeof(*h), LNV_ALIGNOF(MfvPlaces_));
        return NULL;
    }
    h->alloc = alloc;
    h->p_texture = rt->p_texture;
    h->spare_ns = rt->spare_ns;
    lnv_atomic_store_u32(&h->refcount, 1u, LNV_ORDER_RELAXED);
    return h;
}

/* The texture of a spare one, if there are more than `keep`. */
static ID3D11Texture2D *mfv_places_take_spare_(MfvPlaces_ *h, uint32_t keep)
{
    WinMfGpuSurface_ *s = NULL;
    ID3D11Texture2D *tex;
    lnv_mutex_lock(&h->mtx);
    if (h->spares > keep) {
        s = h->spare;
        h->spare = s->next;
        h->spares--;
    }
    lnv_mutex_unlock(&h->mtx);
    if (s == NULL) return NULL;
    tex = s->tex;
    lnv_free(h->alloc, s, sizeof(*s), LNV_ALIGNOF(WinMfGpuSurface_));
    return tex;
}

static void mfv_places_trim_(MfvPlaces_ *h, uint32_t keep)
{
    ID3D11Texture2D *tex;
    while ((tex = mfv_places_take_spare_(h, keep)) != NULL) ID3D11Texture2D_Release(tex);
}

/* Gives back the memory that no picture needs, but not at once what the next one may need. On the thread that decodes. */
static void mfv_places_tidy_(MfvPlaces_ *h)
{
    const bool busy = lnv_time_now_ns() - h->moved_ns < h->spare_ns;
    if (!busy && h->unused != NULL) {
        ID3D11Texture2D_Release(h->unused);
        h->unused = NULL;
    }
    mfv_places_trim_(h, busy ? LNV_MFV_SPARES : 0u);
}

static void mfv_places_release_(MfvPlaces_ *h)
{
    if (h == NULL || lnv_atomic_fetch_sub_u32(&h->refcount, 1u, LNV_ORDER_ACQ_REL) != 1u) return;
    lnv_mutex_destroy(&h->mtx);
    lnv_free(h->alloc, h, sizeof(*h), LNV_ALIGNOF(MfvPlaces_));
}

static void mfv_places_add_locked_(MfvPlaces_ *h, WinMfGpuSurface_ *s)
{
    s->prev = h->last;
    s->next = NULL;
    if (h->last != NULL) h->last->next = s;
    else h->first = s;
    h->last = s;
    h->count++;
}

/* The place is free as soon as the caller releases the sample. */
static IMFSample *mfv_places_leave_locked_(MfvPlaces_ *h, WinMfGpuSurface_ *s)
{
    IMFSample *sample = s->sample;
    if (s->prev != NULL) s->prev->next = s->next;
    else h->first = s->next;
    if (s->next != NULL) s->next->prev = s->prev;
    else h->last = s->prev;
    s->prev = s->next = NULL;
    h->count--;
    s->sample = NULL;
    return sample;
}

/* A picture with a texture of our own is gone. The texture is left to the thread that decodes: to release it can take the lock
 * of the device, which another thread may have that waits for what this one holds, such as the lock of the player. */
static void mfv_places_spare_(MfvPlaces_ *h, WinMfGpuSurface_ *s)
{
    lnv_mutex_lock(&h->mtx);
    if (!h->closed) {
        s->next = h->spare;
        h->spare = s;
        h->spares++;
        s = NULL;
    }
    lnv_mutex_unlock(&h->mtx);
    if (s == NULL) return;
    ID3D11Texture2D_Release(s->tex);
    lnv_free(h->alloc, s, sizeof(*s), LNV_ALIGNOF(WinMfGpuSurface_));
}

/* A texture for one picture like that in `like`. */
static ID3D11Texture2D *mfv_places_texture_(MfvPlaces_ *h, ID3D11Device *device, ID3D11Texture2D *like)
{
    D3D11_TEXTURE2D_DESC want, td;
    ID3D11Texture2D *tex;
    ID3D11Texture2D_GetDesc(like, &want);
    for (;;) {
        tex = h->unused;
        h->unused = NULL;
        if (tex == NULL) tex = mfv_places_take_spare_(h, 0u);
        if (tex == NULL) break;
        ID3D11Texture2D_GetDesc(tex, &td);
        if (td.Width == want.Width && td.Height == want.Height && td.Format == want.Format) return tex;
        ID3D11Texture2D_Release(tex);
    }
    memset(&td, 0, sizeof(td));
    td.Width = want.Width;
    td.Height = want.Height;
    td.MipLevels = 1u;
    td.ArraySize = 1u;
    td.Format = want.Format;
    td.SampleDesc.Count = 1u;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    return SUCCEEDED(h->p_texture(device, &td, &tex)) ? tex : NULL;
}

/* Copies the oldest pictures until only `stay` of them are in places of the decoder. False: there is no memory for that.
 * This is on the thread that decodes, which alone adds pictures, while the owner of the device may draw. Its context is
 * protected for that, or there would be no decoding on the GPU (win_d3d11_is_mt_protected_), and a copy changes nothing that
 * is set for drawing. */
static bool mfv_places_clear_(MfvPlaces_ *h, ID3D11Device *device, uint32_t stay)
{
    ID3D11DeviceContext *dctx = NULL;
    bool ok = true;
    while (ok) {
        WinMfGpuSurface_ *s, *at;
        ID3D11Texture2D *tex = NULL, *own;
        IMFSample *sample = NULL, *left = NULL;
        uint32_t sub = 0u;
        lnv_mutex_lock(&h->mtx);
        s = h->count > stay ? h->first : NULL;
        if (s != NULL) { /* it may be released while it is copied */
            tex = s->tex;
            sample = s->sample;
            sub = s->subresource_index;
            ID3D11Texture2D_AddRef(tex);
            IMFSample_AddRef(sample);
        }
        lnv_mutex_unlock(&h->mtx);
        if (s == NULL) break;

        own = mfv_places_texture_(h, device, tex);
        if (own != NULL) {
            if (dctx == NULL) ID3D11Device_GetImmediateContext(device, &dctx);
            ID3D11DeviceContext_CopySubresourceRegion(dctx, (ID3D11Resource *)own, 0u, 0u, 0u, 0u, (ID3D11Resource *)tex, sub, NULL);
            h->moved_ns = lnv_time_now_ns();
        }
        lnv_mutex_lock(&h->mtx);
        for (at = h->first; at != NULL && at != s; at = at->next) {}
        if (at != NULL && own != NULL) {
            s->tex = own;
            s->subresource_index = 0u;
            s->own = true;
            left = mfv_places_leave_locked_(h, s);
        }
        lnv_mutex_unlock(&h->mtx);
        ok = at == NULL || own != NULL;
        if (left != NULL) {
            ID3D11Texture2D_Release(tex); /* what the picture had */
            IMFSample_Release(left);
        } else if (own != NULL) {
            h->unused = own;
        }
        ID3D11Texture2D_Release(tex);
        IMFSample_Release(sample);
    }
    if (dctx != NULL) ID3D11DeviceContext_Release(dctx);
    mfv_places_tidy_(h);
    return ok;
}

/* The pictures stay where they are, and the decoder may have the places. */
static void mfv_places_let_go_(MfvPlaces_ *h)
{
    for (;;) {
        IMFSample *sample;
        lnv_mutex_lock(&h->mtx);
        sample = h->first != NULL ? mfv_places_leave_locked_(h, h->first) : NULL;
        lnv_mutex_unlock(&h->mtx);
        if (sample == NULL) return;
        IMFSample_Release(sample);
    }
}

/* Another thread than the one that decodes has counted the sample in `leaving`. */
static void mfv_places_left_(MfvPlaces_ *h, IMFSample *sample)
{
    IMFSample_Release(sample);
    lnv_mutex_lock(&h->mtx);
    h->leaving--;
    lnv_mutex_unlock(&h->mtx);
}

/* The decoder is gone, and nobody will need or release a spare texture any more. The code that a sample is released with goes
 * with Media Foundation, so a thread that is at it has to be done first: some microseconds, if the computer lets it run. */
static void mfv_places_close_(MfvPlaces_ *h)
{
    bool leaving = true;
    if (h == NULL) return;
    while (leaving) {
        lnv_mutex_lock(&h->mtx);
        h->closed = true;
        leaving = h->leaving != 0u;
        lnv_mutex_unlock(&h->mtx);
        if (leaving) lnv_sleep_ns(100000);
    }
    mfv_places_trim_(h, 0u);
    if (h->unused != NULL) ID3D11Texture2D_Release(h->unused);
    mfv_places_release_(h);
}

static void win_mf_gpu_frame_release_(LnvMediaVideoFrame *frame)
{
    WinMfGpuSurface_ *surf = (WinMfGpuSurface_ *)frame->gpu_native;
    IMFSample *sample;
    MfvPlaces_ *h;
    if (surf == NULL) return;
    h = surf->home;
    lnv_mutex_lock(&h->mtx);
    sample = surf->sample != NULL ? mfv_places_leave_locked_(h, surf) : NULL;
    if (sample != NULL) h->leaving++;
    lnv_mutex_unlock(&h->mtx);
    if (sample != NULL) mfv_places_left_(h, sample);
    if (surf->own) {
        mfv_places_spare_(h, surf);
    } else {
        ID3D11Texture2D_Release(surf->tex);
        lnv_free(h->alloc, surf, sizeof(*surf), LNV_ALIGNOF(WinMfGpuSurface_));
    }
    frame->gpu_native = NULL;
    mfv_places_release_(h);
}

LnvResult lnv_media_mf_frame_copy_d3d11_(const LnvMediaVideoFrame *frame, LnvGpuDevice *gpu,
                                         struct ID3D11Texture2D *dst_nv12)
{
#if defined(LNV_HAS_GPU)
    WinMfGpuSurface_ *surf;
    ID3D11DeviceContext *dctx;
    D3D11_TEXTURE2D_DESC from, to;
    D3D11_BOX box;
    ID3D11Texture2D *tex;
    IMFSample *sample;
    uint32_t sub;
    if (frame == NULL || gpu == NULL || dst_nv12 == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (!frame->info.is_gpu_backed || frame->gpu_native == NULL) return LNV_ERR_UNSUPPORTED;
    if (lnv_gpu_device_backend(gpu) != LNV_GPU_BACKEND_D3D11) return LNV_ERR_UNSUPPORTED;
    if (lnv_gpu_device_is_lost(gpu)) return LNV_ERR_DEVICE_LOST;
    if (frame->info.gpu_generation != lnv_gpu_device_generation(gpu)) return LNV_ERR_DEVICE_LOST;
    surf = (WinMfGpuSurface_ *)frame->gpu_native;
    dctx = lnv_gpu_d3d11_context(gpu);
    if (dctx == NULL) return LNV_ERR_DEVICE_LOST;
    lnv_mutex_lock(&surf->home->mtx); /* the thread that decodes may be moving it to another texture */
    tex = surf->tex;
    sample = surf->sample;
    sub = surf->subresource_index;
    ID3D11Texture2D_AddRef(tex);
    if (sample != NULL) {
        IMFSample_AddRef(sample);
        surf->home->leaving++;
    }
    lnv_mutex_unlock(&surf->home->mtx);
    /* The decoder stores whole blocks, 1088 lines for 1080. What does not fit would be written behind the texture: the software
     * device of the system is lost then (KI-2173). 4:2:0 subresource copy boxes also require even bounds (KI-1247). */
    ID3D11Texture2D_GetDesc(dst_nv12, &to);
    ID3D11Texture2D_GetDesc(tex, &from);
    memset(&box, 0, sizeof(box));
    box.right = (to.Width < from.Width ? to.Width : from.Width) & ~1u;
    box.bottom = (to.Height < from.Height ? to.Height : from.Height) & ~1u;
    box.back = 1u;
    if (box.right > 0u && box.bottom > 0u) {
        ID3D11DeviceContext_CopySubresourceRegion(dctx, (ID3D11Resource *)dst_nv12, 0u, 0u, 0u, 0u,
                                                  (ID3D11Resource *)tex, sub, &box);
    }
    ID3D11Texture2D_Release(tex);
    if (sample != NULL) mfv_places_left_(surf->home, sample);
    return LNV_OK;
#else
    (void)frame; (void)gpu; (void)dst_nv12;
    return LNV_ERR_UNSUPPORTED;
#endif
}

/* ---- MF Video Decoder Instance -------------------------------------------------------------- */

/* What a reader needs to know to take the place of another. */
typedef struct MfvPlace_ {
    bool                  jumped;
    int64_t               jump_ns;    /* there, in the times of Media Foundation */
    bool                  has_last;   /* since then there was a picture; the last one was that at `last_ns` */
    int64_t               last_ns;
} MfvPlace_;

typedef struct WinMfVidImpl_ {
    WinMfVidRt_          rt;
    IMFDXGIDeviceManager *dxgi_mgr;
    ID3D11Device         *d3d;         /* that of `dxgi_mgr`, which holds it */
    MfvPlaces_           *places;      /* only with `d3d` */
    uint32_t              in_place;    /* so many pictures may stay in places of the decoder */
    bool                  counted;     /* the number of its places is known */
    uint32_t              roomed;      /* so many have left theirs because the reader took long; 0: none for this request */
    int64_t               roomed_ns;
    bool                  device_lost; /* a new reader on that device would only say that it takes no such pictures */
    MfvByteStream_       *bs;
    MfvInbox_            *inbox;
    IMFSourceReader      *reader;     /* NULL after one was given up: the next request opens another one */
    DWORD                 stream_idx;
    uint32_t              coded_w;
    uint32_t              coded_h;
    int32_t               default_stride;
    LnvYuvPixelLayout     layout;      /* NV12, or P010 for a film with 10 bits */
    LnvYuvColorSpace      color_space; /* what the file says, and what it does not from the system */
    LnvMediaVideoLight_   light;
    bool                  using_dxva;
    uint64_t              gpu_gen;
    LnvMediaVideoFrame   *pending_frame;

    const LnvMediaVideoSampleTable_ *table;
    int64_t               time_shift; /* what Media Foundation adds to the times in the table */
    bool                  shift_known;

    MfvPlace_             place;      /* where the reader has to be */
    bool                  placed;     /* it is there */
    bool                  cut;        /* the jump was to behind the length that it knows, so it begins earlier */
    bool                  skipping;   /* it began before the last picture: leave out what has been given already */
    bool                  eof_confirmed; /* early EOF was already retried once with a fresh reader (KI-2180) */
    uint32_t              silent;     /* so many readers in a row have not answered */
    int64_t               slowest_ns; /* of the answers so far */
} WinMfVidImpl_;

#define LNV_MFV_ROUNDING_NS 1000LL     /* the times of Media Foundation are cut to 100 ns */
#define LNV_MFV_LOOK_NS     10000000LL /* while it waits, the decoder looks so often whether it should give up */
#define LNV_MFV_READERS     3u         /* so many without an answer are an error; each is given twice the time */

/* The time of a picture in the file. The versions of Windows disagree about edit lists: a picture at 40 ms whose edit
 * starts there is at 40 (Windows 11), at 80 (Server 2022) or at 0 (Server 2025), and what is below 0 is cut to 0. So
 * the byte stream hides the edit list, and what is left is the same for all pictures. */
static int64_t win_mf_picture_time_(WinMfVidImpl_ *im, LONGLONG time_100ns)
{
    const int64_t raw_ns = lnv_media_time_ns_(time_100ns, 100);
    if (!im->shift_known) {
        im->time_shift = -lnv_media_video_shift_from_(im->table, raw_ns);
        im->shift_known = true;
    }
    return raw_ns - im->time_shift;
}

static VOID CALLBACK mfv_places_timer_(PTP_CALLBACK_INSTANCE instance, PVOID user, PTP_TIMER timer)
{
    (void)instance;
    (void)timer;
    mfv_places_let_go_((MfvPlaces_ *)user);
}

/* `held`: the pictures that are in places of the decoder because there was no memory for copies, or the device is lost. They
 * have to stay there until the reader is gone, or the decoder would write to them before it stops. But it may wait for a place
 * then, and for ever. So after a second they give up theirs: a wrong picture is better than that. */
static void win_mf_release_reader_(IMFSourceReader *reader, MfvPlaces_ *held)
{
    PTP_TIMER timer = NULL;
    if (held != NULL) {
        timer = CreateThreadpoolTimer(mfv_places_timer_, held, NULL);
        if (timer != NULL) {
            ULARGE_INTEGER due;
            FILETIME ft;
            due.QuadPart = 0u - (ULONGLONG)(LNV_MFV_LET_GO_NS / 100); /* negative: from now on */
            ft.dwLowDateTime = due.LowPart;
            ft.dwHighDateTime = due.HighPart;
            SetThreadpoolTimer(timer, &ft, 0u, 0u);
        } else {
            mfv_places_let_go_(held);
        }
    }
    IMFSourceReader_Release(reader);
    if (timer != NULL) {
        SetThreadpoolTimer(timer, NULL, 0u, 0u);
        WaitForThreadpoolTimerCallbacks(timer, TRUE);
        CloseThreadpoolTimer(timer);
    }
}

/* The old one is dead, or not needed any more. It lets go of all it has at once, also when it has lost a request: some ms. */
static void win_mf_close_reader_(WinMfVidImpl_ *im)
{
    bool left = false; /* there are pictures in places of the decoder */
    mfv_detach_(im->bs); /* MF may still hold the stream after the reader is released */
    if (im->places != NULL) left = im->d3d == NULL || !mfv_places_clear_(im->places, im->d3d, 0u);
    if (im->reader != NULL) win_mf_release_reader_(im->reader, left ? im->places : NULL);
    if (left) mfv_places_let_go_(im->places);
    if (im->inbox != NULL) mfv_inbox_close_(im->inbox);
    if (im->bs != NULL) IMFByteStream_Release((IMFByteStream *)im->bs);
    im->reader = NULL;
    im->inbox = NULL;
    im->bs = NULL;
}

/* How the pictures are stored and what their colours mean, as the reader says. The file knows better where it says something. */
static void win_mf_take_colors_(WinMfVidImpl_ *im, const LnvMediaVideoDecoder *dec, IMFMediaType *mt)
{
    LnvYuvColorSpace *cs = &im->color_space;
    GUID sub;
    UINT32 v;
    *cs = dec->track.color_space;
    memset(&im->light, 0, sizeof(im->light));
    im->layout = SUCCEEDED(IMFMediaType_GetGUID(mt, &K_MF_MT_SUBTYPE, &sub)) && IsEqualGUID(&sub, &K_MF_VIDEO_P010)
                     ? LNV_YUV_LAYOUT_P010 : LNV_YUV_LAYOUT_NV12;
    if (!im->table->has_colors) {
        if (SUCCEEDED(IMFMediaType_GetUINT32(mt, &K_MF_MT_YUV_MATRIX, &v))) {
            LnvColorMatrix m = v == (UINT32)MFVideoTransferMatrix_BT709 ? LNV_COLOR_MATRIX_BT709 :
                               v == (UINT32)MFVideoTransferMatrix_BT601 ? LNV_COLOR_MATRIX_BT601 :
                               v == (UINT32)MFVideoTransferMatrix_BT2020_10 || v == (UINT32)MFVideoTransferMatrix_BT2020_12
                                   ? LNV_COLOR_MATRIX_BT2020_NCL : LNV_COLOR_MATRIX_UNKNOWN;
            if (m != LNV_COLOR_MATRIX_UNKNOWN) {
                cs->matrix = m;
                cs->matrix_inferred = false;
            }
        }
        if (SUCCEEDED(IMFMediaType_GetUINT32(mt, &K_MF_MT_NOMINAL_RANGE, &v)) &&
            (v == (UINT32)MFNominalRange_0_255 || v == (UINT32)MFNominalRange_16_235)) {
            cs->range = v == (UINT32)MFNominalRange_0_255 ? LNV_COLOR_RANGE_FULL : LNV_COLOR_RANGE_LIMITED;
            cs->range_inferred = false;
        }
        if (SUCCEEDED(IMFMediaType_GetUINT32(mt, &K_MF_MT_TRANSFER, &v))) {
            if (v == (UINT32)MFVideoTransFunc_2084) cs->transfer = LNV_COLOR_TRANSFER_PQ;
            else if (v == (UINT32)MFVideoTransFunc_HLG) cs->transfer = LNV_COLOR_TRANSFER_HLG;
        }
        if (SUCCEEDED(IMFMediaType_GetUINT32(mt, &K_MF_MT_PRIMARIES, &v))) {
            if (v == (UINT32)MFVideoPrimaries_BT709) im->light.primaries = LNV_COLOR_PRIMARIES_BT709;
            else if (v == (UINT32)MFVideoPrimaries_BT2020) im->light.primaries = LNV_COLOR_PRIMARIES_BT2020;
            else if (v == (UINT32)MFVideoPrimaries_DCI_P3 || v == LNV_MF_PRIMARIES_DISPLAY_P3) im->light.primaries = LNV_COLOR_PRIMARIES_P3_D65;
        }
        if (cs->matrix_inferred) { /* the system does not say that it is the one of BT.2020 */
            cs->matrix = lnv_media_guess_matrix_(cs->transfer, im->light.primaries, dec->track.width, dec->track.height);
        }
    }
    if (im->table->light.hdr.max_content_nits <= 0.0f && SUCCEEDED(IMFMediaType_GetUINT32(mt, &K_MF_MT_MAX_CONTENT, &v))) {
        im->light.hdr.max_content_nits = (float)v;
    }
    if (im->table->light.hdr.mastering_max_nits <= 0.0f && SUCCEEDED(IMFMediaType_GetUINT32(mt, &K_MF_MT_MAX_MASTERING, &v))) {
        im->light.hdr.mastering_max_nits = (float)v;
    }
}

/* After a failure there may be a part of it: close it. */
static HRESULT win_mf_open_parts_(WinMfVidImpl_ *im, LnvMediaVideoDecoder *dec, bool enable_dxva)
{
    IMFAttributes *attrs = NULL;
    IMFMediaType *out_mt = NULL;
    IMFMediaType *cur_mt = NULL;
    UINT64 fsize = 0u;
    UINT32 stride_u32 = 0u;
    HRESULT hr;

    im->coded_w = 0u;
    im->coded_h = 0u;
    im->default_stride = 0;
    im->layout = LNV_YUV_LAYOUT_NV12;
    im->color_space = dec->track.color_space;
    memset(&im->light, 0, sizeof(im->light));
    im->inbox = mfv_inbox_create_();
    if (im->inbox == NULL) return E_OUTOFMEMORY;
    im->bs = (MfvByteStream_ *)lnv_media_mf_shared_alloc_(sizeof(*im->bs));
    if (im->bs == NULL) return E_OUTOFMEMORY;
    im->bs->lpVtbl = &K_MFV_BS_VTBL_;
    im->bs->attrVtbl = &K_MFV_ATTR_VTBL_;
    im->bs->refcount = 1;
    im->bs->reader = &dec->source->reader;
    im->bs->trak_at = im->table->trak_at;
    im->bs->p_MFCreateAsyncResult = im->rt.p_MFCreateAsyncResult;
    im->bs->p_MFInvokeCallback = im->rt.p_MFInvokeCallback;
    InitializeCriticalSection(&im->bs->cs);

    hr = im->rt.p_MFCreateAttributes(&attrs, 4u);
    if (FAILED(hr)) return hr;
    hr = IMFAttributes_SetUnknown(attrs, &K_MF_SR_ASYNC_CALLBACK, (IUnknown *)im->inbox);
    if (FAILED(hr)) {
        IMFAttributes_Release(attrs);
        return hr;
    }

#if defined(LNV_HAS_GPU)
    if (im->dxgi_mgr != NULL) { /* there was a reader before this one: the same device */
        hr = IMFAttributes_SetUnknown(attrs, &K_MF_SR_D3D_MANAGER, (IUnknown *)im->dxgi_mgr);
        if (SUCCEEDED(hr)) hr = IMFAttributes_SetUINT32(attrs, &K_MF_RW_ENABLE_HW, 1u);
        if (FAILED(hr)) {
            IMFAttributes_Release(attrs);
            return hr;
        }
    } else if (enable_dxva && dec->gpu != NULL && im->rt.p_MFCreateDXGIDeviceManager != NULL) {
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
                    im->d3d = d3d;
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

    /* The byte stream shows only the track that has been asked for (including when `mvex` is present, KI-378):
     * the order of the streams is not that of the file. */
    im->stream_idx = (DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM;
    (void)IMFSourceReader_SetStreamSelection(im->reader, (DWORD)MF_SOURCE_READER_ALL_STREAMS, FALSE);
    hr = IMFSourceReader_SetStreamSelection(im->reader, im->stream_idx, TRUE);
    if (FAILED(hr)) return hr;

    hr = im->rt.p_MFCreateMediaType(&out_mt);
    if (FAILED(hr)) return hr;
    (void)IMFMediaType_SetGUID(out_mt, &K_MF_MT_MAJOR_TYPE, &K_MF_MEDIATYPE_VIDEO);
    hr = E_FAIL;
    if (dec->track.bit_depth > 8u) { /* in 8 bits the dark parts of HDR have steps */
        (void)IMFMediaType_SetGUID(out_mt, &K_MF_MT_SUBTYPE, &K_MF_VIDEO_P010);
        hr = IMFSourceReader_SetCurrentMediaType(im->reader, im->stream_idx, NULL, out_mt);
    }
    if (FAILED(hr)) {
        (void)IMFMediaType_SetGUID(out_mt, &K_MF_MT_SUBTYPE, &K_MF_VIDEO_NV12);
        hr = IMFSourceReader_SetCurrentMediaType(im->reader, im->stream_idx, NULL, out_mt);
    }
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
        win_mf_take_colors_(im, dec, cur_mt);
        IMFMediaType_Release(cur_mt);
    }
    if (im->coded_w == 0u) im->coded_w = dec->track.width;
    if (im->coded_h == 0u) im->coded_h = dec->track.height;
    return S_OK;
}

static HRESULT win_mf_open_reader_(WinMfVidImpl_ *im, LnvMediaVideoDecoder *dec, bool enable_dxva)
{
    const HRESULT hr = win_mf_open_parts_(im, dec, enable_dxva);
    if (FAILED(hr)) win_mf_close_reader_(im);
    return hr;
}

/* What a failure means. That the device is lost is not always what the system says, so ask the device; it stays lost. */
static LnvResult win_mf_result_(WinMfVidImpl_ *im, HRESULT hr, LnvResult other)
{
    if (hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET ||
        (im->d3d != NULL && FAILED(im->rt.p_device_reason(im->d3d)))) {
        im->device_lost = true;
    }
    return im->device_lost ? LNV_ERR_DEVICE_LOST : other;
}

/* An answer can say that the pictures are stored in another size from now on. Each reader does so with its first one. */
static void win_mf_take_type_(WinMfVidImpl_ *im, const LnvMediaVideoDecoder *dec, DWORD flags)
{
    IMFMediaType *mt = NULL;
    UINT64 fsize = 0u;
    UINT32 st = 0u;
    if ((flags & MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED) == 0u) return;
    if (FAILED(IMFSourceReader_GetCurrentMediaType(im->reader, im->stream_idx, &mt)) || mt == NULL) return;
    if (SUCCEEDED(IMFMediaType_GetUINT64(mt, &K_MF_MT_FRAME_SIZE, &fsize))) {
        im->coded_w = (uint32_t)(fsize >> 32);
        im->coded_h = (uint32_t)(fsize & 0xFFFFFFFFu);
    }
    im->default_stride = SUCCEEDED(IMFMediaType_GetUINT32(mt, &K_MF_MT_DEFAULT_STRIDE, &st)) ? (int32_t)st : 0;
    win_mf_take_colors_(im, dec, mt);
    IMFMediaType_Release(mt);
}

/* The last key frame up to `at_ns`, or the first picture that is stored. */
static int64_t win_mf_key_before_(const WinMfVidImpl_ *im, int64_t at_ns)
{
    uint32_t i, key = 0u;
    for (i = 0u; i < im->table->count; ++i) {
        const LnvMediaVideoSample_ *s = &im->table->samples[i];
        if (s->is_keyframe && s->pts_ns <= at_ns) key = i;
    }
    return im->table->count > 0u ? im->table->samples[key].pts_ns : at_ns;
}

/* How long the reader may take now. A decoder that is slow gets more, or it would be started again and again. */
static int64_t win_mf_patience_(const WinMfVidImpl_ *im)
{
    const int64_t most = im->rt.answer_ns * 8;
    int64_t ns = im->slowest_ns > most / 4 ? most : im->slowest_ns * 4;
    if (ns < im->rt.answer_ns) ns = im->rt.answer_ns;
    ns <<= im->silent;
    return ns < most ? ns : most;
}

/* The pictures that may stay in places of the decoder: it needs those that it keeps itself, one for the next picture, and one
 * for that which waits to be taken. For all H.264 films that were measured, one more was too many when the reader was released. */
static uint32_t win_mf_may_stay_(WinMfVidImpl_ *im, ID3D11Texture2D *tex)
{
    const uint32_t places = im->rt.p_places(tex);
    const uint32_t needs = (im->table->kept_pictures != 0u ? im->table->kept_pictures : 16u) + 2u; /* no codec keeps more */
    uint32_t stay = im->in_place;
    im->counted = places > 1u;
    if (places > 1u && places < needs + stay) stay = places > needs ? places - needs : 0u;
    return stay;
}

/* The reader takes long. If it is because the pictures that the application holds are in the way, it goes on after this. */
static void win_mf_make_room_(WinMfVidImpl_ *im)
{
    uint32_t count;
    if (im->places == NULL) return;
    lnv_mutex_lock(&im->places->mtx);
    count = im->places->count;
    lnv_mutex_unlock(&im->places->mtx);
    if (count == 0u || !mfv_places_clear_(im->places, im->d3d, 0u)) return;
    im->roomed = count;
    im->roomed_ns = lnv_time_now_ns();
}

/* An answer right after that says that they were: fewer of them stay from now on. After a longer time it was only slow, as
 * after a jump. */
static void win_mf_learn_places_(WinMfVidImpl_ *im, int64_t answered_ns)
{
    const int64_t after_ns = answered_ns - im->roomed_ns;
    if (im->roomed != 0u && after_ns >= 0 && after_ns < LNV_MFV_ROOMED_NS && im->in_place > im->roomed / 2u) im->in_place = im->roomed / 2u;
    im->roomed = 0u;
}

/* Waits for the answer to the request, up to `limit_ns` after that was made. LNV_ERR_CANCELLED: the request stays, and can be
 * waited for again. LNV_ERR_TIMEOUT: there is none yet. A file that is slow to read is not taken for that: the time counts
 * from when it was read last. */
static LnvResult win_mf_wait_(LnvMediaVideoDecoder *dec, int64_t limit_ns, MfvAnswer_ *out)
{
    WinMfVidImpl_ *im = (WinMfVidImpl_ *)dec->impl;
    MfvInbox_ *in = im->inbox;
    for (;;) {
        int64_t since_ns = in->asked_ns, read_ns, answered_ns;
        bool reading, answered;
        lnv_mutex_lock(&in->mtx);
        if (!in->answered) (void)lnv_cond_wait_timeout(&in->cv, &in->mtx, LNV_MFV_LOOK_NS);
        answered = in->answered;
        answered_ns = in->answered_ns;
        if (answered) mfv_inbox_take_locked_(in, out);
        lnv_mutex_unlock(&in->mtx);
        reading = lnv_atomic_load_u32(&im->bs->reading, LNV_ORDER_ACQUIRE) != 0u;
        read_ns = (int64_t)lnv_atomic_load_u64(&im->bs->read_ns, LNV_ORDER_ACQUIRE);
        if (read_ns > since_ns) since_ns = read_ns;
        if (answered) { /* one that took longer than allowed was not waited for: the computer has slept, or nobody has asked */
            const int64_t took_ns = answered_ns - since_ns;
            win_mf_learn_places_(im, answered_ns);
            if (took_ns > im->slowest_ns && took_ns <= win_mf_patience_(im)) im->slowest_ns = took_ns;
            return LNV_OK;
        }
        if (!reading) {
            const int64_t waited_ns = lnv_time_now_ns() - since_ns;
            if (waited_ns > im->rt.room_ns) win_mf_make_room_(im);
            if (waited_ns > limit_ns) return LNV_ERR_TIMEOUT;
        }
        if (lnv_vid_gives_up_(dec)) return LNV_ERR_CANCELLED;
    }
}

static LnvResult win_mf_jump_(LnvMediaVideoDecoder *dec, int64_t raw_ns)
{
    WinMfVidImpl_ *im = (WinMfVidImpl_ *)dec->impl;
    const int64_t begin_ns = lnv_time_now_ns();
    PROPVARIANT pv;
    HRESULT hr;
    uint32_t n;
    im->cut = false;
    /* A position behind the length is refused, and the length may be that of the edit list, which starts later. */
    PropVariantInit(&pv);
    hr = IMFSourceReader_GetPresentationAttribute(im->reader, (DWORD)MF_SOURCE_READER_MEDIASOURCE, &MF_PD_DURATION, &pv);
    if (SUCCEEDED(hr) && pv.vt == VT_UI8 && pv.uhVal.QuadPart < (ULONGLONG)(raw_ns / 100LL)) {
        raw_ns = (int64_t)pv.uhVal.QuadPart * 100LL;
        im->cut = true;
    }
    (void)PropVariantClear(&pv);
    for (n = 0u;; ++n) {
        PropVariantInit(&pv);
        pv.vt = VT_I8;
        pv.hVal.QuadPart = raw_ns / 100LL;
        hr = IMFSourceReader_SetCurrentPosition(im->reader, &K_GUID_NULL_, &pv);
        (void)PropVariantClear(&pv);
        if (hr != MF_E_INVALIDREQUEST) break;
        /* It takes a request off its list only after it has called with the answer, on another thread: that takes a moment. */
        if (lnv_time_now_ns() - begin_ns > win_mf_patience_(im)) return LNV_ERR_TIMEOUT;
        if (n >= 16u && lnv_vid_gives_up_(dec)) return LNV_ERR_CANCELLED;
        lnv_sleep_ns(n < 8u ? 0 : 500000);
    }
    return FAILED(hr) ? win_mf_result_(im, hr, LNV_ERR_IO) : LNV_OK;
}

/* Makes sure that there is a reader and that it is where it should be. */
static LnvResult win_mf_ready_(LnvMediaVideoDecoder *dec)
{
    WinMfVidImpl_ *im = (WinMfVidImpl_ *)dec->impl;
    const MfvPlace_ *at = &im->place;
    for (;;) {
        const bool fresh = im->reader == NULL;
        int64_t raw_ns = at->jump_ns;
        LnvResult r;
        if (fresh) {
            HRESULT hr;
            if (im->device_lost) return LNV_ERR_DEVICE_LOST;
            hr = win_mf_open_reader_(im, dec, im->using_dxva);
            if (FAILED(hr)) return win_mf_result_(im, hr, hr == E_OUTOFMEMORY ? LNV_ERR_OUT_OF_MEMORY : LNV_ERR_IO);
            im->placed = !at->jumped && !at->has_last;
        }
        if (im->placed) return LNV_OK;
        if (im->inbox->asked) { /* for a picture from before the jump. The reader does not take the jump until that has come */
            const int64_t slow_ns = im->slowest_ns * 2;
            MfvAnswer_ old;
            r = win_mf_wait_(dec, slow_ns > im->rt.hurry_ns ? slow_ns : im->rt.hurry_ns, &old);
            if (r == LNV_ERR_CANCELLED) return r;
            if (r == LNV_OK && old.sample != NULL) IMFSample_Release(old.sample);
            if (r != LNV_OK || FAILED(old.hr)) {
                if (r == LNV_OK) (void)win_mf_result_(im, old.hr, LNV_OK);
                win_mf_close_reader_(im);
                continue;
            }
            win_mf_take_type_(im, dec, old.flags); /* the picture is not needed, but what comes with it is */
        }
        if (at->has_last) {
            raw_ns = win_mf_key_before_(im, at->last_ns + LNV_MFV_ROUNDING_NS) + im->time_shift + LNV_MFV_ROUNDING_NS;
        }
        /* After a jump the reader decodes ahead at once. If it runs out of places then, it waits with a lock that each call to it
         * needs: this thread would wait in one, and nobody would make room. */
        if (im->places != NULL && !im->counted) (void)mfv_places_clear_(im->places, im->d3d, 0u);
        r = win_mf_jump_(dec, raw_ns > 0 ? raw_ns : 0);
        if (r == LNV_OK) {
            im->placed = true;
            im->skipping = at->has_last;
        }
        if (fresh || r == LNV_OK || r == LNV_ERR_CANCELLED || r == LNV_ERR_TIMEOUT) return r;
        /* The file may have failed long ago, when the reader read ahead, and this is the first call that says so. That is
         * nothing to a new one. */
        win_mf_close_reader_(im);
    }
}

/* The answer to the next request; with `out` NULL there is none, and the reader is only made ready. One that does not
 * answer is given up, and another one goes on in its place. After an error there is no reader. */
static LnvResult win_mf_ask_(LnvMediaVideoDecoder *dec, MfvAnswer_ *out)
{
    WinMfVidImpl_ *im = (WinMfVidImpl_ *)dec->impl;
    for (;;) {
        LnvResult r = win_mf_ready_(dec);
        if (r == LNV_OK && out != NULL) {
            MfvInbox_ *in = im->inbox;
            if (!in->asked) {
                HRESULT hr;
                lnv_mutex_lock(&in->mtx);
                in->asked = true;
                in->asked_ns = lnv_time_now_ns();
                lnv_mutex_unlock(&in->mtx);
                hr = IMFSourceReader_ReadSample(im->reader, im->stream_idx, 0u, NULL, NULL, NULL, NULL);
                if (FAILED(hr)) (void)mfvib_on_sample_((IMFSourceReaderCallback *)in, hr, im->stream_idx, 0u, 0, NULL);
            }
            r = win_mf_wait_(dec, win_mf_patience_(im), out);
            if (r == LNV_OK) im->silent = 0u;
        }
        if (r == LNV_OK || r == LNV_ERR_CANCELLED) return r;
        if (r == LNV_ERR_TIMEOUT) r = win_mf_result_(im, S_OK, r); /* it may be silent because the device is lost */
        win_mf_close_reader_(im);
        if (r != LNV_ERR_TIMEOUT) return r;
        LNV_LOG_WARNF(dec->ctx, "media", "Media Foundation has not answered for %d ms; the video goes on with a new reader",
                      (int)(win_mf_patience_(im) / 1000000));
        if (++im->silent == LNV_MFV_READERS) {
            im->silent = 0u;
            return LNV_ERR_IO;
        }
        if (lnv_vid_gives_up_(dec)) return LNV_ERR_CANCELLED;
    }
}

/* True when the container sample table says at least one shown picture remains beyond `im->place` (KI-2180). */
static bool win_mf_more_pictures_(const WinMfVidImpl_ *im)
{
    if (im->table == NULL || im->table->count == 0u || im->eof_confirmed) return false;
    if (im->place.has_last) return im->place.last_ns + LNV_MFV_ROUNDING_NS < im->table->last_pts_ns;
    return true;
}

static LnvResult win_mf_read_frame_(LnvMediaVideoDecoder *dec, LnvMediaVideoFrame **out_frame)
{
    WinMfVidImpl_ *im = (WinMfVidImpl_ *)dec->impl;
    WinVComScope_ com;
    LnvResult res = LNV_OK;
    bool eof_retried = false;

    *out_frame = NULL;
    if (im->pending_frame != NULL) {
        *out_frame = im->pending_frame;
        im->pending_frame = NULL;
        return LNV_OK;
    }
    if (!win_vcom_enter_(&com)) return LNV_ERR_IO;

    for (;;) {
        MfvAnswer_ answer;
        DWORD sflags;
        LONGLONG dur_100ns = 0;
        int64_t pts_ns;
        IMFSample *sample;
        IMFMediaBuffer *buf = NULL;
        HRESULT hr;

        res = win_mf_ask_(dec, &answer);
        if (res != LNV_OK) break;
        sample = answer.sample;
        sflags = answer.flags;
        if (FAILED(answer.hr)) {
            if (sample != NULL) IMFSample_Release(sample);
            win_mf_close_reader_(im); /* it is of no use after an error */
            res = win_mf_result_(im, answer.hr, LNV_ERR_INVALID_DATA);
            break;
        }
        win_mf_take_type_(im, dec, sflags);
        if ((sflags & MF_SOURCE_READERF_ENDOFSTREAM) != 0u) {
            if (sample != NULL) IMFSample_Release(sample);
            if (!eof_retried && win_mf_more_pictures_(im)) {
                eof_retried = true;
                win_mf_close_reader_(im);
                if (lnv_vid_gives_up_(dec)) {
                    res = LNV_ERR_CANCELLED;
                    break;
                }
                continue;
            }
            im->eof_confirmed = true;
            res = LNV_OK;
            break;
        }
        if (sample == NULL) continue;

        pts_ns = win_mf_picture_time_(im, answer.time_100ns);
        if (im->skipping && pts_ns <= im->place.last_ns + LNV_MFV_ROUNDING_NS) {
            IMFSample_Release(sample);
            if (!lnv_vid_gives_up_(dec)) continue;
            res = LNV_ERR_CANCELLED;
            break;
        }
        im->skipping = false;
        im->eof_confirmed = false;
        im->place.has_last = true;
        im->place.last_ns = pts_ns;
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
                    if (im->places == NULL) im->places = mfv_places_create_(dec->alloc, &im->rt);
                    if (f == NULL || surf == NULL || im->places == NULL) {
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
                    f->info.duration_ns = lnv_media_time_ns_(dur_100ns, 100);
                    f->info.width = gw;
                    f->info.height = gh;
                    f->info.display_width = (dec->track.display_width == dec->track.width) ? gw : dec->track.display_width;
                    f->info.display_height = (dec->track.display_height == dec->track.height) ? gh : dec->track.display_height;
                    f->info.layout = im->layout;
                    f->info.color_space = im->color_space;
                    f->light = im->light;
                    f->info.is_gpu_backed = true;
                    f->info.gpu_generation = im->gpu_gen;
                    memset(surf, 0, sizeof(*surf));
                    surf->home = im->places;
                    (void)lnv_atomic_fetch_add_u32(&im->places->refcount, 1u, LNV_ORDER_RELAXED);
                    surf->sample = sample; /* takes over the reference, and that to the texture */
                    surf->tex = tex;
                    surf->subresource_index = subidx;
                    f->gpu_native = surf;
                    f->release_fn = win_mf_gpu_frame_release_;
                    IMFDXGIBuffer_Release(dxgi_buf);
                    IMFMediaBuffer_Release(buf);

                    lnv_mutex_lock(&im->places->mtx);
                    mfv_places_add_locked_(im->places, surf);
                    lnv_mutex_unlock(&im->places->mtx);
                    if (mfv_places_clear_(im->places, im->d3d, win_mf_may_stay_(im, tex))) {
                        *out_frame = f;
                        res = LNV_OK;
                    } else {
                        lnv_media_video_frame_release(f);
                        res = win_mf_result_(im, S_OK, LNV_ERR_OUT_OF_MEMORY);
                    }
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
            const uint32_t bytes = im->layout == LNV_YUV_LAYOUT_P010 ? 2u : 1u;
            uint32_t pbpp[3] = { bytes, 2u * bytes, 0u };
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
            fi.duration_ns = lnv_media_time_ns_(dur_100ns, 100);
            fi.width = w;
            fi.height = h;
            fi.display_width = (dec->track.display_width == dec->track.width) ? w : dec->track.display_width;
            fi.display_height = (dec->track.display_height == dec->track.height) ? h : dec->track.display_height;
            fi.layout = im->layout;
            fi.color_space = im->color_space;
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
                        } else if (im->coded_w <= (uint32_t)INT32_MAX / 2u) {
                            pitch = (LONG)(im->coded_w * bytes);
                            have_span = true;
                        }
                    }
                }
            }

            if (!have_span ||
                !lnv_media_nv12_validate_deep_((const uint8_t *)scan0, src_len,
                                               (int32_t)pitch, im->coded_h, w, h, bytes, NULL)) {
                res = LNV_ERR_INVALID_DATA;
            } else {
                f = lnv_media_video_frame_alloc_cpu_(dec->alloc, &fi, pw, ph, pbpp, 2u, dst_p, dst_pitch);
                if (f == NULL) {
                    res = LNV_ERR_OUT_OF_MEMORY;
                } else if (!lnv_media_nv12_copy_deep_((const uint8_t *)scan0, src_len,
                                                      (int32_t)pitch, im->coded_h, w, h, bytes,
                                                      dst_p[0], dst_pitch[0],
                                                      dst_p[1], dst_pitch[1])) {
                    lnv_media_video_frame_release(f);
                    res = LNV_ERR_INVALID_DATA;
                } else {
                    f->light = im->light;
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

/* Decodes up to the first picture that is not before `target_ns`, or the last one there is, and has that ready. */
static LnvResult win_mf_decode_to_(LnvMediaVideoDecoder *dec, int64_t target_ns, int64_t *out_actual_ns)
{
    WinMfVidImpl_ *im = (WinMfVidImpl_ *)dec->impl;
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
        if (lnv_vid_gives_up_(dec)) {
            lnv_media_video_frame_release(last);
            return LNV_ERR_CANCELLED;
        }
    }
}

static LnvResult win_mf_seek_(LnvMediaVideoDecoder *dec, int64_t target_ns, LnvMediaSeekMode mode,
                              int64_t *out_actual_ns)
{
    WinMfVidImpl_ *im = (WinMfVidImpl_ *)dec->impl;
    WinVComScope_ com;
    const MfvPlace_ before = im->place;
    LnvMediaVideoFrame *pending;
    LnvResult res;
    int64_t key_ns;

    key_ns = win_mf_key_before_(im, target_ns);
    if (!im->shift_known) {
        LnvMediaVideoFrame *f = NULL;
        LnvResult r = win_mf_read_frame_(dec, &f);
        lnv_media_video_frame_release(f);
        if (r != LNV_OK) return r;
    }
    if (!win_vcom_enter_(&com)) return LNV_ERR_IO;

    pending = im->pending_frame;
    im->pending_frame = NULL;
    memset(&im->place, 0, sizeof(im->place));
    im->place.jumped = true;
    im->place.jump_ns = key_ns + im->time_shift + LNV_MFV_ROUNDING_NS;
    if (im->place.jump_ns < 0) im->place.jump_ns = 0;
    im->placed = false;
    im->eof_confirmed = false;
    res = win_mf_ask_(dec, NULL);
    win_vcom_leave_(&com);

    if (res == LNV_OK && mode == LNV_MEDIA_SEEK_FAST && !im->cut) {
        if (out_actual_ns != NULL) *out_actual_ns = key_ns;
    } else if (res == LNV_OK) { /* a fast one that begins with an earlier picture goes on from there */
        res = win_mf_decode_to_(dec, mode == LNV_MEDIA_SEEK_FAST ? key_ns : target_ns, out_actual_ns);
    }
    if (res != LNV_OK && res != LNV_ERR_CANCELLED) { /* the next picture is the one that would have come without the jump */
        im->place = before;
        im->placed = false;
        im->pending_frame = pending;
        return res;
    }
    lnv_media_video_frame_release(pending);
    return res;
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
    mfv_detach_(im->bs);
    if (win_vcom_enter_(&com)) {
        win_mf_close_reader_(im);
        mfv_places_close_(im->places);
        if (im->dxgi_mgr != NULL) IMFDXGIDeviceManager_Release(im->dxgi_mgr);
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

void lnv_media_mf_video_tidy_(LnvMediaVideoDecoder *dec)
{
    if (dec->vtbl == &K_LNV_MF_VID_VTBL_ && ((WinMfVidImpl_ *)dec->impl)->places != NULL) {
        mfv_places_tidy_(((WinMfVidImpl_ *)dec->impl)->places);
    }
}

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
    im->placed = true;

    if (!win_vcom_enter_(&com)) {
        lnv_free(dec->alloc, im, sizeof(*im), LNV_ALIGNOF(WinMfVidImpl_));
        return LNV_ERR_UNSUPPORTED;
    }
    if (!win_mfv_open_(&im->rt)) {
        win_vcom_leave_(&com);
        lnv_free(dec->alloc, im, sizeof(*im), LNV_ALIGNOF(WinMfVidImpl_));
        return lnv_context_fail(dec->ctx, LNV_ERR_UNSUPPORTED, "media/mf: Media Foundation unavailable");
    }
    if (win_mfv_patch_ != NULL) win_mfv_patch_(&im->rt, win_mfv_patch_user_);
    im->in_place = im->rt.in_place;

    hr = win_mf_open_reader_(im, dec, try_dxva);
    if (FAILED(hr) && try_dxva && desc->allow_software_fallback) {
        /* Fallback to software MF reader when DXVA initialization fails. */
        if (im->dxgi_mgr != NULL) { IMFDXGIDeviceManager_Release(im->dxgi_mgr); im->dxgi_mgr = NULL; }
        im->using_dxva = false;
        im->d3d = NULL;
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
    dec->uses_table = true;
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

void lnv_media_mf_video_tidy_(LnvMediaVideoDecoder *dec) { (void)dec; }

#endif /* LNV_MEDIA_HAS_PLATFORM && _WIN32 */
