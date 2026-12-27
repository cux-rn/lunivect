/*
 * Lunivect Core - what kind of file this is: MIME types by name and by contents (design: RFC-0039 section 7, which has the
 * complete table).
 * SPDX-License-Identifier: MIT
 *
 * For icons, filters and choosing a reader. Not a safety check: the reader still has to validate the file. The table is a part
 * of the program, so the answer is the same on every computer; the types that the user has set up in the system are not asked.
 * Names of types are those registered with IANA, otherwise those of the shared-mime-info database (freedesktop.org). To ask
 * for a group, compare the start: strncmp(mime, "image/", 6) == 0.
 * @stability experimental
 */
#ifndef LUNIVECT_CORE_MIME_H
#define LUNIVECT_CORE_MIME_H

#include "lunivect/core/text.h"

LNV_EXTERN_C_BEGIN

#define LNV_MIME_SNIFF_BYTES 512u   /* the start of a file that these functions can make use of; what is behind it is not read */

/**
 * By the extension of a file name or path (lnv_file_path_extension), without regard to case: "a.JPG" -> "image/jpeg". Opens
 * nothing, so it is the one for long lists.
 * @thread any-thread
 * @return A MIME type, or NULL if the extension is not in the table.
 * @ownership Borrows `name`; the result has static storage.
 * @stability experimental
 */
LNV_API const char *lnv_mime_from_name(LnvStr name);

/**
 * By the first bytes; pass LNV_MIME_SNIFF_BYTES, or the whole file if it is shorter. Text is "text/plain" in any encoding
 * without binary bytes (C0 control characters other than tab, line ends, form feed and escape), also UTF-16 with a byte order
 * mark. Not told apart here, because the start does not say it: HTML, XML, scripts and other kinds of text; MP3 without a tag
 * in front (NULL).
 * @thread any-thread
 * @return A MIME type, or NULL for unknown binary data and for no data.
 * @ownership Borrows `data`; the result has static storage.
 * @stability experimental
 */
LNV_API const char *lnv_mime_from_data(const void *data, size_t size);

/**
 * By both. The contents decide; the name only picks the exact type where the contents cannot tell (a .docx is a ZIP file, JSON
 * is text, audio and video share the MP4 container, the start of an MP3 file is hardly to be told from noise). A file whose
 * contents contradict its name gets the type of its contents: "photo.png" with JPEG data is "image/jpeg", with unknown data
 * NULL. An empty file gets the type of its name.
 * @thread any-thread
 * @param data As for lnv_mime_from_data.
 * @return A MIME type or NULL.
 * @ownership Borrows both; the result has static storage.
 * @stability experimental
 */
LNV_API const char *lnv_mime_detect(LnvStr name, const void *data, size_t size);

LNV_EXTERN_C_END

#endif /* LUNIVECT_CORE_MIME_H */
