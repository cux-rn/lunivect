/*
 * Lunivect Platform - common layer for LnvFsWatch (RFC-0035, T5-OPUS-S).
 * SPDX-License-Identifier: MIT
 *
 * Manages argument/thread checks, pre-allocated root slots, the queue that merges events, zero-alloc
 * OVERFLOW / ROOT_GONE delivery, debounce deadlines and unlocked wake dispatch.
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

bool lnv_fsw_path_at_or_below_(const char *path, size_t len, const char *dir, size_t dir_len)
{
    return len >= dir_len && (len == dir_len || path[dir_len] == '/') && memcmp(path, dir, dir_len) == 0;
}

static bool lnv_fsw_path_below_(const char *path, size_t len, const char *dir, size_t dir_len)
{
    return len > dir_len && path[dir_len] == '/' && memcmp(path, dir, dir_len) == 0;
}

static bool lnv_fsw_path_equal_(const char *a, size_t alen, const char *b, size_t blen)
{
    return alen == blen && (alen == 0u || memcmp(a, b, alen) == 0);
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
        w->string_bytes -= *alloc_sz;
        lnv_free(w->alloc, *ptr, *alloc_sz, 1u);
        *ptr = NULL;
    }
    *len = 0u;
    *alloc_sz = 0u;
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
    if (len > 0u) memcpy(buf, src, len);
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

/* ==== Pending pool + hash map ===============================================================
 *
 * The queue is a log: entries stand in the order in which things happened, and poll() only ever takes them from
 * the front. A later event may be merged into an entry only while the entry is `live`:
 *
 *   live      the path still names the same thing; no later entry has touched it or a directory above it.
 *             The entry could stand at the end of the queue just as well, so merging never crosses anything.
 *   retired   (not in the hash map) history that is delivered as it is.
 *
 * Whoever queues a change of structure (REMOVED or RENAMED) first retires, drops or moves the live entries at and
 * below the paths it names. Nothing is ever moved forward, and renames are not merged with each other.
 */

static uint32_t lnv_fsw_next_pow2_(uint32_t v)
{
    uint32_t p = 64u;
    while (p < v && p < (1u << 20)) p <<= 1u;
    return p;
}

static uint32_t lnv_fsw_bucket_(const LnvFsWatch *w, LnvFsWatchId id, const char *path, size_t len)
{
    return (uint32_t)(lnv_fsw_hash_key_(id, path, len) & (uint64_t)(w->bucket_count - 1u));
}

static void lnv_fsw_make_live_(LnvFsWatch *w, uint32_t idx)
{
    LnvFswPending_ *e = &w->pool[idx];
    uint32_t b = lnv_fsw_bucket_(w, e->watch_id, e->path, e->path_len);
    e->hash_next = w->buckets[b];
    w->buckets[b] = idx;
    e->live = true;
}

static void lnv_fsw_retire_(LnvFsWatch *w, uint32_t idx)
{
    LnvFswPending_ *e = &w->pool[idx];
    uint32_t *link;
    if (!e->live) return;
    link = &w->buckets[lnv_fsw_bucket_(w, e->watch_id, e->path, e->path_len)];
    while (*link != LNV_FSW_INVALID_IDX_) {
        if (*link == idx) {
            *link = e->hash_next;
            break;
        }
        link = &w->pool[*link].hash_next;
    }
    e->hash_next = LNV_FSW_INVALID_IDX_;
    e->live = false;
}

