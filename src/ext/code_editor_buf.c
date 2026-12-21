/*
 * Lunivect Ext - internal CodeEditor piece-tree buffer (join-based AVL tree over 4 KiB pieces),
 * O(log P) line index, plain-text search, decoration shifting, and state-converging highlight
 * cache (RFC-0023 §12.2, T5-EXT-01).
 * SPDX-License-Identifier: MIT
 */
#include "code_editor_buf.h"
#include "lunivect/core/overflow.h"
#include "lunivect/core/text.h"

#include <string.h>

/* Compaction threshold is overridable at compile time via LNV_CODE_BUF_COMPACT_MIN_ADD. */

/* ==== Small Byte / UTF-8 Helpers ========================================================= */

static uint32_t cb_count_lf_(const char *p, size_t len)
{
    uint32_t count = 0u;
    const char *cur = p;
    size_t rem = len;
    while (rem > 0u) {
        const void *hit = memchr(cur, '\n', rem);
        size_t adv;
        if (hit == NULL) break;
        count += 1u;
        adv = (size_t)((const char *)hit - cur) + 1u;
        cur += adv;
        rem -= adv;
    }
    return count;
}

static size_t cb_find_nth_lf_(const char *p, size_t len, uint32_t k_1based)
{
    const char *cur = p;
    size_t rem = len;
    uint32_t seen = 0u;
    while (rem > 0u) {
        const void *hit = memchr(cur, '\n', rem);
        size_t pos;
        if (hit == NULL) break;
        pos = (size_t)((const char *)hit - p);
        seen += 1u;
        if (seen == k_1based) return pos;
        cur = p + pos + 1u;
        rem = len - (pos + 1u);
    }
    return len;
}

static bool cb_is_utf8_cont_(uint8_t b)
{
    return (b & 0xC0u) == 0x80u;
}

static unsigned char cb_ascii_lower_(unsigned char c)
{
    return (c >= 'A' && c <= 'Z') ? (unsigned char)(c + ('a' - 'A')) : c;
}

static bool cb_is_word_byte_(unsigned char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
           c == '_' || c >= 0x80u;
}

static const char *cb_piece_ptr_(const LnvCodeBuf *buf, const LnvCodeBufNode_ *n)
{
    return (n->is_add ? buf->add_buf : buf->orig_buf) + (size_t)n->offset;
}

/* ==== AVL Pool & Join/Split Primitives =================================================== */

static uint8_t cb_height_(const LnvCodeBuf *buf, uint32_t idx)
{
    return idx ? buf->nodes[idx].height : 0u;
}

static void cb_pull_(LnvCodeBuf *buf, uint32_t idx)
{
    LnvCodeBufNode_ *n = &buf->nodes[idx];
    LnvCodeBufNode_ *l = &buf->nodes[n->left];
    LnvCodeBufNode_ *r = &buf->nodes[n->right];
    uint8_t lh = l->height;
    uint8_t rh = r->height;
    n->height = (uint8_t)((lh > rh ? lh : rh) + 1u);
    n->sub_bytes = l->sub_bytes + (uint64_t)n->len + r->sub_bytes;
    n->sub_lf = l->sub_lf + n->lf_count + r->sub_lf;
}

static uint32_t cb_rot_right_(LnvCodeBuf *buf, uint32_t y)
{
    uint32_t x = buf->nodes[y].left;
    uint32_t t2 = buf->nodes[x].right;
    buf->nodes[x].right = y;
    buf->nodes[y].left = t2;
    cb_pull_(buf, y);
    cb_pull_(buf, x);
    return x;
}

static uint32_t cb_rot_left_(LnvCodeBuf *buf, uint32_t x)
{
    uint32_t y = buf->nodes[x].right;
    uint32_t t2 = buf->nodes[y].left;
    buf->nodes[y].left = x;
    buf->nodes[x].right = t2;
    cb_pull_(buf, x);
    cb_pull_(buf, y);
    return y;
}

static uint32_t cb_rebalance_(LnvCodeBuf *buf, uint32_t idx)
{
    int lh, rh, bf;
    if (idx == 0u) return 0u;
    cb_pull_(buf, idx);
    lh = (int)cb_height_(buf, buf->nodes[idx].left);
    rh = (int)cb_height_(buf, buf->nodes[idx].right);
    bf = lh - rh;
    if (bf > 1) {
        uint32_t l = buf->nodes[idx].left;
        if ((int)cb_height_(buf, buf->nodes[l].left) < (int)cb_height_(buf, buf->nodes[l].right)) {
            buf->nodes[idx].left = cb_rot_left_(buf, l);
        }
        return cb_rot_right_(buf, idx);
    }
    if (bf < -1) {
        uint32_t r = buf->nodes[idx].right;
        if ((int)cb_height_(buf, buf->nodes[r].right) < (int)cb_height_(buf, buf->nodes[r].left)) {
            buf->nodes[idx].right = cb_rot_right_(buf, r);
        }
        return cb_rot_left_(buf, idx);
    }
    return idx;
}

static LnvResult cb_reserve_nodes_(LnvCodeBuf *buf, uint32_t extra_needed)
{
    uint32_t tail_free;
    uint32_t avail_free = 0u;
    uint32_t cur = buf->free_head;
    uint32_t needed_new;
    uint32_t target_cap;
    uint32_t required_cap;
    size_t old_bytes = 0u, new_bytes = 0u;
    LnvCodeBufNode_ *grown;

    /* Fast path: check remaining tail capacity first, then combine with free-list count. */
    tail_free = (buf->node_cap > buf->node_used) ? (buf->node_cap - buf->node_used) : 0u;
    if (tail_free >= extra_needed) return LNV_OK;
    while (cur != 0u && avail_free < extra_needed - tail_free) {
        avail_free += 1u;
        cur = buf->nodes[cur].left;
    }
    if (avail_free >= extra_needed - tail_free) return LNV_OK;

    needed_new = extra_needed - (avail_free + tail_free);
    if (buf->node_used == 0u) {
        if (needed_new == UINT32_MAX) return LNV_ERR_OUT_OF_MEMORY;
        needed_new += 1u; /* reserve slot 0 as NIL sentinel */
    }
    if (buf->node_cap > UINT32_MAX - needed_new) return LNV_ERR_OUT_OF_MEMORY;
    required_cap = buf->node_cap + needed_new;

    target_cap = (buf->node_cap == 0u) ? 64u : buf->node_cap;
    while (target_cap < required_cap) {
        if (target_cap > UINT32_MAX / 2u) {
            target_cap = required_cap;
            break;
        }
        target_cap *= 2u;
    }
    if (lnv_mul_overflow_size((size_t)buf->node_cap, sizeof(LnvCodeBufNode_), &old_bytes) ||
        lnv_mul_overflow_size((size_t)target_cap, sizeof(LnvCodeBufNode_), &new_bytes)) {
        return LNV_ERR_OUT_OF_MEMORY;
    }
    grown = (LnvCodeBufNode_ *)lnv_realloc(buf->alloc, buf->nodes, old_bytes, new_bytes,
                                           LNV_ALIGNOF(LnvCodeBufNode_));
    if (grown == NULL) return LNV_ERR_OUT_OF_MEMORY;
    if (buf->node_used == 0u) {
        memset(&grown[0], 0, sizeof(grown[0]));
        buf->node_used = 1u;
    }
    buf->nodes = grown;
    buf->node_cap = target_cap;
    return LNV_OK;
}

