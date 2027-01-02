/*
 * Lunivect Media - Layer 2 xiph decoders: Ogg Opus (pre_skip + output_gain + EOS granulepos trim)
 * and Ogg Vorbis (libvorbisfile) (T3-MED-01, RFC-0013, ADR-0014, ADR-0015).
 * SPDX-License-Identifier: MIT
 */
#include "media_internal.h"

#if defined(LNV_MEDIA_HAS_OGG)
#  include <ogg/ogg.h>
#endif
#if defined(LNV_MEDIA_HAS_OPUS)
#  include <opus.h>
#  include <opus_multistream.h>
#endif
#if defined(LNV_MEDIA_HAS_VORBIS)
#  include <vorbis/codec.h>
#  include <vorbis/vorbisfile.h>
#endif

/* ==== Shared Ogg Tail Scanner (Chained Ogg Detection & Last Granulepos) ====================== */

#if defined(LNV_MEDIA_HAS_OGG)

#define LNV_OGG_MAX_PROBE_PAGES  4096u /* an hour, with the usual page for every second */
#define LNV_OGG_MAX_RESYNC_BYTES 65536u

typedef struct OggBufReader_ {
    LnvMediaReader_ *r;
    int64_t          total_sz;
    int64_t          buf_off;
    size_t           buf_len;
    uint8_t          buf[4096];
} OggBufReader_;

static bool ogg_buf_read_at_(OggBufReader_ *br, int64_t pos, uint8_t *dst, size_t n)
{
    size_t done = 0u;
    if (pos < 0 || n > (size_t)(br->total_sz - pos)) return false;
    while (done < n) {
        int64_t cur = pos + (int64_t)done;
        if (cur < br->buf_off || cur >= br->buf_off + (int64_t)br->buf_len) {
            int64_t rem = br->total_sz - cur;
            size_t want = rem < (int64_t)sizeof(br->buf) ? (size_t)rem : sizeof(br->buf);
            int64_t got = lnv_mr_read_at_(br->r, cur, br->buf, want);
            if (got <= 0) return false;
            br->buf_off = cur;
            br->buf_len = (size_t)got;
        }
        {
            size_t off = (size_t)(cur - br->buf_off);
            size_t avail = br->buf_len - off;
            size_t take = (n - done) < avail ? (n - done) : avail;
            memcpy(dst + done, br->buf + off, take);
            done += take;
        }
    }
    return true;
}

static void lnv_ogg_scan_tail_(LnvMediaReader_ *r, int64_t base_offset, uint32_t bos_serial,
                               bool *out_chained, int64_t *out_last_granule)
{
    int64_t total_sz;
    int64_t pos;
    int64_t last_gran = -1;
    bool chained = false;
    bool seen_opus_bos = false;
    uint32_t pages = 0u;
    uint32_t resync = 0u;
    bool failed = false;
    OggBufReader_ br;

    *out_chained = false;
    *out_last_granule = -1;
    if (!r->is_seekable) return;
    total_sz = lnv_mr_size_(r);
    if (total_sz <= base_offset) return;

    /* KI-327: walk Ogg page headers from start to detect any second OpusHead BOS page regardless of
     * serial number or link length (e.g. `cat a.opus a.opus` with >64 KiB per link), while skipping
     * page bodies. Every page is a read, so a longer file is only looked at in its last 64 KiB: there the number of
     * the last page tells whether the stream has begun anew behind the pages that were walked. */
    memset(&br, 0, sizeof(br));
    br.r = r;
    br.total_sz = total_sz;
    pos = base_offset;
    while (pos + 27 <= total_sz && pages < LNV_OGG_MAX_PROBE_PAGES) {
        uint8_t h[27];
        uint8_t segs[255];
        uint32_t nsegs, i, body_len = 0u, ser;
        int64_t body_off, page_end, gran;
        bool is_bos;

        if (!ogg_buf_read_at_(&br, pos, h, 27u)) {
            failed = true;
            break;
        }
        if (memcmp(h, "OggS", 4) != 0 || h[4] != 0u) {
            pos += 1;
            if (++resync >= LNV_OGG_MAX_RESYNC_BYTES) break;
            continue;
        }
        nsegs = (uint32_t)h[26];
        if (pos + 27 + (int64_t)nsegs > total_sz) break;
        if (nsegs > 0u && !ogg_buf_read_at_(&br, pos + 27, segs, nsegs)) {
            failed = true;
            break;
        }
        for (i = 0u; i < nsegs; ++i) body_len += (uint32_t)segs[i];
        body_off = pos + 27 + (int64_t)nsegs;
        if (body_off > total_sz - (int64_t)body_len) break;
        page_end = body_off + (int64_t)body_len;

        pages++;
        resync = 0u;
        is_bos = (h[5] & 0x02u) != 0u;
        ser = lnv_media_rd_u32le_(h + 14);
        gran = (int64_t)lnv_media_rd_u64le_(h + 6);

        if (ser != bos_serial) {
            chained = true;
            break;
        }
        if (is_bos) {
            uint8_t head8[8];
            bool is_opus_head = body_len >= 8u && ogg_buf_read_at_(&br, body_off, head8, 8u)
                             && memcmp(head8, "OpusHead", 8) == 0;
            if (is_opus_head) {
                if (seen_opus_bos) {
                    chained = true;
                    break;
                }
                seen_opus_bos = true;
            } else if (seen_opus_bos) {
                chained = true;
                break;
            }
        }
        if (gran >= 0) {
            last_gran = gran;
        }
        pos = page_end;
    }
    if (failed) return; /* what was seen last is not the end */

    if (!chained && pos + 27 <= total_sz && (pages >= LNV_OGG_MAX_PROBE_PAGES || resync >= LNV_OGG_MAX_RESYNC_BYTES)) {
        int64_t start_off = total_sz - 65536;
        size_t window_len;
        uint8_t *buf;
        int64_t got;
        ogg_sync_state oy;
        ogg_page og;
        char *sbuf;
        if (start_off < pos) start_off = pos;
        last_gran = -1;
        window_len = (size_t)(total_sz - start_off);
        buf = window_len > 0u ? (uint8_t *)lnv_alloc(r->alloc, window_len, 1u) : NULL;
        if (buf != NULL) {
            got = lnv_mr_read_at_(r, start_off, buf, window_len);
            if (got > 0) {
                ogg_sync_init(&oy);
                sbuf = ogg_sync_buffer(&oy, (long)got);
                if (sbuf != NULL) {
                    memcpy(sbuf, buf, (size_t)got);
                    ogg_sync_wrote(&oy, (long)got);
                    for (;;) {
                        int pr = ogg_sync_pageout(&oy, &og);
                        uint32_t ser;
                        if (pr == 0) break;
                        if (pr < 0) continue;
                        ser = (uint32_t)ogg_page_serialno(&og);
                        if (ser != bos_serial) chained = true;
                        if (ogg_page_bos(&og) || (uint32_t)ogg_page_pageno(&og) < pages) chained = true;
                        if (ogg_page_granulepos(&og) >= 0) last_gran = (int64_t)ogg_page_granulepos(&og);
                    }
                }
                ogg_sync_clear(&oy);
            }
            lnv_free(r->alloc, buf, window_len, 1u);
        }
    }

    *out_chained = chained;
    *out_last_granule = chained ? -1 : last_gran;
}

