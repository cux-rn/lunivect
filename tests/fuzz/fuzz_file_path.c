/*
 * Fuzz target: lnv_file_path_* with the rules of Windows and with those of the other systems, and lnv_str_cmp_natural.
 * SPDX-License-Identifier: MIT
 *
 * Input: up to three texts, separated by '\n'. Invariants checked (abort on violation):
 *   - parent, name, stem and extension lie in the path in this order, with nothing but separators and one '.' between;
 *   - a normalized path is not longer than the input, has '/' only, no empty, "." or (except at the start of a relative
 *     path) ".." names, and stays as it is when it is normalized again;
 *   - the relative path leads from the folder to the path;
 *   - appending never makes another path than one below the folder (or above it, with ".."), and changes nothing if refused;
 *   - the natural order is an order: antisymmetric, transitive, 0 only for identical texts.
 */
#include "../unit/file_path_rules.h"

#include "lunivect/core.h"

#include <stdlib.h>
#include <string.h>

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

#define ENSURE(condition) do { if (!(condition)) abort(); } while (0)

static bool separator(const FilePathRules *r, char c) { return c == '/' || (r->windows && c == '\\'); }

static bool has_prefix(const FilePathRules *r, LnvStr path)
{
    return path.len > 3u && separator(r, path.ptr[0]) && separator(r, path.ptr[1]) && path.ptr[2] == '?' && separator(r, path.ptr[3]);
}

static bool text_is(LnvStr s, const char *text) { return lnv_str_eq(s, lnv_str_from_cstr(text)); }

static void check_parts(const FilePathRules *r, LnvStr path)
{
    const LnvStr parent = r->parent(path), name = r->name(path), stem = r->stem(path), extension = r->extension(path);
    size_t i;
    if (name.len == 0u) {
        ENSURE(parent.len == 0u && stem.len == 0u && extension.len == 0u);
        return;
    }
    ENSURE(name.ptr >= path.ptr && name.ptr + name.len <= path.ptr + path.len);
    ENSURE(parent.len == 0u ? name.ptr == path.ptr : parent.ptr == path.ptr && parent.ptr + parent.len <= name.ptr);
    for (i = parent.len; path.ptr + i < name.ptr; ++i) ENSURE(separator(r, path.ptr[i]));
    for (i = 0u; i < name.len; ++i) ENSURE(!separator(r, name.ptr[i]));
    for (i = (size_t)(name.ptr - path.ptr) + name.len; i < path.len; ++i) ENSURE(separator(r, path.ptr[i]));
    ENSURE(stem.ptr == name.ptr && stem.len > 0u);
    if (extension.len == 0u) ENSURE(stem.len == name.len);
    else ENSURE(extension.ptr == stem.ptr + stem.len + 1u && stem.ptr[stem.len] == '.' && stem.len + 1u + extension.len == name.len);
}

/* The root of a normalized path. */
static size_t root_of(const FilePathRules *r, LnvStr path)
{
    size_t i = 0u;
    if (r->windows && path.len >= 2u && path.ptr[1] == ':') return 3u;
    if (r->windows && path.len >= 2u && path.ptr[0] == '/' && path.ptr[1] == '/') {
        for (i = 2u; path.ptr[i] != '/'; ++i) {}
        for (++i; i < path.len && path.ptr[i] != '/'; ++i) {}
        return i;
    }
    return path.len > 0u && path.ptr[0] == '/' ? 1u : 0u;
}

static void check_normalized(const FilePathRules *r, LnvStr input, LnvStr path, LnvStrBuf *again)
{
    const size_t root = root_of(r, path);
    size_t i = root;
    bool up = root == 0u;
    ENSURE(path.len > 0u && path.len <= (input.len > 0u ? input.len : 1u) && path.ptr[path.len] == '\0');
    ENSURE(lnv_utf8_validate(path.ptr, path.len, NULL) && lnv_str_find_char(path, '\0') == SIZE_MAX);
    ENSURE(!r->windows || lnv_str_find_char(path, '\\') == SIZE_MAX);
    ENSURE(r->is_absolute(path) == r->is_absolute(input));
    ENSURE(r->normalize(path, again) == LNV_OK && lnv_str_eq(path, lnv_strbuf_view(again)));
    if (text_is(path, ".")) return;
    if (root > 1u && path.ptr[root - 1u] != '/' && i < path.len) ENSURE(path.ptr[i++] == '/');   /* behind a share */
    while (i < path.len) {
        LnvStr name;
        size_t end = i;
        while (end < path.len && path.ptr[end] != '/') ++end;
        name = lnv_str_make(path.ptr + i, end - i);
        ENSURE(name.len > 0u && !text_is(name, "."));
        if (!text_is(name, "..")) up = false;
        ENSURE(up || !text_is(name, ".."));
        ENSURE(!r->windows || lnv_str_find_char(name, ':') == SIZE_MAX);
        ENSURE(end + 1u != path.len);
        i = end + 1u;
    }
}

