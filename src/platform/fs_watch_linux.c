/*
 * Lunivect Platform - Linux inotify directory watcher backend (RFC-0035, T5-OPUS-S).
 * SPDX-License-Identifier: MIT
 *
 * Uses a single inotify fd, a single eventfd for wake/stop, and a single lazily-started
 * worker thread per LnvFsWatch. When idle, poll() blocks indefinitely (-1).
 * Never follows symlinks (IN_DONT_FOLLOW + lstat). Rescans newly created subdirectories
 * and updates descendant watch paths on subdirectory renames.
 */
#if !defined(_WIN32) && !defined(__APPLE__) && !defined(_XOPEN_SOURCE)
#  define _XOPEN_SOURCE 700
#endif
#include "fs_watch_internal.h"

#if defined(LNV_PLATFORM_LINUX)

#include "lunivect/core/memory.h"
#include "lunivect/core/text.h"
#include "lunivect/core/time.h"

#include <dirent.h>
#include <errno.h>
#include <limits.h>
#ifndef PATH_MAX
#  define PATH_MAX 4096
#endif
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/eventfd.h>
#include <sys/inotify.h>
#include <sys/stat.h>
#include <unistd.h>

#define LNV_FSW_LIN_MASK_            (IN_CREATE | IN_DELETE | IN_MODIFY | IN_CLOSE_WRITE | \
                                      IN_ATTRIB | IN_MOVED_FROM | IN_MOVED_TO | \
                                      IN_DELETE_SELF | IN_MOVE_SELF | \
                                      IN_DONT_FOLLOW | IN_EXCL_UNLINK)
#define LNV_FSW_LIN_BUF_BYTES_       (64u * 1024u)
#define LNV_FSW_LIN_MAX_COOKIES_     256u
#define LNV_FSW_LIN_COOKIE_WAIT_NS_  (200ll * LNV_NS_PER_MS)
#define LNV_FSW_LIN_MAX_DEPTH_       64u

typedef struct LnvFswLinWd_ {
    int wd;
    LnvFsWatchId root_id;
    bool is_root;
    char *rel_path;       /* "" for root watch; relative '/' path for subdirs */
    size_t rel_len;
    size_t rel_alloc;
    struct LnvFswLinWd_ *next;
} LnvFswLinWd_;

typedef struct LnvFswLinCookie_ {
    bool in_use;
    uint32_t cookie;
    LnvFsWatchId root_id;
    uint32_t is_dir;
    bool is_hidden;
    int64_t ts_ns;
    char rel_path[LNV_FSW_MAX_PATH_BYTES_ + 1u];
    size_t rel_len;
} LnvFswLinCookie_;

typedef struct LnvFswLinState_ {
    int inotify_fd;
    int wake_efd;
    LnvThread *thread;
    bool thread_started;
    bool worker_exiting;
    uint8_t *buf;
    size_t buf_alloc;

    /* Open-bucket hash table keyed by watch descriptor `wd` (protected by w->mu). */
    LnvFswLinWd_ **wd_buckets;
    uint32_t wd_bucket_count;
    uint32_t wd_count;

    /* Bounded table of pending IN_MOVED_FROM cookies (protected by w->mu). */
    LnvFswLinCookie_ cookies[LNV_FSW_LIN_MAX_COOKIES_];
} LnvFswLinState_;

/* ==== Error mapping & wake ================================================================== */

static LnvResult lnv_fsw_lin_map_errno_(int e)
{
    switch (e) {
    case ENOENT:
    case ENOTDIR:
        return LNV_ERR_NOT_FOUND;
    case EACCES:
    case EPERM:
        return LNV_ERR_ACCESS_DENIED;
    case ENOSPC:
    case EMFILE:
    case ENFILE:
        return LNV_ERR_LIMIT_EXCEEDED;
    case ENOMEM:
        return LNV_ERR_OUT_OF_MEMORY;
    case EINVAL:
    case ENAMETOOLONG:
        return LNV_ERR_INVALID_ARGUMENT;
    default:
        return LNV_ERR_IO;
    }
}

static void lnv_fsw_lin_signal_efd_(int efd)
{
    uint64_t one = 1u;
    ssize_t n;
    if (efd < 0) return;
    do {
        n = write(efd, &one, sizeof(one));
    } while (n < 0 && errno == EINTR);
    LNV_UNUSED(n);
}

static void lnv_fsw_lin_drain_efd_(int efd)
{
    uint64_t val = 0u;
    ssize_t n;
    do {
        n = read(efd, &val, sizeof(val));
    } while (n > 0 || (n < 0 && errno == EINTR));
    LNV_UNUSED(n);
}

/* ==== Path helpers ========================================================================== */

static bool lnv_fsw_lin_join_(char *out, size_t cap, const char *a, size_t alen,
                              const char *b, size_t blen, size_t *out_len)
{
    bool add_sep = (alen > 0u && a[alen - 1u] != '/');
    size_t total = alen + (add_sep ? 1u : 0u) + blen;
    if (total > LNV_FSW_MAX_PATH_BYTES_ || total + 1u > cap) return false;
    if (alen > 0u) memcpy(out, a, alen);
    if (add_sep) out[alen++] = '/';
    if (blen > 0u) memcpy(out + alen, b, blen);
    out[alen + blen] = '\0';
    *out_len = alen + blen;
    return true;
}

