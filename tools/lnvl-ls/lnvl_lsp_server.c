/*
 * lnvl-ls - Layout v1 Language Server Protocol (LSP 3.17) core state machine
 * (T4-LSP-01, ADR-0017 §2.3, docs/layout/02-compiler-pipeline.md §7).
 * SPDX-License-Identifier: MIT
 */
#include "lnvl_lsp_internal.h"

#include <stdio.h>
#include <string.h>

/* ==== Response / Notification Serialization Helpers ========================================== */

/* Messages have a fixed size and can end in the middle of a character; JSON has to be valid UTF-8. */
static LnvResult append_repaired_text_(LnvStrBuf *b, const char *s, size_t len)
{
    LnvStrBuf clean;
    LnvResult r;
    lnv_strbuf_init(&clean, b->allocator);
    r = lnv_utf8_sanitize(s, len, &clean);
    if (r == LNV_OK) r = lnvl_lsp_append_text_json_(b, clean.data, clean.len);
    lnv_strbuf_destroy(&clean);
    return r;
}

LnvResult lnvl_lsp_append_text_json_(LnvStrBuf *b, const char *s, size_t len)
{
    LnvJsonWriter w;
    LnvResult r = lnv_json_writer_init(&w, b, 0u);
    if (r != LNV_OK) return r;
    (void)lnv_json_write_string_n(&w, lnv_str_make(s, len));
    r = lnv_json_writer_finish(&w);
    return r == LNV_ERR_INVALID_ARGUMENT && s != NULL ? append_repaired_text_(b, s, len) : r;
}

LnvResult lnvl_lsp_append_cstr_json_(LnvStrBuf *b, const char *s)
{
    return lnvl_lsp_append_text_json_(b, s != NULL ? s : "", s != NULL ? strlen(s) : 0u);
}

bool lnvl_lsp_get_text_(const LnvJsonValue *value, const char **out_s, uint32_t *out_len)
{
    LnvStr s;
    if (lnv_json_get_string(value, &s) != LNV_OK) return false;
    *out_s = s.ptr;
    *out_len = (uint32_t)s.len;
    return true;
}

bool lnvl_lsp_get_u32_(const LnvJsonValue *value, uint32_t *out)
{
    uint64_t v = 0u;
    if (lnv_json_get_u64(value, &v) != LNV_OK || v > UINT32_MAX) return false;
    *out = (uint32_t)v;
    return true;
}

static bool is_request_id_(const LnvJsonValue *id)
{
    const LnvJsonType type = lnv_json_type(id);
    return type == LNV_JSON_INTEGER || type == LNV_JSON_STRING || type == LNV_JSON_NULL;
}

static LnvResult write_id_field_(LnvStrBuf *b, const LnvJsonValue *id)
{
    LnvJsonWriter w;
    LnvResult r = lnv_strbuf_append_cstr(b, "\"id\":");
    if (r != LNV_OK) return r;
    if (!is_request_id_(id)) return lnv_strbuf_append_cstr(b, "null");
    r = lnv_json_writer_init(&w, b, 0u);
    if (r != LNV_OK) return r;
    (void)lnv_json_write_value(&w, id);
    return lnv_json_writer_finish(&w);
}

LnvResult lnvl_lsp_send_error_(const LnvlLspServer *srv, LnvlRpcWriter *out,
                               const LnvJsonValue *id, int code, const char *msg)
{
    LnvStrBuf b;
    LnvResult r;
    if (out == NULL) return LNV_OK;
    lnv_strbuf_init(&b, srv->alloc);
    r = lnv_strbuf_append_cstr(&b, "{\"jsonrpc\":\"2.0\",");
    if (r == LNV_OK) r = write_id_field_(&b, id);
    if (r == LNV_OK) r = lnv_strbuf_appendf(&b, ",\"error\":{\"code\":%d,\"message\":", code);
    if (r == LNV_OK) r = lnvl_lsp_append_cstr_json_(&b, msg != NULL ? msg : "error");
    if (r == LNV_OK) r = lnv_strbuf_append_cstr(&b, "}}");
    if (r == LNV_OK) r = lnvl_rpc_write_frame(out, lnv_strbuf_cstr(&b), b.len);
    lnv_strbuf_destroy(&b);
    return r;
}

LnvResult lnvl_lsp_send_result_raw_(const LnvlLspServer *srv, LnvlRpcWriter *out,
                                    const LnvJsonValue *id, const char *result_json, size_t result_len)
{
    LnvStrBuf b;
    LnvResult r;
    if (out == NULL) return LNV_OK;
    lnv_strbuf_init(&b, srv->alloc);
    r = lnv_strbuf_append_cstr(&b, "{\"jsonrpc\":\"2.0\",");
    if (r == LNV_OK) r = write_id_field_(&b, id);
    if (r == LNV_OK) r = lnv_strbuf_append_cstr(&b, ",\"result\":");
    if (r == LNV_OK) r = lnv_strbuf_append(&b, lnv_str_make(result_json, result_len));
    if (r == LNV_OK) r = lnv_strbuf_append_char(&b, '}');
    if (r == LNV_OK) r = lnvl_rpc_write_frame(out, lnv_strbuf_cstr(&b), b.len);
    lnv_strbuf_destroy(&b);
    return r;
}

LnvResult lnvl_lsp_append_pos_json_(LnvStrBuf *b, LnvlLspPos pos)
{
    return lnv_strbuf_appendf(b, "{\"line\":%u,\"character\":%u}",
                              (unsigned)pos.line, (unsigned)pos.character);
}

LnvResult lnvl_lsp_append_range_json_(LnvStrBuf *b, LnvlLspPos start, LnvlLspPos end)
{
    LnvResult r = lnv_strbuf_append_cstr(b, "{\"start\":");
    if (r == LNV_OK) r = lnvl_lsp_append_pos_json_(b, start);
    if (r == LNV_OK) r = lnv_strbuf_append_cstr(b, ",\"end\":");
    if (r == LNV_OK) r = lnvl_lsp_append_pos_json_(b, end);
    if (r == LNV_OK) r = lnv_strbuf_append_char(b, '}');
    return r;
}

