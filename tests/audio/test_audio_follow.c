/*
 * Lunivect Audio tests: one stream after another, exactly (T5-OPUS-P, RFC-0036 §4 and §8).
 * SPDX-License-Identifier: MIT
 *
 * Everything runs on the offline output and is compared sample by sample. Every source frame carries its stream and
 * its number, so a frame that is lost, doubled or late shows. Where a resampler or a DSP changes the samples, the
 * reference is each stream rendered on its own.
 */
#include "lnv_test.h"
#include "audio_internal.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ==== Fixture ================================================================================= */

#define FW_CAP (1u << 19) /* frames heard in one run */

typedef struct Fw_ {
    LnvTrackingAllocator tr;
    LnvContext          *ctx;
    LnvAudioEngine      *eng;
    LnvAudioOutput      *out;
    uint32_t             rate;
    float               *heard; /* stereo */
    uint32_t             n;
    uint64_t             ended_id[16];
    uint32_t             ended_n;
    uint32_t             underruns;
} Fw_;

static void fw_event_(LnvAudioOutput *output, const LnvAudioEvent *ev, void *user)
{
    Fw_ *w = (Fw_ *)user;
    (void)output;
    if (ev->kind == LNV_AUDIO_EVENT_STREAM_ENDED) {
        if (w->ended_n < 16u) w->ended_id[w->ended_n] = ev->stream.id;
        w->ended_n++;
    } else if (ev->kind == LNV_AUDIO_EVENT_UNDERRUN) {
        w->underruns++;
    }
}

static bool fw_open_(Fw_ *w, uint32_t rate, LnvAudioMode mode)
{
    LnvContextDesc cd = lnv_context_desc_default();
    LnvAudioEngineDesc ed = lnv_audio_engine_desc_default();
    LnvAudioOutputDesc od = lnv_audio_output_desc_default();
    memset(w, 0, sizeof(*w));
    w->rate = rate;
    w->heard = (float *)malloc((size_t)FW_CAP * 2u * sizeof(float));
    if (w->heard == NULL || lnv_tracking_allocator_init(&w->tr, NULL) != LNV_OK) return false;
    cd.allocator = &w->tr.iface;
    ed.flags = LNV_AUDIO_ENGINE_OFFLINE;
    od.mode = mode;
    od.spec.format = mode == LNV_AUDIO_MODE_BITPERFECT ? LNV_AUDIO_FMT_S16 : LNV_AUDIO_FMT_F32;
    od.spec.sample_rate = rate;
    od.spec.channels = 2u;
    od.on_event = fw_event_;
    od.user = w;
    return lnv_context_create(&cd, &w->ctx) == LNV_OK && lnv_audio_engine_create(w->ctx, &ed, &w->eng) == LNV_OK
        && lnv_audio_output_open(w->eng, &od, &w->out) == LNV_OK;
}

static void fw_close_(Fw_ *w)
{
    LnvAllocStats st;
    lnv_audio_output_close(w->out);
    lnv_audio_engine_destroy(w->eng);
    lnv_context_destroy(w->ctx);
    lnv_tracking_allocator_stats(&w->tr, &st);
    LNV_CHECK_EQ_U64(st.live_count, 0u);
    lnv_tracking_allocator_destroy(&w->tr);
    free(w->heard);
}

static LnvAudioStream fw_stream_(Fw_ *w, uint32_t rate, uint32_t channels)
{
    LnvAudioStreamDesc sd = lnv_audio_stream_desc_default();
    LnvAudioStream s = { 0u };
    sd.source_spec.sample_rate = rate;
    sd.source_spec.channels = channels;
    sd.ring_capacity_frames = 1u << 17;
    LNV_CHECK_EQ_INT(lnv_audio_stream_create(w->out, &sd, &s), LNV_OK);
    return s;
}

/* Stream `tag`, frame `i`: exact in float, not zero, and no two alike. The second channel is the negative of it. */
static float fw_code_(uint32_t tag, uint32_t i, uint32_t channel)
{
    float v = (float)(tag * 65536u + i + 1u) * (1.0f / 2097152.0f);
    return channel == 1u ? -v : v;
}

static void fw_write_codes_(Fw_ *w, LnvAudioStream s, uint32_t tag, uint32_t channels, uint32_t from, uint32_t count)
{
    float *pcm = (float *)malloc((size_t)count * channels * sizeof(float) + 4u);
    uint32_t i, c, written = 0u;
    if (pcm == NULL) return;
    for (i = 0u; i < count; i++) {
        for (c = 0u; c < channels; c++) pcm[i * channels + c] = fw_code_(tag, from + i, c);
    }
    LNV_CHECK_EQ_INT(lnv_audio_stream_write_pcm(w->out, s, pcm, count, &written), LNV_OK);
    LNV_CHECK_EQ_INT(written, count);
    free(pcm);
}

/* Something with content in every band and no pattern that repeats, the same for the same seed. */
static void fw_noise_(float *pcm, uint32_t frames, uint32_t channels, uint32_t seed, float level)
{
    uint32_t x = seed * 2654435761u + 1u, i;
    for (i = 0u; i < frames * channels; i++) {
        x ^= x << 13; x ^= x >> 17; x ^= x << 5;
        pcm[i] = ((float)(x >> 8) * (1.0f / 8388608.0f) - 1.0f) * level;
    }
}

static void fw_write_noise_(Fw_ *w, LnvAudioStream s, uint32_t channels, uint32_t seed, uint32_t count)
{
    float *pcm = (float *)malloc((size_t)count * channels * sizeof(float) + 4u);
    uint32_t written = 0u;
    if (pcm == NULL) return;
    fw_noise_(pcm, count, channels, seed, 0.25f);
    LNV_CHECK_EQ_INT(lnv_audio_stream_write_pcm(w->out, s, pcm, count, &written), LNV_OK);
    LNV_CHECK_EQ_INT(written, count);
    free(pcm);
}

static void fw_render_(Fw_ *w, uint32_t block, uint32_t blocks)
{
    uint32_t b;
    for (b = 0u; b < blocks && w->n + block <= FW_CAP; b++) {
        LNV_CHECK_EQ_INT(lnv_audio_output_render_offline(w->out, w->heard + (size_t)w->n * 2u, block), LNV_OK);
        w->n += block;
        LNV_CHECK_EQ_INT(lnv_audio_output_poll(w->out), LNV_OK);
    }
}

static LnvAudioStreamState fw_state_(Fw_ *w, LnvAudioStream s)
{
    LnvAudioPosition pos;
    memset(&pos, 0, sizeof(pos));
    LNV_CHECK_EQ_INT(lnv_audio_stream_position(w->out, s, &pos), LNV_OK);
    return pos.state;
}

static LnvResult fw_follow_(Fw_ *w, LnvAudioStream next, LnvAudioStream prev, uint64_t frame, int64_t overlap_ns,
                            LnvAudioFadeCurve curve)
{
    LnvAudioStreamFollowDesc d = lnv_audio_stream_follow_desc_default();
    d.prev_frame = frame;
    d.overlap_ns = overlap_ns;
    d.curve = curve;
    return lnv_audio_stream_follow(w->out, next, prev, &d);
}

/* The first frame of `heard` from `at` on that is not `want`, else UINT32_MAX. */
static uint32_t fw_differs_(const float *heard, const float *want, uint32_t frames, float eps)
{
    uint32_t i;
    for (i = 0u; i < frames * 2u; i++) {
        float d = heard[i] - want[i];
        if (!(d <= eps && d >= -eps)) return i / 2u;
    }
    return UINT32_MAX;
}

/* `heard` from frame `at` on is `count` frames of stream `tag` from its frame `from` on. */
static bool fw_is_codes_(const Fw_ *w, uint32_t at, uint32_t tag, uint32_t channels, uint32_t from, uint32_t count)
{
    uint32_t i;
    for (i = 0u; i < count; i++) {
        float l = fw_code_(tag, from + i, 0u);
        float r = channels == 1u ? l : fw_code_(tag, from + i, 1u);
        if (at + i >= w->n || w->heard[(at + i) * 2u] != l || w->heard[(at + i) * 2u + 1u] != r) {
            printf("  frame %u: heard %.8f %.8f, expected frame %u of stream %u: %.8f %.8f\n", at + i,
                   at + i < w->n ? (double)w->heard[(at + i) * 2u] : 0.0,
                   at + i < w->n ? (double)w->heard[(at + i) * 2u + 1u] : 0.0, from + i, tag, (double)l, (double)r);
            return false;
        }
    }
    return true;
}

static bool fw_is_silent_(const Fw_ *w, uint32_t at, uint32_t count)
{
    uint32_t i;
    for (i = at; i < at + count && i < w->n; i++) {
        if (w->heard[i * 2u] != 0.0f || w->heard[i * 2u + 1u] != 0.0f) {
            printf("  frame %u is not silent: %.8f %.8f\n", i, (double)w->heard[i * 2u], (double)w->heard[i * 2u + 1u]);
            return false;
        }
    }
    return true;
}

/* A stream alone, from its first frame on: what it must sound like after another as well. */
static float *fw_alone_(uint32_t dev_rate, uint32_t rate, uint32_t channels, uint32_t seed, uint32_t count,
                        uint32_t frames)
{
    Fw_ w;
    LnvAudioStream s;
    if (!fw_open_(&w, dev_rate, LNV_AUDIO_MODE_STANDARD)) return NULL;
    s = fw_stream_(&w, rate, channels);
    fw_write_noise_(&w, s, channels, seed, count);
    LNV_CHECK_EQ_INT(lnv_audio_stream_mark_eos(w.out, s), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_audio_stream_play(w.out, s), LNV_OK);
    fw_render_(&w, 512u, frames / 512u + 1u);
    {
        float *copy = (float *)malloc((size_t)frames * 2u * sizeof(float));
        if (copy != NULL) memcpy(copy, w.heard, (size_t)frames * 2u * sizeof(float));
        fw_close_(&w);
        return copy;
    }
}

/* ==== Seams =================================================================================== */

static const uint32_t g_blocks[3] = { 64u, 441u, 1024u };

/* Same rate as the device: every frame of both, none twice, no gap. The seam at the start, in the middle and at the
 * end of a block, after an end mark and at a frame with more behind it, whichever stream was made first. */
static void test_follow_seam_every_frame(void)
{
    uint32_t b, where, kind, order;
    for (b = 0u; b < 3u; b++) for (where = 0u; where < 4u; where++) for (kind = 0u; kind < 4u; kind++)
    for (order = 0u; order < 2u; order++) {
        uint32_t block = g_blocks[b];
        uint32_t off = where == 0u ? 0u : where == 1u ? block / 2u : where == 2u ? block - 1u : 1u;
        uint32_t seam = block * 3u + off;
        uint32_t ch = kind == 3u ? 1u : 2u; /* mono, then stereo */
        LnvAudioStream p, n;
        Fw_ w;
        LNV_REQUIRE(fw_open_(&w, 48000u, LNV_AUDIO_MODE_STANDARD));
        if (order == 0u) { p = fw_stream_(&w, 48000u, ch); n = fw_stream_(&w, 48000u, 2u); }
        else             { n = fw_stream_(&w, 48000u, 2u); p = fw_stream_(&w, 48000u, ch); }
        fw_write_codes_(&w, p, 1u, ch, 0u, kind == 1u ? seam + 5000u : seam);
        fw_write_codes_(&w, n, 2u, 2u, 0u, 5000u);
        LNV_CHECK_EQ_INT(fw_follow_(&w, n, p, kind == 1u ? seam : kind == 2u ? seam + 777u : UINT64_MAX, 0,
                                    LNV_AUDIO_FADE_EQUAL_POWER), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_audio_stream_play(w.out, p), LNV_OK);
        if (kind != 1u) LNV_CHECK_EQ_INT(lnv_audio_stream_mark_eos(w.out, p), LNV_OK);
        fw_render_(&w, block, 1u);
        LNV_CHECK_EQ_INT(fw_state_(&w, n), LNV_AUDIO_STREAM_PAUSED);
        fw_render_(&w, block, 2u);
        /* A seam between two blocks: `next` has begun when `prev` has ended, so the app can use `prev` again. */
        LNV_CHECK_EQ_INT(fw_state_(&w, n), off == 0u ? LNV_AUDIO_STREAM_PLAYING : LNV_AUDIO_STREAM_PAUSED);
        LNV_CHECK_EQ_INT(fw_state_(&w, p) == LNV_AUDIO_STREAM_ENDED, off == 0u);
        LNV_CHECK_EQ_INT(w.ended_n, off == 0u ? 1u : 0u);
        fw_render_(&w, block, 2u);
        LNV_CHECK_EQ_INT(fw_state_(&w, n), LNV_AUDIO_STREAM_PLAYING);
        LNV_CHECK_EQ_INT(fw_state_(&w, p), LNV_AUDIO_STREAM_ENDED);
        LNV_CHECK_EQ_INT(w.ended_n, 1u);
        LNV_CHECK_EQ_U64(w.ended_id[0], p.id);
        if (!fw_is_codes_(&w, 0u, 1u, ch, 0u, seam) || !fw_is_codes_(&w, seam, 2u, 2u, 0u, w.n - seam)) {
            printf("  block %u, seam at %u, kind %u, order %u\n", block, seam, kind, order);
            lnv_test_fail(__FILE__, __LINE__, "seam");
        }
        LNV_CHECK_EQ_INT(w.underruns, 0u);
        fw_close_(&w);
    }
}

/* Different rates and channel counts. `next` begins on the first output frame that is not before the end of `prev`, and
 * from there on sounds as it does alone. */
static void test_follow_other_formats(void)
{
    static const struct { uint32_t dev, prev, prev_ch, next, next_ch; } k[7] = {
        { 48000u, 44100u, 2u, 48000u, 2u }, { 48000u, 48000u, 2u, 44100u, 2u }, { 96000u, 48000u, 2u, 96000u, 2u },
        { 48000u, 96000u, 2u, 48000u, 2u }, { 48000u, 44100u, 1u, 44100u, 2u }, { 44100u, 48000u, 2u, 96000u, 1u },
        { 48000u, 48000u, 2u, 192000u, 2u } };
    uint32_t i, b, where, kind;
    for (i = 0u; i < 7u; i++) {
        float *pa = fw_alone_(k[i].dev, k[i].prev, k[i].prev_ch, 11u, 30000u, 16384u);
        float *na = fw_alone_(k[i].dev, k[i].next, k[i].next_ch, 12u, 30000u, 6144u);
        LNV_REQUIRE(pa != NULL && na != NULL);
        for (b = 0u; b < 3u; b++) for (where = 0u; where < 3u; where++) for (kind = 0u; kind < 2u; kind++) {
            uint32_t block = g_blocks[b];
            uint32_t off = where == 0u ? 0u : where == 1u ? block / 2u : block - 1u;
            uint32_t frame = 3000u, seam = 0u;
            float *want;
            LnvAudioStream p, n;
            Fw_ w;
            /* A source frame whose place in the output falls where the case wants it. */
            for (; frame < 6000u; frame++) {
                seam = (uint32_t)(((uint64_t)frame * k[i].dev + k[i].prev - 1u) / k[i].prev);
                if (seam % block == off || (k[i].dev == k[i].prev * 2u && seam % block + 1u == off)) break;
            }
            LNV_CHECK(frame < 6000u);
            /* Within one output frame of the time that was asked for. */
            LNV_CHECK(fabs((double)seam / k[i].dev - (double)frame / k[i].prev) * k[i].dev < 1.0);
            LNV_REQUIRE(fw_open_(&w, k[i].dev, LNV_AUDIO_MODE_STANDARD));
            p = fw_stream_(&w, k[i].prev, k[i].prev_ch);
            n = fw_stream_(&w, k[i].next, k[i].next_ch);
            fw_write_noise_(&w, p, k[i].prev_ch, 11u, kind == 0u ? 30000u : frame);
            fw_write_noise_(&w, n, k[i].next_ch, 12u, 30000u);
            if (kind == 1u) LNV_CHECK_EQ_INT(lnv_audio_stream_mark_eos(w.out, p), LNV_OK);
            LNV_CHECK_EQ_INT(fw_follow_(&w, n, p, kind == 0u ? frame : UINT64_MAX, 0, LNV_AUDIO_FADE_EQUAL_POWER), LNV_OK);
            LNV_CHECK_EQ_INT(lnv_audio_stream_play(w.out, p), LNV_OK);
            fw_render_(&w, block, (seam + 4000u) / block);
            want = (float *)malloc((size_t)w.n * 2u * sizeof(float));
            LNV_REQUIRE(want != NULL);
            memcpy(want, pa, (size_t)seam * 2u * sizeof(float));
            memcpy(want + (size_t)seam * 2u, na, (size_t)(w.n - seam) * 2u * sizeof(float));
            {
                /* The end of a file: past it the filter sees silence instead of more sound, so the last frames differ
                 * from the longer file by what the filter reaches. */
                uint32_t reach = kind == 1u && k[i].prev != k[i].dev ? 400u : 0u;
                uint32_t d1 = fw_differs_(w.heard, want, seam - reach, 1e-6f);
                uint32_t d2 = fw_differs_(w.heard + (size_t)seam * 2u, want + (size_t)seam * 2u, w.n - seam, 1e-6f);
                if (d1 != UINT32_MAX || d2 != UINT32_MAX) {
                    printf("  %u -> %u on %u, block %u, seam %u, kind %u: differs at %d, after the seam at %d\n", k[i].prev,
                           k[i].next, k[i].dev, block, seam, kind, (int)d1, (int)d2);
                    lnv_test_fail(__FILE__, __LINE__, "seam");
                }
            }
            LNV_CHECK_EQ_INT(w.underruns, 0u);
            LNV_CHECK_EQ_INT(w.ended_n, 1u);
            free(want);
            fw_close_(&w);
        }
        free(pa);
        free(na);
    }
}

/* The stream after next: the middle one may be shorter than a block, and may wait itself when it is given a follower. */
static void test_follow_chain(void)
{
    uint32_t len, order, overlap;
    static const uint32_t lens[3] = { 20u, 700u, 3000u };
    for (len = 0u; len < 3u; len++) for (order = 0u; order < 6u; order++) for (overlap = 0u; overlap < 2u; overlap++) {
        LnvAudioStream s[3];
        uint32_t i, l = lens[len], first = 1000u;
        /* Every order of the slots: 012 021 102 120 201 210. */
        static const uint8_t made[6][3] = { { 0, 1, 2 }, { 0, 2, 1 }, { 1, 0, 2 }, { 1, 2, 0 }, { 2, 0, 1 }, { 2, 1, 0 } };
        Fw_ w;
        LNV_REQUIRE(fw_open_(&w, 48000u, LNV_AUDIO_MODE_STANDARD));
        for (i = 0u; i < 3u; i++) s[made[order][i]] = fw_stream_(&w, 48000u, 2u);
        fw_write_codes_(&w, s[0], 1u, 2u, 0u, first);
        fw_write_codes_(&w, s[1], 2u, 2u, 0u, l);
        fw_write_codes_(&w, s[2], 3u, 2u, 0u, 6000u);
        LNV_CHECK_EQ_INT(lnv_audio_stream_mark_eos(w.out, s[0]), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_audio_stream_mark_eos(w.out, s[1]), LNV_OK);
        LNV_CHECK_EQ_INT(fw_follow_(&w, s[2], s[1], UINT64_MAX, 0, LNV_AUDIO_FADE_LINEAR), LNV_OK);
        /* With an overlap as long as the end of the first: the middle one fades in and still has its own end. */
        LNV_CHECK_EQ_INT(overlap == 0u ? fw_follow_(&w, s[1], s[0], UINT64_MAX, 0, LNV_AUDIO_FADE_LINEAR)
                                       : fw_follow_(&w, s[1], s[0], first - 48u, 1000000, LNV_AUDIO_FADE_LINEAR), LNV_OK);
        LNV_CHECK_EQ_INT(fw_follow_(&w, s[0], s[2], UINT64_MAX, 0, LNV_AUDIO_FADE_LINEAR), LNV_ERR_PRECONDITION);
        LNV_CHECK_EQ_INT(lnv_audio_stream_play(w.out, s[0]), LNV_OK);
        fw_render_(&w, 512u, 10u);
        if (overlap == 0u) {
            LNV_CHECK(fw_is_codes_(&w, 0u, 1u, 2u, 0u, first));
            LNV_CHECK(fw_is_codes_(&w, first, 2u, 2u, 0u, l));
            LNV_CHECK(fw_is_codes_(&w, first + l, 3u, 2u, 0u, w.n - first - l));
        } else {
            LNV_CHECK(fw_is_codes_(&w, 0u, 1u, 2u, 0u, first - 48u));
            /* The first is still fading out when the third takes over from a middle one that is shorter than that. */
            for (i = l; i < 48u; i++) {
                LNV_CHECK_NEAR(w.heard[(first - 48u + i) * 2u], (double)fw_code_(3u, i - l, 0u)
                               + (1.0 - ((double)i + 0.5) / 48.0) * (double)fw_code_(1u, first - 48u + i, 0u), 1e-6);
            }
            i = l < 48u ? 48u - l : 0u;
            LNV_CHECK(fw_is_codes_(&w, first - 48u + l + i, 3u, 2u, i, 500u));
        }
        LNV_CHECK_EQ_INT(w.ended_n, 2u);
        LNV_CHECK_EQ_INT(w.underruns, 0u);
        fw_close_(&w);
    }
}

