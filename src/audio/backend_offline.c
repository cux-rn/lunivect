/*
 * Lunivect Audio - deterministic offline backend & BITPERFECT negotiation verifier
 * (RFC-0012 §3.2, §5.1, §5.2; ADR-0013 condition 2).
 * SPDX-License-Identifier: MIT
 */
#include "audio_internal.h"

#include <stdio.h>

/* ==== BITPERFECT Negotiation Verifier (ADR-0013 condition 2, unit-testable) ================== */

LnvResult lnv_audio_verify_bitperfect_negotiation_(LnvAudioSpec requested,
                                                   const LnvAudioBitperfectProbe_ *probe)
{
    LnvAudioSpec dev;

    if (probe == NULL || !lnv_audio_spec_valid_(requested)) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    /* BITPERFECT requires integer PCM (no float pass-through). */
    if (!lnv_audio_format_is_integer_(requested.format)) {
        return LNV_ERR_UNSUPPORTED;
    }
    /* Platform boundaries (RFC-0012 §3.2): */
    if (probe->platform_kind == LNV_AUDIO_PLATFORM_ANDROID) {
        return LNV_ERR_UNSUPPORTED;
    }
    if (probe->platform_kind == LNV_AUDIO_PLATFORM_MACOS) {
        /* macOS Core Audio HAL maxes out at 24-bit integer; reject full 32-bit S32. */
        if (lnv_audio_effective_valid_bits_(requested) > 24u) {
            return LNV_ERR_UNSUPPORTED;
        }
    }
    if (probe->platform_kind == LNV_AUDIO_PLATFORM_LINUX) {
        if (!probe->is_alsa_hw_device) {
            return LNV_ERR_UNSUPPORTED;
        }
    }

    /* Exclusive/hog mode and passthrough converter are mandatory. */
    if (!probe->is_exclusive || !probe->converter_is_passthrough) {
        return LNV_ERR_UNSUPPORTED;
    }

    dev.format = probe->internal_format;
    dev.sample_rate = probe->internal_sample_rate;
    dev.channels = probe->internal_channels;
    dev.valid_bits = probe->internal_valid_bits;
    if (!lnv_audio_spec_valid_(dev)) {
        return LNV_ERR_UNSUPPORTED;
    }
    if (!lnv_audio_bitperfect_specs_compatible_(requested, dev)) {
        return LNV_ERR_UNSUPPORTED;
    }
    return LNV_OK;
}

/* ==== Offline Backend State ================================================================== */

typedef struct LnvAudioOfflineEngine_ {
    LnvAudioDeviceInfo devices[3];
    uint32_t           device_count;
    bool               default_bitperfect_mismatch;
} LnvAudioOfflineEngine_;

typedef struct LnvAudioOfflineOutput_ {
    char  active_device_id[256];
    float hw_volume;
    bool  has_hw_volume;
} LnvAudioOfflineOutput_;

static const LnvAudioDeviceInfo *lnv_offline_find_device_(const LnvAudioOfflineEngine_ *oe,
                                                          const char *device_id)
{
    uint32_t i;
    if (device_id == NULL || device_id[0] == '\0') {
        for (i = 0u; i < oe->device_count; i++) {
            if (oe->devices[i].is_default) return &oe->devices[i];
        }
        return oe->device_count > 0u ? &oe->devices[0] : NULL;
    }
    for (i = 0u; i < oe->device_count; i++) {
        if (strcmp(oe->devices[i].id, device_id) == 0) {
            return &oe->devices[i];
        }
    }
    return NULL;
}