/* ==== WD hash table (caller holds w->mu) ==================================================== */

static uint32_t lnv_fsw_lin_wd_hash_(const LnvFswLinState_ *st, int wd)
{
    return (uint32_t)(lnv_hash_u64((uint64_t)(uint32_t)wd) & (uint64_t)(st->wd_bucket_count - 1u));
}

static LnvFswLinWd_ *lnv_fsw_lin_wd_find_locked_(const LnvFswLinState_ *st, int wd)
{
    LnvFswLinWd_ *cur;
    if (st->wd_bucket_count == 0u) return NULL;
    cur = st->wd_buckets[lnv_fsw_lin_wd_hash_(st, wd)];
    while (cur != NULL) {
        if (cur->wd == wd) return cur;
        cur = cur->next;
    }
    return NULL;
}

static void lnv_fsw_lin_wd_free_node_(const LnvAllocator *a, LnvFswLinWd_ *n)
{
    if (n->rel_path != NULL) lnv_free(a, n->rel_path, n->rel_alloc, 1u);
    lnv_free(a, n, sizeof(LnvFswLinWd_), LNV_ALIGNOF(LnvFswLinWd_));
}

static LnvResult lnv_fsw_lin_wd_rehash_locked_(LnvFsWatch *w, LnvFswLinState_ *st, uint32_t new_bkt_cnt)
{
    size_t new_bytes;
    LnvFswLinWd_ **nb;
    uint32_t i;
    if (lnv_mul_overflow_size(new_bkt_cnt, sizeof(LnvFswLinWd_ *), &new_bytes)) return LNV_ERR_OVERFLOW;
    nb = (LnvFswLinWd_ **)lnv_alloc(w->alloc, new_bytes, LNV_ALIGNOF(LnvFswLinWd_ *));
    if (nb == NULL) return LNV_ERR_OUT_OF_MEMORY;
    memset(nb, 0, new_bytes);

    if (st->wd_buckets != NULL) {
        for (i = 0; i < st->wd_bucket_count; ++i) {
            LnvFswLinWd_ *cur = st->wd_buckets[i];
            while (cur != NULL) {
                LnvFswLinWd_ *next = cur->next;
                uint32_t b = (uint32_t)(lnv_hash_u64((uint64_t)(uint32_t)cur->wd) & (uint64_t)(new_bkt_cnt - 1u));
                cur->next = nb[b];
                nb[b] = cur;
                cur = next;
            }
        }
        lnv_free(w->alloc, st->wd_buckets,
                 (size_t)st->wd_bucket_count * sizeof(LnvFswLinWd_ *),
                 LNV_ALIGNOF(LnvFswLinWd_ *));
    }
    st->wd_buckets = nb;
    st->wd_bucket_count = new_bkt_cnt;
    return LNV_OK;
}

static LnvResult lnv_fsw_lin_wd_insert_locked_(LnvFsWatch *w, LnvFswLinState_ *st,
                                               int wd, LnvFsWatchId root_id, bool is_root,
                                               const char *rel_path, size_t rel_len)
{
    LnvFswLinWd_ *existing = lnv_fsw_lin_wd_find_locked_(st, wd);
    char *copy = NULL;
    size_t copy_alloc = 0u;
    LnvFswLinWd_ *node;
    uint32_t b;

    if (rel_len > 0u) {
        if (lnv_add_overflow_size(rel_len, 1u, &copy_alloc)) return LNV_ERR_OVERFLOW;
        copy = (char *)lnv_alloc(w->alloc, copy_alloc, 1u);
        if (copy == NULL) return LNV_ERR_OUT_OF_MEMORY;
        memcpy(copy, rel_path, rel_len);
        copy[rel_len] = '\0';
    }

    if (existing != NULL) {
        if (existing->rel_path != NULL) lnv_free(w->alloc, existing->rel_path, existing->rel_alloc, 1u);
        existing->rel_path = copy;
        existing->rel_len = rel_len;
        existing->rel_alloc = copy_alloc;
        existing->root_id = root_id;
        existing->is_root = is_root;
        return LNV_OK;
    }

    if (st->wd_bucket_count == 0u || st->wd_count + 1u > st->wd_bucket_count) {
        uint32_t nb = st->wd_bucket_count == 0u ? 64u : st->wd_bucket_count * 2u;
        LnvResult rr = lnv_fsw_lin_wd_rehash_locked_(w, st, nb);
        if (rr != LNV_OK) {
            if (copy != NULL) lnv_free(w->alloc, copy, copy_alloc, 1u);
            return rr;
        }
    }

    node = (LnvFswLinWd_ *)lnv_alloc(w->alloc, sizeof(LnvFswLinWd_), LNV_ALIGNOF(LnvFswLinWd_));
    if (node == NULL) {
        if (copy != NULL) lnv_free(w->alloc, copy, copy_alloc, 1u);
        return LNV_ERR_OUT_OF_MEMORY;
    }
    node->wd = wd;
    node->root_id = root_id;
    node->is_root = is_root;
    node->rel_path = copy;
    node->rel_len = rel_len;
    node->rel_alloc = copy_alloc;

    b = lnv_fsw_lin_wd_hash_(st, wd);
    node->next = st->wd_buckets[b];
    st->wd_buckets[b] = node;
    st->wd_count++;
    return LNV_OK;
}

