/*
 * Lunivect Player Demo - Read-only osu! beatmap/storyboard/directory importer (T4-VAL-03).
 * SPDX-License-Identifier: MIT
 */
#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#  define _POSIX_C_SOURCE 200809L
#endif
#include "osu_importer.h"

#include "lunivect/core/text.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <windows.h>
#else
#  include <dirent.h>
#  include <sys/stat.h>
#endif

/* ==== Bounded Parsing & Sanitization Helpers ================================================= */

static void osu_copy_utf8_clean_(const char *src, size_t src_len, char *dst, size_t dst_cap)
{
    size_t i = 0u, out = 0u;
    if (dst == NULL || dst_cap == 0u) return;
    if (src == NULL || src_len == 0u) {
        dst[0] = '\0';
        return;
    }
    while (i < src_len && out + 1u < dst_cap) {
        size_t next = i;
        uint32_t cp = lnv_utf8_decode(src, src_len, &next);
        size_t step = next > i ? (next - i) : 1u;
        if (cp == 0u) {
            i = next > i ? next : (i + 1u);
            continue;
        }
        if (cp < 0x20u && cp != '\t') {
            i += step;
            continue;
        }
        if (cp == LNV_REPLACEMENT_CHAR && (unsigned char)src[i] >= 0x80u &&
            !(step == 3u && (unsigned char)src[i] == 0xEFu &&
              (unsigned char)src[i + 1u] == 0xBFu && (unsigned char)src[i + 2u] == 0xBDu)) {
            /* Drop invalid UTF-8 byte sequence rather than propagating corrupt bytes. */
            i += step;
            continue;
        }
        if (out + step >= dst_cap) break;
        memcpy(dst + out, src + i, step);
        out += step;
        i += step;
    }
    dst[out] = '\0';
}

