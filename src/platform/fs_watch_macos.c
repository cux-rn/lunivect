/*
 * Lunivect Platform - macOS FSEvents directory watcher backend (RFC-0035, T5-OPUS-S).
 * SPDX-License-Identifier: MIT
 *
 * One thread with a run loop per LnvFsWatch, which serves all of its FSEventStreamRef roots.
 * latency = min(debounce_ms, 50) / 1000.0 (OQ-3 A).
 *
 * An event of FSEvents is a path and flags that add up over time ("created, renamed and removed"), without an order
 * and without the other half of a rename. So the flags only say where to look: what is reported is what lstat()
 * finds there now, and a directory that may be new is reported as REMOVED + CREATED with everything inside. There is
 * no RENAMED. Symlinks are never followed.
 */
#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#  define _DARWIN_C_SOURCE 1
#endif
#include "fs_watch_internal.h"

#if defined(LNV_PLATFORM_MACOS)

#include "lunivect/core/memory.h"
#include "lunivect/core/text.h"
#include "lunivect/core/time.h"

#include <CoreFoundation/CoreFoundation.h>
/* An old header in there declares a global variable `pi`, which local ones of the single-file build would shadow. */
#define pi lnv_fsw_carbon_pi_
#include <CoreServices/CoreServices.h>
#undef pi

#include <dirent.h>
#include <errno.h>
#include <limits.h>
#ifndef PATH_MAX
#  define PATH_MAX 4096
#endif
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/attr.h>
#include <sys/stat.h>
#include <unistd.h>

#define LNV_FSW_MAC_PACKED_ __attribute__((aligned(4), packed)) /* as getattrlist() fills it */

