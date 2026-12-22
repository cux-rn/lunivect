/*
 * Lunivect Platform - Windows directory watcher backend (RFC-0035, T5-OPUS-S).
 * SPDX-License-Identifier: MIT
 *
 * Uses a single IOCP and a single lazily-started background thread per LnvFsWatch.
 * Dynamically resolves ReadDirectoryChangesExW (ReadDirectoryNotifyExtendedInformation)
 * via GetProcAddress to obtain FileAttributes/is_dir directly without extra stat calls,
 * falling back to ReadDirectoryChangesW when unavailable or unsupported by the filesystem.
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

#include <string.h>

#define LNV_FSW_WIN_BUF_BYTES_       65536u /* SMB hard cap (Microsoft Learn) */
#define LNV_FSW_WIN_NOTIFY_FILTER_   (FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_DIR_NAME | \
                                      FILE_NOTIFY_CHANGE_ATTRIBUTES | FILE_NOTIFY_CHANGE_SIZE | \
                                      FILE_NOTIFY_CHANGE_LAST_WRITE | FILE_NOTIFY_CHANGE_CREATION)
#define LNV_FSW_WIN_INFO_EXTENDED_   2 /* ReadDirectoryNotifyExtendedInformation */

/* Sentinel IOCP completion keys (never collide with valid heap pointers). */
#define LNV_FSW_WIN_KEY_ADD_         ((ULONG_PTR)1u)
#define LNV_FSW_WIN_KEY_REMOVE_      ((ULONG_PTR)2u)
#define LNV_FSW_WIN_KEY_WAKE_        ((ULONG_PTR)3u)
#define LNV_FSW_WIN_KEY_STOP_        ((ULONG_PTR)4u)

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

typedef struct LnvFswWinRoot_ {
    LnvFsWatch *w;
    LnvFsWatchId id;
    LnvFsWatchFlags flags;
    HANDLE dir;
    OVERLAPPED ov;
    uint8_t *buf;
    size_t buf_alloc;
    WCHAR *wide_path;
    size_t wide_path_alloc;
    bool use_ex;
    bool io_in_flight;
    bool cancel_issued;
    bool closing;
    bool gone;
    bool has_pending_rename;
    uint32_t pending_rename_is_dir;
    bool pending_rename_hidden;
    char pending_rename_old[LNV_FSW_MAX_PATH_BYTES_ + 1u];
    size_t pending_rename_old_len;

    /* Handshake fields for owner <-> worker add/remove synchronization. */
    LnvResult add_result;
    bool add_done;
    bool remove_done;

    struct LnvFswWinRoot_ *next;
} LnvFswWinRoot_;

typedef struct LnvFswWinState_ {
    HANDLE iocp;
    LnvThread *thread;
    LnvFswReadDirChangesExWFn_ read_dir_ex;
    LnvCondVar cv;
    bool cv_init;
    bool thread_started;
    bool worker_exiting;
    LnvFswWinRoot_ *roots;
} LnvFswWinState_;

/* ==== Path conversion helpers =============================================================== */

static bool lnv_fsw_win_is_extended_prefix_(const WCHAR *p, size_t len)
{
    return len >= 4u && p[0] == L'\\' && p[1] == L'\\' && p[2] == L'?' && p[3] == L'\\';
}

/* Converts UTF-8 input to a NUL-terminated full absolute UTF-16 path with \\?\ prefix
 * (mirroring src/core/fs.c conventions for long paths). */
