/*
 * Lunivect Media - pure C17 read-only metadata parser (ID3v2.2/2.3/2.4 + ID3v1, WAV ID3,
 * FLAC Vorbis Comment + PICTURE, Ogg Vorbis/Opus tags + Base64 PICTURE, MP4/M4A atoms)
 * & MP4 audio track/gapless prober (T3-MED-01, RFC-0013 §3.4, ADR-0015 §2–§3).
 * SPDX-License-Identifier: MIT
 */
#include "media_internal.h"

/* ==== Immutable Arena-Backed Metadata Snapshot =============================================== */

struct LnvMediaMetadata {
    const LnvAllocator        *alloc;
    LnvArena                   arena;
    LnvMediaMetadataView       view;
    LnvMediaCoverArt          *covers_mut;
    uint32_t                   covers_cap;
    LnvMediaTagPair           *extras_mut;
    uint32_t                   extras_cap;
};

typedef struct MetaBuild_ {
    LnvMediaMetadata  *meta;
    LnvMediaLimits     lim;
    bool               skip_covers;
    uint32_t           text_bytes_used;
    uint32_t           tag_entries_used;
    uint32_t           cover_bytes_used;
    uint32_t           nonseek_bytes_read;
    uint32_t           boxes_scanned;
    bool               is_seekable;
} MetaBuild_;

static void meta_set_trunc_(MetaBuild_ *b, LnvMediaMetaTruncatedFlags flag)
{
    b->meta->view.truncated = true;
    b->meta->view.truncated_flags |= flag;
}

static bool meta_is_png_or_jpeg_(const uint8_t *p, size_t n, const char **out_mime)
{
    if (n >= 8u && p[0] == 0x89u && p[1] == 'P' && p[2] == 'N' && p[3] == 'G'
        && p[4] == 0x0Du && p[5] == 0x0Au && p[6] == 0x1Au && p[7] == 0x0Au) {
        if (out_mime != NULL) *out_mime = "image/png";
        return true;
    }
    if (n >= 3u && p[0] == 0xFFu && p[1] == 0xD8u && p[2] == 0xFFu) {
        if (out_mime != NULL) *out_mime = "image/jpeg";
        return true;
    }
    return false;
}

static int meta_ascii_casecmp_(const char *a, const char *b)
{
    while (*a != '\0' && *b != '\0') {
        unsigned char ca = (unsigned char)*a++;
        unsigned char cb = (unsigned char)*b++;
        if (ca >= 'A' && ca <= 'Z') ca = (unsigned char)(ca - 'A' + 'a');
        if (cb >= 'A' && cb <= 'Z') cb = (unsigned char)(cb - 'A' + 'a');
        if (ca != cb) return (int)ca - (int)cb;
    }
    return (int)(unsigned char)*a - (int)(unsigned char)*b;
}

/* Sanitize arbitrary bytes as valid UTF-8 into arena (invalid bytes -> U+FFFD).
 * Checks BOTH single-field limit (max_out) and remaining total text budget (max_total_rem)
 * BEFORE allocating from the arena so skipped tags never leak arena bytes (KI-135 / 12#11). */
static bool meta_sanitize_utf8_arena_(LnvArena *arena, const uint8_t *src, size_t len,
                                      uint32_t max_out, uint32_t max_total_rem,
                                      char **out_str, uint32_t *out_len,
                                      bool *out_over, bool *out_over_total)
{
    /* Worst case each invalid byte becomes 3 bytes (U+FFFD). */
    size_t worst;
    char *buf;
    size_t i = 0u, o = 0u;

    *out_str = NULL;
    *out_len = 0u;
    if (out_over != NULL) *out_over = false;
    if (out_over_total != NULL) *out_over_total = false;

    /* Trim trailing NULs common in ID3/MP4 text fields. */
    while (len > 0u && src[len - 1u] == 0u) len--;
    if (len == 0u) return true;

    /* Quick UTF-8 length pre-pass to enforce max_out and total budget BEFORE allocating. */
    while (i < len) {
        uint32_t cp = lnv_utf8_decode((const char *)src, len, &i);
        o += (cp < 0x80u) ? 1u : (cp < 0x800u) ? 2u : (cp < 0x10000u) ? 3u : 4u;
        if (o > (size_t)max_out) {
            if (out_over != NULL) *out_over = true;
            return true;
        }
    }
    if (o > (size_t)max_total_rem) {
        if (out_over_total != NULL) *out_over_total = true;
        return true;
    }

    worst = o + 1u;
    buf = (char *)lnv_arena_alloc(arena, worst, 1u);
    if (buf == NULL) return false;

    i = 0u;
    o = 0u;
    while (i < len) {
        uint32_t cp = lnv_utf8_decode((const char *)src, len, &i);
        o += lnv_utf8_encode(cp, buf + o);
    }
    buf[o] = '\0';
    *out_str = buf;
    *out_len = (uint32_t)o;
    return true;
}

/* Convert Latin-1 (ISO-8859-1) raw bytes to valid UTF-8 and ALSO copy raw_bytes verbatim. */
static bool meta_make_legacy_8bit_(MetaBuild_ *b, const uint8_t *raw, size_t raw_len,
                                   LnvMediaTextField *out_tf, bool *out_skipped)
{
    size_t i, utf8_len = 0u;
    char *u8;
    uint8_t *rb;

    memset(out_tf, 0, sizeof(*out_tf));
    *out_skipped = false;
    while (raw_len > 0u && raw[raw_len - 1u] == 0u) raw_len--;
    if (raw_len == 0u) return true;

    for (i = 0u; i < raw_len; i++) {
        utf8_len += (raw[i] < 0x80u) ? 1u : 2u;
        if (utf8_len > (size_t)b->lim.max_tag_value_bytes) {
            meta_set_trunc_(b, LNV_MEDIA_TRUNC_TEXT_VALUE);
            *out_skipped = true;
            return true;
        }
    }
    if (b->text_bytes_used + (uint32_t)utf8_len > b->lim.max_text_total_bytes) {
        meta_set_trunc_(b, LNV_MEDIA_TRUNC_TEXT_TOTAL);
        *out_skipped = true;
        return true;
    }

    u8 = (char *)lnv_arena_alloc(&b->meta->arena, utf8_len + 1u, 1u);
    rb = (uint8_t *)lnv_arena_alloc(&b->meta->arena, raw_len + 1u, 1u);
    if (u8 == NULL || rb == NULL) return false;

    {
        size_t o = 0u;
        for (i = 0u; i < raw_len; i++) {
            uint8_t c = raw[i];
            if (c < 0x80u) {
                u8[o++] = (char)c;
            } else {
                u8[o++] = (char)(0xC0u | (c >> 6));
                u8[o++] = (char)(0x80u | (c & 0x3Fu));
            }
        }
        u8[o] = '\0';
    }
    memcpy(rb, raw, raw_len);
    rb[raw_len] = 0u;

    out_tf->utf8 = u8;
    out_tf->utf8_size = (uint32_t)utf8_len;
    out_tf->raw_bytes = rb;
    out_tf->raw_size = (uint32_t)raw_len;
    out_tf->is_legacy_8bit = true;
    b->text_bytes_used += (uint32_t)utf8_len;
    return true;
}

static bool meta_make_utf8_field_(MetaBuild_ *b, const uint8_t *src, size_t len,
                                  LnvMediaTextField *out_tf, bool *out_skipped)
{
    char *u8 = NULL;
    uint32_t u8_len = 0u;
    bool over = false;
    bool over_total = false;
    uint32_t rem = (b->text_bytes_used < b->lim.max_text_total_bytes)
                 ? (b->lim.max_text_total_bytes - b->text_bytes_used) : 0u;
    memset(out_tf, 0, sizeof(*out_tf));
    *out_skipped = false;

    if (!meta_sanitize_utf8_arena_(&b->meta->arena, src, len, b->lim.max_tag_value_bytes, rem,
                                   &u8, &u8_len, &over, &over_total)) {
        return false;
    }
    if (over) {
        meta_set_trunc_(b, LNV_MEDIA_TRUNC_TEXT_VALUE);
        *out_skipped = true;
        return true;
    }
    if (over_total) {
        meta_set_trunc_(b, LNV_MEDIA_TRUNC_TEXT_TOTAL);
        *out_skipped = true;
        return true;
    }
    if (u8_len == 0u) return true;
    out_tf->utf8 = u8;
    out_tf->utf8_size = u8_len;
    b->text_bytes_used += u8_len;
    return true;
}

/* Decode UTF-16 (with optional BOM or big-endian) to valid UTF-8. */
static bool meta_make_utf16_field_(MetaBuild_ *b, const uint8_t *src, size_t len, bool force_be,
                                   LnvMediaTextField *out_tf, bool *out_skipped)
{
    bool be = force_be;
    size_t i = 0u, o = 0u;
    char *u8;

    memset(out_tf, 0, sizeof(*out_tf));
    *out_skipped = false;
    if (!force_be && len >= 2u) {
        if (src[0] == 0xFEu && src[1] == 0xFFu) { be = true; i = 2u; }
        else if (src[0] == 0xFFu && src[1] == 0xFEu) { be = false; i = 2u; }
    }
    /* First pass: compute UTF-8 length. */
    {
        size_t j = i;
        while (j + 1u < len) {
            uint16_t u1 = be ? lnv_media_rd_u16be_(src + j) : lnv_media_rd_u16le_(src + j);
            uint32_t cp;
            j += 2u;
            if (u1 == 0u) break;
            if (u1 >= 0xD800u && u1 <= 0xDBFFu && j + 1u < len) {
                uint16_t u2 = be ? lnv_media_rd_u16be_(src + j) : lnv_media_rd_u16le_(src + j);
                if (u2 >= 0xDC00u && u2 <= 0xDFFFu) {
                    cp = 0x10000u + (((uint32_t)(u1 - 0xD800u) << 10) | (uint32_t)(u2 - 0xDC00u));
                    j += 2u;
                } else {
                    cp = 0xFFFDu;
                }
            } else if (u1 >= 0xDC00u && u1 <= 0xDFFFu) {
                cp = 0xFFFDu;
            } else {
                cp = (uint32_t)u1;
            }
            o += (cp < 0x80u) ? 1u : (cp < 0x800u) ? 2u : (cp < 0x10000u) ? 3u : 4u;
            if (o > (size_t)b->lim.max_tag_value_bytes) {
                meta_set_trunc_(b, LNV_MEDIA_TRUNC_TEXT_VALUE);
                *out_skipped = true;
                return true;
            }
        }
    }
    if (o == 0u) return true;
    if (b->text_bytes_used + (uint32_t)o > b->lim.max_text_total_bytes) {
        meta_set_trunc_(b, LNV_MEDIA_TRUNC_TEXT_TOTAL);
        *out_skipped = true;
        return true;
    }

    u8 = (char *)lnv_arena_alloc(&b->meta->arena, o + 1u, 1u);
    if (u8 == NULL) return false;
    {
        size_t w = 0u;
        while (i + 1u < len) {
            uint16_t u1 = be ? lnv_media_rd_u16be_(src + i) : lnv_media_rd_u16le_(src + i);
            uint32_t cp;
            i += 2u;
            if (u1 == 0u) break;
            if (u1 >= 0xD800u && u1 <= 0xDBFFu && i + 1u < len) {
                uint16_t u2 = be ? lnv_media_rd_u16be_(src + i) : lnv_media_rd_u16le_(src + i);
                if (u2 >= 0xDC00u && u2 <= 0xDFFFu) {
                    cp = 0x10000u + (((uint32_t)(u1 - 0xD800u) << 10) | (uint32_t)(u2 - 0xDC00u));
                    i += 2u;
                } else {
                    cp = 0xFFFDu;
                }
            } else if (u1 >= 0xDC00u && u1 <= 0xDFFFu) {
                cp = 0xFFFDu;
            } else {
                cp = (uint32_t)u1;
            }
            w += lnv_utf8_encode(cp, u8 + w);
        }
        u8[w] = '\0';
        out_tf->utf8 = u8;
        out_tf->utf8_size = (uint32_t)w;
        b->text_bytes_used += (uint32_t)w;
    }
    return true;
}

