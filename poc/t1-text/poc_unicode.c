/* PoC-T1: Unicode UAX #14 (LineBreak) and UAX #29 (GraphemeBreak, WordBreak) conformance runner.
 * Runs official Unicode test files against vendored libunibreak 8.0.1 (UTF-8 and UTF-32 APIs).
 * Experimental PoC code -- must not be referenced or copied by src/.
 * SPDX-License-Identifier: MIT */

#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif

#include <ctype.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <graphemebreak.h>
#include <linebreak.h>
#include <wordbreak.h>

#define MAX_CPS 2048
#define MAX_UTF8 (MAX_CPS * 4 + 16)
#define MAX_FAIL_SAMPLES 256

typedef enum TestKind {
    TEST_LINE = 0,
    TEST_GRAPHEME = 1,
    TEST_WORD = 2
} TestKind;

typedef struct FailureSample {
    int line_no;
    char rule_hint[128];
    char raw_prefix[160];
    int mismatch_pos;
    int expected_break;
    int actual_break;
} FailureSample;

typedef struct TestStats {
    size_t total_cases;
    size_t passed_utf8;
    size_t failed_utf8;
    size_t passed_utf32;
    size_t failed_utf32;
    size_t utf8_vs_utf32_diff;
    size_t false_break_utf8;   /* expected no-break, got break */
    size_t missed_break_utf8;  /* expected break, got no-break */
    size_t sample_count;
    FailureSample samples[MAX_FAIL_SAMPLES];
} TestStats;

static int encode_utf8(uint32_t cp, uint8_t out[4])
{
    if (cp <= 0x7Fu) {
        out[0] = (uint8_t)cp;
        return 1;
    } else if (cp <= 0x7FFu) {
        out[0] = (uint8_t)(0xC0u | (cp >> 6));
        out[1] = (uint8_t)(0x80u | (cp & 0x3Fu));
        return 2;
    } else if (cp <= 0xFFFFu) {
        out[0] = (uint8_t)(0xE0u | (cp >> 12));
        out[1] = (uint8_t)(0x80u | ((cp >> 6) & 0x3Fu));
        out[2] = (uint8_t)(0x80u | (cp & 0x3Fu));
        return 3;
    } else if (cp <= 0x10FFFFu) {
        out[0] = (uint8_t)(0xF0u | (cp >> 18));
        out[1] = (uint8_t)(0x80u | ((cp >> 12) & 0x3Fu));
        out[2] = (uint8_t)(0x80u | ((cp >> 6) & 0x3Fu));
        out[3] = (uint8_t)(0x80u | (cp & 0x3Fu));
        return 4;
    }
    return 0;
}

/* Parse a Unicode auxiliary test line:
 *   ÷ 0020 × 0041 ÷  #  ÷ [0.2] SPACE (SP) × [18.0] LATIN CAPITAL LETTER A (AL) ÷ [0.3]
 * Note: UTF-8 for '÷' is C3 B7, UTF-8 for '×' is C3 97.
 */
static int parse_test_line(const char *line,
                           uint32_t cps[MAX_CPS],
                           uint8_t expected_after[MAX_CPS],
                           int *out_count,
                           char comment_out[128])
{
    const unsigned char *p = (const unsigned char *)line;
    int count = 0;
    int saw_leading = 0;

    comment_out[0] = '\0';
    while (*p == ' ' || *p == '\t') p++;
    if (*p == '\0' || *p == '#' || *p == '\r' || *p == '\n') {
        return 0;
    }

    while (*p != '\0' && *p != '#' && *p != '\r' && *p != '\n') {
        while (*p == ' ' || *p == '\t') p++;
        if (*p == '\0' || *p == '#' || *p == '\r' || *p == '\n') break;

        if (p[0] == 0xC3 && (p[1] == 0xB7 || p[1] == 0x97)) {
            uint8_t brk = (p[1] == 0xB7) ? 1u : 0u; /* ÷ = 1 (break), × = 0 (no break) */
            p += 2;
            if (!saw_leading) {
                saw_leading = 1; /* leading boundary before first code point */
            } else if (count > 0 && count <= MAX_CPS) {
                expected_after[count - 1] = brk;
            }
        } else if (isxdigit(p[0])) {
            char *end = NULL;
            unsigned long val = strtoul((const char *)p, &end, 16);
            if (end == (const char *)p || count >= MAX_CPS) {
                return -1;
            }
            cps[count++] = (uint32_t)val;
            p = (const unsigned char *)end;
        } else {
            p++;
        }
    }

    if (*p == '#') {
        p++;
        while (*p == ' ' || *p == '\t') p++;
        size_t ci = 0;
        while (*p != '\0' && *p != '\r' && *p != '\n' && ci + 1 < 128) {
            unsigned char c = *p++;
            if (c < 0x20u || c == 0x7Fu) {
                comment_out[ci++] = ' ';
            } else if (c == '"' || c == '\\') {
                comment_out[ci++] = '\'';
            } else {
                comment_out[ci++] = (char)c;
            }
        }
        /* Trim any partial trailing UTF-8 multibyte sequence caused by truncation. */
        while (ci > 0 && (((unsigned char)comment_out[ci - 1] & 0xC0u) == 0x80u)) {
            ci--;
        }
        if (ci > 0 && ((unsigned char)comment_out[ci - 1] >= 0xC0u)) {
            ci--;
        }
        comment_out[ci] = '\0';
    }

    *out_count = count;
    return count > 0 ? 1 : 0;
}

