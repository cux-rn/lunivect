/*
 * lnvl-ls - JSON-RPC 2.0 Content-Length framing over stdio / memory streams
 * (T4-LSP-01, ADR-0017 §2.3).
 * SPDX-License-Identifier: MIT
 */
#include "lnvl_lsp_rpc.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>

static bool ascii_ieq_n_(const char *a, const char *b, size_t n)
{
    size_t i;
    for (i = 0u; i < n; i++) {
        unsigned char ca = (unsigned char)a[i];
        unsigned char cb = (unsigned char)b[i];
        if (ca >= 'A' && ca <= 'Z') ca = (unsigned char)(ca - 'A' + 'a');
        if (cb >= 'A' && cb <= 'Z') cb = (unsigned char)(cb - 'A' + 'a');
        if (ca != cb) return false;
    }
    return true;
}

static bool parse_content_length_(const char *val, size_t len, size_t *out_len)
{
    size_t i = 0u;
    size_t acc = 0u;
    bool has_digit = false;
    while (i < len && (val[i] == ' ' || val[i] == '\t')) i++;
    while (len > i && (val[len - 1u] == ' ' || val[len - 1u] == '\t')) len--;
    if (i >= len) return false;
    for (; i < len; i++) {
        if (val[i] < '0' || val[i] > '9') return false;
        has_digit = true;
        {
            size_t d = (size_t)(val[i] - '0');
            if (acc > (LNVL_LSP_MAX_FRAME_BYTES - d) / 10u) {
                /* Signal overflow cleanly via caller limit check. */
                *out_len = LNVL_LSP_MAX_FRAME_BYTES + 1u;
                return true;
            }
            acc = acc * 10u + d;
        }
    }
    if (!has_digit) return false;
    *out_len = acc;
    return true;
}

LnvlRpcReadStatus lnvl_rpc_read_frame(const LnvAllocator *alloc, LnvlRpcReader *in,
                                      char **out_body, size_t *out_len)
{
    char line[LNVL_LSP_MAX_HEADER_LINE + 1u];
    size_t total_hdr_bytes = 0u;
    uint32_t line_count = 0u;
    bool has_content_length = false;
    size_t content_length = 0u;
    bool any_byte = false;

    if (out_body != NULL) *out_body = NULL;
    if (out_len != NULL) *out_len = 0u;
    if (in == NULL || in->read == NULL || out_body == NULL || out_len == NULL) {
        return LNVL_RPC_READ_BAD_HEADER;
    }
    if (alloc == NULL) alloc = lnv_default_allocator();

    for (;;) {
        size_t line_len = 0u;
        bool saw_lf = false;
        for (;;) {
            char ch = '\0';
            size_t got = in->read(in->user, &ch, 1u);
            if (got == 0u) {
                if (!any_byte) return LNVL_RPC_READ_EOF;
                return LNVL_RPC_READ_TRUNCATED;
            }
            any_byte = true;
            total_hdr_bytes++;
            if (total_hdr_bytes > LNVL_LSP_MAX_HEADER_BYTES) {
                return LNVL_RPC_READ_LIMIT;
            }
            if (ch == '\n') {
                saw_lf = true;
                break;
            }
            if (line_len >= LNVL_LSP_MAX_HEADER_LINE) {
                return LNVL_RPC_READ_LIMIT;
            }
            line[line_len++] = ch;
        }
        if (!saw_lf) return LNVL_RPC_READ_TRUNCATED;

        /* Strip optional trailing '\r'. */
        if (line_len > 0u && line[line_len - 1u] == '\r') {
            line_len--;
        }
        line[line_len] = '\0';

        /* Empty line terminates header block. */
        if (line_len == 0u) {
            break;
        }

        line_count++;
        if (line_count > LNVL_LSP_MAX_HEADER_LINES) {
            return LNVL_RPC_READ_LIMIT;
        }

        {
            const char *colon = (const char *)memchr(line, ':', line_len);
            size_t name_len;
            if (colon == NULL) {
                return LNVL_RPC_READ_BAD_HEADER;
            }
            name_len = (size_t)(colon - line);
            if (name_len == 14u && ascii_ieq_n_(line, "content-length", 14u)) {
                size_t parsed = 0u;
                if (!parse_content_length_(colon + 1, line_len - name_len - 1u, &parsed)) {
                    return LNVL_RPC_READ_BAD_HEADER;
                }
                if (parsed > LNVL_LSP_MAX_FRAME_BYTES) {
                    return LNVL_RPC_READ_LIMIT;
                }
                if (has_content_length && parsed != content_length) {
                    return LNVL_RPC_READ_BAD_HEADER;
                }
                has_content_length = true;
                content_length = parsed;
            }
            /* Other headers (e.g. Content-Type) are ignored per LSP 3.17 base protocol. */
        }
    }

    if (!has_content_length) {
        return LNVL_RPC_READ_BAD_HEADER;
    }
    if (content_length > LNVL_LSP_MAX_FRAME_BYTES) {
        return LNVL_RPC_READ_LIMIT;
    }

    {
        char *body = (char *)lnv_alloc(alloc, content_length + 1u, 1u);
        size_t got_total = 0u;
        if (body == NULL) {
            return LNVL_RPC_READ_OOM;
        }
        while (got_total < content_length) {
            size_t got = in->read(in->user, body + got_total, content_length - got_total);
            if (got == 0u) {
                lnv_free(alloc, body, content_length + 1u, 1u);
                return LNVL_RPC_READ_TRUNCATED;
            }
            got_total += got;
        }
        body[content_length] = '\0';
        *out_body = body;
        *out_len = content_length;
        return LNVL_RPC_READ_OK;
    }
}

