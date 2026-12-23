/*
 * Lunivect Media - LnvMediaReader abstraction, container sniffing, track probing & caps
 * (T3-MED-01, RFC-0013, ADR-0015).
 * SPDX-License-Identifier: MIT
 */
#include "media_internal.h"

#if defined(_WIN32)
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <windows.h>
#else
#  include <errno.h>
#  include <fcntl.h>
#  include <sys/stat.h>
#  include <unistd.h>
#endif

/* ==== Leading ID3v2 Header Helper ============================================================ */

bool lnv_media_peek_id3v2_size_(const uint8_t *hdr10, uint64_t *out_total_size, uint8_t *out_ver_major)
{
    uint32_t body_sz;
    uint64_t total;
    if (hdr10 == NULL) return false;
    if (hdr10[0] != 'I' || hdr10[1] != 'D' || hdr10[2] != '3') return false;
    if (hdr10[3] < 2u || hdr10[3] > 4u || hdr10[4] == 0xFFu) return false;
    if ((hdr10[6] & 0x80u) != 0u || (hdr10[7] & 0x80u) != 0u
        || (hdr10[8] & 0x80u) != 0u || (hdr10[9] & 0x80u) != 0u) {
        return false;
    }
    body_sz = ((uint32_t)hdr10[6] << 21)
            | ((uint32_t)hdr10[7] << 14)
            | ((uint32_t)hdr10[8] << 7)
            | (uint32_t)hdr10[9];
    total = 10ULL + (uint64_t)body_sz;
    if (hdr10[3] == 4u && (hdr10[5] & 0x10u) != 0u) {
        total += 10ULL; /* ID3v2.4 footer */
    }
    if (total > LNV_MEDIA_MAX_ID3V2_SKIP_BYTES) {
        return false;
    }
    if (out_total_size != NULL) *out_total_size = total;
    if (out_ver_major != NULL) *out_ver_major = hdr10[3];
    return true;
}

/* ==== Audio Parameter Validation (ADR-0015 §3) =============================================== */

LnvResult lnv_media_validate_audio_params_(LnvContext *ctx, uint32_t channels, uint32_t sample_rate,
                                           uint64_t total_frames)
{
    if (channels == 0u || sample_rate == 0u) {
        return lnv_context_fail(ctx, LNV_ERR_INVALID_DATA,
                                "media: corrupt audio stream header (channels=%u, sample_rate=%u)",
                                (unsigned)channels, (unsigned)sample_rate);
    }
    if (channels > LNV_MEDIA_MAX_CHANNELS
        || sample_rate < LNV_MEDIA_MIN_SAMPLE_RATE
        || sample_rate > LNV_MEDIA_MAX_SAMPLE_RATE) {
        return lnv_context_fail(ctx, LNV_ERR_UNSUPPORTED,
                                "media: unsupported audio parameters (channels=%u, sample_rate=%u)",
                                (unsigned)channels, (unsigned)sample_rate);
    }
    if (total_frames > LNV_MEDIA_MAX_TOTAL_FRAMES) {
        return lnv_context_fail(ctx, LNV_ERR_LIMIT_EXCEEDED,
                                "media: declared total_frames (%llu) exceeds 24h@384kHz cap",
                                (unsigned long long)total_frames);
    }
    return LNV_OK;
}

/* ==== Internal Reader Implementation ========================================================= */

static int64_t lnv_mr_read_raw_(LnvMediaReader_ *r, void *out_buf, size_t bytes)
{
    if (bytes == 0u) return 0;
    switch (r->kind) {
        case LNV_MR_NATIVE_FILE: {
#if defined(_WIN32)
            HANDLE h = (HANDLE)r->win_handle;
            uint8_t *dst = (uint8_t *)out_buf;
            size_t total_read = 0u;
            while (total_read < bytes) {
                size_t rem = bytes - total_read;
                DWORD chunk = rem > 0x40000000u ? 0x40000000u : (DWORD)rem;
                DWORD got = 0;
                if (!ReadFile(h, dst + total_read, chunk, &got, NULL)) {
                    return -1;
                }
                if (got == 0) break;
                total_read += (size_t)got;
            }
            return (int64_t)total_read;
#else
            uint8_t *dst = (uint8_t *)out_buf;
            size_t total_read = 0u;
            while (total_read < bytes) {
                size_t rem = bytes - total_read;
                if (rem > 0x40000000u) rem = 0x40000000u;
                ssize_t got = read(r->posix_fd, dst + total_read, rem);
                if (got < 0) {
                    if (errno == EINTR) continue;
                    return -1;
                }
                if (got == 0) break;
                total_read += (size_t)got;
            }
            return (int64_t)total_read;
#endif
        }
        case LNV_MR_VFS: {
            size_t got = 0u;
            LnvResult res = r->vfs->read(r->vfs->user, r->vfs_file, out_buf, bytes, &got);
            if (res != LNV_OK) return -1;
            r->vfs_pos += (int64_t)got;
            return (int64_t)got;
        }
        case LNV_MR_MEMORY: {
            size_t avail = (r->mem_pos < r->mem_size) ? (r->mem_size - r->mem_pos) : 0u;
            size_t take = bytes < avail ? bytes : avail;
            if (take > 0u) {
                memcpy(out_buf, r->mem_data + r->mem_pos, take);
                r->mem_pos += take;
            }
            return (int64_t)take;
        }
        case LNV_MR_CUSTOM:
            if (r->custom.read == NULL) return -1;
            return r->custom.read(r->custom.user, out_buf, bytes);
        default:
            return -1;
    }
}

