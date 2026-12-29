/*
 * Lunivect Layout v1 LSP core unit tests (T4-LSP-01, ADR-0017 §2.3):
 *   - The JSON reader with its default limits (exact int64 IDs, UTF-16 surrogates, depth)
 *   - LSP 3.17 positionEncoding (utf-8 vs utf-16, emoji & CJK & CRLF round-trips)
 *   - Content-Length framing & untrusted header limit enforcement
 *   - LnvlLspServer lifecycle, incremental didChange, Quick Fix codeAction, formatting, zero leak
 *   - 10,000-line incremental edit CST reuse & non-sanitizer Release regression guard (<= 200 ms)
 * SPDX-License-Identifier: MIT
 */
#include "lnv_test.h"

#include "lnvl_lsp_pos.h"
#include "lnvl_lsp_rpc.h"
#include "lnvl_lsp_server.h"

#include <limits.h>
#include <locale.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

static LnvResult append_json_string_(LnvStrBuf *b, const char *s, size_t len)
{
    LnvJsonWriter w;
    LnvResult r = lnv_json_writer_init(&w, b, 0u);
    if (r != LNV_OK) return r;
    (void)lnv_json_write_string_n(&w, lnv_str_make(s, len));
    return lnv_json_writer_finish(&w);
}

static double json_f64_(const LnvJsonValue *v)
{
    double d = 0.0;
    (void)lnv_json_get_f64(v, &d);
    return d;
}

static void test_json_rfc8259(void)
{
    LnvTrackingAllocator tr;
    const LnvAllocator *al;
    LnvJsonDoc *doc = NULL;
    LnvAllocStats st;

    lnv_tracking_allocator_init(&tr, NULL);
    al = &tr.iface;

    /* 1. Exact int64_t parsing above 2^53 (must NOT lose precision via double) */
    {
        const char *js = "{\"id\":9007199254740993,\"neg\":-9007199254740993,"
                         "\"max\":9223372036854775807,\"min\":-9223372036854775808,"
                         "\"dbl\":1.5,\"emoji\":\"\\uD83D\\uDE00\",\"ok\":true,\"n\":null}";
        int64_t v = 0;
        LnvStr es;
        bool b = false;

        LNV_REQUIRE(lnv_json_parse(al, js, strlen(js), NULL, &doc, NULL) == LNV_OK);
        LNV_CHECK(lnv_json_get_i64(lnv_json_find(lnv_json_root(doc), "id"), &v) == LNV_OK);
        LNV_CHECK(v == INT64_C(9007199254740993));
        LNV_CHECK(lnv_json_get_i64(lnv_json_find(lnv_json_root(doc), "neg"), &v) == LNV_OK);
        LNV_CHECK(v == INT64_C(-9007199254740993));
        LNV_CHECK(lnv_json_get_i64(lnv_json_find(lnv_json_root(doc), "max"), &v) == LNV_OK);
        LNV_CHECK(v == INT64_MAX);
        LNV_CHECK(lnv_json_get_i64(lnv_json_find(lnv_json_root(doc), "min"), &v) == LNV_OK);
        LNV_CHECK(v == INT64_MIN);
        LNV_CHECK(lnv_json_type(lnv_json_find(lnv_json_root(doc), "dbl")) == LNV_JSON_DOUBLE);
        LNV_CHECK(lnv_json_get_bool(lnv_json_find(lnv_json_root(doc), "ok"), &b) == LNV_OK && b);
        LNV_CHECK(lnv_json_type(lnv_json_find(lnv_json_root(doc), "n")) == LNV_JSON_NULL);

        /* \uD83D\uDE00 -> UTF-8 F0 9F 98 80 (U+1F600 GRINNING FACE) */
        LNV_CHECK(lnv_json_get_string(lnv_json_find(lnv_json_root(doc), "emoji"), &es) == LNV_OK);
        LNV_CHECK_EQ_INT(es.len, 4u);
        LNV_CHECK(es.len == 4u && memcmp(es.ptr, "\xF0\x9F\x98\x80", 4u) == 0);
        lnv_json_doc_destroy(doc);
    }

    /* 2. Strict rejections: unpaired surrogates, leading zero, control char, invalid UTF-8, trailing */
    {
        const char *bad_cases[] = {
            "\"\\uD83D\"",            /* lone high surrogate */
            "\"\\uDE00\"",            /* lone low surrogate */
            "\"\\uD83D\\u0041\"",     /* high surrogate + non-low */
            "\"\\uD83Dabc\"",         /* high surrogate + non-escape */
            "01",                     /* leading zero */
            "+1",                     /* leading plus */
            "1.",                     /* trailing dot */
            "\"a\nb\"",               /* raw control char */
            "{} []",                  /* trailing garbage */
            ""                        /* empty */
        };
        size_t i;
        for (i = 0u; i < sizeof(bad_cases) / sizeof(bad_cases[0]); i++) {
            LNV_CHECK(lnv_json_parse(al, bad_cases[i], strlen(bad_cases[i]), NULL, &doc, NULL) == LNV_ERR_PARSE);
        }
        /* Invalid UTF-8 byte sequence */
        {
            const char bad_utf8[] = "\"\xFF\"";
            LNV_CHECK(lnv_json_parse(al, bad_utf8, 3u, NULL, &doc, NULL) == LNV_ERR_PARSE);
        }
    }

    /* 3. Nesting depth limit (> 64 must return LNV_ERR_LIMIT_EXCEEDED) */
    {
        char deep[160];
        uint32_t i;
        for (i = 0u; i < 65u; i++) deep[i] = '[';
        for (i = 0u; i < 65u; i++) deep[65u + i] = ']';
        deep[130u] = '\0';
        LNV_CHECK_EQ_INT(lnv_json_parse(al, deep, 130u, NULL, &doc, NULL), LNV_ERR_LIMIT_EXCEEDED);

        /* Depth 64 must succeed. */
        for (i = 0u; i < 64u; i++) deep[i] = '[';
        for (i = 0u; i < 64u; i++) deep[64u + i] = ']';
        deep[128u] = '\0';
        LNV_CHECK_EQ_INT(lnv_json_parse(al, deep, 128u, NULL, &doc, NULL), LNV_OK);
        lnv_json_doc_destroy(doc);
    }

    lnv_tracking_allocator_stats(&tr, &st);
    LNV_CHECK_EQ_INT(st.live_bytes, 0u);
    lnv_tracking_allocator_destroy(&tr);
}

static void test_position_encoding_emoji(void)
{
    LnvTrackingAllocator tr;
    const LnvAllocator *al;
    LnvlLineIndex idx;
    LnvAllocStats st;

    /* Line 0: "a" (1B/1u16) + "中" (3B/1u16) + "😀" (4B/2u16) + "z" (1B/1u16) + "\r\n"
     * Byte offsets on line 0: 'a'=0, '中'=1, '😀'=4, 'z'=8, '\r'=9, '\n'=10
     * Line 1 starts at byte 11: "ok" */
    const char *src = "a\xE4\xB8\xAD\xF0\x9F\x98\x80z\r\nok";
    size_t len = strlen(src);
    LnvlLspPos p;

    lnv_tracking_allocator_init(&tr, NULL);
    al = &tr.iface;
    lnvl_line_index_init(&idx, al);
    LNV_REQUIRE(lnvl_line_index_build(&idx, src, len) == LNV_OK);
    LNV_CHECK_EQ_INT(idx.count, 2u);

    /* Byte 8 ('z') -> UTF-8 col 8, UTF-16 col 1 + 1 + 2 = 4 */
    p = lnvl_line_index_offset_to_pos(&idx, src, len, LNVL_POS_UTF8, 8u);
    LNV_CHECK_EQ_INT(p.line, 0u);
    LNV_CHECK_EQ_INT(p.character, 8u);

    p = lnvl_line_index_offset_to_pos(&idx, src, len, LNVL_POS_UTF16, 8u);
    LNV_CHECK_EQ_INT(p.line, 0u);
    LNV_CHECK_EQ_INT(p.character, 4u);

    /* Reverse round-trips */
    LNV_CHECK_EQ_INT(lnvl_line_index_pos_to_offset(&idx, src, len, LNVL_POS_UTF8,  (LnvlLspPos){0u, 8u}), 8u);
    LNV_CHECK_EQ_INT(lnvl_line_index_pos_to_offset(&idx, src, len, LNVL_POS_UTF16, (LnvlLspPos){0u, 4u}), 8u);
    LNV_CHECK_EQ_INT(lnvl_line_index_pos_to_offset(&idx, src, len, LNVL_POS_UTF16, (LnvlLspPos){0u, 2u}), 4u);
    /* Mid-surrogate (UTF-16 col 3 inside 😀) snaps to start of 😀 (byte 4), never splits UTF-8! */
    LNV_CHECK_EQ_INT(lnvl_line_index_pos_to_offset(&idx, src, len, LNVL_POS_UTF16, (LnvlLspPos){0u, 3u}), 4u);
    /* Line 1 offset */
    p = lnvl_line_index_offset_to_pos(&idx, src, len, LNVL_POS_UTF16, 12u);
    LNV_CHECK_EQ_INT(p.line, 1u);
    LNV_CHECK_EQ_INT(p.character, 1u);
    LNV_CHECK_EQ_INT(lnvl_line_index_pos_to_offset(&idx, src, len, LNVL_POS_UTF16, (LnvlLspPos){1u, 1u}), 12u);

    lnvl_line_index_destroy(&idx);
    lnv_tracking_allocator_stats(&tr, &st);
    LNV_CHECK_EQ_INT(st.live_bytes, 0u);
    lnv_tracking_allocator_destroy(&tr);
}

static void test_rpc_framing(void)
{
    LnvTrackingAllocator tr;
    const LnvAllocator *al;
    LnvAllocStats st;

    lnv_tracking_allocator_init(&tr, NULL);
    al = &tr.iface;

    /* Valid frame with extra header + case-insensitive Content-Length */
    {
        const char *wire = "Content-Type: application/vscode-jsonrpc; charset=utf-8\r\n"
                           "content-length: 11\r\n\r\n{\"a\":12345}";
        LnvlRpcMemIn mem = { wire, strlen(wire), 0u };
        LnvlRpcReader rd = lnvl_rpc_mem_reader(&mem);
        char *body = NULL;
        size_t blen = 0u;
        LNV_CHECK_EQ_INT(lnvl_rpc_read_frame(al, &rd, &body, &blen), LNVL_RPC_READ_OK);
        LNV_CHECK_EQ_INT(blen, 11u);
        LNV_CHECK(body != NULL && strcmp(body, "{\"a\":12345}") == 0);
        lnv_free(al, body, blen + 1u, 1u);
        LNV_CHECK_EQ_INT(lnvl_rpc_read_frame(al, &rd, &body, &blen), LNVL_RPC_READ_EOF);
    }

    /* Conflicting duplicate Content-Length must fail */
    {
        const char *wire = "Content-Length: 2\r\nContent-Length: 3\r\n\r\n{}";
        LnvlRpcMemIn mem = { wire, strlen(wire), 0u };
        LnvlRpcReader rd = lnvl_rpc_mem_reader(&mem);
        char *body = NULL;
        size_t blen = 0u;
        LNV_CHECK_EQ_INT(lnvl_rpc_read_frame(al, &rd, &body, &blen), LNVL_RPC_READ_BAD_HEADER);
    }

    /* Over-limit Content-Length (> 16 MiB) must fail cleanly without allocating */
    {
        const char *wire = "Content-Length: 99999999\r\n\r\n";
        LnvlRpcMemIn mem = { wire, strlen(wire), 0u };
        LnvlRpcReader rd = lnvl_rpc_mem_reader(&mem);
        char *body = NULL;
        size_t blen = 0u;
        LNV_CHECK_EQ_INT(lnvl_rpc_read_frame(al, &rd, &body, &blen), LNVL_RPC_READ_LIMIT);
    }

    lnv_tracking_allocator_stats(&tr, &st);
    LNV_CHECK_EQ_INT(st.live_bytes, 0u);
    lnv_tracking_allocator_destroy(&tr);
}

static bool extract_last_frame_(const LnvAllocator *alloc, const LnvStrBuf *wire,
                                LnvJsonDoc **out_doc, uint32_t *out_frame_count)
{
    LnvlRpcMemIn mem = { lnv_strbuf_cstr(wire), wire->len, 0u };
    LnvlRpcReader rd = lnvl_rpc_mem_reader(&mem);
    char *last = NULL;
    size_t last_len = 0u;
    uint32_t count = 0u;
    for (;;) {
        char *body = NULL;
        size_t blen = 0u;
        LnvlRpcReadStatus st = lnvl_rpc_read_frame(alloc, &rd, &body, &blen);
        if (st != LNVL_RPC_READ_OK) break;
        if (last != NULL) lnv_free(alloc, last, last_len + 1u, 1u);
        last = body;
        last_len = blen;
        count++;
    }
    if (out_frame_count != NULL) *out_frame_count = count;
    if (last == NULL) return false;
    {
        LnvResult r = lnv_json_parse(alloc, last, last_len, NULL, out_doc, NULL);
        lnv_free(alloc, last, last_len + 1u, 1u);
        return r == LNV_OK;
    }
}

