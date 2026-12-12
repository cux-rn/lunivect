/*
 * Lunivect Media - Untrusted SRT & WebVTT subtitle parser and zero-allocation query index
 * (T4-MED-03, ADR-0017 OQ-2, RFC-0019 §4).
 * SPDX-License-Identifier: MIT
 *
 * Strictly bounded against untrusted/fuzzed inputs:
 *   - File size > LNV_MEDIA_MAX_SUBTITLE_FILE_BYTES (4 MiB) -> LNV_ERR_LIMIT_EXCEEDED
 *   - Cue UTF-8 text > LNV_MEDIA_MAX_SUBTITLE_CUE_BYTES (4 KiB) -> UTF-8 boundary truncate + flag
 *   - Total cues > LNV_MEDIA_MAX_SUBTITLE_CUES (65,536) -> stop adding + flag
 *   - Spans per cue > LNV_MEDIA_MAX_SUBTITLE_SPANS_PER_CUE (64) -> stop adding + flag
 *   - Tag nesting > LNV_MEDIA_MAX_SUBTITLE_TAG_DEPTH (16) -> ignore excess push + flag
 *   - Zero dependency on Lunivect::Text or Lunivect::UI.
 */
#include "media_internal.h"
#include "lunivect/core/overflow.h"

#include <limits.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

/* ==== Internal Immutable Track Representation ================================================ */

typedef struct LnvSubCueRec_ {
    int64_t               start_ns;
    int64_t               end_ns;
    uint32_t              utf8_offset;
    uint32_t              utf8_size;
    uint32_t              span_offset;
    uint32_t              span_count;
    LnvMediaSubtitleAlign align;
    float                 line_percent;
    uint32_t              orig_order;
} LnvSubCueRec_;

struct LnvMediaSubtitleTrack {
    const LnvAllocator        *alloc;
    LnvMediaSubtitleFormat     format;
    int64_t                    duration_ns;
    bool                       truncated;
    LnvMediaSubtitleTruncFlags truncated_flags;

    LnvSubCueRec_             *cues;
    int64_t                   *prefix_max_end_ns;
    uint32_t                   cue_count;
    uint32_t                   cue_cap;

    char                      *text_pool;
    size_t                     text_len;
    size_t                     text_cap;

    LnvMediaSubtitleSpan      *span_pool;
    uint32_t                   span_count;
    uint32_t                   span_cap;
};

/* ==== ASCII & UTF-8 Sanitization Helpers ===================================================== */

static bool sub_is_ws_(char c)
{
    return c == ' ' || c == '\t';
}

static bool sub_is_digit_(char c)
{
    return c >= '0' && c <= '9';
}

