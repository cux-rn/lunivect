/*
 * Tests: reading and writing JSON (T5-PAR-03, RFC-0039 section 3).
 * SPDX-License-Identifier: MIT
 */
#include "lnv_test.h"
#include "lunivect/core.h"

#include <float.h>
#include <locale.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- helpers ---------------------------------------------------------------------- */

static uint64_t js_rand(uint64_t *s)
{
    *s ^= *s << 13;
    *s ^= *s >> 7;
    *s ^= *s << 17;
    return *s;
}

static uint64_t js_bits(double d)
{
    uint64_t u;
    memcpy(&u, &d, sizeof(u));
    return u;
}

static LnvResult js_parse(const char *text, LnvJsonParseFlags flags, LnvJsonDoc **doc, LnvJsonError *err)
{
    LnvJsonParseDesc d = lnv_json_parse_desc_default();
    d.flags = flags;
    return lnv_json_parse(NULL, text, strlen(text), &d, doc, err);
}

static bool js_str_is(LnvStr s, const char *lit)
{
    return s.len == strlen(lit) && s.ptr != NULL && memcmp(s.ptr, lit, s.len) == 0 && s.ptr[s.len] == '\0';
}

/* The value written on one line; "?" if that fails. Uses static storage. */
static const char *js_text(const LnvJsonValue *v)
{
    static char text[4096];
    LnvStrBuf b;
    LnvJsonWriter w;
    lnv_strbuf_init(&b, NULL);
    (void)lnv_json_writer_init(&w, &b, 0u);
    (void)lnv_json_write_value(&w, v);
    if (lnv_json_writer_finish(&w) == LNV_OK && b.len < sizeof(text)) memcpy(text, b.data, b.len + 1u);
    else memcpy(text, "?", 2u);
    lnv_strbuf_destroy(&b);
    return text;
}

/* An allocator that counts and can refuse. */
typedef struct CountingAlloc {
    LnvAllocator iface;
    size_t live, total;
    uint32_t calls;
    uint32_t allowed;   /* calls that succeed */
} CountingAlloc;

static void *js_ca_alloc(void *user, size_t size, size_t align)
{
    CountingAlloc *a = (CountingAlloc *)user;
    void *p;
    if (a->calls >= a->allowed) return NULL;
    p = lnv_alloc(lnv_default_allocator(), size, align);
    if (p != NULL) { ++a->calls; a->live += size; a->total += size; }
    return p;
}

static void *js_ca_realloc(void *user, void *p, size_t old_size, size_t new_size, size_t align)
{
    CountingAlloc *a = (CountingAlloc *)user;
    void *q;
    if (a->calls >= a->allowed) return NULL;
    q = lnv_realloc(lnv_default_allocator(), p, old_size, new_size, align);
    if (q != NULL) { ++a->calls; a->live += new_size; a->live -= old_size; a->total += new_size; }
    return q;
}

static void js_ca_free(void *user, void *p, size_t size, size_t align)
{
    CountingAlloc *a = (CountingAlloc *)user;
    if (p == NULL) return;
    a->live -= size;
    lnv_free(lnv_default_allocator(), p, size, align);
}

static void js_ca_init(CountingAlloc *a, uint32_t allowed)
{
    memset(a, 0, sizeof(*a));
    a->iface = lnv_allocator_init();
    a->iface.alloc = js_ca_alloc;
    a->iface.realloc = js_ca_realloc;
    a->iface.free = js_ca_free;
    a->iface.user = a;
    a->allowed = allowed;
}

/* ---- reading ----------------------------------------------------------------------- */

static void test_json_values(void)
{
    static const char text[] =
        "\xEF\xBB\xBF { \"n\" : null, \"t\":true,\"f\":false , \"i\":-7,\"d\":2.5,\"s\":\"\xE4\xBD\xA0\",\r\n"
        "\"a\":[1,[],{},\"x\"],\"o\":{\"k\":1,\"k\":2,\"\":3} }\n";
    static const LnvJsonType types[] = {LNV_JSON_NULL, LNV_JSON_BOOL, LNV_JSON_BOOL, LNV_JSON_INTEGER, LNV_JSON_DOUBLE,
                                        LNV_JSON_STRING, LNV_JSON_ARRAY, LNV_JSON_OBJECT};
    static const char *const keys[] = {"n", "t", "f", "i", "d", "s", "a", "o"};
    LnvJsonDoc *doc = NULL;
    LnvJsonError err;
    const LnvJsonValue *root, *v;
    uint32_t i;
    bool b = false;
    int64_t n = 0;
    double d = 0.0;
    LnvStr s;
    memset(&err, 0xAA, sizeof(err));
    LNV_REQUIRE(js_parse(text, 0u, &doc, &err) == LNV_OK);
    LNV_CHECK(err.line == 0u && err.column == 0u && err.offset == 0u && err.message != NULL && err.message[0] == '\0');
    root = lnv_json_root(doc);
    LNV_CHECK_EQ_U64(lnv_json_type(root), LNV_JSON_OBJECT);
    LNV_CHECK_EQ_U64(lnv_json_count(root), 8u);
    for (i = 0; i < 8u; ++i) {
        LNV_CHECK(js_str_is(lnv_json_key_at(root, i), keys[i]));
        LNV_CHECK_EQ_U64(lnv_json_type(lnv_json_at(root, i)), types[i]);
        LNV_CHECK(lnv_json_find(root, keys[i]) == lnv_json_at(root, i));
    }
    LNV_CHECK(lnv_json_at(root, 8u) == NULL && lnv_json_key_at(root, 8u).len == 0u && lnv_json_at(root, UINT32_MAX) == NULL);
    LNV_CHECK(lnv_json_find(root, "N") == NULL && lnv_json_find(root, "") == NULL && lnv_json_find(root, NULL) == NULL);
    LNV_CHECK_OK(lnv_json_get_bool(lnv_json_find(root, "t"), &b));
    LNV_CHECK(b);
    LNV_CHECK_OK(lnv_json_get_bool(lnv_json_find(root, "f"), &b));
    LNV_CHECK(!b);
    LNV_CHECK_OK(lnv_json_get_i64(lnv_json_find(root, "i"), &n));
    LNV_CHECK_EQ_INT(n, -7);
    LNV_CHECK_OK(lnv_json_get_f64(lnv_json_find(root, "d"), &d));
    LNV_CHECK(d == 2.5);
    LNV_CHECK_OK(lnv_json_get_string(lnv_json_find(root, "s"), &s));
    LNV_CHECK(js_str_is(s, "\xE4\xBD\xA0"));

    v = lnv_json_find(root, "a");
    LNV_CHECK_EQ_U64(lnv_json_count(v), 4u);
    LNV_CHECK_OK(lnv_json_get_i64(lnv_json_at(v, 0u), &n));
    LNV_CHECK_EQ_INT(n, 1);
    LNV_CHECK(lnv_json_type(lnv_json_at(v, 1u)) == LNV_JSON_ARRAY && lnv_json_count(lnv_json_at(v, 1u)) == 0u);
    LNV_CHECK(lnv_json_type(lnv_json_at(v, 2u)) == LNV_JSON_OBJECT && lnv_json_at(lnv_json_at(v, 2u), 0u) == NULL);
    LNV_CHECK(lnv_json_key_at(v, 0u).len == 0u && lnv_json_find(v, "x") == NULL);   /* an array has no keys */

    v = lnv_json_find(root, "o");
    LNV_CHECK_EQ_U64(lnv_json_count(v), 3u);
    LNV_CHECK_OK(lnv_json_get_i64(lnv_json_find(v, "k"), &n));   /* the last one counts */
    LNV_CHECK_EQ_INT(n, 2);
    LNV_CHECK_OK(lnv_json_get_i64(lnv_json_find(v, ""), &n));
    LNV_CHECK_EQ_INT(n, 3);
    LNV_CHECK(strcmp(js_text(root), "{\"n\":null,\"t\":true,\"f\":false,\"i\":-7,\"d\":2.5,\"s\":\"\xE4\xBD\xA0\","
                                    "\"a\":[1,[],{},\"x\"],\"o\":{\"k\":1,\"k\":2,\"\":3}}") == 0);
    lnv_json_doc_destroy(doc);

    /* NULL everywhere */
    lnv_json_doc_destroy(NULL);
    LNV_CHECK(lnv_json_root(NULL) == NULL && lnv_json_type(NULL) == LNV_JSON_NONE && lnv_json_count(NULL) == 0u);
    LNV_CHECK(lnv_json_at(NULL, 0u) == NULL && lnv_json_key_at(NULL, 0u).len == 0u && lnv_json_find(NULL, "a") == NULL);
    LNV_CHECK(lnv_json_key_at(NULL, 0u).ptr != NULL);
}