static int is_break_result(TestKind kind, char v, int is_eot)
{
    if (kind == TEST_LINE) {
        if (v == LINEBREAK_MUSTBREAK || v == LINEBREAK_ALLOWBREAK) return 1;
        /* Per UAX #14 LB3 (Always break at the end of text), libunibreak marks the last
         * non-EOL codepoint as LINEBREAK_INDETERMINATE, meaning EOT ends the line. */
        if (is_eot && v == LINEBREAK_INDETERMINATE) return 1;
        return 0;
    } else if (kind == TEST_GRAPHEME) {
        return (v == GRAPHEMEBREAK_BREAK) ? 1 : 0;
    } else {
        return (v == WORDBREAK_BREAK) ? 1 : 0;
    }
}

static int run_suite(const char *path, TestKind kind, const char *lang, TestStats *st)
{
    FILE *fp = fopen(path, "rb");
    static char line[65536];
    static uint32_t cps[MAX_CPS];
    static uint8_t expected[MAX_CPS];
    static uint8_t utf8[MAX_UTF8];
    static size_t cp_end_byte[MAX_CPS];
    static char brks_u8[MAX_UTF8];
    static char brks_u32[MAX_CPS];
    int line_no = 0;

    memset(st, 0, sizeof(*st));
    if (!fp) {
        fprintf(stderr, "poc_t1_unicode: cannot open %s\n", path);
        return -1;
    }

    while (fgets(line, (int)sizeof(line), fp) != NULL) {
        char comment[128];
        int count = 0;
        int rc;

        line_no++;
        /* Skip UTF-8 BOM on line 1 if present */
        const char *src = line;
        if (line_no == 1 && (unsigned char)src[0] == 0xEF &&
            (unsigned char)src[1] == 0xBB && (unsigned char)src[2] == 0xBF) {
            src += 3;
        }

        rc = parse_test_line(src, cps, expected, &count, comment);
        if (rc <= 0) continue;

        st->total_cases++;

        /* Build UTF-8 buffer and map each code point to its last UTF-8 byte index. */
        size_t utf8_len = 0;
        int valid_utf8 = 1;
        for (int i = 0; i < count; i++) {
            uint8_t enc[4];
            int n = encode_utf8(cps[i], enc);
            if (n <= 0 || utf8_len + (size_t)n >= MAX_UTF8) {
                valid_utf8 = 0;
                break;
            }
            memcpy(utf8 + utf8_len, enc, (size_t)n);
            utf8_len += (size_t)n;
            cp_end_byte[i] = utf8_len - 1;
        }

        memset(brks_u8, 0, utf8_len);
        memset(brks_u32, 0, (size_t)count);

        if (kind == TEST_LINE) {
            if (valid_utf8) {
                set_linebreaks_utf8(utf8, utf8_len, lang, brks_u8);
            }
            set_linebreaks_utf32(cps, (size_t)count, lang, brks_u32);
        } else if (kind == TEST_GRAPHEME) {
            if (valid_utf8) {
                set_graphemebreaks_utf8(utf8, utf8_len, lang, brks_u8);
            }
            set_graphemebreaks_utf32(cps, (size_t)count, lang, brks_u32);
        } else {
            if (valid_utf8) {
                set_wordbreaks_utf8(utf8, utf8_len, lang, brks_u8);
            }
            set_wordbreaks_utf32(cps, (size_t)count, lang, brks_u32);
        }

        int ok_u8 = 1;
        int ok_u32 = 1;
        int diff_u8_u32 = 0;
        int first_mismatch = -1;
        int first_exp = 0;
        int first_act = 0;

        for (int i = 0; i < count; i++) {
            int is_eot = (i == count - 1) ? 1 : 0;
            int exp_b = expected[i] ? 1 : 0;
            int act_u32 = is_break_result(kind, brks_u32[i], is_eot);
            int act_u8 = valid_utf8 ? is_break_result(kind, brks_u8[cp_end_byte[i]], is_eot) : act_u32;

            /* Note: for the last codepoint (end of text), Unicode test files mark ÷ [0.3]
             * (break at EOT). libunibreak sets LINEBREAK_NOBREAK / GRAPHEMEBREAK_BREAK /
             * WORDBREAK_BREAK differently on the final code unit? Check exact behavior! */
            if (act_u8 != exp_b) {
                if (ok_u8) {
                    first_mismatch = i;
                    first_exp = exp_b;
                    first_act = act_u8;
                }
                ok_u8 = 0;
            }
            if (act_u32 != exp_b) {
                ok_u32 = 0;
            }
            if (act_u8 != act_u32) {
                diff_u8_u32 = 1;
            }
        }

        if (ok_u8) {
            st->passed_utf8++;
        } else {
            st->failed_utf8++;
            if (first_exp == 0 && first_act == 1) {
                st->false_break_utf8++;
            } else if (first_exp == 1 && first_act == 0) {
                st->missed_break_utf8++;
            }
            if (st->sample_count < MAX_FAIL_SAMPLES) {
                FailureSample *fs = &st->samples[st->sample_count++];
                fs->line_no = line_no;
                fs->mismatch_pos = first_mismatch;
                fs->expected_break = first_exp;
                fs->actual_break = first_act;
                snprintf(fs->rule_hint, sizeof(fs->rule_hint), "%s", comment);
                size_t k = 0;
                for (const char *q = src; *q && *q != '#' && *q != '\r' && *q != '\n' && k + 1 < sizeof(fs->raw_prefix); q++) {
                    char c = *q;
                    fs->raw_prefix[k++] = (c == '"' || c == '\\') ? '\'' : c;
                }
                fs->raw_prefix[k] = '\0';
            }
        }

        if (ok_u32) {
            st->passed_utf32++;
        } else {
            st->failed_utf32++;
        }
        if (diff_u8_u32) {
            st->utf8_vs_utf32_diff++;
        }
    }

    fclose(fp);
    return 0;
}

