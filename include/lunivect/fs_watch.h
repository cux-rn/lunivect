/*
 * Lunivect Platform - cross-platform directory watcher (RFC-0035, T5-OPUS-S).
 * SPDX-License-Identifier: MIT
 *
 * Lives in Lunivect::Platform (so macOS FSEvents/CoreServices never leaks into Core-only targets)
 * while accepting only LnvContext* (no window or LnvPlatform required).
 *
 * How to keep a list of the files in step with the folder: lnv_fs_watch_add(), then read the folder, then apply the
 * events of lnv_fs_watch_poll() in the order they come:
 *
 *   CREATED, MODIFIED   The entry exists now: add it if it is not in the list, and read it again. CREATED can come
 *                       twice for the same path, and for something that was already found when the folder was read.
 *   REMOVED             Remove the entry and everything below it. Ignore it if the path is not in the list: a file
 *                       that came and went between two polls is reported as REMOVED only.
 *   RENAMED             Remove `path` and what is below it, then move `old_path` and everything below it to `path`.
 *                       If MODIFIED is set as well, read it again. If `old_path` is not in the list, treat the event
 *                       like CREATED.
 *   ATTR                Attributes, permissions or times have changed, not the contents. Can be ignored, unless the
 *                       application could not read something before: now it may be able to.
 *   OVERFLOW            Events were lost, or their order is not certain: read the whole folder again. The events
 *                       that follow are newer than the OVERFLOW. While files change faster than the application can
 *                       read them, this can come again and again; wait for a moment before reading.
 *   ROOT_GONE           The folder itself was deleted, moved away or unmounted. No more events come for this id. It
 *                       still counts for LNV_FS_WATCH_MAX_ROOTS until lnv_fs_watch_remove().
 *
 * Do not call lnv_fs_watch_poll() until the folder has been read to the end: after add, after an OVERFLOW, and also if
 * another thread does it, or opens every file (tags of music, for example). The watcher takes the call as a sign that
 * the application is done. Until then it reports renames as REMOVED and CREATED or MODIFIED, because it cannot know
 * which of the two names the application comes across. A RENAMED that comes too early would leave the contents of one
 * file under the name of another. The same goes for what an event says is to be read: read it before the next call.
 *
 * One event can have several of these bits. `is_dir` can be 0 for a directory in REMOVED and RENAMED events, so look
 * for entries below the path in any case. A directory that appears (or is moved in from outside) is
 * reported with everything in it, the directory first; the application does not have to list it.
 *
 * Differences between the systems:
 *   - macOS has no RENAMED: the old path is reported as REMOVED, the new one as CREATED or MODIFIED.
 *   - Windows and macOS: what changes in a directory that has just appeared can be reported before that directory's
 *     own contents, so an entry can come before the subdirectory it is in. That one follows.
 *   - Between lnv_fs_watch_add() or an OVERFLOW and the next lnv_fs_watch_poll(), renames come as REMOVED and
 *     CREATED or MODIFIED everywhere. The same can happen while a directory that has just appeared is being read.
 *   - Linux: RENAMED of a file always has MODIFIED as well.
 *   - Windows: that the watched folder itself was renamed or moved is only noticed when something changes inside it.
 *     While a folder is watched, the folders above it cannot be renamed. The hidden attribute only counts for the
 *     entry that has it, not for what is below; names that start with a dot hide everything below on all systems.
 *   - Linux: every directory needs one inotify watch (plus best-effort watches on ancestor directories so renaming an
 *     ancestor or deleting the root while held open reports ROOT_GONE), and every root needs one inotify instance
 *     (fs.inotify.max_user_watches and max_user_instances). If the watches run out while watching, OVERFLOW is
 *     reported and what is new in the directories without a watch is not; if an ancestor watch cannot be added
 *     (permissions or watch limit), add() still succeeds without ancestor detection. Changes on network file systems
 *     made by other computers are not reported.
 *   - Linux monitors /proc/self/mountinfo (POLLPRI) when readable so mounting a volume onto a watched subdirectory
 *     re-lists and watches the mounted volume; if /proc/self/mountinfo is unavailable, new mounts inside the root are
 *     not reported until re-added.
 *   - Names that are not valid UTF-8 (Windows: not valid UTF-16), and paths longer than 4096 bytes, are not
 *     reported. This is logged once per watcher.
 *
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
#define LNV_FS_WATCH_CREATED   (1u << 0) /* exists now (perhaps not for the first time); read it */
#define LNV_FS_WATCH_MODIFIED  (1u << 1) /* contents of a file changed; never set for directories */
#define LNV_FS_WATCH_REMOVED   (1u << 2) /* gone, with everything below; the path can be unknown to the caller */
#define LNV_FS_WATCH_RENAMED   (1u << 3) /* old_path -> path, with everything below; replaces what was at path */
#define LNV_FS_WATCH_ATTR      (1u << 4) /* metadata/permission/mtime change */
#define LNV_FS_WATCH_OVERFLOW  (1u << 5) /* events were lost or their order is unknown; caller MUST rescan */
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
    uint32_t is_dir;            /* 1 if known to be a directory, 0 if file or unknown (REMOVED, RENAMED) */
    const char *path;           /* UTF-8 path relative to root with '/' separators; NULL for OVERFLOW/ROOT_GONE */
    const char *old_path;       /* non-NULL only for paired LNV_FS_WATCH_RENAMED; borrowed during poll */
    int64_t timestamp_ns;       /* monotonic host timestamp (lnv_time_now_ns) */
} LnvFsWatchEvent;

