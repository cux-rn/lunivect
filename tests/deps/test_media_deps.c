/* Link and run check for the vendored Media audio codec stack (T3-DEP-01):
 * dr_libs (dr_wav, dr_flac, dr_mp3), libogg 1.3.6, libopus 1.6.1, and libvorbis 1.3.7+2026-08-04.
 * SPDX-License-Identifier: MIT */
#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define DRWAV_API static
#define DRWAV_PRIVATE static
#define DR_WAV_NO_STDIO
#define DR_WAV_IMPLEMENTATION
#define DRFLAC_API static
#define DRFLAC_PRIVATE static
#define DR_FLAC_NO_STDIO
#define DR_FLAC_IMPLEMENTATION
#define DRMP3_API static
#define DRMP3_PRIVATE static
#define DR_MP3_NO_STDIO
#define DR_MP3_IMPLEMENTATION
#if defined(__clang__)
#  pragma clang diagnostic push
#  pragma clang diagnostic ignored "-Weverything"
#elif defined(__GNUC__)
#  pragma GCC diagnostic push
#  pragma GCC diagnostic ignored "-Wconversion"
#  pragma GCC diagnostic ignored "-Wshadow"
#  pragma GCC diagnostic ignored "-Wcast-qual"
#  pragma GCC diagnostic ignored "-Wpedantic"
#  pragma GCC diagnostic ignored "-Wunused-function"
#  pragma GCC diagnostic ignored "-Wunused-parameter"
#  pragma GCC diagnostic ignored "-Wundef"
#elif defined(_MSC_VER)
#  pragma warning(push, 0)
#endif
#include <dr_wav.h>
#include <dr_flac.h>
#include <dr_mp3.h>
#if defined(__clang__)
#  pragma clang diagnostic pop
#elif defined(__GNUC__)
#  pragma GCC diagnostic pop
#elif defined(_MSC_VER)
#  pragma warning(pop)
#endif

#if defined(LNV_DEPS_HAS_OGG)
#  include <ogg/ogg.h>
#endif
#if defined(LNV_DEPS_HAS_OPUS)
#  include <opus.h>
#endif
#if defined(LNV_DEPS_HAS_VORBIS)
#  include <vorbis/codec.h>
#  include <vorbis/vorbisfile.h>
#endif

static int failures;

