/*
 * Lunivect Platform - system media controls common layer (RFC-0031).
 * SPDX-License-Identifier: MIT
 *
 * Handles parameter validation, UTF-8 / byte-length caps, artwork XOR & overflow checks,
 * timeline throttling (<= 1 Hz unless state/rate changed or extrapolated drift > 250 ms),
 * window-destroy auto-detach (returning LNV_ERR_PRECONDITION on subsequent updates),
 * and dropping queued LNV_EVENT_MEDIA_CONTROL events when a registration is destroyed.
 */
#include "lunivect/media_controls.h"
#include "platform_internal.h"

#include <math.h>
#include <string.h>

#define LNV_MEDIA_TIMELINE_INTERVAL_NS_ (1000000000ll) /* 1 Hz */
#define LNV_MEDIA_TIMELINE_DRIFT_NS_    (250000000ll)  /* 250 ms */

#if defined(__APPLE__) && (defined(LNV_PLATFORM_HAS_SDL3) || defined(LNV_PLATFORM_HAS_IOS))
#  define LNV_MC_APPLE_ 1
#  define LNV_MC_SYSTEM_(what) lnv_apple_media_controls_##what          /* the systems with one session for the whole program */
#elif defined(LNV_PLATFORM_HAS_ANDROID)
#  define LNV_MC_SYSTEM_(what) lnv_android_media_controls_##what
#endif

/* Not the host backend, whose program has its own. */
static bool lnv_mc_has_system_(const LnvPlatform *p)
{
#if defined(LNV_PLATFORM_HAS_IOS)
    return p->kind == LNV_PLATFORM_BACKEND_IOS;
#elif defined(LNV_PLATFORM_HAS_ANDROID)
    return p->kind == LNV_PLATFORM_BACKEND_ANDROID;
#else
    return p->kind == LNV_PLATFORM_BACKEND_SDL3;
#endif
}

int64_t lnv_mc_clock_at_(const LnvMcClock_ *c, int64_t now_ns)
{
    int64_t pos = c->pos_ns;
    if (c->playing && now_ns > c->at_ns && c->rate > 0.0) {
        const double adv = (double)(now_ns - c->at_ns) * c->rate;
        if (adv < (double)(INT64_MAX - pos)) pos += (int64_t)adv;
    }
    return c->dur_ns > 0 && pos > c->dur_ns ? c->dur_ns : pos;
}

void lnv_mc_clock_play_(LnvMcClock_ *c, bool playing, int64_t now_ns)
{
    if (playing == c->playing) return;
    c->pos_ns = lnv_mc_clock_at_(c, now_ns);
    c->at_ns = now_ns;
    c->playing = playing;
}

void lnv_mc_clock_set_(LnvMcClock_ *c, int64_t pos_ns, double rate, int64_t at_ns)
{
    c->pos_ns = pos_ns;
    c->rate = rate;
    c->at_ns = at_ns;
}

struct LnvMediaControls {
    LnvPlatform *platform;
    LnvMediaControls *next;
    LnvPlatformWindow *window;         /* non-owning; cleared when window is destroyed */
    uint32_t bound_window_id;          /* > 0 if created with a window */
    bool window_lost;                  /* true once bound window was destroyed (OQ-2) */
    bool has_state;
    LnvMediaPlaybackState state;
    uint32_t caps;
    bool shuffle;
    LnvMediaRepeatMode repeat;
    bool has_timeline;
    bool has_track_id;
    char last_track_id[LNV_MEDIA_MAX_TRACK_ID_BYTES + 1u];
    int64_t meta_duration_ns;
    int64_t tl_duration_ns;
    int64_t last_tl_pos_ns;
    int64_t last_tl_dur_ns;
    double last_tl_rate;
    int64_t last_tl_mono_ns;
    LnvMediaPlaybackState last_tl_state;
    int64_t last_tl_commit_ns;
    bool is_fake;
    LnvMcFakeOps_ fake_ops;
    void *backend;
};

static bool lnv_mc_valid_utf8_no_ctrl_(const char *s, size_t max_bytes, bool allow_empty, size_t *out_len)
{
    size_t len = 0u;
    size_t i;
    if (s == NULL) return false;
    while (len <= max_bytes && s[len] != '\0') ++len;
    if (len > max_bytes) return false;
    if (!allow_empty && len == 0u) return false;
    if (len > 0u && !lnv_utf8_validate(s, len, NULL)) return false;
    for (i = 0u; i < len; ++i) {
        unsigned char c = (unsigned char)s[i];
        if (c < 0x20u || c == 0x7Fu) return false;
    }
    if (out_len != NULL) *out_len = len;
    return true;
}

static bool lnv_mc_valid_app_id_(const char *s)
{
    size_t len = 0u;
    size_t i;
    if (!lnv_mc_valid_utf8_no_ctrl_(s, LNV_MEDIA_MAX_APP_ID_BYTES, false, &len)) return false;
    for (i = 0u; i < len; ++i) {
        unsigned char c = (unsigned char)s[i];
        bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                  (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-';
        if (!ok) return false;
    }
    /* Reject leading/trailing/consecutive dots that yield invalid D-Bus bus names. */
    if (s[0] == '.' || s[len - 1u] == '.') return false;
    for (i = 1u; i < len; ++i) {
        if (s[i] == '.' && s[i - 1u] == '.') return false;
    }
    return true;
}

static bool lnv_mc_valid_text_opt_(const char *s, size_t max_bytes, bool *out_too_long)
{
    size_t len = 0u;
    if (out_too_long != NULL) *out_too_long = false;
    if (s == NULL) return true;
    while (len <= max_bytes && s[len] != '\0') ++len;
    if (len > max_bytes) {
        if (out_too_long != NULL) *out_too_long = true;
        return false;
    }
    if (len > 0u && !lnv_utf8_validate(s, len, NULL)) return false;
    return true;
}

static void lnv_mc_wr_u16_(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8u) & 0xFFu);
}

