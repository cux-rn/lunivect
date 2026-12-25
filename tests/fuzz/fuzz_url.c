/*
 * Fuzz target: lnv_url_* (file: addresses with the rules of Windows and with those of the other systems).
 * SPDX-License-Identifier: MIT
 *
 * Input: up to two texts, separated by '\n'. Invariants checked (abort on violation):
 *   - the parts of an address lie in the text in their order, with nothing but the characters between them that belong there,
 *     and put together they are the same address again;
 *   - what resolving makes can be taken apart, has a scheme, the host of one of the two addresses or none, and stays the same when
 *     nothing is resolved on it;
 *   - encoding only makes characters that may be anywhere in an address, and decoding gives the text back;
 *   - a path that comes out of an address is absolute, normalized and valid UTF-8, on another computer only when that is allowed,
 *     and gives an address that leads back to it;
 *   - what is refused leaves nothing behind.
 */
#include "../unit/url_rules.h"

#include "lunivect/core.h"

#include <stdlib.h>
#include <string.h>

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

#define ENSURE(condition) do { if (!(condition)) abort(); } while (0)

/* A copy of its own, so that the sanitizer sees a read behind it. */
static LnvStr copy_of(const uint8_t *data, size_t size)
{
    char *const text = (char *)malloc(size > 0u ? size : 1u);
    ENSURE(text != NULL);
    if (size > 0u) memcpy(text, data, size);
    return lnv_str_make(text, size);
}

static void put(LnvStrBuf *out, LnvStr text) { ENSURE(lnv_strbuf_append(out, text) == LNV_OK); }

static void check_parts(LnvStr text, const LnvUrl *u, LnvStrBuf *again)
{
    const LnvStr parts[6] = {u->scheme, u->userinfo, u->host, u->path, u->query, u->fragment};
    const char *const host_end = u->host.ptr + u->host.len + ((u->flags & LNV_URL_HOST_IPV6) != 0u ? 1u : 0u);
    const char *at = text.ptr;
    LnvUrl v;
    size_t i;
    for (i = 0u; i < 6u; ++i) {
        ENSURE(parts[i].ptr >= at && parts[i].ptr + parts[i].len <= text.ptr + text.len);
        at = parts[i].ptr + parts[i].len;
    }
    lnv_strbuf_clear(again);
    put(again, u->scheme);
    if (u->scheme.len > 0u) put(again, LNV_STR(":"));
    if ((u->flags & LNV_URL_HAS_AUTHORITY) != 0u) put(again, LNV_STR("//"));
    else ENSURE(u->host.len == 0u && (u->flags & (LNV_URL_HAS_USERINFO | LNV_URL_HAS_PORT | LNV_URL_HOST_IPV6 | LNV_URL_HOST_UNICODE)) == 0u);
    put(again, u->userinfo);
    if ((u->flags & LNV_URL_HAS_USERINFO) != 0u) put(again, LNV_STR("@"));
    else ENSURE(u->userinfo.len == 0u);
    if ((u->flags & LNV_URL_HOST_IPV6) != 0u) put(again, LNV_STR("["));
    put(again, u->host);
    if ((u->flags & LNV_URL_HOST_IPV6) != 0u) put(again, LNV_STR("]"));
    ENSURE(host_end <= u->path.ptr && ((u->flags & LNV_URL_HAS_PORT) != 0u ? u->path.ptr - host_end > 1 && host_end[0] == ':' : u->port == 0u && u->path.ptr - host_end <= 1));
    put(again, lnv_str_make(host_end, (size_t)(u->path.ptr - host_end)));
    put(again, u->path);
    if ((u->flags & LNV_URL_HAS_QUERY) != 0u) put(again, LNV_STR("?"));
    else ENSURE(u->query.len == 0u);
    put(again, u->query);
    if ((u->flags & LNV_URL_HAS_FRAGMENT) != 0u) put(again, LNV_STR("#"));
    else ENSURE(u->fragment.len == 0u);
    put(again, u->fragment);
    ENSURE(lnv_str_eq(lnv_strbuf_view(again), text));
    ENSURE(lnv_url_parse(lnv_strbuf_view(again), &v) == LNV_OK && v.flags == u->flags && v.port == u->port && lnv_str_eq(v.path, u->path));
}