#define send_error_        lnvl_lsp_send_error_
#define send_result_raw_   lnvl_lsp_send_result_raw_
#define append_pos_json_   lnvl_lsp_append_pos_json_
#define append_range_json_ lnvl_lsp_append_range_json_

/* ==== Document Management ==================================================================== */

static void doc_destroy_(const LnvAllocator *alloc, LnvlLspDoc_ *doc)
{
    if (doc == NULL) return;
    if (doc->uri != NULL) lnv_free(alloc, doc->uri, doc->uri_len + 1u, 1u);
    if (doc->text != NULL) lnv_free(alloc, doc->text, doc->text_cap, 1u);
    if (doc->cst != NULL) lnvl_cst_destroy(doc->cst);
    lnvl_line_index_destroy(&doc->line_index);
    if (doc->diags != NULL) lnvl_sema_diag_list_destroy(doc->diags);
    if (doc->sema_cache != NULL) lnvl_sema_diag_cache_destroy(doc->sema_cache);
    memset(doc, 0, sizeof(*doc));
}

LnvlLspDoc_ *lnvl_lsp_find_doc_(LnvlLspServer *srv, const char *uri, size_t uri_len, uint32_t *out_idx)
{
    uint32_t i;
    for (i = 0u; i < srv->doc_count; i++) {
        if (srv->docs[i].uri_len == uri_len && memcmp(srv->docs[i].uri, uri, uri_len) == 0) {
            if (out_idx != NULL) *out_idx = i;
            return &srv->docs[i];
        }
    }
    return NULL;
}
#define find_doc_ lnvl_lsp_find_doc_

static LnvResult doc_set_text_(const LnvAllocator *alloc, LnvlLspDoc_ *doc, const char *text, size_t len)
{
    if (len > LNVL_MAX_FILE_BYTES) return LNV_ERR_LIMIT_EXCEEDED;
    if (len + 1u > doc->text_cap) {
        size_t new_cap = len + 1u;
        if (new_cap < 256u) new_cap = 256u;
        {
            char *nb = (char *)lnv_realloc(alloc, doc->text, doc->text_cap, new_cap, 1u);
            if (nb == NULL) return LNV_ERR_OUT_OF_MEMORY;
            doc->text = nb;
            doc->text_cap = new_cap;
        }
    }
    if (len > 0u) {
        memcpy(doc->text, text, len);
    }
    doc->text[len] = '\0';
    doc->text_len = len;
    return lnvl_line_index_build(&doc->line_index, doc->text, doc->text_len);
}

static LnvResult doc_analyze_(LnvlLspServer *srv, LnvlLspDoc_ *doc)
{
    LnvlSemaOptions opts;
    LnvlSemaDiagList *new_diags = NULL;
    LnvResult r;

    if (doc->diags != NULL) {
        lnvl_sema_diag_list_destroy(doc->diags);
        doc->diags = NULL;
    }
    if (doc->cst == NULL) return LNV_OK;

    if (doc->sema_cache == NULL) {
        doc->sema_cache = lnvl_sema_diag_cache_create(srv->alloc);
        if (doc->sema_cache == NULL) return LNV_ERR_OUT_OF_MEMORY;
    }

    memset(&opts, 0, sizeof(opts));
    opts.source_name = doc->uri;
    opts.schema = lnvl_lsp_schema_(srv);
    r = lnvl_sema_analyze_incremental(srv->alloc, doc->cst, &opts, doc->sema_cache, &new_diags);
    doc->diags = new_diags;
    if (r == LNV_ERR_OUT_OF_MEMORY) return r;
    return LNV_OK;
}

static LnvResult publish_diagnostics_(const LnvlLspServer *srv, LnvlRpcWriter *out,
                                      const char *uri, size_t uri_len,
                                      const LnvlLspDoc_ *doc, bool include_version)
{
    LnvStrBuf b;
    LnvResult r;
    uint32_t i;
    if (out == NULL) return LNV_OK;

    lnv_strbuf_init(&b, srv->alloc);
    r = lnv_strbuf_append_cstr(&b, "{\"jsonrpc\":\"2.0\",\"method\":\"textDocument/publishDiagnostics\",\"params\":{\"uri\":");
    if (r == LNV_OK) r = lnvl_lsp_append_text_json_(&b, uri, uri_len);
    if (r == LNV_OK && include_version && doc != NULL) {
        r = lnv_strbuf_append_cstr(&b, ",\"version\":");
        if (r == LNV_OK) r = lnv_strbuf_appendf(&b, "%lld", (long long)doc->version);
    }
    if (r == LNV_OK) r = lnv_strbuf_append_cstr(&b, ",\"diagnostics\":[");

    if (r == LNV_OK && doc != NULL && doc->diags != NULL) {
        for (i = 0u; i < doc->diags->count && r == LNV_OK; i++) {
            const LnvlSemaDiag *d = &doc->diags->items[i];
            uint32_t end_off = d->offset;
            int lsp_sev = 1;
            LnvlLspPos sp, ep;
            if (d->length <= doc->text_len && d->offset <= doc->text_len - d->length) {
                end_off = d->offset + d->length;
            } else {
                end_off = (uint32_t)doc->text_len;
            }
            sp = lnvl_line_index_offset_to_pos(&doc->line_index, doc->text, doc->text_len,
                                               srv->pos_encoding, d->offset);
            ep = lnvl_line_index_offset_to_pos(&doc->line_index, doc->text, doc->text_len,
                                               srv->pos_encoding, end_off);
            switch (d->severity) {
                case LNVL_SEMA_DIAG_ERROR:   lsp_sev = 1; break;
                case LNVL_SEMA_DIAG_WARNING: lsp_sev = 2; break;
                case LNVL_SEMA_DIAG_INFO:    lsp_sev = 3; break;
                case LNVL_SEMA_DIAG_HINT:    lsp_sev = 4; break;
                default:                     lsp_sev = 1; break;
            }
            if (i > 0u) r = lnv_strbuf_append_char(&b, ',');
            if (r == LNV_OK) r = lnv_strbuf_append_cstr(&b, "{\"range\":");
            if (r == LNV_OK) r = append_range_json_(&b, sp, ep);
            if (r == LNV_OK) r = lnv_strbuf_appendf(&b, ",\"severity\":%d,\"code\":", lsp_sev);
            if (r == LNV_OK) r = lnvl_lsp_append_cstr_json_(&b, d->code);
            if (r == LNV_OK) r = lnv_strbuf_append_cstr(&b, ",\"source\":\"lnvl-ls\",\"message\":");
            if (r == LNV_OK) {
                if (d->hint[0] != '\0') {
                    LnvStrBuf mb;
                    lnv_strbuf_init(&mb, srv->alloc);
                    r = lnv_strbuf_appendf(&mb, "%s (%s)", d->message, d->hint);
                    if (r == LNV_OK) r = lnvl_lsp_append_text_json_(&b, lnv_strbuf_cstr(&mb), mb.len);
                    lnv_strbuf_destroy(&mb);
                } else {
                    r = lnvl_lsp_append_cstr_json_(&b, d->message);
                }
            }
            if (r == LNV_OK) r = lnv_strbuf_append_char(&b, '}');
        }
    }

    if (r == LNV_OK) r = lnv_strbuf_append_cstr(&b, "]}}");
    if (r == LNV_OK) r = lnvl_rpc_write_frame(out, lnv_strbuf_cstr(&b), b.len);
    lnv_strbuf_destroy(&b);
    return r;
}

