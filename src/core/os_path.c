/*
 * Lunivect Core - internal: paths as the operating system takes them (RFC-0039 section 4.2).
 * SPDX-License-Identifier: MIT
 */
#include "os_path.h"
#include "os.h"

#include <string.h>

LNV_STATIC_ASSERT(LNV_FS_MAX_PATH_BYTES == LNV_FILE_PATH_MAX_BYTES, "RFC-0039: one limit for paths");

/* RFC-0039 section 9.1. */
typedef struct OsPathResult_ {
    uint16_t error;
    int16_t result;
} OsPathResult_;

#if defined(LNV_PLATFORM_WINDOWS)

/* "\\?\", or "\??\" as the kernel writes it: the system takes the rest as it is, except that '/' separates nothing there. */
static bool os_path_is_literal_(const char *path)
{
    return path[0] == '\\' && (path[1] == '\\' || path[1] == '?') && path[2] == '?' && path[3] == '\\';
}

/* Puts the prefix in front of an absolute path of *len units, "C:/a" or "//server/share/a" with either separator. */
static LnvResult os_path_prefix_(wchar_t *path, size_t *len)
{
    const size_t more = path[1] == L':' ? 4u : 6u;      /* "\\?\", or "\\?\UNC\" instead of "\\" */
    size_t i;
    if (*len + more >= LNV_OS_PATH_CHARS_) return LNV_ERR_LIMIT_EXCEEDED;
    memmove(path + more, path, *len * sizeof(wchar_t));
    memcpy(path, L"\\\\?\\UNC\\", (more == 4u ? 4u : 8u) * sizeof(wchar_t));
    *len += more;
    for (i = more; i < *len; ++i) {
        if (path[i] == L'/') path[i] = L'\\';
    }
    path[*len] = 0;
    return LNV_OK;
}

/* The normalized absolute path in `text`, LNV_FS_MAX_PATH_BYTES bytes. `folder`: LNV_OS_PATH_CHARS_ units to work with. */
static LnvResult os_path_absolute_(LnvStr path, char *text, size_t *out_len, wchar_t *folder)
{
    char joined[LNV_FS_MAX_PATH_BYTES + 1u];
    LnvStr base;
    size_t root = 0u, n = 0u;
    DWORD got;
    LnvResult r;
    if (path.len > LNV_FS_MAX_PATH_BYTES) return LNV_ERR_LIMIT_EXCEEDED;
    if (path.len == 0u) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_file_path_write_(path, true, text, &root, &n);
    *out_len = n;
    if (r != LNV_OK || root > 1u) return r;
    /* Relative, or "/a": behind the current folder, or behind its root. */
    got = GetCurrentDirectoryW(LNV_OS_PATH_CHARS_, folder);
    if (got == 0u) return lnv_os_result_(GetLastError());
    if (got >= LNV_OS_PATH_CHARS_) return LNV_ERR_LIMIT_EXCEEDED;
    r = lnv_utf16_to_utf8((const uint16_t *)folder, got, joined, LNV_FS_MAX_PATH_BYTES, &base.len);
    if (r != LNV_OK) return r == LNV_ERR_LIMIT_EXCEEDED ? r : LNV_ERR_INVALID_ARGUMENT;
    base.ptr = joined;
    while (root == 1u && lnv_file_path_name(base).len > 0u) base = lnv_file_path_parent(base);
    if (base.len + 1u + n > LNV_FS_MAX_PATH_BYTES) return LNV_ERR_LIMIT_EXCEEDED;
    joined[base.len] = '/';
    memcpy(joined + base.len + 1u, text, n);
    return lnv_file_path_write_(lnv_str_make(joined, base.len + 1u + n), true, text, &root, out_len);
}

static LnvResult os_path_widen_(const char *text, size_t n, wchar_t *out)
{
    if (lnv_utf8_to_utf16(text, n, (uint16_t *)out, LNV_OS_PATH_CHARS_, &n) != LNV_OK) return LNV_ERR_INVALID_ARGUMENT;
    return os_path_prefix_(out, &n);
}

LnvResult lnv_os_path_(const char *path, wchar_t *out)
{
    char text[LNV_FS_MAX_PATH_BYTES + 1u];
    size_t n = 0u;
    const LnvResult r = os_path_absolute_(lnv_str_from_cstr(path), text, &n, out);
    return r == LNV_OK ? os_path_widen_(text, n, out) : r;
}

LnvResult lnv_os_new_path_(const char *path, wchar_t *out)
{
    char text[LNV_FS_MAX_PATH_BYTES + 1u];
    size_t n = 0u;
    LnvStr name;
    const LnvResult r = os_path_absolute_(lnv_str_from_cstr(path), text, &n, out);
    if (r != LNV_OK) return r;
    name = lnv_file_path_name(lnv_str_make(text, n));
    if (name.len > 0u && (name.ptr[name.len - 1u] == '.' || name.ptr[name.len - 1u] == ' ' || lnv_fs_is_device_name_(name.ptr, name.len))) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    return os_path_widen_(text, n, out);
}