static void test_server_protocol(void)
{
    LnvTrackingAllocator tr;
    const LnvAllocator *al;
    LnvlLspServer *srv = NULL;
    LnvStrBuf out_buf;
    LnvlRpcWriter wr;
    LnvJsonDoc *resp = NULL;
    LnvAllocStats st;
    LnvlLspServerStats sstats;

    lnv_tracking_allocator_init(&tr, NULL);
    al = &tr.iface;
    lnv_strbuf_init(&out_buf, al);
    wr = lnvl_rpc_strbuf_writer(&out_buf);

    LNV_REQUIRE(lnvl_lsp_server_create(al, &srv) == LNV_OK);

    /* 1. Request before initialize -> -32002 */
    {
        const char *req = "{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"textDocument/formatting\",\"params\":{}}";
        int64_t code = 0;
        LNV_CHECK_OK(lnvl_lsp_server_handle_message(srv, req, strlen(req), &wr));
        LNV_REQUIRE(extract_last_frame_(al, &out_buf, &resp, NULL));
        LNV_CHECK(lnv_json_get_i64(lnv_json_find(lnv_json_find(lnv_json_root(resp), "error"), "code"), &code) == LNV_OK);
        LNV_CHECK_EQ_INT(code, -32002);
        lnv_json_doc_destroy(resp);
    }

    /* 2. Initialize with large int64 ID + utf-8 positionEncoding negotiation */
    {
        const char *req = "{\"jsonrpc\":\"2.0\",\"id\":9007199254740993,\"method\":\"initialize\","
                          "\"params\":{\"capabilities\":{\"general\":{\"positionEncodings\":[\"utf-8\",\"utf-16\"]}}}}";
        int64_t rid = 0;
        const char *enc = NULL;
        lnv_strbuf_clear(&out_buf);
        LNV_CHECK_OK(lnvl_lsp_server_handle_message(srv, req, strlen(req), &wr));
        LNV_REQUIRE(extract_last_frame_(al, &out_buf, &resp, NULL));
        LNV_CHECK(lnv_json_get_i64(lnv_json_find(lnv_json_root(resp), "id"), &rid) == LNV_OK);
        LNV_CHECK(rid == INT64_C(9007199254740993));
        LNV_CHECK(lnv_json_get_cstr(
            lnv_json_find(lnv_json_find(lnv_json_find(lnv_json_root(resp), "result"), "capabilities"), "positionEncoding"),
            &enc) == LNV_OK);
        LNV_CHECK(enc != NULL && strcmp(enc, "utf-8") == 0);
        lnv_json_doc_destroy(resp);
    }

    /* 3. didOpen with typo property -> publishDiagnostics + codeAction Quick Fix */
    {
        const char *open_msg =
            "{\"jsonrpc\":\"2.0\",\"method\":\"textDocument/didOpen\",\"params\":{\"textDocument\":{"
            "\"uri\":\"file:///test.lnvl\",\"languageId\":\"lnvl\",\"version\":1,"
            "\"text\":\"--! lnvl 1\\n{ Column; pading = 8; { Text; text = \\\"hi\\\"; }; }\"}}}";
        const LnvJsonValue *diags;
        lnv_strbuf_clear(&out_buf);
        LNV_CHECK_OK(lnvl_lsp_server_handle_message(srv, open_msg, strlen(open_msg), &wr));
        LNV_REQUIRE(extract_last_frame_(al, &out_buf, &resp, NULL));
        diags = lnv_json_find(lnv_json_find(lnv_json_root(resp), "params"), "diagnostics");
        LNV_REQUIRE(lnv_json_type(diags) == LNV_JSON_ARRAY && lnv_json_count(diags) >= 1u);
        lnv_json_doc_destroy(resp);

        /* Request codeAction covering "pading" (line 1, chars 10..16) */
        {
            const char *ca_req =
                "{\"jsonrpc\":\"2.0\",\"id\":\"ca-1\",\"method\":\"textDocument/codeAction\","
                "\"params\":{\"textDocument\":{\"uri\":\"file:///test.lnvl\"},"
                "\"range\":{\"start\":{\"line\":1,\"character\":10},\"end\":{\"line\":1,\"character\":16}},"
                "\"context\":{\"diagnostics\":[]}}}";
            const LnvJsonValue *res;
            const char *title = NULL;
            lnv_strbuf_clear(&out_buf);
            LNV_CHECK_OK(lnvl_lsp_server_handle_message(srv, ca_req, strlen(ca_req), &wr));
            LNV_REQUIRE(extract_last_frame_(al, &out_buf, &resp, NULL));
            res = lnv_json_find(lnv_json_root(resp), "result");
            LNV_REQUIRE(lnv_json_type(res) == LNV_JSON_ARRAY && lnv_json_count(res) >= 1u);
            LNV_CHECK(lnv_json_get_cstr(lnv_json_find(lnv_json_at(res, 0), "title"), &title) == LNV_OK);
            LNV_CHECK(title != NULL && strstr(title, "padding") != NULL);
            lnv_json_doc_destroy(resp);
        }
    }

    /* 4. Incremental didChange fixes "pading" -> "padding", diagnostics become empty */
    {
        const char *chg_msg =
            "{\"jsonrpc\":\"2.0\",\"method\":\"textDocument/didChange\",\"params\":{"
            "\"textDocument\":{\"uri\":\"file:///test.lnvl\",\"version\":2},"
            "\"contentChanges\":[{\"range\":{\"start\":{\"line\":1,\"character\":12},\"end\":{\"line\":1,\"character\":12}},\"text\":\"d\"}]}}";
        const LnvJsonValue *diags;
        lnv_strbuf_clear(&out_buf);
        LNV_CHECK_OK(lnvl_lsp_server_handle_message(srv, chg_msg, strlen(chg_msg), &wr));
        LNV_REQUIRE(extract_last_frame_(al, &out_buf, &resp, NULL));
        diags = lnv_json_find(lnv_json_find(lnv_json_root(resp), "params"), "diagnostics");
        LNV_REQUIRE(lnv_json_type(diags) == LNV_JSON_ARRAY);
        LNV_CHECK_EQ_INT(lnv_json_count(diags), 0u);
        lnv_json_doc_destroy(resp);
    }

    /* 5. Formatting produces canonical multi-line TextEdit */
    {
        const char *fmt_req =
            "{\"jsonrpc\":\"2.0\",\"id\":42,\"method\":\"textDocument/formatting\","
            "\"params\":{\"textDocument\":{\"uri\":\"file:///test.lnvl\"},\"options\":{\"tabSize\":4}}}";
        const LnvJsonValue *res;
        const char *nt = NULL;
        lnv_strbuf_clear(&out_buf);
        LNV_CHECK_OK(lnvl_lsp_server_handle_message(srv, fmt_req, strlen(fmt_req), &wr));
        LNV_REQUIRE(extract_last_frame_(al, &out_buf, &resp, NULL));
        res = lnv_json_find(lnv_json_root(resp), "result");
        LNV_REQUIRE(lnv_json_type(res) == LNV_JSON_ARRAY && lnv_json_count(res) == 1u);
        LNV_CHECK(lnv_json_get_cstr(lnv_json_find(lnv_json_at(res, 0), "newText"), &nt) == LNV_OK);
        LNV_CHECK(nt != NULL && strstr(nt, "padding = 8") != NULL && strchr(nt, '\n') != NULL);
        lnv_json_doc_destroy(resp);
    }

    /* 6. didClose + shutdown + exit -> exit_code == 0 */
    {
        const char *close_msg = "{\"jsonrpc\":\"2.0\",\"method\":\"textDocument/didClose\",\"params\":{\"textDocument\":{\"uri\":\"file:///test.lnvl\"}}}";
        const char *shut_req  = "{\"jsonrpc\":\"2.0\",\"id\":99,\"method\":\"shutdown\"}";
        const char *exit_msg  = "{\"jsonrpc\":\"2.0\",\"method\":\"exit\"}";
        lnv_strbuf_clear(&out_buf);
        LNV_CHECK_OK(lnvl_lsp_server_handle_message(srv, close_msg, strlen(close_msg), &wr));
        LNV_CHECK_OK(lnvl_lsp_server_handle_message(srv, shut_req, strlen(shut_req), &wr));
        LNV_CHECK_OK(lnvl_lsp_server_handle_message(srv, exit_msg, strlen(exit_msg), &wr));
        lnvl_lsp_server_stats(srv, &sstats);
        LNV_CHECK_EQ_INT(sstats.open_doc_count, 0u);
        LNV_CHECK(sstats.shutdown_requested && sstats.exit_requested);
        LNV_CHECK_EQ_INT(sstats.exit_code, 0);
    }

    lnvl_lsp_server_destroy(srv);
    lnv_strbuf_destroy(&out_buf);
    lnv_tracking_allocator_stats(&tr, &st);
    LNV_CHECK_EQ_INT(st.live_bytes, 0u);
    lnv_tracking_allocator_destroy(&tr);
}

static void test_incremental_10k_lines(void)
{
    LnvTrackingAllocator tr;
    const LnvAllocator *al;
    LnvlLspServer *srv = NULL;
    LnvStrBuf src_buf, msg_buf, out_buf;
    LnvlRpcWriter wr;
    LnvlLspServerStats sstats;
    LnvAllocStats st;
    uint32_t i;
    int64_t t0, t1;

    lnv_tracking_allocator_init(&tr, NULL);
    al = &tr.iface;
    lnv_strbuf_init(&src_buf, al);
    lnv_strbuf_init(&msg_buf, al);
    lnv_strbuf_init(&out_buf, al);
    wr = lnvl_rpc_strbuf_writer(&out_buf);

    /* Build a ~10,000-line valid .lnvl document (2,500 Text nodes x 4 lines each). */
    LNV_REQUIRE(lnv_strbuf_append_cstr(&src_buf, "--! lnvl 1\n{ Column;\n    padding = 8;\n") == LNV_OK);
    for (i = 0u; i < 2500u; i++) {
        LNV_REQUIRE(lnv_strbuf_appendf(
            &src_buf,
            "    { Text;\n"
            "        text = \"Row %u\";\n"
            "        fontSize = 14;\n"
            "    };\n",
            (unsigned)i) == LNV_OK);
    }
    LNV_REQUIRE(lnv_strbuf_append_cstr(&src_buf, "}\n") == LNV_OK);

    LNV_REQUIRE(lnvl_lsp_server_create(al, &srv) == LNV_OK);
    {
        const char *init_req = "{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"initialize\",\"params\":{}}";
        LNV_CHECK_OK(lnvl_lsp_server_handle_message(srv, init_req, strlen(init_req), &wr));
    }

    /* didOpen 10k-line document */
    LNV_REQUIRE(lnv_strbuf_append_cstr(
        &msg_buf,
        "{\"jsonrpc\":\"2.0\",\"method\":\"textDocument/didOpen\",\"params\":{\"textDocument\":{"
        "\"uri\":\"file:///big.lnvl\",\"languageId\":\"lnvl\",\"version\":1,\"text\":") == LNV_OK);
    LNV_REQUIRE(append_json_string_(&msg_buf, lnv_strbuf_cstr(&src_buf), src_buf.len) == LNV_OK);
    LNV_REQUIRE(lnv_strbuf_append_cstr(&msg_buf, "}}}") == LNV_OK);
    lnv_strbuf_clear(&out_buf);
    LNV_CHECK_OK(lnvl_lsp_server_handle_message(srv, lnv_strbuf_cstr(&msg_buf), msg_buf.len, &wr));

    /* Single-character incremental edit near line 5005 ("fontSize = 14;" -> "fontSize = 16;") */
    {
        const char *chg =
            "{\"jsonrpc\":\"2.0\",\"method\":\"textDocument/didChange\",\"params\":{"
            "\"textDocument\":{\"uri\":\"file:///big.lnvl\",\"version\":2},"
            "\"contentChanges\":[{\"range\":{\"start\":{\"line\":5005,\"character\":20},"
            "\"end\":{\"line\":5005,\"character\":21}},\"text\":\"6\"}]}}";
        LnvJsonDoc *resp = NULL;
        const LnvJsonValue *diags;
        lnv_strbuf_clear(&out_buf);
        t0 = lnv_time_now_ns();
        LNV_CHECK_OK(lnvl_lsp_server_handle_message(srv, chg, strlen(chg), &wr));
        t1 = lnv_time_now_ns();

        lnvl_lsp_server_stats(srv, &sstats);
        LNV_CHECK(sstats.inc_parse_count >= 1u);
        LNV_CHECK(sstats.last_inc_stats.cst_reused_green_nodes > 0u);

        LNV_REQUIRE(extract_last_frame_(al, &out_buf, &resp, NULL));
        diags = lnv_json_find(lnv_json_find(lnv_json_root(resp), "params"), "diagnostics");
        LNV_REQUIRE(lnv_json_type(diags) == LNV_JSON_ARRAY);
        LNV_CHECK_EQ_INT(lnv_json_count(diags), 0u);
        lnv_json_doc_destroy(resp);

#if defined(__has_feature)
#  if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer)
#    define LNVL_LSP_UNDER_SANITIZER_ 1
#  endif
#endif
#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
#  define LNVL_LSP_UNDER_SANITIZER_ 1
#endif
#if defined(NDEBUG) && !defined(LNVL_LSP_UNDER_SANITIZER_)
        /* Loose CI regression guard only (200 ms); strict <= 20 ms target is in T4-BENCH-04. */
        LNV_CHECK((t1 - t0) < INT64_C(200000000));
#else
        (void)t0;
        (void)t1;
#endif
    }

    lnvl_lsp_server_destroy(srv);
    lnv_strbuf_destroy(&out_buf);
    lnv_strbuf_destroy(&msg_buf);
    lnv_strbuf_destroy(&src_buf);
    lnv_tracking_allocator_stats(&tr, &st);
    LNV_CHECK_EQ_INT(st.live_bytes, 0u);
    lnv_tracking_allocator_destroy(&tr);
}

static bool has_comp_label_(const LnvJsonValue *arr, const char *label)
{
    uint32_t i;
    if (lnv_json_type(arr) != LNV_JSON_ARRAY) return false;
    for (i = 0u; i < lnv_json_count(arr); i++) {
        const char *s = NULL;
        if (lnv_json_get_cstr(lnv_json_find(lnv_json_at(arr, i), "label"), &s) == LNV_OK
            && s != NULL && strcmp(s, label) == 0) {
            return true;
        }
    }
    return false;
}