static void lnv_fsw_lin_wd_erase_locked_(LnvFsWatch *w, LnvFswLinState_ *st, int wd)
{
    uint32_t b;
    LnvFswLinWd_ **pp;
    if (st->wd_bucket_count == 0u) return;
    b = lnv_fsw_lin_wd_hash_(st, wd);
    pp = &st->wd_buckets[b];
    while (*pp != NULL) {
        if ((*pp)->wd == wd) {
            LnvFswLinWd_ *victim = *pp;
            *pp = victim->next;
            lnv_fsw_lin_wd_free_node_(w->alloc, victim);
            if (st->wd_count > 0u) st->wd_count--;
            return;
        }
        pp = &(*pp)->next;
    }
}

static void lnv_fsw_lin_remove_root_wds_locked_(LnvFsWatch *w, LnvFswLinState_ *st,
                                                LnvFsWatchId root_id, bool call_rm_watch)
{
    uint32_t i;
    if (st->wd_buckets == NULL) return;
    for (i = 0; i < st->wd_bucket_count; ++i) {
        LnvFswLinWd_ **pp = &st->wd_buckets[i];
        while (*pp != NULL) {
            if ((*pp)->root_id == root_id) {
                LnvFswLinWd_ *victim = *pp;
                *pp = victim->next;
                if (call_rm_watch && st->inotify_fd >= 0) {
                    (void)inotify_rm_watch(st->inotify_fd, victim->wd);
                }
                lnv_fsw_lin_wd_free_node_(w->alloc, victim);
                if (st->wd_count > 0u) st->wd_count--;
            } else {
                pp = &(*pp)->next;
            }
        }
    }
}

static void lnv_fsw_lin_remove_prefix_wds_locked_(LnvFsWatch *w, LnvFswLinState_ *st,
                                                  LnvFsWatchId root_id,
                                                  const char *prefix, size_t plen)
{
    uint32_t i;
    if (st->wd_buckets == NULL || plen == 0u) return;
    for (i = 0; i < st->wd_bucket_count; ++i) {
        LnvFswLinWd_ **pp = &st->wd_buckets[i];
        while (*pp != NULL) {
            LnvFswLinWd_ *cur = *pp;
            bool match = (cur->root_id == root_id && !cur->is_root && cur->rel_path != NULL &&
                          cur->rel_len >= plen && memcmp(cur->rel_path, prefix, plen) == 0 &&
                          (cur->rel_len == plen || cur->rel_path[plen] == '/'));
            if (match) {
                *pp = cur->next;
                if (st->inotify_fd >= 0) (void)inotify_rm_watch(st->inotify_fd, cur->wd);
                lnv_fsw_lin_wd_free_node_(w->alloc, cur);
                if (st->wd_count > 0u) st->wd_count--;
            } else {
                pp = &(*pp)->next;
            }
        }
    }
}

static bool lnv_fsw_lin_rename_prefix_wds_locked_(LnvFsWatch *w, LnvFswLinState_ *st,
                                                  LnvFsWatchId root_id,
                                                  const char *old_pref, size_t old_len,
                                                  const char *new_pref, size_t new_len)
{
    uint32_t i;
    if (st->wd_buckets == NULL || old_len == 0u) return true;
    for (i = 0; i < st->wd_bucket_count; ++i) {
        LnvFswLinWd_ *cur = st->wd_buckets[i];
        while (cur != NULL) {
            bool match = (cur->root_id == root_id && !cur->is_root && cur->rel_path != NULL &&
                          cur->rel_len >= old_len && memcmp(cur->rel_path, old_pref, old_len) == 0 &&
                          (cur->rel_len == old_len || cur->rel_path[old_len] == '/'));
            if (match) {
                size_t suffix_len = cur->rel_len - old_len;
                size_t total, alloc_sz;
                char *np;
                if (lnv_add_overflow_size(new_len, suffix_len, &total) || total > LNV_FSW_MAX_PATH_BYTES_ ||
                    lnv_add_overflow_size(total, 1u, &alloc_sz)) {
                    return false;
                }
                np = (char *)lnv_alloc(w->alloc, alloc_sz, 1u);
                if (np == NULL) return false;
                memcpy(np, new_pref, new_len);
                if (suffix_len > 0u) memcpy(np + new_len, cur->rel_path + old_len, suffix_len);
                np[total] = '\0';
                lnv_free(w->alloc, cur->rel_path, cur->rel_alloc, 1u);
                cur->rel_path = np;
                cur->rel_len = total;
                cur->rel_alloc = alloc_sz;
            }
            cur = cur->next;
        }
    }
    /* Also rewrite any pending IN_MOVED_FROM cookies under old_pref/ so a subsequent
     * IN_MOVED_TO match or cookie expiry references the directory's new path. */
    for (i = 0; i < LNV_FSW_LIN_MAX_COOKIES_; ++i) {
        LnvFswLinCookie_ *c = &st->cookies[i];
        if (c->in_use && c->root_id == root_id &&
            c->rel_len > old_len && c->rel_path[old_len] == '/' &&
            memcmp(c->rel_path, old_pref, old_len) == 0) {
            size_t suffix_len = c->rel_len - old_len;
            size_t total;
            char nb[LNV_FSW_MAX_PATH_BYTES_ + 1u];
            if (lnv_add_overflow_size(new_len, suffix_len, &total) || total > LNV_FSW_MAX_PATH_BYTES_) {
                return false;
            }
            memcpy(nb, new_pref, new_len);
            memcpy(nb + new_len, c->rel_path + old_len, suffix_len);
            nb[total] = '\0';
            memcpy(c->rel_path, nb, total + 1u);
            c->rel_len = total;
        }
    }
    return true;
}

