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
#if !defined(_WIN32)
#  include <dirent.h>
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

static HANDLE faulty_CreateFileW_(const wchar_t *path, DWORD access, DWORD share, SECURITY_ATTRIBUTES *security, DWORD how, DWORD flags, HANDLE like)
{
    HANDLE h;
    if (faulty_fails_("CreateFileW")) return INVALID_HANDLE_VALUE;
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

#define CreateFileW faulty_CreateFileW_
#define CloseHandle faulty_CloseHandle_
#define GetFileInformationByHandle faulty_GetFileInformationByHandle_
#define GetFileInformationByHandleEx faulty_GetFileInformationByHandleEx_
#define FindFirstFileExW faulty_FindFirstFileExW_
#define FindClose faulty_FindClose_

#else

static int faulty_open_(const char *path, int flags)
{
    int fd;
    if (faulty_fails_("open")) return -1;
    fd = open(path, flags);
    if (fd >= 0) ++files_faults.open;
    if ((flags & O_CLOEXEC) == 0) files_faults.inherited = true;
    return fd;
}

static int faulty_close_(int fd)
{
    --files_faults.open;
    return close(fd);
}

static int faulty_stat_(const char *path, struct stat *st) { return faulty_fails_("stat") ? -1 : stat(path, st); }
static int faulty_lstat_(const char *path, struct stat *st) { return faulty_fails_("lstat") ? -1 : lstat(path, st); }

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

#define open(path, flags) faulty_open_(path, flags)
#define close(fd) faulty_close_(fd)
#define stat(path, st) faulty_stat_(path, st)
#define lstat(path, st) faulty_lstat_(path, st)
#define fstatat(dir, path, st, flags) faulty_fstatat_(dir, path, st, flags)
#define fdopendir(fd) faulty_fdopendir_(fd)
#define readdir(stream) faulty_readdir_(stream)
#define closedir(stream) faulty_closedir_(stream)

#endif

#include "../../src/core/files.c"
