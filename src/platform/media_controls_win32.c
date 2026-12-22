/*
 * Lunivect Platform - Windows System Media Transport Controls (SMTC) backend (RFC-0031 §3).
 * SPDX-License-Identifier: MIT
 *
 * Dynamically loads combase.dll via LoadLibraryExW + GetProcAddress at runtime so lunivect.dll
 * gains ZERO hard WinRT import dependencies (checked by PE import scan in CI).
 * All WinRT interface GUIDs and C vtables match Windows SDK 10.0.26100.0 (verified via guid_of).
 */
#if defined(_WIN32)

#include "lunivect/media_controls.h"
#include "platform_internal.h"

#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#  define NOMINMAX
#endif
#include <windows.h>
#include <objbase.h>
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* ---- Minimal WinRT C ABI types (SDK 10.0.26100.0) -------------------------------------------- */
typedef void *LnvHString_;
typedef struct LnvHStringHeader_ {
    union {
        PVOID reserved1;
        char reserved2[24];
    } u;
} LnvHStringHeader_;

typedef struct LnvEventToken_ {
    INT64 value;
} LnvEventToken_;

typedef struct LnvTimeSpan_ {
    INT64 duration; /* 100-ns units */
} LnvTimeSpan_;

typedef enum LnvWinrtTrustLevel_ {
    LNV_TRUST_BASE_ = 0,
    LNV_TRUST_PARTIAL_ = 1,
    LNV_TRUST_FULL_ = 2
} LnvWinrtTrustLevel_;

typedef enum LnvWinrtAsyncStatus_ {
    LNV_ASYNC_STARTED_ = 0,
    LNV_ASYNC_COMPLETED_ = 1,
    LNV_ASYNC_CANCELED_ = 2,
    LNV_ASYNC_ERROR_ = 3
} LnvWinrtAsyncStatus_;

typedef enum LnvSmtcRepeatMode_ {
    LNV_SMTC_REPEAT_NONE_ = 0,
    LNV_SMTC_REPEAT_TRACK_ = 1,
    LNV_SMTC_REPEAT_LIST_ = 2
} LnvSmtcRepeatMode_;

typedef enum LnvSmtcStatus_ {
    LNV_SMTC_STATUS_CLOSED_ = 0,
    LNV_SMTC_STATUS_CHANGING_ = 1,
    LNV_SMTC_STATUS_STOPPED_ = 2,
    LNV_SMTC_STATUS_PLAYING_ = 3,
    LNV_SMTC_STATUS_PAUSED_ = 4
} LnvSmtcStatus_;

typedef enum LnvSmtcMediaType_ {
    LNV_SMTC_TYPE_UNKNOWN_ = 0,
    LNV_SMTC_TYPE_MUSIC_ = 1
} LnvSmtcMediaType_;

typedef enum LnvSmtcButton_ {
    LNV_SMTC_BTN_PLAY_ = 0,
    LNV_SMTC_BTN_PAUSE_ = 1,
    LNV_SMTC_BTN_STOP_ = 2,
    LNV_SMTC_BTN_RECORD_ = 3,
    LNV_SMTC_BTN_FF_ = 4,
    LNV_SMTC_BTN_REW_ = 5,
    LNV_SMTC_BTN_NEXT_ = 6,
    LNV_SMTC_BTN_PREV_ = 7
} LnvSmtcButton_;

static const GUID LNV_IID_IUNKNOWN_ =
    { 0x00000000u, 0x0000u, 0x0000u, { 0xC0u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x46u } };
static const GUID LNV_IID_IAGILE_ =
    { 0x94EA2B94u, 0xE9CCu, 0x49E0u, { 0xC0u, 0xFFu, 0xEEu, 0x64u, 0xCAu, 0x8Fu, 0x5Bu, 0x90u } };
static const GUID LNV_IID_IASYNC_INFO_ =
    { 0x00000036u, 0x0000u, 0x0000u, { 0xC0u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x46u } };
static const GUID LNV_IID_SMTC_INTEROP_ =
    { 0xDDB0472Du, 0xC911u, 0x4A1Fu, { 0x86u, 0xD9u, 0xDCu, 0x3Du, 0x71u, 0xA9u, 0x5Fu, 0x5Au } };
static const GUID LNV_IID_SMTC_ =
    { 0x99FA3FF4u, 0x1742u, 0x42A6u, { 0x90u, 0x2Eu, 0x08u, 0x7Du, 0x41u, 0xF9u, 0x65u, 0xECu } };
static const GUID LNV_IID_SMTC2_ =
    { 0xEA98D2F6u, 0x7F3Cu, 0x4AF2u, { 0xA5u, 0x86u, 0x72u, 0x88u, 0x98u, 0x08u, 0xEFu, 0xB1u } };
static const GUID LNV_IID_MUSIC_PROPS2_ =
    { 0x00368462u, 0x97D3u, 0x44B9u, { 0xB0u, 0x0Fu, 0x00u, 0x8Au, 0xFCu, 0xEFu, 0xAFu, 0x18u } };
static const GUID LNV_IID_TIMELINE_PROPS_ =
    { 0x5125316Au, 0xC3A2u, 0x475Bu, { 0x85u, 0x07u, 0x93u, 0x53u, 0x4Du, 0xC8u, 0x8Fu, 0x15u } };
static const GUID LNV_IID_RAS_ =
    { 0x905A0FE1u, 0xBC53u, 0x11DFu, { 0x8Cu, 0x49u, 0x00u, 0x1Eu, 0x4Fu, 0xC6u, 0x86u, 0xDAu } };
static const GUID LNV_IID_OUTPUT_STREAM_ =
    { 0x905A0FE6u, 0xBC53u, 0x11DFu, { 0x8Cu, 0x49u, 0x00u, 0x1Eu, 0x4Fu, 0xC6u, 0x86u, 0xDAu } };
static const GUID LNV_IID_RAS_REF_STATICS_ =
    { 0x857309DCu, 0x3FBFu, 0x4E7Du, { 0x98u, 0x6Fu, 0xEFu, 0x3Bu, 0x1Au, 0x07u, 0xA9u, 0x64u } };
static const GUID LNV_IID_DATA_WRITER_FACTORY_ =
    { 0x338C67C2u, 0x8B84u, 0x4C2Bu, { 0x9Cu, 0x50u, 0x7Bu, 0x87u, 0x67u, 0x84u, 0x7Au, 0x1Fu } };

/* Compiler-verified TypedEventHandler IIDs (SDK 10.0.26100.0). */
static const GUID LNV_IID_TH_BTN_ =
    { 0x0557E996u, 0x7B23u, 0x5BAEu, { 0xAAu, 0x81u, 0xEAu, 0x0Du, 0x67u, 0x11u, 0x43u, 0xA4u } };
static const GUID LNV_IID_TH_POS_ =
    { 0x44E34F15u, 0xBDC0u, 0x50A7u, { 0xACu, 0xE4u, 0x39u, 0xE9u, 0x1Fu, 0xB7u, 0x53u, 0xF1u } };
static const GUID LNV_IID_TH_RATE_ =
    { 0x15EB0182u, 0x6366u, 0x5B9Fu, { 0xBDu, 0x8Cu, 0x8Au, 0xB4u, 0xFAu, 0x9Du, 0x7Cu, 0xD9u } };
static const GUID LNV_IID_TH_SHUFFLE_ =
    { 0x17ECEA80u, 0x27E4u, 0x5DAEu, { 0xABu, 0xB4u, 0xC8u, 0x58u, 0xADu, 0x1Cu, 0x53u, 0x07u } };
static const GUID LNV_IID_TH_REPEAT_ =
    { 0xA6214BDEu, 0x02D5u, 0x55B3u, { 0xABu, 0x0Du, 0xC6u, 0x03u, 0x1Bu, 0xE7u, 0x0Du, 0xA1u } };

/* Generic IInspectable prefix for vtables. */
#define LNV_IINSPECTABLE_PREFIX_(Self)                                                    \
    HRESULT (STDMETHODCALLTYPE *QueryInterface)(Self *This, const GUID *riid, void **ppv); \
    ULONG   (STDMETHODCALLTYPE *AddRef)(Self *This);                                      \
    ULONG   (STDMETHODCALLTYPE *Release)(Self *This);                                     \
    HRESULT (STDMETHODCALLTYPE *GetIids)(Self *This, ULONG *cnt, IID **iids);             \
    HRESULT (STDMETHODCALLTYPE *GetRuntimeClassName)(Self *This, LnvHString_ *name);      \
    HRESULT (STDMETHODCALLTYPE *GetTrustLevel)(Self *This, LnvWinrtTrustLevel_ *level)

typedef struct LnvIInspectable_ LnvIInspectable_;
typedef struct LnvIInspectableVtbl_ {
    LNV_IINSPECTABLE_PREFIX_(LnvIInspectable_);
} LnvIInspectableVtbl_;
struct LnvIInspectable_ { const LnvIInspectableVtbl_ *lpVtbl; };

typedef struct LnvIAsyncInfo_ LnvIAsyncInfo_;
typedef struct LnvIAsyncInfoVtbl_ {
    LNV_IINSPECTABLE_PREFIX_(LnvIAsyncInfo_);
    HRESULT (STDMETHODCALLTYPE *get_Id)(LnvIAsyncInfo_ *This, UINT32 *id);
    HRESULT (STDMETHODCALLTYPE *get_Status)(LnvIAsyncInfo_ *This, LnvWinrtAsyncStatus_ *status);
    HRESULT (STDMETHODCALLTYPE *get_ErrorCode)(LnvIAsyncInfo_ *This, HRESULT *code);
    HRESULT (STDMETHODCALLTYPE *Cancel)(LnvIAsyncInfo_ *This);
    HRESULT (STDMETHODCALLTYPE *Close)(LnvIAsyncInfo_ *This);
} LnvIAsyncInfoVtbl_;
struct LnvIAsyncInfo_ { const LnvIAsyncInfoVtbl_ *lpVtbl; };

typedef struct LnvISmtcInterop_ LnvISmtcInterop_;
typedef struct LnvISmtcInteropVtbl_ {
    LNV_IINSPECTABLE_PREFIX_(LnvISmtcInterop_);
    HRESULT (STDMETHODCALLTYPE *GetForWindow)(LnvISmtcInterop_ *This, HWND hwnd, const GUID *riid, void **out);
} LnvISmtcInteropVtbl_;
struct LnvISmtcInterop_ { const LnvISmtcInteropVtbl_ *lpVtbl; };