static uint32_t cb_alloc_node_(LnvCodeBuf *buf, uint8_t is_add, uint32_t offset,
                               uint32_t len, uint32_t lf_count)
{
    uint32_t idx;
    LnvCodeBufNode_ *n;
    if (buf->free_head != 0u) {
        idx = buf->free_head;
        buf->free_head = buf->nodes[idx].left;
    } else {
        LNV_ASSERT(buf->node_used < buf->node_cap);
        idx = buf->node_used++;
    }
    n = &buf->nodes[idx];
    n->left = 0u;
    n->right = 0u;
    n->offset = offset;
    n->len = len;
    n->lf_count = lf_count;
    n->sub_lf = lf_count;
    n->sub_bytes = (uint64_t)len;
    n->height = 1u;
    n->is_add = is_add;
    n->pad_[0] = 0u;
    n->pad_[1] = 0u;
    return idx;
}

static void cb_free_tree_(LnvCodeBuf *buf, uint32_t idx)
{
    /* Iterative post-order/stackless free via left chain to avoid deep recursion. */
    while (idx != 0u) {
        uint32_t l = buf->nodes[idx].left;
        uint32_t r = buf->nodes[idx].right;
        if (l != 0u) {
            /* Rotate right to flatten onto right spine. */
            buf->nodes[idx].left = buf->nodes[l].right;
            buf->nodes[l].right = idx;
            idx = l;
            continue;
        }
        buf->nodes[idx].left = buf->free_head;
        buf->nodes[idx].right = 0u;
        buf->free_head = idx;
        idx = r;
    }
}

static uint32_t cb_join_(LnvCodeBuf *buf, uint32_t l, uint32_t m, uint32_t r)
{
    int lh = (int)cb_height_(buf, l);
    int rh = (int)cb_height_(buf, r);
    if (lh > rh + 1) {
        uint32_t lr = buf->nodes[l].right;
        buf->nodes[l].right = cb_join_(buf, lr, m, r);
        return cb_rebalance_(buf, l);
    }
    if (rh > lh + 1) {
        uint32_t rl = buf->nodes[r].left;
        buf->nodes[r].left = cb_join_(buf, l, m, rl);
        return cb_rebalance_(buf, r);
    }
    buf->nodes[m].left = l;
    buf->nodes[m].right = r;
    cb_pull_(buf, m);
    return m;
}

static uint32_t cb_extract_max_(LnvCodeBuf *buf, uint32_t idx, uint32_t *out_max)
{
    if (buf->nodes[idx].right == 0u) {
        uint32_t l = buf->nodes[idx].left;
        buf->nodes[idx].left = 0u;
        buf->nodes[idx].right = 0u;
        *out_max = idx;
        return l;
    }
    buf->nodes[idx].right = cb_extract_max_(buf, buf->nodes[idx].right, out_max);
    return cb_rebalance_(buf, idx);
}

static uint32_t cb_concat_(LnvCodeBuf *buf, uint32_t l, uint32_t r)
{
    uint32_t mid = 0u;
    if (l == 0u) return r;
    if (r == 0u) return l;
    l = cb_extract_max_(buf, l, &mid);
    return cb_join_(buf, l, mid, r);
}

static void cb_split_(LnvCodeBuf *buf, uint32_t idx, uint64_t pos,
                      uint32_t *out_l, uint32_t *out_r)
{
    uint32_t l, r;
    uint64_t lbytes;
    uint32_t nlen;
    if (idx == 0u) {
        *out_l = 0u;
        *out_r = 0u;
        return;
    }
    if (pos == 0u) {
        *out_l = 0u;
        *out_r = idx;
        return;
    }
    if (pos >= buf->nodes[idx].sub_bytes) {
        *out_l = idx;
        *out_r = 0u;
        return;
    }
    l = buf->nodes[idx].left;
    r = buf->nodes[idx].right;
    lbytes = l ? buf->nodes[l].sub_bytes : 0u;
    nlen = buf->nodes[idx].len;
    if (pos < lbytes) {
        uint32_t ll = 0u, lr = 0u;
        cb_split_(buf, l, pos, &ll, &lr);
        *out_l = ll;
        *out_r = cb_join_(buf, lr, idx, r);
        return;
    }
    if (pos > lbytes + (uint64_t)nlen) {
        uint32_t rl = 0u, rr = 0u;
        cb_split_(buf, r, pos - lbytes - (uint64_t)nlen, &rl, &rr);
        *out_l = cb_join_(buf, l, idx, rl);
        *out_r = rr;
        return;
    }
    {
        uint32_t local = (uint32_t)(pos - lbytes);
        if (local == 0u) {
            *out_l = l;
            *out_r = cb_join_(buf, 0u, idx, r);
            return;
        }
        if (local == nlen) {
            *out_l = cb_join_(buf, l, idx, 0u);
            *out_r = r;
            return;
        }
        /* Split piece `idx` at `local` into left half (reuse `idx`) and right half (alloc). */
        {
            uint8_t is_add = buf->nodes[idx].is_add;
            uint32_t off = buf->nodes[idx].offset;
            uint32_t lf_total = buf->nodes[idx].lf_count;
            uint32_t rlen = nlen - local;
            uint32_t lf_left, lf_right;
            const char *base = is_add ? buf->add_buf : buf->orig_buf;
            uint32_t rnode;
            if (local <= rlen) {
                lf_left = cb_count_lf_(base + (size_t)off, (size_t)local);
                lf_right = lf_total - lf_left;
            } else {
                lf_right = cb_count_lf_(base + (size_t)off + (size_t)local, (size_t)rlen);
                lf_left = lf_total - lf_right;
            }
            buf->nodes[idx].len = local;
            buf->nodes[idx].lf_count = lf_left;
            rnode = cb_alloc_node_(buf, is_add, off + local, rlen, lf_right);
            *out_l = cb_join_(buf, l, idx, 0u);
            *out_r = cb_join_(buf, 0u, rnode, r);
        }
    }
}

/* Build balanced AVL subtree directly from contiguous buffer slices of LNV_CODE_BUF_CHUNK_BYTES. */
static uint32_t cb_build_chunks_(LnvCodeBuf *buf, uint8_t is_add, const char *base,
                                 uint32_t start_chunk, uint32_t chunk_count,
                                 uint32_t base_offset, uint32_t total_len)
{
    uint32_t mid, l = 0u, r = 0u, node;
    uint32_t off, len, lf;
    if (chunk_count == 0u) return 0u;
    mid = chunk_count / 2u;
    if (mid > 0u) {
        l = cb_build_chunks_(buf, is_add, base, start_chunk, mid, base_offset, total_len);
    }
    if (mid + 1u < chunk_count) {
        r = cb_build_chunks_(buf, is_add, base, start_chunk + mid + 1u,
                             chunk_count - mid - 1u, base_offset, total_len);
    }
    off = (start_chunk + mid) * LNV_CODE_BUF_CHUNK_BYTES;
    len = total_len - off;
    if (len > LNV_CODE_BUF_CHUNK_BYTES) len = LNV_CODE_BUF_CHUNK_BYTES;
    lf = cb_count_lf_(base + (size_t)(base_offset + off), (size_t)len);
    node = cb_alloc_node_(buf, is_add, base_offset + off, len, lf);
    buf->nodes[node].left = l;
    buf->nodes[node].right = r;
    cb_pull_(buf, node);
    return node;
}

