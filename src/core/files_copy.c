/*
 * Lunivect Core - copying a file (RFC-0039 section 4.6).
 * SPDX-License-Identifier: MIT
 *
 * The copy is made under a name of its own next to `to`, and gets the right one when it is complete, as in files_save.c.
 */
#include "lunivect/core/files.h"
#include "os.h"
#include "os_path.h"

#include <string.h>

#if defined(LNV_PLATFORM_WINDOWS)
#  include <winternl.h>
typedef NTSTATUS (NTAPI *FilesCopyNtCreateFn_)(HANDLE *, ACCESS_MASK, OBJECT_ATTRIBUTES *, IO_STATUS_BLOCK *, LARGE_INTEGER *, ULONG, ULONG,
                                               ULONG, ULONG, void *, ULONG);
typedef ULONG (NTAPI *FilesCopyNtErrorFn_)(NTSTATUS);
#  define FILES_WIN_BLOCK_ 65536u
#  define FILES_WIN_STREAM_BUF_ 4096u
#  define FILES_WIN_STREAM_MAX_ (16u << 20)
#  define FILES_WIN_COPY_ATTRS_ (FILE_ATTRIBUTE_READONLY | FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM | FILE_ATTRIBUTE_ARCHIVE)
#elif defined(LNV_PLATFORM_APPLE)
#  include <copyfile.h>
#  include <sys/clonefile.h>
#else
#  include <sys/ioctl.h>
#  include <sys/syscall.h>
#  include <sys/xattr.h>
#endif

#define FILES_COPY_TRIES_ 16u
#define FILES_PIECE_ 1048576            /* between two calls of the function of the caller */
#define FILES_BLOCK_ 32768u             /* where the system cannot copy by itself */

typedef struct FilesCopy_ {
    LnvFsProgressFn progress;
    void *user;
    uint64_t told, total;
#if defined(LNV_PLATFORM_WINDOWS)
    HANDLE source;
    BY_HANDLE_FILE_INFORMATION src_info;
    FilesCopyNtCreateFn_ nt_create;
    FilesCopyNtErrorFn_ nt_error;
#else
    int source;
    struct stat info;
#endif
    LnvOsChar_ from[LNV_OS_PATH_CHARS_], to[LNV_OS_PATH_CHARS_];
    LnvFileSave_ save;                  /* `flush`: it replaces a file, which is only given up for one that is on the disk */
} FilesCopy_;

/* false: the caller wants to stop. */
static bool files_copy_tell_(FilesCopy_ *c, uint64_t done)
{
    c->told = done;
    return c->progress == NULL || c->progress(c->user, done, c->total);
}

#if defined(LNV_PLATFORM_WINDOWS)

