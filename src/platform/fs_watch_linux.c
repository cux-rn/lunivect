/*
 * Lunivect Platform - Linux inotify directory watcher backend (RFC-0035, T5-OPUS-S).
 * SPDX-License-Identifier: MIT
 *
 * One worker thread per LnvFsWatch, one inotify instance per watched root, one eventfd to wake the worker. When
 * idle, poll() blocks indefinitely (-1). Symlinks are never followed.
 *
 * inotify watches directories one by one and by path, while its events tell about the past. Each root therefore has
 * a tree of its directories that is changed by the events only, in their order. A new directory first becomes a node
 * without a watch (`todo`). It is watched and listed when the events read so far have been worked off, because then
 * the paths of the tree are those of the disk. Whatever changed between the last read and the listing arrives
 * afterwards, so a directory listed since the last time the queue was seen empty is not `settled`: a move of such a
 * directory is not reported as RENAMED, but as REMOVED + CREATED and it is listed again.
 */
#if !defined(_WIN32) && !defined(__APPLE__) && !defined(_XOPEN_SOURCE)
#  define _XOPEN_SOURCE 700
#  if !defined(_DEFAULT_SOURCE)
#    define _DEFAULT_SOURCE 1 /* DT_DIR */
#  endif
#endif
#include "fs_watch_internal.h"

#if defined(LNV_PLATFORM_LINUX)

#include "lunivect/core/memory.h"
#include "lunivect/core/text.h"
#include "lunivect/core/time.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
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
                                      IN_DONT_FOLLOW | IN_EXCL_UNLINK | IN_ONLYDIR)
/* Only events that can unlink or replace the watched root name while an open fd delays IN_DELETE_SELF
 * on lr->top (IN_DELETE / IN_MOVED_TO), plus the parent itself moving/disappearing (KI-2404). */
#define LNV_FSW_LIN_PARENT_MASK_     (IN_DELETE | IN_MOVED_TO | \
                                      IN_DELETE_SELF | IN_MOVE_SELF | \
                                      IN_DONT_FOLLOW | IN_ONLYDIR | IN_MASK_ADD)
#define LNV_FSW_LIN_ANC_MASK_        (IN_DELETE_SELF | IN_MOVE_SELF | \
                                      IN_DONT_FOLLOW | IN_ONLYDIR | IN_MASK_ADD)
#define LNV_FSW_LIN_RECENT_MOVES_    4u
#define LNV_FSW_LIN_BUF_BYTES_       (64u * 1024u)
/* IN_MOVED_TO is queued right after IN_MOVED_FROM by the same system call. */
#define LNV_FSW_LIN_MOVE_WAIT_NS_    (50ll * LNV_NS_PER_MS)
#define LNV_FSW_LIN_RETRY_NS_        (250ll * LNV_NS_PER_MS)
/* Under a steady stream of events new directories are listed after this many reads without seeing the end. */
#define LNV_FSW_LIN_MAX_READS_       16u
#define LNV_FSW_LIN_MAX_CLOSING_     8u

typedef struct LnvFswLinDir_ {
    struct LnvFswLinDir_ *parent;
    struct LnvFswLinDir_ *child;         /* first */
    struct LnvFswLinDir_ *prev, *next;   /* siblings */
    struct LnvFswLinDir_ *hash_next;     /* by wd */
    struct LnvFswLinDir_ *todo_prev, *todo_next;
    char *name;                          /* "" for the root */
    size_t name_len;
    int wd;                              /* -1 = not watched (yet) */
    dev_t dev;                           /* stat identity when watched, for mount detection (KI-371) */
    ino_t ino;
    bool has_id;
    uint32_t round;                      /* value of LnvFswLinRoot_.round when it was watched */
    uint32_t lost;                       /* round in which a directory in it was found somewhere else */
    uint32_t tried;                      /* value of LnvFswLinRoot_.pass when watching it last failed */
    bool todo;
    bool announce;                       /* the application was told that it is gone: CREATED when it is listed */
} LnvFswLinDir_;

typedef struct LnvFswLinRoot_ {
    struct LnvFswLinRoot_ *next_dead;
    LnvFsWatchId id;
    LnvFsWatchFlags flags;
    int fd;
    const char *path;                    /* canonical, owned by LnvFswRoot_ */
    size_t path_len;
    LnvFswLinDir_ *top;
    LnvFswLinDir_ **buckets;
    uint32_t bucket_count;
    uint32_t watched;
    LnvFswLinDir_ *todo_head, *todo_tail;
    bool todo_ready;                     /* something happened since the last pass over the list */
    uint32_t pass;
    uint32_t round;                      /* counts how often the queue was seen empty */
    uint32_t opened;                     /* round in which a directory was listed last */
    uint32_t reads;                      /* reads since then */
    uint32_t list_errors;                /* mid-listing readdir errors reported as OVERFLOW; bounded (KI-388) */
    bool readable;                       /* there may be more to read */
    bool skipped;                        /* there are directories without a watch that are not on the list */
    bool rebuilding;                     /* OVERFLOW follows when everything is watched again */
    int64_t retry_ns;                    /* there is no instance; a new one is opened then; 0 = there is one */

    /* An IN_MOVED_FROM that waits for its IN_MOVED_TO. Any other event ends the wait, so there is only one. */
    bool move_open;
    bool move_is_dir;
    bool move_known;                     /* the application may know the old name */
    bool move_after_moved_to;            /* immediately followed an IN_MOVED_TO on the same path (KI-390 #1) */
    uint32_t move_cookie;
    int64_t move_ns;
    LnvFswLinDir_ *move_dir;
    size_t move_len;
    char move_path[LNV_FSW_MAX_PATH_BYTES_ + 1u];

    /* Recent renames inside the root, see lnv_fsw_lin_is_exchange_() (KI-390 #2). */
    struct {
        uint64_t from;
        uint64_t to;
        bool is_dir;
        bool replaced;                   /* there was a directory at the new name */
    } recent_moves[LNV_FSW_LIN_RECENT_MOVES_];
    uint32_t recent_move_count;
    uint32_t recent_move_next;

    /* Last unpaired IN_MOVED_TO inside the root to catch outside RENAME_EXCHANGE (KI-390 #1). */
    uint64_t last_moved_to_hash;
    bool has_last_moved_to;

    /* Root identity and best-effort parent/ancestor watches on lr->fd (KI-371). */
    dev_t root_dev;
    ino_t root_ino;
    bool has_root_id;
    int parent_wd;                       /* immediate parent (-1 if none or unavailable) */
    const char *root_base;               /* points into lr->path after last '/' */
    size_t root_base_len;
    int *anc_wds;                        /* higher ancestors (not immediate parent) */
    uint32_t anc_count;
    uint32_t anc_cap;
} LnvFswLinRoot_;

typedef struct LnvFswLinState_ {
    int wake_efd;
    int mountinfo_fd;                    /* /proc/self/mountinfo polled with POLLPRI (KI-371), -1 if unavailable */
    LnvAtomicU32 mountinfo_dirty;        /* set by worker POLLPRI or test hook (KI-2404) */
    LnvThread *thread;
    bool thread_started;
    uint8_t *buf;                        /* worker only: events, or names while it lists a directory */
    /* Closing an inotify instance takes the kernel some 10 ms, so the worker does it, without the lock. Nobody else
     * closes one, so the worker can also use them without the lock. */
    LnvFswLinRoot_ *dead;                /* removed, or gone */
    int closing[LNV_FSW_LIN_MAX_CLOSING_];
    uint32_t closing_count;
} LnvFswLinState_;

/* ==== Error mapping & wake ================================================================== */