static bool lnv_parse_opus_head_(const uint8_t *pkt, size_t len, uint32_t serial, LnvMediaOpusHead_ *out)
{
    uint8_t ver, ch, family;
    memset(out, 0, sizeof(*out));
    if (len < 19u || memcmp(pkt, "OpusHead", 8) != 0) return false;
    ver = pkt[8];
    if ((ver & 0xF0u) != 0u) return false; /* RFC 7845: major version must be 0 */
    ch = pkt[9];
    if (ch == 0u || ch > LNV_MEDIA_MAX_CHANNELS) return false;
    out->channels = ch;
    out->pre_skip = lnv_media_rd_u16le_(pkt + 10);
    out->input_sample_rate = lnv_media_rd_u32le_(pkt + 12);
    out->output_gain_q8 = (int16_t)lnv_media_rd_u16le_(pkt + 16);
    family = pkt[18];
    out->mapping_family = family;
    out->serial = serial;

    if (family == 0u) {
        if (ch > 2u) return false;
        out->stream_count = 1u;
        out->coupled_count = (ch == 2u) ? 1u : 0u;
        out->channel_mapping[0] = 0u;
        out->channel_mapping[1] = 1u;
    } else {
        uint8_t sc, cc;
        uint32_t i;
        if (len < 21u + (size_t)ch) return false;
        sc = pkt[19];
        cc = pkt[20];
        if (sc == 0u || cc > sc || (uint32_t)sc + (uint32_t)cc > 255u) return false;
        out->stream_count = sc;
        out->coupled_count = cc;
        for (i = 0u; i < (uint32_t)ch; i++) {
            out->channel_mapping[i] = pkt[21u + i];
        }
    }
    out->valid = true;
    return true;
}

#endif /* LNV_MEDIA_HAS_OGG */

/* ==== Vorbis ov_callbacks Shim =============================================================== */

#if defined(LNV_MEDIA_HAS_VORBIS)

typedef struct VorbisIo_ {
    LnvMediaReader_ *reader;
    int64_t          base_offset;
    int64_t          cur_pos;
    bool             io_error;
} VorbisIo_;

static size_t vorbis_read_cb_(void *ptr, size_t size, size_t nmemb, void *datasource)
{
    VorbisIo_ *io = (VorbisIo_ *)datasource;
    size_t want;
    int64_t got;
    if (size == 0u || nmemb == 0u) return 0u;
    if (lnv_mul_overflow_size(size, nmemb, &want)) return 0u;
    got = lnv_mr_read_(io->reader, ptr, want);
    if (got < 0) {
        io->io_error = true;
        return 0u;
    }
    if (got == 0) return 0u;
    io->cur_pos += got;
    return (size_t)got / size;
}

static int vorbis_seek_cb_(void *datasource, ogg_int64_t offset, int whence)
{
    VorbisIo_ *io = (VorbisIo_ *)datasource;
    int64_t target;
    int64_t landed;
    if (!io->reader->is_seekable) return -1;
    if (whence == SEEK_SET) {
        target = io->base_offset + (int64_t)offset;
    } else if (whence == SEEK_CUR) {
        target = io->base_offset + io->cur_pos + (int64_t)offset;
    } else if (whence == SEEK_END) {
        int64_t sz = lnv_mr_size_(io->reader);
        if (sz < 0) return -1;
        target = sz + (int64_t)offset;
    } else {
        return -1;
    }
    if (target < io->base_offset) return -1;
    landed = lnv_mr_seek_(io->reader, target, LNV_MEDIA_SEEK_SET);
    if (landed < io->base_offset) return -1;
    io->cur_pos = landed - io->base_offset;
    return 0;
}

static long vorbis_tell_cb_(void *datasource)
{
    VorbisIo_ *io = (VorbisIo_ *)datasource;
    return (long)io->cur_pos;
}

#endif /* LNV_MEDIA_HAS_VORBIS */

/* ==== Layer 2 Probe ========================================================================== */

