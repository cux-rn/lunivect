/*
 * Lunivect Audio - Signalsmith Stretch 1.4.0 C++17 internal wrapper (T3-AUD-02, ADR-0014, RFC-0012).
 * SPDX-License-Identifier: MIT
 *
 * Single internal C++17 translation unit isolating Signalsmith Stretch + signalsmith-linear:
 * - Zero C++ headers or types leak into public headers;
 * - All std::bad_alloc exceptions from configure()/preset*() are caught on the owner thread and
 *   converted to LNV_ERR_OUT_OF_MEMORY (ADR-0014 condition 1);
 * - Planar scratch buffers are pre-allocated on creation via LnvAllocator so process_rt() executes
 *   with ZERO heap allocations, ZERO global operator new/delete, ZERO locks, and ZERO logs.
 */
#include "../audio_internal.h"

#include <cmath>
#include <cstring>
#include <new>

#if defined(__clang__)
#  pragma clang diagnostic push
#  pragma clang diagnostic ignored "-Weverything"
#elif defined(__GNUC__)
#  pragma GCC diagnostic push
#  pragma GCC diagnostic ignored "-Wconversion"
#  pragma GCC diagnostic ignored "-Wshadow"
#  pragma GCC diagnostic ignored "-Wunused-parameter"
#  pragma GCC diagnostic ignored "-Wsign-conversion"
#elif defined(_MSC_VER)
#  pragma warning(push, 0)
#endif
#include <signalsmith-stretch.h>
#if defined(__clang__)
#  pragma clang diagnostic pop
#elif defined(__GNUC__)
#  pragma GCC diagnostic pop
#elif defined(_MSC_VER)
#  pragma warning(pop)
#endif

#define LNV_AUDIO_STRETCH_MAX_OUT_FRAMES LNV_AUDIO_MAX_RT_BLOCK_FRAMES
#define LNV_AUDIO_STRETCH_MAX_IN_FRAMES  (LNV_AUDIO_MAX_RT_BLOCK_FRAMES * 2u + 64u)

struct LnvAudioStretchInst_ {
    LnvAudioDspRetireBlob_ retire_node; /* intrusive node so retiring never allocates */
    signalsmith::stretch::SignalsmithStretch<float> stretch;
    uint32_t channels;
    uint32_t sample_rate;
    uint32_t input_latency;
    uint32_t output_latency;
    float   *in_planar;
    float   *out_planar;
    float   *in_ptrs[LNV_AUDIO_MAX_CHANNELS];
    float   *out_ptrs[LNV_AUDIO_MAX_CHANNELS];

    LnvAudioStretchInst_()
        : retire_node{}
        , stretch(0x51A7E1C4L) /* deterministic seed; avoids std::random_device OS IO */
        , channels(0u)
        , sample_rate(0u)
        , input_latency(0u)
        , output_latency(0u)
        , in_planar(nullptr)
        , out_planar(nullptr)
    {
        for (uint32_t c = 0u; c < LNV_AUDIO_MAX_CHANNELS; ++c) {
            in_ptrs[c] = nullptr;
            out_ptrs[c] = nullptr;
        }
    }
};

