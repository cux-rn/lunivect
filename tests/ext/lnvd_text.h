/*
 * Lunivect tests - reads the data of a drawing (LNVD version 1, RFC-0056 §2.3) and writes down what it says, a line for each command.
 * It does not look at src: a mistake in the format is one in two places.
 * SPDX-License-Identifier: MIT
 */
#ifndef LUNIVECT_TEST_LNVD_TEXT_H
#define LUNIVECT_TEST_LNVD_TEXT_H

#include "lunivect/core.h"

#include <stdio.h>
#include <string.h>

typedef struct LnvdText {
    const uint8_t *data;
    uint32_t words, points, verbs, stops, dashes;                      /* how many */
    uint32_t at_points, at_stops, at_dashes, at_words, at_verbs;       /* in bytes */
    LnvStrBuf *out;
} LnvdText;

static inline uint32_t lt_u32(const LnvdText *t, uint32_t at)
{
    uint32_t v;
    memcpy(&v, t->data + at, 4u);
    return v;
}

static inline float lt_f32(const LnvdText *t, uint32_t at)
{
    float v;
    memcpy(&v, t->data + at, 4u);
    return v;
}

/* Four digits behind the point at most, and no zeros at the end */
static inline void lt_number(LnvdText *t, float v, const char *before)
{
    char s[64];
    size_t n;
    (void)snprintf(s, sizeof(s), "%.4f", (double)v);
    n = strlen(s);
    while (n > 1u && s[n - 1u] == '0') --n;
    if (s[n - 1u] == '.') --n;
    s[n] = '\0';
    (void)lnv_strbuf_appendf(t->out, "%s%s", before, strcmp(s, "-0") == 0 ? "0" : s);
}

static inline void lt_numbers(LnvdText *t, uint32_t at, uint32_t n)
{
    uint32_t i;
    for (i = 0u; i < n; ++i) lt_number(t, lt_f32(t, at + i * 4u), " ");
}

static inline void lt_path(LnvdText *t, uint32_t at)
{
    const uint32_t verb = lt_u32(t, at), verbs = lt_u32(t, at + 4u);
    uint32_t point = lt_u32(t, at + 8u), i, k;
    for (i = 0u; i < verbs; ++i) {
        const uint8_t v = t->data[t->at_verbs + verb + i];
        const uint32_t n = v == LNV_PATH_CUBIC_TO ? 3u : v == LNV_PATH_QUAD_TO ? 2u : v == LNV_PATH_CLOSE ? 0u : 1u;
        (void)lnv_strbuf_appendf(t->out, " %c", v <= LNV_PATH_CLOSE ? "MLQCZ"[v] : '?');
        for (k = 0u; k < n; ++k, ++point) {
            lt_number(t, lt_f32(t, t->at_points + point * 8u), k == 0u ? "" : " ");
            lt_number(t, lt_f32(t, t->at_points + point * 8u + 4u), ",");
        }
    }
}

static inline void lt_paint(LnvdText *t, uint32_t at)
{
    static const char *const spread[] = {"", " repeat", " reflect"};
    const uint32_t kind = lt_u32(t, at), v = lt_u32(t, at + 4u);
    uint32_t i;
    if (kind == 0u) {
        (void)lnv_strbuf_appendf(t->out, " #%02x%02x%02x", (unsigned)(v & 0xFFu), (unsigned)(v >> 8 & 0xFFu), (unsigned)(v >> 16 & 0xFFu));
        if (v >> 24 != 255u) (void)lnv_strbuf_appendf(t->out, "/%u", (unsigned)(v >> 24));
    } else if (kind == 1u) {
        (void)lnv_strbuf_appendf(t->out, " current");
        if (v != 255u) (void)lnv_strbuf_appendf(t->out, "/%u", (unsigned)v);
    } else {
        const uint32_t counts = lt_u32(t, at + 8u), bits = lt_u32(t, at + 12u);
        (void)lnv_strbuf_appendf(t->out, kind == 2u ? " linear(" : " radial(");
        lt_numbers(t, at + 16u, kind == 2u ? 4u : 9u);
        (void)lnv_strbuf_appendf(t->out, "%s", spread[counts >> 8 & 3u]);
        for (i = 0u; i < (counts & 0xFFu); ++i) {
            const uint32_t s = t->at_stops + (v + i) * 8u;
            lt_number(t, lt_f32(t, s), ", ");
            if ((bits >> i & 1u) != 0u) (void)lnv_strbuf_appendf(t->out, " current");
            else (void)lnv_strbuf_appendf(t->out, " #%02x%02x%02x", t->data[s + 4u], t->data[s + 5u], t->data[s + 6u]);
            if (t->data[s + 7u] != 255u) (void)lnv_strbuf_appendf(t->out, "/%u", t->data[s + 7u]);
        }
        (void)lnv_strbuf_appendf(t->out, " )");
    }
}

