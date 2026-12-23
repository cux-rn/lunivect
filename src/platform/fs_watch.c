/*
 * Lunivect Platform - common layer for LnvFsWatch (RFC-0035, T5-OPUS-S).
 * SPDX-License-Identifier: MIT
 *
 * Manages argument/thread checks, pre-allocated root slots, O(1) coalescing queue with
 * current-state semantics, zero-alloc OVERFLOW / ROOT_GONE delivery, debounce deadline
 * tracking, and unlocked wake dispatch.
 */
#include "fs_watch_internal.h"

#include "lunivect/core/memory.h"
#include "lunivect/core/text.h"
#include "lunivect/core/time.h"

#include <limits.h>
#include <string.h>

/* ==== String / path helpers ================================================================= */

bool lnv_fsw_path_has_dot_segment_(const char *path, size_t len)
{
    size_t i = 0;
    if (path == NULL || len == 0) return false;
    while (i < len) {
        size_t start = i;
        while (i < len && path[i] != '/') ++i;
        if (i > start && path[start] == '.') {
            if (!((i - start == 1u) || (i - start == 2u && path[start + 1u] == '.'))) {
                return true;
            }
        }
        if (i < len) ++i;
    }
    return false;
}

static uint64_t lnv_fsw_hash_key_(LnvFsWatchId id, const char *path, size_t len)
{
    uint64_t h = lnv_hash_bytes(path, len, 0x9E3779B97F4A7C15ull ^ (uint64_t)id);
    return h ^ lnv_hash_u64((uint64_t)id);
}

static bool lnv_fsw_validate_input_path_(const char *path_utf8, size_t *out_len)
{
    size_t len;
    if (path_utf8 == NULL) return false;
    len = strlen(path_utf8);
    if (len == 0 || len > LNV_FSW_MAX_PATH_BYTES_) return false;
    if (!lnv_utf8_validate(path_utf8, len, NULL)) return false;
    *out_len = len;
    return true;
}

static void lnv_fsw_free_str_(LnvFsWatch *w, char **ptr, size_t *len, size_t *alloc_sz)
{
    if (*ptr != NULL) {
        lnv_free(w->alloc, *ptr, *alloc_sz, 1u);
        *ptr = NULL;
    }
    if (len != NULL) *len = 0;
    *alloc_sz = 0;
}

static LnvResult lnv_fsw_dup_str_(LnvFsWatch *w, const char *src, size_t len,
                                  char **out_ptr, size_t *out_len, size_t *out_alloc)
{
    size_t need;
    char *buf;
    if (len > LNV_FSW_MAX_PATH_BYTES_) return LNV_ERR_LIMIT_EXCEEDED;
    if (lnv_add_overflow_size(len, 1u, &need)) return LNV_ERR_OVERFLOW;
    if (w->string_bytes > LNV_FSW_MAX_STRING_POOL_BYTES_ ||
        need > LNV_FSW_MAX_STRING_POOL_BYTES_ - w->string_bytes) {
        return LNV_ERR_LIMIT_EXCEEDED;
    }
    buf = (char *)lnv_alloc(w->alloc, need, 1u);
    if (buf == NULL) return LNV_ERR_OUT_OF_MEMORY;
    if (len > 0) memcpy(buf, src, len);
    buf[len] = '\0';
    w->string_bytes += need;
    *out_ptr = buf;
    *out_len = len;
    *out_alloc = need;
    return LNV_OK;
}

/* ==== Root helpers ========================================================================== */

LnvFswRoot_ *lnv_fsw_find_root_locked_(LnvFsWatch *w, LnvFsWatchId id)
{
    uint32_t i;
    if (id == 0u) return NULL;
    for (i = 0; i < LNV_FS_WATCH_MAX_ROOTS; ++i) {
        if (w->roots[i].in_use && w->roots[i].id == id) return &w->roots[i];
    }
    return NULL;
}

/* ==== Pending pool + hash map =============================================================== */

static uint32_t lnv_fsw_next_pow2_(uint32_t v)
{
    uint32_t p = 64u;
    while (p < v && p < (1u << 20)) p <<= 1u;
    return p;
}

static void lnv_fsw_hash_insert_(LnvFsWatch *w, uint32_t idx)
{
    LnvFswPending_ *e = &w->pool[idx];
    uint32_t b;
    if (w->bucket_count == 0u || e->in_hash) return;
    b = (uint32_t)(lnv_fsw_hash_key_(e->watch_id, e->path, e->path_len) & (uint64_t)(w->bucket_count - 1u));
    e->hash_next = w->buckets[b];
    w->buckets[b] = idx;
    e->in_hash = true;
}

static void lnv_fsw_hash_remove_(LnvFsWatch *w, uint32_t idx)
{
    LnvFswPending_ *e = &w->pool[idx];
    uint32_t b, cur, prev = LNV_FSW_INVALID_IDX_;
    if (w->bucket_count == 0u || !e->in_hash) return;
    b = (uint32_t)(lnv_fsw_hash_key_(e->watch_id, e->path, e->path_len) & (uint64_t)(w->bucket_count - 1u));
    cur = w->buckets[b];
    while (cur != LNV_FSW_INVALID_IDX_) {
        if (cur == idx) {
            if (prev == LNV_FSW_INVALID_IDX_) {
                w->buckets[b] = e->hash_next;
            } else {
                w->pool[prev].hash_next = e->hash_next;
            }
            e->hash_next = LNV_FSW_INVALID_IDX_;
            e->in_hash = false;
            return;
        }
        prev = cur;
        cur = w->pool[cur].hash_next;
    }
    e->in_hash = false;
}

static uint32_t lnv_fsw_hash_find_(const LnvFsWatch *w, LnvFsWatchId id,
                                   const char *path, size_t len)
{
    uint32_t b, cur;
    if (w->bucket_count == 0u || w->live_count == 0u) return LNV_FSW_INVALID_IDX_;
    b = (uint32_t)(lnv_fsw_hash_key_(id, path, len) & (uint64_t)(w->bucket_count - 1u));
    cur = w->buckets[b];
    while (cur != LNV_FSW_INVALID_IDX_) {
        const LnvFswPending_ *e = &w->pool[cur];
        if (e->alive && e->watch_id == id && e->path_len == len &&
            (len == 0u || memcmp(e->path, path, len) == 0)) {
            return cur;
        }
        cur = e->hash_next;
    }
    return LNV_FSW_INVALID_IDX_;
}

