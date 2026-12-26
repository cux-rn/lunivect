/*
 * Lunivect Platform - what the files of the Win32 clipboard share (RFC-0026 §3, RFC-0040 §7).
 * SPDX-License-Identifier: MIT
 *
 * Include <windows.h> before this.
 */
#ifndef LUNIVECT_PLATFORM_CLIPBOARD_WIN32_H
#define LUNIVECT_PLATFORM_CLIPBOARD_WIN32_H

#include "platform_internal.h"
#include "win32_formats.h"

LNV_EXTERN_C_BEGIN

/* The window that owns the clipboard after we have written to it. NULL: Windows gives us none. */
HWND lnv_win32_clip_ensure_hwnd_(LnvPlatform *p);

#define LNV_WIN32_CLIP_TRIES_  12u
#define LNV_WIN32_CLIP_TRY_MS_ 5u               /* from one try to the next */
#define LNV_WIN32_CLIP_READING_MS_ 1000u        /* so long whoever reads what we offer may go on with that */
/* Open the clipboard for that window. LNV_ERR_BUSY, LNV_ERR_IO. */
LnvResult lnv_win32_clip_open_(LnvPlatform *p, uint32_t tries, const char *fn);

#define LNV_WIN32_CLIP_FLAG_EMPTY_PLACE_ 1u     /* the block has one byte, the content has none */
#define LNV_WIN32_CLIP_FLAG_DIBV5_       2u

/* The size of a content: a block of Windows cannot be empty, and is larger than asked for on some versions. */
typedef struct LnvWin32ClipLength_ {
    const char *type;                           /* canonical */
    uint64_t size;
    uint16_t flags;
} LnvWin32ClipLength_;
/* These sizes for the clipboard, in our own format `*out_fmt`; NULL: out of memory. */
HGLOBAL lnv_win32_clip_lengths_(const LnvWin32ClipLength_ *lengths, uint32_t count, UINT *out_fmt);

/* Reads from the open clipboard, on any thread. `want` is a canonical type, or ends in "/" and "*": the first of these. `out_type` (may
 * be NULL) gets the type that it is. LNV_ERR_NOT_FOUND, LNV_ERR_TIMEOUT, LNV_ERR_IO, and what lnv_w32_decode_ returns. */
LnvResult lnv_win32_clip_read_(const LnvClipConv_ *conv, const LnvAllocator *alloc, const char *want,
                               char out_type[LNV_CLIPBOARD_MAX_MIME_LEN + 1u], LnvW32Bytes_ *out, const char **out_why);

LNV_EXTERN_C_END

#endif /* LUNIVECT_PLATFORM_CLIPBOARD_WIN32_H */
