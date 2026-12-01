/*
 * Lunivect Core - path normalization and file systems.
 * SPDX-License-Identifier: MIT
 */
#include "lunivect/core/fs.h"
#include "lunivect/core/text.h"
#include "os.h"

#include <string.h>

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
    static const char *const names3[] = {"con", "prn", "aux", "nul"};
    size_t base = 0, i;
    while (base < len && seg[base] != '.') ++base;
    while (base > 0 && seg[base - 1u] == ' ') --base;   /* "nul .txt" */
    for (i = 0; i < LNV_ARRAY_COUNT(names3); ++i) {
        if (lnv_fs_ieq_(seg, base, names3[i])) return true;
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
    LNV_VERIFY_ARG(path != NULL || len == 0);
    LNV_VERIFY_ARG(out != NULL && out_len != NULL);
    *out_len = 0;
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
    LNV_VERIFY_ARG(uri != NULL && out != NULL && out_len != NULL);
    *out_len = 0;
    if (len < plen || memcmp(uri, prefix, plen) != 0) return LNV_ERR_INVALID_ARGUMENT;
    return lnv_path_normalize(uri + plen, len - plen, out, out_cap, out_len);
}

/* ==== Native file system ===================================================================
 * LnvFile* encodes the OS handle directly (no allocation): Windows HANDLE, POSIX fd + 1.
 */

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
    r = h == INVALID_HANDLE_VALUE ? lnv_fs_win_error_(GetLastError()) : LNV_OK;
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

#endif

static const LnvFileSystem lnv_fs_native_ = {
    lnv_fs_native_open_, lnv_fs_native_read_, lnv_fs_native_size_, lnv_fs_native_close_, NULL
};

const LnvFileSystem *lnv_native_file_system(void)
{
    return &lnv_fs_native_;
}

/* ==== Directory-rooted file system ======================================================= */

static LnvResult lnv_fs_dir_open_(void *user, const char *path, LnvFile **out_file)
{
    const LnvDirFileSystem *fs = (const LnvDirFileSystem *)user;
    char rel[LNV_PATH_MAX_BYTES + 1u];
    char full[2u * LNV_PATH_MAX_BYTES + 2u];
    size_t rel_len = 0;
    LnvResult r;
    *out_file = NULL;
    r = lnv_path_normalize(path, strlen(path), rel, sizeof(rel), &rel_len);
    if (r != LNV_OK) return r;
    memcpy(full, fs->root_, fs->root_len_);
    full[fs->root_len_] = '/';
    memcpy(full + fs->root_len_ + 1u, rel, rel_len + 1u);
    return lnv_fs_native_open_(NULL, full, out_file);
}

LnvResult lnv_dir_file_system_init(LnvDirFileSystem *fs, const char *root)
{
    size_t len;
    LNV_VERIFY_ARG(fs != NULL && root != NULL);
    len = strlen(root);
    while (len > 1u && (root[len - 1u] == '/' || root[len - 1u] == '\\')) --len;
    if (len == 0 || len >= LNV_PATH_MAX_BYTES) return LNV_ERR_INVALID_ARGUMENT;
    memset(fs, 0, sizeof(*fs));
    memcpy(fs->root_, root, len);
    fs->root_[len] = '\0';
    fs->root_len_ = len;
    fs->iface.open_read = lnv_fs_dir_open_;
    fs->iface.read = lnv_fs_native_read_;
    fs->iface.size = lnv_fs_native_size_;
    fs->iface.close = lnv_fs_native_close_;
    fs->iface.user = fs;
    return LNV_OK;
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
    LNV_VERIFY_ARG(fs != NULL && path != NULL && out_data != NULL && out_size != NULL);
    *out_data = NULL;
    *out_size = 0;
    if (allocator == NULL) allocator = lnv_default_allocator();

    r = fs->open_read(fs->user, path, &file);
    if (r != LNV_OK) return r;
    r = fs->size(fs->user, file, &size64);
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