static void test_json_wrong_type(void)
{
    static const char text[] = "[null,true,1,2.5,\"1\",[1],{\"a\":1}]";
    LnvJsonDoc *doc = NULL;
    uint32_t i;
    LNV_REQUIRE(js_parse(text, 0u, &doc, NULL) == LNV_OK);
    for (i = 0; i <= 7u; ++i) {   /* 7: NULL */
        const LnvJsonValue *v = lnv_json_at(lnv_json_root(doc), i);
        const LnvResult no = v == NULL ? LNV_ERR_NOT_FOUND : LNV_ERR_INVALID_DATA;
        bool b = true;
        int64_t n = 9;
        uint64_t u = 9;
        double d = 9.0;
        const char *c = NULL;
        LnvStr s = lnv_str_make("junk", 4u);
        LNV_CHECK_EQ_INT(lnv_json_get_bool(v, &b), i == 1u ? LNV_OK : no);
        LNV_CHECK(b == (i == 1u));
        LNV_CHECK_EQ_INT(lnv_json_get_i64(v, &n), i == 2u ? LNV_OK : no);
        LNV_CHECK(n == (i == 2u ? 1 : 0));
        LNV_CHECK_EQ_INT(lnv_json_get_u64(v, &u), i == 2u ? LNV_OK : no);
        LNV_CHECK(u == (i == 2u ? 1u : 0u));
        LNV_CHECK_EQ_INT(lnv_json_get_f64(v, &d), i == 2u || i == 3u ? LNV_OK : no);
        LNV_CHECK(d == (i == 2u ? 1.0 : i == 3u ? 2.5 : 0.0));
        LNV_CHECK_EQ_INT(lnv_json_get_string(v, &s), i == 4u ? LNV_OK : no);
        LNV_CHECK(js_str_is(s, i == 4u ? "1" : ""));
        LNV_CHECK_EQ_INT(lnv_json_get_cstr(v, &c), i == 4u ? LNV_OK : no);
        LNV_CHECK(c != NULL && strcmp(c, i == 4u ? "1" : "") == 0);
    }
    LNV_CHECK_EQ_INT(lnv_json_get_bool(lnv_json_root(doc), NULL), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_json_get_i64(lnv_json_root(doc), NULL), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_json_get_u64(lnv_json_root(doc), NULL), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_json_get_f64(lnv_json_root(doc), NULL), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_json_get_string(lnv_json_root(doc), NULL), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_json_get_cstr(lnv_json_root(doc), NULL), LNV_ERR_INVALID_ARGUMENT);
    lnv_json_doc_destroy(doc);
}

typedef struct NumberCase {
    const char *text;
    LnvJsonType type;
    LnvResult ri, ru;   /* of get_i64 and get_u64 */
    int64_t i;
    uint64_t u;
    double d;
} NumberCase;

static void test_json_numbers(void)
{
    static const NumberCase cases[] = {
        {"0", LNV_JSON_INTEGER, LNV_OK, LNV_OK, 0, 0u, 0.0},
        {"-1", LNV_JSON_INTEGER, LNV_OK, LNV_ERR_OVERFLOW, -1, 0u, -1.0},
        {"9223372036854775806", LNV_JSON_INTEGER, LNV_OK, LNV_OK, INT64_MAX - 1, 9223372036854775806u, 9223372036854775807.0},
        {"9223372036854775807", LNV_JSON_INTEGER, LNV_OK, LNV_OK, INT64_MAX, 9223372036854775807u, 9223372036854775807.0},
        {"9223372036854775808", LNV_JSON_INTEGER, LNV_ERR_OVERFLOW, LNV_OK, 0, 9223372036854775808u, 9223372036854775808.0},
        {"18446744073709551615", LNV_JSON_INTEGER, LNV_ERR_OVERFLOW, LNV_OK, 0, UINT64_MAX, 18446744073709551615.0},
        {"18446744073709551616", LNV_JSON_DOUBLE, LNV_ERR_OVERFLOW, LNV_ERR_OVERFLOW, 0, 0u, 18446744073709551616.0},
        {"99999999999999999999999", LNV_JSON_DOUBLE, LNV_ERR_OVERFLOW, LNV_ERR_OVERFLOW, 0, 0u, 99999999999999999999999.0},
        {"-9223372036854775807", LNV_JSON_INTEGER, LNV_OK, LNV_ERR_OVERFLOW, -INT64_MAX, 0u, -9223372036854775807.0},
        {"-9223372036854775808", LNV_JSON_INTEGER, LNV_OK, LNV_ERR_OVERFLOW, INT64_MIN, 0u, -9223372036854775808.0},
        {"-9223372036854775809", LNV_JSON_DOUBLE, LNV_ERR_OVERFLOW, LNV_ERR_OVERFLOW, 0, 0u, -9223372036854775809.0},
        {"9007199254740993", LNV_JSON_INTEGER, LNV_OK, LNV_OK, 9007199254740993, 9007199254740993u, 9007199254740992.0},
        {"-0", LNV_JSON_DOUBLE, LNV_OK, LNV_OK, 0, 0u, -0.0},
        {"-0.0", LNV_JSON_DOUBLE, LNV_OK, LNV_OK, 0, 0u, -0.0},
        {"1.0", LNV_JSON_DOUBLE, LNV_OK, LNV_OK, 1, 1u, 1.0},
        {"-12e2", LNV_JSON_DOUBLE, LNV_OK, LNV_ERR_OVERFLOW, -1200, 0u, -1200.0},
        {"9007199254740992.0", LNV_JSON_DOUBLE, LNV_OK, LNV_OK, 9007199254740992, 9007199254740992u, 9007199254740992.0},
        {"-9007199254740992e0", LNV_JSON_DOUBLE, LNV_OK, LNV_ERR_OVERFLOW, -9007199254740992, 0u, -9007199254740992.0},
        {"9007199254740993.0", LNV_JSON_DOUBLE, LNV_ERR_OVERFLOW, LNV_ERR_OVERFLOW, 0, 0u, 9007199254740992.0},
        {"-9007199254740993.0", LNV_JSON_DOUBLE, LNV_ERR_OVERFLOW, LNV_ERR_OVERFLOW, 0, 0u, -9007199254740992.0},
        {"9007199254740991.5", LNV_JSON_DOUBLE, LNV_ERR_INVALID_DATA, LNV_ERR_INVALID_DATA, 0, 0u, 9007199254740992.0},
        {"9007199254740992.5", LNV_JSON_DOUBLE, LNV_ERR_INVALID_DATA, LNV_ERR_INVALID_DATA, 0, 0u, 9007199254740992.0},
        {"1.00000000000000001", LNV_JSON_DOUBLE, LNV_ERR_INVALID_DATA, LNV_ERR_INVALID_DATA, 0, 0u, 1.0},
        {"9.007199254740992e15", LNV_JSON_DOUBLE, LNV_OK, LNV_OK, 9007199254740992, 9007199254740992u, 9007199254740992.0},
        {"9.007199254740993e15", LNV_JSON_DOUBLE, LNV_ERR_OVERFLOW, LNV_ERR_OVERFLOW, 0, 0u, 9007199254740992.0},
        {"9007199254740992000e-3", LNV_JSON_DOUBLE, LNV_OK, LNV_OK, 9007199254740992, 9007199254740992u, 9007199254740992.0},
        {"9007199254740992001e-3", LNV_JSON_DOUBLE, LNV_ERR_INVALID_DATA, LNV_ERR_INVALID_DATA, 0, 0u, 9007199254740992.0},
        {"1000e-3", LNV_JSON_DOUBLE, LNV_OK, LNV_OK, 1, 1u, 1.0},
        {"1001e-3", LNV_JSON_DOUBLE, LNV_ERR_INVALID_DATA, LNV_ERR_INVALID_DATA, 0, 0u, 1.001},
        {"0.0001e4", LNV_JSON_DOUBLE, LNV_OK, LNV_OK, 1, 1u, 1.0},
        {"-0.0e-99999", LNV_JSON_DOUBLE, LNV_OK, LNV_OK, 0, 0u, -0.0},
        {"0e99999", LNV_JSON_DOUBLE, LNV_OK, LNV_OK, 0, 0u, 0.0},
        {"9e15", LNV_JSON_DOUBLE, LNV_OK, LNV_OK, 9000000000000000, 9000000000000000u, 9e15},
        {"1e16", LNV_JSON_DOUBLE, LNV_ERR_OVERFLOW, LNV_ERR_OVERFLOW, 0, 0u, 1e16},
        {"9007199254740994.0", LNV_JSON_DOUBLE, LNV_ERR_OVERFLOW, LNV_ERR_OVERFLOW, 0, 0u, 9007199254740994.0},
        {"-9007199254740994.0", LNV_JSON_DOUBLE, LNV_ERR_OVERFLOW, LNV_ERR_OVERFLOW, 0, 0u, -9007199254740994.0},
        {"1e300", LNV_JSON_DOUBLE, LNV_ERR_OVERFLOW, LNV_ERR_OVERFLOW, 0, 0u, 1e300},
        {"0.5", LNV_JSON_DOUBLE, LNV_ERR_INVALID_DATA, LNV_ERR_INVALID_DATA, 0, 0u, 0.5},
        {"-0.5E+0", LNV_JSON_DOUBLE, LNV_ERR_INVALID_DATA, LNV_ERR_INVALID_DATA, 0, 0u, -0.5},
        {"1.7976931348623157e308", LNV_JSON_DOUBLE, LNV_ERR_OVERFLOW, LNV_ERR_OVERFLOW, 0, 0u, DBL_MAX},
        {"5e-324", LNV_JSON_DOUBLE, LNV_ERR_INVALID_DATA, LNV_ERR_INVALID_DATA, 0, 0u, 4.9406564584124654e-324},
        {"1e-400", LNV_JSON_DOUBLE, LNV_ERR_INVALID_DATA, LNV_ERR_INVALID_DATA, 0, 0u, 0.0},
        {"0.1", LNV_JSON_DOUBLE, LNV_ERR_INVALID_DATA, LNV_ERR_INVALID_DATA, 0, 0u, 0.1},
    };
    uint32_t i;
    for (i = 0; i < LNV_ARRAY_COUNT(cases); ++i) {
        const NumberCase *c = &cases[i];
        LnvJsonDoc *doc = NULL;
        const LnvJsonValue *v;
        int64_t n = 5;
        uint64_t u = 5;
        double d = 5.0;
        LNV_CHECK_OK(js_parse(c->text, 0u, &doc, NULL));
        v = lnv_json_root(doc);
        if (lnv_json_type(v) != c->type) lnv_test_failf(__FILE__, __LINE__, "%s has type %u", c->text, lnv_json_type(v));
        if (lnv_json_get_i64(v, &n) != c->ri || n != c->i) lnv_test_failf(__FILE__, __LINE__, "i64 of %s", c->text);
        if (lnv_json_get_u64(v, &u) != c->ru || u != c->u) lnv_test_failf(__FILE__, __LINE__, "u64 of %s", c->text);
        LNV_CHECK_OK(lnv_json_get_f64(v, &d));
        if (js_bits(d) != js_bits(c->d)) lnv_test_failf(__FILE__, __LINE__, "f64 of %s is %.17g", c->text, d);
        lnv_json_doc_destroy(doc);
    }
}

