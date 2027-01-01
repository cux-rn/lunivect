/*
 * Lunivect Layout benchmark B-LAYOUT-PARSE (T3-VAL-01 / T3-BENCH-03, 02-compiler-pipeline.md §9):
 *   1. Single-threaded parse + semantic analysis of a 10,000-line `.lnvl` document (target <= 20 ms Release);
 *   2. `.lnvlb` binary load + UI instantiation of a 1,000-node document (target <= 5 ms Release).
 * SPDX-License-Identifier: MIT
 */
#include "lunivect/layout.h"
#include "lnvl_binary.h"
#include "lnvl_sema.h"
#include "lnvl_syntax.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static bool bench_addf_(char *buf, size_t cap, size_t *pos, const char *fmt, ...) LNV_PRINTF_FORMAT(4, 5);
static bool bench_addf_(char *buf, size_t cap, size_t *pos, const char *fmt, ...)
{
    const size_t at = *pos;
    const size_t room = at < cap ? cap - at : 0u;
    va_list args;
    int n;
    if (buf == NULL || room == 0u) return false;
    va_start(args, fmt);
    n = vsnprintf(buf + at, room, fmt, args);
    va_end(args);
    if (n < 0 || (size_t)n >= room) {
        buf[at] = '\0';
        return false;
    }
    *pos = at + (size_t)n;
    return true;
}

static char *generate_lines_lnvl_(uint32_t target_lines, size_t *out_len)
{
    size_t cap = (size_t)target_lines * 96u + 4096u;
    char *buf = (char *)malloc(cap);
    size_t pos = 0u;
    uint32_t line = 0u;
    uint32_t row_idx = 0u;
    if (buf == NULL) return NULL;

    if (!bench_addf_(buf, cap, &pos,
                     "--! lnvl 1\n"
                     "{ Column;\n"
                     "    id = \"benchRoot\";\n"
                     "    gap = 4;\n")) {
        free(buf);
        return NULL;
    }
    line = 4u;

    /* Each block emits 8 lines: realistic mix of Row, Text, Button, Slider, bind & styles. */
    while (line + 8u < target_lines) {
        if (!bench_addf_(buf, cap, &pos,
                         "    { Row;\n"
                         "        gap = 8;\n"
                         "        padding = { 4, 8, 4, 8 };\n"
                         "        { Text; text = \"Track #%u\"; width = 180; };\n"
                         "        { Text; text = bind \"fmt('{0} ms', elapsed)\"; };\n"
                         "        { Button; text = \"Play\"; };\n"
                         "        { Slider; min = 0; max = 100; value = 50; };\n"
                         "    };\n",
                         (unsigned)row_idx)) {
            free(buf);
            return NULL;
        }
        row_idx++;
        line += 8u;
    }
    while (line + 1u < target_lines) {
        if (!bench_addf_(buf, cap, &pos, "    { Text; text = \"Pad %u\"; };\n", (unsigned)line)) {
            free(buf);
            return NULL;
        }
        line++;
    }
    if (!bench_addf_(buf, cap, &pos, "}\n")) {
        free(buf);
        return NULL;
    }
    *out_len = pos;
    return buf;
}

static char *generate_nodes_lnvl_(uint32_t target_nodes, size_t *out_len)
{
    /* 1 root Column + N*(Row + Text) + optional trailing Text = target_nodes. */
    uint32_t pairs = (target_nodes > 1u) ? ((target_nodes - 1u) / 2u) : 0u;
    uint32_t rem = (target_nodes > 1u) ? ((target_nodes - 1u) % 2u) : 0u;
    size_t cap = (size_t)target_nodes * 80u + 1024u;
    char *buf = (char *)malloc(cap);
    size_t pos = 0u;
    uint32_t i;
    if (buf == NULL) return NULL;

    if (!bench_addf_(buf, cap, &pos, "--! lnvl 1\n{ Column; id = \"root\";\n")) {
        free(buf);
        return NULL;
    }
    for (i = 0u; i < pairs; ++i) {
        if (!bench_addf_(buf, cap, &pos, "  { Row; gap = 6; { Text; text = \"Row %u\"; }; };\n", (unsigned)i)) {
            free(buf);
            return NULL;
        }
    }
    if (rem > 0u) {
        if (!bench_addf_(buf, cap, &pos, "  { Text; text = \"Footer\"; };\n")) {
            free(buf);
            return NULL;
        }
    }
    if (!bench_addf_(buf, cap, &pos, "}\n")) {
        free(buf);
        return NULL;
    }
    *out_len = pos;
    return buf;
}

