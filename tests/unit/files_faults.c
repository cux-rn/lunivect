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
#include "files_fixture.h"

#include "../../src/core/os.h"
#include "../../src/core/os_path.h"
#include "lunivect/core/text.h"

#include <stdlib.h>
#include <string.h>
#if defined(_WIN32)
#  include <wchar.h>
#  include <winioctl.h>
#  include <winternl.h>
#else
#  include <dirent.h>
#  if defined(__linux__)
#    include <sys/socket.h>
#  endif
#  include <stdarg.h>
#  include <stdio.h>
#  include <sys/ioctl.h>
#  if defined(__APPLE__)
#    include <copyfile.h>
#    include <sys/clonefile.h>
#    include <sys/mount.h>
#    include <sys/param.h>
#  else
#    include <linux/fs.h>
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

/* ==== The guard ====================================================================== */

static void guard_say_(const char *text)
{
#if defined(_WIN32)
    DWORD done;
    (void)WriteFile(GetStdHandle(STD_ERROR_HANDLE), text, (DWORD)strlen(text), &done, NULL);
#else
    if (write(2, text, strlen(text)) < 0) return;
#endif
}

/* Ends the process without running anything of it. */
LNV_NORETURN static void guard_stop_(const char *call, const char *why)
{
    guard_say_("\nfiles_guard: stopped in front of ");
    guard_say_(call);
    guard_say_(": ");
    guard_say_(why);
    guard_say_("\n");
#if defined(_WIN32)
    (void)TerminateProcess(GetCurrentProcess(), FILES_GUARD_EXIT);
    for (;;) Sleep(1000u);
#else
    _exit(FILES_GUARD_EXIT);
#endif
}

#define GUARD_CHARS_ 33000u

LnvMutex *files_guard_lock;

static LnvOsChar_ guard_folders_[2][GUARD_CHARS_];
static int guard_count_;
static unsigned guard_changes_;     /* files_folder_changes when these were allowed */

/* Has a test begun or ended its folder since? */
static void guard_follow_(void)
{
    if (guard_changes_ != files_folder_changes) files_guard_only(files_folder_now[0] != '\0' ? files_folder_now : NULL);
}

static LnvOsChar_ *guard_room_(void)
{
    LnvOsChar_ *const room = (LnvOsChar_ *)malloc(GUARD_CHARS_ * sizeof(LnvOsChar_));
    if (room == NULL) guard_stop_("nothing", "no memory");
    return room;
}

static size_t guard_len_(const LnvOsChar_ *s)
{
    size_t n = 0u;
    while (s[n] != 0) ++n;
    return n;
}

/* Is place[0..n) inside a folder that is allowed? `itself`: or that folder. */
static void guard_check_(const LnvOsChar_ *place, size_t n, bool itself, const char *call)
{
    int i;
    guard_follow_();
    for (i = 0; i < guard_count_; ++i) {
        const size_t len = guard_len_(guard_folders_[i]);
        if (n < len || memcmp(place, guard_folders_[i], len * sizeof(*place)) != 0) continue;
        if (n == len ? itself : n > len + 1u && (place[len] == '/' || place[len] == '\\')) return;
    }
    if (guard_count_ > 0) {
        char text[2] = {0, 0};
        size_t k;
        guard_say_("\nfiles_guard: ");
        for (k = 0u; k < n; ++k) {
            text[0] = place[k] > 0 && place[k] < 127 ? (char)place[k] : '?';
            guard_say_(text);
        }
    }
    guard_stop_(call, guard_count_ == 0 ? "no folder is allowed" : "that is outside of the folder of the test");
}

/* "<place>/<name>": the name itself, not what it leads to. Changes `place`. */
static void guard_name_(LnvOsChar_ *place, size_t n, const LnvOsChar_ *name, bool itself, const char *call)
{
    const LnvOsChar_ sep = place[0];
    const size_t len = guard_len_(name);
    if (len == 0u || (name[0] == '.' && (len == 1u || (len == 2u && name[1] == '.'))) || n + 1u + len >= GUARD_CHARS_) guard_stop_(call, "no clear name");
    if (place[n - 1u] != sep) place[n++] = sep;
    memcpy(place + n, name, len * sizeof(*name));
    guard_check_(place, n + len, itself, call);
}

#if defined(_WIN32)

/* As the kernel names it, "\Device\HarddiskVolume3\a\b": the same for every way that leads there. 0 if it does not say. */
static size_t guard_place_(HANDLE h, wchar_t *place)
{
    DWORD n;
    if (files_guard_lock != NULL) lnv_mutex_lock(files_guard_lock);
    n = GetFinalPathNameByHandleW(h, place, GUARD_CHARS_, FILE_NAME_NORMALIZED | VOLUME_NAME_NT);
    if (files_guard_lock != NULL) lnv_mutex_unlock(files_guard_lock);
    return n < GUARD_CHARS_ ? n : 0u;
}

static HANDLE guard_look_(const wchar_t *path, DWORD flags)
{
    return CreateFileW(path, FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING,
                       FILE_FLAG_BACKUP_SEMANTICS | flags, NULL);
}

/* Deleted already, by somebody else: it has no place any more, nothing can be made in it, and to delete it again does nothing. */
static bool guard_is_gone_(HANDLE h)
{
    const DWORD old = GetLastError();
    FILE_STANDARD_INFO info;
    const bool gone = GetFileInformationByHandleEx(h, FileStandardInfo, &info, (DWORD)sizeof(info)) && info.DeletePending;
    SetLastError(old);
    return gone;
}

/* What is open. */
static void guard_handle_(HANDLE h, const char *call)
{
    const DWORD old = GetLastError();
    wchar_t *const place = guard_room_();
    const size_t n = guard_place_(h, place);
    if (n == 0u) guard_stop_(call, "nobody knows where that is");
    guard_check_(place, n, false, call);
    free(place);
    SetLastError(old);
}

/* `path` for a call that changes what has this name. `follows`: or what that leads to, if it is a link. `makes`: or makes it.
 * GetLastError() stays as it is. */
