/*
 * Lunivect Core - URLs: taking them apart, relative references, percent-encoding, file: addresses (design: RFC-0039
 * section 6).
 * SPDX-License-Identifier: MIT
 *
 * RFC 3986 with two additions, because people paste addresses as browsers show them: characters outside ASCII, and in the
 * path, the query and the fragment also  [ ] { } | ^ `  ("https://a/?id[]=1"). In front of the path nothing is added.
 *
 * Browsers find another host in some of these texts. They do not mind how many '/' are in front of it: "https:/a.com" and
 * "https:///a.com" lead to a.com, and have no host here. They read numbers as an address: "http://0x7f.1/" and
 * "http://2130706433/" lead to 127.0.0.1. And they decode the host, see LNV_URL_HOST_UNICODE. So before you open an address
 * that comes from outside, compare its host, or show it as a proof of where the address leads:
 *   - compare the scheme with those that you expect;
 *   - refuse "http" and "https" without a host (host.len == 0);
 *   - be careful when LNV_URL_HOST_UNICODE is set.
 * Nothing here uses the network or the disk.
 * @stability experimental
 */
#ifndef LUNIVECT_CORE_URL_H
#define LUNIVECT_CORE_URL_H

#include "lunivect/core/text.h"

LNV_EXTERN_C_BEGIN

#define LNV_URL_MAX_BYTES (1024u * 1024u)

typedef uint32_t LnvUrlFlags;
#define LNV_URL_HAS_AUTHORITY 0x01u   /* "//" was there, even if the host is empty (file:///a) */
#define LNV_URL_HAS_USERINFO  0x02u
#define LNV_URL_HAS_PORT      0x04u   /* `port` is a number; "host:" has none */
#define LNV_URL_HAS_QUERY     0x08u   /* "a?" has an empty query, "a" has none */
#define LNV_URL_HAS_FRAGMENT  0x10u
#define LNV_URL_HOST_IPV6     0x20u   /* `host` was in brackets, which are not part of it; not checked any further */
/*
 * `host` is not plain ASCII: it has letters outside ASCII, or %XX. The name that a browser goes to is another text then: it
 * decodes "%65vil.com" to "evil.com", and a Cyrillic letter can look like "a". So do not compare such a host with a list of
 * names, and be careful with showing it.
 */
#define LNV_URL_HOST_UNICODE  0x40u

/** The parts of a URL, as they are in the text: not decoded. A part that is not there is empty. */
typedef struct LnvUrl {
    LnvUrlFlags flags;
    LnvStr scheme;       /* without ':'; empty: a relative reference */
    LnvStr userinfo;     /* without '@' */
    LnvStr host;
    LnvStr path;
    LnvStr query;        /* without '?' */
    LnvStr fragment;     /* without '#' */
    uint16_t port;       /* 0 without LNV_URL_HAS_PORT; the usual port of a scheme is not filled in */
} LnvUrl;

/**
 * Split a URL or a relative reference ("../a?b"; "" is one, too). Nothing is decoded or changed.
 * Errors are, among others: spaces, ASCII control characters, '\', '"', '<' and '>', '%' without two hex digits, a second '@' in
 * front of the path, a port above 65535. Browsers take '\' for '/', so they would find another host in "https://a\@b/".
 * "C:/music" is a valid URL with the scheme "C": when a text can be a path or a URL, test for a path first
 * (lnv_file_path_is_absolute).
 * @thread any-thread
 * @return LNV_OK, LNV_ERR_PARSE, LNV_ERR_LIMIT_EXCEEDED (longer than LNV_URL_MAX_BYTES), LNV_ERR_INVALID_ARGUMENT. After a
 *         failure all of `*out_url` is zero.
 * @ownership The parts are borrowed from `text`.
 * @stability experimental
 */
LNV_MUST_CHECK LNV_API LnvResult lnv_url_parse(LnvStr text, LnvUrl *out_url);

/** Compare the scheme without regard to case: lnv_url_scheme_is(&u, "https"). @thread any-thread @ownership Borrows both. @return true if equal. @stability experimental */
LNV_API bool lnv_url_scheme_is(const LnvUrl *url, const char *scheme);

/**
 * The address that `reference` means on the page `base` (RFC 3986 section 5.2, strict): ("http://a/b/c?x", "../g") ->
 * "http://a/g". "." and ".." are taken out of the path, but not "%2E". A `base` that is a folder has to end with '/'.
 * Where the path would begin with "//" and there is no host, "/." is put in front: ("a:/b", "..//c") -> "a:/.//c", because
 * in "a://c" the name "c" would be a host.
 * @thread any-thread
 * @param base Must have a scheme.
 * @return LNV_OK, LNV_ERR_PARSE, LNV_ERR_INVALID_ARGUMENT (`base` has no scheme), LNV_ERR_LIMIT_EXCEEDED (also if the result is
 *         longer than LNV_URL_MAX_BYTES), LNV_ERR_OUT_OF_MEMORY.
 * @ownership Replaces the content of `out`; on failure it is empty. Neither text may be a part of `out`.
 * @stability experimental
 */
LNV_API LnvResult lnv_url_resolve(LnvStr base, LnvStr reference, LnvStrBuf *out);