typedef struct LnvFswMacRoot_ {
    LnvFsWatch *w;
    LnvFsWatchId id;
    LnvFsWatchFlags flags;
    char *root_path;
    size_t root_len;
    size_t root_alloc;
    char *full_path;            /* ATTR_CMN_FULLPATH recorded at add(), for whole-path spelling checks */
    size_t full_len;
    size_t full_alloc;
    dev_t dev;                  /* of the root, to tell whether it is still the same directory */
    ino_t ino;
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

static void lnv_fsw_mac_timer_cb_(CFRunLoopTimerRef timer, void *info);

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

/* Calls wake_fn if something is due, or sets the timer for it. */
static void lnv_fsw_mac_announce_(LnvFsWatch *w)
{
    bool wake;
    int64_t now_ns = lnv_time_now_ns();
    lnv_mutex_lock(&w->mu);
    wake = lnv_fsw_prepare_wake_locked_(w, now_ns);
    lnv_fsw_mac_schedule_wake_timer_locked_(w, (LnvFswMacState_ *)w->be, now_ns);
    lnv_mutex_unlock(&w->mu);
    lnv_fsw_log_pending_(w);
    if (wake) lnv_fsw_invoke_wake_(w);
}

static void lnv_fsw_mac_timer_cb_(CFRunLoopTimerRef timer, void *info)
{
    LnvFsWatch *w = (LnvFsWatch *)info;
    LNV_UNUSED(timer);
    (void)lnv_atomic_fetch_add_u64(&w->worker_wake_count, 1u, LNV_ORDER_RELAXED);
    lnv_fsw_mac_announce_(w);
}

static void lnv_fsw_mac_cmd_cb_(void *info)
{
    LnvFsWatch *w = (LnvFsWatch *)info;
    LnvFswMacState_ *st = (LnvFswMacState_ *)w->be;
    LnvFswMacCmdKind_ kind;
    LnvFswMacRoot_ *mr;
    LnvResult res = LNV_OK;

    (void)lnv_atomic_fetch_add_u64(&w->worker_wake_count, 1u, LNV_ORDER_RELAXED);
    lnv_mutex_lock(&w->mu);
    kind = st->cmd_kind;
    mr = st->cmd_root;
    st->cmd_kind = LNV_FSW_MAC_CMD_NONE_;
    st->cmd_root = NULL;
    lnv_mutex_unlock(&w->mu);

    /* The application polled and left something. That signal may have been joined with the one for a command. */
    lnv_fsw_mac_announce_(w);
    if (kind == LNV_FSW_MAC_CMD_NONE_) return;
    if (kind == LNV_FSW_MAC_CMD_ADD_) {
        lnv_fsw_mac_schedule_stream_(mr->stream);
        if (!FSEventStreamStart(mr->stream)) {
            FSEventStreamInvalidate(mr->stream);
            FSEventStreamRelease(mr->stream);
            mr->stream = NULL;
            res = LNV_ERR_IO;
        }
    } else if (kind == LNV_FSW_MAC_CMD_REMOVE_ && mr->stream != NULL) {
        FSEventStreamStop(mr->stream);
        FSEventStreamInvalidate(mr->stream);
        FSEventStreamRelease(mr->stream);
        mr->stream = NULL;
    }
    lnv_mutex_lock(&w->mu);
    st->cmd_result = res;
    st->cmd_done = true;
    lnv_cond_broadcast(&st->ready_cv);
    lnv_mutex_unlock(&w->mu);
    if (kind == LNV_FSW_MAC_CMD_STOP_) CFRunLoopStop(CFRunLoopGetCurrent());
}

/* ==== From an event to what is there now ==================================================== */

/* The lock is only held for the queue, not while the disk is read: remove() waits for this thread, so the root stays
 * valid. Returns false if there is no point in going on. */
static bool lnv_fsw_mac_push_(LnvFswMacRoot_ *mr, LnvFsWatchKind kind, uint32_t is_dir, const char *rel, size_t len)
{
    LnvFsWatch *w = mr->w;
    const LnvFswRoot_ *root;
    bool go_on;
    lnv_mutex_lock(&w->mu);
    (void)lnv_fsw_push_event_locked_(w, mr->id, kind, is_dir, false, rel, len, NULL, 0u, lnv_time_now_ns());
    root = lnv_fsw_find_root_locked_(w, mr->id);
    go_on = !w->stopping && root != NULL && root->active && !root->overflow_pending;
    lnv_mutex_unlock(&w->mu);
    return go_on;
}

static void lnv_fsw_mac_overflow_(LnvFswMacRoot_ *mr)
{
    lnv_mutex_lock(&mr->w->mu);
    lnv_fsw_mark_overflow_locked_(mr->w, mr->id);
    lnv_mutex_unlock(&mr->w->mu);
}

/* Reports the contents of the directory `full` (which is `rel` below the root) as CREATED, directories before what
 * is in them. `full` has room for LNV_FSW_MAX_PATH_BYTES_ + 1 and is used up. */
static void lnv_fsw_mac_list_(LnvFswMacRoot_ *mr, char *full, size_t top_len)
{
    const LnvAllocator *a = mr->w->alloc;
    const size_t rel_at = mr->root_len + (full[mr->root_len] == '/' ? 1u : 0u);
    const bool skip_hidden = (mr->flags & LNV_FS_WATCH_IGNORE_HIDDEN) != 0u;
    /* Directories to be listed, one zero-terminated path after the other, without the part up to `top_len`. */
    char *pending = NULL;
    size_t used = 0u, cap = 0u, len = top_len;
    for (;;) {
        DIR *dir;
        const struct dirent *ent;
        if (mr->w->test.on_list != NULL) mr->w->test.on_list(mr->w->test.on_list_user);
        if (lnv_atomic_load_u32(&mr->w->test.fail_open_err, LNV_ORDER_ACQUIRE) != 0u) {
            const uint32_t inj = lnv_atomic_exchange_u32(&mr->w->test.fail_open_err, 0u, LNV_ORDER_ACQ_REL);
            if (inj != 0u) {
                errno = (int)inj;
                dir = NULL;
            } else {
                dir = opendir(full);
            }
        } else {
            dir = opendir(full);
        }
        if (mr->w->test.on_list != NULL) mr->w->test.on_list(mr->w->test.on_list_user);
        if (dir == NULL) {
            const int err = errno;
            /* Missing, replaced, or unreadable (EACCES/EPERM) directories are skipped without OVERFLOW (KI-388). */
            if (err != ENOENT && err != ENOTDIR && err != EACCES && err != EPERM) {
                lnv_fsw_mac_overflow_(mr);
                if (pending != NULL) lnv_free(a, pending, cap, 1u);
                return;
            }
        }
        while (dir != NULL) {
            size_t name_len;
            size_t child_len;
            struct stat sb;
            bool is_dir;
            if (lnv_atomic_load_u32(&mr->w->test.fail_list_err, LNV_ORDER_ACQUIRE) != 0u) {
                const uint32_t inj = lnv_atomic_exchange_u32(&mr->w->test.fail_list_err, 0u, LNV_ORDER_ACQ_REL);
                if (inj != 0u) {
                    lnv_fsw_mac_overflow_(mr);
                    closedir(dir);
                    if (pending != NULL) lnv_free(a, pending, cap, 1u);
                    return;
                }
            }
            errno = 0;
            ent = readdir(dir);
            if (ent == NULL) {
                if (errno != 0) {
                    lnv_fsw_mac_overflow_(mr);
                    closedir(dir);
                    if (pending != NULL) lnv_free(a, pending, cap, 1u);
                    return;
                }
                break;
            }
            name_len = strlen(ent->d_name);
            child_len = len + 1u + name_len;
            if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) continue;
            if (skip_hidden && ent->d_name[0] == '.') continue;
            if (!lnv_utf8_validate(ent->d_name, name_len, NULL) || child_len > LNV_FSW_MAX_PATH_BYTES_) {
                lnv_fsw_note_bad_name_(mr->w);
                continue;
            }
            full[len] = '/';
            memcpy(full + len + 1u, ent->d_name, name_len + 1u);
            is_dir = ent->d_type == DT_DIR;
            if (ent->d_type == DT_UNKNOWN) {
                if (lstat(full, &sb) != 0) continue;
                is_dir = S_ISDIR(sb.st_mode);
            }
            if (!lnv_fsw_mac_push_(mr, LNV_FS_WATCH_CREATED, is_dir ? 1u : 0u, full + rel_at, child_len - rel_at)) {
                closedir(dir);
                if (pending != NULL) lnv_free(a, pending, cap, 1u);
                return;
            }
            if (is_dir) {
                const size_t need = child_len - top_len + 1u;
                if (need > cap - used) {
                    size_t grown = cap == 0u ? 4096u : cap * 2u;
                    char *more;
                    while (grown - used < need) grown *= 2u;
                    more = (char *)lnv_alloc(a, grown, 1u);
                    if (more == NULL) {
                        lnv_fsw_mac_overflow_(mr);
                        closedir(dir);
                        if (pending != NULL) lnv_free(a, pending, cap, 1u);
                        return;
                    }
                    if (pending != NULL) {
                        memcpy(more, pending, used);
                        lnv_free(a, pending, cap, 1u);
                    }
                    pending = more;
                    cap = grown;
                }
                memcpy(pending + used, full + top_len, need);
                used += need;
            }
        }
        if (dir != NULL) closedir(dir);
        if (mr->w->test.on_list != NULL) mr->w->test.on_list(mr->w->test.on_list_user);
        if (used == 0u) break;
        /* The last one added. */
        --used;
        while (used > 0u && pending[used - 1u] != '\0') --used;
        len = top_len + strlen(pending + used);
        memcpy(full + top_len, pending + used, len - top_len + 1u);
    }
    if (pending != NULL) lnv_free(a, pending, cap, 1u);
}

