/*
 * Lunivect - tests: the functions of files.h once more, with system calls that fail when they are told to.
 * SPDX-License-Identifier: MIT
 */
#if (defined(__linux__) || defined(__ANDROID__)) && !defined(_GNU_SOURCE)
#  define _GNU_SOURCE 1
#elif defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#  define _DARWIN_C_SOURCE 1
#endif
#define FILES_FAULTS_RENAME_
#include "files_faults.h"

#include "../../src/core/os.h"
#include "../../src/core/os_path.h"
#include "lunivect/core/text.h"

#include <string.h>
#if defined(_WIN32)
#  include <winioctl.h>
#else
#  include <dirent.h>
#  include <stdarg.h>
#  include <stdio.h>
#  if defined(__APPLE__)
#    include <sys/mount.h>
#    include <sys/param.h>
#  else
#    include <sys/statvfs.h>
#    include <sys/syscall.h>
#    include <sys/xattr.h>
#  endif
#endif

FilesFaults files_faults;

void files_faults_reset(int fail_at, uint32_t error)
{
    memset(&files_faults, 0, sizeof(files_faults));
    files_faults.fail_at = fail_at;
    files_faults.error = error;
}

static bool faulty_fails_(const char *name)
{
    uint32_t error;
    ++files_faults.calls;
    if (files_faults.before != NULL) files_faults.before(files_faults.calls, name);
    if (files_faults.calls != files_faults.fail_at && files_faults.calls != files_faults.then_fail_at) return false;
    error = files_faults.calls == files_faults.fail_at ? files_faults.error : files_faults.then_error;
    files_faults.failed = name;
#if defined(_WIN32)
    SetLastError(error);
#else
    errno = (int)error;
#endif
    return true;
}

#if defined(_WIN32)

static const wchar_t *faulty_place_(const wchar_t *path)
{
    return files_faults.at != NULL && wcscmp(path, files_faults.at) == 0 ? files_faults.really : path;
}

static HANDLE faulty_CreateFileW_(const wchar_t *path, DWORD access, DWORD share, SECURITY_ATTRIBUTES *security, DWORD how, DWORD flags, HANDLE like)
{
    HANDLE h;
    if (faulty_fails_("CreateFileW")) return INVALID_HANDLE_VALUE;
    if ((access & GENERIC_WRITE) != 0u && (flags & FILE_FLAG_WRITE_THROUGH) == 0u) files_faults.not_through = true;
    path = faulty_place_(path);
    h = CreateFileW(path, access, share, security, how, flags, like);
    if (h == INVALID_HANDLE_VALUE && GetLastError() == ERROR_CANT_ACCESS_FILE && files_faults.marks_work) {
        h = CreateFileW(path, access, share, security, how, flags | FILE_FLAG_OPEN_REPARSE_POINT, like);
    }
    if (h != INVALID_HANDLE_VALUE) {
        ++files_faults.open;
        if ((flags & FILE_FLAG_OPEN_REPARSE_POINT) == 0u) files_faults.through = h;
    }
    return h;
}

static BOOL faulty_CloseHandle_(HANDLE h)
{
    if (h == files_faults.through) files_faults.through = NULL;
    --files_faults.open;
    return CloseHandle(h);
}

static BOOL faulty_GetFileInformationByHandle_(HANDLE h, BY_HANDLE_FILE_INFORMATION *info)
{
    return !faulty_fails_("GetFileInformationByHandle") && GetFileInformationByHandle(h, info);
}

static BOOL faulty_GetFileInformationByHandleEx_(HANDLE h, FILE_INFO_BY_HANDLE_CLASS what, void *info, DWORD size)
{
    if (faulty_fails_(what == FileIdInfo ? "FileIdInfo" : what == FileIdExtdDirectoryInfo ? "FileIdExtdDirectoryInfo" : "GetFileInformationByHandleEx")) return FALSE;
    if (files_faults.no_ids && what == FileIdExtdDirectoryInfo) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    if (!GetFileInformationByHandleEx(h, what, info, size)) return FALSE;
    if (files_faults.id != NULL && what == FileIdInfo) memcpy(&((FILE_ID_INFO *)info)->FileId, files_faults.id, 16u);
    if (files_faults.id != NULL && what == FileIdExtdDirectoryInfo) {
        FILE_ID_EXTD_DIR_INFO *e = (FILE_ID_EXTD_DIR_INFO *)info;
        for (;;) {
            memcpy(&e->FileId, files_faults.id, 16u);
            if (e->NextEntryOffset == 0u) break;
            e = (FILE_ID_EXTD_DIR_INFO *)(void *)((unsigned char *)e + e->NextEntryOffset);
        }
    }
    return TRUE;
}

