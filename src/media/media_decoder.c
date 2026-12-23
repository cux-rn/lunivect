/*
 * Lunivect Media - common LnvMediaAudioDecoder dispatch, format negotiation & feeder guard
 * (T3-MED-01, RFC-0013 §3.5).
 * SPDX-License-Identifier: MIT
 */
#include "media_internal.h"

LnvResult lnv_media_negotiate_spec_(LnvContext *ctx, const LnvAudioSpec *native_spec,
                                    const LnvMediaAudioDecoderDesc *desc, LnvAudioSpec *out_spec)
{
    LnvAudioFormat req_fmt = LNV_AUDIO_FMT_UNKNOWN;
    uint32_t req_valid_bits = 0u;
    LnvAudioSpec spec = *native_spec;

    if (desc != NULL) {
        if (desc->size != 0u && desc->size < sizeof(uint32_t)) {
            return LNV_ERR_INVALID_ARGUMENT;
        }
        if (desc->size == 0u || desc->size >= offsetof(LnvMediaAudioDecoderDesc, output_format) + sizeof(LnvAudioFormat)) {
            req_fmt = desc->output_format;
        }
        if (desc->size == 0u || desc->size >= offsetof(LnvMediaAudioDecoderDesc, output_valid_bits) + sizeof(uint32_t)) {
            req_valid_bits = desc->output_valid_bits;
        }
    }

    if (req_fmt == LNV_AUDIO_FMT_UNKNOWN) {
        if (req_valid_bits != 0u) {
            uint32_t container_bits = lnv_media_bits_per_sample_(spec.format);
            uint32_t native_vbits = spec.valid_bits != 0u ? spec.valid_bits : container_bits;
            if (req_valid_bits > container_bits) {
                return lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT,
                                        "media: output_valid_bits (%u) exceeds container width (%u)",
                                        (unsigned)req_valid_bits, (unsigned)container_bits);
            }
            if (spec.format != LNV_AUDIO_FMT_F32 && req_valid_bits < native_vbits) {
                return lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT,
                                        "media: lossy integer narrowing (%u -> %u bits) is forbidden",
                                        (unsigned)native_vbits, (unsigned)req_valid_bits);
            }
            spec.valid_bits = req_valid_bits;
        }
        *out_spec = spec;
        return LNV_OK;
    }

    if (req_fmt == LNV_AUDIO_FMT_F32) {
        if (req_valid_bits != 0u && req_valid_bits != 32u) {
            return LNV_ERR_INVALID_ARGUMENT;
        }
        spec.format = LNV_AUDIO_FMT_F32;
        spec.valid_bits = 32u;
        *out_spec = spec;
        return LNV_OK;
    }

    if (req_fmt != LNV_AUDIO_FMT_S16 && req_fmt != LNV_AUDIO_FMT_S24_PACKED && req_fmt != LNV_AUDIO_FMT_S32) {
        return LNV_ERR_INVALID_ARGUMENT;
    }

    {
        uint32_t req_container_bits = lnv_media_bits_per_sample_(req_fmt);
        uint32_t native_container_bits = lnv_media_bits_per_sample_(native_spec->format);
        uint32_t native_vbits = native_spec->valid_bits != 0u ? native_spec->valid_bits : native_container_bits;
        uint32_t eff_vbits = req_valid_bits != 0u ? req_valid_bits
                           : (native_spec->format != LNV_AUDIO_FMT_F32 && native_vbits <= req_container_bits
                              ? native_vbits : req_container_bits);

        if (req_valid_bits > req_container_bits) {
            return lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT,
                                    "media: output_valid_bits (%u) exceeds requested container (%u)",
                                    (unsigned)req_valid_bits, (unsigned)req_container_bits);
        }
        /* RFC-0013 §3.5: reject lossy integer narrowing (e.g. 24-bit FLAC/WAV -> S16). */
        if (native_spec->format != LNV_AUDIO_FMT_F32
            && (req_container_bits < native_vbits || eff_vbits < native_vbits)) {
            return lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT,
                                    "media: lossy integer narrowing (%u-bit native -> %u-bit requested) is forbidden",
                                    (unsigned)native_vbits,
                                    (unsigned)(eff_vbits < req_container_bits ? eff_vbits : req_container_bits));
        }
        spec.format = req_fmt;
        spec.valid_bits = eff_vbits;
    }

    *out_spec = spec;
    return LNV_OK;
}