static LnvResult lnv_fsw_grow_pool_(LnvFsWatch *w)
{
    uint32_t new_cap, new_buckets, i;
    LnvFswPending_ *new_pool;
    uint32_t *new_bkt;
    size_t old_bytes, new_bytes, old_bkt_bytes, new_bkt_bytes;

    if (w->pool_cap >= w->max_queue_events) return LNV_ERR_LIMIT_EXCEEDED;
    new_cap = w->pool_cap == 0u ? 64u : w->pool_cap * 2u;
    if (new_cap > w->max_queue_events) new_cap = w->max_queue_events;
    if (lnv_mul_overflow_size(new_cap, sizeof(LnvFswPending_), &new_bytes)) return LNV_ERR_OVERFLOW;
    new_buckets = lnv_fsw_next_pow2_(new_cap * 2u);
    if (lnv_mul_overflow_size(new_buckets, sizeof(uint32_t), &new_bkt_bytes)) return LNV_ERR_OVERFLOW;

    new_pool = (LnvFswPending_ *)lnv_alloc(w->alloc, new_bytes, LNV_ALIGNOF(LnvFswPending_));
    if (new_pool == NULL) return LNV_ERR_OUT_OF_MEMORY;
    new_bkt = (uint32_t *)lnv_alloc(w->alloc, new_bkt_bytes, LNV_ALIGNOF(uint32_t));
    if (new_bkt == NULL) {
        lnv_free(w->alloc, new_pool, new_bytes, LNV_ALIGNOF(LnvFswPending_));
        return LNV_ERR_OUT_OF_MEMORY;
    }

    if (w->pool != NULL && w->pool_cap > 0u) {
        old_bytes = (size_t)w->pool_cap * sizeof(LnvFswPending_);
        memcpy(new_pool, w->pool, old_bytes);
        lnv_free(w->alloc, w->pool, old_bytes, LNV_ALIGNOF(LnvFswPending_));
    }
    if (w->buckets != NULL && w->bucket_count > 0u) {
        old_bkt_bytes = (size_t)w->bucket_count * sizeof(uint32_t);
        lnv_free(w->alloc, w->buckets, old_bkt_bytes, LNV_ALIGNOF(uint32_t));
    }

    for (i = w->pool_cap; i < new_cap; ++i) {
        memset(&new_pool[i], 0, sizeof(LnvFswPending_));
        new_pool[i].prev = LNV_FSW_INVALID_IDX_;
        new_pool[i].next = (i + 1u < new_cap) ? (i + 1u) : w->free_head;
        new_pool[i].hash_next = LNV_FSW_INVALID_IDX_;
    }
    w->free_head = w->pool_cap;
    w->pool = new_pool;
    w->pool_cap = new_cap;

    for (i = 0; i < new_buckets; ++i) new_bkt[i] = LNV_FSW_INVALID_IDX_;
    w->buckets = new_bkt;
    w->bucket_count = new_buckets;

    /* Rehash live entries. */
    i = w->fifo_head;
    while (i != LNV_FSW_INVALID_IDX_) {
        w->pool[i].hash_next = LNV_FSW_INVALID_IDX_;
        if (w->pool[i].in_hash) {
            w->pool[i].in_hash = false;
            lnv_fsw_hash_insert_(w, i);
        }
        i = w->pool[i].next;
    }
    return LNV_OK;
}

static void lnv_fsw_unlink_free_(LnvFsWatch *w, uint32_t idx)
{
    LnvFswPending_ *e = &w->pool[idx];
    lnv_fsw_hash_remove_(w, idx);
    if (e->prev != LNV_FSW_INVALID_IDX_) {
        w->pool[e->prev].next = e->next;
    } else {
        w->fifo_head = e->next;
    }
    if (e->next != LNV_FSW_INVALID_IDX_) {
        w->pool[e->next].prev = e->prev;
    } else {
        w->fifo_tail = e->prev;
    }
    if (e->path != NULL) {
        w->string_bytes -= e->path_alloc;
        lnv_fsw_free_str_(w, &e->path, &e->path_len, &e->path_alloc);
    }
    if (e->old_path != NULL) {
        w->string_bytes -= e->old_path_alloc;
        lnv_fsw_free_str_(w, &e->old_path, &e->old_path_len, &e->old_path_alloc);
    }
    e->alive = false;
    e->notified = false;
    e->in_hash = false;
    e->watch_id = 0u;
    e->kind = 0u;
    e->prev = LNV_FSW_INVALID_IDX_;
    e->next = w->free_head;
    e->hash_next = LNV_FSW_INVALID_IDX_;
    w->free_head = idx;
    if (w->live_count > 0u) w->live_count--;
}

void lnv_fsw_discard_root_events_locked_(LnvFsWatch *w, LnvFsWatchId id)
{
    uint32_t cur = w->fifo_head;
    while (cur != LNV_FSW_INVALID_IDX_) {
        uint32_t next = w->pool[cur].next;
        if (w->pool[cur].watch_id == id) {
            lnv_fsw_unlink_free_(w, cur);
        }
        cur = next;
    }
}

void lnv_fsw_mark_overflow_locked_(LnvFsWatch *w, LnvFsWatchId id)
{
    LnvFswRoot_ *r = lnv_fsw_find_root_locked_(w, id);
    if (r == NULL || !r->active) return;
    lnv_fsw_discard_root_events_locked_(w, id);
    r->overflow_pending = true;
    r->wake_needed = true;
}

void lnv_fsw_mark_root_gone_locked_(LnvFsWatch *w, LnvFsWatchId id)
{
    LnvFswRoot_ *r = lnv_fsw_find_root_locked_(w, id);
    if (r == NULL || r->root_gone_emitted || r->root_gone_pending) return;
    r->active = false;
    r->overflow_pending = false;
    r->root_gone_pending = true;
    r->wake_needed = true;
}

static LnvResult lnv_fsw_alloc_entry_locked_(LnvFsWatch *w,
                                             LnvFsWatchId id,
                                             LnvFsWatchKind kind,
                                             uint32_t is_dir,
                                             const char *path,
                                             size_t path_len,
                                             const char *old_path,
                                             size_t old_path_len,
                                             int64_t now_ns)
{
    uint32_t idx;
    char *p_copy = NULL, *old_copy = NULL;
    size_t p_len = 0, p_alloc = 0, o_len = 0, o_alloc = 0;
    LnvResult res;
    LnvFswPending_ *e;

    if (w->live_count >= w->max_queue_events) return LNV_ERR_LIMIT_EXCEEDED;
    res = lnv_fsw_dup_str_(w, path, path_len, &p_copy, &p_len, &p_alloc);
    if (res != LNV_OK) return res;
    if (old_path != NULL && old_path_len > 0u) {
        res = lnv_fsw_dup_str_(w, old_path, old_path_len, &old_copy, &o_len, &o_alloc);
        if (res != LNV_OK) {
            w->string_bytes -= p_alloc;
            lnv_fsw_free_str_(w, &p_copy, &p_len, &p_alloc);
            return res;
        }
    }

    if (w->free_head == LNV_FSW_INVALID_IDX_) {
        res = lnv_fsw_grow_pool_(w);
        if (res != LNV_OK) {
            w->string_bytes -= p_alloc;
            lnv_fsw_free_str_(w, &p_copy, &p_len, &p_alloc);
            if (old_copy != NULL) {
                w->string_bytes -= o_alloc;
                lnv_fsw_free_str_(w, &old_copy, &o_len, &o_alloc);
            }
            return res;
        }
    }

    idx = w->free_head;
    e = &w->pool[idx];
    w->free_head = e->next;

    e->alive = true;
    e->notified = false;
    e->in_hash = false;
    e->watch_id = id;
    e->kind = kind;
    e->is_dir = is_dir;
    e->first_ns = now_ns;
    e->last_ns = now_ns;
    e->deadline_ns = now_ns + w->debounce_ns;
    e->path = p_copy;
    e->path_len = p_len;
    e->path_alloc = p_alloc;
    e->old_path = old_copy;
    e->old_path_len = o_len;
    e->old_path_alloc = o_alloc;
    e->prev = w->fifo_tail;
    e->next = LNV_FSW_INVALID_IDX_;
    e->hash_next = LNV_FSW_INVALID_IDX_;

    if (w->fifo_tail != LNV_FSW_INVALID_IDX_) {
        w->pool[w->fifo_tail].next = idx;
    } else {
        w->fifo_head = idx;
    }
    w->fifo_tail = idx;
    w->live_count++;
    lnv_fsw_hash_insert_(w, idx);
    return LNV_OK;
}