typedef struct LnvIMusicProps_ LnvIMusicProps_;
typedef struct LnvIMusicPropsVtbl_ {
    LNV_IINSPECTABLE_PREFIX_(LnvIMusicProps_);
    HRESULT (STDMETHODCALLTYPE *get_Title)(LnvIMusicProps_ *This, LnvHString_ *v);
    HRESULT (STDMETHODCALLTYPE *put_Title)(LnvIMusicProps_ *This, LnvHString_ v);
    HRESULT (STDMETHODCALLTYPE *get_AlbumArtist)(LnvIMusicProps_ *This, LnvHString_ *v);
    HRESULT (STDMETHODCALLTYPE *put_AlbumArtist)(LnvIMusicProps_ *This, LnvHString_ v);
    HRESULT (STDMETHODCALLTYPE *get_Artist)(LnvIMusicProps_ *This, LnvHString_ *v);
    HRESULT (STDMETHODCALLTYPE *put_Artist)(LnvIMusicProps_ *This, LnvHString_ v);
} LnvIMusicPropsVtbl_;
struct LnvIMusicProps_ { const LnvIMusicPropsVtbl_ *lpVtbl; };

typedef struct LnvIMusicProps2_ LnvIMusicProps2_;
typedef struct LnvIMusicProps2Vtbl_ {
    LNV_IINSPECTABLE_PREFIX_(LnvIMusicProps2_);
    HRESULT (STDMETHODCALLTYPE *get_AlbumTitle)(LnvIMusicProps2_ *This, LnvHString_ *v);
    HRESULT (STDMETHODCALLTYPE *put_AlbumTitle)(LnvIMusicProps2_ *This, LnvHString_ v);
    HRESULT (STDMETHODCALLTYPE *get_TrackNumber)(LnvIMusicProps2_ *This, UINT32 *v);
    HRESULT (STDMETHODCALLTYPE *put_TrackNumber)(LnvIMusicProps2_ *This, UINT32 v);
    HRESULT (STDMETHODCALLTYPE *get_Genres)(LnvIMusicProps2_ *This, void **v);
} LnvIMusicProps2Vtbl_;
struct LnvIMusicProps2_ { const LnvIMusicProps2Vtbl_ *lpVtbl; };

typedef struct LnvIDisplayUpdater_ LnvIDisplayUpdater_;
typedef struct LnvIDisplayUpdaterVtbl_ {
    LNV_IINSPECTABLE_PREFIX_(LnvIDisplayUpdater_);
    HRESULT (STDMETHODCALLTYPE *get_Type)(LnvIDisplayUpdater_ *This, enum LnvSmtcMediaType_ *v);
    HRESULT (STDMETHODCALLTYPE *put_Type)(LnvIDisplayUpdater_ *This, enum LnvSmtcMediaType_ v);
    HRESULT (STDMETHODCALLTYPE *get_AppMediaId)(LnvIDisplayUpdater_ *This, LnvHString_ *v);
    HRESULT (STDMETHODCALLTYPE *put_AppMediaId)(LnvIDisplayUpdater_ *This, LnvHString_ v);
    HRESULT (STDMETHODCALLTYPE *get_Thumbnail)(LnvIDisplayUpdater_ *This, void **v);
    HRESULT (STDMETHODCALLTYPE *put_Thumbnail)(LnvIDisplayUpdater_ *This, void *v);
    HRESULT (STDMETHODCALLTYPE *get_MusicProperties)(LnvIDisplayUpdater_ *This, LnvIMusicProps_ **v);
    HRESULT (STDMETHODCALLTYPE *get_VideoProperties)(LnvIDisplayUpdater_ *This, void **v);
    HRESULT (STDMETHODCALLTYPE *get_ImageProperties)(LnvIDisplayUpdater_ *This, void **v);
    HRESULT (STDMETHODCALLTYPE *CopyFromFileAsync)(LnvIDisplayUpdater_ *This, enum LnvSmtcMediaType_ t, void *f, void **op);
    HRESULT (STDMETHODCALLTYPE *ClearAll)(LnvIDisplayUpdater_ *This);
    HRESULT (STDMETHODCALLTYPE *Update)(LnvIDisplayUpdater_ *This);
} LnvIDisplayUpdaterVtbl_;
struct LnvIDisplayUpdater_ { const LnvIDisplayUpdaterVtbl_ *lpVtbl; };

typedef struct LnvITimelineProps_ LnvITimelineProps_;
typedef struct LnvITimelinePropsVtbl_ {
    LNV_IINSPECTABLE_PREFIX_(LnvITimelineProps_);
    HRESULT (STDMETHODCALLTYPE *get_StartTime)(LnvITimelineProps_ *This, LnvTimeSpan_ *v);
    HRESULT (STDMETHODCALLTYPE *put_StartTime)(LnvITimelineProps_ *This, LnvTimeSpan_ v);
    HRESULT (STDMETHODCALLTYPE *get_EndTime)(LnvITimelineProps_ *This, LnvTimeSpan_ *v);
    HRESULT (STDMETHODCALLTYPE *put_EndTime)(LnvITimelineProps_ *This, LnvTimeSpan_ v);
    HRESULT (STDMETHODCALLTYPE *get_MinSeekTime)(LnvITimelineProps_ *This, LnvTimeSpan_ *v);
    HRESULT (STDMETHODCALLTYPE *put_MinSeekTime)(LnvITimelineProps_ *This, LnvTimeSpan_ v);
    HRESULT (STDMETHODCALLTYPE *get_MaxSeekTime)(LnvITimelineProps_ *This, LnvTimeSpan_ *v);
    HRESULT (STDMETHODCALLTYPE *put_MaxSeekTime)(LnvITimelineProps_ *This, LnvTimeSpan_ v);
    HRESULT (STDMETHODCALLTYPE *get_Position)(LnvITimelineProps_ *This, LnvTimeSpan_ *v);
    HRESULT (STDMETHODCALLTYPE *put_Position)(LnvITimelineProps_ *This, LnvTimeSpan_ v);
} LnvITimelinePropsVtbl_;
struct LnvITimelineProps_ { const LnvITimelinePropsVtbl_ *lpVtbl; };

typedef struct LnvISmtc_ LnvISmtc_;
typedef struct LnvISmtcVtbl_ {
    LNV_IINSPECTABLE_PREFIX_(LnvISmtc_);
    HRESULT (STDMETHODCALLTYPE *get_PlaybackStatus)(LnvISmtc_ *This, enum LnvSmtcStatus_ *v);
    HRESULT (STDMETHODCALLTYPE *put_PlaybackStatus)(LnvISmtc_ *This, enum LnvSmtcStatus_ v);
    HRESULT (STDMETHODCALLTYPE *get_DisplayUpdater)(LnvISmtc_ *This, LnvIDisplayUpdater_ **v);
    HRESULT (STDMETHODCALLTYPE *get_SoundLevel)(LnvISmtc_ *This, int *v);
    HRESULT (STDMETHODCALLTYPE *get_IsEnabled)(LnvISmtc_ *This, unsigned char *v);
    HRESULT (STDMETHODCALLTYPE *put_IsEnabled)(LnvISmtc_ *This, unsigned char v);
    HRESULT (STDMETHODCALLTYPE *get_IsPlayEnabled)(LnvISmtc_ *This, unsigned char *v);
    HRESULT (STDMETHODCALLTYPE *put_IsPlayEnabled)(LnvISmtc_ *This, unsigned char v);
    HRESULT (STDMETHODCALLTYPE *get_IsStopEnabled)(LnvISmtc_ *This, unsigned char *v);
    HRESULT (STDMETHODCALLTYPE *put_IsStopEnabled)(LnvISmtc_ *This, unsigned char v);
    HRESULT (STDMETHODCALLTYPE *get_IsPauseEnabled)(LnvISmtc_ *This, unsigned char *v);
    HRESULT (STDMETHODCALLTYPE *put_IsPauseEnabled)(LnvISmtc_ *This, unsigned char v);
    HRESULT (STDMETHODCALLTYPE *get_IsRecordEnabled)(LnvISmtc_ *This, unsigned char *v);
    HRESULT (STDMETHODCALLTYPE *put_IsRecordEnabled)(LnvISmtc_ *This, unsigned char v);
    HRESULT (STDMETHODCALLTYPE *get_IsFastForwardEnabled)(LnvISmtc_ *This, unsigned char *v);
    HRESULT (STDMETHODCALLTYPE *put_IsFastForwardEnabled)(LnvISmtc_ *This, unsigned char v);
    HRESULT (STDMETHODCALLTYPE *get_IsRewindEnabled)(LnvISmtc_ *This, unsigned char *v);
    HRESULT (STDMETHODCALLTYPE *put_IsRewindEnabled)(LnvISmtc_ *This, unsigned char v);
    HRESULT (STDMETHODCALLTYPE *get_IsPreviousEnabled)(LnvISmtc_ *This, unsigned char *v);
    HRESULT (STDMETHODCALLTYPE *put_IsPreviousEnabled)(LnvISmtc_ *This, unsigned char v);
    HRESULT (STDMETHODCALLTYPE *get_IsNextEnabled)(LnvISmtc_ *This, unsigned char *v);
    HRESULT (STDMETHODCALLTYPE *put_IsNextEnabled)(LnvISmtc_ *This, unsigned char v);
    HRESULT (STDMETHODCALLTYPE *get_IsChannelUpEnabled)(LnvISmtc_ *This, unsigned char *v);
    HRESULT (STDMETHODCALLTYPE *put_IsChannelUpEnabled)(LnvISmtc_ *This, unsigned char v);
    HRESULT (STDMETHODCALLTYPE *get_IsChannelDownEnabled)(LnvISmtc_ *This, unsigned char *v);
    HRESULT (STDMETHODCALLTYPE *put_IsChannelDownEnabled)(LnvISmtc_ *This, unsigned char v);
    HRESULT (STDMETHODCALLTYPE *add_ButtonPressed)(LnvISmtc_ *This, void *handler, LnvEventToken_ *token);
    HRESULT (STDMETHODCALLTYPE *remove_ButtonPressed)(LnvISmtc_ *This, LnvEventToken_ token);
    HRESULT (STDMETHODCALLTYPE *add_PropertyChanged)(LnvISmtc_ *This, void *handler, LnvEventToken_ *token);
    HRESULT (STDMETHODCALLTYPE *remove_PropertyChanged)(LnvISmtc_ *This, LnvEventToken_ token);
} LnvISmtcVtbl_;
struct LnvISmtc_ { const LnvISmtcVtbl_ *lpVtbl; };

