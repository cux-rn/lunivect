/*
 * Lunivect Media Player: what a listener gets from play, pause, stop, seek, loop, rate, track and output changes.
 * SPDX-License-Identifier: MIT
 *
 * Everything runs on the offline audio output, whose clock advances only when a test renders a block, so the
 * audio-clock tests do not depend on how fast the machine is. Test tracks are generated: every sample carries
 * its own frame number, so a rendered sample says which moment of the track was heard.
 */
#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#  define _POSIX_C_SOURCE 200809L /* clock_gettime */
#endif
#include "lnv_test.h"
#include "media_internal.h"
#include "lunivect/media.h"
#include "lunivect/core/atomic.h"
#include "lunivect/core/thread.h"
#include "lunivect/core/time.h"

#if defined(LNV_HAS_AUDIO)
#  include "audio_internal.h"
#  include "lunivect/audio.h"
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if defined(_WIN32)
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include <windows.h>
#else
#  include <time.h>
#endif

#ifndef LNV_MEDIA_FIXTURES_DIR
#  define LNV_MEDIA_FIXTURES_DIR "tests/media/fixtures"
#endif

#define TP_MS(ms) ((int64_t)(ms) * 1000000LL)

#if defined(LNV_HAS_AUDIO)

/* ---- Rig: generated WAV -> player -> offline output ----------------------------------------- */

#define TP_MAX_BLOCK 1920u /* 10 ms at 192 kHz */

typedef struct TpMem_ {
    const uint8_t *data;
    size_t         size;
    size_t         pos;
    LnvAtomicU32   reached;   /* `pos` after the last read, for the other thread */
    int64_t        last_read_ns;
    uint32_t       slow_gaps; /* reads that came 8 ms or more after the one before */
    uint32_t       cancels;
    LnvAtomicU32   hold_at;   /* if not 0: reads from this position on wait until it is 0 again */
    LnvAtomicU32   held;
    uint32_t       fail_in;   /* if not 0: so many reads from now one fails */
    bool           breaks;    /* and from then on everything fails */
    bool           gone;
    LnvAtomicU32   busy;      /* another thread is reading, as far as the player knows */
    uint32_t       disturbed; /* calls while it was */
} TpMem_;

typedef struct TpRig_ {
    LnvContext     *ctx;
    LnvAudioEngine *eng;
    LnvAudioOutput *out;
    LnvMediaSource *src;
    LnvMediaPlayer *player;
    uint8_t        *wav;
    TpMem_          mem;
    uint32_t        rate;      /* of the track */
    uint32_t        out_rate;
    uint32_t        div;       /* track frames that share one sample value */
    bool            manual;
    bool            s16;       /* the output takes 16-bit samples */
    uint32_t        ev[16];    /* events polled so far, by type */
    float           block[TP_MAX_BLOCK * 2u];
    float           peak;      /* since it was last cleared */
    int64_t         out_ns;    /* rendered so far */
    int64_t         sound_end_ns; /* render time at which the last audible sample ended */
    int64_t         ended_ns;  /* render time at which ENDED was polled */
} TpRig_;

typedef struct TpDesc_ {
    uint32_t            rate;
    uint32_t            out_rate; /* 0 = like the track */
    uint32_t            frames;
    uint32_t            div;
    LnvMediaPlayerFlags flags;
    bool                unseekable;
    bool                unknown_duration;
    bool                no_output;
    bool                bitperfect; /* the output, in the format `out_format` (0 = 16 bits) */
    LnvAudioFormat      out_format;
    uint32_t            noise_bits; /* 0 = frame numbers in 16 bits; else noise with 8, 16 or 24 bits */
    int64_t             latency_ns; /* of the output */
    const LnvAllocator *alloc;
    uint8_t            *file;     /* instead of a WAV; the rig frees it */
    size_t              file_size;
} TpDesc_;

static int64_t tp_mem_read_(void *user, void *buf, size_t bytes)
{
    TpMem_ *m = (TpMem_ *)user;
    size_t left = m->size - m->pos;
    int64_t now_ns;
    uint32_t hold_at = lnv_atomic_load_u32(&m->hold_at, LNV_ORDER_ACQUIRE);
    while (hold_at != 0u && m->pos >= hold_at) {
        lnv_atomic_store_u32(&m->held, 1u, LNV_ORDER_RELEASE);
        lnv_sleep_ns(1000000ULL);
        hold_at = lnv_atomic_load_u32(&m->hold_at, LNV_ORDER_ACQUIRE);
    }
    lnv_atomic_store_u32(&m->held, 0u, LNV_ORDER_RELEASE);
    now_ns = lnv_time_now_ns();
    if (m->last_read_ns != 0 && now_ns - m->last_read_ns >= TP_MS(8)) m->slow_gaps++;
    m->last_read_ns = now_ns;
    if (lnv_atomic_load_u32(&m->busy, LNV_ORDER_ACQUIRE) != 0u) m->disturbed++;
    if (m->fail_in != 0u && --m->fail_in == 0u) {
        m->gone = m->breaks;
        return -1;
    }
    if (m->gone) return -1;
    if (bytes > left) bytes = left;
    memcpy(buf, m->data + m->pos, bytes);
    m->pos += bytes;
    lnv_atomic_store_u32(&m->reached, (uint32_t)m->pos, LNV_ORDER_RELEASE);
    return (int64_t)bytes;
}

static int64_t tp_mem_seek_(void *user, int64_t offset, LnvMediaSeekOrigin origin)
{
    TpMem_ *m = (TpMem_ *)user;
    int64_t base = origin == LNV_MEDIA_SEEK_CUR ? (int64_t)m->pos
                 : origin == LNV_MEDIA_SEEK_END ? (int64_t)m->size : 0;
    int64_t to = base + offset;
    if (lnv_atomic_load_u32(&m->busy, LNV_ORDER_ACQUIRE) != 0u) m->disturbed++;
    if (m->gone) return -1;
    if (to < 0 || to > (int64_t)m->size) return -1;
    m->pos = (size_t)to;
    return to;
}

static int64_t tp_mem_size_(void *user) { return (int64_t)((TpMem_ *)user)->size; }

static void tp_mem_cancel_(void *user) { ((TpMem_ *)user)->cancels++; }

static void tp_put32_(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

/* An empty stereo file. */
static uint8_t *tp_wav_(uint32_t rate, uint32_t frames, uint32_t bits, size_t *out_size)
{
    uint32_t frame = bits / 8u * 2u;
    uint32_t data = frames * frame;
    uint8_t *b = (uint8_t *)calloc(1u, 44u + (size_t)data);
    if (b == NULL) return NULL;
    memcpy(b, "RIFF", 4);
    tp_put32_(b + 4, 36u + data);
    memcpy(b + 8, "WAVEfmt ", 8);
    b[16] = 16u;
    b[20] = 1u;
    b[22] = 2u;
    tp_put32_(b + 24, rate);
    tp_put32_(b + 28, rate * frame);
    b[32] = (uint8_t)frame;
    b[34] = (uint8_t)bits;
    memcpy(b + 36, "data", 4);
    tp_put32_(b + 40, data);
    *out_size = 44u + (size_t)data;
    return b;
}

/* Samples that use every bit. */
static uint8_t *tp_make_noise_(uint32_t rate, uint32_t frames, uint32_t bits, size_t *out_size)
{
    uint8_t *b = tp_wav_(rate, frames, bits, out_size);
    uint32_t x = 2463534242u;
    size_t i;
    for (i = 44u; b != NULL && i < *out_size; ++i) {
        x ^= x << 13;
        x ^= x >> 17;
        x ^= x << 5;
        b[i] = (uint8_t)(x >> 24);
    }
    return b;
}

/* 16-bit stereo; frame f holds 1 + f / div on both channels, so no sample of the track is silent. */
static uint8_t *tp_make_wav_(uint32_t rate, uint32_t frames, uint32_t div, size_t *out_size)
{
    uint8_t *b = tp_wav_(rate, frames, 16u, out_size);
    uint32_t f;
    if (b == NULL) return NULL;
    for (f = 0u; f < frames; ++f) {
        uint32_t v = 1u + f / div;
        tp_put32_(b + 44u + (size_t)f * 4u, v | (v << 16));
    }
    return b;
}

static LnvAudioOutput *tp_new_output_(TpRig_ *g, LnvAudioMode mode, LnvAudioFormat format, uint32_t rate,
                                      int64_t latency_ns)
{
    LnvAudioOutputDesc od = lnv_audio_output_desc_default();
    LnvAudioOutput *out = NULL;
    od.mode = mode;
    od.spec.format = format;
    od.spec.channels = 2u;
    od.spec.sample_rate = rate;
    LNV_CHECK_OK(lnv_audio_output_open(g->eng, &od, &out));
    lnv_audio_offline_set_sim_latency_ns_(out, latency_ns);
    return out;
}

/* From now on the rig listens to `out`. */
static void tp_listen_(TpRig_ *g, LnvAudioOutput *out)
{
    LnvAudioChainInfo ci;
    memset(&ci, 0, sizeof(ci));
    g->out = out;
    if (out == NULL) return;
    LNV_CHECK_OK(lnv_audio_output_chain_info(out, &ci));
    g->out_rate = ci.device_spec.sample_rate;
    g->s16 = ci.device_spec.format == LNV_AUDIO_FMT_S16;
}

static bool tp_open_(TpRig_ *g, const TpDesc_ *d)
{
    LnvContextDesc cd = lnv_context_desc_default();
    LnvAudioEngineDesc ed = lnv_audio_engine_desc_default();
    LnvMediaPlayerDesc pd = lnv_media_player_desc_default();
    LnvMediaReader rd;

    memset(g, 0, sizeof(*g));
    g->rate = d->rate != 0u ? d->rate : 48000u;
    g->out_rate = d->out_rate != 0u ? d->out_rate : g->rate;
    g->div = d->div != 0u ? d->div : 1u;
    g->manual = (d->flags & LNV_MEDIA_PLAYER_MANUAL) != 0u;
    g->ended_ns = -1;
    if (d->file != NULL) {
        g->wav = d->file;
        g->mem.size = d->file_size;
    } else {
        g->wav = d->noise_bits != 0u ? tp_make_noise_(g->rate, d->frames, d->noise_bits, &g->mem.size)
                                     : tp_make_wav_(g->rate, d->frames, g->div, &g->mem.size);
    }
    g->mem.data = g->wav;
    if (d->alloc != NULL) cd.allocator = d->alloc;
    if (g->wav == NULL || lnv_context_create(&cd, &g->ctx) != LNV_OK) return false;
    ed.flags |= LNV_AUDIO_ENGINE_OFFLINE;
    if (lnv_audio_engine_create(g->ctx, &ed, &g->eng) != LNV_OK) return false;
    if (!d->no_output) {
        tp_listen_(g, d->bitperfect
                          ? tp_new_output_(g, LNV_AUDIO_MODE_BITPERFECT,
                                           d->out_format != 0u ? d->out_format : LNV_AUDIO_FMT_S16, g->out_rate,
                                           d->latency_ns)
                          : tp_new_output_(g, LNV_AUDIO_MODE_STANDARD, LNV_AUDIO_FMT_F32, g->out_rate, d->latency_ns));
        if (g->out == NULL) return false;
    }

    memset(&rd, 0, sizeof(rd));
    rd.size = (uint32_t)sizeof(rd);
    rd.read = tp_mem_read_;
    rd.cancel = tp_mem_cancel_;
    rd.user = &g->mem;
    if (!d->unseekable) {
        rd.seek = tp_mem_seek_;
        rd.total_size = tp_mem_size_;
    }
    if (lnv_media_source_open_reader(g->ctx, &rd, NULL, &g->src) != LNV_OK) return false;
    if (d->unknown_duration) g->src->track.duration_ns = 0;

    pd.audio_output = g->out;
    pd.flags = d->flags;
    if (lnv_media_player_create(g->ctx, &pd, &g->player) != LNV_OK) return false;
    return lnv_media_player_open(g->player, g->src) == LNV_OK;
}

static void tp_close_(TpRig_ *g)
{
    if (g->player != NULL) lnv_media_player_destroy(g->player);
    if (g->src != NULL) lnv_media_source_destroy(g->src);
    if (g->out != NULL) lnv_audio_output_close(g->out);
    if (g->eng != NULL) lnv_audio_engine_destroy(g->eng);
    if (g->ctx != NULL) lnv_context_destroy(g->ctx);
    free(g->wav);
}

static void tp_drain_(TpRig_ *g)
{
    LnvMediaPlayerEvent ev;
    while (lnv_media_player_poll_event(g->player, &ev)) {
        if (ev.type < 16u) g->ev[ev.type]++;
        if (ev.type == LNV_MEDIA_EVENT_ENDED && g->ended_ns < 0) g->ended_ns = g->out_ns;
    }
}

/* One turn of a music player's main loop: feed (MANUAL), play 10 ms, look at the events. Never takes frames. */
static void tp_tick_(TpRig_ *g)
{
    uint32_t n = g->out_rate / 100u;
    uint32_t i;
    if (g->manual) (void)lnv_media_player_step_manual(g->player, 0u, UINT32_MAX);
    LNV_CHECK_OK(lnv_audio_output_render_offline(g->out, g->block, n));
    for (i = n * 2u; g->s16 && i-- > 0u;) {
        int16_t v;
        memcpy(&v, (const uint8_t *)g->block + (size_t)i * 2u, 2u);
        g->block[i] = (float)v / 32768.0f;
    }
    for (i = 0u; i < n; ++i) {
        float a = g->block[i * 2u] < 0.0f ? -g->block[i * 2u] : g->block[i * 2u];
        if (a > g->peak) g->peak = a;
        if (a > 0.0f) g->sound_end_ns = g->out_ns + (int64_t)(i + 1u) * 1000000000LL / (int64_t)g->out_rate;
    }
    g->out_ns += TP_MS(10);
    tp_drain_(g);
}

static void tp_run_(TpRig_ *g, int ms)
{
    int t;
    for (t = 0; t < ms; t += 10) tp_tick_(g);
}

static LnvMediaPosition tp_pos_(TpRig_ *g)
{
    LnvMediaPosition pos;
    memset(&pos, 0, sizeof(pos));
    LNV_CHECK_OK(lnv_media_player_position(g->player, &pos));
    return pos;
}

/* The track frame a rendered sample came from; -1 for silence. */
static int64_t tp_frame_of_(const TpRig_ *g, float sample)
{
    int64_t v = (int64_t)(sample * 32768.0f + 0.5f);
    return v <= 0 ? -1 : (v - 1) * (int64_t)g->div;
}

/* The moment of the track heard at the start of the last block, in ns; negative for silence. Judged by the end of
 * the block, because sound that starts in the middle of the track fades in. */
static int64_t tp_heard_ns_(const TpRig_ *g)
{
    uint32_t i = (g->rate / 100u - 1u) / g->div * g->div;
    int64_t f = tp_frame_of_(g, g->block[i * 2u]);
    return f < 0 ? -1 : (f - (int64_t)i) * 1000000000LL / (int64_t)g->rate;
}

/* What is cut off in the middle fades out within a block. After that nothing may be heard. */
static void tp_check_silence_(TpRig_ *g, int ms)
{
    tp_tick_(g);
    g->peak = 0.0f;
    tp_run_(g, ms - 10);
    LNV_CHECK(g->peak == 0.0f);
}

/* ---- Decoder wrapper: errors on demand ------------------------------------------------------ */

typedef struct TpFaults_ {
    const LnvMediaAudioDecoderVtbl_ *real;
    uint64_t                         total_frames;  /* seeking to or past this fails, as Media Foundation does */
    uint32_t                         reads_left;    /* successful reads before every read fails */
    bool                             reads_fail;
    LnvAtomicU32                     hold_seeks;    /* a seek waits as long as this is 1 */
    LnvAtomicU32                     held;          /* seeks that got that far */
    LnvAtomicU32                     let_through;   /* so many of them may go on while hold_seeks is 1 */
    int64_t                          seek_ns;       /* every seek takes at least that long */
} TpFaults_;

static TpFaults_ g_tp_faults_;

static LnvResult tp_fault_read_(LnvMediaAudioDecoder *dec, void *pcm, uint32_t max_frames, uint32_t *out_read)
{
    if (g_tp_faults_.reads_fail) {
        if (g_tp_faults_.reads_left == 0u) return LNV_ERR_IO;
        g_tp_faults_.reads_left--;
    }
    return g_tp_faults_.real->read_frames(dec, pcm, max_frames, out_read);
}

static LnvResult tp_fault_seek_(LnvMediaAudioDecoder *dec, uint64_t target, LnvMediaSeekMode mode, uint64_t *out_actual)
{
    if (target >= g_tp_faults_.total_frames) return LNV_ERR_IO;
    if (lnv_atomic_load_u32(&g_tp_faults_.hold_seeks, LNV_ORDER_ACQUIRE) != 0u) {
        uint32_t nth = lnv_atomic_fetch_add_u32(&g_tp_faults_.held, 1u, LNV_ORDER_ACQ_REL);
        while (lnv_atomic_load_u32(&g_tp_faults_.hold_seeks, LNV_ORDER_ACQUIRE) != 0u &&
               nth >= lnv_atomic_load_u32(&g_tp_faults_.let_through, LNV_ORDER_ACQUIRE)) {
            lnv_sleep_ns(1000000ULL);
        }
    } else if (g_tp_faults_.seek_ns > 0) {
        (void)lnv_atomic_fetch_add_u32(&g_tp_faults_.held, 1u, LNV_ORDER_ACQ_REL);
        lnv_sleep_ns(g_tp_faults_.seek_ns);
    }
    return g_tp_faults_.real->seek(dec, target, mode, out_actual);
}

static void tp_fault_destroy_(LnvMediaAudioDecoder *dec)
{
    dec->vtbl = g_tp_faults_.real;
    dec->vtbl->destroy(dec);
}

static const LnvMediaAudioDecoderVtbl_ K_TP_FAULT_VTBL_ = { tp_fault_read_, tp_fault_seek_, tp_fault_destroy_ };

static void tp_wrap_decoder_(TpRig_ *g, uint64_t total_frames)
{
    memset(&g_tp_faults_, 0, sizeof(g_tp_faults_));
    g_tp_faults_.real = g->src->active_decoder->vtbl;
    g_tp_faults_.total_frames = total_frames;
    g->src->active_decoder->vtbl = &K_TP_FAULT_VTBL_;
}

/* ---- End of the track ----------------------------------------------------------------------- */

/* A music player shows no video and never calls acquire_frame; ENDED must reach it all the same. */
static void test_ended_reaches_a_player_without_video(void)
{
    static TpRig_ g;
    TpDesc_ d = {0};
    d.frames = 24000u; /* 0.5 s */
    d.flags = LNV_MEDIA_PLAYER_MANUAL;
    LNV_REQUIRE(tp_open_(&g, &d));
    LNV_CHECK_OK(lnv_media_player_play(g.player));
    tp_run_(&g, 400);
    LNV_CHECK_EQ_INT(g.ev[LNV_MEDIA_EVENT_ENDED], 0);
    tp_run_(&g, 400);
    LNV_CHECK_EQ_INT(g.ev[LNV_MEDIA_EVENT_ENDED], 1);
    LNV_CHECK_EQ_INT(tp_pos_(&g).state, LNV_MEDIA_PLAYER_ENDED);
    LNV_CHECK_EQ_INT(tp_pos_(&g).content_ns, TP_MS(500));
    LNV_CHECK_NEAR(g.sound_end_ns, TP_MS(500), 0);
    tp_close_(&g);
}

/* Without an output nothing is decoded; time alone runs to the end. */
static void test_ended_without_output(void)
{
    LnvContext *ctx = NULL;
    LnvMediaSource *src = NULL;
    LnvMediaPlayer *player = NULL;
    LnvMediaPlayerDesc pd = lnv_media_player_desc_default();
    LnvMediaPlayerEvent ev;
    bool ended = false;
    int64_t start_ns;
    int i;
    size_t size = 0u;
    uint8_t *wav = tp_make_wav_(48000u, 960u, 1u, &size); /* 20 ms */

    LNV_REQUIRE(wav != NULL);
    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_media_source_open_memory(ctx, wav, size, NULL, &src) == LNV_OK);
    pd.flags = LNV_MEDIA_PLAYER_MANUAL;
    LNV_REQUIRE(lnv_media_player_create(ctx, &pd, &player) == LNV_OK);
    LNV_REQUIRE(lnv_media_player_open(player, src) == LNV_OK);
    start_ns = lnv_time_now_ns();
    LNV_CHECK_OK(lnv_media_player_play(player));
    for (i = 0; i < 2000 && !ended; ++i) {
        while (lnv_media_player_poll_event(player, &ev)) ended = ended || ev.type == LNV_MEDIA_EVENT_ENDED;
        lnv_sleep_ns(1000000ULL);
    }
    LNV_CHECK(ended);
    LNV_CHECK(lnv_time_now_ns() - start_ns >= TP_MS(20)); /* not before its time */
    lnv_media_player_destroy(player);
    lnv_media_source_destroy(src);
    lnv_context_destroy(ctx);
    free(wav);
}

static void test_ended_after_seek_stop_and_replay(void)
{
    static TpRig_ g;
    TpDesc_ d = {0};
    d.frames = 24000u;
    d.flags = LNV_MEDIA_PLAYER_MANUAL;
    LNV_REQUIRE(tp_open_(&g, &d));
    LNV_CHECK_OK(lnv_media_player_seek(g.player, TP_MS(200), LNV_MEDIA_SEEK_EXACT));
    LNV_CHECK_OK(lnv_media_player_play(g.player));
    tp_run_(&g, 600);
    LNV_CHECK_EQ_INT(g.ev[LNV_MEDIA_EVENT_ENDED], 1); /* seek, then play to the end */

    LNV_CHECK_OK(lnv_media_player_play(g.player));
    tp_run_(&g, 250);
    LNV_CHECK_EQ_INT(g.ev[LNV_MEDIA_EVENT_ENDED], 1);
    LNV_CHECK_NEAR(tp_pos_(&g).content_ns, TP_MS(240), TP_MS(11));
    tp_run_(&g, 400);
    LNV_CHECK_EQ_INT(g.ev[LNV_MEDIA_EVENT_ENDED], 2); /* replay from ENDED */

    LNV_CHECK_OK(lnv_media_player_stop(g.player));
    LNV_CHECK_OK(lnv_media_player_play(g.player));
    tp_run_(&g, 700);
    LNV_CHECK_EQ_INT(g.ev[LNV_MEDIA_EVENT_ENDED], 3); /* stop, then play */
    tp_close_(&g);
}

/* Dragging the slider back after the end leaves the player paused: nothing may be heard before play(). */
static void test_seek_after_end_stays_silent(void)
{
    static TpRig_ g;
    TpDesc_ d = {0};
    d.frames = 24000u;
    d.flags = LNV_MEDIA_PLAYER_MANUAL;
    LNV_REQUIRE(tp_open_(&g, &d));
    LNV_CHECK_OK(lnv_media_player_play(g.player));
    tp_run_(&g, 700);
    LNV_CHECK_EQ_INT(g.ev[LNV_MEDIA_EVENT_ENDED], 1);

    g.peak = 0.0f;
    LNV_CHECK_OK(lnv_media_player_seek(g.player, TP_MS(100), LNV_MEDIA_SEEK_EXACT));
    tp_run_(&g, 500);
    LNV_CHECK(g.peak == 0.0f);
    LNV_CHECK_EQ_INT(tp_pos_(&g).state, LNV_MEDIA_PLAYER_PAUSED);
    LNV_CHECK_EQ_INT(tp_pos_(&g).content_ns, TP_MS(100));
    LNV_CHECK_EQ_INT(g.ev[LNV_MEDIA_EVENT_SEEK_COMPLETED], 1);

    LNV_CHECK_OK(lnv_media_player_play(g.player));
    tp_tick_(&g);
    LNV_CHECK_EQ_INT(tp_heard_ns_(&g), TP_MS(100));
    tp_run_(&g, 600);
    LNV_CHECK_EQ_INT(g.ev[LNV_MEDIA_EVENT_ENDED], 2);
    tp_close_(&g);
}

/* Bluetooth-like 200 ms output latency: the position keeps an even pace to the end, and ENDED waits until the
   last sample has left the speaker; an application that closes the output on ENDED cuts nothing off. */
static void tp_check_end_with_latency_(bool unknown_duration)
{
    static TpRig_ g;
    TpDesc_ d = {0};
    int64_t prev = 0;
    int t;
    d.frames = 48000u;
    d.div = 2u;
    d.flags = LNV_MEDIA_PLAYER_MANUAL;
    d.unknown_duration = unknown_duration;
    LNV_REQUIRE(tp_open_(&g, &d));
    lnv_audio_offline_set_sim_latency_ns_(g.out, TP_MS(200));
    LNV_CHECK_OK(lnv_media_player_play(g.player));
    for (t = 0; t < 2000 && g.ended_ns < 0; t += 20) {
        int64_t now;
        tp_run_(&g, 20);
        now = tp_pos_(&g).content_ns;
        LNV_CHECK(now >= prev);
        LNV_CHECK(now - prev <= TP_MS(40));
        prev = now;
    }
    LNV_CHECK_NEAR(prev, TP_MS(1000), 0);
    LNV_CHECK_EQ_INT(g.sound_end_ns, TP_MS(1000));
    LNV_CHECK(g.ended_ns >= g.sound_end_ns + TP_MS(200));
    LNV_CHECK(g.ended_ns <= g.sound_end_ns + TP_MS(240));
    tp_close_(&g);
}

static void test_ended_waits_for_the_speaker(void)
{
    tp_check_end_with_latency_(false);
}

static void test_ended_waits_for_the_speaker_unknown_duration(void)
{
    tp_check_end_with_latency_(true);
}

