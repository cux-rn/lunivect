/*
 * lnvl-ls - Layout v1 Language Server Protocol (LSP 3.17) core state machine
 * (T4-LSP-01, ADR-0017 §2.3, docs/layout/02-compiler-pipeline.md §7).
 * SPDX-License-Identifier: MIT
 *
 * Links ONLY Lunivect::LayoutSyntax (Lunivect::Core). Zero global mutable state.
 */
#ifndef LNVL_LS_SERVER_H
#define LNVL_LS_SERVER_H

#include "lnvl_lsp_pos.h"
#include "lnvl_lsp_rpc.h"
#include "lnvl_sema.h"
#include "lnvl_syntax.h"
#include "lnvl_widgets_json.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

LNV_EXTERN_C_BEGIN

#define LNVL_LS_VERSION        "0.1.0"
#define LNVL_LSP_MAX_OPEN_DOCS 256u

typedef struct LnvlLspServer LnvlLspServer;

typedef struct LnvlLspServerStats {
    LnvlPosEncoding      pos_encoding;
    uint32_t             open_doc_count;
    uint64_t             inc_parse_count;
    LnvlIncrementalStats last_inc_stats;
    bool                 initialized;
    bool                 shutdown_requested;
    bool                 exit_requested;
    int                  exit_code;
} LnvlLspServerStats;

LnvResult lnvl_lsp_server_create(const LnvAllocator *alloc, LnvlLspServer **out_srv);
void      lnvl_lsp_server_destroy(LnvlLspServer *srv);

/* The widgets of one file of --widgets, for the documents that are opened from now on (RFC-0043 §9.4). If the file is wrong, the
 * server goes on without its widgets: `out_error` (LNVL_WIDGETS_ERROR_BYTES) says what it is, and so does the server to the
 * editor, once, when it is initialized. */
LnvResult lnvl_lsp_server_add_widgets(LnvlLspServer *srv, const char *path, char *out_error, size_t error_cap);
/* The same with a text. */
LnvResult lnvl_lsp_server_add_widgets_json(LnvlLspServer *srv, const char *file, const char *json, size_t len, char *out_error,
                                           size_t error_cap);

/* Handle one raw JSON-RPC 2.0 message body (UTF-8 JSON) and write any responses/notifications
 * via `out`. Safe on arbitrary/malformed input (returns LNV_OK after emitting a JSON-RPC error
 * response when applicable; returns non-OK only on OOM or output I/O error). */
LnvResult lnvl_lsp_server_handle_message(LnvlLspServer *srv, const char *json_body, size_t len,
                                         LnvlRpcWriter *out);

/* Run the Content-Length framed read/dispatch loop until EOF or `exit` notification.
 * Returns the LSP process exit code (0 after clean shutdown+exit or EOF after shutdown; 1 if
 * `exit` arrived before `shutdown`). */
int lnvl_lsp_server_run(LnvlLspServer *srv, LnvlRpcReader *in, LnvlRpcWriter *out);

void lnvl_lsp_server_stats(const LnvlLspServer *srv, LnvlLspServerStats *out_stats);

LNV_EXTERN_C_END

#endif /* LNVL_LS_SERVER_H */
