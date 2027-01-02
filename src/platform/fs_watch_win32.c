/*
 * Lunivect Platform - Windows directory watcher backend (RFC-0035, T5-OPUS-S).
 * SPDX-License-Identifier: MIT
 *
 * One completion port and one worker thread per LnvFsWatch, started by the first add(). When idle the worker blocks
 * without a timeout. ReadDirectoryChangesExW (Windows 10 1709) says what is a directory. The old
 * ReadDirectoryChangesW does not, and what has that name now may be something else, so the type stays unknown until
 * the worker has caught up and looks it up (through `todo`, too).
 *
 * The system reports a directory that arrives with its contents as one event, so the worker lists it (`todo`), and
 * the directories inside one after the other. It does so when the port was found empty, because then the paths of
 * the events are those of the disk. What changed between the last event and the listing arrives afterwards, so a
 * listed directory stays in `todo` until the port was found empty once more: a rename that touches it is not
 * reported as RENAMED, but as REMOVED + CREATED, and it is listed again.
 */
#include "fs_watch_internal.h"

#if defined(LNV_PLATFORM_WINDOWS)

#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#  define NOMINMAX
#endif
#include <windows.h>

#include "lunivect/core/memory.h"
#include "lunivect/core/text.h"
#include "lunivect/core/time.h"
#include "../core/os_path.h"

#include <string.h>
#include <wchar.h>

#define LNV_FSW_WIN_BUF_BYTES_       65536u /* SMB hard cap (Microsoft Learn) */
#define LNV_FSW_WIN_NOTIFY_FILTER_   (FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_DIR_NAME | \
                                      FILE_NOTIFY_CHANGE_ATTRIBUTES | FILE_NOTIFY_CHANGE_SIZE | \
                                      FILE_NOTIFY_CHANGE_LAST_WRITE | FILE_NOTIFY_CHANGE_CREATION)
#define LNV_FSW_WIN_INFO_EXTENDED_   2 /* ReadDirectoryNotifyExtendedInformation */
/* Without the volume, which a move cannot change, and as it was opened: that is one question to the file system. */
#define LNV_FSW_WIN_PLACE_FLAGS_     (VOLUME_NAME_NONE | FILE_NAME_OPENED)
#define LNV_FSW_WIN_KEY_WAKE_        ((ULONG_PTR)1u) /* never the address of a root */

#define LNV_FSW_WIN_QUIET_           2u  /* the port counts as empty after this many looks in a row */
#define LNV_FSW_WIN_MAX_BUSY_        64u /* under a steady stream of events directories are listed after this many */
#define LNV_FSW_WIN_LIST_BATCH_      16u /* directories listed before the port is looked at again */
#define LNV_FSW_WIN_NAMES_BYTES_     (32u * 1024u)
/* A directory cannot be renamed while something in it is open, and listing opens it. Programs that make a directory,
 * fill it and rename it are left alone until nothing has happened for this long. */
#define LNV_FSW_WIN_PAUSE_NS_        (20ll * LNV_NS_PER_MS)
/* A directory that is there but cannot be listed: another program has it open without sharing it, or there is no
 * permission. It is tried again as long as it exists, first quickly, then after 2 s, 4 s and so on up to 64 s. */
#define LNV_FSW_WIN_RETRY_NS_        (50ll * LNV_NS_PER_MS)
#define LNV_FSW_WIN_SLOW_RETRY_NS_   (2ll * LNV_NS_PER_SEC)
#define LNV_FSW_WIN_MAX_TRIES_       20u
#define LNV_FSW_WIN_MAX_SLOWER_      5u

typedef struct LnvFswWinExtInfo_ {
    DWORD NextEntryOffset;
    DWORD Action;
    LARGE_INTEGER CreationTime;
    LARGE_INTEGER LastModificationTime;
    LARGE_INTEGER LastChangeTime;
    LARGE_INTEGER LastAccessTime;
    LARGE_INTEGER AllocatedLength;
    LARGE_INTEGER FileSize;
    DWORD FileAttributes;
    union {
        DWORD ReparsePointTag;
        DWORD EaSize;
    } u;
    LARGE_INTEGER FileId;
    LARGE_INTEGER ParentFileId;
    DWORD FileNameLength;
    WCHAR FileName[1];
} LnvFswWinExtInfo_;

typedef BOOL (WINAPI *LnvFswReadDirChangesExWFn_)(
    HANDLE hDirectory,
    LPVOID lpBuffer,
    DWORD nBufferLength,
    BOOL bWatchSubtree,
    DWORD dwNotifyFilter,
    LPDWORD lpBytesReturned,
    LPOVERLAPPED lpOverlapped,
    LPOVERLAPPED_COMPLETION_ROUTINE lpCompletionRoutine,
    int InfoClass);

typedef struct LnvFswWinTodo_ {
    char *path;                 /* relative to the root, with '/' */
    size_t len;
    bool listed;
    bool changed;               /* old API: MODIFIED if it is a file, nothing if it is a directory */
    uint32_t tries;
    int64_t retry_ns;
} LnvFswWinTodo_;

typedef struct LnvFswWinRoot_ {
    struct LnvFswWinRoot_ *next;
    LnvFsWatch *w;
    LnvFsWatchId id;
    LnvFsWatchFlags flags;
    HANDLE dir;
    OVERLAPPED ov;
    uint8_t *buf;
    LnvOsPath_ path;            /* with "\\?\" */
    WCHAR *place;               /* where the open directory was at add(), and room to ask again */
    DWORD place_chars;
    size_t place_alloc;
    bool use_ex;
    bool io_in_flight;          /* the system owns `ov` and `buf` */
    bool cancel_issued;
    bool closing;               /* remove() waits until the worker is done with it */
    bool listing;               /* the worker uses it without the lock */
    bool gone;

    /* A new root waits here until the worker has started the first read: a read ends with the thread that issued it. */
    bool start_wanted;
    LnvResult start_result;

    bool has_pending_rename;
    uint32_t pending_rename_is_dir;
    bool pending_rename_hidden;
    bool pending_rename_removed;
    char pending_rename_old[LNV_FSW_MAX_PATH_BYTES_ + 1u];
    size_t pending_rename_old_len;
    uint64_t removed_hash;      /* of the path, if the last record was FILE_ACTION_REMOVED; else 0 */

    /* Directories to be listed; the first `todo_listed` ones are, but not settled yet. */
    LnvFswWinTodo_ *todo;
    uint32_t todo_count, todo_cap, todo_listed;
} LnvFswWinRoot_;

typedef struct LnvFswWinState_ {
    HANDLE iocp;
    LnvThread *thread;
    LnvFswReadDirChangesExWFn_ read_dir_ex;
    LnvCondVar cv;
    bool thread_started;
    LnvFswWinRoot_ *roots;
    uint8_t *names;             /* worker only */
} LnvFswWinState_;

static LnvResult lnv_fsw_win_map_err_(DWORD e)
{
    switch (e) {
    case ERROR_FILE_NOT_FOUND:
    case ERROR_PATH_NOT_FOUND:
    case ERROR_INVALID_NAME:
        return LNV_ERR_NOT_FOUND;
    case ERROR_ACCESS_DENIED:
    case ERROR_SHARING_VIOLATION:
        return LNV_ERR_ACCESS_DENIED;
    case ERROR_NOT_ENOUGH_MEMORY:
    case ERROR_OUTOFMEMORY:
        return LNV_ERR_OUT_OF_MEMORY;
    case ERROR_DIRECTORY:
    case ERROR_INVALID_PARAMETER:
        return LNV_ERR_INVALID_ARGUMENT;
    default:
        return LNV_ERR_IO;
    }
}

static bool lnv_fsw_win_is_root_gone_err_(DWORD e)
{
    switch (e) {
    case ERROR_ACCESS_DENIED:
    case ERROR_FILE_NOT_FOUND:
    case ERROR_PATH_NOT_FOUND:
    case ERROR_INVALID_HANDLE:
    case ERROR_DELETE_PENDING:
    case ERROR_BAD_NET_NAME:
    case ERROR_NETNAME_DELETED:
    case ERROR_UNEXP_NET_ERR:
    case ERROR_DEV_NOT_EXIST:
    case ERROR_NETWORK_UNREACHABLE:
    case ERROR_NOT_READY:
        return true;
    default:
        return false;
    }
}

/* Strips the volume prefix from a verified VOLUME_NAME_GUID or VOLUME_NAME_DOS path to obtain the volume-less tail
 * matching VOLUME_NAME_NONE (e.g. "\\?\Volume{...}\dir" or "\\?\D:\dir" -> "\dir"). Returns NULL if unrecognized. */
