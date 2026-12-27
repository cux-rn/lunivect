/*
 * Lunivect Core - deleting a folder with everything in it (RFC-0039 section 4.7).
 * SPDX-License-Identifier: MIT
 *
 * No link is ever followed, not even one that takes the place of a folder while this runs. So only the first folder is found by
 * its path. Everything below is reached by one name at a time in a folder that is open already, without following a link, and
 * on Windows it is the open file that is deleted, not its name.
 * In the tests this file runs behind the guard of tests/unit/files_faults.c, and nowhere without it.
 */
#include "lunivect/core/files.h"
#include "os.h"
#include "os_path.h"

#include <string.h>

#if defined(LNV_PLATFORM_WINDOWS)
#  include <winternl.h>
typedef NTSTATUS (NTAPI *FilesNtCreateFn_)(HANDLE *, ACCESS_MASK, OBJECT_ATTRIBUTES *, IO_STATUS_BLOCK *, LARGE_INTEGER *, ULONG, ULONG,
                                           ULONG, ULONG, void *, ULONG);
typedef ULONG (NTAPI *FilesNtErrorFn_)(NTSTATUS);
#  define FILES_LEVEL_BYTES_ 16384u         /* for names; one of them has at most 510 bytes */
#else
#  include <dirent.h>
#  include <stdio.h>
#  include <stdlib.h>
#endif

#define FILES_ENTERED_ UINT32_MAX           /* no error of a system */
#define FILES_PASSES_MAX_ 64u               /* through one folder, as long as others keep putting something into it */

typedef struct FilesLevel_ {
#if defined(LNV_PLATFORM_WINDOWS)
    HANDLE handle;
    size_t next;                            /* place of the next entry in `buffer`; FILES_LEVEL_BYTES_: read more first */
    bool again;                             /* from the start */
    uint64_t buffer[FILES_LEVEL_BYTES_ / 8u];
#else
    DIR *stream;
    int above;                              /* the folder that this one is in, and its name there */
    const char *name;
#endif
} FilesLevel_;

typedef struct FilesTree_ {
    LnvFsProgressFn progress;
    void *user;
    uint64_t done;
    LnvResult first;                        /* the first error */
    uint32_t depth;
    uint32_t passes[LNV_FS_MAX_TREE_DEPTH];
    bool changed[LNV_FS_MAX_TREE_DEPTH];    /* something in this folder went away since its last pass began */
#if defined(LNV_PLATFORM_WINDOWS)
    FilesNtCreateFn_ create;
    FilesNtErrorFn_ to_error;
    FilesLevel_ *levels[LNV_FS_MAX_TREE_DEPTH];     /* allocated when they are needed first */
#else
    FilesLevel_ levels[LNV_FS_MAX_TREE_DEPTH];
    int above;                              /* the folder that the first one is in, or -1 */
    char path[LNV_OS_PATH_CHARS_];
#endif
} FilesTree_;

/* An entry of this folder could not be deleted. */
static void files_tree_note_(FilesTree_ *t, uint32_t in, uint32_t error)
{
    LnvResult r = lnv_os_result_(error);
    if (r == LNV_ERR_PRECONDITION) r = LNV_ERR_BUSY;            /* a folder: something is in there, again or still */
    if (r == LNV_ERR_NOT_FOUND) t->changed[in] = true;          /* somebody else was quicker; the next pass will tell */
    else if (t->first == LNV_OK) t->first = r;
}

/* One entry is gone. false: the caller wants to stop. */
static bool files_tree_gone_(FilesTree_ *t)
{
    return t->progress == NULL || t->progress(t->user, ++t->done, 0u);
}

#if defined(LNV_PLATFORM_WINDOWS)