/* ==== LSP Handlers =========================================================================== */

static LnvResult handle_initialize_(LnvlLspServer *srv, const LnvJsonValue *id,
                                    const LnvJsonValue *params, LnvlRpcWriter *out)
{
    LnvlPosEncoding chosen = LNVL_POS_UTF16;
    const LnvJsonValue *encs = lnv_json_find(lnv_json_find(lnv_json_find(params, "capabilities"), "general"),
                                             "positionEncodings");
    uint32_t i;
    for (i = 0u; lnv_json_type(encs) == LNV_JSON_ARRAY && i < lnv_json_count(encs); i++) {
        const char *es = NULL;
        if (lnv_json_get_cstr(lnv_json_at(encs, i), &es) == LNV_OK && strcmp(es, "utf-8") == 0) {
            chosen = LNVL_POS_UTF8;
            break;
        }
    }
    srv->pos_encoding = chosen;
    srv->initialized = true;

    {
        const char *enc_str = (chosen == LNVL_POS_UTF8) ? "utf-8" : "utf-16";
        LnvStrBuf b;
        LnvResult r;
        lnv_strbuf_init(&b, srv->alloc);
        r = lnv_strbuf_appendf(
            &b,
            "{\"capabilities\":{"
            "\"positionEncoding\":\"%s\","
            "\"textDocumentSync\":{\"openClose\":true,\"change\":2,\"save\":{\"includeText\":false}},"
            "\"completionProvider\":{\"triggerCharacters\":[\"\\\"\",\".\",\"{\"]},"
            "\"hoverProvider\":true,"
            "\"definitionProvider\":true,"
            "\"renameProvider\":{\"prepareProvider\":true},"
            "\"colorProvider\":true,"
            "\"semanticTokensProvider\":{"
            "\"legend\":{\"tokenTypes\":[\"class\",\"property\",\"function\",\"string\",\"number\","
            "\"keyword\",\"comment\",\"operator\",\"enumMember\"],"
            "\"tokenModifiers\":[\"declaration\",\"readonly\"]},\"full\":true},"
            "\"documentFormattingProvider\":true,"
            "\"codeActionProvider\":{\"codeActionKinds\":[\"quickfix\"]}"
            "},\"serverInfo\":{\"name\":\"lnvl-ls\",\"version\":\"%s\"}}",
            enc_str, LNVL_LS_VERSION);
        if (r == LNV_OK) r = send_result_raw_(srv, out, id, lnv_strbuf_cstr(&b), b.len);
        lnv_strbuf_destroy(&b);
        return r;
    }
}

static LnvResult handle_did_open_(LnvlLspServer *srv, const LnvJsonValue *params, LnvlRpcWriter *out)
{
    const LnvJsonValue *td = lnv_json_find(params, "textDocument");
    const char *uri = NULL;
    uint32_t uri_len = 0u;
    const char *text = NULL;
    uint32_t text_len = 0u;
    int64_t version = 0;
    LnvlLspDoc_ *doc;
    LnvResult r;

    if (!lnvl_lsp_get_text_(lnv_json_find(td, "uri"), &uri, &uri_len) || uri_len == 0u) {
        return LNV_OK;
    }
    if (!lnvl_lsp_get_text_(lnv_json_find(td, "text"), &text, &text_len)) {
        return LNV_OK;
    }
    (void)lnv_json_get_i64(lnv_json_find(td, "version"), &version);

    doc = find_doc_(srv, uri, uri_len, NULL);
    if (doc == NULL) {
        if (srv->doc_count >= LNVL_LSP_MAX_OPEN_DOCS) {
            return LNV_OK;
        }
        if (srv->doc_count >= srv->doc_cap) {
            uint32_t new_cap = srv->doc_cap == 0u ? 16u : srv->doc_cap * 2u;
            size_t old_bytes = (size_t)srv->doc_cap * sizeof(LnvlLspDoc_);
            size_t new_bytes = (size_t)new_cap * sizeof(LnvlLspDoc_);
            LnvlLspDoc_ *nd = (LnvlLspDoc_ *)lnv_realloc(srv->alloc, srv->docs, old_bytes,
                                                         new_bytes, LNV_ALIGNOF(LnvlLspDoc_));
            if (nd == NULL) return LNV_ERR_OUT_OF_MEMORY;
            srv->docs = nd;
            srv->doc_cap = new_cap;
        }
        doc = &srv->docs[srv->doc_count];
        memset(doc, 0, sizeof(*doc));
        doc->uri = (char *)lnv_alloc(srv->alloc, (size_t)uri_len + 1u, 1u);
        if (doc->uri == NULL) return LNV_ERR_OUT_OF_MEMORY;
        memcpy(doc->uri, uri, uri_len);
        doc->uri[uri_len] = '\0';
        doc->uri_len = uri_len;
        lnvl_line_index_init(&doc->line_index, srv->alloc);
        srv->doc_count++;
    }

    doc->version = version;
    r = doc_set_text_(srv->alloc, doc, text, text_len);
    if (r != LNV_OK) return r;

    if (doc->cst != NULL) {
        lnvl_cst_destroy(doc->cst);
        doc->cst = NULL;
    }
    r = lnvl_parse(srv->alloc, doc->text, doc->text_len, LNVL_PARSE_DEFAULT, &doc->cst);
    if (r == LNV_ERR_OUT_OF_MEMORY) return r;

    r = doc_analyze_(srv, doc);
    if (r != LNV_OK) return r;
    return publish_diagnostics_(srv, out, doc->uri, doc->uri_len, doc, true);
}