static void lnv_mc_wr_u32_(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8u) & 0xFFu);
    p[2] = (uint8_t)((v >> 16u) & 0xFFu);
    p[3] = (uint8_t)((v >> 24u) & 0xFFu);
}

/* Encode straight RGBA8 pixels to an in-memory 32bpp BITMAPV5HEADER BMP for OS artwork APIs. */
LnvResult lnv_media_controls_encode_bmp32_(const LnvAllocator *a, const uint8_t *rgba8,
                                           uint32_t width, uint32_t height,
                                           uint8_t **out_buf, size_t *out_size)
{
    const size_t header_bytes = 14u + 124u;
    size_t row_bytes = 0u, pixel_bytes = 0u, total = 0u;
    uint8_t *bmp, *dib, *dst;
    uint32_t y;

    if (out_buf == NULL || out_size == NULL) return LNV_ERR_INVALID_ARGUMENT;
    *out_buf = NULL;
    *out_size = 0u;
    if (a == NULL || rgba8 == NULL || width == 0u || height == 0u ||
        width > LNV_MEDIA_MAX_ARTWORK_DIM || height > LNV_MEDIA_MAX_ARTWORK_DIM) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    if (lnv_mul_overflow_size((size_t)width, 4u, &row_bytes) ||
        lnv_mul_overflow_size(row_bytes, (size_t)height, &pixel_bytes) ||
        lnv_add_overflow_size(header_bytes, pixel_bytes, &total)) {
        return LNV_ERR_OVERFLOW;
    }
    bmp = (uint8_t *)lnv_alloc(a, total, 1u);
    if (bmp == NULL) return LNV_ERR_OUT_OF_MEMORY;
    memset(bmp, 0, header_bytes);
    bmp[0] = (uint8_t)'B';
    bmp[1] = (uint8_t)'M';
    lnv_mc_wr_u32_(bmp + 2u, (uint32_t)total);
    lnv_mc_wr_u32_(bmp + 10u, (uint32_t)header_bytes);
    dib = bmp + 14u;
    lnv_mc_wr_u32_(dib + 0u, 124u);
    lnv_mc_wr_u32_(dib + 4u, width);
    lnv_mc_wr_u32_(dib + 8u, height);
    lnv_mc_wr_u16_(dib + 12u, 1u);
    lnv_mc_wr_u16_(dib + 14u, 32u);
    lnv_mc_wr_u32_(dib + 16u, 3u); /* BI_BITFIELDS */
    lnv_mc_wr_u32_(dib + 20u, (uint32_t)pixel_bytes);
    lnv_mc_wr_u32_(dib + 40u, 0x00FF0000u);
    lnv_mc_wr_u32_(dib + 44u, 0x0000FF00u);
    lnv_mc_wr_u32_(dib + 48u, 0x000000FFu);
    lnv_mc_wr_u32_(dib + 52u, 0xFF000000u);
    lnv_mc_wr_u32_(dib + 56u, 0x73524742u); /* 'sRGB' */

    dst = bmp + header_bytes;
    for (y = 0u; y < height; ++y) {
        const uint8_t *src_row = rgba8 + (size_t)(height - 1u - y) * row_bytes;
        uint8_t *dst_row = dst + (size_t)y * row_bytes;
        uint32_t x;
        for (x = 0u; x < width; ++x) {
            size_t o = (size_t)x * 4u;
            dst_row[o + 0u] = src_row[o + 2u];
            dst_row[o + 1u] = src_row[o + 1u];
            dst_row[o + 2u] = src_row[o + 0u];
            dst_row[o + 3u] = src_row[o + 3u];
        }
    }
    *out_buf = bmp;
    *out_size = total;
    return LNV_OK;
}

void lnv_platform_drop_media_controls_events_(LnvPlatform *p, LnvMediaControls *mc)
{
    size_t i;
    if (p == NULL || mc == NULL) return;
    for (i = p->head; i < p->queue.count; ++i) {
        LnvQueuedEvent_ *q = LNV_VEC_AT(&p->queue, LnvQueuedEvent_, i);
        if (q->event.type == LNV_EVENT_MEDIA_CONTROL && q->event.u.media_control.controls == mc) {
            q->event.type = LNV_EVENT_NONE;
        }
    }
}

static void lnv_mc_platform_pump_(LnvPlatform *p)
{
    if (p == NULL || !lnv_mc_has_system_(p)) return;
#if defined(_WIN32) && defined(LNV_PLATFORM_HAS_SDL3)
    lnv_win32_media_controls_pump_(p);
#elif defined(__linux__) && !defined(__ANDROID__) && defined(LNV_PLATFORM_HAS_SDL3)
    lnv_linux_media_controls_pump_(p);
#endif
}

static void lnv_mc_attach_platform_hooks_(LnvPlatform *p)
{
    if (p == NULL) return;
    p->mc_on_window_destroy = lnv_platform_media_controls_on_window_destroy_;
    p->mc_destroy_all = lnv_platform_destroy_all_media_controls_;
    p->mc_pump = lnv_mc_platform_pump_;
}