/* `name` in the open folder, itself and not what it leads to; the folder itself if `units` is 0. */
static uint32_t files_tree_open_(const FilesTree_ *t, HANDLE folder, const wchar_t *name, size_t units, ACCESS_MASK access, HANDLE *out)
{
    UNICODE_STRING text;
    OBJECT_ATTRIBUTES what;
    IO_STATUS_BLOCK status;
    NTSTATUS r;
    size_t i;
    for (i = 0u; i < units; ++i) {
        if (name[i] == L'\\') return ERROR_INVALID_NAME;        /* a network drive could say "..\a" */
    }
    text.Buffer = (wchar_t *)(uintptr_t)name;
    text.Length = text.MaximumLength = (USHORT)(units * sizeof(wchar_t));
    InitializeObjectAttributes(&what, &text, 0u, folder, NULL);
    r = t->create(out, access | FILE_READ_ATTRIBUTES | SYNCHRONIZE, &what, &status, NULL, 0u, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                  FILE_OPEN, FILE_OPEN_REPARSE_POINT | FILE_SYNCHRONOUS_IO_NONALERT, NULL, 0u);
    return r >= 0 ? 0u : t->to_error(r);
}

/* `error` came from deleting what is open. The system also says ERROR_ACCESS_DENIED if somebody else has deleted it already. */
static uint32_t files_tree_why_(HANDLE h, uint32_t error)
{
    FILE_STANDARD_INFO info;
    if (error != ERROR_ACCESS_DENIED || !GetFileInformationByHandleEx(h, FileStandardInfo, &info, (DWORD)sizeof(info)) || !info.DeletePending) return error;
    return ERROR_FILE_NOT_FOUND;
}

/* Deletes what is open: a file, a link, or a folder that is empty. */
static uint32_t files_tree_delete_open_(const FilesTree_ *t, HANDLE h)
{
    FILE_DISPOSITION_INFO_EX ex;
    FILE_DISPOSITION_INFO old;
    FILE_BASIC_INFO basic;
    DWORD attributes;
    HANDLE again;
    uint32_t error;
    ex.Flags = FILE_DISPOSITION_FLAG_DELETE | FILE_DISPOSITION_FLAG_POSIX_SEMANTICS | FILE_DISPOSITION_FLAG_IGNORE_READONLY_ATTRIBUTE;
    if (SetFileInformationByHandle(h, FileDispositionInfoEx, &ex, (DWORD)sizeof(ex))) return 0u;
    error = GetLastError();
    if (error != ERROR_INVALID_PARAMETER && error != ERROR_INVALID_FUNCTION && error != ERROR_NOT_SUPPORTED) return files_tree_why_(h, error);
    /* This version of Windows, or the file system, does not know that. The old way does not delete what is read-only. */
    old.DeleteFile = TRUE;
    if (SetFileInformationByHandle(h, FileDispositionInfo, &old, (DWORD)sizeof(old))) return 0u;
    error = files_tree_why_(h, GetLastError());
    if (error != ERROR_ACCESS_DENIED || files_tree_open_(t, h, L"", 0u, FILE_WRITE_ATTRIBUTES, &again) != 0u) return error;
    if (GetFileInformationByHandleEx(again, FileBasicInfo, &basic, (DWORD)sizeof(basic)) && (basic.FileAttributes & FILE_ATTRIBUTE_READONLY) != 0u) {
        attributes = basic.FileAttributes;
        memset(&basic, 0, sizeof(basic));                       /* the times stay */
        basic.FileAttributes = FILE_ATTRIBUTE_NORMAL;
        if (SetFileInformationByHandle(again, FileBasicInfo, &basic, (DWORD)sizeof(basic))) {
            /* Another reason now, for a folder that it is not empty: the caller goes in then. */
            error = SetFileInformationByHandle(h, FileDispositionInfo, &old, (DWORD)sizeof(old)) ? 0u : files_tree_why_(h, GetLastError());
            basic.FileAttributes = attributes;                  /* the file can have another name elsewhere, or is still here */
            (void)SetFileInformationByHandle(again, FileBasicInfo, &basic, (DWORD)sizeof(basic));
        }
    }
    (void)CloseHandle(again);
    return error;
}

