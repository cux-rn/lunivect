/*
 * Lunivect Core - URLs (RFC-0039 section 6).
 * SPDX-License-Identifier: MIT
 *
 * file: addresses follow the rules for paths of the system this file is compiled for. The tests compile it once more for each of
 * the two sets of rules (tests/unit/url_rules.h), so both are tested everywhere.
 */
#include "url_internal.h"

#include "os_path.h"

#include <string.h>

/* Used in several places here: kept out of line, which makes this file a quarter smaller. */
#if defined(_MSC_VER)
#  define URL_SHARED_ __declspec(noinline)
#elif defined(__GNUC__)
#  define URL_SHARED_ __attribute__((noinline))
#else
#  define URL_SHARED_
#endif

/* ==== Characters ====================================================================== */

#define URL_PLAIN_    0x01u     /* A-Z a-z 0-9 - . _ ~ ("unreserved"), which are never encoded */
#define URL_DELIM_    0x02u     /* ! $ & ' ( ) * + , ; = ("sub-delims") */
#define URL_COLON_    0x04u
#define URL_AT_       0x08u
#define URL_SLASH_    0x10u
#define URL_QUESTION_ 0x20u
#define URL_SCHEME_   0x40u     /* A-Z a-z 0-9 + - . */
#define URL_PASTED_   0x80u     /* [ ] { } | ^ `, which the RFC does not allow, but browsers leave as they are */
#define URL_CODED_    0x100u    /* not in the table: %XX, and bytes of characters outside ASCII */

/* What may be in the parts. */
#define URL_IN_USERINFO_ (URL_PLAIN_ | URL_DELIM_ | URL_COLON_ | URL_CODED_)
#define URL_IN_HOST_     (URL_PLAIN_ | URL_DELIM_ | URL_CODED_)
#define URL_IN_BRACKETS_ (URL_PLAIN_ | URL_DELIM_ | URL_COLON_)
#define URL_IN_PATH_     (URL_PLAIN_ | URL_DELIM_ | URL_COLON_ | URL_AT_ | URL_SLASH_ | URL_PASTED_ | URL_CODED_)
#define URL_IN_QUERY_    (URL_IN_PATH_ | URL_QUESTION_)

static const uint8_t url_table_[96] = {     /* from ' ' on */
    0x00, 0x02, 0x00, 0x00, 0x02, 0x00, 0x02, 0x02, 0x02, 0x02, 0x02, 0x42, 0x02, 0x41, 0x41, 0x10,
    0x41, 0x41, 0x41, 0x41, 0x41, 0x41, 0x41, 0x41, 0x41, 0x41, 0x04, 0x02, 0x00, 0x02, 0x00, 0x20,
    0x08, 0x41, 0x41, 0x41, 0x41, 0x41, 0x41, 0x41, 0x41, 0x41, 0x41, 0x41, 0x41, 0x41, 0x41, 0x41,
    0x41, 0x41, 0x41, 0x41, 0x41, 0x41, 0x41, 0x41, 0x41, 0x41, 0x41, 0x80, 0x00, 0x80, 0x80, 0x01,
    0x80, 0x41, 0x41, 0x41, 0x41, 0x41, 0x41, 0x41, 0x41, 0x41, 0x41, 0x41, 0x41, 0x41, 0x41, 0x41,
    0x41, 0x41, 0x41, 0x41, 0x41, 0x41, 0x41, 0x41, 0x41, 0x41, 0x41, 0x80, 0x80, 0x80, 0x01, 0x00
};

static unsigned url_kind_(char c)
{
    const unsigned u = (unsigned char)c;
    return u >= 0x80u ? URL_CODED_ : u >= 0x20u ? url_table_[u - 0x20u] : 0u;
}

static int url_hex_(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    c = (char)(c | 0x20);
    return c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
}

URL_SHARED_ int lnv_url_hex_byte_(const char *text, size_t len)
{
    const int high = len >= 2u ? url_hex_(text[0]) : -1, low = high >= 0 ? url_hex_(text[1]) : -1;
    return low >= 0 ? high * 16 + low : -1;
}