int64_t lnv_mr_read_(LnvMediaReader_ *r, void *out_buf, size_t bytes)
{
    uint8_t *dst = (uint8_t *)out_buf;
    size_t done = 0u;
    if (r == NULL || (out_buf == NULL && bytes > 0u)) return -1;
    if (bytes == 0u) return 0;

    if (r->use_prefix && r->prefix_pos < r->prefix_len) {
        size_t avail = r->prefix_len - r->prefix_pos;
        size_t take = bytes < avail ? bytes : avail;
        memcpy(dst, r->prefix_buf + r->prefix_pos, take);
        r->prefix_pos += take;
        done += take;
        if (done == bytes) return (int64_t)done;
    }

    {
        int64_t got = lnv_mr_read_raw_(r, dst + done, bytes - done);
        if (got < 0) return done > 0u ? (int64_t)done : -1;
        done += (size_t)got;
    }
    return (int64_t)done;
}

bool lnv_mr_read_exact_(LnvMediaReader_ *r, void *out_buf, size_t bytes)
{
    uint8_t *dst = (uint8_t *)out_buf;
    size_t got_total = 0u;
    while (got_total < bytes) {
        int64_t n = lnv_mr_read_(r, dst + got_total, bytes - got_total);
        if (n <= 0) return false;
        got_total += (size_t)n;
    }
    return true;
}

static int64_t lnv_mr_read_at_locked_(LnvMediaReader_ *r, int64_t offset, void *out_buf, size_t bytes)
{
    if (r->is_seekable) {
        int64_t size = lnv_mr_size_(r); /* known since the file was opened, if it has picture and sound */
        if (offset < 0) return -1;
        if (size >= 0 && offset >= size) return 0;
        if (lnv_mr_seek_(r, offset, LNV_MEDIA_SEEK_SET) < 0) return -1;
    }
    return lnv_mr_read_(r, out_buf, bytes);
}

int64_t lnv_mr_read_at_(LnvMediaReader_ *r, int64_t offset, void *out_buf, size_t bytes)
{
    uint8_t *dst = (uint8_t *)out_buf;
    size_t done = 0u;
    int64_t n = 0;
    if (r == NULL) return -1;
    lnv_mutex_lock(&r->at_mutex);
    while (done < bytes) {
        n = lnv_mr_read_at_locked_(r, offset + (int64_t)done, dst + done, bytes - done);
        if (n <= 0) break;
        done += (size_t)n;
    }
    lnv_mutex_unlock(&r->at_mutex);
    /* The next call would be too late for the error: there is none after what looks like the end. A stream that cannot
     * seek could not give these bytes again. */
    if (n < 0 && (done == 0u || r->is_seekable)) return -1;
    return (int64_t)done;
}

bool lnv_mr_read_exact_at_(LnvMediaReader_ *r, int64_t offset, void *out_buf, size_t bytes)
{
    const int64_t got = lnv_mr_read_at_(r, offset, out_buf, bytes);
    return got >= 0 && (size_t)got == bytes;
}

#if defined(_WIN32)
int64_t lnv_mf_stream_seek_(LnvMediaReader_ *r, uint64_t pos, int64_t offset, bool relative)
{
    int64_t to = offset, size, at;
    if (relative) {
        if (offset > 0 && pos > (uint64_t)(INT64_MAX - offset)) return -1;
        to = (int64_t)pos + offset;
    }
    if (!r->is_seekable) { /* within what is buffered; it has no other reader */
        lnv_mutex_lock(&r->at_mutex);
        at = lnv_mr_seek_(r, to, LNV_MEDIA_SEEK_SET);
        lnv_mutex_unlock(&r->at_mutex);
        return at;
    }
    size = lnv_mr_size_(r);
    return to < 0 || (size >= 0 && to > size) ? -1 : to;
}

#endif

#if defined(_WIN32) || defined(__APPLE__)
/* Put `count` bytes that belong at `at` into what has been read from `pos` on, as far as they lie in it. */
static void lnv_mp4_stream_patch_(uint8_t *buf, int64_t got, int64_t pos, int64_t at, const uint8_t *bytes, uint32_t count)
{
    uint32_t i;
    if (at <= pos - (int64_t)count || at - pos >= got) return;
    for (i = 0u; i < count; ++i) {
        const int64_t k = at + (int64_t)i - pos;
        if (k >= 0 && k < got) buf[k] = bytes[i];
    }
}

int64_t lnv_mp4_stream_read_(LnvMediaReader_ *r, uint64_t pos, void *out_buf, size_t bytes, int64_t trak_at)
{
    static const uint8_t k_free[4] = { 'f', 'r', 'e', 'e' };
    const int64_t got = lnv_mr_read_at_(r, (int64_t)pos, out_buf, bytes);
    uint8_t *buf = (uint8_t *)out_buf;
    uint32_t i;
    if (got <= 0) return got;
    for (i = 0u; i < r->mp4_trak_count; ++i) {
        const bool wanted = r->mp4_trak_at[i] == trak_at;
        const int64_t hide = wanted ? r->mp4_edts_at[i] : (r->mp4_fragmented ? 0 : r->mp4_trak_at[i]);
        if (hide > 0) lnv_mp4_stream_patch_(buf, got, (int64_t)pos, hide, k_free, 4u);
    }
    if (r->mp4_length_at > 0) {
        uint8_t length[8];
        for (i = 0u; i < r->mp4_length_bytes; ++i) {
            length[i] = (uint8_t)(r->mp4_length >> (8u * (r->mp4_length_bytes - 1u - i)));
        }
        lnv_mp4_stream_patch_(buf, got, (int64_t)pos, r->mp4_length_at, length, r->mp4_length_bytes);
    }
    return got;
}
#endif

