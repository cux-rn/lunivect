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

/* For the size: these are called from several places, and never often. */
#if defined(_MSC_VER)
#  define LNV_FILE_PATH_NOINLINE_ __declspec(noinline)
#else
#  define LNV_FILE_PATH_NOINLINE_ __attribute__((noinline))
#endif

typedef enum FilePathKind_ {
    FILE_PATH_PLAIN_,           /* "a", "/a" */
    FILE_PATH_DRIVE_,           /* "C:/a" */
    FILE_PATH_SHARE_,           /* "//server/share/a" */
    FILE_PATH_DRIVE_FOLDER_,    /* "C:a": relative to the current folder of the drive */
    FILE_PATH_NONE_             /* a device, or "//server" */
} FilePathKind_;

typedef struct FilePathRoot_ {
    FilePathKind_ kind;
    size_t begin;               /* the root is path[begin, end): "", "/", "C:/", "C:", and "/server/share" without the first '/' */
    size_t end;                 /* no meaning for FILE_PATH_NONE_ */
} FilePathRoot_;

static bool file_path_is_separator_(char c)
{
#if LNV_FILE_PATH_WINDOWS_
    if (c == '\\') return true;
#endif
    return c == '/';
}

/* 1 for ".", 2 for "..", 0 for every other name. */
static size_t file_path_dots_(LnvStr name)
{
    if (name.len == 0u || name.len > 2u || name.ptr[0] != '.' || name.ptr[name.len - 1u] != '.') return 0u;
    return name.len;
}

/* The next name at or behind `*at`, empty at the end; `*at` moves behind it. */
static LNV_FILE_PATH_NOINLINE_ LnvStr file_path_next_(LnvStr path, size_t *at)
{
    size_t begin;
    while (*at < path.len && file_path_is_separator_(path.ptr[*at])) ++*at;
    begin = *at;
    while (*at < path.len && !file_path_is_separator_(path.ptr[*at])) ++*at;
    return lnv_str_make(path.ptr + begin, *at - begin);
}

#if LNV_FILE_PATH_WINDOWS_
/* "//./", "//?/" and "/??/", also without the last separator. */
static LNV_FILE_PATH_NOINLINE_ bool file_path_is_device_(LnvStr path)
{
    const char *s = path.ptr;
    if (path.len < 3u || !file_path_is_separator_(s[0])) return false;
    if (path.len > 3u && !file_path_is_separator_(s[3])) return false;
    if (file_path_is_separator_(s[1])) return s[2] == '.' || s[2] == '?';
    return s[1] == '?' && s[2] == '?';
}

/* `word` in lower case. */
static LNV_FILE_PATH_NOINLINE_ bool file_path_is_word_(LnvStr name, const char *word)
{
    size_t i;
    for (i = 0u; i < name.len && word[i] != '\0' && (name.ptr[i] | 0x20) == word[i]; ++i) {}
    return i == name.len && word[i] == '\0';
}