/* A stream can be used again: A, B after A, A after B and so on. */
static void test_follow_back_and_forth(void)
{
    LnvAudioStream s[2];
    uint32_t i, at = 0u, len[6] = { 1500u, 2000u, 777u, 1024u, 3000u, 600u };
    Fw_ w;
    LNV_REQUIRE(fw_open_(&w, 48000u, LNV_AUDIO_MODE_STANDARD));
    s[0] = fw_stream_(&w, 48000u, 2u);
    s[1] = fw_stream_(&w, 48000u, 2u);
    fw_write_codes_(&w, s[0], 1u, 2u, 0u, len[0]);
    LNV_CHECK_EQ_INT(lnv_audio_stream_mark_eos(w.out, s[0]), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_audio_stream_play(w.out, s[0]), LNV_OK);
    for (i = 1u; i < 6u; i++) {
        LnvAudioStream n = s[i % 2u], p = s[(i + 1u) % 2u];
        LNV_CHECK_EQ_INT(lnv_audio_stream_seek_reset(w.out, n, 0), LNV_OK);
        fw_write_codes_(&w, n, i + 1u, 2u, 0u, len[i]);
        LNV_CHECK_EQ_INT(lnv_audio_stream_mark_eos(w.out, n), LNV_OK);
        LNV_CHECK_EQ_INT(fw_follow_(&w, n, p, UINT64_MAX, 0, LNV_AUDIO_FADE_LINEAR), LNV_OK);
        while (fw_state_(&w, p) != LNV_AUDIO_STREAM_ENDED && w.n < 20000u) fw_render_(&w, 100u, 1u);
    }
    fw_render_(&w, 100u, 10u);
    for (i = 0u; i < 6u; i++) {
        LNV_CHECK(fw_is_codes_(&w, at, i + 1u, 2u, 0u, len[i]));
        at += len[i];
    }
    LNV_CHECK(fw_is_silent_(&w, at, w.n - at));
    LNV_CHECK_EQ_INT(w.ended_n, 6u);
    fw_close_(&w);
}

/* ==== Overlap ================================================================================= */

/* The two curves, frame by frame: `prev` is 1 on the left and `next` 1 on the right. */
static void test_follow_curves(void)
{
    uint32_t b, curve, over;
    static const uint32_t overs[4] = { 1u, 480u, 2205u, 9600u };
    for (b = 0u; b < 3u; b++) for (curve = 0u; curve < 2u; curve++) for (over = 0u; over < 4u; over++) {
        uint32_t len = overs[over], at = 1700u, i, written = 0u;
        float *pcm = (float *)calloc(20000u * 2u, sizeof(float));
        LnvAudioStream p, n;
        double worst = 0.0;
        Fw_ w;
        LNV_REQUIRE(pcm != NULL && fw_open_(&w, 48000u, LNV_AUDIO_MODE_STANDARD));
        p = fw_stream_(&w, 48000u, 2u);
        n = fw_stream_(&w, 48000u, 2u);
        for (i = 0u; i < 20000u; i++) pcm[i * 2u] = 1.0f;
        LNV_CHECK_EQ_INT(lnv_audio_stream_write_pcm(w.out, p, pcm, 20000u, &written), LNV_OK);
        for (i = 0u; i < 20000u; i++) { pcm[i * 2u] = 0.0f; pcm[i * 2u + 1u] = 1.0f; }
        LNV_CHECK_EQ_INT(lnv_audio_stream_write_pcm(w.out, n, pcm, 20000u, &written), LNV_OK);
        /* The volume of each multiplies its curve, and `next` has its own from the first frame. */
        LNV_CHECK_EQ_INT(lnv_audio_stream_set_gain(w.out, n, 0.5f), LNV_OK);
        LNV_CHECK_EQ_INT(fw_follow_(&w, n, p, at, (int64_t)len * 1000000000 / 48000 + 1, curve), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_audio_stream_play(w.out, p), LNV_OK);
        fw_render_(&w, g_blocks[b], 15000u / g_blocks[b]);
        for (i = 0u; i < w.n; i++) {
            double t = i < at ? 0.0 : i >= at + len ? 1.0 : ((double)(i - at) + 0.5) / (double)len;
            double l = curve == LNV_AUDIO_FADE_LINEAR ? 1.0 - t : cos(t * 1.57079632679489662);
            double r = curve == LNV_AUDIO_FADE_LINEAR ? t : sin(t * 1.57079632679489662);
            double d = fabs((double)w.heard[i * 2u] - (i >= at + len ? 0.0 : l)) + fabs((double)w.heard[i * 2u + 1u] - 0.5 * r);
            if (d > worst) worst = d;
        }
        /* One nanosecond more was asked for than the frames take: that shows when they are few. */
        if (worst > 2e-6 + 3e-5 / len) printf("  block %u, curve %u, %u frames: off by %.3g\n", g_blocks[b], curve, len, worst);
        LNV_CHECK(worst <= 2e-6 + 3e-5 / len);
        LNV_CHECK_EQ_INT(fw_state_(&w, p), LNV_AUDIO_STREAM_ENDED);
        LNV_CHECK_EQ_INT(w.ended_n, 1u);
        /* Its ring holds more, but it is over: an app that resumes both must not hear it again. */
        LNV_CHECK_EQ_INT(lnv_audio_stream_play(w.out, p), LNV_OK);
        i = w.n;
        fw_render_(&w, g_blocks[b], 2u);
        for (; i < w.n; i++) if (w.heard[i * 2u] != 0.0f) break;
        LNV_CHECK_EQ_INT(i, w.n);
        LNV_CHECK_EQ_INT(fw_state_(&w, p), LNV_AUDIO_STREAM_ENDED);
        {
            LnvAudioPosition pos;
            LNV_CHECK_EQ_INT(lnv_audio_stream_position(w.out, p, &pos), LNV_OK);
            LNV_CHECK_EQ_U64(pos.frames_played, at + len);
            LNV_CHECK_NEAR(pos.content_ns, (double)(at + len) * 1e9 / 48000.0, 1000.0);
            LNV_CHECK_EQ_INT(lnv_audio_stream_position(w.out, n, &pos), LNV_OK);
            LNV_CHECK_NEAR(pos.content_ns, (double)(w.n - at) * 1e9 / 48000.0, 1000.0);
        }
        free(pcm);
        fw_close_(&w);
    }
}

/* RFC-0036 §8, 2: two noises that have nothing to do with each other stay as loud as one, to 0.5 dB; the same signal on
 * both sides keeps its level with the linear curve, frame by frame. */
static void test_follow_loudness(void)
{
    enum { AT = 24000, OVER = 48000, WIN = 4800 };
    uint32_t formats;
    for (formats = 0u; formats < 2u; formats++) {
        LnvAudioStream p, n;
        double alone = 0.0;
        uint32_t i, k;
        Fw_ w;
        LNV_REQUIRE(fw_open_(&w, 48000u, LNV_AUDIO_MODE_STANDARD));
        p = fw_stream_(&w, formats == 0u ? 48000u : 44100u, 2u);
        n = fw_stream_(&w, formats == 0u ? 48000u : 96000u, 2u);
        fw_write_noise_(&w, p, 2u, 3u, 100000u);
        fw_write_noise_(&w, n, 2u, 4u, 130000u);
        LNV_CHECK_EQ_INT(fw_follow_(&w, n, p, formats == 0u ? AT : AT * 441u / 480u, 1000000000,
                                    LNV_AUDIO_FADE_EQUAL_POWER), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_audio_stream_play(w.out, p), LNV_OK);
        fw_render_(&w, 441u, 180u);
        for (i = 0u; i < AT * 2u; i++) alone += (double)w.heard[i] * (double)w.heard[i];
        alone /= (double)AT;
        /* The resampler takes the top of the band away, more of it at 96 kHz: only the first case compares power. */
        for (k = 0u; formats == 0u && k < OVER / WIN; k++) {
            double sum = 0.0, db;
            for (i = 0u; i < WIN * 2u; i++) {
                double v = (double)w.heard[(AT + k * WIN) * 2u + i];
                sum += v * v;
            }
            db = 10.0 * log10(sum / (double)WIN / alone);
            if (fabs(db) > 0.5) printf("  part %u of the overlap: %.2f dB\n", k, db);
            LNV_CHECK(fabs(db) <= 0.5);
        }
        LNV_CHECK_EQ_INT(w.ended_n, 1u);
        LNV_CHECK_EQ_INT(w.underruns, 0u);
        fw_close_(&w);
    }
    {
        LnvAudioStream p, n;
        float *pcm = (float *)malloc(80000u * 2u * sizeof(float));
        uint32_t written = 0u, d;
        Fw_ w;
        LNV_REQUIRE(pcm != NULL && fw_open_(&w, 48000u, LNV_AUDIO_MODE_STANDARD));
        fw_noise_(pcm, 80000u, 2u, 5u, 0.5f);
        p = fw_stream_(&w, 48000u, 2u);
        n = fw_stream_(&w, 48000u, 2u);
        LNV_CHECK_EQ_INT(lnv_audio_stream_write_pcm(w.out, p, pcm, 72001u, &written), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_audio_stream_write_pcm(w.out, n, pcm + AT * 2u, 80000u - AT, &written), LNV_OK);
        LNV_CHECK_EQ_INT(fw_follow_(&w, n, p, AT, 1000000000, LNV_AUDIO_FADE_LINEAR), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_audio_stream_play(w.out, p), LNV_OK);
        fw_render_(&w, 1024u, 75u);
        d = fw_differs_(w.heard, pcm, w.n, 1e-6f);
        if (d != UINT32_MAX) printf("  level changes at frame %u\n", d);
        LNV_CHECK_EQ_U64(d, UINT32_MAX);
        free(pcm);
        fw_close_(&w);
    }
}

/* `prev` ends in the middle of the overlap: `next` goes on along its curve. */
static void test_follow_overlap_past_the_end(void)
{
    LnvAudioStream p, n;
    uint32_t i;
    Fw_ w;
    LNV_REQUIRE(fw_open_(&w, 48000u, LNV_AUDIO_MODE_STANDARD));
    p = fw_stream_(&w, 48000u, 2u);
    n = fw_stream_(&w, 48000u, 2u);
    fw_write_codes_(&w, p, 1u, 2u, 0u, 2000u);
    fw_write_codes_(&w, n, 2u, 2u, 0u, 20000u);
    LNV_CHECK_EQ_INT(lnv_audio_stream_mark_eos(w.out, p), LNV_OK);
    LNV_CHECK_EQ_INT(fw_follow_(&w, n, p, 1500u, 100000000, LNV_AUDIO_FADE_LINEAR), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_audio_stream_play(w.out, p), LNV_OK);
    fw_render_(&w, 512u, 20u);
    for (i = 1500u; i < 1500u + 4800u; i += 97u) {
        double t = ((double)(i - 1500u) + 0.5) / 4800.0;
        double want = t * (double)fw_code_(2u, i - 1500u, 0u) + (i < 2000u ? (1.0 - t) * (double)fw_code_(1u, i, 0u) : 0.0);
        LNV_CHECK_NEAR(w.heard[i * 2u], want, 1e-6);
    }
    LNV_CHECK(fw_is_codes_(&w, 6300u, 2u, 2u, 4800u, 3000u));
    LNV_CHECK_EQ_INT(w.ended_n, 1u);
    fw_close_(&w);
}

/* A seek or a stop during the overlap: that stream leaves its fade, the other goes on. */
static void test_follow_seek_in_the_overlap(void)
{
    uint32_t what;
    for (what = 0u; what < 3u; what++) {
        LnvAudioStream p, n;
        uint32_t i, at = 512u * 5u;
        Fw_ w;
        LNV_REQUIRE(fw_open_(&w, 48000u, LNV_AUDIO_MODE_STANDARD));
        p = fw_stream_(&w, 48000u, 2u);
        n = fw_stream_(&w, 48000u, 2u);
        fw_write_codes_(&w, p, 1u, 2u, 0u, 30000u);
        fw_write_codes_(&w, n, 2u, 2u, 0u, 30000u);
        LNV_CHECK_EQ_INT(fw_follow_(&w, n, p, 1000u, 500000000, LNV_AUDIO_FADE_LINEAR), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_audio_stream_play(w.out, p), LNV_OK);
        fw_render_(&w, 512u, 5u);
        if (what == 0u) LNV_CHECK_EQ_INT(lnv_audio_stream_stop(w.out, p), LNV_OK);
        if (what != 2u) {
            LNV_CHECK_EQ_INT(lnv_audio_stream_seek_reset(w.out, n, 1000000000), LNV_OK);
            fw_write_codes_(&w, n, 3u, 2u, 0u, 20000u);
        } else {
            LNV_CHECK_EQ_INT(lnv_audio_stream_seek_reset(w.out, p, 1000000000), LNV_OK);
            fw_write_codes_(&w, p, 3u, 2u, 0u, 20000u);
        }
        fw_render_(&w, 512u, 4u);
        for (i = at + 300u; i < at + 2048u; i += 31u) { /* after the 5 ms ramps */
            double t = ((double)(i - 1000u) + 0.5) / 24000.0;
            double want = (double)fw_code_(3u, i - at, 0u);
            if (what == 1u) want += (1.0 - t) * (double)fw_code_(1u, i, 0u);
            if (what == 2u) want += t * (double)fw_code_(2u, i - 1000u, 0u);
            LNV_CHECK_NEAR(w.heard[i * 2u], want, 1e-6);
        }
        LNV_CHECK_EQ_INT(fw_state_(&w, n), LNV_AUDIO_STREAM_PLAYING);
        LNV_CHECK_EQ_INT(fw_state_(&w, p), what == 0u ? LNV_AUDIO_STREAM_STOPPED : LNV_AUDIO_STREAM_PLAYING);
        fw_close_(&w);
    }
}

/* ==== Calling it off, waiting, errors ========================================================= */

/* What is done to one of the two before the seam decides whether `next` is heard. */
static void test_follow_called_off(void)
{
    enum { SEEK_PREV, STOP_PREV, DESTROY_PREV, STOP_NEXT, DESTROY_NEXT, SEEK_NEXT, PAUSE_PREV, REPLACE, CASES };
    uint32_t what, late;
    for (what = 0u; what < (uint32_t)CASES; what++) for (late = 0u; late < 2u; late++) {
        LnvAudioStream p, n, other = { 0u };
        Fw_ w;
        LNV_REQUIRE(fw_open_(&w, 48000u, LNV_AUDIO_MODE_STANDARD));
        n = fw_stream_(&w, 48000u, 2u);
        p = fw_stream_(&w, 48000u, 2u);
        fw_write_codes_(&w, p, 1u, 2u, 0u, 2000u);
        fw_write_codes_(&w, n, 2u, 2u, 0u, 9000u);
        LNV_CHECK_EQ_INT(lnv_audio_stream_mark_eos(w.out, p), LNV_OK);
        LNV_CHECK_EQ_INT(fw_follow_(&w, n, p, UINT64_MAX, 0, LNV_AUDIO_FADE_LINEAR), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_audio_stream_play(w.out, p), LNV_OK);
        fw_render_(&w, 100u, late == 0u ? 0u : 10u); /* in the same drain of the commands, or some blocks later */
        switch (what) {
        case SEEK_PREV:
            LNV_CHECK_EQ_INT(lnv_audio_stream_seek_reset(w.out, p, 0), LNV_OK);
            fw_write_codes_(&w, p, 3u, 2u, 0u, 3000u);
            LNV_CHECK_EQ_INT(lnv_audio_stream_mark_eos(w.out, p), LNV_OK);
            break;
        case STOP_PREV: LNV_CHECK_EQ_INT(lnv_audio_stream_stop(w.out, p), LNV_OK); break;
        case DESTROY_PREV:
            lnv_audio_stream_destroy(w.out, p);
            /* The new stream gets the same slot, and is another one all the same. */
            other = fw_stream_(&w, 48000u, 2u);
            LNV_CHECK_EQ_INT(lnv_audio_handle_slot_(other.id), lnv_audio_handle_slot_(p.id));
            fw_write_codes_(&w, other, 3u, 2u, 0u, 500u);
            LNV_CHECK_EQ_INT(lnv_audio_stream_mark_eos(w.out, other), LNV_OK);
            LNV_CHECK_EQ_INT(lnv_audio_stream_play(w.out, other), LNV_OK);
            LNV_CHECK_EQ_INT(fw_follow_(&w, n, p, UINT64_MAX, 0, LNV_AUDIO_FADE_LINEAR), LNV_ERR_STALE_HANDLE);
            break;
        case STOP_NEXT: LNV_CHECK_EQ_INT(lnv_audio_stream_stop(w.out, n), LNV_OK); break;
        case DESTROY_NEXT:
            lnv_audio_stream_destroy(w.out, n);
            other = fw_stream_(&w, 48000u, 2u);
            fw_write_codes_(&w, other, 3u, 2u, 0u, 500u);
            /* The place behind `prev` is free again. */
            LNV_CHECK_EQ_INT(fw_follow_(&w, other, p, UINT64_MAX, 0, LNV_AUDIO_FADE_LINEAR), LNV_OK);
            break;
        case SEEK_NEXT:
            LNV_CHECK_EQ_INT(lnv_audio_stream_seek_reset(w.out, n, 0), LNV_OK);
            fw_write_codes_(&w, n, 3u, 2u, 0u, 5000u);
            break;
        case PAUSE_PREV: LNV_CHECK_EQ_INT(lnv_audio_stream_pause(w.out, p), LNV_OK); break;
        default:
            LNV_CHECK_EQ_INT(fw_follow_(&w, n, p, 1800u, 0, LNV_AUDIO_FADE_LINEAR), LNV_OK);
            break;
        }
        fw_render_(&w, 100u, 60u);
        if (what == (uint32_t)DESTROY_NEXT) {
            LNV_CHECK(fw_is_codes_(&w, 0u, 1u, 2u, 0u, 2000u));
            LNV_CHECK(fw_is_codes_(&w, 2000u, 3u, 2u, 0u, 500u));
        } else if (what == (uint32_t)SEEK_NEXT) {
            LNV_CHECK(fw_is_codes_(&w, 0u, 1u, 2u, 0u, 2000u));
            LNV_CHECK(fw_is_codes_(&w, 2000u, 3u, 2u, 0u, 3000u));
            LNV_CHECK_EQ_INT(fw_state_(&w, n), LNV_AUDIO_STREAM_PLAYING);
        } else if (what == (uint32_t)REPLACE) {
            LNV_CHECK(fw_is_codes_(&w, 0u, 1u, 2u, 0u, 1800u));
            LNV_CHECK(fw_is_codes_(&w, 1800u, 2u, 2u, 0u, 3000u));
        } else if (what == (uint32_t)PAUSE_PREV) {
            LNV_CHECK_EQ_INT(fw_state_(&w, n), LNV_AUDIO_STREAM_PAUSED);
            LNV_CHECK(fw_is_silent_(&w, w.n - 4000u, 4000u));
            LNV_CHECK_EQ_INT(lnv_audio_stream_play(w.out, p), LNV_OK);
            fw_render_(&w, 100u, 30u);
            LNV_CHECK_EQ_INT(fw_state_(&w, n), LNV_AUDIO_STREAM_PLAYING);
            LNV_CHECK(fw_is_codes_(&w, w.n - (late == 0u ? 1000u : 2000u), 2u, 2u, 0u, 900u));
        } else {
            LNV_CHECK_EQ_INT(fw_state_(&w, n), what == (uint32_t)STOP_NEXT ? LNV_AUDIO_STREAM_STOPPED
                                                                           : LNV_AUDIO_STREAM_PAUSED);
            LNV_CHECK(fw_is_silent_(&w, w.n - 1000u, 1000u));
            /* It was only called off: `next` still has its sound, unless it was stopped, and can follow again. */
            if (what == (uint32_t)SEEK_PREV || what == (uint32_t)STOP_PREV) {
                uint32_t at = w.n;
                LNV_CHECK_EQ_INT(lnv_audio_stream_seek_reset(w.out, p, 0), LNV_OK);
                fw_write_codes_(&w, p, 4u, 2u, 0u, 700u);
                LNV_CHECK_EQ_INT(fw_follow_(&w, n, p, 650u, 0, LNV_AUDIO_FADE_LINEAR), LNV_OK);
                LNV_CHECK_EQ_INT(lnv_audio_stream_play(w.out, p), LNV_OK);
                fw_render_(&w, 100u, 20u);
                LNV_CHECK(fw_is_codes_(&w, at + 650u, 2u, 2u, 0u, 1000u));
            }
        }
        fw_close_(&w);
    }
}