#define CHECK(cond)                                                               \
    do {                                                                          \
        if (!(cond)) {                                                            \
            printf("deps.media: FAILED: %s (line %d)\n", #cond, __LINE__);        \
            failures++;                                                           \
        }                                                                         \
    } while (0)

static void put_u16le_(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
}

static void put_u32le_(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static void test_dr_libs(void)
{
    /* Synthesize a valid 16-frame 16-bit mono 48 kHz WAV in memory. */
    uint8_t wav[44 + 16 * 2];
    int16_t pcm_out[16];
    drwav w;
    drflac *flac;
    drmp3 mp3;
    static const uint8_t garbage[64] = { 0xDE, 0xAD, 0xBE, 0xEF, 0x01, 0x02 };

    memcpy(wav + 0, "RIFF", 4);
    put_u32le_(wav + 4, (uint32_t)(sizeof(wav) - 8));
    memcpy(wav + 8, "WAVE", 4);
    memcpy(wav + 12, "fmt ", 4);
    put_u32le_(wav + 16, 16u);
    put_u16le_(wav + 20, 1u);       /* PCM */
    put_u16le_(wav + 22, 1u);       /* mono */
    put_u32le_(wav + 24, 48000u);   /* sample rate */
    put_u32le_(wav + 28, 96000u);   /* byte rate */
    put_u16le_(wav + 32, 2u);       /* block align */
    put_u16le_(wav + 34, 16u);      /* bits per sample */
    memcpy(wav + 36, "data", 4);
    put_u32le_(wav + 40, 32u);
    for (int i = 0; i < 16; ++i) {
        int16_t s = (int16_t)(i * 1000 - 8000);
        put_u16le_(wav + 44 + (size_t)i * 2u, (uint16_t)s);
    }

    CHECK(drwav_init_memory(&w, wav, sizeof(wav), NULL) == DRWAV_TRUE);
    CHECK(w.channels == 1u && w.sampleRate == 48000u && w.bitsPerSample == 16u);
    CHECK(drwav_read_pcm_frames_s16(&w, 16u, pcm_out) == 16u);
    for (int i = 0; i < 16; ++i) {
        CHECK(pcm_out[i] == (int16_t)(i * 1000 - 8000));
    }
    drwav_uninit(&w);

    flac = drflac_open_memory(garbage, sizeof(garbage), NULL);
    CHECK(flac == NULL);
    CHECK(drmp3_init_memory(&mp3, garbage, sizeof(garbage), NULL) == DRMP3_FALSE);
    printf("deps.media: dr_libs (dr_wav/dr_flac/dr_mp3) ok\n");
}

#if defined(LNV_DEPS_HAS_OGG)
static void test_ogg(void)
{
    unsigned char payload[] = "lunivect-ogg-smoke";
    ogg_stream_state os_enc, os_dec;
    ogg_sync_state oy;
    ogg_packet pkt_in, pkt_out;
    ogg_page og_out, og_in;
    char *buf;

    CHECK(ogg_stream_init(&os_enc, 0x12345678) == 0);
    memset(&pkt_in, 0, sizeof(pkt_in));
    pkt_in.packet = payload;
    pkt_in.bytes = (long)sizeof(payload);
    pkt_in.b_o_s = 1;
    pkt_in.e_o_s = 1;
    pkt_in.granulepos = 480;
    CHECK(ogg_stream_packetin(&os_enc, &pkt_in) == 0);
    CHECK(ogg_stream_flush(&os_enc, &og_out) != 0);

    ogg_sync_init(&oy);
    buf = ogg_sync_buffer(&oy, og_out.header_len + og_out.body_len);
    CHECK(buf != NULL);
    memcpy(buf, og_out.header, (size_t)og_out.header_len);
    memcpy(buf + og_out.header_len, og_out.body, (size_t)og_out.body_len);
    CHECK(ogg_sync_wrote(&oy, og_out.header_len + og_out.body_len) == 0);
    CHECK(ogg_sync_pageout(&oy, &og_in) == 1);

    CHECK(ogg_stream_init(&os_dec, ogg_page_serialno(&og_in)) == 0);
    CHECK(ogg_stream_pagein(&os_dec, &og_in) == 0);
    CHECK(ogg_stream_packetout(&os_dec, &pkt_out) == 1);
    CHECK(pkt_out.bytes == (long)sizeof(payload));
    CHECK(memcmp(pkt_out.packet, payload, sizeof(payload)) == 0);

    ogg_stream_clear(&os_dec);
    ogg_sync_clear(&oy);
    ogg_stream_clear(&os_enc);
    printf("deps.media: libogg 1.3.6 ok\n");
}
#endif

#if defined(LNV_DEPS_HAS_OPUS)
static void test_opus(void)
{
    int err = 0;
    OpusEncoder *enc;
    OpusDecoder *dec;
    float in_pcm[960 * 2];
    float out_pcm[960 * 2];
    unsigned char pkt[1276];
    opus_int32 pkt_len;
    int decoded;
    double energy = 0.0;

    printf("deps.media: %s\n", opus_get_version_string());
    CHECK(strcmp(opus_get_version_string(), "libopus 1.6.1") == 0);

    enc = opus_encoder_create(48000, 2, OPUS_APPLICATION_AUDIO, &err);
    CHECK(enc != NULL && err == OPUS_OK);
    dec = opus_decoder_create(48000, 2, &err);
    CHECK(dec != NULL && err == OPUS_OK);
    if (!enc || !dec) {
        if (enc) opus_encoder_destroy(enc);
        if (dec) opus_decoder_destroy(dec);
        return;
    }

    for (int blk = 0; blk < 4; ++blk) {
        for (int i = 0; i < 960; ++i) {
            float v = (float)(0.5 * sin(2.0 * 3.14159265358979323846 * 440.0 * (double)(blk * 960 + i) / 48000.0));
            in_pcm[i * 2] = v;
            in_pcm[i * 2 + 1] = v;
        }
        pkt_len = opus_encode_float(enc, in_pcm, 960, pkt, (opus_int32)sizeof(pkt));
        CHECK(pkt_len > 0);
        decoded = opus_decode_float(dec, pkt, pkt_len, out_pcm, 960, 0);
        CHECK(decoded == 960);
        for (int i = 0; i < decoded * 2; ++i) {
            CHECK(isfinite(out_pcm[i]));
            energy += (double)out_pcm[i] * (double)out_pcm[i];
        }
    }
    CHECK(energy > 50.0);

    opus_decoder_destroy(dec);
    opus_encoder_destroy(enc);
}
#endif

#if defined(LNV_DEPS_HAS_VORBIS)
typedef struct MemReader_ {
    const uint8_t *data;
    size_t size;
    size_t pos;
} MemReader_;

static size_t mem_read_(void *ptr, size_t size, size_t nmemb, void *datasource)
{
    MemReader_ *r = (MemReader_ *)datasource;
    size_t avail = r->size - r->pos;
    size_t want = size * nmemb;
    if (size == 0u || avail == 0u) return 0u;
    if (want > avail) want = (avail / size) * size;
    memcpy(ptr, r->data + r->pos, want);
    r->pos += want;
    return want / size;
}

static void test_vorbis(void)
{
    static const uint8_t garbage[64] = { 'O', 'g', 'g', 'S', 0xFF, 0x00 };
    MemReader_ r = { garbage, sizeof(garbage), 0u };
    ov_callbacks cbs = { mem_read_, NULL, NULL, NULL };
    OggVorbis_File vf;
    int rc;

    printf("deps.media: %s\n", vorbis_version_string());
    CHECK(vorbis_version_string() != NULL);
    rc = ov_open_callbacks(&r, &vf, NULL, 0, cbs);
    CHECK(rc < 0);
}
#endif

int main(void)
{
    test_dr_libs();
#if defined(LNV_DEPS_HAS_OGG)
    test_ogg();
#endif
#if defined(LNV_DEPS_HAS_OPUS)
    test_opus();
#endif
#if defined(LNV_DEPS_HAS_VORBIS)
    test_vorbis();
#endif
    return failures == 0 ? 0 : 1;
}