static LnvResult lnv_fsw_win_make_wide_long_path_(const LnvAllocator *a, const char *path_utf8,
                                                  WCHAR **out_wide, size_t *out_alloc,
                                                  size_t *out_chars)
{
    size_t u8_len = strlen(path_utf8);
    size_t wlen = 0u, full_cap, full_len, need_chars, alloc_bytes;
    WCHAR *raw = NULL, *full = NULL, *ext = NULL;
    LnvResult res;

    *out_wide = NULL;
    *out_alloc = 0u;
    *out_chars = 0u;

    res = lnv_utf8_to_utf16(path_utf8, u8_len, NULL, 0u, &wlen);
    if (res != LNV_OK) return LNV_ERR_INVALID_ARGUMENT;
    if (wlen == 0u || wlen >= 32760u) return LNV_ERR_LIMIT_EXCEEDED;

    {
        size_t raw_chars = wlen + 1u;
        size_t i;
        raw = (WCHAR *)lnv_alloc_array(a, raw_chars, sizeof(WCHAR), LNV_ALIGNOF(WCHAR));
        if (raw == NULL) return LNV_ERR_OUT_OF_MEMORY;
        res = lnv_utf8_to_utf16(path_utf8, u8_len, (uint16_t *)raw, wlen, &wlen);
        if (res != LNV_OK) {
            lnv_free(a, raw, raw_chars * sizeof(WCHAR), LNV_ALIGNOF(WCHAR));
            return LNV_ERR_INVALID_ARGUMENT;
        }
        raw[wlen] = L'\0';
        for (i = 0; i < wlen; ++i) {
            if (raw[i] == L'/') raw[i] = L'\\';
        }
        if (lnv_fsw_win_is_extended_prefix_(raw, wlen)) {
            *out_wide = raw;
            *out_alloc = raw_chars * sizeof(WCHAR);
            *out_chars = wlen;
            return LNV_OK;
        }

        full_cap = (size_t)GetFullPathNameW(raw, 0u, NULL, NULL);
        if (full_cap == 0u || full_cap >= 32760u) {
            lnv_free(a, raw, raw_chars * sizeof(WCHAR), LNV_ALIGNOF(WCHAR));
            return LNV_ERR_INVALID_ARGUMENT;
        }
        full = (WCHAR *)lnv_alloc_array(a, full_cap + 1u, sizeof(WCHAR), LNV_ALIGNOF(WCHAR));
        if (full == NULL) {
            lnv_free(a, raw, raw_chars * sizeof(WCHAR), LNV_ALIGNOF(WCHAR));
            return LNV_ERR_OUT_OF_MEMORY;
        }
        full_len = (size_t)GetFullPathNameW(raw, (DWORD)(full_cap + 1u), full, NULL);
        lnv_free(a, raw, raw_chars * sizeof(WCHAR), LNV_ALIGNOF(WCHAR));
    }
    if (full_len == 0u || full_len > full_cap) {
        lnv_free(a, full, (full_cap + 1u) * sizeof(WCHAR), LNV_ALIGNOF(WCHAR));
        return LNV_ERR_INVALID_ARGUMENT;
    }

    /* Strip trailing backslashes except for drive root (C:\) or extended drive root (\\?\C:\). */
    while (full_len > 3u && (full[full_len - 1u] == L'\\' || full[full_len - 1u] == L'/')) {
        if (lnv_fsw_win_is_extended_prefix_(full, full_len) && full_len <= 7u) break;
        full[--full_len] = L'\0';
    }

    if (lnv_fsw_win_is_extended_prefix_(full, full_len)) {
        *out_wide = full;
        *out_alloc = (full_cap + 1u) * sizeof(WCHAR);
        *out_chars = full_len;
        return LNV_OK;
    }

    if (full_len >= 2u && full[0] == L'\\' && full[1] == L'\\') {
        /* UNC path: \\server\share\... -> \\?\UNC\server\share\... */
        need_chars = 8u + (full_len - 2u);
        if (need_chars >= 32767u) {
            lnv_free(a, full, (full_cap + 1u) * sizeof(WCHAR), LNV_ALIGNOF(WCHAR));
            return LNV_ERR_LIMIT_EXCEEDED;
        }
        if (lnv_mul_overflow_size(need_chars + 1u, sizeof(WCHAR), &alloc_bytes)) {
            lnv_free(a, full, (full_cap + 1u) * sizeof(WCHAR), LNV_ALIGNOF(WCHAR));
            return LNV_ERR_OVERFLOW;
        }
        ext = (WCHAR *)lnv_alloc(a, alloc_bytes, LNV_ALIGNOF(WCHAR));
        if (ext == NULL) {
            lnv_free(a, full, (full_cap + 1u) * sizeof(WCHAR), LNV_ALIGNOF(WCHAR));
            return LNV_ERR_OUT_OF_MEMORY;
        }
        memcpy(ext, L"\\\\?\\UNC\\", 8u * sizeof(WCHAR));
        memcpy(ext + 8u, full + 2u, (full_len - 2u) * sizeof(WCHAR));
        ext[need_chars] = L'\0';
    } else {
        need_chars = 4u + full_len;
        if (need_chars >= 32767u) {
            lnv_free(a, full, (full_cap + 1u) * sizeof(WCHAR), LNV_ALIGNOF(WCHAR));
            return LNV_ERR_LIMIT_EXCEEDED;
        }
        if (lnv_mul_overflow_size(need_chars + 1u, sizeof(WCHAR), &alloc_bytes)) {
            lnv_free(a, full, (full_cap + 1u) * sizeof(WCHAR), LNV_ALIGNOF(WCHAR));
            return LNV_ERR_OVERFLOW;
        }
        ext = (WCHAR *)lnv_alloc(a, alloc_bytes, LNV_ALIGNOF(WCHAR));
        if (ext == NULL) {
            lnv_free(a, full, (full_cap + 1u) * sizeof(WCHAR), LNV_ALIGNOF(WCHAR));
            return LNV_ERR_OUT_OF_MEMORY;
        }
        memcpy(ext, L"\\\\?\\", 4u * sizeof(WCHAR));
        memcpy(ext + 4u, full, full_len * sizeof(WCHAR));
        ext[need_chars] = L'\0';
    }

    lnv_free(a, full, (full_cap + 1u) * sizeof(WCHAR), LNV_ALIGNOF(WCHAR));
    *out_wide = ext;
    *out_alloc = alloc_bytes;
    *out_chars = need_chars;
    return LNV_OK;
}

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

static bool lnv_fsw_win_check_handle_gone_(HANDLE dir)
{
    FILE_STANDARD_INFO fsi;
    memset(&fsi, 0, sizeof(fsi));
    if (!GetFileInformationByHandleEx(dir, FileStandardInfo, &fsi, sizeof(fsi))) {
        return lnv_fsw_win_is_root_gone_err_(GetLastError());
    }
    return fsi.DeletePending != FALSE;
}

static void lnv_fsw_win_normalize_slashes_(char *p, size_t len)
{
    size_t i;
    for (i = 0; i < len; ++i) {
        if (p[i] == '\\') p[i] = '/';
    }
}

