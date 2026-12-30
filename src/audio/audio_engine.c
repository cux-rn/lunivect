/*
 * Lunivect Audio - public API implementation: engine, output, streams, buses, taps,
 * pre-allocated snapshot pool, intrusive epoch reclamation, single-writer seqlocks,
 * content clock interpolation, and disconnect recovery (T3-AUD-01, RFC-0012).
 * SPDX-License-Identifier: MIT
 */
#include "audio_internal.h"

#include <stdio.h>

/* ==== Internal Helpers ======================================================================= */

static bool lnv_audio_check_engine_thread_(const LnvAudioEngine *engine)
{
    return engine != NULL && lnv_thread_current_id() == engine->owner_thread_id;
}

static bool lnv_audio_check_output_thread_(const LnvAudioOutput *output)
{
    return output != NULL && lnv_thread_current_id() == output->owner_thread_id;
}

static bool lnv_audio_is_finite_f32_(float v)
{
    return isfinite(v) != 0;
}

static const char *lnv_audio_mode_str_(LnvAudioMode mode)
{
    switch (mode) {
    case LNV_AUDIO_MODE_BITPERFECT:  return "BITPERFECT";
    case LNV_AUDIO_MODE_STANDARD:    return "STANDARD";
    case LNV_AUDIO_MODE_LOW_LATENCY: return "LOW_LATENCY";
    case LNV_AUDIO_MODE_CREATIVE:    return "CREATIVE";
    default:                         return "UNKNOWN";
    }
}

static const char *lnv_audio_fmt_str_(LnvAudioFormat fmt)
{
    switch (fmt) {
    case LNV_AUDIO_FMT_S16:        return "S16";
    case LNV_AUDIO_FMT_S24_PACKED: return "S24";
    case LNV_AUDIO_FMT_S32:        return "S32";
    case LNV_AUDIO_FMT_F32:        return "F32";
    default:                       return "?";
    }
}

void lnv_audio_rebuild_chain_summary_(LnvAudioOutput *output)
{
    LnvAudioChainInfo *ci;
    if (output == NULL) return;
    ci = &output->chain_info;
    snprintf(ci->summary, sizeof(ci->summary),
             "%s [%s] %s/%uHz/%uch%s%s",
             lnv_audio_mode_str_(ci->mode),
             ci->backend_name,
             lnv_audio_fmt_str_(ci->device_spec.format),
             (unsigned)ci->device_spec.sample_rate,
             (unsigned)ci->device_spec.channels,
             ci->is_bitperfect ? " bit-exact" : (ci->is_resampled ? " resampled" : ""),
             ci->dsp_active ? " +DSP" : "");
}

/* ==== Resource Free & Intrusive Epoch Deferred Reclamation (ZERO alloc on destroy) =========== */

void lnv_audio_free_stream_rt_(const LnvAllocator *alloc, LnvAudioStreamRt_ *rt)
{
    if (rt == NULL) return;
    if (rt->resampler != NULL) {
        lnv_audio_resampler_destroy_(rt->resampler);
        rt->resampler = NULL;
    }
    if (rt->resample_in_buf != NULL) {
        lnv_free(alloc, rt->resample_in_buf,
                 (size_t)rt->resample_in_cap * (size_t)rt->source_spec.channels * sizeof(float),
                 16u);
    }
    if (rt->resample_out_buf != NULL) {
        lnv_free(alloc, rt->resample_out_buf,
                 (size_t)rt->resample_out_cap * (size_t)rt->source_spec.channels * sizeof(float),
                 16u);
    }
    if (rt->stretch_in_buf != NULL) {
        lnv_free(alloc, rt->stretch_in_buf,
                 (size_t)rt->stretch_in_cap * (size_t)rt->source_spec.channels * sizeof(float),
                 16u);
    }
    if (rt->pcm_ring != NULL) {
        lnv_free(alloc, rt->pcm_ring,
                 (size_t)rt->ring_cap_frames * (size_t)rt->frame_bytes,
                 LNV_CACHE_LINE);
    }
    lnv_free(alloc, rt, sizeof(LnvAudioStreamRt_), LNV_ALIGNOF(LnvAudioStreamRt_));
}

void lnv_audio_free_bus_rt_(const LnvAllocator *alloc, LnvAudioBusRt_ *rt)
{
    if (rt == NULL) return;
    lnv_free(alloc, rt, sizeof(LnvAudioBusRt_), LNV_ALIGNOF(LnvAudioBusRt_));
}

void lnv_audio_free_tap_rt_(const LnvAllocator *alloc, LnvAudioTapRt_ *rt)
{
    if (rt == NULL) return;
    if (rt->fft_state != NULL) {
        lnv_audio_fft_destroy_(alloc, rt->fft_state);
        rt->fft_state = NULL;
    }
    if (rt->sample_ring != NULL) {
        lnv_free(alloc, rt->sample_ring,
                 (size_t)rt->ring_cap_frames * (size_t)rt->channels * sizeof(float),
                 16u);
    }
    lnv_free(alloc, rt, sizeof(LnvAudioTapRt_), LNV_ALIGNOF(LnvAudioTapRt_));
}

void lnv_audio_free_dsp_rt_(const LnvAllocator *alloc, LnvAudioDspRt_ *rt)
{
    if (rt == NULL) return;
    if (rt->eq != NULL) {
        lnv_audio_eq_destroy_(alloc, rt->eq);
        rt->eq = NULL;
    }
    if (rt->limiter != NULL) {
        lnv_audio_limiter_destroy_(alloc, rt->limiter);
        rt->limiter = NULL;
    }
    if (rt->stretch != NULL) {
#if defined(LNV_AUDIO_HAS_STRETCH)
        if (rt->stretch->owner_inst != NULL) {
            lnv_audio_stretch_inst_free_(alloc, rt->stretch->owner_inst);
            rt->stretch->owner_inst = NULL;
        }
#endif
        lnv_free(alloc, rt->stretch, sizeof(LnvAudioStretchState_), LNV_ALIGNOF(LnvAudioStretchState_));
        rt->stretch = NULL;
    }
    lnv_free(alloc, rt, sizeof(LnvAudioDspRt_), LNV_ALIGNOF(LnvAudioDspRt_));
}

static void lnv_audio_reclaim_epochs_(LnvAudioOutput *output, bool force_all)
{
    uint64_t done = lnv_atomic_load_u64(&output->completed_epoch, LNV_ORDER_ACQUIRE);
    uint64_t cb_done = lnv_atomic_load_u64(&output->rt_callback_seq, LNV_ORDER_ACQUIRE);
    if (output->asleep) done = cb_done = UINT64_MAX - 1u;     /* no RT thread holds anything */

    /* 1. Reclaim retired snapshots (pooled ones simply return to snapshot_pool). */
    {
        LnvAudioGraphSnapshot_ **pp = &output->retire_snapshots;
        while (*pp != NULL) {
            LnvAudioGraphSnapshot_ *cur = *pp;
            if (force_all || cur->retire_epoch <= done) {
                *pp = cur->retire_next;
                cur->retire_next = NULL;
                if (cur->is_pooled) {
                    cur->pool_in_use = false;
                } else {
                    lnv_free(output->alloc, cur, sizeof(LnvAudioGraphSnapshot_),
                             LNV_ALIGNOF(LnvAudioGraphSnapshot_));
                }
            } else {
                pp = &cur->retire_next;
            }
        }
    }

    /* 2. Reclaim retired streams. */
    {
        LnvAudioStreamRt_ **pp = &output->retire_streams;
        while (*pp != NULL) {
            LnvAudioStreamRt_ *cur = *pp;
            if (force_all || cur->retire_epoch <= done) {
                *pp = cur->retire_next;
                cur->retire_next = NULL;
                lnv_audio_free_stream_rt_(output->alloc, cur);
            } else {
                pp = &cur->retire_next;
            }
        }
    }

    /* 3. Reclaim retired buses. */
    {
        LnvAudioBusRt_ **pp = &output->retire_buses;
        while (*pp != NULL) {
            LnvAudioBusRt_ *cur = *pp;
            if (force_all || cur->retire_epoch <= done) {
                *pp = cur->retire_next;
                cur->retire_next = NULL;
                lnv_audio_free_bus_rt_(output->alloc, cur);
            } else {
                pp = &cur->retire_next;
            }
        }
    }

    /* 4. Reclaim retired taps. */
    {
        LnvAudioTapRt_ **pp = &output->retire_taps;
        while (*pp != NULL) {
            LnvAudioTapRt_ *cur = *pp;
            if (force_all || cur->retire_epoch <= done) {
                *pp = cur->retire_next;
                cur->retire_next = NULL;
                lnv_audio_free_tap_rt_(output->alloc, cur);
            } else {
                pp = &cur->retire_next;
            }
        }
    }

    /* 5. Reclaim retired DSP nodes. */
    {
        LnvAudioDspRt_ **pp = &output->retire_dsps;
        while (*pp != NULL) {
            LnvAudioDspRt_ *cur = *pp;
            if (force_all || cur->retire_epoch <= done) {
                *pp = cur->retire_next;
                cur->retire_next = NULL;
                lnv_audio_free_dsp_rt_(output->alloc, cur);
            } else {
                pp = &cur->retire_next;
            }
        }
    }

    /* 6. Reclaim retired DSP parameter blobs once rt_callback_seq has advanced past retire_cb_seq. */
    {
        LnvAudioDspRetireBlob_ **pp = &output->retire_dsp_blobs;
        while (*pp != NULL) {
            LnvAudioDspRetireBlob_ *cur = *pp;
            if (force_all || cb_done >= cur->retire_cb_seq) {
                void (*fn)(const LnvAllocator *, void *) = cur->free_fn;
                void *ptr = cur->ptr;
                *pp = cur->next;
                cur->next = NULL;
                if (fn != NULL && ptr != NULL) {
                    fn(output->alloc, ptr);
                }
            } else {
                pp = &cur->next;
            }
        }
    }

    /* 7. On forced teardown (backend already stopped), also free any pending-retire items. */
    if (force_all) {
        while (output->pending_retire_streams != NULL) {
            LnvAudioStreamRt_ *cur = output->pending_retire_streams;
            output->pending_retire_streams = cur->retire_next;
            lnv_audio_free_stream_rt_(output->alloc, cur);
        }
        while (output->pending_retire_buses != NULL) {
            LnvAudioBusRt_ *cur = output->pending_retire_buses;
            output->pending_retire_buses = cur->retire_next;
            lnv_audio_free_bus_rt_(output->alloc, cur);
        }
        while (output->pending_retire_taps != NULL) {
            LnvAudioTapRt_ *cur = output->pending_retire_taps;
            output->pending_retire_taps = cur->retire_next;
            lnv_audio_free_tap_rt_(output->alloc, cur);
        }
        while (output->pending_retire_dsps != NULL) {
            LnvAudioDspRt_ *cur = output->pending_retire_dsps;
            output->pending_retire_dsps = cur->retire_next;
            lnv_audio_free_dsp_rt_(output->alloc, cur);
        }
    }
}

/* ==== Mixing Graph Snapshot Compilation & Atomic Swap ======================================== */

static LnvAudioGraphSnapshot_ *lnv_audio_acquire_snapshot_(LnvAudioOutput *output, bool allow_heap)
{
    uint32_t i;
    lnv_audio_reclaim_epochs_(output, false);

    if (output->snapshot_pool != NULL) {
        for (i = 0u; i < LNV_AUDIO_SNAPSHOT_POOL_SIZE; i++) {
            if (!output->snapshot_pool[i].pool_in_use) {
                LnvAudioGraphSnapshot_ *s = &output->snapshot_pool[i];
                memset(s, 0, sizeof(*s));
                s->is_pooled = true;
                s->pool_in_use = true;
                return s;
            }
        }
    }

    if (!allow_heap) return NULL;

    {
        LnvAudioGraphSnapshot_ *s = (LnvAudioGraphSnapshot_ *)lnv_alloc(
            output->alloc, sizeof(LnvAudioGraphSnapshot_), LNV_ALIGNOF(LnvAudioGraphSnapshot_));
        if (s != NULL) {
            memset(s, 0, sizeof(*s));
            s->is_pooled = false;
            s->pool_in_use = false;
        }
        return s;
    }
}

/* Promote any items waiting on a successful graph swap into the epoch-tracked retire lists. */
static void lnv_audio_flush_pending_retires_(LnvAudioOutput *output, uint64_t new_epoch)
{
    while (output->pending_retire_streams != NULL) {
        LnvAudioStreamRt_ *cur = output->pending_retire_streams;
        output->pending_retire_streams = cur->retire_next;
        cur->retire_epoch = new_epoch;
        cur->retire_next = output->retire_streams;
        output->retire_streams = cur;
    }
    while (output->pending_retire_buses != NULL) {
        LnvAudioBusRt_ *cur = output->pending_retire_buses;
        output->pending_retire_buses = cur->retire_next;
        cur->retire_epoch = new_epoch;
        cur->retire_next = output->retire_buses;
        output->retire_buses = cur;
    }
    while (output->pending_retire_taps != NULL) {
        LnvAudioTapRt_ *cur = output->pending_retire_taps;
        output->pending_retire_taps = cur->retire_next;
        cur->retire_epoch = new_epoch;
        cur->retire_next = output->retire_taps;
        output->retire_taps = cur;
    }
    while (output->pending_retire_dsps != NULL) {
        LnvAudioDspRt_ *cur = output->pending_retire_dsps;
        output->pending_retire_dsps = cur->retire_next;
        cur->retire_epoch = new_epoch;
        cur->retire_next = output->retire_dsps;
        output->retire_dsps = cur;
    }
}

static void lnv_audio_sort_dsp_list_(LnvAudioDspRt_ **list, uint32_t count)
{
    uint32_t i;
    for (i = 1u; i < count; i++) {
        LnvAudioDspRt_ *key = list[i];
        uint32_t j = i;
        while (j > 0u && list[j - 1u]->creation_order > key->creation_order) {
            list[j] = list[j - 1u];
            j--;
        }
        list[j] = key;
    }
}

static void lnv_audio_compute_chain_dsp_metrics_(LnvAudioOutput *output,
                                                 bool *out_dsp_active,
                                                 int64_t *out_max_dsp_lat_ns)
{
    uint32_t i;
    uint32_t dev_rate = output->chain_info.device_spec.sample_rate;
    bool dsp_active = false;
    int64_t max_lat = 0;
    int64_t bus_lat[LNV_AUDIO_MAX_BUSES];

    memset(bus_lat, 0, sizeof(bus_lat));
    if (dev_rate == 0u) dev_rate = 48000u;

    for (i = 0u; i < LNV_AUDIO_MAX_BUSES; i++) {
        if (output->buses[i].occupied && output->buses[i].rt != NULL
            && output->desc.mode != LNV_AUDIO_MODE_BITPERFECT
            && output->buses[i].rt->owner_gain_target != 1.0f) {
            dsp_active = true;
        }
    }

    for (i = 0u; i < LNV_AUDIO_MAX_DSPS; i++) {
        LnvAudioDspRt_ *dsp;
        if (!output->dsps[i].occupied || output->dsps[i].rt == NULL) continue;
        dsp = output->dsps[i].rt;
        if (dsp->owner_bypass) continue;
        dsp_active = true;
        if (!dsp->attached_to_stream && dsp->target_slot < LNV_AUDIO_MAX_BUSES) {
            int64_t lat = 0;
            if (dsp->kind == LNV_AUDIO_DSP_LIMITER && dsp->limiter != NULL) {
                lat = (int64_t)(((double)lnv_audio_limiter_latency_frames_(dsp->limiter) * 1e9)
                                / (double)dev_rate);
            } else if (dsp->kind == LNV_AUDIO_DSP_STRETCH && dsp->stretch != NULL) {
                uint32_t total = dsp->stretch->owner_input_latency + dsp->stretch->owner_output_latency;
                lat = (int64_t)(((double)total * 1e9) / (double)dev_rate);
            }
            bus_lat[dsp->target_slot] += lat;
        }
    }

    /* Include standalone bus latency in max_lat even if no streams are active yet. */
    for (i = 0u; i < LNV_AUDIO_MAX_BUSES; i++) {
        if (output->buses[i].occupied && output->buses[i].rt != NULL) {
            int64_t chain_lat = 0;
            uint32_t cur = i;
            uint32_t depth = 0u;
            while (cur != UINT32_MAX && cur < LNV_AUDIO_MAX_BUSES && depth < LNV_AUDIO_MAX_BUSES) {
                chain_lat += bus_lat[cur];
                if (cur == 0u || !output->buses[cur].occupied || output->buses[cur].rt == NULL) break;
                cur = lnv_atomic_load_u32(&output->buses[cur].rt->parent_index, LNV_ORDER_RELAXED);
                depth++;
            }
            if (chain_lat > max_lat) max_lat = chain_lat;
        }
    }

    for (i = 0u; i < LNV_AUDIO_MAX_STREAMS; i++) {
        LnvAudioStreamRt_ *rt;
        int64_t s_lat = 0;
        uint32_t j;
        uint32_t cur_bus;
        uint32_t depth = 0u;

        if (!output->streams[i].occupied) continue;
        rt = (LnvAudioStreamRt_ *)lnv_atomic_load_ptr(&output->streams[i].rt_ptr, LNV_ORDER_RELAXED);
        if (rt == NULL) continue;

        if (output->desc.mode != LNV_AUDIO_MODE_BITPERFECT
            && (rt->owner_gain_target != 1.0f || rt->owner_pan != 0.0f)) {
            dsp_active = true;
        }
        if (rt->resampler != NULL) {
            s_lat += (int64_t)(((double)rt->resampler_latency_frames * 1e9)
                               / (double)rt->source_spec.sample_rate);
        }
        for (j = 0u; j < LNV_AUDIO_MAX_DSPS; j++) {
            LnvAudioDspRt_ *dsp = output->dsps[j].occupied ? output->dsps[j].rt : NULL;
            if (dsp == NULL || dsp->owner_bypass || !dsp->attached_to_stream
                || dsp->target_handle_id != rt->handle_id) {
                continue;
            }
            if (dsp->kind == LNV_AUDIO_DSP_LIMITER && dsp->limiter != NULL) {
                s_lat += (int64_t)(((double)lnv_audio_limiter_latency_frames_(dsp->limiter) * 1e9)
                                   / (double)dev_rate);
            } else if (dsp->kind == LNV_AUDIO_DSP_STRETCH && dsp->stretch != NULL) {
                double lat_frames = (double)dsp->stretch->owner_input_latency
                                  + (double)dsp->stretch->owner_output_latency
                                    * (double)dsp->stretch->owner_tempo;
                s_lat += (int64_t)((lat_frames * 1e9) / (double)dev_rate);
            }
        }
        cur_bus = lnv_atomic_load_u32(&rt->bus_index, LNV_ORDER_RELAXED);
        while (cur_bus != UINT32_MAX && cur_bus < LNV_AUDIO_MAX_BUSES && depth < LNV_AUDIO_MAX_BUSES) {
            s_lat += bus_lat[cur_bus];
            if (cur_bus == 0u || !output->buses[cur_bus].occupied || output->buses[cur_bus].rt == NULL) break;
            cur_bus = lnv_atomic_load_u32(&output->buses[cur_bus].rt->parent_index, LNV_ORDER_RELAXED);
            depth++;
        }
        if (s_lat > max_lat) max_lat = s_lat;
    }

    *out_dsp_active = dsp_active;
    *out_max_dsp_lat_ns = max_lat;
}