int64_t lnv_mr_seek_(LnvMediaReader_ *r, int64_t offset, LnvMediaSeekOrigin origin)
{
    if (r == NULL) return -1;
    if (!r->is_seekable) {
        /* Allow seeking within the buffered prefix window for unseekable streams. */
        if (r->use_prefix) {
            int64_t target = 0;
            if (origin == LNV_MEDIA_SEEK_SET) target = offset;
            else if (origin == LNV_MEDIA_SEEK_CUR) target = (int64_t)r->prefix_pos + offset;
            else return -1;
            if (target >= 0 && (size_t)target <= r->prefix_len && r->prefix_pos <= r->prefix_len) {
                r->prefix_pos = (size_t)target;
                return target;
            }
        }
        return -1;
    }
    switch (r->kind) {
        case LNV_MR_NATIVE_FILE: {
#if defined(_WIN32)
            HANDLE h = (HANDLE)r->win_handle;
            LARGE_INTEGER li, out_li;
            DWORD method = FILE_BEGIN;
            if (origin == LNV_MEDIA_SEEK_CUR) method = FILE_CURRENT;
            else if (origin == LNV_MEDIA_SEEK_END) method = FILE_END;
            li.QuadPart = offset;
            if (!SetFilePointerEx(h, li, &out_li, method)) return -1;
            return (int64_t)out_li.QuadPart;
#else
            int whence = SEEK_SET;
            off_t res;
            if (origin == LNV_MEDIA_SEEK_CUR) whence = SEEK_CUR;
            else if (origin == LNV_MEDIA_SEEK_END) whence = SEEK_END;
            res = lseek(r->posix_fd, (off_t)offset, whence);
            return (res < 0) ? -1 : (int64_t)res;
#endif
        }
        case LNV_MR_VFS: {
            int64_t target = 0;
            if (r->vfs == NULL || r->vfs->seek == NULL) return -1;
            if (origin == LNV_MEDIA_SEEK_SET) target = offset;
            else if (origin == LNV_MEDIA_SEEK_CUR) target = r->vfs_pos + offset;
            else if (origin == LNV_MEDIA_SEEK_END) {
                if (r->total_size < 0) return -1;
                target = r->total_size + offset;
            } else {
                return -1;
            }
            if (target < 0) return -1;
            if (r->vfs->seek(r->vfs->user, r->vfs_file, (uint64_t)target) != LNV_OK) {
                return -1;
            }
            r->vfs_pos = target;
            return target;
        }
        case LNV_MR_MEMORY: {
            int64_t target = 0;
            if (origin == LNV_MEDIA_SEEK_SET) target = offset;
            else if (origin == LNV_MEDIA_SEEK_CUR) target = (int64_t)r->mem_pos + offset;
            else if (origin == LNV_MEDIA_SEEK_END) target = (int64_t)r->mem_size + offset;
            else return -1;
            if (target < 0 || (uint64_t)target > (uint64_t)r->mem_size) return -1;
            r->mem_pos = (size_t)target;
            return target;
        }
        case LNV_MR_CUSTOM:
            if (r->custom.seek == NULL) return -1;
            return r->custom.seek(r->custom.user, offset, origin);
        default:
            return -1;
    }
}

int64_t lnv_mr_tell_(LnvMediaReader_ *r)
{
    if (r == NULL) return -1;
    if (!r->is_seekable && r->use_prefix && r->prefix_pos < r->prefix_len) {
        return (int64_t)r->prefix_pos;
    }
    switch (r->kind) {
        case LNV_MR_NATIVE_FILE:
            return lnv_mr_seek_(r, 0, LNV_MEDIA_SEEK_CUR);
        case LNV_MR_VFS:
            return r->vfs_pos;
        case LNV_MR_MEMORY:
            return (int64_t)r->mem_pos;
        case LNV_MR_CUSTOM:
            if (r->custom.tell != NULL) return r->custom.tell(r->custom.user);
            if (r->custom.seek != NULL) return r->custom.seek(r->custom.user, 0, LNV_MEDIA_SEEK_CUR);
            return -1;
        default:
            return -1;
    }
}

int64_t lnv_mr_size_(LnvMediaReader_ *r)
{
    if (r == NULL) return -1;
    if (r->total_size >= 0) return r->total_size;
    if (r->kind == LNV_MR_CUSTOM && r->custom.total_size != NULL) {
        int64_t sz = r->custom.total_size(r->custom.user);
        if (sz >= 0) {
            r->total_size = sz;
            return sz;
        }
    }
    return -1;
}

bool lnv_mr_get_fd_(LnvMediaReader_ *r, LnvMediaReaderFd *out_fd)
{
    if (r == NULL || out_fd == NULL) return false;
    out_fd->fd = -1;
    out_fd->offset = 0;
    out_fd->length = -1;
    if (r->kind == LNV_MR_NATIVE_FILE) {
#if !defined(_WIN32)
        if (r->posix_fd >= 0) {
            out_fd->fd = r->posix_fd;
            out_fd->offset = 0;
            out_fd->length = r->total_size;
            return true;
        }
#endif
        return false;
    }
    if (r->kind == LNV_MR_CUSTOM && r->custom.get_fd != NULL) {
        return r->custom.get_fd(r->custom.user, out_fd);
    }
    return false;
}

void lnv_mr_cancel_(LnvMediaReader_ *r)
{
    if (r != NULL && r->kind == LNV_MR_CUSTOM && r->custom.cancel != NULL) {
        r->custom.cancel(r->custom.user);
    }
}

