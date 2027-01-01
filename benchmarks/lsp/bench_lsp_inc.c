/*
 * Lunivect Phase 4 benchmark B-LSP-INC (T4-BENCH-04, phase4-taskbook.md §4):
 *   10,000-line `.lnvl` document opened in lnvl-ls (`lnvl_ls_core`), followed by incremental
 *   single-character `textDocument/didChange` edits measuring full parse + semantic analysis +
 *   `textDocument/publishDiagnostics` JSON-RPC emission latency (Release target <= 20 ms).
 * SPDX-License-Identifier: MIT
 */
#include "lnvl_lsp_server.h"
#include "lunivect/core/time.h"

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

static char *generate_lnvl_doc_(uint32_t target_lines, size_t *out_len, uint32_t *out_edit_line)
{
    size_t cap = (size_t)target_lines * 96u + 4096u;
    char *buf = (char *)malloc(cap);
    size_t pos = 0u;
    uint32_t line = 0u;
    uint32_t row_idx = 0u;
    uint32_t mid_line = target_lines / 2u;
    uint32_t chosen_line = 5u;
    if (buf == NULL) return NULL;

    if (!bench_addf_(buf, cap, &pos,
                     "--! lnvl 1\n"
                     "{ Column;\n"
                     "    id = \"lspBenchRoot\";\n"
                     "    gap = 4;\n")) {
        free(buf);
        return NULL;
    }
    line = 4u;

    while (line + 8u < target_lines) {
        if (line <= mid_line && mid_line < line + 8u) {
            /* Line index (0-based) of `        gap = 8;\n` inside this Row block. */
            chosen_line = line + 1u;
        }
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
    *out_edit_line = chosen_line;
    return buf;
}

static bool append_json_escaped_(LnvStrBuf *sb, const char *s, size_t len)
{
    size_t i;
    for (i = 0u; i < len; ++i) {
        unsigned char c = (unsigned char)s[i];
        if (c == '"') {
            if (lnv_strbuf_append_cstr(sb, "\\\"") != LNV_OK) return false;
        } else if (c == '\\') {
            if (lnv_strbuf_append_cstr(sb, "\\\\") != LNV_OK) return false;
        } else if (c == '\n') {
            if (lnv_strbuf_append_cstr(sb, "\\n") != LNV_OK) return false;
        } else if (c == '\r') {
            if (lnv_strbuf_append_cstr(sb, "\\r") != LNV_OK) return false;
        } else if (c == '\t') {
            if (lnv_strbuf_append_cstr(sb, "\\t") != LNV_OK) return false;
        } else {
            char ch = (char)c;
            LnvStr one = { &ch, 1u };
            if (lnv_strbuf_append(sb, one) != LNV_OK) return false;
        }
    }
    return true;
}

static int cmp_double_(const void *a, const void *b)
{
    double da = *(const double *)a;
    double db = *(const double *)b;
    return (da < db) ? -1 : ((da > db) ? 1 : 0);
}

int main(int argc, char **argv)
{
    uint32_t lines = 10000u;
    uint32_t warmup = 10u;
    uint32_t edits = 200u;
    const char *csv_path = NULL;
    FILE *csv = NULL;
    int i;

    const LnvAllocator *al = lnv_default_allocator();
    LnvlLspServer *srv = NULL;
    LnvStrBuf out_buf;
    LnvlRpcWriter writer;
    char *doc_src = NULL;
    size_t doc_len = 0u;
    uint32_t edit_line = 5u;
    double open_ms = 0.0;
    double *samples = NULL;
    uint32_t total_iters, iter;

    for (i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--lines") == 0 && i + 1 < argc) lines = (uint32_t)strtoul(argv[++i], NULL, 10);
        else if (strcmp(argv[i], "--warmup") == 0 && i + 1 < argc) warmup = (uint32_t)strtoul(argv[++i], NULL, 10);
        else if (strcmp(argv[i], "--edits") == 0 && i + 1 < argc) edits = (uint32_t)strtoul(argv[++i], NULL, 10);
        else if (strcmp(argv[i], "--csv") == 0 && i + 1 < argc) csv_path = argv[++i];
    }
    if (lines < 100u) lines = 100u;
    if (edits < 1u) edits = 1u;

    doc_src = generate_lnvl_doc_(lines, &doc_len, &edit_line);
    samples = (double *)malloc((size_t)edits * sizeof(double));
    if (doc_src == NULL || samples == NULL) {
        fprintf(stderr, "bench-lsp-inc: out of memory\n");
        free(doc_src);
        free(samples);
        return 1;
    }

    if (lnvl_lsp_server_create(al, &srv) != LNV_OK) {
        fprintf(stderr, "bench-lsp-inc: lnvl_lsp_server_create failed\n");
        free(doc_src);
        free(samples);
        return 1;
    }
    lnv_strbuf_init(&out_buf, al);
    writer = lnvl_rpc_strbuf_writer(&out_buf);

    /* 1. initialize + initialized */
    {
        const char *init_msg =
            "{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"initialize\",\"params\":"
            "{\"capabilities\":{\"general\":{\"positionEncodings\":[\"utf-8\"]}}}}";
        const char *inited_msg =
            "{\"jsonrpc\":\"2.0\",\"method\":\"initialized\",\"params\":{}}";
        if (lnvl_lsp_server_handle_message(srv, init_msg, strlen(init_msg), &writer) != LNV_OK ||
            lnvl_lsp_server_handle_message(srv, inited_msg, strlen(inited_msg), &writer) != LNV_OK) {
            fprintf(stderr, "bench-lsp-inc: initialize failed\n");
            goto fail;
        }
    }

    /* 2. textDocument/didOpen (10,000-line document) */
    {
        LnvStrBuf open_msg;
        int64_t t0, t1;
        lnv_strbuf_init(&open_msg, al);
        if (lnv_strbuf_append_cstr(&open_msg,
                "{\"jsonrpc\":\"2.0\",\"method\":\"textDocument/didOpen\",\"params\":{\"textDocument\":{"
                "\"uri\":\"file:///bench/large.lnvl\",\"languageId\":\"lnvl\",\"version\":1,\"text\":\"") != LNV_OK ||
            !append_json_escaped_(&open_msg, doc_src, doc_len) ||
            lnv_strbuf_append_cstr(&open_msg, "\"}}}") != LNV_OK) {
            lnv_strbuf_destroy(&open_msg);
            fprintf(stderr, "bench-lsp-inc: OOM building didOpen\n");
            goto fail;
        }
        lnv_strbuf_clear(&out_buf);
        t0 = lnv_time_now_ns();
        if (lnvl_lsp_server_handle_message(srv, open_msg.data, open_msg.len, &writer) != LNV_OK) {
            lnv_strbuf_destroy(&open_msg);
            fprintf(stderr, "bench-lsp-inc: didOpen failed\n");
            goto fail;
        }
        t1 = lnv_time_now_ns();
        open_ms = (double)(t1 - t0) / 1e6;
        lnv_strbuf_destroy(&open_msg);
    }

    if (csv_path != NULL) {
        csv = fopen(csv_path, "wb");
        if (csv == NULL) {
            fprintf(stderr, "bench-lsp-inc: cannot open %s\n", csv_path);
            goto fail;
        }
        fprintf(csv, "edit,edit_ms,open_ms,reused_green_nodes,reused_tokens,diag_bytes\n");
    }

    /* 3. Warm-up + measured incremental single-character edits on `        gap = 8;` (col 14..15). */
    total_iters = warmup + edits;
    for (iter = 0u; iter < total_iters; ++iter) {
        char msg[512];
        char digit = (char)('1' + (iter % 9u));
        int version = (int)(iter + 2u);
        int n = snprintf(msg, sizeof(msg),
                         "{\"jsonrpc\":\"2.0\",\"method\":\"textDocument/didChange\",\"params\":{"
                         "\"textDocument\":{\"uri\":\"file:///bench/large.lnvl\",\"version\":%d},"
                         "\"contentChanges\":[{\"range\":{\"start\":{\"line\":%u,\"character\":14},"
                         "\"end\":{\"line\":%u,\"character\":15}},\"text\":\"%c\"}]}}",
                         version, (unsigned)edit_line, (unsigned)edit_line, digit);
        int64_t t0, t1;
        LnvlLspServerStats st;

        if (n < 0 || (size_t)n >= sizeof(msg)) {
            fprintf(stderr, "bench-lsp-inc: didChange message truncated at iter %u\n", (unsigned)iter);
            goto fail;
        }
        lnv_strbuf_clear(&out_buf);
        t0 = lnv_time_now_ns();
        if (lnvl_lsp_server_handle_message(srv, msg, (size_t)n, &writer) != LNV_OK) {
            fprintf(stderr, "bench-lsp-inc: didChange failed at iter %u\n", (unsigned)iter);
            goto fail;
        }
        t1 = lnv_time_now_ns();

        if (out_buf.len == 0u || strstr(out_buf.data, "publishDiagnostics") == NULL) {
            fprintf(stderr, "bench-lsp-inc: missing publishDiagnostics at iter %u\n", (unsigned)iter);
            goto fail;
        }
        lnvl_lsp_server_stats(srv, &st);

        if (iter >= warmup) {
            uint32_t idx = iter - warmup;
            double ms = (double)(t1 - t0) / 1e6;
            samples[idx] = ms;
            if (csv != NULL) {
                fprintf(csv, "%u,%.6f,%.6f,%u,%u,%llu\n",
                        (unsigned)idx, ms, open_ms,
                        (unsigned)st.last_inc_stats.cst_reused_green_nodes,
                        (unsigned)(st.last_inc_stats.lex_reused_prefix_tokens +
                                   st.last_inc_stats.lex_reused_suffix_tokens),
                        (unsigned long long)out_buf.len);
            }
        }
    }

    if (csv != NULL) fclose(csv);

    {
        double p50, p99;
        qsort(samples, edits, sizeof(double), cmp_double_);
        p50 = samples[edits / 2u];
        p99 = samples[(size_t)((double)(edits - 1u) * 0.99)];
        printf("B-LSP-INC: lines=%u bytes=%llu edits=%u open_ms=%.3f p50_ms=%.3f p99_ms=%.3f\n",
               (unsigned)lines, (unsigned long long)doc_len, (unsigned)edits, open_ms, p50, p99);
    }

    lnv_strbuf_destroy(&out_buf);
    lnvl_lsp_server_destroy(srv);
    free(doc_src);
    free(samples);
    return 0;

fail:
    if (csv != NULL) fclose(csv);
    lnv_strbuf_destroy(&out_buf);
    lnvl_lsp_server_destroy(srv);
    free(doc_src);
    free(samples);
    return 1;
}
