/*
 * Lunivect Platform - macOS FSEvents directory watcher backend (RFC-0035, T5-OPUS-S).
 * SPDX-License-Identifier: MIT
 *
 * Uses a single dedicated CFRunLoop thread per LnvFsWatch managing all FSEventStreamRef
 * roots. latency = min(debounce_ms, 50) / 1000.0 (OQ-3 A).
 * Calls lstat() when cumulative flags overlap (e.g. Created + Removed) to report current
 * state accurately and never follows symlinks.
 * NOTE: Not runtime-tested locally (no macOS machine in this environment).
 */
#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#  define _DARWIN_C_SOURCE 1
#endif
#include "fs_watch_internal.h"

#if defined(LNV_PLATFORM_MACOS)

#include "lunivect/core/memory.h"
#include "lunivect/core/time.h"

#include <CoreFoundation/CoreFoundation.h>
/* An old header in there declares a global variable `pi`, which local ones of the single-file build would shadow. */
#define pi lnv_fsw_carbon_pi_
#include <CoreServices/CoreServices.h>
#undef pi

#include <errno.h>
#include <limits.h>
#ifndef PATH_MAX
#  define PATH_MAX 4096
#endif
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

typedef struct LnvFswMacRoot_ {
    LnvFsWatch *w;
    LnvFsWatchId id;
    LnvFsWatchFlags flags;
    char *root_path;
    size_t root_len;
    size_t root_alloc;
    FSEventStreamRef stream;
    bool gone;
} LnvFswMacRoot_;

typedef enum LnvFswMacCmdKind_ {
    LNV_FSW_MAC_CMD_NONE_ = 0,
    LNV_FSW_MAC_CMD_ADD_,
    LNV_FSW_MAC_CMD_REMOVE_,
    LNV_FSW_MAC_CMD_STOP_
} LnvFswMacCmdKind_;

typedef struct LnvFswMacState_ {
    LnvThread *thread;
    CFRunLoopRef runloop;
    CFRunLoopSourceRef cmd_source;
    CFRunLoopTimerRef wake_timer;
    LnvCondVar ready_cv;
    LnvFswMacCmdKind_ cmd_kind;
    LnvFswMacRoot_ *cmd_root;
    LnvResult cmd_result;
    bool cmd_done;
    bool cv_init;
    bool thread_started;
    bool runloop_ready;
    bool worker_exiting;
} LnvFswMacState_;

static LnvResult lnv_fsw_mac_map_errno_(int e)
{
    switch (e) {
    case ENOENT:
    case ENOTDIR:
        return LNV_ERR_NOT_FOUND;
    case EACCES:
    case EPERM:
        return LNV_ERR_ACCESS_DENIED;
    case ENOMEM:
        return LNV_ERR_OUT_OF_MEMORY;
    case EINVAL:
    case ENAMETOOLONG:
        return LNV_ERR_INVALID_ARGUMENT;
    default:
        return LNV_ERR_IO;
    }
}

static void lnv_fsw_mac_schedule_wake_timer_locked_(LnvFsWatch *w, LnvFswMacState_ *st, int64_t now_ns);

static void lnv_fsw_mac_timer_cb_(CFRunLoopTimerRef timer, void *info)
{
    LnvFsWatch *w = (LnvFsWatch *)info;
    LnvFswMacState_ *st = (LnvFswMacState_ *)w->be;
    bool should_wake = false;
    int64_t now_ns;
    LNV_UNUSED(timer);

    (void)lnv_atomic_fetch_add_u64(&w->worker_wake_count, 1u, LNV_ORDER_RELAXED);

    lnv_mutex_lock(&w->mu);
    now_ns = lnv_time_now_ns();
    should_wake = lnv_fsw_prepare_wake_locked_(w, now_ns);
    lnv_fsw_mac_schedule_wake_timer_locked_(w, st, now_ns);
    lnv_mutex_unlock(&w->mu);

    if (should_wake) lnv_fsw_invoke_wake_(w);
}

