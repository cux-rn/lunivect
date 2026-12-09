/*
 * Lunivect Audio - public API implementation: engine, output, streams, buses, taps,
 * epoch reclamation, content clock interpolation, and disconnect recovery (T3-AUD-01, RFC-0012).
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

/* ==== Resource Free & Epoch Deferred Reclamation ============================================= */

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
    if (rt->sample_ring != NULL) {
        lnv_free(alloc, rt->sample_ring,
                 (size_t)rt->ring_cap_frames * (size_t)rt->channels * sizeof(float),
                 16u);
    }
    lnv_free(alloc, rt, sizeof(LnvAudioTapRt_), LNV_ALIGNOF(LnvAudioTapRt_));
}

static void lnv_audio_free_retire_payload_(const LnvAllocator *alloc, LnvAudioRetireKind_ kind, void *ptr)
{
    if (ptr == NULL) return;
    switch (kind) {
    case LNV_AUDIO_RETIRE_SNAPSHOT:
        lnv_free(alloc, ptr, sizeof(LnvAudioGraphSnapshot_), LNV_ALIGNOF(LnvAudioGraphSnapshot_));
        break;
    case LNV_AUDIO_RETIRE_STREAM:
        lnv_audio_free_stream_rt_(alloc, (LnvAudioStreamRt_ *)ptr);
        break;
    case LNV_AUDIO_RETIRE_BUS:
        lnv_audio_free_bus_rt_(alloc, (LnvAudioBusRt_ *)ptr);
        break;
    case LNV_AUDIO_RETIRE_TAP:
        lnv_audio_free_tap_rt_(alloc, (LnvAudioTapRt_ *)ptr);
        break;
    default:
        break;
    }
}

static void lnv_audio_defer_retire_(LnvAudioOutput *output, uint64_t retire_epoch,
                                    LnvAudioRetireKind_ kind, void *ptr)
{
    LnvAudioRetireNode_ *n;
    if (ptr == NULL) return;
    n = (LnvAudioRetireNode_ *)lnv_alloc(output->alloc, sizeof(LnvAudioRetireNode_),
                                         LNV_ALIGNOF(LnvAudioRetireNode_));
    if (n == NULL) {
        /* If OOM prevents queueing a retire node, we can only wait on completed_epoch before freeing
           safely in offline mode or leak until close; for offline / stopped backend free immediately. */
        if ((output->engine->flags & LNV_AUDIO_ENGINE_OFFLINE) != 0u) {
            lnv_audio_free_retire_payload_(output->alloc, kind, ptr);
        }
        return;
    }
    n->next = NULL;
    n->retire_epoch = retire_epoch;
    n->kind = kind;
    n->ptr = ptr;
    if (output->retire_tail != NULL) {
        output->retire_tail->next = n;
        output->retire_tail = n;
    } else {
        output->retire_head = n;
        output->retire_tail = n;
    }
}

static void lnv_audio_reclaim_epochs_(LnvAudioOutput *output, bool force_all)
{
    uint64_t done = lnv_atomic_load_u64(&output->completed_epoch, LNV_ORDER_ACQUIRE);
    LnvAudioRetireNode_ *prev = NULL;
    LnvAudioRetireNode_ *cur = output->retire_head;

    while (cur != NULL) {
        LnvAudioRetireNode_ *next = cur->next;
        if (force_all || cur->retire_epoch <= done) {
            if (prev != NULL) {
                prev->next = next;
            } else {
                output->retire_head = next;
            }
            if (next == NULL) {
                output->retire_tail = prev;
            }
            lnv_audio_free_retire_payload_(output->alloc, cur->kind, cur->ptr);
            lnv_free(output->alloc, cur, sizeof(LnvAudioRetireNode_), LNV_ALIGNOF(LnvAudioRetireNode_));
        } else {
            prev = cur;
        }
        cur = next;
    }
}

/* ==== Mixing Graph Snapshot Compilation & Atomic Swap ======================================== */