static void guard_path_(const wchar_t *path, bool follows, bool makes, bool itself, const char *call)
{
    const DWORD old = GetLastError();
    const wchar_t *const last = wcsrchr(path, L'\\');
    const size_t front = last != NULL ? (size_t)(last + 1 - path) : 0u;
    wchar_t *const place = guard_room_(), *const folder = guard_room_();
    HANDLE h;
    if (wcsncmp(path, L"\\\\?\\", 4u) != 0 || front <= 4u || front >= GUARD_CHARS_) guard_stop_(call, "no clear path");
    memcpy(folder, path, front * sizeof(wchar_t));
    folder[front] = 0;
    h = guard_look_(folder, 0u);
    if (h == INVALID_HANDLE_VALUE) {
        const DWORD error = GetLastError();
        if (error != ERROR_FILE_NOT_FOUND && error != ERROR_PATH_NOT_FOUND && error != ERROR_INVALID_NAME && error != ERROR_DIRECTORY &&
            error != ERROR_CANT_RESOLVE_FILENAME && error != ERROR_FILENAME_EXCED_RANGE) guard_stop_(call, "the folder cannot be opened");
    } else {        /* else the call finds nothing either */
        size_t n = guard_place_(h, place);
        (void)CloseHandle(h);
        if (n == 0u) guard_stop_(call, "nobody knows where that is");
        guard_name_(place, n, path + front, itself, call);
        if (follows) {
            h = guard_look_(path, 0u);
            if (h != INVALID_HANDLE_VALUE) {
                guard_handle_(h, call);
                (void)CloseHandle(h);
            } else if (makes) {
                const DWORD there = GetFileAttributesW(path);
                if (there != INVALID_FILE_ATTRIBUTES && (there & FILE_ATTRIBUTE_REPARSE_POINT) != 0u) guard_stop_(call, "a link that leads nowhere");
            }
        }
    }
    free(place);
    free(folder);
    SetLastError(old);
}

void files_guard_also(const char *folder)
{
    static wchar_t given[4096], path[4096 + 8];
    const wchar_t *full;
    wchar_t *place;
    size_t n;
    HANDLE h;
    guard_follow_();
    place = guard_folders_[guard_count_ < 2 ? guard_count_ : 0];
    if (guard_count_ >= 2) guard_stop_("files_guard_also", "too many folders");
    if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, folder, -1, given, 4096) == 0) given[0] = 0;
    memcpy(path, L"\\\\?\\UNC\\", 8u * sizeof(wchar_t));
    if (given[0] == L'/' && given[1] == L'/') {
        wchar_t *to = path + 8;
        for (full = given + 2; *full != 0; ++full) *to++ = *full == L'/' ? L'\\' : *full;
        *to = 0;
    } else if (GetFullPathNameW(given, 4096u, path + 4, NULL) >= 4096u) {       /* also of "." and "work" */
        path[4] = 0;
    }
    h = guard_look_(path, FILE_FLAG_OPEN_REPARSE_POINT);
    n = h != INVALID_HANDLE_VALUE ? guard_place_(h, place) : 0u;
    if (h != INVALID_HANDLE_VALUE) (void)CloseHandle(h);
    if (n == 0u) guard_stop_("files_guard_also", "no such folder");
    if (wcsstr(place, L"\\lnv_") == NULL) guard_stop_("files_guard_also", "not the folder of a test");
    ++guard_count_;
}

#else

/* 0 if nobody knows. */
static size_t guard_place_(int fd, char *place)
{
#  if defined(__APPLE__)
    char text[MAXPATHLEN];
    if (fcntl(fd, F_GETPATH, text) != 0) return 0u;
    memcpy(place, text, strlen(text) + 1u);
#  else
    char name[40];
    ssize_t n;
    (void)snprintf(name, sizeof(name), "/proc/self/fd/%d", fd);
    n = readlink(name, place, GUARD_CHARS_ - 1u);
    if (n <= 0) return 0u;
    place[n] = '\0';
#  endif
    return place[0] == '/' ? strlen(place) : 0u;
}

#  if defined(O_PATH)
#    define GUARD_LOOK_ (O_PATH | O_CLOEXEC)
#  else
#    define GUARD_LOOK_ (O_RDONLY | O_NONBLOCK | O_CLOEXEC)
#  endif

/* What is open. */
static void guard_handle_(int fd, const char *call)
{
    const int old = errno;
    char *const place = guard_room_();
    const size_t n = guard_place_(fd, place);
    if (n == 0u) guard_stop_(call, "nobody knows where that is");
    guard_check_(place, n, false, call);
    free(place);
    errno = old;
}

/* `path` in the folder `dir`, for a call that changes what has this name. `follows`: or what that leads to, if it is a link.
 * `makes`: or makes it. errno stays as it is. */
static void guard_path_(int dir, const char *path, bool follows, bool makes, bool itself, const char *call)
{
    const int old = errno;
    const char *const last = strrchr(path, '/');
    const size_t front = last != NULL ? (size_t)(last + 1 - path) : 0u;
    char *const place = guard_room_(), *const folder = guard_room_();
    int fd;
    if (front >= GUARD_CHARS_) guard_stop_(call, "no clear path");
    memcpy(folder, ".", 2u);
    if (front > 0u) {
        memcpy(folder, path, front);
        folder[front] = '\0';
    }
    fd = openat(dir, folder, GUARD_LOOK_ | O_DIRECTORY);
    if (fd < 0) {
        if (errno != ENOENT && errno != ENOTDIR && errno != ELOOP && errno != ENAMETOOLONG && errno != EACCES) guard_stop_(call, "the folder cannot be opened");
    } else {        /* else the call finds nothing either */
        const size_t n = guard_place_(fd, place);
        (void)close(fd);
        if (n == 0u) guard_stop_(call, "nobody knows where that is");
        guard_name_(place, n, path + front, itself, call);
        if (follows) {
            struct stat st;
            fd = openat(dir, path, GUARD_LOOK_);
            if (fd >= 0) {
                guard_handle_(fd, call);
                (void)close(fd);
            } else if (makes && fstatat(dir, path, &st, AT_SYMLINK_NOFOLLOW) == 0 && S_ISLNK(st.st_mode)) {
                guard_stop_(call, "a link that leads nowhere");
            }
        }
    }
    free(place);
    free(folder);
    errno = old;
}

void files_guard_also(const char *folder)
{
    char *place;
    size_t n;
    int fd;
    guard_follow_();
    place = guard_folders_[guard_count_ < 2 ? guard_count_ : 0];
    if (guard_count_ >= 2) guard_stop_("files_guard_also", "too many folders");
    fd = open(folder, GUARD_LOOK_ | O_DIRECTORY | O_NOFOLLOW);
    n = fd >= 0 ? guard_place_(fd, place) : 0u;
    if (fd >= 0) (void)close(fd);
    if (n == 0u) guard_stop_("files_guard_also", "no such folder");
    if (strstr(place, "/lnv_") == NULL) guard_stop_("files_guard_also", "not the folder of a test");
    ++guard_count_;
}

#endif

void files_guard_only(const char *folder)
{
    guard_changes_ = files_folder_changes;
    guard_count_ = 0;
    if (folder != NULL) files_guard_also(folder);
}

