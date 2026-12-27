/*
 * Lunivect Core - lists of files as "text/uri-list" (RFC 2483), shared by Platform and UI (RFC-0040 §3.1).
 * SPDX-License-Identifier: MIT
 *
 * Internal header: never included in a public one.
 */
#ifndef LUNIVECT_CORE_TRANSFER_INTERNAL_H
#define LUNIVECT_CORE_TRANSFER_INTERNAL_H

#include "lunivect/core.h"

LNV_EXTERN_C_BEGIN

#define LNV_TRANSFER_MAX_PATH_BYTES_ 4096u                  /* one path */
#define LNV_TRANSFER_MAX_FILE_BYTES_ (16u * 1024u * 1024u)  /* all paths of a list */

/* A POSIX path from the root, a drive with a slash, or a UNC path. */
bool lnv_transfer_is_abs_path_(const char *path, size_t len);

/* Writes `count` absolute paths as file: URLs, each followed by CRLF, and a NUL. `out_buf` NULL: only measures. */
LnvResult lnv_transfer_encode_uri_list_(const char *const *paths, uint32_t count, size_t max_bytes,
                                        char *out_buf, size_t out_cap, size_t *out_len);

typedef struct LnvTransferFiles_ {
    const char *const *paths;    /* absolute, valid UTF-8, in `block`; NULL without files */
    uint32_t count;
    uint32_t skipped;            /* lines that are not local files or cannot be named */
    void *block;
    size_t block_size;
} LnvTransferFiles_;

/* Reads a list from anybody: ends at the first NUL, ignores comments, and counts what it cannot use. After an error
 * `out` is empty. LNV_ERR_LIMIT_EXCEEDED: more than LNV_TRANSFER_MAX_FILES or _MAX_FILE_BYTES_.
 * `own`: this program has made the list itself. Then "file://server/share/a" is \\server\share\a on Windows, as
 * lnv_transfer_encode_uri_list_ writes it. From another program nothing with the name of a computer is taken
 * (RFC-0040 §10): Windows logs on to that computer when such a path is opened. */
LnvResult lnv_transfer_decode_uri_list_(const LnvAllocator *alloc, const uint8_t *data, size_t size, bool own,
                                        LnvTransferFiles_ *out);
void lnv_transfer_files_free_(const LnvAllocator *alloc, LnvTransferFiles_ *files);

/* Whether Windows lets a file be called like that. A ':' that does not follow the drive names a stream of the file ("a.txt:x"), which
 * its size and its other content say nothing about. */
bool lnv_transfer_is_windows_name_(const char *path, size_t n);

/* Validates and canonicalizes a MIME type per RFC-0026 §3.1 (type/subtype lowercased,
 * optional ";[ ]key=value" parameters with key lowercased and single space after ';' stripped). */
bool lnv_transfer_mime_canonicalize_(const char *mime, char out[LNV_TRANSFER_MAX_TYPE_LEN + 1u], size_t *out_len);

/* Whether sanitizing `len` bytes of `s` with lnv_utf8_sanitize fits within `max_bytes` (zero allocations). */
bool lnv_transfer_utf8_sanitized_fits_(const uint8_t *s, size_t len, size_t max_bytes, size_t *out_len);

LNV_EXTERN_C_END

#endif /* LUNIVECT_CORE_TRANSFER_INTERNAL_H */
