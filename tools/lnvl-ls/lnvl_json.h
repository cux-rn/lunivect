/*
 * lnvl-ls - Restricted C17 RFC 8259 JSON DOM parser & serializer (T4-LSP-01, ADR-0017 §2.3).
 * SPDX-License-Identifier: MIT
 *
 * Tool-only (tools/lnvl-ls/): NEVER linked into runtime libraries (Lunivect::Core/UI/Layout).
 * Enforces hard untrusted-input limits (16 MiB text, depth <= 64, nodes <= 262144), strict UTF-8
 * & UTF-16 surrogate-pair validation, and exact int64_t parsing for JSON-RPC IDs.
 */
#ifndef LNVL_LS_JSON_H
#define LNVL_LS_JSON_H

#include "lunivect/core.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

LNV_EXTERN_C_BEGIN

#define LNVL_JSON_MAX_BYTES     (16u * 1024u * 1024u)
#define LNVL_JSON_MAX_DEPTH     64u
#define LNVL_JSON_MAX_NODES     262144u
#define LNVL_JSON_MAX_ARENA     (64u * 1024u * 1024u)

typedef enum LnvlJsonKind {
    LNVL_JSON_NULL = 0,
    LNVL_JSON_BOOL,
    LNVL_JSON_INT64,
    LNVL_JSON_DOUBLE,
    LNVL_JSON_STRING,
    LNVL_JSON_ARRAY,
    LNVL_JSON_OBJECT
} LnvlJsonKind;

typedef struct LnvlJsonVal LnvlJsonVal;

typedef struct LnvlJsonMember {
    const char  *key;
    uint32_t     key_len;
    LnvlJsonVal *val;
} LnvlJsonMember;

struct LnvlJsonVal {
    LnvlJsonKind kind;
    union {
        bool     b;
        int64_t  i64;
        double   f64;
        struct {
            const char *data; /* NUL-terminated UTF-8 owned by doc arena */
            uint32_t    len;
        } str;
        struct {
            LnvlJsonVal **items;
            uint32_t      count;
        } arr;
        struct {
            LnvlJsonMember *members;
            uint32_t        count;
        } obj;
    } u;
};

typedef struct LnvlJsonDoc {
    LnvArena     arena;
    LnvlJsonVal *root;
    uint32_t     node_count;
} LnvlJsonDoc;

/* Parse a complete UTF-8 RFC 8259 JSON document into `out_doc`.
 * On error returns LNV_ERR_PARSE, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_OUT_OF_MEMORY, or
 * LNV_ERR_INVALID_ARGUMENT and leaves `out_doc` destroyed/zeroed. */
LnvResult lnvl_json_parse(const LnvAllocator *alloc, const char *data, size_t len,
                          LnvlJsonDoc *out_doc);

void lnvl_json_doc_destroy(LnvlJsonDoc *doc);

/* Query helpers (NULL-safe). */
const LnvlJsonVal *lnvl_json_obj_get(const LnvlJsonVal *obj, const char *key);
bool               lnvl_json_get_str(const LnvlJsonVal *v, const char **out_s, uint32_t *out_len);
bool               lnvl_json_get_i64(const LnvlJsonVal *v, int64_t *out_i);
bool               lnvl_json_get_u32(const LnvlJsonVal *v, uint32_t *out_u);
bool               lnvl_json_get_bool(const LnvlJsonVal *v, bool *out_b);

/* Serialization helpers on top of LnvStrBuf. */
LnvResult lnvl_json_write_str(LnvStrBuf *buf, const char *s, size_t len);
LnvResult lnvl_json_write_cstr(LnvStrBuf *buf, const char *s);
LnvResult lnvl_json_write_i64(LnvStrBuf *buf, int64_t v);
LnvResult lnvl_json_write_u64(LnvStrBuf *buf, uint64_t v);

LNV_EXTERN_C_END

#endif /* LNVL_LS_JSON_H */