static LnvResult lnv_audio_swap_graph_(LnvAudioOutput *output)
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

    snap = (LnvAudioGraphSnapshot_ *)lnv_alloc(output->alloc, sizeof(LnvAudioGraphSnapshot_),
                                               LNV_ALIGNOF(LnvAudioGraphSnapshot_));
    if (snap == NULL) return LNV_ERR_OUT_OF_MEMORY;
    memset(snap, 0, sizeof(*snap));

    snap->epoch = ++output->next_epoch;

    /* Collect active streams. */
    for (i = 0u; i < LNV_AUDIO_MAX_STREAMS; i++) {
        if (output->streams[i].occupied) {
            LnvAudioStreamRt_ *rt = (LnvAudioStreamRt_ *)lnv_atomic_load_ptr(&output->streams[i].rt_ptr,
                                                                              LNV_ORDER_RELAXED);
            if (rt != NULL) {
                snap->streams[snap->stream_count++] = rt;
                if (rt->resampler != NULL) {
                    int64_t rlat = (int64_t)(((double)rt->resampler_latency_frames * 1e9)
                                             / (double)rt->source_spec.sample_rate);
                    resampled = true;
                    if (rlat > max_dsp_lat_ns) max_dsp_lat_ns = rlat;
                }
                if (output->desc.mode != LNV_AUDIO_MODE_BITPERFECT
                    && (rt->rt_gain_target != 1.0f || rt->rt_pan != 0.0f)) {
                    dsp_active = true;
                }
            }
        }
    }

    /* Collect active buses & compute topological order (deepest child first, master 0 last). */
    memset(bus_depth, 0, sizeof(bus_depth));
    for (i = 0u; i < LNV_AUDIO_MAX_BUSES; i++) {
        if (output->buses[i].occupied && output->buses[i].rt != NULL) {
            uint32_t depth = 0u;
            uint32_t cur = i;
            snap->buses[i] = output->buses[i].rt;
            while (cur != 0u && depth < LNV_AUDIO_MAX_BUSES) {
                uint32_t p = output->buses[cur].rt->parent_index;
                if (p == UINT32_MAX || p >= LNV_AUDIO_MAX_BUSES || !output->buses[p].occupied) {
                    break;
                }
                cur = p;
                depth++;
            }
            bus_depth[i] = depth;
            if (depth > max_depth) max_depth = depth;
            if (output->desc.mode != LNV_AUDIO_MODE_BITPERFECT
                && output->buses[i].rt->gain_target != 1.0f) {
                dsp_active = true;
            }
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

    snap->is_resampled = resampled;
    snap->dsp_active = dsp_active;
    snap->dsp_latency_ns = max_dsp_lat_ns;

    old_snap = output->owner_graph;
    output->owner_graph = snap;
    lnv_atomic_store_ptr(&output->active_graph, snap, LNV_ORDER_RELEASE);

    if (old_snap != NULL) {
        lnv_audio_defer_retire_(output, snap->epoch, LNV_AUDIO_RETIRE_SNAPSHOT, old_snap);
    }

    output->chain_info.is_resampled = resampled;
    output->chain_info.dsp_active = dsp_active;
    output->chain_info.dsp_latency_ns = max_dsp_lat_ns;
    lnv_audio_rebuild_chain_summary_(output);
    return LNV_OK;
}

/* ==== Clock Snapshot Sync (Owner Thread) ===================================================== */

static void lnv_audio_sync_clock_map_(LnvAudioOutput *output)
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
            tries++;
            if (tries > 64u) return;
            continue;
        }
        if (s1 == 0u || s1 == output->clock_snap_seen_seq) {
            return;
        }
        h_ns = output->clock_snap_host_ns;
        dev_frames = output->clock_snap_device_frames;
        dev_lat = output->clock_snap_device_latency_ns;
        dsp_lat = output->clock_snap_dsp_latency_ns;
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