bool lnvl_lsp_parse_pos_(const LnvJsonValue *obj, LnvlLspPos *out_pos)
{
    uint32_t line = 0u, ch = 0u;
    if (!lnvl_lsp_get_u32_(lnv_json_find(obj, "line"), &line)) return false;
    if (!lnvl_lsp_get_u32_(lnv_json_find(obj, "character"), &ch)) return false;
    out_pos->line = line;
    out_pos->character = ch;
    return true;
}

bool lnvl_lsp_parse_range_(const LnvJsonValue *obj, LnvlLspRange *out_range)
{
    if (!lnvl_lsp_parse_pos_(lnv_json_find(obj, "start"), &out_range->start)) return false;
    if (!lnvl_lsp_parse_pos_(lnv_json_find(obj, "end"), &out_range->end)) return false;
    return true;
}
#define parse_lsp_pos_   lnvl_lsp_parse_pos_
#define parse_lsp_range_ lnvl_lsp_parse_range_

static LnvResult apply_incremental_edit_(LnvlLspServer *srv, LnvlLspDoc_ *doc,
                                         uint32_t start_off, uint32_t end_off,
                                         const char *new_text, uint32_t new_len)
{
    uint32_t old_span;
    size_t new_doc_len;
    LnvResult r;

    if (start_off > doc->text_len) start_off = (uint32_t)doc->text_len;
    if (end_off > doc->text_len) end_off = (uint32_t)doc->text_len;
    if (end_off < start_off) end_off = start_off;
    old_span = end_off - start_off;

    if (doc->text_len - old_span > LNVL_MAX_FILE_BYTES - new_len) {
        return LNV_ERR_LIMIT_EXCEEDED;
    }
    new_doc_len = doc->text_len - old_span + new_len;

    /* Run incremental CST parse before mutating doc->text (old CST borrows its own buffer,
     * but keeping edit offsets aligned with old CST guarantees exact match). */
    if (doc->cst != NULL) {
        LnvlTextEdit edit;
        LnvlCst *new_cst = NULL;
        LnvlIncrementalStats st;
        memset(&st, 0, sizeof(st));
        edit.offset = start_off;
        edit.old_len = old_span;
        edit.new_text = new_text;
        edit.new_len = new_len;
        r = lnvl_parse_incremental(doc->cst, &edit, LNVL_PARSE_DEFAULT, &new_cst, &st);
        if (r == LNV_ERR_OUT_OF_MEMORY) return r;
        if (r == LNV_OK && new_cst != NULL) {
            lnvl_cst_destroy(doc->cst);
            doc->cst = new_cst;
            srv->last_inc_stats = st;
            srv->inc_parse_count++;
        } else {
            lnvl_cst_destroy(doc->cst);
            doc->cst = NULL;
        }
    }

    if (new_doc_len + 1u > doc->text_cap) {
        size_t new_cap = doc->text_cap == 0u ? 256u : doc->text_cap;
        while (new_cap < new_doc_len + 1u) {
            if (new_cap > (size_t)LNVL_MAX_FILE_BYTES / 2u) {
                new_cap = new_doc_len + 1u;
                break;
            }
            new_cap *= 2u;
        }
        {
            char *nb = (char *)lnv_realloc(srv->alloc, doc->text, doc->text_cap, new_cap, 1u);
            if (nb == NULL) return LNV_ERR_OUT_OF_MEMORY;
            doc->text = nb;
            doc->text_cap = new_cap;
        }
    }

    if (doc->text_len > end_off) {
        memmove(doc->text + start_off + new_len, doc->text + end_off, doc->text_len - end_off);
    }
    if (new_len > 0u) {
        memcpy(doc->text + start_off, new_text, new_len);
    }
    doc->text_len = new_doc_len;
    doc->text[new_doc_len] = '\0';

    r = lnvl_line_index_build(&doc->line_index, doc->text, doc->text_len);
    if (r != LNV_OK) return r;

    if (doc->cst == NULL) {
        r = lnvl_parse(srv->alloc, doc->text, doc->text_len, LNVL_PARSE_DEFAULT, &doc->cst);
        if (r == LNV_ERR_OUT_OF_MEMORY) return r;
    }
    return LNV_OK;
}

