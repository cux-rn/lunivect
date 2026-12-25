/*
 * Lunivect Core - information about files, and the contents of folders (RFC-0039 sections 4.3, 4.4).
 * SPDX-License-Identifier: MIT
 */
#include "lunivect/core/files.h"
#include "lunivect/core/text.h"
#include "os.h"
#include "os_path.h"

#include <string.h>

#if !defined(LNV_PLATFORM_WINDOWS)
#  include <dirent.h>
#endif

#define FILES_INFO_MIN_SIZE_ ((uint32_t)LNV_SIZE_THROUGH(LnvFileInfo, id))
#define FILES_NS_PER_S_ 1000000000

/* As much of `full` as the caller has room for; nothing but zeros after a failure. */
static LnvResult files_give_(LnvFileInfo *out, LnvFileInfo *full, LnvResult r)
{
    const uint32_t size = out->size < (uint32_t)sizeof(*full) ? out->size : (uint32_t)sizeof(*full);
    if (r != LNV_OK) memset(full, 0, sizeof(*full));
    full->size = size;
    memcpy(out, full, size);
    return r;
}

static bool files_is_dots_(const LnvOsChar_ *name, size_t len)
{
    return len > 0u && len <= 2u && name[0] == '.' && name[len - 1u] == '.';
}

#if defined(LNV_PLATFORM_WINDOWS)

#define FILES_BUFFER_BYTES_ 65536u          /* network folders do not take more at once */
#define FILES_NAME_BYTES_ 1024u             /* a name has at most 255 UTF-16 units */
#define FILES_1970_ 116444736000000000      /* in 100 ns since 1601 */

struct LnvDir {
    const LnvAllocator *allocator;
    HANDLE handle;
    uint64_t volume;
    uint64_t skipped;
    const FILE_FULL_DIR_INFO *current;      /* the entry that was returned last; FILE_ID_EXTD_DIR_INFO starts the same way */
    size_t next;                            /* place of the next one in `buffer`; FILES_BUFFER_BYTES_: read more first */
    bool has_volume, has_ids, begun, ended;
    char name[FILES_NAME_BYTES_];
    uint64_t buffer[FILES_BUFFER_BYTES_ / 8u];
};

static HANDLE files_open_(const wchar_t *path, DWORD access, bool follow)
{
    return CreateFileW(path, access, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING,
                       FILE_FLAG_BACKUP_SEMANTICS | (follow ? 0u : FILE_FLAG_OPEN_REPARSE_POINT), NULL);
}