LnvResult lnv_audio_engine_create(LnvContext *ctx, const LnvAudioEngineDesc *desc,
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
        if (desc->size < sizeof(uint32_t) || desc->size > sizeof(LnvAudioEngineDesc)) {
            return LNV_ERR_INVALID_ARGUMENT;
        }
        d = lnv_audio_engine_desc_default();
        memcpy(&d, desc, desc->size);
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
    LnvResult r;

    if (engine == NULL || out_output == NULL) return LNV_ERR_INVALID_ARGUMENT;
    *out_output = NULL;
    if (!lnv_audio_check_engine_thread_(engine)) return LNV_ERR_WRONG_THREAD;

    if (desc != NULL) {
        if (desc->size < sizeof(uint32_t) || desc->size > sizeof(LnvAudioOutputDesc)) {
            return LNV_ERR_INVALID_ARGUMENT;
        }
        d = lnv_audio_output_desc_default();
        memcpy(&d, desc, desc->size);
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
    master_bus->parent_index = UINT32_MAX;
    master_bus->handle_id = lnv_audio_handle_make_(0u, 1u, LNV_HANDLE_TAG_AUDIO_BUS);
    master_bus->gain_current = 1.0f;
    master_bus->gain_target = 1.0f;
    master_bus->active = true;
    out->buses[0].occupied = true;
    out->buses[0].generation = 1u;
    out->buses[0].rt = master_bus;

    r = lnv_audio_swap_graph_(out);
    if (r != LNV_OK) goto fail;

    r = engine->backend->output_open(out, out->has_device_id ? out->device_id_copy : NULL, d.spec);
    if (r != LNV_OK) goto fail;

    lnv_clock_map_init(&out->clock_map, (double)out->chain_info.device_spec.sample_rate / 1e9);
    lnv_audio_rebuild_chain_summary_(out);

    engine->open_outputs++;
    *out_output = out;
    return LNV_OK;

fail:
    lnv_audio_output_close(out);
    return r;
}

void lnv_audio_output_close(LnvAudioOutput *output)
{
    uint32_t i;
    const LnvAllocator *alloc;
    size_t scratch_bytes;

    if (output == NULL) return;
    LNV_ASSERT(lnv_audio_check_output_thread_(output) && "lnv_audio_output_close called off owner-thread");

    alloc = output->alloc;

    /* 1. Stop backend first so OS audio thread has completely exited before freeing state. */
    if (output->backend_output != NULL && output->engine != NULL && output->engine->backend != NULL) {
        output->engine->backend->output_close(output);
        if (output->engine->open_outputs > 0u) output->engine->open_outputs--;
    }

    /* 2. Reclaim all retired epoch objects + active snapshot. */
    lnv_audio_reclaim_epochs_(output, true);
    if (output->owner_graph != NULL) {
        lnv_free(alloc, output->owner_graph, sizeof(LnvAudioGraphSnapshot_),
                 LNV_ALIGNOF(LnvAudioGraphSnapshot_));
        output->owner_graph = NULL;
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

/* Rebuild stream resamplers after a device switch changes device sample rate (owner-thread). */
static LnvResult lnv_audio_reconfigure_stream_resamplers_(LnvAudioOutput *output)
{
    uint32_t i;
    uint32_t dev_rate = output->chain_info.device_spec.sample_rate;
    bool changed = false;

    for (i = 0u; i < LNV_AUDIO_MAX_STREAMS; i++) {
        LnvAudioStreamRt_ *rt;
        if (!output->streams[i].occupied) continue;
        rt = (LnvAudioStreamRt_ *)lnv_atomic_load_ptr(&output->streams[i].rt_ptr, LNV_ORDER_RELAXED);
        if (rt == NULL) continue;
        if (output->desc.mode == LNV_AUDIO_MODE_BITPERFECT) continue;

        if (rt->source_spec.sample_rate != dev_rate) {
            LnvAudioResampler_ *new_r = NULL;
            LnvResult rr = lnv_audio_resampler_create_(output->alloc, rt->source_spec.channels,
                                                       rt->source_spec.sample_rate, dev_rate,
                                                       LNV_AUDIO_RESAMPLER_QUALITY, &new_r);
            if (rr != LNV_OK) return rr;
            if (rt->resampler != NULL) lnv_audio_resampler_destroy_(rt->resampler);
            rt->resampler = new_r;
            rt->resampler_latency_frames = lnv_audio_resampler_input_latency_(new_r);
            if (rt->resample_in_buf == NULL) {
                size_t bytes = (size_t)LNV_AUDIO_MAX_RT_BLOCK_FRAMES * (size_t)rt->source_spec.channels * sizeof(float);
                rt->resample_in_buf = (float *)lnv_alloc(output->alloc, bytes, 16u);
                rt->resample_out_buf = (float *)lnv_alloc(output->alloc, bytes, 16u);
                if (rt->resample_in_buf == NULL || rt->resample_out_buf == NULL) {
                    return LNV_ERR_OUT_OF_MEMORY;
                }
                rt->resample_in_cap = LNV_AUDIO_MAX_RT_BLOCK_FRAMES;
                rt->resample_out_cap = LNV_AUDIO_MAX_RT_BLOCK_FRAMES;
            }
            changed = true;
        } else if (rt->resampler != NULL) {
            lnv_audio_resampler_destroy_(rt->resampler);
            rt->resampler = NULL;
            rt->resampler_latency_frames = 0u;
            changed = true;
        }
    }

    if (changed) {
        return lnv_audio_swap_graph_(output);
    }
    return LNV_OK;
}

static void lnv_audio_pause_all_streams_on_disconnect_(LnvAudioOutput *output)
{
    uint32_t i;
    for (i = 0u; i < LNV_AUDIO_MAX_STREAMS; i++) {
        LnvAudioStreamRt_ *rt;
        if (!output->streams[i].occupied) continue;
        rt = (LnvAudioStreamRt_ *)lnv_atomic_load_ptr(&output->streams[i].rt_ptr, LNV_ORDER_RELAXED);
        if (rt != NULL) {
            LnvAudioCmd_ cmd;
            memset(&cmd, 0, sizeof(cmd));
            cmd.kind = LNV_AUDIO_CMD_PAUSE;
            cmd.target_id = rt->handle_id;
            (void)lnv_spsc_ring_push(&output->cmd_ring, &cmd);
            /* If device is disconnected, RT callback may not run again; reflect PAUSED in snapshot too. */
            if (rt->snap_state == LNV_AUDIO_STREAM_PLAYING || rt->snap_state == LNV_AUDIO_STREAM_DRAINING) {
                uint64_t seq = lnv_atomic_load_u64(&rt->snap_seq, LNV_ORDER_RELAXED);
                lnv_atomic_store_u64(&rt->snap_seq, seq + 1u, LNV_ORDER_RELEASE);
                rt->snap_state = LNV_AUDIO_STREAM_PAUSED;
                rt->snap_playback_rate = 0.0f;
                lnv_atomic_store_u64(&rt->snap_seq, seq + 2u, LNV_ORDER_RELEASE);
            }
        }
    }
}

LnvResult lnv_audio_output_poll(LnvAudioOutput *output)
{
    uint32_t disc;
    uint32_t sw;
    LnvAudioRtEvent_ rev;

    if (output == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (!lnv_audio_check_output_thread_(output)) return LNV_ERR_WRONG_THREAD;

    /* 1. Sync LnvClockMap & reclaim completed epochs. */
    lnv_audio_sync_clock_map_(output);
    lnv_audio_reclaim_epochs_(output, false);

    /* 2. Handle backend disconnect notification. */
    disc = lnv_atomic_exchange_u32(&output->backend_disconnect_flag, 0u, LNV_ORDER_ACQ_REL);
    if (disc != 0u) {
        if (output->desc.disconnect_policy == LNV_AUDIO_ON_DISCONNECT_SWITCH_TO_DEFAULT) {
            LnvResult rr;
            lnv_atomic_store_ptr(&output->active_graph, NULL, LNV_ORDER_RELEASE);
            rr = output->engine->backend->output_reopen(output, NULL, output->desc.spec);
            if (rr == LNV_OK) {
                (void)lnv_audio_reconfigure_stream_resamplers_(output);
                (void)lnv_audio_swap_graph_(output);
                output->clock_generation_offset++;
                lnv_clock_map_init(&output->clock_map, (double)output->chain_info.device_spec.sample_rate / 1e9);
                output->clock_map_seeded = false;
                output->disconnected = false;
                lnv_audio_rebuild_chain_summary_(output);
                if (output->desc.on_event != NULL) {
                    LnvAudioEvent ev;
                    memset(&ev, 0, sizeof(ev));
                    ev.kind = LNV_AUDIO_EVENT_DEVICE_SWITCHED;
                    output->desc.on_event(output, &ev, output->desc.user);
                }
            } else {
                lnv_atomic_store_ptr(&output->active_graph, output->owner_graph, LNV_ORDER_RELEASE);
                /* BITPERFECT mismatch or reopen failure -> fall back to PAUSE + DISCONNECTED (RFC-0012 §5.2). */
                lnv_audio_pause_all_streams_on_disconnect_(output);
                output->disconnected = true;
                if (output->desc.on_event != NULL) {
                    LnvAudioEvent ev;
                    memset(&ev, 0, sizeof(ev));
                    ev.kind = LNV_AUDIO_EVENT_DEVICE_DISCONNECTED;
                    ev.value = (uint64_t)rr;
                    output->desc.on_event(output, &ev, output->desc.user);
                }
            }
        } else {
            lnv_audio_pause_all_streams_on_disconnect_(output);
            output->disconnected = true;
            if (output->desc.on_event != NULL) {
                LnvAudioEvent ev;
                memset(&ev, 0, sizeof(ev));
                ev.kind = LNV_AUDIO_EVENT_DEVICE_DISCONNECTED;
                output->desc.on_event(output, &ev, output->desc.user);
            }
        }
    }

    /* 3. Handle system default device switch (STANDARD + follow_default_device). */
    sw = lnv_atomic_exchange_u32(&output->backend_default_changed, 0u, LNV_ORDER_ACQ_REL);
    if (sw != 0u && output->desc.mode == LNV_AUDIO_MODE_STANDARD
        && output->desc.follow_default_device && !output->has_device_id) {
        LnvResult rr;
        lnv_atomic_store_ptr(&output->active_graph, NULL, LNV_ORDER_RELEASE);
        rr = output->engine->backend->output_reopen(output, NULL, output->desc.spec);
        if (rr == LNV_OK) {
            (void)lnv_audio_reconfigure_stream_resamplers_(output);
            (void)lnv_audio_swap_graph_(output);
            output->clock_generation_offset++;
            lnv_clock_map_init(&output->clock_map, (double)output->chain_info.device_spec.sample_rate / 1e9);
            output->clock_map_seeded = false;
            lnv_audio_rebuild_chain_summary_(output);
            if (output->desc.on_event != NULL) {
                LnvAudioEvent ev;
                memset(&ev, 0, sizeof(ev));
                ev.kind = LNV_AUDIO_EVENT_DEVICE_SWITCHED;
                output->desc.on_event(output, &ev, output->desc.user);
            }
        } else {
            lnv_atomic_store_ptr(&output->active_graph, output->owner_graph, LNV_ORDER_RELEASE);
        }
    }

    /* 4. Drain RT events and dispatch synchronously on owner thread. */
    while (lnv_spsc_ring_pop(&output->rt_event_ring, &rev)) {
        if (output->desc.on_event != NULL) {
            LnvAudioEvent ev;
            ev.kind = rev.kind;
            ev.stream.id = rev.stream_id;
            ev.value = rev.value;
            output->desc.on_event(output, &ev, output->desc.user);
        }
    }

    return LNV_OK;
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
        /* Deterministic xorshift64 jitter in [-jitter_ns, +jitter_ns] clamped monotonic. */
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
        if (desc->size < sizeof(uint32_t) || desc->size > sizeof(LnvAudioStreamDesc)) {
            return LNV_ERR_INVALID_ARGUMENT;
        }
        d = lnv_audio_stream_desc_default();
        memcpy(&d, desc, desc->size);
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

    /* Compute power-of-2 ring capacity with overflow check. */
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
    rt->bus_index = bus_slot;
    rt->source_spec = d.source_spec;
    rt->frame_bytes = lnv_audio_format_bytes_(d.source_spec.format) * d.source_spec.channels;
    rt->ring_cap_frames = cap_frames;
    rt->ring_mask = cap_frames - 1u;
    rt->rt_state = LNV_AUDIO_STREAM_STOPPED;
    rt->rt_gain_current = d.initial_gain;
    rt->rt_gain_target = d.initial_gain;
    rt->rt_pan = d.initial_pan;
    rt->rt_sim_rate = 1.0f;
    rt->rt_generation = 1u;
    rt->snap_state = LNV_AUDIO_STREAM_STOPPED;
    rt->snap_generation = 1u;
    lnv_atomic_store_u64(&rt->eos_write_pos, UINT64_MAX, LNV_ORDER_RELAXED);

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

    /* Create SpeexDSP Q8 resampler on owner thread if rate differs (non-BITPERFECT). */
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
        rt->resample_in_buf = (float *)lnv_alloc(output->alloc, rbuf_bytes, 16u);
        rt->resample_out_buf = (float *)lnv_alloc(output->alloc, rbuf_bytes, 16u);
        if (rt->resample_in_buf == NULL || rt->resample_out_buf == NULL) {
            lnv_audio_free_stream_rt_(output->alloc, rt);
            return LNV_ERR_OUT_OF_MEMORY;
        }
        rt->resample_in_cap = LNV_AUDIO_MAX_RT_BLOCK_FRAMES;
        rt->resample_out_cap = LNV_AUDIO_MAX_RT_BLOCK_FRAMES;
    }

    new_gen = output->streams[free_slot].last_gen + 1u;
    if (new_gen == 0u || new_gen > LNV_HANDLE_MAX_GENERATION) new_gen = 1u;
    output->streams[free_slot].last_gen = new_gen;
    rt->handle_id = lnv_audio_handle_make_(free_slot, new_gen, LNV_HANDLE_TAG_AUDIO_STREAM);

    output->streams[free_slot].occupied = true;
    lnv_atomic_store_ptr(&output->streams[free_slot].rt_ptr, rt, LNV_ORDER_RELEASE);
    lnv_atomic_store_u32(&output->streams[free_slot].generation, new_gen, LNV_ORDER_RELEASE);

    r = lnv_audio_swap_graph_(output);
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

void lnv_audio_stream_destroy(LnvAudioOutput *output, LnvAudioStream stream)
{
    LnvAudioStreamRt_ *rt;
    uint32_t slot;

    if (output == NULL || stream.id == 0u) return;
    LNV_ASSERT(lnv_audio_check_output_thread_(output) && "lnv_audio_stream_destroy called off owner-thread");

    rt = lnv_audio_lookup_stream_owner_(output, stream);
    if (rt == NULL) return;
    slot = rt->slot_index;

    /* RFC-0012 §2.2 precondition: feeder must have already stopped touching this stream. */
    LNV_ASSERT(lnv_atomic_load_u32(&rt->feeder_in_flight, LNV_ORDER_ACQUIRE) == 0u
               && "feeder thread still active during lnv_audio_stream_destroy");

    output->streams[slot].occupied = false;
    lnv_atomic_store_u32(&output->streams[slot].generation, 0u, LNV_ORDER_RELEASE);
    lnv_atomic_store_ptr(&output->streams[slot].rt_ptr, NULL, LNV_ORDER_RELEASE);

    (void)lnv_audio_swap_graph_(output);
    lnv_audio_defer_retire_(output, output->next_epoch, LNV_AUDIO_RETIRE_STREAM, rt);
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
    if (!lnv_spsc_ring_push(&output->cmd_ring, &cmd)) return LNV_ERR_BUSY;
    return LNV_OK;
}

LnvResult lnv_audio_stream_play(LnvAudioOutput *output, LnvAudioStream stream)
{
    return lnv_audio_post_stream_cmd_(output, stream, LNV_AUDIO_CMD_PLAY, 0.0f, 0u);
}

LnvResult lnv_audio_stream_pause(LnvAudioOutput *output, LnvAudioStream stream)
{
    return lnv_audio_post_stream_cmd_(output, stream, LNV_AUDIO_CMD_PAUSE, 0.0f, 0u);
}

LnvResult lnv_audio_stream_stop(LnvAudioOutput *output, LnvAudioStream stream)
{
    LnvAudioStreamRt_ *rt;
    LnvResult r = lnv_audio_post_stream_cmd_(output, stream, LNV_AUDIO_CMD_STOP, 0.0f, 0u);
    if (r == LNV_OK) {
        rt = lnv_audio_lookup_stream_owner_(output, stream);
        if (rt != NULL) {
            lnv_atomic_store_u64(&rt->eos_write_pos, UINT64_MAX, LNV_ORDER_RELEASE);
        }
    }
    return r;
}

LnvResult lnv_audio_stream_seek_reset(LnvAudioOutput *output, LnvAudioStream stream, int64_t content_ns)
{
    LnvAudioStreamRt_ *rt;
    LnvAudioCmd_ cmd;
    uint64_t flush_to;
    uint32_t new_gen;
    uint64_t sseq;

    if (output == NULL || stream.id == 0u || content_ns < 0) return LNV_ERR_INVALID_ARGUMENT;
    if (!lnv_audio_check_output_thread_(output)) return LNV_ERR_WRONG_THREAD;
    rt = lnv_audio_lookup_stream_owner_(output, stream);
    if (rt == NULL) return LNV_ERR_STALE_HANDLE;

    /* RFC-0012 §2.2 race-free seek: latch current write_pos BEFORE feeder pushes new-position frames. */
    flush_to = lnv_atomic_load_u64(&rt->write_pos, LNV_ORDER_ACQUIRE);
    /* Clear EOS so feeder can push new frames and mark EOS again at the new end. */
    lnv_atomic_store_u64(&rt->eos_write_pos, UINT64_MAX, LNV_ORDER_RELEASE);

    /* Bump generation monotonically using latest published snapshot generation + 1. */
    new_gen = rt->snap_generation + 1u;
    if (new_gen == 0u) new_gen = 1u;

    memset(&cmd, 0, sizeof(cmd));
    cmd.kind = LNV_AUDIO_CMD_SEEK_FLUSH;
    cmd.target_id = stream.id;
    cmd.u64_arg = flush_to;
    cmd.i64_arg = content_ns;
    cmd.u32_arg = new_gen;
    if (!lnv_spsc_ring_push(&output->cmd_ring, &cmd)) return LNV_ERR_BUSY;

    /* Immediately reflect seek target in snapshot if stream is paused/stopped/offline before next render. */
    if (rt->snap_state != LNV_AUDIO_STREAM_PLAYING && rt->snap_state != LNV_AUDIO_STREAM_DRAINING) {
        sseq = lnv_atomic_load_u64(&rt->snap_seq, LNV_ORDER_RELAXED);
        lnv_atomic_store_u64(&rt->snap_seq, sseq + 1u, LNV_ORDER_RELEASE);
        rt->snap_content_ns = content_ns;
        rt->snap_generation = new_gen;
        lnv_atomic_store_u64(&rt->snap_seq, sseq + 2u, LNV_ORDER_RELEASE);
    }
    return LNV_OK;
}

LnvResult lnv_audio_stream_set_gain(LnvAudioOutput *output, LnvAudioStream stream, float linear_gain)
{
    LnvResult r;
    if (output == NULL || stream.id == 0u || !lnv_audio_is_finite_f32_(linear_gain) || linear_gain < 0.0f) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    if (!lnv_audio_check_output_thread_(output)) return LNV_ERR_WRONG_THREAD;
    if (output->desc.mode == LNV_AUDIO_MODE_BITPERFECT && linear_gain != 1.0f) {
        return LNV_ERR_PRECONDITION;
    }
    r = lnv_audio_post_stream_cmd_(output, stream, LNV_AUDIO_CMD_STREAM_GAIN, linear_gain, 0u);
    if (r == LNV_OK && output->desc.mode != LNV_AUDIO_MODE_BITPERFECT && linear_gain != 1.0f) {
        output->chain_info.dsp_active = true;
        lnv_audio_rebuild_chain_summary_(output);
    }
    return r;
}

LnvResult lnv_audio_stream_set_pan(LnvAudioOutput *output, LnvAudioStream stream, float pan)
{
    LnvResult r;
    if (output == NULL || stream.id == 0u || !lnv_audio_is_finite_f32_(pan) || pan < -1.0f || pan > 1.0f) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    if (!lnv_audio_check_output_thread_(output)) return LNV_ERR_WRONG_THREAD;
    if (output->desc.mode == LNV_AUDIO_MODE_BITPERFECT && pan != 0.0f) {
        return LNV_ERR_PRECONDITION;
    }
    r = lnv_audio_post_stream_cmd_(output, stream, LNV_AUDIO_CMD_STREAM_PAN, pan, 0u);
    if (r == LNV_OK && output->desc.mode != LNV_AUDIO_MODE_BITPERFECT && pan != 0.0f) {
        output->chain_info.dsp_active = true;
        lnv_audio_rebuild_chain_summary_(output);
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

    do {
        s1 = lnv_atomic_load_u64(&rt->snap_seq, LNV_ORDER_ACQUIRE);
        if ((s1 & 1u) != 0u) {
            tries++;
            if (tries > 64u) break;
            continue;
        }
        st = rt->snap_state;
        frames_played = rt->snap_frames_played;
        snap_content = rt->snap_content_ns;
        underruns = rt->snap_underrun_count;
        gen = rt->snap_generation;
        rate = rt->snap_playback_rate;
        lnv_atomic_thread_fence(LNV_ORDER_ACQUIRE);
        s2 = lnv_atomic_load_u64(&rt->snap_seq, LNV_ORDER_RELAXED);
        tries++;
    } while (s1 != s2 && tries < 64u);

    now_h = ((output->engine->flags & LNV_AUDIO_ENGINE_OFFLINE) != 0u)
        ? output->offline_host_ns
        : lnv_time_now_ns();

    memset(out_pos, 0, sizeof(*out_pos));
    out_pos->host_time_ns = now_h;
    out_pos->frames_played = frames_played;
    out_pos->generation = gen + output->clock_generation_offset + output->clock_map.generation;
    out_pos->device_latency_ns = output->last_device_latency_ns;
    out_pos->dsp_latency_ns = output->last_dsp_latency_ns;
    out_pos->clock_residual_ns = output->clock_map.residual_ns;
    out_pos->underrun_count = underruns;
    out_pos->state = st;

    if ((st == LNV_AUDIO_STREAM_PLAYING || st == LNV_AUDIO_STREAM_DRAINING) && output->clock_map_seeded) {
        uint32_t dev_rate = output->chain_info.device_spec.sample_rate;
        double d_rendered = lnv_clock_map_from_h(&output->clock_map, now_h);
        double lat_frames = ((double)output->last_device_latency_ns * (double)dev_rate) / 1e9;
        double d_audible = d_rendered - lat_frames;
        uint64_t hseq = lnv_atomic_load_u64(&rt->hist_write_seq, LNV_ORDER_ACQUIRE);
        uint64_t count = hseq < (uint64_t)LNV_AUDIO_CLOCK_HIST_CAP ? hseq : (uint64_t)LNV_AUDIO_CLOCK_HIST_CAP;
        bool found_match = false;
        bool found_any = false;
        LnvAudioClockEntry_ best;
        LnvAudioClockEntry_ earliest;
        uint64_t k;

        memset(&best, 0, sizeof(best));
        memset(&earliest, 0, sizeof(earliest));

        /* Scan newest -> oldest in the 512-entry history ring for matching generation (RFC-0012 §4.1). */
        for (k = 0u; k < count; k++) {
            uint64_t idx = (hseq - 1u - k) & (uint64_t)LNV_AUDIO_CLOCK_HIST_MASK;
            LnvAudioClockEntry_ e = rt->hist[idx];
            if (e.generation != gen) break;
            if (!found_any || e.device_frame_start < earliest.device_frame_start) {
                earliest = e;
                found_any = true;
            }
            if ((double)e.device_frame_start <= d_audible) {
                best = e;
                found_match = true;
                break;
            }
        }

        if (found_match && dev_rate > 0u) {
            double dt_sec = (d_audible - (double)best.device_frame_start) / (double)dev_rate;
            int64_t interp = best.source_content_ns + (int64_t)(dt_sec * 1e9 * (double)best.playback_rate);
            out_pos->content_ns = interp < 0 ? 0 : interp;
            out_pos->playback_rate = best.playback_rate;
        } else if (found_any) {
            /* Audible frame is still before the first rendered frame of this generation (latency fill). */
            out_pos->content_ns = earliest.source_content_ns < 0 ? 0 : earliest.source_content_ns;
            out_pos->playback_rate = earliest.playback_rate;
        } else {
            out_pos->content_ns = snap_content < 0 ? 0 : snap_content;
            out_pos->playback_rate = rate;
        }
    } else {
        out_pos->content_ns = snap_content < 0 ? 0 : snap_content;
        out_pos->playback_rate = 0.0f;
    }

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

    /* Single-producer guard (RFC-0012 §5.3). */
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
        if (desc->size < sizeof(uint32_t) || desc->size > sizeof(LnvAudioBusDesc)) {
            return LNV_ERR_INVALID_ARGUMENT;
        }
        d = lnv_audio_bus_desc_default();
        memcpy(&d, desc, desc->size);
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

    /* Ensure scratch buffer exists for this bus slot BEFORE publishing snapshot. */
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
    rt->parent_index = parent_slot;
    rt->handle_id = lnv_audio_handle_make_(free_slot, new_gen, LNV_HANDLE_TAG_AUDIO_BUS);
    rt->gain_current = d.initial_gain;
    rt->gain_target = d.initial_gain;
    rt->active = true;

    output->buses[free_slot].occupied = true;
    output->buses[free_slot].generation = new_gen;
    output->buses[free_slot].rt = rt;

    r = lnv_audio_swap_graph_(output);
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
    uint32_t i;

    if (output == NULL || bus.id == 0u) return;
    LNV_ASSERT(lnv_audio_check_output_thread_(output) && "lnv_audio_bus_destroy called off owner-thread");

    rt = lnv_audio_lookup_bus_owner_(output, bus, &slot);
    if (rt == NULL || slot == 0u) return; /* master bus cannot be destroyed */

    /* Re-parent any child buses / streams cleanly to this bus's parent so RT graph stays valid. */
    for (i = 1u; i < LNV_AUDIO_MAX_BUSES; i++) {
        if (output->buses[i].occupied && output->buses[i].rt != NULL
            && output->buses[i].rt->parent_index == slot) {
            output->buses[i].rt->parent_index = rt->parent_index;
        }
    }
    for (i = 0u; i < LNV_AUDIO_MAX_STREAMS; i++) {
        if (output->streams[i].occupied) {
            LnvAudioStreamRt_ *srt = (LnvAudioStreamRt_ *)lnv_atomic_load_ptr(&output->streams[i].rt_ptr,
                                                                               LNV_ORDER_RELAXED);
            if (srt != NULL && srt->bus_index == slot) {
                srt->bus_index = rt->parent_index;
            }
        }
    }

    output->buses[slot].occupied = false;
    output->buses[slot].rt = NULL;
    (void)lnv_audio_swap_graph_(output);
    lnv_audio_defer_retire_(output, output->next_epoch, LNV_AUDIO_RETIRE_BUS, rt);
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
    if (!lnv_spsc_ring_push(&output->cmd_ring, &cmd)) return LNV_ERR_BUSY;
    if (output->desc.mode != LNV_AUDIO_MODE_BITPERFECT && linear_gain != 1.0f) {
        output->chain_info.dsp_active = true;
        lnv_audio_rebuild_chain_summary_(output);
    }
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
    if (!lnv_spsc_ring_push(&output->cmd_ring, &cmd)) return LNV_ERR_BUSY;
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
        if (desc->size < sizeof(uint32_t) || desc->size > sizeof(LnvAudioTapDesc)) {
            return LNV_ERR_INVALID_ARGUMENT;
        }
        d = lnv_audio_tap_desc_default();
        memcpy(&d, desc, desc->size);
    } else {
        d = lnv_audio_tap_desc_default();
    }

    if (!lnv_audio_is_finite_f32_(d.smoothing) || d.smoothing < 0.0f || d.smoothing > 0.99f) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    if (d.fft_size != 0u) {
        if (d.fft_size < 512u || d.fft_size > LNV_AUDIO_MAX_FFT_SIZE || !lnv_is_pow2_size((size_t)d.fft_size)) {
            return LNV_ERR_INVALID_ARGUMENT;
        }
    }
    if (lnv_audio_lookup_bus_owner_(output, d.bus, &bus_slot) == NULL) {
        return LNV_ERR_STALE_HANDLE;
    }
    /* RFC-0012 §3.2: in BITPERFECT, read-only tap is permitted ONLY on master bus (slot 0). */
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
    }

    output->taps[free_slot].occupied = true;
    output->taps[free_slot].generation = new_gen;
    output->taps[free_slot].rt = rt;

    r = lnv_audio_swap_graph_(output);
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

    if (output == NULL || tap.id == 0u) return;
    LNV_ASSERT(lnv_audio_check_output_thread_(output) && "lnv_audio_tap_destroy called off owner-thread");

    rt = lnv_audio_lookup_tap_owner_(output, tap, &slot);
    if (rt == NULL) return;

    output->taps[slot].occupied = false;
    output->taps[slot].rt = NULL;
    (void)lnv_audio_swap_graph_(output);
    lnv_audio_defer_retire_(output, output->next_epoch, LNV_AUDIO_RETIRE_TAP, rt);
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
    uint64_t dropped = 0u;
    uint32_t c;
    uint32_t tries = 0u;

    if (output == NULL || tap.id == 0u || out_meter == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (!lnv_audio_check_output_thread_(output)) return LNV_ERR_WRONG_THREAD;
    rt = lnv_audio_lookup_tap_owner_(output, tap, &slot);
    if (rt == NULL) return LNV_ERR_STALE_HANDLE;

    memset(peaks, 0, sizeof(peaks));
    memset(rms, 0, sizeof(rms));
    do {
        s1 = lnv_atomic_load_u64(&rt->meter_seq, LNV_ORDER_ACQUIRE);
        if ((s1 & 1u) != 0u) {
            tries++;
            if (tries > 64u) break;
            continue;
        }
        memcpy(peaks, rt->peak_lin, sizeof(peaks));
        memcpy(rms, rt->rms_lin, sizeof(rms));
        dropped = rt->dropped_frames;
        lnv_atomic_thread_fence(LNV_ORDER_ACQUIRE);
        s2 = lnv_atomic_load_u64(&rt->meter_seq, LNV_ORDER_RELAXED);
        tries++;
    } while (s1 != s2 && tries < 64u);

    memset(out_meter, 0, sizeof(*out_meter));
    out_meter->channels = rt->channels;
    out_meter->dropped_frames = dropped;
    for (c = 0u; c < LNV_AUDIO_MAX_CHANNELS; c++) {
        out_meter->peak_db[c] = (c < rt->channels) ? lnv_linear_to_db_(peaks[c]) : -120.0f;
        out_meter->rms_db[c] = (c < rt->channels) ? lnv_linear_to_db_(rms[c]) : -120.0f;
    }
    return LNV_OK;
}

/* ==== T3-AUD-02 Deferred APIs (registered in docs/status/feature-matrix.md) ================== */

LnvResult lnv_audio_dsp_create(LnvAudioOutput *output, const LnvAudioDspDesc *desc,
                               LnvAudioDsp *out_dsp)
{
    if (out_dsp != NULL) out_dsp->id = 0u;
    if (output == NULL || desc == NULL || out_dsp == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (!lnv_audio_check_output_thread_(output)) return LNV_ERR_WRONG_THREAD;
    if (output->desc.mode == LNV_AUDIO_MODE_BITPERFECT) return LNV_ERR_PRECONDITION;
    return LNV_ERR_NOT_IMPLEMENTED;
}

void lnv_audio_dsp_destroy(LnvAudioOutput *output, LnvAudioDsp dsp)
{
    (void)output;
    (void)dsp;
}

LnvResult lnv_audio_dsp_set_bypass(LnvAudioOutput *output, LnvAudioDsp dsp, bool bypass)
{
    (void)bypass;
    if (output == NULL || dsp.id == 0u) return LNV_ERR_INVALID_ARGUMENT;
    if (!lnv_audio_check_output_thread_(output)) return LNV_ERR_WRONG_THREAD;
    return LNV_ERR_NOT_IMPLEMENTED;
}

LnvResult lnv_audio_dsp_set_eq_bands(LnvAudioOutput *output, LnvAudioDsp dsp,
                                     const LnvAudioEqBand *bands, uint32_t count)
{
    (void)bands;
    (void)count;
    if (output == NULL || dsp.id == 0u) return LNV_ERR_INVALID_ARGUMENT;
    if (!lnv_audio_check_output_thread_(output)) return LNV_ERR_WRONG_THREAD;
    return LNV_ERR_NOT_IMPLEMENTED;
}

LnvResult lnv_audio_dsp_set_limiter(LnvAudioOutput *output, LnvAudioDsp dsp,
                                    const LnvAudioLimiterParams *params)
{
    if (output == NULL || dsp.id == 0u || params == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (!lnv_audio_check_output_thread_(output)) return LNV_ERR_WRONG_THREAD;
    return LNV_ERR_NOT_IMPLEMENTED;
}

LnvResult lnv_audio_dsp_set_stretch(LnvAudioOutput *output, LnvAudioDsp dsp,
                                    const LnvAudioStretchParams *params)
{
    if (output == NULL || dsp.id == 0u || params == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (!lnv_audio_check_output_thread_(output)) return LNV_ERR_WRONG_THREAD;
    return LNV_ERR_NOT_IMPLEMENTED;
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
    if (rt->fft_size == 0u) return LNV_ERR_PRECONDITION;
    return LNV_ERR_NOT_IMPLEMENTED;
}

LnvResult lnv_audio_waveform_builder_create(LnvContext *ctx, const LnvAudioWaveformDesc *desc,
                                            uint32_t channels, LnvAudioWaveformBuilder **out_builder)
{
    (void)desc;
    if (out_builder != NULL) *out_builder = NULL;
    if (ctx == NULL || out_builder == NULL || channels == 0u || channels > LNV_AUDIO_MAX_CHANNELS) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    return LNV_ERR_NOT_IMPLEMENTED;
}

LnvResult lnv_audio_waveform_builder_push_f32(LnvAudioWaveformBuilder *b, const float *interleaved_pcm,
                                              uint32_t frame_count)
{
    if (b == NULL || (frame_count > 0u && interleaved_pcm == NULL)) return LNV_ERR_INVALID_ARGUMENT;
    return LNV_ERR_NOT_IMPLEMENTED;
}

LnvResult lnv_audio_waveform_builder_finish(LnvAudioWaveformBuilder *b,
                                            LnvAudioWaveform **out_waveform)
{
    if (out_waveform != NULL) *out_waveform = NULL;
    if (b == NULL || out_waveform == NULL) return LNV_ERR_INVALID_ARGUMENT;
    return LNV_ERR_NOT_IMPLEMENTED;
}

void lnv_audio_waveform_builder_destroy(LnvAudioWaveformBuilder *b)
{
    (void)b;
}

void lnv_audio_waveform_destroy(LnvAudioWaveform *wf)
{
    (void)wf;
}

uint32_t lnv_audio_waveform_level_count(const LnvAudioWaveform *wf)
{
    (void)wf;
    return 0u;
}

uint32_t lnv_audio_waveform_level_peaks(const LnvAudioWaveform *wf, uint32_t level,
                                        const LnvAudioPeak **out_peaks)
{
    (void)wf;
    (void)level;
    if (out_peaks != NULL) *out_peaks = NULL;
    return 0u;
}

LnvResult lnv_audio_bpm_detect(LnvContext *ctx, const float *interleaved_pcm, uint32_t frame_count,
                               uint32_t sample_rate, uint32_t channels, LnvAudioBpmResult *out_result)
{
    if (out_result != NULL) memset(out_result, 0, sizeof(*out_result));
    if (ctx == NULL || out_result == NULL || (frame_count > 0u && interleaved_pcm == NULL)
        || sample_rate < LNV_AUDIO_MIN_SAMPLE_RATE || sample_rate > LNV_AUDIO_MAX_SAMPLE_RATE
        || channels == 0u || channels > LNV_AUDIO_MAX_CHANNELS) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    return LNV_ERR_NOT_IMPLEMENTED;
}