static void osu_trim_span_(const char *s, size_t len, const char **out_s, size_t *out_len)
{
    size_t a = 0u, b = len;
    while (a < b && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r' || s[a] == '\n')) a++;
    while (b > a && (s[b - 1u] == ' ' || s[b - 1u] == '\t' || s[b - 1u] == '\r' || s[b - 1u] == '\n')) b--;
    *out_s = s + a;
    *out_len = b - a;
}

static void osu_unquote_span_(const char *s, size_t len, const char **out_s, size_t *out_len)
{
    osu_trim_span_(s, len, &s, &len);
    if (len >= 2u && s[0] == '"' && s[len - 1u] == '"') {
        s++;
        len -= 2u;
    }
    *out_s = s;
    *out_len = len;
}

static bool osu_parse_i64_strict_(const char *s, size_t len, int64_t *out_v)
{
    char buf[48];
    char *end = NULL;
    long long v;
    osu_trim_span_(s, len, &s, &len);
    if (len == 0u || len >= sizeof(buf)) return false;
    memcpy(buf, s, len);
    buf[len] = '\0';
    v = strtoll(buf, &end, 10);
    if (end != buf + len) return false;
    *out_v = (int64_t)v;
    return true;
}

static bool osu_parse_f64_strict_(const char *s, size_t len, double *out_v)
{
    char buf[64];
    char *end = NULL;
    double v;
    osu_trim_span_(s, len, &s, &len);
    if (len == 0u || len >= sizeof(buf)) return false;
    memcpy(buf, s, len);
    buf[len] = '\0';
    v = strtod(buf, &end);
    if (end != buf + len || !isfinite(v)) return false;
    *out_v = v;
    return true;
}

static int64_t osu_clamp_ms_(int64_t v)
{
    if (v < 0) return 0;
    if (v > LNV_OSU_MAX_DURATION_MS) return LNV_OSU_MAX_DURATION_MS;
    return v;
}

static float osu_clamp_f_(double v, float lo, float hi)
{
    if (!isfinite(v)) return lo;
    if (v < (double)lo) return lo;
    if (v > (double)hi) return hi;
    return (float)v;
}

static bool osu_segment_is_safe_(const char *seg, size_t seg_len)
{
    size_t stem_len = 0u;
    char lower[8];
    size_t i;

    if (seg_len == 0u) return false;
    if ((seg_len == 1u && seg[0] == '.') ||
        (seg_len == 2u && seg[0] == '.' && seg[1] == '.')) {
        return false;
    }
    /* Windows silently strips trailing dots and spaces, aliasing filenames and device names. */
    if (seg[seg_len - 1u] == '.' || seg[seg_len - 1u] == ' ') return false;

    /* Extract stem before the first '.', then trim trailing spaces before checking Windows device names. */
    while (stem_len < seg_len && seg[stem_len] != '.') {
        stem_len++;
    }
    while (stem_len > 0u && seg[stem_len - 1u] == ' ') {
        stem_len--;
    }
    if (stem_len == 3u || stem_len == 4u) {
        for (i = 0u; i < stem_len; ++i) {
            unsigned char c = (unsigned char)seg[i];
            lower[i] = (char)((c >= 'A' && c <= 'Z') ? (c - 'A' + 'a') : c);
        }
        lower[stem_len] = '\0';
        if (stem_len == 3u) {
            if (memcmp(lower, "con", 3u) == 0 || memcmp(lower, "prn", 3u) == 0 ||
                memcmp(lower, "aux", 3u) == 0 || memcmp(lower, "nul", 3u) == 0) {
                return false;
            }
        } else {
            if ((memcmp(lower, "com", 3u) == 0 || memcmp(lower, "lpt", 3u) == 0) &&
                lower[3] >= '1' && lower[3] <= '9') {
                return false;
            }
        }
    }
    return true;
}

bool lnv_osu_sanitize_rel_path(const char *raw, char *out, size_t out_cap)
{
    size_t len, i, out_len = 0u;
    size_t seg_start = 0u;

    if (out != NULL && out_cap > 0u) out[0] = '\0';
    if (raw == NULL || out == NULL || out_cap < 2u) return false;

    len = strlen(raw);
    while (len > 0u && (raw[len - 1u] == ' ' || raw[len - 1u] == '\t' || raw[len - 1u] == '\r' || raw[len - 1u] == '\n')) {
        len--;
    }
    while (len > 0u && (*raw == ' ' || *raw == '\t')) {
        raw++;
        len--;
    }
    if (len >= 2u && raw[0] == '"' && raw[len - 1u] == '"') {
        raw++;
        len -= 2u;
    }
    if (len == 0u || len >= out_cap) return false;

    /* Reject absolute POSIX/UNC paths and Windows drive letters ("C:..."). */
    if (raw[0] == '/' || raw[0] == '\\') return false;
    if (len >= 2u && isalpha((unsigned char)raw[0]) && raw[1] == ':') return false;
    if (!lnv_utf8_validate(raw, len, NULL)) return false;

    for (i = 0u; i < len; ++i) {
        unsigned char ch = (unsigned char)raw[i];
        char norm;
        if (ch < 0x20u || ch == ':' || ch == '*' || ch == '?' || ch == '"' ||
            ch == '<' || ch == '>' || ch == '|') {
            out[0] = '\0';
            return false;
        }
        norm = (ch == '\\') ? '/' : (char)ch;
        if (norm == '/') {
            size_t seg_len = out_len - seg_start;
            if (!osu_segment_is_safe_(out + seg_start, seg_len)) {
                out[0] = '\0';
                return false;
            }
            out[out_len++] = '/';
            seg_start = out_len;
        } else {
            out[out_len++] = norm;
        }
    }
    /* Validate final path segment. */
    if (!osu_segment_is_safe_(out + seg_start, out_len - seg_start)) {
        out[0] = '\0';
        return false;
    }
    out[out_len] = '\0';
    return true;
}

static size_t osu_split_csv_(const char *line, size_t len, const char *toks[12], size_t tlens[12], size_t max_toks)
{
    size_t count = 0u;
    size_t pos = 0u;
    while (pos <= len && count < max_toks) {
        size_t start = pos;
        bool in_quote = false;
        while (pos < len) {
            if (line[pos] == '"') in_quote = !in_quote;
            else if (line[pos] == ',' && !in_quote) break;
            pos++;
        }
        toks[count] = line + start;
        tlens[count] = pos - start;
        count++;
        if (pos >= len) break;
        pos++;
    }
    return count;
}

static bool osu_eq_ci_(const char *s, size_t len, const char *lit)
{
    size_t i = 0u;
    while (i < len && lit[i] != '\0') {
        if (tolower((unsigned char)s[i]) != tolower((unsigned char)lit[i])) return false;
        i++;
    }
    return i == len && lit[i] == '\0';
}

/* ==== Storyboard Command Parser (shared between .osu [Events] and .osb) ====================== */

static void osu_push_sb_cmd_(LnvOsuBeatmap *bm, const LnvOsuSbCommand *cmd)
{
    if (bm->sb_command_count >= LNV_OSU_MAX_SB_COMMANDS) return;
    bm->sb_commands[bm->sb_command_count++] = *cmd;
    if (cmd->end_ms > bm->duration_ms) bm->duration_ms = cmd->end_ms;
}

static void osu_parse_event_line_(LnvOsuBeatmap *bm, const char *raw_line, size_t raw_len, bool *in_sprite)
{
    const char *line = raw_line;
    size_t len = raw_len;
    bool indented = (len > 0u && (line[0] == ' ' || line[0] == '_'));
    const char *toks[12];
    size_t tlens[12];
    size_t ntoks;

    osu_trim_span_(line, len, &line, &len);
    if (len == 0u) return;
    if (len >= 2u && line[0] == '/' && line[1] == '/') return;

    /* Strip leading '_' indentation used by osu! storyboard commands. */
    while (len > 0u && line[0] == '_') {
        indented = true;
        line++;
        len--;
    }
    osu_trim_span_(line, len, &line, &len);
    if (len == 0u) return;

    ntoks = osu_split_csv_(line, len, toks, tlens, 12u);
    if (ntoks == 0u) return;

    if (!indented) {
        const char *k;
        size_t kl;
        osu_trim_span_(toks[0], tlens[0], &k, &kl);

        if (osu_eq_ci_(k, kl, "Sprite") || osu_eq_ci_(k, kl, "Animation")) {
            *in_sprite = true;
            if (ntoks >= 4u) {
                const char *ps;
                size_t pl;
                char tmp[LNV_OSU_MAX_PATH];
                char clean[LNV_OSU_MAX_PATH];
                osu_unquote_span_(toks[3], tlens[3], &ps, &pl);
                if (pl < sizeof(tmp)) {
                    memcpy(tmp, ps, pl);
                    tmp[pl] = '\0';
                    if (!lnv_osu_sanitize_rel_path(tmp, clean, sizeof(clean))) {
                        bm->rejected_unsafe_path = true;
                    } else if (bm->bg_image_file[0] == '\0') {
                        snprintf(bm->bg_image_file, sizeof(bm->bg_image_file), "%s", clean);
                    }
                } else {
                    bm->rejected_unsafe_path = true;
                }
            }
            return;
        }
        *in_sprite = false;

        /* Background image: 0,0,"bg.jpg"[,x,y] */
        if (osu_eq_ci_(k, kl, "0") && ntoks >= 3u) {
            const char *ps;
            size_t pl;
            char tmp[LNV_OSU_MAX_PATH];
            char clean[LNV_OSU_MAX_PATH];
            osu_unquote_span_(toks[2], tlens[2], &ps, &pl);
            if (pl < sizeof(tmp)) {
                memcpy(tmp, ps, pl);
                tmp[pl] = '\0';
                if (lnv_osu_sanitize_rel_path(tmp, clean, sizeof(clean))) {
                    snprintf(bm->bg_image_file, sizeof(bm->bg_image_file), "%s", clean);
                } else if (pl > 0u) {
                    bm->rejected_unsafe_path = true;
                }
            } else {
                bm->rejected_unsafe_path = true;
            }
            return;
        }

        /* Background video: Video,<offset_ms>,"video.mp4" or 1,<offset_ms>,"video.mp4" */
        if ((osu_eq_ci_(k, kl, "Video") || osu_eq_ci_(k, kl, "1")) && ntoks >= 3u) {
            int64_t off_ms = 0;
            const char *ps;
            size_t pl;
            char tmp[LNV_OSU_MAX_PATH];
            char clean[LNV_OSU_MAX_PATH];
            (void)osu_parse_i64_strict_(toks[1], tlens[1], &off_ms);
            if (off_ms < -LNV_OSU_MAX_DURATION_MS) off_ms = -LNV_OSU_MAX_DURATION_MS;
            if (off_ms > LNV_OSU_MAX_DURATION_MS) off_ms = LNV_OSU_MAX_DURATION_MS;
            osu_unquote_span_(toks[2], tlens[2], &ps, &pl);
            if (pl < sizeof(tmp)) {
                memcpy(tmp, ps, pl);
                tmp[pl] = '\0';
                if (lnv_osu_sanitize_rel_path(tmp, clean, sizeof(clean))) {
                    snprintf(bm->bg_video_file, sizeof(bm->bg_video_file), "%s", clean);
                    bm->bg_video_offset_ms = off_ms;
                    bm->has_bg_video = true;
                } else if (pl > 0u) {
                    bm->rejected_unsafe_path = true;
                }
            } else {
                bm->rejected_unsafe_path = true;
            }
            return;
        }

        /* Break period: 2,<start_ms>,<end_ms> or Break,<start_ms>,<end_ms> */
        if ((osu_eq_ci_(k, kl, "2") || osu_eq_ci_(k, kl, "Break")) && ntoks >= 3u) {
            int64_t st = 0, en = 0;
            if (osu_parse_i64_strict_(toks[1], tlens[1], &st) &&
                osu_parse_i64_strict_(toks[2], tlens[2], &en)) {
                st = osu_clamp_ms_(st);
                en = osu_clamp_ms_(en);
                if (en < st) en = st;
                if (bm->break_count < LNV_OSU_MAX_BREAKS) {
                    bm->breaks[bm->break_count].start_ms = st;
                    bm->breaks[bm->break_count].end_ms = en;
                    bm->break_count++;
                }
                if (en > bm->duration_ms) bm->duration_ms = en;
            }
            return;
        }
        return;
    }

    /* Indented storyboard command: <cmd>,<easing>,<start_ms>,<end_ms>,<params...> */
    if (!*in_sprite || ntoks < 5u) return;
    {
        const char *cmd_s;
        size_t cmd_l;
        int64_t ease_i = 0, st_ms = 0, en_ms = 0;
        LnvOsuSbCommand sc;

        osu_trim_span_(toks[0], tlens[0], &cmd_s, &cmd_l);
        if (!osu_parse_i64_strict_(toks[1], tlens[1], &ease_i)) ease_i = 0;
        if (!osu_parse_i64_strict_(toks[2], tlens[2], &st_ms)) return;
        if (tlens[3] == 0u || !osu_parse_i64_strict_(toks[3], tlens[3], &en_ms)) {
            en_ms = st_ms;
        }
        st_ms = osu_clamp_ms_(st_ms);
        en_ms = osu_clamp_ms_(en_ms);
        if (en_ms < st_ms) en_ms = st_ms;

        memset(&sc, 0, sizeof(sc));
        sc.easing = (ease_i == 1) ? 1u : ((ease_i == 2) ? 2u : 0u);
        sc.start_ms = st_ms;
        sc.end_ms = en_ms;

        if (osu_eq_ci_(cmd_s, cmd_l, "F")) {
            double v0 = 1.0, v1 = 1.0;
            if (!osu_parse_f64_strict_(toks[4], tlens[4], &v0)) return;
            if (ntoks < 6u || !osu_parse_f64_strict_(toks[5], tlens[5], &v1)) v1 = v0;
            sc.prop_id = LNV_OSU_SB_PROP_OPACITY;
            sc.start_val[0] = osu_clamp_f_(v0, 0.0f, 1.0f);
            sc.end_val[0] = osu_clamp_f_(v1, 0.0f, 1.0f);
            osu_push_sb_cmd_(bm, &sc);
        } else if (osu_eq_ci_(cmd_s, cmd_l, "MX")) {
            double v0 = 320.0, v1 = 320.0;
            if (!osu_parse_f64_strict_(toks[4], tlens[4], &v0)) return;
            if (ntoks < 6u || !osu_parse_f64_strict_(toks[5], tlens[5], &v1)) v1 = v0;
            sc.prop_id = LNV_OSU_SB_PROP_POS_X;
            sc.start_val[0] = osu_clamp_f_(v0, -4096.0f, 4096.0f);
            sc.end_val[0] = osu_clamp_f_(v1, -4096.0f, 4096.0f);
            osu_push_sb_cmd_(bm, &sc);
        } else if (osu_eq_ci_(cmd_s, cmd_l, "MY")) {
            double v0 = 240.0, v1 = 240.0;
            if (!osu_parse_f64_strict_(toks[4], tlens[4], &v0)) return;
            if (ntoks < 6u || !osu_parse_f64_strict_(toks[5], tlens[5], &v1)) v1 = v0;
            sc.prop_id = LNV_OSU_SB_PROP_POS_Y;
            sc.start_val[0] = osu_clamp_f_(v0, -4096.0f, 4096.0f);
            sc.end_val[0] = osu_clamp_f_(v1, -4096.0f, 4096.0f);
            osu_push_sb_cmd_(bm, &sc);
        } else if (osu_eq_ci_(cmd_s, cmd_l, "M") && ntoks >= 6u) {
            double x0 = 320.0, y0 = 240.0, x1 = 320.0, y1 = 240.0;
            if (!osu_parse_f64_strict_(toks[4], tlens[4], &x0) ||
                !osu_parse_f64_strict_(toks[5], tlens[5], &y0)) return;
            if (ntoks < 8u || !osu_parse_f64_strict_(toks[6], tlens[6], &x1) ||
                !osu_parse_f64_strict_(toks[7], tlens[7], &y1)) {
                x1 = x0;
                y1 = y0;
            }
            sc.prop_id = LNV_OSU_SB_PROP_POS_X;
            sc.start_val[0] = osu_clamp_f_(x0, -4096.0f, 4096.0f);
            sc.end_val[0] = osu_clamp_f_(x1, -4096.0f, 4096.0f);
            osu_push_sb_cmd_(bm, &sc);
            sc.prop_id = LNV_OSU_SB_PROP_POS_Y;
            sc.start_val[0] = osu_clamp_f_(y0, -4096.0f, 4096.0f);
            sc.end_val[0] = osu_clamp_f_(y1, -4096.0f, 4096.0f);
            osu_push_sb_cmd_(bm, &sc);
        } else if (osu_eq_ci_(cmd_s, cmd_l, "S")) {
            double v0 = 1.0, v1 = 1.0;
            if (!osu_parse_f64_strict_(toks[4], tlens[4], &v0)) return;
            if (ntoks < 6u || !osu_parse_f64_strict_(toks[5], tlens[5], &v1)) v1 = v0;
            sc.prop_id = LNV_OSU_SB_PROP_SCALE;
            sc.start_val[0] = osu_clamp_f_(v0, 0.0f, 32.0f);
            sc.end_val[0] = osu_clamp_f_(v1, 0.0f, 32.0f);
            osu_push_sb_cmd_(bm, &sc);
        } else if (osu_eq_ci_(cmd_s, cmd_l, "R")) {
            double v0 = 0.0, v1 = 0.0;
            if (!osu_parse_f64_strict_(toks[4], tlens[4], &v0)) return;
            if (ntoks < 6u || !osu_parse_f64_strict_(toks[5], tlens[5], &v1)) v1 = v0;
            sc.prop_id = LNV_OSU_SB_PROP_ROTATION;
            sc.start_val[0] = osu_clamp_f_(v0, -1000.0f, 1000.0f);
            sc.end_val[0] = osu_clamp_f_(v1, -1000.0f, 1000.0f);
            osu_push_sb_cmd_(bm, &sc);
        } else if (osu_eq_ci_(cmd_s, cmd_l, "C") && ntoks >= 7u) {
            double r0 = 255.0, g0 = 255.0, b0 = 255.0;
            double r1 = 255.0, g1 = 255.0, b1 = 255.0;
            if (!osu_parse_f64_strict_(toks[4], tlens[4], &r0) ||
                !osu_parse_f64_strict_(toks[5], tlens[5], &g0) ||
                !osu_parse_f64_strict_(toks[6], tlens[6], &b0)) return;
            if (ntoks < 10u || !osu_parse_f64_strict_(toks[7], tlens[7], &r1) ||
                !osu_parse_f64_strict_(toks[8], tlens[8], &g1) ||
                !osu_parse_f64_strict_(toks[9], tlens[9], &b1)) {
                r1 = r0; g1 = g0; b1 = b0;
            }
            sc.prop_id = LNV_OSU_SB_PROP_COLOR;
            sc.start_val[0] = osu_clamp_f_(r0, 0.0f, 255.0f);
            sc.start_val[1] = osu_clamp_f_(g0, 0.0f, 255.0f);
            sc.start_val[2] = osu_clamp_f_(b0, 0.0f, 255.0f);
            sc.start_val[3] = 255.0f;
            sc.end_val[0] = osu_clamp_f_(r1, 0.0f, 255.0f);
            sc.end_val[1] = osu_clamp_f_(g1, 0.0f, 255.0f);
            sc.end_val[2] = osu_clamp_f_(b1, 0.0f, 255.0f);
            sc.end_val[3] = 255.0f;
            osu_push_sb_cmd_(bm, &sc);
        }
    }
}

/* ==== .osu Beatmap & .osb Parser ============================================================= */

typedef enum OsuSection_ {
    OSU_SEC_NONE = 0,
    OSU_SEC_GENERAL,
    OSU_SEC_METADATA,
    OSU_SEC_EVENTS,
    OSU_SEC_TIMING_POINTS,
    OSU_SEC_HIT_OBJECTS
} OsuSection_;

LnvResult lnv_osu_parse_beatmap_mem(const uint8_t *data, size_t size, LnvOsuBeatmap *out_bm)
{
    size_t pos = 0u;
    uint32_t lines = 0u;
    OsuSection_ sec = OSU_SEC_NONE;
    bool in_sprite = false;
    bool saw_header = false;
    bool got_bpm = false;

    if (out_bm == NULL) return LNV_ERR_INVALID_ARGUMENT;
    memset(out_bm, 0, sizeof(*out_bm));
    out_bm->bpm = 120.0;
    if (data == NULL || size == 0u) return LNV_ERR_INVALID_DATA;
    if (size > LNV_OSU_MAX_FILE_BYTES) return LNV_ERR_LIMIT_EXCEEDED;

    /* Skip optional UTF-8 BOM. */
    if (size >= 3u && data[0] == 0xEFu && data[1] == 0xBBu && data[2] == 0xBFu) {
        pos = 3u;
    }

    while (pos < size && lines < LNV_OSU_MAX_LINES) {
        size_t line_start = pos;
        size_t line_len;
        const char *raw_line;
        const char *trimmed;
        size_t tlen;

        while (pos < size && data[pos] != '\n') pos++;
        line_len = pos - line_start;
        if (pos < size && data[pos] == '\n') pos++;
        if (line_len > 0u && data[line_start + line_len - 1u] == '\r') line_len--;
        lines++;

        raw_line = (const char *)(data + line_start);
        osu_trim_span_(raw_line, line_len, &trimmed, &tlen);
        if (tlen == 0u) continue;
        if (tlen >= 2u && trimmed[0] == '/' && trimmed[1] == '/') continue;

        if (!saw_header) {
            static const char k_hdr[] = "osu file format v";
            if (tlen > sizeof(k_hdr) - 1u && memcmp(trimmed, k_hdr, sizeof(k_hdr) - 1u) == 0) {
                int64_t ver = 0;
                if (osu_parse_i64_strict_(trimmed + (sizeof(k_hdr) - 1u), tlen - (sizeof(k_hdr) - 1u), &ver) &&
                    ver >= 1 && ver <= 100) {
                    out_bm->format_version = (uint32_t)ver;
                    saw_header = true;
                    continue;
                }
            }
            return LNV_ERR_INVALID_DATA;
        }

        if (tlen >= 3u && trimmed[0] == '[' && trimmed[tlen - 1u] == ']') {
            const char *sname = trimmed + 1u;
            size_t slen = tlen - 2u;
            in_sprite = false;
            if (osu_eq_ci_(sname, slen, "General")) sec = OSU_SEC_GENERAL;
            else if (osu_eq_ci_(sname, slen, "Metadata")) sec = OSU_SEC_METADATA;
            else if (osu_eq_ci_(sname, slen, "Events")) sec = OSU_SEC_EVENTS;
            else if (osu_eq_ci_(sname, slen, "TimingPoints")) sec = OSU_SEC_TIMING_POINTS;
            else if (osu_eq_ci_(sname, slen, "HitObjects")) sec = OSU_SEC_HIT_OBJECTS;
            else sec = OSU_SEC_NONE;
            continue;
        }

        if (sec == OSU_SEC_GENERAL || sec == OSU_SEC_METADATA) {
            const char *colon = (const char *)memchr(trimmed, ':', tlen);
            const char *k, *v;
            size_t kl, vl;
            if (colon == NULL) continue;
            osu_trim_span_(trimmed, (size_t)(colon - trimmed), &k, &kl);
            osu_trim_span_(colon + 1, tlen - (size_t)(colon - trimmed) - 1u, &v, &vl);

            if (sec == OSU_SEC_GENERAL) {
                if (osu_eq_ci_(k, kl, "AudioFilename")) {
                    char tmp[LNV_OSU_MAX_PATH];
                    char clean[LNV_OSU_MAX_PATH];
                    if (vl < sizeof(tmp)) {
                        memcpy(tmp, v, vl);
                        tmp[vl] = '\0';
                        if (lnv_osu_sanitize_rel_path(tmp, clean, sizeof(clean))) {
                            snprintf(out_bm->audio_file, sizeof(out_bm->audio_file), "%s", clean);
                        } else if (vl > 0u) {
                            out_bm->rejected_unsafe_path = true;
                        }
                    } else {
                        out_bm->rejected_unsafe_path = true;
                    }
                } else if (osu_eq_ci_(k, kl, "AudioLeadIn")) {
                    int64_t iv = 0;
                    if (osu_parse_i64_strict_(v, vl, &iv)) {
                        if (iv < 0) iv = 0;
                        if (iv > 60000) iv = 60000;
                        out_bm->audio_lead_in_ms = (int32_t)iv;
                    }
                } else if (osu_eq_ci_(k, kl, "PreviewTime")) {
                    int64_t iv = -1;
                    if (osu_parse_i64_strict_(v, vl, &iv)) {
                        if (iv < -1) iv = -1;
                        if (iv > LNV_OSU_MAX_DURATION_MS) iv = LNV_OSU_MAX_DURATION_MS;
                        out_bm->preview_time_ms = (int32_t)iv;
                    }
                } else if (osu_eq_ci_(k, kl, "Mode")) {
                    int64_t iv = 0;
                    if (osu_parse_i64_strict_(v, vl, &iv) && iv >= 0 && iv <= 3) {
                        out_bm->mode = (uint32_t)iv;
                    }
                }
            } else {
                if (osu_eq_ci_(k, kl, "Title") && out_bm->title[0] == '\0') {
                    osu_copy_utf8_clean_(v, vl, out_bm->title, sizeof(out_bm->title));
                } else if (osu_eq_ci_(k, kl, "TitleUnicode") && vl > 0u) {
                    osu_copy_utf8_clean_(v, vl, out_bm->title, sizeof(out_bm->title));
                } else if (osu_eq_ci_(k, kl, "Artist") && out_bm->artist[0] == '\0') {
                    osu_copy_utf8_clean_(v, vl, out_bm->artist, sizeof(out_bm->artist));
                } else if (osu_eq_ci_(k, kl, "ArtistUnicode") && vl > 0u) {
                    osu_copy_utf8_clean_(v, vl, out_bm->artist, sizeof(out_bm->artist));
                } else if (osu_eq_ci_(k, kl, "Creator")) {
                    osu_copy_utf8_clean_(v, vl, out_bm->creator, sizeof(out_bm->creator));
                } else if (osu_eq_ci_(k, kl, "Version")) {
                    osu_copy_utf8_clean_(v, vl, out_bm->version, sizeof(out_bm->version));
                } else if (osu_eq_ci_(k, kl, "BeatmapID")) {
                    (void)osu_parse_i64_strict_(v, vl, &out_bm->beatmap_id);
                } else if (osu_eq_ci_(k, kl, "BeatmapSetID")) {
                    (void)osu_parse_i64_strict_(v, vl, &out_bm->beatmap_set_id);
                }
            }
        } else if (sec == OSU_SEC_EVENTS) {
            osu_parse_event_line_(out_bm, raw_line, line_len, &in_sprite);
        } else if (sec == OSU_SEC_TIMING_POINTS) {
            const char *toks[12];
            size_t tlens[12];
            size_t nt = osu_split_csv_(trimmed, tlen, toks, tlens, 12u);
            if (nt >= 2u) {
                double off = 0.0, beat_len = 0.0;
                if (osu_parse_f64_strict_(toks[0], tlens[0], &off) &&
                    osu_parse_f64_strict_(toks[1], tlens[1], &beat_len)) {
                    if (!got_bpm && beat_len > 0.001) {
                        double bpm = 60000.0 / beat_len;
                        if (isfinite(bpm)) {
                            if (bpm < 1.0) bpm = 1.0;
                            if (bpm > 10000.0) bpm = 10000.0;
                            out_bm->bpm = bpm;
                            got_bpm = true;
                        }
                    }
                    if (off >= 0.0 && off <= (double)LNV_OSU_MAX_DURATION_MS) {
                        int64_t oms = (int64_t)off;
                        if (oms > out_bm->duration_ms) out_bm->duration_ms = oms;
                    }
                }
            }
        } else if (sec == OSU_SEC_HIT_OBJECTS) {
            const char *toks[12];
            size_t tlens[12];
            size_t nt = osu_split_csv_(trimmed, tlen, toks, tlens, 12u);
            if (nt >= 3u) {
                int64_t t_ms = 0;
                if (osu_parse_i64_strict_(toks[2], tlens[2], &t_ms)) {
                    t_ms = osu_clamp_ms_(t_ms);
                    if (t_ms > out_bm->duration_ms) out_bm->duration_ms = t_ms;
                }
            }
        }
    }

    if (!saw_header) return LNV_ERR_INVALID_DATA;
    if (out_bm->title[0] == '\0') snprintf(out_bm->title, sizeof(out_bm->title), "Untitled Beatmap");
    if (out_bm->artist[0] == '\0') snprintf(out_bm->artist, sizeof(out_bm->artist), "Unknown Artist");
    return LNV_OK;
}

LnvResult lnv_osu_parse_osb_mem(const uint8_t *data, size_t size, LnvOsuBeatmap *bm)
{
    size_t pos = 0u;
    uint32_t lines = 0u;
    bool in_events = false;
    bool in_sprite = false;

    if (bm == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (data == NULL || size == 0u) return LNV_OK;
    if (size > LNV_OSU_MAX_FILE_BYTES) return LNV_ERR_LIMIT_EXCEEDED;

    if (size >= 3u && data[0] == 0xEFu && data[1] == 0xBBu && data[2] == 0xBFu) {
        pos = 3u;
    }

    while (pos < size && lines < LNV_OSU_MAX_LINES) {
        size_t line_start = pos;
        size_t line_len;
        const char *raw_line;
        const char *trimmed;
        size_t tlen;

        while (pos < size && data[pos] != '\n') pos++;
        line_len = pos - line_start;
        if (pos < size && data[pos] == '\n') pos++;
        if (line_len > 0u && data[line_start + line_len - 1u] == '\r') line_len--;
        lines++;

        raw_line = (const char *)(data + line_start);
        osu_trim_span_(raw_line, line_len, &trimmed, &tlen);
        if (tlen == 0u) continue;
        if (tlen >= 2u && trimmed[0] == '/' && trimmed[1] == '/') continue;

        if (tlen >= 3u && trimmed[0] == '[' && trimmed[tlen - 1u] == ']') {
            in_events = osu_eq_ci_(trimmed + 1u, tlen - 2u, "Events");
            in_sprite = false;
            continue;
        }
        if (in_events) {
            osu_parse_event_line_(bm, raw_line, line_len, &in_sprite);
        }
    }
    return LNV_OK;
}

/* ==== Read-Only Directory Scanner ============================================================ */

static bool osu_ends_with_ci_(const char *name, const char *ext)
{
    size_t nlen = strlen(name), elen = strlen(ext);
    if (nlen < elen) return false;
    return osu_eq_ci_(name + (nlen - elen), elen, ext);
}

static LnvResult osu_read_file_bounded_(const LnvAllocator *alloc, const char *path,
                                        uint8_t **out_buf, size_t *out_size)
{
    FILE *fp = fopen(path, "rb");
    long sz;
    uint8_t *buf;
    size_t got;
    *out_buf = NULL;
    *out_size = 0u;
    if (fp == NULL) return LNV_ERR_IO;
    if (fseek(fp, 0, SEEK_END) != 0) { fclose(fp); return LNV_ERR_IO; }
    sz = ftell(fp);
    if (sz < 0 || (uint64_t)sz > (uint64_t)LNV_OSU_MAX_FILE_BYTES) {
        fclose(fp);
        return (sz < 0) ? LNV_ERR_IO : LNV_ERR_LIMIT_EXCEEDED;
    }
    if (fseek(fp, 0, SEEK_SET) != 0) { fclose(fp); return LNV_ERR_IO; }
    if (sz == 0) { fclose(fp); return LNV_OK; }
    buf = (uint8_t *)lnv_alloc(alloc, (size_t)sz, 8u);
    if (buf == NULL) { fclose(fp); return LNV_ERR_OUT_OF_MEMORY; }
    got = fread(buf, 1u, (size_t)sz, fp);
    fclose(fp);
    if (got != (size_t)sz) {
        lnv_free(alloc, buf, (size_t)sz, 8u);
        return LNV_ERR_IO;
    }
    *out_buf = buf;
    *out_size = (size_t)sz;
    return LNV_OK;
}

static void osu_scan_set_dir_(const LnvAllocator *alloc, const char *dir_path,
                              LnvOsuImportedEntry *out_entries, uint32_t max_entries,
                              uint32_t *io_count, uint32_t depth)
{
    uint32_t start_idx = *io_count;
    char osb_path[512];
    osb_path[0] = '\0';

#if defined(_WIN32)
    {
        char pattern[512];
        WIN32_FIND_DATAA fd;
        HANDLE h;
        snprintf(pattern, sizeof(pattern), "%s\\*", dir_path);
        h = FindFirstFileA(pattern, &fd);
        if (h == INVALID_HANDLE_VALUE) return;
        do {
            const char *name = fd.cFileName;
            char child[512];
            int n;
            if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0) continue;
            if ((fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0u) continue;
            n = snprintf(child, sizeof(child), "%s/%s", dir_path, name);
            if (n < 0 || (size_t)n >= sizeof(child)) continue;
            if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0u) {
                if (depth < 1u && *io_count < max_entries) {
                    osu_scan_set_dir_(alloc, child, out_entries, max_entries, io_count, depth + 1u);
                }
            } else if (osu_ends_with_ci_(name, ".osu") && *io_count < max_entries) {
                uint8_t *buf = NULL;
                size_t sz = 0u;
                if (osu_read_file_bounded_(alloc, child, &buf, &sz) == LNV_OK && buf != NULL) {
                    LnvOsuImportedEntry *ent = &out_entries[*io_count];
                    memset(ent, 0, sizeof(*ent));
                    if (lnv_osu_parse_beatmap_mem(buf, sz, &ent->beatmap) == LNV_OK) {
                        if (snprintf(ent->source_dir, sizeof(ent->source_dir), "%s", dir_path) >= 0 &&
                            snprintf(ent->osu_filename, sizeof(ent->osu_filename), "%s", name) >= 0) {
                            (*io_count)++;
                        }
                    }
                    lnv_free(alloc, buf, sz, 8u);
                }
            } else if (osu_ends_with_ci_(name, ".osb") && osb_path[0] == '\0') {
                if (snprintf(osb_path, sizeof(osb_path), "%s", child) < 0) osb_path[0] = '\0';
            }
        } while (FindNextFileA(h, &fd));
        FindClose(h);
    }
#else
    {
        DIR *dp = opendir(dir_path);
        struct dirent *de;
        if (dp == NULL) return;
        while ((de = readdir(dp)) != NULL) {
            const char *name = de->d_name;
            char child[512];
            struct stat st;
            int n;
            if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0) continue;
            n = snprintf(child, sizeof(child), "%s/%s", dir_path, name);
            if (n < 0 || (size_t)n >= sizeof(child)) continue;
            if (lstat(child, &st) != 0 || S_ISLNK(st.st_mode)) continue;
            if (S_ISDIR(st.st_mode)) {
                if (depth < 1u && *io_count < max_entries) {
                    osu_scan_set_dir_(alloc, child, out_entries, max_entries, io_count, depth + 1u);
                }
            } else if (S_ISREG(st.st_mode)) {
                if (osu_ends_with_ci_(name, ".osu") && *io_count < max_entries) {
                    uint8_t *buf = NULL;
                    size_t sz = 0u;
                    if (osu_read_file_bounded_(alloc, child, &buf, &sz) == LNV_OK && buf != NULL) {
                        LnvOsuImportedEntry *ent = &out_entries[*io_count];
                        memset(ent, 0, sizeof(*ent));
                        if (lnv_osu_parse_beatmap_mem(buf, sz, &ent->beatmap) == LNV_OK) {
                            if (snprintf(ent->source_dir, sizeof(ent->source_dir), "%s", dir_path) >= 0 &&
                                snprintf(ent->osu_filename, sizeof(ent->osu_filename), "%s", name) >= 0) {
                                (*io_count)++;
                            }
                        }
                        lnv_free(alloc, buf, sz, 8u);
                    }
                } else if (osu_ends_with_ci_(name, ".osb") && osb_path[0] == '\0') {
                    if (snprintf(osb_path, sizeof(osb_path), "%s", child) < 0) osb_path[0] = '\0';
                }
            }
        }
        closedir(dp);
    }
#endif

    /* Merge sibling .osb storyboard commands into beatmaps found in this folder. */
    if (osb_path[0] != '\0' && *io_count > start_idx) {
        uint8_t *buf = NULL;
        size_t sz = 0u;
        if (osu_read_file_bounded_(alloc, osb_path, &buf, &sz) == LNV_OK && buf != NULL) {
            uint32_t i;
            for (i = start_idx; i < *io_count; ++i) {
                (void)lnv_osu_parse_osb_mem(buf, sz, &out_entries[i].beatmap);
            }
            lnv_free(alloc, buf, sz, 8u);
        }
    }
}

