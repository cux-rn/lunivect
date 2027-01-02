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
    LnvAtomicU32   failed;    /* a read has failed, for the other thread */
    LnvAtomicU32   busy;      /* another thread is reading, as far as the player knows */
    uint32_t       disturbed; /* calls while it was */
    LnvAtomicU32   seeks;
} TpMem_;

typedef struct TpItemEvent_ { /* ITEM_STARTED, ITEM_RELEASED or ITEM_FAILED */
    LnvMediaPlayerEventType type;
    uint64_t                id;
    LnvResult               error;
    int64_t                 position_ns;
    uint32_t                generation;
    int64_t                 out_ns; /* rendered by then */
} TpItemEvent_;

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
    TpItemEvent_    items[64];
    uint32_t        item_count;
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
        lnv_atomic_store_u32(&m->failed, 1u, LNV_ORDER_RELEASE);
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
    if (offset != 0 || origin != LNV_MEDIA_SEEK_CUR) (void)lnv_atomic_fetch_add_u32(&m->seeks, 1u, LNV_ORDER_RELAXED);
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
        if (ev.type >= LNV_MEDIA_EVENT_ITEM_STARTED && ev.type <= LNV_MEDIA_EVENT_ITEM_FAILED && g->item_count < 64u) {
            TpItemEvent_ *e = &g->items[g->item_count++];
            e->type = ev.type;
            e->id = ev.item_id;
            e->error = ev.error;
            e->position_ns = ev.position_ns;
            e->generation = ev.generation;
            e->out_ns = g->out_ns;
        }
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
    if (target >= g_tp_faults_.total_frames) return LNV_ERR_IO; /* since the wait began */
    return g_tp_faults_.real->seek(dec, target, mode, out_actual);
}

static void tp_fault_destroy_(LnvMediaAudioDecoder *dec)
{
    dec->vtbl = g_tp_faults_.real;
    dec->vtbl->destroy(dec);
}

static const LnvMediaAudioDecoderVtbl_ K_TP_FAULT_VTBL_ = { tp_fault_read_, tp_fault_seek_, tp_fault_destroy_ };

static void tp_wrap_source_(LnvMediaSource *src, uint64_t total_frames)
{
    memset(&g_tp_faults_, 0, sizeof(g_tp_faults_));
    g_tp_faults_.real = src->active_decoder->vtbl;
    g_tp_faults_.total_frames = total_frames;
    src->active_decoder->vtbl = &K_TP_FAULT_VTBL_;
}

static void tp_wrap_decoder_(TpRig_ *g, uint64_t total_frames) { tp_wrap_source_(g->src, total_frames); }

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

/* KI-356: LOW_LATENCY outputs do not support STRETCH; non-1x rates mute audio, emit
 * AUDIO_MUTED_FOR_RATE, and advance on the monotonic clock at the requested rate. */
static void test_low_latency_rate(void)
{
    static TpRig_ g;
    TpDesc_ d = {0};
    LnvMediaPlayerEvent ev;
    LnvAudioOutput *ll_out = NULL, *std_out = NULL;
    int64_t at;
    uint32_t muted = 0u;
    d.frames = 48000u * 9u;
    d.div = 16u;
    d.flags = LNV_MEDIA_PLAYER_MANUAL;
    d.no_output = true;
    LNV_REQUIRE(tp_open_(&g, &d));

    /* 1. Direct LOW_LATENCY output: 1.0x plays normally with volume control; 1.5x mutes & runs monotonic clock. */
    ll_out = tp_new_output_(&g, LNV_AUDIO_MODE_LOW_LATENCY, LNV_AUDIO_FMT_F32, 48000u, 0);
    LNV_REQUIRE(ll_out != NULL);
    tp_listen_(&g, ll_out);
    LNV_CHECK_OK(lnv_media_player_set_audio_output(g.player, ll_out, lnv_audio_output_master_bus(ll_out)));
    LNV_CHECK_OK(lnv_media_player_set_volume(g.player, 0.5f));
    LNV_CHECK_OK(lnv_media_player_set_volume(g.player, 1.0f));
    LNV_CHECK_OK(lnv_media_player_play(g.player));
    tp_check_goes_on_(&g, 0, 200);
    LNV_CHECK_EQ_INT(tp_pos_(&g).clock_source, LNV_MEDIA_CLOCK_AUDIO);
    LNV_CHECK_EQ_INT(g.ev[LNV_MEDIA_EVENT_AUDIO_MUTED_FOR_RATE], 0);

    LNV_CHECK_OK(lnv_media_player_set_rate(g.player, 1.5f));
    while (lnv_media_player_poll_event(g.player, &ev)) {
        if (ev.type != LNV_MEDIA_EVENT_AUDIO_MUTED_FOR_RATE) continue;
        muted++;
        LNV_CHECK(ev.active);
    }
    LNV_CHECK_EQ_INT(muted, 1u);
    lnv_sleep_ns(200000000ULL);
    tp_check_silence_(&g, 50);
    at = tp_pos_(&g).content_ns;
    LNV_CHECK(at >= TP_MS(200 + 280));
    LNV_CHECK_EQ_INT(tp_pos_(&g).clock_source, LNV_MEDIA_CLOCK_MONOTONIC);

    /* Back to 1.0x -> restores audio and AUDIO clock. */
    LNV_CHECK_OK(lnv_media_player_set_rate(g.player, 1.0f));
    while (lnv_media_player_poll_event(g.player, &ev)) {
        if (ev.type != LNV_MEDIA_EVENT_AUDIO_MUTED_FOR_RATE) continue;
        muted++;
        LNV_CHECK(!ev.active);
    }
    LNV_CHECK_EQ_INT(muted, 2u);
    at = tp_pos_(&g).content_ns;
    tp_check_goes_on_(&g, at, 300);
    LNV_CHECK_EQ_INT(tp_pos_(&g).clock_source, LNV_MEDIA_CLOCK_AUDIO);

    /* 2. Switching STANDARD @ 1.5x -> LOW_LATENCY mutes for rate; switching back to STANDARD restores audio. */
    std_out = tp_new_output_(&g, LNV_AUDIO_MODE_STANDARD, LNV_AUDIO_FMT_F32, 48000u, 0);
    LNV_REQUIRE(std_out != NULL);
    LNV_CHECK_OK(lnv_media_player_set_audio_output(g.player, std_out, lnv_audio_output_master_bus(std_out)));
    tp_listen_(&g, std_out);
    LNV_CHECK_OK(lnv_media_player_set_rate(g.player, 1.5f));
    while (lnv_media_player_poll_event(g.player, &ev)) {
        LNV_CHECK(ev.type != LNV_MEDIA_EVENT_AUDIO_MUTED_FOR_RATE);
    }
    LNV_CHECK_OK(lnv_media_player_set_audio_output(g.player, ll_out, lnv_audio_output_master_bus(ll_out)));
    tp_listen_(&g, ll_out);
    while (lnv_media_player_poll_event(g.player, &ev)) {
        if (ev.type != LNV_MEDIA_EVENT_AUDIO_MUTED_FOR_RATE) continue;
        muted++;
        LNV_CHECK(ev.active);
    }
    LNV_CHECK_EQ_INT(muted, 3u);
    LNV_CHECK_EQ_INT(tp_pos_(&g).clock_source, LNV_MEDIA_CLOCK_MONOTONIC);

    LNV_CHECK_OK(lnv_media_player_set_audio_output(g.player, std_out, lnv_audio_output_master_bus(std_out)));
    tp_listen_(&g, std_out);
    while (lnv_media_player_poll_event(g.player, &ev)) {
        if (ev.type != LNV_MEDIA_EVENT_AUDIO_MUTED_FOR_RATE) continue;
        muted++;
        LNV_CHECK(!ev.active);
    }
    LNV_CHECK_EQ_INT(muted, 4u);

    lnv_media_player_destroy(g.player);
    g.player = NULL;
    g.out = NULL;
    lnv_audio_output_close(std_out);
    lnv_audio_output_close(ll_out);
    tp_close_(&g);
}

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

static uint32_t tp_decoder_channels_(const TpDesc_ *d)
{
    LnvMediaAudioDecoderDesc dd;
    LnvAudioSpec spec;
    LnvContext *ctx = NULL;
    LnvMediaSource *src = NULL;
    LnvMediaAudioDecoder *dec = NULL;
    memset(&dd, 0, sizeof(dd));
    dd.size = (uint32_t)sizeof(dd);
    memset(&spec, 0, sizeof(spec));
    LNV_CHECK_OK(lnv_context_create(NULL, &ctx));
    LNV_CHECK_OK(lnv_media_source_open_memory(ctx, d->file, d->file_size, NULL, &src));
    LNV_CHECK_OK(lnv_media_audio_decoder_create(src, &dd, &dec));
    if (dec != NULL) LNV_CHECK_OK(lnv_media_audio_decoder_spec(dec, &spec));
    if (dec != NULL) lnv_media_audio_decoder_destroy(dec);
    if (src != NULL) lnv_media_source_destroy(src);
    lnv_context_destroy(ctx);
    return spec.channels;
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
        uint32_t has;
        d.flags = LNV_MEDIA_PLAYER_MANUAL;
        d.no_output = k % 3 != 0;
        if (!tp_use_wrong_alac_(&d, says[k / 3][0], says[k / 3][1])) return;
        has = tp_decoder_channels_(&d); /* the one of macOS gives as many as the header says, the one of Windows what is there */
        LNV_CHECK(has == 1u || has == says[k / 3][0]);
        LNV_REQUIRE(tp_open_(&g, &d));
        LNV_CHECK_OK(lnv_media_player_play(g.player));
        if (!d.no_output) tp_run_(&g, 300);
        od.mode = LNV_AUDIO_MODE_BITPERFECT;
        od.spec.format = LNV_AUDIO_FMT_S16;
        od.spec.sample_rate = 44100u;
        od.spec.channels = 3u - has; /* does not fit */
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
            od.spec.channels = has;
            LNV_REQUIRE(lnv_audio_output_open(g.eng, &od, &hifi) == LNV_OK);
            if (k == 1) lnv_sleep_ns(TP_MS(1100)); /* as on a busy computer */
            /* Without an output the time of the computer goes on, and the track is a second long. */
            if (d.no_output) LNV_CHECK_OK(lnv_media_player_seek(g.player, 0, LNV_MEDIA_SEEK_EXACT));
            LNV_CHECK(!d.no_output || g.src->active_decoder == NULL);
            LNV_CHECK_OK(lnv_media_player_set_audio_output(g.player, hifi, K_TP_MASTER_));
            if (d.no_output) at = tp_pos_(&g).content_ns; /* until then the time went on */
            else LNV_CHECK_EQ_INT(tp_pos_(&g).content_ns, at);
            for (i = 0; i < 20; ++i) {
                LNV_CHECK_OK(lnv_media_player_step_manual(g.player, 0u, UINT32_MAX));
                LNV_CHECK_OK(lnv_audio_output_render_offline(hifi, g.block, 441u));
                for (n = 0; n < 441 * (int)has; ++n) sound += (float)abs(((const int16_t *)g.block)[n]) / 32768.0f;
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
/* ---- The next item (RFC-0036) ---------------------------------------------------------------- */

/* Every frame of these files has a number of its own, which says the file as well. Everything that is rendered is kept,
 * so that it can be compared frame by frame. */
#define TQ_ITEMS   8u
#define TQ_SECONDS 30u
#define TQ_SILENT  (-1)
#define TQ_MIXED   (-2) /* no frame of a file as it is: something fades */

typedef struct TqRig_ {
    TpRig_          g;        /* its source is file 0 */
    uint8_t        *wav[TQ_ITEMS];
    TpMem_          mem[TQ_ITEMS];
    LnvMediaSource *src[TQ_ITEMS];
    float          *heard;    /* two samples for each frame */
    uint32_t        count;    /* of the frames */
    bool            hungry;   /* the player cannot fill the stream now */
    uint64_t        last;     /* if not 0: the stream gets so many frames and no more, but its end is not marked */
} TqRig_;

typedef struct TqPart_ {
    uint32_t file;
    int64_t  from;  /* -1: wherever it is */
    int64_t  to;
    float    gain;  /* 0 = 1 */
} TqPart_;

static uint8_t *tq_wav_(uint32_t file, uint32_t rate, uint32_t frames, size_t *out_size)
{
    uint8_t *b = tp_wav_(rate, frames, 16u, out_size);
    uint32_t f;
    for (f = 0u; b != NULL && f < frames; ++f) {
        uint32_t n = file << 22 | f;
        tp_put32_(b + 44u + (size_t)f * 4u, (1u + (n & 0x3fffu)) | (1u + (n >> 14)) << 16);
    }
    return b;
}

static LnvMediaSource *tq_source_(LnvContext *ctx, TpMem_ *mem, bool unseekable)
{
    LnvMediaReader rd;
    LnvMediaSource *src = NULL;
    memset(&rd, 0, sizeof(rd));
    rd.size = (uint32_t)sizeof(rd);
    rd.read = tp_mem_read_;
    rd.cancel = tp_mem_cancel_;
    rd.user = mem;
    if (!unseekable) {
        rd.seek = tp_mem_seek_;
        rd.total_size = tp_mem_size_;
    }
    LNV_CHECK_OK(lnv_media_source_open_reader(ctx, &rd, NULL, &src));
    return src;
}

/* `d->frames` of file 0 are open. */
static bool tq_open_(TqRig_ *q, TpDesc_ *d)
{
    memset(q, 0, sizeof(*q));
    if (d->rate == 0u) d->rate = 48000u;
    if (d->file == NULL && d->noise_bits == 0u) d->file = tq_wav_(0u, d->rate, d->frames, &d->file_size);
    q->heard = (float *)malloc(sizeof(float) * 2u * (size_t)TQ_SECONDS * 48000u);
    return q->heard != NULL && tp_open_(&q->g, d);
}

static void tq_add_(TqRig_ *q, uint32_t file, uint32_t rate, uint32_t frames, bool unseekable)
{
    q->wav[file] = tq_wav_(file, rate, frames, &q->mem[file].size);
    LNV_REQUIRE(q->wav[file] != NULL);
    q->mem[file].data = q->wav[file];
    q->src[file] = tq_source_(q->g.ctx, &q->mem[file], unseekable);
    LNV_REQUIRE(q->src[file] != NULL);
}

static void tq_close_(TqRig_ *q)
{
    uint32_t i;
    if (q->g.player != NULL) lnv_media_player_destroy(q->g.player);
    q->g.player = NULL;
    for (i = 0u; i < TQ_ITEMS; ++i) {
        if (q->src[i] != NULL) lnv_media_source_destroy(q->src[i]);
        free(q->wav[i]);
    }
    free(q->heard);
    tp_close_(&q->g);
}

static LnvMediaPlayerItemDesc tq_desc_(uint64_t id, int64_t start_ns, int64_t end_ns)
{
    LnvMediaPlayerItemDesc d = lnv_media_player_item_desc_default();
    d.item_id = id;
    d.start_ns = start_ns;
    d.end_ns = end_ns;
    return d;
}

/* File `file` as a whole, with its number as its id. */
static LnvResult tq_queue_(TqRig_ *q, uint32_t file)
{
    LnvMediaPlayerItemDesc d = tq_desc_(file, 0, 0);
    return lnv_media_player_queue_next(q->g.player, file == 0u ? q->g.src : q->src[file], &d);
}

static const LnvAudioStreamRt_ *tq_rt_(const TqRig_ *q, uint32_t k)
{
    return q->g.out->streams[k].occupied
               ? (const LnvAudioStreamRt_ *)lnv_atomic_load_ptr(&q->g.out->streams[k].rt_ptr, LNV_ORDER_RELAXED) : NULL;
}

/* Whether the worker has yet to fill this stream before the next block. One that waits for another is filled when it is
 * nearly its turn. */
static bool tq_wants_more_(const TqRig_ *q, const LnvAudioStreamRt_ *rt)
{
    LnvAudioStream st;
    uint32_t k;
    st.id = rt->handle_id;
    if (lnv_atomic_load_u64(&rt->eos_write_pos, LNV_ORDER_ACQUIRE) != UINT64_MAX || rt->rt_state == LNV_AUDIO_STREAM_ENDED) return false;
    if (rt->owner_resets != rt->rt_resets && !rt->owner_has_pending_seek) return false; /* it is stopped with the next block */
    if (q->last != 0u && lnv_atomic_load_u64(&rt->write_pos, LNV_ORDER_ACQUIRE) >= q->last) return false;
    for (k = 0u; k < LNV_AUDIO_MAX_STREAMS; ++k) {
        const LnvAudioStreamRt_ *o = tq_rt_(q, k);
        if (o == NULL || o == rt) continue;
        if (rt->rt_state == LNV_AUDIO_STREAM_STOPPED && rt->rt_follow_prev == 0u &&
            (o->owner_follow_prev != rt->handle_id ||
             lnv_atomic_load_u32(&o->follow_done, LNV_ORDER_ACQUIRE) == o->owner_follow_seq)) {
            return false; /* not placed yet, or on its way out; one that another waits for is about to be heard */
        }
        if (rt->rt_follow_prev != o->handle_id) continue;
        if (rt->rt_follow_frame == UINT64_MAX) {
            if (lnv_atomic_load_u64(&o->eos_write_pos, LNV_ORDER_ACQUIRE) == UINT64_MAX) return false;
        } else if (rt->rt_follow_frame > lnv_atomic_load_u64(&o->read_pos, LNV_ORDER_RELAXED) + o->source_spec.sample_rate / 5u) {
            return false;
        }
    }
    return lnv_audio_stream_writable_frames(q->g.out, st) >= rt->ring_cap_frames / 2u;
}

/* With a worker: until it has filled the streams, or is at the end. So nothing depends on how fast the machine is. */
static void tq_settle_(TqRig_ *q)
{
    int i;
    for (i = 0; i < 4000 && !q->g.manual && !q->hungry; ++i) {
        uint32_t k;
        bool more = false;
        LnvMediaPosition pos = tp_pos_(&q->g); /* a reset waits for the owner */
        if (pos.state != LNV_MEDIA_PLAYER_PLAYING) return;
        for (k = 0u; k < LNV_AUDIO_MAX_STREAMS; ++k) {
            const LnvAudioStreamRt_ *rt = tq_rt_(q, k);
            if (rt != NULL && tq_wants_more_(q, rt)) more = true;
        }
        if (!more && pos.playback_rate != 0.0f) return; /* else the decoder is being placed */
        if (tp_stream_(&q->g).id == 0u) return;
        lnv_sleep_ns(500000ULL);
    }
}

/* Plays `frames` frames, not more than 1920. */
static void tq_render_(TqRig_ *q, uint32_t frames)
{
    TpRig_ *g = &q->g;
    uint32_t i;
    if (g->manual) (void)lnv_media_player_step_manual(g->player, 0u, UINT32_MAX);
    else tq_settle_(q);
    LNV_CHECK_OK(lnv_audio_output_render_offline(g->out, g->block, frames));
    for (i = frames * 2u; g->s16 && i-- > 0u;) {
        int16_t v;
        memcpy(&v, (const uint8_t *)g->block + (size_t)i * 2u, 2u);
        g->block[i] = (float)v / 32768.0f;
    }
    LNV_REQUIRE(q->count + frames <= TQ_SECONDS * 48000u);
    memcpy(q->heard + (size_t)q->count * 2u, g->block, sizeof(float) * 2u * frames);
    q->count += frames;
    g->out_ns += (int64_t)frames * 1000000000LL / (int64_t)g->out_rate;
    tp_drain_(g);
}

static void tq_run_(TqRig_ *q, int ms)
{
    int t;
    for (t = 0; t < ms; t += 10) tq_render_(q, q->g.out_rate / 100u);
}

static int64_t tq_number_(const TqRig_ *q, uint32_t i, float gain)
{
    float l = q->heard[(size_t)i * 2u] * 32768.0f / gain, r = q->heard[(size_t)i * 2u + 1u] * 32768.0f / gain;
    int64_t a = (int64_t)(l + 0.5f), b = (int64_t)(r + 0.5f);
    if (l == 0.0f && r == 0.0f) return TQ_SILENT;
    if (a < 1 || b < 1 || a > 16384 || (float)a - l > 0.01f || l - (float)a > 0.01f || (float)b - r > 0.01f || r - (float)b > 0.01f) {
        return TQ_MIXED;
    }
    return (a - 1) | (b - 1) << 14;
}

/* From the rendered frame `at` on, over silence and what fades: where 50 frames of a file follow each other. */
static uint32_t tq_sync_(const TqRig_ *q, uint32_t at)
{
    uint32_t run = 0u;
    for (; at + 1u < q->count; ++at) {
        int64_t n = tq_number_(q, at, 1.0f);
        run = n >= 0 && tq_number_(q, at + 1u, 1.0f) == n + 1 ? run + 1u : 0u;
        if (run == 50u) return at + 1u - 50u;
    }
    return q->count;
}

/* From the rendered frame `at` on exactly these parts are heard, without a frame between them; then `ends` = silence. Returns
 * the frame of the file at `at`. */
static int64_t tq_check_(const TqRig_ *q, uint32_t at, const TqPart_ *parts, uint32_t count, bool ends)
{
    int64_t first = -1;
    uint32_t k;
    if (at >= q->count) {
        LNV_CHECK(at < q->count);
        return -1;
    }
    for (k = 0u; k < count; ++k) {
        const float gain = parts[k].gain > 0.0f ? parts[k].gain : 1.0f;
        int64_t f = parts[k].from;
        if (f < 0) f = tq_number_(q, at, gain) & 0x3fffff;
        if (k == 0u) first = f;
        for (; f < parts[k].to && at < q->count; ++f, ++at) {
            const int64_t want = (int64_t)parts[k].file << 22 | f, got = tq_number_(q, at, gain);
            if (got == want) continue;
            printf("  rendered frame %u: want file %u frame %d, got %s%d frame %d (part %u of %u)\n", (unsigned)at,
                   (unsigned)parts[k].file, (int)f, got == TQ_SILENT ? "silence " : got == TQ_MIXED ? "a mix " : "file ",
                   (int)(got >> 22), (int)(got & 0x3fffff), (unsigned)k + 1u, (unsigned)count);
            LNV_CHECK(got == want);
            return first;
        }
        if (f < parts[k].to) {
            printf("  only up to file %u frame %d (part %u of %u)\n", (unsigned)parts[k].file, (int)f, (unsigned)k + 1u, (unsigned)count);
            LNV_CHECK(at < q->count);
            return first;
        }
    }
    for (; ends && at < q->count; ++at) {
        if (tq_number_(q, at, 1.0f) != TQ_SILENT) {
            printf("  sound after the end, at rendered frame %u\n", (unsigned)at);
            LNV_CHECK(false);
            break;
        }
    }
    return first;
}

/* The one event of this type about `id`, or NULL. More than one is an error. */
static const TpItemEvent_ *tq_event_(const TqRig_ *q, LnvMediaPlayerEventType type, uint64_t id)
{
    const TpItemEvent_ *found = NULL;
    uint32_t i;
    for (i = 0u; i < q->g.item_count; ++i) {
        const TpItemEvent_ *e = &q->g.items[i];
        if (e->type != type || e->id != id) continue;
        LNV_CHECK(found == NULL);
        found = e;
    }
    return found;
}

/* The worker gives a source back when it gets to it. */
static void tq_wait_released_(TqRig_ *q, uint32_t count)
{
    int i;
    for (i = 0; i < 3000 && q->g.ev[LNV_MEDIA_EVENT_ITEM_RELEASED] < count; ++i) {
        tp_drain_(&q->g);
        lnv_sleep_ns(1000000ULL);
    }
    LNV_CHECK_EQ_INT(q->g.ev[LNV_MEDIA_EVENT_ITEM_RELEASED], count);
}

/* File 0 has ended, and file 1 has been played after it. */
static void tq_check_handover_(TqRig_ *q)
{
    const TpItemEvent_ *started, *released;
    tq_wait_released_(q, 1u); /* the last one stays open */
    started = tq_event_(q, LNV_MEDIA_EVENT_ITEM_STARTED, 1u);
    released = tq_event_(q, LNV_MEDIA_EVENT_ITEM_RELEASED, 0u);
    LNV_CHECK(started != NULL && released != NULL && released > started);
    LNV_CHECK_EQ_INT(q->g.ev[LNV_MEDIA_EVENT_ITEM_STARTED], 1);
    LNV_CHECK_EQ_INT(q->g.ev[LNV_MEDIA_EVENT_ITEM_FAILED], 0);
    LNV_CHECK_EQ_INT(q->g.ev[LNV_MEDIA_EVENT_ENDED], 1);
    LNV_CHECK_EQ_INT(q->g.ev[LNV_MEDIA_EVENT_ERROR], 0);
}

/* File 1 did not get in: it was refused, taken back or failed, and has been given back once if it had been accepted. */
static void tq_check_alone_(TqRig_ *q, bool accepted)
{
    LNV_CHECK_EQ_INT(q->g.ev[LNV_MEDIA_EVENT_ITEM_STARTED], 0);
    tq_wait_released_(q, accepted ? 1u : 0u);
    LNV_CHECK((tq_event_(q, LNV_MEDIA_EVENT_ITEM_RELEASED, 1u) != NULL) == accepted);
    LNV_CHECK_EQ_INT(q->g.ev[LNV_MEDIA_EVENT_ENDED], 1);
    LNV_CHECK_EQ_INT(q->g.ev[LNV_MEDIA_EVENT_ERROR], 0);
}

/* The seam at the beginning, in the middle and at the end of a block, for blocks of three sizes. */
static void test_queue_is_seamless(void)
{
    static const uint32_t blocks[3] = { 64u, 441u, 1024u };
    static TqRig_ q;
    int k;
    for (k = 0; k < 18; ++k) {
        const int failed = lnv_test_current_failed();
        const uint32_t block = blocks[k % 3], a = block * 60u + (k / 3 % 3 == 0 ? 0u : k / 3 % 3 == 1 ? block / 2u : block - 1u);
        const TqPart_ want[2] = { { 0u, 0, (int64_t)a, 0.0f }, { 1u, 0, 20000, 0.0f } };
        const uint32_t total = a + 20000u;
        const TpItemEvent_ *started;
        TpDesc_ d = {0};
        LnvMediaPosition pos;
        uint32_t generation;
        d.frames = a;
        d.flags = k < 9 ? LNV_MEDIA_PLAYER_MANUAL : 0u;
        LNV_REQUIRE(tq_open_(&q, &d));
        tq_add_(&q, 1u, 48000u, 20000u, false);
        LNV_CHECK_OK(tq_queue_(&q, 1u));
        LNV_CHECK_OK(lnv_media_player_play(q.g.player));
        generation = tp_pos_(&q.g).generation;
        while (q.count + block <= a) {
            pos = tp_pos_(&q.g);
            LNV_CHECK_EQ_U64(pos.item_id, 0u);
            LNV_CHECK_EQ_INT(pos.duration_ns, (int64_t)a * 1000000000LL / 48000);
            LNV_CHECK_NEAR(pos.content_ns, (int64_t)q.count * 1000000000LL / 48000, 1000);
            LNV_CHECK_EQ_INT(q.g.ev[LNV_MEDIA_EVENT_ITEM_STARTED], 0);
            tq_render_(&q, block);
        }
        while (q.count < total) {
            tq_render_(&q, block);
            if (q.count >= total) break;
            pos = tp_pos_(&q.g);
            LNV_CHECK_EQ_U64(pos.item_id, 1u);
            LNV_CHECK_EQ_INT(pos.duration_ns, 20000LL * 1000000000LL / 48000);
            LNV_CHECK_NEAR(pos.content_ns, (int64_t)(q.count - a) * 1000000000LL / 48000, 1000);
            LNV_CHECK_EQ_INT(pos.generation, generation + 1u);
            LNV_CHECK_EQ_INT(pos.state, LNV_MEDIA_PLAYER_PLAYING);
        }
        for (; q.g.ev[LNV_MEDIA_EVENT_ENDED] == 0u && q.count < total + 48000u;) tq_render_(&q, block);
        (void)tq_check_(&q, 0u, want, 2u, true);
        tq_check_handover_(&q);
        started = tq_event_(&q, LNV_MEDIA_EVENT_ITEM_STARTED, 1u);
        if (started != NULL) {
            LNV_CHECK_EQ_INT(started->generation, generation + 1u);
            LNV_CHECK(started->position_ns >= 0 && started->position_ns <= TP_MS(22));
        }
        pos = tp_pos_(&q.g);
        LNV_CHECK_EQ_INT(pos.state, LNV_MEDIA_PLAYER_ENDED);
        LNV_CHECK_EQ_INT(pos.content_ns, pos.duration_ns);
        tq_close_(&q);
        if (lnv_test_current_failed() != failed) printf("  in case %d\n", k);
    }
}

/* A list of songs, as an application plays it: the next one goes in when one has begun, and a source is destroyed as soon
 * as it is given back. */
static void test_queue_of_many(void)
{
    static TqRig_ q;
    int k;
    for (k = 0; k < 2; ++k) {
        TqPart_ want[TQ_ITEMS];
        TpDesc_ d = {0};
        uint32_t i, queued = 1u, freed = 0u;
        d.frames = 24000u;
        d.flags = k == 0 ? LNV_MEDIA_PLAYER_MANUAL : 0u;
        LNV_REQUIRE(tq_open_(&q, &d));
        for (i = 1u; i < TQ_ITEMS; ++i) tq_add_(&q, i, 48000u, 20000u + i * 1000u, i % 3u == 2u);
        for (i = 0u; i < TQ_ITEMS; ++i) {
            want[i].file = i;
            want[i].from = 0;
            want[i].to = i == 0u ? 24000 : 20000 + (int64_t)i * 1000;
            want[i].gain = 0.0f;
        }
        LNV_CHECK_OK(tq_queue_(&q, 1u));
        LNV_CHECK_OK(lnv_media_player_play(q.g.player));
        for (i = 0u; i < 500u && q.g.ev[LNV_MEDIA_EVENT_ENDED] == 0u; ++i) {
            uint32_t e;
            tq_run_(&q, 10);
            for (e = 0u; e < q.g.item_count; ++e) {
                const uint64_t id = q.g.items[e].id;
                if (q.g.items[e].type == LNV_MEDIA_EVENT_ITEM_STARTED && id == queued && queued + 1u < TQ_ITEMS) {
                    LNV_CHECK_OK(tq_queue_(&q, ++queued));
                }
                if (q.g.items[e].type != LNV_MEDIA_EVENT_ITEM_RELEASED || (freed >> id & 1u) != 0u) continue;
                freed |= 1u << id;
                if (id == 0u) continue;
                lnv_media_source_destroy(q.src[id]);
                q.src[id] = NULL;
                free(q.wav[id]);
                q.wav[id] = NULL;
            }
        }
        (void)tq_check_(&q, 0u, want, TQ_ITEMS, true);
        if (k != 0) tq_wait_released_(&q, TQ_ITEMS - 1u);
        else LNV_CHECK_EQ_INT(freed, (1u << (TQ_ITEMS - 1u)) - 1u);
        LNV_CHECK_EQ_INT(q.g.ev[LNV_MEDIA_EVENT_ITEM_STARTED], TQ_ITEMS - 1u);
        LNV_CHECK_EQ_INT(q.g.ev[LNV_MEDIA_EVENT_ENDED], 1);
        tq_close_(&q);
    }
}

/* Tracks of a CUE sheet: 1/75 s are 588 frames, whichever way the application has rounded. Those that follow each other are
 * played as one, and nobody looks for the place in the file. */
static void test_queue_parts_of_one_file(void)
{
    static const int64_t k_cue[4] = { 13, 76, 151, 187 }; /* in 1/75 s */
    static TqRig_ q;
    int k;
    for (k = 0; k < 4; ++k) {
        TqPart_ want[3];
        TpDesc_ d = {0};
        LnvMediaPlayerItemDesc it;
        int64_t ns[4];
        bool queued = false;
        uint32_t seeks, i;
        for (i = 0u; i < 4u; ++i) ns[i] = (k_cue[i] * 1000000000LL + (k % 2 == 0 ? 0 : 37)) / 75;
        for (i = 0u; i < 3u; ++i) {
            want[i].file = 0u;
            want[i].from = k_cue[i] * 588;
            want[i].to = k_cue[i + 1u] * 588;
            want[i].gain = 0.0f;
        }
        d.rate = 44100u;
        d.frames = 44100u * 4u;
        d.flags = k < 2 ? LNV_MEDIA_PLAYER_MANUAL : 0u;
        LNV_REQUIRE(tq_open_(&q, &d));
        lnv_media_player_close(q.g.player);
        it = tq_desc_(11u, ns[0], ns[1]);
        LNV_CHECK_OK(lnv_media_player_open_item(q.g.player, q.g.src, &it));
        LNV_CHECK_EQ_U64(tp_pos_(&q.g).item_id, 11u);
        LNV_CHECK_EQ_INT(tp_pos_(&q.g).duration_ns, ns[1] - ns[0]);
        LNV_CHECK_EQ_INT(tp_pos_(&q.g).content_ns, 0);
        it = tq_desc_(12u, ns[1], ns[2]);
        LNV_CHECK_OK(lnv_media_player_queue_next(q.g.player, q.g.src, &it));
        LNV_CHECK_OK(lnv_media_player_play(q.g.player));
        tq_run_(&q, 200);
        seeks = lnv_atomic_load_u32(&q.g.mem.seeks, LNV_ORDER_RELAXED);
        for (i = 0u; i < 300u && q.g.ev[LNV_MEDIA_EVENT_ENDED] == 0u; ++i) {
            tq_run_(&q, 10);
            if (queued || tp_pos_(&q.g).item_id != 12u) continue;
            it = tq_desc_(13u, ns[2], ns[3]);
            LNV_CHECK_OK(lnv_media_player_queue_next(q.g.player, q.g.src, &it));
            queued = true;
        }
        LNV_CHECK_EQ_INT(lnv_atomic_load_u32(&q.g.mem.seeks, LNV_ORDER_RELAXED), seeks);
        (void)tq_check_(&q, 0u, want, 3u, true);
        LNV_CHECK_EQ_INT(q.g.ev[LNV_MEDIA_EVENT_ITEM_STARTED], 2);
        tq_wait_released_(&q, 2u);
        LNV_CHECK_EQ_INT(tp_pos_(&q.g).content_ns, tp_pos_(&q.g).duration_ns);
        tq_close_(&q);
    }
}

/* Parts in any order: there is only one place to read from, so the second is found when the first has been decoded. */
static void test_queue_parts_that_do_not_touch(void)
{
    static TqRig_ q;
    int k;
    for (k = 0; k < 4; ++k) {
        const int64_t b = k % 2 == 0 ? 2000 : 100; /* ms: further on, or back */
        const TqPart_ want[2] = { { 0u, 48 * 1000, 48 * 1500, 0.0f }, { 0u, 48 * b, 48 * (b + 700), 0.0f } };
        TpDesc_ d = {0};
        LnvMediaPlayerItemDesc it;
        d.frames = 48000u * 3u;
        d.flags = k < 2 ? LNV_MEDIA_PLAYER_MANUAL : 0u;
        LNV_REQUIRE(tq_open_(&q, &d));
        lnv_media_player_close(q.g.player);
        it = tq_desc_(0u, TP_MS(1000), TP_MS(1500));
        LNV_CHECK_OK(lnv_media_player_open_item(q.g.player, q.g.src, &it));
        it = tq_desc_(1u, TP_MS(b), TP_MS(b + 700));
        LNV_CHECK_OK(lnv_media_player_queue_next(q.g.player, q.g.src, &it));
        LNV_CHECK_OK(lnv_media_player_play(q.g.player));
        tq_run_(&q, 1300);
        (void)tq_check_(&q, 0u, want, 2u, true);
        tq_check_handover_(&q);
        tq_close_(&q);
    }
}

/* A part has times of its own: they count from its start, for the position, a jump, the end and the loop. */
static void test_a_part_has_its_own_times(void)
{
    static TqRig_ q;
    const TqPart_ whole[2] = { { 0u, 48 * 500, 48 * 1200, 0.0f }, { 0u, 48 * 500, 48 * 600, 0.0f } };
    const TqPart_ tail[1] = { { 0u, -1, 48 * 1200, 0.0f } };
    TpDesc_ d = {0};
    LnvMediaPlayerItemDesc it = tq_desc_(7u, TP_MS(500), TP_MS(1200));
    uint32_t at;
    d.frames = 48000u * 2u;
    d.flags = LNV_MEDIA_PLAYER_MANUAL;
    LNV_REQUIRE(tq_open_(&q, &d));
    lnv_media_player_close(q.g.player);
    LNV_CHECK_OK(lnv_media_player_open_item(q.g.player, q.g.src, &it));
    LNV_CHECK_EQ_INT(tp_pos_(&q.g).duration_ns, TP_MS(700));
    LNV_CHECK_OK(lnv_media_player_play(q.g.player));
    tq_run_(&q, 300);
    LNV_CHECK_NEAR(tp_pos_(&q.g).content_ns, TP_MS(300), 1000);
    LNV_CHECK_OK(lnv_media_player_seek(q.g.player, TP_MS(600), LNV_MEDIA_SEEK_EXACT));
    LNV_CHECK_EQ_INT(tp_pos_(&q.g).content_ns, TP_MS(600));
    at = q.count + 960u;
    tq_run_(&q, 400);
    LNV_CHECK_NEAR(tq_check_(&q, tq_sync_(&q, at), tail, 1u, true), 48 * 1100 + 480, 960);
    LNV_CHECK_EQ_INT(q.g.ev[LNV_MEDIA_EVENT_ENDED], 1);
    LNV_CHECK_EQ_INT(tp_pos_(&q.g).content_ns, TP_MS(700));
    LNV_CHECK_OK(lnv_media_player_seek(q.g.player, TP_MS(5000), LNV_MEDIA_SEEK_EXACT));
    LNV_CHECK_EQ_INT(tp_pos_(&q.g).content_ns, TP_MS(700)); /* not further than the part goes */
    tq_close_(&q);

    /* To the end of the file, with an end behind it, and from the start on. */
    d.file = NULL;
    LNV_REQUIRE(tq_open_(&q, &d));
    lnv_media_player_close(q.g.player);
    it = tq_desc_(7u, TP_MS(1500), 0);
    LNV_CHECK_OK(lnv_media_player_open_item(q.g.player, q.g.src, &it));
    LNV_CHECK_EQ_INT(tp_pos_(&q.g).duration_ns, TP_MS(500));
    lnv_media_player_close(q.g.player);
    it = tq_desc_(7u, TP_MS(1500), TP_MS(9000));
    LNV_CHECK_OK(lnv_media_player_open_item(q.g.player, q.g.src, &it));
    LNV_CHECK_EQ_INT(tp_pos_(&q.g).duration_ns, TP_MS(500));
    lnv_media_player_close(q.g.player);
    it = tq_desc_(7u, 0, TP_MS(300));
    LNV_CHECK_OK(lnv_media_player_open_item(q.g.player, q.g.src, &it));
    LNV_CHECK_EQ_INT(tp_pos_(&q.g).duration_ns, TP_MS(300));
    tq_close_(&q);

    d.file = NULL;
    d.flags |= LNV_MEDIA_PLAYER_LOOP;
    LNV_REQUIRE(tq_open_(&q, &d));
    lnv_media_player_close(q.g.player);
    it = tq_desc_(7u, TP_MS(500), TP_MS(1200));
    LNV_CHECK_OK(lnv_media_player_open_item(q.g.player, q.g.src, &it));
    LNV_CHECK_OK(lnv_media_player_play(q.g.player));
    tq_run_(&q, 800);
    (void)tq_check_(&q, 0u, whole, 2u, false);
    LNV_CHECK_NEAR(tp_pos_(&q.g).content_ns, TP_MS(100), 1000);
    tq_close_(&q);
}

/* Queued or taken back at any moment: either all of the next item follows without a gap, or none of it is heard and the
 * call says so. */
static void test_queue_at_the_last_moment(void)
{
    static const int k_left[6] = { 5000, 600, 350, 300, 50, 1 }; /* ms before the end */
    static TqRig_ q;
    int k, taken = 0, refused = 0;
    for (k = 0; k < 24; ++k) {
        const int failed = lnv_test_current_failed();
        const bool clear = k % 2 != 0, worker = k >= 12;
        const uint32_t a = 48000u * (k_left[k / 2 % 6] == 5000 ? 6u : 1u), before = a - 48u * (uint32_t)k_left[k / 2 % 6];
        const TqPart_ want[2] = { { 0u, 0, (int64_t)a, 0.0f }, { 1u, 0, 9600, 0.0f } };
        TpDesc_ d = {0};
        LnvResult r;
        d.frames = a;
        d.flags = worker ? 0u : LNV_MEDIA_PLAYER_MANUAL;
        LNV_REQUIRE(tq_open_(&q, &d));
        tq_add_(&q, 1u, 48000u, 9600u, false);
        if (clear) LNV_CHECK_OK(tq_queue_(&q, 1u));
        LNV_CHECK_OK(lnv_media_player_play(q.g.player));
        while (q.count + 480u <= before) tq_render_(&q, 480u);
        if (q.count < before) tq_render_(&q, before - q.count);
        if (worker) tq_settle_(&q);
        r = clear ? lnv_media_player_clear_next(q.g.player) : tq_queue_(&q, 1u);
        if (r != LNV_OK) LNV_CHECK_EQ_INT(r, LNV_ERR_PRECONDITION);
        if (r == LNV_OK) taken++;
        else refused++;
        if (k_left[k / 2 % 6] >= 600) LNV_CHECK_OK(r);
        if (k_left[k / 2 % 6] <= 300 && !worker) LNV_CHECK(r != LNV_OK); /* the stream has all of it */
        while (q.count < a + 24000u) tq_render_(&q, 480u);
        if ((r == LNV_OK) != clear) {
            (void)tq_check_(&q, 0u, want, 2u, true);
            tq_check_handover_(&q);
        } else {
            (void)tq_check_(&q, 0u, want, 1u, true);
            tq_check_alone_(&q, clear);
            LNV_CHECK_EQ_U64(tp_pos_(&q.g).item_id, 0u);
        }
        tq_close_(&q);
        if (lnv_test_current_failed() != failed) printf("  in case %d\n", k);
    }
    LNV_CHECK(taken >= 8 && refused >= 6);
}

/* What the arguments and the state do not allow is refused at once, and the source stays free. */
static void test_queue_that_is_refused(void)
{
    static TqRig_ q;
    TpDesc_ d = {0};
    LnvMediaPlayerItemDesc it = tq_desc_(1u, 0, 0);
    LnvMediaPlayer *other = NULL;
    LnvMediaPlayerDesc pd = lnv_media_player_desc_default();
    d.frames = 48000u;
    d.flags = LNV_MEDIA_PLAYER_MANUAL;
    LNV_REQUIRE(tq_open_(&q, &d));
    tq_add_(&q, 1u, 48000u, 48000u, false);
    tq_add_(&q, 2u, 44100u, 44100u, false);
    tq_add_(&q, 3u, 48000u, 48000u, false);
    LNV_CHECK_EQ_INT(lnv_media_player_queue_next(NULL, q.src[1], &it), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_media_player_queue_next(q.g.player, NULL, &it), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_media_player_clear_next(NULL), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_media_player_clear_next(q.g.player), LNV_ERR_PRECONDITION); /* nothing waits */
#define TQ_REFUSED_(field, value, result)                                                       \
    do {                                                                                        \
        LnvMediaPlayerItemDesc keep = it;                                                       \
        it.field = (value);                                                                     \
        LNV_CHECK_EQ_INT(lnv_media_player_queue_next(q.g.player, q.src[1], &it), (result));     \
        it = keep;                                                                              \
    } while (0)
    TQ_REFUSED_(size, 8u, LNV_ERR_INVALID_ARGUMENT);
    TQ_REFUSED_(start_ns, -1, LNV_ERR_INVALID_ARGUMENT);
    TQ_REFUSED_(end_ns, -1, LNV_ERR_INVALID_ARGUMENT);
    TQ_REFUSED_(start_ns, TP_MS(1000), LNV_ERR_INVALID_ARGUMENT); /* behind the end */
    TQ_REFUSED_(gain, -0.1f, LNV_ERR_INVALID_ARGUMENT);
    TQ_REFUSED_(gain, 16.5f, LNV_ERR_INVALID_ARGUMENT);
    TQ_REFUSED_(gain, (float)NAN, LNV_ERR_INVALID_ARGUMENT);
    TQ_REFUSED_(curve, 2u, LNV_ERR_INVALID_ARGUMENT);
    TQ_REFUSED_(overlap_ns, -1, LNV_ERR_INVALID_ARGUMENT);
    TQ_REFUSED_(overlap_ns, TP_MS(30001), LNV_ERR_INVALID_ARGUMENT);
#undef TQ_REFUSED_
    it.start_ns = TP_MS(500);
    it.end_ns = TP_MS(500);
    LNV_CHECK_EQ_INT(lnv_media_player_queue_next(q.g.player, q.src[1], &it), LNV_ERR_INVALID_ARGUMENT);
    it = tq_desc_(1u, 0, 0);
    it.overlap_ns = TP_MS(100);
    LNV_CHECK_EQ_INT(lnv_media_player_queue_next(q.g.player, q.g.src, &it), LNV_ERR_UNSUPPORTED); /* one source, two places */
    it.overlap_ns = 0;

    /* In use by another player, and here. */
    pd.flags = LNV_MEDIA_PLAYER_MANUAL;
    LNV_REQUIRE(lnv_media_player_create(q.g.ctx, &pd, &other) == LNV_OK);
    LNV_CHECK_EQ_INT(lnv_media_player_queue_next(other, q.src[3], &it), LNV_ERR_PRECONDITION); /* nothing is open */
    LNV_CHECK_OK(lnv_media_player_open(other, q.src[1]));
    LNV_CHECK_EQ_INT(tq_queue_(&q, 1u), LNV_ERR_BUSY);
    lnv_media_player_close(other);
    LNV_CHECK_OK(tq_queue_(&q, 1u));
    LNV_CHECK_EQ_INT(lnv_media_player_open(other, q.src[1]), LNV_ERR_BUSY);
    LNV_CHECK_EQ_INT(tq_queue_(&q, 3u), LNV_ERR_BUSY); /* one waits already */
    LNV_CHECK_EQ_INT(lnv_media_player_open(q.g.player, q.src[1]), LNV_ERR_BUSY);
    LNV_CHECK_OK(lnv_media_player_clear_next(q.g.player));
    tp_drain_(&q.g);
    LNV_CHECK_EQ_INT(q.g.ev[LNV_MEDIA_EVENT_ITEM_RELEASED], 1);
    LNV_CHECK_OK(lnv_media_player_open(other, q.src[1])); /* free again */
    lnv_media_player_destroy(other);

    LNV_CHECK_OK(lnv_media_player_play(q.g.player));
    tq_run_(&q, 1100);
    LNV_CHECK_EQ_INT(q.g.ev[LNV_MEDIA_EVENT_ENDED], 1);
    LNV_CHECK_EQ_INT(tq_queue_(&q, 1u), LNV_ERR_PRECONDITION);
    LNV_CHECK_EQ_INT(q.g.ev[LNV_MEDIA_EVENT_ITEM_RELEASED], 1);
    LNV_CHECK_OK(lnv_media_player_on_device_lost(q.g.player));
    LNV_CHECK_EQ_INT(tq_queue_(&q, 1u), LNV_ERR_PRECONDITION);
    tq_close_(&q);

    /* open_item checks the same things, and leaves what is open alone. */
    d.file = NULL;
    LNV_REQUIRE(tq_open_(&q, &d));
    tq_add_(&q, 1u, 48000u, 48000u, false);
    it = tq_desc_(1u, TP_MS(700), TP_MS(600));
    LNV_CHECK_EQ_INT(lnv_media_player_open_item(q.g.player, q.src[1], &it), LNV_ERR_INVALID_ARGUMENT);
    it = tq_desc_(1u, 0, 0);
    it.gain = 17.0f;
    LNV_CHECK_EQ_INT(lnv_media_player_open_item(q.g.player, q.src[1], &it), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(tp_pos_(&q.g).state, LNV_MEDIA_PLAYER_READY);
    LNV_CHECK_EQ_U64(tp_pos_(&q.g).item_id, 0u);
    it.gain = 1.0f;
    it.overlap_ns = TP_MS(100); /* it follows nothing */
    it.curve = 9u;
    LNV_CHECK_OK(lnv_media_player_open_item(q.g.player, q.src[1], &it));
    LNV_CHECK_EQ_U64(tp_pos_(&q.g).item_id, 1u);
    tq_close_(&q);
}

/* Every item changes its level exactly where it begins. */
static void test_queue_gain(void)
{
    static TqRig_ q;
    const TqPart_ want[2] = { { 0u, 0, 30000, 0.5f }, { 1u, 0, 30000, 0.25f } };
    TpDesc_ d = {0};
    LnvMediaPlayerItemDesc it = tq_desc_(0u, 0, 0);
    int k;
    for (k = 0; k < 3; ++k) {
        d.frames = 30000u;
        d.file = NULL;
        d.flags = LNV_MEDIA_PLAYER_MANUAL;
        LNV_REQUIRE(tq_open_(&q, &d));
        tq_add_(&q, 1u, 48000u, 30000u, false);
        lnv_media_player_close(q.g.player);
        it.gain = 1.0f;
        if (k > 0) { /* the decoder keeps the samples of the file when the output is a mixer again */
            LnvAudioOutput *hifi = tp_new_output_(&q.g, LNV_AUDIO_MODE_BITPERFECT, LNV_AUDIO_FMT_S16, 48000u, 0);
            LnvAudioOutput *mixer = q.g.out;
            LNV_CHECK_OK(lnv_media_player_set_audio_output(q.g.player, hifi, K_TP_MASTER_));
            LNV_CHECK_OK(lnv_media_player_open(q.g.player, q.g.src));
            LNV_CHECK_OK(lnv_media_player_set_audio_output(q.g.player, mixer, K_TP_MASTER_));
            lnv_audio_output_close(hifi);
        } else {
            it.gain = 0.5f;
            LNV_CHECK_OK(lnv_media_player_open_item(q.g.player, q.g.src, &it));
        }
        it.item_id = 1u;
        it.gain = 0.25f;
        LNV_CHECK_OK(lnv_media_player_queue_next(q.g.player, k == 2 ? q.g.src : q.src[1], &it)); /* 2: the same decoder */
        LNV_CHECK_OK(lnv_media_player_play(q.g.player));
        tq_run_(&q, 1400);
        if (k == 0) {
            (void)tq_check_(&q, 0u, want, 2u, true);
        } else {
            const TqPart_ first[2] = { { 0u, 0, 30000, 1.0f }, { k == 2 ? 0u : 1u, 0, 30000, 0.25f } };
            (void)tq_check_(&q, 0u, first, 2u, true);
        }
        tq_check_handover_(&q);
        tq_close_(&q);
    }
}

/* Without a gap at another speed: the stretcher does not notice where one item ends. A tone goes on in the second file where
 * the first one stops. */
static void test_queue_at_another_rate(void)
{
    static const float k_rates[3] = { 1.5f, 0.75f, 2.0f };
    static TqRig_ q;
    int k;
    for (k = 0; k < 3; ++k) {
        TpDesc_ d = {0};
        const TpItemEvent_ *started;
        const float *s;
        uint32_t f, file, i, n;
        double want_ns = (double)TP_MS(2000) / (double)k_rates[k], low = 1.0;
        d.frames = 48000u * 2u;
        d.flags = LNV_MEDIA_PLAYER_MANUAL;
        d.file = tq_wav_(0u, 48000u, d.frames, &d.file_size);
        LNV_REQUIRE(d.file != NULL);
        for (f = 0u; f < d.frames; ++f) {
            uint32_t v = (uint32_t)(uint16_t)(int16_t)(12000.0 * sin((double)(f % 480u) * 6.283185307179586 / 96.0));
            tp_put32_(d.file + 44u + (size_t)f * 4u, v | v << 16);
        }
        LNV_REQUIRE(tq_open_(&q, &d));
        q.wav[1] = (uint8_t *)malloc(d.file_size);
        LNV_REQUIRE(q.wav[1] != NULL);
        memcpy(q.wav[1], d.file, d.file_size);
        q.mem[1].data = q.wav[1];
        q.mem[1].size = d.file_size;
        file = 1u;
        q.src[file] = tq_source_(q.g.ctx, &q.mem[file], false);
        LNV_CHECK_OK(lnv_media_player_set_rate(q.g.player, k_rates[k]));
        LNV_CHECK_OK(tq_queue_(&q, 1u));
        LNV_CHECK_OK(lnv_media_player_play(q.g.player));
        for (i = 0u; i < 1000u && q.g.ev[LNV_MEDIA_EVENT_ENDED] == 0u; ++i) tq_run_(&q, 10);
        tq_check_handover_(&q);
        started = tq_event_(&q, LNV_MEDIA_EVENT_ITEM_STARTED, 1u);
        LNV_CHECK(started != NULL);
        if (started != NULL) LNV_CHECK_NEAR((double)started->out_ns, want_ns, (double)TP_MS(170));
        LNV_CHECK_NEAR((double)q.g.ended_ns, want_ns * 2.0, (double)TP_MS(170));
        /* The level of every 5 ms, a little away from the start and the end. */
        n = (uint32_t)((want_ns * 2.0 - (double)TP_MS(400)) / 1e9 * 48000.0);
        for (i = 14400u, s = q.heard; i + 240u < n; i += 240u) {
            double sum = 0.0;
            for (f = 0u; f < 240u; ++f) sum += (double)s[(i + f) * 2u] * (double)s[(i + f) * 2u];
            if (sqrt(sum / 240.0) < low) low = sqrt(sum / 240.0);
        }
        LNV_CHECK(low > 0.2); /* it is 0.26 */
        tq_close_(&q);
    }
}

/* It counts what is heard, not what is decoded. The loudspeaker is 200 ms late. */
static void test_queue_starts_when_it_is_heard(void)
{
    static TqRig_ q;
    TpDesc_ d = {0};
    const TpItemEvent_ *started;
    int round, t;
    for (round = 0; round < 2; ++round) {
        d.frames = 24000u; /* 500 ms */
        d.file = NULL;
        d.flags = LNV_MEDIA_PLAYER_MANUAL;
        d.latency_ns = TP_MS(200);
        LNV_REQUIRE(tq_open_(&q, &d));
        tq_add_(&q, 1u, 48000u, round == 0 ? 2400u : 24000u, false); /* 50 ms: rendered before it is heard */
        LNV_CHECK_OK(tq_queue_(&q, 1u));
        LNV_CHECK_OK(lnv_media_player_play(q.g.player));
        for (t = 10; t <= 690; t += 10) {
            tq_run_(&q, 10);
            LNV_CHECK_EQ_U64(tp_pos_(&q.g).item_id, 0u);
            LNV_CHECK_EQ_INT(tp_pos_(&q.g).duration_ns, TP_MS(500));
            if (t >= 210) LNV_CHECK_NEAR(tp_pos_(&q.g).content_ns, TP_MS(t - 200), TP_MS(1));
        }
        LNV_CHECK_EQ_INT(q.g.ev[LNV_MEDIA_EVENT_ITEM_STARTED], 0);
        if (round == 1) { /* the loudspeaker goes on after the pause button, and so does this */
            LNV_CHECK_OK(lnv_media_player_pause(q.g.player));
        }
        tq_run_(&q, 30);
        LNV_CHECK_EQ_INT(q.g.ev[LNV_MEDIA_EVENT_ITEM_STARTED], 1);
        LNV_CHECK_EQ_U64(tp_pos_(&q.g).item_id, 1u);
        LNV_CHECK_NEAR(tp_pos_(&q.g).content_ns, TP_MS(20), TP_MS(11));
        started = tq_event_(&q, LNV_MEDIA_EVENT_ITEM_STARTED, 1u);
        if (started != NULL) LNV_CHECK(started->position_ns >= 0 && started->position_ns <= TP_MS(11));
        if (round == 1) LNV_CHECK_OK(lnv_media_player_play(q.g.player));
        tq_run_(&q, 900);
        tq_check_handover_(&q);
        LNV_CHECK_EQ_INT(tp_pos_(&q.g).content_ns, round == 0 ? TP_MS(50) : TP_MS(500));
        tq_close_(&q);
    }
}

/* Items shorter than what the stream holds. When one has begun, its end is in the stream already: too late for another. */
static void test_queue_short_items(void)
{
    static TqRig_ q;
    const TqPart_ want[2] = { { 0u, 0, 2400, 0.0f }, { 1u, 0, 2400, 0.0f } };
    int k;
    for (k = 0; k < 2; ++k) {
        TpDesc_ d = {0};
        d.frames = 2400u;
        d.flags = k == 0 ? LNV_MEDIA_PLAYER_MANUAL : 0u;
        LNV_REQUIRE(tq_open_(&q, &d));
        tq_add_(&q, 1u, 48000u, 2400u, false);
        tq_add_(&q, 2u, 48000u, 2400u, false);
        tq_add_(&q, 3u, 48000u, 0u, false); /* nothing at all */
        LNV_CHECK_OK(tq_queue_(&q, 1u));
        LNV_CHECK_OK(lnv_media_player_play(q.g.player));
        tq_run_(&q, 40);
        LNV_CHECK_EQ_INT(tq_queue_(&q, 2u), LNV_ERR_BUSY);
        tq_run_(&q, 20);
        LNV_CHECK_EQ_U64(tp_pos_(&q.g).item_id, 1u);
        LNV_CHECK_EQ_INT(tq_queue_(&q, 2u), LNV_ERR_PRECONDITION);
        tq_run_(&q, 100);
        (void)tq_check_(&q, 0u, want, 2u, true);
        tq_check_handover_(&q);

        lnv_media_player_close(q.g.player);
        LNV_CHECK_OK(lnv_media_player_open(q.g.player, q.src[2]));
        LNV_CHECK_OK(tq_queue_(&q, 3u));
        LNV_CHECK_OK(lnv_media_player_play(q.g.player));
        tq_run_(&q, 200);
        LNV_CHECK(tq_event_(&q, LNV_MEDIA_EVENT_ITEM_STARTED, 3u) != NULL);
        LNV_CHECK_EQ_INT(q.g.ev[LNV_MEDIA_EVENT_ENDED], 2);
        LNV_CHECK_EQ_U64(tp_pos_(&q.g).item_id, 3u);
        tq_close_(&q);
    }
}

/* Lets a reader go on after a while, in case the test waits for it by mistake. */
typedef struct TqLater_ {
    TpMem_      *mem;
    int          ms;
    LnvAtomicU32 done;
} TqLater_;

static void tq_release_later_(void *user)
{
    TqLater_ *l = (TqLater_ *)user;
    const int64_t end_ns = lnv_time_now_ns() + TP_MS(l->ms); /* sleeping for 1 ms can take 6 ms, as on the macOS machines of the CI */
    while (lnv_time_now_ns() < end_ns && lnv_atomic_load_u32(&l->done, LNV_ORDER_ACQUIRE) == 0u) lnv_sleep_ns(1000000ULL);
    lnv_atomic_store_u32(&l->mem->hold_at, 0u, LNV_ORDER_RELEASE);
}

static void tq_wait_held_(TpMem_ *mem)
{
    int i;
    for (i = 0; i < 3000 && lnv_atomic_load_u32(&mem->held, LNV_ORDER_ACQUIRE) == 0u; ++i) lnv_sleep_ns(1000000ULL);
    LNV_CHECK_EQ_INT(lnv_atomic_load_u32(&mem->held, LNV_ORDER_ACQUIRE), 1);
}

/* The next song comes from a slow server. The current one does not stop for it, and neither does the owner. If it is not
 * there in time, all of it follows as soon as it is. */
static void test_queue_from_a_slow_server(void)
{
    static TqRig_ q;
    int k, i;
    for (k = 0; k < 5; ++k) {
        const int failed = lnv_test_current_failed();
        const TqPart_ a[1] = { { 0u, 0, 48000, 0.0f } }, b[1] = { { 1u, 0, 24000, 0.0f } };
        const TqPart_ both[2] = { { 0u, 0, 48000, 0.0f }, { 1u, 0, 24000, 0.0f } };
        TpDesc_ d = {0};
        TqLater_ later;
        LnvThread *thread = NULL;
        int64_t t0;
        d.frames = 48000u;
        LNV_REQUIRE(tq_open_(&q, &d));
        tq_add_(&q, 1u, 48000u, 24000u, false);
        lnv_atomic_store_u32(&q.mem[1].hold_at, k % 2 == 0 ? 1u : 44u, LNV_ORDER_RELEASE); /* the header, or the first sound */
        later.mem = &q.mem[1];
        later.ms = 10000;
        lnv_atomic_store_u32(&later.done, 0u, LNV_ORDER_RELAXED);
        LNV_REQUIRE(lnv_thread_create(NULL, tq_release_later_, &later, "later", &thread) == LNV_OK);
        t0 = lnv_time_now_ns();
        LNV_CHECK_OK(tq_queue_(&q, 1u));
        LNV_CHECK_OK(lnv_media_player_play(q.g.player));
        tq_wait_held_(&q.mem[1]);
        tq_run_(&q, 600);
        if (k < 2) { /* in time */
            lnv_atomic_store_u32(&later.done, 1u, LNV_ORDER_RELEASE);
            lnv_thread_join(thread);
            tq_run_(&q, 1100);
            (void)tq_check_(&q, 0u, both, 2u, true);
            tq_check_handover_(&q);
        } else {
            tq_run_(&q, 200);
            lnv_sleep_ns(100000000ULL); /* the rest of the current one gets into the stream */
            q.hungry = true;            /* and nothing more until the next one comes */
            tq_run_(&q, 400);
            LNV_CHECK_EQ_INT(q.g.ev[LNV_MEDIA_EVENT_ENDED], 0);
            LNV_CHECK_EQ_INT(tp_pos_(&q.g).state, LNV_MEDIA_PLAYER_PLAYING);
            LNV_CHECK_EQ_INT(tp_pos_(&q.g).content_ns, TP_MS(1000));
            LNV_CHECK_EQ_U64(tp_pos_(&q.g).item_id, 0u);
            (void)tq_check_(&q, 0u, a, 1u, true);
            LNV_CHECK_EQ_INT(lnv_atomic_load_u32(&q.mem[1].held, LNV_ORDER_ACQUIRE), 1);
            if (k == 4) { /* the listener has had enough */
                LNV_CHECK_OK(lnv_media_player_clear_next(q.g.player));
                for (i = 0; i < 300 && q.g.ev[LNV_MEDIA_EVENT_ENDED] == 0u; ++i) {
                    tq_run_(&q, 10);
                    lnv_sleep_ns(1000000ULL);
                }
                LNV_CHECK_EQ_INT(q.g.ev[LNV_MEDIA_EVENT_ENDED], 1);
                LNV_CHECK_EQ_INT(q.g.ev[LNV_MEDIA_EVENT_ITEM_RELEASED], 0); /* it is still being read */
                LNV_CHECK_EQ_INT(lnv_atomic_load_u32(&q.mem[1].held, LNV_ORDER_ACQUIRE), 1);
            }
            LNV_CHECK(lnv_time_now_ns() - t0 < TP_MS(9000));
            lnv_atomic_store_u32(&later.done, 1u, LNV_ORDER_RELEASE);
            lnv_thread_join(thread);
            for (i = 0; i < 3000 && q.g.ev[LNV_MEDIA_EVENT_ITEM_STARTED] == 0u && q.g.ev[LNV_MEDIA_EVENT_ITEM_RELEASED] == 0u; ++i) {
                tq_run_(&q, 10);
                lnv_sleep_ns(1000000ULL);
            }
            if (k == 4) {
                tq_check_alone_(&q, true);
            } else {
                uint32_t at = 48000u;
                q.hungry = false;
                tq_run_(&q, 700);
                while (at < q.count && tq_number_(&q, at, 1.0f) == TQ_SILENT) at++;
                (void)tq_check_(&q, at, b, 1u, true);
                tq_check_handover_(&q);
            }
        }
        LNV_CHECK_EQ_INT(q.mem[1].cancels, 0); /* a cancelled reader need not work again */
        tq_close_(&q);
        if (lnv_test_current_failed() != failed) printf("  in case %d\n", k);
    }
}

/* Closing does not wait for the server: the reader is told to stop. */
static int64_t tq_read_until_cancelled_(void *user, void *buf, size_t bytes)
{
    TpMem_ *m = (TpMem_ *)user;
    if (lnv_atomic_load_u32(&m->hold_at, LNV_ORDER_ACQUIRE) == 0u) return tp_mem_read_(user, buf, bytes);
    lnv_atomic_store_u32(&m->held, 1u, LNV_ORDER_RELEASE);
    while (lnv_atomic_load_u32(&m->busy, LNV_ORDER_ACQUIRE) == 0u) lnv_sleep_ns(1000000ULL);
    return -1;
}

static void tq_cancel_(void *user) { lnv_atomic_store_u32(&((TpMem_ *)user)->busy, 1u, LNV_ORDER_RELEASE); }

static void test_queue_and_close(void)
{
    static TqRig_ q;
    int k;
    for (k = 0; k < 3; ++k) {
        TpDesc_ d = {0};
        LnvMediaPlayerItemDesc it = tq_desc_(2u, 0, 0);
        d.frames = 48000u;
        LNV_REQUIRE(tq_open_(&q, &d));
        tq_add_(&q, 1u, 48000u, 24000u, false);
        tq_add_(&q, 2u, 48000u, 24000u, false);
        q.src[1]->reader.custom.read = tq_read_until_cancelled_;
        q.src[1]->reader.custom.cancel = tq_cancel_;
        lnv_atomic_store_u32(&q.mem[1].hold_at, 1u, LNV_ORDER_RELEASE);
        LNV_CHECK_OK(lnv_media_player_play(q.g.player));
        tq_run_(&q, 100);
        LNV_CHECK_OK(tq_queue_(&q, 1u));
        tq_wait_held_(&q.mem[1]);
        if (k == 2) LNV_CHECK_OK(lnv_media_player_clear_next(q.g.player)); /* nor for one that was taken back */
        if (k == 0) lnv_media_player_close(q.g.player);
        else LNV_CHECK_OK(lnv_media_player_open_item(q.g.player, q.src[2], &it));
        lnv_media_source_destroy(q.src[1]); /* free at once */
        q.src[1] = NULL;
        lnv_media_source_destroy(q.g.src);
        q.g.src = NULL;
        tp_drain_(&q.g);
        LNV_CHECK_EQ_INT(q.g.item_count, 0); /* and nobody says so again */
        LNV_CHECK_EQ_INT(tp_pos_(&q.g).state, k == 0 ? LNV_MEDIA_PLAYER_IDLE : LNV_MEDIA_PLAYER_READY);
        LNV_CHECK_EQ_U64(tp_pos_(&q.g).item_id, k == 0 ? 0u : 2u);
        tq_close_(&q);
    }

    /* A song that waits, but is not being read, can still be used afterwards. */
    {
        const TqPart_ b[1] = { { 1u, 0, 24000, 0.0f } };
        TpDesc_ d = {0};
        int i;
        d.frames = 48000u;
        LNV_REQUIRE(tq_open_(&q, &d));
        tq_add_(&q, 1u, 48000u, 24000u, false);
        LNV_CHECK_OK(tq_queue_(&q, 1u));
        for (i = 0; i < 3000 && lnv_atomic_load_u32(&q.mem[1].reached, LNV_ORDER_ACQUIRE) < 44u + 2048u * 4u; ++i) lnv_sleep_ns(1000000ULL);
        lnv_sleep_ns(30000000ULL);
        lnv_media_player_close(q.g.player);
        LNV_CHECK_EQ_INT(q.mem[1].cancels, 0);
        LNV_CHECK_OK(lnv_media_player_open(q.g.player, q.src[1]));
        LNV_CHECK_OK(lnv_media_player_play(q.g.player));
        tq_run_(&q, 600);
        (void)tq_check_(&q, 0u, b, 1u, true);
        tq_close_(&q);
    }
}

/* Where the header is wrong about the length, what counts is what the decoder gives: nothing is lost and there is no gap. */
static void test_queue_with_wrong_lengths(void)
{
    static TqRig_ q;
    int k;
    for (k = 0; k < 4; ++k) {
        const int failed = lnv_test_current_failed();
        const TqPart_ want[2] = { { 0u, 0, 30000, 0.0f }, { 1u, 0, 30000, 0.0f } };
        TpDesc_ d = {0};
        d.frames = 30000u;
        d.flags = LNV_MEDIA_PLAYER_MANUAL;
        LNV_REQUIRE(tq_open_(&q, &d));
        tq_add_(&q, 1u, 48000u, 30000u, false);
        lnv_media_player_close(q.g.player);
        q.g.src->track.duration_ns = k == 0 ? TP_MS(100) : k == 1 ? TP_MS(5000) : k == 2 ? 0 : TP_MS(625);
        q.src[1]->track.duration_ns = k == 0 ? TP_MS(5000) : k == 1 ? TP_MS(100) : 0;
        LNV_CHECK_OK(lnv_media_player_open(q.g.player, q.g.src));
        LNV_CHECK_OK(tq_queue_(&q, 1u));
        LNV_CHECK_OK(lnv_media_player_play(q.g.player));
        tq_run_(&q, 620);
        LNV_CHECK_EQ_U64(tp_pos_(&q.g).item_id, 0u);
        tq_run_(&q, 20);
        LNV_CHECK_EQ_U64(tp_pos_(&q.g).item_id, 1u);
        tq_run_(&q, 800);
        (void)tq_check_(&q, 0u, want, 2u, true);
        tq_check_handover_(&q);
        tq_close_(&q);
        if (lnv_test_current_failed() != failed) printf("  in case %d\n", k);
    }
}

/* The slider near the seam. What was in the stream of the next item is thrown away, and it follows all the same. */
static void test_queue_and_seek(void)
{
    static TqRig_ q;
    int k;
    for (k = 0; k < 12; ++k) {
        const int failed = lnv_test_current_failed();
        const bool shared = k % 6 == 5, worker = k >= 6;
        const TqPart_ want[2] = { { 0u, -1, 96000, 0.0f }, { shared ? 0u : 1u, shared ? 9600 : 0, shared ? 19200 : 24000, 0.0f } };
        TpDesc_ d = {0};
        LnvMediaPlayerItemDesc it = tq_desc_(1u, shared ? TP_MS(200) : 0, shared ? TP_MS(400) : 0);
        uint32_t at, sync;
        int64_t to_ns, first;
        d.frames = 96000u;
        d.flags = worker ? 0u : LNV_MEDIA_PLAYER_MANUAL;
        LNV_REQUIRE(tq_open_(&q, &d));
        tq_add_(&q, 1u, 48000u, 24000u, false);
        LNV_CHECK_OK(lnv_media_player_queue_next(q.g.player, shared ? q.g.src : q.src[1], &it));
        LNV_CHECK_OK(lnv_media_player_play(q.g.player));
        /* Before the next item is in the stream; when it is there; twice in a row; to the very end; while paused. */
        tq_run_(&q, k % 6 == 0 ? 1000 : 1900);
        to_ns = k % 6 == 3 ? TP_MS(2000) : k % 6 == 2 ? TP_MS(1950) : TP_MS(1200);
        if (k % 6 == 4) LNV_CHECK_OK(lnv_media_player_pause(q.g.player));
        if (k % 6 == 2) {
            LNV_CHECK_OK(lnv_media_player_seek(q.g.player, TP_MS(500), LNV_MEDIA_SEEK_EXACT));
            tq_run_(&q, 10);
        }
        LNV_CHECK_OK(lnv_media_player_seek(q.g.player, to_ns, LNV_MEDIA_SEEK_EXACT));
        LNV_CHECK_EQ_INT(tp_pos_(&q.g).content_ns, to_ns);
        LNV_CHECK_EQ_U64(tp_pos_(&q.g).item_id, 0u);
        if (k % 6 == 4) LNV_CHECK_OK(lnv_media_player_play(q.g.player));
        at = q.count;
        tq_run_(&q, 1700);
        sync = tq_sync_(&q, at + 240u); /* the old sound fades out, the new one in */
        if (k % 6 == 3) {
            const TqPart_ only[1] = { { 1u, -1, 24000, 0.0f } };
            first = tq_check_(&q, sync, only, 1u, true);
            LNV_CHECK(first < 960); /* the fade of the start is in it */
        } else {
            first = tq_check_(&q, sync, want, 2u, true);
            LNV_CHECK(first >= to_ns / 1000000 * 48 && first <= to_ns / 1000000 * 48 + 960);
        }
        tq_check_handover_(&q);
        if (!worker) LNV_CHECK_EQ_INT(q.g.ev[LNV_MEDIA_EVENT_SEEK_COMPLETED], k % 6 == 2 ? 2 : 1);
        LNV_CHECK(q.g.ev[LNV_MEDIA_EVENT_SEEK_COMPLETED] >= 1u);
        tq_close_(&q);
        if (lnv_test_current_failed() != failed) printf("  in case %d\n", k);
    }
}

/* Right after the next item has begun, the slider is its slider. */
static void test_seek_after_the_next_began(void)
{
    static TqRig_ q;
    const TqPart_ want[1] = { { 1u, -1, 48000, 0.0f } };
    TpDesc_ d = {0};
    uint32_t at;
    int t, polled;
    for (polled = 0; polled < 2; ++polled) {
        d.frames = 24000u;
        d.file = NULL;
        d.flags = LNV_MEDIA_PLAYER_MANUAL;
        LNV_REQUIRE(tq_open_(&q, &d));
        tq_add_(&q, 1u, 48000u, 48000u, false);
        LNV_CHECK_OK(tq_queue_(&q, 1u));
        LNV_CHECK_OK(lnv_media_player_play(q.g.player));
        for (t = 0; t < 490; t += 10) tq_run_(&q, 10);
        if (polled != 0) tq_run_(&q, 20);
        else { /* nobody has looked since it began */
            LNV_CHECK_OK(lnv_media_player_step_manual(q.g.player, 0u, UINT32_MAX));
            LNV_CHECK_OK(lnv_audio_output_render_offline(q.g.out, q.g.block, 960u));
        }
        LNV_CHECK_OK(lnv_media_player_seek(q.g.player, TP_MS(700), LNV_MEDIA_SEEK_EXACT));
        LNV_CHECK_EQ_U64(tp_pos_(&q.g).item_id, 1u);
        LNV_CHECK_EQ_INT(tp_pos_(&q.g).content_ns, TP_MS(700));
        at = q.count + 240u;
        tq_run_(&q, 500);
        LNV_CHECK_NEAR(tq_check_(&q, tq_sync_(&q, at), want, 1u, true), 48 * 710, 480);
        tq_check_handover_(&q);
        tq_close_(&q);
    }
}

/* A stream that cannot seek can be the next one. But if its sound has to be thrown away again, it cannot come back: it is
 * reported, and the current item plays to its end. */
static void test_queue_a_stream(void)
{
    static TqRig_ q;
    const TqPart_ both[2] = { { 0u, 0, 96000, 0.0f }, { 1u, 0, 24000, 0.0f } };
    const TqPart_ again[2] = { { 0u, -1, 96000, 0.0f }, { 1u, 0, 24000, 0.0f } };
    int k;
    for (k = 0; k < 5; ++k) {
        const int failed = lnv_test_current_failed();
        TpDesc_ d = {0};
        const TpItemEvent_ *lost;
        d.frames = 96000u;
        d.flags = LNV_MEDIA_PLAYER_MANUAL;
        LNV_REQUIRE(tq_open_(&q, &d));
        tq_add_(&q, 1u, 48000u, 24000u, true);
        LNV_CHECK_OK(tq_queue_(&q, 1u));
        LNV_CHECK_OK(lnv_media_player_play(q.g.player));
        tq_run_(&q, k == 1 ? 1000 : 1900);
        if (k == 1 || k == 2) LNV_CHECK_OK(lnv_media_player_seek(q.g.player, TP_MS(1500), LNV_MEDIA_SEEK_EXACT));
        if (k == 3) tp_change_output_(&q.g, tp_standard_(&q.g, 0));
        if (k == 4) LNV_CHECK_OK(lnv_media_player_set_loop_range(q.g.player, TP_MS(1500), TP_MS(1950)));
        tq_run_(&q, 100);
        if (k == 4) LNV_CHECK_OK(lnv_media_player_set_loop_range(q.g.player, 0, 0));
        tq_run_(&q, 1300);
        lost = tq_event_(&q, LNV_MEDIA_EVENT_ITEM_FAILED, 1u);
        if (k < 2) {
            LNV_CHECK(lost == NULL);
            (void)tq_check_(&q, k == 0 ? 0u : tq_sync_(&q, 48000u + 240u), k == 0 ? both : again, 2u, true);
            tq_check_handover_(&q);
        } else {
            LNV_CHECK(lost != NULL);
            if (lost != NULL) LNV_CHECK_EQ_INT(lost->error, LNV_ERR_UNSUPPORTED);
            if (lost != NULL) LNV_CHECK(tq_event_(&q, LNV_MEDIA_EVENT_ITEM_RELEASED, 1u) > lost);
            tq_check_alone_(&q, true);
            (void)tq_check_(&q, tq_sync_(&q, 91200u + (k == 4 ? 4800u : 0u) + 240u), again, 1u, true);
        }
        tq_close_(&q);
        if (lnv_test_current_failed() != failed) printf("  in case %d\n", k);
    }
}

/* Back at 1x what the stretcher holds is decoded again. Not if the next item, a stream, would be lost with it. */
static void test_queue_a_stream_and_back_to_1x(void)
{
    static TqRig_ q;
    TpDesc_ d = {0};
    int i;
    d.frames = 96000u;
    d.flags = LNV_MEDIA_PLAYER_MANUAL;
    LNV_REQUIRE(tq_open_(&q, &d));
    tq_add_(&q, 1u, 48000u, 48000u, true);
    LNV_CHECK_OK(lnv_media_player_set_rate(q.g.player, 1.5f));
    LNV_CHECK_OK(tq_queue_(&q, 1u));
    LNV_CHECK_OK(lnv_media_player_play(q.g.player));
    for (i = 0; i < 300 && tp_pos_(&q.g).content_ns < TP_MS(1900); ++i) tq_run_(&q, 10);
    LNV_CHECK_OK(lnv_media_player_set_rate(q.g.player, 1.0f));
    tq_run_(&q, 1600);
    tq_check_handover_(&q);
    tq_close_(&q);
}

/* Another output at any moment: what is heard goes on where it was, and the next item follows without a gap. */
static void test_queue_and_output_change(void)
{
    static TqRig_ q;
    int k;
    for (k = 0; k < 14; ++k) {
        const int failed = lnv_test_current_failed();
        const TqPart_ want[2] = { { 0u, -1, 96000, 0.0f }, { 1u, 0, 24000, 0.0f } };
        TpDesc_ d = {0};
        int64_t at_ns, first;
        uint32_t at;
        d.frames = 96000u;
        d.flags = k < 7 ? LNV_MEDIA_PLAYER_MANUAL : 0u;
        d.bitperfect = k % 7 >= 5;
        LNV_REQUIRE(tq_open_(&q, &d));
        tq_add_(&q, 1u, 48000u, 24000u, false);
        LNV_CHECK_OK(tq_queue_(&q, 1u));
        LNV_CHECK_OK(lnv_media_player_play(q.g.player));
        tq_run_(&q, k % 7 == 0 || k % 7 == 3 ? 1000 : 1900); /* the next one waits, or is in the stream already */
        if (k % 7 == 2) LNV_CHECK_OK(lnv_media_player_pause(q.g.player));
        at_ns = tp_pos_(&q.g).content_ns;
        /* From mixer to mixer, to BITPERFECT and back. */
        if (k % 7 == 3 || k % 7 == 4 || k % 7 == 6) {
            tp_change_output_(&q.g, tp_new_output_(&q.g, LNV_AUDIO_MODE_BITPERFECT, LNV_AUDIO_FMT_S16, 48000u, 0));
        } else {
            tp_change_output_(&q.g, tp_standard_(&q.g, 0));
        }
        LNV_CHECK_EQ_INT(tp_pos_(&q.g).content_ns, at_ns);
        LNV_CHECK_EQ_U64(tp_pos_(&q.g).item_id, 0u);
        if (k % 7 == 2) {
            tq_run_(&q, 50);
            LNV_CHECK_EQ_INT(tp_pos_(&q.g).content_ns, at_ns);
            LNV_CHECK_OK(lnv_media_player_play(q.g.player));
        }
        at = q.count;
        tq_run_(&q, 1700);
        first = tq_check_(&q, tq_sync_(&q, at), want, 2u, true);
        LNV_CHECK(first >= at_ns * 48 / 1000000 && first <= at_ns * 48 / 1000000 + 240);
        tq_check_handover_(&q);
        tq_close_(&q);
        if (lnv_test_current_failed() != failed) printf("  in case %d\n", k);
    }
}

/* The bytes of both files, across the seam, without anything between them. */
static void test_queue_bitperfect(void)
{
    static const uint32_t k_bits[3] = { 16u, 24u, 24u };
    static TqRig_ q;
    int k;
    for (k = 0; k < 3; ++k) {
        const LnvAudioFormat fmt = k == 0 ? LNV_AUDIO_FMT_S16 : k == 1 ? LNV_AUDIO_FMT_S24_PACKED : LNV_AUDIO_FMT_S32;
        const uint32_t frame = lnv_audio_format_bytes_(fmt) * 2u, frames = 30030u, other = 25200u;
        TpDesc_ d = {0};
        LnvMediaPlayerItemDesc it = tq_desc_(1u, 0, 0);
        uint8_t *want = (uint8_t *)malloc((size_t)(frames + other) * frame);
        uint8_t *got = (uint8_t *)malloc((size_t)(frames + other) * frame);
        uint32_t i, n;
        d.rate = 44100u;
        d.frames = frames;
        d.flags = LNV_MEDIA_PLAYER_MANUAL;
        d.bitperfect = true;
        d.out_format = fmt;
        d.noise_bits = k_bits[k];
        LNV_REQUIRE(want != NULL && got != NULL && tq_open_(&q, &d));
        q.wav[1] = tp_make_noise_(44100u, other + 777u, k_bits[k], &q.mem[1].size);
        LNV_REQUIRE(q.wav[1] != NULL);
        /* Not the same noise again. */
        memmove(q.wav[1] + 44u, q.wav[1] + 44u + 777u * (k_bits[k] / 4u), (size_t)other * (k_bits[k] / 4u));
        q.mem[1].data = q.wav[1];
        q.src[1] = tq_source_(q.g.ctx, &q.mem[1], false);
        tp_as_integers_(want, q.g.wav + 44u, frames * 2u, k_bits[k], fmt);
        tp_as_integers_(want + (size_t)frames * frame, q.wav[1] + 44u, other * 2u, k_bits[k], fmt);
        it.gain = 0.5f;
        LNV_CHECK_EQ_INT(lnv_media_player_queue_next(q.g.player, q.src[1], &it), LNV_ERR_UNSUPPORTED);
        it.gain = 1.0f;
        it.overlap_ns = TP_MS(10);
        LNV_CHECK_EQ_INT(lnv_media_player_queue_next(q.g.player, q.src[1], &it), LNV_ERR_UNSUPPORTED);
        it.overlap_ns = 0;
        tq_add_(&q, 2u, 48000u, 4800u, false);
        LNV_CHECK_EQ_INT(tq_queue_(&q, 2u), LNV_ERR_UNSUPPORTED); /* another rate */
        if (k > 0) {
            tq_add_(&q, 3u, 44100u, 4410u, false);
            LNV_CHECK_EQ_INT(tq_queue_(&q, 3u), LNV_ERR_UNSUPPORTED); /* 16 bits */
        }
        LNV_CHECK_OK(lnv_media_player_queue_next(q.g.player, q.src[1], &it));
        LNV_CHECK_OK(lnv_media_player_play(q.g.player));
        for (i = 0u; i < frames + other; i += n) {
            n = frames + other - i < 441u ? frames + other - i : 441u;
            LNV_CHECK_OK(lnv_media_player_step_manual(q.g.player, 0u, UINT32_MAX));
            LNV_CHECK_OK(lnv_audio_output_render_offline(q.g.out, got + (size_t)i * frame, n));
            tp_drain_(&q.g);
        }
        LNV_CHECK(memcmp(got, want, (size_t)(frames + other) * frame) == 0);
        LNV_CHECK_EQ_INT(q.g.ev[LNV_MEDIA_EVENT_ITEM_STARTED], 1);
        LNV_CHECK_EQ_INT(q.g.ev[LNV_MEDIA_EVENT_ERROR], 0);
        free(want);
        free(got);
        tq_close_(&q);
    }
}

/* An output that takes the samples as they are takes no gain, neither at first nor later. */
static void test_gain_and_bitperfect(void)
{
    static TqRig_ q;
    TpDesc_ d = {0};
    LnvMediaPlayerItemDesc it = tq_desc_(1u, 0, 0);
    LnvAudioOutput *hifi;
    d.frames = 48000u;
    d.flags = LNV_MEDIA_PLAYER_MANUAL;
    LNV_REQUIRE(tq_open_(&q, &d));
    tq_add_(&q, 1u, 48000u, 48000u, false);
    hifi = tp_new_output_(&q.g, LNV_AUDIO_MODE_BITPERFECT, LNV_AUDIO_FMT_S16, 48000u, 0);
    it.gain = 0.5f;
    LNV_CHECK_OK(lnv_media_player_queue_next(q.g.player, q.src[1], &it));
    LNV_CHECK_EQ_INT(lnv_media_player_set_audio_output(q.g.player, hifi, K_TP_MASTER_), LNV_ERR_PRECONDITION);
    LNV_CHECK_OK(lnv_media_player_clear_next(q.g.player));
    LNV_CHECK_OK(lnv_media_player_open_item(q.g.player, q.src[1], &it));
    LNV_CHECK_EQ_INT(lnv_media_player_set_audio_output(q.g.player, hifi, K_TP_MASTER_), LNV_ERR_PRECONDITION);
    lnv_media_player_close(q.g.player);
    LNV_CHECK_OK(lnv_media_player_set_audio_output(q.g.player, hifi, K_TP_MASTER_));
    LNV_CHECK_EQ_INT(lnv_media_player_open_item(q.g.player, q.src[1], &it), LNV_ERR_UNSUPPORTED);
    it.gain = 1.0f;
    LNV_CHECK_OK(lnv_media_player_open_item(q.g.player, q.src[1], &it));
    lnv_media_player_close(q.g.player);
    LNV_CHECK_OK(lnv_media_player_set_audio_output(q.g.player, NULL, K_TP_MASTER_));
    lnv_audio_output_close(hifi);
    tq_close_(&q);
}

/* Without sound the clock says when an item is over: without an output, at a rate that cannot be played, and when the
 * output goes away and comes back. */
static void test_queue_without_sound(void)
{
    static TqRig_ q;
    int k, i;
    for (k = 0; k < 8; ++k) {
        const int failed = lnv_test_current_failed();
        const float rate = k % 4 == 1 ? 4.0f : 1.0f;
        const bool shared = k % 4 == 3;
        TpDesc_ d = {0};
        LnvMediaPlayerItemDesc it = tq_desc_(1u, 0, shared ? TP_MS(200) : 0);
        LnvMediaPlayerEvent ev;
        int64_t t0, started_ns = 0, ended_ns = 0;
        uint32_t released = 0u;
        d.frames = 48u * 300u;
        d.flags = k < 4 ? LNV_MEDIA_PLAYER_MANUAL : 0u;
        d.no_output = k % 4 == 0 || shared;
        LNV_REQUIRE(tq_open_(&q, &d));
        tq_add_(&q, 1u, 48000u, 48u * 200u, false);
        if (k % 4 == 1) LNV_CHECK_OK(lnv_media_player_set_rate(q.g.player, rate));
        if (k % 4 == 2) tp_change_output_(&q.g, NULL);
        LNV_CHECK_OK(lnv_media_player_queue_next(q.g.player, shared ? q.g.src : q.src[1], &it));
        t0 = lnv_time_now_ns();
        LNV_CHECK_OK(lnv_media_player_play(q.g.player));
        for (i = 0; i < 3000 && ended_ns == 0; ++i) {
            LnvMediaPosition pos;
            if (q.g.manual) LNV_CHECK_OK(lnv_media_player_step_manual(q.g.player, 0u, UINT32_MAX));
            pos = tp_pos_(&q.g);
            LNV_CHECK_EQ_INT(pos.duration_ns, pos.item_id == 0u ? TP_MS(300) : TP_MS(200));
            while (lnv_media_player_poll_event(q.g.player, &ev)) {
                if (ev.type == LNV_MEDIA_EVENT_ITEM_STARTED && ev.item_id == 1u) started_ns = lnv_time_now_ns() - t0;
                if (ev.type == LNV_MEDIA_EVENT_ITEM_RELEASED && ev.item_id == 0u) released++;
                if (ev.type == LNV_MEDIA_EVENT_ENDED) ended_ns = lnv_time_now_ns() - t0;
                LNV_CHECK(ev.type != LNV_MEDIA_EVENT_ERROR && ev.type != LNV_MEDIA_EVENT_ITEM_FAILED);
            }
            lnv_sleep_ns(1000000ULL);
        }
        for (i = 0; i < 3000 && released == 0u; ++i) {
            while (lnv_media_player_poll_event(q.g.player, &ev)) released += ev.type == LNV_MEDIA_EVENT_ITEM_RELEASED ? 1u : 0u;
            lnv_sleep_ns(1000000ULL);
        }
        LNV_CHECK_EQ_INT(released, 1);
        LNV_CHECK((double)started_ns >= (double)TP_MS(300) / (double)rate - 1000.0);
        LNV_CHECK((double)ended_ns >= (double)TP_MS(500) / (double)rate - 1000.0);
        LNV_CHECK((double)ended_ns <= (double)TP_MS(500) / (double)rate + (double)TP_MS(400));
        LNV_CHECK_EQ_INT(tp_pos_(&q.g).content_ns, TP_MS(200));
        tq_close_(&q);
        if (lnv_test_current_failed() != failed) printf("  in case %d\n", k);
    }
}

/* The sound goes off with the next item in the stream already, and comes back in the current item, or in the next one. */
static void test_queue_over_a_silent_rate(void)
{
    static TqRig_ q;
    int k;
    for (k = 0; k < 4; ++k) {
        const int failed = lnv_test_current_failed();
        const TqPart_ both[2] = { { 0u, -1, 96000, 0.0f }, { 1u, 0, 96000, 0.0f } }, second[1] = { { 1u, -1, 96000, 0.0f } };
        TpDesc_ d = {0};
        LnvMediaPosition pos;
        int64_t first, at_ns, now, end_ns;
        uint32_t at;
        d.frames = 96000u;
        d.flags = k < 2 ? LNV_MEDIA_PLAYER_MANUAL : 0u;
        LNV_REQUIRE(tq_open_(&q, &d));
        tq_add_(&q, 1u, 48000u, 96000u, false);
        LNV_CHECK_OK(tq_queue_(&q, 1u));
        LNV_CHECK_OK(lnv_media_player_play(q.g.player));
        tq_run_(&q, 1800);
        LNV_CHECK_OK(lnv_media_player_set_rate(q.g.player, 0.3f));
        if (k % 2 == 1) LNV_CHECK_OK(lnv_media_player_set_rate(q.g.player, 4.0f));
        end_ns = lnv_time_now_ns() + TP_MS(120);
        /* 36 ms of the item, or 480 and so into the next one, for which the player's thread has to wake up in time. */
        while ((now = lnv_time_now_ns()) < end_ns || (k % 2 == 1 && tp_pos_(&q.g).item_id == 0u && now < end_ns + TP_MS(3000))) {
            if (q.g.manual) LNV_CHECK_OK(lnv_media_player_step_manual(q.g.player, 0u, UINT32_MAX));
            lnv_sleep_ns(1000000ULL);
            tp_drain_(&q.g);
        }
        LNV_CHECK_OK(lnv_media_player_set_rate(q.g.player, 1.0f));
        pos = tp_pos_(&q.g);
        LNV_CHECK_EQ_U64(pos.item_id, (uint64_t)(k % 2));
        at_ns = pos.content_ns;
        at = q.count + 240u;
        tq_run_(&q, 2500);
        first = tq_check_(&q, tq_sync_(&q, at), k % 2 == 0 ? both : second, k % 2 == 0 ? 2u : 1u, true);
        LNV_CHECK(first >= at_ns * 48 / 1000000 - 48 && first <= at_ns * 48 / 1000000 + 1000);
        tq_check_handover_(&q);
        tq_close_(&q);
        if (lnv_test_current_failed() != failed) printf("  in case %d\n", k);
    }
}

/* Nobody polls for a long time. Other events may get lost, but not that a source is free. Four of these can wait. */
static void test_queue_releases_are_not_lost(void)
{
    static TqRig_ q;
    LnvMediaPlayerEvent ev;
    int k, i;
    for (k = 0; k < 2; ++k) {
        uint32_t seen = 0u, others = 0u;
        TpDesc_ d = {0};
        d.frames = 48000u * 20u;
        d.flags = k == 0 ? LNV_MEDIA_PLAYER_MANUAL : 0u;
        LNV_REQUIRE(tq_open_(&q, &d));
        for (i = 1; i <= 5; ++i) tq_add_(&q, (uint32_t)i, 48000u, 4800u, false);
        LNV_CHECK_OK(lnv_media_player_play(q.g.player));
        for (i = 1; i <= 4; ++i) {
            LNV_CHECK_OK(tq_queue_(&q, (uint32_t)i));
            if (k == 1) lnv_sleep_ns(5000000ULL);
            LNV_CHECK_OK(lnv_media_player_clear_next(q.g.player));
        }
        LNV_CHECK_EQ_INT(tq_queue_(&q, 5u), LNV_ERR_BUSY);
        if (k == 1) lnv_sleep_ns(100000000ULL);
        for (i = 0; i < 100; ++i) {
            LNV_CHECK_OK(lnv_media_player_pause(q.g.player));
            LNV_CHECK_OK(lnv_media_player_play(q.g.player));
        }
        LNV_CHECK_EQ_INT(tq_queue_(&q, 5u), LNV_ERR_BUSY);
        while (lnv_media_player_poll_event(q.g.player, &ev)) {
            if (ev.type != LNV_MEDIA_EVENT_ITEM_RELEASED) {
                others++;
                continue;
            }
            seen++;
            LNV_CHECK_EQ_U64(ev.item_id, seen); /* in order */
        }
        LNV_CHECK_EQ_INT(seen, 4);
        LNV_CHECK(others >= 50u);
        LNV_CHECK_OK(tq_queue_(&q, 5u));
        LNV_CHECK_OK(lnv_media_player_clear_next(q.g.player));
        for (i = 0; i < 3000 && q.g.ev[LNV_MEDIA_EVENT_ITEM_RELEASED] == 0u; ++i) {
            tp_drain_(&q.g);
            lnv_sleep_ns(1000000ULL);
        }
        LNV_CHECK_EQ_INT(q.g.ev[LNV_MEDIA_EVENT_ITEM_RELEASED], 1);
        tq_close_(&q);
    }
}

/* An item that cannot be opened is reported while the current one plays, which goes on; another can be queued. One that
 * breaks later is an error, but not before it is heard. */
static void test_queue_with_errors(void)
{
    static TqRig_ q;
    int k;
    for (k = 0; k < 6; ++k) {
        const int failed = lnv_test_current_failed();
        const TqPart_ want[2] = { { 0u, 0, 48000, 0.0f }, { 2u, 0, 24000, 0.0f } };
        TpDesc_ d = {0};
        const TpItemEvent_ *lost;
        d.frames = 48000u;
        d.flags = k % 2 == 0 ? LNV_MEDIA_PLAYER_MANUAL : 0u;
        LNV_REQUIRE(tq_open_(&q, &d));
        tq_add_(&q, 1u, 48000u, 48000u, false);
        tq_add_(&q, 2u, 48000u, 24000u, false);
        q.mem[1].fail_in = k < 2 ? 1u : k < 4 ? 3u : 0u; /* the header, or the first sound */
        q.mem[1].breaks = true;
        LNV_CHECK_OK(tq_queue_(&q, 1u));
        LNV_CHECK_OK(lnv_media_player_play(q.g.player));
        if (k < 4) {
            tq_run_(&q, 200);
            for (; !q.g.manual && q.count < 24000u && q.g.ev[LNV_MEDIA_EVENT_ITEM_RELEASED] == 0u;) tq_run_(&q, 10);
            tq_wait_released_(&q, 1u); /* the rendering here can be faster than the thread that reads */
            lost = tq_event_(&q, LNV_MEDIA_EVENT_ITEM_FAILED, 1u);
            LNV_CHECK(lost != NULL && lost->error != LNV_OK);
            LNV_CHECK(tq_event_(&q, LNV_MEDIA_EVENT_ITEM_RELEASED, 1u) > lost);
            LNV_CHECK_EQ_INT(tp_pos_(&q.g).state, LNV_MEDIA_PLAYER_PLAYING);
            LNV_CHECK_OK(tq_queue_(&q, 2u));
            tq_run_(&q, 1500);
            (void)tq_check_(&q, 0u, want, 2u, true);
            LNV_CHECK_EQ_INT(q.g.ev[LNV_MEDIA_EVENT_ENDED], 1);
            LNV_CHECK_EQ_INT(q.g.ev[LNV_MEDIA_EVENT_ERROR], 0);
        } else {
            LnvMediaPlayerEvent ev;
            uint64_t about = 99u;
            int i;
            if (q.g.manual) {
                tq_run_(&q, 50);
            } else {
                /* Wait until mp_prepare_ has opened the file and pre-decoded its first chunk (KI-1255). */
                for (i = 0; i < 5000 && lnv_atomic_load_u32(&q.mem[1].reached, LNV_ORDER_ACQUIRE) < 44u + 2048u * 4u; ++i) {
                    lnv_sleep_ns(1000000ULL);
                }
                LNV_CHECK(lnv_atomic_load_u32(&q.mem[1].reached, LNV_ORDER_ACQUIRE) >= 44u + 2048u * 4u);
            }
            (void)tp_pos_(&q.g);
            q.mem[1].fail_in = 2u;
            q.last = 48000u; /* the next item has begun there, and it is broken */
            while (q.count < 43200u) tq_render_(&q, 480u);
            for (i = 0; i < 3000 && lnv_atomic_load_u32(&q.mem[1].failed, LNV_ORDER_ACQUIRE) == 0u; ++i) lnv_sleep_ns(1000000ULL);
            LNV_CHECK(lnv_atomic_load_u32(&q.mem[1].failed, LNV_ORDER_ACQUIRE) != 0u); /* it is known 100 ms before it is heard */
            while (q.count < 47520u) tq_render_(&q, 480u);
            LNV_CHECK_EQ_INT(q.g.ev[LNV_MEDIA_EVENT_ERROR], 0);
            LNV_CHECK_EQ_INT(tp_pos_(&q.g).state, LNV_MEDIA_PLAYER_PLAYING);
            if (q.g.manual) LNV_CHECK_OK(lnv_media_player_step_manual(q.g.player, 0u, UINT32_MAX));
            LNV_CHECK_OK(lnv_audio_output_render_offline(q.g.out, q.g.block, 480u));
            memcpy(q.heard + (size_t)q.count * 2u, q.g.block, sizeof(float) * 960u);
            q.count += 480u;
            LNV_CHECK_OK(lnv_audio_output_render_offline(q.g.out, q.g.block, 480u));
            for (i = 0; i < 3000 && about == 99u; ++i) { /* the thread that reads may only find it out now */
                while (lnv_media_player_poll_event(q.g.player, &ev)) {
                    if (ev.type == LNV_MEDIA_EVENT_ERROR) about = ev.item_id;
                }
                if (about == 99u) lnv_sleep_ns(1000000ULL);
            }
            LNV_CHECK_EQ_U64(about, 1u);
            LNV_CHECK_EQ_INT(tp_pos_(&q.g).state, LNV_MEDIA_PLAYER_ERROR);
            (void)tq_check_(&q, 0u, want, 1u, false);
        }
        tq_close_(&q);
        if (lnv_test_current_failed() != failed) printf("  in case %d\n", k);
    }
}

/* Out of memory anywhere: an error or an event, never a leak, and the current item plays on. */
static void test_queue_out_of_memory(void)
{
    static TqRig_ q;
    LnvTrackingAllocator tracker;
    LnvAllocStats st;
    int k, n;
    for (k = 0; k < 2; ++k) {
        bool through = false;
        for (n = 0; n < 40 && !through; ++n) {
            const TqPart_ want[2] = { { 0u, 0, 24000, 0.0f }, { 1u, 0, 9600, 0.0f } };
            TpDesc_ d = {0};
            LnvResult r;
            bool there;
            lnv_tracking_allocator_init(&tracker, lnv_default_allocator());
            d.frames = 24000u;
            d.flags = k == 0 ? LNV_MEDIA_PLAYER_MANUAL : 0u;
            d.alloc = &tracker.iface;
            LNV_REQUIRE(tq_open_(&q, &d));
            tq_add_(&q, 1u, 48000u, 9600u, false);
            if (!q.g.manual) lnv_sleep_ns(20000000ULL);
            lnv_tracking_allocator_fail_after(&tracker, n);
            r = tq_queue_(&q, 1u);
            LNV_CHECK_OK(lnv_media_player_play(q.g.player));
            if (q.g.manual) LNV_CHECK_OK(lnv_media_player_step_manual(q.g.player, 0u, UINT32_MAX));
            else {
                /* Until the thread that reads has run out of it, and not for a fixed time: on a busy machine it has not even begun by then. Once
                 * it gets by with what there is, this waits to the end. */
                int i;
                for (i = 0; i < 500; ++i) {
                    lnv_tracking_allocator_stats(&tracker, &st);
                    if (st.failed_count != 0u) break;
                    lnv_sleep_ns(1000000ULL);
                }
                lnv_sleep_ns(40000000ULL);
            }
            lnv_tracking_allocator_fail_after(&tracker, -1);
            tq_run_(&q, 900);
            there = q.g.ev[LNV_MEDIA_EVENT_ITEM_STARTED] == 1u;
            (void)tq_check_(&q, 0u, want, there ? 2u : 1u, true);
            if (there) {
                tq_check_handover_(&q);
                through = true;
            } else {
                const TpItemEvent_ *lost = tq_event_(&q, LNV_MEDIA_EVENT_ITEM_FAILED, 1u);
                LNV_CHECK_OK(r);
                LNV_CHECK(lost != NULL && lost->error == LNV_ERR_OUT_OF_MEMORY);
                tq_check_alone_(&q, true);
            }
            tq_close_(&q);
            lnv_tracking_allocator_stats(&tracker, &st);
            LNV_CHECK_EQ_INT(st.live_bytes, 0u);
            lnv_tracking_allocator_destroy(&tracker);
        }
        LNV_CHECK(through && n >= 3);
    }
}

/* The loop ends for the next item, after the round that is heard. What the stream has of the round behind it goes. */
static void test_queue_ends_the_loop(void)
{
    static TqRig_ q;
    int k;
    for (k = 0; k < 6; ++k) {
        const int failed = lnv_test_current_failed();
        const uint32_t a = k % 3 == 2 ? 2400u : 24000u; /* the stream holds 6 rounds of the short one */
        const TqPart_ want[3] = { { 0u, 0, (int64_t)a, 0.0f }, { 0u, 0, (int64_t)a, 0.0f }, { 1u, 0, 24000, 0.0f } };
        const TqPart_ last[2] = { { 0u, -1, (int64_t)a, 0.0f }, { 1u, 0, 24000, 0.0f } };
        TpDesc_ d = {0};
        uint32_t generation;
        d.frames = a;
        d.flags = (k < 3 ? LNV_MEDIA_PLAYER_MANUAL : 0u) | LNV_MEDIA_PLAYER_LOOP;
        LNV_REQUIRE(tq_open_(&q, &d));
        tq_add_(&q, 1u, 48000u, 24000u, false);
        LNV_CHECK_OK(lnv_media_player_play(q.g.player));
        generation = tp_pos_(&q.g).generation;
        tq_run_(&q, k % 3 == 0 ? 600 : k % 3 == 1 ? 900 : 70);
        if (k >= 3) tq_settle_(&q);
        LNV_CHECK_OK(tq_queue_(&q, 1u));
        tq_run_(&q, k % 3 == 0 ? 420 : k % 3 == 1 ? 130 : 50);
        LNV_CHECK_EQ_U64(tp_pos_(&q.g).item_id, 1u);
        LNV_CHECK_EQ_INT(tp_pos_(&q.g).generation, generation + 2u);
        tq_run_(&q, 600);
        if (k % 3 == 0) {
            (void)tq_check_(&q, 0u, want, 3u, false);
        } else {
            uint32_t at = k % 3 == 1 ? 43200u : 3360u;
            int64_t first = tq_check_(&q, tq_sync_(&q, at + 240u), last, k % 3 == 1 ? 2u : 1u, false);
            LNV_CHECK(first >= (int64_t)(at % a) && first <= (int64_t)(at % a) + 960);
        }
        tq_close_(&q);
        if (lnv_test_current_failed() != failed) printf("  in case %d\n", k);
    }
}

/* From A to B and back to A, to the frame, for as long as it is set; then on from B. */
static void test_loop_range_is_seamless(void)
{
    static TqRig_ q;
    int k;
    for (k = 0; k < 6; ++k) {
        const int failed = lnv_test_current_failed();
        const bool part = k % 3 == 1; /* its times are those of the item */
        const int64_t o = part ? 24000 : 0, a = 48 * 100, b = k % 3 == 2 ? 48 * 150 : 48 * 700;
        TqPart_ want[12];
        TpDesc_ d = {0};
        LnvMediaPlayerItemDesc it = tq_desc_(0u, TP_MS(500), TP_MS(1500));
        LnvMediaPosition pos;
        uint32_t generation, n, i, rounds = k % 3 == 2 ? 10u : 2u, at, begin = 0u;
        d.frames = 48000u * 2u;
        d.flags = k < 3 ? LNV_MEDIA_PLAYER_MANUAL : 0u;
        LNV_REQUIRE(tq_open_(&q, &d));
        if (part) {
            lnv_media_player_close(q.g.player);
            LNV_CHECK_OK(lnv_media_player_open_item(q.g.player, q.g.src, &it));
        }
        LNV_CHECK_OK(lnv_media_player_set_loop_range(q.g.player, a / 48 * 1000000, b / 48 * 1000000));
        LNV_CHECK_OK(lnv_media_player_play(q.g.player));
        generation = tp_pos_(&q.g).generation;
        for (i = 0u; i < 12u; ++i) {
            want[i].file = 0u;
            want[i].from = i == 0u ? o : o + a;
            want[i].to = o + b;
            want[i].gain = 0.0f;
        }
        /* On a slow machine the worker has written past B before this thread has set it. That is thrown away with the first block
         * (lnv_media_player_set_loop_range says so), and the sound begins with the second (KI-2262). */
        tq_render_(&q, 480u);
        if (k >= 3 && tq_number_(&q, 0u, 1.0f) == TQ_SILENT) begin = 480u;
        n = begin + (uint32_t)(b + (int64_t)rounds * (b - a)) + 960u; /* 20 ms in one more round */
        while (q.count < n) tq_render_(&q, 480u);
        (void)tq_check_(&q, begin, want, rounds + 1u, false);
        pos = tp_pos_(&q.g);
        LNV_CHECK_EQ_INT(pos.generation, generation + rounds + 1u);
        LNV_CHECK_NEAR(pos.content_ns, a / 48 * 1000000 + TP_MS(20), 1000);

        /* The next round is in the stream already; it is not heard. */
        LNV_CHECK_OK(lnv_media_player_set_loop_range(q.g.player, 0, 0));
        at = q.count;
        tq_run_(&q, 2100);
        want[0].from = -1;
        want[0].to = part ? 48 * 1500 : 96000;
        LNV_CHECK_NEAR(tq_check_(&q, tq_sync_(&q, at), want, 1u, true), o + a + 960, 480);
        LNV_CHECK_EQ_INT(q.g.ev[LNV_MEDIA_EVENT_ENDED], 1);
        LNV_CHECK_EQ_INT(tp_pos_(&q.g).generation, generation + rounds + 1u);
        LNV_CHECK_EQ_INT(q.g.ev[LNV_MEDIA_EVENT_SEEK_COMPLETED], 0);
        tq_close_(&q);
        if (lnv_test_current_failed() != failed) printf("  in case %d\n", k);
    }
}

/* Set while playing: before B it is kept although the stream has more than that already, behind B the item plays on. */
static void test_loop_range_set_late(void)
{
    static TqRig_ q;
    const TqPart_ in[3] = { { 0u, -1, 48 * 700, 0.0f }, { 0u, 48 * 200, 48 * 700, 0.0f }, { 0u, 48 * 200, 48 * 400, 0.0f } };
    const TqPart_ behind[1] = { { 0u, 0, 96000, 0.0f } };
    const TqPart_ to_end[3] = { { 0u, -1, 96000, 0.0f }, { 0u, 48 * 1800, 96000, 0.0f }, { 0u, 48 * 1800, 96000, 0.0f } };
    const TqPart_ all[2] = { { 0u, 0, 96000, 0.0f }, { 0u, 0, 48 * 700, 0.0f } };
    int k;
    for (k = 0; k < 10; ++k) {
        const int failed = lnv_test_current_failed();
        TpDesc_ d = {0};
        d.frames = 96000u;
        d.flags = (k < 5 ? LNV_MEDIA_PLAYER_MANUAL : 0u) | (k % 5 == 4 ? LNV_MEDIA_PLAYER_LOOP : 0u);
        LNV_REQUIRE(tq_open_(&q, &d));
        LNV_CHECK_OK(lnv_media_player_play(q.g.player));
        switch (k % 5) {
        case 0: /* B is in the stream */
            tq_run_(&q, 600);
            LNV_CHECK_OK(lnv_media_player_set_loop_range(q.g.player, TP_MS(200), TP_MS(700)));
            tq_run_(&q, 900);
            LNV_CHECK_NEAR(tq_check_(&q, tq_sync_(&q, 48u * 600u + 1u), in, 3u, false), 48 * 600, 480);
            break;
        case 1: /* it is over already */
            tq_run_(&q, 800);
            LNV_CHECK_OK(lnv_media_player_set_loop_range(q.g.player, TP_MS(200), TP_MS(700)));
            tq_run_(&q, 1400);
            (void)tq_check_(&q, 0u, behind, 1u, true);
            LNV_CHECK_EQ_INT(q.g.ev[LNV_MEDIA_EVENT_ENDED], 1);
            break;
        case 2: /* the end of the item is on its way */
            tq_run_(&q, 1900);
            LNV_CHECK_OK(lnv_media_player_set_loop_range(q.g.player, TP_MS(1800), TP_MS(2000)));
            tq_run_(&q, 600);
            LNV_CHECK_NEAR(tq_check_(&q, tq_sync_(&q, 48u * 1900u + 1u), to_end, 3u, false), 48 * 1900, 480);
            LNV_CHECK_EQ_INT(q.g.ev[LNV_MEDIA_EVENT_ENDED], 0);
            break;
        case 3: /* a jump behind B, one in front of A, and one between them */
            LNV_CHECK_OK(lnv_media_player_set_loop_range(q.g.player, TP_MS(200), TP_MS(700)));
            tq_run_(&q, 100);
            LNV_CHECK_OK(lnv_media_player_seek(q.g.player, TP_MS(1000), LNV_MEDIA_SEEK_EXACT));
            tq_run_(&q, 500);
            LNV_CHECK_NEAR(tp_pos_(&q.g).content_ns, TP_MS(1500), TP_MS(21));
            LNV_CHECK_OK(lnv_media_player_seek(q.g.player, TP_MS(400), LNV_MEDIA_SEEK_EXACT));
            tq_run_(&q, 500);
            LNV_CHECK_NEAR(tp_pos_(&q.g).content_ns, TP_MS(400), TP_MS(21));
            LNV_CHECK_OK(lnv_media_player_seek(q.g.player, TP_MS(0), LNV_MEDIA_SEEK_EXACT));
            tq_run_(&q, 800);
            LNV_CHECK_NEAR(tp_pos_(&q.g).content_ns, TP_MS(300), TP_MS(21));
            break;
        default: /* the whole item is looped, too: from its start on, B is reached and counts */
            tq_run_(&q, 1000);
            LNV_CHECK_OK(lnv_media_player_set_loop_range(q.g.player, TP_MS(200), TP_MS(700)));
            tq_run_(&q, 2000);
            (void)tq_check_(&q, 0u, all, 2u, false);
            LNV_CHECK_NEAR(tp_pos_(&q.g).content_ns, TP_MS(500), TP_MS(11));
            LNV_CHECK_OK(lnv_media_player_set_loop_range(q.g.player, 0, 0));
            tq_run_(&q, 1700); /* and the item is looped again */
            LNV_CHECK_NEAR(tp_pos_(&q.g).content_ns, TP_MS(200), TP_MS(21));
            break;
        }
        LNV_CHECK_EQ_INT(q.g.ev[LNV_MEDIA_EVENT_ERROR], 0);
        tq_close_(&q);
        if (lnv_test_current_failed() != failed) printf("  in case %d\n", k);
    }
}

static void test_loop_range_that_is_refused(void)
{
    static TqRig_ q;
    TpDesc_ d = {0};
    d.frames = 48000u;
    d.flags = LNV_MEDIA_PLAYER_MANUAL;
    LNV_REQUIRE(tq_open_(&q, &d));
    LNV_CHECK_EQ_INT(lnv_media_player_set_loop_range(NULL, 0, TP_MS(100)), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_media_player_set_loop_range(q.g.player, 0, TP_MS(49)), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_media_player_set_loop_range(q.g.player, -1, TP_MS(100)), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_media_player_set_loop_range(q.g.player, TP_MS(500), TP_MS(400)), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_media_player_set_loop_range(q.g.player, TP_MS(500), 0), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_media_player_set_loop_range(q.g.player, TP_MS(500), INT64_MIN), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_media_player_set_loop_range(q.g.player, TP_MS(500), TP_MS(1001)), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_OK(lnv_media_player_set_loop_range(q.g.player, TP_MS(950), TP_MS(1000)));
    LNV_CHECK_OK(lnv_media_player_set_loop_range(q.g.player, 0, 0));
    lnv_media_player_close(q.g.player);
    LNV_CHECK_EQ_INT(lnv_media_player_set_loop_range(q.g.player, 0, TP_MS(100)), LNV_ERR_PRECONDITION);
    tq_close_(&q);

    d.file = NULL;
    d.unseekable = true;
    LNV_REQUIRE(tq_open_(&q, &d));
    LNV_CHECK_EQ_INT(lnv_media_player_set_loop_range(q.g.player, 0, TP_MS(100)), LNV_ERR_UNSUPPORTED);
    LNV_CHECK_OK(lnv_media_player_set_loop_range(q.g.player, 0, 0));
    tq_close_(&q);
}

/* The range comes first: the next item waits until it is lifted, and has none of its own. */
static void test_loop_range_and_the_next(void)
{
    static TqRig_ q;
    int k;
    for (k = 0; k < 4; ++k) {
        const int failed = lnv_test_current_failed();
        const TqPart_ in[3] = { { 0u, 0, 19200, 0.0f }, { 0u, 9600, 19200, 0.0f }, { 0u, 9600, 19200, 0.0f } };
        const TqPart_ out[2] = { { 0u, -1, 24000, 0.0f }, { 1u, 0, 24000, 0.0f } };
        TpDesc_ d = {0};
        uint32_t at;
        d.frames = 24000u;
        d.flags = k < 2 ? LNV_MEDIA_PLAYER_MANUAL : 0u;
        LNV_REQUIRE(tq_open_(&q, &d));
        tq_add_(&q, 1u, 48000u, 24000u, false);
        if (k % 2 == 0) LNV_CHECK_OK(tq_queue_(&q, 1u));
        LNV_CHECK_OK(lnv_media_player_set_loop_range(q.g.player, TP_MS(200), TP_MS(400)));
        LNV_CHECK_OK(lnv_media_player_play(q.g.player));
        tq_run_(&q, 500);
        if (k % 2 == 1) LNV_CHECK_OK(tq_queue_(&q, 1u));
        tq_run_(&q, 500);
        (void)tq_check_(&q, 0u, in, 3u, false);
        LNV_CHECK_EQ_U64(tp_pos_(&q.g).item_id, 0u);
        LNV_CHECK_OK(lnv_media_player_set_loop_range(q.g.player, 0, 0));
        at = q.count;
        tq_run_(&q, 1000);
        (void)tq_check_(&q, tq_sync_(&q, at), out, 2u, true);
        tq_check_handover_(&q);
        tq_close_(&q);

        /* Set when the next item is in the stream already. */
        d.file = NULL;
        d.frames = 48000u;
        LNV_REQUIRE(tq_open_(&q, &d));
        tq_add_(&q, 1u, 48000u, 24000u, false);
        LNV_CHECK_OK(tq_queue_(&q, 1u));
        LNV_CHECK_OK(lnv_media_player_play(q.g.player));
        tq_run_(&q, 900);
        LNV_CHECK_OK(lnv_media_player_set_loop_range(q.g.player, TP_MS(200), TP_MS(950)));
        tq_run_(&q, 300);
        LNV_CHECK_EQ_U64(tp_pos_(&q.g).item_id, 0u);
        LNV_CHECK_NEAR(tp_pos_(&q.g).content_ns, TP_MS(450), TP_MS(21));
        LNV_CHECK_OK(lnv_media_player_set_loop_range(q.g.player, 0, 0));
        tq_run_(&q, 600);
        LNV_CHECK_EQ_U64(tp_pos_(&q.g).item_id, 1u);
        tq_run_(&q, 600);
        tq_check_handover_(&q);
        tq_close_(&q);
        if (lnv_test_current_failed() != failed) printf("  in case %d\n", k);
    }
}

/* Without sound, and with pictures, the range is kept as well. The worker goes back when it wakes up, which can take 60 ms
 * longer than it asked for (the macOS machines of the CI): 240 ms of the item. */
static void test_loop_range_without_sound(void)
{
    static TqRig_ q;
    int k, i;
    for (k = 0; k < 4; ++k) {
        const int failed = lnv_test_current_failed();
        TpDesc_ d = {0};
        uint32_t generation;
        d.frames = 96000u;
        d.flags = k < 2 ? LNV_MEDIA_PLAYER_MANUAL : 0u;
        d.no_output = k % 2 == 0;
        LNV_REQUIRE(tq_open_(&q, &d));
        LNV_CHECK_OK(lnv_media_player_set_rate(q.g.player, 4.0f));
        LNV_CHECK_OK(lnv_media_player_set_loop_range(q.g.player, TP_MS(100), TP_MS(300)));
        LNV_CHECK_OK(lnv_media_player_play(q.g.player));
        generation = tp_pos_(&q.g).generation;
        for (i = 0; i < 300 || (i < 3000 && tp_pos_(&q.g).generation < generation + 3u); ++i) {
            if (q.g.manual) LNV_CHECK_OK(lnv_media_player_step_manual(q.g.player, 0u, UINT32_MAX));
            LNV_CHECK(tp_pos_(&q.g).content_ns <= (q.g.manual ? TP_MS(500) : TP_MS(1500)));
            lnv_sleep_ns(1000000ULL);
        }
        LNV_CHECK(tp_pos_(&q.g).generation >= generation + 3u);
        LNV_CHECK_EQ_INT(q.g.ev[LNV_MEDIA_EVENT_ENDED], 0);
        LNV_CHECK_OK(lnv_media_player_set_loop_range(q.g.player, 0, 0));
        for (i = 0; i < 2000 && q.g.ev[LNV_MEDIA_EVENT_ENDED] == 0u; ++i) {
            if (q.g.manual) LNV_CHECK_OK(lnv_media_player_step_manual(q.g.player, 0u, UINT32_MAX));
            tp_drain_(&q.g);
            lnv_sleep_ns(1000000ULL);
        }
        LNV_CHECK_EQ_INT(q.g.ev[LNV_MEDIA_EVENT_ENDED], 1);
        LNV_CHECK_EQ_INT(q.g.ev[LNV_MEDIA_EVENT_SEEK_COMPLETED], 0);
        LNV_CHECK_EQ_INT(tp_pos_(&q.g).content_ns, TP_MS(2000));
        tq_close_(&q);
        if (lnv_test_current_failed() != failed) printf("  in case %d\n", k);
    }
}

/* The worker is looking for a place in the file when the owner changes his mind. */
static void test_owner_acts_while_the_loop_goes_back(void)
{
    static TqRig_ q;
    int k, i;
    for (k = 0; k < 5; ++k) {
        const int failed = lnv_test_current_failed();
        const TqPart_ on[2] = { { 0u, -1, 48000, 0.0f }, { 1u, 0, 24000, 0.0f } };
        TpDesc_ d = {0};
        uint32_t at;
        d.frames = 48000u;
        LNV_REQUIRE(tq_open_(&q, &d));
        tq_add_(&q, 1u, 48000u, 24000u, false);
        LNV_CHECK_OK(lnv_media_player_on_device_lost(q.g.player)); /* the worker stops; its decoder can be wrapped */
        tp_wrap_decoder_(&q.g, d.frames);
        LNV_CHECK_OK(lnv_media_player_on_device_restored(q.g.player));
        if (k != 4) LNV_CHECK_OK(tq_queue_(&q, 1u));
        LNV_CHECK_OK(lnv_media_player_set_loop_range(q.g.player, TP_MS(200), TP_MS(600)));
        LNV_CHECK_OK(lnv_media_player_play(q.g.player));
        (void)tp_pos_(&q.g);
        lnv_atomic_store_u32(&g_tp_faults_.hold_seeks, 1u, LNV_ORDER_RELEASE);
        q.hungry = true;
        for (i = 0; i < 3000 && lnv_atomic_load_u32(&g_tp_faults_.held, LNV_ORDER_ACQUIRE) == 0u; ++i) {
            if (q.count < 48u * 500u) tq_run_(&q, 10);
            lnv_sleep_ns(1000000ULL);
        }
        LNV_CHECK_EQ_INT(lnv_atomic_load_u32(&g_tp_faults_.held, LNV_ORDER_ACQUIRE), 1);
        at = q.count;
        if (k == 0 || k == 4) LNV_CHECK_OK(lnv_media_player_set_loop_range(q.g.player, 0, 0));
        if (k == 1) {
            LNV_CHECK_OK(lnv_media_player_set_loop_range(q.g.player, 0, 0));
            LNV_CHECK_OK(lnv_media_player_clear_next(q.g.player));
        }
        if (k == 2) {
            LNV_CHECK_OK(lnv_media_player_set_loop_range(q.g.player, 0, 0));
            LNV_CHECK_OK(lnv_media_player_seek(q.g.player, TP_MS(700), LNV_MEDIA_SEEK_EXACT));
        }
        if (k == 3) {
            LNV_CHECK_OK(lnv_media_player_set_loop_range(q.g.player, 0, 0));
            tp_change_output_(&q.g, tp_standard_(&q.g, 0));
        }
        lnv_atomic_store_u32(&g_tp_faults_.hold_seeks, 0u, LNV_ORDER_RELEASE);
        for (i = 0; i < 3000 && (tq_sync_(&q, at) == q.count); ++i) {
            tq_run_(&q, 10);
            lnv_sleep_ns(2000000ULL);
        }
        q.hungry = false;
        tq_run_(&q, 1300);
        (void)tq_check_(&q, tq_sync_(&q, k == 2 ? at + 240u : at), on, k == 1 || k == 4 ? 1u : 2u, true);
        LNV_CHECK_EQ_INT(q.g.ev[LNV_MEDIA_EVENT_ENDED], 1);
        LNV_CHECK_EQ_INT(q.g.ev[LNV_MEDIA_EVENT_ERROR], 0);
        tq_close_(&q);
        if (lnv_test_current_failed() != failed) printf("  in case %d\n", k);
    }
}

/* The same while it looks for the start of the next part of the file, and while the next file goes back to its start. */
static void test_owner_acts_while_the_next_is_placed(void)
{
    static TqRig_ q;
    int k, i;
    for (k = 0; k < 6; ++k) {
        const int failed = lnv_test_current_failed();
        const bool shared = k < 3;
        const TqPart_ on[2] = { { 0u, -1, 48000, 0.0f }, { shared ? 0u : 1u, shared ? 9600 : 0, 24000, 0.0f } };
        TpDesc_ d = {0};
        LnvMediaPlayerItemDesc it = tq_desc_(1u, shared ? TP_MS(200) : 0, shared ? TP_MS(500) : 0);
        uint32_t at;
        d.frames = 48000u;
        LNV_REQUIRE(tq_open_(&q, &d));
        tq_add_(&q, 1u, 48000u, 24000u, false);
        LNV_CHECK_OK(lnv_media_player_queue_next(q.g.player, shared ? q.g.src : q.src[1], &it));
        if (!shared) lnv_sleep_ns(100000000ULL); /* it is ready */
        LNV_CHECK_OK(lnv_media_player_on_device_lost(q.g.player));
        LNV_REQUIRE(shared || q.src[1]->active_decoder != NULL);
        tp_wrap_source_(shared ? q.g.src : q.src[1], 48000u);
        LNV_CHECK_OK(lnv_media_player_on_device_restored(q.g.player));
        LNV_CHECK_OK(lnv_media_player_play(q.g.player));
        (void)tp_pos_(&q.g);
        lnv_atomic_store_u32(&g_tp_faults_.hold_seeks, 1u, LNV_ORDER_RELEASE);
        if (!shared) { /* it is in the stream, and has to go back */
            tq_run_(&q, 900);
            LNV_CHECK_OK(lnv_media_player_seek(q.g.player, TP_MS(300), LNV_MEDIA_SEEK_EXACT));
        }
        for (i = 0; i < 3000 && lnv_atomic_load_u32(&g_tp_faults_.held, LNV_ORDER_ACQUIRE) == 0u; ++i) {
            if (shared && q.count < 48u * 900u) tq_run_(&q, 10);
            else (void)tp_pos_(&q.g);
            lnv_sleep_ns(1000000ULL);
        }
        LNV_CHECK_EQ_INT(lnv_atomic_load_u32(&g_tp_faults_.held, LNV_ORDER_ACQUIRE), 1);
        at = q.count;
        if (!shared) {
            tq_run_(&q, 300); /* the current one does not wait for that */
            LNV_CHECK_NEAR(tp_pos_(&q.g).content_ns, TP_MS(600), TP_MS(31));
        }
        if (k % 3 == 1) {
            LnvResult r = lnv_media_player_clear_next(q.g.player);
            if (shared) LNV_CHECK_EQ_INT(r, LNV_ERR_PRECONDITION);
            else LNV_CHECK_OK(r);
        }
        if (k % 3 == 2) tp_change_output_(&q.g, tp_standard_(&q.g, 0));
        q.hungry = shared;
        lnv_atomic_store_u32(&g_tp_faults_.hold_seeks, 0u, LNV_ORDER_RELEASE);
        if (shared) {
            lnv_sleep_ns(50000000ULL);
            for (i = 0; i < 3000 && k % 3 == 2 && tq_sync_(&q, at) == q.count; ++i) {
                tq_run_(&q, 10);
                lnv_sleep_ns(2000000ULL);
            }
        }
        q.hungry = false;
        tq_run_(&q, 1500);
        (void)tq_check_(&q, tq_sync_(&q, at + (k % 3 == 2 ? 48u * 310u : 240u) * (shared ? 0u : 1u)), on, k == 4 ? 1u : 2u, true);
        LNV_CHECK_EQ_INT(q.g.ev[LNV_MEDIA_EVENT_ENDED], 1);
        LNV_CHECK_EQ_INT(q.g.ev[LNV_MEDIA_EVENT_ERROR], 0);
        tq_wait_released_(&q, 1u);
        LNV_CHECK_EQ_INT(q.g.ev[LNV_MEDIA_EVENT_ITEM_FAILED], 0);
        tq_close_(&q);
        if (lnv_test_current_failed() != failed) printf("  in case %d\n", k);
    }
}

/* Without sound the clock goes on while the decoder is being placed, also into the next item. Then it does not matter
 * whether the one before could be placed. */
static void test_the_next_begins_during_a_restart(void)
{
    static TqRig_ q;
    int k, i;
    for (k = 0; k < 2; ++k) {
        const int failed = lnv_test_current_failed();
        const TqPart_ want[1] = { { 1u, -1, 48000 * 3, 0.0f } };
        TpDesc_ d = {0};
        int64_t at_ns, first;
        uint32_t at;
        d.frames = 48000u * 2u;
        LNV_REQUIRE(tq_open_(&q, &d));
        tq_add_(&q, 1u, 48000u, 48000u * 3u, false);
        LNV_CHECK_OK(lnv_media_player_on_device_lost(q.g.player));
        tp_wrap_decoder_(&q.g, d.frames);
        LNV_CHECK_OK(lnv_media_player_on_device_restored(q.g.player));
        LNV_CHECK_OK(tq_queue_(&q, 1u));
        LNV_CHECK_OK(lnv_media_player_play(q.g.player));
        tq_run_(&q, 1900); /* the next one is in the stream */
        LNV_CHECK_OK(lnv_media_player_set_rate(q.g.player, 4.0f));
        lnv_atomic_store_u32(&g_tp_faults_.hold_seeks, 1u, LNV_ORDER_RELEASE);
        tp_change_output_(&q.g, tp_standard_(&q.g, 0));
        for (i = 0; i < 2000 && lnv_atomic_load_u32(&g_tp_faults_.held, LNV_ORDER_ACQUIRE) == 0u; ++i) lnv_sleep_ns(1000000ULL);
        LNV_CHECK_EQ_INT(lnv_atomic_load_u32(&g_tp_faults_.held, LNV_ORDER_ACQUIRE), 1);
        for (i = 0; i < 200 && tp_pos_(&q.g).item_id == 0u; ++i) lnv_sleep_ns(1000000ULL);
        LNV_CHECK_EQ_U64(tp_pos_(&q.g).item_id, 1u);
        if (k == 1) g_tp_faults_.total_frames = 0u;
        lnv_atomic_store_u32(&g_tp_faults_.hold_seeks, 0u, LNV_ORDER_RELEASE);
        lnv_sleep_ns(50000000ULL);
        LNV_CHECK_OK(lnv_media_player_set_rate(q.g.player, 1.0f));
        at_ns = tp_pos_(&q.g).content_ns;
        LNV_CHECK(at_ns < TP_MS(2500));
        at = q.count;
        tq_run_(&q, 3200);
        first = tq_check_(&q, tq_sync_(&q, at), want, 1u, true);
        LNV_CHECK(first >= at_ns * 48 / 1000000 - 48 && first <= at_ns * 48 / 1000000 + 960);
        tq_check_handover_(&q);
        tq_close_(&q);
        if (lnv_test_current_failed() != failed) printf("  in case %d\n", k);
    }
}

/* The states that something else has to end first. */
static void test_queue_over_other_events(void)
{
    static TqRig_ q;
    const TqPart_ want[2] = { { 0u, -1, 48000, 0.0f }, { 1u, 0, 24000, 0.0f } };
    int k;
    for (k = 0; k < 10; ++k) {
        const int failed = lnv_test_current_failed();
        TpDesc_ d = {0};
        uint32_t at;
        d.frames = 48000u;
        d.flags = k < 5 ? LNV_MEDIA_PLAYER_MANUAL : 0u;
        LNV_REQUIRE(tq_open_(&q, &d));
        tq_add_(&q, 1u, 48000u, 24000u, false);
        LNV_CHECK_OK(tq_queue_(&q, 1u));
        LNV_CHECK_OK(lnv_media_player_play(q.g.player));
        tq_run_(&q, 900); /* the next one is in the stream */
        at = q.count;
        switch (k % 5) {
        case 0:
            LNV_CHECK_OK(lnv_media_player_on_device_lost(q.g.player));
            if (q.g.manual) (void)lnv_media_player_step_manual(q.g.player, 0u, UINT32_MAX);
            LNV_CHECK_OK(lnv_media_player_on_device_restored(q.g.player));
            break;
        case 1:
            LNV_CHECK_OK(lnv_media_player_stop(q.g.player));
            LNV_CHECK_EQ_INT(tp_pos_(&q.g).content_ns, 0);
            LNV_CHECK_OK(lnv_media_player_play(q.g.player));
            break;
        case 2:
            LNV_CHECK_OK(lnv_media_player_select_audio_track(q.g.player, 0u));
            LNV_CHECK_EQ_INT(lnv_media_player_select_audio_track(q.g.player, UINT32_MAX), LNV_ERR_UNSUPPORTED);
            break;
        case 3: /* a source that is free although the player stands still */
            LNV_CHECK_OK(lnv_media_player_seek(q.g.player, TP_MS(100), LNV_MEDIA_SEEK_EXACT));
            if (q.g.manual) LNV_CHECK_OK(lnv_media_player_step_manual(q.g.player, 0u, UINT32_MAX));
            else lnv_sleep_ns(100000000ULL);
            LNV_CHECK_OK(lnv_media_player_on_device_lost(q.g.player));
            LNV_CHECK_OK(lnv_media_player_clear_next(q.g.player));
            tp_drain_(&q.g);
            tq_wait_released_(&q, 1u);
            LNV_CHECK_OK(lnv_media_player_on_device_restored(q.g.player));
            break;
        default:
            LNV_CHECK_OK(lnv_media_player_pause(q.g.player));
            tq_run_(&q, 100);
            LNV_CHECK_OK(lnv_media_player_play(q.g.player));
            break;
        }
        tq_run_(&q, 1800);
        (void)tq_check_(&q, tq_sync_(&q, at + (k % 5 == 4 ? 4800u : 0u) + 240u), want, k % 5 == 3 ? 1u : 2u, true);
        if (k % 5 == 3) tq_check_alone_(&q, true);
        else tq_check_handover_(&q);
        tq_close_(&q);
        if (lnv_test_current_failed() != failed) printf("  in case %d\n", k);
    }
}

/* What the header says is not always what the decoder gives. An item that fits must not be refused for its header, and one
 * that does not is found out when it is opened. The decoder of macOS gives as many channels as the header says: there the
 * last one fits as well. */
static void test_queue_format_of_the_decoder(void)
{
    static TqRig_ q;
    int k;
    for (k = 0; k < 4; ++k) {
        const int failed = lnv_test_current_failed();
        TpDesc_ d = {0}, f = {0};
        const TpItemEvent_ *lost;
        d.rate = 44100u;
        d.frames = 44100u;
        d.flags = LNV_MEDIA_PLAYER_MANUAL;
        d.bitperfect = k == 3;
        if (k < 2 ? !tp_use_fixture_(&f, "chirp_heaac_44100.m4a", k == 0) : !tp_use_wrong_alac_(&f, 2u, 44100u)) return;
        LNV_REQUIRE(tq_open_(&q, &d));
        q.wav[1] = f.file;
        q.mem[1].data = f.file;
        q.mem[1].size = f.file_size;
        q.src[1] = tq_source_(q.g.ctx, &q.mem[1], false);
        LNV_CHECK_OK(tq_queue_(&q, 1u));
        LNV_CHECK_OK(lnv_media_player_play(q.g.player));
        tq_run_(&q, 2200);
        LNV_CHECK_EQ_INT(q.g.ev[LNV_MEDIA_EVENT_ENDED], 1);
        LNV_CHECK_EQ_INT(q.g.ev[LNV_MEDIA_EVENT_ERROR], 0);
        lost = tq_event_(&q, LNV_MEDIA_EVENT_ITEM_FAILED, 1u);
        if (lost == NULL && (k < 3 || tp_decoder_channels_(&f) == 2u)) { /* two channels, at twice the rate that the header gives; or one */
            tq_check_handover_(&q);
            LNV_CHECK_NEAR((double)q.g.ended_ns, 2.0e9, 4.0e7);
        } else { /* not on this output, or the platform has no decoder for it */
            LNV_CHECK(lost != NULL);
            if (lost != NULL) LNV_CHECK_EQ_INT(lost->error, LNV_ERR_UNSUPPORTED);
            tq_check_alone_(&q, true);
        }
        tq_close_(&q);
        if (lnv_test_current_failed() != failed) printf("  in case %d\n", k);
    }
}

/* The same without sound: the clock stands at the end of the current item, and then the next one begins at its start. */
static void test_queue_from_a_slow_server_without_sound(void)
{
    static TqRig_ q;
    int k, i;
    for (k = 0; k < 3; ++k) {
        const int failed = lnv_test_current_failed();
        TpDesc_ d = {0};
        LnvMediaPosition pos;
        int64_t at_ns = 0;
        d.frames = 48u * 300u;
        LNV_REQUIRE(tq_open_(&q, &d));
        if (k == 2) { /* a file that does not say how long it is */
            lnv_media_player_close(q.g.player);
            q.g.src->track.duration_ns = 0;
            LNV_CHECK_OK(lnv_media_player_open(q.g.player, q.g.src));
        }
        tq_add_(&q, 1u, 48000u, 48u * 400u, false);
        lnv_atomic_store_u32(&q.mem[1].hold_at, 1u, LNV_ORDER_RELEASE);
        LNV_CHECK_OK(lnv_media_player_set_rate(q.g.player, 4.0f));
        LNV_CHECK_OK(tq_queue_(&q, 1u));
        LNV_CHECK_OK(lnv_media_player_play(q.g.player));
        lnv_sleep_ns(300000000ULL);
        pos = tp_pos_(&q.g);
        LNV_CHECK_EQ_U64(pos.item_id, 0u);
        LNV_CHECK_EQ_INT(pos.state, LNV_MEDIA_PLAYER_PLAYING);
        LNV_CHECK_EQ_INT(pos.content_ns, TP_MS(300));
        if (k == 1) LNV_CHECK_OK(lnv_media_player_clear_next(q.g.player));
        lnv_atomic_store_u32(&q.mem[1].hold_at, 0u, LNV_ORDER_RELEASE);
        for (i = 0; i < 3000 && (k != 1 ? at_ns == 0 : q.g.ev[LNV_MEDIA_EVENT_ENDED] == 0u); ++i) {
            pos = tp_pos_(&q.g);
            if (pos.item_id == 1u) at_ns = pos.content_ns + 1;
            tp_drain_(&q.g);
            lnv_sleep_ns(1000000ULL);
        }
        LNV_CHECK(at_ns < TP_MS(250)); /* not the 1200 ms that have passed */
        for (i = 0; i < 3000 && q.g.ev[LNV_MEDIA_EVENT_ENDED] == 0u; ++i) {
            tp_drain_(&q.g);
            lnv_sleep_ns(1000000ULL);
        }
        if (k != 1) tq_check_handover_(&q);
        else tq_check_alone_(&q, true);
        tq_close_(&q);
        if (lnv_test_current_failed() != failed) printf("  in case %d\n", k);
    }
}

/* Back at 1x just before the seam: what the stretcher held is decoded again, of both items if need be. */
static void test_queue_and_back_to_1x(void)
{
    static TqRig_ q;
    int k;
    for (k = 0; k < 4; ++k) {
        const int failed = lnv_test_current_failed();
        const TqPart_ want[2] = { { 0u, -1, 96000, 0.0f }, { 1u, 0, 24000, 0.0f } };
        TpDesc_ d = {0};
        int64_t at_ns, first;
        uint32_t at;
        int i;
        d.frames = 96000u;
        d.flags = k < 2 ? LNV_MEDIA_PLAYER_MANUAL : 0u;
        LNV_REQUIRE(tq_open_(&q, &d));
        tq_add_(&q, 1u, 48000u, 24000u, false);
        LNV_CHECK_OK(lnv_media_player_set_rate(q.g.player, 1.5f));
        LNV_CHECK_OK(tq_queue_(&q, 1u));
        LNV_CHECK_OK(lnv_media_player_play(q.g.player));
        for (i = 0; i < 300 && tp_pos_(&q.g).content_ns < TP_MS(k % 2 == 0 ? 1000 : 1900); ++i) tq_run_(&q, 10);
        LNV_CHECK_OK(lnv_media_player_set_rate(q.g.player, 1.0f));
        at_ns = tp_pos_(&q.g).content_ns;
        LNV_CHECK_EQ_U64(tp_pos_(&q.g).item_id, 0u);
        at = q.count;
        tq_run_(&q, 1700);
        first = tq_check_(&q, tq_sync_(&q, at + 240u), want, 2u, true);
        LNV_CHECK(first >= at_ns * 48 / 1000000 && first <= at_ns * 48 / 1000000 + 1000);
        tq_check_handover_(&q);
        tq_close_(&q);
        if (lnv_test_current_failed() != failed) printf("  in case %d\n", k);
    }
}

/* A server that does not answer until it is told to stop, or for three seconds. */
static LnvAtomicU32 g_tq_told_to_stop_;

static void tq_cancel_seek_(void *user)
{
    (void)user;
    lnv_atomic_store_u32(&g_tq_told_to_stop_, 1u, LNV_ORDER_RELEASE);
    lnv_atomic_store_u32(&g_tp_faults_.hold_seeks, 0u, LNV_ORDER_RELEASE);
}

static void tq_answer_in_the_end_(void *user)
{
    int i;
    (void)user;
    for (i = 0; i < 300 && lnv_atomic_load_u32(&g_tq_told_to_stop_, LNV_ORDER_ACQUIRE) == 0u; ++i) lnv_sleep_ns(10000000ULL);
    lnv_atomic_store_u32(&g_tp_faults_.hold_seeks, 0u, LNV_ORDER_RELEASE);
}

/* Another output while there is no sound: the worker looks for the place in the first item. The clock does not wait for
 * that, so that the next one is the current one meanwhile. close() has to end the read of the first one all the same. */
static void test_close_while_the_item_before_is_read(void)
{
    static TqRig_ q;
    TpDesc_ d = {0};
    LnvThread *thread = NULL;
    int i;
    d.frames = 48000u;
    LNV_REQUIRE(tq_open_(&q, &d));
    tq_add_(&q, 1u, 48000u, 96000u, false);
    LNV_CHECK_OK(tq_queue_(&q, 1u));
    LNV_CHECK_OK(lnv_media_player_play(q.g.player));
    tq_run_(&q, 900);
    tq_settle_(&q); /* the next one is in the stream */
    LNV_CHECK_OK(lnv_media_player_set_rate(q.g.player, 2.5f));
    tp_wrap_decoder_(&q.g, UINT64_MAX);
    q.g.src->reader.custom.cancel = tq_cancel_seek_;
    lnv_atomic_store_u32(&g_tq_told_to_stop_, 0u, LNV_ORDER_RELAXED);
    lnv_atomic_store_u32(&g_tp_faults_.hold_seeks, 1u, LNV_ORDER_RELEASE);
    tp_change_output_(&q.g, tp_standard_(&q.g, 0));
    for (i = 0; i < 3000 && lnv_atomic_load_u32(&g_tp_faults_.held, LNV_ORDER_ACQUIRE) == 0u; ++i) lnv_sleep_ns(1000000ULL);
    LNV_CHECK_EQ_INT(lnv_atomic_load_u32(&g_tp_faults_.held, LNV_ORDER_ACQUIRE), 1);
    for (i = 0; i < 3000 && tp_pos_(&q.g).item_id == 0u; ++i) lnv_sleep_ns(1000000ULL);
    LNV_CHECK_EQ_U64(tp_pos_(&q.g).item_id, 1u);
    LNV_REQUIRE(lnv_thread_create(NULL, tq_answer_in_the_end_, NULL, "later", &thread) == LNV_OK);
    lnv_media_player_close(q.g.player);
    LNV_CHECK_EQ_INT(lnv_atomic_exchange_u32(&g_tq_told_to_stop_, 1u, LNV_ORDER_ACQ_REL), 1);
    lnv_thread_join(thread);
    tq_close_(&q);
}

/* Without an output the decoder goes on for the clock. Selecting the track again must not take it away: there would be
 * nothing to open another one for, and the next item, which has one, would be over as soon as it begins. */
static void test_track_selected_again_without_output(void)
{
    static TqRig_ q;
    int k;
    for (k = 0; k < 2; ++k) {
        const int failed = lnv_test_current_failed();
        TpDesc_ d = {0};
        LnvAudioOutput *old;
        int64_t began_ns = 0, over_ns = 0;
        uint32_t generation;
        int i;
        d.frames = 24000u;
        d.flags = k == 0 ? LNV_MEDIA_PLAYER_MANUAL : 0u;
        LNV_REQUIRE(tq_open_(&q, &d));
        tq_add_(&q, 1u, 48000u, 24000u, false);
        LNV_CHECK_OK(tq_queue_(&q, 1u));
        LNV_CHECK_OK(lnv_media_player_play(q.g.player));
        tq_run_(&q, 100);
        tq_settle_(&q);
        old = q.g.out;
        LNV_CHECK_OK(lnv_media_player_set_audio_output(q.g.player, NULL, K_TP_MASTER_));
        lnv_audio_output_close(old);
        q.g.out = NULL;
        generation = tp_pos_(&q.g).generation;
        LNV_CHECK_OK(lnv_media_player_select_audio_track(q.g.player, 0u));
        LNV_CHECK(tp_pos_(&q.g).generation > generation);
        for (i = 0; i < 3000 && over_ns == 0; ++i) {
            if (q.g.manual) LNV_CHECK_OK(lnv_media_player_step_manual(q.g.player, 0u, UINT32_MAX));
            tp_drain_(&q.g);
            if (began_ns == 0 && q.g.ev[LNV_MEDIA_EVENT_ITEM_STARTED] != 0u) began_ns = lnv_time_now_ns();
            if (q.g.ev[LNV_MEDIA_EVENT_ENDED] != 0u) over_ns = lnv_time_now_ns();
            lnv_sleep_ns(1000000ULL);
        }
        LNV_CHECK(began_ns != 0 && over_ns - began_ns > TP_MS(400)); /* it is 500 ms long */
        LNV_CHECK_EQ_INT(q.g.ev[LNV_MEDIA_EVENT_ERROR], 0);
        tq_close_(&q);
        if (lnv_test_current_failed() != failed) printf("  in case %d\n", k);
    }
}

/* A stream waits as the next item, and its first sound is decoded. A BITPERFECT output needs another decoder, but the output
 * is the mixer again before anybody has got to that: the stream is still whole. If somebody has, it cannot follow. */
static void test_queue_a_stream_and_bitperfect_and_back(void)
{
    static TqRig_ q;
    int k;
    for (k = 0; k < 6; ++k) { /* back at once, by way of no output, after a while; MANUAL, with a worker */
        const int failed = lnv_test_current_failed();
        TpDesc_ d = {0};
        int64_t first = -1;
        uint32_t i, from;
        d.frames = 48000u;
        d.flags = k < 3 ? LNV_MEDIA_PLAYER_MANUAL : 0u;
        LNV_REQUIRE(tq_open_(&q, &d));
        tq_add_(&q, 1u, 48000u, 24000u, true);
        LNV_CHECK_OK(tq_queue_(&q, 1u));
        LNV_CHECK_OK(lnv_media_player_play(q.g.player));
        tq_run_(&q, 100);
        tq_settle_(&q); /* it is ready */
        tp_change_output_(&q.g, tp_new_output_(&q.g, LNV_AUDIO_MODE_BITPERFECT, LNV_AUDIO_FMT_S16, 48000u, 0));
        if (k % 3 == 1) LNV_CHECK_OK(lnv_media_player_set_audio_output(q.g.player, NULL, K_TP_MASTER_));
        if (k == 2) LNV_CHECK_OK(lnv_media_player_step_manual(q.g.player, 0u, UINT32_MAX));
        if (k == 5) tq_settle_(&q);
        tp_change_output_(&q.g, tp_standard_(&q.g, 0));
        from = q.count;
        tq_run_(&q, 1700);
        for (i = from; i < q.count && first < 0; ++i) {
            const int64_t n = tq_number_(&q, i, 1.0f);
            if (n >= 0 && (n >> 22) == 1) first = n & 0x3fffff;
        }
        if (tq_event_(&q, LNV_MEDIA_EVENT_ITEM_FAILED, 1u) != NULL) {
            LNV_CHECK(k != 0 && k != 1);
            LNV_CHECK(first < 0);
        } else {
            LNV_CHECK(k != 2);
            LNV_CHECK_EQ_INT(first, 0);
        }
        tq_close_(&q);
        if (lnv_test_current_failed() != failed) printf("  in case %d\n", k);
    }
}

/* With LOOP a short next item is in the stream several times before it is heard. If it cannot go back to its start, that is
 * not an item that cannot follow, but an error of the playback once it begins. */
static void test_short_item_that_cannot_loop(void)
{
    static TqRig_ q;
    const TqPart_ want[1] = { { 0u, 0, 48000, 0.0f } };
    const TpItemEvent_ *began;
    TpDesc_ d = {0};
    d.frames = 48000u;
    d.flags = LNV_MEDIA_PLAYER_MANUAL | LNV_MEDIA_PLAYER_LOOP;
    LNV_REQUIRE(tq_open_(&q, &d));
    tq_add_(&q, 1u, 48000u, 4800u, false);
    LNV_CHECK_OK(tq_queue_(&q, 1u));
    LNV_CHECK_OK(lnv_media_player_step_manual(q.g.player, 0u, UINT32_MAX));
    LNV_REQUIRE(q.src[1]->active_decoder != NULL); /* it is ready */
    tp_wrap_source_(q.src[1], 0u);                 /* from now on every jump fails */
    LNV_CHECK_OK(lnv_media_player_play(q.g.player));
    tq_run_(&q, 1500);
    (void)tq_check_(&q, 0u, want, 1u, false);
    began = tq_event_(&q, LNV_MEDIA_EVENT_ITEM_STARTED, 1u);
    LNV_REQUIRE(began != NULL);
    LNV_CHECK_EQ_INT(q.g.ev[LNV_MEDIA_EVENT_ITEM_FAILED], 0);
    LNV_CHECK_EQ_INT(q.g.ev[LNV_MEDIA_EVENT_ERROR], 1);
    LNV_CHECK_EQ_INT(tp_pos_(&q.g).state, LNV_MEDIA_PLAYER_ERROR);
    LNV_CHECK_EQ_U64(tp_pos_(&q.g).item_id, 1u);
    tq_close_(&q);
}

/* A change to BITPERFECT opens the file anew. Meanwhile the clock goes on, without sound also into the next item: then it
 * is the next file that has to be opened. */
static void test_queue_and_a_slow_output_change(void)
{
    static TqRig_ q;
    int k;
    for (k = 0; k < 2; ++k) {
        const int failed = lnv_test_current_failed();
        const bool shared = k == 1;
        const TqPart_ want[1] = { { shared ? 0u : 1u, -1, shared ? 48 * 1000 : 96000, 0.0f } };
        TpDesc_ d = {0};
        LnvMediaPlayerItemDesc it = tq_desc_(1u, 0, shared ? TP_MS(1000) : 0);
        TqLater_ later;
        LnvThread *thread = NULL;
        LnvAudioOutput *hifi;
        int64_t at_ns, first;
        uint32_t at;
        d.frames = 48000u;
        LNV_REQUIRE(tq_open_(&q, &d));
        tq_add_(&q, 1u, 48000u, 96000u, false);
        LNV_CHECK_OK(lnv_media_player_queue_next(q.g.player, shared ? q.g.src : q.src[1], &it));
        LNV_CHECK_OK(lnv_media_player_play(q.g.player));
        tq_run_(&q, 900);
        tq_settle_(&q); /* the next one is in the stream */
        LNV_CHECK_OK(lnv_media_player_set_rate(q.g.player, 2.5f));
        hifi = tp_new_output_(&q.g, LNV_AUDIO_MODE_BITPERFECT, LNV_AUDIO_FMT_S16, 48000u, 0);
        lnv_atomic_store_u32(&q.g.mem.hold_at, 1u, LNV_ORDER_RELEASE);
        later.mem = &q.g.mem;
        later.ms = 100; /* 250 ms of the items */
        lnv_atomic_store_u32(&later.done, 0u, LNV_ORDER_RELAXED);
        LNV_REQUIRE(lnv_thread_create(NULL, tq_release_later_, &later, "later", &thread) == LNV_OK);
        LNV_CHECK_EQ_U64(tp_pos_(&q.g).item_id, 0u);
        tp_change_output_(&q.g, hifi);
        lnv_thread_join(thread);
        LNV_CHECK_EQ_U64(tp_pos_(&q.g).item_id, 1u);
        LNV_CHECK_OK(lnv_media_player_set_rate(q.g.player, 1.0f));
        at_ns = tp_pos_(&q.g).content_ns;
        LNV_CHECK(at_ns > 0 && at_ns < TP_MS(900));
        at = q.count;
        tq_run_(&q, 2200);
        first = tq_check_(&q, tq_sync_(&q, at), want, 1u, true);
        LNV_CHECK(first >= at_ns * 48 / 1000000 - 48 && first <= at_ns * 48 / 1000000 + 960);
        tq_check_handover_(&q);
        tq_close_(&q);
        if (lnv_test_current_failed() != failed) printf("  in case %d\n", k);
    }
}

/* Opened without an output nothing is decoded. The first output brings the sound, and the next item gets it as well. */
static void test_queue_before_the_first_output(void)
{
    static TqRig_ q;
    int k;
    for (k = 0; k < 4; ++k) {
        const int failed = lnv_test_current_failed();
        const bool shared = k % 2 == 1;
        const TqPart_ want[2] = { { 0u, 4800, 24000, 0.0f }, { shared ? 0u : 1u, shared ? 9600 : 0, shared ? 19200 : 24000, 0.0f } };
        TpDesc_ d = {0};
        LnvMediaPlayerItemDesc it = tq_desc_(0u, TP_MS(100), TP_MS(500));
        LnvAudioOutput *out;
        d.frames = 48000u;
        d.no_output = true;
        d.flags = k < 2 ? LNV_MEDIA_PLAYER_MANUAL : 0u;
        LNV_REQUIRE(tq_open_(&q, &d));
        tq_add_(&q, 1u, 48000u, 24000u, false);
        lnv_media_player_close(q.g.player);
        LNV_CHECK_OK(lnv_media_player_open_item(q.g.player, q.g.src, &it));
        it = tq_desc_(1u, shared ? TP_MS(200) : 0, shared ? TP_MS(400) : 0);
        LNV_CHECK_OK(lnv_media_player_queue_next(q.g.player, shared ? q.g.src : q.src[1], &it));
        if (q.g.manual) LNV_CHECK_OK(lnv_media_player_step_manual(q.g.player, 0u, UINT32_MAX));
        else lnv_sleep_ns(20000000ULL);
        out = tp_standard_(&q.g, 0);
        LNV_CHECK_OK(lnv_media_player_set_audio_output(q.g.player, out, K_TP_MASTER_));
        tp_listen_(&q.g, out);
        LNV_CHECK_OK(lnv_media_player_play(q.g.player));
        tq_run_(&q, 1200);
        (void)tq_check_(&q, 0u, want, 2u, true);
        tq_check_handover_(&q);
        tq_close_(&q);
        if (lnv_test_current_failed() != failed) printf("  in case %d\n", k);
    }
}

/* A stream has only one direction. Parts that follow, also with something between them, can be played; others cannot. */
static void test_queue_parts_of_a_stream(void)
{
    static TqRig_ q;
    const TqPart_ want[2] = { { 0u, 48 * 100, 48 * 500, 0.0f }, { 0u, 48 * 700, 48 * 1000, 0.0f } };
    int k;
    for (k = 0; k < 3; ++k) {
        const int failed = lnv_test_current_failed();
        TpDesc_ d = {0};
        LnvMediaPlayerItemDesc it = tq_desc_(0u, TP_MS(100), TP_MS(500));
        d.frames = 48000u;
        d.unseekable = true;
        d.flags = k == 0 ? 0u : LNV_MEDIA_PLAYER_MANUAL;
        d.no_output = true; /* or its first part would be read before it is closed */
        LNV_REQUIRE(tq_open_(&q, &d));
        lnv_media_player_close(q.g.player);
        tp_listen_(&q.g, tp_standard_(&q.g, 0));
        LNV_CHECK_OK(lnv_media_player_set_audio_output(q.g.player, q.g.out, K_TP_MASTER_));
        LNV_CHECK_OK(lnv_media_player_open_item(q.g.player, q.g.src, &it));
        it = tq_desc_(1u, TP_MS(400), TP_MS(600));
        LNV_CHECK_EQ_INT(lnv_media_player_queue_next(q.g.player, q.g.src, &it), LNV_ERR_UNSUPPORTED);
        it = tq_desc_(1u, TP_MS(700), 0);
        LNV_CHECK_OK(lnv_media_player_queue_next(q.g.player, q.g.src, &it));
        LNV_CHECK_OK(lnv_media_player_play(q.g.player));
        tq_run_(&q, 300);
        if (k == 2) { /* the second part is in the stream, and lost with it */
            uint32_t at = q.count;
            tp_change_output_(&q.g, tp_standard_(&q.g, 0));
            tq_run_(&q, 600);
            LNV_CHECK_EQ_U64(tq_sync_(&q, at), q.count); /* the first one had been read, too */
            LNV_CHECK(tq_event_(&q, LNV_MEDIA_EVENT_ITEM_FAILED, 1u) != NULL);
            LNV_CHECK_EQ_INT(tp_pos_(&q.g).content_ns, TP_MS(400));
            tq_check_alone_(&q, true);
        } else {
            tq_run_(&q, 600);
            (void)tq_check_(&q, 0u, want, 2u, true);
            it = tq_desc_(2u, 0, 0);
            tq_check_handover_(&q);
        }
        tq_close_(&q);
        if (lnv_test_current_failed() != failed) printf("  in case %d\n", k);
    }
}

/* What has pictures cannot be cut or queued (RFC-0019 leaves that to later), but its sound can when they are off. */
static void test_queue_and_films(void)
{
#if !defined(LNV_TEST_MEDIA_PLATFORM)
    printf("  [skip] no platform decoder for AAC\n");
#else
    static TqRig_ q;
    TpDesc_ d = {0};
    LnvMediaSource *film = NULL;
    LnvMediaPlayerItemDesc it = tq_desc_(1u, TP_MS(100), TP_MS(600));
    LnvMediaSubtitleTrack *subs = NULL;
    static const char k_srt[] = "1\n00:00:00,000 --> 00:00:01,000\nHello\n";
    uint32_t generation;
    int i;
    d.rate = 44100u;
    d.frames = 22050u;
    d.flags = LNV_MEDIA_PLAYER_MANUAL;
    LNV_REQUIRE(tq_open_(&q, &d));
    LNV_REQUIRE(lnv_media_source_open_fs(q.g.ctx, NULL, LNV_MEDIA_FIXTURES_DIR "/av1_aac_numbered.mp4", NULL, &film) == LNV_OK);
    if (film->track_count == 0u) {
        printf("  [skip] no decoder for the AAC track\n");
        lnv_media_source_destroy(film);
        tq_close_(&q);
        return;
    }
    LNV_CHECK_EQ_INT(lnv_media_player_open_item(q.g.player, film, &it), LNV_ERR_UNSUPPORTED);
    LNV_CHECK_EQ_INT(tp_pos_(&q.g).state, LNV_MEDIA_PLAYER_READY); /* the song is still open */
    LNV_CHECK_EQ_INT(lnv_media_player_queue_next(q.g.player, film, &it), LNV_ERR_UNSUPPORTED);
    LNV_CHECK_OK(lnv_media_player_open(q.g.player, film)); /* its sound has one channel, so the song cannot be before it */
    LNV_CHECK_EQ_INT(lnv_media_player_queue_next(q.g.player, film, &it), LNV_ERR_UNSUPPORTED);
    LNV_CHECK_OK(lnv_media_player_select_video_track(q.g.player, UINT32_MAX));
    LNV_CHECK_OK(lnv_media_player_queue_next(q.g.player, film, &it));
    LNV_CHECK_EQ_INT(lnv_media_player_select_video_track(q.g.player, 0u), LNV_ERR_UNSUPPORTED);
    LNV_CHECK_OK(lnv_media_player_play(q.g.player));
    LNV_CHECK_OK(lnv_media_player_seek(q.g.player, tp_pos_(&q.g).duration_ns - TP_MS(100), LNV_MEDIA_SEEK_EXACT));
    tq_run_(&q, 400);
    LNV_CHECK_EQ_U64(tp_pos_(&q.g).item_id, 1u);
    LNV_CHECK_EQ_INT(tp_pos_(&q.g).duration_ns, TP_MS(500));
    LNV_CHECK_EQ_INT(lnv_media_player_select_video_track(q.g.player, 0u), LNV_ERR_UNSUPPORTED);
    LNV_CHECK_OK(lnv_media_subtitle_open_memory(q.g.ctx, k_srt, sizeof(k_srt) - 1u, LNV_MEDIA_SUBTITLE_SRT, &subs));
    LNV_CHECK_EQ_INT(lnv_media_player_set_subtitle_track(q.g.player, subs), LNV_ERR_UNSUPPORTED);
    tq_run_(&q, 600);
    LNV_CHECK_EQ_INT(q.g.ev[LNV_MEDIA_EVENT_ENDED], 1);
    LNV_CHECK_EQ_INT(q.g.ev[LNV_MEDIA_EVENT_ERROR], 0);

    /* The film as a whole: nothing follows it, and a loop in it is made of jumps, for the pictures as well. */
    LNV_CHECK_OK(lnv_media_player_open(q.g.player, q.g.src));
    LNV_CHECK_OK(lnv_media_player_set_subtitle_track(q.g.player, subs));
    it = tq_desc_(0u, 0, TP_MS(200));
    LNV_CHECK_EQ_INT(lnv_media_player_open_item(q.g.player, film, &it), LNV_ERR_UNSUPPORTED);
    LNV_CHECK_OK(lnv_media_player_open(q.g.player, film));
    LNV_CHECK_EQ_INT(lnv_media_player_queue_next(q.g.player, q.g.src, NULL), LNV_ERR_UNSUPPORTED);
    LNV_CHECK_OK(lnv_media_player_set_loop_range(q.g.player, TP_MS(400), TP_MS(800)));
    LNV_CHECK_OK(lnv_media_player_play(q.g.player));
    generation = tp_pos_(&q.g).generation;
    for (i = 0; i < 220; ++i) {
        LnvMediaPresentedFrame f;
        LNV_CHECK_OK(lnv_media_player_step_manual(q.g.player, 4u, UINT32_MAX));
        memset(&f, 0, sizeof(f));
        LNV_CHECK_OK(lnv_media_player_acquire_frame(q.g.player, 0, &f));
        LNV_CHECK(!f.changed || f.pts_ns < TP_MS(840));
        LNV_CHECK(i < 100 || !f.changed || f.pts_ns >= TP_MS(360));
        tq_render_(&q, 441u);
        LNV_CHECK(tp_pos_(&q.g).content_ns <= TP_MS(815));
    }
    LNV_CHECK(tp_pos_(&q.g).generation - generation >= 3u && tp_pos_(&q.g).generation - generation <= 5u); /* 2.2 s */
    LNV_CHECK_EQ_INT(q.g.ev[LNV_MEDIA_EVENT_SEEK_COMPLETED], 1); /* that was the one above */

    /* Without the pictures it goes on, now without a gap. The stream has sound from behind B when they go off. */
    for (i = 0; i < 200 && (tp_pos_(&q.g).content_ns < TP_MS(650) || tp_pos_(&q.g).content_ns > TP_MS(750)); ++i) {
        LnvMediaPresentedFrame f;
        LNV_CHECK_OK(lnv_media_player_step_manual(q.g.player, 4u, UINT32_MAX));
        LNV_CHECK_OK(lnv_media_player_acquire_frame(q.g.player, 0, &f));
        tq_render_(&q, 441u);
    }
    LNV_CHECK_OK(lnv_media_player_select_video_track(q.g.player, UINT32_MAX));
    for (i = 0; i < 40; ++i) {
        tq_run_(&q, 10);
        LNV_CHECK(tp_pos_(&q.g).content_ns <= TP_MS(801));
    }
    generation = tp_pos_(&q.g).generation;
    q.g.peak = 0.0f;
    tq_run_(&q, 1000);
    LNV_CHECK(tp_pos_(&q.g).generation - generation >= 2u && tp_pos_(&q.g).generation - generation <= 3u);
    LNV_CHECK(tp_pos_(&q.g).content_ns <= TP_MS(800));
    LNV_CHECK_EQ_INT(q.g.ev[LNV_MEDIA_EVENT_ERROR], 0);
    lnv_media_player_destroy(q.g.player);
    q.g.player = NULL;
    lnv_media_source_destroy(film);
    lnv_media_subtitle_destroy(subs);
    tq_close_(&q);
#endif
}

/* What a display asks for is a little later than now. The answer is about the current item, also just before the next one
 * begins, and just before a loop goes back. */
static void test_a_question_about_after_the_seam(void)
{
    static TqRig_ q;
    static const char k_srt[] = "1\n00:00:00,500 --> 00:00:00,520\nback\n\n2\n00:00:00,610 --> 00:00:00,900\nbehind B\n\n"
                                "3\n00:00:01,001 --> 00:00:02,000\nbehind the end\n";
    LnvMediaSubtitleTrack *subs = NULL;
    LnvMediaSubtitleCue cue;
    TpDesc_ d = {0};
    uint32_t n = 9u;
    d.frames = 48000u;
    d.flags = LNV_MEDIA_PLAYER_MANUAL;
    LNV_REQUIRE(tq_open_(&q, &d));
    tq_add_(&q, 1u, 48000u, 48000u, false);
    LNV_CHECK_OK(lnv_media_subtitle_open_memory(q.g.ctx, k_srt, sizeof(k_srt) - 1u, LNV_MEDIA_SUBTITLE_SRT, &subs));
    LNV_CHECK_OK(lnv_media_player_set_subtitle_track(q.g.player, subs));
    LNV_CHECK_OK(tq_queue_(&q, 1u));
    LNV_CHECK_OK(lnv_media_player_set_loop_range(q.g.player, TP_MS(500), TP_MS(600)));
    LNV_CHECK_OK(lnv_media_player_play(q.g.player));
    tq_run_(&q, 590);
    LNV_CHECK_OK(lnv_media_player_active_subtitles(q.g.player, tp_pos_(&q.g).host_time_ns + TP_MS(15), &cue, 1u, &n));
    LNV_CHECK_EQ_INT(n, 1);
    if (n == 1u) LNV_CHECK_EQ_INT(cue.start_ns, TP_MS(500));
    LNV_CHECK_NEAR(tp_pos_(&q.g).content_ns, TP_MS(590), 1000);
    LNV_CHECK_OK(lnv_media_player_set_loop_range(q.g.player, 0, 0));
    while (tp_pos_(&q.g).content_ns < TP_MS(985)) tq_run_(&q, 10);
    LNV_CHECK_EQ_U64(tp_pos_(&q.g).item_id, 0u);
    LNV_CHECK_OK(lnv_media_player_active_subtitles(q.g.player, tp_pos_(&q.g).host_time_ns + TP_MS(100), &cue, 1u, &n));
    LNV_CHECK_EQ_INT(n, 0);
    LNV_CHECK_EQ_U64(tp_pos_(&q.g).item_id, 0u);
    lnv_media_player_destroy(q.g.player);
    q.g.player = NULL;
    lnv_media_subtitle_destroy(subs);
    tq_close_(&q);
}

/* Nobody looks for a while. The next item has begun when the one before was over, not when somebody looks. */
static void test_queue_that_nobody_watches(void)
{
    static TqRig_ q;
    int k;
    for (k = 0; k < 2; ++k) {
        TpDesc_ d = {0};
        LnvMediaPosition pos;
        d.frames = 48u * 200u;
        d.no_output = k == 0; /* else the rate is too high for sound */
        LNV_REQUIRE(tq_open_(&q, &d));
        tq_add_(&q, 1u, 48000u, 48000u * 20u, false);
        tq_add_(&q, 2u, 48000u, 4800u, false);
        if (k == 1) LNV_CHECK_OK(lnv_media_player_set_rate(q.g.player, 3.0f));
        LNV_CHECK_OK(tq_queue_(&q, 1u));
        LNV_CHECK_OK(lnv_media_player_play(q.g.player));
        lnv_sleep_ns(400000000ULL);
        LNV_CHECK_OK(tq_queue_(&q, 2u)); /* there is room for another one, and only the owner may find that out */
        pos = tp_pos_(&q.g);
        LNV_CHECK_EQ_U64(pos.item_id, 1u);
        LNV_CHECK(pos.content_ns >= (k == 0 ? TP_MS(200) : TP_MS(1000)));
        tq_close_(&q);
    }
}

/* A loop in one item is none in the next one. */
static void test_loop_range_belongs_to_its_item(void)
{
    static TqRig_ q;
    const TqPart_ all[2] = { { 0u, 0, 24000, 0.0f }, { 1u, 0, 24000, 0.0f } }, tail[1] = { { 1u, -1, 24000, 0.0f } };
    int k;
    for (k = 0; k < 2; ++k) {
        TpDesc_ d = {0};
        d.frames = 24000u;
        d.flags = LNV_MEDIA_PLAYER_MANUAL;
        LNV_REQUIRE(tq_open_(&q, &d));
        tq_add_(&q, 1u, 48000u, 24000u, false);
        LNV_CHECK_OK(lnv_media_player_play(q.g.player));
        tq_run_(&q, 100);
        LNV_CHECK_OK(lnv_media_player_set_loop_range(q.g.player, 0, TP_MS(80))); /* that is over already */
        LNV_CHECK_OK(tq_queue_(&q, 1u));
        if (k == 0) {
            tq_run_(&q, 1000);
            (void)tq_check_(&q, 0u, all, 2u, true);
        } else {
            tq_run_(&q, 500);
            LNV_CHECK_OK(lnv_media_player_seek(q.g.player, TP_MS(20), LNV_MEDIA_SEEK_EXACT)); /* in front of B */
            tq_run_(&q, 700);
            (void)tq_check_(&q, tq_sync_(&q, 48u * 600u + 240u), tail, 1u, true);
        }
        tq_check_handover_(&q);
        tq_close_(&q);
    }
}

/* Without sound the clock runs on while the source is slow to go back. But a round has not begun before the decoder has
 * begun it. */
static void test_loop_without_sound_and_a_slow_source(void)
{
    static TqRig_ q;
    TpDesc_ d = {0};
    uint32_t generation;
    int i;
    d.frames = 48u * 200u;
    d.flags = LNV_MEDIA_PLAYER_LOOP;
    LNV_REQUIRE(tq_open_(&q, &d));
    LNV_CHECK_OK(lnv_media_player_on_device_lost(q.g.player)); /* the worker stops; its decoder can be wrapped */
    tp_wrap_decoder_(&q.g, d.frames);
    LNV_CHECK_OK(lnv_media_player_on_device_restored(q.g.player));
    LNV_CHECK_OK(lnv_media_player_set_rate(q.g.player, 4.0f)); /* too fast for sound; a round takes 50 ms */
    lnv_atomic_store_u32(&g_tp_faults_.hold_seeks, 1u, LNV_ORDER_RELEASE);
    LNV_CHECK_OK(lnv_media_player_play(q.g.player));
    for (i = 0; i < 3000 && lnv_atomic_load_u32(&g_tp_faults_.held, LNV_ORDER_ACQUIRE) == 0u; ++i) lnv_sleep_ns(1000000ULL);
    lnv_sleep_ns(20000000ULL);
    generation = tp_pos_(&q.g).generation;
    lnv_sleep_ns(200000000ULL); /* four more rounds, by the clock */
    LNV_CHECK_EQ_INT(tp_pos_(&q.g).generation, generation);
    lnv_atomic_store_u32(&g_tp_faults_.hold_seeks, 0u, LNV_ORDER_RELEASE);
    for (i = 0; i < 3000 && tp_pos_(&q.g).generation < generation + 5u; ++i) lnv_sleep_ns(1000000ULL);
    LNV_CHECK(tp_pos_(&q.g).generation >= generation + 5u);
    LNV_CHECK_EQ_INT(tp_pos_(&q.g).state, LNV_MEDIA_PLAYER_PLAYING);
    tq_close_(&q);
}

/* The first sound of the next item is decoded in advance. A stream cannot go back to it, so it is still there when the output
 * can play again in the middle of it. */
static void test_queue_a_stream_and_its_first_sound(void)
{
    static TqRig_ q;
    const TqPart_ want[1] = { { 1u, -1, 48000, 0.0f } };
    TpDesc_ d = {0};
    int64_t first;
    int i;
    d.frames = 4800u;
    d.flags = LNV_MEDIA_PLAYER_MANUAL;
    LNV_REQUIRE(tq_open_(&q, &d));
    tq_add_(&q, 1u, 48000u, 48000u, true);
    LNV_CHECK_OK(lnv_media_player_set_rate(q.g.player, 0.25f)); /* too slow for sound */
    LNV_CHECK_OK(tq_queue_(&q, 1u));
    LNV_CHECK_OK(lnv_media_player_play(q.g.player));
    for (i = 0; i < 3000 && tp_pos_(&q.g).item_id == 0u; ++i) {
        LNV_CHECK_OK(lnv_media_player_step_manual(q.g.player, 0u, UINT32_MAX));
        lnv_sleep_ns(1000000ULL);
    }
    LNV_CHECK_EQ_U64(tp_pos_(&q.g).item_id, 1u);
    LNV_CHECK_OK(lnv_media_player_set_rate(q.g.player, 1.0f));
    tq_run_(&q, 1300);
    first = tq_check_(&q, tq_sync_(&q, 240u), want, 1u, true);
    LNV_CHECK(first >= 0 && first < 2000);
    tq_check_handover_(&q);
    tq_close_(&q);
}

/* At the end of a part there is nothing more to hear, although the file goes on. */
static void test_seek_to_the_end_of_a_part(void)
{
    static TqRig_ q;
    const LnvMediaPlayerItemDesc it = tq_desc_(0u, 0, TP_MS(500));
    TpDesc_ d = {0};
    d.frames = 48000u;
    d.flags = LNV_MEDIA_PLAYER_MANUAL;
    LNV_REQUIRE(tq_open_(&q, &d));
    lnv_media_player_close(q.g.player);
    LNV_CHECK_OK(lnv_media_player_open_item(q.g.player, q.g.src, &it));
    tp_wrap_decoder_(&q.g, 24000u); /* it need not go there */
    LNV_CHECK_OK(lnv_media_player_play(q.g.player));
    tq_run_(&q, 100);
    LNV_CHECK_OK(lnv_media_player_seek(q.g.player, TP_MS(500), LNV_MEDIA_SEEK_EXACT));
    tq_run_(&q, 100);
    LNV_CHECK_EQ_INT(tp_pos_(&q.g).state, LNV_MEDIA_PLAYER_ENDED);
    LNV_CHECK_EQ_INT(q.g.ev[LNV_MEDIA_EVENT_ENDED], 1);
    LNV_CHECK_EQ_INT(q.g.ev[LNV_MEDIA_EVENT_ERROR], 0);
    tq_close_(&q);
}

/* A short file is decoded to its end before play(). There is still time for a next one. */
static void test_queue_after_a_short_file_was_decoded(void)
{
    static TqRig_ q;
    const TqPart_ want[2] = { { 0u, 0, 4800, 0.0f }, { 1u, 0, 4800, 0.0f } };
    int k, i;
    for (k = 0; k < 2; ++k) {
        TpDesc_ d = {0};
        d.frames = 4800u;
        d.flags = k == 0 ? LNV_MEDIA_PLAYER_MANUAL : 0u;
        LNV_REQUIRE(tq_open_(&q, &d));
        tq_add_(&q, 1u, 48000u, 4800u, false);
        for (i = 0; i < 100; ++i) {
            if (k == 0) LNV_CHECK_OK(lnv_media_player_step_manual(q.g.player, 0u, UINT32_MAX));
            else lnv_sleep_ns(1000000ULL);
            (void)tp_pos_(&q.g);
        }
        LNV_CHECK_OK(tq_queue_(&q, 1u));
        LNV_CHECK_OK(lnv_media_player_play(q.g.player));
        tq_run_(&q, 400);
        (void)tq_check_(&q, 0u, want, 2u, true);
        tq_check_handover_(&q);
        tq_close_(&q);
    }
}

/* B is set while the decoder is on its way past it. */
static void test_loop_range_set_while_the_decoder_passes_it(void)
{
    static TqRig_ q;
    const TqPart_ want[3] = { { 0u, 0, 9000, 0.0f }, { 0u, 0, 9000, 0.0f }, { 0u, 0, 9000, 0.0f } };
    TpDesc_ d = {0};
    int i;
    d.frames = 48000u;
    LNV_REQUIRE(tq_open_(&q, &d));
    lnv_media_player_close(q.g.player);
    lnv_atomic_store_u32(&q.g.mem.hold_at, 44u + 4u * 8192u, LNV_ORDER_RELEASE); /* it reads 2048 frames at a time */
    LNV_CHECK_OK(lnv_media_player_open(q.g.player, q.g.src));
    for (i = 0; i < 3000 && lnv_atomic_load_u32(&q.g.mem.held, LNV_ORDER_ACQUIRE) == 0u; ++i) lnv_sleep_ns(1000000ULL);
    LNV_CHECK_EQ_INT(lnv_atomic_load_u32(&q.g.mem.held, LNV_ORDER_ACQUIRE), 1);
    LNV_CHECK_OK(lnv_media_player_set_loop_range(q.g.player, 0, 187500000)); /* 9000 frames */
    lnv_atomic_store_u32(&q.g.mem.hold_at, 0u, LNV_ORDER_RELEASE);
    LNV_CHECK_OK(lnv_media_player_play(q.g.player));
    tq_run_(&q, 700);
    (void)tq_check_(&q, 0u, want, 3u, false);
    LNV_CHECK_EQ_INT(q.g.ev[LNV_MEDIA_EVENT_ERROR], 0);
    tq_close_(&q);
}

/* The output becomes BITPERFECT while the next item is being opened for a mixer. */
static void test_queue_and_bitperfect_before_it_is_open(void)
{
    static TqRig_ q;
    const TqPart_ want[2] = { { 0u, 0, 24000, 0.0f }, { 1u, 0, 24000, 0.0f } };
    TpDesc_ d = {0};
    int i;
    d.frames = 24000u;
    LNV_REQUIRE(tq_open_(&q, &d));
    tq_add_(&q, 1u, 48000u, 24000u, false);
    lnv_atomic_store_u32(&q.mem[1].hold_at, 1u, LNV_ORDER_RELEASE);
    LNV_CHECK_OK(tq_queue_(&q, 1u));
    for (i = 0; i < 3000 && lnv_atomic_load_u32(&q.mem[1].held, LNV_ORDER_ACQUIRE) == 0u; ++i) lnv_sleep_ns(1000000ULL);
    LNV_CHECK_EQ_INT(lnv_atomic_load_u32(&q.mem[1].held, LNV_ORDER_ACQUIRE), 1);
    tp_change_output_(&q.g, tp_new_output_(&q.g, LNV_AUDIO_MODE_BITPERFECT, LNV_AUDIO_FMT_S16, 48000u, 0));
    lnv_atomic_store_u32(&q.mem[1].hold_at, 0u, LNV_ORDER_RELEASE);
    LNV_CHECK_OK(lnv_media_player_play(q.g.player));
    tq_run_(&q, 1200);
    (void)tq_check_(&q, 0u, want, 2u, true);
    tq_check_handover_(&q);
    tq_close_(&q);
}

/* The item is paused at its end, where nothing is left to decode. */
static void test_queue_while_paused_at_the_end(void)
{
    static TqRig_ q;
    const TqPart_ want[1] = { { 1u, -1, 24000, 0.0f } };
    int k;
    for (k = 0; k < 2; ++k) {
        TpDesc_ d = {0};
        uint32_t at;
        d.frames = 48000u;
        d.flags = k == 0 ? LNV_MEDIA_PLAYER_MANUAL : 0u;
        LNV_REQUIRE(tq_open_(&q, &d));
        tq_add_(&q, 1u, 48000u, 24000u, false);
        LNV_CHECK_OK(lnv_media_player_play(q.g.player));
        tq_run_(&q, 100);
        LNV_CHECK_OK(lnv_media_player_pause(q.g.player));
        LNV_CHECK_OK(lnv_media_player_seek(q.g.player, TP_MS(1000), LNV_MEDIA_SEEK_EXACT));
        while (q.g.ev[LNV_MEDIA_EVENT_SEEK_COMPLETED] == 0u && q.count < 48u * 5000u) {
            tq_run_(&q, 10);
            lnv_sleep_ns(1000000ULL);
        }
        LNV_CHECK_EQ_INT(tp_pos_(&q.g).state, LNV_MEDIA_PLAYER_PAUSED);
        LNV_CHECK_EQ_INT(tp_pos_(&q.g).content_ns, TP_MS(1000));
        LNV_CHECK_OK(tq_queue_(&q, 1u));
        LNV_CHECK_OK(lnv_media_player_play(q.g.player));
        at = q.count;
        tq_run_(&q, 800);
        LNV_CHECK(tq_check_(&q, tq_sync_(&q, at), want, 1u, true) <= 240);
        tq_check_handover_(&q);
        tq_close_(&q);
    }
}

/* The loop goes to the very end of the item, and the next one is in the stream behind it. */
static void test_loop_range_up_to_the_next(void)
{
    static TqRig_ q;
    const TqPart_ in[3] = { { 0u, -1, 96000, 0.0f }, { 0u, 48 * 1800, 96000, 0.0f }, { 0u, 48 * 1800, 96000, 0.0f } };
    int k;
    for (k = 0; k < 2; ++k) {
        TpDesc_ d = {0};
        d.frames = 96000u;
        d.flags = k == 0 ? LNV_MEDIA_PLAYER_MANUAL : 0u;
        LNV_REQUIRE(tq_open_(&q, &d));
        tq_add_(&q, 1u, 48000u, 24000u, false);
        LNV_CHECK_OK(tq_queue_(&q, 1u));
        LNV_CHECK_OK(lnv_media_player_play(q.g.player));
        tq_run_(&q, 1900);
        LNV_CHECK_OK(lnv_media_player_set_loop_range(q.g.player, TP_MS(1800), TP_MS(2000)));
        tq_run_(&q, 600);
        LNV_CHECK_NEAR(tq_check_(&q, tq_sync_(&q, 48u * 1900u + 1u), in, 3u, false), 48 * 1900, 480);
        LNV_CHECK_EQ_INT(q.g.ev[LNV_MEDIA_EVENT_ITEM_STARTED], 0);
        LNV_CHECK_OK(lnv_media_player_set_loop_range(q.g.player, 0, 0));
        tq_run_(&q, 1000);
        tq_check_handover_(&q);
        tq_close_(&q);
    }
}

/* The decoder keeps giving the samples of the file when a mixer takes over from a BITPERFECT output. The player makes floats
 * of them, and loses nothing. */
static void test_integers_on_a_mixer(void)
{
    static const uint32_t k_bits[4] = { 8u, 16u, 24u, 24u };
    static TqRig_ q;
    int k;
    for (k = 0; k < 4; ++k) {
        const LnvAudioFormat fmt = k < 2 ? LNV_AUDIO_FMT_S16 : k == 2 ? LNV_AUDIO_FMT_S24_PACKED : LNV_AUDIO_FMT_S32;
        const uint32_t samples = 9600u;
        uint8_t *want = (uint8_t *)malloc((size_t)samples * 4u);
        uint32_t i, wrong = 0u;
        TpDesc_ d = {0};
        d.frames = 24000u;
        d.flags = LNV_MEDIA_PLAYER_MANUAL;
        d.bitperfect = true;
        d.out_format = fmt;
        d.noise_bits = k_bits[k];
        LNV_REQUIRE(want != NULL && tq_open_(&q, &d));
        tp_change_output_(&q.g, tp_standard_(&q.g, 0));
        LNV_CHECK_OK(lnv_media_player_play(q.g.player));
        tq_run_(&q, 200);
        tp_as_integers_(want, q.g.wav + 44u, samples, k_bits[k], LNV_AUDIO_FMT_S32);
        for (i = 0u; i < samples; ++i) {
            int32_t v;
            memcpy(&v, want + (size_t)i * 4u, 4u);
            if (fabsf(q.heard[i] - (float)v / 2147483648.0f) > 1e-6f) wrong++;
        }
        LNV_CHECK_EQ_INT(wrong, 0);
        free(want);
        tq_close_(&q);
    }
}

/* The rate is too high for sound, the sound has to begin anew, and when the worker gets to that the next item should have
 * begun. Nobody has looked since. The worker leaves that to the owner, who uses the current item without a lock: only TSan
 * would see it if it did not. */
static void test_restart_behind_the_seam(void)
{
    static TqRig_ q;
    const TqPart_ want[1] = { { 1u, -1, 48000 * 4, 0.0f } };
    TpDesc_ d = {0};
    LnvMediaPosition pos;
    int64_t at_ns, first;
    uint32_t at;
    int i;
    d.frames = 48000u;
    LNV_REQUIRE(tq_open_(&q, &d));
    tq_add_(&q, 1u, 48000u, 48000u * 4u, false);
    lnv_atomic_store_u32(&q.mem[1].hold_at, 44u + 4u * 4096u, LNV_ORDER_RELEASE); /* its beginning is in the stream */
    LNV_CHECK_OK(tq_queue_(&q, 1u));
    LNV_CHECK_OK(lnv_media_player_play(q.g.player));
    tq_run_(&q, 800);
    for (i = 0; i < 3000 && lnv_atomic_load_u32(&q.mem[1].held, LNV_ORDER_ACQUIRE) == 0u; ++i) lnv_sleep_ns(1000000ULL);
    LNV_CHECK_EQ_INT(lnv_atomic_load_u32(&q.mem[1].held, LNV_ORDER_ACQUIRE), 1);
    LNV_CHECK_OK(lnv_media_player_set_rate(q.g.player, 4.0f));
    tp_change_output_(&q.g, tp_standard_(&q.g, 0));
    lnv_sleep_ns(150000000ULL); /* 600 ms of the items */
    lnv_atomic_store_u32(&q.mem[1].hold_at, 0u, LNV_ORDER_RELEASE);
    lnv_sleep_ns(400000000ULL); /* the worker gets ready, also one that wakes up late; else the item would begin at its start */
    LNV_CHECK_OK(lnv_media_player_set_loop_range(q.g.player, 0, 0)); /* the first call since then; the new stream waited for it */
    for (i = 0; i < 3000 && tp_pos_(&q.g).item_id == 0u; ++i) lnv_sleep_ns(1000000ULL);
    pos = tp_pos_(&q.g);
    LNV_CHECK_EQ_U64(pos.item_id, 1u);
    LNV_CHECK(pos.content_ns >= TP_MS(1999)); /* 800 ms + 4 * 550 ms - 1000 ms */
    LNV_CHECK_OK(lnv_media_player_set_rate(q.g.player, 1.0f));
    at_ns = tp_pos_(&q.g).content_ns;
    at = q.count;
    tq_run_(&q, 4000);
    first = tq_check_(&q, tq_sync_(&q, at), want, 1u, true);
    LNV_CHECK(first >= at_ns * 48 / 1000000 - 48 && first <= at_ns * 48 / 1000000 + 960);
    tq_check_handover_(&q);
    tq_close_(&q);
}

/* Real callback threads, the worker, the thread that opens the next item, and an owner who cannot decide. For the
 * sanitizers: nobody may touch what is gone, and every item that was accepted is given back once. */
static void test_queue_over_and_over(void)
{
    static TqRig_ q;
    TpDesc_ d = {0};
    LnvAudioEngine *null_eng = NULL;
    LnvAudioOutput *out = NULL;
    uint32_t accepted = 0u, file_of[256];
    int k;
    d.frames = 48u * 200u;
    LNV_REQUIRE(tq_open_(&q, &d));
    LNV_REQUIRE(lnv_audio_engine_create_null_for_test_(q.g.ctx, &null_eng) == LNV_OK);
    LNV_CHECK_OK(lnv_media_player_play(q.g.player));
    for (k = 0; k < 250; ++k) {
        const uint32_t file = 1u + (uint32_t)k % 6u;
        LnvMediaPosition pos;
        LnvResult r;
        if (q.src[file] == NULL) tq_add_(&q, file, 48000u, 48u * (60u + 40u * file), file == 5u);
        if (k % 4 != 3) {
            const bool same = k % 9 == 4; /* a part of what is heard */
            LnvMediaPlayerItemDesc it = tq_desc_(1000u + (uint64_t)k, same ? TP_MS(20) : 0, same ? TP_MS(90) : 0);
            pos = tp_pos_(&q.g);
            file_of[k] = !same ? file : pos.item_id >= 1000u ? file_of[pos.item_id - 1000u] : 0u;
            r = lnv_media_player_queue_next(q.g.player, file_of[k] == 0u ? q.g.src : q.src[file_of[k]], &it);
            LNV_CHECK(r == LNV_OK || r == LNV_ERR_BUSY || r == LNV_ERR_PRECONDITION || r == LNV_ERR_UNSUPPORTED);
            if (r == LNV_OK) accepted++;
        }
        if (k % 7 == 3) {
            r = lnv_media_player_clear_next(q.g.player);
            LNV_CHECK(r == LNV_OK || r == LNV_ERR_PRECONDITION);
        }
        if (k % 5 == 2) (void)lnv_media_player_seek(q.g.player, TP_MS(k % 90), LNV_MEDIA_SEEK_EXACT);
        if (k % 13 == 5) (void)lnv_media_player_set_loop_range(q.g.player, TP_MS(10), TP_MS(70));
        if (k % 13 == 7) LNV_CHECK_OK(lnv_media_player_set_loop_range(q.g.player, 0, 0));
        if (k % 11 == 2) LNV_CHECK_OK(lnv_media_player_set_rate(q.g.player, 1.5f));
        if (k % 11 == 5) LNV_CHECK_OK(lnv_media_player_set_rate(q.g.player, 3.0f));
        if (k % 11 == 8) LNV_CHECK_OK(lnv_media_player_set_rate(q.g.player, 1.0f));
        if (k % 6 == 1) {
            LnvAudioOutputDesc od = lnv_audio_output_desc_default();
            LnvAudioOutput *next = NULL;
            od.spec.format = LNV_AUDIO_FMT_F32;
            od.spec.sample_rate = 48000u;
            od.spec.channels = 2u;
            if (k % 18 != 13) LNV_CHECK_OK(lnv_audio_output_open(null_eng, &od, &next));
            LNV_REQUIRE(lnv_media_player_set_audio_output(q.g.player, next, K_TP_MASTER_) == LNV_OK);
            if (out != NULL) lnv_audio_output_close(out);
            out = next;
        }
        if (tp_pos_(&q.g).state == LNV_MEDIA_PLAYER_ENDED) {
            r = lnv_media_player_play(q.g.player);
            if (r != LNV_OK) { /* a stream: it has to be opened again */
                lnv_media_player_close(q.g.player);
                LNV_CHECK_OK(lnv_media_player_open(q.g.player, q.g.src));
                LNV_CHECK_OK(lnv_media_player_play(q.g.player));
                tp_drain_(&q.g);
                accepted = q.g.ev[LNV_MEDIA_EVENT_ITEM_RELEASED]; /* closing gives back without a word */
            }
        }
        lnv_sleep_ns(1000000ULL * (uint64_t)(k % 5));
        if (out != NULL) (void)lnv_audio_output_poll(out);
        q.g.item_count = 0u;
        tp_drain_(&q.g);
    }
    LNV_CHECK_EQ_INT(q.g.ev[LNV_MEDIA_EVENT_ERROR], 0);
    (void)lnv_media_player_clear_next(q.g.player);
    for (k = 0; k < 2000 && q.g.ev[LNV_MEDIA_EVENT_ITEM_RELEASED] < accepted; ++k) {
        q.g.item_count = 0u;
        tp_drain_(&q.g);
        lnv_sleep_ns(1000000ULL);
    }
    /* The one that is open now has not been given back, if it came from the queue; the one before the first has. */
    LNV_CHECK(q.g.ev[LNV_MEDIA_EVENT_ITEM_RELEASED] == accepted);
    LNV_CHECK_OK(lnv_media_player_set_audio_output(q.g.player, q.g.out, K_TP_MASTER_));
    if (out != NULL) lnv_audio_output_close(out);
    lnv_media_player_destroy(q.g.player);
    q.g.player = NULL;
    lnv_audio_engine_destroy(null_eng);
    tq_close_(&q);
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
    uint8_t  data[98304];
    size_t   size;
    size_t   pos;
    uint32_t reads;
    /* The owner moves its slider at the read with this number, and at all that follow if `drag`. 0: never. */
    LnvMediaPlayer *player;
    uint32_t        seek_at;
    bool            drag;
    int64_t         seek_to_ns; /* below 0: it is the stop button */
    LnvAtomicU64    sleep_ns;   /* delay per read for slow-decoder tests (KI-313); the worker reads while the test changes it */
} CountedReader_;

static int64_t cr_read_(void *user, void *out_buf, size_t bytes)
{
    CountedReader_ *c = (CountedReader_ *)user;
    size_t left = c->pos < c->size ? c->size - c->pos : 0u;
    size_t n = bytes < left ? bytes : left;
    const uint64_t wait_ns = lnv_atomic_load_u64(&c->sleep_ns, LNV_ORDER_RELAXED);
    if (wait_ns > 0u) lnv_sleep_ns(wait_ns);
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

/* The window was hidden for a while, or a phone had taken the decoder away: nobody wants to see all that was missed go by. */
static void test_left_behind(void)
{
#if !defined(LNV_TEST_MEDIA_DAV1D)
    printf("  SKIP media.player.left_behind: LNV_MEDIA_CODEC_AV1=OFF\n");
#else
    static CountedReader_ c;
    static uint8_t one[8192];
    LnvContext *ctx = NULL;
    LnvMediaSource *src = NULL;
    LnvMediaPlayer *player = NULL;
    LnvMediaPlayerDesc pd = lnv_media_player_desc_default();
    LnvMediaPresentedFrame pf;
    LnvMediaPosition pos;
    LnvMediaReader reader;
    char path[512];
    size_t size;
    uint32_t round, frames = 0u;
    FILE *fp;

    /* The clip of a second, twelve times, each time from its key frame. */
    snprintf(path, sizeof(path), "%s/%s", LNV_MEDIA_FIXTURES_DIR, "av1_bt709_8bit_gop15.ivf");
    fp = fopen(path, "rb");
    LNV_REQUIRE(fp != NULL);
    size = fread(one, 1u, sizeof(one), fp);
    (void)fclose(fp);
    LNV_REQUIRE(size > 32u && size < sizeof(one) && size * 12u < sizeof(c.data));
    memset(&c, 0, sizeof(c));
    memcpy(c.data, one, 32u);
    c.size = 32u;
    for (round = 0u; round < 12u; ++round) {
        size_t at = 32u;
        while (at + 12u <= size) {
            const uint32_t n = (uint32_t)one[at] | (uint32_t)one[at + 1u] << 8u | (uint32_t)one[at + 2u] << 16u;
            LNV_REQUIRE(at + 12u + n <= size);
            memcpy(c.data + c.size, one + at, 12u + n);
            memset(c.data + c.size + 4u, 0, 8u);
            c.data[c.size + 4u] = (uint8_t)frames;
            c.data[c.size + 5u] = (uint8_t)(frames >> 8u);
            c.size += 12u + n;
            at += 12u + n;
            frames += 1u;
        }
    }
    c.data[24] = (uint8_t)frames;
    c.data[25] = (uint8_t)(frames >> 8u);
    LNV_CHECK_EQ_U64(frames, 360u);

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
    LNV_CHECK_OK(lnv_media_player_step_manual(player, 100u, 0u));
    LNV_CHECK_OK(lnv_media_player_acquire_frame(player, 0, &pf));
    lnv_sleep_ns(900 * LNV_NS_PER_MS);                       /* 3.6 s of the clip, 108 pictures */
    LNV_CHECK_OK(lnv_media_player_acquire_frame(player, 0, &pf));
    c.reads = 0u;
    LNV_CHECK_OK(lnv_media_player_step_manual(player, 100u, 0u));
    LNV_CHECK_OK(lnv_media_player_acquire_frame(player, 0, &pf));
    LNV_CHECK_OK(lnv_media_player_position(player, &pos));
    LNV_CHECK(pos.content_ns > 3 * LNV_NS_PER_SEC);
    LNV_CHECK(pf.has_frame && pf.pts_ns <= pos.content_ns && pos.content_ns - pf.pts_ns < LNV_NS_PER_SEC);
    if (c.reads > 30u) lnv_test_failf(__FILE__, __LINE__, "%u pictures decoded to get there", (unsigned)c.reads);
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

#if defined(LNV_HAS_AUDIO)
/* ---- Another format, and fades: the next item on a stream of its own (RFC-0036 §9, step 3) ---- */

#define TM_SCALE (1.0 / 32768.0)

/* As tq_wav_, but the samples of a file with one channel are those of the left one. */
static uint8_t *tm_wav_(uint32_t file, uint32_t rate, uint32_t channels, uint32_t frames, size_t *out_size)
{
    uint8_t *b = tq_wav_(file, rate, frames, out_size);
    uint32_t f;
    if (b == NULL || channels == 2u) return b;
    for (f = 0u; f < frames; ++f) memcpy(b + 44u + (size_t)f * 2u, b + 44u + (size_t)f * 4u, 2u);
    b[22] = 1u;
    tp_put32_(b + 28, rate * 2u);
    b[32] = 2u;
    tp_put32_(b + 40, frames * 2u);
    *out_size = 44u + (size_t)frames * 2u;
    return b;
}

static void tm_add_(TqRig_ *q, uint32_t file, uint32_t rate, uint32_t channels, uint32_t frames, bool unseekable)
{
    q->wav[file] = tm_wav_(file, rate, channels, frames, &q->mem[file].size);
    LNV_REQUIRE(q->wav[file] != NULL);
    q->mem[file].data = q->wav[file];
    q->src[file] = tq_source_(q->g.ctx, &q->mem[file], unseekable);
}

static LnvResult tm_queue_(TqRig_ *q, uint32_t file, int64_t overlap_ns, LnvAudioFadeCurve curve)
{
    LnvMediaPlayerItemDesc d = tq_desc_(file, 0, 0);
    d.overlap_ns = overlap_ns;
    d.curve = curve;
    return lnv_media_player_queue_next(q->g.player, q->src[file], &d);
}

/* With a worker: until the next item is open and waits on its stream. */
static void tm_wait_for_next_(TqRig_ *q)
{
    int i;
    for (i = 0; i < 5000; ++i) {
        uint32_t k;
        if (q->g.manual) (void)lnv_media_player_step_manual(q->g.player, 0u, UINT32_MAX);
        (void)tp_pos_(&q->g);
        for (k = 0u; k < LNV_AUDIO_MAX_STREAMS; ++k) {
            const LnvAudioStreamRt_ *rt = tq_rt_(q, k);
            if (rt != NULL && rt->owner_follow_prev != 0u && lnv_atomic_load_u32(&rt->follow_done, LNV_ORDER_ACQUIRE) != rt->owner_follow_seq) return;
        }
        lnv_sleep_ns(1000000ULL);
    }
    LNV_CHECK(i < 5000);
}

/* What a file sounds like on its own, from its first frame on. */
static float *tm_alone_(uint32_t file, uint32_t rate, uint32_t channels, uint32_t frames, uint32_t out_frames)
{
    static TqRig_ q;
    TpDesc_ d = {0};
    float *heard = NULL;
    d.rate = rate;
    d.out_rate = 48000u;
    d.frames = frames;
    d.flags = LNV_MEDIA_PLAYER_MANUAL;
    d.file = tm_wav_(file, rate, channels, frames, &d.file_size);
    if (d.file == NULL || !tq_open_(&q, &d)) return NULL;
    LNV_CHECK_OK(lnv_media_player_play(q.g.player));
    while (q.count < out_frames) tq_render_(&q, 480u);
    heard = q.heard;
    q.heard = NULL;
    tq_close_(&q);
    return heard;
}

/* 44.1 kHz after 48, one channel before two and so on: to the frame, wherever the seam is in a block. */
static void test_queue_other_formats(void)
{
    static const uint32_t formats[6][4] = { { 44100u, 2u, 48000u, 2u }, { 48000u, 2u, 96000u, 2u }, { 48000u, 1u, 48000u, 2u },
                                            { 48000u, 2u, 44100u, 1u }, { 96000u, 2u, 44100u, 2u }, { 22050u, 1u, 192000u, 2u } };
    static const uint32_t blocks[3] = { 64u, 441u, 1024u };
    static TqRig_ q;
    int k;
    for (k = 0; k < 9; ++k) {
        const int failed = lnv_test_current_failed();
        const uint32_t *f = formats[k % 6], block = blocks[k % 3];
        const uint32_t a = f[0] / 2u + (uint32_t)k * 331u, b = f[2] / 2u;
        const uint32_t seam = (uint32_t)(((uint64_t)a * 48000u + f[0] - 1u) / f[0]);
        const TpItemEvent_ *started;
        float *first = tm_alone_(0u, f[0], f[1], a, seam), *second = tm_alone_(1u, f[2], f[3], b, 24000u);
        TpDesc_ d = {0};
        uint32_t i, generation;
        d.rate = f[0];
        d.out_rate = 48000u;
        d.frames = a;
        d.flags = k < 6 ? LNV_MEDIA_PLAYER_MANUAL : 0u;
        d.file = tm_wav_(0u, f[0], f[1], a, &d.file_size);
        LNV_REQUIRE(first != NULL && second != NULL && tq_open_(&q, &d));
        tm_add_(&q, 1u, f[2], f[3], b, false);
        LNV_CHECK_OK(tq_queue_(&q, 1u));
        tm_wait_for_next_(&q);
        LNV_CHECK_OK(lnv_media_player_play(q.g.player));
        generation = tp_pos_(&q.g).generation;
        while (q.count + block <= seam) {
            tq_render_(&q, block);
            LNV_CHECK_EQ_U64(tp_pos_(&q.g).item_id, 0u);
        }
        tq_render_(&q, block);
        tq_render_(&q, block);
        LNV_CHECK_EQ_U64(tp_pos_(&q.g).item_id, 1u);
        LNV_CHECK_EQ_INT(tp_pos_(&q.g).generation, generation + 1u);
        LNV_CHECK_EQ_INT(tp_pos_(&q.g).duration_ns, 500000000);
        LNV_CHECK_NEAR(tp_pos_(&q.g).content_ns, (double)(q.count - seam) * 1e9 / 48000.0, 4.0e6); /* see KI-2004 */
        while (q.count < seam + 26000u) tq_render_(&q, block);
        for (i = 0u; i < (seam + 24000u) * 2u; ++i) {
            const float want = i < seam * 2u ? first[i] : second[i - seam * 2u];
            if (fabsf(q.heard[i] - want) <= 1e-6f) continue;
            printf("  frame %u, %d from the seam: %f, not %f\n", i / 2u, (int)(i / 2u) - (int)seam, (double)q.heard[i], (double)want);
            LNV_CHECK(false);
            break;
        }
        started = tq_event_(&q, LNV_MEDIA_EVENT_ITEM_STARTED, 1u);
        LNV_CHECK(started != NULL && started->out_ns - (int64_t)seam * 1000000000LL / 48000 <= (int64_t)block * 2 * 1000000000LL / 48000);
        tq_check_handover_(&q);
        free(first);
        free(second);
        tq_close_(&q);
        if (lnv_test_current_failed() != failed) printf("  in case %d\n", k);
    }
}

static double tm_sample_(uint32_t file, uint32_t frame, uint32_t c)
{
    const uint32_t n = file << 22 | frame;
    return (double)(1u + (c == 0u ? n & 0x3fffu : n >> 14)) * TM_SCALE;
}

/* 0.1 s to 0.3 s of a file with 96 kHz, after one with 48: counted at its own rate. */
static void test_queue_a_part_at_another_rate(void)
{
    static TqRig_ q;
    LnvMediaPlayerItemDesc part = tq_desc_(1u, TP_MS(100), TP_MS(300));
    TpDesc_ d = {0};
    d.frames = 14400u;
    d.flags = LNV_MEDIA_PLAYER_MANUAL;
    LNV_REQUIRE(tq_open_(&q, &d));
    tm_add_(&q, 1u, 96000u, 2u, 48000u, false);
    LNV_CHECK_OK(lnv_media_player_queue_next(q.g.player, q.src[1], &part));
    LNV_CHECK_OK(lnv_media_player_play(q.g.player));
    tq_run_(&q, 400);
    LNV_CHECK_EQ_INT(tp_pos_(&q.g).duration_ns, TP_MS(200));
    tq_run_(&q, 200);
    /* Resampled 2 to 1: what is at 0.2 s of the file is heard 0.1 s after the seam. */
    LNV_CHECK_NEAR(q.heard[2u * 19200u], tm_sample_(1u, 19200u, 0u), 1.0e-3);
    LNV_CHECK_NEAR(q.g.ended_ns, TP_MS(500), 2.1e7);
    tq_check_handover_(&q);
    tq_close_(&q);
}

static double tm_gain_(uint32_t pos, uint32_t len, LnvAudioFadeCurve curve, bool out)
{
    double v = ((double)pos + 0.5) / (double)len;
    if (out) v = 1.0 - v;
    return curve == LNV_AUDIO_FADE_LINEAR ? v : sin(v * 1.57079632679489661923);
}

/* Frame `f` of file `a`, whose last `len` frames up to `a_end` are heard together with the first ones of file `b`. Behind
 * `a_end` that is the sound of `b` alone. */
static double tm_want_(uint32_t f, uint32_t c, uint32_t a, uint32_t a_end, uint32_t len, uint32_t b, LnvAudioFadeCurve curve)
{
    const uint32_t seam = a_end - len;
    double want = 0.0;
    if (f < a_end) want += tm_sample_(a, f, c) * (f < seam ? 1.0 : tm_gain_(f - seam, len, curve, true));
    if (f >= seam) want += tm_sample_(b, f - seam, c) * (f < a_end ? tm_gain_(f - seam, len, curve, false) : 1.0);
    return want;
}

/* This is heard from the rendered frame `at` on, which has frame `a_from` of file `a`, up to frame `b_to` of file `b`. */
static bool tm_check_fade_(const TqRig_ *q, uint32_t at, uint32_t a, uint32_t a_from, uint32_t a_end, uint32_t len, uint32_t b,
                           uint32_t b_to, LnvAudioFadeCurve curve)
{
    uint32_t f, c;
    for (f = a_from; f < a_end - len + b_to; ++f, ++at) {
        LNV_CHECK(at < q->count);
        if (at >= q->count) return false;
        for (c = 0u; c < 2u; ++c) {
            const double got = (double)q->heard[(size_t)at * 2u + c], want = tm_want_(f, c, a, a_end, len, b, curve);
            if (fabs(got - want) <= 2e-6) continue;
            printf("  rendered frame %u, %d from the start of the fade of %u: %f, not %f\n", at, (int)f - (int)(a_end - len), len, got, want);
            LNV_CHECK(false);
            return false;
        }
    }
    return true;
}

/* Which frame of file `a` the rendered frame `at` has, out of `lo` to `hi`; UINT32_MAX: none of them. */
static uint32_t tm_find_(const TqRig_ *q, uint32_t at, uint32_t lo, uint32_t hi, uint32_t a, uint32_t a_end, uint32_t len, uint32_t b,
                         LnvAudioFadeCurve curve)
{
    uint32_t f, k;
    for (f = lo; f <= hi; ++f) {
        for (k = 0u; k < 128u && at + k / 2u < q->count; ++k) {
            const double got = (double)q->heard[(size_t)at * 2u + k];
            if (fabs(got - tm_want_(f + k / 2u, k % 2u, a, a_end, len, b, curve)) > 2e-6) break;
        }
        if (k == 128u) return f;
    }
    return UINT32_MAX;
}

/* File `a` alone from the rendered frame `at` on, then a fade of whatever length that ends with it, then `b` up to `b_to`.
 * Returns the length of the fade, 0 if there is none. */
static uint32_t tm_check_any_fade_(const TqRig_ *q, uint32_t at, uint32_t a, uint32_t a_from, uint32_t a_end, uint32_t b, uint32_t b_to,
                                   LnvAudioFadeCurve curve)
{
    uint32_t f = a_from, i = at, len;
    while (f < a_end && i < q->count && tq_number_(q, i, 1.0f) == (int64_t)(a << 22 | f)) ++f, ++i;
    if (f == a_end) {
        const TqPart_ want = { b, 0, (int64_t)b_to, 0.0f };
        (void)tq_check_(q, i, &want, 1u, false);
        return 0u;
    }
    /* The first frames of a fade can be too much like the sound without it. */
    for (len = a_end - f; len < a_end - f + 64u && len <= a_end; ++len) {
        if (tm_find_(q, i, f, f, a, a_end, len, b, curve) == f) break;
    }
    if (len == a_end - f + 64u || len > a_end) {
        printf("  no fade at rendered frame %u, frame %u of file %u: %f %f\n", i, f, a, (double)q->heard[i * 2u], (double)q->heard[i * 2u + 1u]);
        LNV_CHECK(false);
        return 0u;
    }
    (void)tm_check_fade_(q, at, a, a_from, a_end, len, b, b_to, curve);
    return len;
}

/* The fade is where it belongs, whatever the block; the events come when it begins and when it is over. */
static void test_queue_with_a_fade(void)
{
    static const uint32_t blocks[3] = { 64u, 441u, 1024u };
    static const int overlaps[4] = { 1, 100, 400, 700 };
    static TqRig_ q;
    int k;
    for (k = 0; k < 12; ++k) {
        const int failed = lnv_test_current_failed();
        const uint32_t block = blocks[k % 3], a = 48000u + (uint32_t)k * 97u, len = (uint32_t)overlaps[k % 4] * 48u, seam = a - len;
        const LnvAudioFadeCurve curve = k / 4 % 2 == 0 ? LNV_AUDIO_FADE_LINEAR : LNV_AUDIO_FADE_EQUAL_POWER;
        const TpItemEvent_ *started, *released;
        TpDesc_ d = {0};
        LnvMediaPosition pos;
        d.frames = a;
        d.flags = k < 8 ? LNV_MEDIA_PLAYER_MANUAL : 0u;
        LNV_REQUIRE(tq_open_(&q, &d));
        tq_add_(&q, 1u, 48000u, 72000u, false);
        LNV_CHECK_OK(tm_queue_(&q, 1u, TP_MS(overlaps[k % 4]), curve));
        tm_wait_for_next_(&q);
        LNV_CHECK_OK(lnv_media_player_play(q.g.player));
        while (q.count + block <= seam) {
            tq_render_(&q, block);
            pos = tp_pos_(&q.g);
            LNV_CHECK_EQ_U64(pos.item_id, 0u);
        }
        tq_render_(&q, block);
        tq_render_(&q, block);
        pos = tp_pos_(&q.g);
        LNV_CHECK_EQ_U64(pos.item_id, 1u);
        LNV_CHECK_EQ_INT(pos.duration_ns, 1500000000);
        LNV_CHECK_NEAR(pos.content_ns, (double)(q.count - seam) * 1e9 / 48000.0, 30.0);
        while (q.count < seam + 72000u + 2000u) tq_render_(&q, block);
        (void)tm_check_fade_(&q, 0u, 0u, 0u, a, len, 1u, 72000u, curve);
        tq_check_handover_(&q);
        started = tq_event_(&q, LNV_MEDIA_EVENT_ITEM_STARTED, 1u);
        released = tq_event_(&q, LNV_MEDIA_EVENT_ITEM_RELEASED, 0u);
        if (started != NULL) LNV_CHECK_NEAR(started->out_ns, (double)seam * 1e9 / 48000.0, (double)block * 2e9 / 48000.0);
        if (released != NULL) LNV_CHECK(released->out_ns >= (int64_t)(a - block) * 1000000000LL / 48000); /* the block that has the end */
        tq_close_(&q);
        if (lnv_test_current_failed() != failed) printf("  in case %d\n", k);
    }
}

/* One second of file 0, and file 1 of 1.5 s over the last 400 ms of it. */
#define TM_A    48000u
#define TM_LEN  19200u
#define TM_SEAM (TM_A - TM_LEN)
#define TM_B    72000u

static bool tm_open_(TqRig_ *q, bool worker, int64_t latency_ns, LnvMediaPlayerFlags flags)
{
    TpDesc_ d = {0};
    d.frames = TM_A;
    d.flags = flags | (worker ? 0u : LNV_MEDIA_PLAYER_MANUAL);
    d.latency_ns = latency_ns;
    if (!tq_open_(q, &d)) return false;
    tq_add_(q, 1u, 48000u, TM_B, false);
    tq_add_(q, 2u, 48000u, 48000u, false);
    LNV_CHECK_OK(tm_queue_(q, 1u, TP_MS(400), LNV_AUDIO_FADE_LINEAR));
    tm_wait_for_next_(q);
    LNV_CHECK_OK(lnv_media_player_play(q->g.player));
    return true;
}

static void tm_run_to_(TqRig_ *q, uint32_t count)
{
    while (q->count < count) tq_render_(q, count - q->count < 480u ? count - q->count : 480u);
}

/* The new item alone from the rendered frame `at` on, soon, and the old one is gone after 5 ms. `frame`: where, within
 * `off`; the first 240 have a ramp, if the output is a mixer. */
static void tm_check_alone_from_(const TqRig_ *q, uint32_t at, uint32_t frame, uint32_t off)
{
    const TqPart_ want = { 1u, -1, (int64_t)TM_B, 0.0f };
    const uint32_t sync = tq_sync_(q, at);
    uint32_t i;
    int64_t from;
    LNV_CHECK(sync <= at + 1440u);
    for (i = at + 720u; i < sync && i < q->count; ++i) LNV_CHECK_EQ_INT(tq_number_(q, i, 1.0f), TQ_SILENT);
    from = tq_check_(q, sync, &want, 1u, true) - (q->g.s16 ? 0 : 240);
    if (llabs(from - (int64_t)frame) > (int64_t)off) printf("  goes on at frame %d, not at %u\n", (int)from, frame);
    LNV_CHECK(llabs(from - (int64_t)frame) <= (int64_t)off);
}

/* File 0 goes on soon after the rendered frame `at`, with one of the frames `lo` to `hi`, and the fade comes where it
 * belongs. */
static void tm_check_later_fade_(const TqRig_ *q, uint32_t at, uint32_t lo, uint32_t hi)
{
    const uint32_t i = tq_sync_(q, at), f = tm_find_(q, i, lo, hi, 0u, TM_A, TM_LEN, 1u, LNV_AUDIO_FADE_LINEAR);
    LNV_CHECK(i <= at + 1440u);
    if (f == UINT32_MAX) printf("  not a frame from %u to %u is heard at %u\n", lo, hi, i);
    LNV_CHECK(f != UINT32_MAX);
    if (f != UINT32_MAX) (void)tm_check_fade_(q, i, 0u, f, TM_A, TM_LEN, 1u, TM_B, LNV_AUDIO_FADE_LINEAR);
}

/* It goes on soon after the rendered frame `at`, at the frame `from`, and there is not the time for all of the fade. */
static uint32_t tm_check_short_fade_(const TqRig_ *q, uint32_t at, uint32_t from)
{
    const uint32_t i = tq_sync_(q, at);
    LNV_CHECK(i <= at + 1440u);
    LNV_CHECK_NEAR(tq_number_(q, i, 1.0f), from + 240u, 1.0);
    return tm_check_any_fade_(q, i, 0u, (uint32_t)tq_number_(q, i, 1.0f) & 0x3fffffu, TM_A, 1u, TM_B, LNV_AUDIO_FADE_LINEAR);
}

/* In the middle of the fade: what is done then is done to the new item, and the old one goes, or fades on. */
static void test_operations_in_a_fade(void)
{
    static const char *const names[14] = { "seek", "pause", "clear_next", "queue_next", "volume and mute", "loop range", "another output",
                                           "BITPERFECT", "no output", "device lost", "stop", "open", "4x and back", "1.5x and back" };
    static TqRig_ q;
    int k;
    for (k = 0; k < 28; ++k) {
        const int failed = lnv_test_current_failed();
        const uint32_t at = TM_SEAM + 9600u, now = 9600u; /* frames rendered; frame of file 1 */
        LnvMediaPosition p0, p1;
        bool handover = true;
        uint32_t i, f;
        if (k == 16 || k == 24 || k == 25) continue; /* what the worker does is no different there */
        LNV_REQUIRE(tm_open_(&q, k >= 14, 0, 0u));
        tm_run_to_(&q, at);
        p0 = tp_pos_(&q.g);
        LNV_CHECK_EQ_U64(p0.item_id, 1u);
        LNV_CHECK_NEAR(p0.content_ns, TP_MS(200), 30.0);
        LNV_CHECK_EQ_INT(q.g.ev[LNV_MEDIA_EVENT_ITEM_RELEASED], 0);
        switch (k % 14) {
        case 0:
            LNV_CHECK_OK(lnv_media_player_seek(q.g.player, TP_MS(500), LNV_MEDIA_SEEK_EXACT));
            LNV_CHECK_EQ_INT(tp_pos_(&q.g).content_ns, TP_MS(500));
            tq_run_(&q, 1100);
            tm_check_alone_from_(&q, at, 24000u, 1u);
            break;
        case 1:
            LNV_CHECK_OK(lnv_media_player_pause(q.g.player));
            tq_run_(&q, 200);
            for (i = at + 480u; i < q.count; ++i) LNV_CHECK_EQ_INT(tq_number_(&q, i, 1.0f), TQ_SILENT);
            p1 = tp_pos_(&q.g);
            LNV_CHECK_EQ_INT(p1.state, LNV_MEDIA_PLAYER_PAUSED);
            LNV_CHECK_EQ_INT(q.g.ev[LNV_MEDIA_EVENT_ITEM_RELEASED], 0); /* it fades on later */
            LNV_CHECK_OK(lnv_media_player_play(q.g.player));
            i = q.count;
            tq_run_(&q, 1500);
            f = tm_find_(&q, i + 480u, at, at + 1440u, 0u, TM_A, TM_LEN, 1u, LNV_AUDIO_FADE_LINEAR);
            LNV_CHECK(f != UINT32_MAX);
            if (f != UINT32_MAX) {
                LNV_CHECK_NEAR((double)(f - 480u - TM_SEAM) * 1e9 / 48000.0, p1.content_ns, 1.0e6);
                (void)tm_check_fade_(&q, i + 480u, 0u, f, TM_A, TM_LEN, 1u, TM_B, LNV_AUDIO_FADE_LINEAR);
            }
            break;
        case 2:
            LNV_CHECK_EQ_INT(lnv_media_player_clear_next(q.g.player), LNV_ERR_PRECONDITION);
            tq_run_(&q, 1400);
            (void)tm_check_fade_(&q, 0u, 0u, 0u, TM_A, TM_LEN, 1u, TM_B, LNV_AUDIO_FADE_LINEAR);
            break;
        case 3:
            LNV_CHECK_OK(tm_queue_(&q, 2u, TP_MS(300), LNV_AUDIO_FADE_EQUAL_POWER));
            tm_run_to_(&q, TM_A + 4800u); /* it is opened now, when there is a decoder to spare */
            tm_wait_for_next_(&q);
            tq_run_(&q, 1900);
            (void)tm_check_fade_(&q, 0u, 0u, 0u, TM_A, TM_LEN, 1u, TM_B - 14400u, LNV_AUDIO_FADE_LINEAR);
            (void)tm_check_fade_(&q, TM_A, 1u, TM_LEN, TM_B, 14400u, 2u, 48000u, LNV_AUDIO_FADE_EQUAL_POWER);
            tq_wait_released_(&q, 2u);
            LNV_CHECK_EQ_INT(q.g.ev[LNV_MEDIA_EVENT_ITEM_STARTED], 2);
            handover = false;
            break;
        case 4:
            LNV_CHECK_OK(lnv_media_player_set_volume(q.g.player, 0.5f));
            tm_run_to_(&q, at + 2400u);
            for (i = (at + 480u) * 2u; i < q.count * 2u; ++i) q.heard[i] *= 2.0f;
            LNV_CHECK_EQ_U64(tm_find_(&q, at + 480u, at + 480u, at + 480u, 0u, TM_A, TM_LEN, 1u, LNV_AUDIO_FADE_LINEAR), at + 480u);
            LNV_CHECK_OK(lnv_media_player_set_muted(q.g.player, true));
            tm_run_to_(&q, at + 3840u);
            LNV_CHECK_EQ_INT(tq_number_(&q, at + 3000u, 1.0f), TQ_SILENT);
            LNV_CHECK_OK(lnv_media_player_set_volume(q.g.player, 1.0f));
            LNV_CHECK_OK(lnv_media_player_set_muted(q.g.player, false));
            tq_run_(&q, 1400);
            (void)tm_check_fade_(&q, at + 4320u, 0u, at + 4320u, TM_A, TM_LEN, 1u, TM_B, LNV_AUDIO_FADE_LINEAR);
            break;
        case 5: {
            const TqPart_ twice[2] = { { 1u, 28800, 48000, 0.0f }, { 1u, 28800, 40000, 0.0f } };
            LNV_CHECK_OK(lnv_media_player_set_loop_range(q.g.player, TP_MS(600), TP_MS(1000)));
            tq_run_(&q, 1600);
            (void)tm_check_fade_(&q, 0u, 0u, 0u, TM_A, TM_LEN, 1u, 48000u, LNV_AUDIO_FADE_LINEAR);
            (void)tq_check_(&q, TM_SEAM + 48000u, twice, 2u, false);
            tq_wait_released_(&q, 1u);
            handover = false;
            break;
        }
        case 6: case 7:
            tp_change_output_(&q.g, tp_new_output_(&q.g, k % 14 == 6 ? LNV_AUDIO_MODE_STANDARD : LNV_AUDIO_MODE_BITPERFECT,
                                                   k % 14 == 6 ? LNV_AUDIO_FMT_F32 : LNV_AUDIO_FMT_S16, 48000u, 0));
            q.g.s16 = k % 14 == 7;
            LNV_CHECK_NEAR(tp_pos_(&q.g).content_ns, p0.content_ns, 1.0e6);
            tq_run_(&q, 1400);
            tm_check_alone_from_(&q, at, now, 48u);
            break;
        case 8: {
            LnvAudioOutput *old = q.g.out;
            LNV_CHECK_OK(lnv_media_player_set_audio_output(q.g.player, NULL, K_TP_MASTER_));
            lnv_audio_output_close(old);
            tp_listen_(&q.g, NULL);
            for (i = 0u; i < 20u; ++i) {
                if (q.g.manual) (void)lnv_media_player_step_manual(q.g.player, 0u, UINT32_MAX);
                p1 = tp_pos_(&q.g);
                LNV_CHECK_EQ_INT(p1.state, LNV_MEDIA_PLAYER_PLAYING);
                LNV_CHECK_EQ_U64(p1.item_id, 1u);
                lnv_sleep_ns(1000000ULL);
            }
            LNV_CHECK(p1.content_ns >= p0.content_ns + TP_MS(15));
            tp_change_output_(&q.g, tp_new_output_(&q.g, LNV_AUDIO_MODE_STANDARD, LNV_AUDIO_FMT_F32, 48000u, 0));
            p1 = tp_pos_(&q.g);
            tq_run_(&q, 1400);
            tm_check_alone_from_(&q, at, (uint32_t)(p1.content_ns * 48 / 1000000), 480u);
            break;
        }
        case 9:
            LNV_CHECK_OK(lnv_media_player_on_device_lost(q.g.player));
            LNV_CHECK_NEAR(tp_pos_(&q.g).content_ns, p0.content_ns, 1.0e6);
            LNV_CHECK_OK(lnv_media_player_on_device_restored(q.g.player));
            tq_run_(&q, 1400);
            tm_check_alone_from_(&q, at, now, 48u);
            break;
        case 10:
            LNV_CHECK_OK(lnv_media_player_stop(q.g.player));
            tq_run_(&q, 50);
            LNV_CHECK_EQ_INT(tp_pos_(&q.g).content_ns, 0);
            LNV_CHECK_EQ_U64(tp_pos_(&q.g).item_id, 1u);
            i = q.count;
            LNV_CHECK_EQ_INT(tq_number_(&q, i - 1u, 1.0f), TQ_SILENT);
            LNV_CHECK_OK(lnv_media_player_play(q.g.player));
            tq_run_(&q, 1600);
            tm_check_alone_from_(&q, i, 0u, 240u);
            break;
        case 11: {
            const TqPart_ other = { 2u, -1, 48000, 0.0f };
            LnvMediaPlayerItemDesc d = tq_desc_(2u, 0, 0);
            LNV_CHECK_OK(lnv_media_player_open_item(q.g.player, q.src[2], &d));
            LNV_CHECK_OK(lnv_media_player_play(q.g.player));
            tq_run_(&q, 1100);
            LNV_CHECK(tq_check_(&q, tq_sync_(&q, at), &other, 1u, true) <= 240);
            LNV_CHECK_EQ_INT(q.g.ev[LNV_MEDIA_EVENT_ITEM_RELEASED], 0); /* the call gave both back */
            handover = false;
            break;
        }
        case 13: { /* the fade goes on, and then the stretcher is taken off */
            const TqPart_ rest = { 1u, -1, (int64_t)TM_B, 0.0f };
            const TpItemEvent_ *started, *released;
            LNV_CHECK_OK(lnv_media_player_set_rate(q.g.player, 1.5f));
            tq_run_(&q, 50);
            LNV_CHECK_OK(lnv_media_player_set_rate(q.g.player, 1.0f));
            tq_run_(&q, 1500);
            started = tq_event_(&q, LNV_MEDIA_EVENT_ITEM_STARTED, 1u);
            released = tq_event_(&q, LNV_MEDIA_EVENT_ITEM_RELEASED, 0u);
            LNV_CHECK(started != NULL && released != NULL && released->out_ns - started->out_ns >= TP_MS(360));
            i = tq_sync_(&q, TM_A);
            LNV_CHECK(i < TM_A + 14400u);
            (void)tq_check_(&q, i, &rest, 1u, true);
            break;
        }
        default:
            LNV_CHECK_OK(lnv_media_player_set_rate(q.g.player, 4.0f));
            q.hungry = true;
            for (i = 0u; i < 4u; ++i) tq_render_(&q, 48u);
            tq_wait_released_(&q, 1u);
            q.hungry = false;
            LNV_CHECK_OK(lnv_media_player_set_rate(q.g.player, 1.0f));
            p1 = tp_pos_(&q.g);
            i = q.count;
            tq_run_(&q, 1500);
            tm_check_alone_from_(&q, i, (uint32_t)(p1.content_ns * 48 / 1000000), 480u);
            break;
        }
        if (handover) tq_check_handover_(&q);
        LNV_CHECK_EQ_INT(q.g.ev[LNV_MEDIA_EVENT_ITEM_FAILED], 0);
        LNV_CHECK_EQ_INT(q.g.ev[LNV_MEDIA_EVENT_ERROR], 0);
        tq_close_(&q);
        if (lnv_test_current_failed() != failed) printf("  in case %d: %s\n", k, names[k % 14]);
    }
}

/* What is done while the next item waits: the fade comes where it belongs then, or not at all. */
static void test_operations_before_a_fade(void)
{
    static const char *const names[12] = { "clear_next", "clear_next too late", "seek back", "seek into the overlap", "pause", "2x",
                                           "another output", "loop range", "BITPERFECT", "stop", "seek behind", "clear and queue" };
    static TqRig_ q;
    int k;
    for (k = 0; k < 24; ++k) {
        const int failed = lnv_test_current_failed();
        bool handover = true;
        uint32_t at = 14400u, len;
        if (k == 17 || k == 20) continue; /* what the worker does is no different there */
        LNV_REQUIRE(tm_open_(&q, k >= 12, 0, 0u));
        if (k % 12 == 7) at = 4800u;
        tm_run_to_(&q, at);
        switch (k % 12) {
        case 0: {
            const TqPart_ alone = { 0u, 0, (int64_t)TM_A, 0.0f };
            tm_run_to_(&q, TM_SEAM - 9600u);
            LNV_CHECK_OK(lnv_media_player_clear_next(q.g.player));
            tq_run_(&q, 1000);
            (void)tq_check_(&q, 0u, &alone, 1u, true);
            tq_check_alone_(&q, true);
            handover = false;
            break;
        }
        case 1:
            tm_run_to_(&q, TM_SEAM - 2400u);
            LNV_CHECK_EQ_INT(lnv_media_player_clear_next(q.g.player), LNV_ERR_PRECONDITION);
            tq_run_(&q, 1700);
            (void)tm_check_fade_(&q, 0u, 0u, 0u, TM_A, TM_LEN, 1u, TM_B, LNV_AUDIO_FADE_LINEAR);
            break;
        case 2:
            tm_run_to_(&q, TM_SEAM - 480u); /* its sound is in the stream already */
            at = q.count;
            LNV_CHECK_OK(lnv_media_player_seek(q.g.player, TP_MS(200), LNV_MEDIA_SEEK_EXACT));
            tq_run_(&q, 2100);
            tm_check_later_fade_(&q, at, 9838u, 9841u);
            break;
        case 3:
            LNV_CHECK_OK(lnv_media_player_seek(q.g.player, TP_MS(800), LNV_MEDIA_SEEK_EXACT));
            tq_run_(&q, 1900);
            len = tm_check_short_fade_(&q, at, 38400u);
            LNV_CHECK(len >= 9600u - 4800u && len <= 9600u);
            break;
        case 4:
            LNV_CHECK_OK(lnv_media_player_pause(q.g.player));
            tq_run_(&q, 700); /* longer than it is to the fade */
            LNV_CHECK_EQ_INT(q.g.ev[LNV_MEDIA_EVENT_ITEM_STARTED], 0);
            LNV_CHECK_OK(lnv_media_player_play(q.g.player));
            at = q.count;
            tq_run_(&q, 2300);
            tm_check_later_fade_(&q, at, 14400u, 15360u);
            break;
        case 5: { /* 400 ms before the end, at any rate: 100 ms of sound are left before it */
            const TpItemEvent_ *started, *released;
            LNV_CHECK_OK(lnv_media_player_seek(q.g.player, 0, LNV_MEDIA_SEEK_EXACT));
            LNV_CHECK_OK(lnv_media_player_set_rate(q.g.player, 1.25f));
            tq_run_(&q, 50); /* the stream of the next item has a stretcher now */
            LNV_CHECK_OK(lnv_media_player_set_rate(q.g.player, 2.0f));
            tq_run_(&q, 1700);
            started = tq_event_(&q, LNV_MEDIA_EVENT_ITEM_STARTED, 1u);
            released = tq_event_(&q, LNV_MEDIA_EVENT_ITEM_RELEASED, 0u);
            LNV_CHECK(started != NULL && released != NULL);
            if (started == NULL || released == NULL) break;
            LNV_CHECK_NEAR(started->out_ns, TP_MS(400) + TP_MS(130), 4.0e7); /* the stretcher takes a moment */
            LNV_CHECK_NEAR(released->out_ns - started->out_ns, TP_MS(400), 4.0e7);
            LNV_CHECK_NEAR(q.g.ended_ns - started->out_ns, TP_MS(750), 4.0e7);
            break;
        }
        case 6:
            tp_change_output_(&q.g, tp_new_output_(&q.g, LNV_AUDIO_MODE_STANDARD, LNV_AUDIO_FMT_F32, 48000u, 0));
            tq_run_(&q, 2200);
            tm_check_later_fade_(&q, at, 14640u - 48u, 14640u + 48u);
            break;
        case 7: /* it waits until the range is lifted, also when nothing from behind the range was on its way */
            LNV_CHECK_OK(lnv_media_player_set_loop_range(q.g.player, TP_MS(100), TP_MS(590)));
            tm_run_to_(&q, 40320u);
            LNV_CHECK_EQ_INT(q.g.ev[LNV_MEDIA_EVENT_ITEM_STARTED], 0);
            at = q.count;
            LNV_CHECK_OK(lnv_media_player_set_loop_range(q.g.player, 0, 0)); /* in the middle of a round */
            tq_run_(&q, 2300);
            tm_check_later_fade_(&q, at, 4800u, 28320u);
            break;
        case 8: {
            LnvAudioOutput *hifi = tp_new_output_(&q.g, LNV_AUDIO_MODE_BITPERFECT, LNV_AUDIO_FMT_S16, 48000u, 0);
            LNV_CHECK_EQ_INT(lnv_media_player_set_audio_output(q.g.player, hifi, K_TP_MASTER_), LNV_ERR_PRECONDITION);
            lnv_audio_output_close(hifi);
            tq_run_(&q, 1900);
            (void)tm_check_fade_(&q, 0u, 0u, 0u, TM_A, TM_LEN, 1u, TM_B, LNV_AUDIO_FADE_LINEAR);
            break;
        }
        case 9:
            LNV_CHECK_OK(lnv_media_player_stop(q.g.player));
            tq_run_(&q, 50);
            LNV_CHECK_OK(lnv_media_player_play(q.g.player));
            at = q.count;
            tq_run_(&q, 2300);
            tm_check_later_fade_(&q, at, 0u, 480u);
            break;
        case 10: /* 20 ms before the end: too late for a fade, but the next item is whole */
            LNV_CHECK_OK(lnv_media_player_seek(q.g.player, TP_MS(980), LNV_MEDIA_SEEK_EXACT));
            tq_run_(&q, 1700);
            LNV_CHECK(tm_check_short_fade_(&q, at, 47040u) <= 960u);
            {   /* and the old one is not kept for a fade that there was not */
                const TpItemEvent_ *started = tq_event_(&q, LNV_MEDIA_EVENT_ITEM_STARTED, 1u);
                const TpItemEvent_ *released = tq_event_(&q, LNV_MEDIA_EVENT_ITEM_RELEASED, 0u);
                LNV_CHECK(started != NULL && released != NULL && (k >= 12 || released->out_ns - started->out_ns <= TP_MS(40)));
            }
            break;
        default:
            LNV_CHECK_OK(lnv_media_player_clear_next(q.g.player));
            tq_wait_released_(&q, 1u);
            LNV_CHECK_OK(tm_queue_(&q, 2u, TP_MS(200), LNV_AUDIO_FADE_EQUAL_POWER));
            tm_wait_for_next_(&q);
            tq_run_(&q, 1700);
            (void)tm_check_fade_(&q, 0u, 0u, 0u, TM_A, 9600u, 2u, 48000u, LNV_AUDIO_FADE_EQUAL_POWER);
            tq_wait_released_(&q, 2u);
            LNV_CHECK(tq_event_(&q, LNV_MEDIA_EVENT_ITEM_RELEASED, 1u) != NULL && tq_event_(&q, LNV_MEDIA_EVENT_ITEM_RELEASED, 0u) != NULL);
            LNV_CHECK_EQ_INT(q.g.ev[LNV_MEDIA_EVENT_ENDED], 1);
            handover = false;
            break;
        }
        if (handover) tq_check_handover_(&q);
        tq_close_(&q);
        if (lnv_test_current_failed() != failed) printf("  in case %d: %s\n", k, names[k % 12]);
    }
}

/* There is not the time for all of the overlap, or the length is not known, or wrong: a shorter fade, or none, but nothing of
 * either file is lost, and there is no gap. */
static void test_queue_with_a_shorter_fade(void)
{
    static const struct {
        const char *name;
        uint32_t    left;     /* frames of file 0 that are left when the other one is queued */
        int64_t     says_ns;  /* the length of file 0, if that is not right */
        uint32_t    frames;   /* of file 1 */
        uint32_t    len_from, len_to;
    } cases[13] = { { "600 ms before the end", 28800u, 0, TM_B, TM_LEN, TM_LEN },
                    { "430 ms before the end", 20640u, 0, TM_B, TM_LEN - 4800u, TM_LEN },
                    { "50 ms before the end", 2400u, 0, TM_B, 0u, 2400u },
                    { "1 ms before the end", 48u, 0, TM_B, 0u, 48u },
                    { "a length that is not known", 0u, -1, TM_B, 4800u, TM_LEN },
                    { "it is shorter than it says", 0u, TP_MS(5000), TM_B, 4800u, TM_LEN },
                    { "it is longer than it says", 0u, TP_MS(700), TM_B, 0u, TM_LEN },
                    { "a short item", 0u, 0, 4800u, 2400u, 2400u },
                    { "200 frames", 0u, 0, 200u, 100u, 100u },
                    { "one frame", 0u, 0, 1u, 0u, 0u },
                    { "just short enough", 0u, 0, TM_LEN * 2u, TM_LEN, TM_LEN },
                    { "at a slow server", 0u, 0, TM_B, 14400u - 7200u, 14400u },
                    { "at a server that is too slow", 0u, 0, TM_B, 0u, 0u } };
    static TqRig_ q;
    int k;
    for (k = 0; k < 26; ++k) {
        const int failed = lnv_test_current_failed(), n = k % 13;
        const bool worker = k >= 13;
        LnvResult r = LNV_OK;
        TpDesc_ d = {0};
        uint32_t len;
        if (n >= 11 && !worker) continue; /* it would wait for itself */
        d.frames = TM_A;
        d.flags = worker ? 0u : LNV_MEDIA_PLAYER_MANUAL;
        d.unknown_duration = cases[n].says_ns < 0;
        LNV_REQUIRE(tq_open_(&q, &d));
        if (cases[n].says_ns > 0) q.g.src->track.duration_ns = cases[n].says_ns;
        tq_add_(&q, 1u, 48000u, cases[n].frames, false);
        if (n >= 11) lnv_atomic_store_u32(&q.mem[1].hold_at, 1u, LNV_ORDER_RELEASE);
        if (cases[n].left == 0u) {
            LNV_CHECK_OK(tm_queue_(&q, 1u, TP_MS(400), LNV_AUDIO_FADE_LINEAR));
            if (n < 11) tm_wait_for_next_(&q); /* one that comes late has a shorter fade: that is case 11, not a slow machine */
        }
        LNV_CHECK_OK(lnv_media_player_play(q.g.player));
        if (cases[n].left != 0u) {
            tm_run_to_(&q, TM_A - cases[n].left);
            r = tm_queue_(&q, 1u, TP_MS(400), LNV_AUDIO_FADE_LINEAR);
            if (r == LNV_OK) tm_wait_for_next_(&q);
        }
        if (n >= 11) {
            q.last = TM_A; /* nothing is written behind that before the next item is there */
            tm_run_to_(&q, TM_A - (n == 11 ? 14400u : 960u));
            lnv_atomic_store_u32(&q.mem[1].hold_at, 0u, LNV_ORDER_RELEASE);
            tm_wait_for_next_(&q);
            q.last = 0u;
        }
        if (n == 12) { /* the old one is not kept for a fade that there is not */
            while (q.count < TM_A + 4800u && q.g.ev[LNV_MEDIA_EVENT_ITEM_STARTED] == 0u) tq_render_(&q, 480u);
            tq_wait_released_(&q, 1u);
        }
        tm_run_to_(&q, TM_A + cases[n].frames + 2400u);
        if (r != LNV_OK) { /* all of it or nothing */
            const TqPart_ alone = { 0u, 0, (int64_t)TM_A, 0.0f };
            LNV_CHECK(r == LNV_ERR_PRECONDITION && cases[n].left <= 14400u);
            (void)tq_check_(&q, 0u, &alone, 1u, true);
            tq_check_alone_(&q, false);
            tq_close_(&q);
            continue;
        }
        len = tm_check_any_fade_(&q, 0u, 0u, 0u, TM_A, 1u, cases[n].frames, LNV_AUDIO_FADE_LINEAR);
        if (len < cases[n].len_from || len > cases[n].len_to) printf("  a fade of %u frames\n", len);
        LNV_CHECK(len >= cases[n].len_from && len <= cases[n].len_to);
        tq_check_handover_(&q);
        tq_close_(&q);
        if (lnv_test_current_failed() != failed) printf("  in case %d: %s\n", k, cases[n].name);
    }
}

/* When there is time for a few frames only, the two get them in turn: none of them runs dry while the other one is filled. */
static void test_both_of_a_fade_are_fed(void)
{
    static TqRig_ q;
    LnvAudioStream st[2];
    uint32_t room[2], k;
    LNV_REQUIRE(tm_open_(&q, false, 0, 0u));
    tm_run_to_(&q, 14400u);
    LNV_CHECK_OK(lnv_media_player_seek(q.g.player, 0, LNV_MEDIA_SEEK_EXACT));
    LNV_CHECK_OK(lnv_media_player_clear_next(q.g.player));
    tq_run_(&q, 20);
    LNV_CHECK_OK(tm_queue_(&q, 2u, TP_MS(490), LNV_AUDIO_FADE_LINEAR));
    while (tp_pos_(&q.g).item_id != 2u && q.count < 72000u) tq_render_(&q, 480u);
    q.g.manual = false; /* no more steps for 0.3 s */
    q.hungry = true;
    tq_run_(&q, 300);
    for (k = 0u; k < 2u; ++k) {
        const LnvAudioStreamRt_ *rt = tq_rt_(&q, k);
        st[k].id = rt != NULL ? rt->handle_id : 0u;
        room[k] = lnv_audio_stream_writable_frames(q.g.out, st[k]);
    }
    LNV_CHECK_OK(lnv_media_player_step_manual(q.g.player, 0u, 8192u));
    for (k = 0u; k < 2u; ++k) LNV_CHECK(lnv_audio_stream_writable_frames(q.g.out, st[k]) + 1024u <= room[k]);
    tq_close_(&q);
}

/* The first sound of the next item is in its stream as soon as that is made: whatever keeps the worker from it, the fade begins. */
static void test_fade_without_the_worker(void)
{
    static TqRig_ q;
    TpDesc_ d = {0};
    d.frames = 14400u; /* all of it is in the stream */
    d.flags = LNV_MEDIA_PLAYER_MANUAL;
    LNV_REQUIRE(tq_open_(&q, &d));
    tq_add_(&q, 1u, 48000u, TM_B, false);
    LNV_CHECK_OK(tm_queue_(&q, 1u, TP_MS(20), LNV_AUDIO_FADE_LINEAR));
    tm_wait_for_next_(&q);
    LNV_CHECK_OK(lnv_media_player_play(q.g.player));
    q.g.manual = false; /* no more steps */
    q.hungry = true;
    tq_run_(&q, 400);
    (void)tm_check_fade_(&q, 0u, 0u, 0u, 14400u, 960u, 1u, 2048u, LNV_AUDIO_FADE_LINEAR);
    LNV_CHECK_EQ_U64(tp_pos_(&q.g).item_id, 1u);
    tq_close_(&q);
}

/* Every sample at 0.25. Not while anybody reads it. */
static void tm_level_(uint8_t *wav, uint32_t frames)
{
    uint32_t f;
    LNV_REQUIRE(wav != NULL);
    for (f = 0u; f < frames; ++f) tp_put32_(wav + 44u + (size_t)f * 4u, 0x20002000u);
}

/* When a fade is broken off, neither of the two stops from one sample to the next: that clicks. */
static void test_a_broken_fade_does_not_click(void)
{
    static const char *const names[4] = { "seek", "4x", "stop", "pause" };
    static TqRig_ q;
    int k;
    for (k = 0; k < 4; ++k) {
        const int failed = lnv_test_current_failed();
        TpDesc_ d = {0};
        uint32_t i;
        d.frames = TM_A;
        d.flags = LNV_MEDIA_PLAYER_MANUAL;
        d.file = tq_wav_(0u, 48000u, TM_A, &d.file_size);
        tm_level_(d.file, TM_A);
        LNV_REQUIRE(tq_open_(&q, &d));
        tq_add_(&q, 1u, 48000u, TM_B, false);
        tm_level_(q.wav[1], TM_B);
        LNV_CHECK_OK(tm_queue_(&q, 1u, TP_MS(400), LNV_AUDIO_FADE_LINEAR));
        LNV_CHECK_OK(lnv_media_player_play(q.g.player));
        tm_run_to_(&q, TM_SEAM + 9600u);
        LNV_CHECK_EQ_U64(tp_pos_(&q.g).item_id, 1u);
        LNV_CHECK_NEAR(q.heard[2u * (TM_SEAM + 9000u)], 0.25, 1.0e-4);
        if (k == 0) LNV_CHECK_OK(lnv_media_player_seek(q.g.player, TP_MS(500), LNV_MEDIA_SEEK_EXACT));
        if (k == 1) LNV_CHECK_OK(lnv_media_player_set_rate(q.g.player, 4.0f));
        if (k == 2) LNV_CHECK_OK(lnv_media_player_stop(q.g.player));
        if (k == 3) LNV_CHECK_OK(lnv_media_player_pause(q.g.player));
        tm_run_to_(&q, TM_SEAM + 14400u);
        for (i = 1u; i < q.count; ++i) { /* 5 ms are 240 frames; the two may go together */
            if (fabsf(q.heard[i * 2u] - q.heard[i * 2u - 2u]) <= 0.25f / 240.0f * 1.2f) continue;
            printf("  from %f to %f at rendered frame %u\n", (double)q.heard[i * 2u - 2u], (double)q.heard[i * 2u], i);
            LNV_CHECK(false);
            break;
        }
        tq_close_(&q);
        if (lnv_test_current_failed() != failed) printf("  in case %d: %s\n", k, names[k]);
    }
}

/* At another rate the overlap is as long as at 1x. Two files with the same level all through: if the first one ends before it
 * has faded out, the sum drops. */
static void test_fades_at_other_rates(void)
{
    static const float rates[2] = { 1.5f, 2.0f };
    static TqRig_ q;
    int k;
    for (k = 0; k < 2; ++k) {
        const int failed = lnv_test_current_failed();
        const uint32_t frames[2] = { (uint32_t)(48000.0f * rates[k % 2]), (uint32_t)(28800.0f * rates[k % 2]) };
        const TpItemEvent_ *started;
        TpDesc_ d = {0};
        uint32_t i;
        float low, high;
        d.frames = frames[0];
        d.flags = k == 0 ? LNV_MEDIA_PLAYER_MANUAL : 0u;
        d.file = tq_wav_(0u, 48000u, frames[0], &d.file_size);
        tm_level_(d.file, frames[0]);
        LNV_REQUIRE(tq_open_(&q, &d));
        tq_add_(&q, 1u, 48000u, frames[1], false);
        tm_level_(q.wav[1], frames[1]);
        LNV_CHECK_OK(tm_queue_(&q, 1u, TP_MS(250), LNV_AUDIO_FADE_LINEAR));
        LNV_CHECK_OK(lnv_media_player_set_rate(q.g.player, rates[k % 2]));
        tm_wait_for_next_(&q);
        LNV_CHECK_OK(lnv_media_player_play(q.g.player));
        while (q.count < 48000u * 13u / 10u) tq_render_(&q, 480u);
        started = tq_event_(&q, LNV_MEDIA_EVENT_ITEM_STARTED, 1u);
        LNV_CHECK(started != NULL && started->out_ns >= TP_MS(740) && started->out_ns <= TP_MS(980)); /* the stretcher takes a moment */
        if (started != NULL) { /* the new one goes at that rate, too */
            const double ran = (double)(q.g.out_ns - started->out_ns), at = (double)tp_pos_(&q.g).content_ns;
            LNV_CHECK(at > ran * (1.0 + (double)rates[k % 2]) / 2.0);
        }
        /* What the stretcher makes of 0.25; that is not the same every time. */
        low = high = q.heard[2u * 24000u];
        if (q.heard[2u * (q.count - 1u)] < low) low = q.heard[2u * (q.count - 1u)];
        else high = q.heard[2u * (q.count - 1u)];
        LNV_CHECK(low > 0.1f);
        for (i = 24000u; i < q.count; ++i) {
            if (q.heard[i * 2u] >= 0.75f * low && q.heard[i * 2u] <= 1.25f * high) continue;
            printf("  rendered frame %u: %f, not %f to %f\n", i, (double)q.heard[i * 2u], (double)low, (double)high);
            LNV_CHECK(false);
            break;
        }
        tq_close_(&q);
        if (lnv_test_current_failed() != failed) printf("  in case %d\n", k);
    }
}

static uint32_t tm_streams_(const TqRig_ *q)
{
    uint32_t k, n = 0u;
    for (k = 0u; k < LNV_AUDIO_MAX_STREAMS; ++k) n += tq_rt_(q, k) != NULL ? 1u : 0u;
    return n;
}

/* One item after the other, each over the end of the one before: never more than two streams, and each source comes back. */
static void test_many_fades(void)
{
    static const uint32_t frames[5] = { 30000u, 28800u, 27000u, 28800u, 9600u };
    static const uint32_t lens[4] = { 7200u, 7200u, 7200u, 4800u }; /* 150 ms, but at most half of the new item */
    static TqRig_ q;
    int k;
    for (k = 0; k < 4; ++k) {
        const int failed = lnv_test_current_failed();
        uint32_t i, at = 0u, from = 0u, queued = 1u, decoders = 0u;
        bool closed = false;
        TpDesc_ d = {0};
        d.frames = frames[0];
        d.flags = (k < 2 ? LNV_MEDIA_PLAYER_MANUAL : 0u) | (k % 2 != 0 ? LNV_MEDIA_PLAYER_LOOP : 0u);
        LNV_REQUIRE(tq_open_(&q, &d));
        for (i = 1u; i < 5u; ++i) tq_add_(&q, i, 48000u, frames[i], false);
        LNV_CHECK_OK(lnv_media_player_play(q.g.player));
        while (q.count < 102000u) {
            if (queued < 5u && tm_queue_(&q, queued, TP_MS(150), LNV_AUDIO_FADE_LINEAR) == LNV_OK) {
                queued++;
                closed = true;
            }
            if (tq_event_(&q, LNV_MEDIA_EVENT_ITEM_STARTED, queued - 1u) != NULL) closed = false; /* it was opened at once */
            if (closed && tm_streams_(&q) == 1u) { /* the fade before is over: it is being opened */
                tm_wait_for_next_(&q);
                closed = false;
            }
            tq_render_(&q, 240u);
            LNV_CHECK(tm_streams_(&q) <= 2u);
            for (i = 0u, decoders = 0u; i < 5u && q.g.manual; ++i) {
                decoders += (i == 0u ? q.g.src : q.src[i])->active_decoder != NULL ? 1u : 0u;
            }
            LNV_CHECK(decoders <= 2u);
        }
        LNV_CHECK_EQ_U64(queued, 5u);
        for (i = 0u; i < 4u; ++i) { /* up to where the next fade begins */
            (void)tm_check_fade_(&q, at, i, from, frames[i], lens[i], i + 1u, frames[i + 1u] - (i < 3u ? lens[i + 1u] : 0u), LNV_AUDIO_FADE_LINEAR);
            at += frames[i] - from;
            from = lens[i];
        }
        tq_wait_released_(&q, 4u);
        LNV_CHECK_EQ_INT(q.g.ev[LNV_MEDIA_EVENT_ITEM_STARTED], 4);
        LNV_CHECK_EQ_INT(q.g.ev[LNV_MEDIA_EVENT_ITEM_FAILED], 0);
        LNV_CHECK_EQ_INT(q.g.ev[LNV_MEDIA_EVENT_ENDED], k % 2 == 0 ? 1 : 0);
        tq_close_(&q);
        if (lnv_test_current_failed() != failed) printf("  in case %d\n", k);
    }
}

/* Nobody polls: four items wait to be given back, one of them fades out still, and then there is no room for another one. */
static void test_fades_that_nobody_polls(void)
{
    static TqRig_ q;
    LnvMediaPlayerEvent ev;
    TpDesc_ d = {0};
    uint32_t i, released = 0u;
    d.frames = 28800u;
    d.flags = LNV_MEDIA_PLAYER_MANUAL;
    LNV_REQUIRE(tq_open_(&q, &d));
    for (i = 1u; i < 6u; ++i) tq_add_(&q, i, 48000u, 28800u, false);
    LNV_CHECK_OK(lnv_media_player_play(q.g.player));
    for (i = 1u; i < 5u; ++i) {
        int k;
        LNV_CHECK_OK(tm_queue_(&q, i, TP_MS(200), LNV_AUDIO_FADE_LINEAR));
        for (k = 0; k < 100 && tp_pos_(&q.g).item_id != i; ++k) {
            LNV_CHECK_OK(lnv_media_player_step_manual(q.g.player, 0u, UINT32_MAX));
            LNV_CHECK_OK(lnv_audio_output_render_offline(q.g.out, q.g.block, 480u));
        }
        LNV_CHECK_EQ_U64(tp_pos_(&q.g).item_id, i);
    }
    LNV_CHECK_EQ_INT(tm_queue_(&q, 5u, 0, LNV_AUDIO_FADE_LINEAR), LNV_ERR_BUSY);
    while (released == 0u && lnv_media_player_poll_event(q.g.player, &ev)) released += ev.type == LNV_MEDIA_EVENT_ITEM_RELEASED ? 1u : 0u;
    LNV_CHECK_EQ_U64(released, 1u);
    LNV_CHECK_OK(tm_queue_(&q, 5u, 0, LNV_AUDIO_FADE_LINEAR));
    tq_run_(&q, 1500);
    LNV_CHECK_EQ_INT(q.g.ev[LNV_MEDIA_EVENT_ITEM_RELEASED], 4);
    LNV_CHECK_EQ_INT(q.g.ev[LNV_MEDIA_EVENT_ENDED], 1);
    tq_close_(&q);
}

/* What goes wrong with one of the two does not touch the other. */
static void test_errors_around_a_fade(void)
{
    static const char *const names[7] = { "it does not open", "its first sound", "its sound later", "the old one in the fade",
                                          "another format for BITPERFECT", "it cannot seek", "no room for its stream" };
    static TqRig_ q;
    int k;
    for (k = 0; k < 14; ++k) {
        const TqPart_ alone = { 0u, 0, (int64_t)TM_A, 0.0f };
        const int failed = lnv_test_current_failed();
        const TpItemEvent_ *lost;
        TpDesc_ d = {0};
        d.frames = TM_A;
        d.flags = k < 7 ? LNV_MEDIA_PLAYER_MANUAL : 0u;
        LNV_REQUIRE(tq_open_(&q, &d));
        if (k % 7 == 4) tm_add_(&q, 1u, 44100u, 2u, TM_B, false);
        else tq_add_(&q, 1u, 48000u, TM_B, k % 7 == 5);
        if (k % 7 == 0) q.mem[1].size = 44u; /* the header came, and then the file was cut off */
        LNV_CHECK_OK(tm_queue_(&q, 1u, k % 7 == 4 ? 0 : TP_MS(k % 7 == 3 ? 700 : 400), LNV_AUDIO_FADE_LINEAR));
        switch (k % 7) {
        case 0: /* an item without a sample: it begins at the end, and is over */
            LNV_CHECK_OK(lnv_media_player_play(q.g.player));
            tq_run_(&q, 1100);
            (void)tq_check_(&q, 0u, &alone, 1u, true);
            LNV_CHECK_EQ_INT(q.g.ev[LNV_MEDIA_EVENT_ENDED], 1);
            break;
        case 1: case 2: { /* 2048 frames of it are there from the beginning; the next piece fails, or the tenth one */
            const uint32_t good = k % 7 == 1 ? 0u : 5u;
            int t;
            tm_wait_for_next_(&q);
            tp_wrap_source_(q.src[1], TM_B);
            g_tp_faults_.reads_left = good;
            g_tp_faults_.reads_fail = true;
            LNV_CHECK_OK(lnv_media_player_play(q.g.player));
            q.hungry = true; /* the stream of the one with the error is not filled; the other one is waited for here */
            while (q.count < 72000u) {
                const LnvAudioStreamRt_ *rt = tq_rt_(&q, 0u);
                int i;
                for (i = 0; i < 3000 && !q.g.manual && q.count < TM_SEAM && tp_pos_(&q.g).state == LNV_MEDIA_PLAYER_PLAYING &&
                            tq_wants_more_(&q, rt); ++i) {
                    lnv_sleep_ns(500000ULL);
                }
                tq_render_(&q, 480u);
            }
            (void)tm_check_fade_(&q, 0u, 0u, 0u, TM_A - TM_LEN + 2048u, TM_LEN, 1u, 0u, LNV_AUDIO_FADE_LINEAR);
            LNV_CHECK_EQ_INT(q.g.ev[LNV_MEDIA_EVENT_ITEM_STARTED], 1);
            for (t = 0; t < 5000 && !q.g.manual && q.g.ev[LNV_MEDIA_EVENT_ERROR] == 0u; ++t) { /* another thread says so */
                tp_drain_(&q.g);
                lnv_sleep_ns(1000000ULL);
            }
            LNV_CHECK_EQ_INT(q.g.ev[LNV_MEDIA_EVENT_ERROR], 1); /* when it is heard */
            LNV_CHECK_EQ_INT(tp_pos_(&q.g).state, LNV_MEDIA_PLAYER_ERROR);
            LNV_CHECK_EQ_INT(tq_number_(&q, q.count - 1u, 1.0f), TQ_SILENT);
            break;
        }
        case 3: { /* the new one is heard on. What had been decoded of the old one, 0.2 to 0.4 s, is not lost */
            const TqPart_ on = { 1u, 33600, (int64_t)TM_B, 0.0f };
            tm_wait_for_next_(&q);
            LNV_CHECK_OK(lnv_media_player_play(q.g.player));
            tm_run_to_(&q, 16800u);
            LNV_CHECK_EQ_U64(tp_pos_(&q.g).item_id, 1u);
            tp_wrap_source_(q.g.src, TM_A);
            g_tp_faults_.reads_fail = true;
            tq_run_(&q, 1800);
            LNV_CHECK_EQ_U64(tm_find_(&q, 24000u, 24000u, 24000u, 0u, TM_A, 33600u, 1u, LNV_AUDIO_FADE_LINEAR), 24000u);
            (void)tq_check_(&q, TM_A, &on, 1u, true);
            tq_check_handover_(&q);
            break;
        }
        case 4: {
            LnvMediaPosition pos;
            tm_wait_for_next_(&q);
            LNV_CHECK_OK(lnv_media_player_play(q.g.player));
            tq_run_(&q, 100);
            tp_change_output_(&q.g, tp_new_output_(&q.g, LNV_AUDIO_MODE_BITPERFECT, LNV_AUDIO_FMT_S16, 48000u, 0));
            q.g.s16 = true;
            tq_run_(&q, 1000);
            lost = tq_event_(&q, LNV_MEDIA_EVENT_ITEM_FAILED, 1u);
            LNV_CHECK(lost != NULL && lost->error == LNV_ERR_UNSUPPORTED);
            pos = tp_pos_(&q.g);
            LNV_CHECK_EQ_INT(pos.state, LNV_MEDIA_PLAYER_ENDED);
            LNV_CHECK_EQ_U64(pos.item_id, 0u);
            tq_check_alone_(&q, true);
            break;
        }
        case 6: {
            LnvAudioStreamDesc sd = lnv_audio_stream_desc_default();
            LnvAudioStream other;
            LnvResult r = LNV_OK;
            int i;
            for (i = 0; i < 100 && r == LNV_OK; ++i) r = lnv_audio_stream_create(q.g.out, &sd, &other);
            LNV_CHECK_EQ_INT(r, LNV_ERR_LIMIT_EXCEEDED);
            LNV_CHECK_OK(lnv_media_player_play(q.g.player));
            for (i = 0; i < 3000 && q.g.ev[LNV_MEDIA_EVENT_ITEM_FAILED] == 0u; ++i) { /* it is opened on another thread */
                if (q.g.manual) (void)lnv_media_player_step_manual(q.g.player, 0u, UINT32_MAX);
                (void)tp_pos_(&q.g);
                tp_drain_(&q.g);
                lnv_sleep_ns(1000000ULL);
            }
            lost = tq_event_(&q, LNV_MEDIA_EVENT_ITEM_FAILED, 1u);
            LNV_CHECK(lost != NULL && lost->error == LNV_ERR_LIMIT_EXCEEDED);
            tq_run_(&q, 1100);
            (void)tq_check_(&q, 0u, &alone, 1u, true);
            tq_check_alone_(&q, true);
            break;
        }
        default: /* what was read to be quick is not lost by a seek of the current item */
            tm_wait_for_next_(&q);
            LNV_CHECK_OK(lnv_media_player_play(q.g.player));
            tq_run_(&q, 100);
            LNV_CHECK_OK(lnv_media_player_seek(q.g.player, TP_MS(50), LNV_MEDIA_SEEK_EXACT));
            tq_run_(&q, 2200);
            tm_check_later_fade_(&q, 4800u, 2638u, 2641u);
            tq_check_handover_(&q);
            break;
        }
        tq_close_(&q);
        if (lnv_test_current_failed() != failed) printf("  in case %d: %s\n", k, names[k % 7]);
    }
}

/* An output that takes 150 ms to the ear: the event comes when the new item is heard, and the position goes on with it. */
static void test_fade_on_a_late_output(void)
{
    static TqRig_ q;
    int k;
    for (k = 0; k < 2; ++k) {
        const TpItemEvent_ *started, *released;
        int64_t last = 0;
        LNV_REQUIRE(tm_open_(&q, k == 1, TP_MS(150), 0u));
        while (q.count < TM_SEAM + TM_B + 9600u) {
            LnvMediaPosition pos;
            int64_t heard = (int64_t)q.count * 1000000000LL / 48000 - TP_MS(150);
            pos = tp_pos_(&q.g);
            if (heard > (int64_t)TM_SEAM * 1000000000LL / 48000) heard -= (int64_t)TM_SEAM * 1000000000LL / 48000;
            if (heard > 0 && pos.state == LNV_MEDIA_PLAYER_PLAYING) LNV_CHECK_NEAR(pos.content_ns, heard, 1.1e7);
            if (pos.item_id == 1u) LNV_CHECK(pos.content_ns >= last);
            last = pos.item_id == 1u ? pos.content_ns : 0;
            tq_render_(&q, 480u);
        }
        (void)tm_check_fade_(&q, 0u, 0u, 0u, TM_A, TM_LEN, 1u, TM_B, LNV_AUDIO_FADE_LINEAR);
        started = tq_event_(&q, LNV_MEDIA_EVENT_ITEM_STARTED, 1u);
        released = tq_event_(&q, LNV_MEDIA_EVENT_ITEM_RELEASED, 0u);
        LNV_CHECK(started != NULL && released != NULL);
        if (started != NULL) LNV_CHECK_NEAR(started->out_ns, TP_MS(600 + 150), 2.1e7);
        /* The worker gives it back when it gets to it. */
        if (released != NULL) LNV_CHECK(released->out_ns >= TP_MS(1000 + 150) && (k == 1 || released->out_ns <= TP_MS(1000 + 180)));
        LNV_CHECK_NEAR(q.g.ended_ns, TP_MS(600 + 1500 + 150), 2.1e7);
        tq_check_handover_(&q);
        tq_close_(&q);
    }
}

/* Without an output there is nothing to fade, but the new item begins at the same place. */
static void test_overlap_without_sound(void)
{
    static TqRig_ q;
    int k;
    for (k = 0; k < 5; ++k) {
        const int failed = lnv_test_current_failed();
        const bool other = k % 2 != 0;        /* another format, and no overlap */
        const bool late = k == 4;             /* it is ready only when it should have begun long ago */
        const bool decoded = k == 1 || k == 2 || late; /* there was an output, so there are decoders */
        const int64_t seam = TP_MS(other ? 100 : 60);
        int64_t began, from, last = 0, seen = -1;
        TpDesc_ d = {0};
        LnvMediaPosition pos;
        int i;
        d.frames = 4800u; /* 100 ms */
        d.no_output = !decoded;
        d.flags = k < 2 ? LNV_MEDIA_PLAYER_MANUAL : 0u;
        LNV_REQUIRE(tq_open_(&q, &d));
        tm_add_(&q, 1u, other ? 44100u : 48000u, 2u, other ? 4410u : 4800u, false);
        if (late) lnv_atomic_store_u32(&q.mem[1].hold_at, 1u, LNV_ORDER_RELEASE);
        LNV_CHECK_OK(tm_queue_(&q, 1u, other ? 0 : TP_MS(40), LNV_AUDIO_FADE_LINEAR));
        if (decoded) {
            LnvAudioOutput *old = q.g.out;
            if (!late) tm_wait_for_next_(&q);
            LNV_CHECK_OK(lnv_media_player_set_audio_output(q.g.player, NULL, K_TP_MASTER_));
            lnv_audio_output_close(old);
            tp_listen_(&q.g, NULL);
        }
        LNV_CHECK_OK(lnv_media_player_play(q.g.player));
        began = lnv_time_now_ns();
        from = began + seam;
        for (i = 0; i < 3000 && q.g.ev[LNV_MEDIA_EVENT_ENDED] == 0u; ++i) {
            if (q.g.manual) (void)lnv_media_player_step_manual(q.g.player, 0u, UINT32_MAX);
            pos = tp_pos_(&q.g);
            if (pos.item_id == 0u) {
                LNV_CHECK(pos.content_ns >= last && pos.content_ns <= (late ? TP_MS(100) : seam) && seen < 0);
                last = pos.content_ns;
                if (late && last >= TP_MS(80) && lnv_atomic_load_u32(&q.mem[1].hold_at, LNV_ORDER_RELAXED) != 0u) {
                    from = lnv_time_now_ns();
                    lnv_atomic_store_u32(&q.mem[1].hold_at, 0u, LNV_ORDER_RELEASE);
                }
            } else if (seen < 0) {
                seen = pos.content_ns; /* not earlier than there; how much later, that is up to the machine */
                LNV_CHECK(seen <= lnv_time_now_ns() - from + TP_MS(1));
            }
            tp_drain_(&q.g);
            lnv_sleep_ns(1000000ULL);
        }
        LNV_CHECK(seen >= 0);
        LNV_CHECK(lnv_time_now_ns() - from >= TP_MS(99));
        LNV_CHECK_EQ_INT(tp_pos_(&q.g).content_ns, TP_MS(100));
        tq_check_handover_(&q);
        tq_close_(&q);
        if (lnv_test_current_failed() != failed) printf("  in case %d\n", k);
    }
}

/* While the decoder of the next item is closed and opened again, on a thread of its own, nobody else looks at it. What it was
 * opened for may be over by then: that is not an error. */
static void test_next_item_that_is_opened_again(void)
{
    static TqRig_ q;
    TpDesc_ d = {0};
    int64_t from, last;
    int i;
    d.frames = 48000u;
    LNV_REQUIRE(tq_open_(&q, &d));
    tq_add_(&q, 1u, 44100u, 22050u, false);
    LNV_CHECK_OK(tq_queue_(&q, 1u));
    LNV_CHECK_OK(lnv_media_player_play(q.g.player));
    tq_run_(&q, 100);
    tm_wait_for_next_(&q);
    lnv_atomic_store_u32(&q.mem[1].hold_at, 1u, LNV_ORDER_RELEASE);
    tp_change_output_(&q.g, tp_new_output_(&q.g, LNV_AUDIO_MODE_BITPERFECT, LNV_AUDIO_FMT_S16, 48000u, 0));
    for (i = 0; i < 5000 && lnv_atomic_load_u32(&q.mem[1].held, LNV_ORDER_ACQUIRE) == 0u; ++i) {
        (void)tp_pos_(&q.g);
        lnv_sleep_ns(1000000ULL);
    }
    LNV_CHECK(i < 5000); /* the old one is closed, and the new one is not there yet */
    LNV_CHECK_OK(lnv_media_player_set_audio_output(q.g.player, NULL, K_TP_MASTER_));
    from = last = tp_pos_(&q.g).content_ns;
    for (i = 0; i < 5000 && last < from + TP_MS(20); ++i) { /* until the clock has gone on for a while */
        const LnvMediaPosition pos = tp_pos_(&q.g);
        LNV_CHECK(pos.item_id == 0u && pos.content_ns >= last);
        last = pos.content_ns;
        lnv_sleep_ns(1000000ULL);
    }
    LNV_CHECK(i < 5000);
    lnv_atomic_store_u32(&q.mem[1].hold_at, 0u, LNV_ORDER_RELEASE);
    tp_change_output_(&q.g, tp_standard_(&q.g, 0));
    tq_run_(&q, 1700);
    LNV_CHECK(tq_event_(&q, LNV_MEDIA_EVENT_ITEM_FAILED, 1u) == NULL);
    LNV_CHECK(tq_event_(&q, LNV_MEDIA_EVENT_ITEM_STARTED, 1u) != NULL);
    tq_close_(&q);
}

/* ---- Random operations against a model that knows every sample ---- */

/* All files have 48 kHz, so that nothing is resampled. Some have one channel: they get a stream of their own, too. */
#define RM_FILES 16u
#define RM_ITEMS 256u
#define RM_RUNS  8u
#define RM_SEED  201u
#define RM_OPS   14u
#define RM_LATE  7200u /* so much time the player needs for a seam that it did not know of */

typedef struct RmFile_ {
    uint8_t        *wav;
    TpMem_          mem;
    LnvMediaSource *src;
    uint32_t        frames;
    bool            mono;
    int             uses; /* items that have not been given back */
} RmFile_;

typedef struct RmItem_ { /* its id is the index + 1 */
    uint32_t          file;
    uint32_t          a, b; /* frames of the file */
    uint32_t          overlap;
    LnvAudioFadeCurve curve;
    float             gain;
    bool              started, gone;
} RmItem_;

typedef struct RmState_ { /* the next sample to be heard */
    int      item, next;      /* -1: none */
    int      last;            /* it fades out */
    uint32_t frame, last_frame, fade_pos, fade_len;
    uint32_t from, to;        /* loop range; to = 0: none */
    bool     in, end;
} RmState_;

typedef struct Rm_ {
    TpRig_      g;
    RmFile_     file[RM_FILES];
    RmItem_     it[RM_ITEMS];
    uint32_t    items;
    RmState_    s;
    RmState_    from;      /* `s` right after the last operation */
    bool        late;      /* a fade began late: a frame more or less makes no difference that could be heard at once */
    bool        sync;      /* `s` is what is heard; else what was to be heard right after the last operation */
    uint32_t    since;     /* rendered since then */
    uint32_t    grace;     /* so long after it the sound from before may still be heard */
    uint32_t    changed;   /* since then the player knows what comes next */
    uint32_t    unheard;   /* silent for so long, though something is to come */
    uint32_t    waits;     /* blocks that waited for a thread */
    bool        gap;       /* the next round comes only when this one has been heard */
    bool        playing, ended, loop, blind; /* blind: at a rate that changes the samples */
    uint32_t    rnd, seed, op;
    const char *what;
    bool        bad;
    uint32_t    seams, fades, checked;
} Rm_;

static uint32_t rm_rand_(Rm_ *r, uint32_t n)
{
    r->rnd ^= r->rnd << 13;
    r->rnd ^= r->rnd >> 17;
    r->rnd ^= r->rnd << 5;
    return r->rnd % n;
}

static void rm_fail_(Rm_ *r, const char *why)
{
    const RmState_ *s = &r->s;
    if (r->bad) return;
    r->bad = true;
    printf("  seed %u, operation %u (%s): %s\n", r->seed, r->op, r->what, why);
    printf("    %s item %d (file %u, %u to %u) at %u, next %d, last %d at %u (%u of %u), range %u to %u, %u since\n",
           r->sync ? "the model has" : "after it", s->item + 1, r->it[s->item].file, r->it[s->item].a, r->it[s->item].b, s->frame,
           s->next + 1, s->last + 1, s->last_frame, s->fade_pos, s->fade_len, s->from, s->to, r->since);
    lnv_test_fail(__FILE__, __LINE__, "the player does not do what the model does");
}

/* The next item begins so many frames before the end of this one. */
static uint32_t rm_fade_len_(const Rm_ *r, const RmState_ *s)
{
    const RmItem_ *n = &r->it[s->next < 0 ? 0 : s->next];
    if (s->next < 0) return 0u;
    return n->overlap < (n->b - n->a) / 2u ? n->overlap : (n->b - n->a) / 2u;
}

static void rm_begin_(RmState_ *s, const Rm_ *r, uint32_t fade)
{
    if (fade > 0u) {
        s->last = s->item;
        s->last_frame = s->frame;
        s->fade_pos = 0u;
        s->fade_len = fade;
    }
    s->item = s->next;
    s->next = -1;
    s->frame = r->it[s->item].a;
    s->from = s->to = 0u;
    s->in = false;
}

/* `frame` may be the end of something. `exact`: a fade begins where it should, else that is found by its sound. */
static void rm_edge_(const Rm_ *r, RmState_ *s, bool exact)
{
    const RmItem_ *it = &r->it[s->item];
    const uint32_t len = rm_fade_len_(r, s);
    if (s->in && s->frame == it->a + s->to) {
        s->frame = it->a + s->from;
        return;
    }
    if (s->in) return;
    if (exact && len > 0u && s->last < 0 && s->frame + len == it->b) {
        rm_begin_(s, r, len);
        return;
    }
    if (s->frame < it->b) return;
    if (s->next >= 0) {
        rm_begin_(s, r, 0u);
    } else if (r->loop) {
        s->frame = it->a;
        s->in = s->to > 0u;
    } else {
        s->end = true;
    }
}

static void rm_step_(const Rm_ *r, RmState_ *s, bool exact)
{
    if (s->end) return;
    s->frame++;
    if (s->last >= 0) {
        s->last_frame++;
        if (++s->fade_pos == s->fade_len) s->last = -1;
    }
    rm_edge_(r, s, exact);
}

/* tm_sample_ names the file, and which 16384 frames of it, on the right only. With one channel they rise at different paces. */
static uint32_t rm_mono_(uint32_t file, uint32_t frame)
{
    return 1u + ((frame * (2u * file + 1u + (frame >> 14 << 5)) + file * 1021u) & 0x3fffu);
}

static double rm_sample_(const Rm_ *r, int item, uint32_t frame, uint32_t c)
{
    const RmItem_ *it = &r->it[item];
    if (r->file[it->file].mono) return (double)it->gain * (double)rm_mono_(it->file, frame) * TM_SCALE;
    return (double)it->gain * tm_sample_(it->file, frame, c);
}

static bool rm_match_(const Rm_ *r, const RmState_ *s, const float *p)
{
    uint32_t c;
    for (c = 0u; c < 2u; ++c) {
        double want = 0.0;
        if (!s->end) want = rm_sample_(r, s->item, s->frame, c);
        if (!s->end && s->last >= 0) {
            const LnvAudioFadeCurve curve = r->it[s->item].curve;
            want = want * tm_gain_(s->fade_pos, s->fade_len, curve, false) +
                   rm_sample_(r, s->last, s->last_frame, c) * tm_gain_(s->fade_pos, s->fade_len, curve, true);
        }
        if (fabs((double)p[c] - want) > 3e-7) return false;
    }
    return true;
}

/* So many frames of it. */
static bool rm_matches_(const Rm_ *r, RmState_ s, const float *p, uint32_t n, uint32_t count, bool exact)
{
    uint32_t i;
    for (i = 0u; i < count && i < n; ++i) {
        if (s.end || !rm_match_(r, &s, p + i * 2u)) return false;
        rm_step_(r, &s, exact);
    }
    return i == count;
}

/* There was not much time to get the next item ready. With a worker nobody knows how long that takes. */
static bool rm_may_be_late_(const Rm_ *r) { return !r->g.manual || r->changed < RM_LATE; }

/* What is heard is not what `s` says: a fade that begins only here, or has just begun without being noticed. */
static bool rm_late_fade_(Rm_ *r, const float *p, uint32_t n)
{
    uint32_t k;
    if (r->late && r->s.last >= 0) {
        for (k = 0u; k < 256u; ++k) {
            const uint32_t by = k / 2u + 1u;
            RmState_ t = r->s;
            if (k % 2u == 0u) {
                t.frame += by; t.fade_pos += by; t.fade_len += by;
            } else if (t.fade_pos > by) {
                t.frame -= by; t.fade_pos -= by; t.fade_len -= by;
            }
            if (!rm_matches_(r, t, p, n, n < 24u ? n : 24u, false)) continue;
            r->s = t;
            return true;
        }
        return false;
    }
    if (r->s.next < 0 || r->s.in || r->s.last >= 0 || r->it[r->s.next].overlap == 0u) return false;
    for (k = 0u; k <= 128u && r->s.frame >= k + r->it[r->s.item].a; ++k) {
        RmState_ t = r->s;
        const uint32_t len = r->it[t.item].b - (t.frame - k);
        if (len > rm_fade_len_(r, &t)) break;
        t.frame -= k;
        rm_begin_(&t, r, len);
        t.frame += k;
        t.last_frame += k;
        t.fade_pos = k;
        if (!rm_matches_(r, t, p, n, 24u, false)) continue;
        r->s = t;
        r->late = true;
        return true;
    }
    return false;
}

/* Find what is heard after an operation: on the way that the model goes from there, or somewhere in the next item, when it was
 * late for the fade. */
static bool rm_find_(Rm_ *r, const float *p, uint32_t n)
{
    const uint32_t count = n < 96u ? 24u : 96u;
    RmState_ t;
    uint32_t k, way;
    for (way = 0u; way < (r->s.last >= 0 ? 3u : 2u); ++way) {
        t = r->s;
        if (way == 2u) t.last = -1; /* the fade may be thrown away, too */
        else rm_edge_(r, &t, true);
        for (k = 0u; k <= r->since + 1500u && !t.end; ++k) {
            /* First as if there had been no gap: other places can sound the same for a while. */
            if ((way > 0u || k == r->since) && rm_matches_(r, t, p, n, count, true)) {
                r->s = t;
                r->late = t.last >= 0;
                return true;
            }
            rm_step_(r, &t, true);
        }
    }
    if (r->s.next < 0 || r->s.in) return false;
    t = r->s;
    rm_begin_(&t, r, 0u);
    for (k = 0u; k <= r->since + 480u && t.item == r->s.next; ++k) {
        if (rm_matches_(r, t, p, n, count, false)) {
            r->s = t;
            return true;
        }
        rm_step_(r, &t, false);
    }
    return false;
}

static void rm_check_(Rm_ *r, const float *p, uint32_t n)
{
    uint32_t i;
    for (i = 0u; i < n && !r->bad; ++i, ++r->since, ++r->changed) {
        const float *f = p + (size_t)i * 2u;
        const bool silent = f[0] == 0.0f && f[1] == 0.0f;
        int before;
        if (!r->playing || r->blind) continue;
        if (!r->sync) {
            if (silent || i % 24u != 0u || !rm_find_(r, f, n - i)) {
                r->late = false;
                /* The rest of a fade that began late cannot be told, and what is shorter than a ramp neither. */
                const uint32_t left = r->s.last >= 0 || r->s.in ? 0u : r->it[r->s.item].b - r->s.frame;
                if (r->since > 9600u + r->grace + (left < 28800u ? left : 0u) && !r->ended) rm_fail_(r, "nothing fits what is heard");
                continue;
            }
            r->sync = true;
        }
        before = r->s.item;
        if (rm_match_(r, &r->s, f)) {
            /* as it should be */
        } else if (r->since < r->grace) { /* it was still the sound from before the operation */
            r->s = r->from;
            r->sync = false;
            continue;
        } else if (rm_late_fade_(r, f, n - i)) {
            if (r->g.manual && r->changed >= RM_LATE + 256u) rm_fail_(r, "the fade begins late"); /* it is not seen at once */
        } else if (silent && r->s.frame == r->it[r->s.item].a && r->since > 0u && (r->gap || rm_may_be_late_(r))) {
            if (++r->unheard > 24000u && r->g.manual) rm_fail_(r, "the next item does not begin");
            continue; /* it was not ready */
        } else if (n - i < 24u && r->s.next >= 0 && rm_may_be_late_(r)) {
            r->from = r->s; /* a fade that begins too near to the end of the block to be sure */
            r->sync = false;
            r->since = 0u;
            r->grace = 0u;
            continue;
        } else {
            printf("    frame %u of %u: %f %f\n", i, n, (double)f[0] * 32768.0, (double)f[1] * 32768.0);
            rm_fail_(r, "a wrong sample");
            return;
        }
        r->unheard = 0u;
        r->checked++;
        {
            const bool fading = r->s.last >= 0;
            const int now = r->s.item;
            rm_step_(r, &r->s, !rm_may_be_late_(r));
            if (r->s.item != now) r->late = false;
            if (r->s.frame > r->it[r->s.item].a && !silent && r->s.frame < r->it[r->s.item].a + 48u) r->gap = false;
            if (r->s.item != before) r->seams++;
            if (r->s.item != before && r->s.last >= 0) r->fades++;
            if (fading && r->s.last < 0) r->changed = 0u; /* the item behind this one is opened only now */
        }
    }
}

static void rm_free_(Rm_ *r, uint32_t i)
{
    RmFile_ *f = &r->file[i];
    if (f->src == NULL) return;
    lnv_media_source_destroy(f->src);
    memset(f->wav, 0x55, f->mem.size);
    free(f->wav);
    f->src = NULL;
    f->uses = 0;
}

/* A source is destroyed as soon as its last item has been given back. */
static void rm_drain_(Rm_ *r)
{
    LnvMediaPlayerEvent ev;
    while (lnv_media_player_poll_event(r->g.player, &ev)) {
        RmItem_ *it = &r->it[ev.item_id > 0u && ev.item_id <= r->items ? ev.item_id - 1u : 0u];
        if (ev.type == LNV_MEDIA_EVENT_ERROR) rm_fail_(r, "ERROR");
        if (ev.type == LNV_MEDIA_EVENT_ENDED) r->ended = true;
        if (ev.type < LNV_MEDIA_EVENT_ITEM_STARTED || ev.type > LNV_MEDIA_EVENT_ITEM_FAILED) continue;
        if (ev.item_id == 0u || ev.item_id > r->items || it->gone) {
            rm_fail_(r, "an event of an item that is not there");
        } else if (ev.type == LNV_MEDIA_EVENT_ITEM_STARTED) {
            if (it->started) rm_fail_(r, "ITEM_STARTED twice");
            it->started = true;
        } else if (ev.type == LNV_MEDIA_EVENT_ITEM_FAILED) {
            rm_fail_(r, "ITEM_FAILED");
        } else {
            if (r->sync && !r->blind && ((int)ev.item_id - 1 == r->s.item || (int)ev.item_id - 1 == r->s.last)) {
                rm_fail_(r, "ITEM_RELEASED while it is heard");
            }
            it->gone = true;
            if (--r->file[it->file].uses == 0) rm_free_(r, it->file);
        }
    }
}

static void rm_render_(Rm_ *r, uint32_t n)
{
    static TqRig_ q; /* for tq_settle_ */
    LnvMediaPosition p;
    uint32_t i;
    if (r->g.manual) {
        (void)lnv_media_player_step_manual(r->g.player, 0u, UINT32_MAX);
    } else {
        q.g = r->g;
        q.hungry = false;
        tq_settle_(&q);
    }
    LNV_CHECK_OK(lnv_audio_output_render_offline(r->g.out, r->g.block, n));
    for (i = n * 2u; r->g.s16 && i-- > 0u;) {
        int16_t v;
        memcpy(&v, (const uint8_t *)r->g.block + (size_t)i * 2u, 2u);
        r->g.block[i] = (float)v / 32768.0f;
    }
    for (i = 0u; i < n * 2u && r->g.block[i] == 0.0f; ++i) {}
    if (!r->g.manual && r->playing && !r->ended && i == n * 2u) { /* a thread is not done: this waits for it, and not for frames */
        lnv_sleep_ns(1000000ULL);
        if (++r->waits > 5000u) rm_fail_(r, "nothing is heard any more");
        if (r->sync) rm_check_(r, r->g.block, n);
    } else {
        r->waits = 0u;
        rm_check_(r, r->g.block, n);
    }
    p = tp_pos_(&r->g);
    rm_drain_(r);
    if (r->bad || r->blind || !r->playing || !r->sync || r->unheard > 0u) return;
    if (r->s.end) {
        if (r->since > 4800u && r->changed > 4800u && !r->ended) rm_fail_(r, "no ENDED");
        return;
    }
    if (r->ended) rm_fail_(r, "ENDED too early");
    if ((int)p.item_id - 1 == r->s.item) {
        const RmItem_ *it = &r->it[r->s.item];
        const int64_t want = (int64_t)(r->s.frame - it->a) * 1000000000LL / 48000;
        const int64_t round = r->s.in ? r->s.to - r->s.from : it->b - it->a, off = llabs(p.content_ns - want);
        if (off > (r->late ? 1000000 : 45000) && llabs(off - round * 1000000000LL / 48000) > 45000) {
            printf("    %.3f ms, not %.3f\n", (double)p.content_ns / 1e6, (double)want / 1e6);
            rm_fail_(r, "the position is not where the sound is");
        }
        if (p.duration_ns != (int64_t)(it->b - it->a) * 1000000000LL / 48000) rm_fail_(r, "the duration");
        if (r->s.item != 0 && it->overlap != UINT32_MAX && !it->started) rm_fail_(r, "no ITEM_STARTED");
    } else if (r->s.frame > r->it[r->s.item].a + 2u && ((int)p.item_id - 1 != r->s.next || p.content_ns > TP_MS(2))) {
        printf("    item %d at %.3f ms\n", (int)p.item_id, (double)p.content_ns / 1e6);
        rm_fail_(r, "the position names a wrong item");
    }
}

/* What is heard from now on begins at the position of the player. */
static void rm_go_from_(Rm_ *r, bool same_place)
{
    const LnvMediaPosition p = tp_pos_(&r->g);
    RmState_ *s = &r->s;
    const int id = (int)p.item_id - 1;
    uint32_t frame;
    if (s->next >= 0 && id == s->next) {
        rm_begin_(s, r, 0u);
    } else if (id != s->item) { /* exactly at the seam: the player is a nanosecond in front of it */
        if (id < 0 || id >= (int)r->items || s->next >= 0 || s->frame != r->it[s->item].a) {
            printf("    item %d\n", id + 1);
            rm_fail_(r, "the position is in a wrong item");
            return;
        }
        s->next = s->item;
        s->item = id;
    }
    frame = r->it[s->item].a + (uint32_t)((double)p.content_ns * 48000.0 / 1e9 + 0.5);
    if (same_place && r->sync && !r->blind && !s->end && !s->in && frame + 48u < s->frame) rm_fail_(r, "it went back");
    if (same_place && r->sync && !r->blind && !s->end && !s->in && frame > s->frame + 48u) rm_fail_(r, "it went on");
    s->frame = frame;
    s->last = -1;
    s->end = false;
    s->in = s->to > 0u && p.content_ns < (int64_t)s->to * 1000000000LL / 48000;
    rm_edge_(r, s, false);
    r->from = *s;
    r->sync = false;
    r->since = r->changed = r->unheard = 0u;
    r->grace = 2400u;
    if (p.state == LNV_MEDIA_PLAYER_ENDED) return;
    r->ended = false;
}

/* A file, or a part of it, or the part of the same file that comes next. */
static uint32_t rm_new_item_(Rm_ *r, LnvMediaPlayerItemDesc *d, bool on)
{
    RmItem_ *it = &r->it[r->items];
    const RmItem_ *cur = &r->it[r->s.item];
    uint32_t i = cur->file, n;
    memset(it, 0, sizeof(*it));
    if (on && cur->b + 9600u <= r->file[i].frames) {
        it->a = cur->b;
        it->b = cur->b + 9600u;
    } else {
        RmFile_ *f;
        for (i = 0u; i < RM_FILES && r->file[i].src != NULL; ++i) {}
        LNV_CHECK(i < RM_FILES);
        f = &r->file[i];
        f->frames = 96u * (rm_rand_(r, 6u) == 0u ? 5u + rm_rand_(r, 95u) : 300u + rm_rand_(r, 400u));
        f->mono = rm_rand_(r, 4u) == 0u;
        f->wav = tm_wav_(i, 48000u, f->mono ? 1u : 2u, f->frames, &f->mem.size);
        LNV_CHECK(f->wav != NULL);
        for (n = 0u; f->mono && f->wav != NULL && n < f->frames; ++n) {
            const uint32_t v = rm_mono_(i, n);
            f->wav[44u + n * 2u] = (uint8_t)v;
            f->wav[45u + n * 2u] = (uint8_t)(v >> 8);
        }
        memset(&f->mem.pos, 0, sizeof(f->mem.pos));
        f->mem.data = f->wav;
        f->src = tq_source_(r->g.ctx, &f->mem, false);
        it->b = f->frames;
        if (f->frames > 38400u && rm_rand_(r, 4u) == 0u) {
            it->a = 9600u;
            it->b = f->frames - 9600u;
        }
        it->overlap = rm_rand_(r, 5u) < 3u ? 48u * (1u + rm_rand_(r, 300u)) : 0u;
    }
    it->file = i;
    it->curve = rm_rand_(r, 2u) == 0u ? LNV_AUDIO_FADE_LINEAR : LNV_AUDIO_FADE_EQUAL_POWER;
    it->gain = rm_rand_(r, 4u) == 0u ? 0.5f : 1.0f;
    *d = tq_desc_(r->items + 1u, (int64_t)it->a * 1000000000LL / 48000,
                  it->b == r->file[i].frames ? 0 : (int64_t)it->b * 1000000000LL / 48000);
    d->gain = it->gain;
    d->overlap_ns = (int64_t)it->overlap * 1000000000LL / 48000;
    d->curve = it->curve;
    r->file[i].uses++;
    return r->items++;
}

static void rm_open_(Rm_ *r)
{
    LnvMediaPlayerItemDesc d;
    uint32_t i, n;
    lnv_media_player_close(r->g.player); /* everything is free at once, whatever is running */
    for (i = 0u; i < r->items; ++i) r->it[i].gone = true;
    for (i = 0u; i < RM_FILES; ++i) rm_free_(r, i);
    n = rm_new_item_(r, &d, false);
    r->it[n].overlap = UINT32_MAX; /* it does not follow another one */
    LNV_CHECK_OK(lnv_media_player_open_item(r->g.player, r->file[r->it[n].file].src, &d));
    LNV_CHECK_OK(lnv_media_player_play(r->g.player));
    memset(&r->s, 0, sizeof(r->s));
    r->s.item = (int)n;
    r->s.next = r->s.last = -1;
    r->s.frame = r->it[n].a;
    r->from = r->s;
    r->grace = 2400u;
    r->playing = true;
    r->ended = r->sync = false;
    r->since = r->changed = r->unheard = 0u;
}

/* The item, and what follows it, is so near to its end that its last sound can be on its way. */
static bool rm_near_the_end_(const Rm_ *r)
{
    return !r->sync || r->s.end || r->it[r->s.item].b - r->s.frame <= 24000u + rm_fade_len_(r, &r->s) || r->s.to > 0u;
}

static void rm_operation_(Rm_ *r)
{
    static const char *const names[16] = { "queue_next", "queue_next", "queue_next", "queue_next", "clear_next", "seek", "seek", "seek",
                                           "pause", "loop range", "another output", "device lost", "stop", "1.5x", "open", "nothing" };
    LnvMediaPlayer *pl = r->g.player;
    const uint32_t k = rm_rand_(r, 16u);
    LnvMediaPlayerItemDesc d;
    LnvResult q;
    uint32_t i, n;
    r->op++;
    r->what = names[k];
    if (r->ended) {
        r->what = "play or open after the end";
        if (rm_rand_(r, 2u) == 0u) {
            rm_open_(r);
        } else {
            LNV_CHECK_OK(lnv_media_player_play(pl));
            r->s.end = false;
            r->s.from = r->s.to = 0u;
            LNV_CHECK_OK(lnv_media_player_set_loop_range(pl, 0, 0));
            rm_go_from_(r, false);
        }
        return;
    }
    switch (k) {
    case 0: case 1: case 2: case 3:
        for (i = n = 0u; i < r->items; ++i) n += r->it[i].gone ? 0u : 1u;
        if (r->s.next >= 0 || n > 4u) return;
        n = rm_new_item_(r, &d, rm_rand_(r, 4u) == 0u);
        q = lnv_media_player_queue_next(pl, r->file[r->it[n].file].src, &d);
        if (q != LNV_OK) {
            r->it[n].gone = true;
            if (--r->file[r->it[n].file].uses == 0) rm_free_(r, r->it[n].file);
            if (q != LNV_ERR_PRECONDITION || !rm_near_the_end_(r)) {
                printf("    %d\n", (int)q);
                rm_fail_(r, "queue_next is refused");
            }
            return;
        }
        r->s.next = r->from.next = (int)n;
        r->changed = 0u;
        if (r->loop) { /* a round that is there already is thrown away */
            const int last = r->s.last;
            const RmState_ was = r->s;
            rm_go_from_(r, true);
            if (last >= 0 && r->s.item == was.item) r->s = r->from = was;
        }
        return;
    case 4:
        q = lnv_media_player_clear_next(pl);
        if (q == LNV_OK && r->s.next < 0) rm_fail_(r, "there was nothing to clear");
        if (q == LNV_OK) {
            r->s.next = r->from.next = -1;
            r->gap = r->loop;
        }
        else if (q != LNV_ERR_PRECONDITION || (r->s.next >= 0 && !rm_near_the_end_(r))) rm_fail_(r, "clear_next is refused");
        return;
    case 5: case 6: case 7: {
        const LnvMediaPosition p = tp_pos_(&r->g);
        const uint32_t dur = (uint32_t)(p.duration_ns * 48 / 1000000), last = dur < 33600u ? dur : 33600u;
        n = rm_rand_(r, 3u) != 0u ? dur - rm_rand_(r, last) : rm_rand_(r, dur);
        if (n == dur) n--;
        LNV_CHECK_OK(lnv_media_player_seek(pl, (int64_t)n * 1000000000LL / 48000, LNV_MEDIA_SEEK_EXACT));
        rm_go_from_(r, false);
        return;
    }
    case 8:
        LNV_CHECK_OK(lnv_media_player_pause(pl));
        r->playing = false;
        for (i = rm_rand_(r, 5u); i > 0u; --i) rm_render_(r, 480u);
        LNV_CHECK_OK(lnv_media_player_play(pl));
        r->playing = true;
        /* It goes on in the middle of a fade, and is found by that. */
        if (r->sync) {
            r->since = 0u;
            r->grace = 2400u;
            r->from = r->s;
        }
        r->sync = false;
        return;
    case 9: {
        const RmState_ was = r->s;
        n = r->it[r->s.item].b - r->it[r->s.item].a;
        if (r->s.to > 0u || n < 9600u || tp_pos_(&r->g).item_id != (uint64_t)r->s.item + 1u) {
            LNV_CHECK_OK(lnv_media_player_set_loop_range(pl, 0, 0));
            r->s.from = r->s.to = 0u;
        } else {
            r->s.from = rm_rand_(r, n - 4800u);
            r->s.to = r->s.from + 4800u + rm_rand_(r, n - 4800u - r->s.from);
            LNV_CHECK_OK(lnv_media_player_set_loop_range(pl, (int64_t)r->s.from * 1000000000LL / 48000,
                                                         (int64_t)r->s.to * 1000000000LL / 48000));
        }
        r->sync = false; /* a round may be thrown away */
        rm_go_from_(r, false);
        if (was.last >= 0 && r->s.item == was.item) { /* a fade goes on */
            r->s.last = was.last;
            r->s.last_frame = was.last_frame + r->s.frame - was.frame;
            r->s.fade_pos = was.fade_pos + r->s.frame - was.frame;
            r->from = r->s;
        }
        return;
    }
    case 10: {
        const bool bitperfect = rm_rand_(r, 3u) == 0u;
        LnvAudioOutput *old = r->g.out, *out = tp_new_output_(&r->g, bitperfect ? LNV_AUDIO_MODE_BITPERFECT : LNV_AUDIO_MODE_STANDARD,
                                                              bitperfect ? LNV_AUDIO_FMT_S16 : LNV_AUDIO_FMT_F32, 48000u, 0);
        if (bitperfect && r->s.next >= 0) { /* it may not fit */
            lnv_audio_output_close(out);
            return;
        }
        q = lnv_media_player_set_audio_output(pl, out, K_TP_MASTER_);
        if (q != LNV_OK) {
            lnv_audio_output_close(out);
            if (!bitperfect || q != LNV_ERR_PRECONDITION) rm_fail_(r, "set_audio_output");
            return;
        }
        tp_listen_(&r->g, out);
        r->g.s16 = bitperfect;
        lnv_audio_output_close(old);
        if (bitperfect) { /* only one item plays here */
            rm_go_from_(r, true);
            for (i = 0u; i < 20u && !r->bad; ++i) rm_render_(r, 480u);
            old = r->g.out;
            out = tp_new_output_(&r->g, LNV_AUDIO_MODE_STANDARD, LNV_AUDIO_FMT_F32, 48000u, 0);
            LNV_CHECK_OK(lnv_media_player_set_audio_output(pl, out, K_TP_MASTER_));
            tp_listen_(&r->g, out);
            r->g.s16 = false;
            lnv_audio_output_close(old);
            if (r->ended) return;
        }
        rm_go_from_(r, true);
        return;
    }
    case 11:
        LNV_CHECK_OK(lnv_media_player_on_device_lost(pl));
        LNV_CHECK_OK(lnv_media_player_on_device_restored(pl));
        rm_go_from_(r, true);
        return;
    case 12:
        LNV_CHECK_OK(lnv_media_player_stop(pl));
        LNV_CHECK_OK(lnv_media_player_play(pl));
        rm_go_from_(r, false);
        if (r->s.frame != r->it[r->s.item].a) rm_fail_(r, "stop is not at the start");
        return;
    case 13:
        r->blind = true;
        LNV_CHECK_OK(lnv_media_player_set_rate(pl, 1.5f));
        for (i = rm_rand_(r, 20u); i > 0u && !r->ended; --i) rm_render_(r, 480u);
        LNV_CHECK_OK(lnv_media_player_set_rate(pl, 1.0f));
        /* The sound of the stretcher is heard until a fade is over. */
        for (i = 0u; i < 32u && !r->ended; ++i) rm_render_(r, 480u);
        rm_go_from_(r, false);
        r->grace = 19200u; /* the stretcher goes when a fade is over, and that takes a moment */
        r->s.end = r->ended;
        r->blind = false;
        return;
    case 14:
        if (rm_rand_(r, 3u) == 0u) rm_open_(r);
        return;
    default:
        return;
    }
}

static bool rm_run_(uint32_t seed, uint32_t ops, LnvMediaPlayerFlags flags, uint32_t *io_seams, uint32_t *io_fades, uint32_t *io_checked)
{
    static Rm_ rm;
    Rm_ *r = &rm;
    TpDesc_ d = {0};
    uint32_t i;
    memset(r, 0, sizeof(*r));
    r->seed = seed;
    r->rnd = seed * 2654435761u + 1u;
    r->loop = (flags & LNV_MEDIA_PLAYER_LOOP) != 0u;
    r->what = "start";
    d.frames = 100u;
    d.flags = flags;
    if (!tp_open_(&r->g, &d)) return false;
    rm_open_(r);
    while (r->op < ops && !r->bad && r->items + 2u < RM_ITEMS) {
        uint32_t left = rm_rand_(r, 4u) == 0u ? 0u : rm_rand_(r, 14400u);
        while (left > 0u && !r->bad && !r->ended) {
            const uint32_t block = 24u + rm_rand_(r, 936u);
            rm_render_(r, block);
            left -= left < block ? left : block;
        }
        if (!r->bad) rm_operation_(r);
        rm_drain_(r);
    }
    r->what = "to the end"; /* everything that waits is heard, and all but the last one is given back */
    LNV_CHECK_OK(lnv_media_player_set_loop_range(r->g.player, 0, 0));
    r->s.from = r->s.to = 0u;
    if (!r->ended && !r->bad) rm_go_from_(r, false);
    for (i = 0u; i < 8000u && !r->ended && !r->bad && !(r->loop && i > 100u); ++i) rm_render_(r, 480u);
    if (!r->loop && !r->ended) rm_fail_(r, "no ENDED");
    for (i = 0u; i < 3000u && !r->bad && !r->loop; ++i) {
        uint32_t k, open = 0u;
        if (r->g.manual) (void)lnv_media_player_step_manual(r->g.player, 0u, UINT32_MAX);
        (void)tp_pos_(&r->g);
        rm_drain_(r);
        for (k = 0u; k < r->items; ++k) open += r->it[k].gone ? 0u : 1u;
        if (open <= 1u) break;
        if (i == 2999u) rm_fail_(r, "an item was not given back");
        lnv_sleep_ns(1000000ULL);
    }
    *io_seams += r->seams;
    *io_fades += r->fades;
    *io_checked += r->checked;
    lnv_media_player_destroy(r->g.player);
    r->g.player = NULL;
    for (i = 0u; i < RM_FILES; ++i) rm_free_(r, i);
    tp_close_(&r->g);
    return !r->bad;
}

/* The user goes to the end of an item, and the next one waits on a stream of its own: that one begins now. The one that is
 * over has nothing to write into its stream, and the stream has to end all the same. */
static void test_seek_to_the_end_before_another_stream(void)
{
    static TqRig_ q;
    int k;
    for (k = 0; k < 8; ++k) {
        const int failed = lnv_test_current_failed();
        const bool fade = k % 2 != 0, worker = k % 4 >= 2, change = k >= 4;
        TpDesc_ d = {0};
        int i;
        d.frames = 48000u;
        d.flags = worker ? 0u : LNV_MEDIA_PLAYER_MANUAL;
        LNV_REQUIRE(tq_open_(&q, &d));
        tq_add_(&q, 1u, fade ? 48000u : 44100u, 48000u, false);
        LNV_CHECK_OK(tm_queue_(&q, 1u, fade ? TP_MS(200) : 0, LNV_AUDIO_FADE_LINEAR));
        LNV_CHECK_OK(lnv_media_player_play(q.g.player));
        tm_wait_for_next_(&q);
        tq_run_(&q, 100);
        LNV_CHECK_OK(lnv_media_player_seek(q.g.player, TP_MS(1000), LNV_MEDIA_SEEK_EXACT));
        for (i = 0; i < 5; ++i) { /* calls without a block of sound between them */
            if (worker) lnv_sleep_ns(4000000ULL);
            tp_drain_(&q.g);
            (void)tp_pos_(&q.g);
        }
        if (change) tp_change_output_(&q.g, tp_standard_(&q.g, 0));
        q.hungry = true; /* the first item has nothing for its stream */
        for (i = 0; i < 1000 && tp_pos_(&q.g).item_id != 1u; ++i) {
            tq_run_(&q, 10);
            if (worker) lnv_sleep_ns(1000000ULL);
        }
        LNV_CHECK_EQ_U64(tp_pos_(&q.g).item_id, 1u);
        LNV_CHECK_EQ_INT(q.g.ev[LNV_MEDIA_EVENT_ITEM_STARTED], 1);
        LNV_CHECK_EQ_INT(q.g.ev[LNV_MEDIA_EVENT_ITEM_FAILED], 0);
        q.hungry = false;
        tq_run_(&q, 1200);
        LNV_CHECK_EQ_INT(q.g.ev[LNV_MEDIA_EVENT_ENDED], 1);
        tq_wait_released_(&q, 1u);
        tq_close_(&q);
        if (lnv_test_current_failed() != failed) printf("  in case %d\n", k);
    }
}

/* A file without a single sample is over at its start, although the device has played nothing yet that a clock could go by. */
static void test_file_without_a_sample(void)
{
    static TqRig_ q;
    int k;
    for (k = 0; k < 4; ++k) {
        TpDesc_ d = {0};
        int i;
        d.frames = 480u;
        d.flags = k % 2 == 0 ? LNV_MEDIA_PLAYER_MANUAL : 0u;
        LNV_REQUIRE(tq_open_(&q, &d));
        tq_add_(&q, 1u, 48000u, 0u, false);
        tq_add_(&q, 2u, 48000u, 0u, false);
        LNV_CHECK_OK(lnv_media_player_open(q.g.player, q.src[1]));
        if (k >= 2) LNV_CHECK_OK(tq_queue_(&q, 2u)); /* and another one behind it */
        LNV_CHECK_OK(lnv_media_player_play(q.g.player));
        q.hungry = true;
        for (i = 0; i < 1000 && q.g.ev[LNV_MEDIA_EVENT_ENDED] == 0u; ++i) {
            if (!q.g.manual) lnv_sleep_ns(1000000ULL);
            tp_drain_(&q.g);
            LNV_CHECK(tp_pos_(&q.g).content_ns < TP_MS(1000));
            tq_run_(&q, 10);
        }
        LNV_CHECK_EQ_INT(q.g.ev[LNV_MEDIA_EVENT_ENDED], 1);
        LNV_CHECK(tp_pos_(&q.g).content_ns < TP_MS(1000));
        tq_close_(&q);
    }
}

/* The owner was away while the item ended, and the first thing he does is to change the output. The next item, which got ready
 * at the last moment, has no stream yet. */
static void test_output_change_between_two_streams(void)
{
    static TqRig_ q;
    TpDesc_ d = {0};
    int i;
    d.frames = 48000u;
    LNV_REQUIRE(tq_open_(&q, &d));
    tq_add_(&q, 1u, 44100u, 44100u, false);
    lnv_atomic_store_u32(&q.mem[1].hold_at, 1u, LNV_ORDER_RELEASE);
    LNV_CHECK_OK(tq_queue_(&q, 1u));
    LNV_CHECK_OK(lnv_media_player_play(q.g.player));
    q.last = 48000u; /* nothing is written behind that before the next item is there */
    tq_run_(&q, 900);
    lnv_atomic_store_u32(&q.mem[1].hold_at, 0u, LNV_ORDER_RELEASE);
    for (i = 0; i < 5000 && lnv_atomic_load_u64(&tq_rt_(&q, 0u)->eos_write_pos, LNV_ORDER_ACQUIRE) == UINT64_MAX; ++i) lnv_sleep_ns(1000000ULL);
    LNV_CHECK(i < 5000);
    for (i = 0; i < 20; ++i) LNV_CHECK_OK(lnv_audio_output_render_offline(q.g.out, q.g.block, 480u));
    tp_change_output_(&q.g, tp_standard_(&q.g, 0));
    q.last = 0u;
    q.hungry = true;
    for (i = 0; i < 1000 && q.g.ev[LNV_MEDIA_EVENT_ENDED] == 0u; ++i) {
        tq_run_(&q, 10);
        lnv_sleep_ns(1000000ULL);
    }
    LNV_CHECK_EQ_INT(q.g.ev[LNV_MEDIA_EVENT_ITEM_STARTED], 1);
    LNV_CHECK_EQ_INT(q.g.ev[LNV_MEDIA_EVENT_ENDED], 1);
    tq_close_(&q);
}

/* The next item is over before the one before has faded out, and its header could not tell. The one before is given back all
 * the same, at the end, or before a third one can come. */
static void test_next_shorter_than_its_fade(void)
{
    static const uint32_t frames[3] = { 480u, 9600u, 18000u }; /* the last one lasts long enough to queue another one */
    static TqRig_ q;
    int k;
    for (k = 0; k < 6; ++k) {
        const int failed = lnv_test_current_failed();
        const bool third = k % 3 == 2;
        TpDesc_ d = {0};
        int i;
        d.frames = 48000u;
        d.flags = k < 3 ? LNV_MEDIA_PLAYER_MANUAL : 0u;
        LNV_REQUIRE(tq_open_(&q, &d));
        tq_add_(&q, 1u, 48000u, frames[k % 3], false);
        q.src[1]->track.duration_ns = 0; /* a stream that does not say how long it is */
        q.src[1]->track.total_frames = 0u;
        tq_add_(&q, 2u, 48000u, 9600u, false);
        LNV_CHECK_OK(tm_queue_(&q, 1u, TP_MS(400), LNV_AUDIO_FADE_LINEAR));
        LNV_CHECK_OK(lnv_media_player_play(q.g.player));
        tm_wait_for_next_(&q);
        for (i = 0; i < 1000 && tq_event_(&q, LNV_MEDIA_EVENT_ITEM_STARTED, 1u) == NULL; ++i) tq_run_(&q, 10);
        if (third) LNV_CHECK_OK(tq_queue_(&q, 2u));
        q.hungry = true;
        for (i = 0; i < 1000 && q.g.ev[LNV_MEDIA_EVENT_ENDED] == 0u; ++i) {
            tq_run_(&q, 10);
            if (!q.g.manual) lnv_sleep_ns(1000000ULL);
        }
        LNV_CHECK_EQ_INT(q.g.ev[LNV_MEDIA_EVENT_ENDED], 1);
        LNV_CHECK_EQ_INT(q.g.ev[LNV_MEDIA_EVENT_ITEM_STARTED], third ? 2 : 1);
        tq_run_(&q, 50);
        tq_wait_released_(&q, third ? 2u : 1u);
        tq_close_(&q);
        if (lnv_test_current_failed() != failed) printf("  in case %d\n", k);
    }
}

/* Without an output the next item begins while the worker still reads the one before. How far the clock was on that line says
 * nothing about the new one: a source that cannot seek would be far ahead when the sound comes back. */
static void test_next_begins_without_sound_during_a_read(void)
{
    static TqRig_ q;
    TpDesc_ d = {0};
    LnvMediaPosition pos;
    int64_t reached_ns;
    int i;
    d.frames = 96000u;
    LNV_REQUIRE(tq_open_(&q, &d));
    tq_add_(&q, 1u, 44100u, 44100u * 8u, true);
    LNV_CHECK_OK(tq_queue_(&q, 1u));
    LNV_CHECK_OK(lnv_media_player_play(q.g.player));
    tm_wait_for_next_(&q);
    tq_run_(&q, 1500); /* the stream holds a third of a second, so there is still something to read */
    LNV_CHECK_OK(lnv_media_player_set_audio_output(q.g.player, NULL, K_TP_MASTER_));
    lnv_atomic_store_u32(&q.g.mem.hold_at, 1u, LNV_ORDER_RELEASE);
    tq_wait_held_(&q.g.mem);
    for (i = 0; i < 5000 && tp_pos_(&q.g).item_id != 1u; ++i) lnv_sleep_ns(1000000ULL);
    LNV_CHECK_EQ_U64(tp_pos_(&q.g).item_id, 1u);
    lnv_atomic_store_u32(&q.g.mem.hold_at, 0u, LNV_ORDER_RELEASE);
    for (i = 0; i < 5000 && tp_pos_(&q.g).content_ns < TP_MS(100); ++i) lnv_sleep_ns(1000000ULL);
    lnv_sleep_ns(20000000ULL);
    reached_ns = (int64_t)(lnv_atomic_load_u32(&q.mem[1].reached, LNV_ORDER_ACQUIRE) / 4u) * 1000000000LL / 44100;
    pos = tp_pos_(&q.g);
    LNV_CHECK_EQ_U64(pos.item_id, 1u);
    if (reached_ns - pos.content_ns > TP_MS(1000)) printf("  at %.3f s it has read %.3f s\n", (double)pos.content_ns / 1e9, (double)reached_ns / 1e9);
    LNV_CHECK(reached_ns - pos.content_ns <= TP_MS(1000));
    tq_close_(&q);
}

/* Calls on the owner's thread while the worker leaves a fade, or the next item fails on its thread. For ThreadSanitizer. */
static void test_calls_while_items_go(void)
{
    static TqRig_ q;
    int k, i;
    for (k = 0; k < 4; ++k) {
        LNV_REQUIRE(tm_open_(&q, true, 0, 0u));
        tm_run_to_(&q, TM_SEAM + 4800u + (uint32_t)k * 480u);
        LNV_CHECK_OK(lnv_media_player_seek(q.g.player, TP_MS(300), LNV_MEDIA_SEEK_EXACT));
        for (i = 0; i < 300; ++i) {
            LNV_CHECK_OK(lnv_media_player_pause(q.g.player));
            LNV_CHECK_OK(lnv_media_player_play(q.g.player));
        }
        tq_close_(&q);
    }
    for (k = 0; k < 4; ++k) {
        TpDesc_ d = {0};
        LnvAudioOutput *refused;
        d.frames = 48000u;
        LNV_REQUIRE(tq_open_(&q, &d));
        tq_add_(&q, 1u, 48000u, 48000u, false);
        q.mem[1].fail_in = 1u; /* it does not open */
        refused = tp_new_output_(&q.g, LNV_AUDIO_MODE_BITPERFECT, LNV_AUDIO_FMT_S16, 48000u, 0);
        LNV_CHECK_OK(lnv_media_player_play(q.g.player));
        LNV_CHECK_OK(tm_queue_(&q, 1u, TP_MS(100), LNV_AUDIO_FADE_LINEAR));
        for (i = 0; i < 5000 && tq_event_(&q, LNV_MEDIA_EVENT_ITEM_FAILED, 1u) == NULL; ++i) {
            if (lnv_media_player_set_audio_output(q.g.player, refused, K_TP_MASTER_) == LNV_OK) break; /* it is gone */
            LNV_CHECK_OK(lnv_media_player_set_subtitle_track(q.g.player, NULL));
            (void)lnv_media_player_select_audio_track(q.g.player, UINT32_MAX - 1u);
            tp_drain_(&q.g);
        }
        LNV_CHECK_OK(lnv_media_player_set_audio_output(q.g.player, NULL, K_TP_MASTER_));
        lnv_audio_output_close(refused);
        tq_close_(&q);
    }
}

/* The slider is dragged to the end and back again, in a file whose length is an estimate. From the call of seek() on the
 * position is the target, also while the worker finds that there is no sound at the end. */
static void test_drag_from_the_end(void)
{
    static TqRig_ q;
    TpDesc_ d = {0};
    int k, i;
    d.frames = 480u;
    LNV_REQUIRE(tq_open_(&q, &d));
    tq_add_(&q, 1u, 48000u, 48000u, false);
    q.src[1]->track.duration_ns = TP_MS(10000);
    q.src[1]->track.total_frames = 480000u;
    LNV_CHECK_OK(lnv_media_player_open(q.g.player, q.src[1]));
    LNV_CHECK_OK(lnv_media_player_play(q.g.player));
    q.hungry = true;
    for (k = 0; k < 10; ++k) {
        lnv_sleep_ns(60000000ULL); /* the next SCRUB runs at once, and the one behind it has to wait for 50 ms */
        LNV_CHECK_OK(lnv_media_player_seek(q.g.player, TP_MS(5000), LNV_MEDIA_SEEK_SCRUB));
        lnv_sleep_ns(10000000ULL);
        LNV_CHECK_OK(lnv_media_player_seek(q.g.player, TP_MS(300), LNV_MEDIA_SEEK_SCRUB));
        for (i = 0; i < 40; ++i) {
            LNV_CHECK(tp_pos_(&q.g).content_ns < TP_MS(5000));
            LNV_CHECK_OK(lnv_audio_output_render_offline(q.g.out, q.g.block, 24u)); /* it throws away what the stream held */
            lnv_sleep_ns(500000ULL);
        }
    }
    tq_close_(&q);
}

static void test_random_operations(void)
{
    static const LnvMediaPlayerFlags flags[4] = { LNV_MEDIA_PLAYER_MANUAL, 0u, LNV_MEDIA_PLAYER_MANUAL | LNV_MEDIA_PLAYER_LOOP,
                                                  LNV_MEDIA_PLAYER_LOOP };
    uint32_t seams = 0u, fades = 0u, checked = 0u, i;
    for (i = 0u; i < RM_RUNS; ++i) (void)rm_run_(RM_SEED + i, RM_OPS, flags[i % 4u], &seams, &fades, &checked);
    LNV_CHECK(seams >= 6u && fades >= 4u && checked > 48000u * 10u); /* else it tests little */
}

/* A queued item that fails after writing partial frames must mark its stream EOS so Stretch/resampler
 * tails flush and the error is reported on time, and replacing it before the seam must still work (KI-1243). */
static void test_queue_next_error_with_dsp_flushes(void)
{
    static TqRig_ q;
    int k;
    for (k = 0; k < 4; ++k) {
        const int failed = lnv_test_current_failed();
        const bool other_line = (k == 1 || k == 2);
        const bool replace = (k == 2 || k == 3);
        TpDesc_ d = {0};
        LnvMediaPlayerItemDesc id;
        int t;

        d.frames = k == 2 ? 96000u : 48000u;
        d.flags = LNV_MEDIA_PLAYER_MANUAL;
        LNV_REQUIRE(tq_open_(&q, &d));
        tq_add_(&q, 1u, 48000u, 48000u, false);
        if (replace) tq_add_(&q, 2u, 48000u, 24000u, false);
        LNV_CHECK_OK(lnv_media_player_set_rate(q.g.player, 1.5f));
        id = tq_desc_(1u, 0, 0);
        if (other_line) {
            id.overlap_ns = TP_MS(k == 2 ? 200 : 300);
            id.curve = LNV_AUDIO_FADE_LINEAR;
        }
        LNV_CHECK_OK(lnv_media_player_queue_next(q.g.player, q.src[1], &id));
        LNV_CHECK_OK(lnv_media_player_step_manual(q.g.player, 0u, UINT32_MAX));
        LNV_CHECK(lnv_atomic_load_u32(&q.mem[1].reached, LNV_ORDER_ACQUIRE) >= 44u + 2048u * 4u);

        /* Pre-decoded 2048 frames succeed; the very next read fails so partial frames sit in the stream. */
        q.mem[1].fail_in = 1u;
        q.mem[1].breaks = true;
        LNV_CHECK_OK(lnv_media_player_play(q.g.player));

        if (!replace) {
            for (t = 0; t < 2000 && tp_pos_(&q.g).state == LNV_MEDIA_PLAYER_PLAYING; t += 10) tq_render_(&q, 480u);
            LNV_CHECK_EQ_INT(tp_pos_(&q.g).state, LNV_MEDIA_PLAYER_ERROR);
            LNV_CHECK_EQ_INT(q.g.ev[LNV_MEDIA_EVENT_ERROR], 1);
            LNV_CHECK(tq_event_(&q, LNV_MEDIA_EVENT_ITEM_STARTED, 1u) != NULL);
        } else {
            for (t = 0; t < 2000 && lnv_atomic_load_u32(&q.mem[1].failed, LNV_ORDER_ACQUIRE) == 0u; t += 10) {
                tq_render_(&q, 480u);
            }
            LNV_CHECK(lnv_atomic_load_u32(&q.mem[1].failed, LNV_ORDER_ACQUIRE) != 0u);
            LNV_CHECK_EQ_INT(tp_pos_(&q.g).state, LNV_MEDIA_PLAYER_PLAYING);
            LNV_CHECK_EQ_U64(tp_pos_(&q.g).item_id, 0u);
            if (k == 3) {
                /* On the same line, trigger audio_restart so the errored EOS line is discarded and replaced. */
                LNV_CHECK_OK(lnv_media_player_set_loop_range(q.g.player, TP_MS(100), TP_MS(950)));
            }
            LNV_CHECK_OK(lnv_media_player_clear_next(q.g.player));
            id = tq_desc_(2u, 0, 0);
            if (other_line) {
                id.overlap_ns = TP_MS(200);
                id.curve = LNV_AUDIO_FADE_LINEAR;
            }
            LNV_CHECK_OK(lnv_media_player_queue_next(q.g.player, q.src[2], &id));
            if (k == 3) LNV_CHECK_OK(lnv_media_player_set_loop_range(q.g.player, 0, 0));
            for (t = 0; t < 2500 && q.g.ev[LNV_MEDIA_EVENT_ENDED] == 0u; t += 10) tq_render_(&q, 480u);
            LNV_CHECK_EQ_INT(q.g.ev[LNV_MEDIA_EVENT_ERROR], 0);
            LNV_CHECK_EQ_INT(q.g.ev[LNV_MEDIA_EVENT_ENDED], 1);
            LNV_CHECK(tq_event_(&q, LNV_MEDIA_EVENT_ITEM_STARTED, 2u) != NULL);
            LNV_CHECK_EQ_INT(tp_pos_(&q.g).state, LNV_MEDIA_PLAYER_ENDED);
        }
        tq_close_(&q);
        if (lnv_test_current_failed() != failed) printf("  in case %d\n", k);
    }
}

typedef struct TpSynthWav_ {
    uint8_t  hdr[44];
    uint64_t total_size;
    uint64_t pos;
} TpSynthWav_;

static void tp_synth_wav_init_(TpSynthWav_ *w, uint32_t rate, uint32_t frames)
{
    uint32_t data = frames * 4u;
    memset(w, 0, sizeof(*w));
    memcpy(w->hdr, "RIFF", 4);
    tp_put32_(w->hdr + 4, 36u + data);
    memcpy(w->hdr + 8, "WAVEfmt ", 8);
    w->hdr[16] = 16u;
    w->hdr[20] = 1u;
    w->hdr[22] = 2u;
    tp_put32_(w->hdr + 24, rate);
    tp_put32_(w->hdr + 28, rate * 4u);
    w->hdr[32] = 4u;
    w->hdr[34] = 16u;
    memcpy(w->hdr + 36, "data", 4);
    tp_put32_(w->hdr + 40, data);
    w->total_size = 44u + (uint64_t)data;
}

static int64_t tp_synth_wav_read_(void *user, void *buf, size_t bytes)
{
    TpSynthWav_ *w = (TpSynthWav_ *)user;
    uint8_t *out = (uint8_t *)buf;
    size_t done = 0u;
    if (w->pos >= w->total_size) return 0;
    if ((uint64_t)bytes > w->total_size - w->pos) bytes = (size_t)(w->total_size - w->pos);
    if (w->pos < 44u) {
        size_t h = (size_t)(44u - w->pos);
        if (h > bytes) h = bytes;
        memcpy(out, w->hdr + w->pos, h);
        w->pos += h;
        out += h;
        done += h;
        bytes -= h;
    }
    if (bytes > 0u) {
        memset(out, 0, bytes);
        w->pos += bytes;
        done += bytes;
    }
    return (int64_t)done;
}

static int64_t tp_synth_wav_seek_(void *user, int64_t offset, LnvMediaSeekOrigin origin)
{
    TpSynthWav_ *w = (TpSynthWav_ *)user;
    int64_t base = origin == LNV_MEDIA_SEEK_CUR ? (int64_t)w->pos
                 : origin == LNV_MEDIA_SEEK_END ? (int64_t)w->total_size : 0;
    int64_t to = base + offset;
    if (to < 0 || (uint64_t)to > w->total_size) return -1;
    w->pos = (uint64_t)to;
    return to;
}

static int64_t tp_synth_wav_size_(void *user) { return (int64_t)((TpSynthWav_ *)user)->total_size; }

/* Maximum 30 s crossfade overlap at non-dyadic playback rates (e.g. 0.7x, 1.3x) must clamp the
 * round-tripped overlap_ns back to LNV_AUDIO_MAX_OVERLAP_NS instead of failing with ITEM_FAILED (KI-1248). */
static void test_queue_max_overlap_at_fractional_rate(void)
{
    static const float rates[2] = { 0.7f, 1.3f };
    int k;
    for (k = 0; k < 2; ++k) {
        LnvContextDesc cd = lnv_context_desc_default();
        LnvAudioEngineDesc ed = lnv_audio_engine_desc_default();
        LnvAudioOutputDesc od = lnv_audio_output_desc_default();
        LnvMediaPlayerDesc pd = lnv_media_player_desc_default();
        LnvMediaPlayerItemDesc id = lnv_media_player_item_desc_default();
        LnvMediaReader ra, rb;
        TpSynthWav_ wa, wb;
        LnvContext *ctx = NULL;
        LnvAudioEngine *eng = NULL;
        LnvAudioOutput *out = NULL;
        LnvMediaSource *sa = NULL, *sb = NULL;
        LnvMediaPlayer *player = NULL;
        LnvMediaPlayerEvent ev;
        uint32_t failed_ev = 0u, err_ev = 0u;
        float block[480u * 2u];
        int i;

        tp_synth_wav_init_(&wa, 48000u, 48000u * 60u); /* 60 s */
        tp_synth_wav_init_(&wb, 48000u, 48000u * 90u); /* 90 s */
        LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
        ed.flags |= LNV_AUDIO_ENGINE_OFFLINE;
        LNV_REQUIRE(lnv_audio_engine_create(ctx, &ed, &eng) == LNV_OK);
        od.mode = LNV_AUDIO_MODE_STANDARD;
        od.spec.format = LNV_AUDIO_FMT_F32;
        od.spec.channels = 2u;
        od.spec.sample_rate = 48000u;
        LNV_REQUIRE(lnv_audio_output_open(eng, &od, &out) == LNV_OK);

        memset(&ra, 0, sizeof(ra));
        ra.size = (uint32_t)sizeof(ra);
        ra.read = tp_synth_wav_read_;
        ra.seek = tp_synth_wav_seek_;
        ra.total_size = tp_synth_wav_size_;
        ra.user = &wa;
        rb = ra;
        rb.user = &wb;
        LNV_REQUIRE(lnv_media_source_open_reader(ctx, &ra, NULL, &sa) == LNV_OK);
        LNV_REQUIRE(lnv_media_source_open_reader(ctx, &rb, NULL, &sb) == LNV_OK);

        pd.audio_output = out;
        pd.flags = LNV_MEDIA_PLAYER_MANUAL;
        LNV_REQUIRE(lnv_media_player_create(ctx, &pd, &player) == LNV_OK);
        LNV_CHECK_OK(lnv_media_player_open(player, sa));
        LNV_CHECK_OK(lnv_media_player_set_rate(player, rates[k]));
        id.item_id = 1u;
        id.overlap_ns = 30000000000LL;
        id.curve = LNV_AUDIO_FADE_LINEAR;
        LNV_CHECK_OK(lnv_media_player_queue_next(player, sb, &id));
        LNV_CHECK_OK(lnv_media_player_play(player));
        for (i = 0; i < 10; ++i) {
            LNV_CHECK_OK(lnv_media_player_step_manual(player, 0u, UINT32_MAX));
            LNV_CHECK_OK(lnv_audio_output_render_offline(out, block, 480u));
            while (lnv_media_player_poll_event(player, &ev)) {
                if (ev.type == LNV_MEDIA_EVENT_ITEM_FAILED) failed_ev++;
                if (ev.type == LNV_MEDIA_EVENT_ERROR) err_ev++;
            }
        }
        LNV_CHECK_EQ_INT(failed_ev, 0u);
        LNV_CHECK_EQ_INT(err_ev, 0u);

        lnv_media_player_destroy(player);
        lnv_media_source_destroy(sb);
        lnv_media_source_destroy(sa);
        lnv_audio_output_close(out);
        lnv_audio_engine_destroy(eng);
        lnv_context_destroy(ctx);
    }
}

/* Once p->other enters `leaving` fade-out (after its feed is cleared while PLAYING), completing
 * audio_restart must NOT send PLAY to the stopped stream again or trigger spurious underruns (KI-1250). */
static void test_leaving_other_stream_not_replayed(void)
{
    LnvContextDesc cd = lnv_context_desc_default();
    LnvAudioEngineDesc ed = lnv_audio_engine_desc_default();
    LnvAudioOutputDesc od = lnv_audio_output_desc_default();
    LnvMediaPlayerDesc pd = lnv_media_player_desc_default();
    LnvMediaPlayerItemDesc id = lnv_media_player_item_desc_default();
    LnvContext *ctx = NULL;
    LnvAudioEngine *eng = NULL;
    LnvAudioOutput *out = NULL;
    LnvMediaSource *sa = NULL, *sb = NULL;
    LnvMediaPlayer *player = NULL;
    uint8_t *wa = NULL, *wb = NULL;
    size_t sa_sz = 0u, sb_sz = 0u;
    uint32_t underruns = 0u;
    LnvAudioStream other_stream = {0u};
    LnvAudioPosition ap;
    LnvMediaPosition pos;
    float block[480u * 2u];
    uint32_t k;
    int i;

    wa = tp_make_wav_(48000u, 48000u, 2u, &sa_sz); /* 1.0 s */
    wb = tp_make_wav_(48000u, 48000u, 2u, &sb_sz); /* 1.0 s */
    LNV_REQUIRE(wa != NULL && wb != NULL);
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    ed.flags |= LNV_AUDIO_ENGINE_OFFLINE;
    LNV_REQUIRE(lnv_audio_engine_create(ctx, &ed, &eng) == LNV_OK);
    od.mode = LNV_AUDIO_MODE_STANDARD;
    od.spec.format = LNV_AUDIO_FMT_F32;
    od.spec.channels = 2u;
    od.spec.sample_rate = 48000u;
    od.on_event = tp_count_underruns_;
    od.user = &underruns;
    LNV_REQUIRE(lnv_audio_output_open(eng, &od, &out) == LNV_OK);
    /* 150 ms output latency keeps o->stream's content_ns at 0 while it has already entered PLAYING. */
    lnv_audio_offline_set_sim_latency_ns_(out, TP_MS(150));

    LNV_REQUIRE(lnv_media_source_open_memory(ctx, wa, sa_sz, NULL, &sa) == LNV_OK);
    LNV_REQUIRE(lnv_media_source_open_memory(ctx, wb, sb_sz, NULL, &sb) == LNV_OK);

    pd.audio_output = out;
    pd.flags = LNV_MEDIA_PLAYER_MANUAL;
    LNV_REQUIRE(lnv_media_player_create(ctx, &pd, &player) == LNV_OK);
    LNV_CHECK_OK(lnv_media_player_open(player, sa));
    id.item_id = 1u;
    id.overlap_ns = TP_MS(400);
    id.curve = LNV_AUDIO_FADE_LINEAR;
    LNV_CHECK_OK(lnv_media_player_queue_next(player, sb, &id));
    LNV_CHECK_OK(lnv_media_player_play(player));

    /* Advance past seam (600 ms) so p->other enters PLAYING while item 0 is still the heard item. */
    for (i = 0; i < 62; ++i) {
        LNV_CHECK_OK(lnv_media_player_step_manual(player, 0u, 960u));
        LNV_CHECK_OK(lnv_audio_output_render_offline(out, block, 480u));
        (void)lnv_audio_output_poll(out);
    }
    LNV_CHECK_OK(lnv_media_player_position(player, &pos));
    LNV_CHECK_EQ_U64(pos.item_id, 0u);
    for (k = 0u; k < LNV_AUDIO_MAX_STREAMS; ++k) {
        if (out->streams[k].occupied) {
            const LnvAudioStreamRt_ *rt =
                (const LnvAudioStreamRt_ *)lnv_atomic_load_ptr(&out->streams[k].rt_ptr, LNV_ORDER_RELAXED);
            if (rt != NULL && rt->handle_id != 0u && k > 0u) other_stream.id = rt->handle_id;
        }
    }
    LNV_REQUIRE(other_stream.id != 0u);
    memset(&ap, 0, sizeof(ap));
    LNV_CHECK_OK(lnv_audio_stream_position(out, other_stream, &ap));
    LNV_CHECK_EQ_INT(ap.state, LNV_AUDIO_STREAM_PLAYING);

    /* Setting a loop range ahead of heard_ns unfeds p->other (o->leaving = true) and schedules audio_restart. */
    LNV_CHECK_OK(lnv_media_player_set_loop_range(player, TP_MS(100), TP_MS(550)));
    /* Execute audio_restart and render 40 ms while o->stream is still in its 50 ms leaving window. */
    for (i = 0; i < 4; ++i) {
        LNV_CHECK_OK(lnv_media_player_step_manual(player, 0u, UINT32_MAX));
        LNV_CHECK_OK(lnv_audio_output_render_offline(out, block, 480u));
        (void)lnv_audio_output_poll(out);
        if (lnv_audio_stream_position(out, other_stream, &ap) == LNV_OK) {
            LNV_CHECK(ap.state != LNV_AUDIO_STREAM_PLAYING);
        }
    }
    LNV_CHECK_EQ_INT(underruns, 0u);

    lnv_media_player_destroy(player);
    lnv_media_source_destroy(sb);
    lnv_media_source_destroy(sa);
    lnv_audio_output_close(out);
    lnv_audio_engine_destroy(eng);
    lnv_context_destroy(ctx);
    free(wb);
    free(wa);
}

/* KI-2282: seeking while playing must not trigger spurious audio underruns while the worker
 * decodes post-seek audio; covers clock hold/resume, paused seek, rapid scrubbing, past/near EOF, and looping. */
static void test_seek_no_underrun_and_clock(void)
{
    /* 1. Real worker thread + delayed post-seek read: 0 underruns, clock holds at target then resumes smoothly. */
    {
        static TpRig_ g;
        TpDesc_ d = {0};
        uint32_t underruns = 0u;
        int64_t t_resumed;
        int i;
        d.frames = 48000u * 2u; /* 2.0 s */
        d.div = 8u;
        d.latency_ns = TP_MS(20);
        LNV_REQUIRE(tp_open_(&g, &d));
        LNV_CHECK_OK(lnv_media_player_play(g.player));
        for (i = 0; i < 200 && g.peak == 0.0f; ++i) {
            tp_tick_(&g);
            lnv_sleep_ns(2000000ULL);
        }
        LNV_CHECK(g.peak > 0.0f);
        LNV_CHECK_OK(lnv_audio_output_poll(g.out));
        g.out->desc.on_event = tp_count_underruns_;
        g.out->desc.user = &underruns;

        /* Hold worker right after seek target so RT renders several blocks before post-seek audio arrives. */
        lnv_atomic_store_u32(&g.mem.hold_at, 44u + 4u * 28800u, LNV_ORDER_RELEASE); /* 600 ms */
        LNV_CHECK_OK(lnv_media_player_seek(g.player, TP_MS(600), LNV_MEDIA_SEEK_EXACT));
        for (i = 0; i < 1000 && g.ev[LNV_MEDIA_EVENT_SEEK_COMPLETED] == 0u; ++i) {
            tp_drain_(&g);
            (void)tp_pos_(&g);
            lnv_sleep_ns(1000000ULL);
        }
        LNV_CHECK_EQ_U64(g.ev[LNV_MEDIA_EVENT_SEEK_COMPLETED], 1u);
        for (i = 0; i < 8; ++i) {
            tp_tick_(&g);
            LNV_CHECK_EQ_INT(tp_pos_(&g).content_ns, TP_MS(600));
            lnv_sleep_ns(2000000ULL);
        }
        LNV_CHECK_OK(lnv_audio_output_poll(g.out));
        LNV_CHECK_EQ_U64(underruns, 0u);

        /* Release worker: audio resumes smoothly from 600 ms WITHOUT calling poll_event again first. */
        lnv_atomic_store_u32(&g.mem.hold_at, 0u, LNV_ORDER_RELEASE);
        g.peak = 0.0f;
        for (i = 0; i < 500 && g.peak == 0.0f; ++i) {
            uint32_t n = g.out_rate / 100u;
            uint32_t k;
            LNV_CHECK_OK(lnv_audio_output_render_offline(g.out, g.block, n));
            for (k = 0u; k < n; ++k) {
                float a = g.block[k * 2u] < 0.0f ? -g.block[k * 2u] : g.block[k * 2u];
                if (a > g.peak) g.peak = a;
            }
            lnv_sleep_ns(2000000ULL);
        }
        LNV_CHECK(g.peak > 0.0f);
        t_resumed = tp_pos_(&g).content_ns;
        LNV_CHECK(t_resumed >= TP_MS(600) && t_resumed <= TP_MS(640));
        LNV_CHECK_OK(lnv_audio_output_poll(g.out));
        LNV_CHECK_EQ_U64(underruns, 0u);

        /* 2. Paused state: seek stays paused & silent, clock holds at 300 ms, then play() resumes cleanly. */
        LNV_CHECK_OK(lnv_media_player_pause(g.player));
        tp_run_(&g, 40);
        g.peak = 0.0f;
        LNV_CHECK_OK(lnv_media_player_seek(g.player, TP_MS(300), LNV_MEDIA_SEEK_EXACT));
        for (i = 0; i < 500 && g.ev[LNV_MEDIA_EVENT_SEEK_COMPLETED] < 2u; ++i) {
            tp_tick_(&g);
            lnv_sleep_ns(2000000ULL);
        }
        LNV_CHECK_EQ_U64(g.ev[LNV_MEDIA_EVENT_SEEK_COMPLETED], 2u);
        g.peak = 0.0f;
        tp_run_(&g, 80);
        LNV_CHECK(g.peak == 0.0f);
        LNV_CHECK_EQ_INT(tp_pos_(&g).state, LNV_MEDIA_PLAYER_PAUSED);
        LNV_CHECK_EQ_INT(tp_pos_(&g).content_ns, TP_MS(300));
        LNV_CHECK_OK(lnv_media_player_play(g.player));
        for (i = 0; i < 200 && g.peak == 0.0f; ++i) {
            tp_tick_(&g);
            lnv_sleep_ns(2000000ULL);
        }
        LNV_CHECK(g.peak > 0.0f);
        LNV_CHECK_OK(lnv_audio_output_poll(g.out));
        LNV_CHECK_EQ_U64(underruns, 0u);

        /* 3. Rapid consecutive seeks (scrubbing): 0 underruns across 8 rapid jumps. */
        for (i = 0; i < 8; ++i) {
            int64_t dst = TP_MS(150 + (i * 170) % 1500);
            LNV_CHECK_OK(lnv_media_player_seek(g.player, dst, i < 7 ? LNV_MEDIA_SEEK_SCRUB : LNV_MEDIA_SEEK_EXACT));
            tp_tick_(&g);
            lnv_sleep_ns(2000000ULL);
        }
        for (i = 0; i < 500 && (tp_pos_(&g).content_ns < TP_MS(400) || g.peak == 0.0f); ++i) {
            if (i == 0) g.peak = 0.0f;
            tp_tick_(&g);
            lnv_sleep_ns(2000000ULL);
        }
        LNV_CHECK(g.peak > 0.0f);
        LNV_CHECK_OK(lnv_audio_output_poll(g.out));
        LNV_CHECK_EQ_U64(underruns, 0u);

        /* 4. Seek near EOF (< 1 block left) and past EOF: ends cleanly with 0 underruns. */
        LNV_CHECK_OK(lnv_media_player_seek(g.player, TP_MS(1997), LNV_MEDIA_SEEK_EXACT));
        for (i = 0; i < 500 && g.ev[LNV_MEDIA_EVENT_ENDED] == 0u; ++i) {
            tp_tick_(&g);
            lnv_sleep_ns(2000000ULL);
        }
        LNV_CHECK_EQ_U64(g.ev[LNV_MEDIA_EVENT_ENDED], 1u);
        LNV_CHECK_OK(lnv_audio_output_poll(g.out));
        LNV_CHECK_EQ_U64(underruns, 0u);

        LNV_CHECK_OK(lnv_media_player_play(g.player));
        tp_run_(&g, 40);
        LNV_CHECK_OK(lnv_media_player_seek(g.player, TP_MS(2500), LNV_MEDIA_SEEK_EXACT));
        for (i = 0; i < 500 && g.ev[LNV_MEDIA_EVENT_ENDED] < 2u; ++i) {
            tp_tick_(&g);
            lnv_sleep_ns(2000000ULL);
        }
        LNV_CHECK_EQ_U64(g.ev[LNV_MEDIA_EVENT_ENDED], 2u);
        LNV_CHECK_OK(lnv_audio_output_poll(g.out));
        LNV_CHECK_EQ_U64(underruns, 0u);

        g.out->desc.on_event = NULL;
        tp_close_(&g);
    }

    /* 5. Looping: seek near end with LOOP wraps seamlessly back to 0 with 0 underruns. */
    {
        static TpRig_ g;
        TpDesc_ d = {0};
        uint32_t underruns = 0u;
        uint32_t gen0;
        int i;
        d.frames = 48000u; /* 1.0 s */
        d.div = 8u;
        d.flags = LNV_MEDIA_PLAYER_LOOP;
        LNV_REQUIRE(tp_open_(&g, &d));
        LNV_CHECK_OK(lnv_media_player_play(g.player));
        for (i = 0; i < 200 && g.peak == 0.0f; ++i) {
            tp_tick_(&g);
            lnv_sleep_ns(2000000ULL);
        }
        LNV_CHECK_OK(lnv_audio_output_poll(g.out));
        g.out->desc.on_event = tp_count_underruns_;
        g.out->desc.user = &underruns;
        LNV_CHECK_OK(lnv_media_player_seek(g.player, TP_MS(950), LNV_MEDIA_SEEK_EXACT));
        for (i = 0; i < 500 && g.ev[LNV_MEDIA_EVENT_SEEK_COMPLETED] == 0u; ++i) {
            tp_tick_(&g);
            lnv_sleep_ns(2000000ULL);
        }
        gen0 = tp_pos_(&g).generation;
        for (i = 0; i < 400 && tp_pos_(&g).generation == gen0; ++i) {
            tp_tick_(&g);
            lnv_sleep_ns(2000000ULL);
        }
        LNV_CHECK(tp_pos_(&g).generation > gen0);
        LNV_CHECK_EQ_U64(g.ev[LNV_MEDIA_EVENT_ENDED], 0u);
        LNV_CHECK_OK(lnv_audio_output_poll(g.out));
        LNV_CHECK_EQ_U64(underruns, 0u);
        g.out->desc.on_event = NULL;
        tp_close_(&g);
    }

    /* 6. Manual mode: after seek_reset with 0 audio decoded, stream waits cleanly with 0 underruns
     *    and steady clock at 500 ms; once decoded it plays immediately from 500 ms with 0 underruns. */
    {
        static TpRig_ g;
        TpDesc_ d = {0};
        uint32_t underruns = 0u;
        int i;
        d.frames = 48000u; /* 1.0 s */
        d.div = 8u;
        d.flags = LNV_MEDIA_PLAYER_MANUAL;
        LNV_REQUIRE(tp_open_(&g, &d));
        g.out->desc.on_event = tp_count_underruns_;
        g.out->desc.user = &underruns;
        LNV_CHECK_OK(lnv_media_player_play(g.player));
        tp_run_(&g, 80);
        LNV_CHECK(g.peak > 0.0f);
        LNV_CHECK_OK(lnv_audio_output_poll(g.out));
        LNV_CHECK_EQ_U64(underruns, 0u);

        LNV_CHECK_OK(lnv_media_player_seek(g.player, TP_MS(500), LNV_MEDIA_SEEK_EXACT));
        /* Execute seek only (0 audio frames decoded yet): 0 underruns, clock holds at 500 ms. */
        LNV_CHECK_OK(lnv_media_player_step_manual(g.player, 0u, 0u));
        for (i = 0; i < 3; ++i) {
            LNV_CHECK_OK(lnv_audio_output_render_offline(g.out, g.block, 480u));
            LNV_CHECK_EQ_INT(tp_pos_(&g).content_ns, TP_MS(500));
        }
        LNV_CHECK_OK(lnv_audio_output_poll(g.out));
        LNV_CHECK_EQ_U64(underruns, 0u);

        /* Decode full post-seek block: plays immediately from 500 ms with 0 underruns. */
        LNV_CHECK_OK(lnv_media_player_step_manual(g.player, 0u, 1200u));
        LNV_CHECK_OK(lnv_audio_output_render_offline(g.out, g.block, 480u));
        LNV_CHECK_NEAR(tp_heard_ns_(&g), TP_MS(500), TP_MS(1));
        LNV_CHECK(tp_pos_(&g).content_ns > TP_MS(500));
        LNV_CHECK_OK(lnv_audio_output_poll(g.out));
        LNV_CHECK_EQ_U64(underruns, 0u);

        g.out->desc.on_event = NULL;
        tp_close_(&g);
    }
}

/* Without an audio output, queuing a next item with overlap_ns after duration - overlap_ns
 * (or seeking past that point) must start the next item from 0, not mid-track (KI-1251). */
static void test_late_queue_overlap_without_output_starts_at_zero(void)
{
    int k;
    for (k = 0; k < 2; ++k) {
        LnvContextDesc cd = lnv_context_desc_default();
        LnvMediaPlayerDesc pd = lnv_media_player_desc_default();
        LnvMediaPlayerItemDesc id = lnv_media_player_item_desc_default();
        LnvMediaReader ra, rb;
        TpSynthWav_ wa, wb;
        LnvContext *ctx = NULL;
        LnvMediaSource *sa = NULL, *sb = NULL;
        LnvMediaPlayer *player = NULL;
        LnvMediaPlayerEvent ev;
        LnvMediaPosition pos;
        bool started = false;
        int64_t started_pos = -1;
        int i;

        tp_synth_wav_init_(&wa, 48000u, 48000u * 10u); /* 10 s */
        tp_synth_wav_init_(&wb, 48000u, 48000u * 10u); /* 10 s */
        LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
        memset(&ra, 0, sizeof(ra));
        ra.size = (uint32_t)sizeof(ra);
        ra.read = tp_synth_wav_read_;
        ra.seek = tp_synth_wav_seek_;
        ra.total_size = tp_synth_wav_size_;
        ra.user = &wa;
        rb = ra;
        rb.user = &wb;
        LNV_REQUIRE(lnv_media_source_open_reader(ctx, &ra, NULL, &sa) == LNV_OK);
        LNV_REQUIRE(lnv_media_source_open_reader(ctx, &rb, NULL, &sb) == LNV_OK);

        pd.audio_output = NULL;
        pd.flags = LNV_MEDIA_PLAYER_MANUAL;
        LNV_REQUIRE(lnv_media_player_create(ctx, &pd, &player) == LNV_OK);
        LNV_CHECK_OK(lnv_media_player_open(player, sa));

        id.item_id = 1u;
        id.overlap_ns = TP_MS(3000);
        id.curve = LNV_AUDIO_FADE_LINEAR;
        if (k == 0) {
            LNV_CHECK_OK(lnv_media_player_seek(player, TP_MS(9000), LNV_MEDIA_SEEK_EXACT));
            LNV_CHECK_OK(lnv_media_player_step_manual(player, 0u, UINT32_MAX));
            LNV_CHECK_OK(lnv_media_player_play(player));
            LNV_CHECK_OK(lnv_media_player_queue_next(player, sb, &id));
        } else {
            LNV_CHECK_OK(lnv_media_player_queue_next(player, sb, &id));
            LNV_CHECK_OK(lnv_media_player_play(player));
            LNV_CHECK_OK(lnv_media_player_seek(player, TP_MS(9000), LNV_MEDIA_SEEK_EXACT));
            LNV_CHECK_OK(lnv_media_player_step_manual(player, 0u, UINT32_MAX));
        }

        for (i = 0; i < 100 && !started; ++i) {
            LNV_CHECK_OK(lnv_media_player_position(player, &pos));
            while (lnv_media_player_poll_event(player, &ev)) {
                if (ev.type == LNV_MEDIA_EVENT_ITEM_STARTED && ev.item_id == 1u) {
                    started = true;
                    started_pos = ev.position_ns;
                }
            }
            if (!started) lnv_sleep_ns(1000000ULL);
        }
        LNV_CHECK(started);
        LNV_CHECK(started_pos >= 0 && started_pos < TP_MS(500));
        LNV_CHECK_OK(lnv_media_player_position(player, &pos));
        LNV_CHECK_EQ_U64(pos.item_id, 1u);
        LNV_CHECK(pos.content_ns >= 0 && pos.content_ns < TP_MS(500));

        lnv_media_player_destroy(player);
        lnv_media_source_destroy(sb);
        lnv_media_source_destroy(sa);
        lnv_context_destroy(ctx);
    }
}

#endif

/* KI-313: at > 2x rate with a slow video decoder (sleeping ~25 ms/read), playback must still reach ENDED
 * (both with keyframe table and when no keyframe index is available) and loop when LNV_MEDIA_PLAYER_LOOP is set. */
static void test_fast_slow_decoder_ends_and_loops(void)
{
#if !defined(LNV_TEST_MEDIA_DAV1D)
    printf("  SKIP media.player.fast_slow_decoder_ends_and_loops: LNV_MEDIA_CODEC_AV1=OFF\n");
#else
    int mode; /* 0: normal ENDED, 1: LOOP, 2: unknown keyframe table ENDED */
    for (mode = 0; mode < 3; ++mode) {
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
        bool ended = false, kf_seen = false;
        uint32_t start_gen = 0u, loops = 0u;
        int i;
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
        if (mode == 2) {
            /* Simulate a container/backend that cannot identify keyframe positions without seeking. */
            uint32_t si;
            for (si = 0u; si < src->video_tables[0].count; ++si) {
                src->video_tables[0].samples[si].is_keyframe = false;
            }
        }
        lnv_atomic_store_u64(&c.sleep_ns, 25000000ULL, LNV_ORDER_RELAXED); /* 25 ms per read -> falls behind at 3x speed */
        pd.flags = LNV_MEDIA_PLAYER_NO_HARDWARE_VIDEO | (mode == 1 ? LNV_MEDIA_PLAYER_LOOP : 0u);
        LNV_REQUIRE(lnv_media_player_create(ctx, &pd, &player) == LNV_OK);
        LNV_REQUIRE(lnv_media_player_open(player, src) == LNV_OK);
        LNV_CHECK_OK(lnv_media_player_set_rate(player, 3.0f));
        LNV_CHECK_OK(lnv_media_player_play(player));
        LNV_CHECK_OK(lnv_media_player_position(player, &pos));
        start_gen = pos.generation;

        for (i = 0; i < 200; ++i) {
            LNV_CHECK_OK(lnv_media_player_acquire_frame(player, lnv_time_now_ns(), &pf));
            LNV_CHECK_OK(lnv_media_player_position(player, &pos));
            while (lnv_media_player_poll_event(player, &ev)) {
                if (ev.type == LNV_MEDIA_EVENT_KEYFRAME_FALLBACK && ev.active) kf_seen = true;
                if (ev.type == LNV_MEDIA_EVENT_ENDED) ended = true;
                if (ev.type == LNV_MEDIA_EVENT_ERROR) {
                    lnv_test_failf(__FILE__, __LINE__, "KI-313 mode=%d unexpected error %d", mode, (int)ev.error);
                }
            }
            if (mode == 1) {
                if (pos.generation > start_gen) { loops++; break; }
            } else {
                if (ended) break;
            }
            lnv_sleep_ns(20000000ULL);
        }
        lnv_atomic_store_u64(&c.sleep_ns, 0u, LNV_ORDER_RELAXED);
        if (mode == 1) {
            LNV_CHECK(loops > 0u);
            LNV_CHECK(!ended);
        } else {
            LNV_CHECK(ended);
            LNV_CHECK_EQ_INT(pos.state, LNV_MEDIA_PLAYER_ENDED);
        }
        if (mode == 0) LNV_CHECK(kf_seen);

        lnv_media_player_destroy(player);
        lnv_media_source_destroy(src);
        lnv_context_destroy(ctx);
    }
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
    {"media.player.queue_is_seamless", test_queue_is_seamless},
    {"media.player.queue_other_formats", test_queue_other_formats},
    {"media.player.queue_a_part_at_another_rate", test_queue_a_part_at_another_rate},
    {"media.player.queue_with_a_fade", test_queue_with_a_fade},
    {"media.player.operations_in_a_fade", test_operations_in_a_fade},
    {"media.player.operations_before_a_fade", test_operations_before_a_fade},
    {"media.player.queue_with_a_shorter_fade", test_queue_with_a_shorter_fade},
    {"media.player.both_of_a_fade_are_fed", test_both_of_a_fade_are_fed},
    {"media.player.fade_without_the_worker", test_fade_without_the_worker},
    {"media.player.a_broken_fade_does_not_click", test_a_broken_fade_does_not_click},
    {"media.player.fades_at_other_rates", test_fades_at_other_rates},
    {"media.player.many_fades", test_many_fades},
    {"media.player.fades_that_nobody_polls", test_fades_that_nobody_polls},
    {"media.player.errors_around_a_fade", test_errors_around_a_fade},
    {"media.player.fade_on_a_late_output", test_fade_on_a_late_output},
    {"media.player.overlap_without_sound", test_overlap_without_sound},
    {"media.player.next_item_that_is_opened_again", test_next_item_that_is_opened_again},
    {"media.player.seek_to_the_end_before_another_stream", test_seek_to_the_end_before_another_stream},
    {"media.player.file_without_a_sample", test_file_without_a_sample},
    {"media.player.drag_from_the_end", test_drag_from_the_end},
    {"media.player.output_change_between_two_streams", test_output_change_between_two_streams},
    {"media.player.next_shorter_than_its_fade", test_next_shorter_than_its_fade},
    {"media.player.next_begins_without_sound_during_a_read", test_next_begins_without_sound_during_a_read},
    {"media.player.calls_while_items_go", test_calls_while_items_go},
    {"media.player.random_operations", test_random_operations},
    {"media.player.queue_of_many", test_queue_of_many},
    {"media.player.queue_parts_of_one_file", test_queue_parts_of_one_file},
    {"media.player.queue_parts_that_do_not_touch", test_queue_parts_that_do_not_touch},
    {"media.player.a_part_has_its_own_times", test_a_part_has_its_own_times},
    {"media.player.queue_at_the_last_moment", test_queue_at_the_last_moment},
    {"media.player.queue_that_is_refused", test_queue_that_is_refused},
    {"media.player.queue_gain", test_queue_gain},
    {"media.player.queue_at_another_rate", test_queue_at_another_rate},
    {"media.player.queue_starts_when_it_is_heard", test_queue_starts_when_it_is_heard},
    {"media.player.queue_short_items", test_queue_short_items},
    {"media.player.queue_from_a_slow_server", test_queue_from_a_slow_server},
    {"media.player.queue_and_close", test_queue_and_close},
    {"media.player.queue_with_wrong_lengths", test_queue_with_wrong_lengths},
    {"media.player.queue_and_seek", test_queue_and_seek},
    {"media.player.seek_after_the_next_began", test_seek_after_the_next_began},
    {"media.player.queue_a_stream", test_queue_a_stream},
    {"media.player.queue_a_stream_and_back_to_1x", test_queue_a_stream_and_back_to_1x},
    {"media.player.queue_and_output_change", test_queue_and_output_change},
    {"media.player.queue_bitperfect", test_queue_bitperfect},
    {"media.player.gain_and_bitperfect", test_gain_and_bitperfect},
    {"media.player.queue_without_sound", test_queue_without_sound},
    {"media.player.queue_over_a_silent_rate", test_queue_over_a_silent_rate},
    {"media.player.queue_releases_are_not_lost", test_queue_releases_are_not_lost},
    {"media.player.queue_with_errors", test_queue_with_errors},
    {"media.player.queue_out_of_memory", test_queue_out_of_memory},
    {"media.player.queue_ends_the_loop", test_queue_ends_the_loop},
    {"media.player.loop_range_is_seamless", test_loop_range_is_seamless},
    {"media.player.loop_range_set_late", test_loop_range_set_late},
    {"media.player.loop_range_that_is_refused", test_loop_range_that_is_refused},
    {"media.player.loop_range_and_the_next", test_loop_range_and_the_next},
    {"media.player.loop_range_without_sound", test_loop_range_without_sound},
    {"media.player.owner_acts_while_the_loop_goes_back", test_owner_acts_while_the_loop_goes_back},
    {"media.player.owner_acts_while_the_next_is_placed", test_owner_acts_while_the_next_is_placed},
    {"media.player.the_next_begins_during_a_restart", test_the_next_begins_during_a_restart},
    {"media.player.queue_over_other_events", test_queue_over_other_events},
    {"media.player.queue_format_of_the_decoder", test_queue_format_of_the_decoder},
    {"media.player.queue_from_a_slow_server_without_sound", test_queue_from_a_slow_server_without_sound},
    {"media.player.queue_and_back_to_1x", test_queue_and_back_to_1x},
    {"media.player.queue_and_a_slow_output_change", test_queue_and_a_slow_output_change},
    {"media.player.queue_before_the_first_output", test_queue_before_the_first_output},
    {"media.player.queue_parts_of_a_stream", test_queue_parts_of_a_stream},
    {"media.player.queue_and_films", test_queue_and_films},
    {"media.player.a_question_about_after_the_seam", test_a_question_about_after_the_seam},
    {"media.player.loop_without_sound_and_a_slow_source", test_loop_without_sound_and_a_slow_source},
    {"media.player.queue_a_stream_and_its_first_sound", test_queue_a_stream_and_its_first_sound},
    {"media.player.seek_to_the_end_of_a_part", test_seek_to_the_end_of_a_part},
    {"media.player.queue_after_a_short_file_was_decoded", test_queue_after_a_short_file_was_decoded},
    {"media.player.loop_range_set_while_the_decoder_passes_it", test_loop_range_set_while_the_decoder_passes_it},
    {"media.player.queue_and_bitperfect_before_it_is_open", test_queue_and_bitperfect_before_it_is_open},
    {"media.player.queue_while_paused_at_the_end", test_queue_while_paused_at_the_end},
    {"media.player.loop_range_up_to_the_next", test_loop_range_up_to_the_next},
    {"media.player.integers_on_a_mixer", test_integers_on_a_mixer},
    {"media.player.restart_behind_the_seam", test_restart_behind_the_seam},
    {"media.player.queue_that_nobody_watches", test_queue_that_nobody_watches},
    {"media.player.loop_range_belongs_to_its_item", test_loop_range_belongs_to_its_item},
    {"media.player.queue_over_and_over", test_queue_over_and_over},
    {"media.player.close_while_the_item_before_is_read", test_close_while_the_item_before_is_read},
    {"media.player.track_selected_again_without_output", test_track_selected_again_without_output},
    {"media.player.queue_a_stream_and_bitperfect_and_back", test_queue_a_stream_and_bitperfect_and_back},
    {"media.player.short_item_that_cannot_loop", test_short_item_that_cannot_loop},
    {"media.player.queue_next_error_with_dsp_flushes", test_queue_next_error_with_dsp_flushes},
    {"media.player.queue_max_overlap_at_fractional_rate", test_queue_max_overlap_at_fractional_rate},
    {"media.player.leaving_other_stream_not_replayed", test_leaving_other_stream_not_replayed},
    {"media.player.late_queue_overlap_without_output_starts_at_zero", test_late_queue_overlap_without_output_starts_at_zero},
    {"media.player.low_latency_rate", test_low_latency_rate},
    {"media.player.seek_no_underrun_and_clock", test_seek_no_underrun_and_clock},
#endif
    {"media.player.video_loop_shows_every_frame", test_video_loop_shows_every_frame},
    {"media.player.video_nobody_fetches_still_ends", test_video_nobody_fetches_still_ends},
    {"media.player.video_with_a_slow_timer", test_video_with_a_slow_timer},
    {"media.player.key_frames_for_a_slow_owner", test_key_frames_for_a_slow_owner},
    {"media.player.left_behind", test_left_behind},
    {"media.player.new_seek_ends_the_running_one", test_new_seek_ends_the_running_one},
    {"media.player.fast_slow_decoder_ends_and_loops", test_fast_slow_decoder_ends_and_loops},
};
LNV_TEST_SUITE_COUNT(media_player_transport);