static const WCHAR *lnv_fsw_win_strip_volume_(const WCHAR *full, uint32_t len, uint32_t *out_len)
{
    uint32_t skip = 0u;
    if (len >= 11u && wcsncmp(full, L"\\\\?\\Volume{", 11u) == 0) {
        const WCHAR *brace = wcschr(full + 11u, L'}');
        if (brace == NULL) return NULL;
        skip = (uint32_t)((brace + 1) - full);
    } else if (len >= 8u && wcsncmp(full, L"\\\\?\\UNC\\", 8u) == 0) {
        /* Skip "\\?\UNC\server\share" to leave the share-relative "\..." path. */
        uint32_t p = 8u, seps = 0u;
        while (p < len && seps < 2u) {
            if (full[p] == L'\\') seps++;
            if (seps < 2u) p++;
        }
        skip = p;
    } else if (len >= 6u && wcsncmp(full, L"\\\\?\\", 4u) == 0 && full[5] == L':') {
        skip = 6u;
    } else {
        return NULL;
    }
    if (skip > len) return NULL;
    *out_len = len - skip;
    return full + skip;
}

/* Verifies `dir`'s final path via reopen+identity check using VOLUME_NAME_GUID (works on drive-less mounted volumes),
 * falling back to VOLUME_NAME_DOS (for UNC shares) and stripping the volume prefix to match VOLUME_NAME_NONE (KI-2055). */
static LnvResult lnv_fsw_win_verify_place_(const LnvAllocator *alloc, HANDLE dir, WCHAR *stack_buf, uint32_t stack_cap,
                                           WCHAR **out_heap, size_t *out_heap_bytes,
                                           const WCHAR **out_tail, uint32_t *out_tail_len, uint32_t *out_win_err)
{
    static const DWORD modes[2] = {VOLUME_NAME_GUID | FILE_NAME_OPENED, VOLUME_NAME_DOS | FILE_NAME_OPENED};
    int mi;
    *out_heap = NULL;
    *out_heap_bytes = 0u;
    *out_tail = NULL;
    *out_tail_len = 0u;
    if (out_win_err != NULL) *out_win_err = 0u;
    for (mi = 0; mi < 2; ++mi) {
        uint32_t n = 0u, err = 0u;
        LnvResult fr = lnv_os_final_path_(dir, stack_buf, stack_cap, modes[mi], &n, &err);
        if (fr == LNV_OK) {
            const WCHAR *tail = lnv_fsw_win_strip_volume_(stack_buf, n, out_tail_len);
            if (tail != NULL) {
                *out_tail = tail;
                return LNV_OK;
            }
            continue;
        }
        if (fr == LNV_ERR_LIMIT_EXCEEDED && n > 0u && n <= 32767u) {
            uint32_t cap = n;
            size_t cap_bytes = (size_t)cap * sizeof(WCHAR);
            WCHAR *big = (WCHAR *)lnv_alloc_array(alloc, (size_t)cap, sizeof(WCHAR), LNV_ALIGNOF(WCHAR));
            if (big == NULL) return LNV_ERR_OUT_OF_MEMORY;
            fr = lnv_os_final_path_(dir, big, cap, modes[mi], &n, &err);
            if (fr == LNV_OK) {
                const WCHAR *tail = lnv_fsw_win_strip_volume_(big, n, out_tail_len);
                if (tail != NULL) {
                    *out_heap = big;
                    *out_heap_bytes = cap_bytes;
                    *out_tail = tail;
                    return LNV_OK;
                }
            }
            lnv_free(alloc, big, cap_bytes, LNV_ALIGNOF(WCHAR));
            if (fr == LNV_ERR_BUSY) return LNV_ERR_BUSY;
            continue;
        }
        if (fr == LNV_ERR_BUSY) return LNV_ERR_BUSY;
        if (out_win_err != NULL && err != 0u) *out_win_err = err;
    }
    return LNV_ERR_IO;
}

/* Is the open directory gone, or not where it was when it was added? A rename of the root is not reported by the
 * system. */
static bool lnv_fsw_win_moved_(const LnvFswWinRoot_ *r)
{
    FILE_STANDARD_INFO fsi;
    WCHAR *now = r->place + r->place_chars + 1u;
    DWORD n;
    memset(&fsi, 0, sizeof(fsi));
    if (!GetFileInformationByHandleEx(r->dir, FileStandardInfo, &fsi, sizeof(fsi))) {
        return lnv_fsw_win_is_root_gone_err_(GetLastError());
    }
    if (fsi.DeletePending) return true;
    if (r->place_chars == 0u) return false;
    /* Fast path: one VOLUME_NAME_NONE query; if it matches the saved path, skip reopen verification (KI-2055). */
    n = GetFinalPathNameByHandleW(r->dir, now, r->place_chars + 1u, LNV_FSW_WIN_PLACE_FLAGS_);
    if (n == 0u) return lnv_fsw_win_is_root_gone_err_(GetLastError());
    if (lnv_atomic_load_u32(&r->w->test.mangle_place_once, LNV_ORDER_ACQUIRE) != 0u &&
        lnv_atomic_exchange_u32(&r->w->test.mangle_place_once, 0u, LNV_ORDER_ACQ_REL) != 0u && n > 0u) {
        now[0] = (now[0] == L'\\') ? L'?' : L'\\';
    }
    if (n == r->place_chars && CompareStringOrdinal(r->place, (int)n, now, (int)n, TRUE) == CSTR_EQUAL) {
        return false;
    }
    /* Mismatch (real move, or GetFinalPathNameByHandleW mangled under concurrent rename): verify before reporting. */
    (void)lnv_atomic_fetch_add_u32(&r->w->test.place_verify_calls, 1u, LNV_ORDER_RELAXED);
    {
        WCHAR stack_buf[1024];
        WCHAR *heap_buf = NULL;
        size_t heap_bytes = 0u;
        const WCHAR *vtail = NULL;
        uint32_t vlen = 0u, win_err = 0u;
        LnvResult vr = lnv_fsw_win_verify_place_(r->w->alloc, r->dir, stack_buf, (uint32_t)LNV_ARRAY_COUNT(stack_buf),
                                                 &heap_buf, &heap_bytes, &vtail, &vlen, &win_err);
        bool moved = false;
        if (vr == LNV_OK) {
            moved = vlen != r->place_chars || CompareStringOrdinal(r->place, (int)vlen, vtail, (int)vlen, TRUE) != CSTR_EQUAL;
        } else if (vr == LNV_ERR_BUSY || vr == LNV_ERR_OUT_OF_MEMORY) {
            moved = false; /* concurrent rename or OOM: recheck on next poll */
        } else {
            moved = true;  /* neither GUID nor DOS verification supported: trust the raw VOLUME_NAME_NONE mismatch */
        }
        if (heap_buf != NULL) lnv_free(r->w->alloc, heap_buf, heap_bytes, LNV_ALIGNOF(WCHAR));
        return moved;
    }
}

static LnvResult lnv_fsw_win_save_place_(LnvFsWatch *w, LnvFswWinRoot_ *r)
{
    WCHAR stack_buf[1024];
    WCHAR *heap_buf = NULL;
    size_t heap_bytes = 0u;
    const WCHAR *vtail = NULL;
    uint32_t vlen = 0u;
    LnvResult vr = lnv_fsw_win_verify_place_(w->alloc, r->dir, stack_buf, (uint32_t)LNV_ARRAY_COUNT(stack_buf),
                                             &heap_buf, &heap_bytes, &vtail, &vlen, NULL);
    if (vr == LNV_ERR_OUT_OF_MEMORY || vr == LNV_ERR_BUSY) return vr;
    if (vr == LNV_OK && vlen > 0u) {
        r->place = (WCHAR *)lnv_alloc_array(w->alloc, 2u * ((size_t)vlen + 1u), sizeof(WCHAR), LNV_ALIGNOF(WCHAR));
        if (r->place == NULL) {
            if (heap_buf != NULL) lnv_free(w->alloc, heap_buf, heap_bytes, LNV_ALIGNOF(WCHAR));
            return LNV_ERR_OUT_OF_MEMORY;
        }
        memcpy(r->place, vtail, (size_t)vlen * sizeof(WCHAR));
        r->place[vlen] = L'\0';
        r->place_chars = (DWORD)vlen;
        r->place_alloc = 2u * ((size_t)vlen + 1u) * sizeof(WCHAR);
        if (heap_buf != NULL) lnv_free(w->alloc, heap_buf, heap_bytes, LNV_ALIGNOF(WCHAR));
        return LNV_OK;
    }
    if (heap_buf != NULL) lnv_free(w->alloc, heap_buf, heap_bytes, LNV_ALIGNOF(WCHAR));
    /* Fallback for volumes supporting only VOLUME_NAME_NONE. */
    {
        DWORD need = GetFinalPathNameByHandleW(r->dir, NULL, 0u, LNV_FSW_WIN_PLACE_FLAGS_);
        DWORD got;
        if (need == 0u || need > 32767u) return LNV_OK;
        r->place = (WCHAR *)lnv_alloc_array(w->alloc, 2u * (size_t)need, sizeof(WCHAR), LNV_ALIGNOF(WCHAR));
        if (r->place == NULL) return LNV_ERR_OUT_OF_MEMORY;
        r->place_alloc = 2u * (size_t)need * sizeof(WCHAR);
        got = GetFinalPathNameByHandleW(r->dir, r->place, need, LNV_FSW_WIN_PLACE_FLAGS_);
        if (got == 0u || got >= need) {
            lnv_free(w->alloc, r->place, r->place_alloc, LNV_ALIGNOF(WCHAR));
            r->place = NULL;
            r->place_alloc = 0u;
            return LNV_OK;
        }
        r->place_chars = got;
        return LNV_OK;
    }
}

