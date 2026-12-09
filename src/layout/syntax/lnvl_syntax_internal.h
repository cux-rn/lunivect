/*
 * Lunivect Layout Syntax - internal structures shared across lexer, parser, AST, and formatter.
 * SPDX-License-Identifier: MIT
 */
#ifndef LUNIVECT_LAYOUT_SYNTAX_INTERNAL_H
#define LUNIVECT_LAYOUT_SYNTAX_INTERNAL_H

#include "lnvl_syntax.h"

#include <stdio.h>
#include <string.h>

LNV_EXTERN_C_BEGIN

#define LNVL_MAX_STORES_PER_CST 8u

typedef struct LnvlArenaChunk_ {
    struct LnvlArenaChunk_ *next;
    size_t                  cap;
    size_t                  used;
    unsigned char           data[1]; /* flexible tail */
} LnvlArenaChunk_;

/* Refcounted immutable green store owning source copy + green nodes + child pointer arrays. */
typedef struct LnvlGreenStore_ {
    const LnvAllocator *alloc;
    LnvAtomicU32        refcount;
    LnvlArenaChunk_    *chunks;
    char               *source_copy; /* immutable copy of this version's source bytes (+ NUL) */
    size_t              source_len;
} LnvlGreenStore_;

/* Flat red-node table entry built once per CST (lightweight: 24 bytes/node, zero parent chasing cost). */
typedef struct LnvlRedEntry_ {
    const LnvlGreenNode *green;
    uint32_t             offset;
    uint32_t             parent_idx;
    uint32_t             first_child_idx; /* index into red_entries of child 0, or UINT32_MAX */
} LnvlRedEntry_;

struct LnvlCst {
    const LnvAllocator   *alloc;
    LnvlParseFlags        flags;
    LnvlGreenStore_      *stores[LNVL_MAX_STORES_PER_CST];
    uint32_t              store_count;

    const LnvlGreenNode  *root;
    const char           *source; /* points into stores[0]->source_copy */
    uint32_t              source_len;

    /* Flat token stream (needed for incremental lexing). */
    LnvlToken            *tokens;
    uint32_t              token_count;

    /* Diagnostics (lex + parse merged and line/col resolved). */
    LnvlDiag             *diags;
    uint32_t              diag_count;
    bool                  has_errors;

    /* Line-start byte offsets for O(log L) offset -> (line, col). */
    uint32_t             *line_starts;
    uint32_t              line_count;

    /* Pre-flattened Red table for O(1) parent/child navigation & zero-copy AST views. */
    LnvlRedEntry_        *red_entries;
    uint32_t              red_count;

    uint32_t              version_major;
    bool                  has_version_pragma;
};

/* Green store helpers (implemented in lnvl_parser.c). */
LnvlGreenStore_ *lnvl_green_store_create_(const LnvAllocator *alloc, const char *src, size_t len);
void             lnvl_green_store_retain_(LnvlGreenStore_ *s);
void             lnvl_green_store_release_(LnvlGreenStore_ *s);
void            *lnvl_green_store_alloc_(LnvlGreenStore_ *s, size_t size, size_t align);

/* Line-table & diagnostic helpers (implemented in lnvl_ast.c). */
LnvResult lnvl_build_line_table_(const LnvAllocator *alloc, const char *src, uint32_t len,
                                 uint32_t **out_starts, uint32_t *out_count);
void      lnvl_resolve_line_col_(const uint32_t *line_starts, uint32_t line_count,
                                 uint32_t offset, uint32_t *out_line, uint32_t *out_col);
LnvResult lnvl_build_red_table_(LnvlCst *cst);

/* FNV-1a 64-bit hash helpers for green node structural identity. */
LNV_INLINE uint64_t lnvl_fnv1a_init_(void) { return 14695981039346656037ULL; }
LNV_INLINE uint64_t lnvl_fnv1a_u32_(uint64_t h, uint32_t v)
{
    uint32_t i;
    for (i = 0u; i < 4u; i++) {
        h ^= (uint64_t)((v >> (i * 8u)) & 0xFFu);
        h *= 1099511628211ULL;
    }
    return h;
}
LNV_INLINE uint64_t lnvl_fnv1a_u64_(uint64_t h, uint64_t v)
{
    uint32_t i;
    for (i = 0u; i < 8u; i++) {
        h ^= ((v >> (i * 8u)) & 0xFFu);
        h *= 1099511628211ULL;
    }
    return h;
}
LNV_INLINE uint64_t lnvl_fnv1a_bytes_(uint64_t h, const char *p, uint32_t len)
{
    uint32_t i;
    for (i = 0u; i < len; i++) {
        h ^= (uint64_t)(unsigned char)p[i];
        h *= 1099511628211ULL;
    }
    return h;
}

/* Internal lexer entry supporting byte-range slice lexing (for incremental lexing). */
LnvResult lnvl_lex_range_(const LnvAllocator *alloc, const char *src, uint32_t total_len,
                          uint32_t start_off, uint32_t end_off, bool at_file_start,
                          LnvlLexResult *out);

LNV_EXTERN_C_END

#endif /* LUNIVECT_LAYOUT_SYNTAX_INTERNAL_H */
