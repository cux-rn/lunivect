/*
 * Lunivect Platform - system media controls (RFC-0031: Windows SMTC, Linux MPRIS2,
 * macOS/iOS Now Playing, Android MediaSession).
 * SPDX-License-Identifier: MIT
 *
 * Zero dependency on Lunivect::Audio, Lunivect::Media, or Lunivect::Image.
 * Inbound OS commands are delivered strictly through LNV_EVENT_MEDIA_CONTROL on the
 * LnvPlatform event queue (no standalone callbacks).
 * @stability experimental
 */
#ifndef LUNIVECT_MEDIA_CONTROLS_H
#define LUNIVECT_MEDIA_CONTROLS_H

#include "lunivect/platform.h"
#include <string.h>

LNV_EXTERN_C_BEGIN

/** Supported transport control capability bits (RFC-0031 §2.1). @stability experimental */
typedef uint32_t LnvMediaControlCaps;
#define LNV_MEDIA_CAP_PLAY        (1u << 0)
#define LNV_MEDIA_CAP_PAUSE       (1u << 1)
#define LNV_MEDIA_CAP_STOP        (1u << 2)
#define LNV_MEDIA_CAP_NEXT        (1u << 3)
#define LNV_MEDIA_CAP_PREVIOUS    (1u << 4)
#define LNV_MEDIA_CAP_SEEK        (1u << 5)
#define LNV_MEDIA_CAP_SET_RATE    (1u << 6)
#define LNV_MEDIA_CAP_SET_SHUFFLE (1u << 7)
#define LNV_MEDIA_CAP_SET_REPEAT  (1u << 8)

/** Behavior flags for LnvMediaControlsDesc (RFC-0031 §2.1). @stability experimental */
typedef uint32_t LnvMediaControlsFlags;
#define LNV_MEDIA_CONTROLS_AUTO_AUDIO_FOCUS (1u << 0) /* without effect: sound on Android and iOS does this by itself (RFC-0025 §8.5.2) */

/** Creation descriptor for LnvMediaControls (RFC-0031 §2.1). @stability experimental */
typedef struct LnvMediaControlsDesc {
    uint32_t size;                /* = sizeof(LnvMediaControlsDesc) */
    const char *app_id;           /* reverse-DNS or desktop bus suffix (required, <= 128 B; unused for display identity on Win32 SMTC) */
    const char *display_name;     /* UTF-8 identity shown by OS (nullable, <= 128 B; unused for display identity on Win32 SMTC) */
    uint32_t flags;               /* LnvMediaControlsFlags */
    bool enable_bg_audio;         /* Android: plays on in the background, with org.lunivect.platform.LnvMediaPlaybackService in the manifest. iOS: the PLAYBACK session, unless the application has chosen one */
} LnvMediaControlsDesc;

/** Return default-initialized LnvMediaControlsDesc. @stability experimental */
LNV_INLINE LnvMediaControlsDesc lnv_media_controls_desc_default(void)
{
    LnvMediaControlsDesc d;
    memset(&d, 0, sizeof(d));
    d.size = (uint32_t)sizeof(d);
    return d;
}

/** Now-playing track metadata and optional artwork (RFC-0031 §2.1). @stability experimental */
typedef struct LnvMediaMetadata {
    uint32_t size;                /* = sizeof(LnvMediaMetadata) */
    const char *title;            /* UTF-8, nullable, <= 512 B */
    const char *artist;           /* UTF-8, nullable, <= 512 B */
    const char *album;            /* UTF-8, nullable, <= 512 B */
    const char *track_id;         /* opaque stable id, nullable, <= 256 B */
    int64_t duration_ns;          /* <= 0 means unknown/live stream */
    const uint8_t *artwork_encoded; /* optional PNG/JPEG bytes (<= 4 MiB); XOR with rgba */
    size_t artwork_encoded_len;
    const uint8_t *artwork_rgba;  /* optional tightly packed straight RGBA8 (<= 1024x1024) */
    uint32_t artwork_width;
    uint32_t artwork_height;
} LnvMediaMetadata;

/** Return default-initialized LnvMediaMetadata. @stability experimental */
LNV_INLINE LnvMediaMetadata lnv_media_metadata_default(void)
{
    LnvMediaMetadata m;
    memset(&m, 0, sizeof(m));
    m.size = (uint32_t)sizeof(m);
    return m;
}

