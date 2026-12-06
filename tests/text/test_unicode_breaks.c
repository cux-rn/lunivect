/*
 * Lunivect Text - official Unicode GraphemeBreakTest (UAX #29) & LineBreakTest (UAX #14) verifier.
 * SPDX-License-Identifier: MIT
 *
 * Usage:
 *   lnv_text_unicode --grapheme <GraphemeBreakTest.txt> --linebreak <LineBreakTest.txt>
 */
#include "lunivect/core.h"
#include "lunivect/text.h"
#include "text_internal.h"

#include <linebreak.h>

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_CASE_CPS 256u

typedef struct UnicodeBreakCase {
    uint32_t cps[MAX_CASE_CPS];
    bool break_after[MAX_CASE_CPS]; /* true if ÷ occurs after cps[i] */
    size_t count;
    uint32_t line_no;
} UnicodeBreakCase;

static bool parse_break_line(const char *line, uint32_t line_no, UnicodeBreakCase *out)
{
    const unsigned char *p = (const unsigned char *)line;
    bool next_break = false;
    bool seen_any = false;
    size_t n = 0u;

    memset(out, 0, sizeof(*out));
    out->line_no = line_no;

    /* Skip UTF-8 BOM if present on line 1 */
    if (p[0] == 0xEFu && p[1] == 0xBBu && p[2] == 0xBFu) p += 3;

    while (*p != '\0' && *p != '#' && *p != '\r' && *p != '\n') {
        if (*p == ' ' || *p == '\t') {
            p++;
            continue;
        }
        /* UTF-8 ÷ (U+00F7: C3 B7) or × (U+00D7: C3 97) */
        if (p[0] == 0xC3u && (p[1] == 0xB7u || p[1] == 0x97u)) {
            next_break = (p[1] == 0xB7u);
            seen_any = true;
            if (n > 0u) out->break_after[n - 1u] = next_break;
            p += 2;
            continue;
        }
        /* Hex code point */
        {
            char *endp = NULL;
            unsigned long v = strtoul((const char *)p, &endp, 16);
            if (endp == (const char *)p) break;
            if (n >= MAX_CASE_CPS) return false;
            out->cps[n++] = (uint32_t)v;
            p = (const unsigned char *)endp;
        }
    }
    if (!seen_any || n == 0u) return false;
    out->count = n;
    return true;
}

static int run_grapheme_test(const char *path)
{
    FILE *f = fopen(path, "rb");
    char line[4096];
    uint32_t line_no = 0u;
    uint32_t total = 0u, pass_fwd = 0u, pass_bwd = 0u;

    if (f == NULL) {
        fprintf(stderr, "error: cannot open %s\n", path);
        return 2;
    }
    while (fgets(line, (int)sizeof(line), f) != NULL) {
        UnicodeBreakCase c;
        char utf8[MAX_CASE_CPS * 4u + 1u];
        size_t cp_end_byte[MAX_CASE_CPS];
        size_t len = 0u, i;
        bool exp_at_byte[MAX_CASE_CPS * 4u + 1u];
        bool fwd_ok = true, bwd_ok = true;

        line_no++;
        if (!parse_break_line(line, line_no, &c)) continue;
        total++;

        memset(exp_at_byte, 0, sizeof(exp_at_byte));
        for (i = 0u; i < c.count; ++i) {
            char tmp[4];
            size_t nb = lnv_utf8_encode(c.cps[i], tmp);
            memcpy(utf8 + len, tmp, nb);
            len += nb;
            cp_end_byte[i] = len;
            if (c.break_after[i]) exp_at_byte[len] = true;
        }
        utf8[len] = '\0';

        /* Forward check via public lnv_text_next_grapheme */
        {
            size_t off = 0u;
            while (off < len) {
                size_t next = lnv_text_next_grapheme(utf8, len, off);
                if (next <= off || next > len || !exp_at_byte[next]) {
                    fwd_ok = false;
                    break;
                }
                /* Ensure no expected break was skipped in (off, next) */
                for (i = 0u; i < c.count; ++i) {
                    if (cp_end_byte[i] > off && cp_end_byte[i] < next && c.break_after[i]) {
                        fwd_ok = false;
                        break;
                    }
                }
                if (!fwd_ok) break;
                off = next;
            }
            if (off != len) fwd_ok = false;
        }

        /* Backward check via public lnv_text_prev_grapheme */
        {
            size_t off = len;
            while (off > 0u) {
                size_t prev = lnv_text_prev_grapheme(utf8, len, off);
                if (prev >= off || (prev > 0u && !exp_at_byte[prev])) {
                    bwd_ok = false;
                    break;
                }
                for (i = 0u; i < c.count; ++i) {
                    if (cp_end_byte[i] > prev && cp_end_byte[i] < off && c.break_after[i]) {
                        bwd_ok = false;
                        break;
                    }
                }
                if (!bwd_ok) break;
                off = prev;
            }
            if (off != 0u) bwd_ok = false;
        }

        if (fwd_ok) pass_fwd++;
        if (bwd_ok) pass_bwd++;
        if ((!fwd_ok || !bwd_ok) && (total - pass_fwd + total - pass_bwd) <= 10u) {
            fprintf(stderr, "GraphemeBreakTest FAIL line %u (fwd=%d bwd=%d)\n", (unsigned)c.line_no, (int)fwd_ok,
                    (int)bwd_ok);
        }
    }
    fclose(f);

    printf("GraphemeBreakTest: total=%u forward=%u/%u (%.2f%%) backward=%u/%u (%.2f%%)\n", (unsigned)total,
           (unsigned)pass_fwd, (unsigned)total, total ? 100.0 * (double)pass_fwd / (double)total : 0.0,
           (unsigned)pass_bwd, (unsigned)total, total ? 100.0 * (double)pass_bwd / (double)total : 0.0);
    return (total > 0u && pass_fwd == total && pass_bwd == total) ? 0 : 1;
}