static bool meta_append_extra_tag_(MetaBuild_ *b, const char *key_utf8, const LnvMediaTextField *val)
{
    LnvMediaMetadata *m = b->meta;
    size_t klen;
    char *kcopy;
    if (val->utf8 == NULL || val->utf8_size == 0u) return true;
    if (b->tag_entries_used >= b->lim.max_tag_entries) {
        meta_set_trunc_(b, LNV_MEDIA_TRUNC_ENTRY_COUNT);
        return true;
    }
    if (m->view.extra_tag_count == m->extras_cap) {
        uint32_t new_cap = m->extras_cap == 0u ? 16u : m->extras_cap * 2u;
        size_t old_b = (size_t)m->extras_cap * sizeof(LnvMediaTagPair);
        size_t new_b = (size_t)new_cap * sizeof(LnvMediaTagPair);
        LnvMediaTagPair *np = (LnvMediaTagPair *)lnv_realloc(m->alloc, m->extras_mut, old_b, new_b,
                                                             LNV_ALIGNOF(LnvMediaTagPair));
        if (np == NULL) return false;
        m->extras_mut = np;
        m->extras_cap = new_cap;
        m->view.extra_tags = np;
    }
    klen = strlen(key_utf8);
    kcopy = (char *)lnv_arena_alloc(&m->arena, klen + 1u, 1u);
    if (kcopy == NULL) return false;
    memcpy(kcopy, key_utf8, klen + 1u);

    {
        LnvMediaTagPair *tp = &m->extras_mut[m->view.extra_tag_count++];
        memset(tp, 0, sizeof(*tp));
        tp->key.utf8 = kcopy;
        tp->key.utf8_size = (uint32_t)klen;
        tp->value = *val;
        b->tag_entries_used++;
    }
    return true;
}

/* Digits only: strtoul takes a sign, and what does not fit differs with the size of `long` (KI-384). Returns where the digits end,
 * or NULL without any; a number that does not fit gives 0. */
static const char *meta_parse_u32_(const char *s, uint32_t *out)
{
    uint64_t v = 0u;
    const char *first;
    while (*s == ' ' || *s == '\t') s++;
    for (first = s; *s >= '0' && *s <= '9'; s++) {
        if (v <= UINT32_MAX) v = v * 10u + (uint64_t)(*s - '0');
    }
    *out = v <= UINT32_MAX ? (uint32_t)v : 0u;
    return s != first ? s : NULL;
}

static bool meta_parse_num_slash_(const char *s, uint32_t *out_num, uint32_t *out_tot)
{
    uint32_t v = 0u;
    if (s == NULL) return false;
    s = meta_parse_u32_(s, &v);
    if (s == NULL) return false;
    if (out_num != NULL && *out_num == 0u) *out_num = v;
    if (*s == '/' && meta_parse_u32_(s + 1, &v) != NULL && out_tot != NULL && *out_tot == 0u) *out_tot = v;
    return true;
}

/* RFC 7845 5.2.1: a whole number from -32768 to 32767, in 1/256 dB. */
static bool meta_parse_r128_(const char *s, float *out_db)
{
    char *end = NULL;
    const long q8 = strtol(s, &end, 10);
    if (end == s || q8 < -32768L || q8 > 32767L) return false;
    *out_db = (float)q8 / 256.0f;
    return true;
}

static bool meta_parse_float_db_(const char *s, float *out_v)
{
    double v = 0.0;
    size_t consumed = 0u;
    if (s == NULL) return false;
    while (*s == ' ' || *s == '\t') s++;
    if (*s == '\0') return false;
    if (lnv_parse_f64(s, strlen(s), &v, &consumed) != LNV_OK || consumed == 0u || !isfinite(v)) {
        return false;
    }
    *out_v = (float)v;
    return true;
}

/* Route a key/value pair into structured fields (1st occurrence) or extra_tags (2nd..N + custom). */
static bool meta_apply_kv_(MetaBuild_ *b, const char *key, const LnvMediaTextField *val)
{
    LnvMediaMetadataView *v = &b->meta->view;
    LnvMediaTextField *slot = NULL;
    if (key == NULL || key[0] == '\0' || val->utf8 == NULL || val->utf8_size == 0u) return true;
    if (b->tag_entries_used >= b->lim.max_tag_entries) {
        meta_set_trunc_(b, LNV_MEDIA_TRUNC_ENTRY_COUNT);
        return true;
    }

    if (meta_ascii_casecmp_(key, "TITLE") == 0) slot = &v->title;
    else if (meta_ascii_casecmp_(key, "ARTIST") == 0) slot = &v->artist;
    else if (meta_ascii_casecmp_(key, "ALBUM") == 0) slot = &v->album;
    else if (meta_ascii_casecmp_(key, "ALBUMARTIST") == 0 || meta_ascii_casecmp_(key, "ALBUM_ARTIST") == 0
             || meta_ascii_casecmp_(key, "ALBUM ARTIST") == 0) slot = &v->album_artist;
    else if (meta_ascii_casecmp_(key, "GENRE") == 0) slot = &v->genre;
    else if (meta_ascii_casecmp_(key, "DATE") == 0 || meta_ascii_casecmp_(key, "YEAR") == 0) slot = &v->date;
    else if (meta_ascii_casecmp_(key, "COMMENT") == 0 || meta_ascii_casecmp_(key, "DESCRIPTION") == 0) slot = &v->comment;
    else if (meta_ascii_casecmp_(key, "TRACKNUMBER") == 0 || meta_ascii_casecmp_(key, "TRACK") == 0) {
        meta_parse_num_slash_(val->utf8, &v->track_number, &v->track_total);
        b->tag_entries_used++;
        return true;
    } else if (meta_ascii_casecmp_(key, "TRACKTOTAL") == 0 || meta_ascii_casecmp_(key, "TOTALTRACKS") == 0) {
        meta_parse_num_slash_(val->utf8, &v->track_total, NULL);
        b->tag_entries_used++;
        return true;
    } else if (meta_ascii_casecmp_(key, "DISCNUMBER") == 0 || meta_ascii_casecmp_(key, "DISC") == 0) {
        meta_parse_num_slash_(val->utf8, &v->disc_number, &v->disc_total);
        b->tag_entries_used++;
        return true;
    } else if (meta_ascii_casecmp_(key, "DISCTOTAL") == 0 || meta_ascii_casecmp_(key, "TOTALDISCS") == 0) {
        meta_parse_num_slash_(val->utf8, &v->disc_total, NULL);
        b->tag_entries_used++;
        return true;
    } else if (meta_ascii_casecmp_(key, "REPLAYGAIN_TRACK_GAIN") == 0) {
        if (meta_parse_float_db_(val->utf8, &v->replay_gain.track_gain_db)) v->replay_gain.has_track_gain = true;
        b->tag_entries_used++;
        return true;
    } else if (meta_ascii_casecmp_(key, "REPLAYGAIN_TRACK_PEAK") == 0) {
        if (meta_parse_float_db_(val->utf8, &v->replay_gain.track_peak)) v->replay_gain.has_track_peak = true;
        b->tag_entries_used++;
        return true;
    } else if (meta_ascii_casecmp_(key, "REPLAYGAIN_ALBUM_GAIN") == 0) {
        if (meta_parse_float_db_(val->utf8, &v->replay_gain.album_gain_db)) v->replay_gain.has_album_gain = true;
        b->tag_entries_used++;
        return true;
    } else if (meta_ascii_casecmp_(key, "REPLAYGAIN_ALBUM_PEAK") == 0) {
        if (meta_parse_float_db_(val->utf8, &v->replay_gain.album_peak)) v->replay_gain.has_album_peak = true;
        b->tag_entries_used++;
        return true;
    } else if (meta_ascii_casecmp_(key, "R128_TRACK_GAIN") == 0) {
        /* Relative to the level after output_gain. */
        if (meta_parse_r128_(val->utf8, &v->replay_gain.r128_track_gain_db)) v->replay_gain.has_r128_track_gain = true;
        b->tag_entries_used++;
        return true;
    } else if (meta_ascii_casecmp_(key, "R128_ALBUM_GAIN") == 0) {
        if (meta_parse_r128_(val->utf8, &v->replay_gain.r128_album_gain_db)) v->replay_gain.has_r128_album_gain = true;
        b->tag_entries_used++;
        return true;
    }

    if (slot != NULL) {
        if (slot->utf8 == NULL) {
            *slot = *val;
            b->tag_entries_used++;
            return true;
        }
        /* RFC-0013 §3.4: 2nd..Nth occurrences of multi-valued fields go to extra_tags verbatim! */
    }
    return meta_append_extra_tag_(b, key, val);
}

static bool meta_add_cover_(MetaBuild_ *b, uint32_t raw_type, const char *hint_mime,
                            const uint8_t *img_bytes, size_t img_size)
{
    LnvMediaMetadata *m = b->meta;
    const char *detected_mime = NULL;
    uint8_t *copy;
    uint32_t ctype;

    if (b->skip_covers) return true;
    if (img_size == 0u) return true;
    if (img_size > (size_t)b->lim.max_cover_bytes) {
        meta_set_trunc_(b, LNV_MEDIA_TRUNC_COVER_SIZE);
        return true;
    }
    if (m->view.cover_count >= b->lim.max_covers
        || (uint64_t)b->cover_bytes_used + (uint64_t)img_size > (uint64_t)b->lim.max_covers_total_bytes) {
        meta_set_trunc_(b, LNV_MEDIA_TRUNC_COVER_TOTAL);
        return true;
    }
    /* ADR-0015 §2: verify PNG/JPEG magic bytes (never decode via Image). */
    if (!meta_is_png_or_jpeg_(img_bytes, img_size, &detected_mime)) {
        return true;
    }

    if (m->view.cover_count == m->covers_cap) {
        uint32_t new_cap = m->covers_cap == 0u ? 4u : m->covers_cap * 2u;
        size_t old_b = (size_t)m->covers_cap * sizeof(LnvMediaCoverArt);
        size_t new_b = (size_t)new_cap * sizeof(LnvMediaCoverArt);
        LnvMediaCoverArt *nc = (LnvMediaCoverArt *)lnv_realloc(m->alloc, m->covers_mut, old_b, new_b,
                                                               LNV_ALIGNOF(LnvMediaCoverArt));
        if (nc == NULL) return false;
        m->covers_mut = nc;
        m->covers_cap = new_cap;
        m->view.covers = nc;
    }

    copy = (uint8_t *)lnv_arena_alloc(&m->arena, img_size, 1u);
    if (copy == NULL) return false;
    memcpy(copy, img_bytes, img_size);

    /* RFC-0013 §3.4: 0..20 verbatim pass-through; > 20 maps to LNV_MEDIA_COVER_OTHER (0). */
    ctype = (raw_type <= 20u) ? raw_type : LNV_MEDIA_COVER_OTHER;
    {
        LnvMediaCoverArt *ca = &m->covers_mut[m->view.cover_count++];
        memset(ca, 0, sizeof(*ca));
        ca->type = ctype;
        snprintf(ca->mime, sizeof(ca->mime), "%s",
                 (hint_mime != NULL && hint_mime[0] != '\0') ? hint_mime : detected_mime);
        ca->data = copy;
        ca->size = (uint32_t)img_size;
        b->cover_bytes_used += (uint32_t)img_size;
    }
    return true;
}