int main(int argc, char **argv)
{
    uint32_t lines = 10000u;
    uint32_t nodes = 1000u;
    uint32_t rounds = 10u;
    uint32_t warmup = 2u;
    const char *csv_path = NULL;
    FILE *csv = NULL;
    bool breakdown = false;
    int i;

    char *big_src = NULL;
    size_t big_len = 0u;
    char *inst_src = NULL;
    size_t inst_len = 0u;
    uint8_t *bin_bytes = NULL;
    size_t bin_len = 0u;
    const LnvAllocator *al = lnv_default_allocator();
    LnvContext *ctx = NULL;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvUi *ui = NULL;
    uint32_t r_idx;

    for (i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--lines") == 0 && i + 1 < argc) lines = (uint32_t)strtoul(argv[++i], NULL, 10);
        else if (strcmp(argv[i], "--nodes") == 0 && i + 1 < argc) nodes = (uint32_t)strtoul(argv[++i], NULL, 10);
        else if (strcmp(argv[i], "--rounds") == 0 && i + 1 < argc) rounds = (uint32_t)strtoul(argv[++i], NULL, 10);
        else if (strcmp(argv[i], "--warmup") == 0 && i + 1 < argc) warmup = (uint32_t)strtoul(argv[++i], NULL, 10);
        else if (strcmp(argv[i], "--csv") == 0 && i + 1 < argc) csv_path = argv[++i];
        else if (strcmp(argv[i], "--breakdown") == 0) breakdown = true;
    }
    if (lines < 100u) lines = 100u;
    if (nodes < 10u) nodes = 10u;
    if (rounds < 1u) rounds = 1u;

    big_src = generate_lines_lnvl_(lines, &big_len);
    inst_src = generate_nodes_lnvl_(nodes, &inst_len);
    if (big_src == NULL || inst_src == NULL) {
        fprintf(stderr, "bench-layout-parse: out of memory generating inputs\n");
        free(big_src);
        free(inst_src);
        return 1;
    }

    /* Pre-compile the N-node `.lnvlb` binary for Phase 2 (load + instantiate). */
    {
        LnvlCst *cst = NULL;
        LnvlSemaDoc *sdoc = NULL;
        LnvlSemaDiagList *diags = NULL;
        LnvResult res = lnvl_parse(al, inst_src, inst_len, LNVL_PARSE_DEFAULT, &cst);
        if (res != LNV_OK) {
            fprintf(stderr, "bench-layout-parse: lnvl_parse failed (%d)\n", (int)res);
            return 1;
        }
        res = lnvl_sema_analyze(al, cst, NULL, &sdoc, &diags);
        lnvl_sema_diag_list_destroy(diags);
        lnvl_cst_destroy(cst);
        if (res != LNV_OK) {
            fprintf(stderr, "bench-layout-parse: lnvl_sema_analyze failed (%d)\n", (int)res);
            return 1;
        }
        res = lnvl_binary_encode(sdoc, true, al, &bin_bytes, &bin_len);
        lnvl_sema_doc_destroy(sdoc);
        if (res != LNV_OK) {
            fprintf(stderr, "bench-layout-parse: lnvl_binary_encode failed (%d)\n", (int)res);
            return 1;
        }
    }

    if (lnv_context_create(&cd, &ctx) != LNV_OK ||
        lnv_ui_create(ctx, NULL, &ui) != LNV_OK ||
        lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) != LNV_OK) {
        fprintf(stderr, "bench-layout-parse: failed to initialize LnvUi\n");
        return 1;
    }

    if (csv_path != NULL) {
        csv = fopen(csv_path, "wb");
        if (csv == NULL) {
            fprintf(stderr, "bench-layout-parse: cannot open csv '%s'\n", csv_path);
            return 1;
        }
        fprintf(csv, "phase,round,elapsed_ms,input_bytes\n");
    }

    /* Phase 1: 10,000-line `.lnvl` parse + semantic analysis. */
    {
        double sum_ms = 0.0, max_ms = 0.0, sum_parse_ms = 0.0, sum_sema_ms = 0.0;
        for (r_idx = 0u; r_idx < warmup + rounds; ++r_idx) {
            LnvlCst *cst = NULL;
            LnvlSemaDoc *sdoc = NULL;
            LnvlSemaDiagList *diags = NULL;
            int64_t t0 = lnv_time_now_ns();
            LnvResult r1 = lnvl_parse(al, big_src, big_len, LNVL_PARSE_DEFAULT, &cst);
            int64_t tm = lnv_time_now_ns();
            LnvResult r2 = (r1 == LNV_OK) ? lnvl_sema_analyze(al, cst, NULL, &sdoc, &diags) : r1;
            int64_t t1 = lnv_time_now_ns();
            double ms = (double)(t1 - t0) / 1e6;
            lnvl_sema_diag_list_destroy(diags);
            lnvl_sema_doc_destroy(sdoc);
            lnvl_cst_destroy(cst);
            if (r2 != LNV_OK) {
                fprintf(stderr, "bench-layout-parse: parse+sema failed (%d)\n", (int)r2);
                return 1;
            }
            if (r_idx >= warmup) {
                sum_ms += ms;
                sum_parse_ms += (double)(tm - t0) / 1e6;
                sum_sema_ms += (double)(t1 - tm) / 1e6;
                if (ms > max_ms) max_ms = ms;
                if (csv != NULL) {
                    fprintf(csv, "parse_sema,%u,%.4f,%zu\n", (unsigned)(r_idx - warmup), ms, big_len);
                }
            }
        }
        printf("B-LAYOUT-PARSE parse_sema (%u lines, %zu B): mean=%.3f ms max=%.3f ms (n=%u)\n",
               (unsigned)lines, big_len, sum_ms / (double)rounds, max_ms, (unsigned)rounds);
        if (breakdown) {
            printf("  breakdown: parse=%.3f ms  sema=%.3f ms\n",
                   sum_parse_ms / (double)rounds, sum_sema_ms / (double)rounds);
        }
    }

    /* Phase 2: 1,000-node `.lnvlb` load + UI instantiation. */
    {
        double sum_ms = 0.0, max_ms = 0.0;
        for (r_idx = 0u; r_idx < warmup + rounds; ++r_idx) {
            LnvLayoutDoc *doc = NULL;
            LnvLayoutInstance *inst = NULL;
            int64_t t0 = lnv_time_now_ns();
            LnvResult r1 = lnv_layout_load_binary(ctx, bin_bytes, bin_len, NULL, &doc, NULL);
            LnvResult r2 = (r1 == LNV_OK) ? lnv_layout_instantiate(ui, doc, NULL, &inst) : r1;
            int64_t t1 = lnv_time_now_ns();
            double ms = (double)(t1 - t0) / 1e6;
            lnv_layout_instance_destroy(inst);
            lnv_layout_doc_release(doc);
            if (r2 != LNV_OK) {
                fprintf(stderr, "bench-layout-parse: load_binary+instantiate failed (%d)\n", (int)r2);
                return 1;
            }
            if (r_idx >= warmup) {
                sum_ms += ms;
                if (ms > max_ms) max_ms = ms;
                if (csv != NULL) {
                    fprintf(csv, "lnvlb_instantiate,%u,%.4f,%zu\n", (unsigned)(r_idx - warmup), ms, bin_len);
                }
            }
        }
        printf("B-LAYOUT-PARSE lnvlb_instantiate (%u nodes, %zu B): mean=%.3f ms max=%.3f ms (n=%u)\n",
               (unsigned)nodes, bin_len, sum_ms / (double)rounds, max_ms, (unsigned)rounds);
    }

    if (csv != NULL) fclose(csv);
    lnv_ui_destroy(ui);
    lnv_context_destroy(ctx);
    lnv_free(al, bin_bytes, bin_len, 1u);
    free(inst_src);
    free(big_src);
    return 0;
}
