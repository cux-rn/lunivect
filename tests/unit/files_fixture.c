/*
 * Lunivect - tests: a folder of its own on the disk, and the system calls to fill it.
 * SPDX-License-Identifier: MIT
 */
#if !defined(_WIN32) && !defined(__APPLE__) && !defined(_GNU_SOURCE)
#  define _GNU_SOURCE 1
#endif
#include "files_fixture.h"
#include "lnv_test.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#  define WIN32_LEAN_AND_MEAN
#  define NOMINMAX
#  include <windows.h>
#  include <winioctl.h>
#else
#  include <dirent.h>
#  include <errno.h>
#  include <fcntl.h>
#  include <sys/stat.h>
#  include <unistd.h>
#endif

const char *files_in(const FilesFolder *f, const char *name)
{
    static char texts[8][FILES_PATH_MAX];
    static unsigned next;
    char *t = texts[next++ % 8u];
    (void)snprintf(t, sizeof(texts[0]), "%s/%s", f->path, name);
    return t;
}

char files_folder_now[400];
unsigned files_folder_changes;

static bool files_folder_made_(FilesFolder *f, bool made)
{
    f->made = made;
    (void)snprintf(files_folder_now, sizeof(files_folder_now), "%s", made ? f->path : "");
    ++files_folder_changes;
    return made;
}

void files_folder_end(FilesFolder *f)
{
    if (f->made) (void)files_remove(f->path);
    (void)files_folder_made_(f, false);
}

static char files_before_[1200];

bool files_chdir(const char *path)
{
#if defined(_WIN32)
    WCHAR wide[1000];
    return MultiByteToWideChar(CP_UTF8, 0, path, -1, wide, 1000) != 0 && SetCurrentDirectoryW(wide);
#else
    return chdir(path) == 0;
#endif
}

bool files_folder_enter(FilesFolder *f, const char *tag)
{
#if defined(_WIN32)
    WCHAR wide[1200];
    const DWORD n = GetCurrentDirectoryW(1200u, wide);
    if (n == 0u || n >= 1200u || WideCharToMultiByte(CP_UTF8, 0, wide, -1, files_before_, (int)sizeof(files_before_), NULL, NULL) == 0) return false;
#else
    if (getcwd(files_before_, sizeof(files_before_)) == NULL) return false;
#endif
    if (!files_folder_begin(f, tag)) return false;
    if (files_chdir(f->path)) return true;
    files_folder_end(f);
    return false;
}

bool files_folder_leave(FilesFolder *f)
{
    const bool ok = files_chdir(files_before_);
    files_folder_end(f);
    return ok;
}

bool files_put(const char *path, const char *text) { return files_write(path, text, strlen(text)); }

bool files_has(const char *path, const char *text)
{
    char got[64];
    const size_t n = strlen(text);
    return n <= sizeof(got) && files_read(path, got, sizeof(got)) == (int64_t)n && memcmp(got, text, n) == 0;
}

bool files_make_long(const char *folder, size_t chars, char *out, size_t cap)
{
    size_t n = strlen(folder);
    if (chars + 60u > cap) return false;
    memcpy(out, folder, n + 1u);
    while (n < chars) {
        out[n++] = '/';
        memset(out + n, (int)('a' + (int)(n % 26u)), 50u);
        n += 50u;
        out[n] = '\0';
        if (!files_make_dir(out)) return false;
    }
    return true;
}

#if defined(_WIN32)

/* "\\?\C:\a\b" for "C:/a/b". */
static const WCHAR *files_wide_(const char *path, int slot)
{
    static WCHAR wide[2][FILES_PATH_MAX + 8];
    WCHAR *w = wide[slot];
    const bool share = path[0] == '/' && path[1] == '/';        /* "//server/share/a" is "\\?\UNC\server\share\a" */
    const size_t front = share ? 7u : 4u;
    size_t i;
    memcpy(w, L"\\\\?\\UNC", 7u * sizeof(WCHAR));
    if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path + (share ? 1 : 0), -1, w + front, FILES_PATH_MAX) == 0) w[front] = 0;
    for (i = 4u; w[i] != 0; ++i) {
        if (w[i] == L'/') w[i] = L'\\';
    }
    return w;
}

