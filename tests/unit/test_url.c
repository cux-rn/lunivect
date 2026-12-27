/*
 * Lunivect Core - tests: URLs (RFC-0039 section 6).
 * SPDX-License-Identifier: MIT
 *
 * The reference takes a text apart with the regular expression of RFC 3986 appendix B, done by hand, and then compares every
 * part with the list of characters that may be in it. Its relative references are section 5.2 word by word, with two buffers.
 */
#include "../../src/core/transfer_internal.h"
#include "../../src/core/url_internal.h"
#include "lnv_test.h"
#include "url_rules.h"

#include "lunivect/core.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define S(text) lnv_str_from_cstr(text)
#define FOR_BOTH_RULES(r) for (r = &url_rules_windows; r != NULL; r = r == &url_rules_windows ? &url_rules_posix : NULL)

static uint32_t ut_random(uint64_t *state, uint32_t below)
{
    *state = *state * 6364136223846793005ull + 1442695040888963407ull;
    return (uint32_t)((*state >> 33) % below);
}

static bool ut_same(LnvStr a, const char *b) { return a.len == strlen(b) && (a.len == 0u || memcmp(a.ptr, b, a.len) == 0); }

/* A text of random pieces that is more often valid than random characters would be; not longer than `size` - 1. */
static void ut_make(uint64_t *state, const char *const *pieces, size_t count, unsigned max, char *out, size_t size)
{
    size_t n = 0u;
    unsigned k = ut_random(state, max + 1u);
    while (k-- > 0u) {
        const char *const piece = pieces[ut_random(state, (uint32_t)count)];
        const size_t len = strlen(piece);
        if (n + len >= size) break;
        memcpy(out + n, piece, len);
        n += len;
    }
    out[n] = '\0';
}

/* ==== The reference =================================================================== */

#define REF_BYTES 256

typedef struct RefUrl {
    bool ok, has_scheme, has_authority;
    LnvUrlFlags flags;
    long port;
    char scheme[REF_BYTES], authority[REF_BYTES], userinfo[REF_BYTES], host[REF_BYTES], path[REF_BYTES], query[REF_BYTES], fragment[REF_BYTES];
} RefUrl;

static void ref_cut(char *out, const char *from, size_t len)
{
    memcpy(out, from, len);
    out[len] = '\0';
}

#define REF_LETTERS "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz"
#define REF_DIGITS "0123456789"
#define REF_HOST REF_LETTERS REF_DIGITS "-._~" "!$&'()*+,;="
#define REF_PATH REF_HOST ":@/" "[]{}|^`"

/* Only these characters; `more`: also %XX and what is not ASCII. */
static bool ref_only(const char *text, const char *allowed, bool more)
{
    for (; *text != '\0'; ++text) {
        if (more && *text == '%' && text[1] != '\0' && text[2] != '\0' && strchr(REF_DIGITS "abcdefABCDEF", text[1]) != NULL && strchr(REF_DIGITS "abcdefABCDEF", text[2]) != NULL) continue;
        if (more && (unsigned char)*text >= 0x80u) continue;
        if (strchr(allowed, *text) == NULL) return false;
    }
    return true;
}

static void ref_split(const char *s, RefUrl *u)
{
    size_t n = strcspn(s, ":/?#");
    const bool utf8 = lnv_utf8_validate(s, strlen(s), NULL);
    char *at, *rest;
    memset(u, 0, sizeof(*u));
    if (n > 0u && s[n] == ':') {
        u->has_scheme = true;
        ref_cut(u->scheme, s, n);
        s += n + 1u;
    }
    if (strncmp(s, "//", 2u) == 0) {
        n = strcspn(s + 2, "/?#");
        u->has_authority = true;
        u->flags |= LNV_URL_HAS_AUTHORITY;
        ref_cut(u->authority, s + 2, n);
        s += 2u + n;
    }
    n = strcspn(s, "?#");
    ref_cut(u->path, s, n);
    s += n;
    if (*s == '?') {
        n = strcspn(++s, "#");
        ref_cut(u->query, s, n);
        u->flags |= LNV_URL_HAS_QUERY;
        s += n;
    }
    if (*s == '#') {
        ref_cut(u->fragment, s + 1, strlen(s + 1));
        u->flags |= LNV_URL_HAS_FRAGMENT;
    }
    rest = u->authority;
    at = strchr(rest, '@');
    if (at != NULL) {
        u->flags |= LNV_URL_HAS_USERINFO;
        ref_cut(u->userinfo, rest, (size_t)(at - rest));
        rest = at + 1;
    }
    u->ok = utf8 && ref_only(u->userinfo, REF_HOST ":", true) && ref_only(u->path, REF_PATH, true) && ref_only(u->query, REF_PATH "?", true) && ref_only(u->fragment, REF_PATH "?", true);
    if (u->has_scheme && (strchr(REF_LETTERS, u->scheme[0]) == NULL || !ref_only(u->scheme, REF_LETTERS REF_DIGITS "+-.", false))) u->ok = false;
    /* "a:" that is no scheme, because the regular expression wants a character in front of the ':'. */
    if (!u->has_scheme && !u->has_authority && memchr(u->path, ':', strcspn(u->path, "/")) != NULL) u->ok = false;
    if (*rest == '[') {
        n = strcspn(rest, "]");
        if (rest[n] == '\0' || n < 2u) {
            u->ok = false;
            return;
        }
        ref_cut(u->host, rest + 1, n - 1u);
        u->flags |= LNV_URL_HOST_IPV6;
        if (!ref_only(u->host, REF_HOST ":", false)) u->ok = false;
        rest += n + 1u;
        if (*rest != '\0' && *rest != ':') u->ok = false;
    } else {
        n = strcspn(rest, ":");
        ref_cut(u->host, rest, n);
        if (!ref_only(u->host, REF_HOST, true)) u->ok = false;
        rest += n;
    }
    for (n = 0u; u->host[n] != '\0'; ++n) if ((unsigned char)u->host[n] >= 0x80u || u->host[n] == '%') u->flags |= LNV_URL_HOST_UNICODE;
    if (*rest == ':' && rest[1] != '\0') {
        char *end;
        u->port = strtol(rest + 1, &end, 10);
        if (!ref_only(rest + 1, REF_DIGITS, false) || u->port > 65535) u->ok = false;
        u->flags |= LNV_URL_HAS_PORT;
    }
}

/* RFC 3986 section 5.2.4. */
static void ref_remove_dots(char *in, char *out)
{
    size_t n;
    out[0] = '\0';
    while (*in != '\0') {
        if (strncmp(in, "../", 3u) == 0) in += 3;                                                     /* A */
        else if (strncmp(in, "./", 2u) == 0) in += 2;
        else if (strncmp(in, "/./", 3u) == 0) in += 2;                                                /* B */
        else if (strcmp(in, "/.") == 0) *++in = '/';
        else if (strncmp(in, "/../", 4u) == 0 || strcmp(in, "/..") == 0) {                            /* C */
            char *const slash = strrchr(out, '/');
            in += in[3] == '/' ? 3 : 2;
            if (*in == '.') *in = '/';
            *(slash != NULL ? slash : out) = '\0';
        } else if (strcmp(in, ".") == 0 || strcmp(in, "..") == 0) in += strlen(in);                   /* D */
        else {                                                                                        /* E */
            n = 1u + strcspn(in + 1, "/");
            strncat(out, in, n);
            in += n;
        }
    }
}

/* Section 5.2.2, 5.2.3 and 5.3. */
static void ref_resolve(const char *base, const char *reference, char *out, size_t size)
{
    static RefUrl b, r;
    char merged[2 * REF_BYTES], path[2 * REF_BYTES];
    const char *query;
    const RefUrl *authority = &b;
    bool has_query;
    ref_split(base, &b);
    ref_split(reference, &r);
    query = r.query;
    has_query = (r.flags & LNV_URL_HAS_QUERY) != 0u;
    if (r.has_scheme || r.has_authority) {
        authority = &r;
        ref_remove_dots(r.path, path);
    } else if (r.path[0] == '\0') {
        (void)snprintf(path, sizeof(path), "%s", b.path);
        if (!has_query) {
            query = b.query;
            has_query = (b.flags & LNV_URL_HAS_QUERY) != 0u;
        }
    } else if (r.path[0] == '/') {
        ref_remove_dots(r.path, path);
    } else {
        const char *const slash = strrchr(b.path, '/');
        if (b.has_authority && b.path[0] == '\0') (void)snprintf(merged, sizeof(merged), "/%s", r.path);
        else (void)snprintf(merged, sizeof(merged), "%.*s%s", slash != NULL ? (int)(slash - b.path) + 1 : 0, b.path, r.path);
        ref_remove_dots(merged, path);
    }
    (void)snprintf(out, size, "%s:%s%s%s%s%s%s%s%s", r.has_scheme ? r.scheme : b.scheme, authority->has_authority ? "//" : "", authority->authority,
                   !authority->has_authority && strncmp(path, "//", 2u) == 0 ? "/." : "", path, has_query ? "?" : "", query,
                   (r.flags & LNV_URL_HAS_FRAGMENT) != 0u ? "#" : "", r.fragment);
}