static LnvResult lnv_offline_engine_init_(LnvAudioEngine *engine)
{
    LnvAudioOfflineEngine_ *oe = (LnvAudioOfflineEngine_ *)lnv_alloc(
        engine->alloc, sizeof(LnvAudioOfflineEngine_), LNV_ALIGNOF(LnvAudioOfflineEngine_));
    if (oe == NULL) return LNV_ERR_OUT_OF_MEMORY;
    memset(oe, 0, sizeof(*oe));

    oe->device_count = 2u;
    snprintf(oe->devices[0].id, sizeof(oe->devices[0].id), "offline-default");
    snprintf(oe->devices[0].name, sizeof(oe->devices[0].name), "Offline Virtual Playback (48 kHz)");
    oe->devices[0].is_default = true;
    oe->devices[0].native_sample_rate = 48000u;
    oe->devices[0].native_channels = 2u;

    snprintf(oe->devices[1].id, sizeof(oe->devices[1].id), "offline-hifi-dac");
    snprintf(oe->devices[1].name, sizeof(oe->devices[1].name), "Offline Virtual Hi-Fi DAC (96 kHz)");
    oe->devices[1].is_default = false;
    oe->devices[1].native_sample_rate = 96000u;
    oe->devices[1].native_channels = 2u;

    engine->backend_data = oe;
    return LNV_OK;
}

static void lnv_offline_engine_shutdown_(LnvAudioEngine *engine)
{
    if (engine->backend_data != NULL) {
        lnv_free(engine->alloc, engine->backend_data,
                 sizeof(LnvAudioOfflineEngine_), LNV_ALIGNOF(LnvAudioOfflineEngine_));
        engine->backend_data = NULL;
    }
}

static LnvResult lnv_offline_list_devices_(LnvAudioEngine *engine,
                                           LnvAudioDeviceInfo *out_devices,
                                           uint32_t max,
                                           uint32_t *out_count)
{
    const LnvAudioOfflineEngine_ *oe = (const LnvAudioOfflineEngine_ *)engine->backend_data;
    uint32_t i;
    uint32_t n;
    *out_count = oe->device_count;
    if (out_devices == NULL || max == 0u) return LNV_OK;
    n = oe->device_count < max ? oe->device_count : max;
    for (i = 0u; i < n; i++) {
        out_devices[i] = oe->devices[i];
    }
    return LNV_OK;
}

static LnvResult lnv_offline_probe_format_(LnvAudioEngine *engine,
                                           const char *device_id,
                                           LnvAudioMode mode,
                                           LnvAudioSpec spec)
{
    const LnvAudioOfflineEngine_ *oe = (const LnvAudioOfflineEngine_ *)engine->backend_data;
    const LnvAudioDeviceInfo *dev = lnv_offline_find_device_(oe, device_id);
    if (dev == NULL) return LNV_ERR_NOT_FOUND;

    if (mode == LNV_AUDIO_MODE_BITPERFECT) {
        LnvAudioBitperfectProbe_ p;
        if (!lnv_audio_spec_valid_(spec) || !lnv_audio_format_is_integer_(spec.format)) {
            return LNV_ERR_UNSUPPORTED;
        }
        if (oe->default_bitperfect_mismatch && dev->is_default
            && spec.sample_rate != dev->native_sample_rate) {
            return LNV_ERR_UNSUPPORTED;
        }
        memset(&p, 0, sizeof(p));
        p.internal_format = spec.format;
        p.internal_channels = spec.channels;
        p.internal_sample_rate = spec.sample_rate;
        p.internal_valid_bits = spec.valid_bits;
        p.is_exclusive = true;
        p.converter_is_passthrough = true;
        p.is_alsa_hw_device = true;
        p.platform_kind = LNV_AUDIO_PLATFORM_OFFLINE;
        return lnv_audio_verify_bitperfect_negotiation_(spec, &p);
    }

    if (spec.format != LNV_AUDIO_FMT_UNKNOWN && !lnv_audio_spec_valid_(spec)) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    return LNV_OK;
}

