/*
 * Lunivect Core - making folders, renaming, deleting, and the space on a volume (RFC-0039 sections 4.5, 4.8).
 * SPDX-License-Identifier: MIT
 */
#include "lunivect/core/files.h"
#include "lunivect/core/text.h"
#include "os.h"
#include "os_path.h"

#include <string.h>

#if !defined(LNV_PLATFORM_WINDOWS)
#  include <dirent.h>
#  include <limits.h>
#  include <stdio.h>
#  if defined(LNV_PLATFORM_APPLE)
#    include <sys/mount.h>
#    include <sys/param.h>
#  else
#    include <sys/statvfs.h>
#    include <sys/syscall.h>
#  endif
#endif

/* ==== Making folders ================================================================= */

static bool files_is_folder_(const char *path)
{
    LnvFileInfo info = lnv_file_info_default();
    return lnv_fs_stat(path, LNV_FS_FOLLOW_LINKS, &info) == LNV_OK && info.type == LNV_FILE_TYPE_FOLDER;
}

static LnvResult files_make_one_(const char *path, LnvFsFlags flags)
{
    LnvOsChar_ os[LNV_OS_PATH_CHARS_];
    LnvFileInfo info = lnv_file_info_default();
    LnvResult r = lnv_os_new_path_(path, os);
    if (r != LNV_OK) return r;
#if defined(LNV_PLATFORM_WINDOWS)
    LNV_UNUSED(flags);
    if (CreateDirectoryW(os, NULL)) return LNV_OK;
    r = lnv_os_result_(GetLastError());
#else
    if (mkdir(os, (flags & LNV_FS_PRIVATE) != 0u ? 0700 : 0777) == 0) return LNV_OK;
    r = lnv_os_result_((uint32_t)errno);
#endif
    /* For the root, or on a read-only volume, the system can have another reason. */
    if (r != LNV_ERR_NOT_FOUND && lnv_fs_stat(path, 0u, &info) == LNV_OK) r = LNV_ERR_ALREADY_EXISTS;
    return r;
}

LnvResult lnv_fs_make_dir(const char *path, LnvFsFlags flags)
{
    char text[LNV_FS_MAX_PATH_BYTES + 1u];
#if defined(LNV_PLATFORM_WINDOWS)
    char norm[LNV_FS_MAX_PATH_BYTES + 1u];
    size_t root = 0u;
#endif
    const char *base = path;
    size_t len, at;
    LnvResult r;
    LNV_VERIFY_ARG(path != NULL && (flags & ~(LNV_FS_PARENTS | LNV_FS_PRIVATE)) == 0u);
    r = files_make_one_(path, flags);
    if ((flags & LNV_FS_PARENTS) == 0u || (r != LNV_ERR_NOT_FOUND && r != LNV_ERR_ALREADY_EXISTS)) return r;
#if defined(LNV_PLATFORM_WINDOWS)
    /* Collapse "b/.." lexically before walking up so missing ancestors do not materialize eliminated segments. */
    if (lnv_file_path_write_(lnv_str_from_cstr(path), true, norm, &root, &len) != LNV_OK) return r;
    if (len == 0u) norm[len++] = '.';
    norm[len] = '\0';
    base = norm;
#else
    len = strlen(path);
#endif
    at = len;
    memcpy(text, base, len + 1u);
    /* Up, to a folder that is there or can be made; */
    while (r == LNV_ERR_NOT_FOUND) {
        at = lnv_file_path_parent(lnv_str_make(text, at)).len;
        if (at == 0u) return r;
        text[at] = '\0';
        r = files_make_one_(text, flags);
    }
    /* and down again. */
    for (;;) {
        if (r == LNV_ERR_ALREADY_EXISTS && files_is_folder_(text)) r = LNV_OK;
        if (r != LNV_OK || at == len) return r;
        text[at] = base[at];
        at += strlen(text + at);
        r = files_make_one_(text, flags);
    }
}

