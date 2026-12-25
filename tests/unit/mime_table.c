/*
 * Lunivect Core - tests: the tables in src/core/mime.c are in order.
 * SPDX-License-Identifier: MIT
 */
#define lnv_mime_from_name mime_table_from_name
#define lnv_mime_from_data mime_table_from_data
#define lnv_mime_detect mime_table_detect
#include "../../src/core/mime.c"

#include <stdio.h>

const char *mime_table_problem(void);
unsigned mime_table_extensions(void);

unsigned mime_table_extensions(void) { return (unsigned)LNV_ARRAY_COUNT(mime_extensions_); }

/* The start of the name of a type, not some place in the middle. */
static bool is_type(uint16_t type) { return type > 0u && type < sizeof(mime_names_) && ((const char *)&mime_names_)[type - 1u] == '\0'; }

const char *mime_table_problem(void)
{
    static char text[96];
    size_t i, k;
    for (i = 0u; i < LNV_ARRAY_COUNT(mime_extensions_); ++i) {
        const MimeExtension_ *const e = &mime_extensions_[i];
        if (!is_type(e->type) || (i > 0u && memcmp(e[-1].text, e->text, sizeof(e->text)) >= 0)) {
            (void)snprintf(text, sizeof(text), "extension %u, \"%.5s\"", (unsigned)i, e->text);
            return text;
        }
    }
    for (i = 0u; i < LNV_ARRAY_COUNT(mime_headers_); ++i) {
        const MimeHeader_ *const h = &mime_headers_[i];
        /* None hides one that comes later. */
        for (k = 0u; k < i && (mime_headers_[k].at != h->at || memcmp(mime_headers_[k].bytes, h->bytes, mime_headers_[k].count) != 0); ++k) {}
        if (is_type(h->type) && k == i && h->count > 2u && h->count <= sizeof(h->bytes) && h->at + h->count <= LNV_MIME_SNIFF_BYTES) continue;
        (void)snprintf(text, sizeof(text), "header %u, \"%.8s\"", (unsigned)i, h->bytes);
        return text;
    }
    return NULL;
}