static LnvResult lnv_audio_swap_graph_(LnvAudioOutput *output, bool allow_heap)
{
    LnvAudioGraphSnapshot_ *snap;
    LnvAudioGraphSnapshot_ *old_snap;
    uint32_t i;
    uint32_t bus_depth[LNV_AUDIO_MAX_BUSES];
    uint32_t max_depth = 0u;
    uint32_t d;
    bool resampled = false;
    bool dsp_active = false;
    int64_t max_dsp_lat_ns = 0;

    snap = lnv_audio_acquire_snapshot_(output, allow_heap);
    if (snap == NULL) {
        output->graph_swap_pending = true;
        return LNV_ERR_OUT_OF_MEMORY;
    }

    snap->epoch = ++output->next_epoch;

    /* Collect active streams & their attached DSPs (reading ONLY owner-thread fields). */
    for (i = 0u; i < LNV_AUDIO_MAX_STREAMS; i++) {
        if (output->streams[i].occupied) {
            LnvAudioStreamRt_ *rt = (LnvAudioStreamRt_ *)lnv_atomic_load_ptr(&output->streams[i].rt_ptr,
                                                                              LNV_ORDER_RELAXED);
            if (rt != NULL) {
                uint32_t s_idx = snap->stream_count++;
                uint32_t j;
                snap->streams[s_idx] = rt;
                if (rt->resampler != NULL) {
                    resampled = true;
                }
                for (j = 0u; j < LNV_AUDIO_MAX_DSPS; j++) {
                    LnvAudioDspRt_ *dsp = output->dsps[j].occupied ? output->dsps[j].rt : NULL;
                    if (dsp != NULL && dsp->attached_to_stream && dsp->target_handle_id == rt->handle_id) {
                        if (snap->stream_dsp_counts[s_idx] < LNV_AUDIO_MAX_DSPS_PER_NODE) {
                            snap->stream_dsps[s_idx][snap->stream_dsp_counts[s_idx]++] = dsp;
                        }
                    }
                }
                lnv_audio_sort_dsp_list_(snap->stream_dsps[s_idx], snap->stream_dsp_counts[s_idx]);
            }
        }
    }

    /* Collect active buses, their attached DSPs & topological order (deepest child first, master 0 last). */
    memset(bus_depth, 0, sizeof(bus_depth));
    for (i = 0u; i < LNV_AUDIO_MAX_BUSES; i++) {
        if (output->buses[i].occupied && output->buses[i].rt != NULL) {
            uint32_t depth = 0u;
            uint32_t cur = i;
            uint32_t j;
            snap->buses[i] = output->buses[i].rt;
            while (cur != 0u && depth < LNV_AUDIO_MAX_BUSES) {
                uint32_t p = lnv_atomic_load_u32(&output->buses[cur].rt->parent_index, LNV_ORDER_RELAXED);
                if (p == UINT32_MAX || p >= LNV_AUDIO_MAX_BUSES || !output->buses[p].occupied) {
                    break;
                }
                cur = p;
                depth++;
            }
            bus_depth[i] = depth;
            if (depth > max_depth) max_depth = depth;
            for (j = 0u; j < LNV_AUDIO_MAX_DSPS; j++) {
                LnvAudioDspRt_ *dsp = output->dsps[j].occupied ? output->dsps[j].rt : NULL;
                if (dsp != NULL && !dsp->attached_to_stream
                    && dsp->target_handle_id == output->buses[i].rt->handle_id) {
                    if (snap->bus_dsp_counts[i] < LNV_AUDIO_MAX_DSPS_PER_NODE) {
                        snap->bus_dsps[i][snap->bus_dsp_counts[i]++] = dsp;
                    }
                }
            }
            lnv_audio_sort_dsp_list_(snap->bus_dsps[i], snap->bus_dsp_counts[i]);
        }
    }
    for (d = max_depth + 1u; d > 0u; d--) {
        uint32_t target_d = d - 1u;
        for (i = 0u; i < LNV_AUDIO_MAX_BUSES; i++) {
            if (snap->buses[i] != NULL && bus_depth[i] == target_d) {
                snap->bus_order[snap->bus_count++] = i;
            }
        }
    }

    /* Collect active taps. */
    for (i = 0u; i < LNV_AUDIO_MAX_TAPS; i++) {
        if (output->taps[i].occupied && output->taps[i].rt != NULL) {
            snap->taps[snap->tap_count++] = output->taps[i].rt;
        }
    }

    lnv_audio_compute_chain_dsp_metrics_(output, &dsp_active, &max_dsp_lat_ns);
    snap->is_resampled = resampled;
    snap->dsp_active = dsp_active;
    snap->dsp_latency_ns = max_dsp_lat_ns;

    old_snap = output->owner_graph;
    output->owner_graph = snap;
    /* While a post-reopen resampler rebuild is pending, keep active_graph NULL so the RT thread
       renders silence and never touches a stream's resampler until poll finishes rebuilding it. */
    if (!output->resampler_reconfig_pending) {
        lnv_atomic_store_ptr(&output->active_graph, snap, LNV_ORDER_RELEASE);
    }

    /* Retire previous snapshot & any objects queued during earlier pool exhaustion. */
    if (old_snap != NULL) {
        old_snap->retire_epoch = snap->epoch;
        old_snap->retire_next = output->retire_snapshots;
        output->retire_snapshots = old_snap;
    }
    lnv_audio_flush_pending_retires_(output, snap->epoch);
    output->graph_swap_pending = false;

    output->chain_info.is_resampled = resampled;
    output->chain_info.dsp_active = dsp_active;
    output->chain_info.dsp_latency_ns = max_dsp_lat_ns;
    lnv_audio_rebuild_chain_summary_(output);
    return LNV_OK;
}

/* Recompute chain_info.dsp_active / dsp_latency_ns from the current owner-side graph state. */
static void lnv_audio_refresh_chain_dsp_metrics_(LnvAudioOutput *output)
{
    bool dsp_active = false;
    int64_t max_lat = 0;
    lnv_audio_compute_chain_dsp_metrics_(output, &dsp_active, &max_lat);
    output->chain_info.dsp_active = dsp_active;
    output->chain_info.dsp_latency_ns = max_lat;
    lnv_audio_rebuild_chain_summary_(output);
}

/* ==== Clock Snapshot Sync (Owner Thread, Single-Writer Seqlock Reader) ======================= */

void lnv_audio_sync_clock_map_(LnvAudioOutput *output)
{
    uint64_t s1 = 0u, s2 = 0u;
    int64_t h_ns = 0;
    uint64_t dev_frames = 0u;
    int64_t dev_lat = 0;
    int64_t dsp_lat = 0;
    uint32_t tries = 0u;

    do {
        s1 = lnv_atomic_load_u64(&output->clock_snap_seq, LNV_ORDER_ACQUIRE);
        if ((s1 & 1u) != 0u) {
            lnv_cpu_relax();
            tries++;
            if (tries > 64u) return;
            continue;
        }
        if (s1 == 0u || s1 == output->clock_snap_seen_seq) {
            return;
        }
        h_ns = (int64_t)lnv_atomic_load_u64(&output->clock_snap_host_ns, LNV_ORDER_RELAXED);
        dev_frames = lnv_atomic_load_u64(&output->clock_snap_device_frames, LNV_ORDER_RELAXED);
        dev_lat = (int64_t)lnv_atomic_load_u64(&output->clock_snap_device_latency_ns, LNV_ORDER_RELAXED);
        dsp_lat = (int64_t)lnv_atomic_load_u64(&output->clock_snap_dsp_latency_ns, LNV_ORDER_RELAXED);
        lnv_atomic_thread_fence(LNV_ORDER_ACQUIRE);
        s2 = lnv_atomic_load_u64(&output->clock_snap_seq, LNV_ORDER_RELAXED);
        tries++;
    } while (s1 != s2 && tries < 64u);

    if (s1 != s2) return;
    output->clock_snap_seen_seq = s1;
    output->last_device_latency_ns = dev_lat;
    output->last_dsp_latency_ns = dsp_lat;
    output->chain_info.device_latency_ns = dev_lat;

    if (!output->clock_map_seeded) {
        lnv_clock_map_reset(&output->clock_map, h_ns, (double)dev_frames);
        output->clock_map_seeded = true;
    } else {
        lnv_clock_map_observe(&output->clock_map, h_ns, (double)dev_frames);
    }
}

/* ==== Engine API (RFC-0012 §5.1) ============================================================= */

static LnvResult lnv_audio_engine_create_internal_(LnvContext *ctx, const LnvAudioEngineDesc *desc,
                                                   bool force_null_backend,
                                                   LnvAudioEngine **out_engine)
{
    LnvAudioEngineDesc d;
    const LnvAllocator *alloc;
    LnvAudioEngine *eng;
    LnvResult r;

    if (ctx == NULL || out_engine == NULL) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    *out_engine = NULL;
    if (desc != NULL) {
        size_t copy_n;
        if (desc->size < sizeof(uint32_t)) {
            return LNV_ERR_INVALID_ARGUMENT;
        }
        d = lnv_audio_engine_desc_default();
        copy_n = desc->size < sizeof(d) ? desc->size : sizeof(d);
        memcpy(&d, desc, copy_n);
        d.size = (uint32_t)sizeof(d);
    } else {
        d = lnv_audio_engine_desc_default();
    }
    if ((d.flags & ~LNV_AUDIO_ENGINE_OFFLINE) != 0u) {
        return LNV_ERR_INVALID_ARGUMENT;
    }

    alloc = lnv_context_allocator(ctx);
    eng = (LnvAudioEngine *)lnv_alloc(alloc, sizeof(LnvAudioEngine), LNV_ALIGNOF(LnvAudioEngine));
    if (eng == NULL) return LNV_ERR_OUT_OF_MEMORY;
    memset(eng, 0, sizeof(*eng));

    eng->ctx = ctx;
    eng->alloc = alloc;
    eng->owner_thread_id = lnv_thread_current_id();
    eng->flags = d.flags;
    eng->force_null_backend = force_null_backend;
    eng->backend = ((d.flags & LNV_AUDIO_ENGINE_OFFLINE) != 0u)
        ? lnv_audio_backend_offline_()
        : lnv_audio_backend_miniaudio_();

    r = eng->backend->engine_init(eng);
    if (r != LNV_OK) {
        lnv_free(alloc, eng, sizeof(LnvAudioEngine), LNV_ALIGNOF(LnvAudioEngine));
        return r;
    }
    lnv_context_object_created(ctx);
    *out_engine = eng;
    return LNV_OK;
}

LnvResult lnv_audio_engine_create(LnvContext *ctx, const LnvAudioEngineDesc *desc,
                                  LnvAudioEngine **out_engine)
{
    return lnv_audio_engine_create_internal_(ctx, desc, false, out_engine);
}

LnvResult lnv_audio_engine_create_null_for_test_(LnvContext *ctx, LnvAudioEngine **out_engine)
{
    LnvAudioEngineDesc d = lnv_audio_engine_desc_default();
    return lnv_audio_engine_create_internal_(ctx, &d, true, out_engine);
}

void lnv_audio_engine_destroy(LnvAudioEngine *engine)
{
    const LnvAllocator *alloc;
    LnvContext *ctx;
    if (engine == NULL) return;
    LNV_ASSERT(lnv_audio_check_engine_thread_(engine) && "lnv_audio_engine_destroy called off owner-thread");
    LNV_ASSERT(engine->open_outputs == 0u && "lnv_audio_engine_destroy called with open outputs");
    alloc = engine->alloc;
    ctx = engine->ctx;
    if (engine->backend != NULL && engine->backend->engine_shutdown != NULL) {
        engine->backend->engine_shutdown(engine);
    }
    lnv_free(alloc, engine, sizeof(LnvAudioEngine), LNV_ALIGNOF(LnvAudioEngine));
    lnv_context_object_destroyed(ctx);
}

