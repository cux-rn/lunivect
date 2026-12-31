/*
 * Lunivect Platform - files that the user has chosen (RFC-0025 §7): a descriptor of the system, whatever a file is called there. A backend
 * whose dialogs do not give paths opens them itself; the rest is here.
 * SPDX-License-Identifier: MIT
 */
#if defined(__linux__) && !defined(_GNU_SOURCE)
#  define _GNU_SOURCE 1 /* O_CLOEXEC */
#endif

#include "../core/os_path.h"
#include "mobile_system.h"
#include "platform_internal.h"

#include <string.h>

#if defined(_WIN32)
#  include <windows.h>
#else
#  include <errno.h>
#  include <fcntl.h>
#  include <sys/stat.h>
#  include <unistd.h>
#endif

#define LNV_FILE_CHUNK_ ((size_t)1u << 30u)          /* the most for one call of the system */

/* A file outlives its platform if the application has it so, so both hold this. */
typedef struct LnvFileCount_ {
    LnvAllocator allocator;
    LnvAtomicU32 refs;                               /* the platform's and one for each file */
} LnvFileCount_;

struct LnvPlatformFile {
    LnvFileCount_ *count;
    LnvFilePart_ part;
    uint32_t flags;
    LnvResult failed;                                /* the first write that was */
    bool touched;
};

/* Of what the system says about a write: the disk is full, or something else. */
static LnvResult lnv_file_failed_(uint32_t error)
{
    return lnv_os_result_(error) == LNV_ERR_NO_SPACE ? LNV_ERR_NO_SPACE : LNV_ERR_IO;
}

static void lnv_file_count_drop_(LnvFileCount_ *c)
{
    if (lnv_atomic_fetch_sub_u32(&c->refs, 1u, LNV_ORDER_ACQ_REL) == 1u) {
        const LnvAllocator a = c->allocator;
        lnv_free(&a, c, sizeof(*c), LNV_ALIGNOF(LnvFileCount_));
    }
}

static void lnv_files_end_(LnvPlatform *p)
{
    const uint32_t open = lnv_atomic_load_u32(&p->files->refs, LNV_ORDER_ACQUIRE) - 1u;
    if (open != 0u) LNV_LOG_ERRORF(p->ctx, "platform", "leak: %u file(s) of lnv_platform_file_open_uri were not closed before their platform", open);
    lnv_file_count_drop_(p->files);
    p->files = NULL;
}

/* One more file; NULL: no memory. */
static LnvFileCount_ *lnv_file_count_take_(LnvPlatform *p)
{
    LnvFileCount_ *c;
    lnv_mutex_lock(&p->wake_mutex);
    c = p->files;
    if (c == NULL) {
        c = (LnvFileCount_ *)lnv_alloc(p->allocator, sizeof(*c), LNV_ALIGNOF(LnvFileCount_));
        if (c != NULL) {
            memset(c, 0, sizeof(*c));
            c->allocator = *p->allocator;
            lnv_atomic_store_u32(&c->refs, 1u, LNV_ORDER_RELAXED);
            p->files_end = lnv_files_end_;
            p->files = c;
        }
    }
    if (c != NULL) (void)lnv_atomic_fetch_add_u32(&c->refs, 1u, LNV_ORDER_RELAXED);
    lnv_mutex_unlock(&p->wake_mutex);
    return c;
}

/* ---- Paths ------------------------------------------------------------------------------------ */

#if defined(_WIN32)

