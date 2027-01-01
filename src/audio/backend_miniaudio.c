/*
 * Lunivect Audio - miniaudio 0.11.26 device backend (ADR-0013, RFC-0012).
 * SPDX-License-Identifier: MIT
 *
 * Compiles miniaudio's low-level device layer ONLY (MA_NO_DECODING / MA_NO_ENGINE /
 * MA_NO_NODE_GRAPH / MA_NO_RESOURCE_MANAGER) with MA_API static so zero ma_* symbols
 * are exported from liblunivect.
 */
#include "audio_internal.h"
#if defined(LNV_PLATFORM_IOS) || defined(LNV_PLATFORM_ANDROID)
#  define LNV_MA_PHONE_ 1            /* the system says whose turn it is to be heard */
#include "session_phone.h"
#include "lunivect/core/thread.h"
#endif

#include <stdio.h>
#include <stdlib.h>

#define MA_API static
#define MA_NO_DECODING
#define MA_NO_ENCODING
#define MA_NO_GENERATION
#define MA_NO_ENGINE
#define MA_NO_NODE_GRAPH
#define MA_NO_RESOURCE_MANAGER
#define MA_NO_RUNTIME_LINKING_WARNINGS
#define MINIAUDIO_IMPLEMENTATION

#if defined(__clang__)
#  pragma clang diagnostic push
#  pragma clang diagnostic ignored "-Weverything"
#elif defined(__GNUC__)
#  pragma GCC diagnostic push
#  pragma GCC diagnostic ignored "-Wconversion"
#  pragma GCC diagnostic ignored "-Wshadow"
#  pragma GCC diagnostic ignored "-Wcast-qual"
#  pragma GCC diagnostic ignored "-Wpedantic"
#  pragma GCC diagnostic ignored "-Wunused-function"
#  pragma GCC diagnostic ignored "-Wunused-parameter"
#  pragma GCC diagnostic ignored "-Wundef"
#  pragma GCC diagnostic ignored "-Wsign-compare"
#  pragma GCC diagnostic ignored "-Wmissing-field-initializers"
#  pragma GCC diagnostic ignored "-Wtype-limits"
#elif defined(_MSC_VER)
#  pragma warning(push, 0)
#endif
#include <miniaudio.h>
#if defined(__clang__)
#  pragma clang diagnostic pop
#elif defined(__GNUC__)
#  pragma GCC diagnostic pop
#elif defined(_MSC_VER)
#  pragma warning(pop)
#endif

/* ==== Compile-Time Assertions on ma_device Internals (ADR-0013 condition 3) ================== */

LNV_STATIC_ASSERT(sizeof(((ma_device *)0)->playback.converter.isPassthrough) > 0u,
                  "miniaudio ABI check: playback.converter.isPassthrough missing");
LNV_STATIC_ASSERT(sizeof(((ma_device *)0)->playback.internalFormat) > 0u,
                  "miniaudio ABI check: playback.internalFormat missing");
LNV_STATIC_ASSERT(sizeof(((ma_device *)0)->playback.internalChannels) > 0u,
                  "miniaudio ABI check: playback.internalChannels missing");
LNV_STATIC_ASSERT(sizeof(((ma_device *)0)->playback.internalSampleRate) > 0u,
                  "miniaudio ABI check: playback.internalSampleRate missing");

#if defined(_WIN32) && defined(MA_SUPPORT_WASAPI)
LNV_STATIC_ASSERT(sizeof(((ma_device *)0)->wasapi.pAudioClientPlayback) == sizeof(void *),
                  "miniaudio ABI check: wasapi.pAudioClientPlayback changed");
#endif
#if defined(__APPLE__) && defined(MA_SUPPORT_COREAUDIO)
LNV_STATIC_ASSERT(sizeof(((ma_device *)0)->coreaudio.deviceObjectIDPlayback) == sizeof(ma_uint32),
                  "miniaudio ABI check: coreaudio.deviceObjectIDPlayback changed");
#endif
#if defined(__linux__) && !defined(__ANDROID__) && defined(MA_SUPPORT_ALSA)
LNV_STATIC_ASSERT(sizeof(((ma_device *)0)->alsa.pPCMPlayback) == sizeof(void *),
                  "miniaudio ABI check: alsa.pPCMPlayback changed");
#endif
#if defined(__ANDROID__) && defined(MA_SUPPORT_AAUDIO)
LNV_STATIC_ASSERT(sizeof(((ma_device *)0)->aaudio.pStreamPlayback) == sizeof(void *),
                  "miniaudio ABI check: aaudio.pStreamPlayback changed");
#endif

/* ==== Custom Allocator Bridge for miniaudio ================================================== */

typedef struct LnvMaAllocHdr_ {
    size_t payload_size;
    size_t pad;
} LnvMaAllocHdr_;

LNV_STATIC_ASSERT(sizeof(LnvMaAllocHdr_) == 16u, "miniaudio alloc header must be 16-byte aligned");

static void *lnv_ma_malloc_(size_t sz, void *pUserData)
{
    const LnvAllocator *alloc = (const LnvAllocator *)pUserData;
    size_t total;
    LnvMaAllocHdr_ *hdr;
    if (alloc == NULL) alloc = lnv_default_allocator();
    if (sz == 0u) sz = 1u;
    if (lnv_add_overflow_size(sizeof(LnvMaAllocHdr_), sz, &total)) return NULL;
    hdr = (LnvMaAllocHdr_ *)lnv_alloc(alloc, total, 16u);
    if (hdr == NULL) return NULL;
    hdr->payload_size = sz;
    hdr->pad = 0u;
    return hdr + 1;
}