LnvResult lnv_media_xiph_probe_(LnvMediaSource *src)
{
#if !defined(LNV_MEDIA_HAS_OGG)
    (void)lnv_context_fail(src->ctx, LNV_ERR_UNSUPPORTED, "media: Ogg support disabled in build");
    return LNV_ERR_UNSUPPORTED;
#else
    ogg_sync_state oy;
    ogg_stream_state os;
    ogg_page og;
    ogg_packet op;
    bool os_init = false;
    bool got_bos = false;
    uint32_t bos_serial = 0u;
    uint32_t pages = 0u;
    LnvResult res = LNV_ERR_INVALID_DATA;

    memset(&op, 0, sizeof(op));

    if (src->reader.is_seekable) {
        if (lnv_mr_seek_(&src->reader, (int64_t)src->audio_start_offset, LNV_MEDIA_SEEK_SET) < 0) {
            return LNV_ERR_IO;
        }
    } else if (src->reader.use_prefix) {
        src->reader.prefix_pos = (size_t)src->audio_start_offset;
    }

    ogg_sync_init(&oy);
    while (pages < 4u && !got_bos) {
        int pr = ogg_sync_pageout(&oy, &og);
        if (pr == 1) {
            pages++;
            if (ogg_page_bos(&og)) {
                bos_serial = (uint32_t)ogg_page_serialno(&og);
                if (ogg_stream_init(&os, (int)bos_serial) == 0) {
                    os_init = true;
                    ogg_stream_pagein(&os, &og);
                    if (ogg_stream_packetout(&os, &op) == 1) {
                        got_bos = true;
                    }
                }
            }
            break;
        }
        {
            char *buf = ogg_sync_buffer(&oy, 4096);
            int64_t n;
            if (buf == NULL) {
                res = LNV_ERR_OUT_OF_MEMORY;
                break;
            }
            n = lnv_mr_read_(&src->reader, buf, 4096u);
            if (n <= 0) break;
            ogg_sync_wrote(&oy, (long)n);
        }
    }

    if (!got_bos) {
        if (os_init) ogg_stream_clear(&os);
        ogg_sync_clear(&oy);
        (void)lnv_context_fail(src->ctx, res, "media: invalid Ogg BOS page");
        return res;
    }

    /* Case A: Ogg Opus */
    if (op.bytes >= 8 && memcmp(op.packet, "OpusHead", 8) == 0) {
#if !defined(LNV_MEDIA_HAS_OPUS)
        ogg_stream_clear(&os);
        ogg_sync_clear(&oy);
        (void)lnv_context_fail(src->ctx, LNV_ERR_UNSUPPORTED, "media: Opus decoder disabled (LNV_MEDIA_CODEC_OPUS=OFF)");
        return LNV_ERR_UNSUPPORTED;
#else
        LnvMediaOpusHead_ head;
        bool chained = false;
        int64_t last_gran = -1;
        uint64_t total_frames = 0u;
        LnvResult vr;

        if (!lnv_parse_opus_head_(op.packet, (size_t)op.bytes, bos_serial, &head)) {
            /* Distinguish >8 channels (UNSUPPORTED) vs 0 channels/corrupt (INVALID_DATA). */
            uint8_t raw_ch = (op.bytes >= 10) ? op.packet[9] : 0u;
            ogg_stream_clear(&os);
            ogg_sync_clear(&oy);
            if (raw_ch > LNV_MEDIA_MAX_CHANNELS) {
                return LNV_ERR_UNSUPPORTED;
            }
            (void)lnv_context_fail(src->ctx, LNV_ERR_INVALID_DATA, "media: corrupt OpusHead packet");
            return LNV_ERR_INVALID_DATA;
        }
        ogg_stream_clear(&os);
        ogg_sync_clear(&oy);

        lnv_ogg_scan_tail_(&src->reader, (int64_t)src->audio_start_offset, bos_serial, &chained, &last_gran);
        if (!chained && last_gran > (int64_t)head.pre_skip) {
            total_frames = (uint64_t)last_gran - (uint64_t)head.pre_skip;
        }
        vr = lnv_media_validate_audio_params_(src->ctx, head.channels, 48000u, total_frames);
        if (vr != LNV_OK) return vr;

        src->opus_head = head;
        memset(&src->track, 0, sizeof(src->track));
        src->track.track_index = 0u;
        src->track.kind = LNV_MEDIA_TRACK_AUDIO;
        src->track.codec = LNV_MEDIA_CODEC_OPUS;
        src->track.backend_layer = LNV_MEDIA_LAYER_XIPH;
        src->track.native_spec.format = LNV_AUDIO_FMT_F32;
        src->track.native_spec.sample_rate = 48000u;
        src->track.native_spec.channels = head.channels;
        src->track.native_spec.valid_bits = 32u;
        src->track.total_frames = chained ? 0u : total_frames;
        src->track.duration_ns = chained ? 0 : lnv_media_frames_to_ns_(total_frames, 48000u);
        src->track.opus_pre_skip = head.pre_skip;
        src->track.opus_output_gain_q8 = head.output_gain_q8;
        src->track.is_seekable = src->reader.is_seekable && !chained;
        src->track.is_chained_ogg = chained;
        src->track.is_bitperfect_capable = false;
        snprintf(src->track.container_name, sizeof(src->track.container_name), "%s", "ogg");
        src->track_count = 1u;
        return LNV_OK;
#endif
    }

    /* Case B: Ogg Vorbis */
    if (op.bytes >= 7 && memcmp(op.packet, "\x01vorbis", 7) == 0) {
        ogg_stream_clear(&os);
        ogg_sync_clear(&oy);
#if !defined(LNV_MEDIA_HAS_VORBIS)
        (void)lnv_context_fail(src->ctx, LNV_ERR_UNSUPPORTED, "media: Vorbis decoder disabled (LNV_MEDIA_CODEC_VORBIS=OFF)");
        return LNV_ERR_UNSUPPORTED;
#else
        VorbisIo_ vio;
        ov_callbacks cbs;
        OggVorbis_File vf;
        vorbis_info *vi;
        bool chained = false;
        uint64_t total_frames = 0u;
        LnvResult vr;

        vio.reader = &src->reader;
        vio.base_offset = (int64_t)src->audio_start_offset;
        vio.cur_pos = 0;
        if (src->reader.is_seekable) {
            (void)lnv_mr_seek_(&src->reader, vio.base_offset, LNV_MEDIA_SEEK_SET);
        } else if (src->reader.use_prefix) {
            src->reader.prefix_pos = (size_t)src->audio_start_offset;
        }
        cbs.read_func  = vorbis_read_cb_;
        cbs.seek_func  = src->reader.is_seekable ? vorbis_seek_cb_ : NULL;
        cbs.close_func = NULL;
        cbs.tell_func  = src->reader.is_seekable ? vorbis_tell_cb_ : NULL;

        if (ov_open_callbacks(&vio, &vf, NULL, 0, cbs) != 0) {
            (void)lnv_context_fail(src->ctx, LNV_ERR_INVALID_DATA, "media: invalid Ogg Vorbis stream");
            return LNV_ERR_INVALID_DATA;
        }
        vi = ov_info(&vf, 0);
        if (vi == NULL) {
            ov_clear(&vf);
            return LNV_ERR_INVALID_DATA;
        }
        if (ov_streams(&vf) > 1) {
            chained = true;
        } else if (src->reader.is_seekable) {
            ogg_int64_t pcm_tot = ov_pcm_total(&vf, -1);
            if (pcm_tot > 0) total_frames = (uint64_t)pcm_tot;
        }
        vr = lnv_media_validate_audio_params_(src->ctx,
                                              vi->channels > 0 ? (uint32_t)vi->channels : 0u,
                                              vi->rate > 0 ? (uint32_t)vi->rate : 0u,
                                              total_frames);
        if (vr != LNV_OK) {
            ov_clear(&vf);
            return vr;
        }
        memset(&src->track, 0, sizeof(src->track));
        src->track.track_index = 0u;
        src->track.kind = LNV_MEDIA_TRACK_AUDIO;
        src->track.codec = LNV_MEDIA_CODEC_VORBIS;
        src->track.backend_layer = LNV_MEDIA_LAYER_XIPH;
        src->track.native_spec.format = LNV_AUDIO_FMT_F32;
        src->track.native_spec.sample_rate = (uint32_t)vi->rate;
        src->track.native_spec.channels = (uint32_t)vi->channels;
        src->track.native_spec.valid_bits = 32u;
        src->track.total_frames = chained ? 0u : total_frames;
        src->track.duration_ns = chained ? 0 : lnv_media_frames_to_ns_(total_frames, (uint32_t)vi->rate);
        src->track.bitrate_bps = vi->bitrate_nominal > 0 ? (uint32_t)vi->bitrate_nominal : 0u;
        src->track.is_seekable = src->reader.is_seekable && !chained;
        src->track.is_chained_ogg = chained;
        src->track.is_bitperfect_capable = false;
        snprintf(src->track.container_name, sizeof(src->track.container_name), "%s", "ogg");
        src->track_count = 1u;
        ov_clear(&vf);
        return LNV_OK;
#endif
    }

    ogg_stream_clear(&os);
    ogg_sync_clear(&oy);
    (void)lnv_context_fail(src->ctx, LNV_ERR_UNSUPPORTED, "media: unsupported Ogg logical bitstream");
    return LNV_ERR_UNSUPPORTED;
#endif /* LNV_MEDIA_HAS_OGG */
}