typedef struct LnvISmtc2_ LnvISmtc2_;
typedef struct LnvISmtc2Vtbl_ {
    LNV_IINSPECTABLE_PREFIX_(LnvISmtc2_);
    HRESULT (STDMETHODCALLTYPE *get_AutoRepeatMode)(LnvISmtc2_ *This, enum LnvSmtcRepeatMode_ *v);
    HRESULT (STDMETHODCALLTYPE *put_AutoRepeatMode)(LnvISmtc2_ *This, enum LnvSmtcRepeatMode_ v);
    HRESULT (STDMETHODCALLTYPE *get_ShuffleEnabled)(LnvISmtc2_ *This, unsigned char *v);
    HRESULT (STDMETHODCALLTYPE *put_ShuffleEnabled)(LnvISmtc2_ *This, unsigned char v);
    HRESULT (STDMETHODCALLTYPE *get_PlaybackRate)(LnvISmtc2_ *This, DOUBLE *v);
    HRESULT (STDMETHODCALLTYPE *put_PlaybackRate)(LnvISmtc2_ *This, DOUBLE v);
    HRESULT (STDMETHODCALLTYPE *UpdateTimelineProperties)(LnvISmtc2_ *This, LnvITimelineProps_ *tl);
    HRESULT (STDMETHODCALLTYPE *add_PlaybackPositionChangeRequested)(LnvISmtc2_ *This, void *handler, LnvEventToken_ *token);
    HRESULT (STDMETHODCALLTYPE *remove_PlaybackPositionChangeRequested)(LnvISmtc2_ *This, LnvEventToken_ token);
    HRESULT (STDMETHODCALLTYPE *add_PlaybackRateChangeRequested)(LnvISmtc2_ *This, void *handler, LnvEventToken_ *token);
    HRESULT (STDMETHODCALLTYPE *remove_PlaybackRateChangeRequested)(LnvISmtc2_ *This, LnvEventToken_ token);
    HRESULT (STDMETHODCALLTYPE *add_ShuffleEnabledChangeRequested)(LnvISmtc2_ *This, void *handler, LnvEventToken_ *token);
    HRESULT (STDMETHODCALLTYPE *remove_ShuffleEnabledChangeRequested)(LnvISmtc2_ *This, LnvEventToken_ token);
    HRESULT (STDMETHODCALLTYPE *add_AutoRepeatModeChangeRequested)(LnvISmtc2_ *This, void *handler, LnvEventToken_ *token);
    HRESULT (STDMETHODCALLTYPE *remove_AutoRepeatModeChangeRequested)(LnvISmtc2_ *This, LnvEventToken_ token);
} LnvISmtc2Vtbl_;
struct LnvISmtc2_ { const LnvISmtc2Vtbl_ *lpVtbl; };

typedef struct LnvIBtnArgs_ LnvIBtnArgs_;
typedef struct LnvIBtnArgsVtbl_ {
    LNV_IINSPECTABLE_PREFIX_(LnvIBtnArgs_);
    HRESULT (STDMETHODCALLTYPE *get_Button)(LnvIBtnArgs_ *This, enum LnvSmtcButton_ *v);
} LnvIBtnArgsVtbl_;
struct LnvIBtnArgs_ { const LnvIBtnArgsVtbl_ *lpVtbl; };

typedef struct LnvIPosArgs_ LnvIPosArgs_;
typedef struct LnvIPosArgsVtbl_ {
    LNV_IINSPECTABLE_PREFIX_(LnvIPosArgs_);
    HRESULT (STDMETHODCALLTYPE *get_RequestedPlaybackPosition)(LnvIPosArgs_ *This, LnvTimeSpan_ *v);
} LnvIPosArgsVtbl_;
struct LnvIPosArgs_ { const LnvIPosArgsVtbl_ *lpVtbl; };

typedef struct LnvIRateArgs_ LnvIRateArgs_;
typedef struct LnvIRateArgsVtbl_ {
    LNV_IINSPECTABLE_PREFIX_(LnvIRateArgs_);
    HRESULT (STDMETHODCALLTYPE *get_RequestedPlaybackRate)(LnvIRateArgs_ *This, DOUBLE *v);
} LnvIRateArgsVtbl_;
struct LnvIRateArgs_ { const LnvIRateArgsVtbl_ *lpVtbl; };

typedef struct LnvIShuffleArgs_ LnvIShuffleArgs_;
typedef struct LnvIShuffleArgsVtbl_ {
    LNV_IINSPECTABLE_PREFIX_(LnvIShuffleArgs_);
    HRESULT (STDMETHODCALLTYPE *get_RequestedShuffleEnabled)(LnvIShuffleArgs_ *This, unsigned char *v);
} LnvIShuffleArgsVtbl_;
struct LnvIShuffleArgs_ { const LnvIShuffleArgsVtbl_ *lpVtbl; };

typedef struct LnvIRepeatArgs_ LnvIRepeatArgs_;
typedef struct LnvIRepeatArgsVtbl_ {
    LNV_IINSPECTABLE_PREFIX_(LnvIRepeatArgs_);
    HRESULT (STDMETHODCALLTYPE *get_RequestedAutoRepeatMode)(LnvIRepeatArgs_ *This, enum LnvSmtcRepeatMode_ *v);
} LnvIRepeatArgsVtbl_;
struct LnvIRepeatArgs_ { const LnvIRepeatArgsVtbl_ *lpVtbl; };

typedef struct LnvIRas_ LnvIRas_;
typedef struct LnvIRasVtbl_ {
    LNV_IINSPECTABLE_PREFIX_(LnvIRas_);
    HRESULT (STDMETHODCALLTYPE *get_Size)(LnvIRas_ *This, UINT64 *v);
    HRESULT (STDMETHODCALLTYPE *put_Size)(LnvIRas_ *This, UINT64 v);
    HRESULT (STDMETHODCALLTYPE *GetInputStreamAt)(LnvIRas_ *This, UINT64 pos, void **out);
    HRESULT (STDMETHODCALLTYPE *GetOutputStreamAt)(LnvIRas_ *This, UINT64 pos, void **out);
    HRESULT (STDMETHODCALLTYPE *get_Position)(LnvIRas_ *This, UINT64 *v);
    HRESULT (STDMETHODCALLTYPE *Seek)(LnvIRas_ *This, UINT64 pos);
    HRESULT (STDMETHODCALLTYPE *CloneStream)(LnvIRas_ *This, void **out);
    HRESULT (STDMETHODCALLTYPE *get_CanRead)(LnvIRas_ *This, unsigned char *v);
    HRESULT (STDMETHODCALLTYPE *get_CanWrite)(LnvIRas_ *This, unsigned char *v);
} LnvIRasVtbl_;
struct LnvIRas_ { const LnvIRasVtbl_ *lpVtbl; };

typedef struct LnvIRasRefStatics_ LnvIRasRefStatics_;
typedef struct LnvIRasRefStaticsVtbl_ {
    LNV_IINSPECTABLE_PREFIX_(LnvIRasRefStatics_);
    HRESULT (STDMETHODCALLTYPE *CreateFromFile)(LnvIRasRefStatics_ *This, void *file, void **out);
    HRESULT (STDMETHODCALLTYPE *CreateFromUri)(LnvIRasRefStatics_ *This, void *uri, void **out);
    HRESULT (STDMETHODCALLTYPE *CreateFromStream)(LnvIRasRefStatics_ *This, LnvIRas_ *stream, void **out);
} LnvIRasRefStaticsVtbl_;
struct LnvIRasRefStatics_ { const LnvIRasRefStaticsVtbl_ *lpVtbl; };

typedef struct LnvIDataWriter_ LnvIDataWriter_;
typedef struct LnvIDataWriterVtbl_ {
    LNV_IINSPECTABLE_PREFIX_(LnvIDataWriter_);
    HRESULT (STDMETHODCALLTYPE *get_UnstoredBufferLength)(LnvIDataWriter_ *This, UINT32 *v);
    HRESULT (STDMETHODCALLTYPE *get_UnicodeEncoding)(LnvIDataWriter_ *This, int *v);
    HRESULT (STDMETHODCALLTYPE *put_UnicodeEncoding)(LnvIDataWriter_ *This, int v);
    HRESULT (STDMETHODCALLTYPE *get_ByteOrder)(LnvIDataWriter_ *This, int *v);
    HRESULT (STDMETHODCALLTYPE *put_ByteOrder)(LnvIDataWriter_ *This, int v);
    HRESULT (STDMETHODCALLTYPE *WriteByte)(LnvIDataWriter_ *This, BYTE v);
    HRESULT (STDMETHODCALLTYPE *WriteBytes)(LnvIDataWriter_ *This, UINT32 len, BYTE *v);
    void *pad_writers[16]; /* WriteBuffer (13) .. MeasureString (28) */
    HRESULT (STDMETHODCALLTYPE *StoreAsync)(LnvIDataWriter_ *This, void **op);
    HRESULT (STDMETHODCALLTYPE *FlushAsync)(LnvIDataWriter_ *This, void **op);
    HRESULT (STDMETHODCALLTYPE *DetachBuffer)(LnvIDataWriter_ *This, void **buf);
    HRESULT (STDMETHODCALLTYPE *DetachStream)(LnvIDataWriter_ *This, void **stream);
} LnvIDataWriterVtbl_;
struct LnvIDataWriter_ { const LnvIDataWriterVtbl_ *lpVtbl; };

typedef struct LnvIDataWriterFactory_ LnvIDataWriterFactory_;
typedef struct LnvIDataWriterFactoryVtbl_ {
    LNV_IINSPECTABLE_PREFIX_(LnvIDataWriterFactory_);
    HRESULT (STDMETHODCALLTYPE *CreateDataWriter)(LnvIDataWriterFactory_ *This, void *out_stream,
                                                  LnvIDataWriter_ **out_writer);
} LnvIDataWriterFactoryVtbl_;
struct LnvIDataWriterFactory_ { const LnvIDataWriterFactoryVtbl_ *lpVtbl; };

/* ---- Dynamic combase.dll WinRT loader -------------------------------------------------------- */
typedef HRESULT (WINAPI *LnvRoGetActivationFactoryFn_)(LnvHString_ classId, const GUID *iid, void **factory);
typedef HRESULT (WINAPI *LnvRoActivateInstanceFn_)(LnvHString_ classId, LnvIInspectable_ **instance);
typedef HRESULT (WINAPI *LnvWinCreateStrRefFn_)(PCWSTR src, UINT32 len, LnvHStringHeader_ *hdr, LnvHString_ *out);
typedef HRESULT (WINAPI *LnvWinCreateStrFn_)(PCWSTR src, UINT32 len, LnvHString_ *out);
typedef HRESULT (WINAPI *LnvWinDeleteStrFn_)(LnvHString_ str);