static bool sub_is_alpha_(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

static char sub_ascii_lower_(char c)
{
    return (c >= 'A' && c <= 'Z') ? (char)(c + ('a' - 'A')) : c;
}

static bool sub_ci_eq_(const char *a, size_t alen, const char *lit)
{
    size_t i;
    size_t llen = strlen(lit);
    if (alen != llen) return false;
    for (i = 0u; i < llen; ++i) {
        if (sub_ascii_lower_(a[i]) != lit[i]) return false;
    }
    return true;
}

static int sub_hex_val_(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
    if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
    return -1;
}

static bool sub_parse_named_color_(const char *s, size_t n, LnvColor8 *out)
{
    if (sub_ci_eq_(s, n, "white"))   { *out = lnv_color8(255u, 255u, 255u, 255u); return true; }
    if (sub_ci_eq_(s, n, "lime"))    { *out = lnv_color8(0u, 255u, 0u, 255u); return true; }
    if (sub_ci_eq_(s, n, "cyan"))    { *out = lnv_color8(0u, 255u, 255u, 255u); return true; }
    if (sub_ci_eq_(s, n, "red"))     { *out = lnv_color8(255u, 0u, 0u, 255u); return true; }
    if (sub_ci_eq_(s, n, "yellow"))  { *out = lnv_color8(255u, 255u, 0u, 255u); return true; }
    if (sub_ci_eq_(s, n, "magenta")) { *out = lnv_color8(255u, 0u, 255u, 255u); return true; }
    if (sub_ci_eq_(s, n, "blue"))    { *out = lnv_color8(0u, 0u, 255u, 255u); return true; }
    if (sub_ci_eq_(s, n, "black"))   { *out = lnv_color8(0u, 0u, 0u, 255u); return true; }
    return false;
}

static bool sub_parse_color_value_(const char *s, size_t n, LnvColor8 *out)
{
    while (n > 0u && sub_is_ws_(s[0])) { s++; n--; }
    while (n > 0u && sub_is_ws_(s[n - 1u])) { n--; }
    if (n == 7u && s[0] == '#') {
        int r1 = sub_hex_val_(s[1]), r0 = sub_hex_val_(s[2]);
        int g1 = sub_hex_val_(s[3]), g0 = sub_hex_val_(s[4]);
        int b1 = sub_hex_val_(s[5]), b0 = sub_hex_val_(s[6]);
        if (r1 >= 0 && r0 >= 0 && g1 >= 0 && g0 >= 0 && b1 >= 0 && b0 >= 0) {
            *out = lnv_color8((uint8_t)((r1 << 4) | r0), (uint8_t)((g1 << 4) | g0),
                              (uint8_t)((b1 << 4) | b0), 255u);
            return true;
        }
        return false;
    }
    return sub_parse_named_color_(s, n, out);
}

/* Validate UTF-8 sequence starting at p[0..rem-1]; returns valid byte length (1..4) or 0 if invalid. */
static size_t sub_valid_utf8_len_(const uint8_t *p, size_t rem)
{
    uint8_t b0;
    if (rem == 0u) return 0u;
    b0 = p[0];
    if (b0 < 0x80u) return 1u;
    if ((b0 & 0xE0u) == 0xC0u) {
        if (rem < 2u) return 0u;
        if ((p[1] & 0xC0u) != 0x80u) return 0u;
        if (b0 < 0xC2u) return 0u; /* overlong */
        return 2u;
    }
    if ((b0 & 0xF0u) == 0xE0u) {
        uint32_t cp;
        if (rem < 3u) return 0u;
        if ((p[1] & 0xC0u) != 0x80u || (p[2] & 0xC0u) != 0x80u) return 0u;
        cp = ((uint32_t)(b0 & 0x0Fu) << 12) | ((uint32_t)(p[1] & 0x3Fu) << 6) | (uint32_t)(p[2] & 0x3Fu);
        if (cp < 0x800u || (cp >= 0xD800u && cp <= 0xDFFFu)) return 0u; /* overlong or surrogate */
        return 3u;
    }
    if ((b0 & 0xF8u) == 0xF0u) {
        uint32_t cp;
        if (rem < 4u) return 0u;
        if ((p[1] & 0xC0u) != 0x80u || (p[2] & 0xC0u) != 0x80u || (p[3] & 0xC0u) != 0x80u) return 0u;
        cp = ((uint32_t)(b0 & 0x07u) << 18) | ((uint32_t)(p[1] & 0x3Fu) << 12) |
             ((uint32_t)(p[2] & 0x3Fu) << 6) | (uint32_t)(p[3] & 0x3Fu);
        if (cp < 0x10000u || cp > 0x10FFFFu) return 0u;
        return 4u;
    }
    return 0u;
}

/* Strip UTF-8 BOM, normalize CRLF/CR to LF, replace invalid UTF-8 bytes with U+FFFD,
 * and replace embedded NUL bytes with U+FFFD so output is valid NUL-terminated UTF-8. */
static LnvResult sub_sanitize_input_(const LnvAllocator *alloc, const uint8_t *raw, size_t raw_size,
                                     char **out_buf, size_t *out_len, size_t *out_cap)
{
    size_t start = 0u;
    size_t i;
    size_t need = 0u;
    char *dst;
    size_t w = 0u;

    if (raw_size >= 3u && raw[0] == 0xEFu && raw[1] == 0xBBu && raw[2] == 0xBFu) {
        start = 3u;
    }

    /* Pass 1: exact output byte count. */
    i = start;
    while (i < raw_size) {
        uint8_t b = raw[i];
        if (b == '\r') {
            need += 1u;
            i += (i + 1u < raw_size && raw[i + 1u] == '\n') ? 2u : 1u;
        } else if (b == 0u) {
            need += 3u; /* U+FFFD */
            i += 1u;
        } else if (b < 0x80u) {
            need += 1u;
            i += 1u;
        } else {
            size_t cl = sub_valid_utf8_len_(raw + i, raw_size - i);
            if (cl > 0u) {
                need += cl;
                i += cl;
            } else {
                need += 3u; /* U+FFFD */
                i += 1u;
            }
        }
    }

    if (need > SIZE_MAX - 1u) return LNV_ERR_OUT_OF_MEMORY;
    dst = (char *)lnv_alloc(alloc, need + 1u, 1u);
    if (dst == NULL) return LNV_ERR_OUT_OF_MEMORY;

    /* Pass 2: materialize normalized UTF-8. */
    i = start;
    while (i < raw_size) {
        uint8_t b = raw[i];
        if (b == '\r') {
            dst[w++] = '\n';
            i += (i + 1u < raw_size && raw[i + 1u] == '\n') ? 2u : 1u;
        } else if (b == 0u) {
            memcpy(dst + w, "\xEF\xBF\xBD", 3u);
            w += 3u;
            i += 1u;
        } else if (b < 0x80u) {
            dst[w++] = (char)b;
            i += 1u;
        } else {
            size_t cl = sub_valid_utf8_len_(raw + i, raw_size - i);
            if (cl > 0u) {
                memcpy(dst + w, raw + i, cl);
                w += cl;
                i += cl;
            } else {
                memcpy(dst + w, "\xEF\xBF\xBD", 3u);
                w += 3u;
                i += 1u;
            }
        }
    }
    dst[w] = '\0';
    *out_buf = dst;
    *out_len = w;
    *out_cap = need + 1u;
    return LNV_OK;
}

/* ==== Timestamp & Cue Settings Parsing ======================================================= */

/* Parse HH:MM:SS.mmm (or MM:SS.mmm when allow_short_mmss is true); accepts '.' or ','. */
static bool sub_parse_timestamp_(const char *s, size_t len, size_t *io_pos, bool allow_short_mmss, int64_t *out_ns)
{
    size_t p = *io_pos;
    uint64_t parts[3] = {0u, 0u, 0u};
    uint32_t part_cnt = 0u;
    uint64_t hours = 0u, mins = 0u, secs = 0u, ms = 0u;
    uint64_t total_ms;

    while (p < len && sub_is_ws_(s[p])) p++;
    if (p >= len || !sub_is_digit_(s[p])) return false;

    for (part_cnt = 0u; part_cnt < 3u; ++part_cnt) {
        uint64_t v = 0u;
        uint32_t digits = 0u;
        while (p < len && sub_is_digit_(s[p])) {
            if (digits < 6u) {
                v = v * 10ULL + (uint64_t)(s[p] - '0');
            }
            digits++;
            p++;
        }
        if (digits == 0u || digits > 6u) return false;
        parts[part_cnt] = v;
        if (p < len && s[p] == ':') {
            p++;
            continue;
        }
        part_cnt++;
        break;
    }

    if (part_cnt == 3u) {
        hours = parts[0];
        mins = parts[1];
        secs = parts[2];
    } else if (part_cnt == 2u && allow_short_mmss) {
        hours = 0u;
        mins = parts[0];
        secs = parts[1];
    } else {
        return false;
    }

    if (hours > 99999ULL || mins >= 60ULL || secs >= 60ULL) return false;

    if (p < len && (s[p] == '.' || s[p] == ',')) {
        uint32_t fdigits = 0u;
        uint64_t mult = 100ULL;
        p++;
        while (p < len && sub_is_digit_(s[p])) {
            if (mult > 0ULL) {
                ms += (uint64_t)(s[p] - '0') * mult;
                mult /= 10ULL;
            }
            fdigits++;
            p++;
        }
        if (fdigits == 0u) return false;
    }

    total_ms = ((hours * 3600ULL) + (mins * 60ULL) + secs) * 1000ULL + ms;
    if (total_ms > (uint64_t)(INT64_MAX / 1000000LL)) return false;
    *out_ns = (int64_t)(total_ms * 1000000ULL);
    *io_pos = p;
    return true;
}

static bool sub_parse_timing_line_(const char *line, size_t len, bool is_vtt,
                                   int64_t *out_start_ns, int64_t *out_end_ns,
                                   LnvMediaSubtitleAlign *out_align, float *out_line_pct)
{
    size_t p = 0u;
    int64_t t0 = 0, t1 = 0;

    if (!sub_parse_timestamp_(line, len, &p, is_vtt, &t0)) return false;
    while (p < len && sub_is_ws_(line[p])) p++;
    if (p + 3u > len || line[p] != '-' || line[p + 1u] != '-' || line[p + 2u] != '>') return false;
    p += 3u;
    if (!sub_parse_timestamp_(line, len, &p, is_vtt, &t1)) return false;
    if (t1 <= t0) return false;

    *out_start_ns = t0;
    *out_end_ns = t1;
    *out_align = LNV_MEDIA_SUB_ALIGN_CENTER;
    *out_line_pct = -1.0f;

    /* Parse optional WebVTT cue settings after end timestamp (align:, line:). */
    if (is_vtt) {
        while (p < len) {
            size_t tok_s, tok_e, colon;
            while (p < len && sub_is_ws_(line[p])) p++;
            if (p >= len) break;
            tok_s = p;
            while (p < len && !sub_is_ws_(line[p])) p++;
            tok_e = p;
            colon = tok_s;
            while (colon < tok_e && line[colon] != ':') colon++;
            if (colon >= tok_e || colon + 1u >= tok_e) continue;
            {
                const char *k = line + tok_s;
                size_t klen = colon - tok_s;
                const char *v = line + colon + 1u;
                size_t vlen = tok_e - (colon + 1u);
                if (sub_ci_eq_(k, klen, "align")) {
                    if (sub_ci_eq_(v, vlen, "start") || sub_ci_eq_(v, vlen, "left")) {
                        *out_align = LNV_MEDIA_SUB_ALIGN_START;
                    } else if (sub_ci_eq_(v, vlen, "end") || sub_ci_eq_(v, vlen, "right")) {
                        *out_align = LNV_MEDIA_SUB_ALIGN_END;
                    } else if (sub_ci_eq_(v, vlen, "center") || sub_ci_eq_(v, vlen, "middle")) {
                        *out_align = LNV_MEDIA_SUB_ALIGN_CENTER;
                    }
                } else if (sub_ci_eq_(k, klen, "line") && vlen >= 2u && v[vlen - 1u] == '%') {
                    /* Parse non-negative percentage [0.0, 100.0] (optionally followed by ",start" etc. ignored). */
                    double val = 0.0;
                    double frac = 0.0;
                    double div = 10.0;
                    bool seen_dot = false;
                    bool ok = true;
                    uint32_t digits = 0u;
                    size_t j;
                    for (j = 0u; j + 1u < vlen; ++j) {
                        if (sub_is_digit_(v[j])) {
                            if (!seen_dot) {
                                if (val < 1000.0) val = val * 10.0 + (double)(v[j] - '0');
                            } else if (div <= 10000.0) {
                                frac += (double)(v[j] - '0') / div;
                                div *= 10.0;
                            }
                            digits++;
                        } else if (v[j] == '.' && !seen_dot) {
                            seen_dot = true;
                        } else {
                            ok = false;
                            break;
                        }
                    }
                    if (ok && digits > 0u) {
                        double pct = val + frac;
                        if (pct < 0.0) pct = 0.0;
                        if (pct > 100.0) pct = 100.0;
                        *out_line_pct = (float)pct;
                    }
                }
            }
        }
    }
    return true;
}

/* ==== Allowlisted Inline Tag & Entity Parser ================================================= */

typedef uint8_t LnvSubTagKind_;
#define LNV_SUB_TAG_BOLD      1u
#define LNV_SUB_TAG_ITALIC    2u
#define LNV_SUB_TAG_UNDERLINE 3u
#define LNV_SUB_TAG_FONT      4u
#define LNV_SUB_TAG_CLASS     5u

typedef struct LnvSubStyleFrame_ {
    LnvSubTagKind_ kind;
    bool           has_color;
    LnvColor8      color;
} LnvSubStyleFrame_;

typedef struct LnvSubCueBuilder_ {
    char                      text[LNV_MEDIA_MAX_SUBTITLE_CUE_BYTES + 1u];
    uint32_t                  text_len;
    LnvMediaSubtitleSpan      spans[LNV_MEDIA_MAX_SUBTITLE_SPANS_PER_CUE];
    uint32_t                  span_count;
    LnvSubStyleFrame_         stack[LNV_MEDIA_MAX_SUBTITLE_TAG_DEPTH];
    uint32_t                  depth;
    LnvMediaSubtitleTruncFlags trunc_flags;
} LnvSubCueBuilder_;

static void sub_cb_active_style_(const LnvSubCueBuilder_ *cb, LnvMediaSubtitleStyleFlags *out_flags,
                                 LnvColor8 *out_color)
{
    LnvMediaSubtitleStyleFlags f = 0u;
    LnvColor8 c = lnv_color8(255u, 255u, 255u, 255u);
    uint32_t i;
    for (i = 0u; i < cb->depth; ++i) {
        switch (cb->stack[i].kind) {
        case LNV_SUB_TAG_BOLD:      f |= LNV_MEDIA_SUB_STYLE_BOLD; break;
        case LNV_SUB_TAG_ITALIC:    f |= LNV_MEDIA_SUB_STYLE_ITALIC; break;
        case LNV_SUB_TAG_UNDERLINE: f |= LNV_MEDIA_SUB_STYLE_UNDERLINE; break;
        case LNV_SUB_TAG_FONT:
        case LNV_SUB_TAG_CLASS:
            if (cb->stack[i].has_color) {
                f |= LNV_MEDIA_SUB_STYLE_COLOR;
                c = cb->stack[i].color;
            }
            break;
        default: break;
        }
    }
    *out_flags = f;
    *out_color = c;
}

static void sub_cb_push_tag_(LnvSubCueBuilder_ *cb, LnvSubTagKind_ kind, bool has_color, LnvColor8 color)
{
    if (cb->depth >= LNV_MEDIA_MAX_SUBTITLE_TAG_DEPTH) {
        cb->trunc_flags |= LNV_MEDIA_SUB_TRUNC_TAG_DEPTH;
        return;
    }
    cb->stack[cb->depth].kind = kind;
    cb->stack[cb->depth].has_color = has_color;
    cb->stack[cb->depth].color = color;
    cb->depth++;
}

static void sub_cb_pop_tag_(LnvSubCueBuilder_ *cb, LnvSubTagKind_ kind)
{
    uint32_t i;
    for (i = cb->depth; i > 0u; --i) {
        if (cb->stack[i - 1u].kind == kind) {
            /* Remove matching frame, preserving outer frames in order. */
            uint32_t j;
            for (j = i - 1u; j + 1u < cb->depth; ++j) {
                cb->stack[j] = cb->stack[j + 1u];
            }
            cb->depth--;
            return;
        }
    }
}

/* Append a valid UTF-8 codepoint (1..4 bytes) to the cue text, respecting 4 KiB codepoint boundary. */
static void sub_cb_emit_cp_(LnvSubCueBuilder_ *cb, const char *bytes, uint32_t n)
{
    LnvMediaSubtitleStyleFlags flags = 0u;
    LnvColor8 color = lnv_color8(255u, 255u, 255u, 255u);
    uint32_t start_off;

    if (n == 0u) return;
    if (cb->text_len + n > LNV_MEDIA_MAX_SUBTITLE_CUE_BYTES) {
        cb->trunc_flags |= LNV_MEDIA_SUB_TRUNC_CUE_BYTES;
        return;
    }
    start_off = cb->text_len;
    memcpy(cb->text + cb->text_len, bytes, n);
    cb->text_len += n;

    sub_cb_active_style_(cb, &flags, &color);
    if (flags != 0u) {
        if (cb->span_count > 0u) {
            LnvMediaSubtitleSpan *last = &cb->spans[cb->span_count - 1u];
            bool same_color = ((flags & LNV_MEDIA_SUB_STYLE_COLOR) == 0u) ||
                              (last->color.r == color.r && last->color.g == color.g &&
                               last->color.b == color.b && last->color.a == color.a);
            if (last->byte_offset + last->byte_len == start_off && last->flags == flags && same_color) {
                last->byte_len += n;
                return;
            }
        }
        if (cb->span_count < LNV_MEDIA_MAX_SUBTITLE_SPANS_PER_CUE) {
            LnvMediaSubtitleSpan *sp = &cb->spans[cb->span_count++];
            sp->byte_offset = start_off;
            sp->byte_len = n;
            sp->flags = flags;
            sp->color = color;
        } else {
            cb->trunc_flags |= LNV_MEDIA_SUB_TRUNC_SPAN_COUNT;
        }
    }
}

static void sub_cb_handle_font_open_(LnvSubCueBuilder_ *cb, const char *attrs, size_t len)
{
    size_t p = 0u;
    bool has_color = false;
    LnvColor8 color = lnv_color8(255u, 255u, 255u, 255u);

    while (p < len) {
        size_t ks, ke, vs, ve;
        while (p < len && (sub_is_ws_(attrs[p]) || attrs[p] == '\n')) p++;
        if (p >= len) break;
        ks = p;
        while (p < len && attrs[p] != '=' && !sub_is_ws_(attrs[p]) && attrs[p] != '\n') p++;
        ke = p;
        while (p < len && sub_is_ws_(attrs[p])) p++;
        if (p >= len || attrs[p] != '=') continue;
        p++;
        while (p < len && sub_is_ws_(attrs[p])) p++;
        if (p >= len) break;
        if (attrs[p] == '"' || attrs[p] == '\'') {
            char q = attrs[p++];
            vs = p;
            while (p < len && attrs[p] != q) p++;
            ve = p;
            if (p < len && attrs[p] == q) p++;
        } else {
            vs = p;
            while (p < len && !sub_is_ws_(attrs[p]) && attrs[p] != '\n') p++;
            ve = p;
        }
        if (sub_ci_eq_(attrs + ks, ke - ks, "color")) {
            if (sub_parse_color_value_(attrs + vs, ve - vs, &color)) {
                has_color = true;
            }
        }
    }
    sub_cb_push_tag_(cb, LNV_SUB_TAG_FONT, has_color, color);
}

static void sub_cb_handle_tag_(LnvSubCueBuilder_ *cb, const char *inner, size_t len)
{
    size_t p = 0u;
    bool closing = false;
    size_t ns, ne;

    while (p < len && sub_is_ws_(inner[p])) p++;
    if (p >= len) return;
    if (inner[p] == '/') {
        closing = true;
        p++;
        while (p < len && sub_is_ws_(inner[p])) p++;
    }
    ns = p;
    while (p < len && (sub_is_alpha_(inner[p]) || sub_is_digit_(inner[p]))) p++;
    ne = p;
    if (ne == ns) return;

    if (sub_ci_eq_(inner + ns, ne - ns, "b")) {
        if (closing) sub_cb_pop_tag_(cb, LNV_SUB_TAG_BOLD);
        else         sub_cb_push_tag_(cb, LNV_SUB_TAG_BOLD, false, lnv_color8(255u, 255u, 255u, 255u));
    } else if (sub_ci_eq_(inner + ns, ne - ns, "i")) {
        if (closing) sub_cb_pop_tag_(cb, LNV_SUB_TAG_ITALIC);
        else         sub_cb_push_tag_(cb, LNV_SUB_TAG_ITALIC, false, lnv_color8(255u, 255u, 255u, 255u));
    } else if (sub_ci_eq_(inner + ns, ne - ns, "u")) {
        if (closing) sub_cb_pop_tag_(cb, LNV_SUB_TAG_UNDERLINE);
        else         sub_cb_push_tag_(cb, LNV_SUB_TAG_UNDERLINE, false, lnv_color8(255u, 255u, 255u, 255u));
    } else if (sub_ci_eq_(inner + ns, ne - ns, "font")) {
        if (closing) sub_cb_pop_tag_(cb, LNV_SUB_TAG_FONT);
        else         sub_cb_handle_font_open_(cb, inner + ne, len - ne);
    } else if (sub_ci_eq_(inner + ns, ne - ns, "c")) {
        if (closing) {
            sub_cb_pop_tag_(cb, LNV_SUB_TAG_CLASS);
        } else {
            /* WebVTT class tag: <c.yellow.bg_black> -> extract allowlisted basic color class. */
            bool has_color = false;
            LnvColor8 color = lnv_color8(255u, 255u, 255u, 255u);
            size_t cp = ne;
            while (cp < len && inner[cp] == '.') {
                size_t cs, ce;
                cp++;
                cs = cp;
                while (cp < len && inner[cp] != '.' && !sub_is_ws_(inner[cp])) cp++;
                ce = cp;
                if (sub_parse_named_color_(inner + cs, ce - cs, &color)) {
                    has_color = true;
                }
            }
            sub_cb_push_tag_(cb, LNV_SUB_TAG_CLASS, has_color, color);
        }
    }
    /* All other tags (<script>, <img>, <v>, timestamps, etc.) are silently stripped. */
}

static void sub_parse_cue_body_(const char *body, size_t body_len, LnvSubCueBuilder_ *cb)
{
    size_t i = 0u;
    /* Once a "{\" scan reaches the end of the line without a '}', no later "{\" before that point can
     * close either; skip rescanning so many unclosed "{\" stay linear instead of O(N^2). */
    size_t no_close_until = 0u;
    memset(cb, 0, sizeof(*cb));

    while (i < body_len) {
        char c = body[i];
        /* Strip SSA/ASS override tags like {\an8} or {\pos(x,y)}. */
        if (c == '{' && i + 1u < body_len && body[i + 1u] == '\\' && i >= no_close_until) {
            size_t close = i + 2u;
            while (close < body_len && body[close] != '}' && body[close] != '\n') close++;
            if (close < body_len && body[close] == '}') {
                i = close + 1u;
                continue;
            }
            no_close_until = close;
        }
        /* Parse or strip angle-bracket tags <...>. */
        if (c == '<') {
            size_t close = i + 1u;
            while (close < body_len && body[close] != '>' && body[close] != '<') close++;
            if (close < body_len && body[close] == '>') {
                sub_cb_handle_tag_(cb, body + i + 1u, close - (i + 1u));
                i = close + 1u;
                continue;
            }
            /* Unclosed tag-like prefix (e.g. "<script" or "<b"): strip to next '<', newline, or end. */
            if (i + 1u < body_len && (sub_is_alpha_(body[i + 1u]) || body[i + 1u] == '/')) {
                i = close;
                continue;
            }
        }
        /* Decode safe HTML entity subset (&amp;, &lt;, &gt;, &nbsp;). */
        if (c == '&') {
            size_t semi = i + 1u;
            while (semi < body_len && semi < i + 8u && body[semi] != ';' && body[semi] != '&' && body[semi] != '\n') {
                semi++;
            }
            if (semi < body_len && body[semi] == ';') {
                const char *ent = body + i + 1u;
                size_t elen = semi - (i + 1u);
                if (sub_ci_eq_(ent, elen, "amp")) {
                    const char ch = '&';
                    sub_cb_emit_cp_(cb, &ch, 1u);
                    i = semi + 1u;
                    continue;
                }
                if (sub_ci_eq_(ent, elen, "lt")) {
                    const char ch = '<';
                    sub_cb_emit_cp_(cb, &ch, 1u);
                    i = semi + 1u;
                    continue;
                }
                if (sub_ci_eq_(ent, elen, "gt")) {
                    const char ch = '>';
                    sub_cb_emit_cp_(cb, &ch, 1u);
                    i = semi + 1u;
                    continue;
                }
                if (sub_ci_eq_(ent, elen, "nbsp")) {
                    static const char nbsp[] = "\xC2\xA0";
                    sub_cb_emit_cp_(cb, nbsp, 2u);
                    i = semi + 1u;
                    continue;
                }
            }
        }
        /* Emit single valid UTF-8 codepoint (input is already sanitized valid UTF-8). */
        {
            size_t cl = sub_valid_utf8_len_((const uint8_t *)(body + i), body_len - i);
            if (cl == 0u) cl = 1u;
            sub_cb_emit_cp_(cb, body + i, (uint32_t)cl);
            i += cl;
        }
    }
    cb->text[cb->text_len] = '\0';
}

/* ==== Track Storage & Heap Sort (Deterministic O(N log N), O(1) Aux Space) =================== */

static bool sub_track_reserve_cues_(LnvMediaSubtitleTrack *tr, uint32_t need)
{
    uint32_t ncap;
    size_t old_bytes, new_bytes;
    LnvSubCueRec_ *nb;
    if (need <= tr->cue_cap) return true;
    ncap = tr->cue_cap == 0u ? 16u : tr->cue_cap;
    while (ncap < need) {
        if (ncap > LNV_MEDIA_MAX_SUBTITLE_CUES / 2u) {
            ncap = LNV_MEDIA_MAX_SUBTITLE_CUES;
            break;
        }
        ncap *= 2u;
    }
    if (ncap < need) return false;
    if (lnv_mul_overflow_size((size_t)tr->cue_cap, sizeof(LnvSubCueRec_), &old_bytes)) return false;
    if (lnv_mul_overflow_size((size_t)ncap, sizeof(LnvSubCueRec_), &new_bytes)) return false;
    nb = (LnvSubCueRec_ *)lnv_alloc(tr->alloc, new_bytes, LNV_ALIGNOF(LnvSubCueRec_));
    if (nb == NULL) return false;
    if (tr->cues != NULL) {
        memcpy(nb, tr->cues, (size_t)tr->cue_count * sizeof(LnvSubCueRec_));
        lnv_free(tr->alloc, tr->cues, old_bytes, LNV_ALIGNOF(LnvSubCueRec_));
    }
    tr->cues = nb;
    tr->cue_cap = ncap;
    return true;
}

static bool sub_track_reserve_text_(LnvMediaSubtitleTrack *tr, size_t add_bytes)
{
    size_t need, ncap;
    char *nb;
    if (lnv_add_overflow_size(tr->text_len, add_bytes, &need)) return false;
    if (need <= tr->text_cap) return true;
    ncap = tr->text_cap == 0u ? 256u : tr->text_cap;
    while (ncap < need) {
        if (ncap > SIZE_MAX / 2u) { ncap = need; break; }
        ncap *= 2u;
    }
    nb = (char *)lnv_alloc(tr->alloc, ncap, 1u);
    if (nb == NULL) return false;
    if (tr->text_pool != NULL) {
        memcpy(nb, tr->text_pool, tr->text_len);
        lnv_free(tr->alloc, tr->text_pool, tr->text_cap, 1u);
    }
    tr->text_pool = nb;
    tr->text_cap = ncap;
    return true;
}

static bool sub_track_reserve_spans_(LnvMediaSubtitleTrack *tr, uint32_t add_spans)
{
    uint32_t need, ncap;
    size_t old_bytes, new_bytes;
    LnvMediaSubtitleSpan *nb;
    if (add_spans == 0u) return true;
    if (tr->span_count > UINT32_MAX - add_spans) return false;
    need = tr->span_count + add_spans;
    if (need <= tr->span_cap) return true;
    ncap = tr->span_cap == 0u ? 32u : tr->span_cap;
    while (ncap < need) {
        if (ncap > UINT32_MAX / 2u) { ncap = need; break; }
        ncap *= 2u;
    }
    if (lnv_mul_overflow_size((size_t)tr->span_cap, sizeof(LnvMediaSubtitleSpan), &old_bytes)) return false;
    if (lnv_mul_overflow_size((size_t)ncap, sizeof(LnvMediaSubtitleSpan), &new_bytes)) return false;
    nb = (LnvMediaSubtitleSpan *)lnv_alloc(tr->alloc, new_bytes, LNV_ALIGNOF(LnvMediaSubtitleSpan));
    if (nb == NULL) return false;
    if (tr->span_pool != NULL) {
        memcpy(nb, tr->span_pool, (size_t)tr->span_count * sizeof(LnvMediaSubtitleSpan));
        lnv_free(tr->alloc, tr->span_pool, old_bytes, LNV_ALIGNOF(LnvMediaSubtitleSpan));
    }
    tr->span_pool = nb;
    tr->span_cap = ncap;
    return true;
}

static LnvResult sub_track_append_cue_(LnvMediaSubtitleTrack *tr, int64_t start_ns, int64_t end_ns,
                                       LnvMediaSubtitleAlign align, float line_pct,
                                       const LnvSubCueBuilder_ *cb)
{
    LnvSubCueRec_ *rec;
    if (tr->cue_count >= LNV_MEDIA_MAX_SUBTITLE_CUES) {
        tr->truncated = true;
        tr->truncated_flags |= LNV_MEDIA_SUB_TRUNC_CUE_COUNT;
        return LNV_OK;
    }
    if (cb->trunc_flags != 0u) {
        tr->truncated = true;
        tr->truncated_flags |= cb->trunc_flags;
    }
    if (!sub_track_reserve_cues_(tr, tr->cue_count + 1u)) return LNV_ERR_OUT_OF_MEMORY;
    if (!sub_track_reserve_text_(tr, (size_t)cb->text_len + 1u)) return LNV_ERR_OUT_OF_MEMORY;
    if (!sub_track_reserve_spans_(tr, cb->span_count)) return LNV_ERR_OUT_OF_MEMORY;
    if (tr->text_len > UINT32_MAX - (cb->text_len + 1u)) return LNV_ERR_OUT_OF_MEMORY;

    rec = &tr->cues[tr->cue_count];
    rec->start_ns = start_ns;
    rec->end_ns = end_ns;
    rec->utf8_offset = (uint32_t)tr->text_len;
    rec->utf8_size = cb->text_len;
    rec->span_offset = tr->span_count;
    rec->span_count = cb->span_count;
    rec->align = align;
    rec->line_percent = line_pct;
    rec->orig_order = tr->cue_count;

    memcpy(tr->text_pool + tr->text_len, cb->text, (size_t)cb->text_len + 1u);
    tr->text_len += (size_t)cb->text_len + 1u;

    if (cb->span_count > 0u) {
        memcpy(tr->span_pool + tr->span_count, cb->spans,
               (size_t)cb->span_count * sizeof(LnvMediaSubtitleSpan));
        tr->span_count += cb->span_count;
    }
    tr->cue_count++;
    if (end_ns > tr->duration_ns) tr->duration_ns = end_ns;
    return LNV_OK;
}

static bool sub_cue_less_(const LnvSubCueRec_ *a, const LnvSubCueRec_ *b)
{
    if (a->start_ns != b->start_ns) return a->start_ns < b->start_ns;
    return a->orig_order < b->orig_order;
}

static void sub_sift_down_(LnvSubCueRec_ *a, uint32_t root, uint32_t count)
{
    for (;;) {
        uint32_t left = root * 2u + 1u;
        uint32_t best = root;
        if (left >= count) break;
        if (sub_cue_less_(&a[best], &a[left])) best = left;
        if (left + 1u < count && sub_cue_less_(&a[best], &a[left + 1u])) best = left + 1u;
        if (best == root) break;
        {
            LnvSubCueRec_ tmp = a[root];
            a[root] = a[best];
            a[best] = tmp;
        }
        root = best;
    }
}

static void sub_sort_cues_(LnvSubCueRec_ *a, uint32_t count)
{
    uint32_t i;
    if (count < 2u) return;
    for (i = count / 2u; i > 0u; --i) {
        sub_sift_down_(a, i - 1u, count);
    }
    for (i = count - 1u; i > 0u; --i) {
        LnvSubCueRec_ tmp = a[0];
        a[0] = a[i];
        a[i] = tmp;
        sub_sift_down_(a, 0u, i);
    }
}

/* ==== Document Scanner (SRT & WebVTT) ======================================================== */

static size_t sub_next_line_(const char *buf, size_t len, size_t pos, const char **out_line, size_t *out_len)
{
    size_t nl = pos;
    while (nl < len && buf[nl] != '\n') nl++;
    *out_line = buf + pos;
    *out_len = nl - pos;
    return (nl < len) ? (nl + 1u) : len;
}

static bool sub_line_is_blank_(const char *line, size_t len)
{
    size_t i;
    for (i = 0u; i < len; ++i) {
        if (!sub_is_ws_(line[i])) return false;
    }
    return true;
}

static bool sub_line_starts_vtt_header_(const char *line, size_t len)
{
    if (len < 6u || memcmp(line, "WEBVTT", 6u) != 0) return false;
    return (len == 6u || line[6] == ' ' || line[6] == '\t');
}

static bool sub_line_is_vtt_ignored_block_(const char *line, size_t len)
{
    size_t p = 0u;
    while (p < len && sub_is_ws_(line[p])) p++;
    line += p;
    len -= p;
    if (len >= 4u && memcmp(line, "NOTE", 4u) == 0 && (len == 4u || sub_is_ws_(line[4]))) return true;
    if (len >= 5u && memcmp(line, "STYLE", 5u) == 0 && (len == 5u || sub_is_ws_(line[5]))) return true;
    if (len >= 6u && memcmp(line, "REGION", 6u) == 0 && (len == 6u || sub_is_ws_(line[6]))) return true;
    return false;
}

static LnvResult sub_parse_document_(LnvMediaSubtitleTrack *tr, const char *buf, size_t len,
                                     LnvMediaSubtitleFormat req_format)
{
    size_t pos = 0u;
    bool is_vtt = false;
    LnvSubCueBuilder_ cb;

    /* Sniff format on first non-blank line when LNV_MEDIA_SUBTITLE_AUTO. */
    {
        size_t probe = 0u;
        while (probe < len) {
            const char *ln = NULL;
            size_t llen = 0u;
            size_t next = sub_next_line_(buf, len, probe, &ln, &llen);
            if (!sub_line_is_blank_(ln, llen)) {
                bool has_vtt = sub_line_starts_vtt_header_(ln, llen);
                if (req_format == LNV_MEDIA_SUBTITLE_WEBVTT) {
                    is_vtt = true;
                } else if (req_format == LNV_MEDIA_SUBTITLE_SRT) {
                    is_vtt = false;
                } else {
                    is_vtt = has_vtt;
                }
                if (is_vtt && has_vtt) {
                    /* Advance past WEBVTT header block until first blank line. */
                    pos = next;
                    while (pos < len) {
                        const char *hl = NULL;
                        size_t hlen = 0u;
                        size_t hnext = sub_next_line_(buf, len, pos, &hl, &hlen);
                        if (sub_line_is_blank_(hl, hlen)) {
                            pos = hnext;
                            break;
                        }
                        pos = hnext;
                    }
                } else {
                    pos = probe;
                }
                break;
            }
            probe = next;
        }
        if (probe >= len) {
            is_vtt = (req_format == LNV_MEDIA_SUBTITLE_WEBVTT);
            pos = len;
        }
    }

    tr->format = is_vtt ? LNV_MEDIA_SUBTITLE_WEBVTT : LNV_MEDIA_SUBTITLE_SRT;

    /* Block-by-block scan separated by blank lines. */
    while (pos < len) {
        const char *ln = NULL;
        size_t llen = 0u;
        size_t next = pos;
        int64_t t0 = 0, t1 = 0;
        LnvMediaSubtitleAlign align = LNV_MEDIA_SUB_ALIGN_CENTER;
        float line_pct = -1.0f;
        bool have_timing = false;

        /* Skip leading blank lines. */
        while (pos < len) {
            next = sub_next_line_(buf, len, pos, &ln, &llen);
            if (!sub_line_is_blank_(ln, llen)) break;
            pos = next;
        }
        if (pos >= len) break;

        /* Skip WebVTT NOTE / STYLE / REGION blocks. */
        if (is_vtt && sub_line_is_vtt_ignored_block_(ln, llen)) {
            pos = next;
            while (pos < len) {
                const char *bl = NULL;
                size_t blen = 0u;
                size_t bnext = sub_next_line_(buf, len, pos, &bl, &blen);
                pos = bnext;
                if (sub_line_is_blank_(bl, blen)) break;
            }
            continue;
        }

        /* First line of block may be the timing line directly, OR an optional sequence number / cue id. */
        if (sub_parse_timing_line_(ln, llen, is_vtt, &t0, &t1, &align, &line_pct)) {
            have_timing = true;
            pos = next;
        } else {
            pos = next;
            if (pos < len) {
                const char *ln2 = NULL;
                size_t llen2 = 0u;
                size_t next2 = sub_next_line_(buf, len, pos, &ln2, &llen2);
                if (!sub_line_is_blank_(ln2, llen2) &&
                    sub_parse_timing_line_(ln2, llen2, is_vtt, &t0, &t1, &align, &line_pct)) {
                    have_timing = true;
                    pos = next2;
                } else if (sub_line_is_blank_(ln2, llen2)) {
                    pos = next2;
                    continue;
                }
            }
        }

        if (!have_timing) {
            /* Skip unrecognized block until blank line. */
            while (pos < len) {
                const char *sl = NULL;
                size_t slen = 0u;
                size_t snext = sub_next_line_(buf, len, pos, &sl, &slen);
                pos = snext;
                if (sub_line_is_blank_(sl, slen)) break;
            }
            continue;
        }

        /* Collect cue payload lines until next blank line or EOF. */
        {
            size_t body_start = pos;
            size_t body_end = pos;
            while (pos < len) {
                const char *bl = NULL;
                size_t blen = 0u;
                size_t bnext = sub_next_line_(buf, len, pos, &bl, &blen);
                if (sub_line_is_blank_(bl, blen)) {
                    pos = bnext;
                    break;
                }
                body_end = pos + blen;
                pos = bnext;
            }
            sub_parse_cue_body_(buf + body_start, body_end - body_start, &cb);
            {
                LnvResult r = sub_track_append_cue_(tr, t0, t1, align, line_pct, &cb);
                if (r != LNV_OK) return r;
            }
        }
    }

    /* Sort cues by (start_ns, orig_order) and precompute prefix_max_end_ns for average-case O(log N + K) queries
     * (worst case O(N) when an early long-lived cue spans the query timestamp). */
    if (tr->cue_count > 0u) {
        size_t pbytes;
        uint32_t i;
        int64_t run_max = 0;

        sub_sort_cues_(tr->cues, tr->cue_count);
        if (lnv_mul_overflow_size((size_t)tr->cue_count, sizeof(int64_t), &pbytes)) return LNV_ERR_OUT_OF_MEMORY;
        tr->prefix_max_end_ns = (int64_t *)lnv_alloc(tr->alloc, pbytes, LNV_ALIGNOF(int64_t));
        if (tr->prefix_max_end_ns == NULL) return LNV_ERR_OUT_OF_MEMORY;
        for (i = 0u; i < tr->cue_count; ++i) {
            if (i == 0u || tr->cues[i].end_ns > run_max) run_max = tr->cues[i].end_ns;
            tr->prefix_max_end_ns[i] = run_max;
        }
    }
    return LNV_OK;
}

/* ==== Public Subtitle API (RFC-0019 §4) ====================================================== */

LnvResult lnv_media_subtitle_open_memory(LnvContext *ctx, const void *data, size_t size,
                                         LnvMediaSubtitleFormat format,
                                         LnvMediaSubtitleTrack **out_track)
{
    const LnvAllocator *alloc;
    LnvMediaSubtitleTrack *tr;
    char *norm_buf = NULL;
    size_t norm_len = 0u, norm_cap = 0u;
    LnvResult r;

    if (out_track != NULL) *out_track = NULL;
    if (ctx == NULL || out_track == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (size > 0u && data == NULL) {
        return lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT,
                                "lnv_media_subtitle_open_memory: data is NULL with non-zero size");
    }
    if (format > LNV_MEDIA_SUBTITLE_WEBVTT) {
        return lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT,
                                "lnv_media_subtitle_open_memory: invalid subtitle format %u", (unsigned)format);
    }
    if (size > LNV_MEDIA_MAX_SUBTITLE_FILE_BYTES) {
        return lnv_context_fail(ctx, LNV_ERR_LIMIT_EXCEEDED,
                                "lnv_media_subtitle_open_memory: subtitle size %zu exceeds 4 MiB limit", size);
    }

    alloc = lnv_context_allocator(ctx);
    tr = (LnvMediaSubtitleTrack *)lnv_alloc(alloc, sizeof(LnvMediaSubtitleTrack), LNV_ALIGNOF(LnvMediaSubtitleTrack));
    if (tr == NULL) return lnv_context_fail(ctx, LNV_ERR_OUT_OF_MEMORY, "lnv_media_subtitle_open_memory: OOM");
    memset(tr, 0, sizeof(*tr));
    tr->alloc = alloc;

    r = sub_sanitize_input_(alloc, (const uint8_t *)data, size, &norm_buf, &norm_len, &norm_cap);
    if (r != LNV_OK) {
        lnv_media_subtitle_destroy(tr);
        return lnv_context_fail(ctx, r, "lnv_media_subtitle_open_memory: sanitize failed");
    }

    r = sub_parse_document_(tr, norm_buf, norm_len, format);
    lnv_free(alloc, norm_buf, norm_cap, 1u);
    if (r != LNV_OK) {
        lnv_media_subtitle_destroy(tr);
        return lnv_context_fail(ctx, r, "lnv_media_subtitle_open_memory: parse failed");
    }

    *out_track = tr;
    return LNV_OK;
}