/* ==== Base64 Decoder (for Ogg METADATA_BLOCK_PICTURE) ======================================== */

static int8_t meta_b64_val_(uint8_t c)
{
    if (c >= 'A' && c <= 'Z') return (int8_t)(c - 'A');
    if (c >= 'a' && c <= 'z') return (int8_t)(c - 'a' + 26);
    if (c >= '0' && c <= '9') return (int8_t)(c - '0' + 52);
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}

static bool meta_b64_decode_(const LnvAllocator *al, const uint8_t *in, size_t in_len,
                             uint8_t **out_buf, size_t *out_len)
{
    size_t max_out = (in_len / 4u) * 3u + 4u;
    uint8_t *dst = (uint8_t *)lnv_alloc(al, max_out, 1u);
    size_t i = 0u, o = 0u;
    uint32_t acc = 0u;
    int bits = 0;

    if (dst == NULL) return false;
    while (i < in_len) {
        uint8_t c = in[i++];
        if (c == '=' || c == '\r' || c == '\n' || c == ' ' || c == '\t') {
            if (c == '=') break;
            continue;
        }
        {
            int8_t v = meta_b64_val_(c);
            if (v < 0) continue;
            acc = (acc << 6) | (uint32_t)v;
            bits += 6;
            if (bits >= 8) {
                bits -= 8;
                if (o < max_out) dst[o++] = (uint8_t)((acc >> bits) & 0xFFu);
            }
        }
    }
    *out_buf = dst;
    *out_len = o;
    return true;
}

/* Parse FLAC METADATA_BLOCK_PICTURE binary payload (used by both FLAC block 6 & Ogg Base64 tag). */
static bool meta_parse_flac_picture_payload_(MetaBuild_ *b, const uint8_t *p, size_t n)
{
    size_t pos = 0u;
    uint32_t ptype, mime_len, desc_len, img_len;
    char mime[64];

    if (n < 32u) return true;
    ptype = lnv_media_rd_u32be_(p + pos); pos += 4u;
    mime_len = lnv_media_rd_u32be_(p + pos); pos += 4u;
    if (mime_len > n - pos) return true;
    {
        size_t cp = mime_len < sizeof(mime) - 1u ? (size_t)mime_len : sizeof(mime) - 1u;
        memcpy(mime, p + pos, cp);
        mime[cp] = '\0';
    }
    pos += (size_t)mime_len;
    if (n - pos < 4u) return true;
    desc_len = lnv_media_rd_u32be_(p + pos); pos += 4u;
    if (desc_len > n - pos) return true;
    pos += (size_t)desc_len;
    if (n - pos < 20u) return true;
    pos += 16u; /* width, height, depth, colors */
    img_len = lnv_media_rd_u32be_(p + pos); pos += 4u;
    if (img_len > n - pos) return true;
    return meta_add_cover_(b, ptype, mime, p + pos, (size_t)img_len);
}

/* Parse Vorbis Comment packet body (starting right at vendor_length u32le). */
static bool meta_parse_vorbis_comment_body_(MetaBuild_ *b, const uint8_t *p, size_t n)
{
    size_t pos = 0u;
    uint32_t vendor_len, count, i;
    if (n < 8u) return true;
    vendor_len = lnv_media_rd_u32le_(p + pos); pos += 4u;
    if (vendor_len > n - pos) return true;
    pos += (size_t)vendor_len;
    if (n - pos < 4u) return true;
    count = lnv_media_rd_u32le_(p + pos); pos += 4u;

    for (i = 0u; i < count && pos + 4u <= n; i++) {
        uint32_t elen = lnv_media_rd_u32le_(p + pos);
        const uint8_t *entry;
        const uint8_t *eq;
        pos += 4u;
        if (elen > n - pos) break;
        entry = p + pos;
        pos += (size_t)elen;

        eq = (const uint8_t *)memchr(entry, '=', (size_t)elen);
        if (eq == NULL || eq == entry) continue;
        {
            size_t klen = (size_t)(eq - entry);
            const uint8_t *vptr = eq + 1;
            size_t vlen = (size_t)elen - klen - 1u;
            char key_buf[128];
            if (klen >= sizeof(key_buf)) {
                meta_set_trunc_(b, LNV_MEDIA_TRUNC_TEXT_VALUE);
                continue;
            }
            memcpy(key_buf, entry, klen);
            key_buf[klen] = '\0';

            if (meta_ascii_casecmp_(key_buf, "METADATA_BLOCK_PICTURE") == 0) {
                if (b->skip_covers) continue;
                /* ADR-0015 §3: check 22 MiB Base64 cap BEFORE decoding! */
                if (vlen > LNV_MEDIA_MAX_COVER_BASE64_BYTES) {
                    meta_set_trunc_(b, LNV_MEDIA_TRUNC_COVER_SIZE);
                    continue;
                }
                {
                    uint8_t *raw_pic = NULL;
                    size_t raw_len = 0u;
                    size_t alloc_sz = (vlen / 4u) * 3u + 4u;
                    if (!meta_b64_decode_(b->meta->alloc, vptr, vlen, &raw_pic, &raw_len)) {
                        return false;
                    }
                    {
                        bool ok = meta_parse_flac_picture_payload_(b, raw_pic, raw_len);
                        lnv_free(b->meta->alloc, raw_pic, alloc_sz, 1u);
                        if (!ok) return false;
                    }
                }
                continue;
            }

            {
                LnvMediaTextField tf;
                bool skipped = false;
                if (!meta_make_utf8_field_(b, vptr, vlen, &tf, &skipped)) return false;
                if (!skipped && !meta_apply_kv_(b, key_buf, &tf)) return false;
            }
        }
    }
    return true;
}

/* ==== ID3v2.2 / 2.3 / 2.4 + ID3v1 Parser ===================================================== */

static bool meta_decode_id3_text_(MetaBuild_ *b, uint8_t enc, const uint8_t *p, size_t n,
                                  LnvMediaTextField *out_tf, bool *out_skipped)
{
    if (enc == 0u) return meta_make_legacy_8bit_(b, p, n, out_tf, out_skipped);
    if (enc == 1u) return meta_make_utf16_field_(b, p, n, false, out_tf, out_skipped);
    if (enc == 2u) return meta_make_utf16_field_(b, p, n, true, out_tf, out_skipped);
    if (enc == 3u) return meta_make_utf8_field_(b, p, n, out_tf, out_skipped);
    memset(out_tf, 0, sizeof(*out_tf));
    *out_skipped = true;
    return true;
}

static size_t meta_find_nul_encoded_(uint8_t enc, const uint8_t *p, size_t n, size_t *out_term_len)
{
    size_t i;
    if (enc == 1u || enc == 2u) {
        for (i = 0u; i + 1u < n; i += 2u) {
            if (p[i] == 0u && p[i + 1u] == 0u) {
                *out_term_len = 2u;
                return i;
            }
        }
        *out_term_len = 0u;
        return n;
    }
    for (i = 0u; i < n; i++) {
        if (p[i] == 0u) {
            *out_term_len = 1u;
            return i;
        }
    }
    *out_term_len = 0u;
    return n;
}

static size_t meta_unsync_in_place_(uint8_t *buf, size_t len)
{
    size_t r = 0u, w = 0u;
    while (r < len) {
        buf[w++] = buf[r];
        if (buf[r] == 0xFFu && r + 1u < len && buf[r + 1u] == 0x00u) {
            r += 2u;
        } else {
            r += 1u;
        }
    }
    return w;
}

static const char *meta_id3_frame_to_key_(const char *fid, uint8_t ver)
{
    if (ver == 2u) {
        if (memcmp(fid, "TT2", 3) == 0) return "TITLE";
        if (memcmp(fid, "TP1", 3) == 0) return "ARTIST";
        if (memcmp(fid, "TAL", 3) == 0) return "ALBUM";
        if (memcmp(fid, "TP2", 3) == 0) return "ALBUMARTIST";
        if (memcmp(fid, "TRK", 3) == 0) return "TRACKNUMBER";
        if (memcmp(fid, "TPA", 3) == 0) return "DISCNUMBER";
        if (memcmp(fid, "TYE", 3) == 0) return "DATE";
        if (memcmp(fid, "TCO", 3) == 0) return "GENRE";
        return NULL;
    }
    if (memcmp(fid, "TIT2", 4) == 0) return "TITLE";
    if (memcmp(fid, "TPE1", 4) == 0) return "ARTIST";
    if (memcmp(fid, "TALB", 4) == 0) return "ALBUM";
    if (memcmp(fid, "TPE2", 4) == 0) return "ALBUMARTIST";
    if (memcmp(fid, "TRCK", 4) == 0) return "TRACKNUMBER";
    if (memcmp(fid, "TPOS", 4) == 0) return "DISCNUMBER";
    if (memcmp(fid, "TDRC", 4) == 0 || memcmp(fid, "TYER", 4) == 0) return "DATE";
    if (memcmp(fid, "TCON", 4) == 0) return "GENRE";
    return NULL;
}