/* ==== Ogg Opus Decoder ======================================================================= */

#if defined(LNV_MEDIA_HAS_OPUS)

typedef struct OpusDecImpl_ {
    OpusMSDecoder   *ms;
    ogg_sync_state   oy;
    ogg_stream_state os;
    bool             os_inited;
    uint32_t         serial;
    uint32_t         channels;
    uint32_t         pre_skip;
    uint64_t         headers_skipped;  /* 0: need OpusHead, 1: need OpusTags, >=2: audio */
    uint64_t         skip_remaining;   /* samples to discard (pre_skip / seek pre-roll) */
    uint64_t         raw_decoded_pos;  /* cumulative raw 48 kHz samples decoded since stream start */
    uint64_t         cur_frame;        /* post-trim output frame cursor */
    bool             eof;
    bool             io_error;         /* sticky reader I/O failure until seek */
    bool             link_mismatch;    /* a chained link cannot be delivered in the output layout */

    /* Buffered decoded float samples (max 120 ms = 5760 frames * 8 ch). */
    float           *pcm_buf;
    uint32_t         pcm_cap_frames;
    uint32_t         pcm_head;
    uint32_t         pcm_avail;

    /* Current page packet queue so EOS granulepos trimming is exact (RFC 7845 §4.7). */
    int64_t          cur_page_granule;
    bool             cur_page_eos;
} OpusDecImpl_;

static void lnv_opus_convert_out_(const float *src, void *dst, uint32_t frames, uint32_t ch, LnvAudioFormat fmt)
{
    size_t n = (size_t)frames * (size_t)ch;
    if (fmt == LNV_AUDIO_FMT_F32) {
        memcpy(dst, src, n * sizeof(float));
    } else if (fmt == LNV_AUDIO_FMT_S16) {
        int16_t *o = (int16_t *)dst;
        size_t i;
        for (i = 0u; i < n; i++) {
            float x = src[i];
            int32_t v;
            if (x > 1.0f) x = 1.0f;
            else if (x < -1.0f) x = -1.0f;
            v = (int32_t)lrintf(x * 32767.0f);
            if (v > 32767) v = 32767;
            if (v < -32768) v = -32768;
            o[i] = (int16_t)v;
        }
    } else if (fmt == LNV_AUDIO_FMT_S32) {
        int32_t *o = (int32_t *)dst;
        size_t i;
        for (i = 0u; i < n; i++) {
            double x = (double)src[i];
            if (x >= 1.0) o[i] = INT32_MAX;
            else if (x <= -1.0) o[i] = INT32_MIN;
            else o[i] = (int32_t)llrint(x * 2147483647.0);
        }
    } else if (fmt == LNV_AUDIO_FMT_S24_PACKED) {
        uint8_t *o = (uint8_t *)dst;
        size_t i;
        for (i = 0u; i < n; i++) {
            double x = (double)src[i];
            int32_t s = (x >= 1.0) ? INT32_MAX : (x <= -1.0) ? INT32_MIN : (int32_t)llrint(x * 2147483647.0);
            uint32_t u = (uint32_t)s;
            o[i * 3u + 0u] = (uint8_t)((u >> 8) & 0xFFu);
            o[i * 3u + 1u] = (uint8_t)((u >> 16) & 0xFFu);
            o[i * 3u + 2u] = (uint8_t)((u >> 24) & 0xFFu);
        }
    }
}