static void lnv_fsw_win_normalize_slashes_(char *p, size_t len)
{
    size_t i;
    for (i = 0; i < len; ++i) {
        if (p[i] == '\\') p[i] = '/';
    }
}

/* "\\?\root\rel", with "\*" at the end if `pattern`. Free with lnv_free(*out_alloc). NULL if there is no memory or
 * the path is too long. */
static WCHAR *lnv_fsw_win_full_path_(const LnvFswWinRoot_ *r, const char *rel, size_t rel_len, bool pattern,
                                     size_t *out_alloc)
{
    size_t at = r->path.len, n = 0u, i;
    size_t chars = at + 1u + rel_len + 2u + 1u; /* UTF-16 is never longer than UTF-8 */
    WCHAR *full = (WCHAR *)lnv_alloc_array(r->w->alloc, chars, sizeof(WCHAR), LNV_ALIGNOF(WCHAR));
    if (full == NULL) return NULL;
    *out_alloc = chars * sizeof(WCHAR);
    memcpy(full, r->path.text, at * sizeof(WCHAR));
    if (at > 0u && full[at - 1u] != L'\\') full[at++] = L'\\';
    if (lnv_utf8_to_utf16(rel, rel_len, (uint16_t *)full + at, rel_len, &n) != LNV_OK || at + n + 3u > 32767u) {
        lnv_free(r->w->alloc, full, *out_alloc, LNV_ALIGNOF(WCHAR));
        return NULL;
    }
    for (i = at; i < at + n; ++i) {
        if (full[i] == L'/') full[i] = L'\\';
    }
    at += n;
    if (pattern) {
        full[at++] = L'\\';
        full[at++] = L'*';
    }
    full[at] = L'\0';
    return full;
}

/* Attributes of an entry now, or INVALID_FILE_ATTRIBUTES. */
static DWORD lnv_fsw_win_attributes_(const LnvFswWinRoot_ *r, const char *rel, size_t rel_len)
{
    size_t alloc = 0u;
    DWORD attrs;
    WCHAR *full = lnv_fsw_win_full_path_(r, rel, rel_len, false, &alloc);
    if (full == NULL) return INVALID_FILE_ATTRIBUTES;
    attrs = GetFileAttributesW(full);
    lnv_free(r->w->alloc, full, alloc, LNV_ALIGNOF(WCHAR));
    return attrs;
}

/* ==== Directories to be listed ============================================================== */

static void lnv_fsw_win_todo_drop_(LnvFswWinRoot_ *r, uint32_t i)
{
    lnv_free(r->w->alloc, r->todo[i].path, r->todo[i].len + 1u, 1u);
    if (i < r->todo_listed) r->todo_listed--;
    r->todo_count--;
    memmove(&r->todo[i], &r->todo[i + 1u], (size_t)(r->todo_count - i) * sizeof(r->todo[0]));
}

/* The first `count` entries. */
static void lnv_fsw_win_todo_clear_(LnvFswWinRoot_ *r, uint32_t count)
{
    uint32_t i;
    for (i = 0u; i < count; ++i) lnv_free(r->w->alloc, r->todo[i].path, r->todo[i].len + 1u, 1u);
    r->todo_count -= count;
    r->todo_listed = r->todo_listed > count ? r->todo_listed - count : 0u;
    if (count > 0u) memmove(r->todo, r->todo + count, (size_t)r->todo_count * sizeof(r->todo[0]));
}

/* On OVERFLOW the application rescans the tree, but a directory held exclusively cannot be read by
 * the application either: keep entries already retrying (tries > 0) so they resume after OVERFLOW (KI-391). */
static void lnv_fsw_win_todo_clear_overflow_(LnvFswWinRoot_ *r)
{
    uint32_t i, keep = 0u;
    for (i = 0u; i < r->todo_count; ++i) {
        if (!r->todo[i].listed && r->todo[i].tries > 0u) {
            r->todo[keep++] = r->todo[i];
        } else {
            lnv_free(r->w->alloc, r->todo[i].path, r->todo[i].len + 1u, 1u);
        }
    }
    r->todo_count = keep;
    r->todo_listed = 0u;
}

static void lnv_fsw_win_todo_add_locked_(LnvFswWinRoot_ *r, const char *path, size_t len, bool changed)
{
    const LnvAllocator *a = r->w->alloc;
    LnvFswWinTodo_ *t;
    uint32_t i;
    /* Entries may be there twice, except when a file that is gone is written over and over. */
    for (i = r->todo_count; changed && i > r->todo_listed && i + 16u > r->todo_count; --i) {
        t = &r->todo[i - 1u];
        if (t->changed && t->len == len && memcmp(t->path, path, len) == 0) return;
    }
    if (r->todo_count == r->todo_cap) {
        uint32_t cap = r->todo_cap == 0u ? 32u : r->todo_cap * 2u;
        t = (LnvFswWinTodo_ *)lnv_alloc_array(a, cap, sizeof(*t), LNV_ALIGNOF(LnvFswWinTodo_));
        if (t == NULL) {
            lnv_fsw_mark_overflow_locked_(r->w, r->id);
            return;
        }
        if (r->todo != NULL) {
            memcpy(t, r->todo, (size_t)r->todo_count * sizeof(*t));
            lnv_free(a, r->todo, (size_t)r->todo_cap * sizeof(*t), LNV_ALIGNOF(LnvFswWinTodo_));
        }
        r->todo = t;
        r->todo_cap = cap;
    }
    t = &r->todo[r->todo_count];
    memset(t, 0, sizeof(*t));
    t->path = (char *)lnv_alloc(a, len + 1u, 1u);
    if (t->path == NULL) {
        lnv_fsw_mark_overflow_locked_(r->w, r->id);
        return;
    }
    memcpy(t->path, path, len);
    t->path[len] = '\0';
    t->len = len;
    t->changed = changed;
    r->todo_count++;
}

/* The next one to be listed, or that waits for another try for the shortest time. There has to be one. */
static uint32_t lnv_fsw_win_todo_next_(const LnvFswWinRoot_ *r, int64_t now_ns)
{
    uint32_t i, best = r->todo_listed;
    for (i = best; i < r->todo_count && r->todo[best].retry_ns > now_ns; ++i) {
        if (r->todo[i].retry_ns < r->todo[best].retry_ns) best = i;
    }
    return best;
}

static void lnv_fsw_win_todo_removed_(LnvFswWinRoot_ *r, const char *path, size_t len)
{
    uint32_t i = 0u;
    while (i < r->todo_count) {
        if (lnv_fsw_path_at_or_below_(r->todo[i].path, r->todo[i].len, path, len)) lnv_fsw_win_todo_drop_(r, i);
        else ++i;
    }
}

/* Is something of what the application knows about the directory `path` from a listing that is not settled? Or is it
 * in a directory that is still to be listed? Then the application may have heard of something in `path`, but not of
 * `path` itself. Or was `path` reported without its type, and the application takes it for a file? */
static bool lnv_fsw_win_unsettled_(const LnvFswWinRoot_ *r, const char *path, size_t len)
{
    uint32_t i;
    for (i = 0u; i < r->todo_listed; ++i) {
        const LnvFswWinTodo_ *t = &r->todo[i];
        if (lnv_fsw_path_at_or_below_(t->path, t->len, path, len)) return true;
        if (lnv_fsw_path_at_or_below_(path, len, t->path, t->len)) return true;
    }
    for (; i < r->todo_count; ++i) {
        const LnvFswWinTodo_ *t = &r->todo[i];
        if (t->changed || !lnv_fsw_path_at_or_below_(path, len, t->path, t->len)) continue;
        if (len != t->len || !r->use_ex) return true;
    }
    return false;
}