static HANDLE faulty_FindFirstFileExW_(const wchar_t *path, FINDEX_INFO_LEVELS level, void *data, FINDEX_SEARCH_OPS what, void *filter, DWORD flags)
{
    HANDLE h;
    if (faulty_fails_("FindFirstFileExW")) return INVALID_HANDLE_VALUE;
    h = FindFirstFileExW(path, level, data, what, filter, flags);
    if (h != INVALID_HANDLE_VALUE) ++files_faults.open;
    return h;
}

static BOOL faulty_FindClose_(HANDLE h)
{
    --files_faults.open;
    return FindClose(h);
}

static BOOL faulty_CreateDirectoryW_(const wchar_t *path, SECURITY_ATTRIBUTES *security)
{
    return !faulty_fails_("CreateDirectoryW") && CreateDirectoryW(path, security);
}

static BOOL faulty_MoveFileExW_(const wchar_t *from, const wchar_t *to, DWORD flags)
{
    if (files_faults.unflushed) files_faults.renamed_unflushed = true;
    return !faulty_fails_("MoveFileExW") && MoveFileExW(from, to, flags);
}

static BOOL faulty_SetFileInformationByHandle_(HANDLE h, FILE_INFO_BY_HANDLE_CLASS what, void *info, DWORD size)
{
    const bool renames = what == FileRenameInfoEx || what == FileRenameInfo;
    if (renames && files_faults.unflushed) files_faults.renamed_unflushed = true;
    if (faulty_fails_(renames ? "rename" : "delete")) return FALSE;
    if (files_faults.old_ways && (what == FileRenameInfoEx || what == FileDispositionInfoEx)) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    return SetFileInformationByHandle(h, what, info, size);
}

static DWORD faulty_GetFileAttributesW_(const wchar_t *path)
{
    return faulty_fails_("GetFileAttributesW") ? INVALID_FILE_ATTRIBUTES : GetFileAttributesW(faulty_place_(path));
}

static BOOL faulty_WriteFile_(HANDLE h, const void *data, DWORD size, DWORD *done, OVERLAPPED *later)
{
    files_faults.unflushed = true;
    if (size > files_faults.most_written) files_faults.most_written = size;
    if (files_faults.no_writes) size = 0u;
    return !faulty_fails_("WriteFile") && WriteFile(h, data, files_faults.short_writes && size > 3u ? 3u : size, done, later);
}

static BOOL faulty_FlushFileBuffers_(HANDLE h)
{
    LNV_UNUSED(h);
    if (faulty_fails_("FlushFileBuffers")) return FALSE;
    files_faults.unflushed = false;
    return TRUE;
}

static DWORD faulty_GetFinalPathNameByHandleW_(HANDLE h, wchar_t *out, DWORD cap, DWORD flags)
{
    if (faulty_fails_("GetFinalPathNameByHandleW")) return 0u;
    if (!files_faults.no_final_paths) return GetFinalPathNameByHandleW(h, out, cap, flags);
    out[0] = 0;
    SetLastError(ERROR_INVALID_FUNCTION);
    return 0u;
}

static BOOL faulty_DeviceIoControl_(HANDLE h, DWORD code, void *in, DWORD in_size, void *out, DWORD out_size, DWORD *got, OVERLAPPED *later)
{
    return !faulty_fails_("DeviceIoControl") && DeviceIoControl(h, code, in, in_size, out, out_size, got, later);
}

static BOOL faulty_GetDiskFreeSpaceExW_(const wchar_t *path, ULARGE_INTEGER *available, ULARGE_INTEGER *total, ULARGE_INTEGER *all)
{
    return !faulty_fails_("GetDiskFreeSpaceExW") && GetDiskFreeSpaceExW(path, available, total, all);
}

static void faulty_Sleep_(DWORD ms)
{
    LNV_UNUSED(ms);
    ++files_faults.slept;
}