/* Query is_dir and is_hidden ONLY on the fallback ReadDirectoryChangesW path. */
static void lnv_fsw_win_query_attrs_fallback_(const LnvFswWinRoot_ *r,
                                              const WCHAR *rel_name,
                                              size_t rel_chars,
                                              uint32_t *out_is_dir,
                                              bool *out_is_hidden)
{
    WCHAR stack_buf[512];
    WCHAR *full = stack_buf;
    size_t base_chars = wcslen(r->wide_path);
    bool add_sep = (base_chars > 0u && r->wide_path[base_chars - 1u] != L'\\');
    size_t total = base_chars + (add_sep ? 1u : 0u) + rel_chars + 1u;
    DWORD attrs;

    *out_is_dir = 0u;
    *out_is_hidden = false;
    if (total > 32767u) return;
    if (total > LNV_ARRAY_COUNT(stack_buf)) {
        full = (WCHAR *)lnv_alloc_array(r->w->alloc, total, sizeof(WCHAR), LNV_ALIGNOF(WCHAR));
        if (full == NULL) return;
    }
    memcpy(full, r->wide_path, base_chars * sizeof(WCHAR));
    if (add_sep) full[base_chars++] = L'\\';
    if (rel_chars > 0u) memcpy(full + base_chars, rel_name, rel_chars * sizeof(WCHAR));
    full[base_chars + rel_chars] = L'\0';

    attrs = GetFileAttributesW(full);
    if (attrs != INVALID_FILE_ATTRIBUTES) {
        *out_is_dir = (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0u ? 1u : 0u;
        *out_is_hidden = (attrs & FILE_ATTRIBUTE_HIDDEN) != 0u;
    }
    if (full != stack_buf) {
        lnv_free(r->w->alloc, full, total * sizeof(WCHAR), LNV_ALIGNOF(WCHAR));
    }
}

/* ==== Issue & parse ReadDirectoryChanges(Ex)W =============================================== */

static LnvResult lnv_fsw_win_arm_(LnvFswWinState_ *st, LnvFswWinRoot_ *r)
{
    BOOL ok;
    DWORD err;
    BOOL recursive = (r->flags & LNV_FS_WATCH_RECURSIVE) != 0u ? TRUE : FALSE;

    memset(&r->ov, 0, sizeof(r->ov));
    if (r->use_ex && st->read_dir_ex != NULL) {
        ok = st->read_dir_ex(r->dir, r->buf, (DWORD)r->buf_alloc, recursive,
                             LNV_FSW_WIN_NOTIFY_FILTER_, NULL, &r->ov, NULL,
                             LNV_FSW_WIN_INFO_EXTENDED_);
        if (!ok) {
            err = GetLastError();
            if (err == ERROR_INVALID_FUNCTION || err == ERROR_NOT_SUPPORTED || err == ERROR_INVALID_PARAMETER) {
                /* Filesystem / OS does not support ReadDirectoryNotifyExtendedInformation: fall back. */
                r->use_ex = false;
                memset(&r->ov, 0, sizeof(r->ov));
                ok = ReadDirectoryChangesW(r->dir, r->buf, (DWORD)r->buf_alloc, recursive,
                                           LNV_FSW_WIN_NOTIFY_FILTER_, NULL, &r->ov, NULL);
            } else if (err != ERROR_IO_PENDING) {
                return lnv_fsw_win_map_err_(err);
            }
        }
    } else {
        ok = ReadDirectoryChangesW(r->dir, r->buf, (DWORD)r->buf_alloc, recursive,
                                   LNV_FSW_WIN_NOTIFY_FILTER_, NULL, &r->ov, NULL);
    }

    if (!ok) {
        err = GetLastError();
        if (err != ERROR_IO_PENDING) {
            return lnv_fsw_win_map_err_(err);
        }
    }
    r->io_in_flight = true;
    return LNV_OK;
}

static void lnv_fsw_win_flush_unpaired_rename_locked_(LnvFswWinRoot_ *r, int64_t now_ns)
{
    if (!r->has_pending_rename) return;
    lnv_fsw_push_event_locked_(r->w, r->id, LNV_FS_WATCH_REMOVED,
                               r->pending_rename_is_dir, r->pending_rename_hidden,
                               r->pending_rename_old, r->pending_rename_old_len,
                               NULL, 0u, now_ns);
    r->has_pending_rename = false;
    r->pending_rename_old_len = 0u;
}

static void lnv_fsw_win_dispatch_action_locked_(LnvFswWinRoot_ *r,
                                                DWORD action,
                                                const WCHAR *name_w,
                                                DWORD name_bytes,
                                                DWORD attrs,
                                                bool has_attrs,
                                                int64_t now_ns)
{
    char utf8[LNV_FSW_MAX_PATH_BYTES_ + 1u];
    size_t wchars = (size_t)(name_bytes / sizeof(WCHAR));
    size_t u8_len = 0u;
    uint32_t is_dir = 0u;
    bool is_hidden = false;
    LnvResult conv;

    if (wchars == 0u || (name_bytes % sizeof(WCHAR)) != 0u) return;

    {
        size_t i;
        for (i = 0; i < wchars; ++i) {
            if (name_w[i] == L'\0') {
                wchars = i;
                break;
            }
        }
    }
    if (wchars == 0u) return;

    conv = lnv_utf16_to_utf8((const uint16_t *)name_w, wchars, utf8, LNV_FSW_MAX_PATH_BYTES_, &u8_len);
    if (conv == LNV_ERR_INVALID_DATA) {
        /* RFC-0035 decision #11: skip single invalid UTF-16 entry and emit OVERFLOW. */
        lnv_fsw_mark_overflow_locked_(r->w, r->id);
        return;
    }
    if (conv != LNV_OK || u8_len == 0u || u8_len > LNV_FSW_MAX_PATH_BYTES_) {
        lnv_fsw_mark_overflow_locked_(r->w, r->id);
        return;
    }
    utf8[u8_len] = '\0';
    lnv_fsw_win_normalize_slashes_(utf8, u8_len);

    if (has_attrs) {
        is_dir = (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0u ? 1u : 0u;
        is_hidden = (attrs & FILE_ATTRIBUTE_HIDDEN) != 0u;
    } else if (action != FILE_ACTION_REMOVED && action != FILE_ACTION_RENAMED_OLD_NAME) {
        lnv_fsw_win_query_attrs_fallback_(r, name_w, wchars, &is_dir, &is_hidden);
    }

    switch (action) {
    case FILE_ACTION_ADDED:
        lnv_fsw_win_flush_unpaired_rename_locked_(r, now_ns);
        lnv_fsw_push_event_locked_(r->w, r->id, LNV_FS_WATCH_CREATED, is_dir, is_hidden,
                                   utf8, u8_len, NULL, 0u, now_ns);
        break;
    case FILE_ACTION_MODIFIED:
        lnv_fsw_win_flush_unpaired_rename_locked_(r, now_ns);
        /* RFC-0035 decision #4: directories never report MODIFIED (filter parent-dir noise). */
        if (!is_dir) {
            lnv_fsw_push_event_locked_(r->w, r->id, LNV_FS_WATCH_MODIFIED, 0u, is_hidden,
                                       utf8, u8_len, NULL, 0u, now_ns);
        }
        break;
    case FILE_ACTION_REMOVED:
        lnv_fsw_win_flush_unpaired_rename_locked_(r, now_ns);
        lnv_fsw_push_event_locked_(r->w, r->id, LNV_FS_WATCH_REMOVED, is_dir, is_hidden,
                                   utf8, u8_len, NULL, 0u, now_ns);
        break;
    case FILE_ACTION_RENAMED_OLD_NAME:
        lnv_fsw_win_flush_unpaired_rename_locked_(r, now_ns);
        memcpy(r->pending_rename_old, utf8, u8_len + 1u);
        r->pending_rename_old_len = u8_len;
        r->pending_rename_is_dir = is_dir;
        r->pending_rename_hidden = is_hidden;
        r->has_pending_rename = true;
        break;
    case FILE_ACTION_RENAMED_NEW_NAME:
        if (r->has_pending_rename) {
            bool any_hidden = r->pending_rename_hidden && is_hidden;
            uint32_t d = is_dir ? 1u : r->pending_rename_is_dir;
            lnv_fsw_push_event_locked_(r->w, r->id, LNV_FS_WATCH_RENAMED, d, any_hidden,
                                       utf8, u8_len,
                                       r->pending_rename_old, r->pending_rename_old_len,
                                       now_ns);
            r->has_pending_rename = false;
            r->pending_rename_old_len = 0u;
        } else {
            lnv_fsw_push_event_locked_(r->w, r->id, LNV_FS_WATCH_CREATED, is_dir, is_hidden,
                                       utf8, u8_len, NULL, 0u, now_ns);
        }
        break;
    default:
        break;
    }
}

static void lnv_fsw_win_parse_buffer_locked_(LnvFswWinRoot_ *r, DWORD bytes, int64_t now_ns)
{
    size_t offset = 0u;
    if (r->use_ex) {
        const size_t min_hdr = offsetof(LnvFswWinExtInfo_, FileName);
        while (offset + min_hdr <= (size_t)bytes) {
            const LnvFswWinExtInfo_ *info = (const LnvFswWinExtInfo_ *)(const void *)(r->buf + offset);
            if (offset + min_hdr + (size_t)info->FileNameLength > (size_t)bytes) {
                lnv_fsw_mark_overflow_locked_(r->w, r->id);
                break;
            }
            lnv_fsw_win_dispatch_action_locked_(r, info->Action, info->FileName,
                                                info->FileNameLength, info->FileAttributes,
                                                true, now_ns);
            if (info->NextEntryOffset == 0u) break;
            if ((size_t)info->NextEntryOffset > (size_t)bytes - offset) {
                lnv_fsw_mark_overflow_locked_(r->w, r->id);
                break;
            }
            offset += (size_t)info->NextEntryOffset;
        }
    } else {
        const size_t min_hdr = offsetof(FILE_NOTIFY_INFORMATION, FileName);
        while (offset + min_hdr <= (size_t)bytes) {
            const FILE_NOTIFY_INFORMATION *info = (const FILE_NOTIFY_INFORMATION *)(const void *)(r->buf + offset);
            if (offset + min_hdr + (size_t)info->FileNameLength > (size_t)bytes) {
                lnv_fsw_mark_overflow_locked_(r->w, r->id);
                break;
            }
            lnv_fsw_win_dispatch_action_locked_(r, info->Action, info->FileName,
                                                info->FileNameLength, 0u, false, now_ns);
            if (info->NextEntryOffset == 0u) break;
            if ((size_t)info->NextEntryOffset > (size_t)bytes - offset) {
                lnv_fsw_mark_overflow_locked_(r->w, r->id);
                break;
            }
            offset += (size_t)info->NextEntryOffset;
        }
    }
    lnv_fsw_win_flush_unpaired_rename_locked_(r, now_ns);
}

static void lnv_fsw_win_unlink_and_free_root_locked_(LnvFswWinState_ *st, LnvFswWinRoot_ *r)
{
    LnvFswWinRoot_ **pp = &st->roots;
    const LnvAllocator *a = r->w->alloc;
    while (*pp != NULL) {
        if (*pp == r) {
            *pp = r->next;
            break;
        }
        pp = &(*pp)->next;
    }
    if (r->dir != INVALID_HANDLE_VALUE) {
        CloseHandle(r->dir);
        r->dir = INVALID_HANDLE_VALUE;
    }
    if (r->buf != NULL) {
        lnv_free(a, r->buf, r->buf_alloc, 8u);
        r->buf = NULL;
    }
    if (r->wide_path != NULL) {
        lnv_free(a, r->wide_path, r->wide_path_alloc, LNV_ALIGNOF(WCHAR));
        r->wide_path = NULL;
    }
    r->remove_done = true;
    lnv_cond_broadcast(&st->cv);
}

/* ==== Worker thread ========================================================================= */

static void lnv_fsw_win_worker_(void *user)
{
    LnvFsWatch *w = (LnvFsWatch *)user;
    LnvFswWinState_ *st = (LnvFswWinState_ *)w->be;

    for (;;) {
        int64_t now_ns, wait_ns;
        DWORD timeout_ms, bytes = 0u;
        ULONG_PTR key = 0u;
        LPOVERLAPPED ov = NULL;
        BOOL ok;
        DWORD err = ERROR_SUCCESS;
        bool should_wake = false;
        bool stop_now = false;

        lnv_mutex_lock(&w->mu);
        if (st->worker_exiting) {
            lnv_mutex_unlock(&w->mu);
            break;
        }
        now_ns = lnv_time_now_ns();
        should_wake = lnv_fsw_prepare_wake_locked_(w, now_ns);
        wait_ns = lnv_fsw_next_worker_wait_ns_locked_(w, now_ns);
        lnv_mutex_unlock(&w->mu);

        if (should_wake) lnv_fsw_invoke_wake_(w);

        if (wait_ns < 0) {
            timeout_ms = INFINITE;
        } else if (wait_ns == 0) {
            timeout_ms = 0u;
        } else {
            int64_t ms = (wait_ns + LNV_NS_PER_MS - 1ll) / LNV_NS_PER_MS;
            if (ms < 1) ms = 1;
            if (ms > (int64_t)MAXDWORD - 1) ms = (int64_t)MAXDWORD - 1;
            timeout_ms = (DWORD)ms;
        }

        ok = GetQueuedCompletionStatus(st->iocp, &bytes, &key, &ov, timeout_ms);
        if (!ok) err = GetLastError();

        /* Count non-timeout wakeups? Wait: count ALL wakeups (incl. debounce expiry / spurious)
         * when not stopping, so idle-2s verifies ZERO wakeups of ANY kind. */
        if (key != LNV_FSW_WIN_KEY_STOP_) {
            (void)lnv_atomic_fetch_add_u64(&w->worker_wake_count, 1u, LNV_ORDER_RELAXED);
        }

        if (!ok && ov == NULL) {
            /* Timeout (WAIT_TIMEOUT) or IOCP error: loop will call prepare_wake_locked_. */
            if (err == WAIT_TIMEOUT) continue;
            lnv_mutex_lock(&w->mu);
            if (st->worker_exiting) {
                lnv_mutex_unlock(&w->mu);
                break;
            }
            lnv_mutex_unlock(&w->mu);
            continue;
        }

        if (key == LNV_FSW_WIN_KEY_ADD_) {
            LnvFswWinRoot_ *r = (LnvFswWinRoot_ *)(void *)ov;
            LnvResult ar = lnv_fsw_win_arm_(st, r);
            lnv_mutex_lock(&w->mu);
            r->add_result = ar;
            r->add_done = true;
            if (ar == LNV_OK) {
                r->next = st->roots;
                st->roots = r;
            }
            lnv_cond_broadcast(&st->cv);
            lnv_mutex_unlock(&w->mu);
            continue;
        }

        if (key == LNV_FSW_WIN_KEY_REMOVE_) {
            LnvFswWinRoot_ *r = (LnvFswWinRoot_ *)(void *)ov;
            lnv_mutex_lock(&w->mu);
            r->closing = true;
            if (r->io_in_flight) {
                if (!r->cancel_issued && r->dir != INVALID_HANDLE_VALUE) {
                    r->cancel_issued = true;
                    CancelIoEx(r->dir, &r->ov);
                }
            } else {
                lnv_fsw_win_unlink_and_free_root_locked_(st, r);
            }
            lnv_mutex_unlock(&w->mu);
            continue;
        }

        if (key == LNV_FSW_WIN_KEY_WAKE_) {
            continue;
        }

        if (key == LNV_FSW_WIN_KEY_STOP_) {
            LnvFswWinRoot_ *r;
            lnv_mutex_lock(&w->mu);
            for (r = st->roots; r != NULL; r = r->next) {
                r->closing = true;
                if (r->io_in_flight && !r->cancel_issued && r->dir != INVALID_HANDLE_VALUE) {
                    r->cancel_issued = true;
                    CancelIoEx(r->dir, &r->ov);
                }
            }
            /* Wait until every in-flight OVERLAPPED completion has been drained. */
            stop_now = true;
            for (r = st->roots; r != NULL; r = r->next) {
                if (r->io_in_flight) {
                    stop_now = false;
                    break;
                }
            }
            if (stop_now) {
                while (st->roots != NULL) {
                    LnvFswWinRoot_ *cur = st->roots;
                    LnvFswWinRoot_ *next = cur->next;
                    const LnvAllocator *a = w->alloc;
                    if (cur->dir != INVALID_HANDLE_VALUE) CloseHandle(cur->dir);
                    if (cur->buf != NULL) lnv_free(a, cur->buf, cur->buf_alloc, 8u);
                    if (cur->wide_path != NULL) lnv_free(a, cur->wide_path, cur->wide_path_alloc, LNV_ALIGNOF(WCHAR));
                    lnv_free(a, cur, sizeof(LnvFswWinRoot_), LNV_ALIGNOF(LnvFswWinRoot_));
                    st->roots = next;
                }
                st->worker_exiting = true;
                lnv_mutex_unlock(&w->mu);
                break;
            }
            lnv_mutex_unlock(&w->mu);
            continue;
        }

        /* Real directory notification completion (key == LnvFswWinRoot_*). */
        {
            LnvFswWinRoot_ *r = (LnvFswWinRoot_ *)(void *)key;
            bool need_rearm = false;
            lnv_mutex_lock(&w->mu);
            r->io_in_flight = false;

            if (r->closing || w->stopping) {
                if (w->stopping) {
                    /* Stop loop checks remaining in-flight roots after draining. */
                    bool any_flight = false;
                    LnvFswWinRoot_ *it;
                    for (it = st->roots; it != NULL; it = it->next) {
                        if (it->io_in_flight) {
                            any_flight = true;
                            break;
                        }
                    }
                    if (!any_flight) {
                        while (st->roots != NULL) {
                            LnvFswWinRoot_ *cur = st->roots;
                            LnvFswWinRoot_ *next = cur->next;
                            const LnvAllocator *a = w->alloc;
                            if (cur->dir != INVALID_HANDLE_VALUE) CloseHandle(cur->dir);
                            if (cur->buf != NULL) lnv_free(a, cur->buf, cur->buf_alloc, 8u);
                            if (cur->wide_path != NULL) lnv_free(a, cur->wide_path, cur->wide_path_alloc, LNV_ALIGNOF(WCHAR));
                            lnv_free(a, cur, sizeof(LnvFswWinRoot_), LNV_ALIGNOF(LnvFswWinRoot_));
                            st->roots = next;
                        }
                        st->worker_exiting = true;
                        lnv_mutex_unlock(&w->mu);
                        break;
                    }
                } else {
                    lnv_fsw_win_unlink_and_free_root_locked_(st, r);
                }
                lnv_mutex_unlock(&w->mu);
                continue;
            }

            now_ns = lnv_time_now_ns();
            if (!ok) {
                if (err == ERROR_OPERATION_ABORTED) {
                    lnv_fsw_mark_root_gone_locked_(w, r->id);
                    r->gone = true;
                } else if (err == ERROR_NOTIFY_ENUM_DIR) {
                    lnv_fsw_mark_overflow_locked_(w, r->id);
                    need_rearm = true;
                } else if (lnv_fsw_win_is_root_gone_err_(err) || lnv_fsw_win_check_handle_gone_(r->dir)) {
                    lnv_fsw_mark_root_gone_locked_(w, r->id);
                    r->gone = true;
                } else {
                    lnv_fsw_mark_overflow_locked_(w, r->id);
                    need_rearm = true;
                }
            } else if (bytes == 0u) {
                if (lnv_fsw_win_check_handle_gone_(r->dir)) {
                    lnv_fsw_mark_root_gone_locked_(w, r->id);
                    r->gone = true;
                } else {
                    lnv_fsw_mark_overflow_locked_(w, r->id);
                    need_rearm = true;
                }
            } else {
                lnv_fsw_win_parse_buffer_locked_(r, bytes, now_ns);
                need_rearm = true;
            }

            if (need_rearm) {
                LnvResult ar = lnv_fsw_win_arm_(st, r);
                if (ar != LNV_OK) {
                    lnv_fsw_mark_root_gone_locked_(w, r->id);
                    r->gone = true;
                }
            }
            if (r->gone && r->dir != INVALID_HANDLE_VALUE) {
                CloseHandle(r->dir);
                r->dir = INVALID_HANDLE_VALUE;
            }
            lnv_mutex_unlock(&w->mu);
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
    LnvFswWinState_ *st = (LnvFswWinState_ *)lnv_alloc(w->alloc, sizeof(LnvFswWinState_),
                                                       LNV_ALIGNOF(LnvFswWinState_));
    if (st == NULL) return LNV_ERR_OUT_OF_MEMORY;
    memset(st, 0, sizeof(*st));

    if (lnv_cond_init(&st->cv) != LNV_OK) {
        lnv_free(w->alloc, st, sizeof(LnvFswWinState_), LNV_ALIGNOF(LnvFswWinState_));
        return LNV_ERR_OUT_OF_MEMORY;
    }
    st->cv_init = true;

    /* Runtime lookup of ReadDirectoryChangesExW (Windows 10 1709+). */
    {
        HMODULE k32 = GetModuleHandleW(L"kernel32.dll");
        if (k32 != NULL) {
            FARPROC fp = GetProcAddress(k32, "ReadDirectoryChangesExW");
            if (fp != NULL) {
                memcpy(&st->read_dir_ex, &fp, sizeof(st->read_dir_ex));
            }
        }
    }
    w->be = st;
    return LNV_OK;
}

void lnv_fsw_be_destroy_(LnvFsWatch *w)
{
    LnvFswWinState_ *st = (LnvFswWinState_ *)w->be;
    if (st == NULL) return;

    if (st->thread_started) {
        PostQueuedCompletionStatus(st->iocp, 0u, LNV_FSW_WIN_KEY_STOP_, NULL);
        lnv_thread_join(st->thread);
        st->thread = NULL;
        st->thread_started = false;
    }
    if (st->iocp != NULL) {
        CloseHandle(st->iocp);
        st->iocp = NULL;
    }
    if (st->cv_init) {
        lnv_cond_destroy(&st->cv);
        st->cv_init = false;
    }
    lnv_free(w->alloc, st, sizeof(LnvFswWinState_), LNV_ALIGNOF(LnvFswWinState_));
    w->be = NULL;
}

LnvResult lnv_fsw_be_canonicalize_dir_(LnvFsWatch *w, const char *path_utf8,
                                       char **out_canon, size_t *out_canon_alloc)
{
    WCHAR *wide = NULL;
    size_t wide_alloc = 0u, wide_chars = 0u;
    DWORD attrs;
    size_t u8_len = 0u, alloc_bytes, i;
    char *canon = NULL;
    LnvResult res;

    *out_canon = NULL;
    *out_canon_alloc = 0u;

    res = lnv_fsw_win_make_wide_long_path_(w->alloc, path_utf8, &wide, &wide_alloc, &wide_chars);
    if (res != LNV_OK) return res;

    attrs = GetFileAttributesW(wide);
    if (attrs == INVALID_FILE_ATTRIBUTES) {
        res = lnv_fsw_win_map_err_(GetLastError());
        lnv_free(w->alloc, wide, wide_alloc, LNV_ALIGNOF(WCHAR));
        return res;
    }
    if ((attrs & FILE_ATTRIBUTE_DIRECTORY) == 0u) {
        lnv_free(w->alloc, wide, wide_alloc, LNV_ALIGNOF(WCHAR));
        return LNV_ERR_INVALID_ARGUMENT;
    }

    res = lnv_utf16_to_utf8((const uint16_t *)wide, wide_chars, NULL, 0u, &u8_len);
    if (res != LNV_OK || lnv_add_overflow_size(u8_len, 1u, &alloc_bytes)) {
        lnv_free(w->alloc, wide, wide_alloc, LNV_ALIGNOF(WCHAR));
        return res != LNV_OK ? res : LNV_ERR_OVERFLOW;
    }
    canon = (char *)lnv_alloc(w->alloc, alloc_bytes, 1u);
    if (canon == NULL) {
        lnv_free(w->alloc, wide, wide_alloc, LNV_ALIGNOF(WCHAR));
        return LNV_ERR_OUT_OF_MEMORY;
    }
    res = lnv_utf16_to_utf8((const uint16_t *)wide, wide_chars, canon, u8_len, &u8_len);
    lnv_free(w->alloc, wide, wide_alloc, LNV_ALIGNOF(WCHAR));
    if (res != LNV_OK) {
        lnv_free(w->alloc, canon, alloc_bytes, 1u);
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
    LnvFswWinRoot_ *wr = NULL;
    WCHAR *wide = NULL;
    size_t wide_alloc = 0u, wide_chars = 0u;
    HANDLE dir = INVALID_HANDLE_VALUE;
    LnvResult res;

    res = lnv_fsw_win_make_wide_long_path_(w->alloc, root->canon_path, &wide, &wide_alloc, &wide_chars);
    if (res != LNV_OK) return res;

    /* Lazy-start single IOCP and worker thread on the first add(). */
    if (st->iocp == NULL) {
        st->iocp = CreateIoCompletionPort(INVALID_HANDLE_VALUE, NULL, 0u, 1u);
        if (st->iocp == NULL) {
            lnv_free(w->alloc, wide, wide_alloc, LNV_ALIGNOF(WCHAR));
            return lnv_fsw_win_map_err_(GetLastError());
        }
    }
    if (!st->thread_started) {
        res = lnv_thread_create(w->alloc, lnv_fsw_win_worker_, w, "lnv-fs-watch", &st->thread);
        if (res != LNV_OK) {
            lnv_free(w->alloc, wide, wide_alloc, LNV_ALIGNOF(WCHAR));
            return res;
        }
        st->thread_started = true;
    }

    dir = CreateFileW(wide,
                      FILE_LIST_DIRECTORY,
                      FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                      NULL,
                      OPEN_EXISTING,
                      FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OVERLAPPED,
                      NULL);
    if (dir == INVALID_HANDLE_VALUE) {
        res = lnv_fsw_win_map_err_(GetLastError());
        lnv_free(w->alloc, wide, wide_alloc, LNV_ALIGNOF(WCHAR));
        return res;
    }

    wr = (LnvFswWinRoot_ *)lnv_alloc(w->alloc, sizeof(LnvFswWinRoot_), LNV_ALIGNOF(LnvFswWinRoot_));
    if (wr == NULL) {
        CloseHandle(dir);
        lnv_free(w->alloc, wide, wide_alloc, LNV_ALIGNOF(WCHAR));
        return LNV_ERR_OUT_OF_MEMORY;
    }
    memset(wr, 0, sizeof(*wr));
    wr->buf = (uint8_t *)lnv_alloc(w->alloc, LNV_FSW_WIN_BUF_BYTES_, 8u);
    if (wr->buf == NULL) {
        CloseHandle(dir);
        lnv_free(w->alloc, wide, wide_alloc, LNV_ALIGNOF(WCHAR));
        lnv_free(w->alloc, wr, sizeof(LnvFswWinRoot_), LNV_ALIGNOF(LnvFswWinRoot_));
        return LNV_ERR_OUT_OF_MEMORY;
    }
    wr->w = w;
    wr->id = root->id;
    wr->flags = root->flags;
    wr->dir = dir;
    wr->buf_alloc = LNV_FSW_WIN_BUF_BYTES_;
    wr->wide_path = wide;
    wr->wide_path_alloc = wide_alloc;
    wr->use_ex = (st->read_dir_ex != NULL);

    if (CreateIoCompletionPort(dir, st->iocp, (ULONG_PTR)(void *)wr, 0u) == NULL) {
        res = lnv_fsw_win_map_err_(GetLastError());
        CloseHandle(dir);
        lnv_free(w->alloc, wr->buf, wr->buf_alloc, 8u);
        lnv_free(w->alloc, wr->wide_path, wr->wide_path_alloc, LNV_ALIGNOF(WCHAR));
        lnv_free(w->alloc, wr, sizeof(LnvFswWinRoot_), LNV_ALIGNOF(LnvFswWinRoot_));
        return res;
    }

    lnv_mutex_lock(&w->mu);
    root->be_root = wr;
    lnv_mutex_unlock(&w->mu);

    if (!PostQueuedCompletionStatus(st->iocp, 0u, LNV_FSW_WIN_KEY_ADD_, (LPOVERLAPPED)(void *)wr)) {
        res = lnv_fsw_win_map_err_(GetLastError());
        lnv_mutex_lock(&w->mu);
        root->be_root = NULL;
        lnv_mutex_unlock(&w->mu);
        CloseHandle(dir);
        lnv_free(w->alloc, wr->buf, wr->buf_alloc, 8u);
        lnv_free(w->alloc, wr->wide_path, wr->wide_path_alloc, LNV_ALIGNOF(WCHAR));
        lnv_free(w->alloc, wr, sizeof(LnvFswWinRoot_), LNV_ALIGNOF(LnvFswWinRoot_));
        return res;
    }

    lnv_mutex_lock(&w->mu);
    while (!wr->add_done) {
        lnv_cond_wait(&st->cv, &w->mu);
    }
    res = wr->add_result;
    if (res != LNV_OK) {
        root->be_root = NULL;
    }
    lnv_mutex_unlock(&w->mu);

    if (res != LNV_OK) {
        CloseHandle(dir);
        lnv_free(w->alloc, wr->buf, wr->buf_alloc, 8u);
        lnv_free(w->alloc, wr->wide_path, wr->wide_path_alloc, LNV_ALIGNOF(WCHAR));
        lnv_free(w->alloc, wr, sizeof(LnvFswWinRoot_), LNV_ALIGNOF(LnvFswWinRoot_));
    }
    return res;
}

void lnv_fsw_be_remove_(LnvFsWatch *w, LnvFswRoot_ *root)
{
    LnvFswWinState_ *st = (LnvFswWinState_ *)w->be;
    LnvFswWinRoot_ *wr = (LnvFswWinRoot_ *)root->be_root;
    if (st == NULL || wr == NULL) return;

    if (!st->thread_started || st->iocp == NULL) {
        root->be_root = NULL;
        return;
    }

    PostQueuedCompletionStatus(st->iocp, 0u, LNV_FSW_WIN_KEY_REMOVE_, (LPOVERLAPPED)(void *)wr);

    lnv_mutex_lock(&w->mu);
    while (!wr->remove_done) {
        lnv_cond_wait(&st->cv, &w->mu);
    }
    root->be_root = NULL;
    lnv_mutex_unlock(&w->mu);

    lnv_free(w->alloc, wr, sizeof(LnvFswWinRoot_), LNV_ALIGNOF(LnvFswWinRoot_));
}

#endif /* LNV_PLATFORM_WINDOWS */
