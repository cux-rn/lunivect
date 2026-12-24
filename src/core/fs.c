/*
 * Lunivect Core - path normalization and file systems.
 * SPDX-License-Identifier: MIT
 */
#include "lunivect/core/fs.h"
#include "lunivect/core/text.h"
#include "lunivect/core/time.h"
#include "os.h"

#include <string.h>

#if !defined(LNV_PLATFORM_WINDOWS)
#  include <sys/mman.h>
#  if defined(LNV_PLATFORM_LINUX)
#    include <sys/syscall.h>
#  elif defined(LNV_PLATFORM_APPLE)
#    include <dirent.h>
#    include <sys/param.h>
#  endif
#endif

/* ==== Path normalization ================================================================= */

static char lnv_fs_lower_(char c)
{
    return (c >= 'A' && c <= 'Z') ? (char)(c - 'A' + 'a') : c;
}

static bool lnv_fs_ieq_(const char *a, size_t len, const char *lit)
{
    size_t i;
    for (i = 0; i < len; ++i) {
        if (lit[i] == '\0' || lnv_fs_lower_(a[i]) != lit[i]) return false;
    }
    return lit[len] == '\0';
}

/* Windows reserves these device names regardless of extension ("con.txt" opens CON). */
static bool lnv_fs_is_device_name_(const char *seg, size_t len)
{
    static const char *const names[] = {"con", "prn", "aux", "nul", "conin$", "conout$"};
    size_t base = 0, i;
    while (base < len && seg[base] != '.') ++base;
    while (base > 0 && seg[base - 1u] == ' ') --base;   /* "nul .txt" */
    for (i = 0; i < LNV_ARRAY_COUNT(names); ++i) {
        if (lnv_fs_ieq_(seg, base, names[i])) return true;
    }
    if (base == 4u && (lnv_fs_ieq_(seg, 3u, "com") || lnv_fs_ieq_(seg, 3u, "lpt"))) {
        if (seg[3] >= '0' && seg[3] <= '9') return true;
    }
    /* COM¹ COM² COM³ LPT¹ ... (superscript digits, UTF-8 C2 B9 / C2 B2 / C2 B3) */
    if (base == 5u && (lnv_fs_ieq_(seg, 3u, "com") || lnv_fs_ieq_(seg, 3u, "lpt")) &&
        (unsigned char)seg[3] == 0xC2u &&
        ((unsigned char)seg[4] == 0xB9u || (unsigned char)seg[4] == 0xB2u || (unsigned char)seg[4] == 0xB3u)) {
        return true;
    }
    return false;
}

static bool lnv_fs_segment_ok_(const char *seg, size_t len)
{
    size_t i;
    if (len == 0) return false;
    for (i = 0; i < len; ++i) {
        unsigned char c = (unsigned char)seg[i];
        if (c < 0x20u || c == 0x7Fu) return false;
        if (c == ':' || c == '*' || c == '?' || c == '"' || c == '<' || c == '>' || c == '|' || c == '\\') return false;
    }
    if (seg[len - 1u] == '.' || seg[len - 1u] == ' ') return false;   /* Windows silently strips these */
    return !lnv_fs_is_device_name_(seg, len);
}

LnvResult lnv_path_normalize(const char *path, size_t len, char *out, size_t out_cap, size_t *out_len)
{
    size_t seg_start[LNV_PATH_MAX_SEGMENTS];
    size_t depth = 0, o = 0, i = 0, segments_seen = 0;
    if (out_len != NULL) *out_len = 0;
    LNV_VERIFY_ARG(path != NULL || len == 0);
    LNV_VERIFY_ARG(out != NULL && out_len != NULL);
    if (len == 0) return LNV_ERR_INVALID_ARGUMENT;
    if (len > LNV_PATH_MAX_BYTES) return LNV_ERR_LIMIT_EXCEEDED;
    if (!lnv_utf8_validate(path, len, NULL)) return LNV_ERR_INVALID_ARGUMENT;
    if (path[0] == '/' || path[0] == '\\') return LNV_ERR_INVALID_ARGUMENT;              /* absolute */
    if (len >= 2u && path[1] == ':') return LNV_ERR_INVALID_ARGUMENT;                     /* drive letter */
    if (memchr(path, '\0', len) != NULL) return LNV_ERR_INVALID_ARGUMENT;

    while (i < len) {
        size_t start = i, seg_len;
        while (i < len && path[i] != '/') ++i;
        seg_len = i - start;
        if (i < len) ++i;   /* skip '/' */
        if (seg_len == 0 || (seg_len == 1u && path[start] == '.')) continue;
        if (++segments_seen > LNV_PATH_MAX_SEGMENTS * 4u) return LNV_ERR_LIMIT_EXCEEDED;
        if (seg_len == 2u && path[start] == '.' && path[start + 1u] == '.') {
            if (depth == 0) return LNV_ERR_ACCESS_DENIED;   /* would escape the root */
            depth--;
            o = seg_start[depth] == 0 ? 0 : seg_start[depth] - 1u;   /* drop "/seg" */
            continue;
        }
        if (!lnv_fs_segment_ok_(path + start, seg_len)) return LNV_ERR_INVALID_ARGUMENT;
        if (depth >= LNV_PATH_MAX_SEGMENTS) return LNV_ERR_LIMIT_EXCEEDED;
        if (o != 0) {
            if (o + 1u > out_cap) return LNV_ERR_LIMIT_EXCEEDED;
            out[o++] = '/';
        }
        if (o + seg_len > out_cap) return LNV_ERR_LIMIT_EXCEEDED;
        seg_start[depth++] = o;
        memcpy(out + o, path + start, seg_len);
        o += seg_len;
    }
    if (o == 0) return LNV_ERR_INVALID_ARGUMENT;   /* resolved to the root itself */
    if (o + 1u > out_cap) return LNV_ERR_LIMIT_EXCEEDED;
    out[o] = '\0';
    *out_len = o;
    return LNV_OK;
}