typedef struct LnvCombaseApi_ {
    bool loaded;
    LnvRoGetActivationFactoryFn_ get_factory;
    LnvRoActivateInstanceFn_ activate;
    LnvWinCreateStrRefFn_ str_ref;
    LnvWinCreateStrFn_ str_create;
    LnvWinDeleteStrFn_ str_delete;
} LnvCombaseApi_;

static LnvCombaseApi_ lnv_combase_;

static bool lnv_load_combase_fn_(HMODULE mod, const char *name, void *out_ptr)
{
    FARPROC fp = GetProcAddress(mod, name);
    if (fp == NULL) return false;
    memcpy(out_ptr, &fp, sizeof(fp));
    return true;
}

static bool lnv_combase_ensure_(void)
{
    HMODULE mod;
    if (lnv_combase_.loaded) return true;
    mod = LoadLibraryExW(L"combase.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (mod == NULL) return false;
    if (!lnv_load_combase_fn_(mod, "RoGetActivationFactory", &lnv_combase_.get_factory) ||
        !lnv_load_combase_fn_(mod, "RoActivateInstance", &lnv_combase_.activate) ||
        !lnv_load_combase_fn_(mod, "WindowsCreateStringReference", &lnv_combase_.str_ref) ||
        !lnv_load_combase_fn_(mod, "WindowsCreateString", &lnv_combase_.str_create) ||
        !lnv_load_combase_fn_(mod, "WindowsDeleteString", &lnv_combase_.str_delete)) {
        FreeLibrary(mod);
        return false;
    }
    lnv_combase_.loaded = true;
    return true;
}

static HRESULT lnv_utf8_to_hstring_(const char *utf8, LnvHString_ *out)
{
    int wlen;
    WCHAR *wbuf;
    HRESULT hr;
    *out = NULL;
    if (utf8 == NULL || utf8[0] == '\0') return S_OK;
    wlen = MultiByteToWideChar(CP_UTF8, 0, utf8, -1, NULL, 0);
    if (wlen <= 0) return E_INVALIDARG;
    wbuf = (WCHAR *)malloc((size_t)wlen * sizeof(WCHAR));
    if (wbuf == NULL) return E_OUTOFMEMORY;
    (void)MultiByteToWideChar(CP_UTF8, 0, utf8, -1, wbuf, wlen);
    hr = lnv_combase_.str_create(wbuf, (UINT32)(wlen - 1), out);
    free(wbuf);
    return hr;
}

/* ---- Refcounted agile event handler + shared queue ------------------------------------------- */
#define LNV_WIN32_MC_MAX_INBOUND_ 64u

#define LNV_WIN32_MC_WAKE_MSG_ (WM_APP + 0x41u)

typedef struct LnvWin32SmtcShared_ {
    SRWLOCK lock;
    LONG refs;
    bool alive;
    HWND wake_hwnd;
    LnvMediaControls *owner_mc;
    LnvMediaControlEventData queue[LNV_WIN32_MC_MAX_INBOUND_];
    uint32_t head;
    uint32_t count;
} LnvWin32SmtcShared_;

static LRESULT CALLBACK lnv_win32_mc_wndproc_(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == LNV_WIN32_MC_WAKE_MSG_) {
        LnvPlatform *p = (LnvPlatform *)(uintptr_t)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
        if (p != NULL) lnv_platform_wake(p);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static HWND lnv_win32_mc_create_wake_hwnd_(LnvPlatform *p)
{
    static const WCHAR k_cls[] = L"LunivectMediaControlsWake";
    HMODULE hmod = NULL;
    WNDCLASSEXW wc;
    HWND hwnd;
    (void)GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                             GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                             (LPCWSTR)(uintptr_t)lnv_win32_mc_wndproc_, &hmod);
    memset(&wc, 0, sizeof(wc));
    wc.cbSize = (UINT)sizeof(wc);
    wc.lpfnWndProc = lnv_win32_mc_wndproc_;
    wc.hInstance = hmod;
    wc.lpszClassName = k_cls;
    if (RegisterClassExW(&wc) == 0 && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        return NULL;
    }
    hwnd = CreateWindowExW(0, k_cls, L"", 0, 0, 0, 0, 0, HWND_MESSAGE, NULL, hmod, NULL);
    if (hwnd != NULL) {
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)(uintptr_t)p);
    }
    return hwnd;
}

static void lnv_win32_shared_retain_(LnvWin32SmtcShared_ *sh)
{
    InterlockedIncrement(&sh->refs);
}

static void lnv_win32_shared_release_(LnvWin32SmtcShared_ *sh)
{
    if (sh == NULL) return;
    if (InterlockedDecrement(&sh->refs) == 0) {
        free(sh);
    }
}

static void (*lnv_win32_wake_hook_for_test_)(void *user) = NULL;
static void *lnv_win32_wake_hook_user_for_test_ = NULL;

static void lnv_win32_shared_push_(LnvWin32SmtcShared_ *sh, const LnvMediaControlEventData *ev)
{
    void (*hook)(void *) = lnv_win32_wake_hook_for_test_;
    void *hook_user = lnv_win32_wake_hook_user_for_test_;
    AcquireSRWLockExclusive(&sh->lock);
    if (sh->alive && sh->owner_mc != NULL && sh->wake_hwnd != NULL) {
        uint32_t idx;
        if (sh->count == LNV_WIN32_MC_MAX_INBOUND_) {
            sh->head = (sh->head + 1u) % LNV_WIN32_MC_MAX_INBOUND_;
            sh->count--;
        }
        idx = (sh->head + sh->count) % LNV_WIN32_MC_MAX_INBOUND_;
        sh->queue[idx] = *ev;
        sh->queue[idx].size = (uint32_t)sizeof(*ev);
        sh->queue[idx].controls = sh->owner_mc;
        sh->count++;
        if (hook != NULL) hook(hook_user);
        /* PostMessageW does not touch LnvPlatform or acquire SDL's event-watch lock,
         * avoiding AB-BA deadlock with live-resize callbacks (PR #398 Blocker 2). */
        (void)PostMessageW(sh->wake_hwnd, LNV_WIN32_MC_WAKE_MSG_, 0, 0);
    }
    ReleaseSRWLockExclusive(&sh->lock);
}

void lnv_win32_media_controls_set_wake_hook_for_test_(void (*hook)(void *user), void *user)
{
    lnv_win32_wake_hook_for_test_ = hook;
    lnv_win32_wake_hook_user_for_test_ = user;
}

typedef enum LnvWin32HandlerKind_ {
    LNV_H_BTN_ = 0,
    LNV_H_POS_ = 1,
    LNV_H_RATE_ = 2,
    LNV_H_SHUFFLE_ = 3,
    LNV_H_REPEAT_ = 4
} LnvWin32HandlerKind_;

typedef struct LnvWin32Handler_ LnvWin32Handler_;
typedef struct LnvWin32HandlerVtbl_ {
    HRESULT (STDMETHODCALLTYPE *QueryInterface)(LnvWin32Handler_ *This, const GUID *riid, void **ppv);
    ULONG   (STDMETHODCALLTYPE *AddRef)(LnvWin32Handler_ *This);
    ULONG   (STDMETHODCALLTYPE *Release)(LnvWin32Handler_ *This);
    HRESULT (STDMETHODCALLTYPE *Invoke)(LnvWin32Handler_ *This, void *sender, void *args);
} LnvWin32HandlerVtbl_;

struct LnvWin32Handler_ {
    const LnvWin32HandlerVtbl_ *lpVtbl;
    LONG refs;
    LnvWin32HandlerKind_ kind;
    GUID iid;
    LnvWin32SmtcShared_ *shared;
};

