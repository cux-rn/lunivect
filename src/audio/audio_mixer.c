/*
 * Lunivect Audio - real-time audio callback & mixing core (RFC-0012 §2, §3, §4).
 * SPDX-License-Identifier: MIT
 *
 * REAL-TIME INVARIANT (AGENTS.md §2.9):
 * Every function called by lnv_audio_rt_render_() performs:
 * - ZERO heap allocations / frees;
 * - ZERO mutexes / locks / condition variables;
 * - ZERO logging / formatting / IO / OS syscalls.
 */
#include "audio_internal.h"

/* ==== Sample Conversion Helpers (RT-safe, pure math) ========================================= */

/* Clamp to [lo, hi]; NaN becomes 0 (silence) because converting NaN to an integer is undefined behaviour. */
static float lnv_clamp_f32_(float v, float lo, float hi)
{
    if (v != v) return 0.0f;
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

static void lnv_pcm_to_f32_(LnvAudioFormat fmt, const unsigned char *src, float *dst, uint32_t sample_count)
{
    uint32_t i;
    switch (fmt) {
    case LNV_AUDIO_FMT_F32:
        memcpy(dst, src, (size_t)sample_count * sizeof(float));
        break;
    case LNV_AUDIO_FMT_S16: {
        const int16_t *s = (const int16_t *)(const void *)src;
        for (i = 0u; i < sample_count; i++) {
            dst[i] = (float)s[i] * (1.0f / 32768.0f);
        }
        break;
    }
    case LNV_AUDIO_FMT_S24_PACKED:
        for (i = 0u; i < sample_count; i++) {
            const unsigned char *p = src + (size_t)i * 3u;
            int32_t v = (int32_t)(((uint32_t)p[2] << 16) | ((uint32_t)p[1] << 8) | (uint32_t)p[0]);
            if (v >= 0x800000) v -= 0x1000000;   /* a left shift of a negative number has no defined result */
            dst[i] = (float)v * (1.0f / 8388608.0f);
        }
        break;
    case LNV_AUDIO_FMT_S32: {
        const int32_t *s = (const int32_t *)(const void *)src;
        for (i = 0u; i < sample_count; i++) {
            dst[i] = (float)((double)s[i] * (1.0 / 2147483648.0));
        }
        break;
    }
    default:
        memset(dst, 0, (size_t)sample_count * sizeof(float));
        break;
    }
}

static void lnv_f32_to_pcm_(LnvAudioFormat fmt, const float *src, unsigned char *dst, uint32_t sample_count)
{
    uint32_t i;
    switch (fmt) {
    case LNV_AUDIO_FMT_F32:
        memcpy(dst, src, (size_t)sample_count * sizeof(float));
        break;
    case LNV_AUDIO_FMT_S16: {
        int16_t *d = (int16_t *)(void *)dst;
        for (i = 0u; i < sample_count; i++) {
            float c = lnv_clamp_f32_(src[i], -1.0f, 1.0f);
            double scaled = (double)c * 32767.0;
            if (scaled > 32767.0) scaled = 32767.0;
            if (scaled < -32768.0) scaled = -32768.0;
            d[i] = (int16_t)scaled;
        }
        break;
    }
    case LNV_AUDIO_FMT_S24_PACKED:
        for (i = 0u; i < sample_count; i++) {
            float c = lnv_clamp_f32_(src[i], -1.0f, 1.0f);
            double scaled = (double)c * 8388607.0;
            int32_t v;
            unsigned char *p = dst + (size_t)i * 3u;
            if (scaled > 8388607.0) scaled = 8388607.0;
            if (scaled < -8388608.0) scaled = -8388608.0;
            v = (int32_t)scaled;
            p[0] = (unsigned char)((uint32_t)v & 0xFFu);
            p[1] = (unsigned char)(((uint32_t)v >> 8) & 0xFFu);
            p[2] = (unsigned char)(((uint32_t)v >> 16) & 0xFFu);
        }
        break;
    case LNV_AUDIO_FMT_S32: {
        int32_t *d = (int32_t *)(void *)dst;
        for (i = 0u; i < sample_count; i++) {
            float c = lnv_clamp_f32_(src[i], -1.0f, 1.0f);
            double scaled = (double)c * 2147483647.0;
            if (scaled > 2147483647.0) scaled = 2147483647.0;
            if (scaled < -2147483648.0) scaled = -2147483648.0;
            d[i] = (int32_t)scaled;
        }
        break;
    }
    default:
        break;
    }
}

/* Lossless BITPERFECT integer copy / zero-padded container widening (no gain/dither/float). */
static void lnv_bitperfect_copy_(LnvAudioFormat src_fmt,
                                 LnvAudioFormat dst_fmt,
                                 const unsigned char *src,
                                 unsigned char *dst,
                                 uint32_t sample_count)
{
    uint32_t i;
    if (src_fmt == dst_fmt) {
        memcpy(dst, src, (size_t)sample_count * (size_t)lnv_audio_format_bytes_(src_fmt));
        return;
    }
    if (src_fmt == LNV_AUDIO_FMT_S16 && dst_fmt == LNV_AUDIO_FMT_S32) {
        const int16_t *s = (const int16_t *)(const void *)src;
        int32_t *d = (int32_t *)(void *)dst;
        for (i = 0u; i < sample_count; i++) {
            d[i] = (int32_t)((uint32_t)(uint16_t)s[i] << 16);
        }
        return;
    }
    if (src_fmt == LNV_AUDIO_FMT_S24_PACKED && dst_fmt == LNV_AUDIO_FMT_S32) {
        int32_t *d = (int32_t *)(void *)dst;
        for (i = 0u; i < sample_count; i++) {
            const unsigned char *p = src + (size_t)i * 3u;
            uint32_t u = ((uint32_t)p[2] << 24)
                       | ((uint32_t)p[1] << 16)
                       | ((uint32_t)p[0] << 8);
            d[i] = (int32_t)u;
        }
        return;
    }
    memset(dst, 0, (size_t)sample_count * (size_t)lnv_audio_format_bytes_(dst_fmt));
}

/* ==== RT Event Push & Tap Metering =========================================================== */

static void lnv_rt_post_event_(LnvAudioOutput *output, LnvAudioEventKind kind, uint64_t stream_id, uint64_t value)
{
    LnvAudioRtEvent_ ev;
    ev.kind = kind;
    ev.stream_id = stream_id;
    ev.value = value;
    (void)lnv_spsc_ring_push(&output->rt_event_ring, &ev);
}

static void lnv_rt_feed_tap_(LnvAudioTapRt_ *tap, const float *interleaved_f32, uint32_t frames, uint32_t channels)
{
    uint32_t f;
    uint32_t c;
    uint32_t ch = channels <= LNV_AUDIO_MAX_CHANNELS ? channels : LNV_AUDIO_MAX_CHANNELS;
    float peak[LNV_AUDIO_MAX_CHANNELS];
    double sum_sq[LNV_AUDIO_MAX_CHANNELS];
    uint64_t seq;

    if (tap == NULL || frames == 0u || ch == 0u) return;

    for (c = 0u; c < ch; c++) {
        peak[c] = 0.0f;
        sum_sq[c] = 0.0;
    }
    for (f = 0u; f < frames; f++) {
        const float *row = interleaved_f32 + (size_t)f * (size_t)channels;
        for (c = 0u; c < ch; c++) {
            float a = row[c] < 0.0f ? -row[c] : row[c];
            if (a > peak[c]) peak[c] = a;
            sum_sq[c] += (double)row[c] * (double)row[c];
        }
    }

    /* Optional SPSC sample ring for FFT taps (non-blocking drop on overflow). */
    if (tap->sample_ring != NULL && tap->ring_cap_frames > 0u) {
        uint64_t wp = lnv_atomic_load_u64(&tap->ring_write_pos, LNV_ORDER_RELAXED);
        uint64_t rp = lnv_atomic_load_u64(&tap->ring_read_pos, LNV_ORDER_ACQUIRE);
        uint64_t used = wp - rp;
        uint32_t free_frames = used < (uint64_t)tap->ring_cap_frames
            ? (uint32_t)((uint64_t)tap->ring_cap_frames - used)
            : 0u;
        uint32_t to_copy = frames < free_frames ? frames : free_frames;
        if (to_copy > 0u) {
            uint32_t idx = (uint32_t)(wp & (uint64_t)tap->ring_mask);
            uint32_t first = tap->ring_cap_frames - idx;
            if (first > to_copy) first = to_copy;
            memcpy(tap->sample_ring + (size_t)idx * (size_t)tap->channels,
                   interleaved_f32,
                   (size_t)first * (size_t)tap->channels * sizeof(float));
            if (to_copy > first) {
                memcpy(tap->sample_ring,
                       interleaved_f32 + (size_t)first * (size_t)tap->channels,
                       (size_t)(to_copy - first) * (size_t)tap->channels * sizeof(float));
            }
            lnv_atomic_store_u64(&tap->ring_write_pos, wp + (uint64_t)to_copy, LNV_ORDER_RELEASE);
        }
        if (to_copy < frames) {
            uint64_t cur_drop = lnv_atomic_load_u64(&tap->dropped_frames, LNV_ORDER_RELAXED);
            lnv_atomic_store_u64(&tap->dropped_frames, cur_drop + (uint64_t)(frames - to_copy), LNV_ORDER_RELAXED);
        }
    }

    /* Publish linear peak & RMS under single-writer seqlock (ARM64 release fence + relaxed atomics). */
    seq = lnv_atomic_load_u64(&tap->meter_seq, LNV_ORDER_RELAXED);
    lnv_atomic_store_u64(&tap->meter_seq, seq + 1u, LNV_ORDER_RELAXED);
    lnv_atomic_thread_fence(LNV_ORDER_RELEASE);
    for (c = 0u; c < ch; c++) {
        float rms = (float)sqrt(sum_sq[c] / (double)frames);
        float s = tap->smoothing;
        if (s > 0.0f && s < 1.0f) {
            tap->rt_peak_lin[c] = tap->rt_peak_lin[c] * s + peak[c] * (1.0f - s);
            tap->rt_rms_lin[c] = tap->rt_rms_lin[c] * s + rms * (1.0f - s);
        } else {
            tap->rt_peak_lin[c] = peak[c];
            tap->rt_rms_lin[c] = rms;
        }
        lnv_atomic_store_u32(&tap->peak_lin_bits[c], lnv_audio_f32_to_u32_(tap->rt_peak_lin[c]), LNV_ORDER_RELAXED);
        lnv_atomic_store_u32(&tap->rms_lin_bits[c], lnv_audio_f32_to_u32_(tap->rt_rms_lin[c]), LNV_ORDER_RELAXED);
    }
    lnv_atomic_store_u64(&tap->meter_seq, seq + 2u, LNV_ORDER_RELEASE);
}

/* ==== Command Processing (RT-safe) =========================================================== */

static LnvAudioStreamRt_ *lnv_rt_find_stream_(const LnvAudioGraphSnapshot_ *snap, uint64_t id)
{
    uint32_t i;
    for (i = 0u; i < snap->stream_count; i++) {
        if (snap->streams[i] != NULL && snap->streams[i]->handle_id == id) {
            return snap->streams[i];
        }
    }
    return NULL;
}

static LnvAudioBusRt_ *lnv_rt_find_bus_(const LnvAudioGraphSnapshot_ *snap, uint64_t id)
{
    uint32_t i;
    for (i = 0u; i < snap->bus_count; i++) {
        uint32_t idx = snap->bus_order[i];
        if (snap->buses[idx] != NULL && snap->buses[idx]->handle_id == id) {
            return snap->buses[idx];
        }
    }
    return NULL;
}

/* `s` begins, or will not: either way it waits no longer. */
static void lnv_rt_unfollow_(LnvAudioStreamRt_ *s)
{
    s->rt_follow_prev = 0u;
    lnv_atomic_store_u32(&s->follow_done, s->rt_follow_seq, LNV_ORDER_RELEASE);
}

static void lnv_rt_reset_stream_dsps_(const LnvAudioGraphSnapshot_ *snap, uint64_t stream_id)
{
    uint32_t si;
    for (si = 0u; si < snap->stream_count; si++) {
        if (snap->streams[si] != NULL && snap->streams[si]->handle_id == stream_id) {
            uint32_t di;
            snap->streams[si]->stretch_in_accum = 0.0;
            snap->streams[si]->rt_resampler_flushed = 0u;
            snap->streams[si]->rt_tail_frames = 0.0;
            snap->streams[si]->rt_dsps_empty = true;
            if (snap->streams[si]->resampler != NULL) lnv_audio_resampler_reset_(snap->streams[si]->resampler);
            snap->streams[si]->rt_dev_base = lnv_atomic_load_u64(&snap->streams[si]->read_pos, LNV_ORDER_RELAXED);
            snap->streams[si]->rt_dev_frames = 0u;
            snap->streams[si]->rt_follow_in.len_ns = 0.0;
            snap->streams[si]->rt_follow_out.len_ns = 0.0;
            snap->streams[si]->rt_follow_over = false;
            snap->streams[si]->rt_follow_dry_frames = 0.0;
            snap->streams[si]->rt_follow_seam_set = false;
            snap->streams[si]->rt_follow_stopping = false;
            for (di = 0u; di < snap->stream_dsp_counts[si]; di++) {
                LnvAudioDspRt_ *dsp = snap->stream_dsps[si][di];
                if (dsp == NULL) continue;
                if (dsp->kind == LNV_AUDIO_DSP_EQ && dsp->eq != NULL) {
                    lnv_audio_eq_reset_rt_(dsp->eq);
                } else if (dsp->kind == LNV_AUDIO_DSP_LIMITER && dsp->limiter != NULL) {
                    lnv_audio_limiter_reset_rt_(dsp->limiter);
                }
#if defined(LNV_AUDIO_HAS_STRETCH)
                else if (dsp->kind == LNV_AUDIO_DSP_STRETCH && dsp->stretch != NULL) {
                    LnvAudioStretchInst_ *inst = (LnvAudioStretchInst_ *)lnv_atomic_load_ptr(
                        &dsp->stretch->active_inst, LNV_ORDER_ACQUIRE);
                    if (inst != NULL) lnv_audio_stretch_inst_reset_rt_(inst);
                }
#endif
            }
            break;
        }
    }
}

/* The sound of the stream stops here, mostly not at zero, which would be heard as a click. Its last value fades
 * out rather than the sound itself, because after a seek no old content may be played (RFC-0012 §2.2). What
 * comes next fades in, except at the start of a track, which has its own attack. */
static void lnv_rt_cut_stream_(LnvAudioStreamRt_ *s, bool fade_in)
{
    memcpy(s->rt_cut_out, s->rt_last_out, sizeof(s->rt_cut_out));
    s->rt_cut_fade = 1.0f;
    s->rt_fade_in = fade_in ? 0.0f : 1.0f;
}

static void lnv_rt_drain_commands_(LnvAudioOutput *output, const LnvAudioGraphSnapshot_ *snap, size_t count)
{
    LnvAudioCmd_ cmd;
    for (; count > 0u && lnv_spsc_ring_pop(&output->cmd_ring, &cmd); count--) {
        LnvAudioStreamRt_ *s = lnv_rt_find_stream_(snap, cmd.target_id); /* NULL for the commands of a bus */
        if (cmd.kind == LNV_AUDIO_CMD_STOP || cmd.kind == LNV_AUDIO_CMD_SEEK_FLUSH) {
            /* What follows this stream had its place in the sound that is thrown away here. */
            uint32_t i;
            for (i = 0u; i < snap->stream_count; i++) {
                if (snap->streams[i] != NULL && snap->streams[i]->rt_follow_prev == cmd.target_id) {
                    lnv_rt_unfollow_(snap->streams[i]);
                }
            }
        }
        switch (cmd.kind) {
        case LNV_AUDIO_CMD_PLAY: {
            if (s != NULL && s->rt_follow_prev != 0u && cmd.u32_arg != 0u) {
                s->rt_follow_hold = false;
            } else if (s != NULL && !s->rt_follow_over) {
                /* The stream before was destroyed, which only the next block would notice. */
                if (s->rt_follow_prev != 0u) lnv_rt_unfollow_(s);
                s->rt_state = LNV_AUDIO_STREAM_PLAYING;
                s->rt_ended_notified = false;
            }
            break;
        }
        case LNV_AUDIO_CMD_PAUSE: {
            if (s != NULL && (s->rt_state == LNV_AUDIO_STREAM_PLAYING || s->rt_state == LNV_AUDIO_STREAM_DRAINING)) {
                s->rt_state = LNV_AUDIO_STREAM_PAUSED;
                lnv_rt_cut_stream_(s, true);
            }
            /* The stream before may come to the seam ahead of its own pause: this one must not start then. */
            if (s != NULL) s->rt_follow_hold = true;
            break;
        }
        case LNV_AUDIO_CMD_STOP: {
            if (s != NULL) {
                if (lnv_atomic_load_u64(&s->read_pos, LNV_ORDER_RELAXED) < cmd.u64_arg) {
                    lnv_atomic_store_u64(&s->read_pos, cmd.u64_arg, LNV_ORDER_RELEASE);
                }
                s->rt_resets++;
                s->rt_state = LNV_AUDIO_STREAM_STOPPED;
                if (s->rt_follow_prev != 0u) lnv_rt_unfollow_(s);
                lnv_rt_cut_stream_(s, false);
                s->rt_frames_played = 0u;
                s->rt_content_ns_exact = 0.0;
                s->rt_audible_ns = 0.0;
                s->rt_ended_notified = false;
                s->rt_seek_wait = false;
                lnv_rt_reset_stream_dsps_(snap, s->handle_id);
            }
            break;
        }
        case LNV_AUDIO_CMD_SEEK_FLUSH: {
            if (s != NULL) {
                uint64_t cur_rp = lnv_atomic_load_u64(&s->read_pos, LNV_ORDER_RELAXED);
                uint64_t flush_to = cmd.u64_arg;
                /* Advance read_pos ONLY to flush_to; frames pushed after seek_reset() are preserved! */
                if (cur_rp < flush_to) {
                    lnv_atomic_store_u64(&s->read_pos, flush_to, LNV_ORDER_RELEASE);
                }
                s->rt_content_ns_exact = (double)cmd.i64_arg;
                s->rt_audible_ns = s->rt_content_ns_exact;
                s->rt_generation = cmd.u32_arg;
                s->rt_resets++;
                lnv_rt_cut_stream_(s, cmd.i64_arg > 0);
                s->rt_ended_notified = false;
                s->rt_seek_wait = true;
                if (s->rt_state == LNV_AUDIO_STREAM_DRAINING || s->rt_state == LNV_AUDIO_STREAM_ENDED) {
                    s->rt_state = LNV_AUDIO_STREAM_PLAYING;
                }
                lnv_rt_reset_stream_dsps_(snap, s->handle_id);
            }
            break;
        }
        case LNV_AUDIO_CMD_FOLLOW: {
            LnvAudioStreamRt_ *prev = lnv_rt_find_stream_(snap, cmd.other_id);
            if (s != NULL && lnv_atomic_load_u32(&s->ended_in, LNV_ORDER_RELAXED) == s->rt_resets + 1u) {
                /* It came to its end after the owner had looked: nothing of it may be heard any more. */
                s->rt_follow_seq++;
                lnv_rt_unfollow_(s);
            } else if (s != NULL) {
                if (s->rt_state == LNV_AUDIO_STREAM_PLAYING || s->rt_state == LNV_AUDIO_STREAM_DRAINING) {
                    lnv_rt_cut_stream_(s, true);
                }
                s->rt_state = LNV_AUDIO_STREAM_PAUSED;
                s->rt_ended_notified = false;
                s->rt_seek_wait = false;
                s->rt_follow_in.len_ns = 0.0;
                s->rt_follow_out.len_ns = 0.0;
                s->rt_follow_prev = cmd.other_id;
                s->rt_follow_at = UINT32_MAX;
                s->rt_follow_frame = cmd.u64_arg;
                s->rt_follow_overlap_ns = cmd.i64_arg;
                s->rt_follow_curve = cmd.u32_arg;
                s->rt_follow_hold = false;
                s->rt_follow_dry_frames = 0.0;
                s->rt_follow_seam_set = false;
                s->rt_follow_stopping = false;
                s->rt_follow_seq++;
                if (prev != NULL) {
                    prev->rt_follow_next = s->handle_id;
                    prev->rt_follow_dry_frames = 0.0;
                    prev->rt_follow_seam_set = false;
                    prev->rt_follow_stopping = false;
                }
            }
            break;
        }
        case LNV_AUDIO_CMD_STREAM_GAIN: {
            if (s != NULL) s->rt_gain_target = cmd.f32_arg;
            break;
        }
        case LNV_AUDIO_CMD_STREAM_PAN: {
            if (s != NULL) s->rt_pan = cmd.f32_arg;
            break;
        }
        case LNV_AUDIO_CMD_STREAM_MUTED: {
            if (s != NULL) s->rt_muted = (cmd.u32_arg != 0u);
            break;
        }
        case LNV_AUDIO_CMD_STREAM_RATE: {
            if (s != NULL && cmd.f32_arg >= 0.25f && cmd.f32_arg <= 4.0f) {
                s->rt_sim_rate = cmd.f32_arg;
            }
            break;
        }
        case LNV_AUDIO_CMD_BUS_GAIN: {
            LnvAudioBusRt_ *b = lnv_rt_find_bus_(snap, cmd.target_id);
            if (b != NULL) b->gain_target = cmd.f32_arg;
            break;
        }
        case LNV_AUDIO_CMD_BUS_MUTED: {
            LnvAudioBusRt_ *b = lnv_rt_find_bus_(snap, cmd.target_id);
            if (b != NULL) b->muted = (cmd.u32_arg != 0u);
            break;
        }
        default:
            break;
        }
    }
}

/* ==== Stream Ring Pull Helpers (RT-safe) ===================================================== */

/* Peek up to `want_frames` raw frames from stream SPSC ring into interleaved float without advancing read_pos. */
static uint32_t lnv_rt_peek_stream_f32_(LnvAudioStreamRt_ *s, float *dst_f32, uint32_t want_frames,
                                        uint64_t *out_rp, uint64_t *out_eos_pos)
{
    uint64_t rp = lnv_atomic_load_u64(&s->read_pos, LNV_ORDER_RELAXED);
    uint64_t wp = lnv_atomic_load_u64(&s->write_pos, LNV_ORDER_ACQUIRE);
    uint64_t eos_pos = s->rt_eos_pos;
    uint64_t limit = wp;
    uint64_t avail;
    uint32_t take;
    uint32_t idx;
    uint32_t first;
    uint32_t ch = s->source_spec.channels;

    *out_rp = rp;
    *out_eos_pos = eos_pos;
    if (eos_pos != UINT64_MAX && eos_pos < limit) {
        limit = eos_pos;
    }
    avail = (limit > rp) ? (limit - rp) : 0u;
    take = avail < (uint64_t)want_frames ? (uint32_t)avail : want_frames;

    if (take > 0u) {
        idx = (uint32_t)(rp & (uint64_t)s->ring_mask);
        first = s->ring_cap_frames - idx;
        if (first > take) first = take;
        lnv_pcm_to_f32_(s->source_spec.format,
                        s->pcm_ring + (size_t)idx * (size_t)s->frame_bytes,
                        dst_f32,
                        first * ch);
        if (take > first) {
            lnv_pcm_to_f32_(s->source_spec.format,
                            s->pcm_ring,
                            dst_f32 + (size_t)first * (size_t)ch,
                            (take - first) * ch);
        }
    }
    return take;
}

/* Read and consume up to `want_frames` raw frames from stream SPSC ring into interleaved float. */
static uint32_t lnv_rt_pull_stream_f32_(LnvAudioStreamRt_ *s, float *dst_f32, uint32_t want_frames,
                                        bool *out_reached_eos)
{
    uint64_t rp = 0u;
    uint64_t eos_pos = UINT64_MAX;
    uint32_t take = lnv_rt_peek_stream_f32_(s, dst_f32, want_frames, &rp, &eos_pos);
    if (take > 0u) {
        rp += (uint64_t)take;
        lnv_atomic_store_u64(&s->read_pos, rp, LNV_ORDER_RELEASE);
    }
    *out_reached_eos = (eos_pos != UINT64_MAX && rp >= eos_pos);
    return take;
}

/* Single-writer seqlock with release fence + relaxed atomic payload fields: the RT thread, and the owner only while there is none. */
static void lnv_rt_publish_stream_state_(LnvAudioStreamRt_ *s, float effective_rate, uint32_t gen)
{
    const uint64_t sseq = lnv_atomic_load_u64(&s->snap_seq, LNV_ORDER_RELAXED);
    lnv_atomic_store_u64(&s->snap_seq, sseq + 1u, LNV_ORDER_RELAXED);
    lnv_atomic_thread_fence(LNV_ORDER_RELEASE);
    lnv_atomic_store_u32(&s->snap_state, (uint32_t)s->rt_state, LNV_ORDER_RELAXED);
    lnv_atomic_store_u64(&s->snap_frames_played, s->rt_frames_played, LNV_ORDER_RELAXED);
    lnv_atomic_store_u64(&s->snap_content_ns, (uint64_t)(int64_t)s->rt_content_ns_exact, LNV_ORDER_RELAXED);
    lnv_atomic_store_u64(&s->snap_underrun_count, s->rt_underrun_count, LNV_ORDER_RELAXED);
    lnv_atomic_store_u32(&s->snap_generation, gen, LNV_ORDER_RELAXED);
    lnv_atomic_store_u32(&s->snap_playback_rate_bits, lnv_audio_f32_to_u32_(effective_rate), LNV_ORDER_RELAXED);
    lnv_atomic_store_u64(&s->snap_seq, sseq + 2u, LNV_ORDER_RELEASE);
}

void lnv_audio_hist_write_(LnvAudioClockEntry_ *hist, LnvAtomicU64 *write_seq, const LnvAudioClockAt_ *at)
{
    const uint64_t seq = lnv_atomic_load_u64(write_seq, LNV_ORDER_RELAXED);
    LnvAudioClockEntry_ *e = &hist[seq & (uint64_t)LNV_AUDIO_CLOCK_HIST_MASK];

    /* Who sees any of what follows sees write_seq at `seq` at least, and so that the entry which was here is gone: a
     * store with release order holds back what is before it, not what is after it. */
    lnv_atomic_thread_fence(LNV_ORDER_RELEASE);
    lnv_atomic_store_u64(&e->device_frame_start, at->device_frame_start, LNV_ORDER_RELAXED);
    lnv_atomic_store_u64(&e->source_content_ns, (uint64_t)at->source_content_ns, LNV_ORDER_RELAXED);
    lnv_atomic_store_u32(&e->playback_rate_bits, lnv_audio_f32_to_u32_(at->playback_rate), LNV_ORDER_RELAXED);
    lnv_atomic_store_u32(&e->generation, at->generation, LNV_ORDER_RELAXED);
    lnv_atomic_store_u64(write_seq, seq + 1u, LNV_ORDER_RELEASE);
}

bool lnv_audio_hist_read_(const LnvAudioClockEntry_ *hist, const LnvAtomicU64 *write_seq, uint64_t seq, LnvAudioClockAt_ *out)
{
    const LnvAudioClockEntry_ *e = &hist[seq & (uint64_t)LNV_AUDIO_CLOCK_HIST_MASK];
    out->device_frame_start = lnv_atomic_load_u64(&e->device_frame_start, LNV_ORDER_RELAXED);
    out->source_content_ns = (int64_t)lnv_atomic_load_u64(&e->source_content_ns, LNV_ORDER_RELAXED);
    out->playback_rate = lnv_audio_u32_to_f32_(lnv_atomic_load_u32(&e->playback_rate_bits, LNV_ORDER_RELAXED));
    out->generation = lnv_atomic_load_u32(&e->generation, LNV_ORDER_RELAXED);
    lnv_atomic_thread_fence(LNV_ORDER_ACQUIRE);
    return lnv_atomic_load_u64(write_seq, LNV_ORDER_RELAXED) - seq < (uint64_t)LNV_AUDIO_CLOCK_HIST_CAP;
}

static void lnv_rt_publish_stream_clock_(LnvAudioStreamRt_ *s,
                                         uint64_t device_frame_start,
                                         int64_t start_content_ns,
                                         float effective_rate,
                                         uint32_t gen)
{
    LnvAudioClockAt_ at;
    at.device_frame_start = device_frame_start;
    at.source_content_ns = start_content_ns;
    at.playback_rate = effective_rate;
    at.generation = gen;
    lnv_audio_hist_write_(s->hist, &s->hist_write_seq, &at);
    lnv_rt_publish_stream_state_(s, effective_rate, gen);
}

static void lnv_rt_end_stream_(LnvAudioOutput *output, LnvAudioStreamRt_ *s)
{
    s->rt_state = LNV_AUDIO_STREAM_ENDED;
    lnv_atomic_store_u32(&s->ended_in, s->rt_resets + 1u, LNV_ORDER_RELEASE); /* before the owner can see the end */
    if (!s->rt_ended_notified) {
        s->rt_ended_notified = true;
        lnv_rt_post_event_(output, LNV_AUDIO_EVENT_STREAM_ENDED, s->handle_id, 0u);
    }
}

static void lnv_rt_count_underrun_(LnvAudioOutput *output, LnvAudioStreamRt_ *s)
{
    s->rt_underrun_count++;
    lnv_rt_post_event_(output, LNV_AUDIO_EVENT_UNDERRUN, s->handle_id, s->rt_underrun_count);
}

/* Publish the clock of a block in which the content from `start_ns` on is heard at `rate`. The clock never goes
 * back: when a DSP begins to hold more, or was just emptied by a seek, it waits until the sound has caught up.
 * It never passes the content taken from the ring either: what follows after the last frame is silence. */
static void lnv_rt_publish_audible_block_(LnvAudioStreamRt_ *s, uint64_t device_frame_start,
                                          uint32_t frames, uint32_t device_rate, double start_ns, float rate)
{
    double block_ns = ((double)frames * 1e9) / (double)device_rate;
    double end_ns = start_ns + block_ns * (double)rate;
    if (start_ns < s->rt_audible_ns || end_ns > s->rt_content_ns_exact) {
        if (start_ns < s->rt_audible_ns) start_ns = s->rt_audible_ns;
        if (end_ns > s->rt_content_ns_exact) end_ns = s->rt_content_ns_exact;
        if (end_ns < start_ns) end_ns = start_ns;
        rate = (float)((end_ns - start_ns) / block_ns);
    }
    s->rt_audible_ns = end_ns;
    lnv_rt_publish_stream_clock_(s, device_frame_start, (int64_t)start_ns, rate, s->rt_generation);
}

/* ==== BITPERFECT Integer Pass-Through Block ================================================== */

static void lnv_rt_render_bitperfect_chunk_(LnvAudioOutput *output,
                                            const LnvAudioGraphSnapshot_ *snap,
                                            unsigned char *dst_bytes,
                                            uint32_t chunk_frames,
                                            uint64_t device_frame_start)
{
    LnvAudioSpec dev = output->chain_info.device_spec;
    uint32_t dev_frame_bytes = lnv_audio_format_bytes_(dev.format) * dev.channels;
    uint32_t total_bytes = chunk_frames * dev_frame_bytes;
    LnvAudioStreamRt_ *s = (snap->stream_count > 0u) ? snap->streams[0] : NULL;
    uint32_t ti;

    if (s == NULL || (s->rt_state != LNV_AUDIO_STREAM_PLAYING && s->rt_state != LNV_AUDIO_STREAM_DRAINING)) {
        memset(dst_bytes, 0, (size_t)total_bytes);
        if (s != NULL) {
            lnv_rt_publish_audible_block_(s, device_frame_start, chunk_frames, dev.sample_rate,
                                          s->rt_audible_ns, 0.0f);
        }
    } else {
        uint64_t rp = lnv_atomic_load_u64(&s->read_pos, LNV_ORDER_RELAXED);
        uint64_t wp = lnv_atomic_load_u64(&s->write_pos, LNV_ORDER_ACQUIRE);
        uint64_t eos_pos = lnv_atomic_load_u64(&s->eos_write_pos, LNV_ORDER_ACQUIRE);
        s->rt_eos_pos = eos_pos;
        uint64_t limit = (eos_pos != UINT64_MAX && eos_pos < wp) ? eos_pos : wp;
        uint64_t avail = (limit > rp) ? (limit - rp) : 0u;
        uint32_t take = avail < (uint64_t)chunk_frames ? (uint32_t)avail : chunk_frames;
        double start_content_ns = s->rt_content_ns_exact;
        float eff_rate = 0.0f;

        if (take > 0u || eos_pos != UINT64_MAX) s->rt_seek_wait = false;

        if (eos_pos != UINT64_MAX && s->rt_state == LNV_AUDIO_STREAM_PLAYING) {
            s->rt_state = LNV_AUDIO_STREAM_DRAINING;
        }

        if (take > 0u) {
            uint32_t idx = (uint32_t)(rp & (uint64_t)s->ring_mask);
            uint32_t first = s->ring_cap_frames - idx;
            if (first > take) first = take;

            if (!s->rt_muted) {
                lnv_bitperfect_copy_(s->source_spec.format, dev.format,
                                     s->pcm_ring + (size_t)idx * (size_t)s->frame_bytes,
                                     dst_bytes,
                                     first * dev.channels);
                if (take > first) {
                    lnv_bitperfect_copy_(s->source_spec.format, dev.format,
                                         s->pcm_ring,
                                         dst_bytes + (size_t)first * (size_t)dev_frame_bytes,
                                         (take - first) * dev.channels);
                }
            } else {
                memset(dst_bytes, 0, (size_t)take * (size_t)dev_frame_bytes);
            }
            rp += (uint64_t)take;
            lnv_atomic_store_u64(&s->read_pos, rp, LNV_ORDER_RELEASE);
            s->rt_frames_played += (uint64_t)take;
            s->rt_content_ns_exact += ((double)take * 1e9) / (double)s->source_spec.sample_rate;
            eff_rate = (take == chunk_frames) ? 1.0f : ((float)take / (float)chunk_frames);
        }

        if (take < chunk_frames) {
            memset(dst_bytes + (size_t)take * (size_t)dev_frame_bytes, 0,
                   (size_t)(chunk_frames - take) * (size_t)dev_frame_bytes);
        }
        if (eos_pos != UINT64_MAX && rp >= eos_pos) {
            lnv_rt_end_stream_(output, s);
        } else if (take < chunk_frames && !s->rt_seek_wait) {
            lnv_rt_count_underrun_(output, s);
        }

        lnv_rt_publish_audible_block_(s, device_frame_start, chunk_frames, dev.sample_rate,
                                      start_content_ns, eff_rate);
    }

    /* Master-bus read-only analysis tap: copy AFTER integer output written, never mutates dst_bytes. */
    if (snap->tap_count > 0u && output->stream_scratch != NULL) {
        lnv_pcm_to_f32_(dev.format, dst_bytes, output->stream_scratch, chunk_frames * dev.channels);
        for (ti = 0u; ti < snap->tap_count; ti++) {
            LnvAudioTapRt_ *tap = snap->taps[ti];
            if (tap != NULL && tap->bus_index == 0u) {
                lnv_rt_feed_tap_(tap, output->stream_scratch, chunk_frames, dev.channels);
            }
        }
    }
}

/* ==== Float Mixing Graph Block (STANDARD / LOW_LATENCY / CREATIVE) =========================== */

/* Pull `want_frames` at device sample rate (directly or via SpeexDSP Q8 resampler; strictly RT-safe).
 * `*out_reached_eos` is set once nothing more can come, not even out of the resampler. */
static uint32_t lnv_rt_pull_stream_dev_rate_(LnvAudioStreamRt_ *s,
                                             uint32_t dev_sample_rate,
                                             float *dst_f32,
                                             uint32_t want_frames,
                                             uint32_t *out_consumed_src,
                                             bool *out_reached_eos)
{
    uint32_t src_ch = s->source_spec.channels;
    uint32_t consumed = 0u;
    bool eos = false;
    uint32_t produced = 0u;

    if (s->resampler == NULL) {
        produced = lnv_rt_pull_stream_f32_(s, dst_f32, want_frames, &eos);
        consumed = produced;
    } else {
        uint32_t out_done = 0u;
        uint32_t guard_iters = 0u;
        while (out_done < want_frames && guard_iters < 32u) {
            uint32_t need_out = want_frames - out_done;
            double ratio = (double)s->source_spec.sample_rate / (double)dev_sample_rate;
            uint32_t est_in = (uint32_t)((double)need_out * ratio) + 4u;
            uint64_t rp = 0u;
            uint64_t eos_pos = UINT64_MAX;
            uint32_t got_in;
            uint32_t in_used;
            uint32_t out_got;
            bool flush = false;

            /* The first frame out needs half a filter in: with a few frames wanted, the loop would run out first. */
            if (s->rt_dev_frames == 0u && out_done == 0u) est_in += s->resampler_latency_frames;
            if (est_in > s->resample_in_cap) est_in = s->resample_in_cap;
            got_in = lnv_rt_peek_stream_f32_(s, s->resample_in_buf, est_in, &rp, &eos_pos);
            if (got_in == 0u) {
                if (eos_pos == UINT64_MAX || rp < eos_pos) break;
                /* The filter still holds the last frames of the stream: silence pushes them out. */
                flush = true;
                got_in = s->resampler_latency_frames > s->rt_resampler_flushed
                       ? s->resampler_latency_frames - s->rt_resampler_flushed : 0u;
                if (got_in == 0u) {
                    eos = true;
                    break;
                }
                if (got_in > est_in) got_in = est_in;
                memset(s->resample_in_buf, 0, (size_t)got_in * (size_t)src_ch * sizeof(float));
            }

            in_used = got_in;
            out_got = need_out;
            if (out_got > s->resample_out_cap) out_got = s->resample_out_cap;
            lnv_audio_resampler_process_(s->resampler,
                                         s->resample_in_buf, &in_used,
                                         dst_f32 + (size_t)out_done * (size_t)src_ch, &out_got);
            if (flush) {
                s->rt_resampler_flushed += in_used;
            } else if (in_used > 0u) {
                rp += (uint64_t)in_used;
                lnv_atomic_store_u64(&s->read_pos, rp, LNV_ORDER_RELEASE);
                consumed += in_used;
            }
            out_done += out_got;
            guard_iters++;
            if (in_used == 0u && out_got == 0u) break;
        }
        produced = out_done;
    }

    s->rt_dev_frames += produced;
    *out_consumed_src = consumed;
    *out_reached_eos = eos;
    return produced;
}

/* Add one frame of a stream to a frame of its bus, with pan and channel conversion. */
static void lnv_rt_mix_frame_(const float *in, uint32_t src_ch, float *out, uint32_t dev_ch,
                              float gain, float pan_l, float pan_r)
{
    if (src_ch == 2u && dev_ch == 2u) {
        out[0] += in[0] * gain * pan_l;
        out[1] += in[1] * gain * pan_r;
    } else if (src_ch == 1u && dev_ch == 2u) {
        float m = in[0] * gain;
        out[0] += m * pan_l;
        out[1] += m * pan_r;
    } else if (src_ch == 2u && dev_ch == 1u) {
        out[0] += 0.5f * (in[0] * pan_l + in[1] * pan_r) * gain;
    } else {
        uint32_t min_ch = src_ch < dev_ch ? src_ch : dev_ch;
        uint32_t c;
        for (c = 0u; c < min_ch; c++) {
            out[c] += in[c] * gain;
        }
    }
}

/* Fade out what was left standing by the last cut, and add it to `last`, the stream's own last frame. */
static void lnv_rt_mix_cut_(LnvAudioStreamRt_ *s, float *bus_buf, uint32_t frames, uint32_t dev_ch,
                            float ramp_frames, const float *last)
{
    uint32_t f;
    uint32_t c;
    for (f = 0u; f < frames && s->rt_cut_fade > 0.0f; f++) {
        s->rt_cut_fade -= 1.0f / ramp_frames;
        if (s->rt_cut_fade < 0.0f) s->rt_cut_fade = 0.0f;
        for (c = 0u; c < dev_ch; c++) {
            bus_buf[(size_t)f * (size_t)dev_ch + (size_t)c] += s->rt_cut_out[c] * s->rt_cut_fade;
        }
    }
    for (c = 0u; c < dev_ch; c++) {
        s->rt_last_out[c] = last[c] + s->rt_cut_out[c] * s->rt_cut_fade;
    }
}

/* Compute downstream bus-chain inherent DSP latency (limiter / bus stretch) in device frames. */
static uint32_t lnv_rt_bus_chain_latency_frames_(const LnvAudioGraphSnapshot_ *snap, uint32_t start_bus_idx)
{
    uint32_t cur = start_bus_idx;
    uint32_t depth = 0u;
    uint32_t total_frames = 0u;

    while (cur != UINT32_MAX && cur < LNV_AUDIO_MAX_BUSES && depth < LNV_AUDIO_MAX_BUSES) {
        uint32_t di;
        for (di = 0u; di < snap->bus_dsp_counts[cur]; di++) {
            LnvAudioDspRt_ *dsp = snap->bus_dsps[cur][di];
            if (dsp == NULL || lnv_atomic_load_u32(&dsp->bypass, LNV_ORDER_ACQUIRE) != 0u) continue;
            if (dsp->kind == LNV_AUDIO_DSP_LIMITER && dsp->limiter != NULL) {
                total_frames += lnv_atomic_load_u32(&dsp->limiter->lookahead_frames, LNV_ORDER_RELAXED);
            }
#if defined(LNV_AUDIO_HAS_STRETCH)
            else if (dsp->kind == LNV_AUDIO_DSP_STRETCH && dsp->stretch != NULL) {
                LnvAudioStretchInst_ *inst = (LnvAudioStretchInst_ *)lnv_atomic_load_ptr(
                    &dsp->stretch->active_inst, LNV_ORDER_ACQUIRE);
                if (inst != NULL) {
                    total_frames += lnv_audio_stretch_inst_input_latency_(inst)
                                  + lnv_audio_stretch_inst_output_latency_(inst);
                }
            }
#endif
        }
        if (cur == 0u || snap->buses[cur] == NULL) break;
        cur = lnv_atomic_load_u32(&snap->buses[cur]->parent_index, LNV_ORDER_RELAXED);
        depth++;
    }
    return total_frames;
}

/* Device frames of sound that the DSPs of stream `i` hold back. Also finds its Stretch and the tempo (NULL and 1). */
static double lnv_rt_stream_held_(const LnvAudioGraphSnapshot_ *snap, uint32_t i, LnvAudioDspRt_ **out_stretch,
                                  float *out_tempo)
{
    double held = 0.0;
    uint32_t di;
    *out_stretch = NULL;
    *out_tempo = 1.0f;
    for (di = 0u; di < snap->stream_dsp_counts[i]; di++) {
        LnvAudioDspRt_ *dsp = snap->stream_dsps[i][di];
        if (dsp == NULL || lnv_atomic_load_u32(&dsp->bypass, LNV_ORDER_ACQUIRE) != 0u) continue;
        if (dsp->kind == LNV_AUDIO_DSP_LIMITER && dsp->limiter != NULL) {
            held += (double)lnv_atomic_load_u32(&dsp->limiter->lookahead_frames, LNV_ORDER_RELAXED);
        }
#if defined(LNV_AUDIO_HAS_STRETCH)
        else if (dsp->kind == LNV_AUDIO_DSP_STRETCH && dsp->stretch != NULL && *out_stretch == NULL
                 && snap->streams[i]->stretch_in_buf != NULL) {
            const LnvAudioStretchInst_ *inst = (const LnvAudioStretchInst_ *)lnv_atomic_load_ptr(
                &dsp->stretch->active_inst, LNV_ORDER_ACQUIRE);
            float tempo = lnv_audio_u32_to_f32_(lnv_atomic_load_u32(&dsp->stretch->tempo_bits, LNV_ORDER_ACQUIRE));
            if (tempo < 0.5f || tempo > 2.0f || !isfinite(tempo)) tempo = 1.0f;
            *out_stretch = dsp;
            *out_tempo = tempo;
            if (inst != NULL) {
                held += (double)lnv_audio_stretch_inst_input_latency_(inst) / (double)tempo
                      + (double)lnv_audio_stretch_inst_output_latency_(inst);
            }
        }
#endif
    }
    return held;
}

/* ==== One Stream After Another (RFC-0036 §4) ================================================= */

static uint32_t lnv_rt_overlap_frames_(double ns, uint32_t device_rate)
{
    return (uint32_t)(ns * (double)device_rate / 1e9 + 0.5);
}

/* Multiply the next `frames` by one side of the overlap. The middle of each frame counts, so that the two sides add up
 * to 1, or their squares do. The place is worked out once per block and turned on from frame to frame. */
static void lnv_rt_follow_fade_(LnvAudioFollowFade_ *fade, bool out, float *pcm, uint32_t channels, uint32_t frames,
                                uint32_t device_rate)
{
    uint32_t left = lnv_rt_overlap_frames_(fade->len_ns - fade->pos_ns, device_rate);
    uint32_t n = frames < left ? frames : left;
    double step = 1e9 / (double)device_rate / fade->len_ns;
    double v = fade->pos_ns / fade->len_ns + 0.5 * step;
    double w = 0.0;
    double turn_c = 1.0;
    double turn_s = 0.0;
    bool power = fade->curve == LNV_AUDIO_FADE_EQUAL_POWER;
    uint32_t f;
    uint32_t c;

    if (out) {
        v = 1.0 - v;
        step = -step;
    }
    if (power) {
        const double quarter = 1.57079632679489661923;
        w = cos(v * quarter);
        v = sin(v * quarter);
        turn_c = cos(step * quarter);
        turn_s = sin(step * quarter);
        step = 0.0;
    }
    for (f = 0u; f < n; f++) {
        double was = v;
        for (c = 0u; c < channels; c++) pcm[(size_t)f * (size_t)channels + (size_t)c] *= (float)v;
        v = v * turn_c + w * turn_s + step;
        w = w * turn_c - was * turn_s;
    }
    fade->pos_ns += (double)n * 1e9 / (double)device_rate;
    if (n == left) fade->len_ns = 0.0;
}

/* In how many frames `need` device frames of content have come out of the DSPs, which hold `held` back. */
static uint32_t lnv_rt_frames_until_(const LnvAudioStreamRt_ *s, uint64_t need, double held, float tempo, double dry)
{
    double at = ((double)(int64_t)(need - s->rt_dev_frames) - s->stretch_in_accum) / (double)tempo + held
              - s->rt_tail_frames - dry;
    at = ceil(at - 1e-6);
    return at <= 0.0 ? 0u : at < 4e9 ? (uint32_t)at : UINT32_MAX;
}

/* The frame, from here on, at which the stream that waits for `s` begins, UINT32_MAX = unknown or far away.
 * `*out_need` device frames must have come out of the ring and the resampler of `s` for that to be true. */
static uint32_t lnv_rt_follow_at_(const LnvAudioStreamRt_ *s, uint64_t frame, uint32_t device_rate, double held,
                                  float tempo, uint64_t *out_need)
{
    uint64_t eos = s->rt_eos_pos;
    if (eos < frame) frame = eos;
    *out_need = UINT64_MAX;
    if (frame == UINT64_MAX) return UINT32_MAX;
    frame = frame > s->rt_dev_base ? frame - s->rt_dev_base : 0u;
    if (frame > ((uint64_t)1u << 40)) return UINT32_MAX;
    /* The first device frame that is not before it. */
    *out_need = (frame * device_rate + s->source_spec.sample_rate - 1u) / s->source_spec.sample_rate;
    return lnv_rt_frames_until_(s, *out_need, held, tempo, s->rt_follow_dry_frames);
}

/* Shift a stream-output seam frame by the difference in downstream bus DSP latency between `prev` and `next`
 * so both streams meet at the exact same frame on the master bus (KI-2005). */
static uint32_t lnv_rt_bus_shift_at_(const LnvAudioGraphSnapshot_ *snap, uint32_t prev_bus,
                                     const LnvAudioStreamRt_ *next, uint32_t raw_at)
{
    uint32_t next_bus;
    uint32_t prev_lat;
    uint32_t next_lat;
    int64_t shifted;
    if (raw_at == UINT32_MAX) return UINT32_MAX;
    next_bus = lnv_atomic_load_u32(&next->bus_index, LNV_ORDER_RELAXED);
    if (prev_bus == next_bus) return raw_at;
    prev_lat = lnv_rt_bus_chain_latency_frames_(snap, prev_bus);
    next_lat = lnv_rt_bus_chain_latency_frames_(snap, next_bus);
    shifted = (int64_t)raw_at + (int64_t)prev_lat - (int64_t)next_lat;
    if (shifted <= 0) return 0u;
    return shifted < (int64_t)UINT32_MAX ? (uint32_t)shifted : UINT32_MAX;
}

static uint32_t lnv_rt_seam_rel_at_(const LnvAudioGraphSnapshot_ *snap, uint32_t prev_bus,
                                    const LnvAudioStreamRt_ *next, uint64_t seam_dev,
                                    uint64_t device_frame_start)
{
    uint32_t next_bus = lnv_atomic_load_u32(&next->bus_index, LNV_ORDER_RELAXED);
    int64_t bus_diff = (prev_bus == next_bus) ? 0
                     : (int64_t)lnv_rt_bus_chain_latency_frames_(snap, prev_bus)
                     - (int64_t)lnv_rt_bus_chain_latency_frames_(snap, next_bus);
    int64_t rel = (int64_t)seam_dev - (int64_t)device_frame_start + bus_diff;
    if (rel <= 0) return 0u;
    return rel < (int64_t)UINT32_MAX ? (uint32_t)rel : UINT32_MAX;
}

/* ==== One Block of One Stream ================================================================ */

static void lnv_rt_render_stream_(LnvAudioOutput *output, const LnvAudioGraphSnapshot_ *snap, uint32_t index,
                                  uint32_t chunk_frames, uint64_t device_frame_start, float ramp_frames)
{
    LnvAudioStreamRt_ *s = snap->streams[index];
    LnvAudioStreamRt_ *next = NULL; /* the stream that waits for this one */
    LnvAudioDspRt_ *stretch_dsp = NULL;
    uint32_t dev_ch = output->chain_info.device_spec.channels;
    uint32_t dev_rate = output->chain_info.device_spec.sample_rate;
    uint32_t sb = lnv_atomic_load_u32(&s->bus_index, LNV_ORDER_RELAXED);
    float *bus_buf = (sb < LNV_AUDIO_MAX_BUSES) ? output->bus_scratch[sb] : NULL;
    float *src_f32 = output->stream_scratch;
    uint32_t src_ch = s->source_spec.channels;
    /* It renders `frames` frames from `begin` on: the whole block, unless it begins or ends in the middle of it after
     * or before another stream. The first `mute` of them are not heard. */
    uint32_t begin = 0u;
    uint32_t idle = 0u; /* where it would begin, when that is in a later block */
    uint32_t frames = chunk_frames;
    uint32_t full; /* all from `begin` to the end of the block */
    uint32_t mute = 0u;
    uint32_t next_at = UINT32_MAX;  /* these two count from `begin` */
    uint32_t fade_end = UINT32_MAX; /* here the fade out is over */
    uint32_t fade_from = 0u;
    uint64_t need = 0u;
    bool fading;
    uint32_t produced = 0u;
    uint32_t content_frames = 0u; /* frames of this block that may have content in them */
    float last_frame[LNV_AUDIO_MAX_CHANNELS] = { 0.0f };
    uint32_t consumed_src_frames = 0u;
    bool reached_eos = false;
    bool ended;
    bool active = s->rt_state == LNV_AUDIO_STREAM_PLAYING || s->rt_state == LNV_AUDIO_STREAM_DRAINING;
    double heard_ns = s->rt_audible_ns; /* the content that is heard at frame `begin`, and how fast it goes on */
    float heard_rate = 0.0f;
    double start_content_ns = s->rt_content_ns_exact;
    float tempo = 1.0f;
    float rate = 1.0f;          /* content per device time while there is content */
    float eff_rate = 0.0f;
    double extra_dsp_lat_ns;
    double silent_frames = 0.0; /* device frames of this block that the ring had no content for */
    double held_frames = 0.0;   /* device frames of sound that the stream DSPs hold back */
    uint32_t di;
    uint32_t f;
    float g_cur;
    float g_step;
    float pan_l = 1.0f;
    float pan_r = 1.0f;

    /* Snapshot eos_write_pos once per block so follow_at and pull share one consistent EOS view (KI-1246). */
    s->rt_eos_pos = lnv_atomic_load_u64(&s->eos_write_pos, LNV_ORDER_ACQUIRE);

    if (active || s->rt_follow_prev != 0u) held_frames = lnv_rt_stream_held_(snap, index, &stretch_dsp, &tempo);

    if (s->rt_follow_prev != 0u) {
        uint32_t at = s->rt_follow_at;
        s->rt_follow_at = UINT32_MAX; /* to be told anew in every block */
        if (lnv_rt_find_stream_(snap, s->rt_follow_prev) == NULL) {
            lnv_rt_unfollow_(s);
        } else if (at != UINT32_MAX) {
            /* What its DSPs hold back goes in before, and they give out silence for as long. It can be ahead of that: the
             * stream before ran dry, or the tempo changed. Match lnv_rt_follow_at_'s dry-frame subtraction so
             * mute <= lead <= next_at <= frames still holds when this stream underran while pre-feeding. */
            uint32_t lead = lnv_rt_frames_until_(s, 0u, held_frames, tempo, s->rt_follow_dry_frames);
            begin = at > lead ? at - lead : 0u;
            /* A seam between two blocks belongs to the first: once the stream before has ended, this one has begun. */
            if (at <= chunk_frames) {
                lnv_rt_unfollow_(s);
                s->rt_follow_in.pos_ns = 0.0;
                s->rt_follow_in.len_ns = (double)s->rt_follow_overlap_ns;
                s->rt_follow_in.curve = s->rt_follow_curve;
                /* Nothing was heard of it before, so there is no step to smooth. */
                s->rt_gain_current = s->rt_muted ? 0.0f : s->rt_gain_target;
                s->rt_fade_in = 1.0f;
                if (!s->rt_follow_hold) s->rt_state = LNV_AUDIO_STREAM_PLAYING;
            }
            /* With no frame at all when it begins at the very end: it may end there as well, for the one after it. */
            if ((begin < chunk_frames || at == chunk_frames) && !s->rt_follow_hold) {
                active = true;
                frames = chunk_frames - begin;
                mute = (at < chunk_frames ? at : chunk_frames) - begin;
            } else {
                idle = s->rt_follow_hold ? 0u : begin;
                begin = 0u;
            }
        }
    }

    if (s->rt_follow_next != 0u) {
        next = lnv_rt_find_stream_(snap, s->rt_follow_next);
        if (next != NULL && next->rt_follow_prev != s->handle_id) next = NULL;
        if (next == NULL) s->rt_follow_next = 0u;
        else next->rt_follow_at = UINT32_MAX;
        if (next != NULL && s->rt_state == LNV_AUDIO_STREAM_ENDED) {
            next->rt_follow_at = s->rt_follow_seam_set
                               ? lnv_rt_seam_rel_at_(snap, sb, next, s->rt_follow_seam_dev, device_frame_start)
                               : 0u;
            s->rt_follow_over = true;
        }
    }

    if (!active) {
        /* It waits, and nothing of it is due in this block. But the one after it may have to be fed already, if that
         * one holds back more than this one lasts. It never begins here: `at` > the block, and this one comes first. */
        if (next != NULL && idle > 0u) {
            next_at = lnv_rt_follow_at_(s, next->rt_follow_frame, dev_rate, held_frames, tempo, &need);
            if (next_at < UINT32_MAX - idle) {
                next->rt_follow_at = lnv_rt_bus_shift_at_(snap, sb, next, idle + next_at);
            }
        }
        goto done;
    }
    full = frames;

    if (s->rt_eos_pos != UINT64_MAX && s->rt_state == LNV_AUDIO_STREAM_PLAYING) {
        s->rt_state = LNV_AUDIO_STREAM_DRAINING;
    }

    fading = s->rt_follow_out.len_ns > 0.0;
    if (fading) fade_end = lnv_rt_overlap_frames_(s->rt_follow_out.len_ns - s->rt_follow_out.pos_ns, dev_rate);
    if (next != NULL || s->rt_follow_stopping) {
        uint64_t target_frame = next != NULL ? next->rt_follow_frame : s->rt_follow_stop_frame;
        int64_t target_overlap = next != NULL ? next->rt_follow_overlap_ns : s->rt_follow_stop_overlap_ns;
        next_at = lnv_rt_follow_at_(s, target_frame, dev_rate, held_frames, tempo, &need);
        if (next_at >= fade_end) {
            next_at = fade_end; /* it ends before it comes to that frame */
            need = 0u;
        }
        if (next_at <= frames && !fading) {
            fade_end = next_at + lnv_rt_overlap_frames_((double)target_overlap, dev_rate);
        }
    }
    if (fade_end < frames) frames = fade_end;

    if (output->offline_after_follow_at_hook != NULL) {
        output->offline_after_follow_at_hook(output, s->handle_id, output->offline_hook_user);
    }

    /* `next_at` supposes that the ring has the content up to there. If it runs dry before, `next` has to wait, at most
     * until this stream has faded out, and this one goes on to the end of the block: its ramps, its fade in and its DSPs
     * do not stop for the silence. */
    if (frames > 0u) {
        /* Pull the content; an active Stretch takes `tempo` as much of it. */
#if defined(LNV_AUDIO_HAS_STRETCH)
        if (stretch_dsp != NULL) {
            LnvAudioStretchState_ *st = stretch_dsp->stretch;
            LnvAudioStretchInst_ *inst = (LnvAudioStretchInst_ *)lnv_atomic_load_ptr(
                &st->active_inst, LNV_ORDER_ACQUIRE);
            float pitch = lnv_audio_u32_to_f32_(lnv_atomic_load_u32(&st->pitch_bits, LNV_ORDER_ACQUIRE));
            uint32_t rgen = lnv_atomic_load_u32(&st->reset_req_gen, LNV_ORDER_ACQUIRE);
            double exact_in;
            uint32_t want_in;
            uint32_t got_in;

            if (pitch < -12.0f || pitch > 12.0f || !isfinite(pitch)) pitch = 0.0f;

            if (inst != NULL) {
                if (inst != st->rt_last_inst) {
                    st->rt_last_inst = inst;
                    st->rt_last_pitch = pitch;
                    lnv_audio_stretch_inst_set_pitch_rt_(inst, pitch);
                } else if (pitch != st->rt_last_pitch) {
                    st->rt_last_pitch = pitch;
                    lnv_audio_stretch_inst_set_pitch_rt_(inst, pitch);
                }
                if (rgen != st->rt_seen_reset_gen) {
                    st->rt_seen_reset_gen = rgen;
                    lnv_audio_stretch_inst_reset_rt_(inst);
                }
            }

            exact_in = (double)frames * (double)tempo + s->stretch_in_accum;
            want_in = (uint32_t)floor(exact_in);
            if (want_in > s->stretch_in_cap) want_in = s->stretch_in_cap;

            got_in = lnv_rt_pull_stream_dev_rate_(s, dev_rate, s->stretch_in_buf, want_in,
                                                  &consumed_src_frames, &reached_eos);
            if (next_at <= full && s->rt_dev_frames < need) {
                if (!fading) {
                    frames = full;
                    fade_end = UINT32_MAX;
                    exact_in = (double)frames * (double)tempo + s->stretch_in_accum;
                    want_in = (uint32_t)floor(exact_in);
                    if (want_in > s->stretch_in_cap) want_in = s->stretch_in_cap;
                }
                next_at = fade_end;
            }
            s->stretch_in_accum = exact_in - (double)want_in;
            if (got_in < want_in) {
                memset(s->stretch_in_buf + (size_t)got_in * (size_t)src_ch, 0,
                       (size_t)(want_in - got_in) * (size_t)src_ch * sizeof(float));
            }
            rate = tempo;
            silent_frames = (double)(want_in - got_in) / (double)tempo;

            if (inst != NULL) {
                lnv_audio_stretch_inst_process_rt_(inst, s->stretch_in_buf, want_in, src_f32, frames);
            } else {
                memset(src_f32, 0, (size_t)frames * (size_t)src_ch * sizeof(float));
            }

            produced = frames;
            s->rt_frames_played += (uint64_t)consumed_src_frames;
            if (got_in > 0u) {
                content_frames = frames;
                s->rt_content_ns_exact += ((double)got_in * 1e9) / (double)dev_rate;
                eff_rate = (want_in > 0u) ? (tempo * ((float)got_in / (float)want_in)) : tempo;
            } else {
                eff_rate = 0.0f;
            }
        } else
#endif
        {
            produced = lnv_rt_pull_stream_dev_rate_(s, dev_rate, src_f32, frames,
                                                    &consumed_src_frames, &reached_eos);
            if (next_at <= full && s->rt_dev_frames < need) {
                if (!fading) {
                    frames = full;
                    fade_end = UINT32_MAX;
                }
                next_at = fade_end;
            }
            if (produced < frames) {
                memset(src_f32 + (size_t)produced * (size_t)src_ch, 0,
                       (size_t)(frames - produced) * (size_t)src_ch * sizeof(float));
            }
            if (s->rt_sim_rate > 0.0f) rate = s->rt_sim_rate;
            silent_frames = (double)(frames - produced);
            content_frames = produced;

            if (produced > 0u) {
                s->rt_frames_played += (uint64_t)consumed_src_frames;
                if (s->resampler == NULL) {
                    s->rt_content_ns_exact += ((double)produced * 1e9 * (double)rate) / (double)s->source_spec.sample_rate;
                } else {
                    s->rt_content_ns_exact += ((double)produced * 1e9 * (double)rate) / (double)dev_rate;
                }
                eff_rate = (produced == frames) ? rate : (rate * ((float)produced / (float)frames));
            }
        }

        /* Run stream-attached in-place DSPs (EQ, Limiter) in creation order. */
        for (di = 0u; di < snap->stream_dsp_counts[index]; di++) {
            LnvAudioDspRt_ *dsp = snap->stream_dsps[index][di];
            if (dsp == NULL || lnv_atomic_load_u32(&dsp->bypass, LNV_ORDER_ACQUIRE) != 0u) continue;
            if (dsp->kind == LNV_AUDIO_DSP_EQ && dsp->eq != NULL) {
                lnv_audio_eq_process_rt_(dsp->eq, src_f32, frames);
            } else if (dsp->kind == LNV_AUDIO_DSP_LIMITER && dsp->limiter != NULL) {
                lnv_audio_limiter_process_rt_(dsp->limiter, src_f32, frames);
            }
        }
    }
    /* Stretch latency on the source-content timeline is inputLatency + outputLatency * tempo, the same thing. */
    extra_dsp_lat_ns = (held_frames * (double)rate * 1e9) / (double)dev_rate;

    if (next != NULL || s->rt_follow_stopping) {
        int64_t target_overlap = next != NULL ? next->rt_follow_overlap_ns : s->rt_follow_stop_overlap_ns;
        LnvAudioFadeCurve target_curve = next != NULL ? next->rt_follow_curve : s->rt_follow_stop_curve;
        if (next != NULL) {
            if (s->rt_follow_seam_set) {
                next->rt_follow_at = lnv_rt_seam_rel_at_(snap, sb, next, s->rt_follow_seam_dev, device_frame_start);
            } else if (next_at == UINT32_MAX) {
                next->rt_follow_at = UINT32_MAX;
            } else {
                /* If that is in a later block, its DSPs or slower bus may have to start now all the same. */
                next->rt_follow_at = lnv_rt_bus_shift_at_(snap, sb, next, begin + next_at);
                if (next->rt_follow_at <= chunk_frames && next_at > full) {
                    /* Follower starts early on a slower bus and unfollows on this block; remember prev's cutoff. */
                    s->rt_follow_stopping = true;
                    s->rt_follow_stop_frame = next->rt_follow_frame;
                    s->rt_follow_stop_overlap_ns = next->rt_follow_overlap_ns;
                    s->rt_follow_stop_curve = next->rt_follow_curve;
                }
            }
        }
        if (next_at <= full && !fading) {
            if (!s->rt_follow_seam_set) {
                s->rt_follow_seam_dev = device_frame_start + (uint64_t)begin + (uint64_t)next_at;
                s->rt_follow_seam_set = true;
            }
            s->rt_follow_stopping = false;
            s->rt_follow_out.pos_ns = 0.0;
            s->rt_follow_out.len_ns = (double)target_overlap;
            s->rt_follow_out.curve = target_curve;
            fade_from = next_at;
        }
    }
    ended = fade_end <= full;
    /* No frame comes out before the first one: `mute` <= `lead` <= `next_at`. */
    LNV_ASSERT(mute <= frames && fade_from <= frames && begin + frames <= chunk_frames);

    if (mute > 0u) memset(src_f32, 0, (size_t)mute * (size_t)src_ch * sizeof(float));
    if (s->rt_follow_in.len_ns > 0.0) {
        lnv_rt_follow_fade_(&s->rt_follow_in, false, src_f32 + (size_t)mute * (size_t)src_ch, src_ch, frames - mute, dev_rate);
    }
    if (s->rt_follow_out.len_ns > 0.0) {
        lnv_rt_follow_fade_(&s->rt_follow_out, true, src_f32 + (size_t)fade_from * (size_t)src_ch, src_ch, frames - fade_from,
                            dev_rate);
    }

    /* 5 ms linear gain ramp & stereo pan. */
    g_cur = s->rt_gain_current;
    if (s->rt_muted) {
        g_step = (0.0f - g_cur) / ramp_frames;
    } else {
        g_step = (s->rt_gain_target - g_cur) / ramp_frames;
    }
    if (s->rt_pan > 0.0f) {
        pan_l = 1.0f - s->rt_pan;
        pan_r = 1.0f;
    } else if (s->rt_pan < 0.0f) {
        pan_l = 1.0f;
        pan_r = 1.0f + s->rt_pan;
    }

    if (bus_buf != NULL) {
        float *row = bus_buf + (size_t)begin * (size_t)dev_ch;
        float target_g = s->rt_muted ? 0.0f : s->rt_gain_target;
        float fade = 0.0f;
        if (s->rt_dsps_empty && content_frames > 0u) {
            s->rt_dsps_empty = false;
            if (s->rt_fade_in < 1.0f) {
                /* Resampler uses skip_zeros so output is already aligned; only wait for stream DSP latency (KI-2004). */
                s->rt_fade_in = -(float)held_frames / ramp_frames;
            }
        }
        for (f = 0u; f < frames; f++) {
            if (g_step > 0.0f) {
                g_cur += g_step;
                if (g_cur > target_g) g_cur = target_g;
            } else if (g_step < 0.0f) {
                g_cur += g_step;
                if (g_cur < target_g) g_cur = target_g;
            }

            /* The data after a seek may come some blocks later: the fade waits for it. After the end the DSPs
             * still give out what they hold. */
            if (s->rt_fade_in < 1.0f && (f < content_frames || reached_eos)) {
                s->rt_fade_in += 1.0f / ramp_frames;
                if (s->rt_fade_in > 1.0f) s->rt_fade_in = 1.0f;
            }
            fade = s->rt_fade_in > 0.0f ? s->rt_fade_in : 0.0f;
            lnv_rt_mix_frame_(src_f32 + (size_t)f * (size_t)src_ch, src_ch,
                              row + (size_t)f * (size_t)dev_ch, dev_ch,
                              g_cur * fade, pan_l, pan_r);
        }
        if (frames == full && frames > 0u && !ended) {
            lnv_rt_mix_frame_(src_f32 + (size_t)(frames - 1u) * (size_t)src_ch, src_ch,
                              last_frame, dev_ch, g_cur * fade, pan_l, pan_r);
        }
        s->rt_gain_current = g_cur;
    }

    /* Subtract stream DSP + downstream bus DSP latency from audible content_ns (resampler skip_zeros is already aligned, KI-2004). */
    {
        double total_lat_ns = extra_dsp_lat_ns;
        /* The silence after the end moves the clock on as if it were content. */
        double tail_ns = (s->rt_tail_frames * 1e9 * (double)rate) / (double)dev_rate;
        uint32_t bus_lat_frames = lnv_rt_bus_chain_latency_frames_(snap, sb);
        if (bus_lat_frames > 0u) {
            total_lat_ns += ((double)bus_lat_frames * 1e9 * (double)rate) / (double)dev_rate;
        }
        if (consumed_src_frames > 0u || s->rt_eos_pos != UINT64_MAX) {
            s->rt_seek_wait = false;
        }
        if (reached_eos) {
            /* The end is heard once enough silence has gone in to push out what the DSPs held. */
            s->rt_tail_frames += silent_frames;
            if (s->rt_tail_frames >= held_frames) lnv_rt_end_stream_(output, s);
        } else if (silent_frames > 0.0) {
            /* Underrun silence pushed into stream DSPs after the seam frame moves that seam closer to output (KI-2005). */
            if (held_frames > 0.0 && !fading && (next != NULL || s->rt_follow_stopping)
                && need != UINT64_MAX && s->rt_dev_frames >= need) {
                s->rt_follow_dry_frames += silent_frames;
            }
            if (!s->rt_seek_wait) lnv_rt_count_underrun_(output, s);
        }
        if (ended) {
            /* What the DSPs still hold is not heard any more. */
            double behind_ns = extra_dsp_lat_ns - (s->rt_tail_frames * 1e9 * (double)rate) / (double)dev_rate;
            if (behind_ns > 0.0) s->rt_content_ns_exact -= behind_ns;
            if (s->rt_content_ns_exact < s->rt_audible_ns) s->rt_content_ns_exact = s->rt_audible_ns;
            lnv_rt_end_stream_(output, s);
        }
        if (s->rt_state == LNV_AUDIO_STREAM_ENDED) {
            if (next != NULL || ended || s->rt_follow_out.len_ns > 0.0) {
                s->rt_follow_over = true;
                memset(last_frame, 0, sizeof(last_frame)); /* a stop has nothing left to fade out */
            }
            if (!s->rt_follow_seam_set) {
                s->rt_follow_seam_dev = device_frame_start + (uint64_t)(next_at <= full ? begin + next_at : chunk_frames);
                s->rt_follow_seam_set = true;
            }
            if (next != NULL) {
                uint32_t end_at = lnv_rt_seam_rel_at_(snap, sb, next, s->rt_follow_seam_dev, device_frame_start);
                if (next->rt_follow_at > end_at) next->rt_follow_at = end_at;
            }
        }
        heard_ns = start_content_ns + tail_ns - total_lat_ns;
        heard_rate = reached_eos ? rate : eff_rate;
    }

done:
    lnv_rt_publish_audible_block_(s, device_frame_start + begin, frames > 0u ? frames : 1u, dev_rate, heard_ns, heard_rate);
    if (s->rt_state == LNV_AUDIO_STREAM_ENDED) s->rt_audible_ns = s->rt_content_ns_exact;
    if (bus_buf != NULL) lnv_rt_mix_cut_(s, bus_buf, chunk_frames, dev_ch, ramp_frames, last_frame);
}

/* The streams of `waiting` (bits of snap->streams), each after the one it waits for, whose own word on that is taken
 * and not the hint of the other side. All of them come up once, unless they wait for each other in a ring, which the
 * owner refuses: those stay silent. */
static void lnv_rt_render_waiting_(LnvAudioOutput *output, const LnvAudioGraphSnapshot_ *snap, uint64_t waiting,
                                   uint32_t chunk_frames, uint64_t device_frame_start, float ramp_frames)
{
    uint8_t order[LNV_AUDIO_MAX_STREAMS];
    uint8_t first[LNV_AUDIO_MAX_STREAMS] = { 0u }; /* what waits for a stream: index + 1, */
    uint8_t other[LNV_AUDIO_MAX_STREAMS];          /* and what waits for the same one */
    uint32_t count = 0u;
    uint32_t i;
    uint32_t k;
    for (i = 0u; i < snap->stream_count; i++) {
        if (((waiting >> i) & 1u) == 0u) continue;
        for (k = 0u; k < snap->stream_count; k++) {
            if (snap->streams[k] != NULL && snap->streams[k]->handle_id == snap->streams[i]->rt_follow_prev) break;
        }
        if (k < snap->stream_count && ((waiting >> k) & 1u) != 0u) {
            other[i] = first[k];
            first[k] = (uint8_t)(i + 1u);
        } else {
            order[count++] = (uint8_t)i;
        }
    }
    for (i = 0u; i < count; i++) {
        lnv_rt_render_stream_(output, snap, order[i], chunk_frames, device_frame_start, ramp_frames);
        for (k = first[order[i]]; k != 0u; k = other[k - 1u]) order[count++] = (uint8_t)(k - 1u);
    }
}

static void lnv_rt_render_mixed_chunk_(LnvAudioOutput *output,
                                       const LnvAudioGraphSnapshot_ *snap,
                                       unsigned char *dst_bytes,
                                       uint32_t chunk_frames,
                                       uint64_t device_frame_start)
{
    LnvAudioSpec dev = output->chain_info.device_spec;
    uint32_t dev_ch = dev.channels;
    uint32_t dev_samples = chunk_frames * dev_ch;
    float ramp_frames = (float)dev.sample_rate * (LNV_AUDIO_GAIN_RAMP_MS * 0.001f);
    uint64_t waiting = 0u; /* bits of snap->streams */
    LNV_STATIC_ASSERT(LNV_AUDIO_MAX_STREAMS <= 64u, "one bit for each stream");
    uint32_t i;

    if (ramp_frames < 1.0f) ramp_frames = 1.0f;

    /* 1. Zero active bus scratch buffers. */
    for (i = 0u; i < snap->bus_count; i++) {
        uint32_t bidx = snap->bus_order[i];
        if (output->bus_scratch[bidx] != NULL) {
            memset(output->bus_scratch[bidx], 0, (size_t)dev_samples * sizeof(float));
        }
    }

    /* 2. Render every stream into its bus. One that waits for another comes after it, because that one says at which
     * frame it begins, and because a stream shorter than this block may have a follower of its own. */
    for (i = 0u; i < snap->stream_count; i++) {
        if (snap->streams[i] == NULL) continue;
        if (snap->streams[i]->rt_follow_prev != 0u) waiting |= (uint64_t)1u << i;
        else lnv_rt_render_stream_(output, snap, i, chunk_frames, device_frame_start, ramp_frames);
    }
    if (waiting != 0u) lnv_rt_render_waiting_(output, snap, waiting, chunk_frames, device_frame_start, ramp_frames);

    /* 3. Process buses in topological child -> parent order (master bus 0 is always last). */
    for (i = 0u; i < snap->bus_count; i++) {
        uint32_t bidx = snap->bus_order[i];
        LnvAudioBusRt_ *b = snap->buses[bidx];
        float *buf = output->bus_scratch[bidx];
        uint32_t f;
        uint32_t c;
        uint32_t di;
        uint32_t ti;
        float g_cur;
        float target_g;
        float g_step;

        if (b == NULL || buf == NULL) continue;
        g_cur = b->gain_current;
        target_g = b->muted ? 0.0f : b->gain_target;
        g_step = (target_g - g_cur) / ramp_frames;

        if (g_cur != 1.0f || target_g != 1.0f) {
            for (f = 0u; f < chunk_frames; f++) {
                float *row = buf + (size_t)f * (size_t)dev_ch;
                if (g_step > 0.0f) {
                    g_cur += g_step;
                    if (g_cur > target_g) g_cur = target_g;
                } else if (g_step < 0.0f) {
                    g_cur += g_step;
                    if (g_cur < target_g) g_cur = target_g;
                }
                for (c = 0u; c < dev_ch; c++) {
                    row[c] *= g_cur;
                }
            }
            b->gain_current = g_cur;
        }

        /* Run bus-attached DSP chain in creation order (EQ, Limiter, or pitch-only Stretch). */
        for (di = 0u; di < snap->bus_dsp_counts[bidx]; di++) {
            LnvAudioDspRt_ *dsp = snap->bus_dsps[bidx][di];
            if (dsp == NULL || lnv_atomic_load_u32(&dsp->bypass, LNV_ORDER_ACQUIRE) != 0u) continue;
            if (dsp->kind == LNV_AUDIO_DSP_EQ && dsp->eq != NULL) {
                lnv_audio_eq_process_rt_(dsp->eq, buf, chunk_frames);
            } else if (dsp->kind == LNV_AUDIO_DSP_LIMITER && dsp->limiter != NULL) {
                lnv_audio_limiter_process_rt_(dsp->limiter, buf, chunk_frames);
            }
#if defined(LNV_AUDIO_HAS_STRETCH)
            else if (dsp->kind == LNV_AUDIO_DSP_STRETCH && dsp->stretch != NULL && output->stream_scratch != NULL) {
                LnvAudioStretchState_ *st = dsp->stretch;
                LnvAudioStretchInst_ *inst = (LnvAudioStretchInst_ *)lnv_atomic_load_ptr(
                    &st->active_inst, LNV_ORDER_ACQUIRE);
                float pitch = lnv_audio_u32_to_f32_(lnv_atomic_load_u32(&st->pitch_bits, LNV_ORDER_ACQUIRE));
                uint32_t rgen = lnv_atomic_load_u32(&st->reset_req_gen, LNV_ORDER_ACQUIRE);
                if (pitch < -12.0f || pitch > 12.0f || !isfinite(pitch)) pitch = 0.0f;
                if (inst != NULL) {
                    if (inst != st->rt_last_inst || pitch != st->rt_last_pitch) {
                        st->rt_last_inst = inst;
                        st->rt_last_pitch = pitch;
                        lnv_audio_stretch_inst_set_pitch_rt_(inst, pitch);
                    }
                    if (rgen != st->rt_seen_reset_gen) {
                        st->rt_seen_reset_gen = rgen;
                        lnv_audio_stretch_inst_reset_rt_(inst);
                    }
                    lnv_audio_stretch_inst_process_rt_(inst, buf, chunk_frames, output->stream_scratch, chunk_frames);
                    memcpy(buf, output->stream_scratch, (size_t)dev_samples * sizeof(float));
                }
            }
#endif
        }

        /* Feed any taps attached to this bus. */
        for (ti = 0u; ti < snap->tap_count; ti++) {
            LnvAudioTapRt_ *tap = snap->taps[ti];
            if (tap != NULL && tap->bus_index == bidx) {
                lnv_rt_feed_tap_(tap, buf, chunk_frames, dev_ch);
            }
        }

        /* Sum into parent bus if not master. */
        {
            uint32_t pidx = lnv_atomic_load_u32(&b->parent_index, LNV_ORDER_RELAXED);
            if (pidx != UINT32_MAX && pidx < LNV_AUDIO_MAX_BUSES) {
                float *pbuf = output->bus_scratch[pidx];
                if (pbuf != NULL) {
                    for (f = 0u; f < dev_samples; f++) {
                        pbuf[f] += buf[f];
                    }
                }
            }
        }
    }

    /* 4. Convert master bus (bus 0) into final device PCM format. */
    if (output->bus_scratch[0] != NULL) {
        lnv_f32_to_pcm_(dev.format, output->bus_scratch[0], dst_bytes, dev_samples);
    } else {
        memset(dst_bytes, 0, (size_t)chunk_frames * (size_t)lnv_audio_format_bytes_(dev.format) * (size_t)dev_ch);
    }
}

bool lnv_audio_command_(LnvAudioOutput *output, const LnvAudioCmd_ *cmd)
{
    if (!lnv_spsc_ring_push(&output->cmd_ring, cmd)) return false;
    if (output->asleep) lnv_audio_do_commands_(output);
    return true;
}

void lnv_audio_do_commands_(LnvAudioOutput *output)
{
    const LnvAudioGraphSnapshot_ *snap = (const LnvAudioGraphSnapshot_ *)lnv_atomic_load_ptr(&output->active_graph, LNV_ORDER_ACQUIRE);
    uint32_t i;
    if (snap == NULL) return;                  /* a new one is on its way; they wait for it */
    lnv_rt_drain_commands_(output, snap, lnv_spsc_ring_count(&output->cmd_ring));
    for (i = 0u; i < snap->stream_count; i++) {
        if (snap->streams[i] != NULL) lnv_rt_publish_stream_state_(snap->streams[i], 0.0f, snap->streams[i]->rt_generation);
    }
}

/* ==== Top-Level RT Entry Point =============================================================== */

void lnv_audio_rt_render_(LnvAudioOutput *output,
                          void *out_pcm,
                          uint32_t frame_count,
                          int64_t callback_host_ns,
                          int64_t device_latency_ns)
{
    const LnvAudioGraphSnapshot_ *snap;
    LnvAudioSpec dev;
    uint32_t dev_frame_bytes;
    uint32_t offset = 0u;
    uint64_t cseq;
    size_t cmd_count;

    if (output == NULL || out_pcm == NULL || frame_count == 0u) return;

    lnv_audio_rt_thread_enter_();

    /* Counted before the graph is read: the streams of these commands are in it. One that is sent in between, for a
     * stream made in between, would find none and be lost; it waits for the next block. */
    cmd_count = lnv_spsc_ring_count(&output->cmd_ring);
    snap = (const LnvAudioGraphSnapshot_ *)lnv_atomic_load_ptr(&output->active_graph, LNV_ORDER_ACQUIRE);
    dev = output->chain_info.device_spec;
    dev_frame_bytes = lnv_audio_format_bytes_(dev.format) * dev.channels;

    /* RT scratch buffers hold at most LNV_AUDIO_MAX_CHANNELS interleaved channels; output silence rather
       than overrun them if a backend ever negotiated more. */
    if (snap == NULL || dev_frame_bytes == 0u || dev.channels > LNV_AUDIO_MAX_CHANNELS) {
        if (dev_frame_bytes > 0u) {
            memset(out_pcm, 0, (size_t)frame_count * (size_t)dev_frame_bytes);
        }
        lnv_audio_rt_thread_leave_();
        return;
    }

    lnv_rt_drain_commands_(output, snap, cmd_count);

    while (offset < frame_count) {
        uint32_t chunk = frame_count - offset;
        unsigned char *chunk_dst;
        uint64_t dev_frame_start = output->rt_total_device_frames;

        if (chunk > output->scratch_frames) {
            chunk = output->scratch_frames;
        }
        chunk_dst = (unsigned char *)out_pcm + (size_t)offset * (size_t)dev_frame_bytes;

        if (output->desc.mode == LNV_AUDIO_MODE_BITPERFECT) {
            lnv_rt_render_bitperfect_chunk_(output, snap, chunk_dst, chunk, dev_frame_start);
        } else {
            lnv_rt_render_mixed_chunk_(output, snap, chunk_dst, chunk, dev_frame_start);
        }

        output->rt_total_device_frames += (uint64_t)chunk;
        offset += chunk;
    }

    /* Publish output clock snapshot under single-writer seqlock (release fence + relaxed atomics). */
    cseq = lnv_atomic_load_u64(&output->clock_snap_seq, LNV_ORDER_RELAXED);
    lnv_atomic_store_u64(&output->clock_snap_seq, cseq + 1u, LNV_ORDER_RELAXED);
    lnv_atomic_thread_fence(LNV_ORDER_RELEASE);
    lnv_atomic_store_u64(&output->clock_snap_host_ns, (uint64_t)callback_host_ns, LNV_ORDER_RELAXED);
    lnv_atomic_store_u64(&output->clock_snap_device_frames, output->rt_total_device_frames, LNV_ORDER_RELAXED);
    lnv_atomic_store_u64(&output->clock_snap_device_latency_ns, (uint64_t)device_latency_ns, LNV_ORDER_RELAXED);
    lnv_atomic_store_u64(&output->clock_snap_dsp_latency_ns, (uint64_t)snap->dsp_latency_ns, LNV_ORDER_RELAXED);
    lnv_atomic_store_u64(&output->clock_snap_seq, cseq + 2u, LNV_ORDER_RELEASE);

    /* Publish completed epoch & RT callback sequence so owner can safely reclaim retired objects. */
    lnv_atomic_store_u64(&output->completed_epoch, snap->epoch, LNV_ORDER_RELEASE);
    (void)lnv_atomic_fetch_add_u64(&output->rt_callback_seq, 1u, LNV_ORDER_SEQ_CST);

    lnv_audio_rt_thread_leave_();
}
