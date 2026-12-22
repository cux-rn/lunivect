/*
 * Lunivect Platform - cross-platform directory watcher (RFC-0035, T5-OPUS-S).
 * SPDX-License-Identifier: MIT
 *
 * Lives in Lunivect::Platform (so macOS FSEvents/CoreServices never leaks into Core-only targets)
 * while accepting only LnvContext* (no window or LnvPlatform required).
 * @stability experimental
 */
#ifndef LUNIVECT_FS_WATCH_H
#define LUNIVECT_FS_WATCH_H

#include "lunivect/core/context.h"

#include <string.h>

LNV_EXTERN_C_BEGIN

typedef struct LnvFsWatch LnvFsWatch;
typedef uint32_t LnvFsWatchId; /* 0 = invalid */

typedef uint32_t LnvFsWatchKind;
#define LNV_FS_WATCH_CREATED   (1u << 0)
#define LNV_FS_WATCH_MODIFIED  (1u << 1)
#define LNV_FS_WATCH_REMOVED   (1u << 2)
#define LNV_FS_WATCH_RENAMED   (1u << 3) /* paired old_path -> path when OS supplies cookie */
#define LNV_FS_WATCH_ATTR      (1u << 4) /* metadata/permission/mtime change */
#define LNV_FS_WATCH_OVERFLOW  (1u << 5) /* OS queue overflowed or dropped; caller MUST rescan */
#define LNV_FS_WATCH_ROOT_GONE (1u << 6) /* watched root directory deleted/unmounted/moved */

typedef uint32_t LnvFsWatchFlags;
#define LNV_FS_WATCH_RECURSIVE     (1u << 0) /* watch subdirectories recursively */
#define LNV_FS_WATCH_IGNORE_HIDDEN (1u << 1) /* best-effort skip dotfiles/hidden entries */

#define LNV_FS_WATCH_MAX_ROOTS           64u
#define LNV_FS_WATCH_MAX_QUEUE_EVENTS    4096u
#define LNV_FS_WATCH_DEFAULT_DEBOUNCE_MS 50u
#define LNV_FS_WATCH_MAX_DEBOUNCE_MS     5000u

typedef struct LnvFsWatchEvent {
    LnvFsWatchId watch_id;
    LnvFsWatchKind kind;        /* bitmask of LNV_FS_WATCH_* (merged during debounce) */
    uint32_t is_dir;            /* 1 if known to be a directory, 0 if file or unknown */
    const char *path;           /* UTF-8 path relative to root with '/' separators; NULL for OVERFLOW/ROOT_GONE */
    const char *old_path;       /* non-NULL only for paired LNV_FS_WATCH_RENAMED; borrowed during poll */
    int64_t timestamp_ns;       /* monotonic host timestamp (lnv_time_now_ns) */
} LnvFsWatchEvent;

/**
 * Optional wake callback invoked from the watcher worker thread when pending events become
 * available (e.g. call `lnv_platform_wake(platform)`).
 * SECURITY / DEADLOCK RULE: Must NOT lock UI/owner mutexes or call back into `LnvFsWatch`!
 */
typedef void (*LnvFsWatchWakeFn)(void *user);

typedef struct LnvFsWatchDesc {
    uint32_t size;              /* = sizeof(LnvFsWatchDesc) */
    uint32_t debounce_ms;       /* coalescing window (0 = no debounce, default 50 ms, max 5000 ms) */
    uint32_t max_queue_events;  /* 0 = LNV_FS_WATCH_MAX_QUEUE_EVENTS (64..65536) */
    LnvFsWatchWakeFn wake_fn;   /* optional thread-safe wake notification (called unlocked) */
    void *wake_user;
} LnvFsWatchDesc;

/**
 * Returns default watcher descriptor.
 * @thread any-thread
 * @ownership None.
 * @return Initialized LnvFsWatchDesc value.
 */