bool files_folder_begin(FilesFolder *f, const char *tag)
{
    WCHAR wide[MAX_PATH + 1];
    char temp[300];
    DWORD n = GetTempPathW(MAX_PATH + 1, wide);
    size_t i;
    f->made = false;
    if (n == 0u || n > MAX_PATH || WideCharToMultiByte(CP_UTF8, 0, wide, -1, temp, (int)sizeof(temp), NULL, NULL) == 0) return false;
    for (i = 0u; temp[i] != '\0'; ++i) {
        if (temp[i] == '\\') temp[i] = '/';
    }
    if (i > 0u && temp[i - 1u] == '/') temp[i - 1u] = '\0';
    (void)snprintf(f->path, sizeof(f->path), "%s/lnv_%s_%lu", temp, tag, (unsigned long)GetCurrentProcessId());
    return files_folder_made_(f, files_make_dir(f->path));
}

bool files_make_dir(const char *path) { return CreateDirectoryW(files_wide_(path, 0), NULL) != FALSE; }

bool files_write(const char *path, const void *data, size_t size)
{
    DWORD done = 0u;
    BOOL ok;
    HANDLE h = CreateFileW(files_wide_(path, 0), GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return false;
    ok = WriteFile(h, data, (DWORD)size, &done, NULL);
    (void)CloseHandle(h);
    return ok && done == size;
}

int64_t files_read(const char *path, void *out, size_t cap)
{
    LARGE_INTEGER size;
    DWORD done = 0u;
    HANDLE h = CreateFileW(files_wide_(path, 0), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return -1;
    if (!GetFileSizeEx(h, &size) || !ReadFile(h, out, (DWORD)cap, &done, NULL)) size.QuadPart = -1;
    (void)CloseHandle(h);
    return size.QuadPart;
}

bool files_exists(const char *path) { return GetFileAttributesW(files_wide_(path, 0)) != INVALID_FILE_ATTRIBUTES; }

bool files_is_link(const char *path)
{
    const DWORD a = GetFileAttributesW(files_wide_(path, 0));
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_REPARSE_POINT) != 0u;
}

bool files_set_read_only(const char *path, bool read_only)
{
    return SetFileAttributesW(files_wide_(path, 0), read_only ? FILE_ATTRIBUTE_READONLY : FILE_ATTRIBUTE_NORMAL) != FALSE;
}

bool files_is_read_only(const char *path)
{
    const DWORD a = GetFileAttributesW(files_wide_(path, 0));
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_READONLY) != 0u;
}

bool files_set_hidden(const char *path)
{
    const DWORD a = GetFileAttributesW(files_wide_(path, 0));
    return a != INVALID_FILE_ATTRIBUTES && SetFileAttributesW(files_wide_(path, 0), a | FILE_ATTRIBUTE_HIDDEN) != FALSE;
}

bool files_is_hidden(const char *path)
{
    const DWORD a = GetFileAttributesW(files_wide_(path, 0));
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_HIDDEN) != 0u;
}

bool files_hard_link(const char *file, const char *path) { return CreateHardLinkW(files_wide_(path, 0), files_wide_(file, 1), NULL) != FALSE; }

bool files_can_hard_link(const char *folder)
{
    (void)folder;
    return true;
}