static LnvResult lnv_mc_be_create_(LnvPlatform *p, LnvMediaControls *mc, LnvPlatformWindow *w,
                                   const char *app_id, const char *display_name,
                                   uint32_t flags, bool enable_bg_audio)
{
    if (lnv_mc_has_system_(p)) {
#if defined(_WIN32) && defined(LNV_PLATFORM_HAS_SDL3)
        return lnv_win32_media_controls_create_(p, mc, w, app_id, display_name, flags, enable_bg_audio);
#elif defined(__linux__) && !defined(__ANDROID__) && defined(LNV_PLATFORM_HAS_SDL3)
        return lnv_linux_media_controls_create_(p, mc, w, app_id, display_name, flags, enable_bg_audio);
#elif defined(LNV_MC_APPLE_)
        LNV_UNUSED(w); LNV_UNUSED(app_id); LNV_UNUSED(display_name); LNV_UNUSED(flags);
        return lnv_apple_media_controls_create_(p, mc, enable_bg_audio);
#elif defined(LNV_PLATFORM_HAS_ANDROID)
        LNV_UNUSED(w); LNV_UNUSED(app_id);
        return lnv_android_media_controls_create_(p, mc, display_name, flags, enable_bg_audio);
#else
        LNV_UNUSED(mc); LNV_UNUSED(w); LNV_UNUSED(app_id); LNV_UNUSED(display_name);
        LNV_UNUSED(flags); LNV_UNUSED(enable_bg_audio);
#endif
    } else {
        LNV_UNUSED(mc); LNV_UNUSED(w); LNV_UNUSED(app_id); LNV_UNUSED(display_name);
        LNV_UNUSED(flags); LNV_UNUSED(enable_bg_audio);
    }
    return lnv_platform_fail_(p, LNV_ERR_UNSUPPORTED,
                              "lnv_media_controls_create: not supported by the %s backend",
                              p->be != NULL ? p->be->name : "unknown");
}

static void lnv_mc_be_window_lost_(LnvPlatform *p, LnvMediaControls *mc)
{
    if (!lnv_mc_has_system_(p)) { LNV_UNUSED(mc); return; }
#if defined(_WIN32) && defined(LNV_PLATFORM_HAS_SDL3)
    lnv_win32_media_controls_window_lost_(p, mc);
#elif defined(__linux__) && !defined(__ANDROID__) && defined(LNV_PLATFORM_HAS_SDL3)
    lnv_linux_media_controls_window_lost_(p, mc);
#elif defined(LNV_MC_SYSTEM_)
    LNV_MC_SYSTEM_(window_lost_)(mc);
#else
    LNV_UNUSED(mc);
#endif
}

static void lnv_mc_be_destroy_(LnvPlatform *p, LnvMediaControls *mc)
{
    if (!lnv_mc_has_system_(p)) { LNV_UNUSED(mc); return; }
#if defined(_WIN32) && defined(LNV_PLATFORM_HAS_SDL3)
    lnv_win32_media_controls_destroy_(p, mc);
#elif defined(__linux__) && !defined(__ANDROID__) && defined(LNV_PLATFORM_HAS_SDL3)
    lnv_linux_media_controls_destroy_(p, mc);
#elif defined(LNV_MC_SYSTEM_)
    LNV_MC_SYSTEM_(destroy_)(mc);
#else
    LNV_UNUSED(mc);
#endif
}

bool lnv_media_controls_accept_cmd_(const LnvMediaControls *mc, uint32_t cmd)
{
    uint32_t caps;
    if (mc == NULL) return false;
    caps = mc->caps;
    switch (cmd) {
    case LNV_MEDIA_CMD_PLAY:        return (caps & LNV_MEDIA_CAP_PLAY) != 0u;
    case LNV_MEDIA_CMD_PAUSE:       return (caps & LNV_MEDIA_CAP_PAUSE) != 0u;
    case LNV_MEDIA_CMD_TOGGLE:      return (caps & (LNV_MEDIA_CAP_PLAY | LNV_MEDIA_CAP_PAUSE)) != 0u;
    case LNV_MEDIA_CMD_STOP:        return (caps & LNV_MEDIA_CAP_STOP) != 0u;
    case LNV_MEDIA_CMD_NEXT:        return (caps & LNV_MEDIA_CAP_NEXT) != 0u;
    case LNV_MEDIA_CMD_PREVIOUS:    return (caps & LNV_MEDIA_CAP_PREVIOUS) != 0u;
    case LNV_MEDIA_CMD_SEEK_TO:
    case LNV_MEDIA_CMD_SEEK_REL:    return (caps & LNV_MEDIA_CAP_SEEK) != 0u;
    case LNV_MEDIA_CMD_SET_RATE:    return (caps & LNV_MEDIA_CAP_SET_RATE) != 0u;
    case LNV_MEDIA_CMD_SET_SHUFFLE: return (caps & LNV_MEDIA_CAP_SET_SHUFFLE) != 0u;
    case LNV_MEDIA_CMD_SET_REPEAT:  return (caps & LNV_MEDIA_CAP_SET_REPEAT) != 0u;
    default:                        return false;
    }
}

void lnv_platform_media_controls_on_window_destroy_(LnvPlatform *p, const LnvPlatformWindow *window)
{
    LnvMediaControls *mc;
    if (p == NULL || window == NULL) return;
    for (mc = p->media_controls; mc != NULL; mc = mc->next) {
        if (mc->window == window && !mc->window_lost) {
            mc->window_lost = true;
            mc->window = NULL;
            if (mc->is_fake) {
                if (mc->fake_ops.on_window_lost != NULL) {
                    mc->fake_ops.on_window_lost(mc->fake_ops.user, mc);
                }
            } else {
                lnv_mc_be_window_lost_(p, mc);
            }
        }
    }
}

static void lnv_mc_free_now_(LnvPlatform *p, LnvMediaControls *mc)
{
    LnvMediaControls **link;
    for (link = &p->media_controls; *link != NULL; link = &(*link)->next) {
        if (*link == mc) {
            *link = mc->next;
            break;
        }
    }
    lnv_platform_drop_media_controls_events_(p, mc);
    if (mc->is_fake) {
        if (mc->fake_ops.on_destroy != NULL) {
            mc->fake_ops.on_destroy(mc->fake_ops.user, mc);
        }
    } else {
        lnv_mc_be_destroy_(p, mc);
    }
    lnv_free(p->allocator, mc, sizeof(*mc), LNV_ALIGNOF(LnvMediaControls));
}