/* All of it. `size`: with the width and the height in the first line. */
static inline void lnvd_text(const uint8_t *data, bool size, LnvStrBuf *out)
{
    static const char *const names[] = {"?", "transform", "clip-rect", "clip-path", "layer", "masked", "mask", "pop", "fill", "stroke", "dashed", "rect", "ellipse"};
    static const char *const caps[] = {"butt", "round", "square"}, *const joins[] = {"round", "miter", "bevel"};
    LnvdText t;
    uint32_t w, words;
    memset(&t, 0, sizeof(t));
    t.data = data;
    t.out = out;
    t.words = lt_u32(&t, 24u);
    t.points = lt_u32(&t, 28u);
    t.verbs = lt_u32(&t, 32u);
    t.stops = lt_u32(&t, 36u);
    t.dashes = lt_u32(&t, 40u);
    t.at_points = 64u;
    t.at_stops = t.at_points + t.points * 8u;
    t.at_dashes = t.at_stops + t.stops * 8u;
    t.at_words = t.at_dashes + t.dashes * 4u;
    t.at_verbs = t.at_words + t.words * 4u;
    if (size) {
        lt_number(&t, lt_f32(&t, 12u), "");
        lt_number(&t, lt_f32(&t, 16u), "x");
        (void)lnv_strbuf_append_cstr(out, "\n");
    }
    for (w = 0u; w < t.words; w += words) {
        const uint32_t at = t.at_words + w * 4u, op = lt_u32(&t, at) & 0xFFu;
        uint32_t i;
        words = lt_u32(&t, at) >> 8;
        (void)lnv_strbuf_append_cstr(out, op < 13u ? names[op] : "?");
        if (op == 1u) lt_numbers(&t, at + 4u, 6u);
        if (op == 2u || op == 5u || op == 12u) lt_numbers(&t, at + 4u, 4u);
        if (op == 4u) lt_numbers(&t, at + 4u, 5u);
        if (op == 6u) (void)lnv_strbuf_append_cstr(out, lt_u32(&t, at + 4u) == 1u ? " bright" : " alpha");
        if (op == 3u || op == 8u || op == 9u || op == 10u) lt_path(&t, at + 4u);
        if (op == 3u || op == 8u) (void)lnv_strbuf_append_cstr(out, lt_u32(&t, at + 20u) == 1u ? " evenodd" : "");
        if (op == 9u || op == 10u) {
            const uint32_t style = lt_u32(&t, at + 24u);
            lt_number(&t, lt_f32(&t, at + 20u), " | ");
            (void)lnv_strbuf_appendf(out, " %s %s", caps[(style & 0xFFu) % 3u], joins[(style >> 8) % 3u]);
            if (style >> 8 == 1u) lt_number(&t, lt_f32(&t, at + 28u), " ");
        }
        if (op == 10u) {
            const uint32_t first = lt_u32(&t, at + 32u), n = lt_u32(&t, at + 36u);
            for (i = 0u; i < n; ++i) lt_number(&t, lt_f32(&t, t.at_dashes + (first + i) * 4u), i == 0u ? " [" : " ");
            lt_number(&t, lt_f32(&t, at + 40u), "] + ");
        }
        if (op == 11u) {
            lt_numbers(&t, at + 4u, 4u);
            for (i = 0u; i < 4u; ++i) {
                if (lt_f32(&t, at + 20u) != lt_f32(&t, at + 20u + i * 4u)) (void)lnv_strbuf_append_cstr(out, " ?");
            }
            if (lt_f32(&t, at + 20u) != 0.0f) lt_number(&t, lt_f32(&t, at + 20u), " r");
        }
        if (op == 8u) lt_paint(&t, at + 24u);
        if (op == 9u) lt_paint(&t, at + 32u);
        if (op == 10u) lt_paint(&t, at + 44u);
        if (op == 11u) lt_paint(&t, at + 36u);
        if (op == 12u) lt_paint(&t, at + 20u);
        (void)lnv_strbuf_append_cstr(out, "\n");
        if (words == 0u) break;
    }
}

#endif /* LUNIVECT_TEST_LNVD_TEXT_H */