typedef struct ErrorCase {
    const char *text;
    LnvJsonParseFlags flags;
    LnvResult result;
    uint32_t line, column;
    size_t offset;
} ErrorCase;

#define P LNV_ERR_PARSE
#define L LNV_ERR_LIMIT_EXCEEDED
#define D LNV_ERR_INVALID_DATA
#define COM LNV_JSON_ALLOW_COMMENTS
#define TRA LNV_JSON_ALLOW_TRAILING_COMMAS
#define DUP LNV_JSON_REJECT_DUPLICATE_KEYS

static void test_json_errors(void)
{
    static const ErrorCase cases[] = {
        {"", 0u, P, 1u, 1u, 0u},
        {" \t\r\n", 0u, P, 2u, 1u, 4u},
        {"\xEF\xBB\xBF", 0u, P, 1u, 1u, 3u},
        {"\xEF\xBB\xBFx", 0u, P, 1u, 1u, 3u},
        {"\xEF\xBB\xBF\xEF\xBB\xBF" "1", 0u, P, 1u, 1u, 3u},   /* only one */
        {"\v1", 0u, P, 1u, 1u, 0u},
        {"\xC2\xA0" "1", 0u, P, 1u, 1u, 0u},
        /* numbers */
        {"-", 0u, P, 1u, 2u, 1u}, {"+1", 0u, P, 1u, 1u, 0u}, {"01", 0u, P, 1u, 2u, 1u}, {"-01", 0u, P, 1u, 3u, 2u},
        {".5", 0u, P, 1u, 1u, 0u}, {"1.", 0u, P, 1u, 3u, 2u}, {"1.e3", 0u, P, 1u, 3u, 2u}, {"1e", 0u, P, 1u, 3u, 2u},
        {"1e+", 0u, P, 1u, 4u, 3u}, {"-a", 0u, P, 1u, 2u, 1u}, {"1a", 0u, P, 1u, 2u, 1u}, {"0x10", 0u, P, 1u, 2u, 1u},
        {"1,2", 0u, P, 1u, 2u, 1u}, {"1 2", 0u, P, 1u, 3u, 2u}, {"NaN", 0u, P, 1u, 1u, 0u}, {"Infinity", 0u, P, 1u, 1u, 0u},
        {"-Infinity", 0u, P, 1u, 2u, 1u}, {"[1e400]", 0u, L, 1u, 2u, 1u}, {"[0,-1e400]", 0u, L, 1u, 4u, 3u},
        /* words */
        {"nul", 0u, P, 1u, 1u, 0u}, {"nulL", 0u, P, 1u, 1u, 0u}, {"True", 0u, P, 1u, 1u, 0u}, {"truex", 0u, P, 1u, 5u, 4u},
        {"fals", 0u, P, 1u, 1u, 0u}, {"undefined", 0u, P, 1u, 1u, 0u},
        /* strings */
        {"\"abc", 0u, P, 1u, 1u, 0u}, {"\"abc\\\"", 0u, P, 1u, 1u, 0u}, {"\"abc\\", 0u, P, 1u, 1u, 0u}, {"'a'", 0u, P, 1u, 1u, 0u},
        {"\"a\nb\"", 0u, P, 1u, 3u, 2u}, {"\"a\tb\"", 0u, P, 1u, 3u, 2u}, {"\"a\x1F\"", 0u, P, 1u, 3u, 2u},
        {"\"\\x41\"", 0u, P, 1u, 2u, 1u}, {"\"\\u12\"", 0u, P, 1u, 2u, 1u}, {"\"\\u12G4\"", 0u, P, 1u, 2u, 1u},
        {"\"\\u", 0u, P, 1u, 2u, 1u}, {"\"\\ud800\"", 0u, P, 1u, 2u, 1u}, {"\"\\ud800x\"", 0u, P, 1u, 2u, 1u},
        {"\"\\udc00\"", 0u, P, 1u, 2u, 1u}, {"\"\\ud800\\n\"", 0u, P, 1u, 2u, 1u}, {"\"\\ud800\\ud800\"", 0u, P, 1u, 2u, 1u},
        {"\"\\udfff\"", 0u, P, 1u, 2u, 1u}, {"\"\\udc00\\udc00\"", 0u, P, 1u, 2u, 1u},
        {"\"\\ud83d\\u0041\"", 0u, P, 1u, 2u, 1u}, {"\"\xE4\xBD\xA0\\q\"", 0u, P, 1u, 3u, 4u},
        /* invalid UTF-8, anywhere */
        {"\"\xFF\"", 0u, P, 1u, 2u, 1u}, {"[1,\n \"\xE4\xBD\xA0\xE4\xBD\"]", 0u, P, 2u, 4u, 9u}, {"\"\xC0\x80\"", 0u, P, 1u, 2u, 1u},
        {"\"\xED\xA0\x80\"", 0u, P, 1u, 2u, 1u}, {"1 \x80", 0u, P, 1u, 3u, 2u},
        /* arrays and objects */
        {"[", 0u, P, 1u, 2u, 1u}, {"[1", 0u, P, 1u, 3u, 2u}, {"[1,", 0u, P, 1u, 4u, 3u}, {"[,1]", 0u, P, 1u, 2u, 1u},
        {"[1,,2]", 0u, P, 1u, 4u, 3u}, {"[1,]", 0u, P, 1u, 4u, 3u}, {"[1 2]", 0u, P, 1u, 4u, 3u}, {"[1}", 0u, P, 1u, 3u, 2u},
        {"]", 0u, P, 1u, 1u, 0u}, {"[]]", 0u, P, 1u, 3u, 2u}, {"[\"a\":1]", 0u, P, 1u, 5u, 4u}, {"[1:2]", 0u, P, 1u, 3u, 2u},
        {"{", 0u, P, 1u, 2u, 1u}, {"{1:2}", 0u, P, 1u, 2u, 1u}, {"{\"a\"}", 0u, P, 1u, 5u, 4u}, {"{\"a\" 1}", 0u, P, 1u, 6u, 5u},
        {"{\"a\":}", 0u, P, 1u, 6u, 5u}, {"{\"a\":1", 0u, P, 1u, 7u, 6u}, {"{\"a\":1,}", 0u, P, 1u, 8u, 7u},
        {"{,}", 0u, P, 1u, 2u, 1u}, {"{\"a\":1 \"b\":2}", 0u, P, 1u, 8u, 7u}, {"{\"a\":1]", 0u, P, 1u, 7u, 6u},
        {"{a:1}", 0u, P, 1u, 2u, 1u}, {"{\"a\":1,2}", 0u, P, 1u, 8u, 7u}, {"{\"a\"::1}", 0u, P, 1u, 6u, 5u}, {"{}{}", 0u, P, 1u, 3u, 2u},
        /* lines: \n, \r\n and \r each count once; columns count code points */
        {"[\n1,\r\n2,\r3 4]", 0u, P, 4u, 3u, 11u}, {"[\"\xE4\xBD\xA0\xF0\x9F\x98\x80\" x]", 0u, P, 1u, 7u, 11u}, {"\n\n\r\r\nx", 0u, P, 5u, 1u, 5u},
        /* comments and commas only on request, and only what is allowed */
        {"//a\n1", 0u, P, 1u, 1u, 0u}, {"[1/**/]", 0u, P, 1u, 3u, 2u}, {"1/", COM, P, 1u, 2u, 1u}, {"/1", COM, P, 1u, 1u, 0u},
        {"[1, /* a ]", COM, P, 1u, 5u, 4u}, {"/*/ 1", COM, P, 1u, 1u, 0u}, {"// 1", COM, P, 1u, 5u, 4u}, {"[1,]", COM, P, 1u, 4u, 3u},
        {"[1/*\"*/ x]", COM, P, 1u, 9u, 8u}, {"#1", COM, P, 1u, 1u, 0u},
        {"[,]", TRA, P, 1u, 2u, 1u}, {"[1,,]", TRA, P, 1u, 4u, 3u}, {"{,}", TRA, P, 1u, 2u, 1u}, {"1,", TRA, P, 1u, 2u, 1u},
        {"{\"a\":1,,}", TRA, P, 1u, 8u, 7u}, {"/**/1", TRA, P, 1u, 1u, 0u}, {"[1,}", TRA, P, 1u, 4u, 3u},
        /* duplicate keys: the place of the second one */
        {"{\"a\":1,\n \"b\":2, \"a\":3}", DUP, D, 2u, 9u, 16u}, {"{\"ab\":1,\"\\u0061b\":2}", DUP, D, 1u, 9u, 8u},
        {"[{\"a\":{\"x\":1,\"x\":2},\"a\":1}]", DUP, D, 1u, 14u, 13u}, {"{\"\":1,\"\":2}", DUP, D, 1u, 7u, 6u},
        {"{\"a\":1,\"b\":1,\"b\":1,\"a\":1}", DUP, D, 1u, 14u, 13u},
        {"{\"a\\u0000b\":1,\"a\\u0000b\":1}", DUP, D, 1u, 15u, 14u},
    };
    uint32_t i;
    for (i = 0; i < LNV_ARRAY_COUNT(cases); ++i) {
        const ErrorCase *c = &cases[i];
        LnvJsonDoc *doc = (LnvJsonDoc *)&i;   /* must be overwritten */
        LnvJsonError e;
        LnvResult r = js_parse(c->text, c->flags, &doc, &e);
        if (r != c->result || doc != NULL || e.line != c->line || e.column != c->column || e.offset != c->offset ||
            e.message == NULL || e.message[0] == '\0') {
            lnv_test_failf(__FILE__, __LINE__, "case %u '%s': %d at %u:%u, offset %u (%s)", i, c->text, (int)r, e.line, e.column,
                           (unsigned)e.offset, e.message != NULL ? e.message : "NULL");
        }
        LNV_CHECK_EQ_INT(js_parse(c->text, c->flags, &doc, NULL), c->result);
    }
}