LNV_INLINE LnvFsWatchDesc lnv_fs_watch_desc_default(void)
{
    LnvFsWatchDesc d;
    memset(&d, 0, sizeof(d));
    d.size = (uint32_t)sizeof(d);
    d.debounce_ms = LNV_FS_WATCH_DEFAULT_DEBOUNCE_MS;
    d.max_queue_events = LNV_FS_WATCH_MAX_QUEUE_EVENTS;
    return d;
}

/**
 * Creates a filesystem watcher bound to `ctx`. Uses at most one background worker thread
 * shared across all roots, lazily started when the first root is added via `lnv_fs_watch_add`.
 * @thread owner-thread
 * @ownership Caller owns `*out_watch` and must release it with `lnv_fs_watch_destroy`.
 * @return LNV_OK, LNV_ERR_UNSUPPORTED (on platforms without native watcher such as Android/iOS),
 *         LNV_ERR_WRONG_THREAD, LNV_ERR_INVALID_ARGUMENT, or LNV_ERR_OUT_OF_MEMORY.
 */
LNV_API LnvResult lnv_fs_watch_create(LnvContext *ctx, const LnvFsWatchDesc *desc,
                                      LnvFsWatch **out_watch);

/**
 * Stops the background thread, closes all OS handles, and releases all memory (NULL-safe).
 * Guarantees `wake_fn` will never be invoked after this function returns.
 * @thread owner-thread
 * @ownership Consumes `watch`.
 */
LNV_API void lnv_fs_watch_destroy(LnvFsWatch *watch);

/**
 * Starts watching directory `path_utf8`. Rejects non-directory paths, unknown flag bits,
 * and duplicate active roots. Returns `LNV_ERR_LIMIT_EXCEEDED` when more than
 * `LNV_FS_WATCH_MAX_ROOTS` watches are active or OS watch quota is exhausted.
 * @thread owner-thread
 * @ownership Borrows `path_utf8`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_NOT_FOUND, LNV_ERR_ACCESS_DENIED,
 *         LNV_ERR_ALREADY_EXISTS, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_UNSUPPORTED,
 *         LNV_ERR_WRONG_THREAD, LNV_ERR_IO, or LNV_ERR_OUT_OF_MEMORY.
 */
LNV_API LnvResult lnv_fs_watch_add(LnvFsWatch *watch, const char *path_utf8,
                                   LnvFsWatchFlags flags, LnvFsWatchId *out_id);

/**
 * Stops watching `id` and discards any not-yet-drained events belonging to `id`
 * (idempotent; safe with `id == 0`, already-removed id, or after `LNV_FS_WATCH_ROOT_GONE`).
 * @thread owner-thread
 * @ownership None.
 */
LNV_API void lnv_fs_watch_remove(LnvFsWatch *watch, LnvFsWatchId id);

/**
 * Non-blocking drain of coalesced filesystem events whose debounce window has elapsed
 * (or immediately if `debounce_ms == 0` or `LNV_FS_WATCH_OVERFLOW` / `ROOT_GONE` occurred).
 * Writes up to `max_events` entries into `out_events`; string pointers remain valid until the
 * next `lnv_fs_watch_poll` or `lnv_fs_watch_destroy` call.
 * If `out_next_deadline_ns` is non-NULL, receives the monotonic deadline for the earliest
 * remaining debounced event (`INT64_MAX` if none).
 * @thread owner-thread
 * @ownership Writes into caller-owned `out_events`; borrows string buffers owned by `watch`.
 * @return LNV_OK (even when `*out_count == 0`), LNV_ERR_WRONG_THREAD, or LNV_ERR_INVALID_ARGUMENT.
 */
LNV_API LnvResult lnv_fs_watch_poll(LnvFsWatch *watch, LnvFsWatchEvent *out_events,
                                    uint32_t max_events, uint32_t *out_count,
                                    int64_t *out_next_deadline_ns);

LNV_EXTERN_C_END

#endif /* LUNIVECT_FS_WATCH_H */
