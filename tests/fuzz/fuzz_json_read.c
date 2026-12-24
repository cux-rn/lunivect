/*
 * Fuzz target: lnv_json_parse (T5-PAR-03, RFC-0039 section 3.1).
 * SPDX-License-Identifier: MIT
 *
 * Input: 1 byte (bits 0-2: flags, bit 3: small limits), then the text.
 * Checks: one allocation at most unless duplicate keys are searched, nothing left behind, an error has a place inside the
 * text, and an accepted text gives the same document again after it was written.
 */
#include "lunivect/core.h"

#include <stdlib.h>
#include <string.h>

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

#define FZ_CHECK(cond) do { if (!(cond)) abort(); } while (0)

typedef struct FzJsonAlloc {
    LnvAllocator iface;
    size_t live;
    uint32_t calls;
} FzJsonAlloc;

static void *fz_alloc(void *user, size_t size, size_t align)
{
    FzJsonAlloc *a = (FzJsonAlloc *)user;
    void *p = lnv_alloc(lnv_default_allocator(), size, align);
    if (p != NULL) { a->live += size; ++a->calls; }
    return p;
}

static void *fz_realloc(void *user, void *p, size_t old_size, size_t new_size, size_t align)
{
    FzJsonAlloc *a = (FzJsonAlloc *)user;
    void *q = lnv_realloc(lnv_default_allocator(), p, old_size, new_size, align);
    if (q != NULL) { a->live += new_size; a->live -= old_size; ++a->calls; }
    return q;
}

static void fz_free(void *user, void *p, size_t size, size_t align)
{
    if (p != NULL) ((FzJsonAlloc *)user)->live -= size;
    lnv_free(lnv_default_allocator(), p, size, align);
}

/* Every question that can be asked about a value. Nesting is limited, so recursion is fine here. */
static uint32_t fz_walk(const LnvJsonValue *v, uint32_t depth)
{
    uint32_t i, total = 1;
    bool b;
    int64_t n;
    uint64_t u;
    double d;
    LnvStr s;
    const char *c;
    const LnvResult rs = lnv_json_get_string(v, &s);
    FZ_CHECK(depth <= LNV_JSON_DEFAULT_MAX_DEPTH + 1u);
    FZ_CHECK((lnv_json_get_bool(v, &b) == LNV_OK) == (lnv_json_type(v) == LNV_JSON_BOOL));
    FZ_CHECK((rs == LNV_OK) == (lnv_json_type(v) == LNV_JSON_STRING));
    FZ_CHECK(s.ptr != NULL && s.ptr[s.len] == '\0' && lnv_utf8_validate(s.ptr, s.len, NULL));
    if (lnv_json_get_cstr(v, &c) == LNV_OK) FZ_CHECK(rs == LNV_OK && strlen(c) == s.len);
    if (lnv_json_get_i64(v, &n) == LNV_OK && n >= 0) FZ_CHECK(lnv_json_get_u64(v, &u) == LNV_OK && u == (uint64_t)n);
    if (lnv_json_type(v) == LNV_JSON_INTEGER || lnv_json_type(v) == LNV_JSON_DOUBLE) {
        FZ_CHECK(lnv_json_get_f64(v, &d) == LNV_OK && d - d == 0.0);
    }
    for (i = 0; i < lnv_json_count(v); ++i) {
        const LnvJsonValue *item = lnv_json_at(v, i);
        FZ_CHECK(item != NULL);
        if (lnv_json_type(v) == LNV_JSON_OBJECT) {
            const LnvStr key = lnv_json_key_at(v, i);
            FZ_CHECK(key.ptr[key.len] == '\0');
            if (i < 64u && strlen(key.ptr) == key.len) FZ_CHECK(lnv_json_find(v, key.ptr) >= item);   /* the last one with it */
        }
        total += fz_walk(item, depth + 1u);
    }
    FZ_CHECK(lnv_json_at(v, i) == NULL);
    return total;
}

static void fz_write(const LnvJsonDoc *doc, uint32_t indent, LnvStrBuf *out)
{
    LnvJsonWriter w;
    FZ_CHECK(lnv_json_writer_init(&w, out, indent) == LNV_OK);
    FZ_CHECK(lnv_json_write_value(&w, lnv_json_root(doc)) == LNV_OK);
    FZ_CHECK(lnv_json_writer_finish(&w) == LNV_OK);
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    FzJsonAlloc a;
    LnvJsonParseDesc desc = lnv_json_parse_desc_default();
    LnvJsonDoc *doc = NULL, *again = NULL;
    LnvJsonError e;
    LnvResult r;
    if (size == 0u || size > (1u << 20)) return 0;
    memset(&a, 0, sizeof(a));
    a.iface = lnv_allocator_init();
    a.iface.alloc = fz_alloc;
    a.iface.realloc = fz_realloc;
    a.iface.free = fz_free;
    a.iface.user = &a;
    desc.flags = data[0] & 7u;
    if ((data[0] & 8u) != 0u) {
        desc.max_bytes = 4096u;
        desc.max_depth = 4u;
        desc.max_values = 16u;
    }
    r = lnv_json_parse(&a.iface, (const char *)data + 1, size - 1u, &desc, &doc, &e);
    FZ_CHECK((r == LNV_OK) == (doc != NULL) && e.message != NULL);
    if ((desc.flags & LNV_JSON_REJECT_DUPLICATE_KEYS) == 0u) FZ_CHECK(a.calls <= 1u);
    if (r != LNV_OK) {
        FZ_CHECK(r == LNV_ERR_PARSE || r == LNV_ERR_LIMIT_EXCEEDED || r == LNV_ERR_INVALID_DATA);
        FZ_CHECK(e.message[0] != '\0' && e.offset <= size - 1u && a.live == 0u);
        FZ_CHECK((e.line == 0u) == (e.column == 0u) && (e.line != 0u || size - 1u > desc.max_bytes));
        return 0;
    }
    FZ_CHECK(a.live <= 64u + 16u * (size_t)fz_walk(lnv_json_root(doc), 1u) * 2u + size);
    if ((data[0] & 8u) == 0u) {
        LnvStrBuf compact, pretty, copy;
        lnv_strbuf_init(&compact, NULL);
        lnv_strbuf_init(&pretty, NULL);
        lnv_strbuf_init(&copy, NULL);
        fz_write(doc, 0u, &compact);
        fz_write(doc, data[0] >> 5, &pretty);
        desc.flags &= LNV_JSON_REJECT_DUPLICATE_KEYS;
        FZ_CHECK(lnv_json_parse(NULL, pretty.data, pretty.len, &desc, &again, NULL) == LNV_OK);
        fz_write(again, 0u, &copy);
        FZ_CHECK(copy.len == compact.len && memcmp(copy.data, compact.data, copy.len) == 0);
        lnv_json_doc_destroy(again);
        lnv_strbuf_destroy(&compact);
        lnv_strbuf_destroy(&pretty);
        lnv_strbuf_destroy(&copy);
    }
    lnv_json_doc_destroy(doc);
    FZ_CHECK(a.live == 0u);
    return 0;
}