/* Inspects an already-opened handle so the source is never re-resolved by path (KI-1207). */
static LnvResult files_copy_inspect_(HANDLE h, BY_HANDLE_FILE_INFORMATION *out_raw, LnvFileInfo *info, bool *out_reparse)
{
    FILE_ATTRIBUTE_TAG_INFO tag;
    FILE_ID_INFO id;
    memset(info, 0, sizeof(*info));
    info->size = (uint32_t)sizeof(*info);
    *out_reparse = false;
    if (GetFileType(h) != FILE_TYPE_DISK) return LNV_ERR_PRECONDITION;
    if (!GetFileInformationByHandle(h, out_raw)) return lnv_os_result_(GetLastError());
    if ((out_raw->dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0u) return LNV_ERR_PRECONDITION;
    if ((out_raw->dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0u) {
        tag.ReparseTag = 0u;
        if (!GetFileInformationByHandleEx(h, FileAttributeTagInfo, &tag, (DWORD)sizeof(tag))) {
            return lnv_os_result_(GetLastError());
        }
        if (IsReparseTagNameSurrogate(tag.ReparseTag)) return LNV_ERR_PRECONDITION;
        *out_reparse = true;
    }
    info->type = LNV_FILE_TYPE_FILE;
    if (GetFileInformationByHandleEx(h, FileIdInfo, &id, (DWORD)sizeof(id))) {
        uint64_t part[2];
        memcpy(part, &id.FileId, sizeof(part));
        if (!(part[0] == part[1] && (part[0] == 0u || part[0] == UINT64_MAX))) {
            info->attributes |= LNV_FILE_ATTR_HAS_ID;
            info->id.volume = id.VolumeSerialNumber;
            info->id.file[0] = part[0];
            info->id.file[1] = part[1];
        }
    }
    return LNV_OK;
}

/* Opens the file, and keeps it: as long as it is open nobody can rename or delete it, and all reads come from this handle. */
static LnvResult files_copy_open_(FilesCopy_ *c, const char *from, bool follow, LnvFileInfo *info)
{
    DWORD error;
    LnvResult r;
    bool reparse = false;
    c->source = CreateFileW(c->from, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING,
                            FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_SEQUENTIAL_SCAN | (follow ? 0u : FILE_FLAG_OPEN_REPARSE_POINT), NULL);
    if (c->source == INVALID_HANDLE_VALUE) {
        error = GetLastError();
        if (error == ERROR_DIRECTORY) return LNV_ERR_PRECONDITION;
        if (error == ERROR_SHARING_VIOLATION || error == ERROR_ACCESS_DENIED) {
            r = lnv_fs_stat(from, follow ? LNV_FS_FOLLOW_LINKS : 0u, info);
            if (r == LNV_OK && info->type != LNV_FILE_TYPE_FILE) return LNV_ERR_PRECONDITION;
        }
        return lnv_os_result_(error);
    }
    r = files_copy_inspect_(c->source, &c->src_info, info, &reparse);
    if (r != LNV_OK) {
        (void)CloseHandle(c->source);
        c->source = INVALID_HANDLE_VALUE;
        return r;
    }
    /* Non-surrogate reparse point (e.g. cloud placeholder) with !follow: reopen without OPEN_REPARSE_POINT if still same file. */
    if (reparse && !follow && (info->attributes & LNV_FILE_ATTR_HAS_ID) != 0u) {
        HANDLE again = CreateFileW(c->from, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING,
                                   FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_SEQUENTIAL_SCAN, NULL);
        if (again != INVALID_HANDLE_VALUE) {
            BY_HANDLE_FILE_INFORMATION raw2;
            LnvFileInfo info2;
            bool rep2 = false;
            const bool same = files_copy_inspect_(again, &raw2, &info2, &rep2) == LNV_OK &&
                              (info2.attributes & LNV_FILE_ATTR_HAS_ID) != 0u &&
                              memcmp(&info2.id, &info->id, sizeof(info->id)) == 0;
            (void)CloseHandle(same ? c->source : again);
            if (same) {
                c->source = again;
                c->src_info = raw2;
            }
        }
    }
    return LNV_OK;
}

static void files_copy_close_(FilesCopy_ *c) { (void)CloseHandle(c->source); }

static bool files_copy_is_default_stream_(const FILE_STREAM_INFO *e)
{
    static const wchar_t def[] = L"::$DATA";
    return e->StreamNameLength == 7u * sizeof(wchar_t) && memcmp(e->StreamName, def, 7u * sizeof(wchar_t)) == 0;
}

static bool files_copy_is_alt_data_stream_(const FILE_STREAM_INFO *e)
{
    static const wchar_t suf[] = L":$DATA";
    const size_t chars = e->StreamNameLength / sizeof(wchar_t);
    return chars > 7u && e->StreamName[0] == L':' && memcmp(e->StreamName + chars - 6u, suf, 6u * sizeof(wchar_t)) == 0;
}

/* Copies `limit` bytes from `src` to `dst`, reporting progress and flushing `dst` when replacing. GetLastError() or 0. */
static DWORD files_copy_stream_(FilesCopy_ *c, HANDLE src, HANDLE dst, uint64_t limit, uint64_t *copied_total)
{
    unsigned char block[FILES_WIN_BLOCK_];
    uint64_t done = 0u;
    while (done < limit) {
        const uint64_t rem = limit - done;
        const DWORD want = rem > sizeof(block) ? (DWORD)sizeof(block) : (DWORD)rem;
        DWORD got = 0u, off = 0u;
        if (!ReadFile(src, block, want, &got, NULL)) return GetLastError();
        if (got == 0u) return ERROR_SHARING_VIOLATION; /* source got shorter while copying */
        while (off < got) {
            DWORD put = 0u;
            if (!WriteFile(dst, block + off, got - off, &put, NULL)) return GetLastError();
            if (put == 0u) return ERROR_DISK_FULL;
            off += put;
        }
        done += got;
        *copied_total += got;
        if (*copied_total < c->total && *copied_total - c->told >= FILES_PIECE_ && !files_copy_tell_(c, *copied_total)) {
            return ERROR_REQUEST_ABORTED;
        }
    }
    if (c->save.flush && !FlushFileBuffers(dst)) return GetLastError();
    return 0u;
}

/* Opens an alternate data stream relative to an already-open file handle so no path is re-resolved. */
static DWORD files_copy_open_ads_(FilesCopy_ *c, HANDLE base, const wchar_t *name, DWORD name_bytes, bool create, HANDLE *out)
{
    UNICODE_STRING us;
    OBJECT_ATTRIBUTES oa;
    IO_STATUS_BLOCK iosb;
    NTSTATUS st;
    if (c->nt_create == NULL) {
        HMODULE nt = GetModuleHandleW(L"ntdll.dll");
        c->nt_create = (FilesCopyNtCreateFn_)(void *)GetProcAddress(nt, "NtCreateFile");
        c->nt_error = (FilesCopyNtErrorFn_)(void *)GetProcAddress(nt, "RtlNtStatusToDosError");
    }
    if (c->nt_create == NULL || c->nt_error == NULL || name_bytes == 0u || name_bytes > UINT16_MAX) return ERROR_INVALID_PARAMETER;
    us.Buffer = (PWSTR)(void *)name;
    us.Length = (USHORT)name_bytes;
    us.MaximumLength = (USHORT)name_bytes;
    InitializeObjectAttributes(&oa, &us, OBJ_CASE_INSENSITIVE, base, NULL);
    memset(&iosb, 0, sizeof(iosb));
    *out = INVALID_HANDLE_VALUE;
    st = c->nt_create(out, (create ? FILE_WRITE_DATA : FILE_READ_DATA) | SYNCHRONIZE, &oa, &iosb, NULL,
                      create ? FILE_ATTRIBUTE_NORMAL : 0u,
                      create ? (FILE_SHARE_READ | FILE_SHARE_DELETE) : (FILE_SHARE_READ | FILE_SHARE_WRITE),
                      create ? FILE_OVERWRITE_IF : FILE_OPEN, FILE_SYNCHRONOUS_IO_NONALERT, NULL, 0u);
    return st >= 0 ? 0u : c->nt_error(st);
}

/* Enumerates streams of `c->source` by handle. `*out_buf` is `stack` or an allocation of `*out_cap` bytes; NULL if unsupported. */
static DWORD files_copy_list_streams_(HANDLE src, void *stack, size_t stack_cap, void **out_buf, size_t *out_cap)
{
    void *buf = stack;
    size_t cap = stack_cap;
    for (;;) {
        DWORD err;
        if (GetFileInformationByHandleEx(src, FileStreamInfo, buf, (DWORD)cap)) {
            *out_buf = buf;
            *out_cap = cap;
            return 0u;
        }
        err = GetLastError();
        if (err == ERROR_MORE_DATA && cap < FILES_WIN_STREAM_MAX_) {
            const size_t next = cap * 2u;
            void *grown = lnv_alloc(lnv_default_allocator(), next, 8u);
            if (buf != stack) lnv_free(lnv_default_allocator(), buf, cap, 8u);
            if (grown == NULL) return ERROR_NOT_ENOUGH_MEMORY;
            buf = grown;
            cap = next;
            continue;
        }
        if (buf != stack) lnv_free(lnv_default_allocator(), buf, cap, 8u);
        *out_buf = NULL;
        *out_cap = 0u;
        if (err == ERROR_INVALID_FUNCTION || err == ERROR_NOT_SUPPORTED || err == ERROR_INVALID_PARAMETER || err == ERROR_HANDLE_EOF) {
            return 0u;
        }
        return err;
    }
}

/* Everything but the name. Nothing is left after a failure. Copies strictly from `c->source` (KI-1207). */
static LnvResult files_copy_data_(FilesCopy_ *c)
{
    uint64_t stack_streams[FILES_WIN_STREAM_BUF_ / 8u];
    void *streams_buf = NULL;
    size_t streams_cap = 0u;
    uint64_t main_size = ((uint64_t)c->src_info.nFileSizeHigh << 32) | c->src_info.nFileSizeLow;
    uint64_t copied_total = 0u;
    LARGE_INTEGER now;
    HANDLE dst = INVALID_HANDLE_VALUE;
    DWORD error = 0u;
    uint32_t i;

    c->nt_create = NULL;
    c->nt_error = NULL;
    c->save.file = INVALID_HANDLE_VALUE;
    error = files_copy_list_streams_(c->source, stack_streams, sizeof(stack_streams), &streams_buf, &streams_cap);
    if (error != 0u) return lnv_os_result_(error);

    c->total = main_size;
    if (streams_buf != NULL) {
        const unsigned char *p = (const unsigned char *)streams_buf;
        uint64_t total = 0u;
        bool saw_default = false;
        for (;;) {
            const FILE_STREAM_INFO *e = (const FILE_STREAM_INFO *)(const void *)p;
            if (files_copy_is_default_stream_(e)) {
                main_size = (uint64_t)e->StreamSize.QuadPart;
                total += main_size;
                saw_default = true;
            } else if (files_copy_is_alt_data_stream_(e)) {
                total += (uint64_t)e->StreamSize.QuadPart;
            }
            if (e->NextEntryOffset == 0u) break;
            p += e->NextEntryOffset;
        }
        c->total = saw_default ? total : (total + main_size);
    }

    error = ERROR_FILE_EXISTS;
    for (i = 0u; i < FILES_COPY_TRIES_ && (error == ERROR_FILE_EXISTS || error == ERROR_ALREADY_EXISTS); ++i) {
        lnv_os_temp_name_(c->save.temp, c->to);
        dst = CreateFileW(c->save.temp, GENERIC_READ | GENERIC_WRITE | DELETE, FILE_SHARE_READ | FILE_SHARE_DELETE, NULL, CREATE_NEW,
                          FILE_ATTRIBUTE_NORMAL | (c->save.flush ? FILE_FLAG_WRITE_THROUGH : 0u), NULL);
        error = dst != INVALID_HANDLE_VALUE ? 0u : GetLastError();
    }
    if (error != 0u) {
        if (streams_buf != NULL && streams_buf != (void *)stack_streams) lnv_free(lnv_default_allocator(), streams_buf, streams_cap, 8u);
        return lnv_os_result_(error);
    }
    c->save.file = dst;

    error = files_copy_stream_(c, c->source, dst, main_size, &copied_total);
    if (error == 0u) {
        /* A file that got shorter meanwhile: behind its new end the copy would be stale. */
        if (!GetFileSizeEx(c->source, &now)) error = GetLastError();
        else if (now.QuadPart < (LONGLONG)main_size) error = ERROR_SHARING_VIOLATION;
    }

    if (error == 0u && streams_buf != NULL) {
        const unsigned char *p = (const unsigned char *)streams_buf;
        for (;;) {
            const FILE_STREAM_INFO *e = (const FILE_STREAM_INFO *)(const void *)p;
            if (files_copy_is_alt_data_stream_(e)) {
                HANDLE s_in = INVALID_HANDLE_VALUE, s_out = INVALID_HANDLE_VALUE;
                error = files_copy_open_ads_(c, c->source, e->StreamName, e->StreamNameLength, false, &s_in);
                if (error == 0u) error = files_copy_open_ads_(c, dst, e->StreamName, e->StreamNameLength, true, &s_out);
                if (error == 0u) error = files_copy_stream_(c, s_in, s_out, (uint64_t)e->StreamSize.QuadPart, &copied_total);
                if (s_out != INVALID_HANDLE_VALUE) (void)CloseHandle(s_out);
                if (s_in != INVALID_HANDLE_VALUE) (void)CloseHandle(s_in);
                if (error != 0u) break;
            }
            if (e->NextEntryOffset == 0u) break;
            p += e->NextEntryOffset;
        }
    }

    if (streams_buf != NULL && streams_buf != (void *)stack_streams) {
        lnv_free(lnv_default_allocator(), streams_buf, streams_cap, 8u);
    }

    if (error == 0u) {
        FILE_BASIC_INFO basic;
        const DWORD attrs = c->src_info.dwFileAttributes & FILES_WIN_COPY_ATTRS_;
        memset(&basic, 0, sizeof(basic));
        basic.LastWriteTime.LowPart = c->src_info.ftLastWriteTime.dwLowDateTime;
        basic.LastWriteTime.HighPart = (LONG)c->src_info.ftLastWriteTime.dwHighDateTime;
        basic.FileAttributes = attrs != 0u ? attrs : FILE_ATTRIBUTE_NORMAL;
        if (!SetFileInformationByHandle(dst, FileBasicInfo, &basic, (DWORD)sizeof(basic))) error = GetLastError();
    }

    if (error == 0u) return LNV_OK;
    (void)lnv_file_save_end_(&c->save, NULL, false);
    return lnv_os_result_(error);
}

#else

static LnvResult files_copy_open_(FilesCopy_ *c, const char *from, bool follow, LnvFileInfo *info)
{
    int error = 0;
    /* To open a device can do something, so look first. */
    LnvResult r = lnv_fs_stat(from, follow ? LNV_FS_FOLLOW_LINKS : 0u, info);
    if (r == LNV_OK && info->type != LNV_FILE_TYPE_FILE) r = LNV_ERR_PRECONDITION;
    if (r != LNV_OK) return r;
    do {
        c->source = open(c->from, O_RDONLY | O_CLOEXEC | O_NONBLOCK | O_NOCTTY | (follow ? 0 : O_NOFOLLOW));
    } while (c->source < 0 && errno == EINTR);
    if (c->source < 0) return errno == ELOOP && !follow ? LNV_ERR_PRECONDITION : lnv_os_result_((uint32_t)errno);
    if (fstat(c->source, &c->info) != 0) error = errno;
    else if (S_ISREG(c->info.st_mode)) return LNV_OK;
    (void)close(c->source);
    return error != 0 ? lnv_os_result_((uint32_t)error) : LNV_ERR_PRECONDITION;       /* something else has taken its place */
}

static void files_copy_close_(FilesCopy_ *c) { (void)close(c->source); }

/* Copies from `at` on. How many bytes, 0 at the end of the file, or -1. */
static ssize_t files_copy_block_(int from, int to, off_t at, size_t size)
{
    unsigned char block[FILES_BLOCK_];
    ssize_t n, done = 0;
    do {
        n = pread(from, block, size < sizeof(block) ? size : sizeof(block), at);
    } while (n < 0 && errno == EINTR);
    while (done < n) {
        const ssize_t written = pwrite(to, block + done, (size_t)(n - done), at + done);
        if (written == 0) errno = ENOSPC;
        if (written == 0 || (written < 0 && errno != EINTR)) return -1;
        if (written > 0) done += written;
    }
    return n;
}

/* The contents. Parts of the file that are not on the disk are not made in the copy either. errno, or 0. */
static int files_copy_contents_(FilesCopy_ *c, int to)
{
    const off_t size = c->info.st_size;         /* what is added later is not copied; 0 is also said by the files of /proc */
    off_t at = 0, end = 0;                      /* there is data up to `end` */
    bool holes = true;
    struct stat now;
#if !defined(LNV_PLATFORM_APPLE)
    bool fast = true;
#endif
    c->total = (uint64_t)size;
#if defined(LNV_PLATFORM_LINUX)
    if (size > 0 && ioctl(to, _IOW(0x94, 9, int) /* FICLONE */, c->source) == 0) return 0;
#endif
    while (size == 0 || at < size) {
        ssize_t n = 0;
        off_t want = FILES_PIECE_;
        if (size > 0 && at == end) {
            const off_t data = holes ? lseek(c->source, at, SEEK_DATA) : at;
            end = size;
            if (data < 0) holes = errno == ENXIO;               /* this one: there is no more data */
            if (data > at || (data < 0 && holes)) at = data > 0 && data < size ? data : size;
            if (at == size) break;
            if (holes) end = lseek(c->source, at, SEEK_HOLE);
            if (end <= at || end > size) end = size;
        }
        if (size > 0 && want > end - at) want = end - at;
#if !defined(LNV_PLATFORM_APPLE)
        /* Old kernels say 0 for files of some file systems, as if they ended there. */
        if (fast) {
            off_t a = at, b = at;
            n = (ssize_t)syscall(SYS_copy_file_range, c->source, &a, to, &b, (size_t)want, 0u);
            fast = n > 0;
        }
        if (!fast)
#endif
            n = files_copy_block_(c->source, to, at, (size_t)want);
        if (n < 0) return errno;
        if (n == 0) break;
        at += n;
        if ((uint64_t)at - c->told >= FILES_PIECE_ && (size == 0 || at < size) && !files_copy_tell_(c, (uint64_t)at)) return ECANCELED;
    }
    if (fstat(c->source, &now) != 0) return errno;
    if (now.st_size < size) return EBUSY;                       /* it got shorter: what is behind its new end is lost */
    c->total = (uint64_t)at;
    return ftruncate(to, at) == 0 ? 0 : errno;
}

/* The new file, empty. If it is in another group than the one that is copied, the group and everybody only get what both had there,
 * from the beginning: who has opened a file can read what is written into it later. */
static int files_copy_make_(FilesCopy_ *c, mode_t mode)
{
    const mode_t least = lnv_os_least_mode_(mode, 07u);
    const int fd = lnv_os_temp_open_(c->save.temp, c->to, mode);
    struct stat st;
    if (fd < 0 || least == mode || (fstat(fd, &st) == 0 && st.st_gid == c->info.st_gid)) return fd;
    (void)close(fd);
    (void)unlink(c->save.temp);
    return lnv_os_temp_open_(c->save.temp, c->to, least);
}

#if defined(LNV_PLATFORM_APPLE)
/* The system makes the file, with everything that belongs to it, and the clone takes the place of the empty new one, `*to`. Not on
 * every file system, nor from one volume to another. The clone has all the permissions of the file from the beginning, with the
 * contents in it. So there is none if the copy may only have some of them, which the empty one shows: the umask, or the group. */
static bool files_copy_clone_(FilesCopy_ *c, int *to)
{
    char clone[LNV_OS_TEMP_CHARS_];
    struct stat fresh, st;
    int fd;
    /* A clone of a locked file is locked, too: nobody could rename or delete it. */
    if ((c->info.st_flags & (UF_IMMUTABLE | UF_APPEND | SF_IMMUTABLE | SF_APPEND)) != 0u || fstat(*to, &fresh) != 0 ||
        ((fresh.st_mode ^ c->info.st_mode) & 07777u) != 0u) return false;
    lnv_os_temp_name_(clone, c->to);
    if (fclonefileat(c->source, AT_FDCWD, clone, CLONE_NOOWNERCOPY) != 0) return false;
    fd = open(clone, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0 || fstat(fd, &st) != 0 || fchmod(fd, fresh.st_mode & 0777u) != 0) {
        if (fd >= 0) (void)close(fd);
        (void)unlink(clone);
        return false;
    }
    (void)close(*to);
    (void)unlink(c->save.temp);
    memcpy(c->save.temp, clone, sizeof(clone));
    c->total = (uint64_t)st.st_size;
    *to = fd;
    return true;
}
#endif

/* Everything but the name. Nothing is left after a failure. */
static LnvResult files_copy_data_(FilesCopy_ *c)
{
    struct timespec times[2];
    int to = -1, error = 0;
    mode_t mode = c->info.st_mode & 0777u;
#if defined(LNV_PLATFORM_APPLE)
    to = files_copy_make_(c, mode);
    if (to < 0) return lnv_os_result_((uint32_t)errno);
    if (!files_copy_clone_(c, &to)) {
        error = files_copy_contents_(c, to);
        if (error == 0) (void)fcopyfile(c->source, to, NULL, COPYFILE_XATTR);
    }
    times[1] = c->info.st_mtimespec;
#else
    {
        /* An access list is not copied: it names users and groups that have nothing to do with the owner of the copy. */
        unsigned char list[LNV_OS_LIST_BYTES_];
        const ssize_t size = fgetxattr(c->source, LNV_OS_LIST_, list, sizeof(list));
        mode = lnv_os_list_mode_(list, size, size < 0 ? errno : 0, mode);
    }
    to = files_copy_make_(c, mode);
    if (to < 0) return lnv_os_result_((uint32_t)errno);
    error = files_copy_contents_(c, to);
    times[1] = c->info.st_mtim;
#endif
    if (error == 0) {
        times[0].tv_sec = 0;
        times[0].tv_nsec = UTIME_OMIT;
        (void)futimens(to, times);                              /* not every file system can store it */
        if (c->save.flush && lnv_os_flush_(to) != 0) error = errno;
    }
    if (close(to) != 0 && error == 0 && errno != EINTR) error = errno;
    if (error == 0) return LNV_OK;
    (void)unlink(c->save.temp);
    return lnv_os_result_((uint32_t)error);
}

#endif

LnvResult lnv_fs_copy_file(const char *from, const char *to, const LnvFileCopyDesc *desc)
{
    FilesCopy_ c;
    LnvFileInfo a = lnv_file_info_default(), b = lnv_file_info_default();
    LnvFsFlags flags;
    LnvResult r;
    LNV_VERIFY_ARG(from != NULL && to != NULL && (desc == NULL || desc->size >= (uint32_t)LNV_SIZE_THROUGH(LnvFileCopyDesc, user)));
    flags = desc != NULL ? desc->flags : 0u;
    LNV_VERIFY_ARG((flags & ~(LNV_FS_REPLACE | LNV_FS_FOLLOW_LINKS)) == 0u);
    c.progress = desc != NULL ? desc->progress : NULL;
    c.user = desc != NULL ? desc->user : NULL;
    c.told = c.total = 0u;
    r = lnv_os_path_(from, c.from);
    if (r == LNV_OK) r = lnv_os_new_path_(to, c.to);
    if (r == LNV_OK) r = files_copy_open_(&c, from, (flags & LNV_FS_FOLLOW_LINKS) != 0u, &a);
    if (r != LNV_OK) return r;
    /* To say so before anything is written. If it changes meanwhile, the last step says it. */
    r = lnv_fs_stat(to, 0u, &b);
    c.save.flush = r == LNV_OK;
    if (r == LNV_ERR_NOT_FOUND) {
        r = LNV_OK;
    } else if (r == LNV_OK) {
        if ((flags & LNV_FS_REPLACE) == 0u || b.type == LNV_FILE_TYPE_FOLDER || b.type == LNV_FILE_TYPE_OTHER) r = LNV_ERR_ALREADY_EXISTS;
        else if ((a.attributes & b.attributes & LNV_FILE_ATTR_HAS_ID) != 0u && memcmp(&a.id, &b.id, sizeof(a.id)) == 0) r = LNV_ERR_PRECONDITION;
    }
    if (r == LNV_OK) r = files_copy_data_(&c);
    files_copy_close_(&c);
    if (r != LNV_OK) return r;
    if (!files_copy_tell_(&c, c.total)) {
        (void)lnv_file_save_end_(&c.save, NULL, false);
        return LNV_ERR_CANCELLED;
    }
    return lnv_file_save_end_(&c.save, c.to, (flags & LNV_FS_REPLACE) != 0u);
}