/* Only characters of these kinds. */
static URL_SHARED_ bool url_is_(LnvStr part, unsigned kinds)
{
    size_t i;
    for (i = 0u; i < part.len; ++i) {
        if ((url_kind_(part.ptr[i]) & kinds) != 0u) continue;
        if (part.ptr[i] != '%' || (kinds & URL_CODED_) == 0u || lnv_url_hex_byte_(part.ptr + i + 1u, part.len - i - 1u) < 0) return false;
        i += 2u;
    }
    return true;
}

static char url_lower_(char c) { return c >= 'A' && c <= 'Z' ? (char)(c + 32) : c; }

static URL_SHARED_ bool url_is_word_(LnvStr a, const char *b)
{
    size_t i;
    for (i = 0u; i < a.len && b[i] != '\0' && url_lower_(a.ptr[i]) == url_lower_(b[i]); ++i) {}
    return i == a.len && b[i] == '\0';
}

/* ==== Splitting ======================================================================= */

/* The text from `*at` up to the first of these characters or to the end; `*at` moves there. */
static URL_SHARED_ LnvStr url_until_(LnvStr text, size_t *at, const char *stops)
{
    const size_t begin = *at;
    while (*at < text.len && (text.ptr[*at] == '\0' || strchr(stops, text.ptr[*at]) == NULL)) ++*at;
    return lnv_str_make(text.ptr + begin, *at - begin);
}

static bool url_next_is_(LnvStr text, size_t at, char c) { return at < text.len && text.ptr[at] == c; }

static bool url_split_authority_(LnvStr text, LnvUrl *u)
{
    size_t at = 0u, i;
    uint32_t port = 0u;
    u->host = url_until_(text, &at, "@");
    if (at < text.len) {
        u->flags |= LNV_URL_HAS_USERINFO;
        u->userinfo = u->host;
        ++at;
    } else {
        at = 0u;
        u->userinfo.len = 0u;
    }
    if (url_next_is_(text, at, '[')) {
        ++at;
        u->flags |= LNV_URL_HOST_IPV6;
        u->host = url_until_(text, &at, "]");
        if (u->host.len == 0u || at++ == text.len || !url_is_(u->host, URL_IN_BRACKETS_)) return false;
    } else {
        u->host = url_until_(text, &at, ":");
        if (!url_is_(u->host, URL_IN_HOST_)) return false;
        for (i = 0u; i < u->host.len; ++i) {
            if (u->host.ptr[i] == '%' || (unsigned char)u->host.ptr[i] >= 0x80u) u->flags |= LNV_URL_HOST_UNICODE;
        }
    }
    if (at < text.len && text.ptr[at++] != ':') return false;
    if (at < text.len) u->flags |= LNV_URL_HAS_PORT;
    for (; at < text.len; ++at) {
        if (text.ptr[at] < '0' || text.ptr[at] > '9') return false;
        port = port * 10u + (uint32_t)(text.ptr[at] - '0');
        if (port > 65535u) return false;
    }
    u->port = (uint16_t)port;
    return url_is_(u->userinfo, URL_IN_USERINFO_);
}

/* `*authority`: what is between "//" and the path, as it is. */
static bool url_split_(LnvStr text, LnvUrl *u, LnvStr *authority)
{
    size_t at = 0u;
    if (!lnv_utf8_validate(text.ptr, text.len, NULL)) return false;
    u->scheme = url_until_(text, &at, ":/?#");
    if (url_next_is_(text, at, ':')) {
        ++at;
        /* Without the test for a letter "1a:b" would be one. */
        if (u->scheme.len == 0u || url_lower_(u->scheme.ptr[0]) < 'a' || url_lower_(u->scheme.ptr[0]) > 'z' || !url_is_(u->scheme, URL_SCHEME_)) return false;
    } else {
        at = 0u;
        u->scheme.len = 0u;
    }
    *authority = u->userinfo = u->host = lnv_str_make(text.ptr + at, 0u);
    if (url_next_is_(text, at, '/') && url_next_is_(text, at + 1u, '/')) {
        at += 2u;
        *authority = url_until_(text, &at, "/?#");
        u->flags |= LNV_URL_HAS_AUTHORITY;
        if (!url_split_authority_(*authority, u)) return false;
    }
    u->path = url_until_(text, &at, "?#");
    if (url_next_is_(text, at, '?')) {
        ++at;
        u->flags |= LNV_URL_HAS_QUERY;
    }
    u->query = url_until_(text, &at, (u->flags & LNV_URL_HAS_QUERY) != 0u ? "#" : "?#");
    if (at < text.len) {
        ++at;
        u->flags |= LNV_URL_HAS_FRAGMENT;
    }
    u->fragment = lnv_str_make(text.ptr + at, text.len - at);
    return url_is_(u->path, URL_IN_PATH_) && url_is_(u->query, URL_IN_QUERY_) && url_is_(u->fragment, URL_IN_QUERY_);
}