/**
 * Optional wake callback invoked from the watcher worker thread when pending events become
 * available (e.g. call `lnv_platform_wake(platform)`). It is not called again before the application calls
 * `lnv_fs_watch_poll`; events that poll leaves behind cause one more call when they are due.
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
LNV_MUST_CHECK LNV_API LnvResult lnv_fs_watch_create(LnvContext *ctx, const LnvFsWatchDesc *desc,
                                                     LnvFsWatch **out_watch);

/**
 * Stops the background thread, closes all OS handles, and releases all memory (NULL-safe).
 * Guarantees `wake_fn` will never be invoked after this function returns.
 * @thread owner-thread
 * @ownership Consumes `watch`.
 * @return None.
 */
LNV_API void lnv_fs_watch_destroy(LnvFsWatch *watch);

/**
 * Starts watching directory `path_utf8`. Rejects non-directory paths, unknown flag bits,
 * and duplicate active roots. Returns `LNV_ERR_LIMIT_EXCEEDED` when more than
 * `LNV_FS_WATCH_MAX_ROOTS` watches are active or a limit of the system is reached. On Linux these are the number of
 * watches and of inotify instances, one for each root. At that limit an add right after `lnv_fs_watch_remove` can fail
 * once, because the background thread closes the old instance a moment later; try again after 100 ms.
 * Read the folder after this call, not before, so that no change is missed. On Linux the call visits every
 * subdirectory (RECURSIVE), so it takes as long as listing them.
 * @thread owner-thread
 * @ownership Borrows `path_utf8`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_NOT_FOUND, LNV_ERR_ACCESS_DENIED,
 *         LNV_ERR_ALREADY_EXISTS, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_UNSUPPORTED,
 *         LNV_ERR_WRONG_THREAD, LNV_ERR_BUSY (Windows: the folder was renamed again and again in the meantime),
 *         LNV_ERR_IO, or LNV_ERR_OUT_OF_MEMORY.
 */
LNV_API LnvResult lnv_fs_watch_add(LnvFsWatch *watch, const char *path_utf8,
                                   LnvFsWatchFlags flags, LnvFsWatchId *out_id);

/**
 * Stops watching `id` and discards any not-yet-drained events belonging to `id`
 * (idempotent; safe with `id == 0`, already-removed id, or after `LNV_FS_WATCH_ROOT_GONE`).
 * @thread owner-thread
 * @ownership None.
 * @return None.
 */
LNV_API void lnv_fs_watch_remove(LnvFsWatch *watch, LnvFsWatchId id);

/**
 * Non-blocking drain of coalesced filesystem events whose debounce window has elapsed
 * (or immediately if `debounce_ms == 0` or `LNV_FS_WATCH_OVERFLOW` / `ROOT_GONE` occurred).
 * Writes up to `max_events` entries into `out_events`; string pointers remain valid until the
 * next `lnv_fs_watch_poll` or `lnv_fs_watch_destroy` call.
 * If `out_next_deadline_ns` is non-NULL, receives the monotonic deadline for the earliest
 * remaining debounced event (`INT64_MAX` if none; 0 if more events are ready now).
 * @thread owner-thread
 * @ownership Writes into caller-owned `out_events`; borrows string buffers owned by `watch`.
 * @return LNV_OK (even when `*out_count == 0`), LNV_ERR_WRONG_THREAD, or LNV_ERR_INVALID_ARGUMENT.
 */
LNV_API LnvResult lnv_fs_watch_poll(LnvFsWatch *watch, LnvFsWatchEvent *out_events,
                                    uint32_t max_events, uint32_t *out_count,
                                    int64_t *out_next_deadline_ns);

LNV_EXTERN_C_END

#endif /* LUNIVECT_FS_WATCH_H */