typedef struct LnvFswMacFullPathBuf_ {
    uint32_t length;
    attribute_set_t returned;
    attrreference_t fullpath;
    char text[LNV_FSW_MAX_PATH_BYTES_ + 1u + 64u];
} LNV_FSW_MAC_PACKED_ LnvFswMacFullPathBuf_;

/* Queries the canonical spelling of `path` via ATTR_CMN_FULLPATH with full buffer bounds checks.
 * Returns 1 on success, 0 if the path does not exist (ENOENT/ENOTDIR), or -1 if unavailable. */
static int lnv_fsw_mac_get_fullpath_(const char *path, char *out_buf, size_t out_cap, size_t *out_len)
{
    LnvFswMacFullPathBuf_ out;
    struct attrlist wanted;
    const size_t ref_off = offsetof(LnvFswMacFullPathBuf_, fullpath);
    size_t data_off, data_len, slen;
    const char *p;
    const void *nul;

    memset(&wanted, 0, sizeof(wanted));
    memset(&out, 0, sizeof(out));
    wanted.bitmapcount = ATTR_BIT_MAP_COUNT;
    wanted.commonattr = ATTR_CMN_RETURNED_ATTRS | ATTR_CMN_FULLPATH;
    if (getattrlist(path, &wanted, &out, sizeof(out), FSOPT_NOFOLLOW) != 0) {
        return (errno == ENOENT || errno == ENOTDIR) ? 0 : -1;
    }
    if ((size_t)out.length < ref_off + sizeof(out.fullpath) || (size_t)out.length > sizeof(out)) {
        return -1;
    }
    if ((out.returned.commonattr & ATTR_CMN_FULLPATH) == 0u) return -1;
    if (out.fullpath.attr_dataoffset < 0) return -1;
    data_off = (size_t)out.fullpath.attr_dataoffset;
    data_len = (size_t)out.fullpath.attr_length;
    if (data_off > (size_t)out.length - ref_off) return -1;
    if (data_len == 0u || data_len > (size_t)out.length - ref_off - data_off) return -1;
    p = (const char *)&out + ref_off + data_off;
    nul = memchr(p, '\0', data_len);
    if (nul == NULL) return -1;
    slen = (size_t)((const char *)nul - p);
    while (slen > 1u && p[slen - 1u] == '/') --slen;
    if (slen >= out_cap) return -1;
    memcpy(out_buf, p, slen);
    out_buf[slen] = '\0';
    if (out_len != NULL) *out_len = slen;
    return 1;
}