/* Every link of a chained stream has its own OpusHead (mapping, gain, pre-skip) and starts from a fresh
 * decoder state (RFC 7845 section 4). The first link goes through here as well. */
static LnvResult opus_dec_start_link_(OpusDecImpl_ *imp, const LnvMediaOpusHead_ *h)
{
    int err = OPUS_OK;
    OpusMSDecoder *ms = opus_multistream_decoder_create(48000, (int)h->channels, (int)h->stream_count,
                                                        (int)h->coupled_count, h->channel_mapping, &err);
    if (ms == NULL || err != OPUS_OK) {
        return err == OPUS_ALLOC_FAIL ? LNV_ERR_OUT_OF_MEMORY : LNV_ERR_INVALID_DATA;
    }
    /* RFC-0013 §3.3 / RFC 7845 §5.1: apply OpusHead.output_gain by default! */
    opus_multistream_decoder_ctl(ms, OPUS_SET_GAIN((opus_int32)h->output_gain_q8));
    if (imp->ms != NULL) opus_multistream_decoder_destroy(imp->ms);
    imp->ms = ms;
    imp->pre_skip = h->pre_skip;
    imp->skip_remaining = h->pre_skip;
    imp->raw_decoded_pos = 0u;
    imp->headers_skipped = 0u;
    return LNV_OK;
}

static LnvResult opus_dec_pump_packet_(LnvMediaAudioDecoder *dec, OpusDecImpl_ *imp)
{
    ogg_page og;
    ogg_packet op;

    while (!imp->eof) {
        if (imp->os_inited) {
            int pk = ogg_stream_packetout(&imp->os, &op);
            if (pk == 1) {
                int decoded;
                if (imp->headers_skipped < 2u) {
                    if (imp->headers_skipped == 0u && op.bytes >= 8 && memcmp(op.packet, "OpusHead", 8) == 0) {
                        imp->headers_skipped = 1u;
                        continue;
                    }
                    if (imp->headers_skipped == 1u && op.bytes >= 8 && memcmp(op.packet, "OpusTags", 8) == 0) {
                        imp->headers_skipped = 2u;
                        continue;
                    }
                    imp->headers_skipped = 2u;
                }
                if (op.bytes == 0) continue;
                decoded = opus_multistream_decode_float(imp->ms, op.packet, (opus_int32)op.bytes,
                                                        imp->pcm_buf, (int)imp->pcm_cap_frames, 0);
                if (decoded < 0) {
                    return LNV_ERR_INVALID_DATA;
                }
                {
                    uint32_t avail = (uint32_t)decoded;
                    uint64_t prev_raw = imp->raw_decoded_pos;
                    imp->raw_decoded_pos += (uint64_t)avail;

                    /* RFC 7845 §4.7: the granule position of the last page may cut off several of its packets. */
                    if (imp->cur_page_eos && imp->cur_page_granule > 0) {
                        uint64_t end_gran = (uint64_t)imp->cur_page_granule;
                        if (prev_raw >= end_gran) {
                            avail = 0u;
                        } else if (imp->raw_decoded_pos > end_gran) {
                            avail = (uint32_t)(end_gran - prev_raw);
                            imp->raw_decoded_pos = end_gran;
                        }
                    }
                    /* Discard pre_skip / seek pre-roll samples. */
                    if (imp->skip_remaining > 0u) {
                        if ((uint64_t)avail <= imp->skip_remaining) {
                            imp->skip_remaining -= (uint64_t)avail;
                            continue;
                        }
                        imp->pcm_head = (uint32_t)imp->skip_remaining;
                        imp->pcm_avail = avail - (uint32_t)imp->skip_remaining;
                        imp->skip_remaining = 0u;
                    } else {
                        imp->pcm_head = 0u;
                        imp->pcm_avail = avail;
                    }
                    if (imp->pcm_avail > 0u) return LNV_OK;
                    continue;
                }
            }
            if (pk < 0) {
                /* Recoverable Ogg sync gap: keep reading. */
                continue;
            }
        }

        /* Need next Ogg page. */
        {
            int pr = ogg_sync_pageout(&imp->oy, &og);
            if (pr == 1) {
                uint32_t ser = (uint32_t)ogg_page_serialno(&og);
                /* A link starts with its own serial number, but `cat a.opus a.opus` repeats it. */
                if (imp->os_inited && (ser != imp->serial || (ogg_page_bos(&og) && imp->headers_skipped >= 2u))) {
                    LnvMediaOpusHead_ head;
                    LnvResult lr;
                    /* Only an OpusHead starts the next link; other streams in the file are not audio of ours. */
                    if (!ogg_page_bos(&og) || og.body_len < 8 || memcmp(og.body, "OpusHead", 8) != 0) continue;
                    if (!lnv_parse_opus_head_(og.body, (size_t)og.body_len, ser, &head)
                        || (uint32_t)head.channels != imp->channels) {
                        imp->link_mismatch = true;
                        return LNV_ERR_INVALID_DATA;
                    }
                    lr = opus_dec_start_link_(imp, &head);
                    if (lr != LNV_OK) return lr;
                    ogg_stream_clear(&imp->os);
                    imp->os_inited = false;
                }
                if (!imp->os_inited) {
                    if (ogg_stream_init(&imp->os, (int)ser) != 0) return LNV_ERR_OUT_OF_MEMORY;
                    imp->os_inited = true;
                    imp->serial = ser;
                }
                imp->cur_page_granule = (int64_t)ogg_page_granulepos(&og);
                imp->cur_page_eos = (ogg_page_eos(&og) != 0);
                ogg_stream_pagein(&imp->os, &og);
                continue;
            }
            {
                char *buf = ogg_sync_buffer(&imp->oy, 4096);
                int64_t n;
                if (buf == NULL) return LNV_ERR_OUT_OF_MEMORY;
                n = lnv_mr_read_(&dec->source->reader, buf, 4096u);
                if (n < 0) return LNV_ERR_IO;
                if (n == 0) {
                    imp->eof = true;
                    return LNV_OK;
                }
                ogg_sync_wrote(&imp->oy, (long)n);
            }
        }
    }
    return LNV_OK;
}

