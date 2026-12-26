/*
 * Lunivect Platform - which formats of Windows stand for which MIME types (RFC-0040 §7.3). The one table for the clipboard, for drags
 * that leave and for drags that arrive.
 * SPDX-License-Identifier: MIT
 *
 * Include <windows.h> before this. None of it needs an LnvPlatform or the platform thread.
 */
#ifndef LUNIVECT_PLATFORM_WIN32_FORMATS_H
#define LUNIVECT_PLATFORM_WIN32_FORMATS_H

#include "clip_formats.h"

LNV_EXTERN_C_BEGIN

/* How the bytes of a type are kept in a format. If there are several formats for a type, the first of these is read first. */
typedef enum LnvW32Kind_ {
    LNV_W32_TEXT_ = 1,          /* CF_UNICODETEXT: UTF-16, CRLF, NUL */
    LNV_W32_ANSI_,              /* CF_TEXT, only read */
    LNV_W32_HTML_,              /* "HTML Format" */
    LNV_W32_UTF8_,              /* text or HTML under its MIME type, only read */
    LNV_W32_BYTES_,             /* as it is */
    LNV_W32_FILES_,             /* CF_HDROP; the type is text/uri-list */
    LNV_W32_DIB_,               /* CF_DIB: BMP without its first 14 bytes */
    LNV_W32_DIBV5_              /* CF_DIBV5: the same with a head of 124 bytes */
} LnvW32Kind_;

typedef struct LnvW32Format_ {
    UINT id;
    LnvW32Kind_ kind;
} LnvW32Format_;

#define LNV_W32_FORMATS_PER_TYPE_ 2u

/* The formats in which a canonical MIME type is offered, best first; 0: Windows has no room for its name. It gives every new name a
 * number until the user logs off, so do not ask for types that are only looked for. */
uint32_t lnv_w32_formats_of_(const char *type, LnvW32Format_ out[LNV_W32_FORMATS_PER_TYPE_]);

/* The type of a format, canonical; false: it stands for none. */
bool lnv_w32_type_of_(UINT id, char out_type[LNV_TRANSFER_MAX_TYPE_LEN + 1u], LnvW32Kind_ *out_kind);

/* Among several formats for a type the one with the lowest number loses least. */
int lnv_w32_rank_(LnvW32Kind_ kind);

/* Whether two canonical types mean the same: "text/plain" and "text/plain;charset=utf-8" do. */
bool lnv_w32_same_type_(const char *a, const char *b);

/* The content of a type in memory for Windows. `conv` may be NULL without HTML and files. `out_why` (may be NULL): what is wrong.
 * LNV_ERR_UNSUPPORTED: a list that does not only name local files does not go into CF_HDROP. */
LnvResult lnv_w32_encode_(const LnvClipConv_ *conv, LnvW32Kind_ kind, const uint8_t *data, size_t size, HGLOBAL *out,
                          const char **out_why);

typedef struct LnvW32Bytes_ {
    uint8_t *data;              /* NULL if `cap` is 0 */
    size_t size, cap;           /* `cap` bytes of align 1 are allocated */
} LnvW32Bytes_;
void lnv_w32_bytes_free_(const LnvAllocator *alloc, LnvW32Bytes_ *b);

/* The other way round, from anybody. `exact`: the size that its owner has written down, SIZE_MAX if there is none. `files` (may be
 * NULL) gets the files of LNV_W32_FILES_. After an error there is nothing to free. */
LnvResult lnv_w32_decode_(const LnvClipConv_ *conv, LnvW32Kind_ kind, const LnvAllocator *alloc, HGLOBAL block, size_t exact,
                          LnvW32Bytes_ *out, LnvTransferFiles_ *files, const char **out_why);

LNV_EXTERN_C_END

#endif /* LUNIVECT_PLATFORM_WIN32_FORMATS_H */