/* ==== Recursive directory watch & rescan (caller holds w->mu) =============================== */

static LnvResult lnv_fsw_lin_add_subtree_locked_(LnvFsWatch *w, LnvFswLinState_ *st,
                                                 LnvFsWatchId root_id, LnvFsWatchFlags flags,
                                                 const char *abs_root, size_t abs_root_len,
                                                 const char *rel_dir, size_t rel_len,
                                                 uint32_t depth, bool emit_created,
                                                 int64_t now_ns)
{
    char full[LNV_FSW_MAX_PATH_BYTES_ + 1u];
    size_t full_len = 0u;
    DIR *dir;
    struct dirent *ent;
    int wd;
    LnvResult res;

    if (depth > LNV_FSW_LIN_MAX_DEPTH_) return LNV_ERR_LIMIT_EXCEEDED;
    if (!lnv_fsw_lin_join_(full, sizeof(full), abs_root, abs_root_len, rel_dir, rel_len, &full_len)) {
        return LNV_ERR_LIMIT_EXCEEDED;
    }

    wd = inotify_add_watch(st->inotify_fd, full, LNV_FSW_LIN_MASK_);
    if (wd < 0) {
        int e = errno;
        if (depth > 0u && (e == ENOENT || e == ENOTDIR)) return LNV_OK;
        return lnv_fsw_lin_map_errno_(e);
    }

    res = lnv_fsw_lin_wd_insert_locked_(w, st, wd, root_id, depth == 0u, rel_dir, rel_len);
    if (res != LNV_OK) {
        if (depth == 0u) (void)inotify_rm_watch(st->inotify_fd, wd);
        return res;
    }

    if ((flags & LNV_FS_WATCH_RECURSIVE) == 0u && !emit_created) {
        return LNV_OK;
    }

    dir = opendir(full);
    if (dir == NULL) return LNV_OK;

    while ((ent = readdir(dir)) != NULL) {
        size_t nlen = strlen(ent->d_name);
        char child_rel[LNV_FSW_MAX_PATH_BYTES_ + 1u];
        char child_full[LNV_FSW_MAX_PATH_BYTES_ + 1u];
        size_t crel_len = 0u, cfull_len = 0u;
        struct stat lst;
        bool is_hidden;

        if ((nlen == 1u && ent->d_name[0] == '.') ||
            (nlen == 2u && ent->d_name[0] == '.' && ent->d_name[1] == '.')) {
            continue;
        }
        is_hidden = (ent->d_name[0] == '.');
        if ((flags & LNV_FS_WATCH_IGNORE_HIDDEN) != 0u && is_hidden) continue;

        if (!lnv_fsw_lin_join_(child_rel, sizeof(child_rel), rel_dir, rel_len,
                               ent->d_name, nlen, &crel_len)) {
            continue;
        }
        if (!lnv_fsw_lin_join_(child_full, sizeof(child_full), abs_root, abs_root_len,
                               child_rel, crel_len, &cfull_len)) {
            continue;
        }
        /* NEVER follow symlinks: lstat only. */
        if (lstat(child_full, &lst) != 0) continue;

        if (emit_created) {
            lnv_fsw_push_event_locked_(w, root_id, LNV_FS_WATCH_CREATED,
                                       S_ISDIR(lst.st_mode) ? 1u : 0u, is_hidden,
                                       child_rel, crel_len, NULL, 0u, now_ns);
        }
        if (S_ISDIR(lst.st_mode) && (flags & LNV_FS_WATCH_RECURSIVE) != 0u) {
            res = lnv_fsw_lin_add_subtree_locked_(w, st, root_id, flags,
                                                  abs_root, abs_root_len,
                                                  child_rel, crel_len,
                                                  depth + 1u, emit_created, now_ns);
            if (res != LNV_OK) {
                closedir(dir);
                return res;
            }
        }
    }
    closedir(dir);
    return LNV_OK;
}

/* ==== Bounded cookie rename table (caller holds w->mu) ====================================== */

static void lnv_fsw_lin_drop_cookie_(LnvFsWatch *w, LnvFswLinState_ *st,
                                     LnvFswLinCookie_ *c, int64_t now_ns)
{
    if (!c->in_use) return;
    lnv_fsw_push_event_locked_(w, c->root_id, LNV_FS_WATCH_REMOVED,
                               c->is_dir, c->is_hidden,
                               c->rel_path, c->rel_len, NULL, 0u, now_ns);
    if (c->is_dir) {
        lnv_fsw_lin_remove_prefix_wds_locked_(w, st, c->root_id, c->rel_path, c->rel_len);
    }
    c->in_use = false;
}