/* "Forward 10 s" close to the end is the end of the track, also with a decoder that cannot go there. */
static void test_skip_past_the_end(void)
{
    static TpRig_ g;
    TpDesc_ d = {0};
    d.frames = 48000u;
    d.div = 2u;
    d.flags = LNV_MEDIA_PLAYER_MANUAL;
    LNV_REQUIRE(tp_open_(&g, &d));
    tp_wrap_decoder_(&g, 48000u);
    LNV_CHECK_OK(lnv_media_player_play(g.player));
    tp_run_(&g, 300);
    LNV_CHECK_OK(lnv_media_player_seek(g.player, tp_pos_(&g).content_ns + TP_MS(10000), LNV_MEDIA_SEEK_EXACT));
    LNV_CHECK_EQ_INT(tp_pos_(&g).content_ns, TP_MS(1000));
    tp_check_silence_(&g, 100);
    LNV_CHECK_EQ_INT(g.ev[LNV_MEDIA_EVENT_ERROR], 0);
    LNV_CHECK_EQ_INT(g.ev[LNV_MEDIA_EVENT_SEEK_COMPLETED], 1);
    LNV_CHECK_EQ_INT(g.ev[LNV_MEDIA_EVENT_ENDED], 1);
    LNV_CHECK_EQ_INT(tp_pos_(&g).state, LNV_MEDIA_PLAYER_ENDED);
    LNV_CHECK_EQ_INT(tp_pos_(&g).content_ns, TP_MS(1000));

    LNV_CHECK_OK(lnv_media_player_play(g.player));
    tp_run_(&g, 300);
    LNV_CHECK(g.peak > 0.0f);
    LNV_CHECK_EQ_INT(tp_pos_(&g).state, LNV_MEDIA_PLAYER_PLAYING);
    tp_close_(&g);
}

/* ---- Loop ----------------------------------------------------------------------------------- */

/* Rounds of a 0.5 s track come out as one unbroken signal, no frame missing, doubled or silent, although the
   device plays 200 ms behind; the position belongs to the round being heard, not to the one being decoded. */
static void test_audio_loop_is_sample_exact(void)
{
    static TpRig_ g;
    TpDesc_ d = {0};
    const int64_t behind = 9600; /* frames of latency */
    uint32_t gen0;
    int64_t out = 0;             /* frames that left the mixer */
    uint32_t wrong = 0u;
    int t;
    d.frames = 24000u;
    d.flags = LNV_MEDIA_PLAYER_MANUAL | LNV_MEDIA_PLAYER_LOOP;
    LNV_REQUIRE(tp_open_(&g, &d));
    lnv_audio_offline_set_sim_latency_ns_(g.out, TP_MS(200));
    gen0 = tp_pos_(&g).generation;
    LNV_CHECK_OK(lnv_media_player_play(g.player));
    for (t = 0; t < 2000; t += 10) {
        LnvMediaPosition pos;
        uint32_t i;
        tp_tick_(&g);
        for (i = 0u; i < 480u; ++i, ++out) {
            if (tp_frame_of_(&g, g.block[i * 2u]) != out % 24000) wrong++;
        }
        pos = tp_pos_(&g);
        if (out <= behind) continue;
        LNV_CHECK_NEAR(pos.content_ns, (out - behind) % 24000 * 1000000LL / 48, 1000);
        LNV_CHECK_EQ_INT(pos.generation, gen0 + (uint32_t)((out - behind) / 24000));
    }
    LNV_CHECK_EQ_INT(wrong, 0u);
    LNV_CHECK_EQ_INT(g.ev[LNV_MEDIA_EVENT_ENDED], 0);
    LNV_CHECK_EQ_INT(g.ev[LNV_MEDIA_EVENT_SEEK_COMPLETED], 0);

    /* A skip past the end starts the next round. */
    LNV_CHECK_OK(lnv_media_player_seek(g.player, TP_MS(9000), LNV_MEDIA_SEEK_EXACT));
    tp_run_(&g, 100);
    LNV_CHECK_EQ_INT(tp_pos_(&g).state, LNV_MEDIA_PLAYER_PLAYING);
    LNV_CHECK(tp_heard_ns_(&g) >= 0 && tp_heard_ns_(&g) < TP_MS(100));
    tp_close_(&g);
}

/* A stream that cannot go back to the start plays once and ends. */
static void test_loop_of_an_unseekable_stream_ends(void)
{
    static TpRig_ g;
    TpDesc_ d = {0};
    d.frames = 24000u;
    d.flags = LNV_MEDIA_PLAYER_MANUAL | LNV_MEDIA_PLAYER_LOOP;
    d.unseekable = true;
    LNV_REQUIRE(tp_open_(&g, &d));
    LNV_CHECK_OK(lnv_media_player_play(g.player));
    tp_run_(&g, 800);
    LNV_CHECK_EQ_INT(g.ev[LNV_MEDIA_EVENT_ENDED], 1);
    LNV_CHECK_EQ_INT(g.ev[LNV_MEDIA_EVENT_ERROR], 0);
    tp_close_(&g);
}

/* The slider dragged to the very end, on a device with another rate: the few samples that are left still end. */
static void test_ended_after_a_seek_to_the_last_samples(void)
{
    static const uint32_t left[] = {1u, 8u, 44u, 200u};
    static TpRig_ g;
    uint32_t i;
    for (i = 0u; i < sizeof(left) / sizeof(left[0]); ++i) {
        TpDesc_ d = {0};
        d.rate = 44100u;
        d.out_rate = 48000u;
        d.frames = 44100u;
        d.div = 2u;
        d.flags = LNV_MEDIA_PLAYER_MANUAL;
        LNV_REQUIRE(tp_open_(&g, &d));
        LNV_CHECK_OK(lnv_media_player_play(g.player));
        tp_run_(&g, 100);
        LNV_CHECK_OK(lnv_media_player_seek(g.player, (int64_t)(44100u - left[i]) * 1000000000LL / 44100LL,
                                           LNV_MEDIA_SEEK_EXACT));
        tp_run_(&g, 200);
        LNV_CHECK_EQ_INT(g.ev[LNV_MEDIA_EVENT_ENDED], 1);
        LNV_CHECK_EQ_INT(tp_pos_(&g).state, LNV_MEDIA_PLAYER_ENDED);
        tp_close_(&g);
    }
}

/* An ENDED that was not polled yet is taken back when the application plays on: read late, it would make a
   playlist skip a song. */
static void test_ended_is_not_reported_late(void)
{
    static TpRig_ g;
    TpDesc_ d = {0};
    int turn;
    d.frames = 4800u;
    d.flags = LNV_MEDIA_PLAYER_MANUAL;
    LNV_REQUIRE(tp_open_(&g, &d));
    for (turn = 0; turn < 4; ++turn) {
        int i;
        LNV_CHECK_OK(lnv_media_player_play(g.player));
        for (i = 0; i < 50 && tp_pos_(&g).state != LNV_MEDIA_PLAYER_ENDED; ++i) {
            LNV_CHECK_OK(lnv_media_player_step_manual(g.player, 0u, UINT32_MAX));
            LNV_CHECK_OK(lnv_audio_output_render_offline(g.out, g.block, 480u));
        }
        LNV_CHECK_EQ_INT(tp_pos_(&g).state, LNV_MEDIA_PLAYER_ENDED);
        if (turn == 0) {
            LNV_CHECK_OK(lnv_media_player_seek(g.player, 0, LNV_MEDIA_SEEK_EXACT));
        } else if (turn == 1) {
            LNV_CHECK_OK(lnv_media_player_play(g.player));
        } else if (turn == 2) {
            LNV_CHECK_OK(lnv_media_player_stop(g.player));
        } else {
            lnv_media_player_close(g.player);
            LNV_CHECK_OK(lnv_media_player_open(g.player, g.src));
        }
        tp_drain_(&g);
        LNV_CHECK_EQ_INT(g.ev[LNV_MEDIA_EVENT_ENDED], 0);
    }
    tp_close_(&g);
}

/* The same end with the device still full of older sound: ENDED waits for the device, not only for the stream. */
static void test_ended_after_a_late_seek_waits_for_the_speaker(void)
{
    static TpRig_ g;
    TpDesc_ d = {0};
    d.frames = 48000u;
    d.div = 2u;
    d.flags = LNV_MEDIA_PLAYER_MANUAL;
    LNV_REQUIRE(tp_open_(&g, &d));
    lnv_audio_offline_set_sim_latency_ns_(g.out, TP_MS(200));
    LNV_CHECK_OK(lnv_media_player_play(g.player));
    tp_run_(&g, 500);
    LNV_CHECK_OK(lnv_media_player_seek(g.player, TP_MS(950), LNV_MEDIA_SEEK_EXACT));
    tp_run_(&g, 500);
    LNV_CHECK_EQ_INT(g.ev[LNV_MEDIA_EVENT_ENDED], 1);
    LNV_CHECK(g.ended_ns >= g.sound_end_ns + TP_MS(200));
    LNV_CHECK(g.ended_ns <= g.sound_end_ns + TP_MS(240));
    tp_close_(&g);
}

/* A seek behind the end of a track of unknown length: nothing comes from there, so it is over. */
static void test_ended_after_a_seek_behind_an_unknown_end(void)
{
    static TpRig_ g;
    TpDesc_ d = {0};
    d.frames = 24000u;
    d.flags = LNV_MEDIA_PLAYER_MANUAL;
    d.unknown_duration = true;
    LNV_REQUIRE(tp_open_(&g, &d));
    LNV_CHECK_OK(lnv_media_player_play(g.player));
    tp_run_(&g, 100);
    LNV_CHECK_OK(lnv_media_player_seek(g.player, TP_MS(900), LNV_MEDIA_SEEK_EXACT));
    tp_run_(&g, 100);
    LNV_CHECK_EQ_INT(g.ev[LNV_MEDIA_EVENT_ENDED], 1);
    tp_close_(&g);

    /* With the sound track off nothing says when it is over, and at once is wrong. */
    LNV_REQUIRE(tp_open_(&g, &d));
    LNV_CHECK_OK(lnv_media_player_play(g.player));
    LNV_CHECK_OK(lnv_media_player_select_audio_track(g.player, UINT32_MAX));
    tp_run_(&g, 100);
    LNV_CHECK_EQ_INT(g.ev[LNV_MEDIA_EVENT_ENDED], 0);
    tp_close_(&g);
}

/* A file may play longer than it declares. A progress bar still must not leave its range. */
static void test_position_stays_within_the_declared_duration(void)
{
    static TpRig_ g;
    TpDesc_ d = {0};
    int i;
    d.frames = 48000u;
    d.div = 2u;
    d.flags = LNV_MEDIA_PLAYER_MANUAL;
    LNV_REQUIRE(tp_open_(&g, &d));
    lnv_media_player_close(g.player);
    g.src->track.duration_ns = TP_MS(500);
    LNV_REQUIRE(lnv_media_player_open(g.player, g.src) == LNV_OK);
    LNV_CHECK_OK(lnv_media_player_play(g.player));
    for (i = 0; i < 120; ++i) {
        tp_tick_(&g);
        LNV_CHECK(tp_pos_(&g).content_ns <= TP_MS(500));
    }
    LNV_CHECK_EQ_INT(g.sound_end_ns, TP_MS(1000));
    LNV_CHECK_EQ_INT(g.ev[LNV_MEDIA_EVENT_ENDED], 1);
    tp_close_(&g);
}

/* Lyrics are asked for the moment the next picture is shown. That must not start the next round early. */
static void test_a_question_about_later_changes_nothing(void)
{
    static const char SRT[] = "1\n00:00:00,000 --> 00:00:00,300\nx\n\n";
    static TpRig_ g;
    TpDesc_ d = {0};
    LnvMediaSubtitleTrack *track = NULL;
    LnvMediaSubtitleCue cue;
    LnvMediaPosition before, after;
    uint32_t n = 0u;
    d.frames = 48000u;
    d.div = 2u;
    d.flags = LNV_MEDIA_PLAYER_MANUAL | LNV_MEDIA_PLAYER_LOOP;
    LNV_REQUIRE(tp_open_(&g, &d));
    LNV_REQUIRE(lnv_media_subtitle_open_memory(g.ctx, SRT, sizeof(SRT) - 1u, LNV_MEDIA_SUBTITLE_SRT, &track) == LNV_OK);
    LNV_CHECK_OK(lnv_media_player_set_subtitle_track(g.player, track));
    LNV_CHECK_OK(lnv_media_player_play(g.player));
    tp_run_(&g, 900);
    before = tp_pos_(&g);
    LNV_CHECK_OK(lnv_media_player_active_subtitles(g.player, before.host_time_ns, &cue, 1u, &n));
    LNV_CHECK_EQ_INT(n, 0);
    LNV_CHECK_OK(lnv_media_player_active_subtitles(g.player, before.host_time_ns + TP_MS(200), &cue, 1u, &n));
    LNV_CHECK_EQ_INT(n, 1); /* 0.1 s into the next round */
    after = tp_pos_(&g);
    LNV_CHECK_EQ_INT(after.content_ns, before.content_ns);
    LNV_CHECK_EQ_INT(after.generation, before.generation);
    LNV_CHECK_OK(lnv_media_player_set_subtitle_track(g.player, NULL));
    lnv_media_subtitle_destroy(track);
    tp_close_(&g);
}

/* A pause shorter than the output latency: the position never goes back, and never runs ahead of the sound. */
static void test_position_over_a_short_pause(void)
{
    static TpRig_ g;
    TpDesc_ d = {0};
    int64_t prev;
    int t;
    d.frames = 48000u * 4u;
    d.div = 8u;
    d.flags = LNV_MEDIA_PLAYER_MANUAL;
    LNV_REQUIRE(tp_open_(&g, &d));
    lnv_audio_offline_set_sim_latency_ns_(g.out, TP_MS(200));
    LNV_CHECK_OK(lnv_media_player_play(g.player));
    tp_run_(&g, 1000);
    LNV_CHECK_OK(lnv_media_player_pause(g.player));
    tp_run_(&g, 60);
    prev = tp_pos_(&g).content_ns;
    LNV_CHECK_OK(lnv_media_player_play(g.player));
    for (t = 0; t < 500; t += 10) {
        int64_t now;
        tp_run_(&g, 10);
        now = tp_pos_(&g).content_ns;
        LNV_CHECK(now >= prev);
        LNV_CHECK(now <= g.out_ns - TP_MS(200) + TP_MS(11));
        prev = now;
    }
    LNV_CHECK_NEAR(prev, g.out_ns - TP_MS(260), TP_MS(11));
    tp_close_(&g);
}

/* The device still plays what it has after pause(). The position goes with it and does not jump on play(). */
static void test_position_over_a_long_pause(void)
{
    static TpRig_ g;
    TpDesc_ d = {0};
    int64_t prev;
    int t;
    d.frames = 48000u * 4u;
    d.div = 8u;
    d.flags = LNV_MEDIA_PLAYER_MANUAL;
    LNV_REQUIRE(tp_open_(&g, &d));
    lnv_audio_offline_set_sim_latency_ns_(g.out, TP_MS(200));
    LNV_CHECK_OK(lnv_media_player_play(g.player));
    tp_run_(&g, 1000);
    prev = tp_pos_(&g).content_ns;
    LNV_CHECK_NEAR(prev, TP_MS(800), TP_MS(11));
    LNV_CHECK_OK(lnv_media_player_pause(g.player));
    for (t = 0; t < 800; t += 10) {
        int64_t now;
        if (t == 400) {
            LNV_CHECK_NEAR(prev, TP_MS(1000), TP_MS(11)); /* all that was heard */
            LNV_CHECK_OK(lnv_media_player_play(g.player));
        }
        tp_run_(&g, 10);
        now = tp_pos_(&g).content_ns;
        LNV_CHECK(now >= prev && now <= prev + TP_MS(21));
        prev = now;
    }
    LNV_CHECK_NEAR(prev, TP_MS(1200), TP_MS(11));

    /* A seek while paused counts at once. */
    LNV_CHECK_OK(lnv_media_player_pause(g.player));
    LNV_CHECK_OK(lnv_media_player_seek(g.player, TP_MS(3000), LNV_MEDIA_SEEK_EXACT));
    for (t = 0; t < 300; t += 10) {
        LNV_CHECK_EQ_INT(tp_pos_(&g).content_ns, TP_MS(3000));
        tp_run_(&g, 10);
    }
    tp_close_(&g);
}

/* The worker is done with a seek, but nobody has called the player since: the target counts, not the time. */
static void test_position_after_an_unattended_seek(void)
{
    static TpRig_ g;
    TpDesc_ d = {0};
    LnvMediaPlayerEvent ev;
    int64_t paused_ns = -1;
    d.frames = 48000u * 4u;
    d.div = 8u;
    LNV_REQUIRE(tp_open_(&g, &d));
    LNV_CHECK_OK(lnv_media_player_play(g.player));
    LNV_CHECK_OK(lnv_media_player_seek(g.player, TP_MS(3000), LNV_MEDIA_SEEK_EXACT));
    lnv_sleep_ns(100000000ULL);
    tp_drain_(&g); /* sees to the pending reset */
    LNV_CHECK_OK(lnv_media_player_seek(g.player, TP_MS(2000), LNV_MEDIA_SEEK_EXACT));
    lnv_sleep_ns(100000000ULL);
    LNV_CHECK_OK(lnv_media_player_pause(g.player));
    while (lnv_media_player_poll_event(g.player, &ev)) {
        if (ev.type == LNV_MEDIA_EVENT_STATE_CHANGED && ev.state == LNV_MEDIA_PLAYER_PAUSED) paused_ns = ev.position_ns;
    }
    LNV_CHECK_EQ_INT(paused_ns, TP_MS(2000));
    LNV_CHECK_EQ_INT(tp_pos_(&g).content_ns, TP_MS(2000));
    tp_close_(&g);
}

/* Between the reset of a stream that had ended and the next block it is not over yet. */
static void test_seek_near_the_end_after_the_end(void)
{
    static TpRig_ g;
    TpDesc_ d = {0};
    d.frames = 48000u;
    d.div = 2u;
    d.flags = LNV_MEDIA_PLAYER_MANUAL;
    LNV_REQUIRE(tp_open_(&g, &d));
    LNV_CHECK_OK(lnv_media_player_play(g.player));
    tp_run_(&g, 1200);
    LNV_CHECK_EQ_INT(g.ev[LNV_MEDIA_EVENT_ENDED], 1);
    LNV_CHECK_OK(lnv_media_player_seek(g.player, TP_MS(950), LNV_MEDIA_SEEK_EXACT));
    LNV_CHECK_OK(lnv_media_player_play(g.player));
    LNV_CHECK_OK(lnv_media_player_step_manual(g.player, 0u, UINT32_MAX));
    LNV_CHECK_EQ_INT(tp_pos_(&g).state, LNV_MEDIA_PLAYER_PLAYING);
    g.peak = 0.0f;
    tp_run_(&g, 40);
    LNV_CHECK(g.peak > 0.0f);
    LNV_CHECK_EQ_INT(g.ev[LNV_MEDIA_EVENT_ENDED], 1);
    tp_run_(&g, 100);
    LNV_CHECK_EQ_INT(g.ev[LNV_MEDIA_EVENT_ENDED], 2);
    tp_close_(&g);
}

/* ---- Errors --------------------------------------------------------------------------------- */

/* The error of a file belongs to that file. */
static void test_open_forgets_the_old_error(void)
{
    static TpRig_ g;
    TpDesc_ d = {0};
    LnvMediaPlayerEvent ev;
    int i;
    d.frames = 48000u;
    d.div = 2u;
    d.flags = LNV_MEDIA_PLAYER_MANUAL;
    LNV_REQUIRE(tp_open_(&g, &d));
    tp_wrap_decoder_(&g, 48000u);
    g_tp_faults_.reads_fail = true;
    LNV_CHECK_OK(lnv_media_player_play(g.player));
    for (i = 0; i < 10; ++i) (void)lnv_media_player_step_manual(g.player, 0u, UINT32_MAX);
    LNV_CHECK_EQ_INT(tp_pos_(&g).state, LNV_MEDIA_PLAYER_ERROR);
    lnv_media_player_close(g.player);
    LNV_CHECK_OK(lnv_media_player_open(g.player, g.src));
    while (lnv_media_player_poll_event(g.player, &ev)) LNV_CHECK(ev.type != LNV_MEDIA_EVENT_ERROR);
    tp_close_(&g);
}

/* A stick pulled out while playing: one ERROR event, silence, and calls that say what still works. */
static void test_decode_error_is_reported_once(void)
{
    static TpRig_ g;
    TpDesc_ d = {0};
    d.frames = 48000u * 2u;
    d.div = 4u;
    d.flags = LNV_MEDIA_PLAYER_MANUAL;
    LNV_REQUIRE(tp_open_(&g, &d));
    tp_wrap_decoder_(&g, 48000u * 2u);
    g_tp_faults_.reads_fail = true;
    g_tp_faults_.reads_left = 20u;
    LNV_CHECK_OK(lnv_media_player_play(g.player));
    tp_run_(&g, 1500);
    LNV_CHECK_EQ_INT(g.ev[LNV_MEDIA_EVENT_ERROR], 1);
    LNV_CHECK_EQ_INT(tp_pos_(&g).state, LNV_MEDIA_PLAYER_ERROR);
    g.peak = 0.0f;
    tp_run_(&g, 100);
    LNV_CHECK(g.peak == 0.0f);

    /* seek() must not promise a recovery that play() then refuses. */
    g_tp_faults_.reads_fail = false;
    LNV_CHECK_EQ_INT(lnv_media_player_seek(g.player, 0, LNV_MEDIA_SEEK_EXACT), LNV_ERR_PRECONDITION);
    LNV_CHECK_EQ_INT(lnv_media_player_play(g.player), LNV_ERR_PRECONDITION);
    tp_run_(&g, 100);
    LNV_CHECK_EQ_INT(g.ev[LNV_MEDIA_EVENT_SEEK_COMPLETED], 0);

    /* stop() starts over; with the medium back in place the track plays again. */
    LNV_CHECK_OK(lnv_media_player_stop(g.player));
    LNV_CHECK_OK(lnv_media_player_play(g.player));
    tp_run_(&g, 100);
    LNV_CHECK(g.peak > 0.0f);
    LNV_CHECK_EQ_INT(g.ev[LNV_MEDIA_EVENT_ERROR], 1);
    tp_close_(&g);
}

/* When the track cannot be opened again there is nothing to play, and play() says so. */
static void test_play_without_any_decoder(void)
{
    static TpRig_ g;
    TpDesc_ d = {0};
    LnvMediaCodec codec;
    d.frames = 48000u;
    d.flags = LNV_MEDIA_PLAYER_MANUAL;
    LNV_REQUIRE(tp_open_(&g, &d));
    LNV_CHECK_OK(lnv_media_player_play(g.player));
    tp_run_(&g, 100);
    codec = g.src->track.codec;
    g.src->track.codec = LNV_MEDIA_CODEC_UNKNOWN;
    LNV_CHECK(lnv_media_player_select_audio_track(g.player, 0u) != LNV_OK);
    LNV_CHECK_EQ_INT(tp_pos_(&g).state, LNV_MEDIA_PLAYER_ERROR);
    LNV_CHECK_OK(lnv_media_player_stop(g.player));
    LNV_CHECK_EQ_INT(lnv_media_player_play(g.player), LNV_ERR_UNSUPPORTED);
    g.src->track.codec = codec;
    LNV_CHECK_OK(lnv_media_player_select_audio_track(g.player, 0u));
    LNV_CHECK_OK(lnv_media_player_play(g.player));
    tp_run_(&g, 100);
    LNV_CHECK_NEAR(tp_pos_(&g).content_ns, TP_MS(100), TP_MS(11));
    tp_close_(&g);
}

/* ---- Background worker ---------------------------------------------------------------------- */

/* A turn of the worker must fill the whole stream buffer: one 2048-frame chunk per 10 ms wait is less than
   192 kHz needs. Filling the empty buffer after open() shows it: chunk by chunk it takes 32 waits. */
static void test_worker_fills_the_buffer_in_one_turn(void)
{
    static TpRig_ g;
    TpDesc_ d = {0};
    int i;
    d.rate = 192000u;
    d.frames = 192000u * 2u;
    d.div = 16u;
    LNV_REQUIRE(tp_open_(&g, &d));
    /* The decoder has read ahead by the 65536-frame buffer when more than that has left the reader. */
    for (i = 0; i < 5000 && lnv_atomic_load_u32(&g.mem.reached, LNV_ORDER_ACQUIRE) < 65536u * 4u; ++i) {
        lnv_sleep_ns(1000000ULL);
    }
    lnv_media_player_close(g.player); /* joins the worker; the counters are ours again */
    LNV_CHECK(g.mem.pos >= 65536u * 4u);
    /* A wait of 10 ms after every 2048 frames makes 31. */
    LNV_CHECK(g.mem.slow_gaps < 20u);
    tp_close_(&g);
}

/* Switching tracks stops the worker, but the source stays in use: `cancel` is only for shutting down. */
static void test_track_change_does_not_cancel_the_reader(void)
{
    static TpRig_ g;
    TpDesc_ d = {0};
    d.frames = 48000u;
    d.div = 2u;
    LNV_REQUIRE(tp_open_(&g, &d));
    LNV_CHECK_OK(lnv_media_player_select_audio_track(g.player, UINT32_MAX));
    LNV_CHECK_OK(lnv_media_player_select_audio_track(g.player, 0u));
    LNV_CHECK_EQ_INT(g.mem.cancels, 0u);
    lnv_media_player_close(g.player);
    LNV_CHECK_EQ_INT(g.mem.cancels, 1u);
    tp_close_(&g);
}

static int64_t tp_cpu_ns_(void)
{
#if defined(_WIN32)
    FILETIME created, ended, kernel, user;
    ULARGE_INTEGER k, u;
    if (!GetProcessTimes(GetCurrentProcess(), &created, &ended, &kernel, &user)) return 0;
    k.LowPart = kernel.dwLowDateTime;
    k.HighPart = kernel.dwHighDateTime;
    u.LowPart = user.dwLowDateTime;
    u.HighPart = user.dwHighDateTime;
    return (int64_t)(k.QuadPart + u.QuadPart) * 100;
#else
    struct timespec t;
    if (clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &t) != 0) return 0;
    return (int64_t)t.tv_sec * 1000000000LL + (int64_t)t.tv_nsec;
#endif
}