int files_run_child(const char *name, int number)
{
    WCHAR exe[1024], line[1200], text[16];
    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    DWORD code = (DWORD)-1;
    BOOL ok;
    memset(&si, 0, sizeof(si));
    si.cb = (DWORD)sizeof(si);
    if (GetModuleFileNameW(NULL, exe, 1024u) >= 1024u) return -1;
    (void)_snwprintf(text, 15u, L"%d", number);
    text[15] = 0;
    (void)_snwprintf(line, 1199u, L"\"%ls\" %hs", exe, name);
    line[1199] = 0;
    if (!SetEnvironmentVariableW(L"LNV_TEST_CHILD", text)) return -1;
    ok = CreateProcessW(exe, line, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi);
    (void)SetEnvironmentVariableW(L"LNV_TEST_CHILD", NULL);
    if (!ok) return -1;
    (void)WaitForSingleObject(pi.hProcess, INFINITE);
    (void)GetExitCodeProcess(pi.hProcess, &code);
    (void)CloseHandle(pi.hThread);
    (void)CloseHandle(pi.hProcess);
    return (int)code;
}

bool files_symlink_raw(const char *target, bool relative, const char *path)
{
    static BYTE raw[20 + 2 * sizeof(WCHAR) * 1024];
    WCHAR to[1024];
    const int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, target, -1, to, 1024) - 1;
    const USHORT bytes = (USHORT)((unsigned)n * sizeof(WCHAR));
    const DWORD tag = IO_REPARSE_TAG_SYMLINK, flags = relative ? 1u : 0u;
    DWORD done = 0u;
    USHORT head[6];
    BOOL ok;
    HANDLE h;
    int i;
    /* A real link first, because that needs a right which FSCTL_SET_REPARSE_POINT does not say it is missing. */
    if (n <= 0 || (!files_is_link(path) && !files_symlink("nothing", path, false))) return false;
    for (i = 0; i < n; ++i) to[i] = to[i] == 1 ? 0 : to[i] == 2 ? (WCHAR)0xD800 : to[i];
    head[0] = (USHORT)(12u + 2u * bytes);
    head[1] = 0u;
    head[2] = 0u;
    head[3] = bytes;
    head[4] = bytes;
    head[5] = bytes;
    memcpy(raw, &tag, 4u);
    memcpy(raw + 4, head, 12u);
    memcpy(raw + 16, &flags, 4u);
    memcpy(raw + 20, to, bytes);
    memcpy(raw + 20 + bytes, to, bytes);
    h = CreateFileW(files_wide_(path, 0), GENERIC_WRITE, 0u, NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, NULL);
    if (h == INVALID_HANDLE_VALUE) return false;
    ok = DeviceIoControl(h, FSCTL_SET_REPARSE_POINT, raw, 8u + (DWORD)head[0], NULL, 0u, &done, NULL);
    (void)CloseHandle(h);
    return ok != FALSE;
}

bool files_set_time(const char *path, int64_t unix_ns)
{
    ULARGE_INTEGER t;
    FILETIME ft;
    BOOL ok;
    HANDLE h = CreateFileW(files_wide_(path, 0), FILE_WRITE_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                           OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
    if (h == INVALID_HANDLE_VALUE) return false;
    t.QuadPart = (ULONGLONG)(unix_ns / 100 + 116444736000000000ll);
    ft.dwLowDateTime = t.LowPart;
    ft.dwHighDateTime = t.HighPart;
    ok = SetFileTime(h, NULL, NULL, &ft);
    (void)CloseHandle(h);
    return ok != FALSE;
}

bool files_set_seconds(const char *path, int64_t unix_seconds)
{
    ULARGE_INTEGER t;
    FILETIME ft, now;
    BOOL ok;
    HANDLE h = CreateFileW(files_wide_(path, 0), FILE_READ_ATTRIBUTES | FILE_WRITE_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
    if (h == INVALID_HANDLE_VALUE) return false;
    t.QuadPart = (ULONGLONG)(unix_seconds + 11644473600ll) * 10000000u;
    ft.dwLowDateTime = t.LowPart;
    ft.dwHighDateTime = t.HighPart;
    ok = SetFileTime(h, NULL, NULL, &ft) && GetFileTime(h, NULL, NULL, &now) && CompareFileTime(&ft, &now) == 0;
    (void)CloseHandle(h);
    return ok != FALSE;
}

bool files_set_size(const char *path, int64_t bytes)
{
    LARGE_INTEGER to;
    DWORD done = 0u;
    BOOL ok;
    HANDLE h = CreateFileW(files_wide_(path, 0), GENERIC_WRITE, 0u, NULL, OPEN_EXISTING, 0u, NULL);
    if (h == INVALID_HANDLE_VALUE) return false;
    to.QuadPart = bytes;
    ok = DeviceIoControl(h, FSCTL_SET_SPARSE, NULL, 0u, NULL, 0u, &done, NULL) && SetFilePointerEx(h, to, NULL, FILE_BEGIN) && SetEndOfFile(h);
    (void)CloseHandle(h);
    return ok != FALSE;
}

bool files_symlink(const char *target, const char *path, bool folder)
{
    static WCHAR to[FILES_PATH_MAX];
    size_t i;
    if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, target, -1, to, FILES_PATH_MAX) == 0) return false;
    for (i = 0u; to[i] != 0; ++i) {
        if (to[i] == L'/') to[i] = L'\\';
    }
    return CreateSymbolicLinkW(files_wide_(path, 0), to, (folder ? SYMBOLIC_LINK_FLAG_DIRECTORY : 0u) | 2u /* ..._ALLOW_UNPRIVILEGED_CREATE */) != 0;
}