static void lnv_fsw_lin_flush_expired_cookies_locked_(LnvFsWatch *w, LnvFswLinState_ *st,
                                                      int64_t now_ns, bool force_all)
{
    uint32_t i;
    for (i = 0; i < LNV_FSW_LIN_MAX_COOKIES_; ++i) {
        LnvFswLinCookie_ *c = &st->cookies[i];
        if (!c->in_use) continue;
        if (force_all || now_ns - c->ts_ns >= LNV_FSW_LIN_COOKIE_WAIT_NS_) {
            lnv_fsw_lin_drop_cookie_(w, st, c, now_ns);
        }
    }
}

static void lnv_fsw_lin_flush_root_cookies_locked_(LnvFswLinState_ *st, LnvFsWatchId root_id)
{
    uint32_t i;
    for (i = 0; i < LNV_FSW_LIN_MAX_COOKIES_; ++i) {
        if (st->cookies[i].in_use && st->cookies[i].root_id == root_id) {
            st->cookies[i].in_use = false;
        }
    }
}

static void lnv_fsw_lin_put_cookie_locked_(LnvFsWatch *w, LnvFswLinState_ *st,
                                           uint32_t cookie, LnvFsWatchId root_id,
                                           uint32_t is_dir, bool is_hidden,
                                           const char *rel, size_t rel_len, int64_t now_ns)
{
    uint32_t i, oldest_idx = 0u;
    int64_t oldest_ts = INT64_MAX;
    for (i = 0; i < LNV_FSW_LIN_MAX_COOKIES_; ++i) {
        if (!st->cookies[i].in_use) {
            oldest_idx = i;
            break;
        }
        if (st->cookies[i].ts_ns < oldest_ts) {
            oldest_ts = st->cookies[i].ts_ns;
            oldest_idx = i;
        }
    }
    if (st->cookies[oldest_idx].in_use) {
        lnv_fsw_lin_drop_cookie_(w, st, &st->cookies[oldest_idx], now_ns);
    }
    {
        LnvFswLinCookie_ *c = &st->cookies[oldest_idx];
        c->in_use = true;
        c->cookie = cookie;
        c->root_id = root_id;
        c->is_dir = is_dir;
        c->is_hidden = is_hidden;
        c->ts_ns = now_ns;
        memcpy(c->rel_path, rel, rel_len);
        c->rel_path[rel_len] = '\0';
        c->rel_len = rel_len;
    }
}

static LnvFswLinCookie_ *lnv_fsw_lin_take_cookie_locked_(LnvFswLinState_ *st,
                                                         uint32_t cookie, LnvFsWatchId root_id)
{
    uint32_t i;
    for (i = 0; i < LNV_FSW_LIN_MAX_COOKIES_; ++i) {
        if (st->cookies[i].in_use &&
            st->cookies[i].cookie == cookie &&
            st->cookies[i].root_id == root_id) {
            st->cookies[i].in_use = false;
            return &st->cookies[i];
        }
    }
    return NULL;
}

static int64_t lnv_fsw_lin_next_cookie_wait_locked_(const LnvFswLinState_ *st, int64_t now_ns)
{
    uint32_t i;
    int64_t earliest = INT64_MAX;
    for (i = 0; i < LNV_FSW_LIN_MAX_COOKIES_; ++i) {
        if (st->cookies[i].in_use) {
            int64_t dl = st->cookies[i].ts_ns + LNV_FSW_LIN_COOKIE_WAIT_NS_;
            if (dl <= now_ns) return 0;
            if (dl < earliest) earliest = dl;
        }
    }
    return earliest == INT64_MAX ? -1 : (earliest - now_ns);
}

/* ==== Process inotify events ================================================================ */