void lnv_mr_close_(LnvMediaReader_ *r)
{
    if (r == NULL) return;
    if (r->has_at_mutex) lnv_mutex_destroy(&r->at_mutex);
    r->has_at_mutex = false;
    if (r->prefix_buf != NULL && r->alloc != NULL) {
        lnv_free(r->alloc, r->prefix_buf, r->prefix_cap, 1u);
        r->prefix_buf = NULL;
        r->prefix_cap = 0u;
        r->prefix_len = 0u;
    }
    switch (r->kind) {
        case LNV_MR_NATIVE_FILE:
#if defined(_WIN32)
            if (r->win_handle != NULL && r->win_handle != INVALID_HANDLE_VALUE) {
                CloseHandle((HANDLE)r->win_handle);
                r->win_handle = NULL;
            }
#else
            if (r->posix_fd >= 0) {
                close(r->posix_fd);
                r->posix_fd = -1;
            }
#endif
            break;
        case LNV_MR_VFS:
            if (r->vfs != NULL && r->vfs_file != NULL) {
                r->vfs->close(r->vfs->user, r->vfs_file);
                r->vfs_file = NULL;
            }
            break;
        case LNV_MR_MEMORY:
            if (r->mem_owned != NULL && r->alloc != NULL) {
                lnv_free(r->alloc, r->mem_owned, r->mem_size, 1u);
                r->mem_owned = NULL;
            }
            break;
        case LNV_MR_CUSTOM:
            if (r->custom.close != NULL) {
                r->custom.close(r->custom.user);
                r->custom.close = NULL;
            }
            break;
        default:
            break;
    }
    r->kind = LNV_MR_NONE;
}

/* ==== Runtime Audio Codec Capabilities (ADR-0015 §1, RFC-0013 §3.1) ========================== */

LnvResult lnv_media_audio_caps(LnvContext *ctx, LnvMediaCodecCaps *out_caps,
                               uint32_t max, uint32_t *out_count)
{
    LnvMediaCodecCaps table[7];
    uint32_t count = 7u;
    uint32_t copy_n;

    if (ctx == NULL || out_count == NULL) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    if (max > 0u && out_caps == NULL) {
        return LNV_ERR_INVALID_ARGUMENT;
    }

    memset(table, 0, sizeof(table));

    /* Layer 1: dr_libs (always built when LNV_ENABLE_MEDIA=ON) */
    table[0].codec = LNV_MEDIA_CODEC_WAV;
    table[0].layer = LNV_MEDIA_LAYER_BUILTIN_DR_LIBS;
    table[0].supported = true;
    table[0].supports_integer_passthrough = true;
    table[0].supports_custom_reader = true;
    table[0].supports_fd_reader = true;
    snprintf(table[0].detail, sizeof(table[0].detail), "%s", "dr_wav (PCM/IEEE/RF64)");

    table[1].codec = LNV_MEDIA_CODEC_FLAC;
    table[1].layer = LNV_MEDIA_LAYER_BUILTIN_DR_LIBS;
    table[1].supported = true;
    table[1].supports_integer_passthrough = true;
    table[1].supports_custom_reader = true;
    table[1].supports_fd_reader = true;
    snprintf(table[1].detail, sizeof(table[1].detail), "%s", "dr_flac (16/24-bit bitperfect)");

    table[2].codec = LNV_MEDIA_CODEC_MP3;
    table[2].layer = LNV_MEDIA_LAYER_BUILTIN_DR_LIBS;
    table[2].supported = true;
    table[2].supports_integer_passthrough = false;
    table[2].supports_custom_reader = true;
    table[2].supports_fd_reader = true;
    snprintf(table[2].detail, sizeof(table[2].detail), "%s", "dr_mp3 (LAME/Xing gapless)");

    /* Layer 2: xiph (Ogg Opus / Ogg Vorbis) */
    table[3].codec = LNV_MEDIA_CODEC_OPUS;
#if defined(LNV_MEDIA_HAS_OPUS)
    table[3].layer = LNV_MEDIA_LAYER_XIPH;
    table[3].supported = true;
    table[3].supports_integer_passthrough = false;
    table[3].supports_custom_reader = true;
    table[3].supports_fd_reader = true;
    snprintf(table[3].detail, sizeof(table[3].detail), "%s", "libogg+libopus 1.6.1 (decode-only)");
#else
    table[3].layer = LNV_MEDIA_LAYER_NONE;
    table[3].supported = false;
    snprintf(table[3].detail, sizeof(table[3].detail), "%s", "disabled (LNV_MEDIA_CODEC_OPUS=OFF)");
#endif

    table[4].codec = LNV_MEDIA_CODEC_VORBIS;
#if defined(LNV_MEDIA_HAS_VORBIS)
    table[4].layer = LNV_MEDIA_LAYER_XIPH;
    table[4].supported = true;
    table[4].supports_integer_passthrough = false;
    table[4].supports_custom_reader = true;
    table[4].supports_fd_reader = true;
    snprintf(table[4].detail, sizeof(table[4].detail), "%s", "libogg+libvorbisfile");
#else
    table[4].layer = LNV_MEDIA_LAYER_NONE;
    table[4].supported = false;
    snprintf(table[4].detail, sizeof(table[4].detail), "%s", "disabled (LNV_MEDIA_CODEC_VORBIS=OFF)");
#endif

    /* Layer 3: Platform native frameworks (runtime-probed, NEVER hardcoded!) */
    table[5].codec = LNV_MEDIA_CODEC_AAC;
    table[6].codec = LNV_MEDIA_CODEC_ALAC;
    lnv_media_platform_probe_caps_(ctx, &table[5], &table[6]);

    *out_count = count;
    if (out_caps != NULL && max > 0u) {
        copy_n = max < count ? max : count;
        memcpy(out_caps, table, (size_t)copy_n * sizeof(LnvMediaCodecCaps));
    }
    return LNV_OK;
}

/* ==== Container Magic Sniffing & Routing ===================================================== */