bool files_junction(const char *target, const char *path)
{
    static BYTE raw[8 + 8 + 4 * sizeof(WCHAR) * (FILES_PATH_MAX + 8)];
    const WCHAR *to = files_wide_(target, 1);
    const size_t n = wcslen(to);
    DWORD tag = IO_REPARSE_TAG_MOUNT_POINT, done = 0u;
    USHORT head[6];
    BOOL ok;
    HANDLE h;
    if (n > 8000u || !files_make_dir(path)) return false;
    memset(raw, 0, sizeof(raw));
    head[0] = (USHORT)(8u + (n + 1u + n - 4u + 1u) * sizeof(WCHAR));     /* length of what follows */
    head[1] = 0u;
    head[2] = 0u;                                                       /* the name for the system: "\??\C:\..." */
    head[3] = (USHORT)(n * sizeof(WCHAR));
    head[4] = (USHORT)((n + 1u) * sizeof(WCHAR));                       /* the name to show: "C:\..." */
    head[5] = (USHORT)((n - 4u) * sizeof(WCHAR));
    memcpy(raw, &tag, 4u);
    memcpy(raw + 4, head, 12u);
    memcpy(raw + 16, to, n * sizeof(WCHAR));
    memcpy(raw + 16 + sizeof(WCHAR), L"?", sizeof(WCHAR));              /* "\\?\" -> "\??\" */
    memcpy(raw + 16 + (n + 1u) * sizeof(WCHAR), to + 4, (n - 4u) * sizeof(WCHAR));
    h = CreateFileW(files_wide_(path, 0), GENERIC_WRITE, 0u, NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, NULL);
    if (h == INVALID_HANDLE_VALUE) return false;
    ok = DeviceIoControl(h, FSCTL_SET_REPARSE_POINT, raw, 8u + (DWORD)head[0], NULL, 0u, &done, NULL);
    (void)CloseHandle(h);
    return ok != FALSE;
}

bool files_make_dir_here(const char *name) { return CreateDirectoryA(name, NULL) != FALSE; }
bool files_remove_here(const char *name) { return RemoveDirectoryA(name) != FALSE; }

int files_write_bad_names(const char *folder)
{
    static const WCHAR *const bad[] = {L"\\bad \xD800", L"\\\xDC00 bad", L"\\bad \xDC00\xD800 bad"};
    static WCHAR wide[FILES_PATH_MAX + 8];
    int made = 0;
    size_t i;
    for (i = 0u; i < 3u; ++i) {
        HANDLE h;
        const WCHAR *w = files_wide_(folder, 0);
        const size_t n = wcslen(w);
        memcpy(wide, w, n * sizeof(WCHAR));
        memcpy(wide + n, bad[i], (wcslen(bad[i]) + 1u) * sizeof(WCHAR));
        h = CreateFileW(wide, GENERIC_WRITE, 0u, NULL, CREATE_NEW, 0u, NULL);
        if (h != INVALID_HANDLE_VALUE) {
            ++made;
            (void)CloseHandle(h);
        }
    }
    return made;
}