static LnvResult handle_did_change_(LnvlLspServer *srv, const LnvJsonValue *params, LnvlRpcWriter *out)
{
    const LnvJsonValue *td = lnv_json_find(params, "textDocument");
    const LnvJsonValue *changes = lnv_json_find(params, "contentChanges");
    const char *uri = NULL;
    uint32_t uri_len = 0u;
    LnvlLspDoc_ *doc;
    int64_t version = 0;
    uint32_t i;
    LnvResult r = LNV_OK;

    if (!lnvl_lsp_get_text_(lnv_json_find(td, "uri"), &uri, &uri_len) || uri_len == 0u) {
        return LNV_OK;
    }
    if (lnv_json_type(changes) != LNV_JSON_ARRAY) {
        return LNV_OK;
    }
    doc = find_doc_(srv, uri, uri_len, NULL);
    if (doc == NULL) return LNV_OK;

    if (lnv_json_get_i64(lnv_json_find(td, "version"), &version) == LNV_OK) doc->version = version;

    for (i = 0u; i < lnv_json_count(changes); i++) {
        const LnvJsonValue *chg = lnv_json_at(changes, i);
        const LnvJsonValue *rng_val = lnv_json_find(chg, "range");
        const char *new_text = NULL;
        uint32_t new_len = 0u;
        if (!lnvl_lsp_get_text_(lnv_json_find(chg, "text"), &new_text, &new_len)) {
            continue;
        }
        if (lnv_json_type(rng_val) == LNV_JSON_OBJECT) {
            LnvlLspRange rng;
            uint32_t s_off, e_off;
            if (!parse_lsp_range_(rng_val, &rng)) continue;
            s_off = lnvl_line_index_pos_to_offset(&doc->line_index, doc->text, doc->text_len,
                                                  srv->pos_encoding, rng.start);
            e_off = lnvl_line_index_pos_to_offset(&doc->line_index, doc->text, doc->text_len,
                                                  srv->pos_encoding, rng.end);
            r = apply_incremental_edit_(srv, doc, s_off, e_off, new_text, new_len);
            if (r == LNV_ERR_OUT_OF_MEMORY) return r;
            if (r != LNV_OK) break;
        } else {
            r = doc_set_text_(srv->alloc, doc, new_text, new_len);
            if (r == LNV_ERR_OUT_OF_MEMORY) return r;
            if (r != LNV_OK) break;
            if (doc->cst != NULL) {
                lnvl_cst_destroy(doc->cst);
                doc->cst = NULL;
            }
            r = lnvl_parse(srv->alloc, doc->text, doc->text_len, LNVL_PARSE_DEFAULT, &doc->cst);
            if (r == LNV_ERR_OUT_OF_MEMORY) return r;
        }
    }

    r = doc_analyze_(srv, doc);
    if (r != LNV_OK) return r;
    return publish_diagnostics_(srv, out, doc->uri, doc->uri_len, doc, true);
}

static LnvResult handle_did_close_(LnvlLspServer *srv, const LnvJsonValue *params, LnvlRpcWriter *out)
{
    const LnvJsonValue *td = lnv_json_find(params, "textDocument");
    const char *uri = NULL;
    uint32_t uri_len = 0u;
    uint32_t idx = 0u;
    LnvlLspDoc_ *doc;
    LnvResult r;

    if (!lnvl_lsp_get_text_(lnv_json_find(td, "uri"), &uri, &uri_len) || uri_len == 0u) {
        return LNV_OK;
    }
    /* Clear editor diagnostics for the closed document. */
    r = publish_diagnostics_(srv, out, uri, uri_len, NULL, false);
    doc = find_doc_(srv, uri, uri_len, &idx);
    if (doc != NULL) {
        doc_destroy_(srv->alloc, doc);
        if (idx + 1u < srv->doc_count) {
            srv->docs[idx] = srv->docs[srv->doc_count - 1u];
        }
        srv->doc_count--;
    }
    return r;
}

static LnvResult handle_formatting_(LnvlLspServer *srv, const LnvJsonValue *id,
                                    const LnvJsonValue *params, LnvlRpcWriter *out)
{
    const LnvJsonValue *td = lnv_json_find(params, "textDocument");
    const LnvJsonValue *opts_val = lnv_json_find(params, "options");
    const char *uri = NULL;
    uint32_t uri_len = 0u;
    LnvlLspDoc_ *doc;
    LnvlFormatOptions fopts = lnvl_format_options_default();
    uint32_t tab_size = 4u;
    char *formatted = NULL;
    size_t formatted_len = 0u;
    LnvResult r;

    if (!lnvl_lsp_get_text_(lnv_json_find(td, "uri"), &uri, &uri_len) || uri_len == 0u) {
        return send_error_(srv, out, id, LNVL_RPC_ERR_INVALID_PARAMS, "missing textDocument.uri");
    }
    doc = find_doc_(srv, uri, uri_len, NULL);
    if (doc == NULL || doc->cst == NULL || lnvl_cst_has_errors(doc->cst)) {
        return send_result_raw_(srv, out, id, "[]", 2u);
    }
    if (lnvl_lsp_get_u32_(lnv_json_find(opts_val, "tabSize"), &tab_size)
        && tab_size >= 1u && tab_size <= 16u) {
        fopts.indent_width = tab_size;
    }

    r = lnvl_format_cst(doc->cst, &fopts, srv->alloc, &formatted, &formatted_len);
    if (r != LNV_OK || formatted == NULL) {
        if (r == LNV_ERR_OUT_OF_MEMORY) return r;
        return send_result_raw_(srv, out, id, "[]", 2u);
    }

    if (formatted_len == doc->text_len
        && (formatted_len == 0u || memcmp(formatted, doc->text, formatted_len) == 0)) {
        lnv_free(srv->alloc, formatted, formatted_len + 1u, 1u);
        return send_result_raw_(srv, out, id, "[]", 2u);
    }

    {
        LnvlLspPos sp = {0u, 0u};
        LnvlLspPos ep = lnvl_line_index_offset_to_pos(&doc->line_index, doc->text, doc->text_len,
                                                      srv->pos_encoding, (uint32_t)doc->text_len);
        LnvStrBuf b;
        lnv_strbuf_init(&b, srv->alloc);
        r = lnv_strbuf_append_cstr(&b, "[{\"range\":");
        if (r == LNV_OK) r = append_range_json_(&b, sp, ep);
        if (r == LNV_OK) r = lnv_strbuf_append_cstr(&b, ",\"newText\":");
        if (r == LNV_OK) r = lnvl_lsp_append_text_json_(&b, formatted, formatted_len);
        if (r == LNV_OK) r = lnv_strbuf_append_cstr(&b, "}]");
        lnv_free(srv->alloc, formatted, formatted_len + 1u, 1u);
        if (r == LNV_OK) r = send_result_raw_(srv, out, id, lnv_strbuf_cstr(&b), b.len);
        lnv_strbuf_destroy(&b);
        return r;
    }
}

