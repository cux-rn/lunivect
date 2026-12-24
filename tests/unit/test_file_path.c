/*
 * Lunivect Core - tests: paths as text, natural order of names (RFC-0039 section 5).
 * SPDX-License-Identifier: MIT
 *
 * Every test runs with the rules of Windows and with those of the other systems. The reference below is written to be
 * obviously right, not to be fast: it copies a path into a list of names and works on the list.
 */
#include "file_path_rules.h"
#include "lnv_test.h"

#include "lunivect/core.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#  define WIN32_LEAN_AND_MEAN
#  define NOMINMAX
#  include <windows.h>
#endif

#define S(text) lnv_str_from_cstr(text)
#define NS LNV_ERR_INVALID_ARGUMENT
#define FOR_BOTH_RULES(r) for (r = &file_path_rules_windows; r != NULL; r = r == &file_path_rules_windows ? &file_path_rules_posix : NULL)

static uint32_t fpt_random(uint64_t *state, uint32_t below)
{
    *state = *state * 6364136223846793005ull + 1442695040888963407ull;
    return (uint32_t)((*state >> 33) % below);
}

static bool fpt_same(LnvStr a, const char *b)
{
    return a.len == strlen(b) && (a.len == 0u || memcmp(a.ptr, b, a.len) == 0);
}

/* ==== The reference ================================================================ */

#define REF_NAMES 64
#define REF_BYTES 128

typedef struct RefPath {
    char kind;              /* 'r' relative, '/' starts with a separator, 'd' drive, 's' share, 'c' like "C:a", 'x' no file */
    char root[2 * REF_BYTES + 4];   /* as normalized */
    int count;
    char names[REF_NAMES][REF_BYTES];
    bool colon;             /* where Windows does not allow it */
    bool other;             /* behind the prefix "\\\\?\\", and something else than the same path without it */
} RefPath;