static int run_linebreak_test(const char *path, LnvTextLineBreak mode, const char *label, bool require_all)
{
    FILE *f = fopen(path, "rb");
    char line[4096];
    uint32_t line_no = 0u;
    uint32_t total = 0u, passed = 0u, false_breaks = 0u, missed_breaks = 0u;

    if (f == NULL) {
        fprintf(stderr, "error: cannot open %s\n", path);
        return 2;
    }
    while (fgets(line, (int)sizeof(line), f) != NULL) {
        UnicodeBreakCase c;
        char brks[MAX_CASE_CPS];
        size_t i;
        bool ok = true;

        line_no++;
        if (!parse_break_line(line, line_no, &c)) continue;
        total++;

        lnv_text_compute_uax14_breaks_(c.cps, c.count, NULL, mode, brks);
        for (i = 0u; i < c.count; ++i) {
            bool got_break;
            if (i + 1u == c.count && brks[i] == LINEBREAK_INDETERMINATE) {
                /* Per UAX #14 LB3, end of text is always a break opportunity. */
                got_break = true;
            } else {
                got_break = (brks[i] == LINEBREAK_MUSTBREAK || brks[i] == LINEBREAK_ALLOWBREAK);
            }
            if (got_break != c.break_after[i]) {
                ok = false;
                if (got_break) false_breaks++;
                else missed_breaks++;
            }
        }
        if (ok) passed++;
    }
    fclose(f);

    printf("LineBreakTest (%s): total=%u passed=%u/%u (%.2f%%) false_breaks=%u missed_breaks=%u\n", label,
           (unsigned)total, (unsigned)passed, (unsigned)total,
           total ? 100.0 * (double)passed / (double)total : 0.0, (unsigned)false_breaks, (unsigned)missed_breaks);
    if (require_all) return (total > 0u && passed == total) ? 0 : 1;
    return total > 0u ? 0 : 1;
}

int main(int argc, char **argv)
{
    const char *grapheme_path = NULL;
    const char *linebreak_path = NULL;
    int i;
    int rc = 0;

    for (i = 1; i + 1 < argc; i += 2) {
        if (strcmp(argv[i], "--grapheme") == 0) grapheme_path = argv[i + 1];
        else if (strcmp(argv[i], "--linebreak") == 0) linebreak_path = argv[i + 1];
    }
    if (grapheme_path == NULL && linebreak_path == NULL) {
        fprintf(stderr, "Usage: lnv_text_unicode --grapheme <GraphemeBreakTest.txt> --linebreak <LineBreakTest.txt>\n");
        return 2;
    }
    if (grapheme_path != NULL) {
        if (run_grapheme_test(grapheme_path) != 0) rc = 1;
    }
    if (linebreak_path != NULL) {
        if (run_linebreak_test(linebreak_path, LNV_TEXT_LINE_BREAK_NORMAL, "NORMAL", false) != 0) rc = 1;
        if (run_linebreak_test(linebreak_path, LNV_TEXT_LINE_BREAK_STRICT, "STRICT", true) != 0) rc = 1;
    }
    return rc;
}
