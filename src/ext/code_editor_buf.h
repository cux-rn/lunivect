/*
 * Lunivect Ext - internal CodeEditor piece-tree buffer, O(log P) line index,
 * plain-text search, decoration shifting, and state-converging highlight cache
 * (RFC-0023 §12.2, T5-EXT-01).
 * SPDX-License-Identifier: MIT
 *
 * Internal to src/ext/. Never includes src/ui/ private headers.
 */
#ifndef LUNIVECT_EXT_CODE_EDITOR_BUF_H
#define LUNIVECT_EXT_CODE_EDITOR_BUF_H

#include "lunivect/core/alloc.h"
#include "lunivect/core/base.h"

LNV_EXTERN_C_BEGIN

#define LNV_CODE_BUF_MAX_BYTES   (64u * 1024u * 1024u)
#define LNV_CODE_BUF_MAX_LINES   1000000u
#define LNV_CODE_BUF_CHUNK_BYTES 4096u

#define LNV_CODE_BUF_FIND_CASE_SENSITIVE 0x1u
#define LNV_CODE_BUF_FIND_WHOLE_WORD     0x2u

typedef struct LnvCodeBufNode_ {
    uint32_t left;
    uint32_t right;
    uint32_t offset;
    uint32_t len;
    uint32_t lf_count;
    uint32_t sub_lf;
    uint64_t sub_bytes;
    uint8_t height;
    uint8_t is_add;
    uint8_t pad_[2];
} LnvCodeBufNode_;

typedef struct LnvCodeBuf {
    const LnvAllocator *alloc;
    char *orig_buf;
    size_t orig_len;
    size_t orig_cap;

    char *add_buf;
    size_t add_len;
    size_t add_cap;

    LnvCodeBufNode_ *nodes; /* index 0 is NIL sentinel */
    uint32_t node_used;     /* high-water mark (starts at 1 when allocated) */
    uint32_t node_cap;
    uint32_t free_head;
    uint32_t root;
} LnvCodeBuf;

/* Mirrors public LnvCodeDecoration fields for internal range-shift helpers. */
typedef struct LnvCodeBufDecor {
    uint64_t start_byte;
    uint64_t len_bytes;
    uint16_t style_id;
    uint8_t kind;
    uint8_t reserved;
} LnvCodeBufDecor;

typedef struct LnvCodeHighlightLine_ {
    uint64_t out_state;
    uint8_t valid;
} LnvCodeHighlightLine_;

typedef struct LnvCodeHighlightCache {
    const LnvAllocator *alloc;
    LnvCodeHighlightLine_ *lines;
    uint32_t count;
    uint32_t cap;
} LnvCodeHighlightCache;

LnvResult lnv_code_buf_init(LnvCodeBuf *buf, const LnvAllocator *alloc);
void lnv_code_buf_destroy(LnvCodeBuf *buf);

LnvResult lnv_code_buf_set_text(LnvCodeBuf *buf, const char *utf8, size_t len);
LnvResult lnv_code_buf_replace_range(LnvCodeBuf *buf, uint64_t start_byte, uint64_t end_byte,
                                     const char *utf8, size_t len);

uint64_t lnv_code_buf_byte_length(const LnvCodeBuf *buf);
uint32_t lnv_code_buf_line_count(const LnvCodeBuf *buf);

LnvResult lnv_code_buf_line_start(const LnvCodeBuf *buf, uint32_t line_index,
                                  uint64_t *out_start_byte);
LnvResult lnv_code_buf_line_range(const LnvCodeBuf *buf, uint32_t line_index,
                                  uint64_t *out_start_byte, uint64_t *out_end_byte);
LnvResult lnv_code_buf_offset_to_line(const LnvCodeBuf *buf, uint64_t byte_offset,
                                      uint32_t *out_line_index);

LnvResult lnv_code_buf_get_range(const LnvCodeBuf *buf, uint64_t start_byte, uint64_t end_byte,
                                 char *out_buf, size_t cap, size_t *out_len);
LnvResult lnv_code_buf_get_line(const LnvCodeBuf *buf, uint32_t line_index,
                                char *out_buf, size_t cap, size_t *out_len);
LnvResult lnv_code_buf_get_byte(const LnvCodeBuf *buf, uint64_t byte_offset, uint8_t *out_byte);

LnvResult lnv_code_buf_find_next(const LnvCodeBuf *buf, const char *needle_utf8, size_t needle_len,
                                 uint64_t from_byte, uint32_t options, bool wrap,
                                 uint64_t *out_start_byte, uint64_t *out_end_byte,
                                 bool *out_found);

/* Structural invariant verification (AVL heights, subtree stats, pool accounting, line scan). */
LnvResult lnv_code_buf_verify(const LnvCodeBuf *buf);

/* Shift decorations after replacing [edit_start, edit_start + old_len) with new_len bytes.
 * Deleted spans clamp to empty and are dropped; returns updated count. */
uint32_t lnv_code_decor_shift(LnvCodeBufDecor *items, uint32_t count,
                              uint64_t edit_start, uint64_t old_len, uint64_t new_len,
                              uint64_t new_total_bytes);

/* State-converging lexical highlighter line cache. */
LnvResult lnv_code_hl_cache_init(LnvCodeHighlightCache *c, const LnvAllocator *alloc);
void lnv_code_hl_cache_destroy(LnvCodeHighlightCache *c);
LnvResult lnv_code_hl_cache_resize(LnvCodeHighlightCache *c, uint32_t line_count);
LnvResult lnv_code_hl_cache_apply_edit(LnvCodeHighlightCache *c, uint32_t first_line,
                                       uint32_t old_line_count, uint32_t new_line_count);
void lnv_code_hl_cache_invalidate_all(LnvCodeHighlightCache *c);
/* Store `out_state` for `line_index`. Returns true when it converged with the previous valid state. */
bool lnv_code_hl_cache_commit(LnvCodeHighlightCache *c, uint32_t line_index, uint64_t out_state);

LNV_EXTERN_C_END

#endif /* LUNIVECT_EXT_CODE_EDITOR_BUF_H */