LnvResult lnv_audio_engine_list_devices(LnvAudioEngine *engine, LnvAudioDeviceInfo *out_devices,
                                        uint32_t max, uint32_t *out_count)
{
    if (engine == NULL || out_count == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (!lnv_audio_check_engine_thread_(engine)) return LNV_ERR_WRONG_THREAD;
    *out_count = 0u;
    return engine->backend->list_devices(engine, out_devices, max, out_count);
}

LnvResult lnv_audio_engine_probe_format(LnvAudioEngine *engine, const char *device_id,
                                        LnvAudioMode mode, LnvAudioSpec spec)
{
    if (engine == NULL || mode > LNV_AUDIO_MODE_CREATIVE) return LNV_ERR_INVALID_ARGUMENT;
    if (!lnv_audio_check_engine_thread_(engine)) return LNV_ERR_WRONG_THREAD;
    return engine->backend->probe_format(engine, device_id, mode, spec);
}

/* ==== Output API (RFC-0012 §5.2) ============================================================= */

LnvResult lnv_audio_output_open(LnvAudioEngine *engine, const LnvAudioOutputDesc *desc,
                                LnvAudioOutput **out_output)
{
    LnvAudioOutputDesc d;
    LnvAudioOutput *out;
    LnvAudioBusRt_ *master_bus;
    size_t scratch_bytes;
    size_t pool_bytes;
    LnvResult r;

    if (engine == NULL || out_output == NULL) return LNV_ERR_INVALID_ARGUMENT;
    *out_output = NULL;
    if (!lnv_audio_check_engine_thread_(engine)) return LNV_ERR_WRONG_THREAD;

    if (desc != NULL) {
        size_t copy_n;
        if (desc->size < sizeof(uint32_t)) {
            return LNV_ERR_INVALID_ARGUMENT;
        }
        d = lnv_audio_output_desc_default();
        copy_n = desc->size < sizeof(d) ? desc->size : sizeof(d);
        memcpy(&d, desc, copy_n);
        d.size = (uint32_t)sizeof(d);
    } else {
        d = lnv_audio_output_desc_default();
    }

    if (d.mode > LNV_AUDIO_MODE_CREATIVE
        || d.disconnect_policy > LNV_AUDIO_ON_DISCONNECT_SWITCH_TO_DEFAULT) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    if (d.mode == LNV_AUDIO_MODE_BITPERFECT) {
        if (!lnv_audio_spec_valid_(d.spec)) return LNV_ERR_INVALID_ARGUMENT;
        if (!lnv_audio_format_is_integer_(d.spec.format)) return LNV_ERR_UNSUPPORTED;
    } else if (d.spec.channels > LNV_AUDIO_MAX_CHANNELS) {
        /* 0 = device native; anything above LNV_AUDIO_MAX_CHANNELS would overrun the RT scratch buffers. */
        return LNV_ERR_INVALID_ARGUMENT;
    }

    out = (LnvAudioOutput *)lnv_alloc(engine->alloc, sizeof(LnvAudioOutput), LNV_ALIGNOF(LnvAudioOutput));
    if (out == NULL) return LNV_ERR_OUT_OF_MEMORY;
    memset(out, 0, sizeof(*out));

    out->engine = engine;
    out->alloc = engine->alloc;
    out->owner_thread_id = engine->owner_thread_id;
    out->desc = d;
    out->scratch_frames = LNV_AUDIO_MAX_RT_BLOCK_FRAMES;
    out->offline_rng_state = 0x9E3779B97F4A7C15ULL;

    if (d.device_id != NULL && d.device_id[0] != '\0') {
        size_t len = strlen(d.device_id);
        if (len >= sizeof(out->device_id_copy)) {
            lnv_free(engine->alloc, out, sizeof(LnvAudioOutput), LNV_ALIGNOF(LnvAudioOutput));
            return LNV_ERR_INVALID_ARGUMENT;
        }
        memcpy(out->device_id_copy, d.device_id, len + 1u);
        out->has_device_id = true;
        out->desc.device_id = out->device_id_copy;
    } else {
        out->desc.device_id = NULL;
    }

    /* Pre-allocate fixed snapshot pool so destroy paths NEVER allocate. */
    if (lnv_mul_overflow_size((size_t)LNV_AUDIO_SNAPSHOT_POOL_SIZE, sizeof(LnvAudioGraphSnapshot_), &pool_bytes)) {
        r = LNV_ERR_OUT_OF_MEMORY;
        goto fail;
    }
    out->snapshot_pool = (LnvAudioGraphSnapshot_ *)lnv_alloc(out->alloc, pool_bytes,
                                                             LNV_ALIGNOF(LnvAudioGraphSnapshot_));
    if (out->snapshot_pool == NULL) {
        r = LNV_ERR_OUT_OF_MEMORY;
        goto fail;
    }
    memset(out->snapshot_pool, 0, pool_bytes);

    r = lnv_spsc_ring_init(&out->cmd_ring, out->alloc, sizeof(LnvAudioCmd_), LNV_AUDIO_CMD_RING_CAP);
    if (r != LNV_OK) goto fail;
    r = lnv_spsc_ring_init(&out->rt_event_ring, out->alloc, sizeof(LnvAudioRtEvent_), LNV_AUDIO_RT_EVENT_RING_CAP);
    if (r != LNV_OK) goto fail;

    /* Pre-allocate RT stream scratch & master bus scratch BEFORE opening audio callback thread. */
    if (lnv_mul_overflow_size((size_t)out->scratch_frames, (size_t)LNV_AUDIO_MAX_CHANNELS * sizeof(float), &scratch_bytes)) {
        r = LNV_ERR_OUT_OF_MEMORY;
        goto fail;
    }
    out->stream_scratch = (float *)lnv_alloc(out->alloc, scratch_bytes, 16u);
    out->bus_scratch[0] = (float *)lnv_alloc(out->alloc, scratch_bytes, 16u);
    if (out->stream_scratch == NULL || out->bus_scratch[0] == NULL) {
        r = LNV_ERR_OUT_OF_MEMORY;
        goto fail;
    }

    /* Create built-in master bus (slot 0, generation 1). */
    master_bus = (LnvAudioBusRt_ *)lnv_alloc(out->alloc, sizeof(LnvAudioBusRt_), LNV_ALIGNOF(LnvAudioBusRt_));
    if (master_bus == NULL) {
        r = LNV_ERR_OUT_OF_MEMORY;
        goto fail;
    }
    memset(master_bus, 0, sizeof(*master_bus));
    master_bus->slot_index = 0u;
    lnv_atomic_store_u32(&master_bus->parent_index, UINT32_MAX, LNV_ORDER_RELAXED);
    master_bus->handle_id = lnv_audio_handle_make_(0u, 1u, LNV_HANDLE_TAG_AUDIO_BUS);
    master_bus->owner_gain_target = 1.0f;
    master_bus->gain_current = 1.0f;
    master_bus->gain_target = 1.0f;
    master_bus->active = true;
    out->buses[0].occupied = true;
    out->buses[0].generation = 1u;
    out->buses[0].rt = master_bus;

    r = lnv_audio_swap_graph_(out, false);
    if (r != LNV_OK) goto fail;

    r = engine->backend->output_open(out, out->has_device_id ? out->device_id_copy : NULL, d.spec);
    if (r != LNV_OK) goto fail;
    out->asleep = engine->sleeps;            /* to open it is not to play: the sound stays with whoever has it */
    out->session_seen = lnv_atomic_load_u32(&engine->session, LNV_ORDER_ACQUIRE);

    lnv_clock_map_init(&out->clock_map, (double)out->chain_info.device_spec.sample_rate / 1e9);
    lnv_audio_rebuild_chain_summary_(out);

    engine->open_outputs++;
    *out_output = out;
    return LNV_OK;

fail:
    lnv_audio_output_close(out);
    return r;
}

static void lnv_audio_output_close_now_(LnvAudioOutput *output)
{
    uint32_t i;
    const LnvAllocator *alloc;
    size_t scratch_bytes;

    alloc = output->alloc;

    /* 1. Stop backend first so OS audio thread has completely exited before freeing state. */
    if (output->backend_output != NULL && output->engine != NULL && output->engine->backend != NULL) {
        output->engine->backend->output_close(output);
        if (output->engine->open_outputs > 0u) output->engine->open_outputs--;
    }

    /* 2. Reclaim all retired & pending-retire epoch objects + active snapshot + pool. */
    lnv_audio_reclaim_epochs_(output, true);
    if (output->owner_graph != NULL) {
        if (!output->owner_graph->is_pooled) {
            lnv_free(alloc, output->owner_graph, sizeof(LnvAudioGraphSnapshot_),
                     LNV_ALIGNOF(LnvAudioGraphSnapshot_));
        }
        output->owner_graph = NULL;
    }
    if (output->snapshot_pool != NULL) {
        lnv_free(alloc, output->snapshot_pool,
                 (size_t)LNV_AUDIO_SNAPSHOT_POOL_SIZE * sizeof(LnvAudioGraphSnapshot_),
                 LNV_ALIGNOF(LnvAudioGraphSnapshot_));
        output->snapshot_pool = NULL;
    }

    /* 3. Free all live streams (assert feeder stopped in Debug), buses, taps. */
    for (i = 0u; i < LNV_AUDIO_MAX_STREAMS; i++) {
        LnvAudioStreamRt_ *rt = (LnvAudioStreamRt_ *)lnv_atomic_load_ptr(&output->streams[i].rt_ptr,
                                                                          LNV_ORDER_ACQUIRE);
        if (rt != NULL) {
            LNV_ASSERT(lnv_atomic_load_u32(&rt->feeder_in_flight, LNV_ORDER_ACQUIRE) == 0u
                       && "feeder thread still active during lnv_audio_output_close");
            lnv_audio_free_stream_rt_(alloc, rt);
            lnv_atomic_store_ptr(&output->streams[i].rt_ptr, NULL, LNV_ORDER_RELAXED);
        }
    }
    for (i = 0u; i < LNV_AUDIO_MAX_BUSES; i++) {
        if (output->buses[i].rt != NULL) {
            lnv_audio_free_bus_rt_(alloc, output->buses[i].rt);
            output->buses[i].rt = NULL;
        }
    }
    for (i = 0u; i < LNV_AUDIO_MAX_TAPS; i++) {
        if (output->taps[i].rt != NULL) {
            lnv_audio_free_tap_rt_(alloc, output->taps[i].rt);
            output->taps[i].rt = NULL;
        }
    }
    for (i = 0u; i < LNV_AUDIO_MAX_DSPS; i++) {
        if (output->dsps[i].rt != NULL) {
            lnv_audio_free_dsp_rt_(alloc, output->dsps[i].rt);
            output->dsps[i].rt = NULL;
        }
    }

    scratch_bytes = (size_t)output->scratch_frames * (size_t)LNV_AUDIO_MAX_CHANNELS * sizeof(float);
    for (i = 0u; i < LNV_AUDIO_MAX_BUSES; i++) {
        if (output->bus_scratch[i] != NULL) {
            lnv_free(alloc, output->bus_scratch[i], scratch_bytes, 16u);
            output->bus_scratch[i] = NULL;
        }
    }
    if (output->stream_scratch != NULL) {
        lnv_free(alloc, output->stream_scratch, scratch_bytes, 16u);
        output->stream_scratch = NULL;
    }

    lnv_spsc_ring_destroy(&output->cmd_ring);
    lnv_spsc_ring_destroy(&output->rt_event_ring);
    lnv_free(alloc, output, sizeof(LnvAudioOutput), LNV_ALIGNOF(LnvAudioOutput));
}

void lnv_audio_output_close(LnvAudioOutput *output)
{
    if (output == NULL) return;
    LNV_ASSERT(lnv_audio_check_output_thread_(output) && "lnv_audio_output_close called off owner-thread");

    /* Called from inside on_event: lnv_audio_output_poll still uses `output`, so it frees it on return. */
    if (output->poll_depth > 0u) {
        output->close_deferred = true;
        return;
    }
    lnv_audio_output_close_now_(output);
}

/* Rebuild stream resamplers after a device switch changes device sample rate (owner-thread; the RT
 * thread is not rendering this output while it runs). Each stream is updated all-or-nothing: on OOM it
 * keeps its previous resampler set, the error is returned and lnv_audio_output_poll retries later. */
static LnvResult lnv_audio_reconfigure_stream_resamplers_(LnvAudioOutput *output)
{
    uint32_t i;
    uint32_t dev_rate = output->chain_info.device_spec.sample_rate;
    LnvResult result = LNV_OK;

    for (i = 0u; i < LNV_AUDIO_MAX_STREAMS; i++) {
        LnvAudioStreamRt_ *rt;
        if (!output->streams[i].occupied) continue;
        rt = (LnvAudioStreamRt_ *)lnv_atomic_load_ptr(&output->streams[i].rt_ptr, LNV_ORDER_RELAXED);
        if (rt == NULL) continue;
        if (output->desc.mode == LNV_AUDIO_MODE_BITPERFECT) continue;

        if (rt->source_spec.sample_rate != dev_rate) {
            LnvAudioResampler_ *new_r = NULL;
            float *in_buf = NULL;
            float *out_buf = NULL;
            size_t bytes = 0u;
            LnvResult rr;

            if (rt->resample_in_buf == NULL
                && lnv_mul_overflow_size((size_t)LNV_AUDIO_MAX_RT_BLOCK_FRAMES,
                                         (size_t)rt->source_spec.channels * sizeof(float), &bytes)) {
                result = LNV_ERR_OUT_OF_MEMORY;
                continue;
            }
            rr = lnv_audio_resampler_create_(output->alloc, rt->source_spec.channels,
                                             rt->source_spec.sample_rate, dev_rate,
                                             LNV_AUDIO_RESAMPLER_QUALITY, &new_r);
            if (rr != LNV_OK) {
                result = rr;
                continue;
            }
            if (rt->resample_in_buf == NULL) {
                in_buf = (float *)lnv_alloc(output->alloc, bytes, 16u);
                out_buf = (float *)lnv_alloc(output->alloc, bytes, 16u);
                if (in_buf == NULL || out_buf == NULL) {
                    if (in_buf != NULL) lnv_free(output->alloc, in_buf, bytes, 16u);
                    if (out_buf != NULL) lnv_free(output->alloc, out_buf, bytes, 16u);
                    lnv_audio_resampler_destroy_(new_r);
                    result = LNV_ERR_OUT_OF_MEMORY;
                    continue;
                }
                rt->resample_in_buf = in_buf;
                rt->resample_out_buf = out_buf;
                rt->resample_in_cap = LNV_AUDIO_MAX_RT_BLOCK_FRAMES;
                rt->resample_out_cap = LNV_AUDIO_MAX_RT_BLOCK_FRAMES;
            }
            if (rt->resampler != NULL) lnv_audio_resampler_destroy_(rt->resampler);
            rt->rt_dev_base = lnv_atomic_load_u64(&rt->read_pos, LNV_ORDER_RELAXED);
            rt->rt_dev_frames = 0u;
            rt->resampler = new_r;
            rt->resampler_latency_frames = lnv_audio_resampler_input_latency_(new_r);
        } else if (rt->resampler != NULL) {
            lnv_audio_resampler_destroy_(rt->resampler);
            rt->rt_dev_base = lnv_atomic_load_u64(&rt->read_pos, LNV_ORDER_RELAXED);
            rt->rt_dev_frames = 0u;
            rt->resampler = NULL;
            rt->resampler_latency_frames = 0u;
        }
    }
    return result;
}

/* True if DSP nodes or taps exist: they were built for the negotiated device rate and channel count. */
static bool lnv_audio_has_spec_dependents_(const LnvAudioOutput *output)
{
    uint32_t i;
    for (i = 0u; i < LNV_AUDIO_MAX_DSPS; i++) {
        if (output->dsps[i].occupied) return true;
    }
    for (i = 0u; i < LNV_AUDIO_MAX_TAPS; i++) {
        if (output->taps[i].occupied) return true;
    }
    return false;
}

/* Spec requested when reopening after a device switch. Without DSP nodes or taps the new device's native
 * format is taken (streams are re-resampled); with them, the current device spec is requested again so the
 * EQ/limiter/Stretch/FFT state stays valid (shared-mode backends convert to it). */
static LnvAudioSpec lnv_audio_reopen_spec_(const LnvAudioOutput *output)
{
    LnvAudioSpec req = output->desc.spec;
    if (output->desc.mode != LNV_AUDIO_MODE_BITPERFECT && lnv_audio_has_spec_dependents_(output)) {
        req.format = output->chain_info.device_spec.format;
        req.sample_rate = output->chain_info.device_spec.sample_rate;
        req.channels = output->chain_info.device_spec.channels;
        req.valid_bits = 0u;
    }
    return req;
}

/* `rt` was told to follow another stream and has not begun. */
static bool lnv_audio_stream_waits_(const LnvAudioStreamRt_ *rt)
{
    return rt->owner_follow_prev != 0u
        && lnv_atomic_load_u32(&rt->follow_done, LNV_ORDER_ACQUIRE) != rt->owner_follow_seq;
}

static void lnv_audio_pause_all_streams_on_disconnect_(LnvAudioOutput *output)
{
    uint32_t i;
    /* Stop the OS audio callback first so no RT thread continues rendering on a dead device. */
    if (output->engine != NULL && output->engine->backend != NULL
        && output->engine->backend->output_stop != NULL) {
        output->engine->backend->output_stop(output);
    }
    for (i = 0u; i < LNV_AUDIO_MAX_STREAMS; i++) {
        LnvAudioStreamRt_ *rt;
        if (!output->streams[i].occupied) continue;
        rt = (LnvAudioStreamRt_ *)lnv_atomic_load_ptr(&output->streams[i].rt_ptr, LNV_ORDER_RELAXED);
        /* A stream that waits for another is paused already; to pause it would keep it from beginning later. */
        if (rt != NULL && !lnv_audio_stream_waits_(rt)) {
            LnvAudioCmd_ cmd;
            memset(&cmd, 0, sizeof(cmd));
            cmd.kind = LNV_AUDIO_CMD_PAUSE;
            cmd.target_id = rt->handle_id;
            (void)lnv_audio_command_(output, &cmd);
            /* Owner-only disconnect pause flag: NEVER write RT-owned snap_seq from owner thread! */
            rt->owner_disconnected_paused = true;
        }
    }
}

/* Dispatch one event to on_event. Returns false if the callback closed the output (poll must stop). */
bool lnv_audio_dispatch_event_(LnvAudioOutput *output, const LnvAudioEvent *ev)
{
    if (output->desc.on_event != NULL) {
        output->desc.on_event(output, ev, output->desc.user);
    }
    return !output->close_deferred;
}

/* The device begins anew: what it plays next has nothing to do with the time before. */
void lnv_audio_clock_again_(LnvAudioOutput *output)
{
    output->clock_generation_offset++;
    lnv_clock_map_init(&output->clock_map, (double)output->chain_info.device_spec.sample_rate / 1e9);
    output->clock_map_seeded = false;
}

/* After a successful backend reopen: rebuild resamplers, publish a new graph, reset the clock map. */
static LnvResult lnv_audio_after_reopen_(LnvAudioOutput *output)
{
    LnvResult rr = lnv_audio_reconfigure_stream_resamplers_(output);
    output->resampler_reconfig_pending = (rr != LNV_OK);
    (void)lnv_audio_swap_graph_(output, true); /* on OOM graph_swap_pending makes the next poll retry */
    lnv_audio_clock_again_(output);
    lnv_audio_rebuild_chain_summary_(output);
    return rr;
}

LnvResult lnv_audio_open_again_(LnvAudioOutput *output)
{
    LnvResult r;
    lnv_atomic_store_ptr(&output->active_graph, NULL, LNV_ORDER_RELEASE);
    r = output->engine->backend->output_reopen(output, output->has_device_id ? output->device_id_copy : NULL, lnv_audio_reopen_spec_(output));
    if (r == LNV_OK) {
        output->asleep = false;                         /* the RT thread runs already: from here on it holds what it reads */
        (void)lnv_audio_after_reopen_(output);          /* what it had no memory for the next poll does */
    } else if (!output->resampler_reconfig_pending) {
        lnv_atomic_store_ptr(&output->active_graph, output->owner_graph, LNV_ORDER_RELEASE);
    }
    return r;
}

static LnvResult lnv_audio_output_poll_body_(LnvAudioOutput *output)
{
    uint32_t disc;
    uint32_t sw;
    LnvAudioRtEvent_ rev;
    LnvResult result = LNV_OK;

    /* 1. Sync LnvClockMap & reclaim completed epochs. */
    lnv_audio_sync_clock_map_(output);
    lnv_audio_reclaim_epochs_(output, false);

    /* 2. Retry a stream resampler rebuild that failed with OOM after an earlier device switch, and any
          deferred graph swap that previously waited on snapshot pool availability. While
          resampler_reconfig_pending is true, active_graph stays NULL so the RT thread outputs silence
          and never races on stream->resampler. */
    if (output->resampler_reconfig_pending) {
        LnvResult rr = lnv_audio_reconfigure_stream_resamplers_(output);
        if (rr == LNV_OK) {
            output->resampler_reconfig_pending = false;
            output->graph_swap_pending = true;
        } else {
            result = rr;
        }
    }
    if (output->graph_swap_pending) {
        LnvResult sr = lnv_audio_swap_graph_(output, false);
        if (sr != LNV_OK && !output->resampler_reconfig_pending && output->owner_graph != NULL
            && lnv_atomic_load_ptr(&output->active_graph, LNV_ORDER_RELAXED) == NULL) {
            /* Pool temporarily busy, but resamplers are now valid: publish owner_graph directly. */
            lnv_atomic_store_ptr(&output->active_graph, output->owner_graph, LNV_ORDER_RELEASE);
        }
        lnv_audio_reclaim_epochs_(output, false);
    }

    if (output->engine->sleeps && !lnv_audio_session_follow_(output)) return result;

    /* 3. Handle backend disconnect notification. */
    disc = lnv_atomic_exchange_u32(&output->backend_disconnect_flag, 0u, LNV_ORDER_ACQ_REL);
    if (disc != 0u) {
        if (output->desc.disconnect_policy == LNV_AUDIO_ON_DISCONNECT_SWITCH_TO_DEFAULT) {
            LnvResult rr;
            lnv_atomic_store_ptr(&output->active_graph, NULL, LNV_ORDER_RELEASE);
            rr = output->engine->backend->output_reopen(output, NULL, lnv_audio_reopen_spec_(output));
            if (rr == LNV_OK) {
                uint32_t si;
                LnvAudioEvent ev;
                LnvResult ar = lnv_audio_after_reopen_(output);
                if (ar != LNV_OK) result = ar;
                for (si = 0u; si < LNV_AUDIO_MAX_STREAMS; si++) {
                    LnvAudioStreamRt_ *srt = (LnvAudioStreamRt_ *)lnv_atomic_load_ptr(&output->streams[si].rt_ptr,
                                                                                      LNV_ORDER_RELAXED);
                    if (srt != NULL) srt->owner_disconnected_paused = false;
                }
                output->disconnected = false;
                memset(&ev, 0, sizeof(ev));
                ev.kind = LNV_AUDIO_EVENT_DEVICE_SWITCHED;
                if (!lnv_audio_dispatch_event_(output, &ev)) return result;
            } else {
                LnvAudioEvent ev;
                if (!output->resampler_reconfig_pending) {
                    lnv_atomic_store_ptr(&output->active_graph, output->owner_graph, LNV_ORDER_RELEASE);
                }
                lnv_audio_pause_all_streams_on_disconnect_(output);
                output->disconnected = true;
                memset(&ev, 0, sizeof(ev));
                ev.kind = LNV_AUDIO_EVENT_DEVICE_DISCONNECTED;
                ev.value = (uint64_t)rr;
                if (!lnv_audio_dispatch_event_(output, &ev)) return result;
            }
        } else {
            LnvAudioEvent ev;
            lnv_audio_pause_all_streams_on_disconnect_(output);
            output->disconnected = true;
            memset(&ev, 0, sizeof(ev));
            ev.kind = LNV_AUDIO_EVENT_DEVICE_DISCONNECTED;
            if (!lnv_audio_dispatch_event_(output, &ev)) return result;
        }
    }

    /* 4. Handle system default device switch (STANDARD + follow_default_device). */
    sw = lnv_atomic_exchange_u32(&output->backend_default_changed, 0u, LNV_ORDER_ACQ_REL);
    if (sw != 0u && output->desc.mode == LNV_AUDIO_MODE_STANDARD
        && output->desc.follow_default_device && !output->has_device_id) {
        LnvResult rr;
        lnv_atomic_store_ptr(&output->active_graph, NULL, LNV_ORDER_RELEASE);
        rr = output->engine->backend->output_reopen(output, NULL, lnv_audio_reopen_spec_(output));
        if (rr == LNV_OK) {
            LnvAudioEvent ev;
            LnvResult ar = lnv_audio_after_reopen_(output);
            if (ar != LNV_OK) result = ar;
            memset(&ev, 0, sizeof(ev));
            ev.kind = LNV_AUDIO_EVENT_DEVICE_SWITCHED;
            if (!lnv_audio_dispatch_event_(output, &ev)) return result;
        } else {
            if (!output->resampler_reconfig_pending) {
                lnv_atomic_store_ptr(&output->active_graph, output->owner_graph, LNV_ORDER_RELEASE);
            }
        }
    }

    /* 5. Drain RT events and dispatch synchronously on owner thread. */
    while (lnv_spsc_ring_pop(&output->rt_event_ring, &rev)) {
        LnvAudioEvent ev;
        ev.kind = rev.kind;
        ev.stream.id = rev.stream_id;
        ev.value = rev.value;
        if (!lnv_audio_dispatch_event_(output, &ev)) return result;
    }

    return result;
}

LnvResult lnv_audio_output_poll(LnvAudioOutput *output)
{
    LnvResult r;

    if (output == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (!lnv_audio_check_output_thread_(output)) return LNV_ERR_WRONG_THREAD;

    output->poll_depth++;
    r = lnv_audio_output_poll_body_(output);
    output->poll_depth--;
    if (output->close_deferred) {
        if (output->poll_depth == 0u) {
            /* on_event closed the output: release it now that nothing below us uses it. */
            lnv_audio_output_close_now_(output);
        }
        return LNV_OK;
    }
    return r;
}

LnvResult lnv_audio_output_chain_info(const LnvAudioOutput *output, LnvAudioChainInfo *out_info)
{
    if (output == NULL || out_info == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (!lnv_audio_check_output_thread_(output)) return LNV_ERR_WRONG_THREAD;
    *out_info = output->chain_info;
    return LNV_OK;
}

LnvAudioBus lnv_audio_output_master_bus(const LnvAudioOutput *output)
{
    LnvAudioBus b = { 0u };
    if (output == NULL || !lnv_audio_check_output_thread_(output)) return b;
    if (output->buses[0].occupied && output->buses[0].rt != NULL) {
        b.id = output->buses[0].rt->handle_id;
    }
    return b;
}

LnvResult lnv_audio_output_set_hardware_volume(LnvAudioOutput *output, float volume)
{
    if (output == NULL || !lnv_audio_is_finite_f32_(volume) || volume < 0.0f || volume > 1.0f) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    if (!lnv_audio_check_output_thread_(output)) return LNV_ERR_WRONG_THREAD;
    return output->engine->backend->set_hardware_volume(output, volume);
}

LnvResult lnv_audio_output_render_offline(LnvAudioOutput *output, void *out_pcm, uint32_t frame_count)
{
    double nominal_dt_ns;
    double drift_factor;
    int64_t jitter = 0;
    int64_t cb_host_ns;

    if (output == NULL || out_pcm == NULL || frame_count == 0u) return LNV_ERR_INVALID_ARGUMENT;
    if (!lnv_audio_check_output_thread_(output)) return LNV_ERR_WRONG_THREAD;
    if ((output->engine->flags & LNV_AUDIO_ENGINE_OFFLINE) == 0u) return LNV_ERR_PRECONDITION;

    nominal_dt_ns = ((double)frame_count * 1e9) / (double)output->chain_info.device_spec.sample_rate;
    drift_factor = 1.0 + (output->offline_sim_clock_drift_ppm * 1e-6);
    output->offline_host_ns += (int64_t)(nominal_dt_ns * drift_factor);

    if (output->offline_sim_jitter_ns > 0) {
        uint64_t x = output->offline_rng_state;
        x ^= x << 13;
        x ^= x >> 7;
        x ^= x << 17;
        output->offline_rng_state = x;
        jitter = (int64_t)(x % (uint64_t)(output->offline_sim_jitter_ns * 2 + 1)) - output->offline_sim_jitter_ns;
    }
    cb_host_ns = output->offline_host_ns + jitter;
    if (cb_host_ns < 0) cb_host_ns = 0;

    lnv_audio_rt_render_(output, out_pcm, frame_count, cb_host_ns, output->offline_sim_latency_ns);
    return LNV_OK;
}

/* ==== Stream API (RFC-0012 §5.3) ============================================================= */

static LnvAudioStreamRt_ *lnv_audio_lookup_stream_owner_(const LnvAudioOutput *output, LnvAudioStream stream)
{
    uint32_t slot;
    uint32_t gen;
    if (stream.id == 0u || lnv_audio_handle_tag_(stream.id) != LNV_HANDLE_TAG_AUDIO_STREAM) {
        return NULL;
    }
    slot = lnv_audio_handle_slot_(stream.id);
    gen = lnv_audio_handle_gen_(stream.id);
    if (slot >= LNV_AUDIO_MAX_STREAMS || !output->streams[slot].occupied) return NULL;
    if (lnv_atomic_load_u32(&output->streams[slot].generation, LNV_ORDER_RELAXED) != gen) return NULL;
    return (LnvAudioStreamRt_ *)lnv_atomic_load_ptr(&output->streams[slot].rt_ptr, LNV_ORDER_RELAXED);
}

static LnvAudioBusRt_ *lnv_audio_lookup_bus_owner_(const LnvAudioOutput *output, LnvAudioBus bus, uint32_t *out_slot)
{
    uint32_t slot;
    uint32_t gen;
    if (bus.id == 0u) {
        if (out_slot != NULL) *out_slot = 0u;
        return output->buses[0].occupied ? output->buses[0].rt : NULL;
    }
    if (lnv_audio_handle_tag_(bus.id) != LNV_HANDLE_TAG_AUDIO_BUS) return NULL;
    slot = lnv_audio_handle_slot_(bus.id);
    gen = lnv_audio_handle_gen_(bus.id);
    if (slot >= LNV_AUDIO_MAX_BUSES || !output->buses[slot].occupied || output->buses[slot].generation != gen) {
        return NULL;
    }
    if (out_slot != NULL) *out_slot = slot;
    return output->buses[slot].rt;
}

LnvResult lnv_audio_stream_create(LnvAudioOutput *output, const LnvAudioStreamDesc *desc,
                                  LnvAudioStream *out_stream)
{
    LnvAudioStreamDesc d;
    uint32_t bus_slot = 0u;
    uint32_t free_slot = UINT32_MAX;
    uint32_t live_streams = 0u;
    uint32_t i;
    uint32_t cap_frames;
    size_t ring_bytes;
    LnvAudioStreamRt_ *rt = NULL;
    uint32_t new_gen;
    LnvResult r;

    if (output == NULL || out_stream == NULL) return LNV_ERR_INVALID_ARGUMENT;
    out_stream->id = 0u;
    if (!lnv_audio_check_output_thread_(output)) return LNV_ERR_WRONG_THREAD;

    if (desc != NULL) {
        size_t copy_n;
        if (desc->size < sizeof(uint32_t)) {
            return LNV_ERR_INVALID_ARGUMENT;
        }
        d = lnv_audio_stream_desc_default();
        copy_n = desc->size < sizeof(d) ? desc->size : sizeof(d);
        memcpy(&d, desc, copy_n);
        d.size = (uint32_t)sizeof(d);
    } else {
        d = lnv_audio_stream_desc_default();
    }

    if (!lnv_audio_spec_valid_(d.source_spec)
        || !lnv_audio_is_finite_f32_(d.initial_gain) || d.initial_gain < 0.0f
        || !lnv_audio_is_finite_f32_(d.initial_pan) || d.initial_pan < -1.0f || d.initial_pan > 1.0f) {
        return LNV_ERR_INVALID_ARGUMENT;
    }

    if (lnv_audio_lookup_bus_owner_(output, d.bus, &bus_slot) == NULL) {
        return LNV_ERR_STALE_HANDLE;
    }

    for (i = 0u; i < LNV_AUDIO_MAX_STREAMS; i++) {
        if (output->streams[i].occupied) {
            live_streams++;
        } else if (free_slot == UINT32_MAX) {
            free_slot = i;
        }
    }

    if (output->desc.mode == LNV_AUDIO_MODE_BITPERFECT) {
        if (live_streams >= 1u || bus_slot != 0u || d.initial_gain != 1.0f || d.initial_pan != 0.0f) {
            return LNV_ERR_PRECONDITION;
        }
        if (!lnv_audio_bitperfect_specs_compatible_(d.source_spec, output->chain_info.device_spec)) {
            return LNV_ERR_PRECONDITION;
        }
    }
    if (free_slot == UINT32_MAX) return LNV_ERR_LIMIT_EXCEEDED;

    if (d.ring_capacity_frames == 0u) {
        uint32_t ms = (output->desc.mode == LNV_AUDIO_MODE_LOW_LATENCY) ? 40u : 200u;
        cap_frames = (uint32_t)(((uint64_t)d.source_spec.sample_rate * (uint64_t)ms) / 1000u);
        if (cap_frames < 1024u) cap_frames = 1024u;
    } else {
        cap_frames = d.ring_capacity_frames;
        if (cap_frames > (1u << 23)) return LNV_ERR_INVALID_ARGUMENT;
    }
    {
        size_t pow2 = lnv_next_pow2_size((size_t)cap_frames);
        if (pow2 == 0u || pow2 > (size_t)(1u << 24)) return LNV_ERR_INVALID_ARGUMENT;
        cap_frames = (uint32_t)pow2;
    }

    rt = (LnvAudioStreamRt_ *)lnv_alloc(output->alloc, sizeof(LnvAudioStreamRt_), LNV_ALIGNOF(LnvAudioStreamRt_));
    if (rt == NULL) return LNV_ERR_OUT_OF_MEMORY;
    memset(rt, 0, sizeof(*rt));

    rt->slot_index = free_slot;
    lnv_atomic_store_u32(&rt->bus_index, bus_slot, LNV_ORDER_RELAXED);
    rt->source_spec = d.source_spec;
    rt->frame_bytes = lnv_audio_format_bytes_(d.source_spec.format) * d.source_spec.channels;
    rt->ring_cap_frames = cap_frames;
    rt->ring_mask = cap_frames - 1u;
    rt->owner_gain_target = d.initial_gain;
    rt->owner_pan = d.initial_pan;
    rt->owner_seek_gen_counter = 1u;
    rt->rt_state = LNV_AUDIO_STREAM_STOPPED;
    rt->rt_fade_in = 1.0f;
    rt->rt_gain_current = d.initial_gain;
    rt->rt_gain_target = d.initial_gain;
    rt->rt_pan = d.initial_pan;
    rt->rt_sim_rate = 1.0f;
    rt->rt_generation = 1u;
    lnv_atomic_store_u32(&rt->snap_state, LNV_AUDIO_STREAM_STOPPED, LNV_ORDER_RELAXED);
    lnv_atomic_store_u32(&rt->snap_generation, 1u, LNV_ORDER_RELAXED);
    lnv_atomic_store_u64(&rt->eos_write_pos, UINT64_MAX, LNV_ORDER_RELAXED);
    rt->owner_last_state = LNV_AUDIO_STREAM_STOPPED;
    rt->owner_last_generation = 1u;

    if (lnv_mul_overflow_size((size_t)cap_frames, (size_t)rt->frame_bytes, &ring_bytes)) {
        lnv_audio_free_stream_rt_(output->alloc, rt);
        return LNV_ERR_OUT_OF_MEMORY;
    }
    rt->pcm_ring = (unsigned char *)lnv_alloc(output->alloc, ring_bytes, LNV_CACHE_LINE);
    if (rt->pcm_ring == NULL) {
        lnv_audio_free_stream_rt_(output->alloc, rt);
        return LNV_ERR_OUT_OF_MEMORY;
    }
    memset(rt->pcm_ring, 0, ring_bytes);

    if (output->desc.mode != LNV_AUDIO_MODE_BITPERFECT
        && d.source_spec.sample_rate != output->chain_info.device_spec.sample_rate) {
        size_t rbuf_bytes;
        r = lnv_audio_resampler_create_(output->alloc, d.source_spec.channels,
                                        d.source_spec.sample_rate, output->chain_info.device_spec.sample_rate,
                                        LNV_AUDIO_RESAMPLER_QUALITY, &rt->resampler);
        if (r != LNV_OK) {
            lnv_audio_free_stream_rt_(output->alloc, rt);
            return r;
        }
        rt->resampler_latency_frames = lnv_audio_resampler_input_latency_(rt->resampler);
        if (lnv_mul_overflow_size((size_t)LNV_AUDIO_MAX_RT_BLOCK_FRAMES,
                                  (size_t)d.source_spec.channels * sizeof(float), &rbuf_bytes)) {
            lnv_audio_free_stream_rt_(output->alloc, rt);
            return LNV_ERR_OUT_OF_MEMORY;
        }
        rt->resample_in_cap = LNV_AUDIO_MAX_RT_BLOCK_FRAMES; /* first: one of the two may have to be freed */
        rt->resample_out_cap = LNV_AUDIO_MAX_RT_BLOCK_FRAMES;
        rt->resample_in_buf = (float *)lnv_alloc(output->alloc, rbuf_bytes, 16u);
        rt->resample_out_buf = (float *)lnv_alloc(output->alloc, rbuf_bytes, 16u);
        if (rt->resample_in_buf == NULL || rt->resample_out_buf == NULL) {
            lnv_audio_free_stream_rt_(output->alloc, rt);
            return LNV_ERR_OUT_OF_MEMORY;
        }
    }

    new_gen = output->streams[free_slot].last_gen + 1u;
    if (new_gen == 0u || new_gen > LNV_HANDLE_MAX_GENERATION) new_gen = 1u;
    output->streams[free_slot].last_gen = new_gen;
    rt->handle_id = lnv_audio_handle_make_(free_slot, new_gen, LNV_HANDLE_TAG_AUDIO_STREAM);

    output->streams[free_slot].occupied = true;
    lnv_atomic_store_ptr(&output->streams[free_slot].rt_ptr, rt, LNV_ORDER_RELEASE);
    lnv_atomic_store_u32(&output->streams[free_slot].generation, new_gen, LNV_ORDER_RELEASE);

    r = lnv_audio_swap_graph_(output, true);
    if (r != LNV_OK) {
        output->streams[free_slot].occupied = false;
        lnv_atomic_store_u32(&output->streams[free_slot].generation, 0u, LNV_ORDER_RELEASE);
        lnv_atomic_store_ptr(&output->streams[free_slot].rt_ptr, NULL, LNV_ORDER_RELEASE);
        lnv_audio_free_stream_rt_(output->alloc, rt);
        return r;
    }

    out_stream->id = rt->handle_id;
    return LNV_OK;
}

/* `prev` was reset, stopped or destroyed: no stream waits for it any more. The RT thread finds out by itself. */
static void lnv_audio_forget_followers_(LnvAudioOutput *output, uint64_t prev_id)
{
    uint32_t i;
    for (i = 0u; i < LNV_AUDIO_MAX_STREAMS; i++) {
        LnvAudioStreamRt_ *rt = (LnvAudioStreamRt_ *)lnv_atomic_load_ptr(&output->streams[i].rt_ptr, LNV_ORDER_RELAXED);
        if (rt != NULL && rt->owner_follow_prev == prev_id) rt->owner_follow_prev = 0u;
    }
}

void lnv_audio_stream_destroy(LnvAudioOutput *output, LnvAudioStream stream)
{
    LnvAudioStreamRt_ *rt;
    uint32_t slot;
    LnvResult sr;

    if (output == NULL || stream.id == 0u) return;
    LNV_ASSERT(lnv_audio_check_output_thread_(output) && "lnv_audio_stream_destroy called off owner-thread");

    rt = lnv_audio_lookup_stream_owner_(output, stream);
    if (rt == NULL) return;
    slot = rt->slot_index;

    LNV_ASSERT(lnv_atomic_load_u32(&rt->feeder_in_flight, LNV_ORDER_ACQUIRE) == 0u
               && "feeder thread still active during lnv_audio_stream_destroy");

    output->streams[slot].occupied = false;
    lnv_atomic_store_u32(&output->streams[slot].generation, 0u, LNV_ORDER_RELEASE);
    lnv_atomic_store_ptr(&output->streams[slot].rt_ptr, NULL, LNV_ORDER_RELEASE);
    lnv_audio_forget_followers_(output, stream.id);

    /* Detach any DSP nodes attached to this stream (zero-alloc intrusive pending list). */
    {
        uint32_t j;
        for (j = 0u; j < LNV_AUDIO_MAX_DSPS; j++) {
            if (output->dsps[j].occupied && output->dsps[j].rt != NULL
                && output->dsps[j].rt->attached_to_stream
                && output->dsps[j].rt->target_handle_id == stream.id) {
                LnvAudioDspRt_ *drt = output->dsps[j].rt;
                output->dsps[j].occupied = false;
                output->dsps[j].rt = NULL;
                drt->retire_epoch = UINT64_MAX;
                drt->retire_next = output->pending_retire_dsps;
                output->pending_retire_dsps = drt;
            }
        }
    }

    /* ZERO heap allocations on destroy: use pre-allocated snapshot pool + intrusive lists! */
    sr = lnv_audio_swap_graph_(output, false);
    if (sr == LNV_OK) {
        rt->retire_epoch = output->owner_graph->epoch;
        rt->retire_next = output->retire_streams;
        output->retire_streams = rt;
    } else {
        /* Pool temporarily busy: keep rt alive until next poll swaps a new snapshot. */
        rt->retire_epoch = UINT64_MAX;
        rt->retire_next = output->pending_retire_streams;
        output->pending_retire_streams = rt;
    }
}

static LnvResult lnv_audio_post_stream_cmd_(LnvAudioOutput *output, LnvAudioStream stream,
                                            LnvAudioCmdKind_ kind, float f32_arg, uint32_t u32_arg)
{
    LnvAudioStreamRt_ *rt;
    LnvAudioCmd_ cmd;
    if (output == NULL || stream.id == 0u) return LNV_ERR_INVALID_ARGUMENT;
    if (!lnv_audio_check_output_thread_(output)) return LNV_ERR_WRONG_THREAD;
    rt = lnv_audio_lookup_stream_owner_(output, stream);
    if (rt == NULL) return LNV_ERR_STALE_HANDLE;

    memset(&cmd, 0, sizeof(cmd));
    cmd.kind = kind;
    cmd.target_id = stream.id;
    cmd.f32_arg = f32_arg;
    cmd.u32_arg = u32_arg;
    /* STOP drops what is in the ring now, not what is written after it, which may be the start of a new track. */
    cmd.u64_arg = lnv_atomic_load_u64(&rt->write_pos, LNV_ORDER_ACQUIRE);
    if (kind == LNV_AUDIO_CMD_PLAY) cmd.u32_arg = lnv_audio_stream_waits_(rt) ? 1u : 0u;
    if (!lnv_audio_command_(output, &cmd)) return LNV_ERR_BUSY;
    if (kind == LNV_AUDIO_CMD_STOP) {
        rt->owner_resets++;
        rt->owner_count_base = cmd.u64_arg;
        rt->owner_follow_prev = 0u;
        lnv_audio_forget_followers_(output, stream.id);
    }
    return LNV_OK;
}

LnvResult lnv_audio_stream_play(LnvAudioOutput *output, LnvAudioStream stream)
{
    LnvAudioStreamRt_ *rt;
    LnvResult r = lnv_audio_post_stream_cmd_(output, stream, LNV_AUDIO_CMD_PLAY, 0.0f, 0u);
    if (r == LNV_OK) {
        rt = lnv_audio_lookup_stream_owner_(output, stream);
        if (rt != NULL) {
            rt->owner_disconnected_paused = false;
            rt->owner_goes_on = false;
        }
        if (output->engine->sleeps) lnv_audio_session_play_(output);
    }
    return r;
}

LnvResult lnv_audio_stream_pause(LnvAudioOutput *output, LnvAudioStream stream)
{
    const LnvResult r = lnv_audio_post_stream_cmd_(output, stream, LNV_AUDIO_CMD_PAUSE, 0.0f, 0u);
    LnvAudioStreamRt_ *rt = r == LNV_OK ? lnv_audio_lookup_stream_owner_(output, stream) : NULL;
    if (rt != NULL) rt->owner_goes_on = false;
    return r;
}

LnvResult lnv_audio_stream_stop(LnvAudioOutput *output, LnvAudioStream stream)
{
    LnvAudioStreamRt_ *rt;
    LnvResult r = lnv_audio_post_stream_cmd_(output, stream, LNV_AUDIO_CMD_STOP, 0.0f, 0u);
    if (r == LNV_OK) {
        rt = lnv_audio_lookup_stream_owner_(output, stream);
        if (rt != NULL) {
            lnv_atomic_store_u64(&rt->eos_write_pos, UINT64_MAX, LNV_ORDER_RELEASE);
            rt->owner_has_pending_seek = false;
            rt->owner_disconnected_paused = false;
            rt->owner_goes_on = false;
        }
    }
    return r;
}

LnvResult lnv_audio_stream_seek_reset(LnvAudioOutput *output, LnvAudioStream stream, int64_t content_ns)
{
    LnvAudioStreamRt_ *rt;
    LnvAudioCmd_ cmd;
    uint64_t flush_to;
    uint64_t prev_eos;
    uint32_t new_gen;

    if (output == NULL || stream.id == 0u || content_ns < 0) return LNV_ERR_INVALID_ARGUMENT;
    if (!lnv_audio_check_output_thread_(output)) return LNV_ERR_WRONG_THREAD;
    rt = lnv_audio_lookup_stream_owner_(output, stream);
    if (rt == NULL) return LNV_ERR_STALE_HANDLE;

    /* RFC-0012 §2.2 race-free seek: latch current write_pos BEFORE feeder pushes new-position frames. */
    flush_to = lnv_atomic_load_u64(&rt->write_pos, LNV_ORDER_ACQUIRE);
    /* EOS must be cleared before the RT thread can see SEEK_FLUSH; restored below if the post fails. */
    prev_eos = lnv_atomic_exchange_u64(&rt->eos_write_pos, UINT64_MAX, LNV_ORDER_ACQ_REL);

    /* Owner-only monotonic seek generation; NEVER writes RT-owned snap_seq / snap_* fields! */
    new_gen = rt->owner_seek_gen_counter + 1u;
    if (new_gen == 0u) new_gen = 1u;

    memset(&cmd, 0, sizeof(cmd));
    cmd.kind = LNV_AUDIO_CMD_SEEK_FLUSH;
    cmd.target_id = stream.id;
    cmd.u64_arg = flush_to;
    cmd.i64_arg = content_ns;
    cmd.u32_arg = new_gen;
    if (!lnv_audio_command_(output, &cmd)) {
        uint64_t expected = UINT64_MAX;
        (void)lnv_atomic_cas_u64(&rt->eos_write_pos, &expected, prev_eos, LNV_ORDER_RELEASE);
        return LNV_ERR_BUSY;
    }

    rt->owner_resets++;
    rt->owner_count_base = flush_to;
    lnv_audio_forget_followers_(output, stream.id);
    rt->owner_seek_gen_counter = new_gen;
    rt->owner_has_pending_seek = true;
    rt->owner_pending_seek_gen = new_gen;
    rt->owner_pending_seek_ns = content_ns;
    return LNV_OK;
}

LnvResult lnv_audio_stream_set_gain(LnvAudioOutput *output, LnvAudioStream stream, float linear_gain)
{
    LnvResult r;
    LnvAudioStreamRt_ *rt;
    if (output == NULL || stream.id == 0u || !lnv_audio_is_finite_f32_(linear_gain) || linear_gain < 0.0f) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    if (!lnv_audio_check_output_thread_(output)) return LNV_ERR_WRONG_THREAD;
    if (output->desc.mode == LNV_AUDIO_MODE_BITPERFECT && linear_gain != 1.0f) {
        return LNV_ERR_PRECONDITION;
    }
    r = lnv_audio_post_stream_cmd_(output, stream, LNV_AUDIO_CMD_STREAM_GAIN, linear_gain, 0u);
    if (r == LNV_OK) {
        rt = lnv_audio_lookup_stream_owner_(output, stream);
        if (rt != NULL) rt->owner_gain_target = linear_gain;
        lnv_audio_refresh_chain_dsp_metrics_(output);
    }
    return r;
}

LnvResult lnv_audio_stream_set_pan(LnvAudioOutput *output, LnvAudioStream stream, float pan)
{
    LnvResult r;
    LnvAudioStreamRt_ *rt;
    if (output == NULL || stream.id == 0u || !lnv_audio_is_finite_f32_(pan) || pan < -1.0f || pan > 1.0f) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    if (!lnv_audio_check_output_thread_(output)) return LNV_ERR_WRONG_THREAD;
    if (output->desc.mode == LNV_AUDIO_MODE_BITPERFECT && pan != 0.0f) {
        return LNV_ERR_PRECONDITION;
    }
    r = lnv_audio_post_stream_cmd_(output, stream, LNV_AUDIO_CMD_STREAM_PAN, pan, 0u);
    if (r == LNV_OK) {
        rt = lnv_audio_lookup_stream_owner_(output, stream);
        if (rt != NULL) rt->owner_pan = pan;
        lnv_audio_refresh_chain_dsp_metrics_(output);
    }
    return r;
}

LnvResult lnv_audio_stream_set_muted(LnvAudioOutput *output, LnvAudioStream stream, bool muted)
{
    if (output == NULL || stream.id == 0u) return LNV_ERR_INVALID_ARGUMENT;
    if (!lnv_audio_check_output_thread_(output)) return LNV_ERR_WRONG_THREAD;
    return lnv_audio_post_stream_cmd_(output, stream, LNV_AUDIO_CMD_STREAM_MUTED, 0.0f, muted ? 1u : 0u);
}

LnvResult lnv_audio_stream_position(const LnvAudioOutput *output, LnvAudioStream stream,
                                    LnvAudioPosition *out_pos)
{
    LnvAudioOutput *mut_out = (LnvAudioOutput *)(uintptr_t)output;
    LnvAudioStreamRt_ *rt;
    uint64_t s1 = 0u, s2 = 0u;
    LnvAudioStreamState st = LNV_AUDIO_STREAM_STOPPED;
    uint64_t frames_played = 0u;
    int64_t snap_content = 0;
    uint64_t underruns = 0u;
    uint32_t gen = 1u;
    float rate = 0.0f;
    int64_t now_h;
    uint32_t tries = 0u;

    if (output == NULL || stream.id == 0u || out_pos == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (!lnv_audio_check_output_thread_(output)) return LNV_ERR_WRONG_THREAD;
    rt = lnv_audio_lookup_stream_owner_(output, stream);
    if (rt == NULL) return LNV_ERR_STALE_HANDLE;

    /* Sync latest RT clock snapshot into LnvClockMap before evaluating. */
    lnv_audio_sync_clock_map_(mut_out);

    /* Single-writer seqlock read (relaxed atomic payload loads + acquire fence). If no consistent snapshot
       is read within the retry budget (RT writer preempted mid-update), use the last consistent one. */
    for (tries = 0u; tries < 64u; tries++) {
        s1 = lnv_atomic_load_u64(&rt->snap_seq, LNV_ORDER_ACQUIRE);
        if ((s1 & 1u) != 0u) {
            lnv_cpu_relax();
            continue;
        }
        st = (LnvAudioStreamState)lnv_atomic_load_u32(&rt->snap_state, LNV_ORDER_RELAXED);
        frames_played = lnv_atomic_load_u64(&rt->snap_frames_played, LNV_ORDER_RELAXED);
        snap_content = (int64_t)lnv_atomic_load_u64(&rt->snap_content_ns, LNV_ORDER_RELAXED);
        underruns = lnv_atomic_load_u64(&rt->snap_underrun_count, LNV_ORDER_RELAXED);
        gen = lnv_atomic_load_u32(&rt->snap_generation, LNV_ORDER_RELAXED);
        rate = lnv_audio_u32_to_f32_(lnv_atomic_load_u32(&rt->snap_playback_rate_bits, LNV_ORDER_RELAXED));
        lnv_atomic_thread_fence(LNV_ORDER_ACQUIRE);
        s2 = lnv_atomic_load_u64(&rt->snap_seq, LNV_ORDER_RELAXED);
        if (s1 == s2) break;
    }
    if (tries < 64u) {
        rt->owner_last_state = st;
        rt->owner_last_frames_played = frames_played;
        rt->owner_last_content_ns = snap_content;
        rt->owner_last_underrun_count = underruns;
        rt->owner_last_generation = gen;
        rt->owner_last_rate = rate;
    } else {
        st = rt->owner_last_state;
        frames_played = rt->owner_last_frames_played;
        snap_content = rt->owner_last_content_ns;
        underruns = rt->owner_last_underrun_count;
        gen = rt->owner_last_generation;
        rate = rt->owner_last_rate;
    }

    now_h = ((output->engine->flags & LNV_AUDIO_ENGINE_OFFLINE) != 0u)
        ? output->offline_host_ns
        : lnv_time_now_ns();
    memset(out_pos, 0, sizeof(*out_pos));
    out_pos->host_time_ns = now_h;
    if (output->asleep) now_h = output->asleep_ns;       /* nothing has been heard since */
    out_pos->frames_played = frames_played;
    out_pos->device_latency_ns = output->last_device_latency_ns;
    out_pos->dsp_latency_ns = output->last_dsp_latency_ns;
    out_pos->clock_residual_ns = output->clock_map.residual_ns;
    out_pos->underrun_count = underruns;

    if (output->disconnected && rt->owner_disconnected_paused) {
        st = LNV_AUDIO_STREAM_PAUSED;
    }
    out_pos->state = st;

    /* Pending owner-side seek not yet observed in RT snapshot: report pending target cleanly. */
    if (rt->owner_has_pending_seek) {
        if ((int32_t)(gen - rt->owner_pending_seek_gen) >= 0) {
            rt->owner_has_pending_seek = false;
        } else {
            /* The reset wakes a stream that had come to its end. */
            if (st == LNV_AUDIO_STREAM_DRAINING || st == LNV_AUDIO_STREAM_ENDED) st = LNV_AUDIO_STREAM_PLAYING;
            out_pos->state = st;
            out_pos->content_ns = rt->owner_pending_seek_ns;
            out_pos->generation = rt->owner_pending_seek_gen
                                + output->clock_generation_offset
                                + output->clock_map.generation;
            out_pos->playback_rate = st == LNV_AUDIO_STREAM_PLAYING && !output->asleep ? rate : 0.0f;
            return LNV_OK;
        }
    }

    out_pos->generation = gen + output->clock_generation_offset + output->clock_map.generation;

    /* A paused or ended stream is still heard until the device has played what was rendered before. */
    if (st != LNV_AUDIO_STREAM_STOPPED && output->clock_map_seeded) {
        uint32_t dev_rate = output->chain_info.device_spec.sample_rate;
        double d_rendered = lnv_clock_map_from_h(&output->clock_map, now_h);
        double lat_frames = ((double)output->last_device_latency_ns * (double)dev_rate) / 1e9;
        double d_audible = d_rendered - lat_frames;
        uint64_t hseq = lnv_atomic_load_u64(&rt->hist_write_seq, LNV_ORDER_ACQUIRE);
        /* Scan at most CAP - 1 entries so we never read the slot RT is about to overwrite next. */
        uint64_t max_scan = (uint64_t)(LNV_AUDIO_CLOCK_HIST_CAP - 1u);
        uint64_t count = hseq < max_scan ? hseq : max_scan;
        bool found_match = false;
        bool found_any = false;
        uint64_t best_frame = 0u;
        int64_t best_content_ns = 0;
        float best_rate = 0.0f;
        uint64_t earliest_frame = 0u;
        int64_t earliest_content_ns = 0;
        float earliest_rate = 0.0f;
        uint64_t k;

        for (k = 0u; k < count; k++) {
            uint64_t entry_seq = hseq - 1u - k;
            uint64_t idx = entry_seq & (uint64_t)LNV_AUDIO_CLOCK_HIST_MASK;
            const LnvAudioClockEntry_ *ep = &rt->hist[idx];
            uint64_t e_frame = lnv_atomic_load_u64(&ep->device_frame_start, LNV_ORDER_RELAXED);
            int64_t e_content = (int64_t)lnv_atomic_load_u64(&ep->source_content_ns, LNV_ORDER_RELAXED);
            float e_rate = lnv_audio_u32_to_f32_(lnv_atomic_load_u32(&ep->playback_rate_bits, LNV_ORDER_RELAXED));
            uint32_t e_gen = lnv_atomic_load_u32(&ep->generation, LNV_ORDER_RELAXED);
            uint64_t hseq_after;

            /* Re-check hist_write_seq to ensure RT did not wrap around and overwrite this slot. */
            lnv_atomic_thread_fence(LNV_ORDER_ACQUIRE);
            hseq_after = lnv_atomic_load_u64(&rt->hist_write_seq, LNV_ORDER_RELAXED);
            if (hseq_after - entry_seq >= (uint64_t)LNV_AUDIO_CLOCK_HIST_CAP) {
                break;
            }
            if (e_gen != gen) break;
            if (!found_any || e_frame < earliest_frame) {
                earliest_frame = e_frame;
                earliest_content_ns = e_content;
                earliest_rate = e_rate;
                found_any = true;
            }
            if ((double)e_frame <= d_audible) {
                best_frame = e_frame;
                best_content_ns = e_content;
                best_rate = e_rate;
                found_match = true;
                break;
            }
        }

        if (found_match && dev_rate > 0u) {
            double dt_sec = (d_audible - (double)best_frame) / (double)dev_rate;
            int64_t interp = best_content_ns + (int64_t)(dt_sec * 1e9 * (double)best_rate);
            out_pos->content_ns = interp < 0 ? 0 : interp;
            out_pos->playback_rate = best_rate;
        } else if (found_any) {
            out_pos->content_ns = earliest_content_ns < 0 ? 0 : earliest_content_ns;
            out_pos->playback_rate = earliest_rate;
        } else {
            out_pos->content_ns = snap_content < 0 ? 0 : snap_content;
            out_pos->playback_rate = rate;
        }
        if (st != LNV_AUDIO_STREAM_PLAYING && st != LNV_AUDIO_STREAM_DRAINING) {
            /* A lost device leaves its last block as if it were still playing. */
            if (out_pos->content_ns > snap_content) out_pos->content_ns = snap_content < 0 ? 0 : snap_content;
            out_pos->playback_rate = 0.0f;
        }
    } else {
        out_pos->content_ns = snap_content < 0 ? 0 : snap_content;
        out_pos->playback_rate = 0.0f;
    }
    if (output->asleep) out_pos->playback_rate = 0.0f;       /* it plays, but does not come forward */

    return LNV_OK;
}

/* ==== Feeder-Thread Stream Methods (Lock-Free SPSC; RFC-0012 §2.2, §5.3) ===================== */

static LnvAudioStreamRt_ *lnv_audio_acquire_stream_feeder_(const LnvAudioOutput *output, LnvAudioStream stream)
{
    uint32_t slot;
    uint32_t gen;
    LnvAudioStreamRt_ *rt;

    if (output == NULL || stream.id == 0u || lnv_audio_handle_tag_(stream.id) != LNV_HANDLE_TAG_AUDIO_STREAM) {
        return NULL;
    }
    slot = lnv_audio_handle_slot_(stream.id);
    gen = lnv_audio_handle_gen_(stream.id);
    if (slot >= LNV_AUDIO_MAX_STREAMS) return NULL;
    if (lnv_atomic_load_u32(&output->streams[slot].generation, LNV_ORDER_ACQUIRE) != gen) {
        return NULL;
    }
    rt = (LnvAudioStreamRt_ *)lnv_atomic_load_ptr(&output->streams[slot].rt_ptr, LNV_ORDER_ACQUIRE);
    if (rt == NULL || rt->handle_id != stream.id) return NULL;
    lnv_atomic_fetch_add_u32(&rt->feeder_in_flight, 1u, LNV_ORDER_ACQ_REL);
    return rt;
}

static void lnv_audio_release_stream_feeder_(LnvAudioStreamRt_ *rt)
{
    if (rt != NULL) {
        lnv_atomic_fetch_sub_u32(&rt->feeder_in_flight, 1u, LNV_ORDER_RELEASE);
    }
}

uint32_t lnv_audio_stream_writable_frames(const LnvAudioOutput *output, LnvAudioStream stream)
{
    LnvAudioStreamRt_ *rt = lnv_audio_acquire_stream_feeder_(output, stream);
    uint64_t wp;
    uint64_t rp;
    uint64_t used;
    uint32_t avail;

    if (rt == NULL) return 0u;
    wp = lnv_atomic_load_u64(&rt->write_pos, LNV_ORDER_RELAXED);
    rp = lnv_atomic_load_u64(&rt->read_pos, LNV_ORDER_ACQUIRE);
    used = (wp >= rp) ? (wp - rp) : 0u;
    avail = used < (uint64_t)rt->ring_cap_frames ? (uint32_t)((uint64_t)rt->ring_cap_frames - used) : 0u;
    lnv_audio_release_stream_feeder_(rt);
    return avail;
}

LnvResult lnv_audio_stream_write_pcm(LnvAudioOutput *output, LnvAudioStream stream,
                                     const void *pcm, uint32_t frame_count, uint32_t *out_written)
{
    LnvAudioStreamRt_ *rt;
    uint32_t expected = 0u;
    uint64_t wp;
    uint64_t rp;
    uint64_t used;
    uint32_t free_frames;
    uint32_t to_write;

    if (out_written != NULL) *out_written = 0u;
    if (output == NULL || stream.id == 0u || (frame_count > 0u && pcm == NULL)) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    rt = lnv_audio_acquire_stream_feeder_(output, stream);
    if (rt == NULL) return LNV_ERR_STALE_HANDLE;

    if (!lnv_atomic_cas_u32(&rt->feeder_writing, &expected, 1u, LNV_ORDER_ACQ_REL)) {
        lnv_audio_release_stream_feeder_(rt);
        return LNV_ERR_PRECONDITION;
    }

    if (lnv_atomic_load_u64(&rt->eos_write_pos, LNV_ORDER_ACQUIRE) != UINT64_MAX) {
        lnv_atomic_store_u32(&rt->feeder_writing, 0u, LNV_ORDER_RELEASE);
        lnv_audio_release_stream_feeder_(rt);
        return LNV_ERR_PRECONDITION;
    }

    wp = lnv_atomic_load_u64(&rt->write_pos, LNV_ORDER_RELAXED);
    rp = lnv_atomic_load_u64(&rt->read_pos, LNV_ORDER_ACQUIRE);
    used = (wp >= rp) ? (wp - rp) : 0u;
    free_frames = used < (uint64_t)rt->ring_cap_frames ? (uint32_t)((uint64_t)rt->ring_cap_frames - used) : 0u;
    to_write = frame_count < free_frames ? frame_count : free_frames;

    if (to_write > 0u) {
        uint32_t idx = (uint32_t)(wp & (uint64_t)rt->ring_mask);
        uint32_t first = rt->ring_cap_frames - idx;
        if (first > to_write) first = to_write;
        memcpy(rt->pcm_ring + (size_t)idx * (size_t)rt->frame_bytes,
               pcm,
               (size_t)first * (size_t)rt->frame_bytes);
        if (to_write > first) {
            memcpy(rt->pcm_ring,
                   (const unsigned char *)pcm + (size_t)first * (size_t)rt->frame_bytes,
                   (size_t)(to_write - first) * (size_t)rt->frame_bytes);
        }
        lnv_atomic_store_u64(&rt->write_pos, wp + (uint64_t)to_write, LNV_ORDER_RELEASE);
    }

    if (out_written != NULL) *out_written = to_write;
    lnv_atomic_store_u32(&rt->feeder_writing, 0u, LNV_ORDER_RELEASE);
    lnv_audio_release_stream_feeder_(rt);
    return LNV_OK;
}

LnvResult lnv_audio_stream_mark_eos(LnvAudioOutput *output, LnvAudioStream stream)
{
    LnvAudioStreamRt_ *rt;
    uint64_t wp;

    if (output == NULL || stream.id == 0u) return LNV_ERR_INVALID_ARGUMENT;
    rt = lnv_audio_acquire_stream_feeder_(output, stream);
    if (rt == NULL) return LNV_ERR_STALE_HANDLE;

    wp = lnv_atomic_load_u64(&rt->write_pos, LNV_ORDER_ACQUIRE);
    lnv_atomic_store_u64(&rt->eos_write_pos, wp, LNV_ORDER_RELEASE);
    lnv_audio_release_stream_feeder_(rt);
    return LNV_OK;
}

LnvResult lnv_audio_stream_follow(LnvAudioOutput *output, LnvAudioStream next, LnvAudioStream prev,
                                  const LnvAudioStreamFollowDesc *desc)
{
    LnvAudioStreamFollowDesc d = lnv_audio_stream_follow_desc_default();
    LnvAudioStreamRt_ *n;
    LnvAudioStreamRt_ *p;
    LnvAudioStream up;
    LnvAudioCmd_ cmd;
    uint32_t i;

    if (output == NULL || next.id == 0u || prev.id == 0u || next.id == prev.id) return LNV_ERR_INVALID_ARGUMENT;
    if (desc != NULL) {
        if (desc->size < sizeof(uint32_t)) return LNV_ERR_INVALID_ARGUMENT;
        memcpy(&d, desc, desc->size < sizeof(d) ? desc->size : sizeof(d));
    }
    if (d.overlap_ns < 0 || d.overlap_ns > LNV_AUDIO_MAX_OVERLAP_NS || d.curve > LNV_AUDIO_FADE_LINEAR
        || (d.prev_frame == UINT64_MAX && d.overlap_ns != 0)) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    if (!lnv_audio_check_output_thread_(output)) return LNV_ERR_WRONG_THREAD;
    if (output->desc.mode == LNV_AUDIO_MODE_BITPERFECT) return LNV_ERR_PRECONDITION;
    n = lnv_audio_lookup_stream_owner_(output, next);
    p = lnv_audio_lookup_stream_owner_(output, prev);
    if (n == NULL || p == NULL) return LNV_ERR_STALE_HANDLE;
    /* Has it ended since the last reset? One that is still on its way counts. */
    if (lnv_atomic_load_u32(&n->ended_in, LNV_ORDER_ACQUIRE) == n->owner_resets + 1u) return LNV_ERR_PRECONDITION;

    memset(&cmd, 0, sizeof(cmd));
    cmd.kind = LNV_AUDIO_CMD_FOLLOW;
    cmd.target_id = next.id;
    cmd.other_id = prev.id;
    cmd.u64_arg = UINT64_MAX;
    cmd.i64_arg = d.overlap_ns;
    cmd.u32_arg = d.curve;
    if (d.prev_frame != UINT64_MAX) {
        if (d.prev_frame >= UINT64_MAX - p->owner_count_base) return LNV_ERR_INVALID_ARGUMENT;
        cmd.u64_arg = p->owner_count_base + d.prev_frame;
        if (cmd.u64_arg < lnv_atomic_load_u64(&p->read_pos, LNV_ORDER_ACQUIRE)) return LNV_ERR_PRECONDITION;
    }

    /* What `prev` waits for, and so on up: there is no ring yet, so this comes to an end. */
    for (up = prev; up.id != 0u;) {
        const LnvAudioStreamRt_ *rt = lnv_audio_lookup_stream_owner_(output, up);
        up.id = rt != NULL && lnv_audio_stream_waits_(rt) ? rt->owner_follow_prev : 0u;
        if (up.id == next.id) return LNV_ERR_PRECONDITION;
    }
    for (i = 0u; i < LNV_AUDIO_MAX_STREAMS; i++) {
        const LnvAudioStreamRt_ *rt = (const LnvAudioStreamRt_ *)lnv_atomic_load_ptr(&output->streams[i].rt_ptr,
                                                                                    LNV_ORDER_RELAXED);
        if (rt != NULL && rt != n && rt->owner_follow_prev == prev.id && lnv_audio_stream_waits_(rt)) {
            return LNV_ERR_BUSY;
        }
    }

    if (!lnv_audio_command_(output, &cmd)) return LNV_ERR_BUSY;
    n->owner_follow_prev = prev.id;
    n->owner_follow_seq++;
    return LNV_OK;
}

/* ==== Mixing Bus API (RFC-0012 §5.4) ========================================================= */

LnvResult lnv_audio_bus_create(LnvAudioOutput *output, const LnvAudioBusDesc *desc,
                               LnvAudioBus *out_bus)
{
    LnvAudioBusDesc d;
    uint32_t parent_slot = 0u;
    uint32_t free_slot = UINT32_MAX;
    uint32_t i;
    LnvAudioBusRt_ *rt;
    uint32_t new_gen;
    LnvResult r;

    if (output == NULL || out_bus == NULL) return LNV_ERR_INVALID_ARGUMENT;
    out_bus->id = 0u;
    if (!lnv_audio_check_output_thread_(output)) return LNV_ERR_WRONG_THREAD;
    if (output->desc.mode == LNV_AUDIO_MODE_BITPERFECT) return LNV_ERR_PRECONDITION;

    if (desc != NULL) {
        size_t copy_n;
        if (desc->size < sizeof(uint32_t)) {
            return LNV_ERR_INVALID_ARGUMENT;
        }
        d = lnv_audio_bus_desc_default();
        copy_n = desc->size < sizeof(d) ? desc->size : sizeof(d);
        memcpy(&d, desc, copy_n);
        d.size = (uint32_t)sizeof(d);
    } else {
        d = lnv_audio_bus_desc_default();
    }

    if (!lnv_audio_is_finite_f32_(d.initial_gain) || d.initial_gain < 0.0f) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    if (lnv_audio_lookup_bus_owner_(output, d.parent, &parent_slot) == NULL) {
        return LNV_ERR_STALE_HANDLE;
    }

    for (i = 1u; i < LNV_AUDIO_MAX_BUSES; i++) {
        if (!output->buses[i].occupied) {
            free_slot = i;
            break;
        }
    }
    if (free_slot == UINT32_MAX) return LNV_ERR_LIMIT_EXCEEDED;

    if (output->bus_scratch[free_slot] == NULL) {
        size_t scratch_bytes = (size_t)output->scratch_frames * (size_t)LNV_AUDIO_MAX_CHANNELS * sizeof(float);
        output->bus_scratch[free_slot] = (float *)lnv_alloc(output->alloc, scratch_bytes, 16u);
        if (output->bus_scratch[free_slot] == NULL) return LNV_ERR_OUT_OF_MEMORY;
    }

    rt = (LnvAudioBusRt_ *)lnv_alloc(output->alloc, sizeof(LnvAudioBusRt_), LNV_ALIGNOF(LnvAudioBusRt_));
    if (rt == NULL) return LNV_ERR_OUT_OF_MEMORY;
    memset(rt, 0, sizeof(*rt));

    new_gen = output->buses[free_slot].generation + 1u;
    if (new_gen == 0u || new_gen > LNV_HANDLE_MAX_GENERATION) new_gen = 1u;

    rt->slot_index = free_slot;
    lnv_atomic_store_u32(&rt->parent_index, parent_slot, LNV_ORDER_RELAXED);
    rt->handle_id = lnv_audio_handle_make_(free_slot, new_gen, LNV_HANDLE_TAG_AUDIO_BUS);
    rt->owner_gain_target = d.initial_gain;
    rt->gain_current = d.initial_gain;
    rt->gain_target = d.initial_gain;
    rt->active = true;

    output->buses[free_slot].occupied = true;
    output->buses[free_slot].generation = new_gen;
    output->buses[free_slot].rt = rt;

    r = lnv_audio_swap_graph_(output, true);
    if (r != LNV_OK) {
        output->buses[free_slot].occupied = false;
        output->buses[free_slot].rt = NULL;
        lnv_audio_free_bus_rt_(output->alloc, rt);
        return r;
    }

    out_bus->id = rt->handle_id;
    return LNV_OK;
}

void lnv_audio_bus_destroy(LnvAudioOutput *output, LnvAudioBus bus)
{
    uint32_t slot = 0u;
    LnvAudioBusRt_ *rt;
    uint32_t parent_idx;
    uint32_t i;
    LnvResult sr;

    if (output == NULL || bus.id == 0u) return;
    LNV_ASSERT(lnv_audio_check_output_thread_(output) && "lnv_audio_bus_destroy called off owner-thread");

    rt = lnv_audio_lookup_bus_owner_(output, bus, &slot);
    if (rt == NULL || slot == 0u) return;

    parent_idx = lnv_atomic_load_u32(&rt->parent_index, LNV_ORDER_RELAXED);

    /* Re-parent child buses & streams cleanly using relaxed atomics. */
    for (i = 1u; i < LNV_AUDIO_MAX_BUSES; i++) {
        if (output->buses[i].occupied && output->buses[i].rt != NULL
            && lnv_atomic_load_u32(&output->buses[i].rt->parent_index, LNV_ORDER_RELAXED) == slot) {
            lnv_atomic_store_u32(&output->buses[i].rt->parent_index, parent_idx, LNV_ORDER_RELAXED);
        }
    }
    for (i = 0u; i < LNV_AUDIO_MAX_STREAMS; i++) {
        if (output->streams[i].occupied) {
            LnvAudioStreamRt_ *srt = (LnvAudioStreamRt_ *)lnv_atomic_load_ptr(&output->streams[i].rt_ptr,
                                                                               LNV_ORDER_RELAXED);
            if (srt != NULL && lnv_atomic_load_u32(&srt->bus_index, LNV_ORDER_RELAXED) == slot) {
                lnv_atomic_store_u32(&srt->bus_index, parent_idx, LNV_ORDER_RELAXED);
            }
        }
    }

    output->buses[slot].occupied = false;
    output->buses[slot].rt = NULL;

    /* Detach any DSP nodes attached to this sub-bus (zero-alloc intrusive pending list). */
    for (i = 0u; i < LNV_AUDIO_MAX_DSPS; i++) {
        if (output->dsps[i].occupied && output->dsps[i].rt != NULL
            && !output->dsps[i].rt->attached_to_stream
            && output->dsps[i].rt->target_handle_id == bus.id) {
            LnvAudioDspRt_ *drt = output->dsps[i].rt;
            output->dsps[i].occupied = false;
            output->dsps[i].rt = NULL;
            drt->retire_epoch = UINT64_MAX;
            drt->retire_next = output->pending_retire_dsps;
            output->pending_retire_dsps = drt;
        }
    }

    /* Release taps attached to this sub-bus too: otherwise a later bus reusing the slot would be metered
       through the old, still-valid tap handle. */
    for (i = 0u; i < LNV_AUDIO_MAX_TAPS; i++) {
        if (output->taps[i].occupied && output->taps[i].rt != NULL && output->taps[i].rt->bus_index == slot) {
            LnvAudioTapRt_ *trt = output->taps[i].rt;
            output->taps[i].occupied = false;
            output->taps[i].rt = NULL;
            trt->retire_epoch = UINT64_MAX;
            trt->retire_next = output->pending_retire_taps;
            output->pending_retire_taps = trt;
        }
    }

    /* ZERO heap allocations on destroy: snapshot pool + intrusive retirement lists! */
    sr = lnv_audio_swap_graph_(output, false);
    if (sr == LNV_OK) {
        rt->retire_epoch = output->owner_graph->epoch;
        rt->retire_next = output->retire_buses;
        output->retire_buses = rt;
    } else {
        rt->retire_epoch = UINT64_MAX;
        rt->retire_next = output->pending_retire_buses;
        output->pending_retire_buses = rt;
    }
}

LnvResult lnv_audio_bus_set_gain(LnvAudioOutput *output, LnvAudioBus bus, float linear_gain)
{
    LnvAudioBusRt_ *rt;
    LnvAudioCmd_ cmd;
    uint32_t slot = 0u;

    if (output == NULL || bus.id == 0u || !lnv_audio_is_finite_f32_(linear_gain) || linear_gain < 0.0f) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    if (!lnv_audio_check_output_thread_(output)) return LNV_ERR_WRONG_THREAD;
    if (output->desc.mode == LNV_AUDIO_MODE_BITPERFECT && linear_gain != 1.0f) {
        return LNV_ERR_PRECONDITION;
    }
    rt = lnv_audio_lookup_bus_owner_(output, bus, &slot);
    if (rt == NULL) return LNV_ERR_STALE_HANDLE;

    memset(&cmd, 0, sizeof(cmd));
    cmd.kind = LNV_AUDIO_CMD_BUS_GAIN;
    cmd.target_id = bus.id;
    cmd.f32_arg = linear_gain;
    if (!lnv_audio_command_(output, &cmd)) return LNV_ERR_BUSY;
    rt->owner_gain_target = linear_gain;
    lnv_audio_refresh_chain_dsp_metrics_(output);
    return LNV_OK;
}

LnvResult lnv_audio_bus_set_muted(LnvAudioOutput *output, LnvAudioBus bus, bool muted)
{
    LnvAudioBusRt_ *rt;
    LnvAudioCmd_ cmd;
    uint32_t slot = 0u;

    if (output == NULL || bus.id == 0u) return LNV_ERR_INVALID_ARGUMENT;
    if (!lnv_audio_check_output_thread_(output)) return LNV_ERR_WRONG_THREAD;
    if (output->desc.mode == LNV_AUDIO_MODE_BITPERFECT) return LNV_ERR_PRECONDITION;
    rt = lnv_audio_lookup_bus_owner_(output, bus, &slot);
    if (rt == NULL) return LNV_ERR_STALE_HANDLE;

    memset(&cmd, 0, sizeof(cmd));
    cmd.kind = LNV_AUDIO_CMD_BUS_MUTED;
    cmd.target_id = bus.id;
    cmd.u32_arg = muted ? 1u : 0u;
    if (!lnv_audio_command_(output, &cmd)) return LNV_ERR_BUSY;
    return LNV_OK;
}

/* ==== Analysis Tap API (RFC-0012 §5.4) ======================================================= */

static LnvAudioTapRt_ *lnv_audio_lookup_tap_owner_(const LnvAudioOutput *output, LnvAudioTap tap, uint32_t *out_slot)
{
    uint32_t slot;
    uint32_t gen;
    if (tap.id == 0u || lnv_audio_handle_tag_(tap.id) != LNV_HANDLE_TAG_AUDIO_TAP) return NULL;
    slot = lnv_audio_handle_slot_(tap.id);
    gen = lnv_audio_handle_gen_(tap.id);
    if (slot >= LNV_AUDIO_MAX_TAPS || !output->taps[slot].occupied || output->taps[slot].generation != gen) {
        return NULL;
    }
    if (out_slot != NULL) *out_slot = slot;
    return output->taps[slot].rt;
}

LnvResult lnv_audio_tap_create(LnvAudioOutput *output, const LnvAudioTapDesc *desc,
                               LnvAudioTap *out_tap)
{
    LnvAudioTapDesc d;
    uint32_t bus_slot = 0u;
    uint32_t free_slot = UINT32_MAX;
    uint32_t i;
    LnvAudioTapRt_ *rt;
    uint32_t new_gen;
    LnvResult r;

    if (output == NULL || out_tap == NULL) return LNV_ERR_INVALID_ARGUMENT;
    out_tap->id = 0u;
    if (!lnv_audio_check_output_thread_(output)) return LNV_ERR_WRONG_THREAD;

    if (desc != NULL) {
        size_t copy_n;
        if (desc->size < sizeof(uint32_t)) {
            return LNV_ERR_INVALID_ARGUMENT;
        }
        d = lnv_audio_tap_desc_default();
        copy_n = desc->size < sizeof(d) ? desc->size : sizeof(d);
        memcpy(&d, desc, copy_n);
        d.size = (uint32_t)sizeof(d);
    } else {
        d = lnv_audio_tap_desc_default();
    }

    if (!lnv_audio_is_finite_f32_(d.smoothing) || d.smoothing < 0.0f || d.smoothing > 0.99f) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    if (d.fft_size != 0u) {
        if (d.fft_size < 512u || d.fft_size > LNV_AUDIO_MAX_FFT_SIZE || !lnv_is_pow2_size((size_t)d.fft_size)
            || d.window > LNV_AUDIO_WINDOW_BLACKMAN_HARRIS) {
            return LNV_ERR_INVALID_ARGUMENT;
        }
    }
    if (lnv_audio_lookup_bus_owner_(output, d.bus, &bus_slot) == NULL) {
        return LNV_ERR_STALE_HANDLE;
    }
    if (output->desc.mode == LNV_AUDIO_MODE_BITPERFECT && bus_slot != 0u) {
        return LNV_ERR_PRECONDITION;
    }

    for (i = 0u; i < LNV_AUDIO_MAX_TAPS; i++) {
        if (!output->taps[i].occupied) {
            free_slot = i;
            break;
        }
    }
    if (free_slot == UINT32_MAX) return LNV_ERR_LIMIT_EXCEEDED;

    rt = (LnvAudioTapRt_ *)lnv_alloc(output->alloc, sizeof(LnvAudioTapRt_), LNV_ALIGNOF(LnvAudioTapRt_));
    if (rt == NULL) return LNV_ERR_OUT_OF_MEMORY;
    memset(rt, 0, sizeof(*rt));

    new_gen = output->taps[free_slot].generation + 1u;
    if (new_gen == 0u || new_gen > LNV_HANDLE_MAX_GENERATION) new_gen = 1u;

    rt->slot_index = free_slot;
    rt->bus_index = bus_slot;
    rt->channels = output->chain_info.device_spec.channels;
    rt->fft_size = d.fft_size;
    rt->window = d.window;
    rt->a_weighting = d.a_weighting;
    rt->smoothing = d.smoothing;
    rt->handle_id = lnv_audio_handle_make_(free_slot, new_gen, LNV_HANDLE_TAG_AUDIO_TAP);

    if (d.fft_size > 0u) {
        size_t cap = (size_t)d.fft_size * 2u;
        size_t bytes;
        if (lnv_mul_overflow_size(cap, (size_t)rt->channels * sizeof(float), &bytes)) {
            lnv_audio_free_tap_rt_(output->alloc, rt);
            return LNV_ERR_OUT_OF_MEMORY;
        }
        rt->sample_ring = (float *)lnv_alloc(output->alloc, bytes, 16u);
        if (rt->sample_ring == NULL) {
            lnv_audio_free_tap_rt_(output->alloc, rt);
            return LNV_ERR_OUT_OF_MEMORY;
        }
        memset(rt->sample_ring, 0, bytes);
        rt->ring_cap_frames = (uint32_t)cap;
        rt->ring_mask = (uint32_t)(cap - 1u);

        r = lnv_audio_fft_create_(output->alloc, d.fft_size,
                                  output->chain_info.device_spec.sample_rate,
                                  d.window, d.a_weighting, d.smoothing, &rt->fft_state);
        if (r != LNV_OK) {
            lnv_audio_free_tap_rt_(output->alloc, rt);
            return r;
        }
    }

    output->taps[free_slot].occupied = true;
    output->taps[free_slot].generation = new_gen;
    output->taps[free_slot].rt = rt;

    r = lnv_audio_swap_graph_(output, true);
    if (r != LNV_OK) {
        output->taps[free_slot].occupied = false;
        output->taps[free_slot].rt = NULL;
        lnv_audio_free_tap_rt_(output->alloc, rt);
        return r;
    }

    out_tap->id = rt->handle_id;
    return LNV_OK;
}

void lnv_audio_tap_destroy(LnvAudioOutput *output, LnvAudioTap tap)
{
    uint32_t slot = 0u;
    LnvAudioTapRt_ *rt;
    LnvResult sr;

    if (output == NULL || tap.id == 0u) return;
    LNV_ASSERT(lnv_audio_check_output_thread_(output) && "lnv_audio_tap_destroy called off owner-thread");

    rt = lnv_audio_lookup_tap_owner_(output, tap, &slot);
    if (rt == NULL) return;

    output->taps[slot].occupied = false;
    output->taps[slot].rt = NULL;

    /* ZERO heap allocations on destroy: snapshot pool + intrusive retirement lists! */
    sr = lnv_audio_swap_graph_(output, false);
    if (sr == LNV_OK) {
        rt->retire_epoch = output->owner_graph->epoch;
        rt->retire_next = output->retire_taps;
        output->retire_taps = rt;
    } else {
        rt->retire_epoch = UINT64_MAX;
        rt->retire_next = output->pending_retire_taps;
        output->pending_retire_taps = rt;
    }
}

static float lnv_linear_to_db_(float lin)
{
    if (lin <= 1e-6f) return -120.0f;
    return 20.0f * log10f(lin);
}

LnvResult lnv_audio_tap_read_meter(LnvAudioOutput *output, LnvAudioTap tap, LnvAudioMeter *out_meter)
{
    LnvAudioTapRt_ *rt;
    uint32_t slot = 0u;
    uint64_t s1 = 0u, s2 = 0u;
    float peaks[LNV_AUDIO_MAX_CHANNELS];
    float rms[LNV_AUDIO_MAX_CHANNELS];
    uint64_t dropped;
    uint32_t c;
    uint32_t tries = 0u;

    if (output == NULL || tap.id == 0u || out_meter == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (!lnv_audio_check_output_thread_(output)) return LNV_ERR_WRONG_THREAD;
    rt = lnv_audio_lookup_tap_owner_(output, tap, &slot);
    if (rt == NULL) return LNV_ERR_STALE_HANDLE;

    memset(peaks, 0, sizeof(peaks));
    memset(rms, 0, sizeof(rms));
    /* Seqlock read; on retry-budget exhaustion fall back to the last consistent meter snapshot. */
    for (tries = 0u; tries < 64u; tries++) {
        s1 = lnv_atomic_load_u64(&rt->meter_seq, LNV_ORDER_ACQUIRE);
        if ((s1 & 1u) != 0u) {
            lnv_cpu_relax();
            continue;
        }
        for (c = 0u; c < LNV_AUDIO_MAX_CHANNELS; c++) {
            peaks[c] = lnv_audio_u32_to_f32_(lnv_atomic_load_u32(&rt->peak_lin_bits[c], LNV_ORDER_RELAXED));
            rms[c] = lnv_audio_u32_to_f32_(lnv_atomic_load_u32(&rt->rms_lin_bits[c], LNV_ORDER_RELAXED));
        }
        lnv_atomic_thread_fence(LNV_ORDER_ACQUIRE);
        s2 = lnv_atomic_load_u64(&rt->meter_seq, LNV_ORDER_RELAXED);
        if (s1 == s2) break;
    }
    if (tries < 64u) {
        memcpy(rt->owner_last_peak_lin, peaks, sizeof(peaks));
        memcpy(rt->owner_last_rms_lin, rms, sizeof(rms));
    } else {
        memcpy(peaks, rt->owner_last_peak_lin, sizeof(peaks));
        memcpy(rms, rt->owner_last_rms_lin, sizeof(rms));
    }

    dropped = lnv_atomic_load_u64(&rt->dropped_frames, LNV_ORDER_RELAXED);

    memset(out_meter, 0, sizeof(*out_meter));
    out_meter->channels = rt->channels;
    out_meter->dropped_frames = dropped;
    for (c = 0u; c < LNV_AUDIO_MAX_CHANNELS; c++) {
        out_meter->peak_db[c] = (c < rt->channels) ? lnv_linear_to_db_(peaks[c]) : -120.0f;
        out_meter->rms_db[c] = (c < rt->channels) ? lnv_linear_to_db_(rms[c]) : -120.0f;
    }
    return LNV_OK;
}

/* ==== DSP Node API (T3-AUD-02, RFC-0012 §5.4, ADR-0014) ====================================== */

static LnvAudioDspRt_ *lnv_audio_lookup_dsp_owner_(const LnvAudioOutput *output, LnvAudioDsp dsp, uint32_t *out_slot)
{
    uint32_t slot;
    uint32_t gen;
    if (dsp.id == 0u || lnv_audio_handle_tag_(dsp.id) != LNV_HANDLE_TAG_AUDIO_DSP) return NULL;
    slot = lnv_audio_handle_slot_(dsp.id);
    gen = lnv_audio_handle_gen_(dsp.id);
    if (slot >= LNV_AUDIO_MAX_DSPS || !output->dsps[slot].occupied || output->dsps[slot].generation != gen) {
        return NULL;
    }
    if (out_slot != NULL) *out_slot = slot;
    return output->dsps[slot].rt;
}

static void lnv_audio_retire_dsp_blob_(LnvAudioOutput *output,
                                       LnvAudioDspRetireBlob_ *node,
                                       void (*free_fn)(const LnvAllocator *, void *),
                                       void *ptr)
{
    uint64_t cb_seq;
    if (output == NULL || node == NULL || free_fn == NULL || ptr == NULL) return;
    /* Owner published new pointer with SEQ_CST before calling here; wait +2 callbacks so any
     * in-flight RT callback that observed the old pointer is guaranteed to have exited. */
    cb_seq = lnv_atomic_load_u64(&output->rt_callback_seq, LNV_ORDER_SEQ_CST);
    node->retire_cb_seq = cb_seq + 2u;
    node->free_fn = free_fn;
    node->ptr = ptr;
    node->next = output->retire_dsp_blobs;
    output->retire_dsp_blobs = node;
}

LnvResult lnv_audio_dsp_create(LnvAudioOutput *output, const LnvAudioDspDesc *desc,
                               LnvAudioDsp *out_dsp)
{
    LnvAudioDspDesc d;
    bool attach_stream;
    uint64_t target_id = 0u;
    uint32_t target_slot = 0u;
    uint32_t target_channels = 0u;
    uint32_t dev_rate;
    LnvAudioStreamRt_ *target_stream_rt = NULL;
    uint32_t attached_count = 0u;
    bool has_stretch = false;
    uint32_t free_slot = UINT32_MAX;
    uint32_t i;
    LnvAudioDspRt_ *rt = NULL;
    uint32_t new_gen;
    LnvResult r;

    if (out_dsp != NULL) out_dsp->id = 0u;
    if (output == NULL || desc == NULL || out_dsp == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (!lnv_audio_check_output_thread_(output)) return LNV_ERR_WRONG_THREAD;
    if (output->desc.mode == LNV_AUDIO_MODE_BITPERFECT) return LNV_ERR_PRECONDITION;

    {
        size_t copy_n;
        if (desc->size < sizeof(uint32_t)) {
            return LNV_ERR_INVALID_ARGUMENT;
        }
        d = lnv_audio_dsp_desc_default();
        copy_n = desc->size < sizeof(d) ? desc->size : sizeof(d);
        memcpy(&d, desc, copy_n);
        d.size = (uint32_t)sizeof(d);
    }

    if (d.kind < LNV_AUDIO_DSP_EQ || d.kind > LNV_AUDIO_DSP_STRETCH) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    /* Exactly one of stream or bus must be non-null (RFC-0012 §5.4). */
    if ((d.stream.id != 0u) == (d.bus.id != 0u)) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    attach_stream = (d.stream.id != 0u);

    if (d.kind == LNV_AUDIO_DSP_STRETCH) {
#if !defined(LNV_AUDIO_HAS_STRETCH)
        return LNV_ERR_UNSUPPORTED;
#else
        if (output->desc.mode != LNV_AUDIO_MODE_STANDARD && output->desc.mode != LNV_AUDIO_MODE_CREATIVE) {
            return LNV_ERR_PRECONDITION;
        }
#endif
    }
    if (d.kind == LNV_AUDIO_DSP_EQ) {
        if (d.eq_band_count == 0u || d.eq_band_count > LNV_AUDIO_MAX_EQ_BANDS) {
            return LNV_ERR_INVALID_ARGUMENT;
        }
    }

    dev_rate = output->chain_info.device_spec.sample_rate;
    if (attach_stream) {
        target_stream_rt = lnv_audio_lookup_stream_owner_(output, d.stream);
        if (target_stream_rt == NULL) return LNV_ERR_STALE_HANDLE;
        target_id = target_stream_rt->handle_id;
        target_slot = target_stream_rt->slot_index;
        target_channels = target_stream_rt->source_spec.channels;
    } else {
        LnvAudioBusRt_ *brt = lnv_audio_lookup_bus_owner_(output, d.bus, &target_slot);
        if (brt == NULL) return LNV_ERR_STALE_HANDLE;
        target_id = brt->handle_id;
        target_channels = output->chain_info.device_spec.channels;
    }

    for (i = 0u; i < LNV_AUDIO_MAX_DSPS; i++) {
        if (output->dsps[i].occupied && output->dsps[i].rt != NULL) {
            if (output->dsps[i].rt->attached_to_stream == attach_stream
                && output->dsps[i].rt->target_handle_id == target_id) {
                attached_count++;
                if (output->dsps[i].rt->kind == LNV_AUDIO_DSP_STRETCH) {
                    has_stretch = true;
                }
            }
        } else if (free_slot == UINT32_MAX) {
            free_slot = i;
        }
    }
    if (attached_count >= LNV_AUDIO_MAX_DSPS_PER_NODE || free_slot == UINT32_MAX) {
        return LNV_ERR_LIMIT_EXCEEDED;
    }
    if (d.kind == LNV_AUDIO_DSP_STRETCH && has_stretch) {
        return LNV_ERR_PRECONDITION;
    }

    /* For stream-attached Stretch, pre-allocate stretch_in_buf BEFORE publishing graph snapshot. */
#if defined(LNV_AUDIO_HAS_STRETCH)
    if (d.kind == LNV_AUDIO_DSP_STRETCH && attach_stream && target_stream_rt->stretch_in_buf == NULL) {
        uint32_t cap = LNV_AUDIO_MAX_RT_BLOCK_FRAMES * 2u + 64u;
        size_t bytes = 0u;
        if (lnv_mul_overflow_size((size_t)cap, (size_t)target_channels * sizeof(float), &bytes)) {
            return LNV_ERR_OUT_OF_MEMORY;
        }
        target_stream_rt->stretch_in_buf = (float *)lnv_alloc(output->alloc, bytes, 16u);
        if (target_stream_rt->stretch_in_buf == NULL) return LNV_ERR_OUT_OF_MEMORY;
        memset(target_stream_rt->stretch_in_buf, 0, bytes);
        target_stream_rt->stretch_in_cap = cap;
    }
#endif

    rt = (LnvAudioDspRt_ *)lnv_alloc(output->alloc, sizeof(LnvAudioDspRt_), LNV_ALIGNOF(LnvAudioDspRt_));
    if (rt == NULL) return LNV_ERR_OUT_OF_MEMORY;
    memset(rt, 0, sizeof(*rt));

    rt->slot_index = free_slot;
    rt->kind = d.kind;
    rt->attached_to_stream = attach_stream;
    rt->target_handle_id = target_id;
    rt->target_slot = target_slot;
    rt->creation_order = ++output->next_dsp_order;
    rt->owner_bypass = d.bypass;
    lnv_atomic_store_u32(&rt->bypass, d.bypass ? 1u : 0u, LNV_ORDER_RELEASE);

    if (d.kind == LNV_AUDIO_DSP_EQ) {
        r = lnv_audio_eq_create_(output->alloc, d.eq_band_count, target_channels, dev_rate, &rt->eq);
        if (r != LNV_OK) {
            lnv_audio_free_dsp_rt_(output->alloc, rt);
            return r;
        }
    } else if (d.kind == LNV_AUDIO_DSP_LIMITER) {
        r = lnv_audio_limiter_create_(output->alloc, target_channels, dev_rate, &rt->limiter);
        if (r != LNV_OK) {
            lnv_audio_free_dsp_rt_(output->alloc, rt);
            return r;
        }
    }
#if defined(LNV_AUDIO_HAS_STRETCH)
    else if (d.kind == LNV_AUDIO_DSP_STRETCH) {
        LnvAudioStretchState_ *st = (LnvAudioStretchState_ *)lnv_alloc(
            output->alloc, sizeof(LnvAudioStretchState_), LNV_ALIGNOF(LnvAudioStretchState_));
        if (st == NULL) {
            lnv_audio_free_dsp_rt_(output->alloc, rt);
            return LNV_ERR_OUT_OF_MEMORY;
        }
        memset(st, 0, sizeof(*st));
        st->channels = target_channels;
        st->sample_rate = dev_rate;
        st->owner_cheaper_mode = false;
        st->owner_tempo = 1.0f;
        st->owner_pitch_semitones = 0.0f;
        lnv_atomic_store_u32(&st->tempo_bits, lnv_audio_f32_to_u32_(1.0f), LNV_ORDER_RELEASE);
        lnv_atomic_store_u32(&st->pitch_bits, lnv_audio_f32_to_u32_(0.0f), LNV_ORDER_RELEASE);

        r = lnv_audio_stretch_inst_create_(output->alloc, target_channels, dev_rate, false, &st->owner_inst);
        if (r != LNV_OK) {
            lnv_free(output->alloc, st, sizeof(LnvAudioStretchState_), LNV_ALIGNOF(LnvAudioStretchState_));
            lnv_audio_free_dsp_rt_(output->alloc, rt);
            return r;
        }
        st->owner_input_latency = lnv_audio_stretch_inst_input_latency_(st->owner_inst);
        st->owner_output_latency = lnv_audio_stretch_inst_output_latency_(st->owner_inst);
        lnv_atomic_store_ptr(&st->active_inst, st->owner_inst, LNV_ORDER_RELEASE);
        rt->stretch = st;
    }
#endif

    new_gen = output->dsps[free_slot].generation + 1u;
    if (new_gen == 0u || new_gen > LNV_HANDLE_MAX_GENERATION) new_gen = 1u;
    rt->handle_id = lnv_audio_handle_make_(free_slot, new_gen, LNV_HANDLE_TAG_AUDIO_DSP);

    output->dsps[free_slot].occupied = true;
    output->dsps[free_slot].generation = new_gen;
    output->dsps[free_slot].rt = rt;

    r = lnv_audio_swap_graph_(output, true);
    if (r != LNV_OK) {
        output->dsps[free_slot].occupied = false;
        output->dsps[free_slot].rt = NULL;
        lnv_audio_free_dsp_rt_(output->alloc, rt);
        return r;
    }

    out_dsp->id = rt->handle_id;
    return LNV_OK;
}

void lnv_audio_dsp_destroy(LnvAudioOutput *output, LnvAudioDsp dsp)
{
    uint32_t slot = 0u;
    LnvAudioDspRt_ *rt;
    LnvResult sr;

    if (output == NULL || dsp.id == 0u) return;
    LNV_ASSERT(lnv_audio_check_output_thread_(output) && "lnv_audio_dsp_destroy called off owner-thread");

    rt = lnv_audio_lookup_dsp_owner_(output, dsp, &slot);
    if (rt == NULL) return;

    output->dsps[slot].occupied = false;
    output->dsps[slot].rt = NULL;

    /* ZERO heap allocations on destroy: snapshot pool + intrusive retirement lists! */
    sr = lnv_audio_swap_graph_(output, false);
    if (sr == LNV_OK) {
        rt->retire_epoch = output->owner_graph->epoch;
        rt->retire_next = output->retire_dsps;
        output->retire_dsps = rt;
    } else {
        rt->retire_epoch = UINT64_MAX;
        rt->retire_next = output->pending_retire_dsps;
        output->pending_retire_dsps = rt;
    }
}

LnvResult lnv_audio_dsp_set_bypass(LnvAudioOutput *output, LnvAudioDsp dsp, bool bypass)
{
    LnvAudioDspRt_ *rt;
    uint32_t slot = 0u;

    if (output == NULL || dsp.id == 0u) return LNV_ERR_INVALID_ARGUMENT;
    if (!lnv_audio_check_output_thread_(output)) return LNV_ERR_WRONG_THREAD;
    rt = lnv_audio_lookup_dsp_owner_(output, dsp, &slot);
    if (rt == NULL) return LNV_ERR_STALE_HANDLE;

    rt->owner_bypass = bypass;
    lnv_atomic_store_u32(&rt->bypass, bypass ? 1u : 0u, LNV_ORDER_RELEASE);
    lnv_audio_refresh_chain_dsp_metrics_(output);
    return LNV_OK;
}

LnvResult lnv_audio_dsp_set_eq_bands(LnvAudioOutput *output, LnvAudioDsp dsp,
                                     const LnvAudioEqBand *bands, uint32_t count)
{
    LnvAudioDspRt_ *rt;
    uint32_t slot = 0u;
    LnvAudioEqConfig_ *new_cfg = NULL;
    LnvAudioEqConfig_ *old_cfg;
    LnvResult r;

    if (output == NULL || dsp.id == 0u) return LNV_ERR_INVALID_ARGUMENT;
    if (!lnv_audio_check_output_thread_(output)) return LNV_ERR_WRONG_THREAD;
    rt = lnv_audio_lookup_dsp_owner_(output, dsp, &slot);
    if (rt == NULL) return LNV_ERR_STALE_HANDLE;
    if (rt->kind != LNV_AUDIO_DSP_EQ || rt->eq == NULL) return LNV_ERR_PRECONDITION;

    lnv_audio_reclaim_epochs_(output, false);

    r = lnv_audio_eq_build_config_(output->alloc, rt->eq, bands, count, &new_cfg);
    if (r != LNV_OK) return r;

    old_cfg = rt->eq->owner_cfg;
    rt->eq->owner_cfg = new_cfg;
    lnv_atomic_store_ptr(&rt->eq->active_cfg, new_cfg, LNV_ORDER_SEQ_CST);
    if (old_cfg != NULL) {
        lnv_audio_retire_dsp_blob_(output, &old_cfg->retire_node, lnv_audio_eq_free_config_, old_cfg);
    }
    return LNV_OK;
}

LnvResult lnv_audio_dsp_set_limiter(LnvAudioOutput *output, LnvAudioDsp dsp,
                                    const LnvAudioLimiterParams *params)
{
    LnvAudioDspRt_ *rt;
    uint32_t slot = 0u;
    LnvResult r;

    if (output == NULL || dsp.id == 0u || params == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (!lnv_audio_check_output_thread_(output)) return LNV_ERR_WRONG_THREAD;
    rt = lnv_audio_lookup_dsp_owner_(output, dsp, &slot);
    if (rt == NULL) return LNV_ERR_STALE_HANDLE;
    if (rt->kind != LNV_AUDIO_DSP_LIMITER || rt->limiter == NULL) return LNV_ERR_PRECONDITION;

    r = lnv_audio_limiter_set_params_(rt->limiter, params);
    if (r == LNV_OK) {
        lnv_audio_refresh_chain_dsp_metrics_(output);
    }
    return r;
}

LnvResult lnv_audio_dsp_set_stretch(LnvAudioOutput *output, LnvAudioDsp dsp,
                                    const LnvAudioStretchParams *params)
{
    LnvAudioDspRt_ *rt;
    uint32_t slot = 0u;

    if (output == NULL || dsp.id == 0u || params == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (!lnv_audio_check_output_thread_(output)) return LNV_ERR_WRONG_THREAD;
    rt = lnv_audio_lookup_dsp_owner_(output, dsp, &slot);
    if (rt == NULL) return LNV_ERR_STALE_HANDLE;
#if !defined(LNV_AUDIO_HAS_STRETCH)
    (void)rt;
    return LNV_ERR_UNSUPPORTED;
#else
    if (rt->kind != LNV_AUDIO_DSP_STRETCH || rt->stretch == NULL) return LNV_ERR_PRECONDITION;
    if (!lnv_audio_is_finite_f32_(params->tempo) || params->tempo < 0.5f || params->tempo > 2.0f
        || !lnv_audio_is_finite_f32_(params->pitch_semitones)
        || params->pitch_semitones < -12.0f || params->pitch_semitones > 12.0f) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    /* Bus-attached Stretch processes fixed-size mixed frames: pitch shift allowed, tempo must be 1.0. */
    if (!rt->attached_to_stream && fabsf(params->tempo - 1.0f) > 1e-5f) {
        return LNV_ERR_PRECONDITION;
    }

    lnv_audio_reclaim_epochs_(output, false);

    if (params->cheaper_mode != rt->stretch->owner_cheaper_mode) {
        LnvAudioStretchInst_ *new_inst = NULL;
        LnvAudioStretchInst_ *old_inst = rt->stretch->owner_inst;
        LnvResult r = lnv_audio_stretch_inst_create_(output->alloc,
                                                     rt->stretch->channels,
                                                     rt->stretch->sample_rate,
                                                     params->cheaper_mode,
                                                     &new_inst);
        if (r != LNV_OK) return r;
        rt->stretch->owner_cheaper_mode = params->cheaper_mode;
        rt->stretch->owner_inst = new_inst;
        rt->stretch->owner_input_latency = lnv_audio_stretch_inst_input_latency_(new_inst);
        rt->stretch->owner_output_latency = lnv_audio_stretch_inst_output_latency_(new_inst);
        lnv_atomic_store_ptr(&rt->stretch->active_inst, new_inst, LNV_ORDER_SEQ_CST);
        if (old_inst != NULL) {
            lnv_audio_retire_dsp_blob_(output,
                                       lnv_audio_stretch_inst_retire_node_(old_inst),
                                       lnv_audio_stretch_inst_free_,
                                       old_inst);
        }
    }

    rt->stretch->owner_tempo = params->tempo;
    rt->stretch->owner_pitch_semitones = params->pitch_semitones;
    lnv_atomic_store_u32(&rt->stretch->tempo_bits, lnv_audio_f32_to_u32_(params->tempo), LNV_ORDER_RELEASE);
    lnv_atomic_store_u32(&rt->stretch->pitch_bits, lnv_audio_f32_to_u32_(params->pitch_semitones), LNV_ORDER_RELEASE);
    lnv_audio_refresh_chain_dsp_metrics_(output);
    return LNV_OK;
#endif
}

LnvResult lnv_audio_tap_read_spectrum(LnvAudioOutput *output, LnvAudioTap tap,
                                      float *out_bins_db, uint32_t bin_count, uint32_t *out_written)
{
    LnvAudioTapRt_ *rt;
    uint32_t slot = 0u;
    if (out_written != NULL) *out_written = 0u;
    if (output == NULL || tap.id == 0u || out_bins_db == NULL || bin_count == 0u) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    if (!lnv_audio_check_output_thread_(output)) return LNV_ERR_WRONG_THREAD;
    rt = lnv_audio_lookup_tap_owner_(output, tap, &slot);
    if (rt == NULL) return LNV_ERR_STALE_HANDLE;
    if (rt->fft_size == 0u || rt->fft_state == NULL) return LNV_ERR_PRECONDITION;
    return lnv_audio_fft_compute_tap_(rt, out_bins_db, bin_count, out_written);
}