/* A request the worker may not or need not carry out yet must not keep it busy. */
static void test_worker_sleeps_while_a_seek_waits(void)
{
    static TpRig_ g;
    TpDesc_ d = {0};
    int64_t cpu;
    int i;
    d.frames = 48000u * 10u;
    d.div = 16u;

    /* After an error a change of track asks for a seek that nobody carries out. */
    LNV_REQUIRE(tp_open_(&g, &d));
    LNV_CHECK_OK(lnv_media_player_on_device_lost(g.player)); /* the worker stops; its decoder can be wrapped */
    tp_wrap_decoder_(&g, 48000u * 10u);
    g_tp_faults_.reads_fail = true;
    LNV_CHECK_OK(lnv_media_player_on_device_restored(g.player));
    /* The buffer may be full from before; it empties only while the output runs. */
    for (i = 0; i < 200 && tp_pos_(&g).state != LNV_MEDIA_PLAYER_ERROR; ++i) {
        tp_run_(&g, 10);
        lnv_sleep_ns(1000000ULL);
    }
    LNV_CHECK_EQ_INT(tp_pos_(&g).state, LNV_MEDIA_PLAYER_ERROR);
    LNV_CHECK_OK(lnv_media_player_select_audio_track(g.player, 0u));
    cpu = tp_cpu_ns_();
    lnv_sleep_ns(300000000ULL);
    LNV_CHECK(tp_cpu_ns_() - cpu < TP_MS(150));
    tp_close_(&g);

    /* Dragging: most requests wait for the throttle. */
    LNV_REQUIRE(tp_open_(&g, &d));
    LNV_CHECK_OK(lnv_media_player_play(g.player));
    cpu = tp_cpu_ns_();
    for (i = 0; i < 30; ++i) {
        LNV_CHECK_OK(lnv_media_player_seek(g.player, TP_MS(100 * i), LNV_MEDIA_SEEK_SCRUB));
        lnv_sleep_ns(10000000ULL);
        (void)tp_pos_(&g);
    }
    LNV_CHECK(tp_cpu_ns_() - cpu < TP_MS(150));
    tp_close_(&g);
}

/* The last of several seeks counts, also when the decoder is on its way to the first. */
static void test_the_newest_seek_wins(void)
{
    static TpRig_ g;
    TpDesc_ d = {0};
    int i;
    d.frames = 48000u;
    d.div = 2u;
    LNV_REQUIRE(tp_open_(&g, &d));
    LNV_CHECK_OK(lnv_media_player_on_device_lost(g.player));
    tp_wrap_decoder_(&g, 48000u);
    LNV_CHECK_OK(lnv_media_player_on_device_restored(g.player));
    lnv_atomic_store_u32(&g_tp_faults_.hold_seeks, 1u, LNV_ORDER_RELEASE);
    LNV_CHECK_OK(lnv_media_player_seek(g.player, TP_MS(700), LNV_MEDIA_SEEK_EXACT));
    for (i = 0; i < 2000 && lnv_atomic_load_u32(&g_tp_faults_.held, LNV_ORDER_ACQUIRE) == 0u; ++i) {
        lnv_sleep_ns(1000000ULL);
    }
    LNV_CHECK_OK(lnv_media_player_seek(g.player, TP_MS(100), LNV_MEDIA_SEEK_EXACT));
    LNV_CHECK_EQ_INT(tp_pos_(&g).content_ns, TP_MS(100));
    /* The first one is done, the second one is on its way. */
    lnv_atomic_store_u32(&g_tp_faults_.let_through, 1u, LNV_ORDER_RELEASE);
    for (i = 0; i < 2000 && lnv_atomic_load_u32(&g_tp_faults_.held, LNV_ORDER_ACQUIRE) < 2u; ++i) {
        lnv_sleep_ns(1000000ULL);
    }
    LNV_CHECK_EQ_INT(tp_pos_(&g).content_ns, TP_MS(100));
    lnv_atomic_store_u32(&g_tp_faults_.hold_seeks, 0u, LNV_ORDER_RELEASE);
    for (i = 0; i < 2000 && g.ev[LNV_MEDIA_EVENT_SEEK_COMPLETED] < 2u; ++i) {
        LNV_CHECK_EQ_INT(tp_pos_(&g).content_ns, TP_MS(100));
        tp_drain_(&g);
        lnv_sleep_ns(100000ULL);
    }
    LNV_CHECK_EQ_INT(g.ev[LNV_MEDIA_EVENT_SEEK_COMPLETED], 2);
    LNV_CHECK_EQ_INT(tp_pos_(&g).content_ns, TP_MS(100));
    tp_close_(&g);
}

/* The decoder may take long to get to the target. Meanwhile the old sound runs out, but nothing has ended. */
static void test_position_during_a_slow_seek(void)
{
    static TpRig_ g;
    TpDesc_ d = {0};
    int i;
    d.frames = 48000u;
    d.div = 2u;
    LNV_REQUIRE(tp_open_(&g, &d));
    LNV_CHECK_OK(lnv_media_player_on_device_lost(g.player));
    tp_wrap_decoder_(&g, 48000u);
    LNV_CHECK_OK(lnv_media_player_on_device_restored(g.player));
    LNV_CHECK_OK(lnv_media_player_play(g.player));
    for (i = 0; i < 3000 && tp_pos_(&g).content_ns < TP_MS(850); ++i) {
        tp_tick_(&g);
        lnv_sleep_ns(1000000ULL);
    }
    LNV_REQUIRE(tp_pos_(&g).content_ns >= TP_MS(850));
    LNV_REQUIRE(tp_pos_(&g).state == LNV_MEDIA_PLAYER_PLAYING);

    lnv_atomic_store_u32(&g_tp_faults_.held, 0u, LNV_ORDER_RELEASE);
    lnv_atomic_store_u32(&g_tp_faults_.hold_seeks, 1u, LNV_ORDER_RELEASE);
    LNV_CHECK_OK(lnv_media_player_seek(g.player, TP_MS(200), LNV_MEDIA_SEEK_EXACT));
    for (i = 0; i < 2000 && lnv_atomic_load_u32(&g_tp_faults_.held, LNV_ORDER_ACQUIRE) == 0u; ++i) {
        lnv_sleep_ns(1000000ULL);
    }
    LNV_CHECK_EQ_INT(lnv_atomic_load_u32(&g_tp_faults_.held, LNV_ORDER_ACQUIRE), 1);
    for (i = 0; i < 50; ++i) {
        tp_tick_(&g);
        LNV_CHECK_EQ_INT(tp_pos_(&g).content_ns, TP_MS(200));
        LNV_CHECK(tp_pos_(&g).playback_rate == 0.0f);
    }
    LNV_CHECK_EQ_INT(g.ev[LNV_MEDIA_EVENT_ENDED], 0);
    lnv_atomic_store_u32(&g_tp_faults_.hold_seeks, 0u, LNV_ORDER_RELEASE);

    for (i = 0; i < 3000 && g.ev[LNV_MEDIA_EVENT_ENDED] == 0u; ++i) {
        tp_tick_(&g);
        lnv_sleep_ns(1000000ULL);
    }
    LNV_CHECK_EQ_INT(g.ev[LNV_MEDIA_EVENT_SEEK_COMPLETED], 1);
    LNV_CHECK_EQ_INT(g.ev[LNV_MEDIA_EVENT_ENDED], 1);
    LNV_CHECK_EQ_INT(tp_pos_(&g).content_ns, TP_MS(1000));
    tp_close_(&g);
}

static LnvAudioStream tp_stream_(const TpRig_ *g)
{
    LnvAudioStream st;
    uint32_t i;
    st.id = 0u;
    for (i = 0u; i < LNV_AUDIO_MAX_STREAMS && st.id == 0u; ++i) {
        LnvAudioStreamRt_ *rt = (LnvAudioStreamRt_ *)lnv_atomic_load_ptr(&g->out->streams[i].rt_ptr, LNV_ORDER_RELAXED);
        if (g->out->streams[i].occupied && rt != NULL) st.id = rt->handle_id;
    }
    return st;
}

/* The same as media.feeder.seek_into_a_full_ring: the new sound comes in one piece. */
static void test_sound_after_a_seek_has_no_gap(void)
{
    static TpRig_ g;
    TpDesc_ d = {0};
    LnvAudioStream st;
    uint32_t room;
    int64_t t0;
    int i;
    d.frames = 48000u * 4u;
    d.div = 8u;
    LNV_REQUIRE(tp_open_(&g, &d));
    st = tp_stream_(&g);
    LNV_CHECK_OK(lnv_media_player_play(g.player));
    for (i = 0; i < 5000 && lnv_audio_stream_writable_frames(g.out, st) > 0u; ++i) lnv_sleep_ns(1000000ULL);
    LNV_CHECK_OK(lnv_media_player_seek(g.player, TP_MS(2000), LNV_MEDIA_SEEK_EXACT));
    lnv_sleep_ns(50000000ULL); /* the decoder is there; the stream waits for this thread to reset it */
    for (i = 0; i < 3; ++i) LNV_CHECK_OK(lnv_audio_output_render_offline(g.out, g.block, 480u));
    t0 = lnv_time_now_ns();
    (void)tp_pos_(&g);
    lnv_sleep_ns(10000000ULL);
    room = lnv_audio_stream_writable_frames(g.out, st);
    LNV_CHECK_OK(lnv_audio_output_render_offline(g.out, g.block, 480u));
    if (lnv_time_now_ns() - t0 < TP_MS(80)) { /* else the machine is so slow that the player has given up waiting */
        LNV_CHECK(room >= 1440u);
        for (i = 0; i < 5000 && lnv_audio_stream_writable_frames(g.out, st) > 0u; ++i) lnv_sleep_ns(1000000ULL);
        for (i = 0; i < 5; ++i) {
            LNV_CHECK_OK(lnv_audio_output_render_offline(g.out, g.block, 480u));
            LNV_CHECK_EQ_INT(tp_heard_ns_(&g), TP_MS(2000 + 10 * i));
        }
    }
    tp_close_(&g);
}

/* A file of the fixtures for TpDesc_, or false if this system cannot play it. `he_aac_unsaid`: the header does not say that
 * there is SBR; the decoder finds out. */
static bool tp_use_fixture_(TpDesc_ *d, const char *name, bool he_aac_unsaid)
{
    static const uint8_t k_config[5] = { 0x13u, 0x88u, 0x56u, 0xE5u, 0xA0u };
    char path[512];
    LnvContext *ctx = NULL;
    LnvMediaSource *src = NULL;
    LnvResult r = LNV_ERR_IO;
    size_t i;
    FILE *f;
    (void)snprintf(path, sizeof(path), "%s/%s", LNV_MEDIA_FIXTURES_DIR, name);
    f = fopen(path, "rb");
    d->rate = 44100u;
    d->file = (uint8_t *)malloc(262144u);
    d->file_size = 0u;
    if (f != NULL && d->file != NULL) d->file_size = fread(d->file, 1u, 262144u, f);
    if (f != NULL) fclose(f);
    LNV_CHECK(d->file_size > 0u && d->file_size < 262144u);
    for (i = 0u; he_aac_unsaid && i + 5u <= d->file_size; ++i) {
        if (memcmp(d->file + i, k_config, 5u) == 0) memset(d->file + i + 2u, 0, 3u);
    }
    if (d->file_size > 0u && lnv_context_create(NULL, &ctx) == LNV_OK) {
        r = lnv_media_source_open_memory(ctx, d->file, d->file_size, NULL, &src);
        if (src != NULL) lnv_media_source_destroy(src);
        lnv_context_destroy(ctx);
    }
    if (r == LNV_OK) return true;
    LNV_CHECK_EQ_INT(r, LNV_ERR_UNSUPPORTED);
    printf("  SKIP: no decoder for %s on this system\n", name);
    free(d->file);
    d->file = NULL;
    return false;
}

/* A second of mono ALAC at 44100 Hz whose sample entry says something else. What counts is in the `alac` box in it. */
static bool tp_use_wrong_alac_(TpDesc_ *d, uint32_t channels, uint32_t rate)
{
    size_t i;
    if (!tp_use_fixture_(d, "chirp_alac_44100.m4a", false)) return false;
    for (i = 0u; i + 36u <= d->file_size; ++i) {
        if (memcmp(d->file + i, "alac", 4u) != 0) continue;
        d->file[i + 21u] = (uint8_t)channels;
        d->file[i + 28u] = (uint8_t)(rate >> 8);
        d->file[i + 29u] = (uint8_t)rate;
        return true;
    }
    LNV_CHECK(false);
    return false;
}

/* KI-365. HE-AAC whose header does not say so has half as many frames there as the decoder gives. A position in the second
 * half is not behind the end. */
static void test_seek_in_a_track_with_half_the_rate(void)
{
    static TpRig_ g;
    TpDesc_ d = {0};
    size_t i;
    if (!tp_use_fixture_(&d, "chirp_heaac_44100.m4a", true)) return;
    LNV_REQUIRE(tp_open_(&g, &d));
    LNV_CHECK_OK(lnv_media_player_play(g.player));
    for (i = 0u; i < 500u && g.peak < 0.1f; ++i) {
        tp_tick_(&g);
        lnv_sleep_ns(1000000ULL);
    }
    LNV_CHECK(g.peak >= 0.1f);
    LNV_CHECK_OK(lnv_media_player_seek(g.player, TP_MS(700), LNV_MEDIA_SEEK_EXACT));
    for (i = 0u; i < 2000u && g.ev[LNV_MEDIA_EVENT_SEEK_COMPLETED] == 0u; ++i) {
        tp_drain_(&g);
        lnv_sleep_ns(1000000ULL);
        (void)tp_pos_(&g);
    }
    LNV_CHECK_EQ_U64(g.ev[LNV_MEDIA_EVENT_SEEK_COMPLETED], 1u);
    tp_tick_(&g); /* what is cut off fades out */
    g.peak = 0.0f;
    for (i = 0u; i < 500u && g.peak < 0.1f && g.ev[LNV_MEDIA_EVENT_ENDED] == 0u; ++i) {
        tp_tick_(&g);
        lnv_sleep_ns(1000000ULL);
    }
    LNV_CHECK(g.peak >= 0.1f);
    tp_close_(&g);
}

/* The way to the audio thread can be full. What did not get through is sent again. */
static void test_play_through_a_full_command_queue(void)
{
    static TpRig_ g;
    TpDesc_ d = {0};
    int i;
    d.frames = 48000u;
    d.div = 2u;
    d.flags = LNV_MEDIA_PLAYER_MANUAL;
    LNV_REQUIRE(tp_open_(&g, &d));
    LNV_CHECK_OK(lnv_media_player_step_manual(g.player, 0u, UINT32_MAX));
    for (i = 0; i < 100000 && lnv_audio_stream_set_gain(g.out, tp_stream_(&g), 1.0f) == LNV_OK; ++i) { }
    LNV_REQUIRE(i < 100000);
    LNV_CHECK_OK(lnv_media_player_play(g.player));
    tp_run_(&g, 100);
    LNV_CHECK(g.peak > 0.0f);
    LNV_CHECK_NEAR(tp_pos_(&g).content_ns, tp_heard_ns_(&g), TP_MS(11));
    tp_close_(&g);
}

/* A graphics device lost after the end of the track: play() still starts again from 0. */
static void test_device_lost_after_the_end(void)
{
    static TpRig_ g;
    TpDesc_ d = {0};
    d.frames = 9600u;
    d.flags = LNV_MEDIA_PLAYER_MANUAL;
    LNV_REQUIRE(tp_open_(&g, &d));
    LNV_CHECK_OK(lnv_media_player_play(g.player));
    tp_run_(&g, 300);
    LNV_CHECK_EQ_INT(g.ev[LNV_MEDIA_EVENT_ENDED], 1);
    LNV_CHECK_OK(lnv_media_player_on_device_lost(g.player));
    LNV_CHECK_OK(lnv_media_player_on_device_restored(g.player));
    LNV_CHECK_EQ_INT(tp_pos_(&g).state, LNV_MEDIA_PLAYER_ENDED);
    tp_run_(&g, 50);
    LNV_CHECK_EQ_INT(g.ev[LNV_MEDIA_EVENT_ENDED], 1);
    g.peak = 0.0f;
    LNV_CHECK_OK(lnv_media_player_play(g.player));
    tp_run_(&g, 100);
    LNV_CHECK(g.peak > 0.0f);
    LNV_CHECK_NEAR(tp_pos_(&g).content_ns, TP_MS(100), TP_MS(11));
    tp_close_(&g);
}

/* Headphones pulled out: the output pauses the stream by itself. play() brings the sound back. */
static void test_play_after_the_device_went_away(void)
{
    static TpRig_ g;
    TpDesc_ d = {0};
    int64_t at;
    d.frames = 48000u * 4u;
    d.div = 8u;
    d.flags = LNV_MEDIA_PLAYER_MANUAL;
    LNV_REQUIRE(tp_open_(&g, &d));
    LNV_CHECK_OK(lnv_media_player_play(g.player));
    tp_run_(&g, 500);
    lnv_audio_offline_trigger_disconnect_(g.out);
    LNV_CHECK_OK(lnv_audio_output_poll(g.out));
    tp_run_(&g, 100);
    g.peak = 0.0f;
    at = tp_pos_(&g).content_ns;
    tp_run_(&g, 300);
    LNV_CHECK(g.peak == 0.0f);
    LNV_CHECK_EQ_INT(tp_pos_(&g).content_ns, at);
    LNV_CHECK_OK(lnv_media_player_play(g.player));
    tp_run_(&g, 300);
    LNV_CHECK(g.peak > 0.0f);
    LNV_CHECK_NEAR(tp_pos_(&g).content_ns, at + TP_MS(300), TP_MS(21));
    tp_close_(&g);
}

/* The graphics device goes away while the decoder is on its way to the target of a seek. */
static void test_device_lost_during_a_seek(void)
{
    static TpRig_ g;
    TpDesc_ d = {0};
    int i;
    d.frames = 48000u * 4u;
    d.div = 8u;
    LNV_REQUIRE(tp_open_(&g, &d));
    LNV_CHECK_OK(lnv_media_player_on_device_lost(g.player));
    tp_wrap_decoder_(&g, 48000u * 4u);
    LNV_CHECK_OK(lnv_media_player_on_device_restored(g.player));
    LNV_CHECK_OK(lnv_media_player_play(g.player));
    g_tp_faults_.seek_ns = TP_MS(60);
    LNV_CHECK_OK(lnv_media_player_seek(g.player, TP_MS(3000), LNV_MEDIA_SEEK_EXACT));
    for (i = 0; i < 2000 && lnv_atomic_load_u32(&g_tp_faults_.held, LNV_ORDER_ACQUIRE) == 0u; ++i) {
        lnv_sleep_ns(1000000ULL);
    }
    LNV_CHECK_OK(lnv_media_player_on_device_lost(g.player));
    LNV_CHECK_OK(lnv_media_player_on_device_lost(g.player)); /* the event and acquire_frame both tell of it */
    LNV_CHECK_EQ_INT(tp_pos_(&g).content_ns, TP_MS(3000));
    LNV_CHECK_OK(lnv_media_player_on_device_restored(g.player));
    LNV_CHECK_EQ_INT(tp_pos_(&g).content_ns, TP_MS(3000));
    LNV_CHECK_EQ_INT(tp_pos_(&g).state, LNV_MEDIA_PLAYER_PLAYING);
    tp_close_(&g);
}

/* ---- Track and rate changes ----------------------------------------------------------------- */

/* The sound comes back where the track is, without another play(). */
static void test_audio_track_off_and_on(void)
{
    static TpRig_ g;
    TpDesc_ d = {0};
    d.frames = 48000u * 4u;
    d.div = 8u;
    d.flags = LNV_MEDIA_PLAYER_MANUAL;
    LNV_REQUIRE(tp_open_(&g, &d));
    LNV_CHECK_OK(lnv_media_player_play(g.player));
    tp_run_(&g, 1500);
    LNV_CHECK_OK(lnv_media_player_select_audio_track(g.player, UINT32_MAX));
    g.peak = 0.0f;
    tp_run_(&g, 50);
    LNV_CHECK(g.peak == 0.0f);
    LNV_CHECK_EQ_INT(tp_pos_(&g).state, LNV_MEDIA_PLAYER_PLAYING);
    LNV_CHECK(tp_pos_(&g).content_ns >= TP_MS(1480));

    LNV_CHECK_OK(lnv_media_player_select_audio_track(g.player, 0u));
    tp_run_(&g, 500);
    LNV_CHECK(g.peak > 0.0f);
    LNV_CHECK(tp_pos_(&g).content_ns >= TP_MS(1960));
    LNV_CHECK_NEAR(tp_pos_(&g).content_ns, tp_heard_ns_(&g), TP_MS(11));
    LNV_CHECK_EQ_INT(g.ev[LNV_MEDIA_EVENT_SEEK_COMPLETED], 0);
    tp_close_(&g);
}

/* A decoder that is opened again starts at the beginning of the file, where such a stream cannot go. */
static void test_tracks_of_an_unseekable_stream(void)
{
    static TpRig_ g;
    TpDesc_ d = {0};
    d.frames = 48000u * 2u;
    d.div = 4u;
    d.flags = LNV_MEDIA_PLAYER_MANUAL;
    d.unseekable = true;
    LNV_REQUIRE(tp_open_(&g, &d));
    LNV_CHECK_OK(lnv_media_player_play(g.player));
    tp_run_(&g, 300);
    LNV_CHECK_OK(lnv_media_player_select_audio_track(g.player, 0u)); /* it is playing already */
    tp_run_(&g, 100);
    LNV_CHECK_NEAR(tp_heard_ns_(&g), TP_MS(390), 0);
    LNV_CHECK_OK(lnv_media_player_select_audio_track(g.player, UINT32_MAX));
    LNV_CHECK_EQ_INT(lnv_media_player_select_audio_track(g.player, 0u), LNV_ERR_UNSUPPORTED);
    LNV_CHECK_EQ_INT(tp_pos_(&g).state, LNV_MEDIA_PLAYER_PLAYING);
    tp_close_(&g);
}

/* The reader can seek, the track cannot: a chained Ogg file, for example. */
static void test_unseekable_track_in_a_seekable_file(void)
{
    static TpRig_ g;
    TpDesc_ d = {0};
    d.frames = 9600u;
    d.flags = LNV_MEDIA_PLAYER_MANUAL | LNV_MEDIA_PLAYER_LOOP;
    LNV_REQUIRE(tp_open_(&g, &d));
    g.src->track.is_seekable = false;
    LNV_CHECK_EQ_INT(lnv_media_player_seek(g.player, TP_MS(100), LNV_MEDIA_SEEK_EXACT), LNV_ERR_UNSUPPORTED);
    LNV_CHECK_OK(lnv_media_player_play(g.player));
    tp_run_(&g, 400);
    LNV_CHECK_EQ_INT(g.ev[LNV_MEDIA_EVENT_ENDED], 1);
    LNV_CHECK_EQ_INT(g.ev[LNV_MEDIA_EVENT_ERROR], 0);
    tp_close_(&g);
}

/* 3x is played without sound. Back at 1x the position goes on from where it is and the sound joins it there. */
static void tp_check_rate_and_back_(int ms_before, bool unseekable)
{
    static TpRig_ g;
    TpDesc_ d = {0};
    int64_t fast, back;
    d.frames = 48000u * 9u;
    d.div = 16u;
    d.flags = LNV_MEDIA_PLAYER_MANUAL;
    d.unseekable = unseekable;
    LNV_REQUIRE(tp_open_(&g, &d));
    if (ms_before > 0) {
        LNV_CHECK_OK(lnv_media_player_play(g.player));
        tp_run_(&g, ms_before);
    }
    LNV_CHECK_OK(lnv_media_player_set_rate(g.player, 3.0f));
    LNV_CHECK_OK(lnv_media_player_play(g.player));
    lnv_sleep_ns(200000000ULL); /* the monotonic clock is the machine's: at least 0.6 s of the track */
    tp_check_silence_(&g, 50);
    fast = tp_pos_(&g).content_ns;
    LNV_CHECK(fast >= TP_MS(ms_before - 20 + 600));

    LNV_CHECK_OK(lnv_media_player_set_rate(g.player, 1.0f));
    back = tp_pos_(&g).content_ns;
    LNV_CHECK(back >= fast);
    tp_run_(&g, 400);
    LNV_CHECK(tp_pos_(&g).content_ns >= back + TP_MS(380));
    LNV_CHECK(tp_heard_ns_(&g) >= 0);
    LNV_CHECK_NEAR(tp_pos_(&g).content_ns, tp_heard_ns_(&g), TP_MS(11));
    LNV_CHECK_EQ_INT(g.ev[LNV_MEDIA_EVENT_AUDIO_MUTED_FOR_RATE], 2);
    LNV_CHECK_EQ_INT(g.ev[LNV_MEDIA_EVENT_SEEK_COMPLETED], 0);
    LNV_CHECK_EQ_INT(g.ev[LNV_MEDIA_EVENT_ERROR], 0);
    tp_close_(&g);
}

static void test_rate_out_of_range_before_play(void) { tp_check_rate_and_back_(0, false); }
static void test_rate_out_of_range_while_playing(void) { tp_check_rate_and_back_(500, false); }
static void test_rate_out_of_range_unseekable(void) { tp_check_rate_and_back_(500, true); }

/* The end is also found while the rate silences the track, whether or not the duration is known. */
static void test_ended_at_silent_rate(void)
{
    static TpRig_ g;
    TpDesc_ d = {0};
    int round, i;
    for (round = 0; round < 2; ++round) {
        d.frames = 4800u; /* 0.1 s: 25 ms at 4x */
        d.flags = LNV_MEDIA_PLAYER_MANUAL;
        d.unknown_duration = round == 1;
        LNV_REQUIRE(tp_open_(&g, &d));
        LNV_CHECK_OK(lnv_media_player_set_rate(g.player, 4.0f));
        LNV_CHECK_OK(lnv_media_player_play(g.player));
        for (i = 0; i < 2000 && g.ev[LNV_MEDIA_EVENT_ENDED] == 0u; ++i) {
            tp_tick_(&g);
            lnv_sleep_ns(1000000ULL);
        }
        LNV_CHECK_EQ_INT(g.ev[LNV_MEDIA_EVENT_ENDED], 1);
        tp_close_(&g);
    }
}

/* ---- Bit-perfect output --------------------------------------------------------------------- */

/* The samples of the file as a device of the format `to` gets them: zeros fill what it has more. */
static void tp_as_integers_(uint8_t *out, const uint8_t *in, uint32_t samples, uint32_t bits, LnvAudioFormat to)
{
    uint32_t i, bytes = bits / 8u;
    for (i = 0u; i < samples; ++i) {
        uint32_t v = 0u, k; /* the sample in the upper bits */
        for (k = 0u; k < bytes; ++k) v |= (uint32_t)in[i * bytes + k] << (8u * (4u - bytes + k));
        if (bits == 8u) v ^= 0x80000000u; /* 8-bit WAV counts from 128 */
        for (k = 0u; k < lnv_audio_format_bytes_(to); ++k) *out++ = (uint8_t)(v >> (8u * (4u - lnv_audio_format_bytes_(to) + k)));
    }
}