void lnv_platform_destroy_all_media_controls_(LnvPlatform *p)
{
    if (p == NULL) return;
    while (p->media_controls != NULL) {
        LNV_LOG_ERRORF(p->ctx, "platform", "leak: LnvMediaControls was not destroyed before its platform");
        lnv_mc_free_now_(p, p->media_controls);
    }
}

static LnvResult lnv_mc_check_live_(const LnvMediaControls *mc, const char *fn)
{
    if (mc == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (lnv_platform_enter_pub_(mc->platform, fn) != LNV_OK) return LNV_ERR_WRONG_THREAD;
    if (mc->window_lost) {
        return lnv_platform_fail_(mc->platform, LNV_ERR_PRECONDITION,
                                  "%s: bound window %u was already destroyed", fn,
                                  (unsigned)mc->bound_window_id);
    }
    return LNV_OK;
}

static LnvResult lnv_mc_validate_desc_(LnvPlatform *p, const LnvMediaControlsDesc *desc,
                                       LnvMediaControlsDesc *out_d, const char *fn)
{
    *out_d = lnv_media_controls_desc_default();
    if (desc == NULL) {
        return lnv_platform_fail_(p, LNV_ERR_INVALID_ARGUMENT, "%s: desc is NULL", fn);
    }
    if (desc->size < (uint32_t)sizeof(uint32_t)) {
        return lnv_platform_fail_(p, LNV_ERR_INVALID_ARGUMENT, "%s: desc->size %u is too small",
                                  fn, (unsigned)desc->size);
    }
    if (LNV_DESC_HAS(desc, LnvMediaControlsDesc, app_id)) out_d->app_id = desc->app_id;
    if (LNV_DESC_HAS(desc, LnvMediaControlsDesc, display_name)) out_d->display_name = desc->display_name;
    if (LNV_DESC_HAS(desc, LnvMediaControlsDesc, flags)) out_d->flags = desc->flags;
    if (LNV_DESC_HAS(desc, LnvMediaControlsDesc, enable_bg_audio)) out_d->enable_bg_audio = desc->enable_bg_audio;

    if (!lnv_mc_valid_app_id_(out_d->app_id)) {
        return lnv_platform_fail_(p, LNV_ERR_INVALID_ARGUMENT,
                                  "%s: app_id must be non-empty ASCII [A-Za-z0-9._-] <= %u bytes without leading/trailing/double dots",
                                  fn, (unsigned)LNV_MEDIA_MAX_APP_ID_BYTES);
    }
    if (out_d->display_name != NULL &&
        !lnv_mc_valid_utf8_no_ctrl_(out_d->display_name, LNV_MEDIA_MAX_DISPLAY_NAME_BYTES, true, NULL)) {
        return lnv_platform_fail_(p, LNV_ERR_INVALID_ARGUMENT,
                                  "%s: display_name must be valid UTF-8 <= %u bytes without control characters",
                                  fn, (unsigned)LNV_MEDIA_MAX_DISPLAY_NAME_BYTES);
    }
    if ((out_d->flags & ~(uint32_t)LNV_MEDIA_CONTROLS_AUTO_AUDIO_FOCUS) != 0u) {
        return lnv_platform_fail_(p, LNV_ERR_INVALID_ARGUMENT, "%s: unknown flags 0x%x",
                                  fn, (unsigned)out_d->flags);
    }
    return LNV_OK;
}

LnvResult lnv_media_controls_create(LnvPlatform *platform, LnvPlatformWindow *window,
                                    const LnvMediaControlsDesc *desc,
                                    LnvMediaControls **out)
{
    static const char fn[] = "lnv_media_controls_create";
    LnvMediaControlsDesc d;
    LnvMediaControls *mc;
    LnvResult r;

    LNV_VERIFY_ARG(out != NULL);
    *out = NULL;
    LNV_VERIFY_ARG(platform != NULL);
    r = lnv_platform_enter_pub_(platform, fn);
    if (r != LNV_OK) return r;
    if (window != NULL && window->platform != platform) {
        return lnv_platform_fail_(platform, LNV_ERR_INVALID_ARGUMENT, "%s: window belongs to another platform", fn);
    }
    if (window != NULL && (window->deferred_destroy || window->native_lost)) {
        return lnv_platform_fail_(platform, LNV_ERR_PRECONDITION, "%s: window %u is no longer alive",
                                  fn, (unsigned)window->id);
    }
    r = lnv_mc_validate_desc_(platform, desc, &d, fn);
    if (r != LNV_OK) return r;
    if (platform->media_controls != NULL) {
        return lnv_platform_fail_(platform, LNV_ERR_BUSY,
                                  "%s: a media controls registration already exists on this platform", fn);
    }

    mc = (LnvMediaControls *)lnv_alloc(platform->allocator, sizeof(*mc), LNV_ALIGNOF(LnvMediaControls));
    if (mc == NULL) return lnv_platform_fail_(platform, LNV_ERR_OUT_OF_MEMORY, "%s: out of memory", fn);
    memset(mc, 0, sizeof(*mc));
    mc->platform = platform;
    mc->window = window;
    mc->bound_window_id = window != NULL ? window->id : 0u;
    mc->state = LNV_MEDIA_PLAYBACK_STOPPED;
    mc->repeat = LNV_MEDIA_REPEAT_OFF;

    r = lnv_mc_be_create_(platform, mc, window, d.app_id, d.display_name, d.flags, d.enable_bg_audio);
    if (r != LNV_OK) {
        lnv_free(platform->allocator, mc, sizeof(*mc), LNV_ALIGNOF(LnvMediaControls));
        return r;
    }
    lnv_mc_attach_platform_hooks_(platform);
    mc->next = platform->media_controls;
    platform->media_controls = mc;
    *out = mc;
    return LNV_OK;
}

void lnv_media_controls_destroy(LnvMediaControls *mc)
{
    LnvPlatform *p;
    if (mc == NULL) return;
    p = mc->platform;
    if (lnv_platform_enter_pub_(p, "lnv_media_controls_destroy") != LNV_OK) return;
    lnv_mc_free_now_(p, mc);
}

LnvResult lnv_media_controls_set_state(LnvMediaControls *mc,
                                       LnvMediaPlaybackState state,
                                       LnvMediaControlCaps caps)
{
    static const char fn[] = "lnv_media_controls_set_state";
    const uint32_t all_caps = LNV_MEDIA_CAP_PLAY | LNV_MEDIA_CAP_PAUSE | LNV_MEDIA_CAP_STOP |
                              LNV_MEDIA_CAP_NEXT | LNV_MEDIA_CAP_PREVIOUS | LNV_MEDIA_CAP_SEEK |
                              LNV_MEDIA_CAP_SET_RATE | LNV_MEDIA_CAP_SET_SHUFFLE | LNV_MEDIA_CAP_SET_REPEAT;
    LnvResult r = lnv_mc_check_live_(mc, fn);
    if (r != LNV_OK) return r;
    if (state > LNV_MEDIA_PLAYBACK_PLAYING) {
        return lnv_platform_fail_(mc->platform, LNV_ERR_INVALID_ARGUMENT,
                                  "%s: unknown playback state %u", fn, (unsigned)state);
    }
    if ((caps & ~all_caps) != 0u) {
        return lnv_platform_fail_(mc->platform, LNV_ERR_INVALID_ARGUMENT,
                                  "%s: unknown capability bits 0x%x", fn, (unsigned)(caps & ~all_caps));
    }
    if (mc->is_fake) {
        if (mc->fake_ops.on_state != NULL) r = mc->fake_ops.on_state(mc->fake_ops.user, state, caps);
    } else if (lnv_mc_has_system_(mc->platform)) {
#if defined(_WIN32) && defined(LNV_PLATFORM_HAS_SDL3)
        r = lnv_win32_media_controls_set_state_(mc->platform, mc, state, caps);
#elif defined(__linux__) && !defined(__ANDROID__) && defined(LNV_PLATFORM_HAS_SDL3)
        r = lnv_linux_media_controls_set_state_(mc->platform, mc, state, caps);
#elif defined(LNV_MC_SYSTEM_)
        r = LNV_MC_SYSTEM_(set_state_)(mc, state, caps);
#else
        r = LNV_ERR_UNSUPPORTED;
#endif
    } else {
        r = LNV_ERR_UNSUPPORTED;
    }
    if (r == LNV_OK) {
        if (mc->has_timeline && mc->state != state) {
            const int64_t now_ns = lnv_time_now_ns();
            LnvMcClock_ c;
            c.pos_ns = mc->last_tl_pos_ns;
            c.at_ns = mc->last_tl_mono_ns;
            c.dur_ns = mc->last_tl_dur_ns;
            c.rate = mc->last_tl_rate;
            c.playing = mc->last_tl_state == LNV_MEDIA_PLAYBACK_PLAYING;
            mc->last_tl_pos_ns = lnv_mc_clock_at_(&c, now_ns);
            mc->last_tl_mono_ns = now_ns;
            mc->last_tl_state = state;
            mc->last_tl_commit_ns = now_ns;
        }
        mc->has_state = true;
        mc->state = state;
        mc->caps = caps;
    }
    return r;
}

LnvResult lnv_media_controls_set_shuffle_repeat(LnvMediaControls *mc,
                                                bool shuffle,
                                                LnvMediaRepeatMode repeat)
{
    static const char fn[] = "lnv_media_controls_set_shuffle_repeat";
    LnvResult r = lnv_mc_check_live_(mc, fn);
    if (r != LNV_OK) return r;
    if (repeat > LNV_MEDIA_REPEAT_ALL) {
        return lnv_platform_fail_(mc->platform, LNV_ERR_INVALID_ARGUMENT,
                                  "%s: unknown repeat mode %u", fn, (unsigned)repeat);
    }
    if (mc->is_fake) {
        if (mc->fake_ops.on_shuffle_repeat != NULL) {
            r = mc->fake_ops.on_shuffle_repeat(mc->fake_ops.user, shuffle, repeat);
        }
    } else if (lnv_mc_has_system_(mc->platform)) {
#if defined(_WIN32) && defined(LNV_PLATFORM_HAS_SDL3)
        r = lnv_win32_media_controls_set_shuffle_repeat_(mc->platform, mc, shuffle, repeat);
#elif defined(__linux__) && !defined(__ANDROID__) && defined(LNV_PLATFORM_HAS_SDL3)
        r = lnv_linux_media_controls_set_shuffle_repeat_(mc->platform, mc, shuffle, repeat);
#elif defined(LNV_MC_SYSTEM_)
        r = LNV_MC_SYSTEM_(set_shuffle_repeat_)(mc, shuffle, repeat);
#else
        r = LNV_ERR_UNSUPPORTED;
#endif
    } else {
        r = LNV_ERR_UNSUPPORTED;
    }
    if (r == LNV_OK) {
        mc->shuffle = shuffle;
        mc->repeat = repeat;
    }
    return r;
}

LnvResult lnv_media_controls_set_metadata(LnvMediaControls *mc,
                                          const LnvMediaMetadata *meta)
{
    static const char fn[] = "lnv_media_controls_set_metadata";
    LnvMediaMetadata m;
    LnvResult r = lnv_mc_check_live_(mc, fn);
    bool too_long = false;
    bool has_enc, has_rgba;
    bool same_track = false;
    int64_t eff_meta_dur_ns = 0;
    if (r != LNV_OK) return r;

    m = lnv_media_metadata_default();
    if (meta != NULL) {
        if (meta->size < (uint32_t)sizeof(uint32_t)) {
            return lnv_platform_fail_(mc->platform, LNV_ERR_INVALID_ARGUMENT,
                                      "%s: meta->size %u is too small", fn, (unsigned)meta->size);
        }
        if (LNV_DESC_HAS(meta, LnvMediaMetadata, title)) m.title = meta->title;
        if (LNV_DESC_HAS(meta, LnvMediaMetadata, artist)) m.artist = meta->artist;
        if (LNV_DESC_HAS(meta, LnvMediaMetadata, album)) m.album = meta->album;
        if (LNV_DESC_HAS(meta, LnvMediaMetadata, track_id)) m.track_id = meta->track_id;
        if (LNV_DESC_HAS(meta, LnvMediaMetadata, duration_ns)) m.duration_ns = meta->duration_ns;
        if (LNV_DESC_HAS(meta, LnvMediaMetadata, artwork_encoded)) m.artwork_encoded = meta->artwork_encoded;
        if (LNV_DESC_HAS(meta, LnvMediaMetadata, artwork_encoded_len)) m.artwork_encoded_len = meta->artwork_encoded_len;
        if (LNV_DESC_HAS(meta, LnvMediaMetadata, artwork_rgba)) m.artwork_rgba = meta->artwork_rgba;
        if (LNV_DESC_HAS(meta, LnvMediaMetadata, artwork_width)) m.artwork_width = meta->artwork_width;
        if (LNV_DESC_HAS(meta, LnvMediaMetadata, artwork_height)) m.artwork_height = meta->artwork_height;

        if (!lnv_mc_valid_text_opt_(m.title, LNV_MEDIA_MAX_TEXT_BYTES, &too_long)) {
            return lnv_platform_fail_(mc->platform, too_long ? LNV_ERR_LIMIT_EXCEEDED : LNV_ERR_INVALID_ARGUMENT,
                                      "%s: title invalid or exceeds %u bytes", fn, (unsigned)LNV_MEDIA_MAX_TEXT_BYTES);
        }
        if (!lnv_mc_valid_text_opt_(m.artist, LNV_MEDIA_MAX_TEXT_BYTES, &too_long)) {
            return lnv_platform_fail_(mc->platform, too_long ? LNV_ERR_LIMIT_EXCEEDED : LNV_ERR_INVALID_ARGUMENT,
                                      "%s: artist invalid or exceeds %u bytes", fn, (unsigned)LNV_MEDIA_MAX_TEXT_BYTES);
        }
        if (!lnv_mc_valid_text_opt_(m.album, LNV_MEDIA_MAX_TEXT_BYTES, &too_long)) {
            return lnv_platform_fail_(mc->platform, too_long ? LNV_ERR_LIMIT_EXCEEDED : LNV_ERR_INVALID_ARGUMENT,
                                      "%s: album invalid or exceeds %u bytes", fn, (unsigned)LNV_MEDIA_MAX_TEXT_BYTES);
        }
        if (!lnv_mc_valid_text_opt_(m.track_id, LNV_MEDIA_MAX_TRACK_ID_BYTES, &too_long)) {
            return lnv_platform_fail_(mc->platform, too_long ? LNV_ERR_LIMIT_EXCEEDED : LNV_ERR_INVALID_ARGUMENT,
                                      "%s: track_id invalid or exceeds %u bytes", fn, (unsigned)LNV_MEDIA_MAX_TRACK_ID_BYTES);
        }

        has_enc = (m.artwork_encoded != NULL || m.artwork_encoded_len != 0u);
        has_rgba = (m.artwork_rgba != NULL || m.artwork_width != 0u || m.artwork_height != 0u);
        if (has_enc && has_rgba) {
            return lnv_platform_fail_(mc->platform, LNV_ERR_INVALID_ARGUMENT,
                                      "%s: artwork_encoded and artwork_rgba are mutually exclusive", fn);
        }
        if (has_enc) {
            if (m.artwork_encoded == NULL || m.artwork_encoded_len == 0u) {
                return lnv_platform_fail_(mc->platform, LNV_ERR_INVALID_ARGUMENT,
                                          "%s: artwork_encoded requires non-NULL buffer and non-zero length", fn);
            }
            if (m.artwork_encoded_len > (size_t)LNV_MEDIA_MAX_ARTWORK_ENCODED_BYTES) {
                return lnv_platform_fail_(mc->platform, LNV_ERR_LIMIT_EXCEEDED,
                                          "%s: artwork_encoded_len %zu exceeds %u byte limit",
                                          fn, m.artwork_encoded_len, (unsigned)LNV_MEDIA_MAX_ARTWORK_ENCODED_BYTES);
            }
        }
        if (has_rgba) {
            size_t px = 0u, bytes = 0u;
            if (m.artwork_rgba == NULL || m.artwork_width == 0u || m.artwork_height == 0u) {
                return lnv_platform_fail_(mc->platform, LNV_ERR_INVALID_ARGUMENT,
                                          "%s: artwork_rgba requires non-NULL buffer and non-zero dimensions", fn);
            }
            if (lnv_mul_overflow_size((size_t)m.artwork_width, (size_t)m.artwork_height, &px) ||
                lnv_mul_overflow_size(px, 4u, &bytes)) {
                return lnv_platform_fail_(mc->platform, LNV_ERR_OVERFLOW, "%s: artwork_rgba size overflow", fn);
            }
            if (m.artwork_width > LNV_MEDIA_MAX_ARTWORK_DIM || m.artwork_height > LNV_MEDIA_MAX_ARTWORK_DIM) {
                return lnv_platform_fail_(mc->platform, LNV_ERR_LIMIT_EXCEEDED,
                                          "%s: artwork_rgba %ux%u exceeds %u max dimension",
                                          fn, (unsigned)m.artwork_width, (unsigned)m.artwork_height,
                                          (unsigned)LNV_MEDIA_MAX_ARTWORK_DIM);
            }
        }
    }

    same_track = (meta != NULL && m.track_id != NULL && mc->has_track_id &&
                  strcmp(mc->last_track_id, m.track_id) == 0);
    eff_meta_dur_ns = m.duration_ns > 0 ? m.duration_ns : (same_track ? mc->tl_duration_ns : 0);

    if (mc->is_fake) {
        if (mc->fake_ops.on_metadata != NULL) {
            r = mc->fake_ops.on_metadata(mc->fake_ops.user, m.title, m.artist, m.album, m.track_id,
                                         eff_meta_dur_ns, m.artwork_encoded_len,
                                         m.artwork_width, m.artwork_height);
        }
    } else if (lnv_mc_has_system_(mc->platform)) {
#if defined(_WIN32) && defined(LNV_PLATFORM_HAS_SDL3)
        r = lnv_win32_media_controls_set_metadata_(mc->platform, mc, m.title, m.artist, m.album,
                                                   m.track_id, eff_meta_dur_ns,
                                                   m.artwork_encoded, m.artwork_encoded_len,
                                                   m.artwork_rgba, m.artwork_width, m.artwork_height);
#elif defined(__linux__) && !defined(__ANDROID__) && defined(LNV_PLATFORM_HAS_SDL3)
        r = lnv_linux_media_controls_set_metadata_(mc->platform, mc, m.title, m.artist, m.album,
                                                   m.track_id, eff_meta_dur_ns,
                                                   m.artwork_encoded, m.artwork_encoded_len,
                                                   m.artwork_rgba, m.artwork_width, m.artwork_height);
#elif defined(LNV_MC_SYSTEM_)
        {
            LnvMcPicture_ picture;
            picture.encoded = m.artwork_encoded;
            picture.encoded_len = m.artwork_encoded_len;
            picture.rgba = m.artwork_rgba;
            picture.width = m.artwork_width;
            picture.height = m.artwork_height;
            r = LNV_MC_SYSTEM_(set_metadata_)(mc, m.title, m.artist, m.album, m.track_id, eff_meta_dur_ns, &picture);
        }
#else
        r = LNV_ERR_UNSUPPORTED;
#endif
    } else {
        r = LNV_ERR_UNSUPPORTED;
    }
    if (r == LNV_OK) {
        mc->meta_duration_ns = m.duration_ns > 0 ? m.duration_ns : 0;
        if (!same_track) mc->tl_duration_ns = 0;
        if (meta != NULL && m.track_id != NULL) {
            size_t tlen = strlen(m.track_id);
            memcpy(mc->last_track_id, m.track_id, tlen + 1u);
            mc->has_track_id = true;
        } else {
            mc->has_track_id = false;
            mc->last_track_id[0] = '\0';
        }
    }
    return r;
}

LnvResult lnv_media_controls_set_timeline(LnvMediaControls *mc,
                                          const LnvMediaTimeline *timeline)
{
    static const char fn[] = "lnv_media_controls_set_timeline";
    LnvMediaTimeline t;
    LnvResult r = lnv_mc_check_live_(mc, fn);
    int64_t now_ns, eff_dur_ns;
    bool flush = false;
    bool jumped = false;
    if (r != LNV_OK) return r;
    if (timeline == NULL) {
        return lnv_platform_fail_(mc->platform, LNV_ERR_INVALID_ARGUMENT, "%s: timeline is NULL", fn);
    }
    if (timeline->size < (uint32_t)sizeof(uint32_t)) {
        return lnv_platform_fail_(mc->platform, LNV_ERR_INVALID_ARGUMENT,
                                  "%s: timeline->size %u is too small", fn, (unsigned)timeline->size);
    }
    t = lnv_media_timeline_default();
    if (LNV_DESC_HAS(timeline, LnvMediaTimeline, position_ns)) t.position_ns = timeline->position_ns;
    if (LNV_DESC_HAS(timeline, LnvMediaTimeline, duration_ns)) t.duration_ns = timeline->duration_ns;
    if (LNV_DESC_HAS(timeline, LnvMediaTimeline, playback_rate)) t.playback_rate = timeline->playback_rate;
    if (LNV_DESC_HAS(timeline, LnvMediaTimeline, sampled_mono_ns)) t.sampled_mono_ns = timeline->sampled_mono_ns;

    if (t.position_ns < 0) {
        return lnv_platform_fail_(mc->platform, LNV_ERR_INVALID_ARGUMENT, "%s: position_ns must be >= 0", fn);
    }
    if (!isfinite(t.playback_rate) || t.playback_rate < 0.0) {
        return lnv_platform_fail_(mc->platform, LNV_ERR_INVALID_ARGUMENT,
                                  "%s: playback_rate must be finite and >= 0", fn);
    }
    if (mc->state == LNV_MEDIA_PLAYBACK_PLAYING && !(t.playback_rate > 0.0)) {
        return lnv_platform_fail_(mc->platform, LNV_ERR_INVALID_ARGUMENT,
                                  "%s: playback_rate must be > 0 while PLAYING", fn);
    }
    now_ns = t.sampled_mono_ns > 0 ? t.sampled_mono_ns : lnv_time_now_ns();
    if (t.sampled_mono_ns <= 0) t.sampled_mono_ns = now_ns;
    eff_dur_ns = t.duration_ns > 0 ? t.duration_ns : mc->meta_duration_ns;

    /* RFC-0031 §2.2 / §4: throttle <= 1 Hz unless first commit, state/rate/duration changed, or drift > 250 ms. */
    if (!mc->has_timeline) {
        flush = true;
    } else {
        double dt_ns = (double)(now_ns - mc->last_tl_mono_ns);
        double expected = (double)mc->last_tl_pos_ns;
        double drift;
        if (mc->last_tl_state == LNV_MEDIA_PLAYBACK_PLAYING && dt_ns > 0.0) {
            expected += dt_ns * mc->last_tl_rate;
        }
        drift = fabs((double)t.position_ns - expected);
        if (drift > (double)LNV_MEDIA_TIMELINE_DRIFT_NS_) {
            flush = true;
            jumped = true;
        } else if (mc->last_tl_state != mc->state ||
                   mc->last_tl_dur_ns != eff_dur_ns ||
                   fabs(mc->last_tl_rate - t.playback_rate) > 1e-6 ||
                   now_ns - mc->last_tl_commit_ns >= LNV_MEDIA_TIMELINE_INTERVAL_NS_) {
            flush = true;
        }
    }
    if (!flush) return LNV_OK;

    if (mc->is_fake) {
        if (mc->fake_ops.on_timeline != NULL) {
            r = mc->fake_ops.on_timeline(mc->fake_ops.user, t.position_ns, eff_dur_ns,
                                         t.playback_rate, t.sampled_mono_ns, mc->state);
        }
    } else if (lnv_mc_has_system_(mc->platform)) {
#if defined(_WIN32) && defined(LNV_PLATFORM_HAS_SDL3)
        r = lnv_win32_media_controls_set_timeline_(mc->platform, mc, t.position_ns, eff_dur_ns,
                                                   t.playback_rate, t.sampled_mono_ns, mc->state, jumped);
#elif defined(__linux__) && !defined(__ANDROID__) && defined(LNV_PLATFORM_HAS_SDL3)
        r = lnv_linux_media_controls_set_timeline_(mc->platform, mc, t.position_ns, eff_dur_ns,
                                                   t.playback_rate, t.sampled_mono_ns, mc->state, jumped);
#elif defined(LNV_MC_SYSTEM_)
        LNV_UNUSED(jumped);
        r = LNV_MC_SYSTEM_(set_timeline_)(mc, t.position_ns, eff_dur_ns, t.playback_rate, t.sampled_mono_ns);
#else
        LNV_UNUSED(jumped);
        r = LNV_ERR_UNSUPPORTED;
#endif
    } else {
        r = LNV_ERR_UNSUPPORTED;
    }
    if (r == LNV_OK) {
        mc->has_timeline = true;
        mc->tl_duration_ns = t.duration_ns > 0 ? t.duration_ns : 0;
        mc->last_tl_pos_ns = t.position_ns;
        mc->last_tl_dur_ns = eff_dur_ns;
        mc->last_tl_rate = t.playback_rate;
        mc->last_tl_mono_ns = t.sampled_mono_ns;
        mc->last_tl_state = mc->state;
        mc->last_tl_commit_ns = now_ns;
    }
    return r;
}

/* ---- Internal accessors used by platform backends & unit tests -------------------------------- */
void *lnv_media_controls_get_backend_(const LnvMediaControls *mc)
{
    return mc != NULL ? mc->backend : NULL;
}

void lnv_media_controls_set_backend_(LnvMediaControls *mc, void *backend)
{
    if (mc != NULL) mc->backend = backend;
}

LnvMediaControls *lnv_media_controls_next_(const LnvMediaControls *mc)
{
    return mc != NULL ? mc->next : NULL;
}

LnvResult lnv_media_controls_create_fake_for_test_(LnvPlatform *p, LnvPlatformWindow *window,
                                                   const char *app_id, const char *display_name,
                                                   const LnvMcFakeOps_ *ops, LnvMediaControls **out)
{
    LnvMediaControlsDesc d = lnv_media_controls_desc_default();
    LnvMediaControlsDesc validated;
    LnvMediaControls *mc;
    LnvResult r;
    if (out == NULL) return LNV_ERR_INVALID_ARGUMENT;
    *out = NULL;
    if (p == NULL || ops == NULL) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_platform_enter_pub_(p, "lnv_media_controls_create_fake_for_test_");
    if (r != LNV_OK) return r;
    if (window != NULL && (window->platform != p || window->deferred_destroy || window->native_lost)) {
        return LNV_ERR_PRECONDITION;
    }
    d.app_id = app_id;
    d.display_name = display_name;
    r = lnv_mc_validate_desc_(p, &d, &validated, "lnv_media_controls_create_fake_for_test_");
    if (r != LNV_OK) return r;
    mc = (LnvMediaControls *)lnv_alloc(p->allocator, sizeof(*mc), LNV_ALIGNOF(LnvMediaControls));
    if (mc == NULL) return LNV_ERR_OUT_OF_MEMORY;
    memset(mc, 0, sizeof(*mc));
    mc->platform = p;
    mc->window = window;
    mc->bound_window_id = window != NULL ? window->id : 0u;
    mc->state = LNV_MEDIA_PLAYBACK_STOPPED;
    mc->repeat = LNV_MEDIA_REPEAT_OFF;
    mc->is_fake = true;
    mc->fake_ops = *ops;
    lnv_mc_attach_platform_hooks_(p);
    mc->next = p->media_controls;
    p->media_controls = mc;
    *out = mc;
    return LNV_OK;
}

LnvResult lnv_media_controls_emit_event_for_test_(LnvMediaControls *mc,
                                                  const LnvMediaControlEventData *data)
{
    LnvEvent ev;
    LnvMediaControlEventData d = lnv_media_control_event_data_default();
    if (mc == NULL || data == NULL) return LNV_ERR_INVALID_ARGUMENT;
    d = *data;
    d.size = (uint32_t)sizeof(d);
    d.controls = mc;
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_MEDIA_CONTROL;
    ev.window_id = 0u;
    ev.u.media_control = d;
    return lnv_platform_queue_event_(mc->platform, &ev, NULL, 0u);
}