static void lnv_fsw_lin_process_event_locked_(LnvFsWatch *w, LnvFswLinState_ *st,
                                              const struct inotify_event *ev, int64_t now_ns)
{
    uint32_t mask = ev->mask;
    LnvFswLinWd_ *wd_ent;
    LnvFswRoot_ *root;
    LnvFsWatchId root_id;
    uint32_t is_dir = (mask & IN_ISDIR) != 0u ? 1u : 0u;
    char rel[LNV_FSW_MAX_PATH_BYTES_ + 1u];
    size_t rel_len = 0u;
    bool is_hidden = false;

    /* Kernel queue overflow has wd == -1: broadcast OVERFLOW to all active roots. */
    if ((mask & IN_Q_OVERFLOW) != 0u || ev->wd < 0) {
        uint32_t i;
        for (i = 0; i < LNV_FS_WATCH_MAX_ROOTS; ++i) {
            if (w->roots[i].in_use && w->roots[i].active) {
                lnv_fsw_mark_overflow_locked_(w, w->roots[i].id);
            }
        }
        return;
    }

    wd_ent = lnv_fsw_lin_wd_find_locked_(st, ev->wd);
    if (wd_ent == NULL) return;
    root_id = wd_ent->root_id;
    root = lnv_fsw_find_root_locked_(w, root_id);
    if (root == NULL || !root->active) return;

    if ((mask & (IN_DELETE_SELF | IN_MOVE_SELF | IN_UNMOUNT)) != 0u) {
        if (wd_ent->is_root) {
            lnv_fsw_lin_flush_root_cookies_locked_(st, root_id);
            lnv_fsw_lin_remove_root_wds_locked_(w, st, root_id, true);
            lnv_fsw_mark_root_gone_locked_(w, root_id);
        } else if ((mask & (IN_DELETE_SELF | IN_UNMOUNT)) != 0u) {
            /* Child IN_MOVE_SELF also fires for in-tree renames; keep the wd so
             * IN_MOVED_FROM/IN_MOVED_TO can update its path (or cookie expiry removes it). */
            lnv_fsw_lin_wd_erase_locked_(w, st, ev->wd);
        }
        return;
    }

    if ((mask & IN_IGNORED) != 0u) {
        if (wd_ent->is_root) {
            lnv_fsw_lin_flush_root_cookies_locked_(st, root_id);
            lnv_fsw_lin_remove_root_wds_locked_(w, st, root_id, false);
            lnv_fsw_mark_root_gone_locked_(w, root_id);
        } else {
            lnv_fsw_lin_wd_erase_locked_(w, st, ev->wd);
        }
        return;
    }

    if (ev->len == 0u || ev->name[0] == '\0') return;
    {
        size_t nlen = strnlen(ev->name, (size_t)ev->len);
        if (nlen == 0u) return;
        is_hidden = (ev->name[0] == '.');
        if (!lnv_fsw_lin_join_(rel, sizeof(rel),
                               wd_ent->rel_path != NULL ? wd_ent->rel_path : "",
                               wd_ent->rel_len, ev->name, nlen, &rel_len)) {
            lnv_fsw_mark_overflow_locked_(w, root_id);
            return;
        }
    }

    if ((mask & IN_MOVED_FROM) != 0u) {
        lnv_fsw_lin_put_cookie_locked_(w, st, ev->cookie, root_id, is_dir, is_hidden, rel, rel_len, now_ns);
        return;
    }

    if ((mask & IN_MOVED_TO) != 0u) {
        LnvFswLinCookie_ *src = lnv_fsw_lin_take_cookie_locked_(st, ev->cookie, root_id);
        if (src != NULL) {
            lnv_fsw_push_event_locked_(w, root_id, LNV_FS_WATCH_RENAMED,
                                       is_dir ? 1u : src->is_dir,
                                       src->is_hidden && is_hidden,
                                       rel, rel_len, src->rel_path, src->rel_len, now_ns);
            if (is_dir && (root->flags & LNV_FS_WATCH_RECURSIVE) != 0u) {
                /* RFC-0035 decision #7: update renamed subdir and all descendant watch paths. */
                if (!lnv_fsw_lin_rename_prefix_wds_locked_(w, st, root_id,
                                                           src->rel_path, src->rel_len,
                                                           rel, rel_len)) {
                    lnv_fsw_mark_overflow_locked_(w, root_id);
                }
            }
        } else {
            /* Moved in from outside this watch root -> treat as CREATED (+ rescan if dir). */
            lnv_fsw_push_event_locked_(w, root_id, LNV_FS_WATCH_CREATED, is_dir, is_hidden,
                                       rel, rel_len, NULL, 0u, now_ns);
            if (is_dir && (root->flags & LNV_FS_WATCH_RECURSIVE) != 0u && root->canon_path != NULL) {
                LnvResult rr = lnv_fsw_lin_add_subtree_locked_(w, st, root_id, root->flags,
                                                               root->canon_path, strlen(root->canon_path),
                                                               rel, rel_len, 1u, true, now_ns);
                if (rr != LNV_OK) lnv_fsw_mark_overflow_locked_(w, root_id);
            }
        }
        return;
    }

    if ((mask & IN_CREATE) != 0u) {
        lnv_fsw_push_event_locked_(w, root_id, LNV_FS_WATCH_CREATED, is_dir, is_hidden,
                                   rel, rel_len, NULL, 0u, now_ns);
        if (is_dir && (root->flags & LNV_FS_WATCH_RECURSIVE) != 0u && root->canon_path != NULL) {
            /* RFC-0035 decision #7: add watch to new subdir and rescan its contents as CREATED. */
            LnvResult rr = lnv_fsw_lin_add_subtree_locked_(w, st, root_id, root->flags,
                                                           root->canon_path, strlen(root->canon_path),
                                                           rel, rel_len, 1u, true, now_ns);
            if (rr != LNV_OK) lnv_fsw_mark_overflow_locked_(w, root_id);
        }
        return;
    }

    if ((mask & IN_DELETE) != 0u) {
        lnv_fsw_push_event_locked_(w, root_id, LNV_FS_WATCH_REMOVED, is_dir, is_hidden,
                                   rel, rel_len, NULL, 0u, now_ns);
        return;
    }

    if ((mask & (IN_MODIFY | IN_CLOSE_WRITE)) != 0u) {
        if (!is_dir) {
            lnv_fsw_push_event_locked_(w, root_id, LNV_FS_WATCH_MODIFIED, 0u, is_hidden,
                                       rel, rel_len, NULL, 0u, now_ns);
        }
        return;
    }

    if ((mask & IN_ATTRIB) != 0u) {
        lnv_fsw_push_event_locked_(w, root_id, LNV_FS_WATCH_ATTR, is_dir, is_hidden,
                                   rel, rel_len, NULL, 0u, now_ns);
    }
}