static void lnv_fsw_mac_schedule_wake_timer_locked_(LnvFsWatch *w, LnvFswMacState_ *st, int64_t now_ns)
{
    int64_t wait_ns = lnv_fsw_next_worker_wait_ns_locked_(w, now_ns);
    CFAbsoluteTime fire_at;
    if (st->runloop == NULL || wait_ns < 0) return;

    fire_at = CFAbsoluteTimeGetCurrent() + (double)wait_ns / 1e9;
    if (st->wake_timer != NULL && !CFRunLoopTimerIsValid(st->wake_timer)) {
        CFRelease(st->wake_timer);
        st->wake_timer = NULL;
    }
    if (st->wake_timer != NULL) {
        CFRunLoopTimerSetNextFireDate(st->wake_timer, fire_at);
    } else {
        CFRunLoopTimerContext tc;
        memset(&tc, 0, sizeof(tc));
        tc.info = w;
        /* Large interval keeps the timer valid for reuse via SetNextFireDate without periodic wakeups. */
        st->wake_timer = CFRunLoopTimerCreate(kCFAllocatorDefault, fire_at, 1.0e12, 0, 0,
                                              lnv_fsw_mac_timer_cb_, &tc);
        if (st->wake_timer != NULL) {
            CFRunLoopAddTimer(st->runloop, st->wake_timer, kCFRunLoopCommonModes);
        }
    }
}

/* Deprecated since macOS 13 in favour of dispatch queues. Those would call from threads of the system, while here the
 * streams, the timer and the commands take turns on the one thread of the watcher. */
static void lnv_fsw_mac_schedule_stream_(FSEventStreamRef stream)
{
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
    FSEventStreamScheduleWithRunLoop(stream, CFRunLoopGetCurrent(), kCFRunLoopCommonModes);
#pragma clang diagnostic pop
}

static void lnv_fsw_mac_cmd_cb_(void *info)
{
    LnvFsWatch *w = (LnvFsWatch *)info;
    LnvFswMacState_ *st = (LnvFswMacState_ *)w->be;
    LnvFswMacCmdKind_ kind;
    LnvFswMacRoot_ *mr;

    lnv_mutex_lock(&w->mu);
    kind = st->cmd_kind;
    mr = st->cmd_root;
    st->cmd_kind = LNV_FSW_MAC_CMD_NONE_;
    st->cmd_root = NULL;
    lnv_mutex_unlock(&w->mu);

    if (kind == LNV_FSW_MAC_CMD_ADD_ && mr != NULL) {
        LnvResult res = LNV_OK;
        lnv_fsw_mac_schedule_stream_(mr->stream);
        if (!FSEventStreamStart(mr->stream)) {
            FSEventStreamInvalidate(mr->stream);
            FSEventStreamRelease(mr->stream);
            mr->stream = NULL;
            res = LNV_ERR_IO;
        }
        lnv_mutex_lock(&w->mu);
        st->cmd_result = res;
        st->cmd_done = true;
        lnv_cond_broadcast(&st->ready_cv);
        lnv_mutex_unlock(&w->mu);
        return;
    }

    if (kind == LNV_FSW_MAC_CMD_REMOVE_ && mr != NULL) {
        if (mr->stream != NULL) {
            FSEventStreamStop(mr->stream);
            FSEventStreamInvalidate(mr->stream);
            FSEventStreamRelease(mr->stream);
            mr->stream = NULL;
        }
        lnv_mutex_lock(&w->mu);
        st->cmd_result = LNV_OK;
        st->cmd_done = true;
        lnv_cond_broadcast(&st->ready_cv);
        lnv_mutex_unlock(&w->mu);
        return;
    }

    lnv_mutex_lock(&w->mu);
    if (kind == LNV_FSW_MAC_CMD_STOP_ || st->worker_exiting || w->stopping) {
        st->cmd_done = true;
        lnv_cond_broadcast(&st->ready_cv);
        lnv_mutex_unlock(&w->mu);
        CFRunLoopStop(CFRunLoopGetCurrent());
        return;
    }
    lnv_fsw_mac_schedule_wake_timer_locked_(w, st, lnv_time_now_ns());
    lnv_mutex_unlock(&w->mu);
}