/* Every byte that leaves a BITPERFECT output is one of the file, over pauses too, and the sound is the clock. */
static void tp_check_bitperfect_(uint32_t bits, LnvAudioFormat out_format)
{
    static TpRig_ g;
    TpDesc_ d = {0};
    uint32_t frame = lnv_audio_format_bytes_(out_format) * 2u, blocks, i, k;
    uint8_t *want, *got;
    uint64_t sum;
    d.rate = 44100u;
    d.frames = 44100u;
    d.flags = LNV_MEDIA_PLAYER_MANUAL;
    d.bitperfect = true;
    d.out_format = out_format;
    d.noise_bits = bits;
    LNV_REQUIRE(tp_open_(&g, &d));
    want = (uint8_t *)malloc((size_t)d.frames * frame);
    got = (uint8_t *)malloc((size_t)d.frames * frame);
    LNV_REQUIRE(want != NULL && got != NULL);
    tp_as_integers_(want, g.wav + 44u, d.frames * 2u, bits, out_format);
    LNV_CHECK_OK(lnv_media_player_play(g.player));
    LNV_CHECK_EQ_INT(tp_pos_(&g).clock_source, LNV_MEDIA_CLOCK_AUDIO);
    blocks = d.frames / 441u;
    for (i = 0u; i < blocks; ++i) {
        LNV_CHECK_OK(lnv_media_player_step_manual(g.player, 0u, UINT32_MAX));
        LNV_CHECK_OK(lnv_audio_output_render_offline(g.out, got + (size_t)i * 441u * frame, 441u));
        LNV_CHECK_NEAR(tp_pos_(&g).content_ns, TP_MS(10 * (i + 1u)), 1000);
        if (i == 30u) {
            LNV_CHECK_OK(lnv_media_player_pause(g.player));
            for (k = 0u; k < 3u; ++k) {
                uint32_t b;
                LNV_CHECK_OK(lnv_audio_output_render_offline(g.out, g.block, 441u));
                for (b = 0u, sum = 0u; b < 441u * frame; ++b) sum += ((const uint8_t *)g.block)[b];
                LNV_CHECK_EQ_U64(sum, 0u);
            }
            LNV_CHECK_OK(lnv_media_player_play(g.player));
        }
    }
    LNV_CHECK(memcmp(got, want, (size_t)d.frames * frame) == 0);
    for (i = 0u; i < 3u; ++i) {
        LNV_CHECK_OK(lnv_audio_output_render_offline(g.out, g.block, 441u));
        tp_drain_(&g);
    }
    LNV_CHECK_EQ_INT(g.ev[LNV_MEDIA_EVENT_ENDED], 1);
    LNV_CHECK_EQ_INT(g.ev[LNV_MEDIA_EVENT_AUDIO_MUTED_FOR_RATE], 0);
    LNV_CHECK_EQ_INT(g.ev[LNV_MEDIA_EVENT_ERROR], 0);
    free(want);
    free(got);
    tp_close_(&g);
}

static void test_bitperfect_16_bits(void) { tp_check_bitperfect_(16u, LNV_AUDIO_FMT_S16); }
static void test_bitperfect_24_bits(void) { tp_check_bitperfect_(24u, LNV_AUDIO_FMT_S24_PACKED); }

/* Many devices take 32 bits only, and old files have 8. */
static void test_bitperfect_in_a_wider_format(void)
{
    tp_check_bitperfect_(16u, LNV_AUDIO_FMT_S32);
    tp_check_bitperfect_(24u, LNV_AUDIO_FMT_S32);
    tp_check_bitperfect_(8u, LNV_AUDIO_FMT_S16);
}

/* The next `ms` carry on from `from_ns` without a gap, and the position says so. Not for a rate or a latency. */
static void tp_check_goes_on_(TpRig_ *g, int64_t from_ns, int ms)
{
    int64_t step_ns = 1000000000LL * (int64_t)g->div / (int64_t)g->rate;
    int t;
    for (t = 0; t < ms; t += 10) {
        tp_tick_(g);
        LNV_CHECK_NEAR(tp_heard_ns_(g), from_ns + TP_MS(t), step_ns);
        LNV_CHECK_NEAR(tp_pos_(g).content_ns, from_ns + TP_MS(t + 10), TP_MS(10));
    }
}

/* Any other rate would change the samples: no sound then, as before, and back at 1 it is there again. */
static void tp_check_bitperfect_rate_(int ms_before)
{
    static TpRig_ g;
    TpDesc_ d = {0};
    LnvMediaPlayerEvent ev;
    int64_t at;
    uint32_t muted = 0u;
    d.frames = 48000u * 9u;
    d.div = 16u;
    d.flags = LNV_MEDIA_PLAYER_MANUAL;
    d.bitperfect = true;
    LNV_REQUIRE(tp_open_(&g, &d));
    if (ms_before > 0) {
        LNV_CHECK_OK(lnv_media_player_play(g.player));
        tp_check_goes_on_(&g, 0, ms_before);
        LNV_CHECK_OK(lnv_media_player_set_rate(g.player, 1.0002f)); /* what a slider leaves of 1 */
        tp_check_goes_on_(&g, TP_MS(ms_before), 100);
        ms_before += 100;
    }
    LNV_CHECK_EQ_INT(g.ev[LNV_MEDIA_EVENT_AUDIO_MUTED_FOR_RATE], 0);
    LNV_CHECK_OK(lnv_media_player_set_rate(g.player, 1.5f));
    while (lnv_media_player_poll_event(g.player, &ev)) {
        if (ev.type != LNV_MEDIA_EVENT_AUDIO_MUTED_FOR_RATE) continue;
        muted++;
        LNV_CHECK(ev.active);
    }
    LNV_CHECK_EQ_INT(muted, 1);
    LNV_CHECK_OK(lnv_media_player_play(g.player));
    lnv_sleep_ns(200000000ULL); /* the monotonic clock is the machine's */
    tp_check_silence_(&g, 50);
    at = tp_pos_(&g).content_ns;
    LNV_CHECK(at >= TP_MS(ms_before + 280));
    LNV_CHECK_EQ_INT(tp_pos_(&g).clock_source, LNV_MEDIA_CLOCK_MONOTONIC);

    LNV_CHECK_OK(lnv_media_player_set_rate(g.player, 1.0f));
    while (lnv_media_player_poll_event(g.player, &ev)) {
        if (ev.type != LNV_MEDIA_EVENT_AUDIO_MUTED_FOR_RATE) continue;
        muted++;
        LNV_CHECK(!ev.active);
    }
    LNV_CHECK_EQ_INT(muted, 2);
    at = tp_pos_(&g).content_ns;
    tp_check_goes_on_(&g, at, 400);
    LNV_CHECK_EQ_INT(tp_pos_(&g).clock_source, LNV_MEDIA_CLOCK_AUDIO);
    tp_close_(&g);
}

static void test_bitperfect_rate_while_playing(void) { tp_check_bitperfect_rate_(300); }
static void test_bitperfect_rate_before_play(void) { tp_check_bitperfect_rate_(0); }