LnvResult lnv_res_uri_to_path(const char *uri, size_t len, char *out, size_t out_cap, size_t *out_len)
{
    static const char prefix[] = "res://";
    const size_t plen = sizeof(prefix) - 1u;
    if (out_len != NULL) *out_len = 0;
    LNV_VERIFY_ARG(uri != NULL && out != NULL && out_len != NULL);
    if (len < plen || memcmp(uri, prefix, plen) != 0) return LNV_ERR_INVALID_ARGUMENT;
    return lnv_path_normalize(uri + plen, len - plen, out, out_cap, out_len);
}

/* ==== Native file system ===================================================================
 * LnvFile* encodes the OS handle directly (no allocation): Windows HANDLE, POSIX fd + 1.
 */

/* A whole file must be addressable. Written with #if so 64-bit compilers do not warn about
 * a comparison that is always false there (-Wtype-limits). */
static bool lnv_fs_fits_size_(uint64_t size)
{
#if SIZE_MAX < UINT64_MAX
    return size <= (uint64_t)SIZE_MAX;
#else
    LNV_UNUSED(size);
    return true;
#endif
}

#if defined(LNV_PLATFORM_WINDOWS)

static LnvResult lnv_fs_win_error_(DWORD e)
{
    switch (e) {
    case ERROR_FILE_NOT_FOUND:
    case ERROR_PATH_NOT_FOUND:
    case ERROR_INVALID_NAME: return LNV_ERR_NOT_FOUND;
    case ERROR_ACCESS_DENIED:
    case ERROR_SHARING_VIOLATION: return LNV_ERR_ACCESS_DENIED;
    case ERROR_NOT_ENOUGH_MEMORY:
    case ERROR_OUTOFMEMORY: return LNV_ERR_OUT_OF_MEMORY;
    default: return LNV_ERR_IO;
    }
}

static LnvResult lnv_fs_native_open_(void *user, const char *path, LnvFile **out_file)
{
    WCHAR wide_stack[512];
    WCHAR *wide = wide_stack;
    size_t len = strlen(path), wlen = 0;
    HANDLE h;
    LnvResult r;
    const LnvAllocator *a = lnv_default_allocator();
    LNV_UNUSED(user);
    *out_file = NULL;
    r = lnv_utf8_to_utf16(path, len, NULL, 0, &wlen);
    if (r != LNV_OK) return LNV_ERR_INVALID_ARGUMENT;
    if (wlen >= 32767u) return LNV_ERR_LIMIT_EXCEEDED;
    if (wlen + 1u > LNV_ARRAY_COUNT(wide_stack)) {
        wide = (WCHAR *)lnv_alloc_array(a, wlen + 1u, sizeof(WCHAR), LNV_ALIGNOF(WCHAR));
        if (wide == NULL) return LNV_ERR_OUT_OF_MEMORY;
    }
    (void)lnv_utf8_to_utf16(path, len, (uint16_t *)wide, wlen, &wlen);
    wide[wlen] = 0;
    h = CreateFileW(wide, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        /* A directory cannot be opened like this. The other systems call that "not found". */
        const DWORD err = GetLastError();
        const DWORD attributes = err == ERROR_ACCESS_DENIED ? GetFileAttributesW(wide) : INVALID_FILE_ATTRIBUTES;
        const bool folder = attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0u;
        r = folder ? LNV_ERR_NOT_FOUND : lnv_fs_win_error_(err);
    }
    if (wide != wide_stack) lnv_free(a, wide, (wlen + 1u) * sizeof(WCHAR), LNV_ALIGNOF(WCHAR));
    if (r != LNV_OK) return r;
    *out_file = (LnvFile *)(void *)h;
    return LNV_OK;
}

static LnvResult lnv_fs_native_read_(void *user, LnvFile *file, void *dst, size_t size, size_t *out_read)
{
    size_t total = 0;
    LNV_UNUSED(user);
    while (total < size) {
        DWORD chunk = (DWORD)((size - total) > 0x40000000u ? 0x40000000u : (size - total));
        DWORD got = 0;
        if (!ReadFile((HANDLE)(void *)file, (unsigned char *)dst + total, chunk, &got, NULL)) {
            *out_read = total;
            return lnv_fs_win_error_(GetLastError());
        }
        if (got == 0) break;
        total += got;
    }
    *out_read = total;
    return LNV_OK;
}

static LnvResult lnv_fs_native_size_(void *user, LnvFile *file, uint64_t *out_size)
{
    LARGE_INTEGER s;
    LNV_UNUSED(user);
    if (!GetFileSizeEx((HANDLE)(void *)file, &s)) return lnv_fs_win_error_(GetLastError());
    *out_size = (uint64_t)s.QuadPart;
    return LNV_OK;
}