static void test_ide_features(void)
{
    LnvTrackingAllocator tr;
    const LnvAllocator *al;
    LnvlLspServer *srv = NULL;
    LnvStrBuf msg, out_buf;
    LnvlRpcWriter wr;
    LnvJsonDoc *resp = NULL;
    LnvAllocStats st;

    /* Rich document containing Library, Theme token, Component + params, widget, enum,
     * hex colors, bind/theme/param intrinsics, uses, and id references. */
    static const char k_doc[] =
        "--! lnvl 1\n"
        "-- doc comment\n"
        "{ Library;\n"
        "    uses = { \"shared/icons.lnvl\"; };\n"
        "    { Theme;\n"
        "        tokens = { [\"color.brand\"] = \"#FF8800\"; };\n"
        "    };\n"
        "    { Component;\n"
        "        name = \"Badge\";\n"
        "        params = { title = \"String\"; };\n"
        "        { Row;\n"
        "            id = \"badgeRoot\";\n"
        "            background = \"#11223380\";\n"
        "            { Text;\n"
        "                text = param(\"title\");\n"
        "                color = theme(\"color.brand\");\n"
        "                textAlign = \"center\";\n"
        "            };\n"
        "        };\n"
        "    };\n"
        "    { Column;\n"
        "        { Badge; };\n"
        "        { Button;\n"
        "            text = bind(\"fmt('{0}', count)\");\n"
        "            onClick = \"onSave\";\n"
        "            [\"Grid.row\"] = 1;\n"
        "        };\n"
        "    };\n"
        "}\n";

    lnv_tracking_allocator_init(&tr, NULL);
    al = &tr.iface;
    lnv_strbuf_init(&msg, al);
    lnv_strbuf_init(&out_buf, al);
    wr = lnvl_rpc_strbuf_writer(&out_buf);

    LNV_REQUIRE(lnvl_lsp_server_create(al, &srv) == LNV_OK);
    {
        const char *init_req = "{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"initialize\","
                               "\"params\":{\"capabilities\":{\"general\":{\"positionEncodings\":[\"utf-8\"]}}}}";
        LNV_CHECK_OK(lnvl_lsp_server_handle_message(srv, init_req, strlen(init_req), &wr));
    }

    LNV_REQUIRE(lnv_strbuf_append_cstr(
        &msg,
        "{\"jsonrpc\":\"2.0\",\"method\":\"textDocument/didOpen\",\"params\":{\"textDocument\":{"
        "\"uri\":\"file:///app/main.lnvl\",\"languageId\":\"lnvl\",\"version\":1,\"text\":") == LNV_OK);
    LNV_REQUIRE(append_json_string_(&msg, k_doc, strlen(k_doc)) == LNV_OK);
    LNV_REQUIRE(lnv_strbuf_append_cstr(&msg, "}}}") == LNV_OK);
    lnv_strbuf_clear(&out_buf);
    LNV_CHECK_OK(lnvl_lsp_server_handle_message(srv, lnv_strbuf_cstr(&msg), msg.len, &wr));

    /* 1. Completion: theme("color.brand") -> built-in + local color.brand token */
    {
        const char *req =
            "{\"jsonrpc\":\"2.0\",\"id\":10,\"method\":\"textDocument/completion\",\"params\":{"
            "\"textDocument\":{\"uri\":\"file:///app/main.lnvl\"},"
            "\"position\":{\"line\":15,\"character\":36}}}";
        lnv_strbuf_clear(&out_buf);
        LNV_CHECK_OK(lnvl_lsp_server_handle_message(srv, req, strlen(req), &wr));
        LNV_REQUIRE(extract_last_frame_(al, &out_buf, &resp, NULL));
        LNV_CHECK(has_comp_label_(lnv_json_find(lnv_json_root(resp), "result"), "color.brand"));
        lnv_json_doc_destroy(resp);
    }

    /* 2. Completion: param("title") -> local Component param "title" */
    {
        const char *req =
            "{\"jsonrpc\":\"2.0\",\"id\":11,\"method\":\"textDocument/completion\",\"params\":{"
            "\"textDocument\":{\"uri\":\"file:///app/main.lnvl\"},"
            "\"position\":{\"line\":14,\"character\":33}}}";
        lnv_strbuf_clear(&out_buf);
        LNV_CHECK_OK(lnvl_lsp_server_handle_message(srv, req, strlen(req), &wr));
        LNV_REQUIRE(extract_last_frame_(al, &out_buf, &resp, NULL));
        LNV_CHECK(has_comp_label_(lnv_json_find(lnv_json_root(resp), "result"), "title"));
        lnv_json_doc_destroy(resp);
    }

    /* 3. Completion: bind("fmt...") -> binding function "fmt" */
    {
        const char *req =
            "{\"jsonrpc\":\"2.0\",\"id\":12,\"method\":\"textDocument/completion\",\"params\":{"
            "\"textDocument\":{\"uri\":\"file:///app/main.lnvl\"},"
            "\"position\":{\"line\":23,\"character\":28}}}";
        lnv_strbuf_clear(&out_buf);
        LNV_CHECK_OK(lnvl_lsp_server_handle_message(srv, req, strlen(req), &wr));
        LNV_REQUIRE(extract_last_frame_(al, &out_buf, &resp, NULL));
        LNV_CHECK(has_comp_label_(lnv_json_find(lnv_json_root(resp), "result"), "fmt"));
        lnv_json_doc_destroy(resp);
    }

    /* 4. Completion: node type `{ Badge; }` -> includes Button and local Badge */
    {
        const char *req =
            "{\"jsonrpc\":\"2.0\",\"id\":13,\"method\":\"textDocument/completion\",\"params\":{"
            "\"textDocument\":{\"uri\":\"file:///app/main.lnvl\"},"
            "\"position\":{\"line\":21,\"character\":11}}}";
        lnv_strbuf_clear(&out_buf);
        LNV_CHECK_OK(lnvl_lsp_server_handle_message(srv, req, strlen(req), &wr));
        LNV_REQUIRE(extract_last_frame_(al, &out_buf, &resp, NULL));
        LNV_CHECK(has_comp_label_(lnv_json_find(lnv_json_root(resp), "result"), "Badge"));
        LNV_CHECK(has_comp_label_(lnv_json_find(lnv_json_root(resp), "result"), "Button"));
        lnv_json_doc_destroy(resp);
    }

    /* 5. Hover: widget Button, property textAlign, event onClick, bind fn fmt */
    {
        const char *req_w =
            "{\"jsonrpc\":\"2.0\",\"id\":20,\"method\":\"textDocument/hover\",\"params\":{"
            "\"textDocument\":{\"uri\":\"file:///app/main.lnvl\"},\"position\":{\"line\":22,\"character\":12}}}";
        const char *val = NULL;
        lnv_strbuf_clear(&out_buf);
        LNV_CHECK_OK(lnvl_lsp_server_handle_message(srv, req_w, strlen(req_w), &wr));
        LNV_REQUIRE(extract_last_frame_(al, &out_buf, &resp, NULL));
        LNV_CHECK(lnv_json_get_cstr(lnv_json_find(lnv_json_find(lnv_json_find(lnv_json_root(resp), "result"), "contents"), "value"), &val) == LNV_OK);
        LNV_CHECK(val != NULL && strstr(val, "widget Button") != NULL);
        lnv_json_doc_destroy(resp);

        /* Hover on `fmt` inside bind("fmt('{0}', count)") */
        {
            const char *req_fn =
                "{\"jsonrpc\":\"2.0\",\"id\":21,\"method\":\"textDocument/hover\",\"params\":{"
                "\"textDocument\":{\"uri\":\"file:///app/main.lnvl\"},\"position\":{\"line\":23,\"character\":26}}}";
            lnv_strbuf_clear(&out_buf);
            LNV_CHECK_OK(lnvl_lsp_server_handle_message(srv, req_fn, strlen(req_fn), &wr));
            LNV_REQUIRE(extract_last_frame_(al, &out_buf, &resp, NULL));
            LNV_CHECK(lnv_json_get_cstr(lnv_json_find(lnv_json_find(lnv_json_find(lnv_json_root(resp), "result"), "contents"), "value"), &val) == LNV_OK);
            LNV_CHECK(val != NULL && strstr(val, "fmt(template") != NULL);
            lnv_json_doc_destroy(resp);
        }
    }

    /* 6. Definition: `{ Badge; }` -> jumps to line 8 (`name = "Badge"`) & `uses` -> `file:///app/shared/icons.lnvl` */
    {
        const char *req_comp =
            "{\"jsonrpc\":\"2.0\",\"id\":30,\"method\":\"textDocument/definition\",\"params\":{"
            "\"textDocument\":{\"uri\":\"file:///app/main.lnvl\"},\"position\":{\"line\":21,\"character\":12}}}";
        int64_t def_line = -1;
        lnv_strbuf_clear(&out_buf);
        LNV_CHECK_OK(lnvl_lsp_server_handle_message(srv, req_comp, strlen(req_comp), &wr));
        LNV_REQUIRE(extract_last_frame_(al, &out_buf, &resp, NULL));
        LNV_CHECK(lnv_json_get_i64(lnv_json_find(lnv_json_find(lnv_json_find(lnv_json_root(resp), "result"), "range"), "start")
                ? lnv_json_find(lnv_json_find(lnv_json_find(lnv_json_find(lnv_json_root(resp), "result"), "range"), "start"), "line")
                : NULL, &def_line) == LNV_OK);
        LNV_CHECK_EQ_INT(def_line, 8);
        lnv_json_doc_destroy(resp);

        /* Definition on `uses = { "shared/icons.lnvl"; }` -> file:///app/shared/icons.lnvl */
        {
            const char *req_uses =
                "{\"jsonrpc\":\"2.0\",\"id\":31,\"method\":\"textDocument/definition\",\"params\":{"
                "\"textDocument\":{\"uri\":\"file:///app/main.lnvl\"},\"position\":{\"line\":3,\"character\":18}}}";
            const char *turi = NULL;
            lnv_strbuf_clear(&out_buf);
            LNV_CHECK_OK(lnvl_lsp_server_handle_message(srv, req_uses, strlen(req_uses), &wr));
            LNV_REQUIRE(extract_last_frame_(al, &out_buf, &resp, NULL));
            LNV_CHECK(lnv_json_get_cstr(lnv_json_find(lnv_json_find(lnv_json_root(resp), "result"), "uri"), &turi) == LNV_OK);
            LNV_CHECK(turi != NULL && strcmp(turi, "file:///app/shared/icons.lnvl") == 0);
            lnv_json_doc_destroy(resp);
        }

        /* Definition on `theme("color.brand")` -> line 5 local Theme token */
        {
            const char *req_tok =
                "{\"jsonrpc\":\"2.0\",\"id\":32,\"method\":\"textDocument/definition\",\"params\":{"
                "\"textDocument\":{\"uri\":\"file:///app/main.lnvl\"},\"position\":{\"line\":15,\"character\":35}}}";
            int64_t tok_line = -1;
            lnv_strbuf_clear(&out_buf);
            LNV_CHECK_OK(lnvl_lsp_server_handle_message(srv, req_tok, strlen(req_tok), &wr));
            LNV_REQUIRE(extract_last_frame_(al, &out_buf, &resp, NULL));
            LNV_CHECK(lnv_json_get_i64(lnv_json_find(lnv_json_find(lnv_json_find(lnv_json_find(lnv_json_root(resp), "result"), "range"), "start"), "line"), &tok_line) == LNV_OK);
            LNV_CHECK_EQ_INT(tok_line, 5);
            lnv_json_doc_destroy(resp);
        }
    }

    /* 7. prepareRename & rename on Component `Badge` -> edits BOTH definition (line 8) and ref (line 21) */
    {
        const char *req_prep =
            "{\"jsonrpc\":\"2.0\",\"id\":40,\"method\":\"textDocument/prepareRename\",\"params\":{"
            "\"textDocument\":{\"uri\":\"file:///app/main.lnvl\"},\"position\":{\"line\":21,\"character\":12}}}";
        const char *ph = NULL;
        lnv_strbuf_clear(&out_buf);
        LNV_CHECK_OK(lnvl_lsp_server_handle_message(srv, req_prep, strlen(req_prep), &wr));
        LNV_REQUIRE(extract_last_frame_(al, &out_buf, &resp, NULL));
        LNV_CHECK(lnv_json_get_cstr(lnv_json_find(lnv_json_find(lnv_json_root(resp), "result"), "placeholder"), &ph) == LNV_OK);
        LNV_CHECK(ph != NULL && strcmp(ph, "Badge") == 0);
        lnv_json_doc_destroy(resp);

        {
            const char *req_ren =
                "{\"jsonrpc\":\"2.0\",\"id\":41,\"method\":\"textDocument/rename\",\"params\":{"
                "\"textDocument\":{\"uri\":\"file:///app/main.lnvl\"},\"position\":{\"line\":21,\"character\":12},"
                "\"newName\":\"PillBadge\"}}";
            const LnvJsonValue *edits;
            lnv_strbuf_clear(&out_buf);
            LNV_CHECK_OK(lnvl_lsp_server_handle_message(srv, req_ren, strlen(req_ren), &wr));
            LNV_REQUIRE(extract_last_frame_(al, &out_buf, &resp, NULL));
            edits = lnv_json_find(
                lnv_json_find(lnv_json_find(lnv_json_root(resp), "result"), "changes"),
                "file:///app/main.lnvl");
            LNV_REQUIRE(lnv_json_type(edits) == LNV_JSON_ARRAY);
            LNV_CHECK_EQ_INT(lnv_json_count(edits), 2u);
            lnv_json_doc_destroy(resp);
        }

        /* Invalid newName (Lua reserved keyword `return`) -> -32602 */
        {
            const char *req_bad =
                "{\"jsonrpc\":\"2.0\",\"id\":42,\"method\":\"textDocument/rename\",\"params\":{"
                "\"textDocument\":{\"uri\":\"file:///app/main.lnvl\"},\"position\":{\"line\":21,\"character\":12},"
                "\"newName\":\"return\"}}";
            int64_t code = 0;
            lnv_strbuf_clear(&out_buf);
            LNV_CHECK_OK(lnvl_lsp_server_handle_message(srv, req_bad, strlen(req_bad), &wr));
            LNV_REQUIRE(extract_last_frame_(al, &out_buf, &resp, NULL));
            LNV_CHECK(lnv_json_get_i64(lnv_json_find(lnv_json_find(lnv_json_root(resp), "error"), "code"), &code) == LNV_OK);
            LNV_CHECK_EQ_INT(code, -32602);
            lnv_json_doc_destroy(resp);
        }
    }

    /* 8. semanticTokens/full -> non-empty multiple of 5 ints */
    {
        const char *req_sem =
            "{\"jsonrpc\":\"2.0\",\"id\":50,\"method\":\"textDocument/semanticTokens/full\",\"params\":{"
            "\"textDocument\":{\"uri\":\"file:///app/main.lnvl\"}}}";
        const LnvJsonValue *data;
        lnv_strbuf_clear(&out_buf);
        LNV_CHECK_OK(lnvl_lsp_server_handle_message(srv, req_sem, strlen(req_sem), &wr));
        LNV_REQUIRE(extract_last_frame_(al, &out_buf, &resp, NULL));
        data = lnv_json_find(lnv_json_find(lnv_json_root(resp), "result"), "data");
        LNV_REQUIRE(lnv_json_type(data) == LNV_JSON_ARRAY);
        LNV_CHECK(lnv_json_count(data) >= 50u && (lnv_json_count(data) % 5u) == 0u);
        lnv_json_doc_destroy(resp);
    }

    /* 9. documentColor & colorPresentation -> finds #FF8800 and #11223380 */
    {
        const char *req_col =
            "{\"jsonrpc\":\"2.0\",\"id\":60,\"method\":\"textDocument/documentColor\",\"params\":{"
            "\"textDocument\":{\"uri\":\"file:///app/main.lnvl\"}}}";
        const LnvJsonValue *cols;
        lnv_strbuf_clear(&out_buf);
        LNV_CHECK_OK(lnvl_lsp_server_handle_message(srv, req_col, strlen(req_col), &wr));
        LNV_REQUIRE(extract_last_frame_(al, &out_buf, &resp, NULL));
        cols = lnv_json_find(lnv_json_root(resp), "result");
        LNV_REQUIRE(lnv_json_type(cols) == LNV_JSON_ARRAY);
        LNV_CHECK_EQ_INT(lnv_json_count(cols), 2u);
        lnv_json_doc_destroy(resp);

        {
            const char *req_cp =
                "{\"jsonrpc\":\"2.0\",\"id\":61,\"method\":\"textDocument/colorPresentation\",\"params\":{"
                "\"textDocument\":{\"uri\":\"file:///app/main.lnvl\"},"
                "\"color\":{\"red\":1.0,\"green\":0.533333,\"blue\":0.0,\"alpha\":1.0},"
                "\"range\":{\"start\":{\"line\":5,\"character\":38},\"end\":{\"line\":5,\"character\":45}}}}";
            const LnvJsonValue *pres;
            const char *lbl = NULL;
            lnv_strbuf_clear(&out_buf);
            LNV_CHECK_OK(lnvl_lsp_server_handle_message(srv, req_cp, strlen(req_cp), &wr));
            LNV_REQUIRE(extract_last_frame_(al, &out_buf, &resp, NULL));
            pres = lnv_json_find(lnv_json_root(resp), "result");
            LNV_REQUIRE(lnv_json_type(pres) == LNV_JSON_ARRAY && lnv_json_count(pres) >= 1u);
            LNV_CHECK(lnv_json_get_cstr(lnv_json_find(lnv_json_at(pres, 0), "label"), &lbl) == LNV_OK);
            LNV_CHECK(lbl != NULL && strcmp(lbl, "#FF8800") == 0);
            lnv_json_doc_destroy(resp);
        }
    }

    lnvl_lsp_server_destroy(srv);
    lnv_strbuf_destroy(&out_buf);
    lnv_strbuf_destroy(&msg);
    lnv_tracking_allocator_stats(&tr, &st);
    LNV_CHECK_EQ_INT(st.live_bytes, 0u);
    lnv_tracking_allocator_destroy(&tr);
}