static void lnv_fsw_merge_non_rename_locked_(LnvFsWatch *w, LnvFsWatchId id,
                                             LnvFsWatchKind kind, uint32_t is_dir,
                                             const char *path, size_t path_len,
                                             int64_t now_ns)
{
    uint32_t idx;
    LnvResult res;

    if (is_dir) kind &= ~LNV_FS_WATCH_MODIFIED;
    if (kind == 0u) return;

    idx = lnv_fsw_hash_find_(w, id, path, path_len);
    if (idx != LNV_FSW_INVALID_IDX_) {
        LnvFswPending_ *e = &w->pool[idx];
        LnvFsWatchKind cur = e->kind;
        LnvFsWatchKind merged = cur;
        uint32_t dir = is_dir ? 1u : e->is_dir;

        if ((cur & LNV_FS_WATCH_RENAMED) != 0u) {
            if ((kind & LNV_FS_WATCH_REMOVED) != 0u) {
                /* File was renamed old -> path (possibly overwriting a pre-existing `path`),
                 * then `path` was removed: both `old` and (for files) `path` are now gone. */
                char old_buf[LNV_FSW_MAX_PATH_BYTES_ + 1u];
                size_t old_len = e->old_path_len;
                bool has_old = (e->old_path != NULL && old_len > 0u && old_len <= LNV_FSW_MAX_PATH_BYTES_);
                if (has_old) memcpy(old_buf, e->old_path, old_len);
                if (!dir) {
                    e->kind = LNV_FS_WATCH_REMOVED;
                    if (e->old_path != NULL) {
                        w->string_bytes -= e->old_path_alloc;
                        lnv_fsw_free_str_(w, &e->old_path, &e->old_path_len, &e->old_path_alloc);
                    }
                    e->last_ns = now_ns;
                } else {
                    lnv_fsw_unlink_free_(w, idx);
                }
                if (has_old && lnv_fsw_hash_find_(w, id, old_buf, old_len) == LNV_FSW_INVALID_IDX_) {
                    lnv_fsw_merge_non_rename_locked_(w, id, LNV_FS_WATCH_REMOVED, dir,
                                                     old_buf, old_len, now_ns);
                }
                return;
            }
            if ((kind & LNV_FS_WATCH_MODIFIED) != 0u && !dir) merged |= LNV_FS_WATCH_MODIFIED;
            if ((kind & LNV_FS_WATCH_ATTR) != 0u) merged |= LNV_FS_WATCH_ATTR;
            e->kind = merged;
            e->is_dir = dir;
            e->last_ns = now_ns;
            return;
        }

        if ((kind & LNV_FS_WATCH_REMOVED) != 0u) {
            if ((cur & LNV_FS_WATCH_CREATED) != 0u) {
                /* Created then removed within debounce window: cancel out completely. */
                lnv_fsw_unlink_free_(w, idx);
                return;
            }
            merged = LNV_FS_WATCH_REMOVED;
        } else if ((kind & LNV_FS_WATCH_CREATED) != 0u) {
            if ((cur & LNV_FS_WATCH_REMOVED) != 0u) {
                /* Removed then re-created within debounce window: MODIFIED (or drop for dir). */
                merged = dir ? 0u : LNV_FS_WATCH_MODIFIED;
                if (merged == 0u) {
                    lnv_fsw_unlink_free_(w, idx);
                    return;
                }
            } else {
                merged |= LNV_FS_WATCH_CREATED;
            }
        } else {
            if ((kind & LNV_FS_WATCH_MODIFIED) != 0u) {
                if ((cur & LNV_FS_WATCH_CREATED) == 0u && (cur & LNV_FS_WATCH_REMOVED) == 0u && !dir) {
                    merged |= LNV_FS_WATCH_MODIFIED;
                }
            }
            if ((kind & LNV_FS_WATCH_ATTR) != 0u) {
                if ((cur & LNV_FS_WATCH_REMOVED) == 0u) merged |= LNV_FS_WATCH_ATTR;
            }
        }

        if (dir) merged &= ~LNV_FS_WATCH_MODIFIED;
        if (merged == 0u) {
            lnv_fsw_unlink_free_(w, idx);
            return;
        }
        e->kind = merged;
        e->is_dir = dir;
        e->last_ns = now_ns;
        return;
    }

    res = lnv_fsw_alloc_entry_locked_(w, id, kind, is_dir, path, path_len, NULL, 0u, now_ns);
    if (res != LNV_OK) {
        lnv_fsw_mark_overflow_locked_(w, id);
    }
}

static bool old_len_eq(const char *a, size_t alen, const char *b, size_t blen)
{
    return alen == blen && (alen == 0u || memcmp(a, b, alen) == 0);
}

static void lnv_fsw_move_before_(LnvFsWatch *w, uint32_t idx, uint32_t before_idx)
{
    LnvFswPending_ *e = &w->pool[idx];
    LnvFswPending_ *b = &w->pool[before_idx];
    if (idx == before_idx || e->next == before_idx) return;
    if (e->prev != LNV_FSW_INVALID_IDX_) {
        w->pool[e->prev].next = e->next;
    } else {
        w->fifo_head = e->next;
    }
    if (e->next != LNV_FSW_INVALID_IDX_) {
        w->pool[e->next].prev = e->prev;
    } else {
        w->fifo_tail = e->prev;
    }
    e->prev = b->prev;
    e->next = before_idx;
    if (b->prev != LNV_FSW_INVALID_IDX_) {
        w->pool[b->prev].next = idx;
    } else {
        w->fifo_head = idx;
    }
    b->prev = idx;
}

/* Rewrites all pending entries under `old_dir/` to `new_dir/`, keeping their relative
 * FIFO order intact (never hopping over unrelated events). If `dir_idx` is valid, moves
 * the directory rename strictly BEFORE the first rewritten entry so callers see the
 * directory rename first. */