static void lnv_fsw_mac_fsevents_cb_(ConstFSEventStreamRef stream_ref,
                                     void *client_info,
                                     size_t num_events,
                                     void *event_paths,
                                     const FSEventStreamEventFlags event_flags[],
                                     const FSEventStreamEventId event_ids[])
{
    LnvFswMacRoot_ *mr = (LnvFswMacRoot_ *)client_info;
    LnvFsWatch *w = mr->w;
    LnvFswMacState_ *st = (LnvFswMacState_ *)w->be;
    const char *const *paths = (const char *const *)event_paths;
    int64_t now_ns = lnv_time_now_ns();
    size_t i;
    bool should_wake = false;
    LNV_UNUSED(stream_ref);
    LNV_UNUSED(event_ids);

    (void)lnv_atomic_fetch_add_u64(&w->worker_wake_count, 1u, LNV_ORDER_RELAXED);

    lnv_mutex_lock(&w->mu);
    if (w->stopping || mr->gone) {
        lnv_mutex_unlock(&w->mu);
        return;
    }

    for (i = 0; i < num_events; ++i) {
        FSEventStreamEventFlags fl = event_flags[i];
        const char *full = paths[i];
        size_t full_len;
        const char *rel;
        size_t rel_len;
        struct stat lst;
        bool exists = false;
        uint32_t is_dir = (fl & kFSEventStreamEventFlagItemIsDir) != 0u ? 1u : 0u;
        bool is_hidden;
        LnvFsWatchKind kind = 0u;

        if ((fl & (kFSEventStreamEventFlagMustScanSubDirs |
                   kFSEventStreamEventFlagUserDropped |
                   kFSEventStreamEventFlagKernelDropped)) != 0u) {
            lnv_fsw_mark_overflow_locked_(w, mr->id);
            continue;
        }
        if ((fl & kFSEventStreamEventFlagRootChanged) != 0u) {
            mr->gone = true;
            lnv_fsw_mark_root_gone_locked_(w, mr->id);
            break;
        }
        if (full == NULL) continue;
        full_len = strlen(full);
        if (full_len <= mr->root_len || memcmp(full, mr->root_path, mr->root_len) != 0) {
            continue;
        }
        rel = full + mr->root_len;
        while (*rel == '/') rel++;
        rel_len = strlen(rel);
        if (rel_len == 0u) continue;

        /* Non-recursive watch skips events inside subdirectories. */
        if ((mr->flags & LNV_FS_WATCH_RECURSIVE) == 0u && memchr(rel, '/', rel_len) != NULL) {
            continue;
        }
        /* Never follow symlinks: check current existence/type with lstat(). */
        if (lstat(full, &lst) == 0) {
            exists = true;
            is_dir = S_ISDIR(lst.st_mode) ? 1u : 0u;
        }

        if ((fl & kFSEventStreamEventFlagItemCreated) != 0u &&
            (fl & kFSEventStreamEventFlagItemRemoved) != 0u) {
            /* RFC-0035 decision #6: cumulative created+removed flags resolved via lstat. */
            if (!exists) {
                kind = LNV_FS_WATCH_REMOVED;
            } else if (!is_dir) {
                kind = LNV_FS_WATCH_MODIFIED;
            } else {
                continue;
            }
        } else if ((fl & kFSEventStreamEventFlagItemRenamed) != 0u) {
            /* FSEvents has no kernel rename cookie: report current existence state. */
            kind = exists ? LNV_FS_WATCH_CREATED : LNV_FS_WATCH_REMOVED;
        } else if ((fl & kFSEventStreamEventFlagItemRemoved) != 0u) {
            kind = exists ? (is_dir ? 0u : LNV_FS_WATCH_MODIFIED) : LNV_FS_WATCH_REMOVED;
        } else if ((fl & kFSEventStreamEventFlagItemCreated) != 0u) {
            kind = exists ? LNV_FS_WATCH_CREATED : 0u;
        } else {
            if ((fl & kFSEventStreamEventFlagItemModified) != 0u && !is_dir) {
                kind |= LNV_FS_WATCH_MODIFIED;
            }
            if ((fl & (kFSEventStreamEventFlagItemInodeMetaMod |
                       kFSEventStreamEventFlagItemChangeOwner |
                       kFSEventStreamEventFlagItemXattrMod)) != 0u) {
                kind |= LNV_FS_WATCH_ATTR;
            }
        }

        if (kind == 0u) continue;
        is_hidden = lnv_fsw_path_has_dot_segment_(rel, rel_len);
        lnv_fsw_push_event_locked_(w, mr->id, kind, is_dir, is_hidden, rel, rel_len, NULL, 0u, now_ns);
    }

    should_wake = lnv_fsw_prepare_wake_locked_(w, now_ns);
    if (!should_wake) {
        lnv_fsw_mac_schedule_wake_timer_locked_(w, st, now_ns);
    }
    lnv_mutex_unlock(&w->mu);

    if (should_wake) lnv_fsw_invoke_wake_(w);
}