typedef struct CompletionCase_ {
    const char *text;                    /* `|` is the cursor */
    const char *yes[3];
    const char *no[4];
    int count;                           /* of all labels; -1: any number */
} CompletionCase_;

static void run_completions_(const CompletionCase_ *cases, size_t case_count)
{
    LnvTrackingAllocator tr;
    LnvAllocStats st;
    size_t i, k;
    lnv_tracking_allocator_init(&tr, NULL);
    for (i = 0u; i < case_count; i++) {
        const LnvAllocator *al = &tr.iface;
        const char *bar = strchr(cases[i].text, '|');
        const size_t at = bar != NULL ? (size_t)(bar - cases[i].text) : strlen(cases[i].text);
        LnvlLspServer *srv = NULL;
        LnvStrBuf msg, text, out_buf;
        LnvlRpcWriter wr;
        LnvJsonDoc *resp = NULL;
        const LnvJsonValue *result;
        const char *init_req = "{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"initialize\","
                               "\"params\":{\"capabilities\":{\"general\":{\"positionEncodings\":[\"utf-8\"]}}}}";
        lnv_strbuf_init(&msg, al);
        lnv_strbuf_init(&text, al);
        lnv_strbuf_init(&out_buf, al);
        wr = lnvl_rpc_strbuf_writer(&out_buf);
        LNV_REQUIRE(lnvl_lsp_server_create(al, &srv) == LNV_OK);
        LNV_CHECK_OK(lnvl_lsp_server_handle_message(srv, init_req, strlen(init_req), &wr));
        LNV_CHECK_OK(lnv_strbuf_append_cstr(&text, "--! lnvl 1\n"));
        LNV_CHECK_OK(lnv_strbuf_append(&text, lnv_str_make(cases[i].text, at)));
        if (bar != NULL) LNV_CHECK_OK(lnv_strbuf_append_cstr(&text, bar + 1));
        LNV_CHECK_OK(lnv_strbuf_append_cstr(
            &msg, "{\"jsonrpc\":\"2.0\",\"method\":\"textDocument/didOpen\",\"params\":{\"textDocument\":{"
                  "\"uri\":\"file:///app/a.lnvl\",\"languageId\":\"lnvl\",\"version\":1,\"text\":"));
        LNV_CHECK_OK(append_json_string_(&msg, lnv_strbuf_cstr(&text), (uint32_t)text.len));
        LNV_CHECK_OK(lnv_strbuf_append_cstr(&msg, "}}}"));
        LNV_CHECK_OK(lnvl_lsp_server_handle_message(srv, lnv_strbuf_cstr(&msg), msg.len, &wr));
        lnv_strbuf_clear(&msg);
        LNV_CHECK_OK(lnv_strbuf_appendf(&msg,
            "{\"jsonrpc\":\"2.0\",\"id\":10,\"method\":\"textDocument/completion\",\"params\":{"
            "\"textDocument\":{\"uri\":\"file:///app/a.lnvl\"},\"position\":{\"line\":1,\"character\":%u}}}", (unsigned)at));
        lnv_strbuf_clear(&out_buf);
        LNV_CHECK_OK(lnvl_lsp_server_handle_message(srv, lnv_strbuf_cstr(&msg), msg.len, &wr));
        LNV_REQUIRE(extract_last_frame_(al, &out_buf, &resp, NULL));
        result = lnv_json_find(lnv_json_root(resp), "result");
        for (k = 0u; k < 3u; k++) {
            if (cases[i].yes[k] != NULL && !has_comp_label_(result, cases[i].yes[k])) {
                lnv_test_failf(__FILE__, __LINE__, "%s: no '%s'", cases[i].text, cases[i].yes[k]);
            }
        }
        for (k = 0u; k < 4u; k++) {
            if (cases[i].no[k] != NULL && has_comp_label_(result, cases[i].no[k])) {
                lnv_test_failf(__FILE__, __LINE__, "%s: offers '%s'", cases[i].text, cases[i].no[k]);
            }
        }
        if (cases[i].count >= 0 && (result == NULL || lnv_json_count(result) != (uint32_t)cases[i].count)) {
            lnv_test_failf(__FILE__, __LINE__, "%s: %u labels, expected %d", cases[i].text,
                           result != NULL ? (unsigned)lnv_json_count(result) : 0u, cases[i].count);
        }
        lnv_json_doc_destroy(resp);
        lnvl_lsp_server_destroy(srv);
        lnv_strbuf_destroy(&msg);
        lnv_strbuf_destroy(&text);
        lnv_strbuf_destroy(&out_buf);
    }
    lnv_tracking_allocator_stats(&tr, &st);
    LNV_CHECK_EQ_U64(st.live_count, 0u);
    lnv_tracking_allocator_destroy(&tr);
}

/* Inside of shadows and filters: the keys and names that fit there, and never a widget. `|` is the cursor. */
static void test_effects_completion(void)
{
    static const CompletionCase_ cases[] = {
        {"{ Panel; boxShadow = { { | } }; }", {"x", "color", "inset"}, {"sigma", "type", "Button", "id"}, 6},
        {"{ Panel; boxShadow = { { y = 4, bl| } }; }", {"blur", NULL, NULL}, {"x", "Button", NULL, NULL}, 1},
        {"{ Panel; boxShadow = { { y = 4, color = \"#000\", inset = | } }; }", {"true", "false", NULL}, {"x", "bind", NULL, NULL}, 2},
        {"{ Panel; boxShadow = { { y = | } }; }", {NULL, NULL, NULL}, {"x", "theme", "Button", NULL}, 0},
        {"{ Panel; boxShadow = { | }; }", {NULL, NULL, NULL}, {"x", "Button", NULL, NULL}, 0},
        {"{ Panel; boxShadow = { {", {NULL, NULL, NULL}, {NULL, NULL, NULL, NULL}, -1},
        {"{ Panel; boxShadow = { { |", {"x", "color", "inset"}, {"Button", NULL, NULL, NULL}, 6},
        {"{ Panel; boxShadow = { { y = 4 }, { sp|", {"spread", NULL, NULL}, {"x", NULL, NULL, NULL}, 1},
        {"{ Panel; boxShadow = |; }", {"theme", NULL, NULL}, {"x", NULL, NULL, NULL}, -1},
        {"{ Panel; filter = { { | } }; }", {"type", NULL, NULL}, {"sigma", "Button", NULL, NULL}, 1},
        {"{ Panel; filter = { { type = \"|\" } }; }", {"blur", "noise", "bloom"}, {"x", "Button", NULL, NULL}, 10},
        {"{ Panel; filter = { { type = \"in|\" } }; }", {"innerShadow", NULL, NULL}, {"blur", NULL, NULL, NULL}, 1},
        {"{ Panel; backdropFilter = { { type = \"blur\", | } }; }", {"sigma", NULL, NULL}, {"type", "amount", NULL, NULL}, 1},
        {"{ Panel; backdropFilter = { { type = \"blur\", sigma = 3 }, { type = 'noise', | } }; }", {"seed", "size", "color"},
         {"sigma", NULL, NULL, NULL}, 4},
        {"{ Panel; filter = { { type = \"noise\", color = t| } }; }", {"true", NULL, NULL}, {"false", NULL, NULL, NULL}, 1},
        {"{ Panel; filter = { { type = \"bloom\", radius = 4, | } }; }", {"intensity", "softKnee", "tint"}, {"color", NULL, NULL, NULL}, 5},
        {"{ Panel; filter = { { type = \"matrix\", m = { 1, | } } }; }", {NULL, NULL, NULL}, {"m", "Button", NULL, NULL}, 0},
        {"{ Panel; boxShadow = { { inset = { | } } }; }", {NULL, NULL, NULL}, {"true", NULL, NULL, NULL}, 0},
        {"{ Theme; rules = { [\"Panel\"] = { boxShadow = { { co| } } } }; }", {"color", NULL, NULL}, {"x", NULL, NULL, NULL}, 1},
        /* Not in one any more. */
        {"{ Column; { Panel; id = \"p\" }; machine = { states = { a = { [\"p.boxShadow\"] = { { | } } } } } }", {"x", "color", "inset"}, {"type", "duration", NULL, NULL}, 6},
        {"{ Panel; boxShadow = { { y = 4 } }; | }", {"width", "id", "filter"}, {"spread", NULL, NULL, NULL}, -1},
        {"{ Column; boxShadow = { { y = 4 } }; { |", {"Button", NULL, NULL}, {"spread", NULL, NULL, NULL}, -1},
    };
    run_completions_(cases, LNV_ARRAY_COUNT(cases));
}

