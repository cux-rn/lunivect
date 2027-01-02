/*
 * Lunivect Platform - internal declarations for LnvFsWatch (RFC-0035).
 * SPDX-License-Identifier: MIT
 * Not installed. Only src/platform and tests may include this file.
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

/* `is_dir` of lnv_fsw_push_event_locked_: the system did not say. Delivered as 0. */
#define LNV_FSW_DIR_UNKNOWN_            2u
/* With LNV_FS_WATCH_RENAMED: the backend is not sure that the application knows the contents of the directory
 * that moved. Reported as REMOVED + CREATED, and the caller lists the directory again. Never delivered. */
#define LNV_FSW_UNSURE_                 (1u << 30)

/* Paths the application was told to read and may still be reading (see "Reads and renames" in fs_watch.c). */
#define LNV_FSW_MAX_READS_              1024u
#define LNV_FSW_READS_BYTES_            (64u * 1024u)

typedef struct LnvFswRoot_ {
    LnvFsWatchId id;
    LnvFsWatchFlags flags;
    bool in_use;
    bool active;                /* false after remove or ROOT_GONE */
    bool overflow_pending;      /* pre-allocated: zero-alloc OVERFLOW delivery */
    bool root_gone_pending;     /* pre-allocated: zero-alloc single ROOT_GONE delivery */
    bool root_gone_emitted;     /* ensures ROOT_GONE is never delivered twice */
    bool rescanning;            /* after add() and OVERFLOW the application lists the folder itself */
    bool rescan_over;           /* it polled again since: over once the worker is past that moment */
    const char *open_path;      /* the path as the application gave it; only valid during lnv_fsw_be_add_ */
    char *canon_path;
    size_t canon_path_alloc;
    void *be_root;
} LnvFswRoot_;

typedef struct LnvFswPending_ {
    int64_t last_ns;
    int64_t deadline_ns;        /* never earlier than that of the entry before it */
    char *path;
    char *old_path;
    LnvFsWatchId watch_id;
    LnvFsWatchKind kind;
    uint32_t path_len;
    uint32_t old_path_len;
    uint32_t prev;
    uint32_t next;
    uint32_t hash_next;
    uint32_t seq;               /* monotonic append order for FIFO tie-breaks */
    /* Intrusive RB-trees ordered by (watch_id, path / old_path, seq) for entries below a directory (KI-367). */
    uint32_t pt_left;
    uint32_t pt_right;
    uint32_t pt_parent;
    uint32_t ot_left;
    uint32_t ot_right;
    uint32_t ot_parent;
    uint32_t path_head4;        /* big-endian first 4 bytes of path to skip pointer chase during tree walk */
    uint8_t alive;
    uint8_t live;               /* in the hash map: later events for this path may still be merged into it */
    uint8_t is_dir;             /* 0, 1 or LNV_FSW_DIR_UNKNOWN_ */
    uint8_t tree_flags;         /* bit 0: in path tree, 1: path red, 2: in old tree, 3: old red */
} LnvFswPending_;

typedef struct LnvFswRead_ {
    LnvFsWatchId watch_id;
    uint32_t off;
    uint32_t len;               /* 0 = no longer of interest */
    uint32_t hash;
} LnvFswRead_;

typedef struct LnvFswReads_ {
    uint32_t count;
    uint32_t bytes;
    uint32_t covered;           /* the first ones were delivered before the poll that asked for the barrier */
    LnvFswRead_ items[LNV_FSW_MAX_READS_];
    char text[LNV_FSW_READS_BYTES_];
} LnvFswReads_;

/* Switches for the tests, set between create and the first add. All zero in normal use. */
typedef struct LnvFswTestHooks_ {
    bool no_read_dir_ex;        /* Windows: behave as if ReadDirectoryChangesExW were missing */
    LnvAtomicU32 fail_post;     /* Windows: PostQueuedCompletionStatus fails this many times (not for add) */
    LnvAtomicU32 *iocp_errors;  /* Windows: incremented if GetQueuedCompletionStatus fails (not timeout) */
    LnvAtomicU32 next_completion;  /* Windows: pretend this error for the next completion; UINT32_MAX = no bytes */
    LnvAtomicU32 watch_quota;   /* Linux: number of directories that can still be watched + 1; 0 = no limit */
    LnvAtomicU32 watch_errno;   /* Linux: watching the next directory fails with this */
    LnvAtomicU32 fail_list_err; /* next mid-listing FindNextFileW/readdir call fails with this error (KI-388) */
    LnvAtomicU32 fail_open_err; /* macOS: next opendir call in listing fails with this errno (KI-388) */
    LnvAtomicU32 place_verify_calls; /* Windows: count of slow reopen-verify calls in lnv_fsw_win_moved_ (KI-2055) */
    LnvAtomicU32 mangle_place_once;  /* Windows: simulate one mangled VOLUME_NAME_NONE answer in lnv_fsw_win_moved_ */
    uint64_t dir_scan_steps;         /* queue entries visited while finding descendants of a dir (KI-367) */
    void (*on_list)(void *user); /* called by the worker at three points of listing a directory, without the lock */
    void *on_list_user;
    void (*on_mount_stat)(const char *path, void *user); /* Linux: called before mountinfo lstat without lock (KI-2404) */
    void *on_mount_stat_user;
} LnvFswTestHooks_;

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

    /* Dense pool + doubly-linked list in the order of the events + hash map of the live entries,
     * keyed by (watch_id, path). */
    LnvFswPending_ *pool;
    uint32_t pool_cap;
    uint32_t live_count;
    uint32_t free_head;
    uint32_t fifo_head;
    uint32_t fifo_tail;
    uint32_t next_seq;
    uint32_t *buckets;
    uint32_t bucket_count;
    uint32_t path_tree_root;
    size_t string_bytes;

    /* Scratch string buffer holding strings returned by the last poll(). */
    char *drained_strings;
    size_t drained_strings_cap;

    bool wake_sent;             /* wake_fn was called and the application has not polled since */

    /* The backend reports renames, so reads of the application have to be told apart from later changes. */
    bool has_renames;
    bool path_tree_built;       /* path RB-tree is populated for the current non-empty queue burst */
    bool old_tree_built;        /* old_path RB-tree is populated for the current non-empty queue burst */
    LnvFswReads_ *reads;
    uint32_t barrier_req;
    uint32_t barrier_done;

    LnvAtomicU32 bad_name;      /* 1 = a name that is not valid UTF-8 was skipped, 2 = and logged */
    uint32_t old_tree_root;

    /* Diagnostic counter for idle zero-wakeup tests (atomic). */
    LnvAtomicU64 worker_wake_count;
    LnvFswTestHooks_ test;

    /* Backend opaque state (allocated/managed by fs_watch_<os>.c). */
    void *be;
};