#define CreateDirectoryW faulty_CreateDirectoryW_
#define MoveFileExW faulty_MoveFileExW_
#define SetFileInformationByHandle faulty_SetFileInformationByHandle_
#define GetFileAttributesW faulty_GetFileAttributesW_
#define WriteFile faulty_WriteFile_
#define FlushFileBuffers faulty_FlushFileBuffers_
#define GetFinalPathNameByHandleW faulty_GetFinalPathNameByHandleW_
#define DeviceIoControl faulty_DeviceIoControl_
#define GetDiskFreeSpaceExW faulty_GetDiskFreeSpaceExW_
#define Sleep faulty_Sleep_
#define CreateFileW faulty_CreateFileW_
#define CloseHandle faulty_CloseHandle_
#define GetFileInformationByHandle faulty_GetFileInformationByHandle_
#define GetFileInformationByHandleEx faulty_GetFileInformationByHandleEx_
#define FindFirstFileExW faulty_FindFirstFileExW_
#define FindClose faulty_FindClose_

#else

static int faulty_open_(const char *path, int flags, ...)
{
    int fd, mode = 0;
    if ((flags & O_CREAT) != 0) {
        va_list ap;
        va_start(ap, flags);
        mode = va_arg(ap, int);
        va_end(ap);
    }
    if (faulty_fails_((flags & O_CREAT) != 0 ? "create" : "open")) return -1;
    fd = open(path, flags, mode);
    if (fd >= 0) ++files_faults.open;
    if ((flags & O_CLOEXEC) == 0) files_faults.inherited = true;
    return fd;
}

/* The descriptor is gone in any case. */
static int faulty_close_(int fd)
{
    const bool fails = faulty_fails_("close");
    const int error = errno, r = close(fd);
    --files_faults.open;
    if (fails) errno = error;
    return fails ? -1 : r;
}

static int faulty_stat_(const char *path, struct stat *st) { return faulty_fails_("stat") ? -1 : stat(path, st); }
static int faulty_lstat_(const char *path, struct stat *st)
{
    if (faulty_fails_("lstat") || lstat(path, st) != 0) return -1;
    if (files_faults.one_link) st->st_nlink = 1;
    return 0;
}

static int faulty_fstatat_(int dir, const char *path, struct stat *st, int flags)
{
    return faulty_fails_("fstatat") ? -1 : fstatat(dir, path, st, flags);
}

static DIR *faulty_fdopendir_(int fd) { return faulty_fails_("fdopendir") ? NULL : fdopendir(fd); }

static struct dirent *faulty_readdir_(DIR *stream)
{
    struct dirent *e;
    if (faulty_fails_("readdir")) return NULL;
    e = readdir(stream);
    if (e != NULL && files_faults.no_types) e->d_type = DT_UNKNOWN;
    return e;
}

static int faulty_closedir_(DIR *stream)
{
    --files_faults.open;
    return closedir(stream);
}

static int faulty_fstat_(int fd, struct stat *st)
{
    if (faulty_fails_("fstat") || fstat(fd, st) != 0) return -1;
    if (files_faults.other_owner) {
        ++st->st_uid;
        ++st->st_gid;
    }
    if (files_faults.other_user) ++st->st_uid;
    return 0;
}
static int faulty_mkdir_(const char *path, mode_t mode) { return faulty_fails_("mkdir") ? -1 : mkdir(path, mode); }
static bool faulty_renames_(const char *name)
{
    if (files_faults.unflushed) files_faults.renamed_unflushed = true;
    files_faults.folder_unflushed = true;
    return faulty_fails_(name);
}
static int faulty_rename_(const char *from, const char *to) { return faulty_renames_("rename") ? -1 : rename(from, to); }
static int faulty_unlink_(const char *path) { return faulty_fails_("unlink") ? -1 : unlink(path); }
static int faulty_rmdir_(const char *path) { return faulty_fails_("rmdir") ? -1 : rmdir(path); }
static int faulty_fsync_(int fd)
{
    struct stat st;
    if (faulty_fails_("fsync")) return -1;
    if (fstat(fd, &st) == 0 && S_ISDIR(st.st_mode)) files_faults.folder_unflushed = false;
    else files_faults.unflushed = false;
    return 0;
}
static int faulty_fchmod_(int fd, mode_t mode) { return faulty_fails_("fchmod") ? -1 : fchmod(fd, mode); }
static int faulty_fchown_(int fd, uid_t user, gid_t group)
{
    files_faults.owner = (long)(int)user;
    files_faults.group = (long)(int)group;
    if (faulty_fails_("fchown")) return -1;
    if (files_faults.no_chown) {
        errno = EPERM;
        return -1;
    }
    return fchown(fd, user, group);
}

