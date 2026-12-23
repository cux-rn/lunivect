/*
 * Lunivect Platform - internal declarations for LnvFsWatch (RFC-0035).
 * SPDX-License-Identifier: MIT
 * Not installed. Only src/platform and tests/platform may include this file.
 */
#ifndef LUNIVECT_SRC_PLATFORM_FS_WATCH_INTERNAL_H
#define LUNIVECT_SRC_PLATFORM_FS_WATCH_INTERNAL_H

#include "lunivect/fs_watch.h"
#include "lunivect/core/atomic.h"
#include "lunivect/core/thread.h"

#define LNV_FSW_VALID_FLAGS_            (LNV_FS_WATCH_RECURSIVE | LNV_FS_WATCH_IGNORE_HIDDEN)
#define LNV_FSW_MIN_QUEUE_EVENTS_       64u
#define LNV_FSW_MAX_QUEUE_EVENTS_HARD_  65536u
#define LNV_FSW_MAX_PATH_BYTES_         4096u
#define LNV_FSW_MAX_STRING_POOL_BYTES_  (4u * 1024u * 1024u)
#define LNV_FSW_INVALID_IDX_            UINT32_MAX

typedef struct LnvFswRoot_ {
    LnvFsWatchId id;
    LnvFsWatchFlags flags;
    bool in_use;
    bool active;                /* false after remove or ROOT_GONE */
    bool overflow_pending;      /* pre-allocated: zero-alloc OVERFLOW delivery */
    bool root_gone_pending;     /* pre-allocated: zero-alloc single ROOT_GONE delivery */
    bool root_gone_emitted;     /* ensures ROOT_GONE is never delivered twice */
    bool wake_needed;           /* immediate wake needed for OVERFLOW/ROOT_GONE */
    char *canon_path;
    size_t canon_path_alloc;
    void *be_root;
} LnvFswRoot_;

typedef struct LnvFswPending_ {
    bool alive;
    bool notified;
    bool in_hash;
    LnvFsWatchId watch_id;
    LnvFsWatchKind kind;
    uint32_t is_dir;
    int64_t first_ns;
    int64_t last_ns;
    int64_t deadline_ns;
    char *path;
    size_t path_len;
    size_t path_alloc;
    char *old_path;
    size_t old_path_len;
    size_t old_path_alloc;
    uint32_t prev;
    uint32_t next;
    uint32_t hash_next;
} LnvFswPending_;

struct LnvFsWatch {
    LnvContext *ctx;
    const LnvAllocator *alloc;
    LnvMutex mu;
    bool mu_init;

    uint32_t debounce_ms;
    int64_t debounce_ns;
    uint32_t max_queue_events;
    LnvFsWatchWakeFn wake_fn;
    void *wake_user;

    LnvFsWatchId next_id;
    bool stopping;

    LnvFswRoot_ roots[LNV_FS_WATCH_MAX_ROOTS];

    /* Dense pool + doubly-linked FIFO list + open-bucket hash map keyed by (watch_id, path). */
    LnvFswPending_ *pool;
    uint32_t pool_cap;
    uint32_t live_count;
    uint32_t free_head;
    uint32_t fifo_head;
    uint32_t fifo_tail;
    uint32_t *buckets;
    uint32_t bucket_count;
    size_t string_bytes;

    /* Scratch string buffer holding strings returned by the last poll(). */
    char *drained_strings;
    size_t drained_strings_cap;

    /* Diagnostic counter for idle zero-wakeup tests (atomic). */
    LnvAtomicU64 worker_wake_count;

    /* Backend opaque state (allocated/managed by fs_watch_<os>.c). */
    void *be;
};

/* Helpers implemented in fs_watch.c for OS backends. */
bool lnv_fsw_path_has_dot_segment_(const char *path, size_t len);
LnvFswRoot_ *lnv_fsw_find_root_locked_(LnvFsWatch *w, LnvFsWatchId id);
void lnv_fsw_mark_overflow_locked_(LnvFsWatch *w, LnvFsWatchId id);
void lnv_fsw_mark_root_gone_locked_(LnvFsWatch *w, LnvFsWatchId id);
void lnv_fsw_push_event_locked_(LnvFsWatch *w,
                                LnvFsWatchId id,
                                LnvFsWatchKind kind,
                                uint32_t is_dir,
                                bool is_hidden,
                                const char *path,
                                size_t path_len,
                                const char *old_path,
                                size_t old_path_len,
                                int64_t now_ns);
void lnv_fsw_discard_root_events_locked_(LnvFsWatch *w, LnvFsWatchId id);

/* Computes how long the worker thread should block in OS wait while holding w->mu.
 * Returns -1 for infinite wait (idle or already notified), 0 for immediate wake, or > 0 ns. */
int64_t lnv_fsw_next_worker_wait_ns_locked_(LnvFsWatch *w, int64_t now_ns);

/* Marks ready pending entries as notified and returns true if wake_fn should be called
 * (after unlocking w->mu!). Call with w->mu held. */
bool lnv_fsw_prepare_wake_locked_(LnvFsWatch *w, int64_t now_ns);

/* Safe unlocked wake call helper. */
void lnv_fsw_invoke_wake_(LnvFsWatch *w);

/* Internal test hook: returns cumulative worker wake count for idle zero-wakeup tests. */
LNV_API uint64_t lnv_fsw_worker_wake_count_for_test_(const LnvFsWatch *w);

/* Platform backend hooks implemented by fs_watch_win32.c / fs_watch_linux.c / fs_watch_macos.c / fs_watch_stub.c. */
bool lnv_fsw_be_supported_(void);
LnvResult lnv_fsw_be_init_(LnvFsWatch *w);
void lnv_fsw_be_destroy_(LnvFsWatch *w);
LnvResult lnv_fsw_be_canonicalize_dir_(LnvFsWatch *w, const char *path_utf8,
                                       char **out_canon, size_t *out_canon_alloc);
LnvResult lnv_fsw_be_add_(LnvFsWatch *w, LnvFswRoot_ *root);
void lnv_fsw_be_remove_(LnvFsWatch *w, LnvFswRoot_ *root);

#endif /* LUNIVECT_SRC_PLATFORM_FS_WATCH_INTERNAL_H */