/* The samples stay what they are: no volume but 1, while silence is allowed. */
static void test_bitperfect_volume(void)
{
    static TpRig_ g;
    TpDesc_ d = {0};
    d.frames = 48000u * 2u;
    d.div = 4u;
    d.flags = LNV_MEDIA_PLAYER_MANUAL;
    d.bitperfect = true;
    LNV_REQUIRE(tp_open_(&g, &d));
    LNV_CHECK_EQ_INT(lnv_media_player_set_volume(g.player, 0.5f), LNV_ERR_PRECONDITION);
    LNV_CHECK_EQ_INT(lnv_media_player_set_volume(g.player, 0.0f), LNV_ERR_PRECONDITION);
    LNV_CHECK_OK(lnv_media_player_set_volume(g.player, 1.0f));
    LNV_CHECK_EQ_INT(lnv_media_player_set_volume(g.player, -1.0f), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_OK(lnv_media_player_play(g.player));
    tp_check_goes_on_(&g, 0, 100);
    LNV_CHECK_OK(lnv_media_player_set_muted(g.player, true));
    g.peak = 0.0f;
    tp_run_(&g, 200);
    LNV_CHECK(g.peak == 0.0f);
    LNV_CHECK_NEAR(tp_pos_(&g).content_ns, TP_MS(300), TP_MS(1));
    LNV_CHECK_OK(lnv_media_player_set_muted(g.player, false));
    tp_check_goes_on_(&g, TP_MS(300), 100);

    lnv_media_player_close(g.player); /* the output decides, not the file */
    LNV_CHECK_EQ_INT(lnv_media_player_set_volume(g.player, 0.5f), LNV_ERR_PRECONDITION);
    tp_close_(&g);
}

/* 40 ms of a tone every 200 ms, so that a piece that is left out or played twice can be counted. */
static uint8_t *tp_make_bursts_(uint32_t frames, size_t *out_size)
{
    uint8_t *wav = tp_make_wav_(48000u, frames, 1u, out_size);
    uint32_t f;
    if (wav == NULL) return NULL;
    for (f = 0u; f < frames; ++f) {
        uint32_t in = f % 9600u;
        int16_t v = in >= 3840u && in < 5760u ? (int16_t)((in / 24u) % 2u == 0u ? 16000 : -16000) : 0;
        tp_put32_(wav + 44u + (size_t)f * 4u, (uint32_t)(uint16_t)v | ((uint32_t)(uint16_t)v << 16));
    }
    return wav;
}

/* From `rate` back to 1: every burst is heard once, and the position never jumps. */
static void tp_check_back_to_1x_(float rate, bool paused, bool unseekable)
{
    static TpRig_ g;
    TpDesc_ d = {0};
    int64_t last = 0, now, jump = 0;
    int bursts = 0, quiet = 100, i;
    d.file = tp_make_bursts_(48000u * 3u, &d.file_size);
    d.flags = LNV_MEDIA_PLAYER_MANUAL;
    d.unseekable = unseekable;
    LNV_REQUIRE(d.file != NULL && tp_open_(&g, &d));
    LNV_CHECK_OK(lnv_media_player_set_rate(g.player, rate));
    LNV_CHECK_OK(lnv_media_player_play(g.player));
    for (i = 0; i < 900 && g.ev[LNV_MEDIA_EVENT_ENDED] == 0u; ++i) {
        if (i == 80 && paused) {
            LNV_CHECK_OK(lnv_media_player_pause(g.player));
            tp_run_(&g, 50);
        }
        if (i == 80) LNV_CHECK_OK(lnv_media_player_set_rate(g.player, 1.0f));
        if (i == 80 && paused) LNV_CHECK_OK(lnv_media_player_play(g.player));
        g.peak = 0.0f;
        tp_tick_(&g);
        if (g.peak > 0.15f) {
            if (quiet >= 3) bursts++;
            quiet = 0;
        } else {
            quiet++;
        }
        now = tp_pos_(&g).content_ns;
        LNV_CHECK(now >= last);
        if (i >= 80 && now - last > jump) jump = now - last;
        last = now;
    }
    LNV_CHECK_EQ_INT(g.ev[LNV_MEDIA_EVENT_ENDED], 1);
    LNV_CHECK_EQ_INT(bursts, 15);
    LNV_CHECK(jump <= TP_MS(80)); /* the stretcher works in pieces */
    tp_close_(&g);
}

static void test_back_to_1x_loses_nothing(void)
{
    tp_check_back_to_1x_(1.5f, false, false);
    tp_check_back_to_1x_(2.0f, false, false);
    tp_check_back_to_1x_(0.5f, false, false);
    tp_check_back_to_1x_(1.5f, true, false);
    tp_check_back_to_1x_(1.5f, false, true);
}

/* The stretcher changes the sound at 1x too, so it does not stay longer than it has to. */
static void test_back_at_1x_the_samples_are_the_tracks(void)
{
    static TpRig_ g;
    TpDesc_ d = {0};
    int64_t at;
    int i;
    d.frames = 48000u * 6u;
    d.div = 8u;
    d.flags = LNV_MEDIA_PLAYER_MANUAL;
    LNV_REQUIRE(tp_open_(&g, &d));
    LNV_CHECK_OK(lnv_media_player_play(g.player));
    for (i = 0; i < 3; ++i) {
        LNV_CHECK_OK(lnv_media_player_set_rate(g.player, i == 1 ? 0.75f : 1.5f));
        tp_run_(&g, 400);
        LNV_CHECK_OK(lnv_media_player_set_rate(g.player, 1.0f));
        if (i == 2) { /* a slider that passes 1 */
            LNV_CHECK_OK(lnv_media_player_set_rate(g.player, 1.1f));
            LNV_CHECK_OK(lnv_media_player_set_rate(g.player, 1.0f));
        }
        at = tp_pos_(&g).content_ns;
        tp_run_(&g, 20); /* the old sound fades out, for up to 5 ms */
        LNV_CHECK(tp_heard_ns_(&g) >= at + TP_MS(5) && tp_heard_ns_(&g) <= at + TP_MS(11));
        at = tp_heard_ns_(&g);
        LNV_CHECK_NEAR(tp_pos_(&g).content_ns, at + TP_MS(10), TP_MS(1));
        tp_check_goes_on_(&g, at + TP_MS(10), 300);
    }
    LNV_CHECK_EQ_INT(g.ev[LNV_MEDIA_EVENT_SEEK_COMPLETED], 0);
    LNV_CHECK_EQ_INT(g.ev[LNV_MEDIA_EVENT_ERROR], 0);
    tp_close_(&g);
}

/* After a jump at 1x the samples are those of the track again. */
static void test_a_seek_at_1x_ends_the_stretching(void)
{
    static TpRig_ g;
    TpDesc_ d = {0};
    d.frames = 48000u * 4u;
    d.div = 8u;
    d.flags = LNV_MEDIA_PLAYER_MANUAL;
    LNV_REQUIRE(tp_open_(&g, &d));
    LNV_CHECK_OK(lnv_media_player_set_rate(g.player, 1.5f));
    LNV_CHECK_OK(lnv_media_player_play(g.player));
    tp_run_(&g, 300);
    LNV_CHECK_OK(lnv_media_player_set_rate(g.player, 1.0f));
    tp_run_(&g, 300);
    LNV_CHECK_OK(lnv_media_player_seek(g.player, TP_MS(2000), LNV_MEDIA_SEEK_EXACT));
    tp_check_goes_on_(&g, TP_MS(2000), 300);
    LNV_CHECK_OK(lnv_media_player_set_rate(g.player, 1.5f)); /* and it can start again */
    tp_run_(&g, 600);
    LNV_CHECK_NEAR(tp_pos_(&g).content_ns, TP_MS(2300 + 900), TP_MS(250));
    LNV_CHECK_OK(lnv_media_player_seek(g.player, TP_MS(1000), LNV_MEDIA_SEEK_EXACT)); /* at 1.5x it stays */
    tp_run_(&g, 600);
    LNV_CHECK_NEAR(tp_pos_(&g).content_ns, TP_MS(1000 + 900), TP_MS(250));
    tp_close_(&g);
}

/* ---- Another output ------------------------------------------------------------------------- */

static const LnvAudioBus K_TP_MASTER_ = {0u};

static LnvAudioOutput *tp_standard_(TpRig_ *g, int64_t latency_ns)
{
    return tp_new_output_(g, LNV_AUDIO_MODE_STANDARD, LNV_AUDIO_FMT_F32, g->rate, latency_ns);
}

/* Change to `next` and close the old one at once, as an application may. */
static void tp_change_output_(TpRig_ *g, LnvAudioOutput *next)
{
    LnvAudioOutput *old = g->out;
    LnvResult r = lnv_media_player_set_audio_output(g->player, next, K_TP_MASTER_);
    LNV_CHECK_OK(r);
    if (r == LNV_OK) tp_listen_(g, next);
    else old = next;
    if (old != NULL) lnv_audio_output_close(old);
}

/* A track on an output that takes 200 ms to the ear, played for 500 ms: what is heard is at 300 ms. */
static void tp_open_late_(TpRig_ *g, LnvMediaPlayerFlags flags, uint32_t frames)
{
    TpDesc_ d = {0};
    d.frames = frames;
    d.div = 8u;
    d.flags = flags;
    d.latency_ns = TP_MS(200);
    LNV_REQUIRE(tp_open_(g, &d));
    LNV_CHECK_OK(lnv_media_player_play(g->player));
    if (g->manual) {
        tp_run_(g, 500);
    } else { /* the worker feeds while this goes on */
        int i;
        for (i = 0; i < 3000 && tp_pos_(g).content_ns < TP_MS(300); ++i) {
            tp_tick_(g);
            lnv_sleep_ns(2000000ULL);
        }
    }
    LNV_CHECK_NEAR(tp_pos_(g).content_ns, TP_MS(300), TP_MS(1));
}

/* Nothing but the sound changes. */
static void tp_check_quiet_(const TpRig_ *g, const uint32_t before[16])
{
    uint32_t i;
    for (i = 0u; i < 16u; ++i) LNV_CHECK_EQ_INT(g->ev[i], before[i]);
}

static void test_output_change_while_playing(void)
{
    static TpRig_ g;
    uint32_t before[16];
    uint32_t generation;
    int64_t at;
    tp_open_late_(&g, LNV_MEDIA_PLAYER_MANUAL, 48000u * 2u);
    memcpy(before, g.ev, sizeof(before));
    at = tp_pos_(&g).content_ns;
    generation = tp_pos_(&g).generation;
    tp_change_output_(&g, tp_standard_(&g, 0));
    LNV_CHECK_EQ_INT(tp_pos_(&g).content_ns, at);
    LNV_CHECK_EQ_INT(tp_pos_(&g).state, LNV_MEDIA_PLAYER_PLAYING);
    tp_check_goes_on_(&g, at, 600);
    LNV_CHECK_EQ_INT(tp_pos_(&g).clock_source, LNV_MEDIA_CLOCK_AUDIO);
    LNV_CHECK_EQ_INT(tp_pos_(&g).generation, generation);
    tp_check_quiet_(&g, before);

    /* To a device that is late, and at another rate, and on to the end. */
    at = tp_pos_(&g).content_ns;
    tp_change_output_(&g, tp_new_output_(&g, LNV_AUDIO_MODE_STANDARD, LNV_AUDIO_FMT_F32, 44100u, TP_MS(200)));
    LNV_CHECK_EQ_INT(tp_pos_(&g).content_ns, at);
    tp_run_(&g, 400);
    LNV_CHECK(g.peak > 0.0f);
    LNV_CHECK_NEAR(tp_pos_(&g).content_ns, at + TP_MS(200), TP_MS(11));
    tp_check_quiet_(&g, before);
    tp_run_(&g, 1200);
    LNV_CHECK_EQ_INT(g.ev[LNV_MEDIA_EVENT_ENDED], 1);
    LNV_CHECK_EQ_INT(tp_pos_(&g).content_ns, TP_MS(2000));
    tp_close_(&g);
}

static void test_output_change_while_paused(void)
{
    static TpRig_ g;
    uint32_t before[16];
    int64_t at;
    tp_open_late_(&g, LNV_MEDIA_PLAYER_MANUAL, 48000u * 2u);
    LNV_CHECK_OK(lnv_media_player_pause(g.player));
    tp_run_(&g, 300); /* the device plays what it has */
    at = tp_pos_(&g).content_ns;
    LNV_CHECK_NEAR(at, TP_MS(500), TP_MS(1));
    memcpy(before, g.ev, sizeof(before));
    tp_change_output_(&g, tp_standard_(&g, 0));
    LNV_CHECK_EQ_INT(tp_pos_(&g).content_ns, at);
    g.peak = 0.0f;
    tp_run_(&g, 200);
    LNV_CHECK(g.peak == 0.0f);
    LNV_CHECK_EQ_INT(tp_pos_(&g).content_ns, at);
    LNV_CHECK_EQ_INT(tp_pos_(&g).state, LNV_MEDIA_PLAYER_PAUSED);
    tp_check_quiet_(&g, before);
    LNV_CHECK_OK(lnv_media_player_play(g.player));
    tp_check_goes_on_(&g, at, 200);
    tp_close_(&g);
}

static void test_output_change_before_play(void)
{
    static TpRig_ g;
    TpDesc_ d = {0};
    d.frames = 24000u;
    d.flags = LNV_MEDIA_PLAYER_MANUAL;
    LNV_REQUIRE(tp_open_(&g, &d));
    LNV_CHECK_OK(lnv_media_player_step_manual(g.player, 0u, UINT32_MAX));
    tp_change_output_(&g, tp_standard_(&g, 0));
    tp_run_(&g, 50);
    LNV_CHECK(g.peak == 0.0f);
    LNV_CHECK_EQ_INT(tp_pos_(&g).state, LNV_MEDIA_PLAYER_READY);
    LNV_CHECK_EQ_INT(tp_pos_(&g).content_ns, 0);
    LNV_CHECK_OK(lnv_media_player_play(g.player));
    tp_check_goes_on_(&g, 0, 500);
    tp_run_(&g, 50);
    LNV_CHECK_EQ_INT(g.ev[LNV_MEDIA_EVENT_ENDED], 1);

    lnv_media_player_close(g.player); /* without a file */
    tp_change_output_(&g, tp_standard_(&g, 0));
    LNV_CHECK_EQ_INT(tp_pos_(&g).state, LNV_MEDIA_PLAYER_IDLE);
    LNV_CHECK_OK(lnv_media_player_open(g.player, g.src));
    LNV_CHECK_OK(lnv_media_player_play(g.player));
    tp_check_goes_on_(&g, 0, 200);
    tp_close_(&g);
}

static void test_output_change_after_the_end(void)
{
    static TpRig_ g;
    TpDesc_ d = {0};
    d.frames = 9600u;
    d.flags = LNV_MEDIA_PLAYER_MANUAL;
    LNV_REQUIRE(tp_open_(&g, &d));
    LNV_CHECK_OK(lnv_media_player_play(g.player));
    tp_run_(&g, 300);
    LNV_CHECK_EQ_INT(g.ev[LNV_MEDIA_EVENT_ENDED], 1);
    tp_change_output_(&g, tp_standard_(&g, 0));
    g.peak = 0.0f;
    tp_run_(&g, 300);
    LNV_CHECK(g.peak == 0.0f);
    LNV_CHECK_EQ_INT(g.ev[LNV_MEDIA_EVENT_ENDED], 1);
    LNV_CHECK_EQ_INT(tp_pos_(&g).state, LNV_MEDIA_PLAYER_ENDED);
    LNV_CHECK_EQ_INT(tp_pos_(&g).content_ns, TP_MS(200));
    LNV_CHECK_OK(lnv_media_player_play(g.player));
    tp_check_goes_on_(&g, 0, 200);
    tp_run_(&g, 50);
    LNV_CHECK_EQ_INT(g.ev[LNV_MEDIA_EVENT_ENDED], 2);
    tp_close_(&g);
}

/* The decoder has delivered everything, the listener has not heard it. */
static void test_output_change_during_the_last_sounds(void)
{
    static TpRig_ g;
    int64_t at;
    tp_open_late_(&g, LNV_MEDIA_PLAYER_MANUAL, 24000u); /* 0.5 s: the stream is empty, the device is not */
    LNV_CHECK_EQ_INT(g.ev[LNV_MEDIA_EVENT_ENDED], 0);
    at = tp_pos_(&g).content_ns;
    tp_change_output_(&g, tp_standard_(&g, 0));
    tp_check_goes_on_(&g, at, 190);
    LNV_CHECK_EQ_INT(g.ev[LNV_MEDIA_EVENT_ENDED], 0);
    tp_check_goes_on_(&g, at + TP_MS(190), 10);
    tp_run_(&g, 50);
    LNV_CHECK_EQ_INT(g.ev[LNV_MEDIA_EVENT_ENDED], 1);
    LNV_CHECK_EQ_INT(tp_pos_(&g).content_ns, TP_MS(500));
    tp_close_(&g);
}

/* The second round is being heard and the third may be in the buffer. */
static void test_output_change_in_a_loop(void)
{
    static TpRig_ g;
    int64_t at;
    uint32_t generation;
    int i;
    tp_open_late_(&g, LNV_MEDIA_PLAYER_MANUAL | LNV_MEDIA_PLAYER_LOOP, 19200u); /* 0.4 s */
    tp_run_(&g, 400);
    at = tp_pos_(&g).content_ns;
    generation = tp_pos_(&g).generation;
    LNV_CHECK_NEAR(at, TP_MS(300), TP_MS(1));
    tp_change_output_(&g, tp_standard_(&g, 0));
    LNV_CHECK_EQ_INT(tp_pos_(&g).content_ns, at);
    tp_check_goes_on_(&g, at, 90);
    tp_tick_(&g);
    for (i = 0; i < 30; ++i) {
        tp_tick_(&g);
        LNV_CHECK_NEAR(tp_heard_ns_(&g), TP_MS(10 * i), TP_MS(1));
    }
    LNV_CHECK_EQ_INT(tp_pos_(&g).generation, generation + 1u);
    LNV_CHECK_EQ_INT(g.ev[LNV_MEDIA_EVENT_ENDED], 0);
    tp_close_(&g);
}

/* Volume, silence and speed are the player's and go with it. */
static void test_output_change_keeps_the_settings(void)
{
    static TpRig_ g;
    int64_t at;
    int i;
    tp_open_late_(&g, LNV_MEDIA_PLAYER_MANUAL, 48000u * 5u);
    LNV_CHECK_OK(lnv_media_player_set_volume(g.player, 0.5f));
    tp_run_(&g, 50);
    at = tp_pos_(&g).content_ns;
    tp_change_output_(&g, tp_standard_(&g, 0));
    tp_run_(&g, 100);
    LNV_CHECK_NEAR(tp_frame_of_(&g, g.block[0] * 2.0f) * 1000000000LL / 48000, at + TP_MS(90), TP_MS(1));

    LNV_CHECK_OK(lnv_media_player_set_volume(g.player, 1.0f));
    LNV_CHECK_OK(lnv_media_player_set_muted(g.player, true));
    tp_run_(&g, 50);
    at = tp_pos_(&g).content_ns;
    tp_change_output_(&g, tp_standard_(&g, 0));
    g.peak = 0.0f;
    tp_run_(&g, 200);
    LNV_CHECK(g.peak == 0.0f);
    LNV_CHECK_NEAR(tp_pos_(&g).content_ns, at + TP_MS(200), TP_MS(1));
    LNV_CHECK_OK(lnv_media_player_set_muted(g.player, false));
    tp_run_(&g, 20);
    tp_check_goes_on_(&g, at + TP_MS(220), 100);

    LNV_CHECK_OK(lnv_media_player_set_rate(g.player, 1.5f));
    tp_run_(&g, 300);
    at = tp_pos_(&g).content_ns;
    tp_change_output_(&g, tp_standard_(&g, 0));
    LNV_CHECK_EQ_INT(tp_pos_(&g).content_ns, at);
    g.peak = 0.0f;
    for (i = 0; i < 1000 && tp_pos_(&g).content_ns == at; i += 10) tp_tick_(&g); /* the stretcher fills up */
    LNV_CHECK(i < 300);
    at = tp_pos_(&g).content_ns;
    tp_run_(&g, 400);
    LNV_CHECK(g.peak > 0.0f);
    LNV_CHECK_NEAR(tp_pos_(&g).content_ns, at + TP_MS(600), TP_MS(20));
    LNV_CHECK_EQ_INT(g.ev[LNV_MEDIA_EVENT_AUDIO_MUTED_FOR_RATE], 0);
    tp_close_(&g);
}

/* A new stream must not fade out from the full volume first. */
static void test_a_muted_player_opens_silently(void)
{
    static TpRig_ g;
    TpDesc_ d = {0};
    d.frames = 48000u;
    d.div = 4u;
    d.flags = LNV_MEDIA_PLAYER_MANUAL;
    LNV_REQUIRE(tp_open_(&g, &d));
    lnv_media_player_close(g.player);
    LNV_CHECK_OK(lnv_media_player_set_muted(g.player, true));
    LNV_CHECK_OK(lnv_media_player_open(g.player, g.src));
    LNV_CHECK_OK(lnv_media_player_play(g.player));
    g.peak = 0.0f;
    tp_run_(&g, 200);
    LNV_CHECK(g.peak == 0.0f);
    LNV_CHECK_OK(lnv_media_player_set_muted(g.player, false));
    tp_run_(&g, 20);
    tp_check_goes_on_(&g, TP_MS(220), 100); /* at the volume it had */
    tp_close_(&g);
}

/* At 3x there is no sound: a change of the output changes nothing now, and the sound comes back on the new one. */
static void test_output_change_at_a_silent_rate(void)
{
    static TpRig_ g;
    int64_t at;
    tp_open_late_(&g, LNV_MEDIA_PLAYER_MANUAL, 48000u * 5u);
    LNV_CHECK_OK(lnv_media_player_set_rate(g.player, 3.0f));
    lnv_sleep_ns(100000000ULL);
    at = tp_pos_(&g).content_ns;
    LNV_CHECK(at >= TP_MS(600));
    tp_change_output_(&g, tp_standard_(&g, 0));
    LNV_CHECK(tp_pos_(&g).content_ns >= at);
    lnv_sleep_ns(100000000ULL);
    g.peak = 0.0f;
    tp_run_(&g, 50);
    LNV_CHECK(g.peak == 0.0f);
    LNV_CHECK(tp_pos_(&g).content_ns >= at + TP_MS(300));
    LNV_CHECK_EQ_INT(g.ev[LNV_MEDIA_EVENT_AUDIO_MUTED_FOR_RATE], 1);
    LNV_CHECK_OK(lnv_media_player_set_rate(g.player, 1.0f));
    at = tp_pos_(&g).content_ns;
    tp_check_goes_on_(&g, at, 200);
    LNV_CHECK_EQ_INT(g.ev[LNV_MEDIA_EVENT_AUDIO_MUTED_FOR_RATE], 2);
    tp_close_(&g);
}

/* Without sound the time does not wait for the new stream, also if nobody asks for the position meanwhile. */
static void test_output_change_at_a_silent_rate_unwatched(void)
{
    static TpRig_ g;
    int64_t before, after;
    int round;
    for (round = 0; round < 2; ++round) {
        TpDesc_ d = {0};
        d.frames = 48000u * 9u;
        d.div = 16u;
        LNV_REQUIRE(tp_open_(&g, &d));
        LNV_CHECK_OK(lnv_media_player_set_rate(g.player, 3.0f));
        LNV_CHECK_OK(lnv_media_player_play(g.player));
        lnv_sleep_ns(50000000ULL);
        before = tp_pos_(&g).content_ns;
        tp_change_output_(&g, tp_standard_(&g, 0));
        lnv_sleep_ns(200000000ULL); /* 600 ms of the track */
        if (round == 0) LNV_CHECK_OK(lnv_media_player_pause(g.player));
        else LNV_CHECK_OK(lnv_media_player_set_rate(g.player, 3.5f));
        after = tp_pos_(&g).content_ns;
        LNV_CHECK(after >= before + TP_MS(590));
        tp_close_(&g);
    }
}

typedef struct TpRelease_ {
    TpRig_      *g;
    LnvAtomicU32 done;
} TpRelease_;

/* Lets the reader go on after 2 s, so that a player that waits for it fails the test instead of hanging. */
static void tp_release_later_(void *user)
{
    TpRelease_ *r = (TpRelease_ *)user;
    int i;
    for (i = 0; i < 2000 && lnv_atomic_load_u32(&r->done, LNV_ORDER_ACQUIRE) == 0u; ++i) lnv_sleep_ns(1000000ULL);
    lnv_atomic_store_u32(&r->g->mem.hold_at, 0u, LNV_ORDER_RELEASE);
}

static void tp_count_underruns_(LnvAudioOutput *output, const LnvAudioEvent *event, void *user)
{
    (void)output;
    if (event->kind == LNV_AUDIO_EVENT_UNDERRUN) (*(uint32_t *)user)++;
}

/* The network has stalled and the listener takes the headphones: that must not wait for the network. */
static void test_output_change_during_a_stalled_read(void)
{
    static TpRig_ g;
    TpDesc_ d = {0};
    TpRelease_ rel;
    LnvThread *thread = NULL;
    uint32_t underruns = 0u;
    int64_t at;
    int i;
    d.frames = 48000u * 2u;
    d.div = 8u;
    d.latency_ns = TP_MS(50);
    LNV_REQUIRE(tp_open_(&g, &d));
    lnv_atomic_store_u32(&g.mem.hold_at, 44u + 4u * 24000u, LNV_ORDER_RELEASE);
    LNV_CHECK_OK(lnv_media_player_play(g.player));
    for (i = 0; i < 3000 && lnv_atomic_load_u32(&g.mem.held, LNV_ORDER_ACQUIRE) == 0u; ++i) {
        if (tp_pos_(&g).content_ns < TP_MS(300)) tp_tick_(&g);
        lnv_sleep_ns(1000000ULL);
    }
    LNV_REQUIRE(lnv_atomic_load_u32(&g.mem.held, LNV_ORDER_ACQUIRE) == 1u);
    at = tp_pos_(&g).content_ns;
    LNV_CHECK(at > 0);
    rel.g = &g;
    lnv_atomic_store_u32(&rel.done, 0u, LNV_ORDER_RELAXED);
    LNV_REQUIRE(lnv_thread_create(NULL, tp_release_later_, &rel, "release", &thread) == LNV_OK);
    tp_change_output_(&g, tp_standard_(&g, 0));
    LNV_CHECK_EQ_INT(lnv_atomic_load_u32(&g.mem.held, LNV_ORDER_ACQUIRE), 1); /* it is still waiting */
    LNV_CHECK_EQ_INT(tp_pos_(&g).content_ns, at);
    g.out->desc.on_event = tp_count_underruns_;
    g.out->desc.user = &underruns;
    g.peak = 0.0f;
    tp_run_(&g, 100);
    LNV_CHECK_OK(lnv_audio_output_poll(g.out));
    LNV_CHECK_EQ_INT(underruns, 0); /* the new stream does not run before it has something */
    g.out->desc.on_event = NULL;
    LNV_CHECK(g.peak == 0.0f);
    LNV_CHECK_EQ_INT(tp_pos_(&g).content_ns, at);
    LNV_CHECK_EQ_INT(tp_pos_(&g).state, LNV_MEDIA_PLAYER_PLAYING);

    lnv_atomic_store_u32(&rel.done, 1u, LNV_ORDER_RELEASE);
    lnv_thread_join(thread);
    for (i = 0; i < 3000 && g.peak == 0.0f; ++i) {
        tp_tick_(&g);
        lnv_sleep_ns(2000000ULL);
    }
    LNV_CHECK_NEAR(tp_heard_ns_(&g), at, TP_MS(1));
    at = tp_heard_ns_(&g);
    for (i = 1; i < 20; ++i) {
        lnv_sleep_ns(2000000ULL);
        tp_tick_(&g);
        LNV_CHECK_NEAR(tp_heard_ns_(&g), at + TP_MS(10 * i), TP_MS(1));
    }
    LNV_CHECK_EQ_INT(g.ev[LNV_MEDIA_EVENT_ERROR], 0);
    tp_close_(&g);
}

/* An own seek waits, is on its way, or is waiting for the stream: it counts, and gets its one answer. */
static void test_output_change_during_a_seek(void)
{
    static TpRig_ g;
    TpDesc_ d = {0};
    int round, i;
    for (round = 0; round < 3; ++round) {
        d.frames = 48000u * 4u;
        d.div = 8u;
        LNV_REQUIRE(tp_open_(&g, &d));
        LNV_CHECK_OK(lnv_media_player_on_device_lost(g.player)); /* the worker stops; its decoder can be wrapped */
        tp_wrap_decoder_(&g, d.frames);
        LNV_CHECK_OK(lnv_media_player_on_device_restored(g.player));
        LNV_CHECK_OK(lnv_media_player_play(g.player));
        for (i = 0; i < 10; ++i) {
            tp_tick_(&g);
            lnv_sleep_ns(1000000ULL);
        }
        if (round == 1) lnv_atomic_store_u32(&g_tp_faults_.hold_seeks, 1u, LNV_ORDER_RELEASE);
        LNV_CHECK_OK(lnv_media_player_seek(g.player, TP_MS(2000), LNV_MEDIA_SEEK_EXACT));
        if (round == 1) {
            for (i = 0; i < 2000 && lnv_atomic_load_u32(&g_tp_faults_.held, LNV_ORDER_ACQUIRE) == 0u; ++i) {
                lnv_sleep_ns(1000000ULL);
            }
            LNV_CHECK_EQ_INT(lnv_atomic_load_u32(&g_tp_faults_.held, LNV_ORDER_ACQUIRE), 1);
        } else if (round == 2) {
            lnv_sleep_ns(50000000ULL); /* done, and the stream waits for this thread to reset it */
        }
        tp_change_output_(&g, tp_standard_(&g, 0));
        LNV_CHECK_EQ_INT(tp_pos_(&g).content_ns, TP_MS(2000));
        lnv_atomic_store_u32(&g_tp_faults_.hold_seeks, 0u, LNV_ORDER_RELEASE);
        g.peak = 0.0f;
        for (i = 0; i < 3000 && g.peak == 0.0f; ++i) {
            tp_tick_(&g);
            lnv_sleep_ns(2000000ULL);
        }
        LNV_CHECK_NEAR(tp_heard_ns_(&g), TP_MS(2000), TP_MS(1));
        tp_run_(&g, 100);
        LNV_CHECK_EQ_INT(g.ev[LNV_MEDIA_EVENT_SEEK_COMPLETED], 1);
        LNV_CHECK_EQ_INT(g.ev[LNV_MEDIA_EVENT_ERROR], 0);
        tp_close_(&g);
    }
}

/* The decoder is on its way to where the new stream begins when the listener jumps: the jump counts. */
static void test_seek_during_an_output_change(void)
{
    static TpRig_ g;
    TpDesc_ d = {0};
    int i;
    d.frames = 48000u * 4u;
    d.div = 8u;
    LNV_REQUIRE(tp_open_(&g, &d));
    LNV_CHECK_OK(lnv_media_player_on_device_lost(g.player)); /* the worker stops; its decoder can be wrapped */
    tp_wrap_decoder_(&g, d.frames);
    LNV_CHECK_OK(lnv_media_player_on_device_restored(g.player));
    LNV_CHECK_OK(lnv_media_player_play(g.player));
    for (i = 0; i < 10; ++i) {
        tp_tick_(&g);
        lnv_sleep_ns(1000000ULL);
    }
    lnv_atomic_store_u32(&g_tp_faults_.held, 0u, LNV_ORDER_RELEASE);
    lnv_atomic_store_u32(&g_tp_faults_.hold_seeks, 1u, LNV_ORDER_RELEASE);
    tp_change_output_(&g, tp_standard_(&g, 0));
    for (i = 0; i < 2000 && lnv_atomic_load_u32(&g_tp_faults_.held, LNV_ORDER_ACQUIRE) == 0u; ++i) lnv_sleep_ns(1000000ULL);
    LNV_CHECK_EQ_INT(lnv_atomic_load_u32(&g_tp_faults_.held, LNV_ORDER_ACQUIRE), 1);
    LNV_CHECK_OK(lnv_media_player_seek(g.player, TP_MS(2000), LNV_MEDIA_SEEK_EXACT));
    LNV_CHECK_EQ_INT(tp_pos_(&g).content_ns, TP_MS(2000));
    lnv_atomic_store_u32(&g_tp_faults_.let_through, 1u, LNV_ORDER_RELEASE); /* the first is done, the second waits */
    for (i = 0; i < 2000 && lnv_atomic_load_u32(&g_tp_faults_.held, LNV_ORDER_ACQUIRE) < 2u; ++i) lnv_sleep_ns(1000000ULL);
    LNV_CHECK_EQ_INT(lnv_atomic_load_u32(&g_tp_faults_.held, LNV_ORDER_ACQUIRE), 2);
    LNV_CHECK_EQ_INT(tp_pos_(&g).content_ns, TP_MS(2000));
    lnv_atomic_store_u32(&g_tp_faults_.hold_seeks, 0u, LNV_ORDER_RELEASE);
    g.peak = 0.0f;
    for (i = 0; i < 3000 && g.peak == 0.0f; ++i) {
        tp_tick_(&g);
        lnv_sleep_ns(2000000ULL);
    }
    LNV_CHECK_NEAR(tp_heard_ns_(&g), TP_MS(2000), TP_MS(1));
    LNV_CHECK_EQ_INT(g.ev[LNV_MEDIA_EVENT_SEEK_COMPLETED], 1);
    LNV_CHECK_EQ_INT(g.ev[LNV_MEDIA_EVENT_ERROR], 0);
    tp_close_(&g);
}

/* The decoder is on its way to where the sound begins again, and meanwhile the track goes on without sound. When the
 * sound comes back, that place is behind: it begins where the clock is. */
static void test_sound_comes_back_during_a_restart(void)
{
    static TpRig_ g;
    int k, i;
    for (k = 0; k < 2; ++k) {
        TpDesc_ d = {0};
        int64_t at;
        d.frames = 48000u * 9u;
        d.div = 16u;
        LNV_REQUIRE(tp_open_(&g, &d));
        LNV_CHECK_OK(lnv_media_player_on_device_lost(g.player)); /* the worker stops; its decoder can be wrapped */
        tp_wrap_decoder_(&g, d.frames);
        LNV_CHECK_OK(lnv_media_player_on_device_restored(g.player));
        LNV_CHECK_OK(lnv_media_player_set_rate(g.player, k == 0 ? 3.0f : 1.5f));
        LNV_CHECK_OK(lnv_media_player_play(g.player));
        for (i = 0; i < 20; ++i) {
            tp_tick_(&g);
            lnv_sleep_ns(1000000ULL);
        }
        lnv_atomic_store_u32(&g_tp_faults_.hold_seeks, 1u, LNV_ORDER_RELEASE);
        if (k == 0) tp_change_output_(&g, tp_standard_(&g, 0));
        else LNV_CHECK_OK(lnv_media_player_set_rate(g.player, 1.0f));
        for (i = 0; i < 2000 && lnv_atomic_load_u32(&g_tp_faults_.held, LNV_ORDER_ACQUIRE) == 0u; ++i) lnv_sleep_ns(1000000ULL);
        LNV_CHECK_EQ_INT(lnv_atomic_load_u32(&g_tp_faults_.held, LNV_ORDER_ACQUIRE), 1);
        LNV_CHECK_OK(lnv_media_player_set_rate(g.player, 3.0f));
        lnv_sleep_ns(100000000ULL);
        LNV_CHECK_OK(lnv_media_player_set_rate(g.player, 1.0f));
        at = tp_pos_(&g).content_ns;
        tp_tick_(&g); /* the old sound fades out */
        lnv_atomic_store_u32(&g_tp_faults_.hold_seeks, 0u, LNV_ORDER_RELEASE);
        g.peak = 0.0f;
        for (i = 0; i < 3000 && g.peak == 0.0f; ++i) {
            LNV_CHECK(tp_pos_(&g).content_ns >= at);
            tp_tick_(&g);
            lnv_sleep_ns(2000000ULL);
        }
        LNV_CHECK_NEAR(tp_heard_ns_(&g), at, TP_MS(1));
        LNV_CHECK_EQ_INT(g.ev[LNV_MEDIA_EVENT_ERROR], 0);
        tp_close_(&g);
    }
}

/* No output at all for a while: time goes on, and so does everything else. */
static void test_output_change_to_none_and_back(void)
{
    static TpRig_ g;
    int64_t at, t0;
    int i;
    tp_open_late_(&g, LNV_MEDIA_PLAYER_MANUAL, 48000u * 5u);
    at = tp_pos_(&g).content_ns;
    t0 = lnv_time_now_ns();
    tp_change_output_(&g, NULL);
    LNV_CHECK_NEAR(tp_pos_(&g).content_ns, at + (lnv_time_now_ns() - t0) / 2, (lnv_time_now_ns() - t0) / 2 + 1);
    LNV_CHECK_EQ_INT(tp_pos_(&g).clock_source, LNV_MEDIA_CLOCK_MONOTONIC);
    lnv_sleep_ns(100000000ULL);
    LNV_CHECK(tp_pos_(&g).content_ns >= at + TP_MS(100));
    LNV_CHECK_EQ_INT(tp_pos_(&g).state, LNV_MEDIA_PLAYER_PLAYING);

    LNV_CHECK_OK(lnv_media_player_seek(g.player, TP_MS(1000), LNV_MEDIA_SEEK_EXACT));
    LNV_CHECK_OK(lnv_media_player_step_manual(g.player, 0u, UINT32_MAX));
    lnv_sleep_ns(50000000ULL);
    LNV_CHECK(tp_pos_(&g).content_ns >= TP_MS(1050)); /* it does not wait for a stream that is not there */

    LNV_CHECK_OK(lnv_media_player_pause(g.player));
    at = tp_pos_(&g).content_ns;
    lnv_sleep_ns(20000000ULL);
    LNV_CHECK_EQ_INT(tp_pos_(&g).content_ns, at);
    tp_change_output_(&g, tp_standard_(&g, 0));
    g.peak = 0.0f;
    tp_run_(&g, 100);
    LNV_CHECK(g.peak == 0.0f);
    LNV_CHECK_OK(lnv_media_player_play(g.player));
    tp_check_goes_on_(&g, at, 200);

    tp_change_output_(&g, NULL);
    lnv_sleep_ns(50000000ULL);
    tp_change_output_(&g, tp_standard_(&g, 0)); /* while playing */
    at = tp_pos_(&g).content_ns;
    tp_check_goes_on_(&g, at, 200);
    LNV_CHECK_EQ_INT(g.ev[LNV_MEDIA_EVENT_AUDIO_MUTED_FOR_RATE], 0);

    /* The end comes in its time without an output too, whether the decoder has reached it already or not. */
    LNV_CHECK_OK(lnv_media_player_seek(g.player, TP_MS(4200), LNV_MEDIA_SEEK_EXACT));
    tp_run_(&g, 50);
    tp_change_output_(&g, NULL);
    for (i = 0; i < 5000 && g.ev[LNV_MEDIA_EVENT_ENDED] == 0u; ++i) {
        LNV_CHECK_OK(lnv_media_player_step_manual(g.player, 0u, UINT32_MAX));
        tp_drain_(&g);
        lnv_sleep_ns(1000000ULL);
    }
    LNV_CHECK_EQ_INT(g.ev[LNV_MEDIA_EVENT_ENDED], 1);
    LNV_CHECK_EQ_INT(tp_pos_(&g).content_ns, TP_MS(5000));
    tp_change_output_(&g, tp_standard_(&g, 0));
    LNV_CHECK_OK(lnv_media_player_seek(g.player, TP_MS(4900), LNV_MEDIA_SEEK_EXACT));
    LNV_CHECK_OK(lnv_media_player_play(g.player));
    tp_run_(&g, 50);
    LNV_CHECK_EQ_INT(g.ev[LNV_MEDIA_EVENT_ENDED], 1);
    tp_change_output_(&g, NULL);
    for (i = 0; i < 2000 && g.ev[LNV_MEDIA_EVENT_ENDED] == 1u; ++i) {
        LNV_CHECK_OK(lnv_media_player_step_manual(g.player, 0u, UINT32_MAX));
        tp_drain_(&g);
        lnv_sleep_ns(1000000ULL);
    }
    LNV_CHECK_EQ_INT(g.ev[LNV_MEDIA_EVENT_ENDED], 2);
    LNV_CHECK_EQ_INT(tp_pos_(&g).content_ns, TP_MS(5000));
    tp_change_output_(&g, tp_standard_(&g, 0));
    LNV_CHECK_OK(lnv_media_player_play(g.player));
    tp_check_goes_on_(&g, 0, 100);
    tp_close_(&g);
}

/* A file opened without an output: the first one brings the sound in, except to a track that was switched off. */
static void test_first_output_of_an_open_file(void)
{
    static TpRig_ g;
    TpDesc_ d = {0};
    int64_t at;
    int round;
    for (round = 0; round < 3; ++round) {
        d.frames = 48000u * 3u;
        d.div = 8u;
        d.flags = round == 1 ? 0u : LNV_MEDIA_PLAYER_MANUAL;
        d.no_output = true;
        LNV_REQUIRE(tp_open_(&g, &d));
        if (round == 2) LNV_CHECK_OK(lnv_media_player_select_audio_track(g.player, UINT32_MAX));
        LNV_CHECK_OK(lnv_media_player_play(g.player));
        lnv_sleep_ns(100000000ULL);
        LNV_CHECK(tp_pos_(&g).content_ns >= TP_MS(100));
        tp_change_output_(&g, tp_standard_(&g, 0));
        at = tp_pos_(&g).content_ns;
        LNV_CHECK(at >= TP_MS(100));
        if (round == 0) {
            tp_check_goes_on_(&g, at, 200);
        } else if (round == 1) {
            int i;
            for (i = 0; i < 3000 && g.peak == 0.0f; ++i) {
                tp_tick_(&g);
                lnv_sleep_ns(2000000ULL);
            }
            LNV_CHECK_NEAR(tp_heard_ns_(&g), at, TP_MS(1));
        } else {
            tp_run_(&g, 200);
            LNV_CHECK(g.peak == 0.0f);
            LNV_CHECK_OK(lnv_media_player_select_audio_track(g.player, 0u));
            tp_run_(&g, 100);
            LNV_CHECK(g.peak > 0.0f);
        }
        LNV_CHECK_EQ_INT(g.ev[LNV_MEDIA_EVENT_ERROR], 0);
        LNV_CHECK_EQ_INT(g.ev[LNV_MEDIA_EVENT_SEEK_COMPLETED], 0);
        tp_close_(&g);
    }

    d.no_output = true; /* it has ended without one */
    d.frames = 960u;
    d.flags = LNV_MEDIA_PLAYER_MANUAL;
    LNV_REQUIRE(tp_open_(&g, &d));
    LNV_CHECK_OK(lnv_media_player_play(g.player));
    lnv_sleep_ns(30000000ULL);
    tp_drain_(&g);
    LNV_CHECK_EQ_INT(g.ev[LNV_MEDIA_EVENT_ENDED], 1);
    tp_change_output_(&g, tp_standard_(&g, 0));
    tp_run_(&g, 50);
    LNV_CHECK(g.peak == 0.0f);
    LNV_CHECK_EQ_INT(tp_pos_(&g).state, LNV_MEDIA_PLAYER_ENDED);
    LNV_CHECK_OK(lnv_media_player_play(g.player));
    tp_check_goes_on_(&g, 0, 20);
    tp_close_(&g);
}

static void tp_change_elsewhere_(void *user)
{
    TpRig_ *g = (TpRig_ *)user;
    LNV_CHECK_EQ_INT(lnv_media_player_set_audio_output(g->player, NULL, K_TP_MASTER_), LNV_ERR_WRONG_THREAD);
}

/* An output that does not take the format is refused, and the sound on the old one does not notice. */
static void test_output_that_is_refused(void)
{
    static TpRig_ g;
    uint32_t before[16];
    LnvAudioOutput *hifi, *other;
    LnvAudioBus gone = {0u};
    LnvAudioBusDesc bd = lnv_audio_bus_desc_default();
    LnvAudioStreamDesc sd = lnv_audio_stream_desc_default();
    LnvAudioStream busy;
    TpDesc_ d = {0};
    int round;
    for (round = 0; round < 2; ++round) {
        d.frames = 48000u * 3u;
        d.div = 8u;
        d.flags = LNV_MEDIA_PLAYER_MANUAL;
        d.bitperfect = round == 1;
        LNV_REQUIRE(tp_open_(&g, &d));
        LNV_CHECK_OK(lnv_media_player_play(g.player));
        tp_check_goes_on_(&g, 0, 300);
        memcpy(before, g.ev, sizeof(before));

        hifi = tp_new_output_(&g, LNV_AUDIO_MODE_BITPERFECT, LNV_AUDIO_FMT_S16, 96000u, 0);
        LNV_CHECK_EQ_INT(lnv_media_player_set_audio_output(g.player, hifi, K_TP_MASTER_), LNV_ERR_PRECONDITION);
        lnv_audio_output_close(hifi); /* nothing of the player is there */
        tp_check_goes_on_(&g, TP_MS(300), 200);

        hifi = tp_new_output_(&g, LNV_AUDIO_MODE_BITPERFECT, LNV_AUDIO_FMT_S16, 48000u, 0);
        sd.source_spec.format = LNV_AUDIO_FMT_S16; /* another stream has the device */
        LNV_CHECK_OK(lnv_audio_stream_create(hifi, &sd, &busy));
        LNV_CHECK_EQ_INT(lnv_media_player_set_audio_output(g.player, hifi, K_TP_MASTER_), LNV_ERR_PRECONDITION);
        lnv_audio_output_close(hifi);

        other = tp_standard_(&g, 0);
        LNV_CHECK_OK(lnv_audio_bus_create(other, &bd, &gone));
        lnv_audio_bus_destroy(other, gone);
        LNV_CHECK_EQ_INT(lnv_media_player_set_audio_output(g.player, other, gone), LNV_ERR_STALE_HANDLE);
        lnv_audio_output_close(other);
        tp_check_goes_on_(&g, TP_MS(500), 200);
        tp_check_quiet_(&g, before);

        /* The same one again is not a change. */
        LNV_CHECK_OK(lnv_media_player_set_audio_output(g.player, g.out, K_TP_MASTER_));
        LNV_CHECK_OK(lnv_media_player_set_audio_output(g.player, g.out, lnv_audio_output_master_bus(g.out)));
        {
            LnvThread *thread = NULL;
            LNV_REQUIRE(lnv_thread_create(NULL, tp_change_elsewhere_, &g, "elsewhere", &thread) == LNV_OK);
            lnv_thread_join(thread);
        }
        tp_check_goes_on_(&g, TP_MS(700), 200);
        tp_check_quiet_(&g, before);
        tp_close_(&g);
    }
    LNV_CHECK_EQ_INT(lnv_media_player_set_audio_output(NULL, NULL, K_TP_MASTER_), LNV_ERR_INVALID_ARGUMENT);
}

/* From the mixer to the untouched samples and back. The volume has to be 1 for that: a player at a tenth of it must
 * not blow the listener's ears off because the output cannot turn it down. */
static void test_output_change_to_bitperfect_and_back(void)
{
    static TpRig_ g;
    LnvAudioOutput *hifi;
    LnvMediaPlayerEvent ev;
    int64_t at;
    uint32_t muted = 0u, generation;
    tp_open_late_(&g, LNV_MEDIA_PLAYER_MANUAL, 48000u * 5u);
    at = tp_pos_(&g).content_ns;
    hifi = tp_new_output_(&g, LNV_AUDIO_MODE_BITPERFECT, LNV_AUDIO_FMT_S16, 48000u, 0);
    LNV_CHECK_OK(lnv_media_player_set_volume(g.player, 0.1f));
    LNV_CHECK_EQ_INT(lnv_media_player_set_audio_output(g.player, hifi, K_TP_MASTER_), LNV_ERR_PRECONDITION);
    LNV_CHECK_OK(lnv_media_player_set_volume(g.player, 1.0f));
    LNV_CHECK_EQ_INT(tp_pos_(&g).content_ns, at);
    tp_change_output_(&g, hifi);
    LNV_CHECK_EQ_INT(tp_pos_(&g).content_ns, at);
    LNV_CHECK_EQ_INT(lnv_media_player_set_volume(g.player, 0.5f), LNV_ERR_PRECONDITION);
    tp_check_goes_on_(&g, at, 300);
    at = tp_pos_(&g).content_ns;
    tp_change_output_(&g, tp_standard_(&g, 0));
    tp_check_goes_on_(&g, at, 300);
    LNV_CHECK_EQ_INT(g.ev[LNV_MEDIA_EVENT_AUDIO_MUTED_FOR_RATE], 0);

    /* At 1.5x only one of them has sound. */
    LNV_CHECK_OK(lnv_media_player_set_rate(g.player, 1.5f));
    tp_run_(&g, 300);
    at = tp_pos_(&g).content_ns;
    tp_change_output_(&g, tp_new_output_(&g, LNV_AUDIO_MODE_BITPERFECT, LNV_AUDIO_FMT_S16, 48000u, 0));
    while (lnv_media_player_poll_event(g.player, &ev)) {
        if (ev.type == LNV_MEDIA_EVENT_AUDIO_MUTED_FOR_RATE && ev.active) muted++;
    }
    LNV_CHECK_EQ_INT(muted, 1);
    LNV_CHECK_OK(lnv_media_player_step_manual(g.player, 0u, UINT32_MAX));
    lnv_sleep_ns(100000000ULL);
    LNV_CHECK(tp_pos_(&g).content_ns >= at + TP_MS(150));
    g.peak = 0.0f;
    tp_run_(&g, 50);
    LNV_CHECK(g.peak == 0.0f);
    generation = tp_pos_(&g).generation;
    tp_change_output_(&g, tp_standard_(&g, 0));
    while (lnv_media_player_poll_event(g.player, &ev)) {
        if (ev.type == LNV_MEDIA_EVENT_AUDIO_MUTED_FOR_RATE && !ev.active) muted++;
    }
    LNV_CHECK_EQ_INT(muted, 2);
    tp_run_(&g, 300);
    LNV_CHECK_EQ_INT(tp_pos_(&g).generation, generation); /* the pictures of a film would not be decoded again */
    LNV_CHECK(g.peak > 0.0f);
    LNV_CHECK_EQ_INT(tp_pos_(&g).clock_source, LNV_MEDIA_CLOCK_AUDIO);
    LNV_CHECK_EQ_INT(g.ev[LNV_MEDIA_EVENT_ERROR], 0);
    tp_close_(&g);

    /* With the worker, which has to let go of the old decoder. */
    tp_open_late_(&g, 0u, 48000u * 5u);
    tp_change_output_(&g, tp_new_output_(&g, LNV_AUDIO_MODE_BITPERFECT, LNV_AUDIO_FMT_S16, 48000u, 0));
    at = tp_pos_(&g).content_ns;
    {
        int i;
        g.peak = 0.0f;
        for (i = 0; i < 3000 && g.peak == 0.0f; ++i) {
            tp_tick_(&g);
            lnv_sleep_ns(2000000ULL);
        }
    }
    LNV_CHECK_NEAR(tp_heard_ns_(&g), at, TP_MS(1));
    tp_close_(&g);
}

/* Out of memory in the middle of the change: the old output goes on. */
static void test_output_change_out_of_memory(void)
{
    static TpRig_ g;
    LnvTrackingAllocator tracker;
    LnvAllocStats st;
    TpDesc_ d = {0};
    LnvResult r = LNV_ERR_OUT_OF_MEMORY;
    LnvAudioOutput *next;
    int n, kind;
    for (kind = 0; kind < 2; ++kind) {
        lnv_tracking_allocator_init(&tracker, lnv_default_allocator());
        d.frames = 48000u * 5u;
        d.div = 8u;
        d.flags = LNV_MEDIA_PLAYER_MANUAL;
        d.alloc = &tracker.iface;
        LNV_REQUIRE(tp_open_(&g, &d));
        LNV_CHECK_OK(lnv_media_player_play(g.player));
        tp_check_goes_on_(&g, 0, 100);
        /* Always the same one: a BITPERFECT output has room for one stream, so none may be left behind there. */
        next = kind == 0 ? tp_standard_(&g, 0)
                         : tp_new_output_(&g, LNV_AUDIO_MODE_BITPERFECT, LNV_AUDIO_FMT_S16, 48000u, 0);
        for (n = 0, r = LNV_ERR_OUT_OF_MEMORY; n < 50 && r != LNV_OK; ++n) {
            lnv_tracking_allocator_fail_after(&tracker, n);
            r = lnv_media_player_set_audio_output(g.player, next, K_TP_MASTER_);
            lnv_tracking_allocator_fail_after(&tracker, -1);
            if (r != LNV_OK) {
                LNV_CHECK_EQ_INT(r, LNV_ERR_OUT_OF_MEMORY);
            } else {
                lnv_audio_output_close(g.out);
                tp_listen_(&g, next);
            }
            tp_check_goes_on_(&g, TP_MS(100 + 20 * n), 20);
        }
        LNV_CHECK_OK(r);
        LNV_CHECK(n >= 3);
        LNV_CHECK_EQ_INT(g.ev[LNV_MEDIA_EVENT_ERROR], 0);
        tp_close_(&g);
        lnv_tracking_allocator_stats(&tracker, &st);
        LNV_CHECK_EQ_INT(st.live_bytes, 0u);
        lnv_tracking_allocator_destroy(&tracker);
    }
}

/* The same with a worker, which has to stop for a new decoder: afterwards it runs again, or the player says that it
 * could not. */
static void test_output_change_out_of_memory_with_the_worker(void)
{
    static TpRig_ g;
    LnvTrackingAllocator tracker;
    LnvAllocStats st;
    TpDesc_ d = {0};
    LnvResult r = LNV_ERR_OUT_OF_MEMORY;
    int n, i, failed = 0;
    lnv_tracking_allocator_init(&tracker, lnv_default_allocator());
    d.frames = 48000u * 20u;
    d.div = 64u;
    d.alloc = &tracker.iface;
    LNV_REQUIRE(tp_open_(&g, &d));
    for (n = 0; n < 50 && r != LNV_OK; ++n) {
        LnvAudioOutput *next = tp_new_output_(&g, LNV_AUDIO_MODE_BITPERFECT, LNV_AUDIO_FMT_S16, 48000u, 0);
        LNV_CHECK_OK(lnv_media_player_play(g.player));
        for (i = 0, g.peak = 0.0f; i < 3000 && g.peak == 0.0f; ++i) { /* the sound is there again after a failure */
            tp_tick_(&g);
            lnv_sleep_ns(1000000ULL);
        }
        LNV_CHECK(g.peak > 0.0f);
        lnv_tracking_allocator_fail_after(&tracker, n);
        r = lnv_media_player_set_audio_output(g.player, next, K_TP_MASTER_);
        lnv_tracking_allocator_fail_after(&tracker, -1);
        if (r == LNV_OK) {
            lnv_audio_output_close(g.out);
            tp_listen_(&g, next);
            break;
        }
        LNV_CHECK_EQ_INT(r, LNV_ERR_OUT_OF_MEMORY);
        lnv_audio_output_close(next);
        LNV_CHECK(g.src->active_decoder != NULL); /* still that of the file */
        if (tp_pos_(&g).state != LNV_MEDIA_PLAYER_PLAYING) { /* no thread: the file has to be opened again */
            LNV_CHECK_EQ_INT(tp_pos_(&g).state, LNV_MEDIA_PLAYER_ERROR);
            failed++;
            lnv_media_player_close(g.player);
            LNV_CHECK_OK(lnv_media_player_open(g.player, g.src));
        }
    }
    LNV_CHECK_OK(r);
    LNV_CHECK(failed > 0);
    for (i = 0, g.peak = 0.0f; i < 3000 && g.peak == 0.0f; ++i) {
        tp_tick_(&g);
        lnv_sleep_ns(1000000ULL);
    }
    LNV_CHECK(g.peak > 0.0f);
    tp_close_(&g);
    lnv_tracking_allocator_stats(&tracker, &st);
    LNV_CHECK_EQ_INT(st.live_bytes, 0u);
    lnv_tracking_allocator_destroy(&tracker);
}

/* What the header of HE-AAC says about rate and channels need not be what the decoder gives. The stream has to have the
 * format of the decoder, and there has to be room for its samples: the track takes a second, and has sound. */
static void test_format_of_the_decoder(void)
{
    static TpRig_ g;
    int k;
    for (k = 0; k < 4; ++k) {
        const int failed = lnv_test_current_failed();
        TpDesc_ d = {0};
        d.flags = LNV_MEDIA_PLAYER_MANUAL;
        d.no_output = k >= 2;
        if (!tp_use_fixture_(&d, "chirp_heaac_44100.m4a", k % 2 != 0)) return;
        LNV_REQUIRE(tp_open_(&g, &d));
        if (d.no_output) tp_change_output_(&g, tp_standard_(&g, 0));
        LNV_CHECK_OK(lnv_media_player_play(g.player));
        tp_run_(&g, 900);
        LNV_CHECK(g.peak > 0.1f);
        LNV_CHECK_EQ_INT(g.ev[LNV_MEDIA_EVENT_ENDED], 0);
        tp_run_(&g, 300);
        LNV_CHECK_EQ_INT(g.ev[LNV_MEDIA_EVENT_ENDED], 1);
        LNV_CHECK_NEAR((double)g.sound_end_ns, 1.0e9, 3.0e7);
        LNV_CHECK_EQ_INT(g.ev[LNV_MEDIA_EVENT_ERROR], 0);
        tp_close_(&g);
        if (lnv_test_current_failed() != failed) printf("  in case %d\n", k);
    }
}

/* The same for a file whose sample entry is wrong. An output takes what the decoder gives, whichever way it came to the
 * file, and refuses what does not fit. */
static void test_output_change_with_a_wrong_header(void)
{
    static const uint32_t says[2][2] = { { 2u, 44100u }, { 1u, 22050u } };
    static TpRig_ g;
    int k;
    for (k = 0; k < 6; ++k) {
        const int failed = lnv_test_current_failed();
        TpDesc_ d = {0};
        LnvAudioOutputDesc od = lnv_audio_output_desc_default();
        LnvAudioOutput *hifi = NULL;
        d.flags = LNV_MEDIA_PLAYER_MANUAL;
        d.no_output = k % 3 != 0;
        if (!tp_use_wrong_alac_(&d, says[k / 3][0], says[k / 3][1])) return;
        LNV_REQUIRE(tp_open_(&g, &d));
        LNV_CHECK_OK(lnv_media_player_play(g.player));
        if (!d.no_output) tp_run_(&g, 300);
        od.mode = LNV_AUDIO_MODE_BITPERFECT;
        od.spec.format = LNV_AUDIO_FMT_S16;
        od.spec.sample_rate = 44100u;
        od.spec.channels = 2u;
        LNV_REQUIRE(lnv_audio_output_open(g.eng, &od, &hifi) == LNV_OK);
        LNV_CHECK_EQ_INT(lnv_media_player_set_audio_output(g.player, hifi, K_TP_MASTER_), LNV_ERR_PRECONDITION);
        lnv_audio_output_close(hifi);
        LNV_CHECK_EQ_INT(tp_pos_(&g).state, LNV_MEDIA_PLAYER_PLAYING);
        LNV_CHECK((g.src->active_decoder != NULL) == !d.no_output);
        if (k % 3 == 2) { /* the mixer takes everything, at the rate of the decoder */
            tp_change_output_(&g, tp_standard_(&g, 0));
            LNV_CHECK_OK(lnv_media_player_seek(g.player, 0, LNV_MEDIA_SEEK_EXACT));
            g.sound_end_ns = g.out_ns;
            tp_run_(&g, 900);
            LNV_CHECK_EQ_INT(g.ev[LNV_MEDIA_EVENT_ENDED], 0);
            tp_run_(&g, 200);
            LNV_CHECK_EQ_INT(g.ev[LNV_MEDIA_EVENT_ENDED], 1);
        } else {
            int64_t at = tp_pos_(&g).content_ns;
            float sound = 0.0f;
            int i, n;
            od.spec.channels = 1u;
            LNV_REQUIRE(lnv_audio_output_open(g.eng, &od, &hifi) == LNV_OK);
            LNV_CHECK_OK(lnv_media_player_set_audio_output(g.player, hifi, K_TP_MASTER_));
            if (d.no_output) at = tp_pos_(&g).content_ns; /* until then the time went on */
            else LNV_CHECK_EQ_INT(tp_pos_(&g).content_ns, at);
            for (i = 0; i < 20; ++i) {
                LNV_CHECK_OK(lnv_media_player_step_manual(g.player, 0u, UINT32_MAX));
                LNV_CHECK_OK(lnv_audio_output_render_offline(hifi, g.block, 441u));
                for (n = 0; n < 441; ++n) sound += (float)abs(((const int16_t *)g.block)[n]) / 32768.0f;
            }
            LNV_CHECK(sound > 100.0f);
            LNV_CHECK_NEAR(tp_pos_(&g).content_ns, at + TP_MS(200), TP_MS(1));
            LNV_CHECK_EQ_INT(tp_pos_(&g).clock_source, LNV_MEDIA_CLOCK_AUDIO);
            LNV_CHECK_OK(lnv_media_player_set_audio_output(g.player, g.out, K_TP_MASTER_));
            lnv_audio_output_close(hifi);
        }
        LNV_CHECK_EQ_INT(g.ev[LNV_MEDIA_EVENT_ERROR], 0);
        tp_close_(&g);
        if (lnv_test_current_failed() != failed) printf("  in case %d\n", k);
    }
}

/* The connection breaks during the change, so the reader cannot go back to where the old decoder was. Then it is there
 * again: the old sound goes on in the right place. */
static void test_output_change_when_the_reader_breaks(void)
{
    static TpRig_ g;
    TpDesc_ d = {0};
    LnvAudioOutput *next;
    int k;
    for (k = 1; k <= 2; ++k) {
        memset(&d, 0, sizeof(d));
        d.frames = 48000u * 10u;
        d.div = 16u;
        d.flags = LNV_MEDIA_PLAYER_MANUAL;
        LNV_REQUIRE(tp_open_(&g, &d));
        LNV_CHECK_OK(lnv_media_player_play(g.player));
        tp_check_goes_on_(&g, 0, 1000);
        next = tp_new_output_(&g, LNV_AUDIO_MODE_BITPERFECT, LNV_AUDIO_FMT_S16, 48000u, 0);
        g.mem.fail_in = (uint32_t)k;
        g.mem.breaks = true;
        LNV_CHECK(lnv_media_player_set_audio_output(g.player, next, K_TP_MASTER_) != LNV_OK);
        LNV_CHECK(g.mem.gone);
        g.mem.gone = false;
        tp_check_goes_on_(&g, TP_MS(1000), 1000); /* longer than what the stream had already */
        LNV_CHECK_EQ_INT(g.ev[LNV_MEDIA_EVENT_ERROR], 0);
        LNV_CHECK_EQ_INT(g.ev[LNV_MEDIA_EVENT_SEEK_COMPLETED], 0);
        lnv_audio_output_close(next);
        tp_close_(&g);
    }
}

static void tp_read_for_a_while_(void *user)
{
    TpRig_ *g = (TpRig_ *)user;
    lnv_mutex_lock(&g->src->reader.at_mutex);
    lnv_atomic_store_u32(&g->mem.busy, 1u, LNV_ORDER_RELEASE);
    lnv_sleep_ns(50000000ULL);
    lnv_atomic_store_u32(&g->mem.busy, 0u, LNV_ORDER_RELEASE);
    lnv_mutex_unlock(&g->src->reader.at_mutex);
}

/* A decoder of the system reads on threads of its own, also after a call to it has returned. This is one of them. */
static void test_output_change_while_somebody_reads(void)
{
    static TpRig_ g;
    TpDesc_ d = {0};
    LnvThread *thread = NULL;
    int i;
    d.frames = 48000u * 5u;
    d.div = 8u;
    d.flags = LNV_MEDIA_PLAYER_MANUAL;
    LNV_REQUIRE(tp_open_(&g, &d));
    LNV_CHECK_OK(lnv_media_player_play(g.player));
    tp_check_goes_on_(&g, 0, 100);
    LNV_REQUIRE(lnv_thread_create(NULL, tp_read_for_a_while_, &g, "reads", &thread) == LNV_OK);
    for (i = 0; i < 2000 && lnv_atomic_load_u32(&g.mem.busy, LNV_ORDER_ACQUIRE) == 0u; ++i) lnv_sleep_ns(1000000ULL);
    tp_change_output_(&g, tp_new_output_(&g, LNV_AUDIO_MODE_BITPERFECT, LNV_AUDIO_FMT_S16, 48000u, 0));
    lnv_thread_join(thread);
    LNV_CHECK_EQ_INT(g.mem.disturbed, 0);
    tp_check_goes_on_(&g, TP_MS(100), 100);
    tp_close_(&g);
}

/* A second decoder that could not be opened has read in the file. The first one must go on where it was. */
static void test_output_change_with_a_read_error(void)
{
    static TpRig_ g;
    TpDesc_ d = {0};
    LnvAudioOutput *next;
    LnvResult r = LNV_ERR_IO;
    int n;
    d.frames = 48000u * 10u;
    d.div = 16u;
    d.flags = LNV_MEDIA_PLAYER_MANUAL;
    LNV_REQUIRE(tp_open_(&g, &d));
    LNV_CHECK_OK(lnv_media_player_play(g.player));
    tp_check_goes_on_(&g, 0, 300);
    next = tp_new_output_(&g, LNV_AUDIO_MODE_BITPERFECT, LNV_AUDIO_FMT_S16, 48000u, 0);
    for (n = 0; n < 50 && r != LNV_OK; ++n) {
        g.mem.fail_in = (uint32_t)n + 1u;
        r = lnv_media_player_set_audio_output(g.player, next, K_TP_MASTER_);
        g.mem.fail_in = 0u;
        if (r == LNV_OK) {
            lnv_audio_output_close(g.out);
            tp_listen_(&g, next);
        }
        /* Longer than what the stream had already. */
        tp_check_goes_on_(&g, TP_MS(300 + 300 * n), 300);
        if (lnv_test_current_failed() > 0) {
            printf("  after an error in read %d\n", n + 1);
            break;
        }
    }
    LNV_CHECK_OK(r);
    LNV_CHECK(n >= 2);
    LNV_CHECK_EQ_INT(g.ev[LNV_MEDIA_EVENT_ERROR], 0);
    if (r != LNV_OK) lnv_audio_output_close(next);
    tp_close_(&g);
}

static void tp_on_gone_(LnvAudioOutput *output, const LnvAudioEvent *event, void *user)
{
    TpRig_ *g = (TpRig_ *)user;
    if (event->kind != LNV_AUDIO_EVENT_DEVICE_DISCONNECTED) return;
    LNV_CHECK(output == g->out);
    tp_change_output_(g, tp_standard_(g, 0));
}

/* The headphones are pulled out. Whether the application has heard of it, has not yet, or is just being told: the
 * sound goes on with the new output from where it was. */
static void test_output_change_after_the_device_went_away(void)
{
    static TpRig_ g;
    int64_t at;
    int round;
    for (round = 0; round < 3; ++round) {
        tp_open_late_(&g, LNV_MEDIA_PLAYER_MANUAL, 48000u * 3u);
        at = tp_pos_(&g).content_ns;
        if (round == 2) {
            g.out->desc.on_event = tp_on_gone_;
            g.out->desc.user = &g;
        }
        lnv_audio_offline_trigger_disconnect_(g.out);
        if (round > 0) LNV_CHECK_OK(lnv_audio_output_poll(g.out));
        if (round == 1) {
            LNV_CHECK_EQ_INT(tp_pos_(&g).state, LNV_MEDIA_PLAYER_PLAYING);
            LNV_CHECK_EQ_INT(tp_pos_(&g).content_ns, at);
        }
        if (round < 2) tp_change_output_(&g, tp_standard_(&g, 0));
        LNV_CHECK_EQ_INT(tp_pos_(&g).content_ns, at);
        tp_check_goes_on_(&g, at, 300);
        LNV_CHECK_EQ_INT(g.ev[LNV_MEDIA_EVENT_ERROR], 0);
        tp_close_(&g);
    }
}

/* What a source that cannot seek has decoded is gone with the old stream: it goes on from there, and only forward. */
static void test_output_change_of_an_unseekable_stream(void)
{
    static TpRig_ g;
    TpDesc_ d = {0};
    LnvAudioOutput *hifi;
    int64_t at;
    d.frames = 48000u * 3u;
    d.div = 8u;
    d.flags = LNV_MEDIA_PLAYER_MANUAL;
    d.unseekable = true;
    LNV_REQUIRE(tp_open_(&g, &d));
    LNV_CHECK_OK(lnv_media_player_play(g.player));
    tp_check_goes_on_(&g, 0, 300);
    hifi = tp_new_output_(&g, LNV_AUDIO_MODE_BITPERFECT, LNV_AUDIO_FMT_S16, 48000u, 0);
    LNV_CHECK_EQ_INT(lnv_media_player_set_audio_output(g.player, hifi, K_TP_MASTER_), LNV_ERR_UNSUPPORTED);
    lnv_audio_output_close(hifi);
    tp_check_goes_on_(&g, TP_MS(300), 100);

    tp_change_output_(&g, tp_standard_(&g, 0));
    tp_tick_(&g);
    at = tp_heard_ns_(&g);
    LNV_CHECK(at >= TP_MS(400) && at <= TP_MS(400 + 342)); /* the ring holds 16384 frames */
    LNV_CHECK_NEAR(tp_pos_(&g).content_ns, at + TP_MS(10), TP_MS(1));
    tp_check_goes_on_(&g, at + TP_MS(10), 200);

    tp_change_output_(&g, NULL);
    lnv_sleep_ns(500000000ULL);
    LNV_CHECK_OK(lnv_media_player_step_manual(g.player, 0u, UINT32_MAX));
    at = tp_pos_(&g).content_ns;
    tp_change_output_(&g, tp_standard_(&g, 0));
    tp_tick_(&g);
    at -= 1000000000LL * (int64_t)g.div / (int64_t)g.rate; /* what is heard is known to `div` frames only */
    LNV_CHECK(tp_heard_ns_(&g) >= at && tp_heard_ns_(&g) <= at + TP_MS(342));
    at = tp_heard_ns_(&g);
    tp_check_goes_on_(&g, at + TP_MS(10), 200);
    tp_run_(&g, 2500);
    LNV_CHECK_EQ_INT(g.ev[LNV_MEDIA_EVENT_ENDED], 1);
    LNV_CHECK_EQ_INT(g.ev[LNV_MEDIA_EVENT_ERROR], 0);
    LNV_CHECK_EQ_INT(tp_pos_(&g).content_ns, TP_MS(3000));
    tp_change_output_(&g, tp_standard_(&g, 0));
    LNV_CHECK_EQ_INT(lnv_media_player_play(g.player), LNV_ERR_UNSUPPORTED); /* as before: it has to be opened again */
    tp_close_(&g);

    /* Before the start the position says so too. */
    LNV_REQUIRE(tp_open_(&g, &d));
    LNV_CHECK_OK(lnv_media_player_step_manual(g.player, 0u, UINT32_MAX));
    tp_change_output_(&g, tp_standard_(&g, 0));
    LNV_CHECK_OK(lnv_media_player_step_manual(g.player, 0u, UINT32_MAX));
    at = tp_pos_(&g).content_ns;
    LNV_CHECK(at > 0 && at <= TP_MS(342));
    LNV_CHECK_OK(lnv_media_player_play(g.player));
    tp_check_goes_on_(&g, at, 100);
    tp_close_(&g);
}

/* The states that something else has to end first. */
static void test_output_change_after_an_error(void)
{
    static TpRig_ g;
    TpDesc_ d = {0};
    d.frames = 48000u * 2u;
    d.div = 8u;
    d.flags = LNV_MEDIA_PLAYER_MANUAL;
    LNV_REQUIRE(tp_open_(&g, &d));
    LNV_CHECK_OK(lnv_media_player_play(g.player));
    tp_run_(&g, 100);
    LNV_CHECK_OK(lnv_media_player_on_device_lost(g.player));
    tp_change_output_(&g, tp_standard_(&g, 0));
    g.peak = 0.0f;
    tp_run_(&g, 50);
    LNV_CHECK(g.peak == 0.0f);
    LNV_CHECK_EQ_INT(tp_pos_(&g).state, LNV_MEDIA_PLAYER_DEVICE_LOST);
    LNV_CHECK_OK(lnv_media_player_on_device_restored(g.player));
    tp_check_goes_on_(&g, TP_MS(100), 100);

    tp_wrap_decoder_(&g, d.frames);
    g_tp_faults_.reads_fail = true;
    tp_run_(&g, 600);
    LNV_CHECK_EQ_INT(tp_pos_(&g).state, LNV_MEDIA_PLAYER_ERROR);
    g_tp_faults_.reads_fail = false;
    tp_change_output_(&g, tp_standard_(&g, 0));
    g.peak = 0.0f;
    tp_run_(&g, 50);
    LNV_CHECK(g.peak == 0.0f);
    LNV_CHECK_EQ_INT(tp_pos_(&g).state, LNV_MEDIA_PLAYER_ERROR);
    LNV_CHECK_EQ_INT(g.ev[LNV_MEDIA_EVENT_ERROR], 1);
    LNV_CHECK_OK(lnv_media_player_stop(g.player));
    LNV_CHECK_OK(lnv_media_player_play(g.player));
    tp_check_goes_on_(&g, 0, 100);
    tp_close_(&g);
}

/* The sound goes to the bus it was told, at first and after a change on the same output. */
static void test_output_bus(void)
{
    static TpRig_ g;
    TpDesc_ d = {0};
    LnvAudioBusDesc bd = lnv_audio_bus_desc_default();
    LnvMediaPlayerDesc pd = lnv_media_player_desc_default();
    LnvAudioBus half;
    d.frames = 48000u * 2u;
    d.div = 8u;
    d.flags = LNV_MEDIA_PLAYER_MANUAL;
    LNV_REQUIRE(tp_open_(&g, &d));
    bd.initial_gain = 0.5f;
    LNV_CHECK_OK(lnv_audio_bus_create(g.out, &bd, &half));
    lnv_media_player_destroy(g.player);
    LNV_CHECK_EQ_U64(pd.audio_bus.id, 0u);
    pd.audio_output = g.out;
    pd.audio_bus = half;
    pd.flags = d.flags;
    LNV_REQUIRE(lnv_media_player_create(g.ctx, &pd, &g.player) == LNV_OK);
    LNV_REQUIRE(lnv_media_player_open(g.player, g.src) == LNV_OK);
    LNV_CHECK_OK(lnv_media_player_play(g.player));
    tp_run_(&g, 210);
    LNV_CHECK_NEAR(tp_frame_of_(&g, g.block[0] * 2.0f), 9600, 8);
    LNV_CHECK_OK(lnv_media_player_select_audio_track(g.player, 0u)); /* a new stream, on the same bus */
    tp_run_(&g, 100);
    LNV_CHECK_NEAR(tp_frame_of_(&g, g.block[0] * 2.0f), 9600 + 480 * 10, 16);

    LNV_CHECK_OK(lnv_media_player_set_audio_output(g.player, g.out, K_TP_MASTER_));
    tp_check_goes_on_(&g, TP_MS(310), 100);
    LNV_CHECK_OK(lnv_media_player_set_audio_output(g.player, g.out, half));
    tp_run_(&g, 100);
    LNV_CHECK_NEAR(tp_frame_of_(&g, g.block[0] * 2.0f), 480 * 50, 16);

    lnv_audio_bus_destroy(g.out, half); /* the engine moves the stream to the master bus */
    tp_run_(&g, 50);
    LNV_CHECK_EQ_INT(lnv_media_player_open(g.player, g.src), LNV_ERR_BUSY); /* it is open */
    lnv_media_player_close(g.player);
    LNV_CHECK_EQ_INT(lnv_media_player_open(g.player, g.src), LNV_ERR_STALE_HANDLE);
    LNV_CHECK_OK(lnv_media_player_set_audio_output(g.player, g.out, K_TP_MASTER_));
    LNV_CHECK_OK(lnv_media_player_open(g.player, g.src));
    LNV_CHECK_OK(lnv_media_player_play(g.player));
    tp_check_goes_on_(&g, 0, 100);
    tp_close_(&g);
}

/* Real callback threads, the worker and an owner who cannot decide: nobody may touch what is gone. For the sanitizers. */
static void test_output_change_over_and_over(void)
{
    static TpRig_ g;
    TpDesc_ d = {0};
    LnvAudioEngine *null_eng = NULL;
    LnvAudioOutput *out = NULL;
    int i;
    d.frames = 48000u * 2u;
    d.div = 8u;
    d.flags = LNV_MEDIA_PLAYER_LOOP;
    LNV_REQUIRE(tp_open_(&g, &d));
    LNV_REQUIRE(lnv_audio_engine_create_null_for_test_(g.ctx, &null_eng) == LNV_OK);
    LNV_CHECK_OK(lnv_media_player_play(g.player));
    for (i = 0; i < 60; ++i) {
        LnvAudioOutputDesc od = lnv_audio_output_desc_default();
        LnvAudioOutput *next = NULL;
        od.spec.format = LNV_AUDIO_FMT_F32;
        od.spec.sample_rate = i % 3 == 0 ? 44100u : 48000u;
        od.spec.channels = 2u;
        if (i % 5 != 4) LNV_CHECK_OK(lnv_audio_output_open(null_eng, &od, &next));
        LNV_REQUIRE(lnv_media_player_set_audio_output(g.player, next, K_TP_MASTER_) == LNV_OK);
        if (out != NULL) lnv_audio_output_close(out);
        out = next;
        if (i % 7 == 1) LNV_CHECK_OK(lnv_media_player_seek(g.player, TP_MS(100 * (i % 10)), LNV_MEDIA_SEEK_EXACT));
        if (i % 11 == 2) LNV_CHECK_OK(lnv_media_player_set_rate(g.player, 1.5f));
        if (i % 11 == 6) LNV_CHECK_OK(lnv_media_player_set_rate(g.player, 3.0f));
        if (i % 11 == 9) LNV_CHECK_OK(lnv_media_player_set_rate(g.player, 1.0f));
        lnv_sleep_ns(1000000ULL * (uint64_t)(i % 6));
        if (out != NULL) (void)lnv_audio_output_poll(out);
        tp_drain_(&g);
    }
    LNV_CHECK_EQ_INT(g.ev[LNV_MEDIA_EVENT_ERROR], 0);
    LNV_CHECK_EQ_INT(tp_pos_(&g).state, LNV_MEDIA_PLAYER_PLAYING);
    tp_change_output_(&g, tp_standard_(&g, 0)); /* and it still plays: g.out was the first one */
    if (out != NULL) lnv_audio_output_close(out);
    LNV_CHECK_OK(lnv_media_player_set_rate(g.player, 1.0f));
    g.peak = 0.0f;
    for (i = 0; i < 3000 && g.peak == 0.0f; ++i) {
        tp_tick_(&g);
        lnv_sleep_ns(2000000ULL);
    }
    LNV_CHECK(g.peak > 0.0f);
    tp_run_(&g, 30);
    LNV_CHECK_NEAR(tp_pos_(&g).content_ns, tp_heard_ns_(&g) + TP_MS(10), TP_MS(11));
    lnv_media_player_destroy(g.player);
    g.player = NULL;
    lnv_audio_engine_destroy(null_eng);
    tp_close_(&g);
}

/* Items have no numbers yet that an application could give them. */
static void test_item_id_of_an_open_file(void)
{
    static TpRig_ g;
    TpDesc_ d = {0};
    LnvMediaPosition pos;
    LnvMediaPlayerEvent ev;
    uint32_t n = 0u;
    d.frames = 4800u;
    d.flags = LNV_MEDIA_PLAYER_MANUAL;
    LNV_REQUIRE(tp_open_(&g, &d));
    memset(&pos, 0xff, sizeof(pos));
    LNV_CHECK_OK(lnv_media_player_position(g.player, &pos));
    LNV_CHECK_EQ_U64(pos.item_id, 0u);
    memset(&ev, 0xff, sizeof(ev));
    while (lnv_media_player_poll_event(g.player, &ev)) {
        LNV_CHECK_EQ_U64(ev.item_id, 0u);
        memset(&ev, 0xff, sizeof(ev));
        n++;
    }
    LNV_CHECK(n > 0u);
    tp_close_(&g);
}

/* The same with a decoder of the system: the second one opens while the first still has the file. */
static void test_output_change_to_bitperfect_with_alac(void)
{
#if !defined(LNV_TEST_MEDIA_PLATFORM)
    printf("  [skip] no platform decoder for ALAC\n");
#else
    static TpRig_ g;
    static int16_t want[44100], got[441 * 60];
    LnvAudioEngineDesc ed = lnv_audio_engine_desc_default();
    LnvAudioOutputDesc od = lnv_audio_output_desc_default();
    LnvMediaPlayerDesc pd = lnv_media_player_desc_default();
    LnvMediaAudioDecoderDesc ad = lnv_media_audio_decoder_desc_default();
    LnvMediaAudioDecoder *dec = NULL;
    LnvAudioOutput *next = NULL;
    uint32_t n = 0u, some = 1u, i;
    LnvResult r;
    memset(&g, 0, sizeof(g));
    g.rate = 44100u;
    LNV_REQUIRE(lnv_context_create(NULL, &g.ctx) == LNV_OK);
    ed.flags |= LNV_AUDIO_ENGINE_OFFLINE;
    LNV_REQUIRE(lnv_audio_engine_create(g.ctx, &ed, &g.eng) == LNV_OK);
    tp_listen_(&g, tp_standard_(&g, 0));
    r = lnv_media_source_open_fs(g.ctx, NULL, LNV_MEDIA_FIXTURES_DIR "/chirp_alac_44100.m4a", NULL, &g.src);
    if (r == LNV_ERR_UNSUPPORTED) {
        printf("  [skip] no decoder for ALAC\n");
        tp_close_(&g);
        return;
    }
    LNV_REQUIRE(r == LNV_OK);
    LNV_REQUIRE(lnv_media_audio_decoder_create(g.src, &ad, &dec) == LNV_OK);
    LNV_REQUIRE(g.src->track.native_spec.format == LNV_AUDIO_FMT_S16 && g.src->track.native_spec.channels == 1u);
    for (; n < 44100u && some > 0u; n += some) {
        LNV_REQUIRE(lnv_media_audio_decoder_read_frames(dec, want + n, 44100u - n, &some) == LNV_OK);
    }
    LNV_REQUIRE(n == 44100u);
    lnv_media_audio_decoder_destroy(dec);

    pd.audio_output = g.out;
    pd.flags = LNV_MEDIA_PLAYER_MANUAL;
    LNV_REQUIRE(lnv_media_player_create(g.ctx, &pd, &g.player) == LNV_OK);
    LNV_REQUIRE(lnv_media_player_open(g.player, g.src) == LNV_OK);
    LNV_CHECK_OK(lnv_media_player_play(g.player));
    for (i = 0u; i < 20u; ++i) {
        LNV_CHECK_OK(lnv_media_player_step_manual(g.player, 0u, UINT32_MAX));
        LNV_CHECK_OK(lnv_audio_output_render_offline(g.out, g.block, 441u));
    }
    od.mode = LNV_AUDIO_MODE_BITPERFECT;
    od.spec.format = LNV_AUDIO_FMT_S16;
    od.spec.channels = 1u;
    od.spec.sample_rate = 44100u;
    LNV_REQUIRE(lnv_audio_output_open(g.eng, &od, &next) == LNV_OK);
    tp_change_output_(&g, next);
    for (i = 0u; i < 60u; ++i) {
        LNV_CHECK_OK(lnv_media_player_step_manual(g.player, 0u, UINT32_MAX));
        LNV_CHECK_OK(lnv_audio_output_render_offline(g.out, got + i * 441u, 441u));
    }
    LNV_CHECK(memcmp(got, want + 20u * 441u, sizeof(got)) == 0);
    LNV_CHECK_EQ_INT(tp_pos_(&g).clock_source, LNV_MEDIA_CLOCK_AUDIO);
    LNV_CHECK_NEAR(tp_pos_(&g).content_ns, TP_MS(800), 1000);
    tp_close_(&g);
#endif
}

#if defined(LNV_TEST_MEDIA_PLATFORM)
static const LnvMediaVideoDecoderVtbl_ *g_tp_video_real_;
static uint32_t g_tp_video_seeks_;

static LnvResult tp_count_read_(LnvMediaVideoDecoder *dec, LnvMediaVideoFrame **out_frame)
{
    return g_tp_video_real_->read_frame(dec, out_frame);
}

static LnvResult tp_count_seek_(LnvMediaVideoDecoder *dec, int64_t target_ns, LnvMediaSeekMode mode, int64_t *out_actual_ns)
{
    g_tp_video_seeks_++;
    return g_tp_video_real_->seek(dec, target_ns, mode, out_actual_ns);
}

static void tp_count_destroy_(LnvMediaVideoDecoder *dec)
{
    dec->vtbl = g_tp_video_real_;
    dec->vtbl->destroy(dec);
}

static const LnvMediaVideoDecoderVtbl_ K_TP_COUNT_VTBL_ = { tp_count_read_, tp_count_seek_, tp_count_destroy_ };
#endif

/* Other headphones for a film: the pictures go on, every one of them, and sound and time stay together. */
static void test_output_change_of_a_film(void)
{
#if !defined(LNV_TEST_MEDIA_PLATFORM)
    printf("  [skip] no platform decoder for AAC\n");
#else
    static TpRig_ g;
    LnvAudioEngineDesc ed = lnv_audio_engine_desc_default();
    LnvMediaPlayerDesc pd = lnv_media_player_desc_default();
    LnvMediaVideoDecoder *vd;
    int64_t last_pts = -1, at;
    uint32_t shown = 0u, generation;
    int i;
    memset(&g, 0, sizeof(g));
    g.rate = 44100u;
    g.manual = false; /* this test steps by itself, with pictures */
    LNV_REQUIRE(lnv_context_create(NULL, &g.ctx) == LNV_OK);
    ed.flags |= LNV_AUDIO_ENGINE_OFFLINE;
    LNV_REQUIRE(lnv_audio_engine_create(g.ctx, &ed, &g.eng) == LNV_OK);
    tp_listen_(&g, tp_standard_(&g, TP_MS(100)));
    LNV_REQUIRE(lnv_media_source_open_fs(g.ctx, NULL, LNV_MEDIA_FIXTURES_DIR "/av1_aac_numbered.mp4", NULL, &g.src) ==
                LNV_OK);
    pd.audio_output = g.out;
    pd.flags = LNV_MEDIA_PLAYER_MANUAL | LNV_MEDIA_PLAYER_NO_HARDWARE_VIDEO;
    LNV_REQUIRE(lnv_media_player_create(g.ctx, &pd, &g.player) == LNV_OK);
    if (g.src->track_count == 0u) { /* then the film is silent, and the output does not matter */
        printf("  [skip] no decoder for the AAC track\n");
        tp_close_(&g);
        return;
    }
    LNV_REQUIRE(lnv_media_player_open(g.player, g.src) == LNV_OK);
    vd = lnv_media_player_video_decoder_for_test_(g.player);
    LNV_REQUIRE(vd != NULL);
    g_tp_video_seeks_ = 0u;
    g_tp_video_real_ = vd->vtbl;
    vd->vtbl = &K_TP_COUNT_VTBL_;
    LNV_CHECK_OK(lnv_media_player_play(g.player));
    generation = tp_pos_(&g).generation;
    for (i = 0; i < 300 && g.ev[LNV_MEDIA_EVENT_ENDED] == 0u; ++i) {
        LnvMediaPresentedFrame f;
        LNV_CHECK_OK(lnv_media_player_step_manual(g.player, 4u, UINT32_MAX));
        if (i == 70 || i == 71 || i == 100) {
            at = tp_pos_(&g).content_ns;
            tp_change_output_(&g, tp_standard_(&g, i == 100 ? 0 : TP_MS(100)));
            LNV_CHECK_EQ_INT(tp_pos_(&g).content_ns, at);
        }
        tp_tick_(&g);
        memset(&f, 0, sizeof(f));
        LNV_CHECK_OK(lnv_media_player_acquire_frame(g.player, 0, &f));
        if (!f.changed) continue;
        LNV_CHECK(f.pts_ns > last_pts);
        last_pts = f.pts_ns;
        shown++;
    }
    LNV_CHECK_EQ_INT(g.ev[LNV_MEDIA_EVENT_ENDED], 1);
    LNV_CHECK_EQ_INT(shown, 50);
    LNV_CHECK_EQ_INT(g_tp_video_seeks_, 0);
    LNV_CHECK_EQ_INT(tp_pos_(&g).generation, generation);
    tp_close_(&g);
#endif
}

/* ---- play / stop / seek --------------------------------------------------------------------- */

static void test_second_play_changes_nothing(void)
{
    static TpRig_ g;
    TpDesc_ d = {0};
    int64_t before;
    d.frames = 48000u * 9u;
    d.div = 16u;
    d.flags = LNV_MEDIA_PLAYER_MANUAL;
    LNV_REQUIRE(tp_open_(&g, &d));
    LNV_CHECK_OK(lnv_media_player_set_rate(g.player, 3.0f));
    LNV_CHECK_OK(lnv_media_player_play(g.player));
    lnv_sleep_ns(50000000ULL);
    before = tp_pos_(&g).content_ns;
    LNV_CHECK(before >= TP_MS(140));
    LNV_CHECK_OK(lnv_media_player_play(g.player));
    LNV_CHECK(tp_pos_(&g).content_ns >= before);
    tp_close_(&g);
}

/* SEEK_COMPLETED answers seek(), and only seek(). */
static void test_seek_completed_only_for_seeks(void)
{
    static TpRig_ g;
    TpDesc_ d = {0};
    d.frames = 24000u;
    d.flags = LNV_MEDIA_PLAYER_MANUAL;
    LNV_REQUIRE(tp_open_(&g, &d));
    LNV_CHECK_OK(lnv_media_player_play(g.player));
    tp_run_(&g, 300);
    LNV_CHECK_OK(lnv_media_player_stop(g.player));
    LNV_CHECK_EQ_INT(tp_pos_(&g).content_ns, 0);
    tp_check_silence_(&g, 100);
    LNV_CHECK_EQ_INT(tp_pos_(&g).state, LNV_MEDIA_PLAYER_READY);
    LNV_CHECK_OK(lnv_media_player_play(g.player));
    tp_tick_(&g);
    LNV_CHECK_EQ_INT(tp_heard_ns_(&g), 0);
    tp_run_(&g, 700);
    LNV_CHECK_EQ_INT(g.ev[LNV_MEDIA_EVENT_ENDED], 1);
    LNV_CHECK_OK(lnv_media_player_play(g.player)); /* replay */
    tp_run_(&g, 100);
    LNV_CHECK_EQ_INT(g.ev[LNV_MEDIA_EVENT_SEEK_COMPLETED], 0);

    LNV_CHECK_OK(lnv_media_player_seek(g.player, TP_MS(300), LNV_MEDIA_SEEK_EXACT));
    tp_run_(&g, 50);
    LNV_CHECK_EQ_INT(g.ev[LNV_MEDIA_EVENT_SEEK_COMPLETED], 1);

    /* A seek that another request overtakes is still answered. */
    LNV_CHECK_OK(lnv_media_player_seek(g.player, TP_MS(100), LNV_MEDIA_SEEK_EXACT));
    LNV_CHECK_OK(lnv_media_player_stop(g.player));
    tp_run_(&g, 50);
    LNV_CHECK_EQ_INT(g.ev[LNV_MEDIA_EVENT_SEEK_COMPLETED], 2);
    LNV_CHECK_EQ_INT(tp_pos_(&g).content_ns, 0);
    tp_close_(&g);
}

/* A stream that cannot rewind: stop() stops, and play() says that it has to be opened again. */
static void test_stop_of_an_unseekable_stream(void)
{
    static TpRig_ g;
    TpDesc_ d = {0};
    d.frames = 24000u;
    d.flags = LNV_MEDIA_PLAYER_MANUAL;
    d.unseekable = true;
    LNV_REQUIRE(tp_open_(&g, &d));
    LNV_CHECK_OK(lnv_media_player_stop(g.player)); /* nothing played yet: still at the start */
    LNV_CHECK_OK(lnv_media_player_play(g.player));
    tp_run_(&g, 200);
    LNV_CHECK(g.peak > 0.0f);
    LNV_CHECK_OK(lnv_media_player_stop(g.player));
    tp_check_silence_(&g, 100);
    LNV_CHECK_EQ_INT(g.ev[LNV_MEDIA_EVENT_ERROR], 0);
    LNV_CHECK_EQ_INT(tp_pos_(&g).state, LNV_MEDIA_PLAYER_READY);
    LNV_CHECK_EQ_INT(tp_pos_(&g).content_ns, 0);
    LNV_CHECK_EQ_INT(lnv_media_player_play(g.player), LNV_ERR_UNSUPPORTED);
    LNV_CHECK_EQ_INT(tp_pos_(&g).state, LNV_MEDIA_PLAYER_READY);
    tp_close_(&g);

    LNV_REQUIRE(tp_open_(&g, &d));
    LNV_CHECK_OK(lnv_media_player_play(g.player));
    tp_run_(&g, 100);
    LNV_CHECK_OK(lnv_media_player_set_rate(g.player, 3.0f));
    tp_run_(&g, 50);
    LNV_CHECK_OK(lnv_media_player_set_rate(g.player, 1.0f)); /* asks for a seek of its own */
    LNV_CHECK_OK(lnv_media_player_stop(g.player));
    tp_run_(&g, 50);
    LNV_CHECK_EQ_INT(tp_pos_(&g).content_ns, 0);
    tp_close_(&g);

    LNV_REQUIRE(tp_open_(&g, &d));
    LNV_CHECK_OK(lnv_media_player_play(g.player));
    tp_run_(&g, 800);
    LNV_CHECK_EQ_INT(g.ev[LNV_MEDIA_EVENT_ENDED], 1);
    LNV_CHECK_EQ_INT(lnv_media_player_play(g.player), LNV_ERR_UNSUPPORTED);
    LNV_CHECK_EQ_INT(tp_pos_(&g).state, LNV_MEDIA_PLAYER_ENDED);
    tp_close_(&g);
}

/* After a silent rate the sound has to catch up by decoding, which takes a while. stop() in the meantime wins. */
static void test_stop_while_the_sound_catches_up(void)
{
    static TpRig_ g;
    TpDesc_ d = {0};
    uint32_t at;
    int i;
    d.frames = 48000u * 9u;
    d.div = 16u;
    d.unseekable = true;
    LNV_REQUIRE(tp_open_(&g, &d));
    LNV_CHECK_OK(lnv_media_player_play(g.player));
    tp_run_(&g, 50);
    LNV_CHECK_OK(lnv_media_player_set_rate(g.player, 3.0f));
    at = lnv_atomic_load_u32(&g.mem.reached, LNV_ORDER_ACQUIRE) + 1u;
    lnv_atomic_store_u32(&g.mem.hold_at, at, LNV_ORDER_RELEASE);
    lnv_sleep_ns(500000000ULL); /* 1.5 s of the track, none of it decoded */
    LNV_CHECK_OK(lnv_media_player_set_rate(g.player, 1.0f));
    at = lnv_atomic_load_u32(&g.mem.reached, LNV_ORDER_ACQUIRE) + 60000u; /* more than one read of the worker */
    lnv_atomic_store_u32(&g.mem.held, 0u, LNV_ORDER_RELEASE);
    lnv_atomic_store_u32(&g.mem.hold_at, at, LNV_ORDER_RELEASE);
    for (i = 0; i < 2000 && (lnv_atomic_load_u32(&g.mem.reached, LNV_ORDER_ACQUIRE) < at ||
                             lnv_atomic_load_u32(&g.mem.held, LNV_ORDER_ACQUIRE) == 0u); ++i) {
        lnv_sleep_ns(1000000ULL);
    }
    LNV_CHECK_EQ_INT(lnv_atomic_load_u32(&g.mem.held, LNV_ORDER_ACQUIRE), 1);
    LNV_CHECK_OK(lnv_media_player_stop(g.player));
    LNV_CHECK_EQ_INT(tp_pos_(&g).content_ns, 0);
    lnv_atomic_store_u32(&g.mem.hold_at, 0u, LNV_ORDER_RELEASE);
    for (i = 0; i < 100; ++i) {
        lnv_sleep_ns(1000000ULL);
        LNV_CHECK_EQ_INT(tp_pos_(&g).content_ns, 0);
    }
    LNV_CHECK_EQ_INT(tp_pos_(&g).state, LNV_MEDIA_PLAYER_READY);
    tp_close_(&g);
}

/* The slider must not jump back between seek() and the moment the worker carries it out. */
static void test_position_right_after_seek(void)
{
    static TpRig_ g;
    TpDesc_ d = {0};
    d.frames = 48000u * 2u;
    d.div = 4u;
    d.flags = LNV_MEDIA_PLAYER_MANUAL;
    LNV_REQUIRE(tp_open_(&g, &d));
    LNV_CHECK_OK(lnv_media_player_play(g.player));
    tp_run_(&g, 300);
    LNV_CHECK_OK(lnv_media_player_seek(g.player, TP_MS(1500), LNV_MEDIA_SEEK_EXACT));
    LNV_CHECK_EQ_INT(tp_pos_(&g).content_ns, TP_MS(1500));
    LNV_CHECK_OK(lnv_audio_output_render_offline(g.out, g.block, 480u)); /* the old sound still runs */
    LNV_CHECK_EQ_INT(tp_pos_(&g).content_ns, TP_MS(1500));
    tp_tick_(&g);
    LNV_CHECK_EQ_INT(tp_heard_ns_(&g), TP_MS(1500));
    tp_run_(&g, 100);
    LNV_CHECK_NEAR(tp_pos_(&g).content_ns, tp_heard_ns_(&g), TP_MS(11));
    tp_close_(&g);
}
#endif /* LNV_HAS_AUDIO */

/* ---- Video loop ----------------------------------------------------------------------------- */

/* Every round of a looping clip shows all of its 30 frames, up to the last one. */
static void test_video_loop_shows_every_frame(void)
{
#if !defined(LNV_TEST_MEDIA_DAV1D)
    printf("  SKIP media.player.video_loop_shows_every_frame: LNV_MEDIA_CODEC_AV1=OFF\n");
#else
    LnvContext *ctx = NULL;
    LnvMediaSource *src = NULL;
    LnvMediaPlayer *player = NULL;
    LnvMediaPlayerDesc pd = lnv_media_player_desc_default();
    char path[512];
    int round;

    snprintf(path, sizeof(path), "%s/%s", LNV_MEDIA_FIXTURES_DIR, "av1_bt709_8bit_gop15.ivf");
    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_media_source_open_fs(ctx, NULL, path, NULL, &src) == LNV_OK);
    pd.flags = LNV_MEDIA_PLAYER_MANUAL | LNV_MEDIA_PLAYER_LOOP | LNV_MEDIA_PLAYER_NO_HARDWARE_VIDEO;
    LNV_REQUIRE(lnv_media_player_create(ctx, &pd, &player) == LNV_OK);
    LNV_REQUIRE(lnv_media_player_open(player, src) == LNV_OK);
    LNV_REQUIRE(lnv_media_player_step_manual(player, 4u, 0u) == LNV_OK);
    LNV_REQUIRE(lnv_media_player_play(player) == LNV_OK);

    for (round = 0; round < 3; ++round) {
        LnvMediaPosition pos;
        LnvMediaPresentedFrame pf;
        uint32_t gen, shown = 0u, tick;
        int64_t t0, last_pts = -1;
        LNV_REQUIRE(lnv_media_player_position(player, &pos) == LNV_OK);
        gen = pos.generation;
        t0 = pos.host_time_ns - pos.content_ns; /* when this round began */
        for (tick = 0u; tick < 200u; ++tick) {  /* a 100 Hz display; the clip runs at 30 Hz */
            LNV_REQUIRE(lnv_media_player_step_manual(player, 2u, 0u) == LNV_OK);
            LNV_REQUIRE(lnv_media_player_position(player, &pos) == LNV_OK);
            if (pos.generation != gen) break;
            LNV_REQUIRE(lnv_media_player_acquire_frame(player, t0 + TP_MS(10) * (int64_t)(tick + 1u), &pf) == LNV_OK);
            if (pf.changed) {
                shown++;
                last_pts = pf.pts_ns;
            }
        }
        LNV_CHECK_EQ_INT(shown, 30u);
        LNV_CHECK_NEAR((double)last_pts / 1e6, 966.7, 1.0);
        LNV_CHECK(tick >= 99u && tick <= 103u); /* the last frame stays for its full 33 ms */
    }
    lnv_media_player_destroy(player);
    lnv_media_source_destroy(src);
    lnv_context_destroy(ctx);
#endif
}