static bool meta_parse_id3v2_at_(MetaBuild_ *b, LnvMediaReader_ *r, int64_t offset)
{
    uint8_t hdr[10];
    uint64_t total_sz = 0u;
    uint8_t ver = 0u;
    uint8_t flags;
    uint64_t body_sz;
    uint64_t body_pos = 0u;
    bool tag_unsync;
    bool has_ext;
    uint64_t scan_cap;

    if (b->is_seekable) {
        if (lnv_mr_seek_(r, offset, LNV_MEDIA_SEEK_SET) < 0) return true;
    }
    if (!lnv_mr_read_exact_(r, hdr, 10u)) return true;
    if (!lnv_media_peek_id3v2_size_(hdr, &total_sz, &ver)) return true;

    b->meta->view.source_format = LNV_MEDIA_META_ID3V2;
    flags = hdr[5];
    body_sz = ((uint64_t)(hdr[6] & 0x7Fu) << 21)
            | ((uint64_t)(hdr[7] & 0x7Fu) << 14)
            | ((uint64_t)(hdr[8] & 0x7Fu) << 7)
            | ((uint64_t)(hdr[9] & 0x7Fu));
    tag_unsync = (flags & 0x80u) != 0u;
    has_ext = (ver >= 3u) && ((flags & 0x40u) != 0u);

    /* ADR-0015 §3: if ID3v2 tag exceeds scan cap (default 16 MiB) and is unseekable OR
     * exceeds our safe parse budget, flag oversized skip and still let audio play cleanly! */
    scan_cap = (uint64_t)b->lim.max_nonseek_meta_bytes;
    if (body_sz > scan_cap && !b->is_seekable) {
        meta_set_trunc_(b, LNV_MEDIA_TRUNC_ID3V2_OVERSIZED_SKIP);
        return true;
    }
    if (body_sz > (uint64_t)b->lim.max_covers_total_bytes + (uint64_t)b->lim.max_text_total_bytes
        && tag_unsync) {
        /* Whole-tag unsync cannot be streamed frame-by-frame without buffering whole tag. */
        meta_set_trunc_(b, LNV_MEDIA_TRUNC_ID3V2_OVERSIZED_SKIP);
        return true;
    }

    /* If whole-tag unsync is set (ID3v2.2/2.3), read tag body into temp buffer and un-unsync it. */
    if (tag_unsync && ver < 4u) {
        uint8_t *buf;
        size_t blen = (size_t)body_sz;
        size_t pos = 0u;
        if (blen == 0u) return true;
        if (body_sz > scan_cap) {
            meta_set_trunc_(b, LNV_MEDIA_TRUNC_ID3V2_OVERSIZED_SKIP);
            return true;
        }
        buf = (uint8_t *)lnv_alloc(b->meta->alloc, blen, 1u);
        if (buf == NULL) return false;
        if (!lnv_mr_read_exact_(r, buf, blen)) {
            lnv_free(b->meta->alloc, buf, blen, 1u);
            return true;
        }
        blen = meta_unsync_in_place_(buf, blen);
        if (has_ext && blen >= 4u) {
            uint32_t extsz = lnv_media_rd_u32be_(buf);
            if ((size_t)extsz + 4u <= blen) pos = (size_t)extsz + 4u;
        }
        while (pos + (ver == 2u ? 6u : 10u) <= blen) {
            char fid[5];
            uint32_t fsz;
            uint32_t fhdr = (ver == 2u) ? 6u : 10u;
            if (buf[pos] == 0u) break;
            if (ver == 2u) {
                memcpy(fid, buf + pos, 3u); fid[3] = '\0';
                fsz = ((uint32_t)buf[pos + 3] << 16) | ((uint32_t)buf[pos + 4] << 8) | (uint32_t)buf[pos + 5];
            } else {
                memcpy(fid, buf + pos, 4u); fid[4] = '\0';
                fsz = lnv_media_rd_u32be_(buf + pos + 4);
            }
            pos += fhdr;
            if (fsz == 0u || fsz > blen - pos) break;
            {
                const char *key = meta_id3_frame_to_key_(fid, ver);
                if (key != NULL && fsz >= 2u) {
                    LnvMediaTextField tf;
                    bool skipped = false;
                    if (!meta_decode_id3_text_(b, buf[pos], buf + pos + 1, fsz - 1u, &tf, &skipped)) {
                        lnv_free(b->meta->alloc, buf, (size_t)body_sz, 1u);
                        return false;
                    }
                    if (!skipped && !meta_apply_kv_(b, key, &tf)) {
                        lnv_free(b->meta->alloc, buf, (size_t)body_sz, 1u);
                        return false;
                    }
                }
            }
            pos += fsz;
        }
        lnv_free(b->meta->alloc, buf, (size_t)body_sz, 1u);
        return true;
    }

    /* Stream frame-by-frame so huge seekable tags (e.g. 20 MiB cover / padding) seek-skip cleanly! */
    if (body_sz > scan_cap && b->is_seekable) {
        /* Tags larger than the scan cap are skipped as a whole and flagged ID3V2_OVERSIZED_SKIP (ADR-0015 §3). */
        meta_set_trunc_(b, LNV_MEDIA_TRUNC_ID3V2_OVERSIZED_SKIP);
        return true;
    }

    if (has_ext && body_sz >= 4u) {
        uint8_t ext[4];
        if (!lnv_mr_read_exact_(r, ext, 4u)) return true;
        body_pos += 4u;
        {
            uint32_t extsz = (ver == 4u)
                ? (((uint32_t)(ext[0] & 0x7Fu) << 21) | ((uint32_t)(ext[1] & 0x7Fu) << 14)
                   | ((uint32_t)(ext[2] & 0x7Fu) << 7) | (uint32_t)(ext[3] & 0x7Fu))
                : lnv_media_rd_u32be_(ext);
            uint32_t skip = (ver == 4u && extsz >= 4u) ? (extsz - 4u) : extsz;
            if ((uint64_t)skip > body_sz - body_pos) return true;
            if (b->is_seekable) {
                (void)lnv_mr_seek_(r, offset + 10 + (int64_t)(body_pos + skip), LNV_MEDIA_SEEK_SET);
            } else {
                uint8_t sink[256];
                uint32_t rem = skip;
                while (rem > 0u) {
                    size_t w = rem > sizeof(sink) ? sizeof(sink) : rem;
                    if (!lnv_mr_read_exact_(r, sink, w)) return true;
                    rem -= (uint32_t)w;
                }
            }
            body_pos += skip;
        }
    }

    while (body_pos + (ver == 2u ? 6u : 10u) <= body_sz) {
        uint8_t fh[10];
        uint32_t fhdr = (ver == 2u) ? 6u : 10u;
        char fid[5];
        uint32_t fsz;
        uint16_t fflags = 0u;
        bool compressed = false, encrypted = false, frame_unsync = false, has_dli = false;

        if (++b->boxes_scanned > LNV_MEDIA_MAX_BOX_SCAN) {
            meta_set_trunc_(b, LNV_MEDIA_TRUNC_CONTAINER_LIMIT);
            break;
        }
        if (!lnv_mr_read_exact_(r, fh, fhdr)) break;
        body_pos += fhdr;
        if (fh[0] == 0u) break; /* padding */

        if (ver == 2u) {
            memcpy(fid, fh, 3u); fid[3] = '\0';
            fsz = ((uint32_t)fh[3] << 16) | ((uint32_t)fh[4] << 8) | (uint32_t)fh[5];
        } else {
            memcpy(fid, fh, 4u); fid[4] = '\0';
            if (ver == 4u) {
                fsz = ((uint32_t)(fh[4] & 0x7Fu) << 21) | ((uint32_t)(fh[5] & 0x7Fu) << 14)
                    | ((uint32_t)(fh[6] & 0x7Fu) << 7)  | (uint32_t)(fh[7] & 0x7Fu);
            } else {
                fsz = lnv_media_rd_u32be_(fh + 4);
            }
            fflags = lnv_media_rd_u16be_(fh + 8);
            if (ver == 3u) {
                compressed = (fflags & 0x0080u) != 0u;
                encrypted  = (fflags & 0x0040u) != 0u;
            } else {
                compressed   = (fflags & 0x0008u) != 0u;
                encrypted    = (fflags & 0x0004u) != 0u;
                frame_unsync = (fflags & 0x0002u) != 0u || tag_unsync;
                has_dli      = (fflags & 0x0001u) != 0u;
            }
        }
        if (fsz == 0u || (uint64_t)fsz > body_sz - body_pos) break;

        {
            bool is_apic = (ver == 2u && memcmp(fid, "PIC", 3) == 0)
                        || (ver >= 3u && memcmp(fid, "APIC", 4) == 0);
            bool is_txxx = (ver >= 3u && memcmp(fid, "TXXX", 4) == 0);
            bool is_comm = (ver == 2u && memcmp(fid, "COM", 3) == 0)
                        || (ver >= 3u && memcmp(fid, "COMM", 4) == 0);
            const char *std_key = meta_id3_frame_to_key_(fid, ver);
            bool want = !compressed && !encrypted && (std_key != NULL || is_txxx || is_comm || (is_apic && !b->skip_covers));
            uint32_t max_frame = is_apic ? (b->lim.max_cover_bytes + 512u) : (b->lim.max_tag_value_bytes * 2u + 512u);

            if (want && fsz > max_frame) {
                meta_set_trunc_(b, is_apic ? LNV_MEDIA_TRUNC_COVER_SIZE : LNV_MEDIA_TRUNC_TEXT_VALUE);
                want = false;
            }

            if (!want) {
                body_pos += fsz;
                if (b->is_seekable) {
                    (void)lnv_mr_seek_(r, offset + 10 + (int64_t)body_pos, LNV_MEDIA_SEEK_SET);
                } else {
                    uint8_t sink[512];
                    uint32_t rem = fsz;
                    while (rem > 0u) {
                        size_t w = rem > sizeof(sink) ? sizeof(sink) : rem;
                        if (b->nonseek_bytes_read + (uint32_t)w > b->lim.max_nonseek_meta_bytes) {
                            meta_set_trunc_(b, LNV_MEDIA_TRUNC_NONSEEK_READ);
                            return true;
                        }
                        if (!lnv_mr_read_exact_(r, sink, w)) return true;
                        b->nonseek_bytes_read += (uint32_t)w;
                        rem -= (uint32_t)w;
                    }
                }
                continue;
            }

            {
                uint8_t *payload = (uint8_t *)lnv_alloc(b->meta->alloc, (size_t)fsz, 1u);
                size_t plen = (size_t)fsz;
                size_t poff = 0u;
                if (payload == NULL) return false;
                if (!b->is_seekable && b->nonseek_bytes_read + fsz > b->lim.max_nonseek_meta_bytes) {
                    lnv_free(b->meta->alloc, payload, (size_t)fsz, 1u);
                    meta_set_trunc_(b, LNV_MEDIA_TRUNC_NONSEEK_READ);
                    return true;
                }
                if (!lnv_mr_read_exact_(r, payload, (size_t)fsz)) {
                    lnv_free(b->meta->alloc, payload, (size_t)fsz, 1u);
                    return true;
                }
                if (!b->is_seekable) b->nonseek_bytes_read += fsz;
                body_pos += fsz;

                if (frame_unsync) plen = meta_unsync_in_place_(payload, plen);
                if (has_dli && plen >= 4u) poff = 4u;

                if (std_key != NULL && poff + 1u < plen) {
                    LnvMediaTextField tf;
                    bool skipped = false;
                    if (!meta_decode_id3_text_(b, payload[poff], payload + poff + 1u, plen - poff - 1u, &tf, &skipped)) {
                        lnv_free(b->meta->alloc, payload, (size_t)fsz, 1u);
                        return false;
                    }
                    if (!skipped && !meta_apply_kv_(b, std_key, &tf)) {
                        lnv_free(b->meta->alloc, payload, (size_t)fsz, 1u);
                        return false;
                    }
                } else if (is_comm && poff + 4u < plen) {
                    uint8_t enc = payload[poff];
                    size_t term_len = 0u;
                    size_t dlen = meta_find_nul_encoded_(enc, payload + poff + 4u, plen - poff - 4u, &term_len);
                    size_t voff = poff + 4u + dlen + term_len;
                    if (voff < plen) {
                        LnvMediaTextField tf;
                        bool skipped = false;
                        if (!meta_decode_id3_text_(b, enc, payload + voff, plen - voff, &tf, &skipped)) {
                            lnv_free(b->meta->alloc, payload, (size_t)fsz, 1u);
                            return false;
                        }
                        if (!skipped && !meta_apply_kv_(b, "COMMENT", &tf)) {
                            lnv_free(b->meta->alloc, payload, (size_t)fsz, 1u);
                            return false;
                        }
                    }
                } else if (is_txxx && poff + 1u < plen) {
                    uint8_t enc = payload[poff];
                    size_t term_len = 0u;
                    size_t dlen = meta_find_nul_encoded_(enc, payload + poff + 1u, plen - poff - 1u, &term_len);
                    size_t voff = poff + 1u + dlen + term_len;
                    LnvMediaTextField desc_tf, val_tf;
                    bool sk1 = false, sk2 = false;
                    if (!meta_decode_id3_text_(b, enc, payload + poff + 1u, dlen, &desc_tf, &sk1)) {
                        lnv_free(b->meta->alloc, payload, (size_t)fsz, 1u);
                        return false;
                    }
                    if (!sk1 && desc_tf.utf8 != NULL && voff < plen) {
                        if (!meta_decode_id3_text_(b, enc, payload + voff, plen - voff, &val_tf, &sk2)) {
                            lnv_free(b->meta->alloc, payload, (size_t)fsz, 1u);
                            return false;
                        }
                        if (!sk2 && !meta_apply_kv_(b, desc_tf.utf8, &val_tf)) {
                            lnv_free(b->meta->alloc, payload, (size_t)fsz, 1u);
                            return false;
                        }
                    }
                } else if (is_apic && poff + 2u < plen) {
                    uint8_t enc = payload[poff];
                    size_t cur = poff + 1u;
                    char mime[64];
                    uint32_t ptype = 0u;
                    mime[0] = '\0';
                    if (ver == 2u) {
                        if (cur + 4u <= plen) {
                            if (memcmp(payload + cur, "PNG", 3) == 0) snprintf(mime, sizeof(mime), "image/png");
                            else snprintf(mime, sizeof(mime), "image/jpeg");
                            cur += 3u;
                            ptype = payload[cur++];
                        }
                    } else {
                        size_t mlen = 0u;
                        while (cur + mlen < plen && payload[cur + mlen] != 0u) mlen++;
                        if (cur + mlen + 2u <= plen) {
                            size_t cp = mlen < sizeof(mime) - 1u ? mlen : sizeof(mime) - 1u;
                            memcpy(mime, payload + cur, cp);
                            mime[cp] = '\0';
                            cur += mlen + 1u;
                            ptype = payload[cur++];
                        }
                    }
                    if (cur < plen) {
                        size_t tlen = 0u;
                        size_t dlen = meta_find_nul_encoded_(enc, payload + cur, plen - cur, &tlen);
                        cur += dlen + tlen;
                        if (cur < plen) {
                            if (!meta_add_cover_(b, ptype, mime, payload + cur, plen - cur)) {
                                lnv_free(b->meta->alloc, payload, (size_t)fsz, 1u);
                                return false;
                            }
                        }
                    }
                }
                lnv_free(b->meta->alloc, payload, (size_t)fsz, 1u);
            }
        }
    }
    return true;
}

