/*
 * lnvl-widgets - the widgets of an application, read from a file of lnv_layout_schema_write_json or from one of the form of
 * metadata/widgets (RFC-0043 §9.4). The files are untrusted: 8 MiB, 4096 widgets, 65535 properties.
 * SPDX-License-Identifier: MIT
 */
#ifndef LNVL_WIDGETS_JSON_H
#define LNVL_WIDGETS_JSON_H

#include "lnvl_schema.h"

LNV_EXTERN_C_BEGIN

#define LNVL_WIDGETS_MAX_FILE_BYTES (8u * 1024u * 1024u)
#define LNVL_WIDGETS_ERROR_BYTES    1024u  /* enough for `out_error` */

/* Put the widgets of one file behind those in `io_schema`. A base class has to be built in, or before the widget: in the same
 * file or in one that was added before. If anything is wrong, `io_schema` is as before, and `out_error` says what it is, in one
 * line that begins with `file` and, where there is one, the number of the line: "ui/widgets.json:12: ...".
 * LNV_OK, LNV_ERR_PARSE (no JSON), LNV_ERR_INVALID_DATA, LNV_ERR_UNSUPPORTED (a later format), LNV_ERR_LIMIT_EXCEEDED,
 * LNV_ERR_OUT_OF_MEMORY. */
LnvResult lnvl_widgets_add_json(LnvlAppSchema *io_schema, const char *file, const char *json, size_t len, char *out_error,
                                size_t error_cap);

/* Read `path` and do that. Also LNV_ERR_IO. */
LnvResult lnvl_widgets_add_file(LnvlAppSchema *io_schema, const char *path, char *out_error, size_t error_cap);

/* Text with names from a file, before it goes to a terminal: a '?' for each control character, so that it is one line and says
 * nothing to the terminal. `utf8`: also for U+0080 to U+009F; false for paths, which can be in another encoding, where these bytes
 * are a letter. `out_error` has been through it. */
void lnvl_one_line(char *text, bool utf8);

LNV_EXTERN_C_END

#endif /* LNVL_WIDGETS_JSON_H */