/* An application may play a clip for its sound and never fetch a picture. It still ends, and the last one is there. */
static void test_video_nobody_fetches_still_ends(void)
{
#if !defined(LNV_TEST_MEDIA_DAV1D)
    printf("  SKIP media.player.video_nobody_fetches_still_ends: LNV_MEDIA_CODEC_AV1=OFF\n");
#else
    LnvContext *ctx = NULL;
    LnvMediaSource *src = NULL;
    LnvMediaPlayer *player = NULL;
    LnvMediaPlayerDesc pd = lnv_media_player_desc_default();
    LnvMediaPresentedFrame pf;
    LnvMediaPosition pos;
    char path[512];
    int64_t t0;
    int i;

    snprintf(path, sizeof(path), "%s/%s", LNV_MEDIA_FIXTURES_DIR, "av1_bt709_8bit_gop15.ivf");
    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_media_source_open_fs(ctx, NULL, path, NULL, &src) == LNV_OK);
    pd.flags = LNV_MEDIA_PLAYER_NO_HARDWARE_VIDEO;
    LNV_REQUIRE(lnv_media_player_create(ctx, &pd, &player) == LNV_OK);
    LNV_REQUIRE(lnv_media_player_open(player, src) == LNV_OK);
    LNV_REQUIRE(lnv_media_player_play(player) == LNV_OK);
    t0 = lnv_time_now_ns();
    memset(&pos, 0, sizeof(pos));
    for (i = 0; i < 2000 && pos.state != LNV_MEDIA_PLAYER_ENDED; ++i) {
        lnv_sleep_ns(5000000ULL);
        LNV_REQUIRE(lnv_media_player_position(player, &pos) == LNV_OK);
    }
    LNV_CHECK_EQ_INT(pos.state, LNV_MEDIA_PLAYER_ENDED);
    LNV_CHECK(lnv_time_now_ns() - t0 >= TP_MS(990));
    LNV_CHECK_OK(lnv_media_player_acquire_frame(player, lnv_time_now_ns(), &pf));
    LNV_CHECK(pf.has_frame);
    LNV_CHECK_NEAR((double)pf.pts_ns / 1e6, 966.7, 1.0);
    lnv_media_player_destroy(player);
    lnv_media_source_destroy(src);
    lnv_context_destroy(ctx);
