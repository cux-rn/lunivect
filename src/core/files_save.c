/*
 * Lunivect Core - saving a whole file in one step, and what a link leads to (RFC-0039 section 4.6).
 * SPDX-License-Identifier: MIT
 */
#include "lunivect/core/atomic.h"
#include "lunivect/core/files.h"
#include "os.h"
#include "os_path.h"

#include <string.h>

#if defined(LNV_PLATFORM_WINDOWS)
#  include <winioctl.h>
#else
#  include <stdio.h>
#  if defined(__linux__)
#    include <sys/xattr.h>
#  endif
#endif

#define FILES_LINKS_MAX_ 32u            /* that lead to each other */
#define FILES_TRIES_ 64u
#define FILES_NAME_UNITS_ 255u          /* a name may have this many: UTF-16 units on Windows, bytes elsewhere */
#define FILES_TEMP_UNITS_ 36u           /* ".tmp.", two numbers and a '.' */
#define FILES_CHUNK_ 1048576u

static LnvAtomicU64 g_files_saves_ = {0u};

static bool files_is_sep_(LnvOsChar_ c)
{
#if defined(LNV_PLATFORM_WINDOWS)
    if (c == L'\\') return true;
#endif
    return c == '/';
}

/* ==== Links ========================================================================== */

#if defined(LNV_PLATFORM_WINDOWS)

/* UTF-8 of a path from the system, which begins with "\\?\" or, in a link, with "\??\" or "\\.\". Always with the first of these, because
 * all names are literal there: without it the system would take "x." for "x". */
static LnvResult files_from_system_(const wchar_t *w, size_t n, char *out, size_t *out_len)
{
    LnvResult r;
    if (n < 4u || w[0] != L'\\' || (w[2] != L'?' && w[2] != L'.') || w[3] != L'\\') return LNV_ERR_NOT_FOUND;
    r = lnv_utf16_to_utf8((const uint16_t *)w, n, out, LNV_FS_MAX_PATH_BYTES, out_len);
    if (r != LNV_OK) return r == LNV_ERR_LIMIT_EXCEEDED ? r : LNV_ERR_INVALID_ARGUMENT;
    out[1] = '\\';
    out[2] = '?';       /* not '.': the system would take "x." for "x" then */
    out[*out_len] = '\0';
    return LNV_OK;
}

/* Length of the root of such a path, without the separator: "\\?\C:", "\\?\Volume{...}", "\\?\UNC\server\share". */
static size_t files_root_(const char *path)
{
    size_t n = 4u, more = strncmp(path + 4, "UNC\\", 4u) == 0 ? 2u : 0u;
    for (; path[n] != '\0'; ++n) {
        if (files_is_sep_((LnvOsChar_)(unsigned char)path[n]) && more-- == 0u) break;
    }
    return n;
}

/* Goes on from the folder path[0..n) along `target`, as the system does in a link: "." and ".." are taken out of the text, every
 * other name is literal. `root`: length of what ".." cannot leave. `up`: false for an absolute target. The system does not take
 * ".." out of that, but goes to the folder above the one that the name in front leads to: too rare to do the same here. */
static LnvResult files_walk_(char *path, size_t root, size_t n, bool up, const char *target, size_t len)
{
    size_t i, end;
    for (i = 0u; i < len; i = end + 1u) {
        const char *name = target + i;
        for (end = i; end < len && !files_is_sep_((LnvOsChar_)(unsigned char)target[end]); ++end) {}
        if (end == i || (end - i == 1u && name[0] == '.')) continue;
        if (end - i == 2u && name[0] == '.' && name[1] == '.') {
            if (!up || n <= root) return LNV_ERR_NOT_FOUND;
            while (path[--n] != '\\') {}
            continue;
        }
        if (n + 1u + (end - i) > LNV_FS_MAX_PATH_BYTES) return LNV_ERR_LIMIT_EXCEEDED;
        path[n++] = '\\';
        memcpy(path + n, name, end - i);
        n += end - i;
    }
    if (n == root && n < LNV_FS_MAX_PATH_BYTES) path[n++] = '\\';
    path[n] = '\0';
    return LNV_OK;
}

/* REPARSE_DATA_BUFFER of a symbolic link (MS-FSCC 2.1.2.4), which the headers for programs do not have. */
typedef struct FilesSymlink_ {
    ULONG tag;
    USHORT data_bytes, reserved, target_offset, target_bytes, shown_offset, shown_bytes;
    ULONG flags;        /* 1: relative */
    WCHAR text[1];
} FilesSymlink_;