static bool meta_parse_id3v1_tail_(MetaBuild_ *b, LnvMediaReader_ *r)
{
    int64_t total_sz;
    uint8_t tag[128];
    if (!b->is_seekable) return true;
    total_sz = lnv_mr_size_(r);
    if (total_sz < 128) return true;
    if (lnv_mr_seek_(r, total_sz - 128, LNV_MEDIA_SEEK_SET) < 0) return true;
    if (!lnv_mr_read_exact_(r, tag, 128u)) return true;
    if (memcmp(tag, "TAG", 3) != 0) return true;

    b->meta->view.source_format = LNV_MEDIA_META_ID3V1;
    {
        static const struct { const char *key; size_t off; size_t len; } fields[5] = {
            { "TITLE",   3u, 30u },
            { "ARTIST", 33u, 30u },
            { "ALBUM",  63u, 30u },
            { "DATE",   93u,  4u },
            { "COMMENT",97u, 28u },
        };
        uint32_t i;
        for (i = 0u; i < 5u; i++) {
            size_t flen = fields[i].len;
            LnvMediaTextField tf;
            bool sk = false;
            while (flen > 0u && (tag[fields[i].off + flen - 1u] == 0u || tag[fields[i].off + flen - 1u] == ' ')) {
                flen--;
            }
            if (flen == 0u) continue;
            if (!meta_make_legacy_8bit_(b, tag + fields[i].off, flen, &tf, &sk)) return false;
            if (!sk && !meta_apply_kv_(b, fields[i].key, &tf)) return false;
        }
        /* ID3v1.1 track number at byte 126 when byte 125 == 0. */
        if (tag[125] == 0u && tag[126] != 0u) {
            b->meta->view.track_number = (uint32_t)tag[126];
        }
    }
    return true;
}

/* ==== WAV `ID3 ` Chunk Scanner =============================================================== */

static bool meta_parse_wav_id3_(MetaBuild_ *b, LnvMediaReader_ *r, int64_t base_off)
{
    uint8_t riff[12];
    int64_t pos;
    if (!b->is_seekable) return true;
    if (lnv_mr_seek_(r, base_off, LNV_MEDIA_SEEK_SET) < 0) return true;
    if (!lnv_mr_read_exact_(r, riff, 12u)) return true;
    pos = base_off + 12;
    while (b->boxes_scanned < LNV_MEDIA_MAX_BOX_SCAN) {
        uint8_t ch[8];
        uint32_t csz;
        b->boxes_scanned++;
        if (lnv_mr_seek_(r, pos, LNV_MEDIA_SEEK_SET) < 0) break;
        if (!lnv_mr_read_exact_(r, ch, 8u)) break;
        csz = lnv_media_rd_u32le_(ch + 4);
        if (memcmp(ch, "id3 ", 4) == 0 || memcmp(ch, "ID3 ", 4) == 0) {
            return meta_parse_id3v2_at_(b, r, pos + 8);
        }
        pos += 8 + (int64_t)csz + (csz & 1u);
    }
    return true;
}

/* ==== FLAC Metadata Block Parser ============================================================= */

static bool meta_parse_flac_(MetaBuild_ *b, LnvMediaReader_ *r, int64_t base_off)
{
    uint8_t magic[4];
    int64_t cur_off;
    if (b->is_seekable) {
        if (lnv_mr_seek_(r, base_off, LNV_MEDIA_SEEK_SET) < 0) return true;
    } else if (r->use_prefix) {
        r->prefix_pos = (size_t)base_off;
    }
    if (!lnv_mr_read_exact_(r, magic, 4u) || memcmp(magic, "fLaC", 4) != 0) return true;
    cur_off = base_off + 4;
    b->meta->view.source_format = LNV_MEDIA_META_FLAC;

    for (;;) {
        uint8_t bh[4];
        bool is_last;
        uint8_t btype;
        uint32_t blen;

        if (++b->boxes_scanned > LNV_MEDIA_MAX_BOX_SCAN) {
            meta_set_trunc_(b, LNV_MEDIA_TRUNC_CONTAINER_LIMIT);
            break;
        }
        if (!lnv_mr_read_exact_(r, bh, 4u)) break;
        cur_off += 4;
        is_last = (bh[0] & 0x80u) != 0u;
        btype = bh[0] & 0x7Fu;
        blen = ((uint32_t)bh[1] << 16) | ((uint32_t)bh[2] << 8) | (uint32_t)bh[3];

        if (btype == 4u /* VORBIS_COMMENT */ || (btype == 6u /* PICTURE */ && !b->skip_covers)) {
            uint32_t cap = (btype == 6u) ? (b->lim.max_cover_bytes + 4096u)
                                         : (b->lim.max_text_total_bytes + 65536u);
            if (blen == 0u) {
                if (is_last) break;
                continue;
            }
            if (blen > cap) {
                meta_set_trunc_(b, btype == 6u ? LNV_MEDIA_TRUNC_COVER_SIZE : LNV_MEDIA_TRUNC_TEXT_TOTAL);
                cur_off += (int64_t)blen;
                if (b->is_seekable) (void)lnv_mr_seek_(r, cur_off, LNV_MEDIA_SEEK_SET);
                else break;
            } else {
                uint8_t *buf = (uint8_t *)lnv_alloc(b->meta->alloc, (size_t)blen, 1u);
                if (buf == NULL) return false;
                if (!b->is_seekable &&
                    (b->nonseek_bytes_read >= b->lim.max_nonseek_meta_bytes ||
                     blen > b->lim.max_nonseek_meta_bytes - b->nonseek_bytes_read)) {
                    lnv_free(b->meta->alloc, buf, (size_t)blen, 1u);
                    meta_set_trunc_(b, LNV_MEDIA_TRUNC_NONSEEK_READ);
                    break;
                }
                if (!lnv_mr_read_exact_(r, buf, (size_t)blen)) {
                    lnv_free(b->meta->alloc, buf, (size_t)blen, 1u);
                    break;
                }
                if (!b->is_seekable) b->nonseek_bytes_read += blen;
                cur_off += (int64_t)blen;
                {
                    bool ok = (btype == 4u)
                            ? meta_parse_vorbis_comment_body_(b, buf, (size_t)blen)
                            : meta_parse_flac_picture_payload_(b, buf, (size_t)blen);
                    lnv_free(b->meta->alloc, buf, (size_t)blen, 1u);
                    if (!ok) return false;
                }
            }
        } else {
            cur_off += (int64_t)blen;
            if (b->is_seekable) {
                (void)lnv_mr_seek_(r, cur_off, LNV_MEDIA_SEEK_SET);
            } else {
                uint8_t sink[512];
                uint32_t rem = blen;
                if (b->nonseek_bytes_read >= b->lim.max_nonseek_meta_bytes ||
                    blen > b->lim.max_nonseek_meta_bytes - b->nonseek_bytes_read) {
                    meta_set_trunc_(b, LNV_MEDIA_TRUNC_NONSEEK_READ);
                    break;
                }
                while (rem > 0u) {
                    size_t w = rem > sizeof(sink) ? sizeof(sink) : rem;
                    if (!lnv_mr_read_exact_(r, sink, w)) return true;
                    b->nonseek_bytes_read += (uint32_t)w;
                    rem -= (uint32_t)w;
                }
            }
        }
        if (is_last) break;
    }
    return true;
}

/* ==== Ogg Vorbis / Opus Tag Parser (Pure C17, Zero libogg dependency needed!) ================ */

static bool meta_parse_ogg_tags_(MetaBuild_ *b, LnvMediaReader_ *r, int64_t base_off)
{
    uint8_t *pkt = NULL;
    size_t pkt_len = 0u, pkt_cap = 0u;
    uint32_t pkt_idx = 0u;
    uint32_t pages = 0u;
    bool done = false;

    if (b->is_seekable) {
        if (lnv_mr_seek_(r, base_off, LNV_MEDIA_SEEK_SET) < 0) return true;
    } else if (r->use_prefix) {
        r->prefix_pos = (size_t)base_off;
    }
    b->meta->view.source_format = LNV_MEDIA_META_OGG;

    while (!done && pages < LNV_MEDIA_MAX_OGG_HEADER_PAGES) {
        uint8_t ph[27];
        uint8_t segs[255];
        uint8_t nseg;
        uint32_t i;
        if (!lnv_mr_read_exact_(r, ph, 27u) || memcmp(ph, "OggS", 4) != 0) break;
        pages++;
        nseg = ph[26];
        if (!lnv_mr_read_exact_(r, segs, (size_t)nseg)) break;

        for (i = 0u; i < (uint32_t)nseg && !done; i++) {
            uint8_t slen = segs[i];
            if (pkt_len + (size_t)slen > LNV_MEDIA_MAX_OGG_PACKET_BYTES) {
                meta_set_trunc_(b, LNV_MEDIA_TRUNC_OGG_LIMIT);
                done = true;
                break;
            }
            if (pkt_len + (size_t)slen > pkt_cap) {
                size_t ncap = pkt_cap == 0u ? 4096u : pkt_cap * 2u;
                uint8_t *nb;
                while (ncap < pkt_len + (size_t)slen) ncap *= 2u;
                if (ncap > LNV_MEDIA_MAX_OGG_PACKET_BYTES) ncap = LNV_MEDIA_MAX_OGG_PACKET_BYTES;
                nb = (uint8_t *)lnv_realloc(b->meta->alloc, pkt, pkt_cap, ncap, 1u);
                if (nb == NULL) {
                    if (pkt != NULL) lnv_free(b->meta->alloc, pkt, pkt_cap, 1u);
                    return false;
                }
                pkt = nb;
                pkt_cap = ncap;
            }
            if (slen > 0u && !lnv_mr_read_exact_(r, pkt + pkt_len, (size_t)slen)) {
                done = true;
                break;
            }
            pkt_len += (size_t)slen;
            if (slen < 255u) {
                /* Packet complete! */
                if (pkt_idx == 1u) {
                    bool ok = true;
                    if (pkt_len >= 8u && memcmp(pkt, "OpusTags", 8) == 0) {
                        ok = meta_parse_vorbis_comment_body_(b, pkt + 8u, pkt_len - 8u);
                    } else if (pkt_len >= 7u && memcmp(pkt, "\x03vorbis", 7) == 0) {
                        ok = meta_parse_vorbis_comment_body_(b, pkt + 7u, pkt_len - 7u);
                    }
                    if (!ok) {
                        if (pkt != NULL) lnv_free(b->meta->alloc, pkt, pkt_cap, 1u);
                        return false;
                    }
                    done = true;
                }
                pkt_idx++;
                pkt_len = 0u;
            }
        }
    }
    if (!done && pages >= LNV_MEDIA_MAX_OGG_HEADER_PAGES) {
        meta_set_trunc_(b, LNV_MEDIA_TRUNC_OGG_LIMIT);
    }
    if (pkt != NULL) lnv_free(b->meta->alloc, pkt, pkt_cap, 1u);
    return true;
}

