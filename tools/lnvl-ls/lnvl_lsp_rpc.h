/*
 * lnvl-ls - JSON-RPC 2.0 Content-Length framing over stdio / memory streams
 * (T4-LSP-01, ADR-0017 §2.3).
 * SPDX-License-Identifier: MIT
 */
#ifndef LNVL_LS_RPC_H
#define LNVL_LS_RPC_H

#include "lunivect/core.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

LNV_EXTERN_C_BEGIN

#define LNVL_LSP_MAX_FRAME_BYTES  (16u * 1024u * 1024u)
#define LNVL_LSP_MAX_HEADER_BYTES 4096u
#define LNVL_LSP_MAX_HEADER_LINE  512u
#define LNVL_LSP_MAX_HEADER_LINES 32u

typedef enum LnvlRpcReadStatus {
    LNVL_RPC_READ_OK = 0,
    LNVL_RPC_READ_EOF,        /* clean EOF at frame boundary */
    LNVL_RPC_READ_BAD_HEADER, /* malformed header or missing Content-Length */
    LNVL_RPC_READ_LIMIT,      /* exceeded header or 16 MiB frame limit */
    LNVL_RPC_READ_TRUNCATED,  /* unexpected EOF mid-header or mid-body */
    LNVL_RPC_READ_OOM
} LnvlRpcReadStatus;

typedef struct LnvlRpcReader {
    void *user;
    /* Read up to `cap` bytes; return number of bytes read (0 == EOF). */
    size_t (*read)(void *user, char *dst, size_t cap);
} LnvlRpcReader;

typedef struct LnvlRpcWriter {
    void *user;
    /* Write `len` bytes; return true on full write. */
    bool (*write)(void *user, const char *src, size_t len);
    void (*flush)(void *user);
} LnvlRpcWriter;

/* Read one Content-Length framed payload into a newly allocated NUL-terminated buffer.
 * Caller frees `*out_body` with `lnv_free(alloc, *out_body, *out_len + 1u, 1u)`. */
LnvlRpcReadStatus lnvl_rpc_read_frame(const LnvAllocator *alloc, LnvlRpcReader *in,
                                      char **out_body, size_t *out_len);

/* Write one Content-Length framed payload (`Content-Length: <len>\r\n\r\n<body>`). */
LnvResult lnvl_rpc_write_frame(LnvlRpcWriter *out, const char *body, size_t len);

/* Stdio FILE* adapters. */
LnvlRpcReader lnvl_rpc_file_reader(FILE *fp);
LnvlRpcWriter lnvl_rpc_file_writer(FILE *fp);

/* In-memory adapters (for unit tests and fuzzing). */
typedef struct LnvlRpcMemIn {
    const char *data;
    size_t      len;
    size_t      pos;
} LnvlRpcMemIn;

LnvlRpcReader lnvl_rpc_mem_reader(LnvlRpcMemIn *mem);
LnvlRpcWriter lnvl_rpc_strbuf_writer(LnvStrBuf *buf);

LNV_EXTERN_C_END

#endif /* LNVL_LS_RPC_H */