static void lnv_fsw_rewrite_dir_children_locked_(LnvFsWatch *w, LnvFsWatchId id,
                                                 const char *old_dir, size_t old_len,
                                                 const char *new_dir, size_t new_len,
                                                 uint32_t dir_idx,
                                                 int64_t min_deadline_ns)
{
    uint32_t cur, count = 0u, cap = 0u;
    uint32_t *matches = NULL;
    uint32_t stack_matches[64];
    uint32_t i, first_alive = LNV_FSW_INVALID_IDX_;

    if (old_len == 0u || new_len == 0u || w->live_count == 0u) return;

    matches = stack_matches;
    cap = 64u;
    cur = w->fifo_head;
    while (cur != LNV_FSW_INVALID_IDX_) {
        const LnvFswPending_ *e = &w->pool[cur];
        bool match_path = (e->path != NULL && e->path_len > old_len &&
                           e->path[old_len] == '/' && memcmp(e->path, old_dir, old_len) == 0);
        bool match_old = (e->old_path != NULL && e->old_path_len > old_len &&
                          e->old_path[old_len] == '/' && memcmp(e->old_path, old_dir, old_len) == 0);
        if (e->alive && e->watch_id == id && (match_path || match_old)) {
            if (count == cap) {
                uint32_t new_cap = cap * 2u;
                size_t new_bytes;
                uint32_t *nm;
                if (lnv_mul_overflow_size(new_cap, sizeof(uint32_t), &new_bytes)) {
                    if (matches != stack_matches) lnv_free(w->alloc, matches, (size_t)cap * sizeof(uint32_t), LNV_ALIGNOF(uint32_t));
                    lnv_fsw_mark_overflow_locked_(w, id);
                    return;
                }
                nm = (uint32_t *)lnv_alloc(w->alloc, new_bytes, LNV_ALIGNOF(uint32_t));
                if (nm == NULL) {
                    if (matches != stack_matches) lnv_free(w->alloc, matches, (size_t)cap * sizeof(uint32_t), LNV_ALIGNOF(uint32_t));
                    lnv_fsw_mark_overflow_locked_(w, id);
                    return;
                }
                memcpy(nm, matches, (size_t)count * sizeof(uint32_t));
                if (matches != stack_matches) lnv_free(w->alloc, matches, (size_t)cap * sizeof(uint32_t), LNV_ALIGNOF(uint32_t));
                matches = nm;
                cap = new_cap;
            }
            matches[count++] = cur;
        }
        cur = e->next;
    }

    for (i = 0; i < count; ++i) {
        uint32_t idx = matches[i];
        LnvFswPending_ *e = &w->pool[idx];
        bool match_path, match_old;

        if (!e->alive) continue;
        match_path = (e->path != NULL && e->path_len > old_len &&
                      e->path[old_len] == '/' && memcmp(e->path, old_dir, old_len) == 0);
        match_old = (e->old_path != NULL && e->old_path_len > old_len &&
                     e->old_path[old_len] == '/' && memcmp(e->old_path, old_dir, old_len) == 0);

        if (match_old) {
            char new_old[LNV_FSW_MAX_PATH_BYTES_ + 1u];
            size_t osuf = e->old_path_len - old_len;
            size_t ototal;
            char *nop = NULL;
            size_t nop_len = 0u, nop_alloc = 0u;
            if (lnv_add_overflow_size(new_len, osuf, &ototal) || ototal > LNV_FSW_MAX_PATH_BYTES_) {
                lnv_fsw_mark_overflow_locked_(w, id);
                break;
            }
            memcpy(new_old, new_dir, new_len);
            memcpy(new_old + new_len, e->old_path + old_len, osuf);
            new_old[ototal] = '\0';
            if (lnv_fsw_dup_str_(w, new_old, ototal, &nop, &nop_len, &nop_alloc) != LNV_OK) {
                lnv_fsw_mark_overflow_locked_(w, id);
                break;
            }
            w->string_bytes -= e->old_path_alloc;
            lnv_fsw_free_str_(w, &e->old_path, &e->old_path_len, &e->old_path_alloc);
            e->old_path = nop;
            e->old_path_len = nop_len;
            e->old_path_alloc = nop_alloc;
        }

        if (match_path) {
            char new_buf[LNV_FSW_MAX_PATH_BYTES_ + 1u];
            size_t suffix_len = e->path_len - old_len;
            size_t total_len;
            char *np = NULL;
            size_t np_len = 0u, np_alloc = 0u;
            bool was_in_hash = e->in_hash;
            uint32_t collide;

            if (lnv_add_overflow_size(new_len, suffix_len, &total_len) ||
                total_len > LNV_FSW_MAX_PATH_BYTES_) {
                lnv_fsw_mark_overflow_locked_(w, id);
                break;
            }
            memcpy(new_buf, new_dir, new_len);
            memcpy(new_buf + new_len, e->path + old_len, suffix_len);
            new_buf[total_len] = '\0';

            if (was_in_hash) {
                lnv_fsw_hash_remove_(w, idx);
                collide = lnv_fsw_hash_find_(w, id, new_buf, total_len);
                if (collide != LNV_FSW_INVALID_IDX_) {
                    LnvFswPending_ *ce = &w->pool[collide];
                    if ((ce->kind & LNV_FS_WATCH_REMOVED) != 0u && (e->kind & LNV_FS_WATCH_CREATED) != 0u) {
                        e->kind = e->is_dir ? 0u : LNV_FS_WATCH_MODIFIED;
                    }
                    if ((ce->kind & LNV_FS_WATCH_RENAMED) != 0u && ce->old_path != NULL &&
                        ce->old_path_len > 0u && ce->old_path_len <= LNV_FSW_MAX_PATH_BYTES_) {
                        char ce_old[LNV_FSW_MAX_PATH_BYTES_ + 1u];
                        size_t ce_old_len = ce->old_path_len;
                        uint32_t ce_dir = ce->is_dir;
                        memcpy(ce_old, ce->old_path, ce_old_len);
                        lnv_fsw_unlink_free_(w, collide);
                        if (lnv_fsw_hash_find_(w, id, ce_old, ce_old_len) == LNV_FSW_INVALID_IDX_) {
                            lnv_fsw_merge_non_rename_locked_(w, id, LNV_FS_WATCH_REMOVED, ce_dir,
                                                             ce_old, ce_old_len, e->last_ns);
                        }
                    } else {
                        lnv_fsw_unlink_free_(w, collide);
                    }
                    if (e->kind == 0u) {
                        lnv_fsw_unlink_free_(w, idx);
                        continue;
                    }
                }
            }

            if (lnv_fsw_dup_str_(w, new_buf, total_len, &np, &np_len, &np_alloc) != LNV_OK) {
                if (was_in_hash) lnv_fsw_hash_insert_(w, idx);
                lnv_fsw_mark_overflow_locked_(w, id);
                break;
            }
            w->string_bytes -= e->path_alloc;
            lnv_fsw_free_str_(w, &e->path, &e->path_len, &e->path_alloc);
            e->path = np;
            e->path_len = np_len;
            e->path_alloc = np_alloc;
            if (was_in_hash) lnv_fsw_hash_insert_(w, idx);
        }

        if (e->deadline_ns < min_deadline_ns) e->deadline_ns = min_deadline_ns;
        if (first_alive == LNV_FSW_INVALID_IDX_) first_alive = idx;
    }

    if (dir_idx != LNV_FSW_INVALID_IDX_ && first_alive != LNV_FSW_INVALID_IDX_ &&
        w->pool[dir_idx].alive && w->pool[first_alive].alive) {
        /* Move dir_idx before first_alive only if dir_idx currently appears after it. */
        uint32_t scan = w->pool[first_alive].next;
        bool need_move = false;
        while (scan != LNV_FSW_INVALID_IDX_) {
            if (scan == dir_idx) {
                need_move = true;
                break;
            }
            scan = w->pool[scan].next;
        }
        if (need_move) lnv_fsw_move_before_(w, dir_idx, first_alive);
    }

    if (matches != stack_matches) {
        lnv_free(w->alloc, matches, (size_t)cap * sizeof(uint32_t), LNV_ALIGNOF(uint32_t));
    }
}

