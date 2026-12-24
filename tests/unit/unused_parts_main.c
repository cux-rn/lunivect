/*
 * A program that uses next to nothing of Core. core.unused_parts looks into its link map: what a program does not use must
 * not be in it (RFC-0039 section 10). With LNV_TEST_USE_ALL_PARTS it uses them, which proves that the check can see them.
 * SPDX-License-Identifier: MIT
 */
#include "lunivect/core.h"

int main(int argc, char **argv)
{
    int r = lnv_version() == 0u;
#if defined(LNV_TEST_USE_ALL_PARTS)
    LnvJsonDoc *doc = NULL;
    LnvStrBuf text;
    LnvJsonWriter w;
    r += (int)lnv_json_parse(NULL, argv[0], argc > 0 ? 1u : 0u, NULL, &doc, NULL);
    lnv_json_doc_destroy(doc);
    lnv_strbuf_init(&text, NULL);
    r += (int)lnv_json_writer_init(&w, &text, 0u);
    r += (int)lnv_json_write_null(&w);
    r += (int)lnv_json_writer_finish(&w);
    lnv_strbuf_destroy(&text);
#else
    LNV_UNUSED(argc);
    LNV_UNUSED(argv);
#endif
    return r;
}