static void lnv_fsw_win_todo_renamed_locked_(LnvFswWinRoot_ *r, const char *path, size_t len,
                                             const char *old_path, size_t old_len)
{
    uint32_t i;
    for (i = 0u; i < r->todo_count; ++i) {
        LnvFswWinTodo_ *t = &r->todo[i];
        char *moved;
        size_t rest;
        if (!lnv_fsw_path_at_or_below_(t->path, t->len, old_path, old_len)) continue;
        rest = t->len - old_len;
        moved = len + rest <= LNV_FSW_MAX_PATH_BYTES_ ? (char *)lnv_alloc(r->w->alloc, len + rest + 1u, 1u) : NULL;
        if (moved == NULL) {
            lnv_fsw_mark_overflow_locked_(r->w, r->id);
            return;
        }
        memcpy(moved, path, len);
        memcpy(moved + len, t->path + old_len, rest + 1u);
        lnv_free(r->w->alloc, t->path, t->len + 1u, 1u);
        t->path = moved;
        t->len = len + rest;
        t->tries = 0u;
        t->retry_ns = 0;
    }
}

/* Is `path` a directory that was listed, or will be? Then an event about a file of that name is older. */
static bool lnv_fsw_win_is_newer_dir_(const LnvFswWinRoot_ *r, const char *path, size_t len)
{
    uint32_t i;
    for (i = 0u; i < r->todo_count; ++i) {
        const LnvFswWinTodo_ *t = &r->todo[i];
        if (!t->changed && t->len == len && memcmp(t->path, path, len) == 0) return true;
    }
    return false;
}

/* Pushes one event and keeps the list in step with it. */
static void lnv_fsw_win_push_locked_(LnvFswWinRoot_ *r, LnvFsWatchKind kind, uint32_t is_dir, bool is_hidden, bool link,
                                     const char *path, size_t len, const char *old_path, size_t old_len, int64_t now_ns)
{
    const bool recursive = (r->flags & LNV_FS_WATCH_RECURSIVE) != 0u;
    bool list;
    if (is_dir == 0u && r->use_ex && r->todo_count > 0u) {
        const bool newer = lnv_fsw_win_is_newer_dir_(r, path, len);
        if ((kind & LNV_FS_WATCH_RENAMED) == 0u) {
            if (newer) return;
        } else {
            const bool old_newer = lnv_fsw_win_is_newer_dir_(r, old_path, old_len);
            if (newer && old_newer) return;
            if (newer) {                    /* only the old name is news */
                kind = LNV_FS_WATCH_REMOVED;
                path = old_path;
                len = old_len;
            } else if (old_newer) {         /* only the new one */
                kind = LNV_FS_WATCH_MODIFIED;
            }
            if (newer || old_newer) {
                old_path = NULL;
                old_len = 0u;
            }
        }
    }
    if ((kind & LNV_FS_WATCH_RENAMED) != 0u && is_dir != 0u && lnv_fsw_win_unsettled_(r, old_path, old_len)) {
        kind |= LNV_FSW_UNSURE_;
    }
    list = lnv_fsw_push_event_locked_(r->w, r->id, kind, is_dir, is_hidden, path, len, old_path, old_len, now_ns);
    if ((kind & LNV_FS_WATCH_REMOVED) != 0u) lnv_fsw_win_todo_removed_(r, path, len);
    if ((kind & LNV_FS_WATCH_RENAMED) != 0u) {
        if (list) lnv_fsw_win_todo_removed_(r, old_path, old_len);
        else lnv_fsw_win_todo_renamed_locked_(r, path, len, old_path, old_len);
    }
    /* Without RECURSIVE only the type is looked up, if the system did not say. */
    if (list && !link && (recursive || is_dir == LNV_FSW_DIR_UNKNOWN_)) {
        lnv_fsw_win_todo_add_locked_(r, path, len, false);
    }
}

typedef struct LnvFswWinFound_ {
    uint8_t *names;             /* one byte of LNV_FSW_WIN_FOUND_*_, then the name with a zero */
    size_t used;
} LnvFswWinFound_;

#define LNV_FSW_WIN_FOUND_DIR_    1u
#define LNV_FSW_WIN_FOUND_HIDDEN_ 2u
#define LNV_FSW_WIN_FOUND_LINK_   4u

