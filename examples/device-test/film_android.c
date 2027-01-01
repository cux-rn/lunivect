/*
 * The films of the pages for sound and for colours: the device records them itself, with the encoders that it has. The pictures and the sound
 * are those of film_ios.m.
 * SPDX-License-Identifier: MIT
 */
#include "color.h"
#include "device.h"
#include "sound.h"

#include <android/log.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <media/NdkMediaCodec.h>
#include <media/NdkMediaFormat.h>
#include <media/NdkMediaMuxer.h>

#include <math.h>
#include <string.h>
#include <unistd.h>

#define FILM_W 640u
#define FILM_H 360u
#define FILM_RATE 44100u
#define FILM_STEP (FILM_RATE / DT_FILM_FPS)          /* samples for each picture */
#define FILM_SHOWN 6u                                /* pictures that the white square and the beep last */
#define FILM_WAIT_US 10000
#define FILM_PATIENCE_NS (20000 * LNV_NS_PER_MS)     /* for one piece */
#define FILM_PIECES 1000u

/* From android.media.MediaCodecInfo and MediaFormat; the NDK of API 26 has no names for them. */
#define FORMAT_NV12 21
#define FORMAT_P010 54
#define HEVC_MAIN10 2
#define RANGE_LIMITED 2
#define STANDARD_BT709 1
#define STANDARD_BT2020 6
#define TRANSFER_SDR 3
#define TRANSFER_HLG 7

/* What an encoder has made, until the file is written: its header needs all tracks. */
typedef struct Track {
    LnvStrBuf bytes;
    AMediaFormat *format;
    struct {
        size_t at, size;
        int64_t us;
        uint32_t flags;
    } piece[FILM_PIECES];
    uint32_t count;
} Track;

typedef struct Maker {
    const char *mime;
    AMediaFormat *format;        /* owned by who calls */
    uint32_t count;              /* so many pieces go in, */
    int64_t each_us, each_den;   /* piece i at i * each_us / each_den */
    /* Piece `at` into `out`, which has `cap` bytes, rows of `stride` bytes and `rows` of them before the chroma; 0: it has no room. */
    size_t (*fill)(uint32_t at, uint8_t *out, size_t cap, size_t stride, size_t rows);
    size_t stride, rows;         /* unless the encoder says something else */
} Maker;

/* ==== What is on it =========================================================================== */

static uint8_t byte_of(double v) { return (uint8_t)(v < 0.0 ? 0.0 : v > 255.0 ? 255.0 : v + 0.5); }

/* BT.709, limited range. */
static void codes(uint32_t r, uint32_t g, uint32_t b, uint8_t out[3])
{
    const double y = 0.2126 * r + 0.7152 * g + 0.0722 * b;
    out[0] = byte_of(16.0 + y * 219.0 / 255.0);
    out[1] = byte_of(128.0 + (b - y) / 1.8556 * 224.0 / 255.0);
    out[2] = byte_of(128.0 + (r - y) / 1.5748 * 224.0 / 255.0);
}

static size_t film_picture(uint32_t at, uint8_t *out, size_t cap, size_t stride, size_t rows)
{
    const uint32_t size = 72u, y0 = (FILM_H - size) / 2u;
    const uint32_t way = FILM_W - size, turn = at * 4u % (2u * way), x0 = turn < way ? turn : 2u * way - turn;
    const bool white = at % DT_FILM_FPS < FILM_SHOWN;
    uint8_t *chroma = out + stride * rows;
    uint8_t square[3];
    uint32_t x, y;
    if (stride < FILM_W || rows < FILM_H || cap < stride * rows + stride * (FILM_H / 2u - 1u) + FILM_W) return 0u;
    if (white) codes(255u, 255u, 255u, square);
    else codes(0xd0u, 0x60u, 0x20u, square);
    for (y = 0u; y < FILM_H; ++y) {
        for (x = 0u; x < FILM_W; ++x) {
            const bool in = y >= y0 && y < y0 + size && x >= x0 && x < x0 + size;
            uint8_t c[3];
            if (!in && x % 10u != 0u && x != x0 + size) {         /* the ground has a new colour in every tenth column */
                out[y * stride + x] = out[y * stride + x - 1u];
                if (y % 2u == 0u && x % 2u == 0u && x >= 2u) {
                    chroma[y / 2u * stride + x] = chroma[y / 2u * stride + x - 2u];
                    chroma[y / 2u * stride + x + 1u] = chroma[y / 2u * stride + x - 1u];
                }
                continue;
            }
            if (in) memcpy(c, square, sizeof(c));
            else codes(20u + y / 6u, 40u + x / 10u, 90u + y / 4u, c);
            out[y * stride + x] = c[0];
            if (y % 2u == 0u && x % 2u == 0u) {
                chroma[y / 2u * stride + x] = c[1];
                chroma[y / 2u * stride + x + 1u] = c[2];
            }
        }
    }
    return stride * rows + stride * (FILM_H / 2u);
}