static LnvResult handle_code_action_(LnvlLspServer *srv, const LnvJsonValue *id,
                                     const LnvJsonValue *params, LnvlRpcWriter *out)
{
    const LnvJsonValue *td = lnv_json_find(params, "textDocument");
    const LnvJsonValue *rng_val = lnv_json_find(params, "range");
    const char *uri = NULL;
    uint32_t uri_len = 0u;
    LnvlLspRange req_rng;
    LnvlLspDoc_ *doc;
    uint32_t req_start, req_end, i, emitted = 0u;
    LnvStrBuf b;
    LnvResult r;

    if (!lnvl_lsp_get_text_(lnv_json_find(td, "uri"), &uri, &uri_len) || uri_len == 0u
        || !parse_lsp_range_(rng_val, &req_rng)) {
        return send_error_(srv, out, id, LNVL_RPC_ERR_INVALID_PARAMS, "invalid codeAction params");
    }

    doc = find_doc_(srv, uri, uri_len, NULL);
    if (doc == NULL || doc->diags == NULL) {
        return send_result_raw_(srv, out, id, "[]", 2u);
    }

    req_start = lnvl_line_index_pos_to_offset(&doc->line_index, doc->text, doc->text_len,
                                              srv->pos_encoding, req_rng.start);
    req_end = lnvl_line_index_pos_to_offset(&doc->line_index, doc->text, doc->text_len,
                                            srv->pos_encoding, req_rng.end);
    if (req_end < req_start) req_end = req_start;

    lnv_strbuf_init(&b, srv->alloc);
    r = lnv_strbuf_append_char(&b, '[');
    for (i = 0u; i < doc->diags->count && r == LNV_OK; i++) {
        const LnvlSemaDiag *d = &doc->diags->items[i];
        uint32_t d_start, d_end, f_start, f_end;
        LnvlLspPos sp, ep;
        if (!d->has_fix || d->fix_replacement[0] == '\0') continue;
        d_start = d->offset;
        d_end = (d->length <= doc->text_len && d_start <= doc->text_len - d->length)
              ? (d_start + d->length) : (uint32_t)doc->text_len;
        if (d_end < req_start || d_start > req_end) continue;

        f_start = d->fix_offset <= doc->text_len ? d->fix_offset : (uint32_t)doc->text_len;
        f_end = (d->fix_length <= doc->text_len && f_start <= doc->text_len - d->fix_length)
              ? (f_start + d->fix_length) : (uint32_t)doc->text_len;
        sp = lnvl_line_index_offset_to_pos(&doc->line_index, doc->text, doc->text_len,
                                           srv->pos_encoding, f_start);
        ep = lnvl_line_index_offset_to_pos(&doc->line_index, doc->text, doc->text_len,
                                           srv->pos_encoding, f_end);

        if (emitted > 0u) r = lnv_strbuf_append_char(&b, ',');
        emitted++;
        if (r == LNV_OK) r = lnv_strbuf_append_cstr(&b, "{\"title\":");
        if (r == LNV_OK) {
            char title[128];
            int n = snprintf(title, sizeof(title), "Replace with '%s'", d->fix_replacement);
            if (n < 0) n = 0;
            r = lnvl_lsp_append_text_json_(&b, title, (size_t)n < sizeof(title) ? (size_t)n : sizeof(title) - 1u);
        }
        if (r == LNV_OK) r = lnv_strbuf_append_cstr(&b, ",\"kind\":\"quickfix\",\"edit\":{\"changes\":{");
        if (r == LNV_OK) r = lnvl_lsp_append_text_json_(&b, doc->uri, doc->uri_len);
        if (r == LNV_OK) r = lnv_strbuf_append_cstr(&b, ":[{\"range\":");
        if (r == LNV_OK) r = append_range_json_(&b, sp, ep);
        if (r == LNV_OK) r = lnv_strbuf_append_cstr(&b, ",\"newText\":");
        if (r == LNV_OK) r = lnvl_lsp_append_cstr_json_(&b, d->fix_replacement);
        if (r == LNV_OK) r = lnv_strbuf_append_cstr(&b, "}]}}}");
    }
    if (r == LNV_OK) r = lnv_strbuf_append_char(&b, ']');
    if (r == LNV_OK) r = send_result_raw_(srv, out, id, lnv_strbuf_cstr(&b), b.len);
    lnv_strbuf_destroy(&b);
    return r;
}

/* ==== Public Server Lifecycle & Dispatch ===================================================== */