/* ==== MP4 / M4A Atom Tree Parser (Tracks + Gapless + Metadata) =============================== */

static bool mp4_parse_itunsmpb_(const char *s, uint32_t *out_delay, uint32_t *out_padding, uint64_t *out_orig)
{
    /* Format: " 00000000 00000840 000001C0 00000000000AC440 ..." (hex fields: 0, delay, padding, orig_samples) */
    unsigned long long vals[4] = { 0, 0, 0, 0 };
    const char *p = s;
    uint32_t i;
    if (p == NULL) return false;
    for (i = 0u; i < 4u; i++) {
        char *end = NULL;
        while (*p == ' ' || *p == '\t') p++;
        if (*p == '\0') return false;
        vals[i] = strtoull(p, &end, 16);
        if (end == p) return false;
        p = end;
    }
    if (vals[1] > 65536ULL || vals[2] > 65536ULL) return false;
    *out_delay = (uint32_t)vals[1];
    *out_padding = (uint32_t)vals[2];
    *out_orig = (uint64_t)vals[3];
    return true;
}

typedef struct Mp4Ctx_ {
    LnvMediaReader_ *r;
    LnvMediaMp4Info_ *info;
    MetaBuild_       *meta_b;
    uint32_t          boxes;
    bool              oom;
    bool              in_audio_trak; /* the one that `info` is about */
    uint32_t          cur_trak_timescale;
    uint64_t          cur_trak_duration;
    LnvMediaMp4Edit_  cur_trak_edit;
    uint32_t          mvhd_timescale;
} Mp4Ctx_;

static bool mp4_read_box_hdr_(LnvMediaReader_ *r, int64_t start, int64_t parent_end,
                              uint8_t out_type[4], int64_t *out_payload_off, int64_t *out_box_end)
{
    uint8_t h[8];
    uint64_t sz;
    int64_t hdr_len = 8;
    if (start + 8 > parent_end) return false;
    if (lnv_mr_seek_(r, start, LNV_MEDIA_SEEK_SET) < 0) return false;
    if (!lnv_mr_read_exact_(r, h, 8u)) return false;
    sz = (uint64_t)lnv_media_rd_u32be_(h);
    memcpy(out_type, h + 4, 4u);
    if (sz == 1u) {
        uint8_t ext[8];
        if (start + 16 > parent_end) return false;
        if (!lnv_mr_read_exact_(r, ext, 8u)) return false;
        sz = lnv_media_rd_u64be_(ext);
        hdr_len = 16;
        if (sz < 16u) return false;
    } else if (sz == 0u) {
        sz = (uint64_t)(parent_end - start);
    } else if (sz < 8u) {
        return false;
    }
    if (sz > (uint64_t)(parent_end - start)) return false;
    *out_payload_off = start + hdr_len;
    *out_box_end = start + (int64_t)sz;
    return true;
}

/* ---- AudioSpecificConfig (ISO/IEC 14496-3, 1.6.2.1) ---- */

typedef struct Mp4Bits_ {
    const uint8_t *data;
    uint32_t       size; /* in bits */
    uint32_t       at;   /* beyond `size`: more has been read than there is, as zeros */
} Mp4Bits_;

static uint32_t mp4_bits_(Mp4Bits_ *b, uint32_t count)
{
    uint32_t v = 0u, i;
    for (i = 0u; i < count; i++, b->at++) {
        v <<= 1;
        if (b->at < b->size) v |= (uint32_t)(b->data[b->at >> 3] >> (7u - (b->at & 7u))) & 1u;
    }
    return v;
}

static uint32_t mp4_asc_object_type_(Mp4Bits_ *b)
{
    const uint32_t type = mp4_bits_(b, 5u);
    return type == 31u ? 32u + mp4_bits_(b, 6u) : type;
}

static uint32_t mp4_asc_rate_(Mp4Bits_ *b)
{
    static const uint32_t k_rates[13] = { 96000u, 88200u, 64000u, 48000u, 44100u, 32000u, 24000u,
                                          22050u, 16000u, 12000u, 11025u, 8000u, 7350u };
    const uint32_t i = mp4_bits_(b, 4u);
    return i == 15u ? mp4_bits_(b, 24u) : i < 13u ? k_rates[i] : 0u;
}

/* What a decoder gives; 0: not said. HE-AAC holds half the rate, and what makes up the rest (SBR) is described either
 * first or, for the sake of old decoders, last. */
typedef struct Mp4Asc_ {
    uint32_t rate, channels;
    uint32_t sbr_core_rate; /* without SBR 0 */
} Mp4Asc_;

static Mp4Asc_ mp4_parse_asc_(const uint8_t *data, uint32_t bytes)
{
    static const uint8_t k_channels[8] = { 0u, 1u, 2u, 3u, 4u, 5u, 6u, 8u };
    Mp4Asc_ out = { 0u, 0u, 0u };
    Mp4Bits_ b;
    uint32_t type, rate, core, layout;
    bool sbr = false, ps = false;
    b.data = data;
    b.size = bytes * 8u;
    b.at = 0u;
    type = mp4_asc_object_type_(&b);
    rate = core = mp4_asc_rate_(&b);
    layout = mp4_bits_(&b, 4u);
    if (type == 5u || type == 29u) {
        sbr = true;
        ps = type == 29u;
        rate = mp4_asc_rate_(&b);
        type = mp4_asc_object_type_(&b);
    }
    if (b.at > b.size || rate < 7350u || rate > 384000u || core == 0u || type == 0u) return out; /* damaged */
    if (!sbr && type == 2u && layout != 0u) { /* AAC-LC; with layout 0 a description of the channels comes first */
        (void)mp4_bits_(&b, 1u);
        if (mp4_bits_(&b, 1u) != 0u) (void)mp4_bits_(&b, 14u);
        (void)mp4_bits_(&b, 1u);
        if (mp4_bits_(&b, 11u) == 0x2B7u && mp4_asc_object_type_(&b) == 5u && mp4_bits_(&b, 1u) != 0u) {
            const uint32_t full = mp4_asc_rate_(&b);
            if (b.at <= b.size && full >= 7350u && full <= 384000u) {
                sbr = true;
                rate = full;
                if (mp4_bits_(&b, 11u) == 0x548u) ps = mp4_bits_(&b, 1u) != 0u; /* zeros behind the end */
            }
        }
    }
    out.rate = rate;
    out.channels = layout < 8u ? k_channels[layout] : 0u;
    if (ps && out.channels == 1u) out.channels = 2u;
    out.sbr_core_rate = sbr ? core : 0u;
    return out;
}

/* The tag and the length of an MPEG-4 descriptor. */
static bool mp4_descriptor_(const uint8_t *data, uint32_t size, uint32_t *at, uint8_t tag, uint32_t *out_length)
{
    uint32_t n = 0u, i;
    if (*at >= size || data[*at] != tag) return false;
    ++*at;
    for (i = 0u; i < 4u && *at < size; i++) {
        const uint8_t c = data[(*at)++];
        n = (n << 7) | (c & 0x7Fu);
        if ((c & 0x80u) == 0u) {
            *out_length = n;
            return true;
        }
    }
    return false;
}

/* `esds` in the entry of an AAC track says more than the fields of the entry. */
static void mp4_read_esds_(Mp4Ctx_ *mc, int64_t from, int64_t end)
{
    uint8_t type[4], d[128];
    int64_t payload = 0, next = 0;
    for (; mp4_read_box_hdr_(mc->r, from, end, type, &payload, &next); from = next) {
        uint32_t at = 4u, size, length = 0u;
        uint8_t flags;
        Mp4Asc_ asc;
        if (++mc->boxes > LNV_MEDIA_MAX_BOX_SCAN) return;
        if (memcmp(type, "esds", 4) != 0) continue;
        size = next - payload < (int64_t)sizeof(d) ? (uint32_t)(next - payload) : (uint32_t)sizeof(d);
        if (lnv_mr_seek_(mc->r, payload, LNV_MEDIA_SEEK_SET) < 0 || !lnv_mr_read_exact_(mc->r, d, size)) return;
        if (!mp4_descriptor_(d, size, &at, 0x03u, &length) || at + 3u > size) return;
        flags = d[at + 2u];
        at += 3u;
        if ((flags & 0x80u) != 0u) at += 2u;
        if ((flags & 0x40u) != 0u) at += at < size ? 1u + d[at] : 1u;
        if ((flags & 0x20u) != 0u) at += 2u;
        if (!mp4_descriptor_(d, size, &at, 0x04u, &length) || at >= size) return;
        if (d[at] != 0x40u && (d[at] < 0x66u || d[at] > 0x68u)) return; /* not AAC: what follows means something else */
        at += 13u;
        if (!mp4_descriptor_(d, size, &at, 0x05u, &length)) return;
        if (length > size - at) length = size - at;
        asc = mp4_parse_asc_(d + at, length);
        if (asc.rate == 0u) return;
        mc->info->sample_rate = asc.rate;
        if (asc.channels != 0u) mc->info->channels = asc.channels;
        mc->info->sbr_core_rate = asc.sbr_core_rate;
        return;
    }
}