static size_t film_sound(uint32_t at, uint8_t *out, size_t cap, size_t stride, size_t rows)
{
    const uint32_t from = at % DT_FILM_FPS * FILM_STEP, lasts = FILM_SHOWN * FILM_STEP;
    int16_t pcm[FILM_STEP];
    uint32_t i;
    LNV_UNUSED(stride);
    LNV_UNUSED(rows);
    if (cap < sizeof(pcm)) return 0u;
    for (i = 0u; i < FILM_STEP; ++i) {
        const uint32_t t = from + i;
        const double edge = t < 200u ? t / 200.0 : t + 200u > lasts ? (double)(lasts - t) / 200.0 : 1.0;          /* no click */
        pcm[i] = t < lasts ? (int16_t)(9000.0 * edge * sin(2.0 * M_PI * 880.0 * t / FILM_RATE)) : (int16_t)0;
    }
    memcpy(out, pcm, sizeof(pcm));
    return sizeof(pcm);
}

static size_t hdr_picture(uint32_t at, uint8_t *out, size_t cap, size_t stride, size_t rows)
{
    if (stride < DT_HDR_W * 2u || rows < DT_HDR_H || cap < stride * rows + stride * ((DT_HDR_H + 1u) / 2u - 1u) + DT_HDR_W * 2u) return 0u;
    dt_hdr_picture(at, DT_HDR_HLG, out, stride, out + stride * rows, stride);
    return stride * rows + stride * ((DT_HDR_H + 1u) / 2u);
}

/* ==== Making it =============================================================================== */

/* How the encoder wants its rows, where it says so (API 28). */
static void film_rows(AMediaCodec *codec, Maker *m)
{
    typedef AMediaFormat *(*InputFormat)(AMediaCodec *);
    const InputFormat ask = (InputFormat)dlsym(RTLD_DEFAULT, "AMediaCodec_getInputFormat");
    AMediaFormat *f = ask != NULL ? ask(codec) : NULL;
    int32_t v = 0;
    if (f == NULL) return;
    if (AMediaFormat_getInt32(f, "stride", &v) && v > 0) m->stride = (size_t)v;
    if (AMediaFormat_getInt32(f, "slice-height", &v) && v > 0) m->rows = (size_t)v;
    (void)AMediaFormat_delete(f);
}

/* What the encoder has ready. False: something is wrong. */
static bool film_take(AMediaCodec *codec, Track *t, bool *over)
{
    AMediaCodecBufferInfo info;
    const ssize_t i = AMediaCodec_dequeueOutputBuffer(codec, &info, 0);
    uint8_t *data;
    size_t cap = 0u;
    bool ok = true;
    if (i == AMEDIACODEC_INFO_OUTPUT_FORMAT_CHANGED) {
        if (t->format != NULL) (void)AMediaFormat_delete(t->format);
        t->format = AMediaCodec_getOutputFormat(codec);
        return t->format != NULL;
    }
    if (i < 0) return i == AMEDIACODEC_INFO_TRY_AGAIN_LATER || i == AMEDIACODEC_INFO_OUTPUT_BUFFERS_CHANGED;
    data = AMediaCodec_getOutputBuffer(codec, (size_t)i, &cap);
    if (data != NULL && info.size > 0 && (info.flags & AMEDIACODEC_BUFFER_FLAG_CODEC_CONFIG) == 0u) {       /* that is in the format, too */
        ok = t->count < FILM_PIECES && (size_t)info.offset + (size_t)info.size <= cap;
        if (ok) {
            t->piece[t->count].at = t->bytes.len;
            t->piece[t->count].size = (size_t)info.size;
            t->piece[t->count].us = info.presentationTimeUs;
            t->piece[t->count].flags = info.flags & ~(uint32_t)AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM;
            ok = lnv_strbuf_append(&t->bytes, lnv_str_make((const char *)data + info.offset, (size_t)info.size)) == LNV_OK;
            t->count += 1u;
        }
    }
    if ((info.flags & AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM) != 0u) *over = true;
    return AMediaCodec_releaseOutputBuffer(codec, (size_t)i, false) == AMEDIA_OK && ok;
}