typedef struct GoodCase {
    const char *text;
    LnvJsonParseFlags flags;
    const char *written;
} GoodCase;

static void test_json_accepted(void)
{
    static const GoodCase cases[] = {
        {"0", 0u, "0"}, {" \r\n\t[ ]\r\n", 0u, "[]"}, {"{ }", 0u, "{}"}, {"\"\"", 0u, "\"\""}, {"[[[]],[]]", 0u, "[[[]],[]]"},
        {"[1.50,-2E1,3e-2]", 0u, "[1.5,-20.0,0.03]"}, {"[18446744073709551615,-9223372036854775808]", 0u, "[18446744073709551615,-9223372036854775808]"},
        {"\"\\\"\\\\\\/\\b\\f\\n\\r\\t\"", 0u, "\"\\\"\\\\/\\b\\f\\n\\r\\t\""}, {"\"\\u0041\\u00e9\\u4F60\\ud83d\\uDE00\\u0000\"", 0u, "\"A\xC3\xA9\xE4\xBD\xA0\xF0\x9F\x98\x80\\u0000\""},
        {"\"\x7F\xEF\xBF\xBF\xF4\x8F\xBF\xBF\"", 0u, "\"\x7F\xEF\xBF\xBF\xF4\x8F\xBF\xBF\""}, {"\"// no /* comment\"", COM, "\"// no /* comment\""},
        {"//a\r[1,//b \"\n2/* [,{ */,/***/3]/**///", COM, "[1,2,3]"}, {"/* \xE4\xBD\xA0 */ {/**/\"a\"/**/:/**/1/**/}", COM, "{\"a\":1}"},
        {"[1,]", TRA, "[1]"}, {"{\"a\":[1 , ] , }", TRA, "{\"a\":[1]}"}, {"[1,/*x*/]", TRA | COM, "[1]"},
        {"{\"a\":1,\"b\":{\"a\":1},\"c\":[{\"a\":1},{\"a\":1}],\"A\":1,\"a\\u0000\":1}", DUP, "{\"a\":1,\"b\":{\"a\":1},\"c\":[{\"a\":1},{\"a\":1}],\"A\":1,\"a\\u0000\":1}"},
        {"{\"a\":1,\"a\":1}", 0u, "{\"a\":1,\"a\":1}"},
    };
    uint32_t i;
    for (i = 0; i < LNV_ARRAY_COUNT(cases); ++i) {
        LnvJsonDoc *doc = NULL;
        LnvJsonError e;
        LnvResult r = js_parse(cases[i].text, cases[i].flags, &doc, &e);
        if (r != LNV_OK || strcmp(js_text(lnv_json_root(doc)), cases[i].written) != 0) {
            lnv_test_failf(__FILE__, __LINE__, "case %u '%s': %d (%s), written '%s'", i, cases[i].text, (int)r, e.message,
                           r == LNV_OK ? js_text(lnv_json_root(doc)) : "-");
        }
        lnv_json_doc_destroy(doc);
    }
}

#undef P
#undef L
#undef D
#undef COM
#undef TRA
#undef DUP

static void test_json_strings(void)
{
    static const char text[] = "[\"a\\u0000b\",\"plain\"]";
    LnvJsonDoc *doc = NULL;
    LnvStr s;
    const char *c = NULL;
    LNV_REQUIRE(js_parse(text, 0u, &doc, NULL) == LNV_OK);
    LNV_CHECK_OK(lnv_json_get_string(lnv_json_at(lnv_json_root(doc), 0u), &s));
    LNV_CHECK(s.len == 3u && memcmp(s.ptr, "a\0b", 4u) == 0);
    LNV_CHECK_EQ_INT(lnv_json_get_cstr(lnv_json_at(lnv_json_root(doc), 0u), &c), LNV_ERR_INVALID_DATA);
    LNV_CHECK(c != NULL && c[0] == '\0');
    LNV_CHECK_OK(lnv_json_get_cstr(lnv_json_at(lnv_json_root(doc), 1u), &c));
    LNV_CHECK(strcmp(c, "plain") == 0);
    lnv_json_doc_destroy(doc);
}

/* n times `open`, then `close` */
static char *js_nested(char open, char close, uint32_t n)
{
    char *t = (char *)malloc(2u * (size_t)n + 1u);
    if (t == NULL) abort();
    memset(t, open, n);
    memset(t + n, close, n);
    t[2u * n] = '\0';
    return t;
}

