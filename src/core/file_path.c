/*
 * Lunivect Core - file paths as text (RFC-0039 section 5).
 * SPDX-License-Identifier: MIT
 *
 * The rules are those of the system this file is compiled for. The tests compile it once more for each of the two sets
 * of rules (tests/unit/file_path_rules.h), so both are tested everywhere.
 */
#include "lunivect/core/file_path.h"

#include <string.h>

#if !defined(LNV_FILE_PATH_WINDOWS_)
#  if defined(LNV_PLATFORM_WINDOWS)
#    define LNV_FILE_PATH_WINDOWS_ 1
#  else
#    define LNV_FILE_PATH_WINDOWS_ 0
#  endif
#endif

typedef enum FilePathKind_ {
    FILE_PATH_RELATIVE_,
    FILE_PATH_ROOTED_,          /* "/a"; on Windows on the current drive */
    FILE_PATH_DRIVE_,           /* "C:/a" */
    FILE_PATH_SHARE_,           /* "//server/share/a" */
    FILE_PATH_DRIVE_FOLDER_,    /* "C:a": relative to the current folder of the drive */
    FILE_PATH_NONE_             /* a device, or "//server" */
} FilePathKind_;

typedef struct FilePathRoot_ {
    FilePathKind_ kind;
    size_t len;                 /* the names start after so many bytes; 0 for FILE_PATH_NONE_ */
    char drive;                 /* 'A' to 'Z' */
    LnvStr server, share;
} FilePathRoot_;

static bool file_path_is_separator_(char c)
{
#if LNV_FILE_PATH_WINDOWS_
    if (c == '\\') return true;
#endif
    return c == '/';
}

static bool file_path_is_dots_(LnvStr name, size_t count)
{
    return name.len == count && name.ptr[0] == '.' && name.ptr[count - 1u] == '.';
}

/* The next name at or behind `*at`, empty at the end; `*at` moves behind it. */
static LnvStr file_path_next_(LnvStr path, size_t *at)
{
    size_t begin;
    while (*at < path.len && file_path_is_separator_(path.ptr[*at])) ++*at;
    begin = *at;
    while (*at < path.len && !file_path_is_separator_(path.ptr[*at])) ++*at;
    return lnv_str_make(path.ptr + begin, *at - begin);
}

#if LNV_FILE_PATH_WINDOWS_
/* "//./", "//?/" and "/??/", also without the last separator. */
static bool file_path_is_device_(LnvStr path)
{
    const char *s = path.ptr;
    if (path.len < 3u || !file_path_is_separator_(s[0])) return false;
    if (path.len > 3u && !file_path_is_separator_(s[3])) return false;
    if (file_path_is_separator_(s[1])) return s[2] == '.' || s[2] == '?';
    return s[1] == '?' && s[2] == '?';
}

static void file_path_share_(LnvStr path, size_t at, FilePathRoot_ *root)
{
    if (at < path.len && file_path_is_separator_(path.ptr[at])) return;     /* "///a/b" */
    root->server = file_path_next_(path, &at);
    root->share = file_path_next_(path, &at);
    if (root->share.len == 0u) return;
    if (file_path_is_dots_(root->server, 1u) || file_path_is_dots_(root->server, 2u)) return;
    if (file_path_is_dots_(root->share, 1u) || file_path_is_dots_(root->share, 2u)) return;
    if (root->server.len == 1u && root->server.ptr[0] == '?') return;
    root->kind = FILE_PATH_SHARE_;
    root->len = at;
}

