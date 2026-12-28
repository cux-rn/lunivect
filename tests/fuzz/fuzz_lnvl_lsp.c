/*
 * libFuzzer target: fuzz_lnvl_lsp (T4-LSP-01, ADR-0017 §2.3).
 * SPDX-License-Identifier: MIT
 *
 * Exercises two modes selected by the first input byte:
 *   - Bit 0 == 0: raw byte stream into Content-Length framing + JSON + LSP dispatch.
 *   - Bit 0 == 1: pre-initialized LSP session fed with raw JSON messages and synthetic
 *                 didOpen / incremental didChange / codeAction / formatting sequences.
 * Asserts zero allocator leaks on every input.
 */
#include "lnvl_lsp_server.h"

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

static bool discard_write_(void *user, const char *src, size_t len)
{
    (void)user;
    (void)src;
    (void)len;
    return true;
}

static LnvResult append_json_string_(LnvStrBuf *b, const char *s, size_t len)
{
    LnvJsonWriter w;
    LnvResult r = lnv_json_writer_init(&w, b, 0u);
    if (r != LNV_OK) return r;
    (void)lnv_json_write_string_n(&w, lnv_str_make(s, len));
    return lnv_json_writer_finish(&w);
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    LnvTrackingAllocator tr;
    const LnvAllocator *al;
    LnvlLspServer *srv = NULL;
    LnvlRpcWriter sink = { NULL, discard_write_, NULL };
    LnvAllocStats st;

    if (size == 0u || size > 131072u) return 0;

    lnv_tracking_allocator_init(&tr, NULL);
    al = &tr.iface;

    if (lnvl_lsp_server_create(al, &srv) != LNV_OK) {
        lnv_tracking_allocator_destroy(&tr);
        return 0;
    }

    if ((data[0] & 1u) == 0u) {
        /* Mode A: raw Content-Length stream. */
        LnvlRpcMemIn mem;
        LnvlRpcReader rd;
        mem.data = (const char *)(data + 1);
        mem.len = size - 1u;
        mem.pos = 0u;
        rd = lnvl_rpc_mem_reader(&mem);
        (void)lnvl_lsp_server_run(srv, &rd, &sink);
    } else {
        /* Mode B: pre-initialized session + direct JSON message + incremental didOpen/didChange. */
        const char *init_utf8 =
            "{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"initialize\","
            "\"params\":{\"capabilities\":{\"general\":{\"positionEncodings\":[\"utf-8\"]}}}}";
        const char *init_utf16 =
            "{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"initialize\",\"params\":{}}";
        const char *init_msg = ((data[0] & 2u) != 0u) ? init_utf8 : init_utf16;
        (void)lnvl_lsp_server_handle_message(srv, init_msg, strlen(init_msg), &sink);

        /* Feed raw payload directly as a JSON-RPC body. */
        if (size > 1u) {
            (void)lnvl_lsp_server_handle_message(srv, (const char *)(data + 1), size - 1u, &sink);
        }

        /* Also exercise didOpen -> incremental didChange -> codeAction -> formatting on sanitized UTF-8. */
        if (size > 5u) {
            LnvStrBuf text_utf8, msg;
            uint32_t line = data[1] & 7u;
            uint32_t ch0 = data[2] & 31u;
            uint32_t ch1 = ch0 + (data[3] & 15u);
            size_t body_len = size - 4u;
            size_t split = body_len / 2u;

            lnv_strbuf_init(&text_utf8, al);
            lnv_strbuf_init(&msg, al);
            if (lnv_utf8_sanitize((const char *)(data + 4), split, &text_utf8) == LNV_OK) {
                (void)lnv_strbuf_append_cstr(
                    &msg,
                    "{\"jsonrpc\":\"2.0\",\"method\":\"textDocument/didOpen\",\"params\":{"
                    "\"textDocument\":{\"uri\":\"file:///f.lnvl\",\"languageId\":\"lnvl\",\"version\":1,\"text\":");
                (void)append_json_string_(&msg, lnv_strbuf_cstr(&text_utf8), text_utf8.len);
                (void)lnv_strbuf_append_cstr(&msg, "}}}");
                (void)lnvl_lsp_server_handle_message(srv, lnv_strbuf_cstr(&msg), msg.len, &sink);
            }

            lnv_strbuf_clear(&text_utf8);
            lnv_strbuf_clear(&msg);
            if (lnv_utf8_sanitize((const char *)(data + 4 + split), body_len - split, &text_utf8) == LNV_OK) {
                (void)lnv_strbuf_appendf(
                    &msg,
                    "{\"jsonrpc\":\"2.0\",\"method\":\"textDocument/didChange\",\"params\":{"
                    "\"textDocument\":{\"uri\":\"file:///f.lnvl\",\"version\":2},"
                    "\"contentChanges\":[{\"range\":{\"start\":{\"line\":%u,\"character\":%u},"
                    "\"end\":{\"line\":%u,\"character\":%u}},\"text\":",
                    (unsigned)line, (unsigned)ch0, (unsigned)line, (unsigned)ch1);
                (void)append_json_string_(&msg, lnv_strbuf_cstr(&text_utf8), text_utf8.len);
                (void)lnv_strbuf_append_cstr(&msg, "}]}}");
                (void)lnvl_lsp_server_handle_message(srv, lnv_strbuf_cstr(&msg), msg.len, &sink);
            }

            {
                char req[512];
                const char *ca =
                    "{\"jsonrpc\":\"2.0\",\"id\":2,\"method\":\"textDocument/codeAction\","
                    "\"params\":{\"textDocument\":{\"uri\":\"file:///f.lnvl\"},"
                    "\"range\":{\"start\":{\"line\":0,\"character\":0},\"end\":{\"line\":10,\"character\":10}}}}";
                const char *fmt =
                    "{\"jsonrpc\":\"2.0\",\"id\":3,\"method\":\"textDocument/formatting\","
                    "\"params\":{\"textDocument\":{\"uri\":\"file:///f.lnvl\"},\"options\":{\"tabSize\":4}}}";
                const char *sem =
                    "{\"jsonrpc\":\"2.0\",\"id\":4,\"method\":\"textDocument/semanticTokens/full\","
                    "\"params\":{\"textDocument\":{\"uri\":\"file:///f.lnvl\"}}}";
                const char *col =
                    "{\"jsonrpc\":\"2.0\",\"id\":5,\"method\":\"textDocument/documentColor\","
                    "\"params\":{\"textDocument\":{\"uri\":\"file:///f.lnvl\"}}}";
                int n;
                (void)lnvl_lsp_server_handle_message(srv, ca, strlen(ca), &sink);
                (void)lnvl_lsp_server_handle_message(srv, fmt, strlen(fmt), &sink);
                (void)lnvl_lsp_server_handle_message(srv, sem, strlen(sem), &sink);
                (void)lnvl_lsp_server_handle_message(srv, col, strlen(col), &sink);

                n = snprintf(req, sizeof(req),
                             "{\"jsonrpc\":\"2.0\",\"id\":6,\"method\":\"textDocument/completion\","
                             "\"params\":{\"textDocument\":{\"uri\":\"file:///f.lnvl\"},"
                             "\"position\":{\"line\":%u,\"character\":%u}}}",
                             (unsigned)line, (unsigned)ch0);
                if (n > 0 && (size_t)n < sizeof(req)) {
                    (void)lnvl_lsp_server_handle_message(srv, req, (size_t)n, &sink);
                }
                n = snprintf(req, sizeof(req),
                             "{\"jsonrpc\":\"2.0\",\"id\":7,\"method\":\"textDocument/hover\","
                             "\"params\":{\"textDocument\":{\"uri\":\"file:///f.lnvl\"},"
                             "\"position\":{\"line\":%u,\"character\":%u}}}",
                             (unsigned)line, (unsigned)ch0);
                if (n > 0 && (size_t)n < sizeof(req)) {
                    (void)lnvl_lsp_server_handle_message(srv, req, (size_t)n, &sink);
                }
                n = snprintf(req, sizeof(req),
                             "{\"jsonrpc\":\"2.0\",\"id\":8,\"method\":\"textDocument/definition\","
                             "\"params\":{\"textDocument\":{\"uri\":\"file:///f.lnvl\"},"
                             "\"position\":{\"line\":%u,\"character\":%u}}}",
                             (unsigned)line, (unsigned)ch0);
                if (n > 0 && (size_t)n < sizeof(req)) {
                    (void)lnvl_lsp_server_handle_message(srv, req, (size_t)n, &sink);
                }
                n = snprintf(req, sizeof(req),
                             "{\"jsonrpc\":\"2.0\",\"id\":9,\"method\":\"textDocument/rename\","
                             "\"params\":{\"textDocument\":{\"uri\":\"file:///f.lnvl\"},"
                             "\"position\":{\"line\":%u,\"character\":%u},\"newName\":\"RenamedSym\"}}",
                             (unsigned)line, (unsigned)ch0);
                if (n > 0 && (size_t)n < sizeof(req)) {
                    (void)lnvl_lsp_server_handle_message(srv, req, (size_t)n, &sink);
                }
                n = snprintf(req, sizeof(req),
                             "{\"jsonrpc\":\"2.0\",\"id\":10,\"method\":\"textDocument/colorPresentation\","
                             "\"params\":{\"textDocument\":{\"uri\":\"file:///f.lnvl\"},"
                             "\"color\":{\"red\":%g,\"green\":%g,\"blue\":%g,\"alpha\":%g},"
                             "\"range\":{\"start\":{\"line\":%u,\"character\":%u},\"end\":{\"line\":%u,\"character\":%u}}}}",
                             data[1] / 255.0, data[2] / 255.0, data[3] / 255.0, data[4] / 255.0,
                             (unsigned)line, (unsigned)ch0, (unsigned)line, (unsigned)ch1);
                if (n > 0 && (size_t)n < sizeof(req)) {
                    (void)lnvl_lsp_server_handle_message(srv, req, (size_t)n, &sink);
                }
            }

            lnv_strbuf_destroy(&msg);
            lnv_strbuf_destroy(&text_utf8);
        }
    }

    lnvl_lsp_server_destroy(srv);
    lnv_tracking_allocator_stats(&tr, &st);
    lnv_tracking_allocator_destroy(&tr);
    if (st.live_bytes != 0u) {
        abort();
    }
    return 0;
}