static void lnv_fs_native_close_(void *user, LnvFile *file)
{
    LNV_UNUSED(user);
    if (file != NULL) (void)CloseHandle((HANDLE)(void *)file);
}

static LnvResult lnv_fs_native_map_(void *user, LnvFile *file, const void **out_data, uint64_t *out_size)
{
    LARGE_INTEGER s;
    HANDLE mapping;
    void *view;
    DWORD err;
    LNV_UNUSED(user);
    *out_data = NULL;
    *out_size = 0;
    if (!GetFileSizeEx((HANDLE)(void *)file, &s)) return lnv_fs_win_error_(GetLastError());
    if (s.QuadPart == 0) return LNV_OK;   /* CreateFileMapping rejects empty files */
    if (!lnv_fs_fits_size_((uint64_t)s.QuadPart)) return LNV_ERR_LIMIT_EXCEEDED;
    mapping = CreateFileMappingW((HANDLE)(void *)file, NULL, PAGE_READONLY, 0, 0, NULL);
    if (mapping == NULL) return lnv_fs_win_error_(GetLastError());
    view = MapViewOfFile(mapping, FILE_MAP_READ, 0, 0, 0);
    err = GetLastError();
    (void)CloseHandle(mapping);   /* the view keeps the section alive */
    if (view == NULL) return lnv_fs_win_error_(err);
    *out_data = view;
    *out_size = (uint64_t)s.QuadPart;
    return LNV_OK;
}

static void lnv_fs_native_unmap_(void *user, const void *data, uint64_t size)
{
    LNV_UNUSED(user);
    LNV_UNUSED(size);
    if (data != NULL) (void)UnmapViewOfFile(data);
}