void lnv_fsw_push_event_locked_(LnvFsWatch *w,
                                LnvFsWatchId id,
                                LnvFsWatchKind kind,
                                uint32_t is_dir,
                                bool is_hidden,
                                const char *path,
                                size_t path_len,
                                const char *old_path,
                                size_t old_path_len,
                                int64_t now_ns)
{
    LnvFswRoot_ *r = lnv_fsw_find_root_locked_(w, id);
    bool ignore_hidden, old_hidden, new_hidden;

    if (r == NULL || !r->active || r->overflow_pending || r->root_gone_emitted) return;
    if (path == NULL || path_len == 0u || path_len > LNV_FSW_MAX_PATH_BYTES_) {
        lnv_fsw_mark_overflow_locked_(w, id);
        return;
    }

    ignore_hidden = (r->flags & LNV_FS_WATCH_IGNORE_HIDDEN) != 0u;
    new_hidden = is_hidden || (ignore_hidden && lnv_fsw_path_has_dot_segment_(path, path_len));
    old_hidden = (old_path != NULL && old_path_len > 0u) &&
                 (ignore_hidden && lnv_fsw_path_has_dot_segment_(old_path, old_path_len));

    if ((kind & LNV_FS_WATCH_RENAMED) != 0u && old_path != NULL && old_path_len > 0u) {
        uint32_t src_idx, dst_idx;
        if (ignore_hidden && old_hidden && new_hidden) return;
        if (ignore_hidden && old_hidden && !new_hidden) {
            /* e.g. editor safe-save from hidden temp file to visible target:
             * drop temp file, report MODIFIED on target (or CREATED merged if absent). */
            dst_idx = lnv_fsw_hash_find_(w, id, path, path_len);
            if (dst_idx != LNV_FSW_INVALID_IDX_) {
                LnvFswPending_ *dst = &w->pool[dst_idx];
                if ((dst->kind & LNV_FS_WATCH_REMOVED) != 0u) {
                    lnv_fsw_merge_non_rename_locked_(w, id, LNV_FS_WATCH_CREATED, is_dir,
                                                     path, path_len, now_ns);
                } else {
                    lnv_fsw_merge_non_rename_locked_(w, id, LNV_FS_WATCH_MODIFIED, is_dir,
                                                     path, path_len, now_ns);
                }
            } else {
                lnv_fsw_merge_non_rename_locked_(w, id, is_dir ? LNV_FS_WATCH_CREATED : LNV_FS_WATCH_MODIFIED,
                                                 is_dir, path, path_len, now_ns);
            }
            if (is_dir) {
                lnv_fsw_rewrite_dir_children_locked_(w, id, old_path, old_path_len,
                                                     path, path_len, LNV_FSW_INVALID_IDX_,
                                                     now_ns + w->debounce_ns);
            }
            return;
        }
        if (ignore_hidden && !old_hidden && new_hidden) {
            lnv_fsw_merge_non_rename_locked_(w, id, LNV_FS_WATCH_REMOVED, is_dir,
                                             old_path, old_path_len, now_ns);
            if (is_dir) {
                lnv_fsw_rewrite_dir_children_locked_(w, id, old_path, old_path_len,
                                                     path, path_len, LNV_FSW_INVALID_IDX_,
                                                     now_ns + w->debounce_ns);
            }
            return;
        }
        if (old_len_eq(old_path, old_path_len, path, path_len)) return;

        src_idx = lnv_fsw_hash_find_(w, id, old_path, old_path_len);
        if (src_idx != LNV_FSW_INVALID_IDX_) {
            LnvFswPending_ *src = &w->pool[src_idx];
            if ((src->kind & LNV_FS_WATCH_CREATED) != 0u && (src->kind & LNV_FS_WATCH_REMOVED) == 0u) {
                /* Temp file created and renamed onto target within same debounce window:
                 * drop temp file event; update target as MODIFIED (safe-save) if overwriting or
                 * already pending, else CREATED. */
                lnv_fsw_unlink_free_(w, src_idx);
                dst_idx = lnv_fsw_hash_find_(w, id, path, path_len);
                if (dst_idx != LNV_FSW_INVALID_IDX_) {
                    LnvFswPending_ *dst = &w->pool[dst_idx];
                    if ((dst->kind & LNV_FS_WATCH_REMOVED) != 0u) {
                        lnv_fsw_merge_non_rename_locked_(w, id, LNV_FS_WATCH_CREATED, is_dir,
                                                         path, path_len, now_ns);
                    } else {
                        lnv_fsw_merge_non_rename_locked_(w, id, LNV_FS_WATCH_MODIFIED, is_dir,
                                                         path, path_len, now_ns);
                    }
                } else {
                    /* Safe-save over a target not yet seen in this window: `target` may have
                     * existed before the window, so emit MODIFIED for files (never CREATED),
                     * ensuring a subsequent REMOVED(target) is not wrongly cancelled out. */
                    lnv_fsw_merge_non_rename_locked_(w, id,
                                                     is_dir ? LNV_FS_WATCH_CREATED : LNV_FS_WATCH_MODIFIED,
                                                     is_dir, path, path_len, now_ns);
                }
                if (is_dir) {
                    uint32_t d_idx = lnv_fsw_hash_find_(w, id, path, path_len);
                    lnv_fsw_rewrite_dir_children_locked_(w, id, old_path, old_path_len,
                                                         path, path_len, d_idx,
                                                         now_ns + w->debounce_ns);
                }
                return;
            }
            if ((src->kind & LNV_FS_WATCH_RENAMED) != 0u && src->old_path != NULL) {
                /* Chain rename: orig_old -> old_path, then old_path -> path  ==>  orig_old -> path.
                 * Check if ANY entry after `src_idx` in FIFO references `orig_old` or `path`
                 * (either as path or old_path). If so, we cannot safely mutate `src` in place
                 * without reordering past that event: freeze `src` in place (remove from hash)
                 * and append the second rename at fifo_tail to preserve exact causal order! */
                char orig_old[LNV_FSW_MAX_PATH_BYTES_ + 1u];
                size_t orig_len = src->old_path_len;
                bool has_orig = (orig_len > 0u && orig_len <= LNV_FSW_MAX_PATH_BYTES_);
                bool safe_to_chain = true;
                if (has_orig) {
                    uint32_t scan = src->next;
                    memcpy(orig_old, src->old_path, orig_len);
                    while (scan != LNV_FSW_INVALID_IDX_) {
                        const LnvFswPending_ *se = &w->pool[scan];
                        if (se->alive && se->watch_id == id) {
                            if ((se->path != NULL &&
                                 (old_len_eq(se->path, se->path_len, orig_old, orig_len) ||
                                  old_len_eq(se->path, se->path_len, path, path_len))) ||
                                (se->old_path != NULL &&
                                 (old_len_eq(se->old_path, se->old_path_len, orig_old, orig_len) ||
                                  old_len_eq(se->old_path, se->old_path_len, path, path_len)))) {
                                safe_to_chain = false;
                                break;
                            }
                        }
                        scan = se->next;
                    }
                    if (!safe_to_chain) {
                        /* Freeze `src` in FIFO order (no longer coalesce-targetable) and fall
                         * through to append RENAMED(old_path -> path) at fifo_tail. */
                        lnv_fsw_hash_remove_(w, src_idx);
                    } else if (orig_len == path_len && memcmp(orig_old, path, path_len) == 0) {
                        /* Renamed a -> b -> a within the same window: cancel dir rename,
                         * still rewrite pending b/... children back to a/...!
                         * For files, `b` may have existed and been overwritten (emit REMOVED(b)),
                         * and `a` may have originated from an earlier safe-save MODIFIED(a)
                         * before `a -> b` (emit MODIFIED(a) so callers never lose `a`). */
                        lnv_fsw_unlink_free_(w, src_idx);
                        if (is_dir) {
                            lnv_fsw_rewrite_dir_children_locked_(w, id, old_path, old_path_len,
                                                                 path, path_len, LNV_FSW_INVALID_IDX_,
                                                                 now_ns + w->debounce_ns);
                        } else {
                            if (lnv_fsw_hash_find_(w, id, old_path, old_path_len) == LNV_FSW_INVALID_IDX_) {
                                lnv_fsw_merge_non_rename_locked_(w, id, LNV_FS_WATCH_REMOVED, 0u,
                                                                 old_path, old_path_len, now_ns);
                            }
                            lnv_fsw_merge_non_rename_locked_(w, id, LNV_FS_WATCH_MODIFIED, 0u,
                                                             path, path_len, now_ns);
                        }
                        return;
                    } else {
                        /* Remove any existing pending entry at `path` (preserving its old_path as REMOVED). */
                        dst_idx = lnv_fsw_hash_find_(w, id, path, path_len);
                        if (dst_idx != LNV_FSW_INVALID_IDX_ && dst_idx != src_idx) {
                            LnvFswPending_ *dst = &w->pool[dst_idx];
                            if ((dst->kind & LNV_FS_WATCH_RENAMED) != 0u && dst->old_path != NULL &&
                                dst->old_path_len > 0u && dst->old_path_len <= LNV_FSW_MAX_PATH_BYTES_) {
                                char dst_old[LNV_FSW_MAX_PATH_BYTES_ + 1u];
                                size_t dst_old_len = dst->old_path_len;
                                uint32_t dst_dir = dst->is_dir;
                                memcpy(dst_old, dst->old_path, dst_old_len);
                                lnv_fsw_unlink_free_(w, dst_idx);
                                if (!old_len_eq(dst_old, dst_old_len, orig_old, orig_len) &&
                                    lnv_fsw_hash_find_(w, id, dst_old, dst_old_len) == LNV_FSW_INVALID_IDX_) {
                                    lnv_fsw_merge_non_rename_locked_(w, id, LNV_FS_WATCH_REMOVED, dst_dir,
                                                                     dst_old, dst_old_len, now_ns);
                                }
                            } else {
                                lnv_fsw_unlink_free_(w, dst_idx);
                            }
                        }

                        /* Update src->path in place: old_path -> path, keeping src->old_path = orig_old
                         * and src's original FIFO position! */
                        {
                            char *np = NULL;
                            size_t np_len = 0u, np_alloc = 0u;
                            lnv_fsw_hash_remove_(w, src_idx);
                            if (lnv_fsw_dup_str_(w, path, path_len, &np, &np_len, &np_alloc) != LNV_OK) {
                                lnv_fsw_hash_insert_(w, src_idx);
                                lnv_fsw_mark_overflow_locked_(w, id);
                                return;
                            }
                            w->string_bytes -= src->path_alloc;
                            lnv_fsw_free_str_(w, &src->path, &src->path_len, &src->path_alloc);
                            src->path = np;
                            src->path_len = np_len;
                            src->path_alloc = np_alloc;
                            src->is_dir = is_dir ? 1u : src->is_dir;
                            src->last_ns = now_ns;
                            src->deadline_ns = now_ns + w->debounce_ns;
                            lnv_fsw_hash_insert_(w, src_idx);
                        }

                        if (!is_dir && lnv_fsw_hash_find_(w, id, old_path, old_path_len) == LNV_FSW_INVALID_IDX_) {
                            lnv_fsw_merge_non_rename_locked_(w, id, LNV_FS_WATCH_REMOVED, 0u,
                                                             old_path, old_path_len, now_ns);
                        }
                        if (is_dir) {
                            lnv_fsw_rewrite_dir_children_locked_(w, id, old_path, old_path_len,
                                                                 path, path_len, src_idx,
                                                                 now_ns + w->debounce_ns);
                        }
                        return;
                    }
                } else {
                    lnv_fsw_unlink_free_(w, src_idx);
                }
            } else {
                /* Otherwise drop pending MODIFIED/ATTR on old_path so we emit clean RENAMED(old -> new). */
                lnv_fsw_unlink_free_(w, src_idx);
            }
        }

        dst_idx = lnv_fsw_hash_find_(w, id, path, path_len);
        if (dst_idx != LNV_FSW_INVALID_IDX_) {
            LnvFswPending_ *dst = &w->pool[dst_idx];
            if ((dst->kind & LNV_FS_WATCH_RENAMED) != 0u && dst->old_path != NULL &&
                dst->old_path_len > 0u && dst->old_path_len <= LNV_FSW_MAX_PATH_BYTES_) {
                char dst_old[LNV_FSW_MAX_PATH_BYTES_ + 1u];
                size_t dst_old_len = dst->old_path_len;
                uint32_t dst_dir = dst->is_dir;
                memcpy(dst_old, dst->old_path, dst_old_len);
                lnv_fsw_unlink_free_(w, dst_idx);
                if (!old_len_eq(dst_old, dst_old_len, old_path, old_path_len) &&
                    lnv_fsw_hash_find_(w, id, dst_old, dst_old_len) == LNV_FSW_INVALID_IDX_) {
                    lnv_fsw_merge_non_rename_locked_(w, id, LNV_FS_WATCH_REMOVED, dst_dir,
                                                     dst_old, dst_old_len, now_ns);
                }
            } else {
                lnv_fsw_unlink_free_(w, dst_idx);
            }
        }

        if (lnv_fsw_alloc_entry_locked_(w, id, LNV_FS_WATCH_RENAMED, is_dir,
                                        path, path_len, old_path, old_path_len,
                                        now_ns) != LNV_OK) {
            lnv_fsw_mark_overflow_locked_(w, id);
            return;
        }
        if (is_dir) {
            uint32_t d_idx = lnv_fsw_hash_find_(w, id, path, path_len);
            lnv_fsw_rewrite_dir_children_locked_(w, id, old_path, old_path_len,
                                                 path, path_len, d_idx,
                                                 now_ns + w->debounce_ns);
        }
        return;
    }

    if (ignore_hidden && new_hidden) return;
    lnv_fsw_merge_non_rename_locked_(w, id, kind, is_dir, path, path_len, now_ns);
}