typedef enum FilesLinkKind_ {
    FILES_NO_LINK_,             /* or nothing is there */
    FILES_OTHER_LINK_,          /* a junction, or a file that is somewhere else */
    FILES_RELATIVE_LINK_,       /* symbolic links */
    FILES_ABSOLUTE_LINK_
} FilesLinkKind_;

/* The target of a symbolic link, as in files_from_system_ if it is absolute. `target`: LNV_FS_MAX_PATH_BYTES + 1 bytes. */
static LnvResult files_read_link_(const wchar_t *os, char *target, size_t *out_len, FilesLinkKind_ *out_kind)
{
    union { FilesSymlink_ link; unsigned char bytes[MAXIMUM_REPARSE_DATA_BUFFER_SIZE]; } u;
    const wchar_t *text;
    const DWORD attributes = GetFileAttributesW(os);
    size_t n = 0u;
    DWORD got = 0u;
    LnvResult r = LNV_OK;
    HANDLE h;
    *out_kind = FILES_NO_LINK_;
    if (attributes == INVALID_FILE_ATTRIBUTES) {
        r = lnv_os_result_(GetLastError());
        return r == LNV_ERR_NOT_FOUND ? LNV_OK : r;     /* after anything else it may be a link */
    }
    if ((attributes & FILE_ATTRIBUTE_REPARSE_POINT) == 0u) return LNV_OK;
    *out_kind = FILES_OTHER_LINK_;
    h = CreateFileW(os, 0u, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING,
                    FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, NULL);
    if (h == INVALID_HANDLE_VALUE) return lnv_os_result_(GetLastError());
    if (!DeviceIoControl(h, FSCTL_GET_REPARSE_POINT, NULL, 0u, &u, (DWORD)sizeof(u), &got, NULL)) r = lnv_os_result_(GetLastError());
    (void)CloseHandle(h);
    if (r != LNV_OK || got < sizeof(FilesSymlink_) || u.link.tag != IO_REPARSE_TAG_SYMLINK ||
        offsetof(FilesSymlink_, text) + u.link.target_offset + (size_t)u.link.target_bytes > got) return r;
    text = (const wchar_t *)(const void *)(u.bytes + offsetof(FilesSymlink_, text) + u.link.target_offset);
    while (n < u.link.target_bytes / sizeof(wchar_t) && text[n] != 0) ++n;      /* the system stops there, too */
    *out_kind = (u.link.flags & 1u) != 0u ? FILES_RELATIVE_LINK_ : FILES_ABSOLUTE_LINK_;
    if (*out_kind == FILES_ABSOLUTE_LINK_) return files_from_system_(text, n, target, out_len);
    r = lnv_utf16_to_utf8((const uint16_t *)text, n, target, LNV_FS_MAX_PATH_BYTES, out_len);
    return r == LNV_OK || r == LNV_ERR_LIMIT_EXCEEDED ? r : LNV_ERR_INVALID_ARGUMENT;
}

/* Follows all symbolic links in `path`, which begins with "\\?\", in its place; the text in `os` is lost. The folders matter
 * for "..", and as in Windows itself a junction is a folder like any other there: ".." leads back to where the junction is. */
static LnvResult files_follow_(char *path, wchar_t *os)
{
    char target[LNV_FS_MAX_PATH_BYTES + 1u];
    size_t root = files_root_(path), n = root, end, len = 0u, rest;
    uint32_t links = 0u;
    while (path[n] != '\0') {
        FilesLinkKind_ kind;
        LnvResult r;
        for (end = n + 1u; path[end] != '\0' && path[end] != '\\'; ++end) {}
        (void)lnv_utf8_to_utf16(path, end, (uint16_t *)os, LNV_OS_PATH_CHARS_ - 1u, &len);
        os[len] = 0;
        r = files_read_link_(os, target, &len, &kind);
        if (r != LNV_OK) return r;
        if (kind < FILES_RELATIVE_LINK_) {
            n = end;
            continue;
        }
        if (++links > FILES_LINKS_MAX_) return LNV_ERR_NOT_FOUND;       /* in a circle */
        rest = strlen(path + end);
        if (len + rest > LNV_FS_MAX_PATH_BYTES) return LNV_ERR_LIMIT_EXCEEDED;
        memcpy(target + len, path + end, rest + 1u);
        len += rest;
        if (kind == FILES_ABSOLUTE_LINK_) {
            root = files_root_(target);
            memcpy(path, target, root);
            r = files_walk_(path, root, root, false, target + root, len - root);
        } else {
            r = files_walk_(path, root, target[0] == '\\' ? root : n, true, target, len);      /* from the root of the volume, or from here */
        }
        if (r != LNV_OK) return r;
        n = root;
    }
    return LNV_OK;
}