static URL_SHARED_ LnvResult url_parse_(LnvStr text, LnvUrl *u, LnvStr *authority)
{
    memset(u, 0, sizeof(*u));
    *authority = lnv_str_make("", 0u);
    LNV_VERIFY_ARG(text.ptr != NULL || text.len == 0u);
    if (text.len > LNV_URL_MAX_BYTES) return LNV_ERR_LIMIT_EXCEEDED;
    if (text.ptr == NULL) text.ptr = "";
    if (url_split_(text, u, authority)) return LNV_OK;
    memset(u, 0, sizeof(*u));
    return LNV_ERR_PARSE;
}

LnvResult lnv_url_parse(LnvStr text, LnvUrl *out_url)
{
    LnvStr authority;
    LNV_VERIFY_ARG(out_url != NULL);
    return url_parse_(text, out_url, &authority);
}

bool lnv_url_scheme_is(const LnvUrl *url, const char *scheme)
{
    return url != NULL && scheme != NULL && url_is_word_(url->scheme, scheme);
}

/* ==== Relative references ============================================================= */

/* The text is not a part of `out`, which is about to be written. */
static bool url_is_apart_(LnvStr text, const LnvStrBuf *out)
{
    return text.len == 0u || (uintptr_t)text.ptr - (uintptr_t)out->data >= out->capacity;
}

static URL_SHARED_ char *url_put_(char *p, LnvStr text)
{
    if (text.len > 0u) memcpy(p, text.ptr, text.len);
    return p + text.len;
}

/* RFC 3986 section 5.2.4, in place: the result is never longer than what has been read. Its new length. */
static size_t url_remove_dots_(char *p, size_t len)
{
    size_t in = 0u, n = 0u, dots, end;
    while (in < len) {
        const bool slash = p[in] == '/';
        const size_t name = slash ? in + 1u : in;
        for (end = name; end < len && p[end] != '/'; ++end) {}
        dots = end - name;
        if (dots == 0u || dots > 2u || p[name] != '.' || p[end - 1u] != '.') {
            memmove(p + n, p + in, end - in);
            n += end - in;
            in = end;
            continue;
        }
        if (slash && dots == 2u) {
            while (n > 0u && p[--n] != '/') {}
        }
        /* "/a/.." is "/", and "../a" at the start is "a". */
        if (slash && end == len) p[n++] = '/';
        in = slash || end == len ? end : end + 1u;
    }
    return n;
}