LnvResult lnv_media_subtitle_open_fs(LnvContext *ctx, const LnvFileSystem *fs, const char *path,
                                     LnvMediaSubtitleFormat format,
                                     LnvMediaSubtitleTrack **out_track)
{
    const LnvFileSystem *use_fs;
    const LnvAllocator *alloc;
    LnvFile *file = NULL;
    uint64_t fsz = 0u;
    uint8_t *buf = NULL;
    size_t got = 0u;
    LnvResult r;

    if (out_track != NULL) *out_track = NULL;
    if (ctx == NULL || path == NULL || path[0] == '\0' || out_track == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (format > LNV_MEDIA_SUBTITLE_WEBVTT) {
        return lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT,
                                "lnv_media_subtitle_open_fs: invalid subtitle format %u", (unsigned)format);
    }

    use_fs = (fs != NULL) ? fs : lnv_context_file_system(ctx);
    if (use_fs == NULL || use_fs->open_read == NULL || use_fs->read == NULL || use_fs->close == NULL) {
        return lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT, "lnv_media_subtitle_open_fs: invalid file system");
    }

    r = use_fs->open_read(use_fs->user, path, &file);
    if (r != LNV_OK) {
        return lnv_context_fail(ctx, r, "lnv_media_subtitle_open_fs: failed to open '%s'", path);
    }

    if (use_fs->size != NULL) {
        r = use_fs->size(use_fs->user, file, &fsz);
        if (r == LNV_OK && fsz > (uint64_t)LNV_MEDIA_MAX_SUBTITLE_FILE_BYTES) {
            use_fs->close(use_fs->user, file);
            return lnv_context_fail(ctx, LNV_ERR_LIMIT_EXCEEDED,
                                    "lnv_media_subtitle_open_fs: file '%s' (%llu bytes) exceeds 4 MiB limit",
                                    path, (unsigned long long)fsz);
        }
    }

    alloc = lnv_context_allocator(ctx);
    {
        size_t cap = (fsz > 0u && fsz <= (uint64_t)LNV_MEDIA_MAX_SUBTITLE_FILE_BYTES)
                         ? (size_t)fsz
                         : 4096u;
        buf = (uint8_t *)lnv_alloc(alloc, cap, 1u);
        if (buf == NULL) {
            use_fs->close(use_fs->user, file);
            return lnv_context_fail(ctx, LNV_ERR_OUT_OF_MEMORY, "lnv_media_subtitle_open_fs: OOM");
        }
        for (;;) {
            size_t nread = 0u;
            size_t chunk;
            if (got == cap) {
                size_t ncap;
                uint8_t *nb;
                if (cap >= LNV_MEDIA_MAX_SUBTITLE_FILE_BYTES) {
                    /* Probe 1 more byte to detect files > 4 MiB when fs->size is absent. */
                    uint8_t extra = 0u;
                    size_t ex = 0u;
                    LnvResult pr = use_fs->read(use_fs->user, file, &extra, 1u, &ex);
                    if (pr == LNV_OK && ex > 0u) {
                        lnv_free(alloc, buf, cap, 1u);
                        use_fs->close(use_fs->user, file);
                        return lnv_context_fail(ctx, LNV_ERR_LIMIT_EXCEEDED,
                                                "lnv_media_subtitle_open_fs: '%s' exceeds 4 MiB limit", path);
                    }
                    break;
                }
                ncap = (cap <= LNV_MEDIA_MAX_SUBTITLE_FILE_BYTES / 2u) ? (cap * 2u) : LNV_MEDIA_MAX_SUBTITLE_FILE_BYTES;
                nb = (uint8_t *)lnv_alloc(alloc, ncap, 1u);
                if (nb == NULL) {
                    lnv_free(alloc, buf, cap, 1u);
                    use_fs->close(use_fs->user, file);
                    return lnv_context_fail(ctx, LNV_ERR_OUT_OF_MEMORY, "lnv_media_subtitle_open_fs: OOM");
                }
                memcpy(nb, buf, got);
                lnv_free(alloc, buf, cap, 1u);
                buf = nb;
                cap = ncap;
            }
            chunk = cap - got;
            r = use_fs->read(use_fs->user, file, buf + got, chunk, &nread);
            if (r != LNV_OK) {
                lnv_free(alloc, buf, cap, 1u);
                use_fs->close(use_fs->user, file);
                return lnv_context_fail(ctx, r, "lnv_media_subtitle_open_fs: read error on '%s'", path);
            }
            if (nread == 0u) break;
            got += nread;
        }
        use_fs->close(use_fs->user, file);
        r = lnv_media_subtitle_open_memory(ctx, buf, got, format, out_track);
        lnv_free(alloc, buf, cap, 1u);
        return r;
    }
}

