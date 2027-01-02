/*
 * Lunivect Media unit tests (T3-MED-01, RFC-0013, ADR-0015, PR #109/#113 follow-ups).
 * SPDX-License-Identifier: MIT
 *
 *   - media.decode.*: WAV (S16/S24/S32/F32, RF64 > 4 GiB, integer narrowing rejected, >65536 short read),
 *                     FLAC (16/24-bit bitperfect, 24->S16 rejected), MP3 (LAME/Xing gapless trim),
 *                     Ogg Opus (pre_skip, output_gain applied, EOS granulepos trim, chained Ogg, exact seek),
 *                     audio parameter error codes (INVALID_DATA / UNSUPPORTED / LIMIT_EXCEEDED).
 *   - media.metadata.*: ID3v2.2/2.3/2.4 (synchsafe, unsync, UTF-16 BOM/BE, UTF-8 + U+FFFD, enc=0 raw GBK),
 *                       ID3v1 fallback, WAV ID3 chunk, FLAC Vorbis Comment + PICTURE, Ogg OpusTags + R128 + Base64,
 *                       MP4/M4A atoms + iTunSMPB + ReplayGain, multi-valued extra_tags, all 21 cover types 0..20,
 *                       every ADR-0015 limit +1 boundary & 20 MiB oversized ID3v2 skip + decoupled lifetime.
 *   - media.feeder.*: manual pump + background thread (TSan-clean), 1000 random async seeks (zero owner IO),
 *                     PR #109 #1 pre-write seek_pending acquire race test (zero stale samples),
 *                     gapless 2-track queue_next + take_finished exact boundary (incl. unknown-length stream),
 *                     background IO error -> mark_eos + last_decode_error, blocking read + reader->cancel,
 *                     attached_to_feeder BUSY guard.
 *   - media.platform.*: runtime audio caps probe + Windows STA/MTA concurrent MF test (RPC_E_CHANGED_MODE).
 */
#include "files_fixture.h"
#include "lnv_test.h"
#include "lunivect/media.h"
#include "media_internal.h" /* the feeder test puts silence before a WAV file */

#if defined(LNV_TEST_MEDIA_DAV1D)
#  include <dav1d/dav1d.h>
#endif

#include <locale.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <windows.h>
#  include <objbase.h>
#endif

#if defined(LNV_TEST_MEDIA_OGG)
#  include <ogg/ogg.h>
#endif
#if defined(LNV_TEST_MEDIA_OPUS)
#  include <opus.h>
#endif

/* ==== Tracking Context Helper ================================================================ */

static LnvContext *tmed_ctx_create_(void)
{
    LnvContext *ctx = NULL;
    LnvContextDesc d = lnv_context_desc_default();
    LNV_CHECK_EQ_INT(lnv_context_create(&d, &ctx), LNV_OK);
    LNV_CHECK(ctx != NULL);
    return ctx;
}

static void tmed_put_u16le_(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
}

static void tmed_put_u32le_(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static void tmed_put_u64le_(uint8_t *p, uint64_t v)
{
    tmed_put_u32le_(p, (uint32_t)(v & 0xFFFFFFFFULL));
    tmed_put_u32le_(p + 4, (uint32_t)(v >> 32));
}

static void tmed_put_u16be_(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)((v >> 8) & 0xFFu);
    p[1] = (uint8_t)(v & 0xFFu);
}

static void tmed_put_u32be_(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)((v >> 24) & 0xFFu);
    p[1] = (uint8_t)((v >> 16) & 0xFFu);
    p[2] = (uint8_t)((v >> 8) & 0xFFu);
    p[3] = (uint8_t)(v & 0xFFu);
}

static void tmed_put_synchsafe_(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)((v >> 21) & 0x7Fu);
    p[1] = (uint8_t)((v >> 14) & 0x7Fu);
    p[2] = (uint8_t)((v >> 7) & 0x7Fu);
    p[3] = (uint8_t)(v & 0x7Fu);
}

/* Minimal valid PNG (16 bytes with PNG signature) and JPEG (8 bytes with SOI+APP0) for cover tests. */
static const uint8_t K_FAKE_PNG[16] = {
    0x89u, 'P', 'N', 'G', 0x0Du, 0x0Au, 0x1Au, 0x0Au, 0, 0, 0, 0, 'I', 'E', 'N', 'D'
};
static const uint8_t K_FAKE_JPG[8] = {
    0xFFu, 0xD8u, 0xFFu, 0xE0u, 0x00u, 0x10u, 0xFFu, 0xD9u
};

/* ==== Synthesizers: WAV, FLAC (16/24-bit), MP3 (LAME/Xing), Ogg Opus, MP4 ==================== */

static uint8_t *tmed_make_wav_s16_(uint32_t sr, uint32_t ch, uint32_t frames,
                                   const int16_t *samples, size_t *out_size)
{
    size_t data_sz = (size_t)frames * (size_t)ch * 2u;
    size_t tot = 44u + data_sz;
    uint8_t *b = (uint8_t *)malloc(tot);
    size_t i;
    LNV_CHECK(b != NULL);
    memcpy(b + 0, "RIFF", 4);
    tmed_put_u32le_(b + 4, (uint32_t)(tot - 8u));
    memcpy(b + 8, "WAVEfmt ", 8);
    tmed_put_u32le_(b + 16, 16u);
    tmed_put_u16le_(b + 20, 1u);
    tmed_put_u16le_(b + 22, (uint16_t)ch);
    tmed_put_u32le_(b + 24, sr);
    tmed_put_u32le_(b + 28, sr * ch * 2u);
    tmed_put_u16le_(b + 32, (uint16_t)(ch * 2u));
    tmed_put_u16le_(b + 34, 16u);
    memcpy(b + 36, "data", 4);
    tmed_put_u32le_(b + 40, (uint32_t)data_sz);
    for (i = 0u; i < (size_t)frames * (size_t)ch; i++) {
        tmed_put_u16le_(b + 44u + i * 2u, (uint16_t)samples[i]);
    }
    *out_size = tot;
    return b;
}

static uint8_t *tmed_make_wav_s24_(uint32_t sr, uint32_t ch, uint32_t frames,
                                   const int32_t *s24_vals, size_t *out_size)
{
    size_t data_sz = (size_t)frames * (size_t)ch * 3u;
    size_t tot = 44u + data_sz;
    uint8_t *b = (uint8_t *)malloc(tot);
    size_t i;
    LNV_CHECK(b != NULL);
    memcpy(b + 0, "RIFF", 4);
    tmed_put_u32le_(b + 4, (uint32_t)(tot - 8u));
    memcpy(b + 8, "WAVEfmt ", 8);
    tmed_put_u32le_(b + 16, 16u);
    tmed_put_u16le_(b + 20, 1u);
    tmed_put_u16le_(b + 22, (uint16_t)ch);
    tmed_put_u32le_(b + 24, sr);
    tmed_put_u32le_(b + 28, sr * ch * 3u);
    tmed_put_u16le_(b + 32, (uint16_t)(ch * 3u));
    tmed_put_u16le_(b + 34, 24u);
    memcpy(b + 36, "data", 4);
    tmed_put_u32le_(b + 40, (uint32_t)data_sz);
    for (i = 0u; i < (size_t)frames * (size_t)ch; i++) {
        uint32_t v = (uint32_t)s24_vals[i];
        b[44u + i * 3u + 0u] = (uint8_t)(v & 0xFFu);
        b[44u + i * 3u + 1u] = (uint8_t)((v >> 8) & 0xFFu);
        b[44u + i * 3u + 2u] = (uint8_t)((v >> 16) & 0xFFu);
    }
    *out_size = tot;
    return b;
}

/* FLAC CRC-8 (poly 0x07) & CRC-16 (poly 0x8005) for synthesizing valid bit-exact 16/24-bit FLAC streams! */
static uint8_t tmed_flac_crc8_(const uint8_t *p, size_t n)
{
    uint8_t crc = 0u;
    size_t i;
    int bit;
    for (i = 0u; i < n; i++) {
        crc ^= p[i];
        for (bit = 0; bit < 8; bit++) {
            crc = (crc & 0x80u) ? (uint8_t)((crc << 1) ^ 0x07u) : (uint8_t)(crc << 1);
        }
    }
    return crc;
}

static uint16_t tmed_flac_crc16_(const uint8_t *p, size_t n)
{
    uint16_t crc = 0u;
    size_t i;
    int bit;
    for (i = 0u; i < n; i++) {
        crc ^= (uint16_t)((uint16_t)p[i] << 8);
        for (bit = 0; bit < 8; bit++) {
            crc = (crc & 0x8000u) ? (uint16_t)((crc << 1) ^ 0x8005u) : (uint16_t)(crc << 1);
        }
    }
    return crc;
}

typedef struct BitWriter_ {
    uint8_t *buf;
    size_t   cap;
    size_t   byte_pos;
    uint8_t  bit_pos; /* 0..7 MSB-first */
} BitWriter_;

static void bw_put_bits_(BitWriter_ *w, uint64_t val, uint32_t bits)
{
    uint32_t i;
    for (i = 0u; i < bits; i++) {
        uint32_t shift = bits - 1u - i;
        uint8_t b = (uint8_t)((val >> shift) & 1u);
        if (w->bit_pos == 0u) w->buf[w->byte_pos] = 0u;
        w->buf[w->byte_pos] |= (uint8_t)(b << (7u - w->bit_pos));
        w->bit_pos++;
        if (w->bit_pos == 8u) {
            w->bit_pos = 0u;
            w->byte_pos++;
        }
    }
}

static void bw_align_(BitWriter_ *w)
{
    if (w->bit_pos != 0u) {
        w->bit_pos = 0u;
        w->byte_pos++;
    }
}

/* Synthesize a valid mono 48 kHz 16-bit or 24-bit FLAC stream with optional Vorbis Comment & Picture blocks. */
static uint8_t *tmed_make_flac_mono_(uint32_t bps, uint32_t frames, const int32_t *samples,
                                     const uint8_t *extra_blocks, size_t extra_len, size_t *out_size)
{
    size_t cap = 4096u + extra_len + (size_t)frames * 4u;
    uint8_t *buf = (uint8_t *)calloc(1u, cap);
    BitWriter_ bw;
    size_t frame_start, hdr_len;
    uint32_t i;

    LNV_CHECK(buf != NULL);
    bw.buf = buf; bw.cap = cap; bw.byte_pos = 0u; bw.bit_pos = 0u;

    /* "fLaC" magic */
    memcpy(buf, "fLaC", 4);
    bw.byte_pos = 4u;

    /* STREAMINFO block (type 0, 34 bytes; is_last = (extra_len == 0)) */
    buf[bw.byte_pos++] = (extra_len == 0u) ? 0x80u : 0x00u;
    buf[bw.byte_pos++] = 0u; buf[bw.byte_pos++] = 0u; buf[bw.byte_pos++] = 34u;
    bw_put_bits_(&bw, (uint64_t)frames, 16u); /* min block size */
    bw_put_bits_(&bw, (uint64_t)frames, 16u); /* max block size */
    bw_put_bits_(&bw, 0u, 24u);               /* min frame size */
    bw_put_bits_(&bw, 0u, 24u);               /* max frame size */
    bw_put_bits_(&bw, 48000u, 20u);           /* sample rate */
    bw_put_bits_(&bw, 0u, 3u);                /* channels - 1 = 0 (mono) */
    bw_put_bits_(&bw, (uint64_t)(bps - 1u), 5u);
    bw_put_bits_(&bw, (uint64_t)frames, 36u); /* total samples */
    bw_align_(&bw);
    bw.byte_pos += 16u; /* MD5 = 0 */

    if (extra_len > 0u) {
        memcpy(buf + bw.byte_pos, extra_blocks, extra_len);
        bw.byte_pos += extra_len;
    }

    /* Single valid FLAC frame with VERBATIM subframe */
    frame_start = bw.byte_pos;
    bw_put_bits_(&bw, 0x3FFEu, 14u);          /* sync code */
    bw_put_bits_(&bw, 0u, 1u);                /* reserved */
    bw_put_bits_(&bw, 0u, 1u);                /* fixed blocksize */
    bw_put_bits_(&bw, 7u, 4u);                /* 16-bit blocksize follows */
    bw_put_bits_(&bw, 10u, 4u);               /* 48 kHz */
    bw_put_bits_(&bw, 0u, 4u);                /* 1 channel */
    bw_put_bits_(&bw, bps == 16u ? 4u : 6u, 3u); /* 4=16-bit, 6=24-bit */
    bw_put_bits_(&bw, 0u, 1u);                /* reserved */
    bw_put_bits_(&bw, 0u, 8u);                /* UTF-8 frame number 0 */
    bw_put_bits_(&bw, (uint64_t)(frames - 1u), 16u); /* blocksize - 1 */
    bw_align_(&bw);
    hdr_len = bw.byte_pos - frame_start;
    buf[bw.byte_pos++] = tmed_flac_crc8_(buf + frame_start, hdr_len);

    /* Subframe header: 0 (pad) + 000001 (VERBATIM) + 0 (no wasted bits) */
    bw_put_bits_(&bw, 0x02u, 8u);
    for (i = 0u; i < frames; i++) {
        uint64_t mask = (bps == 16u) ? 0xFFFFULL : 0xFFFFFFULL;
        bw_put_bits_(&bw, ((uint64_t)samples[i]) & mask, bps);
    }
    bw_align_(&bw);
    {
        uint16_t crc16 = tmed_flac_crc16_(buf + frame_start, bw.byte_pos - frame_start);
        tmed_put_u16be_(buf + bw.byte_pos, crc16);
        bw.byte_pos += 2u;
    }

    *out_size = bw.byte_pos;
    return buf;
}

/* Synthesize a valid MPEG-1 Layer III MP3 with LAME/Xing Info header (44.1 kHz stereo 128 kbps, 417 B/frame). */
static uint8_t *tmed_make_mp3_lame_(uint32_t audio_frames, uint32_t delay_12bit, uint32_t padding_12bit,
                                    size_t *out_size)
{
    const size_t frame_sz = 417u;
    size_t tot = ((size_t)audio_frames + 1u) * frame_sz;
    uint8_t *b = (uint8_t *)calloc(1u, tot);
    uint32_t i;
    LNV_CHECK(b != NULL);

    /* Frame 0: Xing/Info + LAME gapless header */
    b[0] = 0xFFu; b[1] = 0xFBu; b[2] = 0x90u; b[3] = 0x00u; /* MPEG1 L3, no CRC, 128k, 44.1k, stereo */
    memcpy(b + 36, "Info", 4);
    tmed_put_u32be_(b + 40, 0x00000001u); /* FRAMES flag */
    tmed_put_u32be_(b + 44, audio_frames);
    memcpy(b + 48, "LAME3.100", 9);
    /* LAME encoder delay (12 bits) + padding (12 bits) at LAME + 21 = offset 69 */
    b[69] = (uint8_t)((delay_12bit >> 4) & 0xFFu);
    b[70] = (uint8_t)(((delay_12bit & 0xFu) << 4) | ((padding_12bit >> 8) & 0xFu));
    b[71] = (uint8_t)(padding_12bit & 0xFFu);

    for (i = 0u; i < audio_frames; i++) {
        uint8_t *fp = b + ((size_t)i + 1u) * frame_sz;
        fp[0] = 0xFFu; fp[1] = 0xFBu; fp[2] = 0x90u; fp[3] = 0x00u;
    }
    *out_size = tot;
    return b;
}

typedef struct OaShortReader_ {
    const uint8_t *data;
    size_t         size;
    size_t         pos;
    size_t         most; /* bytes for one call */
    size_t         fail_at; /* if not 0: a call that begins here or behind it fails */
    bool           failed;
} OaShortReader_;

static int64_t oa_short_read_(void *user, void *out_buf, size_t bytes)
{
    OaShortReader_ *r = (OaShortReader_ *)user;
    size_t left = r->size - r->pos;
    if (r->fail_at != 0u && r->pos >= r->fail_at) {
        r->failed = true;
        return -1;
    }
    if (bytes > left) bytes = left;
    if (bytes > r->most) bytes = r->most;
    if (r->fail_at != 0u && bytes > r->fail_at - r->pos) bytes = r->fail_at - r->pos;
    memcpy(out_buf, r->data + r->pos, bytes);
    r->pos += bytes;
    return (int64_t)bytes;
}

static int64_t oa_short_seek_(void *user, int64_t offset, LnvMediaSeekOrigin origin)
{
    OaShortReader_ *r = (OaShortReader_ *)user;
    int64_t to = offset + (origin == LNV_MEDIA_SEEK_CUR ? (int64_t)r->pos : origin == LNV_MEDIA_SEEK_END ? (int64_t)r->size : 0);
    if (to < 0 || to > (int64_t)r->size) return -1;
    r->pos = (size_t)to;
    return to;
}

static int64_t oa_short_size_(void *user) { return (int64_t)((OaShortReader_ *)user)->size; }

#if defined(LNV_TEST_MEDIA_OGG) && defined(LNV_TEST_MEDIA_OPUS)
typedef struct DynBuf_ {
    uint8_t *data;
    size_t   len;
    size_t   cap;
} DynBuf_;

static void db_append_(DynBuf_ *db, const void *src, size_t n)
{
    if (db->len + n > db->cap) {
        size_t nc = db->cap == 0u ? 4096u : db->cap * 2u;
        while (nc < db->len + n) nc *= 2u;
        db->data = (uint8_t *)realloc(db->data, nc);
        LNV_CHECK(db->data != NULL);
        db->cap = nc;
    }
    memcpy(db->data + db->len, src, n);
    db->len += n;
}

static void db_flush_ogg_(DynBuf_ *db, ogg_stream_state *os, bool force)
{
    ogg_page og;
    while (force ? (ogg_stream_flush(os, &og) != 0) : (ogg_stream_pageout(os, &og) != 0)) {
        db_append_(db, og.header, (size_t)og.header_len);
        db_append_(db, og.body, (size_t)og.body_len);
    }
}

/* Synthesize a valid Ogg Opus stream with custom pre_skip, output_gain_q8, EOS granulepos trim, & tags! */
static uint8_t *tmed_make_ogg_opus_(uint32_t serial, uint16_t pre_skip, int16_t output_gain_q8,
                                    uint32_t num_packets_20ms, uint32_t trim_tail_samples,
                                    const char *extra_tag_kv, size_t *out_size)
{
    DynBuf_ db = { NULL, 0u, 0u };
    ogg_stream_state os;
    ogg_packet op;
    uint8_t head[19];
    int err = 0;
    OpusEncoder *enc;
    uint32_t p;
    int64_t gran = 0;

    LNV_CHECK_EQ_INT(ogg_stream_init(&os, (int)serial), 0);

    /* Packet 0: OpusHead */
    memset(head, 0, sizeof(head));
    memcpy(head, "OpusHead", 8);
    head[8] = 1u; /* version */
    head[9] = 2u; /* stereo */
    tmed_put_u16le_(head + 10, pre_skip);
    tmed_put_u32le_(head + 12, 48000u);
    tmed_put_u16le_(head + 16, (uint16_t)output_gain_q8);
    head[18] = 0u; /* mapping family 0 */
    memset(&op, 0, sizeof(op));
    op.packet = head; op.bytes = 19; op.b_o_s = 1; op.granulepos = 0; op.packetno = 0;
    ogg_stream_packetin(&os, &op);
    db_flush_ogg_(&db, &os, true);

    /* Packet 1: OpusTags */
    {
        uint8_t tags[512];
        size_t pos = 0u;
        const char *vendor = "lunivect-test";
        uint32_t vlen = (uint32_t)strlen(vendor);
        const char *t1 = "TITLE=Opus Song";
        const char *t2 = "R128_TRACK_GAIN=-512";
        const char *t3 = "R128_ALBUM_GAIN=-256";
        uint32_t ntags = extra_tag_kv != NULL ? 4u : 3u;
        memcpy(tags + pos, "OpusTags", 8); pos += 8u;
        tmed_put_u32le_(tags + pos, vlen); pos += 4u;
        memcpy(tags + pos, vendor, vlen); pos += vlen;
        tmed_put_u32le_(tags + pos, ntags); pos += 4u;
        tmed_put_u32le_(tags + pos, (uint32_t)strlen(t1)); pos += 4u; memcpy(tags + pos, t1, strlen(t1)); pos += strlen(t1);
        tmed_put_u32le_(tags + pos, (uint32_t)strlen(t2)); pos += 4u; memcpy(tags + pos, t2, strlen(t2)); pos += strlen(t2);
        tmed_put_u32le_(tags + pos, (uint32_t)strlen(t3)); pos += 4u; memcpy(tags + pos, t3, strlen(t3)); pos += strlen(t3);
        if (extra_tag_kv != NULL) {
            size_t el = strlen(extra_tag_kv);
            tmed_put_u32le_(tags + pos, (uint32_t)el); pos += 4u;
            memcpy(tags + pos, extra_tag_kv, el); pos += el;
        }
        memset(&op, 0, sizeof(op));
        op.packet = tags; op.bytes = (long)pos; op.granulepos = 0; op.packetno = 1;
        ogg_stream_packetin(&os, &op);
        db_flush_ogg_(&db, &os, true);
    }

    enc = opus_encoder_create(48000, 2, OPUS_APPLICATION_AUDIO, &err);
    LNV_CHECK(enc != NULL && err == OPUS_OK);
    for (p = 0u; p < num_packets_20ms; p++) {
        float pcm[960 * 2];
        uint8_t pkt[1276];
        opus_int32 plen;
        uint32_t i;
        for (i = 0u; i < 960u; i++) {
            float v = (float)(0.25 * sin(2.0 * 3.14159265358979323846 * 440.0 * (double)(p * 960u + i) / 48000.0));
            pcm[i * 2u + 0u] = v;
            pcm[i * 2u + 1u] = v;
        }
        plen = opus_encode_float(enc, pcm, 960, pkt, (opus_int32)sizeof(pkt));
        LNV_CHECK(plen > 0);
        gran += 960;
        memset(&op, 0, sizeof(op));
        op.packet = pkt;
        op.bytes = plen;
        op.packetno = (ogg_int64_t)(p + 2u);
        if (p + 1u == num_packets_20ms) {
            op.e_o_s = 1;
            op.granulepos = gran - (int64_t)trim_tail_samples;
        } else {
            op.granulepos = gran;
        }
        ogg_stream_packetin(&os, &op);
        /* To cut off more than one packet, the last page has to hold several. */
        if (trim_tail_samples < 960u || p + 5u < num_packets_20ms || op.e_o_s) db_flush_ogg_(&db, &os, true);
    }
    opus_encoder_destroy(enc);
    ogg_stream_clear(&os);
    *out_size = db.len;
    return db.data;
}
#endif

/* ==== Virtual > 4 GiB RF64 Custom Reader (ADR-0015 §3) ======================================= */

typedef struct Rf64VirtualReader_ {
    uint8_t  hdr[100];
    int64_t  pos;
    int64_t  virtual_size;
} Rf64VirtualReader_;

static int64_t rf64_read_(void *user, void *out_buf, size_t bytes)
{
    Rf64VirtualReader_ *r = (Rf64VirtualReader_ *)user;
    uint8_t *dst = (uint8_t *)out_buf;
    size_t done = 0u;
    if (r->pos >= r->virtual_size) return 0;
    if ((int64_t)bytes > r->virtual_size - r->pos) bytes = (size_t)(r->virtual_size - r->pos);
    while (done < bytes) {
        if (r->pos < 100) {
            size_t take = (size_t)(100 - r->pos);
            if (take > bytes - done) take = bytes - done;
            memcpy(dst + done, r->hdr + r->pos, take);
            r->pos += (int64_t)take;
            done += take;
        } else {
            size_t take = bytes - done;
            memset(dst + done, 0, take);
            r->pos += (int64_t)take;
            done += take;
        }
    }
    return (int64_t)done;
}

static int64_t rf64_seek_(void *user, int64_t offset, LnvMediaSeekOrigin origin)
{
    Rf64VirtualReader_ *r = (Rf64VirtualReader_ *)user;
    int64_t t = 0;
    if (origin == LNV_MEDIA_SEEK_SET) t = offset;
    else if (origin == LNV_MEDIA_SEEK_CUR) t = r->pos + offset;
    else if (origin == LNV_MEDIA_SEEK_END) t = r->virtual_size + offset;
    else return -1;
    if (t < 0 || t > r->virtual_size) return -1;
    r->pos = t;
    return t;
}

static int64_t rf64_tell_(void *user) { return ((Rf64VirtualReader_ *)user)->pos; }
static int64_t rf64_size_(void *user) { return ((Rf64VirtualReader_ *)user)->virtual_size; }

/* ==== Test 1: media.decode.wav_flac_mp3_opus_and_limits ====================================== */

static void test_media_decode_core(void)
{
    LnvContext *ctx = tmed_ctx_create_();

    /* 1A. WAV S16 bit-exact + lossless widening S16->S32 + >65536 short read clamp. */
    {
        int16_t src_pcm[256];
        size_t wav_sz = 0u;
        uint8_t *wav;
        LnvMediaSource *src = NULL;
        LnvMediaAudioTrackInfo ti;
        LnvMediaAudioDecoder *dec = NULL;
        LnvAudioSpec sp;
        int16_t out16[256];
        int32_t out32[256];
        uint32_t got = 0u, i;

        for (i = 0u; i < 256u; i++) src_pcm[i] = (int16_t)((int)i * 123 - 15000);
        wav = tmed_make_wav_s16_(48000u, 2u, 128u, src_pcm, &wav_sz);

        LNV_CHECK_EQ_INT(lnv_media_source_open_memory(ctx, wav, wav_sz, NULL, &src), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_media_source_audio_track_count(src), 1u);
        LNV_CHECK_EQ_INT(lnv_media_source_audio_track_info(src, 0u, &ti), LNV_OK);
        LNV_CHECK_EQ_INT(ti.codec, LNV_MEDIA_CODEC_WAV);
        LNV_CHECK_EQ_INT(ti.native_spec.format, LNV_AUDIO_FMT_S16);
        LNV_CHECK_EQ_U64(ti.total_frames, 128u);
        LNV_CHECK(ti.is_bitperfect_capable);

        LNV_CHECK_EQ_INT(lnv_media_audio_decoder_create(src, NULL, &dec), LNV_OK);
        /* Second concurrent decoder on same source -> LNV_ERR_BUSY. */
        {
            LnvMediaAudioDecoder *dec2 = NULL;
            LNV_CHECK_EQ_INT(lnv_media_audio_decoder_create(src, NULL, &dec2), LNV_ERR_BUSY);
        }
        LNV_CHECK_EQ_INT(lnv_media_audio_decoder_spec(dec, &sp), LNV_OK);
        LNV_CHECK_EQ_INT(sp.format, LNV_AUDIO_FMT_S16);
        LNV_CHECK_EQ_INT(lnv_media_audio_decoder_read_frames(dec, out16, 128u, &got), LNV_OK);
        LNV_CHECK_EQ_INT(got, 128u);
        LNV_CHECK(memcmp(out16, src_pcm, sizeof(src_pcm)) == 0);
        lnv_media_audio_decoder_destroy(dec);

        /* Lossless widening S16 -> S32 (valid_bits = 16). */
        {
            LnvMediaAudioDecoderDesc dd = { (uint32_t)sizeof(dd), 0u, LNV_AUDIO_FMT_S32, 16u };
            LNV_CHECK_EQ_INT(lnv_media_audio_decoder_create(src, &dd, &dec), LNV_OK);
            LNV_CHECK_EQ_INT(lnv_media_audio_decoder_spec(dec, &sp), LNV_OK);
            LNV_CHECK_EQ_INT(sp.format, LNV_AUDIO_FMT_S32);
            LNV_CHECK_EQ_INT(sp.valid_bits, 16u);
            LNV_CHECK_EQ_INT(lnv_media_audio_decoder_read_frames(dec, out32, 128u, &got), LNV_OK);
            LNV_CHECK_EQ_INT(got, 128u);
            for (i = 0u; i < 256u; i++) {
                LNV_CHECK_EQ_INT(out32[i], (int32_t)src_pcm[i] * 65536);
            }
            lnv_media_audio_decoder_destroy(dec);
        }
        lnv_media_source_destroy(src);
        free(wav);
    }

    /* 1B. WAV 24-bit bit-exact S24_PACKED + reject 24->S16 narrowing! */
    {
        int32_t s24[32];
        size_t wav_sz = 0u;
        uint8_t *wav;
        LnvMediaSource *src = NULL;
        LnvMediaAudioDecoder *dec = NULL;
        uint8_t out24[32 * 3];
        uint32_t got = 0u, i;

        for (i = 0u; i < 32u; i++) s24[i] = ((int32_t)i * 250000) - 4000000;
        wav = tmed_make_wav_s24_(96000u, 1u, 32u, s24, &wav_sz);
        LNV_CHECK_EQ_INT(lnv_media_source_open_memory(ctx, wav, wav_sz, NULL, &src), LNV_OK);

        /* Narrowing 24-bit -> S16 MUST fail with LNV_ERR_INVALID_ARGUMENT (RFC-0013 §3.5). */
        {
            LnvMediaAudioDecoderDesc dd = { (uint32_t)sizeof(dd), 0u, LNV_AUDIO_FMT_S16, 0u };
            LNV_CHECK_EQ_INT(lnv_media_audio_decoder_create(src, &dd, &dec), LNV_ERR_INVALID_ARGUMENT);
            LNV_CHECK(dec == NULL);
        }
        LNV_CHECK_EQ_INT(lnv_media_audio_decoder_create(src, NULL, &dec), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_media_audio_decoder_read_frames(dec, out24, 32u, &got), LNV_OK);
        LNV_CHECK_EQ_INT(got, 32u);
        for (i = 0u; i < 32u; i++) {
            uint32_t u = (uint32_t)s24[i];
            LNV_CHECK_EQ_INT(out24[i * 3u + 0u], (uint8_t)(u & 0xFFu));
            LNV_CHECK_EQ_INT(out24[i * 3u + 1u], (uint8_t)((u >> 8) & 0xFFu));
            LNV_CHECK_EQ_INT(out24[i * 3u + 2u], (uint8_t)((u >> 16) & 0xFFu));
        }
        lnv_media_audio_decoder_destroy(dec);
        lnv_media_source_destroy(src);
        free(wav);
    }

    /* 1C. Virtual > 4 GiB RF64 custom reader (no 4 GiB cap on streaming reader, ADR-0015 §3) + >65536 short read! */
    {
        Rf64VirtualReader_ vr;
        LnvMediaReader r;
        LnvMediaSource *src = NULL;
        LnvMediaAudioTrackInfo ti;
        LnvMediaAudioDecoder *dec = NULL;
        int16_t *big_buf;
        uint32_t got = 0u;
        uint64_t data_bytes = 5000000000ULL; /* ~5 GiB (> 4 GiB!) */
        uint64_t total_frames = data_bytes / 4ULL; /* 48 kHz stereo S16 -> 1.25e9 frames (< 33.17e9 cap) */

        memset(&vr, 0, sizeof(vr));
        vr.virtual_size = (int64_t)(100ULL + data_bytes);
        memcpy(vr.hdr + 0, "RF64", 4);
        tmed_put_u32le_(vr.hdr + 4, 0xFFFFFFFFu);
        memcpy(vr.hdr + 8, "WAVEds64", 8);
        tmed_put_u32le_(vr.hdr + 16, 28u);
        tmed_put_u64le_(vr.hdr + 20, 92ULL + data_bytes);
        tmed_put_u64le_(vr.hdr + 28, data_bytes);
        tmed_put_u64le_(vr.hdr + 36, total_frames);
        tmed_put_u32le_(vr.hdr + 44, 0u);
        memcpy(vr.hdr + 48, "fmt ", 4);
        tmed_put_u32le_(vr.hdr + 52, 16u);
        tmed_put_u16le_(vr.hdr + 56, 1u);
        tmed_put_u16le_(vr.hdr + 58, 2u);
        tmed_put_u32le_(vr.hdr + 60, 48000u);
        tmed_put_u32le_(vr.hdr + 64, 192000u);
        tmed_put_u16le_(vr.hdr + 68, 4u);
        tmed_put_u16le_(vr.hdr + 70, 16u);
        memcpy(vr.hdr + 72, "JUNK", 4);
        tmed_put_u32le_(vr.hdr + 76, 12u);
        memcpy(vr.hdr + 92, "data", 4);
        tmed_put_u32le_(vr.hdr + 96, 0xFFFFFFFFu);

        memset(&r, 0, sizeof(r));
        r.size = (uint32_t)sizeof(r);
        r.read = rf64_read_; r.seek = rf64_seek_; r.tell = rf64_tell_; r.total_size = rf64_size_;
        r.user = &vr;

        LNV_CHECK_EQ_INT(lnv_media_source_open_reader(ctx, &r, NULL, &src), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_media_source_audio_track_info(src, 0u, &ti), LNV_OK);
        LNV_CHECK(strcmp(ti.container_name, "rf64") == 0);
        LNV_CHECK_EQ_U64(ti.total_frames, total_frames);

        /* Verify read_frames(100000) clamps to 65536 (short read, LNV_OK). */
        LNV_CHECK_EQ_INT(lnv_media_audio_decoder_create(src, NULL, &dec), LNV_OK);
        big_buf = (int16_t *)malloc(65536u * 2u * sizeof(int16_t));
        LNV_CHECK(big_buf != NULL);
        LNV_CHECK_EQ_INT(lnv_media_audio_decoder_read_frames(dec, big_buf, 100000u, &got), LNV_OK);
        LNV_CHECK_EQ_INT(got, LNV_MEDIA_MAX_READ_FRAMES);
        free(big_buf);
        lnv_media_audio_decoder_destroy(dec);
        lnv_media_source_destroy(src);
    }

    /* 1D. FLAC 16-bit & 24-bit bit-exact decode (24-bit -> S32 valid_bits=24 MSB-aligned, 24->S16 rejected). */
    {
        int32_t s16_in[64], s24_in[64];
        size_t f16_sz = 0u, f24_sz = 0u;
        uint8_t *f16, *f24;
        LnvMediaSource *src = NULL;
        LnvMediaAudioDecoder *dec = NULL;
        LnvAudioSpec sp;
        int16_t out16[64];
        int32_t out32[64];
        uint32_t got = 0u, i;

        for (i = 0u; i < 64u; i++) {
            s16_in[i] = (int32_t)((int)i * 300 - 9000);
            s24_in[i] = ((int32_t)i * 111111) - 3500000;
        }
        f16 = tmed_make_flac_mono_(16u, 64u, s16_in, NULL, 0u, &f16_sz);
        f24 = tmed_make_flac_mono_(24u, 64u, s24_in, NULL, 0u, &f24_sz);

        LNV_CHECK_EQ_INT(lnv_media_source_open_memory(ctx, f16, f16_sz, NULL, &src), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_media_audio_decoder_create(src, NULL, &dec), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_media_audio_decoder_read_frames(dec, out16, 64u, &got), LNV_OK);
        LNV_CHECK_EQ_INT(got, 64u);
        for (i = 0u; i < 64u; i++) LNV_CHECK_EQ_INT(out16[i], (int16_t)s16_in[i]);
        lnv_media_audio_decoder_destroy(dec);
        lnv_media_source_destroy(src);

        LNV_CHECK_EQ_INT(lnv_media_source_open_memory(ctx, f24, f24_sz, NULL, &src), LNV_OK);
        {
            LnvMediaAudioDecoderDesc bad = { (uint32_t)sizeof(bad), 0u, LNV_AUDIO_FMT_S16, 0u };
            LNV_CHECK_EQ_INT(lnv_media_audio_decoder_create(src, &bad, &dec), LNV_ERR_INVALID_ARGUMENT);
        }
        LNV_CHECK_EQ_INT(lnv_media_audio_decoder_create(src, NULL, &dec), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_media_audio_decoder_spec(dec, &sp), LNV_OK);
        LNV_CHECK_EQ_INT(sp.format, LNV_AUDIO_FMT_S32);
        LNV_CHECK_EQ_INT(sp.valid_bits, 24u);
        LNV_CHECK_EQ_INT(lnv_media_audio_decoder_read_frames(dec, out32, 64u, &got), LNV_OK);
        LNV_CHECK_EQ_INT(got, 64u);
        for (i = 0u; i < 64u; i++) LNV_CHECK_EQ_INT(out32[i], s24_in[i] * 256);
        lnv_media_audio_decoder_destroy(dec);
        lnv_media_source_destroy(src);

        free(f16);
        free(f24);
    }

    /* 1E. MP3 LAME/Xing encoder delay + trailing padding exact trim (RFC-0013 §3.5). */
    {
        size_t mp3_sz = 0u;
        uint8_t *mp3 = tmed_make_mp3_lame_(4u, 576u, 1152u, &mp3_sz);
        LnvMediaSource *src = NULL;
        LnvMediaAudioTrackInfo ti;
        LnvMediaAudioDecoder *dec = NULL;
        float pcm[4096 * 2];
        uint32_t total = 0u, got = 0u;

        LNV_CHECK_EQ_INT(lnv_media_source_open_memory(ctx, mp3, mp3_sz, NULL, &src), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_media_source_audio_track_info(src, 0u, &ti), LNV_OK);
        LNV_CHECK_EQ_INT(ti.codec, LNV_MEDIA_CODEC_MP3);
        /* 4 * 1152 - (576 + 529) - (1152 - 529) = 4608 - 1105 - 623 = 2880 exact trimmed frames! */
        LNV_CHECK_EQ_U64(ti.total_frames, 2880u);

        LNV_CHECK_EQ_INT(lnv_media_audio_decoder_create(src, NULL, &dec), LNV_OK);
        for (;;) {
            LNV_CHECK_EQ_INT(lnv_media_audio_decoder_read_frames(dec, pcm, 1024u, &got), LNV_OK);
            if (got == 0u) break;
            total += got;
        }
        LNV_CHECK_EQ_INT(total, 2880u);
        lnv_media_audio_decoder_destroy(dec);
        lnv_media_source_destroy(src);
        free(mp3);
    }

#if defined(LNV_TEST_MEDIA_OGG) && defined(LNV_TEST_MEDIA_OPUS)
    /* 1F. Ogg Opus: pre_skip + output_gain default applied + EOS granulepos trim + exact seek + chained Ogg! */
    {
        size_t sz_0db = 0u, sz_6db = 0u;
        uint8_t *opus_0db = tmed_make_ogg_opus_(0x1001u, 312u, 0, 6u, 200u, NULL, &sz_0db);
        uint8_t *opus_6db = tmed_make_ogg_opus_(0x1002u, 312u, 1536, 6u, 200u, NULL, &sz_6db); /* +6 dB = ~2x amp */
        LnvMediaSource *s0 = NULL, *s6 = NULL;
        LnvMediaAudioTrackInfo ti0, ti6;
        LnvMediaAudioDecoder *d0 = NULL, *d6 = NULL;
        float p0[6000 * 2], p6[6000 * 2];
        uint32_t n0 = 0u, n6 = 0u, g = 0u;
        double e0 = 0.0, e6 = 0.0;
        uint32_t i;

        /* 6 * 960 = 5760 raw; minus 200 EOS tail trim = 5560; minus 312 pre_skip = 5248 exact frames! */
        LNV_CHECK_EQ_INT(lnv_media_source_open_memory(ctx, opus_0db, sz_0db, NULL, &s0), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_media_source_audio_track_info(s0, 0u, &ti0), LNV_OK);
        LNV_CHECK_EQ_INT(ti0.codec, LNV_MEDIA_CODEC_OPUS);
        LNV_CHECK_EQ_INT(ti0.opus_pre_skip, 312u);
        LNV_CHECK_EQ_U64(ti0.total_frames, 5248u);
        LNV_CHECK(!ti0.is_chained_ogg);

        LNV_CHECK_EQ_INT(lnv_media_audio_decoder_create(s0, NULL, &d0), LNV_OK);
        while (lnv_media_audio_decoder_read_frames(d0, p0 + n0 * 2u, 1024u, &g) == LNV_OK && g > 0u) n0 += g;
        LNV_CHECK_EQ_INT(n0, 5248u);

        LNV_CHECK_EQ_INT(lnv_media_source_open_memory(ctx, opus_6db, sz_6db, NULL, &s6), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_media_source_audio_track_info(s6, 0u, &ti6), LNV_OK);
        LNV_CHECK_EQ_INT(ti6.opus_output_gain_q8, 1536);
        LNV_CHECK_EQ_INT(lnv_media_audio_decoder_create(s6, NULL, &d6), LNV_OK);
        while (lnv_media_audio_decoder_read_frames(d6, p6 + n6 * 2u, 1024u, &g) == LNV_OK && g > 0u) n6 += g;
        LNV_CHECK_EQ_INT(n6, 5248u);

        for (i = 0u; i < n0 * 2u; i++) {
            e0 += (double)p0[i] * (double)p0[i];
            e6 += (double)p6[i] * (double)p6[i];
        }
        /* +6 dB gain => ~4x energy ratio (check > 3.5x and < 4.5x). */
        LNV_CHECK(e0 > 1.0 && e6 / e0 > 3.5 && e6 / e0 < 4.5);

        /* Exact seek on Opus lands on exact frame with remaining count == 5248 - 2000 == 3248. */
        {
            uint64_t act = 0u;
            uint32_t rem = 0u;
            LNV_CHECK_EQ_INT(lnv_media_audio_decoder_seek(d0, 2000u, LNV_MEDIA_SEEK_EXACT, &act), LNV_OK);
            LNV_CHECK_EQ_U64(act, 2000u);
            while (lnv_media_audio_decoder_read_frames(d0, p0, 1024u, &g) == LNV_OK && g > 0u) rem += g;
            LNV_CHECK_EQ_INT(rem, 3248u);
        }

        lnv_media_audio_decoder_destroy(d0);
        lnv_media_audio_decoder_destroy(d6);
        lnv_media_source_destroy(s0);
        lnv_media_source_destroy(s6);

        /* Chained Ogg: concatenate two Opus streams with different serials -> is_chained_ogg == true, duration == 0! */
        {
            size_t comb_sz = sz_0db + sz_6db;
            uint8_t *comb = (uint8_t *)malloc(comb_sz);
            LnvMediaSource *sc = NULL;
            LnvMediaAudioTrackInfo tic;
            LNV_CHECK(comb != NULL);
            memcpy(comb, opus_0db, sz_0db);
            memcpy(comb + sz_0db, opus_6db, sz_6db);
            LNV_CHECK_EQ_INT(lnv_media_source_open_memory(ctx, comb, comb_sz, NULL, &sc), LNV_OK);
            LNV_CHECK_EQ_INT(lnv_media_source_audio_track_info(sc, 0u, &tic), LNV_OK);
            LNV_CHECK(tic.is_chained_ogg);
            LNV_CHECK_EQ_U64(tic.total_frames, 0u);
            LNV_CHECK_EQ_INT(tic.duration_ns, 0);
            lnv_media_source_destroy(sc);
            free(comb);
        }

        free(opus_0db);
        free(opus_6db);
    }
#endif

    /* 1G. Audio parameter error code boundaries (ADR-0015 §3): exact unique codes! */
    {
        int16_t dummy[16] = { 0 };
        size_t sz = 0u;
        uint8_t *w;
        LnvMediaSource *src = NULL;

        /* Memory source > 1 GiB -> LNV_ERR_LIMIT_EXCEEDED */
        LNV_CHECK_EQ_INT(lnv_media_source_open_memory(ctx, dummy, (size_t)LNV_MEDIA_MAX_MEMORY_SOURCE_BYTES + 1u, NULL, &src),
                         LNV_ERR_LIMIT_EXCEEDED);

        /* channels == 9 -> LNV_ERR_UNSUPPORTED */
        w = tmed_make_wav_s16_(48000u, 2u, 4u, dummy, &sz);
        tmed_put_u16le_(w + 22, 9u);
        LNV_CHECK_EQ_INT(lnv_media_source_open_memory(ctx, w, sz, NULL, &src), LNV_ERR_UNSUPPORTED);

        /* sample_rate == 4000 (< 8000) -> LNV_ERR_UNSUPPORTED */
        tmed_put_u16le_(w + 22, 2u);
        tmed_put_u32le_(w + 24, 4000u);
        LNV_CHECK_EQ_INT(lnv_media_source_open_memory(ctx, w, sz, NULL, &src), LNV_ERR_UNSUPPORTED);

        /* sample_rate == 768000 (> 384000) -> LNV_ERR_UNSUPPORTED */
        tmed_put_u32le_(w + 24, 768000u);
        LNV_CHECK_EQ_INT(lnv_media_source_open_memory(ctx, w, sz, NULL, &src), LNV_ERR_UNSUPPORTED);

        /* channels == 0 -> LNV_ERR_INVALID_DATA */
        tmed_put_u16le_(w + 22, 0u);
        tmed_put_u32le_(w + 24, 48000u);
        LNV_CHECK_EQ_INT(lnv_media_source_open_memory(ctx, w, sz, NULL, &src), LNV_ERR_INVALID_DATA);
        free(w);
    }

    lnv_context_destroy(ctx);
}

/* ==== Test 2: media.metadata.all_formats_limits_and_multivalue =============================== */

static size_t tmed_append_id3v23_frame_(uint8_t *dst, const char fid[4], const uint8_t *payload, uint32_t plen)
{
    memcpy(dst, fid, 4u);
    tmed_put_u32be_(dst + 4, plen);
    dst[8] = 0u; dst[9] = 0u;
    memcpy(dst + 10, payload, plen);
    return 10u + (size_t)plen;
}

typedef struct OversizedId3Reader_ {
    uint8_t       id3_hdr[10];
    uint64_t      id3_total;
    const uint8_t *wav;
    size_t        wav_sz;
    int64_t       pos;
} OversizedId3Reader_;

static int64_t oid3_read_(void *user, void *out_buf, size_t bytes)
{
    OversizedId3Reader_ *r = (OversizedId3Reader_ *)user;
    uint8_t *dst = (uint8_t *)out_buf;
    size_t done = 0u;
    int64_t end = (int64_t)(r->id3_total + (uint64_t)r->wav_sz);
    if (r->pos >= end) return 0;
    if ((int64_t)bytes > end - r->pos) bytes = (size_t)(end - r->pos);
    while (done < bytes) {
        if (r->pos < 10) {
            size_t t = (size_t)(10 - r->pos); if (t > bytes - done) t = bytes - done;
            memcpy(dst + done, r->id3_hdr + r->pos, t); r->pos += (int64_t)t; done += t;
        } else if ((uint64_t)r->pos < r->id3_total) {
            uint64_t rem = r->id3_total - (uint64_t)r->pos;
            size_t t = rem > (uint64_t)(bytes - done) ? (bytes - done) : (size_t)rem;
            memset(dst + done, 0, t); r->pos += (int64_t)t; done += t;
        } else {
            size_t woff = (size_t)((uint64_t)r->pos - r->id3_total);
            size_t t = r->wav_sz - woff; if (t > bytes - done) t = bytes - done;
            memcpy(dst + done, r->wav + woff, t); r->pos += (int64_t)t; done += t;
        }
    }
    return (int64_t)done;
}
static int64_t oid3_seek_(void *user, int64_t off, LnvMediaSeekOrigin o)
{
    OversizedId3Reader_ *r = (OversizedId3Reader_ *)user;
    int64_t end = (int64_t)(r->id3_total + (uint64_t)r->wav_sz);
    int64_t t = (o == LNV_MEDIA_SEEK_SET) ? off : (o == LNV_MEDIA_SEEK_CUR) ? (r->pos + off) : (end + off);
    if (t < 0 || t > end) return -1;
    r->pos = t;
    return t;
}
static int64_t oid3_size_(void *user)
{
    OversizedId3Reader_ *r = (OversizedId3Reader_ *)user;
    return (int64_t)(r->id3_total + (uint64_t)r->wav_sz);
}

/* [KI-384] A number that does not fit, or that has a sign, is no track number, and is not read as another one. */
static void test_media_metadata_numbers_out_of_range(void)
{
    static const struct { const char *text; uint32_t number, total; } rows[] = {
        { "3/12", 3u, 12u },
        { " 7/ 9", 7u, 9u },
        { "0012", 12u, 0u },
        { "4294967295/4294967295", 4294967295u, 4294967295u },
        { "4294967296", 0u, 0u },
        { "4294967299/5", 0u, 5u },
        { "5/4294967299", 5u, 0u },
        { "99999999999999999999999999/2", 0u, 2u },
        { "-1", 0u, 0u },
        { "4/-1", 4u, 0u },
        { "+3", 0u, 0u },
        { "A1", 0u, 0u },
        { "/8", 0u, 0u },
        { "5A/8", 5u, 0u },
    };
    /* RFC 7845 5.2.1: from -32768 to 32767. */
    static const struct { const char *text; bool has; float db; } gains[] = {
        { "-573", true, -573.0f / 256.0f },
        { "32767", true, 32767.0f / 256.0f },
        { "-32768", true, -128.0f },
        { "32768", false, 0.0f },
        { "99999999999999999999", false, 0.0f },
        { "-99999999999999999999", false, 0.0f },
    };
    LnvContext *ctx = tmed_ctx_create_();
    int16_t pcm[64] = { 0 };
    size_t wav_sz = 0u;
    uint8_t *wav = tmed_make_wav_s16_(48000u, 1u, 64u, pcm, &wav_sz);
    size_t i;
    LNV_REQUIRE(ctx != NULL && wav != NULL && wav_sz < 512u);
    for (i = 0u; i < LNV_ARRAY_COUNT(rows) + LNV_ARRAY_COUNT(gains); i++) {
        const bool gain = i >= LNV_ARRAY_COUNT(rows);
        const char *const text = gain ? gains[i - LNV_ARRAY_COUNT(rows)].text : rows[i].text;
        const int failed = lnv_test_current_failed();
        const uint32_t len = (uint32_t)strlen(text);
        uint8_t doc[1024];
        uint8_t p[128];
        size_t n = 10u;
        LnvMediaSource *src = NULL;
        LnvMediaMetadata *meta = NULL;
        LnvMediaMetadataView mv;
        memcpy(doc, "ID3", 3u); doc[3] = 3u; doc[4] = 0u; doc[5] = 0u;
        p[0] = 0u;
        if (gain) {
            memcpy(p + 1, "R128_TRACK_GAIN", 16u); /* with its NUL */
            memcpy(p + 17, text, len);
            n += tmed_append_id3v23_frame_(doc + n, "TXXX", p, 17u + len);
        } else {
            memcpy(p + 1, text, len);
            n += tmed_append_id3v23_frame_(doc + n, "TRCK", p, 1u + len);
        }
        tmed_put_synchsafe_(doc + 6, (uint32_t)(n - 10u));
        memcpy(doc + n, wav, wav_sz);
        LNV_CHECK_EQ_INT(lnv_media_source_open_memory(ctx, doc, n + wav_sz, NULL, &src), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_media_source_read_metadata(src, NULL, &meta), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_media_metadata_view(meta, &mv), LNV_OK);
        if (gain) {
            LNV_CHECK(mv.replay_gain.has_r128_track_gain == gains[i - LNV_ARRAY_COUNT(rows)].has);
            LNV_CHECK(fabsf(mv.replay_gain.r128_track_gain_db - gains[i - LNV_ARRAY_COUNT(rows)].db) < 0.001f);
        } else {
            LNV_CHECK_EQ_U64(mv.track_number, rows[i].number);
            LNV_CHECK_EQ_U64(mv.track_total, rows[i].total);
        }
        if (lnv_test_current_failed() != failed) printf("  in case \"%s\"\n", text);
        lnv_media_metadata_destroy(meta);
        lnv_media_source_destroy(src);
    }
    free(wav);
    lnv_context_destroy(ctx);
}

static void test_media_metadata_all(void)
{
    LnvContext *ctx = tmed_ctx_create_();
    int16_t pcm[64];
    size_t wav_sz = 0u;
    uint8_t *wav;
    uint32_t i;

    for (i = 0u; i < 64u; i++) pcm[i] = (int16_t)(i * 100);
    wav = tmed_make_wav_s16_(48000u, 1u, 64u, pcm, &wav_sz);

    /* 2A. ID3v2.3: enc=0 raw GBK bytes (is_legacy_8bit=true), UTF-16 BOM, UTF-8 + invalid byte -> U+FFFD,
     * multi-valued TPE1 -> extra_tags, TXXX ReplayGain, ALL 21 cover types (tested in batches) + >20 -> 0! */
    {
        uint8_t body[8192];
        size_t bpos = 0u;
        uint8_t p[256];
        /* TIT2: enc=0 legacy 8-bit GBK bytes for "你好" (0xC4 0xE3 0xBA 0xC3) */
        p[0] = 0u; p[1] = 0xC4u; p[2] = 0xE3u; p[3] = 0xBAu; p[4] = 0xC3u;
        bpos += tmed_append_id3v23_frame_(body + bpos, "TIT2", p, 5u);

        /* TPE1 #1 (UTF-8), #2 & #3 (multi-valued -> extra_tags!) */
        p[0] = 3u; memcpy(p + 1, "ArtistOne", 9); bpos += tmed_append_id3v23_frame_(body + bpos, "TPE1", p, 10u);
        p[0] = 3u; memcpy(p + 1, "ArtistTwo", 9); bpos += tmed_append_id3v23_frame_(body + bpos, "TPE1", p, 10u);
        p[0] = 3u; memcpy(p + 1, "ArtistThree", 11); bpos += tmed_append_id3v23_frame_(body + bpos, "TPE1", p, 12u);

        /* TALB: UTF-16LE with BOM ("A\u4E2D" -> FF FE 41 00 2D 4E) */
        p[0] = 1u; p[1] = 0xFFu; p[2] = 0xFEu; p[3] = 0x41u; p[4] = 0x00u; p[5] = 0x2Du; p[6] = 0x4Eu;
        bpos += tmed_append_id3v23_frame_(body + bpos, "TALB", p, 7u);

        /* TCON: UTF-8 with invalid byte 0xFF -> U+FFFD */
        p[0] = 3u; p[1] = 'R'; p[2] = 0xFFu; p[3] = 'k';
        bpos += tmed_append_id3v23_frame_(body + bpos, "TCON", p, 4u);

        /* TRCK: "3/12" */
        p[0] = 3u; memcpy(p + 1, "3/12", 4);
        bpos += tmed_append_id3v23_frame_(body + bpos, "TRCK", p, 5u);

        /* TXXX: REPLAYGAIN_TRACK_GAIN = "-6.25 dB" */
        p[0] = 3u; memcpy(p + 1, "REPLAYGAIN_TRACK_GAIN", 22); /* incl NUL */
        memcpy(p + 23, "-6.25 dB", 8);
        bpos += tmed_append_id3v23_frame_(body + bpos, "TXXX", p, 31u);

        /* APIC covers: type 3 (FRONT PNG), type 17 (verbatim 0..20!), type 99 (>20 -> 0!) */
        {
            static const uint8_t ctypes[3] = { 3u, 17u, 99u };
            uint32_t ci;
            for (ci = 0u; ci < 3u; ci++) {
                size_t ap = 0u;
                p[ap++] = 0u; /* enc */
                memcpy(p + ap, "image/png", 10); ap += 10u;
                p[ap++] = ctypes[ci];
                p[ap++] = 0u; /* empty desc */
                memcpy(p + ap, K_FAKE_PNG, sizeof(K_FAKE_PNG)); ap += sizeof(K_FAKE_PNG);
                bpos += tmed_append_id3v23_frame_(body + bpos, "APIC", p, (uint32_t)ap);
            }
        }

        {
            size_t tot = 10u + bpos + wav_sz;
            uint8_t *doc = (uint8_t *)malloc(tot);
            LnvMediaSource *src = NULL;
            LnvMediaMetadata *meta = NULL;
            LnvMediaMetadataView mv;
            LNV_CHECK(doc != NULL);
            memcpy(doc, "ID3", 3); doc[3] = 3u; doc[4] = 0u; doc[5] = 0u;
            tmed_put_synchsafe_(doc + 6, (uint32_t)bpos);
            memcpy(doc + 10, body, bpos);
            memcpy(doc + 10 + bpos, wav, wav_sz);

            LNV_CHECK_EQ_INT(lnv_media_source_open_memory(ctx, doc, tot, NULL, &src), LNV_OK);
            LNV_CHECK_EQ_INT(lnv_media_source_read_metadata(src, NULL, &meta), LNV_OK);
            /* Destroy source FIRST to verify decoupled immutable metadata lifetime (RFC-0013 §1.1)! */
            lnv_media_source_destroy(src);

            LNV_CHECK_EQ_INT(lnv_media_metadata_view(meta, &mv), LNV_OK);
            LNV_CHECK_EQ_INT(mv.source_format, LNV_MEDIA_META_ID3V2);
            LNV_CHECK(mv.title.is_legacy_8bit);
            LNV_CHECK_EQ_INT(mv.title.raw_size, 4u);
            LNV_CHECK(mv.title.raw_bytes[0] == 0xC4u && mv.title.raw_bytes[3] == 0xC3u);
            LNV_CHECK(lnv_utf8_validate(mv.title.utf8, mv.title.utf8_size, NULL));
            LNV_CHECK(strcmp(mv.artist.utf8, "ArtistOne") == 0);
            LNV_CHECK_EQ_INT(mv.extra_tag_count, 2u);
            LNV_CHECK(strcmp(mv.extra_tags[0].value.utf8, "ArtistTwo") == 0);
            LNV_CHECK(strcmp(mv.extra_tags[1].value.utf8, "ArtistThree") == 0);
            LNV_CHECK(strcmp(mv.album.utf8, "A\xE4\xB8\xAD") == 0);
            LNV_CHECK(strcmp(mv.genre.utf8, "R\xEF\xBF\xBDk") == 0);
            LNV_CHECK_EQ_INT(mv.track_number, 3u);
            LNV_CHECK_EQ_INT(mv.track_total, 12u);
            LNV_CHECK(mv.replay_gain.has_track_gain && fabsf(mv.replay_gain.track_gain_db - (-6.25f)) < 0.01f);
            LNV_CHECK_EQ_INT(mv.cover_count, 3u);
            LNV_CHECK_EQ_INT(mv.covers[0].type, LNV_MEDIA_COVER_FRONT);
            LNV_CHECK_EQ_INT(mv.covers[1].type, 17u); /* 0..20 verbatim! */
            LNV_CHECK_EQ_INT(mv.covers[2].type, LNV_MEDIA_COVER_OTHER); /* >20 -> 0! */
            LNV_CHECK(!mv.truncated);

            lnv_media_metadata_destroy(meta);
            free(doc);
        }
    }

    /* 2B. Virtual 20 MiB oversized ID3v2 (> 16 MiB cap): metadata sets TRUNC_ID3V2_OVERSIZED_SKIP + LNV_OK,
     * AND audio decoder still decodes all 64 WAV frames bit-exact! */
    {
        OversizedId3Reader_ oir;
        LnvMediaReader r;
        LnvMediaSource *src = NULL;
        LnvMediaMetadata *meta = NULL;
        LnvMediaMetadataView mv;
        LnvMediaAudioDecoder *dec = NULL;
        int16_t out[64];
        uint32_t got = 0u;
        uint32_t body_20m = 20u * 1024u * 1024u;

        memset(&oir, 0, sizeof(oir));
        memcpy(oir.id3_hdr, "ID3", 3); oir.id3_hdr[3] = 3u; oir.id3_hdr[4] = 0u; oir.id3_hdr[5] = 0u;
        tmed_put_synchsafe_(oir.id3_hdr + 6, body_20m);
        oir.id3_total = 10ULL + (uint64_t)body_20m;
        oir.wav = wav;
        oir.wav_sz = wav_sz;

        memset(&r, 0, sizeof(r));
        r.size = (uint32_t)sizeof(r);
        r.read = oid3_read_; r.seek = oid3_seek_; r.total_size = oid3_size_;
        r.user = &oir;

        LNV_CHECK_EQ_INT(lnv_media_source_open_reader(ctx, &r, NULL, &src), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_media_source_read_metadata(src, NULL, &meta), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_media_metadata_view(meta, &mv), LNV_OK);
        LNV_CHECK(mv.truncated);
        LNV_CHECK((mv.truncated_flags & LNV_MEDIA_TRUNC_ID3V2_OVERSIZED_SKIP) != 0u);
        lnv_media_metadata_destroy(meta);

        LNV_CHECK_EQ_INT(lnv_media_audio_decoder_create(src, NULL, &dec), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_media_audio_decoder_read_frames(dec, out, 64u, &got), LNV_OK);
        LNV_CHECK_EQ_INT(got, 64u);
        LNV_CHECK(memcmp(out, pcm, sizeof(pcm)) == 0);
        lnv_media_audio_decoder_destroy(dec);
        lnv_media_source_destroy(src);
    }

    /* 2C. FLAC Vorbis Comment + PICTURE + custom lowered limits triggering TRUNC_TEXT_VALUE & TRUNC_COVER_SIZE! */
    {
        uint8_t extra[512];
        size_t epos = 0u;
        int32_t s16[32] = { 0 };
        size_t fsz = 0u;
        uint8_t *fl;
        LnvMediaSource *src = NULL;
        LnvMediaMetadata *meta = NULL;
        LnvMediaMetadataView mv;

        /* Block 4: VORBIS_COMMENT (not last) */
        {
            uint8_t vc[256];
            size_t vp = 0u;
            const char *c1 = "TITLE=FLAC Title";
            const char *c2 = "COMMENT=ThisCommentExceeds20BytesLimit";
            tmed_put_u32le_(vc + vp, 4u); vp += 4u; memcpy(vc + vp, "test", 4); vp += 4u;
            tmed_put_u32le_(vc + vp, 2u); vp += 4u;
            tmed_put_u32le_(vc + vp, (uint32_t)strlen(c1)); vp += 4u; memcpy(vc + vp, c1, strlen(c1)); vp += strlen(c1);
            tmed_put_u32le_(vc + vp, (uint32_t)strlen(c2)); vp += 4u; memcpy(vc + vp, c2, strlen(c2)); vp += strlen(c2);
            extra[epos++] = 4u; /* not last */
            extra[epos++] = 0u; extra[epos++] = 0u; extra[epos++] = (uint8_t)vp;
            memcpy(extra + epos, vc, vp); epos += vp;
        }
        /* Block 6: PICTURE (is_last = 0x86, type 14 verbatim, JPEG) */
        {
            uint8_t pic[128];
            size_t pp = 0u;
            tmed_put_u32be_(pic + pp, 14u); pp += 4u; /* type 14 */
            tmed_put_u32be_(pic + pp, 10u); pp += 4u; memcpy(pic + pp, "image/jpeg", 10); pp += 10u;
            tmed_put_u32be_(pic + pp, 0u);  pp += 4u; /* desc */
            tmed_put_u32be_(pic + pp, 1u);  pp += 4u; /* w */
            tmed_put_u32be_(pic + pp, 1u);  pp += 4u; /* h */
            tmed_put_u32be_(pic + pp, 24u); pp += 4u; /* depth */
            tmed_put_u32be_(pic + pp, 0u);  pp += 4u; /* colors */
            tmed_put_u32be_(pic + pp, (uint32_t)sizeof(K_FAKE_JPG)); pp += 4u;
            memcpy(pic + pp, K_FAKE_JPG, sizeof(K_FAKE_JPG)); pp += sizeof(K_FAKE_JPG);
            extra[epos++] = 0x86u; /* is_last + type 6 */
            extra[epos++] = 0u; extra[epos++] = 0u; extra[epos++] = (uint8_t)pp;
            memcpy(extra + epos, pic, pp); epos += pp;
        }

        fl = tmed_make_flac_mono_(16u, 32u, s16, extra, epos, &fsz);
        LNV_CHECK_EQ_INT(lnv_media_source_open_memory(ctx, fl, fsz, NULL, &src), LNV_OK);

        /* Tight limits: max_tag_value_bytes = 20, max_cover_bytes = 4 -> skips comment & cover, keeps title, LNV_OK! */
        {
            LnvMediaMetaReadDesc md;
            memset(&md, 0, sizeof(md));
            md.size = (uint32_t)sizeof(md);
            md.limits.size = (uint32_t)sizeof(md.limits);
            md.limits.max_tag_value_bytes = 20u;
            md.limits.max_cover_bytes = 4u;
            LNV_CHECK_EQ_INT(lnv_media_source_read_metadata(src, &md, &meta), LNV_OK);
            LNV_CHECK_EQ_INT(lnv_media_metadata_view(meta, &mv), LNV_OK);
            LNV_CHECK(mv.title.utf8 != NULL && strcmp(mv.title.utf8, "FLAC Title") == 0);
            LNV_CHECK(mv.comment.utf8 == NULL);
            LNV_CHECK_EQ_INT(mv.cover_count, 0u);
            LNV_CHECK(mv.truncated);
            LNV_CHECK((mv.truncated_flags & LNV_MEDIA_TRUNC_TEXT_VALUE) != 0u);
            LNV_CHECK((mv.truncated_flags & LNV_MEDIA_TRUNC_COVER_SIZE) != 0u);
            lnv_media_metadata_destroy(meta);
        }

        /* Default limits: both comment & type-14 JPEG cover extracted! */
        LNV_CHECK_EQ_INT(lnv_media_source_read_metadata(src, NULL, &meta), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_media_metadata_view(meta, &mv), LNV_OK);
        LNV_CHECK(mv.comment.utf8 != NULL && strcmp(mv.comment.utf8, "ThisCommentExceeds20BytesLimit") == 0);
        LNV_CHECK_EQ_INT(mv.cover_count, 1u);
        LNV_CHECK_EQ_INT(mv.covers[0].type, 14u);
        LNV_CHECK(strcmp(mv.covers[0].mime, "image/jpeg") == 0);
        lnv_media_metadata_destroy(meta);
        lnv_media_source_destroy(src);
        free(fl);
    }

#if defined(LNV_TEST_MEDIA_OGG) && defined(LNV_TEST_MEDIA_OPUS)
    /* 2D. Ogg OpusTags: R128_TRACK_GAIN / R128_ALBUM_GAIN + Base64 METADATA_BLOCK_PICTURE! */
    {
        size_t osz = 0u;
        uint8_t *ob = tmed_make_ogg_opus_(0x2001u, 312u, 0, 2u, 0u, NULL, &osz);
        LnvMediaSource *src = NULL;
        LnvMediaMetadata *meta = NULL;
        LnvMediaMetadataView mv;
        LNV_CHECK_EQ_INT(lnv_media_source_open_memory(ctx, ob, osz, NULL, &src), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_media_source_read_metadata(src, NULL, &meta), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_media_metadata_view(meta, &mv), LNV_OK);
        LNV_CHECK_EQ_INT(mv.source_format, LNV_MEDIA_META_OGG);
        LNV_CHECK(mv.title.utf8 != NULL && strcmp(mv.title.utf8, "Opus Song") == 0);
        LNV_CHECK(mv.replay_gain.has_r128_track_gain && fabsf(mv.replay_gain.r128_track_gain_db - (-2.0f)) < 0.01f);
        LNV_CHECK(mv.replay_gain.has_r128_album_gain && fabsf(mv.replay_gain.r128_album_gain_db - (-1.0f)) < 0.01f);
        lnv_media_metadata_destroy(meta);
        lnv_media_source_destroy(src);
        free(ob);
    }
#endif

    free(wav);
    lnv_context_destroy(ctx);
}

/* ==== Test 3: media.feeder (manual + threaded + 1000 seeks + PR #109 #1 + gapless + cancel) == */

#if defined(LNV_HAS_AUDIO)

typedef struct GatedReader_ {
    const uint8_t *data;
    size_t         size;
    size_t         pos;
    bool           seekable;
    bool           fail_after_first;
    uint32_t       reads;
    bool           block_on_read;
    LnvAtomicU32   cancelled;
    LnvAtomicU32   in_read;
    LnvAtomicU32   hold;     /* a read waits as long as this is 1, then goes on as usual */
    LnvAtomicU32   owner_io_calls;
    uint64_t       owner_tid;
} GatedReader_;

static int64_t gr_read_(void *user, void *out_buf, size_t bytes)
{
    GatedReader_ *g = (GatedReader_ *)user;
    if (g->owner_tid != 0u && lnv_thread_current_id() == g->owner_tid) {
        lnv_atomic_fetch_add_u32(&g->owner_io_calls, 1u, LNV_ORDER_RELAXED);
    }
    if (g->block_on_read) {
        lnv_atomic_store_u32(&g->in_read, 1u, LNV_ORDER_RELEASE);
        while (lnv_atomic_load_u32(&g->cancelled, LNV_ORDER_ACQUIRE) == 0u) {
            lnv_sleep_ns(1000000ULL);
        }
        lnv_atomic_store_u32(&g->in_read, 0u, LNV_ORDER_RELEASE);
        return -1;
    }
    if (lnv_atomic_load_u32(&g->hold, LNV_ORDER_ACQUIRE) != 0u) {
        lnv_atomic_store_u32(&g->in_read, 1u, LNV_ORDER_RELEASE);
        while (lnv_atomic_load_u32(&g->hold, LNV_ORDER_ACQUIRE) != 0u) lnv_sleep_ns(1000000ULL);
        lnv_atomic_store_u32(&g->in_read, 0u, LNV_ORDER_RELEASE);
    }
    g->reads++;
    if (g->fail_after_first && g->reads > 2u) {
        return -1;
    }
    {
        size_t avail = g->pos < g->size ? g->size - g->pos : 0u;
        size_t take = bytes < avail ? bytes : avail;
        if (take > 0u) {
            memcpy(out_buf, g->data + g->pos, take);
            g->pos += take;
        }
        return (int64_t)take;
    }
}

static int64_t gr_seek_(void *user, int64_t off, LnvMediaSeekOrigin o)
{
    GatedReader_ *g = (GatedReader_ *)user;
    int64_t t;
    if (!g->seekable) return -1;
    if (g->owner_tid != 0u && lnv_thread_current_id() == g->owner_tid) {
        lnv_atomic_fetch_add_u32(&g->owner_io_calls, 1u, LNV_ORDER_RELAXED);
    }
    t = (o == LNV_MEDIA_SEEK_SET) ? off : (o == LNV_MEDIA_SEEK_CUR) ? ((int64_t)g->pos + off) : ((int64_t)g->size + off);
    if (t < 0 || (size_t)t > g->size) return -1;
    g->pos = (size_t)t;
    return t;
}

static int64_t gr_size_(void *user) { return (int64_t)((GatedReader_ *)user)->size; }
static void gr_cancel_(void *user)
{
    GatedReader_ *g = (GatedReader_ *)user;
    lnv_atomic_store_u32(&g->cancelled, 1u, LNV_ORDER_RELEASE);
}

static void test_media_feeder_all(void)
{
    LnvContext *ctx = tmed_ctx_create_();
    LnvAudioEngineDesc aed = lnv_audio_engine_desc_default();
    LnvAudioEngine *eng = NULL;
    LnvAudioOutput *out = NULL;
    LnvAudioOutputDesc od;
    LnvAudioSpec spec = { LNV_AUDIO_FMT_S16, 48000u, 1u, 16u };

    aed.flags = LNV_AUDIO_ENGINE_OFFLINE;
    LNV_CHECK_EQ_INT(lnv_audio_engine_create(ctx, &aed, &eng), LNV_OK);
    od = lnv_audio_output_desc_default();
    od.mode = LNV_AUDIO_MODE_BITPERFECT;
    od.spec = spec;
    od.desired_period_frames = 256u;
    LNV_CHECK_EQ_INT(lnv_audio_output_open(eng, &od, &out), LNV_OK);

    /* 3A. Manual pump + gapless 2-track queue_next + take_finished exact boundary + PR #109 #1 pre-write seek! */
    {
        int16_t t1_pcm[1024], t2_pcm[1024];
        size_t sz1 = 0u, sz2 = 0u;
        uint8_t *w1, *w2;
        LnvMediaSource *s1 = NULL, *s2 = NULL;
        LnvMediaAudioDecoder *d1 = NULL, *d2 = NULL, *fin = NULL;
        LnvAudioStreamDesc sd;
        LnvAudioStream st = { 0u };
        LnvMediaAudioFeederDesc fd;
        LnvMediaAudioFeeder *feeder = NULL;
        uint32_t i, pushed = 0u;
        uint64_t bframe = 0u;
        int64_t bns = 0;

        for (i = 0u; i < 1024u; i++) {
            t1_pcm[i] = (i < 512u) ? (int16_t)0x1111 : (int16_t)0x5555;
            t2_pcm[i] = (int16_t)0x2222;
        }
        w1 = tmed_make_wav_s16_(48000u, 1u, 1024u, t1_pcm, &sz1);
        w2 = tmed_make_wav_s16_(48000u, 1u, 1024u, t2_pcm, &sz2);

        LNV_CHECK_EQ_INT(lnv_media_source_open_memory(ctx, w1, sz1, NULL, &s1), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_media_source_open_memory(ctx, w2, sz2, NULL, &s2), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_media_audio_decoder_create(s1, NULL, &d1), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_media_audio_decoder_create(s2, NULL, &d2), LNV_OK);

        sd = lnv_audio_stream_desc_default();
        sd.source_spec = spec;
        sd.ring_capacity_frames = 4096u;
        LNV_CHECK_EQ_INT(lnv_audio_stream_create(out, &sd, &st), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_audio_stream_play(out, st), LNV_OK);

        memset(&fd, 0, sizeof(fd));
        fd.size = (uint32_t)sizeof(fd);
        fd.flags = LNV_MEDIA_FEEDER_MANUAL;
        fd.decode_chunk_frames = 512u;
        LNV_CHECK_EQ_INT(lnv_media_audio_feeder_create(ctx, out, st, d1, &fd, &feeder), LNV_OK);

        /* PR #109 #1: pump 256 frames (leaves 256 stale 0x1111 frames buffered inside feeder->pcm_buf!),
         * then call feeder_seek(512) -> next pump MUST discard the 256 stale 0x1111 frames BEFORE write_pcm
         * and push ONLY 0x5555! */
        LNV_CHECK_EQ_INT(lnv_media_audio_feeder_pump(feeder, 256u, &pushed), LNV_OK);
        LNV_CHECK_EQ_INT(pushed, 256u);
        LNV_CHECK_EQ_INT(lnv_media_audio_feeder_seek(feeder, 512u, LNV_MEDIA_SEEK_FAST, NULL), LNV_ERR_UNSUPPORTED);
        LNV_CHECK_EQ_INT(lnv_media_audio_feeder_seek(feeder, 512u, LNV_MEDIA_SEEK_EXACT, NULL), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_media_audio_feeder_queue_next(feeder, d2), LNV_OK);

        /* Pump remaining 512 frames of track 1 (0x5555) + 1024 frames of track 2 (0x2222) = 1536 frames! */
        LNV_CHECK_EQ_INT(lnv_media_audio_feeder_pump(feeder, 2048u, &pushed), LNV_OK);
        LNV_CHECK_EQ_INT(pushed, 1536u);

        /* Verify take_finished returns d1 and exact handoff boundary (256 + 512 = 768 pushed frames)! */
        LNV_CHECK_EQ_INT(lnv_media_audio_feeder_take_finished(feeder, &fin, &bframe, &bns), LNV_OK);
        LNV_CHECK(fin == d1);
        LNV_CHECK_EQ_U64(bframe, 768u);
        LNV_CHECK_EQ_INT(bns, 21333333); /* content time: seek to frame 512, then 512 frames */
        LNV_CHECK_EQ_INT(lnv_media_audio_feeder_take_finished(feeder, &fin, NULL, NULL), LNV_ERR_NOT_FOUND);

        /* Render offline output and verify ZERO stale 0x1111 samples and ZERO silence gap at 0x5555 -> 0x2222! */
        {
            int16_t rendered[1536];
            LNV_CHECK_EQ_INT(lnv_audio_output_render_offline(out, rendered, 1536u), LNV_OK);
            for (i = 0u; i < 512u; i++) LNV_CHECK_EQ_INT(rendered[i], (int16_t)0x5555);
            for (i = 512u; i < 1536u; i++) LNV_CHECK_EQ_INT(rendered[i], (int16_t)0x2222);
        }

        lnv_media_audio_feeder_destroy(feeder);
        lnv_audio_stream_destroy(out, st);
        lnv_media_audio_decoder_destroy(d1);
        lnv_media_audio_decoder_destroy(d2);
        lnv_media_source_destroy(s1);
        lnv_media_source_destroy(s2);
        free(w1);
        free(w2);
    }

    /* 3B. Background feeder thread (TSan-clean): 1,000 random async seeks with ZERO IO on owner thread! */
    {
        int16_t *pcm = (int16_t *)malloc(16384u * sizeof(int16_t));
        size_t wsz = 0u;
        uint8_t *wav;
        GatedReader_ gr;
        LnvMediaReader mr;
        LnvMediaSource *src = NULL;
        LnvMediaAudioDecoder *dec = NULL;
        LnvAudioStreamDesc sd;
        LnvAudioStream st = { 0u };
        LnvMediaAudioFeederDesc fd;
        LnvMediaAudioFeeder *feeder = NULL;
        uint32_t i, rng = 0x12345678u;

        LNV_CHECK(pcm != NULL);
        for (i = 0u; i < 16384u; i++) pcm[i] = (int16_t)i;
        wav = tmed_make_wav_s16_(48000u, 1u, 16384u, pcm, &wsz);
        free(pcm);

        memset(&gr, 0, sizeof(gr));
        gr.data = wav; gr.size = wsz; gr.seekable = true;
        memset(&mr, 0, sizeof(mr));
        mr.size = (uint32_t)sizeof(mr);
        mr.read = gr_read_; mr.seek = gr_seek_; mr.total_size = gr_size_; mr.cancel = gr_cancel_;
        mr.user = &gr;

        LNV_CHECK_EQ_INT(lnv_media_source_open_reader(ctx, &mr, NULL, &src), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_media_audio_decoder_create(src, NULL, &dec), LNV_OK);

        sd = lnv_audio_stream_desc_default();
        sd.source_spec = spec;
        sd.ring_capacity_frames = 2048u;
        LNV_CHECK_EQ_INT(lnv_audio_stream_create(out, &sd, &st), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_audio_stream_play(out, st), LNV_OK);

        memset(&fd, 0, sizeof(fd));
        fd.size = (uint32_t)sizeof(fd);
        fd.decode_chunk_frames = 512u;
        /* Arm owner-thread IO tripwire BEFORE launching background feeder thread! */
        gr.owner_tid = lnv_thread_current_id();
        lnv_atomic_store_u32(&gr.owner_io_calls, 0u, LNV_ORDER_RELEASE);

        LNV_CHECK_EQ_INT(lnv_media_audio_feeder_create(ctx, out, st, dec, &fd, &feeder), LNV_OK);
        for (i = 0u; i < 1000u; i++) {
            int64_t tns = 0;
            rng = rng * 1664525u + 1013904223u;
            LNV_CHECK_EQ_INT(lnv_media_audio_feeder_seek(feeder, rng % 16000u, LNV_MEDIA_SEEK_EXACT, &tns), LNV_OK);
            /* Drain the offline audio backend's 512-slot command ring periodically just like a real callback. */
            if ((i & 15u) == 15u) {
                int16_t sink[256];
                LNV_CHECK_EQ_INT(lnv_audio_output_render_offline(out, sink, 256u), LNV_OK);
            }
        }
        /* Owner thread MUST have executed ZERO reader IO during 1,000 async seeks! */
        LNV_CHECK_EQ_INT(lnv_atomic_load_u32(&gr.owner_io_calls, LNV_ORDER_ACQUIRE), 0u);

        lnv_media_audio_feeder_destroy(feeder);
        lnv_audio_stream_destroy(out, st);
        lnv_media_audio_decoder_destroy(dec);
        lnv_media_source_destroy(src);
        free(wav);
    }

    /* 3C. Blocking slow reader->read unblocked immediately by reader->cancel during feeder_destroy! */
    {
        int16_t pcm[256] = { 0 };
        size_t wsz = 0u;
        uint8_t *wav = tmed_make_wav_s16_(48000u, 1u, 256u, pcm, &wsz);
        GatedReader_ gr;
        LnvMediaReader mr;
        LnvMediaSource *src = NULL;
        LnvMediaAudioDecoder *dec = NULL;
        LnvAudioStreamDesc sd;
        LnvAudioStream st = { 0u };
        LnvMediaAudioFeeder *feeder = NULL;
        uint32_t spin = 0u;

        memset(&gr, 0, sizeof(gr));
        gr.data = wav; gr.size = wsz; gr.seekable = true;
        memset(&mr, 0, sizeof(mr));
        mr.size = (uint32_t)sizeof(mr);
        mr.read = gr_read_; mr.seek = gr_seek_; mr.total_size = gr_size_; mr.cancel = gr_cancel_;
        mr.user = &gr;

        LNV_CHECK_EQ_INT(lnv_media_source_open_reader(ctx, &mr, NULL, &src), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_media_audio_decoder_create(src, NULL, &dec), LNV_OK);
        sd = lnv_audio_stream_desc_default();
        sd.source_spec = spec;
        sd.ring_capacity_frames = 2048u;
        LNV_CHECK_EQ_INT(lnv_audio_stream_create(out, &sd, &st), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_audio_stream_play(out, st), LNV_OK);

        /* Arm blocking read right before starting feeder thread. */
        gr.block_on_read = true;
        LNV_CHECK_EQ_INT(lnv_media_audio_feeder_create(ctx, out, st, dec, NULL, &feeder), LNV_OK);
        while (lnv_atomic_load_u32(&gr.in_read, LNV_ORDER_ACQUIRE) == 0u && spin++ < 2000u) {
            lnv_sleep_ns(1000000ULL);
        }
        /* feeder_destroy MUST call gr_cancel_() and return promptly without hanging! */
        lnv_media_audio_feeder_destroy(feeder);
        LNV_CHECK_EQ_INT(lnv_atomic_load_u32(&gr.cancelled, LNV_ORDER_ACQUIRE), 1u);

        lnv_audio_stream_destroy(out, st);
        lnv_media_audio_decoder_destroy(dec);
        lnv_media_source_destroy(src);
        free(wav);
    }

    lnv_audio_output_close(out);
    lnv_audio_engine_destroy(eng);
    lnv_context_destroy(ctx);
}

#endif /* LNV_HAS_AUDIO */

/* ==== Test 4: media.platform.caps_and_win_sta_mta ============================================ */

#if defined(_WIN32)
typedef struct StaProbeArg_ {
    LnvContext *ctx;
    bool        ok;
} StaProbeArg_;

static void sta_thread_fn_(void *arg)
{
    StaProbeArg_ *a = (StaProbeArg_ *)arg;
    HRESULT hr = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED); /* STA thread! */
    LnvMediaCodecCaps caps[8];
    uint32_t cnt = 0u;
    if (SUCCEEDED(hr)) {
        a->ok = (lnv_media_audio_caps(a->ctx, caps, 8u, &cnt) == LNV_OK && cnt == 7u);
        /* Verify STA apartment is still intact (not torn down by caps probe). */
        if (CoInitializeEx(NULL, COINIT_APARTMENTTHREADED) == S_FALSE) {
            CoUninitialize();
        } else {
            a->ok = false;
        }
        CoUninitialize();
    }
}

#  if defined(LNV_HAS_AUDIO)
/* 13-byte valid AAC-LC 44.1 kHz stereo silent ADTS frame (7-byte ADTS header + 6-byte CPE silence). */
static const uint8_t K_ADTS_AAC_FRAME[13] = {
    0xFFu, 0xF1u, 0x50u, 0x80u, 0x01u, 0xBFu, 0xFCu,
    0x21u, 0x00u, 0x00u, 0x00u, 0x00u, 0x1Cu
};

typedef struct WinMfStaOpenArg_ {
    LnvContext           *ctx;
    const uint8_t        *adts_data;
    size_t                adts_size;
    LnvMediaSource       *src;
    LnvMediaAudioDecoder *dec;
    bool                  ok;
} WinMfStaOpenArg_;

static void win_mf_sta_open_fn_(void *arg)
{
    WinMfStaOpenArg_ *a = (WinMfStaOpenArg_ *)arg;
    HRESULT hr = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    if (FAILED(hr)) return;
    if (lnv_media_source_open_memory(a->ctx, a->adts_data, a->adts_size, NULL, &a->src) == LNV_OK
        && lnv_media_audio_decoder_create(a->src, NULL, &a->dec) == LNV_OK) {
        /* Confirm our STA COM refcount was NOT decremented by MF open. */
        HRESULT chk = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
        if (chk == S_FALSE) {
            CoUninitialize();
            a->ok = true;
        } else if (chk == S_OK) {
            CoUninitialize();
        }
    }
    CoUninitialize();
}

typedef struct WinMfDestroyArg_ {
    LnvMediaAudioDecoder *dec;
    bool                  pre_init_sta;
    bool                  ok;
} WinMfDestroyArg_;

static void win_mf_destroy_thread_fn_(void *arg)
{
    WinMfDestroyArg_ *a = (WinMfDestroyArg_ *)arg;
    if (a->pre_init_sta) {
        HRESULT hr = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
        HRESULT chk;
        if (FAILED(hr)) return;
        lnv_media_audio_decoder_destroy(a->dec);
        /* STA refcount must remain 1 (CoInitializeEx returns S_FALSE, not S_OK). */
        chk = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
        if (chk == S_FALSE) {
            CoUninitialize();
            a->ok = true;
        } else if (chk == S_OK) {
            CoUninitialize();
        }
        CoUninitialize();
    } else {
        /* Thread starts without COM; destroy must pair MTA enter/leave so STA init succeeds with S_OK. */
        HRESULT chk;
        lnv_media_audio_decoder_destroy(a->dec);
        chk = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
        if (chk == S_OK) {
            CoUninitialize();
            a->ok = true;
        } else if (chk == S_FALSE) {
            CoUninitialize();
        }
    }
}
#  endif
#endif

static void test_media_platform_caps(void)
{
    LnvContext *ctx = tmed_ctx_create_();
    LnvMediaCodecCaps caps[8];
    uint32_t cnt = 0u, i;

    LNV_CHECK_EQ_INT(lnv_media_audio_caps(ctx, NULL, 0u, &cnt), LNV_OK);
    LNV_CHECK_EQ_INT(cnt, 7u);
    LNV_CHECK_EQ_INT(lnv_media_audio_caps(ctx, caps, 8u, &cnt), LNV_OK);
    LNV_CHECK_EQ_INT(cnt, 7u);
    /* Layer 1 WAV/FLAC/MP3 are always supported. */
    for (i = 0u; i < 3u; i++) {
        LNV_CHECK(caps[i].supported);
        LNV_CHECK_EQ_INT(caps[i].layer, LNV_MEDIA_LAYER_BUILTIN_DR_LIBS);
    }

#if defined(_WIN32)
    /* RFC-0013 §3.5 + PR #109 #2: concurrent STA (RPC_E_CHANGED_MODE) + MTA caps probing! */
    {
        StaProbeArg_ a = { ctx, false };
        LnvThread *th = NULL;
        LNV_CHECK_EQ_INT(lnv_thread_create(lnv_context_allocator(ctx), sta_thread_fn_, &a, "win-sta-mf-test", &th), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_media_audio_caps(ctx, caps, 8u, &cnt), LNV_OK);
        lnv_thread_join(th);
        LNV_CHECK(a.ok);
    }

#  if defined(LNV_HAS_AUDIO)
    /* PR #117 review #1 (RFC-0013 §3.5): open MF AAC decoder on STA thread -> decode & seek on
     * real feeder thread (never COM-initialized) -> destroy decoder on a 3rd thread (STA & bare). */
    {
        bool aac_supported = false;
        for (i = 0u; i < cnt; i++) {
            if (caps[i].codec == LNV_MEDIA_CODEC_AAC && caps[i].supported) {
                aac_supported = true;
            }
        }
        if (aac_supported) {
            const uint32_t nframes = 120u; /* ~2.78 s of 44.1 kHz stereo AAC-LC */
            size_t adts_sz = (size_t)nframes * sizeof(K_ADTS_AAC_FRAME);
            uint8_t *adts = (uint8_t *)malloc(adts_sz);
            int pass;
            printf("  [media.platform] Windows MF AAC MFT available: running cross-thread STA/feeder/destroy test\n");
            LNV_CHECK(adts != NULL);
            for (i = 0u; i < nframes; i++) {
                memcpy(adts + (size_t)i * sizeof(K_ADTS_AAC_FRAME), K_ADTS_AAC_FRAME, sizeof(K_ADTS_AAC_FRAME));
            }

            for (pass = 0; pass < 2; pass++) {
                WinMfStaOpenArg_ oa;
                WinMfDestroyArg_ da;
                LnvThread *th_open = NULL;
                LnvThread *th_destroy = NULL;
                LnvAudioEngine *eng = NULL;
                LnvAudioOutput *out = NULL;
                LnvAudioStream st = { 0 };
                LnvMediaAudioFeeder *feeder = NULL;
                LnvAudioEngineDesc ed = lnv_audio_engine_desc_default();
                LnvAudioOutputDesc od = lnv_audio_output_desc_default();
                LnvAudioStreamDesc sd = lnv_audio_stream_desc_default();
                LnvAudioSpec spec;
                LnvMediaAudioFeederStats fstats;
                float scratch[2048 * 2];
                uint32_t spin = 0u;
                uint64_t pushed_before_seek = 0u;

                memset(&oa, 0, sizeof(oa));
                memset(&fstats, 0, sizeof(fstats));
                oa.ctx = ctx;
                oa.adts_data = adts;
                oa.adts_size = adts_sz;

                /* Thread 1 (STA): open source and MF AAC decoder. */
                LNV_CHECK_EQ_INT(lnv_thread_create(lnv_context_allocator(ctx), win_mf_sta_open_fn_, &oa,
                                                   "win-mf-sta-open", &th_open), LNV_OK);
                lnv_thread_join(th_open);
                LNV_CHECK(oa.ok);
                LNV_CHECK(oa.src != NULL);
                LNV_CHECK(oa.dec != NULL);
                LNV_CHECK_EQ_INT(lnv_media_audio_decoder_spec(oa.dec, &spec), LNV_OK);

                /* Real feeder thread (no pre-existing COM): decode frames and execute an async seek. */
                ed.flags = LNV_AUDIO_ENGINE_OFFLINE;
                LNV_CHECK_EQ_INT(lnv_audio_engine_create(ctx, &ed, &eng), LNV_OK);
                od.mode = LNV_AUDIO_MODE_STANDARD;
                od.spec = spec;
                od.desired_period_frames = 512u;
                LNV_CHECK_EQ_INT(lnv_audio_output_open(eng, &od, &out), LNV_OK);
                sd.source_spec = spec;
                sd.ring_capacity_frames = 8192u;
                LNV_CHECK_EQ_INT(lnv_audio_stream_create(out, &sd, &st), LNV_OK);
                LNV_CHECK_EQ_INT(lnv_audio_stream_play(out, st), LNV_OK);

                LNV_CHECK_EQ_INT(lnv_media_audio_feeder_create(ctx, out, st, oa.dec, NULL, &feeder), LNV_OK);
                while (spin++ < 2000u) {
                    LNV_CHECK_EQ_INT(lnv_audio_output_render_offline(out, scratch, 512u), LNV_OK);
                    LNV_CHECK_EQ_INT(lnv_media_audio_feeder_stats(feeder, &fstats), LNV_OK);
                    if (fstats.total_frames_pushed >= 4096u) break;
                    lnv_sleep_ns(1000000ULL);
                }
                LNV_CHECK(fstats.total_frames_pushed >= 4096u);
                LNV_CHECK_EQ_INT(fstats.last_decode_error, LNV_OK);
                pushed_before_seek = fstats.total_frames_pushed;

                /* Async seek on feeder thread, then verify decoding continues cleanly. */
                LNV_CHECK_EQ_INT(lnv_media_audio_feeder_seek(feeder, 16384u, LNV_MEDIA_SEEK_EXACT, NULL), LNV_OK);
                spin = 0u;
                while (spin++ < 2000u) {
                    LNV_CHECK_EQ_INT(lnv_audio_output_render_offline(out, scratch, 512u), LNV_OK);
                    LNV_CHECK_EQ_INT(lnv_media_audio_feeder_stats(feeder, &fstats), LNV_OK);
                    if (!fstats.seek_pending && fstats.total_frames_pushed > pushed_before_seek) break;
                    lnv_sleep_ns(1000000ULL);
                }
                LNV_CHECK(!fstats.seek_pending);
                LNV_CHECK(fstats.total_frames_pushed > pushed_before_seek);
                LNV_CHECK_EQ_INT(fstats.last_decode_error, LNV_OK);

                lnv_media_audio_feeder_destroy(feeder);
                lnv_audio_stream_destroy(out, st);
                lnv_audio_output_close(out);
                lnv_audio_engine_destroy(eng);

                /* Thread 3: destroy MF decoder (pass 0: STA thread; pass 1: uninitialized thread). */
                memset(&da, 0, sizeof(da));
                da.dec = oa.dec;
                da.pre_init_sta = (pass == 0);
                LNV_CHECK_EQ_INT(lnv_thread_create(lnv_context_allocator(ctx), win_mf_destroy_thread_fn_, &da,
                                                   "win-mf-destroy", &th_destroy), LNV_OK);
                lnv_thread_join(th_destroy);
                LNV_CHECK(da.ok);

                lnv_media_source_destroy(oa.src);
            }

            free(adts);
        } else {
            printf("  [media.platform] Windows MF AAC MFT unavailable on this host: skipping cross-thread AAC test\n");
        }
    }
#  endif
#endif

    lnv_context_destroy(ctx);
}

#if defined(LNV_TEST_MEDIA_DAV1D)
static void test_media_dav1d_smoke(void)
{
    Dav1dSettings settings;
    Dav1dContext *dec = NULL;
    const char *ver = dav1d_version();
    LNV_CHECK(ver != NULL);
    LNV_CHECK(strncmp(ver, "1.5.5", 5u) == 0);

    /* ADR-0008 OQ-1: cap n_threads <= 4 and fix max_frame_delay = 1. */
    dav1d_default_settings(&settings);
    settings.n_threads = 2;
    settings.max_frame_delay = 1;
    LNV_CHECK_EQ_INT(dav1d_open(&dec, &settings), 0);
    LNV_CHECK(dec != NULL);
    dav1d_flush(dec);
    dav1d_close(&dec);
    LNV_CHECK(dec == NULL);
}
#endif

static void test_media_locale_numeric_replaygain(void)
{
    static const char *const k_cands[] = {
#if defined(_WIN32)
        "de-DE", "de_DE.UTF-8", "German_Germany.1252", "fr-FR"
#else
        "de_DE.UTF-8", "de_DE.utf8", "de_DE", "fr_FR.UTF-8"
#endif
    };
    char saved[256];
    const char *orig = setlocale(LC_ALL, NULL);
    bool active = false;
    size_t i;
    if (orig == NULL || strlen(orig) >= sizeof(saved)) {
        fprintf(stdout, "[SKIP] media.metadata.locale_numeric_replaygain: failed to snapshot current locale\n");
        return;
    }
    memcpy(saved, orig, strlen(orig) + 1u);
    for (i = 0u; i < sizeof(k_cands) / sizeof(k_cands[0]); i++) {
        if (setlocale(LC_ALL, k_cands[i]) != NULL) {
            const struct lconv *lc = localeconv();
            if (lc != NULL && lc->decimal_point != NULL && lc->decimal_point[0] == ',') {
                active = true;
                break;
            }
        }
    }
    if (!active) {
        (void)setlocale(LC_ALL, saved);
        fprintf(stdout, "[SKIP] media.metadata.locale_numeric_replaygain: no comma-decimal locale installed\n");
        return;
    }

    {
        LnvContext *ctx = NULL;
        LnvContextDesc cdesc;
        uint8_t *wav = NULL;
        size_t wav_sz = 0u;
        uint8_t body[256];
        uint8_t p[128];
        size_t bpos = 0u;
        memset(&cdesc, 0, sizeof(cdesc));
        cdesc.size = (uint32_t)sizeof(cdesc);
        if (lnv_context_create(&cdesc, &ctx) == LNV_OK && ctx != NULL) {
            int16_t pcm[128];
            memset(pcm, 0, sizeof(pcm));
            wav = tmed_make_wav_s16_(48000u, 2u, 64u, pcm, &wav_sz);
            if (wav != NULL) {
                p[0] = 3u;
                memcpy(p + 1, "REPLAYGAIN_TRACK_GAIN", 22);
                memcpy(p + 23, "-6.25 dB", 8);
                bpos += tmed_append_id3v23_frame_(body + bpos, "TXXX", p, 31u);
                p[0] = 3u;
                memcpy(p + 1, "REPLAYGAIN_TRACK_PEAK", 22);
                memcpy(p + 23, "0.985", 5);
                bpos += tmed_append_id3v23_frame_(body + bpos, "TXXX", p, 28u);
                {
                    size_t tot = 10u + bpos + wav_sz;
                    uint8_t *doc = (uint8_t *)malloc(tot);
                    if (doc != NULL) {
                        LnvMediaSource *src = NULL;
                        LnvMediaMetadata *meta = NULL;
                        LnvMediaMetadataView mv;
                        memcpy(doc, "ID3", 3);
                        doc[3] = 3u;
                        doc[4] = 0u;
                        doc[5] = 0u;
                        tmed_put_synchsafe_(doc + 6, (uint32_t)bpos);
                        memcpy(doc + 10, body, bpos);
                        memcpy(doc + 10 + bpos, wav, wav_sz);
                        if (lnv_media_source_open_memory(ctx, doc, tot, NULL, &src) == LNV_OK) {
                            if (lnv_media_source_read_metadata(src, NULL, &meta) == LNV_OK) {
                                LNV_CHECK_EQ_INT(lnv_media_metadata_view(meta, &mv), LNV_OK);
                                LNV_CHECK(mv.replay_gain.has_track_gain);
                                LNV_CHECK(fabsf(mv.replay_gain.track_gain_db - (-6.25f)) < 0.001f);
                                LNV_CHECK(mv.replay_gain.has_track_peak);
                                LNV_CHECK(fabsf(mv.replay_gain.track_peak - 0.985f) < 0.001f);
                                lnv_media_metadata_destroy(meta);
                            } else {
                                LNV_CHECK(0);
                            }
                            lnv_media_source_destroy(src);
                        } else {
                            LNV_CHECK(0);
                        }
                        free(doc);
                    }
                }
                free(wav);
            }
            lnv_context_destroy(ctx);
        }
    }

    (void)setlocale(LC_ALL, saved);
}

/* KI-066 regression: 4-byte malformed ADTS input (0xFF 0xF8 0xDF 0xFF) crashed Windows MF
 * mfmkvsrcsnk.dll via synchronous BeginRead->Invoke re-entry before MFInvokeCallback fix. */
static void test_media_platform_malformed_adts(void)
{
    static const uint8_t k_crash_4b[] = { 0xFFu, 0xF8u, 0xDFu, 0xFFu };
    static const uint8_t k_crash_37b[] = {
        0xFFu, 0x38u, 0x00u, 0x01u, 0x00u, 0x00u, 0x00u, 0xA3u, 0xFFu, 0xF9u, 0xC8u, 0x00u,
        0x00u, 0x03u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x84u,
        0x5Bu, 0xFFu, 0xFFu, 0xFFu, 0x33u, 0xF8u, 0x00u, 0x42u, 0x09u, 0xFFu, 0xFFu, 0x00u, 0x19u
    };
    const uint8_t *inputs[2] = { k_crash_4b, k_crash_37b };
    const size_t sizes[2] = { sizeof(k_crash_4b), sizeof(k_crash_37b) };
    LnvContextDesc cdesc = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    int iter, k;

    LNV_REQUIRE(lnv_context_create(&cdesc, &ctx) == LNV_OK && ctx != NULL);
    for (iter = 0; iter < 8; ++iter) {
        for (k = 0; k < 2; ++k) {
            LnvMediaSource *src = NULL;
            if (lnv_media_source_open_memory(ctx, inputs[k], sizes[k], NULL, &src) == LNV_OK && src != NULL) {
                LnvMediaAudioDecoderDesc dd;
                LnvMediaAudioDecoder *dec = NULL;
                memset(&dd, 0, sizeof(dd));
                dd.size = (uint32_t)sizeof(dd);
                if (lnv_media_audio_decoder_create(src, &dd, &dec) == LNV_OK && dec != NULL) {
                    float pcm[64];
                    uint32_t got = 0u;
                    (void)lnv_media_audio_decoder_read_frames(dec, pcm, 32u, &got);
                    lnv_media_audio_decoder_destroy(dec);
                }
                lnv_media_source_destroy(src);
            }
        }
    }
    lnv_context_destroy(ctx);
}

/* ==== T5-QA-01 regression tests ============================================================== */

typedef struct QaTrackCtx_ {
    LnvTrackingAllocator tracker;
    LnvContext *ctx;
} QaTrackCtx_;

static void qa_track_ctx_init_(QaTrackCtx_ *t)
{
    LnvContextDesc d = lnv_context_desc_default();
    memset(t, 0, sizeof(*t));
    lnv_tracking_allocator_init(&t->tracker, lnv_default_allocator());
    d.allocator = &t->tracker.iface;
    LNV_CHECK_EQ_INT(lnv_context_create(&d, &t->ctx), LNV_OK);
}

static void qa_track_ctx_destroy_(QaTrackCtx_ *t)
{
    LnvAllocStats st;
    lnv_context_destroy(t->ctx);
    lnv_tracking_allocator_stats(&t->tracker, &st);
    LNV_CHECK_EQ_INT(st.live_bytes, 0u);
    lnv_tracking_allocator_destroy(&t->tracker);
}

typedef struct QaFwdReader_ {
    const uint8_t *data;
    size_t size;
    size_t pos;
} QaFwdReader_;

static int64_t qa_fwd_read_(void *user, void *out_buf, size_t bytes)
{
    QaFwdReader_ *r = (QaFwdReader_ *)user;
    size_t avail = r->size - r->pos;
    size_t take = bytes < avail ? bytes : avail;
    memcpy(out_buf, r->data + r->pos, take);
    r->pos += take;
    return (int64_t)take;
}

/* [12#4] A forward-only source buffers up to 64 KiB of prefix; destroying it must free the buffer
   with the size it was allocated with (the tracking allocator panics on a size mismatch). */
static void test_media_qa_unseekable_prefix_free_size(void)
{
    QaTrackCtx_ t;
    QaFwdReader_ fr;
    LnvMediaReader mr;
    LnvMediaSource *src = NULL;
    int32_t pcm[64];
    size_t fsz = 0u;
    uint8_t *flac;

    memset(pcm, 0, sizeof(pcm));
    flac = tmed_make_flac_mono_(16u, 64u, pcm, NULL, 0u, &fsz);
    qa_track_ctx_init_(&t);
    memset(&fr, 0, sizeof(fr));
    fr.data = flac;
    fr.size = fsz;
    memset(&mr, 0, sizeof(mr));
    mr.size = (uint32_t)sizeof(mr);
    mr.read = qa_fwd_read_; /* no seek: forward stream */
    mr.user = &fr;
    LNV_CHECK_EQ_INT(lnv_media_source_open_reader(t.ctx, &mr, NULL, &src), LNV_OK);
    lnv_media_source_destroy(src);
    qa_track_ctx_destroy_(&t);
    free(flac);
}

#ifndef LNV_MEDIA_FIXTURES_DIR
#  define LNV_MEDIA_FIXTURES_DIR "tests/media/fixtures"
#endif

/* [KI-2050] A file whose path is longer than the 260 characters that Windows takes without help. */
static void test_media_long_path(void)
{
    LnvContext *ctx = tmed_ctx_create_();
    LnvMediaSource *src = NULL;
    FilesFolder f;
    static const int16_t pcm[2u * 64u] = {0};
    size_t size = 0u;
    uint8_t *wav = tmed_make_wav_s16_(48000u, 2u, 64u, pcm, &size);
    char path[900];
    LNV_REQUIRE(files_folder_begin(&f, "media"));
    LNV_REQUIRE(files_make_long(f.path, 335u, path, sizeof(path) - 20u));
    (void)snprintf(path + strlen(path), 20u, "/none.wav");
    LNV_CHECK_EQ_INT(lnv_media_source_open_fs(ctx, NULL, path, NULL, &src), LNV_ERR_NOT_FOUND);
    (void)snprintf(strrchr(path, '/'), 20u, "/a.wav");
    LNV_CHECK(files_write(path, wav, size));
    LNV_CHECK_OK(lnv_media_source_open_fs(ctx, NULL, path, NULL, &src));
    lnv_media_source_destroy(src);
    files_folder_end(&f);
    free(wav);
    lnv_context_destroy(ctx);
}

/* [12#1] Chained Ogg Vorbis whose second logical stream has fewer channels (2 -> 1): the decoder's
   output layout is fixed by the first stream, so it must stop with INVALID_DATA at the new stream
   instead of reading channel pointers the new stream does not have (heap out-of-bounds read). */
static void test_media_qa_chained_vorbis_channel_change(void)
{
    LnvContext *ctx = tmed_ctx_create_();
    LnvMediaSource *src = NULL;
    LnvMediaAudioDecoder *dec = NULL;
    LnvMediaAudioDecoderDesc dd;
    LnvAudioSpec spec;
    char path[512];
    LnvResult r;
    float pcm[1024 * 2];
    uint64_t total = 0u;
    uint32_t i;

    snprintf(path, sizeof(path), "%s/%s", LNV_MEDIA_FIXTURES_DIR, "ogg_vorbis_chained_2ch_then_1ch.ogg");
    r = lnv_media_source_open_fs(ctx, NULL, path, NULL, &src);
    if (r == LNV_ERR_UNSUPPORTED) { /* LNV_MEDIA_CODEC_VORBIS=OFF */
        lnv_context_destroy(ctx);
        return;
    }
    LNV_CHECK_EQ_INT(r, LNV_OK);
    memset(&dd, 0, sizeof(dd));
    dd.size = (uint32_t)sizeof(dd);
    dd.output_format = LNV_AUDIO_FMT_F32;
    LNV_CHECK_EQ_INT(lnv_media_audio_decoder_create(src, &dd, &dec), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_media_audio_decoder_spec(dec, &spec), LNV_OK);
    LNV_CHECK_EQ_INT(spec.channels, 2u);
    r = LNV_OK;
    for (i = 0u; i < 64u; ++i) {
        uint32_t got = 0u;
        r = lnv_media_audio_decoder_read_frames(dec, pcm, 1024u, &got);
        if (r != LNV_OK || got == 0u) break;
        total += got;
    }
    LNV_CHECK_EQ_INT(r, LNV_ERR_INVALID_DATA);
    LNV_CHECK_EQ_INT(total, 24000u); /* all of the first (stereo) stream: 0.5 s at 48 kHz */
    lnv_media_audio_decoder_destroy(dec);
    lnv_media_source_destroy(src);
    lnv_context_destroy(ctx);
}

/* [KI-138] Forward-only WAV stream must open and decode (dr_wav uses forward SEEK_SET). */
static void test_media_qa_unseekable_wav_forward_seek(void)
{
    QaTrackCtx_ t;
    QaFwdReader_ fr;
    LnvMediaReader mr;
    LnvMediaSource *src = NULL;
    LnvMediaAudioDecoder *dec = NULL;
    LnvMediaAudioDecoderDesc dd;
    int16_t pcm_in[256];
    float pcm_out[256];
    uint8_t *wav;
    size_t wsz = 0u;
    uint32_t got = 0u, total = 0u, i;

    for (i = 0u; i < 256u; ++i) pcm_in[i] = (int16_t)(i * 64u);
    wav = tmed_make_wav_s16_(48000u, 2u, 128u, pcm_in, &wsz);
    LNV_REQUIRE(wav != NULL);
    qa_track_ctx_init_(&t);
    memset(&fr, 0, sizeof(fr));
    fr.data = wav;
    fr.size = wsz;
    memset(&mr, 0, sizeof(mr));
    mr.size = (uint32_t)sizeof(mr);
    mr.read = qa_fwd_read_; /* seek == NULL: forward-only */
    mr.user = &fr;

    LNV_REQUIRE(lnv_media_source_open_reader(t.ctx, &mr, NULL, &src) == LNV_OK);
    memset(&dd, 0, sizeof(dd));
    dd.size = (uint32_t)sizeof(dd);
    dd.output_format = LNV_AUDIO_FMT_F32;
    LNV_REQUIRE(lnv_media_audio_decoder_create(src, &dd, &dec) == LNV_OK);
    while (lnv_media_audio_decoder_read_frames(dec, pcm_out, 64u, &got) == LNV_OK && got > 0u) {
        total += got;
    }
    LNV_CHECK_EQ_INT(total, 128u);

    lnv_media_audio_decoder_destroy(dec);
    lnv_media_source_destroy(src);
    qa_track_ctx_destroy_(&t);
    free(wav);
}

/* [12#9 / KI-133] Short versioned descriptors (size == sizeof(uint32_t)) must not OOB-read desc->limits. */
static void test_media_qa_short_desc_no_oob_read(void)
{
    LnvContext *ctx = tmed_ctx_create_();
    int16_t pcm[64];
    size_t wsz = 0u;
    uint8_t *wav;
    uint32_t *small_sdesc;
    uint32_t *small_mdesc;
    LnvMediaSource *src = NULL;
    LnvMediaMetadata *meta = NULL;
    QaFwdReader_ fr;
    LnvMediaReader mr;

    memset(pcm, 0, sizeof(pcm));
    wav = tmed_make_wav_s16_(48000u, 2u, 32u, pcm, &wsz);
    LNV_REQUIRE(wav != NULL);
    /* Exact 4-byte heap allocations trigger ASan heap-buffer-overflow if limits/copy_memory are read OOB. */
    small_sdesc = (uint32_t *)malloc(sizeof(uint32_t));
    small_mdesc = (uint32_t *)malloc(sizeof(uint32_t));
    LNV_REQUIRE(small_sdesc != NULL && small_mdesc != NULL);
    *small_sdesc = (uint32_t)sizeof(uint32_t);
    *small_mdesc = (uint32_t)sizeof(uint32_t);

    LNV_REQUIRE(lnv_media_source_open_memory(ctx, wav, wsz, (const LnvMediaSourceDesc *)small_sdesc, &src) == LNV_OK);
    LNV_REQUIRE(lnv_media_source_read_metadata(src, (const LnvMediaMetaReadDesc *)small_mdesc, &meta) == LNV_OK);
    lnv_media_metadata_destroy(meta);
    lnv_media_source_destroy(src);
    src = NULL;

    memset(&fr, 0, sizeof(fr));
    fr.data = wav;
    fr.size = wsz;
    memset(&mr, 0, sizeof(mr));
    mr.size = (uint32_t)sizeof(mr);
    mr.read = qa_fwd_read_;
    mr.user = &fr;
    LNV_CHECK_EQ_INT(lnv_media_source_open_reader(ctx, &mr, (const LnvMediaSourceDesc *)small_sdesc, &src), LNV_OK);
    if (src != NULL) lnv_media_source_destroy(src);

    free(small_sdesc);
    free(small_mdesc);
    free(wav);
    lnv_context_destroy(ctx);
}

typedef struct QaFlacPadReader_ {
    const uint8_t *head;
    size_t         head_len;
    size_t         pos;
    size_t         total_read;
    uint32_t       pad_blocks_left;
    uint32_t       pad_block_len;
    uint32_t       cur_pad_rem;
    bool           sent_header;
} QaFlacPadReader_;

static int64_t qa_flac_pad_read_(void *user, void *out_buf, size_t max_bytes)
{
    QaFlacPadReader_ *r = (QaFlacPadReader_ *)user;
    uint8_t *dst = (uint8_t *)out_buf;
    size_t done = 0u;
    while (done < max_bytes) {
        if (r->pos < r->head_len) {
            size_t take = r->head_len - r->pos;
            if (take > max_bytes - done) take = max_bytes - done;
            memcpy(dst + done, r->head + r->pos, take);
            r->pos += take;
            done += take;
        } else if (r->cur_pad_rem > 0u) {
            size_t take = r->cur_pad_rem;
            if (take > max_bytes - done) take = max_bytes - done;
            memset(dst + done, 0, take);
            r->cur_pad_rem -= (uint32_t)take;
            done += take;
        } else if (r->pad_blocks_left > 0u) {
            uint8_t bh[4];
            uint32_t len = r->pad_block_len;
            r->pad_blocks_left--;
            bh[0] = (r->pad_blocks_left == 0u ? 0x81u : 0x01u); /* PADDING block */
            bh[1] = (uint8_t)((len >> 16) & 0xFFu);
            bh[2] = (uint8_t)((len >> 8) & 0xFFu);
            bh[3] = (uint8_t)(len & 0xFFu);
            if (max_bytes - done < 4u) break;
            memcpy(dst + done, bh, 4u);
            done += 4u;
            r->cur_pad_rem = len;
        } else {
            break;
        }
    }
    r->total_read += done;
    return (int64_t)done;
}

/* [12#11, 12#12 / KI-135] UTF-8 metadata budget must be checked BEFORE arena allocation, and
   unseekable FLAC PADDING skip must enforce max_nonseek_meta_bytes. */
static void test_media_qa_text_budget_and_nonseek_flac_skip(void)
{
    /* Part A (12#11): 40 x 1024-byte COMMENT tags (~41 KiB < 4 KiB + 64 KiB block cap) with
       max_text_total_bytes = 4096 must check budget BEFORE arena allocation (stay <= 16 KiB). */
    {
        QaTrackCtx_ t;
        int32_t pcm[64];
        uint32_t ntags = 40u, i;
        size_t vc_cap = 20u + (size_t)ntags * (4u + 8u + 1024u);
        uint8_t *vc = (uint8_t *)malloc(vc_cap);
        size_t vc_pos = 4u; /* reserve 4-byte FLAC VORBIS_COMMENT block header */
        size_t vc_body_len;
        uint8_t *flac = NULL;
        size_t fsz = 0u;
        LnvMediaSource *src = NULL;
        LnvMediaMetadata *meta = NULL;
        LnvMediaMetaReadDesc md;
        LnvMediaMetadataView mv;
        LnvAllocStats st_before, st_after;

        LNV_REQUIRE(vc != NULL);
        memset(pcm, 0, sizeof(pcm));
        /* Vendor string len = 0 */
        vc[vc_pos++] = 0; vc[vc_pos++] = 0; vc[vc_pos++] = 0; vc[vc_pos++] = 0;
        /* Comment list count = ntags (LE) */
        vc[vc_pos++] = (uint8_t)(ntags & 0xFFu);
        vc[vc_pos++] = (uint8_t)((ntags >> 8) & 0xFFu);
        vc[vc_pos++] = 0; vc[vc_pos++] = 0;
        for (i = 0u; i < ntags; ++i) {
            uint32_t elen = 8u + 1024u;
            vc[vc_pos++] = (uint8_t)(elen & 0xFFu);
            vc[vc_pos++] = (uint8_t)((elen >> 8) & 0xFFu);
            vc[vc_pos++] = 0; vc[vc_pos++] = 0;
            memcpy(vc + vc_pos, "COMMENT=", 8u);
            vc_pos += 8u;
            memset(vc + vc_pos, 'A', 1024u);
            vc_pos += 1024u;
        }
        vc_body_len = vc_pos - 4u;
        vc[0] = 0x84u; /* is_last = 1, type = 4 (VORBIS_COMMENT) */
        vc[1] = (uint8_t)((vc_body_len >> 16) & 0xFFu);
        vc[2] = (uint8_t)((vc_body_len >> 8) & 0xFFu);
        vc[3] = (uint8_t)(vc_body_len & 0xFFu);
        flac = tmed_make_flac_mono_(16u, 64u, pcm, vc, vc_pos, &fsz);
        LNV_REQUIRE(flac != NULL);

        qa_track_ctx_init_(&t);
        LNV_REQUIRE(lnv_media_source_open_memory(t.ctx, flac, fsz, NULL, &src) == LNV_OK);
        lnv_tracking_allocator_stats(&t.tracker, &st_before);

        memset(&md, 0, sizeof(md));
        md.size = (uint32_t)sizeof(md);
        md.limits.size = (uint32_t)sizeof(md.limits);
        md.limits.max_text_total_bytes = 4096u;
        LNV_REQUIRE(lnv_media_source_read_metadata(src, &md, &meta) == LNV_OK);
        lnv_tracking_allocator_stats(&t.tracker, &st_after);
        LNV_CHECK_EQ_INT(lnv_media_metadata_view(meta, &mv), LNV_OK);
        LNV_CHECK((mv.truncated_flags & LNV_MEDIA_TRUNC_TEXT_TOTAL) != 0u);
        /* Arena must stay bounded near 4 KiB (not grow to ~41 KiB for skipped values). */
        LNV_CHECK(st_after.live_bytes - st_before.live_bytes <= 16384u);

        lnv_media_metadata_destroy(meta);
        lnv_media_source_destroy(src);
        qa_track_ctx_destroy_(&t);
        free(flac);
        free(vc);
    }

    /* Part B (12#12): Unseekable FLAC with large PADDING blocks must stop at max_nonseek_meta_bytes. */
    {
        LnvContext *ctx = tmed_ctx_create_();
        int32_t pcm[64];
        uint8_t *base_flac;
        size_t bsz = 0u;
        QaFlacPadReader_ pr;
        LnvMediaReader mr;
        LnvMediaSource *src = NULL;
        LnvMediaMetadata *meta = NULL;
        LnvMediaMetaReadDesc md;
        LnvMediaMetadataView mv;

        size_t read_at_open;

        memset(pcm, 0, sizeof(pcm));
        base_flac = tmed_make_flac_mono_(16u, 64u, pcm, NULL, 0u, &bsz);
        LNV_REQUIRE(base_flac != NULL && bsz >= 42u);
        /* Clear is_last bit on STREAMINFO (byte 4) so parser proceeds to our PADDING block. */
        base_flac[4] &= 0x7Fu;

        memset(&pr, 0, sizeof(pr));
        pr.head = base_flac;
        pr.head_len = 42u; /* "fLaC" (4) + STREAMINFO header (4) + STREAMINFO body (34) */
        pr.pad_blocks_left = 1u;
        pr.pad_block_len = 262144u; /* 256 KiB PADDING > 128 KiB budget */

        memset(&mr, 0, sizeof(mr));
        mr.size = (uint32_t)sizeof(mr);
        mr.read = qa_flac_pad_read_;
        mr.user = &pr;

        LNV_REQUIRE(lnv_media_source_open_reader(ctx, &mr, NULL, &src) == LNV_OK);
        read_at_open = pr.total_read;
        /* Keep additional bytes available if read_metadata wrongly tries to skip past the 64 KiB prefix. */
        pr.cur_pad_rem = 512u * 1024u;
        memset(&md, 0, sizeof(md));
        md.size = (uint32_t)sizeof(md);
        md.limits.size = (uint32_t)sizeof(md.limits);
        md.limits.max_nonseek_meta_bytes = 131072u; /* 128 KiB budget */
        LNV_REQUIRE(lnv_media_source_read_metadata(src, &md, &meta) == LNV_OK);
        LNV_CHECK_EQ_INT(lnv_media_metadata_view(meta, &mv), LNV_OK);
        LNV_CHECK((mv.truncated_flags & LNV_MEDIA_TRUNC_NONSEEK_READ) != 0u);
        LNV_CHECK_EQ_U64(pr.total_read - read_at_open, 0u);

        lnv_media_metadata_destroy(meta);
        lnv_media_source_destroy(src);
        lnv_context_destroy(ctx);
        free(base_flac);
    }
}

static void qa_wr_be32_(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)(v);
}

static void qa_wr_be64_(uint8_t *p, uint64_t v)
{
    qa_wr_be32_(p, (uint32_t)(v >> 32));
    qa_wr_be32_(p + 4, (uint32_t)(v & 0xFFFFFFFFu));
}

/* [12#15 / KI-136] MP4 mdhd v1 64-bit duration * sample_rate overflow must NOT wrap to small frame count. */
static void test_media_qa_mp4_u64_mul_overflow(void)
{
    LnvContext *ctx = tmed_ctx_create_();
    LnvMediaSource *src = NULL;
    LnvResult r;
    uint8_t mp4[512];
    size_t pos = 0u, moov_off, trak_off, mdia_off, minf_off, stbl_off, stsd_off;

    memset(mp4, 0, sizeof(mp4));
    /* ftyp box (20 bytes) */
    qa_wr_be32_(mp4 + pos, 20u); memcpy(mp4 + pos + 4, "ftypisom", 8u); pos += 20u;
    /* moov */
    moov_off = pos; pos += 8u; memcpy(mp4 + moov_off + 4, "moov", 4u);
    /* trak */
    trak_off = pos; pos += 8u; memcpy(mp4 + trak_off + 4, "trak", 4u);
    /* mdia */
    mdia_off = pos; pos += 8u; memcpy(mp4 + mdia_off + 4, "mdia", 4u);
    /* mdhd v1 (44 bytes): timescale = 1000, duration = 0x00015D867C3ECE2B (duration * 48000 wraps u64!) */
    qa_wr_be32_(mp4 + pos, 44u); memcpy(mp4 + pos + 4, "mdhd", 4u);
    mp4[pos + 8] = 1u; /* version 1 */
    qa_wr_be32_(mp4 + pos + 28, 1000u); /* timescale */
    qa_wr_be64_(mp4 + pos + 32, 0x00015D867C3ECE2BULL); /* duration */
    pos += 44u;
    /* minf -> stbl -> stsd -> mp4a */
    minf_off = pos; pos += 8u; memcpy(mp4 + minf_off + 4, "minf", 4u);
    stbl_off = pos; pos += 8u; memcpy(mp4 + stbl_off + 4, "stbl", 4u);
    stsd_off = pos; pos += 8u; memcpy(mp4 + stsd_off + 4, "stsd", 4u);
    qa_wr_be32_(mp4 + pos, 0u); pos += 4u; /* version/flags */
    qa_wr_be32_(mp4 + pos, 1u); pos += 4u; /* entry_count */
    /* mp4a sample entry (36 bytes): channels=2 at +24, bps=16 at +26, sr=48000<<16 at +32 */
    qa_wr_be32_(mp4 + pos, 36u); memcpy(mp4 + pos + 4, "mp4a", 4u);
    mp4[pos + 24] = 0u; mp4[pos + 25] = 2u;
    mp4[pos + 26] = 0u; mp4[pos + 27] = 16u;
    qa_wr_be32_(mp4 + pos + 32, 48000u << 16);
    pos += 36u;

    /* Backpatch box sizes */
    qa_wr_be32_(mp4 + stsd_off, (uint32_t)(pos - stsd_off));
    qa_wr_be32_(mp4 + stbl_off, (uint32_t)(pos - stbl_off));
    qa_wr_be32_(mp4 + minf_off, (uint32_t)(pos - minf_off));
    qa_wr_be32_(mp4 + mdia_off, (uint32_t)(pos - mdia_off));
    qa_wr_be32_(mp4 + trak_off, (uint32_t)(pos - trak_off));
    qa_wr_be32_(mp4 + moov_off, (uint32_t)(pos - moov_off));

    r = lnv_media_source_open_memory(ctx, mp4, pos, NULL, &src);
    /* Must reject with LIMIT_EXCEEDED (never wrap to a small frame count and succeed!). */
    LNV_CHECK_EQ_INT(r, LNV_ERR_LIMIT_EXCEEDED);
    if (src != NULL) lnv_media_source_destroy(src);
    lnv_context_destroy(ctx);
}

#if defined(LNV_HAS_AUDIO)
/* [12#7, 12#20 / KI-132] Stress EOF vs seek_reset race and repeated same-target seek retries. */
static void test_media_feeder_qa_eos_seek_race(void)
{
    LnvContext *ctx = tmed_ctx_create_();
    LnvAudioEngine *eng = NULL;
    LnvAudioEngineDesc ed = lnv_audio_engine_desc_default();
    LnvAudioOutput *out = NULL;
    LnvAudioOutputDesc od = lnv_audio_output_desc_default();
    LnvMediaSource *src = NULL;
    LnvMediaAudioDecoder *dec = NULL;
    LnvAudioStreamDesc sd;
    LnvAudioStream st = { 0u };
    LnvMediaAudioFeeder *feeder = NULL;
    LnvAudioSpec spec;
    int16_t pcm[1024];
    float render_buf[1024];
    size_t wsz = 0u;
    uint8_t *wav;
    uint32_t i;

    for (i = 0u; i < 1024u; ++i) pcm[i] = 4096;
    wav = tmed_make_wav_s16_(48000u, 1u, 1024u, pcm, &wsz);
    LNV_REQUIRE(wav != NULL);

    ed.flags |= LNV_AUDIO_ENGINE_OFFLINE;
    LNV_REQUIRE(lnv_audio_engine_create(ctx, &ed, &eng) == LNV_OK);
    od.mode = LNV_AUDIO_MODE_STANDARD;
    od.spec.format = LNV_AUDIO_FMT_F32;
    od.spec.channels = 1u;
    od.spec.sample_rate = 48000u;
    LNV_REQUIRE(lnv_audio_output_open(eng, &od, &out) == LNV_OK);

    LNV_REQUIRE(lnv_media_source_open_memory(ctx, wav, wsz, NULL, &src) == LNV_OK);
    LNV_REQUIRE(lnv_media_audio_decoder_create(src, NULL, &dec) == LNV_OK);
    LNV_REQUIRE(lnv_media_audio_decoder_spec(dec, &spec) == LNV_OK);

    sd = lnv_audio_stream_desc_default();
    sd.source_spec = spec;
    sd.ring_capacity_frames = 2048u;
    LNV_REQUIRE(lnv_audio_stream_create(out, &sd, &st) == LNV_OK);
    LNV_REQUIRE(lnv_audio_stream_play(out, st) == LNV_OK);
    LNV_REQUIRE(lnv_media_audio_feeder_create(ctx, out, st, dec, NULL, &feeder) == LNV_OK);

    /* Repeatedly race EOF against same-target seeks to frame 0; playback must keep producing PCM. */
    for (i = 0u; i < 40u; ++i) {
        LNV_CHECK_EQ_INT(lnv_media_audio_feeder_seek(feeder, 0u, LNV_MEDIA_SEEK_EXACT, NULL), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_media_audio_feeder_seek(feeder, 0u, LNV_MEDIA_SEEK_EXACT, NULL), LNV_OK);
        lnv_sleep_ns(1000000ULL);
        LNV_CHECK_EQ_INT(lnv_audio_output_render_offline(out, render_buf, 256u), LNV_OK);
    }

    /* Final seek to 0 must cleanly resume audio (not killed by a stale EOS). */
    LNV_CHECK_EQ_INT(lnv_media_audio_feeder_seek(feeder, 0u, LNV_MEDIA_SEEK_EXACT, NULL), LNV_OK);
    {
        bool got_nonzero = false;
        for (i = 0u; i < 100u && !got_nonzero; ++i) {
            uint32_t k;
            lnv_sleep_ns(1000000ULL);
            LNV_CHECK_EQ_INT(lnv_audio_output_render_offline(out, render_buf, 256u), LNV_OK);
            for (k = 0u; k < 256u; ++k) {
                if (fabsf(render_buf[k]) > 0.01f) { got_nonzero = true; break; }
            }
        }
        LNV_CHECK(got_nonzero);
    }

    lnv_media_audio_feeder_destroy(feeder);
    lnv_audio_stream_destroy(out, st);
    lnv_media_audio_decoder_destroy(dec);
    lnv_media_source_destroy(src);
    lnv_audio_output_close(out);
    lnv_audio_engine_destroy(eng);
    lnv_context_destroy(ctx);
    free(wav);
}
#endif

static void qa_wr_u32be_(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)((v >> 24) & 0xFFu);
    p[1] = (uint8_t)((v >> 16) & 0xFFu);
    p[2] = (uint8_t)((v >> 8) & 0xFFu);
    p[3] = (uint8_t)(v & 0xFFu);
}

static size_t qa_mp4_box_(uint8_t *dst, const void *tag4, const uint8_t *payload, size_t pay_len)
{
    qa_wr_u32be_(dst, (uint32_t)(8u + pay_len));
    memcpy(dst + 4, tag4, 4u);
    if (pay_len > 0u && payload != NULL) memcpy(dst + 8, payload, pay_len);
    return 8u + pay_len;
}

/* An MP4 file with one H.264 track of 16 x 16 and `items` in its `ilst`. A system without decoders can open it, too. */
enum { QA_VIDEO_MP4_MAX = 1200, QA_VIDEO_MP4_ITEMS_MAX = 256 };
static size_t qa_make_video_mp4_(uint8_t mp4[QA_VIDEO_MP4_MAX], const uint8_t *items, size_t items_size)
{
    uint8_t avcc_pay[4] = { 0x01u, 0x64u, 0x00u, 0x1Fu };
    uint8_t avcc_box[12];
    uint8_t avc1_pay[78 + 12];
    uint8_t avc1_box[8 + 78 + 12];
    uint8_t stsd_pay[8 + sizeof(avc1_box)];
    uint8_t stsd_box[8 + sizeof(stsd_pay)];
    uint8_t stts_pay[16] = { 0,0,0,0, 0,0,0,1, 0,0,0,1, 0,0,0,100 };
    uint8_t stsc_pay[20] = { 0,0,0,0, 0,0,0,1, 0,0,0,1, 0,0,0,1, 0,0,0,1 };
    uint8_t stsz_pay[12] = { 0,0,0,0, 0,0,0,4, 0,0,0,1 };
    uint8_t stco_pay[12] = { 0,0,0,0, 0,0,0,1, 0,0,0,0 }; /* offset 0, size 4 (inside ftyp) */
    uint8_t stbl_pay[512];
    uint8_t stbl_box[520];
    uint8_t minf_box[528];
    uint8_t hdlr_pay[16];
    uint8_t mdia_pay[600];
    uint8_t mdia_box[608];
    uint8_t trak_box[616];
    uint8_t ilst_box[8 + QA_VIDEO_MP4_ITEMS_MAX];
    uint8_t meta_pay[4 + sizeof(ilst_box)];
    uint8_t meta_box[8 + sizeof(meta_pay)];
    uint8_t moov_pay[1024];
    size_t n = 0u, m = 0u, p = 0u;

    LNV_CHECK(items_size <= QA_VIDEO_MP4_ITEMS_MAX);
    if (items_size > QA_VIDEO_MP4_ITEMS_MAX) return 0u;
    qa_mp4_box_(avcc_box, "avcC", avcc_pay, sizeof(avcc_pay));
    memset(avc1_pay, 0, sizeof(avc1_pay));
    avc1_pay[24] = 0u; avc1_pay[25] = 16u; /* width = 16 */
    avc1_pay[26] = 0u; avc1_pay[27] = 16u; /* height = 16 */
    memcpy(avc1_pay + 78, avcc_box, sizeof(avcc_box));
    qa_mp4_box_(avc1_box, "avc1", avc1_pay, sizeof(avc1_pay));
    memset(stsd_pay, 0, 8u);
    stsd_pay[7] = 1u; /* entry_count = 1 */
    memcpy(stsd_pay + 8, avc1_box, sizeof(avc1_box));
    qa_mp4_box_(stsd_box, "stsd", stsd_pay, sizeof(stsd_pay));

    n = 0u;
    memcpy(stbl_pay + n, stsd_box, sizeof(stsd_box)); n += sizeof(stsd_box);
    n += qa_mp4_box_(stbl_pay + n, "stts", stts_pay, sizeof(stts_pay));
    n += qa_mp4_box_(stbl_pay + n, "stsc", stsc_pay, sizeof(stsc_pay));
    n += qa_mp4_box_(stbl_pay + n, "stsz", stsz_pay, sizeof(stsz_pay));
    n += qa_mp4_box_(stbl_pay + n, "stco", stco_pay, sizeof(stco_pay));
    n = qa_mp4_box_(stbl_box, "stbl", stbl_pay, n);
    n = qa_mp4_box_(minf_box, "minf", stbl_box, n);

    memset(hdlr_pay, 0, sizeof(hdlr_pay));
    memcpy(hdlr_pay + 8, "vide", 4u);
    m = 0u;
    m += qa_mp4_box_(mdia_pay + m, "hdlr", hdlr_pay, sizeof(hdlr_pay));
    memcpy(mdia_pay + m, minf_box, n); m += n;
    m = qa_mp4_box_(mdia_box, "mdia", mdia_pay, m);
    m = qa_mp4_box_(trak_box, "trak", mdia_box, m);

    n = qa_mp4_box_(ilst_box, "ilst", items, items_size);
    memset(meta_pay, 0, 4u);
    memcpy(meta_pay + 4, ilst_box, n);
    n = qa_mp4_box_(meta_box, "meta", meta_pay, 4u + n);
    memcpy(moov_pay, trak_box, m);
    m += qa_mp4_box_(moov_pay + m, "udta", meta_box, n);

    p += qa_mp4_box_(mp4 + p, "ftyp", (const uint8_t *)"isom\0\0\0\0", 8u);
    p += qa_mp4_box_(mp4 + p, "moov", moov_pay, m);
    return p;
}

/* [12#14 / KI-142, 12#19] ADTS AAC header probe must report real sample rate & channels
   (48 kHz mono instead of hardcoded 44.1 kHz stereo), and video-only MP4 must still parse
   container metadata (udta/meta/ilst). */
static void test_media_qa_adts_probe_and_video_only_mp4_meta(void)
{
    LnvContext *ctx = tmed_ctx_create_();

    /* 1. ADTS AAC: 2 minimal 7-byte frames, MPEG-4, AAC-LC (profile=1), sr_idx=3 (48000 Hz), ch=1. */
    {
        uint8_t adts[14];
        LnvMediaCodecCaps caps[8];
        uint32_t cnt = 0u, ci;
        bool aac_supported = false;
        LnvMediaSource *src = NULL;
        LnvMediaAudioTrackInfo ti;
        LnvResult open_r;
        /* Byte 0: 0xFF
           Byte 1: 0xF1 (sync 0xF, ID=0 MPEG-4, layer=00, protection_absent=1)
           Byte 2: (profile=1 << 6) | (sr_idx=3 << 2) | (priv=0 << 1) | (ch>>2) = 0x4C
           Byte 3: ((ch & 3) << 6) | (frame_len=7 >> 11) = 0x40
           Byte 4: (frame_len=7 >> 3) & 0xFF = 0x00
           Byte 5: ((frame_len=7 & 7) << 5) | 0x1F = 0xFF
           Byte 6: 0xFC */
        static const uint8_t k_frame[7] = { 0xFFu, 0xF1u, 0x4Cu, 0x40u, 0x00u, 0xFFu, 0xFCu };
        memcpy(adts, k_frame, 7u);
        memcpy(adts + 7, k_frame, 7u);

        memset(caps, 0, sizeof(caps));
        LNV_CHECK_EQ_INT(lnv_media_audio_caps(ctx, caps, 8u, &cnt), LNV_OK);
        for (ci = 0u; ci < cnt; ++ci) {
            if (caps[ci].codec == LNV_MEDIA_CODEC_AAC && caps[ci].supported) {
                aac_supported = true;
            }
        }

        open_r = lnv_media_source_open_memory(ctx, adts, sizeof(adts), NULL, &src);
        if (aac_supported) {
            LNV_REQUIRE(open_r == LNV_OK);
            memset(&ti, 0, sizeof(ti));
            LNV_CHECK_EQ_INT(lnv_media_source_audio_track_info(src, 0u, &ti), LNV_OK);
            LNV_CHECK_EQ_INT(ti.codec, LNV_MEDIA_CODEC_AAC);
            LNV_CHECK_EQ_INT(ti.native_spec.sample_rate, 48000u);
            LNV_CHECK_EQ_INT(ti.native_spec.channels, 1u);
            lnv_media_source_destroy(src);
        } else {
            LNV_CHECK_EQ_INT(open_r, LNV_ERR_UNSUPPORTED);
            LNV_CHECK(src == NULL);
            printf("  [media.decode] platform AAC unsupported on this host: verified LNV_ERR_UNSUPPORTED and skipped ADTS probe\n");
        }
    }

    /* 2. Video-only MP4 with H.264 avcC + udta/meta/ilst ©nam title. */
    {
        uint8_t data_pay[8 + 14];
        uint8_t data_box[8 + sizeof(data_pay)];
        uint8_t nam_box[8 + sizeof(data_box)];
        uint8_t mp4[QA_VIDEO_MP4_MAX];
        size_t p;
        LnvMediaSource *src = NULL;
        LnvMediaMetadata *meta = NULL;
        LnvMediaMetadataView mv;
        LnvMediaVideoTrackInfo vti;

        memset(data_pay, 0, 8u);
        data_pay[3] = 1u; /* UTF-8 */
        memcpy(data_pay + 8, "PureVideoTitle", 14u);
        qa_mp4_box_(data_box, "data", data_pay, sizeof(data_pay));
        {
            const uint8_t nam_tag[4] = { 0xA9u, (uint8_t)'n', (uint8_t)'a', (uint8_t)'m' };
            qa_mp4_box_(nam_box, nam_tag, data_box, sizeof(data_box));
        }
        p = qa_make_video_mp4_(mp4, nam_box, sizeof(nam_box));

        LNV_REQUIRE(lnv_media_source_open_memory(ctx, mp4, p, NULL, &src) == LNV_OK);
        LNV_CHECK_EQ_INT(lnv_media_source_video_track_count(src), 1u);
        memset(&vti, 0, sizeof(vti));
        LNV_CHECK_EQ_INT(lnv_media_source_video_track_info(src, 0u, &vti), LNV_OK);
        LNV_CHECK_EQ_INT(vti.codec, LNV_MEDIA_CODEC_H264);
        LNV_REQUIRE(lnv_media_source_read_metadata(src, NULL, &meta) == LNV_OK);
        LNV_REQUIRE(lnv_media_metadata_view(meta, &mv) == LNV_OK);
        LNV_CHECK_EQ_INT(mv.source_format, LNV_MEDIA_META_MP4);
        LNV_CHECK(mv.title.utf8 != NULL && mv.title.utf8_size == 14u &&
                  memcmp(mv.title.utf8, "PureVideoTitle", 14u) == 0);
        lnv_media_metadata_destroy(meta);
        lnv_media_source_destroy(src);
    }

    lnv_context_destroy(ctx);
}

/* ==== T5-OPUS-A regression tests ============================================================= */

typedef struct OaDecoded_ {
    float   *pcm;    /* interleaved, free() */
    uint64_t frames;
    LnvResult end;   /* LNV_OK = clean end of stream */
} OaDecoded_;

/* Read an F32 decoder to its end or first error. */
static OaDecoded_ oa_decode_f32_(LnvMediaAudioDecoder *dec, uint32_t ch)
{
    OaDecoded_ d = { NULL, 0u, LNV_OK };
    size_t cap = 0u;
    for (;;) {
        uint32_t got = 0u;
        if (d.frames + 4096u > cap) {
            float *nb;
            cap = cap * 2u + 65536u;
            nb = (float *)realloc(d.pcm, cap * (size_t)ch * sizeof(float));
            LNV_CHECK(nb != NULL);
            d.pcm = nb;
        }
        d.end = lnv_media_audio_decoder_read_frames(dec, d.pcm + (size_t)d.frames * ch, 4096u, &got);
        if (d.end != LNV_OK || got == 0u) return d;
        d.frames += got;
    }
}

static double oa_rms_(const float *pcm, uint32_t ch, uint64_t first, uint64_t frames)
{
    double e = 0.0;
    uint64_t i;
    for (i = 0u; i < frames * ch; i++) {
        double v = (double)pcm[(size_t)(first * ch + i)];
        e += v * v;
    }
    return sqrt(e / (double)(frames * ch));
}

#if defined(LNV_TEST_MEDIA_OGG) && defined(LNV_TEST_MEDIA_OPUS)

/* Repeat the audio pages of the first link of an Ogg Vorbis file, with granule positions that go on. */
static uint8_t *oa_repeat_ogg_vorbis_(const uint8_t *in, size_t in_size, uint32_t serial, uint32_t repeats,
                                      int64_t link_frames, size_t *out_size)
{
    DynBuf_ db = { NULL, 0u, 0u };
    uint32_t rep;
    uint32_t page_no = 0u;
    for (rep = 0u; rep < repeats; rep++) {
        ogg_sync_state oy;
        ogg_page og;
        char *b;
        ogg_sync_init(&oy);
        b = ogg_sync_buffer(&oy, (long)in_size);
        LNV_CHECK(b != NULL);
        memcpy(b, in, in_size);
        ogg_sync_wrote(&oy, (long)in_size);
        while (ogg_sync_pageout(&oy, &og) == 1) {
            int64_t gran = (int64_t)ogg_page_granulepos(&og);
            if ((uint32_t)ogg_page_serialno(&og) != serial) break;
            if (gran <= 0 && rep > 0u) continue; /* headers only once */
            if (gran > 0) gran += (int64_t)rep * link_frames;
            tmed_put_u64le_(og.header + 6, (uint64_t)gran);
            tmed_put_u32le_(og.header + 18, page_no++);
            if (rep + 1u < repeats) og.header[5] = (uint8_t)(og.header[5] & ~4u); /* end of stream */
            ogg_page_checksum_set(&og);
            db_append_(&db, og.header, (size_t)og.header_len);
            db_append_(&db, og.body, (size_t)og.body_len);
        }
        ogg_sync_clear(&oy);
    }
    *out_size = db.len;
    return db.data;
}

/* The end of an Ogg file is looked up in its last 64 KiB. In a longer file that window starts inside a
   page, which must not hide the pages after it: every song would lose its duration. */
static void test_media_long_ogg_duration(void)
{
    LnvContext *ctx = tmed_ctx_create_();
    const uint32_t packets = 1000u; /* 20 s */
    const uint64_t expect = (uint64_t)packets * 960u - 100u - 312u;
    size_t sz = 0u, tail_sz = 0u;
    uint8_t *opus = tmed_make_ogg_opus_(0x2001u, 312u, 0, packets, 100u, NULL, &sz);
    LnvMediaSource *src = NULL;
    LnvMediaAudioDecoder *dec = NULL;
    LnvMediaAudioTrackInfo ti;
    OaDecoded_ d;
    uint64_t act = 0u;

    LNV_CHECK(sz > 2u * 65536u);
    LNV_REQUIRE(lnv_media_source_open_memory(ctx, opus, sz, NULL, &src) == LNV_OK);
    LNV_CHECK_EQ_INT(lnv_media_source_audio_track_info(src, 0u, &ti), LNV_OK);
    LNV_CHECK_EQ_U64(ti.total_frames, expect);
    LNV_CHECK_EQ_INT(ti.duration_ns, (int64_t)(expect * 1000000000ULL / 48000u));
    LNV_CHECK(ti.is_seekable && !ti.is_chained_ogg);
    LNV_REQUIRE(lnv_media_audio_decoder_create(src, NULL, &dec) == LNV_OK);
    LNV_CHECK_EQ_INT(lnv_media_audio_decoder_seek(dec, expect - 5000u, LNV_MEDIA_SEEK_EXACT, &act), LNV_OK);
    LNV_CHECK_EQ_U64(act, expect - 5000u);
    d = oa_decode_f32_(dec, 2u);
    LNV_CHECK_EQ_INT(d.end, LNV_OK);
    LNV_CHECK_EQ_U64(d.frames, 5000u);
    free(d.pcm);
    lnv_media_audio_decoder_destroy(dec);
    lnv_media_source_destroy(src);

    /* A long chained file is still recognised as chained. */
    {
        uint8_t *tail = tmed_make_ogg_opus_(0x2002u, 312u, 0, 10u, 0u, NULL, &tail_sz);
        uint8_t *both = (uint8_t *)malloc(sz + tail_sz);
        LNV_REQUIRE(both != NULL);
        memcpy(both, opus, sz);
        memcpy(both + sz, tail, tail_sz);
        LNV_REQUIRE(lnv_media_source_open_memory(ctx, both, sz + tail_sz, NULL, &src) == LNV_OK);
        LNV_CHECK_EQ_INT(lnv_media_source_audio_track_info(src, 0u, &ti), LNV_OK);
        LNV_CHECK(ti.is_chained_ogg && !ti.is_seekable);
        LNV_CHECK_EQ_U64(ti.total_frames, 0u);
        lnv_media_source_destroy(src);
        free(both);
        free(tail);
    }
    free(opus);
    lnv_context_destroy(ctx);
}

/* Smoke test: long Ogg Vorbis files get their duration from libvorbisfile, so they never had the defect above. */
static void test_media_long_ogg_vorbis_duration_smoke(void)
{
    LnvContext *ctx = tmed_ctx_create_();
    char path[512];
    FILE *f;
    uint8_t in[16384];
    size_t in_sz, sz = 0u;
    uint8_t *ogg;
    LnvMediaSource *src = NULL;
    LnvResult r;

    snprintf(path, sizeof(path), "%s/%s", LNV_MEDIA_FIXTURES_DIR, "ogg_vorbis_chained_2ch_then_1ch.ogg");
    f = fopen(path, "rb");
    LNV_REQUIRE(f != NULL);
    in_sz = fread(in, 1u, sizeof(in), f);
    fclose(f);
    ogg = oa_repeat_ogg_vorbis_(in, in_sz, 1u, 40u, 24000, &sz);
    LNV_CHECK(sz > 65536u);
    r = lnv_media_source_open_memory(ctx, ogg, sz, NULL, &src);
    if (r != LNV_ERR_UNSUPPORTED) { /* LNV_MEDIA_CODEC_VORBIS=OFF */
        LnvMediaAudioTrackInfo ti;
        LNV_REQUIRE(r == LNV_OK);
        LNV_CHECK_EQ_INT(lnv_media_source_audio_track_info(src, 0u, &ti), LNV_OK);
        LNV_CHECK_EQ_U64(ti.total_frames, 40u * 24000u);
        LNV_CHECK(ti.is_seekable && !ti.is_chained_ogg);
        lnv_media_source_destroy(src);
    }
    free(ogg);
    lnv_context_destroy(ctx);
}

/* The end may be cut off by more than a packet, and `cat a.opus a.opus` makes a chain without a new serial number. */
static void test_media_opus_long_trim_and_same_serial(void)
{
    LnvContext *ctx = tmed_ctx_create_();
    const uint64_t n = 50u * 960u - 312u - 2500u;
    size_t sz = 0u;
    uint8_t *one = tmed_make_ogg_opus_(0x3001u, 312u, 0, 50u, 2500u, NULL, &sz);
    uint8_t *both = (uint8_t *)malloc(sz * 2u);
    int links;

    LNV_REQUIRE(both != NULL);
    memcpy(both, one, sz);
    memcpy(both + sz, one, sz);
    for (links = 1; links <= 2; links++) {
        LnvMediaSource *src = NULL;
        LnvMediaAudioDecoder *dec = NULL;
        OaDecoded_ d;
        LNV_REQUIRE(lnv_media_source_open_memory(ctx, both, sz * (size_t)links, NULL, &src) == LNV_OK);
        LNV_REQUIRE(lnv_media_audio_decoder_create(src, NULL, &dec) == LNV_OK);
        d = oa_decode_f32_(dec, 2u);
        LNV_CHECK_EQ_INT(d.end, LNV_OK);
        LNV_CHECK_EQ_U64(d.frames, n * (uint64_t)links);
        if (links == 2 && d.frames == 2u * n) LNV_CHECK(memcmp(d.pcm, d.pcm + n * 2u, n * 2u * sizeof(float)) == 0);
        free(d.pcm);
        lnv_media_audio_decoder_destroy(dec);
        lnv_media_source_destroy(src);
    }
    free(both);
    free(one);
    lnv_context_destroy(ctx);
}

/* KI-327: `cat a.opus a.opus` repeats the same serial number across both short (<64 KiB) and
 * long (>64 KiB per link) files; probe must recognize the second OpusHead BOS page as chained
 * (total_frames == 0, is_chained_ogg == true, seek returns UNSUPPORTED) while decoding both links. */
static void test_media_opus_same_serial_chain(void)
{
    static const uint32_t k_pkts[2] = { 50u, 1000u }; /* short (~12 KiB) and long (>64 KiB per link) */
    LnvContext *ctx = tmed_ctx_create_();
    uint32_t c;

    for (c = 0u; c < 2u; ++c) {
        const uint32_t packets = k_pkts[c];
        const uint64_t n = (uint64_t)packets * 960u - 312u - 100u;
        size_t sz = 0u;
        uint8_t *one = tmed_make_ogg_opus_(0x4001u, 312u, 0, packets, 100u, NULL, &sz);
        uint8_t *both = (uint8_t *)malloc(sz * 2u);
        LnvMediaSource *src = NULL;
        LnvMediaAudioTrackInfo ti;
        LnvMediaAudioDecoder *dec = NULL;

        LNV_REQUIRE(one != NULL && both != NULL);
        if (c == 1u) LNV_CHECK(sz > 65536u);
        memcpy(both, one, sz);
        memcpy(both + sz, one, sz);

        LNV_REQUIRE(lnv_media_source_open_memory(ctx, both, sz * 2u, NULL, &src) == LNV_OK);
        LNV_CHECK_EQ_INT(lnv_media_source_audio_track_info(src, 0u, &ti), LNV_OK);
        LNV_CHECK(ti.is_chained_ogg);
        LNV_CHECK(!ti.is_seekable);
        LNV_CHECK_EQ_U64(ti.total_frames, 0u);
        LNV_CHECK_EQ_INT(ti.duration_ns, 0);

        LNV_REQUIRE(lnv_media_audio_decoder_create(src, NULL, &dec) == LNV_OK);
        LNV_CHECK_EQ_INT(lnv_media_audio_decoder_seek(dec, n + 1000u, LNV_MEDIA_SEEK_EXACT, NULL), LNV_ERR_UNSUPPORTED);
        if (c == 0u) {
            OaDecoded_ d = oa_decode_f32_(dec, 2u);
            LNV_CHECK_EQ_INT(d.end, LNV_OK);
            LNV_CHECK_EQ_U64(d.frames, 2u * n);
            free(d.pcm);
        }
        lnv_media_audio_decoder_destroy(dec);
        lnv_media_source_destroy(src);
        free(both);
        free(one);
    }
    lnv_context_destroy(ctx);
}

/* One page for every packet of 20 ms. */
static uint8_t *tmed_make_ogg_opus_pages_(uint32_t serial, uint32_t packets, size_t *out_size)
{
    uint8_t silence[3] = { 0xFCu, 0xFFu, 0xFEu };
    DynBuf_ db = { NULL, 0u, 0u };
    uint8_t head[19], tags[16];
    ogg_stream_state os;
    ogg_packet op;
    uint32_t p;
    memset(head, 0, sizeof(head));
    memcpy(head, "OpusHead", 8);
    head[8] = 1u;
    head[9] = 2u;
    tmed_put_u16le_(head + 10, 312u);
    tmed_put_u32le_(head + 12, 48000u);
    memset(tags, 0, sizeof(tags));
    memcpy(tags, "OpusTags", 8);
    LNV_CHECK_EQ_INT(ogg_stream_init(&os, (int)serial), 0);
    for (p = 0u; p < packets + 2u; ++p) {
        memset(&op, 0, sizeof(op));
        op.packet = p == 0u ? head : (p == 1u ? tags : silence);
        op.bytes = p == 0u ? 19 : (p == 1u ? 16 : 3);
        op.b_o_s = p == 0u;
        op.e_o_s = p == packets + 1u;
        op.granulepos = p < 2u ? 0 : (ogg_int64_t)(p - 1u) * 960;
        op.packetno = (ogg_int64_t)p;
        ogg_stream_packetin(&os, &op);
        db_flush_ogg_(&db, &os, true);
    }
    ogg_stream_clear(&os);
    *out_size = db.len;
    return db.data;
}

static void tmed_opus_info_(LnvContext *ctx, const uint8_t *data, size_t size, size_t fail_at, uint64_t want_frames, bool want_chain)
{
    OaShortReader_ sr = {0};
    LnvMediaReader mr;
    LnvMediaSource *src = NULL;
    LnvMediaAudioTrackInfo ti;
    sr.data = data;
    sr.size = size;
    sr.most = SIZE_MAX;
    sr.fail_at = fail_at;
    memset(&mr, 0, sizeof(mr));
    mr.size = (uint32_t)sizeof(mr);
    mr.read = oa_short_read_;
    mr.seek = oa_short_seek_;
    mr.total_size = oa_short_size_;
    mr.user = &sr;
    LNV_CHECK_EQ_INT(lnv_media_source_open_reader(ctx, &mr, NULL, &src), LNV_OK);
    if (src == NULL) return;
    LNV_CHECK_EQ_INT(lnv_media_source_audio_track_info(src, 0u, &ti), LNV_OK);
    LNV_CHECK(ti.is_chained_ogg == want_chain);
    LNV_CHECK_EQ_U64(ti.total_frames, want_frames);
    LNV_CHECK(fail_at == 0u || sr.failed);
    lnv_media_source_destroy(src);
}

/* A long file is not read to its end to find out how long it is: its last page tells. And when the file cannot be read in
 * the middle, the length is unknown, not the part that was seen. */
static void test_media_opus_length_of_long_files(void)
{
    LnvContext *ctx = tmed_ctx_create_();
    size_t one = 0u, few = 0u;
    uint8_t *a = tmed_make_ogg_opus_pages_(0x5001u, 6000u, &one);
    uint8_t *b = tmed_make_ogg_opus_pages_(0x5001u, 300u, &few);
    uint8_t *both = (uint8_t *)malloc(one * 2u);
    LNV_REQUIRE(a != NULL && b != NULL && both != NULL && one > 131072u);

    tmed_opus_info_(ctx, a, one, 0u, 6000u * 960u - 312u, false);
    memcpy(both, a, one);
    memcpy(both + one, b, few);
    tmed_opus_info_(ctx, both, one + few, 0u, 0u, true); /* begins anew behind what is walked, within the last 64 KiB */
    memcpy(both, b, few);
    memcpy(both + few, a, one);
    tmed_opus_info_(ctx, both, few + one, 0u, 0u, true); /* begins anew in what is walked */
    tmed_opus_info_(ctx, b, few, 0u, 300u * 960u - 312u, false);
    tmed_opus_info_(ctx, b, few, few / 2u, 0u, false);

    free(both);
    free(b);
    free(a);
    lnv_context_destroy(ctx);
}

/* A recorded radio stream is a chain of Opus streams. All of them must be heard, each with the pre-skip and
   gain of its own header, and a position in such a file cannot be looked up. */
static void test_media_chained_opus_plays_every_link(void)
{
    LnvContext *ctx = tmed_ctx_create_();
    const uint64_t n1 = 50u * 960u - 200u - 312u;
    const uint64_t n2 = 100u * 960u - 700u - 1000u;
    size_t sz1 = 0u, sz2 = 0u;
    uint8_t *l1 = tmed_make_ogg_opus_(0x3001u, 312u, 0, 50u, 200u, NULL, &sz1);
    uint8_t *l2 = tmed_make_ogg_opus_(0x3002u, 1000u, 1536, 100u, 700u, NULL, &sz2); /* +6 dB */
    uint8_t *both = (uint8_t *)malloc(sz1 + sz2);
    LnvMediaSource *src = NULL;
    LnvMediaAudioDecoder *dec = NULL;
    OaDecoded_ d;
    int pass;

    LNV_REQUIRE(both != NULL);
    memcpy(both, l1, sz1);
    memcpy(both + sz1, l2, sz2);

    LNV_REQUIRE(lnv_media_source_open_memory(ctx, both, sz1 + sz2, NULL, &src) == LNV_OK);
    LNV_REQUIRE(lnv_media_audio_decoder_create(src, NULL, &dec) == LNV_OK);
    d = oa_decode_f32_(dec, 2u);
    LNV_CHECK_EQ_INT(d.end, LNV_OK);
    LNV_CHECK_EQ_U64(d.frames, n1 + n2);
    if (d.frames == n1 + n2) {
        double a = oa_rms_(d.pcm, 2u, 9600u, 24000u);
        double b = oa_rms_(d.pcm, 2u, n1 + 9600u, 24000u);
        LNV_CHECK(a > 0.1 && b / a > 1.9 && b / a < 2.1);
    }
    free(d.pcm);
    LNV_CHECK_EQ_INT(lnv_media_audio_decoder_seek(dec, 60000u, LNV_MEDIA_SEEK_EXACT, NULL), LNV_ERR_UNSUPPORTED);
    lnv_media_audio_decoder_destroy(dec);
    lnv_media_source_destroy(src);

    /* Pass 0: the second link is mono, which the stereo output cannot carry: its error comes after every
       frame of the first link. Pass 1: a stream of another kind in the file is not audio and is passed over. */
    for (pass = 0; pass < 2; pass++) {
        uint8_t *head = both + sz1;
        ogg_page og;
        og.header = head;
        og.header_len = 28;
        og.body = head + 28;
        og.body_len = 19;
        if (pass == 0) og.body[9] = 1u;
        else memcpy(og.body, "fishead\0", 8u);
        ogg_page_checksum_set(&og);
        LNV_REQUIRE(lnv_media_source_open_memory(ctx, both, sz1 + sz2, NULL, &src) == LNV_OK);
        LNV_REQUIRE(lnv_media_audio_decoder_create(src, NULL, &dec) == LNV_OK);
        d = oa_decode_f32_(dec, 2u);
        LNV_CHECK_EQ_INT(d.end, pass == 0 ? LNV_ERR_INVALID_DATA : LNV_OK);
        LNV_CHECK_EQ_U64(d.frames, n1);
        free(d.pcm);
        lnv_media_audio_decoder_destroy(dec);
        lnv_media_source_destroy(src);
    }
    free(both);
    free(l1);
    free(l2);
    lnv_context_destroy(ctx);
}

#endif /* LNV_TEST_MEDIA_OGG && LNV_TEST_MEDIA_OPUS */

#if defined(LNV_HAS_AUDIO)

#define OA_TRACKS       4u
#define OA_TRACK_FRAMES 9600u /* 200 ms */

/* Bit-exact offline output with tracks whose every sample says which track and frame it is. */
typedef struct OaFeederRig_ {
    LnvContext           *ctx;
    LnvAudioEngine       *eng;
    LnvAudioOutput       *out;
    LnvAudioStream        st;
    LnvMediaAudioFeeder  *feeder;
    uint8_t              *wav[OA_TRACKS];
    GatedReader_          gr[OA_TRACKS];
    LnvMediaSource       *src[OA_TRACKS];
    LnvMediaAudioDecoder *dec[OA_TRACKS];
} OaFeederRig_;

static int16_t oa_sample_(uint32_t track, uint32_t frame) { return (int16_t)((track + 1u) * 10000u - frame); }

static void oa_rig_open_ring_(OaFeederRig_ *r, LnvMediaFeederFlags flags, uint32_t ring_frames)
{
    LnvAudioEngineDesc aed = lnv_audio_engine_desc_default();
    LnvAudioOutputDesc od = lnv_audio_output_desc_default();
    LnvAudioStreamDesc sd = lnv_audio_stream_desc_default();
    LnvMediaAudioFeederDesc fd = lnv_media_audio_feeder_desc_default();
    uint32_t t, i;

    memset(r, 0, sizeof(*r));
    r->ctx = tmed_ctx_create_();
    aed.flags = LNV_AUDIO_ENGINE_OFFLINE;
    LNV_CHECK_EQ_INT(lnv_audio_engine_create(r->ctx, &aed, &r->eng), LNV_OK);
    od.mode = LNV_AUDIO_MODE_BITPERFECT;
    od.spec.format = LNV_AUDIO_FMT_S16;
    od.spec.sample_rate = 48000u;
    od.spec.channels = 1u;
    od.spec.valid_bits = 16u;
    od.desired_period_frames = 480u;
    LNV_CHECK_EQ_INT(lnv_audio_output_open(r->eng, &od, &r->out), LNV_OK);
    sd.source_spec = od.spec;
    sd.ring_capacity_frames = ring_frames;
    LNV_CHECK_EQ_INT(lnv_audio_stream_create(r->out, &sd, &r->st), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_audio_stream_play(r->out, r->st), LNV_OK);

    for (t = 0u; t < OA_TRACKS; t++) {
        int16_t pcm[OA_TRACK_FRAMES];
        size_t sz = 0u;
        LnvMediaReader mr;
        for (i = 0u; i < OA_TRACK_FRAMES; i++) pcm[i] = oa_sample_(t, i);
        r->wav[t] = tmed_make_wav_s16_(48000u, 1u, OA_TRACK_FRAMES, pcm, &sz);
        r->gr[t].data = r->wav[t];
        r->gr[t].size = sz;
        r->gr[t].seekable = true;
        memset(&mr, 0, sizeof(mr));
        mr.size = (uint32_t)sizeof(mr);
        mr.read = gr_read_;
        mr.seek = gr_seek_;
        mr.total_size = gr_size_;
        mr.cancel = gr_cancel_;
        mr.user = &r->gr[t];
        LNV_CHECK_EQ_INT(lnv_media_source_open_reader(r->ctx, &mr, NULL, &r->src[t]), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_media_audio_decoder_create(r->src[t], NULL, &r->dec[t]), LNV_OK);
    }
    fd.flags = flags;
    fd.decode_chunk_frames = 1000u;
    LNV_CHECK_EQ_INT(lnv_media_audio_feeder_create(r->ctx, r->out, r->st, r->dec[0], &fd, &r->feeder), LNV_OK);
}

static void oa_rig_open_(OaFeederRig_ *r, LnvMediaFeederFlags flags)
{
    oa_rig_open_ring_(r, flags, 65536u); /* a seek leaves the old frames in the ring until the next render */
}

static void oa_rig_close_(OaFeederRig_ *r)
{
    uint32_t t;
    lnv_media_audio_feeder_destroy(r->feeder);
    lnv_audio_stream_destroy(r->out, r->st);
    lnv_audio_output_close(r->out);
    lnv_audio_engine_destroy(r->eng);
    for (t = 0u; t < OA_TRACKS; t++) {
        lnv_media_audio_decoder_destroy(r->dec[t]);
        lnv_media_source_destroy(r->src[t]);
        free(r->wav[t]);
    }
    lnv_context_destroy(r->ctx);
}

static LnvMediaAudioFeederStats oa_stats_(const OaFeederRig_ *r)
{
    LnvMediaAudioFeederStats fs;
    LNV_CHECK_EQ_INT(lnv_media_audio_feeder_stats(r->feeder, &fs), LNV_OK);
    return fs;
}

static LnvAudioPosition oa_position_(const OaFeederRig_ *r)
{
    LnvAudioPosition pos;
    LNV_CHECK_EQ_INT(lnv_audio_stream_position(r->out, r->st, &pos), LNV_OK);
    return pos;
}

static uint32_t oa_pump_all_(OaFeederRig_ *r)
{
    uint32_t total = 0u, pushed = 0u;
    do {
        LNV_CHECK_EQ_INT(lnv_media_audio_feeder_pump(r->feeder, 4096u, &pushed), LNV_OK);
        total += pushed;
    } while (pushed > 0u);
    return total;
}

/* Render `count` frames and expect exactly the frames of `track` from `first` on. */
static void oa_expect_(OaFeederRig_ *r, uint32_t track, uint32_t first, uint32_t count)
{
    int16_t buf[OA_TRACK_FRAMES];
    uint32_t i;
    LNV_REQUIRE(count <= OA_TRACK_FRAMES);
    LNV_CHECK_EQ_INT(lnv_audio_output_render_offline(r->out, buf, count), LNV_OK);
    for (i = 0u; i < count; i++) {
        if (buf[i] != oa_sample_(track, first + i)) {
            printf("  track %u frame %u: heard %d\n", (unsigned)track, (unsigned)(first + i), (int)buf[i]);
            LNV_CHECK(buf[i] == oa_sample_(track, first + i));
            return;
        }
    }
}

/* Pump and render device periods until the stream has ended; returns the frames rendered. */
static uint32_t oa_play_to_end_(OaFeederRig_ *r)
{
    uint32_t n = 0u;
    int16_t sink[480];
    while (n < 48000u && oa_position_(r).state != LNV_AUDIO_STREAM_ENDED) {
        (void)oa_pump_all_(r);
        LNV_CHECK_EQ_INT(lnv_audio_output_render_offline(r->out, sink, 480u), LNV_OK);
        n += 480u;
    }
    return n;
}

/* The app often queues the next song in the last moments of the current one, when that is decoded to its end
   but still playing from the ring. The next song must follow; when it is too late, the app must be told. */
static void test_media_feeder_queue_next_near_end(void)
{
    OaFeederRig_ r;
    float unused[16];
    uint32_t got = 0u;

    oa_rig_open_(&r, LNV_MEDIA_FEEDER_MANUAL);
    LNV_CHECK_EQ_INT(oa_pump_all_(&r), OA_TRACK_FRAMES);
    oa_expect_(&r, 0u, 0u, 4800u);
    LNV_CHECK_EQ_INT(oa_pump_all_(&r), 0u);
    LNV_CHECK(!oa_stats_(&r).reached_eof);
    LNV_CHECK_EQ_INT(lnv_media_audio_feeder_queue_next(r.feeder, r.dec[1]), LNV_OK); /* 100 ms left */
    LNV_CHECK_EQ_INT(oa_pump_all_(&r), OA_TRACK_FRAMES);
    oa_expect_(&r, 0u, 4800u, 4800u);
    oa_expect_(&r, 1u, 0u, OA_TRACK_FRAMES - 4800u);
    LNV_CHECK(oa_play_to_end_(&r) <= 4800u + 480u);
    LNV_CHECK_EQ_U64(oa_position_(&r).underrun_count, 0u);
    LNV_CHECK(oa_stats_(&r).reached_eof);

    LNV_CHECK_EQ_INT(lnv_media_audio_feeder_queue_next(r.feeder, r.dec[2]), LNV_ERR_PRECONDITION);
    LNV_CHECK_EQ_INT(oa_stats_(&r).queued_next_count, 0u);
    LNV_CHECK_EQ_INT(lnv_media_audio_decoder_read_frames(r.dec[2], unused, 16u, &got), LNV_OK); /* still ours */
    LNV_CHECK_EQ_INT(got, 16u);

    /* Going back into the last track after the end plays it again, and a next track can follow it. */
    LNV_CHECK_EQ_INT(lnv_media_audio_feeder_seek(r.feeder, 9000u, LNV_MEDIA_SEEK_EXACT, NULL), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_media_audio_feeder_queue_next(r.feeder, r.dec[3]), LNV_OK);
    LNV_CHECK_EQ_INT(oa_pump_all_(&r), 600u + OA_TRACK_FRAMES);
    oa_expect_(&r, 1u, 9000u, 600u);
    oa_expect_(&r, 3u, 0u, 4800u);
    oa_rig_close_(&r);
}

/* The silence before the sound of an MP4 track (KI-324) reaches the output, and a jump can go into it. */
static void test_media_feeder_blank_at_the_start(void)
{
    OaFeederRig_ r;
    int16_t buf[4096];
    uint32_t i, k;
    static const struct { uint32_t to, silent; } jumps[3] = { { 1500u, 2500u }, { 0u, 4000u }, { 3999u, 1u } };
    oa_rig_open_(&r, LNV_MEDIA_FEEDER_MANUAL);
    r.dec[0]->lead_frames = r.dec[0]->lead_left = 4000u;
    LNV_CHECK_EQ_INT(oa_pump_all_(&r), 4000u + OA_TRACK_FRAMES);
    LNV_CHECK_EQ_INT(lnv_audio_output_render_offline(r.out, buf, 4000u), LNV_OK);
    for (i = 0u; i < 4000u && buf[i] == 0; i++) { }
    LNV_CHECK_EQ_INT(i, 4000u);
    oa_expect_(&r, 0u, 0u, 2000u);
    for (k = 0u; k < 3u; k++) {
        LNV_CHECK_EQ_INT(lnv_media_audio_feeder_seek(r.feeder, jumps[k].to, LNV_MEDIA_SEEK_EXACT, NULL), LNV_OK);
        LNV_CHECK_EQ_INT(oa_pump_all_(&r), jumps[k].silent + OA_TRACK_FRAMES);
        LNV_CHECK_EQ_INT(lnv_audio_output_render_offline(r.out, buf, jumps[k].silent), LNV_OK);
        for (i = 0u; i < jumps[k].silent && buf[i] == 0; i++) { }
        LNV_CHECK_EQ_INT(i, jumps[k].silent);
        oa_expect_(&r, 0u, 0u, 1000u);
    }
    LNV_CHECK_EQ_INT(lnv_media_audio_feeder_seek(r.feeder, 6500u, LNV_MEDIA_SEEK_EXACT, NULL), LNV_OK);
    LNV_CHECK_EQ_INT(oa_pump_all_(&r), OA_TRACK_FRAMES - 2500u);
    oa_expect_(&r, 0u, 2500u, 1000u);
    oa_rig_close_(&r);
}

/* The same with the feeder thread. It has long read to the end when the next track comes. */
static void test_media_feeder_queue_next_near_end_threaded(void)
{
    OaFeederRig_ r;
    uint32_t spin;

    oa_rig_open_(&r, 0u);
    for (spin = 0u; spin < 5000u && oa_stats_(&r).total_frames_pushed < OA_TRACK_FRAMES; spin++) lnv_sleep_ns(1000000);
    oa_expect_(&r, 0u, 0u, 4800u);
    lnv_sleep_ns(100000000); /* several rounds of the thread at the end of the track */
    LNV_CHECK(!oa_stats_(&r).reached_eof);
    LNV_CHECK_EQ_INT(lnv_media_audio_feeder_queue_next(r.feeder, r.dec[1]), LNV_OK);
    for (spin = 0u; spin < 5000u && oa_stats_(&r).total_frames_pushed < 2u * OA_TRACK_FRAMES; spin++) lnv_sleep_ns(1000000);
    oa_expect_(&r, 0u, 4800u, 4800u);
    oa_expect_(&r, 1u, 0u, OA_TRACK_FRAMES);
    for (spin = 0u; spin < 5000u && !oa_stats_(&r).reached_eof; spin++) lnv_sleep_ns(1000000);
    LNV_CHECK(oa_stats_(&r).reached_eof);
    oa_rig_close_(&r);
}

/* After a seek the ring is full of old sound until the audio thread discards it. The few frames that fit in before
   that must not be written alone: they would be heard, then a gap, then the rest. */
static void test_media_feeder_seek_into_a_full_ring(void)
{
    OaFeederRig_ r;
    int16_t sink[480];
    uint32_t spin, room, silent = 0u, i;
    int64_t t0;

    oa_rig_open_ring_(&r, 0u, 8192u);
    for (spin = 0u; spin < 5000u && oa_stats_(&r).total_frames_pushed < 8192u; spin++) lnv_sleep_ns(1000000);
    oa_expect_(&r, 0u, 0u, 2400u);
    for (spin = 0u; spin < 5000u && oa_stats_(&r).total_frames_pushed < OA_TRACK_FRAMES; spin++) lnv_sleep_ns(1000000);
    room = lnv_audio_stream_writable_frames(r.out, r.st);
    LNV_CHECK_EQ_INT(room, 992);

    t0 = lnv_time_now_ns();
    LNV_CHECK_EQ_INT(lnv_media_audio_feeder_seek(r.feeder, 2000u, LNV_MEDIA_SEEK_EXACT, NULL), LNV_OK);
    for (spin = 0u; spin < 5000u && oa_stats_(&r).seek_pending; spin++) lnv_sleep_ns(1000000);
    lnv_sleep_ns(10000000);
    room = lnv_audio_stream_writable_frames(r.out, r.st);
    LNV_CHECK_EQ_INT(lnv_audio_output_render_offline(r.out, sink, 480u), LNV_OK);
    if (lnv_time_now_ns() - t0 < 80000000LL) { /* else the machine is so slow that the feeder has given up waiting */
        LNV_CHECK_EQ_INT(room, 992);
        /* The render that discards the old sound can hear the new one already, if the feeder is quick to see the room. */
        while (silent < 480u && sink[silent] == 0) ++silent;
        for (i = silent; i < 480u; i++) LNV_CHECK_EQ_INT(sink[i], oa_sample_(0u, 2000u + i - silent));
        for (spin = 0u; spin < 5000u && oa_stats_(&r).current_track_frame < OA_TRACK_FRAMES; spin++) lnv_sleep_ns(1000000);
        oa_expect_(&r, 0u, 2000u + 480u - silent, 4800u);
    }
    oa_rig_close_(&r);
}

/* Stop, then start from the beginning: the track that was heard, not one before it that the app has not taken yet. */
static void test_media_feeder_stop_and_start_over(void)
{
    OaFeederRig_ r;
    int16_t sink[480];

    oa_rig_open_(&r, LNV_MEDIA_FEEDER_MANUAL);
    LNV_CHECK_EQ_INT(lnv_media_audio_feeder_queue_next(r.feeder, r.dec[1]), LNV_OK);
    LNV_CHECK_EQ_INT(oa_pump_all_(&r), 2u * OA_TRACK_FRAMES);
    oa_expect_(&r, 0u, 0u, 4800u);
    LNV_CHECK_EQ_INT(oa_pump_all_(&r), 0u);
    LNV_CHECK_EQ_INT(lnv_audio_stream_stop(r.out, r.st), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_audio_output_render_offline(r.out, sink, 480u), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_media_audio_feeder_seek(r.feeder, 0u, LNV_MEDIA_SEEK_EXACT, NULL), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_audio_stream_play(r.out, r.st), LNV_OK);
    LNV_CHECK_EQ_INT(oa_pump_all_(&r), 2u * OA_TRACK_FRAMES);
    oa_expect_(&r, 0u, 0u, OA_TRACK_FRAMES);
    oa_expect_(&r, 1u, 0u, 4800u);
    LNV_CHECK_EQ_INT(oa_pump_all_(&r), 0u);
    LNV_CHECK_EQ_INT(oa_stats_(&r).finished_count, 1u);

    /* The next track goes on into the ring after stop(). That does not mean that it was heard. */
    LNV_CHECK_EQ_INT(lnv_media_audio_feeder_seek(r.feeder, 0u, LNV_MEDIA_SEEK_EXACT, NULL), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_media_audio_feeder_queue_next(r.feeder, r.dec[2]), LNV_OK);
    {
        uint32_t some = 0u, total = 0u;
        while (total < OA_TRACK_FRAMES + 4800u) {
            LNV_CHECK_EQ_INT(lnv_media_audio_feeder_pump(r.feeder, 800u, &some), LNV_OK);
            LNV_REQUIRE(some > 0u);
            total += some;
        }
    }
    oa_expect_(&r, 1u, 0u, 4800u);
    LNV_CHECK_EQ_INT(lnv_audio_stream_stop(r.out, r.st), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_audio_output_render_offline(r.out, sink, 480u), LNV_OK);
    (void)oa_pump_all_(&r);
    LNV_CHECK_EQ_INT(lnv_media_audio_feeder_seek(r.feeder, 0u, LNV_MEDIA_SEEK_EXACT, NULL), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_audio_stream_play(r.out, r.st), LNV_OK);
    (void)oa_pump_all_(&r);
    oa_expect_(&r, 1u, 0u, 4800u);
    oa_rig_close_(&r);

    /* The first track is over and nobody has taken it yet. The second is the one to start over. */
    oa_rig_open_(&r, LNV_MEDIA_FEEDER_MANUAL);
    LNV_CHECK_EQ_INT(lnv_media_audio_feeder_queue_next(r.feeder, r.dec[1]), LNV_OK);
    LNV_CHECK_EQ_INT(oa_pump_all_(&r), 2u * OA_TRACK_FRAMES);
    oa_expect_(&r, 0u, 0u, OA_TRACK_FRAMES);
    oa_expect_(&r, 1u, 0u, 4800u);
    LNV_CHECK_EQ_INT(oa_pump_all_(&r), 0u);
    LNV_CHECK_EQ_INT(lnv_audio_stream_stop(r.out, r.st), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_audio_output_render_offline(r.out, sink, 480u), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_media_audio_feeder_seek(r.feeder, 0u, LNV_MEDIA_SEEK_EXACT, NULL), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_audio_stream_play(r.out, r.st), LNV_OK);
    LNV_CHECK_EQ_INT(oa_pump_all_(&r), OA_TRACK_FRAMES);
    oa_expect_(&r, 1u, 0u, OA_TRACK_FRAMES);
    oa_rig_close_(&r);

    /* All in one go: what is written after stop() is the start of the track and must not get lost. */
    oa_rig_open_(&r, LNV_MEDIA_FEEDER_MANUAL);
    (void)oa_pump_all_(&r);
    oa_expect_(&r, 0u, 0u, 4800u);
    LNV_CHECK_EQ_INT(lnv_audio_stream_stop(r.out, r.st), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_audio_output_render_offline(r.out, sink, 480u), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_audio_stream_stop(r.out, r.st), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_media_audio_feeder_seek(r.feeder, 0u, LNV_MEDIA_SEEK_EXACT, NULL), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_audio_stream_play(r.out, r.st), LNV_OK);
    LNV_CHECK_EQ_INT(oa_pump_all_(&r), OA_TRACK_FRAMES);
    oa_expect_(&r, 0u, 0u, OA_TRACK_FRAMES);
    oa_rig_close_(&r);
}

/* A seek while the feeder thread is decoding: what it was decoding is from the old position and is not heard. */
static void test_media_feeder_seek_during_a_read(void)
{
    OaFeederRig_ r;
    uint32_t spin;

    oa_rig_open_(&r, 0u);
    lnv_atomic_store_u32(&r.gr[1].hold, 1u, LNV_ORDER_RELEASE);
    LNV_CHECK_EQ_INT(lnv_media_audio_feeder_queue_next(r.feeder, r.dec[1]), LNV_OK);
    for (spin = 0u; spin < 5000u && lnv_atomic_load_u32(&r.gr[1].in_read, LNV_ORDER_ACQUIRE) == 0u; spin++) {
        lnv_sleep_ns(1000000);
    }
    LNV_CHECK_EQ_INT(lnv_atomic_load_u32(&r.gr[1].in_read, LNV_ORDER_ACQUIRE), 1u);
    oa_expect_(&r, 0u, 0u, OA_TRACK_FRAMES);
    LNV_CHECK_EQ_INT(lnv_media_audio_feeder_seek(r.feeder, 5000u, LNV_MEDIA_SEEK_EXACT, NULL), LNV_OK);
    lnv_atomic_store_u32(&r.gr[1].hold, 0u, LNV_ORDER_RELEASE);
    for (spin = 0u; spin < 5000u && oa_stats_(&r).total_frames_pushed < OA_TRACK_FRAMES + 4600u; spin++) {
        lnv_sleep_ns(1000000);
    }
    oa_expect_(&r, 1u, 5000u, 4600u);
    oa_rig_close_(&r);
}

/* The time at which the next track begins counts from where the stream was when the feeder was made. */
static void test_media_feeder_on_a_used_stream(void)
{
    OaFeederRig_ r;
    LnvMediaAudioFeederDesc fd = lnv_media_audio_feeder_desc_default();
    LnvMediaAudioDecoder *fin = NULL;
    int16_t sink[480];
    int64_t bns = 0;

    oa_rig_open_(&r, LNV_MEDIA_FEEDER_MANUAL);
    lnv_media_audio_feeder_destroy(r.feeder);
    LNV_CHECK_EQ_INT(lnv_audio_stream_seek_reset(r.out, r.st, 5000000000), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_audio_output_render_offline(r.out, sink, 480u), LNV_OK);
    fd.flags = LNV_MEDIA_FEEDER_MANUAL;
    LNV_REQUIRE(lnv_media_audio_feeder_create(r.ctx, r.out, r.st, r.dec[0], &fd, &r.feeder) == LNV_OK);
    LNV_CHECK_EQ_INT(lnv_media_audio_feeder_queue_next(r.feeder, r.dec[1]), LNV_OK);
    LNV_CHECK_EQ_INT(oa_pump_all_(&r), 2u * OA_TRACK_FRAMES);
    LNV_CHECK_EQ_INT(lnv_media_audio_feeder_take_finished(r.feeder, &fin, NULL, &bns), LNV_OK);
    LNV_CHECK(fin == r.dec[0]);
    LNV_CHECK_EQ_INT(bns, 5200000000);
    oa_rig_close_(&r);
}

/* A track that cannot seek says so, and the sound goes on. */
static void test_media_feeder_seek_in_an_unseekable_track(void)
{
    OaFeederRig_ r;
    QaFwdReader_ fr;
    LnvMediaReader mr;
    LnvMediaSource *src = NULL;
    LnvMediaAudioDecoder *dec = NULL;

    oa_rig_open_(&r, LNV_MEDIA_FEEDER_MANUAL);
    memset(&fr, 0, sizeof(fr));
    fr.data = r.wav[1];
    fr.size = r.gr[1].size;
    memset(&mr, 0, sizeof(mr));
    mr.size = (uint32_t)sizeof(mr);
    mr.read = qa_fwd_read_;
    mr.user = &fr;
    LNV_REQUIRE(lnv_media_source_open_reader(r.ctx, &mr, NULL, &src) == LNV_OK);
    LNV_REQUIRE(lnv_media_audio_decoder_create(src, NULL, &dec) == LNV_OK);
    LNV_CHECK_EQ_INT(lnv_media_audio_feeder_queue_next(r.feeder, dec), LNV_OK);
    LNV_CHECK_EQ_INT(oa_pump_all_(&r), 2u * OA_TRACK_FRAMES);
    oa_expect_(&r, 0u, 0u, OA_TRACK_FRAMES);
    oa_expect_(&r, 1u, 0u, 4800u);
    LNV_CHECK_EQ_INT(lnv_media_audio_feeder_seek(r.feeder, 100u, LNV_MEDIA_SEEK_EXACT, NULL), LNV_ERR_UNSUPPORTED);
    LNV_CHECK_EQ_INT(oa_stats_(&r).last_decode_error, LNV_OK);
    oa_expect_(&r, 1u, 4800u, 4800u);
    lnv_media_audio_feeder_destroy(r.feeder);
    r.feeder = NULL;
    lnv_media_audio_decoder_destroy(dec);
    lnv_media_source_destroy(src);
    oa_rig_close_(&r);
}

/* What is written between stop() and the audio thread's next block belongs to what comes next. */
static void test_media_feeder_stop_keeps_what_follows(void)
{
    OaFeederRig_ r;
    int16_t pcm[960], heard[960];
    uint32_t i, written = 0u;

    oa_rig_open_(&r, LNV_MEDIA_FEEDER_MANUAL);
    (void)oa_pump_all_(&r);
    oa_expect_(&r, 0u, 0u, 480u);
    for (i = 0u; i < 960u; i++) pcm[i] = (int16_t)(i + 1u);
    LNV_CHECK_EQ_INT(lnv_audio_stream_stop(r.out, r.st), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_audio_stream_write_pcm(r.out, r.st, pcm, 960u, &written), LNV_OK);
    LNV_CHECK_EQ_INT(written, 960u);
    LNV_CHECK_EQ_INT(lnv_audio_stream_play(r.out, r.st), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_audio_output_render_offline(r.out, heard, 960u), LNV_OK);
    LNV_CHECK(memcmp(heard, pcm, sizeof(pcm)) == 0);
    oa_rig_close_(&r);
}

/* An app that never takes its finished tracks back is told so, instead of the music stopping after the 17th. */
static void test_media_feeder_too_many_finished(void)
{
    enum { MORE = 20 };
    OaFeederRig_ r;
    LnvMediaSource *src[MORE];
    LnvMediaAudioDecoder *dec[MORE], *fin = NULL;
    size_t bytes;
    uint32_t i, queued = 0u;
    LnvResult q = LNV_OK;

    oa_rig_open_(&r, LNV_MEDIA_FEEDER_MANUAL);
    bytes = r.gr[1].size;
    for (i = 0u; i < MORE; i++) {
        src[i] = NULL;
        dec[i] = NULL;
        LNV_CHECK_EQ_INT(lnv_media_source_open_memory(r.ctx, r.wav[1], bytes, NULL, &src[i]), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_media_audio_decoder_create(src[i], NULL, &dec[i]), LNV_OK);
    }
    while (queued < MORE) {
        q = lnv_media_audio_feeder_queue_next(r.feeder, dec[queued]);
        if (q != LNV_OK) break;
        queued++;
        (void)oa_pump_all_(&r);
        oa_expect_(&r, queued == 1u ? 0u : 1u, 0u, OA_TRACK_FRAMES);
        (void)oa_pump_all_(&r);
    }
    LNV_CHECK_EQ_INT(q, LNV_ERR_BUSY);
    LNV_CHECK_EQ_INT(queued, 16u);
    LNV_CHECK_EQ_INT(oa_stats_(&r).finished_count, 16u);
    LNV_CHECK_EQ_INT(lnv_media_audio_feeder_take_finished(r.feeder, &fin, NULL, NULL), LNV_OK);
    LNV_CHECK(fin == r.dec[0]);
    LNV_CHECK_EQ_INT(lnv_media_audio_feeder_queue_next(r.feeder, dec[queued]), LNV_OK);
    (void)oa_pump_all_(&r);
    oa_expect_(&r, 1u, 0u, OA_TRACK_FRAMES);
    oa_expect_(&r, 1u, 0u, OA_TRACK_FRAMES);
    lnv_media_audio_feeder_destroy(r.feeder);
    r.feeder = NULL;
    for (i = 0u; i < MORE; i++) {
        lnv_media_audio_decoder_destroy(dec[i]);
        lnv_media_source_destroy(src[i]);
    }
    oa_rig_close_(&r);
}

/* A decoder that fails ends the stream, here at a seek on the feeder thread: nothing can follow in it. */
static void test_media_feeder_error_ends_stream(void)
{
    OaFeederRig_ r;
    uint32_t pushed = 0u, i;
    int16_t sink[480];

    oa_rig_open_(&r, LNV_MEDIA_FEEDER_MANUAL);
    LNV_CHECK_EQ_INT(lnv_media_audio_feeder_pump(r.feeder, 1000u, &pushed), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_media_audio_feeder_seek(r.feeder, 5000u, LNV_MEDIA_SEEK_EXACT, NULL), LNV_OK);
    r.gr[0].seekable = false;
    for (i = 0u; i < 4u; i++) (void)lnv_media_audio_feeder_pump(r.feeder, 4096u, &pushed);
    LNV_CHECK_EQ_INT(oa_stats_(&r).last_decode_error, LNV_ERR_IO);
    LNV_CHECK(oa_stats_(&r).reached_eof && !oa_stats_(&r).seek_pending);
    LNV_CHECK_EQ_INT(lnv_media_audio_feeder_queue_next(r.feeder, r.dec[1]), LNV_ERR_PRECONDITION);
    for (i = 0u; i < 25u; i++) LNV_CHECK_EQ_INT(lnv_audio_output_render_offline(r.out, sink, 480u), LNV_OK);
    LNV_CHECK_EQ_INT(oa_position_(&r).state, LNV_AUDIO_STREAM_ENDED);
    oa_rig_close_(&r);
}

/* The boundary of a gapless handoff is on the content clock that lnv_audio_stream_position reports, also
   after a seek: the app compares the two to change the title at the right moment. */
static void test_media_feeder_boundary_after_seek(void)
{
    OaFeederRig_ r;
    LnvMediaAudioDecoder *fin = NULL;
    int64_t bns = 0;
    uint64_t bframe = 0u;
    uint32_t guard = 0u;
    int16_t sink[48];

    oa_rig_open_(&r, LNV_MEDIA_FEEDER_MANUAL);
    LNV_CHECK_EQ_INT(lnv_media_audio_feeder_queue_next(r.feeder, r.dec[1]), LNV_OK);
    LNV_CHECK_EQ_INT(oa_pump_all_(&r), 2u * OA_TRACK_FRAMES);
    oa_expect_(&r, 0u, 0u, 2400u);
    LNV_CHECK_EQ_INT(lnv_media_audio_feeder_seek(r.feeder, 6000u, LNV_MEDIA_SEEK_EXACT, NULL), LNV_OK);
    (void)oa_pump_all_(&r);
    LNV_CHECK_EQ_INT(lnv_media_audio_feeder_take_finished(r.feeder, &fin, &bframe, &bns), LNV_OK);
    LNV_CHECK(fin == r.dec[0]);
    LNV_CHECK_EQ_INT(bns, 200000000); /* the first track is 200 ms long, wherever it was played from */
    do {
        LNV_CHECK_EQ_INT(lnv_audio_output_render_offline(r.out, sink, 48u), LNV_OK);
    } while (++guard < 1000u && oa_position_(&r).content_ns < bns);
    LNV_CHECK_EQ_INT(sink[47], oa_sample_(0u, OA_TRACK_FRAMES - 1u)); /* that was the last frame before it */
    oa_rig_close_(&r);
}

/* Near the end of a song the feeder already reads the next one. Dragging the progress bar then means the song
   that is heard; the next one still follows, from its start. */
static void test_media_feeder_seek_applies_to_heard_track(void)
{
    OaFeederRig_ r;
    LnvMediaAudioDecoder *fin = NULL;
    int64_t bns = -1;

    oa_rig_open_(&r, LNV_MEDIA_FEEDER_MANUAL);
    LNV_CHECK_EQ_INT(lnv_media_audio_feeder_queue_next(r.feeder, r.dec[1]), LNV_OK);
    LNV_CHECK_EQ_INT(oa_pump_all_(&r), 2u * OA_TRACK_FRAMES);
    LNV_CHECK_EQ_INT(oa_stats_(&r).finished_count, 1u);
    LNV_CHECK_EQ_INT(lnv_media_audio_feeder_queue_next(r.feeder, r.dec[2]), LNV_OK);
    oa_expect_(&r, 0u, 0u, 4800u);

    LNV_CHECK_EQ_INT(lnv_media_audio_feeder_seek(r.feeder, 2400u, LNV_MEDIA_SEEK_EXACT, NULL), LNV_OK);
    LNV_CHECK_EQ_INT(oa_stats_(&r).finished_count, 0u);
    LNV_CHECK_EQ_INT(oa_stats_(&r).queued_next_count, 1u);
    LNV_CHECK_EQ_INT(lnv_media_audio_feeder_take_finished(r.feeder, &fin, NULL, NULL), LNV_ERR_NOT_FOUND);
    LNV_CHECK_EQ_INT(lnv_media_audio_feeder_queue_next(r.feeder, r.dec[3]), LNV_ERR_BUSY);
    LNV_CHECK_EQ_INT(oa_pump_all_(&r), (OA_TRACK_FRAMES - 2400u) + 2u * OA_TRACK_FRAMES);
    oa_expect_(&r, 0u, 2400u, OA_TRACK_FRAMES - 2400u);
    oa_expect_(&r, 1u, 0u, 4800u);

    /* The second track is heard now, although the first has not been taken back yet. */
    LNV_CHECK_EQ_INT(lnv_media_audio_feeder_seek(r.feeder, 1200u, LNV_MEDIA_SEEK_EXACT, NULL), LNV_OK);
    LNV_CHECK_EQ_INT(oa_pump_all_(&r), (OA_TRACK_FRAMES - 1200u) + OA_TRACK_FRAMES);
    LNV_CHECK_EQ_INT(lnv_media_audio_feeder_take_finished(r.feeder, &fin, NULL, &bns), LNV_OK);
    LNV_CHECK(fin == r.dec[0]);
    LNV_CHECK_EQ_INT(bns, 0); /* already behind the listener, whose clock counts from the start of track 2 */
    oa_expect_(&r, 1u, 1200u, OA_TRACK_FRAMES - 1200u);
    oa_expect_(&r, 2u, 0u, OA_TRACK_FRAMES);
    LNV_CHECK_EQ_INT(lnv_media_audio_feeder_take_finished(r.feeder, &fin, NULL, &bns), LNV_OK);
    LNV_CHECK(fin == r.dec[1]);
    LNV_CHECK_EQ_INT(bns, 200000000);
    oa_rig_close_(&r);
}

/* [KI-1253] Huge target_frame in lnv_media_frames_to_ns_ / feeder_seek must saturate to INT64_MAX, never wrap. */
static void test_media_feeder_seek_large_frame_saturates(void)
{
    OaFeederRig_ r;
    int64_t tns = 0;

    LNV_CHECK_EQ_INT(lnv_media_frames_to_ns_(0u, 48000u), 0);
    LNV_CHECK_EQ_INT(lnv_media_frames_to_ns_(48000u, 48000u), 1000000000LL);
    LNV_CHECK_EQ_INT(lnv_media_frames_to_ns_(48000ULL * 18446744074ULL, 48000u), INT64_MAX);
    LNV_CHECK_EQ_INT(lnv_media_frames_to_ns_(48000ULL * 10000000000ULL, 48000u), INT64_MAX);
    LNV_CHECK_EQ_INT(lnv_media_frames_to_ns_(UINT64_MAX, 48000u), INT64_MAX);

    oa_rig_open_(&r, LNV_MEDIA_FEEDER_MANUAL);
    LNV_CHECK_EQ_INT(lnv_media_audio_feeder_seek(r.feeder, 48000ULL * 18446744074ULL, LNV_MEDIA_SEEK_EXACT, &tns), LNV_OK);
    LNV_CHECK_EQ_INT(tns, INT64_MAX);
    tns = 0;
    LNV_CHECK_EQ_INT(lnv_media_audio_feeder_seek(r.feeder, 48000ULL * 10000000000ULL, LNV_MEDIA_SEEK_EXACT, &tns), LNV_OK);
    LNV_CHECK_EQ_INT(tns, INT64_MAX);
    tns = 0;
    LNV_CHECK_EQ_INT(lnv_media_audio_feeder_seek(r.feeder, UINT64_MAX, LNV_MEDIA_SEEK_EXACT, &tns), LNV_OK);
    LNV_CHECK_EQ_INT(tns, INT64_MAX);
    oa_rig_close_(&r);
}

#endif /* LNV_HAS_AUDIO */

/* ---- M4A: 1 s of a sweep, 0.4 * sin(2 pi (200 t + 900 t^2)), mono, 44.1 kHz (fixtures/README.md) ---- */

#define OA_M4A_FRAMES 44100u

static float oa_sweep_(uint64_t frame)
{
    double t = (double)frame / 44100.0;
    return (float)(0.4 * sin(2.0 * 3.14159265358979323846 * (200.0 * t + 900.0 * t * t)));
}

static uint8_t *oa_load_fixture_(const char *name, size_t *out_size)
{
    char path[512];
    FILE *f;
    uint8_t *b = (uint8_t *)malloc(65536u);
    snprintf(path, sizeof(path), "%s/%s", LNV_MEDIA_FIXTURES_DIR, name);
    f = fopen(path, "rb");
    LNV_CHECK(b != NULL && f != NULL);
    *out_size = 0u;
    if (b != NULL && f != NULL) *out_size = fread(b, 1u, 65536u, f);
    if (f != NULL) fclose(f);
    LNV_CHECK(*out_size > 0u && *out_size < 65536u);
    return b;
}

/* AAC and ALAC come from the operating system. False (with a note) where it has no decoder. */
static bool oa_open_m4a_(LnvContext *ctx, const uint8_t *data, size_t size, LnvMediaSource **out_src)
{
    LnvResult r = lnv_media_source_open_memory(ctx, data, size, NULL, out_src);
    if (r == LNV_ERR_UNSUPPORTED) {
        printf("  SKIP: no AAC/ALAC decoder on this system\n");
        return false;
    }
    LNV_CHECK_EQ_INT(r, LNV_OK);
    return r == LNV_OK;
}

static LnvMediaAudioDecoder *oa_f32_decoder_(LnvMediaSource *src)
{
    LnvMediaAudioDecoderDesc dd = lnv_media_audio_decoder_desc_default();
    LnvMediaAudioDecoder *dec = NULL;
    dd.output_format = LNV_AUDIO_FMT_F32;
    LNV_CHECK_EQ_INT(lnv_media_audio_decoder_create(src, &dd, &dec), LNV_OK);
    return dec;
}

/* The source reader of Windows can lose a request after a jump and then waits for ever (KI-315). It took between 48
 * and 4453 jumps to happen, so these 400 need not find it, and if they do, the test does not fail, it hangs. */
static void test_media_m4a_many_seeks(void)
{
#if defined(_WIN32)
    LnvContext *ctx = tmed_ctx_create_();
    size_t sz = 0u;
    uint8_t *file = oa_load_fixture_("chirp_aac_44100.m4a", &sz);
    LnvMediaSource *src = NULL;
    if (oa_open_m4a_(ctx, file, sz, &src)) {
        LnvMediaAudioDecoder *dec = oa_f32_decoder_(src);
        uint32_t i;
        for (i = 0u; i < 400u; i++) {
            float pcm[4096];
            uint64_t target = (uint64_t)(i * 7919u) % 30000u, actual = 0u;
            uint32_t got = 0u;
            LNV_CHECK_EQ_INT(lnv_media_audio_decoder_seek(dec, target, LNV_MEDIA_SEEK_EXACT, &actual), LNV_OK);
            LNV_CHECK_EQ_INT(lnv_media_audio_decoder_read_frames(dec, pcm, 1024u << (i % 3u), &got), LNV_OK);
            LNV_CHECK_EQ_INT(got, 1024u << (i % 3u));
        }
        lnv_media_audio_decoder_destroy(dec);
        lnv_media_source_destroy(src);
    }
    free(file);
    lnv_context_destroy(ctx);
#endif
}

/* One read fails, each in turn, while a decoder jumps and goes on reading. It may say so; after that all is well. */
typedef struct FlakyReader_ {
    const uint8_t *data;
    size_t         size;
    size_t         pos;
    uint32_t       until_failure; /* reads before the one that fails; UINT32_MAX: none does */
    uint32_t       reads;
} FlakyReader_;

static int64_t fl_read_(void *user, void *out_buf, size_t bytes)
{
    FlakyReader_ *f = (FlakyReader_ *)user;
    size_t left = f->pos < f->size ? f->size - f->pos : 0u;
    size_t n = bytes < left ? bytes : left;
    f->reads++;
    if (f->until_failure == 0u) {
        f->until_failure = UINT32_MAX;
        return -1;
    }
    if (f->until_failure != UINT32_MAX) f->until_failure--;
    if (n > 0u) memcpy(out_buf, f->data + f->pos, n);
    f->pos += n;
    return (int64_t)n;
}

static int64_t fl_seek_(void *user, int64_t offset, LnvMediaSeekOrigin origin)
{
    FlakyReader_ *f = (FlakyReader_ *)user;
    int64_t to = offset + (origin == LNV_MEDIA_SEEK_CUR ? (int64_t)f->pos : origin == LNV_MEDIA_SEEK_END ? (int64_t)f->size : 0);
    if (to < 0) return -1;
    f->pos = (size_t)to;
    return to;
}

static int64_t fl_size_(void *user) { return (int64_t)((FlakyReader_ *)user)->size; }

static size_t oa_mp4_set_blank_(uint8_t *f, size_t size, uint32_t movie_rate, uint32_t empty, uint32_t length, uint32_t start);

/* As many frames as asked for, or up to the end or an error. */
static LnvResult oa_read_all_(LnvMediaAudioDecoder *dec, float *pcm, uint32_t frames)
{
    uint32_t at = 0u, got = 1u;
    while (at < frames && got > 0u) {
        const LnvResult r = lnv_media_audio_decoder_read_frames(dec, pcm + at, frames - at, &got);
        if (r != LNV_OK) return r;
        at += got;
    }
    return LNV_OK;
}

/* `blank`: that much silence before the sound. Every other jump goes into it. */
static void oa_failing_read_(uint32_t blank)
{
    const uint64_t to = blank > 0u ? blank / 2u : 20000u;
    QaTrackCtx_ t;
    LnvMediaReader reader;
    LnvMediaSource *src = NULL;
    FlakyReader_ f;
    size_t sz = 0u;
    uint8_t *file = oa_load_fixture_("chirp_aac_44100.m4a", &sz);
    LnvResult r;
    uint32_t n;
    qa_track_ctx_init_(&t);
    if (blank > 0u) sz = oa_mp4_set_blank_(file, sz, 44100u, blank, 44100u, 1024u);
    memset(&f, 0, sizeof(f));
    f.data = file;
    f.size = sz;
    f.until_failure = UINT32_MAX;
    memset(&reader, 0, sizeof(reader));
    reader.size = (uint32_t)sizeof(reader);
    reader.user = &f;
    reader.read = fl_read_;
    reader.seek = fl_seek_;
    reader.total_size = fl_size_;
    r = lnv_media_source_open_reader(t.ctx, &reader, NULL, &src);
    if (r == LNV_ERR_UNSUPPORTED) {
        printf("  SKIP: no AAC decoder on this system\n");
    } else {
        float want[1024], pcm[4096];
        const uint32_t beyond = blank > 0u ? blank - blank / 2u + 1024u : 1024u; /* the silence is heard without reading */
        uint32_t got = 0u, failed = 0u, first, second;
        LnvMediaAudioDecoder *dec;
        LNV_CHECK_EQ_INT(r, LNV_OK);
        dec = oa_f32_decoder_(src);
        f.reads = 0u;
        LNV_CHECK_EQ_INT(lnv_media_audio_decoder_seek(dec, to, LNV_MEDIA_SEEK_EXACT, NULL), LNV_OK);
        first = f.reads;
        LNV_CHECK_EQ_INT(lnv_media_audio_decoder_seek(dec, to, LNV_MEDIA_SEEK_EXACT, NULL), LNV_OK);
        second = f.reads - first;
        LNV_CHECK_EQ_INT(lnv_media_audio_decoder_seek(dec, blank + 30000u, LNV_MEDIA_SEEK_EXACT, NULL), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_media_audio_decoder_read_frames(dec, want, 1024u, &got), LNV_OK);
        LNV_CHECK_EQ_INT(got, 1024u);
        lnv_media_audio_decoder_destroy(dec);
        for (n = 0u; n < 200u; n++) {
            LnvResult seek, read;
            dec = oa_f32_decoder_(src);
            f.until_failure = n;
            seek = lnv_media_audio_decoder_seek(dec, to, LNV_MEDIA_SEEK_EXACT, NULL);
            LNV_CHECK(beyond <= 4096u);
            read = oa_read_all_(dec, pcm, beyond);
            LNV_CHECK(seek == LNV_OK || seek == LNV_ERR_IO);
            LNV_CHECK(read == LNV_OK || read == LNV_ERR_IO);
            if (seek != LNV_OK) LNV_CHECK_EQ_INT(read, LNV_ERR_IO); /* not the sound of another place */
            if (seek != LNV_OK || read != LNV_OK) failed++;
            /* On Windows the first jump begins with reads that only measure something, which can wait. */
            if (first > second && n < (first - second) / 2u) LNV_CHECK_EQ_INT(seek, LNV_OK);
            if (f.until_failure != UINT32_MAX) { /* there were fewer reads than that */
                f.until_failure = UINT32_MAX;
                lnv_media_audio_decoder_destroy(dec);
                break;
            }
            LNV_CHECK_EQ_INT(lnv_media_audio_decoder_seek(dec, blank + 30000u, LNV_MEDIA_SEEK_EXACT, NULL), LNV_OK);
            LNV_CHECK_EQ_INT(lnv_media_audio_decoder_read_frames(dec, pcm, 1024u, &got), LNV_OK);
            LNV_CHECK_EQ_INT(got, 1024u);
            LNV_CHECK(memcmp(pcm, want, sizeof(want)) == 0);
            lnv_media_audio_decoder_destroy(dec);
        }
        LNV_CHECK(n > 0u && n < 200u);
        LNV_CHECK(failed > 0u);
#if defined(_WIN32)
        LNV_CHECK(first >= second + 2u);
#endif
        lnv_media_source_destroy(src);
    }
    free(file);
    qa_track_ctx_destroy_(&t);
}

static void test_media_m4a_seek_with_a_failing_read(void)
{
    oa_failing_read_(0u);
    oa_failing_read_(5000u);
}

/* "10 seconds ahead" near the end of a song goes to its end, as with every other format. */
static void test_media_m4a_seek_past_end(void)
{
    static const char *const names[2] = { "chirp_alac_44100.m4a", "chirp_aac_44100.m4a" };
    static const uint64_t targets[3] = { OA_M4A_FRAMES, OA_M4A_FRAMES + 441000u, UINT64_MAX };
    LnvContext *ctx = tmed_ctx_create_();
    uint32_t n, i;
    for (n = 0u; n < 2u; n++) {
        size_t sz = 0u;
        uint8_t *file = oa_load_fixture_(names[n], &sz);
        LnvMediaSource *src = NULL;
        if (oa_open_m4a_(ctx, file, sz, &src)) {
            LnvMediaAudioDecoder *dec = oa_f32_decoder_(src);
            for (i = 0u; i < 3u; i++) {
                float pcm[64];
                uint64_t actual = 0u;
                uint32_t got = 1u;
                LNV_CHECK_EQ_INT(lnv_media_audio_decoder_seek(dec, targets[i], LNV_MEDIA_SEEK_EXACT, &actual), LNV_OK);
                LNV_CHECK_EQ_U64(actual, OA_M4A_FRAMES);
                LNV_CHECK_EQ_INT(lnv_media_audio_decoder_read_frames(dec, pcm, 64u, &got), LNV_OK);
                LNV_CHECK_EQ_INT(got, 0u);
                /* and back again */
                LNV_CHECK_EQ_INT(lnv_media_audio_decoder_seek(dec, 22050u, LNV_MEDIA_SEEK_EXACT, &actual), LNV_OK);
                LNV_CHECK_EQ_U64(actual, 22050u);
                LNV_CHECK_EQ_INT(lnv_media_audio_decoder_read_frames(dec, pcm, 64u, &got), LNV_OK);
                LNV_CHECK_EQ_INT(got, 64u);
            }
            lnv_media_audio_decoder_destroy(dec);
            lnv_media_source_destroy(src);
        }
        free(file);
    }
    lnv_context_destroy(ctx);
}

/* First box of the given type inside [from, to) of an MP4 file; only sizes below 4 GiB. */
static size_t oa_find_box_(const uint8_t *f, size_t from, size_t to, const char *type)
{
    size_t p = from;
    while (p + 8u <= to) {
        size_t n = ((size_t)f[p] << 24) | ((size_t)f[p + 1u] << 16) | ((size_t)f[p + 2u] << 8) | f[p + 3u];
        if (memcmp(f + p + 4u, type, 4u) == 0) return p;
        if (n < 8u) break;
        p += n;
    }
    LNV_CHECK(p == to && p != to); /* the fixtures have every box these tests ask for */
    return from;
}

static size_t oa_box_size_(const uint8_t *f, size_t box) { return ((size_t)f[box + 2u] << 8) | f[box + 3u]; }

typedef struct OaMp4Boxes_ {
    size_t moov, trak, edts, elst, mdhd, stsd;
} OaMp4Boxes_;

static OaMp4Boxes_ oa_mp4_boxes_(const uint8_t *f, size_t size)
{
    OaMp4Boxes_ b;
    size_t mdia, minf, stbl;
    b.moov = oa_find_box_(f, 0u, size, "moov");
    b.trak = oa_find_box_(f, b.moov + 8u, b.moov + oa_box_size_(f, b.moov), "trak");
    b.edts = oa_find_box_(f, b.trak + 8u, b.trak + oa_box_size_(f, b.trak), "edts");
    b.elst = b.edts + 8u;
    mdia = oa_find_box_(f, b.trak + 8u, b.trak + oa_box_size_(f, b.trak), "mdia");
    b.mdhd = oa_find_box_(f, mdia + 8u, mdia + oa_box_size_(f, mdia), "mdhd");
    minf = oa_find_box_(f, mdia + 8u, mdia + oa_box_size_(f, mdia), "minf");
    stbl = oa_find_box_(f, minf + 8u, minf + oa_box_size_(f, minf), "stbl");
    b.stsd = oa_find_box_(f, stbl + 8u, stbl + oa_box_size_(f, stbl), "stsd");
    return b;
}

/* Replace the edit list of a fixture. moov comes after the audio data, so no offset changes. */
static size_t oa_mp4_set_edit_(uint8_t *f, size_t size, uint8_t version, uint64_t seg_dur, uint64_t media_time)
{
    OaMp4Boxes_ b = oa_mp4_boxes_(f, size);
    size_t grow = 0u;
    if (version == 1u) {
        grow = 8u;
        memmove(f + b.elst + 28u + grow, f + b.elst + 28u, size - b.elst - 28u);
        qa_wr_be32_(f + b.moov, (uint32_t)(oa_box_size_(f, b.moov) + grow));
        qa_wr_be32_(f + b.trak, (uint32_t)(oa_box_size_(f, b.trak) + grow));
        qa_wr_be32_(f + b.edts, (uint32_t)(oa_box_size_(f, b.edts) + grow));
        qa_wr_be32_(f + b.elst, 36u);
        qa_wr_be64_(f + b.elst + 16u, seg_dur);
        qa_wr_be64_(f + b.elst + 24u, media_time);
        qa_wr_be32_(f + b.elst + 32u, 0x00010000u);
    } else {
        qa_wr_be32_(f + b.elst + 16u, (uint32_t)seg_dur);
        qa_wr_be32_(f + b.elst + 20u, (uint32_t)media_time);
    }
    f[b.elst + 8u] = version;
    return size + grow;
}

/* After a seek the sound must be what the position says, or lyrics and pictures run ahead of it. Versions of
   Windows disagree on what an edit list does to the times of the samples; here it leaves out `cut` frames. */
static void test_media_m4a_seek_is_exact(void)
{
#if defined(_WIN32) || defined(__APPLE__)
    static const struct { const char *name; uint32_t cut, frames, fixture_cut; float tolerance; } k[6] = {
        { "chirp_alac_44100.m4a", 0u, OA_M4A_FRAMES, 0u, 1.0e-4f },
        { "chirp_aac_44100.m4a", 1024u, OA_M4A_FRAMES, 1024u, 0.02f }, /* AAC is lossy */
        { "chirp_aac_44100.m4a", 0u, OA_M4A_FRAMES, 1024u, 0.02f },
        { "chirp_aac_44100.m4a", 2112u, 40000u, 1024u, 0.02f },
        { "chirp_aac_44100.m4a", 20000u, 22000u, 1024u, 0.02f },
        { "chirp_alac_44100.m4a", 10000u, 30000u, 0u, 1.0e-4f }
    };
    LnvContext *ctx = tmed_ctx_create_();
    uint32_t n, i;
    for (n = 0u; n < 6u; n++) {
        const uint32_t targets[8] = { 20000u, 4096u, 1u, k[n].frames - 10767u, k[n].frames - 1100u, 0u, 9000u, 7000u };
        size_t sz = 0u;
        uint8_t *file = oa_load_fixture_(k[n].name, &sz);
        LnvMediaSource *src = NULL;
        if (k[n].cut != k[n].fixture_cut) sz = oa_mp4_set_edit_(file, sz, 0u, k[n].frames, k[n].cut);
        if (oa_open_m4a_(ctx, file, sz, &src)) {
            LnvMediaAudioDecoder *dec = oa_f32_decoder_(src);
            OaDecoded_ all = oa_decode_f32_(dec, 1u);
            const uint64_t ahead = (uint64_t)k[n].cut; /* the sweep begins at fixture_cut */
            int failed = lnv_test_current_failed();
            LNV_CHECK_EQ_INT(all.end, LNV_OK);
            LNV_CHECK_EQ_U64(all.frames, k[n].frames);
            for (i = 2048u; i < k[n].frames - 2048u && i < all.frames; i++) {
                float want = oa_sweep_((uint64_t)i + ahead - k[n].fixture_cut);
                if (fabsf(all.pcm[i] - want) > k[n].tolerance) {
                    LNV_CHECK_NEAR(all.pcm[i], want, k[n].tolerance);
                    break;
                }
            }
            for (i = 0u; i < 8u; i++) {
                float got_pcm[1000];
                uint64_t actual = 0u;
                uint32_t got = 0u, m;
                LNV_CHECK_EQ_INT(lnv_media_audio_decoder_seek(dec, targets[i], LNV_MEDIA_SEEK_EXACT, &actual), LNV_OK);
                LNV_CHECK_EQ_U64(actual, targets[i]);
                LNV_CHECK_EQ_INT(lnv_media_audio_decoder_read_frames(dec, got_pcm, 1000u, &got), LNV_OK);
                LNV_CHECK_EQ_INT(got, 1000u);
                for (m = 0u; m < got && targets[i] + m < all.frames; m++) {
                    if (fabsf(got_pcm[m] - all.pcm[targets[i] + m]) > 1.0e-4f) {
                        printf("  seek to %u, frame +%u\n", (unsigned)targets[i], (unsigned)m);
                        LNV_CHECK_NEAR(got_pcm[m], all.pcm[targets[i] + m], 1.0e-4);
                        break;
                    }
                }
            }
            if (lnv_test_current_failed() != failed) printf("  in %s without %u frames\n", k[n].name, (unsigned)k[n].cut);
            free(all.pcm);
            lnv_media_audio_decoder_destroy(dec);
            lnv_media_source_destroy(src);
        }
        free(file);
    }
    lnv_context_destroy(ctx);
#endif
}

/* An edit list can cut a second off the start of a song, in both versions of the box. One that points
   behind the end of the track is damaged: the song plays as if there were none. */
static void test_media_m4a_edit_list_range(void)
{
    /* `ticks`: units of the media time per frame. `length` 0: as many as `frames`. */
    static const struct { uint8_t version; uint32_t ticks; uint64_t media_time; uint64_t frames; uint64_t length; } k[] = {
        { 0u, 1u, 0u, 44100u, 0u }, { 0u, 1u, 22050u, 22050u, 0u }, { 1u, 1u, 22050u, 22050u, 0u },
        { 0u, 1u, 44099u, 1u, 0u }, { 1u, 1u, 44099u, 1u, 0u }, { 0u, 4u, 88200u, 22050u, 0u }, { 1u, 4u, 88200u, 22050u, 0u },
        { 0u, 1u, 44100u, 44100u, 0u }, { 0u, 1u, 0x7FFFFFFFu, 44100u, 0u }, { 1u, 1u, 0x7FFFFFFFFFFFFFFFull, 44100u, 0u },
        { 1u, 1u, 0u, 44100u, UINT64_MAX } /* more than can be counted in frames: damaged as well */
    };
    LnvContext *ctx = tmed_ctx_create_();
    uint32_t i;
    for (i = 0u; i < sizeof(k) / sizeof(k[0]); i++) {
        size_t sz = 0u;
        uint8_t *file = oa_load_fixture_("chirp_alac_44100.m4a", &sz);
        size_t mdhd = oa_mp4_boxes_(file, sz).mdhd;
        LnvMediaSource *src = NULL;
        LnvMediaAudioTrackInfo ti;
        qa_wr_be32_(file + mdhd + 20u, 44100u * k[i].ticks); /* time scale */
        qa_wr_be32_(file + mdhd + 24u, 44100u * k[i].ticks); /* duration */
        sz = oa_mp4_set_edit_(file, sz, k[i].version, k[i].length > 0u ? k[i].length : k[i].frames, k[i].media_time);
        if (oa_open_m4a_(ctx, file, sz, &src)) {
            LNV_CHECK_EQ_INT(lnv_media_source_audio_track_info(src, 0u, &ti), LNV_OK);
            LNV_CHECK_EQ_U64(ti.total_frames, k[i].frames);
#if defined(_WIN32) || defined(__APPLE__)
            {
                LnvMediaAudioDecoder *dec = oa_f32_decoder_(src);
                OaDecoded_ d = oa_decode_f32_(dec, 1u);
                uint64_t first = OA_M4A_FRAMES - k[i].frames;
                LNV_CHECK_EQ_INT(d.end, LNV_OK);
                LNV_CHECK_EQ_U64(d.frames, k[i].frames);
                if (d.frames > 0u) LNV_CHECK_NEAR(d.pcm[0], oa_sweep_(first), 1.0e-4);
                if (d.frames > 700u) LNV_CHECK_NEAR(d.pcm[700], oa_sweep_(first + 700u), 1.0e-4);
                free(d.pcm);
                lnv_media_audio_decoder_destroy(dec);
            }
#endif
            lnv_media_source_destroy(src);
        }
        free(file);
    }
    lnv_context_destroy(ctx);
}

/* The edit list becomes: nothing for `empty`, then the track from `start` on for `length` (both in units of the movie),
 * and those units become 1/movie_rate s. moov comes after the audio data, so no offset changes. */
static size_t oa_mp4_set_blank_(uint8_t *f, size_t size, uint32_t movie_rate, uint32_t empty, uint32_t length, uint32_t start)
{
    OaMp4Boxes_ b = oa_mp4_boxes_(f, size);
    const size_t mvhd = oa_find_box_(f, b.moov + 8u, b.trak, "mvhd");
    memmove(f + b.elst + 40u, f + b.elst + 28u, size - b.elst - 28u);
    qa_wr_be32_(f + b.moov, (uint32_t)oa_box_size_(f, b.moov) + 12u);
    qa_wr_be32_(f + b.trak, (uint32_t)oa_box_size_(f, b.trak) + 12u);
    qa_wr_be32_(f + b.edts, 48u);
    qa_wr_be32_(f + b.elst, 40u);
    f[b.elst + 8u] = 0u;
    qa_wr_be32_(f + b.elst + 12u, 2u);
    qa_wr_be32_(f + b.elst + 16u, empty);
    qa_wr_be32_(f + b.elst + 20u, UINT32_MAX);
    qa_wr_be32_(f + b.elst + 24u, 0x00010000u);
    qa_wr_be32_(f + b.elst + 28u, length);
    qa_wr_be32_(f + b.elst + 32u, start);
    qa_wr_be32_(f + b.elst + 36u, 0x00010000u);
    qa_wr_be32_(f + mvhd + 20u, movie_rate);
    return size + 12u;
}

/* Put mvhd behind the track. */
static void oa_mp4_mvhd_last_(uint8_t *f, size_t size)
{
    OaMp4Boxes_ b = oa_mp4_boxes_(f, size);
    uint8_t mvhd[256];
    const size_t from = oa_find_box_(f, b.moov + 8u, b.trak, "mvhd"), n = oa_box_size_(f, from);
    const size_t end = b.trak + oa_box_size_(f, b.trak);
    LNV_REQUIRE(n <= sizeof(mvhd) && from + n <= b.trak);
    memcpy(mvhd, f + from, n);
    memmove(f + from, f + from + n, end - from - n);
    memcpy(f + end - n, mvhd, n);
}

/* What iTunes writes about the samples that the encoder has added. */
static size_t oa_mp4_add_itunsmpb_(uint8_t *f, size_t size, uint32_t delay, uint32_t padding, uint32_t frames)
{
    const size_t moov = oa_mp4_boxes_(f, size).moov;
    uint8_t *p = f + size;
    uint8_t *const udta = p, *const meta = p + 8u, *const ilst = p + 20u, *const item = p + 28u;
    char text[96];
    size_t n;
    LNV_CHECK_EQ_U64(moov + oa_box_size_(f, moov), size);
    memset(p, 0, 512u);
    memcpy(udta + 4u, "udta", 4u);
    memcpy(meta + 4u, "meta", 4u);
    memcpy(ilst + 4u, "ilst", 4u);
    memcpy(item + 4u, "----", 4u);
    p = item + 8u;
    qa_wr_be32_(p, 28u); memcpy(p + 4u, "mean", 4u); memcpy(p + 12u, "com.apple.iTunes", 16u); p += 28u;
    qa_wr_be32_(p, 20u); memcpy(p + 4u, "name", 4u); memcpy(p + 12u, "iTunSMPB", 8u); p += 20u;
    n = (size_t)snprintf(text, sizeof(text), " 00000000 %08X %08X %016X 00000000 00000000", (unsigned)delay, (unsigned)padding, (unsigned)frames);
    qa_wr_be32_(p, (uint32_t)(16u + n)); memcpy(p + 4u, "data", 4u); p[11] = 1u; memcpy(p + 16u, text, n); p += 16u + n;
    qa_wr_be32_(udta, (uint32_t)(p - udta));
    qa_wr_be32_(meta, (uint32_t)(p - meta));
    qa_wr_be32_(ilst, (uint32_t)(p - ilst));
    qa_wr_be32_(item, (uint32_t)(p - item));
    qa_wr_be32_(f + moov, (uint32_t)(oa_box_size_(f, moov) + (size_t)(p - udta)));
    return (size_t)(p - f);
}

/* AAC without an edit list. The system must neither leave out what it thinks the encoder has added, nor give more at the
 * end than the track says. */
static void test_media_m4a_without_edit_list(void)
{
    LnvContext *ctx = tmed_ctx_create_();
    uint32_t n, i;
    for (n = 0u; n < 3u; n++) {
        const uint32_t delay = n == 1u ? 1024u : n == 2u ? 60000u : 0u; /* in iTunSMPB; the last is more than there is */
        const int failed = lnv_test_current_failed();
        size_t sz = 0u;
        uint8_t *file = oa_load_fixture_("chirp_aac_44100.m4a", &sz);
        const OaMp4Boxes_ b = oa_mp4_boxes_(file, sz);
        LnvMediaSource *src = NULL;
        if (n == 0u) qa_wr_be32_(file + b.mdhd + 24u, 45480u); /* the last packet is not full */
        else sz = oa_mp4_add_itunsmpb_(file, sz, delay, 0u, OA_M4A_FRAMES);
        memcpy(file + b.edts + 4u, "free", 4u);
        if (oa_open_m4a_(ctx, file, sz, &src)) {
            LnvMediaAudioTrackInfo ti;
            LnvMediaAudioDecoder *dec = oa_f32_decoder_(src);
            OaDecoded_ all = oa_decode_f32_(dec, 1u);
            const uint32_t total = n == 0u ? 45480u : OA_M4A_FRAMES;
            uint64_t actual = 0u;
            float pcm[64];
            uint32_t got = 1u;
            LNV_CHECK_EQ_INT(lnv_media_source_audio_track_info(src, 0u, &ti), LNV_OK);
            LNV_CHECK_EQ_U64(ti.total_frames, total);
            LNV_CHECK_EQ_INT(all.end, LNV_OK);
            if (n == 0u) LNV_CHECK(all.frames >= total && all.frames < total + 1024u);
            else LNV_CHECK_EQ_U64(all.frames, n == 1u ? total : 0u);
            for (i = 4096u; n < 2u && i < 40000u && i < all.frames; i++) { /* the sound itself starts at 1024 */
                const float want = oa_sweep_((uint64_t)i + delay - 1024u);
                if (fabsf(all.pcm[i] - want) > 0.02f) {
                    printf("  frame %u\n", (unsigned)i);
                    LNV_CHECK_NEAR(all.pcm[i], want, 0.02);
                    break;
                }
            }
            LNV_CHECK_EQ_INT(lnv_media_audio_decoder_seek(dec, UINT64_MAX, LNV_MEDIA_SEEK_EXACT, &actual), LNV_OK);
            LNV_CHECK_EQ_U64(actual, total);
            LNV_CHECK_EQ_INT(lnv_media_audio_decoder_read_frames(dec, pcm, 64u, &got), LNV_OK);
            LNV_CHECK_EQ_INT(got, 0u);
            LNV_CHECK_EQ_INT(lnv_media_audio_decoder_seek(dec, 20000u, LNV_MEDIA_SEEK_EXACT, &actual), LNV_OK);
            LNV_CHECK_EQ_U64(actual, 20000u);
            LNV_CHECK_EQ_INT(lnv_media_audio_decoder_read_frames(dec, pcm, 64u, &got), LNV_OK);
            LNV_CHECK_EQ_INT(got, n < 2u ? 64u : 0u);
            for (i = 0u; i < got && 20000u + i < all.frames; i++) LNV_CHECK_NEAR(pcm[i], all.pcm[20000u + i], 1.0e-4);
            free(all.pcm);
            lnv_media_audio_decoder_destroy(dec);
            lnv_media_source_destroy(src);
        }
        if (lnv_test_current_failed() != failed) printf("  in case %u\n", (unsigned)n);
        free(file);
    }
    lnv_context_destroy(ctx);
}

/* An edit list for a file without one: `length` (units of the movie) from `start` on (units of the track). The space
 * comes from the `free` box behind moov, so that the audio data stays where it is. */
static void oa_mp4_insert_edit_(uint8_t *f, size_t size, uint32_t length, uint32_t start)
{
    const size_t moov = oa_find_box_(f, 0u, size, "moov"), spare = oa_find_box_(f, 0u, size, "free");
    const size_t trak = oa_find_box_(f, moov + 8u, moov + oa_box_size_(f, moov), "trak");
    const uint32_t left = (uint32_t)oa_box_size_(f, spare) - 36u;
    LNV_REQUIRE(spare == moov + oa_box_size_(f, moov) && left >= 8u && left < 65536u);
    memmove(f + trak + 8u + 36u, f + trak + 8u, spare - trak - 8u);
    memset(f + trak + 8u, 0, 36u);
    qa_wr_be32_(f + trak + 8u, 36u); memcpy(f + trak + 12u, "edts", 4u);
    qa_wr_be32_(f + trak + 16u, 28u); memcpy(f + trak + 20u, "elst", 4u);
    qa_wr_be32_(f + trak + 28u, 1u);
    qa_wr_be32_(f + trak + 32u, length);
    qa_wr_be32_(f + trak + 36u, start);
    qa_wr_be32_(f + trak + 40u, 0x00010000u);
    qa_wr_be32_(f + trak, (uint32_t)oa_box_size_(f, trak) + 36u);
    qa_wr_be32_(f + moov, (uint32_t)oa_box_size_(f, moov) + 36u);
    qa_wr_be32_(f + spare + 36u, left);
    memcpy(f + spare + 40u, "free", 4u);
}

static size_t oa_find_bytes_(const uint8_t *f, size_t size, const void *what, size_t n)
{
    size_t i;
    for (i = 0u; i + n <= size; i++) {
        if (memcmp(f + i, what, n) == 0) return i;
    }
    LNV_CHECK(false); /* the file has it */
    return 0u;
}

/* KI-365. The header of HE-AAC can say half the rate. What it says about the delay and the length is in frames of that
 * rate, while the decoder gives twice as many. */
static void test_media_m4a_half_rate_header(void)
{
    /* AudioSpecificConfig: AAC-LC, 22050 Hz, mono, and then SBR, 44100 Hz. */
    static const uint8_t k_config[5] = { 0x13u, 0x88u, 0x56u, 0xE5u, 0xA0u };
    static const uint8_t k_no_sbr[5] = { 0x13u, 0x88u, 0u, 0u, 0u };            /* a decoder has to find out */
    static const uint8_t k_first[5] = { 0x2Bu, 0x8Au, 0x08u, 0x00u, 0x00u };    /* the same the other way round */
    static const uint8_t k_first_ps[5] = { 0xEBu, 0x8Au, 0x08u, 0x00u, 0x00u }; /* and with PS: a decoder gives stereo */
    static const char k_half[] = "00000840 0000059E 0000000000005622";          /* iTunSMPB: 2112, 1438, 22050 */
    static const struct {
        const char    *what;
        const uint8_t *config;
        const char    *smpb;       /* NULL: an edit list instead */
        bool           full_scale; /* the times of the track count the frames with SBR */
        bool           unknown;    /* the track does not say how long it is */
        uint32_t       frames;     /* at 44100 Hz */
    } k[] = {
        { "as it is", k_config, k_half, false, false, 44100u },
        { "an edit list", k_config, NULL, false, false, 44100u },
        { "the rate is not in the header at all", k_no_sbr, k_half, false, false, 44100u },
        { "that and an edit list", k_no_sbr, NULL, false, false, 44100u },
        { "SBR comes first", k_first, k_half, false, false, 44100u },
        { "SBR and PS come first", k_first_ps, k_half, false, false, 44100u },
        { "nothing to leave out at the end", k_config, "00000840 00000000 0000000000005BC0", false, false, 46976u },
        { "units of the full rate", k_config, k_half, true, false, 44100u },
        { "iTunSMPB in them, too", k_config, "00001080 00000B3C 000000000000AC44", true, false, 44100u },
        { "iTunSMPB alone in them", k_config, "00001080 00000B3C 000000000000AC44", false, false, 44100u },
        { "all in them, but the length is not known", k_config, "00001080 00000B3C 000000000000AC44", true, true, 44100u },
        { "all in them, iTunSMPB without a length: to the end", k_config, "00001080 00000B3C 0000000000000000", true, false, 46976u }
    };
    LnvContext *ctx = tmed_ctx_create_();
    uint32_t n, i, m;
    for (n = 0u; n < LNV_ARRAY_COUNT(k); n++) {
        const int failed = lnv_test_current_failed();
        const bool said = k[n].config != k_no_sbr;
        size_t sz = 0u;
        uint8_t *file = oa_load_fixture_("chirp_heaac_44100.m4a", &sz);
        LnvMediaSource *src = NULL;
        memcpy(file + oa_find_bytes_(file, sz, k_config, 5u), k[n].config, 5u);
        if (k[n].full_scale) {
            const size_t mdhd = oa_find_bytes_(file, sz, "mdhd", 4u), stts = oa_find_bytes_(file, sz, "stts", 4u);
            qa_wr_be32_(file + mdhd + 16u, 44100u);
            qa_wr_be32_(file + mdhd + 20u, k[n].unknown ? 0xFFFFFFFFu : 2u * 25600u);
            qa_wr_be32_(file + stts + 16u, 2048u);
        }
        if (k[n].smpb == NULL) {
            file[oa_find_bytes_(file, sz, "iTunSMPB", 8u)] = 'x';
            oa_mp4_insert_edit_(file, sz, 22050u, 2112u);
        } else {
            memcpy(file + oa_find_bytes_(file, sz, k_half, sizeof(k_half) - 1u), k[n].smpb, sizeof(k_half) - 1u);
        }
        if (oa_open_m4a_(ctx, file, sz, &src)) {
            LnvMediaAudioTrackInfo ti;
            LnvAudioSpec spec;
            LnvMediaAudioDecoder *dec = oa_f32_decoder_(src);
            OaDecoded_ all;
            uint32_t frames, step;
            LNV_CHECK_EQ_INT(lnv_media_audio_decoder_spec(dec, &spec), LNV_OK);
            LNV_CHECK_EQ_INT(lnv_media_source_audio_track_info(src, 0u, &ti), LNV_OK);
            LNV_CHECK_NEAR((double)ti.duration_ns, (double)k[n].frames / 44100.0 * 1.0e9, 2.0);
            if (said) {
                LNV_CHECK_EQ_U64(ti.native_spec.sample_rate, 44100u);
                LNV_CHECK_EQ_U64(ti.native_spec.channels, k[n].config == k_first_ps ? 2u : 1u);
                LNV_CHECK_EQ_U64(ti.total_frames, k[n].frames);
                LNV_CHECK_EQ_U64(spec.sample_rate, 44100u);
            }
            LNV_CHECK(spec.sample_rate == 44100u || spec.sample_rate == 22050u);
            printf("  %s: %u Hz, %u channels\n", k[n].what, (unsigned)spec.sample_rate, (unsigned)spec.channels);
            step = 44100u / spec.sample_rate;
            frames = k[n].frames / step;
            all = oa_decode_f32_(dec, spec.channels);
            LNV_CHECK_EQ_INT(all.end, LNV_OK);
            LNV_CHECK_EQ_U64(all.frames, frames);
            for (i = 4096u; i < 44100u / step - 4096u && i < all.frames; i++) {
                const float want = oa_sweep_((uint64_t)i * step);
                if (fabsf(all.pcm[i * spec.channels] - want) > 0.05f) {
                    printf("  frame %u\n", (unsigned)i);
                    LNV_CHECK_NEAR(all.pcm[i * spec.channels], want, 0.05);
                    break;
                }
            }
            for (i = 0u; i < 6u; i++) {
                static const uint32_t k_at[6] = { 700u, 300u, 0u, 900u, 995u, 1000u }; /* in 1/1000 of the length */
                const uint32_t to = (uint32_t)((uint64_t)frames * k_at[i] / 1000u);
                float pcm[512 * 2];
                uint64_t actual = 0u;
                uint32_t got = 0u;
                LNV_CHECK_EQ_INT(lnv_media_audio_decoder_seek(dec, to, LNV_MEDIA_SEEK_EXACT, &actual), LNV_OK);
                LNV_CHECK_EQ_U64(actual, to);
                LNV_CHECK_EQ_INT(lnv_media_audio_decoder_read_frames(dec, pcm, 512u, &got), LNV_OK);
                LNV_CHECK_EQ_INT(got, frames - to < 512u ? frames - to : 512u);
                for (m = 0u; m < got && to + m < all.frames; m++) {
                    const float want = all.pcm[(to + m) * spec.channels];
                    if (fabsf(pcm[m * spec.channels] - want) > 0.03f) {
                        printf("  seek to %u, frame +%u\n", (unsigned)to, (unsigned)m);
                        LNV_CHECK_NEAR(pcm[m * spec.channels], want, 0.03);
                        break;
                    }
                }
            }
            free(all.pcm);
            lnv_media_audio_decoder_destroy(dec);
            lnv_media_source_destroy(src);
        }
        if (lnv_test_current_failed() != failed) printf("  in case %u: %s\n", (unsigned)n, k[n].what);
        free(file);
    }
    lnv_context_destroy(ctx);
}

/* KI-324. The sound of a track begins later than the file: until then there is silence, and positions count it. */
static void test_media_m4a_blank_at_the_start(void)
{
    /* In frames, except that `movie_rate` is the unit of the edit list. `cut`: of the sweep. */
    static const struct {
        const char *name;
        uint32_t movie_rate, empty, start, length; /* what the edit list says */
        uint32_t smpb;                             /* also iTunSMPB, with as many frames; 0: no */
        bool     mvhd_last;
        uint32_t blank, cut, frames;               /* what is heard */
    } k[] = {
        { "alac", 44100u, 10000u, 0u, 44100u, 0u, false, 10000u, 0u, 44100u },
        { "alac", 44100u, 30001u, 12000u, 20000u, 0u, false, 30001u, 12000u, 20000u },
        { "alac", 44100u, 1u, 0u, 0u, 0u, false, 1u, 0u, 44100u },
        { "alac", 600u, 312u, 11025u, 300u, 0u, true, 22932u, 11025u, 22050u },
        { "alac", 1000u, 100u, 88200u, 500u, 0u, false, 0u, 0u, 44100u }, /* starts behind the end: damaged */
        { "aac", 44100u, 22050u, 1024u, 44100u, 0u, false, 22050u, 0u, 44100u },
        { "aac", 44100u, 100000u, 21024u, 22000u, 0u, false, 100000u, 20000u, 22000u },
        { "aac", 1000u, 0u, 0u, 1024u, 44100u, false, 0u, 0u, 44100u }, /* with what the encoder has added: iTunSMPB is right */
        { "aac", 1000u, 520u, 1024u, 1000u, 44100u, true, 22932u, 0u, 44100u },
        { "aac", 1000u, 0u, 1024u, 999u, 44100u, false, 0u, 0u, 44100u },      /* no cut, but rounding */
        { "aac", 1000u, 100u, 21024u, 0u, 44100u, false, 4410u, 20000u, 24100u }, /* cut at the start */
        { "aac", 1000u, 100u, 1024u, 500u, 44100u, false, 4410u, 0u, 22050u }     /* at the end */
    };
    LnvContext *ctx = tmed_ctx_create_();
    uint32_t n, i;
    for (n = 0u; n < sizeof(k) / sizeof(k[0]); n++) {
        const bool aac = strcmp(k[n].name, "aac") == 0;
        const float tolerance = aac ? 0.02f : 1.0e-4f;
        const uint32_t total = k[n].blank + k[n].frames;
        const uint32_t targets[] = { 0u, k[n].blank / 2u, k[n].blank > 600u ? k[n].blank - 600u : 0u, k[n].blank,
                                     k[n].blank + 1u, k[n].blank + 9000u, 3u, total - 1000u };
        const int failed = lnv_test_current_failed();
        size_t sz = 0u;
        uint8_t *file = oa_load_fixture_(aac ? "chirp_aac_44100.m4a" : "chirp_alac_44100.m4a", &sz);
        LnvMediaSource *src = NULL;
        sz = oa_mp4_set_blank_(file, sz, k[n].movie_rate, k[n].empty, k[n].length, k[n].start);
        if (k[n].mvhd_last) oa_mp4_mvhd_last_(file, sz);
        if (k[n].smpb > 0u) sz = oa_mp4_add_itunsmpb_(file, sz, 1024u, 0u, k[n].smpb);
        if (oa_open_m4a_(ctx, file, sz, &src)) {
            LnvMediaAudioTrackInfo ti;
            LnvMediaAudioDecoder *dec = oa_f32_decoder_(src);
            OaDecoded_ all = oa_decode_f32_(dec, 1u);
            uint64_t actual = 0u;
            float pcm[1000];
            uint32_t got = 1u, m;
            LNV_CHECK_EQ_INT(lnv_media_source_audio_track_info(src, 0u, &ti), LNV_OK);
            LNV_CHECK_EQ_U64(ti.total_frames, total);
            LNV_CHECK_NEAR((double)ti.duration_ns, total / 44100.0 * 1e9, 2.0);
            LNV_CHECK_EQ_INT(all.end, LNV_OK);
            LNV_CHECK_EQ_U64(all.frames, total);
            for (i = 0u; i < k[n].blank && i < all.frames && all.pcm[i] == 0.0f; i++) { }
            LNV_CHECK_EQ_U64(i, k[n].blank);
            /* AAC needs a while after its start; the end of the fixture is not exact either */
            for (i = aac ? 2048u : 0u; i < k[n].frames - (aac ? 2048u : 0u) && k[n].blank + i < all.frames; i++) {
                const float want = oa_sweep_((uint64_t)k[n].cut + i);
                if (fabsf(all.pcm[k[n].blank + i] - want) > tolerance) {
                    printf("  frame %u of the sound\n", (unsigned)i);
                    LNV_CHECK_NEAR(all.pcm[k[n].blank + i], want, tolerance);
                    break;
                }
            }
            for (i = 0u; i < sizeof(targets) / sizeof(targets[0]); i++) {
                uint32_t at = 0u;
                LNV_CHECK_EQ_INT(lnv_media_audio_decoder_seek(dec, targets[i], LNV_MEDIA_SEEK_EXACT, &actual), LNV_OK);
                LNV_CHECK_EQ_U64(actual, targets[i]);
                while (at < 1000u) { /* a read may end with the silence */
                    LNV_CHECK_EQ_INT(lnv_media_audio_decoder_read_frames(dec, pcm + at, 1000u - at, &got), LNV_OK);
                    if (got == 0u) break;
                    at += got;
                }
                LNV_CHECK_EQ_INT(at, 1000u);
                for (m = 0u; m < at && targets[i] + m < all.frames; m++) {
                    if (fabsf(pcm[m] - all.pcm[targets[i] + m]) > 1.0e-4f) {
                        printf("  seek to %u, frame +%u\n", (unsigned)targets[i], (unsigned)m);
                        LNV_CHECK_NEAR(pcm[m], all.pcm[targets[i] + m], 1.0e-4);
                        break;
                    }
                }
            }
            LNV_CHECK_EQ_INT(lnv_media_audio_decoder_seek(dec, UINT64_MAX, LNV_MEDIA_SEEK_EXACT, &actual), LNV_OK);
            LNV_CHECK_EQ_U64(actual, total);
            LNV_CHECK_EQ_INT(lnv_media_audio_decoder_read_frames(dec, pcm, 64u, &got), LNV_OK);
            LNV_CHECK_EQ_INT(got, 0u);
            free(all.pcm);
            lnv_media_audio_decoder_destroy(dec);
            lnv_media_source_destroy(src);
        }
        if (lnv_test_current_failed() != failed) printf("  in case %u\n", (unsigned)n);
        free(file);
    }
    lnv_context_destroy(ctx);
}

/* A blank so long that it cannot be counted: the sound plays as if there were no edit list. */
static void test_media_m4a_blank_without_end(void)
{
    /* No number of frames; one; the largest of 32 bits, which careless writers leave: 49 days here */
    static const uint64_t empty[] = { UINT64_MAX, UINT64_MAX / 45u, UINT32_MAX };
    LnvContext *ctx = tmed_ctx_create_();
    uint32_t i;
    for (i = 0u; i < 3u; i++) {
        size_t sz = 0u, n;
        uint8_t *file = oa_load_fixture_("chirp_alac_44100.m4a", &sz);
        LnvMediaSource *src = NULL;
        LnvMediaAudioTrackInfo ti;
        OaMp4Boxes_ b;
        sz = oa_mp4_set_blank_(file, sz, 1000u, UINT32_MAX, 0u, 0u);
        /* The same in the version of the box with 64 bits, where the blank is that long. */
        b = oa_mp4_boxes_(file, sz);
        memmove(file + b.elst + 56u, file + b.elst + 40u, sz - b.elst - 40u);
        for (n = 0u; n < 3u; n++) {
            const size_t at = n == 0u ? b.moov : (n == 1u ? b.trak : b.edts);
            qa_wr_be32_(file + at, (uint32_t)oa_box_size_(file, at) + 16u);
        }
        qa_wr_be32_(file + b.elst, 56u);
        file[b.elst + 8u] = 1u;
        qa_wr_be64_(file + b.elst + 16u, empty[i]);
        qa_wr_be64_(file + b.elst + 24u, UINT64_MAX);
        qa_wr_be32_(file + b.elst + 32u, 0x00010000u);
        qa_wr_be64_(file + b.elst + 36u, 0u);
        qa_wr_be64_(file + b.elst + 44u, 0u);
        qa_wr_be32_(file + b.elst + 52u, 0x00010000u);
        if (oa_open_m4a_(ctx, file, sz + 16u, &src)) {
            LNV_CHECK_EQ_INT(lnv_media_source_audio_track_info(src, 0u, &ti), LNV_OK);
            LNV_CHECK_EQ_U64(ti.total_frames, 44100u);
            lnv_media_source_destroy(src);
        }
        free(file);
    }
    lnv_context_destroy(ctx);
}

/* A day of silence takes no memory. */
static void test_media_m4a_long_blank(void)
{
    const uint32_t blank = 86400u * 44100u;
    QaTrackCtx_ t;
    LnvMediaSource *src = NULL;
    size_t sz = 0u;
    uint8_t *file = oa_load_fixture_("chirp_alac_44100.m4a", &sz);
    qa_track_ctx_init_(&t);
    sz = oa_mp4_set_blank_(file, sz, 44100u, blank, 44100u, 0u);
    if (oa_open_m4a_(t.ctx, file, sz, &src)) {
        LnvMediaAudioDecoder *dec = oa_f32_decoder_(src);
        LnvAllocStats st;
        float pcm[700];
        uint32_t got = 0u, i;
        for (i = 0u; i < 100u; i++) {
            LNV_CHECK_EQ_INT(lnv_media_audio_decoder_read_frames(dec, pcm, 700u, &got), LNV_OK);
            LNV_CHECK_EQ_INT(got, 700u);
        }
        LNV_CHECK_EQ_INT(lnv_media_audio_decoder_seek(dec, blank + 300u, LNV_MEDIA_SEEK_EXACT, NULL), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_media_audio_decoder_read_frames(dec, pcm, 700u, &got), LNV_OK);
        LNV_CHECK_EQ_INT(got, 700u);
        for (i = 0u; i < 700u; i += 233u) LNV_CHECK_NEAR(pcm[i], oa_sweep_(300u + i), 1.0e-4);
        lnv_tracking_allocator_stats(&t.tracker, &st);
        LNV_CHECK(st.peak_bytes < (uint64_t)(4u * 1024u * 1024u));
        lnv_media_audio_decoder_destroy(dec);
        lnv_media_source_destroy(src);
    }
    free(file);
    qa_track_ctx_destroy_(&t);
}

/* The sample rate field of an MP4 track has 16 bits. Some writers put 96 or 192 kHz into it and lose the top
   bits; the time scale still has the whole number. */
static void test_media_m4a_high_sample_rate(void)
{
    static const uint32_t rates[3] = { 96000u, 192000u, 48000u };
    LnvContext *ctx = tmed_ctx_create_();
    uint32_t i;
    for (i = 0u; i < 3u; i++) {
        size_t sz = 0u;
        uint8_t *file = oa_load_fixture_("chirp_alac_44100.m4a", &sz);
        OaMp4Boxes_ b = oa_mp4_boxes_(file, sz);
        LnvMediaSource *src = NULL;
        LnvMediaAudioTrackInfo ti;
        qa_wr_be32_(file + b.mdhd + 20u, rates[i]); /* time scale */
        qa_wr_be32_(file + b.mdhd + 24u, rates[i]); /* duration: 1 s, as in the edit list */
        qa_wr_be32_(file + b.stsd + 48u, rates[i] << 16);
        if (oa_open_m4a_(ctx, file, sz, &src)) {
            LNV_CHECK_EQ_INT(lnv_media_source_audio_track_info(src, 0u, &ti), LNV_OK);
            LNV_CHECK_EQ_INT(ti.native_spec.sample_rate, rates[i]);
            LNV_CHECK_EQ_U64(ti.total_frames, rates[i]);
            LNV_CHECK_EQ_INT(ti.duration_ns, 1000000000);
            lnv_media_source_destroy(src);
        }
        free(file);
    }
    lnv_context_destroy(ctx);
}

/* KI-389: ffmpeg writes a `btrt` box after the `alac` magic cookie inside `stsd` for `.mp4` ALAC;
 * Windows Media Foundation rejects it unless `btrt` is hidden as `free`. */
static void test_media_m4a_alac_with_btrt(void)
{
    static const uint8_t k_btrt[20] = {
        0x00u, 0x00u, 0x00u, 0x14u, 'b', 't', 'r', 't',
        0x00u, 0x00u, 0x10u, 0x00u, 0x00u, 0x04u, 0xE2u, 0x00u,
        0x00u, 0x03u, 0xA9u, 0x80u
    };
    LnvContext *ctx = tmed_ctx_create_();
    size_t sz = 0u;
    uint8_t *file = oa_load_fixture_("chirp_alac_44100.m4a", &sz);
    const size_t moov = oa_find_box_(file, 0u, sz, "moov");
    const size_t trak = oa_find_box_(file, moov + 8u, moov + oa_box_size_(file, moov), "trak");
    const size_t mdia = oa_find_box_(file, trak + 8u, trak + oa_box_size_(file, trak), "mdia");
    const size_t minf = oa_find_box_(file, mdia + 8u, mdia + oa_box_size_(file, mdia), "minf");
    const size_t stbl = oa_find_box_(file, minf + 8u, minf + oa_box_size_(file, minf), "stbl");
    const size_t stsd = oa_find_box_(file, stbl + 8u, stbl + oa_box_size_(file, stbl), "stsd");
    const size_t alac = stsd + 16u;
    const size_t alac_sz = oa_box_size_(file, alac);
    const size_t insert_at = alac + alac_sz;
    LnvMediaSource *src = NULL;

    LNV_REQUIRE(sz + sizeof(k_btrt) < 65536u);
    LNV_REQUIRE(memcmp(file + alac + 4u, "alac", 4u) == 0);
    /* Mirror ffmpeg's default `.mp4` ftyp + `btrt` after the inner `alac` box. */
    memcpy(file + 8u, "isom", 4u);
    memmove(file + insert_at + sizeof(k_btrt), file + insert_at, sz - insert_at);
    memcpy(file + insert_at, k_btrt, sizeof(k_btrt));
    qa_wr_be32_(file + alac, (uint32_t)(alac_sz + sizeof(k_btrt)));
    qa_wr_be32_(file + stsd, (uint32_t)(oa_box_size_(file, stsd) + sizeof(k_btrt)));
    qa_wr_be32_(file + stbl, (uint32_t)(oa_box_size_(file, stbl) + sizeof(k_btrt)));
    qa_wr_be32_(file + minf, (uint32_t)(oa_box_size_(file, minf) + sizeof(k_btrt)));
    qa_wr_be32_(file + mdia, (uint32_t)(oa_box_size_(file, mdia) + sizeof(k_btrt)));
    qa_wr_be32_(file + trak, (uint32_t)(oa_box_size_(file, trak) + sizeof(k_btrt)));
    qa_wr_be32_(file + moov, (uint32_t)(oa_box_size_(file, moov) + sizeof(k_btrt)));
    sz += sizeof(k_btrt);

    if (oa_open_m4a_(ctx, file, sz, &src)) {
        LnvMediaAudioDecoder *dec = NULL;
        LnvMediaAudioDecoderDesc dd = lnv_media_audio_decoder_desc_default();
        dd.output_format = LNV_AUDIO_FMT_F32;
        LNV_CHECK_EQ_INT(lnv_media_audio_decoder_create(src, &dd, &dec), LNV_OK);
        if (dec != NULL) {
            OaDecoded_ all = oa_decode_f32_(dec, 1u);
            float pcm[256];
            uint64_t actual = 0u;
            uint32_t got = 0u, i;
            LNV_CHECK_EQ_INT(all.end, LNV_OK);
            LNV_CHECK_EQ_U64(all.frames, OA_M4A_FRAMES);
            for (i = 0u; i < OA_M4A_FRAMES && i < all.frames; i += 997u) {
                LNV_CHECK_NEAR(all.pcm[i], oa_sweep_(i), 1.0e-4);
            }
            LNV_CHECK_EQ_INT(lnv_media_audio_decoder_seek(dec, 20000u, LNV_MEDIA_SEEK_EXACT, &actual), LNV_OK);
            LNV_CHECK_EQ_U64(actual, 20000u);
            LNV_CHECK_EQ_INT(lnv_media_audio_decoder_read_frames(dec, pcm, 256u, &got), LNV_OK);
            LNV_CHECK_EQ_INT(got, 256u);
            for (i = 0u; i < got && 20000u + i < all.frames; i += 37u) {
                LNV_CHECK_NEAR(pcm[i], all.pcm[20000u + i], 1.0e-4);
            }
            free(all.pcm);
            lnv_media_audio_decoder_destroy(dec);
        }
        lnv_media_source_destroy(src);
    }
    free(file);
    lnv_context_destroy(ctx);
}

/* KI-325: an M4A with a 0.5 s gap in `stts` must convert sample timestamps to frame numbers
 * via the sample table rather than a fixed offset, so seeking after the gap matches sequential playback. */
static void test_media_m4a_stts_gap_seek(void)
{
    static const struct {
        const char *name;
        uint32_t    entries[4][2]; /* (count, delta) */
        uint32_t    entry_count;
        uint32_t    orig_stts_size;
    } k[2] = {
        { "chirp_aac_44100.m4a",
          { { 5u, 1024u }, { 1u, 1024u + 22050u }, { 39u, 1024u }, { 0u, 0u } },
          3u, 24u },
        { "chirp_alac_44100.m4a",
          { { 1u, 4096u }, { 1u, 4096u + 22050u }, { 8u, 4096u }, { 1u, 3140u } },
          4u, 32u }
    };
    static const uint32_t targets[7] = { 2000u, 10000u, 20000u, 30000u, 36000u, 40000u, 42000u };
    LnvContext *ctx = tmed_ctx_create_();
    uint32_t n, i, m;

    for (n = 0u; n < 2u; ++n) {
        const int failed = lnv_test_current_failed();
        size_t sz = 0u;
        uint8_t *file = oa_load_fixture_(k[n].name, &sz);
        const size_t moov = oa_find_box_(file, 0u, sz, "moov");
        const size_t trak = oa_find_box_(file, moov + 8u, moov + oa_box_size_(file, moov), "trak");
        const size_t mdia = oa_find_box_(file, trak + 8u, trak + oa_box_size_(file, trak), "mdia");
        const size_t minf = oa_find_box_(file, mdia + 8u, mdia + oa_box_size_(file, mdia), "minf");
        const size_t stbl = oa_find_box_(file, minf + 8u, minf + oa_box_size_(file, minf), "stbl");
        const size_t stts = oa_find_box_(file, stbl + 8u, stbl + oa_box_size_(file, stbl), "stts");
        const size_t new_stts_sz = 16u + (size_t)k[n].entry_count * 8u;
        const size_t grow = new_stts_sz - k[n].orig_stts_size;
        LnvMediaSource *src = NULL;

        LNV_REQUIRE(oa_box_size_(file, stts) == k[n].orig_stts_size && sz + grow < 65536u);
        memmove(file + stts + new_stts_sz, file + stts + k[n].orig_stts_size, sz - (stts + k[n].orig_stts_size));
        qa_wr_be32_(file + stts, (uint32_t)new_stts_sz);
        qa_wr_be32_(file + stts + 12u, k[n].entry_count);
        for (i = 0u; i < k[n].entry_count; ++i) {
            qa_wr_be32_(file + stts + 16u + i * 8u, k[n].entries[i][0]);
            qa_wr_be32_(file + stts + 20u + i * 8u, k[n].entries[i][1]);
        }
        qa_wr_be32_(file + stbl, (uint32_t)(oa_box_size_(file, stbl) + grow));
        qa_wr_be32_(file + minf, (uint32_t)(oa_box_size_(file, minf) + grow));
        qa_wr_be32_(file + mdia, (uint32_t)(oa_box_size_(file, mdia) + grow));
        qa_wr_be32_(file + trak, (uint32_t)(oa_box_size_(file, trak) + grow));
        qa_wr_be32_(file + moov, (uint32_t)(oa_box_size_(file, moov) + grow));
        sz += grow;

        if (oa_open_m4a_(ctx, file, sz, &src)) {
            LnvMediaAudioDecoder *dec = oa_f32_decoder_(src);
            OaDecoded_ all = oa_decode_f32_(dec, 1u);
            LNV_CHECK_EQ_INT(all.end, LNV_OK);
            LNV_CHECK_EQ_U64(all.frames, OA_M4A_FRAMES);
            for (i = 0u; i < LNV_ARRAY_COUNT(targets); ++i) {
                float pcm[1000];
                uint64_t actual = 0u;
                uint32_t got = 0u;
                LNV_CHECK_EQ_INT(lnv_media_audio_decoder_seek(dec, targets[i], LNV_MEDIA_SEEK_EXACT, &actual), LNV_OK);
                LNV_CHECK_EQ_U64(actual, targets[i]);
                LNV_CHECK_EQ_INT(lnv_media_audio_decoder_read_frames(dec, pcm, 1000u, &got), LNV_OK);
                LNV_CHECK_EQ_INT(got, 1000u);
                for (m = 0u; m < got && targets[i] + m < all.frames; ++m) {
                    if (fabsf(pcm[m] - all.pcm[targets[i] + m]) > 1.0e-4f) {
                        printf("  %s stts-gap seek to %u, frame +%u\n", k[n].name, (unsigned)targets[i], (unsigned)m);
                        LNV_CHECK_NEAR(pcm[m], all.pcm[targets[i] + m], 1.0e-4);
                        break;
                    }
                }
            }
            free(all.pcm);
            lnv_media_audio_decoder_destroy(dec);
            lnv_media_source_destroy(src);
        }
        if (lnv_test_current_failed() != failed) printf("  in %s\n", k[n].name);
        free(file);
    }
    lnv_context_destroy(ctx);
}

/* A seekable reader that counts what is read. */
typedef struct OaCountReader_ {
    const uint8_t *data;
    size_t size;
    size_t pos;
    size_t total_read;
    bool breaks;         /* reads fail once `reads_left` is used up */
    uint32_t reads_left;
    size_t last_bytes;   /* if not 0, the last read that works returns no more than this */
} OaCountReader_;

static int64_t oa_count_read_(void *user, void *out_buf, size_t bytes)
{
    OaCountReader_ *r = (OaCountReader_ *)user;
    size_t avail = r->size - r->pos;
    size_t take = bytes < avail ? bytes : avail;
    if (r->breaks) {
        if (r->reads_left == 0u) return -1;
        r->reads_left--;
        if (r->reads_left == 0u && r->last_bytes != 0u && take > r->last_bytes) take = r->last_bytes;
    }
    memcpy(out_buf, r->data + r->pos, take);
    r->pos += take;
    r->total_read += take;
    return (int64_t)take;
}

static int64_t oa_count_seek_(void *user, int64_t offset, LnvMediaSeekOrigin origin)
{
    OaCountReader_ *r = (OaCountReader_ *)user;
    int64_t base = origin == LNV_MEDIA_SEEK_SET ? 0 : (int64_t)(origin == LNV_MEDIA_SEEK_CUR ? r->pos : r->size);
    if (base + offset < 0 || base + offset > (int64_t)r->size) return -1;
    r->pos = (size_t)(base + offset);
    return base + offset;
}

static int64_t oa_count_size_(void *user)
{
    return (int64_t)((OaCountReader_ *)user)->size;
}

/* Seek, then compare 3000 frames with the same frames of the sequential decode. */
static void oa_check_mono_seek_(LnvMediaAudioDecoder *dec, const OaDecoded_ *all, uint64_t target)
{
    float pcm[3000];
    uint64_t actual = 0u;
    uint32_t done = 0u;
    uint32_t i;
    LNV_CHECK_EQ_INT(lnv_media_audio_decoder_seek(dec, target, LNV_MEDIA_SEEK_EXACT, &actual), LNV_OK);
    LNV_CHECK_EQ_U64(actual, target);
    while (done < 3000u) {
        uint32_t got = 0u;
        LNV_CHECK_EQ_INT(lnv_media_audio_decoder_read_frames(dec, pcm + done, 3000u - done, &got), LNV_OK);
        if (got == 0u) break;
        done += got;
    }
    LNV_CHECK_EQ_U64(done, all->frames - target < 3000u ? all->frames - target : 3000u);
    for (i = 0u; i < done; i++) {
        if (fabsf(pcm[i] - all->pcm[target + i]) > 1.0e-6f) {
            LNV_CHECK_NEAR(pcm[i], all->pcm[target + i], 1.0e-6f);
            break;
        }
    }
}

/* A seek in a long MP3 file must not decode everything before the target: that takes a second and more, in
   which nothing is heard. Bytes read are counted, because times are not the same on every machine. */
static void test_media_mp3_seek_reads_little(void)
{
    static const uint64_t targets[6] = { 4000000u, 3900001u, 1234567u, 4607000u, 17u, 2500000u };
    enum { REPEATS = 100, FRAMES = 40 * 1152 };
    QaTrackCtx_ t;
    LnvMediaReader mr;
    OaCountReader_ cr;
    LnvMediaSource *src = NULL;
    size_t one_size = 0u;
    uint8_t *one = oa_load_fixture_("chirp_mp3_44100.mp3", &one_size);
    uint8_t *file;
    const size_t info_frame = 182u; /* the first frame has no sound, only the LAME tag */
    size_t part;
    uint32_t i;

    qa_track_ctx_init_(&t);

    /* The 1 s file as it is: the frame a seek reports counts without the encoder delay. */
    LNV_REQUIRE(one_size > info_frame);
    LNV_REQUIRE(lnv_media_source_open_memory(t.ctx, one, one_size, NULL, &src) == LNV_OK);
    {
        LnvMediaAudioDecoder *dec = oa_f32_decoder_(src);
        OaDecoded_ all = oa_decode_f32_(dec, 1u);
        LNV_CHECK_EQ_U64(all.frames, 44100u);
        for (i = 2048u; i < 42000u && i < all.frames; i++) {
            if (fabsf(all.pcm[i] - oa_sweep_(i)) > 0.05f) {
                LNV_CHECK_NEAR(all.pcm[i], oa_sweep_(i), 0.05f);
                break;
            }
        }
        oa_check_mono_seek_(dec, &all, 20000u);
        oa_check_mono_seek_(dec, &all, 1u);
        oa_check_mono_seek_(dec, &all, 43000u);
        oa_check_mono_seek_(dec, &all, 0u);
        free(all.pcm);
        lnv_media_audio_decoder_destroy(dec);
    }
    lnv_media_source_destroy(src);

    /* 104 s without a tag. The frames use the bit reservoir: a frame needs data of up to four before it. */
    part = one_size - info_frame;
    file = (uint8_t *)malloc(part * REPEATS);
    LNV_REQUIRE(file != NULL);
    for (i = 0u; i < REPEATS; i++) memcpy(file + part * i, one + info_frame, part);
    memset(&cr, 0, sizeof(cr));
    cr.data = file;
    cr.size = part * REPEATS;
    memset(&mr, 0, sizeof(mr));
    mr.size = (uint32_t)sizeof(mr);
    mr.read = oa_count_read_;
    mr.seek = oa_count_seek_;
    mr.total_size = oa_count_size_;
    mr.user = &cr;
    LNV_REQUIRE(lnv_media_source_open_reader(t.ctx, &mr, NULL, &src) == LNV_OK);
    {
        LnvMediaAudioDecoder *dec = oa_f32_decoder_(src);
        OaDecoded_ all = oa_decode_f32_(dec, 1u);
        LNV_CHECK_EQ_U64(all.frames, (uint64_t)REPEATS * FRAMES);
        /* Without memory for the table a seek takes longer, but it works. */
        lnv_tracking_allocator_fail_after(&t.tracker, 0);
        oa_check_mono_seek_(dec, &all, 1234567u);
        lnv_tracking_allocator_fail_after(&t.tracker, -1);
        for (i = 0u; i < 6u; i++) {
            cr.total_read = 0u;
            oa_check_mono_seek_(dec, &all, targets[i]);
            if (i == 0u) continue; /* the first seek looks through the file once */
            if (cr.total_read >= cr.size / 8u) {
                printf("  seek to %u read %u of %u bytes\n", (unsigned)targets[i], (unsigned)cr.total_read,
                       (unsigned)cr.size);
            }
            LNV_CHECK(cr.total_read < cr.size / 8u);
        }
        lnv_media_audio_decoder_destroy(dec);
        lnv_media_source_destroy(src);

        /* A medium that goes away at any moment of the first seek, or in the middle of a read: an error, and once
           it is back the seek works. */
        for (i = 0u; i < 1000u; i++) {
            LnvResult seek;
            cr.pos = 0u;
            cr.breaks = false;
            LNV_REQUIRE(lnv_media_source_open_reader(t.ctx, &mr, NULL, &src) == LNV_OK);
            dec = oa_f32_decoder_(src);
            cr.breaks = true;
            cr.reads_left = i / 2u;
            cr.last_bytes = (i & 1u) != 0u ? 5u : 0u;
            seek = lnv_media_audio_decoder_seek(dec, 1234567u, LNV_MEDIA_SEEK_EXACT, NULL);
            LNV_CHECK(seek == LNV_OK || seek == LNV_ERR_IO);
            cr.breaks = false;
            if (i % 16u < 2u || seek == LNV_OK) oa_check_mono_seek_(dec, &all, 1234567u);
            lnv_media_audio_decoder_destroy(dec);
            lnv_media_source_destroy(src);
            if (seek == LNV_OK) break;
        }
        LNV_CHECK(i > 20u && i < 1000u);
        free(all.pcm);
    }
    qa_track_ctx_destroy_(&t);
    free(file);
    free(one);
}

/* KI-314: a spliced MP3 loses bit-reservoir frames right after each cut during sequential decode;
 * the seek table must count decoded samples so seeking lands on the exact same audio. */
static void test_media_mp3_spliced_seek(void)
{
    size_t one_size = 0u;
    uint8_t *one = oa_load_fixture_("chirp_mp3_44100.mp3", &one_size);
    /* Frames 1..3 at [182, 652) leave a small true bit reservoir after real decode, whereas
     * frame 14 at offset 2219 requires >256 bytes of prior reservoir. */
    const size_t low_off = 182u, low_len = 652u - 182u;
    const size_t f14_off = 2219u;
    const size_t tail_len = one_size > f14_off ? one_size - f14_off : 0u;
    const uint32_t splices = 10u;
    size_t total_sz;
    uint8_t *file;
    size_t pos = 0u;
    uint32_t i;
    LnvContext *ctx = tmed_ctx_create_();
    LnvMediaSource *src = NULL;
    LnvMediaAudioTrackInfo ti;
    LnvMediaAudioDecoder *dec;
    OaDecoded_ all;

    LNV_REQUIRE(one != NULL && tail_len > 1000u);
    total_sz = (size_t)splices * (low_len + tail_len);
    file = (uint8_t *)malloc(total_sz);
    LNV_REQUIRE(file != NULL);
    /* Splice directly at MP3 frame boundaries (no zero padding): dr_mp3's header-only scan
     * inflates h->reserv because pcm==NULL skips Huffman consumption, whereas real decoding
     * underflows the reservoir after every splice and drops frames. */
    for (i = 0u; i < splices; ++i) {
        memcpy(file + pos, one + low_off, low_len);
        pos += low_len;
        memcpy(file + pos, one + f14_off, tail_len);
        pos += tail_len;
    }
    total_sz = pos;

    LNV_REQUIRE(lnv_media_source_open_memory(ctx, file, total_sz, NULL, &src) == LNV_OK);
    LNV_CHECK_EQ_INT(lnv_media_source_audio_track_info(src, 0u, &ti), LNV_OK);
    dec = oa_f32_decoder_(src);
    all = oa_decode_f32_(dec, 1u);
    LNV_CHECK_EQ_INT(all.end, LNV_OK);
    /* Confirm this splice actually dropped bit-reservoir frames compared to the header frame count. */
    LNV_CHECK(all.frames > 44100u * 4u);
    LNV_CHECK(all.frames < ti.total_frames);

    /* Seek across early, middle, late, and end positions: each must match sequential decode bit-for-bit. */
    {
        const uint64_t targets[] = {
            all.frames * 3u / 4u,
            all.frames / 2u,
            all.frames / 4u,
            all.frames - 3500u,
            12345u,
            all.frames - 100u,
            0u
        };
        for (i = 0u; i < LNV_ARRAY_COUNT(targets); ++i) {
            oa_check_mono_seek_(dec, &all, targets[i]);
        }
    }
    /* Seeking past EOF must clamp cleanly to the actual end and return 0 frames. */
    {
        float pcm[64];
        uint64_t actual = 0u;
        uint32_t got = 1u;
        LNV_CHECK_EQ_INT(lnv_media_audio_decoder_seek(dec, UINT64_MAX, LNV_MEDIA_SEEK_EXACT, &actual), LNV_OK);
        LNV_CHECK_EQ_U64(actual, all.frames);
        LNV_CHECK_EQ_INT(lnv_media_audio_decoder_read_frames(dec, pcm, 64u, &got), LNV_OK);
        LNV_CHECK_EQ_INT(got, 0u);
    }

    free(all.pcm);
    lnv_media_audio_decoder_destroy(dec);
    lnv_media_source_destroy(src);
    free(file);
    free(one);
    lnv_context_destroy(ctx);
}

/* KI-326: raw ADTS `.aac` with wildly varying bitrate must seek accurately via our own seek table
 * instead of Windows Media Foundation's average-bitrate estimate. */
static void test_media_adts_vbr_seek(void)
{
    /* 11-byte ISO 14496-3 mono 44100 Hz AAC-LC silent ADTS frame (3.8 kbps): 7-byte header + 4-byte SCE(max_sfb=0)+END. */
    static const uint8_t k_silent_mono_adts[11] = {
        0xFFu, 0xF1u, 0x50u, 0x40u, 0x01u, 0x7Fu, 0xFCu,
        0x00u, 0x00u, 0x00u, 0x07u
    };
    const uint32_t silent_pkts = 500u; /* ~11.6 s at 3.8 kbps */
    const uint32_t chirp_reps = 8u;    /* ~8.3 s at ~87 kbps (>20x bitrate jump) */
    size_t m4a_sz = 0u;
    uint8_t *m4a = oa_load_fixture_("chirp_aac_44100.m4a", &m4a_sz);
    const size_t stsz = oa_find_bytes_(m4a, m4a_sz, "stsz", 4u);
    const size_t stco = oa_find_bytes_(m4a, m4a_sz, "stco", 4u);
    const uint32_t pkt_cnt = ((uint32_t)m4a[stsz + 12u] << 24) | ((uint32_t)m4a[stsz + 13u] << 16)
                           | ((uint32_t)m4a[stsz + 14u] << 8)  | (uint32_t)m4a[stsz + 15u];
    const uint32_t data_off = ((uint32_t)m4a[stco + 12u] << 24) | ((uint32_t)m4a[stco + 13u] << 16)
                            | ((uint32_t)m4a[stco + 14u] << 8)  | (uint32_t)m4a[stco + 15u];
    size_t one_chirp_adts_sz = 0u;
    uint8_t *one_chirp_adts;
    size_t adts_sz;
    uint8_t *adts;
    size_t pos = 0u, cur_off;
    uint32_t i;
    QaTrackCtx_ t;
    OaCountReader_ cr;
    LnvMediaReader mr;
    LnvMediaSource *src = NULL;
    LnvResult open_r;

    LNV_REQUIRE(m4a != NULL && pkt_cnt > 10u && pkt_cnt < 200u);
    for (i = 0u; i < pkt_cnt; ++i) {
        uint32_t psz = ((uint32_t)m4a[stsz + 16u + i * 4u] << 24) | ((uint32_t)m4a[stsz + 17u + i * 4u] << 16)
                     | ((uint32_t)m4a[stsz + 18u + i * 4u] << 8)  | (uint32_t)m4a[stsz + 19u + i * 4u];
        one_chirp_adts_sz += 7u + (size_t)psz;
    }
    one_chirp_adts = (uint8_t *)malloc(one_chirp_adts_sz);
    LNV_REQUIRE(one_chirp_adts != NULL);
    cur_off = (size_t)data_off;
    for (i = 0u; i < pkt_cnt; ++i) {
        uint32_t psz = ((uint32_t)m4a[stsz + 16u + i * 4u] << 24) | ((uint32_t)m4a[stsz + 17u + i * 4u] << 16)
                     | ((uint32_t)m4a[stsz + 18u + i * 4u] << 8)  | (uint32_t)m4a[stsz + 19u + i * 4u];
        uint32_t flen = 7u + psz;
        LNV_REQUIRE(cur_off + psz <= m4a_sz && flen < 8192u);
        /* 7-byte ADTS header: MPEG-4, AAC-LC (profile=1), 44100 Hz (idx=4), mono (ch=1). */
        one_chirp_adts[pos + 0u] = 0xFFu;
        one_chirp_adts[pos + 1u] = 0xF1u;
        one_chirp_adts[pos + 2u] = 0x50u;
        one_chirp_adts[pos + 3u] = (uint8_t)(0x40u | ((flen >> 11) & 0x03u));
        one_chirp_adts[pos + 4u] = (uint8_t)((flen >> 3) & 0xFFu);
        one_chirp_adts[pos + 5u] = (uint8_t)(((flen & 0x07u) << 5) | 0x1Fu);
        one_chirp_adts[pos + 6u] = 0xFCu;
        memcpy(one_chirp_adts + pos + 7u, m4a + cur_off, psz);
        pos += flen;
        cur_off += psz;
    }

    adts_sz = (size_t)silent_pkts * sizeof(k_silent_mono_adts) + (size_t)chirp_reps * one_chirp_adts_sz;
    adts = (uint8_t *)malloc(adts_sz);
    LNV_REQUIRE(adts != NULL);
    pos = 0u;
    for (i = 0u; i < silent_pkts; ++i) {
        memcpy(adts + pos, k_silent_mono_adts, sizeof(k_silent_mono_adts));
        pos += sizeof(k_silent_mono_adts);
    }
    for (i = 0u; i < chirp_reps; ++i) {
        memcpy(adts + pos, one_chirp_adts, one_chirp_adts_sz);
        pos += one_chirp_adts_sz;
    }

    qa_track_ctx_init_(&t);
    memset(&cr, 0, sizeof(cr));
    cr.data = adts;
    cr.size = adts_sz;
    memset(&mr, 0, sizeof(mr));
    mr.size = (uint32_t)sizeof(mr);
    mr.read = oa_count_read_;
    mr.seek = oa_count_seek_;
    mr.total_size = oa_count_size_;
    mr.user = &cr;

    open_r = lnv_media_source_open_reader(t.ctx, &mr, NULL, &src);
    if (open_r == LNV_OK) {
        LnvMediaAudioDecoder *dec = oa_f32_decoder_(src);
        OaDecoded_ all = oa_decode_f32_(dec, 1u);
        const uint64_t expected_frames = (uint64_t)(silent_pkts + chirp_reps * pkt_cnt) * 1024u;
        const uint64_t targets[] = {
            (uint64_t)silent_pkts * 1024u + 150000u, /* middle of high-bitrate chirp */
            (uint64_t)silent_pkts * 1024u + 20000u,  /* near bitrate transition */
            (uint64_t)silent_pkts * 1024u - 2000u,   /* straddling silence -> chirp boundary */
            200000u,                                 /* middle of low-bitrate silence */
            expected_frames - 4000u,                 /* near end */
            0u                                       /* start */
        };
        LNV_CHECK_EQ_INT(all.end, LNV_OK);
        LNV_CHECK_EQ_U64(all.frames, expected_frames);

        /* OOM while building the seek table must still seek accurately (fallback scan without table). */
        lnv_tracking_allocator_fail_after(&t.tracker, 0);
        {
            float pcm[1024];
            uint64_t actual = 0u;
            uint32_t got = 0u, m;
            const uint64_t tgt = targets[0];
            LNV_CHECK_EQ_INT(lnv_media_audio_decoder_seek(dec, tgt, LNV_MEDIA_SEEK_EXACT, &actual), LNV_OK);
            LNV_CHECK_EQ_U64(actual, tgt);
            LNV_CHECK_EQ_INT(lnv_media_audio_decoder_read_frames(dec, pcm, 1024u, &got), LNV_OK);
            LNV_CHECK_EQ_INT(got, 1024u);
            for (m = 0u; m < got && tgt + m < all.frames; ++m) {
                if (fabsf(pcm[m] - all.pcm[tgt + m]) > 1.0e-3f) {
                    LNV_CHECK_NEAR(pcm[m], all.pcm[tgt + m], 1.0e-3);
                    break;
                }
            }
        }
        lnv_tracking_allocator_fail_after(&t.tracker, -1);

        /* Build table on first seek, then verify subsequent seeks are both accurate and read little. */
        for (i = 0u; i < LNV_ARRAY_COUNT(targets); ++i) {
            float pcm[1024];
            uint64_t actual = 0u;
            uint32_t got = 0u, m;
            cr.total_read = 0u;
            LNV_CHECK_EQ_INT(lnv_media_audio_decoder_seek(dec, targets[i], LNV_MEDIA_SEEK_EXACT, &actual), LNV_OK);
            LNV_CHECK_EQ_U64(actual, targets[i]);
            LNV_CHECK_EQ_INT(lnv_media_audio_decoder_read_frames(dec, pcm, 1024u, &got), LNV_OK);
            LNV_CHECK_EQ_INT(got, 1024u);
            for (m = 0u; m < got && targets[i] + m < all.frames; ++m) {
                if (fabsf(pcm[m] - all.pcm[targets[i] + m]) > 1.0e-3f) {
                    printf("  adts seek to %llu, frame +%u\n", (unsigned long long)targets[i], (unsigned)m);
                    LNV_CHECK_NEAR(pcm[m], all.pcm[targets[i] + m], 1.0e-3);
                    break;
                }
            }
        }

        /* Seek past EOF must clamp cleanly and yield 0 frames. */
        {
            float pcm[64];
            uint64_t actual = 0u;
            uint32_t got = 1u;
            LNV_CHECK_EQ_INT(lnv_media_audio_decoder_seek(dec, UINT64_MAX, LNV_MEDIA_SEEK_EXACT, &actual), LNV_OK);
            LNV_CHECK_EQ_U64(actual, all.frames);
            LNV_CHECK_EQ_INT(lnv_media_audio_decoder_read_frames(dec, pcm, 64u, &got), LNV_OK);
            LNV_CHECK_EQ_INT(got, 0u);
        }

        free(all.pcm);
        lnv_media_audio_decoder_destroy(dec);
        lnv_media_source_destroy(src);
    } else {
        LNV_CHECK_EQ_INT(open_r, LNV_ERR_UNSUPPORTED);
    }

    qa_track_ctx_destroy_(&t);
    free(adts);
    free(one_chirp_adts);
    free(m4a);
}

static OaDecoded_ oa_decode_reader_(LnvContext *ctx, OaShortReader_ *sr, bool seekable, uint32_t ch)
{
    LnvMediaReader mr;
    LnvMediaSource *src = NULL;
    OaDecoded_ d = { NULL, 0u, LNV_ERR_IO };
    memset(&mr, 0, sizeof(mr));
    mr.size = (uint32_t)sizeof(mr);
    mr.read = oa_short_read_;
    if (seekable) {
        mr.seek = oa_short_seek_;
        mr.total_size = oa_short_size_;
    }
    mr.user = sr;
    LNV_CHECK_EQ_INT(lnv_media_source_open_reader(ctx, &mr, NULL, &src), LNV_OK);
    if (src != NULL) {
        LnvMediaAudioDecoder *dec = oa_f32_decoder_(src);
        d = oa_decode_f32_(dec, ch);
        lnv_media_audio_decoder_destroy(dec);
        lnv_media_source_destroy(src);
    }
    return d;
}

typedef struct OaFailOnce_ {
    OaShortReader_ sr;
    size_t         at; /* the read that wants the byte here fails, once */
    bool           failed;
} OaFailOnce_;

static int64_t oa_fail_once_read_(void *user, void *out_buf, size_t bytes)
{
    OaFailOnce_ *r = (OaFailOnce_ *)user;
    if (!r->failed && r->sr.pos <= r->at && bytes > r->at - r->sr.pos) {
        if (r->sr.pos == r->at) {
            r->failed = true;
            return -1;
        }
        bytes = r->at - r->sr.pos;
    }
    return oa_short_read_(&r->sr, out_buf, bytes);
}

/* KI-386. Only a part of the name of a tag could be read, and what follows is there again: no tag, and nothing of the
 * memory where the name should have been. */
static void test_media_metadata_name_that_breaks_off(void)
{
    LnvContext *ctx = tmed_ctx_create_();
    uint8_t item_pay[128], item[136], mp4[QA_VIDEO_MP4_MAX];
    size_t size, n, i, name = 0u;
    int k;
    n = qa_mp4_box_(item_pay, "mean", (const uint8_t *)"\0\0\0\0com.apple.iTunes", 20u);
    n += qa_mp4_box_(item_pay + n, "name", (const uint8_t *)"\0\0\0\0MOODTEXT", 12u);
    n += qa_mp4_box_(item_pay + n, "data", (const uint8_t *)"\0\0\0\1\0\0\0\0calm", 12u);
    n = qa_mp4_box_(item, "----", item_pay, n);
    size = qa_make_video_mp4_(mp4, item, n);
    for (i = 0u; i + 8u <= size && name == 0u; i++) {
        if (memcmp(mp4 + i, "MOODTEXT", 8u) == 0) name = i;
    }
    LNV_REQUIRE(name != 0u);
    for (k = 0; k < 2; k++) { /* first the whole tag */
        OaFailOnce_ r;
        LnvMediaReader mr;
        LnvMediaSource *src = NULL;
        LnvMediaMetadata *meta = NULL;
        LnvMediaMetadataView mv;
        memset(&r, 0, sizeof(r));
        r.sr.data = mp4;
        r.sr.size = size;
        r.sr.most = SIZE_MAX;
        r.at = name + 4u;
        r.failed = true; /* not while the file is opened */
        memset(&mr, 0, sizeof(mr));
        mr.size = (uint32_t)sizeof(mr);
        mr.read = oa_fail_once_read_;
        mr.seek = oa_short_seek_;
        mr.total_size = oa_short_size_;
        mr.user = &r;
        LNV_REQUIRE(lnv_media_source_open_reader(ctx, &mr, NULL, &src) == LNV_OK);
        r.failed = k == 0;
        LNV_CHECK_EQ_INT(lnv_media_source_read_metadata(src, NULL, &meta), LNV_OK);
        LNV_REQUIRE(lnv_media_metadata_view(meta, &mv) == LNV_OK);
        LNV_CHECK(r.failed);
        LNV_CHECK_EQ_U64(mv.extra_tag_count, k == 0 ? 1u : 0u);
        if (mv.extra_tag_count > 0u) {
            printf("  key of %u bytes\n", (unsigned)mv.extra_tags[0].key.utf8_size);
            LNV_CHECK(strcmp(mv.extra_tags[0].key.utf8, "MOODTEXT") == 0);
        }
        lnv_media_metadata_destroy(meta);
        lnv_media_source_destroy(src);
    }
    lnv_context_destroy(ctx);
}

/* A reader for a network stream returns what has arrived, however little and wherever it was cut. */
static void test_media_reader_that_returns_little(void)
{
    static const size_t most[4] = { 1u, 777u, 1000u, 1460u };
    QaTrackCtx_ t;
    int16_t pcm[4000];
    size_t wsz = 0u, msz = 0u;
    uint8_t *wav, *mp3 = oa_load_fixture_("chirp_mp3_44100.mp3", &msz);
    uint32_t i, k;

    for (i = 0u; i < 4000u; i++) pcm[i] = (int16_t)(i * 7u);
    wav = tmed_make_wav_s16_(48000u, 2u, 2000u, pcm, &wsz);
    qa_track_ctx_init_(&t);
    for (k = 0u; k < 8u; k++) {
        bool is_mp3 = (k & 1u) != 0u;
        OaShortReader_ sr = {0};
        OaDecoded_ all, d;
        sr.data = is_mp3 ? mp3 : wav;
        sr.size = is_mp3 ? msz : wsz;
        sr.pos = 0u;
        sr.most = SIZE_MAX;
        all = oa_decode_reader_(t.ctx, &sr, true, is_mp3 ? 1u : 2u);
        LNV_CHECK_EQ_U64(all.frames, is_mp3 ? 44100u : 2000u);
        sr.pos = 0u;
        sr.most = most[k / 2u];
        d = oa_decode_reader_(t.ctx, &sr, true, is_mp3 ? 1u : 2u);
        LNV_CHECK_EQ_INT(d.end, LNV_OK);
        LNV_CHECK_EQ_U64(d.frames, all.frames);
        if (d.frames == all.frames) {
            LNV_CHECK(memcmp(d.pcm, all.pcm, (size_t)all.frames * (is_mp3 ? 1u : 2u) * sizeof(float)) == 0);
        }
        free(d.pcm);
        free(all.pcm);
    }
    qa_track_ctx_destroy_(&t);
    free(wav);
    free(mp3);
}

/* KI-387. The decoders of the systems take a read that returns less than they want for the end of the file. */
static void test_media_m4a_reader_that_returns_little(void)
{
    static const char *const names[2] = { "chirp_aac_44100.m4a", "chirp_alac_44100.m4a" };
    static const size_t most[4] = { 1u, 200u, 1460u, 5000u };
    LnvContext *ctx = tmed_ctx_create_();
    uint32_t i, k;
    for (i = 0u; i < 2u; i++) {
        OaShortReader_ sr = {0};
        OaDecoded_ all;
        LnvMediaSource *src = NULL;
        LnvMediaAudioDecoder *dec;
        LnvAudioSpec spec;
        size_t size = 0u;
        uint8_t *file = oa_load_fixture_(names[i], &size);
        if (!oa_open_m4a_(ctx, file, size, &src)) {
            free(file);
            break;
        }
        dec = oa_f32_decoder_(src);
        LNV_CHECK_EQ_INT(lnv_media_audio_decoder_spec(dec, &spec), LNV_OK);
        all = oa_decode_f32_(dec, spec.channels);
        LNV_CHECK_EQ_U64(all.frames, 44100u);
        lnv_media_audio_decoder_destroy(dec);
        lnv_media_source_destroy(src);
        for (k = 0u; k < 4u; k++) {
            const int failed = lnv_test_current_failed();
            OaDecoded_ d;
            sr.data = file;
            sr.size = size;
            sr.pos = 0u;
            sr.most = most[k];
            d = oa_decode_reader_(ctx, &sr, true, spec.channels);
            LNV_CHECK_EQ_INT(d.end, LNV_OK);
            LNV_CHECK_EQ_U64(d.frames, all.frames);
            if (d.frames == all.frames) {
                LNV_CHECK(memcmp(d.pcm, all.pcm, (size_t)all.frames * spec.channels * sizeof(float)) == 0);
            }
            free(d.pcm);
            if (lnv_test_current_failed() != failed) printf("  %s, %u bytes at a time\n", names[i], (unsigned)most[k]);
        }
        free(all.pcm);
        free(file);
    }
    lnv_context_destroy(ctx);
}

/* The connection breaks in the middle of a song. That is an error and not the end of the song, although some of what a
 * decoder has asked for came before it. */
static void test_media_m4a_reader_that_fails(void)
{
    static const char *const names[2] = { "chirp_aac_44100.m4a", "chirp_alac_44100.m4a" };
    static const size_t most[2] = { 1460u, SIZE_MAX };
    LnvContext *ctx = tmed_ctx_create_();
    uint32_t k;
    for (k = 0u; k < 4u; k++) {
        const int failed = lnv_test_current_failed();
        OaShortReader_ sr = {0};
        LnvMediaReader mr;
        LnvMediaSource *src = NULL;
        size_t size = 0u;
        uint8_t *file = oa_load_fixture_(names[k / 2u], &size);
        if (!oa_open_m4a_(ctx, file, size, &src)) {
            free(file);
            break;
        }
        lnv_media_source_destroy(src);
        src = NULL;
        sr.data = file;
        sr.size = size;
        sr.most = most[k % 2u];
        memset(&mr, 0, sizeof(mr));
        mr.size = (uint32_t)sizeof(mr);
        mr.read = oa_short_read_;
        mr.seek = oa_short_seek_;
        mr.total_size = oa_short_size_;
        mr.user = &sr;
        LNV_CHECK_EQ_INT(lnv_media_source_open_reader(ctx, &mr, NULL, &src), LNV_OK);
        if (src != NULL) {
            LnvMediaAudioDecoder *dec = oa_f32_decoder_(src);
            OaDecoded_ d;
            sr.fail_at = size / 2u; /* now, because the index may be at the end of the file */
            d = oa_decode_f32_(dec, 1u);
#if defined(_WIN32)
            LNV_CHECK(sr.failed); /* another decoder may have the whole of such a short file already */
#endif
            LNV_CHECK_EQ_INT(d.end, sr.failed ? LNV_ERR_IO : LNV_OK);
            LNV_CHECK(sr.failed ? d.frames < 44100u : d.frames == 44100u);
            free(d.pcm);
            lnv_media_audio_decoder_destroy(dec);
            lnv_media_source_destroy(src);
        }
        free(file);
        if (lnv_test_current_failed() != failed) printf("  %s, %s\n", names[k / 2u], k % 2u == 0u ? "1460 bytes at a time" : "any number of bytes");
    }
    lnv_context_destroy(ctx);
}

/* MP3 is what most network streams are. Nothing of the start may be missing, whatever comes before it. */
static void test_media_unseekable_mp3(void)
{
    static const uint32_t tag_sizes[4] = { 0u, 16384u, 65000u, 200000u };
    enum { REPEATS = 20 }; /* well beyond the 64 KiB that are kept of the start */
    QaTrackCtx_ t;
    const size_t info_frame = 182u; /* its LAME tag would end the sound after the first round */
    size_t one_size = 0u;
    uint8_t *one = oa_load_fixture_("chirp_mp3_44100.mp3", &one_size);
    size_t audio;
    uint32_t n, i;

    LNV_REQUIRE(one_size > info_frame);
    one_size -= info_frame;
    audio = one_size * REPEATS;
    qa_track_ctx_init_(&t);
    for (n = 0u; n < 4u; n++) {
        uint32_t tag = tag_sizes[n];
        uint8_t *file = (uint8_t *)calloc(1u, tag + audio);
        OaShortReader_ sr = {0};
        OaDecoded_ all, d;
        LNV_REQUIRE(file != NULL);
        if (tag > 0u) {
            uint32_t body = tag - 10u;
            memcpy(file, "ID3\x03", 4);
            file[6] = (uint8_t)((body >> 21) & 0x7Fu);
            file[7] = (uint8_t)((body >> 14) & 0x7Fu);
            file[8] = (uint8_t)((body >> 7) & 0x7Fu);
            file[9] = (uint8_t)(body & 0x7Fu);
        }
        for (i = 0u; i < REPEATS; i++) memcpy(file + tag + one_size * i, one + info_frame, one_size);
        sr.data = file;
        sr.size = tag + audio;
        sr.pos = 0u;
        sr.most = SIZE_MAX;
        all = oa_decode_reader_(t.ctx, &sr, true, 1u);
        LNV_CHECK(all.frames > 40000u * REPEATS / 2u);
        sr.pos = 0u;
        d = oa_decode_reader_(t.ctx, &sr, false, 1u);
        LNV_CHECK_EQ_INT(d.end, LNV_OK);
        if (d.frames != all.frames) printf("  tag of %u bytes\n", (unsigned)tag);
        LNV_CHECK_EQ_U64(d.frames, all.frames);
        if (d.frames == all.frames) LNV_CHECK(memcmp(d.pcm, all.pcm, (size_t)d.frames * sizeof(float)) == 0);
        free(d.pcm);
        free(all.pcm);
        free(file);
    }
    qa_track_ctx_destroy_(&t);
    free(one);
}

/* Network streams cannot seek. A cover in the ID3v2 tag makes it larger than the 64 KiB kept of the start. */
static void test_media_unseekable_with_large_id3v2(void)
{
    static const uint32_t tag_sizes[6] = { 32768u, 65472u, 65473u, 65530u, 81920u, 300000u };
    QaTrackCtx_ t;
    int16_t pcm_in[256];
    float pcm_out[256];
    size_t wsz = 0u;
    uint8_t *wav;
    uint32_t n, i;

    for (i = 0u; i < 256u; i++) pcm_in[i] = (int16_t)(i * 64u);
    wav = tmed_make_wav_s16_(48000u, 2u, 128u, pcm_in, &wsz);
    qa_track_ctx_init_(&t);
    for (n = 0u; n < 6u; n++) {
        uint32_t tag = tag_sizes[n];
        uint32_t body = tag - 10u;
        uint8_t *file = (uint8_t *)malloc(tag + wsz);
        QaFwdReader_ fr;
        LnvMediaReader mr;
        LnvMediaSource *src = NULL;
        LnvMediaMetadata *meta = NULL;
        LnvMediaMetadataView view;
        LnvResult r;

        LNV_REQUIRE(file != NULL);
        memset(file, 0, tag);
        memcpy(file, "ID3\x03", 4);
        file[6] = (uint8_t)((body >> 21) & 0x7Fu);
        file[7] = (uint8_t)((body >> 14) & 0x7Fu);
        file[8] = (uint8_t)((body >> 7) & 0x7Fu);
        file[9] = (uint8_t)(body & 0x7Fu);
        memcpy(file + tag, wav, wsz);
        memset(&fr, 0, sizeof(fr));
        fr.data = file;
        fr.size = tag + wsz;
        memset(&mr, 0, sizeof(mr));
        mr.size = (uint32_t)sizeof(mr);
        mr.read = qa_fwd_read_;
        mr.user = &fr;

        r = lnv_media_source_open_reader(t.ctx, &mr, NULL, &src);
        if (r != LNV_OK) printf("  tag of %u bytes\n", (unsigned)tag);
        LNV_CHECK_EQ_INT(r, LNV_OK);
        if (r == LNV_OK) {
            LnvMediaAudioDecoder *dec = oa_f32_decoder_(src);
            uint32_t got = 0u, total = 0u;
            while (total < 128u
                   && lnv_media_audio_decoder_read_frames(dec, pcm_out + total * 2u, 128u - total, &got) == LNV_OK
                   && got > 0u) {
                total += got;
            }
            LNV_CHECK_EQ_INT(total, 128u);
            for (i = 0u; i < total * 2u; i++) LNV_CHECK_NEAR(pcm_out[i], (float)pcm_in[i] / 32768.0f, 1.0e-6f);
            LNV_CHECK_EQ_INT(lnv_media_source_read_metadata(src, NULL, &meta), LNV_OK);
            memset(&view, 0, sizeof(view));
            LNV_CHECK_EQ_INT(lnv_media_metadata_view(meta, &view), LNV_OK);
            LNV_CHECK_EQ_INT(view.truncated_flags, tag > 65472u ? LNV_MEDIA_TRUNC_ID3V2_OVERSIZED_SKIP : 0u);
            lnv_media_metadata_destroy(meta);
            lnv_media_audio_decoder_destroy(dec);
            lnv_media_source_destroy(src);
        }

        /* The stream ends inside the tag. */
        fr.pos = 0u;
        fr.size = tag - 1u;
        src = NULL;
        LNV_CHECK_EQ_INT(lnv_media_source_open_reader(t.ctx, &mr, NULL, &src), LNV_ERR_INVALID_DATA);
        LNV_CHECK(src == NULL);
        free(file);
    }
    qa_track_ctx_destroy_(&t);
    free(wav);
}

/* ---- KI-310: WAV/FLAC/MP3 read errors must return LNV_ERR_IO instead of silent EOF ---- */

typedef struct HalfFailReader_ {
    const uint8_t *data;
    size_t         size;
    size_t         pos;
    size_t         fail_at;      /* byte offset at which reads return -1; SIZE_MAX disables */
    uint32_t       fail_calls;
} HalfFailReader_;

static int64_t hf_read_(void *user, void *out_buf, size_t bytes)
{
    HalfFailReader_ *h = (HalfFailReader_ *)user;
    size_t left, cap, n;
    if (h->fail_at != SIZE_MAX && h->pos >= h->fail_at) {
        h->fail_calls++;
        return -1;
    }
    left = h->pos < h->size ? h->size - h->pos : 0u;
    cap = (h->fail_at != SIZE_MAX && h->pos < h->fail_at) ? (h->fail_at - h->pos) : left;
    n = bytes < left ? bytes : left;
    if (n > cap) n = cap;
    if (n > 0u) memcpy(out_buf, h->data + h->pos, n);
    h->pos += n;
    return (int64_t)n;
}

static int64_t hf_seek_(void *user, int64_t offset, LnvMediaSeekOrigin origin)
{
    HalfFailReader_ *h = (HalfFailReader_ *)user;
    int64_t to = offset + (origin == LNV_MEDIA_SEEK_CUR ? (int64_t)h->pos
                         : origin == LNV_MEDIA_SEEK_END ? (int64_t)h->size : 0);
    if (to < 0) return -1;
    h->pos = (size_t)to;
    return to;
}

static int64_t hf_size_(void *user) { return (int64_t)((HalfFailReader_ *)user)->size; }

static void ki310_check_format_(const uint8_t *data, size_t size, size_t fail_at)
{
    QaTrackCtx_ t;
    HalfFailReader_ h;
    LnvMediaReader mr;
    LnvMediaSource *src = NULL;
    LnvMediaAudioDecoder *dec = NULL;
    float pcm[256 * 2];
    uint32_t got = 0u, iter;
    LnvResult r = LNV_OK;

    qa_track_ctx_init_(&t);

    /* 1. Truncated EOF (reader returns 0, never -1) must end cleanly with LNV_OK and 0 frames. */
    memset(&h, 0, sizeof(h));
    h.data = data;
    h.size = fail_at;
    h.fail_at = SIZE_MAX;
    memset(&mr, 0, sizeof(mr));
    mr.size = (uint32_t)sizeof(mr);
    mr.user = &h;
    mr.read = hf_read_;
    mr.seek = hf_seek_;
    mr.total_size = hf_size_;
    if (lnv_media_source_open_reader(t.ctx, &mr, NULL, &src) == LNV_OK) {
        dec = oa_f32_decoder_(src);
        for (iter = 0u; iter < 4096u; ++iter) {
            r = lnv_media_audio_decoder_read_frames(dec, pcm, 256u, &got);
            LNV_CHECK_EQ_INT(r, LNV_OK);
            if (got == 0u) break;
        }
        LNV_CHECK_EQ_INT(got, 0u);
        lnv_media_audio_decoder_destroy(dec);
        lnv_media_source_destroy(src);
        src = NULL;
    }

    /* 2. Reader that starts returning -1 halfway through must yield LNV_ERR_IO, and recover on seek(0). */
    memset(&h, 0, sizeof(h));
    h.data = data;
    h.size = size;
    h.fail_at = SIZE_MAX; /* allow open/probe to succeed */
    LNV_CHECK_EQ_INT(lnv_media_source_open_reader(t.ctx, &mr, NULL, &src), LNV_OK);
    dec = oa_f32_decoder_(src);
    h.fail_at = fail_at;
    h.fail_calls = 0u;
    r = LNV_OK;
    for (iter = 0u; iter < 4096u; ++iter) {
        got = 0u;
        r = lnv_media_audio_decoder_read_frames(dec, pcm, 256u, &got);
        if (r != LNV_OK || got == 0u) break;
    }
    LNV_CHECK(h.fail_calls > 0u);
    LNV_CHECK_EQ_INT(r, LNV_ERR_IO);

    /* Until then nothing comes out, though the reader works again: some of the sound would be missing. */
    for (iter = 0u; iter < 2u; ++iter) {
        h.fail_at = SIZE_MAX;
        got = 1u;
        LNV_CHECK_EQ_INT(lnv_media_audio_decoder_read_frames(dec, pcm, 256u, &got), LNV_ERR_IO);
        LNV_CHECK_EQ_INT(got, 0u);
    }

    /* Seeking once the reader recovers clears the error flag and resumes decoding normally. */
    h.fail_at = SIZE_MAX;
    LNV_CHECK_EQ_INT(lnv_media_audio_decoder_seek(dec, 0u, LNV_MEDIA_SEEK_EXACT, NULL), LNV_OK);
    got = 0u;
    LNV_CHECK_EQ_INT(lnv_media_audio_decoder_read_frames(dec, pcm, 256u, &got), LNV_OK);
    LNV_CHECK(got > 0u);

    lnv_media_audio_decoder_destroy(dec);
    lnv_media_source_destroy(src);
    qa_track_ctx_destroy_(&t);
}

/* Go on `back` frames before where the reader failed: from there on the sound is the same as without the failure, up to
 * the end, which is no error. */
static void ki310_go_on_(const uint8_t *data, size_t size, size_t fail_at, uint32_t back, float tolerance)
{
    QaTrackCtx_ t;
    HalfFailReader_ h[2];
    LnvMediaSource *src[2] = { NULL, NULL };
    LnvMediaAudioDecoder *dec[2] = { NULL, NULL }; /* 1: never fails */
    static float pcm[2][1000 * 2];
    uint64_t at = 0u;
    uint32_t got[2] = { 0u, 0u }, i, iter;
    LnvResult r = LNV_OK;
    LnvAudioSpec spec;

    qa_track_ctx_init_(&t);
    for (i = 0u; i < 2u; ++i) {
        LnvMediaReader mr;
        memset(&h[i], 0, sizeof(h[i]));
        h[i].data = data;
        h[i].size = size;
        h[i].fail_at = SIZE_MAX;
        memset(&mr, 0, sizeof(mr));
        mr.size = (uint32_t)sizeof(mr);
        mr.user = &h[i];
        mr.read = hf_read_;
        mr.seek = hf_seek_;
        mr.total_size = hf_size_;
        LNV_REQUIRE(lnv_media_source_open_reader(t.ctx, &mr, NULL, &src[i]) == LNV_OK);
        dec[i] = oa_f32_decoder_(src[i]);
    }
    LNV_CHECK_OK(lnv_media_audio_decoder_spec(dec[0], &spec));
    h[0].fail_at = fail_at;
    for (iter = 0u; iter < 4096u && r == LNV_OK; ++iter) {
        got[0] = 0u;
        r = lnv_media_audio_decoder_read_frames(dec[0], pcm[0], 1000u, &got[0]);
        at += got[0];
        if (got[0] == 0u) break;
    }
    LNV_CHECK_EQ_INT(r, LNV_ERR_IO);
    LNV_CHECK(at > back);
    /* While it still fails, a jump does so as well, or else the read after it. */
    r = lnv_media_audio_decoder_seek(dec[0], at - back, LNV_MEDIA_SEEK_EXACT, NULL);
    LNV_CHECK(r == LNV_OK || r == LNV_ERR_IO);
    h[0].fail_at = SIZE_MAX;
    for (i = 0u; i < 2u; ++i) LNV_CHECK_OK(lnv_media_audio_decoder_seek(dec[i], at - back, LNV_MEDIA_SEEK_EXACT, NULL));
    for (iter = 0u; iter < 4096u; ++iter) {
        for (i = 0u; i < 2u; ++i) LNV_CHECK_OK(lnv_media_audio_decoder_read_frames(dec[i], pcm[i], 1000u, &got[i]));
        LNV_CHECK_EQ_INT(got[0], got[1]);
        for (i = 0u; i < got[0] * spec.channels && fabsf(pcm[0][i] - pcm[1][i]) <= tolerance; ++i) { }
        if (i < got[0] * spec.channels) {
            lnv_test_failf(__FILE__, __LINE__, "back %u, read %u: sample %u is %g, not %g", (unsigned)back, (unsigned)iter,
                           (unsigned)i, (double)pcm[0][i], (double)pcm[1][i]);
            break;
        }
        if (got[0] == 0u || got[0] != got[1]) break;
    }
    LNV_CHECK(iter > 0u);

    /* The reader fails in a jump, or right after it. Then it is not known either what comes next. */
    h[0].fail_at = 0u;
    r = lnv_media_audio_decoder_seek(dec[0], at / 2u, LNV_MEDIA_SEEK_EXACT, NULL);
    LNV_CHECK(r == LNV_OK || r == LNV_ERR_IO);
    if (r == LNV_OK) LNV_CHECK_EQ_INT(lnv_media_audio_decoder_read_frames(dec[0], pcm[0], 1000u, &got[0]), LNV_ERR_IO);
    h[0].fail_at = SIZE_MAX;
    LNV_CHECK_EQ_INT(lnv_media_audio_decoder_read_frames(dec[0], pcm[0], 1000u, &got[0]), LNV_ERR_IO);
    LNV_CHECK_EQ_INT(got[0], 0u);
    for (i = 0u; i < 2u; ++i) {
        LNV_CHECK_OK(lnv_media_audio_decoder_seek(dec[i], at / 2u, LNV_MEDIA_SEEK_EXACT, NULL));
        LNV_CHECK_OK(lnv_media_audio_decoder_read_frames(dec[i], pcm[i], 1000u, &got[i]));
    }
    LNV_CHECK_EQ_INT(got[0], 1000u);
    for (i = 0u; i < 1000u * spec.channels && fabsf(pcm[0][i] - pcm[1][i]) <= tolerance; ++i) { }
    LNV_CHECK_EQ_INT(i, 1000u * spec.channels);
    for (i = 0u; i < 2u; ++i) {
        lnv_media_audio_decoder_destroy(dec[i]);
        lnv_media_source_destroy(src[i]);
    }
    qa_track_ctx_destroy_(&t);
}

/* Blocks of 4096 frames, each sample with its own number. */
static uint8_t *ki310_make_flac_(uint32_t blocks, size_t *out_size)
{
    uint8_t *buf = (uint8_t *)calloc(1u, 128u + (size_t)blocks * (2u * 4096u + 64u));
    BitWriter_ bw;
    uint32_t b, i;
    LNV_CHECK(buf != NULL);
    if (buf == NULL) return NULL;
    bw.buf = buf;
    bw.cap = 128u + (size_t)blocks * (2u * 4096u + 64u);
    bw.bit_pos = 0u;
    memcpy(buf, "fLaC\x80\0\0\x22", 8u); /* STREAMINFO, the only one of its kind */
    bw.byte_pos = 8u;
    bw_put_bits_(&bw, 4096u, 16u);
    bw_put_bits_(&bw, 4096u, 16u);
    bw_put_bits_(&bw, 0u, 48u);     /* sizes of the frames: unknown */
    bw_put_bits_(&bw, 48000u, 20u);
    bw_put_bits_(&bw, 0u, 3u);      /* mono */
    bw_put_bits_(&bw, 15u, 5u);     /* 16 bits */
    bw_put_bits_(&bw, (uint64_t)blocks * 4096u, 36u);
    bw_align_(&bw);
    bw.byte_pos += 16u;
    for (b = 0u; b < blocks; ++b) {
        const size_t from = bw.byte_pos;
        bw_put_bits_(&bw, 0xFFF87A08u, 32u); /* a header: 16 bits for the size of the block, 48 kHz, mono, 16 bits */
        bw_put_bits_(&bw, b, 8u);
        bw_put_bits_(&bw, 4095u, 16u);
        bw_align_(&bw);
        buf[bw.byte_pos] = tmed_flac_crc8_(buf + from, bw.byte_pos - from);
        bw.byte_pos++;
        bw_put_bits_(&bw, 2u, 8u); /* the samples as they are */
        for (i = 0u; i < 4096u; ++i) bw_put_bits_(&bw, b * 4096u + i, 16u);
        bw_align_(&bw);
        tmed_put_u16be_(buf + bw.byte_pos, tmed_flac_crc16_(buf + from, bw.byte_pos - from));
        bw.byte_pos += 2u;
    }
    *out_size = bw.byte_pos;
    return buf;
}

static void test_media_ki310_go_on_after_an_error(void)
{
    static const uint32_t backs[] = { 0u, 100u, 5000u };
    static int16_t pcm[24000];
    size_t flac_size = 0u, wav_size = 0u, mp3_size = 0u;
    uint8_t *flac = ki310_make_flac_(8u, &flac_size), *wav, *mp3;
    uint32_t i;
    for (i = 0u; i < 24000u; ++i) pcm[i] = (int16_t)i;
    wav = tmed_make_wav_s16_(48000u, 1u, 24000u, pcm, &wav_size);
    mp3 = tmed_make_mp3_lame_(320u, 0u, 0u, &mp3_size);
    LNV_REQUIRE(flac != NULL && wav != NULL && mp3 != NULL);
    for (i = 0u; i < 3u; ++i) {
        ki310_go_on_(flac, flac_size, flac_size / 2u, backs[i], 0.0f);
        ki310_go_on_(wav, wav_size, (wav_size / 2u) | 1u, backs[i], 0.0f); /* within a sample */
        ki310_go_on_(mp3, mp3_size, mp3_size * 3u / 4u, backs[i], 2.0e-3f);
    }
    free(flac);
    free(wav);
    free(mp3);
}

static void test_media_ki310_read_error_wav(void)
{
    int16_t pcm[4096];
    uint32_t i;
    size_t sz = 0u;
    uint8_t *wav;
    for (i = 0u; i < 4096u; ++i) pcm[i] = (int16_t)((i * 37u) % 10000u - 5000);
    wav = tmed_make_wav_s16_(48000u, 1u, 4096u, pcm, &sz);
    LNV_REQUIRE(wav != NULL && sz > 1024u);
    ki310_check_format_(wav, sz, sz / 2u);
    free(wav);
}

static void test_media_ki310_read_error_flac(void)
{
    int32_t pcm[4096];
    uint32_t i;
    size_t sz = 0u;
    uint8_t *flac;
    for (i = 0u; i < 4096u; ++i) pcm[i] = (int32_t)((i * 97u) % 20000u - 10000);
    flac = tmed_make_flac_mono_(16u, 4096u, pcm, NULL, 0u, &sz);
    LNV_REQUIRE(flac != NULL && sz > 256u);
    ki310_check_format_(flac, sz, sz / 2u);
    free(flac);
}

static void test_media_ki310_read_error_mp3(void)
{
    size_t sz = 0u;
    /* 320 frames (~133 KiB) exceeds DRMP3_DATA_CHUNK_SIZE (64 KiB) so init cannot buffer the whole stream. */
    uint8_t *mp3 = tmed_make_mp3_lame_(320u, 0u, 0u, &sz);
    LNV_REQUIRE(mp3 != NULL && sz > 100000u);
    ki310_check_format_(mp3, sz, (sz * 3u) / 4u);
    free(mp3);
}

/* Valid 0-byte ID3v2.3 unsync tag and 0-byte FLAC VORBIS_COMMENT / PICTURE metadata blocks must
 * succeed instead of failing with LNV_ERR_OUT_OF_MEMORY from lnv_alloc(..., 0, 1). */
static void test_media_metadata_zero_length_blocks(void)
{
    LnvContext *ctx = tmed_ctx_create_();
    LnvMediaMetaReadDesc md;

    memset(&md, 0, sizeof(md));
    md.size = (uint32_t)sizeof(md);
    md.limits.size = (uint32_t)sizeof(md.limits);

    /* 1. MP3 with a 0-byte whole-tag-unsync ID3v2.3 header. */
    {
        size_t mp3_sz = 0u, tot;
        uint8_t *mp3 = tmed_make_mp3_lame_(4u, 0u, 0u, &mp3_sz);
        uint8_t *buf;
        LnvMediaSource *src = NULL;
        LnvMediaMetadata *meta = NULL;
        LNV_REQUIRE(mp3 != NULL && mp3_sz > 0u);
        tot = 10u + mp3_sz;
        buf = (uint8_t *)malloc(tot);
        LNV_REQUIRE(buf != NULL);
        memcpy(buf, "ID3\x03\x00\x80\x00\x00\x00\x00", 10u);
        memcpy(buf + 10u, mp3, mp3_sz);
        LNV_REQUIRE(lnv_media_source_open_memory(ctx, buf, tot, NULL, &src) == LNV_OK);
        LNV_CHECK_EQ_INT(lnv_media_source_read_metadata(src, &md, &meta), LNV_OK);
        if (meta != NULL) lnv_media_metadata_destroy(meta);
        lnv_media_source_destroy(src);
        free(buf);
        free(mp3);
    }

    /* 2. FLAC with 0-byte VORBIS_COMMENT (type 4) and 0-byte PICTURE (type 6) blocks. */
    {
        int32_t pcm[64];
        size_t fsz = 0u, tot;
        uint8_t *flac, *buf;
        LnvMediaSource *src = NULL;
        LnvMediaMetadata *meta = NULL;
        memset(pcm, 0, sizeof(pcm));
        flac = tmed_make_flac_mono_(16u, 64u, pcm, NULL, 0u, &fsz);
        LNV_REQUIRE(flac != NULL && fsz > 42u);
        tot = fsz + 8u;
        buf = (uint8_t *)malloc(tot);
        LNV_REQUIRE(buf != NULL);
        memcpy(buf, flac, 42u);
        buf[4] &= 0x7Fu; /* STREAMINFO is no longer last */
        buf[42] = 0x04u; buf[43] = 0u; buf[44] = 0u; buf[45] = 0u; /* 0-byte VORBIS_COMMENT */
        buf[46] = 0x86u; buf[47] = 0u; buf[48] = 0u; buf[49] = 0u; /* 0-byte PICTURE (is_last) */
        memcpy(buf + 50u, flac + 42u, fsz - 42u);
        LNV_REQUIRE(lnv_media_source_open_memory(ctx, buf, tot, NULL, &src) == LNV_OK);
        LNV_CHECK_EQ_INT(lnv_media_source_read_metadata(src, &md, &meta), LNV_OK);
        if (meta != NULL) lnv_media_metadata_destroy(meta);
        lnv_media_source_destroy(src);
        free(buf);
        free(flac);
    }

    lnv_context_destroy(ctx);
}

#if defined(LNV_TEST_MEDIA_OGG) && defined(LNV_TEST_MEDIA_OPUS)
/* Opus and Vorbis decoders must report reader I/O errors as sticky LNV_ERR_IO on both read and seek,
 * deliver already-decoded frames before returning LNV_ERR_IO, and saturate raw_target on huge seek. */
static void test_media_xiph_read_and_seek_errors(void)
{
    /* 1. Opus mid-stream read error (via ki310_check_format_) + seek fast-forward read error. */
    {
        size_t sz = 0u;
        uint8_t *opus = tmed_make_ogg_opus_pages_(0x6101u, 120u, &sz);
        LNV_REQUIRE(opus != NULL && sz > 1024u);
        ki310_check_format_(opus, sz, sz / 2u);

        /* Seek fast-forward I/O error must return LNV_ERR_IO instead of silently setting EOF. */
        {
            QaTrackCtx_ t;
            HalfFailReader_ h;
            LnvMediaReader mr;
            LnvMediaSource *src = NULL;
            LnvMediaAudioDecoder *dec = NULL;
            qa_track_ctx_init_(&t);
            memset(&h, 0, sizeof(h));
            h.data = opus;
            h.size = sz;
            h.fail_at = SIZE_MAX;
            memset(&mr, 0, sizeof(mr));
            mr.size = (uint32_t)sizeof(mr);
            mr.user = &h;
            mr.read = hf_read_;
            mr.seek = hf_seek_;
            mr.total_size = hf_size_;
            LNV_REQUIRE(lnv_media_source_open_reader(t.ctx, &mr, NULL, &src) == LNV_OK);
            dec = oa_f32_decoder_(src);
            h.fail_at = sz / 2u;
            LNV_CHECK_EQ_INT(lnv_media_audio_decoder_seek(dec, 90000u, LNV_MEDIA_SEEK_EXACT, NULL), LNV_ERR_IO);
            lnv_media_audio_decoder_destroy(dec);
            lnv_media_source_destroy(src);
            qa_track_ctx_destroy_(&t);
        }
        free(opus);
    }

    /* 2. Vorbis mid-stream read error must yield sticky LNV_ERR_IO, not silent EOF. */
    {
        char path[512];
        FILE *fp;
        uint8_t in[16384];
        size_t in_sz, ogg_sz = 0u;
        uint8_t *ogg;
        snprintf(path, sizeof(path), "%s/%s", LNV_MEDIA_FIXTURES_DIR, "ogg_vorbis_chained_2ch_then_1ch.ogg");
        fp = fopen(path, "rb");
        LNV_REQUIRE(fp != NULL);
        in_sz = fread(in, 1u, sizeof(in), fp);
        fclose(fp);
        LNV_REQUIRE(in_sz > 0u);
        ogg = oa_repeat_ogg_vorbis_(in, in_sz, 1u, 12u, 24000, &ogg_sz);
        LNV_REQUIRE(ogg != NULL && ogg_sz > 1024u);
        ki310_check_format_(ogg, ogg_sz, ogg_sz / 2u);
        free(ogg);
    }
}
#endif

LNV_TEST_SUITE(media) = {
    { "media.decode.core_and_limits", test_media_decode_core },
    { "media.decode.qa_chained_vorbis_channel_change", test_media_qa_chained_vorbis_channel_change },
    { "media.decode.long_path", test_media_long_path },
    { "media.decode.m4a_seek_is_exact", test_media_m4a_seek_is_exact },
    { "media.decode.m4a_many_seeks", test_media_m4a_many_seeks },
    { "media.decode.m4a_seek_with_a_failing_read", test_media_m4a_seek_with_a_failing_read },
    { "media.decode.m4a_seek_past_end", test_media_m4a_seek_past_end },
    { "media.decode.m4a_edit_list_range", test_media_m4a_edit_list_range },
    { "media.decode.m4a_without_edit_list", test_media_m4a_without_edit_list },
    { "media.decode.m4a_half_rate_header", test_media_m4a_half_rate_header },
    { "media.decode.m4a_blank_at_the_start", test_media_m4a_blank_at_the_start },
    { "media.decode.m4a_blank_without_end", test_media_m4a_blank_without_end },
    { "media.decode.m4a_long_blank", test_media_m4a_long_blank },
    { "media.decode.m4a_high_sample_rate", test_media_m4a_high_sample_rate },
    { "media.decode.m4a_alac_with_btrt", test_media_m4a_alac_with_btrt },
    { "media.decode.m4a_stts_gap_seek", test_media_m4a_stts_gap_seek },
    { "media.decode.mp3_seek_reads_little", test_media_mp3_seek_reads_little },
    { "media.decode.mp3_spliced_seek", test_media_mp3_spliced_seek },
    { "media.decode.adts_vbr_seek", test_media_adts_vbr_seek },
    { "media.decode.reader_that_returns_little", test_media_reader_that_returns_little },
    { "media.decode.m4a_reader_that_returns_little", test_media_m4a_reader_that_returns_little },
    { "media.decode.m4a_reader_that_fails", test_media_m4a_reader_that_fails },
    { "media.decode.unseekable_mp3", test_media_unseekable_mp3 },
    { "media.decode.unseekable_with_large_id3v2", test_media_unseekable_with_large_id3v2 },
    { "media.decode.drlibs_read_error_wav", test_media_ki310_read_error_wav },
    { "media.decode.drlibs_read_error_flac", test_media_ki310_read_error_flac },
    { "media.decode.drlibs_read_error_mp3", test_media_ki310_read_error_mp3 },
    { "media.decode.drlibs_go_on_after_an_error", test_media_ki310_go_on_after_an_error },
#if defined(LNV_TEST_MEDIA_OGG) && defined(LNV_TEST_MEDIA_OPUS)
    { "media.decode.long_ogg_duration", test_media_long_ogg_duration },
    { "media.decode.long_ogg_vorbis_duration_smoke", test_media_long_ogg_vorbis_duration_smoke },
    { "media.decode.chained_opus_plays_every_link", test_media_chained_opus_plays_every_link },
    { "media.decode.opus_long_trim_and_same_serial", test_media_opus_long_trim_and_same_serial },
    { "media.decode.opus_same_serial_chain", test_media_opus_same_serial_chain },
    { "media.decode.opus_length_of_long_files", test_media_opus_length_of_long_files },
    { "media.decode.xiph_read_and_seek_errors", test_media_xiph_read_and_seek_errors },
#endif
    { "media.decode.qa_unseekable_prefix_free_size", test_media_qa_unseekable_prefix_free_size },
    { "media.decode.qa_unseekable_wav_forward_seek", test_media_qa_unseekable_wav_forward_seek },
    { "media.decode.qa_adts_probe_and_video_only_mp4_meta", test_media_qa_adts_probe_and_video_only_mp4_meta },
#if defined(LNV_TEST_MEDIA_DAV1D)
    { "media.decode.dav1d_smoke", test_media_dav1d_smoke },
#endif
    { "media.metadata.all_formats_and_limits", test_media_metadata_all },
    { "media.metadata.numbers_out_of_range", test_media_metadata_numbers_out_of_range },
    { "media.metadata.name_that_breaks_off", test_media_metadata_name_that_breaks_off },
    { "media.metadata.locale_numeric_replaygain", test_media_locale_numeric_replaygain },
    { "media.metadata.qa_short_desc_no_oob_read", test_media_qa_short_desc_no_oob_read },
    { "media.metadata.qa_text_budget_and_nonseek_flac_skip", test_media_qa_text_budget_and_nonseek_flac_skip },
    { "media.metadata.qa_mp4_u64_mul_overflow", test_media_qa_mp4_u64_mul_overflow },
    { "media.metadata.zero_length_id3_and_flac_blocks", test_media_metadata_zero_length_blocks },
    { "media.platform.caps_and_threads", test_media_platform_caps },
    { "media.platform.malformed_adts_no_reentry_crash", test_media_platform_malformed_adts },
#if defined(LNV_HAS_AUDIO)
    { "media.feeder.seek_gapless_and_cancel", test_media_feeder_all },
    { "media.feeder.qa_eos_seek_race", test_media_feeder_qa_eos_seek_race },
    { "media.feeder.queue_next_near_end", test_media_feeder_queue_next_near_end },
    { "media.feeder.queue_next_near_end_threaded", test_media_feeder_queue_next_near_end_threaded },
    { "media.feeder.blank_at_the_start", test_media_feeder_blank_at_the_start },
    { "media.feeder.seek_into_a_full_ring", test_media_feeder_seek_into_a_full_ring },
    { "media.feeder.stop_and_start_over", test_media_feeder_stop_and_start_over },
    { "media.feeder.stop_keeps_what_follows", test_media_feeder_stop_keeps_what_follows },
    { "media.feeder.seek_during_a_read", test_media_feeder_seek_during_a_read },
    { "media.feeder.on_a_used_stream", test_media_feeder_on_a_used_stream },
    { "media.feeder.seek_in_an_unseekable_track", test_media_feeder_seek_in_an_unseekable_track },
    { "media.feeder.too_many_finished", test_media_feeder_too_many_finished },
    { "media.feeder.error_ends_stream", test_media_feeder_error_ends_stream },
    { "media.feeder.boundary_after_seek", test_media_feeder_boundary_after_seek },
    { "media.feeder.seek_applies_to_heard_track", test_media_feeder_seek_applies_to_heard_track },
    { "media.feeder.seek_large_frame_saturates", test_media_feeder_seek_large_frame_saturates },
#endif
};
LNV_TEST_SUITE_COUNT(media);