LnvResult lnv_url_resolve(LnvStr base, LnvStr reference, LnvStrBuf *out)
{
    LnvUrl b, u;
    LnvStr b_authority, authority;
    const LnvResult r_base = url_parse_(base, &b, &b_authority);
    LnvResult r = url_parse_(reference, &u, &authority);
    char *p, *path;
    bool relative, host;        /* the reference has neither a scheme nor a host; the result has a host */
    LNV_VERIFY_ARG(out != NULL);
    if (r_base != LNV_OK) r = r_base;
    if (!url_is_apart_(base, out) || !url_is_apart_(reference, out) || (r_base == LNV_OK && b.scheme.len == 0u)) r = LNV_ERR_INVALID_ARGUMENT;
    /* Each part is taken from one of the two, once; more can only be a '/' in front of the path, or "/.". */
    if (r == LNV_OK) r = lnv_strbuf_reserve(out, base.len + reference.len + 2u);
    lnv_strbuf_clear(out);
    if (r != LNV_OK) return r;

    relative = u.scheme.len == 0u && (u.flags & LNV_URL_HAS_AUTHORITY) == 0u;
    if (relative) {
        authority = b_authority;
        u.flags |= b.flags & LNV_URL_HAS_AUTHORITY;
    }
    host = (u.flags & LNV_URL_HAS_AUTHORITY) != 0u;
    p = url_put_(out->data, u.scheme.len > 0u ? u.scheme : b.scheme);
    *p++ = ':';
    if (host) {
        *p++ = '/';
        *p++ = '/';
        p = url_put_(p, authority);
    }
    path = p;
    if (relative && u.path.len == 0u) {
        p = url_put_(p, b.path);
        if ((u.flags & LNV_URL_HAS_QUERY) == 0u) {
            u.flags |= b.flags & LNV_URL_HAS_QUERY;
            u.query = b.query;
        }
    } else {
        if (relative && u.path.ptr[0] != '/') {
            if (host && b.path.len == 0u) *p++ = '/';
            while (b.path.len > 0u && b.path.ptr[b.path.len - 1u] != '/') --b.path.len;
            p = url_put_(p, b.path);
        }
        p = url_put_(p, u.path);
        p = path + url_remove_dots_(path, (size_t)(p - path));
    }
    if (!host && p - path >= 2 && path[0] == '/' && path[1] == '/') {    /* the next one who reads it would take the path for a host */
        memmove(path + 2, path, (size_t)(p - path));
        path[1] = '.';
        p += 2;
    }
    if ((u.flags & LNV_URL_HAS_QUERY) != 0u) *p++ = '?';
    p = url_put_(p, u.query);
    if ((u.flags & LNV_URL_HAS_FRAGMENT) != 0u) *p++ = '#';
    p = url_put_(p, u.fragment);
    if ((size_t)(p - out->data) > LNV_URL_MAX_BYTES) {
        out->data[0] = '\0';
        return LNV_ERR_LIMIT_EXCEEDED;
    }
    *p = '\0';
    out->len = (size_t)(p - out->data);
    return LNV_OK;
}

/* ==== Percent-encoding ================================================================ */

URL_SHARED_ size_t lnv_url_encode_(LnvStr text, uint32_t flags, char *out)
{
    static const char hex[] = "0123456789ABCDEF";
    char nowhere[3];
    size_t i, n = 0u;
    for (i = 0u; i < text.len; ++i) {
        char *const p = out != NULL ? out + n : nowhere;
        char c = text.ptr[i];
        if (c == '\\' && (flags & LNV_URL_BACKSLASH_IS_SLASH_) != 0u) c = '/';
        if ((url_kind_(c) & URL_PLAIN_) != 0u || (c == '/' && (flags & LNV_URL_KEEP_SLASH) != 0u)) {
            p[0] = c;
            ++n;
        } else {
            p[0] = '%';
            p[1] = hex[(unsigned char)c >> 4];
            p[2] = hex[(unsigned char)c & 15u];
            n += 3u;
        }
    }
    return n;
}

LnvResult lnv_url_append_encoded(LnvStrBuf *out, LnvStr text, uint32_t flags)
{
    size_t need;
    LnvResult r;
    LNV_VERIFY_ARG(out != NULL && (text.ptr != NULL || text.len == 0u) && (flags & ~LNV_URL_KEEP_SLASH) == 0u && url_is_apart_(text, out));
    if (text.len == 0u) return LNV_OK;
    if (text.len > SIZE_MAX / 3u || lnv_add_overflow_size(out->len, lnv_url_encode_(text, flags, NULL), &need)) return LNV_ERR_OVERFLOW;
    r = lnv_strbuf_reserve(out, need);
    if (r != LNV_OK) return r;
    (void)lnv_url_encode_(text, flags, out->data + out->len);
    out->len = need;
    out->data[need] = '\0';
    return LNV_OK;
}

#define URL_NO_SEPARATORS_ 0x20000u     /* an encoded '/' is an error, on Windows also an encoded '\' */