static LnvResult opus_dec_read_frames_(LnvMediaAudioDecoder *dec, void *out_pcm,
                                       uint32_t max_frames, uint32_t *out_read)
{
    OpusDecImpl_ *imp = (OpusDecImpl_ *)dec->impl;
    uint32_t ch = dec->output_spec.channels;
    uint32_t bps = lnv_media_bytes_per_sample_(dec->output_spec.format);
    uint32_t written = 0u;
    uint8_t *dst = (uint8_t *)out_pcm;

    *out_read = 0u;
    if (imp->link_mismatch) return LNV_ERR_INVALID_DATA;
    if (imp->io_error) return LNV_ERR_IO;
    while (written < max_frames) {
        if (imp->pcm_avail > 0u) {
            uint32_t take = max_frames - written;
            if (take > imp->pcm_avail) take = imp->pcm_avail;
            lnv_opus_convert_out_(imp->pcm_buf + (size_t)imp->pcm_head * (size_t)ch,
                                  dst + (size_t)written * (size_t)ch * (size_t)bps,
                                  take, ch, dec->output_spec.format);
            imp->pcm_head += take;
            imp->pcm_avail -= take;
            written += take;
            imp->cur_frame += take;
            continue;
        }
        if (imp->eof) break;
        {
            LnvResult r = opus_dec_pump_packet_(dec, imp);
            if (r == LNV_ERR_IO) imp->io_error = true;
            if ((imp->link_mismatch || imp->io_error) && written > 0u) break; /* deliver these frames, report on the next read */
            if (r != LNV_OK) return r;
            if (imp->pcm_avail == 0u && imp->eof) break;
        }
    }
    *out_read = written;
    return LNV_OK;
}

static LnvResult opus_dec_seek_(LnvMediaAudioDecoder *dec, uint64_t target_frame,
                                LnvMediaSeekMode mode, uint64_t *out_actual)
{
    OpusDecImpl_ *imp = (OpusDecImpl_ *)dec->impl;
    uint64_t total = dec->source->track.total_frames;
    uint64_t clamped = (total > 0u && target_frame > total) ? total : target_frame;
    uint64_t raw_target = (clamped > UINT64_MAX - (uint64_t)imp->pre_skip) ? UINT64_MAX : (clamped + (uint64_t)imp->pre_skip);
    (void)mode;

    /* Reset cleanly to stream start and decode+skip with Opus pre-roll accuracy.
     * For streams with large files, jump to the latest page <= raw_target - 3840 first. */
    if (lnv_mr_seek_(&dec->source->reader, (int64_t)dec->source->audio_start_offset, LNV_MEDIA_SEEK_SET) < 0) {
        return LNV_ERR_IO;
    }
    ogg_sync_reset(&imp->oy);
    if (imp->os_inited) {
        ogg_stream_clear(&imp->os);
        imp->os_inited = false;
    }
    opus_multistream_decoder_ctl(imp->ms, OPUS_RESET_STATE);
    imp->headers_skipped = 0u;
    imp->pcm_head = 0u;
    imp->pcm_avail = 0u;
    imp->raw_decoded_pos = 0u;
    imp->eof = false;
    imp->io_error = false;
    imp->link_mismatch = false;
    imp->cur_page_granule = -1;
    imp->cur_page_eos = false;
    imp->skip_remaining = raw_target;
    imp->cur_frame = clamped;

    /* Fast-forward Ogg pages before the pre-roll window (raw_target > 3840) without decoding them! */
    if (raw_target > 3840u) {
        uint64_t preroll_gran = raw_target - 3840u;
        ogg_page og;
        uint64_t skipped_gran = 0u;
        bool headers_done = false;
        while (!imp->eof) {
            int pr = ogg_sync_pageout(&imp->oy, &og);
            if (pr == 1) {
                uint32_t ser = (uint32_t)ogg_page_serialno(&og);
                int64_t gp = (int64_t)ogg_page_granulepos(&og);
                if (!imp->os_inited) {
                    if (ogg_stream_init(&imp->os, (int)ser) != 0) return LNV_ERR_OUT_OF_MEMORY;
                    imp->os_inited = true;
                    imp->serial = ser;
                }
                if (!headers_done) {
                    ogg_packet op;
                    ogg_stream_pagein(&imp->os, &og);
                    while (ogg_stream_packetout(&imp->os, &op) == 1) {
                        if (imp->headers_skipped < 2u) imp->headers_skipped++;
                    }
                    if (imp->headers_skipped >= 2u) headers_done = true;
                    continue;
                }
                if (gp >= 0 && (uint64_t)gp <= preroll_gran && !ogg_page_eos(&og)) {
                    /* Safe to skip decoding this entire page! */
                    skipped_gran = (uint64_t)gp;
                    continue;
                }
                /* This page enters the pre-roll window: feed it into os and decode+discard remainder. */
                imp->raw_decoded_pos = skipped_gran;
                imp->skip_remaining = raw_target - skipped_gran;
                imp->cur_page_granule = gp;
                imp->cur_page_eos = (ogg_page_eos(&og) != 0);
                ogg_stream_pagein(&imp->os, &og);
                break;
            }
            {
                char *buf = ogg_sync_buffer(&imp->oy, 4096);
                int64_t n;
                if (buf == NULL) return LNV_ERR_OUT_OF_MEMORY;
                n = lnv_mr_read_(&dec->source->reader, buf, 4096u);
                if (n < 0) {
                    imp->io_error = true;
                    return LNV_ERR_IO;
                }
                if (n == 0) {
                    imp->eof = true;
                    break;
                }
                ogg_sync_wrote(&imp->oy, (long)n);
            }
        }
    }

    if (out_actual != NULL) *out_actual = clamped;
    return LNV_OK;
}