static void lnv_fsw_mac_worker_(void *user)
{
    LnvFsWatch *w = (LnvFsWatch *)user;
    LnvFswMacState_ *st = (LnvFswMacState_ *)w->be;
    CFRunLoopSourceContext sc;
    CFRunLoopRef rl = CFRunLoopGetCurrent();
    CFRetain(rl);

    memset(&sc, 0, sizeof(sc));
    sc.info = w;
    sc.perform = lnv_fsw_mac_cmd_cb_;

    st->cmd_source = CFRunLoopSourceCreate(kCFAllocatorDefault, 0, &sc);
    if (st->cmd_source != NULL) {
        CFRunLoopAddSource(rl, st->cmd_source, kCFRunLoopCommonModes);
    }

    lnv_mutex_lock(&w->mu);
    st->runloop = rl;
    st->runloop_ready = true;
    lnv_cond_broadcast(&st->ready_cv);
    lnv_mutex_unlock(&w->mu);

    /* Blocks indefinitely when idle (no periodic polling timer). */
    CFRunLoopRun();

    lnv_mutex_lock(&w->mu);
    if (st->wake_timer != NULL) {
        CFRunLoopTimerInvalidate(st->wake_timer);
        CFRelease(st->wake_timer);
        st->wake_timer = NULL;
    }
    if (st->cmd_source != NULL) {
        CFRunLoopRemoveSource(rl, st->cmd_source, kCFRunLoopCommonModes);
        CFRelease(st->cmd_source);
        st->cmd_source = NULL;
    }
    st->runloop = NULL;
    lnv_mutex_unlock(&w->mu);
    CFRelease(rl);
}

/* ==== Backend hooks ========================================================================= */

bool lnv_fsw_be_supported_(void)
{
    return true;
}

LnvResult lnv_fsw_be_init_(LnvFsWatch *w)
{
    LnvFswMacState_ *st = (LnvFswMacState_ *)lnv_alloc(w->alloc, sizeof(LnvFswMacState_),
                                                       LNV_ALIGNOF(LnvFswMacState_));
    if (st == NULL) return LNV_ERR_OUT_OF_MEMORY;
    memset(st, 0, sizeof(*st));
    if (lnv_cond_init(&st->ready_cv) != LNV_OK) {
        lnv_free(w->alloc, st, sizeof(LnvFswMacState_), LNV_ALIGNOF(LnvFswMacState_));
        return LNV_ERR_OUT_OF_MEMORY;
    }
    st->cv_init = true;
    w->be = st;
    return LNV_OK;
}