/* In a path. */
static bool url_is_separator_(char c)
{
#if LNV_FILE_PATH_WINDOWS_
    if (c == '\\') return true;
#endif
    return c == '/';
}

/* `*len`: how much is in `out`, which has room for `size` bytes. */
static URL_SHARED_ LnvResult url_decode_(LnvStr text, uint32_t flags, char *out, size_t size, size_t *len)
{
    size_t i;
    for (i = 0u; i < text.len; ++i) {
        char c = text.ptr[i];
        if (c == '%') {
            const int byte = lnv_url_hex_byte_(text.ptr + i + 1u, text.len - i - 1u);
            if (byte < 0) return LNV_ERR_PARSE;
            c = (char)byte;
            i += 2u;
            if ((flags & URL_NO_SEPARATORS_) != 0u && url_is_separator_(c)) return LNV_ERR_INVALID_DATA;
        } else if (c == '+' && (flags & LNV_URL_PLUS_IS_SPACE) != 0u) {
            c = ' ';
        }
        if (c == '\0') return LNV_ERR_INVALID_DATA;
        if (*len == size) return LNV_ERR_LIMIT_EXCEEDED;
        out[(*len)++] = c;
    }
    return LNV_OK;
}

LnvResult lnv_url_decode(LnvStr text, uint32_t flags, LnvStrBuf *out)
{
    size_t len = 0u;
    LnvResult r;
    LNV_VERIFY_ARG(out != NULL);
    r = (text.ptr != NULL || text.len == 0u) && (flags & ~LNV_URL_PLUS_IS_SPACE) == 0u && url_is_apart_(text, out) ? LNV_OK : LNV_ERR_INVALID_ARGUMENT;
    if (r == LNV_OK) r = lnv_strbuf_reserve(out, text.len);
    if (r == LNV_OK) r = url_decode_(text, flags, out->data, text.len, &len);
    if (r == LNV_OK && !lnv_utf8_validate(out->data, len, NULL)) r = LNV_ERR_INVALID_DATA;
    if (r != LNV_OK) {
        lnv_strbuf_clear(out);
        return r;
    }
    out->len = len;
    out->data[len] = '\0';
    return LNV_OK;
}

bool lnv_url_next_param(LnvStr *query, LnvStr *out_name, LnvStr *out_value)
{
    LnvStr all, param;
    size_t at = 0u, k = 0u;
    bool more;
    if (query == NULL || out_name == NULL || out_value == NULL) return false;
    all = query->len > 0u ? *query : lnv_str_make("", 0u);
    while (url_next_is_(all, at, '&')) ++at;
    more = at < all.len;
    param = url_until_(all, &at, "&");
    *query = lnv_str_make(all.ptr + at, all.len - at);
    *out_name = url_until_(param, &k, "=");
    if (k < param.len) ++k;
    *out_value = lnv_str_make(param.ptr + k, param.len - k);
    return more;
}

/* ==== file: =========================================================================== */

LnvResult lnv_url_from_file_path(LnvStr path, LnvStrBuf *out)
{
    LnvStr prefix = LNV_STR("file://"), text = LNV_STR("");
    size_t need = 0u, drive = 0u;
    LnvResult r = lnv_file_path_normalize(path, out);
    if (r != LNV_OK) return r;
    if (!lnv_file_path_is_absolute(lnv_strbuf_view(out))) r = LNV_ERR_INVALID_ARGUMENT;
    if (r == LNV_OK && out->data[out->len - 1u] != '/' && url_is_separator_(path.ptr[path.len - 1u])) r = lnv_strbuf_append_char(out, '/');
#if LNV_FILE_PATH_WINDOWS_
    if (r == LNV_OK && out->data[0] != '/') {
        prefix = LNV_STR("file:///");
        drive = 2u;                 /* "C:", where the ':' stays */
    } else {
        prefix.len = 5u;            /* the "//" is that of the server */
    }
#endif
    if (r == LNV_OK) {
        need = prefix.len + drive + lnv_url_encode_(lnv_str_slice(lnv_strbuf_view(out), drive, out->len), LNV_URL_KEEP_SLASH, NULL);
        text.len = out->len;
        r = lnv_strbuf_reserve(out, need);
    }
    if (r != LNV_OK) {
        lnv_strbuf_clear(out);
        return r;
    }
    /* From the end of the buffer to its start: each byte becomes one or three, so the writing never overtakes the reading. */
    text.ptr = out->data + need - text.len;
    memmove(out->data + need - text.len, out->data, text.len);
    memcpy(out->data, prefix.ptr, prefix.len);
    memmove(out->data + prefix.len, text.ptr, drive);
    (void)lnv_url_encode_(lnv_str_slice(text, drive, text.len), LNV_URL_KEEP_SLASH, out->data + prefix.len + drive);
    out->len = need;
    out->data[need] = '\0';
    return LNV_OK;
}