#if defined(LNV_PLATFORM_WINDOWS)

/* ==== Renaming and deleting, Windows ================================================= */

/* This version of Windows, or the file system, does not know the request. */
static bool files_is_unknown_(DWORD error)
{
    return error == ERROR_INVALID_PARAMETER || error == ERROR_INVALID_FUNCTION || error == ERROR_NOT_SUPPORTED;
}

static HANDLE files_open_to_change_(const wchar_t *path)
{
    return CreateFileW(path, DELETE | FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING,
                       FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, NULL);
}

uint32_t lnv_os_rename_open_(void *file, const wchar_t *to, bool replace)
{
    union { FILE_RENAME_INFO info; unsigned char bytes[sizeof(FILE_RENAME_INFO) + LNV_OS_PATH_CHARS_ * sizeof(wchar_t)]; } u;
    const size_t bytes = wcslen(to) * sizeof(wchar_t);
    DWORD error;
    memset(&u.info, 0, sizeof(u.info));
    u.info.FileNameLength = (DWORD)bytes;
    memcpy(u.info.FileName, to, bytes + sizeof(wchar_t));
    /* The way of POSIX: a file that others have open can be replaced too, if they let it be deleted. */
    u.info.Flags = FILE_RENAME_FLAG_POSIX_SEMANTICS | (replace ? FILE_RENAME_FLAG_REPLACE_IF_EXISTS : 0u);
    if (SetFileInformationByHandle(file, FileRenameInfoEx, &u, (DWORD)sizeof(u))) return 0u;
    error = GetLastError();
    if (!files_is_unknown_(error)) return error;
    u.info.Flags = 0u;
    u.info.ReplaceIfExists = replace;
    return SetFileInformationByHandle(file, FileRenameInfo, &u, (DWORD)sizeof(u)) ? 0u : GetLastError();
}