static bool lnv_media_is_mpeg_audio_sync_(const uint8_t *p, size_t avail, bool *out_is_adts)
{
    uint32_t hdr;
    uint32_t ver, layer, bitrate_idx, srate_idx;
    if (avail < 4u) return false;
    if (p[0] != 0xFFu || (p[1] & 0xE0u) != 0xE0u) return false;
    hdr = lnv_media_rd_u32be_(p);
    ver         = (hdr >> 19) & 0x3u;
    layer       = (hdr >> 17) & 0x3u;
    bitrate_idx = (hdr >> 12) & 0xFu;
    srate_idx   = (hdr >> 10) & 0x3u;
    if (layer == 0u) {
        /* ADTS AAC sync: 12-bit 0xFFF, layer==00, profile != 3, srate_idx < 13 */
        uint32_t adts_srate = (p[2] >> 2) & 0xFu;
        if ((p[1] & 0xF6u) == 0xF0u && adts_srate < 13u) {
            if (out_is_adts != NULL) *out_is_adts = true;
            return true;
        }
        return false;
    }
    if (ver == 1u || bitrate_idx == 15u || srate_idx == 3u) return false;
    if (layer == 1u) { /* Layer III = MP3 */
        if (out_is_adts != NULL) *out_is_adts = false;
        return true;
    }
    return false;
}

#define LNV_MEDIA_SNIFF_BYTES  64u
#define LNV_MEDIA_PREFIX_BYTES 65536u

/* Read until `bytes` are there or the stream ends. -1: read error. */
static int64_t lnv_media_read_stream_(LnvMediaReader_ *r, uint8_t *dst, size_t bytes)
{
    size_t filled = 0u;
    while (filled < bytes) {
        int64_t got = lnv_mr_read_(r, dst + filled, bytes - filled);
        if (got < 0) return -1;
        if (got == 0) break;
        filled += (size_t)got;
    }
    return (int64_t)filled;
}

/* A stream that cannot seek: keep its start, so that sniffing, metadata and decoding all begin at byte 0. An
 * ID3v2 tag that leaves no room for the audio behind it (they often hold a large cover) is dropped instead. */
static LnvResult lnv_media_fill_prefix_(LnvMediaSource *src)
{
    LnvMediaReader_ *r = &src->reader;
    uint8_t *buf = (uint8_t *)lnv_alloc(src->alloc, LNV_MEDIA_PREFIX_BYTES, 1u);
    uint8_t id3_ver = 0u;
    uint64_t id3_sz = 0u;
    int64_t got;
    size_t kept;

    if (buf == NULL) return LNV_ERR_OUT_OF_MEMORY;
    r->prefix_buf = buf; /* from here on freed by lnv_mr_close_ */
    r->prefix_cap = LNV_MEDIA_PREFIX_BYTES;
    r->prefix_len = 0u;
    r->prefix_pos = 0u;
    r->use_prefix = true;

    got = lnv_media_read_stream_(r, buf, 10u);
    if (got < 0) return LNV_ERR_IO;
    kept = (size_t)got;
    if (kept == 10u && lnv_media_peek_id3v2_size_(buf, &id3_sz, &id3_ver)
        && id3_sz > LNV_MEDIA_PREFIX_BYTES - LNV_MEDIA_SNIFF_BYTES) {
        uint64_t rest = id3_sz - 10u;
        while (rest > 0u) {
            size_t want = rest < LNV_MEDIA_PREFIX_BYTES ? (size_t)rest : LNV_MEDIA_PREFIX_BYTES;
            got = lnv_media_read_stream_(r, buf, want);
            if (got < 0) return LNV_ERR_IO;
            if ((size_t)got < want) {
                return lnv_context_fail(src->ctx, LNV_ERR_INVALID_DATA, "media: ID3v2 tag extends past end of stream");
            }
            rest -= (uint64_t)want;
        }
        src->id3v2_total_bytes = id3_sz;
        kept = 0u;
    }
    got = lnv_media_read_stream_(r, buf + kept, LNV_MEDIA_PREFIX_BYTES - kept);
    if (got < 0) return LNV_ERR_IO;
    r->prefix_len = kept + (size_t)got;
    return LNV_OK;
}