static bool lnv_media_decoder_check_not_attached_(const LnvMediaAudioDecoder *dec)
{
    if (lnv_atomic_load_u32(&dec->attached_to_feeder, LNV_ORDER_ACQUIRE) != 0u) {
        LNV_ASSERT(false); /* direct decoder call while attached to an active LnvMediaAudioFeeder */
        return false;
    }
    return true;
}

static LnvResult lnv_media_audio_decoder_create_impl_(LnvMediaSource *source,
                                                      const LnvMediaAudioDecoderDesc *desc,
                                                      bool for_player,
                                                      LnvMediaAudioDecoder **out_decoder)
{
    uint32_t track_idx = 0u;
    LnvMediaAudioDecoder *dec;
    LnvResult r;

    if (out_decoder != NULL) *out_decoder = NULL;
    if (source == NULL || out_decoder == NULL) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    if (!for_player) {
        if (lnv_atomic_load_u32(&source->attached_to_feeder, LNV_ORDER_ACQUIRE) != 0u) {
            LNV_ASSERT(false); /* decoder_create on source attached to an active feeder */
            return LNV_ERR_BUSY;
        }
        if (lnv_atomic_load_u32(&source->attached_to_player, LNV_ORDER_ACQUIRE) != 0u ||
            source->active_decoder != NULL || source->active_video_decoder != NULL) {
            return LNV_ERR_BUSY;
        }
    } else if (source->active_decoder != NULL) {
        return LNV_ERR_BUSY;
    }
    if (desc != NULL) {
        if (desc->size != 0u && desc->size < sizeof(uint32_t)) {
            return LNV_ERR_INVALID_ARGUMENT;
        }
        if (desc->size == 0u || desc->size >= offsetof(LnvMediaAudioDecoderDesc, track_index) + sizeof(uint32_t)) {
            track_idx = desc->track_index;
        }
    }
    if (track_idx >= source->track_count) {
        return LNV_ERR_NOT_FOUND;
    }

    dec = (LnvMediaAudioDecoder *)lnv_alloc(source->alloc, sizeof(*dec), LNV_ALIGNOF(LnvMediaAudioDecoder));
    if (dec == NULL) return LNV_ERR_OUT_OF_MEMORY;
    memset(dec, 0, sizeof(*dec));
    dec->ctx = source->ctx;
    dec->alloc = source->alloc;
    dec->source = source;
    dec->native_spec = source->track.native_spec;

    r = lnv_media_negotiate_spec_(source->ctx, &dec->native_spec, desc, &dec->output_spec);
    if (r != LNV_OK) {
        lnv_free(source->alloc, dec, sizeof(*dec), LNV_ALIGNOF(LnvMediaAudioDecoder));
        return r;
    }

    switch (source->track.backend_layer) {
        case LNV_MEDIA_LAYER_BUILTIN_DR_LIBS:
            r = lnv_media_drlibs_create_(dec);
            break;
        case LNV_MEDIA_LAYER_XIPH:
            r = lnv_media_xiph_create_(dec);
            break;
        case LNV_MEDIA_LAYER_PLATFORM:
            r = lnv_media_platform_create_(dec);
            break;
        default:
            r = LNV_ERR_UNSUPPORTED;
            break;
    }

    if (r != LNV_OK) {
        lnv_free(source->alloc, dec, sizeof(*dec), LNV_ALIGNOF(LnvMediaAudioDecoder));
        return r;
    }

    (void)lnv_media_mul_div_u64_(source->mp4_info.lead_frames, dec->output_spec.sample_rate,
                                 dec->native_spec.sample_rate, &dec->lead_frames);
    dec->lead_left = dec->lead_frames;
    source->active_decoder = dec;
    *out_decoder = dec;
    return LNV_OK;
}

LnvResult lnv_media_audio_decoder_create(LnvMediaSource *source, const LnvMediaAudioDecoderDesc *desc,
                                         LnvMediaAudioDecoder **out_decoder)
{
    return lnv_media_audio_decoder_create_impl_(source, desc, false, out_decoder);
}

LnvResult lnv_media_audio_decoder_create_for_player_(LnvMediaSource *source,
                                                     const LnvMediaAudioDecoderDesc *desc,
                                                     LnvMediaAudioDecoder **out_decoder)
{
    return lnv_media_audio_decoder_create_impl_(source, desc, true, out_decoder);
}