static void *lnv_ma_realloc_(void *p, size_t sz, void *pUserData)
{
    const LnvAllocator *alloc = (const LnvAllocator *)pUserData;
    LnvMaAllocHdr_ *old_hdr;
    LnvMaAllocHdr_ *new_hdr;
    size_t total;
    size_t copy_n;
    if (alloc == NULL) alloc = lnv_default_allocator();
    if (p == NULL) return lnv_ma_malloc_(sz, pUserData);
    old_hdr = ((LnvMaAllocHdr_ *)p) - 1;
    if (sz == 0u) {
        lnv_free(alloc, old_hdr, sizeof(LnvMaAllocHdr_) + old_hdr->payload_size, 16u);
        return NULL;
    }
    if (lnv_add_overflow_size(sizeof(LnvMaAllocHdr_), sz, &total)) return NULL;
    new_hdr = (LnvMaAllocHdr_ *)lnv_alloc(alloc, total, 16u);
    if (new_hdr == NULL) return NULL;
    new_hdr->payload_size = sz;
    new_hdr->pad = 0u;
    copy_n = old_hdr->payload_size < sz ? old_hdr->payload_size : sz;
    if (copy_n > 0u) memcpy(new_hdr + 1, old_hdr + 1, copy_n);
    lnv_free(alloc, old_hdr, sizeof(LnvMaAllocHdr_) + old_hdr->payload_size, 16u);
    return new_hdr + 1;
}

static void lnv_ma_free_(void *p, void *pUserData)
{
    const LnvAllocator *alloc = (const LnvAllocator *)pUserData;
    LnvMaAllocHdr_ *hdr;
    if (p == NULL) return;
    if (alloc == NULL) alloc = lnv_default_allocator();
    hdr = ((LnvMaAllocHdr_ *)p) - 1;
    lnv_free(alloc, hdr, sizeof(LnvMaAllocHdr_) + hdr->payload_size, 16u);
}

/* ==== Format, Platform & Device ID Conversion ================================================ */

static uint32_t lnv_ma_platform_kind_(void)
{
#if defined(_WIN32)
    return LNV_AUDIO_PLATFORM_WIN32;
#elif defined(__APPLE__)
    return LNV_AUDIO_PLATFORM_MACOS;
#elif defined(__ANDROID__)
    return LNV_AUDIO_PLATFORM_ANDROID;
#elif defined(__linux__)
    return LNV_AUDIO_PLATFORM_LINUX;
#else
    return LNV_AUDIO_PLATFORM_OFFLINE;
#endif
}

static ma_format lnv_to_ma_format_(LnvAudioFormat fmt)
{
    switch (fmt) {
    case LNV_AUDIO_FMT_S16:        return ma_format_s16;
    case LNV_AUDIO_FMT_S24_PACKED: return ma_format_s24;
    case LNV_AUDIO_FMT_S32:        return ma_format_s32;
    case LNV_AUDIO_FMT_F32:        return ma_format_f32;
    default:                       return ma_format_unknown;
    }
}

static LnvAudioFormat lnv_from_ma_format_(ma_format fmt)
{
    switch (fmt) {
    case ma_format_s16: return LNV_AUDIO_FMT_S16;
    case ma_format_s24: return LNV_AUDIO_FMT_S24_PACKED;
    case ma_format_s32: return LNV_AUDIO_FMT_S32;
    case ma_format_f32: return LNV_AUDIO_FMT_F32;
    default:            return LNV_AUDIO_FMT_UNKNOWN;
    }
}

static const char *lnv_ma_backend_name_(ma_backend b)
{
    switch (b) {
    case ma_backend_wasapi:     return "wasapi";
    case ma_backend_dsound:     return "dsound";
    case ma_backend_winmm:      return "winmm";
    case ma_backend_coreaudio:  return "coreaudio";
    case ma_backend_pulseaudio: return "pulseaudio";
    case ma_backend_alsa:       return "alsa";
    case ma_backend_jack:       return "jack";
    case ma_backend_aaudio:     return "aaudio";
    case ma_backend_opensl:     return "opensl";
    case ma_backend_null:       return "null";
    default:                    return "miniaudio";
    }
}

/* Encode ma_device_id into UTF-8 `out_id[256]`. Returns false if length > 255 (never truncates). */
static bool lnv_ma_encode_device_id_(ma_backend backend, const ma_device_id *id, char out_id[256])
{
    memset(out_id, 0, 256u);
    switch (backend) {
    case ma_backend_wasapi: {
        size_t out_len = 0u;
        size_t i;
        for (i = 0u; i < 64u && id->wasapi[i] != 0u; i++) {
            uint32_t cp = (uint32_t)id->wasapi[i];
            if (cp >= 0xD800u && cp <= 0xDBFFu && (i + 1u) < 64u) {
                uint32_t lo = (uint32_t)id->wasapi[i + 1u];
                if (lo >= 0xDC00u && lo <= 0xDFFFu) {
                    cp = 0x10000u + (((cp - 0xD800u) << 10) | (lo - 0xDC00u));
                    i++;
                }
            }
            if (cp < 0x80u) {
                if (out_len + 1u > 255u) return false;
                out_id[out_len++] = (char)cp;
            } else if (cp < 0x800u) {
                if (out_len + 2u > 255u) return false;
                out_id[out_len++] = (char)(0xC0u | (cp >> 6));
                out_id[out_len++] = (char)(0x80u | (cp & 0x3Fu));
            } else if (cp < 0x10000u) {
                if (out_len + 3u > 255u) return false;
                out_id[out_len++] = (char)(0xE0u | (cp >> 12));
                out_id[out_len++] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
                out_id[out_len++] = (char)(0x80u | (cp & 0x3Fu));
            } else {
                if (out_len + 4u > 255u) return false;
                out_id[out_len++] = (char)(0xF0u | (cp >> 18));
                out_id[out_len++] = (char)(0x80u | ((cp >> 12) & 0x3Fu));
                out_id[out_len++] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
                out_id[out_len++] = (char)(0x80u | (cp & 0x3Fu));
            }
        }
        out_id[out_len] = '\0';
        return true;
    }
    case ma_backend_coreaudio: {
        size_t len = 0u;
        while (len < sizeof(id->coreaudio) && id->coreaudio[len] != '\0') len++;
        if (len > 255u) return false;
        memcpy(out_id, id->coreaudio, len);
        out_id[len] = '\0';
        return true;
    }
    case ma_backend_pulseaudio: {
        size_t len = 0u;
        while (len < sizeof(id->pulse) && id->pulse[len] != '\0') len++;
        if (len > 255u) return false;
        memcpy(out_id, id->pulse, len);
        out_id[len] = '\0';
        return true;
    }
    case ma_backend_alsa: {
        size_t len = 0u;
        while (len < sizeof(id->alsa) && id->alsa[len] != '\0') len++;
        if (len > 255u) return false;
        memcpy(out_id, id->alsa, len);
        out_id[len] = '\0';
        return true;
    }
    case ma_backend_aaudio:
        snprintf(out_id, 256u, "aaudio:%d", (int)id->aaudio);
        return true;
    case ma_backend_opensl:
        snprintf(out_id, 256u, "opensl:%u", (unsigned)id->opensl);
        return true;
    case ma_backend_null:
        snprintf(out_id, 256u, "null:%d", id->nullbackend);
        return true;
    default:
        snprintf(out_id, 256u, "ma:%d:%u", (int)backend, (unsigned)id->winmm);
        return true;
    }
}