void lnv_fsw_be_destroy_(LnvFsWatch *w)
{
    LnvFswMacState_ *st = (LnvFswMacState_ *)w->be;
    uint32_t i;
    if (st == NULL) return;

    for (i = 0; i < LNV_FS_WATCH_MAX_ROOTS; ++i) {
        if (w->roots[i].be_root != NULL) {
            lnv_fsw_be_remove_(w, &w->roots[i]);
        }
    }

    if (st->thread_started) {
        lnv_mutex_lock(&w->mu);
        st->worker_exiting = true;
        st->cmd_kind = LNV_FSW_MAC_CMD_STOP_;
        st->cmd_root = NULL;
        st->cmd_done = false;
        if (st->runloop != NULL && st->cmd_source != NULL) {
            CFRunLoopSourceSignal(st->cmd_source);
            CFRunLoopWakeUp(st->runloop);
        }
        lnv_mutex_unlock(&w->mu);
        lnv_thread_join(st->thread);
        st->thread = NULL;
        st->thread_started = false;
    }

    if (st->cv_init) {
        lnv_cond_destroy(&st->ready_cv);
        st->cv_init = false;
    }
    lnv_free(w->alloc, st, sizeof(LnvFswMacState_), LNV_ALIGNOF(LnvFswMacState_));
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
        return lnv_fsw_mac_map_errno_(errno);
    }
    if (stat(resolved, &sb) != 0) {
        return lnv_fsw_mac_map_errno_(errno);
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
    LnvFswMacState_ *st = (LnvFswMacState_ *)w->be;
    LnvFswMacRoot_ *mr;
    CFStringRef cf_path = NULL;
    CFArrayRef cf_paths = NULL;
    FSEventStreamContext ctx;
    FSEventStreamRef stream = NULL;
    CFAbsoluteTime latency;
    size_t rlen, ralloc;
    LnvResult res;

    if (!st->thread_started) {
        res = lnv_thread_create(w->alloc, lnv_fsw_mac_worker_, w, "lnv-fs-watch", &st->thread);
        if (res != LNV_OK) return res;
        st->thread_started = true;
        lnv_mutex_lock(&w->mu);
        while (!st->runloop_ready) {
            lnv_cond_wait(&st->ready_cv, &w->mu);
        }
        lnv_mutex_unlock(&w->mu);
    }

    rlen = strlen(root->canon_path);
    if (lnv_add_overflow_size(rlen, 1u, &ralloc)) return LNV_ERR_OVERFLOW;

    mr = (LnvFswMacRoot_ *)lnv_alloc(w->alloc, sizeof(LnvFswMacRoot_), LNV_ALIGNOF(LnvFswMacRoot_));
    if (mr == NULL) return LNV_ERR_OUT_OF_MEMORY;
    memset(mr, 0, sizeof(*mr));
    mr->root_path = (char *)lnv_alloc(w->alloc, ralloc, 1u);
    if (mr->root_path == NULL) {
        lnv_free(w->alloc, mr, sizeof(LnvFswMacRoot_), LNV_ALIGNOF(LnvFswMacRoot_));
        return LNV_ERR_OUT_OF_MEMORY;
    }
    memcpy(mr->root_path, root->canon_path, rlen);
    mr->root_path[rlen] = '\0';
    mr->root_len = rlen;
    mr->root_alloc = ralloc;
    mr->w = w;
    mr->id = root->id;
    mr->flags = root->flags;

    cf_path = CFStringCreateWithCString(kCFAllocatorDefault, mr->root_path, kCFStringEncodingUTF8);
    if (cf_path == NULL) {
        lnv_free(w->alloc, mr->root_path, mr->root_alloc, 1u);
        lnv_free(w->alloc, mr, sizeof(LnvFswMacRoot_), LNV_ALIGNOF(LnvFswMacRoot_));
        return LNV_ERR_OUT_OF_MEMORY;
    }
    cf_paths = CFArrayCreate(kCFAllocatorDefault, (const void **)&cf_path, 1, &kCFTypeArrayCallBacks);
    CFRelease(cf_path);
    if (cf_paths == NULL) {
        lnv_free(w->alloc, mr->root_path, mr->root_alloc, 1u);
        lnv_free(w->alloc, mr, sizeof(LnvFswMacRoot_), LNV_ALIGNOF(LnvFswMacRoot_));
        return LNV_ERR_OUT_OF_MEMORY;
    }

    memset(&ctx, 0, sizeof(ctx));
    ctx.info = mr;
    /* RFC-0035 OQ-3 A: latency = min(debounce_ms, 50) / 1000.0. */
    latency = (CFAbsoluteTime)((w->debounce_ms < 50u ? w->debounce_ms : 50u) / 1000.0);

    stream = FSEventStreamCreate(kCFAllocatorDefault,
                                 lnv_fsw_mac_fsevents_cb_,
                                 &ctx,
                                 cf_paths,
                                 kFSEventStreamEventIdSinceNow,
                                 latency,
                                 kFSEventStreamCreateFlagFileEvents |
                                 kFSEventStreamCreateFlagNoDefer);
    CFRelease(cf_paths);
    if (stream == NULL) {
        lnv_free(w->alloc, mr->root_path, mr->root_alloc, 1u);
        lnv_free(w->alloc, mr, sizeof(LnvFswMacRoot_), LNV_ALIGNOF(LnvFswMacRoot_));
        return LNV_ERR_IO;
    }

    mr->stream = stream;
    lnv_mutex_lock(&w->mu);
    if (st->cmd_source == NULL || st->runloop == NULL) {
        lnv_mutex_unlock(&w->mu);
        CFRelease(stream);
        lnv_free(w->alloc, mr->root_path, mr->root_alloc, 1u);
        lnv_free(w->alloc, mr, sizeof(LnvFswMacRoot_), LNV_ALIGNOF(LnvFswMacRoot_));
        return LNV_ERR_OUT_OF_MEMORY;
    }
    root->be_root = mr;
    st->cmd_kind = LNV_FSW_MAC_CMD_ADD_;
    st->cmd_root = mr;
    st->cmd_done = false;
    st->cmd_result = LNV_OK;
    CFRunLoopSourceSignal(st->cmd_source);
    CFRunLoopWakeUp(st->runloop);
    while (!st->cmd_done) {
        lnv_cond_wait(&st->ready_cv, &w->mu);
    }
    res = st->cmd_result;
    if (res != LNV_OK) {
        root->be_root = NULL;
    }
    lnv_mutex_unlock(&w->mu);

    if (res != LNV_OK) {
        lnv_free(w->alloc, mr->root_path, mr->root_alloc, 1u);
        lnv_free(w->alloc, mr, sizeof(LnvFswMacRoot_), LNV_ALIGNOF(LnvFswMacRoot_));
        return res;
    }
    return LNV_OK;
}