#define LNV_URL_KEEP_SLASH    0x1u   /* lnv_url_append_encoded: leave '/' as it is, for a whole path */
#define LNV_URL_PLUS_IS_SPACE 0x2u   /* lnv_url_decode: '+' means a space, as in the query of a web form */
#define LNV_URL_ALLOW_NETWORK 0x4u   /* lnv_url_to_file_path: also shares of other computers */

/**
 * Append `text` to `out` with every byte but A-Z a-z 0-9 - . _ ~ written as %XX. Good for any part of a URL.
 * @thread owner-thread (`out` is unsynchronized)
 * @param text  Any bytes. Must not be a part of `out`.
 * @param flags 0 or LNV_URL_KEEP_SLASH.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_OUT_OF_MEMORY, LNV_ERR_OVERFLOW; on failure `out` is unchanged.
 * @ownership Borrows `text`, appends to `out`.
 * @stability experimental
 */
LNV_API LnvResult lnv_url_append_encoded(LnvStrBuf *out, LnvStr text, uint32_t flags);

/**
 * Replace %XX by the byte it stands for. Split a URL first and decode the parts: afterwards nobody can tell a '/' or '&'
 * that belongs to a name from one that separates.
 * @thread any-thread
 * @param flags 0 or LNV_URL_PLUS_IS_SPACE.
 * @return LNV_OK, LNV_ERR_PARSE ('%' without two hex digits), LNV_ERR_INVALID_DATA (the result is not valid UTF-8 or contains
 *         U+0000), LNV_ERR_INVALID_ARGUMENT, LNV_ERR_OUT_OF_MEMORY.
 * @ownership Replaces the content of `out`; on failure it is empty. `text` must not be a part of `out`.
 * @stability experimental
 */
LNV_API LnvResult lnv_url_decode(LnvStr text, uint32_t flags, LnvStrBuf *out);

/**
 * Take the next "name=value" off the front of `*query`, not decoded: "a=1&b" gives ("a", "1"), then ("b", ""). Empty
 * places are left out: "&&a&" has one parameter. The first '=' separates: "a=b=c" is ("a", "b=c").
 * @thread any-thread
 * @return false when there is no more; then all three are empty.
 * @ownership The parts are borrowed from `*query`.
 * @stability experimental
 */
LNV_API bool lnv_url_next_param(LnvStr *query, LnvStr *out_name, LnvStr *out_value);

/**
 * "C:/a b.txt" -> "file:///C:/a%20b.txt"; "//server/share/x" -> "file://server/share/x"; "/a" -> "file:///a".
 * The path is normalized as lnv_file_path_normalize does ("\\?\C:\a\..\b" -> "file:///C:/b"), but '/' at the end stays: a
 * folder needs it to be the `base` of lnv_url_resolve.
 * @thread any-thread
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT (not absolute, or refused by lnv_file_path_normalize: invalid UTF-8, U+0000, on
 *         Windows a device or ':' in a name), LNV_ERR_LIMIT_EXCEEDED (longer than LNV_FILE_PATH_MAX_BYTES),
 *         LNV_ERR_OUT_OF_MEMORY.
 * @ownership Replaces the content of `out`; on failure it is empty. `path` must not be a part of `out`.
 * @stability experimental
 */
LNV_API LnvResult lnv_url_from_file_path(LnvStr path, LnvStrBuf *out);

/**
 * The path that a file: address means, normalized: with '/' only, without "." and "..", and without '/' at the end. So there
 * and back again gives what lnv_file_path_normalize makes of a path. The query and the fragment are ignored. The host may be
 * missing, empty or "localhost", in capitals or not.
 * Windows: another host is a network share ("file://server/share/x" and the older "file:////server/share/x" are
 * "//server/share/x"). "localhost" is no host in front of a drive ("file://localhost/C:/x" is "C:/x"), and otherwise the
 * share of this computer that "//localhost/share/x" is. To open a file of a share sends the sign-in of the user to that
 * server, so all shares are refused unless `flags` has LNV_URL_ALLOW_NETWORK; do not set it for addresses that come from a
 * document.
 * The result can be any file of this computer, on Windows also the name of a device ("file:///C:/NUL"): whether the address
 * may be used at all is for the caller to decide.
 * @thread any-thread
 * @param flags 0 or LNV_URL_ALLOW_NETWORK, which changes nothing on other systems than Windows.
 * @return LNV_OK, LNV_ERR_PARSE, LNV_ERR_INVALID_ARGUMENT (not a file: URL, or the path is not absolute or refused by
 *         lnv_file_path_normalize), LNV_ERR_UNSUPPORTED (another host, on Windows only without
 *         LNV_URL_ALLOW_NETWORK; a port or a user name), LNV_ERR_INVALID_DATA (an encoded '/', on Windows also '\'; U+0000
 *         or invalid UTF-8 after decoding), LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_OUT_OF_MEMORY.
 * @ownership Replaces the content of `out`; on failure it is empty. `url` must not be a part of `out`.
 * @stability experimental
 */
LNV_API LnvResult lnv_url_to_file_path(LnvStr url, uint32_t flags, LnvStrBuf *out);

LNV_EXTERN_C_END

#endif /* LUNIVECT_CORE_URL_H */