/** Playback position/rate snapshot for OS timeline extrapolation (RFC-0031 §2.1). @stability experimental */
typedef struct LnvMediaTimeline {
    uint32_t size;                /* = sizeof(LnvMediaTimeline) */
    int64_t position_ns;          /* >= 0 */
    int64_t duration_ns;          /* <= 0 unknown */
    double  playback_rate;        /* finite, > 0 when playing */
    int64_t sampled_mono_ns;      /* from lnv_time_now_ns() for OS extrapolation */
} LnvMediaTimeline;

/** Return default-initialized LnvMediaTimeline. @stability experimental */
LNV_INLINE LnvMediaTimeline lnv_media_timeline_default(void)
{
    LnvMediaTimeline t;
    memset(&t, 0, sizeof(t));
    t.size = (uint32_t)sizeof(t);
    t.playback_rate = 1.0;
    return t;
}

/**
 * Create a system media controls registration bound to `platform` (and optionally `window`).
 * On Windows desktop SMTC, `window == NULL` returns LNV_ERR_PRECONDITION, and the OS displays the
 * executable/AUMID identity rather than `app_id` / `display_name`.
 * Only one live registration per `platform` is allowed (a second returns LNV_ERR_BUSY).
 * On Linux, create never blocks the owner thread: missing bus address or an already-failed
 * connection returns LNV_ERR_UNSUPPORTED; while still connecting, create returns LNV_OK and
 * subsequent updates return LNV_ERR_IO (logged once) if the connection later fails.
 * On macOS and iOS there is one per process, made on the main thread; `window` may be NULL. iOS shows it on the lock screen once
 * the program has really been heard with the PLAYBACK session (see `enable_bg_audio`, lnv_platform_set_audio_session).
 * @thread owner thread
 * @ownership Caller owns `*out` and must destroy it with lnv_media_controls_destroy before `platform`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION, LNV_ERR_BUSY, LNV_ERR_UNSUPPORTED, LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_MUST_CHECK LNV_API LnvResult lnv_media_controls_create(LnvPlatform *platform, LnvPlatformWindow *window,
                                                           const LnvMediaControlsDesc *desc,
                                                           LnvMediaControls **out);

/**
 * Destroy a system media controls registration and discard any queued LNV_EVENT_MEDIA_CONTROL
 * events targeting `mc`. Accepts NULL.
 * @thread owner thread
 * @ownership Consumes `mc`.
 * @return None.
 * @stability experimental
 */
LNV_API void lnv_media_controls_destroy(LnvMediaControls *mc);

/**
 * Publish playback state and enabled transport capability bits.
 * Returns LNV_ERR_PRECONDITION if the bound window was already destroyed.
 * @thread owner thread
 * @ownership Borrows `mc`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION, LNV_ERR_IO, LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_media_controls_set_state(LnvMediaControls *mc,
                                               LnvMediaPlaybackState state,
                                               LnvMediaControlCaps caps);

/**
 * Publish shuffle toggle and repeat mode (OFF / TRACK / ALL).
 * Returns LNV_ERR_PRECONDITION if the bound window was already destroyed.
 * @thread owner thread
 * @ownership Borrows `mc`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION, LNV_ERR_IO, LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_media_controls_set_shuffle_repeat(LnvMediaControls *mc,
                                                        bool shuffle,
                                                        LnvMediaRepeatMode repeat);

/**
 * Publish now-playing metadata and optional cover artwork (encoded PNG/JPEG XOR straight RGBA8).
 * Passing NULL clears current metadata and artwork.
 * Returns LNV_ERR_PRECONDITION if the bound window was already destroyed.
 * @thread owner thread
 * @ownership Borrows `mc` and `meta` (strings and pixels are copied during the call).
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_OVERFLOW, LNV_ERR_PRECONDITION, LNV_ERR_IO, LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_media_controls_set_metadata(LnvMediaControls *mc,
                                                  const LnvMediaMetadata *meta);

/**
 * Publish playback position and rate for OS extrapolation.
 * Internally throttled to <= 1 Hz, flushing immediately when playback state/rate changes or
 * extrapolated drift exceeds 250 ms. `sampled_mono_ns` uses lnv_time_now_ns() domain.
 * Returns LNV_ERR_PRECONDITION if the bound window was already destroyed.
 * @thread owner thread
 * @ownership Borrows `mc` and `timeline`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION, LNV_ERR_IO, LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_media_controls_set_timeline(LnvMediaControls *mc,
                                                  const LnvMediaTimeline *timeline);

LNV_EXTERN_C_END

#endif /* LUNIVECT_MEDIA_CONTROLS_H */