#endif
}

/* A progress bar that is updated four times a second must not hold up the end of a clip of one second. */
static void test_video_with_a_slow_timer(void)
{
#if !defined(LNV_TEST_MEDIA_DAV1D)
    printf("  SKIP media.player.video_with_a_slow_timer: LNV_MEDIA_CODEC_AV1=OFF\n");
#else
    LnvContext *ctx = NULL;
    LnvMediaSource *src = NULL;
    LnvMediaPlayer *player = NULL;
    LnvMediaPlayerDesc pd = lnv_media_player_desc_default();
    LnvMediaPresentedFrame pf;
    LnvMediaPosition pos;
    char path[512];
    int i;

    snprintf(path, sizeof(path), "%s/%s", LNV_MEDIA_FIXTURES_DIR, "av1_bt709_8bit_gop15.ivf");
    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_media_source_open_fs(ctx, NULL, path, NULL, &src) == LNV_OK);
    pd.flags = LNV_MEDIA_PLAYER_NO_HARDWARE_VIDEO;
    LNV_REQUIRE(lnv_media_player_create(ctx, &pd, &player) == LNV_OK);
    LNV_REQUIRE(lnv_media_player_open(player, src) == LNV_OK);
    LNV_REQUIRE(lnv_media_player_play(player) == LNV_OK);
    memset(&pos, 0, sizeof(pos));
    for (i = 0; i < 20 && pos.state != LNV_MEDIA_PLAYER_ENDED; ++i) {
        lnv_sleep_ns(250000000ULL);
        LNV_REQUIRE(lnv_media_player_position(player, &pos) == LNV_OK);
    }
    LNV_CHECK_EQ_INT(pos.state, LNV_MEDIA_PLAYER_ENDED);
    LNV_CHECK(i >= 4 && i <= 7); /* with the four queued frames as the limit it took 10 */
    LNV_CHECK_OK(lnv_media_player_acquire_frame(player, lnv_time_now_ns(), &pf));
    LNV_CHECK(pf.has_frame);
    LNV_CHECK_NEAR((double)pf.pts_ns / 1e6, 966.7, 1.0);
    lnv_media_player_destroy(player);
    lnv_media_source_destroy(src);
    lnv_context_destroy(ctx);