/* Called off, and played on its own right away: the audio thread sees all of it in one block. */
static void test_follow_called_off_and_played(void)
{
    uint32_t what;
    for (what = 0u; what < 3u; what++) {
        LnvAudioStream p, n;
        uint32_t at;
        Fw_ w;
        LNV_REQUIRE(fw_open_(&w, 48000u, LNV_AUDIO_MODE_STANDARD));
        p = fw_stream_(&w, 48000u, 2u);
        n = fw_stream_(&w, 48000u, 2u);
        fw_write_codes_(&w, n, 2u, 2u, 0u, 3000u);
        LNV_CHECK_EQ_INT(lnv_audio_stream_follow(w.out, n, p, NULL), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_audio_stream_play(w.out, p), LNV_OK);
        fw_render_(&w, 100u, 3u);
        LNV_CHECK_EQ_INT(lnv_audio_stream_pause(w.out, n), LNV_OK);
        if (what == 0u) lnv_audio_stream_destroy(w.out, p);
        if (what == 1u) LNV_CHECK_EQ_INT(lnv_audio_stream_stop(w.out, p), LNV_OK);
        if (what == 2u) LNV_CHECK_EQ_INT(lnv_audio_stream_seek_reset(w.out, p, 0), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_audio_stream_play(w.out, n), LNV_OK);
        at = w.n;
        fw_render_(&w, 100u, 5u);
        LNV_CHECK_EQ_INT(fw_state_(&w, n), LNV_AUDIO_STREAM_PLAYING);
        LNV_CHECK(fw_is_codes_(&w, at, 2u, 2u, 0u, 500u));
        fw_close_(&w);
    }
}

/* `prev` fades out for one stream while a second one already waits for a frame that its ring does not reach any more:
 * the second one begins where the fade is over, in the middle of a block. */
static void test_follow_dry_in_the_overlap(void)
{
    LnvAudioStream p, a, b;
    Fw_ w;
    LNV_REQUIRE(fw_open_(&w, 48000u, LNV_AUDIO_MODE_STANDARD));
    p = fw_stream_(&w, 48000u, 2u);
    a = fw_stream_(&w, 48000u, 2u);
    b = fw_stream_(&w, 48000u, 2u);
    fw_write_codes_(&w, p, 1u, 2u, 0u, 1000u);
    fw_write_codes_(&w, b, 2u, 2u, 0u, 3000u);
    LNV_CHECK_EQ_INT(fw_follow_(&w, a, p, 500u, 100000000, LNV_AUDIO_FADE_LINEAR), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_audio_stream_play(w.out, p), LNV_OK);
    fw_render_(&w, 1024u, 2u);
    LNV_CHECK_EQ_INT(lnv_audio_stream_pause(w.out, a), LNV_OK);
    LNV_CHECK_EQ_INT(fw_follow_(&w, b, p, 1100u, 0, LNV_AUDIO_FADE_LINEAR), LNV_OK);
    fw_render_(&w, 1024u, 5u);
    LNV_CHECK_EQ_INT(fw_state_(&w, p), LNV_AUDIO_STREAM_ENDED);
    LNV_CHECK(fw_is_silent_(&w, 2048u, 500u + 4800u - 2048u));
    LNV_CHECK(fw_is_codes_(&w, 500u + 4800u, 2u, 2u, 0u, 1000u));
    fw_close_(&w);
}

/* However `prev` came to its end: play and pause do not wake it, and say nothing about it again. */
static void test_follow_prev_stays_ended(void)
{
    uint32_t kind;
    for (kind = 0u; kind < 4u; kind++) {
        LnvAudioStream p, n;
        LnvAudioPosition pos;
        Fw_ w;
        LNV_REQUIRE(fw_open_(&w, 48000u, LNV_AUDIO_MODE_STANDARD));
        p = fw_stream_(&w, 48000u, 2u);
        n = fw_stream_(&w, 48000u, 2u);
        fw_write_codes_(&w, p, 1u, 2u, 0u, 1000u);
        fw_write_codes_(&w, n, 2u, 2u, 0u, 9000u);
        LNV_CHECK_EQ_INT(lnv_audio_stream_mark_eos(w.out, p), LNV_OK);
        /* its last frame; a frame before that; an overlap that is longer than what is left; ended before the call */
        if (kind == 0u) LNV_CHECK_EQ_INT(lnv_audio_stream_follow(w.out, n, p, NULL), LNV_OK);
        if (kind == 1u) LNV_CHECK_EQ_INT(fw_follow_(&w, n, p, 700u, 0, LNV_AUDIO_FADE_LINEAR), LNV_OK);
        if (kind == 2u) LNV_CHECK_EQ_INT(fw_follow_(&w, n, p, 700u, 100000000, LNV_AUDIO_FADE_LINEAR), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_audio_stream_play(w.out, p), LNV_OK);
        fw_render_(&w, 300u, 5u);
        if (kind == 3u) {
            LNV_CHECK_EQ_INT(lnv_audio_stream_follow(w.out, n, p, NULL), LNV_OK);
            fw_render_(&w, 300u, 1u);
        }
        LNV_CHECK_EQ_INT(fw_state_(&w, p), LNV_AUDIO_STREAM_ENDED);
        LNV_CHECK_EQ_INT(w.ended_n, 1u);
        LNV_CHECK_EQ_INT(lnv_audio_stream_play(w.out, p), LNV_OK);
        fw_render_(&w, 300u, 2u);
        LNV_CHECK_EQ_INT(lnv_audio_stream_play(w.out, p), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_audio_stream_pause(w.out, p), LNV_OK);
        fw_render_(&w, 300u, 2u);
        LNV_CHECK_EQ_INT(fw_state_(&w, p), LNV_AUDIO_STREAM_ENDED);
        LNV_CHECK_EQ_INT(w.ended_n, 1u);
        LNV_CHECK_EQ_INT(fw_state_(&w, n), LNV_AUDIO_STREAM_PLAYING);
        /* No tail of it either, when it is stopped right after a block that ended with it. */
        if (kind == 2u) {
            LnvAudioStream q = fw_stream_(&w, 48000u, 2u), r = fw_stream_(&w, 48000u, 2u);
            LNV_CHECK_EQ_INT(lnv_audio_stream_stop(w.out, n), LNV_OK);
            fw_render_(&w, 300u, 1u);
            fw_write_codes_(&w, q, 3u, 2u, 0u, 300u);
            LNV_CHECK_EQ_INT(lnv_audio_stream_mark_eos(w.out, q), LNV_OK);
            LNV_CHECK_EQ_INT(fw_follow_(&w, r, q, 300u, 100000000, LNV_AUDIO_FADE_LINEAR), LNV_OK);
            LNV_CHECK_EQ_INT(lnv_audio_stream_play(w.out, q), LNV_OK);
            fw_render_(&w, 300u, 1u);
            LNV_CHECK_EQ_INT(lnv_audio_stream_stop(w.out, q), LNV_OK);
            fw_render_(&w, 300u, 1u);
            LNV_CHECK(fw_is_silent_(&w, w.n - 300u, 300u));
        }
        /* Until it is told where to go on. */
        LNV_CHECK_EQ_INT(lnv_audio_stream_seek_reset(w.out, p, 0), LNV_OK);
        fw_write_codes_(&w, p, 1u, 2u, 0u, 1000u);
        LNV_CHECK_EQ_INT(lnv_audio_stream_play(w.out, p), LNV_OK);
        fw_render_(&w, 300u, 1u);
        LNV_CHECK_EQ_INT(fw_state_(&w, p), LNV_AUDIO_STREAM_PLAYING);
        memset(&pos, 0, sizeof(pos));
        LNV_CHECK_EQ_INT(lnv_audio_stream_position(w.out, p, &pos), LNV_OK);
        LNV_CHECK_EQ_INT(pos.frames_played, kind == 1u ? 700u + 300u : 1000u + 300u);
        fw_close_(&w);
    }
}

/* An app pauses and resumes both, in either order, and the seam falls between the two commands. */
static void test_follow_pause_both(void)
{
    uint32_t order, over;
    for (order = 0u; order < 4u; order++) for (over = 0u; over < 2u; over++) {
        LnvAudioStream p, n;
        uint32_t heard_at;
        Fw_ w;
        LNV_REQUIRE(fw_open_(&w, 48000u, LNV_AUDIO_MODE_STANDARD));
        p = fw_stream_(&w, 48000u, 2u);
        n = fw_stream_(&w, 48000u, 2u);
        fw_write_codes_(&w, p, 1u, 2u, 0u, 1050u + over * 480u);
        fw_write_codes_(&w, n, 2u, 2u, 0u, 9000u);
        LNV_CHECK_EQ_INT(lnv_audio_stream_mark_eos(w.out, p), LNV_OK);
        LNV_CHECK_EQ_INT(over == 0u ? fw_follow_(&w, n, p, UINT64_MAX, 0, LNV_AUDIO_FADE_LINEAR)
                                    : fw_follow_(&w, n, p, 1050u, 10000000, LNV_AUDIO_FADE_LINEAR), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_audio_stream_play(w.out, p), LNV_OK);
        fw_render_(&w, 100u, 10u); /* 50 frames before the seam */
        LNV_CHECK_EQ_INT(lnv_audio_stream_pause(w.out, (order & 1u) == 0u ? n : p), LNV_OK);
        fw_render_(&w, 100u, 1u);
        LNV_CHECK_EQ_INT(lnv_audio_stream_pause(w.out, (order & 1u) == 0u ? p : n), LNV_OK);
        fw_render_(&w, 100u, 20u);
        LNV_CHECK_EQ_INT(fw_state_(&w, n), LNV_AUDIO_STREAM_PAUSED);
        LNV_CHECK(fw_is_silent_(&w, w.n - 1000u, 1000u));
        heard_at = w.n;
        LNV_CHECK_EQ_INT(lnv_audio_stream_play(w.out, (order & 2u) == 0u ? n : p), LNV_OK);
        fw_render_(&w, 100u, 1u);
        LNV_CHECK_EQ_INT(lnv_audio_stream_play(w.out, (order & 2u) == 0u ? p : n), LNV_OK);
        fw_render_(&w, 100u, 40u);
        LNV_CHECK_EQ_INT(fw_state_(&w, n), LNV_AUDIO_STREAM_PLAYING);
        LNV_CHECK_EQ_INT(fw_state_(&w, p), LNV_AUDIO_STREAM_ENDED);
        /* `next` is heard from its first frame, at most two blocks off. */
        {
            uint32_t i, first = 0u;
            for (i = heard_at + 1000u; i < heard_at + 1300u && first == 0u; i++) {
                double f = (double)w.heard[i * 2u] * 2097152.0 - 131072.0 - 1.0;
                first = (uint32_t)((double)i - f + 0.5);
            }
            LNV_CHECK(first >= heard_at && first <= heard_at + 300u);
            LNV_CHECK(fw_is_codes_(&w, first + 800u, 2u, 2u, 800u, 1000u));
        }
        LNV_CHECK_EQ_INT(w.ended_n, 1u);
        fw_close_(&w);
    }
}

/* A ring that is empty or runs short is an underrun, as for any stream; nothing that is written is lost. */
static void test_follow_without_data(void)
{
    uint32_t have;
    for (have = 0u; have < 3u; have++) {
        LnvAudioStream p, n;
        uint32_t had = have == 0u ? 0u : 30u;
        Fw_ w;
        LNV_REQUIRE(fw_open_(&w, 48000u, LNV_AUDIO_MODE_STANDARD));
        p = fw_stream_(&w, 48000u, 2u);
        n = fw_stream_(&w, 48000u, 2u);
        fw_write_codes_(&w, p, 1u, 2u, 0u, have == 2u ? 100u : 250u);
        if (had > 0u) fw_write_codes_(&w, n, 2u, 2u, 0u, had);
        LNV_CHECK_EQ_INT(fw_follow_(&w, n, p, 250u, 0, LNV_AUDIO_FADE_LINEAR), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_audio_stream_play(w.out, p), LNV_OK);
        if (have == 2u) { /* `prev` runs dry before the seam: `next` waits for the frame, not for the time */
            fw_render_(&w, 100u, 6u);
            LNV_CHECK_EQ_INT(fw_state_(&w, n), LNV_AUDIO_STREAM_PAUSED);
            LNV_CHECK(fw_is_silent_(&w, 100u, 500u));
            fw_write_codes_(&w, p, 1u, 2u, 100u, 150u);
            fw_render_(&w, 100u, 2u);
            LNV_CHECK(fw_is_codes_(&w, 600u, 1u, 2u, 100u, 150u));
            LNV_CHECK(fw_is_codes_(&w, 750u, 2u, 2u, 0u, had));
        } else {
            fw_render_(&w, 100u, 4u);
            LNV_CHECK(fw_is_codes_(&w, 0u, 1u, 2u, 0u, 250u));
            LNV_CHECK(fw_is_codes_(&w, 250u, 2u, 2u, 0u, had));
            LNV_CHECK(fw_is_silent_(&w, 250u + had, 400u - 250u - had));
            LNV_CHECK(w.underruns >= 1u);
            fw_write_codes_(&w, n, 2u, 2u, had, 500u);
            fw_render_(&w, 100u, 4u);
            LNV_CHECK(fw_is_codes_(&w, 400u, 2u, 2u, had, 400u));
        }
        LNV_CHECK_EQ_INT(fw_state_(&w, n), LNV_AUDIO_STREAM_PLAYING);
        fw_close_(&w);
    }
}

/* Called when `prev` has already ended: at once. When it has read the frame that was asked for: an error. */
static void test_follow_too_late(void)
{
    LnvAudioStream p, n;
    uint32_t at;
    Fw_ w;
    LNV_REQUIRE(fw_open_(&w, 48000u, LNV_AUDIO_MODE_STANDARD));
    p = fw_stream_(&w, 48000u, 2u);
    n = fw_stream_(&w, 48000u, 2u);
    fw_write_codes_(&w, p, 1u, 2u, 0u, 1000u);
    fw_write_codes_(&w, n, 2u, 2u, 0u, 5000u);
    LNV_CHECK_EQ_INT(lnv_audio_stream_play(w.out, p), LNV_OK);
    fw_render_(&w, 100u, 5u);
    LNV_CHECK_EQ_INT(fw_follow_(&w, n, p, 499u, 0, LNV_AUDIO_FADE_LINEAR), LNV_ERR_PRECONDITION);
    LNV_CHECK_EQ_INT(fw_follow_(&w, n, p, 500u, 0, LNV_AUDIO_FADE_LINEAR), LNV_OK); /* the very next frame */
    fw_render_(&w, 100u, 3u);
    LNV_CHECK(fw_is_codes_(&w, 0u, 1u, 2u, 0u, 500u));
    LNV_CHECK(fw_is_codes_(&w, 500u, 2u, 2u, 0u, 300u));
    /* The count starts again at a stop and at a seek_reset. */
    LNV_CHECK_EQ_INT(lnv_audio_stream_stop(w.out, p), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_audio_stream_stop(w.out, n), LNV_OK);
    fw_write_codes_(&w, p, 1u, 2u, 0u, 200u);
    fw_write_codes_(&w, n, 2u, 2u, 0u, 2000u);
    LNV_CHECK_EQ_INT(fw_follow_(&w, n, p, 150u, 0, LNV_AUDIO_FADE_LINEAR), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_audio_stream_play(w.out, p), LNV_OK);
    fw_render_(&w, 300u, 1u); /* the 5 ms tail of the two that were stopped */
    fw_render_(&w, 100u, 3u);
    LNV_CHECK(fw_is_codes_(&w, 1100u, 2u, 2u, 150u, 300u));

    LNV_CHECK_EQ_INT(lnv_audio_stream_seek_reset(w.out, p, 0), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_audio_stream_mark_eos(w.out, p), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_audio_stream_play(w.out, p), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_audio_stream_stop(w.out, n), LNV_OK);
    fw_render_(&w, 300u, 1u);
    LNV_CHECK_EQ_INT(fw_state_(&w, p), LNV_AUDIO_STREAM_ENDED);
    fw_write_codes_(&w, n, 3u, 2u, 0u, 2000u);
    at = w.n;
    LNV_CHECK_EQ_INT(fw_follow_(&w, n, p, UINT64_MAX, 0, LNV_AUDIO_FADE_LINEAR), LNV_OK);
    fw_render_(&w, 100u, 3u);
    LNV_CHECK(fw_is_codes_(&w, at, 3u, 2u, 0u, 300u));
    fw_close_(&w);
}

typedef struct FwThread_ { Fw_ *w; LnvAudioStream next, prev; LnvResult r; } FwThread_;

static void fw_wrong_thread_(void *user)
{
    FwThread_ *t = (FwThread_ *)user;
    t->r = lnv_audio_stream_follow(t->w->out, t->next, t->prev, NULL);
}