/* A symbolic link or a junction (but not, say, a folder of a cloud drive, which is a reparse point as well). */
static bool lnv_fsw_win_is_link_entry_(const WIN32_FIND_DATAW *fd)
{
    return (fd->dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0u && IsReparseTagNameSurrogate(fd->dwReserved0);
}

/* Reads names until the buffer is full. False at the end of the directory or on error (*out_err != 0, KI-388). */
static bool lnv_fsw_win_find_some_(LnvFsWatch *w, HANDLE h, WIN32_FIND_DATAW *fd, LnvFswWinFound_ *f, DWORD *out_err)
{
    f->used = 0u;
    *out_err = 0u;
    for (;;) {
        const WCHAR *n = fd->cFileName;
        size_t len = 0u, room = LNV_FSW_WIN_NAMES_BYTES_ - f->used;
        if (!(n[0] == L'.' && (n[1] == L'\0' || (n[1] == L'.' && n[2] == L'\0')))) {
            uint8_t *at = f->names + f->used;
            LnvResult res = LNV_ERR_LIMIT_EXCEEDED;
            if (room >= 2u) res = lnv_utf16_to_utf8((const uint16_t *)n, wcslen(n), (char *)at + 1, room - 2u, &len);
            if (res == LNV_ERR_INVALID_DATA) {
                lnv_fsw_note_bad_name_(w);
            } else if (res != LNV_OK) {
                return true; /* the rest, with this one, in the next round */
            } else {
                const DWORD attrs = fd->dwFileAttributes;
                const bool dir = (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0u;
                const bool hidden = (attrs & FILE_ATTRIBUTE_HIDDEN) != 0u;
                const bool link = lnv_fsw_win_is_link_entry_(fd);
                at[0] = (uint8_t)((dir ? LNV_FSW_WIN_FOUND_DIR_ : 0u) | (link ? LNV_FSW_WIN_FOUND_LINK_ : 0u) |
                                  (hidden ? LNV_FSW_WIN_FOUND_HIDDEN_ : 0u));
                at[1u + len] = 0u;
                f->used += len + 2u;
            }
        }
        if (lnv_atomic_load_u32(&w->test.fail_list_err, LNV_ORDER_ACQUIRE) != 0u) {
            const DWORD inj = lnv_atomic_exchange_u32(&w->test.fail_list_err, 0u, LNV_ORDER_ACQ_REL);
            if (inj != 0u) {
                *out_err = inj;
                return false;
            }
        }
        if (!FindNextFileW(h, fd)) {
            const DWORD err = GetLastError();
            if (err != ERROR_NO_MORE_FILES) *out_err = err;
            return false;
        }
    }
}

typedef enum LnvFswWinLinkState_ {
    LNV_FSW_WIN_LINK_NO_ = 0,
    LNV_FSW_WIN_LINK_YES_,
    LNV_FSW_WIN_LINK_UNKNOWN_
} LnvFswWinLinkState_;

static LnvFswWinLinkState_ lnv_fsw_win_is_link_(const LnvFswWinRoot_ *r, const char *rel, size_t rel_len)
{
    WIN32_FIND_DATAW fd;
    size_t alloc = 0u;
    HANDLE h;
    WCHAR *full = lnv_fsw_win_full_path_(r, rel, rel_len, false, &alloc);
    if (full == NULL) return LNV_FSW_WIN_LINK_UNKNOWN_;
    h = FindFirstFileW(full, &fd);
    lnv_free(r->w->alloc, full, alloc, LNV_ALIGNOF(WCHAR));
    if (h == INVALID_HANDLE_VALUE) return LNV_FSW_WIN_LINK_UNKNOWN_;
    FindClose(h);
    return lnv_fsw_win_is_link_entry_(&fd) ? LNV_FSW_WIN_LINK_YES_ : LNV_FSW_WIN_LINK_NO_;
}

/* Lists the first directory that was not listed yet. Gives up the lock while it waits for the disk (or the network);
 * nobody but this thread changes `todo`, and remove() waits for `listing`. */
static void lnv_fsw_win_list_one_locked_(LnvFswWinState_ *st, LnvFswWinRoot_ *r)
{
    LnvFsWatch *w = r->w;
    const uint32_t index = r->todo_listed, next = lnv_fsw_win_todo_next_(r, lnv_time_now_ns());
    LnvFswWinTodo_ t = r->todo[next];
    char path[LNV_FSW_MAX_PATH_BYTES_ + 1u];
    WIN32_FIND_DATAW fd;
    HANDLE h = INVALID_HANDLE_VALUE;
    LnvFswWinFound_ found;
    DWORD attrs, list_err = 0u;
    bool more = false, opened = false, is_dir, link_unknown = false;
    bool list = (r->flags & LNV_FS_WATCH_RECURSIVE) != 0u && !t.changed;

    memmove(&r->todo[index + 1u], &r->todo[index], (size_t)(next - index) * sizeof(t));
    r->todo[index] = t;
    memcpy(path, t.path, t.len + 1u);
    found.names = st->names;
    found.used = 0u;
    r->listing = true;
    lnv_mutex_unlock(&w->mu);
    if (w->test.on_list != NULL) w->test.on_list(w->test.on_list_user);

    attrs = lnv_fsw_win_attributes_(r, path, t.len);
    is_dir = attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0u;
    if (!is_dir) list = false;
    if (list && (attrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0u) {
        const LnvFswWinLinkState_ ls = lnv_fsw_win_is_link_(r, path, t.len);
        if (ls == LNV_FSW_WIN_LINK_YES_) list = false;
        else if (ls == LNV_FSW_WIN_LINK_UNKNOWN_) link_unknown = true;
    }
    if (w->test.on_list != NULL) w->test.on_list(w->test.on_list_user);
    if (list && !link_unknown) {
        size_t alloc = 0u;
        WCHAR *full = lnv_fsw_win_full_path_(r, path, t.len, true, &alloc);
        if (full != NULL) {
            h = FindFirstFileExW(full, FindExInfoBasic, &fd, FindExSearchNameMatch, NULL, FIND_FIRST_EX_LARGE_FETCH);
            lnv_free(w->alloc, full, alloc, LNV_ALIGNOF(WCHAR));
        }
        opened = h != INVALID_HANDLE_VALUE;
        if (opened) more = lnv_fsw_win_find_some_(w, h, &fd, &found, &list_err);
        if (opened && !more) {
            /* The folders above it cannot be renamed while it is open, so do not wait for the lock with it. */
            (void)FindClose(h);
            h = INVALID_HANDLE_VALUE;
        }
    }
    if (w->test.on_list != NULL) w->test.on_list(w->test.on_list_user);

    lnv_mutex_lock(&w->mu);
    if (attrs == INVALID_FILE_ATTRIBUTES || (list && !opened)) {
        /* Not there, and an event about that is on its way. Or it cannot be read now. */
        r->todo[index].tries++;
        r->todo[index].retry_ns = lnv_time_now_ns() + LNV_FSW_WIN_RETRY_NS_;
        t = r->todo[index];
        if (link_unknown && t.tries >= LNV_FSW_WIN_MAX_TRIES_) {
            /* Cannot tell whether this reparse-point directory is a link after retries: report OVERFLOW instead of
             * either following a link or silently skipping a real directory's contents. */
            lnv_fsw_win_todo_drop_(r, index);
            lnv_fsw_mark_overflow_locked_(w, r->id);
            lnv_fsw_win_todo_clear_overflow_(r);
        } else {
            if (is_dir && t.tries >= LNV_FSW_WIN_MAX_TRIES_) {
                const uint32_t slower = t.tries - LNV_FSW_WIN_MAX_TRIES_;
                r->todo[index].retry_ns = lnv_time_now_ns() + LNV_FSW_WIN_SLOW_RETRY_NS_ * (1ll << slower);
                if (slower == LNV_FSW_WIN_MAX_SLOWER_) r->todo[index].tries--;
                t = r->todo[index];
            }
            if (!is_dir && t.tries > LNV_FSW_WIN_MAX_TRIES_) { /* it was there last time */
                r->todo[index].tries = 1u;
                t.tries = 1u;
            }
            if (!is_dir && t.tries == LNV_FSW_WIN_MAX_TRIES_) {
                lnv_fsw_win_todo_drop_(r, index);
            } else {
                memmove(&r->todo[index], &r->todo[index + 1u], (size_t)(r->todo_count - index - 1u) * sizeof(t));
                r->todo[r->todo_count - 1u] = t;
            }
        }
    } else if (!is_dir || t.changed) {
        lnv_fsw_win_todo_drop_(r, index);
        if (!is_dir && t.changed) {
            (void)lnv_fsw_push_event_locked_(w, r->id, LNV_FS_WATCH_MODIFIED, 0u, (attrs & FILE_ATTRIBUTE_HIDDEN) != 0u,
                                             path, t.len, NULL, 0u, lnv_time_now_ns());
        }
    } else {
        size_t dir_len = t.len;
        r->todo[index].listed = true;
        r->todo_listed++;
        if (!r->use_ex) {
            (void)lnv_fsw_push_event_locked_(w, r->id, LNV_FS_WATCH_CREATED, 1u, (attrs & FILE_ATTRIBUTE_HIDDEN) != 0u,
                                             path, dir_len, NULL, 0u, lnv_time_now_ns());
        }
        while (opened) {
            const LnvFswRoot_ *root = lnv_fsw_find_root_locked_(w, r->id);
            const int64_t now_ns = lnv_time_now_ns();
            size_t at = 0u;
            while (at < found.used) {
                const uint8_t what = found.names[at];
                const char *name = (const char *)found.names + at + 1u;
                size_t len = strlen(name);
                at += len + 2u;
                if (dir_len + 1u + len > LNV_FSW_MAX_PATH_BYTES_) {
                    lnv_fsw_note_bad_name_(w);
                    continue;
                }
                path[dir_len] = '/';
                memcpy(path + dir_len + 1u, name, len + 1u);
                lnv_fsw_win_push_locked_(r, LNV_FS_WATCH_CREATED, (what & LNV_FSW_WIN_FOUND_DIR_) != 0u ? 1u : 0u,
                                         (what & LNV_FSW_WIN_FOUND_HIDDEN_) != 0u,
                                         (what & LNV_FSW_WIN_FOUND_LINK_) != 0u,
                                         path, dir_len + 1u + len, NULL, 0u, now_ns);
            }
            if (list_err != 0u) {
                lnv_fsw_mark_overflow_locked_(w, r->id);
                lnv_fsw_win_todo_clear_overflow_(r);
                break;
            }
            if (!more || r->closing || w->stopping || root == NULL || root->overflow_pending) break;
            lnv_mutex_unlock(&w->mu);
            more = lnv_fsw_win_find_some_(w, h, &fd, &found, &list_err);
            lnv_mutex_lock(&w->mu);
        }
    }
    if (h != INVALID_HANDLE_VALUE) FindClose(h);
    r->listing = false;
    if (r->closing) lnv_cond_broadcast(&st->cv);
}

/* ==== Issue & parse ReadDirectoryChanges(Ex)W =============================================== */

static LnvResult lnv_fsw_win_arm_(LnvFswWinState_ *st, LnvFswWinRoot_ *r)
{
    BOOL ok = FALSE;
    DWORD err = ERROR_INVALID_FUNCTION;
    BOOL recursive = (r->flags & LNV_FS_WATCH_RECURSIVE) != 0u ? TRUE : FALSE;

    memset(&r->ov, 0, sizeof(r->ov));
    if (r->use_ex) {
        ok = st->read_dir_ex(r->dir, r->buf, LNV_FSW_WIN_BUF_BYTES_, recursive, LNV_FSW_WIN_NOTIFY_FILTER_, NULL,
                             &r->ov, NULL, LNV_FSW_WIN_INFO_EXTENDED_);
        if (!ok) err = GetLastError();
        /* The file system does not support it. */
        if (!ok && (err == ERROR_INVALID_FUNCTION || err == ERROR_NOT_SUPPORTED || err == ERROR_INVALID_PARAMETER)) {
            r->use_ex = false;
        }
    }
    if (!r->use_ex) {
        memset(&r->ov, 0, sizeof(r->ov));
        ok = ReadDirectoryChangesW(r->dir, r->buf, LNV_FSW_WIN_BUF_BYTES_, recursive, LNV_FSW_WIN_NOTIFY_FILTER_, NULL,
                                   &r->ov, NULL);
        if (!ok) err = GetLastError();
    }
    if (!ok && err != ERROR_IO_PENDING) return lnv_fsw_win_map_err_(err);
    r->io_in_flight = true;
    r->cancel_issued = false;
    return LNV_OK;
}

/* An old name without a new one: moved out of the root, or the new name could not be reported. */
static void lnv_fsw_win_flush_rename_locked_(LnvFswWinRoot_ *r, int64_t now_ns)
{
    if (!r->has_pending_rename) return;
    r->has_pending_rename = false;
    lnv_fsw_win_push_locked_(r, LNV_FS_WATCH_REMOVED, r->pending_rename_is_dir, r->pending_rename_hidden, false,
                             r->pending_rename_old, r->pending_rename_old_len, NULL, 0u, now_ns);
}

static void lnv_fsw_win_action_locked_(LnvFswWinRoot_ *r, DWORD action, const WCHAR *name, size_t chars, bool typed,
                                       DWORD attrs, int64_t now_ns)
{
    char path[LNV_FSW_MAX_PATH_BYTES_ + 1u];
    size_t len = 0u, i;
    uint32_t is_dir;
    uint64_t removed;
    bool hidden, pair;

    pair = action == FILE_ACTION_RENAMED_NEW_NAME && r->has_pending_rename;
    if (!pair) lnv_fsw_win_flush_rename_locked_(r, now_ns);
    for (i = 0u; i < chars && name[i] != L'\0'; ++i) {}
    if (i == 0u) return;
    if (lnv_utf16_to_utf8((const uint16_t *)name, i, path, LNV_FSW_MAX_PATH_BYTES_, &len) != LNV_OK) {
        /* Not valid UTF-16, or too long. */
        lnv_fsw_note_bad_name_(r->w);
        lnv_fsw_win_flush_rename_locked_(r, now_ns);
        return;
    }
    path[len] = '\0';
    lnv_fsw_win_normalize_slashes_(path, len);

    if (!typed && (r->flags & LNV_FS_WATCH_IGNORE_HIDDEN) != 0u) attrs = lnv_fsw_win_attributes_(r, path, len);
    is_dir = !typed ? LNV_FSW_DIR_UNKNOWN_ : (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0u ? 1u : 0u;
    hidden = attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_HIDDEN) != 0u;
    removed = r->removed_hash;
    r->removed_hash = 0u;

    switch (action) {
    case FILE_ACTION_ADDED:
        lnv_fsw_win_push_locked_(r, LNV_FS_WATCH_CREATED, is_dir, hidden, false, path, len, NULL, 0u, now_ns);
        break;
    case FILE_ACTION_MODIFIED:
        /* Directories never report MODIFIED: that is only about what changed inside. */
        if (is_dir == 0u) {
            lnv_fsw_win_push_locked_(r, LNV_FS_WATCH_MODIFIED, 0u, hidden, false, path, len, NULL, 0u, now_ns);
        } else if (is_dir == LNV_FSW_DIR_UNKNOWN_) {
            lnv_fsw_win_todo_add_locked_(r, path, len, true);
        }
        break;
    case FILE_ACTION_REMOVED:
        r->removed_hash = lnv_hash_bytes(path, len, 1u);
        lnv_fsw_win_push_locked_(r, LNV_FS_WATCH_REMOVED, is_dir, hidden, false, path, len, NULL, 0u, now_ns);
        break;
    case FILE_ACTION_RENAMED_OLD_NAME:
        memcpy(r->pending_rename_old, path, len + 1u);
        r->pending_rename_old_len = len;
        r->pending_rename_is_dir = is_dir;
        r->pending_rename_hidden = hidden;
        /* "d" to "D": the system reports first that "d" was removed, as the file that the rename replaces. By then the
         * application has forgotten what was in it. */
        r->pending_rename_removed = removed != 0u && removed == lnv_hash_bytes(path, len, 1u);
        r->has_pending_rename = true;
        break;
    case FILE_ACTION_RENAMED_NEW_NAME:
        if (pair) {
            r->has_pending_rename = false;
            lnv_fsw_win_push_locked_(r, LNV_FS_WATCH_RENAMED | (r->pending_rename_removed ? LNV_FSW_UNSURE_ : 0u),
                                     is_dir, hidden, false, path, len,
                                     r->pending_rename_old, r->pending_rename_old_len, now_ns);
        } else {
            lnv_fsw_win_push_locked_(r, LNV_FS_WATCH_CREATED, is_dir, hidden, false, path, len, NULL, 0u, now_ns);
        }
        break;
    default:
        break;
    }
}

static void lnv_fsw_win_parse_locked_(LnvFswWinRoot_ *r, const uint8_t *buf, size_t bytes, bool extended,
                                      int64_t now_ns)
{
    const size_t header = extended ? offsetof(LnvFswWinExtInfo_, FileName)
                                   : offsetof(FILE_NOTIFY_INFORMATION, FileName);
    size_t at = 0u;
    for (;;) {
        DWORD next, action, name_bytes, attrs = 0u;
        /* Windows promises multiples of 4 only, also for the extended records with their 64-bit fields: copy. */
        if (header > bytes - at || ((uintptr_t)(buf + at) % sizeof(DWORD)) != 0u) break;
        if (extended) {
            LnvFswWinExtInfo_ info;
            memcpy(&info, buf + at, header);
            next = info.NextEntryOffset;
            action = info.Action;
            name_bytes = info.FileNameLength;
            attrs = info.FileAttributes;
        } else {
            FILE_NOTIFY_INFORMATION info;
            memcpy(&info, buf + at, header);
            next = info.NextEntryOffset;
            action = info.Action;
            name_bytes = info.FileNameLength;
        }
        if (name_bytes > bytes - at - header || (name_bytes & 1u) != 0u) break;
        lnv_fsw_win_action_locked_(r, action, (const WCHAR *)(const void *)(buf + at + header),
                                   name_bytes / sizeof(WCHAR), extended, attrs, now_ns);
        if (next == 0u) {
            lnv_fsw_win_flush_rename_locked_(r, now_ns);
            return;
        }
        if (next > bytes - at || (size_t)next < header + (size_t)name_bytes) break; /* it would overlap this one */
        at += next;
    }
    lnv_fsw_mark_overflow_locked_(r->w, r->id); /* cannot be read any further */
    r->has_pending_rename = false;
}

/* ==== Worker thread ========================================================================= */

static void lnv_fsw_win_root_gone_locked_(LnvFswWinRoot_ *r)
{
    lnv_fsw_mark_root_gone_locked_(r->w, r->id);
    r->gone = true;
    lnv_fsw_win_todo_clear_(r, r->todo_count);
    /* The directory can only be deleted for good when nobody has it open. */
    CloseHandle(r->dir);
    r->dir = INVALID_HANDLE_VALUE;
}

static void lnv_fsw_win_completed_locked_(LnvFswWinState_ *st, LnvFswWinRoot_ *r, bool ok, DWORD err, DWORD bytes)
{
    LnvFsWatch *w = r->w;
    const uint32_t pretend = lnv_atomic_load_u32(&w->test.next_completion, LNV_ORDER_RELAXED);

    r->io_in_flight = false;
    if (r->closing || w->stopping) {
        lnv_cond_broadcast(&st->cv);
        return;
    }
    if (pretend != 0u) {
        lnv_atomic_store_u32(&w->test.next_completion, 0u, LNV_ORDER_RELAXED);
        ok = pretend == UINT32_MAX;
        err = ok ? ERROR_SUCCESS : pretend;
        bytes = 0u;
    }
    if (lnv_fsw_win_moved_(r) || (!ok && (err == ERROR_OPERATION_ABORTED || lnv_fsw_win_is_root_gone_err_(err)))) {
        lnv_fsw_win_root_gone_locked_(r);
        return;
    }
    /* ERROR_NOTIFY_ENUM_DIR or no bytes: more happened than the system could keep. */
    if (ok && bytes > 0u) lnv_fsw_win_parse_locked_(r, r->buf, bytes, r->use_ex, lnv_time_now_ns());
    else lnv_fsw_mark_overflow_locked_(w, r->id);
    if (lnv_fsw_win_arm_(st, r) != LNV_OK) lnv_fsw_win_root_gone_locked_(r);
}

typedef struct LnvFswWinWork_ {
    bool waiting;               /* something was listed or has to be */
    bool ready;                 /* ... and can be now */
    int64_t retry_ns;           /* 0 = none */
} LnvFswWinWork_;

static LnvFswWinWork_ lnv_fsw_win_work_locked_(LnvFswWinState_ *st, int64_t now_ns, int64_t pause_ns)
{
    LnvFswWinWork_ k;
    LnvFswWinRoot_ *r;
    memset(&k, 0, sizeof(k));
    for (r = st->roots; r != NULL; r = r->next) {
        const LnvFswRoot_ *root = lnv_fsw_find_root_locked_(r->w, r->id);
        /* The application is going to read everything itself, except directories held exclusively (KI-391). */
        if (root == NULL) {
            lnv_fsw_win_todo_clear_(r, r->todo_count);
        } else if (root->overflow_pending) {
            lnv_fsw_win_todo_clear_overflow_(r);
            continue;
        }
        if (r->todo_count == 0u || r->closing) continue;
        if (r->todo_listed > 0u) k.waiting = true;
        if (r->todo_listed < r->todo_count) {
            int64_t retry_ns = r->todo[lnv_fsw_win_todo_next_(r, now_ns)].retry_ns;
            if (retry_ns < pause_ns) retry_ns = pause_ns;
            if (retry_ns <= now_ns) k.waiting = k.ready = true;
            else if (k.retry_ns == 0 || retry_ns < k.retry_ns) k.retry_ns = retry_ns;
        }
    }
    return k;
}

static void lnv_fsw_win_list_some_locked_(LnvFswWinState_ *st, LnvFsWatch *w)
{
    uint32_t n;
    for (n = 0u; n < LNV_FSW_WIN_LIST_BATCH_ && !w->stopping; ++n) {
        const int64_t now_ns = lnv_time_now_ns();
        LnvFswWinRoot_ *r;
        for (r = st->roots; r != NULL; r = r->next) {
            const LnvFswRoot_ *root = lnv_fsw_find_root_locked_(w, r->id);
            if (r->closing || root == NULL || root->overflow_pending) continue;
            if (r->todo_listed < r->todo_count && r->todo[lnv_fsw_win_todo_next_(r, now_ns)].retry_ns <= now_ns) break;
        }
        if (r == NULL) return;
        lnv_fsw_win_list_one_locked_(st, r);
    }
}

static DWORD lnv_fsw_win_timeout_(int64_t wait_ns)
{
    int64_t ms;
    if (wait_ns < 0) return INFINITE;
    ms = (wait_ns + LNV_NS_PER_MS - 1ll) / LNV_NS_PER_MS;
    return ms > 0x7FFFFFFF ? 0x7FFFFFFFu : (DWORD)ms;
}

static void lnv_fsw_win_worker_(void *user)
{
    LnvFsWatch *w = (LnvFsWatch *)user;
    LnvFswWinState_ *st = (LnvFswWinState_ *)w->be;
    uint32_t quiet = 0u, busy = 0u, seq = 0u, seen = 0u;
    int64_t pause_ns = 0;

    for (;;) {
        LnvFswWinRoot_ *r;
        LnvFswWinWork_ k;
        int64_t now_ns, wait_ns;
        DWORD bytes = 0u, err = ERROR_SUCCESS;
        ULONG_PTR key = 0u;
        LPOVERLAPPED ov = NULL;
        BOOL ok;
        bool wake, barrier, stopping;

        lnv_mutex_lock(&w->mu);
        stopping = w->stopping;
        if (stopping) {
            bool in_flight = false;
            for (r = st->roots; r != NULL; r = r->next) {
                if (!r->io_in_flight) continue;
                in_flight = true;
                if (!r->cancel_issued) {
                    r->cancel_issued = true;
                    CancelIoEx(r->dir, &r->ov);
                }
            }
            if (!in_flight) {
                lnv_mutex_unlock(&w->mu);
                return;
            }
        }
        for (r = st->roots; r != NULL; r = r->next) {
            if (!r->start_wanted) continue; /* add() waits for it, so this is not while stopping */
            r->start_wanted = false;
            r->start_result = lnv_fsw_win_arm_(st, r);
            lnv_cond_broadcast(&st->cv);
        }

        barrier = !stopping && lnv_fsw_barrier_wanted_locked_(w, &seq);
        if (barrier && seq != seen) {
            seen = seq;
            quiet = 0u;
        }
        if (busy >= LNV_FSW_WIN_MAX_BUSY_) pause_ns = 0;
        k = lnv_fsw_win_work_locked_(st, lnv_time_now_ns(), pause_ns);
        if (!stopping && quiet >= LNV_FSW_WIN_QUIET_) {
            /* Everything that happened before the port was first found empty is known. */
            for (r = st->roots; r != NULL; r = r->next) lnv_fsw_win_todo_clear_(r, r->todo_listed);
            if (barrier) barrier = !lnv_fsw_barrier_reached_locked_(w, seq);
        }
        if (!stopping && k.ready && (quiet >= LNV_FSW_WIN_QUIET_ || busy >= LNV_FSW_WIN_MAX_BUSY_)) {
            lnv_fsw_win_list_some_locked_(st, w);
            quiet = 0u;
            busy = 0u;
        }
        now_ns = lnv_time_now_ns();
        k = lnv_fsw_win_work_locked_(st, now_ns, pause_ns);
        wake = lnv_fsw_prepare_wake_locked_(w, now_ns);
        wait_ns = lnv_fsw_next_worker_wait_ns_locked_(w, now_ns);
        if (k.retry_ns != 0 && (wait_ns < 0 || k.retry_ns - now_ns < wait_ns)) {
            wait_ns = k.retry_ns > now_ns ? k.retry_ns - now_ns : 0;
        }
        if (k.waiting || barrier) wait_ns = 0;
        if (w->stopping) wait_ns = stopping ? -1 : 0;
        lnv_mutex_unlock(&w->mu);

        lnv_fsw_log_pending_(w);
        if (wake) lnv_fsw_invoke_wake_(w);

        ok = GetQueuedCompletionStatus(st->iocp, &bytes, &key, &ov, lnv_fsw_win_timeout_(wait_ns));
        if (!ok) err = GetLastError();
        (void)lnv_atomic_fetch_add_u64(&w->worker_wake_count, 1u, LNV_ORDER_RELAXED);
        if (!ok && ov == NULL) {
            /* Nothing there, or a transient completion port wait error. */
            if (err == WAIT_TIMEOUT) {
                if (quiet < LNV_FSW_WIN_QUIET_) quiet++;
            } else {
                if (w->test.iocp_errors != NULL) {
                    (void)lnv_atomic_fetch_add_u32(w->test.iocp_errors, 1u, LNV_ORDER_RELAXED);
                }
                lnv_sleep_ns(LNV_NS_PER_MS);
            }
            continue;
        }
        if (key == LNV_FSW_WIN_KEY_WAKE_) continue;

        quiet = 0u;
        pause_ns = lnv_time_now_ns() + LNV_FSW_WIN_PAUSE_NS_;
        if (busy < LNV_FSW_WIN_MAX_BUSY_) busy++;
        lnv_mutex_lock(&w->mu);
        lnv_fsw_win_completed_locked_(st, (LnvFswWinRoot_ *)(void *)key, ok != FALSE, err, bytes);
        lnv_mutex_unlock(&w->mu);
    }
}

/* ==== Backend hooks ========================================================================= */

/* Only when neither the system nor the worker uses it any more. */
static void lnv_fsw_win_free_root_(LnvFsWatch *w, LnvFswWinRoot_ *r)
{
    const LnvAllocator *a = w->alloc;
    LNV_ASSERT(!r->io_in_flight && !r->listing);
    if (r->dir != INVALID_HANDLE_VALUE) CloseHandle(r->dir);
    lnv_fsw_win_todo_clear_(r, r->todo_count);
    if (r->todo != NULL) lnv_free(a, r->todo, (size_t)r->todo_cap * sizeof(r->todo[0]), LNV_ALIGNOF(LnvFswWinTodo_));
    if (r->buf != NULL) lnv_free(a, r->buf, LNV_FSW_WIN_BUF_BYTES_, 8u);
    if (r->place != NULL) lnv_free(a, r->place, r->place_alloc, LNV_ALIGNOF(WCHAR));
    lnv_os_path_free_(&r->path);
    lnv_free(a, r, sizeof(LnvFswWinRoot_), LNV_ALIGNOF(LnvFswWinRoot_));
}

static bool lnv_fsw_win_post_wake_(LnvFsWatch *w, const LnvFswWinState_ *st)
{
    uint32_t rem = lnv_atomic_load_u32(&w->test.fail_post, LNV_ORDER_RELAXED);
    while (rem > 0u) {
        if (lnv_atomic_cas_u32(&w->test.fail_post, &rem, rem - 1u, LNV_ORDER_RELAXED)) {
            return false;
        }
    }
    return PostQueuedCompletionStatus(st->iocp, 0u, LNV_FSW_WIN_KEY_WAKE_, NULL) != FALSE;
}

bool lnv_fsw_be_supported_(void)
{
    return true;
}

LnvResult lnv_fsw_be_init_(LnvFsWatch *w)
{
    HMODULE k32;
    LnvFswWinState_ *st = (LnvFswWinState_ *)lnv_alloc(w->alloc, sizeof(LnvFswWinState_),
                                                       LNV_ALIGNOF(LnvFswWinState_));
    if (st == NULL) return LNV_ERR_OUT_OF_MEMORY;
    memset(st, 0, sizeof(*st));

    if (lnv_cond_init(&st->cv) != LNV_OK) {
        lnv_free(w->alloc, st, sizeof(LnvFswWinState_), LNV_ALIGNOF(LnvFswWinState_));
        return LNV_ERR_OUT_OF_MEMORY;
    }
    k32 = GetModuleHandleW(L"kernel32.dll");
    if (k32 != NULL) {
        FARPROC fp = GetProcAddress(k32, "ReadDirectoryChangesExW");
        if (fp != NULL) memcpy(&st->read_dir_ex, &fp, sizeof(st->read_dir_ex));
    }
    w->be = st;
    w->has_renames = true;
    return LNV_OK;
}

void lnv_fsw_be_destroy_(LnvFsWatch *w)
{
    LnvFswWinState_ *st = (LnvFswWinState_ *)w->be;
    if (st == NULL) return;

    if (st->thread_started) {
        bool cancelled = false;
        /* Never close st->iocp while the worker can still read it or pass it to
         * GetQueuedCompletionStatus: cancel any in-flight reads and retry posting every 1 ms. */
        while (!lnv_fsw_win_post_wake_(w, st)) {
            if (!cancelled) {
                const LnvFswWinRoot_ *r;
                cancelled = true;
                lnv_mutex_lock(&w->mu);
                for (r = st->roots; r != NULL; r = r->next) {
                    if (r->io_in_flight) (void)CancelIoEx(r->dir, NULL);
                }
                lnv_mutex_unlock(&w->mu);
            }
            lnv_sleep_ns(LNV_NS_PER_MS);
        }
        lnv_thread_join(st->thread);
    }
    while (st->roots != NULL) {
        LnvFswWinRoot_ *next = st->roots->next;
        lnv_fsw_win_free_root_(w, st->roots);
        st->roots = next;
    }
    if (st->iocp != NULL) CloseHandle(st->iocp);
    if (st->names != NULL) lnv_free(w->alloc, st->names, LNV_FSW_WIN_NAMES_BYTES_, 1u);
    lnv_cond_destroy(&st->cv);
    lnv_free(w->alloc, st, sizeof(LnvFswWinState_), LNV_ALIGNOF(LnvFswWinState_));
    w->be = NULL;
}

LnvResult lnv_fsw_be_canonicalize_dir_(LnvFsWatch *w, const char *path_utf8,
                                       char **out_canon, size_t *out_canon_alloc)
{
    LnvOsPath_ os;
    DWORD attrs;
    size_t u8_len = 0u, alloc_bytes, i;
    char *canon = NULL;
    LnvResult res;

    *out_canon = NULL;
    *out_canon_alloc = 0u;

    res = lnv_os_path_system_(w->alloc, path_utf8, true, &os);
    if (res == LNV_OK) {
        attrs = GetFileAttributesW(os.text);
        if (attrs == INVALID_FILE_ATTRIBUTES) {
            res = lnv_fsw_win_map_err_(GetLastError());
        } else if ((attrs & FILE_ATTRIBUTE_DIRECTORY) == 0u) {
            res = LNV_ERR_INVALID_ARGUMENT;
        }
    }
    if (res == LNV_OK) res = lnv_utf16_to_utf8((const uint16_t *)os.text, os.len, NULL, 0u, &u8_len);
    alloc_bytes = u8_len + 1u;
    if (res == LNV_OK) {
        canon = (char *)lnv_alloc(w->alloc, alloc_bytes, 1u);
        res = canon == NULL ? LNV_ERR_OUT_OF_MEMORY :
              lnv_utf16_to_utf8((const uint16_t *)os.text, os.len, canon, u8_len, &u8_len);
    }
    lnv_os_path_free_(&os);
    if (res != LNV_OK) {
        if (canon != NULL) lnv_free(w->alloc, canon, alloc_bytes, 1u);
        return res;
    }
    canon[u8_len] = '\0';
    for (i = 0; i < u8_len; ++i) {
        if (canon[i] == '\\') canon[i] = '/';
        else if (canon[i] >= 'A' && canon[i] <= 'Z') canon[i] = (char)(canon[i] - 'A' + 'a');
    }
    *out_canon = canon;
    *out_canon_alloc = alloc_bytes;
    return LNV_OK;
}

LnvResult lnv_fsw_be_add_(LnvFsWatch *w, LnvFswRoot_ *root)
{
    LnvFswWinState_ *st = (LnvFswWinState_ *)w->be;
    LnvFswWinRoot_ *r;
    LnvResult res;

    if (st->names == NULL) {
        st->names = (uint8_t *)lnv_alloc(w->alloc, LNV_FSW_WIN_NAMES_BYTES_, 1u);
        if (st->names == NULL) return LNV_ERR_OUT_OF_MEMORY;
    }
    if (st->iocp == NULL) {
        st->iocp = CreateIoCompletionPort(INVALID_HANDLE_VALUE, NULL, 0u, 1u);
        if (st->iocp == NULL) return lnv_fsw_win_map_err_(GetLastError());
    }

    r = (LnvFswWinRoot_ *)lnv_alloc(w->alloc, sizeof(LnvFswWinRoot_), LNV_ALIGNOF(LnvFswWinRoot_));
    if (r == NULL) return LNV_ERR_OUT_OF_MEMORY;
    memset(r, 0, sizeof(*r));
    r->w = w;
    r->id = root->id;
    r->flags = root->flags;
    r->dir = INVALID_HANDLE_VALUE;
    r->use_ex = st->read_dir_ex != NULL && !w->test.no_read_dir_ex;
    r->buf = (uint8_t *)lnv_alloc(w->alloc, LNV_FSW_WIN_BUF_BYTES_, 8u);
    res = r->buf != NULL ? LNV_OK : LNV_ERR_OUT_OF_MEMORY;
    /* The path as it was given: a folder may distinguish upper and lower case. */
    if (res == LNV_OK) {
        res = lnv_os_path_system_(w->alloc, root->open_path, true, &r->path);
    }
    if (res == LNV_OK) {
        r->dir = CreateFileW(r->path.text, FILE_LIST_DIRECTORY | FILE_READ_ATTRIBUTES,
                             FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                             NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OVERLAPPED, NULL);
        if (r->dir == INVALID_HANDLE_VALUE) res = lnv_fsw_win_map_err_(GetLastError());
    }
    if (res == LNV_OK) res = lnv_fsw_win_save_place_(w, r);
    if (res == LNV_OK && CreateIoCompletionPort(r->dir, st->iocp, (ULONG_PTR)(void *)r, 0u) == NULL) {
        res = lnv_fsw_win_map_err_(GetLastError());
    }
    if (res == LNV_OK && !st->thread_started) {
        res = lnv_thread_create(w->alloc, lnv_fsw_win_worker_, w, "lnv-fs-watch", &st->thread);
        if (res == LNV_OK) st->thread_started = true;
    }
    if (res != LNV_OK) {
        lnv_fsw_win_free_root_(w, r);
        return res;
    }

    lnv_mutex_lock(&w->mu);
    r->start_wanted = true;
    r->next = st->roots;
    st->roots = r;
    root->be_root = r;
    if (PostQueuedCompletionStatus(st->iocp, 0u, LNV_FSW_WIN_KEY_WAKE_, NULL)) {
        while (r->start_wanted) lnv_cond_wait(&st->cv, &w->mu);
        res = r->start_result;
    } else {
        res = lnv_fsw_win_map_err_(GetLastError());
    }
    lnv_mutex_unlock(&w->mu);
    if (res != LNV_OK) lnv_fsw_be_remove_(w, root);
    return res;
}

void lnv_fsw_be_remove_(LnvFsWatch *w, LnvFswRoot_ *root)
{
    LnvFswWinState_ *st = (LnvFswWinState_ *)w->be;
    LnvFswWinRoot_ *r, **link;

    lnv_mutex_lock(&w->mu);
    r = (LnvFswWinRoot_ *)root->be_root;
    root->be_root = NULL;
    r->start_wanted = false;
    r->closing = true;
    if (r->io_in_flight && !r->cancel_issued) {
        r->cancel_issued = true;
        CancelIoEx(r->dir, &r->ov);
    }
    /* The buffer belongs to the system until the worker has seen the end of the read. */
    while (r->io_in_flight || r->listing) lnv_cond_wait(&st->cv, &w->mu);
    for (link = &st->roots; *link != r; link = &(*link)->next) {}
    *link = r->next;
    lnv_mutex_unlock(&w->mu);
    lnv_fsw_win_free_root_(w, r);
}

void lnv_fsw_be_kick_(LnvFsWatch *w)
{
    const LnvFswWinState_ *st = (const LnvFswWinState_ *)w->be;
    /* Only fails without memory. The next event wakes the worker as well. */
    if (st->thread_started) (void)lnv_fsw_win_post_wake_(w, st);
}

/* Hands records to the parser as if the system had delivered them for the root `id`. */
void lnv_fsw_win_parse_for_test_(LnvFsWatch *w, LnvFsWatchId id, const void *records, size_t bytes, bool extended)
{
    LnvFswRoot_ *root;
    lnv_mutex_lock(&w->mu);
    root = lnv_fsw_find_root_locked_(w, id);
    if (root != NULL && root->be_root != NULL) {
        lnv_fsw_win_parse_locked_((LnvFswWinRoot_ *)root->be_root, (const uint8_t *)records, bytes, extended,
                                  lnv_time_now_ns());
    }
    lnv_mutex_unlock(&w->mu);
    lnv_fsw_be_kick_(w);
}

#endif /* LNV_PLATFORM_WINDOWS */