/* ==== Worker thread ========================================================================= */

static void lnv_fsw_lin_worker_(void *user)
{
    LnvFsWatch *w = (LnvFsWatch *)user;
    LnvFswLinState_ *st = (LnvFswLinState_ *)w->be;

    for (;;) {
        int64_t now_ns, wait_ns, cwait_ns;
        int timeout_ms, pr;
        struct pollfd pfds[2];
        bool should_wake = false;

        lnv_mutex_lock(&w->mu);
        if (st->worker_exiting || w->stopping) {
            lnv_mutex_unlock(&w->mu);
            break;
        }
        now_ns = lnv_time_now_ns();
        lnv_fsw_lin_flush_expired_cookies_locked_(w, st, now_ns, false);
        should_wake = lnv_fsw_prepare_wake_locked_(w, now_ns);
        wait_ns = lnv_fsw_next_worker_wait_ns_locked_(w, now_ns);
        cwait_ns = lnv_fsw_lin_next_cookie_wait_locked_(st, now_ns);
        lnv_mutex_unlock(&w->mu);

        if (should_wake) lnv_fsw_invoke_wake_(w);

        if (cwait_ns >= 0 && (wait_ns < 0 || cwait_ns < wait_ns)) wait_ns = cwait_ns;
        if (wait_ns < 0) {
            timeout_ms = -1;
        } else if (wait_ns == 0) {
            timeout_ms = 0;
        } else {
            int64_t ms = (wait_ns + LNV_NS_PER_MS - 1ll) / LNV_NS_PER_MS;
            if (ms < 1) ms = 1;
            if (ms > INT_MAX) ms = INT_MAX;
            timeout_ms = (int)ms;
        }

        pfds[0].fd = st->inotify_fd;
        pfds[0].events = POLLIN;
        pfds[0].revents = 0;
        pfds[1].fd = st->wake_efd;
        pfds[1].events = POLLIN;
        pfds[1].revents = 0;

        pr = poll(pfds, 2u, timeout_ms);
        if (pr < 0) {
            if (errno == EINTR) continue;
            lnv_mutex_lock(&w->mu);
            if (st->worker_exiting || w->stopping) {
                lnv_mutex_unlock(&w->mu);
                break;
            }
            lnv_mutex_unlock(&w->mu);
            continue;
        }

        if ((pfds[1].revents & POLLIN) != 0) {
            lnv_fsw_lin_drain_efd_(st->wake_efd);
            lnv_mutex_lock(&w->mu);
            if (st->worker_exiting || w->stopping) {
                lnv_mutex_unlock(&w->mu);
                break;
            }
            lnv_mutex_unlock(&w->mu);
            continue;
        }

        (void)lnv_atomic_fetch_add_u64(&w->worker_wake_count, 1u, LNV_ORDER_RELAXED);

        if ((pfds[0].revents & POLLIN) != 0) {
            for (;;) {
                ssize_t nread = read(st->inotify_fd, st->buf, st->buf_alloc);
                if (nread < 0) {
                    if (errno == EAGAIN || errno == EWOULDBLOCK) break;
                    if (errno == EINTR) continue;
                    break;
                }
                if (nread == 0) break;
                {
                    size_t off = 0u;
                    int64_t ev_now = lnv_time_now_ns();
                    lnv_mutex_lock(&w->mu);
                    while (off + sizeof(struct inotify_event) <= (size_t)nread) {
                        const struct inotify_event *ev =
                            (const struct inotify_event *)(const void *)(st->buf + off);
                        size_t step = sizeof(struct inotify_event) + (size_t)ev->len;
                        if (step > (size_t)nread - off) break;
                        lnv_fsw_lin_process_event_locked_(w, st, ev, ev_now);
                        off += step;
                    }
                    lnv_mutex_unlock(&w->mu);
                }
            }
        }
    }
}

/* ==== Backend hooks ========================================================================= */

bool lnv_fsw_be_supported_(void)
{
    return true;
}

LnvResult lnv_fsw_be_init_(LnvFsWatch *w)
{
    LnvFswLinState_ *st = (LnvFswLinState_ *)lnv_alloc(w->alloc, sizeof(LnvFswLinState_),
                                                       LNV_ALIGNOF(LnvFswLinState_));
    if (st == NULL) return LNV_ERR_OUT_OF_MEMORY;
    memset(st, 0, sizeof(*st));
    st->inotify_fd = -1;
    st->wake_efd = -1;
    w->be = st;
    return LNV_OK;
}