#  if defined(__linux__)
static ssize_t faulty_lgetxattr_(const char *path, const char *name, void *out, size_t cap)
{
    return faulty_fails_("lgetxattr") ? -1 : lgetxattr(path, name, out, cap);
}

static int faulty_fsetxattr_(int fd, const char *name, const void *value, size_t size, int flags)
{
    return faulty_fails_("fsetxattr") ? -1 : fsetxattr(fd, name, value, size, flags);
}

static int faulty_fremovexattr_(int fd, const char *name) { return faulty_fails_("fremovexattr") ? -1 : fremovexattr(fd, name); }
#    define lgetxattr(path, name, out, cap) faulty_lgetxattr_(path, name, out, cap)
#    define fsetxattr(fd, name, value, size, flags) faulty_fsetxattr_(fd, name, value, size, flags)
#    define fremovexattr(fd, name) faulty_fremovexattr_(fd, name)
#  endif

static ssize_t faulty_readlink_(const char *path, char *out, size_t cap) { return faulty_fails_("readlink") ? -1 : readlink(path, out, cap); }

static ssize_t faulty_write_(int fd, const void *data, size_t size)
{
    files_faults.unflushed = true;
    if (size > files_faults.most_written) files_faults.most_written = size;
    if (files_faults.no_writes) return 0;
    return faulty_fails_("write") ? -1 : write(fd, data, files_faults.short_writes && size > 3u ? 3u : size);
}

static int faulty_linkat_(int from_dir, const char *from, int to_dir, const char *to, int flags)
{
    if (faulty_renames_("linkat")) return -1;
    if (files_faults.no_links) {
        errno = EPERM;
        return -1;
    }
    return linkat(from_dir, from, to_dir, to, flags);
}

#  if defined(__APPLE__)
static int faulty_renamex_np_(const char *from, const char *to, unsigned flags)
{
    if (faulty_renames_("renamex_np")) return -1;
    if (files_faults.old_ways) {
        errno = ENOTSUP;
        return -1;
    }
    return renamex_np(from, to, flags);
}
static int faulty_statfs_(const char *path, struct statfs *st) { return faulty_fails_("statfs") ? -1 : statfs(path, st); }
#    define renamex_np(from, to, flags) faulty_renamex_np_(from, to, flags)
#    define statfs(path, st) faulty_statfs_(path, st)
#  else
static long faulty_renameat2_(long number, int from_dir, const char *from, int to_dir, const char *to, unsigned flags)
{
    if (faulty_renames_("renameat2")) return -1;
    if (files_faults.old_ways) {
        errno = EINVAL;
        return -1;
    }
    return syscall(number, from_dir, from, to_dir, to, flags);
}
static int faulty_statvfs_(const char *path, struct statvfs *st) { return faulty_fails_("statvfs") ? -1 : statvfs(path, st); }
#    define syscall(number, from_dir, from, to_dir, to, flags) faulty_renameat2_(number, from_dir, from, to_dir, to, flags)
#    define statvfs(path, st) faulty_statvfs_(path, st)
#  endif

#define fstat(fd, st) faulty_fstat_(fd, st)
#define mkdir(path, mode) faulty_mkdir_(path, mode)
#define rename(from, to) faulty_rename_(from, to)
#define unlink(path) faulty_unlink_(path)
#define rmdir(path) faulty_rmdir_(path)
#define fsync(fd) faulty_fsync_(fd)
#define fchmod(fd, mode) faulty_fchmod_(fd, mode)
#define fchown(fd, user, group) faulty_fchown_(fd, user, group)
#define readlink(path, out, cap) faulty_readlink_(path, out, cap)
#define write(fd, data, size) faulty_write_(fd, data, size)
#define linkat(from_dir, from, to_dir, to, flags) faulty_linkat_(from_dir, from, to_dir, to, flags)
#define open faulty_open_
#define close(fd) faulty_close_(fd)
#define stat(path, st) faulty_stat_(path, st)
#define lstat(path, st) faulty_lstat_(path, st)
#define fstatat(dir, path, st, flags) faulty_fstatat_(dir, path, st, flags)
#define fdopendir(fd) faulty_fdopendir_(fd)
#define readdir(stream) faulty_readdir_(stream)
#define closedir(stream) faulty_closedir_(stream)

#endif

#include "../../src/core/files.c"
#include "../../src/core/files_ops.c"
#include "../../src/core/files_save.c"