/* Helpers implemented in fs_watch.c for OS backends. "_locked_": call with w->mu held. */
bool lnv_fsw_path_has_dot_segment_(const char *path, size_t len);
/* True if `path` is `dir` itself or lies below it. */
bool lnv_fsw_path_at_or_below_(const char *path, size_t len, const char *dir, size_t dir_len);
LnvFswRoot_ *lnv_fsw_find_root_locked_(LnvFsWatch *w, LnvFsWatchId id);
void lnv_fsw_mark_overflow_locked_(LnvFsWatch *w, LnvFsWatchId id);
void lnv_fsw_mark_root_gone_locked_(LnvFsWatch *w, LnvFsWatchId id);
/* Returns true if the application cannot know the contents of the directory `path`: the backend lists it and pushes
 * CREATED for everything inside. Also right while an OVERFLOW is pending, when nothing is queued. */
bool lnv_fsw_push_event_locked_(LnvFsWatch *w,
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

/* Notes a name that cannot be reported (any thread, no lock needed). The worker logs one warning per watcher. */
void lnv_fsw_note_bad_name_(LnvFsWatch *w);

/* How long the worker thread may block. -1 = until something happens, 0 = there is something to announce. */
int64_t lnv_fsw_next_worker_wait_ns_locked_(LnvFsWatch *w, int64_t now_ns);

/* Returns true if wake_fn has to be called, after unlocking w->mu. At most once between two polls. */
bool lnv_fsw_prepare_wake_locked_(LnvFsWatch *w, int64_t now_ns);

/* Calls wake_fn and logs what is to be logged. Call without the lock. */
void lnv_fsw_invoke_wake_(LnvFsWatch *w);
void lnv_fsw_log_pending_(LnvFsWatch *w);

/* poll() asks the worker for a barrier: "everything that happened before now is in the queue". The worker reads the
 * number, then finds the queue of the system empty, then confirms the number. */
bool lnv_fsw_barrier_wanted_locked_(const LnvFsWatch *w, uint32_t *out_seq);
bool lnv_fsw_barrier_reached_locked_(LnvFsWatch *w, uint32_t seq);

/* poll() with the time given by the caller. */
LnvResult lnv_fsw_poll_at_(LnvFsWatch *watch, LnvFsWatchEvent *out_events, uint32_t max_events, uint32_t *out_count,
                           int64_t *out_next_deadline_ns, int64_t now_ns);

/* Internal test hook: returns cumulative worker wake count for idle zero-wakeup tests. */
uint64_t lnv_fsw_worker_wake_count_for_test_(const LnvFsWatch *w);

#if defined(LNV_PLATFORM_WINDOWS)
/* Hands records of ReadDirectoryChanges(Ex)W to the parser as if the system had delivered them for the root `id`. */
void lnv_fsw_win_parse_for_test_(LnvFsWatch *w, LnvFsWatchId id, const void *records, size_t bytes, bool extended);
#endif
#if defined(LNV_PLATFORM_LINUX)
/* Returns the number of active inotify watches currently tracked for root `id`. */
uint32_t lnv_fsw_lin_watched_count_for_test_(LnvFsWatch *w, LnvFsWatchId id);
/* Triggers a mountinfo scan on the worker thread without requiring root/mount namespaces (KI-2404). */
void lnv_fsw_lin_trigger_mountinfo_for_test_(LnvFsWatch *w);
#endif

/* Platform backend hooks implemented by fs_watch_win32.c / fs_watch_linux.c / fs_watch_macos.c / fs_watch_stub.c. */
bool lnv_fsw_be_supported_(void);
LnvResult lnv_fsw_be_init_(LnvFsWatch *w);
void lnv_fsw_be_destroy_(LnvFsWatch *w);
LnvResult lnv_fsw_be_canonicalize_dir_(LnvFsWatch *w, const char *path_utf8,
                                       char **out_canon, size_t *out_canon_alloc);
LnvResult lnv_fsw_be_add_(LnvFsWatch *w, LnvFswRoot_ *root);
void lnv_fsw_be_remove_(LnvFsWatch *w, LnvFswRoot_ *root);
/* Makes the worker run its loop once more. Owner thread, without the lock. */
void lnv_fsw_be_kick_(LnvFsWatch *w);

#endif /* LUNIVECT_SRC_PLATFORM_FS_WATCH_INTERNAL_H */