static LnvResult lnv_ma_result_to_lnv_(ma_result mr)
{
    switch (mr) {
    case MA_SUCCESS:                return LNV_OK;
    case MA_INVALID_ARGS:           return LNV_ERR_INVALID_ARGUMENT;
    case MA_OUT_OF_MEMORY:          return LNV_ERR_OUT_OF_MEMORY;
    case MA_DEVICE_ALREADY_INITIALIZED:
    case MA_BUSY:                   return LNV_ERR_BUSY;
    case MA_NO_DEVICE:
    case MA_DOES_NOT_EXIST:         return LNV_ERR_NOT_FOUND;
    case MA_FORMAT_NOT_SUPPORTED:
    case MA_DEVICE_TYPE_NOT_SUPPORTED:
    case MA_SHARE_MODE_NOT_SUPPORTED:
    case MA_NO_BACKEND:
    case MA_NOT_IMPLEMENTED:        return LNV_ERR_UNSUPPORTED;
    default:                        return LNV_ERR_IO;
    }
}

/* ==== miniaudio Engine & Output Structs ====================================================== */

typedef struct LnvMaEngine_ {
    ma_context              ctx;
    ma_allocation_callbacks alloc_cb;
    bool                    ctx_inited;
#if defined(LNV_MA_PHONE_)
    LnvMutex                lock;       /* of `outputs`: in the background they are stopped by whoever hears of it, at once */
    struct LnvMaOutput_    *outputs;
    void                   *watch;      /* NULL without `lock` too */
    bool                    active;     /* the session is on, and it was us */
#endif
} LnvMaEngine_;

typedef struct LnvMaOutput_ {
    ma_device    device;        /* must stay the first member: the notification callback recovers the container */
    bool         device_inited;
    bool         is_alsa_hw;
    LnvAtomicU32 self_stopping; /* set before WE stop/uninit the device; its "stopped" notice is then ours */
#if defined(LNV_MA_PHONE_)
    struct LnvMaOutput_ *next;
    LnvAtomicU64 latency_ns;    /* what the system says it is; 0: not known */
#endif
} LnvMaOutput_;

/* Stop or uninitialise a device we own without reporting it as a disconnect. */
static void lnv_ma_mark_self_stop_(LnvMaOutput_ *mo)
{
    lnv_atomic_store_u32(&mo->self_stopping, 1u, LNV_ORDER_SEQ_CST);
}

/* Real-time data callback (invoked on OS audio thread; STRICTLY RT-SAFE). */
static void lnv_ma_data_cb_(ma_device *pDevice, void *pOutput, const void *pInput, ma_uint32 frameCount)
{
    LnvAudioOutput *output = (LnvAudioOutput *)pDevice->pUserData;
    int64_t now_ns;
    int64_t latency_ns = 0;

    (void)pInput;
    if (output == NULL || pOutput == NULL || frameCount == 0u) return;

    now_ns = lnv_time_now_ns();
    if (pDevice->sampleRate > 0u) {
        uint64_t total_lat_frames = (uint64_t)pDevice->playback.internalPeriodSizeInFrames
                                  * (uint64_t)(pDevice->playback.internalPeriods > 0u ? pDevice->playback.internalPeriods : 2u);
        latency_ns = (int64_t)((double)total_lat_frames * 1e9 / (double)pDevice->sampleRate);
    }
#if defined(LNV_MA_PHONE_)
    {
        const int64_t told = (int64_t)lnv_atomic_load_u64(&((const LnvMaOutput_ *)(const void *)pDevice)->latency_ns, LNV_ORDER_RELAXED);
        if (told > 0) latency_ns = told;
    }
#endif

    lnv_audio_rt_render_(output, pOutput, (uint32_t)frameCount, now_ns, latency_ns);
}