/* ==== Worker wait & wake helpers ============================================================ */

int64_t lnv_fsw_next_worker_wait_ns_locked_(LnvFsWatch *w, int64_t now_ns)
{
    uint32_t i;
    int64_t earliest = INT64_MAX;
    for (i = 0; i < LNV_FS_WATCH_MAX_ROOTS; ++i) {
        if (w->roots[i].in_use && w->roots[i].wake_needed) return 0;
    }
    i = w->fifo_head;
    while (i != LNV_FSW_INVALID_IDX_) {
        const LnvFswPending_ *e = &w->pool[i];
        if (!e->notified) {
            if (w->debounce_ns <= 0 || e->deadline_ns <= now_ns) return 0;
            if (e->deadline_ns < earliest) earliest = e->deadline_ns;
        }
        i = e->next;
    }
    if (earliest == INT64_MAX) return -1; /* infinite OS block when idle */
    return earliest - now_ns;
}

bool lnv_fsw_prepare_wake_locked_(LnvFsWatch *w, int64_t now_ns)
{
    bool should_wake = false;
    uint32_t i;
    if (w->stopping) return false;
    for (i = 0; i < LNV_FS_WATCH_MAX_ROOTS; ++i) {
        if (w->roots[i].in_use && w->roots[i].wake_needed) {
            w->roots[i].wake_needed = false;
            should_wake = true;
        }
    }
    i = w->fifo_head;
    while (i != LNV_FSW_INVALID_IDX_) {
        LnvFswPending_ *e = &w->pool[i];
        if (!e->notified && (w->debounce_ns <= 0 || e->deadline_ns <= now_ns)) {
            e->notified = true;
            should_wake = true;
        }
        i = e->next;
    }
    return should_wake && w->wake_fn != NULL;
}

void lnv_fsw_invoke_wake_(LnvFsWatch *w)
{
    LnvFsWatchWakeFn fn = w->wake_fn;
    void *user = w->wake_user;
    if (fn != NULL) fn(user);
}

uint64_t lnv_fsw_worker_wake_count_for_test_(const LnvFsWatch *w)
{
    if (w == NULL) return 0u;
    return lnv_atomic_load_u64(&w->worker_wake_count, LNV_ORDER_RELAXED);
}

/* ==== Drained string buffer ================================================================= */

static LnvResult lnv_fsw_append_drained_(LnvFsWatch *w, size_t *used,
                                         const char *src, size_t len, size_t *out_off)
{
    size_t need, new_cap;
    char *nb;
    if (lnv_add_overflow_size(*used, len, &need) || lnv_add_overflow_size(need, 1u, &need)) {
        return LNV_ERR_OVERFLOW;
    }
    if (need > w->drained_strings_cap) {
        new_cap = w->drained_strings_cap == 0u ? 1024u : w->drained_strings_cap;
        while (new_cap < need) {
            if (lnv_mul_overflow_size(new_cap, 2u, &new_cap)) {
                new_cap = need;
                break;
            }
        }
        nb = (char *)lnv_alloc(w->alloc, new_cap, 1u);
        if (nb == NULL) return LNV_ERR_OUT_OF_MEMORY;
        if (w->drained_strings != NULL) {
            if (*used > 0u) memcpy(nb, w->drained_strings, *used);
            lnv_free(w->alloc, w->drained_strings, w->drained_strings_cap, 1u);
        }
        w->drained_strings = nb;
        w->drained_strings_cap = new_cap;
    }
    *out_off = *used;
    if (len > 0u) memcpy(w->drained_strings + *used, src, len);
    w->drained_strings[*used + len] = '\0';
    *used = need;
    return LNV_OK;
}

/* ==== Public API ============================================================================ */