static HRESULT STDMETHODCALLTYPE lnv_wh_qi_(LnvWin32Handler_ *This, const GUID *riid, void **ppv)
{
    if (ppv == NULL) return E_POINTER;
    if (memcmp(riid, &LNV_IID_IUNKNOWN_, sizeof(GUID)) == 0 ||
        memcmp(riid, &LNV_IID_IAGILE_, sizeof(GUID)) == 0 ||
        memcmp(riid, &This->iid, sizeof(GUID)) == 0) {
        *ppv = This;
        InterlockedIncrement(&This->refs);
        return S_OK;
    }
    *ppv = NULL;
    return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE lnv_wh_addref_(LnvWin32Handler_ *This)
{
    return (ULONG)InterlockedIncrement(&This->refs);
}

static ULONG STDMETHODCALLTYPE lnv_wh_release_(LnvWin32Handler_ *This)
{
    LONG r = InterlockedDecrement(&This->refs);
    if (r == 0) {
        lnv_win32_shared_release_(This->shared);
        free(This);
    }
    return (ULONG)r;
}

static HRESULT STDMETHODCALLTYPE lnv_wh_invoke_(LnvWin32Handler_ *This, void *sender, void *args)
{
    LnvMediaControlEventData ev = lnv_media_control_event_data_default();
    LNV_UNUSED(sender);
    if (args == NULL) return S_OK;
    if (This->kind == LNV_H_BTN_) {
        LnvIBtnArgs_ *ba = (LnvIBtnArgs_ *)args;
        enum LnvSmtcButton_ b = LNV_SMTC_BTN_PLAY_;
        if (FAILED(ba->lpVtbl->get_Button(ba, &b))) return S_OK;
        switch (b) {
        case LNV_SMTC_BTN_PLAY_: ev.cmd = LNV_MEDIA_CMD_PLAY; break;
        case LNV_SMTC_BTN_PAUSE_: ev.cmd = LNV_MEDIA_CMD_PAUSE; break;
        case LNV_SMTC_BTN_STOP_: ev.cmd = LNV_MEDIA_CMD_STOP; break;
        case LNV_SMTC_BTN_NEXT_: ev.cmd = LNV_MEDIA_CMD_NEXT; break;
        case LNV_SMTC_BTN_PREV_: ev.cmd = LNV_MEDIA_CMD_PREVIOUS; break;
        case LNV_SMTC_BTN_FF_: ev.cmd = LNV_MEDIA_CMD_SEEK_REL; ev.delta_ns = 10000000000ll; break;
        case LNV_SMTC_BTN_REW_: ev.cmd = LNV_MEDIA_CMD_SEEK_REL; ev.delta_ns = -10000000000ll; break;
        default: return S_OK;
        }
    } else if (This->kind == LNV_H_POS_) {
        LnvIPosArgs_ *pa = (LnvIPosArgs_ *)args;
        LnvTimeSpan_ ts = {0};
        if (FAILED(pa->lpVtbl->get_RequestedPlaybackPosition(pa, &ts))) return S_OK;
        ev.cmd = LNV_MEDIA_CMD_SEEK_TO;
        ev.position_ns = ts.duration > INT64_MAX / 100ll ? INT64_MAX
                         : (ts.duration > 0 ? ts.duration * 100ll : 0ll);
    } else if (This->kind == LNV_H_RATE_) {
        LnvIRateArgs_ *ra = (LnvIRateArgs_ *)args;
        DOUBLE rate = 1.0;
        if (FAILED(ra->lpVtbl->get_RequestedPlaybackRate(ra, &rate))) return S_OK;
        if (!isfinite(rate) || !(rate > 0.0)) return S_OK;
        ev.cmd = LNV_MEDIA_CMD_SET_RATE;
        ev.playback_rate = rate;
    } else if (This->kind == LNV_H_SHUFFLE_) {
        LnvIShuffleArgs_ *sa = (LnvIShuffleArgs_ *)args;
        unsigned char en = 0u;
        if (FAILED(sa->lpVtbl->get_RequestedShuffleEnabled(sa, &en))) return S_OK;
        ev.cmd = LNV_MEDIA_CMD_SET_SHUFFLE;
        ev.shuffle = (en != 0u);
    } else if (This->kind == LNV_H_REPEAT_) {
        LnvIRepeatArgs_ *ra = (LnvIRepeatArgs_ *)args;
        enum LnvSmtcRepeatMode_ m = LNV_SMTC_REPEAT_NONE_;
        if (FAILED(ra->lpVtbl->get_RequestedAutoRepeatMode(ra, &m))) return S_OK;
        ev.cmd = LNV_MEDIA_CMD_SET_REPEAT;
        if (m == LNV_SMTC_REPEAT_TRACK_) ev.repeat = LNV_MEDIA_REPEAT_TRACK;
        else if (m == LNV_SMTC_REPEAT_LIST_) ev.repeat = LNV_MEDIA_REPEAT_ALL;
        else ev.repeat = LNV_MEDIA_REPEAT_OFF;
    }
    if (ev.cmd != 0u) lnv_win32_shared_push_(This->shared, &ev);
    return S_OK;
}

static const LnvWin32HandlerVtbl_ lnv_wh_vtbl_ = {
    lnv_wh_qi_, lnv_wh_addref_, lnv_wh_release_, lnv_wh_invoke_
};

static LnvWin32Handler_ *lnv_wh_create_(LnvWin32HandlerKind_ kind, const GUID *iid, LnvWin32SmtcShared_ *sh)
{
    LnvWin32Handler_ *h = (LnvWin32Handler_ *)malloc(sizeof(*h));
    if (h == NULL) return NULL;
    h->lpVtbl = &lnv_wh_vtbl_;
    h->refs = 1;
    h->kind = kind;
    h->iid = *iid;
    h->shared = sh;
    lnv_win32_shared_retain_(sh);
    return h;
}

typedef struct LnvWin32Smtc_ {
    LnvWin32SmtcShared_ *shared;
    LnvISmtc_ *smtc;
    LnvISmtc2_ *smtc2;
    LnvIDisplayUpdater_ *updater;
    LnvEventToken_ tok_btn;
    LnvEventToken_ tok_pos;
    LnvEventToken_ tok_rate;
    LnvEventToken_ tok_shuffle;
    LnvEventToken_ tok_repeat;
    bool has_tok_btn;
    bool has_tok_pos;
    bool has_tok_rate;
    bool has_tok_shuffle;
    bool has_tok_repeat;
    int64_t pos_ns;
    int64_t dur_ns;
    double rate;
    int64_t sampled_mono_ns;
    LnvMediaPlaybackState state;
} LnvWin32Smtc_;

static void lnv_win32_smtc_release_com_(LnvWin32Smtc_ *st)
{
    if (st->updater != NULL) {
        (void)st->updater->lpVtbl->ClearAll(st->updater);
        (void)st->updater->lpVtbl->Update(st->updater);
        st->updater->lpVtbl->Release(st->updater);
        st->updater = NULL;
    }
    if (st->smtc2 != NULL) {
        if (st->has_tok_pos) (void)st->smtc2->lpVtbl->remove_PlaybackPositionChangeRequested(st->smtc2, st->tok_pos);
        if (st->has_tok_rate) (void)st->smtc2->lpVtbl->remove_PlaybackRateChangeRequested(st->smtc2, st->tok_rate);
        if (st->has_tok_shuffle) (void)st->smtc2->lpVtbl->remove_ShuffleEnabledChangeRequested(st->smtc2, st->tok_shuffle);
        if (st->has_tok_repeat) (void)st->smtc2->lpVtbl->remove_AutoRepeatModeChangeRequested(st->smtc2, st->tok_repeat);
        st->has_tok_pos = st->has_tok_rate = st->has_tok_shuffle = st->has_tok_repeat = false;
        st->smtc2->lpVtbl->Release(st->smtc2);
        st->smtc2 = NULL;
    }
    if (st->smtc != NULL) {
        if (st->has_tok_btn) (void)st->smtc->lpVtbl->remove_ButtonPressed(st->smtc, st->tok_btn);
        st->has_tok_btn = false;
        (void)st->smtc->lpVtbl->put_IsEnabled(st->smtc, 0u);
        st->smtc->lpVtbl->Release(st->smtc);
        st->smtc = NULL;
    }
    if (st->shared != NULL) {
        HWND wh = NULL;
        AcquireSRWLockExclusive(&st->shared->lock);
        st->shared->alive = false;
        st->shared->owner_mc = NULL;
        wh = st->shared->wake_hwnd;
        st->shared->wake_hwnd = NULL;
        st->shared->head = 0u;
        st->shared->count = 0u;
        ReleaseSRWLockExclusive(&st->shared->lock);
        if (wh != NULL) {
            SetWindowLongPtrW(wh, GWLP_USERDATA, 0);
            DestroyWindow(wh);
        }
    }
}

static bool lnv_win32_make_thumb_ref_(const uint8_t *bytes, size_t len, void **out_ref)
{
    static const WCHAR k_ras[] = L"Windows.Storage.Streams.InMemoryRandomAccessStream";
    static const WCHAR k_dw[] = L"Windows.Storage.Streams.DataWriter";
    static const WCHAR k_ras_ref[] = L"Windows.Storage.Streams.RandomAccessStreamReference";
    LnvHStringHeader_ h1, h2, h3;
    LnvHString_ hs1 = NULL, hs2 = NULL, hs3 = NULL;
    LnvIInspectable_ *ins = NULL;
    LnvIRas_ *ras = NULL;
    void *out_stream = NULL;
    LnvIDataWriterFactory_ *dwf = NULL;
    LnvIDataWriter_ *dw = NULL;
    void *op = NULL;
    LnvIAsyncInfo_ *ainfo = NULL;
    LnvIRasRefStatics_ *statics = NULL;
    bool ok = false;
    HRESULT hr;

    *out_ref = NULL;
    if (bytes == NULL || len == 0u || len > (size_t)UINT32_MAX) return false;
    if (FAILED(lnv_combase_.str_ref(k_ras, (UINT32)(sizeof(k_ras) / sizeof(WCHAR) - 1u), &h1, &hs1))) return false;
    hr = lnv_combase_.activate(hs1, &ins);
    if (FAILED(hr) || ins == NULL) return false;
    hr = ins->lpVtbl->QueryInterface(ins, &LNV_IID_RAS_, (void **)&ras);
    ins->lpVtbl->Release(ins);
    if (FAILED(hr) || ras == NULL) return false;
    hr = ras->lpVtbl->QueryInterface(ras, &LNV_IID_OUTPUT_STREAM_, &out_stream);
    if (FAILED(hr) || out_stream == NULL) goto cleanup;
    if (FAILED(lnv_combase_.str_ref(k_dw, (UINT32)(sizeof(k_dw) / sizeof(WCHAR) - 1u), &h2, &hs2))) goto cleanup;
    hr = lnv_combase_.get_factory(hs2, &LNV_IID_DATA_WRITER_FACTORY_, (void **)&dwf);
    if (FAILED(hr) || dwf == NULL) goto cleanup;
    hr = dwf->lpVtbl->CreateDataWriter(dwf, out_stream, &dw);
    if (FAILED(hr) || dw == NULL) goto cleanup;
    hr = dw->lpVtbl->WriteBytes(dw, (UINT32)len, (BYTE *)(uintptr_t)bytes);
    if (FAILED(hr)) goto cleanup;
    hr = dw->lpVtbl->StoreAsync(dw, &op);
    if (FAILED(hr) || op == NULL) goto cleanup;
    if (SUCCEEDED(((LnvIInspectable_ *)op)->lpVtbl->QueryInterface((LnvIInspectable_ *)op,
                                                                   &LNV_IID_IASYNC_INFO_, (void **)&ainfo))) {
        int i;
        LnvWinrtAsyncStatus_ st = LNV_ASYNC_STARTED_;
        bool completed = false;
        for (i = 0; i < 250; ++i) {
            st = LNV_ASYNC_STARTED_;
            if (FAILED(ainfo->lpVtbl->get_Status(ainfo, &st)) || st != LNV_ASYNC_STARTED_) break;
            Sleep(1);
        }
        completed = (st == LNV_ASYNC_COMPLETED_);
        ainfo->lpVtbl->Close(ainfo);
        ainfo->lpVtbl->Release(ainfo);
        if (!completed) goto cleanup;
    } else {
        goto cleanup;
    }
    ((LnvIInspectable_ *)op)->lpVtbl->Release((LnvIInspectable_ *)op);
    op = NULL;
    {
        void *detached = NULL;
        if (SUCCEEDED(dw->lpVtbl->DetachStream(dw, &detached)) && detached != NULL) {
            ((LnvIInspectable_ *)detached)->lpVtbl->Release((LnvIInspectable_ *)detached);
        }
    }
    (void)ras->lpVtbl->Seek(ras, 0ull);
    if (FAILED(lnv_combase_.str_ref(k_ras_ref, (UINT32)(sizeof(k_ras_ref) / sizeof(WCHAR) - 1u), &h3, &hs3))) goto cleanup;
    hr = lnv_combase_.get_factory(hs3, &LNV_IID_RAS_REF_STATICS_, (void **)&statics);
    if (FAILED(hr) || statics == NULL) goto cleanup;
    if (SUCCEEDED(statics->lpVtbl->CreateFromStream(statics, ras, out_ref)) && *out_ref != NULL) {
        ok = true;
    }

cleanup:
    if (statics != NULL) statics->lpVtbl->Release(statics);
    if (op != NULL) ((LnvIInspectable_ *)op)->lpVtbl->Release((LnvIInspectable_ *)op);
    if (dw != NULL) dw->lpVtbl->Release(dw);
    if (dwf != NULL) dwf->lpVtbl->Release(dwf);
    if (out_stream != NULL) ((LnvIInspectable_ *)out_stream)->lpVtbl->Release((LnvIInspectable_ *)out_stream);
    if (ras != NULL) ras->lpVtbl->Release(ras);
    return ok;
}

static void lnv_win32_sync_cap_handlers_(LnvWin32Smtc_ *st, uint32_t caps)
{
    bool want_pos, want_rate, want_shuf, want_rep;
    if (st->smtc2 == NULL) return;
    want_pos = (caps & LNV_MEDIA_CAP_SEEK) != 0u;
    want_rate = (caps & LNV_MEDIA_CAP_SET_RATE) != 0u;
    want_shuf = (caps & LNV_MEDIA_CAP_SET_SHUFFLE) != 0u;
    want_rep = (caps & LNV_MEDIA_CAP_SET_REPEAT) != 0u;

    if (want_pos && !st->has_tok_pos) {
        LnvWin32Handler_ *h = lnv_wh_create_(LNV_H_POS_, &LNV_IID_TH_POS_, st->shared);
        if (h != NULL) {
            if (SUCCEEDED(st->smtc2->lpVtbl->add_PlaybackPositionChangeRequested(st->smtc2, h, &st->tok_pos))) {
                st->has_tok_pos = true;
            }
            h->lpVtbl->Release(h);
        }
    } else if (!want_pos && st->has_tok_pos) {
        (void)st->smtc2->lpVtbl->remove_PlaybackPositionChangeRequested(st->smtc2, st->tok_pos);
        st->has_tok_pos = false;
    }

    if (want_rate && !st->has_tok_rate) {
        LnvWin32Handler_ *h = lnv_wh_create_(LNV_H_RATE_, &LNV_IID_TH_RATE_, st->shared);
        if (h != NULL) {
            if (SUCCEEDED(st->smtc2->lpVtbl->add_PlaybackRateChangeRequested(st->smtc2, h, &st->tok_rate))) {
                st->has_tok_rate = true;
            }
            h->lpVtbl->Release(h);
        }
    } else if (!want_rate && st->has_tok_rate) {
        (void)st->smtc2->lpVtbl->remove_PlaybackRateChangeRequested(st->smtc2, st->tok_rate);
        st->has_tok_rate = false;
    }

    if (want_shuf && !st->has_tok_shuffle) {
        LnvWin32Handler_ *h = lnv_wh_create_(LNV_H_SHUFFLE_, &LNV_IID_TH_SHUFFLE_, st->shared);
        if (h != NULL) {
            if (SUCCEEDED(st->smtc2->lpVtbl->add_ShuffleEnabledChangeRequested(st->smtc2, h, &st->tok_shuffle))) {
                st->has_tok_shuffle = true;
            }
            h->lpVtbl->Release(h);
        }
    } else if (!want_shuf && st->has_tok_shuffle) {
        (void)st->smtc2->lpVtbl->remove_ShuffleEnabledChangeRequested(st->smtc2, st->tok_shuffle);
        st->has_tok_shuffle = false;
    }

    if (want_rep && !st->has_tok_repeat) {
        LnvWin32Handler_ *h = lnv_wh_create_(LNV_H_REPEAT_, &LNV_IID_TH_REPEAT_, st->shared);
        if (h != NULL) {
            if (SUCCEEDED(st->smtc2->lpVtbl->add_AutoRepeatModeChangeRequested(st->smtc2, h, &st->tok_repeat))) {
                st->has_tok_repeat = true;
            }
            h->lpVtbl->Release(h);
        }
    } else if (!want_rep && st->has_tok_repeat) {
        (void)st->smtc2->lpVtbl->remove_AutoRepeatModeChangeRequested(st->smtc2, st->tok_repeat);
        st->has_tok_repeat = false;
    }
}

static int64_t lnv_win32_extrapolate_pos_ns_(int64_t pos_ns, int64_t dur_ns, double rate,
                                             int64_t sampled_mono_ns, LnvMediaPlaybackState state)
{
    int64_t out = pos_ns > 0 ? pos_ns : 0;
    if (state == LNV_MEDIA_PLAYBACK_PLAYING && sampled_mono_ns > 0 && rate > 0.0) {
        int64_t dt = lnv_time_now_ns() - sampled_mono_ns;
        if (dt > 0) {
            double adv = (double)dt * rate;
            if (adv < (double)(INT64_MAX - out)) out += (int64_t)adv;
        }
    }
    if (dur_ns > 0 && out > dur_ns) out = dur_ns;
    return out;
}

static HRESULT lnv_win32_push_timeline_(LnvWin32Smtc_ *st, int64_t pos_ns, int64_t dur_ns,
                                        double rate, int64_t sampled_mono_ns,
                                        LnvMediaPlaybackState state)
{
    static const WCHAR k_tl[] = L"Windows.Media.SystemMediaTransportControlsTimelineProperties";
    LnvHStringHeader_ hdr;
    LnvHString_ hs = NULL;
    LnvIInspectable_ *ins = NULL;
    LnvITimelineProps_ *tl = NULL;
    LnvTimeSpan_ zero = {0}, end = {0}, pos = {0};
    int64_t eff_pos;
    HRESULT hr = S_OK, first_err = S_OK;
    if (st->smtc2 == NULL) return S_OK;
    if (rate > 0.0) {
        hr = st->smtc2->lpVtbl->put_PlaybackRate(st->smtc2, rate);
        if (FAILED(hr) && SUCCEEDED(first_err)) first_err = hr;
    }
    hr = lnv_combase_.str_ref(k_tl, (UINT32)(sizeof(k_tl) / sizeof(WCHAR) - 1u), &hdr, &hs);
    if (FAILED(hr)) return hr;
    eff_pos = lnv_win32_extrapolate_pos_ns_(pos_ns, dur_ns, rate, sampled_mono_ns, state);
    hr = lnv_combase_.activate(hs, &ins);
    if (FAILED(hr) || ins == NULL) return FAILED(hr) ? hr : E_FAIL;
    hr = ins->lpVtbl->QueryInterface(ins, &LNV_IID_TIMELINE_PROPS_, (void **)&tl);
    if (SUCCEEDED(hr) && tl != NULL) {
        pos.duration = eff_pos / 100ll;
        end.duration = dur_ns > 0 ? dur_ns / 100ll : 0ll;
        hr = tl->lpVtbl->put_StartTime(tl, zero);
        if (FAILED(hr) && SUCCEEDED(first_err)) first_err = hr;
        hr = tl->lpVtbl->put_MinSeekTime(tl, zero);
        if (FAILED(hr) && SUCCEEDED(first_err)) first_err = hr;
        hr = tl->lpVtbl->put_EndTime(tl, end);
        if (FAILED(hr) && SUCCEEDED(first_err)) first_err = hr;
        hr = tl->lpVtbl->put_MaxSeekTime(tl, end);
        if (FAILED(hr) && SUCCEEDED(first_err)) first_err = hr;
        hr = tl->lpVtbl->put_Position(tl, pos);
        if (FAILED(hr) && SUCCEEDED(first_err)) first_err = hr;
        hr = st->smtc2->lpVtbl->UpdateTimelineProperties(st->smtc2, tl);
        if (FAILED(hr) && SUCCEEDED(first_err)) first_err = hr;
        tl->lpVtbl->Release(tl);
    } else if (SUCCEEDED(first_err)) {
        first_err = FAILED(hr) ? hr : E_FAIL;
    }
    ins->lpVtbl->Release(ins);
    return first_err;
}

/* ---- Platform backend hooks ------------------------------------------------------------------ */
LnvResult lnv_win32_media_controls_create_(LnvPlatform *p, LnvMediaControls *mc, LnvPlatformWindow *w,
                                           const char *app_id, const char *display_name,
                                           uint32_t flags, bool enable_bg_audio)
{
    static const WCHAR k_smtc[] = L"Windows.Media.SystemMediaTransportControls";
    HWND hwnd;
    LnvHStringHeader_ hdr;
    LnvHString_ hs = NULL;
    LnvISmtcInterop_ *interop = NULL;
    LnvWin32Smtc_ *st;
    LnvWin32Handler_ *hb = NULL;
    HRESULT hr;
    LNV_UNUSED(app_id);
    LNV_UNUSED(display_name);
    LNV_UNUSED(flags);
    LNV_UNUSED(enable_bg_audio);

    if (w == NULL) {
        return lnv_platform_fail_(p, LNV_ERR_PRECONDITION,
                                  "lnv_media_controls_create: Windows SMTC requires a non-NULL window");
    }
    if (w->surface.kind != LNV_NATIVE_SURFACE_WIN32 || w->surface.window == NULL) {
        return lnv_platform_fail_(p, LNV_ERR_UNSUPPORTED,
                                  "lnv_media_controls_create: window has no Win32 HWND");
    }
    hwnd = (HWND)w->surface.window;
    if (!lnv_combase_ensure_()) {
        return lnv_platform_fail_(p, LNV_ERR_UNSUPPORTED,
                                  "lnv_media_controls_create: WinRT combase.dll unavailable");
    }
    st = (LnvWin32Smtc_ *)lnv_alloc(p->allocator, sizeof(*st), LNV_ALIGNOF(LnvWin32Smtc_));
    if (st == NULL) {
        return lnv_platform_fail_(p, LNV_ERR_OUT_OF_MEMORY,
                                  "lnv_media_controls_create: out of memory allocating SMTC state");
    }
    memset(st, 0, sizeof(*st));
    st->rate = 1.0;
    st->state = LNV_MEDIA_PLAYBACK_STOPPED;
    st->shared = (LnvWin32SmtcShared_ *)calloc(1u, sizeof(LnvWin32SmtcShared_));
    if (st->shared == NULL) {
        lnv_free(p->allocator, st, sizeof(*st), LNV_ALIGNOF(LnvWin32Smtc_));
        return lnv_platform_fail_(p, LNV_ERR_OUT_OF_MEMORY,
                                  "lnv_media_controls_create: out of memory allocating SMTC shared state");
    }
    InitializeSRWLock(&st->shared->lock);
    st->shared->refs = 1;
    st->shared->alive = true;
    st->shared->owner_mc = mc;

    hr = lnv_combase_.str_ref(k_smtc, (UINT32)(sizeof(k_smtc) / sizeof(WCHAR) - 1u), &hdr, &hs);
    if (SUCCEEDED(hr)) {
        hr = lnv_combase_.get_factory(hs, &LNV_IID_SMTC_INTEROP_, (void **)&interop);
    }
    if (FAILED(hr) || interop == NULL) {
        lnv_win32_shared_release_(st->shared);
        lnv_free(p->allocator, st, sizeof(*st), LNV_ALIGNOF(LnvWin32Smtc_));
        return lnv_platform_fail_(p, LNV_ERR_UNSUPPORTED,
                                  "lnv_media_controls_create: SMTC interop unavailable (0x%08lx)", (unsigned long)hr);
    }
    hr = interop->lpVtbl->GetForWindow(interop, hwnd, &LNV_IID_SMTC_, (void **)&st->smtc);
    interop->lpVtbl->Release(interop);
    if (FAILED(hr) || st->smtc == NULL) {
        lnv_win32_shared_release_(st->shared);
        lnv_free(p->allocator, st, sizeof(*st), LNV_ALIGNOF(LnvWin32Smtc_));
        return lnv_platform_fail_(p, LNV_ERR_UNSUPPORTED,
                                  "lnv_media_controls_create: GetForWindow failed (0x%08lx)", (unsigned long)hr);
    }
    st->shared->wake_hwnd = lnv_win32_mc_create_wake_hwnd_(p);
    if (st->shared->wake_hwnd == NULL) {
        DWORD err = GetLastError();
        st->smtc->lpVtbl->Release(st->smtc);
        st->smtc = NULL;
        lnv_win32_shared_release_(st->shared);
        lnv_free(p->allocator, st, sizeof(*st), LNV_ALIGNOF(LnvWin32Smtc_));
        return lnv_platform_fail_(p, LNV_ERR_IO,
                                  "lnv_media_controls_create: CreateWindowExW(HWND_MESSAGE) failed (err=%lu)",
                                  (unsigned long)err);
    }
    hr = st->smtc->lpVtbl->get_DisplayUpdater(st->smtc, &st->updater);
    if (FAILED(hr) || st->updater == NULL) {
        lnv_win32_smtc_release_com_(st);
        lnv_win32_shared_release_(st->shared);
        lnv_free(p->allocator, st, sizeof(*st), LNV_ALIGNOF(LnvWin32Smtc_));
        return lnv_platform_fail_(p, LNV_ERR_UNSUPPORTED,
                                  "lnv_media_controls_create: get_DisplayUpdater failed (0x%08lx)", (unsigned long)hr);
    }
    (void)st->smtc->lpVtbl->QueryInterface(st->smtc, &LNV_IID_SMTC2_, (void **)&st->smtc2);
    hr = st->smtc->lpVtbl->put_IsEnabled(st->smtc, 1u);
    if (FAILED(hr)) {
        lnv_win32_smtc_release_com_(st);
        lnv_win32_shared_release_(st->shared);
        lnv_free(p->allocator, st, sizeof(*st), LNV_ALIGNOF(LnvWin32Smtc_));
        return lnv_platform_fail_(p, LNV_ERR_UNSUPPORTED,
                                  "lnv_media_controls_create: put_IsEnabled failed (0x%08lx)", (unsigned long)hr);
    }

    /* Register only ButtonPressed unconditionally; SMTC2 handlers follow caps in set_state (PR #398 item 4). */
    hb = lnv_wh_create_(LNV_H_BTN_, &LNV_IID_TH_BTN_, st->shared);
    if (hb == NULL) {
        lnv_win32_smtc_release_com_(st);
        lnv_win32_shared_release_(st->shared);
        lnv_free(p->allocator, st, sizeof(*st), LNV_ALIGNOF(LnvWin32Smtc_));
        return lnv_platform_fail_(p, LNV_ERR_OUT_OF_MEMORY,
                                  "lnv_media_controls_create: out of memory allocating ButtonPressed handler");
    }
    hr = st->smtc->lpVtbl->add_ButtonPressed(st->smtc, hb, &st->tok_btn);
    hb->lpVtbl->Release(hb);
    if (FAILED(hr)) {
        lnv_win32_smtc_release_com_(st);
        lnv_win32_shared_release_(st->shared);
        lnv_free(p->allocator, st, sizeof(*st), LNV_ALIGNOF(LnvWin32Smtc_));
        return lnv_platform_fail_(p, LNV_ERR_UNSUPPORTED,
                                  "lnv_media_controls_create: add_ButtonPressed failed (0x%08lx)", (unsigned long)hr);
    }
    st->has_tok_btn = true;
    lnv_media_controls_set_backend_(mc, st);
    return LNV_OK;
}

void lnv_win32_media_controls_window_lost_(LnvPlatform *p, LnvMediaControls *mc)
{
    LnvWin32Smtc_ *st = (LnvWin32Smtc_ *)lnv_media_controls_get_backend_(mc);
    LNV_UNUSED(p);
    if (st != NULL) lnv_win32_smtc_release_com_(st);
}

void lnv_win32_media_controls_destroy_(LnvPlatform *p, LnvMediaControls *mc)
{
    LnvWin32Smtc_ *st = (LnvWin32Smtc_ *)lnv_media_controls_get_backend_(mc);
    if (st == NULL) return;
    lnv_media_controls_set_backend_(mc, NULL);
    lnv_win32_smtc_release_com_(st);
    lnv_win32_shared_release_(st->shared);
    st->shared = NULL;
    lnv_free(p->allocator, st, sizeof(*st), LNV_ALIGNOF(LnvWin32Smtc_));
}

LnvResult lnv_win32_media_controls_set_state_(LnvPlatform *p, LnvMediaControls *mc,
                                              LnvMediaPlaybackState state, uint32_t caps)
{
    LnvWin32Smtc_ *st = (LnvWin32Smtc_ *)lnv_media_controls_get_backend_(mc);
    enum LnvSmtcStatus_ s = LNV_SMTC_STATUS_STOPPED_;
    HRESULT hr, first_err = S_OK;
    if (st == NULL || st->smtc == NULL) return LNV_ERR_PRECONDITION;
    if (st->state != state && st->sampled_mono_ns > 0) {
        int64_t now_ns = lnv_time_now_ns();
        st->pos_ns = lnv_win32_extrapolate_pos_ns_(st->pos_ns, st->dur_ns, st->rate,
                                                   st->sampled_mono_ns, st->state);
        st->sampled_mono_ns = now_ns;
        st->state = state;
        hr = lnv_win32_push_timeline_(st, st->pos_ns, st->dur_ns, st->rate, st->sampled_mono_ns, st->state);
        if (FAILED(hr) && SUCCEEDED(first_err)) first_err = hr;
    } else {
        st->state = state;
    }
    if (state == LNV_MEDIA_PLAYBACK_PLAYING) s = LNV_SMTC_STATUS_PLAYING_;
    else if (state == LNV_MEDIA_PLAYBACK_PAUSED) s = LNV_SMTC_STATUS_PAUSED_;
    hr = st->smtc->lpVtbl->put_PlaybackStatus(st->smtc, s);
    if (FAILED(hr) && SUCCEEDED(first_err)) first_err = hr;
    hr = st->smtc->lpVtbl->put_IsPlayEnabled(st->smtc, (caps & LNV_MEDIA_CAP_PLAY) ? 1u : 0u);
    if (FAILED(hr) && SUCCEEDED(first_err)) first_err = hr;
    hr = st->smtc->lpVtbl->put_IsPauseEnabled(st->smtc, (caps & LNV_MEDIA_CAP_PAUSE) ? 1u : 0u);
    if (FAILED(hr) && SUCCEEDED(first_err)) first_err = hr;
    hr = st->smtc->lpVtbl->put_IsStopEnabled(st->smtc, (caps & LNV_MEDIA_CAP_STOP) ? 1u : 0u);
    if (FAILED(hr) && SUCCEEDED(first_err)) first_err = hr;
    hr = st->smtc->lpVtbl->put_IsNextEnabled(st->smtc, (caps & LNV_MEDIA_CAP_NEXT) ? 1u : 0u);
    if (FAILED(hr) && SUCCEEDED(first_err)) first_err = hr;
    hr = st->smtc->lpVtbl->put_IsPreviousEnabled(st->smtc, (caps & LNV_MEDIA_CAP_PREVIOUS) ? 1u : 0u);
    if (FAILED(hr) && SUCCEEDED(first_err)) first_err = hr;
    hr = st->smtc->lpVtbl->put_IsFastForwardEnabled(st->smtc, (caps & LNV_MEDIA_CAP_SEEK) ? 1u : 0u);
    if (FAILED(hr) && SUCCEEDED(first_err)) first_err = hr;
    hr = st->smtc->lpVtbl->put_IsRewindEnabled(st->smtc, (caps & LNV_MEDIA_CAP_SEEK) ? 1u : 0u);
    if (FAILED(hr) && SUCCEEDED(first_err)) first_err = hr;
    lnv_win32_sync_cap_handlers_(st, caps);
    if (FAILED(first_err)) {
        return lnv_platform_fail_(p, LNV_ERR_IO,
                                  "lnv_media_controls_set_state: WinRT SMTC call failed (0x%08lx)",
                                  (unsigned long)first_err);
    }
    return LNV_OK;
}

LnvResult lnv_win32_media_controls_set_shuffle_repeat_(LnvPlatform *p, LnvMediaControls *mc,
                                                       bool shuffle, LnvMediaRepeatMode repeat)
{
    LnvWin32Smtc_ *st = (LnvWin32Smtc_ *)lnv_media_controls_get_backend_(mc);
    enum LnvSmtcRepeatMode_ m = LNV_SMTC_REPEAT_NONE_;
    HRESULT hr, first_err = S_OK;
    if (st == NULL || st->smtc == NULL) return LNV_ERR_PRECONDITION;
    if (st->smtc2 == NULL) return LNV_OK;
    if (repeat == LNV_MEDIA_REPEAT_TRACK) m = LNV_SMTC_REPEAT_TRACK_;
    else if (repeat == LNV_MEDIA_REPEAT_ALL) m = LNV_SMTC_REPEAT_LIST_;
    hr = st->smtc2->lpVtbl->put_ShuffleEnabled(st->smtc2, shuffle ? 1u : 0u);
    if (FAILED(hr) && SUCCEEDED(first_err)) first_err = hr;
    hr = st->smtc2->lpVtbl->put_AutoRepeatMode(st->smtc2, m);
    if (FAILED(hr) && SUCCEEDED(first_err)) first_err = hr;
    if (FAILED(first_err)) {
        return lnv_platform_fail_(p, LNV_ERR_IO,
                                  "lnv_media_controls_set_shuffle_repeat: WinRT SMTC2 call failed (0x%08lx)",
                                  (unsigned long)first_err);
    }
    return LNV_OK;
}

/* WinRT represents an empty string as a NULL HSTRING (S_OK + NULL); check only SUCCEEDED(hr). */
#define LNV_WIN32_PUT_TEXT_(iface, method, utf8, first_err)                    \
    do {                                                                       \
        LnvHString_ lnv_hs_ = NULL;                                            \
        HRESULT lnv_hr_ = lnv_utf8_to_hstring_((utf8), &lnv_hs_);              \
        if (SUCCEEDED(lnv_hr_)) {                                              \
            lnv_hr_ = (iface)->lpVtbl->method((iface), lnv_hs_);               \
            if (lnv_hs_ != NULL) (void)lnv_combase_.str_delete(lnv_hs_);       \
        }                                                                      \
        if (FAILED(lnv_hr_) && SUCCEEDED(first_err)) (first_err) = lnv_hr_;    \
    } while (0)

LnvResult lnv_win32_media_controls_set_metadata_(LnvPlatform *p, LnvMediaControls *mc,
                                                 const char *title, const char *artist,
                                                 const char *album, const char *track_id,
                                                 int64_t duration_ns,
                                                 const uint8_t *artwork_encoded, size_t artwork_encoded_len,
                                                 const uint8_t *artwork_rgba, uint32_t artwork_w, uint32_t artwork_h)
{
    LnvWin32Smtc_ *st = (LnvWin32Smtc_ *)lnv_media_controls_get_backend_(mc);
    LnvIMusicProps_ *mp = NULL;
    LnvIMusicProps2_ *mp2 = NULL;
    HRESULT hr, first_err = S_OK;
    if (st == NULL || st->updater == NULL) return LNV_ERR_PRECONDITION;
    if (title == NULL && artist == NULL && album == NULL && track_id == NULL &&
        artwork_encoded == NULL && artwork_rgba == NULL) {
        st->dur_ns = 0;
        hr = st->updater->lpVtbl->ClearAll(st->updater);
        if (FAILED(hr) && SUCCEEDED(first_err)) first_err = hr;
        hr = st->updater->lpVtbl->Update(st->updater);
        if (FAILED(hr) && SUCCEEDED(first_err)) first_err = hr;
        hr = lnv_win32_push_timeline_(st, st->pos_ns, 0, st->rate, st->sampled_mono_ns, st->state);
        if (FAILED(hr) && SUCCEEDED(first_err)) first_err = hr;
        if (FAILED(first_err)) {
            return lnv_platform_fail_(p, LNV_ERR_IO,
                                      "lnv_media_controls_set_metadata: WinRT clear failed (0x%08lx)",
                                      (unsigned long)first_err);
        }
        return LNV_OK;
    }
    hr = st->updater->lpVtbl->ClearAll(st->updater);
    if (FAILED(hr) && SUCCEEDED(first_err)) first_err = hr;
    hr = st->updater->lpVtbl->put_Type(st->updater, LNV_SMTC_TYPE_MUSIC_);
    if (FAILED(hr) && SUCCEEDED(first_err)) first_err = hr;
    if (track_id != NULL) {
        LNV_WIN32_PUT_TEXT_(st->updater, put_AppMediaId, track_id, first_err);
    }
    hr = st->updater->lpVtbl->get_MusicProperties(st->updater, &mp);
    if (SUCCEEDED(hr) && mp != NULL) {
        if (title != NULL) {
            LNV_WIN32_PUT_TEXT_(mp, put_Title, title, first_err);
        }
        if (artist != NULL) {
            LNV_WIN32_PUT_TEXT_(mp, put_Artist, artist, first_err);
        }
        if (album != NULL) {
            hr = mp->lpVtbl->QueryInterface(mp, &LNV_IID_MUSIC_PROPS2_, (void **)&mp2);
            if (SUCCEEDED(hr) && mp2 != NULL) {
                LNV_WIN32_PUT_TEXT_(mp2, put_AlbumTitle, album, first_err);
                mp2->lpVtbl->Release(mp2);
            } else if (SUCCEEDED(first_err)) {
                first_err = FAILED(hr) ? hr : E_FAIL;
            }
        }
        mp->lpVtbl->Release(mp);
    } else if (SUCCEEDED(first_err)) {
        first_err = FAILED(hr) ? hr : E_FAIL;
    }
    {
        LnvResult art_err = LNV_OK;
        if (artwork_encoded != NULL && artwork_encoded_len > 0u) {
            void *thumb = NULL;
            if (lnv_win32_make_thumb_ref_(artwork_encoded, artwork_encoded_len, &thumb) && thumb != NULL) {
                hr = st->updater->lpVtbl->put_Thumbnail(st->updater, thumb);
                if (FAILED(hr) && SUCCEEDED(first_err)) first_err = hr;
                ((LnvIInspectable_ *)thumb)->lpVtbl->Release((LnvIInspectable_ *)thumb);
            } else {
                art_err = LNV_ERR_IO;
            }
        } else if (artwork_rgba != NULL && artwork_w > 0u && artwork_h > 0u) {
            uint8_t *bmp = NULL;
            size_t bmp_sz = 0u;
            LnvResult er = lnv_media_controls_encode_bmp32_(p->allocator, artwork_rgba, artwork_w, artwork_h,
                                                            &bmp, &bmp_sz);
            if (er == LNV_OK) {
                void *thumb = NULL;
                if (lnv_win32_make_thumb_ref_(bmp, bmp_sz, &thumb) && thumb != NULL) {
                    hr = st->updater->lpVtbl->put_Thumbnail(st->updater, thumb);
                    if (FAILED(hr) && SUCCEEDED(first_err)) first_err = hr;
                    ((LnvIInspectable_ *)thumb)->lpVtbl->Release((LnvIInspectable_ *)thumb);
                } else {
                    art_err = LNV_ERR_IO;
                }
                lnv_free(p->allocator, bmp, bmp_sz, 1u);
            } else {
                art_err = er;
            }
        }
        hr = st->updater->lpVtbl->Update(st->updater);
        if (FAILED(hr) && SUCCEEDED(first_err)) first_err = hr;
        st->dur_ns = duration_ns > 0 ? duration_ns : 0;
        if (st->dur_ns > 0) {
            hr = lnv_win32_push_timeline_(st, st->pos_ns, st->dur_ns, st->rate, st->sampled_mono_ns, st->state);
            if (FAILED(hr) && SUCCEEDED(first_err)) first_err = hr;
        }
        if (FAILED(first_err)) {
            return lnv_platform_fail_(p, LNV_ERR_IO,
                                      "lnv_media_controls_set_metadata: WinRT updater failed (0x%08lx)",
                                      (unsigned long)first_err);
        }
        if (art_err != LNV_OK) {
            return lnv_platform_fail_(p, art_err,
                                      "lnv_media_controls_set_metadata: artwork update failed (%s)",
                                      lnv_result_name(art_err));
        }
    }
    return LNV_OK;
}

LnvResult lnv_win32_media_controls_set_timeline_(LnvPlatform *p, LnvMediaControls *mc,
                                                 int64_t position_ns, int64_t duration_ns,
                                                 double playback_rate, int64_t sampled_mono_ns,
                                                 LnvMediaPlaybackState state, bool jumped)
{
    LnvWin32Smtc_ *st = (LnvWin32Smtc_ *)lnv_media_controls_get_backend_(mc);
    HRESULT hr;
    LNV_UNUSED(jumped);
    if (st == NULL || st->smtc == NULL) return LNV_ERR_PRECONDITION;
    st->pos_ns = position_ns;
    st->dur_ns = duration_ns > 0 ? duration_ns : 0;
    st->rate = playback_rate > 0.0 ? playback_rate : 1.0;
    st->sampled_mono_ns = sampled_mono_ns;
    st->state = state;
    hr = lnv_win32_push_timeline_(st, st->pos_ns, st->dur_ns, st->rate, st->sampled_mono_ns, st->state);
    if (FAILED(hr)) {
        return lnv_platform_fail_(p, LNV_ERR_IO,
                                  "lnv_media_controls_set_timeline: WinRT timeline failed (0x%08lx)",
                                  (unsigned long)hr);
    }
    return LNV_OK;
}

void lnv_win32_media_controls_pump_(LnvPlatform *p)
{
    LnvMediaControls *mc;
    if (p == NULL) return;
    for (mc = p->media_controls; mc != NULL; mc = lnv_media_controls_next_(mc)) {
        LnvWin32Smtc_ *st = (LnvWin32Smtc_ *)lnv_media_controls_get_backend_(mc);
        if (st == NULL || st->shared == NULL) continue;
        for (;;) {
            LnvMediaControlEventData item = lnv_media_control_event_data_default();
            bool got = false;
            AcquireSRWLockExclusive(&st->shared->lock);
            if (st->shared->alive && st->shared->count > 0u) {
                item = st->shared->queue[st->shared->head];
                st->shared->head = (st->shared->head + 1u) % LNV_WIN32_MC_MAX_INBOUND_;
                st->shared->count--;
                got = true;
            }
            ReleaseSRWLockExclusive(&st->shared->lock);
            if (!got) break;
            if (!lnv_media_controls_accept_cmd_(mc, item.cmd)) continue;
            {
                LnvEvent ev;
                memset(&ev, 0, sizeof(ev));
                ev.type = LNV_EVENT_MEDIA_CONTROL;
                ev.window_id = 0u;
                ev.u.media_control = item;
                (void)lnv_platform_queue_event_(p, &ev, NULL, 0u);
            }
        }
    }
}

void lnv_win32_media_controls_push_for_test_(LnvMediaControls *mc, const LnvMediaControlEventData *ev)
{
    LnvWin32Smtc_ *st = (LnvWin32Smtc_ *)lnv_media_controls_get_backend_(mc);
    if (st != NULL && st->shared != NULL && ev != NULL) {
        lnv_win32_shared_push_(st->shared, ev);
    }
}

#endif /* _WIN32 */