LnvResult lnvl_lsp_server_create(const LnvAllocator *alloc, LnvlLspServer **out_srv)
{
    LnvlLspServer *srv;
    if (out_srv == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (alloc == NULL) alloc = lnv_default_allocator();
    *out_srv = NULL;
    srv = (LnvlLspServer *)lnv_alloc(alloc, sizeof(LnvlLspServer), LNV_ALIGNOF(LnvlLspServer));
    if (srv == NULL) return LNV_ERR_OUT_OF_MEMORY;
    memset(srv, 0, sizeof(*srv));
    srv->alloc = alloc;
    srv->pos_encoding = LNVL_POS_UTF16;
    lnv_strbuf_init(&srv->widget_errors, alloc);
    *out_srv = srv;
    return LNV_OK;
}

const LnvlSchemaTable *lnvl_lsp_schema_(const LnvlLspServer *srv)
{
    return srv->has_widgets ? &srv->widgets.table : lnvl_builtin_schema();
}

/* `json` == NULL: read `file`. */
static LnvResult add_widgets_(LnvlLspServer *srv, const char *file, const char *json, size_t len, char *out_error, size_t error_cap)
{
    LnvResult r = LNV_OK;
    if (srv == NULL || file == NULL || out_error == NULL || error_cap == 0u) return LNV_ERR_INVALID_ARGUMENT;
    out_error[0] = '\0';
    if (!srv->has_widgets) {
        r = lnvl_app_schema_init(&srv->widgets, srv->alloc, 0u, 0u, 0u);
        if (r != LNV_OK) return r;
        srv->has_widgets = true;
    }
    r = json != NULL ? lnvl_widgets_add_json(&srv->widgets, file, json, len, out_error, error_cap)
                     : lnvl_widgets_add_file(&srv->widgets, file, out_error, error_cap);
    if (r != LNV_OK && r != LNV_ERR_OUT_OF_MEMORY) {
        /* If there is no memory for it, the caller has the text. */
        (void)lnv_strbuf_appendf(&srv->widget_errors, "%s--widgets: %s", srv->widget_errors.len > 0u ? "\n" : "", out_error);
    }
    return r;
}

LnvResult lnvl_lsp_server_add_widgets(LnvlLspServer *srv, const char *path, char *out_error, size_t error_cap)
{
    return add_widgets_(srv, path, NULL, 0u, out_error, error_cap);
}

LnvResult lnvl_lsp_server_add_widgets_json(LnvlLspServer *srv, const char *file, const char *json, size_t len, char *out_error,
                                           size_t error_cap)
{
    return json != NULL ? add_widgets_(srv, file, json, len, out_error, error_cap) : LNV_ERR_INVALID_ARGUMENT;
}

/* window/showMessage, once: a file of --widgets that could not be used. */
static LnvResult tell_widget_errors_(LnvlLspServer *srv, LnvlRpcWriter *out)
{
    LnvStrBuf b;
    LnvResult r;
    if (srv->widget_errors.len == 0u || out == NULL) return LNV_OK;
    lnv_strbuf_init(&b, srv->alloc);
    r = lnv_strbuf_append_cstr(&b, "{\"jsonrpc\":\"2.0\",\"method\":\"window/showMessage\",\"params\":{\"type\":1,\"message\":");
    if (r == LNV_OK) r = lnvl_lsp_append_text_json_(&b, srv->widget_errors.data, srv->widget_errors.len);
    if (r == LNV_OK) r = lnv_strbuf_append_cstr(&b, "}}");
    if (r == LNV_OK) r = lnvl_rpc_write_frame(out, lnv_strbuf_cstr(&b), b.len);
    lnv_strbuf_destroy(&b);
    lnv_strbuf_clear(&srv->widget_errors);
    return r;
}

void lnvl_lsp_server_destroy(LnvlLspServer *srv)
{
    uint32_t i;
    const LnvAllocator *alloc;
    if (srv == NULL) return;
    alloc = srv->alloc;
    for (i = 0u; i < srv->doc_count; i++) {
        doc_destroy_(alloc, &srv->docs[i]);
    }
    if (srv->docs != NULL) {
        lnv_free(alloc, srv->docs, (size_t)srv->doc_cap * sizeof(LnvlLspDoc_), LNV_ALIGNOF(LnvlLspDoc_));
    }
    if (srv->has_widgets) lnvl_app_schema_free(&srv->widgets);
    lnv_strbuf_destroy(&srv->widget_errors);
    lnv_free(alloc, srv, sizeof(LnvlLspServer), LNV_ALIGNOF(LnvlLspServer));
}

LnvResult lnvl_lsp_server_handle_message(LnvlLspServer *srv, const char *json_body, size_t len,
                                         LnvlRpcWriter *out)
{
    LnvJsonDoc *doc = NULL;
    LnvResult r;
    const LnvJsonValue *root, *id_val, *method_val, *params_val;
    const char *method = NULL;
    uint32_t method_len = 0u;
    bool has_id = false;

    if (srv == NULL || (len > 0u && json_body == NULL)) return LNV_ERR_INVALID_ARGUMENT;

    r = lnv_json_parse(srv->alloc, json_body, len, NULL, &doc, NULL);
    if (r != LNV_OK) {
        if (r == LNV_ERR_OUT_OF_MEMORY) return r;
        return send_error_(srv, out, NULL, LNVL_RPC_ERR_PARSE, "invalid JSON");
    }

    root = lnv_json_root(doc);
    if (lnv_json_type(root) != LNV_JSON_OBJECT) {
        lnv_json_doc_destroy(doc);
        return send_error_(srv, out, NULL, LNVL_RPC_ERR_INVALID_REQUEST, "expected JSON object");
    }

    id_val = lnv_json_find(root, "id");
    has_id = (id_val != NULL);
    if (has_id && !is_request_id_(id_val)) {
        lnv_json_doc_destroy(doc);
        return send_error_(srv, out, NULL, LNVL_RPC_ERR_INVALID_REQUEST, "invalid JSON-RPC id type");
    }

    method_val = lnv_json_find(root, "method");
    if (!lnvl_lsp_get_text_(method_val, &method, &method_len) || method_len == 0u) {
        /* Could be a client response (no method) or invalid request. */
        if (has_id && lnv_json_find(root, "result") == NULL
            && lnv_json_find(root, "error") == NULL) {
            r = send_error_(srv, out, id_val, LNVL_RPC_ERR_INVALID_REQUEST, "missing method");
        } else {
            r = LNV_OK;
        }
        lnv_json_doc_destroy(doc);
        return r;
    }

    params_val = lnv_json_find(root, "params");

    /* `exit` notification is always handled regardless of initialized/shutdown state. */
    if (method_len == 4u && memcmp(method, "exit", 4u) == 0) {
        srv->exit_requested = true;
        srv->exit_code = srv->shutdown_requested ? 0 : 1;
        lnv_json_doc_destroy(doc);
        return LNV_OK;
    }

    /* Requests after `shutdown` return InvalidRequest (-32600). */
    if (srv->shutdown_requested) {
        r = has_id ? send_error_(srv, out, id_val, LNVL_RPC_ERR_INVALID_REQUEST, "server is shutting down")
                   : LNV_OK;
        lnv_json_doc_destroy(doc);
        return r;
    }

    /* Before `initialize`, reject other requests with ServerNotInitialized (-32002). */
    if (!srv->initialized && !(method_len == 10u && memcmp(method, "initialize", 10u) == 0)) {
        r = has_id ? send_error_(srv, out, id_val, LNVL_RPC_ERR_SERVER_NOT_INIT, "server not initialized")
                   : LNV_OK;
        lnv_json_doc_destroy(doc);
        return r;
    }

    if (method_len == 10u && memcmp(method, "initialize", 10u) == 0) {
        r = handle_initialize_(srv, id_val, params_val, out);
    } else if (method_len == 11u && memcmp(method, "initialized", 11u) == 0) {
        r = tell_widget_errors_(srv, out);
    } else if (method_len == 8u && memcmp(method, "shutdown", 8u) == 0) {
        srv->shutdown_requested = true;
        r = has_id ? send_result_raw_(srv, out, id_val, "null", 4u) : LNV_OK;
    } else if (method_len == 20u && memcmp(method, "textDocument/didOpen", 20u) == 0) {
        r = handle_did_open_(srv, params_val, out);
    } else if (method_len == 22u && memcmp(method, "textDocument/didChange", 22u) == 0) {
        r = handle_did_change_(srv, params_val, out);
    } else if (method_len == 20u && memcmp(method, "textDocument/didSave", 20u) == 0) {
        r = LNV_OK;
    } else if (method_len == 21u && memcmp(method, "textDocument/didClose", 21u) == 0) {
        r = handle_did_close_(srv, params_val, out);
    } else if (method_len == 23u && memcmp(method, "textDocument/formatting", 23u) == 0) {
        r = handle_formatting_(srv, id_val, params_val, out);
    } else if (method_len == 23u && memcmp(method, "textDocument/codeAction", 23u) == 0) {
        r = handle_code_action_(srv, id_val, params_val, out);
    } else if (method_len == 23u && memcmp(method, "textDocument/completion", 23u) == 0) {
        r = lnvl_lsp_handle_completion_(srv, id_val, params_val, out);
    } else if (method_len == 18u && memcmp(method, "textDocument/hover", 18u) == 0) {
        r = lnvl_lsp_handle_hover_(srv, id_val, params_val, out);
    } else if (method_len == 23u && memcmp(method, "textDocument/definition", 23u) == 0) {
        r = lnvl_lsp_handle_definition_(srv, id_val, params_val, out);
    } else if (method_len == 26u && memcmp(method, "textDocument/prepareRename", 26u) == 0) {
        r = lnvl_lsp_handle_prepare_rename_(srv, id_val, params_val, out);
    } else if (method_len == 19u && memcmp(method, "textDocument/rename", 19u) == 0) {
        r = lnvl_lsp_handle_rename_(srv, id_val, params_val, out);
    } else if (method_len == 32u && memcmp(method, "textDocument/semanticTokens/full", 32u) == 0) {
        r = lnvl_lsp_handle_semantic_tokens_(srv, id_val, params_val, out);
    } else if (method_len == 26u && memcmp(method, "textDocument/documentColor", 26u) == 0) {
        r = lnvl_lsp_handle_document_color_(srv, id_val, params_val, out);
    } else if (method_len == 30u && memcmp(method, "textDocument/colorPresentation", 30u) == 0) {
        r = lnvl_lsp_handle_color_presentation_(srv, id_val, params_val, out);
    } else if (method_len >= 2u && method[0] == '$' && method[1] == '/') {
        /* Protocol extensions ($/cancelRequest, $/setTrace): ignore notifications, -32601 on requests. */
        r = has_id ? send_error_(srv, out, id_val, LNVL_RPC_ERR_METHOD_NOT_FOUND, "method not found")
                   : LNV_OK;
    } else {
        r = has_id ? send_error_(srv, out, id_val, LNVL_RPC_ERR_METHOD_NOT_FOUND, "method not found")
                   : LNV_OK;
    }

    lnv_json_doc_destroy(doc);
    return r;
}

int lnvl_lsp_server_run(LnvlLspServer *srv, LnvlRpcReader *in, LnvlRpcWriter *out)
{
    bool abnormal_exit = false;
    if (srv == NULL || in == NULL) return 1;
    while (!srv->exit_requested) {
        char *body = NULL;
        size_t body_len = 0u;
        LnvlRpcReadStatus st = lnvl_rpc_read_frame(srv->alloc, in, &body, &body_len);
        if (st == LNVL_RPC_READ_EOF) {
            break;
        }
        if (st == LNVL_RPC_READ_TRUNCATED || st == LNVL_RPC_READ_OOM) {
            abnormal_exit = true;
            break;
        }
        if (st == LNVL_RPC_READ_BAD_HEADER || st == LNVL_RPC_READ_LIMIT) {
            (void)send_error_(srv, out, NULL, LNVL_RPC_ERR_INVALID_REQUEST,
                              st == LNVL_RPC_READ_LIMIT ? "frame exceeds limit" : "malformed LSP header");
            abnormal_exit = true;
            break;
        }
        {
            LnvResult r = lnvl_lsp_server_handle_message(srv, body, body_len, out);
            lnv_free(srv->alloc, body, body_len + 1u, 1u);
            if (r == LNV_ERR_IO || r == LNV_ERR_OUT_OF_MEMORY) {
                abnormal_exit = true;
                break;
            }
        }
    }
    if (abnormal_exit) return 1;
    if (srv->exit_requested) return srv->exit_code;
    /* EOF without prior `exit` notification: 0 only if `shutdown` was already received, else 1 (LSP 3.17). */
    return srv->shutdown_requested ? 0 : 1;
}

void lnvl_lsp_server_stats(const LnvlLspServer *srv, LnvlLspServerStats *out_stats)
{
    if (srv == NULL || out_stats == NULL) return;
    memset(out_stats, 0, sizeof(*out_stats));
    out_stats->pos_encoding = srv->pos_encoding;
    out_stats->open_doc_count = srv->doc_count;
    out_stats->inc_parse_count = srv->inc_parse_count;
    out_stats->last_inc_stats = srv->last_inc_stats;
    out_stats->initialized = srv->initialized;
    out_stats->shutdown_requested = srv->shutdown_requested;
    out_stats->exit_requested = srv->exit_requested;
    out_stats->exit_code = srv->exit_code;
}