static LnvResult lnv_offline_configure_output_(LnvAudioOutput *output,
                                               const char *device_id,
                                               LnvAudioSpec req_spec,
                                               LnvAudioOfflineOutput_ *oo)
{
    const LnvAudioOfflineEngine_ *oe = (const LnvAudioOfflineEngine_ *)output->engine->backend_data;
    const LnvAudioDeviceInfo *dev = lnv_offline_find_device_(oe, device_id);
    LnvAudioSpec resolved = req_spec;
    uint32_t period;

    if (dev == NULL) return LNV_ERR_NOT_FOUND;

    if (output->desc.mode == LNV_AUDIO_MODE_BITPERFECT) {
        LnvResult vr = lnv_offline_probe_format_(output->engine, dev->id, LNV_AUDIO_MODE_BITPERFECT, req_spec);
        if (vr != LNV_OK) return vr;
        resolved = req_spec;
        if (resolved.valid_bits == 0u) {
            resolved.valid_bits = lnv_audio_format_bits_(resolved.format);
        }
    } else {
        if (resolved.format == LNV_AUDIO_FMT_UNKNOWN) resolved.format = LNV_AUDIO_FMT_F32;
        if (resolved.sample_rate == 0u) resolved.sample_rate = dev->native_sample_rate;
        if (resolved.channels == 0u) resolved.channels = dev->native_channels;
        if (resolved.valid_bits == 0u) resolved.valid_bits = lnv_audio_format_bits_(resolved.format);
        if (!lnv_audio_spec_valid_(resolved)) return LNV_ERR_INVALID_ARGUMENT;
    }

    period = output->desc.desired_period_frames;
    if (period == 0u) {
        period = (output->desc.mode == LNV_AUDIO_MODE_LOW_LATENCY || output->desc.mode == LNV_AUDIO_MODE_CREATIVE)
            ? 128u : 256u;
    }

    snprintf(oo->active_device_id, sizeof(oo->active_device_id), "%s", dev->id);
    oo->has_hw_volume = false;
    oo->hw_volume = 1.0f;

    output->chain_info.mode = output->desc.mode;
    output->chain_info.requested_spec = req_spec;
    output->chain_info.device_spec = resolved;
    output->chain_info.period_frames = period;
    output->chain_info.device_latency_ns = output->offline_sim_latency_ns;
    output->chain_info.is_exclusive = (output->desc.mode == LNV_AUDIO_MODE_BITPERFECT);
    output->chain_info.is_bitperfect = (output->desc.mode == LNV_AUDIO_MODE_BITPERFECT);
    output->chain_info.has_hardware_volume = false;
    snprintf(output->chain_info.backend_name, sizeof(output->chain_info.backend_name), "offline");
    return LNV_OK;
}

static LnvResult lnv_offline_output_open_(LnvAudioOutput *output, const char *device_id, LnvAudioSpec req_spec)
{
    LnvAudioOfflineOutput_ *oo = (LnvAudioOfflineOutput_ *)lnv_alloc(
        output->alloc, sizeof(LnvAudioOfflineOutput_), LNV_ALIGNOF(LnvAudioOfflineOutput_));
    LnvResult r;
    if (oo == NULL) return LNV_ERR_OUT_OF_MEMORY;
    memset(oo, 0, sizeof(*oo));
    r = lnv_offline_configure_output_(output, device_id, req_spec, oo);
    if (r != LNV_OK) {
        lnv_free(output->alloc, oo, sizeof(LnvAudioOfflineOutput_), LNV_ALIGNOF(LnvAudioOfflineOutput_));
        return r;
    }
    output->backend_output = oo;
    return LNV_OK;
}

static void lnv_offline_output_stop_(LnvAudioOutput *output)
{
    output->offline_stops += 1u;
}

static LnvResult lnv_offline_output_start_(LnvAudioOutput *output)
{
    if (output->offline_sim_start == LNV_OK) output->offline_starts += 1u;
    return output->offline_sim_start;
}

static void lnv_offline_output_close_(LnvAudioOutput *output)
{
    if (output->backend_output != NULL) {
        lnv_free(output->alloc, output->backend_output,
                 sizeof(LnvAudioOfflineOutput_), LNV_ALIGNOF(LnvAudioOfflineOutput_));
        output->backend_output = NULL;
    }
}

static LnvResult lnv_offline_output_reopen_(LnvAudioOutput *output, const char *new_device_id, LnvAudioSpec req_spec)
{
    LnvAudioOfflineOutput_ *oo = (LnvAudioOfflineOutput_ *)output->backend_output;
    if (oo == NULL) return LNV_ERR_PRECONDITION;
    return lnv_offline_configure_output_(output, new_device_id, req_spec, oo);
}