/* Inside of a state machine: its fields, the names of its states, and the nodes that it can reach with what they have. */
static void test_machine_completion(void)
{
#define M_PAGE(REST) "{ Column; id = \"page\"; { Panel; id = \"panel\"; { Slider; id = \"slide\" } }; { Text; id = \"title\" }; machine = { " REST
#define M_TWO "states = { shut = {}; [\"wide open\"] = {}; }; "
    static const CompletionCase_ cases[] = {
        {M_PAGE("| } }"), {"states", "transitions", "timing"}, {"Button", "width", "duration", NULL}, 4},
        {M_PAGE("|"), {"states", "initial", NULL}, {"Button", NULL, NULL, NULL}, 4},
        {M_PAGE(M_TWO "initial = \"|\"; } }"), {"shut", "wide open", NULL}, {"states", NULL, NULL, NULL}, 2},
        {M_PAGE(M_TWO "transitions = { { from = \"|\"; } } } }"), {"shut", "wide open", NULL}, {NULL, NULL, NULL, NULL}, 2},
        {M_PAGE(M_TWO "transitions = { { from = { \"shut\", \"w|\" } } } } }"), {"wide open", NULL, NULL}, {"shut", NULL, NULL, NULL}, 1},
        {M_PAGE(M_TWO "transitions = { { to = \"s|"), {"shut", NULL, NULL}, {NULL, NULL, NULL, NULL}, 1},
        {M_PAGE(M_TWO "transitions = { { on = \"|\"; } } } }"), {NULL, NULL, NULL}, {"shut", NULL, NULL, NULL}, 0},
        {M_PAGE("states = { shut = {}; }; transitions = { { to = \"|\" } } }; }"), {"shut", NULL, NULL}, {NULL, NULL, NULL, NULL}, 1},
        {M_PAGE("transitions = { { | } } } }"), {"from", "after", "panel."}, {"ratio", "page.", "Button", NULL}, 14},
        {M_PAGE("transitions = { { after = \"|\" } } } }"), {"played", NULL, NULL}, {NULL, NULL, NULL, NULL}, 1},
        {M_PAGE("transitions = { { is = \":hover:p|\" } } } }"), {"pressed", NULL, NULL}, {"hover", NULL, NULL, NULL}, 1},
        {M_PAGE("transitions = { { when = | } } } }"), {"bind", "param", NULL}, {"theme", "Button", NULL, NULL}, 2},
        {M_PAGE("states = { shut = { | } } } }"), {"onEnter", "play", "title."}, {"page.", "width", "Button", NULL}, 7},
        {M_PAGE("states = { shut = { [\"|\"] = 1 } } } }"), {"self.", "panel.", "slide."}, {"play", "page.", NULL, NULL}, 4},
        {M_PAGE("states = { shut = { [\"panel.opa|\"] = 1 } } } }"), {"panel.opacity", NULL, NULL}, {"title.opacity", NULL, NULL, NULL}, 1},
        {M_PAGE("states = { shut = { [\"slide.v|\"] = 1 } } } }"), {"slide.visibility", NULL, NULL}, {"slide.value", NULL, NULL, NULL}, -1},
        {M_PAGE("states = { shut = { [\"title.te|\"] = 1 } } } }"), {"title.text", "title.textAlign", NULL}, {NULL, NULL, NULL, NULL}, -1},
        {M_PAGE("states = { shut = { [\"panel.visibility\"] = \"|\" } } } }"), {"hidden", "collapsed", NULL}, {"bind", "shut", NULL, NULL}, -1},
        {M_PAGE("states = { shut = { [\"panel.opacity\"] = | } } } }"), {"bind", "theme", "param"}, {"Button", NULL, NULL, NULL}, 4},
        {M_PAGE("states = { shut = { play = { { | } } } } } }"), {"times", "loop", "essential"}, {"spring", "onEnter", NULL, NULL}, 10},
        {M_PAGE("states = { shut = { play = { { essential = | } } } } } }"), {"true", "false", NULL}, {"spring", "times", NULL, NULL}, 2},
        {M_PAGE("states = { shut = { play = { { [\"panel.v|\"] = {} } } } } } }"), {NULL, NULL, NULL}, {"panel.visibility", NULL, NULL, NULL}, 0},
        {M_PAGE("timing = { [\"panel.scale\"] = { spring = { | } } } } }"), {"ratio", "stiffness", NULL}, {"duration", NULL, NULL, NULL}, 2},
        {M_PAGE("timing = { [\"panel.scale\"] = { | } } } }"), {"spring", "delay", NULL}, {"panel.", NULL, NULL, NULL}, 4},
        {M_PAGE("timing = { easing = \"ease|\" } } }"), {"ease", "easeInOut", NULL}, {"linear", NULL, NULL, NULL}, 4},
        /* Two machines: the one that the cursor is in. */
        {"{ Column; { Panel; machine = { states = { inner = {}; }; }; }; machine = { states = { outer = {}; }; initial = \"|\"; }; }", {"outer", NULL, NULL}, {"inner", NULL, NULL, NULL}, 1},
        /* Not in one any more. */
        {M_PAGE("}; | }"), {"width", "machine", NULL}, {"states", NULL, NULL, NULL}, -1},
    };
    run_completions_(cases, LNV_ARRAY_COUNT(cases));
}

/* From the name of a state to the state, from ["panel.opacity"] to the panel, and a new name for the panel in all of them. */
static void test_machine_places(void)
{
    static const char TEXT[] =
        "--! lnvl 1\n"
        "{ Column; { Panel; id = \"open\" }; { Text; id = \"t\" };\n"
        "machine = { initial = \"shut\"; states = { shut = {}; open = { [\"open.opacity\"] = 1; play = { { [\"open.scale\"] = { 0, 1 }; duration = 9 } } } };\n"
        "transitions = { { from = \"open\"; to = \"shut\"; [\"open.opacity\"] = { delay = 1 } } } } }\n";
    static const struct {
        const char *at;                  /* the cursor is in the first of these */
        const char *line_start;          /* of where it leads to; NULL: nowhere */
        const char *name;
    } places[] = {
        {"\"shut\"; states", "machine = ", "shut = {}"},
        {"\"open\"; to", "machine = ", "open = { ["},
        {"\"open.opacity\"] = 1", "{ Column", "open\" }"},
        {"\"open.scale", "{ Column", "open\" }"},
    };
    LnvTrackingAllocator tr;
    LnvAllocStats st;
    LnvlLspServer *srv = NULL;
    LnvStrBuf msg, out_buf;
    LnvlRpcWriter wr;
    LnvJsonDoc *resp = NULL;
    const char *init_req = "{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"initialize\","
                           "\"params\":{\"capabilities\":{\"general\":{\"positionEncodings\":[\"utf-8\"]}}}}";
    size_t i;
    lnv_tracking_allocator_init(&tr, NULL);
    lnv_strbuf_init(&msg, &tr.iface);
    lnv_strbuf_init(&out_buf, &tr.iface);
    wr = lnvl_rpc_strbuf_writer(&out_buf);
    LNV_REQUIRE(lnvl_lsp_server_create(&tr.iface, &srv) == LNV_OK);
    LNV_CHECK_OK(lnvl_lsp_server_handle_message(srv, init_req, strlen(init_req), &wr));
    LNV_CHECK_OK(lnv_strbuf_append_cstr(&msg, "{\"jsonrpc\":\"2.0\",\"method\":\"textDocument/didOpen\",\"params\":{\"textDocument\":{"
                                              "\"uri\":\"file:///app/a.lnvl\",\"languageId\":\"lnvl\",\"version\":1,\"text\":"));
    LNV_CHECK_OK(append_json_string_(&msg, TEXT, (uint32_t)strlen(TEXT)));
    LNV_CHECK_OK(lnv_strbuf_append_cstr(&msg, "}}}"));
    LNV_CHECK_OK(lnvl_lsp_server_handle_message(srv, lnv_strbuf_cstr(&msg), msg.len, &wr));
    for (i = 0u; i < LNV_ARRAY_COUNT(places); ++i) {
        const char *at = strstr(TEXT, places[i].at) + 2, *line = at, *to = strstr(strstr(TEXT, places[i].line_start), places[i].name), *to_line = to;
        const LnvJsonValue *start;
        int64_t got_line = -1, got_col = -1, want_line = 0;
        const char *p;
        uint32_t row = 0u;
        while (line[-1] != '\n') line--;
        while (to_line[-1] != '\n') to_line--;
        for (p = TEXT; p < at; ++p) row += *p == '\n';
        for (p = TEXT; p < to; ++p) want_line += *p == '\n';
        lnv_strbuf_clear(&msg);
        LNV_CHECK_OK(lnv_strbuf_appendf(&msg, "{\"jsonrpc\":\"2.0\",\"id\":10,\"method\":\"textDocument/definition\",\"params\":{\"textDocument\":{"
                                              "\"uri\":\"file:///app/a.lnvl\"},\"position\":{\"line\":%u,\"character\":%u}}}", (unsigned)row, (unsigned)(at - line)));
        lnv_strbuf_clear(&out_buf);
        LNV_CHECK_OK(lnvl_lsp_server_handle_message(srv, lnv_strbuf_cstr(&msg), msg.len, &wr));
        LNV_REQUIRE(extract_last_frame_(&tr.iface, &out_buf, &resp, NULL));
        start = lnv_json_find(lnv_json_find(lnv_json_find(lnv_json_root(resp), "result"), "range"), "start");
        (void)lnv_json_get_i64(lnv_json_find(start, "line"), &got_line);
        (void)lnv_json_get_i64(lnv_json_find(start, "character"), &got_col);
        if (got_line != want_line || got_col != (int64_t)(to - to_line)) {
            lnv_test_failf(__FILE__, __LINE__, "%s: leads to %d:%d, not %d:%d", places[i].at, (int)got_line, (int)got_col, (int)want_line, (int)(to - to_line));
        }
        lnv_json_doc_destroy(resp);
    }
    /* The panel: where it is, and three times in the machine; not the state that is called the same. */
    for (i = 0u; i < 2u; ++i) {
        const char *at = strstr(TEXT, i == 0u ? "\"open\" }" : "\"open.scale") + 2, *line = at, *p;
        const LnvJsonValue *edits;
        uint32_t row = 0u;
        while (line[-1] != '\n') line--;
        for (p = TEXT; p < at; ++p) row += *p == '\n';
        lnv_strbuf_clear(&msg);
        LNV_CHECK_OK(lnv_strbuf_appendf(&msg, "{\"jsonrpc\":\"2.0\",\"id\":11,\"method\":\"textDocument/rename\",\"params\":{\"textDocument\":{"
                                              "\"uri\":\"file:///app/a.lnvl\"},\"position\":{\"line\":%u,\"character\":%u},\"newName\":\"door\"}}",
                                        (unsigned)row, (unsigned)(at - line)));
        lnv_strbuf_clear(&out_buf);
        LNV_CHECK_OK(lnvl_lsp_server_handle_message(srv, lnv_strbuf_cstr(&msg), msg.len, &wr));
        LNV_REQUIRE(extract_last_frame_(&tr.iface, &out_buf, &resp, NULL));
        edits = lnv_json_find(lnv_json_find(lnv_json_find(lnv_json_root(resp), "result"), "changes"), "file:///app/a.lnvl");
        LNV_CHECK_EQ_INT(edits != NULL ? lnv_json_count(edits) : 0u, 4u);
        lnv_json_doc_destroy(resp);
    }
    lnvl_lsp_server_destroy(srv);
    lnv_strbuf_destroy(&msg);
    lnv_strbuf_destroy(&out_buf);
    lnv_tracking_allocator_stats(&tr, &st);
    LNV_CHECK_EQ_U64(st.live_count, 0u);
    lnv_tracking_allocator_destroy(&tr);
}

static void test_server_exit_codes(void)
{
    LnvTrackingAllocator tr;
    const LnvAllocator *al;
    LnvAllocStats st;

    lnv_tracking_allocator_init(&tr, NULL);
    al = &tr.iface;

    /* 1. EOF without prior shutdown -> exit code 1 */
    {
        const char *wire = "Content-Length: 58\r\n\r\n"
                           "{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"initialize\",\"params\":{}}";
        LnvlRpcMemIn mem = { wire, strlen(wire), 0u };
        LnvlRpcReader rd = lnvl_rpc_mem_reader(&mem);
        LnvStrBuf out;
        LnvlRpcWriter wr;
        LnvlLspServer *srv = NULL;
        lnv_strbuf_init(&out, al);
        wr = lnvl_rpc_strbuf_writer(&out);
        LNV_REQUIRE(lnvl_lsp_server_create(al, &srv) == LNV_OK);
        LNV_CHECK_EQ_INT(lnvl_lsp_server_run(srv, &rd, &wr), 1);
        lnvl_lsp_server_destroy(srv);
        lnv_strbuf_destroy(&out);
    }

    /* 2. Malformed header / truncated stream -> non-zero exit code 1 */
    {
        const char *bad_wire = "Not-A-Header\r\n\r\n";
        LnvlRpcMemIn mem = { bad_wire, strlen(bad_wire), 0u };
        LnvlRpcReader rd = lnvl_rpc_mem_reader(&mem);
        LnvStrBuf out;
        LnvlRpcWriter wr;
        LnvlLspServer *srv = NULL;
        lnv_strbuf_init(&out, al);
        wr = lnvl_rpc_strbuf_writer(&out);
        LNV_REQUIRE(lnvl_lsp_server_create(al, &srv) == LNV_OK);
        LNV_CHECK_EQ_INT(lnvl_lsp_server_run(srv, &rd, &wr), 1);
        lnvl_lsp_server_destroy(srv);
        lnv_strbuf_destroy(&out);
    }

    /* 3. Clean shutdown followed by EOF -> exit code 0 */
    {
        const char *ok_wire =
            "Content-Length: 58\r\n\r\n"
            "{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"initialize\",\"params\":{}}"
            "Content-Length: 44\r\n\r\n"
            "{\"jsonrpc\":\"2.0\",\"id\":2,\"method\":\"shutdown\"}";
        LnvlRpcMemIn mem = { ok_wire, strlen(ok_wire), 0u };
        LnvlRpcReader rd = lnvl_rpc_mem_reader(&mem);
        LnvStrBuf out;
        LnvlRpcWriter wr;
        LnvlLspServer *srv = NULL;
        lnv_strbuf_init(&out, al);
        wr = lnvl_rpc_strbuf_writer(&out);
        LNV_REQUIRE(lnvl_lsp_server_create(al, &srv) == LNV_OK);
        LNV_CHECK_EQ_INT(lnvl_lsp_server_run(srv, &rd, &wr), 0);
        lnvl_lsp_server_destroy(srv);
        lnv_strbuf_destroy(&out);
    }

    lnv_tracking_allocator_stats(&tr, &st);
    LNV_CHECK_EQ_INT(st.live_bytes, 0u);
    lnv_tracking_allocator_destroy(&tr);
}

static void test_locale_numeric_json(void)
{
    static const char *const k_cands[] = {
#if defined(_WIN32)
        "de-DE", "de_DE.UTF-8", "German_Germany.1252", "fr-FR"
#else
        "de_DE.UTF-8", "de_DE.utf8", "de_DE", "fr_FR.UTF-8"
#endif
    };
    char saved[256];
    const char *orig = setlocale(LC_ALL, NULL);
    bool active = false;
    size_t i;
    if (orig == NULL || strlen(orig) >= sizeof(saved)) {
        fprintf(stdout, "[SKIP] layout.lsp.locale_numeric_json: failed to snapshot current locale\n");
        return;
    }
    memcpy(saved, orig, strlen(orig) + 1u);
    for (i = 0u; i < sizeof(k_cands) / sizeof(k_cands[0]); i++) {
        if (setlocale(LC_ALL, k_cands[i]) != NULL) {
            const struct lconv *lc = localeconv();
            if (lc != NULL && lc->decimal_point != NULL && lc->decimal_point[0] == ',') {
                active = true;
                break;
            }
        }
    }
    if (!active) {
        (void)setlocale(LC_ALL, saved);
        fprintf(stdout, "[SKIP] layout.lsp.locale_numeric_json: no comma-decimal locale installed\n");
        return;
    }

    {
        static const char k_json[] = "{\"a\":0.5,\"b\":-12.75,\"c\":1.5e-3}";
        LnvTrackingAllocator tr;
        LnvJsonDoc *doc = NULL;
        LnvAllocStats st;
        if (lnv_tracking_allocator_init(&tr, NULL) == LNV_OK) {
            if (lnv_json_parse(&tr.iface, k_json, strlen(k_json), NULL, &doc, NULL) == LNV_OK) {
                const LnvJsonValue *va = lnv_json_find(lnv_json_root(doc), "a");
                const LnvJsonValue *vb = lnv_json_find(lnv_json_root(doc), "b");
                const LnvJsonValue *vc = lnv_json_find(lnv_json_root(doc), "c");
                LNV_CHECK(lnv_json_type(va) == LNV_JSON_DOUBLE && fabs(json_f64_(va) - 0.5) < 1e-12);
                LNV_CHECK(lnv_json_type(vb) == LNV_JSON_DOUBLE && fabs(json_f64_(vb) - (-12.75)) < 1e-12);
                LNV_CHECK(lnv_json_type(vc) == LNV_JSON_DOUBLE && fabs(json_f64_(vc) - 0.0015) < 1e-12);
                lnv_json_doc_destroy(doc);
            } else {
                LNV_CHECK(0);
            }
            lnv_tracking_allocator_stats(&tr, &st);
            LNV_CHECK_EQ_U64(st.live_bytes, 0u);
            lnv_tracking_allocator_destroy(&tr);
        }
    }

    (void)setlocale(LC_ALL, saved);
}

