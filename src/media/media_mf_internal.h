/*
 * Lunivect Media - internal: what the Windows video decoder uses of Media Foundation.
 * SPDX-License-Identifier: MIT
 * Not installed. Windows only.
 */
#ifndef LUNIVECT_SRC_MEDIA_MEDIA_MF_INTERNAL_H
#define LUNIVECT_SRC_MEDIA_MEDIA_MF_INTERNAL_H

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

LNV_EXTERN_C_BEGIN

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

typedef HRESULT (WINAPI *PFN_V_DeviceReason_)(ID3D11Device *);
typedef uint32_t (*PFN_V_Places_)(ID3D11Texture2D *);
typedef HRESULT (WINAPI *PFN_V_Texture_)(ID3D11Device *, const D3D11_TEXTURE2D_DESC *, ID3D11Texture2D **);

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
    PFN_V_DeviceReason_                       p_device_reason; /* a failure if the device is lost */
    PFN_V_Texture_                            p_texture;       /* for a picture that is copied */
    PFN_V_Places_                             p_places;        /* how many places for pictures the decoder has; 1: not known */
    bool                                      started;
    int64_t                                   answer_ns; /* without an answer for so long, a request is taken for lost */
    int64_t                                   hurry_ns;  /* the same for one that a jump has made useless */
    int64_t                                   room_ns;   /* and then the pictures that are held may be in the way of the decoder */
    uint32_t                                  in_place;  /* so many pictures may stay in the memory of the decoder at most */
} WinMfVidRt_;

/* `patch` is called for each decoder that is created from now on, with what it will call: a test puts functions of its own
 * in, for readers that lose a request, or calls that fail. NULL: nothing is changed. Not while a decoder is created. */
void lnv_media_mf_video_patch_for_test_(void (*patch)(WinMfVidRt_ *rt, void *user), void *user);

/* How many objects there are that the system may have a reference to, of all decoders, also of those that are gone. */
uint32_t lnv_media_mf_video_shared_for_test_(void);

LNV_EXTERN_C_END

#endif /* LUNIVECT_SRC_MEDIA_MEDIA_MF_INTERNAL_H */