static void file_path_root_(LnvStr path, FilePathRoot_ *root)
{
    const char *s = path.ptr;
    LnvStr share;
    const bool device = file_path_is_device_(path);
    size_t at = device ? 4u : 0u;           /* "\\?\C:\a" is "C:\a" */
    root->kind = device ? FILE_PATH_NONE_ : FILE_PATH_PLAIN_;
    root->begin = root->end = 0u;
    if (path.len == 0u || (device && (s[1] == '?' || s[2] == '.'))) return;
    if (path.len >= at + 2u && s[at + 1u] == ':' && (s[at] & 0xDF) >= 'A' && (s[at] & 0xDF) <= 'Z') {
        const bool full = path.len > at + 2u && file_path_is_separator_(s[at + 2u]);
        if (device && !full) return;
        root->kind = full ? FILE_PATH_DRIVE_ : FILE_PATH_DRIVE_FOLDER_;
        root->begin = at;
        root->end = at + (full ? 3u : 2u);
        return;
    }
    if (!device) {
        if (!file_path_is_separator_(s[0])) return;
        root->end = 1u;
        if (path.len == 1u || !file_path_is_separator_(s[1])) return;
        at = 2u;
    } else {
        if (path.len < 8u || (s[4] & 0xDF) != 'U' || (s[5] & 0xDF) != 'N' || (s[6] & 0xDF) != 'C' || !file_path_is_separator_(s[7])) return;
        at = 8u;
    }
    root->kind = FILE_PATH_NONE_;
    root->begin = at - 1u;
    /* The server and the share, one separator in front of each: in "//server//a/.." Windows leaves "a". */
    if (at >= path.len || file_path_is_separator_(s[at]) || s[at] == '.' || s[at] == '?') return;
    (void)file_path_next_(path, &at);
    if (at + 1u >= path.len || file_path_is_separator_(s[at + 1u])) return;
    share = file_path_next_(path, &at);
    /* "//server/pipe/a" is the device "\\.\pipe\a" of that computer. */
    if (file_path_dots_(share) != 0u || file_path_is_word_(share, "pipe") || file_path_is_word_(share, "mailslot")) return;
    root->kind = FILE_PATH_SHARE_;
    root->end = at;
}
#else
static void file_path_root_(LnvStr path, FilePathRoot_ *root)
{
    root->kind = FILE_PATH_PLAIN_;
    root->begin = 0u;
    root->end = path.len > 0u && path.ptr[0] == '/' ? 1u : 0u;
}
#endif

/* ==== Parts ======================================================================== */

typedef enum FilePathPart_ { FILE_PATH_NAME_, FILE_PATH_EXTENSION_, FILE_PATH_STEM_, FILE_PATH_PARENT_ } FilePathPart_;

static LNV_FILE_PATH_NOINLINE_ LnvStr file_path_part_(LnvStr path, FilePathPart_ part)
{
    FilePathRoot_ root;
    size_t begin, end = path.len, first, dot;
    file_path_root_(path, &root);
    if (root.kind == FILE_PATH_NONE_) return lnv_str_make("", 0u);
    while (end > root.end && file_path_is_separator_(path.ptr[end - 1u])) --end;
    begin = end;
    while (begin > root.end && !file_path_is_separator_(path.ptr[begin - 1u])) --begin;
    if (begin == end) return lnv_str_make("", 0u);     /* a root, or "" */
    if (part == FILE_PATH_PARENT_) {
        while (begin > root.end && file_path_is_separator_(path.ptr[begin - 1u])) --begin;
        return lnv_str_make(path.ptr, begin);
    }
    path = lnv_str_make(path.ptr + begin, end - begin);
    if (part == FILE_PATH_NAME_) return path;
    /* The last dot, but not one that only has dots in front of it, and not the last character. */
    for (first = 0u; first < path.len && path.ptr[first] == '.'; ++first) {}
    for (dot = path.len - 1u; dot > first && path.ptr[dot] != '.'; --dot) {}
    if (dot <= first || dot == path.len - 1u) dot = path.len;
#if LNV_FILE_PATH_WINDOWS_
    if (lnv_str_find_char(path, ':') != SIZE_MAX) dot = path.len;
#endif
    return part == FILE_PATH_STEM_ ? lnv_str_make(path.ptr, dot) : lnv_str_slice(path, dot + 1u, path.len);
}

LnvStr lnv_file_path_name(LnvStr path) { return file_path_part_(path, FILE_PATH_NAME_); }

LnvStr lnv_file_path_extension(LnvStr path) { return file_path_part_(path, FILE_PATH_EXTENSION_); }

LnvStr lnv_file_path_stem(LnvStr path) { return file_path_part_(path, FILE_PATH_STEM_); }

LnvStr lnv_file_path_parent(LnvStr path) { return file_path_part_(path, FILE_PATH_PARENT_); }

bool lnv_file_path_is_absolute(LnvStr path)
{
    FilePathRoot_ root;
    file_path_root_(path, &root);
#if LNV_FILE_PATH_WINDOWS_
    return root.kind == FILE_PATH_DRIVE_ || root.kind == FILE_PATH_SHARE_;
#else
    return root.end > 0u;
#endif
}