/* Device notification callback (invoked on OS audio/notification thread; lock-free atomic flag ONLY). */
static void lnv_ma_notification_cb_(const ma_device_notification *pNotification)
{
    LnvAudioOutput *output;
    if (pNotification == NULL || pNotification->pDevice == NULL) return;
    output = (LnvAudioOutput *)pNotification->pDevice->pUserData;
    if (output == NULL) return;
    if (output->engine->sleeps) {
        /* The rest of it comes from session_ios.m or session_android.c, which know why. */
        if (pNotification->type == ma_device_notification_type_stopped
            && lnv_atomic_load_u32(&((const LnvMaOutput_ *)(const void *)pNotification->pDevice)->self_stopping, LNV_ORDER_SEQ_CST) == 0u) {
            lnv_audio_session_stopped_(&output->engine->session);
        }
        return;
    }
    if (pNotification->type == ma_device_notification_type_rerouted) {
        lnv_atomic_store_u32(&output->backend_default_changed, 1u, LNV_ORDER_RELEASE);
    } else if (pNotification->type == ma_device_notification_type_stopped) {
        /* miniaudio also posts "stopped" when we call ma_device_stop/ma_device_uninit ourselves (pause on
           disconnect, reopen, close); only a stop we did not ask for is a disconnect. Only devices embedded
           in LnvMaOutput_ register this callback (probe devices pass NULL). */
        const LnvMaOutput_ *mo = (const LnvMaOutput_ *)(const void *)pNotification->pDevice;
        if (lnv_atomic_load_u32(&mo->self_stopping, LNV_ORDER_SEQ_CST) == 0u) {
            lnv_atomic_store_u32(&output->backend_disconnect_flag, 1u, LNV_ORDER_RELEASE);
        }
    } else if (pNotification->type == ma_device_notification_type_interruption_began) {
        lnv_atomic_store_u32(&output->backend_disconnect_flag, 1u, LNV_ORDER_RELEASE);
    }
}

#if defined(LNV_MA_PHONE_)

static void lnv_ma_phone_tell_latency_(LnvMaOutput_ *mo)
{
    lnv_atomic_store_u64(&mo->latency_ns, (uint64_t)lnv_audio_phone_latency_ns_(), LNV_ORDER_RELAXED);
}

/* Any thread. */
static void lnv_ma_phone_news_(void *user, LnvAudioPhoneNews_ news)
{
    LnvAudioEngine *engine = (LnvAudioEngine *)user;
    LnvMaEngine_ *me = (LnvMaEngine_ *)engine->backend_data;
    LnvMaOutput_ *mo;
    switch (news) {
    case LNV_AUDIO_PHONE_TAKEN_: lnv_audio_session_taken_(&engine->session, false); break;
    case LNV_AUDIO_PHONE_LOST_: lnv_audio_session_taken_(&engine->session, true); break;
    case LNV_AUDIO_PHONE_GIVEN_: lnv_audio_session_given_(&engine->session, false); break;
    case LNV_AUDIO_PHONE_GO_ON_: lnv_audio_session_given_(&engine->session, true); break;
    case LNV_AUDIO_PHONE_STOPPED_: lnv_audio_session_stopped_(&engine->session); break;
    case LNV_AUDIO_PHONE_UNPLUGGED_: lnv_audio_session_unplugged_(&engine->session); break;
    case LNV_AUDIO_PHONE_BROKEN_: lnv_audio_session_broken_(&engine->session); break;
    case LNV_AUDIO_PHONE_FRONT_: lnv_audio_session_away_(&engine->session, false); break;
    case LNV_AUDIO_PHONE_AWAY_:
        /* The program may be put to sleep before the owner looks again: the sound would break off anywhere, and begin with a crackle. */
        lnv_audio_session_away_(&engine->session, true);
        lnv_mutex_lock(&me->lock);
        for (mo = me->outputs; mo != NULL; mo = mo->next) {
            lnv_ma_mark_self_stop_(mo);
            (void)ma_device_stop(&mo->device);
        }
        lnv_mutex_unlock(&me->lock);
        break;
    default: break;
    }
    if (news == LNV_AUDIO_PHONE_REROUTED_ || news == LNV_AUDIO_PHONE_UNPLUGGED_) {
        lnv_mutex_lock(&me->lock);
        for (mo = me->outputs; mo != NULL; mo = mo->next) lnv_ma_phone_tell_latency_(mo);
        lnv_mutex_unlock(&me->lock);
    }
}

static void lnv_ma_phone_list_(LnvAudioEngine *engine, LnvMaOutput_ *mo, bool in)
{
    LnvMaEngine_ *me = (LnvMaEngine_ *)engine->backend_data;
    LnvMaOutput_ **at;
    if (!engine->sleeps) return;
    lnv_mutex_lock(&me->lock);
    for (at = &me->outputs; *at != NULL && *at != mo; at = &(*at)->next) { }
    if (in && *at == NULL) {
        mo->next = NULL;
        *at = mo;
    } else if (!in && *at != NULL) {
        *at = mo->next;
    }
    lnv_mutex_unlock(&me->lock);
}

/* The system asks for up to 4096 frames at a time while the screen is locked. miniaudio allows as many as it asked for in the beginning,
 * and gives nothing at all for more: music would end with the screen. */
#if defined(LNV_PLATFORM_IOS)
static void lnv_ma_ios_large_blocks_(ma_device *dev)
{
    AudioUnit unit = (AudioUnit)dev->coreaudio.audioUnitPlayback;
    UInt32 most = 4096u;
    if (unit == NULL || AudioUnitUninitialize(unit) != noErr) return;
    (void)AudioUnitSetProperty(unit, kAudioUnitProperty_MaximumFramesPerSlice, kAudioUnitScope_Global, 0u, &most, (UInt32)sizeof(most));
    (void)AudioUnitInitialize(unit);           /* if it fails, to start it does too, and says so */
}
#endif

static LnvResult lnv_ma_output_start_(LnvAudioOutput *output)
{
    LnvMaEngine_ *me = (LnvMaEngine_ *)output->engine->backend_data;
    LnvMaOutput_ *mo = (LnvMaOutput_ *)output->backend_output;
    ma_result mr;
    if (mo == NULL || !mo->device_inited) return LNV_ERR_PRECONDITION;
    if (!lnv_audio_phone_activate_(me->watch, true)) return LNV_ERR_BUSY;          /* a call has it */
    me->active = true;
    lnv_ma_phone_tell_latency_(mo);
    lnv_atomic_store_u32(&mo->self_stopping, 0u, LNV_ORDER_SEQ_CST);
    mr = ma_device_start(&mo->device);
#if defined(LNV_PLATFORM_ANDROID)
    /* What it played on may be gone since it was stopped: it is opened again. Once, or it would be for ever. */
    if (mr != MA_SUCCESS && !output->broken) lnv_audio_session_broken_(&output->engine->session);
#endif
    return mr == MA_SUCCESS ? LNV_OK : lnv_ma_result_to_lnv_(mr);
}