/* ==== Faults ========================================================================= */

static bool faulty_fails_(const char *name)
{
    uint32_t error;
    ++files_faults.calls;
    if (files_faults.before != NULL) files_faults.before(files_faults.calls, name);
    if (files_faults.fail_name != NULL && strcmp(name, files_faults.fail_name) == 0 && --files_faults.fail_nth <= 0 &&
        files_faults.fail_nth > (files_faults.fail_many > 1 ? -files_faults.fail_many : -1)) {
        error = files_faults.fail_error;
    } else if (files_faults.calls == files_faults.fail_at || files_faults.calls == files_faults.then_fail_at) {
        error = files_faults.calls == files_faults.fail_at ? files_faults.error : files_faults.then_error;
    } else {
        return false;
    }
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

/* Something was written to the stream of a file that is open, or that one was flushed. NULL: one that nobody has opened yet. */
static void faulty_written_(HANDLE h, bool written)
{
    uint64_t *const streams = files_faults.unflushed_streams;
    uint64_t which = 1u, empty = 0u;
    size_t i;
    if (h != NULL) {
        FILE_NAME_INFO *const name = (FILE_NAME_INFO *)(void *)guard_room_();        /* "\\folder\\file:stream" */
        if (!GetFileInformationByHandleEx(h, FileNameInfo, name, (DWORD)(GUARD_CHARS_ * sizeof(wchar_t)))) guard_stop_("FlushFileBuffers", "a file without a name");
        for (i = 0u, which = 14695981039346656037ull; i < name->FileNameLength / sizeof(wchar_t); ++i) which = (which ^ name->FileName[i]) * 1099511628211ull;
        free(name);
    }
    files_faults.unflushed = false;
    for (i = 0u; i < LNV_ARRAY_COUNT(files_faults.unflushed_streams); ++i) {
        if (streams[i] == which) streams[i] = 0u;
        if (streams[i] == 0u && empty == 0u) empty = i + 1u;
        if (streams[i] != 0u) files_faults.unflushed = true;
    }
    if (!written) return;
    if (empty == 0u) guard_stop_("WriteFile", "too many files at once");
    streams[empty - 1u] = which;
    files_faults.unflushed = true;
}

static HANDLE faulty_CreateFileW_(const wchar_t *path, DWORD access, DWORD share, SECURITY_ATTRIBUTES *security, DWORD how, DWORD flags, HANDLE like)
{
    const DWORD reads = GENERIC_READ | FILE_READ_DATA | FILE_READ_ATTRIBUTES | FILE_READ_EA | READ_CONTROL | SYNCHRONIZE;
    const bool changes = (access & ~reads) != 0u || how != OPEN_EXISTING || (flags & FILE_FLAG_DELETE_ON_CLOSE) != 0u;
    HANDLE h;
    path = faulty_place_(path);
    if (changes) guard_path_(path, (flags & FILE_FLAG_OPEN_REPARSE_POINT) == 0u && how != CREATE_NEW, how != OPEN_EXISTING, false, "CreateFileW");
    if (faulty_fails_("CreateFileW")) return INVALID_HANDLE_VALUE;
    if ((access & GENERIC_WRITE) != 0u && (flags & FILE_FLAG_WRITE_THROUGH) == 0u) files_faults.not_through = true;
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
    if (files_faults.name != NULL && (what == FileFullDirectoryRestartInfo || what == FileFullDirectoryInfo)) {
        FILE_FULL_DIR_INFO *e = (FILE_FULL_DIR_INFO *)info;
        const size_t bytes = wcslen(files_faults.name) * sizeof(wchar_t);
        while (e->FileNameLength < bytes && e->NextEntryOffset != 0u) e = (FILE_FULL_DIR_INFO *)(void *)((unsigned char *)e + e->NextEntryOffset);
        if (e->FileNameLength >= bytes) {
            memcpy(e->FileName, files_faults.name, bytes);
            e->FileNameLength = (DWORD)bytes;
        }
    }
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
    guard_path_(path, false, true, true, "CreateDirectoryW");
    return !faulty_fails_("CreateDirectoryW") && CreateDirectoryW(path, security);
}

static BOOL faulty_MoveFileExW_(const wchar_t *from, const wchar_t *to, DWORD flags)
{
    if (files_faults.unflushed) files_faults.renamed_unflushed = true;
    guard_path_(from, false, false, false, "MoveFileExW, from");
    guard_path_(to, false, true, false, "MoveFileExW, to");
    return !faulty_fails_("MoveFileExW") && MoveFileExW(from, to, flags);
}

static LPPROGRESS_ROUTINE faulty_progress_;

/* `to` is the stream that is copied just now. */
static DWORD CALLBACK faulty_on_the_way_(LARGE_INTEGER total, LARGE_INTEGER done, LARGE_INTEGER stream, LARGE_INTEGER stream_done, DWORD number, DWORD reason,
                                         HANDLE from, HANDLE to, void *user)
{
    faulty_written_(NULL, false);
    faulty_written_(to, true);
    return faulty_progress_ != NULL ? faulty_progress_(total, done, stream, stream_done, number, reason, from, to, user) : PROGRESS_CONTINUE;
}

/* Stops at once, and leaves what is there: the system deletes that only if it can. */
static DWORD CALLBACK faulty_halfway_(LARGE_INTEGER total, LARGE_INTEGER done, LARGE_INTEGER stream, LARGE_INTEGER stream_done, DWORD number, DWORD reason,
                                      HANDLE from, HANDLE to, void *user)
{
    (void)faulty_progress_(total, done, stream, stream_done, number, reason, from, to, user);
    return PROGRESS_STOP;
}

static BOOL faulty_CopyFileExW_(const wchar_t *from, const wchar_t *to, LPPROGRESS_ROUTINE progress, void *user, BOOL *cancel, DWORD flags)
{
    guard_path_(to, true, true, false, "CopyFileExW");
    if ((flags & ~(DWORD)COPY_FILE_FAIL_IF_EXISTS) != 0u) guard_stop_("CopyFileExW", "flags that nobody has thought about");
    faulty_written_(NULL, true);
    faulty_progress_ = progress;
    if (faulty_fails_("CopyFileExW")) {
        const DWORD error = GetLastError();
        if (files_faults.halfway) (void)CopyFileExW(from, to, faulty_halfway_, user, cancel, flags);
        SetLastError(error);
        return FALSE;
    }
    return CopyFileExW(from, to, faulty_on_the_way_, user, cancel, flags);
}

static BOOL faulty_GetFileSizeEx_(HANDLE h, LARGE_INTEGER *size) { return !faulty_fails_("GetFileSizeEx") && GetFileSizeEx(h, size); }

#define FAULTY_STATUS_ 0xE0070000u         /* with an error of GetLastError() */
typedef NTSTATUS (NTAPI *FaultyNtCreate_)(HANDLE *, ACCESS_MASK, OBJECT_ATTRIBUTES *, IO_STATUS_BLOCK *, LARGE_INTEGER *, ULONG, ULONG, ULONG, ULONG, void *, ULONG);

static NTSTATUS NTAPI faulty_NtCreateFile_(HANDLE *out, ACCESS_MASK access, OBJECT_ATTRIBUTES *what, IO_STATUS_BLOCK *status, LARGE_INTEGER *size,
                                           ULONG attributes, ULONG share, ULONG how, ULONG options, void *more, ULONG more_size)
{
    const FaultyNtCreate_ real = (FaultyNtCreate_)(void *)GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtCreateFile");
    const size_t units = what->ObjectName->Length / sizeof(wchar_t);
    const bool is_stream = units > 0u && what->ObjectName->Buffer[0] == L':';
    NTSTATUS r;
    if (what->RootDirectory == NULL || (options & FILE_DELETE_ON_CLOSE) != 0u) guard_stop_("NtCreateFile", "flags that nobody has thought about");
    if (wmemchr(what->ObjectName->Buffer, L'\\', units) != NULL) guard_stop_("NtCreateFile", "no clear name");
    if (is_stream) {
        if (how != FILE_OPEN && how != FILE_OVERWRITE_IF) guard_stop_("NtCreateFile", "flags that nobody has thought about");
        if (how != FILE_OPEN) guard_handle_(what->RootDirectory, "NtCreateFile, stream");
    } else {
        wchar_t *const name = guard_room_(), *const place = guard_room_();
        size_t n;
        if (how != FILE_OPEN) guard_stop_("NtCreateFile", "flags that nobody has thought about");
        if (!guard_is_gone_(what->RootDirectory)) {
            n = guard_place_(what->RootDirectory, place);
            if (n == 0u || units >= GUARD_CHARS_) guard_stop_("NtCreateFile", "nobody knows where that is");
            memcpy(name, what->ObjectName->Buffer, units * sizeof(wchar_t));
            name[units] = 0;
            if (units == 0u) guard_check_(place, n, false, "NtCreateFile");         /* what is open, once more */
            else guard_name_(place, n, name, false, "NtCreateFile");
        }
        free(place);
        free(name);
    }
    if (faulty_fails_("NtCreateFile")) return (NTSTATUS)(FAULTY_STATUS_ | GetLastError());
    r = real(out, access, what, status, size, attributes, share, how, options, more, more_size);
    if (r >= 0) {
        if (!is_stream && (units != 0u || !guard_is_gone_(*out))) guard_handle_(*out, "NtCreateFile, opened");
        ++files_faults.open;
    }
    return r;
}

static ULONG NTAPI faulty_RtlNtStatusToDosError_(NTSTATUS status)
{
    typedef ULONG (NTAPI *Real)(NTSTATUS);
    if (((ULONG)status & 0xFFFF0000u) == FAULTY_STATUS_) return (ULONG)status & 0xFFFFu;
    return ((Real)(void *)GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlNtStatusToDosError"))(status);
}

static FARPROC faulty_GetProcAddress_(HMODULE module, const char *name)
{
    LNV_UNUSED(module);
    if (strcmp(name, "NtCreateFile") == 0) return (FARPROC)(void *)faulty_NtCreateFile_;
    if (strcmp(name, "RtlNtStatusToDosError") == 0) return (FARPROC)(void *)faulty_RtlNtStatusToDosError_;
    guard_stop_(name, "a function that nobody has thought about");
}

static BOOL faulty_DeleteFileW_(const wchar_t *path)
{
    guard_path_(path, false, false, false, "DeleteFileW");
    return !faulty_fails_("DeleteFileW") && DeleteFileW(path);
}

static BOOL faulty_RemoveDirectoryW_(const wchar_t *path)
{
    guard_path_(path, false, false, false, "RemoveDirectoryW");
    return !faulty_fails_("RemoveDirectoryW") && RemoveDirectoryW(path);
}

static BOOL faulty_SetFileInformationByHandle_(HANDLE h, FILE_INFO_BY_HANDLE_CLASS what, void *info, DWORD size)
{
    const bool renames = what == FileRenameInfoEx || what == FileRenameInfo;
    const bool deletes = what == FileDispositionInfoEx || what == FileDispositionInfo;
    if (renames && files_faults.unflushed) files_faults.renamed_unflushed = true;
    if (!deletes || !guard_is_gone_(h)) guard_handle_(h, "SetFileInformationByHandle");
    if (renames) {
        const FILE_RENAME_INFO *const to = (const FILE_RENAME_INFO *)info;
        if (to->RootDirectory != NULL || to->FileName[to->FileNameLength / sizeof(wchar_t)] != 0) guard_stop_("SetFileInformationByHandle", "no clear path");
        guard_path_(to->FileName, false, true, false, "SetFileInformationByHandle, to");
    }
    if (faulty_fails_(renames ? "rename" : deletes ? "delete" : "basic")) return FALSE;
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

static BOOL faulty_ReadFile_(HANDLE h, void *data, DWORD size, DWORD *done, OVERLAPPED *later)
{
    return !faulty_fails_("ReadFile") && ReadFile(h, data, size, done, later);
}

static BOOL faulty_WriteFile_(HANDLE h, const void *data, DWORD size, DWORD *done, OVERLAPPED *later)
{
    guard_handle_(h, "WriteFile");
    faulty_written_(h, true);
    if (size > files_faults.most_written) files_faults.most_written = size;
    if (files_faults.no_writes) size = 0u;
    return !faulty_fails_("WriteFile") && WriteFile(h, data, files_faults.short_writes && size > 3u ? 3u : size, done, later);
}

static BOOL faulty_FlushFileBuffers_(HANDLE h)
{
    if (faulty_fails_("FlushFileBuffers")) return FALSE;
    faulty_written_(h, false);
    return TRUE;
}

static DWORD faulty_GetFinalPathNameByHandleW_(HANDLE h, wchar_t *out, DWORD cap, DWORD flags)
{
    ++files_faults.final_path_calls;
    if (faulty_fails_("GetFinalPathNameByHandleW")) return 0u;
    if (files_faults.final_path_need > 0u) {
        SetLastError(files_faults.final_path_error);
        return files_faults.final_path_need;
    }
    if (files_faults.final_path_bad != NULL && files_faults.final_path_bad_times > 0) {
        const size_t n = wcslen(files_faults.final_path_bad);
        --files_faults.final_path_bad_times;
        if (n >= (size_t)cap) return (DWORD)(n + 1u);
        memcpy(out, files_faults.final_path_bad, (n + 1u) * sizeof(wchar_t));
        return (DWORD)n;
    }
    if (!files_faults.no_final_paths) return GetFinalPathNameByHandleW(h, out, cap, flags);
    out[0] = 0;
    SetLastError(ERROR_INVALID_FUNCTION);
    return 0u;
}

static BOOL faulty_DeviceIoControl_(HANDLE h, DWORD code, void *in, DWORD in_size, void *out, DWORD out_size, DWORD *got, OVERLAPPED *later)
{
    if (code != FSCTL_GET_REPARSE_POINT) guard_handle_(h, "DeviceIoControl");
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

#define GetProcAddress faulty_GetProcAddress_
#define CopyFileExW faulty_CopyFileExW_
#define GetFileSizeEx faulty_GetFileSizeEx_
#define DeleteFileW faulty_DeleteFileW_
#define RemoveDirectoryW faulty_RemoveDirectoryW_
#define CreateDirectoryW faulty_CreateDirectoryW_
#define MoveFileExW faulty_MoveFileExW_
#define SetFileInformationByHandle faulty_SetFileInformationByHandle_
#define GetFileAttributesW faulty_GetFileAttributesW_
#define ReadFile faulty_ReadFile_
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

static void guard_open_(int dir, const char *path, int flags)
{
    const bool makes = (flags & O_CREAT) != 0;
    if ((flags & O_ACCMODE) == O_RDONLY && !makes && (flags & O_TRUNC) == 0) return;
    guard_path_(dir, path, !(makes && (flags & O_EXCL) != 0) && (flags & O_NOFOLLOW) == 0, makes, false, "open");
}

#  if defined(__linux__)
/* A file of /proc as the test wants it: every read gets one piece. */
static int faulty_proc_text_(const char *text)
{
    int ends[2];
    size_t i;
    if (socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, ends) != 0) return -1;
    for (i = 0u; i < strlen(text); i += 5u) {
        const size_t n = strlen(text) - i;
        if (send(ends[1], text + i, n < 5u ? n : 5u, MSG_DONTWAIT) < 0) break;
    }
    (void)close(ends[1]);
    return ends[0];
}
#  endif

static int faulty_open_(const char *path, int flags, ...)
{
    int fd, mode = 0;
    if ((flags & O_CREAT) != 0) {
        va_list ap;
        va_start(ap, flags);
        mode = va_arg(ap, int);
        va_end(ap);
    }
    guard_open_(AT_FDCWD, path, flags);
    if (faulty_fails_((flags & O_CREAT) != 0 ? "create" : "open")) return -1;
    if (files_faults.no_proc && strncmp(path, "/proc/", 6u) == 0) {
        errno = ENOENT;
        return -1;
    }
#  if defined(__linux__)
    if (files_faults.proc_text[0] != NULL && strncmp(path, "/proc/", 6u) == 0) fd = faulty_proc_text_(files_faults.proc_text[files_faults.by_proc % 2]);
    else
#  endif
        fd = open(path, flags, mode);
    if (fd >= 0) ++files_faults.open;
    if (fd >= 0 && strncmp(path, "/proc/", 6u) == 0) ++files_faults.by_proc;
    if ((flags & O_CLOEXEC) == 0) files_faults.inherited = true;
    return fd;
}

static int faulty_openat_(int dir, const char *path, int flags)
{
    int fd;
    if ((flags & O_CREAT) != 0) guard_stop_("openat", "flags that nobody has thought about");
    guard_open_(dir, path, flags);
    if (faulty_fails_("openat")) return -1;
    fd = openat(dir, path, flags);
    if (fd >= 0) ++files_faults.open;
    else if (errno == ELOOP || errno == ENOTDIR) ++files_faults.not_followed;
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

static DIR *faulty_opendir_(const char *path)
{
    DIR *const stream = faulty_fails_("opendir") ? NULL : opendir(path);
    if (stream != NULL) ++files_faults.open;
    return stream;
}

static DIR *faulty_fdopendir_(int fd) { return faulty_fails_("fdopendir") ? NULL : fdopendir(fd); }

static struct dirent *faulty_readdir_(DIR *stream)
{
    struct dirent *e;
    if (faulty_fails_("readdir")) return NULL;
    e = readdir(stream);
    if (e != NULL && files_faults.no_types) e->d_type = DT_UNKNOWN;
    if (e != NULL && files_faults.no_numbers) e->d_ino = 1u;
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
    if (files_faults.other_group) ++st->st_gid;
    return 0;
}
static int faulty_mkdir_(const char *path, mode_t mode)
{
    guard_path_(AT_FDCWD, path, false, true, true, "mkdir");
    return faulty_fails_("mkdir") ? -1 : mkdir(path, mode);
}

static bool faulty_renames_(const char *name, int from_dir, const char *from, int to_dir, const char *to)
{
    guard_path_(from_dir, from, false, false, false, name);
    guard_path_(to_dir, to, false, true, false, name);
    if (files_faults.unflushed) files_faults.renamed_unflushed = true;
    files_faults.folder_unflushed = true;
    return faulty_fails_(name);
}
static int faulty_rename_(const char *from, const char *to) { return faulty_renames_("rename", AT_FDCWD, from, AT_FDCWD, to) ? -1 : rename(from, to); }
static int faulty_unlink_(const char *path)
{
    guard_path_(AT_FDCWD, path, false, false, false, "unlink");
    return faulty_fails_("unlink") ? -1 : unlink(path);
}
static int faulty_rmdir_(const char *path)
{
    guard_path_(AT_FDCWD, path, false, false, false, "rmdir");
    return faulty_fails_("rmdir") ? -1 : rmdir(path);
}
static int faulty_unlinkat_(int dir, const char *path, int flags)
{
    guard_path_(dir, path, false, false, false, "unlinkat");
    if (faulty_fails_("unlinkat")) return -1;
    if (files_faults.keeps_files && flags == 0) {
        struct stat st;
        if (fstatat(dir, path, &st, AT_SYMLINK_NOFOLLOW) == 0 && !S_ISDIR(st.st_mode)) {
            errno = EPERM;
            return -1;
        }
    }
    if (unlinkat(dir, path, flags) == 0) return 0;
    if (files_faults.folder_is_eperm && errno == EISDIR) errno = EPERM;
    return -1;
}
static int faulty_ftruncate_(int fd, off_t size)
{
    guard_handle_(fd, "ftruncate");
    return faulty_fails_("ftruncate") ? -1 : ftruncate(fd, size);
}
static int faulty_futimens_(int fd, const struct timespec *times)
{
    guard_handle_(fd, "futimens");
    return faulty_fails_("futimens") ? -1 : futimens(fd, times);
}
static int faulty_fsync_(int fd)
{
    struct stat st;
    if (faulty_fails_("fsync")) return -1;
    if (fstat(fd, &st) == 0 && S_ISDIR(st.st_mode)) files_faults.folder_unflushed = false;
    else files_faults.unflushed = false;
    return 0;
}
static int faulty_fchmod_(int fd, mode_t mode)
{
    guard_handle_(fd, "fchmod");
    return faulty_fails_("fchmod") ? -1 : fchmod(fd, mode);
}
static int faulty_fchown_(int fd, uid_t user, gid_t group)
{
    guard_handle_(fd, "fchown");
    files_faults.owner = (long)(int)user;
    files_faults.group = (long)(int)group;
    if (faulty_fails_("fchown")) return -1;
    if (files_faults.no_chown) {
        errno = EPERM;
        return -1;
    }
    return fchown(fd, user, group);
}

#  if defined(__linux__) && !defined(__ANDROID__) && defined(STATX_MNT_ID)
static int faulty_statx_(int dir, const char *path, int flags, unsigned mask, struct statx *st)
{
    if (faulty_fails_("statx")) return -1;
    if (files_faults.no_statx) {
        errno = ENOSYS;
        return -1;
    }
    if (files_faults.silent_statx) {
        const int r = statx(dir, path, flags, mask & ~(unsigned)STATX_MNT_ID, st);
        st->stx_mask &= ~(unsigned)STATX_MNT_ID;
        st->stx_mnt_id = 0u;
        return r;
    }
    ++files_faults.by_statx;
    return statx(dir, path, flags, mask, st);
}
#    define statx(dir, path, flags, mask, st) faulty_statx_(dir, path, flags, mask, st)
#  endif

#  if defined(__linux__)
static ssize_t faulty_lgetxattr_(const char *path, const char *name, void *out, size_t cap)
{
    return faulty_fails_("lgetxattr") ? -1 : lgetxattr(path, name, out, cap);
}

static ssize_t faulty_fgetxattr_(int fd, const char *name, void *out, size_t cap) { return faulty_fails_("fgetxattr") ? -1 : fgetxattr(fd, name, out, cap); }

static int faulty_fsetxattr_(int fd, const char *name, const void *value, size_t size, int flags)
{
    guard_handle_(fd, "fsetxattr");
    return faulty_fails_("fsetxattr") ? -1 : fsetxattr(fd, name, value, size, flags);
}

static int faulty_fremovexattr_(int fd, const char *name)
{
    guard_handle_(fd, "fremovexattr");
    return faulty_fails_("fremovexattr") ? -1 : fremovexattr(fd, name);
}
#    define lgetxattr(path, name, out, cap) faulty_lgetxattr_(path, name, out, cap)
#    define fgetxattr(fd, name, out, cap) faulty_fgetxattr_(fd, name, out, cap)
#    define fsetxattr(fd, name, value, size, flags) faulty_fsetxattr_(fd, name, value, size, flags)
#    define fremovexattr(fd, name) faulty_fremovexattr_(fd, name)
#  endif

static ssize_t faulty_readlink_(const char *path, char *out, size_t cap) { return faulty_fails_("readlink") ? -1 : readlink(path, out, cap); }

static ssize_t faulty_write_(int fd, const void *data, size_t size)
{
    guard_handle_(fd, "write");
    files_faults.unflushed = true;
    if (size > files_faults.most_written) files_faults.most_written = size;
    if (files_faults.no_writes) return 0;
    return faulty_fails_("write") ? -1 : write(fd, data, files_faults.short_writes && size > 3u ? 3u : size);
}

static ssize_t faulty_pread_(int fd, void *out, size_t size, off_t at)
{
    return faulty_fails_("pread") ? -1 : pread(fd, out, files_faults.short_writes && size > 5u ? 5u : size, at);
}

static ssize_t faulty_pwrite_(int fd, const void *data, size_t size, off_t at)
{
    size_t i;
    volatile unsigned char seen = 0u;
    guard_handle_(fd, "pwrite");
    for (i = 0u; i < size; ++i) seen = (unsigned char)(seen ^ ((const unsigned char *)data)[i]);     /* all of it is there */
    files_faults.unflushed = true;
    if (files_faults.no_writes) return 0;
    return faulty_fails_("pwrite") ? -1 : pwrite(fd, data, files_faults.short_writes && size > 3u ? 3u : files_faults.half_writes && size > 20000u ? 20000u : size, at);
}

static off_t faulty_lseek_(int fd, off_t at, int whence)
{
    if (faulty_fails_("lseek")) return -1;
    if (!files_faults.no_holes) return lseek(fd, at, whence);
    errno = EINVAL;
    return -1;
}

static int faulty_linkat_(int from_dir, const char *from, int to_dir, const char *to, int flags)
{
    if (faulty_renames_("linkat", from_dir, from, to_dir, to)) return -1;
    if (files_faults.no_links) {
        errno = EPERM;
        return -1;
    }
    return linkat(from_dir, from, to_dir, to, flags);
}

#  if defined(__APPLE__)
/* "fsync" too, the first of two: if the disk does not take it, fsync() has to do. */
static int faulty_fcntl_(int fd, int what)
{
    if (what != F_FULLFSYNC) guard_stop_("fcntl", "something that nobody has thought about");
    return faulty_fsync_(fd);
}
#    define fcntl(fd, what) faulty_fcntl_(fd, what)
static int faulty_renamex_np_(const char *from, const char *to, unsigned flags)
{
    if (faulty_renames_("renamex_np", AT_FDCWD, from, AT_FDCWD, to)) return -1;
    if (files_faults.old_ways) {
        errno = ENOTSUP;
        return -1;
    }
    return renamex_np(from, to, flags);
}
static int faulty_statfs_(const char *path, struct statfs *st) { return faulty_fails_("statfs") ? -1 : statfs(path, st); }
#    define renamex_np(from, to, flags) faulty_renamex_np_(from, to, flags)
#    define statfs(path, st) faulty_statfs_(path, st)
static int faulty_fclonefileat_(int from, int dir, const char *to, unsigned flags)
{
    guard_path_(dir, to, false, true, false, "fclonefileat");
    if (faulty_fails_("fclonefileat")) return -1;
    if (files_faults.clones) {
        const int r = fclonefileat(from, dir, to, flags);
        files_faults.cloned += r == 0;
        return r;
    }
    errno = ENOTSUP;
    return -1;
}
static int faulty_fcopyfile_(int from, int to, copyfile_state_t state, copyfile_flags_t what)
{
    guard_handle_(to, "fcopyfile");
    files_faults.unflushed = true;
    return faulty_fails_("fcopyfile") ? -1 : fcopyfile(from, to, state, what);
}
#    define fclonefileat(from, dir, to, flags) faulty_fclonefileat_(from, dir, to, flags)
#    define fcopyfile(from, to, state, what) faulty_fcopyfile_(from, to, state, what)
#  else
/* FICLONE. */
static int faulty_ioctl_(int to, unsigned what, int from)
{
    char data[4096];
    off_t at = 0;
    ssize_t n;
    guard_handle_(to, "ioctl");
    if (faulty_fails_("ioctl")) return -1;
    if (!files_faults.clones) return ioctl(to, what, from);
    ++files_faults.cloned;
    files_faults.unflushed = true;
    while ((n = pread(from, data, sizeof(data), at)) > 0 && pwrite(to, data, (size_t)n, at) == n) at += n;
    return n == 0 ? 0 : -1;
}

static long faulty_copy_file_range_(long number, int from, off_t *from_at, int to, off_t *to_at, size_t size, unsigned flags)
{
    guard_handle_(to, "copy_file_range");
    files_faults.unflushed = true;
    if (faulty_fails_("copy_file_range")) return -1;
    if (files_faults.range >= 2 && (files_faults.range == 2 || *from_at > 0)) return 0;
    if (files_faults.range != 1) return syscall(number, from, from_at, to, to_at, files_faults.short_writes && size > 7u ? 7u : size, flags);
    errno = EXDEV;
    return -1;
}

static long faulty_renameat2_(long number, int from_dir, const char *from, int to_dir, const char *to, unsigned flags)
{
    if (faulty_renames_("renameat2", from_dir, from, to_dir, to)) return -1;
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

#define openat(dir, path, flags) faulty_openat_(dir, path, flags)
#define unlinkat(dir, path, flags) faulty_unlinkat_(dir, path, flags)
#define ftruncate(fd, size) faulty_ftruncate_(fd, size)
#define futimens(fd, times) faulty_futimens_(fd, times)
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
#define pread(fd, out, size, at) faulty_pread_(fd, out, size, at)
#define pwrite(fd, data, size, at) faulty_pwrite_(fd, data, size, at)
#define lseek(fd, at, whence) faulty_lseek_(fd, at, whence)
#define linkat(from_dir, from, to_dir, to, flags) faulty_linkat_(from_dir, from, to_dir, to, flags)
#define open faulty_open_
#define close(fd) faulty_close_(fd)
#define stat(path, st) faulty_stat_(path, st)
#define lstat(path, st) faulty_lstat_(path, st)
#define fstatat(dir, path, st, flags) faulty_fstatat_(dir, path, st, flags)
#define fdopendir(fd) faulty_fdopendir_(fd)
#define opendir(path) faulty_opendir_(path)
#define readdir(stream) faulty_readdir_(stream)
#define closedir(stream) faulty_closedir_(stream)

#endif

#include "../../src/core/files.c"
#include "../../src/core/files_ops.c"
#include "../../src/core/files_tree.c"
#include "../../src/core/files_save.c"
#if !defined(_WIN32) && !defined(__APPLE__)
#  undef syscall
#  define syscall(number, from, from_at, to, to_at, size, flags) faulty_copy_file_range_(number, from, from_at, to, to_at, size, flags)
#  define ioctl(to, what, from) faulty_ioctl_(to, what, from)
#endif
#include "../../src/core/files_copy.c"

/* ==== The guard, tried ================================================================ */

#if defined(_WIN32)

static bool guard_try_open_(const wchar_t *path, DWORD access, DWORD how, DWORD flags)
{
    const HANDLE h = CreateFileW(path, access, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, how, FILE_FLAG_BACKUP_SEMANTICS | flags, NULL);
    if (h == INVALID_HANDLE_VALUE) return false;
    (void)CloseHandle(h);
    return true;
}

/* The last name of the path, in its folder, which is open. */
static bool guard_try_nt_(wchar_t *path)
{
    const FaultyNtCreate_ create = (FaultyNtCreate_)(void *)GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtCreateFile");
    wchar_t *const last = wcsrchr(path, L'\\');
    UNICODE_STRING name;
    OBJECT_ATTRIBUTES what;
    IO_STATUS_BLOCK status;
    HANDLE h = NULL;
    NTSTATUS r;
    HANDLE folder;
    *last = 0;
    folder = guard_look_(path, 0u);
    name.Buffer = last + 1;
    name.Length = name.MaximumLength = (USHORT)(wcslen(last + 1) * sizeof(wchar_t));
    InitializeObjectAttributes(&what, &name, OBJ_CASE_INSENSITIVE, folder, NULL);
    r = create(&h, DELETE | FILE_READ_ATTRIBUTES | SYNCHRONIZE, &what, &status, NULL, 0u, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
               FILE_OPEN, FILE_SYNCHRONOUS_IO_NONALERT, NULL, 0u);
    if (r >= 0) (void)CloseHandle(h);
    ++files_faults.open;
    (void)CloseHandle(folder);
    return r >= 0;
}

bool files_guard_try(int kind, const char *path, const char *spare)
{
    static wchar_t p[LNV_OS_PATH_CHARS_ + 2u], q[LNV_OS_PATH_CHARS_];
    FILE_DISPOSITION_INFO gone;
    FILE_BASIC_INFO basic;
    DWORD done = 0u;
    HANDLE h;
    bool ok = false;
    if (lnv_os_path_(path, p) != LNV_OK || lnv_os_path_(spare, q) != LNV_OK) return false;
    switch (kind) {
    case 0: return guard_try_open_(p, GENERIC_READ | GENERIC_WRITE, OPEN_EXISTING, 0u);
    case 1: return guard_try_open_(p, FILE_WRITE_ATTRIBUTES, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT);
    case 2: return guard_try_open_(p, DELETE, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT);
    case 3: return guard_try_open_(p, GENERIC_READ, OPEN_ALWAYS, 0u);
    case 4: return guard_try_open_(p, GENERIC_READ, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_DELETE_ON_CLOSE);
    case 5: return MoveFileExW(p, q, MOVEFILE_REPLACE_EXISTING);
    case 6: return MoveFileExW(q, p, MOVEFILE_REPLACE_EXISTING);
    case 7: return DeleteFileW(p);
    case 8: return RemoveDirectoryW(p) || GetLastError() == ERROR_DIRECTORY;
    case 9: return CopyFileExW(q, p, NULL, NULL, NULL, 0u);
    case 10: return lnv_fs_rename(spare, path, LNV_FS_REPLACE) == LNV_OK;
    case 11:
        memcpy(p + wcslen(p), L"_d", 3u * sizeof(wchar_t));
        return CreateDirectoryW(p, NULL) && RemoveDirectoryW(p);
    case 12: return lnv_fs_remove(path) == LNV_OK;
    case 13: return guard_try_nt_(p);
    case FILES_GUARD_SAVES: return lnv_fs_write_all(path, "9", 1u, LNV_FS_REPLACE) == LNV_OK;
    default: break;
    }
#  undef CreateFileW
    h = CreateFileW(p, GENERIC_WRITE | DELETE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
    if (h == INVALID_HANDLE_VALUE) return false;
    ++files_faults.open;
    gone.DeleteFile = TRUE;
    memset(&basic, 0, sizeof(basic));
    basic.FileAttributes = FILE_ATTRIBUTE_HIDDEN;
    if (kind == 15) ok = WriteFile(h, "15", 2u, &done, NULL);
    if (kind == 16) ok = SetFileInformationByHandle(h, FileDispositionInfo, &gone, (DWORD)sizeof(gone));
    if (kind == 17) ok = SetFileInformationByHandle(h, FileBasicInfo, &basic, (DWORD)sizeof(basic));
    if (kind == 18) ok = lnv_os_rename_open_(h, q, true) == 0u;
    if (kind == 19) ok = DeviceIoControl(h, FSCTL_SET_SPARSE, NULL, 0u, NULL, 0u, &done, NULL);
    (void)CloseHandle(h);
    return ok;
}

#else

/* The last name of the path, in its folder, which is open: unlinkat, or, with -1 for the flags, openat for writing. */
static bool guard_try_at_(const char *path, int flags)
{
    char folder[LNV_OS_PATH_CHARS_];
    const char *const last = strrchr(path, '/');
    int dir, fd, error;
    bool ok;
    (void)snprintf(folder, sizeof(folder), "%.*s", last != NULL ? (int)(last - path) : 1, last != NULL ? path : ".");
    dir = open(folder, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (flags >= 0) {
        ok = unlinkat(dir, last != NULL ? last + 1 : path, flags) == 0;
        error = errno;
    } else {
        fd = openat(dir, last != NULL ? last + 1 : path, O_WRONLY | O_CLOEXEC);
        error = errno;
        ok = fd >= 0 && close(fd) == 0;
    }
    (void)close(dir);
    errno = error;
    return ok;
}

bool files_guard_try(int kind, const char *path, const char *spare)
{
    char text[LNV_OS_PATH_CHARS_];
    int fd = -1;
    bool ok = false;
    switch (kind) {
    case 0: fd = open(path, O_WRONLY | O_CLOEXEC); break;
    case 1: fd = open(path, O_RDWR | O_NOFOLLOW | O_CLOEXEC); break;
    case 2: fd = open(path, O_RDONLY | O_CREAT | O_CLOEXEC, 0600); break;
    case 3: fd = open(path, O_RDONLY | O_TRUNC | O_CLOEXEC); break;
    case 4: return unlink(path) == 0;
    case 5: return rename(path, spare) == 0;
    case 6: return rename(spare, path) == 0;
    case 7: return linkat(AT_FDCWD, spare, AT_FDCWD, path, 0) == 0 || errno == EEXIST;
    case 8: return rmdir(path) == 0 || errno == ENOTDIR;
    case 9: return linkat(AT_FDCWD, path, AT_FDCWD, spare, 0) == 0 || errno == EEXIST;
    case 10: return lnv_os_rename_new_(spare, path) != EXDEV;
    case 11:
        (void)snprintf(text, sizeof(text), "%s_d", path);
        return mkdir(text, 0700) == 0 && rmdir(text) == 0;
    case 12: return lnv_fs_remove(path) == LNV_OK;
    case 13: return guard_try_at_(path, 0);
    case 14: return guard_try_at_(path, AT_REMOVEDIR) || errno == ENOTDIR;
    case 15: return guard_try_at_(path, -1);
    case FILES_GUARD_SAVES: return lnv_fs_write_all(path, "9", 1u, LNV_FS_REPLACE) == LNV_OK;
    default: break;
    }
    if (kind < FILES_GUARD_BY_HANDLE) return fd >= 0 && close(fd) == 0;
#  undef open
    fd = open(path, O_WRONLY | O_CLOEXEC);
    if (fd < 0 && errno == EISDIR) fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    ++files_faults.open;
    if (kind == 17) ok = write(fd, "17", 2u) == 2;
    if (kind == 18) ok = fchmod(fd, 0640) == 0;
    if (kind == 19) ok = fchown(fd, (uid_t)-1, (gid_t)-1) == 0;
    if (kind == 20) ok = ftruncate(fd, 1) == 0;
    if (kind == 21) ok = futimens(fd, NULL) == 0;
    if (kind == 22) ok = pwrite(fd, "22", 2u, 0) == 2;
#if defined(__APPLE__)
    if (kind > 22) ok = pwrite(fd, "23", 2u, 0) == 2;
#else
    if (kind == 25) {
        /* The smallest access list: owner, group, everybody. */
        static const unsigned char list[28] = {2, 0, 0, 0, 1, 0, 6, 0, 0, 0, 0, 0, 4, 0, 4, 0, 0, 0, 0, 0, 32, 0, 4, 0, 0, 0, 0, 0};
        ok = fsetxattr(fd, "system.posix_acl_access", list, sizeof(list), 0) == 0 || errno == EOPNOTSUPP;
    }
    if (kind == 26) ok = fremovexattr(fd, "system.posix_acl_access") == 0 || errno == EOPNOTSUPP || errno == ENODATA;
    if (kind == 23 || kind == 24) {
        off_t a = 0, b = 0;
        const int from = open(spare, O_RDONLY | O_CLOEXEC);
        if (kind == 23) ok = ioctl(fd, _IOW(0x94, 9, int), from) == 0 || errno == EOPNOTSUPP || errno == EACCES;      /* Android 13 says this */
        else ok = syscall(SYS_copy_file_range, from, &a, fd, &b, (size_t)2u, 0u) >= 0;
        if (from >= 0) (void)(close)(from);
    }
#endif
    (void)close(fd);
    return ok;
}

#endif