#endif
}

/* A fast forward that cannot keep up shows key frames only. An owner that looks seldom must not make the worker decode
 * the same one again and again until then. */
#if defined(LNV_TEST_MEDIA_DAV1D)
typedef struct CountedReader_ {
    uint8_t  data[8192];
    size_t   size;
    size_t   pos;
    uint32_t reads;
    /* The owner moves its slider at the read with this number, and at all that follow if `drag`. 0: never. */
    LnvMediaPlayer *player;
    uint32_t        seek_at;
    bool            drag;
    int64_t         seek_to_ns; /* below 0: it is the stop button */
} CountedReader_;

static int64_t cr_read_(void *user, void *out_buf, size_t bytes)
{
    CountedReader_ *c = (CountedReader_ *)user;
    size_t left = c->pos < c->size ? c->size - c->pos : 0u;
    size_t n = bytes < left ? bytes : left;
    if (n > 0u) memcpy(out_buf, c->data + c->pos, n);
    c->pos += n;
    c->reads++;
    if (c->seek_at != 0u && (c->reads == c->seek_at || (c->drag && c->reads > c->seek_at))) {
        LNV_CHECK_OK(c->seek_to_ns < 0 ? lnv_media_player_stop(c->player)
                                       : lnv_media_player_seek(c->player, c->seek_to_ns, LNV_MEDIA_SEEK_EXACT));
    }
    return (int64_t)n;
}

static int64_t cr_seek_(void *user, int64_t offset, LnvMediaSeekOrigin origin)
{
    CountedReader_ *c = (CountedReader_ *)user;
    int64_t to = offset + (origin == LNV_MEDIA_SEEK_CUR ? (int64_t)c->pos : origin == LNV_MEDIA_SEEK_END ? (int64_t)c->size : 0);
    if (to < 0) return -1;
    c->pos = (size_t)to;
    return to;
}

static int64_t cr_size_(void *user) { return (int64_t)((CountedReader_ *)user)->size; }
#endif

static void test_key_frames_for_a_slow_owner(void)
{
#if !defined(LNV_TEST_MEDIA_DAV1D)
    printf("  SKIP media.player.key_frames_for_a_slow_owner: LNV_MEDIA_CODEC_AV1=OFF\n");
#else
    static CountedReader_ c;
    LnvContext *ctx = NULL;
    LnvMediaSource *src = NULL;
    LnvMediaPlayer *player = NULL;
    LnvMediaPlayerDesc pd = lnv_media_player_desc_default();
    LnvMediaPresentedFrame pf;
    LnvMediaPlayerEvent ev;
    LnvMediaPosition pos;
    LnvMediaReader reader;
    char path[512];
    bool key_frames = false, ended = false;
    uint32_t n;
    FILE *fp;

    snprintf(path, sizeof(path), "%s/%s", LNV_MEDIA_FIXTURES_DIR, "av1_bt709_8bit_gop15.ivf");
    fp = fopen(path, "rb");
    LNV_REQUIRE(fp != NULL);
    memset(&c, 0, sizeof(c));
    c.size = fread(c.data, 1u, sizeof(c.data), fp);
    (void)fclose(fp);
    LNV_REQUIRE(c.size > 0u && c.size < sizeof(c.data));
    memset(&reader, 0, sizeof(reader));
    reader.size = (uint32_t)sizeof(reader);
    reader.user = &c;
    reader.read = cr_read_;
    reader.seek = cr_seek_;
    reader.total_size = cr_size_;
    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_media_source_open_reader(ctx, &reader, NULL, &src) == LNV_OK);
    pd.flags = LNV_MEDIA_PLAYER_MANUAL | LNV_MEDIA_PLAYER_NO_HARDWARE_VIDEO;
    LNV_REQUIRE(lnv_media_player_create(ctx, &pd, &player) == LNV_OK);
    LNV_REQUIRE(lnv_media_player_open(player, src) == LNV_OK);
    LNV_CHECK_OK(lnv_media_player_set_rate(player, 4.0f));
    LNV_CHECK_OK(lnv_media_player_play(player));
    LNV_CHECK_OK(lnv_media_player_position(player, &pos));
    LNV_CHECK_OK(lnv_media_player_step_manual(player, 1u, 0u));
    LNV_CHECK_OK(lnv_media_player_acquire_frame(player, pos.host_time_ns + 100000000LL, &pf));
    LNV_CHECK_OK(lnv_media_player_step_manual(player, 1u, 0u));
    LNV_CHECK_OK(lnv_media_player_acquire_frame(player, pos.host_time_ns + 120000000LL, &pf));
    while (lnv_media_player_poll_event(player, &ev)) {
        if (ev.type == LNV_MEDIA_EVENT_KEYFRAME_FALLBACK) key_frames = ev.active;
    }
    LNV_CHECK(key_frames);
    LNV_CHECK_OK(lnv_media_player_position(player, &pos));
    c.reads = 0u;
    LNV_CHECK_OK(lnv_media_player_step_manual(player, 100u, 0u));
    if (pos.content_ns < 450000000LL) LNV_CHECK_EQ_U64(c.reads, 0u); /* the next key frame, at 500 ms, is not due */

    /* Behind the end: it does not go through the pictures after the last key frame a queue at a time. */
    lnv_sleep_ns((pos.duration_ns - pos.content_ns) / 4 + 20000000LL);
    for (n = 0u; n < 20u && !ended; ++n) {
        LNV_CHECK_OK(lnv_media_player_position(player, &pos));
        LNV_CHECK_OK(lnv_media_player_step_manual(player, 100u, 0u));
        while (lnv_media_player_poll_event(player, &ev)) ended = ended || ev.type == LNV_MEDIA_EVENT_ENDED;
    }
    LNV_CHECK(ended);
    LNV_CHECK_EQ_U64(n, 1u);
    LNV_CHECK(c.reads <= 20u); /* of 30: those between the key frames are left out */
    lnv_media_player_destroy(player);
    lnv_media_source_destroy(src);
    lnv_context_destroy(ctx);
#endif
}

/* An exact jump can take long, as all pictures from the key frame on are decoded. A newer one does not wait for it, but
 * while a slider is dragged there is a picture now and then. */
static void test_new_seek_ends_the_running_one(void)
{
#if !defined(LNV_TEST_MEDIA_DAV1D)
    printf("  SKIP media.player.new_seek_ends_the_running_one: LNV_MEDIA_CODEC_AV1=OFF\n");
#else
    static CountedReader_ c;
    LnvContext *ctx = NULL;
    LnvMediaSource *src = NULL;
    LnvMediaPlayer *player = NULL;
    LnvMediaPlayerDesc pd = lnv_media_player_desc_default();
    LnvMediaPresentedFrame pf;
    LnvMediaPlayerEvent ev;
    LnvMediaPosition pos;
    LnvMediaReader reader;
    char path[512];
    uint32_t alone, i, completed;
    FILE *fp;

    snprintf(path, sizeof(path), "%s/%s", LNV_MEDIA_FIXTURES_DIR, "av1_bt709_8bit_gop15.ivf");
    fp = fopen(path, "rb");
    LNV_REQUIRE(fp != NULL);
    memset(&c, 0, sizeof(c));
    c.size = fread(c.data, 1u, sizeof(c.data), fp);
    (void)fclose(fp);
    LNV_REQUIRE(c.size > 0u && c.size < sizeof(c.data));
    memset(&reader, 0, sizeof(reader));
    reader.size = (uint32_t)sizeof(reader);
    reader.user = &c;
    reader.read = cr_read_;
    reader.seek = cr_seek_;
    reader.total_size = cr_size_;
    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_media_source_open_reader(ctx, &reader, NULL, &src) == LNV_OK);
    pd.flags = LNV_MEDIA_PLAYER_MANUAL | LNV_MEDIA_PLAYER_NO_HARDWARE_VIDEO;
    LNV_REQUIRE(lnv_media_player_create(ctx, &pd, &player) == LNV_OK);
    LNV_REQUIRE(lnv_media_player_open(player, src) == LNV_OK);
    c.player = player;

    c.reads = 0u;
    LNV_CHECK_OK(lnv_media_player_seek(player, 950000000LL, LNV_MEDIA_SEEK_EXACT));
    LNV_CHECK_OK(lnv_media_player_step_manual(player, 1u, 0u));
    alone = c.reads;
    while (lnv_media_player_poll_event(player, &ev)) { }

    c.reads = 0u;
    c.seek_at = 1u;
    c.seek_to_ns = 100000000LL;
    LNV_CHECK_OK(lnv_media_player_seek(player, 950000000LL, LNV_MEDIA_SEEK_EXACT));
    LNV_CHECK_OK(lnv_media_player_step_manual(player, 1u, 0u));
    printf("  %u reads for a jump, %u for one that is given up\n", (unsigned)alone, (unsigned)c.reads);
    LNV_CHECK(alone >= 10u && c.reads + 4u < alone);
    LNV_CHECK(!lnv_media_player_poll_event(player, &ev)); /* neither done nor failed */
    LNV_CHECK_OK(lnv_media_player_position(player, &pos));
    LNV_CHECK_EQ_INT(pos.content_ns, 100000000LL);
    LNV_CHECK_OK(lnv_media_player_step_manual(player, 1u, 0u));
    for (completed = 0u; lnv_media_player_poll_event(player, &ev);) {
        LNV_CHECK_EQ_INT(ev.type, LNV_MEDIA_EVENT_SEEK_COMPLETED);
        completed++;
    }
    LNV_CHECK_EQ_U64(completed, 1u); /* for both of them */
    LNV_CHECK_OK(lnv_media_player_acquire_frame(player, 0, &pf));
    LNV_CHECK(pf.has_frame && pf.changed);
    LNV_CHECK_NEAR((double)pf.pts_ns / 1e6, 100.0, 0.1);

    /* What the player does by itself is not announced, but the jump that it has ended is. */
    c.reads = 0u;
    c.seek_to_ns = -1;
    LNV_CHECK_OK(lnv_media_player_seek(player, 950000000LL, LNV_MEDIA_SEEK_EXACT));
    LNV_CHECK_OK(lnv_media_player_step_manual(player, 1u, 0u));
    LNV_CHECK(c.reads + 4u < alone);
    LNV_CHECK_OK(lnv_media_player_step_manual(player, 1u, 0u));
    for (completed = 0u; lnv_media_player_poll_event(player, &ev);) {
        if (ev.type == LNV_MEDIA_EVENT_SEEK_COMPLETED) completed++;
    }
    LNV_CHECK_EQ_U64(completed, 1u);
    LNV_CHECK_OK(lnv_media_player_position(player, &pos));
    LNV_CHECK_EQ_INT(pos.content_ns, 0);

    c.reads = 0u;
    c.drag = true;
    c.seek_to_ns = 950000000LL;
    LNV_CHECK_OK(lnv_media_player_seek(player, 940000000LL, LNV_MEDIA_SEEK_EXACT));
    for (i = 0u, completed = 0u; i < 8u; ++i) {
        LNV_CHECK_OK(lnv_media_player_step_manual(player, 1u, 0u));
        while (lnv_media_player_poll_event(player, &ev)) completed += ev.type == LNV_MEDIA_EVENT_SEEK_COMPLETED ? 1u : 0u;
    }
    LNV_CHECK_EQ_U64(completed, 4u);
    c.seek_at = 0u;
    lnv_media_player_destroy(player);
    lnv_media_source_destroy(src);
    lnv_context_destroy(ctx);
#endif
}

LNV_TEST_SUITE(media_player_transport) = {
#if defined(LNV_HAS_AUDIO)
    {"media.player.ended_reaches_a_player_without_video", test_ended_reaches_a_player_without_video},
    {"media.player.ended_without_output", test_ended_without_output},
    {"media.player.ended_after_seek_stop_and_replay", test_ended_after_seek_stop_and_replay},
    {"media.player.seek_after_end_stays_silent", test_seek_after_end_stays_silent},
    {"media.player.ended_waits_for_the_speaker", test_ended_waits_for_the_speaker},
    {"media.player.ended_waits_for_the_speaker_unknown_duration", test_ended_waits_for_the_speaker_unknown_duration},
    {"media.player.skip_past_the_end", test_skip_past_the_end},
    {"media.player.audio_loop_is_sample_exact", test_audio_loop_is_sample_exact},
    {"media.player.loop_of_an_unseekable_stream_ends", test_loop_of_an_unseekable_stream_ends},
    {"media.player.ended_after_a_seek_to_the_last_samples", test_ended_after_a_seek_to_the_last_samples},
    {"media.player.ended_is_not_reported_late", test_ended_is_not_reported_late},
    {"media.player.ended_after_a_late_seek_waits_for_the_speaker", test_ended_after_a_late_seek_waits_for_the_speaker},
    {"media.player.ended_after_a_seek_behind_an_unknown_end", test_ended_after_a_seek_behind_an_unknown_end},
    {"media.player.position_stays_within_the_declared_duration", test_position_stays_within_the_declared_duration},
    {"media.player.a_question_about_later_changes_nothing", test_a_question_about_later_changes_nothing},
    {"media.player.position_over_a_short_pause", test_position_over_a_short_pause},
    {"media.player.decode_error_is_reported_once", test_decode_error_is_reported_once},
    {"media.player.play_without_any_decoder", test_play_without_any_decoder},
    {"media.player.worker_fills_the_buffer_in_one_turn", test_worker_fills_the_buffer_in_one_turn},
    {"media.player.worker_sleeps_while_a_seek_waits", test_worker_sleeps_while_a_seek_waits},
    {"media.player.the_newest_seek_wins", test_the_newest_seek_wins},
    {"media.player.position_during_a_slow_seek", test_position_during_a_slow_seek},
    {"media.player.play_through_a_full_command_queue", test_play_through_a_full_command_queue},
    {"media.player.device_lost_after_the_end", test_device_lost_after_the_end},
    {"media.player.sound_after_a_seek_has_no_gap", test_sound_after_a_seek_has_no_gap},
    {"media.player.play_after_the_device_went_away", test_play_after_the_device_went_away},
    {"media.player.seek_in_a_track_with_half_the_rate", test_seek_in_a_track_with_half_the_rate},
    {"media.player.track_change_does_not_cancel_the_reader", test_track_change_does_not_cancel_the_reader},
    {"media.player.audio_track_off_and_on", test_audio_track_off_and_on},
    {"media.player.tracks_of_an_unseekable_stream", test_tracks_of_an_unseekable_stream},
    {"media.player.unseekable_track_in_a_seekable_file", test_unseekable_track_in_a_seekable_file},
    {"media.player.rate_out_of_range_before_play", test_rate_out_of_range_before_play},
    {"media.player.rate_out_of_range_while_playing", test_rate_out_of_range_while_playing},
    {"media.player.rate_out_of_range_unseekable", test_rate_out_of_range_unseekable},
    {"media.player.ended_at_silent_rate", test_ended_at_silent_rate},
    {"media.player.second_play_changes_nothing", test_second_play_changes_nothing},
    {"media.player.seek_completed_only_for_seeks", test_seek_completed_only_for_seeks},
    {"media.player.stop_of_an_unseekable_stream", test_stop_of_an_unseekable_stream},
    {"media.player.position_right_after_seek", test_position_right_after_seek},
    {"media.player.position_over_a_long_pause", test_position_over_a_long_pause},
    {"media.player.stop_while_the_sound_catches_up", test_stop_while_the_sound_catches_up},
    {"media.player.position_after_an_unattended_seek", test_position_after_an_unattended_seek},
    {"media.player.seek_near_the_end_after_the_end", test_seek_near_the_end_after_the_end},
    {"media.player.open_forgets_the_old_error", test_open_forgets_the_old_error},
    {"media.player.device_lost_during_a_seek", test_device_lost_during_a_seek},
    {"media.player.bitperfect_16_bits", test_bitperfect_16_bits},
    {"media.player.bitperfect_24_bits", test_bitperfect_24_bits},
    {"media.player.bitperfect_in_a_wider_format", test_bitperfect_in_a_wider_format},
    {"media.player.bitperfect_rate_while_playing", test_bitperfect_rate_while_playing},
    {"media.player.bitperfect_rate_before_play", test_bitperfect_rate_before_play},
    {"media.player.bitperfect_volume", test_bitperfect_volume},
    {"media.player.back_to_1x_loses_nothing", test_back_to_1x_loses_nothing},
    {"media.player.a_seek_at_1x_ends_the_stretching", test_a_seek_at_1x_ends_the_stretching},
    {"media.player.output_change_while_playing", test_output_change_while_playing},
    {"media.player.output_change_while_paused", test_output_change_while_paused},
    {"media.player.output_change_before_play", test_output_change_before_play},
    {"media.player.output_change_after_the_end", test_output_change_after_the_end},
    {"media.player.output_change_during_the_last_sounds", test_output_change_during_the_last_sounds},
    {"media.player.output_change_in_a_loop", test_output_change_in_a_loop},
    {"media.player.output_change_keeps_the_settings", test_output_change_keeps_the_settings},
    {"media.player.a_muted_player_opens_silently", test_a_muted_player_opens_silently},
    {"media.player.output_change_at_a_silent_rate", test_output_change_at_a_silent_rate},
    {"media.player.output_change_during_a_stalled_read", test_output_change_during_a_stalled_read},
    {"media.player.output_change_during_a_seek", test_output_change_during_a_seek},
    {"media.player.output_change_to_none_and_back", test_output_change_to_none_and_back},
    {"media.player.first_output_of_an_open_file", test_first_output_of_an_open_file},
    {"media.player.output_that_is_refused", test_output_that_is_refused},
    {"media.player.output_change_to_bitperfect_and_back", test_output_change_to_bitperfect_and_back},
    {"media.player.output_change_out_of_memory", test_output_change_out_of_memory},
    {"media.player.output_change_with_a_read_error", test_output_change_with_a_read_error},
    {"media.player.output_change_when_the_reader_breaks", test_output_change_when_the_reader_breaks},
    {"media.player.output_change_while_somebody_reads", test_output_change_while_somebody_reads},
    {"media.player.output_change_with_a_wrong_header", test_output_change_with_a_wrong_header},
    {"media.player.output_change_at_a_silent_rate_unwatched", test_output_change_at_a_silent_rate_unwatched},
    {"media.player.seek_during_an_output_change", test_seek_during_an_output_change},
    {"media.player.sound_comes_back_during_a_restart", test_sound_comes_back_during_a_restart},
    {"media.player.back_at_1x_the_samples_are_the_tracks", test_back_at_1x_the_samples_are_the_tracks},
    {"media.player.format_of_the_decoder", test_format_of_the_decoder},
    {"media.player.output_change_out_of_memory_with_the_worker", test_output_change_out_of_memory_with_the_worker},
    {"media.player.output_change_after_the_device_went_away", test_output_change_after_the_device_went_away},
    {"media.player.output_change_of_an_unseekable_stream", test_output_change_of_an_unseekable_stream},
    {"media.player.output_change_after_an_error", test_output_change_after_an_error},
    {"media.player.output_bus", test_output_bus},
    {"media.player.output_change_over_and_over", test_output_change_over_and_over},
    {"media.player.item_id_of_an_open_file", test_item_id_of_an_open_file},
    {"media.player.output_change_to_bitperfect_with_alac", test_output_change_to_bitperfect_with_alac},
    {"media.player.output_change_of_a_film", test_output_change_of_a_film},
#endif
    {"media.player.video_loop_shows_every_frame", test_video_loop_shows_every_frame},
    {"media.player.video_nobody_fetches_still_ends", test_video_nobody_fetches_still_ends},
    {"media.player.video_with_a_slow_timer", test_video_with_a_slow_timer},
    {"media.player.key_frames_for_a_slow_owner", test_key_frames_for_a_slow_owner},
    {"media.player.new_seek_ends_the_running_one", test_new_seek_ends_the_running_one},
};
LNV_TEST_SUITE_COUNT(media_player_transport);