/* KI-124 (11#12): build_relative_uri_ must scan only [0, rel_len) so later "..." in the file
 * does not break uses definition, and embedded NUL before ".." cannot bypass traversal checks. */
static void test_qa_definition_relative_uri_bounds(void)
{
    LnvTrackingAllocator tr;
    const LnvAllocator *al;
    LnvlLspServer *srv = NULL;
    LnvStrBuf msg, out_buf;
    LnvlRpcWriter wr;
    LnvJsonDoc *resp = NULL;
    LnvAllocStats st;

    LNV_REQUIRE(lnv_tracking_allocator_init(&tr, lnv_default_allocator()) == LNV_OK);
    al = &tr.iface;
    lnv_strbuf_init(&msg, al);
    lnv_strbuf_init(&out_buf, al);
    wr = lnvl_rpc_strbuf_writer(&out_buf);
    LNV_REQUIRE(lnvl_lsp_server_create(al, &srv) == LNV_OK);

    /* Initialize */
    {
        static const char k_init[] = "{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"initialize\",\"params\":{}}";
        LNV_CHECK_OK(lnvl_lsp_server_handle_message(srv, k_init, strlen(k_init), &wr));
        lnv_strbuf_clear(&out_buf);
    }

    /* Case A: valid uses = { "button.lnvl" } followed by "Loading..." later in the document. */
    {
        static const char k_doc[] =
            "--! lnvl 1\n"
            "{ Column;\n"
            "    uses = { \"button.lnvl\"; };\n"
            "    { Text; text = \"Loading...\"; };\n"
            "}\n";
        const char *uri = NULL;
        lnv_strbuf_clear(&msg);
        LNV_CHECK_OK(lnv_strbuf_append_cstr(&msg,
            "{\"jsonrpc\":\"2.0\",\"method\":\"textDocument/didOpen\",\"params\":{\"textDocument\":{"
            "\"uri\":\"file:///proj/ui/main.lnvl\",\"languageId\":\"lnvl\",\"version\":1,\"text\":"));
        LNV_CHECK_OK(append_json_string_(&msg, k_doc, strlen(k_doc)));
        LNV_CHECK_OK(lnv_strbuf_append_cstr(&msg, "}}}"));
        LNV_CHECK_OK(lnvl_lsp_server_handle_message(srv, lnv_strbuf_cstr(&msg), msg.len, &wr));
        lnv_strbuf_clear(&out_buf);

        {
            static const char k_def[] =
                "{\"jsonrpc\":\"2.0\",\"id\":2,\"method\":\"textDocument/definition\",\"params\":{"
                "\"textDocument\":{\"uri\":\"file:///proj/ui/main.lnvl\"},"
                "\"position\":{\"line\":2,\"character\":16}}}";
            LNV_CHECK_OK(lnvl_lsp_server_handle_message(srv, k_def, strlen(k_def), &wr));
            LNV_REQUIRE(extract_last_frame_(al, &out_buf, &resp, NULL));
            {
                const LnvJsonValue *res = lnv_json_find(lnv_json_root(resp), "result");
                LNV_CHECK(lnv_json_type(res) == LNV_JSON_OBJECT);
                LNV_CHECK(lnv_json_get_cstr(lnv_json_find(res, "uri"), &uri) == LNV_OK);
                if (uri != NULL) LNV_CHECK(strcmp(uri, "file:///proj/ui/button.lnvl") == 0);
            }
            lnv_json_doc_destroy(resp);
        }
    }

    /* Case B: embedded NUL before "../.." must be rejected (result == null). */
    {
        static const char k_open[] =
            "{\"jsonrpc\":\"2.0\",\"method\":\"textDocument/didOpen\",\"params\":{\"textDocument\":{"
            "\"uri\":\"file:///proj/ui/evil.lnvl\",\"languageId\":\"lnvl\",\"version\":1,"
            "\"text\":\"--! lnvl 1\\n{ Column; uses = { \\\"a\\u0000/../../etc/passwd\\\"; }; }\\n\"}}}";
        static const char k_def[] =
            "{\"jsonrpc\":\"2.0\",\"id\":3,\"method\":\"textDocument/definition\",\"params\":{"
            "\"textDocument\":{\"uri\":\"file:///proj/ui/evil.lnvl\"},"
            "\"position\":{\"line\":1,\"character\":22}}}";
        lnv_strbuf_clear(&out_buf);
        LNV_CHECK_OK(lnvl_lsp_server_handle_message(srv, k_open, strlen(k_open), &wr));
        lnv_strbuf_clear(&out_buf);
        LNV_CHECK_OK(lnvl_lsp_server_handle_message(srv, k_def, strlen(k_def), &wr));
        LNV_REQUIRE(extract_last_frame_(al, &out_buf, &resp, NULL));
        {
            const LnvJsonValue *res = lnv_json_find(lnv_json_root(resp), "result");
            LNV_CHECK(lnv_json_type(res) == LNV_JSON_NULL);
        }
        lnv_json_doc_destroy(resp);
    }

    lnvl_lsp_server_destroy(srv);
    lnv_strbuf_destroy(&out_buf);
    lnv_strbuf_destroy(&msg);
    lnv_tracking_allocator_stats(&tr, &st);
    LNV_CHECK_EQ_U64(st.live_bytes, 0u);
    lnv_tracking_allocator_destroy(&tr);
}

/* KI-125 (11#13): default UTF-16 semanticTokens/full on a long single-line file must scan bytes
 * linearly O(L), not O(N^2) from line start per token. Asserted via deterministic byte counter. */
static void test_qa_semtok_utf16_linear_single_line(void)
{
    LnvTrackingAllocator tr;
    const LnvAllocator *al;
    LnvlLspServer *srv = NULL;
    LnvStrBuf src, msg, out_buf;
    LnvlRpcWriter wr;
    LnvJsonDoc *resp = NULL;
    LnvAllocStats st;
    uint32_t i;
    uint64_t scanned = 0u;

    LNV_REQUIRE(lnv_tracking_allocator_init(&tr, lnv_default_allocator()) == LNV_OK);
    al = &tr.iface;
    lnv_strbuf_init(&src, al);
    lnv_strbuf_init(&msg, al);
    lnv_strbuf_init(&out_buf, al);
    wr = lnvl_rpc_strbuf_writer(&out_buf);
    LNV_REQUIRE(lnvl_lsp_server_create(al, &srv) == LNV_OK);

    /* Default initialize -> LNVL_POS_UTF16. */
    {
        static const char k_init[] = "{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"initialize\",\"params\":{}}";
        LNV_CHECK_OK(lnvl_lsp_server_handle_message(srv, k_init, strlen(k_init), &wr));
        lnv_strbuf_clear(&out_buf);
    }

    /* Single-line document with 800 fields (~16 KB, including a 4-byte UTF-8 emoji). */
    LNV_CHECK_OK(lnv_strbuf_append_cstr(&src, "--! lnvl 1\n{ Column; text = \"\xF0\x9F\x98\x80\"; "));
    for (i = 0u; i < 800u; ++i) {
        LNV_CHECK_OK(lnv_strbuf_appendf(&src, "p%u = %u; ", (unsigned)i, (unsigned)i));
    }
    LNV_CHECK_OK(lnv_strbuf_append_cstr(&src, "}\n"));

    LNV_CHECK_OK(lnv_strbuf_append_cstr(&msg,
        "{\"jsonrpc\":\"2.0\",\"method\":\"textDocument/didOpen\",\"params\":{\"textDocument\":{"
        "\"uri\":\"file:///single.lnvl\",\"languageId\":\"lnvl\",\"version\":1,\"text\":"));
    LNV_CHECK_OK(append_json_string_(&msg, lnv_strbuf_cstr(&src), src.len));
    LNV_CHECK_OK(lnv_strbuf_append_cstr(&msg, "}}}"));
    LNV_CHECK_OK(lnvl_lsp_server_handle_message(srv, lnv_strbuf_cstr(&msg), msg.len, &wr));
    lnv_strbuf_clear(&out_buf);

    lnvl_lsp_pos_reset_scan_counter_();
    {
        static const char k_req[] =
            "{\"jsonrpc\":\"2.0\",\"id\":2,\"method\":\"textDocument/semanticTokens/full\",\"params\":{"
            "\"textDocument\":{\"uri\":\"file:///single.lnvl\"}}}";
        LNV_CHECK_OK(lnvl_lsp_server_handle_message(srv, k_req, strlen(k_req), &wr));
        scanned = lnvl_lsp_pos_utf16_bytes_scanned_();
        LNV_REQUIRE(extract_last_frame_(al, &out_buf, &resp, NULL));
        {
            const LnvJsonValue *data = lnv_json_find(lnv_json_find(lnv_json_root(resp), "result"), "data");
            LNV_REQUIRE(lnv_json_type(data) == LNV_JSON_ARRAY);
            LNV_CHECK(lnv_json_count(data) >= 800u * 5u);
        }
        lnv_json_doc_destroy(resp);
    }

    /* Linear rolling cursor scans <= 2 * src.len; O(N^2) rescanning scans > 20,000,000 bytes! */
    LNV_CHECK(scanned <= (uint64_t)src.len * 2u);

    lnvl_lsp_server_destroy(srv);
    lnv_strbuf_destroy(&out_buf);
    lnv_strbuf_destroy(&msg);
    lnv_strbuf_destroy(&src);
    lnv_tracking_allocator_stats(&tr, &st);
    LNV_CHECK_EQ_U64(st.live_bytes, 0u);
    lnv_tracking_allocator_destroy(&tr);
}

/* KI-2054: a message has a fixed size and can end inside a character of the user's text; the answer is still UTF-8. */
static void test_cut_message(void)
{
    uint32_t pad;
    for (pad = 0u; pad < 3u; pad++) {
        LnvTrackingAllocator tr;
        LnvlLspServer *srv = NULL;
        LnvStrBuf out_buf, text, msg;
        LnvlRpcWriter wr;
        LnvJsonDoc *resp = NULL;
        LnvAllocStats st;
        const char *said = NULL;
        const char *init = "{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"initialize\",\"params\":{}}";
        uint32_t i;
        lnv_tracking_allocator_init(&tr, NULL);
        lnv_strbuf_init(&out_buf, &tr.iface);
        lnv_strbuf_init(&text, &tr.iface);
        lnv_strbuf_init(&msg, &tr.iface);
        wr = lnvl_rpc_strbuf_writer(&out_buf);
        LNV_REQUIRE(lnvl_lsp_server_create(&tr.iface, &srv) == LNV_OK);
        LNV_CHECK_OK(lnvl_lsp_server_handle_message(srv, init, strlen(init), &wr));
        LNV_CHECK_OK(lnv_strbuf_append_cstr(&text, "--! lnvl 1\n{ Text; [\"aa"));
        text.len -= pad;
        for (i = 0u; i < 200u; i++) LNV_CHECK_OK(lnv_strbuf_append_cstr(&text, "\xE4\xBD\xA0"));
        LNV_CHECK_OK(lnv_strbuf_append_cstr(&text, "\"] = 1; }"));
        LNV_CHECK_OK(lnv_strbuf_append_cstr(&msg, "{\"jsonrpc\":\"2.0\",\"method\":\"textDocument/didOpen\",\"params\":{"
                                                  "\"textDocument\":{\"uri\":\"file:///c.lnvl\",\"version\":1,\"text\":"));
        LNV_CHECK_OK(append_json_string_(&msg, text.data, text.len));
        LNV_CHECK_OK(lnv_strbuf_append_cstr(&msg, "}}}"));
        lnv_strbuf_clear(&out_buf);
        LNV_CHECK_OK(lnvl_lsp_server_handle_message(srv, msg.data, msg.len, &wr));
        LNV_CHECK(extract_last_frame_(&tr.iface, &out_buf, &resp, NULL));   /* also checks UTF-8 */
        LNV_CHECK(lnv_json_get_cstr(lnv_json_find(lnv_json_at(lnv_json_find(lnv_json_find(lnv_json_root(resp), "params"),
                                                                            "diagnostics"), 0u), "message"), &said) == LNV_OK);
        LNV_CHECK(said != NULL && strstr(said, "\xE4\xBD\xA0\xE4\xBD\xA0") != NULL);
        lnv_json_doc_destroy(resp);
        lnvl_lsp_server_destroy(srv);
        lnv_strbuf_destroy(&msg);
        lnv_strbuf_destroy(&text);
        lnv_strbuf_destroy(&out_buf);
        lnv_tracking_allocator_stats(&tr, &st);
        LNV_CHECK_EQ_U64(st.live_bytes, 0u);
        lnv_tracking_allocator_destroy(&tr);
    }
}