static FilePathRoot_ file_path_root_(LnvStr path)
{
    const char *s = path.ptr;
    const bool device = file_path_is_device_(path);
    const size_t at = device ? 4u : 0u;     /* "\\?\C:\a" is "C:\a" */
    FilePathRoot_ root;
    memset(&root, 0, sizeof(root));
    if (path.len == 0u) return root;
    if (device) root.kind = FILE_PATH_NONE_;
    if (device && (s[1] == '?' || s[2] == '.')) return root;
    if (path.len >= at + 2u && s[at + 1u] == ':' && (s[at] & 0xDF) >= 'A' && (s[at] & 0xDF) <= 'Z') {
        const bool full = path.len > at + 2u && file_path_is_separator_(s[at + 2u]);
        if (device && !full) return root;
        root.kind = full ? FILE_PATH_DRIVE_ : FILE_PATH_DRIVE_FOLDER_;
        root.len = at + (full ? 3u : 2u);
        root.drive = (char)(s[at] & 0xDF);
    } else if (device) {
        if (path.len > at + 3u && (s[at] & 0xDF) == 'U' && (s[at + 1u] & 0xDF) == 'N' && (s[at + 2u] & 0xDF) == 'C' &&
            file_path_is_separator_(s[at + 3u])) {
            file_path_share_(path, at + 4u, &root);
        }
    } else if (path.len > 1u && file_path_is_separator_(s[0]) && file_path_is_separator_(s[1])) {
        root.kind = FILE_PATH_NONE_;
        file_path_share_(path, 2u, &root);
    } else if (file_path_is_separator_(s[0])) {
        root.kind = FILE_PATH_ROOTED_;
        root.len = 1u;
    }
    return root;
}
#else
static FilePathRoot_ file_path_root_(LnvStr path)
{
    FilePathRoot_ root;
    memset(&root, 0, sizeof(root));
    if (path.len > 0u && path.ptr[0] == '/') {
        root.kind = FILE_PATH_ROOTED_;
        root.len = 1u;
    }
    return root;
}
#endif

/* ==== Parts ======================================================================== */

/* The last name; `*out_parent` bytes of the path are above it. */
static LnvStr file_path_split_(LnvStr path, size_t *out_parent)
{
    const FilePathRoot_ root = file_path_root_(path);
    size_t begin, end = path.len, parent;
    *out_parent = 0u;
    if (path.len == 0u || root.kind == FILE_PATH_NONE_) return lnv_str_make("", 0u);
    while (end > root.len && file_path_is_separator_(path.ptr[end - 1u])) --end;
    begin = end;
    while (begin > root.len && !file_path_is_separator_(path.ptr[begin - 1u])) --begin;
    if (begin == end) return lnv_str_make("", 0u);     /* a root */
    parent = begin;
    while (parent > root.len && file_path_is_separator_(path.ptr[parent - 1u])) --parent;
    *out_parent = parent;
    return lnv_str_make(path.ptr + begin, end - begin);
}

/* Where the extension of `name` starts, with its dot; name.len if there is none. */
static size_t file_path_dot_(LnvStr name)
{
    size_t first = 0u, dot = name.len;
#if LNV_FILE_PATH_WINDOWS_
    if (lnv_str_find_char(name, ':') != SIZE_MAX) return name.len;
#endif
    while (first < name.len && name.ptr[first] == '.') ++first;
    while (dot > first && name.ptr[dot - 1u] != '.') --dot;
    return dot > first && dot < name.len ? dot - 1u : name.len;
}

LnvStr lnv_file_path_name(LnvStr path)
{
    size_t parent;
    return file_path_split_(path, &parent);
}

LnvStr lnv_file_path_extension(LnvStr path)
{
    const LnvStr name = lnv_file_path_name(path);
    return lnv_str_slice(name, file_path_dot_(name) + 1u, name.len);
}

LnvStr lnv_file_path_stem(LnvStr path)
{
    const LnvStr name = lnv_file_path_name(path);
    return lnv_str_make(name.ptr, file_path_dot_(name));
}

LnvStr lnv_file_path_parent(LnvStr path)
{
    size_t parent;
    (void)file_path_split_(path, &parent);
    return lnv_str_make(path.ptr, parent);
}

bool lnv_file_path_is_absolute(LnvStr path)
{
    const FilePathKind_ kind = file_path_root_(path).kind;
#if LNV_FILE_PATH_WINDOWS_
    return kind == FILE_PATH_DRIVE_ || kind == FILE_PATH_SHARE_;
#else
    return kind == FILE_PATH_ROOTED_;
#endif
}

/* ==== Joining ====================================================================== */