static LnvResult lnv_fs_native_seek_(void *user, LnvFile *file, uint64_t offset)
{
    LARGE_INTEGER sz;
    LARGE_INTEGER pos;
    LNV_UNUSED(user);
    if (file == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (!GetFileSizeEx((HANDLE)(void *)file, &sz)) return lnv_fs_win_error_(GetLastError());
    if (sz.QuadPart < 0 || offset > (uint64_t)sz.QuadPart) return LNV_ERR_INVALID_ARGUMENT;
    pos.QuadPart = (LONGLONG)offset;
    if (!SetFilePointerEx((HANDLE)(void *)file, pos, NULL, FILE_BEGIN)) return lnv_fs_win_error_(GetLastError());
    return LNV_OK;
}

/* The final path of `h` (FILE_NAME_NORMALIZED, DOS volume name). *out_path is `stack_buf` or an
 * allocation of *out_cap WCHARs from the default allocator, which the caller frees even on error. */
static LnvResult lnv_fs_final_path_(HANDLE h, WCHAR *stack_buf, DWORD stack_cap, WCHAR **out_path, DWORD *out_cap,
                                    DWORD *out_len)
{
    const DWORD flags = FILE_NAME_NORMALIZED | VOLUME_NAME_DOS;
    WCHAR *p = stack_buf;
    DWORD cap = stack_cap;
    DWORD n = GetFinalPathNameByHandleW(h, p, cap, flags);
    if (n >= cap) {   /* too small: n is the required size including the terminator */
        cap = n;
        p = (WCHAR *)lnv_alloc_array(lnv_default_allocator(), cap, sizeof(WCHAR), LNV_ALIGNOF(WCHAR));
        if (p == NULL) {
            *out_path = stack_buf;
            *out_cap = stack_cap;
            *out_len = 0;
            return LNV_ERR_OUT_OF_MEMORY;
        }
        n = GetFinalPathNameByHandleW(h, p, cap, flags);
        if (n >= cap) n = 0;
    }
    *out_path = p;
    *out_cap = cap;
    *out_len = n;
    /* Fail closed (KI-012): volumes/drivers that do not support GetFinalPathNameByHandleW
     * (e.g. some network or virtual drives) cannot be verified for exact casing or links. */
    return n == 0 ? LNV_ERR_IO : LNV_OK;
}

static void lnv_fs_final_path_free_(WCHAR *path, const WCHAR *stack_buf, DWORD cap)
{
    if (path != stack_buf) lnv_free(lnv_default_allocator(), path, (size_t)cap * sizeof(WCHAR), LNV_ALIGNOF(WCHAR));
}

/*
 * Resource names are case-sensitive everywhere (see LnvDirFileSystem). NTFS is not, and links and
 * junctions under the root can lead anywhere, so the file's final path, as stored on disk, must be
 * exactly the root's own final path, a separator and the requested relative path. Any difference
 * means the request only worked because of case folding, an 8.3 alias or a link (KI-008, KI-080).
 * The root itself may be reached through a link: its final path is resolved on every open.
 */
static LnvResult lnv_fs_check_exact_name_(HANDLE h, const char *root, size_t root_len, const char *rel,
                                          size_t rel_len)
{
    WCHAR file_stack[1024], root_stack[512];
    WCHAR rel_w[LNV_PATH_MAX_BYTES + 1u], root_w[LNV_PATH_MAX_BYTES + 1u];
    WCHAR *file_path = file_stack, *root_path = root_stack;
    DWORD file_cap = (DWORD)LNV_ARRAY_COUNT(file_stack), root_cap = (DWORD)LNV_ARRAY_COUNT(root_stack);
    DWORD n = 0, rn = 0;
    size_t wlen = 0, root_wlen = 0, sep, i;
    HANDLE root_h;
    LnvResult r;
    if (lnv_utf8_to_utf16(rel, rel_len, (uint16_t *)rel_w, LNV_ARRAY_COUNT(rel_w), &wlen) != LNV_OK ||
        lnv_utf8_to_utf16(root, root_len, (uint16_t *)root_w, LNV_ARRAY_COUNT(root_w) - 1u, &root_wlen) != LNV_OK) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    root_w[root_wlen] = 0;
    for (i = 0; i < wlen; ++i) {
        if (rel_w[i] == L'/') rel_w[i] = L'\\';
    }
    root_h = CreateFileW(root_w, FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                         OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
    if (root_h == INVALID_HANDLE_VALUE) return lnv_fs_win_error_(GetLastError());
    r = lnv_fs_final_path_(root_h, root_stack, root_cap, &root_path, &root_cap, &rn);
    (void)CloseHandle(root_h);
    if (r == LNV_OK) r = lnv_fs_final_path_(h, file_stack, file_cap, &file_path, &file_cap, &n);
    if (r == LNV_OK) {
        sep = root_path[rn - 1u] == L'\\' ? 0u : 1u;   /* a drive root ends in a separator */
        if ((size_t)n != (size_t)rn + sep + wlen || memcmp(file_path, root_path, (size_t)rn * sizeof(WCHAR)) != 0 ||
            (sep != 0u && file_path[rn] != L'\\') ||
            memcmp(file_path + rn + sep, rel_w, wlen * sizeof(WCHAR)) != 0) {
            r = LNV_ERR_NOT_FOUND;
        }
    }
    lnv_fs_final_path_free_(file_path, file_stack, file_cap);
    lnv_fs_final_path_free_(root_path, root_stack, root_cap);
    return r;
}

#else

static LnvResult lnv_fs_errno_(int e)
{
    switch (e) {
    case ENOENT:
    case ENOTDIR: return LNV_ERR_NOT_FOUND;
    case EACCES:
    case EPERM: return LNV_ERR_ACCESS_DENIED;
    case ENOMEM: return LNV_ERR_OUT_OF_MEMORY;
    case ENAMETOOLONG: return LNV_ERR_LIMIT_EXCEEDED;
    default: return LNV_ERR_IO;
    }
}

static LnvResult lnv_fs_native_open_(void *user, const char *path, LnvFile **out_file)
{
    int fd;
    struct stat st;
    LNV_UNUSED(user);
    *out_file = NULL;
    do {
        fd = open(path, O_RDONLY | O_CLOEXEC);
    } while (fd < 0 && errno == EINTR);
    if (fd < 0) return lnv_fs_errno_(errno);
    if (fstat(fd, &st) != 0 || S_ISDIR(st.st_mode)) {
        (void)close(fd);
        return LNV_ERR_NOT_FOUND;
    }
    *out_file = (LnvFile *)(uintptr_t)(fd + 1);
    return LNV_OK;
}

static int lnv_fs_fd_(LnvFile *file)
{
    return (int)(uintptr_t)file - 1;
}

static LnvResult lnv_fs_native_read_(void *user, LnvFile *file, void *dst, size_t size, size_t *out_read)
{
    size_t total = 0;
    LNV_UNUSED(user);
    while (total < size) {
        size_t chunk = size - total > 0x40000000u ? 0x40000000u : size - total;
        ssize_t got = read(lnv_fs_fd_(file), (unsigned char *)dst + total, chunk);
        if (got < 0) {
            if (errno == EINTR) continue;
            *out_read = total;
            return lnv_fs_errno_(errno);
        }
        if (got == 0) break;
        total += (size_t)got;
    }
    *out_read = total;
    return LNV_OK;
}

static LnvResult lnv_fs_native_size_(void *user, LnvFile *file, uint64_t *out_size)
{
    struct stat st;
    LNV_UNUSED(user);
    if (fstat(lnv_fs_fd_(file), &st) != 0) return lnv_fs_errno_(errno);
    *out_size = (uint64_t)st.st_size;
    return LNV_OK;
}

static void lnv_fs_native_close_(void *user, LnvFile *file)
{
    LNV_UNUSED(user);
    if (file != NULL) (void)close(lnv_fs_fd_(file));
}

static LnvResult lnv_fs_native_map_(void *user, LnvFile *file, const void **out_data, uint64_t *out_size)
{
    struct stat st;
    void *p;
    LNV_UNUSED(user);
    *out_data = NULL;
    *out_size = 0;
    if (fstat(lnv_fs_fd_(file), &st) != 0) return lnv_fs_errno_(errno);
    if (st.st_size == 0) return LNV_OK;   /* mmap rejects zero length */
    if (!lnv_fs_fits_size_((uint64_t)st.st_size)) return LNV_ERR_LIMIT_EXCEEDED;
    p = mmap(NULL, (size_t)st.st_size, PROT_READ, MAP_PRIVATE, lnv_fs_fd_(file), 0);
    if (p == MAP_FAILED) return lnv_fs_errno_(errno);
    *out_data = p;
    *out_size = (uint64_t)st.st_size;
    return LNV_OK;
}

static void lnv_fs_native_unmap_(void *user, const void *data, uint64_t size)
{
    void *p;
    LNV_UNUSED(user);
    if (data == NULL) return;
    memcpy(&p, &data, sizeof(p));   /* munmap takes a non-const pointer */
    (void)munmap(p, (size_t)size);
}

static LnvResult lnv_fs_native_seek_(void *user, LnvFile *file, uint64_t offset)
{
    struct stat st;
    off_t target;
    LNV_UNUSED(user);
    if (file == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (fstat(lnv_fs_fd_(file), &st) != 0) return lnv_fs_errno_(errno);
    if (st.st_size < 0 || offset > (uint64_t)st.st_size) return LNV_ERR_INVALID_ARGUMENT;
    target = (off_t)offset;
    if (target < 0 || (uint64_t)target != offset) return LNV_ERR_LIMIT_EXCEEDED;
    if (lseek(lnv_fs_fd_(file), target, SEEK_SET) == (off_t)-1) return lnv_fs_errno_(errno);
    return LNV_OK;
}

#if defined(LNV_PLATFORM_APPLE)
/* Verify that `dir_fd` contains a directory entry whose on-disk catalog name matches `name`
 * byte-for-byte. Reads directory entries directly via fdopendir/readdir rather than the vnode
 * name cache (F_GETPATH/vn_getpath), so strict case-sensitivity holds even on cold-cache
 * case-insensitive APFS volumes. */
static LnvResult lnv_fs_apple_dir_has_exact_(int dir_fd, const char *name, size_t name_len)
{
    int dup_fd = fcntl(dir_fd, F_DUPFD_CLOEXEC, 0);
    DIR *dir;
    struct dirent *ent;
    bool found = false;
    if (dup_fd < 0) return lnv_fs_errno_(errno);
    (void)lseek(dup_fd, 0, SEEK_SET);
    dir = fdopendir(dup_fd);
    if (dir == NULL) {
        int e = errno;
        (void)close(dup_fd);
        return lnv_fs_errno_(e);
    }
    for (;;) {
        errno = 0;
        ent = readdir(dir);
        if (ent == NULL) {
            int e = errno;
            (void)closedir(dir);
            if (e != 0) return lnv_fs_errno_(e);
            break;
        }
        if (strlen(ent->d_name) == name_len && memcmp(ent->d_name, name, name_len) == 0) {
            found = true;
            (void)closedir(dir);
            break;
        }
    }
    return found ? LNV_OK : LNV_ERR_NOT_FOUND;
}
#endif

/* What cannot be opened for reading because of what it is gives "not found": links, sockets, some devices. */
static LnvResult lnv_fs_open_error_(int e)
{
    if (e == ELOOP || e == ENXIO || e == ENODEV || e == EOPNOTSUPP) return LNV_ERR_NOT_FOUND;
    return lnv_fs_errno_(e);
}

#define LNV_FS_LEASE_POLL_NS_ (5 * LNV_NS_PER_MS)
#define LNV_FS_LEASE_POLLS_ 12000u   /* a minute; Linux takes a lease away after 45 s unless that was changed */

/*
 * Files are opened without waiting (O_NONBLOCK): a FIFO would block until somebody writes to it (KI-383). Afterwards everything but
 * regular files is refused, and for those the flag has no effect. One exception: while another process has a lease on a regular
 * file, Linux gives EWOULDBLOCK and asks the holder to give it up. That is waited for by trying again, still without blocking,
 * because the name may lead to something else by then.
 */
static bool lnv_fs_open_again_(int e, uint32_t *polls)
{
    if (e == EINTR) return true;
    if (e != EWOULDBLOCK || *polls >= LNV_FS_LEASE_POLLS_) return false;
    ++*polls;
    lnv_sleep_ns(LNV_FS_LEASE_POLL_NS_);
    return true;
}

/*
 * KI-008: POSIX directory-rooted open must refuse any symlink inside the root (whether pointing
 * outside or inside the root, multi-hop, or cyclic) with LNV_ERR_NOT_FOUND, matching the Windows
 * LnvDirFileSystem contract. The root path itself may traverse symlinks (e.g. /tmp -> /private/tmp
 * on macOS), so only components below `root` are opened without following symlinks.
 */
static LnvResult lnv_fs_dir_open_walk_(int root_fd, const char *rel, int *out_fd)
{
    int cur_fd = root_fd;
    const char *p = rel;
    *out_fd = -1;
    for (;;) {
        const char *slash = strchr(p, '/');
        char seg[LNV_PATH_MAX_BYTES + 1u];
        size_t seg_len;
        int next_fd;
        bool is_last = (slash == NULL);
        seg_len = is_last ? strlen(p) : (size_t)(slash - p);
        if (seg_len == 0u || seg_len >= sizeof(seg)) {
            if (cur_fd != root_fd) (void)close(cur_fd);
            return LNV_ERR_INVALID_ARGUMENT;
        }
        memcpy(seg, p, seg_len);
        seg[seg_len] = '\0';
        /* The caller has normalized the path. Here nothing else would stop "..": O_NOFOLLOW does not. */
        if (strcmp(seg, ".") == 0 || strcmp(seg, "..") == 0) {
            if (cur_fd != root_fd) (void)close(cur_fd);
            return LNV_ERR_ACCESS_DENIED;
        }
#if defined(LNV_PLATFORM_APPLE)
        {
            LnvResult cr = lnv_fs_apple_dir_has_exact_(cur_fd, seg, seg_len);
            if (cr != LNV_OK) {
                if (cur_fd != root_fd) (void)close(cur_fd);
                return cr;
            }
        }
#endif
        if (!is_last) {
            int e;
            do {
                next_fd = openat(cur_fd, seg, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
            } while (next_fd < 0 && errno == EINTR);
            e = errno;
            if (cur_fd != root_fd) (void)close(cur_fd);
            if (next_fd < 0) return lnv_fs_open_error_(e);
            cur_fd = next_fd;
            p = slash + 1;
        } else {
            uint32_t polls = 0;
            int e = 0;
            do {
                next_fd = openat(cur_fd, seg, O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
                if (next_fd < 0) e = errno;
            } while (next_fd < 0 && lnv_fs_open_again_(e, &polls));
            if (cur_fd != root_fd) (void)close(cur_fd);
            if (next_fd < 0) return lnv_fs_open_error_(e);
            *out_fd = next_fd;
            return LNV_OK;
        }
    }
}

#if defined(LNV_PLATFORM_APPLE)
/* Defense-in-depth on macOS: verify the opened file's canonical kernel path stays beneath root. */
static bool lnv_fs_apple_path_within_(int root_fd, int file_fd)
{
    char root_real[MAXPATHLEN];
    char file_real[MAXPATHLEN];
    size_t rlen;
    if (fcntl(root_fd, F_GETPATH, root_real) != 0) return false;
    if (fcntl(file_fd, F_GETPATH, file_real) != 0) return false;
    rlen = strlen(root_real);
    while (rlen > 1u && root_real[rlen - 1u] == '/') --rlen;
    if (rlen == 0u) return false;
    if (rlen == 1u && root_real[0] == '/') {
        return file_real[0] == '/' && file_real[1] != '\0';
    }
    if (strncmp(file_real, root_real, rlen) != 0) return false;
    return file_real[rlen] == '/' && file_real[rlen + 1u] != '\0';
}
#endif

/* Not on Android: the system ends an application that calls openat2, on every version so far (KI-2053). */
#if defined(LNV_PLATFORM_LINUX) && defined(SYS_openat2)
#  define LNV_FS_USE_OPENAT2_ 1
#else
#  define LNV_FS_USE_OPENAT2_ 0
#endif

#if LNV_FS_USE_OPENAT2_
/* Mirror Linux UAPI struct open_how (kernel 5.6+) without depending on <linux/openat2.h>. */
typedef struct LnvOpenHow_ {
    uint64_t flags;
    uint64_t mode;
    uint64_t resolve;
} LnvOpenHow_;
LNV_STATIC_ASSERT(sizeof(LnvOpenHow_) == 24u, "Linux openat2 open_how ABI size");
#endif

static LnvResult lnv_fs_dir_open_posix_(const char *root, const char *rel, LnvFile **out_file)
{
    int root_fd, fd = -1;
    struct stat st;
    LnvResult r = LNV_OK;
    *out_file = NULL;
    do {
        root_fd = open(root, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    } while (root_fd < 0 && errno == EINTR);
    if (root_fd < 0) return lnv_fs_errno_(errno);

#if LNV_FS_USE_OPENAT2_
    {
        LnvOpenHow_ how;
        uint32_t polls = 0;
        int e = 0;
        memset(&how, 0, sizeof(how));
        how.flags = (uint64_t)(O_RDONLY | O_CLOEXEC | O_NONBLOCK);
        how.resolve = 0x04ull | 0x08ull;   /* RESOLVE_NO_SYMLINKS | RESOLVE_BENEATH */
        do {
            fd = (int)syscall(SYS_openat2, root_fd, rel, &how, (size_t)sizeof(how));
            if (fd < 0) e = errno;
        } while (fd < 0 && lnv_fs_open_again_(e, &polls));
        if (fd < 0) {
            if (e == ENOSYS || e == EPERM) {
                /* Older kernel or seccomp filter blocking openat2: fall back to O_NOFOLLOW walk. */
                r = lnv_fs_dir_open_walk_(root_fd, rel, &fd);
            } else if (e == EXDEV) {
                r = LNV_ERR_ACCESS_DENIED;
            } else {
                r = lnv_fs_open_error_(e);
            }
        }
    }
#else
    r = lnv_fs_dir_open_walk_(root_fd, rel, &fd);
#endif

    if (r == LNV_OK) {
        if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
            (void)close(fd);
            fd = -1;
            r = LNV_ERR_NOT_FOUND;
        }
#if defined(LNV_PLATFORM_APPLE)
        else if (!lnv_fs_apple_path_within_(root_fd, fd)) {
            (void)close(fd);
            fd = -1;
            r = LNV_ERR_NOT_FOUND;
        }
#endif
    }
    (void)close(root_fd);
    if (r != LNV_OK) return r;
    *out_file = (LnvFile *)(uintptr_t)(fd + 1);
    return LNV_OK;
}

#endif

LNV_STATIC_ASSERT(LNV_FILE_SYSTEM_SIZE_1_0 <= sizeof(LnvFileSystem),
                  "RFC-0021: frozen 1.0 baseline must never exceed current sizeof");
/* Pre-1.0 baseline check only: remove when appending 1.1+ fields; NEVER modify LNV_FILE_SYSTEM_SIZE_1_0. */
LNV_STATIC_ASSERT(LNV_FILE_SYSTEM_SIZE_1_0 == sizeof(LnvFileSystem),
                  "RFC-0021 1.0 baseline: remove when appending 1.1+ fields; do not modify LNV_FILE_SYSTEM_SIZE_1_0");

static const LnvFileSystem lnv_fs_native_ = {
    (uint32_t)sizeof(LnvFileSystem),
    lnv_fs_native_open_, lnv_fs_native_read_, lnv_fs_native_size_, lnv_fs_native_close_, NULL,
    lnv_fs_native_map_, lnv_fs_native_unmap_, lnv_fs_native_seek_
};

const LnvFileSystem *lnv_native_file_system(void)
{
    return &lnv_fs_native_;
}

/* ==== Directory-rooted file system ======================================================= */

typedef struct LnvDirFileSystemImpl_ {
    LnvFileSystem iface;
    const LnvAllocator *alloc;
    char root_[LNV_PATH_MAX_BYTES];
    size_t root_len_;
} LnvDirFileSystemImpl_;

static LnvResult lnv_fs_dir_open_(void *user, const char *path, LnvFile **out_file)
{
    const LnvDirFileSystemImpl_ *fs = (const LnvDirFileSystemImpl_ *)user;
    char rel[LNV_PATH_MAX_BYTES + 1u];
    size_t rel_len = 0;
    LnvResult r;
    *out_file = NULL;
    r = lnv_path_normalize(path, strlen(path), rel, sizeof(rel), &rel_len);
    if (r != LNV_OK) return r;
#if defined(LNV_PLATFORM_WINDOWS)
    {
        char full[2u * LNV_PATH_MAX_BYTES + 2u];
        memcpy(full, fs->root_, fs->root_len_);
        full[fs->root_len_] = '/';
        memcpy(full + fs->root_len_ + 1u, rel, rel_len + 1u);
        r = lnv_fs_native_open_(NULL, full, out_file);
        if (r == LNV_OK) {
            r = lnv_fs_check_exact_name_((HANDLE)(void *)*out_file, fs->root_, fs->root_len_, rel, rel_len);
            if (r != LNV_OK) {
                lnv_fs_native_close_(NULL, *out_file);
                *out_file = NULL;
            }
        }
    }
#else
    r = lnv_fs_dir_open_posix_(fs->root_, rel, out_file);
#endif
    return r;
}

LnvResult lnv_dir_file_system_create(const LnvAllocator *allocator, const char *root,
                                     LnvFileSystem **out_fs)
{
    const LnvAllocator *alloc;
    LnvDirFileSystemImpl_ *impl;
    size_t len;
    if (out_fs != NULL) *out_fs = NULL;
    LNV_VERIFY_ARG(root != NULL && out_fs != NULL);
    LNV_VERIFY_ARG(allocator == NULL || (allocator->size >= LNV_ALLOCATOR_SIZE_1_0
                                         && allocator->alloc != NULL && allocator->free != NULL));
    len = strlen(root);
    while (len > 1u && (root[len - 1u] == '/' || root[len - 1u] == '\\')) --len;
    if (len == 0u || len >= LNV_PATH_MAX_BYTES) return LNV_ERR_INVALID_ARGUMENT;
    alloc = allocator != NULL ? allocator : lnv_default_allocator();
    impl = (LnvDirFileSystemImpl_ *)lnv_alloc(alloc, sizeof(*impl), LNV_ALIGNOF(LnvDirFileSystemImpl_));
    if (impl == NULL) return LNV_ERR_OUT_OF_MEMORY;
    memset(impl, 0, sizeof(*impl));
    impl->alloc = alloc;
    memcpy(impl->root_, root, len);
    impl->root_[len] = '\0';
    impl->root_len_ = len;
    impl->iface.size = (uint32_t)sizeof(LnvFileSystem);
    impl->iface.open_read = lnv_fs_dir_open_;
    impl->iface.read = lnv_fs_native_read_;
    impl->iface.file_size = lnv_fs_native_size_;
    impl->iface.close = lnv_fs_native_close_;
    impl->iface.user = impl;
    impl->iface.map = lnv_fs_native_map_;
    impl->iface.unmap = lnv_fs_native_unmap_;
    impl->iface.seek = lnv_fs_native_seek_;
    *out_fs = &impl->iface;
    return LNV_OK;
}

void lnv_dir_file_system_destroy(LnvFileSystem *fs)
{
    LnvDirFileSystemImpl_ *impl;
    if (fs == NULL) return;
    LNV_ASSERT(fs->open_read == lnv_fs_dir_open_ && fs->user != NULL);
    if (LNV_UNLIKELY(fs->open_read != lnv_fs_dir_open_ || fs->user == NULL)) return;
    impl = (LnvDirFileSystemImpl_ *)fs->user;
    LNV_ASSERT(fs == &impl->iface && impl->alloc != NULL);
    lnv_free(impl->alloc, impl, sizeof(*impl), LNV_ALIGNOF(LnvDirFileSystemImpl_));
}

/* ==== Read whole file ====================================================================== */

LnvResult lnv_fs_read_all(const LnvFileSystem *fs, const char *path, const LnvAllocator *allocator,
                          size_t max_size, void **out_data, size_t *out_size)
{
    LnvFile *file = NULL;
    uint64_t size64 = 0;
    size_t size, got = 0, alloc_size;
    unsigned char *data;
    LnvResult r;
    if (out_data != NULL) *out_data = NULL;
    if (out_size != NULL) *out_size = 0;
    LNV_VERIFY_ARG(fs != NULL && path != NULL && out_data != NULL && out_size != NULL);
    LNV_VERIFY_ARG(fs->size >= LNV_FILE_SYSTEM_SIZE_1_0
                   && fs->open_read != NULL && fs->read != NULL && fs->file_size != NULL && fs->close != NULL);
    LNV_VERIFY_ARG(allocator == NULL || (allocator->size >= LNV_ALLOCATOR_SIZE_1_0
                                         && allocator->alloc != NULL && allocator->free != NULL));
    if (allocator == NULL) allocator = lnv_default_allocator();

    r = fs->open_read(fs->user, path, &file);
    if (r != LNV_OK) return r;
    r = fs->file_size(fs->user, file, &size64);
    if (r != LNV_OK) { fs->close(fs->user, file); return r; }
    if (size64 > (uint64_t)max_size || size64 >= (uint64_t)SIZE_MAX) { fs->close(fs->user, file); return LNV_ERR_LIMIT_EXCEEDED; }
    size = (size_t)size64;
    alloc_size = size + 1u;
    data = (unsigned char *)lnv_alloc(allocator, alloc_size, 1u);
    if (data == NULL) { fs->close(fs->user, file); return LNV_ERR_OUT_OF_MEMORY; }
    r = fs->read(fs->user, file, data, size, &got);
    fs->close(fs->user, file);
    if (r != LNV_OK || got != size) {   /* file changed while reading: report rather than return a torn read */
        lnv_free(allocator, data, alloc_size, 1u);
        return r != LNV_OK ? r : LNV_ERR_IO;
    }
    data[size] = 0;
    *out_data = data;
    *out_size = size;
    return LNV_OK;
}

/* ==== Views ==================================================================================== */

static const unsigned char lnv_fs_empty_view_[1] = {0};

LnvResult lnv_fs_view_open(const LnvFileSystem *fs, const char *path, uint32_t flags, const LnvAllocator *allocator,
                           size_t max_size, LnvFileView *out_view)
{
    LnvResult r;
    LNV_VERIFY_ARG(out_view != NULL);
    memset(out_view, 0, sizeof(*out_view));
    LNV_VERIFY_ARG(fs != NULL && path != NULL);
    LNV_VERIFY_ARG(fs->size >= LNV_FILE_SYSTEM_SIZE_1_0
                   && fs->open_read != NULL && fs->read != NULL && fs->file_size != NULL && fs->close != NULL);
    LNV_VERIFY_ARG(allocator == NULL || (allocator->size >= LNV_ALLOCATOR_SIZE_1_0
                                         && allocator->alloc != NULL && allocator->free != NULL));
    LNV_VERIFY_ARG((flags & ~LNV_FS_VIEW_MAP) == 0);
    if (allocator == NULL) allocator = lnv_default_allocator();

    if ((flags & LNV_FS_VIEW_MAP)
        && LNV_DESC_HAS(fs, LnvFileSystem, unmap) && fs->map != NULL && fs->unmap != NULL) {
        LnvFile *file = NULL;
        uint64_t size = 0;
        const void *data = NULL;
        r = fs->open_read(fs->user, path, &file);
        if (r != LNV_OK) return r;
        r = fs->file_size(fs->user, file, &size);
        if (r == LNV_OK && size > (uint64_t)max_size) r = LNV_ERR_LIMIT_EXCEEDED;
        if (r == LNV_OK) r = fs->map(fs->user, file, &data, &size);
        fs->close(fs->user, file);
        if (r != LNV_OK) return r;
        if (size > (uint64_t)max_size) {   /* the file grew between size() and map() */
            fs->unmap(fs->user, data, size);
            return LNV_ERR_LIMIT_EXCEEDED;
        }
        out_view->fs_ = fs;
        out_view->mapped_ = data != NULL;
        out_view->data = data != NULL ? data : lnv_fs_empty_view_;
        out_view->size = (size_t)size;
        return LNV_OK;
    }

    {
        void *data = NULL;
        size_t size = 0;
        r = lnv_fs_read_all(fs, path, allocator, max_size, &data, &size);
        if (r != LNV_OK) return r;
        out_view->data = data;
        out_view->size = size;
        out_view->fs_ = fs;
        out_view->allocator_ = allocator;
        out_view->mapped_ = false;
        return LNV_OK;
    }
}

void lnv_fs_view_close(LnvFileView *view)
{
    if (view == NULL || view->fs_ == NULL) return;
    if (view->mapped_) {
        view->fs_->unmap(view->fs_->user, view->data, (uint64_t)view->size);
    } else if (view->allocator_ != NULL) {
        void *p;
        memcpy(&p, &view->data, sizeof(p));   /* the copy was allocated by us; drop const */
        lnv_free(view->allocator_, p, view->size + 1u, 1u);
    }
    memset(view, 0, sizeof(*view));
}