void lnv_fsw_be_destroy_(LnvFsWatch *w)
{
    LnvFswLinState_ *st = (LnvFswLinState_ *)w->be;
    uint32_t i;
    if (st == NULL) return;

    if (st->thread_started) {
        lnv_mutex_lock(&w->mu);
        st->worker_exiting = true;
        lnv_mutex_unlock(&w->mu);
        lnv_fsw_lin_signal_efd_(st->wake_efd);
        lnv_thread_join(st->thread);
        st->thread = NULL;
        st->thread_started = false;
    }

    if (st->wd_buckets != NULL) {
        for (i = 0; i < st->wd_bucket_count; ++i) {
            LnvFswLinWd_ *cur = st->wd_buckets[i];
            while (cur != NULL) {
                LnvFswLinWd_ *next = cur->next;
                lnv_fsw_lin_wd_free_node_(w->alloc, cur);
                cur = next;
            }
        }
        lnv_free(w->alloc, st->wd_buckets,
                 (size_t)st->wd_bucket_count * sizeof(LnvFswLinWd_ *),
                 LNV_ALIGNOF(LnvFswLinWd_ *));
        st->wd_buckets = NULL;
    }
    if (st->buf != NULL) {
        lnv_free(w->alloc, st->buf, st->buf_alloc, 8u);
        st->buf = NULL;
    }
    if (st->inotify_fd >= 0) {
        close(st->inotify_fd);
        st->inotify_fd = -1;
    }
    if (st->wake_efd >= 0) {
        close(st->wake_efd);
        st->wake_efd = -1;
    }
    lnv_free(w->alloc, st, sizeof(LnvFswLinState_), LNV_ALIGNOF(LnvFswLinState_));
    w->be = NULL;
}

LnvResult lnv_fsw_be_canonicalize_dir_(LnvFsWatch *w, const char *path_utf8,
                                       char **out_canon, size_t *out_canon_alloc)
{
    char resolved[PATH_MAX];
    struct stat sb;
    size_t len, alloc_sz;
    char *copy;

    *out_canon = NULL;
    *out_canon_alloc = 0u;

    if (realpath(path_utf8, resolved) == NULL) {
        return lnv_fsw_lin_map_errno_(errno);
    }
    if (stat(resolved, &sb) != 0) {
        return lnv_fsw_lin_map_errno_(errno);
    }
    if (!S_ISDIR(sb.st_mode)) return LNV_ERR_INVALID_ARGUMENT;

    len = strlen(resolved);
    if (len > LNV_FSW_MAX_PATH_BYTES_) return LNV_ERR_LIMIT_EXCEEDED;
    if (lnv_add_overflow_size(len, 1u, &alloc_sz)) return LNV_ERR_OVERFLOW;
    copy = (char *)lnv_alloc(w->alloc, alloc_sz, 1u);
    if (copy == NULL) return LNV_ERR_OUT_OF_MEMORY;
    memcpy(copy, resolved, len);
    copy[len] = '\0';
    *out_canon = copy;
    *out_canon_alloc = alloc_sz;
    return LNV_OK;
}

LnvResult lnv_fsw_be_add_(LnvFsWatch *w, LnvFswRoot_ *root)
{
    LnvFswLinState_ *st = (LnvFswLinState_ *)w->be;
    LnvResult res;

    if (st->inotify_fd < 0) {
        st->inotify_fd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
        if (st->inotify_fd < 0) return lnv_fsw_lin_map_errno_(errno);
    }
    if (st->wake_efd < 0) {
        st->wake_efd = eventfd(0u, EFD_NONBLOCK | EFD_CLOEXEC);
        if (st->wake_efd < 0) return lnv_fsw_lin_map_errno_(errno);
    }
    if (st->buf == NULL) {
        st->buf = (uint8_t *)lnv_alloc(w->alloc, LNV_FSW_LIN_BUF_BYTES_, 8u);
        if (st->buf == NULL) return LNV_ERR_OUT_OF_MEMORY;
        st->buf_alloc = LNV_FSW_LIN_BUF_BYTES_;
    }

    lnv_mutex_lock(&w->mu);
    res = lnv_fsw_lin_add_subtree_locked_(w, st, root->id, root->flags,
                                          root->canon_path, strlen(root->canon_path),
                                          "", 0u, 0u, false, lnv_time_now_ns());
    if (res == LNV_OK) {
        root->be_root = root; /* non-NULL sentinel */
    } else {
        lnv_fsw_lin_remove_root_wds_locked_(w, st, root->id, true);
    }
    lnv_mutex_unlock(&w->mu);
    if (res != LNV_OK) return res;

    if (!st->thread_started) {
        res = lnv_thread_create(w->alloc, lnv_fsw_lin_worker_, w, "lnv-fs-watch", &st->thread);
        if (res != LNV_OK) {
            lnv_mutex_lock(&w->mu);
            lnv_fsw_lin_remove_root_wds_locked_(w, st, root->id, true);
            root->be_root = NULL;
            lnv_mutex_unlock(&w->mu);
            return res;
        }
        st->thread_started = true;
    }
    return LNV_OK;
}

void lnv_fsw_be_remove_(LnvFsWatch *w, LnvFswRoot_ *root)
{
    LnvFswLinState_ *st = (LnvFswLinState_ *)w->be;
    if (st == NULL) return;
    lnv_mutex_lock(&w->mu);
    lnv_fsw_lin_flush_root_cookies_locked_(st, root->id);
    lnv_fsw_lin_remove_root_wds_locked_(w, st, root->id, true);
    root->be_root = NULL;
    lnv_mutex_unlock(&w->mu);
}

#endif /* LNV_PLATFORM_LINUX */