#define FILES_FINAL_TRIES_ 8u

typedef struct FilesWinId_ {
    bool has_id128;
    bool has_basic;
    uint64_t vol128;
    uint64_t file128[2];
    DWORD vol32;
    DWORD idx_hi;
    DWORD idx_lo;
} FilesWinId_;

/* mode: 0 = auto (FileIdInfo, else basic), 1 = FileIdInfo only, 2 = basic only. */
static bool files_win_id_get_(HANDLE h, int mode, FilesWinId_ *out, DWORD *out_err)
{
    FILE_ID_INFO id;
    BY_HANDLE_FILE_INFORMATION bi;
    DWORD err = 0u;
    memset(out, 0, sizeof(*out));
    if (out_err != NULL) *out_err = 0u;
    if (mode != 2) {
        if (GetFileInformationByHandleEx(h, FileIdInfo, &id, (DWORD)sizeof(id))) {
            uint64_t part[2];
            memcpy(part, &id.FileId, sizeof(part));
            if (!(part[0] == part[1] && (part[0] == 0u || part[0] == UINT64_MAX))) {
                out->has_id128 = true;
                out->vol128 = id.VolumeSerialNumber;
                out->file128[0] = part[0];
                out->file128[1] = part[1];
                return true;
            }
            if (mode == 1) return false;
        } else {
            err = GetLastError();
            if (mode == 1 || (err != ERROR_INVALID_PARAMETER && err != ERROR_NOT_SUPPORTED && err != ERROR_INVALID_FUNCTION)) {
                if (out_err != NULL) *out_err = err;
                return false;
            }
        }
    }
    if (GetFileInformationByHandle(h, &bi)) {
        out->has_basic = true;
        out->vol32 = bi.dwVolumeSerialNumber;
        out->idx_hi = bi.nFileIndexHigh;
        out->idx_lo = bi.nFileIndexLow;
        return true;
    }
    if (out_err != NULL) *out_err = GetLastError();
    return false;
}

static bool files_win_id_same_(const FilesWinId_ *a, const FilesWinId_ *b)
{
    if (a->has_id128 && b->has_id128) {
        return a->vol128 == b->vol128 && a->file128[0] == b->file128[0] && a->file128[1] == b->file128[1];
    }
    if (a->has_basic && b->has_basic) {
        return a->vol32 == b->vol32 && a->idx_hi == b->idx_hi && a->idx_lo == b->idx_lo;
    }
    return false;
}

static bool files_final_retryable_err_(DWORD err)
{
    return err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND || err == ERROR_INVALID_NAME ||
           err == ERROR_BAD_PATHNAME || err == ERROR_FILENAME_EXCED_RANGE || err == ERROR_ACCESS_DENIED ||
           err == ERROR_SHARING_VIOLATION;
}