static void mp4_parse_ilst_item_(Mp4Ctx_ *mc, const uint8_t item_type[4], int64_t start, int64_t end)
{
    int64_t pos = start;
    char freeform_name[128];
    freeform_name[0] = '\0';

    while (pos + 8 <= end && !mc->oom) {
        uint8_t bt[4];
        int64_t poff = 0, bend = 0;
        if (++mc->boxes > LNV_MEDIA_MAX_BOX_SCAN) {
            if (mc->meta_b != NULL) meta_set_trunc_(mc->meta_b, LNV_MEDIA_TRUNC_CONTAINER_LIMIT);
            return;
        }
        if (!mp4_read_box_hdr_(mc->r, pos, end, bt, &poff, &bend)) break;
        pos = bend;

        if (memcmp(item_type, "----", 4) == 0 && memcmp(bt, "name", 4) == 0 && bend - poff > 4) {
            size_t nlen = (size_t)(bend - poff - 4);
            if (nlen >= sizeof(freeform_name)) nlen = sizeof(freeform_name) - 1u;
            /* Without all of it there is no name: what follows it in memory was never set. */
            if (lnv_mr_seek_(mc->r, poff + 4, LNV_MEDIA_SEEK_SET) < 0 || !lnv_mr_read_exact_(mc->r, freeform_name, nlen)) {
                nlen = 0u;
            }
            freeform_name[nlen] = '\0';
        } else if (memcmp(bt, "data", 4) == 0 && bend - poff >= 8) {
            uint8_t dh[8];
            uint32_t dtype;
            int64_t voff = poff + 8;
            int64_t vlen = bend - voff;
            if (lnv_mr_seek_(mc->r, poff, LNV_MEDIA_SEEK_SET) < 0 || !lnv_mr_read_exact_(mc->r, dh, 8u)) continue;
            dtype = lnv_media_rd_u32be_(dh) & 0x00FFFFFFu;

            if (memcmp(item_type, "----", 4) == 0 && meta_ascii_casecmp_(freeform_name, "iTunSMPB") == 0
                && mc->info != NULL && vlen > 0 && vlen < 512) {
                char sb[512];
                if (lnv_mr_read_exact_(mc->r, sb, (size_t)vlen)) {
                    sb[vlen] = '\0';
                    if (mp4_parse_itunsmpb_(sb, &mc->info->encoder_delay,
                                            &mc->info->encoder_padding, &mc->info->original_samples)) {
                        mc->info->has_gapless = true;
                    }
                }
            }
            if (mc->meta_b == NULL || vlen <= 0) continue;

            if (memcmp(item_type, "covr", 4) == 0) {
                if (mc->meta_b->skip_covers) continue;
                if ((uint64_t)vlen > (uint64_t)mc->meta_b->lim.max_cover_bytes) {
                    meta_set_trunc_(mc->meta_b, LNV_MEDIA_TRUNC_COVER_SIZE);
                    continue;
                }
                {
                    uint8_t *img = (uint8_t *)lnv_alloc(mc->meta_b->meta->alloc, (size_t)vlen, 1u);
                    if (img == NULL) { mc->oom = true; return; }
                    if (lnv_mr_read_exact_(mc->r, img, (size_t)vlen)) {
                        const char *mime = (dtype == 14u) ? "image/png" : "image/jpeg";
                        if (!meta_add_cover_(mc->meta_b, LNV_MEDIA_COVER_FRONT, mime, img, (size_t)vlen)) {
                            mc->oom = true;
                        }
                    }
                    lnv_free(mc->meta_b->meta->alloc, img, (size_t)vlen, 1u);
                }
            } else if ((memcmp(item_type, "trkn", 4) == 0 || memcmp(item_type, "disk", 4) == 0) && vlen >= 6) {
                uint8_t nb[8];
                size_t to_read = (size_t)(vlen < 8 ? vlen : 8);
                memset(nb, 0, sizeof(nb));
                if (lnv_mr_read_exact_(mc->r, nb, to_read)) {
                    uint32_t num = lnv_media_rd_u16be_(nb + 2);
                    uint32_t tot = (to_read >= 6u) ? lnv_media_rd_u16be_(nb + 4) : 0u;
                    if (memcmp(item_type, "trkn", 4) == 0) {
                        if (num > 0u) mc->meta_b->meta->view.track_number = num;
                        if (tot > 0u) mc->meta_b->meta->view.track_total = tot;
                    } else {
                        if (num > 0u) mc->meta_b->meta->view.disc_number = num;
                        if (tot > 0u) mc->meta_b->meta->view.disc_total = tot;
                    }
                }
            } else if (dtype == 1u /* UTF-8 */) {
                const char *k = NULL;
                if (item_type[0] == 0xA9u && memcmp(item_type + 1, "nam", 3) == 0) k = "TITLE";
                else if (item_type[0] == 0xA9u && memcmp(item_type + 1, "ART", 3) == 0) k = "ARTIST";
                else if (item_type[0] == 0xA9u && memcmp(item_type + 1, "alb", 3) == 0) k = "ALBUM";
                else if (memcmp(item_type, "aART", 4) == 0) k = "ALBUMARTIST";
                else if (item_type[0] == 0xA9u && memcmp(item_type + 1, "day", 3) == 0) k = "DATE";
                else if (item_type[0] == 0xA9u && memcmp(item_type + 1, "gen", 3) == 0) k = "GENRE";
                else if (item_type[0] == 0xA9u && memcmp(item_type + 1, "cmt", 3) == 0) k = "COMMENT";
                else if (memcmp(item_type, "----", 4) == 0 && freeform_name[0] != '\0') k = freeform_name;
                if (k != NULL) {
                    if ((uint64_t)vlen > (uint64_t)mc->meta_b->lim.max_tag_value_bytes) {
                        meta_set_trunc_(mc->meta_b, LNV_MEDIA_TRUNC_TEXT_VALUE);
                        continue;
                    }
                    {
                        uint8_t *tb = (uint8_t *)lnv_alloc(mc->meta_b->meta->alloc, (size_t)vlen, 1u);
                        LnvMediaTextField tf;
                        bool sk = false;
                        if (tb == NULL) { mc->oom = true; return; }
                        if (lnv_mr_read_exact_(mc->r, tb, (size_t)vlen)) {
                            if (!meta_make_utf8_field_(mc->meta_b, tb, (size_t)vlen, &tf, &sk)) mc->oom = true;
                            else if (!sk && !meta_apply_kv_(mc->meta_b, k, &tf)) mc->oom = true;
                        }
                        lnv_free(mc->meta_b->meta->alloc, tb, (size_t)vlen, 1u);
                    }
                }
            }
        }
    }
}

static void mp4_walk_boxes_(Mp4Ctx_ *mc, int64_t start, int64_t end, uint32_t depth)
{
    int64_t pos = start;
    if (depth >= LNV_MEDIA_MAX_CONTAINER_DEPTH) {
        if (mc->meta_b != NULL) meta_set_trunc_(mc->meta_b, LNV_MEDIA_TRUNC_CONTAINER_LIMIT);
        return;
    }

    while (pos + 8 <= end && !mc->oom) {
        const int64_t type_at = pos + 4;
        uint8_t bt[4];
        int64_t poff = 0, bend = 0;
        if (++mc->boxes > LNV_MEDIA_MAX_BOX_SCAN) {
            if (mc->meta_b != NULL) meta_set_trunc_(mc->meta_b, LNV_MEDIA_TRUNC_CONTAINER_LIMIT);
            return;
        }
        if (!mp4_read_box_hdr_(mc->r, pos, end, bt, &poff, &bend)) break;
        pos = bend;

        if (memcmp(bt, "moov", 4) == 0 || memcmp(bt, "mdia", 4) == 0
            || memcmp(bt, "minf", 4) == 0 || memcmp(bt, "stbl", 4) == 0
            || memcmp(bt, "udta", 4) == 0 || memcmp(bt, "edts", 4) == 0) {
            mp4_walk_boxes_(mc, poff, bend, depth + 1u);
        } else if (memcmp(bt, "trak", 4) == 0) {
            mc->in_audio_trak = false;
            mc->cur_trak_timescale = 0u;
            mc->cur_trak_duration = 0u;
            memset(&mc->cur_trak_edit, 0, sizeof(mc->cur_trak_edit));
            mp4_walk_boxes_(mc, poff, bend, depth + 1u);
            if (mc->in_audio_trak) {
                mc->info->edit = mc->cur_trak_edit;
                mc->info->trak_at = type_at;
                mc->in_audio_trak = false;
            }
        } else if (memcmp(bt, "meta", 4) == 0 && bend - poff >= 4) {
            /* FullBox: skip 4 bytes version/flags. */
            mp4_walk_boxes_(mc, poff + 4, bend, depth + 1u);
        } else if (memcmp(bt, "ilst", 4) == 0) {
            int64_t ipos = poff;
            while (ipos + 8 <= bend && !mc->oom) {
                uint8_t it[4];
                int64_t ipoff = 0, ibend = 0;
                if (++mc->boxes > LNV_MEDIA_MAX_BOX_SCAN) {
                    if (mc->meta_b != NULL) meta_set_trunc_(mc->meta_b, LNV_MEDIA_TRUNC_CONTAINER_LIMIT);
                    return;
                }
                if (!mp4_read_box_hdr_(mc->r, ipos, bend, it, &ipoff, &ibend)) break;
                ipos = ibend;
                mp4_parse_ilst_item_(mc, it, ipoff, ibend);
            }
        } else if (memcmp(bt, "mvhd", 4) == 0 && bend - poff >= 24) {
            uint8_t mb[32];
            size_t want = (size_t)(bend - poff < 32 ? bend - poff : 32);
            if (lnv_mr_seek_(mc->r, poff, LNV_MEDIA_SEEK_SET) >= 0 && lnv_mr_read_exact_(mc->r, mb, want)) {
                if (mb[0] == 0u && want >= 20u) {
                    mc->mvhd_timescale = lnv_media_rd_u32be_(mb + 12);
                } else if (mb[0] == 1u && want >= 32u) {
                    mc->mvhd_timescale = lnv_media_rd_u32be_(mb + 20);
                }
            }
        } else if (memcmp(bt, "mdhd", 4) == 0 && bend - poff >= 20) {
            uint8_t mb[32];
            size_t want = (size_t)(bend - poff < 32 ? bend - poff : 32);
            if (lnv_mr_seek_(mc->r, poff, LNV_MEDIA_SEEK_SET) >= 0 && lnv_mr_read_exact_(mc->r, mb, want)) {
                if (mb[0] == 0u && want >= 20u) {
                    mc->cur_trak_timescale = lnv_media_rd_u32be_(mb + 12);
                    mc->cur_trak_duration  = (uint64_t)lnv_media_rd_u32be_(mb + 16);
                } else if (mb[0] == 1u && want >= 32u) {
                    mc->cur_trak_timescale = lnv_media_rd_u32be_(mb + 20);
                    mc->cur_trak_duration  = lnv_media_rd_u64be_(mb + 24);
                }
            }
        } else if (memcmp(bt, "elst", 4) == 0 && mc->info != NULL && !mc->cur_trak_edit.valid) {
            mc->cur_trak_edit = lnv_media_mp4_read_edit_(mc->r, poff, bend);
        } else if (memcmp(bt, "stsd", 4) == 0 && mc->info != NULL && !mc->info->valid && bend - poff >= 36) {
            uint8_t sb[64];
            size_t want = (size_t)(bend - poff < 64 ? bend - poff : 64);
            if (lnv_mr_seek_(mc->r, poff, LNV_MEDIA_SEEK_SET) >= 0 && lnv_mr_read_exact_(mc->r, sb, want)) {
                uint32_t entry_cnt = lnv_media_rd_u32be_(sb + 4);
                if (entry_cnt >= 1u && want >= 40u) {
                    const uint8_t *e = sb + 8;
                    if (memcmp(e + 4, "mp4a", 4) == 0 || memcmp(e + 4, "alac", 4) == 0) {
                        uint32_t ch = lnv_media_rd_u16be_(e + 24);
                        uint32_t bps = lnv_media_rd_u16be_(e + 26);
                        uint32_t sr = lnv_media_rd_u16be_(e + 32);
                        /* The field has 16 bits. For higher rates it is 0 or, from careless writers, the rest. */
                        if (sr == 0u || (mc->cur_trak_timescale > UINT16_MAX
                                         && sr == (mc->cur_trak_timescale & UINT16_MAX))) {
                            sr = mc->cur_trak_timescale;
                        }
                        mc->info->valid = true;
                        mc->info->audio_codec = (memcmp(e + 4, "alac", 4) == 0)
                                              ? LNV_MEDIA_CODEC_ALAC : LNV_MEDIA_CODEC_AAC;
                        mc->info->channels = ch;
                        mc->info->bits_per_sample = bps != 0u ? bps : 16u;
                        mc->info->sample_rate = sr;
                        mc->info->timescale = mc->cur_trak_timescale != 0u ? mc->cur_trak_timescale : sr;
                        mc->info->duration_ticks = mc->cur_trak_duration;
                        mc->in_audio_trak = true;
                        if (mc->info->audio_codec == LNV_MEDIA_CODEC_AAC) {
                            /* 1 and 2: QuickTime, with more fields. Not so if `stsd` itself has a version. */
                            const uint32_t version = sb[0] == 0u ? lnv_media_rd_u16be_(e + 16) : 0u;
                            const int64_t entry_end = poff + 8 + (int64_t)lnv_media_rd_u32be_(e);
                            mp4_read_esds_(mc, poff + 8 + (version == 1u ? 52 : version == 2u ? 72 : 36),
                                           entry_end < bend ? entry_end : bend);
                        }
                    }
                }
            }
        }
    }
}