void *files_hold(const char *path)
{
    HANDLE h = CreateFileW(files_wide_(path, 0), GENERIC_READ, 0u, NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
    return h == INVALID_HANDLE_VALUE ? NULL : h;
}

bool files_rename(const char *from, const char *to) { return MoveFileExW(files_wide_(from, 0), files_wide_(to, 1), 0u) != FALSE; }

void *files_use(const char *path)
{
    HANDLE h = CreateFileW(files_wide_(path, 0), GENERIC_WRITE | DELETE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                           OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
    return h == INVALID_HANDLE_VALUE ? NULL : h;
}

void files_release(void *held)
{
    if (held != NULL) (void)CloseHandle(held);
}

/* `kind`: the high bits of the tag; 0x20 is a link, 0x10 a folder that need not be empty. */
static bool files_mark_as_(const char *path, bool on, BYTE kind)
{
    /* A tag of nobody and an identifier made up here. */
    static const BYTE raw[8 + 16] = {0x2A, 0, 0, 0, 0, 0, 0, 0, 0x4C, 0x4E, 0x56, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13};
    BYTE copy[sizeof(raw)];
    DWORD done = 0u;
    BOOL ok;
    HANDLE h = CreateFileW(files_wide_(path, 0), GENERIC_WRITE, 0u, NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, NULL);
    if (h == INVALID_HANDLE_VALUE) return false;
    memcpy(copy, raw, sizeof(raw));
    copy[3] = kind;
    ok = DeviceIoControl(h, on ? FSCTL_SET_REPARSE_POINT : FSCTL_DELETE_REPARSE_POINT, copy, (DWORD)sizeof(copy), NULL, 0u, &done, NULL);
    (void)CloseHandle(h);
    return ok != FALSE;
}

bool files_mark(const char *path, bool on) { return files_mark_as_(path, on, 0x10u); }
bool files_mark_link(const char *path, bool on) { return files_mark_as_(path, on, 0x20u); }

/* `at` is the end of the path in `wide`, which has room for one more name. */
static bool files_remove_wide_(WCHAR *wide, size_t at)
{
    WIN32_FIND_DATAW fd;
    HANDLE h;
    const DWORD attrs = GetFileAttributesW(wide);
    if (attrs == INVALID_FILE_ATTRIBUTES) return false;
    if ((attrs & FILE_ATTRIBUTE_READONLY) != 0u) (void)SetFileAttributesW(wide, attrs & ~(DWORD)FILE_ATTRIBUTE_READONLY);
    if ((attrs & FILE_ATTRIBUTE_DIRECTORY) == 0u) return DeleteFileW(wide) != FALSE;
    if ((attrs & FILE_ATTRIBUTE_REPARSE_POINT) == 0u) {
        memcpy(wide + at, L"\\*", 3u * sizeof(WCHAR));
        h = FindFirstFileW(wide, &fd);
        if (h != INVALID_HANDLE_VALUE) {
            do {
                const size_t n = wcslen(fd.cFileName);
                if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0 || at + n + 4u > FILES_PATH_MAX) continue;
                memcpy(wide + at + 1u, fd.cFileName, (n + 1u) * sizeof(WCHAR));
                (void)files_remove_wide_(wide, at + 1u + n);
            } while (FindNextFileW(h, &fd));
            (void)FindClose(h);
        }
        wide[at] = 0;
    }
    return RemoveDirectoryW(wide) != FALSE;
}

bool files_remove(const char *path)
{
    static WCHAR wide[FILES_PATH_MAX + 8];
    const WCHAR *w = files_wide_(path, 0);
    const size_t n = wcslen(w);
    memcpy(wide, w, (n + 1u) * sizeof(WCHAR));
    return files_remove_wide_(wide, n);
}

int files_count(const char *path)
{
    static WCHAR wide[FILES_PATH_MAX + 8];
    const WCHAR *w = files_wide_(path, 0);
    const size_t n = wcslen(w);
    WIN32_FIND_DATAW fd;
    HANDLE h;
    int count = 0;
    memcpy(wide, w, n * sizeof(WCHAR));
    memcpy(wide + n, L"\\*", 3u * sizeof(WCHAR));
    h = FindFirstFileW(wide, &fd);
    if (h == INVALID_HANDLE_VALUE) return -1;
    do {
        if (wcscmp(fd.cFileName, L".") != 0 && wcscmp(fd.cFileName, L"..") != 0) ++count;
    } while (FindNextFileW(h, &fd));
    (void)FindClose(h);
    return count;
}

#else /* POSIX */

bool files_folder_begin(FilesFolder *f, const char *tag)
{
    (void)snprintf(f->path, sizeof(f->path), LNV_TEST_TEMP "/lnv_%s_XXXXXX", tag);
    return files_folder_made_(f, mkdtemp(f->path) != NULL);
}

/* The kernel takes 4095 bytes at once, macOS 1023: the tests stay below that. */
bool files_make_dir(const char *path) { return mkdir(path, 0700) == 0; }

bool files_write(const char *path, const void *data, size_t size)
{
    ssize_t n;
    const int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0) return false;
    n = write(fd, data, size);
    return close(fd) == 0 && n == (ssize_t)size;
}

