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

/* `target`, relative to the folder of `path`, in the place of `path`. */
static LnvResult files_join_(char *path, const char *target, size_t len)
{
    size_t n = strlen(path);
    while (n > 0u && !files_is_sep_((LnvOsChar_)(unsigned char)path[n - 1u])) --n;       /* with the separator */
    if (n + len > LNV_FS_MAX_PATH_BYTES) return LNV_ERR_LIMIT_EXCEEDED;
    memcpy(path + n, target, len);
    path[n + len] = '\0';
    return LNV_OK;
}

#if defined(LNV_PLATFORM_WINDOWS)

/* UTF-8 of a path from the system. "\\?\C:\a" and "\??\C:\a" lose what is in front of the drive, "\\?\UNC\server\a" is
 * "\\server\a"; everything else, as "\??\Volume{...}\a", stays a path that begins with "\\?\". */
static LnvResult files_from_system_(const wchar_t *w, size_t n, char *out, size_t *out_len)
{
    size_t front = 0u;
    if (n >= 4u && w[0] == L'\\' && (w[1] == L'\\' || w[1] == L'?') && w[2] == L'?' && w[3] == L'\\') {
        w += 4;
        n -= 4u;
        if (n >= 4u && memcmp(w, L"UNC\\", 4u * sizeof(wchar_t)) == 0) {
            w += 3;
            n -= 3u;
            front = 1u;
        } else if (n < 2u || w[1] != L':') {
            front = 4u;
        }
        memcpy(out, front == 1u ? "\\" : "\\\\?\\", front);
    }
    if (lnv_utf16_to_utf8((const uint16_t *)w, n, out + front, LNV_FS_MAX_PATH_BYTES - front, out_len) != LNV_OK) return LNV_ERR_LIMIT_EXCEEDED;
    *out_len += front;
    out[*out_len] = '\0';
    return LNV_OK;
}

/* REPARSE_DATA_BUFFER of a symbolic link (MS-FSCC 2.1.2.4), which the headers for programs do not have. */
typedef struct FilesSymlink_ {
    ULONG tag;
    USHORT data_bytes, reserved, target_offset, target_bytes, shown_offset, shown_bytes;
    ULONG flags;        /* 1: relative */
    WCHAR text[1];
} FilesSymlink_;

