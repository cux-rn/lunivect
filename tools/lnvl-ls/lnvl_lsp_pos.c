/*
 * lnvl-ls - Line index and LSP 3.17 positionEncoding (utf-8 / utf-16) conversion
 * (T4-LSP-01, ADR-0017 §2.3).
 * SPDX-License-Identifier: MIT
 */
#include "lnvl_lsp_pos.h"

#include <string.h>

void lnvl_line_index_init(LnvlLineIndex *idx, const LnvAllocator *alloc)
{
    if (idx == NULL) return;
    memset(idx, 0, sizeof(*idx));
    idx->alloc = (alloc != NULL) ? alloc : lnv_default_allocator();
}

void lnvl_line_index_destroy(LnvlLineIndex *idx)
{
    if (idx == NULL) return;
    if (idx->starts != NULL) {
        lnv_free(idx->alloc, idx->starts, (size_t)idx->cap * sizeof(uint32_t), LNV_ALIGNOF(uint32_t));
    }
    memset(idx, 0, sizeof(*idx));
}

static LnvResult line_index_push_(LnvlLineIndex *idx, uint32_t off)
{
    if (idx->count >= idx->cap) {
        uint32_t new_cap = idx->cap == 0u ? 64u : idx->cap * 2u;
        size_t old_bytes = (size_t)idx->cap * sizeof(uint32_t);
        size_t new_bytes = 0u;
        uint32_t *nb;
        if (new_cap < idx->cap || lnv_mul_overflow_size((size_t)new_cap, sizeof(uint32_t), &new_bytes)) {
            return LNV_ERR_OVERFLOW;
        }
        nb = (uint32_t *)lnv_realloc(idx->alloc, idx->starts, old_bytes, new_bytes, LNV_ALIGNOF(uint32_t));
        if (nb == NULL) return LNV_ERR_OUT_OF_MEMORY;
        idx->starts = nb;
        idx->cap = new_cap;
    }
    idx->starts[idx->count++] = off;
    return LNV_OK;
}

LnvResult lnvl_line_index_build(LnvlLineIndex *idx, const char *src, size_t len)
{
    size_t i;
    LnvResult r;
    if (idx == NULL || (len > 0u && src == NULL)) return LNV_ERR_INVALID_ARGUMENT;
    if (len > UINT32_MAX) return LNV_ERR_LIMIT_EXCEEDED;
    idx->count = 0u;
    r = line_index_push_(idx, 0u);
    if (r != LNV_OK) return r;
    for (i = 0u; i < len; i++) {
        if (src[i] == '\n') {
            r = line_index_push_(idx, (uint32_t)(i + 1u));
            if (r != LNV_OK) return r;
        }
    }
    return LNV_OK;
}

static uint32_t line_content_end_(const LnvlLineIndex *idx, const char *src, size_t len, uint32_t line)
{
    uint32_t end_off;
    if (line + 1u < idx->count) {
        end_off = idx->starts[line + 1u];
        if (end_off > idx->starts[line] && src[end_off - 1u] == '\n') {
            end_off--;
        }
        if (end_off > idx->starts[line] && src[end_off - 1u] == '\r') {
            end_off--;
        }
    } else {
        end_off = (uint32_t)len;
    }
    return end_off;
}

LnvlLspPos lnvl_line_index_offset_to_pos(const LnvlLineIndex *idx, const char *src, size_t len,
                                         LnvlPosEncoding enc, uint32_t byte_off)
{
    LnvlLspPos out = {0u, 0u};
    uint32_t lo, hi, line, line_start;

    if (idx == NULL || idx->count == 0u) return out;
    if ((size_t)byte_off > len) byte_off = (uint32_t)len;

    /* Binary search for largest line whose start <= byte_off. */
    lo = 0u;
    hi = idx->count;
    while (lo + 1u < hi) {
        uint32_t mid = lo + (hi - lo) / 2u;
        if (idx->starts[mid] <= byte_off) {
            lo = mid;
        } else {
            hi = mid;
        }
    }
    line = lo;
    line_start = idx->starts[line];
    out.line = line;

    if (enc == LNVL_POS_UTF8 || src == NULL || byte_off <= line_start) {
        out.character = byte_off - line_start;
        return out;
    }

    /* UTF-16 code unit count from line_start to byte_off. */
    {
        size_t cur = (size_t)line_start;
        size_t target = (size_t)byte_off;
        uint32_t units = 0u;
        while (cur < target) {
            uint32_t cp = lnv_utf8_decode(src, target, &cur);
            units += (cp > 0xFFFFu) ? 2u : 1u;
        }
        out.character = units;
    }
    return out;
}

uint32_t lnvl_line_index_pos_to_offset(const LnvlLineIndex *idx, const char *src, size_t len,
                                       LnvlPosEncoding enc, LnvlLspPos pos)
{
    uint32_t line_start, line_end;
    if (idx == NULL || idx->count == 0u || src == NULL) return 0u;
    if (pos.line >= idx->count) return (uint32_t)len;

    line_start = idx->starts[pos.line];
    line_end = line_content_end_(idx, src, len, pos.line);

    if (enc == LNVL_POS_UTF8) {
        uint32_t avail = line_end - line_start;
        uint32_t off = (pos.character >= avail) ? line_end : (line_start + pos.character);
        /* Avoid splitting a multi-byte UTF-8 sequence. */
        while (off > line_start && off < line_end && (((unsigned char)src[off] & 0xC0u) == 0x80u)) {
            off--;
        }
        return off;
    }

    /* UTF-16 code-unit walk to line_end. */
    {
        size_t cur = (size_t)line_start;
        size_t end = (size_t)line_end;
        uint32_t units = 0u;
        while (cur < end && units < pos.character) {
            size_t prev = cur;
            uint32_t cp = lnv_utf8_decode(src, end, &cur);
            uint32_t step = (cp > 0xFFFFu) ? 2u : 1u;
            if (units + step > pos.character) {
                /* Position points into the middle of a surrogate pair: snap to codepoint start. */
                return (uint32_t)prev;
            }
            units += step;
        }
        return (uint32_t)cur;
    }
}