int64_t files_read(const char *path, void *out, size_t cap)
{
    struct stat st;
    const int fd = open(path, O_RDONLY | O_CLOEXEC);
    int64_t size = -1;
    if (fd < 0) return -1;
    if (fstat(fd, &st) == 0 && read(fd, out, cap) >= 0) size = (int64_t)st.st_size;
    (void)close(fd);
    return size;
}

bool files_exists(const char *path)
{
    struct stat st;
    return lstat(path, &st) == 0;
}

bool files_is_link(const char *path)
{
    struct stat st;
    return lstat(path, &st) == 0 && S_ISLNK(st.st_mode);
}

bool files_set_read_only(const char *path, bool read_only) { return chmod(path, read_only ? 0444 : 0644) == 0; }

bool files_is_read_only(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0 && (st.st_mode & 0222u) == 0u;
}

bool files_set_hidden(const char *path)
{
    (void)path;
    return false;
}

bool files_is_hidden(const char *path)
{
    (void)path;
    return false;
}

bool files_hard_link(const char *file, const char *path) { return link(file, path) == 0; }

bool files_set_time(const char *path, int64_t unix_ns)
{
    struct timespec t[2];
    int64_t ns = unix_ns % 1000000000;
    if (ns < 0) ns += 1000000000;
    t[0].tv_sec = t[1].tv_sec = (time_t)((unix_ns - ns) / 1000000000);
    t[0].tv_nsec = t[1].tv_nsec = (long)ns;
    return utimensat(AT_FDCWD, path, t, AT_SYMLINK_NOFOLLOW) == 0;
}

bool files_set_seconds(const char *path, int64_t unix_seconds)
{
    struct timespec t[2];
    struct stat st;
    t[0].tv_sec = t[1].tv_sec = (time_t)unix_seconds;
    t[0].tv_nsec = t[1].tv_nsec = 0;
    return (int64_t)t[0].tv_sec == unix_seconds && utimensat(AT_FDCWD, path, t, AT_SYMLINK_NOFOLLOW) == 0 && lstat(path, &st) == 0 &&
           (int64_t)st.st_mtime == unix_seconds;
}

bool files_rename(const char *from, const char *to) { return rename(from, to) == 0; }

bool files_set_size(const char *path, int64_t bytes) { return (int64_t)(off_t)bytes == bytes && truncate(path, (off_t)bytes) == 0; }

bool files_symlink(const char *target, const char *path, bool folder)
{
    (void)folder;
    return symlink(target, path) == 0;
}