LnvResult lnv_fs_rename(const char *from, const char *to, LnvFsFlags flags)
{
    wchar_t a[LNV_OS_PATH_CHARS_], b[LNV_OS_PATH_CHARS_];
    FILE_BASIC_INFO basic;
    FILE_ATTRIBUTE_TAG_INFO tag;
    DWORD error = 0u, there;
    bool replace;
    LnvResult r;
    LNV_VERIFY_ARG(from != NULL && to != NULL && (flags & ~LNV_FS_REPLACE) == 0u);
    r = lnv_os_path_(from, a);
    if (r == LNV_OK) r = lnv_os_new_path_(to, b);
    if (r != LNV_OK) return r;
    replace = flags != 0u;
    if (replace) {
        HANDLE h = files_open_to_change_(a);
        if (h == INVALID_HANDLE_VALUE || !GetFileInformationByHandleEx(h, FileBasicInfo, &basic, sizeof(basic))) {
            error = GetLastError();
        } else {
            /* A folder would replace another one that is empty. A link to a folder does not, and it may replace a file. */
            replace = (basic.FileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0u ||
                      ((basic.FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0u &&
                       GetFileInformationByHandleEx(h, FileAttributeTagInfo, &tag, sizeof(tag)) && IsReparseTagNameSurrogate(tag.ReparseTag));
            if (replace) error = lnv_os_rename_open_(h, b, true);
        }
        if (h != INVALID_HANDLE_VALUE) (void)CloseHandle(h);
    }
    if (!replace) error = MoveFileExW(a, b, 0u) ? 0u : GetLastError();
    if (error == 0u) return LNV_OK;
    r = lnv_os_result_(error);
    if (r == LNV_ERR_ACCESS_DENIED && replace) {
        there = GetFileAttributesW(b);
        if (there != INVALID_FILE_ATTRIBUTES && (there & FILE_ATTRIBUTE_DIRECTORY) != 0u) r = LNV_ERR_ALREADY_EXISTS;
    } else if (r == LNV_ERR_INVALID_ARGUMENT) {
        /* A folder that would go into itself; but the error is the same if the folder above `to` is a file. */
        wcsrchr(b, L'\\')[1] = 0;
        there = GetFileAttributesW(b);
        if (there == INVALID_FILE_ATTRIBUTES || (there & FILE_ATTRIBUTE_DIRECTORY) == 0u) r = LNV_ERR_NOT_FOUND;
    }
    return r;
}

LnvResult lnv_fs_remove(const char *path)
{
    wchar_t os[LNV_OS_PATH_CHARS_];
    FILE_DISPOSITION_INFO_EX ex;
    FILE_DISPOSITION_INFO old;
    DWORD error = 0u;
    HANDLE h;
    LnvResult r;
    LNV_VERIFY_ARG(path != NULL);
    r = lnv_os_path_(path, os);
    if (r != LNV_OK) return r;
    h = files_open_to_change_(os);
    if (h == INVALID_HANDLE_VALUE) return lnv_os_result_(GetLastError());
    /* The way of POSIX: the name is gone at once, even if others still have the file open. */
    ex.Flags = FILE_DISPOSITION_FLAG_DELETE | FILE_DISPOSITION_FLAG_POSIX_SEMANTICS;
    old.DeleteFile = TRUE;
    if (!SetFileInformationByHandle(h, FileDispositionInfoEx, &ex, (DWORD)sizeof(ex))) error = GetLastError();
    if (files_is_unknown_(error)) error = SetFileInformationByHandle(h, FileDispositionInfo, &old, (DWORD)sizeof(old)) ? 0u : GetLastError();
    (void)CloseHandle(h);
    return error == 0u ? LNV_OK : lnv_os_result_(error);
}

/* ==== Space, Windows ================================================================= */

LnvResult lnv_fs_disk_space(const char *path, uint64_t *out_available, uint64_t *out_total)
{
    wchar_t os[LNV_OS_PATH_CHARS_];
    ULARGE_INTEGER available, total;
    DWORD error = 0u;
    LnvResult r;
    LNV_VERIFY_ARG(out_available != NULL);
    *out_available = 0u;
    if (out_total != NULL) *out_total = 0u;
    LNV_VERIFY_ARG(path != NULL);
    r = lnv_os_path_(path, os);
    if (r != LNV_OK) return r;
    if (!GetDiskFreeSpaceExW(os, &available, &total, NULL)) error = GetLastError();
    if (error == ERROR_DIRECTORY) {
        /* It wants a folder: the one of the file, or of the file that a link leads to. */
        wchar_t real[LNV_OS_PATH_CHARS_];
        HANDLE h = CreateFileW(os, FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                               OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
        uint32_t n = 0u, win_err = 0u;
        LnvResult fr = LNV_ERR_IO;
        if (h != INVALID_HANDLE_VALUE) {
            fr = lnv_os_final_path_(h, real, LNV_OS_PATH_CHARS_, FILE_NAME_NORMALIZED | VOLUME_NAME_DOS, &n, &win_err);
            (void)CloseHandle(h);
        } else {
            win_err = GetLastError();
        }
        if (fr == LNV_ERR_LIMIT_EXCEEDED || fr == LNV_ERR_BUSY) return fr;
        if (fr == LNV_OK && n > 0u) {
            wchar_t *slash = wcsrchr(real, L'\\');
            if (slash != NULL) slash[1] = 0;
            error = GetDiskFreeSpaceExW(real, &available, &total, NULL) ? 0u : GetLastError();
        } else {
            error = win_err;
        }
    }
    if (error != 0u) return lnv_os_result_(error);
    *out_available = available.QuadPart;
    if (out_total != NULL) *out_total = total.QuadPart;
    return LNV_OK;
}

#else

/* ==== Renaming and deleting, POSIX =================================================== */

#define FILES_TEMP_TRIES_ 64u
#define FILES_ROOM_ (PATH_MAX - (LNV_OS_TEMP_CHARS_ - LNV_OS_PATH_CHARS_))      /* a shorter path leaves room for a temporary name */

/* What has this name itself. The answer can be old at once, so nothing that others own may depend on it. errno, or 0. */
static int files_look_(const char *path, struct stat *out) { return lstat(path, out) == 0 ? 0 : errno; }

static bool files_is_same_(const struct stat *a, const struct stat *b) { return a->st_dev == b->st_dev && a->st_ino == b->st_ino; }

/* Makes an empty file where nothing is. errno, or 0. `out`: which file that is, unless the system does not say. */
static int files_make_empty_(const char *path, struct stat *out)
{
    int fd;
    do {
        fd = open(path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    } while (fd < 0 && errno == EINTR);
    if (fd < 0) return errno;
    if (out != NULL) (void)fstat(fd, out);
    (void)close(fd);
    return 0;
}

/*
 * Deletes this name if it still belongs to `file`. Between a look and unlink() another program could save something new there,
 * which would be gone then. So the name is changed first, to one that nobody else uses, and what has that can be looked at in
 * peace. Anything else gets its name back; and so does the file (EEXIST) if this is the only name it has: `other` is the second
 * one, for file systems that do not count them. Without `other` the file must be empty, and has only this one.
 * errno, or 0; also 0 if something else had the name.
 */
static int files_unlink_if_(const char *path, const struct stat *file, const char *other)
{
    char temp[LNV_OS_TEMP_CHARS_];
    struct stat st, second;
    uint32_t i;
    int error = EEXIST;
    /* First an empty file takes that name: rename() would replace what a crash has left there, or what a program with the same
     * number writes there just now in another container. */
    for (i = 0u; i < FILES_TEMP_TRIES_ && error == EEXIST; ++i) {
        lnv_os_temp_name_(temp, path);
        error = files_make_empty_(temp, NULL);
    }
    if (error != 0) return error == EEXIST ? EBUSY : error;
    if (rename(path, temp) != 0) {
        error = errno;
        (void)unlink(temp);
        return error == ENOTDIR && files_look_(path, &st) == 0 && S_ISDIR(st.st_mode) ? 0 : error;      /* a folder has the name now */
    }
    error = files_look_(temp, &st);
    if (error == 0 && files_is_same_(&st, file)) {
        const bool spare = other == NULL ? st.st_size == 0 : st.st_nlink > 1 || (files_look_(other, &second) == 0 && files_is_same_(&second, file));
        if (spare && unlink(temp) == 0) return 0;
        error = spare ? errno : EEXIST;
    }
    /* If something even newer has the name by now, both stay. */
    if (linkat(AT_FDCWD, temp, AT_FDCWD, path, 0) == 0) (void)unlink(temp);
    else if (errno != EEXIST && files_make_empty_(path, NULL) == 0) (void)rename(temp, path);
    return error;
}

/* For a kernel or a file system without a rename that never replaces. */
static int files_rename_by_steps_(const char *from, const char *to)
{
    struct stat file, now, st;
    bool folder;
    int error = files_look_(from, &file);
    if (error != 0) return error;
    folder = S_ISDIR(file.st_mode);
    /* With a second name, if there is room for the temporary one that files_unlink_if_ needs. */
    if (!folder && strlen(from) < FILES_ROOM_ && strlen(to) < FILES_ROOM_) {
        if (linkat(AT_FDCWD, from, AT_FDCWD, to, 0) == 0) {
            /* `from` can have been something newer than `file` by then. As long as `to` has it nothing else gets its number. */
            const struct stat *linked = &file;
            error = files_look_(to, &now);
            if (error == 0) {
                if (!files_is_same_(&now, &file) && files_look_(from, &st) == 0 && files_is_same_(&st, &file)) return EEXIST;      /* no, somebody has replaced `to` */
                linked = &now;
                error = files_unlink_if_(from, &now, to);
            }
            if (error != 0) (void)files_unlink_if_(to, linked, from);
            return error;
        }
        if (errno == EEXIST || errno == EXDEV) return errno;
    }
    /* A folder, or a file system without links: something empty of the same kind takes the name, and rename() replaces that.
     * It does not replace a folder with something in it, nor one kind with the other. */
    error = !folder ? files_make_empty_(to, &file) : mkdir(to, 0700) == 0 ? 0 : errno;
    if (error != 0) return error;
    if (rename(from, to) == 0) return 0;
    error = errno;
    if (folder) (void)rmdir(to);
    else (void)files_unlink_if_(to, &file, NULL);
    return error;
}

/* Does the folder have more than one name for the file with this number? Not every file system counts them, and names in other
 * folders do not matter. "a" and "b" count whatever number it says there. Also true if the folder cannot be read. */
static bool files_has_more_names_(const char *folder, ino_t file, const char *a, const char *b)
{
    DIR *const stream = opendir(folder);
    const struct dirent *e;
    int names = 0;
    if (stream == NULL) return true;
    errno = 0;
    while (names < 2 && (e = readdir(stream)) != NULL) {
        names += e->d_ino == file || strcmp(e->d_name, a) == 0 || strcmp(e->d_name, b) == 0;
        errno = 0;
    }
    if (errno != 0) names = 2;
    (void)closedir(stream);
    return names > 1;
}

/* Are these one name of one file, perhaps in other letters where those do not matter? (Two links to a file are two names.)
 * Then `out` is the name of `from` in the folder of `to`, by the path of `to`. */
static bool files_is_one_name_(const char *from, const char *to, char *out)
{
    const char *name = strrchr(from, '/'), *last = strrchr(to, '/');
    const size_t from_folder = name != NULL ? (size_t)(name + 1 - from) : 0u;
    const size_t folder = last != NULL ? (size_t)(last + 1 - to) : 0u;
    char from_dir[LNV_OS_PATH_CHARS_];
    struct stat a, b, c, da, db;
    size_t len;
    name = name != NULL ? name + 1 : from;
    len = strlen(name);
    if (folder + len >= LNV_OS_PATH_CHARS_ || from_folder >= LNV_OS_PATH_CHARS_) return false;
    if (files_look_(from, &a) != 0 || files_look_(to, &b) != 0 || !files_is_same_(&a, &b)) return false;
    if (from_folder > 0u) memcpy(from_dir, from, from_folder);
    from_dir[from_folder] = '\0';
    memcpy(out, to, folder);
    out[folder] = '\0';
    /* Hard links in different directories are distinct entries even when they share a basename (KI-2106). */
    if (stat(from_folder != 0u ? from_dir : ".", &da) != 0 || stat(folder != 0u ? out : ".", &db) != 0 || !files_is_same_(&da, &db)) return false;
    /* Not in other letters either: then there is nothing to do, and other names of the file do not matter. */
    if (!S_ISDIR(b.st_mode) && strcmp(name, to + folder) != 0 && files_has_more_names_(folder != 0u ? out : ".", b.st_ino, name, to + folder)) return false;
    memcpy(out + folder, name, len + 1u);
    /* Looked at once more: a second name that somebody has deleted just before is not in the folder. */
    return files_look_(to, &b) == 0 && files_look_(out, &c) == 0 && files_is_same_(&a, &b) && files_is_same_(&b, &c);
}

int lnv_os_rename_new_(const char *from, const char *to)
{
    char old[LNV_OS_PATH_CHARS_];
    int error = ENOSYS;
#if defined(LNV_PLATFORM_APPLE)
    if (renamex_np(from, to, RENAME_EXCL) == 0) return 0;
    error = errno;
#elif defined(SYS_renameat2)
    if (syscall(SYS_renameat2, AT_FDCWD, from, AT_FDCWD, to, 1u /* RENAME_NOREPLACE */) == 0) return 0;
    error = errno;
#endif
    /* EINVAL also means a folder that would go into itself. Then rename() says so again. */
    if (error == ENOSYS || error == EINVAL || error == ENOTSUP) error = files_rename_by_steps_(from, to);
    if (error != EEXIST || !files_is_one_name_(from, to, old)) return error;
    /* Both are names in one folder where they mean the same. So whatever others put there meanwhile, and wherever a link in
     * `from` leads by now: nothing is replaced. */
    return rename(old, to) == 0 ? 0 : errno;
}

LnvResult lnv_fs_rename(const char *from, const char *to, LnvFsFlags flags)
{
    char a[LNV_OS_PATH_CHARS_], b[LNV_OS_PATH_CHARS_];
    struct stat st;
    int error;
    LnvResult r;
    LNV_VERIFY_ARG(from != NULL && to != NULL && (flags & ~LNV_FS_REPLACE) == 0u);
    r = lnv_os_path_(from, a);
    if (r == LNV_OK) r = lnv_os_new_path_(to, b);
    if (r != LNV_OK) return r;
    /* rename() would replace a folder that is empty with another one. That is all that can happen if a folder takes the place of
     * the file after this: neither replaces the other, and no folder replaces one with something in it. */
    error = flags != 0u ? files_look_(a, &st) : 0;
    if (error == 0) error = flags == 0u || S_ISDIR(st.st_mode) ? lnv_os_rename_new_(a, b) : rename(a, b) == 0 ? 0 : errno;
    if (error == 0) return LNV_OK;
    /* The second is for the folder that the file is in. */
    return error == EISDIR || error == ENOTEMPTY ? LNV_ERR_ALREADY_EXISTS : lnv_os_result_((uint32_t)error);
}

LnvResult lnv_fs_remove(const char *path)
{
    char os[LNV_OS_PATH_CHARS_];
    int error;
    LnvResult r;
    LNV_VERIFY_ARG(path != NULL);
    r = lnv_os_path_(path, os);
    if (r != LNV_OK) return r;
    if (unlink(os) == 0) return LNV_OK;
    error = errno;
    if (error == EISDIR || error == EPERM) {        /* a folder: the first on Linux, the second elsewhere */
        if (rmdir(os) == 0) return LNV_OK;
        if (errno != ENOTDIR) error = errno == EEXIST ? ENOTEMPTY : errno;
    }
    return lnv_os_result_((uint32_t)error);
}

/* ==== Space, POSIX =================================================================== */

LnvResult lnv_fs_disk_space(const char *path, uint64_t *out_available, uint64_t *out_total)
{
    char os[LNV_OS_PATH_CHARS_];
#if defined(LNV_PLATFORM_APPLE)
    struct statfs st;       /* statvfs counts with 32 bits there */
#else
    struct statvfs st;
#endif
    uint64_t block;
    int failed;
    LnvResult r;
    LNV_VERIFY_ARG(out_available != NULL);
    *out_available = 0u;
    if (out_total != NULL) *out_total = 0u;
    LNV_VERIFY_ARG(path != NULL);
    r = lnv_os_path_(path, os);
    if (r != LNV_OK) return r;
    do {
#if defined(LNV_PLATFORM_APPLE)
        failed = statfs(os, &st);
        block = (uint64_t)st.f_bsize;
#else
        failed = statvfs(os, &st);
        block = (uint64_t)st.f_frsize;
#endif
    } while (failed != 0 && errno == EINTR);
    if (failed != 0) return lnv_os_result_((uint32_t)errno);
    *out_available = (uint64_t)st.f_bavail * block;
    if (out_total != NULL) *out_total = (uint64_t)st.f_blocks * block;
    return LNV_OK;
}

#endif

LnvResult lnv_fs_current_dir(LnvStrBuf *out)
{
    char text[LNV_FS_MAX_PATH_BYTES + 1u];
    size_t len = 0u;
    LnvResult r;
    LNV_VERIFY_ARG(out != NULL);
    lnv_strbuf_clear(out);
    r = lnv_os_current_dir_(text, &len);
    return r == LNV_OK ? lnv_strbuf_append(out, lnv_str_make(text, len)) : r;
}