void lnv_media_subtitle_destroy(LnvMediaSubtitleTrack *track)
{
    const LnvAllocator *alloc;
    if (track == NULL) return;
    alloc = track->alloc;
    if (track->prefix_max_end_ns != NULL) {
        lnv_free(alloc, track->prefix_max_end_ns, (size_t)track->cue_count * sizeof(int64_t), LNV_ALIGNOF(int64_t));
    }
    if (track->cues != NULL) {
        lnv_free(alloc, track->cues, (size_t)track->cue_cap * sizeof(LnvSubCueRec_), LNV_ALIGNOF(LnvSubCueRec_));
    }
    if (track->text_pool != NULL) {
        lnv_free(alloc, track->text_pool, track->text_cap, 1u);
    }
    if (track->span_pool != NULL) {
        lnv_free(alloc, track->span_pool, (size_t)track->span_cap * sizeof(LnvMediaSubtitleSpan),
                 LNV_ALIGNOF(LnvMediaSubtitleSpan));
    }
    lnv_free(alloc, track, sizeof(LnvMediaSubtitleTrack), LNV_ALIGNOF(LnvMediaSubtitleTrack));
}

LnvResult lnv_media_subtitle_info(const LnvMediaSubtitleTrack *track, LnvMediaSubtitleTrackInfo *out_info)
{
    if (track == NULL || out_info == NULL) return LNV_ERR_INVALID_ARGUMENT;
    out_info->format = track->format;
    out_info->cue_count = track->cue_count;
    out_info->duration_ns = track->duration_ns;
    out_info->truncated = track->truncated;
    out_info->truncated_flags = track->truncated_flags;
    return LNV_OK;
}