static LnvResult lnv_file_open_path_(const char *path, uint32_t flags, LnvFilePart_ *out)
{
    const bool make = (flags & LNV_PLATFORM_FILE_TRUNCATE) != 0u;
    const DWORD access = ((flags & LNV_PLATFORM_FILE_READ) != 0u ? GENERIC_READ : 0u) | ((flags & LNV_PLATFORM_FILE_WRITE) != 0u ? GENERIC_WRITE : 0u);
    const DWORD share = FILE_SHARE_READ | FILE_SHARE_DELETE | ((flags & LNV_PLATFORM_FILE_WRITE) != 0u ? 0u : FILE_SHARE_WRITE);
    LnvOsChar_ os[LNV_OS_PATH_CHARS_];
    LnvResult r = make ? lnv_os_new_path_(path, os) : lnv_os_path_(path, os);
    HANDLE h;
    if (r != LNV_OK) return r;
    /* Not CREATE_ALWAYS: that fails for a hidden file, and takes away what else is known of the old one. */
    h = CreateFileW(os, access, share, NULL, make ? OPEN_ALWAYS : OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return lnv_os_result_(GetLastError());
    if (make && !SetEndOfFile(h)) {
        r = lnv_os_result_(GetLastError());
        CloseHandle(h);
        return r;
    }
    out->handle = h;
    return LNV_OK;
}

static LnvResult lnv_file_read_(LnvPlatformFile *f, void *buf, size_t size, size_t *out)
{
    DWORD n = 0u;
    if (!ReadFile((HANDLE)f->part.handle, buf, (DWORD)size, &n, NULL)) return GetLastError() == ERROR_BROKEN_PIPE ? LNV_OK : LNV_ERR_IO;
    *out = n;
    return LNV_OK;
}

static LnvResult lnv_file_write_(LnvPlatformFile *f, const void *buf, size_t size, size_t *out)
{
    DWORD n = 0u;
    const BOOL ok = WriteFile((HANDLE)f->part.handle, buf, (DWORD)size, &n, NULL);
    *out = n;
    return ok && n != 0u ? LNV_OK : lnv_file_failed_(ok ? ERROR_WRITE_FAULT : GetLastError());
}

static LnvResult lnv_file_seek_(LnvPlatformFile *f, int64_t offset, LnvSeekOrigin origin, uint64_t *out)
{
    LARGE_INTEGER by, at;
    by.QuadPart = offset;
    if (GetFileType((HANDLE)f->part.handle) != FILE_TYPE_DISK) return LNV_ERR_UNSUPPORTED;
    if (!SetFilePointerEx((HANDLE)f->part.handle, by, &at, origin == LNV_SEEK_SET ? FILE_BEGIN : origin == LNV_SEEK_CUR ? FILE_CURRENT : FILE_END)) {
        return GetLastError() == ERROR_NEGATIVE_SEEK || GetLastError() == ERROR_INVALID_PARAMETER ? LNV_ERR_INVALID_ARGUMENT : LNV_ERR_IO;
    }
    *out = (uint64_t)at.QuadPart;
    return LNV_OK;
}

static LnvResult lnv_file_size_(LnvPlatformFile *f, uint64_t *out)
{
    LARGE_INTEGER n;
    if (GetFileType((HANDLE)f->part.handle) != FILE_TYPE_DISK) return LNV_ERR_UNSUPPORTED;
    if (!GetFileSizeEx((HANDLE)f->part.handle, &n)) return LNV_ERR_IO;
    *out = (uint64_t)n.QuadPart;
    return LNV_OK;
}

static LnvResult lnv_file_close_(LnvPlatformFile *f, bool flush)
{
    LnvResult r = LNV_OK;
    if (flush && !FlushFileBuffers((HANDLE)f->part.handle)) r = lnv_file_failed_(GetLastError());
    if (!CloseHandle((HANDLE)f->part.handle) && r == LNV_OK) r = LNV_ERR_IO;
    return r;
}

#else

static LnvResult lnv_file_open_path_(const char *path, uint32_t flags, LnvFilePart_ *out)
{
    const bool make = (flags & LNV_PLATFORM_FILE_TRUNCATE) != 0u, writes = (flags & LNV_PLATFORM_FILE_WRITE) != 0u;
    const int how = (writes ? (flags & LNV_PLATFORM_FILE_READ) != 0u ? O_RDWR : O_WRONLY : O_RDONLY) | (make ? O_CREAT | O_TRUNC : 0) | O_CLOEXEC;
    LnvOsChar_ os[LNV_OS_PATH_CHARS_];
    struct stat st;
    int fd;
    const LnvResult r = lnv_os_path_(path, os);
    if (r != LNV_OK) return r;
    do {
        fd = open(os, how, 0666);
    } while (fd < 0 && errno == EINTR);
    if (fd < 0) return errno == EISDIR ? LNV_ERR_ACCESS_DENIED : lnv_os_result_((uint32_t)errno);
    if (fstat(fd, &st) == 0 && S_ISDIR(st.st_mode)) {        /* as Windows says it */
        close(fd);
        return LNV_ERR_ACCESS_DENIED;
    }
    out->fd = fd;
    return LNV_OK;
}

static LnvResult lnv_file_read_(LnvPlatformFile *f, void *buf, size_t size, size_t *out)
{
    ssize_t n;
    do {
        n = read(f->part.fd, buf, size);
    } while (n < 0 && errno == EINTR);
    if (n < 0) return LNV_ERR_IO;
    *out = (size_t)n;
    return LNV_OK;
}

static LnvResult lnv_file_write_(LnvPlatformFile *f, const void *buf, size_t size, size_t *out)
{
    ssize_t n;
    do {
        n = write(f->part.fd, buf, size);
    } while (n < 0 && errno == EINTR);
    if (n <= 0) return lnv_file_failed_((uint32_t)(n < 0 ? errno : EIO));
    *out = (size_t)n;
    return LNV_OK;
}

static LnvResult lnv_file_seek_(LnvPlatformFile *f, int64_t offset, LnvSeekOrigin origin, uint64_t *out)
{
    const off_t at = lseek(f->part.fd, (off_t)offset, origin == LNV_SEEK_SET ? SEEK_SET : origin == LNV_SEEK_CUR ? SEEK_CUR : SEEK_END);
    if (at < 0) return errno == ESPIPE ? LNV_ERR_UNSUPPORTED : errno == EINVAL ? LNV_ERR_INVALID_ARGUMENT : LNV_ERR_IO;
    *out = (uint64_t)at;
    return LNV_OK;
}

static LnvResult lnv_file_size_(LnvPlatformFile *f, uint64_t *out)
{
    struct stat st;
    if (fstat(f->part.fd, &st) != 0) return LNV_ERR_IO;
    if (!S_ISREG(st.st_mode)) return LNV_ERR_UNSUPPORTED;
    *out = (uint64_t)st.st_size;
    return LNV_OK;
}

static LnvResult lnv_file_close_(LnvPlatformFile *f, bool flush)
{
    LnvResult r = LNV_OK;
    if (flush && lnv_os_flush_(f->part.fd) != 0 && errno != EINVAL && errno != ENOTSUP) r = lnv_file_failed_((uint32_t)errno);       /* a pipe has nothing to flush */
    if (close(f->part.fd) != 0 && errno != EINTR && r == LNV_OK) r = lnv_file_failed_((uint32_t)errno);
    return r;
}

#endif

/* ---- The functions ---------------------------------------------------------------------------- */

static LnvResult lnv_file_check_(LnvPlatform *p, const char *uri, uint32_t flags, const char *fn)
{
    const size_t len = strlen(uri);
    if (len > LNV_PLATFORM_MAX_URI_BYTES) {
        return lnv_platform_fail_(p, LNV_ERR_LIMIT_EXCEEDED, "%s: more than %u bytes", fn, (unsigned)LNV_PLATFORM_MAX_URI_BYTES);
    }
    if (len == 0u || !lnv_utf8_validate(uri, len, NULL)) return lnv_platform_fail_(p, LNV_ERR_INVALID_ARGUMENT, "%s: no name in UTF-8", fn);
    if ((flags & ~(LNV_PLATFORM_FILE_READ | LNV_PLATFORM_FILE_WRITE | LNV_PLATFORM_FILE_TRUNCATE)) != 0u ||
        (flags & (LNV_PLATFORM_FILE_READ | LNV_PLATFORM_FILE_WRITE)) == 0u ||
        ((flags & LNV_PLATFORM_FILE_TRUNCATE) != 0u && (flags & LNV_PLATFORM_FILE_WRITE) == 0u)) {
        return lnv_platform_fail_(p, LNV_ERR_INVALID_ARGUMENT, "%s: flags 0x%x: READ or WRITE, and TRUNCATE only with WRITE", fn, (unsigned)flags);
    }
    if (strncmp(uri, "content:", 8u) == 0 && p->be->file_open == NULL) {
        return lnv_platform_fail_(p, LNV_ERR_UNSUPPORTED, "%s: a content: URI, with the %s backend", fn, p->be->name);
    }
    return LNV_OK;
}

/* Where the system has paths as well as addresses, the backend gets the addresses. */
static bool lnv_file_is_path_(const LnvPlatform *p, const char *uri)
{
    return p->be->file_open == NULL || (p->be->file_paths && !lnv_mobile_is_uri_(uri));
}

LnvResult lnv_platform_file_open_uri(LnvPlatform *platform, const char *uri_utf8, uint32_t open_flags, LnvPlatformFile **out_file)
{
    static const char fn[] = "lnv_platform_file_open_uri";
    LnvFileCount_ *count;
    LnvPlatformFile *f;
    LnvResult r;
    if (out_file != NULL) *out_file = NULL;
    LNV_VERIFY_ARG(platform != NULL && uri_utf8 != NULL && out_file != NULL);
    r = lnv_file_check_(platform, uri_utf8, open_flags, fn);
    if (r != LNV_OK) return r;
    count = lnv_file_count_take_(platform);
    if (count == NULL) return lnv_platform_fail_(platform, LNV_ERR_OUT_OF_MEMORY, "%s: out of memory", fn);
    f = (LnvPlatformFile *)lnv_alloc(&count->allocator, sizeof(*f), LNV_ALIGNOF(LnvPlatformFile));
    if (f == NULL) {
        lnv_file_count_drop_(count);
        return lnv_platform_fail_(platform, LNV_ERR_OUT_OF_MEMORY, "%s: out of memory", fn);
    }
    memset(f, 0, sizeof(*f));
    f->count = count;
    f->flags = open_flags;
    f->touched = (open_flags & LNV_PLATFORM_FILE_TRUNCATE) != 0u;
    if (!lnv_file_is_path_(platform, uri_utf8)) {
        r = platform->be->file_open(platform, uri_utf8, open_flags, &f->part);
    } else {
        r = lnv_file_open_path_(uri_utf8, open_flags, &f->part);
        if (r != LNV_OK) (void)lnv_platform_fail_(platform, r, "%s: %s", fn, lnv_result_name(r));      /* the name is not for the log */
    }
    if (r != LNV_OK) {
        lnv_free(&count->allocator, f, sizeof(*f), LNV_ALIGNOF(LnvPlatformFile));
        lnv_file_count_drop_(count);
        return r;
    }
    *out_file = f;
    return LNV_OK;
}

LnvResult lnv_platform_file_display_name(LnvPlatform *platform, const char *uri_utf8, LnvStrBuf *out_name)
{
    static const char fn[] = "lnv_platform_file_display_name";
    LnvStr name;
    LnvResult r;
    LNV_VERIFY_ARG(platform != NULL && uri_utf8 != NULL && out_name != NULL);
    r = lnv_file_check_(platform, uri_utf8, LNV_PLATFORM_FILE_READ, fn);
    if (r != LNV_OK) return r;
    if (!lnv_file_is_path_(platform, uri_utf8)) return platform->be->file_name(platform, uri_utf8, out_name);
    name = lnv_file_path_name(lnv_str_from_cstr(uri_utf8));
    if (name.len == 0u) return lnv_platform_fail_(platform, LNV_ERR_INVALID_ARGUMENT, "%s: a path without a name", fn);
    r = lnv_strbuf_append(out_name, name);
    return r == LNV_OK ? r : lnv_platform_fail_(platform, r, "%s: out of memory", fn);
}

LnvResult lnv_platform_file_persist_uri(LnvPlatform *platform, const char *uri_utf8, uint32_t open_flags, LnvStrBuf *out_token)
{
    static const char fn[] = "lnv_platform_file_persist_uri";
    LnvStrBuf full, plain;
    LnvStr path;
    LnvResult r;
    LNV_VERIFY_ARG(platform != NULL && uri_utf8 != NULL && out_token != NULL);
    r = lnv_file_check_(platform, uri_utf8, open_flags, fn);
    if (r != LNV_OK) return r;
    if (!lnv_file_is_path_(platform, uri_utf8)) return platform->be->file_token(platform, uri_utf8, open_flags, out_token);
    lnv_strbuf_init(&full, platform->allocator);
    lnv_strbuf_init(&plain, platform->allocator);
    path = lnv_str_from_cstr(uri_utf8);
    if (!lnv_file_path_is_absolute(path)) {
        r = lnv_fs_current_dir(&full);
        if (r == LNV_OK) r = lnv_file_path_append(&full, path);
        path = lnv_strbuf_view(&full);
    }
    if (r == LNV_OK) r = lnv_file_path_normalize(path, &plain);
    if (r == LNV_OK && plain.len > LNV_PLATFORM_MAX_URI_BYTES) r = LNV_ERR_LIMIT_EXCEEDED;
    if (r == LNV_OK) r = lnv_strbuf_append(out_token, lnv_strbuf_view(&plain));
    lnv_strbuf_destroy(&plain);
    lnv_strbuf_destroy(&full);
    return r == LNV_OK ? r : lnv_platform_fail_(platform, r, "%s: %s", fn, lnv_result_name(r));
}

LnvResult lnv_platform_file_read(LnvPlatformFile *file, void *buf, size_t size, size_t *out_read)
{
    if (out_read != NULL) *out_read = 0u;
    LNV_VERIFY_ARG(file != NULL && out_read != NULL && (buf != NULL || size == 0u));
    if ((file->flags & LNV_PLATFORM_FILE_READ) == 0u) return LNV_ERR_UNSUPPORTED;
    return size == 0u ? LNV_OK : lnv_file_read_(file, buf, size < LNV_FILE_CHUNK_ ? size : LNV_FILE_CHUNK_, out_read);
}

LnvResult lnv_platform_file_write(LnvPlatformFile *file, const void *buf, size_t size, size_t *out_written)
{
    LnvResult r = LNV_OK;
    size_t done = 0u;
    if (out_written != NULL) *out_written = 0u;
    LNV_VERIFY_ARG(file != NULL && (buf != NULL || size == 0u));
    if ((file->flags & LNV_PLATFORM_FILE_WRITE) == 0u) return LNV_ERR_UNSUPPORTED;
    while (done < size && r == LNV_OK) {
        const size_t left = size - done;
        size_t n = 0u;
        r = lnv_file_write_(file, (const uint8_t *)buf + done, left < LNV_FILE_CHUNK_ ? left : LNV_FILE_CHUNK_, &n);
        done += n;
        if (n != 0u) file->touched = true;
    }
    if (r != LNV_OK && file->failed == LNV_OK) file->failed = r;
    if (out_written != NULL) *out_written = done;
    return r;
}

LnvResult lnv_platform_file_seek(LnvPlatformFile *file, int64_t offset, LnvSeekOrigin origin, uint64_t *out_pos)
{
    uint64_t at = 0u;
    LnvResult r;
    LNV_VERIFY_ARG(file != NULL && origin <= LNV_SEEK_END);
    r = lnv_file_seek_(file, offset, origin, &at);
    if (r == LNV_OK && out_pos != NULL) *out_pos = at;
    return r;
}

LnvResult lnv_platform_file_size(LnvPlatformFile *file, uint64_t *out_size)
{
    LNV_VERIFY_ARG(file != NULL && out_size != NULL);
    return lnv_file_size_(file, out_size);
}

LnvResult lnv_platform_file_close(LnvPlatformFile *file)
{
    LnvFileCount_ *count;
    LnvResult r = LNV_OK, shut;
    if (file == NULL) return LNV_OK;
    count = file->count;
    if (file->part.close != NULL) r = file->part.close(file->part.state, file->touched && file->failed == LNV_OK);
    shut = lnv_file_close_(file, file->touched && file->part.close == NULL);
    if (r == LNV_OK) r = file->failed != LNV_OK ? file->failed : shut;
    lnv_free(&count->allocator, file, sizeof(*file), LNV_ALIGNOF(LnvPlatformFile));
    lnv_file_count_drop_(count);
    return r;
}