void lnv_fsw_be_remove_(LnvFsWatch *w, LnvFswRoot_ *root)
{
    LnvFswMacState_ *st = (LnvFswMacState_ *)w->be;
    LnvFswMacRoot_ *mr = (LnvFswMacRoot_ *)root->be_root;
    if (mr == NULL) return;
    if (st != NULL && st->thread_started && st->runloop != NULL && st->cmd_source != NULL) {
        lnv_mutex_lock(&w->mu);
        st->cmd_kind = LNV_FSW_MAC_CMD_REMOVE_;
        st->cmd_root = mr;
        st->cmd_done = false;
        CFRunLoopSourceSignal(st->cmd_source);
        CFRunLoopWakeUp(st->runloop);
        while (!st->cmd_done) {
            lnv_cond_wait(&st->ready_cv, &w->mu);
        }
        root->be_root = NULL;
        lnv_mutex_unlock(&w->mu);
    } else if (mr->stream != NULL) {
        FSEventStreamStop(mr->stream);
        FSEventStreamInvalidate(mr->stream);
        FSEventStreamRelease(mr->stream);
        mr->stream = NULL;
        lnv_mutex_lock(&w->mu);
        root->be_root = NULL;
        lnv_mutex_unlock(&w->mu);
    }
    if (mr->root_path != NULL) lnv_free(w->alloc, mr->root_path, mr->root_alloc, 1u);
    lnv_free(w->alloc, mr, sizeof(LnvFswMacRoot_), LNV_ALIGNOF(LnvFswMacRoot_));
}

#endif /* LNV_PLATFORM_MACOS */