static void opus_dec_destroy_(LnvMediaAudioDecoder *dec)
{
    OpusDecImpl_ *imp = (OpusDecImpl_ *)dec->impl;
    if (imp == NULL) return;
    if (imp->ms != NULL) opus_multistream_decoder_destroy(imp->ms);
    if (imp->os_inited) ogg_stream_clear(&imp->os);
    ogg_sync_clear(&imp->oy);
    if (imp->pcm_buf != NULL) {
        lnv_free(dec->alloc, imp->pcm_buf,
                 (size_t)imp->pcm_cap_frames * (size_t)imp->channels * sizeof(float), 16u);
    }
    lnv_free(dec->alloc, imp, sizeof(*imp), LNV_ALIGNOF(OpusDecImpl_));
    dec->impl = NULL;
}

static const LnvMediaAudioDecoderVtbl_ g_opus_vtbl_ = {
    opus_dec_read_frames_,
    opus_dec_seek_,
    opus_dec_destroy_
};

#endif /* LNV_MEDIA_HAS_OPUS */

/* ==== Ogg Vorbis Decoder ===================================================================== */

#if defined(LNV_MEDIA_HAS_VORBIS)

typedef struct VorbisDecImpl_ {
    VorbisIo_      io;
    OggVorbis_File vf;
    int            bitstream;
    bool           link_mismatch; /* a chained link changed channel count or sample rate */
} VorbisDecImpl_;

static LnvResult vorbis_dec_read_frames_(LnvMediaAudioDecoder *dec, void *out_pcm,
                                         uint32_t max_frames, uint32_t *out_read)
{
    VorbisDecImpl_ *imp = (VorbisDecImpl_ *)dec->impl;
    uint32_t ch = dec->output_spec.channels;
    LnvAudioFormat ofmt = dec->output_spec.format;
    uint32_t bps = lnv_media_bytes_per_sample_(ofmt);
    uint32_t written = 0u;
    uint8_t *dst = (uint8_t *)out_pcm;

    *out_read = 0u;
    if (imp->link_mismatch) return LNV_ERR_INVALID_DATA;
    if (imp->io.io_error) return LNV_ERR_IO;
    while (written < max_frames) {
        float **pcm = NULL;
        long got = ov_read_float(&imp->vf, &pcm, (int)(max_frames - written), &imp->bitstream);
        if (got == 0) {
            if (imp->io.io_error) {
                if (written > 0u) break;
                return LNV_ERR_IO;
            }
            break;
        }
        if (got == OV_HOLE) continue;
        if (got < 0) {
            if (imp->io.io_error) {
                if (written > 0u) break;
                return LNV_ERR_IO;
            }
            return LNV_ERR_INVALID_DATA;
        }

        {
            /* `pcm` has the channel count of the current logical stream. A chained link with another
             * channel count or rate cannot be delivered in the fixed output spec: report the frames
             * decoded so far, then INVALID_DATA (its samples are dropped). */
            vorbis_info *vi = ov_info(&imp->vf, -1);
            if (vi == NULL || vi->channels != (int)ch || vi->rate != (long)dec->output_spec.sample_rate) {
                imp->link_mismatch = true;
                if (written > 0u) break;
                return LNV_ERR_INVALID_DATA;
            }
        }
        {
            uint32_t n = (uint32_t)got;
            uint32_t f, c;
            if (ofmt == LNV_AUDIO_FMT_F32) {
                float *o = (float *)(dst + (size_t)written * (size_t)ch * (size_t)bps);
                for (f = 0u; f < n; f++) {
                    for (c = 0u; c < ch; c++) {
                        o[f * ch + c] = pcm[c][f];
                    }
                }
            } else if (ofmt == LNV_AUDIO_FMT_S16) {
                int16_t *o = (int16_t *)(dst + (size_t)written * (size_t)ch * (size_t)bps);
                for (f = 0u; f < n; f++) {
                    for (c = 0u; c < ch; c++) {
                        float x = pcm[c][f];
                        int32_t v;
                        if (x > 1.0f) x = 1.0f;
                        else if (x < -1.0f) x = -1.0f;
                        v = (int32_t)lrintf(x * 32767.0f);
                        if (v > 32767) v = 32767;
                        if (v < -32768) v = -32768;
                        o[f * ch + c] = (int16_t)v;
                    }
                }
            } else if (ofmt == LNV_AUDIO_FMT_S32) {
                int32_t *o = (int32_t *)(dst + (size_t)written * (size_t)ch * (size_t)bps);
                for (f = 0u; f < n; f++) {
                    for (c = 0u; c < ch; c++) {
                        double x = (double)pcm[c][f];
                        o[f * ch + c] = (x >= 1.0) ? INT32_MAX : (x <= -1.0) ? INT32_MIN : (int32_t)llrint(x * 2147483647.0);
                    }
                }
            } else if (ofmt == LNV_AUDIO_FMT_S24_PACKED) {
                uint8_t *o = dst + (size_t)written * (size_t)ch * 3u;
                for (f = 0u; f < n; f++) {
                    for (c = 0u; c < ch; c++) {
                        double x = (double)pcm[c][f];
                        int32_t s = (x >= 1.0) ? INT32_MAX : (x <= -1.0) ? INT32_MIN : (int32_t)llrint(x * 2147483647.0);
                        uint32_t u = (uint32_t)s;
                        size_t idx = ((size_t)f * (size_t)ch + (size_t)c) * 3u;
                        o[idx + 0u] = (uint8_t)((u >> 8) & 0xFFu);
                        o[idx + 1u] = (uint8_t)((u >> 16) & 0xFFu);
                        o[idx + 2u] = (uint8_t)((u >> 24) & 0xFFu);
                    }
                }
            }
            written += n;
        }
    }

    *out_read = written;
    return LNV_OK;
}