static LnvResult lnv_media_sniff_and_probe_(LnvMediaSource *src)
{
    uint8_t head[LNV_MEDIA_SNIFF_BYTES];
    int64_t nread;
    uint64_t sniff_off = 0u;
    uint8_t id3_ver = 0u;
    uint64_t id3_sz = 0u;

    if (!src->reader.is_seekable) {
        LnvResult r = lnv_media_fill_prefix_(src);
        if (r != LNV_OK) return r;
    }

    if (lnv_mr_seek_(&src->reader, 0, LNV_MEDIA_SEEK_SET) < 0 && src->reader.is_seekable) {
        return LNV_ERR_IO;
    }
    memset(head, 0, sizeof(head));
    nread = lnv_media_read_stream_(&src->reader, head, sizeof(head));
    if (nread < 0) return LNV_ERR_IO;
    if (nread < 4) {
        return lnv_context_fail(src->ctx, LNV_ERR_INVALID_DATA, "media: source too small (%lld bytes)", (long long)nread);
    }

    /* Check for leading ID3v2 header (up to 256 MiB spec cap). */
    if (nread >= 10 && lnv_media_peek_id3v2_size_(head, &id3_sz, &id3_ver)) {
        src->has_leading_id3v2 = true;
        src->id3v2_total_bytes = id3_sz;
        src->audio_start_offset = id3_sz;
        sniff_off = id3_sz;
        if (src->reader.is_seekable) {
            if (lnv_mr_seek_(&src->reader, (int64_t)sniff_off, LNV_MEDIA_SEEK_SET) < 0) {
                return lnv_context_fail(src->ctx, LNV_ERR_INVALID_DATA, "media: ID3v2 tag extends past end of stream");
            }
            memset(head, 0, sizeof(head));
            nread = lnv_media_read_stream_(&src->reader, head, sizeof(head));
            if (nread < 4) {
                return lnv_context_fail(src->ctx, LNV_ERR_INVALID_DATA, "media: no audio payload after ID3v2 tag");
            }
        } else if (sniff_off < (uint64_t)src->reader.prefix_len) {
            size_t rem = src->reader.prefix_len - (size_t)sniff_off;
            size_t cp = rem < sizeof(head) ? rem : sizeof(head);
            memset(head, 0, sizeof(head));
            memcpy(head, src->reader.prefix_buf + (size_t)sniff_off, cp);
            nread = (int64_t)cp;
        }
    }

    /* 1. WAV / RF64 -> Layer 1 (dr_wav) */
    if (nread >= 12
        && ((memcmp(head, "RIFF", 4) == 0 || memcmp(head, "RF64", 4) == 0 || memcmp(head, "RIFX", 4) == 0)
            && memcmp(head + 8, "WAVE", 4) == 0)) {
        return lnv_media_drlibs_probe_(src, LNV_MEDIA_CODEC_WAV);
    }

    /* 2. FLAC -> Layer 1 (dr_flac) */
    if (nread >= 4 && memcmp(head, "fLaC", 4) == 0) {
        return lnv_media_drlibs_probe_(src, LNV_MEDIA_CODEC_FLAC);
    }

    /* 3. Ogg (Opus / Vorbis) -> Layer 2 (xiph) */
    if (nread >= 4 && memcmp(head, "OggS", 4) == 0) {
        return lnv_media_xiph_probe_(src);
    }

    /* 3b. IVF (`DKIF`) -> Video container (AV1 / VP9 / VP8, ADR-0008 §7) */
    if (nread >= 12 && memcmp(head, "DKIF", 4) == 0) {
        return lnv_media_ivf_probe_(src);
    }

    /* 4. MP4 / M4A (`ftyp` box at offset 4) -> Video (AV1/H264/HEVC/VP9/VP8) + Audio (AAC/ALAC) + Subtitles */
    if (nread >= 8 && memcmp(head + 4, "ftyp", 4) == 0) {
        LnvResult vr = lnv_media_mp4_probe_video_and_subs_(src);
        LnvResult ar;
        if (vr != LNV_OK && vr != LNV_ERR_NOT_FOUND) {
            /* Fatal container / limit error (e.g. width/height > 8192 or OOM). */
            return vr;
        }
        ar = lnv_media_mp4_probe_tracks_(src);
        if (ar == LNV_OK) {
            ar = lnv_media_platform_probe_(src);
        }
        if (ar == LNV_OK || src->video_track_count > 0u) {
            snprintf(src->container_name, sizeof(src->container_name), "%s", "mp4");
            return LNV_OK;
        }
        return ar != LNV_OK ? ar : LNV_ERR_INVALID_DATA;
    }

    /* 5. Direct MPEG Layer III or ADTS AAC sync, or ID3v2 followed by MP3/ADTS (scan up to 64 KiB) */
    {
        bool is_adts = false;
        if (lnv_media_is_mpeg_audio_sync_(head, (size_t)nread, &is_adts)) {
            if (is_adts) {
                src->is_adts_aac = true;
                return lnv_media_platform_probe_(src);
            }
            return lnv_media_drlibs_probe_(src, LNV_MEDIA_CODEC_MP3);
        }
        /* Scan forward up to 64 KiB for MP3 sync (handles padding/junk bytes after ID3v2). */
        if (src->id3v2_total_bytes > 0u || (nread >= 2 && head[0] == 0xFFu)) {
            uint8_t scan[4096];
            size_t scanned = 0u;
            if (src->reader.is_seekable) {
                (void)lnv_mr_seek_(&src->reader, (int64_t)sniff_off, LNV_MEDIA_SEEK_SET);
            } else {
                (void)lnv_mr_seek_(&src->reader, 0, LNV_MEDIA_SEEK_SET);
            }
            while (scanned < 65536u) {
                int64_t got = lnv_media_read_stream_(&src->reader, scan, sizeof(scan));
                size_t i;
                if (got < 4) break;
                for (i = 0u; i + 4u <= (size_t)got; i++) {
                    if (lnv_media_is_mpeg_audio_sync_(scan + i, (size_t)got - i, &is_adts)) {
                        if (is_adts) {
                            src->is_adts_aac = true;
                            return lnv_media_platform_probe_(src);
                        }
                        return lnv_media_drlibs_probe_(src, LNV_MEDIA_CODEC_MP3);
                    }
                }
                scanned += (size_t)got;
            }
        }
    }

    return lnv_context_fail(src->ctx, LNV_ERR_INVALID_DATA,
                            "media: unrecognized or corrupt audio container header");
}

/* ==== Public Source Open / Destroy / Track Queries =========================================== */

static LnvResult lnv_media_source_finish_open_(LnvMediaSource *src, LnvMediaSource **out_source)
{
    LnvResult r = lnv_mutex_init(&src->reader.at_mutex);
    src->reader.has_at_mutex = r == LNV_OK;
    if (r == LNV_OK) r = lnv_media_sniff_and_probe_(src);
    if (r != LNV_OK) {
        lnv_media_video_demux_free_(src);
        lnv_mr_close_(&src->reader);
        lnv_free(src->alloc, src, sizeof(*src), LNV_ALIGNOF(LnvMediaSource));
        return r;
    }
    if (src->container_name[0] == '\0' && src->track_count > 0u) {
        snprintf(src->container_name, sizeof(src->container_name), "%s", src->track.container_name);
    }
    if (src->reader.is_seekable) {
        (void)lnv_mr_seek_(&src->reader, 0, LNV_MEDIA_SEEK_SET);
    } else if (src->reader.use_prefix) {
        src->reader.prefix_pos = 0u;
    }
    *out_source = src;
    return LNV_OK;
}