/* The last output is gone: the sound belongs to the others again. */
static void lnv_ma_phone_let_go_(LnvAudioEngine *engine)
{
    LnvMaEngine_ *me = (LnvMaEngine_ *)engine->backend_data;
    if (!engine->sleeps || !me->active || me->outputs != NULL) return;
    me->active = false;
    (void)lnv_audio_phone_activate_(me->watch, false);
}

#else

static LnvResult lnv_ma_output_start_(LnvAudioOutput *output)
{
    LnvMaOutput_ *mo = (LnvMaOutput_ *)output->backend_output;
    ma_result mr;
    if (mo == NULL || !mo->device_inited) return LNV_ERR_PRECONDITION;
    lnv_atomic_store_u32(&mo->self_stopping, 0u, LNV_ORDER_SEQ_CST);
    mr = ma_device_start(&mo->device);
    return mr == MA_SUCCESS ? LNV_OK : lnv_ma_result_to_lnv_(mr);
}

#endif

static void lnv_ma_engine_shutdown_(LnvAudioEngine *engine);

static LnvResult lnv_ma_engine_init_(LnvAudioEngine *engine)
{
    LnvMaEngine_ *me = (LnvMaEngine_ *)lnv_alloc(engine->alloc, sizeof(LnvMaEngine_), LNV_ALIGNOF(LnvMaEngine_));
    ma_context_config cfg;
    ma_result mr;

    if (me == NULL) return LNV_ERR_OUT_OF_MEMORY;
    memset(me, 0, sizeof(*me));

    me->alloc_cb.pUserData = (void *)(uintptr_t)engine->alloc;
    me->alloc_cb.onMalloc = lnv_ma_malloc_;
    me->alloc_cb.onRealloc = lnv_ma_realloc_;
    me->alloc_cb.onFree = lnv_ma_free_;

    cfg = ma_context_config_init();
    cfg.allocationCallbacks = me->alloc_cb;
    cfg.threadPriority = ma_thread_priority_realtime;
#if defined(LNV_PLATFORM_IOS)
    /* By itself it would ask for the microphone too (AVAudioSessionCategoryPlayAndRecord). The category stays the application's. */
    cfg.coreaudio.sessionCategory = ma_ios_session_category_none;
    /* It is switched on when something plays, not when an output is opened: that would silence the music of another program. */
    cfg.coreaudio.noAudioSessionActivate = MA_TRUE;
    cfg.coreaudio.noAudioSessionDeactivate = MA_TRUE;
#endif

    if (engine->force_null_backend) {
        ma_backend backends[1] = { ma_backend_null };
        mr = ma_context_init(backends, 1u, &cfg, &me->ctx);
    } else {
        mr = ma_context_init(NULL, 0u, &cfg, &me->ctx);
    }
    if (mr != MA_SUCCESS) {
        lnv_free(engine->alloc, me, sizeof(LnvMaEngine_), LNV_ALIGNOF(LnvMaEngine_));
        return lnv_ma_result_to_lnv_(mr);
    }
    me->ctx_inited = true;
    engine->backend_data = me;
#if defined(LNV_MA_PHONE_)
    if (!engine->force_null_backend) {
        LnvResult r = lnv_mutex_init(&me->lock);
        if (r == LNV_OK) {
            r = lnv_audio_phone_watch_(lnv_ma_phone_news_, engine, &me->watch);
            if (r != LNV_OK) lnv_mutex_destroy(&me->lock);
        }
        if (r != LNV_OK && r != LNV_ERR_UNSUPPORTED) {
            lnv_ma_engine_shutdown_(engine);
            return r;
        }
        engine->sleeps = r == LNV_OK;
    }
#endif
    return LNV_OK;
}

static void lnv_ma_engine_shutdown_(LnvAudioEngine *engine)
{
    LnvMaEngine_ *me = (LnvMaEngine_ *)engine->backend_data;
    if (me == NULL) return;
#if defined(LNV_MA_PHONE_)
    if (me->watch != NULL) {
        lnv_audio_phone_unwatch_(me->watch);
        lnv_mutex_destroy(&me->lock);
    }
#endif
    if (me->ctx_inited) {
        ma_context_uninit(&me->ctx);
        me->ctx_inited = false;
    }
    lnv_free(engine->alloc, me, sizeof(LnvMaEngine_), LNV_ALIGNOF(LnvMaEngine_));
    engine->backend_data = NULL;
}

static LnvResult lnv_ma_find_device_id_(LnvMaEngine_ *me,
                                        const char *device_id,
                                        ma_device_id *out_ma_id,
                                        bool *out_found,
                                        bool *out_is_alsa_hw)
{
    ma_device_info *pPlayback = NULL;
    ma_uint32 count = 0u;
    ma_result mr;
    ma_uint32 i;

    *out_found = false;
    *out_is_alsa_hw = false;
    if (device_id == NULL || device_id[0] == '\0') {
        *out_found = true;
        return LNV_OK;
    }

    mr = ma_context_get_devices(&me->ctx, &pPlayback, &count, NULL, NULL);
    if (mr != MA_SUCCESS) return lnv_ma_result_to_lnv_(mr);

    for (i = 0u; i < count; i++) {
        char encoded[256];
        if (!lnv_ma_encode_device_id_(me->ctx.backend, &pPlayback[i].id, encoded)) {
            continue;
        }
        if (strcmp(encoded, device_id) == 0) {
            *out_ma_id = pPlayback[i].id;
            *out_found = true;
            if (me->ctx.backend == ma_backend_alsa && strncmp(pPlayback[i].id.alsa, "hw:", 3u) == 0) {
                *out_is_alsa_hw = true;
            }
            return LNV_OK;
        }
    }
    return LNV_ERR_NOT_FOUND;
}