static LnvResult lnv_fsw_lin_map_errno_(int e)
{
    switch (e) {
    case ENOENT:
    case ENOTDIR:
    case ELOOP:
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

/* ==== Directory tree ======================================================================== */

/* Path of `d` relative to the root. False if it is too long. */
static bool lnv_fsw_lin_rel_path_(const LnvFswLinDir_ *d, char *out, size_t *out_len)
{
    size_t len = 0u, at;
    const LnvFswLinDir_ *i;
    for (i = d; i->parent != NULL; i = i->parent) len += i->name_len + (i->parent->parent != NULL ? 1u : 0u);
    if (len > LNV_FSW_MAX_PATH_BYTES_) return false;
    *out_len = len;
    out[len] = '\0';
    at = len;
    for (i = d; i->parent != NULL; i = i->parent) {
        at -= i->name_len;
        memcpy(out + at, i->name, i->name_len);
        if (at > 0u) out[--at] = '/';
    }
    return true;
}

static bool lnv_fsw_lin_append_name_(char *path, size_t *len, const char *name, size_t name_len)
{
    size_t at = *len;
    bool sep = at > 0u && path[at - 1u] != '/';
    if (name_len > LNV_FSW_MAX_PATH_BYTES_ || at + (sep ? 1u : 0u) > LNV_FSW_MAX_PATH_BYTES_ - name_len) return false;
    if (sep) path[at++] = '/';
    memcpy(path + at, name, name_len);
    *len = at + name_len;
    path[*len] = '\0';
    return true;
}

/* Path of `d` on the disk, as far as the events read so far tell. */
static bool lnv_fsw_lin_full_path_(const LnvFswLinRoot_ *lr, const LnvFswLinDir_ *d, char *out)
{
    char rel[LNV_FSW_MAX_PATH_BYTES_ + 1u];
    size_t rel_len = 0u, len = lr->path_len;
    if (!lnv_fsw_lin_rel_path_(d, rel, &rel_len)) return false;
    memcpy(out, lr->path, len + 1u);
    return rel_len == 0u || lnv_fsw_lin_append_name_(out, &len, rel, rel_len);
}

static uint32_t lnv_fsw_lin_bucket_(int wd, uint32_t bucket_count)
{
    return (uint32_t)(lnv_hash_u64((uint64_t)(uint32_t)wd) & (uint64_t)(bucket_count - 1u));
}

static LnvFswLinDir_ *lnv_fsw_lin_find_wd_(const LnvFswLinRoot_ *lr, int wd)
{
    LnvFswLinDir_ *d;
    if (lr->bucket_count == 0u) return NULL;
    for (d = lr->buckets[lnv_fsw_lin_bucket_(wd, lr->bucket_count)]; d != NULL; d = d->hash_next) {
        if (d->wd == wd) return d;
    }
    return NULL;
}

static bool lnv_fsw_lin_hash_wd_(LnvFsWatch *w, LnvFswLinRoot_ *lr, LnvFswLinDir_ *d)
{
    uint32_t b;
    if (lr->watched >= lr->bucket_count) {
        uint32_t n = lr->bucket_count == 0u ? 64u : lr->bucket_count * 2u, i;
        LnvFswLinDir_ **nb = (LnvFswLinDir_ **)lnv_alloc_array(w->alloc, n, sizeof(*nb), LNV_ALIGNOF(LnvFswLinDir_ *));
        if (nb == NULL) return false;
        memset(nb, 0, (size_t)n * sizeof(*nb));
        for (i = 0; i < lr->bucket_count; ++i) {
            LnvFswLinDir_ *cur = lr->buckets[i];
            while (cur != NULL) {
                LnvFswLinDir_ *next = cur->hash_next;
                b = lnv_fsw_lin_bucket_(cur->wd, n);
                cur->hash_next = nb[b];
                nb[b] = cur;
                cur = next;
            }
        }
        if (lr->buckets != NULL) {
            lnv_free(w->alloc, lr->buckets, (size_t)lr->bucket_count * sizeof(*nb), LNV_ALIGNOF(LnvFswLinDir_ *));
        }
        lr->buckets = nb;
        lr->bucket_count = n;
    }
    b = lnv_fsw_lin_bucket_(d->wd, lr->bucket_count);
    d->hash_next = lr->buckets[b];
    lr->buckets[b] = d;
    lr->watched++;
    return true;
}

static void lnv_fsw_lin_todo_remove_(LnvFswLinRoot_ *lr, LnvFswLinDir_ *d)
{
    if (!d->todo) return;
    if (d->todo_prev != NULL) d->todo_prev->todo_next = d->todo_next; else lr->todo_head = d->todo_next;
    if (d->todo_next != NULL) d->todo_next->todo_prev = d->todo_prev; else lr->todo_tail = d->todo_prev;
    d->todo_prev = NULL;
    d->todo_next = NULL;
    d->todo = false;
}

static void lnv_fsw_lin_todo_add_(LnvFswLinRoot_ *lr, LnvFswLinDir_ *d)
{
    lnv_fsw_lin_todo_remove_(lr, d);
    d->todo = true;
    d->todo_prev = lr->todo_tail;
    if (lr->todo_tail != NULL) lr->todo_tail->todo_next = d; else lr->todo_head = d;
    lr->todo_tail = d;
    lr->todo_ready = true;
}

static void lnv_fsw_lin_unwatch_(LnvFswLinRoot_ *lr, LnvFswLinDir_ *d)
{
    LnvFswLinDir_ **link;
    if (d->wd < 0) return;
    link = &lr->buckets[lnv_fsw_lin_bucket_(d->wd, lr->bucket_count)];
    while (*link != d) link = &(*link)->hash_next;
    *link = d->hash_next;
    lr->watched--;
    /* Events still queued for this descriptor are ignored from now on: the kernel does not reuse it soon. */
    if (lr->fd >= 0) (void)inotify_rm_watch(lr->fd, d->wd);
    d->wd = -1;
}

static void lnv_fsw_lin_detach_(LnvFswLinDir_ *d)
{
    if (d->prev != NULL) d->prev->next = d->next;
    else if (d->parent != NULL) d->parent->child = d->next;
    if (d->next != NULL) d->next->prev = d->prev;
    d->prev = NULL;
    d->next = NULL;
    d->parent = NULL;
}

static void lnv_fsw_lin_attach_(LnvFswLinDir_ *parent, LnvFswLinDir_ *d)
{
    d->parent = parent;
    d->prev = NULL;
    d->next = parent->child;
    if (parent->child != NULL) parent->child->prev = d;
    parent->child = d;
}

/* Frees everything below `d`, and `d` itself if `with_top`. */
static void lnv_fsw_lin_drop_(LnvFsWatch *w, LnvFswLinRoot_ *lr, LnvFswLinDir_ *d, bool with_top)
{
    LnvFswLinDir_ *i = d;
    for (;;) {
        LnvFswLinDir_ *up;
        while (i->child != NULL) i = i->child;
        if (i == d && !with_top) return;
        up = i->parent;
        lnv_fsw_lin_unwatch_(lr, i);
        lnv_fsw_lin_todo_remove_(lr, i);
        if (lr->move_dir == i) lr->move_dir = NULL;
        lnv_fsw_lin_detach_(i);
        lnv_free(w->alloc, i->name, i->name_len + 1u, 1u);
        lnv_free(w->alloc, i, sizeof(LnvFswLinDir_), LNV_ALIGNOF(LnvFswLinDir_));
        if (i == d) return;
        i = up;
    }
}

static char *lnv_fsw_lin_dup_name_(LnvFsWatch *w, const char *name, size_t name_len)
{
    char *copy = (char *)lnv_alloc(w->alloc, name_len + 1u, 1u);
    if (copy == NULL) return NULL;
    if (name_len > 0u) memcpy(copy, name, name_len);
    copy[name_len] = '\0';
    return copy;
}

static LnvFswLinDir_ *lnv_fsw_lin_new_dir_(LnvFsWatch *w, LnvFswLinRoot_ *lr, LnvFswLinDir_ *parent,
                                           const char *name, size_t name_len)
{
    LnvFswLinDir_ *d = (LnvFswLinDir_ *)lnv_alloc(w->alloc, sizeof(LnvFswLinDir_), LNV_ALIGNOF(LnvFswLinDir_));
    if (d == NULL) return NULL;
    memset(d, 0, sizeof(*d));
    d->name = lnv_fsw_lin_dup_name_(w, name, name_len);
    if (d->name == NULL) {
        lnv_free(w->alloc, d, sizeof(LnvFswLinDir_), LNV_ALIGNOF(LnvFswLinDir_));
        return NULL;
    }
    d->name_len = name_len;
    d->wd = -1;
    if (parent != NULL) lnv_fsw_lin_attach_(parent, d);
    lnv_fsw_lin_todo_add_(lr, d);
    return d;
}

/* Moves the node to another place in the tree. The watches follow the directories by themselves. */
static bool lnv_fsw_lin_relink_(LnvFsWatch *w, LnvFswLinDir_ *d, LnvFswLinDir_ *parent, const char *name,
                                size_t name_len)
{
    char *copy = lnv_fsw_lin_dup_name_(w, name, name_len);
    if (copy == NULL) return false;
    lnv_free(w->alloc, d->name, d->name_len + 1u, 1u);
    d->name = copy;
    d->name_len = name_len;
    lnv_fsw_lin_detach_(d);
    lnv_fsw_lin_attach_(parent, d);
    return true;
}

static LnvFswLinDir_ *lnv_fsw_lin_find_child_(const LnvFswLinDir_ *d, const char *name, size_t name_len)
{
    LnvFswLinDir_ *c;
    for (c = d->child; c != NULL; c = c->next) {
        if (c->name_len == name_len && memcmp(c->name, name, name_len) == 0) return c;
    }
    return NULL;
}

/* Next node of the subtree of `top`, parents first. */
static LnvFswLinDir_ *lnv_fsw_lin_next_(LnvFswLinDir_ *top, LnvFswLinDir_ *d)
{
    if (d->child != NULL) return d->child;
    while (d != top) {
        if (d->next != NULL) return d->next;
        d = d->parent;
    }
    return NULL;
}

/* Nothing in the subtree was listed, or found somewhere else, since the queue was last seen empty: what the
 * application was told about it and the events that are still to come fit together. A directory that could not be
 * watched does not count as settled: it may have been found in the place of the one that is being moved. */
static bool lnv_fsw_lin_settled_(const LnvFswLinRoot_ *lr, LnvFswLinDir_ *top)
{
    LnvFswLinDir_ *d;
    if (lr->opened != lr->round) return true;
    for (d = top; d != NULL; d = lnv_fsw_lin_next_(top, d)) {
        if (d->wd >= 0 ? d->round == lr->round : !d->todo) return false;
        if (d->lost == lr->round) return false;
    }
    return true;
}

/* ==== Watching and listing directories ====================================================== */

/* Is `d` the directory `top`, or somewhere in it? */
static bool lnv_fsw_lin_within_(const LnvFswLinDir_ *d, const LnvFswLinDir_ *top)
{
    while (d != NULL && d != top) d = d->parent;
    return d != NULL;
}

/* The directory was listed, or will be, after the event that is being processed: the event is history. */
static bool lnv_fsw_lin_newer_(const LnvFswLinRoot_ *lr, const LnvFswLinDir_ *d)
{
    return d->todo || (d->wd >= 0 && d->round == lr->round);
}

static bool lnv_fsw_lin_take_quota_(LnvFsWatch *w)
{
    uint32_t left = lnv_atomic_load_u32(&w->test.watch_quota, LNV_ORDER_RELAXED);
    if (left == 0u) return true;
    if (left == 1u) return false;
    lnv_atomic_store_u32(&w->test.watch_quota, left - 1u, LNV_ORDER_RELAXED);
    return true;
}

static int lnv_fsw_lin_add_watch_(LnvFsWatch *w, int fd, const char *full)
{
    const uint32_t pretend = lnv_atomic_load_u32(&w->test.watch_errno, LNV_ORDER_RELAXED);
    if (pretend != 0u) {
        lnv_atomic_store_u32(&w->test.watch_errno, 0u, LNV_ORDER_RELAXED);
        errno = (int)pretend;
        return -1;
    }
    if (!lnv_fsw_lin_take_quota_(w)) {
        errno = ENOSPC;
        return -1;
    }
    return inotify_add_watch(fd, full, LNV_FSW_LIN_MASK_);
}

/* An error of the directory `d`. One that is broken (a FUSE mount without its server, a bad sector) stays without a
 * watch, like one without permission: building the tree again would only come to the same place. */
static LnvResult lnv_fsw_lin_dir_errno_(const LnvFswLinRoot_ *lr, const LnvFswLinDir_ *d, int e)
{
    const LnvResult res = lnv_fsw_lin_map_errno_(e);
    if (d == lr->top || (res != LNV_ERR_IO && res != LNV_ERR_INVALID_ARGUMENT)) return res;
    return LNV_ERR_ACCESS_DENIED;
}

static bool lnv_fsw_lin_same_dir_(const char *a, const char *b)
{
    struct stat sa, sb;
    return lstat(a, &sa) == 0 && lstat(b, &sb) == 0 && sa.st_dev == sb.st_dev && sa.st_ino == sb.st_ino;
}

static bool lnv_fsw_lin_root_still_same_(const LnvFswLinRoot_ *lr)
{
    struct stat sb;
    if (!lr->has_root_id) return true;
    return lstat(lr->path, &sb) == 0 && S_ISDIR(sb.st_mode) &&
           sb.st_dev == lr->root_dev && sb.st_ino == lr->root_ino;
}

static bool lnv_fsw_lin_is_anc_wd_(const LnvFswLinRoot_ *lr, int wd)
{
    uint32_t i;
    if (wd < 0) return false;
    for (i = 0u; i < lr->anc_count; ++i) {
        if (lr->anc_wds[i] == wd) return true;
    }
    return false;
}

/* Best-effort parent and ancestor watches on lr->fd (KI-371). Failure due to permissions or watch
 * quota is never an error and falls back silently to watching only the root subtree. */
static void lnv_fsw_lin_watch_ancestors_(LnvFsWatch *w, LnvFswLinRoot_ *lr)
{
    char buf[LNV_FSW_MAX_PATH_BYTES_ + 1u];
    const char *slash;
    size_t cut;
    int wd;

    lr->parent_wd = -1;
    lr->anc_count = 0u;
    lr->root_base = NULL;
    lr->root_base_len = 0u;
    if (lr->fd < 0 || lr->top == NULL || lr->path_len <= 1u) return;
    if (lr->top->has_id) {
        lr->root_dev = lr->top->dev;
        lr->root_ino = lr->top->ino;
        lr->has_root_id = true;
    } else {
        struct stat sb;
        if (lstat(lr->path, &sb) == 0 && S_ISDIR(sb.st_mode)) {
            lr->root_dev = sb.st_dev;
            lr->root_ino = sb.st_ino;
            lr->has_root_id = true;
        }
    }
    slash = strrchr(lr->path, '/');
    if (slash == NULL || slash[1] == '\0') return;
    lr->root_base = slash + 1;
    lr->root_base_len = strlen(lr->root_base);

    /* Do not consume test watch_quota; simply skip best-effort ancestor watches if quota is already exhausted. */
    if (lnv_atomic_load_u32(&w->test.watch_quota, LNV_ORDER_RELAXED) == 1u) return;

    cut = (size_t)(slash - lr->path);
    if (cut == 0u) {
        buf[0] = '/';
        buf[1] = '\0';
    } else {
        memcpy(buf, lr->path, cut);
        buf[cut] = '\0';
    }
    wd = inotify_add_watch(lr->fd, buf, LNV_FSW_LIN_PARENT_MASK_);
    if (wd >= 0 && lnv_fsw_lin_find_wd_(lr, wd) == NULL) {
        lr->parent_wd = wd;
    }

    while (cut > 0u) {
        char *prev_slash = strrchr(buf, '/');
        if (prev_slash == NULL || prev_slash == buf) break; /* "/" itself cannot be renamed or deleted */
        *prev_slash = '\0';
        cut = (size_t)(prev_slash - buf);
        if (lnv_atomic_load_u32(&w->test.watch_quota, LNV_ORDER_RELAXED) == 1u) break;
        wd = inotify_add_watch(lr->fd, buf, LNV_FSW_LIN_ANC_MASK_);
        if (wd < 0) continue;
        if (wd == lr->parent_wd || lnv_fsw_lin_find_wd_(lr, wd) != NULL || lnv_fsw_lin_is_anc_wd_(lr, wd)) continue;
        if (lr->anc_count == lr->anc_cap) {
            uint32_t ncap = lr->anc_cap == 0u ? 8u : lr->anc_cap * 2u;
            int *nw = (int *)lnv_realloc(w->alloc, lr->anc_wds, (size_t)lr->anc_cap * sizeof(int),
                                         (size_t)ncap * sizeof(int), LNV_ALIGNOF(int));
            if (nw == NULL) break;
            lr->anc_wds = nw;
            lr->anc_cap = ncap;
        }
        lr->anc_wds[lr->anc_count++] = wd;
    }
}

static size_t lnv_fsw_lin_unescape_mount_(const char *src, size_t len, char *dst, size_t dst_cap)
{
    size_t i = 0u, out = 0u;
    while (i < len && out + 1u < dst_cap) {
        if (src[i] == '\\' && i + 3u < len &&
            src[i + 1u] >= '0' && src[i + 1u] <= '7' &&
            src[i + 2u] >= '0' && src[i + 2u] <= '7' &&
            src[i + 3u] >= '0' && src[i + 3u] <= '7') {
            unsigned v = (unsigned)(src[i + 1u] - '0') * 64u +
                         (unsigned)(src[i + 2u] - '0') * 8u +
                         (unsigned)(src[i + 3u] - '0');
            dst[out++] = (char)(unsigned char)v;
            i += 4u;
        } else {
            dst[out++] = src[i++];
        }
    }
    dst[out] = '\0';
    return out;
}

static void lnv_fsw_lin_drain_mountinfo_(int fd)
{
    char tmp[4096];
    ssize_t n;
    if (fd < 0) return;
    if (lseek(fd, 0, SEEK_SET) < 0) return;
    do {
        n = read(fd, tmp, sizeof(tmp));
    } while (n > 0 || (n < 0 && errno == EINTR));
}

/* The directory is not where the tree has it (an event about that is still to come, or will never come because it
 * went through a directory that was not watched yet): forget it there. */
static void lnv_fsw_lin_forget_(LnvFsWatch *w, LnvFswLinRoot_ *lr, LnvFswLinDir_ *d, bool report, int64_t now_ns)
{
    char rel[LNV_FSW_MAX_PATH_BYTES_ + 1u];
    size_t rel_len = 0u;
    if (report && lnv_fsw_lin_rel_path_(d, rel, &rel_len) && rel_len > 0u) {
        (void)lnv_fsw_push_event_locked_(w, lr->id, LNV_FS_WATCH_REMOVED, 1u, false, rel, rel_len, NULL, 0u, now_ns);
    }
    lnv_fsw_lin_drop_(w, lr, d, true);
}

/* The disk (or the network) may take its time, and poll() of the application needs the lock. Nobody but the worker
 * changes a root that is in use; false = it was removed in the meantime. */
static void lnv_fsw_lin_unlock_(LnvFsWatch *w, bool shared)
{
    if (shared) lnv_mutex_unlock(&w->mu);
}

static bool lnv_fsw_lin_relock_(LnvFsWatch *w, bool shared, const LnvFswLinRoot_ *lr, LnvFsWatchId id)
{
    const LnvFswRoot_ *root;
    if (!shared) return true;
    lnv_mutex_lock(&w->mu);
    root = lnv_fsw_find_root_locked_(w, id);
    return !w->stopping && root != NULL && root->be_root == lr;
}

#define LNV_FSW_LIN_MAX_LIST_ERRORS_ 8u

/* Reads names into `names`: 1 for a directory or 0, then the name with a zero. `full` is the directory, with room
 * for a name. Returns false at the end of the directory or on readdir error (*out_err != 0, KI-388). */
static bool lnv_fsw_lin_read_names_(LnvFsWatch *w, DIR *dir, char *full, uint8_t *names, size_t *out_used,
                                    int *out_err)
{
    size_t used = 0u;
    *out_err = 0;
    while (LNV_FSW_LIN_BUF_BYTES_ - used >= sizeof(((struct dirent *)0)->d_name) + 2u) {
        const struct dirent *ent;
        size_t name_len;
        bool is_dir;
        if (lnv_atomic_load_u32(&w->test.fail_list_err, LNV_ORDER_ACQUIRE) != 0u) {
            const uint32_t inj = lnv_atomic_exchange_u32(&w->test.fail_list_err, 0u, LNV_ORDER_ACQ_REL);
            if (inj != 0u) {
                *out_used = used;
                *out_err = (int)inj;
                return false;
            }
        }
        errno = 0;
        ent = readdir(dir);
        if (ent == NULL) {
            *out_used = used;
            *out_err = errno;
            return false;
        }
        if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) continue;
        name_len = strlen(ent->d_name);
        if (!lnv_utf8_validate(ent->d_name, name_len, NULL)) {
            lnv_fsw_note_bad_name_(w);
            continue;
        }
#if defined(DT_DIR) && defined(DT_UNKNOWN)
        if (ent->d_type != DT_UNKNOWN) {
            is_dir = ent->d_type == DT_DIR;
        } else
#endif
        {
            struct stat sb;
            size_t full_len = strlen(full), at = full_len;
            bool found = lnv_fsw_lin_append_name_(full, &at, ent->d_name, name_len) && lstat(full, &sb) == 0;
            full[full_len] = '\0';
            if (!found) continue;                /* gone again: the event is on its way */
            is_dir = S_ISDIR(sb.st_mode);
        }
        names[used] = is_dir ? 1u : 0u;
        memcpy(names + used + 1u, ent->d_name, name_len + 1u);
        used += name_len + 2u;
    }
    *out_used = used;
    return true;
}

/* The permissions of `top` have changed, so what could not be opened there may be accessible now, `top` itself or
 * anything below it. The application could not look into it either, so it is told about it again. */
static void lnv_fsw_lin_retry_below_(LnvFswLinRoot_ *lr, LnvFswLinDir_ *top)
{
    LnvFswLinDir_ *d;
    if (!lr->skipped) return;
    for (d = top; d != NULL; d = lnv_fsw_lin_next_(top, d)) {
        if (d->wd >= 0 || d->todo) continue;
        d->announce = true;
        d->tried = lr->pass - 1u;                /* also if it has just been tried */
        lnv_fsw_lin_todo_add_(lr, d);
    }
}

/* Watches `d` and lists it: subdirectories become new nodes, and with `report` everything inside is CREATED. `names`
 * has LNV_FSW_LIN_BUF_BYTES_. With `shared` the lock is held at the beginning and at the end, but not in between.
 * LNV_OK, but no watch: it was watched somewhere else, which is over now; to be called again.
 * LNV_ERR_NOT_FOUND: not there (any more). LNV_ERR_ACCESS_DENIED: stays without a watch.
 * LNV_ERR_LIMIT_EXCEEDED: no more watches. LNV_ERR_CANCELLED: the root was removed.
 * Anything else: the tree has to be built again. */
static LnvResult lnv_fsw_lin_open_dir_(LnvFsWatch *w, LnvFswLinRoot_ *lr, LnvFswLinDir_ *d, bool report, bool shared,
                                       uint8_t *names, int64_t now_ns)
{
    char full[LNV_FSW_MAX_PATH_BYTES_ + 1u];
    char rel[LNV_FSW_MAX_PATH_BYTES_ + 1u];
    size_t rel_len = 0u, used = 0u;
    const LnvFsWatchId id = lr->id;
    const int fd = lr->fd;                       /* the worker is the one who closes it */
    const bool skip_hidden = (lr->flags & LNV_FS_WATCH_IGNORE_HIDDEN) != 0u;
    const bool recursive = (lr->flags & LNV_FS_WATCH_RECURSIVE) != 0u;
    const bool list = recursive || report;
    const bool empty = d->child == NULL;
    LnvFswLinDir_ *known;
    DIR *dir = NULL;
    struct stat sb;
    bool got_stat = false;
    int wd, err = 0, read_err = 0;
    bool more = false;

    if (!lnv_fsw_lin_full_path_(lr, d, full) || !lnv_fsw_lin_rel_path_(d, rel, &rel_len)) return LNV_ERR_ACCESS_DENIED;
    lnv_fsw_lin_unlock_(w, shared);
    if (shared && w->test.on_list != NULL) w->test.on_list(w->test.on_list_user);
    wd = lnv_fsw_lin_add_watch_(w, fd, full);
    if (wd < 0) {
        err = errno;
    } else {
        got_stat = (lstat(full, &sb) == 0 && S_ISDIR(sb.st_mode));
        if (list) {
            if (shared && w->test.on_list != NULL) w->test.on_list(w->test.on_list_user);
            dir = opendir(full);
            err = dir == NULL ? errno : 0;
            if (dir != NULL) more = lnv_fsw_lin_read_names_(w, dir, full, names, &used, &read_err);
            if (shared && w->test.on_list != NULL) w->test.on_list(w->test.on_list_user);
        }
    }
    if (!lnv_fsw_lin_relock_(w, shared, lr, id)) {
        if (dir != NULL) closedir(dir);
        return LNV_ERR_CANCELLED;
    }
    if (wd < 0) return lnv_fsw_lin_dir_errno_(lr, d, err);

    known = lnv_fsw_lin_find_wd_(lr, wd);
    if (known != NULL && known != d) {
        char other[LNV_FSW_MAX_PATH_BYTES_ + 1u];
        if (dir != NULL) closedir(dir);
        /* A second way to a directory that is still where it was (bind mount): it can only be watched once. */
        if (lnv_fsw_lin_full_path_(lr, known, other) && lnv_fsw_lin_same_dir_(full, other)) {
            return LNV_ERR_ACCESS_DENIED;
        }
        if (lnv_fsw_lin_within_(d, known)) return LNV_ERR_IO;
        /* The place where it was may be about to move here, without it as far as the tree knows. */
        known->parent->lost = lr->round;
        lr->opened = lr->round;
        lnv_fsw_lin_forget_(w, lr, known, report, now_ns);
        /* What has changed since the names were read is only known to the watch that has just been removed. So `d` has
         * no watch yet, and everything is done once more. */
        return LNV_OK;
    }
    d->wd = wd;
    if (got_stat) {
        d->dev = sb.st_dev;
        d->ino = sb.st_ino;
        d->has_id = true;
    }
    d->round = lr->round;
    lr->opened = lr->round;
    if (known == NULL && !lnv_fsw_lin_hash_wd_(w, lr, d)) {
        d->wd = -1;
        (void)inotify_rm_watch(fd, wd);
        if (dir != NULL) closedir(dir);
        return LNV_ERR_OUT_OF_MEMORY;
    }
    if (d->announce) {
        d->announce = false;
        if (report) {
            (void)lnv_fsw_push_event_locked_(w, id, LNV_FS_WATCH_CREATED, 1u, false, rel, rel_len, NULL, 0u, now_ns);
        }
    }
    if (!list) return LNV_OK;
    if (dir == NULL) {
        LnvResult res = lnv_fsw_lin_dir_errno_(lr, d, err);
        lnv_fsw_lin_unwatch_(lr, d);
        return res == LNV_ERR_LIMIT_EXCEEDED ? LNV_ERR_IO : res; /* of file handles, not of watches */
    }
    for (;;) {
        size_t at = 0u;
        while (at < used) {
            const bool is_dir = names[at] != 0u;
            const char *name = (const char *)names + at + 1u;
            const size_t name_len = strlen(name);
            size_t len = rel_len;
            at += name_len + 2u;
            if (skip_hidden && name[0] == '.') continue;
            if (!lnv_fsw_lin_append_name_(rel, &len, name, name_len)) {
                lnv_fsw_note_bad_name_(w);
                continue;
            }
            if (report) {
                (void)lnv_fsw_push_event_locked_(w, id, LNV_FS_WATCH_CREATED, is_dir ? 1u : 0u, false,
                                                 rel, len, NULL, 0u, now_ns);
            }
            if (is_dir && recursive && (empty || lnv_fsw_lin_find_child_(d, name, name_len) == NULL) &&
                lnv_fsw_lin_new_dir_(w, lr, d, name, name_len) == NULL) {
                closedir(dir);
                return LNV_ERR_OUT_OF_MEMORY;
            }
        }
        if (read_err != 0) {
            if (lr->list_errors < LNV_FSW_LIN_MAX_LIST_ERRORS_) {
                lr->list_errors++;
                if (!lr->rebuilding) lnv_fsw_mark_overflow_locked_(w, id);
            }
            break;
        }
        if (!more) {
            lr->list_errors = 0u;
            break;
        }
        lnv_fsw_lin_unlock_(w, shared);
        more = lnv_fsw_lin_read_names_(w, dir, full, names, &used, &read_err);
        if (!lnv_fsw_lin_relock_(w, shared, lr, id)) {
            closedir(dir);
            return LNV_ERR_CANCELLED;
        }
    }
    closedir(dir);
    return LNV_OK;
}

/* Takes the first directory of the list that was not tried in this pass. *out_done: there is none. */
static LnvResult lnv_fsw_lin_open_next_(LnvFsWatch *w, LnvFswLinRoot_ *lr, bool report, bool shared, uint8_t *names,
                                        int64_t now_ns, bool *out_done)
{
    LnvFswLinDir_ *d = lr->todo_head;
    const bool is_top = d == lr->top;
    LnvResult res;
    *out_done = d == NULL || d->tried == lr->pass;
    if (*out_done) return LNV_OK;
    d->tried = lr->pass;
    res = lnv_fsw_lin_open_dir_(w, lr, d, report, shared, names, now_ns);
    if (res == LNV_ERR_CANCELLED) return res;
    if (res == LNV_OK && d->wd < 0) {
        --d->tried;
        return LNV_OK;
    }
    if (res == LNV_ERR_NOT_FOUND && !is_top) {
        lnv_fsw_lin_todo_add_(lr, d);            /* behind the others, until an event says where it went */
        return LNV_OK;
    }
    if (res == LNV_OK) lnv_fsw_lin_todo_remove_(lr, d);
    if (is_top || (res != LNV_ERR_ACCESS_DENIED && res != LNV_ERR_LIMIT_EXCEEDED)) return res;
    lnv_fsw_lin_todo_remove_(lr, d);
    lr->skipped = true;
    if (res == LNV_ERR_LIMIT_EXCEEDED) return res;
    if (d->announce) {                           /* it cannot be opened, but it is there */
        char rel[LNV_FSW_MAX_PATH_BYTES_ + 1u];
        size_t rel_len = 0u;
        d->announce = false;
        if (report && lnv_fsw_lin_rel_path_(d, rel, &rel_len)) {
            (void)lnv_fsw_push_event_locked_(w, lr->id, LNV_FS_WATCH_CREATED, 1u, false, rel, rel_len, NULL, 0u,
                                             now_ns);
        }
    }
    return LNV_OK;
}

/* ==== Roots ================================================================================= */

/* `later` = the worker closes the instance when it has given up the lock. */
static void lnv_fsw_lin_clear_root_(LnvFsWatch *w, LnvFswLinRoot_ *lr, LnvFswLinState_ *later)
{
    /* Closing the instance removes all of its watches at once. */
    if (lr->fd >= 0) {
        if (later != NULL && later->closing_count < LNV_FSW_LIN_MAX_CLOSING_) {
            later->closing[later->closing_count++] = lr->fd;
        } else {
            close(lr->fd);
        }
    }
    lr->fd = -1;
    lr->parent_wd = -1;
    lr->anc_count = 0u;
    lr->has_root_id = false;
    lr->has_last_moved_to = false;
    lr->recent_move_count = 0u;
    lr->recent_move_next = 0u;
    if (lr->top != NULL) lnv_fsw_lin_drop_(w, lr, lr->top, true);
    lr->top = NULL;
    lr->move_open = false;
    lr->move_after_moved_to = false;
    lr->todo_ready = false;
    lr->readable = false;
    lr->reads = 0u;
}

static void lnv_fsw_lin_free_root_(LnvFsWatch *w, LnvFswLinRoot_ *lr)
{
    lnv_fsw_lin_clear_root_(w, lr, NULL);
    if (lr->anc_wds != NULL) {
        lnv_free(w->alloc, lr->anc_wds, (size_t)lr->anc_cap * sizeof(int), LNV_ALIGNOF(int));
    }
    if (lr->buckets != NULL) {
        lnv_free(w->alloc, lr->buckets, (size_t)lr->bucket_count * sizeof(*lr->buckets), LNV_ALIGNOF(LnvFswLinDir_ *));
    }
    lnv_free(w->alloc, lr, sizeof(LnvFswLinRoot_), LNV_ALIGNOF(LnvFswLinRoot_));
}

/* The worker frees it. */
static void lnv_fsw_lin_retire_root_locked_(LnvFsWatch *w, LnvFswRoot_ *root)
{
    LnvFswLinState_ *st = (LnvFswLinState_ *)w->be;
    LnvFswLinRoot_ *lr = (LnvFswLinRoot_ *)root->be_root;
    root->be_root = NULL;
    if (lr == NULL) return;
    lr->next_dead = st->dead;
    st->dead = lr;
}

/* Opens an instance with nothing but the root on the list. */
static LnvResult lnv_fsw_lin_start_root_(LnvFsWatch *w, LnvFswLinRoot_ *lr)
{
    lr->fd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
    if (lr->fd < 0) return lnv_fsw_lin_map_errno_(errno);
    lr->round++;
    lr->pass++;
    lr->top = lnv_fsw_lin_new_dir_(w, lr, NULL, "", 0u);
    return lr->top != NULL ? LNV_OK : LNV_ERR_OUT_OF_MEMORY;
}

static void lnv_fsw_lin_root_gone_(LnvFsWatch *w, LnvFswRoot_ *root)
{
    lnv_fsw_lin_retire_root_locked_(w, root);
    lnv_fsw_mark_root_gone_locked_(w, root->id);
}

/* Events were lost or could not be kept: starts over with a new instance. What is still queued in the old one is
 * dropped with it. The application gets an OVERFLOW now, and another one when everything is watched again: only what it
 * reads after that moment is certain to be followed by events. It gets none in between, however often this fails,
 * because it would read the folder in vain. */
static void lnv_fsw_lin_rebuild_(LnvFsWatch *w, LnvFswRoot_ *root, int64_t retry_ns)
{
    LnvFswLinRoot_ *lr = (LnvFswLinRoot_ *)root->be_root;
    if (!lr->rebuilding) lnv_fsw_mark_overflow_locked_(w, root->id);
    lnv_fsw_lin_clear_root_(w, lr, (LnvFswLinState_ *)w->be);
    lr->rebuilding = true;
    lr->retry_ns = retry_ns;
}

/* The worker has closed the old instance by now. Until then its watches count, and there might not be enough for
 * both. */
static void lnv_fsw_lin_restart_(LnvFsWatch *w, LnvFswLinRoot_ *lr, int64_t now_ns)
{
    lr->retry_ns = 0;
    lr->skipped = false;
    lr->recent_move_count = 0u;
    lr->recent_move_next = 0u;
    lr->has_last_moved_to = false;
    if (lnv_fsw_lin_start_root_(w, lr) != LNV_OK) {
        lnv_fsw_lin_clear_root_(w, lr, (LnvFswLinState_ *)w->be);
        lr->retry_ns = now_ns + LNV_FSW_LIN_RETRY_NS_;
    }
}

static void lnv_fsw_lin_fail_(LnvFsWatch *w, LnvFswRoot_ *root, LnvResult res, int64_t now_ns)
{
    LnvFswLinRoot_ *lr = (LnvFswLinRoot_ *)root->be_root;
    if (res == LNV_ERR_NOT_FOUND || res == LNV_ERR_ACCESS_DENIED) { /* only returned for the root itself */
        lnv_fsw_lin_root_gone_(w, root);
        return;
    }
    if (res == LNV_ERR_LIMIT_EXCEEDED && !(lr->todo_head != NULL && lr->todo_head == lr->top)) {
        /* No more watches: this directory stays without one, everything else goes on. */
        if (!lr->rebuilding) lnv_fsw_mark_overflow_locked_(w, root->id);
        return;
    }
    lnv_fsw_lin_rebuild_(w, root, now_ns + LNV_FSW_LIN_RETRY_NS_);
}

/* ==== Process inotify events ================================================================ */

/* The IN_MOVED_FROM stays alone: moved out of the root, or into a directory that is not watched yet.
 * Returns false if an outside RENAME_EXCHANGE was detected and the root is rebuilding (KI-390 #1). */
static bool lnv_fsw_lin_close_move_(LnvFsWatch *w, LnvFswRoot_ *root, LnvFswLinRoot_ *lr, int64_t now_ns)
{
    bool after_to;
    if (!lr->move_open) return true;
    lr->move_open = false;
    after_to = lr->move_after_moved_to;
    lr->move_after_moved_to = false;
    if (after_to) {
        char full[LNV_FSW_MAX_PATH_BYTES_ + 1u];
        size_t len = lr->path_len;
        struct stat sb;
        memcpy(full, lr->path, len + 1u);
        if (lnv_fsw_lin_append_name_(full, &len, lr->move_path, lr->move_len) && lstat(full, &sb) == 0) {
            /* IN_MOVED_TO x followed by unpaired IN_MOVED_FROM x while x still exists on disk:
             * kernel reported outside RENAME_EXCHANGE in reverse order; rebuild and signal OVERFLOW. */
            lr->move_dir = NULL;
            lnv_fsw_lin_rebuild_(w, root, now_ns);
            return false;
        }
    }
    if (lr->move_known) {
        (void)lnv_fsw_push_event_locked_(w, lr->id, LNV_FS_WATCH_REMOVED, lr->move_is_dir ? 1u : 0u, false,
                                         lr->move_path, lr->move_len, NULL, 0u, now_ns);
    }
    if (lr->move_dir != NULL) lnv_fsw_lin_drop_(w, lr, lr->move_dir, true);
    lr->move_dir = NULL;
    return true;
}

/* Something arrived at the name of `d`: is that history, because `d` was listed after it, or will be? If `d` was listed
 * before, it has been replaced, and the system may not say so for a long time: not while a program has it open. */
static bool lnv_fsw_lin_is_history_(const LnvFswLinRoot_ *lr, const LnvFswLinDir_ *d)
{
    char full[LNV_FSW_MAX_PATH_BYTES_ + 1u];
    int wd;
    if (d->todo) return true;
    if (!lnv_fsw_lin_newer_(lr, d) || !lnv_fsw_lin_full_path_(lr, d, full)) return false;
    wd = inotify_add_watch(lr->fd, full, LNV_FSW_LIN_MASK_); /* the same number for the same directory */
    if (wd == d->wd) return true;
    if (wd >= 0 && lnv_fsw_lin_find_wd_(lr, wd) == NULL) (void)inotify_rm_watch(lr->fd, wd);
    return false;
}

/* A directory arrived at `rel`. False if there is no memory. */
static bool lnv_fsw_lin_arrive_(LnvFsWatch *w, LnvFswLinRoot_ *lr, LnvFswLinDir_ *parent, LnvFswLinDir_ *there,
                                const char *name, size_t name_len, const char *rel, size_t rel_len, bool hidden,
                                int64_t now_ns)
{
    if (there != NULL) {
        if (lnv_fsw_lin_is_history_(lr, there)) return true;
        lnv_fsw_lin_forget_(w, lr, there, true, now_ns);                  /* an empty directory was replaced */
    }
    (void)lnv_fsw_push_event_locked_(w, lr->id, LNV_FS_WATCH_CREATED, 1u, hidden, rel, rel_len, NULL, 0u, now_ns);
    if ((lr->flags & LNV_FS_WATCH_RECURSIVE) == 0u) return true;
    if (hidden && (lr->flags & LNV_FS_WATCH_IGNORE_HIDDEN) != 0u) return true;
    return lnv_fsw_lin_new_dir_(w, lr, parent, name, name_len) != NULL;
}

/* renameat2(RENAME_EXCHANGE), "mv --exchange", comes as two renames, "a to b" and "b to a", as if nothing had happened
 * in the end. Keeping a small window of recent renames also catches exchanges separated by an unrelated rename (KI-390 #2). */
static bool lnv_fsw_lin_is_exchange_(LnvFswLinRoot_ *lr, const LnvFswLinDir_ *there, const char *rel, size_t rel_len)
{
    const uint64_t from = lnv_hash_bytes(lr->move_path, lr->move_len, 1u), to = lnv_hash_bytes(rel, rel_len, 1u);
    bool back = false, certain = false;
    uint32_t i, slot;
    char full[LNV_FSW_MAX_PATH_BYTES_ + 1u];
    size_t len = lr->path_len;
    struct stat sb;

    for (i = 0u; i < lr->recent_move_count; ++i) {
        if (from == lr->recent_moves[i].to && to == lr->recent_moves[i].from) {
            back = true;
            if (lr->recent_moves[i].is_dir != lr->move_is_dir || lr->recent_moves[i].replaced) {
                certain = true;
            }
            break;
        }
    }
    slot = lr->recent_move_next;
    lr->recent_moves[slot].from = from;
    lr->recent_moves[slot].to = to;
    lr->recent_moves[slot].is_dir = lr->move_is_dir;
    lr->recent_moves[slot].replaced = lr->move_is_dir && there != NULL;
    lr->recent_move_next = (slot + 1u) % LNV_FSW_LIN_RECENT_MOVES_;
    if (lr->recent_move_count < LNV_FSW_LIN_RECENT_MOVES_) lr->recent_move_count++;

    if (!back || certain) return back;
    /* Otherwise the old name is still in use. If it is not any more, the next events say what became of it. */
    memcpy(full, lr->path, len + 1u);
    return !lnv_fsw_lin_append_name_(full, &len, lr->move_path, lr->move_len) || lstat(full, &sb) == 0;
}

/* The two halves of a rename inside the root. False if the tree has to be built again. */
static bool lnv_fsw_lin_finish_move_(LnvFsWatch *w, LnvFswLinRoot_ *lr, LnvFswLinDir_ *parent, LnvFswLinDir_ *there,
                                     const char *name, size_t name_len, const char *rel, size_t rel_len, bool hidden,
                                     int64_t now_ns)
{
    LnvFswLinDir_ *d = lr->move_dir;
    const bool known = lr->move_known;
    const LnvFsWatchFlags flags = lr->flags;
    bool sure;

    lr->move_open = false;
    lr->move_after_moved_to = false;
    lr->move_dir = NULL;
    if (lnv_fsw_lin_is_exchange_(lr, there, rel, rel_len)) return false;
    /* Not possible on a disk, so the tree would be wrong. Nodes below `d`, or `d` itself, are freed from here on. */
    if (d != NULL && (lnv_fsw_lin_within_(parent, d) || (there != NULL && lnv_fsw_lin_within_(d, there)))) return false;
    if (there != NULL && (lr->move_is_dir ? lnv_fsw_lin_is_history_(lr, there) : lnv_fsw_lin_newer_(lr, there))) {
        /* The name was listed after this rename already, and is a directory now. Only the old name is news. */
        if (known) {
            (void)lnv_fsw_push_event_locked_(w, lr->id, LNV_FS_WATCH_REMOVED, lr->move_is_dir ? 1u : 0u, false,
                                             lr->move_path, lr->move_len, NULL, 0u, now_ns);
        }
        if (d != NULL) lnv_fsw_lin_drop_(w, lr, d, true);
        return true;
    }
    if (!lr->move_is_dir) {
        if (there != NULL) return false; /* a file cannot replace a directory */
        if (known) {
            (void)lnv_fsw_push_event_locked_(w, lr->id, LNV_FS_WATCH_RENAMED, 0u, hidden, rel, rel_len,
                                             lr->move_path, lr->move_len, now_ns);
        }
        /* Always to be read again. If another file was moved to the same name right after this one, the kernel has
         * dropped that event as a repetition (KI-370). And the application may never have heard of the old name, if it
         * was in a new directory, and was too late to read the file under the name it had in between. */
        (void)lnv_fsw_push_event_locked_(w, lr->id, LNV_FS_WATCH_MODIFIED, 0u, hidden, rel, rel_len, NULL, 0u, now_ns);
        return true;
    }
    if (there != NULL) lnv_fsw_lin_forget_(w, lr, there, true, now_ns); /* an empty directory was replaced */

    if ((flags & LNV_FS_WATCH_RECURSIVE) == 0u) {
        (void)lnv_fsw_push_event_locked_(w, lr->id, LNV_FS_WATCH_RENAMED, 1u, hidden,
                                         rel, rel_len, lr->move_path, lr->move_len, now_ns);
        return true;
    }
    sure = d != NULL && lnv_fsw_lin_settled_(lr, d);
    if (lnv_fsw_push_event_locked_(w, lr->id, LNV_FS_WATCH_RENAMED | (sure ? 0u : LNV_FSW_UNSURE_), 1u, hidden,
                                   rel, rel_len, lr->move_path, lr->move_len, now_ns)) {
        if (d != NULL) lnv_fsw_lin_drop_(w, lr, d, true);
        return lnv_fsw_lin_new_dir_(w, lr, parent, name, name_len) != NULL;
    }
    if (hidden && (flags & LNV_FS_WATCH_IGNORE_HIDDEN) != 0u) {
        if (d != NULL) lnv_fsw_lin_drop_(w, lr, d, true);
        return true;
    }
    return d == NULL || lnv_fsw_lin_relink_(w, d, parent, name, name_len);
}

/* Returns false if the root is gone or was started over: the rest of the buffer is void. */
static bool lnv_fsw_lin_process_event_(LnvFsWatch *w, LnvFswRoot_ *root, const struct inotify_event *ev, int64_t now_ns)
{
    LnvFswLinRoot_ *lr = (LnvFswLinRoot_ *)root->be_root;
    const uint32_t mask = ev->mask;
    const uint32_t is_dir = (mask & IN_ISDIR) != 0u ? 1u : 0u;
    char rel[LNV_FSW_MAX_PATH_BYTES_ + 1u];
    size_t rel_len = 0u, name_len;
    LnvFswLinDir_ *dir, *there = NULL;
    bool pair, hidden, ok = true;

    if ((mask & IN_Q_OVERFLOW) != 0u) {
        lnv_fsw_lin_rebuild_(w, root, now_ns);
        return false;
    }
    /* Ancestor and immediate-parent watches (KI-371) are handled before subtree move/wd checks. */
    if (lr->parent_wd >= 0 && ev->wd == lr->parent_wd) {
        bool check_root = (mask & (IN_MOVE_SELF | IN_DELETE_SELF | IN_UNMOUNT | IN_IGNORED)) != 0u;
        if (!check_root && (mask & (IN_DELETE | IN_MOVED_TO)) != 0u &&
            (mask & IN_ISDIR) != 0u && ev->len > 0u && lr->root_base != NULL) {
            size_t nlen = strnlen(ev->name, (size_t)ev->len);
            if (nlen == lr->root_base_len && memcmp(ev->name, lr->root_base, nlen) == 0) check_root = true;
        }
        if (check_root && !lnv_fsw_lin_root_still_same_(lr)) {
            lnv_fsw_lin_root_gone_(w, root);
            return false;
        }
        return true;
    }
    if (lnv_fsw_lin_is_anc_wd_(lr, ev->wd)) {
        if ((mask & (IN_MOVE_SELF | IN_DELETE_SELF | IN_UNMOUNT | IN_IGNORED)) != 0u &&
            !lnv_fsw_lin_root_still_same_(lr)) {
            lnv_fsw_lin_root_gone_(w, root);
            return false;
        }
        return true;
    }
    if (lnv_fsw_lin_find_wd_(lr, ev->wd) == NULL) return true;

    /* What left its place without arriving anywhere is gone before anything else happens. */
    pair = lr->move_open && (mask & IN_MOVED_TO) != 0u && ev->cookie == lr->move_cookie;
    if (!pair && !lnv_fsw_lin_close_move_(w, root, lr, now_ns)) return false;
    dir = lnv_fsw_lin_find_wd_(lr, ev->wd);
    if (dir == NULL) return true;

    if (dir == lr->top && (mask & (IN_DELETE_SELF | IN_MOVE_SELF | IN_UNMOUNT | IN_IGNORED)) != 0u) {
        lnv_fsw_lin_root_gone_(w, root);
        return false;
    }
    if ((mask & (IN_DELETE_SELF | IN_UNMOUNT | IN_IGNORED)) != 0u) {
        /* The object is gone, but the name may be in use: another directory took its place, or a volume mounted
         * there was unmounted. */
        if (!lnv_fsw_lin_rel_path_(dir, rel, &rel_len)) {
            /* A moved subtree grew past LNV_FSW_MAX_PATH_BYTES_: we cannot emit a path event or re-watch it,
             * so still drop/unwatch the dead subtree to prevent leaking nodes/wds and report OVERFLOW. */
            lnv_fsw_lin_drop_(w, lr, dir, true);
            lnv_fsw_mark_overflow_locked_(w, lr->id);
            return true;
        }
        (void)lnv_fsw_push_event_locked_(w, lr->id, LNV_FS_WATCH_REMOVED, 1u, false, rel, rel_len, NULL, 0u, now_ns);
        lnv_fsw_lin_drop_(w, lr, dir, false);
        lnv_fsw_lin_unwatch_(lr, dir);
        dir->announce = true;
        lnv_fsw_lin_todo_add_(lr, dir);
        return true;
    }
    if (ev->len == 0u || ev->name[0] == '\0') {
        /* About the directory itself. Its parent reports that too, but nobody does for the root. */
        if ((mask & IN_ATTRIB) != 0u) lnv_fsw_lin_retry_below_(lr, dir);
        return true;
    }

    name_len = strnlen(ev->name, (size_t)ev->len);
    if (!lnv_utf8_validate(ev->name, name_len, NULL) || !lnv_fsw_lin_rel_path_(dir, rel, &rel_len) ||
        !lnv_fsw_lin_append_name_(rel, &rel_len, ev->name, name_len)) {
        lnv_fsw_note_bad_name_(w);
        if (pair && !lnv_fsw_lin_close_move_(w, root, lr, now_ns)) return false; /* to a name that cannot be reported */
        return true;
    }
    hidden = ev->name[0] == '.';
    if (is_dir != 0u || lr->todo_head != NULL || lr->opened == lr->round) {
        there = lnv_fsw_lin_find_child_(dir, ev->name, name_len);
    }

    if ((mask & IN_MOVED_TO) != 0u && pair) {
        lr->has_last_moved_to = false;
        ok = lnv_fsw_lin_finish_move_(w, lr, dir, there, ev->name, name_len, rel, rel_len, hidden, now_ns);
    } else if (is_dir == 0u && there != NULL) {
        /* The name is a directory by now, which was listed after this happened. */
        if ((mask & IN_MOVED_FROM) != 0u) {
            lr->move_open = true;
            lr->move_is_dir = false;
            lr->move_known = false;
            lr->move_after_moved_to = lr->has_last_moved_to &&
                                      lnv_hash_bytes(rel, rel_len, 1u) == lr->last_moved_to_hash;
            lr->has_last_moved_to = false;
            lr->move_cookie = ev->cookie;
            lr->move_ns = now_ns;
            lr->move_dir = NULL;
            lr->move_len = rel_len;
            memcpy(lr->move_path, rel, rel_len + 1u);
        } else {
            lr->has_last_moved_to = false;
        }
    } else if ((mask & IN_MOVED_FROM) != 0u) {
        lr->move_open = true;
        lr->move_is_dir = is_dir != 0u;
        lr->move_known = true;
        lr->move_after_moved_to = lr->has_last_moved_to &&
                                  lnv_hash_bytes(rel, rel_len, 1u) == lr->last_moved_to_hash;
        lr->has_last_moved_to = false;
        lr->move_cookie = ev->cookie;
        lr->move_ns = now_ns;
        lr->move_dir = there;
        lr->move_len = rel_len;
        memcpy(lr->move_path, rel, rel_len + 1u);
    } else if ((mask & (IN_CREATE | IN_MOVED_TO)) != 0u && is_dir != 0u) {
        if ((mask & IN_MOVED_TO) != 0u) {
            lr->last_moved_to_hash = lnv_hash_bytes(rel, rel_len, 1u);
            lr->has_last_moved_to = true;
        } else {
            lr->has_last_moved_to = false;
        }
        ok = lnv_fsw_lin_arrive_(w, lr, dir, there, ev->name, name_len, rel, rel_len, hidden, now_ns);
    } else if ((mask & IN_DELETE) != 0u) {
        lr->has_last_moved_to = false;
        (void)lnv_fsw_push_event_locked_(w, lr->id, LNV_FS_WATCH_REMOVED, is_dir, hidden, rel, rel_len, NULL, 0u,
                                         now_ns);
        if (there != NULL) lnv_fsw_lin_drop_(w, lr, there, true);
    } else {
        /* A file that was moved in may have replaced one, so it is MODIFIED. */
        LnvFsWatchKind kind = 0u;
        if ((mask & IN_MOVED_TO) != 0u) {
            lr->last_moved_to_hash = lnv_hash_bytes(rel, rel_len, 1u);
            lr->has_last_moved_to = true;
        } else {
            lr->has_last_moved_to = false;
        }
        if ((mask & IN_CREATE) != 0u) kind = LNV_FS_WATCH_CREATED;
        else if ((mask & (IN_MOVED_TO | IN_MODIFY | IN_CLOSE_WRITE)) != 0u) kind = LNV_FS_WATCH_MODIFIED;
        else if ((mask & IN_ATTRIB) != 0u) kind = LNV_FS_WATCH_ATTR;
        if (kind != 0u) {
            (void)lnv_fsw_push_event_locked_(w, lr->id, kind, is_dir, hidden, rel, rel_len, NULL, 0u, now_ns);
        }
        if ((mask & IN_ATTRIB) != 0u && there != NULL) lnv_fsw_lin_retry_below_(lr, there);
    }
    if (!ok) {
        lnv_fsw_lin_rebuild_(w, root, now_ns);
        return false;
    }
    lr->todo_ready = lr->todo_head != NULL;
    return true;
}

/* ==== Worker thread ========================================================================= */

/* Re-reads /proc/self/mountinfo to EOF (clearing POLLPRI) and re-lists any watched directory whose
 * underlying device/inode changed due to a mount (KI-371). Performs all lstat calls outside w->mu
 * and re-verifies root/directory identity under lock afterwards so slow mounts never block poll() (KI-2404). */
static void lnv_fsw_lin_check_mountinfo_(LnvFsWatch *w, LnvFswLinState_ *st)
{
    char chunk[4096];
    char line[LNV_FSW_MAX_PATH_BYTES_ + 1024u];
    bool root_checked[LNV_FS_WATCH_MAX_ROOTS];
    size_t line_len = 0u;
    bool line_overflow = false;
    ssize_t n;
    int64_t now_ns = lnv_time_now_ns();

    if (st->mountinfo_fd < 0) return;
    if (lseek(st->mountinfo_fd, 0, SEEK_SET) < 0) return;
    memset(root_checked, 0, sizeof(root_checked));
    for (;;) {
        size_t ci;
        n = read(st->mountinfo_fd, chunk, sizeof(chunk));
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        for (ci = 0u; ci < (size_t)n; ++ci) {
            char ch = chunk[ci];
            if (ch == '\n') {
                if (!line_overflow && line_len > 0u) {
                    /* Field 5 (0-indexed field 4) is the mount point path. */
                    size_t pos = 0u, f = 0u, f_start = 0u, f_end = 0u;
                    line[line_len] = '\0';
                    while (pos < line_len && f <= 4u) {
                        while (pos < line_len && line[pos] == ' ') pos++;
                        f_start = pos;
                        while (pos < line_len && line[pos] != ' ') pos++;
                        f_end = pos;
                        f++;
                    }
                    if (f == 5u && f_end > f_start) {
                        char mp[LNV_FSW_MAX_PATH_BYTES_ + 1u];
                        size_t mp_len = lnv_fsw_lin_unescape_mount_(line + f_start, f_end - f_start, mp, sizeof(mp));
                        if (mp_len > 0u && mp[0] == '/') {
                            uint32_t ri;
                            for (ri = 0u; ri < LNV_FS_WATCH_MAX_ROOTS; ++ri) {
                                LnvFsWatchId snap_id = 0u;
                                char check_path[LNV_FSW_MAX_PATH_BYTES_ + 1u];
                                char rel_copy[LNV_FSW_MAX_PATH_BYTES_ + 1u];
                                size_t rel_len = 0u;
                                dev_t expect_dev = 0;
                                ino_t expect_ino = 0;
                                bool check_root = false, check_sub = false, stopping = false;

                                lnv_mutex_lock(&w->mu);
                                stopping = w->stopping;
                                if (!stopping) {
                                    LnvFswRoot_ *root = &w->roots[ri];
                                    LnvFswLinRoot_ *lr = (LnvFswLinRoot_ *)root->be_root;
                                    if (lr != NULL && lr->fd >= 0 && lr->top != NULL) {
                                        /* The root itself, or a directory above it, which covers the root as well. */
                                        if (mp_len <= lr->path_len && memcmp(mp, lr->path, mp_len) == 0 &&
                                            (mp_len == lr->path_len || mp_len == 1u || lr->path[mp_len] == '/')) {
                                            if (!root_checked[ri] && lr->has_root_id &&
                                                lr->path_len <= LNV_FSW_MAX_PATH_BYTES_) {
                                                root_checked[ri] = true;
                                                snap_id = lr->id;
                                                memcpy(check_path, lr->path, lr->path_len + 1u);
                                                expect_dev = lr->root_dev;
                                                expect_ino = lr->root_ino;
                                                check_root = true;
                                            }
                                        } else if ((lr->flags & LNV_FS_WATCH_RECURSIVE) != 0u &&
                                                   mp_len > lr->path_len &&
                                                   memcmp(mp, lr->path, lr->path_len) == 0 &&
                                                   (lr->path_len == 1u || mp[lr->path_len] == '/')) {
                                            const char *rel = mp + (lr->path_len == 1u ? 1u : lr->path_len + 1u);
                                            LnvFswLinDir_ *d = lr->top;
                                            const char *p = rel;
                                            while (d != NULL && *p != '\0') {
                                                const char *sl = strchr(p, '/');
                                                size_t seg = sl != NULL ? (size_t)(sl - p) : strlen(p);
                                                if (seg > 0u) d = lnv_fsw_lin_find_child_(d, p, seg);
                                                p = sl != NULL ? sl + 1 : p + seg;
                                            }
                                            if (d != NULL && d != lr->top && d->has_id) {
                                                rel_len = strlen(rel);
                                                if (rel_len <= LNV_FSW_MAX_PATH_BYTES_) {
                                                    snap_id = lr->id;
                                                    memcpy(check_path, mp, mp_len + 1u);
                                                    memcpy(rel_copy, rel, rel_len + 1u);
                                                    expect_dev = d->dev;
                                                    expect_ino = d->ino;
                                                    check_sub = true;
                                                }
                                            }
                                        }
                                    }
                                }
                                lnv_mutex_unlock(&w->mu);
                                if (stopping) return;

                                if (check_root) {
                                    struct stat sb;
                                    int rc;
                                    if (w->test.on_mount_stat != NULL) {
                                        w->test.on_mount_stat(check_path, w->test.on_mount_stat_user);
                                    }
                                    rc = lstat(check_path, &sb);
                                    if (rc != 0 || !S_ISDIR(sb.st_mode) ||
                                        sb.st_dev != expect_dev || sb.st_ino != expect_ino) {
                                        lnv_mutex_lock(&w->mu);
                                        if (!w->stopping) {
                                            LnvFswRoot_ *root = lnv_fsw_find_root_locked_(w, snap_id);
                                            LnvFswLinRoot_ *lr = root != NULL ? (LnvFswLinRoot_ *)root->be_root : NULL;
                                            if (lr != NULL && lr->fd >= 0 && lr->top != NULL && lr->has_root_id &&
                                                lr->root_dev == expect_dev && lr->root_ino == expect_ino) {
                                                lnv_fsw_lin_root_gone_(w, root);
                                            }
                                        }
                                        lnv_mutex_unlock(&w->mu);
                                    }
                                } else if (check_sub) {
                                    struct stat sb;
                                    int rc;
                                    if (w->test.on_mount_stat != NULL) {
                                        w->test.on_mount_stat(check_path, w->test.on_mount_stat_user);
                                    }
                                    rc = lstat(check_path, &sb);
                                    if (rc == 0 && S_ISDIR(sb.st_mode) &&
                                        (sb.st_dev != expect_dev || sb.st_ino != expect_ino)) {
                                        lnv_mutex_lock(&w->mu);
                                        if (!w->stopping) {
                                            LnvFswRoot_ *root = lnv_fsw_find_root_locked_(w, snap_id);
                                            LnvFswLinRoot_ *lr = root != NULL ? (LnvFswLinRoot_ *)root->be_root : NULL;
                                            if (lr != NULL && lr->fd >= 0 && lr->top != NULL &&
                                                (lr->flags & LNV_FS_WATCH_RECURSIVE) != 0u) {
                                                LnvFswLinDir_ *d = lr->top;
                                                const char *p = rel_copy;
                                                while (d != NULL && *p != '\0') {
                                                    const char *sl = strchr(p, '/');
                                                    size_t seg = sl != NULL ? (size_t)(sl - p) : strlen(p);
                                                    if (seg > 0u) d = lnv_fsw_lin_find_child_(d, p, seg);
                                                    p = sl != NULL ? sl + 1 : p + seg;
                                                }
                                                if (d != NULL && d != lr->top && d->has_id &&
                                                    (sb.st_dev != d->dev || sb.st_ino != d->ino)) {
                                                    (void)lnv_fsw_push_event_locked_(w, lr->id, LNV_FS_WATCH_REMOVED,
                                                                                     1u, false, rel_copy, rel_len,
                                                                                     NULL, 0u, now_ns);
                                                    lnv_fsw_lin_drop_(w, lr, d, false);
                                                    lnv_fsw_lin_unwatch_(lr, d);
                                                    d->has_id = false;
                                                    d->announce = true;
                                                    d->tried = lr->pass - 1u;
                                                    lnv_fsw_lin_todo_add_(lr, d);
                                                }
                                            }
                                        }
                                        lnv_mutex_unlock(&w->mu);
                                    }
                                }
                            }
                        }
                    }
                }
                line_len = 0u;
                line_overflow = false;
            } else if (!line_overflow) {
                if (line_len + 1u < sizeof(line)) line[line_len++] = ch;
                else line_overflow = true;
            }
        }
    }
}

/* One step for one root: a read, a directory to be listed, or nothing to do. */
static bool lnv_fsw_lin_step_(LnvFsWatch *w, LnvFswLinState_ *st, LnvFswRoot_ *root)
{
    LnvFswLinRoot_ *lr = (LnvFswLinRoot_ *)root->be_root;
    int64_t now_ns = lnv_time_now_ns();

    if (lr->retry_ns != 0) {
        if (now_ns < lr->retry_ns || st->closing_count > 0u) return false;
        lnv_fsw_lin_restart_(w, lr, now_ns);
        return lr->retry_ns == 0;
    }
    if (lr->move_open && now_ns - lr->move_ns >= LNV_FSW_LIN_MOVE_WAIT_NS_) {
        if (!lnv_fsw_lin_close_move_(w, root, lr, now_ns)) return false;
    }

    if (lr->readable && lr->reads < LNV_FSW_LIN_MAX_READS_) {
        ssize_t got = read(lr->fd, st->buf, LNV_FSW_LIN_BUF_BYTES_);
        size_t off = 0u;
        if (got < 0 && errno == EINTR) return true;
        if (got <= 0) {
            /* Everything that happened before this moment is known. */
            lr->readable = false;
            lr->reads = 0u;
            lr->round++;
            if (!lr->move_open) {
                lr->has_last_moved_to = false;
                lr->recent_move_count = 0u;
                lr->recent_move_next = 0u;
            }
            return true;
        }
        lr->reads++;
        while ((size_t)got - off >= sizeof(struct inotify_event)) {
            const struct inotify_event *ev = (const struct inotify_event *)(const void *)(st->buf + off);
            size_t step = sizeof(struct inotify_event) + (size_t)ev->len;
            if (step > (size_t)got - off) break;
            if (!lnv_fsw_lin_process_event_(w, root, ev, now_ns)) break;
            off += step;
        }
        return true;
    }
    if (lr->todo_ready && !lr->move_open) {
        bool done = false;
        LnvResult res = lnv_fsw_lin_open_next_(w, lr, !lr->rebuilding, true, st->buf, now_ns, &done);
        if (res == LNV_ERR_CANCELLED) return false;
        if (res != LNV_OK) {
            lnv_fsw_lin_fail_(w, root, res, now_ns);
        } else if (done) {
            lr->todo_ready = false;
            lr->pass++;
            lr->readable = true; /* look at the queue again, so that what was listed is settled */
            lr->reads = 0u;
            if (lr->rebuilding) {
                lr->rebuilding = false;
                lnv_fsw_lin_watch_ancestors_(w, lr);
                if (!lnv_fsw_lin_root_still_same_(lr)) {
                    lnv_fsw_lin_root_gone_(w, root);
                    return false;
                }
                lnv_fsw_mark_overflow_locked_(w, root->id);
            }
        }
        return true;
    }
    if (lr->readable) {
        lr->reads = 0u;
        return true;
    }
    return false;
}

static void lnv_fsw_lin_worker_(void *user)
{
    LnvFsWatch *w = (LnvFsWatch *)user;
    LnvFswLinState_ *st = (LnvFswLinState_ *)w->be;
    struct pollfd pfds[LNV_FS_WATCH_MAX_ROOTS + 2u];
    LnvFsWatchId ids[LNV_FS_WATCH_MAX_ROOTS + 2u];

    for (;;) {
        int closing[LNV_FSW_LIN_MAX_CLOSING_];
        uint32_t closing_count;
        LnvFswLinRoot_ *dead;
        uint32_t i, seq = 0u;
        nfds_t n = 1u;
        int mi_slot = -1;
        int64_t now_ns, wait_ns;
        int timeout_ms, pr;
        bool wake, barrier, wait_for_move = false;

        if (lnv_atomic_exchange_u32(&st->mountinfo_dirty, 0u, LNV_ORDER_ACQ_REL) != 0u) {
            lnv_fsw_lin_check_mountinfo_(w, st);
        }

        lnv_mutex_lock(&w->mu);
        barrier = lnv_fsw_barrier_wanted_locked_(w, &seq);
        for (i = 0; i < LNV_FS_WATCH_MAX_ROOTS; ++i) {
            LnvFswRoot_ *root = &w->roots[i];
            LnvFswLinRoot_ *lr = (LnvFswLinRoot_ *)root->be_root;
            if (lr != NULL && barrier) lr->readable = lr->fd >= 0;
            /* The lock is given up after every step, so that poll() of the application never waits for long. */
            while (!w->stopping && root->be_root != NULL && root->be_root == lr && lnv_fsw_lin_step_(w, st, root)) {
                bool announce = lnv_fsw_prepare_wake_locked_(w, lnv_time_now_ns());
                lnv_mutex_unlock(&w->mu);
                if (announce) lnv_fsw_invoke_wake_(w);
                lnv_mutex_lock(&w->mu);
            }
        }
        if (w->stopping) {
            lnv_mutex_unlock(&w->mu);
            break;
        }
        now_ns = lnv_time_now_ns();
        wake = lnv_fsw_prepare_wake_locked_(w, now_ns);
        wait_ns = lnv_fsw_next_worker_wait_ns_locked_(w, now_ns);
        pfds[0].fd = st->wake_efd;
        pfds[0].events = POLLIN;
        pfds[0].revents = 0;
        ids[0] = 0u;
        if (st->mountinfo_fd >= 0) {
            mi_slot = (int)n;
            pfds[n].fd = st->mountinfo_fd;
            pfds[n].events = POLLPRI;
            pfds[n].revents = 0;
            ids[n] = 0u;
            n++;
        }
        for (i = 0; i < LNV_FS_WATCH_MAX_ROOTS; ++i) {
            const LnvFswLinRoot_ *lr = (const LnvFswLinRoot_ *)w->roots[i].be_root;
            int64_t left = -1;
            if (lr == NULL) continue;
            if (lr->move_open) {
                left = lr->move_ns + LNV_FSW_LIN_MOVE_WAIT_NS_ - now_ns;
                wait_for_move = true;
            }
            if (lr->retry_ns != 0) left = lr->retry_ns - now_ns;
            if (lr->move_open || lr->retry_ns != 0) {
                if (left < 0) left = 0;
                if (wait_ns < 0 || left < wait_ns) wait_ns = left;
            }
            if (lr->fd < 0) continue;
            pfds[n].fd = lr->fd;
            pfds[n].events = POLLIN;
            pfds[n].revents = 0;
            ids[n] = lr->id;
            n++;
        }
        /* Every queue was found empty after the number was read. */
        if (barrier && !wait_for_move) (void)lnv_fsw_barrier_reached_locked_(w, seq);
        closing_count = st->closing_count;
        memcpy(closing, st->closing, sizeof(closing));
        st->closing_count = 0u;
        dead = st->dead;
        st->dead = NULL;
        lnv_mutex_unlock(&w->mu);

        lnv_fsw_log_pending_(w);
        if (wake) lnv_fsw_invoke_wake_(w);
        for (i = 0; i < closing_count; ++i) close(closing[i]);
        while (dead != NULL) {
            LnvFswLinRoot_ *next = dead->next_dead;
            lnv_fsw_lin_free_root_(w, dead);
            dead = next;
        }

        if (wait_ns < 0) {
            timeout_ms = -1;
        } else {
            int64_t ms = (wait_ns + LNV_NS_PER_MS - 1ll) / LNV_NS_PER_MS;
            timeout_ms = ms > INT_MAX ? INT_MAX : (int)ms;
        }
        pr = poll(pfds, n, timeout_ms);
        (void)lnv_atomic_fetch_add_u64(&w->worker_wake_count, 1u, LNV_ORDER_RELAXED);
        if (pr <= 0) continue;
        if ((pfds[0].revents & POLLIN) != 0) lnv_fsw_lin_drain_efd_(st->wake_efd);
        if (mi_slot >= 0 && (pfds[mi_slot].revents & (POLLPRI | POLLERR)) != 0) {
            lnv_atomic_store_u32(&st->mountinfo_dirty, 1u, LNV_ORDER_RELEASE);
        }
        lnv_mutex_lock(&w->mu);
        for (i = 1u; i < (uint32_t)n; ++i) {
            LnvFswRoot_ *root;
            if (ids[i] == 0u) continue;
            root = lnv_fsw_find_root_locked_(w, ids[i]);
            if (pfds[i].revents != 0 && root != NULL && root->be_root != NULL) {
                ((LnvFswLinRoot_ *)root->be_root)->readable = true;
            }
        }
        lnv_mutex_unlock(&w->mu);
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
    st->wake_efd = -1;
    st->mountinfo_fd = -1;
    w->be = st;
    w->has_renames = true;
    return LNV_OK;
}

void lnv_fsw_be_destroy_(LnvFsWatch *w)
{
    LnvFswLinState_ *st = (LnvFswLinState_ *)w->be;
    uint32_t i;
    if (st == NULL) return;

    if (st->thread_started) {
        lnv_fsw_lin_signal_efd_(st->wake_efd);
        lnv_thread_join(st->thread);
    }
    for (i = 0; i < st->closing_count; ++i) close(st->closing[i]);
    for (i = 0; i < LNV_FS_WATCH_MAX_ROOTS; ++i) lnv_fsw_lin_retire_root_locked_(w, &w->roots[i]);
    while (st->dead != NULL) {
        LnvFswLinRoot_ *next = st->dead->next_dead;
        lnv_fsw_lin_free_root_(w, st->dead);
        st->dead = next;
    }
    if (st->buf != NULL) lnv_free(w->alloc, st->buf, LNV_FSW_LIN_BUF_BYTES_, 8u);
    if (st->mountinfo_fd >= 0) close(st->mountinfo_fd);
    if (st->wake_efd >= 0) close(st->wake_efd);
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
    LnvFswLinRoot_ *lr;
    LnvResult res;
    uint8_t *names;
    bool done = false;

    if (st->wake_efd < 0) {
        st->wake_efd = eventfd(0u, EFD_NONBLOCK | EFD_CLOEXEC);
        if (st->wake_efd < 0) return lnv_fsw_lin_map_errno_(errno);
    }
    if (st->buf == NULL) {
        st->buf = (uint8_t *)lnv_alloc(w->alloc, LNV_FSW_LIN_BUF_BYTES_, 8u);
        if (st->buf == NULL) return LNV_ERR_OUT_OF_MEMORY;
    }
    lr = (LnvFswLinRoot_ *)lnv_alloc(w->alloc, sizeof(LnvFswLinRoot_), LNV_ALIGNOF(LnvFswLinRoot_));
    if (lr == NULL) return LNV_ERR_OUT_OF_MEMORY;
    memset(lr, 0, sizeof(*lr));
    lr->fd = -1;
    lr->parent_wd = -1;
    lr->id = root->id;
    lr->flags = root->flags;
    lr->path = root->canon_path;
    lr->path_len = strlen(root->canon_path);

    /* The worker does not know this root yet, so no lock is needed. Nothing is reported: the application reads the
     * folder after this call. */
    names = (uint8_t *)lnv_alloc(w->alloc, LNV_FSW_LIN_BUF_BYTES_, 8u);
    res = names != NULL ? lnv_fsw_lin_start_root_(w, lr) : LNV_ERR_OUT_OF_MEMORY;
    while (res == LNV_OK && !done) res = lnv_fsw_lin_open_next_(w, lr, false, false, names, 0, &done);
    if (names != NULL) lnv_free(w->alloc, names, LNV_FSW_LIN_BUF_BYTES_, 8u);
    if (res == LNV_OK) {
        lnv_fsw_lin_watch_ancestors_(w, lr);
        if (!lnv_fsw_lin_root_still_same_(lr)) res = LNV_ERR_NOT_FOUND;
    }
    if (res == LNV_OK && !st->thread_started) {
        if (st->mountinfo_fd < 0) {
            st->mountinfo_fd = open("/proc/self/mountinfo", O_RDONLY | O_CLOEXEC);
            if (st->mountinfo_fd >= 0) lnv_fsw_lin_drain_mountinfo_(st->mountinfo_fd);
        }
        res = lnv_thread_create(w->alloc, lnv_fsw_lin_worker_, w, "lnv-fs-watch", &st->thread);
        if (res == LNV_OK) st->thread_started = true;
    }
    if (res != LNV_OK) {
        lnv_fsw_lin_free_root_(w, lr);
        return res;
    }
    lr->pass++;
    lr->todo_ready = false;
    lr->readable = true;
    lnv_mutex_lock(&w->mu);
    root->be_root = lr;
    lnv_mutex_unlock(&w->mu);
    lnv_fsw_be_kick_(w);
    return LNV_OK;
}

void lnv_fsw_be_remove_(LnvFsWatch *w, LnvFswRoot_ *root)
{
    lnv_mutex_lock(&w->mu);
    lnv_fsw_lin_retire_root_locked_(w, root);
    lnv_mutex_unlock(&w->mu);
    lnv_fsw_be_kick_(w);
}

void lnv_fsw_be_kick_(LnvFsWatch *w)
{
    const LnvFswLinState_ *st = (const LnvFswLinState_ *)w->be;
    if (st->thread_started) lnv_fsw_lin_signal_efd_(st->wake_efd);
}

uint32_t lnv_fsw_lin_watched_count_for_test_(LnvFsWatch *w, LnvFsWatchId id)
{
    LnvFswRoot_ *root;
    uint32_t count = 0u;
    lnv_mutex_lock(&w->mu);
    root = lnv_fsw_find_root_locked_(w, id);
    if (root != NULL && root->be_root != NULL) {
        count = ((const LnvFswLinRoot_ *)root->be_root)->watched;
    }
    lnv_mutex_unlock(&w->mu);
    return count;
}

void lnv_fsw_lin_trigger_mountinfo_for_test_(LnvFsWatch *w)
{
    LnvFswLinState_ *st = (LnvFswLinState_ *)w->be;
    if (st == NULL || st->mountinfo_fd < 0) return;
    lnv_atomic_store_u32(&st->mountinfo_dirty, 1u, LNV_ORDER_RELEASE);
    lnv_fsw_be_kick_(w);
}

#endif /* LNV_PLATFORM_LINUX */
