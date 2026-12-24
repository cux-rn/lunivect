/*
 * Fuzz target: LnvJsonWriter (T5-PAR-03, RFC-0039 section 3.2).
 * SPDX-License-Identifier: MIT
 *
 * Input: 1 byte (bits 0-3: indent), then calls: one byte for the call, for some of them followed by their argument.
 * Checks: the results follow the rules for the order of calls, a complete text can be read, a failure leaves the buffer as
 * it was, the callback gets the same text, and nothing is left behind.
 */
#include "lunivect/core.h"

#include <stdlib.h>
#include <string.h>

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

#define FZ_CHECK(cond) do { if (!(cond)) abort(); } while (0)

static LnvResult fz_collect(void *user, const char *data, size_t len)
{
    FZ_CHECK(len > 0u);
    return lnv_strbuf_append((LnvStrBuf *)user, lnv_str_make(data, len));
}

/* Make the calls in `data`; the result of the last one that failed first. */
static LnvResult fz_calls(LnvJsonWriter *w, const uint8_t *data, size_t size)
{
    size_t i = 0;
    LnvResult first = LNV_OK;
    while (i < size) {
        const uint8_t op = data[i++];
        uint64_t bits = 0;
        double d;
        LnvStr text;
        LnvResult r;
        size_t k;
        text.ptr = (const char *)data + i;
        text.len = op >> 4;
        if ((op & 15u) == 12u) text.len = (size_t)(op >> 4) * 64u;
        if (text.len > size - i) text.len = size - i;
        for (k = 0; k < 8u && i + k < size; ++k) bits = bits << 8 | data[i + k];
        switch (op & 15u) {
        case 0: case 1: r = lnv_json_begin_object(w); break;
        case 2: r = lnv_json_end_object(w); break;
        case 3: case 4: r = lnv_json_begin_array(w); break;
        case 5: r = lnv_json_end_array(w); break;
        case 6: case 7: r = lnv_json_write_key_n(w, text); i += text.len; break;
        case 8: r = lnv_json_write_null(w); break;
        case 9: r = lnv_json_write_bool(w, (op & 16u) != 0u); break;
        case 10: r = lnv_json_write_i64(w, (int64_t)bits); i += k; break;
        case 11: r = lnv_json_write_u64(w, bits); i += k; break;
        case 12: case 13: r = lnv_json_write_string_n(w, text); i += text.len; break;
        case 14:
            memcpy(&d, &bits, sizeof(d));
            r = lnv_json_write_f64(w, d);
            i += k;
            break;
        default: r = lnv_json_write_key(w, "key"); break;
        }
        if (first == LNV_OK) first = r;
        else FZ_CHECK(r == first);   /* the first error stays */
    }
    return first;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    LnvStrBuf a, b;
    LnvJsonWriter w;
    LnvResult ra, rb, fa, fb;
    uint32_t indent;
    if (size == 0u || size > 65536u) return 0;
    indent = data[0] & 15u;
    lnv_strbuf_init(&a, NULL);
    lnv_strbuf_init(&b, NULL);
    FZ_CHECK(lnv_strbuf_append_cstr(&a, "#") == LNV_OK);
    if (lnv_json_writer_init(&w, &a, indent) != LNV_OK) {
        FZ_CHECK(indent > 8u);
        lnv_strbuf_destroy(&a);
        return 0;
    }
    ra = fz_calls(&w, data + 1, size - 1u);
    fa = lnv_json_writer_finish(&w);
    FZ_CHECK(lnv_json_writer_init_callback(&w, fz_collect, &b, indent) == LNV_OK);
    rb = fz_calls(&w, data + 1, size - 1u);
    fb = lnv_json_writer_finish(&w);
    FZ_CHECK(ra == rb && fa == fb && (ra == LNV_OK || fa == ra) && a.data[0] == '#');
    if (fa == LNV_OK) {
        LnvJsonDoc *doc = NULL;
        FZ_CHECK(a.len == b.len + 1u && memcmp(a.data + 1, b.data, b.len) == 0);
        FZ_CHECK(lnv_json_parse(NULL, b.data, b.len, NULL, &doc, NULL) == LNV_OK);
        lnv_json_doc_destroy(doc);
    } else {
        FZ_CHECK(a.len == 1u && a.data[1] == '\0');
    }
    lnv_strbuf_destroy(&a);
    lnv_strbuf_destroy(&b);
    return 0;
}