LnvResult lnv_os_current_dir_(char *out, size_t *out_len)
{
    wchar_t folder[LNV_OS_PATH_CHARS_];
    const LnvResult r = os_path_absolute_(lnv_str_from_cstr("."), out, out_len, folder);
    return r == LNV_ERR_INVALID_ARGUMENT ? LNV_ERR_INVALID_DATA : r;        /* "." is no invalid argument: its name is */
}

LnvResult lnv_os_path_system_(const LnvAllocator *allocator, const char *path, bool always, LnvOsPath_ *out)
{
    wchar_t full[LNV_OS_PATH_CHARS_];
    const size_t len = strlen(path);
    const bool literal = os_path_is_literal_(path);
    size_t n = 0u, i;
    DWORD got;
    LnvResult r;
    out->text = out->room;
    out->len = out->bytes = 0u;
    out->allocator = allocator;
    if (lnv_utf8_to_utf16(path, len, NULL, 0u, &n) != LNV_OK) return LNV_ERR_INVALID_ARGUMENT;
    if (n >= 32767u) return LNV_ERR_LIMIT_EXCEEDED;
    if (n >= LNV_OS_PATH_CHARS_) {
        wchar_t *text = (wchar_t *)lnv_alloc_array(allocator, n + 1u, sizeof(wchar_t), LNV_ALIGNOF(wchar_t));
        if (text == NULL) return LNV_ERR_OUT_OF_MEMORY;
        out->text = text;
        out->bytes = (n + 1u) * sizeof(wchar_t);
    }
    (void)lnv_utf8_to_utf16(path, len, (uint16_t *)out->text, n, &n);
    out->text[n] = 0;
    out->len = n;
    if (literal) {
        for (i = 0u; i < n; ++i) {
            if (out->text[i] == L'/') out->text[i] = L'\\';
        }
        return LNV_OK;
    }
    got = GetFullPathNameW(out->text, (DWORD)LNV_ARRAY_COUNT(full), full, NULL);
    if (!always && n < MAX_PATH && got < MAX_PATH) return LNV_OK;       /* also if the system cannot make sense of it (0) */
    r = got == 0u ? LNV_ERR_INVALID_ARGUMENT : LNV_ERR_LIMIT_EXCEEDED;
    if (got > 0u && got < LNV_ARRAY_COUNT(full)) {
        memcpy(out->text, full, ((size_t)got + 1u) * sizeof(wchar_t));
        out->len = got;
        r = LNV_OK;
        if (full[1] == L':' || (full[2] != L'?' && full[2] != L'.')) r = os_path_prefix_(out->text, &out->len);     /* not a device, or "//?/C:/a" */
    }
    /* If there was no room, the system gets it without the prefix. It refuses that, unless the manifest says "longPathAware". */
    if (!always) return LNV_OK;
    /* Not of the root of a volume, "\\?\C:\" or "\\?\Volume{...}\": without it that would be the volume itself. */
    while (r == LNV_OK && out->len > 7u && out->text[out->len - 1u] == L'\\' &&
           wcschr(out->text + 4, L'\\') != out->text + out->len - 1u) {
        out->text[--out->len] = 0;
    }
    return r;
}

void lnv_os_path_free_(LnvOsPath_ *path)
{
    if (path->bytes != 0u) lnv_free(path->allocator, path->text, path->bytes, LNV_ALIGNOF(wchar_t));
    path->text = path->room;
    path->bytes = 0u;
}

static const OsPathResult_ os_path_results_[] = {
    {ERROR_FILE_NOT_FOUND, LNV_ERR_NOT_FOUND},
    {ERROR_PATH_NOT_FOUND, LNV_ERR_NOT_FOUND},
    {ERROR_BAD_NETPATH, LNV_ERR_NOT_FOUND},
    {ERROR_BAD_NET_NAME, LNV_ERR_NOT_FOUND},
    {ERROR_CANT_RESOLVE_FILENAME, LNV_ERR_NOT_FOUND},
    {ERROR_ACCESS_DENIED, LNV_ERR_ACCESS_DENIED},
    {ERROR_WRITE_PROTECT, LNV_ERR_ACCESS_DENIED},
    {ERROR_SHARING_VIOLATION, LNV_ERR_BUSY},
    {ERROR_LOCK_VIOLATION, LNV_ERR_BUSY},
    {ERROR_DELETE_PENDING, LNV_ERR_BUSY},
    {ERROR_USER_MAPPED_FILE, LNV_ERR_BUSY},
    {ERROR_FILE_EXISTS, LNV_ERR_ALREADY_EXISTS},
    {ERROR_ALREADY_EXISTS, LNV_ERR_ALREADY_EXISTS},
    {ERROR_DIR_NOT_EMPTY, LNV_ERR_PRECONDITION},
    {ERROR_DIRECTORY, LNV_ERR_PRECONDITION},
    {ERROR_INVALID_FUNCTION, LNV_ERR_UNSUPPORTED},
    {ERROR_NOT_SAME_DEVICE, LNV_ERR_UNSUPPORTED},
    {ERROR_NOT_SUPPORTED, LNV_ERR_UNSUPPORTED},
    {ERROR_HANDLE_DISK_FULL, LNV_ERR_NO_SPACE},
    {ERROR_DISK_FULL, LNV_ERR_NO_SPACE},
    {ERROR_FILE_TOO_LARGE, LNV_ERR_NO_SPACE},
    {ERROR_DISK_QUOTA_EXCEEDED, LNV_ERR_NO_SPACE},
    {ERROR_INVALID_PARAMETER, LNV_ERR_INVALID_ARGUMENT},
    {ERROR_INVALID_NAME, LNV_ERR_INVALID_ARGUMENT},
    {ERROR_TOO_MANY_OPEN_FILES, LNV_ERR_LIMIT_EXCEEDED},
    {ERROR_FILENAME_EXCED_RANGE, LNV_ERR_LIMIT_EXCEEDED},
    {ERROR_NOT_ENOUGH_MEMORY, LNV_ERR_OUT_OF_MEMORY},
    {ERROR_OUTOFMEMORY, LNV_ERR_OUT_OF_MEMORY},
    {ERROR_REQUEST_ABORTED, LNV_ERR_CANCELLED}
};