static LnvResult lnv_ma_list_devices_(LnvAudioEngine *engine,
                                      LnvAudioDeviceInfo *out_devices,
                                      uint32_t max,
                                      uint32_t *out_count)
{
    LnvMaEngine_ *me = (LnvMaEngine_ *)engine->backend_data;
    ma_device_info *pPlayback = NULL;
    ma_uint32 count = 0u;
    ma_result mr;
    ma_uint32 i;
    uint32_t valid_count = 0u;

    mr = ma_context_get_devices(&me->ctx, &pPlayback, &count, NULL, NULL);
    if (mr != MA_SUCCESS) return lnv_ma_result_to_lnv_(mr);

    for (i = 0u; i < count; i++) {
        char encoded[256];
        if (!lnv_ma_encode_device_id_(me->ctx.backend, &pPlayback[i].id, encoded)) {
            /* RFC-0012 §5.1: NEVER truncate IDs > 255 bytes; skip with structured warning. */
            LNV_LOG_WARNF(engine->ctx, "audio", "skipping playback device whose UTF-8 id exceeds 255 bytes: %s",
                          pPlayback[i].name);
            continue;
        }
        if (out_devices != NULL && valid_count < max) {
            LnvAudioDeviceInfo *dst = &out_devices[valid_count];
            memset(dst, 0, sizeof(*dst));
            snprintf(dst->id, sizeof(dst->id), "%s", encoded);
            snprintf(dst->name, sizeof(dst->name), "%s", pPlayback[i].name);
            dst->is_default = (pPlayback[i].isDefault != 0u);
            dst->native_sample_rate = 0u;
            dst->native_channels = 0u;
            if (ma_context_get_device_info(&me->ctx, ma_device_type_playback, &pPlayback[i].id, &pPlayback[i]) == MA_SUCCESS
                && pPlayback[i].nativeDataFormatCount > 0u) {
                dst->native_sample_rate = pPlayback[i].nativeDataFormats[0].sampleRate;
                dst->native_channels = pPlayback[i].nativeDataFormats[0].channels;
            }
        }
        valid_count++;
    }

    *out_count = valid_count;
    return LNV_OK;
}

static LnvResult lnv_ma_init_device_(LnvAudioEngine *engine,
                                     LnvAudioOutput *output_for_cb,
                                     LnvAudioMode mode,
                                     const char *device_id,
                                     LnvAudioSpec req_spec,
                                     uint32_t desired_period,
                                     bool allow_exclusive_fallback,
                                     ma_device *out_dev,
                                     bool *out_is_alsa_hw)
{
    LnvMaEngine_ *me = (LnvMaEngine_ *)engine->backend_data;
    ma_device_id ma_id;
    bool has_id = false;
    bool is_alsa_hw = false;
    ma_device_config cfg;
    ma_result mr;
    LnvResult r;

    memset(&ma_id, 0, sizeof(ma_id));
    if (device_id != NULL && device_id[0] != '\0') {
        r = lnv_ma_find_device_id_(me, device_id, &ma_id, &has_id, &is_alsa_hw);
        if (r != LNV_OK) return r;
    }

    if (mode == LNV_AUDIO_MODE_BITPERFECT) {
        if (!lnv_audio_spec_valid_(req_spec) || !lnv_audio_format_is_integer_(req_spec.format)) {
            return LNV_ERR_UNSUPPORTED;
        }
#if defined(__ANDROID__)
        return LNV_ERR_UNSUPPORTED;
#elif defined(__APPLE__)
        if (lnv_audio_effective_valid_bits_(req_spec) > 24u) {
            return LNV_ERR_UNSUPPORTED;
        }
#endif
    }

    cfg = ma_device_config_init(ma_device_type_playback);
    cfg.playback.pDeviceID = has_id ? &ma_id : NULL;
    cfg.playback.format = (req_spec.format != LNV_AUDIO_FMT_UNKNOWN) ? lnv_to_ma_format_(req_spec.format) : ma_format_f32;
    cfg.playback.channels = req_spec.channels;
    cfg.sampleRate = req_spec.sample_rate;
    cfg.periodSizeInFrames = desired_period;
    cfg.dataCallback = output_for_cb != NULL ? lnv_ma_data_cb_ : NULL;
    cfg.notificationCallback = output_for_cb != NULL ? lnv_ma_notification_cb_ : NULL;
    cfg.pUserData = output_for_cb;
    cfg.noClip = (mode == LNV_AUDIO_MODE_BITPERFECT) ? MA_TRUE : MA_FALSE;

    if (mode == LNV_AUDIO_MODE_BITPERFECT) {
        cfg.playback.shareMode = ma_share_mode_exclusive;
        cfg.performanceProfile = ma_performance_profile_low_latency;
        cfg.wasapi.noAutoConvertSRC = MA_TRUE;
        cfg.wasapi.noDefaultQualitySRC = MA_TRUE;
        cfg.wasapi.noHardwareOffloading = MA_TRUE;
    } else if (mode == LNV_AUDIO_MODE_LOW_LATENCY || mode == LNV_AUDIO_MODE_CREATIVE) {
        cfg.playback.shareMode = ma_share_mode_shared;
        cfg.performanceProfile = ma_performance_profile_low_latency;
        cfg.aaudio.usage = ma_aaudio_usage_game;
    } else {
        cfg.playback.shareMode = ma_share_mode_shared;
        cfg.performanceProfile = ma_performance_profile_conservative;
    }

    mr = ma_device_init(&me->ctx, &cfg, out_dev);
    if (mr != MA_SUCCESS && allow_exclusive_fallback
        && (mode == LNV_AUDIO_MODE_LOW_LATENCY || mode == LNV_AUDIO_MODE_CREATIVE)) {
        cfg.playback.shareMode = ma_share_mode_exclusive;
        mr = ma_device_init(&me->ctx, &cfg, out_dev);
    }
#if defined(LNV_MA_PHONE_)
    /* A session that has never been on may not know its channels yet. */
    if (mr != MA_SUCCESS && engine->sleeps && lnv_audio_phone_activate_(me->watch, true)) {
        me->active = true;
        mr = ma_device_init(&me->ctx, &cfg, out_dev);
    }
#endif
    if (mr != MA_SUCCESS) {
        return lnv_ma_result_to_lnv_(mr);
    }

    /* channels == 0 takes the device's native layout, which can exceed what the RT scratch buffers hold
       (e.g. 7.1.4 or a 16-channel interface); ask miniaudio to downmix to LNV_AUDIO_MAX_CHANNELS instead. */
    if (mode != LNV_AUDIO_MODE_BITPERFECT && out_dev->playback.channels > LNV_AUDIO_MAX_CHANNELS) {
        ma_device_uninit(out_dev);
        cfg.playback.channels = LNV_AUDIO_MAX_CHANNELS;
        mr = ma_device_init(&me->ctx, &cfg, out_dev);
        if (mr != MA_SUCCESS) {
            return lnv_ma_result_to_lnv_(mr);
        }
    }
    if (out_dev->playback.channels == 0u || out_dev->playback.channels > LNV_AUDIO_MAX_CHANNELS) {
        ma_device_uninit(out_dev);
        return LNV_ERR_UNSUPPORTED;
    }

    if (mode == LNV_AUDIO_MODE_BITPERFECT) {
        LnvAudioBitperfectProbe_ probe;
        memset(&probe, 0, sizeof(probe));
        probe.internal_format = lnv_from_ma_format_(out_dev->playback.internalFormat);
        probe.internal_channels = out_dev->playback.internalChannels;
        probe.internal_sample_rate = out_dev->playback.internalSampleRate;
        probe.internal_valid_bits = lnv_audio_format_bits_(probe.internal_format);
        probe.is_exclusive = (out_dev->playback.shareMode == ma_share_mode_exclusive);
        probe.converter_is_passthrough = (out_dev->playback.converter.isPassthrough != 0u);
        probe.is_alsa_hw_device = is_alsa_hw;
        probe.platform_kind = lnv_ma_platform_kind_();

        r = lnv_audio_verify_bitperfect_negotiation_(req_spec, &probe);
        if (r != LNV_OK) {
            ma_device_uninit(out_dev);
            return r;
        }
    }

    if (out_is_alsa_hw != NULL) *out_is_alsa_hw = is_alsa_hw;
    return LNV_OK;
}