static void check_params(LnvStr query)
{
    LnvStr rest = query, name, value;
    const char *at = query.ptr;
    while (lnv_url_next_param(&rest, &name, &value)) {
        ENSURE(name.ptr >= at && value.ptr >= name.ptr + name.len && value.ptr + value.len <= query.ptr + query.len);
        ENSURE(lnv_str_find_char(name, '&') == SIZE_MAX && lnv_str_find_char(name, '=') == SIZE_MAX && lnv_str_find_char(value, '&') == SIZE_MAX);
        at = value.ptr + value.len;
    }
    ENSURE(rest.len == 0u);
}

static void check_resolve(LnvStr base, const LnvUrl *b, LnvStr reference, const LnvUrl *u, LnvStrBuf *out, LnvStrBuf *again)
{
    const LnvUrlFlags host = LNV_URL_HAS_AUTHORITY | LNV_URL_HAS_USERINFO | LNV_URL_HAS_PORT | LNV_URL_HOST_IPV6 | LNV_URL_HOST_UNICODE;
    const LnvUrl *const side = u->scheme.len > 0u || (u->flags & LNV_URL_HAS_AUTHORITY) != 0u ? u : b;
    LnvUrl v;
    LnvStr same;
    const LnvResult r = lnv_url_resolve(base, reference, out);
    if (b->scheme.len == 0u) {
        ENSURE(r == LNV_ERR_INVALID_ARGUMENT && out->len == 0u);
        return;
    }
    ENSURE(r == LNV_OK && lnv_url_parse(lnv_strbuf_view(out), &v) == LNV_OK && v.scheme.len > 0u);
    ENSURE(((v.flags ^ side->flags) & host) == 0u && v.port == side->port && lnv_str_eq(v.host, side->host) && lnv_str_eq(v.userinfo, side->userinfo));
    ENSURE(lnv_url_resolve(lnv_strbuf_view(out), LNV_STR(""), again) == LNV_OK);
    same = lnv_strbuf_view(out);
    if ((v.flags & LNV_URL_HAS_FRAGMENT) != 0u) same.len -= v.fragment.len + 1u;
    ENSURE(lnv_str_eq(lnv_strbuf_view(again), same));
}