/* Messages with a wrong value somewhere: the code of the error, or 0 for a part of the answer ("" = no answer). */
static void test_wrong_messages(void)
{
    static const struct { const char *msg; int code; const char *part; } cases[] = {
        {"{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"initialize\",\"params\":{}}", 0, "\"id\":1,"},
        {"{\"method\":\"textDocument/didOpen\",\"params\":{\"textDocument\":{\"uri\":\"file:///w.lnvl\",\"version\":7,"
         "\"text\":\"--! lnvl 1\\n{ Text }\\n\"}}}", 0, "\"version\":7"},
        {"[]", -32600, NULL},
        {"{", -32700, NULL},
        {"{\"id\":1.5,\"method\":\"shutdown\"}", -32600, NULL},
        {"{\"id\":true,\"method\":\"shutdown\"}", -32600, NULL},
        {"{\"id\":18446744073709551615,\"method\":\"no/such\"}", -32601, "\"id\":18446744073709551615,"},
        {"{\"id\":\"a\\u0000\\\"\",\"method\":\"no/such\"}", -32601, "\"id\":\"a\\u0000\\\"\","},
        {"{\"id\":2,\"method\":\"textDocument/hover\",\"params\":{\"textDocument\":{\"uri\":\"file:///w.lnvl\"},"
         "\"position\":{\"line\":4294967296,\"character\":0}}}", -32602, NULL},
        {"{\"id\":2,\"method\":\"textDocument/hover\",\"params\":{\"textDocument\":{\"uri\":\"file:///w.lnvl\"},"
         "\"position\":{\"line\":-1,\"character\":0}}}", -32602, NULL},
        {"{\"id\":2,\"method\":\"textDocument/hover\",\"params\":{\"textDocument\":{\"uri\":\"file:///w.lnvl\"},"
         "\"position\":{\"line\":1.0,\"character\":3}}}", 0, "\"result\":"},
        {"{\"method\":\"textDocument/didChange\",\"params\":{\"textDocument\":{\"uri\":\"file:///w.lnvl\",\"version\":8},"
         "\"contentChanges\":{\"a\":{\"text\":\"x\"}}}}", 0, ""},
        {"{\"method\":\"textDocument/didChange\",\"params\":{\"textDocument\":{\"uri\":\"file:///w.lnvl\"},"
         "\"contentChanges\":[1,{\"text\":2}]}}", 0, "\"version\":7"},   /* keeps the number it had */
        {"{\"id\":null,\"method\":\"shutdown\"}", 0, "\"result\":null"},
    };
    LnvTrackingAllocator tr;
    LnvlLspServer *srv = NULL;
    LnvStrBuf out;
    LnvlRpcWriter wr;
    LnvAllocStats st;
    uint32_t i;
    lnv_tracking_allocator_init(&tr, NULL);
    lnv_strbuf_init(&out, &tr.iface);
    wr = lnvl_rpc_strbuf_writer(&out);
    LNV_REQUIRE(lnvl_lsp_server_create(&tr.iface, &srv) == LNV_OK);
    for (i = 0u; i < LNV_ARRAY_COUNT(cases); i++) {
        LnvJsonDoc *resp = NULL;
        int64_t code = 0;
        bool answered, ok;
        lnv_strbuf_clear(&out);
        LNV_CHECK_OK(lnvl_lsp_server_handle_message(srv, cases[i].msg, strlen(cases[i].msg), &wr));
        answered = extract_last_frame_(&tr.iface, &out, &resp, NULL);
        (void)lnv_json_get_i64(lnv_json_find(lnv_json_find(lnv_json_root(resp), "error"), "code"), &code);
        ok = answered == (cases[i].part == NULL || cases[i].part[0] != '\0') && code == cases[i].code &&
             (cases[i].part == NULL || strstr(lnv_strbuf_cstr(&out), cases[i].part) != NULL);
        if (!ok) lnv_test_failf(__FILE__, __LINE__, "case %u: %s", (unsigned)i, lnv_strbuf_cstr(&out));
        lnv_json_doc_destroy(resp);
    }
    lnvl_lsp_server_destroy(srv);
    lnv_strbuf_destroy(&out);
    lnv_tracking_allocator_stats(&tr, &st);
    LNV_CHECK_EQ_U64(st.live_bytes, 0u);
    lnv_tracking_allocator_destroy(&tr);
}

/* ==== Widgets of the application (RFC-0043 §9.4) ============================================= */

typedef struct WidgetSrv_ {
    LnvTrackingAllocator tr;
    LnvlLspServer *srv;
    LnvStrBuf out;
    LnvlRpcWriter wr;
} WidgetSrv_;

static void ws_open_(WidgetSrv_ *w)
{
    lnv_tracking_allocator_init(&w->tr, NULL);
    lnv_strbuf_init(&w->out, &w->tr.iface);
    w->wr = lnvl_rpc_strbuf_writer(&w->out);
    LNV_CHECK_OK(lnvl_lsp_server_create(&w->tr.iface, &w->srv));
}

static void ws_close_(WidgetSrv_ *w)
{
    LnvAllocStats st;
    lnvl_lsp_server_destroy(w->srv);
    lnv_strbuf_destroy(&w->out);
    lnv_tracking_allocator_stats(&w->tr, &st);
    LNV_CHECK_EQ_U64(st.live_bytes, 0u);
    lnv_tracking_allocator_destroy(&w->tr);
}

/* What the server answers to `msg`; "" = nothing. */
static const char *ws_say_(WidgetSrv_ *w, const char *msg)
{
    lnv_strbuf_clear(&w->out);
    LNV_CHECK_OK(lnvl_lsp_server_handle_message(w->srv, msg, strlen(msg), &w->wr));
    return lnv_strbuf_cstr(&w->out);
}

static const char *ws_text_(WidgetSrv_ *w, const char *text)
{
    LnvStrBuf msg;
    const char *r;
    lnv_strbuf_init(&msg, NULL);
    LNV_CHECK_OK(lnv_strbuf_append_cstr(&msg, "{\"method\":\"textDocument/didOpen\",\"params\":{\"textDocument\":{\"uri\":\"file:///w.lnvl\","
                                              "\"version\":1,\"text\":"));
    LNV_CHECK_OK(append_json_string_(&msg, text, strlen(text)));
    LNV_CHECK_OK(lnv_strbuf_append_cstr(&msg, "}}}"));
    r = ws_say_(w, lnv_strbuf_cstr(&msg));
    lnv_strbuf_destroy(&msg);
    return r;
}

/* `what`: "completion" or "hover", in the second line of the text. */
static const char *ws_ask_(WidgetSrv_ *w, const char *what, uint32_t character)
{
    char msg[256];
    snprintf(msg, sizeof(msg), "{\"id\":5,\"method\":\"textDocument/%s\",\"params\":{\"textDocument\":{\"uri\":\"file:///w.lnvl\"},"
             "\"position\":{\"line\":1,\"character\":%u}}}", what, (unsigned)character);
    return ws_say_(w, msg);
}

static const char k_ws_hex_[] =
    "{ \"format\": 1, \"widgets\": [ { \"name\": \"HexView\", \"base\": \"ScrollArea\", \"content\": \"none\", \"focusable\": true,\n"
    "  \"properties\": [ { \"name\": \"bytesPerRow\", \"type\": \"Int32\", \"min\": 1, \"max\": 64 },\n"
    "    { \"name\": \"radix\", \"type\": \"Enum\", \"values\": [ \"hex\", \"octal\" ] },\n"
    "    { \"name\": \"ruler\", \"type\": \"NodeRef\" }, { \"name\": \"column\", \"type\": \"Int32\", \"attached\": true },\n"
    "    { \"name\": \"shade\", \"type\": \"Enum\", \"values\": [ \"thin\", \"thick\" ], \"inherits\": true },\n"
    "    { \"name\": \"shadow\", \"type\": \"NodeRef\", \"inherits\": true }, { \"name\": \"tint\", \"type\": \"Color\", \"inherits\": true } ],\n"
    "  \"events\": [ { \"name\": \"onHexEdit\", \"routing\": \"bubble\" } ] },\n"
    "  { \"name\": \"Second\", \"base\": \"Node\", \"content\": \"none\", \"properties\": [\n"
    "    { \"name\": \"shade\", \"type\": \"Enum\", \"values\": [ \"thin\", \"thick\" ], \"inherits\": true } ] } ] }\n";

/* How often `item` is in the list. */
static uint32_t ws_count_(const char *list, const char *item)
{
    uint32_t n = 0u;
    for (; (list = strstr(list, item)) != NULL; list += strlen(item)) n++;
    return n;
}

/* The editor knows them everywhere: errors, completion and hover. */
static void test_widgets_of_the_application(void)
{
    WidgetSrv_ w;
    char why[LNVL_WIDGETS_ERROR_BYTES];
    const char *a;
    ws_open_(&w);
    LNV_CHECK_OK(lnvl_lsp_server_add_widgets_json(w.srv, "ui/widgets.json", k_ws_hex_, strlen(k_ws_hex_), why, sizeof(why)));
    LNV_CHECK(why[0] == '\0');
    (void)ws_say_(&w, "{\"id\":1,\"method\":\"initialize\",\"params\":{}}");
    LNV_CHECK(strcmp(ws_say_(&w, "{\"method\":\"initialized\",\"params\":{}}"), "") == 0); /* nothing is wrong */

    a = ws_text_(&w, "--! lnvl 1\n{ HexView; bytesPerRow = 16; radix = \"octal\"; onHexEdit = \"e\"; [\"HexView.column\"] = 1; }\n");
    LNV_CHECK(strstr(a, "\"diagnostics\":[]") != NULL);
    a = ws_text_(&w, "--! lnvl 1\n{ HexView; bytesPerRwo = 16; }\n");
    LNV_CHECK(strstr(a, "\"LNVL3002\"") != NULL && strstr(a, "did you mean 'bytesPerRow'?") != NULL);
    a = ws_text_(&w, "--! lnvl 1\n{ HexView; ruler = nil; }\n");
    LNV_CHECK(strstr(a, "property 'ruler' of 'HexView' can only be set in C") != NULL);

    /* the name of the widget */
    (void)ws_text_(&w, "--! lnvl 1\n{ Hex; }\n");
    a = ws_ask_(&w, "completion", 5u);
    LNV_CHECK(strstr(a, "\"HexView\"") != NULL && strstr(a, "Widget of the application") != NULL);
    (void)ws_text_(&w, "--! lnvl 1\n{ But; }\n");
    LNV_CHECK(strstr(ws_ask_(&w, "completion", 5u), "Built-in widget") != NULL);
    /* its properties and events, and what it has from its base */
    (void)ws_text_(&w, "--! lnvl 1\n{ HexView; ; }\n");
    a = ws_ask_(&w, "completion", 11u);
    LNV_CHECK(strstr(a, "\"bytesPerRow\"") != NULL && strstr(a, "\"onHexEdit\"") != NULL && strstr(a, "\"smoothScroll\"") != NULL);
    LNV_CHECK(strstr(a, "HexView.column") != NULL);
    LNV_CHECK(strstr(a, "\"ruler\"") == NULL); /* a layout cannot set it */
    /* the names of values */
    (void)ws_text_(&w, "--! lnvl 1\n{ HexView; radix = \"o\"; }\n");
    LNV_CHECK(strstr(ws_ask_(&w, "completion", 21u), "\"octal\"") != NULL);
    /* hover */
    (void)ws_text_(&w, "--! lnvl 1\n{ HexView; bytesPerRow = 16; ruler = nil; }\n");
    a = ws_ask_(&w, "hover", 4u);
    LNV_CHECK(strstr(a, "widget HexView : ScrollArea") != NULL && strstr(a, "Focusable: `true`") != NULL);
    a = ws_ask_(&w, "hover", 14u);
    LNV_CHECK(strstr(a, "HexView.bytesPerRow: Int32") != NULL && strstr(a, "`[1, 64]`") != NULL && strstr(a, "only be set") == NULL);
    a = ws_ask_(&w, "hover", 33u);
    LNV_CHECK(strstr(a, "HexView.ruler") != NULL && strstr(a, "Can only be set in C.") != NULL);
    (void)ws_text_(&w, "--! lnvl 1\n{ HexView; smoothScroll = true; }\n");
    LNV_CHECK(strstr(ws_ask_(&w, "hover", 14u), "ScrollArea.smoothScroll: Bool") != NULL);
    /* One that is inherited is a property of all widgets, and is there once. */
    a = ws_text_(&w, "--! lnvl 1\n{ Column; shade = \"thin\"; { HexView; }; }\n");
    LNV_CHECK(strstr(a, "\"diagnostics\":[]") != NULL);
    a = ws_ask_(&w, "hover", 12u);
    LNV_CHECK(strstr(a, ".shade: Enum") != NULL && strstr(a, "`thin`, `thick`") != NULL);
    (void)ws_text_(&w, "--! lnvl 1\n{ Column; shade = \"t\"; }\n");
    a = ws_ask_(&w, "completion", 20u);
    LNV_CHECK(strstr(a, "\"thin\"") != NULL && strstr(a, "\"thick\"") != NULL);
    (void)ws_text_(&w, "--! lnvl 1\n{ Column; ; }\n");
    a = ws_ask_(&w, "completion", 10u);
    LNV_CHECK_EQ_U64(ws_count_(a, "\"label\":\"shade\""), 1u);
    LNV_CHECK_EQ_U64(ws_count_(a, "\"label\":\"tint\""), 1u);
    LNV_CHECK(strstr(a, "\"bytesPerRow\"") == NULL && strstr(a, "\"shadow\"") == NULL);
    (void)ws_text_(&w, "--! lnvl 1\n{ Column; bytesPerRow = 1; onHexEdit = \"e\"; none = 1; }\n"); /* not for a Column */
    LNV_CHECK(strstr(ws_ask_(&w, "hover", 12u), "\"result\":null") != NULL);
    LNV_CHECK(strstr(ws_ask_(&w, "hover", 30u), "event HexView.onHexEdit") != NULL);
    LNV_CHECK(strstr(ws_ask_(&w, "hover", 47u), "\"result\":null") != NULL);
    (void)ws_text_(&w, "--! lnvl 1\n{ HexView; ; }\n");
    LNV_CHECK_EQ_U64(ws_count_(ws_ask_(&w, "completion", 11u), "\"label\":\"shade\""), 1u);
    (void)ws_text_(&w, "--! lnvl 1\n{ Second; ; }\n");
    LNV_CHECK_EQ_U64(ws_count_(ws_ask_(&w, "completion", 10u), "\"label\":\"shade\""), 1u);
    (void)ws_text_(&w, "--! lnvl 1\n{ NoSuch; ; }\n");
    LNV_CHECK_EQ_U64(ws_count_(ws_ask_(&w, "completion", 10u), "\"label\":\"shade\""), 0u);
    ws_close_(&w);
}

