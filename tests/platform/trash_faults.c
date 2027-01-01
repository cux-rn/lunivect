/*
 * Lunivect - tests: lnv_move_to_trash once more, with system calls that fail when they are told to, and with a guard.
 * SPDX-License-Identifier: MIT
 */
#if defined(__linux__) && !defined(_GNU_SOURCE)
#  define _GNU_SOURCE 1
#endif
#include "trash_faults.h"

#include "../../src/core/os.h"
#include "../../src/core/os_path.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

TrashFaults trash_faults;

void trash_faults_reset(int fail_at, uint32_t error)
{
    memset(&trash_faults, 0, sizeof(trash_faults));
    trash_faults.fail_at = fail_at;
    trash_faults.error = error;
}

#if defined(_WIN32) || (defined(__linux__) && !defined(__ANDROID__))

#  if defined(_WIN32)
#    define FAULTY_SET_ERROR_(e) SetLastError((DWORD)(e))
#    define FAULTY_MAY_BE_0_ "RecycleItem"
#  else
#    define FAULTY_SET_ERROR_(e) (errno = (int)(e))
#    define FAULTY_MAY_BE_0_ "write"
#  endif

/* Counts, tells the test, and says whether this call shall fail. */
static bool faulty_now_(const char *name)
{
    ++trash_faults.calls;
    if (trash_faults.before != NULL) trash_faults.before(trash_faults.calls, name);
    if (trash_faults.calls == trash_faults.fail_at && (trash_faults.error != 0u || strcmp(name, FAULTY_MAY_BE_0_) == 0)) {
        FAULTY_SET_ERROR_(trash_faults.error);
        trash_faults.failed = name;
        return true;
    }
    return false;
}

#endif

#if defined(__linux__) && !defined(__ANDROID__)

static bool faulty_is_below_(const char *path, const char *folder)
{
    const size_t n = strlen(folder);
    return n > 0u && strncmp(path, folder, n) == 0 && (path[n] == '/' || path[n] == '\0');
}

/* Only what is in the folder of the test may be changed. The folders in the path are looked up without links. */
static void guard_(const char *path, const char *call)
{
    char folder[4400], real[4400];      /* PATH_MAX is 4096 */
    char *slash;
    (void)snprintf(folder, sizeof(folder), "%s", path);
    slash = strrchr(folder, '/');
    if (slash != NULL && slash != folder) {
        *slash = '\0';
        while (realpath(folder, real) == NULL && (slash = strrchr(folder, '/')) != NULL && slash != folder) *slash = '\0';
        if (path[0] == '/' && slash != NULL && strstr(path, "/../") == NULL) {
            if (trash_faults.in_jail || faulty_is_below_(real, files_folder_now)) return;
        }
    } else if (trash_faults.in_jail && path[0] == '/') {
        return;
    }
    fprintf(stderr, "\ntrash_guard: stopped in front of %s: %s\n", call, path);
    _exit(TRASH_GUARD_EXIT);
}

static int faulty_mkdir_(const char *path, mode_t mode)
{
    guard_(path, "mkdir");
    return faulty_now_("mkdir") ? -1 : mkdir(path, mode);
}

static int faulty_open_(const char *path, int flags, ...)
{
    va_list args;
    mode_t mode;
    const char *const name = strrchr(path, '/') + 1;
    int fd;
    va_start(args, flags);
    mode = (mode_t)va_arg(args, int);
    va_end(args);
    guard_(path, "open");
    if (faulty_now_("open")) return -1;
    if (trash_faults.short_names > 0u && strlen(name) > trash_faults.short_names) {
        errno = ENAMETOOLONG;
        return -1;
    }
    fd = open(path, flags, mode);
    if (fd >= 0) ++trash_faults.open;
    return fd;
}

static ssize_t faulty_write_(int fd, const void *data, size_t size)
{
    if (faulty_now_("write")) return trash_faults.error == 0u ? 0 : -1;
    return write(fd, data, size > 50u ? 50u : size);        /* not all of it at once */
}

static int faulty_close_(int fd)
{
    const bool fails = faulty_now_("close");
    const int error = errno;
    --trash_faults.open;
    if (close(fd) == 0 && !fails) return 0;
    if (fails) errno = error;
    return -1;
}

static int faulty_unlink_(const char *path)
{
    guard_(path, "unlink");
    return faulty_now_("unlink") ? -1 : unlink(path);
}