static uint32_t cb_chunk_count_(size_t len)
{
    if (len == 0u) return 0u;
    return (uint32_t)((len - 1u) / LNV_CODE_BUF_CHUNK_BYTES + 1u);
}

static LnvResult cb_reserve_add_(LnvCodeBuf *buf, size_t need_len)
{
    size_t target_cap;
    char *grown;
    if (need_len <= buf->add_cap) return LNV_OK;
    target_cap = (buf->add_cap == 0u) ? 4096u : buf->add_cap;
    while (target_cap < need_len) {
        if (target_cap > SIZE_MAX / 2u) {
            target_cap = need_len;
            break;
        }
        target_cap *= 2u;
    }
    grown = (char *)lnv_realloc(buf->alloc, buf->add_buf, buf->add_cap, target_cap, 1u);
    if (grown == NULL) return LNV_ERR_OUT_OF_MEMORY;
    buf->add_buf = grown;
    buf->add_cap = target_cap;
    return LNV_OK;
}

static void cb_copy_range_node_(const LnvCodeBuf *buf, uint32_t idx, uint64_t node_base,
                                uint64_t start, uint64_t end, char *out_buf)
{
    uint64_t cur_pos, node_end, ov_s, ov_e;
    const LnvCodeBufNode_ *n;
    if (idx == 0u) return;
    n = &buf->nodes[idx];
    if (node_base >= end || node_base + n->sub_bytes <= start) return;
    if (n->left != 0u) {
        cb_copy_range_node_(buf, n->left, node_base, start, end, out_buf);
    }
    cur_pos = node_base + (n->left ? buf->nodes[n->left].sub_bytes : 0u);
    node_end = cur_pos + (uint64_t)n->len;
    ov_s = (start > cur_pos) ? start : cur_pos;
    ov_e = (end < node_end) ? end : node_end;
    if (ov_s < ov_e) {
        memcpy(out_buf + (size_t)(ov_s - start),
               cb_piece_ptr_(buf, n) + (size_t)(ov_s - cur_pos),
               (size_t)(ov_e - ov_s));
    }
    if (n->right != 0u) {
        cb_copy_range_node_(buf, n->right, node_end, start, end, out_buf);
    }
}

static uint32_t cb_count_lf_range_node_(const LnvCodeBuf *buf, uint32_t idx, uint64_t node_base,
                                        uint64_t start, uint64_t end)
{
    uint64_t cur_pos, node_end, ov_s, ov_e;
    uint32_t total = 0u;
    const LnvCodeBufNode_ *n;
    if (idx == 0u || start >= end) return 0u;
    n = &buf->nodes[idx];
    if (node_base >= end || node_base + n->sub_bytes <= start) return 0u;
    if (node_base >= start && node_base + n->sub_bytes <= end) return n->sub_lf;
    if (n->left != 0u) {
        total += cb_count_lf_range_node_(buf, n->left, node_base, start, end);
    }
    cur_pos = node_base + (n->left ? buf->nodes[n->left].sub_bytes : 0u);
    node_end = cur_pos + (uint64_t)n->len;
    ov_s = (start > cur_pos) ? start : cur_pos;
    ov_e = (end < node_end) ? end : node_end;
    if (ov_s < ov_e) {
        if (ov_s == cur_pos && ov_e == node_end) {
            total += n->lf_count;
        } else {
            total += cb_count_lf_(cb_piece_ptr_(buf, n) + (size_t)(ov_s - cur_pos),
                                  (size_t)(ov_e - ov_s));
        }
    }
    if (n->right != 0u) {
        total += cb_count_lf_range_node_(buf, n->right, node_end, start, end);
    }
    return total;
}

static bool cb_try_append_tail_fast_(LnvCodeBuf *buf, uint64_t pos, const char *utf8, size_t len)
{
    uint32_t stack[64];
    uint32_t sp = 0u;
    uint32_t idx = buf->root;
    uint64_t base = 0u;
    uint32_t ins_lf;
    uint32_t i;

    if (idx == 0u || len == 0u || len > LNV_CODE_BUF_CHUNK_BYTES) return false;
    while (idx != 0u) {
        const LnvCodeBufNode_ *n = &buf->nodes[idx];
        uint64_t lbytes = n->left ? buf->nodes[n->left].sub_bytes : 0u;
        uint64_t pstart = base + lbytes;
        uint64_t pend = pstart + (uint64_t)n->len;
        if (sp >= 64u) return false;
        stack[sp++] = idx;
        if (pos < pstart) {
            idx = n->left;
        } else if (pos > pend) {
            base = pend;
            idx = n->right;
        } else if (pos == pend) {
            /* Check if this piece is the tail of add_buf and stays within one chunk. */
            if (n->is_add &&
                (size_t)n->offset + (size_t)n->len == buf->add_len &&
                (size_t)n->len + len <= LNV_CODE_BUF_CHUNK_BYTES) {
                break;
            }
            return false;
        } else {
            return false;
        }
    }
    if (idx == 0u || sp == 0u) return false;
    /* Caller has already reserved add_buf capacity and checked limits. */
    memcpy(buf->add_buf + buf->add_len, utf8, len);
    buf->add_len += len;
    ins_lf = cb_count_lf_(utf8, len);
    buf->nodes[idx].len += (uint32_t)len;
    buf->nodes[idx].lf_count += ins_lf;
    for (i = sp; i > 0u; --i) {
        cb_pull_(buf, stack[i - 1u]);
    }
    return true;
}

static void cb_maybe_compact_(LnvCodeBuf *buf)
{
    uint64_t total;
    char *new_orig;
    uint32_t chunks;
    size_t dummy = 0u;

    if (buf == NULL || buf->add_len <= LNV_CODE_BUF_COMPACT_MIN_ADD) return;
    total = lnv_code_buf_byte_length(buf);
    if (total > LNV_CODE_BUF_MAX_BYTES) return;
    if (buf->add_len <= total * 2u) return;

    if (total == 0u) {
        cb_free_tree_(buf, buf->root);
        buf->root = 0u;
        buf->add_len = 0u;
        return;
    }
    chunks = cb_chunk_count_((size_t)total);
    /* Compaction resets node_used = 1 and free_head = 0, so node_cap itself must fit 1 + chunks. */
    if (chunks >= UINT32_MAX) return;
    if (buf->node_cap < chunks + 1u) {
        size_t old_nb = 0u, new_nb = 0u;
        uint32_t target_cap = (buf->node_cap == 0u) ? 64u : buf->node_cap;
        LnvCodeBufNode_ *grown;
        while (target_cap < chunks + 1u) {
            if (target_cap > UINT32_MAX / 2u) {
                target_cap = chunks + 1u;
                break;
            }
            target_cap *= 2u;
        }
        if (lnv_mul_overflow_size((size_t)buf->node_cap, sizeof(LnvCodeBufNode_), &old_nb) ||
            lnv_mul_overflow_size((size_t)target_cap, sizeof(LnvCodeBufNode_), &new_nb)) {
            return;
        }
        grown = (LnvCodeBufNode_ *)lnv_realloc(buf->alloc, buf->nodes, old_nb, new_nb,
                                               LNV_ALIGNOF(LnvCodeBufNode_));
        if (grown == NULL) return;
        buf->nodes = grown;
        buf->node_cap = target_cap;
    }
    new_orig = (char *)lnv_alloc(buf->alloc, (size_t)total, 1u);
    if (new_orig == NULL) return;
    cb_copy_range_node_(buf, buf->root, 0u, 0u, total, new_orig);
    (void)dummy;

    if (buf->orig_buf != NULL) {
        lnv_free(buf->alloc, buf->orig_buf, buf->orig_cap, 1u);
    }
    buf->orig_buf = new_orig;
    buf->orig_len = (size_t)total;
    buf->orig_cap = (size_t)total;
    buf->add_len = 0u;
    buf->node_used = 1u;
    buf->free_head = 0u;
    memset(&buf->nodes[0], 0, sizeof(buf->nodes[0]));
    buf->root = cb_build_chunks_(buf, 0u, buf->orig_buf, 0u, chunks, 0u, (uint32_t)total);
}