#else

LnvResult lnv_os_path_(const char *path, char *out)
{
    size_t len = strlen(path);
    if (len > LNV_FS_MAX_PATH_BYTES) return LNV_ERR_LIMIT_EXCEEDED;
    if (len == 0u || !lnv_utf8_validate(path, len, NULL)) return LNV_ERR_INVALID_ARGUMENT;
    while (len > 1u && path[len - 1u] == '/') --len;    /* lstat("link/") looks at the folder behind the link */
    memcpy(out, path, len);
    out[len] = '\0';
    return LNV_OK;
}

LnvResult lnv_os_current_dir_(char *out, size_t *out_len)
{
    if (getcwd(out, LNV_FS_MAX_PATH_BYTES + 1u) == NULL) return errno == ERANGE ? LNV_ERR_LIMIT_EXCEEDED : lnv_os_result_((uint32_t)errno);
    if (out[0] != '/') return LNV_ERR_NOT_FOUND;        /* "(unreachable)/a" */
    *out_len = strlen(out);
    return lnv_utf8_validate(out, *out_len, NULL) ? LNV_OK : LNV_ERR_INVALID_DATA;
}

/* Every name can be made here. */
LnvResult lnv_os_new_path_(const char *path, char *out) { return lnv_os_path_(path, out); }

static const OsPathResult_ os_path_results_[] = {
    {ENOENT, LNV_ERR_NOT_FOUND},
    {ENOTDIR, LNV_ERR_NOT_FOUND},
    {ELOOP, LNV_ERR_NOT_FOUND},
    {EACCES, LNV_ERR_ACCESS_DENIED},
    {EPERM, LNV_ERR_ACCESS_DENIED},
    {EROFS, LNV_ERR_ACCESS_DENIED},
    {EBUSY, LNV_ERR_BUSY},
    {ETXTBSY, LNV_ERR_BUSY},
    {EEXIST, LNV_ERR_ALREADY_EXISTS},
    {EISDIR, LNV_ERR_PRECONDITION},
    {ENOTEMPTY, LNV_ERR_PRECONDITION},
    {EXDEV, LNV_ERR_UNSUPPORTED},
    {EOPNOTSUPP, LNV_ERR_UNSUPPORTED},
    {ENOTSUP, LNV_ERR_UNSUPPORTED},
    {ENOSPC, LNV_ERR_NO_SPACE},
    {EDQUOT, LNV_ERR_NO_SPACE},
    {ECANCELED, LNV_ERR_CANCELLED},
    {EFBIG, LNV_ERR_NO_SPACE},
    {EINVAL, LNV_ERR_INVALID_ARGUMENT},
    {EILSEQ, LNV_ERR_INVALID_ARGUMENT},
    {ENAMETOOLONG, LNV_ERR_LIMIT_EXCEEDED},
    {EMFILE, LNV_ERR_LIMIT_EXCEEDED},
    {ENFILE, LNV_ERR_LIMIT_EXCEEDED},
    {ENOMEM, LNV_ERR_OUT_OF_MEMORY}
};

#endif

LnvResult lnv_os_result_(uint32_t error)
{
    size_t i;
    for (i = 0u; i < LNV_ARRAY_COUNT(os_path_results_); ++i) {
        if (os_path_results_[i].error == error) return os_path_results_[i].result;
    }
    return LNV_ERR_IO;
}

LnvResult lnv_os_system_path_(const char *path, LnvOsChar_ *out)
{
#if defined(LNV_PLATFORM_WINDOWS)
    LnvOsPath_ os;
    LnvResult r = lnv_os_path_system_(lnv_default_allocator(), path, true, &os);
    if (r == LNV_OK && os.len >= LNV_OS_PATH_CHARS_) r = LNV_ERR_LIMIT_EXCEEDED;
    if (r == LNV_OK) memcpy(out, os.text, (os.len + 1u) * sizeof(wchar_t));
    lnv_os_path_free_(&os);
    return r;
#else
    return lnv_os_path_(path, out);
#endif
}