#if LNV_FILE_PATH_WINDOWS_
/* "/C:", in whatever way it is written. */
static bool url_is_drive_(LnvStr path)
{
    char start[3];
    size_t len = 0u;
    (void)url_decode_(path, 0u, start, sizeof(start), &len);
    return len == 3u && url_lower_(start[1]) >= 'a' && url_lower_(start[1]) <= 'z' && start[2] == ':';
}
#endif

LnvResult lnv_url_to_file_path(LnvStr url, uint32_t flags, LnvStrBuf *out)
{
    char text[LNV_FILE_PATH_MAX_BYTES + 2u];
    LnvUrl u;
    LnvStr authority;
    size_t len = 0u;
    bool elsewhere;
    LnvResult r = url_parse_(url, &u, &authority);
    LNV_VERIFY_ARG(out != NULL);
    if ((flags & ~LNV_URL_ALLOW_NETWORK) != 0u || !url_is_apart_(url, out)) r = LNV_ERR_INVALID_ARGUMENT;
    lnv_strbuf_clear(out);
    if (r != LNV_OK) return r;
    if (!url_is_word_(u.scheme, "file")) return LNV_ERR_INVALID_ARGUMENT;
    if (authority.len != u.host.len) return LNV_ERR_UNSUPPORTED;        /* a port, a user name, brackets */
    elsewhere = u.host.len > 0u && !url_is_word_(u.host, "localhost");
#if LNV_FILE_PATH_WINDOWS_
    /* A share of this computer, which "\\localhost\share" gives: only with a drive "localhost" says nothing. */
    if (u.host.len > 0u && !url_next_is_(u.path, 1u, '/') && !url_is_drive_(u.path)) elsewhere = true;
    if (elsewhere) {
        text[len++] = '/';
        text[len++] = '/';
        if ((flags & LNV_URL_ALLOW_NETWORK) != 0u) r = url_decode_(u.host, URL_NO_SEPARATORS_, text, sizeof(text), &len);
    } else if (url_next_is_(u.path, 0u, '/')) {
        elsewhere = url_next_is_(u.path, 1u, '/');                      /* "file:////server/share", as it was written once */
        if (!elsewhere) u.path = lnv_str_slice(u.path, 1u, u.path.len); /* "/C:/a" */
    } else {
        return LNV_ERR_INVALID_ARGUMENT;                                /* "file:C:/a" */
    }
    if (elsewhere && (flags & LNV_URL_ALLOW_NETWORK) == 0u) return LNV_ERR_UNSUPPORTED;
#else
    if (elsewhere) return LNV_ERR_UNSUPPORTED;
#endif
    if (r == LNV_OK) r = url_decode_(u.path, URL_NO_SEPARATORS_, text, sizeof(text), &len);
    if (r == LNV_OK && !lnv_utf8_validate(text, len, NULL)) r = LNV_ERR_INVALID_DATA;
    if (r == LNV_OK && !lnv_file_path_is_absolute(lnv_str_make(text, len))) r = LNV_ERR_INVALID_ARGUMENT;
    if (r == LNV_OK) r = lnv_file_path_normalize(lnv_str_make(text, len), out);
#if LNV_FILE_PATH_WINDOWS_
    if (r == LNV_OK && elsewhere && out->data[0] != '/') {              /* "//?/C:/a" is a file of this computer after all */
        lnv_strbuf_clear(out);
        r = LNV_ERR_INVALID_ARGUMENT;
    }
#endif
    return r;
}