LnvResult lnv_file_path_append(LnvStrBuf *path, LnvStr name)
{
    size_t old, len, own = SIZE_MAX;
    bool separator;
    LnvResult r;
    if (path == NULL || (name.ptr == NULL && name.len != 0u)) return LNV_ERR_INVALID_ARGUMENT;
    if (name.len == 0u) return LNV_OK;
    if (file_path_is_separator_(name.ptr[0]) || lnv_str_find_char(name, '\0') != SIZE_MAX ||
        !lnv_utf8_validate(name.ptr, name.len, NULL)) return LNV_ERR_INVALID_ARGUMENT;
    old = path->len;
#if LNV_FILE_PATH_WINDOWS_
    if (lnv_str_find_char(name, ':') != SIZE_MAX) return LNV_ERR_INVALID_ARGUMENT;
    if (old == 2u && file_path_root_(lnv_strbuf_view(path)).kind == FILE_PATH_DRIVE_FOLDER_) return LNV_ERR_INVALID_ARGUMENT;
#endif
    separator = old > 0u && !file_path_is_separator_(path->data[old - 1u]);
    if (lnv_add_overflow_size(old + (separator ? 1u : 0u), name.len, &len)) return LNV_ERR_OVERFLOW;
    if (old > 0u && (uintptr_t)name.ptr - (uintptr_t)path->data < old) own = (size_t)((uintptr_t)name.ptr - (uintptr_t)path->data);
    r = lnv_strbuf_reserve(path, len);
    if (r != LNV_OK) return r;
    if (own != SIZE_MAX) name.ptr = path->data + own;   /* the text has moved */
    memcpy(path->data + (len - name.len), name.ptr, name.len);
    if (separator) path->data[old] = '/';
    path->data[len] = '\0';
    path->len = len;
#if LNV_FILE_PATH_WINDOWS_
    if (old <= 2u && file_path_is_device_(lnv_strbuf_view(path))) {     /* "/" and "??/a" */
        path->data[old] = '\0';
        path->len = old;
        return LNV_ERR_INVALID_ARGUMENT;
    }
#endif
    return LNV_OK;
}

/* ==== One spelling ================================================================= */

static LnvResult file_path_check_(LnvStr *path, const LnvStrBuf *out)
{
    if (path->len == 0u) path->ptr = "";
    if (path->ptr == NULL || (uintptr_t)path->ptr - (uintptr_t)out->data < out->capacity) return LNV_ERR_INVALID_ARGUMENT;
    if (path->len > LNV_FILE_PATH_MAX_BYTES) return LNV_ERR_LIMIT_EXCEEDED;
    if (lnv_str_find_char(*path, '\0') != SIZE_MAX || !lnv_utf8_validate(path->ptr, path->len, NULL)) return LNV_ERR_INVALID_ARGUMENT;
    return LNV_OK;
}

static size_t file_path_put_(char *out, size_t at, LnvStr text)
{
    memcpy(out + at, text.ptr, text.len);
    return at + text.len;
}

/* Write the normalized path, "" for ".", to `out`: at most path.len bytes. `root->len` becomes the length of the root there. */
static LnvResult file_path_write_(LnvStr path, char *out, FilePathRoot_ *root, size_t *out_len)
{
    size_t at, n = 0u, names = 0u;      /* `names`: that ".." can take away */
    *root = file_path_root_(path);
    at = root->len;
#if LNV_FILE_PATH_WINDOWS_
    if (root->kind == FILE_PATH_NONE_ || root->kind == FILE_PATH_DRIVE_FOLDER_) return LNV_ERR_INVALID_ARGUMENT;
    if (lnv_str_find_char(lnv_str_slice(path, root->kind == FILE_PATH_DRIVE_ ? at : 0u, path.len), ':') != SIZE_MAX) return LNV_ERR_INVALID_ARGUMENT;
    if (root->kind == FILE_PATH_DRIVE_) {
        out[n++] = root->drive;
        out[n++] = ':';
    } else if (root->kind == FILE_PATH_SHARE_) {
        n = file_path_put_(out, n, lnv_str_make("//", 2u));
        n = file_path_put_(out, n, root->server);
        out[n++] = '/';
        n = file_path_put_(out, n, root->share);
    }
#endif
    if (root->kind == FILE_PATH_ROOTED_ || root->kind == FILE_PATH_DRIVE_) out[n++] = '/';
    root->len = n;
    for (;;) {
        const LnvStr name = file_path_next_(path, &at);
        const bool up = file_path_is_dots_(name, 2u);
        if (name.len == 0u) break;
        if (file_path_is_dots_(name, 1u) || (up && names == 0u && root->kind != FILE_PATH_RELATIVE_)) continue;
        if (up && names > 0u) {
            --names;
            while (n > root->len && out[n - 1u] != '/') --n;
            if (n > root->len) --n;
            continue;
        }
        if (!up) ++names;
        if (n > 0u && out[n - 1u] != '/') out[n++] = '/';
        n = file_path_put_(out, n, name);
    }
#if LNV_FILE_PATH_WINDOWS_
    if (file_path_is_device_(lnv_str_make(out, n))) return LNV_ERR_INVALID_ARGUMENT;    /* "/./??/a" */
#endif
    *out_len = n;
    return LNV_OK;
}