LnvResult lnv_fs_watch_create(LnvContext *ctx, const LnvFsWatchDesc *desc,
                              LnvFsWatch **out_watch)
{
    LnvFsWatchDesc d;
    LnvFsWatch *w;
    const LnvAllocator *a;
    LnvResult res;

    if (out_watch != NULL) *out_watch = NULL;
    LNV_VERIFY_ARG(ctx != NULL && out_watch != NULL);
    if (lnv_context_check_thread(ctx) != LNV_OK) return LNV_ERR_WRONG_THREAD;

    if (!lnv_fsw_be_supported_()) return LNV_ERR_UNSUPPORTED;

    d = lnv_fs_watch_desc_default();
    if (desc != NULL) {
        if (desc->size < LNV_SIZE_THROUGH(LnvFsWatchDesc, max_queue_events)) {
            return LNV_ERR_INVALID_ARGUMENT;
        }
        d.debounce_ms = desc->debounce_ms;
        d.max_queue_events = desc->max_queue_events;
        if (LNV_DESC_HAS(desc, LnvFsWatchDesc, wake_fn)) d.wake_fn = desc->wake_fn;
        if (LNV_DESC_HAS(desc, LnvFsWatchDesc, wake_user)) d.wake_user = desc->wake_user;
    }
    if (d.debounce_ms > LNV_FS_WATCH_MAX_DEBOUNCE_MS) return LNV_ERR_INVALID_ARGUMENT;
    if (d.max_queue_events == 0u) d.max_queue_events = LNV_FS_WATCH_MAX_QUEUE_EVENTS;
    if (d.max_queue_events < LNV_FSW_MIN_QUEUE_EVENTS_ ||
        d.max_queue_events > LNV_FSW_MAX_QUEUE_EVENTS_HARD_) {
        return LNV_ERR_INVALID_ARGUMENT;
    }

    a = lnv_context_allocator(ctx);
    w = (LnvFsWatch *)lnv_alloc(a, sizeof(LnvFsWatch), LNV_ALIGNOF(LnvFsWatch));
    if (w == NULL) return LNV_ERR_OUT_OF_MEMORY;
    memset(w, 0, sizeof(LnvFsWatch));

    w->ctx = ctx;
    w->alloc = a;
    w->debounce_ms = d.debounce_ms;
    w->debounce_ns = (int64_t)d.debounce_ms * LNV_NS_PER_MS;
    w->max_queue_events = d.max_queue_events;
    w->wake_fn = d.wake_fn;
    w->wake_user = d.wake_user;
    w->next_id = 1u;
    w->free_head = LNV_FSW_INVALID_IDX_;
    w->fifo_head = LNV_FSW_INVALID_IDX_;
    w->fifo_tail = LNV_FSW_INVALID_IDX_;
    lnv_atomic_store_u64(&w->worker_wake_count, 0u, LNV_ORDER_RELAXED);

    res = lnv_mutex_init(&w->mu);
    if (res != LNV_OK) {
        lnv_free(a, w, sizeof(LnvFsWatch), LNV_ALIGNOF(LnvFsWatch));
        return res;
    }
    w->mu_init = true;

    res = lnv_fsw_be_init_(w);
    if (res != LNV_OK) {
        lnv_mutex_destroy(&w->mu);
        lnv_free(a, w, sizeof(LnvFsWatch), LNV_ALIGNOF(LnvFsWatch));
        return res;
    }

    lnv_context_object_created(ctx);
    *out_watch = w;
    return LNV_OK;
}

void lnv_fs_watch_destroy(LnvFsWatch *watch)
{
    uint32_t i;
    const LnvAllocator *a;
    LnvContext *ctx;
    if (watch == NULL) return;
    a = watch->alloc;
    ctx = watch->ctx;

    lnv_mutex_lock(&watch->mu);
    watch->stopping = true;
    lnv_mutex_unlock(&watch->mu);

    /* Backend joins worker thread and closes all OS handles before returning. */
    lnv_fsw_be_destroy_(watch);

    /* Free all pending events, roots, and scratch buffers. */
    for (i = 0; i < LNV_FS_WATCH_MAX_ROOTS; ++i) {
        if (watch->roots[i].canon_path != NULL) {
            lnv_free(a, watch->roots[i].canon_path, watch->roots[i].canon_path_alloc, 1u);
            watch->roots[i].canon_path = NULL;
            watch->roots[i].canon_path_alloc = 0u;
        }
    }
    if (watch->pool != NULL) {
        uint32_t cur = watch->fifo_head;
        while (cur != LNV_FSW_INVALID_IDX_) {
            uint32_t next = watch->pool[cur].next;
            lnv_fsw_unlink_free_(watch, cur);
            cur = next;
        }
        lnv_free(a, watch->pool, (size_t)watch->pool_cap * sizeof(LnvFswPending_),
                 LNV_ALIGNOF(LnvFswPending_));
        watch->pool = NULL;
    }
    if (watch->buckets != NULL) {
        lnv_free(a, watch->buckets, (size_t)watch->bucket_count * sizeof(uint32_t),
                 LNV_ALIGNOF(uint32_t));
        watch->buckets = NULL;
    }
    if (watch->drained_strings != NULL) {
        lnv_free(a, watch->drained_strings, watch->drained_strings_cap, 1u);
        watch->drained_strings = NULL;
    }
    if (watch->mu_init) {
        lnv_mutex_destroy(&watch->mu);
        watch->mu_init = false;
    }
    lnv_free(a, watch, sizeof(LnvFsWatch), LNV_ALIGNOF(LnvFsWatch));
    lnv_context_object_destroyed(ctx);
}

LnvResult lnv_fs_watch_add(LnvFsWatch *watch, const char *path_utf8,
                           LnvFsWatchFlags flags, LnvFsWatchId *out_id)
{
    size_t path_len = 0u;
    char *canon = NULL;
    size_t canon_alloc = 0u;
    uint32_t i, slot = LNV_FSW_INVALID_IDX_;
    LnvFsWatchId id;
    LnvFswRoot_ *root;
    LnvResult res;

    if (out_id != NULL) *out_id = 0u;
    LNV_VERIFY_ARG(watch != NULL && out_id != NULL);
    if (lnv_context_check_thread(watch->ctx) != LNV_OK) return LNV_ERR_WRONG_THREAD;
    if ((flags & ~LNV_FSW_VALID_FLAGS_) != 0u) return LNV_ERR_INVALID_ARGUMENT;
    if (!lnv_fsw_validate_input_path_(path_utf8, &path_len)) return LNV_ERR_INVALID_ARGUMENT;

    res = lnv_fsw_be_canonicalize_dir_(watch, path_utf8, &canon, &canon_alloc);
    if (res != LNV_OK) return res;

    lnv_mutex_lock(&watch->mu);
    for (i = 0; i < LNV_FS_WATCH_MAX_ROOTS; ++i) {
        if (watch->roots[i].in_use && watch->roots[i].active &&
            watch->roots[i].canon_path != NULL &&
            strcmp(watch->roots[i].canon_path, canon) == 0) {
            lnv_mutex_unlock(&watch->mu);
            lnv_free(watch->alloc, canon, canon_alloc, 1u);
            return LNV_ERR_ALREADY_EXISTS;
        }
        if (slot == LNV_FSW_INVALID_IDX_ && !watch->roots[i].in_use) {
            slot = i;
        }
    }
    if (slot == LNV_FSW_INVALID_IDX_) {
        lnv_mutex_unlock(&watch->mu);
        lnv_free(watch->alloc, canon, canon_alloc, 1u);
        return LNV_ERR_LIMIT_EXCEEDED;
    }

    id = watch->next_id++;
    if (id == 0u) id = watch->next_id++;
    root = &watch->roots[slot];
    memset(root, 0, sizeof(*root));
    root->id = id;
    root->flags = flags;
    root->in_use = true;
    root->active = true;
    root->canon_path = canon;
    root->canon_path_alloc = canon_alloc;
    lnv_mutex_unlock(&watch->mu);

    res = lnv_fsw_be_add_(watch, root);
    if (res != LNV_OK) {
        lnv_mutex_lock(&watch->mu);
        lnv_fsw_discard_root_events_locked_(watch, id);
        if (root->canon_path != NULL) {
            lnv_free(watch->alloc, root->canon_path, root->canon_path_alloc, 1u);
        }
        memset(root, 0, sizeof(*root));
        lnv_mutex_unlock(&watch->mu);
        return res;
    }

    *out_id = id;
    return LNV_OK;
}