static bool same_but_root_case(const FilePathRules *r, LnvStr a, LnvStr b)
{
    const size_t root = root_of(r, a);
    size_t i;
    if (a.len != b.len || root != root_of(r, b)) return false;
    for (i = 0u; i < root; ++i) {
        const char x = a.ptr[i], y = b.ptr[i];
        if (x != y && !(((x ^ y) == 0x20) && (x | 0x20) >= 'a' && (x | 0x20) <= 'z')) return false;
    }
    return memcmp(a.ptr + root, b.ptr + root, a.len - root) == 0;
}

static void check_rules(const FilePathRules *r, LnvStr from, LnvStr path)
{
    LnvStrBuf a, b, c, d;
    LnvResult from_ok, path_ok, result;
    lnv_strbuf_init(&a, NULL);
    lnv_strbuf_init(&b, NULL);
    lnv_strbuf_init(&c, NULL);
    lnv_strbuf_init(&d, NULL);
    check_parts(r, path);
    from_ok = r->normalize(from, &a);
    if (from_ok == LNV_OK) check_normalized(r, from, lnv_strbuf_view(&a), &c);
    else ENSURE(a.len == 0u && (from_ok == LNV_ERR_INVALID_ARGUMENT || from_ok == LNV_ERR_LIMIT_EXCEEDED));
    path_ok = r->normalize(path, &b);
    result = r->relative(from, path, &d);
    ENSURE(result != LNV_OK || (from_ok == LNV_OK && path_ok == LNV_OK));
    ENSURE(result == LNV_OK ? d.len > 0u : d.len == 0u);
    if (result == LNV_OK) {     /* go there */
        lnv_strbuf_clear(&c);
        ENSURE(!r->is_absolute(lnv_strbuf_view(&d)));
        ENSURE(r->append(&c, lnv_strbuf_view(&a)) == (r->is_absolute(from) || separator(r, a.data[0]) ? LNV_ERR_INVALID_ARGUMENT : LNV_OK));
        lnv_strbuf_clear(&c);
        ENSURE(lnv_strbuf_append(&c, lnv_strbuf_view(&a)) == LNV_OK);
        ENSURE(r->append(&c, lnv_strbuf_view(&d)) == LNV_OK);
        result = r->normalize(lnv_strbuf_view(&c), &d);
        ENSURE(result == LNV_OK ? same_but_root_case(r, lnv_strbuf_view(&d), lnv_strbuf_view(&b)) : result == LNV_ERR_LIMIT_EXCEEDED);
    }
    /* whatever is appended, the kind of the path does not change */
    lnv_strbuf_clear(&c);
    ENSURE(lnv_strbuf_append(&c, from) == LNV_OK);
    if (r->append(&c, path) != LNV_OK) {
        ENSURE(lnv_str_eq(lnv_strbuf_view(&c), from));
    } else {
        ENSURE(from.len == 0u || memcmp(c.data, from.ptr, from.len) == 0);
        ENSURE(from.len == 0u || path.len == 0u || separator(r, c.data[c.len - path.len - 1u]));
        if (from_ok == LNV_OK) {
            ENSURE(r->is_absolute(lnv_strbuf_view(&c)) == r->is_absolute(from));
            result = r->normalize(lnv_strbuf_view(&c), &d);
            /* "/a" and "../??/b" are a device, which only shows when the ".." is gone; behind "\\?\" more is refused */
            ENSURE(result == LNV_OK || result == LNV_ERR_LIMIT_EXCEEDED ||
                   (r->windows && (root_of(r, lnv_strbuf_view(&a)) == 1u || has_prefix(r, from))));
            ENSURE(result != LNV_OK || root_of(r, lnv_strbuf_view(&d)) == root_of(r, lnv_strbuf_view(&a)));
        }
    }
    r->to_native(&c);
    ENSURE(!r->windows || lnv_str_find_char(lnv_strbuf_view(&c), '/') == SIZE_MAX);
    lnv_strbuf_destroy(&a);
    lnv_strbuf_destroy(&b);
    lnv_strbuf_destroy(&c);
    lnv_strbuf_destroy(&d);
}

static int sign(int v) { return v < 0 ? -1 : v > 0; }

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    LnvStr t[3];
    size_t i, at = 0u;
    int ab, bc, ac;
    for (i = 0u; i < 3u; ++i) {
        const size_t begin = at;
        while (at < size && (i == 2u || data[at] != '\n')) ++at;
        t[i] = lnv_str_make(size > 0u ? (const char *)data + begin : "", at - begin);
        if (at < size) ++at;
    }
    check_rules(&file_path_rules_windows, t[0], t[1]);
    check_rules(&file_path_rules_posix, t[0], t[1]);
    check_rules(&file_path_rules_windows, t[1], t[2]);
    ab = sign(lnv_str_cmp_natural(t[0], t[1]));
    bc = sign(lnv_str_cmp_natural(t[1], t[2]));
    ac = sign(lnv_str_cmp_natural(t[0], t[2]));
    ENSURE(ab == -sign(lnv_str_cmp_natural(t[1], t[0])));
    ENSURE((ab == 0) == lnv_str_eq(t[0], t[1]));
    ENSURE(!(ab <= 0 && bc <= 0 && ac > 0) && !(ab >= 0 && bc >= 0 && ac < 0));
    return 0;
}