static void check_encoding(LnvStr text, LnvStrBuf *out, LnvStrBuf *back)
{
    const bool fine = lnv_utf8_validate(text.ptr, text.len, NULL) && lnv_str_find_char(text, '\0') == SIZE_MAX;
    LnvUrl u;
    size_t i;
    lnv_strbuf_clear(out);
    ENSURE(lnv_url_append_encoded(out, text, 0u) == LNV_OK && lnv_str_find_char(lnv_strbuf_view(out), '/') == SIZE_MAX);
    for (i = 0u; i < out->len; ++i) {
        const char c = out->data[i];
        ENSURE((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '-' || c == '.' || c == '_' || c == '~' || c == '%');
    }
    ENSURE(lnv_url_parse(lnv_strbuf_view(out), &u) == LNV_OK && u.flags == 0u && u.path.len == out->len);
    if (fine) ENSURE(lnv_url_decode(lnv_strbuf_view(out), LNV_URL_PLUS_IS_SPACE, back) == LNV_OK && lnv_str_eq(lnv_strbuf_view(back), text));
    else ENSURE(lnv_url_decode(lnv_strbuf_view(out), 0u, back) == LNV_ERR_INVALID_DATA && back->len == 0u);
    if (lnv_url_decode(text, 0u, back) == LNV_OK) {
        ENSURE(back->len <= text.len && lnv_utf8_validate(back->data, back->len, NULL) && lnv_str_find_char(lnv_strbuf_view(back), '\0') == SIZE_MAX);
    } else {
        ENSURE(back->len == 0u);
    }
}

/* `path` came out of an address, or is the text itself. */
static void check_path(const UrlRules *r, LnvStr path, bool from_address, LnvStrBuf *url, LnvStrBuf *normal, LnvStrBuf *back)
{
    const bool fine = r->paths->normalize(path, normal) == LNV_OK && r->paths->is_absolute(path);
    if (from_address) ENSURE(fine && lnv_str_eq(lnv_strbuf_view(normal), path));
    if (r->from_file_path(path, url) != LNV_OK) {
        ENSURE(!fine && url->len == 0u);
        return;
    }
    ENSURE(fine && r->to_file_path(lnv_strbuf_view(url), LNV_URL_ALLOW_NETWORK, back) == LNV_OK && lnv_str_eq(lnv_strbuf_view(back), lnv_strbuf_view(normal)));
}

static void check_file(const UrlRules *r, LnvStr text, LnvStrBuf *url, LnvStrBuf *path, LnvStrBuf *normal, LnvStrBuf *back)
{
    const LnvResult alone = r->to_file_path(text, 0u, path);
    LnvUrl u;
    if (alone == LNV_OK) {
        ENSURE(!r->paths->windows || path->data[0] != '/');     /* never another computer */
        check_path(r, lnv_strbuf_view(path), true, url, normal, back);
        ENSURE(lnv_url_parse(lnv_strbuf_view(url), &u) == LNV_OK && u.host.len == 0u);
    } else {
        ENSURE(path->len == 0u);
    }
    if (r->to_file_path(text, LNV_URL_ALLOW_NETWORK, path) == LNV_OK) {
        ENSURE(alone == LNV_OK || (alone == LNV_ERR_UNSUPPORTED && r->paths->windows && path->data[0] == '/' && path->data[1] == '/'));
        check_path(r, lnv_strbuf_view(path), true, url, normal, back);
    } else {
        ENSURE(alone != LNV_OK && path->len == 0u);
    }
    check_path(r, text, false, url, normal, back);
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    LnvStrBuf a, b, c, d;
    LnvStr text[2];
    LnvUrl url[2];
    LnvResult r[2];
    size_t split = 0u, i;
    if (size > 65536u) return 0;
    while (split < size && data[split] != '\n') ++split;
    text[0] = copy_of(data, split);
    text[1] = split < size ? copy_of(data + split + 1u, size - split - 1u) : copy_of(data, 0u);
    lnv_strbuf_init(&a, NULL);
    lnv_strbuf_init(&b, NULL);
    lnv_strbuf_init(&c, NULL);
    lnv_strbuf_init(&d, NULL);
    for (i = 0u; i < 2u; ++i) {
        r[i] = lnv_url_parse(text[i], &url[i]);
        if (r[i] == LNV_OK) {
            check_parts(text[i], &url[i], &a);
            check_params(url[i].query);
        } else {
            ENSURE(r[i] == LNV_ERR_PARSE && url[i].flags == 0u && url[i].path.ptr == NULL);
        }
        check_params(text[i]);
        check_encoding(text[i], &a, &b);
        check_file(&url_rules_windows, text[i], &a, &b, &c, &d);
        check_file(&url_rules_posix, text[i], &a, &b, &c, &d);
    }
    if (r[0] == LNV_OK && r[1] == LNV_OK) check_resolve(text[0], &url[0], text[1], &url[1], &a, &b);
    else ENSURE(lnv_url_resolve(text[0], text[1], &a) != LNV_OK && a.len == 0u);
    lnv_strbuf_destroy(&a);
    lnv_strbuf_destroy(&b);
    lnv_strbuf_destroy(&c);
    lnv_strbuf_destroy(&d);
    free((void *)(uintptr_t)text[0].ptr);
    free((void *)(uintptr_t)text[1].ptr);
    return 0;
}