extern "C" {

LnvResult lnv_audio_stretch_inst_create_(const LnvAllocator *alloc, uint32_t channels,
                                         uint32_t sample_rate, bool cheaper_mode,
                                         LnvAudioStretchInst_ **out_inst)
{
    if (alloc == nullptr || out_inst == nullptr
        || channels == 0u || channels > LNV_AUDIO_MAX_CHANNELS
        || sample_rate < LNV_AUDIO_MIN_SAMPLE_RATE || sample_rate > LNV_AUDIO_MAX_SAMPLE_RATE) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    *out_inst = nullptr;

    size_t in_bytes = 0u;
    size_t out_bytes = 0u;
    if (lnv_mul_overflow_size((size_t)channels, (size_t)LNV_AUDIO_STRETCH_MAX_IN_FRAMES * sizeof(float), &in_bytes)
        || lnv_mul_overflow_size((size_t)channels, (size_t)LNV_AUDIO_STRETCH_MAX_OUT_FRAMES * sizeof(float), &out_bytes)) {
        return LNV_ERR_OUT_OF_MEMORY;
    }

    void *mem = lnv_alloc(alloc, sizeof(LnvAudioStretchInst_), alignof(LnvAudioStretchInst_));
    if (mem == nullptr) return LNV_ERR_OUT_OF_MEMORY;

    LnvAudioStretchInst_ *inst = nullptr;
    try {
        inst = new (mem) LnvAudioStretchInst_();
    } catch (const std::bad_alloc &) {
        lnv_free(alloc, mem, sizeof(LnvAudioStretchInst_), alignof(LnvAudioStretchInst_));
        return LNV_ERR_OUT_OF_MEMORY;
    } catch (...) {
        lnv_free(alloc, mem, sizeof(LnvAudioStretchInst_), alignof(LnvAudioStretchInst_));
        return LNV_ERR_OUT_OF_MEMORY;
    }

    inst->channels = channels;
    inst->sample_rate = sample_rate;
    inst->in_planar = static_cast<float *>(lnv_alloc(alloc, in_bytes, 16u));
    inst->out_planar = static_cast<float *>(lnv_alloc(alloc, out_bytes, 16u));
    if (inst->in_planar == nullptr || inst->out_planar == nullptr) {
        lnv_audio_stretch_inst_free_(alloc, inst);
        return LNV_ERR_OUT_OF_MEMORY;
    }
    std::memset(inst->in_planar, 0, in_bytes);
    std::memset(inst->out_planar, 0, out_bytes);
    for (uint32_t c = 0u; c < channels; ++c) {
        inst->in_ptrs[c] = inst->in_planar + (size_t)c * (size_t)LNV_AUDIO_STRETCH_MAX_IN_FRAMES;
        inst->out_ptrs[c] = inst->out_planar + (size_t)c * (size_t)LNV_AUDIO_STRETCH_MAX_OUT_FRAMES;
    }

    try {
        if (cheaper_mode) {
            inst->stretch.presetCheaper(static_cast<int>(channels), static_cast<float>(sample_rate));
        } else {
            inst->stretch.presetDefault(static_cast<int>(channels), static_cast<float>(sample_rate));
        }
        inst->stretch.setTransposeSemitones(0.0f);
    } catch (const std::bad_alloc &) {
        lnv_audio_stretch_inst_free_(alloc, inst);
        return LNV_ERR_OUT_OF_MEMORY;
    } catch (...) {
        lnv_audio_stretch_inst_free_(alloc, inst);
        return LNV_ERR_OUT_OF_MEMORY;
    }

    const int in_lat = inst->stretch.inputLatency();
    const int out_lat = inst->stretch.outputLatency();
    inst->input_latency = in_lat > 0 ? static_cast<uint32_t>(in_lat) : 0u;
    inst->output_latency = out_lat > 0 ? static_cast<uint32_t>(out_lat) : 0u;

    *out_inst = inst;
    return LNV_OK;
}

void lnv_audio_stretch_inst_free_(const LnvAllocator *alloc, void *ptr)
{
    if (ptr == nullptr) return;
    LnvAudioStretchInst_ *inst = static_cast<LnvAudioStretchInst_ *>(ptr);
    if (inst->in_planar != nullptr) {
        lnv_free(alloc, inst->in_planar,
                 (size_t)inst->channels * (size_t)LNV_AUDIO_STRETCH_MAX_IN_FRAMES * sizeof(float), 16u);
        inst->in_planar = nullptr;
    }
    if (inst->out_planar != nullptr) {
        lnv_free(alloc, inst->out_planar,
                 (size_t)inst->channels * (size_t)LNV_AUDIO_STRETCH_MAX_OUT_FRAMES * sizeof(float), 16u);
        inst->out_planar = nullptr;
    }
    inst->~LnvAudioStretchInst_();
    lnv_free(alloc, inst, sizeof(LnvAudioStretchInst_), alignof(LnvAudioStretchInst_));
}

LnvAudioDspRetireBlob_ *lnv_audio_stretch_inst_retire_node_(LnvAudioStretchInst_ *inst)
{
    return inst != nullptr ? &inst->retire_node : nullptr;
}

uint32_t lnv_audio_stretch_inst_input_latency_(const LnvAudioStretchInst_ *inst)
{
    return inst != nullptr ? inst->input_latency : 0u;
}

uint32_t lnv_audio_stretch_inst_output_latency_(const LnvAudioStretchInst_ *inst)
{
    return inst != nullptr ? inst->output_latency : 0u;
}

void lnv_audio_stretch_inst_reset_rt_(LnvAudioStretchInst_ *inst)
{
    if (inst == nullptr) return;
    inst->stretch.reset();
}

void lnv_audio_stretch_inst_set_pitch_rt_(LnvAudioStretchInst_ *inst, float semitones)
{
    if (inst == nullptr) return;
    inst->stretch.setTransposeSemitones(semitones);
}

void lnv_audio_stretch_inst_process_rt_(LnvAudioStretchInst_ *inst,
                                        const float *in_interleaved, uint32_t in_frames,
                                        float *out_interleaved, uint32_t out_frames)
{
    if (inst == nullptr || out_interleaved == nullptr || out_frames == 0u) return;

    const uint32_t ch = inst->channels;
    uint32_t in_n = in_frames;
    uint32_t out_n = out_frames;
    if (in_n > LNV_AUDIO_STRETCH_MAX_IN_FRAMES) in_n = LNV_AUDIO_STRETCH_MAX_IN_FRAMES;
    if (out_n > LNV_AUDIO_STRETCH_MAX_OUT_FRAMES) out_n = LNV_AUDIO_STRETCH_MAX_OUT_FRAMES;

    if (in_interleaved != nullptr && in_n > 0u) {
        for (uint32_t f = 0u; f < in_n; ++f) {
            const float *row = in_interleaved + (size_t)f * (size_t)ch;
            for (uint32_t c = 0u; c < ch; ++c) {
                inst->in_ptrs[c][f] = row[c];
            }
        }
    } else if (in_n > 0u) {
        for (uint32_t c = 0u; c < ch; ++c) {
            std::memset(inst->in_ptrs[c], 0, (size_t)in_n * sizeof(float));
        }
    }

    inst->stretch.process(inst->in_ptrs, static_cast<int>(in_n),
                          inst->out_ptrs, static_cast<int>(out_n));

    for (uint32_t f = 0u; f < out_n; ++f) {
        float *row = out_interleaved + (size_t)f * (size_t)ch;
        for (uint32_t c = 0u; c < ch; ++c) {
            float v = inst->out_ptrs[c][f];
            row[c] = std::isfinite(v) ? v : 0.0f;
        }
    }
    if (out_n < out_frames) {
        std::memset(out_interleaved + (size_t)out_n * (size_t)ch, 0,
                    (size_t)(out_frames - out_n) * (size_t)ch * sizeof(float));
    }
}

} /* extern "C" */
