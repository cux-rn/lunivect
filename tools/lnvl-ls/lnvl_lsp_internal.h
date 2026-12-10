/*
 * lnvl-ls - Internal shared types and response helpers between server core and IDE feature handlers
 * (T4-LSP-01, ADR-0017 §2.3).
 * SPDX-License-Identifier: MIT
 */
#ifndef LNVL_LS_INTERNAL_H
#define LNVL_LS_INTERNAL_H

#include "lnvl_lsp_server.h"

LNV_EXTERN_C_BEGIN

#define LNVL_RPC_ERR_PARSE            (-32700)
#define LNVL_RPC_ERR_INVALID_REQUEST  (-32600)
#define LNVL_RPC_ERR_METHOD_NOT_FOUND (-32601)
#define LNVL_RPC_ERR_INVALID_PARAMS   (-32602)
#define LNVL_RPC_ERR_INTERNAL         (-32603)
#define LNVL_RPC_ERR_SERVER_NOT_INIT  (-32002)

typedef struct LnvlLspDoc_ {
    char             *uri;
    size_t            uri_len;
    int64_t           version;
    char             *text;
    size_t            text_len;
    size_t            text_cap;
    LnvlCst          *cst;
    LnvlLineIndex     line_index;
    LnvlSemaDiagList *diags;
} LnvlLspDoc_;

struct LnvlLspServer {
    const LnvAllocator   *alloc;
    LnvlPosEncoding       pos_encoding;
    bool                  initialized;
    bool                  shutdown_requested;
    bool                  exit_requested;
    int                   exit_code;
    LnvlLspDoc_          *docs;
    uint32_t              doc_count;
    uint32_t              doc_cap;
    uint64_t              inc_parse_count;
    LnvlIncrementalStats  last_inc_stats;
};

/* Shared helpers implemented in lnvl_lsp_server.c */
LnvlLspDoc_ *lnvl_lsp_find_doc_(LnvlLspServer *srv, const char *uri, size_t uri_len, uint32_t *out_idx);
LnvResult    lnvl_lsp_send_error_(const LnvlLspServer *srv, LnvlRpcWriter *out,
                                  const LnvlJsonVal *id, int code, const char *msg);
LnvResult    lnvl_lsp_send_result_raw_(const LnvlLspServer *srv, LnvlRpcWriter *out,
                                       const LnvlJsonVal *id, const char *result_json, size_t result_len);
LnvResult    lnvl_lsp_append_pos_json_(LnvStrBuf *b, LnvlLspPos pos);
LnvResult    lnvl_lsp_append_range_json_(LnvStrBuf *b, LnvlLspPos start, LnvlLspPos end);
bool         lnvl_lsp_parse_pos_(const LnvlJsonVal *obj, LnvlLspPos *out_pos);
bool         lnvl_lsp_parse_range_(const LnvlJsonVal *obj, LnvlLspRange *out_range);

/* IDE feature handlers implemented in lnvl_lsp_features.c */
LnvResult lnvl_lsp_handle_completion_(LnvlLspServer *srv, const LnvlJsonVal *id,
                                      const LnvlJsonVal *params, LnvlRpcWriter *out);
LnvResult lnvl_lsp_handle_hover_(LnvlLspServer *srv, const LnvlJsonVal *id,
                                 const LnvlJsonVal *params, LnvlRpcWriter *out);
LnvResult lnvl_lsp_handle_definition_(LnvlLspServer *srv, const LnvlJsonVal *id,
                                      const LnvlJsonVal *params, LnvlRpcWriter *out);
LnvResult lnvl_lsp_handle_prepare_rename_(LnvlLspServer *srv, const LnvlJsonVal *id,
                                          const LnvlJsonVal *params, LnvlRpcWriter *out);
LnvResult lnvl_lsp_handle_rename_(LnvlLspServer *srv, const LnvlJsonVal *id,
                                  const LnvlJsonVal *params, LnvlRpcWriter *out);
LnvResult lnvl_lsp_handle_semantic_tokens_(LnvlLspServer *srv, const LnvlJsonVal *id,
                                           const LnvlJsonVal *params, LnvlRpcWriter *out);
LnvResult lnvl_lsp_handle_document_color_(LnvlLspServer *srv, const LnvlJsonVal *id,
                                          const LnvlJsonVal *params, LnvlRpcWriter *out);
LnvResult lnvl_lsp_handle_color_presentation_(LnvlLspServer *srv, const LnvlJsonVal *id,
                                              const LnvlJsonVal *params, LnvlRpcWriter *out);

LNV_EXTERN_C_END

#endif /* LNVL_LS_INTERNAL_H */