/* ==== Joining ====================================================================== */

LnvResult lnv_file_path_append(LnvStrBuf *path, LnvStr name)
{
    size_t old;
    LnvResult r;
    LNV_VERIFY_ARG(path != NULL && (name.ptr != NULL || name.len == 0u));
    if (name.len == 0u) return LNV_OK;
    if (file_path_is_separator_(name.ptr[0]) || lnv_str_find_char(name, '\0') != SIZE_MAX ||
        !lnv_utf8_validate(name.ptr, name.len, NULL)) return LNV_ERR_INVALID_ARGUMENT;
    old = path->len;
#if LNV_FILE_PATH_WINDOWS_
    if (lnv_str_find_char(name, ':') != SIZE_MAX) return LNV_ERR_INVALID_ARGUMENT;
    if (old == 2u) {
        FilePathRoot_ root;
        file_path_root_(lnv_strbuf_view(path), &root);
        if (root.kind == FILE_PATH_DRIVE_FOLDER_) return LNV_ERR_INVALID_ARGUMENT;
    }
#endif
    r = lnv_strbuf_append(path, name);
    if (r == LNV_OK && old > 0u && !file_path_is_separator_(path->data[old - 1u])) {
        r = lnv_strbuf_append_char(path, '/');      /* now there is room; it belongs in front of the name */
        if (r == LNV_OK) {
            memmove(path->data + old + 1u, path->data + old, name.len);
            path->data[old] = '/';
        }
    }
#if LNV_FILE_PATH_WINDOWS_
    if (r == LNV_OK && old <= 2u && file_path_is_device_(lnv_strbuf_view(path))) r = LNV_ERR_INVALID_ARGUMENT;     /* "/" and "??/a" */
#endif
    if (r != LNV_OK && path->data != NULL) {
        path->len = old;
        path->data[old] = '\0';
    }
    return r;
}

/* ==== One spelling ================================================================= */

static LnvResult file_path_check_(LnvStr *path, const LnvStrBuf *out)
{
    if (path->len == 0u) path->ptr = "";
    LNV_VERIFY_ARG(path->ptr != NULL);
    LNV_VERIFY_ARG((uintptr_t)path->ptr - (uintptr_t)out->data >= out->capacity);   /* the path is a part of `out` */
    if (path->len > LNV_FILE_PATH_MAX_BYTES) return LNV_ERR_LIMIT_EXCEEDED;
    if (lnv_str_find_char(*path, '\0') != SIZE_MAX || !lnv_utf8_validate(path->ptr, path->len, NULL)) return LNV_ERR_INVALID_ARGUMENT;
    return LNV_OK;
}

/*
 * Write the normalized path, "" for ".", to `out`: at most path.len bytes. *out_root is the length of the root there: 0,
 * 1 ("/"), 3 ("C:/") or more ("//s/t").
 */