static void print_json_suite(FILE *out, const char *name, const TestStats *st, int last)
{
    double rate_u8 = st->total_cases ? (100.0 * (double)st->passed_utf8 / (double)st->total_cases) : 0.0;
    double rate_u32 = st->total_cases ? (100.0 * (double)st->passed_utf32 / (double)st->total_cases) : 0.0;
    fprintf(out, "  \"%s\": {\n", name);
    fprintf(out, "    \"total_cases\": %zu,\n", st->total_cases);
    fprintf(out, "    \"passed_utf8\": %zu,\n", st->passed_utf8);
    fprintf(out, "    \"failed_utf8\": %zu,\n", st->failed_utf8);
    fprintf(out, "    \"pass_rate_utf8_pct\": %.4f,\n", rate_u8);
    fprintf(out, "    \"passed_utf32\": %zu,\n", st->passed_utf32);
    fprintf(out, "    \"failed_utf32\": %zu,\n", st->failed_utf32);
    fprintf(out, "    \"pass_rate_utf32_pct\": %.4f,\n", rate_u32);
    fprintf(out, "    \"utf8_vs_utf32_diff\": %zu,\n", st->utf8_vs_utf32_diff);
    fprintf(out, "    \"false_break_utf8\": %zu,\n", st->false_break_utf8);
    fprintf(out, "    \"missed_break_utf8\": %zu,\n", st->missed_break_utf8);
    fprintf(out, "    \"sample_failures\": [\n");
    for (size_t i = 0; i < st->sample_count; i++) {
        const FailureSample *fs = &st->samples[i];
        fprintf(out,
                "      {\"line\": %d, \"pos\": %d, \"expected\": %d, \"actual\": %d, \"comment\": \"%s\"}%s\n",
                fs->line_no, fs->mismatch_pos, fs->expected_break, fs->actual_break,
                fs->rule_hint, (i + 1 < st->sample_count) ? "," : "");
    }
    fprintf(out, "    ]\n");
    fprintf(out, "  }%s\n", last ? "" : ",");
}