static bool film_encode(Maker *m, Track *t)
{
    AMediaCodec *codec = AMediaCodec_createEncoderByType(m->mime);
    int64_t since = lnv_time_now_ns();
    uint32_t at = 0u, had = 0u;
    bool ok = codec != NULL && AMediaCodec_configure(codec, m->format, NULL, NULL, AMEDIACODEC_CONFIGURE_FLAG_ENCODE) == AMEDIA_OK &&
              AMediaCodec_start(codec) == AMEDIA_OK;
    bool over = false;
    if (ok) film_rows(codec, m);
    while (ok && !over) {
        const ssize_t i = at <= m->count ? AMediaCodec_dequeueInputBuffer(codec, FILM_WAIT_US) : -1;
        if (i >= 0) {
            size_t cap = 0u, size = 0u;
            uint8_t *to = AMediaCodec_getInputBuffer(codec, (size_t)i, &cap);
            const bool last = at == m->count;
            if (to != NULL && !last) size = m->fill(at, to, cap, m->stride, m->rows);
            ok = (last || size != 0u) && AMediaCodec_queueInputBuffer(codec, (size_t)i, 0, size, (uint64_t)(at * m->each_us / m->each_den),
                                                                     last ? AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM : 0u) == AMEDIA_OK;
            at += 1u;
        }
        if (ok) ok = film_take(codec, t, &over);
        if (at + t->count != had) {
            had = at + t->count;
            since = lnv_time_now_ns();
        } else if (lnv_time_now_ns() - since > FILM_PATIENCE_NS) {
            ok = false;
        } else if (at > m->count) {
            lnv_sleep_ns(LNV_NS_PER_MS);
        }
    }
    if (!ok) __android_log_print(ANDROID_LOG_WARN, "LunivectTest", "[film] %s: given up at %u of %u, %u came out", m->mime, at, m->count, t->count);
    if (codec != NULL) {
        (void)AMediaCodec_stop(codec);
        (void)AMediaCodec_delete(codec);
    }
    return ok && t->format != NULL && t->count > 0u;
}

