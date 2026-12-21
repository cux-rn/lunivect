/*
 * CodeEditor piece-tree storage benchmark (RFC-0023 §12.2, T5-EXT-01).
 * SPDX-License-Identifier: MIT
 *
 * Opens a 1,000,000-line (~50 MB) buffer and measures single-character insert/delete at the
 * midpoint plus random line lookups against the RFC budget (open <= 1000 ms, edit <= 1 ms).
 */
#include "code_editor_buf.h"
#include "lunivect/core/time.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static double ns_to_ms_(int64_t ns)
{
    return (double)ns / 1000000.0;
}

int main(void)
{
    const uint32_t target_lines = 999999u; /* leaves room for 1 mid-file '\n' -> 1,000,000 lines */
    const char *line = "0123456789abcdefghijklmnopqrstuvwxyz_abcdefghijk\n"; /* 49 bytes/line */
    const size_t line_len = strlen(line);
    const size_t total_bytes = (size_t)(target_lines - 1u) * line_len; /* 1,000,000 lines */
    char *doc;
    size_t i;
    LnvCodeBuf buf;
    LnvCodeHighlightCache hlc;
    int64_t t0, t1, t2, t3, t4, t5, t6, t7;
    uint64_t mid, ls = 0u;
    uint32_t mid_line = 0u;
    double open_ms, ins_ms, del_ms, nl_hl_ms, seek_ms;
    LnvResult r;

    doc = (char *)malloc(total_bytes);
    if (doc == NULL) {
        fprintf(stderr, "bench_code_editor: OOM allocating %.1f MB input\n",
                (double)total_bytes / (1024.0 * 1024.0));
        return 1;
    }
    for (i = 0u; i < (size_t)(target_lines - 1u); ++i) {
        memcpy(doc + i * line_len, line, line_len);
    }

    r = lnv_code_buf_init(&buf, lnv_default_allocator());
    if (r != LNV_OK) {
        free(doc);
        return 1;
    }

    t0 = lnv_time_now_ns();
    r = lnv_code_buf_set_text(&buf, doc, total_bytes);
    t1 = lnv_time_now_ns();
    free(doc);
    if (r != LNV_OK) {
        fprintf(stderr, "bench_code_editor: set_text failed (%d)\n", (int)r);
        lnv_code_buf_destroy(&buf);
        return 1;
    }

    mid = lnv_code_buf_byte_length(&buf) / 2u;
    t2 = lnv_time_now_ns();
    r = lnv_code_buf_replace_range(&buf, mid, mid, "X", 1u);
    t3 = lnv_time_now_ns();
    if (r != LNV_OK) {
        fprintf(stderr, "bench_code_editor: mid insert failed (%d)\n", (int)r);
        lnv_code_buf_destroy(&buf);
        return 1;
    }

    t4 = lnv_time_now_ns();
    r = lnv_code_buf_replace_range(&buf, mid, mid + 1u, "", 0u);
    t5 = lnv_time_now_ns();
    if (r != LNV_OK) {
        fprintf(stderr, "bench_code_editor: mid delete failed (%d)\n", (int)r);
        lnv_code_buf_destroy(&buf);
        return 1;
    }

    r = lnv_code_hl_cache_init(&hlc, lnv_default_allocator());
    if (r != LNV_OK || lnv_code_hl_cache_resize(&hlc, lnv_code_buf_line_count(&buf)) != LNV_OK ||
        lnv_code_buf_offset_to_line(&buf, mid, &mid_line) != LNV_OK) {
        fprintf(stderr, "bench_code_editor: hl_cache setup failed\n");
        lnv_code_hl_cache_destroy(&hlc);
        lnv_code_buf_destroy(&buf);
        return 1;
    }
    t6 = lnv_time_now_ns();
    r = lnv_code_buf_replace_range(&buf, mid, mid, "\n", 1u);
    if (r == LNV_OK) {
        r = lnv_code_hl_cache_apply_edit(&hlc, mid_line, 1u, 2u,
                                         target_lines, target_lines + 1u);
    }
    t7 = lnv_time_now_ns();
    lnv_code_hl_cache_destroy(&hlc);
    if (r != LNV_OK) {
        fprintf(stderr, "bench_code_editor: mid newline+hl_cache failed (%d)\n", (int)r);
        lnv_code_buf_destroy(&buf);
        return 1;
    }

    open_ms = ns_to_ms_(t1 - t0);
    ins_ms = ns_to_ms_(t3 - t2);
    del_ms = ns_to_ms_(t5 - t4);
    nl_hl_ms = ns_to_ms_(t7 - t6);

    t0 = lnv_time_now_ns();
    for (i = 0u; i < 1000u; ++i) {
        uint32_t ln = (uint32_t)((i * 997u) % target_lines);
        if (lnv_code_buf_line_start(&buf, ln, &ls) != LNV_OK) {
            lnv_code_buf_destroy(&buf);
            return 1;
        }
    }
    t1 = lnv_time_now_ns();
    seek_ms = ns_to_ms_(t1 - t0);

    printf("bench_code_editor: lines=%u bytes=%.2f MiB open=%.3f ms mid_insert=%.3f ms "
           "mid_delete=%.3f ms mid_nl_hl=%.3f ms line_seek_1000=%.3f ms\n",
           lnv_code_buf_line_count(&buf),
           (double)lnv_code_buf_byte_length(&buf) / (1024.0 * 1024.0),
           open_ms, ins_ms, del_ms, nl_hl_ms, seek_ms);

    lnv_code_buf_destroy(&buf);
    if (open_ms > 1000.0 || ins_ms > 1.0 || del_ms > 1.0 || nl_hl_ms > 1.0) {
        fprintf(stderr, "bench_code_editor: EXCEEDED RFC-0023 §12.2 budget\n");
        return 2;
    }
    return 0;
}