static uint32_t lnv_fsw_find_live_(const LnvFsWatch *w, LnvFsWatchId id, const char *path, size_t len)
{
    uint32_t cur;
    if (w->bucket_count == 0u || w->live_count == 0u) return LNV_FSW_INVALID_IDX_;
    cur = w->buckets[lnv_fsw_bucket_(w, id, path, len)];
    while (cur != LNV_FSW_INVALID_IDX_) {
        const LnvFswPending_ *e = &w->pool[cur];
        if (e->watch_id == id && lnv_fsw_path_equal_(e->path, e->path_len, path, len)) return cur;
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

    if (w->pool != NULL) {
        old_bytes = (size_t)w->pool_cap * sizeof(LnvFswPending_);
        memcpy(new_pool, w->pool, old_bytes);
        lnv_free(w->alloc, w->pool, old_bytes, LNV_ALIGNOF(LnvFswPending_));
    }
    if (w->buckets != NULL) {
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
    for (i = w->fifo_head; i != LNV_FSW_INVALID_IDX_; i = w->pool[i].next) {
        if (w->pool[i].live) lnv_fsw_make_live_(w, i);
    }
    return LNV_OK;
}

static void lnv_fsw_unlink_free_(LnvFsWatch *w, uint32_t idx)
{
    LnvFswPending_ *e = &w->pool[idx];
    lnv_fsw_retire_(w, idx);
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
    lnv_fsw_free_str_(w, &e->path, &e->path_len, &e->path_alloc);
    lnv_fsw_free_str_(w, &e->old_path, &e->old_path_len, &e->old_path_alloc);
    e->alive = false;
    e->watch_id = 0u;
    e->kind = 0u;
    e->prev = LNV_FSW_INVALID_IDX_;
    e->next = w->free_head;
    w->free_head = idx;
    w->live_count--;
}

void lnv_fsw_discard_root_events_locked_(LnvFsWatch *w, LnvFsWatchId id)
{
    uint32_t cur = w->fifo_head;
    while (cur != LNV_FSW_INVALID_IDX_) {
        uint32_t next = w->pool[cur].next;
        if (w->pool[cur].watch_id == id) lnv_fsw_unlink_free_(w, cur);
        cur = next;
    }
}

void lnv_fsw_mark_overflow_locked_(LnvFsWatch *w, LnvFsWatchId id)
{
    LnvFswRoot_ *r = lnv_fsw_find_root_locked_(w, id);
    if (r == NULL || !r->active || r->overflow_pending) return;
    lnv_fsw_discard_root_events_locked_(w, id);
    r->overflow_pending = true;
}

void lnv_fsw_mark_root_gone_locked_(LnvFsWatch *w, LnvFsWatchId id)
{
    LnvFswRoot_ *r = lnv_fsw_find_root_locked_(w, id);
    if (r == NULL || r->root_gone_emitted || r->root_gone_pending) return;
    lnv_fsw_discard_root_events_locked_(w, id);
    r->active = false;
    r->overflow_pending = false;
    r->root_gone_pending = true;
}

/* Adds an entry at the end. On failure the events of the root turn into OVERFLOW. */
static void lnv_fsw_append_(LnvFsWatch *w, LnvFsWatchId id, LnvFsWatchKind kind, uint32_t is_dir,
                            const char *path, size_t path_len,
                            const char *old_path, size_t old_path_len, int64_t now_ns)
{
    uint32_t idx;
    char *p_copy = NULL, *old_copy = NULL;
    size_t p_len = 0u, p_alloc = 0u, o_len = 0u, o_alloc = 0u;
    LnvFswPending_ *e;

    if (w->live_count >= w->max_queue_events ||
        lnv_fsw_dup_str_(w, path, path_len, &p_copy, &p_len, &p_alloc) != LNV_OK) {
        lnv_fsw_mark_overflow_locked_(w, id);
        return;
    }
    if ((old_path != NULL && lnv_fsw_dup_str_(w, old_path, old_path_len, &old_copy, &o_len, &o_alloc) != LNV_OK) ||
        (w->free_head == LNV_FSW_INVALID_IDX_ && lnv_fsw_grow_pool_(w) != LNV_OK)) {
        lnv_fsw_free_str_(w, &p_copy, &p_len, &p_alloc);
        lnv_fsw_free_str_(w, &old_copy, &o_len, &o_alloc);
        lnv_fsw_mark_overflow_locked_(w, id);
        return;
    }

    idx = w->free_head;
    e = &w->pool[idx];
    w->free_head = e->next;

    e->alive = true;
    e->live = false;
    e->watch_id = id;
    e->kind = kind;
    e->is_dir = is_dir;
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
        /* poll() stops at the first entry that is not due yet, so deadlines never decrease. */
        if (e->deadline_ns < w->pool[w->fifo_tail].deadline_ns) e->deadline_ns = w->pool[w->fifo_tail].deadline_ns;
        w->pool[w->fifo_tail].next = idx;
    } else {
        w->fifo_head = idx;
    }
    w->fifo_tail = idx;
    w->live_count++;
    lnv_fsw_make_live_(w, idx);
}

/* ==== Reads and renames =====================================================================
 *
 * An application that is told "CREATED a" reads the file now, which is later than the event. If `a` was renamed to
 * `b` in between and something else took its name, the application holds the wrong content for `b` after the
 * RENAMED that is still to come. So the paths handed out by poll() are remembered until it is certain that later
 * events also happened later: the application polls again (its reads are over), and the worker then finds the queue
 * of the system empty. Until then a RENAMED of such a path also carries MODIFIED.
 *
 * After add() and after OVERFLOW the application reads the whole folder, and what it finds may already include
 * renames that have not been reported. Until the same point is reached (`rescanning`) renames are reported as
 * REMOVED + CREATED, which is right whatever the application has seen.
 */

static uint32_t lnv_fsw_find_read_(const LnvFsWatch *w, LnvFsWatchId id, const char *path, size_t len)
{
    const LnvFswReads_ *rd = w->reads;
    uint32_t i, h;
    if (rd == NULL || rd->count == 0u) return LNV_FSW_INVALID_IDX_;
    h = (uint32_t)lnv_fsw_hash_key_(id, path, len);
    for (i = 0; i < rd->count; ++i) {
        const LnvFswRead_ *it = &rd->items[i];
        if (it->hash != h || it->watch_id != id || it->len != len) continue;
        if (memcmp(rd->text + it->off, path, len) == 0) return i;
    }
    return LNV_FSW_INVALID_IDX_;
}

/* Forgets the read of `path`; returns true if there was one. */
static bool lnv_fsw_forget_read_(LnvFsWatch *w, LnvFsWatchId id, const char *path, size_t len)
{
    uint32_t i = lnv_fsw_find_read_(w, id, path, len);
    if (i == LNV_FSW_INVALID_IDX_) return false;
    w->reads->items[i].len = 0u;
    return true;
}

static void lnv_fsw_forget_reads_below_(LnvFsWatch *w, LnvFsWatchId id, const char *dir, size_t dir_len)
{
    LnvFswReads_ *rd = w->reads;
    uint32_t i;
    if (rd == NULL) return;
    for (i = 0; i < rd->count; ++i) {
        LnvFswRead_ *it = &rd->items[i];
        if (it->watch_id == id && lnv_fsw_path_below_(rd->text + it->off, it->len, dir, dir_len)) it->len = 0u;
    }
}

static void lnv_fsw_note_read_(LnvFsWatch *w, LnvFswRoot_ *r, const char *path, size_t len)
{
    LnvFswReads_ *rd = w->reads;
    LnvFswRead_ *it;
    uint32_t i;
    if (!w->has_renames || r == NULL) return;
    i = lnv_fsw_find_read_(w, r->id, path, len);
    if (i != LNV_FSW_INVALID_IDX_) {
        if (i >= rd->covered) return;
        rd->items[i].len = 0u; /* that read is over at the next barrier, the new one is not */
    }
    if (rd == NULL) {
        rd = (LnvFswReads_ *)lnv_alloc(w->alloc, sizeof(LnvFswReads_), LNV_ALIGNOF(LnvFswReads_));
        if (rd != NULL) {
            rd->count = 0u;
            rd->bytes = 0u;
            rd->covered = 0u;
            w->reads = rd;
        }
    }
    if (rd == NULL || rd->count == LNV_FSW_MAX_READS_ || len > LNV_FSW_READS_BYTES_ - rd->bytes) {
        /* Too many to remember one by one. */
        r->rescanning = true;
        r->rescan_over = false;
        return;
    }
    it = &rd->items[rd->count++];
    it->watch_id = r->id;
    it->off = rd->bytes;
    it->len = (uint32_t)len;
    it->hash = (uint32_t)lnv_fsw_hash_key_(r->id, path, len);
    memcpy(rd->text + rd->bytes, path, len);
    rd->bytes += (uint32_t)len;
}

/* Called by poll(): whatever the application was told before is read by now. Returns true if the worker has to
 * confirm that it has caught up. */
static bool lnv_fsw_request_barrier_locked_(LnvFsWatch *w)
{
    bool need = false;
    uint32_t i;
    if (!w->has_renames) return false;
    if (w->reads != NULL && w->reads->count > 0u) {
        w->reads->covered = w->reads->count;
        need = true;
    }
    for (i = 0; i < LNV_FS_WATCH_MAX_ROOTS; ++i) {
        if (w->roots[i].in_use && w->roots[i].active && w->roots[i].rescanning) {
            w->roots[i].rescan_over = true;
            need = true;
        }
    }
    if (need) w->barrier_req++;
    return need;
}

bool lnv_fsw_barrier_wanted_locked_(const LnvFsWatch *w, uint32_t *out_seq)
{
    *out_seq = w->barrier_req;
    return w->barrier_req != w->barrier_done;
}

bool lnv_fsw_barrier_reached_locked_(LnvFsWatch *w, uint32_t seq)
{
    LnvFswReads_ *rd = w->reads;
    uint32_t i, n = 0u, bytes = 0u;
    if (seq != w->barrier_req) return false; /* asked again since; the worker has to look once more */
    w->barrier_done = seq;
    for (i = 0; i < LNV_FS_WATCH_MAX_ROOTS; ++i) {
        if (w->roots[i].rescan_over) {
            w->roots[i].rescan_over = false;
            w->roots[i].rescanning = false;
        }
    }
    if (rd == NULL) return true;
    for (i = rd->covered; i < rd->count; ++i) {
        LnvFswRead_ it = rd->items[i];
        if (it.len == 0u) continue;
        memmove(rd->text + bytes, rd->text + it.off, it.len);
        it.off = bytes;
        bytes += it.len;
        rd->items[n++] = it;
    }
    rd->count = n;
    rd->bytes = bytes;
    rd->covered = 0u;
    return true;
}

/* ==== Merging =============================================================================== */

/* `path` exists: CREATED, MODIFIED and/or ATTR. */
static void lnv_fsw_queue_exists_(LnvFsWatch *w, LnvFsWatchId id, LnvFsWatchKind kind, uint32_t is_dir,
                                  const char *path, size_t len, int64_t now_ns)
{
    const LnvFsWatchKind content = LNV_FS_WATCH_CREATED | LNV_FS_WATCH_MODIFIED;
    uint32_t idx;
    if (is_dir == 1u) {
        kind &= ~LNV_FS_WATCH_MODIFIED;
        (void)lnv_fsw_forget_read_(w, id, path, len); /* told as a file before its type was known */
    }
    if (kind == 0u) return;

    idx = lnv_fsw_find_live_(w, id, path, len);
    if (idx != LNV_FSW_INVALID_IDX_) {
        LnvFswPending_ *e = &w->pool[idx];
        if ((e->kind & LNV_FS_WATCH_REMOVED) != 0u) {
            if ((kind & content) == 0u) return;      /* attributes of something that is gone */
            if (e->is_dir == 0u && is_dir == 0u) {   /* a file took the place of a file */
                e->kind = LNV_FS_WATCH_MODIFIED;
                e->last_ns = now_ns;
                return;
            }
            /* Another object of that name: the application has to drop the old one first. */
        } else if (e->is_dir + is_dir != 1u &&       /* same type, or not known */
                   !((e->kind & LNV_FS_WATCH_RENAMED) != 0u && e->is_dir != is_dir && is_dir == 1u)) {
            if ((e->kind & LNV_FS_WATCH_RENAMED) != 0u) {
                if (is_dir != 1u && e->is_dir != 1u && (kind & content) != 0u) e->kind |= LNV_FS_WATCH_MODIFIED;
                e->kind |= kind & LNV_FS_WATCH_ATTR;
            } else if ((e->kind & LNV_FS_WATCH_CREATED) == 0u) {
                e->kind |= kind;
            }
            if (e->is_dir == LNV_FSW_DIR_UNKNOWN_ && is_dir == 1u) {
                e->is_dir = 1u;
                e->kind &= ~LNV_FS_WATCH_MODIFIED;
            }
            e->last_ns = now_ns;
            return;
        }
        /* Also: what was renamed turns out to be a directory. The application may have it as a file. */
        lnv_fsw_retire_(w, idx);
    }
    lnv_fsw_append_(w, id, kind, is_dir, path, len, NULL, 0u, now_ns);
}

static void lnv_fsw_queue_removed_(LnvFsWatch *w, LnvFsWatchId id, uint32_t is_dir,
                                   const char *path, size_t len, int64_t now_ns)
{
    bool referenced = false;
    uint32_t idx;

    (void)lnv_fsw_forget_read_(w, id, path, len);
    if (is_dir != 0u) {
        uint32_t cur = w->fifo_head;
        lnv_fsw_forget_reads_below_(w, id, path, len);
        while (cur != LNV_FSW_INVALID_IDX_) {
            const LnvFswPending_ *e = &w->pool[cur];
            uint32_t next = e->next;
            if (e->watch_id == id) {
                bool below = lnv_fsw_path_below_(e->path, e->path_len, path, len);
                bool from_below = e->old_path != NULL && lnv_fsw_path_below_(e->old_path, e->old_path_len, path, len);
                if (below && e->live && (e->kind & LNV_FS_WATCH_RENAMED) == 0u) {
                    lnv_fsw_unlink_free_(w, cur);
                } else if (below || from_below) {
                    if (below) lnv_fsw_retire_(w, cur);
                    referenced = true;
                }
            }
            cur = next;
        }
    }

    idx = lnv_fsw_find_live_(w, id, path, len);
    if (idx != LNV_FSW_INVALID_IDX_) {
        LnvFswPending_ *e = &w->pool[idx];
        if ((e->kind & LNV_FS_WATCH_REMOVED) != 0u) {
            if (is_dir == 1u) e->is_dir = 1u;
            return;
        }
        if ((e->kind & LNV_FS_WATCH_RENAMED) != 0u || referenced) {
            lnv_fsw_retire_(w, idx);
        } else if (e->is_dir == 0u && is_dir == 0u) {
            e->kind = LNV_FS_WATCH_REMOVED;
            e->last_ns = now_ns;
            return;
        } else {
            lnv_fsw_unlink_free_(w, idx);
        }
    }
    lnv_fsw_append_(w, id, LNV_FS_WATCH_REMOVED, is_dir, path, len, NULL, 0u, now_ns);
}

/* After the RENAMED of a directory was queued: retires what is live below the old and the new name, and moves the
 * files the application still has to read behind the rename, under their new name. */
static void lnv_fsw_move_contents_(LnvFsWatch *w, LnvFswRoot_ *r, uint32_t last,
                                   const char *path, size_t len, const char *old_path, size_t old_len, int64_t now_ns)
{
    const LnvFsWatchKind read_again = LNV_FS_WATCH_CREATED | LNV_FS_WATCH_MODIFIED | LNV_FS_WATCH_ATTR;
    LnvFsWatchId id = r->id;
    char buf[LNV_FSW_MAX_PATH_BYTES_ + 1u];
    uint32_t cur;
    memcpy(buf, path, len);

    for (cur = w->fifo_head; cur != last; cur = w->pool[cur].next) {
        const LnvFswPending_ *e = &w->pool[cur];
        if (e->watch_id == id && lnv_fsw_path_below_(e->path, e->path_len, path, len)) lnv_fsw_retire_(w, cur);
    }
    /* What it was told before first, then what is still in the queue. */
    if (w->reads != NULL) {
        LnvFswReads_ *rd = w->reads;
        uint32_t i;
        lnv_fsw_forget_reads_below_(w, id, path, len);
        for (i = 0; i < rd->count && !r->overflow_pending; ++i) {
            LnvFswRead_ *it = &rd->items[i];
            const char *p = rd->text + it->off;
            size_t rest;
            if (it->watch_id != id || !lnv_fsw_path_below_(p, it->len, old_path, old_len)) continue;
            rest = it->len - old_len;
            if (len + rest > LNV_FSW_MAX_PATH_BYTES_) {
                lnv_fsw_mark_overflow_locked_(w, id);
                return;
            }
            memcpy(buf + len, p + old_len, rest);
            it->len = 0u;
            lnv_fsw_queue_exists_(w, id, LNV_FS_WATCH_MODIFIED, 0u, buf, len + rest, now_ns);
        }
    }
    cur = w->fifo_head;
    while (cur != last && !r->overflow_pending) {
        const LnvFswPending_ *e = &w->pool[cur];
        uint32_t next = e->next, type = e->is_dir;
        LnvFsWatchKind kind = type == 1u ? 0u : (e->kind & read_again);
        size_t total = 0u;
        if (e->live && e->watch_id == id && lnv_fsw_path_below_(e->path, e->path_len, old_path, old_len)) {
            total = len + (e->path_len - old_len);
            if (total > LNV_FSW_MAX_PATH_BYTES_) {
                lnv_fsw_mark_overflow_locked_(w, id);
                return;
            }
            memcpy(buf + len, e->path + old_len, total - len);
            if (kind == 0u || (e->kind & LNV_FS_WATCH_RENAMED) != 0u) {
                lnv_fsw_retire_(w, cur);
            } else {
                lnv_fsw_unlink_free_(w, cur);
            }
            if (kind != 0u) lnv_fsw_queue_exists_(w, id, kind, type, buf, total, now_ns);
        }
        cur = next;
    }
}

static void lnv_fsw_queue_renamed_(LnvFsWatch *w, LnvFswRoot_ *r, uint32_t is_dir,
                                   const char *path, size_t len, const char *old_path, size_t old_len, int64_t now_ns)
{
    const LnvFsWatchKind content = LNV_FS_WATCH_CREATED | LNV_FS_WATCH_MODIFIED;
    LnvFsWatchId id = r->id;
    LnvFsWatchKind carry = 0u;
    uint32_t src = lnv_fsw_find_live_(w, id, old_path, old_len);
    uint32_t dst;
    bool read_before;

    read_before = lnv_fsw_forget_read_(w, id, old_path, old_len);
    read_before = lnv_fsw_forget_read_(w, id, path, len) || read_before;
    if (read_before) carry |= LNV_FS_WATCH_MODIFIED;

    if (src != LNV_FSW_INVALID_IDX_) {
        LnvFswPending_ *e = &w->pool[src];
        if (is_dir == LNV_FSW_DIR_UNKNOWN_ && e->is_dir == 1u) is_dir = 1u;
        if (is_dir == 0u && e->is_dir == 0u && (e->kind & LNV_FS_WATCH_CREATED) != 0u) {
            /* A new file under a temporary name (safe save, finished download): only the final name is news.
             * MODIFIED, because the target may have been there before. */
            e->kind = LNV_FS_WATCH_REMOVED;
            e->last_ns = now_ns;
            lnv_fsw_queue_exists_(w, id, LNV_FS_WATCH_MODIFIED, 0u, path, len, now_ns);
            return;
        }
        if ((e->kind & LNV_FS_WATCH_REMOVED) != 0u) {
            carry |= LNV_FS_WATCH_MODIFIED;          /* unknown to the application */
            lnv_fsw_retire_(w, src);
        } else {
            carry |= e->kind & LNV_FS_WATCH_ATTR;
            if ((e->kind & content) != 0u) carry |= LNV_FS_WATCH_MODIFIED;
            /* A directory has to be known under its old name before anything below it can move with it. */
            if ((e->kind & LNV_FS_WATCH_RENAMED) != 0u || e->is_dir != 0u) {
                lnv_fsw_retire_(w, src);
            } else {
                lnv_fsw_unlink_free_(w, src);
            }
        }
    }

    dst = lnv_fsw_find_live_(w, id, path, len);
    if (dst != LNV_FSW_INVALID_IDX_) {
        const LnvFswPending_ *e = &w->pool[dst];
        if ((e->kind & LNV_FS_WATCH_RENAMED) != 0u || e->is_dir != 0u) {
            lnv_fsw_retire_(w, dst);
        } else {
            /* Replaced by the rename. If it was to be read, the application may not know `old_path`. */
            if ((e->kind & content) != 0u) carry |= LNV_FS_WATCH_MODIFIED;
            lnv_fsw_unlink_free_(w, dst);
        }
    }

    if (is_dir == 1u) carry &= ~LNV_FS_WATCH_MODIFIED;
    lnv_fsw_append_(w, id, LNV_FS_WATCH_RENAMED | carry, is_dir, path, len, old_path, old_len, now_ns);
    if (is_dir != 0u && !r->overflow_pending) {
        lnv_fsw_move_contents_(w, r, w->fifo_tail, path, len, old_path, old_len, now_ns);
    }
}

bool lnv_fsw_push_event_locked_(LnvFsWatch *w,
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
    bool ignore_hidden, old_hidden = false, new_hidden, unsure, queue;

    if (r == NULL || !r->active) return false;
    queue = !r->overflow_pending;
    if (path == NULL || path_len == 0u || path_len > LNV_FSW_MAX_PATH_BYTES_) {
        lnv_fsw_mark_overflow_locked_(w, id);
        return false;
    }

    ignore_hidden = (r->flags & LNV_FS_WATCH_IGNORE_HIDDEN) != 0u;
    new_hidden = ignore_hidden && (is_hidden || lnv_fsw_path_has_dot_segment_(path, path_len));

    if ((kind & LNV_FS_WATCH_RENAMED) != 0u && old_path != NULL && old_path_len > 0u) {
        if (lnv_fsw_path_equal_(old_path, old_path_len, path, path_len)) return false;
        old_hidden = ignore_hidden && lnv_fsw_path_has_dot_segment_(old_path, old_path_len);
        unsure = (kind & LNV_FSW_UNSURE_) != 0u || r->rescanning;
        if (new_hidden || old_hidden || unsure) {
            if (!old_hidden && queue) lnv_fsw_queue_removed_(w, id, is_dir, old_path, old_path_len, now_ns);
            if (new_hidden) return false;
            if (!r->overflow_pending) {
                lnv_fsw_queue_exists_(w, id, is_dir == 1u ? LNV_FS_WATCH_CREATED : LNV_FS_WATCH_MODIFIED,
                                      is_dir, path, path_len, now_ns);
            }
            return is_dir != 0u;
        }
        if (queue) lnv_fsw_queue_renamed_(w, r, is_dir, path, path_len, old_path, old_path_len, now_ns);
        return false;
    }

    if (new_hidden) return false;
    if ((kind & LNV_FS_WATCH_REMOVED) != 0u) {
        if (queue) lnv_fsw_queue_removed_(w, id, is_dir, path, path_len, now_ns);
        return false;
    }
    if (queue) {
        lnv_fsw_queue_exists_(w, id, kind & (LNV_FS_WATCH_CREATED | LNV_FS_WATCH_MODIFIED | LNV_FS_WATCH_ATTR),
                              is_dir, path, path_len, now_ns);
    }
    return is_dir != 0u && (kind & LNV_FS_WATCH_CREATED) != 0u;
}

/* ==== Worker wait & wake helpers ============================================================ */

static bool lnv_fsw_flag_pending_(const LnvFsWatch *w)
{
    uint32_t i;
    for (i = 0; i < LNV_FS_WATCH_MAX_ROOTS; ++i) {
        if (w->roots[i].in_use && (w->roots[i].overflow_pending || w->roots[i].root_gone_pending)) return true;
    }
    return false;
}

int64_t lnv_fsw_next_worker_wait_ns_locked_(LnvFsWatch *w, int64_t now_ns)
{
    int64_t left;
    if (w->wake_fn == NULL || w->wake_sent) return -1; /* poll() kicks the worker if something is left */
    if (lnv_fsw_flag_pending_(w)) return 0;
    if (w->fifo_head == LNV_FSW_INVALID_IDX_) return -1;
    left = w->pool[w->fifo_head].deadline_ns - now_ns;
    return left > 0 ? left : 0;
}

bool lnv_fsw_prepare_wake_locked_(LnvFsWatch *w, int64_t now_ns)
{
    if (w->stopping || lnv_fsw_next_worker_wait_ns_locked_(w, now_ns) != 0) return false;
    w->wake_sent = true;
    return true;
}

void lnv_fsw_invoke_wake_(LnvFsWatch *w)
{
    LnvFsWatchWakeFn fn = w->wake_fn;
    void *user = w->wake_user;
    if (fn != NULL) fn(user);
}

void lnv_fsw_note_bad_name_(LnvFsWatch *w)
{
    if (lnv_atomic_load_u32(&w->bad_name, LNV_ORDER_RELAXED) == 0u) {
        lnv_atomic_store_u32(&w->bad_name, 1u, LNV_ORDER_RELAXED);
    }
}

/* Worker thread only, so the state needs no exchange. */
void lnv_fsw_log_pending_(LnvFsWatch *w)
{
    if (lnv_atomic_load_u32(&w->bad_name, LNV_ORDER_RELAXED) != 1u) return;
    lnv_atomic_store_u32(&w->bad_name, 2u, LNV_ORDER_RELAXED);
    LNV_LOG_WARNF(w->ctx, "fs_watch", "a watched folder contains a name that is not valid Unicode or is too long; "
                                      "such entries are not reported (logged once per watcher)");
}

uint64_t lnv_fsw_worker_wake_count_for_test_(const LnvFsWatch *w)
{
    if (w == NULL) return 0u;
    return lnv_atomic_load_u64(&w->worker_wake_count, LNV_ORDER_RELAXED);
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
    if (watch->reads != NULL) {
        lnv_free(a, watch->reads, sizeof(LnvFswReads_), LNV_ALIGNOF(LnvFswReads_));
        watch->reads = NULL;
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
    root->rescanning = true; /* the application reads the folder after this call */
    root->open_path = path_utf8;
    lnv_mutex_unlock(&watch->mu);

    res = lnv_fsw_be_add_(watch, root);
    root->open_path = NULL;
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

/* Room for the strings of one poll. The ones of the poll before are no longer valid at this point. */
static bool lnv_fsw_reserve_drained_(LnvFsWatch *w, size_t need)
{
    size_t cap = w->drained_strings_cap == 0u ? 1024u : w->drained_strings_cap;
    char *nb;
    if (need <= w->drained_strings_cap) return true;
    while (cap < need) {
        if (lnv_mul_overflow_size(cap, 2u, &cap)) cap = need;
    }
    nb = (char *)lnv_alloc(w->alloc, cap, 1u);
    if (nb == NULL) return false;
    if (w->drained_strings != NULL) lnv_free(w->alloc, w->drained_strings, w->drained_strings_cap, 1u);
    w->drained_strings = nb;
    w->drained_strings_cap = cap;
    return true;
}

static const char *lnv_fsw_drain_str_(LnvFsWatch *w, size_t *used, const char *src, size_t len)
{
    char *dst = w->drained_strings + *used;
    memcpy(dst, src, len + 1u);
    *used += len + 1u;
    return dst;
}

LnvResult lnv_fsw_poll_at_(LnvFsWatch *watch, LnvFsWatchEvent *out_events, uint32_t max_events, uint32_t *out_count,
                           int64_t *out_next_deadline_ns, int64_t now_ns)
{
    uint32_t count = 0u, flagged = 0u, i, cur;
    size_t used = 0u;
    int64_t next_deadline = INT64_MAX;
    bool kick = false;

    if (out_count != NULL) *out_count = 0u;
    if (out_next_deadline_ns != NULL) *out_next_deadline_ns = INT64_MAX;
    LNV_VERIFY_ARG(watch != NULL && out_count != NULL);
    LNV_VERIFY_ARG(out_events != NULL || max_events == 0u);
    if (lnv_context_check_thread(watch->ctx) != LNV_OK) return LNV_ERR_WRONG_THREAD;

    lnv_mutex_lock(&watch->mu);
    if (max_events > 0u) {
        watch->wake_sent = false;
        kick = lnv_fsw_request_barrier_locked_(watch);
    }

    /* 1. Reserve the strings of everything that will be handed out. Without memory the events turn into OVERFLOW. */
    for (;;) {
        size_t need = 0u;
        uint32_t n = 0u;
        for (i = 0; i < LNV_FS_WATCH_MAX_ROOTS; ++i) {
            const LnvFswRoot_ *r = &watch->roots[i];
            if (r->in_use && (r->root_gone_pending || r->overflow_pending)) n++;
        }
        flagged = n;
        for (cur = watch->fifo_head; cur != LNV_FSW_INVALID_IDX_ && n < max_events; cur = watch->pool[cur].next) {
            const LnvFswPending_ *e = &watch->pool[cur];
            if (e->deadline_ns > now_ns) break;
            need += e->path_len + 1u + (e->old_path != NULL ? e->old_path_len + 1u : 0u); /* below the 4 MiB pool */
            n++;
        }
        if (lnv_fsw_reserve_drained_(watch, need)) break;
        {
            LnvFsWatchId id = watch->pool[watch->fifo_head].watch_id;
            lnv_fsw_mark_overflow_locked_(watch, id);
            lnv_fsw_discard_root_events_locked_(watch, id);
        }
    }

    /* 2. ROOT_GONE and OVERFLOW (no allocation, no debounce). */
    for (i = 0; i < LNV_FS_WATCH_MAX_ROOTS && count < max_events; ++i) {
        LnvFswRoot_ *r = &watch->roots[i];
        LnvFsWatchEvent *dst = &out_events[count];
        if (!r->in_use || !(r->root_gone_pending || r->overflow_pending)) continue;
        memset(dst, 0, sizeof(*dst));
        dst->watch_id = r->id;
        dst->timestamp_ns = now_ns;
        if (r->root_gone_pending) {
            dst->kind = LNV_FS_WATCH_ROOT_GONE;
            r->root_gone_pending = false;
            r->root_gone_emitted = true;
        } else {
            dst->kind = LNV_FS_WATCH_OVERFLOW;
            r->overflow_pending = false;
            r->rescanning = true; /* the application reads the folder now */
            r->rescan_over = false;
            kick = true; /* wake worker so retries preserved across OVERFLOW resume (KI-391) */
        }
        count++;
        flagged--;
    }

    /* 3. Merged events that are due, from the front only. */
    cur = watch->fifo_head;
    while (cur != LNV_FSW_INVALID_IDX_ && count < max_events) {
        const LnvFswPending_ *e = &watch->pool[cur];
        uint32_t next = e->next;
        LnvFsWatchEvent *dst = &out_events[count];
        if (e->deadline_ns > now_ns) break;
        memset(dst, 0, sizeof(*dst));
        dst->watch_id = e->watch_id;
        dst->kind = e->kind;
        dst->is_dir = e->is_dir == 1u ? 1u : 0u;
        dst->timestamp_ns = e->last_ns;
        dst->path = lnv_fsw_drain_str_(watch, &used, e->path, e->path_len);
        if (e->old_path != NULL) dst->old_path = lnv_fsw_drain_str_(watch, &used, e->old_path, e->old_path_len);
        /* A retired entry was followed by a change of its path, which carries MODIFIED already. */
        if (e->live && e->is_dir != 1u &&
            (e->kind & (LNV_FS_WATCH_CREATED | LNV_FS_WATCH_MODIFIED | LNV_FS_WATCH_ATTR)) != 0u) {
            lnv_fsw_note_read_(watch, lnv_fsw_find_root_locked_(watch, e->watch_id), e->path, e->path_len);
        }
        lnv_fsw_unlink_free_(watch, cur);
        count++;
        cur = next;
    }

    if (flagged > 0u) {
        next_deadline = 0;
    } else if (watch->fifo_head != LNV_FSW_INVALID_IDX_) {
        next_deadline = watch->pool[watch->fifo_head].deadline_ns;
        if (next_deadline <= now_ns) next_deadline = 0;
    }
    /* The worker went to sleep after its one wake: it has to look at what is left. */
    if (max_events > 0u && next_deadline != INT64_MAX && watch->wake_fn != NULL) kick = true;
    lnv_mutex_unlock(&watch->mu);

    if (kick) lnv_fsw_be_kick_(watch);
    *out_count = count;
    if (out_next_deadline_ns != NULL) *out_next_deadline_ns = next_deadline;
    return LNV_OK;
}

LnvResult lnv_fs_watch_poll(LnvFsWatch *watch, LnvFsWatchEvent *out_events,
                            uint32_t max_events, uint32_t *out_count,
                            int64_t *out_next_deadline_ns)
{
    return lnv_fsw_poll_at_(watch, out_events, max_events, out_count, out_next_deadline_ns, lnv_time_now_ns());
}