static void test_json_limits(void)
{
    LnvJsonParseDesc d;
    LnvJsonDoc *doc = NULL;
    LnvJsonError e;
    CountingAlloc a;
    char num[140];
    char *deep;
    uint32_t n;

    js_ca_init(&a, UINT32_MAX);
    /* bytes */
    d = lnv_json_parse_desc_default();
    d.max_bytes = 5u;
    LNV_CHECK_OK(lnv_json_parse(&a.iface, "[1,2]", 5u, &d, &doc, &e));
    lnv_json_doc_destroy(doc);
    a.calls = 0;
    LNV_CHECK_EQ_INT(lnv_json_parse(&a.iface, "[1,2] ", 6u, &d, &doc, &e), LNV_ERR_LIMIT_EXCEEDED);
    LNV_CHECK(doc == NULL && e.line == 0u && e.column == 0u && e.offset == 0u && e.message[0] != '\0');
    /* values: the array, 1, the object, the key, null, "s" */
    d = lnv_json_parse_desc_default();
    d.max_values = 6u;
    LNV_CHECK_OK(lnv_json_parse(&a.iface, "[1,{\"k\":null},\"s\"]", 18u, &d, &doc, &e));
    lnv_json_doc_destroy(doc);
    a.calls = 0;
    LNV_CHECK_EQ_INT(lnv_json_parse(&a.iface, "[1,{\"k\":null},\"s\",0]", 20u, &d, &doc, &e), LNV_ERR_LIMIT_EXCEEDED);
    LNV_CHECK(doc == NULL && e.line == 1u && e.column == 19u && e.offset == 18u);
    /* depth */
    d = lnv_json_parse_desc_default();
    d.max_depth = 2u;
    LNV_CHECK_EQ_INT(lnv_json_parse(&a.iface, "[[],{\"a\":\n[]}]", 14u, &d, &doc, &e), LNV_ERR_LIMIT_EXCEEDED);
    LNV_CHECK(doc == NULL && e.line == 2u && e.column == 1u && e.offset == 10u);
    LNV_CHECK_EQ_U64(a.calls, 0u);   /* all of these before anything is allocated */
    LNV_CHECK_OK(lnv_json_parse(&a.iface, "[[],{\"a\":\n0},[]]", 16u, &d, &doc, &e));
    lnv_json_doc_destroy(doc);
    LNV_CHECK_EQ_U64(a.live, 0u);

    /* default depth, and the highest one */
    for (n = 0; n < 4u; ++n) {
        const uint32_t depth = n < 2u ? LNV_JSON_DEFAULT_MAX_DEPTH + n : LNV_JSON_LIMIT_DEPTH + n - 2u;
        d = lnv_json_parse_desc_default();
        if (n >= 2u) d.max_depth = LNV_JSON_LIMIT_DEPTH;
        deep = js_nested('[', ']', depth);
        LNV_CHECK_EQ_INT(lnv_json_parse(NULL, deep, 2u * (size_t)depth, &d, &doc, &e), n % 2u == 0u ? LNV_OK : LNV_ERR_LIMIT_EXCEEDED);
        if (doc != NULL) {
            const LnvJsonValue *v = lnv_json_root(doc);
            uint32_t k = 1;
            while (lnv_json_count(v) == 1u) { v = lnv_json_at(v, 0u); ++k; }
            LNV_CHECK_EQ_U64(k, depth);
        }
        lnv_json_doc_destroy(doc);
        free(deep);
    }

    /* the length of a number */
    memset(num, '1', sizeof(num));
    num[1] = '.';
    LNV_CHECK_OK(lnv_json_parse(NULL, num, 127u, NULL, &doc, &e));
    lnv_json_doc_destroy(doc);
    LNV_CHECK_EQ_INT(lnv_json_parse(NULL, num, 128u, NULL, &doc, &e), LNV_ERR_LIMIT_EXCEEDED);
    LNV_CHECK(e.line == 1u && e.column == 1u && doc == NULL);

    /* arguments */
    d = lnv_json_parse_desc_default();
    d.flags = 0x8u;
    LNV_CHECK_EQ_INT(lnv_json_parse(NULL, "1", 1u, &d, &doc, &e), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK(doc == NULL && e.message[0] != '\0');
    d = lnv_json_parse_desc_default();
    d.max_bytes = (size_t)LNV_JSON_LIMIT_BYTES + 1u;
    LNV_CHECK_EQ_INT(lnv_json_parse(NULL, "1", 1u, &d, &doc, &e), LNV_ERR_INVALID_ARGUMENT);
    d = lnv_json_parse_desc_default();
    d.max_depth = LNV_JSON_LIMIT_DEPTH + 1u;
    LNV_CHECK_EQ_INT(lnv_json_parse(NULL, "1", 1u, &d, &doc, &e), LNV_ERR_INVALID_ARGUMENT);
    d = lnv_json_parse_desc_default();
    d.max_values = LNV_JSON_LIMIT_VALUES + 1u;
    LNV_CHECK_EQ_INT(lnv_json_parse(NULL, "1", 1u, &d, &doc, &e), LNV_ERR_INVALID_ARGUMENT);
    d = lnv_json_parse_desc_default();
    d.size = 4u;
    LNV_CHECK_EQ_INT(lnv_json_parse(NULL, "1", 1u, &d, &doc, &e), LNV_ERR_INVALID_ARGUMENT);
    d.size = (uint32_t)offsetof(LnvJsonParseDesc, max_values);
    LNV_CHECK_EQ_INT(lnv_json_parse(NULL, "1", 1u, &d, &doc, &e), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_json_parse(NULL, NULL, 1u, NULL, &doc, &e), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_json_parse(NULL, "1", 1u, NULL, NULL, &e), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_json_parse(NULL, NULL, 0u, NULL, &doc, &e), LNV_ERR_PARSE);
    d = lnv_json_parse_desc_default();
    d.max_bytes = LNV_JSON_LIMIT_BYTES;
    d.max_depth = LNV_JSON_LIMIT_DEPTH;
    d.max_values = LNV_JSON_LIMIT_VALUES;
    d.flags = 0x7u;
    LNV_CHECK_OK(lnv_json_parse(NULL, "1", 1u, &d, &doc, &e));
    lnv_json_doc_destroy(doc);
}

/* The size of the one allocation, and what happens without memory. */
static void test_json_memory(void)
{
    static const char *const texts[] = {
        "1", "\"\"", "[]", "[1,1,1,1,1,1,1,1]", "{\"key\":\"value\",\"\\u4f60\":[1.5,{},[[]]]}", "[\"\\ud83d\\ude00\",\"\\n\\n\\n\"]", "  [  1 , 2 ]  "};
    static const uint32_t values[] = {1u, 1u, 1u, 9u, 9u, 3u, 3u};
    uint32_t i, k;
    LnvStrBuf big;
    for (i = 0; i < LNV_ARRAY_COUNT(texts); ++i) {
        CountingAlloc a;
        LnvJsonDoc *doc = NULL;
        js_ca_init(&a, 0u);
        LNV_CHECK_EQ_INT(lnv_json_parse(&a.iface, texts[i], strlen(texts[i]), NULL, &doc, NULL), LNV_ERR_OUT_OF_MEMORY);
        LNV_CHECK(doc == NULL);
        a.allowed = 1u;
        LNV_CHECK_OK(lnv_json_parse(&a.iface, texts[i], strlen(texts[i]), NULL, &doc, NULL));
        LNV_CHECK(a.total <= 64u + 16u * (size_t)values[i] + strlen(texts[i]));
        lnv_json_doc_destroy(doc);
        LNV_CHECK_EQ_U64(a.live, 0u);
    }
    /* the search for duplicate keys in a large object: also without memory, and nothing stays behind */
    lnv_strbuf_init(&big, NULL);
    LNV_CHECK_OK(lnv_strbuf_append_cstr(&big, "[{"));
    for (i = 0; i < 100u; ++i) LNV_CHECK_OK(lnv_strbuf_appendf(&big, "%s\"key%u\":[{\"a\":%u}]", i > 0u ? "," : "", i, i));
    LNV_CHECK_OK(lnv_strbuf_append_cstr(&big, "}]"));
    for (k = 0; k < 20u; ++k) {
        CountingAlloc a;
        LnvJsonDoc *doc = NULL;
        LnvJsonError e;
        LnvJsonParseDesc d = lnv_json_parse_desc_default();
        LnvResult r;
        d.flags = LNV_JSON_REJECT_DUPLICATE_KEYS;
        js_ca_init(&a, k);
        r = lnv_json_parse(&a.iface, big.data, big.len, &d, &doc, &e);
        LNV_CHECK(r == LNV_OK || (r == LNV_ERR_OUT_OF_MEMORY && doc == NULL && e.message[0] != '\0'));
        LNV_CHECK((r == LNV_OK) == (doc != NULL));
        lnv_json_doc_destroy(doc);
        LNV_CHECK_EQ_U64(a.live, 0u);
        if (r == LNV_OK) break;
    }
    LNV_CHECK(k > 1u && k < 20u);
    lnv_strbuf_destroy(&big);
}

/* Objects of the sizes around the one that needs memory, and one that would take minutes with n * n steps. */
static void test_json_duplicate_keys(void)
{
    static const uint32_t sizes[] = {2u, 31u, 32u, 33u, 34u, 200u, 200000u};
    uint32_t i, k;
    for (i = 0; i < LNV_ARRAY_COUNT(sizes); ++i) {
        const uint32_t n = sizes[i];
        for (k = 0; k < 4u; ++k) {   /* 0: no duplicate; 1: last = first; 2: last = the one before; 3: in the middle */
            LnvStrBuf b;
            LnvJsonDoc *doc = NULL;
            LnvJsonError e;
            LnvJsonParseDesc d = lnv_json_parse_desc_default();
            LnvResult r;
            size_t place = 0;
            uint32_t j;
            d.flags = LNV_JSON_REJECT_DUPLICATE_KEYS;
            lnv_strbuf_init(&b, NULL);
            for (j = 0; j < n; ++j) {
                uint32_t name = j;
                if (k == 1u && j == n - 1u) name = 0u;
                if (k == 2u && j == n - 1u) name = n - 2u;
                if (k == 3u && j == (n + 1u) / 2u) name = 0u;
                if (name != j) place = b.len + 1u;
                (void)lnv_strbuf_appendf(&b, "%c\"%u\":0", j == 0u ? '{' : ',', name);
            }
            (void)lnv_strbuf_append_cstr(&b, "}");
            r = lnv_json_parse(NULL, b.data, b.len, &d, &doc, &e);
            LNV_CHECK_EQ_INT(r, k == 0u ? LNV_OK : LNV_ERR_INVALID_DATA);
            LNV_CHECK_EQ_U64(e.offset, place);
            LNV_CHECK_EQ_U64(lnv_json_count(lnv_json_root(doc)), k == 0u ? n : 0u);
            lnv_json_doc_destroy(doc);
            lnv_strbuf_destroy(&b);
        }
    }
    /* A key that is the start of an earlier one is another key. Which keys are compared differs from time to time. */
    for (i = 0; i < 20u; ++i) {
        static const char as[] = "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaa";
        LnvStrBuf b;
        LnvJsonDoc *doc = NULL;
        LnvJsonParseDesc d = lnv_json_parse_desc_default();
        d.flags = LNV_JSON_REJECT_DUPLICATE_KEYS;
        lnv_strbuf_init(&b, NULL);
        for (k = 0; k < sizeof(as); ++k) (void)lnv_strbuf_appendf(&b, "%c\"%s\":0", k == 0u ? '{' : ',', as + k);
        (void)lnv_strbuf_append_cstr(&b, "}");
        LNV_CHECK_OK(lnv_json_parse(NULL, b.data, b.len, &d, &doc, NULL));
        LNV_CHECK_EQ_U64(lnv_json_count(lnv_json_root(doc)), sizeof(as));
        lnv_json_doc_destroy(doc);
        lnv_strbuf_destroy(&b);
    }
}

typedef struct ReadJob {
    const LnvJsonDoc *doc;
    int64_t sum;
} ReadJob;

static void js_read_thread(void *user)
{
    ReadJob *job = (ReadJob *)user;
    const LnvJsonValue *list = lnv_json_find(lnv_json_root(job->doc), "list");
    uint32_t round, i;
    for (round = 0; round < 50u; ++round) {
        for (i = 0; i < lnv_json_count(list); ++i) {
            int64_t v = 0;
            LnvStr s;
            (void)lnv_json_get_i64(lnv_json_find(lnv_json_at(list, i), "v"), &v);
            (void)lnv_json_get_string(lnv_json_find(lnv_json_at(list, i), "s"), &s);
            job->sum += v + (int64_t)s.len;
        }
    }
}

static void test_json_threads(void)
{
    LnvStrBuf b;
    LnvJsonWriter w;
    LnvJsonDoc *doc = NULL;
    ReadJob jobs[4];
    LnvThread *threads[4] = {NULL, NULL, NULL, NULL};
    uint32_t i;
    lnv_strbuf_init(&b, NULL);
    (void)lnv_json_writer_init(&w, &b, 0u);
    (void)lnv_json_begin_object(&w);
    (void)lnv_json_write_key(&w, "list");
    (void)lnv_json_begin_array(&w);
    for (i = 0; i < 100u; ++i) {
        (void)lnv_json_begin_object(&w);
        (void)lnv_json_write_key(&w, "v");
        (void)lnv_json_write_u64(&w, i);
        (void)lnv_json_write_key(&w, "s");
        (void)lnv_json_write_string(&w, "abc");
        (void)lnv_json_end_object(&w);
    }
    (void)lnv_json_end_array(&w);
    (void)lnv_json_end_object(&w);
    LNV_CHECK_OK(lnv_json_writer_finish(&w));
    LNV_REQUIRE(lnv_json_parse(NULL, b.data, b.len, NULL, &doc, NULL) == LNV_OK);
    for (i = 0; i < 4u; ++i) {
        jobs[i].doc = doc;
        jobs[i].sum = 0;
        LNV_CHECK_OK(lnv_thread_create(NULL, js_read_thread, &jobs[i], "json", &threads[i]));
    }
    for (i = 0; i < 4u; ++i) {
        lnv_thread_join(threads[i]);
        LNV_CHECK_EQ_INT(jobs[i].sum, 50 * (4950 + 300));
    }
    lnv_json_doc_destroy(doc);
    lnv_strbuf_destroy(&b);
}

/* ---- writing ----------------------------------------------------------------------- */

static void js_write_sample(LnvJsonWriter *w)
{
    (void)lnv_json_begin_object(w);
    (void)lnv_json_write_key(w, "a");
    (void)lnv_json_write_null(w);
    (void)lnv_json_write_key_n(w, lnv_str_make("bcd", 1u));
    (void)lnv_json_begin_array(w);
    (void)lnv_json_write_bool(w, true);
    (void)lnv_json_write_i64(w, INT64_MIN);
    (void)lnv_json_write_u64(w, UINT64_MAX);
    (void)lnv_json_write_f64(w, 1.0);
    (void)lnv_json_begin_array(w);
    (void)lnv_json_end_array(w);
    (void)lnv_json_begin_object(w);
    (void)lnv_json_end_object(w);
    (void)lnv_json_end_array(w);
    (void)lnv_json_write_key(w, "\n");
    (void)lnv_json_write_string_n(w, lnv_str_make("\"\\/\x01\x1F\x7F\xE4\xBD\xA0\0z", 11u));
    (void)lnv_json_end_object(w);
}

static void test_json_write_text(void)
{
    static const char compact[] = "{\"a\":null,\"b\":[true,-9223372036854775808,18446744073709551615,1.0,[],{}],"
                                  "\"\\n\":\"\\\"\\\\/\\u0001\\u001f\x7F\xE4\xBD\xA0\\u0000z\"}";
    static const char pretty[] = "{\n  \"a\": null,\n  \"b\": [\n    true,\n    -9223372036854775808,\n    18446744073709551615,\n    1.0,\n"
                                 "    [],\n    {}\n  ],\n  \"\\n\": \"\\\"\\\\/\\u0001\\u001f\x7F\xE4\xBD\xA0\\u0000z\"\n}";
    LnvStrBuf b;
    LnvJsonWriter w;
    lnv_strbuf_init(&b, NULL);
    LNV_CHECK_OK(lnv_strbuf_append_cstr(&b, "before "));   /* writes at the end */
    LNV_CHECK_OK(lnv_json_writer_init(&w, &b, 0u));
    js_write_sample(&w);
    LNV_CHECK_OK(lnv_json_writer_finish(&w));
    LNV_CHECK(strncmp(lnv_strbuf_cstr(&b), "before ", 7u) == 0 && strcmp(lnv_strbuf_cstr(&b) + 7, compact) == 0);
    lnv_strbuf_clear(&b);
    LNV_CHECK_OK(lnv_json_writer_init(&w, &b, 2u));   /* the same writer again */
    js_write_sample(&w);
    LNV_CHECK_OK(lnv_json_writer_finish(&w));
    LNV_CHECK(strcmp(lnv_strbuf_cstr(&b), pretty) == 0);
    lnv_strbuf_clear(&b);
    LNV_CHECK_OK(lnv_json_writer_init(&w, &b, 8u));
    (void)lnv_json_begin_array(&w);
    (void)lnv_json_write_i64(&w, 0);
    (void)lnv_json_end_array(&w);
    LNV_CHECK_OK(lnv_json_writer_finish(&w));
    LNV_CHECK(strcmp(lnv_strbuf_cstr(&b), "[\n        0\n]") == 0);
    LNV_CHECK_EQ_INT(lnv_json_writer_init(&w, &b, 9u), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_json_writer_init(&w, NULL, 0u), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_json_writer_init(NULL, &b, 0u), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_json_writer_init_callback(&w, NULL, NULL, 0u), LNV_ERR_INVALID_ARGUMENT);
    lnv_strbuf_destroy(&b);
}

/* What a program does: every order of up to 7 calls, compared with a simple model. */
static void test_json_write_order(void)
{
    enum { OPS = 6, MAX_LEN = 7 };
    static const char names[OPS + 1] = "[]{}kv";
    uint32_t len;
    uint64_t wrong = 0, complete = 0;
    LnvStrBuf b;
    lnv_strbuf_init(&b, NULL);
    for (len = 0; len <= MAX_LEN; ++len) {
        uint32_t code, total = 1u, i;
        for (i = 0; i < len; ++i) total *= OPS;
        for (code = 0; code < total; ++code) {
            char stack[MAX_LEN + 1];
            uint32_t depth = 0, c = code;
            bool ok = true, done = false, key = false, results_ok = true;
            LnvJsonWriter w;
            LnvResult r = LNV_OK;
            lnv_strbuf_clear(&b);
            (void)lnv_json_writer_init(&w, &b, 0u);
            for (i = 0; i < len; ++i, c /= OPS) {
                const char op = names[c % OPS];
                const bool in_object = depth > 0u && stack[depth - 1u] == '{';
                /* the model */
                if (ok) {
                    if (op == ']') ok = depth > 0u && !in_object;
                    else if (op == '}') ok = in_object && !key;
                    else if (op == 'k') ok = in_object && !key;
                    else ok = depth == 0u ? !done : (!in_object || key);
                    if (ok) {
                        if (op == '[' || op == '{') { stack[depth++] = op; done = true; key = false; }
                        else if (op == ']' || op == '}') --depth;
                        else if (op == 'k') key = true;
                        else { done = true; key = false; }
                    }
                }
                switch (op) {
                case '[': r = lnv_json_begin_array(&w); break;
                case ']': r = lnv_json_end_array(&w); break;
                case '{': r = lnv_json_begin_object(&w); break;
                case '}': r = lnv_json_end_object(&w); break;
                case 'k': r = lnv_json_write_key(&w, "k"); break;
                default:  r = lnv_json_write_i64(&w, 1); break;
                }
                if (r != (ok ? LNV_OK : LNV_ERR_PRECONDITION)) results_ok = false;
            }
            r = lnv_json_writer_finish(&w);
            ok = ok && done && depth == 0u;
            if (!results_ok || r != (ok ? LNV_OK : LNV_ERR_PRECONDITION)) ++wrong;
            if (ok) {
                LnvJsonDoc *doc = NULL;
                ++complete;
                if (lnv_json_parse(NULL, b.data, b.len, NULL, &doc, NULL) != LNV_OK) ++wrong;
                lnv_json_doc_destroy(doc);
            } else if (b.len != 0u) {
                ++wrong;   /* nothing may stay behind */
            }
        }
    }
    LNV_CHECK_EQ_U64(wrong, 0u);
    LNV_CHECK(complete > 50u);
    lnv_strbuf_destroy(&b);
}

static void test_json_write_errors(void)
{
    LnvStrBuf b;
    LnvJsonWriter w;
    uint32_t i;
    char text[401];
    memset(text, 'x', 400u);
    text[400] = '\0';
    lnv_strbuf_init(&b, NULL);
    for (i = 0; i < 9u; ++i) {
        LnvResult want = LNV_ERR_INVALID_ARGUMENT, r;
        lnv_strbuf_clear(&b);
        LNV_CHECK_OK(lnv_strbuf_append_cstr(&b, "kept"));
        LNV_CHECK_OK(lnv_json_writer_init(&w, &b, 0u));
        LNV_CHECK_OK(lnv_json_begin_array(&w));
        LNV_CHECK_OK(lnv_json_write_string(&w, text));   /* is in the buffer before the error */
        LNV_CHECK(b.len > 400u);
        switch (i) {
        case 0: r = lnv_json_write_f64(&w, (double)NAN); break;
        case 1: r = lnv_json_write_f64(&w, (double)INFINITY); break;
        case 2: r = lnv_json_write_f64(&w, -(double)INFINITY); break;
        case 3: r = lnv_json_write_string(&w, NULL); break;
        case 4: r = lnv_json_write_string(&w, "a\xFF"); break;
        case 5: r = lnv_json_write_string_n(&w, lnv_str_make(NULL, 3u)); break;
        case 6: r = lnv_json_write_value(&w, NULL); break;
        case 7: (void)lnv_json_begin_object(&w); r = lnv_json_write_key(&w, "\xC0\x80"); break;
        default: (void)lnv_json_begin_object(&w); r = lnv_json_write_key(&w, NULL); break;
        }
        LNV_CHECK_EQ_INT(r, want);
        LNV_CHECK_EQ_INT(lnv_json_write_i64(&w, 1), want);      /* remembered, */
        LNV_CHECK_EQ_INT(lnv_json_end_object(&w), want);        /* also instead of another error */
        LNV_CHECK_EQ_INT(lnv_json_writer_finish(&w), want);
        LNV_CHECK(strcmp(lnv_strbuf_cstr(&b), "kept") == 0 && b.len == 4u);
        LNV_CHECK_EQ_INT(lnv_json_writer_finish(&w), LNV_ERR_PRECONDITION);   /* empty now */
        LNV_CHECK_EQ_INT(lnv_json_write_i64(&w, 1), LNV_ERR_PRECONDITION);
    }
    LNV_CHECK_EQ_INT(lnv_json_write_i64(NULL, 1), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_json_end_array(NULL), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_json_writer_finish(NULL), LNV_ERR_INVALID_ARGUMENT);
    /* an empty text is a text */
    lnv_strbuf_clear(&b);
    LNV_CHECK_OK(lnv_json_writer_init(&w, &b, 0u));
    LNV_CHECK_OK(lnv_json_write_string_n(&w, lnv_str_make(NULL, 0u)));
    LNV_CHECK_OK(lnv_json_writer_finish(&w));
    LNV_CHECK(strcmp(lnv_strbuf_cstr(&b), "\"\"") == 0);
    /* depth */
    for (i = 0; i < 2u; ++i) {
        uint32_t k;
        LnvJsonDoc *doc = NULL;
        lnv_strbuf_clear(&b);
        LNV_CHECK_OK(lnv_json_writer_init(&w, &b, 0u));
        for (k = 0; k < LNV_JSON_WRITER_MAX_DEPTH; ++k) {
            if (k % 2u == 0u) {
                LNV_CHECK_OK(lnv_json_begin_object(&w));
                LNV_CHECK_OK(lnv_json_write_key(&w, "k"));
            } else {
                LNV_CHECK_OK(lnv_json_begin_array(&w));
            }
        }
        if (i == 1u) {
            LNV_CHECK_EQ_INT(lnv_json_begin_array(&w), LNV_ERR_LIMIT_EXCEEDED);
            LNV_CHECK_EQ_INT(lnv_json_writer_finish(&w), LNV_ERR_LIMIT_EXCEEDED);
            LNV_CHECK_EQ_U64(b.len, 0u);
            continue;
        }
        for (; k > 0u; --k) LNV_CHECK_OK(k % 2u != 0u ? lnv_json_end_object(&w) : lnv_json_end_array(&w));
        LNV_CHECK_OK(lnv_json_writer_finish(&w));
        LNV_CHECK_OK(lnv_json_parse(NULL, b.data, b.len, NULL, &doc, NULL));
        lnv_json_doc_destroy(doc);
    }
    lnv_strbuf_destroy(&b);
}

/* Without memory: every allocation fails once; the buffer goes back to its old length. */
static void test_json_write_memory(void)
{
    char *text = (char *)malloc(3001u);
    uint32_t k;
    LNV_REQUIRE(text != NULL);
    memset(text, 'x', 3000u);
    text[3000] = '\0';
    for (k = 0; k < 30u; ++k) {
        CountingAlloc a;
        LnvStrBuf b;
        LnvJsonWriter w;
        LnvResult r;
        uint32_t i;
        js_ca_init(&a, k);
        lnv_strbuf_init(&b, &a.iface);
        (void)lnv_json_writer_init(&w, &b, 4u);
        (void)lnv_json_begin_array(&w);
        for (i = 0; i < 6u; ++i) (void)lnv_json_write_string(&w, text);
        (void)lnv_json_end_array(&w);
        r = lnv_json_writer_finish(&w);
        LNV_CHECK(r == LNV_OK || (r == LNV_ERR_OUT_OF_MEMORY && b.len == 0u));
        lnv_strbuf_destroy(&b);
        LNV_CHECK_EQ_U64(a.live, 0u);
        if (r == LNV_OK) break;
    }
    LNV_CHECK(k > 1u && k < 30u);
    free(text);
}

typedef struct Pieces {
    LnvStrBuf all;
    const char *seen;     /* a piece starts here: passed on without a copy */
    bool saw;
    uint32_t calls, fail_at;
} Pieces;

static LnvResult js_on_piece(void *user, const char *data, size_t len)
{
    Pieces *p = (Pieces *)user;
    if (++p->calls == p->fail_at) return LNV_ERR_IO;
    LNV_CHECK(data != NULL && len > 0u);
    if (data == p->seen) p->saw = true;
    return lnv_strbuf_append(&p->all, lnv_str_make(data, len));
}

static void test_json_write_callback(void)
{
    static char text[5001];
    LnvStrBuf b;
    LnvJsonWriter w;
    Pieces p;
    uint32_t k, calls = 0;
    memset(text, 'y', sizeof(text) - 1u);
    text[0] = '\n';
    lnv_strbuf_init(&b, NULL);
    (void)lnv_json_writer_init(&w, &b, 1u);
    (void)lnv_json_begin_array(&w);
    for (k = 0; k < 100u; ++k) js_write_sample(&w);
    (void)lnv_json_write_string(&w, text);
    (void)lnv_json_end_array(&w);
    LNV_CHECK_OK(lnv_json_writer_finish(&w));
    for (k = 0; k < 6u; ++k) {   /* 0: all of it; then an error in one of the calls */
        uint32_t i;
        LnvResult r;
        memset(&p, 0, sizeof(p));
        lnv_strbuf_init(&p.all, NULL);
        p.seen = text + 1;
        p.fail_at = k == 5u ? calls : k;   /* 5: the last call, made by finish */
        LNV_CHECK_OK(lnv_json_writer_init_callback(&w, js_on_piece, &p, 1u));
        (void)lnv_json_begin_array(&w);
        for (i = 0; i < 100u; ++i) js_write_sample(&w);
        (void)lnv_json_write_string(&w, text);
        r = lnv_json_end_array(&w);
        if (k != 5u) LNV_CHECK_EQ_INT(r, k == 0u ? LNV_OK : LNV_ERR_IO);
        LNV_CHECK_EQ_INT(lnv_json_writer_finish(&w), k == 0u ? LNV_OK : LNV_ERR_IO);
        if (k == 0u) {
            calls = p.calls;
            LNV_CHECK(p.saw && calls > 10u);
            LNV_CHECK(p.all.len == b.len && memcmp(p.all.data, b.data, b.len) == 0);
        } else {
            LNV_CHECK_EQ_U64(p.calls, p.fail_at);   /* not called again after an error */
        }
        lnv_strbuf_destroy(&p.all);
    }
    lnv_strbuf_destroy(&b);
}

static bool js_f64_round_trip(double v, LnvStrBuf *b)
{
    LnvJsonWriter w;
    LnvJsonDoc *doc = NULL;
    double back = 0.0;
    bool ok;
    lnv_strbuf_clear(b);
    (void)lnv_json_writer_init(&w, b, 0u);
    (void)lnv_json_write_f64(&w, v);
    if (lnv_json_writer_finish(&w) != LNV_OK) return false;
    if (lnv_json_parse(NULL, b->data, b->len, NULL, &doc, NULL) != LNV_OK) return false;
    ok = lnv_json_type(lnv_json_root(doc)) == LNV_JSON_DOUBLE && lnv_json_get_f64(lnv_json_root(doc), &back) == LNV_OK &&
         js_bits(back) == js_bits(v);
    lnv_json_doc_destroy(doc);
    return ok;
}

static void test_json_write_f64(void)
{
    static const struct { double v; const char *text; } cases[] = {
        {0.0, "0.0"}, {-0.0, "-0.0"}, {1.0, "1.0"}, {-100.0, "-100.0"}, {0.1, "0.1"}, {0.3, "0.3"}, {1.0 / 3.0, "0.3333333333333333"},
        {0.1 + 0.2, "0.30000000000000004"}, {1e15, "1e+15"}, {123456789012345.0, "123456789012345.0"}, {1e-7, "1e-07"}, {1e300, "1e+300"},
        {9007199254740993.0, "9007199254740992.0"}, {(double)0.1f, "0.10000000149011612"}, {DBL_MAX, "1.7976931348623157e+308"},
        {DBL_MIN, "2.2250738585072014e-308"}, {4.9406564584124654e-324, "4.94065645841247e-324"}};
    LnvStrBuf b;
    uint64_t seed = 0x9E3779B97F4A7C15ull, wrong = 0;
    uint32_t i;
    lnv_strbuf_init(&b, NULL);
    for (i = 0; i < LNV_ARRAY_COUNT(cases); ++i) {
        const bool ok = js_f64_round_trip(cases[i].v, &b);
        if (!ok || strcmp(lnv_strbuf_cstr(&b), cases[i].text) != 0) lnv_test_failf(__FILE__, __LINE__, "case %u: %s", i, lnv_strbuf_cstr(&b));
    }
    for (i = 0; i < 1000000u; ++i) {
        const uint64_t r = js_rand(&seed);
        double v;
        if (i % 2u == 0u) memcpy(&v, &r, sizeof(v));                                      /* any bits */
        else v = (double)((int64_t)(r % 2000000001u) - 1000000000) / 1000.0;              /* what programs store */
        if (!isfinite(v)) continue;
        if (!js_f64_round_trip(v, &b)) ++wrong;
        else if (i % 2u != 0u && b.len > 12u) ++wrong;                                    /* no 0.10000000000000001 */
    }
    LNV_CHECK_EQ_U64(wrong, 0u);
    lnv_strbuf_destroy(&b);
}

/* In a program that has switched to a language with a decimal comma. */
static void test_json_locale(void)
{
    static const char *const names[] = {"de_DE.UTF-8", "de_DE.utf8", "German_Germany.1252", "de-DE", "fr_FR.UTF-8", "ru_RU.UTF-8"};
    char saved[128];
    const char *cur = setlocale(LC_NUMERIC, NULL);
    LnvStrBuf b;
    uint32_t i;
    (void)snprintf(saved, sizeof(saved), "%s", cur != NULL ? cur : "C");
    for (i = 0; i < LNV_ARRAY_COUNT(names); ++i) {
        char probe[16];
        if (setlocale(LC_NUMERIC, names[i]) == NULL) continue;
        (void)snprintf(probe, sizeof(probe), "%.1f", 1.5);
        if (probe[1] == ',') break;
    }
    if (i == LNV_ARRAY_COUNT(names)) printf("  SKIP: no locale with a decimal comma here\n");
    lnv_strbuf_init(&b, NULL);
    LNV_CHECK(js_f64_round_trip(1234567.1234567891, &b));
    LNV_CHECK(strchr(lnv_strbuf_cstr(&b), ',') == NULL);
    LNV_CHECK(js_f64_round_trip(0.1, &b));
    LNV_CHECK(strcmp(lnv_strbuf_cstr(&b), "0.1") == 0);
    lnv_strbuf_destroy(&b);
    (void)setlocale(LC_NUMERIC, saved);
}

/* ---- both ------------------------------------------------------------------------- */

static void js_write_random(LnvJsonWriter *w, uint64_t *seed, uint32_t depth, uint32_t *left)
{
    const uint64_t r = js_rand(seed);
    uint32_t kind = (uint32_t)(r % 10u), n, i;
    if (*left > 0u) --*left;
    if ((depth >= 12u || *left == 0u) && kind >= 6u) kind = 0u;
    switch (kind) {
    case 0: (void)lnv_json_write_null(w); return;
    case 1: (void)lnv_json_write_bool(w, (r & 1024u) != 0u); return;
    case 2: (void)lnv_json_write_i64(w, (int64_t)(js_rand(seed) >> (r % 60u)) - 1000); return;
    case 3: (void)lnv_json_write_u64(w, js_rand(seed)); return;
    case 4: (void)lnv_json_write_f64(w, (double)(int64_t)js_rand(seed) / 1048576.0); return;
    case 5: {
        char s[40];
        uint32_t len = (uint32_t)(js_rand(seed) % 40u);
        for (i = 0; i < len; ++i) s[i] = (char)(js_rand(seed) % 128u);
        (void)lnv_json_write_string_n(w, lnv_str_make(s, len));
        return;
    }
    default: break;
    }
    n = (uint32_t)(js_rand(seed) % 8u);
    if (kind < 8u) {
        (void)lnv_json_begin_array(w);
        for (i = 0; i < n; ++i) js_write_random(w, seed, depth + 1u, left);
        (void)lnv_json_end_array(w);
    } else {
        (void)lnv_json_begin_object(w);
        for (i = 0; i < n; ++i) {
            char key[8];
            (void)snprintf(key, sizeof(key), "k%u", (unsigned)(js_rand(seed) % 4u));
            (void)lnv_json_write_key(w, key);
            js_write_random(w, seed, depth + 1u, left);
        }
        (void)lnv_json_end_object(w);
    }
}

/* Random documents: writing, reading and copying gives the same text, however it was laid out. */
static void test_json_round_trip(void)
{
    uint64_t seed = 88172645463325252ull;
    uint32_t round;
    LnvStrBuf a, b, c;
    lnv_strbuf_init(&a, NULL);
    lnv_strbuf_init(&b, NULL);
    lnv_strbuf_init(&c, NULL);
    for (round = 0; round < 2000u; ++round) {
        LnvJsonWriter w;
        LnvJsonDoc *doc = NULL;
        uint32_t left = 200u;
        lnv_strbuf_clear(&a);
        lnv_strbuf_clear(&b);
        lnv_strbuf_clear(&c);
        (void)lnv_json_writer_init(&w, &a, 0u);
        js_write_random(&w, &seed, 0u, &left);
        LNV_REQUIRE(lnv_json_writer_finish(&w) == LNV_OK);
        LNV_REQUIRE(lnv_json_parse(NULL, a.data, a.len, NULL, &doc, NULL) == LNV_OK);
        (void)lnv_json_writer_init(&w, &b, round % 9u);
        (void)lnv_json_write_value(&w, lnv_json_root(doc));
        LNV_CHECK_OK(lnv_json_writer_finish(&w));
        lnv_json_doc_destroy(doc);
        doc = NULL;
        LNV_REQUIRE(lnv_json_parse(NULL, b.data, b.len, NULL, &doc, NULL) == LNV_OK);
        (void)lnv_json_writer_init(&w, &c, 0u);
        (void)lnv_json_write_value(&w, lnv_json_root(doc));
        LNV_CHECK_OK(lnv_json_writer_finish(&w));
        lnv_json_doc_destroy(doc);
        LNV_REQUIRE(a.len == c.len && memcmp(a.data, c.data, a.len) == 0);
    }
    lnv_strbuf_destroy(&a);
    lnv_strbuf_destroy(&b);
    lnv_strbuf_destroy(&c);
}

/* Every prefix of a text, and the text with one byte changed: no crash, no read past the end (the copy has no room). */
static void test_json_damaged(void)
{
    static const char text[] = "// c\n{\"a\\u4f60\\ud83d\\ude00\":[1,-2.5e-3,true,false,null,\"\\n\xE4\xBD\xA0\"],\"b\":{\"c\":{},},/*x*/\"b\":[[]]}";
    const size_t len = sizeof(text) - 1u;
    size_t i, k;
    LnvJsonParseDesc d = lnv_json_parse_desc_default();
    LnvJsonDoc *doc = NULL;
    LnvJsonError e;
    d.flags = LNV_JSON_ALLOW_COMMENTS | LNV_JSON_ALLOW_TRAILING_COMMAS;
    LNV_CHECK_OK(lnv_json_parse(NULL, text, len, &d, &doc, &e));
    lnv_json_doc_destroy(doc);
    for (i = 0; i < len; ++i) {
        char *copy = (char *)malloc(i > 0u ? i : 1u);
        LNV_REQUIRE(copy != NULL);
        memcpy(copy, text, i);
        LNV_CHECK_EQ_INT(lnv_json_parse(NULL, copy, i, &d, &doc, &e), LNV_ERR_PARSE);
        LNV_CHECK(e.offset <= i && e.line >= 1u && e.column >= 1u);
        free(copy);
    }
    for (i = 0; i < len; ++i) {
        for (k = 0; k < 256u; ++k) {
            char copy[sizeof(text)];
            LnvResult r;
            memcpy(copy, text, len);
            copy[i] = (char)k;
            d.flags = (LnvJsonParseFlags)(k % 8u);
            r = lnv_json_parse(NULL, copy, len, &d, &doc, &e);
            LNV_CHECK((r == LNV_OK) == (doc != NULL) && e.offset <= len);
            if (doc != NULL) (void)js_text(lnv_json_root(doc));
            lnv_json_doc_destroy(doc);
        }
    }
}

LNV_TEST_SUITE(json) = {
    {"json.values", test_json_values},
    {"json.wrong_type", test_json_wrong_type},
    {"json.numbers", test_json_numbers},
    {"json.errors", test_json_errors},
    {"json.accepted", test_json_accepted},
    {"json.strings", test_json_strings},
    {"json.limits", test_json_limits},
    {"json.memory", test_json_memory},
    {"json.duplicate_keys", test_json_duplicate_keys},
    {"json.threads", test_json_threads},
    {"json.write_text", test_json_write_text},
    {"json.write_order", test_json_write_order},
    {"json.write_errors", test_json_write_errors},
    {"json.write_memory", test_json_write_memory},
    {"json.write_callback", test_json_write_callback},
    {"json.write_f64", test_json_write_f64},
    {"json.locale", test_json_locale},
    {"json.round_trip", test_json_round_trip},
    {"json.damaged", test_json_damaged},
};
LNV_TEST_SUITE_COUNT(json);