static LnvResult lnv_ma_probe_format_(LnvAudioEngine *engine,
                                      const char *device_id,
                                      LnvAudioMode mode,
                                      LnvAudioSpec spec)
{
    ma_device tmp;
    LnvResult r;
    memset(&tmp, 0, sizeof(tmp));
    r = lnv_ma_init_device_(engine, NULL, mode, device_id, spec, 0u, false, &tmp, NULL);
    if (r == LNV_OK) {
        ma_device_uninit(&tmp);
    }
    return r;
}

static void lnv_ma_fill_chain_info_(LnvAudioOutput *output, const ma_device *dev, LnvAudioSpec req_spec)
{
    LnvAudioSpec actual;
    actual.format = lnv_from_ma_format_(dev->playback.format);
    actual.sample_rate = dev->sampleRate;
    actual.channels = dev->playback.channels;
    actual.valid_bits = lnv_audio_format_bits_(actual.format);

    output->chain_info.mode = output->desc.mode;
    output->chain_info.requested_spec = req_spec;
    output->chain_info.device_spec = actual;
    output->chain_info.period_frames = dev->playback.internalPeriodSizeInFrames;
    if (dev->sampleRate > 0u) {
        uint64_t lat_frames = (uint64_t)dev->playback.internalPeriodSizeInFrames
                            * (uint64_t)(dev->playback.internalPeriods > 0u ? dev->playback.internalPeriods : 2u);
        output->chain_info.device_latency_ns = (int64_t)((double)lat_frames * 1e9 / (double)dev->sampleRate);
    } else {
        output->chain_info.device_latency_ns = 0;
    }
    output->chain_info.is_exclusive = (dev->playback.shareMode == ma_share_mode_exclusive);
    output->chain_info.is_bitperfect = (output->desc.mode == LNV_AUDIO_MODE_BITPERFECT);
    output->chain_info.has_hardware_volume = false;
    snprintf(output->chain_info.backend_name, sizeof(output->chain_info.backend_name), "%s",
             lnv_ma_backend_name_(dev->pContext->backend));
}

/* Starts it, unless it waits for something to play. */
static LnvResult lnv_ma_ready_(LnvAudioOutput *output, LnvMaOutput_ *mo)
{
    ma_result mr;
#if defined(LNV_MA_PHONE_)
    if (output->engine->sleeps) {
#if defined(LNV_PLATFORM_IOS)
        lnv_ma_ios_large_blocks_(&mo->device);
#endif
        lnv_ma_phone_list_(output->engine, mo, true);
        return LNV_OK;
    }
#else
    (void)output;
#endif
    mr = ma_device_start(&mo->device);
    return mr == MA_SUCCESS ? LNV_OK : lnv_ma_result_to_lnv_(mr);
}

