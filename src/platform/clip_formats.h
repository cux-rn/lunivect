/*
 * Lunivect Platform - HTML, files and bitmaps as Windows passes them between programs (RFC-0040 §7.3).
 * SPDX-License-Identifier: MIT
 *
 * Only bytes: no clipboard, no window. Compiled on every system, so that the tests and the fuzzer run everywhere.
 * What is read here comes from other programs, and nothing in it can be believed.
 */
#ifndef LUNIVECT_PLATFORM_CLIP_FORMATS_H
#define LUNIVECT_PLATFORM_CLIP_FORMATS_H

#include "../core/transfer_internal.h"

LNV_EXTERN_C_BEGIN

/* ---- "HTML Format": text/html (UTF-8) after a head that says where it begins and ends ---------------------------- */

/* Up to three parts of the block, one after the other, are the document. */
typedef struct LnvClipHtml_ {
    size_t at[3], len[3];
} LnvClipHtml_;

/* The whole document, without the comments around the fragment; only the fragment if there is no more than that, or if
 * what is around it is the empty page that browsers and lnv_clip_html_encode_ put there. LNV_ERR_INVALID_DATA: no head,
 * or no numbers in it that fit into the block. */
LnvResult lnv_clip_html_find_(const uint8_t *data, size_t size, LnvClipHtml_ *out);

/* Appends what lnv_clip_html_find_ has found: valid UTF-8 (U+FFFD for the rest) up to the first NUL.
 * LNV_ERR_LIMIT_EXCEEDED: more than LNV_TRANSFER_MAX_BYTES. */
LnvResult lnv_clip_html_decode_(const uint8_t *data, size_t size, LnvStrBuf *out);

/* Appends the block for `html`, a page or a part of one, with a NUL at the end. Decoding gives the same bytes again. */
LnvResult lnv_clip_html_encode_(const uint8_t *html, size_t size, LnvStrBuf *out);

/* ---- DROPFILES (CF_HDROP): a list of files ------------------------------------------------------------------------ */

/* Only whole, absolute paths of Windows: X:\... or \\server\share..., no \\?\ and \\.\. The rest is counted in `skipped`.
 * After an error `out` is empty. LNV_ERR_INVALID_DATA: the offset is outside of the block. */
LnvResult lnv_clip_files_decode_(const LnvAllocator *alloc, const uint8_t *data, size_t size, LnvTransferFiles_ *out);

/* Writes the block for `count` paths, which are valid UTF-8; '/' becomes '\'. `out` NULL: only measures. */
LnvResult lnv_clip_files_encode_(const char *const *paths, uint32_t count, uint8_t *out, size_t cap, size_t *out_size);

/* ---- Bitmaps ------------------------------------------------------------------------------------------------------ */

/* The sizes of the head of a DIB (CF_DIB, CF_DIBV5), and of the head with masks and colors. `out_why` says what is wrong. */
LnvResult lnv_clip_dib_prefix_(const uint8_t *dib, size_t size, uint32_t *out_head, size_t *out_prefix, const char **out_why);

/* The same for image/bmp, which has 14 more bytes before the DIB, and where its pixels begin. Any `out` may be NULL. */
LnvResult lnv_clip_bmp_inspect_(const uint8_t *bmp, size_t size, uint32_t *out_head, size_t *out_prefix, size_t *out_pixels,
                                const char **out_why);

/* Only programs that can have HTML or files on the clipboard or in a drag contain what is for them: the functions that
 * take a MIME type put this into LnvPlatform. Copying and pasting text does not need it. */
typedef struct LnvClipConv_ {
    LnvResult (*html_decode)(const uint8_t *data, size_t size, LnvStrBuf *out);
    LnvResult (*html_encode)(const uint8_t *html, size_t size, LnvStrBuf *out);
    LnvResult (*files_decode)(const LnvAllocator *alloc, const uint8_t *data, size_t size, LnvTransferFiles_ *out);
    LnvResult (*files_encode)(const char *const *paths, uint32_t count, uint8_t *out, size_t cap, size_t *out_size);
    LnvResult (*list_decode)(const LnvAllocator *alloc, const uint8_t *data, size_t size, bool own, LnvTransferFiles_ *out);
    LnvResult (*list_encode)(const char *const *paths, uint32_t count, size_t max_bytes, char *out_buf, size_t out_cap,
                             size_t *out_len);
} LnvClipConv_;
const LnvClipConv_ *lnv_clip_conv_(void);

/* Where files are written in another way than as a list of URLs. */
#if defined(_WIN32) || (defined(__APPLE__) && defined(LNV_PLATFORM_HAS_SDL3))
#  define LNV_CLIP_HAS_CONV_ 1
#endif

LNV_EXTERN_C_END

#endif /* LUNIVECT_PLATFORM_CLIP_FORMATS_H */