/* Not every reparse point is a link: files that are in the cloud, or compressed, are one too. */
static LnvFileType files_type_(DWORD attributes, DWORD tag)
{
    if ((attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0u && IsReparseTagNameSurrogate(tag)) return LNV_FILE_TYPE_LINK;
    return (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0u ? LNV_FILE_TYPE_FOLDER : LNV_FILE_TYPE_FILE;
}

static void files_fill_(LnvFileInfo *info, DWORD attributes, DWORD tag, uint64_t bytes, uint32_t time_high, uint32_t time_low)
{
    const int64_t time = (int64_t)(((uint64_t)time_high << 32) | time_low);
    info->type = files_type_(attributes, tag);
    if ((attributes & FILE_ATTRIBUTE_READONLY) != 0u && (attributes & FILE_ATTRIBUTE_DIRECTORY) == 0u) info->attributes |= LNV_FILE_ATTR_READ_ONLY;
    if ((attributes & FILE_ATTRIBUTE_HIDDEN) != 0u) info->attributes |= LNV_FILE_ATTR_HIDDEN;
    if (info->type == LNV_FILE_TYPE_FILE) info->byte_size = bytes;
    if (time > FILES_1970_ + INT64_MAX / 100) info->modified_ns = INT64_MAX;
    else if (time < FILES_1970_ - INT64_MAX / 100) info->modified_ns = INT64_MIN;
    else info->modified_ns = (time - FILES_1970_) * 100;
}

/* All zeros: the file system has no ids. All ones: not for this file (MS-FSCC 2.1.9, 2.1.10). */
static void files_fill_id_(LnvFileInfo *info, uint64_t volume, const FILE_ID_128 *id)
{
    uint64_t part[2];
    memcpy(part, id, sizeof(part));
    if (part[0] == part[1] && (part[0] == 0u || part[0] == UINT64_MAX)) return;
    info->attributes |= LNV_FILE_ATTR_HAS_ID;
    info->id.volume = volume;
    info->id.file[0] = part[0];
    info->id.file[1] = part[1];
}

static LnvResult files_handle_info_(HANDLE h, LnvFileInfo *info, bool *out_reparse)
{
    BY_HANDLE_FILE_INFORMATION b;
    FILE_ATTRIBUTE_TAG_INFO t;
    FILE_ID_INFO id;
    memset(info, 0, sizeof(*info));
    t.ReparseTag = 0u;
    *out_reparse = false;
    if (!GetFileInformationByHandle(h, &b) ||
        ((b.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0u && !GetFileInformationByHandleEx(h, FileAttributeTagInfo, &t, sizeof(t)))) {
        return lnv_os_result_(GetLastError());
    }
    *out_reparse = (b.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0u;
    files_fill_(info, b.dwFileAttributes, t.ReparseTag, ((uint64_t)b.nFileSizeHigh << 32) | b.nFileSizeLow,
                b.ftLastWriteTime.dwHighDateTime, b.ftLastWriteTime.dwLowDateTime);
    if (GetFileInformationByHandleEx(h, FileIdInfo, &id, sizeof(id))) files_fill_id_(info, id.VolumeSerialNumber, &id.FileId);
    return LNV_OK;
}

static LnvResult files_path_info_(const wchar_t *path, bool follow, LnvFileInfo *info)
{
    LnvResult r;
    bool reparse;
    HANDLE h = files_open_(path, FILE_READ_ATTRIBUTES, follow);
    if (h == INVALID_HANDLE_VALUE) {
        /* Nobody can open pagefile.sys and swapfile.sys, and not everybody every other file, but the folder they are in knows
         * about them. */
        const DWORD error = GetLastError();
        WIN32_FIND_DATAW fd;
        if (error == ERROR_DIRECTORY) return LNV_ERR_NOT_FOUND;     /* a junction that leads to a file */
        if (error != ERROR_SHARING_VIOLATION && error != ERROR_ACCESS_DENIED) return lnv_os_result_(error);
        /* The folder would tell about the link; and about the first name that fits, if this one has placeholders. */
        if (follow || wcspbrk(path + 4, L"*?<>\"") != NULL) return LNV_ERR_ACCESS_DENIED;
        h = FindFirstFileExW(path, FindExInfoBasic, &fd, FindExSearchNameMatch, NULL, 0u);
        if (h == INVALID_HANDLE_VALUE) return LNV_ERR_ACCESS_DENIED;
        (void)FindClose(h);
        memset(info, 0, sizeof(*info));
        files_fill_(info, fd.dwFileAttributes, fd.dwReserved0, ((uint64_t)fd.nFileSizeHigh << 32) | fd.nFileSizeLow,
                    fd.ftLastWriteTime.dwHighDateTime, fd.ftLastWriteTime.dwLowDateTime);
        return LNV_OK;
    }
    r = files_handle_info_(h, info, &reparse);
    (void)CloseHandle(h);
    return r;
}

/* First what is there itself: the folder also tells about files that nobody here may open, but not about what a link leads to. */
static LnvResult files_info_(const wchar_t *path, bool follow, LnvFileInfo *info)
{
    const LnvResult r = files_path_info_(path, false, info);
    return r == LNV_OK && follow && info->type == LNV_FILE_TYPE_LINK ? files_path_info_(path, true, info) : r;
}

LnvResult lnv_fs_stat(const char *path, LnvFsFlags flags, LnvFileInfo *info)
{
    wchar_t os[LNV_OS_PATH_CHARS_];
    LnvFileInfo full;
    LnvResult r;
    LNV_VERIFY_ARG(info != NULL && info->size >= FILES_INFO_MIN_SIZE_);
    (void)files_give_(info, &full, LNV_ERR_IO);
    LNV_VERIFY_ARG(path != NULL && (flags & ~LNV_FS_FOLLOW_LINKS) == 0u);
    r = lnv_os_path_(path, os);
    if (r == LNV_OK) r = files_info_(os, flags != 0u, &full);
    return files_give_(info, &full, r);
}

/* The folder at `path`, opened for listing, and what it is. */
static LnvResult files_open_folder_(const wchar_t *path, bool follow, HANDLE *out, LnvFileInfo *info)
{
    HANDLE h = files_open_(path, FILE_LIST_DIRECTORY, follow);
    LnvResult r;
    bool reparse = false;
    if (h == INVALID_HANDLE_VALUE) {
        r = lnv_os_result_(GetLastError());
        /* A file that is in use, or that this user may not read: then it matters more that it is no folder. */
        if ((r == LNV_ERR_BUSY || r == LNV_ERR_ACCESS_DENIED) && files_info_(path, follow, info) == LNV_OK &&
            info->type != LNV_FILE_TYPE_FOLDER) r = LNV_ERR_PRECONDITION;
        return r;
    }
    r = files_handle_info_(h, info, &reparse);
    if (r == LNV_OK && info->type != LNV_FILE_TYPE_FOLDER) r = LNV_ERR_PRECONDITION;
    if (r != LNV_OK) {
        (void)CloseHandle(h);
        return r;
    }
    if (reparse && !follow) {
        /* A folder in the cloud. The driver that knows what belongs into it may only look at folders that are opened without
         * FILE_FLAG_OPEN_REPARSE_POINT, so do that, if it still is the same folder. */
        HANDLE again = files_open_(path, FILE_LIST_DIRECTORY, true);
        LnvFileInfo other;
        if (again != INVALID_HANDLE_VALUE) {
            const bool same = files_handle_info_(again, &other, &reparse) == LNV_OK && (info->attributes & LNV_FILE_ATTR_HAS_ID) != 0u &&
                              memcmp(&other.id, &info->id, sizeof(other.id)) == 0;
            (void)CloseHandle(same ? h : again);
            if (same) h = again;
        }
    }
    *out = h;
    return LNV_OK;
}

LnvResult lnv_dir_open(const LnvAllocator *allocator, const char *path, LnvFsFlags flags, LnvDir **out_dir)
{
    wchar_t os[LNV_OS_PATH_CHARS_];
    LnvFileInfo info = lnv_file_info_default();
    LnvDir *dir;
    HANDLE h = INVALID_HANDLE_VALUE;
    LnvResult r;
    LNV_VERIFY_ARG(out_dir != NULL);
    *out_dir = NULL;
    LNV_VERIFY_ARG(path != NULL && (flags & ~LNV_FS_FOLLOW_LINKS) == 0u);
    LNV_VERIFY_ARG(allocator == NULL || (allocator->size >= LNV_ALLOCATOR_SIZE_1_0 && allocator->alloc != NULL && allocator->free != NULL));
    r = lnv_os_path_(path, os);
    if (r == LNV_OK) r = files_open_folder_(os, flags != 0u, &h, &info);
    if (r != LNV_OK) return r;
    if (allocator == NULL) allocator = lnv_default_allocator();
    dir = (LnvDir *)lnv_alloc(allocator, sizeof(*dir), LNV_ALIGNOF(LnvDir));
    if (dir == NULL) {
        (void)CloseHandle(h);
        return LNV_ERR_OUT_OF_MEMORY;
    }
    memset(dir, 0, offsetof(LnvDir, name));
    dir->allocator = allocator;
    dir->handle = h;
    dir->next = FILES_BUFFER_BYTES_;
    dir->has_volume = (info.attributes & LNV_FILE_ATTR_HAS_ID) != 0u;
    dir->volume = info.id.volume;
    dir->has_ids = true;
    *out_dir = dir;
    return LNV_OK;
}

/* The next part of the folder; at the end sets `ended`. */
static LnvResult files_read_(LnvDir *dir)
{
    for (;;) {
        DWORD error;
        if (GetFileInformationByHandleEx(dir->handle, dir->has_ids ? FileIdExtdDirectoryInfo : FileFullDirectoryInfo, dir->buffer,
                                         FILES_BUFFER_BYTES_)) {
            dir->begun = true;
            dir->next = 0u;
            return LNV_OK;
        }
        error = GetLastError();
        if (error == ERROR_NO_MORE_FILES || error == ERROR_FILE_NOT_FOUND) {     /* the second: the root of an empty volume */
            dir->ended = true;
            return LNV_OK;
        }
        if (dir->begun || !dir->has_ids) return lnv_os_result_(error);
        dir->has_ids = false;       /* not every network folder can tell the ids */
    }
}

LnvResult lnv_dir_next(LnvDir *dir, LnvDirEntry *entry)
{
    LNV_VERIFY_ARG(dir != NULL && entry != NULL);
    memset(entry, 0, sizeof(*entry));
    dir->current = NULL;
    for (;;) {
        const FILE_FULL_DIR_INFO *e;
        const FILE_ID_EXTD_DIR_INFO *x;
        const wchar_t *name;
        size_t units, len = 0u;
        if (dir->next == FILES_BUFFER_BYTES_) {
            const LnvResult r = dir->ended ? LNV_OK : files_read_(dir);
            if (r != LNV_OK || dir->ended) return r;
        }
        e = (const FILE_FULL_DIR_INFO *)(const void *)((const unsigned char *)dir->buffer + dir->next);
        x = (const FILE_ID_EXTD_DIR_INFO *)(const void *)e;
        dir->next = e->NextEntryOffset != 0u ? dir->next + e->NextEntryOffset : FILES_BUFFER_BYTES_;
        name = dir->has_ids ? x->FileName : e->FileName;
        units = e->FileNameLength / sizeof(wchar_t);
        if (files_is_dots_(name, units)) continue;
        if (lnv_utf16_to_utf8((const uint16_t *)name, units, dir->name, FILES_NAME_BYTES_ - 1u, &len) != LNV_OK) {
            ++dir->skipped;
            continue;
        }
        dir->name[len] = '\0';
        dir->current = e;
        entry->name = dir->name;
        entry->name_len = len;
        entry->type = files_type_(e->FileAttributes, dir->has_ids ? x->ReparsePointTag : e->EaSize);
        return LNV_OK;
    }
}

LnvResult lnv_dir_entry_info(LnvDir *dir, LnvFileInfo *info)
{
    LnvFileInfo full;
    const FILE_FULL_DIR_INFO *e;
    LNV_VERIFY_ARG(info != NULL && info->size >= FILES_INFO_MIN_SIZE_);
    (void)files_give_(info, &full, LNV_ERR_IO);
    LNV_VERIFY_ARG(dir != NULL);
    e = dir->current;
    if (e == NULL) return LNV_ERR_PRECONDITION;
    /* For a reparse point EaSize is its tag (MS-FSCC 2.4.18). */
    files_fill_(&full, e->FileAttributes, dir->has_ids ? ((const FILE_ID_EXTD_DIR_INFO *)(const void *)e)->ReparsePointTag : e->EaSize,
                (uint64_t)e->EndOfFile.QuadPart, (uint32_t)e->LastWriteTime.HighPart, e->LastWriteTime.LowPart);
    if (dir->has_ids && dir->has_volume) files_fill_id_(&full, dir->volume, &((const FILE_ID_EXTD_DIR_INFO *)(const void *)e)->FileId);
    return files_give_(info, &full, LNV_OK);
}

void lnv_dir_close(LnvDir *dir)
{
    if (dir == NULL) return;
    (void)CloseHandle(dir->handle);
    lnv_free(dir->allocator, dir, sizeof(*dir), LNV_ALIGNOF(LnvDir));
}

#else /* POSIX */

struct LnvDir {
    const LnvAllocator *allocator;
    DIR *stream;
    const char *name;                       /* of the entry that was returned last */
    uint64_t skipped;
    bool ended;
};

static LnvFileType files_type_(mode_t mode)
{
    if (S_ISREG(mode)) return LNV_FILE_TYPE_FILE;
    if (S_ISDIR(mode)) return LNV_FILE_TYPE_FOLDER;
    return S_ISLNK(mode) ? LNV_FILE_TYPE_LINK : LNV_FILE_TYPE_OTHER;
}

static void files_fill_(LnvFileInfo *info, const struct stat *st, LnvStr name)
{
#if defined(LNV_PLATFORM_APPLE)
    const struct timespec t = st->st_mtimespec;
    const bool hidden = (st->st_flags & UF_HIDDEN) != 0u;
#else
    const struct timespec t = st->st_mtim;
    const bool hidden = false;
#endif
    const int64_t seconds = (int64_t)t.tv_sec;
    memset(info, 0, sizeof(*info));
    info->type = files_type_(st->st_mode);
    info->attributes = LNV_FILE_ATTR_HAS_ID;
    if ((st->st_mode & 0222) == 0) info->attributes |= LNV_FILE_ATTR_READ_ONLY;
    if (hidden || (name.len > 0u && name.ptr[0] == '.' && !files_is_dots_(name.ptr, name.len))) info->attributes |= LNV_FILE_ATTR_HIDDEN;
    if (info->type == LNV_FILE_TYPE_FILE) info->byte_size = (uint64_t)st->st_size;
    if (seconds >= INT64_MAX / FILES_NS_PER_S_) info->modified_ns = INT64_MAX;
    else if (seconds <= INT64_MIN / FILES_NS_PER_S_) info->modified_ns = INT64_MIN;
    else info->modified_ns = seconds * FILES_NS_PER_S_ + (int64_t)t.tv_nsec;
    info->id.volume = (uint64_t)st->st_dev;
    info->id.file[0] = (uint64_t)st->st_ino;
}

/* errno, or 0. */
static int files_stat_(const char *path, bool follow, struct stat *st)
{
    int failed;
    do {
        failed = follow ? stat(path, st) : lstat(path, st);
    } while (failed != 0 && errno == EINTR);
    return failed != 0 ? errno : 0;
}

static int files_entry_stat_(DIR *stream, const char *name, struct stat *st)
{
    int failed;
    do {
        failed = fstatat(dirfd(stream), name, st, AT_SYMLINK_NOFOLLOW);
    } while (failed != 0 && errno == EINTR);
    return failed != 0 ? errno : 0;
}

LnvResult lnv_fs_stat(const char *path, LnvFsFlags flags, LnvFileInfo *info)
{
    char os[LNV_OS_PATH_CHARS_];
    struct stat st;
    LnvFileInfo full;
    LnvResult r;
    LNV_VERIFY_ARG(info != NULL && info->size >= FILES_INFO_MIN_SIZE_);
    (void)files_give_(info, &full, LNV_ERR_IO);
    LNV_VERIFY_ARG(path != NULL && (flags & ~LNV_FS_FOLLOW_LINKS) == 0u);
    r = lnv_os_path_(path, os);
    if (r == LNV_OK) {
        const int error = files_stat_(os, flags != 0u, &st);
        if (error != 0) r = lnv_os_result_((uint32_t)error);
        else files_fill_(&full, &st, lnv_file_path_name(lnv_str_from_cstr(os)));
    }
    return files_give_(info, &full, r);
}

LnvResult lnv_dir_open(const LnvAllocator *allocator, const char *path, LnvFsFlags flags, LnvDir **out_dir)
{
    char os[LNV_OS_PATH_CHARS_];
    struct stat st;
    LnvDir *dir;
    DIR *stream;
    int fd, error;
    LnvResult r;
    LNV_VERIFY_ARG(out_dir != NULL);
    *out_dir = NULL;
    LNV_VERIFY_ARG(path != NULL && (flags & ~LNV_FS_FOLLOW_LINKS) == 0u);
    LNV_VERIFY_ARG(allocator == NULL || (allocator->size >= LNV_ALLOCATOR_SIZE_1_0 && allocator->alloc != NULL && allocator->free != NULL));
    r = lnv_os_path_(path, os);
    if (r != LNV_OK) return r;
    do {
        fd = open(os, O_RDONLY | O_DIRECTORY | O_CLOEXEC | (flags != 0u ? 0 : O_NOFOLLOW));
    } while (fd < 0 && errno == EINTR);
    if (fd < 0) {
        error = errno;
        /* ENOTDIR: this is no folder, or something in the middle of the path is none. For a link: ENOTDIR or ELOOP. */
        if ((error == ENOTDIR || error == ELOOP) && files_stat_(os, flags != 0u, &st) == 0) return LNV_ERR_PRECONDITION;
        return lnv_os_result_((uint32_t)error);
    }
    if (allocator == NULL) allocator = lnv_default_allocator();
    dir = (LnvDir *)lnv_alloc(allocator, sizeof(*dir), LNV_ALIGNOF(LnvDir));
    stream = dir != NULL ? fdopendir(fd) : NULL;
    if (stream == NULL) {
        r = dir != NULL ? lnv_os_result_((uint32_t)errno) : LNV_ERR_OUT_OF_MEMORY;
        (void)close(fd);
        lnv_free(allocator, dir, sizeof(*dir), LNV_ALIGNOF(LnvDir));
        return r;
    }
    memset(dir, 0, sizeof(*dir));
    dir->allocator = allocator;
    dir->stream = stream;
    *out_dir = dir;
    return LNV_OK;
}

LnvResult lnv_dir_next(LnvDir *dir, LnvDirEntry *entry)
{
    LNV_VERIFY_ARG(dir != NULL && entry != NULL);
    memset(entry, 0, sizeof(*entry));
    dir->name = NULL;
    while (!dir->ended) {
        const struct dirent *e;
        struct stat st;
        size_t len;
        int error;
        errno = 0;
        e = readdir(dir->stream);
        if (e == NULL) {
            error = errno;
            if (error == EINTR) continue;
            if (error != 0) return lnv_os_result_((uint32_t)error);
            dir->ended = true;
            break;
        }
        len = strlen(e->d_name);
        if (files_is_dots_(e->d_name, len)) continue;
        if (!lnv_utf8_validate(e->d_name, len, NULL)) {
            ++dir->skipped;
            continue;
        }
        switch (e->d_type) {
        case DT_REG: entry->type = LNV_FILE_TYPE_FILE; break;
        case DT_DIR: entry->type = LNV_FILE_TYPE_FOLDER; break;
        case DT_LNK: entry->type = LNV_FILE_TYPE_LINK; break;
        case DT_UNKNOWN:        /* not every file system says it here */
            error = files_entry_stat_(dir->stream, e->d_name, &st);
            if (error == ENOENT) continue;
            if (error == 0) entry->type = files_type_(st.st_mode);      /* else 0 */
            break;
        default: entry->type = LNV_FILE_TYPE_OTHER; break;
        }
        dir->name = entry->name = e->d_name;
        entry->name_len = len;
        break;
    }
    return LNV_OK;
}

LnvResult lnv_dir_entry_info(LnvDir *dir, LnvFileInfo *info)
{
    struct stat st;
    LnvFileInfo full;
    LnvResult r = LNV_OK;
    int error;
    LNV_VERIFY_ARG(info != NULL && info->size >= FILES_INFO_MIN_SIZE_);
    (void)files_give_(info, &full, LNV_ERR_IO);
    LNV_VERIFY_ARG(dir != NULL);
    if (dir->name == NULL) return LNV_ERR_PRECONDITION;
    error = files_entry_stat_(dir->stream, dir->name, &st);
    if (error != 0) r = lnv_os_result_((uint32_t)error);
    else files_fill_(&full, &st, lnv_str_from_cstr(dir->name));
    return files_give_(info, &full, r);
}

void lnv_dir_close(LnvDir *dir)
{
    if (dir == NULL) return;
    (void)closedir(dir->stream);
    lnv_free(dir->allocator, dir, sizeof(*dir), LNV_ALIGNOF(LnvDir));
}

#endif

uint64_t lnv_dir_skipped(const LnvDir *dir)
{
    return dir != NULL ? dir->skipped : 0u;
}
