/*
 * Lunivect Core - percent-encoding for the lists of files of dragging and the clipboard, too (RFC-0039 section 6.4).
 * SPDX-License-Identifier: MIT
 *
 * Internal header: never included in a public one.
 */
#ifndef LUNIVECT_SRC_CORE_URL_INTERNAL_H
#define LUNIVECT_SRC_CORE_URL_INTERNAL_H

#include "lunivect/core/url.h"

LNV_EXTERN_C_BEGIN

#define LNV_URL_BACKSLASH_IS_SLASH_ 0x10000u    /* with LNV_URL_KEEP_SLASH: write '\' as '/' */

/* Writes the encoded text to `out`, or only counts if that is NULL. Not more than three times `text.len`, which the caller has
 * to check for overflow; no NUL. */
size_t lnv_url_encode_(LnvStr text, uint32_t flags, char *out);

/* The byte that the two hex digits at the start of `text` stand for, or -1. */
int lnv_url_hex_byte_(const char *text, size_t len);

LNV_EXTERN_C_END

#endif /* LUNIVECT_SRC_CORE_URL_INTERNAL_H */