/* ==== Splitting ======================================================================= */

static bool ut_is_zero(const LnvUrl *u)
{
    return u->flags == 0u && u->port == 0u && u->scheme.ptr == NULL && u->userinfo.ptr == NULL && u->host.ptr == NULL && u->path.ptr == NULL && u->query.ptr == NULL &&
           u->fragment.ptr == NULL && u->scheme.len + u->userinfo.len + u->host.len + u->path.len + u->query.len + u->fragment.len == 0u;
}

/* The parts are in the text, one behind the other, with the right characters between. */
static bool ut_covers(LnvStr text, const LnvUrl *u)
{
    const LnvStr parts[6] = {u->scheme, u->userinfo, u->host, u->path, u->query, u->fragment};
    char again[2 * REF_BYTES + 32];
    size_t i, at = 0u;
    for (i = 0u; i < 6u; ++i) {
        if (parts[i].ptr < text.ptr + at || parts[i].ptr + parts[i].len > text.ptr + text.len) return false;
        at = (size_t)(parts[i].ptr - text.ptr) + parts[i].len;
    }
    if (text.len >= 2u * REF_BYTES) return true;
    {
        const size_t host_end = (size_t)(u->host.ptr - text.ptr) + u->host.len + ((u->flags & LNV_URL_HOST_IPV6) != 0u ? 1u : 0u);
        const int n = snprintf(again, sizeof(again), "%.*s%s%s%.*s%s%s%.*s%s%.*s%.*s%s%.*s%s%.*s", (int)u->scheme.len, u->scheme.ptr, u->scheme.len > 0u ? ":" : "",
                               (u->flags & LNV_URL_HAS_AUTHORITY) != 0u ? "//" : "", (int)u->userinfo.len, u->userinfo.ptr, (u->flags & LNV_URL_HAS_USERINFO) != 0u ? "@" : "",
                               (u->flags & LNV_URL_HOST_IPV6) != 0u ? "[" : "", (int)u->host.len, u->host.ptr, (u->flags & LNV_URL_HOST_IPV6) != 0u ? "]" : "",
                               (int)((size_t)(u->path.ptr - text.ptr) - host_end), text.ptr + host_end,       /* the port as it is */
                               (int)u->path.len, u->path.ptr, (u->flags & LNV_URL_HAS_QUERY) != 0u ? "?" : "", (int)u->query.len, u->query.ptr,
                               (u->flags & LNV_URL_HAS_FRAGMENT) != 0u ? "#" : "", (int)u->fragment.len, u->fragment.ptr);
        return n >= 0 && (size_t)n == text.len && memcmp(again, text.ptr, text.len) == 0;
    }
}

static void ut_compare_parse(int line, const char *text)
{
    static RefUrl want;
    LnvUrl u;
    LnvResult r;
    memset(&u, 0xA5, sizeof(u));
    ref_split(text, &want);
    r = lnv_url_parse(S(text), &u);
    if (r != (want.ok ? LNV_OK : LNV_ERR_PARSE)) {
        lnv_test_failf(__FILE__, line, "\"%s\": %s, should be %s", text, lnv_result_name(r), want.ok ? "fine" : "refused");
    } else if (r != LNV_OK ? !ut_is_zero(&u)
                           : u.flags != want.flags || u.port != (uint16_t)want.port || !ut_same(u.scheme, want.scheme) || !ut_same(u.userinfo, want.userinfo) ||
                                 !ut_same(u.host, want.host) || !ut_same(u.path, want.path) || !ut_same(u.query, want.query) || !ut_same(u.fragment, want.fragment)) {
        lnv_test_failf(__FILE__, line, "\"%s\": other parts than the reference (flags %x, %x)", text, (unsigned)u.flags, (unsigned)want.flags);
    } else if (r == LNV_OK && !ut_covers(S(text), &u)) {
        lnv_test_failf(__FILE__, line, "\"%s\": the parts do not make up the text", text);
    }
}

static const char *const ut_pieces[] = {"a", "b", "C", "1", "80", "65535", "65536", "0", ":", ":", "/", "/", "//", "?", "#", "@", "[", "]", "[::1]", ".", "..", "/.", "/..", "%41", "%c3", "%",
                                        "%4", "%zz", "\\", " ", "\t", "\"", "<", ">", "|", "{", "}", "^", "`", "\xC3\xA4", "\xC3", "\xFF", "+", "-", "~", "=", "&", "http:", "file:", "a.b", "\x7F", "!", "*"};