static LnvResult vorbis_dec_seek_(LnvMediaAudioDecoder *dec, uint64_t target_frame,
                                  LnvMediaSeekMode mode, uint64_t *out_actual)
{
    VorbisDecImpl_ *imp = (VorbisDecImpl_ *)dec->impl;
    uint64_t total = dec->source->track.total_frames;
    uint64_t clamped = (total > 0u && target_frame > total) ? total : target_frame;
    int rc;
    imp->io.io_error = false;
    rc = (mode == LNV_MEDIA_SEEK_FAST)
       ? ov_pcm_seek_page(&imp->vf, (ogg_int64_t)clamped)
       : ov_pcm_seek(&imp->vf, (ogg_int64_t)clamped);
    if (rc != 0 || imp->io.io_error) return LNV_ERR_IO;
    imp->link_mismatch = false; /* re-checked on the next read */
    if (out_actual != NULL) {
        ogg_int64_t pos = ov_pcm_tell(&imp->vf);
        *out_actual = pos > 0 ? (uint64_t)pos : 0u;
    }
    return LNV_OK;
}

static void vorbis_dec_destroy_(LnvMediaAudioDecoder *dec)
{
    VorbisDecImpl_ *imp = (VorbisDecImpl_ *)dec->impl;
    if (imp == NULL) return;
    ov_clear(&imp->vf);
    lnv_free(dec->alloc, imp, sizeof(*imp), LNV_ALIGNOF(VorbisDecImpl_));
    dec->impl = NULL;
}

static const LnvMediaAudioDecoderVtbl_ g_vorbis_vtbl_ = {
    vorbis_dec_read_frames_,
    vorbis_dec_seek_,
    vorbis_dec_destroy_
};

#endif /* LNV_MEDIA_HAS_VORBIS */

/* ==== Layer 2 Decoder Creation =============================================================== */

LnvResult lnv_media_xiph_create_(LnvMediaAudioDecoder *dec)
{
    LnvMediaSource *src = dec->source;

    if (src->track.codec == LNV_MEDIA_CODEC_OPUS) {
#if !defined(LNV_MEDIA_HAS_OPUS)
        return LNV_ERR_UNSUPPORTED;
#else
        OpusDecImpl_ *imp;
        LnvResult lr;
        const LnvMediaOpusHead_ *h = &src->opus_head;
        if (!h->valid) return LNV_ERR_INVALID_DATA;

        imp = (OpusDecImpl_ *)lnv_alloc(dec->alloc, sizeof(*imp), LNV_ALIGNOF(OpusDecImpl_));
        if (imp == NULL) return LNV_ERR_OUT_OF_MEMORY;
        memset(imp, 0, sizeof(*imp));
        imp->channels = h->channels;
        imp->pcm_cap_frames = 5760u;
        imp->cur_page_granule = -1;

        imp->pcm_buf = (float *)lnv_alloc(dec->alloc, (size_t)imp->pcm_cap_frames * (size_t)imp->channels * sizeof(float), 16u);
        if (imp->pcm_buf == NULL) {
            lnv_free(dec->alloc, imp, sizeof(*imp), LNV_ALIGNOF(OpusDecImpl_));
            return LNV_ERR_OUT_OF_MEMORY;
        }

        lr = opus_dec_start_link_(imp, h);
        if (lr != LNV_OK) {
            lnv_free(dec->alloc, imp->pcm_buf, (size_t)imp->pcm_cap_frames * (size_t)imp->channels * sizeof(float), 16u);
            lnv_free(dec->alloc, imp, sizeof(*imp), LNV_ALIGNOF(OpusDecImpl_));
            return lr;
        }

        ogg_sync_init(&imp->oy);
        if (src->reader.is_seekable) {
            (void)lnv_mr_seek_(&src->reader, (int64_t)src->audio_start_offset, LNV_MEDIA_SEEK_SET);
        } else if (src->reader.use_prefix) {
            src->reader.prefix_pos = (size_t)src->audio_start_offset;
        }

        dec->vtbl = &g_opus_vtbl_;
        dec->impl = imp;
        return LNV_OK;
#endif
    }

    if (src->track.codec == LNV_MEDIA_CODEC_VORBIS) {
#if !defined(LNV_MEDIA_HAS_VORBIS)
        return LNV_ERR_UNSUPPORTED;
#else
        VorbisDecImpl_ *imp;
        ov_callbacks cbs;
        imp = (VorbisDecImpl_ *)lnv_alloc(dec->alloc, sizeof(*imp), LNV_ALIGNOF(VorbisDecImpl_));
        if (imp == NULL) return LNV_ERR_OUT_OF_MEMORY;
        memset(imp, 0, sizeof(*imp));
        imp->io.reader = &src->reader;
        imp->io.base_offset = (int64_t)src->audio_start_offset;
        imp->io.cur_pos = 0;
        if (src->reader.is_seekable) {
            (void)lnv_mr_seek_(&src->reader, imp->io.base_offset, LNV_MEDIA_SEEK_SET);
        } else if (src->reader.use_prefix) {
            src->reader.prefix_pos = (size_t)src->audio_start_offset;
        }
        cbs.read_func  = vorbis_read_cb_;
        cbs.seek_func  = src->reader.is_seekable ? vorbis_seek_cb_ : NULL;
        cbs.close_func = NULL;
        cbs.tell_func  = src->reader.is_seekable ? vorbis_tell_cb_ : NULL;
        if (ov_open_callbacks(&imp->io, &imp->vf, NULL, 0, cbs) != 0) {
            lnv_free(dec->alloc, imp, sizeof(*imp), LNV_ALIGNOF(VorbisDecImpl_));
            return LNV_ERR_INVALID_DATA;
        }
        dec->vtbl = &g_vorbis_vtbl_;
        dec->impl = imp;
        return LNV_OK;
#endif
    }

    return LNV_ERR_UNSUPPORTED;
}