bool files_junction(const char *target, const char *path) { return symlink(target, path) == 0; }

bool files_make_dir_here(const char *name) { return mkdir(name, 0700) == 0; }
bool files_remove_here(const char *name) { return rmdir(name) == 0; }
bool files_make_pipe(const char *path) { return mkfifo(path, 0600) == 0; }

typedef enum FilesMay { FILES_NOT_TRIED, FILES_MAY, FILES_MAY_NOT } FilesMay;

static FilesMay files_may_(bool made, const char *what)
{
    const int error = errno;
    if (made || (error != EACCES && error != EPERM)) return FILES_MAY;
    printf("  SKIP: what needs %s; this program may not make one here: %s\n", what, strerror(error));
    return FILES_MAY_NOT;
}

bool files_can_make_pipe(const char *folder)
{
    static FilesMay may;
    char path[FILES_PATH_MAX];
    if (may == FILES_NOT_TRIED) {
        (void)snprintf(path, sizeof(path), "%s/lnv_try_pipe", folder);
        may = files_may_(files_make_pipe(path), "a pipe with a name");
        (void)unlink(path);
    }
    return may == FILES_MAY;
}

bool files_can_hard_link(const char *folder)
{
    static FilesMay may;
    char path[FILES_PATH_MAX], other[FILES_PATH_MAX];
    if (may == FILES_NOT_TRIED) {
        (void)snprintf(path, sizeof(path), "%s/lnv_try_file", folder);
        (void)snprintf(other, sizeof(other), "%s/lnv_try_link", folder);
        may = !files_write(path, "", 0u) ? FILES_MAY : files_may_(files_hard_link(path, other), "a second name for a file");
        (void)unlink(other);
        (void)unlink(path);
    }
    return may == FILES_MAY;
}

bool files_set_mode(const char *path, unsigned mode) { return chmod(path, (mode_t)mode) == 0; }
bool files_is_root(void) { return geteuid() == 0; }

unsigned files_mode(const char *path)
{
    struct stat st;
    return lstat(path, &st) == 0 ? (unsigned)(st.st_mode & 07777) : 0u;
}

int files_write_bad_names(const char *folder)
{
    static const char *const bad[] = {"bad \xFF", "\xC3", "bad \xED\xA0\x80"};
    char path[FILES_PATH_MAX];
    int made = 0;
    size_t i;
    for (i = 0u; i < 3u; ++i) {
        (void)snprintf(path, sizeof(path), "%s/%s", folder, bad[i]);
        if (files_write(path, "", 0u)) ++made;
    }
    return made;
}

static bool files_remove_at_(int parent, const char *name)
{
    struct stat st;
    if (fstatat(parent, name, &st, AT_SYMLINK_NOFOLLOW) != 0) return false;
    if (!S_ISDIR(st.st_mode)) return unlinkat(parent, name, 0) == 0;
    if (fchmodat(parent, name, 0700, 0) != 0) return false;
    {
        const int fd = openat(parent, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        DIR *d = fd >= 0 ? fdopendir(fd) : NULL;
        const struct dirent *e;
        if (d == NULL) {
            if (fd >= 0) (void)close(fd);
            return false;
        }
        while ((e = readdir(d)) != NULL) {
            if (strcmp(e->d_name, ".") != 0 && strcmp(e->d_name, "..") != 0) (void)files_remove_at_(dirfd(d), e->d_name);
        }
        (void)closedir(d);
    }
    return unlinkat(parent, name, AT_REMOVEDIR) == 0;
}

bool files_remove(const char *path) { return files_remove_at_(AT_FDCWD, path); }

int files_count(const char *path)
{
    DIR *d = opendir(path);
    const struct dirent *e;
    int count = 0;
    if (d == NULL) return -1;
    while ((e = readdir(d)) != NULL) {
        if (strcmp(e->d_name, ".") != 0 && strcmp(e->d_name, "..") != 0) ++count;
    }
    (void)closedir(d);
    return count;
}

#endif