static void test_follow_errors(void)
{
    LnvAudioStreamFollowDesc d = lnv_audio_stream_follow_desc_default();
    LnvAudioStream p, n, q, none = { 0u }, gone;
    LnvThread *th = NULL;
    FwThread_ ft;
    uint32_t i;
    Fw_ w;
    LNV_REQUIRE(fw_open_(&w, 48000u, LNV_AUDIO_MODE_STANDARD));
    p = fw_stream_(&w, 48000u, 2u);
    n = fw_stream_(&w, 48000u, 2u);
    q = fw_stream_(&w, 48000u, 2u);
    gone = fw_stream_(&w, 48000u, 2u);
    lnv_audio_stream_destroy(w.out, gone);

    LNV_CHECK_EQ_U64(d.prev_frame, UINT64_MAX);
    LNV_CHECK_EQ_INT(d.overlap_ns, 0);
    LNV_CHECK_EQ_INT(d.curve, LNV_AUDIO_FADE_EQUAL_POWER);
    LNV_CHECK_EQ_INT(lnv_audio_stream_follow(NULL, n, p, &d), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_audio_stream_follow(w.out, none, p, &d), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_audio_stream_follow(w.out, n, none, &d), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_audio_stream_follow(w.out, n, n, &d), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(fw_follow_(&w, n, p, UINT64_MAX, 1, 0u), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(fw_follow_(&w, n, p, 100u, -1, 0u), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(fw_follow_(&w, n, p, 100u, 30000000001, 0u), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(fw_follow_(&w, n, p, 100u, 0, 2u), LNV_ERR_INVALID_ARGUMENT);
    d.size = 2u;
    LNV_CHECK_EQ_INT(lnv_audio_stream_follow(w.out, n, p, &d), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(fw_follow_(&w, n, gone, 100u, 0, 0u), LNV_ERR_STALE_HANDLE);
    LNV_CHECK_EQ_INT(fw_follow_(&w, gone, p, 100u, 0, 0u), LNV_ERR_STALE_HANDLE);
    ft.w = &w; ft.next = n; ft.prev = p; ft.r = LNV_OK;
    LNV_REQUIRE(lnv_thread_create(NULL, fw_wrong_thread_, &ft, "follow", &th) == LNV_OK);
    lnv_thread_join(th);
    LNV_CHECK_EQ_INT(ft.r, LNV_ERR_WRONG_THREAD);

    /* The longest overlap, a frame far away, and one that does not fit after a reset. */
    LNV_CHECK_EQ_INT(fw_follow_(&w, n, p, UINT64_MAX - 1u, 30000000000, 1u), LNV_OK);
    fw_render_(&w, 64u, 2u);
    fw_write_codes_(&w, p, 1u, 2u, 0u, 10u);
    LNV_CHECK_EQ_INT(lnv_audio_stream_seek_reset(w.out, p, 0), LNV_OK);
    LNV_CHECK_EQ_INT(fw_follow_(&w, n, p, UINT64_MAX - 5u, 0, 0u), LNV_ERR_INVALID_ARGUMENT);

    /* One place behind a stream, and no rings. */
    LNV_CHECK_EQ_INT(lnv_audio_stream_follow(w.out, n, p, NULL), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_audio_stream_follow(w.out, q, p, NULL), LNV_ERR_BUSY);
    LNV_CHECK_EQ_INT(lnv_audio_stream_follow(w.out, p, n, NULL), LNV_ERR_PRECONDITION);
    LNV_CHECK_EQ_INT(lnv_audio_stream_follow(w.out, q, n, NULL), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_audio_stream_follow(w.out, p, q, NULL), LNV_ERR_PRECONDITION);
    /* `n` goes behind `q` instead: refused as long as `q` waits for it, whatever it waits for itself. */
    LNV_CHECK_EQ_INT(lnv_audio_stream_follow(w.out, n, q, NULL), LNV_ERR_PRECONDITION);
    LNV_CHECK_EQ_INT(lnv_audio_stream_stop(w.out, q), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_audio_stream_follow(w.out, n, q, NULL), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_audio_stream_follow(w.out, p, n, NULL), LNV_OK);

    /* A full queue: nothing has changed, so the same call works when there is room. */
    LNV_CHECK_EQ_INT(lnv_audio_stream_stop(w.out, n), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_audio_stream_stop(w.out, p), LNV_OK);
    for (i = 0u; i < LNV_AUDIO_CMD_RING_CAP; i++) (void)lnv_audio_stream_set_pan(w.out, q, 0.0f);
    LNV_CHECK_EQ_INT(lnv_audio_stream_follow(w.out, n, p, NULL), LNV_ERR_BUSY);
    fw_render_(&w, 64u, 1u);
    LNV_CHECK_EQ_INT(lnv_audio_stream_follow(w.out, q, p, NULL), LNV_OK);
    fw_close_(&w);

    /* BITPERFECT takes one stream only, so the second handle cannot even be valid. */
    LNV_REQUIRE(fw_open_(&w, 48000u, LNV_AUDIO_MODE_BITPERFECT));
    {
        LnvAudioStreamDesc sd = lnv_audio_stream_desc_default();
        LnvAudioStream only = { 0u }, second = { 0u };
        sd.source_spec.format = LNV_AUDIO_FMT_S16;
        LNV_CHECK_EQ_INT(lnv_audio_stream_create(w.out, &sd, &only), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_audio_stream_create(w.out, &sd, &second), LNV_ERR_PRECONDITION);
        second.id = q.id;
        LNV_CHECK_EQ_INT(lnv_audio_stream_follow(w.out, n, only, NULL), LNV_ERR_PRECONDITION);
        LNV_CHECK_EQ_INT(lnv_audio_stream_follow(w.out, only, second, NULL), LNV_ERR_PRECONDITION);
    }
    fw_close_(&w);
}

/* ==== DSPs, clock, devices ==================================================================== */

static LnvAudioDsp fw_limiter_(Fw_ *w, LnvAudioStream s, float lookahead_ms)
{
    LnvAudioDspDesc dd = lnv_audio_dsp_desc_default();
    LnvAudioLimiterParams lp;
    LnvAudioDsp dsp = { 0u };
    dd.kind = LNV_AUDIO_DSP_LIMITER;
    dd.stream = s;
    lp.ceiling_db = -0.1f;
    lp.lookahead_ms = lookahead_ms;
    lp.release_ms = 50.0f;
    LNV_CHECK_EQ_INT(lnv_audio_dsp_create(w->out, &dd, &dsp), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_audio_dsp_set_limiter(w->out, dsp, &lp), LNV_OK);
    return dsp;
}

/* A limiter holds sound back. `prev` gives out all of it before `next` begins, and `next` is fed ahead, so that its
 * first frame follows the last one of `prev`. */
static void test_follow_limiter(void)
{
    uint32_t which, b, kind;
    for (which = 1u; which < 4u; which++) for (b = 0u; b < 3u; b++) for (kind = 0u; kind < 3u; kind++) {
        uint32_t held_p = (which & 1u) != 0u ? 240u : 0u;                       /* 5 ms */
        uint32_t held_n = (which & 2u) != 0u ? (which == 3u ? 480u : 96u) : 0u; /* longer, or shorter, than that of `prev` */
        uint32_t frame = 3333u, over = kind == 2u ? 480u : 0u;
        LnvAudioStream p, n;
        uint32_t at = frame + held_p, i;
        Fw_ w;
        LNV_REQUIRE(fw_open_(&w, 48000u, LNV_AUDIO_MODE_STANDARD));
        p = fw_stream_(&w, 48000u, 2u);
        n = fw_stream_(&w, 48000u, 2u);
        if (held_p > 0u) (void)fw_limiter_(&w, p, 5.0f);
        if (held_n > 0u) (void)fw_limiter_(&w, n, which == 3u ? 10.0f : 2.0f);
        fw_write_codes_(&w, p, 1u, 2u, 0u, kind == 0u ? frame : 9000u);
        fw_write_codes_(&w, n, 2u, 2u, 0u, 9000u);
        if (kind == 0u) LNV_CHECK_EQ_INT(lnv_audio_stream_mark_eos(w.out, p), LNV_OK);
        LNV_CHECK_EQ_INT(fw_follow_(&w, n, p, kind == 0u ? UINT64_MAX : frame, kind == 2u ? 10000000 : 0,
                                    LNV_AUDIO_FADE_LINEAR), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_audio_stream_play(w.out, p), LNV_OK);
        while (w.n + g_blocks[b] <= at) {
            fw_render_(&w, g_blocks[b], 1u);
            LNV_CHECK_EQ_INT(fw_state_(&w, n), LNV_AUDIO_STREAM_PAUSED);
        }
        fw_render_(&w, g_blocks[b], 1u);
        LNV_CHECK_EQ_INT(fw_state_(&w, n), LNV_AUDIO_STREAM_PLAYING);
        fw_render_(&w, g_blocks[b], 2100u / g_blocks[b] + 1u);
        LNV_CHECK(fw_is_silent_(&w, 0u, held_p));
        LNV_CHECK(fw_is_codes_(&w, held_p, 1u, 2u, 0u, frame));
        for (i = 0u; i < over; i += 7u) {
            double t = ((double)i + 0.5) / (double)over;
            LNV_CHECK_NEAR(w.heard[(at + i) * 2u], t * (double)fw_code_(2u, i, 0u) + (1.0 - t) * (double)fw_code_(1u, frame + i, 0u),
                           1e-6);
        }
        if (!fw_is_codes_(&w, at + over, 2u, 2u, over, 1200u)) {
            printf("  limiter on %u, block %u, kind %u\n", which, g_blocks[b], kind);
            lnv_test_fail(__FILE__, __LINE__, "seam");
        }
        LNV_CHECK_EQ_INT(w.underruns, 0u);
        LNV_CHECK_EQ_INT(w.ended_n, 1u);
        {
            LnvAudioPosition pos;
            LNV_CHECK_EQ_INT(lnv_audio_stream_position(w.out, p, &pos), LNV_OK);
            LNV_CHECK_NEAR(pos.content_ns, (double)(frame + over) * 1e9 / 48000.0, 1000.0);
            LNV_CHECK_EQ_INT(lnv_audio_stream_position(w.out, n, &pos), LNV_OK);
            LNV_CHECK_NEAR(pos.content_ns, (double)(w.n - at) * 1e9 / 48000.0, 30000.0);
        }
        fw_close_(&w);
    }
}

/* The ring of `prev` runs dry just before the frame that `next` waits for. Until that is there after all, `prev`
 * sounds as if nothing waited for it, volume ramps and the limiter's delay included. */
static void test_follow_dry_before_the_frame(void)
{
    static const uint32_t seams[3] = { 995u + 256u + 3u, 995u + 256u + 3u + 240u, 0u };
    uint32_t kind, i;
    for (kind = 0u; kind < 3u; kind++) { /* plain, with a limiter, 44.1 kHz */
        float pcm[6000 * 2];
        float alone[8000];
        uint32_t with, begun = 0u, differs = 0u;
        for (with = 0u; with < 2u; with++) {
            LnvAudioStream p, n;
            uint32_t written;
            Fw_ w;
            LNV_REQUIRE(fw_open_(&w, 48000u, LNV_AUDIO_MODE_STANDARD));
            p = fw_stream_(&w, kind == 2u ? 44100u : 48000u, 2u);
            n = fw_stream_(&w, 48000u, 2u);
            if (kind == 1u) (void)fw_limiter_(&w, p, 5.0f);
            for (i = 0u; i < 6000u; i++) { pcm[i * 2u] = 0.0f; pcm[i * 2u + 1u] = 0.25f; }
            LNV_CHECK_EQ_INT(lnv_audio_stream_write_pcm(w.out, n, pcm, 6000u, &written), LNV_OK);
            for (i = 0u; i < 6000u; i++) { pcm[i * 2u] = (float)(0.4 * sin((double)i * 0.05)); pcm[i * 2u + 1u] = 0.0f; }
            LNV_CHECK_EQ_INT(lnv_audio_stream_write_pcm(w.out, p, pcm, 1000u, &written), LNV_OK);
            if (with == 1u) LNV_CHECK_EQ_INT(fw_follow_(&w, n, p, 1003u, 0, LNV_AUDIO_FADE_LINEAR), LNV_OK);
            LNV_CHECK_EQ_INT(lnv_audio_stream_play(w.out, p), LNV_OK);
            fw_render_(&w, kind == 2u ? 900u : 995u, 1u);
            LNV_CHECK_EQ_INT(lnv_audio_stream_set_gain(w.out, p, 0.25f), LNV_OK);
            fw_render_(&w, 256u, 1u);
            LNV_CHECK_EQ_INT(w.underruns, 1u);
            LNV_CHECK_EQ_INT(lnv_audio_stream_write_pcm(w.out, p, pcm + 1000u * 2u, 5000u, &written), LNV_OK);
            fw_render_(&w, 64u, 20u);
            if (with == 0u) {
                for (i = 0u; i < w.n; i++) alone[i] = w.heard[i * 2u];
            } else {
                while (begun < w.n && w.heard[begun * 2u + 1u] == 0.0f) begun++;
                for (i = 0u; i < begun; i++) if (fabsf(w.heard[i * 2u] - alone[i]) > 1e-6f) { differs = i + 1u; break; }
            }
            fw_close_(&w);
        }
        if (differs != 0u) printf("  kind %u: differs at frame %u, `next` begins at %u\n", kind, differs - 1u, begun);
        LNV_CHECK_EQ_INT(differs, 0u);
        if (kind < 2u) LNV_CHECK_EQ_INT(begun, seams[kind]);
        else LNV_CHECK(begun > 900u + 256u && begun < 900u + 256u + 128u);
    }
}

#if defined(LNV_AUDIO_HAS_STRETCH)
/* Stretch holds 150 to 300 ms. A tone goes on over the seam without a hole, at the time the rate says. */
static void test_follow_stretch(void)
{
    static const float tempos[4] = { 1.0f, 1.25f, 0.75f, 2.0f };
    uint32_t t;
    for (t = 0u; t < 4u; t++) {
        uint32_t kind = t & 1u; /* after the end; at a frame, with an overlap */
        LnvAudioStream s[2];
        float *pcm = (float *)malloc(96000u * 2u * sizeof(float));
        uint32_t i, k, first_playing = 0u, written = 0u;
        double seam, quiet = 1.0;
        Fw_ w;
        LNV_REQUIRE(pcm != NULL && fw_open_(&w, 48000u, LNV_AUDIO_MODE_STANDARD));
        for (i = 0u; i < 2u; i++) {
            LnvAudioDspDesc dd = lnv_audio_dsp_desc_default();
            LnvAudioStretchParams sp;
            LnvAudioDsp dsp = { 0u };
            uint32_t rate = i == 0u ? 48000u : 44100u; /* another format, the reason for a second stream */
            s[i] = fw_stream_(&w, rate, 2u);
            dd.kind = LNV_AUDIO_DSP_STRETCH;
            dd.stream = s[i];
            sp.tempo = tempos[t];
            sp.pitch_semitones = 0.0f;
            sp.cheaper_mode = false;
            LNV_CHECK_EQ_INT(lnv_audio_dsp_create(w.out, &dd, &dsp), LNV_OK);
            LNV_CHECK_EQ_INT(lnv_audio_dsp_set_stretch(w.out, dsp, &sp), LNV_OK);
            for (k = 0u; k < 96000u; k++) {
                pcm[k * 2u] = pcm[k * 2u + 1u] = 0.0f;
                pcm[k * 2u + i] = (float)(0.5 * sin(2.0 * 3.14159265358979 * 997.0 * (double)k / (double)rate));
            }
            LNV_CHECK_EQ_INT(lnv_audio_stream_write_pcm(w.out, s[i], pcm, i == 0u && kind == 0u ? 48000u : 96000u, &written),
                             LNV_OK);
        }
        if (kind == 0u) LNV_CHECK_EQ_INT(lnv_audio_stream_mark_eos(w.out, s[0]), LNV_OK);
        LNV_CHECK_EQ_INT(fw_follow_(&w, s[1], s[0], kind == 0u ? UINT64_MAX : 48000u, kind == 0u ? 0 : 200000000,
                                    LNV_AUDIO_FADE_EQUAL_POWER), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_audio_stream_play(w.out, s[0]), LNV_OK);
        while (first_playing == 0u && w.n < 200000u) {
            fw_render_(&w, 256u, 1u);
            if (fw_state_(&w, s[1]) == LNV_AUDIO_STREAM_PLAYING) first_playing = w.n - 256u;
        }
        fw_render_(&w, 256u, 100u);
        /* 1 s of `prev` at its rate, after what Stretch holds: read it off where the second tone gets to half. */
        seam = 0.0;
        for (k = 0u; k + 240u < w.n; k += 24u) {
            double sum = 0.0;
            for (i = 0u; i < 240u; i++) sum += (double)w.heard[(k + i) * 2u + 1u] * (double)w.heard[(k + i) * 2u + 1u];
            if (sqrt(sum / 240.0) > 0.25 * 0.7071 * (kind == 0u ? 1.0 : 0.7071)) { seam = (double)k; break; }
        }
        LNV_CHECK(seam > 0.0);
        if (kind == 0u) LNV_CHECK_NEAR(seam, (double)first_playing + 128.0, 1000.0);
        /* It is fed ahead of that, without a sound. */
        for (k = 0u; k < first_playing && w.heard[k * 2u + 1u] == 0.0f; k++) {}
        LNV_CHECK_EQ_INT(k, first_playing);
        /* The state says when it began; the tone of either is there all the time around it. */
        for (k = first_playing - 9600u; k < first_playing + 24000u; k += 240u) {
            double sum = 0.0, rms;
            for (i = 0u; i < 480u; i++) sum += (double)w.heard[k * 2u + i] * (double)w.heard[k * 2u + i];
            rms = sqrt(sum / 240.0) / (0.5 * 0.7071);
            if (rms < quiet) quiet = rms;
        }
        if (quiet < 0.5) printf("  tempo %.2f, kind %u: %.2f of the level at the quietest\n", (double)tempos[t], kind, quiet);
        LNV_CHECK(quiet >= 0.5);
        LNV_CHECK_EQ_INT(w.underruns, 0u);
        free(pcm);
        fw_close_(&w);
    }
}
/* Three in a row with an overlap, and nothing is heard of the one in the middle: it is empty, or the third one begins
 * at its first frame. It has been fed ahead through Stretch, whose input is a broken number of frames in every block
 * unless the tempo is 1. In half of the cases the first one runs out of data for a while when the one in the middle is
 * being fed already, which is then further than it should be. The third one begins to the frame all the same. */
static void test_follow_stretch_without_content(void)
{
    static const float tempos[4] = { 0.55f, 0.8f, 1.0f, 1.7f };
    static const uint32_t blocks[3] = { 97u, 441u, 1024u };
    uint32_t t, b, kind, dry;
    for (t = 0u; t < 4u; t++) for (b = 0u; b < 3u; b++) for (kind = 0u; kind < 3u; kind++) for (dry = 0u; dry < 2u; dry++) {
        LnvAudioDspDesc dd = lnv_audio_dsp_desc_default();
        LnvAudioStretchParams sp;
        LnvAudioDsp dsp = { 0u };
        LnvAudioStream s[3];
        const uint32_t seam = 20000u + t * 101u + kind * 7u, over = 24000u, first = seam - 2000u;
        const uint32_t third = kind == 2u ? 48u : 0u; /* its own overlap with the one in the middle */
        float *pcm = (float *)calloc(60000u * 2u, sizeof(float));
        uint32_t i, written = 0u, bad = UINT32_MAX, gap = 0u;
        Fw_ w;
        LNV_REQUIRE(pcm != NULL && fw_open_(&w, 48000u, LNV_AUDIO_MODE_STANDARD));
        s[0] = fw_stream_(&w, 48000u, 2u);
        s[1] = fw_stream_(&w, (t & 1u) != 0u ? 44100u : 48000u, 2u);
        s[2] = fw_stream_(&w, 48000u, 2u);
        dd.kind = LNV_AUDIO_DSP_STRETCH;
        dd.stream = s[1];
        sp.tempo = tempos[t];
        sp.pitch_semitones = 0.0f;
        sp.cheaper_mode = false;
        LNV_CHECK_EQ_INT(lnv_audio_dsp_create(w.out, &dd, &dsp), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_audio_dsp_set_stretch(w.out, dsp, &sp), LNV_OK);
        /* the first on the left, the third on the right */
        for (i = 0u; i < 60000u; i++) pcm[i * 2u] = fw_code_(1u, i, 0u);
        LNV_CHECK_EQ_INT(lnv_audio_stream_write_pcm(w.out, s[0], pcm, dry == 0u ? 60000u : first, &written), LNV_OK);
        if (kind != 1u) LNV_CHECK_EQ_INT(lnv_audio_stream_write_pcm(w.out, s[1], pcm, 60000u, &written), LNV_OK);
        else LNV_CHECK_EQ_INT(lnv_audio_stream_mark_eos(w.out, s[1]), LNV_OK);
        for (i = 0u; i < 60000u; i++) { pcm[i * 2u] = 0.0f; pcm[i * 2u + 1u] = fw_code_(2u, i, 1u); }
        LNV_CHECK_EQ_INT(lnv_audio_stream_write_pcm(w.out, s[2], pcm, 60000u, &written), LNV_OK);
        LNV_CHECK_EQ_INT(fw_follow_(&w, s[1], s[0], seam, (int64_t)over * 1000000 / 48, LNV_AUDIO_FADE_LINEAR), LNV_OK);
        LNV_CHECK_EQ_INT(fw_follow_(&w, s[2], s[1], kind == 1u ? UINT64_MAX : 0u, (int64_t)third * 1000000 / 48,
                                    LNV_AUDIO_FADE_LINEAR), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_audio_stream_play(w.out, s[0]), LNV_OK);
        if (dry != 0u) {
            fw_render_(&w, blocks[b], first / blocks[b] + 3u);
            gap = w.n - first;
            for (i = first; i < 60000u; i++) { pcm[i * 2u] = fw_code_(1u, i, 0u); pcm[i * 2u + 1u] = 0.0f; }
            LNV_CHECK_EQ_INT(lnv_audio_stream_write_pcm(w.out, s[0], pcm + first * 2u, 60000u - first, &written), LNV_OK);
        }
        fw_render_(&w, blocks[b], (seam + gap + 3000u - w.n) / blocks[b]);
        for (i = 0u; i < w.n && bad == UINT32_MAX; i++) {
            uint32_t at = i < first ? i : i - gap; /* what the first one is at */
            double left = i >= first && i < first + gap ? 0.0 : (double)fw_code_(1u, at, 0u), right = 0.0;
            if (i >= seam + gap) {
                left *= 1.0 - ((double)(at - seam) + 0.5) / (double)over;
                right = (double)fw_code_(2u, at - seam, 1u);
                if (at < seam + third) continue;
            }
            if (fabs((double)w.heard[i * 2u] - left) > 1e-6 || fabs((double)w.heard[i * 2u + 1u] - right) > 1e-6) bad = i;
        }
        if (bad != UINT32_MAX) {
            printf("  tempo %.2f, block %u, kind %u, dry %u: seam at %u, differs at %u\n", (double)tempos[t], blocks[b], kind,
                   gap, seam + gap, bad);
            lnv_test_fail(__FILE__, __LINE__, "seam");
        }
        LNV_CHECK_EQ_INT(fw_state_(&w, s[1]), LNV_AUDIO_STREAM_ENDED);
        LNV_CHECK_EQ_INT(fw_state_(&w, s[2]), LNV_AUDIO_STREAM_PLAYING);
        LNV_CHECK_EQ_INT(w.ended_n, 1u);
        free(pcm);
        fw_close_(&w);
    }
}
#endif

/* The device changes its rate: while `next` waits, and in the middle of the overlap, which keeps its length in time. */
static void test_follow_and_device_change(void)
{
    uint32_t when;
    for (when = 0u; when < 2u; when++) {
        LnvAudioStream p, n;
        LnvAudioEngine *eng;
        LnvAudioOutput *out = NULL;
        LnvAudioEngineDesc ed = lnv_audio_engine_desc_default();
        LnvAudioOutputDesc od = lnv_audio_output_desc_default();
        LnvAudioStreamDesc sd = lnv_audio_stream_desc_default();
        LnvAudioChainInfo ci;
        LnvContext *ctx = NULL;
        float *pcm = (float *)calloc(96000u * 2u, sizeof(float)), *heard = (float *)calloc(200000u, sizeof(float));
        uint32_t i, k = 0u, w32 = 0u, change, end96;
        LNV_REQUIRE(pcm != NULL && heard != NULL && lnv_context_create(NULL, &ctx) == LNV_OK);
        ed.flags = LNV_AUDIO_ENGINE_OFFLINE;
        LNV_REQUIRE(lnv_audio_engine_create(ctx, &ed, &eng) == LNV_OK);
        LNV_REQUIRE(lnv_audio_output_open(eng, &od, &out) == LNV_OK); /* the default device: 48 kHz */
        sd.ring_capacity_frames = 1u << 17;
        LNV_CHECK_EQ_INT(lnv_audio_stream_create(out, &sd, &p), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_audio_stream_create(out, &sd, &n), LNV_OK);
        for (i = 0u; i < 96000u; i++) pcm[i * 2u] = 0.5f;
        LNV_CHECK_EQ_INT(lnv_audio_stream_write_pcm(out, p, pcm, 96000u, &w32), LNV_OK);
        for (i = 0u; i < 96000u; i++) { pcm[i * 2u] = 0.0f; pcm[i * 2u + 1u] = 0.5f; }
        LNV_CHECK_EQ_INT(lnv_audio_stream_write_pcm(out, n, pcm, 96000u, &w32), LNV_OK);
        {
            LnvAudioStreamFollowDesc d = lnv_audio_stream_follow_desc_default();
            d.prev_frame = 12000u;
            d.overlap_ns = 200000000; /* 9600 frames at 48 kHz, 19200 at 96 kHz */
            d.curve = LNV_AUDIO_FADE_LINEAR;
            LNV_CHECK_EQ_INT(lnv_audio_stream_follow(out, n, p, &d), LNV_OK);
        }
        LNV_CHECK_EQ_INT(lnv_audio_stream_play(out, p), LNV_OK);
        change = when == 0u ? 6000u : 12000u + 4800u; /* a quarter of a second before, or half way through */
        for (; k < change; k += 100u) LNV_CHECK_EQ_INT(lnv_audio_output_render_offline(out, heard + k * 2u, 100u), LNV_OK);
        lnv_audio_offline_trigger_default_switch_(out, "offline-hifi-dac");
        LNV_CHECK_EQ_INT(lnv_audio_output_poll(out), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_audio_output_chain_info(out, &ci), LNV_OK);
        LNV_CHECK_EQ_INT(ci.device_spec.sample_rate, 96000u);
        for (; k < 60000u; k += 100u) LNV_CHECK_EQ_INT(lnv_audio_output_render_offline(out, heard + k * 2u, 100u), LNV_OK);
        /* What is left at the change takes twice as many frames now. */
        end96 = when == 0u ? change + 2u * 6000u + 19200u : change + 2u * 4800u;
        for (i = change + 300u; i < end96 + 2000u; i += 50u) {
            double done = when == 0u ? ((double)i - (change + 12000.0)) / 19200.0 : 0.5 + (double)(i - change) / 19200.0;
            if (done < 0.0) done = 0.0;
            if (done > 1.0) done = 1.0;
            if (fabs((double)heard[i * 2u] - 0.5 * (1.0 - done)) > 0.002 || fabs((double)heard[i * 2u + 1u] - 0.5 * done) > 0.002) {
                printf("  change %u, frame %u: %.4f %.4f at %.4f of the overlap\n", when, i, (double)heard[i * 2u],
                       (double)heard[i * 2u + 1u], done);
                lnv_test_fail(__FILE__, __LINE__, "overlap");
                break;
            }
        }
        lnv_audio_output_close(out);
        lnv_audio_engine_destroy(eng);
        lnv_context_destroy(ctx);
        free(pcm);
        free(heard);
    }
}

static void fw_send_follow_(Fw_ *w, LnvAudioStream next, LnvAudioStream prev)
{
    LnvAudioCmd_ cmd;
    memset(&cmd, 0, sizeof(cmd));
    cmd.kind = LNV_AUDIO_CMD_FOLLOW;
    cmd.target_id = next.id;
    cmd.other_id = prev.id;
    cmd.u64_arg = UINT64_MAX;
    LNV_CHECK(lnv_spsc_ring_push(&w->out->cmd_ring, &cmd));
}

/* A stream that has ended has had its turn, by itself or because another took its place: it is `next` again only after
 * a stop or a seek_reset. The call says so as soon as the app can know of the end, and changes nothing. */
static void test_follow_ended_needs_a_reset(void)
{
    uint32_t taken, how;
    for (taken = 0u; taken < 2u; taken++) for (how = 0u; how < 3u; how++) {
        LnvAudioStream p, n, q;
        uint32_t at;
        Fw_ w;
        LNV_REQUIRE(fw_open_(&w, 48000u, LNV_AUDIO_MODE_STANDARD));
        p = fw_stream_(&w, 48000u, 2u);
        n = fw_stream_(&w, 48000u, 2u);
        q = fw_stream_(&w, 48000u, 2u);
        (void)fw_limiter_(&w, p, 5.0f);
        fw_write_codes_(&w, p, 1u, 2u, 0u, 2000u);
        fw_write_codes_(&w, n, 2u, 2u, 0u, 4000u);
        LNV_CHECK_EQ_INT(lnv_audio_stream_mark_eos(w.out, n), LNV_OK);
        if (taken == 0u) LNV_CHECK_EQ_INT(lnv_audio_stream_mark_eos(w.out, p), LNV_OK);
        LNV_CHECK_EQ_INT(fw_follow_(&w, n, p, taken == 0u ? UINT64_MAX : 1000u, 0, LNV_AUDIO_FADE_LINEAR), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_audio_stream_play(w.out, p), LNV_OK);
        while (fw_state_(&w, p) != LNV_AUDIO_STREAM_ENDED && w.n < 10000u) fw_render_(&w, 100u, 1u);
        /* Whatever was done to it but a reset. */
        LNV_CHECK_EQ_INT(fw_follow_(&w, p, n, UINT64_MAX, 0, LNV_AUDIO_FADE_LINEAR), LNV_ERR_PRECONDITION);
        LNV_CHECK_EQ_INT(lnv_audio_stream_pause(w.out, p), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_audio_stream_play(w.out, p), LNV_OK);
        fw_render_(&w, 100u, 1u);
        LNV_CHECK_EQ_INT(fw_follow_(&w, p, n, UINT64_MAX, 0, LNV_AUDIO_FADE_LINEAR), LNV_ERR_PRECONDITION);
        LNV_CHECK_EQ_INT(fw_state_(&w, p), LNV_AUDIO_STREAM_ENDED);
        if (how == 0u) {
            /* The place behind `n` is still free. */
            fw_write_codes_(&w, q, 3u, 2u, 0u, 1000u);
            LNV_CHECK_EQ_INT(fw_follow_(&w, q, n, UINT64_MAX, 0, LNV_AUDIO_FADE_LINEAR), LNV_OK);
        } else {
            LNV_CHECK_EQ_INT(how == 1u ? lnv_audio_stream_stop(w.out, p) : lnv_audio_stream_seek_reset(w.out, p, 0), LNV_OK);
            fw_write_codes_(&w, p, 3u, 2u, 0u, 1000u);
            LNV_CHECK_EQ_INT(fw_follow_(&w, p, n, UINT64_MAX, 0, LNV_AUDIO_FADE_LINEAR), LNV_OK);
        }
        at = (taken == 0u ? 2000u : 1000u) + 240u;
        fw_render_(&w, 100u, 60u);
        LNV_CHECK(fw_is_codes_(&w, at, 2u, 2u, 0u, 4000u));
        /* The limiter of `p` turns the codes into their neighbours, but it lets nothing old through. */
        at += 4000u;
        if (how == 0u) LNV_CHECK(fw_is_codes_(&w, at, 3u, 2u, 0u, 900u));
        else LNV_CHECK_NEAR(w.heard[(at + 500u) * 2u], fw_code_(3u, 500u, 0u), 1e-6);
        fw_close_(&w);
    }
}

/* It can end after the check of the call and before its command: then it is not heard again either. */
static void test_follow_ended_on_the_way(void)
{
    LnvAudioStream p, n, q;
    uint32_t i;
    Fw_ w;
    LNV_REQUIRE(fw_open_(&w, 48000u, LNV_AUDIO_MODE_STANDARD));
    p = fw_stream_(&w, 48000u, 2u);
    n = fw_stream_(&w, 48000u, 2u);
    fw_write_codes_(&w, p, 1u, 2u, 0u, 3000u);
    fw_write_codes_(&w, n, 2u, 2u, 0u, 1000u);
    LNV_CHECK_EQ_INT(lnv_audio_stream_mark_eos(w.out, n), LNV_OK);
    LNV_CHECK_EQ_INT(fw_follow_(&w, n, p, 500u, 0, LNV_AUDIO_FADE_LINEAR), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_audio_stream_play(w.out, p), LNV_OK);
    fw_render_(&w, 100u, 7u);
    for (i = 0u; i < LNV_AUDIO_MAX_STREAMS; i++) { /* what the call does on its side */
        LnvAudioStreamRt_ *rt = (LnvAudioStreamRt_ *)lnv_atomic_load_ptr(&w.out->streams[i].rt_ptr, LNV_ORDER_RELAXED);
        if (rt == NULL || rt->handle_id != p.id) continue;
        rt->owner_follow_prev = n.id;
        rt->owner_follow_seq++;
    }
    fw_send_follow_(&w, p, n);
    fw_render_(&w, 100u, 2u);
    /* It does not hold the place behind `n`. */
    q = fw_stream_(&w, 48000u, 2u);
    LNV_CHECK_EQ_INT(fw_follow_(&w, q, n, UINT64_MAX, 0, LNV_AUDIO_FADE_LINEAR), LNV_OK);
    fw_render_(&w, 100u, 18u);
    LNV_CHECK(fw_is_codes_(&w, 500u, 2u, 2u, 0u, 1000u));
    LNV_CHECK(fw_is_silent_(&w, 1500u, w.n - 1500u));
    LNV_CHECK_EQ_INT(fw_state_(&w, p), LNV_AUDIO_STREAM_ENDED);
    LNV_CHECK_EQ_INT(w.ended_n, 2u);
    fw_close_(&w);
}

/* As many streams as there can be, the last one made plays first, several of them in one block. */
static void test_follow_all_streams(void)
{
    LnvAudioStream s[LNV_AUDIO_MAX_STREAMS];
    uint32_t i, block;
    for (block = 64u; block <= 1024u; block *= 4u) {
        Fw_ w;
        LNV_REQUIRE(fw_open_(&w, 48000u, LNV_AUDIO_MODE_STANDARD));
        for (i = 0u; i < LNV_AUDIO_MAX_STREAMS; i++) {
            LnvAudioStreamDesc sd = lnv_audio_stream_desc_default();
            sd.source_spec.sample_rate = 48000u;
            sd.ring_capacity_frames = 1024u;
            LNV_CHECK_EQ_INT(lnv_audio_stream_create(w.out, &sd, &s[i]), LNV_OK);
            fw_write_codes_(&w, s[i], 1u + i % 8u, 2u, i * 100u, 100u);
            LNV_CHECK_EQ_INT(lnv_audio_stream_mark_eos(w.out, s[i]), LNV_OK);
        }
        for (i = 0u; i + 1u < LNV_AUDIO_MAX_STREAMS; i++) LNV_CHECK_EQ_INT(lnv_audio_stream_follow(w.out, s[i], s[i + 1u], NULL), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_audio_stream_play(w.out, s[LNV_AUDIO_MAX_STREAMS - 1u]), LNV_OK);
        fw_render_(&w, block, (LNV_AUDIO_MAX_STREAMS * 100u + 500u) / block + 1u);
        for (i = 0u; i < LNV_AUDIO_MAX_STREAMS && !lnv_test_current_failed(); i++) {
            uint32_t k = LNV_AUDIO_MAX_STREAMS - 1u - i;
            LNV_CHECK(fw_is_codes_(&w, i * 100u, 1u + k % 8u, 2u, k * 100u, 100u));
        }
        LNV_CHECK_EQ_INT(w.ended_n, LNV_AUDIO_MAX_STREAMS);
        fw_close_(&w);
    }
}

/* What the call refuses, sent past it: two streams that wait for each other, and two that wait for the same one, which
 * can also be while the graph still has a stream that was destroyed. No block hangs, the others play on, and a stop
 * puts it right. */
static void test_follow_order_that_is_refused(void)
{
    LnvAudioStream a, b, p, q;
    Fw_ w;
    LNV_REQUIRE(fw_open_(&w, 48000u, LNV_AUDIO_MODE_STANDARD));
    a = fw_stream_(&w, 48000u, 2u);
    b = fw_stream_(&w, 48000u, 2u);
    p = fw_stream_(&w, 48000u, 2u);
    q = fw_stream_(&w, 48000u, 2u);
    fw_write_codes_(&w, a, 1u, 2u, 0u, 2000u);
    fw_write_codes_(&w, b, 2u, 2u, 0u, 2000u);
    fw_write_codes_(&w, p, 3u, 2u, 0u, 2050u);
    fw_send_follow_(&w, a, b);
    fw_send_follow_(&w, b, a);
    LNV_CHECK_EQ_INT(lnv_audio_stream_play(w.out, p), LNV_OK);
    fw_render_(&w, 100u, 5u);
    LNV_CHECK(fw_is_codes_(&w, 0u, 3u, 2u, 0u, 500u));
    LNV_CHECK_EQ_INT(lnv_audio_stream_stop(w.out, a), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_audio_stream_stop(w.out, b), LNV_OK);
    /* `q` and `a` after `p`: the last one told is the one that begins, and `q` does not go by what it heard before. */
    fw_write_codes_(&w, a, 1u, 2u, 0u, 2000u);
    fw_write_codes_(&w, q, 4u, 2u, 0u, 2000u);
    LNV_CHECK_EQ_INT(lnv_audio_stream_mark_eos(w.out, p), LNV_OK);
    fw_send_follow_(&w, q, p);
    fw_render_(&w, 100u, 1u);
    fw_send_follow_(&w, a, p);
    fw_render_(&w, 2000u, 1u);
    LNV_CHECK(fw_is_codes_(&w, 500u, 3u, 2u, 500u, 1550u));
    LNV_CHECK(fw_is_codes_(&w, 2050u, 1u, 2u, 0u, 550u));
    fw_close_(&w);
    /* The same behind one that waits itself. */
    LNV_REQUIRE(fw_open_(&w, 48000u, LNV_AUDIO_MODE_STANDARD));
    a = fw_stream_(&w, 48000u, 2u);
    b = fw_stream_(&w, 48000u, 2u);
    p = fw_stream_(&w, 48000u, 2u);
    q = fw_stream_(&w, 48000u, 2u);
    fw_write_codes_(&w, b, 1u, 2u, 0u, 250u);
    fw_write_codes_(&w, p, 2u, 2u, 0u, 300u);
    fw_write_codes_(&w, a, 3u, 2u, 0u, 2000u);
    fw_write_codes_(&w, q, 4u, 2u, 0u, 2000u);
    LNV_CHECK_EQ_INT(lnv_audio_stream_mark_eos(w.out, b), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_audio_stream_mark_eos(w.out, p), LNV_OK);
    fw_send_follow_(&w, p, b);
    fw_send_follow_(&w, q, p);
    fw_send_follow_(&w, a, p);
    LNV_CHECK_EQ_INT(lnv_audio_stream_play(w.out, b), LNV_OK);
    fw_render_(&w, 1000u, 2u);
    LNV_CHECK(fw_is_codes_(&w, 0u, 1u, 2u, 0u, 250u));
    LNV_CHECK(fw_is_codes_(&w, 250u, 2u, 2u, 0u, 300u));
    LNV_CHECK(fw_is_codes_(&w, 550u, 3u, 2u, 0u, 1450u));
    fw_close_(&w);
}

/* ==== Random operations: what the tests share ================================================== */

#define FM_N 5u

typedef struct FmStream_ {
    LnvAudioStream s;
    uint32_t       tag, channels;
    int            state; /* LNV_AUDIO_STREAM_*; DRAINING counts as PLAYING */
    uint64_t       rp, wp, eos, base;
    double         fade_in, cut[2], cut_fade, last[2];
    int            prev; /* index of the stream it waits for, or -1 */
    uint64_t       frame;
    uint32_t       len, curve;
    bool           hold, over;
    bool           ended; /* since its last reset */
    uint32_t       in_pos, in_len, in_curve, out_pos, out_len, out_curve;
} FmStream_;

typedef struct Fm_ {
    Fw_       w;
    FmStream_ m[FM_N];
    uint32_t  rng;
    uint32_t  at_zero, after_empty; /* how often a stream was put at frame 0 of another, or behind an empty one */
} Fm_;

static uint32_t fm_rnd_(Fm_ *t, uint32_t n)
{
    t->rng ^= t->rng << 13; t->rng ^= t->rng >> 17; t->rng ^= t->rng << 5;
    return t->rng % n;
}

/* ==== Chains of streams that hold sound back ================================================== */

typedef struct FcLink_ {
    uint32_t rate, len, curve;
    int64_t  overlap_ns;
    uint64_t frame;
    float    lookahead_ms; /* 0 = no limiter */
} FcLink_;

/* Plays the chain; `held` = with the limiters. Every block has another size, from its own numbers. */
static void fc_play_(Fw_ *w, const FcLink_ *k, uint32_t count, bool held, uint32_t blocks, uint32_t total)
{
    LnvAudioStream s[6];
    uint32_t i;
    for (i = 0u; i < count; i++) {
        s[i] = fw_stream_(w, k[i].rate, 2u);
        if (held && k[i].lookahead_ms > 0.0f) (void)fw_limiter_(w, s[i], k[i].lookahead_ms);
        if (k[i].len > 0u) fw_write_noise_(w, s[i], 2u, 100u + i, k[i].len);
        LNV_CHECK_EQ_INT(lnv_audio_stream_mark_eos(w->out, s[i]), LNV_OK);
        if (i > 0u) LNV_CHECK_EQ_INT(fw_follow_(w, s[i], s[i - 1u], k[i].frame, k[i].overlap_ns, k[i].curve), LNV_OK);
    }
    LNV_CHECK_EQ_INT(lnv_audio_stream_play(w->out, s[0]), LNV_OK);
    while (w->n < total) {
        blocks = blocks * 1664525u + 1013904223u;
        fw_render_(w, (blocks >> 28) == 0u ? 1u + (blocks >> 8) % 4000u : 1u + (blocks >> 8) % 600u, 1u);
    }
    LNV_CHECK_EQ_INT(w->underruns, 0u);
    LNV_CHECK_EQ_INT(w->ended_n, count);
}

/* What a stream holds back is made up for before it begins, however short the ones before it are. So a chain sounds
 * the same with limiters as without, only later by what the first one holds. */
static void test_follow_chain_with_limiters(void)
{
    static const uint32_t rates[4] = { 48000u, 48000u, 44100u, 96000u };
    uint32_t seed;
    for (seed = 1u; seed <= 150u && !lnv_test_current_failed(); seed++) {
        FcLink_ k[6];
        uint32_t i, count, total = 1000u, shift, d;
        Fm_ t; /* for its numbers */
        Fw_ a, b;
        t.rng = seed * 2654435761u;
        count = 3u + fm_rnd_(&t, 4u);
        for (i = 0u; i < count; i++) {
            uint32_t kind = fm_rnd_(&t, 4u);
            k[i].rate = rates[fm_rnd_(&t, 4u)];
            k[i].len = i == 0u ? 4000u + fm_rnd_(&t, 3000u) : kind == 0u ? 0u : fm_rnd_(&t, kind == 1u ? 100u : 2000u);
            k[i].lookahead_ms = fm_rnd_(&t, 3u) == 0u ? 0.0f : (float)(1u + fm_rnd_(&t, 10u));
            k[i].curve = fm_rnd_(&t, 2u);
            k[i].frame = UINT64_MAX;
            k[i].overlap_ns = 0;
            if (i > 0u && fm_rnd_(&t, 2u) == 0u) { /* at a frame, 0 now and then, or past the end */
                k[i].frame = i > 1u && fm_rnd_(&t, 3u) == 0u ? 0u : (i == 1u ? 3000u : 0u) + fm_rnd_(&t, k[i - 1u].len + 100u);
                k[i].overlap_ns = fm_rnd_(&t, 2u) == 0u ? 0 : (int64_t)fm_rnd_(&t, 20u) * 1000000;
            }
            total += (uint32_t)((uint64_t)k[i].len * 48000u / k[i].rate) + 1u;
        }
        shift = (uint32_t)(k[0].lookahead_ms * 48.0f + 0.5f);
        LNV_REQUIRE(fw_open_(&a, 48000u, LNV_AUDIO_MODE_STANDARD) && fw_open_(&b, 48000u, LNV_AUDIO_MODE_STANDARD));
        fc_play_(&a, k, count, false, seed, total);
        fc_play_(&b, k, count, true, seed + 1000u, total + shift);
        d = fw_differs_(b.heard + (size_t)shift * 2u, a.heard, total, 1e-6f);
        if (d != UINT32_MAX) {
            printf("  seed %u: with limiters it differs from frame %u on\n", seed, d);
            for (i = 0u; i < count; i++) {
                printf("    %u: %u frames at %u Hz, holds %.0f ms, begins at frame %d of the one before, overlap %d ms\n", i,
                       k[i].len, k[i].rate, (double)k[i].lookahead_ms, k[i].frame == UINT64_MAX ? -1 : (int)k[i].frame,
                       (int)(k[i].overlap_ns / 1000000));
            }
            lnv_test_fail(__FILE__, __LINE__, "chain");
        }
        fw_close_(&a);
        fw_close_(&b);
    }
}

#if defined(LNV_AUDIO_HAS_STRETCH)
/* The same with Stretch on the last one, which holds more than all that comes before it but the first. */
static void test_follow_chain_with_stretch(void)
{
    static const uint32_t lens[4] = { 0u, 100u, 400u, 4800u };
    uint32_t i, j;
    for (i = 0u; i < 4u; i++) for (j = 0u; j < 3u; j++) {
        LnvAudioDspDesc dd = lnv_audio_dsp_desc_default();
        LnvAudioDsp dsp = { 0u };
        LnvAudioStream s[4];
        const uint32_t first = 24000u + 111u * j, seam = first + 2u * lens[i]; /* two of that length in a row */
        float *pcm = (float *)calloc(48000u * 2u, sizeof(float));
        uint32_t k, n, written, begun = 0u;
        Fw_ w;
        LNV_REQUIRE(pcm != NULL && fw_open_(&w, 48000u, LNV_AUDIO_MODE_STANDARD));
        for (k = 0u; k < 4u; k++) {
            uint32_t len = k == 0u ? first : k == 3u ? 48000u : lens[i];
            s[k] = fw_stream_(&w, 48000u, 2u);
            for (n = 0u; n < 48000u; n++) { pcm[n * 2u] = k < 3u ? 0.25f : 0.0f; pcm[n * 2u + 1u] = k < 3u ? 0.0f : 0.25f; }
            if (len > 0u) LNV_CHECK_EQ_INT(lnv_audio_stream_write_pcm(w.out, s[k], pcm, len, &written), LNV_OK);
            LNV_CHECK_EQ_INT(lnv_audio_stream_mark_eos(w.out, s[k]), LNV_OK);
            if (k > 0u) LNV_CHECK_EQ_INT(lnv_audio_stream_follow(w.out, s[k], s[k - 1u], NULL), LNV_OK);
        }
        dd.kind = LNV_AUDIO_DSP_STRETCH;
        dd.stream = s[3];
        LNV_CHECK_EQ_INT(lnv_audio_dsp_create(w.out, &dd, &dsp), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_audio_stream_play(w.out, s[0]), LNV_OK);
        fw_render_(&w, 480u, (seam + 9600u) / 480u);
        while (begun < w.n && w.heard[begun * 2u + 1u] < 0.12f) begun++;
        if (begun + 600u < seam || begun > seam + 600u) {
            printf("  %u frames in between: it is heard from %u on, not from %u\n", lens[i], begun, seam);
            lnv_test_fail(__FILE__, __LINE__, "chain");
        }
        free(pcm);
        fw_close_(&w);
    }
}
#endif

/* A lost device pauses everything. The app starts what was playing again; `next` still waits its turn. */
static void test_follow_and_lost_device(void)
{
    LnvAudioStream p, n;
    uint32_t i, found = 0u;
    Fw_ w;
    LNV_REQUIRE(fw_open_(&w, 48000u, LNV_AUDIO_MODE_STANDARD));
    p = fw_stream_(&w, 48000u, 2u);
    n = fw_stream_(&w, 48000u, 2u);
    fw_write_codes_(&w, p, 1u, 2u, 0u, 3000u);
    fw_write_codes_(&w, n, 2u, 2u, 0u, 3000u);
    LNV_CHECK_EQ_INT(lnv_audio_stream_mark_eos(w.out, p), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_audio_stream_follow(w.out, n, p, NULL), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_audio_stream_play(w.out, p), LNV_OK);
    fw_render_(&w, 100u, 5u);
    lnv_audio_offline_trigger_disconnect_(w.out);
    fw_render_(&w, 100u, 5u);
    LNV_CHECK_EQ_INT(fw_state_(&w, p), LNV_AUDIO_STREAM_PAUSED);
    LNV_CHECK_EQ_INT(fw_state_(&w, n), LNV_AUDIO_STREAM_PAUSED);
    LNV_CHECK_EQ_INT(lnv_audio_stream_play(w.out, p), LNV_OK);
    fw_render_(&w, 100u, 50u);
    for (i = 0u; i < w.n; i++) if (w.heard[i * 2u] == fw_code_(2u, 0u, 0u)) found = i;
    LNV_CHECK(found > 0u && w.heard[(found - 1u) * 2u] == fw_code_(1u, 2999u, 0u));
    LNV_CHECK(fw_is_codes_(&w, found, 2u, 2u, 0u, 1000u));
    fw_close_(&w);
}

/* The audio thread can pass the frame between the check of the call and its command: then `next` begins at once. */
static void test_follow_passed_on_the_way(void)
{
    LnvAudioStream p, n;
    LnvAudioCmd_ cmd;
    Fw_ w;
    LNV_REQUIRE(fw_open_(&w, 48000u, LNV_AUDIO_MODE_STANDARD));
    p = fw_stream_(&w, 48000u, 2u);
    n = fw_stream_(&w, 48000u, 2u);
    fw_write_codes_(&w, p, 1u, 2u, 0u, 4000u);
    fw_write_codes_(&w, n, 2u, 2u, 0u, 4000u);
    LNV_CHECK_EQ_INT(lnv_audio_stream_play(w.out, p), LNV_OK);
    fw_render_(&w, 100u, 5u);
    memset(&cmd, 0, sizeof(cmd));
    cmd.kind = LNV_AUDIO_CMD_FOLLOW;
    cmd.target_id = n.id;
    cmd.other_id = p.id;
    cmd.u64_arg = 420u;
    cmd.i64_arg = 1000000; /* 48 frames, the whole of them */
    cmd.u32_arg = LNV_AUDIO_FADE_LINEAR;
    LNV_CHECK(lnv_spsc_ring_push(&w.out->cmd_ring, &cmd));
    fw_render_(&w, 100u, 5u);
    LNV_CHECK_NEAR(w.heard[500u * 2u], (47.5 * (double)fw_code_(1u, 500u, 0u) + 0.5 * (double)fw_code_(2u, 0u, 0u)) / 48.0, 1e-6);
    LNV_CHECK(fw_is_codes_(&w, 548u, 2u, 2u, 48u, 400u));
    LNV_CHECK_EQ_INT(w.ended_n, 1u);
    fw_close_(&w);
}

/* ==== Anything in any order, against a model that goes frame by frame ========================= */

static void fm_cut_(FmStream_ *m, bool fade_in)
{
    m->cut[0] = m->last[0]; m->cut[1] = m->last[1];
    m->cut_fade = 1.0;
    m->fade_in = fade_in ? 0.0 : 1.0;
}

static void fm_forget_followers_(Fm_ *t, uint32_t prev)
{
    uint32_t i;
    for (i = 0u; i < FM_N; i++) if (t->m[i].prev == (int)prev) t->m[i].prev = -1;
}

static void fm_reset_(FmStream_ *m)
{
    m->rp = m->base = m->wp;
    m->eos = UINT64_MAX;
    m->in_len = m->out_len = 0u;
    m->over = m->ended = false;
}

static void fm_create_(Fm_ *t, uint32_t i)
{
    FmStream_ *m = &t->m[i];
    memset(m, 0, sizeof(*m));
    m->channels = 1u + fm_rnd_(t, 2u);
    m->tag = i + 1u;
    m->s = fw_stream_(&t->w, 48000u, m->channels);
    m->eos = UINT64_MAX;
    m->fade_in = 1.0;
    m->prev = -1;
}

static double fm_curve_(uint32_t curve, uint32_t pos, uint32_t len, bool out)
{
    double v = ((double)pos + 0.5) / (double)len;
    if (out) v = 1.0 - v;
    return curve == LNV_AUDIO_FADE_LINEAR ? v : sin(v * 1.57079632679489662);
}

/* Everything that begins or ends before the next frame. A stream that begins at the end of a block hands over to the
 * next one there too, if it has come to the frame for that; an end without a follower shows in the next block. */
static void fm_settle_(Fm_ *t, bool end_of_block)
{
    bool again = true, begun[FM_N] = { false };
    uint32_t i;
    while (again) {
        again = false;
        for (i = 0u; i < FM_N; i++) {
            FmStream_ *m = &t->m[i];
            if (!begun[i] && m->state == (int)LNV_AUDIO_STREAM_PLAYING && (m->rp >= m->eos || (m->out_len > 0u && m->out_pos >= m->out_len))) {
                if (m->out_len > 0u) { /* its follower has begun */
                    m->over = true;
                    if (m->out_pos >= m->out_len) m->out_len = 0u;
                    if (end_of_block) { m->last[0] = m->cut[0] * m->cut_fade; m->last[1] = m->cut[1] * m->cut_fade; }
                }
                m->state = (int)LNV_AUDIO_STREAM_ENDED;
                again = true;
            }
        }
        for (i = 0u; i < FM_N; i++) {
            FmStream_ *m = &t->m[i], *p;
            if (m->prev < 0) continue;
            p = &t->m[m->prev];
            if (p->state != (int)LNV_AUDIO_STREAM_ENDED
                && (p->state != (int)LNV_AUDIO_STREAM_PLAYING || p->rp < (m->frame < p->eos ? m->frame : p->eos))) continue;
            if (p->state == (int)LNV_AUDIO_STREAM_PLAYING && p->out_len == 0u) {
                p->out_pos = 0u;
                p->out_len = m->len;
                p->out_curve = m->curve;
                if (m->len == 0u) p->state = (int)LNV_AUDIO_STREAM_ENDED;
            }
            if (p->state == (int)LNV_AUDIO_STREAM_ENDED) {
                /* The seam is where it ended: what it had is not faded out on top of the other. */
                p->over = true;
                if (end_of_block) { p->last[0] = p->cut[0] * p->cut_fade; p->last[1] = p->cut[1] * p->cut_fade; }
            }
            m->prev = -1;
            m->in_pos = 0u;
            m->in_len = m->len;
            m->in_curve = m->curve;
            m->fade_in = 1.0;
            begun[i] = end_of_block;
            m->state = (int)(m->hold ? LNV_AUDIO_STREAM_PAUSED : LNV_AUDIO_STREAM_PLAYING);
            again = true;
        }
    }
}

static void fm_frame_(Fm_ *t, double out[2])
{
    uint32_t i, c;
    out[0] = out[1] = 0.0;
    fm_settle_(t, false);
    for (i = 0u; i < FM_N; i++) {
        FmStream_ *m = &t->m[i];
        double v[2] = { 0.0, 0.0 };
        if (m->state == (int)LNV_AUDIO_STREAM_PLAYING) {
            double g = 1.0;
            if (m->rp < m->wp) {
                if (m->fade_in < 1.0) { m->fade_in += 1.0 / 240.0; if (m->fade_in > 1.0) m->fade_in = 1.0; }
                v[0] = (double)fw_code_(m->tag, (uint32_t)(m->rp % 60000u), 0u);
                v[1] = m->channels == 1u ? v[0] : (double)fw_code_(m->tag, (uint32_t)(m->rp % 60000u), 1u);
                m->rp++;
            }
            g = m->fade_in;
            if (m->in_len > 0u) {
                g *= fm_curve_(m->in_curve, m->in_pos, m->in_len, false);
                if (++m->in_pos == m->in_len) m->in_len = 0u;
            }
            if (m->out_len > 0u) g *= fm_curve_(m->out_curve, m->out_pos++, m->out_len, true);
            v[0] *= g; v[1] *= g;
        }
        if (m->cut_fade > 0.0) { m->cut_fade -= 1.0 / 240.0; if (m->cut_fade < 1e-9) m->cut_fade = 0.0; }
        for (c = 0u; c < 2u; c++) {
            m->last[c] = v[c] + m->cut[c] * m->cut_fade;
            out[c] += m->last[c];
        }
    }
}

static const char *fm_step_(Fm_ *t, char *what, size_t cap)
{
    uint32_t i = fm_rnd_(t, FM_N), op = fm_rnd_(t, 16u);
    FmStream_ *m = &t->m[i];
    LnvAudioOutput *o = t->w.out;
    LnvResult r = LNV_OK, want = LNV_OK;
    what[0] = '\0';
    if (op < 3u) {
        snprintf(what, cap, "play %u", i);
        r = lnv_audio_stream_play(o, m->s);
        if (m->prev >= 0) m->hold = false;
        else if (!m->over) m->state = (int)LNV_AUDIO_STREAM_PLAYING;
    } else if (op == 3u) {
        snprintf(what, cap, "pause %u", i);
        r = lnv_audio_stream_pause(o, m->s);
        if (m->state == (int)LNV_AUDIO_STREAM_PLAYING) { m->state = (int)LNV_AUDIO_STREAM_PAUSED; fm_cut_(m, true); }
        m->hold = true;
    } else if (op == 4u) {
        snprintf(what, cap, "stop %u", i);
        r = lnv_audio_stream_stop(o, m->s);
        m->state = (int)LNV_AUDIO_STREAM_STOPPED;
        m->prev = -1;
        fm_forget_followers_(t, i);
        fm_cut_(m, false);
        fm_reset_(m);
    } else if (op == 5u) {
        int64_t ns = (int64_t)fm_rnd_(t, 2u) * 1000000000;
        snprintf(what, cap, "seek %u to %d s", i, (int)(ns / 1000000000));
        r = lnv_audio_stream_seek_reset(o, m->s, ns);
        fm_forget_followers_(t, i);
        fm_cut_(m, ns > 0);
        fm_reset_(m);
        if (m->state == (int)LNV_AUDIO_STREAM_ENDED) m->state = (int)LNV_AUDIO_STREAM_PLAYING;
    } else if (op < 9u) {
        uint32_t count = 1u + fm_rnd_(t, fm_rnd_(t, 3u) == 0u ? 6000u : 800u);
        if (m->eos == UINT64_MAX && lnv_audio_stream_writable_frames(o, m->s) >= count) {
            uint32_t at = (uint32_t)(m->wp % 60000u);
            if (count > 60000u - at) count = 60000u - at;
            snprintf(what, cap, "write %u: %u frames at %u", i, count, (uint32_t)m->wp);
            fw_write_codes_(&t->w, m->s, m->tag, m->channels, at, count);
            m->wp += count;
        }
    } else if (op < 11u) {
        snprintf(what, cap, "end %u at %u", i, (uint32_t)m->wp);
        r = lnv_audio_stream_mark_eos(o, m->s);
        m->eos = m->wp;
    } else if (op == 11u && fm_rnd_(t, 3u) == 0u) {
        snprintf(what, cap, "make %u again", i);
        lnv_audio_stream_destroy(o, m->s);
        fm_forget_followers_(t, i);
        fm_create_(t, i);
    } else if (op > 11u) {
        static const uint32_t lens[6] = { 0u, 0u, 48u, 480u, 1440u, 4800u };
        uint32_t k = (i + 1u + fm_rnd_(t, FM_N - 1u)) % FM_N, len = lens[fm_rnd_(t, 6u)], curve = fm_rnd_(t, 2u);
        FmStream_ *p = &t->m[k];
        uint64_t frame = UINT64_MAX, count = p->rp - p->base + fm_rnd_(t, 3000u);
        int up;
        uint32_t j;
        if (fm_rnd_(t, 6u) == 0u) frame = p->rp - p->base; /* the very next one; 0 when it has not begun */
        else if (fm_rnd_(t, 3u) != 0u) frame = count > 200u ? count - 200u : count;
        else len = 0u;
        snprintf(what, cap, "%u after %u at %d, %u frames, curve %u", i, k, frame == UINT64_MAX ? -1 : (int)frame, len, curve);
        r = fw_follow_(&t->w, m->s, p->s, frame, (int64_t)len * 1000000 / 48, curve);
        if (frame != UINT64_MAX && p->base + frame < p->rp) want = LNV_ERR_PRECONDITION;
        for (up = (int)k; up >= 0 && want == LNV_OK; up = t->m[up].prev) {
            if (t->m[up].prev == (int)i) want = LNV_ERR_PRECONDITION;
        }
        for (j = 0u; j < FM_N && want == LNV_OK; j++) if (j != i && t->m[j].prev == (int)k) want = LNV_ERR_BUSY;
        if (m->ended) want = LNV_ERR_PRECONDITION;
        if (want == LNV_OK) {
            if (m->state == (int)LNV_AUDIO_STREAM_PLAYING) fm_cut_(m, true);
            m->state = (int)LNV_AUDIO_STREAM_PAUSED;
            if (frame == 0u) t->at_zero++;
            if (p->eos == p->base) t->after_empty++;
            m->in_len = m->out_len = 0u;
            m->over = m->hold = false;
            m->prev = (int)k;
            m->frame = frame == UINT64_MAX ? UINT64_MAX : p->base + frame;
            m->len = len;
            m->curve = curve;
        }
    }
    if (r != want) { printf("  %s: returned %d, expected %d\n", what, (int)r, (int)want); return what; }
    return NULL;
}

static void test_follow_random(void)
{
    uint32_t seed, begun = 0u, at_zero = 0u, after_empty = 0u;
    for (seed = 1u; seed <= 60u; seed++) {
        Fm_ t;
        uint32_t i, step, done = 0u;
        bool bad = false;
        char log[200][96], what[96];
        uint32_t logged = 0u;
        LNV_REQUIRE(fw_open_(&t.w, 48000u, LNV_AUDIO_MODE_STANDARD));
        t.rng = seed * 2654435761u;
        t.at_zero = t.after_empty = 0u;
        for (i = 0u; i < FM_N; i++) fm_create_(&t, i);
        for (step = 0u; step < 700u && !bad; step++) {
            uint32_t ops = fm_rnd_(&t, 6u), block = 1u + fm_rnd_(&t, fm_rnd_(&t, 8u) == 0u ? 5000u : 700u), waits = 0u;
            while (ops-- > 0u && !bad) {
                bad = fm_step_(&t, what, sizeof(what)) != NULL;
                if (what[0] != '\0') { snprintf(log[logged % 200u], sizeof(log[0]), "%u: %s", done, what); logged++; }
            }
            for (i = 0u; i < FM_N; i++) if (t.m[i].prev >= 0) waits++;
            t.w.n = 0u;
            fw_render_(&t.w, block, 1u);
            for (i = 0u; i < block && !bad; i++) {
                double want[2];
                fm_frame_(&t, want);
                if (fabs(want[0] - (double)t.w.heard[i * 2u]) > 2e-6 || fabs(want[1] - (double)t.w.heard[i * 2u + 1u]) > 2e-6) {
                    printf("  frame %u (%u of a block of %u): heard %.8f %.8f, expected %.8f %.8f\n", done + i, i, block,
                           (double)t.w.heard[i * 2u], (double)t.w.heard[i * 2u + 1u], want[0], want[1]);
                    bad = true;
                }
            }
            fm_settle_(&t, true);
            for (i = 0u; i < FM_N && !bad; i++) {
                LnvAudioStreamState st = fw_state_(&t.w, t.m[i].s);
                if (t.m[i].state == (int)LNV_AUDIO_STREAM_ENDED) t.m[i].ended = true;
                if (t.m[i].prev < 0 && waits > 0u) { begun++; waits--; }
                if (st == LNV_AUDIO_STREAM_DRAINING) st = LNV_AUDIO_STREAM_PLAYING;
                if ((int)st != t.m[i].state) {
                    printf("  after frame %u: stream %u is %u, expected %d\n", done + block, i, st, t.m[i].state);
                    bad = true;
                }
            }
            done += block;
        }
        if (bad) {
            for (i = 0u; i < FM_N; i++) {
                const FmStream_ *m = &t.m[i];
                printf("  model %u: state %d at %u of %u (end %d) fade in %.4f cut %.6f*%.4f, waits for %d, in %u/%u out %u/%u\n", i,
                       m->state, (uint32_t)m->rp, (uint32_t)m->wp, m->eos == UINT64_MAX ? -1 : (int)m->eos, m->fade_in,
                       m->cut[0], m->cut_fade, m->prev, m->in_pos, m->in_len, m->out_pos, m->out_len);
            }
            printf("  seed %u, before it:\n", seed);
            for (i = logged > 200u ? logged - 200u : 0u; i < logged; i++) printf("    %s\n", log[i % 200u]);
            lnv_test_fail(__FILE__, __LINE__, "model");
        }
        for (i = 0u; i < FM_N; i++) lnv_audio_stream_destroy(t.w.out, t.m[i].s);
        fw_close_(&t.w);
        at_zero += t.at_zero;
        after_empty += t.after_empty;
        if (bad) break;
    }
    LNV_CHECK(begun > 1000u);
    LNV_CHECK(at_zero > 200u && after_empty > 200u);
}

/* The same with a limiter, Stretch or both on some streams, tempo and bypass changing while they wait, and other
 * rates. No model here: nothing may be written outside the buffers (AddressSanitizer), no assertion fails, what comes
 * out stays as loud as five quiet streams can be, and in the end five in a row still play one after the other. */
static void test_follow_random_dsps(void)
{
    static const uint32_t rates[4] = { 48000u, 48000u, 44100u, 96000u };
    float *pcm = (float *)malloc(8192u * 2u * sizeof(float));
    uint32_t seed, i, k;
    LNV_REQUIRE(pcm != NULL);
    for (i = 0u; i < 8192u * 2u; i++) pcm[i] = (float)(0.1 * sin((double)(i / 2u) * 0.05));
    for (seed = 1u; seed <= 5u && !lnv_test_current_failed(); seed++) {
        LnvAudioStream s[FM_N];
        LnvAudioDsp lim[FM_N], str[FM_N];
        bool make = true;
        uint32_t step, written, n;
        float peak = 0.0f;
        int64_t left;
        Fm_ t; /* for its numbers */
        LNV_REQUIRE(fw_open_(&t.w, 48000u, LNV_AUDIO_MODE_STANDARD));
        t.rng = seed * 2654435761u;
        memset(lim, 0, sizeof(lim));
        memset(str, 0, sizeof(str));
        memset(s, 0, sizeof(s));
        for (step = 0u; step < 500u; step++) {
            uint32_t ops;
            for (ops = make ? 1u : fm_rnd_(&t, 7u); ops > 0u; ops--) {
                uint32_t a = fm_rnd_(&t, FM_N), b = (a + 1u + fm_rnd_(&t, FM_N - 1u)) % FM_N, op = fm_rnd_(&t, 20u);
                LnvResult r = LNV_OK;
                if (make || (op == 0u && fm_rnd_(&t, 4u) == 0u)) {
                    for (i = make ? 0u : a; i < (make ? FM_N : a + 1u); i++) {
                        if (lim[i].id != 0u) lnv_audio_dsp_destroy(t.w.out, lim[i]);
                        if (str[i].id != 0u) lnv_audio_dsp_destroy(t.w.out, str[i]);
                        if (s[i].id != 0u) lnv_audio_stream_destroy(t.w.out, s[i]);
                        lim[i].id = str[i].id = 0u;
                        s[i] = fw_stream_(&t.w, rates[fm_rnd_(&t, 4u)], 1u + fm_rnd_(&t, 2u));
                        if (fm_rnd_(&t, 3u) == 0u) lim[i] = fw_limiter_(&t.w, s[i], (float)(1u + fm_rnd_(&t, 10u)));
#if defined(LNV_AUDIO_HAS_STRETCH)
                        if (fm_rnd_(&t, 2u) == 0u) {
                            LnvAudioDspDesc dd = lnv_audio_dsp_desc_default();
                            dd.kind = LNV_AUDIO_DSP_STRETCH;
                            dd.stream = s[i];
                            LNV_CHECK_EQ_INT(lnv_audio_dsp_create(t.w.out, &dd, &str[i]), LNV_OK);
                        }
#endif
                    }
                    make = false;
                    continue;
                }
                switch (op) {
                case 1u: case 2u: case 3u: r = lnv_audio_stream_play(t.w.out, s[a]); break;
                case 4u: r = lnv_audio_stream_pause(t.w.out, s[a]); break;
                case 5u: if (fm_rnd_(&t, 2u) == 0u) r = lnv_audio_stream_stop(t.w.out, s[a]); break;
                case 6u: if (fm_rnd_(&t, 2u) == 0u) r = lnv_audio_stream_seek_reset(t.w.out, s[a], 0); break;
                case 7u: case 8u: case 9u:
                    r = lnv_audio_stream_write_pcm(t.w.out, s[a], pcm, 1u + fm_rnd_(&t, fm_rnd_(&t, 3u) == 0u ? 8000u : 900u),
                                                   &written);
                    if (r == LNV_ERR_PRECONDITION) r = LNV_OK; /* after its end */
                    break;
                case 10u: r = lnv_audio_stream_mark_eos(t.w.out, s[a]); break;
                case 11u:
                    if (lim[a].id != 0u) r = lnv_audio_dsp_set_bypass(t.w.out, lim[a], fm_rnd_(&t, 2u) == 0u);
                    break;
#if defined(LNV_AUDIO_HAS_STRETCH)
                case 12u: if (str[a].id != 0u) r = lnv_audio_dsp_set_bypass(t.w.out, str[a], fm_rnd_(&t, 3u) == 0u); break;
                case 13u: case 14u:
                    if (str[a].id != 0u) {
                        LnvAudioStretchParams sp;
                        sp.tempo = 0.5f + 0.05f * (float)fm_rnd_(&t, 31u);
                        sp.pitch_semitones = (float)fm_rnd_(&t, 5u) - 2.0f;
                        sp.cheaper_mode = false;
                        r = lnv_audio_dsp_set_stretch(t.w.out, str[a], &sp);
                    }
                    break;
#endif
                default: {
                    static const int64_t overs[5] = { 0, 0, 1000000, 30000000, 1000000000 };
                    uint64_t frame = fm_rnd_(&t, 3u) == 0u ? 0u : fm_rnd_(&t, 3000u);
                    int64_t over = overs[fm_rnd_(&t, 5u)];
                    if (fm_rnd_(&t, 3u) == 0u) { frame = UINT64_MAX; over = 0; }
                    r = fw_follow_(&t.w, s[a], s[b], frame, over, fm_rnd_(&t, 2u));
                    if (r == LNV_ERR_PRECONDITION || r == LNV_ERR_BUSY) r = LNV_OK;
                    break;
                }
                }
                LNV_CHECK_EQ_INT(r, LNV_OK);
            }
            t.w.n = 0u;
            n = 1u + fm_rnd_(&t, fm_rnd_(&t, 8u) == 0u ? 5000u : 700u);
            fw_render_(&t.w, n, 1u);
            for (i = 0u; i < n * 2u; i++) {
                float v = fabsf(t.w.heard[i]);
                if (!(v <= peak)) peak = v; /* also when it is not a number */
            }
        }
        if (!(peak < 1.5f)) printf("  seed %u: a peak of %f\n", seed, (double)peak);
        LNV_CHECK(peak < 1.5f);
        for (i = 0u; i < FM_N; i++) {
            LNV_CHECK_EQ_INT(lnv_audio_stream_stop(t.w.out, s[i]), LNV_OK);
            LNV_CHECK_EQ_INT(lnv_audio_stream_write_pcm(t.w.out, s[i], pcm, 700u, &written), LNV_OK);
            LNV_CHECK_EQ_INT(lnv_audio_stream_mark_eos(t.w.out, s[i]), LNV_OK);
            if (i > 0u) LNV_CHECK_EQ_INT(lnv_audio_stream_follow(t.w.out, s[i], s[i - 1u], NULL), LNV_OK);
        }
        LNV_CHECK_EQ_INT(lnv_audio_stream_play(t.w.out, s[0]), LNV_OK);
        fw_render_(&t.w, 480u, 1u);
        t.w.ended_n = 0u;
        for (left = 400; left > 0 && fw_state_(&t.w, s[FM_N - 1u]) != LNV_AUDIO_STREAM_ENDED; left--) {
            t.w.n = 0u;
            fw_render_(&t.w, 480u, 1u);
        }
        LNV_CHECK(left > 0);
        for (k = 0u; k < t.w.ended_n && k < 16u; k++) LNV_CHECK_EQ_U64(t.w.ended_id[k], s[k + FM_N - t.w.ended_n].id);
        for (i = 0u; i < FM_N; i++) {
            if (lim[i].id != 0u) lnv_audio_dsp_destroy(t.w.out, lim[i]);
            if (str[i].id != 0u) lnv_audio_dsp_destroy(t.w.out, str[i]);
            lnv_audio_stream_destroy(t.w.out, s[i]);
        }
        if (lnv_test_current_failed()) printf("  seed %u\n", seed);
        fw_close_(&t.w);
    }
    free(pcm);
}

/* ==== The audio thread at work ================================================================ */

typedef struct FwRt_ {
    LnvAudioOutput *out;
    LnvAtomicU32    stop;
} FwRt_;

static void fw_rt_thread_(void *user)
{
    FwRt_ *r = (FwRt_ *)user;
    float *buf = (float *)malloc(1024u * 2u * sizeof(float));
    uint32_t n = 0u;
    while (buf != NULL && lnv_atomic_load_u32(&r->stop, LNV_ORDER_ACQUIRE) == 0u) {
        n = (n * 7u + 13u) % 1000u;
        lnv_audio_rt_render_(r->out, buf, n + 1u, 0, 0);
    }
    free(buf);
}

/* Another thread renders without a pause while this one sends every kind of command: streams are made, follow each
 * other and are destroyed. Whatever is asked for in the end happens. Also for ThreadSanitizer. */
static void test_follow_while_rendering(void)
{
    LnvThread *th = NULL;
    LnvAudioStream s[4];
    FwRt_ rt;
    uint32_t round, i, x = 12345u;
    Fw_ w;
    LNV_REQUIRE(fw_open_(&w, 48000u, LNV_AUDIO_MODE_STANDARD));
    memset(&rt, 0, sizeof(rt));
    rt.out = w.out;
    for (i = 0u; i < 4u; i++) s[i] = fw_stream_(&w, i == 2u ? 44100u : 48000u, 2u);
    (void)fw_limiter_(&w, s[1], 5.0f);
    LNV_REQUIRE(lnv_thread_create(NULL, fw_rt_thread_, &rt, "render", &th) == LNV_OK);
    for (round = 0u; round < 400u; round++) {
        LnvAudioStream p, n;
        int64_t limit;
        for (i = 0u; i < 24u; i++) {
            uint32_t a, b, written;
            float pcm[64 * 2] = { 0.0f };
            LnvResult r = LNV_OK;
            x ^= x << 13; x ^= x >> 17; x ^= x << 5;
            a = x % 4u; b = (a + 1u + (x >> 8) % 3u) % 4u;
            switch ((x >> 16) % 10u) {
            case 0: r = lnv_audio_stream_play(w.out, s[a]); break;
            case 1: r = lnv_audio_stream_pause(w.out, s[a]); break;
            case 2: r = lnv_audio_stream_stop(w.out, s[a]); break;
            case 3: r = lnv_audio_stream_seek_reset(w.out, s[a], 0); break;
            case 4: (void)lnv_audio_stream_mark_eos(w.out, s[a]); break;
            case 5: (void)lnv_audio_stream_write_pcm(w.out, s[a], pcm, 64u, &written); break;
            case 6: r = fw_state_(&w, s[a]) <= LNV_AUDIO_STREAM_ENDED ? LNV_OK : LNV_ERR_IO; break;
            default:
                r = fw_follow_(&w, s[a], s[b], (x & 0x1000000u) != 0u ? UINT64_MAX : (x >> 25), (x & 0x1000000u) != 0u ? 0 : 500000,
                               x >> 31);
                if (r == LNV_ERR_PRECONDITION) r = LNV_OK;
                break;
            }
            LNV_CHECK(r == LNV_OK || r == LNV_ERR_BUSY);
        }
        /* Two new streams: the commands reach the audio thread together with them. */
        p = fw_stream_(&w, 48000u, 2u);
        n = fw_stream_(&w, 44100u, 2u);
        fw_write_codes_(&w, p, 1u, 2u, 0u, 300u);
        fw_write_codes_(&w, n, 2u, 2u, 0u, 300u);
        LNV_CHECK_EQ_INT(lnv_audio_stream_mark_eos(w.out, p), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_audio_stream_mark_eos(w.out, n), LNV_OK);
        limit = lnv_time_now_ns() + 5000000000;
        while (lnv_audio_stream_play(w.out, p) == LNV_ERR_BUSY && lnv_time_now_ns() < limit) lnv_thread_yield();
        while (lnv_audio_stream_follow(w.out, n, p, NULL) == LNV_ERR_BUSY && lnv_time_now_ns() < limit) lnv_thread_yield();
        while ((fw_state_(&w, n) != LNV_AUDIO_STREAM_ENDED || fw_state_(&w, p) != LNV_AUDIO_STREAM_ENDED)
               && lnv_time_now_ns() < limit) lnv_thread_yield();
        /* A position read while the other thread writes one block after the other can be the one before: hence the time,
         * not the state, tells whether both came to their end. */
        LNV_CHECK(lnv_time_now_ns() < limit);
        if ((round & 1u) != 0u) (void)lnv_audio_stream_follow(w.out, s[3], n, NULL);
        lnv_audio_stream_destroy(w.out, (round & 2u) != 0u ? n : p);
        lnv_audio_stream_destroy(w.out, (round & 2u) != 0u ? p : n);
        LNV_CHECK_EQ_INT(lnv_audio_output_poll(w.out), LNV_OK);
        if (lnv_test_current_failed()) break;
    }
    lnv_atomic_store_u32(&rt.stop, 1u, LNV_ORDER_RELEASE);
    lnv_thread_join(th);
    fw_close_(&w);
}

typedef struct FwEosInject_ {
    LnvAudioStream target;
    bool           fired;
} FwEosInject_;

static void fw_inject_eos_after_follow_at_(LnvAudioOutput *output, uint64_t stream_id, void *user)
{
    FwEosInject_ *inj = (FwEosInject_ *)user;
    if (!inj->fired && stream_id == inj->target.id) {
        inj->fired = true;
        (void)lnv_audio_stream_mark_eos(output, inj->target);
    }
}

/* [KI-1246] Injecting mark_eos between lnv_rt_follow_at_ and lnv_rt_pull_stream_dev_rate_ must not
 * produce a torn view where follow_at missed EOS while pull saw EOS and ended prev without underrun
 * (inserting a silent gap before next). */
static void test_follow_eos_snapshot_consistent(void)
{
    Fw_ w;
    LnvAudioStream prev, next;
    FwEosInject_ inj;
    LNV_REQUIRE(fw_open_(&w, 48000u, LNV_AUDIO_MODE_STANDARD));
    prev = fw_stream_(&w, 48000u, 2u);
    next = fw_stream_(&w, 48000u, 2u);
    fw_write_codes_(&w, prev, 1u, 2u, 0u, 100u);
    fw_write_codes_(&w, next, 2u, 2u, 0u, 600u);
    LNV_CHECK_EQ_INT(lnv_audio_stream_mark_eos(w.out, next), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_audio_stream_play(w.out, prev), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_audio_stream_follow(w.out, next, prev, NULL), LNV_OK);

    memset(&inj, 0, sizeof(inj));
    inj.target = prev;
    w.out->offline_after_follow_at_hook = fw_inject_eos_after_follow_at_;
    w.out->offline_hook_user = &inj;

    /* Block 0 (512 frames): mark_eos fires mid-block after follow_at. Because EOS had not arrived
     * at the start of Block 0, prev must observe a consistent non-EOS view for the whole block
     * (reporting underrun and staying PLAYING, NOT falsely ending with 0 underruns and a 412-frame gap). */
    fw_render_(&w, 512u, 1u);
    LNV_CHECK(inj.fired);
    LNV_CHECK_EQ_INT(fw_state_(&w, prev), LNV_AUDIO_STREAM_PLAYING);
    LNV_CHECK_EQ_INT(w.ended_n, 0u);
    LNV_CHECK_EQ_INT(w.underruns, 1u);

    /* Block 1+: prev now observes EOS at block start, ends immediately, and next plays cleanly from frame 512. */
    w.out->offline_after_follow_at_hook = NULL;
    fw_render_(&w, 512u, 2u);
    LNV_CHECK_EQ_INT(fw_state_(&w, prev), LNV_AUDIO_STREAM_ENDED);
    LNV_CHECK_EQ_INT(fw_state_(&w, next), LNV_AUDIO_STREAM_ENDED);
    LNV_CHECK_NEAR(w.heard[512u * 2u], fw_code_(2u, 0u, 0u), 1e-6f);
    LNV_CHECK_NEAR(w.heard[(512u + 599u) * 2u], fw_code_(2u, 599u, 0u), 1e-6f);
    fw_close_(&w);
}

/* Measure resampled EOS + follow seam accuracy across N = 1..500 frames in both 44100->48000 and 48000->44100. */
static void test_follow_resampler_eos_short_lengths(void)
{
    static const struct { uint32_t prev_rate, dev_rate; } pairs[2] = {
        { 44100u, 48000u },
        { 48000u, 44100u },
    };
    float prev_pcm[500u * 2u];
    float next_pcm[1024u * 2u];
    uint32_t i, p, n;

    for (i = 0u; i < 500u; ++i) {
        prev_pcm[i * 2u] = 0.5f;
        prev_pcm[i * 2u + 1u] = -0.5f;
    }
    for (i = 0u; i < 1024u; ++i) {
        next_pcm[i * 2u] = -0.5f;
        next_pcm[i * 2u + 1u] = 0.75f;
    }

    for (p = 0u; p < 2u; ++p) {
        uint32_t bad = 0u, max_err = 0u, first_bad_n = 0u, first_got = 0u, first_exp = 0u;
        Fw_ w;
        LNV_REQUIRE(fw_open_(&w, pairs[p].dev_rate, LNV_AUDIO_MODE_STANDARD));
        for (n = 1u; n <= 500u; ++n) {
            LnvAudioStream sp = fw_stream_(&w, pairs[p].prev_rate, 2u);
            LnvAudioStream sn = fw_stream_(&w, pairs[p].dev_rate, 2u);
            uint32_t written = 0u, seam_got = UINT32_MAX, f;
            uint32_t expected = (uint32_t)(((uint64_t)n * pairs[p].dev_rate + pairs[p].prev_rate - 1u) / pairs[p].prev_rate);
            uint32_t err;
            w.n = 0u;
            w.ended_n = 0u;
            w.underruns = 0u;
            LNV_CHECK_EQ_INT(lnv_audio_stream_write_pcm(w.out, sp, prev_pcm, n, &written), LNV_OK);
            LNV_CHECK_EQ_INT(written, n);
            LNV_CHECK_EQ_INT(lnv_audio_stream_mark_eos(w.out, sp), LNV_OK);
            LNV_CHECK_EQ_INT(lnv_audio_stream_write_pcm(w.out, sn, next_pcm, 1024u, &written), LNV_OK);
            LNV_CHECK_EQ_INT(written, 1024u);
            LNV_CHECK_EQ_INT(lnv_audio_stream_mark_eos(w.out, sn), LNV_OK);
            LNV_CHECK_EQ_INT(lnv_audio_stream_follow(w.out, sn, sp, NULL), LNV_OK);
            LNV_CHECK_EQ_INT(lnv_audio_stream_play(w.out, sp), LNV_OK);
            fw_render_(&w, 512u, 4u);
            for (f = 0u; f < w.n; ++f) {
                if (w.heard[f * 2u + 1u] > 0.5f) {
                    seam_got = f;
                    break;
                }
            }
            err = (seam_got == UINT32_MAX) ? 999999u
                : (seam_got >= expected ? seam_got - expected : expected - seam_got);
            if (err > max_err) max_err = err;
            if (err > 1u || w.underruns != 0u) {
                if (bad == 0u) {
                    first_bad_n = n;
                    first_got = seam_got;
                    first_exp = expected;
                }
                bad++;
            }
            lnv_audio_stream_destroy(w.out, sn);
            lnv_audio_stream_destroy(w.out, sp);
            (void)lnv_audio_output_poll(w.out);
        }
        printf("  %u -> %u (N=1..500): bad=%u max_err=%u (first bad N=%u got=%u exp=%u)\n",
               pairs[p].prev_rate, pairs[p].dev_rate, bad, max_err, first_bad_n, first_got, first_exp);
        LNV_CHECK_EQ_INT(bad, 0u);
        fw_close_(&w);
    }
}

/* KI-2005: exact seam handoff when (1) prev's ring runs dry while seam audio is still inside prev's
 * stream DSPs, or (2) prev and next are routed to buses with different DSP latencies. */
static void test_follow_dry_and_bus_latency(void)
{
    /* 1. Post-seam underrun inside stream limiter's hold window (48 kHz, 10 ms = 480 frames, prev_frame = 10000). */
    {
        static const uint32_t blocks[2] = { 100u, 256u };
        uint32_t bi;
        for (bi = 0u; bi < 2u; bi++) {
            const uint32_t blk = blocks[bi];
            const uint32_t frame = 10000u, held = 480u, at = frame + held;
            LnvAudioStream p, n;
            Fw_ w;
            LNV_REQUIRE(fw_open_(&w, 48000u, LNV_AUDIO_MODE_STANDARD));
            p = fw_stream_(&w, 48000u, 2u);
            n = fw_stream_(&w, 48000u, 2u);
            (void)fw_limiter_(&w, p, 10.0f);
            /* Write 100 frames past the seam, then let ring run dry for 300 frames, then refill. */
            fw_write_codes_(&w, p, 1u, 2u, 0u, 10100u);
            fw_write_codes_(&w, n, 2u, 2u, 0u, 4000u);
            LNV_CHECK_EQ_INT(fw_follow_(&w, n, p, frame, 0, LNV_AUDIO_FADE_LINEAR), LNV_OK);
            LNV_CHECK_EQ_INT(lnv_audio_stream_play(w.out, p), LNV_OK);
            while (w.n < 10400u) fw_render_(&w, blk, 1u);
            LNV_CHECK(w.underruns > 0u);
            fw_write_codes_(&w, p, 1u, 2u, 10100u, 2000u);
            while (w.n < at + 1500u) fw_render_(&w, blk, 1u);
            LNV_CHECK(fw_is_silent_(&w, 0u, held));
            if (!fw_is_codes_(&w, held, 1u, 2u, 0u, frame)) {
                lnv_test_failf(__FILE__, __LINE__, "KI-2005 case 1 (blk=%u): prev audio corrupted before seam", blk);
            }
            if (!fw_is_codes_(&w, at, 2u, 2u, 0u, 1200u)) {
                lnv_test_failf(__FILE__, __LINE__, "KI-2005 case 1 (blk=%u): next did not begin at exact frame %u", blk, at);
            }
            fw_close_(&w);
        }
    }

    /* 2. Mismatched bus DSP latencies: limiter on prev's bus, on next's bus, or both (with 0 / 10 ms overlap / EOS). */
    {
        uint32_t cfg, kind;
        /* cfg 0: 10 ms bus limiter on prev only -> seam at 10480
         * cfg 1: 10 ms bus limiter on next only -> seam at 10000 (next must start 480 frames early)
         * cfg 2: 5 ms bus + 5 ms stream on prev, 10 ms bus + 2 ms stream on next -> seam at 10480 */
        for (cfg = 0u; cfg < 3u; cfg++) for (kind = 0u; kind < 3u; kind++) {
            const uint32_t frame = 10000u;
            const uint32_t over = (kind == 2u) ? 480u : 0u;
            const uint32_t prev_lat = (cfg == 1u) ? 0u : 480u;
            const uint32_t at = frame + prev_lat;
            LnvAudioBusDesc bd = lnv_audio_bus_desc_default();
            LnvAudioBus bp = { 0u }, bn = { 0u };
            LnvAudioStreamDesc sd = lnv_audio_stream_desc_default();
            LnvAudioStream p = { 0u }, n = { 0u };
            LnvAudioDspDesc dd = lnv_audio_dsp_desc_default();
            LnvAudioDsp dsp = { 0u };
            LnvAudioLimiterParams lp;
            uint32_t i;
            Fw_ w;
            LNV_REQUIRE(fw_open_(&w, 48000u, LNV_AUDIO_MODE_STANDARD));
            LNV_CHECK_EQ_INT(lnv_audio_bus_create(w.out, &bd, &bp), LNV_OK);
            LNV_CHECK_EQ_INT(lnv_audio_bus_create(w.out, &bd, &bn), LNV_OK);

            sd.source_spec.sample_rate = 48000u;
            sd.source_spec.channels = 2u;
            sd.ring_capacity_frames = 1u << 17;
            sd.bus = bp;
            LNV_CHECK_EQ_INT(lnv_audio_stream_create(w.out, &sd, &p), LNV_OK);
            sd.bus = bn;
            LNV_CHECK_EQ_INT(lnv_audio_stream_create(w.out, &sd, &n), LNV_OK);

            lp.ceiling_db = -0.3f;
            lp.release_ms = 50.0f;
            if (cfg == 0u) {
                dd = lnv_audio_dsp_desc_default();
                dd.kind = LNV_AUDIO_DSP_LIMITER;
                dd.bus = bp;
                lp.lookahead_ms = 10.0f;
                LNV_CHECK_EQ_INT(lnv_audio_dsp_create(w.out, &dd, &dsp), LNV_OK);
                LNV_CHECK_EQ_INT(lnv_audio_dsp_set_limiter(w.out, dsp, &lp), LNV_OK);
            } else if (cfg == 1u) {
                dd = lnv_audio_dsp_desc_default();
                dd.kind = LNV_AUDIO_DSP_LIMITER;
                dd.bus = bn;
                lp.lookahead_ms = 10.0f;
                LNV_CHECK_EQ_INT(lnv_audio_dsp_create(w.out, &dd, &dsp), LNV_OK);
                LNV_CHECK_EQ_INT(lnv_audio_dsp_set_limiter(w.out, dsp, &lp), LNV_OK);
            } else {
                (void)fw_limiter_(&w, p, 5.0f);
                (void)fw_limiter_(&w, n, 2.0f);
                dd = lnv_audio_dsp_desc_default();
                dd.kind = LNV_AUDIO_DSP_LIMITER;
                dd.bus = bp;
                lp.lookahead_ms = 5.0f;
                LNV_CHECK_EQ_INT(lnv_audio_dsp_create(w.out, &dd, &dsp), LNV_OK);
                LNV_CHECK_EQ_INT(lnv_audio_dsp_set_limiter(w.out, dsp, &lp), LNV_OK);
                dd = lnv_audio_dsp_desc_default();
                dd.kind = LNV_AUDIO_DSP_LIMITER;
                dd.bus = bn;
                lp.lookahead_ms = 10.0f;
                LNV_CHECK_EQ_INT(lnv_audio_dsp_create(w.out, &dd, &dsp), LNV_OK);
                LNV_CHECK_EQ_INT(lnv_audio_dsp_set_limiter(w.out, dsp, &lp), LNV_OK);
            }

            fw_write_codes_(&w, p, 1u, 2u, 0u, kind == 0u ? frame : 15000u);
            fw_write_codes_(&w, n, 2u, 2u, 0u, 6000u);
            if (kind == 0u) LNV_CHECK_EQ_INT(lnv_audio_stream_mark_eos(w.out, p), LNV_OK);
            LNV_CHECK_EQ_INT(fw_follow_(&w, n, p, kind == 0u ? UINT64_MAX : frame,
                                        kind == 2u ? 10000000 : 0, LNV_AUDIO_FADE_LINEAR), LNV_OK);
            LNV_CHECK_EQ_INT(lnv_audio_stream_play(w.out, p), LNV_OK);
            while (w.n < at + over + 1600u) fw_render_(&w, 256u, 1u);

            if (prev_lat > 0u) LNV_CHECK(fw_is_silent_(&w, 0u, prev_lat));
            if (!fw_is_codes_(&w, prev_lat, 1u, 2u, 0u, frame)) {
                lnv_test_failf(__FILE__, __LINE__, "KI-2005 case 2 (cfg=%u kind=%u): prev audio wrong before seam", cfg, kind);
            }
            for (i = 0u; i < over; i += 7u) {
                double t = ((double)i + 0.5) / (double)over;
                double want = t * (double)fw_code_(2u, i, 0u) + (1.0 - t) * (double)fw_code_(1u, frame + i, 0u);
                if (fabs((double)w.heard[(at + i) * 2u] - want) > 1e-5) {
                    lnv_test_failf(__FILE__, __LINE__, "KI-2005 case 2 (cfg=%u kind=%u): crossfade mismatch at +%u", cfg, kind, i);
                    break;
                }
            }
            if (!fw_is_codes_(&w, at + over, 2u, 2u, over, 1200u)) {
                lnv_test_failf(__FILE__, __LINE__, "KI-2005 case 2 (cfg=%u kind=%u): next seam wrong at %u", cfg, kind, at + over);
            }
            LNV_CHECK_EQ_INT(w.underruns, 0u);
            LNV_CHECK_EQ_INT(fw_state_(&w, p), LNV_AUDIO_STREAM_ENDED);
            fw_close_(&w);
        }
    }
}

/* Chained follow A -> B(stream limiter + underrun) -> C: when A underruns after B started pre-feeding
 * and B accumulated rt_follow_dry_frames, B's lead calculation must include rt_follow_dry_frames so
 * mute <= lead <= next_at <= frames still holds (avoiding LNV_ASSERT / uint32_t underflow in fade). */
static void test_follow_chain_dry_stream_dsp(void)
{
    uint32_t overlap_case;
    for (overlap_case = 0u; overlap_case < 2u; ++overlap_case) {
        const int64_t overlap_ns = overlap_case == 0u ? 0 : 10000000;
        LnvAudioStream a, b, c;
        Fw_ w;
        LNV_REQUIRE(fw_open_(&w, 48000u, LNV_AUDIO_MODE_STANDARD));
        a = fw_stream_(&w, 48000u, 2u);
        b = fw_stream_(&w, 48000u, 2u);
        c = fw_stream_(&w, 48000u, 2u);
        (void)fw_limiter_(&w, b, 10.0f); /* 480 frames held */

        /* Leave A and B empty for 3 blocks while A waits for data: A reports next_at = 650 (> 256) each block
         * so B pre-feeds dry frames into its 480-frame limiter while A's rt_dev_frames stays 0. Then feed A. */
        fw_write_codes_(&w, c, 3u, 2u, 0u, 2000u);
        LNV_CHECK_EQ_INT(fw_follow_(&w, b, a, 650u, overlap_ns, LNV_AUDIO_FADE_LINEAR), LNV_OK);
        LNV_CHECK_EQ_INT(fw_follow_(&w, c, b, 0u, overlap_ns, LNV_AUDIO_FADE_LINEAR), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_audio_stream_play(w.out, a), LNV_OK);

        fw_render_(&w, 256u, 3u);
        fw_write_codes_(&w, a, 1u, 2u, 0u, 1200u);
        fw_render_(&w, 256u, 8u);

        LNV_CHECK_EQ_INT(fw_state_(&w, a), LNV_AUDIO_STREAM_ENDED);
        LNV_CHECK_EQ_INT(fw_state_(&w, b), LNV_AUDIO_STREAM_ENDED);
        fw_close_(&w);
    }
}

LNV_TEST_SUITE(audio_follow) = {
    { "audio.follow.seam_every_frame", test_follow_seam_every_frame },
    { "audio.follow.other_formats", test_follow_other_formats },
    { "audio.follow.chain", test_follow_chain },
    { "audio.follow.all_streams", test_follow_all_streams },
    { "audio.follow.order_that_is_refused", test_follow_order_that_is_refused },
    { "audio.follow.back_and_forth", test_follow_back_and_forth },
    { "audio.follow.ended_needs_a_reset", test_follow_ended_needs_a_reset },
    { "audio.follow.ended_on_the_way", test_follow_ended_on_the_way },
    { "audio.follow.curves", test_follow_curves },
    { "audio.follow.loudness", test_follow_loudness },
    { "audio.follow.overlap_past_the_end", test_follow_overlap_past_the_end },
    { "audio.follow.seek_in_the_overlap", test_follow_seek_in_the_overlap },
    { "audio.follow.called_off", test_follow_called_off },
    { "audio.follow.called_off_and_played", test_follow_called_off_and_played },
    { "audio.follow.dry_in_the_overlap", test_follow_dry_in_the_overlap },
    { "audio.follow.prev_stays_ended", test_follow_prev_stays_ended },
    { "audio.follow.pause_both", test_follow_pause_both },
    { "audio.follow.without_data", test_follow_without_data },
    { "audio.follow.too_late", test_follow_too_late },
    { "audio.follow.errors", test_follow_errors },
    { "audio.follow.limiter", test_follow_limiter },
    { "audio.follow.dry_before_the_frame", test_follow_dry_before_the_frame },
    { "audio.follow.chain_with_limiters", test_follow_chain_with_limiters },
#if defined(LNV_AUDIO_HAS_STRETCH)
    { "audio.follow.stretch", test_follow_stretch },
    { "audio.follow.stretch_without_content", test_follow_stretch_without_content },
    { "audio.follow.chain_with_stretch", test_follow_chain_with_stretch },
#endif
    { "audio.follow.device_change", test_follow_and_device_change },
    { "audio.follow.lost_device", test_follow_and_lost_device },
    { "audio.follow.passed_on_the_way", test_follow_passed_on_the_way },
    { "audio.follow.random", test_follow_random },
    { "audio.follow.random_dsps", test_follow_random_dsps },
    { "audio.follow.while_rendering", test_follow_while_rendering },
    { "audio.follow.eos_snapshot_consistent", test_follow_eos_snapshot_consistent },
    { "audio.follow.resampler_eos_short_lengths", test_follow_resampler_eos_short_lengths },
    { "audio.follow.dry_and_bus_latency", test_follow_dry_and_bus_latency },
    { "audio.follow.chain_dry_stream_dsp", test_follow_chain_dry_stream_dsp },
};
LNV_TEST_SUITE_COUNT(audio_follow);