static void sub_fill_public_cue_(const LnvMediaSubtitleTrack *track, const LnvSubCueRec_ *rec,
                                 LnvMediaSubtitleCue *out)
{
    out->start_ns = rec->start_ns;
    out->end_ns = rec->end_ns;
    out->utf8 = (track->text_pool != NULL) ? (track->text_pool + rec->utf8_offset) : "";
    out->utf8_size = rec->utf8_size;
    out->spans = (rec->span_count > 0u && track->span_pool != NULL) ? (track->span_pool + rec->span_offset) : NULL;
    out->span_count = rec->span_count;
    out->align = rec->align;
    out->line_percent = rec->line_percent;
}

LnvResult lnv_media_subtitle_cue_at(const LnvMediaSubtitleTrack *track, uint32_t index,
                                    LnvMediaSubtitleCue *out_cue)
{
    if (track == NULL || out_cue == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (index >= track->cue_count) return LNV_ERR_NOT_FOUND;
    sub_fill_public_cue_(track, &track->cues[index], out_cue);
    return LNV_OK;
}

LnvResult lnv_media_subtitle_query(const LnvMediaSubtitleTrack *track, int64_t content_ns,
                                   LnvMediaSubtitleCue *out_cues, uint32_t max_cues,
                                   uint32_t *out_count)
{
    uint32_t lo = 0u, hi;
    uint32_t last_le;
    uint32_t total = 0u;
    uint32_t first_active = 0u;
    uint32_t j;

    if (track == NULL || out_count == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (max_cues > 0u && out_cues == NULL) return LNV_ERR_INVALID_ARGUMENT;

    *out_count = 0u;
    if (track->cue_count == 0u || content_ns < track->cues[0].start_ns) return LNV_OK;

    /* Binary search upper_bound: first index with start_ns > content_ns. */
    hi = track->cue_count;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2u;
        if (track->cues[mid].start_ns <= content_ns) {
            lo = mid + 1u;
        } else {
            hi = mid;
        }
    }
    if (lo == 0u) return LNV_OK;
    last_le = lo - 1u;

    /* Pass 1: scan leftward with prefix_max_end_ns pruning to find total count and leftmost active index. */
    j = last_le + 1u;
    while (j > 0u) {
        uint32_t idx = j - 1u;
        if (track->prefix_max_end_ns[idx] <= content_ns) break;
        if (track->cues[idx].end_ns > content_ns) {
            total++;
            first_active = idx;
        }
        j = idx;
    }

    *out_count = total;
    if (total == 0u || max_cues == 0u || out_cues == NULL) return LNV_OK;

    /* Pass 2: emit active cues in deterministic sorted order with zero heap allocations. */
    {
        uint32_t written = 0u;
        for (j = first_active; j <= last_le && written < max_cues; ++j) {
            if (track->cues[j].end_ns > content_ns) {
                sub_fill_public_cue_(track, &track->cues[j], &out_cues[written++]);
            }
        }
    }
    return LNV_OK;
}