/* As if everything below `volume` were on another one, and as if the folders of a trash belonged to somebody else. */
static int faulty_look_(const char *path, struct stat *st, bool follows)
{
    const size_t n = strlen(path);
    const bool is_shared = n >= 7u && strcmp(path + n - 7u, "/.Trash") == 0;
    if (faulty_now_(follows ? "stat" : "lstat")) return -1;
    if ((follows ? stat(path, st) : lstat(path, st)) != 0) return -1;
    if (trash_faults.volume != NULL) {
        char resolved[4400];
        const char *const target = follows && realpath(path, resolved) != NULL ? resolved : path;
        if (faulty_is_below_(target, trash_faults.volume)) {
            st->st_dev += 1000u;
            if (trash_faults.no_modes) st->st_mode |= 0777u;
        }
    }
    if (trash_faults.others && strstr(path, "/.Trash") != NULL) st->st_uid += 1u;
    if (trash_faults.shared_other && is_shared) st->st_uid = getuid() == 0u ? 1u : getuid() + 1u;
    if (trash_faults.shared_root && is_shared) st->st_uid = 0u;
    return 0;
}

static char *faulty_realpath_(const char *path, char *out)
{
    return faulty_now_("realpath") ? NULL : realpath(path, out);
}

static int faulty_access_(const char *path, int mode)
{
    LNV_UNUSED(path);
    LNV_UNUSED(mode);
    return trash_faults.flatpak ? 0 : -1;
}

static LnvResult faulty_make_dir_(const char *path, LnvFsFlags flags)
{
    guard_(path, "lnv_fs_make_dir");
    return faulty_now_("lnv_fs_make_dir") ? lnv_os_result_((uint32_t)errno) : lnv_fs_make_dir(path, flags);
}

static int faulty_rename_new_(const char *from, const char *to)
{
    guard_(from, "rename, from");
    guard_(to, "rename, to");
    if (faulty_now_("rename")) return errno;
    if (trash_faults.volume != NULL && faulty_is_below_(from, trash_faults.volume) != faulty_is_below_(to, trash_faults.volume)) return EXDEV;
    if (trash_faults.rename_moved) {
        const int r = lnv_os_rename_new_(from, to);
        return r == 0 ? EIO : r;
    }
    return lnv_os_rename_new_(from, to);
}

#define TRASH_PORTAL_TIMEOUT_MS_ (trash_faults.portal_timeout_ms > 0 ? trash_faults.portal_timeout_ms : 5000)
#define lnv_trash_ faulty_trash_
#define mkdir(path, mode) faulty_mkdir_(path, mode)
#define open(path, flags, mode) faulty_open_(path, flags, mode)
#define write(fd, data, size) faulty_write_(fd, data, size)
#define close(fd) faulty_close_(fd)
#define unlink(path) faulty_unlink_(path)
#define stat(path, st) faulty_look_(path, st, true)
#define lstat(path, st) faulty_look_(path, st, false)
#define realpath(path, out) faulty_realpath_(path, out)
#define access(path, mode) faulty_access_(path, mode)
#define lnv_fs_make_dir(path, flags) faulty_make_dir_(path, flags)
#define lnv_os_rename_new_(from, to) faulty_rename_new_(from, to)
#include "../../src/platform/trash_linux.c"

#define lnv_move_to_trash faulty_trash
#include "../../src/platform/trash.c"

#endif

#if defined(_WIN32)

#include "lunivect/core/files.h"
#include "lunivect/core/text.h"
#include "lunivect/core/thread.h"

#include <objbase.h>
#include <sherrors.h>
#include <shlobj.h>

static bool faulty_is_in_(const char *path, const char *folder)
{
    const size_t n = strlen(folder);
    return n >= 10u && strncmp(path, folder, n) == 0 && path[n] == '/' && strstr(path, "/../") == NULL;
}

/* files_folder_now with long names instead of "RUNNER~1". */
static void faulty_long_folder_(char *out, int cap)
{
    wchar_t given[500], full[500];
    char *p;
    out[0] = '\0';
    if (MultiByteToWideChar(CP_UTF8, 0, files_folder_now, -1, given, 500) <= 0) return;
    if (GetLongPathNameW(given, full, 500u) - 1u >= 499u || WideCharToMultiByte(CP_UTF8, 0, full, -1, out, cap, NULL, NULL) <= 0) out[0] = '\0';
    for (p = out; *p != '\0'; ++p) {
        if (*p == '\\') *p = '/';
    }
}