static bool src_parse_desc_(const LnvMediaSourceDesc *desc, LnvMediaLimits *out_lim, bool *out_copy_mem)
{
    const LnvMediaLimits *lim_ptr = NULL;
    if (out_copy_mem != NULL) *out_copy_mem = false;
    if (desc != NULL) {
        if (desc->size != 0u && desc->size < (uint32_t)sizeof(uint32_t)) {
            return false;
        }
        if (desc->size == 0u ||
            desc->size >= (uint32_t)(offsetof(LnvMediaSourceDesc, limits) + sizeof(LnvMediaLimits))) {
            lim_ptr = &desc->limits;
        }
        if (out_copy_mem != NULL &&
            (desc->size == 0u ||
             desc->size >= (uint32_t)(offsetof(LnvMediaSourceDesc, copy_memory) + sizeof(bool)))) {
            *out_copy_mem = desc->copy_memory;
        }
    }
    *out_lim = lnv_media_resolve_limits_(lim_ptr);
    return true;
}

LnvResult lnv_media_source_open_fs(LnvContext *ctx, LnvFileSystem *fs, const char *path,
                                   const LnvMediaSourceDesc *desc, LnvMediaSource **out_source)
{
    const LnvAllocator *alloc;
    LnvMediaSource *src;
    const LnvFileSystem *native_fs;
    LnvMediaLimits lim;

    if (out_source != NULL) *out_source = NULL;
    if (ctx == NULL || path == NULL || path[0] == '\0' || out_source == NULL) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    if (!src_parse_desc_(desc, &lim, NULL)) {
        return LNV_ERR_INVALID_ARGUMENT;
    }

    alloc = lnv_context_allocator(ctx);
    src = (LnvMediaSource *)lnv_alloc(alloc, sizeof(*src), LNV_ALIGNOF(LnvMediaSource));
    if (src == NULL) return LNV_ERR_OUT_OF_MEMORY;
    memset(src, 0, sizeof(*src));
    src->ctx = ctx;
    src->alloc = alloc;
    src->limits = lim;
    src->reader.alloc = alloc;
    src->reader.total_size = -1;
    src->reader.posix_fd = -1;

    native_fs = lnv_native_file_system();
    if (fs == NULL || fs == native_fs) {
        /* RFC-0013 §1.1: direct 64-bit random OS file I/O (never mmap), supports RF64 > 4 GiB & Android fd. */
#if defined(_WIN32)
        int wlen = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, -1, NULL, 0);
        wchar_t *wpath;
        HANDLE h;
        LARGE_INTEGER fsz;
        if (wlen <= 0) {
            lnv_free(alloc, src, sizeof(*src), LNV_ALIGNOF(LnvMediaSource));
            return LNV_ERR_INVALID_ARGUMENT;
        }
        wpath = (wchar_t *)lnv_alloc(alloc, (size_t)wlen * sizeof(wchar_t), LNV_ALIGNOF(wchar_t));
        if (wpath == NULL) {
            lnv_free(alloc, src, sizeof(*src), LNV_ALIGNOF(LnvMediaSource));
            return LNV_ERR_OUT_OF_MEMORY;
        }
        MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, -1, wpath, wlen);
        h = CreateFileW(wpath, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                        NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
        lnv_free(alloc, wpath, (size_t)wlen * sizeof(wchar_t), LNV_ALIGNOF(wchar_t));
        if (h == INVALID_HANDLE_VALUE) {
            DWORD err = GetLastError();
            lnv_free(alloc, src, sizeof(*src), LNV_ALIGNOF(LnvMediaSource));
            return (err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND)
                 ? LNV_ERR_NOT_FOUND : LNV_ERR_IO;
        }
        if (!GetFileSizeEx(h, &fsz)) {
            CloseHandle(h);
            lnv_free(alloc, src, sizeof(*src), LNV_ALIGNOF(LnvMediaSource));
            return LNV_ERR_IO;
        }
        src->reader.kind = LNV_MR_NATIVE_FILE;
        src->reader.win_handle = (void *)h;
        src->reader.is_seekable = true;
        src->reader.total_size = (int64_t)fsz.QuadPart;
#else
        int fd = open(path, O_RDONLY);
        struct stat st;
        if (fd < 0) {
            int e = errno;
            lnv_free(alloc, src, sizeof(*src), LNV_ALIGNOF(LnvMediaSource));
            return (e == ENOENT || e == ENOTDIR) ? LNV_ERR_NOT_FOUND : LNV_ERR_IO;
        }
        if (fstat(fd, &st) != 0) {
            close(fd);
            lnv_free(alloc, src, sizeof(*src), LNV_ALIGNOF(LnvMediaSource));
            return LNV_ERR_IO;
        }
        src->reader.kind = LNV_MR_NATIVE_FILE;
        src->reader.posix_fd = fd;
        src->reader.is_seekable = S_ISREG(st.st_mode);
        src->reader.total_size = S_ISREG(st.st_mode) ? (int64_t)st.st_size : -1;
#endif
    } else {
        /* Custom LnvFileSystem: validate size before dereferencing callbacks (RFC-0021 §3.3). */
        LnvFile *f = NULL;
        uint64_t fsize = 0u;
        LnvResult res;
        if (fs->size < LNV_FILE_SYSTEM_SIZE_1_0 || fs->open_read == NULL || fs->read == NULL || fs->close == NULL) {
            lnv_free(alloc, src, sizeof(*src), LNV_ALIGNOF(LnvMediaSource));
            return lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT,
                                    "lnv_media_source_open_fs: invalid LnvFileSystem (size=%u)", (unsigned)fs->size);
        }
        res = fs->open_read(fs->user, path, &f);
        if (res != LNV_OK) {
            lnv_free(alloc, src, sizeof(*src), LNV_ALIGNOF(LnvMediaSource));
            return res;
        }
        src->reader.kind = LNV_MR_VFS;
        src->reader.vfs = fs;
        src->reader.vfs_file = f;
        src->reader.vfs_pos = 0;
        src->reader.is_seekable = (LNV_DESC_HAS(fs, LnvFileSystem, seek) && fs->seek != NULL);
        if (fs->file_size != NULL && fs->file_size(fs->user, f, &fsize) == LNV_OK) {
            src->reader.total_size = (int64_t)fsize;
        }
    }

    return lnv_media_source_finish_open_(src, out_source);
}