#define MP4_MAX_LEAD (LNV_MEDIA_MAX_TOTAL_FRAMES / 2u) /* the sound has to fit in as well */

/* What is played, from what the boxes say. They come in any order, so this is done when all of them have been read.
 * False: a number of the track does not fit. */
static bool mp4_finish_info_(LnvMediaMp4Info_ *info, uint32_t movie_timescale)
{
    const LnvMediaMp4Edit_ *e = &info->edit;
    const uint64_t sr = info->sample_rate;
    uint64_t track = 0u, start = 0u, length = 0u;
    const bool track_fits = info->timescale == 0u || lnv_media_mul_div_u64_(info->duration_ticks, sr, info->timescale, &track);
    if (info->has_gapless && info->sbr_core_rate != 0u && info->sbr_core_rate == info->sample_rate / 2u &&
        info->original_samples < UINT64_MAX / 4u) {
        /* iTunSMPB of HE-AAC may count the frames without SBR, which are half as many. Its three numbers make up the whole
         * track, and that tells. If they do not fit at all, because one of the lengths is not known, it is taken to count
         * in the unit of the track. */
        const uint64_t all = info->original_samples + info->encoder_delay + info->encoder_padding;
        bool half = info->timescale == info->sbr_core_rate;
        if (info->original_samples > 0u && track >= all / 2u && track <= 2u * all + all / 2u) half = track > all + all / 2u;
        if (half) {
            info->encoder_delay *= 2u;
            info->encoder_padding *= 2u;
            info->original_samples *= 2u;
        }
    }
    /* An edit that starts behind the end of the track is damaged, and one with times that are out of all proportion: play
     * the whole track. */
    bool edited = e->valid && (info->duration_ticks == 0u || (uint64_t)e->start < info->duration_ticks) &&
                        lnv_media_mul_div_u64_((uint64_t)e->start, sr, info->timescale, &start) && start <= UINT32_MAX;
    if (edited && movie_timescale > 0u) {
        if (!lnv_media_mul_div_u64_(e->empty, sr, movie_timescale, &info->lead_frames) || info->lead_frames > MP4_MAX_LEAD ||
            !lnv_media_mul_div_u64_(e->length, sr, movie_timescale, &length)) {
            edited = false;
            info->lead_frames = 0u;
            length = 0u;
        }
    }
    /* iTunSMPB is as exact about what the encoder has added, or more: the edit counts only where it shows less. */
    if (edited && info->has_gapless) {
        const uint64_t rounding = movie_timescale > 0u ? 2u * sr / movie_timescale + 1u : 0u;
        const uint64_t later = start > info->encoder_delay ? start - info->encoder_delay : 0u;
        uint64_t left = info->original_samples;
        if (left > later) left -= later; /* else one of them is damaged */
        if (length > 0u && (left == 0u || length + rounding < left)) left = length;
        info->encoder_delay += (uint32_t)later;
        info->original_samples = left;
    } else if (edited) {
        info->has_gapless = true;
        info->encoder_delay = (uint32_t)start;
        info->original_samples = length;
    }
    length = info->original_samples;
    if (edited && track > info->encoder_delay && length > track - info->encoder_delay) length = track - info->encoder_delay;
    if (length == 0u) { /* to the end */
        if (!track_fits) return false;
        length = info->has_gapless && track > info->encoder_delay ? track - info->encoder_delay : track;
    }
    if (length > UINT64_MAX - info->lead_frames) return false;
    info->total_frames = length > 0u ? info->lead_frames + length : 0u;
    return true;
}

LnvResult lnv_media_mp4_probe_tracks_(LnvMediaSource *src)
{
    Mp4Ctx_ mc;
    int64_t fsz;
    if (!src->reader.is_seekable) {
        (void)lnv_context_fail(src->ctx, LNV_ERR_UNSUPPORTED, "media: MP4 requires seekable source");
        return LNV_ERR_UNSUPPORTED;
    }
    fsz = lnv_mr_size_(&src->reader);
    if (fsz < 16) return LNV_ERR_INVALID_DATA;

    memset(&mc, 0, sizeof(mc));
    memset(&src->mp4_info, 0, sizeof(src->mp4_info));
    mc.r = &src->reader;
    mc.info = &src->mp4_info;
    mp4_walk_boxes_(&mc, 0, fsz, 0u);
    if (!src->mp4_info.valid) {
        if (src->video_track_count > 0u) {
            return LNV_ERR_NOT_FOUND;
        }
        (void)lnv_context_fail(src->ctx, LNV_ERR_INVALID_DATA, "media: MP4 contains no AAC/ALAC audio track");
        return LNV_ERR_INVALID_DATA;
    }
    if (!mp4_finish_info_(&src->mp4_info, mc.mvhd_timescale)) {
        return lnv_context_fail(src->ctx, LNV_ERR_LIMIT_EXCEEDED, "media: MP4 track frames overflow uint64");
    }
    return lnv_media_validate_audio_params_(src->ctx, src->mp4_info.channels, src->mp4_info.sample_rate,
                                            src->mp4_info.total_frames);
}

/* ==== Public Metadata API ==================================================================== */

LnvResult lnv_media_parse_metadata_internal_(LnvMediaSource *src, const LnvMediaLimits *limits,
                                             bool skip_covers, LnvMediaMetadata **out_meta)
{
    LnvMediaMetadata *m;
    MetaBuild_ b;
    int64_t saved_pos = -1;
    bool ok = true;

    m = (LnvMediaMetadata *)lnv_alloc(src->alloc, sizeof(*m), LNV_ALIGNOF(LnvMediaMetadata));
    if (m == NULL) return LNV_ERR_OUT_OF_MEMORY;
    memset(m, 0, sizeof(*m));
    m->alloc = src->alloc;
    lnv_arena_init(&m->arena, src->alloc, 4096u, 0u);

    memset(&b, 0, sizeof(b));
    b.meta = m;
    b.lim = *limits;
    b.skip_covers = skip_covers;
    b.is_seekable = src->reader.is_seekable;

    if (src->reader.is_seekable) {
        saved_pos = lnv_mr_tell_(&src->reader);
    }

    m->view.duration_ns = src->track.duration_ns;

    if (src->has_leading_id3v2) {
        ok = meta_parse_id3v2_at_(&b, &src->reader, 0);
    } else if (src->id3v2_total_bytes > 0u) {
        meta_set_trunc_(&b, LNV_MEDIA_TRUNC_ID3V2_OVERSIZED_SKIP);
    }

    if (ok) {
        if (src->track.codec == LNV_MEDIA_CODEC_FLAC) {
            ok = meta_parse_flac_(&b, &src->reader, (int64_t)src->audio_start_offset);
        } else if (src->track.codec == LNV_MEDIA_CODEC_OPUS || src->track.codec == LNV_MEDIA_CODEC_VORBIS) {
            ok = meta_parse_ogg_tags_(&b, &src->reader, (int64_t)src->audio_start_offset);
        } else if (src->track.codec == LNV_MEDIA_CODEC_WAV) {
            if (!src->has_leading_id3v2) {
                ok = meta_parse_wav_id3_(&b, &src->reader, (int64_t)src->audio_start_offset);
            }
        } else if (src->mp4_info.valid || strcmp(src->container_name, "mp4") == 0) {
            int64_t fsz = lnv_mr_size_(&src->reader);
            if (fsz >= 16 && src->reader.is_seekable) {
                Mp4Ctx_ mc;
                memset(&mc, 0, sizeof(mc));
                mc.r = &src->reader;
                mc.meta_b = &b;
                m->view.source_format = LNV_MEDIA_META_MP4;
                mp4_walk_boxes_(&mc, 0, fsz, 0u);
                if (mc.oom) ok = false;
            }
        } else if (src->track.codec == LNV_MEDIA_CODEC_MP3 && !src->has_leading_id3v2) {
            ok = meta_parse_id3v1_tail_(&b, &src->reader);
        }
    }

    if (src->reader.is_seekable && saved_pos >= 0) {
        (void)lnv_mr_seek_(&src->reader, saved_pos, LNV_MEDIA_SEEK_SET);
    } else if (src->reader.use_prefix) {
        src->reader.prefix_pos = 0u;
    }

    if (!ok) {
        lnv_media_metadata_destroy(m);
        return LNV_ERR_OUT_OF_MEMORY;
    }

    *out_meta = m;
    return LNV_OK;
}

LnvResult lnv_media_source_read_metadata(LnvMediaSource *source, const LnvMediaMetaReadDesc *desc,
                                         LnvMediaMetadata **out_meta)
{
    LnvMediaLimits lim;
    bool skip_covers = false;

    if (out_meta != NULL) *out_meta = NULL;
    if (source == NULL || out_meta == NULL) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    if (lnv_atomic_load_u32(&source->attached_to_feeder, LNV_ORDER_ACQUIRE) != 0u) {
        LNV_ASSERT(false); /* read_metadata while source is attached to an active feeder */
        return LNV_ERR_BUSY;
    }
    if (lnv_atomic_load_u32(&source->attached_to_player, LNV_ORDER_ACQUIRE) != 0u) {
        return LNV_ERR_BUSY;
    }
    if (desc != NULL) {
        if (desc->size != 0u && desc->size < sizeof(uint32_t)) {
            return LNV_ERR_INVALID_ARGUMENT;
        }
        if ((desc->size == 0u ||
             desc->size >= (uint32_t)(offsetof(LnvMediaMetaReadDesc, limits) + sizeof(LnvMediaLimits))) &&
            desc->limits.size != 0u) {
            lim = lnv_media_resolve_limits_(&desc->limits);
        } else {
            lim = source->limits;
        }
        if (desc->size == 0u || desc->size >= offsetof(LnvMediaMetaReadDesc, skip_covers) + sizeof(bool)) {
            skip_covers = desc->skip_covers;
        }
    } else {
        lim = source->limits;
    }

    return lnv_media_parse_metadata_internal_(source, &lim, skip_covers, out_meta);
}

LnvResult lnv_media_metadata_view(const LnvMediaMetadata *meta, LnvMediaMetadataView *out_view)
{
    if (meta == NULL || out_view == NULL) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    *out_view = meta->view;
    return LNV_OK;
}

void lnv_media_metadata_destroy(LnvMediaMetadata *meta)
{
    const LnvAllocator *al;
    if (meta == NULL) return;
    al = meta->alloc;
    if (meta->covers_mut != NULL) {
        lnv_free(al, meta->covers_mut, (size_t)meta->covers_cap * sizeof(LnvMediaCoverArt),
                 LNV_ALIGNOF(LnvMediaCoverArt));
    }
    if (meta->extras_mut != NULL) {
        lnv_free(al, meta->extras_mut, (size_t)meta->extras_cap * sizeof(LnvMediaTagPair),
                 LNV_ALIGNOF(LnvMediaTagPair));
    }
    lnv_arena_destroy(&meta->arena);
    lnv_free(al, meta, sizeof(*meta), LNV_ALIGNOF(LnvMediaMetadata));
}