static void ref_add(char *text, const char *more) { memcpy(text + strlen(text), more, strlen(more) + 1u); }
static bool ref_letter(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
static char ref_upper(char c) { return c >= 'a' && c <= 'z' ? (char)(c - 32) : c; }

static bool ref_word(const char *text, const char *upper)
{
    while (*upper != '\0' && ref_upper(*text) == *upper) { ++text; ++upper; }
    return *text == *upper;
}

/* Take one name from the front of `*rest`; false if there is none. */
static bool ref_take(const char **rest, char *out)
{
    int n = 0;
    while (**rest == '/') ++*rest;
    while (**rest != '\0' && **rest != '/') out[n++] = *(*rest)++;
    out[n] = '\0';
    return n > 0;
}

static void ref_share(RefPath *p, const char **rest)
{
    char server[REF_BYTES], share[REF_BYTES];
    p->kind = 'x';
    if (**rest == '/' || !ref_take(rest, server) || strncmp(*rest, "//", 2) == 0 || !ref_take(rest, share)) return;
    if (server[0] == '.' || server[0] == '?') return;
    if (strcmp(share, ".") == 0 || strcmp(share, "..") == 0 || ref_word(share, "PIPE") || ref_word(share, "MAILSLOT")) return;
    p->kind = 's';
    p->colon = strchr(server, ':') != NULL || strchr(share, ':') != NULL;
    (void)snprintf(p->root, sizeof(p->root), "//%s/%s", server, share);
}

static void ref_drive(RefPath *p, const char **rest)
{
    p->kind = (*rest)[2] == '/' ? 'd' : 'c';
    (void)snprintf(p->root, sizeof(p->root), "%c:/", ref_upper((*rest)[0]));
    *rest += 2;
}

static void ref_split(bool windows, const char *text, RefPath *p)
{
    char copy[4 * REF_BYTES];
    const char *rest = copy;
    size_t i;
    int depth = 0;
    memset(p, 0, sizeof(*p));
    p->kind = 'r';
    for (i = 0; text[i] != '\0'; ++i) copy[i] = windows && text[i] == '\\' ? '/' : text[i];
    copy[i] = '\0';
    if (!windows) {
        if (copy[0] == '/') p->kind = '/';
    } else if (strcmp(copy, "//.") == 0 || strcmp(copy, "//?") == 0 || strcmp(copy, "/?" "?") == 0 ||
               strncmp(copy, "//./", 4) == 0 || strncmp(copy, "/?" "?/", 4) == 0) {
        p->kind = 'x';
    } else if (strncmp(copy, "//?/", 4) == 0) {
        rest += 4;
        if (ref_letter(rest[0]) && rest[1] == ':' && rest[2] == '/') {
            ref_drive(p, &rest);
        } else if (ref_upper(rest[0]) == 'U' && ref_upper(rest[1]) == 'N' && ref_upper(rest[2]) == 'C' && rest[3] == '/') {
            rest += 4;
            ref_share(p, &rest);
        } else {
            p->kind = 'x';
        }
    } else if (strncmp(copy, "//", 2) == 0) {
        rest += 2;
        ref_share(p, &rest);
    } else if (copy[0] == '/') {
        p->kind = '/';
    } else if (ref_letter(copy[0]) && copy[1] == ':') {
        ref_drive(p, &rest);
    }
    if (p->kind == '/') p->root[0] = '/';
    if (p->kind == 'x') return;
    while (ref_take(&rest, p->names[p->count])) {
        const char *name = p->names[p->count++];
        const char last = name[strlen(name) - 1u];
        if (windows && strchr(name, ':') != NULL) p->colon = true;
        if (!windows || strncmp(copy, "//?/", 4) != 0 || strcmp(name, ".") == 0) continue;
        if (strcmp(name, "..") != 0) {
            ++depth;
            if (last == '.' || last == ' ') p->other = true;
        } else if (--depth < 0) {
            p->other = true;
        }
    }
}

/* Without "." and with ".." resolved. */
static void ref_resolve(RefPath *p)
{
    int i, n = 0;
    for (i = 0; i < p->count; ++i) {
        const bool up = strcmp(p->names[i], "..") == 0;
        if (strcmp(p->names[i], ".") == 0) continue;
        if (up && n > 0 && strcmp(p->names[n - 1], "..") != 0) { --n; continue; }
        if (up && p->kind != 'r') continue;
        memmove(p->names[n++], p->names[i], REF_BYTES);
    }
    p->count = n;
}

static bool ref_valid(const RefPath *p)
{
    return p->kind != 'x' && p->kind != 'c' && !p->colon && !p->other;
}

static void ref_join(char *out, const char *root, int up, char (*names)[REF_BYTES], int count)
{
    int i;
    out[0] = '\0';
    ref_add(out, root);
    for (i = 0; i < up + count; ++i) {
        const size_t len = strlen(out);
        if (len > 0u && out[len - 1u] != '/') ref_add(out, "/");
        ref_add(out, i < up ? ".." : names[i - up]);
    }
    if (out[0] == '\0') ref_add(out, ".");
}

static LnvResult ref_normalize(bool windows, const char *text, char *out)
{
    RefPath p;
    ref_split(windows, text, &p);
    out[0] = '\0';
    if (!ref_valid(&p)) return LNV_ERR_INVALID_ARGUMENT;
    ref_resolve(&p);
    if (windows && p.kind == '/' && p.count > 0 && strcmp(p.names[0], "?" "?") == 0) return LNV_ERR_INVALID_ARGUMENT;
    ref_join(out, p.root, 0, p.names, p.count);
    return LNV_OK;
}

static bool ref_same_root(const char *a, const char *b)
{
    while (*a != '\0' && ref_upper(*a) == ref_upper(*b)) { ++a; ++b; }
    return *a == *b;
}

static LnvResult ref_relative(bool windows, const char *from, const char *path, char *out)
{
    static RefPath f, p;
    char text[8 * REF_BYTES];
    int same = 0, i;
    out[0] = '\0';
    if (ref_normalize(windows, from, text) != LNV_OK || ref_normalize(windows, path, text) != LNV_OK) return LNV_ERR_INVALID_ARGUMENT;
    ref_split(windows, from, &f);
    ref_split(windows, path, &p);
    ref_resolve(&f);
    ref_resolve(&p);
    if (f.kind != p.kind) {
        const bool both_absolute = (f.kind == 'd' || f.kind == 's') && (p.kind == 'd' || p.kind == 's');
        return both_absolute ? LNV_ERR_NOT_FOUND : LNV_ERR_INVALID_ARGUMENT;
    }
    if (!ref_same_root(f.root, p.root)) return LNV_ERR_NOT_FOUND;
    while (same < f.count && same < p.count && strcmp(f.names[same], p.names[same]) == 0) ++same;
    for (i = same; i < f.count; ++i) {
        if (strcmp(f.names[i], "..") == 0) return LNV_ERR_NOT_FOUND;
    }
    ref_join(out, "", f.count - same, p.names + same, p.count - same);
    return LNV_OK;
}

/* ==== Examples ===================================================================== */

typedef struct PartCase {
    const char *path;
    bool absolute;
    const char *parent, *name, *stem, *extension;
} PartCase;

static void fpt_parts(const FilePathRules *r, const PartCase *cases, size_t count)
{
    size_t i;
    for (i = 0; i < count; ++i) {
        const PartCase *c = &cases[i];
        const LnvStr p = S(c->path);
        if (!fpt_same(r->parent(p), c->parent) || !fpt_same(r->name(p), c->name) || !fpt_same(r->stem(p), c->stem) ||
            !fpt_same(r->extension(p), c->extension) || r->is_absolute(p) != c->absolute) {
            lnv_test_failf(__FILE__, __LINE__, "%s '%s': absolute %d, parent '%.*s', name '%.*s', stem '%.*s', extension '%.*s'",
                           r->windows ? "windows" : "posix", c->path, (int)r->is_absolute(p), (int)r->parent(p).len, r->parent(p).ptr,
                           (int)r->name(p).len, r->name(p).ptr, (int)r->stem(p).len, r->stem(p).ptr, (int)r->extension(p).len, r->extension(p).ptr);
        }
    }
}

static void test_file_path_parts(void)
{
    static const PartCase both[] = {
        {"", false, "", "", "", ""},
        {"a", false, "", "a", "a", ""},
        {"a/b.txt", false, "a", "b.txt", "b", "txt"},
        {"a/b/", false, "a", "b", "b", ""},
        {"a//b.c//", false, "a", "b.c", "b", "c"},
        {"a.tar.gz", false, "", "a.tar.gz", "a.tar", "gz"},
        {"a.d/b", false, "a.d", "b", "b", ""},
        {".profile", false, "", ".profile", ".profile", ""},
        {"..a", false, "", "..a", "..a", ""},
        {".a.b", false, "", ".a.b", ".a", "b"},
        {"a.", false, "", "a.", "a.", ""},
        {"a.b.", false, "", "a.b.", "a.b.", ""},
        {"a..b", false, "", "a..b", "a.", "b"},
        {".", false, "", ".", ".", ""},
        {"a/..", false, "a", "..", "..", ""},
        {"...", false, "", "...", "...", ""},
        {"...a", false, "", "...a", "...a", ""},
        {"...a.b", false, "", "...a.b", "...a", "b"},
        {"/", true, "", "", "", ""},
        {"/a", true, "/", "a", "a", ""},
        {"/a/", true, "/", "a", "a", ""},
        {"/a/b", true, "/a", "b", "b", ""},
        {"\xE4\xBD\xA0/\xE5\xA5\xBD.\xE5\x90\x97", false, "\xE4\xBD\xA0", "\xE5\xA5\xBD.\xE5\x90\x97", "\xE5\xA5\xBD", "\xE5\x90\x97"},
    };
    static const PartCase posix[] = {
        {"//", true, "", "", "", ""},
        {"//a", true, "/", "a", "a", ""},
        {"//server/share", true, "//server", "share", "share", ""},
        {"a\\b.c", false, "", "a\\b.c", "a\\b", "c"},
        {"C:/a", false, "C:", "a", "a", ""},
        {"a:b.c", false, "", "a:b.c", "a:b", "c"},
        {"\\\\?\\C:\\a", false, "", "\\\\?\\C:\\a", "\\\\?\\C:\\a", ""},
    };
    static const PartCase windows[] = {
        {"a\\b.txt", false, "a", "b.txt", "b", "txt"},
        {"a/b\\", false, "a", "b", "b", ""},
        {"\\a", false, "\\", "a", "a", ""},
        {"C:/", true, "", "", "", ""},
        {"C:\\\\", true, "", "", "", ""},
        {"C:/a", true, "C:/", "a", "a", ""},
        {"A:/a", true, "A:/", "a", "a", ""},
        {"Z:/a", true, "Z:/", "a", "a", ""},
        {"a:/a", true, "a:/", "a", "a", ""},
        {"z:/a", true, "z:/", "a", "a", ""},
        {"c:\\\\a\\", true, "c:\\", "a", "a", ""},
        {"C:/a/b.c", true, "C:/a", "b.c", "b", "c"},
        {"//server/share", true, "", "", "", ""},
        {"\\\\server\\share\\", true, "", "", "", ""},
        {"//server/share//a", true, "//server/share", "a", "a", ""},
        {"//server/share/a.b/c", true, "//server/share/a.b", "c", "c", ""},
        {"//wsl$/Ubuntu/home", true, "//wsl$/Ubuntu", "home", "home", ""},
        {"\\\\?\\C:\\", true, "", "", "", ""},
        {"\\\\?\\C:\\a", true, "\\\\?\\C:\\", "a", "a", ""},
        {"//?/c:/a/b", true, "//?/c:/a", "b", "b", ""},
        {"\\\\?\\UNC\\server\\share", true, "", "", "", ""},
        {"\\\\?\\unc\\server\\share\\a", true, "\\\\?\\unc\\server\\share", "a", "a", ""},
        /* the current folder of a drive */
        {"C:", false, "", "", "", ""},
        {"C:a", false, "C:", "a", "a", ""},
        {"C:a/b", false, "C:a", "b", "b", ""},
        {"CC:/a", false, "CC:", "a", "a", ""},
        {"1:/a", false, "1:", "a", "a", ""},
        {"@:/a", false, "@:", "a", "a", ""},
        {"[:/a", false, "[:", "a", "a", ""},
        {"`:/a", false, "`:", "a", "a", ""},
        {"{:/a", false, "{:", "a", "a", ""},
        /* a second content of a file */
        {"a.exe:b.txt", false, "", "a.exe:b.txt", "a.exe:b.txt", ""},
        {"C:/a.b/c.d:e", true, "C:/a.b", "c.d:e", "c.d:e", ""},
        /* not paths of files */
        {"//", false, "", "", "", ""},
        {"//server", false, "", "", "", ""},
        {"//server/", false, "", "", "", ""},
        {"///server/share/a", false, "", "", "", ""},
        {"//server//share/a", false, "", "", "", ""},
        {"//server//", false, "", "", "", ""},
        {"\\\\?\\UNC\\server\\\\share\\a", false, "", "", "", ""},
        {"//server/../a/b", false, "", "", "", ""},
        {"//../share/a", false, "", "", "", ""},
        {"//server/./a", false, "", "", "", ""},
        {"\\\\.\\pipe\\a", false, "", "", "", ""},
        {"\\\\server\\pipe\\a", false, "", "", "", ""},
        {"//server/Pipe", false, "", "", "", ""},
        {"//server/MAILSLOT/a", false, "", "", "", ""},
        {"\\\\?\\UNC\\server\\PIPE\\a", false, "", "", "", ""},
        {"//./C:/a", false, "", "", "", ""},
        {"//.", false, "", "", "", ""},
        {"\\\\?\\", false, "", "", "", ""},
        {"\\\\?\\C:", false, "", "", "", ""},
        {"\\\\?\\C:a\\b", false, "", "", "", ""},
        {"\\\\?\\a\\b", false, "", "", "", ""},
        {"\\\\?\\Volume{0}\\a", false, "", "", "", ""},
        {"\\\\?\\UNC", false, "", "", "", ""},
        {"\\\\?\\XNC\\server\\share\\a", false, "", "", "", ""},
        {"\\\\?\\UXC\\server\\share\\a", false, "", "", "", ""},
        {"\\\\?\\UNX\\server\\share\\a", false, "", "", "", ""},
        {"\\\\?\\UNCserver\\share\\a", false, "", "", "", ""},
        {"\\\\?\\UNC\\server", false, "", "", "", ""},
        {"\\\\?\\UNC\\?\\C:\\a", false, "", "", "", ""},
        {"//?a/share/b", false, "", "", "", ""},
        {"//.a/share/b", false, "", "", "", ""},
        {"\\\\?\\\\UNC\\server\\share\\a", false, "", "", "", ""},
        {"\\\\?\\UNC\\.\\pipe\\a", false, "", "", "", ""},
        {"\\?" "?\\C:\\a", false, "", "", "", ""},
        {"/?" "?/C:/a", false, "", "", "", ""},
        {"\\?" "?", false, "", "", "", ""},
        /* but these are */
        {"//server/pipes/a", true, "//server/pipes", "a", "a", ""},
        {"//server/pip/a", true, "//server/pip", "a", "a", ""},
        {"//pipe/server/a", true, "//pipe/server", "a", "a", ""},
        {"/?" "?a/b", false, "/?" "?a", "b", "b", ""},
        {"/?/a", false, "/?", "a", "a", ""},
    };
    const FilePathRules *r;
    FOR_BOTH_RULES(r) {
        size_t i;
        for (i = 0; i < LNV_ARRAY_COUNT(both); ++i) {
            PartCase c = both[i];
            if (r->windows) c.absolute = false;   /* "/a" is on the current drive */
            fpt_parts(r, &c, 1u);
        }
        LNV_CHECK(r->parent(lnv_str_make(NULL, 0u)).len == 0u && r->extension(lnv_str_make(NULL, 0u)).len == 0u);
        LNV_CHECK(r->name(lnv_str_make(NULL, 0u)).len == 0u && r->stem(lnv_str_make(NULL, 0u)).len == 0u);
        LNV_CHECK(!r->is_absolute(lnv_str_make(NULL, 0u)));
        LNV_CHECK(fpt_same(r->name(lnv_str_make("a/b/c", 3u)), "b"));   /* nothing after the end is read */
    }
    fpt_parts(&file_path_rules_posix, posix, LNV_ARRAY_COUNT(posix));
    fpt_parts(&file_path_rules_windows, windows, LNV_ARRAY_COUNT(windows));
}

typedef struct AppendCase {
    const char *path, *name;
    const char *result;     /* NULL: refused */
} AppendCase;

static void fpt_append(const FilePathRules *r, const AppendCase *cases, size_t count)
{
    size_t i;
    for (i = 0; i < count; ++i) {
        const AppendCase *c = &cases[i];
        LnvStrBuf b;
        LnvResult result;
        lnv_strbuf_init(&b, NULL);
        LNV_CHECK_OK(lnv_strbuf_append_cstr(&b, c->path));
        result = r->append(&b, S(c->name));
        if (result != (c->result != NULL ? LNV_OK : NS) || strcmp(lnv_strbuf_cstr(&b), c->result != NULL ? c->result : c->path) != 0 ||
            b.len != strlen(lnv_strbuf_cstr(&b))) {
            lnv_test_failf(__FILE__, __LINE__, "%s '%s' + '%s': %d '%s'", r->windows ? "windows" : "posix", c->path, c->name, (int)result, lnv_strbuf_cstr(&b));
        }
        lnv_strbuf_destroy(&b);
    }
}

static void test_file_path_append(void)
{
    static const AppendCase both[] = {
        {"a", "b", "a/b"}, {"a/", "b", "a/b"}, {"", "b", "b"}, {"", "", ""}, {"a", "", "a"}, {"/", "a", "/a"}, {"/a", "b/c/", "/a/b/c/"},
        {"a", "..", "a/.."}, {"a", "../b", "a/../b"}, {"a", ".", "a/."}, {"a", "/b", NULL}, {"a", "/", NULL}, {"", "/b", NULL},
        {"a", "b\xFF", NULL}, {"a", "\xE4\xBD\xA0", "a/\xE4\xBD\xA0"},
    };
    static const AppendCase posix[] = {
        {"a", "\\b", "a/\\b"}, {"a\\", "b", "a\\/b"}, {"a", "C:/b", "a/C:/b"}, {"C:", "a", "C:/a"}, {"a", "b:c", "a/b:c"}, {"/", "?" "?/a", "/?" "?/a"},
    };
    static const AppendCase windows[] = {
        {"a", "\\b", NULL}, {"a\\", "b", "a\\b"}, {"a\\b", "c\\d", "a\\b/c\\d"}, {"C:/", "a", "C:/a"}, {"C:\\", "a", "C:\\a"},
        {"//server/share", "a", "//server/share/a"}, {"//server", "share", "//server/share"},
        /* it would lead somewhere else */
        {"a", "C:/b", NULL}, {"a", "C:b", NULL}, {"", "C:/b", NULL}, {"", "C:", NULL}, {"a", "//server/share", NULL},
        /* the second content of a file */
        {"a", "b:c", NULL}, {"a", "b/c:d", NULL}, {"a", ":", NULL},
        /* the current folder of a drive */
        {"C:", "a", NULL}, {"C:", "", "C:"}, {"C:a", "b", "C:a/b"},
        /* devices */
        {"/", "?" "?/pipe/a", NULL}, {"\\", "?" "?", NULL}, {"//", "./pipe/a", NULL}, {"//", "?/pipe/a", NULL}, {"/", "?" "?a", "/?" "?a"},
    };
    static const char *const self[] = {"a", "folder/", "abcdefghijklmnopqrstuvwxyz0123456789"};
    const FilePathRules *r;
    size_t i;
    FOR_BOTH_RULES(r) {
        LnvStrBuf b;
        fpt_append(r, both, LNV_ARRAY_COUNT(both));
        lnv_strbuf_init(&b, NULL);
        LNV_CHECK_EQ_INT(r->append(NULL, S("a")), NS);
        LNV_CHECK_EQ_INT(r->append(&b, lnv_str_make(NULL, 1u)), NS);
        LNV_CHECK_EQ_INT(r->append(&b, lnv_str_make("a\0b", 3u)), NS);
        LNV_CHECK_OK(r->append(&b, lnv_str_make(NULL, 0u)));
        LNV_CHECK_EQ_U64(b.len, 0u);
        for (i = 0; i < LNV_ARRAY_COUNT(self); ++i) {   /* the name is a part of the path, which moves when it grows */
            char want[128];
            const size_t len = strlen(self[i]);
            uint32_t k;
            for (k = 0; k < 40u; ++k) {
                lnv_strbuf_destroy(&b);
                lnv_strbuf_init(&b, NULL);
                LNV_CHECK_OK(lnv_strbuf_reserve(&b, k));
                LNV_CHECK_OK(lnv_strbuf_append_cstr(&b, self[i]));
                LNV_CHECK_OK(r->append(&b, lnv_strbuf_view(&b)));
                (void)snprintf(want, sizeof(want), "%s%s%s", self[i], self[i][len - 1u] == '/' ? "" : "/", self[i]);
                LNV_CHECK(strcmp(lnv_strbuf_cstr(&b), want) == 0);
            }
        }
        lnv_strbuf_destroy(&b);
    }
    fpt_append(&file_path_rules_posix, posix, LNV_ARRAY_COUNT(posix));
    fpt_append(&file_path_rules_windows, windows, LNV_ARRAY_COUNT(windows));
}

typedef struct NormCase {
    const char *path;
    const char *result;     /* NULL: refused */
} NormCase;

static void fpt_normalize(const FilePathRules *r, const NormCase *cases, size_t count)
{
    LnvStrBuf b;
    size_t i;
    lnv_strbuf_init(&b, NULL);
    LNV_CHECK_OK(lnv_strbuf_append_cstr(&b, "before"));
    for (i = 0; i < count; ++i) {
        const NormCase *c = &cases[i];
        char ref[8 * REF_BYTES];
        const LnvResult result = r->normalize(S(c->path), &b);
        if (result != (c->result != NULL ? LNV_OK : NS) || strcmp(lnv_strbuf_cstr(&b), c->result != NULL ? c->result : "") != 0 ||
            b.len != strlen(lnv_strbuf_cstr(&b))) {
            lnv_test_failf(__FILE__, __LINE__, "%s '%s': %d '%s'", r->windows ? "windows" : "posix", c->path, (int)result, lnv_strbuf_cstr(&b));
        }
        /* the reference has to know the examples too */
        LNV_CHECK_EQ_INT(ref_normalize(r->windows, c->path, ref), c->result != NULL ? LNV_OK : NS);
        LNV_CHECK(strcmp(ref, c->result != NULL ? c->result : "") == 0);
    }
    lnv_strbuf_destroy(&b);
}

static void test_file_path_normalize(void)
{
    static const NormCase both[] = {
        {"", "."}, {".", "."}, {"./", "."}, {"a", "a"}, {"a/", "a"}, {"a//b/./c", "a/b/c"}, {"a/..", "."}, {"a/../..", ".."},
        {"a/../../b", "../b"}, {"../..", "../.."}, {"../a/../b", "../b"}, {"../../a/../../b", "../../../b"}, {"a/b/../../c", "c"},
        {"...", "..."}, {"a/.../b", "a/.../b"}, {"..a/../b", "b"}, {"/", "/"}, {"/..", "/"}, {"/../../a", "/a"}, {"/a/..", "/"},
        {"/a/b/../c/", "/a/c"}, {"/./a", "/a"}, {" /a. ", " /a. "}, {"\xE4\xBD\xA0/../\xE5\xA5\xBD", "\xE5\xA5\xBD"},
    };
    static const NormCase posix[] = {
        {"//", "/"}, {"//server/share/..", "/server"}, {"a\\..\\b", "a\\..\\b"}, {"C:/a", "C:/a"}, {"C:/..", "."}, {"a:b", "a:b"},
        {"\\\\?\\C:\\a", "\\\\?\\C:\\a"}, {"/?" "?/C:/a", "/?" "?/C:/a"}, {"a/../C:/b", "C:/b"},
    };
    static const NormCase windows[] = {
        {"a\\b/c\\", "a/b/c"}, {"\\a\\..\\b", "/b"}, {"c:\\", "C:/"}, {"c:\\a", "C:/a"}, {"C:/a/../..", "C:/"}, {"C://a", "C:/a"},
        {"\\\\server\\share", "//server/share"}, {"//server/share/", "//server/share"}, {"//server/share//a/..", "//server/share"},
        {"//server/share/../../a", "//server/share/a"}, {"//Server/Share/a", "//Server/Share/a"},
        {"\\\\?\\c:\\a\\", "C:/a"}, {"\\\\?\\C:\\", "C:/"}, {"\\\\?\\C:\\a\\..\\b\\.", "C:/b"}, {"//?/C:/a", "C:/a"},
        {"\\\\?\\UNC\\server\\share\\a", "//server/share/a"}, {"\\\\?\\Unc\\server\\share\\a\\..", "//server/share"},
        {"C:/con", "C:/con"}, {"a?", "a?"}, {"C:/a. ", "C:/a. "}, {"/a?" "?/b", "/a?" "?/b"}, {"a/?" "?/b", "a/?" "?/b"},
        /* the current folder of a drive, and names that would become a drive */
        {"C:", NULL}, {"C:a", NULL}, {"C:..", NULL}, {"a/../C:/b", NULL}, {"./C:/b", NULL}, {"./C:", NULL}, {"/C:/b", NULL}, {"C:/a/../D:/b", NULL},
        /* the second content of a file */
        {"a:b", NULL}, {"C:/a:b/c", NULL}, {"a.txt::$DATA", NULL}, {"//server:80/share/a", NULL}, {"//server/C:/a", NULL}, {"a:b/..", NULL},
        /* behind the prefix ".." leaves the drive or the share, and "a." is another file than "a" */
        {"\\\\?\\C:\\..", NULL}, {"\\\\?\\C:\\a\\..\\..\\b", NULL}, {"//?/UNC/server/share/../../other/a", NULL}, {"\\\\?\\UNC\\server\\share\\..", NULL},
        {"\\\\?\\C:\\a.", NULL}, {"\\\\?\\C:\\a \\b", NULL}, {"\\\\?\\C:\\...", NULL}, {"\\\\?\\C:\\a.\\..\\b", NULL}, {"//?/UNC/server/share/a.", NULL},
        /* devices and what is not complete */
        {"//server/pipe/a", NULL}, {"\\\\localhost\\Mailslot\\a", NULL}, {"//?/UNC/localhost/pipe/a", NULL},
        {"\\\\.\\pipe\\a", NULL}, {"\\\\?\\C:", NULL}, {"\\\\?\\C:a", NULL}, {"\\\\?\\Volume{0}\\a", NULL}, {"\\\\?\\UNC\\server", NULL},
        {"\\\\?\\UNC\\?\\C:\\a", NULL}, {"\\\\?\\UNC\\.\\pipe\\a", NULL}, {"//server", NULL}, {"//", NULL}, {"///a/b", NULL}, {"//server//share/a", NULL}, {"//server/../a", NULL},
        {"\\?" "?\\C:\\a", NULL}, {"\\?" "?\\pipe\\a", NULL}, {"/a/../?" "?/pipe/a", NULL}, {"/./?" "?", NULL},
    };
    const FilePathRules *r;
    FOR_BOTH_RULES(r) {
        char *text = (char *)malloc(LNV_FILE_PATH_MAX_BYTES + 2u);
        LnvStrBuf b;
        fpt_normalize(r, both, LNV_ARRAY_COUNT(both));
        LNV_REQUIRE(text != NULL);
        lnv_strbuf_init(&b, NULL);
        LNV_CHECK_EQ_INT(r->normalize(S("a"), NULL), NS);
        LNV_CHECK_EQ_INT(r->normalize(lnv_str_make(NULL, 1u), &b), NS);
        LNV_CHECK_OK(r->normalize(lnv_str_make(NULL, 0u), &b));
        LNV_CHECK(strcmp(lnv_strbuf_cstr(&b), ".") == 0);
        LNV_CHECK_EQ_INT(r->normalize(lnv_strbuf_view(&b), &b), NS);   /* a mistake that must not go unnoticed */
        LNV_CHECK_EQ_INT(r->normalize(lnv_str_make("a\0b", 3u), &b), NS);
        LNV_CHECK_EQ_INT(r->normalize(S("a/\xC0\xAE\xC0\xAE/b"), &b), NS);   /* ".." written in a wrong way */
        LNV_CHECK_EQ_U64(b.len, 0u);
        memset(text, 'a', LNV_FILE_PATH_MAX_BYTES + 1u);
        LNV_CHECK_OK(r->normalize(lnv_str_make(text, LNV_FILE_PATH_MAX_BYTES), &b));
        LNV_CHECK_EQ_U64(b.len, LNV_FILE_PATH_MAX_BYTES);
        LNV_CHECK_EQ_INT(r->normalize(lnv_str_make(text, LNV_FILE_PATH_MAX_BYTES + 1u), &b), LNV_ERR_LIMIT_EXCEEDED);
        LNV_CHECK_EQ_U64(b.len, 0u);
        lnv_strbuf_destroy(&b);
        free(text);
    }
    fpt_normalize(&file_path_rules_posix, posix, LNV_ARRAY_COUNT(posix));
    fpt_normalize(&file_path_rules_windows, windows, LNV_ARRAY_COUNT(windows));
}

typedef struct RelCase {
    const char *from, *path;
    LnvResult result;
    const char *text;
} RelCase;

static void fpt_relative(const FilePathRules *r, const RelCase *cases, size_t count)
{
    LnvStrBuf b;
    size_t i;
    lnv_strbuf_init(&b, NULL);
    for (i = 0; i < count; ++i) {
        const RelCase *c = &cases[i];
        char ref[16 * REF_BYTES];
        const LnvResult result = r->relative(S(c->from), S(c->path), &b);
        if (result != c->result || strcmp(lnv_strbuf_cstr(&b), c->text) != 0 || b.len != strlen(c->text)) {
            lnv_test_failf(__FILE__, __LINE__, "%s '%s' -> '%s': %d '%s'", r->windows ? "windows" : "posix", c->from, c->path, (int)result, lnv_strbuf_cstr(&b));
        }
        if (strchr(c->from, 0xFF) != NULL || strchr(c->path, 0xFF) != NULL) continue;   /* the reference does not look at UTF-8 */
        LNV_CHECK_EQ_INT(ref_relative(r->windows, c->from, c->path, ref), c->result);
        LNV_CHECK(strcmp(ref, c->text) == 0);
    }
    lnv_strbuf_destroy(&b);
}

static void test_file_path_relative(void)
{
    static const RelCase both[] = {
        {"/a/b", "/a/c/d", LNV_OK, "../c/d"}, {"/a", "/a", LNV_OK, "."}, {"/a/", "/a/b", LNV_OK, "b"}, {"/a/b", "/a", LNV_OK, ".."},
        {"/", "/a", LNV_OK, "a"}, {"/a/b", "/", LNV_OK, "../.."}, {"/", "/", LNV_OK, "."}, {"/ab", "/a", LNV_OK, "../a"}, {"/a", "/ab", LNV_OK, "../ab"},
        {"/a", "/A", LNV_OK, "../A"},
        {"a/b", "a/c", LNV_OK, "../c"}, {"", "a", LNV_OK, "a"}, {".", "", LNV_OK, "."}, {"a", "", LNV_OK, ".."}, {"a", "..", LNV_OK, "../.."},
        {"..", "../a", LNV_OK, "a"}, {"../a", "../b", LNV_OK, "../b"}, {"..", "../..", LNV_OK, ".."},
        {"..", "a", LNV_ERR_NOT_FOUND, ""}, {"..", ".", LNV_ERR_NOT_FOUND, ""}, {"../../a", "../b", LNV_ERR_NOT_FOUND, ""},
        {"a/./x/..", "a/b/../c", LNV_OK, "c"},
        {"/a", "a", NS, ""}, {"a", "/a", NS, ""}, {"/a", "", NS, ""},
        {"a\xFF", "a", NS, ""}, {"a", "a\xFF", NS, ""},
    };
    static const RelCase windows[] = {
        {"C:\\a\\b", "c:/a/c", LNV_OK, "../c"}, {"C:/", "C:/a", LNV_OK, "a"}, {"C:/a", "C:/", LNV_OK, ".."},
        {"C:/a", "D:/a", LNV_ERR_NOT_FOUND, ""}, {"C:/a", "//server/share/a", LNV_ERR_NOT_FOUND, ""}, {"//server/share", "C:/", LNV_ERR_NOT_FOUND, ""},
        {"//server/share/a", "\\\\SERVER\\Share\\b", LNV_OK, "../b"}, {"//server/share", "//server/share/a", LNV_OK, "a"},
        {"//server/share/a", "//server/share", LNV_OK, ".."}, {"//server/share", "//server/share2/a", LNV_ERR_NOT_FOUND, ""},
        {"//server/a/b", "//server/c/b", LNV_ERR_NOT_FOUND, ""}, {"//s/\xC3\xA4", "//s/\xC3\x84", LNV_ERR_NOT_FOUND, ""}, {"//s/@", "//s/`", LNV_ERR_NOT_FOUND, ""}, {"//a/Z", "//A/z", LNV_OK, "."}, {"Z:/", "z:/", LNV_OK, "."}, {"//s/{", "//s/[", LNV_ERR_NOT_FOUND, ""},
        {"\\\\?\\C:\\a", "C:/a/b", LNV_OK, "b"}, {"C:/A", "C:/a", LNV_OK, "../a"},
        {"/a", "C:/a", NS, ""}, {"C:/a", "/a", NS, ""}, {"a", "C:/a", NS, ""}, {"C:/a", "a", NS, ""},
        {"C:", "C:/a", NS, ""}, {"C:/a", "C:b", NS, ""}, {"C:/a", "C:/a/D:/b", NS, ""}, {"//server", "//server/share", NS, ""}, {"C:/a", "\\\\.\\pipe\\a", NS, ""},
    };
    static const RelCase posix[] = {
        {"//a/b", "/a/c", LNV_OK, "../c"}, {"C:/a", "D:/a", LNV_OK, "../../D:/a"}, {"a\\b", "a\\c", LNV_OK, "../a\\c"},
    };
    const FilePathRules *r;
    FOR_BOTH_RULES(r) {
        LnvStrBuf b;
        char *text = (char *)malloc(LNV_FILE_PATH_MAX_BYTES + 2u);
        uint32_t i;
        fpt_relative(r, both, LNV_ARRAY_COUNT(both));
        LNV_REQUIRE(text != NULL);
        lnv_strbuf_init(&b, NULL);
        LNV_CHECK_EQ_INT(r->relative(S("a"), S("a"), NULL), NS);
        LNV_CHECK_EQ_INT(r->relative(lnv_str_make(NULL, 1u), S("a"), &b), NS);
        LNV_CHECK_EQ_INT(r->relative(S("a"), lnv_str_make(NULL, 1u), &b), NS);
        LNV_CHECK_OK(lnv_strbuf_append(&b, S("a/b")));      /* neither can be a part of the result */
        LNV_CHECK_EQ_INT(r->relative(lnv_strbuf_view(&b), S("a"), &b), NS);
        LNV_CHECK_EQ_U64(b.len, 0u);
        LNV_CHECK_OK(lnv_strbuf_append(&b, S("a/b")));
        LNV_CHECK_EQ_INT(r->relative(S("a"), lnv_str_make(b.data + 2, 1u), &b), NS);
        LNV_CHECK_EQ_U64(b.len, 0u);
        for (i = 0; i < 2u; ++i) {   /* 1365 times "../" and one letter are 4096 bytes, one more folder is too much */
            const size_t folders = 1365u + i;
            size_t k;
            for (k = 0; k < folders; ++k) memcpy(text + 2u * k, "a/", 2u);
            LNV_CHECK_EQ_INT(r->relative(lnv_str_make(text, 2u * folders), S("b"), &b), i == 0u ? LNV_OK : LNV_ERR_LIMIT_EXCEEDED);
            LNV_CHECK_EQ_U64(b.len, i == 0u ? 4096u : 0u);
        }
        memset(text, 'a', LNV_FILE_PATH_MAX_BYTES + 1u);
        LNV_CHECK_EQ_INT(r->relative(S("a"), lnv_str_make(text, LNV_FILE_PATH_MAX_BYTES + 1u), &b), LNV_ERR_LIMIT_EXCEEDED);
        LNV_CHECK_EQ_INT(r->relative(lnv_str_make(text, LNV_FILE_PATH_MAX_BYTES + 1u), S("a"), &b), LNV_ERR_LIMIT_EXCEEDED);
        lnv_strbuf_destroy(&b);
        free(text);
    }
    fpt_relative(&file_path_rules_posix, posix, LNV_ARRAY_COUNT(posix));
    fpt_relative(&file_path_rules_windows, windows, LNV_ARRAY_COUNT(windows));
}

/* ==== Many paths, compared with the reference ====================================== */

/* How the parts have to lie in the path; there is only one way to get this right. */
static bool fpt_parts_ok(const FilePathRules *r, const char *text, LnvStr path)
{
    static RefPath ref;
    const LnvStr parent = r->parent(path), name = r->name(path), stem = r->stem(path), ext = r->extension(path);
    size_t i, root;
    ref_split(r->windows, text, &ref);
    if (r->is_absolute(path) != (r->windows ? ref.kind == 'd' || ref.kind == 's' : ref.kind == '/')) return false;
    if (stem.len + (ext.len > 0u ? ext.len + 1u : 0u) != name.len) return false;
    if (name.len == 0u) return parent.len == 0u && ref.count == 0;
    if (ref.count == 0 || !fpt_same(name, ref.names[ref.count - 1])) return false;
    if (stem.ptr != name.ptr || (ext.len > 0u && (ext.ptr != name.ptr + stem.len + 1u || stem.ptr[stem.len] != '.'))) return false;
    if (name.ptr < path.ptr || (size_t)(name.ptr - path.ptr) < parent.len || (parent.len > 0u && parent.ptr != path.ptr)) return false;
#define IS_SEPARATOR(c) ((c) == '/' || (r->windows && (c) == '\\'))
    for (i = (size_t)(name.ptr - path.ptr) + name.len; i < path.len; ++i) if (!IS_SEPARATOR(path.ptr[i])) return false;
    for (i = parent.len; i < (size_t)(name.ptr - path.ptr); ++i) if (!IS_SEPARATOR(path.ptr[i])) return false;
    /* a separator at the end of the parent only belongs to a root, and only the first one */
    if (parent.len == 0u) return ref.kind == 'r' && ref.count == 1;
    if (!IS_SEPARATOR(parent.ptr[parent.len - 1u])) return ref.count > 1 || ref.kind == 's' || ref.kind == 'c';
    root = ref.kind == '/' ? 1u : ref.kind == 'd' ? (IS_SEPARATOR(path.ptr[0]) ? 7u : 3u) : 0u;
    return ref.count == 1 && parent.len == root;
#undef IS_SEPARATOR
}

static void fpt_one(const FilePathRules *r, const char *text, LnvStrBuf *a, LnvStrBuf *b, uint32_t *failed)
{
    char want[8 * REF_BYTES];
    const LnvResult expected = ref_normalize(r->windows, text, want);
    const size_t len = strlen(text);
    char *exact = (char *)malloc(len > 0u ? len : 1u);      /* so that reading behind the end does not go unnoticed */
    LnvStr path;
    LnvResult result;
    bool ok;
    LNV_REQUIRE(exact != NULL);
    memcpy(exact, text, len);
    path = lnv_str_make(exact, len);
    result = r->normalize(path, a);
    ok = result == expected && strcmp(lnv_strbuf_cstr(a), want) == 0 && fpt_parts_ok(r, text, path);
    if (ok && result == LNV_OK) {
        ok = r->normalize(lnv_strbuf_view(a), b) == LNV_OK && strcmp(lnv_strbuf_cstr(b), want) == 0;   /* twice is the same */
        ok = ok && r->is_absolute(path) == r->is_absolute(lnv_strbuf_view(a));
    }
    if (ok && r->name(path).len > 0u) {   /* parent and name give the path again */
        const LnvStr parent = r->parent(path), name = r->name(path);
        const bool drive_only = parent.len == 2u && ref_letter(parent.ptr[0]) && parent.ptr[1] == ':';
        const LnvResult want_result = r->windows && (memchr(name.ptr, ':', name.len) != NULL || drive_only) ? NS : LNV_OK;
        lnv_strbuf_clear(b);
        ok = lnv_strbuf_append(b, parent) == LNV_OK && r->append(b, name) == want_result;
        if (ok && want_result == LNV_OK) {
            char again[8 * REF_BYTES];
            ok = ref_normalize(r->windows, lnv_strbuf_cstr(b), again) == expected && strcmp(again, want) == 0;
        }
    }
    if (!ok && ++*failed <= 10u) {
        lnv_test_failf(__FILE__, __LINE__, "%s '%s': %d '%s', expected %d '%s'", r->windows ? "windows" : "posix", text, (int)result, lnv_strbuf_cstr(a), (int)expected, want);
    }
    free(exact);
}

static const char *const g_tokens[] = {"/", "\\", "a", "b.c", ".", "..", "C:", "c:", ":", "?", "\\\\?\\", "UNC", "//s/t", " ", "\xC3\xA9"};

/* Every sequence of up to four of the pieces above. */
static void test_file_path_every_short_path(void)
{
    const uint32_t n = (uint32_t)LNV_ARRAY_COUNT(g_tokens);
    const FilePathRules *r;
    LnvStrBuf a, b;
    uint32_t failed = 0, i;
    lnv_strbuf_init(&a, NULL);
    lnv_strbuf_init(&b, NULL);
    FOR_BOTH_RULES(r) {
        for (i = 0; i < (n + 1u) * (n + 1u) * (n + 1u) * (n + 1u); ++i) {
            char text[64] = "";
            uint32_t k = i, d;
            for (d = 0; d < 4u; ++d, k /= n + 1u) {
                if (k % (n + 1u) != 0u) ref_add(text, g_tokens[k % (n + 1u) - 1u]);
            }
            fpt_one(r, text, &a, &b, &failed);
        }
    }
    LNV_CHECK_EQ_U64(failed, 0u);
    lnv_strbuf_destroy(&a);
    lnv_strbuf_destroy(&b);
}

static void fpt_random_path(uint64_t *seed, char *text)
{
    static const char *const starts[] = {"", "", "/", "C:/", "c:\\", "D:/", "//s/t/", "//S/t", "//s//t/", "\\\\?\\C:\\", "\\\\?\\UNC\\s\\T\\", "../", "../../"};
    static const char *const names[] = {"a", "b", "a.b", "..", "..", ".", "A", "ab", "", "\xC3\xA9"};
    uint32_t count = fpt_random(seed, 7u);
    text[0] = '\0';
    ref_add(text, starts[fpt_random(seed, (uint32_t)LNV_ARRAY_COUNT(starts))]);
    if (fpt_random(seed, 20u) == 0u) ref_add(text, g_tokens[fpt_random(seed, (uint32_t)LNV_ARRAY_COUNT(g_tokens))]);
    while (count-- > 0u) {
        ref_add(text, names[fpt_random(seed, (uint32_t)LNV_ARRAY_COUNT(names))]);
        if (count > 0u || fpt_random(seed, 4u) == 0u) ref_add(text, fpt_random(seed, 4u) == 0u ? "\\" : "/");
    }
}

static void test_file_path_random(void)
{
    const FilePathRules *r;
    LnvStrBuf a, b, c;
    uint64_t seed = 20261224u;
    uint32_t failed = 0, found = 0, i;
    lnv_strbuf_init(&a, NULL);
    lnv_strbuf_init(&b, NULL);
    lnv_strbuf_init(&c, NULL);
    FOR_BOTH_RULES(r) {
        for (i = 0; i < 100000u; ++i) {
            char from[256], path[256], want[16 * REF_BYTES], full[8 * REF_BYTES];
            LnvResult expected, result;
            bool ok;
            fpt_random_path(&seed, from);
            fpt_random_path(&seed, path);
            fpt_one(r, path, &a, &b, &failed);
            expected = ref_relative(r->windows, from, path, want);
            result = r->relative(S(from), S(path), &a);
            ok = result == expected && strcmp(lnv_strbuf_cstr(&a), want) == 0;
            if (ok && result == LNV_OK) {   /* go there: from the folder along the result is the path */
                ++found;
                /* `from` in one spelling: behind the prefix of Windows nothing may be added to it as it is. */
                ok = r->normalize(S(from), &b) == LNV_OK && r->append(&b, lnv_strbuf_view(&a)) == LNV_OK &&
                     r->normalize(lnv_strbuf_view(&b), &c) == LNV_OK && ref_normalize(r->windows, path, full) == LNV_OK &&
                     !r->is_absolute(lnv_strbuf_view(&a));
                if (ok) ok = r->windows && (full[0] == '/' && full[1] == '/') ? ref_same_root(lnv_strbuf_cstr(&c), full) : strcmp(lnv_strbuf_cstr(&c), full) == 0;
            }
            if (!ok && ++failed <= 10u) {
                lnv_test_failf(__FILE__, __LINE__, "%s '%s' -> '%s': %d '%s', expected %d '%s'", r->windows ? "windows" : "posix", from, path, (int)result,
                               lnv_strbuf_cstr(&a), (int)expected, want);
            }
        }
    }
    LNV_CHECK_EQ_U64(failed, 0u);
    LNV_CHECK(found > 20000u);   /* not only errors */
    lnv_strbuf_destroy(&a);
    lnv_strbuf_destroy(&b);
    lnv_strbuf_destroy(&c);
}

/* The functions of the library follow the rules of this system. */
static void test_file_path_this_system(void)
{
#if defined(_WIN32)
    const FilePathRules *r = &file_path_rules_windows;
#else
    const FilePathRules *r = &file_path_rules_posix;
#endif
    LnvStrBuf a, b;
    uint64_t seed = 7u;
    uint32_t i;
    lnv_strbuf_init(&a, NULL);
    lnv_strbuf_init(&b, NULL);
    for (i = 0; i < 2000u; ++i) {
        char from[256], path[256];
        LnvStr p;
        fpt_random_path(&seed, from);
        fpt_random_path(&seed, path);
        p = S(path);
        LNV_CHECK(lnv_str_eq(lnv_file_path_name(p), r->name(p)) && lnv_str_eq(lnv_file_path_parent(p), r->parent(p)));
        LNV_CHECK(lnv_str_eq(lnv_file_path_stem(p), r->stem(p)) && lnv_str_eq(lnv_file_path_extension(p), r->extension(p)));
        LNV_CHECK(lnv_file_path_is_absolute(p) == r->is_absolute(p));
        LNV_CHECK(lnv_file_path_normalize(p, &a) == r->normalize(p, &b) && lnv_str_eq(lnv_strbuf_view(&a), lnv_strbuf_view(&b)));
        LNV_CHECK(lnv_file_path_relative(S(from), p, &a) == r->relative(S(from), p, &b) && lnv_str_eq(lnv_strbuf_view(&a), lnv_strbuf_view(&b)));
        LNV_CHECK(lnv_file_path_append(&a, p) == r->append(&b, p) && lnv_str_eq(lnv_strbuf_view(&a), lnv_strbuf_view(&b)));
        lnv_file_path_to_native(&a);
        r->to_native(&b);
        LNV_CHECK(lnv_str_eq(lnv_strbuf_view(&a), lnv_strbuf_view(&b)));
    }
    lnv_strbuf_destroy(&a);
    lnv_strbuf_destroy(&b);
}

static void test_file_path_to_native(void)
{
    static const char text[] = "//server/share/a\\b/\xE4\xBD\xA0";
    const FilePathRules *r;
    FOR_BOTH_RULES(r) {
        LnvStrBuf b;
        lnv_strbuf_init(&b, NULL);
        r->to_native(&b);   /* nothing to do */
        LNV_CHECK_EQ_U64(b.len, 0u);
        LNV_CHECK_OK(lnv_strbuf_append_cstr(&b, text));
        r->to_native(&b);
        LNV_CHECK(strcmp(lnv_strbuf_cstr(&b), r->windows ? "\\\\server\\share\\a\\b\\\xE4\xBD\xA0" : text) == 0);
        r->to_native(NULL);
        lnv_strbuf_destroy(&b);
    }
}

typedef struct FailingAlloc {
    LnvAllocator iface;
    uint32_t left;      /* allocations until they fail */
} FailingAlloc;

static void *fpt_alloc(void *user, size_t size, size_t align)
{
    FailingAlloc *a = (FailingAlloc *)user;
    if (a->left == 0u) return NULL;
    --a->left;
    return lnv_alloc(lnv_default_allocator(), size, align);
}

static void *fpt_realloc(void *user, void *ptr, size_t old_size, size_t new_size, size_t align)
{
    FailingAlloc *a = (FailingAlloc *)user;
    if (a->left == 0u) return NULL;
    --a->left;
    return lnv_realloc(lnv_default_allocator(), ptr, old_size, new_size, align);
}

static void fpt_free(void *user, void *ptr, size_t size, size_t align)
{
    LNV_UNUSED(user);
    lnv_free(lnv_default_allocator(), ptr, size, align);
}

static void test_file_path_memory(void)
{
    const FilePathRules *r;
    FOR_BOTH_RULES(r) {
        static const char longer[] = "abcdefghijklmnopqrstuvwxyz/abcdefghijklmnopqrstuvwxyz";
        uint32_t left;
        for (left = 0; left < 8u; ++left) {
            FailingAlloc a;
            LnvStrBuf b;
            LnvResult result;
            memset(&a, 0, sizeof(a));
            a.iface.size = sizeof(a.iface);
            a.iface.user = &a;
            a.iface.alloc = fpt_alloc;
            a.iface.realloc = fpt_realloc;
            a.iface.free = fpt_free;
            a.left = left;
            lnv_strbuf_init(&b, &a.iface);
            result = r->normalize(S(longer), &b);
            LNV_CHECK(result == (left > 0u ? LNV_OK : LNV_ERR_OUT_OF_MEMORY) && b.len == (left > 0u ? strlen(longer) : 0u));
            result = r->relative(S("x/y"), S(longer), &b);
            LNV_CHECK(result == LNV_OK ? strncmp(lnv_strbuf_cstr(&b), "../../abc", 9u) == 0 : result == LNV_ERR_OUT_OF_MEMORY && b.len == 0u);
            LNV_CHECK(result == LNV_OK || left < 7u);
            lnv_strbuf_destroy(&b);
            lnv_strbuf_init(&b, &a.iface);
            a.left = 0u;
            LNV_CHECK_EQ_INT(r->append(&b, S("a")), LNV_ERR_OUT_OF_MEMORY);
            LNV_CHECK_EQ_U64(b.len, 0u);
            a.left = 1u;
            LNV_CHECK_OK(lnv_strbuf_append_cstr(&b, "a"));
            LNV_CHECK_EQ_INT(r->append(&b, S(longer)), LNV_ERR_OUT_OF_MEMORY);
            LNV_CHECK(strcmp(lnv_strbuf_cstr(&b), "a") == 0);
            /* the name fits into the 32 bytes of the first allocation, the separator does not */
            LNV_CHECK_EQ_INT(r->append(&b, lnv_str_make(longer, 30u)), LNV_ERR_OUT_OF_MEMORY);
            LNV_CHECK(strcmp(lnv_strbuf_cstr(&b), "a") == 0 && b.len == 1u);
            LNV_CHECK_OK(r->append(&b, lnv_str_make(longer, 20u)));
            lnv_strbuf_destroy(&b);
        }
    }
}

#if defined(_WIN32)
/* For ordinary absolute paths Windows itself says what they mean. */
static void test_file_path_as_windows_says(void)
{
    static const char *const starts[] = {"C:/", "d:\\", "//server/share/", "\\\\server\\share", "\\\\?\\C:\\", "\\\\?\\UNC\\server\\share\\"};
    static const char *const names[] = {"a", "b.c", ".d", "..", ".", "x y", "...e", "A"};
    uint64_t seed = 99u;
    LnvStrBuf ours;
    uint32_t i;
    lnv_strbuf_init(&ours, NULL);
    for (i = 0; i < 20000u; ++i) {
        char text[256], theirs[1024];
        WCHAR wide[256], full[1024];
        const char *start = starts[fpt_random(&seed, (uint32_t)LNV_ARRAY_COUNT(starts))];
        uint32_t count = 1u + fpt_random(&seed, 7u), k, up = 0;
        size_t n = 0;
        char *t = theirs;
        text[0] = '\0';
        ref_add(text, start);
        while (count-- > 0u) {
            const uint32_t pick = fpt_random(&seed, (uint32_t)LNV_ARRAY_COUNT(names));
            /* Behind the prefix Windows takes server and share away with ".."; we refuse that (see the examples). */
            if (pick == 3u) { if (up == 0u && start[2] == '?') continue; if (up > 0u) --up; } else if (pick != 4u) ++up;
            ref_add(text, fpt_random(&seed, 3u) == 0u ? "\\" : "/");
            ref_add(text, names[pick]);
        }
        for (k = 0; k <= strlen(text); ++k) wide[k] = (WCHAR)(unsigned char)text[k];
        LNV_REQUIRE(GetFullPathNameW(wide, 1024u, full, NULL) > 0u);
        for (k = 0; full[k] != 0; ++k) theirs[k] = full[k] == L'\\' ? '/' : (char)full[k];
        theirs[k] = '\0';
        n = k;
        if (strncmp(t, "//?/UNC/", 8u) == 0) { t += 6; t[0] = '/'; n -= 6u; } else if (strncmp(t, "//?/", 4u) == 0) { t += 4; n -= 4u; }
        while (n > 3u && t[n - 1u] == '/') t[--n] = '\0';
        if (n == 2u && t[1] == ':') ref_add(t, "/");   /* behind the prefix ".." takes the separator of the drive too */
        if (t[1] == ':') t[0] = ref_upper(t[0]);
        if (lnv_file_path_normalize(S(text), &ours) != LNV_OK || strcmp(lnv_strbuf_cstr(&ours), t) != 0) {
            lnv_test_failf(__FILE__, __LINE__, "'%s': '%s', Windows says '%s'", text, lnv_strbuf_cstr(&ours), t);
            break;
        }
    }
    lnv_strbuf_destroy(&ours);
}
#endif

/* ==== Natural order ================================================================ */

static int fpt_sign(int v) { return v < 0 ? -1 : v > 0; }

/* Every number written with 40 digits, small letters, and then compared byte by byte. */
static int ref_cmp_natural(const char *a, const char *b)
{
    static char keys[2][4096];
    int s, c;
    for (s = 0; s < 2; ++s) {
        const char *t = s == 0 ? a : b;
        char *out = keys[s];
        while (*t != '\0') {
            if (*t >= '0' && *t <= '9') {
                int n = 0, i;
                while (t[n] >= '0' && t[n] <= '9') ++n;
                for (i = n; i < 40; ++i) *out++ = '0';
                for (i = 0; i < n; ++i) *out++ = *t++;
            } else {
                *out++ = *t >= 'A' && *t <= 'Z' ? (char)(*t + 32) : *t;
                ++t;
            }
        }
        *out = '\0';
    }
    c = strcmp(keys[0], keys[1]);
    return fpt_sign(c != 0 ? c : strcmp(a, b));
}

static void test_file_path_natural_order(void)
{
    /* sorted */
    static const char *const list[] = {
        "", " ", "-1", "0", "00", "000", "0a", "01", "1", "1.9", "1.10", "2", "10", "18446744073709551616", "18446744073709551617", "184467440737095516160",
        "[", "_", "a", "A 1", "Track 1", "track 1", "track 02", "track 2", "track 002b", "track 2b", "Track 10", "track 10.flac", "track 10a", "trackx",
        "x1y2", "x1y10", "x01z", "z", "\xC3\xA4", "\xE5\xBC\xA0", "\xE6\x9D\x8E", "\xF0\x9F\x98\x80"};
    static const char alphabet[] = "0019aAzZ@[_ /:";
    uint64_t seed = 5u;
    uint32_t i, k;
    LnvStr big_a, big_b;
    char *text;
    for (i = 0; i < LNV_ARRAY_COUNT(list); ++i) {
        for (k = 0; k < LNV_ARRAY_COUNT(list); ++k) {
            const int want = i < k ? -1 : i > k;
            if (fpt_sign(lnv_str_cmp_natural(S(list[i]), S(list[k]))) != want || ref_cmp_natural(list[i], list[k]) != want) {
                lnv_test_failf(__FILE__, __LINE__, "'%s' and '%s': %d, reference %d, expected %d", list[i], list[k],
                               lnv_str_cmp_natural(S(list[i]), S(list[k])), ref_cmp_natural(list[i], list[k]), want);
            }
        }
    }
    LNV_CHECK_EQ_INT(lnv_str_cmp_natural(lnv_str_make(NULL, 0u), lnv_str_make(NULL, 0u)), 0);
    LNV_CHECK(lnv_str_cmp_natural(lnv_str_make(NULL, 0u), S("a")) < 0);
    LNV_CHECK_EQ_INT(lnv_str_cmp_natural(lnv_str_make("a12", 2u), lnv_str_make("a13", 2u)), 0);   /* nothing after the end is read */
    LNV_CHECK(lnv_str_cmp_natural(lnv_str_make("a\0b", 3u), lnv_str_make("a\0a", 3u)) > 0);
    /* random texts: the reference, and what every sorting function relies on */
    for (i = 0; i < 200000u; ++i) {
        char t[3][16];
        int ab, bc, ac, s;
        for (s = 0; s < 3; ++s) {
            uint32_t n = fpt_random(&seed, 8u), j;
            for (j = 0; j < n; ++j) t[s][j] = alphabet[fpt_random(&seed, (uint32_t)sizeof(alphabet) - 1u)];
            t[s][n] = '\0';
        }
        ab = fpt_sign(lnv_str_cmp_natural(S(t[0]), S(t[1])));
        bc = fpt_sign(lnv_str_cmp_natural(S(t[1]), S(t[2])));
        ac = fpt_sign(lnv_str_cmp_natural(S(t[0]), S(t[2])));
        if (ab != ref_cmp_natural(t[0], t[1]) || ab != -fpt_sign(lnv_str_cmp_natural(S(t[1]), S(t[0]))) || (ab <= 0 && bc <= 0 && ac > 0) ||
            (ab == 0) != (strcmp(t[0], t[1]) == 0)) {
            lnv_test_failf(__FILE__, __LINE__, "'%s' '%s' '%s': %d %d %d", t[0], t[1], t[2], ab, bc, ac);
            break;
        }
    }
    /* long numbers take one pass */
    text = (char *)malloc(2000001u);
    LNV_REQUIRE(text != NULL);
    memset(text, '0', 2000001u);
    text[1000000] = 'a';
    big_a = lnv_str_make(text, 1000000u);
    big_b = lnv_str_make(text + 1000001u, 1000000u);
    LNV_CHECK_EQ_INT(lnv_str_cmp_natural(big_b, big_b), 0);   /* zeros up to the end of the memory */
    text[2000000] = '1';
    LNV_CHECK(lnv_str_cmp_natural(big_a, big_b) < 0);
    LNV_CHECK_EQ_INT(lnv_str_cmp_natural(big_a, big_a), 0);
    free(text);
}

LNV_TEST_SUITE(file_path) = {
    {"file_path.parts", test_file_path_parts},
    {"file_path.append", test_file_path_append},
    {"file_path.normalize", test_file_path_normalize},
    {"file_path.relative", test_file_path_relative},
    {"file_path.to_native", test_file_path_to_native},
    {"file_path.every_short_path", test_file_path_every_short_path},
    {"file_path.random", test_file_path_random},
    {"file_path.this_system", test_file_path_this_system},
    {"file_path.memory", test_file_path_memory},
#if defined(_WIN32)
    {"file_path.as_windows_says", test_file_path_as_windows_says},
#endif
    {"file_path.natural_order", test_file_path_natural_order},
};
LNV_TEST_SUITE_COUNT(file_path);