static uint32_t files_tree_enter_(FilesTree_ *t, HANDLE h)
{
    FilesLevel_ *l = t->levels[t->depth];
    if (l == NULL) l = t->levels[t->depth] = (FilesLevel_ *)lnv_alloc(lnv_default_allocator(), sizeof(*l), LNV_ALIGNOF(FilesLevel_));
    if (l == NULL) return ERROR_OUTOFMEMORY;
    l->handle = h;
    l->next = FILES_LEVEL_BYTES_;
    l->again = true;
    ++t->depth;
    return FILES_ENTERED_;
}

static uint32_t files_tree_delete_in_(FilesTree_ *t, const FILE_FULL_DIR_INFO *e)
{
    const bool folder = (e->FileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0u;
    HANDLE h = NULL;
    uint32_t error = files_tree_open_(t, t->levels[t->depth - 1u]->handle, e->FileName, e->FileNameLength / sizeof(wchar_t),
                                      DELETE | (folder ? FILE_LIST_DIRECTORY : 0u), &h);
    if (error != 0u) return error;
    error = files_tree_delete_open_(t, h);
    if (error == ERROR_DIR_NOT_EMPTY && !folder) {
        /* Enumerated as a file, but replaced by a non-empty folder; reopen with list access and
         * re-try deletion so we never enter a file or link that took the name meanwhile. */
        HANDLE list_h = NULL;
        error = files_tree_open_(t, t->levels[t->depth - 1u]->handle, e->FileName, e->FileNameLength / sizeof(wchar_t),
                                 DELETE | FILE_LIST_DIRECTORY, &list_h);
        if (error == 0u) {
            (void)CloseHandle(h);
            h = list_h;
            error = files_tree_delete_open_(t, h);
        }
    }
    if (error == ERROR_DIR_NOT_EMPTY) error = t->depth < LNV_FS_MAX_TREE_DEPTH ? files_tree_enter_(t, h) : ERROR_FILENAME_EXCED_RANGE;
    if (error != FILES_ENTERED_) (void)CloseHandle(h);
    return error;
}

/* Deletes the next entry of the folder that was entered last. *out_end: there is none. */
static uint32_t files_tree_next_(FilesTree_ *t, bool *out_end)
{
    FilesLevel_ *const l = t->levels[t->depth - 1u];
    for (;;) {
        const FILE_FULL_DIR_INFO *e;
        size_t units;
        if (l->next == FILES_LEVEL_BYTES_) {
            if (!GetFileInformationByHandleEx(l->handle, l->again ? FileFullDirectoryRestartInfo : FileFullDirectoryInfo, l->buffer, FILES_LEVEL_BYTES_)) {
                const DWORD error = GetLastError();
                *out_end = true;
                return error == ERROR_NO_MORE_FILES ? 0u : error;
            }
            l->again = false;
            l->next = 0u;
        }
        e = (const FILE_FULL_DIR_INFO *)(const void *)((const unsigned char *)l->buffer + l->next);
        l->next = e->NextEntryOffset != 0u ? l->next + e->NextEntryOffset : FILES_LEVEL_BYTES_;
        units = e->FileNameLength / sizeof(wchar_t);
        if (e->FileName[0] != L'.' || units > 2u || (units == 2u && e->FileName[1] != L'.')) return files_tree_delete_in_(t, e);
    }
}

/* Deletes the folder that was entered last, if it is empty now; and leaves it, unless it is to be gone through `again`. */
static uint32_t files_tree_leave_(FilesTree_ *t, bool again)
{
    FilesLevel_ *const l = t->levels[t->depth - 1u];
    uint32_t error = files_tree_delete_open_(t, l->handle);
    if (error == ERROR_FILE_NOT_FOUND) error = 0u;              /* somebody else has done it */
    if (error == ERROR_DIR_NOT_EMPTY && again) {
        l->next = FILES_LEVEL_BYTES_;
        l->again = true;
        return FILES_ENTERED_;
    }
    (void)CloseHandle(l->handle);
    --t->depth;
    return error;
}

/* The first folder. */
static LnvResult files_tree_begin_(FilesTree_ *t, const char *path)
{
    wchar_t os[LNV_OS_PATH_CHARS_];
    FILE_ATTRIBUTE_TAG_INFO tag;
    LnvFileInfo info = lnv_file_info_default();
    HMODULE nt = GetModuleHandleW(L"ntdll.dll");
    HANDLE h;
    uint32_t error;
    LnvResult r = lnv_os_path_(path, os);
    if (r != LNV_OK) return r;
    t->create = (FilesNtCreateFn_)(void *)GetProcAddress(nt, "NtCreateFile");
    t->to_error = (FilesNtErrorFn_)(void *)GetProcAddress(nt, "RtlNtStatusToDosError");
    h = CreateFileW(os, DELETE | FILE_LIST_DIRECTORY | FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING,
                    FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        r = lnv_os_result_(GetLastError());
        /* If it is a file, that matters more. */
        return r != LNV_ERR_NOT_FOUND && lnv_fs_stat(path, 0u, &info) == LNV_OK && info.type != LNV_FILE_TYPE_FOLDER ? LNV_ERR_PRECONDITION : r;
    }
    tag.ReparseTag = 0u;
    if (!GetFileInformationByHandleEx(h, FileAttributeTagInfo, &tag, (DWORD)sizeof(tag))) {
        error = GetLastError();
    } else if ((tag.FileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0u ||
               ((tag.FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0u && IsReparseTagNameSurrogate(tag.ReparseTag))) {
        error = ERROR_DIRECTORY;
    } else {
        error = files_tree_enter_(t, h);
    }
    if (error == FILES_ENTERED_) return LNV_OK;
    (void)CloseHandle(h);
    return lnv_os_result_(error);
}

static void files_tree_end_(FilesTree_ *t)
{
    uint32_t i;
    while (t->depth > 0u) (void)CloseHandle(t->levels[--t->depth]->handle);
    for (i = 0u; i < LNV_FS_MAX_TREE_DEPTH; ++i) lnv_free(lnv_default_allocator(), t->levels[i], sizeof(FilesLevel_), LNV_ALIGNOF(FilesLevel_));
}

#else

#  if defined(__linux__)
/* The number of the mount that an open folder was reached through. false: this system does not tell. */
static bool files_tree_mount_(int fd, uint64_t *out)
{
    static const char key[] = "mnt_id:\t";
    char text[400], *at, *end;
    size_t have = 0u;
    ssize_t n = 1;
    int info;
#    if defined(STATX_MNT_ID) && !defined(__ANDROID__)      /* Linux 5.8. Old versions of Android end an app that asks for it. */
    struct statx st;
    if (statx(fd, "", AT_EMPTY_PATH, STATX_MNT_ID, &st) == 0 && (st.stx_mask & STATX_MNT_ID) != 0u) {
        *out = st.stx_mnt_id;
        return true;
    }
#    endif
    (void)snprintf(text, sizeof(text), "/proc/self/fdinfo/%d", fd);
    info = open(text, O_RDONLY | O_CLOEXEC);
    if (info < 0) return false;
    while (have < sizeof(text) - 1u && n != 0) {
        n = read(info, text + have, sizeof(text) - 1u - have);
        if (n > 0) have += (size_t)n;
        else if (n < 0 && errno != EINTR) break;
    }
    (void)close(info);
    text[have] = '\0';
    at = strstr(text, key);
    if (at == NULL) return false;
    at += sizeof(key) - 1u;
    *out = strtoull(at, &end, 10);
    return end != at && *end == '\n';
}
#  endif

/* Nothing is mounted between the two folders. If the numbers of the mounts are not known, the volumes are compared, and another
 * folder of the same volume that is mounted there is not noticed. If nothing is known: false. */
static bool files_tree_same_mount_(int above, int fd)
{
    struct stat a, b;
#  if defined(__linux__)
    uint64_t m, n;
    if (files_tree_mount_(above, &m) && files_tree_mount_(fd, &n)) return m == n;
#  endif
    return fstat(above, &a) == 0 && fstat(fd, &b) == 0 && a.st_dev == b.st_dev;
}

/* Deletes the folder `name` in an open folder if it is empty, else goes in. */
static uint32_t files_tree_enter_(FilesTree_ *t, int above, const char *name)
{
    FilesLevel_ *const l = &t->levels[t->depth < LNV_FS_MAX_TREE_DEPTH ? t->depth : 0u];
    int error, fd;
    if (unlinkat(above, name, AT_REMOVEDIR) == 0) return 0u;
    error = errno;
    if (error == ENOTDIR || error == ENOENT || error == EBUSY) return (uint32_t)error;
    do {
        fd = openat(above, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    } while (fd < 0 && errno == EINTR);
    if (fd < 0) {
        if (errno != ENOTDIR && errno != ELOOP) return (uint32_t)errno;
        return error == ENOTEMPTY || error == EEXIST ? ENOENT : ENOTDIR;        /* the first: it was a folder just now */
    }
    /* What is mounted here does not belong to the folder. The first call does not always say so (EBUSY): to those who may not write
     * to the folder above it says that. */
    if (!files_tree_same_mount_(above, fd)) {
        (void)close(fd);
        return EBUSY;
    }
    if (t->depth == LNV_FS_MAX_TREE_DEPTH) {
        (void)close(fd);
        return ENAMETOOLONG;
    }
    l->stream = fdopendir(fd);
    if (l->stream == NULL) {
        error = errno;
        (void)close(fd);
        return (uint32_t)error;
    }
    l->above = above;
    l->name = name;         /* good until the next readdir of the folder above */
    ++t->depth;
    return FILES_ENTERED_;
}

static uint32_t files_tree_delete_in_(FilesTree_ *t, int above, const char *name)
{
    uint32_t error, other;
    if (unlinkat(above, name, 0) == 0) return 0u;
    error = (uint32_t)errno;
    /* A folder: the first on Linux, the second elsewhere. And if nothing may be deleted here, there can be a folder whose contents may. */
    if (error != EISDIR && error != EPERM && error != EACCES) return error;
    other = files_tree_enter_(t, above, name);
    if (other != ENOTDIR) return other;
    if (error == EISDIR) return ENOENT;                         /* it was a folder just now: look again */
    /* It is no folder. Where EPERM says that something is one, it can have been one just now. */
    return unlinkat(above, name, 0) == 0 ? 0u : (uint32_t)errno;
}

/* Deletes the next entry of the folder that was entered last. *out_end: there is none. */
static uint32_t files_tree_next_(FilesTree_ *t, bool *out_end)
{
    DIR *const stream = t->levels[t->depth - 1u].stream;
    const struct dirent *e;
    do {
        errno = 0;
        e = readdir(stream);
    } while (e != NULL ? e->d_name[0] == '.' && (e->d_name[1] == '\0' || (e->d_name[1] == '.' && e->d_name[2] == '\0')) : errno == EINTR);
    if (e != NULL) return files_tree_delete_in_(t, dirfd(stream), e->d_name);
    *out_end = true;
    return (uint32_t)errno;
}

/* Deletes the folder that was entered last, if it is empty now; and leaves it, unless it is to be gone through `again`. */
static uint32_t files_tree_leave_(FilesTree_ *t, bool again)
{
    FilesLevel_ *const l = &t->levels[t->depth - 1u];
    int error = unlinkat(l->above, l->name, AT_REMOVEDIR) == 0 ? 0 : errno;
    if (error == EEXIST) error = ENOTEMPTY;
    if (error == ENOENT) error = 0;         /* somebody else has done it */
    if (error == ENOTEMPTY && again) {
        rewinddir(l->stream);
        return FILES_ENTERED_;
    }
    (void)closedir(l->stream);
    --t->depth;
    return (uint32_t)error;
}

/* The first folder. */
static LnvResult files_tree_begin_(FilesTree_ *t, const char *path)
{
#  if defined(O_PATH)
    const int how = O_PATH | O_DIRECTORY | O_CLOEXEC;       /* it need not be readable */
#  else
    const int how = O_RDONLY | O_DIRECTORY | O_CLOEXEC;
#  endif
    char *last;
    uint32_t error;
    const LnvResult r = lnv_os_path_(path, t->path);
    t->above = -1;
    if (r != LNV_OK) return r;
    last = strrchr(t->path, '/');
    if (last != NULL) *last = '\0';
    do {
        t->above = open(last == NULL ? "." : last == t->path ? "/" : t->path, how);
    } while (t->above < 0 && errno == EINTR);
    if (t->above < 0) return lnv_os_result_((uint32_t)errno);
    error = files_tree_enter_(t, t->above, last != NULL ? last + 1 : t->path);
    if (error == ENOTDIR) return LNV_ERR_PRECONDITION;
    if (error == 0u) (void)files_tree_gone_(t);
    return error == 0u || error == FILES_ENTERED_ ? LNV_OK : lnv_os_result_(error);
}

static void files_tree_end_(FilesTree_ *t)
{
    while (t->depth > 0u) (void)closedir(t->levels[--t->depth].stream);
    if (t->above >= 0) (void)close(t->above);
}

#endif

LnvResult lnv_fs_remove_tree(const char *path, LnvFsProgressFn progress, void *user)
{
    FilesTree_ t;
    LnvStr name;
    LnvResult r;
    bool whole;
    LNV_VERIFY_ARG(path != NULL);
    /* Before anything else: a root, the current folder, or one that is above something. "a/.." is not worked out, but refused. */
    name = lnv_file_path_name(lnv_str_from_cstr(path));
    if (name.len == 0u || (name.ptr[0] == '.' && (name.len == 1u || (name.len == 2u && name.ptr[1] == '.')))) return LNV_ERR_INVALID_ARGUMENT;
    memset(&t, 0, sizeof(t));
    t.progress = progress;
    t.user = user;
    r = files_tree_begin_(&t, path);
    whole = r == LNV_OK && t.depth == 0u;
    while (t.depth > 0u) {
        const uint32_t at = t.depth - 1u;
        uint32_t in = at;                   /* the folder that something is deleted in */
        bool end = false;
        uint32_t error = files_tree_next_(&t, &end);
        if (end) {
            if (error != 0u) files_tree_note_(&t, at, error);           /* nobody knows what else is in there */
            error = files_tree_leave_(&t, t.changed[at] && ++t.passes[at] < FILES_PASSES_MAX_);
            if (error == FILES_ENTERED_) {
                t.changed[at] = false;
                continue;
            }
            if (at > 0u) in = at - 1u;
            else whole = error == 0u;
        } else if (error == FILES_ENTERED_) {
            t.passes[at + 1u] = 0u;
            t.changed[at + 1u] = false;
            continue;
        }
        if (error != 0u) {
            files_tree_note_(&t, in, error);
        } else {
            t.changed[in] = true;
            if (!files_tree_gone_(&t)) {                /* after the last one nothing is left: LNV_OK all the same */
                t.first = LNV_ERR_CANCELLED;
                break;
            }
        }
    }
    files_tree_end_(&t);
    if (r != LNV_OK || whole) return r;
    return t.first != LNV_OK ? t.first : LNV_ERR_BUSY;
}