/* The tracks by turns, as somebody who plays it reads them. */
static bool film_write(const char *path, Track *track, uint32_t tracks)
{
    const int fd = open(path, O_RDWR | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    AMediaMuxer *mux = fd >= 0 ? AMediaMuxer_new(fd, AMEDIAMUXER_OUTPUT_FORMAT_MPEG_4) : NULL;
    ssize_t number[2] = {-1, -1};
    uint32_t next[2] = {0u, 0u};
    const char *at = "open";
    bool ok = mux != NULL;
    uint32_t i;
    for (i = 0u; i < tracks && ok; ++i) {
        at = "add";
        number[i] = AMediaMuxer_addTrack(mux, track[i].format);
        ok = number[i] >= 0;
    }
    if (ok) at = "start";
    ok = ok && AMediaMuxer_start(mux) == AMEDIA_OK;
    if (ok) at = "write";
    while (ok) {
        AMediaCodecBufferInfo info;
        uint32_t who = tracks;
        for (i = 0u; i < tracks; ++i) {
            if (next[i] < track[i].count && (who == tracks || track[i].piece[next[i]].us < track[who].piece[next[who]].us)) who = i;
        }
        if (who == tracks) break;
        memset(&info, 0, sizeof(info));
        info.offset = (int32_t)track[who].piece[next[who]].at;
        info.size = (int32_t)track[who].piece[next[who]].size;
        info.presentationTimeUs = track[who].piece[next[who]].us;
        info.flags = track[who].piece[next[who]].flags;
        ok = AMediaMuxer_writeSampleData(mux, (size_t)number[who], (const uint8_t *)track[who].bytes.data, &info) == AMEDIA_OK;
        next[who] += 1u;
    }
    if (ok) at = "stop";
    ok = ok && AMediaMuxer_stop(mux) == AMEDIA_OK;
    if (!ok) __android_log_print(ANDROID_LOG_WARN, "LunivectTest", "[film] the file: failed to %s", at);
    if (mux != NULL) (void)AMediaMuxer_delete(mux);
    if (fd >= 0) (void)close(fd);
    if (!ok) (void)unlink(path);
    return ok;
}

static AMediaFormat *video_format(const char *mime, uint32_t w, uint32_t h, uint32_t fps, int32_t rate, int32_t format, int32_t standard, int32_t transfer)
{
    AMediaFormat *f = AMediaFormat_new();
    if (f == NULL) return NULL;
    AMediaFormat_setString(f, "mime", mime);
    AMediaFormat_setInt32(f, "width", (int32_t)w);
    AMediaFormat_setInt32(f, "height", (int32_t)h);
    AMediaFormat_setInt32(f, "frame-rate", (int32_t)fps);
    AMediaFormat_setInt32(f, "bitrate", rate);
    AMediaFormat_setInt32(f, "i-frame-interval", 1);
    AMediaFormat_setInt32(f, "color-format", format);
    AMediaFormat_setInt32(f, "color-standard", standard);
    AMediaFormat_setInt32(f, "color-transfer", transfer);
    AMediaFormat_setInt32(f, "color-range", RANGE_LIMITED);
    return f;
}

static void track_begin(Track *t)
{
    memset(t, 0, sizeof(*t));
    lnv_strbuf_init(&t->bytes, lnv_default_allocator());
}

static void track_end(Track *t)
{
    if (t->format != NULL) (void)AMediaFormat_delete(t->format);
    lnv_strbuf_destroy(&t->bytes);
}

LnvResult dt_device_film(const char *path)
{
    static Track track[2];                                     /* one film is made at a time */
    AMediaFormat *video = video_format("video/avc", FILM_W, FILM_H, DT_FILM_FPS, 1500000, FORMAT_NV12, STANDARD_BT709, TRANSFER_SDR);
    AMediaFormat *audio = AMediaFormat_new();
    Maker m;
    bool ok = video != NULL && audio != NULL;
    track_begin(&track[0]);
    track_begin(&track[1]);
    if (ok) {
        memset(&m, 0, sizeof(m));
        m.mime = "video/avc";
        m.format = video;
        m.count = DT_FILM_PICTURES;
        m.each_us = 1000000;
        m.each_den = (int64_t)DT_FILM_FPS;
        m.fill = film_picture;
        m.stride = FILM_W;
        m.rows = FILM_H;
        ok = film_encode(&m, &track[0]);
    }
    if (ok) {
        AMediaFormat_setString(audio, "mime", "audio/mp4a-latm");
        AMediaFormat_setInt32(audio, "sample-rate", (int32_t)FILM_RATE);
        AMediaFormat_setInt32(audio, "channel-count", 1);
        AMediaFormat_setInt32(audio, "bitrate", 64000);
        AMediaFormat_setInt32(audio, "aac-profile", 2);        /* LC */
        m.mime = "audio/mp4a-latm";
        m.format = audio;
        m.fill = film_sound;
        ok = film_encode(&m, &track[1]) && film_write(path, track, 2u);
    }
    track_end(&track[1]);
    track_end(&track[0]);
    if (audio != NULL) (void)AMediaFormat_delete(audio);
    if (video != NULL) (void)AMediaFormat_delete(video);
    return ok ? LNV_OK : LNV_ERR_UNSUPPORTED;
}

LnvResult dt_device_film_hdr(const char *path)
{
    static Track track;
    AMediaFormat *video = video_format("video/hevc", DT_HDR_W, DT_HDR_H, DT_HDR_FPS, 4000000, FORMAT_P010, STANDARD_BT2020, TRANSFER_HLG);
    Maker m;
    bool ok = video != NULL;
    track_begin(&track);
    if (ok) {
        AMediaFormat_setInt32(video, "profile", HEVC_MAIN10);
        memset(&m, 0, sizeof(m));
        m.mime = "video/hevc";
        m.format = video;
        m.count = DT_HDR_FRAMES;
        m.each_us = 1000000;
        m.each_den = (int64_t)DT_HDR_FPS;
        m.fill = hdr_picture;
        m.stride = DT_HDR_W * 2u;
        m.rows = DT_HDR_H;
        ok = film_encode(&m, &track) && film_write(path, &track, 1u);
    }
    track_end(&track);
    if (video != NULL) (void)AMediaFormat_delete(video);
    return ok ? LNV_OK : LNV_ERR_UNSUPPORTED;
}