static void test_parse(void)
{
    static const struct { const char *text; LnvUrlFlags flags; const char *scheme, *userinfo, *host; int port; const char *path, *query, *fragment; } good[] = {
        {"", 0u, "", "", "", 0, "", "", ""},
        {"http://www.ietf.org/rfc/rfc2396.txt", 1u, "http", "", "www.ietf.org", 0, "/rfc/rfc2396.txt", "", ""},
        {"ftp://ftp.is.co.za/rfc/rfc1808.txt", 1u, "ftp", "", "ftp.is.co.za", 0, "/rfc/rfc1808.txt", "", ""},
        {"ldap://[2001:db8::7]/c=GB?objectClass?one", 0x29u, "ldap", "", "2001:db8::7", 0, "/c=GB", "objectClass?one", ""},
        {"mailto:John.Doe@example.com", 0u, "mailto", "", "", 0, "John.Doe@example.com", "", ""},
        {"tel:+1-816-555-1212", 0u, "tel", "", "", 0, "+1-816-555-1212", "", ""},
        {"telnet://192.0.2.16:80/", 5u, "telnet", "", "192.0.2.16", 80, "/", "", ""},
        {"urn:oasis:names:specification:docbook:dtd:xml:4.1.2", 0u, "urn", "", "", 0, "oasis:names:specification:docbook:dtd:xml:4.1.2", "", ""},
        {"foo://user:pw@example.com:8042/over/there?name=ferret#nose", 0x1Fu, "foo", "user:pw", "example.com", 8042, "/over/there", "name=ferret", "nose"},
        {"file:///a", 1u, "file", "", "", 0, "/a", "", ""},
        {"a:", 0u, "a", "", "", 0, "", "", ""},
        {"a://", 1u, "a", "", "", 0, "", "", ""},
        {"//h", 1u, "", "", "h", 0, "", "", ""},
        {"//h:", 1u, "", "", "h", 0, "", "", ""},
        {"//h:0", 5u, "", "", "h", 0, "", "", ""},
        {"//h:00000000000000000000000000000080/", 5u, "", "", "h", 80, "/", "", ""},
        {"//h:65535", 5u, "", "", "h", 65535, "", "", ""},
        {"//@h", 3u, "", "", "h", 0, "", "", ""},
        {"//u@", 3u, "", "u", "", 0, "", "", ""},
        {"//:1", 5u, "", "", "", 1, "", "", ""},
        {"//[::1]:80", 0x25u, "", "", "::1", 80, "", "", ""},
        {"//[v1.a:b]", 0x21u, "", "", "v1.a:b", 0, "", "", ""},
        {"?", 8u, "", "", "", 0, "", "", ""},
        {"#", 0x10u, "", "", "", 0, "", "", ""},
        {"?#", 0x18u, "", "", "", 0, "", "", ""},
        {"#?", 0x10u, "", "", "", 0, "", "", "?"},
        {"a/b:c", 0u, "", "", "", 0, "a/b:c", "", ""},
        {"./b:c", 0u, "", "", "", 0, "./b:c", "", ""},
        {"/:", 0u, "", "", "", 0, "/:", "", ""},
        {"?:", 8u, "", "", "", 0, "", ":", ""},
        {"C:/music", 0u, "C", "", "", 0, "/music", "", ""},
        {"a+b-c.1:x", 0u, "a+b-c.1", "", "", 0, "x", "", ""},
        {"https://x/?id[]=1&a={b}|^`", 9u, "https", "", "x", 0, "/", "id[]=1&a={b}|^`", ""},
        {"https://x/a[1]{2}|3^4`5#[{|^`}]", 0x11u, "https", "", "x", 0, "/a[1]{2}|3^4`5", "", "[{|^`}]"},
        {"https://m\xC3\xBCnchen.de/\xE5\x9B\xBE?\xE5\x9B\xBE#\xE5\x9B\xBE", 0x59u, "https", "", "m\xC3\xBCnchen.de", 0, "/\xE5\x9B\xBE", "\xE5\x9B\xBE", "\xE5\x9B\xBE"},
        {"https://%65vil.com/", 0x41u, "https", "", "%65vil.com", 0, "/", "", ""},
        {"https://%D0%B0pple.com/", 0x41u, "https", "", "%D0%B0pple.com", 0, "/", "", ""},
        {"https://\xC3\xBC@x/", 3u, "https", "\xC3\xBC", "x", 0, "/", "", ""}};
    static const char *const bad[] = {":", ":a", "1a:b", "a_b:c", "\xC3\xA4:b", "%41:b", "+a:b", "a b", " ", "a\tb", "a\nb", "\x01", "\x7F", "a\\b", "http://good.com\\@evil.com", "//a\\b", "a\"b", "<a>",
                                      "a>b", "%", "%4", "%4g", "%g4", "a%", "//a@b@c", "//[", "//[]", "//[::1", "//::1]", "//[::1]a", "//[::1]:a", "//[::1%25eth0]", "//[\xC3\xA4]", "//a[b]", "//a]", "//a:b:1",
                                      "//h:65536", "//h:99999999999999999999", "//h:-1", "//h:+1", "//h:1a", "//h: 1", "//h|", "//{h}", "//h^", "//h`", "//u[@h", "//u|@h", "//u{@h", "\xFF", "a?\xC3", "a#\xED\xA0\x80",
                                      "http://[::1]:80:81/", "//h%", "//%zz", "//a b/", "a?b c", "a#b c", "a?\\", "a#\\", "a?\"", "a#<", "[a]:b", "a|b:c"};
    static char text[REF_BYTES];
    uint64_t state = 1u;
    LnvUrl u;
    size_t i;
    for (i = 0u; i < LNV_ARRAY_COUNT(good); ++i) {
        const LnvResult r = lnv_url_parse(S(good[i].text), &u);
        if (r != LNV_OK || u.flags != good[i].flags || !ut_same(u.scheme, good[i].scheme) || !ut_same(u.userinfo, good[i].userinfo) || !ut_same(u.host, good[i].host) || (int)u.port != good[i].port ||
            !ut_same(u.path, good[i].path) || !ut_same(u.query, good[i].query) || !ut_same(u.fragment, good[i].fragment)) {
            lnv_test_failf(__FILE__, __LINE__, "\"%s\": %s, flags %x", good[i].text, lnv_result_name(r), (unsigned)u.flags);
        }
        ut_compare_parse(__LINE__, good[i].text);
    }
    for (i = 0u; i < LNV_ARRAY_COUNT(bad); ++i) {
        if (lnv_url_parse(S(bad[i]), &u) != LNV_ERR_PARSE) lnv_test_failf(__FILE__, __LINE__, "\"%s\" is accepted", bad[i]);
        LNV_CHECK(ut_is_zero(&u));
        ut_compare_parse(__LINE__, bad[i]);
    }
    /* Each character at each place. */
    for (i = 0u; i < 256u * 9u; ++i) {
        static const char *const places[] = {"%c", "a%cb:c", "%cb:c", "//%c@h", "//%ch", "//[%c]", "//h:%c", "/?%c", "/#%c"};
        const int c = (int)(i % 256u);
        const char *const place = places[i / 256u];
        const char *const mark = strchr(place, '%');
        const int n = snprintf(text, sizeof(text), "%.*s%c%s", (int)(mark - place), place, c, mark + 2);
        LNV_REQUIRE(n > 0 && (size_t)n < sizeof(text));
        if (c != 0) ut_compare_parse(__LINE__, text);
        else LNV_CHECK_EQ_INT(lnv_url_parse(lnv_str_make(text, (size_t)n), &u), LNV_ERR_PARSE);
    }
    for (i = 0u; i < 200000u; ++i) {
        ut_make(&state, ut_pieces, i % 2u == 0u ? LNV_ARRAY_COUNT(ut_pieces) : 24u, 9u, text, sizeof(text));
        ut_compare_parse(__LINE__, text);
    }
    LNV_CHECK_EQ_INT(lnv_url_parse(S("a"), NULL), LNV_ERR_INVALID_ARGUMENT);
    memset(&u, 0xA5, sizeof(u));
    LNV_CHECK_EQ_INT(lnv_url_parse(lnv_str_make(NULL, 1u), &u), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK(ut_is_zero(&u));
    LNV_CHECK_OK(lnv_url_parse(lnv_str_make(NULL, 0u), &u));
    LNV_CHECK(u.flags == 0u && u.path.len == 0u && u.path.ptr != NULL && u.host.ptr != NULL);
    /* Only the view: nothing behind it is read. */
    LNV_CHECK(lnv_url_parse(lnv_str_make("http://h/%41", 11u), &u) == LNV_ERR_PARSE && lnv_url_parse(lnv_str_make("http://h/%41", 9u), &u) == LNV_OK);
}

static void test_scheme(void)
{
    LnvUrl u;
    LNV_CHECK_OK(lnv_url_parse(S("HttpS://x"), &u));
    LNV_CHECK(lnv_url_scheme_is(&u, "https") && lnv_url_scheme_is(&u, "HTTPS") && !lnv_url_scheme_is(&u, "http") && !lnv_url_scheme_is(&u, "httpsx") && !lnv_url_scheme_is(&u, "") && !lnv_url_scheme_is(&u, "httpz"));
    LNV_CHECK(!lnv_url_scheme_is(&u, NULL) && !lnv_url_scheme_is(NULL, "https"));
    LNV_CHECK_OK(lnv_url_parse(S("a+1:x"), &u));
    LNV_CHECK(lnv_url_scheme_is(&u, "A+1") && !lnv_url_scheme_is(&u, "a\x0B" "1") && !lnv_url_scheme_is(&u, "a+\x11"));    /* that differ in the bit of A and a */
    LNV_CHECK_OK(lnv_url_parse(S("x"), &u));
    LNV_CHECK(!lnv_url_scheme_is(&u, "x") && lnv_url_scheme_is(&u, ""));
}

/* ==== Relative references ============================================================= */

static void ut_resolve_at(int line, const char *base, const char *reference, const char *want)
{
    LnvStrBuf out;
    char other[8 * REF_BYTES];
    LnvResult r;
    lnv_strbuf_init(&out, NULL);
    LNV_CHECK_OK(lnv_strbuf_append_cstr(&out, "what was there"));
    r = lnv_url_resolve(S(base), S(reference), &out);
    if (r != LNV_OK || strcmp(lnv_strbuf_cstr(&out), want) != 0) {
        lnv_test_failf(__FILE__, line, "\"%s\" on \"%s\": %s, \"%s\", should be \"%s\"", reference, base, lnv_result_name(r), lnv_strbuf_cstr(&out), want);
    }
    ref_resolve(base, reference, other, sizeof(other));
    if (strcmp(other, want) != 0) lnv_test_failf(__FILE__, line, "the reference says \"%s\"", other);
    lnv_strbuf_destroy(&out);
}
#define UT_RESOLVE(base, reference, want) ut_resolve_at(__LINE__, base, reference, want)

static void test_resolve(void)
{
    /* RFC 3986 section 5.4, all of them. */
    static const char *const examples[][2] = {
        {"g:h", "g:h"}, {"g", "http://a/b/c/g"}, {"./g", "http://a/b/c/g"}, {"g/", "http://a/b/c/g/"}, {"/g", "http://a/g"}, {"//g", "http://g"},
        {"?y", "http://a/b/c/d;p?y"}, {"g?y", "http://a/b/c/g?y"}, {"#s", "http://a/b/c/d;p?q#s"}, {"g#s", "http://a/b/c/g#s"}, {"g?y#s", "http://a/b/c/g?y#s"},
        {";x", "http://a/b/c/;x"}, {"g;x", "http://a/b/c/g;x"}, {"g;x?y#s", "http://a/b/c/g;x?y#s"}, {"", "http://a/b/c/d;p?q"}, {".", "http://a/b/c/"}, {"./", "http://a/b/c/"},
        {"..", "http://a/b/"}, {"../", "http://a/b/"}, {"../g", "http://a/b/g"}, {"../..", "http://a/"}, {"../../", "http://a/"}, {"../../g", "http://a/g"},
        {"../../../g", "http://a/g"}, {"../../../../g", "http://a/g"}, {"/./g", "http://a/g"}, {"/../g", "http://a/g"}, {"g.", "http://a/b/c/g."}, {".g", "http://a/b/c/.g"},
        {"g..", "http://a/b/c/g.."}, {"..g", "http://a/b/c/..g"}, {"./../g", "http://a/b/g"}, {"./g/.", "http://a/b/c/g/"}, {"g/./h", "http://a/b/c/g/h"}, {"g/../h", "http://a/b/c/h"},
        {"g;x=1/./y", "http://a/b/c/g;x=1/y"}, {"g;x=1/../y", "http://a/b/c/y"}, {"g?y/./x", "http://a/b/c/g?y/./x"}, {"g?y/../x", "http://a/b/c/g?y/../x"},
        {"g#s/./x", "http://a/b/c/g#s/./x"}, {"g#s/../x", "http://a/b/c/g#s/../x"}, {"http:g", "http:g"}};
    static const char *const pieces[] = {"a", "b:", "x", "/", "/", "/", ".", "..", "./", "../", "/..", "/.", "//", "?", "#", "%2E", ":", "[]"};
    static const char *const bases[] = {"a:", "a:/", "a:b", "a:b/c", "a:/b/c", "a://", "a://h", "a://h/", "a://h/b/c", "a://u@h:1/b/../c?q#f", "a:/.//c", "a:../b", "a:?q", "a://[::1]:/x"};
    char reference[REF_BYTES], base[REF_BYTES], want[8 * REF_BYTES];
    LnvStrBuf out, again;
    uint64_t state = 2u;
    size_t i;
    for (i = 0u; i < LNV_ARRAY_COUNT(examples); ++i) UT_RESOLVE("http://a/b/c/d;p?q", examples[i][0], examples[i][1]);
    UT_RESOLVE("http://a/b/c?x", "../g", "http://a/g");
    UT_RESOLVE("http://a", "g", "http://a/g");
    UT_RESOLVE("http://a", "", "http://a");
    UT_RESOLVE("http://a?q", "g", "http://a/g");
    /* Longer than both, and than what a buffer has at least. */
    UT_RESOLVE("http://a-computer-with-quite-a-long-name.somewhere.example.org", "g", "http://a-computer-with-quite-a-long-name.somewhere.example.org/g");
    UT_RESOLVE("http://a?", "", "http://a?");
    UT_RESOLVE("http://a/b?q#f", "", "http://a/b?q");
    UT_RESOLVE("http://a/b?q", "?", "http://a/b?");
    UT_RESOLVE("http://a/b", "#", "http://a/b#");
    UT_RESOLVE("http://u:p@a:80/b", "c", "http://u:p@a:80/c");
    UT_RESOLVE("http://a:/b", "c", "http://a:/c");
    UT_RESOLVE("http://[::1]/b", "c", "http://[::1]/c");
    UT_RESOLVE("mailto:x", "y", "mailto:y");
    UT_RESOLVE("a:b/c", "../../x", "a:/x");
    UT_RESOLVE("http://a/b/", "%2E%2E/c", "http://a/b/%2E%2E/c");
    UT_RESOLVE("file:///C:/dir/", "a.txt", "file:///C:/dir/a.txt");
    UT_RESOLVE("http://a/b", "http://c/d/../e/.", "http://c/e/");
    /* The path must not become a host. */
    UT_RESOLVE("a:/b", "..//c", "a:/.//c");
    UT_RESOLVE("a:/b", "/.//c", "a:/.//c");
    UT_RESOLVE("a:b", ".//c", "a:/c");
    UT_RESOLVE("a:/.//c", "", "a:/.//c");
    UT_RESOLVE("a:/.//c", "d", "a:/.//d");
    UT_RESOLVE("a://h/b", "..//c", "a://h//c");
    UT_RESOLVE("b:x", "a:/..//c", "a:/.//c");
    lnv_strbuf_init(&out, NULL);
    lnv_strbuf_init(&again, NULL);
    for (i = 0u; i < 200000u; ++i) {
        LnvUrl u, b, t;
        const LnvUrl *side;
        ut_make(&state, pieces, LNV_ARRAY_COUNT(pieces), 8u, reference, sizeof(reference));
        if (i % 3u == 0u) (void)snprintf(base, sizeof(base), "%s", bases[ut_random(&state, (uint32_t)LNV_ARRAY_COUNT(bases))]);
        else {
            base[0] = 's';
            base[1] = ':';
            ut_make(&state, pieces, LNV_ARRAY_COUNT(pieces), 8u, base + 2, sizeof(base) - 2u);
        }
        if (lnv_url_parse(S(base), &b) != LNV_OK || lnv_url_parse(S(reference), &u) != LNV_OK) {
            LNV_CHECK(lnv_url_resolve(S(base), S(reference), &out) == LNV_ERR_PARSE && out.len == 0u && lnv_strbuf_cstr(&out)[0] == '\0');
            continue;
        }
        ref_resolve(base, reference, want, sizeof(want));
        LNV_CHECK_OK(lnv_url_resolve(S(base), S(reference), &out));
        if (strcmp(lnv_strbuf_cstr(&out), want) != 0) lnv_test_failf(__FILE__, __LINE__, "\"%s\" on \"%s\": \"%s\", should be \"%s\"", reference, base, lnv_strbuf_cstr(&out), want);
        /* What comes out can be taken apart, and has the host of one of the two or none. */
        side = u.scheme.len > 0u || (u.flags & LNV_URL_HAS_AUTHORITY) != 0u ? &u : &b;
        if (lnv_url_parse(lnv_strbuf_view(&out), &t) != LNV_OK || ((t.flags ^ side->flags) & (LNV_URL_HAS_AUTHORITY | LNV_URL_HAS_USERINFO | LNV_URL_HAS_PORT | LNV_URL_HOST_IPV6 | LNV_URL_HOST_UNICODE)) != 0u ||
            t.port != side->port || !lnv_str_eq(t.host, side->host) || !lnv_str_eq(t.userinfo, side->userinfo)) {
            lnv_test_failf(__FILE__, __LINE__, "\"%s\" on \"%s\": \"%s\" has another host", reference, base, lnv_strbuf_cstr(&out));
        }
        /* "" is the same address, without the fragment. */
        LNV_CHECK_OK(lnv_url_resolve(lnv_strbuf_view(&out), S(""), &again));
        if (strncmp(lnv_strbuf_cstr(&again), lnv_strbuf_cstr(&out), again.len) != 0 || strcspn(lnv_strbuf_cstr(&out), "#") != again.len) {
            lnv_test_failf(__FILE__, __LINE__, "\"\" on \"%s\": \"%s\"", lnv_strbuf_cstr(&out), lnv_strbuf_cstr(&again));
        }
    }
    /* No scheme, or it is the text of the result itself. */
    for (i = 0u; i < 4u; ++i) {
        static const char *const relative[] = {"", "//h/a", "/a", "a"};
        LNV_CHECK_OK(lnv_url_resolve(S("a:b"), S("c"), &out));
        LNV_CHECK(lnv_url_resolve(S(relative[i]), S("b"), &out) == LNV_ERR_INVALID_ARGUMENT && out.len == 0u);
    }
    LNV_CHECK(lnv_url_resolve(S("a:b c"), S("b"), &out) == LNV_ERR_PARSE && lnv_url_resolve(S("a:b"), S("b c"), &out) == LNV_ERR_PARSE && out.len == 0u);
    LNV_CHECK_OK(lnv_url_resolve(S("http://a/b"), S("c"), &out));
    LNV_CHECK_EQ_INT(lnv_url_resolve(lnv_strbuf_view(&out), S("d"), &out), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_OK(lnv_url_resolve(S("http://a/b"), S("c"), &out));
    LNV_CHECK_EQ_INT(lnv_url_resolve(S("a:"), lnv_str_make(out.data + 9, 2u), &out), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK(lnv_url_resolve(S("a:"), S(""), NULL) == LNV_ERR_INVALID_ARGUMENT && lnv_url_resolve(lnv_str_make(NULL, 1u), S(""), &out) == LNV_ERR_INVALID_ARGUMENT);
    lnv_strbuf_destroy(&out);
    lnv_strbuf_destroy(&again);
}

/* ==== Encoding ======================================================================== */

static void test_encode(void)
{
    LnvStrBuf out, back;
    char all[256], want[4];
    size_t i;
    int slash;
    lnv_strbuf_init(&out, NULL);
    lnv_strbuf_init(&back, NULL);
    for (i = 0u; i < sizeof(all); ++i) all[i] = (char)i;
    for (slash = 0; slash < 2; ++slash) {
        size_t at = 3u;
        lnv_strbuf_clear(&out);
        LNV_CHECK_OK(lnv_strbuf_append_cstr(&out, "a b"));
        LNV_CHECK_OK(lnv_url_append_encoded(&out, lnv_str_make(all, sizeof(all)), slash != 0 ? LNV_URL_KEEP_SLASH : 0u));
        LNV_CHECK(strncmp(out.data, "a b", 3u) == 0);
        for (i = 0u; i < sizeof(all); ++i) {
            const bool plain = i != 0u && strchr(REF_LETTERS REF_DIGITS "-._~", (int)i) != NULL;
            if (plain || (i == '/' && slash != 0)) (void)snprintf(want, sizeof(want), "%c", (int)i);
            else (void)snprintf(want, sizeof(want), "%%%02X", (unsigned)i);
            if (strncmp(lnv_strbuf_cstr(&out) + at, want, strlen(want)) != 0) lnv_test_failf(__FILE__, __LINE__, "%u is not \"%s\"", (unsigned)i, want);
            at += strlen(want);
        }
        LNV_CHECK_EQ_U64(at, out.len);
        LNV_CHECK(out.data[out.len] == '\0');
    }
    LNV_CHECK_EQ_INT(lnv_url_append_encoded(&out, S("a"), LNV_URL_PLUS_IS_SPACE), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_url_append_encoded(&out, S("a"), LNV_URL_BACKSLASH_IS_SLASH_), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_url_append_encoded(&out, lnv_str_make(NULL, 1u), 0u), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_url_append_encoded(&out, lnv_str_make(out.data + 1, 2u), 0u), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_url_append_encoded(NULL, S("a"), 0u), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_url_append_encoded(&out, lnv_str_make("a", SIZE_MAX / 3u + 1u), 0u), LNV_ERR_OVERFLOW);
    LNV_CHECK_EQ_INT(lnv_url_append_encoded(&back, lnv_str_make(NULL, 0u), 0u), LNV_OK);
    LNV_CHECK(back.len == 0u && strncmp(out.data, "a b%00", 6u) == 0);

    /* Back again. */
    LNV_CHECK(lnv_url_decode(S("%41+b%2B%2f%E5%9b%BE"), 0u, &back) == LNV_OK && strcmp(back.data, "A+b+/\xE5\x9B\xBE") == 0);
    LNV_CHECK(lnv_url_decode(S("%41+b%2B"), LNV_URL_PLUS_IS_SPACE, &back) == LNV_OK && strcmp(back.data, "A b+") == 0 && back.len == 4u);
    LNV_CHECK(lnv_url_decode(S("a \\\"\xC3\xA4"), 0u, &back) == LNV_OK && strcmp(back.data, "a \\\"\xC3\xA4") == 0);
    LNV_CHECK(lnv_url_decode(S("%C3\xA4"), 0u, &back) == LNV_OK && strcmp(back.data, "\xC3\xA4") == 0);
    LNV_CHECK(lnv_url_decode(S("%2541"), 0u, &back) == LNV_OK && strcmp(back.data, "%41") == 0);      /* only once */
    LNV_CHECK(lnv_url_decode(lnv_str_make(NULL, 0u), 0u, &back) == LNV_OK && back.len == 0u && back.data[0] == '\0');
    for (i = 0u; i < 8u; ++i) {
        static const char *const wrong[] = {"%", "a%4", "%4", "%g1", "%1g", "%%41", "% 1", "%-1"};
        LNV_CHECK_OK(lnv_url_decode(S("abc"), 0u, &back));
        LNV_CHECK(lnv_url_decode(S(wrong[i]), 0u, &back) == LNV_ERR_PARSE && back.len == 0u && back.data[0] == '\0');
    }
    for (i = 0u; i < 5u; ++i) {
        static const char *const wrong[] = {"%00", "a%00b", "%FF", "%C3", "\xC3"};
        LNV_CHECK_OK(lnv_url_decode(S("abc"), 0u, &back));
        LNV_CHECK(lnv_url_decode(S(wrong[i]), 0u, &back) == LNV_ERR_INVALID_DATA && back.len == 0u && back.data[0] == '\0');
    }
    LNV_CHECK_EQ_INT(lnv_url_decode(lnv_str_make("a\0b", 3u), 0u, &back), LNV_ERR_INVALID_DATA);
    LNV_CHECK_EQ_INT(lnv_url_decode(lnv_str_make("%41", 2u), 0u, &back), LNV_ERR_PARSE);
    LNV_CHECK_EQ_INT(lnv_url_decode(S("a"), LNV_URL_KEEP_SLASH, &back), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK(lnv_url_decode(S("a"), 0u, NULL) == LNV_ERR_INVALID_ARGUMENT && lnv_url_decode(lnv_str_make(NULL, 1u), 0u, &back) == LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_OK(lnv_url_decode(S("abc"), 0u, &back));
    LNV_CHECK(lnv_url_decode(lnv_strbuf_view(&back), 0u, &back) == LNV_ERR_INVALID_ARGUMENT && back.len == 0u);
    {
        static const char *const pieces[] = {"a", " ", "%", "%41", "/", "\\", "\xE5\x9B\xBE", "+", "&", "=", "\x01", "\x7F", "?", "#"};
        uint64_t state = 3u;
        char text[REF_BYTES];
        LnvUrl u;
        for (i = 0u; i < 20000u; ++i) {
            ut_make(&state, pieces, LNV_ARRAY_COUNT(pieces), 12u, text, sizeof(text));
            lnv_strbuf_clear(&out);
            LNV_CHECK_OK(lnv_strbuf_append_cstr(&out, "//u@h/?"));
            LNV_CHECK_OK(lnv_url_append_encoded(&out, S(text), 0u));
            LNV_CHECK_OK(lnv_url_parse(lnv_strbuf_view(&out), &u));
            LNV_CHECK_OK(lnv_url_decode(u.query, i % 2u == 0u ? 0u : LNV_URL_PLUS_IS_SPACE, &back));
            if (strcmp(lnv_strbuf_cstr(&back), text) != 0) lnv_test_failf(__FILE__, __LINE__, "\"%s\" comes back as \"%s\"", text, lnv_strbuf_cstr(&back));
        }
    }
    lnv_strbuf_destroy(&out);
    lnv_strbuf_destroy(&back);
}

static void test_params(void)
{
    static const struct { const char *query, *want; } cases[] = {{"", ""}, {"a=1&b=2", "a:1,b:2,"}, {"a&b", "a:,b:,"}, {"&&a&&", "a:,"}, {"&", ""}, {"a=b=c", "a:b=c,"}, {"=b", ":b,"}, {"=", ":,"},
                                                                 {"a=&b", "a:,b:,"}, {"q=%26+x&r", "q:%26+x,r:,"}, {"a;b=1", "a;b:1,"}, {"a[]=1&a[]=2", "a[]:1,a[]:2,"}};
    LnvStr rest, name, value;
    size_t i;
    for (i = 0u; i < LNV_ARRAY_COUNT(cases); ++i) {
        char got[64] = "";
        size_t at = 0u;
        rest = S(cases[i].query);
        while (lnv_url_next_param(&rest, &name, &value)) {
            const int n = snprintf(got + at, sizeof(got) - at, "%.*s:%.*s,", (int)name.len, name.ptr, (int)value.len, value.ptr);
            LNV_REQUIRE(n > 0 && (size_t)n < sizeof(got) - at);
            at += (size_t)n;
            LNV_CHECK(name.ptr >= cases[i].query && value.ptr + value.len <= cases[i].query + strlen(cases[i].query) && value.ptr >= name.ptr + name.len);
        }
        if (strcmp(got, cases[i].want) != 0) lnv_test_failf(__FILE__, __LINE__, "\"%s\": \"%s\"", cases[i].query, got);
        LNV_CHECK(rest.len == 0u && name.len == 0u && value.len == 0u && !lnv_url_next_param(&rest, &name, &value));
    }
    rest = lnv_str_make(NULL, 0u);
    LNV_CHECK(!lnv_url_next_param(&rest, &name, &value));
    rest = lnv_str_make("a=1&b", 3u);
    LNV_CHECK(lnv_url_next_param(&rest, &name, &value) && ut_same(value, "1") && !lnv_url_next_param(&rest, &name, &value));
    LNV_CHECK(!lnv_url_next_param(NULL, &name, &value) && !lnv_url_next_param(&rest, NULL, &value) && !lnv_url_next_param(&rest, &name, NULL));
}

/* ==== file: =========================================================================== */

#define NS LNV_ERR_INVALID_ARGUMENT

static void ut_file_at(int line, const UrlRules *r, bool from, uint32_t flags, const char *text, LnvResult want_result, const char *want)
{
    LnvStrBuf out;
    LnvResult result;
    lnv_strbuf_init(&out, NULL);
    LNV_CHECK_OK(lnv_strbuf_append_cstr(&out, "what was there"));
    result = from ? r->from_file_path(S(text), &out) : r->to_file_path(S(text), flags, &out);
    if (result != want_result || strcmp(lnv_strbuf_cstr(&out), want) != 0 || out.len != strlen(want)) {
        lnv_test_failf(__FILE__, line, "%s, \"%s\": %s, \"%s\", should be %s, \"%s\"", r->paths->windows ? "Windows" : "others", text, lnv_result_name(result), lnv_strbuf_cstr(&out), lnv_result_name(want_result), want);
    }
    lnv_strbuf_destroy(&out);
}

static void test_file(void)
{
    static const struct { const char *path, *url; } from_windows[] = {
        {"C:/a b.txt", "file:///C:/a%20b.txt"}, {"C:\\a\\b", "file:///C:/a/b"}, {"c:\\", "file:///C:/"}, {"C:/a/", "file:///C:/a/"}, {"C:\\a\\", "file:///C:/a/"}, {"C:/a/../b", "file:///C:/b"},
        {"//server/share/x", "file://server/share/x"}, {"\\\\server\\share", "file://server/share"}, {"//server/share/", "file://server/share/"}, {"//s/c$/a", "file://s/c%24/a"}, {"\\\\localhost\\share\\a", "file://localhost/share/a"},
        {"\\\\?\\C:\\a", "file:///C:/a"}, {"\\\\?\\UNC\\server\\share\\a", "file://server/share/a"}, {"C:/100%.txt", "file:///C:/100%25.txt"}, {"C:/#?&", "file:///C:/%23%3F%26"},
        {"C:/\xE5\x9B\xBE", "file:///C:/%E5%9B%BE"}, {"/a", NULL}, {"a", NULL}, {"", NULL}, {"C:a", NULL}, {"C:", NULL}, {"C:/a:b", NULL}, {"\\\\.\\pipe\\a", NULL}, {"//server", NULL}, {"C:/\xFF", NULL}};
    static const struct { const char *path, *url; } from_posix[] = {
        {"/a b.txt", "file:///a%20b.txt"}, {"/", "file:///"}, {"/a/", "file:///a/"}, {"/a/../b", "file:///b"}, {"//server/a", "file:///server/a"}, {"/a\\b", "file:///a%5Cb"}, {"/a:b", "file:///a%3Ab"},
        {"/\x01", "file:///%01"}, {"/~a", "file:///~a"}, {"C:/a", NULL}, {"a", NULL}, {"", NULL}, {"/\xC3", NULL}};
    /* What is the same everywhere; then Windows without and with LNV_URL_ALLOW_NETWORK, and the others. NULL: refused. */
    static const struct { const char *url; LnvResult error; const char *path; } wrong[] = {
        {"http://h/a", NS, ""}, {"/C:/a", NS, ""}, {"C:/a", NS, ""}, {"file:", NS, ""}, {"file:a", NS, ""}, {"file:C:/a", NS, ""}, {"file:c:/path/to/file", NS, ""}, {"file:?a", NS, ""}, {"file:#a", NS, ""}, {"file://", NS, ""},
        {"", NS, ""},
        {"file:///C:/%2Fa", LNV_ERR_INVALID_DATA, ""}, {"file:///C:/a%2fb", LNV_ERR_INVALID_DATA, ""}, {"file:///C:/%00", LNV_ERR_INVALID_DATA, ""}, {"file:///C:/%FF", LNV_ERR_INVALID_DATA, ""}, {"file:///C:/%C3", LNV_ERR_INVALID_DATA, ""},
        {"file:///C:/%", LNV_ERR_PARSE, ""}, {"file:///C:/a b", LNV_ERR_PARSE, ""}, {"file:///C:\\a", LNV_ERR_PARSE, ""}, {"file:\\\\server\\share", LNV_ERR_PARSE, ""}, {"file:///C:/\xFF", LNV_ERR_PARSE, ""},
        {"file://[::1]/a", LNV_ERR_UNSUPPORTED, ""}, {"file://user@localhost/C:/a", LNV_ERR_UNSUPPORTED, ""}, {"file://@/C:/a", LNV_ERR_UNSUPPORTED, ""}, {"file://localhost:80/C:/a", LNV_ERR_UNSUPPORTED, ""},
        {"file://localhost:/C:/a", LNV_ERR_UNSUPPORTED, ""}, {"file://C:/a", LNV_ERR_UNSUPPORTED, ""}, {"file://:1/C:/a", LNV_ERR_UNSUPPORTED, ""}, {"file://server:80/share/a", LNV_ERR_UNSUPPORTED, ""}};
    static const struct { const char *url; LnvResult alone; const char *windows; LnvResult network; const char *share; LnvResult posix; const char *other; } to[] = {
        {"file:///C:/a%20b.txt", LNV_OK, "C:/a b.txt", LNV_OK, "C:/a b.txt", LNV_OK, "/C:/a b.txt"},
        {"FILE:/c:/a", LNV_OK, "C:/a", LNV_OK, "C:/a", LNV_OK, "/c:/a"},
        {"file://LocalHost/C:/a/", LNV_OK, "C:/a", LNV_OK, "C:/a", LNV_OK, "/C:/a"},
        {"file:///C:/", LNV_OK, "C:/", LNV_OK, "C:/", LNV_OK, "/C:"},
        {"file:///C:/a/../../b/./c//d", LNV_OK, "C:/b/c/d", LNV_OK, "C:/b/c/d", LNV_OK, "/b/c/d"},
        {"file:///C:/%2E%2E/a", LNV_OK, "C:/a", LNV_OK, "C:/a", LNV_OK, "/a"},
        {"file:///C%3A/a", LNV_OK, "C:/a", LNV_OK, "C:/a", LNV_OK, "/C:/a"},
        {"file:///C:/a?b#c", LNV_OK, "C:/a", LNV_OK, "C:/a", LNV_OK, "/C:/a"},
        {"file:///C:/a%3Fb%23c%25", LNV_OK, "C:/a?b#c%", LNV_OK, "C:/a?b#c%", LNV_OK, "/C:/a?b#c%"},
        {"file:///C:/a+b", LNV_OK, "C:/a+b", LNV_OK, "C:/a+b", LNV_OK, "/C:/a+b"},
        {"file:///C:/\xE5\x9B\xBE%E5%9B%BE", LNV_OK, "C:/\xE5\x9B\xBE\xE5\x9B\xBE", LNV_OK, "C:/\xE5\x9B\xBE\xE5\x9B\xBE", LNV_OK, "/C:/\xE5\x9B\xBE\xE5\x9B\xBE"},
        {"file:///C:/a%5Cb", LNV_ERR_INVALID_DATA, "", LNV_ERR_INVALID_DATA, "", LNV_OK, "/C:/a\\b"},
        {"file:///C:/a:b", NS, "", NS, "", LNV_OK, "/C:/a:b"},
        {"file:///C|/a", NS, "", NS, "", LNV_OK, "/C|/a"},               /* RFC 8089, E.2.2: a drive in very old addresses */
        {"file:/c|/path/to/file", NS, "", NS, "", LNV_OK, "/c|/path/to/file"},
        {"file:///C:", NS, "", NS, "", LNV_OK, "/C:"},
        {"file:///", NS, "", NS, "", LNV_OK, "/"},
        {"file:/", NS, "", NS, "", LNV_OK, "/"},
        {"file:///home/a", NS, "", NS, "", LNV_OK, "/home/a"},
        {"file:///%5C%5Cserver/share/a", LNV_ERR_INVALID_DATA, "", LNV_ERR_INVALID_DATA, "", LNV_OK, "/\\\\server/share/a"},
        {"file://localhost/%43%3a/a", LNV_OK, "C:/a", LNV_OK, "C:/a", LNV_OK, "/C:/a"},
        {"file://localhost/C:", NS, "", NS, "", LNV_OK, "/C:"},
        /* A share of this computer is reached like one of another, and has to come back. */
        {"file://localhost/share/a", LNV_ERR_UNSUPPORTED, "", LNV_OK, "//localhost/share/a", LNV_OK, "/share/a"},
        {"file://LocalHost/C%24/a", LNV_ERR_UNSUPPORTED, "", LNV_OK, "//LocalHost/C$/a", LNV_OK, "/C$/a"},
        {"file://LOCALHOST/share/a", LNV_ERR_UNSUPPORTED, "", LNV_OK, "//LOCALHOST/share/a", LNV_OK, "/share/a"},
        {"file://LOCALHOST/C:/a", LNV_OK, "C:/a", LNV_OK, "C:/a", LNV_OK, "/C:/a"},
        /* With the '.' of a complete name it is not the word, but a computer like any other. */
        {"file://localhost./share/a", LNV_ERR_UNSUPPORTED, "", LNV_OK, "//localhost./share/a", LNV_ERR_UNSUPPORTED, ""},
        {"file://localhost./C:/a", LNV_ERR_UNSUPPORTED, "", NS, "", LNV_ERR_UNSUPPORTED, ""},
        {"file://localhost/C|/a", LNV_ERR_UNSUPPORTED, "", LNV_OK, "//localhost/C|/a", LNV_OK, "/C|/a"},
        {"file://localhost/1:/a", LNV_ERR_UNSUPPORTED, "", NS, "", LNV_OK, "/1:/a"},
        {"file://localhost/", LNV_ERR_UNSUPPORTED, "", NS, "", LNV_OK, "/"},
        {"file://localhost", LNV_ERR_UNSUPPORTED, "", NS, "", NS, ""},
        /* Other computers. */
        {"file://server/share/a", LNV_ERR_UNSUPPORTED, "", LNV_OK, "//server/share/a", LNV_ERR_UNSUPPORTED, ""},
        {"file://host.example.com/Share/path/to/file.txt", LNV_ERR_UNSUPPORTED, "", LNV_OK, "//host.example.com/Share/path/to/file.txt", LNV_ERR_UNSUPPORTED, ""},
        {"file://server/share/a/../../../b", LNV_ERR_UNSUPPORTED, "", LNV_OK, "//server/share/b", LNV_ERR_UNSUPPORTED, ""},
        {"file:////server/share/a", LNV_ERR_UNSUPPORTED, "", LNV_OK, "//server/share/a", LNV_OK, "/server/share/a"},
        {"file://localhost//server/share/a", LNV_ERR_UNSUPPORTED, "", NS, "", LNV_OK, "/server/share/a"},
        {"file://localhost//C:/a", LNV_ERR_UNSUPPORTED, "", NS, "", LNV_OK, "/C:/a"},
        {"file://///server/share/a", LNV_ERR_UNSUPPORTED, "", NS, "", LNV_OK, "/server/share/a"},      /* RFC 8089, E.3.2: Firefox */
        {"file://server", LNV_ERR_UNSUPPORTED, "", NS, "", LNV_ERR_UNSUPPORTED, ""},
        {"file://server/", LNV_ERR_UNSUPPORTED, "", NS, "", LNV_ERR_UNSUPPORTED, ""},
        {"file://server/pipe/a", LNV_ERR_UNSUPPORTED, "", NS, "", LNV_ERR_UNSUPPORTED, ""},
        {"file://%C3%A4/share/a", LNV_ERR_UNSUPPORTED, "", LNV_OK, "//\xC3\xA4/share/a", LNV_ERR_UNSUPPORTED, ""},
        {"file://a%2Fb/share/a", LNV_ERR_UNSUPPORTED, "", LNV_ERR_INVALID_DATA, "", LNV_ERR_UNSUPPORTED, ""},
        {"file://a%5Cb/share/a", LNV_ERR_UNSUPPORTED, "", LNV_ERR_INVALID_DATA, "", LNV_ERR_UNSUPPORTED, ""},
        /* These would be "\\?\C:\a" and "\\.\C:". */
        {"file://%3F/C:/a", LNV_ERR_UNSUPPORTED, "", NS, "", LNV_ERR_UNSUPPORTED, ""},
        {"file:////%3F/C:/a", LNV_ERR_UNSUPPORTED, "", NS, "", LNV_OK, "/?/C:/a"},
        {"file://%2E/C:/a", LNV_ERR_UNSUPPORTED, "", NS, "", LNV_ERR_UNSUPPORTED, ""},
        {"file:///%3F%3F/C:/a", NS, "", NS, "", LNV_OK, "/?" "?/C:/a"},
        {"file://%6Cocalhost/C:/a", LNV_ERR_UNSUPPORTED, "", NS, "", LNV_ERR_UNSUPPORTED, ""}};
    size_t i;
    for (i = 0u; i < LNV_ARRAY_COUNT(from_windows); ++i) ut_file_at(__LINE__, &url_rules_windows, true, 0u, from_windows[i].path, from_windows[i].url != NULL ? LNV_OK : NS, from_windows[i].url != NULL ? from_windows[i].url : "");
    for (i = 0u; i < LNV_ARRAY_COUNT(from_posix); ++i) ut_file_at(__LINE__, &url_rules_posix, true, 0u, from_posix[i].path, from_posix[i].url != NULL ? LNV_OK : NS, from_posix[i].url != NULL ? from_posix[i].url : "");
    for (i = 0u; i < LNV_ARRAY_COUNT(wrong); ++i) {
        ut_file_at(__LINE__, &url_rules_windows, false, 0u, wrong[i].url, wrong[i].error, wrong[i].path);
        ut_file_at(__LINE__, &url_rules_windows, false, LNV_URL_ALLOW_NETWORK, wrong[i].url, wrong[i].error, wrong[i].path);
        ut_file_at(__LINE__, &url_rules_posix, false, 0u, wrong[i].url, wrong[i].error, wrong[i].path);
        ut_file_at(__LINE__, &url_rules_posix, false, LNV_URL_ALLOW_NETWORK, wrong[i].url, wrong[i].error, wrong[i].path);
    }
    for (i = 0u; i < LNV_ARRAY_COUNT(to); ++i) {
        ut_file_at(__LINE__, &url_rules_windows, false, 0u, to[i].url, to[i].alone, to[i].windows);
        ut_file_at(__LINE__, &url_rules_windows, false, LNV_URL_ALLOW_NETWORK, to[i].url, to[i].network, to[i].share);
        ut_file_at(__LINE__, &url_rules_posix, false, 0u, to[i].url, to[i].posix, to[i].other);
        ut_file_at(__LINE__, &url_rules_posix, false, LNV_URL_ALLOW_NETWORK, to[i].url, to[i].posix, to[i].other);
    }
    {
        const UrlRules *r;
        LnvStrBuf out;
        lnv_strbuf_init(&out, NULL);
        FOR_BOTH_RULES(r) {
            const char *const path = r->paths->windows ? "C:/a" : "/a";
            LNV_CHECK(r->from_file_path(S(path), NULL) == NS && r->to_file_path(S("file:///C:/a"), 0u, NULL) == NS && r->to_file_path(S("file:///C:/a"), 1u, &out) == NS && r->to_file_path(S("file:///C:/a"), 8u, &out) == NS);
            LNV_CHECK(r->from_file_path(lnv_str_make("C:/a\0b", 6u), &out) == NS && r->from_file_path(lnv_str_make("/a\0b", 4u), &out) == NS && r->from_file_path(lnv_str_make(NULL, 1u), &out) == NS);
            LNV_CHECK_OK(r->from_file_path(S(path), &out));
            LNV_CHECK(r->to_file_path(lnv_strbuf_view(&out), 0u, &out) == NS && out.len == 0u);
            LNV_CHECK_OK(r->to_file_path(S("file:///C:/a"), 0u, &out));
            LNV_CHECK(r->from_file_path(lnv_strbuf_view(&out), &out) == NS && out.len == 0u);
        }
        lnv_strbuf_destroy(&out);
    }
}

/* What the fuzzer found: a share of this computer was taken for a path without a drive. */
static void test_file_own_share(void)
{
    static const char *const paths[] = {"//localhost/share/a", "//LocalHost/C$/a b", "\\\\localhost\\share", "//localhost./share/a"};
    static const char *const same[] = {"//localhost/share/a", "//LocalHost/C$/a b", "//localhost/share", "//localhost./share/a"};
    LnvStrBuf url, back;
    size_t i;
    lnv_strbuf_init(&url, NULL);
    lnv_strbuf_init(&back, NULL);
    for (i = 0u; i < LNV_ARRAY_COUNT(paths); ++i) {
        LNV_CHECK_OK(url_rules_windows.from_file_path(S(paths[i]), &url));
        LNV_CHECK_OK(url_rules_windows.to_file_path(lnv_strbuf_view(&url), LNV_URL_ALLOW_NETWORK, &back));
        if (strcmp(back.data, same[i]) != 0) lnv_test_failf(__FILE__, __LINE__, "\"%s\" -> \"%s\" -> \"%s\"", paths[i], url.data, back.data);
        LNV_CHECK(url_rules_windows.to_file_path(lnv_strbuf_view(&url), 0u, &back) == LNV_ERR_UNSUPPORTED && back.len == 0u);
    }
    lnv_strbuf_destroy(&url);
    lnv_strbuf_destroy(&back);
}

/* There and back again; and what a list of files for other programs has is the same address. */
static void test_file_round_trip(void)
{
    static const char *const pieces[] = {"a", "B c", ".", "..", "/", "/", "/", "\\", "//", "C:", "c:/", "//s/t", "\\\\?\\", "UNC", "%41", "\xE5\x9B\xBE", ":", "?", "#", "a.", "~", "\xFF", "+", "pipe"};
    const UrlRules *r;
    uint64_t state = 4u;
    LnvStrBuf path, url, back;
    char text[REF_BYTES], list[4 * REF_BYTES];
    size_t i;
    unsigned good = 0u, lists = 0u;
    lnv_strbuf_init(&path, NULL);
    lnv_strbuf_init(&url, NULL);
    lnv_strbuf_init(&back, NULL);
    FOR_BOTH_RULES(r) {
        for (i = 0u; i < 100000u; ++i) {
            static const char *const starts[] = {"", "/", "C:/", "//s/t/", "\\\\?\\C:\\", "//LocalHost/"};
            const char *const start = starts[i % 6u];
            const size_t n = strlen(start);
            bool fine, slash;
            LnvUrl u;
            LnvStr p;
            memcpy(text, start, n);
            ut_make(&state, pieces, LNV_ARRAY_COUNT(pieces), 7u, text + n, sizeof(text) - n);
            p = S(text);
            fine = r->paths->normalize(p, &path) == LNV_OK && r->paths->is_absolute(p);
            if (r->from_file_path(p, &url) != (fine ? LNV_OK : NS)) lnv_test_failf(__FILE__, __LINE__, "\"%s\": should be %s", text, fine ? "fine" : "refused");
            if (!fine) {
                LNV_CHECK_EQ_U64(url.len, 0u);
                continue;
            }
            ++good;
            LNV_CHECK_OK(lnv_url_parse(lnv_strbuf_view(&url), &u));
            LNV_CHECK(lnv_url_scheme_is(&u, "file") && (u.flags & ~LNV_URL_HOST_UNICODE) == LNV_URL_HAS_AUTHORITY);
            if (r->to_file_path(lnv_strbuf_view(&url), LNV_URL_ALLOW_NETWORK, &back) != LNV_OK || strcmp(back.data, path.data) != 0) {
                lnv_test_failf(__FILE__, __LINE__, "\"%s\" -> \"%s\" -> \"%s\"", text, lnv_strbuf_cstr(&url), lnv_strbuf_cstr(&back));
            }
            LNV_CHECK_EQ_INT(r->to_file_path(lnv_strbuf_view(&url), 0u, &back), u.host.len > 0u ? LNV_ERR_UNSUPPORTED : LNV_OK);
            slash = path.data[path.len - 1u] != '/' && (text[p.len - 1u] == '/' || (r->paths->windows && text[p.len - 1u] == '\\'));
            if (slash) LNV_CHECK_OK(lnv_strbuf_append_char(&path, '/'));
            LNV_CHECK(slash == (url.data[url.len - 1u] == '/' && strcmp(back.data, lnv_strbuf_cstr(&path)) != 0) || u.host.len > 0u);
            {
                const char *files[1];
                size_t len = 0u;
                files[0] = path.data;
                if (r->paths->windows) r->paths->to_native(&path);
                if (lnv_transfer_encode_uri_list_(files, 1u, sizeof(list), list, sizeof(list), &len) == LNV_OK) {
                    ++lists;
                    if (len != url.len + 2u || memcmp(list, url.data, url.len) != 0 || strcmp(list + url.len, "\r\n") != 0) lnv_test_failf(__FILE__, __LINE__, "\"%s\": \"%s\" and \"%s\"", text, url.data, list);
                }
            }
        }
    }
    LNV_CHECK(good > 50000u && lists == good);
    /* The longest path, and one more. */
    FOR_BOTH_RULES(r) {
        static char big[LNV_FILE_PATH_MAX_BYTES + 2u], address[3u * LNV_FILE_PATH_MAX_BYTES + 64u];
        memset(big, ' ', sizeof(big));
        memcpy(big, r->paths->windows ? "C:/" : "/aa", 3u);
        big[LNV_FILE_PATH_MAX_BYTES - 1u] = big[LNV_FILE_PATH_MAX_BYTES] = 'a';
        LNV_CHECK_OK(r->from_file_path(lnv_str_make(big, LNV_FILE_PATH_MAX_BYTES), &url));
        LNV_CHECK_OK(r->to_file_path(lnv_strbuf_view(&url), 0u, &back));
        LNV_CHECK(back.len == LNV_FILE_PATH_MAX_BYTES && memcmp(back.data, big, back.len) == 0);
        LNV_CHECK(r->from_file_path(lnv_str_make(big, LNV_FILE_PATH_MAX_BYTES + 1u), &back) == LNV_ERR_LIMIT_EXCEEDED && back.len == 0u);
        memcpy(address, url.data, url.len);
        address[url.len] = 'a';
        LNV_CHECK(r->to_file_path(lnv_str_make(address, url.len + 1u), 0u, &back) == LNV_ERR_LIMIT_EXCEEDED && back.len == 0u);
        address[url.len] = '%';
        memcpy(address + url.len + 1u, "41", 2u);
        LNV_CHECK(r->to_file_path(lnv_str_make(address, url.len + 3u), 0u, &back) == LNV_ERR_LIMIT_EXCEEDED && back.len == 0u);
    }
    lnv_strbuf_destroy(&path);
    lnv_strbuf_destroy(&url);
    lnv_strbuf_destroy(&back);
}

/* ==== Limits and memory =============================================================== */

static void test_limits(void)
{
    char *const big = (char *)malloc(LNV_URL_MAX_BYTES + 1u);
    LnvStrBuf out;
    LnvUrl u;
    LnvStr full;
    LNV_REQUIRE(big != NULL);
    lnv_strbuf_init(&out, NULL);
    memset(big, 'a', LNV_URL_MAX_BYTES + 1u);
    big[1] = ':';
    full = lnv_str_make(big, LNV_URL_MAX_BYTES);
    LNV_CHECK_OK(lnv_url_parse(full, &u));
    LNV_CHECK_EQ_U64(u.path.len, LNV_URL_MAX_BYTES - 2u);
    LNV_CHECK_EQ_INT(lnv_url_parse(lnv_str_make(big, LNV_URL_MAX_BYTES + 1u), &u), LNV_ERR_LIMIT_EXCEEDED);
    LNV_CHECK(ut_is_zero(&u));
    LNV_CHECK_OK(lnv_url_resolve(full, S(""), &out));
    LNV_CHECK_EQ_U64(out.len, LNV_URL_MAX_BYTES);
    LNV_CHECK(lnv_url_resolve(full, S("#"), &out) == LNV_ERR_LIMIT_EXCEEDED && out.len == 0u);
    LNV_CHECK_EQ_INT(lnv_url_resolve(lnv_str_make(big, LNV_URL_MAX_BYTES + 1u), S(""), &out), LNV_ERR_LIMIT_EXCEEDED);
    LNV_CHECK_EQ_INT(lnv_url_resolve(S("a:"), lnv_str_make(big, LNV_URL_MAX_BYTES + 1u), &out), LNV_ERR_LIMIT_EXCEEDED);
    LNV_CHECK_EQ_INT(url_rules_windows.to_file_path(lnv_str_make(big, LNV_URL_MAX_BYTES + 1u), 0u, &out), LNV_ERR_LIMIT_EXCEEDED);
    /* Many ".." do not take long: nothing is looked at twice. */
    {
        size_t i;
        for (i = 0u; i + 3u <= LNV_URL_MAX_BYTES; i += 3u) memcpy(big + i, i < LNV_URL_MAX_BYTES / 2u ? "/a/" : "../", 3u);
        LNV_CHECK_OK(lnv_url_resolve(S("a://h/"), lnv_str_make(big, i - 3u), &out));
        LNV_CHECK(out.len > 6u && strncmp(out.data, "a://h/", 6u) == 0);
    }
    free(big);
    lnv_strbuf_destroy(&out);
}

static void test_oom(void)
{
    LnvTrackingAllocator t;
    LnvAllocStats st;
    int which;
    LNV_CHECK_OK(lnv_tracking_allocator_init(&t, lnv_default_allocator()));
    for (which = 0; which < 5; ++which) {
        int fail;
        for (fail = 0; fail < 8; ++fail) {
            LnvStrBuf out;
            LnvResult r;
            lnv_strbuf_init(&out, &t.iface);
            LNV_CHECK_OK(lnv_strbuf_append_cstr(&out, "before"));
            lnv_tracking_allocator_fail_after(&t, fail);
            switch (which) {
                case 0: r = lnv_url_append_encoded(&out, S("                                "), 0u); break;
                case 1: r = lnv_url_decode(S("%41aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"), 0u, &out); break;
                case 2: r = lnv_url_resolve(S("http://aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa/"), S("b"), &out); break;
                case 3: r = url_rules_posix.from_file_path(S("/                                                "), &out); break;
                default: r = url_rules_windows.to_file_path(S("file:///C:/aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"), 0u, &out); break;
            }
            lnv_tracking_allocator_fail_after(&t, -1);
            LNV_CHECK(r == LNV_OK ? fail > 0 && out.len > 30u : r == LNV_ERR_OUT_OF_MEMORY);
            if (r != LNV_OK) LNV_CHECK(strcmp(lnv_strbuf_cstr(&out), which == 0 ? "before" : "") == 0);
            lnv_strbuf_destroy(&out);
            if (r == LNV_OK) break;
        }
        LNV_CHECK(fail > 0 && fail < 8);
    }
    lnv_tracking_allocator_stats(&t, &st);
    LNV_CHECK_EQ_U64(st.live_count, 0u);
    lnv_tracking_allocator_destroy(&t);
}

LNV_TEST_SUITE(url) = {
    {"url.parse", test_parse},
    {"url.scheme", test_scheme},
    {"url.resolve", test_resolve},
    {"url.encode", test_encode},
    {"url.params", test_params},
    {"url.file", test_file},
    {"url.file_own_share", test_file_own_share},
    {"url.file_round_trip", test_file_round_trip},
    {"url.limits", test_limits},
    {"url.oom", test_oom},
};
LNV_TEST_SUITE_COUNT(url);