/* Puts the target of the link `os` in the place of `path`; the text in `os` is lost. *out_is_link: it is a symbolic link. */
static LnvResult files_link_target_(wchar_t *os, char *path, bool *out_is_link)
{
    union { FilesSymlink_ link; unsigned char bytes[MAXIMUM_REPARSE_DATA_BUFFER_SIZE]; } u;
    char target[LNV_FS_MAX_PATH_BYTES + 1u];
    size_t len = 0u;
    DWORD got = 0u, error = 0u, n = 1u;
    LnvResult r;
    HANDLE h = CreateFileW(os, 0u, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING,
                           FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, NULL);
    if (h == INVALID_HANDLE_VALUE) return lnv_os_result_(GetLastError());
    if (!DeviceIoControl(h, FSCTL_GET_REPARSE_POINT, NULL, 0u, &u, (DWORD)sizeof(u), &got, NULL)) error = GetLastError();
    *out_is_link = error == 0u && got >= sizeof(FilesSymlink_) && u.link.tag == IO_REPARSE_TAG_SYMLINK &&
                   offsetof(FilesSymlink_, text) + u.link.target_offset + (size_t)u.link.target_bytes <= got;
    /* ".." in a target goes up from where the link really is, not from the folder it was reached through. */
    if (*out_is_link && (u.link.flags & 1u) != 0u) {
        n = GetFinalPathNameByHandleW(h, os, LNV_OS_PATH_CHARS_, FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
        if (n == 0u) error = GetLastError();
    }
    (void)CloseHandle(h);
    if (error != 0u) return lnv_os_result_(error);
    if (!*out_is_link) return LNV_OK;
    if ((u.link.flags & 1u) != 0u) {
        if (n >= LNV_OS_PATH_CHARS_) return LNV_ERR_LIMIT_EXCEEDED;
        r = files_from_system_(os, n, path, &len);
        if (r != LNV_OK) return r;
    }
    r = files_from_system_((const wchar_t *)(const void *)(u.bytes + offsetof(FilesSymlink_, text) + u.link.target_offset),
                           u.link.target_bytes / sizeof(wchar_t), target, &len);
    if (r != LNV_OK) return r;
    if ((u.link.flags & 1u) != 0u) return files_join_(path, target, len);
    memcpy(path, target, len + 1u);
    return LNV_OK;
}

/* One step on the way, in the place of `path`. *out_again: there can be more. */
static LnvResult files_resolve_step_(char *path, LnvOsPathFn_ to_os, bool *out_is_link, bool *out_again)
{
    wchar_t os[LNV_OS_PATH_CHARS_];
    DWORD attributes, n, error;
    HANDLE h;
    LnvResult r = to_os(path, os);
    if (r != LNV_OK) return r;
    attributes = GetFileAttributesW(os);
    if (attributes == INVALID_FILE_ATTRIBUTES) {
        r = lnv_os_result_(GetLastError());         /* not found is fine; after anything else it may be a link */
        return r == LNV_ERR_NOT_FOUND ? LNV_OK : r;
    }
    if ((attributes & FILE_ATTRIBUTE_REPARSE_POINT) == 0u) return LNV_OK;
    h = CreateFileW(os, 0u, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
    error = GetLastError();
    r = files_link_target_(os, path, out_is_link);
    if (h != INVALID_HANDLE_VALUE) {
        /* All the way at once; one by one on a volume whose driver cannot say (some RAM disks). */
        size_t len;
        n = GetFinalPathNameByHandleW(h, os, LNV_OS_PATH_CHARS_, FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
        error = GetLastError();
        (void)CloseHandle(h);
        if (n != 0u) return n < LNV_OS_PATH_CHARS_ ? files_from_system_(os, n, path, &len) : LNV_ERR_LIMIT_EXCEEDED;
    }
    /* Or it leads nowhere, or to a link that does. */
    *out_again = r == LNV_OK && *out_is_link;
    return r == LNV_OK && !*out_is_link ? lnv_os_result_(error) : r;
}

#else

static LnvResult files_resolve_step_(char *path, LnvOsPathFn_ to_os, bool *out_is_link, bool *out_again)
{
    char target[LNV_FS_MAX_PATH_BYTES + 1u];
    struct stat st;
    ssize_t n;
    LNV_UNUSED(to_os);
    if (lstat(path, &st) != 0) return errno == ENOENT ? LNV_OK : lnv_os_result_((uint32_t)errno);
    if (!S_ISLNK(st.st_mode)) return LNV_OK;
    *out_is_link = *out_again = true;
    n = readlink(path, target, sizeof(target));
    if (n < 0) return lnv_os_result_((uint32_t)errno);
    if ((size_t)n == sizeof(target)) return LNV_ERR_LIMIT_EXCEEDED;
    if (target[0] == '/') path[0] = '\0';
    return files_join_(path, target, (size_t)n);
}

#endif

LnvResult lnv_os_resolve_(const char *path, LnvOsPathFn_ to_os, char *out, bool *out_is_link)
{
    const size_t len = strlen(path);
    uint32_t i;
    *out_is_link = false;
    if (len > LNV_FS_MAX_PATH_BYTES) return LNV_ERR_LIMIT_EXCEEDED;
    memcpy(out, path, len + 1u);
    for (i = 0u; i <= FILES_LINKS_MAX_; ++i) {
        bool is_link = false, again = false;
        const LnvResult r = files_resolve_step_(out, to_os, &is_link, &again);
        if (i == 0u) *out_is_link = is_link;
        if (r != LNV_OK || !again) return r;
    }
    return LNV_ERR_NOT_FOUND;       /* in a circle */
}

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

/* "<target>.tmp.<process>.<number>"; the name is shortened if that would be too long for a name. */
static void files_temp_name_(LnvOsChar_ *out, const LnvOsChar_ *target, uint64_t process)
{
    static const char mark[] = ".tmp.";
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
    FILE_DISPOSITION_INFO d;
    d.DeleteFile = TRUE;
    (void)SetFileInformationByHandle(h, FileDispositionInfo, &d, (DWORD)sizeof(d));
    (void)CloseHandle(h);
}

LnvResult lnv_file_save_begin_(LnvFileSave_ *save, const wchar_t *target, const void *data, size_t size, unsigned mode)
{
    const unsigned char *at = (const unsigned char *)data;
    const DWORD old = GetFileAttributesW(target);
    const DWORD attributes = old != INVALID_FILE_ATTRIBUTES && (old & FILE_ATTRIBUTE_HIDDEN) != 0u ? FILE_ATTRIBUTE_HIDDEN : FILE_ATTRIBUTE_NORMAL;
    DWORD error = 0u;
    HANDLE h = INVALID_HANDLE_VALUE;
    uint32_t i;
    LNV_UNUSED(mode);
    for (i = 0u; i < FILES_TRIES_ && h == INVALID_HANDLE_VALUE; ++i) {
        files_temp_name_(save->temp, target, GetCurrentProcessId());
        /* DELETE: to rename or delete it as long as it is open, so nobody gets in between. WRITE_THROUGH: the new name is on
         * the disk, too, when that is done, and there is no need to keep the file open, and others out, any longer.
         * READ: writing to a network share sometimes fails without it, says the documentation of CreateFileW. */
        h = CreateFileW(save->temp, GENERIC_READ | GENERIC_WRITE | DELETE, FILE_SHARE_READ | FILE_SHARE_DELETE, NULL, CREATE_NEW,
                        attributes | FILE_FLAG_WRITE_THROUGH, NULL);
        error = GetLastError();
        if (h == INVALID_HANDLE_VALUE && error != ERROR_FILE_EXISTS && error != ERROR_ALREADY_EXISTS) return lnv_os_result_(error);
    }
    if (h == INVALID_HANDLE_VALUE) return LNV_ERR_IO;
    for (error = 0u; error == 0u && size > 0u;) {
        DWORD done = 0u;
        if (!WriteFile(h, at, size > FILES_CHUNK_ ? FILES_CHUNK_ : (DWORD)size, &done, NULL)) error = GetLastError();
        else if (done == 0u) error = ERROR_DISK_FULL;
        at += done;
        size -= done;
    }
    if (error == 0u && !FlushFileBuffers(h)) error = GetLastError();
    if (error != 0u) {
        files_discard_(h);
        return lnv_os_result_(error);
    }
    save->file = h;
    return LNV_OK;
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
        if (there != INVALID_FILE_ATTRIBUTES && (there & FILE_ATTRIBUTE_DIRECTORY) != 0u) error = ERROR_ALREADY_EXISTS;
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

/* The new file gets the owner, the group and the permissions of the old one, as far as this user may do that. */
static void files_keep_mode_(int fd, const struct stat *old)
{
    mode_t mode = old->st_mode & 0777;
    struct stat now;
    if (fstat(fd, &now) == 0 && (now.st_uid != old->st_uid || now.st_gid != old->st_gid) && fchown(fd, old->st_uid, old->st_gid) != 0 &&
        now.st_gid != old->st_gid && fchown(fd, (uid_t)-1, old->st_gid) != 0) {
        mode = (mode_t)((mode & 0707) | ((mode & 07) << 3));       /* another group: it may do what everybody may */
    }
    (void)fchmod(fd, mode);
}

static int files_flush_(int fd)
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
    (void)files_flush_(fd);
    (void)close(fd);
}

LnvResult lnv_file_save_begin_(LnvFileSave_ *save, const char *target, const void *data, size_t size, unsigned mode)
{
    const unsigned char *at = (const unsigned char *)data;
    struct stat st;
    bool old = lstat(target, &st) == 0;
    int fd = -1, error = 0;
    uint32_t i;
    if (!old && errno != ENOENT) return lnv_os_result_((uint32_t)errno);        /* it may be a private file: do not guess */
    old = old && S_ISREG(st.st_mode);
    for (i = 0u; i < FILES_TRIES_ && fd < 0; ++i) {
        files_temp_name_(save->temp, target, (uint64_t)getpid());
        fd = open(save->temp, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, old ? 0600 : (mode_t)mode);
        if (fd < 0 && errno != EEXIST && errno != EINTR) return lnv_os_result_((uint32_t)errno);
    }
    if (fd < 0) return LNV_ERR_IO;
    if (old) files_keep_mode_(fd, &st);
    while (error == 0 && size > 0u) {
        const ssize_t done = write(fd, at, size > FILES_CHUNK_ ? FILES_CHUNK_ : size);
        if (done < 0 && errno != EINTR) error = errno;
        else if (done == 0) error = ENOSPC;
        if (done > 0) {
            at += done;
            size -= (size_t)done;
        }
    }
    if (error == 0 && files_flush_(fd) != 0) error = errno;
    if (close(fd) != 0 && error == 0 && errno != EINTR) error = errno;
    if (error == 0) return LNV_OK;
    (void)unlink(save->temp);
    return lnv_os_result_((uint32_t)error);
}

LnvResult lnv_file_save_end_(LnvFileSave_ *save, const char *target, bool replace)
{
    int error = ECANCELED;
    if (target != NULL) error = !replace ? lnv_os_rename_new_(save->temp, target) : rename(save->temp, target) == 0 ? 0 : errno;
    if (error == 0) {
        files_flush_folder_(save->temp);
        return LNV_OK;
    }
    (void)unlink(save->temp);
    return error == EISDIR ? LNV_ERR_ALREADY_EXISTS : lnv_os_result_((uint32_t)error);
}

#endif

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
    }
    if (r != LNV_OK && r != LNV_ERR_NOT_FOUND) return r;
    /* To say so before anything is written. If it changes meanwhile, the last step says it. */
    if (r == LNV_OK && ((flags & LNV_FS_REPLACE) == 0u || there.type == LNV_FILE_TYPE_FOLDER || there.type == LNV_FILE_TYPE_OTHER)) {
        return LNV_ERR_ALREADY_EXISTS;
    }
    r = lnv_file_save_begin_(&save, os, data, size, (flags & LNV_FS_PRIVATE) != 0u ? 0600u : 0666u);
    return r == LNV_OK ? lnv_file_save_end_(&save, os, (flags & LNV_FS_REPLACE) != 0u) : r;
}