static LnvResult file_path_write_(LnvStr path, char *out, size_t *out_root, size_t *out_len)
{
    FilePathRoot_ root;
    size_t at, n = 0u, start, names = 0u;       /* `names`: that ".." can take away */
    file_path_root_(path, &root);
    at = root.end;
#if LNV_FILE_PATH_WINDOWS_
    if (root.kind == FILE_PATH_NONE_) return LNV_ERR_INVALID_ARGUMENT;
    /* In a name, and in "C:a". */
    if (lnv_str_find_char(lnv_str_slice(path, root.kind == FILE_PATH_DRIVE_ ? at : 0u, path.len), ':') != SIZE_MAX) return LNV_ERR_INVALID_ARGUMENT;
    if (root.kind == FILE_PATH_SHARE_) out[n++] = '/';
#endif
    for (start = root.begin; start < at; ++start) out[n++] = file_path_is_separator_(path.ptr[start]) ? '/' : path.ptr[start];
#if LNV_FILE_PATH_WINDOWS_
    if (root.kind == FILE_PATH_DRIVE_) out[0] = (char)(out[0] & 0xDF);
#endif
    *out_root = start = n;
    for (;;) {
        const LnvStr name = file_path_next_(path, &at);
        const size_t dots = file_path_dots_(name);
        if (name.len == 0u) break;
#if LNV_FILE_PATH_WINDOWS_
        /* Behind "\\?\" Windows leaves the drive or the share with "..", and "a." is another file than "a". */
        if (root.begin > 1u && (dots == 2u ? names == 0u : dots == 0u && (name.ptr[name.len - 1u] == '.' || name.ptr[name.len - 1u] == ' '))) return LNV_ERR_INVALID_ARGUMENT;
#endif
        if (dots == 1u || (dots == 2u && names == 0u && start > 0u)) continue;
        if (dots == 2u && names > 0u) {
            --names;
            while (n > start && out[n - 1u] != '/') --n;
            if (n > start) --n;
            continue;
        }
        if (dots == 0u) ++names;
        if (n > 0u && out[n - 1u] != '/') out[n++] = '/';
        memcpy(out + n, name.ptr, name.len);
        n += name.len;
    }
#if LNV_FILE_PATH_WINDOWS_
    if (file_path_is_device_(lnv_str_make(out, n))) return LNV_ERR_INVALID_ARGUMENT;    /* "/./??/a" */
#endif
    *out_len = n;
    return LNV_OK;
}

LnvResult lnv_file_path_normalize(LnvStr path, LnvStrBuf *out)
{
    size_t root, len = 0u;
    LnvResult r;
    LNV_VERIFY_ARG(out != NULL);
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

/* `out` has room for both normalized paths and for the result. */
static LnvResult file_path_way_(LnvStr from, LnvStr path, LnvStrBuf *out)
{
    char *const f = out->data;
    size_t from_root, root, i, k, before, up = 0u;
    LnvStr name;
    LnvResult r = file_path_write_(from, f, &from_root, &from.len);
    if (r != LNV_OK) return r;
    from.ptr = f;
    r = file_path_write_(path, f + from.len, &root, &path.len);
    if (r != LNV_OK) return r;
    path.ptr = f + from.len;
    for (i = 0u; i < from_root && i < root; ++i) {
        const char x = f[i], y = path.ptr[i];
        if (x != y && ((x ^ y) != 0x20 || (x & 0xDF) < 'A' || (x & 0xDF) > 'Z')) break;
    }
    if (i < from_root || i < root) return from_root > 1u && root > 1u ? LNV_ERR_NOT_FOUND : LNV_ERR_INVALID_ARGUMENT;
    k = i;
    do {        /* the names that both have */
        before = k;
        name = file_path_next_(from, &i);
    } while (name.len > 0u && lnv_str_eq(name, file_path_next_(path, &k)));
    for (; name.len > 0u; name = file_path_next_(from, &i)) {
        if (file_path_dots_(name) != 0u) return LNV_ERR_NOT_FOUND;
        ++up;
    }
    if (before < path.len && path.ptr[before] == '/') ++before;
    k = path.len - before;
    memmove(f + 3u * up, path.ptr + before, k);
    for (i = 0u; i < up; ++i) memcpy(f + 3u * i, "../", 3u);
    k += 3u * up;
    if (before == path.len && up > 0u) --k;     /* nothing behind the last "../" */
    if (k == 0u) f[k++] = '.';
    if (k > LNV_FILE_PATH_MAX_BYTES) return LNV_ERR_LIMIT_EXCEEDED;
    f[k] = '\0';
    out->len = k;
    return LNV_OK;
}

LnvResult lnv_file_path_relative(LnvStr from, LnvStr path, LnvStrBuf *out)
{
    LnvResult r;
    LNV_VERIFY_ARG(out != NULL);
    r = file_path_check_(&from, out);
    if (r == LNV_OK) r = file_path_check_(&path, out);
    /* The result: "../" for two bytes ("a/") of `from`, and `path`. */
    if (r == LNV_OK) r = lnv_strbuf_reserve(out, 2u * from.len + path.len + 4u);
    if (r == LNV_OK) r = file_path_way_(from, path, out);
    if (r != LNV_OK) lnv_strbuf_clear(out);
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