/* The shell gets nothing to see that is not below the folder of the test. */
static HRESULT faulty_parse_(const wchar_t *path, IBindCtx *bind, REFIID id, void **out)
{
    char text[3u * LNV_OS_PATH_CHARS_], folder[1500];
    char *p;
    faulty_long_folder_(folder, (int)sizeof(folder));
    if (WideCharToMultiByte(CP_UTF8, 0, path, -1, text, (int)sizeof(text), NULL, NULL) <= 0) text[0] = '\0';
    for (p = text; *p != '\0'; ++p) {
        if (*p == '\\') *p = '/';
    }
    if (!faulty_is_in_(text, files_folder_now) && !faulty_is_in_(text, folder)) {
        fprintf(stderr, "\ntrash_guard: stopped in front of the shell: %s\n", text);
        (void)fflush(stderr);
        ExitProcess(TRASH_GUARD_EXIT);
    }
    return faulty_now_("SHCreateItemFromParsingName") ? (HRESULT)trash_faults.error : SHCreateItemFromParsingName(path, bind, id, out);
}

static HRESULT faulty_init_(void *reserved, DWORD flags)
{
    return faulty_now_("CoInitializeEx") ? (HRESULT)trash_faults.error : CoInitializeEx(reserved, flags);
}

static HANDLE faulty_open_folder_(const wchar_t *path, DWORD access, DWORD share, SECURITY_ATTRIBUTES *security, DWORD how, DWORD flags, HANDLE like)
{
    return faulty_now_("CreateFileW") ? INVALID_HANDLE_VALUE : CreateFileW(path, access, share, security, how, flags, like);
}

static DWORD faulty_final_(HANDLE file, wchar_t *path, DWORD cap, DWORD flags)
{
    return faulty_now_("GetFinalPathNameByHandleW") ? 0u : GetFinalPathNameByHandleW(file, path, cap, flags);
}

static LSTATUS faulty_setting_(HKEY root, const wchar_t *key, const wchar_t *name, DWORD flags, DWORD *type, void *data, DWORD *size)
{
    const int which = wcscmp(name, L"NukeOnDelete") == 0 ? 1 : wcscmp(name, L"NoRecycleFiles") != 0 ? 0 : root == HKEY_CURRENT_USER ? 2 : 3;
    if (trash_faults.off < 0) return ERROR_FILE_NOT_FOUND;
    if (which > 0 && which == trash_faults.off) {
        *(DWORD *)data = 1u;
        return ERROR_SUCCESS;
    }
    return RegGetValueW(root, key, name, flags, type, data, size);
}

static UINT faulty_drive_type_(const wchar_t *root)
{
    if (root != NULL) (void)wcsncpy_s(trash_faults.drive_root, LNV_ARRAY_COUNT(trash_faults.drive_root), root, _TRUNCATE);
    if (trash_faults.removable) return DRIVE_REMOVABLE;
    return GetDriveTypeW(root);
}

static LnvResult faulty_stat_(const char *path, LnvFsFlags flags, LnvFileInfo *info)
{
    return faulty_now_("lnv_fs_stat") ? LNV_ERR_IO : lnv_fs_stat(path, flags, info);
}

static LnvResult faulty_thread_(const LnvAllocator *allocator, LnvThreadFn fn, void *user, const char *name, LnvThread **out)
{
    return faulty_now_("lnv_thread_create") ? (trash_faults.error == (uint32_t)E_OUTOFMEMORY ? LNV_ERR_OUT_OF_MEMORY : LNV_ERR_UNSUPPORTED)
                                            : lnv_thread_create(allocator, fn, user, name, out);
}

#define lnv_trash_ faulty_trash_
#define SHCreateItemFromParsingName(path, bind, id, out) faulty_parse_(path, bind, id, out)
#define CoInitializeEx(reserved, flags) faulty_init_(reserved, flags)
#define CreateFileW(path, access, share, security, how, flags, like) faulty_open_folder_(path, access, share, security, how, flags, like)
#define GetFinalPathNameByHandleW(file, path, cap, flags) faulty_final_(file, path, cap, flags)
#define GetDriveTypeW(root) faulty_drive_type_(root)
#define RegGetValueW(root, key, name, flags, type, data, size) faulty_setting_(root, key, name, flags, type, data, size)
#define lnv_fs_stat(path, flags, info) faulty_stat_(path, flags, info)
#define lnv_thread_create(allocator, fn, user, name, out) faulty_thread_(allocator, fn, user, name, out)
#define TRASH_CALL_(object, method, ...) (faulty_now_(#method) ? (HRESULT)trash_faults.error : (object)->lpVtbl->method((object), __VA_ARGS__))
#include "../../src/platform/trash_win32.c"
#define lnv_move_to_trash faulty_trash
#include "../../src/platform/trash.c"

#endif