static LnvResult lnv_ma_output_open_(LnvAudioOutput *output, const char *device_id, LnvAudioSpec req_spec)
{
    LnvMaOutput_ *mo = (LnvMaOutput_ *)lnv_alloc(output->alloc, sizeof(LnvMaOutput_), LNV_ALIGNOF(LnvMaOutput_));
    LnvResult r;

    if (mo == NULL) return LNV_ERR_OUT_OF_MEMORY;
    memset(mo, 0, sizeof(*mo));

    r = lnv_ma_init_device_(output->engine, output, output->desc.mode, device_id, req_spec,
                            output->desc.desired_period_frames, output->desc.allow_exclusive_fallback,
                            &mo->device, &mo->is_alsa_hw);
    if (r != LNV_OK) {
        lnv_free(output->alloc, mo, sizeof(LnvMaOutput_), LNV_ALIGNOF(LnvMaOutput_));
        return r;
    }
    mo->device_inited = true;
    output->backend_output = mo;
    lnv_ma_fill_chain_info_(output, &mo->device, req_spec);

    r = lnv_ma_ready_(output, mo);
    if (r != LNV_OK) {
        lnv_ma_mark_self_stop_(mo);
        ma_device_uninit(&mo->device);
        mo->device_inited = false;
        output->backend_output = NULL;
        lnv_free(output->alloc, mo, sizeof(LnvMaOutput_), LNV_ALIGNOF(LnvMaOutput_));
        return r;
    }
    return LNV_OK;
}

static void lnv_ma_output_stop_(LnvAudioOutput *output)
{
    LnvMaOutput_ *mo = (LnvMaOutput_ *)output->backend_output;
    if (mo == NULL || !mo->device_inited) return;
    lnv_ma_mark_self_stop_(mo);
    (void)ma_device_stop(&mo->device);
}

static void lnv_ma_output_close_(LnvAudioOutput *output)
{
    LnvMaOutput_ *mo = (LnvMaOutput_ *)output->backend_output;
    if (mo == NULL) return;
#if defined(LNV_MA_PHONE_)
    lnv_ma_phone_list_(output->engine, mo, false);
#endif
    if (mo->device_inited) {
        lnv_ma_mark_self_stop_(mo);
        ma_device_uninit(&mo->device);
        mo->device_inited = false;
    }
    lnv_free(output->alloc, mo, sizeof(LnvMaOutput_), LNV_ALIGNOF(LnvMaOutput_));
    output->backend_output = NULL;
#if defined(LNV_MA_PHONE_)
    lnv_ma_phone_let_go_(output->engine);
#endif
}

static LnvResult lnv_ma_output_reopen_(LnvAudioOutput *output, const char *new_device_id, LnvAudioSpec req_spec)
{
    LnvMaOutput_ *old_mo = (LnvMaOutput_ *)output->backend_output;
    LnvMaOutput_ *new_mo;
    LnvResult r;

    if (old_mo == NULL) return LNV_ERR_PRECONDITION;

    /* Allocate new ma_device in-place on the heap (ma_device stores internal self-pointers). */
    new_mo = (LnvMaOutput_ *)lnv_alloc(output->alloc, sizeof(LnvMaOutput_), LNV_ALIGNOF(LnvMaOutput_));
    if (new_mo == NULL) return LNV_ERR_OUT_OF_MEMORY;
    memset(new_mo, 0, sizeof(*new_mo));

#if defined(LNV_MA_PHONE_)
    lnv_ma_phone_list_(output->engine, old_mo, false);
#endif
    /* Stop old device first so exclusive locks are released before probing/opening the replacement. */
    if (old_mo->device_inited) {
        lnv_ma_mark_self_stop_(old_mo);
        ma_device_uninit(&old_mo->device);
        old_mo->device_inited = false;
    }

    r = lnv_ma_init_device_(output->engine, output, output->desc.mode, new_device_id, req_spec,
                            output->desc.desired_period_frames, output->desc.allow_exclusive_fallback,
                            &new_mo->device, &new_mo->is_alsa_hw);
    if (r != LNV_OK) {
        lnv_free(output->alloc, new_mo, sizeof(LnvMaOutput_), LNV_ALIGNOF(LnvMaOutput_));
        return r;
    }
    new_mo->device_inited = true;

    lnv_ma_fill_chain_info_(output, &new_mo->device, req_spec);
    output->backend_output = new_mo;
    lnv_free(output->alloc, old_mo, sizeof(LnvMaOutput_), LNV_ALIGNOF(LnvMaOutput_));

    r = lnv_ma_ready_(output, new_mo);
#if defined(LNV_MA_PHONE_)
    if (r == LNV_OK && output->engine->sleeps) r = lnv_ma_output_start_(output);
#endif
    if (r != LNV_OK) {
#if defined(LNV_MA_PHONE_)
        lnv_ma_phone_list_(output->engine, new_mo, false);
#endif
        lnv_ma_mark_self_stop_(new_mo);
        ma_device_uninit(&new_mo->device);
        new_mo->device_inited = false;
        return r;
    }
    return LNV_OK;
}

static LnvResult lnv_ma_set_hw_volume_(LnvAudioOutput *output, float volume)
{
    (void)output;
    (void)volume;
    /* RFC-0012 §3.3: must NOT modify software PCM samples; endpoint hardware volume
       (IAudioEndpointVolume / VirtualMainVolume) is exposed only when queried directly. */
    return LNV_ERR_UNSUPPORTED;
}

static int64_t lnv_ma_query_latency_ns_(LnvAudioOutput *output)
{
    return output->chain_info.device_latency_ns;
}

static const LnvAudioBackendVtbl_ g_lnv_audio_miniaudio_vtbl_ = {
    "miniaudio",
    lnv_ma_engine_init_,
    lnv_ma_engine_shutdown_,
    lnv_ma_list_devices_,
    lnv_ma_probe_format_,
    lnv_ma_output_open_,
    lnv_ma_output_stop_,
    lnv_ma_output_close_,
    lnv_ma_output_reopen_,
    lnv_ma_set_hw_volume_,
    lnv_ma_query_latency_ns_,
    lnv_ma_output_start_
};

const LnvAudioBackendVtbl_ *lnv_audio_backend_miniaudio_(void)
{
    return &g_lnv_audio_miniaudio_vtbl_;
}