int main(int argc, char **argv)
{
    const char *lang = "";
    const char *pos_args[4] = {NULL, NULL, NULL, NULL};
    int pos_cnt = 0;

    for (int i = 1; i < argc; i++) {
        if (strncmp(argv[i], "--lang=", 7) == 0) {
            lang = argv[i] + 7;
        } else if (pos_cnt < 4) {
            pos_args[pos_cnt++] = argv[i];
        }
    }

    if (pos_cnt < 3) {
        fprintf(stderr, "Usage: %s [--lang=<tag>] <LineBreakTest.txt> <GraphemeBreakTest.txt> <WordBreakTest.txt> [out.json]\n", argv[0]);
        return 2;
    }

    init_linebreak();
    init_graphemebreak();
    init_wordbreak();

    TestStats lb, gb, wb;
    if (run_suite(pos_args[0], TEST_LINE, lang, &lb) != 0) return 1;
    if (run_suite(pos_args[1], TEST_GRAPHEME, lang, &gb) != 0) return 1;
    if (run_suite(pos_args[2], TEST_WORD, lang, &wb) != 0) return 1;

    FILE *out = stdout;
    if (pos_cnt >= 4) {
        out = fopen(pos_args[3], "wb");
        if (!out) {
            fprintf(stderr, "poc_t1_unicode: cannot write %s\n", pos_args[3]);
            return 1;
        }
    }

    fprintf(out, "{\n");
    fprintf(out, "  \"libunibreak_version\": \"%d.%d\",\n", UNIBREAK_VERSION >> 8, UNIBREAK_VERSION & 0xFF);
    fprintf(out, "  \"unicode_test_version\": \"17.0.0\",\n");
    fprintf(out, "  \"lang\": \"%s\",\n", lang);
    print_json_suite(out, "LineBreakTest", &lb, 0);
    print_json_suite(out, "GraphemeBreakTest", &gb, 0);
    print_json_suite(out, "WordBreakTest", &wb, 1);
    fprintf(out, "}\n");

    if (out != stdout) {
        fclose(out);
    }

    printf("LineBreakTest:     %zu / %zu (%.2f%%) [UTF-8], %zu / %zu (%.2f%%) [UTF-32]\n",
           lb.passed_utf8, lb.total_cases, lb.total_cases ? 100.0 * (double)lb.passed_utf8 / (double)lb.total_cases : 0.0,
           lb.passed_utf32, lb.total_cases, lb.total_cases ? 100.0 * (double)lb.passed_utf32 / (double)lb.total_cases : 0.0);
    printf("GraphemeBreakTest: %zu / %zu (%.2f%%) [UTF-8], %zu / %zu (%.2f%%) [UTF-32]\n",
           gb.passed_utf8, gb.total_cases, gb.total_cases ? 100.0 * (double)gb.passed_utf8 / (double)gb.total_cases : 0.0,
           gb.passed_utf32, gb.total_cases, gb.total_cases ? 100.0 * (double)gb.passed_utf32 / (double)gb.total_cases : 0.0);
    printf("WordBreakTest:     %zu / %zu (%.2f%%) [UTF-8], %zu / %zu (%.2f%%) [UTF-32]\n",
           wb.passed_utf8, wb.total_cases, wb.total_cases ? 100.0 * (double)wb.passed_utf8 / (double)wb.total_cases : 0.0,
           wb.passed_utf32, wb.total_cases, wb.total_cases ? 100.0 * (double)wb.passed_utf32 / (double)wb.total_cases : 0.0);
    return 0;
}