LnvResult lnvl_rpc_write_frame(LnvlRpcWriter *out, const char *body, size_t len)
{
    char hdr[64];
    int hlen;
    if (out == NULL || out->write == NULL || (len > 0u && body == NULL)) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    if (len > LNVL_LSP_MAX_FRAME_BYTES) {
        return LNV_ERR_LIMIT_EXCEEDED;
    }
    hlen = snprintf(hdr, sizeof(hdr), "Content-Length: %zu\r\n\r\n", len);
    if (hlen <= 0 || (size_t)hlen >= sizeof(hdr)) {
        return LNV_ERR_IO;
    }
    if (!out->write(out->user, hdr, (size_t)hlen)) {
        return LNV_ERR_IO;
    }
    if (len > 0u && !out->write(out->user, body, len)) {
        return LNV_ERR_IO;
    }
    if (out->flush != NULL) {
        out->flush(out->user);
    }
    return LNV_OK;
}

static size_t file_read_cb_(void *user, char *dst, size_t cap)
{
    FILE *fp = (FILE *)user;
    return fread(dst, 1u, cap, fp);
}

static bool file_write_cb_(void *user, const char *src, size_t len)
{
    FILE *fp = (FILE *)user;
    return fwrite(src, 1u, len, fp) == len;
}

static void file_flush_cb_(void *user)
{
    FILE *fp = (FILE *)user;
    (void)fflush(fp);
}

LnvlRpcReader lnvl_rpc_file_reader(FILE *fp)
{
    LnvlRpcReader r;
    r.user = fp;
    r.read = file_read_cb_;
    return r;
}

LnvlRpcWriter lnvl_rpc_file_writer(FILE *fp)
{
    LnvlRpcWriter w;
    w.user = fp;
    w.write = file_write_cb_;
    w.flush = file_flush_cb_;
    return w;
}

static size_t mem_read_cb_(void *user, char *dst, size_t cap)
{
    LnvlRpcMemIn *m = (LnvlRpcMemIn *)user;
    size_t avail, take;
    if (m->pos >= m->len) return 0u;
    avail = m->len - m->pos;
    take = avail < cap ? avail : cap;
    memcpy(dst, m->data + m->pos, take);
    m->pos += take;
    return take;
}

static bool strbuf_write_cb_(void *user, const char *src, size_t len)
{
    LnvStrBuf *b = (LnvStrBuf *)user;
    return lnv_strbuf_append(b, lnv_str_make(src, len)) == LNV_OK;
}

LnvlRpcReader lnvl_rpc_mem_reader(LnvlRpcMemIn *mem)
{
    LnvlRpcReader r;
    r.user = mem;
    r.read = mem_read_cb_;
    return r;
}

LnvlRpcWriter lnvl_rpc_strbuf_writer(LnvStrBuf *buf)
{
    LnvlRpcWriter w;
    w.user = buf;
    w.write = strbuf_write_cb_;
    w.flush = NULL;
    return w;
}
