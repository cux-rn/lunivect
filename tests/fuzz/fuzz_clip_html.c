/*
 * Fuzz target: "HTML Format" from the clipboard or from a drag of another program (RFC-0040 §7.3, §14).
 * SPDX-License-Identifier: MIT
 */
#include "../../src/platform/clip_formats.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define FUZZ_HTML_CHECK(c) \
    do {                   \
        if (!(c)) abort(); \
    } while (0)

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    LnvStrBuf text, block, back;
    LnvClipHtml_ h;
    LnvResult r;
    size_t i, clean;
    if (size > 65536u) return 0;
    lnv_strbuf_init(&text, NULL);
    lnv_strbuf_init(&block, NULL);
    lnv_strbuf_init(&back, NULL);

    /* As a block of somebody: every part is inside of it, and what comes out is text. */
    r = lnv_clip_html_find_(data, size, &h);
    FUZZ_HTML_CHECK(r == LNV_OK || r == LNV_ERR_INVALID_DATA);
    for (i = 0u; i < 3u; ++i) FUZZ_HTML_CHECK(h.at[i] <= size && h.len[i] <= size - h.at[i]);
    r = lnv_clip_html_decode_(data, size, &text);
    if (r == LNV_OK) {
        FUZZ_HTML_CHECK(lnv_utf8_validate(lnv_strbuf_cstr(&text), text.len, NULL));
        FUZZ_HTML_CHECK(text.len == strlen(lnv_strbuf_cstr(&text)) && text.len <= 3u * size);
    } else {
        FUZZ_HTML_CHECK(text.len == 0u);
    }

    /* As a document of ours: the block is right, and the same bytes come back if they are text. */
    r = lnv_clip_html_encode_(data, size, &block);
    if (r == LNV_OK) {
        FUZZ_HTML_CHECK(lnv_clip_html_find_((const uint8_t *)block.data, block.len, &h) == LNV_OK);
        r = lnv_clip_html_decode_((const uint8_t *)block.data, block.len, &back);
        if (r == LNV_OK) {
            clean = 0u;
            while (clean < size && data[clean] != 0u) ++clean;
            if (clean == size && lnv_utf8_validate((const char *)data, size, NULL)) {
                FUZZ_HTML_CHECK(back.len == size && (size == 0u || memcmp(back.data, data, size) == 0));
            }
        } else {
            FUZZ_HTML_CHECK(r == LNV_ERR_OUT_OF_MEMORY);
        }
    } else {
        FUZZ_HTML_CHECK(r == LNV_ERR_OUT_OF_MEMORY);
    }
    lnv_strbuf_destroy(&back);
    lnv_strbuf_destroy(&block);
    lnv_strbuf_destroy(&text);
    return 0;
}