LnvResult lnv_media_source_open_memory(LnvContext *ctx, const void *data, size_t size,
                                       const LnvMediaSourceDesc *desc, LnvMediaSource **out_source)
{
    const LnvAllocator *alloc;
    LnvMediaSource *src;
    LnvMediaLimits lim;
    bool copy_mem = false;

    if (out_source != NULL) *out_source = NULL;
    if (ctx == NULL || data == NULL || out_source == NULL) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    if (!src_parse_desc_(desc, &lim, &copy_mem)) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    if ((uint64_t)size > LNV_MEDIA_MAX_MEMORY_SOURCE_BYTES) {
        return lnv_context_fail(ctx, LNV_ERR_LIMIT_EXCEEDED,
                                "media: memory source size (%zu) exceeds 1 GiB limit", size);
    }
    if (size < 4u) {
        return lnv_context_fail(ctx, LNV_ERR_INVALID_DATA, "media: memory source too small");
    }

    alloc = lnv_context_allocator(ctx);
    src = (LnvMediaSource *)lnv_alloc(alloc, sizeof(*src), LNV_ALIGNOF(LnvMediaSource));
    if (src == NULL) return LNV_ERR_OUT_OF_MEMORY;
    memset(src, 0, sizeof(*src));
    src->ctx = ctx;
    src->alloc = alloc;
    src->limits = lim;
    src->reader.alloc = alloc;
    src->reader.kind = LNV_MR_MEMORY;
    src->reader.is_seekable = true;
    src->reader.total_size = (int64_t)size;
    src->reader.mem_size = size;
    src->reader.mem_pos = 0u;
    src->reader.posix_fd = -1;

    if (copy_mem) {
        uint8_t *cp = (uint8_t *)lnv_alloc(alloc, size, 1u);
        if (cp == NULL) {
            lnv_free(alloc, src, sizeof(*src), LNV_ALIGNOF(LnvMediaSource));
            return LNV_ERR_OUT_OF_MEMORY;
        }
        memcpy(cp, data, size);
        src->reader.mem_owned = cp;
        src->reader.mem_data = cp;
    } else {
        src->reader.mem_data = (const uint8_t *)data;
    }

    return lnv_media_source_finish_open_(src, out_source);
}

LnvResult lnv_media_source_open_reader(LnvContext *ctx, const LnvMediaReader *reader,
                                       const LnvMediaSourceDesc *desc, LnvMediaSource **out_source)
{
    const LnvAllocator *alloc;
    LnvMediaSource *src;
    LnvMediaLimits lim;

    if (out_source != NULL) *out_source = NULL;
    if (ctx == NULL || reader == NULL || reader->read == NULL || out_source == NULL) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    if (!src_parse_desc_(desc, &lim, NULL)) {
        return LNV_ERR_INVALID_ARGUMENT;
    }

    alloc = lnv_context_allocator(ctx);
    src = (LnvMediaSource *)lnv_alloc(alloc, sizeof(*src), LNV_ALIGNOF(LnvMediaSource));
    if (src == NULL) return LNV_ERR_OUT_OF_MEMORY;
    memset(src, 0, sizeof(*src));
    src->ctx = ctx;
    src->alloc = alloc;
    src->limits = lim;
    src->reader.alloc = alloc;
    src->reader.kind = LNV_MR_CUSTOM;
    src->reader.custom = *reader;
    src->reader.is_seekable = (reader->seek != NULL);
    src->reader.total_size = (reader->total_size != NULL) ? reader->total_size(reader->user) : -1;
    src->reader.posix_fd = -1;

    return lnv_media_source_finish_open_(src, out_source);
}

void lnv_media_source_destroy(LnvMediaSource *source)
{
    const LnvAllocator *alloc;
    if (source == NULL) return;
    /* RFC-0013 §1.1 / RFC-0019 §1.2: must destroy active decoders and detach feeder before destroying source. */
    LNV_ASSERT(source->active_decoder == NULL);
    LNV_ASSERT(source->active_video_decoder == NULL);
    LNV_ASSERT(lnv_atomic_load_u32(&source->attached_to_feeder, LNV_ORDER_ACQUIRE) == 0u);
    alloc = source->alloc;
    lnv_media_video_demux_free_(source);
    lnv_mr_close_(&source->reader);
    lnv_free(alloc, source, sizeof(*source), LNV_ALIGNOF(LnvMediaSource));
}

uint32_t lnv_media_source_audio_track_count(const LnvMediaSource *source)
{
    if (source == NULL) return 0u;
    return source->track_count;
}

LnvResult lnv_media_source_audio_track_info(const LnvMediaSource *source, uint32_t track_index,
                                            LnvMediaAudioTrackInfo *out_info)
{
    if (source == NULL || out_info == NULL) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    if (track_index >= source->track_count) {
        return LNV_ERR_NOT_FOUND;
    }
    *out_info = source->track;
    return LNV_OK;
}