/* A wrong file does not stop the server: it says so once and goes on with what is right. */
static void test_wrong_widgets(void)
{
    static const char broken[] = "{ \"format\": 1,\n \"widgets\": [ { \"name\": \"Half\", \"content\": \"none\" }, 3 ] }";
    static const char later[] = "{ \"format\": 9 }";
    WidgetSrv_ w;
    char why[LNVL_WIDGETS_ERROR_BYTES];
    const char *a;
    int64_t left;
    LnvResult r = LNV_ERR_OUT_OF_MEMORY;
    ws_open_(&w);
    LNV_CHECK_EQ_INT(lnvl_lsp_server_add_widgets_json(w.srv, "a.json", broken, strlen(broken), why, sizeof(why)), LNV_ERR_INVALID_DATA);
    LNV_CHECK(strcmp(why, "a.json:2: expected { \"name\": ... }") == 0);
    LNV_CHECK_EQ_INT(lnvl_lsp_server_add_widgets_json(w.srv, "b.json", later, strlen(later), why, sizeof(why)), LNV_ERR_UNSUPPORTED);
    LNV_CHECK_EQ_INT(lnvl_lsp_server_add_widgets(w.srv, "there/is/none.json", why, sizeof(why)), LNV_ERR_IO);
    LNV_CHECK_OK(lnvl_lsp_server_add_widgets_json(w.srv, "hex.json", k_ws_hex_, strlen(k_ws_hex_), why, sizeof(why)));
    LNV_CHECK(strstr(ws_say_(&w, "{\"id\":1,\"method\":\"initialize\",\"params\":{}}"), "window/showMessage") == NULL);
    a = ws_say_(&w, "{\"method\":\"initialized\",\"params\":{}}");
    LNV_CHECK(strstr(a, "\"method\":\"window/showMessage\",\"params\":{\"type\":1,\"message\":\"--widgets: a.json:2: expected") != NULL);
    LNV_CHECK(strstr(a, "\\n--widgets: b.json:1: 'format' is 9: a later version of Lunivect") != NULL);
    LNV_CHECK(strstr(a, "\\n--widgets: there/is/none.json: cannot open the file\"}}") != NULL);
    LNV_CHECK(strcmp(ws_say_(&w, "{\"method\":\"initialized\",\"params\":{}}"), "") == 0);
    a = ws_text_(&w, "--! lnvl 1\n{ Column; { HexView; bytesPerRow = 2; }; { Button; text = \"b\"; }; { Half; }; }\n");
    LNV_CHECK(strstr(a, "unknown widget or component 'Half'") != NULL && strstr(a, "'HexView'") == NULL);
    /* Only wrong files: the built-in widgets are there. */
    ws_close_(&w);
    ws_open_(&w);
    LNV_CHECK_EQ_INT(lnvl_lsp_server_add_widgets_json(w.srv, "a.json", broken, strlen(broken), why, sizeof(why)), LNV_ERR_INVALID_DATA);
    (void)ws_say_(&w, "{\"id\":1,\"method\":\"initialize\",\"params\":{}}");
    LNV_CHECK(strstr(ws_text_(&w, "--! lnvl 1\n{ Button; text = \"b\"; }\n"), "\"diagnostics\":[]") != NULL);
    LNV_CHECK_EQ_INT(lnvl_lsp_server_add_widgets(NULL, "a", why, sizeof(why)), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnvl_lsp_server_add_widgets_json(w.srv, "a", NULL, 0u, why, sizeof(why)), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnvl_lsp_server_add_widgets(w.srv, "a", NULL, 0u), LNV_ERR_INVALID_ARGUMENT);
    ws_close_(&w);
    /* No memory: an error each time, and then it works. */
    ws_open_(&w);
    for (left = 0; r != LNV_OK && left < 200; ++left) {
        memset(why, 'x', sizeof(why) - 1u);
        why[sizeof(why) - 1u] = '\0';
        lnv_tracking_allocator_fail_after(&w.tr, left);
        r = lnvl_lsp_server_add_widgets_json(w.srv, "hex.json", k_ws_hex_, strlen(k_ws_hex_), why, sizeof(why));
        lnv_tracking_allocator_fail_after(&w.tr, -1);
        LNV_CHECK(r == LNV_OK || r == LNV_ERR_OUT_OF_MEMORY);
        LNV_CHECK(why[0] == '\0' || (r != LNV_OK && strcmp(why, "hex.json: out of memory") == 0));
    }
    LNV_CHECK_OK(r);
    ws_close_(&w);
}

/* ==== Colors beyond sRGB (RFC-0055 §4.6) ==================================================== */

/* textDocument/colorPresentation for the color in columns `from`..`to` of the second line, picked as r, g, b, a in 0..255. */
static const char *ws_present_(WidgetSrv_ *w, uint32_t from, uint32_t to, const uint8_t c[4])
{
    char msg[400];
    snprintf(msg, sizeof(msg), "{\"id\":6,\"method\":\"textDocument/colorPresentation\",\"params\":{\"textDocument\":{\"uri\":\"file:///w.lnvl\"},"
             "\"color\":{\"red\":%.6g,\"green\":%.6g,\"blue\":%.6g,\"alpha\":%.6g},\"range\":{\"start\":{\"line\":1,\"character\":%u},"
             "\"end\":{\"line\":1,\"character\":%u}}}}", c[0] / 255.0, c[1] / 255.0, c[2] / 255.0, c[3] / 255.0, (unsigned)from, (unsigned)to);
    return ws_say_(w, msg);
}

/* The picker shows the nearest color that sRGB has. What was written stays the first choice as long as the color is not changed. */
static void test_wide_colors(void)
{
    static const char k_p3[] = "color(display-p3 1 0.45 0.1)", k_lch[] = "oklch(0.72 0.3 145 / 0.5)";
    const LnvColor8 p3 = lnv_color_fit_srgb8(lnv_color_p3(1.0f, 0.45f, 0.1f, 1.0f));
    const uint8_t is[4] = {p3.r, p3.g, p3.b, p3.a}, red[4] = {255u, 0u, 0u, 255u}, half[4] = {255u, 0u, 0u, 128u};
    const LnvColor8 p3_red = lnv_color_fit_srgb8(lnv_color_p3(1.0f, 0.0f, 0.0f, 1.0f));
    const uint8_t is_red[4] = {p3_red.r, p3_red.g, p3_red.b, p3_red.a};
    WidgetSrv_ w;
    char want[256], text[256];
    const char *a, *at;
    uint32_t col;
    ws_open_(&w);
    (void)ws_say_(&w, "{\"id\":1,\"method\":\"initialize\",\"params\":{}}");
    (void)ws_say_(&w, "{\"method\":\"initialized\",\"params\":{}}");
    snprintf(text, sizeof(text), "--! lnvl 1\n{ Text; background = \"%s\"; foreground = \"%s\"; text = \"oklch(1 2)\"; }\n", k_p3, k_lch);
    a = ws_text_(&w, text);
    LNV_CHECK(strstr(a, "\"diagnostics\":[]") != NULL);
    a = ws_say_(&w, "{\"id\":5,\"method\":\"textDocument/documentColor\",\"params\":{\"textDocument\":{\"uri\":\"file:///w.lnvl\"}}}");
    LNV_CHECK_EQ_INT(ws_count_(a, "\"color\":{"), 2);
    snprintf(want, sizeof(want), "\"red\":%.6g,\"green\":%.6g,\"blue\":%.6g,\"alpha\":1}", is[0] / 255.0, is[1] / 255.0, is[2] / 255.0);
    LNV_CHECK(strstr(a, want) != NULL);

    col = (uint32_t)(strstr(text, k_p3) - strchr(text, '\n')) - 1u;
    a = ws_present_(&w, col, col + (uint32_t)strlen(k_p3), is);
    LNV_CHECK_EQ_INT(ws_count_(a, "\"label\""), 3);
    at = strstr(a, "\"label\":\"");
    LNV_CHECK(at != NULL && strncmp(at + 9, k_p3, strlen(k_p3)) == 0);
    LNV_CHECK_EQ_INT(ws_count_(a, k_p3), 2);     /* the label and the text */
    a = ws_present_(&w, col, col + (uint32_t)strlen(k_p3), red);
    at = strstr(a, "\"label\":\"");
    LNV_CHECK(at != NULL && strncmp(at + 9, "#FF0000\"", 8) == 0 && strstr(a, "display-p3") == NULL && strstr(a, "\"#FF0000FF\"") != NULL);
    LNV_CHECK(strstr(a, "\"newText\":\"oklch(0.6280 0.2577 29.23)\"") != NULL);
    a = ws_present_(&w, col, col + (uint32_t)strlen(k_p3), half);
    at = strstr(a, "\"label\":\"");
    LNV_CHECK(at != NULL && strncmp(at + 9, "#FF000080\"", 10) == 0 && strstr(a, " / 0.502)\"") != NULL && ws_count_(a, "\"label\"") == 2u);

    /* A range that is nothing of the kind, and one past the end */
    a = ws_present_(&w, 0u, 5u, is);
    LNV_CHECK(strstr(a, "display-p3") == NULL && ws_count_(a, "\"label\"") == 3u);
    a = ws_present_(&w, 5u, 9999u, is);
    LNV_CHECK(ws_count_(a, "\"label\"") == 3u);

    /* A tab is a space for a color, and has to be written as an escape in the answer */
    (void)ws_text_(&w, "--! lnvl 1\n{ Text; background = \"color(display-p3 1\t0 0)\"; }\n");
    a = ws_present_(&w, 22u, 45u, is_red);
    LNV_CHECK_EQ_INT(ws_count_(a, "color(display-p3 1\\t0 0)\""), 2);
    LNV_CHECK(strchr(a, '\t') == NULL);
    ws_close_(&w);
}

/* The server looks only at what has changed since the last time: it has to know the same things as a whole check. */
static void test_machine_edits(void)
{
    static const char text[] =
        "--! lnvl 1\n"
        "{ Column;\n"
        "  { Text; text = \"a\"; };\n"
        "  { Button; { Text; id = \"go\"; opacity = 0; };\n"
        "    machine = { initial = \"off\"; states = { off = {}; on = { [\"go.opacity\"] = 1; }; };\n"
        "                transitions = { { to = \"on\"; when = bind \"on\"; }; { to = \"off\"; }; }; };\n"
        "  };\n"
        "}\n";
    static const struct {
        uint32_t line, from, to;
        const char *put, *code;                       /* what is said then; NULL: nothing */
    } edits[] = {
        {2u, 18u, 19u, "b", NULL},                    /* beside the machine */
        {3u, 41u, 42u, "1", NULL},                    /* a widget that it moves */
        {4u, 78u, 79u, "0", NULL},                    /* in it */
        {4u, 27u, 30u, "of", "LNVL"},                 /* no such state */
        {4u, 27u, 29u, "off", NULL},
        {3u, 26u, 28u, "gone", "LNVL"},               /* the widget has another name now */
        {3u, 26u, 30u, "go", NULL},
    };
    WidgetSrv_ w;
    char msg[512];
    uint32_t i;
    ws_open_(&w);
    (void)ws_say_(&w, "{\"id\":1,\"method\":\"initialize\",\"params\":{}}");
    (void)ws_say_(&w, "{\"method\":\"initialized\",\"params\":{}}");
    LNV_CHECK(strstr(ws_text_(&w, text), "\"diagnostics\":[]") != NULL);
    for (i = 0u; i < LNV_ARRAY_COUNT(edits); ++i) {
        const char *a;
        snprintf(msg, sizeof(msg), "{\"method\":\"textDocument/didChange\",\"params\":{\"textDocument\":{\"uri\":\"file:///w.lnvl\",\"version\":%u},"
                 "\"contentChanges\":[{\"range\":{\"start\":{\"line\":%u,\"character\":%u},\"end\":{\"line\":%u,\"character\":%u}},\"text\":\"%s\"}]}}",
                 (unsigned)i + 2u, (unsigned)edits[i].line, (unsigned)edits[i].from, (unsigned)edits[i].line, (unsigned)edits[i].to, edits[i].put);
        a = ws_say_(&w, msg);
        if ((strstr(a, "\"diagnostics\":[]") != NULL) != (edits[i].code == NULL)) lnv_test_failf(__FILE__, __LINE__, "edit %u: %.900s", (unsigned)i, a);
        LNV_CHECK(strstr(a, "LNVL3015") == NULL);
    }
    ws_close_(&w);
}

LNV_TEST_SUITE(layout_lsp) = {
    { "layout.lsp.json_rfc8259",      test_json_rfc8259 },
    { "layout.lsp.position_encoding", test_position_encoding_emoji },
    { "layout.lsp.rpc_framing",       test_rpc_framing },
    { "layout.lsp.server_protocol",   test_server_protocol },
    { "layout.lsp.incremental_10k",   test_incremental_10k_lines },
    { "layout.lsp.ide_features",      test_ide_features },
    { "layout.lsp.exit_codes",        test_server_exit_codes },
    { "layout.lsp.effects_completion", test_effects_completion },
    { "layout.lsp.machine_completion", test_machine_completion },
    { "layout.lsp.machine_places", test_machine_places },
    { "layout.lsp.machine_edits", test_machine_edits },
    { "layout.lsp.locale_numeric_json", test_locale_numeric_json },
    { "layout.lsp.qa_definition_relative_uri_bounds", test_qa_definition_relative_uri_bounds },
    { "layout.lsp.cut_message",       test_cut_message },
    { "layout.lsp.wrong_messages",    test_wrong_messages },
    { "layout.lsp.qa_semtok_utf16_linear_single_line", test_qa_semtok_utf16_linear_single_line },
    { "layout.lsp.widgets_of_the_application", test_widgets_of_the_application },
    { "layout.lsp.wrong_widgets",     test_wrong_widgets },
    { "layout.lsp.wide_colors",       test_wide_colors },
};
LNV_TEST_SUITE_COUNT(layout_lsp);