static LnvResult lnv_offline_set_hw_volume_(LnvAudioOutput *output, float volume)
{
    (void)output;
    (void)volume;
    return LNV_ERR_UNSUPPORTED;
}

static int64_t lnv_offline_query_latency_ns_(LnvAudioOutput *output)
{
    return output->offline_sim_latency_ns;
}

static const LnvAudioBackendVtbl_ g_lnv_audio_offline_vtbl_ = {
    "offline",
    lnv_offline_engine_init_,
    lnv_offline_engine_shutdown_,
    lnv_offline_list_devices_,
    lnv_offline_probe_format_,
    lnv_offline_output_open_,
    lnv_offline_output_stop_,
    lnv_offline_output_close_,
    lnv_offline_output_reopen_,
    lnv_offline_set_hw_volume_,
    lnv_offline_query_latency_ns_,
    lnv_offline_output_start_
};

const LnvAudioBackendVtbl_ *lnv_audio_backend_offline_(void)
{
    return &g_lnv_audio_offline_vtbl_;
}

/* ==== Offline Test Simulation Hooks (internal, non-LNV_API) ================================== */

void lnv_audio_offline_set_sim_latency_ns_(LnvAudioOutput *output, int64_t latency_ns)
{
    if (output == NULL) return;
    if (latency_ns < 0) latency_ns = 0;
    output->offline_sim_latency_ns = latency_ns;
    output->chain_info.device_latency_ns = latency_ns;
}

void lnv_audio_offline_set_sim_clock_drift_(LnvAudioOutput *output, double drift_ppm, int64_t jitter_ns)
{
    if (output == NULL) return;
    output->offline_sim_clock_drift_ppm = drift_ppm;
    output->offline_sim_jitter_ns = jitter_ns < 0 ? 0 : jitter_ns;
}

void lnv_audio_offline_trigger_disconnect_(LnvAudioOutput *output)
{
    if (output == NULL) return;
    lnv_atomic_store_u32(&output->backend_disconnect_flag, 1u, LNV_ORDER_RELEASE);
}

void lnv_audio_offline_trigger_default_switch_(LnvAudioOutput *output, const char *new_device_id)
{
    LnvAudioOfflineEngine_ *oe;
    uint32_t i;
    if (output == NULL || output->engine == NULL || (output->engine->flags & LNV_AUDIO_ENGINE_OFFLINE) == 0u) {
        return;
    }
    oe = (LnvAudioOfflineEngine_ *)output->engine->backend_data;
    if (oe != NULL && new_device_id != NULL && new_device_id[0] != '\0') {
        for (i = 0u; i < oe->device_count; i++) {
            oe->devices[i].is_default = (strcmp(oe->devices[i].id, new_device_id) == 0);
        }
    }
    lnv_atomic_store_u32(&output->backend_default_changed, 1u, LNV_ORDER_RELEASE);
}

LnvResult lnv_audio_offline_set_stream_rate_(LnvAudioOutput *output, LnvAudioStream stream, float rate)
{
    LnvAudioCmd_ cmd;
    if (output == NULL || stream.id == 0u || rate < 0.25f || rate > 4.0f) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    memset(&cmd, 0, sizeof(cmd));
    cmd.kind = LNV_AUDIO_CMD_STREAM_RATE;
    cmd.target_id = stream.id;
    cmd.f32_arg = rate;
    if (!lnv_spsc_ring_push(&output->cmd_ring, &cmd)) return LNV_ERR_BUSY;
    return LNV_OK;
}

void lnv_audio_offline_set_bitperfect_mismatch_on_default_(LnvAudioEngine *engine, bool mismatch)
{
    LnvAudioOfflineEngine_ *oe;
    if (engine == NULL || (engine->flags & LNV_AUDIO_ENGINE_OFFLINE) == 0u) return;
    oe = (LnvAudioOfflineEngine_ *)engine->backend_data;
    if (oe != NULL) {
        oe->default_bitperfect_mismatch = mismatch;
    }
}
