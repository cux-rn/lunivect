/*
 * Lunivect: layouts of text in many colours (KI-072), as an editor makes them: what does it cost when only the colours change?
 *
 *   bench-text-highlight [--rounds N]
 *
 * `code` is 300 lines of 80 letters, `prose` is 12 paragraphs of 2 000 letters; each word has one of six colours. Medians, in milliseconds:
 *   one colour    the same text in one colour, again and again
 *   the same      the same colours, again and again
 *   recoloured    each word has another colour than the time before
 *   typed         one letter is another one than the time before
 * With the fonts of the system; the numbers are for comparing two builds on one computer.
 * SPDX-License-Identifier: MIT
 */
#include "lunivect/core.h"
#include "lunivect/text.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { LETTERS = 24300, WORDS = 8000, STYLES = 6, ROUNDS_MOST = 200 };

typedef enum Change { ONE_COLOUR, THE_SAME, RECOLOURED, TYPED, CHANGES } Change;

static char text[LETTERS + 1];
static LnvTextStyleRun runs[WORDS];
static uint32_t run_count;

static int by_value(const void *a, const void *b)
{
    const int64_t x = *(const int64_t *)a, y = *(const int64_t *)b;
    return x < y ? -1 : x > y ? 1 : 0;
}

/* Words of one to nine letters, and a new paragraph after each `length`. */
static size_t write_text(size_t length, size_t paragraphs)
{
    size_t at = 0u, p, in_line;
    uint32_t seed = 3u;
    run_count = 0u;
    for (p = 0u; p < paragraphs; ++p) {
        for (in_line = 0u; in_line < length;) {
            size_t word = 1u + (seed >> 16) % 9u, k;
            const size_t from = at;
            seed = seed * 1103515245u + 12345u;
            if (word > length - in_line) word = length - in_line;
            for (k = 0u; k < word; ++k, seed = seed * 1103515245u + 12345u) text[at++] = (char)('a' + (seed >> 16) % 26u);
            if (in_line + word < length) text[at++] = ' ', ++word;
            in_line += word;
            if (in_line >= length) text[at++] = '\n';
            runs[run_count].start = from;
            runs[run_count].end = at;
            ++run_count;
        }
    }
    text[at] = '\0';
    return at;
}

static bool measure(LnvTextEngine *engine, LnvFontCollection *fonts, size_t letters, Change change, int rounds, double *out_ms, uint32_t *out_glyph_runs)
{
    static int64_t took[ROUNDS_MOST];
    LnvTextStyle styles[STYLES];
    LnvTextLayoutDesc d;
    uint32_t i;
    int round;
    memset(styles, 0, sizeof(styles));
    for (i = 0u; i < STYLES; ++i) {
        styles[i].size = 14.0f;
        styles[i].color = lnv_color8((uint8_t)(40u * i), 90u, (uint8_t)(255u - 40u * i), 255u);
    }
    memset(&d, 0, sizeof(d));
    d.size = (uint32_t)sizeof(d);
    d.fonts = fonts;
    d.text = text;
    d.text_len = letters;
    d.styles = styles;
    d.style_count = STYLES;
    d.runs = change != ONE_COLOUR ? runs : NULL;
    d.run_count = change != ONE_COLOUR ? run_count : 0u;
    for (round = -2; round < rounds; ++round) {            /* two that do not count */
        LnvTextLayout *layout = NULL;
        int64_t began;
        for (i = 0u; i < run_count; ++i) runs[i].style = (i * 7u + (change == RECOLOURED ? (uint32_t)(round + 2) : 0u)) % STYLES;
        if (change == TYPED) text[letters / 2u] = (char)('a' + (round + 2) % 26);
        began = lnv_time_now_ns();
        if (lnv_text_layout_create(engine, &d, &layout) != LNV_OK) return false;
        if (round >= 0) took[round] = lnv_time_now_ns() - began;
        *out_glyph_runs = lnv_text_layout_run_count(layout);
        lnv_text_layout_destroy(layout);
    }
    qsort(took, (size_t)rounds, sizeof(took[0]), by_value);
    *out_ms = (double)took[rounds / 2] / 1e6;
    return true;
}

int main(int argc, char **argv)
{
    static const char *const names[CHANGES] = {"one colour", "the same", "recoloured", "typed"};
    static const struct { const char *name; size_t length, paragraphs; } texts[] = {{"code", 80u, 300u}, {"prose", 2000u, 12u}};
    LnvContext *ctx = NULL;
    LnvTextEngine *engine = NULL;
    LnvFontCollection *fonts = NULL;
    LnvFontCollectionDesc fd;
    int rounds = 60, i, result = 1;
    size_t t;
    for (i = 1; i + 1 < argc; i += 2) {
        if (strcmp(argv[i], "--rounds") == 0) rounds = atoi(argv[i + 1]);
    }
    rounds = rounds < 1 ? 1 : rounds > ROUNDS_MOST ? ROUNDS_MOST : rounds;
    memset(&fd, 0, sizeof(fd));
    fd.size = (uint32_t)sizeof(fd);
    if (lnv_context_create(NULL, &ctx) != LNV_OK || lnv_text_engine_create(ctx, NULL, &engine) != LNV_OK ||
        lnv_font_collection_create(engine, &fd, &fonts) != LNV_OK) {
        fprintf(stderr, "bench-text-highlight: no fonts\n");
        goto done;
    }
    for (t = 0u; t < sizeof(texts) / sizeof(texts[0]); ++t) {
        const size_t letters = write_text(texts[t].length, texts[t].paragraphs);
        int c;
        printf("%s: %u letters, %u words\n", texts[t].name, (unsigned)letters, (unsigned)run_count);
        for (c = 0; c < (int)CHANGES; ++c) {
            double ms = 0.0;
            uint32_t glyph_runs = 0u;
            if (!measure(engine, fonts, letters, (Change)c, rounds, &ms, &glyph_runs)) {
                fprintf(stderr, "bench-text-highlight: no layout\n");
                goto done;
            }
            printf("  %-12s %8.3f ms, %u glyph runs\n", names[c], ms, (unsigned)glyph_runs);
        }
    }
    result = 0;
done:
    lnv_font_collection_release(fonts);
    lnv_text_engine_destroy(engine);
    lnv_context_destroy(ctx);
    return result;
}