/* ==== Public Buffer API ================================================================== */

LnvResult lnv_code_buf_init(LnvCodeBuf *buf, const LnvAllocator *alloc)
{
    if (buf == NULL) return LNV_ERR_INVALID_ARGUMENT;
    memset(buf, 0, sizeof(*buf));
    buf->alloc = (alloc != NULL) ? alloc : lnv_default_allocator();
    return LNV_OK;
}

void lnv_code_buf_destroy(LnvCodeBuf *buf)
{
    if (buf == NULL || buf->alloc == NULL) return;
    if (buf->orig_buf != NULL) {
        lnv_free(buf->alloc, buf->orig_buf, buf->orig_cap, 1u);
    }
    if (buf->add_buf != NULL) {
        lnv_free(buf->alloc, buf->add_buf, buf->add_cap, 1u);
    }
    if (buf->nodes != NULL) {
        lnv_free(buf->alloc, buf->nodes, (size_t)buf->node_cap * sizeof(LnvCodeBufNode_),
                 LNV_ALIGNOF(LnvCodeBufNode_));
    }
    memset(buf, 0, sizeof(*buf));
}

LnvResult lnv_code_buf_set_text(LnvCodeBuf *buf, const char *utf8, size_t len)
{
    size_t err_off = 0u;
    uint32_t lf_count = 0u;
    char *new_orig = NULL;
    LnvCodeBufNode_ *new_nodes = NULL;
    uint32_t chunks = 0u;
    uint32_t new_node_cap = 0u;

    if (buf == NULL || buf->alloc == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (len > 0u && utf8 == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (len > LNV_CODE_BUF_MAX_BYTES) return LNV_ERR_LIMIT_EXCEEDED;
    if (len > 0u && !lnv_utf8_validate(utf8, len, &err_off)) return LNV_ERR_INVALID_DATA;

    if (len > 0u) {
        lf_count = cb_count_lf_(utf8, len);
        if (lf_count >= LNV_CODE_BUF_MAX_LINES) return LNV_ERR_LIMIT_EXCEEDED;
        chunks = cb_chunk_count_(len);
        new_node_cap = chunks + 1u;
        new_orig = (char *)lnv_alloc(buf->alloc, len, 1u);
        if (new_orig == NULL) return LNV_ERR_OUT_OF_MEMORY;
        {
            size_t nb = 0u;
            if (lnv_mul_overflow_size((size_t)new_node_cap, sizeof(LnvCodeBufNode_), &nb)) {
                lnv_free(buf->alloc, new_orig, len, 1u);
                return LNV_ERR_OUT_OF_MEMORY;
            }
            new_nodes = (LnvCodeBufNode_ *)lnv_alloc(buf->alloc, nb, LNV_ALIGNOF(LnvCodeBufNode_));
            if (new_nodes == NULL) {
                lnv_free(buf->alloc, new_orig, len, 1u);
                return LNV_ERR_OUT_OF_MEMORY;
            }
        }
        memcpy(new_orig, utf8, len);
        memset(&new_nodes[0], 0, sizeof(new_nodes[0]));
    }

    /* Commit atomically: all allocations succeeded. */
    if (buf->orig_buf != NULL) {
        lnv_free(buf->alloc, buf->orig_buf, buf->orig_cap, 1u);
    }
    if (buf->nodes != NULL) {
        lnv_free(buf->alloc, buf->nodes, (size_t)buf->node_cap * sizeof(LnvCodeBufNode_),
                 LNV_ALIGNOF(LnvCodeBufNode_));
    }
    buf->orig_buf = new_orig;
    buf->orig_len = len;
    buf->orig_cap = len;
    buf->add_len = 0u;
    buf->nodes = new_nodes;
    buf->node_cap = new_node_cap;
    buf->node_used = (len > 0u) ? 1u : 0u;
    buf->free_head = 0u;
    buf->root = (len > 0u)
                    ? cb_build_chunks_(buf, 0u, buf->orig_buf, 0u, chunks, 0u, (uint32_t)len)
                    : 0u;
    return LNV_OK;
}

LnvResult lnv_code_buf_replace_range(LnvCodeBuf *buf, uint64_t start_byte, uint64_t end_byte,
                                     const char *utf8, size_t len)
{
    uint64_t total, del_len, new_total;
    uint32_t cur_lf, del_lf, ins_lf, new_lf;
    size_t err_off = 0u;
    uint8_t b = 0u;
    uint32_t chunks = 0u;
    uint32_t l = 0u, mid_r = 0u, mid = 0u, r = 0u, ins_tree = 0u;
    size_t add_off;
    LnvResult res;

    if (buf == NULL || buf->alloc == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (len > 0u && utf8 == NULL) return LNV_ERR_INVALID_ARGUMENT;
    total = lnv_code_buf_byte_length(buf);
    if (start_byte > end_byte || end_byte > total) return LNV_ERR_INVALID_ARGUMENT;

    if (start_byte < total) {
        (void)lnv_code_buf_get_byte(buf, start_byte, &b);
        if (cb_is_utf8_cont_(b)) return LNV_ERR_INVALID_ARGUMENT;
    }
    if (end_byte < total) {
        (void)lnv_code_buf_get_byte(buf, end_byte, &b);
        if (cb_is_utf8_cont_(b)) return LNV_ERR_INVALID_ARGUMENT;
    }
    if (len > LNV_CODE_BUF_MAX_BYTES) return LNV_ERR_LIMIT_EXCEEDED;
    del_len = end_byte - start_byte;
    if ((uint64_t)len > LNV_CODE_BUF_MAX_BYTES - (total - del_len)) {
        return LNV_ERR_LIMIT_EXCEEDED;
    }
    if (len > 0u && !lnv_utf8_validate(utf8, len, &err_off)) return LNV_ERR_INVALID_DATA;
    new_total = (total - del_len) + (uint64_t)len;

    cur_lf = (buf->root != 0u) ? buf->nodes[buf->root].sub_lf : 0u;
    del_lf = (del_len > 0u) ? cb_count_lf_range_node_(buf, buf->root, 0u, start_byte, end_byte) : 0u;
    ins_lf = (len > 0u) ? cb_count_lf_(utf8, len) : 0u;
    if (ins_lf >= LNV_CODE_BUF_MAX_LINES) return LNV_ERR_LIMIT_EXCEEDED;
    new_lf = (cur_lf - del_lf) + ins_lf;
    if (new_lf >= LNV_CODE_BUF_MAX_LINES) return LNV_ERR_LIMIT_EXCEEDED;

    if (del_len == 0u && len == 0u) return LNV_OK;

    /* Pre-reserve add buffer and tree nodes before mutating anything (atomic on OOM). */
    if (len > 0u) {
        size_t next_add = 0u;
        if (lnv_add_overflow_size(buf->add_len, len, &next_add)) return LNV_ERR_OUT_OF_MEMORY;
        if (next_add > UINT32_MAX) return LNV_ERR_LIMIT_EXCEEDED;
        res = cb_reserve_add_(buf, next_add);
        if (res != LNV_OK) return res;
        if (del_len == 0u && cb_try_append_tail_fast_(buf, start_byte, utf8, len)) {
            cb_maybe_compact_(buf);
            return LNV_OK;
        }
        chunks = cb_chunk_count_(len);
    }

    res = cb_reserve_nodes_(buf, chunks + 4u);
    if (res != LNV_OK) return res;

    (void)new_total;
    if (len > 0u) {
        add_off = buf->add_len;
        memcpy(buf->add_buf + add_off, utf8, len);
        buf->add_len += len;
        ins_tree = cb_build_chunks_(buf, 1u, buf->add_buf, 0u, chunks,
                                    (uint32_t)add_off, (uint32_t)len);
    }

    cb_split_(buf, buf->root, start_byte, &l, &mid_r);
    if (del_len > 0u) {
        cb_split_(buf, mid_r, del_len, &mid, &r);
        cb_free_tree_(buf, mid);
    } else {
        r = mid_r;
    }

    buf->root = cb_concat_(buf, cb_concat_(buf, l, ins_tree), r);
    cb_maybe_compact_(buf);
    return LNV_OK;
}

uint64_t lnv_code_buf_byte_length(const LnvCodeBuf *buf)
{
    if (buf == NULL || buf->root == 0u) return 0u;
    return buf->nodes[buf->root].sub_bytes;
}

uint32_t lnv_code_buf_line_count(const LnvCodeBuf *buf)
{
    if (buf == NULL || buf->root == 0u) return 1u;
    return buf->nodes[buf->root].sub_lf + 1u;
}

LnvResult lnv_code_buf_line_start(const LnvCodeBuf *buf, uint32_t line_index,
                                  uint64_t *out_start_byte)
{
    uint32_t idx;
    uint32_t need_lf;
    uint64_t base = 0u;

    if (out_start_byte != NULL) *out_start_byte = 0u;
    if (buf == NULL || out_start_byte == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (line_index >= lnv_code_buf_line_count(buf)) return LNV_ERR_NOT_FOUND;
    if (line_index == 0u) {
        *out_start_byte = 0u;
        return LNV_OK;
    }

    /* Locate the (line_index)-th 1-based '\n' and return byte_offset + 1. */
    need_lf = line_index;
    idx = buf->root;
    while (idx != 0u) {
        const LnvCodeBufNode_ *n = &buf->nodes[idx];
        uint32_t llf = n->left ? buf->nodes[n->left].sub_lf : 0u;
        uint64_t lbytes = n->left ? buf->nodes[n->left].sub_bytes : 0u;
        if (need_lf <= llf) {
            idx = n->left;
        } else if (need_lf <= llf + n->lf_count) {
            size_t local = cb_find_nth_lf_(cb_piece_ptr_(buf, n), (size_t)n->len, need_lf - llf);
            *out_start_byte = base + lbytes + (uint64_t)local + 1u;
            return LNV_OK;
        } else {
            need_lf -= (llf + n->lf_count);
            base += lbytes + (uint64_t)n->len;
            idx = n->right;
        }
    }
    LNV_ASSERT(false);
    return LNV_ERR_INVALID_DATA;
}

LnvResult lnv_code_buf_line_range(const LnvCodeBuf *buf, uint32_t line_index,
                                  uint64_t *out_start_byte, uint64_t *out_end_byte)
{
    uint32_t lines;
    LnvResult r;
    if (out_start_byte != NULL) *out_start_byte = 0u;
    if (out_end_byte != NULL) *out_end_byte = 0u;
    if (buf == NULL || out_start_byte == NULL || out_end_byte == NULL) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    lines = lnv_code_buf_line_count(buf);
    if (line_index >= lines) return LNV_ERR_NOT_FOUND;
    r = lnv_code_buf_line_start(buf, line_index, out_start_byte);
    if (r != LNV_OK) return r;
    if (line_index + 1u < lines) {
        r = lnv_code_buf_line_start(buf, line_index + 1u, out_end_byte);
        if (r != LNV_OK) return r;
    } else {
        *out_end_byte = lnv_code_buf_byte_length(buf);
    }
    return LNV_OK;
}

LnvResult lnv_code_buf_offset_to_line(const LnvCodeBuf *buf, uint64_t byte_offset,
                                      uint32_t *out_line_index)
{
    uint64_t total, rem;
    uint32_t idx, line = 0u;

    if (out_line_index != NULL) *out_line_index = 0u;
    if (buf == NULL || out_line_index == NULL) return LNV_ERR_INVALID_ARGUMENT;
    total = lnv_code_buf_byte_length(buf);
    if (byte_offset > total) return LNV_ERR_INVALID_ARGUMENT;
    if (byte_offset == 0u || buf->root == 0u) {
        *out_line_index = 0u;
        return LNV_OK;
    }
    if (byte_offset == total) {
        *out_line_index = buf->nodes[buf->root].sub_lf;
        return LNV_OK;
    }

    rem = byte_offset;
    idx = buf->root;
    while (idx != 0u) {
        const LnvCodeBufNode_ *n = &buf->nodes[idx];
        uint64_t lbytes = n->left ? buf->nodes[n->left].sub_bytes : 0u;
        uint32_t llf = n->left ? buf->nodes[n->left].sub_lf : 0u;
        if (rem < lbytes) {
            idx = n->left;
        } else if (rem < lbytes + (uint64_t)n->len) {
            line += llf;
            if (rem > lbytes) {
                line += cb_count_lf_(cb_piece_ptr_(buf, n), (size_t)(rem - lbytes));
            }
            *out_line_index = line;
            return LNV_OK;
        } else {
            line += llf + n->lf_count;
            rem -= (lbytes + (uint64_t)n->len);
            idx = n->right;
        }
    }
    LNV_ASSERT(false);
    return LNV_ERR_INVALID_DATA;
}

LnvResult lnv_code_buf_get_range(const LnvCodeBuf *buf, uint64_t start_byte, uint64_t end_byte,
                                 char *out_buf, size_t cap, size_t *out_len)
{
    uint64_t total, need64;
    size_t need;

    if (out_len != NULL) *out_len = 0u;
    if (buf == NULL || out_len == NULL) return LNV_ERR_INVALID_ARGUMENT;
    total = lnv_code_buf_byte_length(buf);
    if (start_byte > end_byte || end_byte > total) return LNV_ERR_INVALID_ARGUMENT;
    need64 = end_byte - start_byte;
    if (need64 > (uint64_t)SIZE_MAX) return LNV_ERR_LIMIT_EXCEEDED;
    need = (size_t)need64;
    *out_len = need;
    if (need == 0u) {
        if (out_buf != NULL && cap > 0u) out_buf[0] = '\0';
        return LNV_OK;
    }
    if (out_buf == NULL || cap <= need) return LNV_ERR_LIMIT_EXCEEDED;
    cb_copy_range_node_(buf, buf->root, 0u, start_byte, end_byte, out_buf);
    out_buf[need] = '\0';
    return LNV_OK;
}

LnvResult lnv_code_buf_get_line(const LnvCodeBuf *buf, uint32_t line_index,
                                char *out_buf, size_t cap, size_t *out_len)
{
    uint64_t s = 0u, e = 0u;
    LnvResult r;
    if (out_len != NULL) *out_len = 0u;
    if (buf == NULL || out_len == NULL) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_code_buf_line_range(buf, line_index, &s, &e);
    if (r != LNV_OK) return r;
    return lnv_code_buf_get_range(buf, s, e, out_buf, cap, out_len);
}

LnvResult lnv_code_buf_get_byte(const LnvCodeBuf *buf, uint64_t byte_offset, uint8_t *out_byte)
{
    uint32_t idx;
    uint64_t rem;
    if (out_byte != NULL) *out_byte = 0u;
    if (buf == NULL || out_byte == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (byte_offset >= lnv_code_buf_byte_length(buf)) return LNV_ERR_INVALID_ARGUMENT;
    idx = buf->root;
    rem = byte_offset;
    while (idx != 0u) {
        const LnvCodeBufNode_ *n = &buf->nodes[idx];
        uint64_t lbytes = n->left ? buf->nodes[n->left].sub_bytes : 0u;
        if (rem < lbytes) {
            idx = n->left;
        } else if (rem < lbytes + (uint64_t)n->len) {
            *out_byte = (uint8_t)cb_piece_ptr_(buf, n)[(size_t)(rem - lbytes)];
            return LNV_OK;
        } else {
            rem -= (lbytes + (uint64_t)n->len);
            idx = n->right;
        }
    }
    LNV_ASSERT(false);
    return LNV_ERR_INVALID_DATA;
}

/* ==== Plain-Text Find (Streaming KMP, O(N + M), zero full-buffer copy) =================== */

typedef struct CbPieceCursor_ {
    uint32_t stack[64];
    uint32_t depth;
    uint32_t node;
    uint64_t start;
    const char *ptr;
    uint32_t len;
} CbPieceCursor_;

static bool cb_cursor_seek_(const LnvCodeBuf *buf, CbPieceCursor_ *cur, uint64_t byte_offset)
{
    uint32_t idx = buf->root;
    uint64_t rem = byte_offset;
    uint64_t node_start = 0u;
    cur->depth = 0u;
    cur->node = 0u;
    cur->start = 0u;
    cur->ptr = NULL;
    cur->len = 0u;
    while (idx != 0u) {
        const LnvCodeBufNode_ *n = &buf->nodes[idx];
        uint64_t lbytes = n->left ? buf->nodes[n->left].sub_bytes : 0u;
        if (rem < lbytes) {
            if (cur->depth < 64u) cur->stack[cur->depth++] = idx;
            idx = n->left;
        } else if (rem < lbytes + (uint64_t)n->len) {
            cur->node = idx;
            cur->start = node_start + lbytes;
            cur->ptr = cb_piece_ptr_(buf, n);
            cur->len = n->len;
            return true;
        } else {
            node_start += lbytes + (uint64_t)n->len;
            rem -= (lbytes + (uint64_t)n->len);
            idx = n->right;
        }
    }
    return false;
}

static bool cb_cursor_next_(const LnvCodeBuf *buf, CbPieceCursor_ *cur)
{
    const LnvCodeBufNode_ *n;
    uint64_t next_start;
    uint32_t idx;
    if (cur->node == 0u) return false;
    next_start = cur->start + (uint64_t)cur->len;
    n = &buf->nodes[cur->node];
    if (n->right != 0u) {
        idx = n->right;
        while (buf->nodes[idx].left != 0u) {
            if (cur->depth < 64u) cur->stack[cur->depth++] = idx;
            idx = buf->nodes[idx].left;
        }
    } else if (cur->depth > 0u) {
        idx = cur->stack[--cur->depth];
    } else {
        cur->node = 0u;
        cur->ptr = NULL;
        cur->len = 0u;
        return false;
    }
    n = &buf->nodes[idx];
    cur->node = idx;
    cur->start = next_start;
    cur->ptr = cb_piece_ptr_(buf, n);
    cur->len = n->len;
    return true;
}

static bool cb_check_word_bounds_(const LnvCodeBuf *buf, uint64_t total,
                                  uint64_t match_start, uint64_t match_end)
{
    uint8_t b = 0u;
    if (match_start > 0u) {
        if (lnv_code_buf_get_byte(buf, match_start - 1u, &b) != LNV_OK) return false;
        if (cb_is_word_byte_(b)) return false;
    }
    if (match_end < total) {
        if (lnv_code_buf_get_byte(buf, match_end, &b) != LNV_OK) return false;
        if (cb_is_word_byte_(b)) return false;
    }
    return true;
}

static bool cb_kmp_scan_(const LnvCodeBuf *buf, uint64_t total,
                         const char *needle, size_t needle_len, const uint16_t *lps,
                         uint64_t scan_start, uint64_t scan_end, uint64_t max_match_start,
                         bool case_sensitive, bool whole_word,
                         uint64_t *out_start, uint64_t *out_end)
{
    CbPieceCursor_ cur;
    size_t j = 0u;
    unsigned char first_byte = case_sensitive
        ? (unsigned char)needle[0]
        : cb_ascii_lower_((unsigned char)needle[0]);
    if (scan_start >= scan_end) return false;
    if (!cb_cursor_seek_(buf, &cur, scan_start)) return false;

    for (;;) {
        uint64_t piece_lo = (cur.start < scan_start) ? scan_start : cur.start;
        uint64_t piece_hi = cur.start + (uint64_t)cur.len;
        size_t rel, rel_end;
        if (piece_hi > scan_end) piece_hi = scan_end;
        rel = (size_t)(piece_lo - cur.start);
        rel_end = (size_t)(piece_hi - cur.start);
        while (rel < rel_end) {
            unsigned char ch;
            unsigned char nc;
            if (j == 0u && case_sensitive) {
                const void *hit = memchr(cur.ptr + rel, (int)first_byte, rel_end - rel);
                if (hit == NULL) break;
                rel = (size_t)((const char *)hit - cur.ptr);
            }
            ch = case_sensitive
                ? (unsigned char)cur.ptr[rel]
                : cb_ascii_lower_((unsigned char)cur.ptr[rel]);
            nc = case_sensitive
                ? (unsigned char)needle[j]
                : cb_ascii_lower_((unsigned char)needle[j]);
            while (j > 0u && ch != nc) {
                j = lps[j - 1u];
                nc = case_sensitive
                    ? (unsigned char)needle[j]
                    : cb_ascii_lower_((unsigned char)needle[j]);
            }
            if (ch == nc) {
                j += 1u;
                if (j == needle_len) {
                    uint64_t match_end = cur.start + (uint64_t)rel + 1u;
                    uint64_t match_start = match_end - (uint64_t)needle_len;
                    if (match_start <= max_match_start &&
                        (!whole_word || cb_check_word_bounds_(buf, total, match_start, match_end))) {
                        *out_start = match_start;
                        *out_end = match_end;
                        return true;
                    }
                    j = lps[j - 1u];
                }
            }
            rel += 1u;
        }
        if (piece_hi >= scan_end || !cb_cursor_next_(buf, &cur)) break;
    }
    return false;
}

LnvResult lnv_code_buf_find_next(const LnvCodeBuf *buf, const char *needle_utf8, size_t needle_len,
                                 uint64_t from_byte, uint32_t options, bool wrap,
                                 uint64_t *out_start_byte, uint64_t *out_end_byte,
                                 bool *out_found)
{
    uint64_t total;
    size_t err_off = 0u;
    uint16_t lps[LNV_CODE_BUF_MAX_FIND_NEEDLE];
    bool case_sensitive = (options & LNV_CODE_BUF_FIND_CASE_SENSITIVE) != 0u;
    bool whole_word = (options & LNV_CODE_BUF_FIND_WHOLE_WORD) != 0u;
    size_t i, k;

    if (out_start_byte != NULL) *out_start_byte = 0u;
    if (out_end_byte != NULL) *out_end_byte = 0u;
    if (out_found != NULL) *out_found = false;
    if (buf == NULL || out_start_byte == NULL || out_end_byte == NULL || out_found == NULL) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    if (needle_len == 0u || needle_utf8 == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (needle_len > LNV_CODE_BUF_MAX_FIND_NEEDLE) return LNV_ERR_LIMIT_EXCEEDED;
    if ((options & ~(LNV_CODE_BUF_FIND_CASE_SENSITIVE | LNV_CODE_BUF_FIND_WHOLE_WORD)) != 0u) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    if (!lnv_utf8_validate(needle_utf8, needle_len, &err_off)) return LNV_ERR_INVALID_DATA;

    total = lnv_code_buf_byte_length(buf);
    if (from_byte > total) return LNV_ERR_INVALID_ARGUMENT;
    if ((uint64_t)needle_len > total) return LNV_OK;

    lps[0] = 0u;
    for (i = 1u, k = 0u; i < needle_len; ++i) {
        unsigned char ci = case_sensitive
            ? (unsigned char)needle_utf8[i]
            : cb_ascii_lower_((unsigned char)needle_utf8[i]);
        unsigned char ck = case_sensitive
            ? (unsigned char)needle_utf8[k]
            : cb_ascii_lower_((unsigned char)needle_utf8[k]);
        while (k > 0u && ci != ck) {
            k = lps[k - 1u];
            ck = case_sensitive
                ? (unsigned char)needle_utf8[k]
                : cb_ascii_lower_((unsigned char)needle_utf8[k]);
        }
        if (ci == ck) k += 1u;
        lps[i] = (uint16_t)k;
    }

    if (from_byte <= total - (uint64_t)needle_len) {
        if (cb_kmp_scan_(buf, total, needle_utf8, needle_len, lps,
                         from_byte, total, total - (uint64_t)needle_len,
                         case_sensitive, whole_word, out_start_byte, out_end_byte)) {
            *out_found = true;
            return LNV_OK;
        }
    }
    if (wrap && from_byte > 0u) {
        uint64_t wrap_end = from_byte + (uint64_t)needle_len - 1u;
        if (wrap_end > total) wrap_end = total;
        if (cb_kmp_scan_(buf, total, needle_utf8, needle_len, lps,
                         0u, wrap_end, from_byte - 1u,
                         case_sensitive, whole_word, out_start_byte, out_end_byte)) {
            *out_found = true;
        }
    }
    return LNV_OK;
}

/* ==== Invariant Verifier ================================================================= */

static LnvResult cb_verify_node_(const LnvCodeBuf *buf, uint32_t idx, uint32_t *live_count)
{
    const LnvCodeBufNode_ *n;
    const char *base;
    size_t max_len;
    uint32_t actual_lf;
    uint8_t lh, rh, exp_h;
    int bf;
    LnvResult r;

    if (idx == 0u) return LNV_OK;
    if (idx >= buf->node_used) return LNV_ERR_INVALID_DATA;
    *live_count += 1u;
    n = &buf->nodes[idx];
    if (n->len == 0u) return LNV_ERR_INVALID_DATA;
    base = n->is_add ? buf->add_buf : buf->orig_buf;
    max_len = n->is_add ? buf->add_len : buf->orig_len;
    if (base == NULL || (size_t)n->offset > max_len || (size_t)n->len > max_len - (size_t)n->offset) {
        return LNV_ERR_INVALID_DATA;
    }
    actual_lf = cb_count_lf_(base + (size_t)n->offset, (size_t)n->len);
    if (actual_lf != n->lf_count) return LNV_ERR_INVALID_DATA;

    r = cb_verify_node_(buf, n->left, live_count);
    if (r != LNV_OK) return r;
    r = cb_verify_node_(buf, n->right, live_count);
    if (r != LNV_OK) return r;

    lh = cb_height_(buf, n->left);
    rh = cb_height_(buf, n->right);
    bf = (int)lh - (int)rh;
    if (bf < -1 || bf > 1) return LNV_ERR_INVALID_DATA;
    exp_h = (uint8_t)((lh > rh ? lh : rh) + 1u);
    if (n->height != exp_h) return LNV_ERR_INVALID_DATA;
    if (n->sub_bytes != buf->nodes[n->left].sub_bytes + (uint64_t)n->len +
                            buf->nodes[n->right].sub_bytes) {
        return LNV_ERR_INVALID_DATA;
    }
    if (n->sub_lf != buf->nodes[n->left].sub_lf + n->lf_count + buf->nodes[n->right].sub_lf) {
        return LNV_ERR_INVALID_DATA;
    }
    return LNV_OK;
}

LnvResult lnv_code_buf_verify(const LnvCodeBuf *buf)
{
    uint32_t live = 0u, free_n = 0u, cur;
    LnvResult r;
    if (buf == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (buf->root == 0u) {
        if (buf->node_used > 1u) {
            cur = buf->free_head;
            while (cur != 0u) {
                if (cur >= buf->node_used || free_n > buf->node_used) return LNV_ERR_INVALID_DATA;
                free_n += 1u;
                cur = buf->nodes[cur].left;
            }
            if (free_n != buf->node_used - 1u) return LNV_ERR_INVALID_DATA;
        }
        return LNV_OK;
    }
    r = cb_verify_node_(buf, buf->root, &live);
    if (r != LNV_OK) return r;
    cur = buf->free_head;
    while (cur != 0u) {
        if (cur >= buf->node_used || free_n > buf->node_used) return LNV_ERR_INVALID_DATA;
        free_n += 1u;
        cur = buf->nodes[cur].left;
    }
    if (live + free_n != buf->node_used - 1u) return LNV_ERR_INVALID_DATA;
    return LNV_OK;
}

/* ==== Decoration Shifting (pure unsigned, overflow-free) ================================= */

static uint64_t cb_shift_u64_(uint64_t pos, uint64_t old_len, uint64_t new_len)
{
    if (new_len >= old_len) {
        uint64_t inc = new_len - old_len;
        return (pos <= UINT64_MAX - inc) ? (pos + inc) : UINT64_MAX;
    }
    {
        uint64_t dec = old_len - new_len;
        return (pos >= dec) ? (pos - dec) : 0u;
    }
}

uint32_t lnv_code_decor_shift(LnvCodeBufDecor *items, uint32_t count,
                              uint64_t edit_start, uint64_t old_len, uint64_t new_len,
                              uint64_t new_total_bytes)
{
    uint32_t i, out = 0u;
    uint64_t edit_end = (old_len <= UINT64_MAX - edit_start) ? (edit_start + old_len) : UINT64_MAX;
    uint64_t new_edit_end = (new_len <= UINT64_MAX - edit_start) ? (edit_start + new_len) : UINT64_MAX;
    for (i = 0u; i < count; ++i) {
        LnvCodeBufDecor d = items[i];
        uint64_t ds = d.start_byte;
        uint64_t de = (d.len_bytes <= UINT64_MAX - ds) ? (ds + d.len_bytes) : UINT64_MAX;
        if (d.len_bytes == 0u) continue;
        if (de <= edit_start) {
            /* Strictly before edit. */
        } else if (ds >= edit_end) {
            /* Strictly after edit: shift without signed overflow. */
            ds = cb_shift_u64_(ds, old_len, new_len);
            de = cb_shift_u64_(de, old_len, new_len);
        } else if (ds >= edit_start && de <= edit_end) {
            /* Completely inside deleted/replaced range: drop. */
            continue;
        } else if (ds < edit_start && de > edit_end) {
            /* Wraps edit range: expand/contract end. */
            de = cb_shift_u64_(de, old_len, new_len);
        } else if (ds < edit_start) {
            /* Starts before edit, ends inside edit: clamp end to edit_start. */
            de = edit_start;
        } else {
            /* Starts inside edit, ends after edit: shift start to edit_start + new_len. */
            ds = new_edit_end;
            de = cb_shift_u64_(de, old_len, new_len);
        }
        if (ds >= new_total_bytes) continue;
        if (de > new_total_bytes) de = new_total_bytes;
        if (de <= ds) continue;
        d.start_byte = ds;
        d.len_bytes = de - ds;
        items[out++] = d;
    }
    return out;
}

/* ==== State-Converging Highlight Cache =================================================== */

LnvResult lnv_code_hl_cache_init(LnvCodeHighlightCache *c, const LnvAllocator *alloc)
{
    if (c == NULL) return LNV_ERR_INVALID_ARGUMENT;
    memset(c, 0, sizeof(*c));
    c->alloc = (alloc != NULL) ? alloc : lnv_default_allocator();
    return LNV_OK;
}

void lnv_code_hl_cache_destroy(LnvCodeHighlightCache *c)
{
    if (c == NULL || c->alloc == NULL) return;
    if (c->lines != NULL) {
        lnv_free(c->alloc, c->lines, (size_t)c->cap * sizeof(LnvCodeHighlightLine_),
                 LNV_ALIGNOF(LnvCodeHighlightLine_));
    }
    memset(c, 0, sizeof(*c));
}

LnvResult lnv_code_hl_cache_resize(LnvCodeHighlightCache *c, uint32_t line_count)
{
    size_t old_bytes = 0u, new_bytes = 0u;
    uint32_t target_cap;
    LnvCodeHighlightLine_ *grown;
    if (c == NULL || c->alloc == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (line_count > LNV_CODE_BUF_MAX_LINES) return LNV_ERR_LIMIT_EXCEEDED;
    if (line_count <= c->cap) {
        if (line_count > c->count) {
            memset(&c->lines[c->count], 0,
                   (size_t)(line_count - c->count) * sizeof(LnvCodeHighlightLine_));
        }
        c->count = line_count;
        return LNV_OK;
    }
    target_cap = (c->cap == 0u) ? 64u : c->cap;
    while (target_cap < line_count) {
        if (target_cap > UINT32_MAX / 2u) {
            target_cap = line_count;
            break;
        }
        target_cap *= 2u;
    }
    if (lnv_mul_overflow_size((size_t)c->cap, sizeof(LnvCodeHighlightLine_), &old_bytes) ||
        lnv_mul_overflow_size((size_t)target_cap, sizeof(LnvCodeHighlightLine_), &new_bytes)) {
        return LNV_ERR_OUT_OF_MEMORY;
    }
    grown = (LnvCodeHighlightLine_ *)lnv_realloc(c->alloc, c->lines, old_bytes, new_bytes,
                                                 LNV_ALIGNOF(LnvCodeHighlightLine_));
    if (grown == NULL) return LNV_ERR_OUT_OF_MEMORY;
    if (line_count > c->count) {
        memset(&grown[c->count], 0,
               (size_t)(line_count - c->count) * sizeof(LnvCodeHighlightLine_));
    }
    c->lines = grown;
    c->cap = target_cap;
    c->count = line_count;
    return LNV_OK;
}

LnvResult lnv_code_hl_cache_apply_edit(LnvCodeHighlightCache *c, uint32_t first_line,
                                       uint32_t old_span, uint32_t new_span,
                                       uint32_t old_line_count, uint32_t new_line_count)
{
    uint32_t tail_count, old_tail_start, new_tail_start;
    LnvResult r;
    if (c == NULL || old_line_count != c->count) return LNV_ERR_INVALID_ARGUMENT;
    if (first_line > old_line_count || old_span > old_line_count - first_line) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    if (new_span > LNV_CODE_BUF_MAX_LINES ||
        old_line_count - old_span > LNV_CODE_BUF_MAX_LINES - new_span) {
        return LNV_ERR_LIMIT_EXCEEDED;
    }
    if (new_line_count != (old_line_count - old_span) + new_span) {
        return LNV_ERR_INVALID_ARGUMENT;
    }

    old_tail_start = first_line + old_span;
    new_tail_start = first_line + new_span;
    tail_count = old_line_count - old_tail_start;

    if (new_line_count > old_line_count) {
        r = lnv_code_hl_cache_resize(c, new_line_count);
        if (r != LNV_OK) return r;
        if (tail_count > 0u && new_tail_start != old_tail_start) {
            memmove(&c->lines[new_tail_start], &c->lines[old_tail_start],
                    (size_t)tail_count * sizeof(LnvCodeHighlightLine_));
        }
    } else if (new_line_count < old_line_count) {
        if (tail_count > 0u && new_tail_start != old_tail_start) {
            memmove(&c->lines[new_tail_start], &c->lines[old_tail_start],
                    (size_t)tail_count * sizeof(LnvCodeHighlightLine_));
        }
        r = lnv_code_hl_cache_resize(c, new_line_count);
        if (r != LNV_OK) return r;
    }
    /* Invalidate EVERY line inside the post-edit span [first_line, first_line + new_span)
     * so multi-line replacements cannot falsely converge on stale interior states. */
    if (new_span > 0u) {
        memset(&c->lines[first_line], 0, (size_t)new_span * sizeof(LnvCodeHighlightLine_));
    }
    return LNV_OK;
}

void lnv_code_hl_cache_invalidate_all(LnvCodeHighlightCache *c)
{
    if (c == NULL || c->lines == NULL || c->count == 0u) return;
    memset(c->lines, 0, (size_t)c->count * sizeof(LnvCodeHighlightLine_));
}

bool lnv_code_hl_cache_commit(LnvCodeHighlightCache *c, uint32_t line_index, uint64_t out_state)
{
    bool converged = false;
    if (c == NULL || line_index >= c->count) return false;
    if (c->lines[line_index].valid && c->lines[line_index].out_state == out_state) {
        converged = true;
    }
    c->lines[line_index].out_state = out_state;
    c->lines[line_index].valid = 1u;
    return converged;
}