/* Most volumes find "a" when asked for "A". After a rename from one to the other only the new spelling exists.
 * Compare the whole ATTR_CMN_FULLPATH so ancestor and intermediate directory case renames are caught too.
 * A file with several hard links may answer with the path of another one: then only a change of case is certain. */
static bool lnv_fsw_mac_is_spelled_(const char *path, const char *expected_full, size_t expected_len, bool hard_links)
{
    char actual[LNV_FSW_MAX_PATH_BYTES_ + 1u];
    size_t actual_len = 0u;
    int got = lnv_fsw_mac_get_fullpath_(path, actual, sizeof(actual), &actual_len);
    if (got < 0) return true; /* cannot tell */
    if (got == 0) return false;
    if (actual_len == expected_len && memcmp(actual, expected_full, actual_len) == 0) return true;
    return hard_links && strcasecmp(actual, expected_full) != 0;
}

static void lnv_fsw_mac_look_(LnvFswMacRoot_ *mr, const char *path, FSEventStreamEventFlags fl)
{
    const FSEventStreamEventFlags moved = kFSEventStreamEventFlagItemCreated | kFSEventStreamEventFlagItemRemoved |
                                          kFSEventStreamEventFlagItemRenamed | kFSEventStreamEventFlagMount |
                                          kFSEventStreamEventFlagUnmount;
    const bool was_dir = (fl & kFSEventStreamEventFlagItemIsDir) != 0u;
    const bool was_file = (fl & (kFSEventStreamEventFlagItemIsFile | kFSEventStreamEventFlagItemIsSymlink)) != 0u;
    char full[LNV_FSW_MAX_PATH_BYTES_ + 1u];
    char expected[LNV_FSW_MAX_PATH_BYTES_ + 1u];
    const char *expected_ptr = full;
    size_t full_len = strlen(path), len, expected_len;
    const char *rel;
    struct stat sb;

    while (full_len > mr->root_len && path[full_len - 1u] == '/') --full_len;
    if (full_len <= mr->root_len || memcmp(path, mr->root_path, mr->root_len) != 0) return;
    if (full_len > LNV_FSW_MAX_PATH_BYTES_ || !lnv_utf8_validate(path, full_len, NULL)) {
        lnv_fsw_note_bad_name_(mr->w);
        return;
    }
    memcpy(full, path, full_len);
    full[full_len] = '\0';
    rel = full + mr->root_len;
    if (*rel == '/') ++rel;
    else if (mr->root_path[mr->root_len - 1u] != '/') return; /* "/a/bc" is not below "/a/b" */
    len = strlen(rel);
    if (len == 0u) return;
    if ((mr->flags & LNV_FS_WATCH_RECURSIVE) == 0u && memchr(rel, '/', len) != NULL) return;
    if ((mr->flags & LNV_FS_WATCH_IGNORE_HIDDEN) != 0u && lnv_fsw_path_has_dot_segment_(rel, len)) return;

    expected_len = full_len;
    if (mr->full_path != NULL &&
        (mr->full_len != mr->root_len || memcmp(mr->full_path, mr->root_path, mr->root_len) != 0)) {
        const bool need_sep = mr->full_len == 0u || mr->full_path[mr->full_len - 1u] != '/';
        const size_t sep_len = need_sep ? 1u : 0u;
        if (mr->full_len + sep_len + len <= LNV_FSW_MAX_PATH_BYTES_) {
            memcpy(expected, mr->full_path, mr->full_len);
            if (need_sep) expected[mr->full_len] = '/';
            memcpy(expected + mr->full_len + sep_len, rel, len + 1u);
            expected_ptr = expected;
            expected_len = mr->full_len + sep_len + len;
        } else {
            expected_ptr = NULL; /* too long to compare */
        }
    }

    if (lstat(full, &sb) != 0 ||
        (expected_ptr != NULL && !lnv_fsw_mac_is_spelled_(full, expected_ptr, expected_len,
                                                          !S_ISDIR(sb.st_mode) && sb.st_nlink > 1))) {
        const uint32_t is_dir = was_dir == was_file ? LNV_FSW_DIR_UNKNOWN_ : was_dir ? 1u : 0u;
        (void)lnv_fsw_mac_push_(mr, LNV_FS_WATCH_REMOVED, is_dir, rel, len);
        return;
    }
    if (!S_ISDIR(sb.st_mode)) {
        /* The flags of a file that was just created stay for a while, so "created" may be old news: say both. */
        LnvFsWatchKind kind = 0u;
        if ((fl & (kFSEventStreamEventFlagItemRemoved | kFSEventStreamEventFlagItemRenamed |
                   kFSEventStreamEventFlagItemModified)) != 0u) {
            kind |= LNV_FS_WATCH_MODIFIED;
        }
        if ((fl & kFSEventStreamEventFlagItemCreated) != 0u) kind |= LNV_FS_WATCH_CREATED;
        if (kind == 0u) kind = LNV_FS_WATCH_ATTR;
        if (was_dir && !lnv_fsw_mac_push_(mr, LNV_FS_WATCH_REMOVED, 1u, rel, len)) return;
        (void)lnv_fsw_mac_push_(mr, kind, 0u, rel, len);
        return;
    }
    if ((fl & moved) == 0u) {
        (void)lnv_fsw_mac_push_(mr, LNV_FS_WATCH_ATTR, 1u, rel, len);
        return;
    }
    /* A directory that was only created replaces nothing the application knows. */
    if (((fl & moved) != kFSEventStreamEventFlagItemCreated || was_file) &&
        !lnv_fsw_mac_push_(mr, LNV_FS_WATCH_REMOVED, LNV_FSW_DIR_UNKNOWN_, rel, len)) {
        return;
    }
    if (lnv_fsw_mac_push_(mr, LNV_FS_WATCH_CREATED, 1u, rel, len) && (mr->flags & LNV_FS_WATCH_RECURSIVE) != 0u) {
        lnv_fsw_mac_list_(mr, full, full_len);
    }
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
    const char *const *paths = (const char *const *)event_paths;
    size_t i;
    LNV_UNUSED(stream_ref);
    LNV_UNUSED(event_ids);

    (void)lnv_atomic_fetch_add_u64(&w->worker_wake_count, 1u, LNV_ORDER_RELAXED);
    for (i = 0; i < num_events && !mr->gone; ++i) {
        const FSEventStreamEventFlags fl = event_flags[i];
        if ((fl & (kFSEventStreamEventFlagRootChanged | kFSEventStreamEventFlagUnmount)) != 0u) {
            /* Something on the way to the root, or below it, changed: is it still there? */
            struct stat sb;
            if (lstat(mr->root_path, &sb) != 0 || sb.st_dev != mr->dev || sb.st_ino != mr->ino ||
                !lnv_fsw_mac_is_spelled_(mr->root_path, mr->full_path, mr->full_len, false)) {
                mr->gone = true;
                lnv_mutex_lock(&w->mu);
                lnv_fsw_mark_root_gone_locked_(w, mr->id);
                lnv_mutex_unlock(&w->mu);
                break;
            }
        }
        if ((fl & (kFSEventStreamEventFlagMustScanSubDirs | kFSEventStreamEventFlagUserDropped |
                   kFSEventStreamEventFlagKernelDropped | kFSEventStreamEventFlagRootChanged)) != 0u) {
            lnv_fsw_mac_overflow_(mr);
        } else if (paths[i] != NULL) {
            lnv_fsw_mac_look_(mr, paths[i], fl);
        }
    }
    lnv_fsw_mac_announce_(w);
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

static void lnv_fsw_mac_free_root_(const LnvAllocator *a, LnvFswMacRoot_ *mr)
{
    if (mr == NULL) return;
    if (mr->full_path != NULL) lnv_free(a, mr->full_path, mr->full_alloc, 1u);
    if (mr->root_path != NULL) lnv_free(a, mr->root_path, mr->root_alloc, 1u);
    lnv_free(a, mr, sizeof(LnvFswMacRoot_), LNV_ALIGNOF(LnvFswMacRoot_));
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
    char full_buf[LNV_FSW_MAX_PATH_BYTES_ + 1u];
    const char *src_full;
    size_t rlen, ralloc, flen = 0u, falloc;
    struct stat sb;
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

    if (lstat(root->canon_path, &sb) != 0) return lnv_fsw_mac_map_errno_(errno);
    rlen = strlen(root->canon_path);
    if (lnv_add_overflow_size(rlen, 1u, &ralloc)) return LNV_ERR_OVERFLOW;

    mr = (LnvFswMacRoot_ *)lnv_alloc(w->alloc, sizeof(LnvFswMacRoot_), LNV_ALIGNOF(LnvFswMacRoot_));
    if (mr == NULL) return LNV_ERR_OUT_OF_MEMORY;
    memset(mr, 0, sizeof(*mr));
    mr->root_path = (char *)lnv_alloc(w->alloc, ralloc, 1u);
    if (mr->root_path == NULL) {
        lnv_fsw_mac_free_root_(w->alloc, mr);
        return LNV_ERR_OUT_OF_MEMORY;
    }
    memcpy(mr->root_path, root->canon_path, rlen);
    mr->root_path[rlen] = '\0';
    mr->root_len = rlen;
    mr->root_alloc = ralloc;
    if (lnv_fsw_mac_get_fullpath_(mr->root_path, full_buf, sizeof(full_buf), &flen) == 1) {
        src_full = full_buf;
    } else {
        src_full = mr->root_path;
        flen = rlen;
    }
    if (lnv_add_overflow_size(flen, 1u, &falloc)) {
        lnv_fsw_mac_free_root_(w->alloc, mr);
        return LNV_ERR_OVERFLOW;
    }
    mr->full_path = (char *)lnv_alloc(w->alloc, falloc, 1u);
    if (mr->full_path == NULL) {
        lnv_fsw_mac_free_root_(w->alloc, mr);
        return LNV_ERR_OUT_OF_MEMORY;
    }
    memcpy(mr->full_path, src_full, flen);
    mr->full_path[flen] = '\0';
    mr->full_len = flen;
    mr->full_alloc = falloc;
    mr->w = w;
    mr->id = root->id;
    mr->flags = root->flags;
    mr->dev = sb.st_dev;
    mr->ino = sb.st_ino;

    cf_path = CFStringCreateWithCString(kCFAllocatorDefault, mr->root_path, kCFStringEncodingUTF8);
    if (cf_path == NULL) {
        lnv_fsw_mac_free_root_(w->alloc, mr);
        return LNV_ERR_OUT_OF_MEMORY;
    }
    cf_paths = CFArrayCreate(kCFAllocatorDefault, (const void **)&cf_path, 1, &kCFTypeArrayCallBacks);
    CFRelease(cf_path);
    if (cf_paths == NULL) {
        lnv_fsw_mac_free_root_(w->alloc, mr);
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
                                 kFSEventStreamCreateFlagWatchRoot |
                                 kFSEventStreamCreateFlagNoDefer);
    CFRelease(cf_paths);
    if (stream == NULL) {
        lnv_fsw_mac_free_root_(w->alloc, mr);
        return LNV_ERR_IO;
    }

    mr->stream = stream;
    lnv_mutex_lock(&w->mu);
    if (st->cmd_source == NULL || st->runloop == NULL) {
        lnv_mutex_unlock(&w->mu);
        FSEventStreamRelease(stream);
        lnv_fsw_mac_free_root_(w->alloc, mr);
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
        lnv_fsw_mac_free_root_(w->alloc, mr);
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
    lnv_fsw_mac_free_root_(w->alloc, mr);
}

void lnv_fsw_be_kick_(LnvFsWatch *w)
{
    LnvFswMacState_ *st = (LnvFswMacState_ *)w->be;
    if (!st->thread_started) return;
    lnv_mutex_lock(&w->mu);
    if (st->cmd_source != NULL && st->runloop != NULL) {
        CFRunLoopSourceSignal(st->cmd_source);
        CFRunLoopWakeUp(st->runloop);
    }
    lnv_mutex_unlock(&w->mu);
}

#endif /* LNV_PLATFORM_MACOS */