LnvResult lnv_file_path_normalize(LnvStr path, LnvStrBuf *out)
{
    FilePathRoot_ root;
    size_t len = 0u;
    LnvResult r;
    if (out == NULL) return LNV_ERR_INVALID_ARGUMENT;
    r = file_path_check_(&path, out);
    if (r == LNV_OK) r = lnv_strbuf_reserve(out, path.len + 1u);
    if (r == LNV_OK) r = file_path_write_(path, out->data, &root, &len);
    if (r != LNV_OK) {
        lnv_strbuf_clear(out);
        return r;
    }
    if (len == 0u) out->data[len++] = '.';
    out->data[len] = '\0';
    out->len = len;
    return LNV_OK;
}

static bool file_path_same_root_(LnvStr a, LnvStr b)
{
    size_t i;
    if (a.len != b.len) return false;
    for (i = 0u; i < a.len; ++i) {
        const char x = a.ptr[i], y = b.ptr[i];
        if (x != y && ((x ^ y) != 0x20 || (x & 0xDF) < 'A' || (x & 0xDF) > 'Z')) return false;
    }
    return true;
}

LnvResult lnv_file_path_relative(LnvStr from, LnvStr path, LnvStrBuf *out)
{
    FilePathRoot_ from_root, root;
    size_t from_len = 0u, len = 0u, i = 0u, k, up = 0u;
    LnvStr f, p, name;
    LnvResult r;
    if (out == NULL) return LNV_ERR_INVALID_ARGUMENT;
    r = file_path_check_(&from, out);
    if (r == LNV_OK) r = file_path_check_(&path, out);
    /* Both normalized paths, or the result: "../" for two bytes ("a/") of `from`, and `path`. */
    if (r == LNV_OK) r = lnv_strbuf_reserve(out, 2u * from.len + path.len + 4u);
    if (r == LNV_OK) r = file_path_write_(from, out->data, &from_root, &from_len);
    if (r == LNV_OK) r = file_path_write_(path, out->data + from_len, &root, &len);
    if (r != LNV_OK) goto fail;
    f = lnv_str_make(out->data, from_len);
    p = lnv_str_make(out->data + from_len, len);
    if (from_root.kind != root.kind || !file_path_same_root_(lnv_str_slice(f, 0u, from_root.len), lnv_str_slice(p, 0u, root.len))) {
        const bool roots = from_root.kind >= FILE_PATH_DRIVE_ && root.kind >= FILE_PATH_DRIVE_;
        r = roots ? LNV_ERR_NOT_FOUND : LNV_ERR_INVALID_ARGUMENT;
        goto fail;
    }
    i = k = root.len;
    for (;;) {      /* the names that both have */
        size_t next_i = i, next_k = k;
        name = file_path_next_(f, &next_i);
        if (name.len == 0u || !lnv_str_eq(name, file_path_next_(p, &next_k))) break;
        i = next_i;
        k = next_k;
    }
    for (;;) {
        name = file_path_next_(f, &i);
        if (name.len == 0u) break;
        if (file_path_is_dots_(name, 2u)) {
            r = LNV_ERR_NOT_FOUND;
            goto fail;
        }
        ++up;
    }
    if (k < p.len && p.ptr[k] == '/') ++k;
    len = 3u * up + (p.len - k);
    memmove(out->data + 3u * up, p.ptr + k, p.len - k);
    for (i = 0u; i < up; ++i) memcpy(out->data + 3u * i, "../", 3u);
    if (len == 0u) out->data[len++] = '.';
    else if (k == p.len) --len;     /* nothing behind the last "../" */
    if (len > LNV_FILE_PATH_MAX_BYTES) {
        r = LNV_ERR_LIMIT_EXCEEDED;
        goto fail;
    }
    out->data[len] = '\0';
    out->len = len;
    return LNV_OK;
fail:
    lnv_strbuf_clear(out);
    return r;
}

void lnv_file_path_to_native(LnvStrBuf *path)
{
#if LNV_FILE_PATH_WINDOWS_
    size_t i;
    for (i = 0u; path != NULL && i < path->len; ++i) {
        if (path->data[i] == '/') path->data[i] = '\\';
    }
#else
    LNV_UNUSED(path);
#endif
}