void lnv_media_audio_decoder_destroy(LnvMediaAudioDecoder *decoder)
{
    const LnvAllocator *alloc;
    if (decoder == NULL) return;
    LNV_ASSERT(lnv_atomic_load_u32(&decoder->attached_to_feeder, LNV_ORDER_ACQUIRE) == 0u);
    if (decoder->vtbl != NULL && decoder->vtbl->destroy != NULL) {
        decoder->vtbl->destroy(decoder);
    }
    if (decoder->source != NULL && decoder->source->active_decoder == decoder) {
        decoder->source->active_decoder = NULL;
    }
    alloc = decoder->alloc;
    lnv_free(alloc, decoder, sizeof(*decoder), LNV_ALIGNOF(LnvMediaAudioDecoder));
}

LnvResult lnv_media_audio_decoder_spec(const LnvMediaAudioDecoder *decoder, LnvAudioSpec *out_spec)
{
    if (decoder == NULL || out_spec == NULL) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    if (!lnv_media_decoder_check_not_attached_(decoder)) {
        return LNV_ERR_BUSY;
    }
    *out_spec = decoder->output_spec;
    return LNV_OK;
}

LnvResult lnv_media_audio_read_(LnvMediaAudioDecoder *dec, void *out_pcm, uint32_t max_frames, uint32_t *out_read)
{
    if (dec->lead_left > 0u && max_frames > 0u) {
        const uint32_t n = dec->lead_left < max_frames ? (uint32_t)dec->lead_left : max_frames;
        memset(out_pcm, 0, (size_t)n * lnv_media_bytes_per_sample_(dec->output_spec.format) * dec->output_spec.channels);
        dec->lead_left -= n;
        *out_read = n;
        return LNV_OK;
    }
    return dec->vtbl->read_frames(dec, out_pcm, max_frames, out_read);
}

LnvResult lnv_media_audio_seek_(LnvMediaAudioDecoder *dec, uint64_t target_frame, LnvMediaSeekMode mode,
                                uint64_t *out_actual)
{
    const uint64_t lead = dec->lead_frames;
    uint64_t actual = 0u;
    LnvResult r;
    dec->lead_left = 0u; /* if the jump fails, reading has to fail as well */
    r = dec->vtbl->seek(dec, target_frame > lead ? target_frame - lead : 0u, mode, &actual);
    if (r != LNV_OK) return r;
    if (target_frame < lead) dec->lead_left = lead - target_frame;
    if (out_actual != NULL) *out_actual = target_frame < lead ? target_frame : lead + actual;
    return LNV_OK;
}

LnvResult lnv_media_audio_decoder_read_frames(LnvMediaAudioDecoder *decoder, void *out_pcm,
                                              uint32_t max_frames, uint32_t *out_frames_read)
{
    uint32_t clamped;
    if (out_frames_read != NULL) *out_frames_read = 0u;
    if (decoder == NULL || out_frames_read == NULL || (out_pcm == NULL && max_frames > 0u)) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    if (!lnv_media_decoder_check_not_attached_(decoder)) {
        return LNV_ERR_BUSY;
    }
    if (max_frames == 0u) return LNV_OK;
    /* ADR-0015 §3 / RFC-0013 §2: clamp > 65,536 frames to short read returning LNV_OK. */
    clamped = max_frames > LNV_MEDIA_MAX_READ_FRAMES ? LNV_MEDIA_MAX_READ_FRAMES : max_frames;
    return lnv_media_audio_read_(decoder, out_pcm, clamped, out_frames_read);
}

LnvResult lnv_media_audio_decoder_seek(LnvMediaAudioDecoder *decoder, uint64_t target_frame,
                                       LnvMediaSeekMode mode, uint64_t *out_actual_frame)
{
    if (decoder == NULL || (mode != LNV_MEDIA_SEEK_EXACT && mode != LNV_MEDIA_SEEK_FAST)) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    if (!lnv_media_decoder_check_not_attached_(decoder)) {
        return LNV_ERR_BUSY;
    }
    if (!decoder->source->track.is_seekable) { /* also false for a chained Ogg in a seekable file */
        return LNV_ERR_UNSUPPORTED;
    }
    return lnv_media_audio_seek_(decoder, target_frame, mode, out_actual_frame);
}