void lnv_fs_watch_remove(LnvFsWatch *watch, LnvFsWatchId id)
{
    LnvFswRoot_ *root;
    void *be_root;
    char *canon;
    size_t canon_alloc;
    if (watch == NULL || id == 0u) return;
    if (lnv_context_check_thread(watch->ctx) != LNV_OK) return;

    lnv_mutex_lock(&watch->mu);
    root = lnv_fsw_find_root_locked_(watch, id);
    if (root == NULL) {
        lnv_mutex_unlock(&watch->mu);
        return;
    }
    root->active = false;
    root->overflow_pending = false;
    root->root_gone_pending = false;
    root->root_gone_emitted = true;
    root->wake_needed = false;
    be_root = root->be_root;
    canon = root->canon_path;
    canon_alloc = root->canon_path_alloc;
    lnv_fsw_discard_root_events_locked_(watch, id);
    lnv_mutex_unlock(&watch->mu);

    if (be_root != NULL) {
        lnv_fsw_be_remove_(watch, root);
    }

    lnv_mutex_lock(&watch->mu);
    if (canon != NULL) lnv_free(watch->alloc, canon, canon_alloc, 1u);
    memset(root, 0, sizeof(*root));
    lnv_mutex_unlock(&watch->mu);
}

LnvResult lnv_fs_watch_poll(LnvFsWatch *watch, LnvFsWatchEvent *out_events,
                            uint32_t max_events, uint32_t *out_count,
                            int64_t *out_next_deadline_ns)
{
    int64_t now_ns, next_deadline = INT64_MAX;
    uint32_t count = 0u, i, cur;
    size_t str_used = 0u;
    size_t path_offs_stack[64];
    size_t old_offs_stack[64];
    size_t *path_offs = path_offs_stack;
    size_t *old_offs = old_offs_stack;
    bool heap_offs = false;

    if (out_count != NULL) *out_count = 0u;
    if (out_next_deadline_ns != NULL) *out_next_deadline_ns = INT64_MAX;
    LNV_VERIFY_ARG(watch != NULL && out_count != NULL);
    LNV_VERIFY_ARG(out_events != NULL || max_events == 0u);
    if (lnv_context_check_thread(watch->ctx) != LNV_OK) return LNV_ERR_WRONG_THREAD;

    if (max_events > 64u) {
        path_offs = (size_t *)lnv_alloc_array(watch->alloc, max_events, sizeof(size_t), LNV_ALIGNOF(size_t));
        old_offs = (size_t *)lnv_alloc_array(watch->alloc, max_events, sizeof(size_t), LNV_ALIGNOF(size_t));
        if (path_offs == NULL || old_offs == NULL) {
            if (path_offs != NULL) lnv_free(watch->alloc, path_offs, (size_t)max_events * sizeof(size_t), LNV_ALIGNOF(size_t));
            if (old_offs != NULL) lnv_free(watch->alloc, old_offs, (size_t)max_events * sizeof(size_t), LNV_ALIGNOF(size_t));
            return LNV_ERR_OUT_OF_MEMORY;
        }
        heap_offs = true;
    }

    now_ns = lnv_time_now_ns();
    lnv_mutex_lock(&watch->mu);

    /* 1. High-priority ROOT_GONE and OVERFLOW (zero-alloc, bypass debounce). */
    for (i = 0; i < LNV_FS_WATCH_MAX_ROOTS; ++i) {
        LnvFswRoot_ *r = &watch->roots[i];
        if (!r->in_use) continue;
        if (r->root_gone_pending) {
            if (count < max_events) {
                LnvFsWatchEvent *dst = &out_events[count];
                memset(dst, 0, sizeof(*dst));
                dst->watch_id = r->id;
                dst->kind = LNV_FS_WATCH_ROOT_GONE;
                dst->timestamp_ns = now_ns;
                path_offs[count] = SIZE_MAX;
                old_offs[count] = SIZE_MAX;
                count++;
                r->root_gone_pending = false;
                r->root_gone_emitted = true;
                r->wake_needed = false;
                lnv_fsw_discard_root_events_locked_(watch, r->id);
            } else {
                next_deadline = 0;
            }
        } else if (r->overflow_pending) {
            if (count < max_events) {
                LnvFsWatchEvent *dst = &out_events[count];
                memset(dst, 0, sizeof(*dst));
                dst->watch_id = r->id;
                dst->kind = LNV_FS_WATCH_OVERFLOW;
                dst->timestamp_ns = now_ns;
                path_offs[count] = SIZE_MAX;
                old_offs[count] = SIZE_MAX;
                count++;
                r->overflow_pending = false;
                r->wake_needed = false;
            } else {
                next_deadline = 0;
            }
        }
    }

    /* 2. Ready coalesced normal events. */
    cur = watch->fifo_head;
    while (cur != LNV_FSW_INVALID_IDX_) {
        uint32_t next = watch->pool[cur].next;
        LnvFswPending_ *e = &watch->pool[cur];
        bool ready = (watch->debounce_ns <= 0 || e->deadline_ns <= now_ns);
        if (ready) {
            if (count < max_events) {
                size_t p_off = SIZE_MAX, o_off = SIZE_MAX;
                LnvResult sr;
                sr = lnv_fsw_append_drained_(watch, &str_used, e->path, e->path_len, &p_off);
                if (sr == LNV_OK && e->old_path != NULL && e->old_path_len > 0u) {
                    sr = lnv_fsw_append_drained_(watch, &str_used, e->old_path, e->old_path_len, &o_off);
                }
                if (sr != LNV_OK) {
                    /* OOM while draining: never silently drop; emit zero-alloc OVERFLOW. */
                    LnvFsWatchId oid = e->watch_id;
                    LnvFswRoot_ *oroot = lnv_fsw_find_root_locked_(watch, oid);
                    lnv_fsw_discard_root_events_locked_(watch, oid);
                    if (oroot != NULL) oroot->overflow_pending = false;
                    {
                        LnvFsWatchEvent *dst = &out_events[count];
                        memset(dst, 0, sizeof(*dst));
                        dst->watch_id = oid;
                        dst->kind = LNV_FS_WATCH_OVERFLOW;
                        dst->timestamp_ns = now_ns;
                        path_offs[count] = SIZE_MAX;
                        old_offs[count] = SIZE_MAX;
                        count++;
                    }
                    cur = watch->fifo_head; /* list was modified */
                    continue;
                }
                {
                    LnvFsWatchEvent *dst = &out_events[count];
                    memset(dst, 0, sizeof(*dst));
                    dst->watch_id = e->watch_id;
                    dst->kind = e->kind;
                    dst->is_dir = e->is_dir;
                    dst->timestamp_ns = e->last_ns;
                    path_offs[count] = p_off;
                    old_offs[count] = o_off;
                    count++;
                }
                lnv_fsw_unlink_free_(watch, cur);
            } else {
                next_deadline = 0;
            }
        } else if (e->deadline_ns < next_deadline) {
            next_deadline = e->deadline_ns;
        }
        cur = next;
    }

    /* Resolve string pointers after all reallocs of drained_strings are done. */
    for (i = 0; i < count; ++i) {
        out_events[i].path = (path_offs[i] == SIZE_MAX) ? NULL : (watch->drained_strings + path_offs[i]);
        out_events[i].old_path = (old_offs[i] == SIZE_MAX) ? NULL : (watch->drained_strings + old_offs[i]);
    }

    lnv_mutex_unlock(&watch->mu);

    if (heap_offs) {
        lnv_free(watch->alloc, path_offs, (size_t)max_events * sizeof(size_t), LNV_ALIGNOF(size_t));
        lnv_free(watch->alloc, old_offs, (size_t)max_events * sizeof(size_t), LNV_ALIGNOF(size_t));
    }

    *out_count = count;
    if (out_next_deadline_ns != NULL) *out_next_deadline_ns = next_deadline;
    return LNV_OK;
}