/* Reopens the returned path and checks that it identifies the same object as `file` (KI-2055). */
LnvResult lnv_os_final_path_(void *file, wchar_t *out, uint32_t cap, uint32_t flags,
                             uint32_t *out_len, uint32_t *out_win_err)
{
    HANDLE h = (HANDLE)file;
    FilesWinId_ want;
    bool have_want = false, denied = false;
    uint32_t attempt;
    memset(&want, 0, sizeof(want));
    if (out_len != NULL) *out_len = 0u;
    if (out_win_err != NULL) *out_win_err = 0u;
    for (attempt = 0u; attempt < FILES_FINAL_TRIES_; ++attempt) {
        DWORD n = GetFinalPathNameByHandleW(h, out, (DWORD)cap, (DWORD)flags);
        DWORD err = GetLastError();
        if (n == 0u) {
            if (out_win_err != NULL) *out_win_err = err;
            return LNV_ERR_IO;
        }
        if (n >= (DWORD)cap) {
            if (out_len != NULL) *out_len = (uint32_t)n;
            return LNV_ERR_LIMIT_EXCEEDED;
        }
        if (!have_want) {
            DWORD id_err = 0u;
            if (!files_win_id_get_(h, 0, &want, &id_err)) {
                if (out_win_err != NULL) *out_win_err = id_err;
                return LNV_ERR_IO;
            }
            have_want = true;
        }
        {
            HANDLE check = CreateFileW(out, FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                       NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
            denied = check == INVALID_HANDLE_VALUE && GetLastError() == ERROR_ACCESS_DENIED;
            if (check != INVALID_HANDLE_VALUE) {
                FilesWinId_ got;
                DWORD id_err = 0u;
                const bool have_got = files_win_id_get_(check, want.has_id128 ? 1 : 2, &got, &id_err);
                (void)CloseHandle(check);
                if (!have_got) {
                    if (!files_final_retryable_err_(id_err)) {
                        if (out_win_err != NULL) *out_win_err = id_err;
                        return LNV_ERR_IO;
                    }
                } else if (files_win_id_same_(&want, &got)) {
                    if (out_len != NULL) *out_len = (uint32_t)n;
                    return LNV_OK;
                }
            } else {
                DWORD open_err = GetLastError();
                if (!files_final_retryable_err_(open_err)) {
                    if (out_win_err != NULL) *out_win_err = open_err;
                    return LNV_ERR_IO;
                }
            }
        }
    }
    /* Nobody renames it: this user may use the file, but not find it. The caller has other ways. */
    if (denied) {
        if (out_win_err != NULL) *out_win_err = ERROR_ACCESS_DENIED;
        return LNV_ERR_IO;
    }
    return LNV_ERR_BUSY;
}

LnvResult lnv_os_resolve_(const char *path, LnvOsPathFn_ to_os, char *out, bool *out_is_link)
{
    wchar_t os[LNV_OS_PATH_CHARS_];
    const size_t size = strlen(path) + 1u;
    size_t len = 0u;
    FilesLinkKind_ kind = FILES_NO_LINK_;
    DWORD error;
    HANDLE h;
    LnvResult r = size > LNV_FS_MAX_PATH_BYTES + 1u ? LNV_ERR_LIMIT_EXCEEDED : to_os(path, os);
    *out_is_link = false;
    if (r != LNV_OK) return r;
    r = files_read_link_(os, out, &len, &kind);
    if (kind == FILES_NO_LINK_) {
        memcpy(out, path, size);
        return r;
    }
    *out_is_link = kind != FILES_OTHER_LINK_;
    /* If it leads to something, the system says where that is; not on a volume whose driver cannot (some RAM disks). */
    h = CreateFileW(os, FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                    OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
    error = GetLastError();
    if (h != INVALID_HANDLE_VALUE) {
        uint32_t n = 0u, win_err = 0u;
        const LnvResult fr = lnv_os_final_path_(h, os, LNV_OS_PATH_CHARS_, FILE_NAME_NORMALIZED | VOLUME_NAME_DOS, &n, &win_err);
        (void)CloseHandle(h);
        if (fr == LNV_OK) return files_from_system_(os, n, out, &len);
        if (fr == LNV_ERR_LIMIT_EXCEEDED || fr == LNV_ERR_BUSY) return fr;
        error = win_err;
    }
    if (r == LNV_OK && kind == FILES_OTHER_LINK_) r = lnv_os_result_(error);
    if (r == LNV_OK) r = to_os(path, os);
    if (r == LNV_OK) r = files_from_system_(os, wcslen(os), out, &len);
    return r == LNV_OK ? files_follow_(out, os) : r;
}

#else

LnvResult lnv_os_resolve_(const char *path, LnvOsPathFn_ to_os, char *out, bool *out_is_link)
{
    char target[LNV_FS_MAX_PATH_BYTES + 1u];
    size_t len = strlen(path);
    uint32_t i;
    LNV_UNUSED(to_os);
    *out_is_link = false;
    if (len > LNV_FS_MAX_PATH_BYTES) return LNV_ERR_LIMIT_EXCEEDED;
    memcpy(out, path, len + 1u);
    for (i = 0u; i <= FILES_LINKS_MAX_; ++i) {
        struct stat st;
        ssize_t n;
        if (lstat(out, &st) != 0) return errno == ENOENT ? LNV_OK : lnv_os_result_((uint32_t)errno);
        if (!S_ISLNK(st.st_mode)) return LNV_OK;
        *out_is_link = true;
        n = readlink(out, target, sizeof(target));
        if (n < 0) return lnv_os_result_((uint32_t)errno);
        if ((size_t)n == sizeof(target)) return LNV_ERR_LIMIT_EXCEEDED;
        /* Relative to the folder of the link. The system looks after "..". */
        len = target[0] == '/' ? 0u : strlen(out);
        while (len > 0u && out[len - 1u] != '/') --len;
        if (len + (size_t)n > LNV_FS_MAX_PATH_BYTES) return LNV_ERR_LIMIT_EXCEEDED;
        memcpy(out + len, target, (size_t)n);
        out[len + (size_t)n] = '\0';
    }
    return LNV_ERR_NOT_FOUND;       /* in a circle */
}

#endif

/* ==== Saving ========================================================================= */

static size_t files_number_(LnvOsChar_ *out, uint64_t v)
{
    LnvOsChar_ digits[20];
    size_t n = 0u, i;
    do {
        digits[n++] = (LnvOsChar_)('0' + (int)(v % 10u));
        v /= 10u;
    } while (v != 0u);
    for (i = 0u; i < n; ++i) out[i] = digits[n - 1u - i];
    return n;
}

/* Would the text be cut in the middle of a character here? */
static bool files_is_inside_(LnvOsChar_ c)
{
#if defined(LNV_PLATFORM_WINDOWS)
    return c >= 0xDC00 && c <= 0xDFFF;
#else
    return ((unsigned char)c & 0xC0u) == 0x80u;
#endif
}

void lnv_os_temp_name_(LnvOsChar_ *out, const LnvOsChar_ *target)
{
    static const char mark[] = ".tmp.";
#if defined(LNV_PLATFORM_WINDOWS)
    const uint64_t process = GetCurrentProcessId();
#else
    const uint64_t process = (uint64_t)getpid();
#endif
    size_t n = 0u, name = 0u, i;
    for (i = 0u; target[i] != 0; ++i) {
        out[i] = target[i];
        if (files_is_sep_(target[i])) name = i + 1u;
    }
    n = i;
    if (n - name > FILES_NAME_UNITS_ - FILES_TEMP_UNITS_) {
        n = name + FILES_NAME_UNITS_ - FILES_TEMP_UNITS_;
        while (n > name && files_is_inside_(target[n])) --n;
    }
    for (i = 0u; i < sizeof(mark) - 1u; ++i) out[n++] = (LnvOsChar_)mark[i];
    n += files_number_(out + n, process);
    out[n++] = '.';
    n += files_number_(out + n, lnv_atomic_fetch_add_u64(&g_files_saves_, 1u, LNV_ORDER_RELAXED) + 1u);
    out[n] = 0;
}

#if defined(LNV_PLATFORM_WINDOWS)

static void files_discard_(HANDLE h)
{
    FILE_BASIC_INFO basic;
    FILE_DISPOSITION_INFO d;
    memset(&basic, 0, sizeof(basic));
    basic.FileAttributes = FILE_ATTRIBUTE_NORMAL;
    d.DeleteFile = TRUE;
    (void)SetFileInformationByHandle(h, FileBasicInfo, &basic, (DWORD)sizeof(basic));       /* a copy can be read-only */
    (void)SetFileInformationByHandle(h, FileDispositionInfo, &d, (DWORD)sizeof(d));
    (void)CloseHandle(h);
}

/* Directory symlinks and junctions also carry FILE_ATTRIBUTE_DIRECTORY; distinguish them from real folders. */
static bool files_is_real_folder_(const wchar_t *target, DWORD attributes)
{
    HANDLE h;
    FILE_ATTRIBUTE_TAG_INFO tag;
    bool link = false;
    if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_DIRECTORY) == 0u) return false;
    if ((attributes & FILE_ATTRIBUTE_REPARSE_POINT) == 0u) return true;
    h = CreateFileW(target, FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING,
                    FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        const DWORD err = GetLastError();
        return err != ERROR_FILE_NOT_FOUND && err != ERROR_PATH_NOT_FOUND;
    }
    tag.ReparseTag = 0u;
    if (GetFileInformationByHandleEx(h, FileAttributeTagInfo, &tag, (DWORD)sizeof(tag))) {
        link = (tag.FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0u && IsReparseTagNameSurrogate(tag.ReparseTag);
    }
    (void)CloseHandle(h);
    return !link;
}

LnvResult lnv_file_save_open_(LnvFileSave_ *save, const wchar_t *target, unsigned mode)
{
    const wchar_t *name = wcsrchr(target, L'\\');
    const DWORD old = GetFileAttributesW(target);
    const DWORD attributes = old != INVALID_FILE_ATTRIBUTES && (old & FILE_ATTRIBUTE_HIDDEN) != 0u ? FILE_ATTRIBUTE_HIDDEN : FILE_ATTRIBUTE_NORMAL;
    DWORD error = 0u;
    HANDLE h = INVALID_HANDLE_VALUE;
    uint32_t i;
    LNV_UNUSED(mode);
    /* A stream of a file ("name:stream"). A new one next to it would make the file, and could not get this name. */
    if (name != NULL && wcschr(name, L':') != NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (files_is_real_folder_(target, old)) return LNV_ERR_ALREADY_EXISTS;
    save->flush = true;
    save->error = 0u;
    for (i = 0u; i < FILES_TRIES_ && h == INVALID_HANDLE_VALUE; ++i) {
        lnv_os_temp_name_(save->temp, target);
        /* DELETE: to rename or delete it as long as it is open, so nobody gets in between. WRITE_THROUGH: the new name is on
         * the disk, too, when that is done, and there is no need to keep the file open, and others out, any longer.
         * READ: writing to a network share sometimes fails without it, says the documentation of CreateFileW. */
        h = CreateFileW(save->temp, GENERIC_READ | GENERIC_WRITE | DELETE, FILE_SHARE_READ | FILE_SHARE_DELETE, NULL, CREATE_NEW,
                        attributes | FILE_FLAG_WRITE_THROUGH, NULL);
        error = GetLastError();
        if (h == INVALID_HANDLE_VALUE && error != ERROR_FILE_EXISTS && error != ERROR_ALREADY_EXISTS) return lnv_os_result_(error);
    }
    save->file = h;
    return h != INVALID_HANDLE_VALUE ? LNV_OK : LNV_ERR_IO;
}

void lnv_file_save_write_(LnvFileSave_ *save, const void *data, size_t size)
{
    const unsigned char *at = (const unsigned char *)data;
    while (save->error == 0u && size > 0u) {
        DWORD done = 0u;
        if (!WriteFile(save->file, at, size > FILES_CHUNK_ ? FILES_CHUNK_ : (DWORD)size, &done, NULL)) save->error = GetLastError();
        else if (done == 0u) save->error = ERROR_DISK_FULL;
        at += done;
        size -= done;
    }
}

LnvResult lnv_file_save_written_(LnvFileSave_ *save)
{
    if (save->error == 0u && !FlushFileBuffers(save->file)) save->error = GetLastError();
    if (save->error == 0u) return LNV_OK;
    files_discard_(save->file);
    return lnv_os_result_(save->error);
}

LnvResult lnv_file_save_end_(LnvFileSave_ *save, const wchar_t *target, bool replace)
{
    DWORD error = ERROR_REQUEST_ABORTED, there;
    uint32_t i;
    for (i = 0u; target != NULL; ++i) {
        error = lnv_os_rename_open_(save->file, target, replace);
        if (!replace || i == 15u || (error != ERROR_SHARING_VIOLATION && error != ERROR_ACCESS_DENIED)) break;
        /* Another program has it open and does not let it be deleted. Most are done soon. */
        there = GetFileAttributesW(target);
        if (files_is_real_folder_(target, there)) error = ERROR_ALREADY_EXISTS;
        if (error == ERROR_ALREADY_EXISTS || there == INVALID_FILE_ATTRIBUTES || (there & FILE_ATTRIBUTE_READONLY) != 0u) break;
        Sleep(5u);
    }
    if (error != 0u) {
        files_discard_(save->file);
        return lnv_os_result_(error);
    }
    (void)CloseHandle(save->file);
    return LNV_OK;
}

#else

mode_t lnv_os_least_mode_(mode_t mode, unsigned may)
{
    const unsigned all = ((unsigned)mode >> 3) & (unsigned)mode & may & 07u;
    return (mode_t)(((unsigned)mode & 0700u) | (all << 3) | all);
}

#if defined(__linux__)

mode_t lnv_os_list_mode_(const unsigned char *list, ssize_t size, int error, mode_t mode)
{
    ssize_t i;
    if (size < 0) return error == ENODATA || error == ENOTSUP || error == ENOSYS ? mode : mode & 0700u;
    /* linux/posix_acl_xattr.h: 4 bytes of version, then 2 of kind (1: the owner), 2 of permissions (the first has them), 4 of user or group. */
    for (i = 4; i + 8 <= size; i += 8) {
        if (list[i] != 1u) mode = lnv_os_least_mode_(mode, list[i + 2]);
    }
    return mode;
}

/*
 * The new file gets the access list of the old one, instead of what the folder gives to new files. false: there is no list, or it
 * could not be done, and `*mode` has less if necessary, so that nobody may do more than before.
 */
static bool files_keep_list_(int fd, const char *path, bool same_group, mode_t *mode)
{
    unsigned char list[LNV_OS_LIST_BYTES_];
    const ssize_t n = lgetxattr(path, LNV_OS_LIST_, list, sizeof(list));
    const int error = n < 0 ? errno : 0;
    if (error == ENOTSUP || error == ENOSYS) return false;      /* so the folder has given none either */
    if (n > 0 && same_group && fsetxattr(fd, LNV_OS_LIST_, list, (size_t)n, 0) == 0) return true;
    *mode = lnv_os_list_mode_(list, n, error, *mode);
    /* Of a list that stays, the permissions of the group are the most again. */
    if (fremovexattr(fd, LNV_OS_LIST_) != 0 && errno != ENODATA) *mode &= 0707u;
    return false;
}

#endif

/* The new file gets the owner, the group and the permissions of the old one, as far as this user may do that. Nobody may do more
 * than before, except the owner, and the old one, who could change the permissions at any time: not even for a moment, there is
 * nothing in the file yet. */
static void files_keep_mode_(int fd, const char *path, const struct stat *old)
{
    mode_t mode = old->st_mode & 0777u;
    struct stat now;
    bool same_group = fstat(fd, &now) == 0;
    if (same_group && (now.st_uid != old->st_uid || now.st_gid != old->st_gid)) {
        same_group = fchown(fd, old->st_uid, old->st_gid) == 0 || now.st_gid == old->st_gid || fchown(fd, (uid_t)-1, old->st_gid) == 0;
    }
    /* In another group, the members of the old one are everybody. */
    if (!same_group) mode = lnv_os_least_mode_(mode, 07u);
#if defined(__linux__)
    if (files_keep_list_(fd, path, same_group, &mode)) return;
#else
    LNV_UNUSED(path);
#endif
    (void)fchmod(fd, mode);
}

int lnv_os_temp_open_(char *temp, const char *target, mode_t mode)
{
    uint32_t i;
    for (i = 0u; i < FILES_TRIES_; ++i) {
        int fd;
        lnv_os_temp_name_(temp, target);
        fd = open(temp, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, mode);
        if (fd >= 0 || (errno != EEXIST && errno != EINTR)) return fd;
    }
    errno = EIO;
    return -1;
}

int lnv_os_flush_(int fd)
{
#if defined(LNV_PLATFORM_APPLE)
    if (fcntl(fd, F_FULLFSYNC) == 0) return 0;      /* fsync leaves the data in the memory of the disk */
#endif
    return fsync(fd);
}

/* Makes the new name in the folder of `path` last. Changes `path`. */
static void files_flush_folder_(char *path)
{
    char *name = strrchr(path, '/');
    int fd;
    if (name == path) ++name;
    if (name != NULL) *name = '\0';
    fd = open(name != NULL ? path : ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0) return;
    (void)lnv_os_flush_(fd);
    (void)close(fd);
}

LnvResult lnv_file_save_open_(LnvFileSave_ *save, const char *target, unsigned mode)
{
    struct stat st;
    bool old = lstat(target, &st) == 0;
    if (!old && errno != ENOENT) return lnv_os_result_((uint32_t)errno);        /* it may be a private file: do not guess */
    if (old && !S_ISREG(st.st_mode) && !S_ISLNK(st.st_mode)) return LNV_ERR_ALREADY_EXISTS;     /* a device, a pipe, a folder */
    old = old && S_ISREG(st.st_mode);
    save->flush = true;
    save->error = 0u;
    save->file = lnv_os_temp_open_(save->temp, target, old ? 0600 : (mode_t)mode);
    if (save->file < 0) return lnv_os_result_((uint32_t)errno);
    if (old) files_keep_mode_(save->file, target, &st);
    return LNV_OK;
}

void lnv_file_save_write_(LnvFileSave_ *save, const void *data, size_t size)
{
    const unsigned char *at = (const unsigned char *)data;
    while (save->error == 0u && size > 0u) {
        const ssize_t done = write(save->file, at, size > FILES_CHUNK_ ? FILES_CHUNK_ : size);
        if (done < 0 && errno != EINTR) save->error = (uint32_t)errno;
        else if (done == 0) save->error = ENOSPC;
        if (done > 0) {
            at += done;
            size -= (size_t)done;
        }
    }
}

LnvResult lnv_file_save_written_(LnvFileSave_ *save)
{
    if (save->error == 0u && lnv_os_flush_(save->file) != 0) save->error = (uint32_t)errno;
    if (close(save->file) != 0 && save->error == 0u && errno != EINTR) save->error = (uint32_t)errno;
    if (save->error == 0u) return LNV_OK;
    (void)unlink(save->temp);
    return lnv_os_result_(save->error);
}

LnvResult lnv_file_save_end_(LnvFileSave_ *save, const char *target, bool replace)
{
    int error = ECANCELED;
    if (target != NULL) error = !replace ? lnv_os_rename_new_(save->temp, target) : rename(save->temp, target) == 0 ? 0 : errno;
    if (error == 0) {
        if (save->flush) files_flush_folder_(save->temp);
        return LNV_OK;
    }
    (void)unlink(save->temp);
    return error == EISDIR ? LNV_ERR_ALREADY_EXISTS : lnv_os_result_((uint32_t)error);
}

#endif

LnvResult lnv_file_save_begin_(LnvFileSave_ *save, const LnvOsChar_ *target, const void *data, size_t size, unsigned mode)
{
    const LnvResult r = lnv_file_save_open_(save, target, mode);
    if (r != LNV_OK) return r;
    lnv_file_save_write_(save, data, size);
    return lnv_file_save_written_(save);
}

LnvResult lnv_fs_write_all(const char *path, const void *data, size_t size, LnvFsFlags flags)
{
    LnvOsChar_ os[LNV_OS_PATH_CHARS_];
    LnvFileSave_ save;
    LnvFileInfo there = lnv_file_info_default();
    LnvResult r;
    LNV_VERIFY_ARG(path != NULL && (data != NULL || size == 0u));
    LNV_VERIFY_ARG((flags & ~(LNV_FS_REPLACE | LNV_FS_FOLLOW_LINKS | LNV_FS_PRIVATE)) == 0u);
    r = lnv_os_new_path_(path, os);
    if (r == LNV_OK) r = lnv_fs_stat(path, 0u, &there);
    if (r == LNV_OK && there.type == LNV_FILE_TYPE_LINK && (flags & LNV_FS_FOLLOW_LINKS) != 0u) {
        char real[LNV_FS_MAX_PATH_BYTES + 1u];
        bool is_link;
#if defined(LNV_PLATFORM_WINDOWS)
        r = lnv_os_resolve_(path, lnv_os_path_, real, &is_link);
#else
        r = lnv_os_resolve_(os, lnv_os_path_, real, &is_link);          /* without '/' at the end */
#endif
        if (r == LNV_OK) r = lnv_os_new_path_(real, os);
        if (r != LNV_OK) return r;
        r = lnv_fs_stat(real, 0u, &there);
        if (r == LNV_OK && there.type == LNV_FILE_TYPE_LINK) return LNV_ERR_ALREADY_EXISTS;        /* a junction, or a link that only another program can follow */
    }
    if (r != LNV_OK && r != LNV_ERR_NOT_FOUND) return r;
    /* To say so before anything is written. If it changes meanwhile, the last step says it. */
    if (r == LNV_OK && ((flags & LNV_FS_REPLACE) == 0u || there.type == LNV_FILE_TYPE_FOLDER || there.type == LNV_FILE_TYPE_OTHER)) {
        return LNV_ERR_ALREADY_EXISTS;
    }
    r = lnv_file_save_begin_(&save, os, data, size, (flags & LNV_FS_PRIVATE) != 0u ? 0600u : 0666u);
    return r == LNV_OK ? lnv_file_save_end_(&save, os, (flags & LNV_FS_REPLACE) != 0u) : r;
}