LnvResult lnv_osu_import_dir(LnvContext *ctx, const char *songs_dir,
                             LnvOsuImportedEntry *out_entries, uint32_t max_entries,
                             uint32_t *out_count)
{
    const LnvAllocator *alloc;
    uint32_t count = 0u;
    if (ctx == NULL || songs_dir == NULL || out_count == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (max_entries > 0u && out_entries == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (max_entries > LNV_OSU_MAX_DIR_ENTRIES) max_entries = LNV_OSU_MAX_DIR_ENTRIES;
    *out_count = 0u;

    alloc = lnv_context_allocator(ctx);
    osu_scan_set_dir_(alloc, songs_dir, out_entries, max_entries, &count, 0u);
    *out_count = count;
    return LNV_OK;
}

/* ==== Compile Parsed osu! Storyboard -> LnvStoryboard (T4-ANIM-02) =========================== */

static LnvEasing osu_easing_(uint32_t e)
{
    if (e == 1u) return lnv_easing_preset(LNV_EASE_EASE_OUT);
    if (e == 2u) return lnv_easing_preset(LNV_EASE_EASE_IN);
    return lnv_easing_preset(LNV_EASE_LINEAR);
}

LnvResult lnv_osu_build_storyboard(LnvContext *ctx, const LnvOsuBeatmap *bm,
                                   LnvStoryboard **out_sb)
{
    LnvStoryboardBuilder *b = NULL;
    LnvResult r;
    uint32_t i;
    uint32_t added_tracks = 0u;

    if (ctx == NULL || bm == NULL || out_sb == NULL) return LNV_ERR_INVALID_ARGUMENT;
    *out_sb = NULL;

    r = lnv_storyboard_builder_create(ctx, NULL, &b);
    if (r != LNV_OK) return r;

    /* Add intro marker at t=0, optional video start marker, and break markers. */
    {
        LnvTimelineMarkerDesc md;
        memset(&md, 0, sizeof(md));
        md.size = (uint32_t)sizeof(md);
        md.parent_group = LNV_TIMELINE_GROUP_ROOT;
        md.time_ns = 0;
        md.marker_id = 1u;
        md.name = "intro";
        r = lnv_storyboard_builder_add_marker(b, &md, NULL);
        if (r != LNV_OK) { lnv_storyboard_builder_destroy(b); return r; }

        if (bm->has_bg_video && bm->bg_video_offset_ms >= 0) {
            md.time_ns = bm->bg_video_offset_ms * LNV_NS_PER_MS;
            md.marker_id = 2u;
            md.name = "video_start";
            r = lnv_storyboard_builder_add_marker(b, &md, NULL);
            if (r != LNV_OK) { lnv_storyboard_builder_destroy(b); return r; }
        }

        for (i = 0u; i < bm->break_count && i < 32u; ++i) {
            md.time_ns = bm->breaks[i].start_ms * LNV_NS_PER_MS;
            md.marker_id = 100u + i;
            md.name = "break";
            md.payload = (uint64_t)bm->breaks[i].end_ms;
            r = lnv_storyboard_builder_add_marker(b, &md, NULL);
            if (r != LNV_OK) { lnv_storyboard_builder_destroy(b); return r; }
        }
    }

    for (i = 0u; i < bm->sb_command_count && added_tracks < 256u; ++i) {
        const LnvOsuSbCommand *c = &bm->sb_commands[i];
        LnvTimelineTrackDesc td;
        memset(&td, 0, sizeof(td));
        td.size = (uint32_t)sizeof(td);
        td.parent_group = LNV_TIMELINE_GROUP_ROOT;
        td.target_slot = 0u;
        td.prop_id = c->prop_id;
        td.offset_ns = c->start_ms * LNV_NS_PER_MS;
        td.duration_ns = (c->end_ms - c->start_ms) * LNV_NS_PER_MS;
        td.easing = osu_easing_(c->easing);
        td.fill_mode = LNV_ANIM_FILL_FORWARDS;
        td.speed = 1.0f;
        td.color_space = LNV_ANIM_COLOR_SRGB;

        if (c->prop_id == LNV_OSU_SB_PROP_COLOR) {
            LnvColor8 c0 = lnv_color8((uint8_t)c->start_val[0], (uint8_t)c->start_val[1],
                                      (uint8_t)c->start_val[2], 255u);
            LnvColor8 c1 = lnv_color8((uint8_t)c->end_val[0], (uint8_t)c->end_val[1],
                                      (uint8_t)c->end_val[2], 255u);
            td.from = lnv_anim_value_color8(c0);
            td.to = lnv_anim_value_color8(c1);
        } else {
            td.from = lnv_anim_value_f32(c->start_val[0]);
            td.to = lnv_anim_value_f32(c->end_val[0]);
        }

        r = lnv_storyboard_builder_add_track(b, &td, NULL);
        if (r != LNV_OK) {
            lnv_storyboard_builder_destroy(b);
            return r;
        }
        added_tracks++;
    }

    /* Default ambient fade-in track if the beatmap had no explicit storyboard commands. */
    if (added_tracks == 0u) {
        LnvTimelineTrackDesc td;
        memset(&td, 0, sizeof(td));
        td.size = (uint32_t)sizeof(td);
        td.parent_group = LNV_TIMELINE_GROUP_ROOT;
        td.target_slot = 0u;
        td.prop_id = LNV_OSU_SB_PROP_OPACITY;
        td.offset_ns = 0;
        td.duration_ns = 500 * LNV_NS_PER_MS;
        td.easing = lnv_easing_preset(LNV_EASE_EASE_OUT);
        td.fill_mode = LNV_ANIM_FILL_FORWARDS;
        td.speed = 1.0f;
        td.from = lnv_anim_value_f32(0.0f);
        td.to = lnv_anim_value_f32(1.0f);
        r = lnv_storyboard_builder_add_track(b, &td, NULL);
        if (r != LNV_OK) {
            lnv_storyboard_builder_destroy(b);
            return r;
        }
    }

    r = lnv_storyboard_builder_build(b, out_sb);
    lnv_storyboard_builder_destroy(b);
    return r;
}
