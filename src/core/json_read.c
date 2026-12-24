/*
 * Lunivect Core - reading JSON (RFC 8259; design: RFC-0039 section 3.1).
 * SPDX-License-Identifier: MIT
 *
 * Two passes. The first one checks UTF-8 and the limits and counts the values and the bytes of the strings. Then there is
 * one allocation: the document, all values, all strings. The second pass fills it:
 *
 *     | document | values of open arrays and objects ->      <- contents of finished ones | strings -> |
 *
 * A finished array or object moves its contents from the end of the left part to the start of the right part. Each value
 * is in one of the two, so they cannot meet, and nothing recurses.
 */
#include "lunivect/core/json.h"
#include "lunivect/core/overflow.h"
#include "lunivect/core/time.h"

#include <math.h>
#include <string.h>

#define JSON_MAX_NUMBER_BYTES_ 127u   /* what lnv_parse_f64 takes */
#define JSON_MAX_COMPARED_KEYS_ 32u   /* larger objects use a hash table to find duplicate keys */
#define JSON_NO_PARENT_ UINT32_MAX
#define JSON_MAX_EXACT_ 9007199254740992.0   /* 2^53 */

struct LnvJsonValue {
    uint32_t type;                    /* LnvJsonType; a key of an object that is still open: its place in the text */
    uint32_t len;                     /* bytes of a string, items, members; an integer: 1 if only uint64_t holds it */
    union {
        bool b;
        int64_t i;
        uint64_t u;
        double d;
        const char *text;             /* ends with NUL */
        const LnvJsonValue *items;    /* an object: key, value, key, value... */
        uint64_t parent;              /* while it is open */
    } u;
};
LNV_STATIC_ASSERT(sizeof(LnvJsonValue) == 16u, "RFC-0039: 16 bytes per value");

struct LnvJsonDoc {
    const LnvAllocator *allocator;
    size_t bytes;
    const LnvJsonValue *root;
};
#define JSON_DOC_BYTES_ ((sizeof(LnvJsonDoc) + 15u) & ~(size_t)15u)
LNV_STATIC_ASSERT(JSON_DOC_BYTES_ <= 64u, "RFC-0039: at most 64 bytes per document");

typedef struct JsonReader_ {
    const char *text;
    size_t len, pos;
    size_t first;                     /* after the byte order mark */
    LnvJsonParseFlags flags;
    uint32_t max_depth, max_values;
    const LnvAllocator *allocator;
    LnvJsonValue *values;
    uint32_t used;                    /* end of the open values */
    uint32_t done;                    /* start of the finished contents */
    uint32_t open;                    /* innermost open array or object, or JSON_NO_PARENT_ */
    char *strings;
    size_t error_offset;
    const char *message;
} JsonReader_;

static LnvResult json_fail_(JsonReader_ *r, LnvResult result, size_t offset, const char *message)
{
    r->error_offset = offset;
    r->message = message;
    return result;
}

static bool json_is_space_(char c)
{
    return c == ' ' || c == '\n' || c == '\r' || c == '\t';
}

static bool json_is_digit_(char c)
{
    return c >= '0' && c <= '9';
}

static bool json_ends_word_(char c)
{
    return json_is_space_(c) || c == ',' || c == ':' || c == ']' || c == '}' || c == '[' || c == '{' || c == '"' || c == '/';
}

/* The end of the comment that starts at `i`, `i` itself if there is none, or SIZE_MAX if it does not end. */
static size_t json_comment_end_(const JsonReader_ *r, size_t i)
{
    size_t k = i + 2u;
    if (k > r->len || r->text[i] != '/') return i;
    if (r->text[i + 1u] == '/') {
        while (k < r->len && r->text[k] != '\n' && r->text[k] != '\r') ++k;
        return k;
    }
    if (r->text[i + 1u] != '*') return i;
    for (; k + 1u < r->len; ++k) {
        if (r->text[k] == '*' && r->text[k + 1u] == '/') return k + 2u;
    }
    return SIZE_MAX;
}

/* Skip white space and, if allowed, comments. A comment without an end stays; the next step fails there. */
static void json_skip_(JsonReader_ *r)
{
    for (;;) {
        size_t end;
        while (r->pos < r->len && json_is_space_(r->text[r->pos])) ++r->pos;
        if ((r->flags & LNV_JSON_ALLOW_COMMENTS) == 0u) return;
        end = json_comment_end_(r, r->pos);
        if (end == r->pos || end == SIZE_MAX) return;
        r->pos = end;
    }
}

static char json_peek_(const JsonReader_ *r)
{
    return r->pos < r->len ? r->text[r->pos] : '\0';
}

/* First pass. Every value and key of the second pass starts at a place that is counted here, also in a wrong text. */
static LnvResult json_measure_(JsonReader_ *r, uint32_t *out_values, size_t *out_string_bytes)
{
    const char *const s = r->text;
    const size_t len = r->len;
    uint32_t count = 0, depth = 0;
    size_t bytes = 0, i = r->first;
    while (i < len) {
        const char c = s[i];
        const size_t start = i;
        if (json_is_space_(c) || c == ',' || c == ':') { ++i; continue; }
        if (c == ']' || c == '}') {
            if (depth > 0u) --depth;
            ++i;
            continue;
        }
        if (c == '/' && (r->flags & LNV_JSON_ALLOW_COMMENTS) != 0u) {
            i = json_comment_end_(r, i);
            if (i == SIZE_MAX) break;
            if (i > start) continue;
        }
        if (c == '[' || c == '{') {
            if (++depth > r->max_depth) return json_fail_(r, LNV_ERR_LIMIT_EXCEEDED, i, "nested too deeply");
            ++i;
        } else if (c == '"') {
            for (++i; i < len && s[i] != '"'; ++i) {
                if (s[i] == '\\') ++i;
            }
            if (i > len) i = len;
            bytes += i - start;   /* without the quotes, with NUL */
            ++i;
        } else {
            for (++i; i < len && !json_ends_word_(s[i]); ++i) { }
        }
        if (++count > r->max_values) return json_fail_(r, LNV_ERR_LIMIT_EXCEEDED, start, "too many values");
    }
    *out_values = count;
    *out_string_bytes = bytes;
    return LNV_OK;
}

static LnvJsonValue *json_push_(JsonReader_ *r, LnvJsonType type)
{
    LnvJsonValue *v = &r->values[r->used];
    LNV_ASSERT(r->used < r->done);
    ++r->used;
    v->type = type;
    v->len = 0;
    v->u.u = 0;
    return v;
}

/* Four hex digits at `i`; UINT32_MAX if they are not there. */
static uint32_t json_hex4_(const JsonReader_ *r, size_t i)
{
    uint32_t v = 0, k;
    if (r->len - i < 4u) return UINT32_MAX;
    for (k = 0; k < 4u; ++k) {
        const char c = r->text[i + k];
        if (json_is_digit_(c)) v = v * 16u + (uint32_t)(c - '0');
        else if (c >= 'a' && c <= 'f') v = v * 16u + (uint32_t)(c - 'a') + 10u;
        else if (c >= 'A' && c <= 'F') v = v * 16u + (uint32_t)(c - 'A') + 10u;
        else return UINT32_MAX;
    }
    return v;
}

/* The escape at `r->pos` (a backslash). */
static LnvResult json_read_escape_(JsonReader_ *r, char **io_out)
{
    static const char names[] = "\"\\/bfnrt", codes[] = "\"\\/\b\f\n\r\t";
    const size_t start = r->pos;
    const char c = start + 1u < r->len ? r->text[start + 1u] : '\0';
    const char *found = c != '\0' ? strchr(names, c) : NULL;
    uint32_t cp;
    if (found != NULL) {
        *(*io_out)++ = codes[found - names];
        r->pos += 2u;
        return LNV_OK;
    }
    if (c != 'u') return json_fail_(r, LNV_ERR_PARSE, start, "unknown escape");
    cp = json_hex4_(r, start + 2u);
    if (cp == UINT32_MAX) return json_fail_(r, LNV_ERR_PARSE, start, "\\u needs four hex digits");
    r->pos += 6u;
    if (cp >= 0xD800u && cp <= 0xDFFFu) {
        uint32_t low = UINT32_MAX;
        if (cp < 0xDC00u && r->len - r->pos >= 2u && r->text[r->pos] == '\\' && r->text[r->pos + 1u] == 'u') {
            low = json_hex4_(r, r->pos + 2u);
        }
        if (low < 0xDC00u || low > 0xDFFFu) return json_fail_(r, LNV_ERR_PARSE, start, "half of a surrogate pair");
        cp = 0x10000u + ((cp - 0xD800u) << 10) + (low - 0xDC00u);
        r->pos += 6u;
    }
    *io_out += lnv_utf8_encode(cp, *io_out);
    return LNV_OK;
}

/* The string at `r->pos` (a quote) becomes the next value. */
static LnvResult json_read_string_(JsonReader_ *r)
{
    const size_t start = r->pos;
    char *const text = r->strings;
    char *out = text;
    LnvJsonValue *v;
    ++r->pos;
    for (;;) {
        const size_t run = r->pos;
        unsigned char c = 0;
        size_t i = run;
        while (i < r->len) {
            c = (unsigned char)r->text[i];
            if (c == '"' || c == '\\' || c < 0x20u) break;
            ++i;
        }
        memcpy(out, r->text + run, i - run);
        out += i - run;
        r->pos = i;
        if (i >= r->len || (c == '\\' && i + 1u >= r->len)) return json_fail_(r, LNV_ERR_PARSE, start, "string without an end");
        if (c == '"') break;
        if (c == '\\') {
            LnvResult result = json_read_escape_(r, &out);
            if (result != LNV_OK) return result;
        } else {
            return json_fail_(r, LNV_ERR_PARSE, i, "control character in a string");
        }
    }
    ++r->pos;
    *out++ = '\0';
    r->strings = out;
    v = json_push_(r, LNV_JSON_STRING);
    v->len = (uint32_t)(out - text) - 1u;
    v->u.text = text;
    return LNV_OK;
}

static LnvResult json_read_number_(JsonReader_ *r)
{
    const size_t start = r->pos;
    const bool negative = r->text[start] == '-';
    const uint64_t limit = negative ? (uint64_t)INT64_MAX + 1u : UINT64_MAX;
    uint64_t n = 0;
    bool integer = true;
    size_t i = start + (negative ? 1u : 0u), consumed = 0;
    double d = 0.0;
    LnvJsonValue *v;
    LnvResult result;

    if (i >= r->len || !json_is_digit_(r->text[i])) return json_fail_(r, LNV_ERR_PARSE, i, "expected a digit");
    if (r->text[i] == '0' && i + 1u < r->len && json_is_digit_(r->text[i + 1u])) {
        return json_fail_(r, LNV_ERR_PARSE, i + 1u, "a number must not start with 0");
    }
    for (; i < r->len && json_is_digit_(r->text[i]); ++i) {
        const uint64_t digit = (uint64_t)(r->text[i] - '0');
        if (n > (limit - digit) / 10u) integer = false;
        else n = n * 10u + digit;
    }
    if (i < r->len && r->text[i] == '.') {
        integer = false;
        ++i;
        if (i >= r->len || !json_is_digit_(r->text[i])) return json_fail_(r, LNV_ERR_PARSE, i, "expected a digit");
        while (i < r->len && json_is_digit_(r->text[i])) ++i;
    }
    if (i < r->len && (r->text[i] == 'e' || r->text[i] == 'E')) {
        integer = false;
        ++i;
        if (i < r->len && (r->text[i] == '+' || r->text[i] == '-')) ++i;
        if (i >= r->len || !json_is_digit_(r->text[i])) return json_fail_(r, LNV_ERR_PARSE, i, "expected a digit");
        while (i < r->len && json_is_digit_(r->text[i])) ++i;
    }
    if (i - start > JSON_MAX_NUMBER_BYTES_) return json_fail_(r, LNV_ERR_LIMIT_EXCEEDED, start, "number too long");
    r->pos = i;
    if (integer && !(negative && n == 0u)) {
        v = json_push_(r, LNV_JSON_INTEGER);
        v->len = !negative && n > (uint64_t)INT64_MAX ? 1u : 0u;
        v->u.u = negative ? 0u - n : n;
        return LNV_OK;
    }
    result = lnv_parse_f64(r->text + start, i - start, &d, &consumed);
    if (result != LNV_OK || !isfinite(d)) return json_fail_(r, LNV_ERR_LIMIT_EXCEEDED, start, "number too large");
    LNV_ASSERT(consumed == i - start);
    v = json_push_(r, LNV_JSON_DOUBLE);
    v->u.d = d;
    return LNV_OK;
}

static bool json_take_word_(JsonReader_ *r, const char *word, size_t len)
{
    if (r->len - r->pos < len || memcmp(r->text + r->pos, word, len) != 0) return false;
    r->pos += len;
    return true;
}

static LnvResult json_read_value_(JsonReader_ *r, bool *out_opened)
{
    const char c = json_peek_(r);
    if (c == '"') return json_read_string_(r);
    if (c == '-' || json_is_digit_(c)) return json_read_number_(r);
    if (c == '[' || c == '{') {
        json_push_(r, c == '[' ? LNV_JSON_ARRAY : LNV_JSON_OBJECT)->u.parent = r->open;
        r->open = r->used - 1u;
        ++r->pos;
        *out_opened = true;
        return LNV_OK;
    }
    if (json_take_word_(r, "null", 4u)) {
        (void)json_push_(r, LNV_JSON_NULL);
        return LNV_OK;
    }
    if (json_take_word_(r, "true", 4u)) {
        json_push_(r, LNV_JSON_BOOL)->u.b = true;
        return LNV_OK;
    }
    if (json_take_word_(r, "false", 5u)) {
        (void)json_push_(r, LNV_JSON_BOOL);
        return LNV_OK;
    }
    return json_fail_(r, LNV_ERR_PARSE, r->pos, r->pos < r->len ? "expected a value" : "the text ends too early");
}

static LnvResult json_read_key_(JsonReader_ *r)
{
    const size_t start = r->pos;
    LnvResult result;
    if (json_peek_(r) != '"') return json_fail_(r, LNV_ERR_PARSE, start, "expected a key in quotes");
    result = json_read_string_(r);
    if (result != LNV_OK) return result;
    r->values[r->used - 1u].type = (uint32_t)start;
    json_skip_(r);
    if (json_peek_(r) != ':') return json_fail_(r, LNV_ERR_PARSE, r->pos, "expected ':'");
    ++r->pos;
    json_skip_(r);
    return LNV_OK;
}

static bool json_same_text_(const LnvJsonValue *a, const LnvJsonValue *b)
{
    return a->len == b->len && memcmp(a->u.text, b->u.text, a->len) == 0;
}

/* Fails at the first key that was there before. `members` are keys and values in turn. */
static LnvResult json_check_keys_(JsonReader_ *r, const LnvJsonValue *members, uint32_t count)
{
    uint32_t i, k;
    LnvResult result = LNV_OK;
    if (count <= JSON_MAX_COMPARED_KEYS_) {
        for (i = 1; i < count; ++i) {
            for (k = 0; k < i; ++k) {
                if (json_same_text_(&members[2u * i], &members[2u * k])) {
                    return json_fail_(r, LNV_ERR_INVALID_DATA, members[2u * i].type, "duplicate key");
                }
            }
        }
    } else {
        /* Nobody who writes the text can know the seed, so nobody can choose keys that all collide. */
        const uint64_t seed = lnv_hash_u64((uint64_t)lnv_time_now_ns()) ^ lnv_hash_u64((uint64_t)(uintptr_t)members);
        LnvHashMapU64 map;   /* hash, or the next free number after it -> member */
        lnv_hashmap_u64_init(&map, r->allocator);
        result = lnv_hashmap_u64_reserve(&map, count);
        for (i = 0; i < count && result == LNV_OK; ++i) {
            const LnvJsonValue *key = &members[2u * i];
            uint64_t hash = lnv_hash_bytes(key->u.text, key->len, seed), other = 0;
            while (lnv_hashmap_u64_get(&map, hash, &other)) {
                if (json_same_text_(key, &members[2u * (uint32_t)other])) {
                    result = json_fail_(r, LNV_ERR_INVALID_DATA, key->type, "duplicate key");
                    break;
                }
                ++hash;
            }
            if (result == LNV_OK) result = lnv_hashmap_u64_set(&map, hash, i);
        }
        lnv_hashmap_u64_destroy(&map);
        if (result != LNV_OK && result != LNV_ERR_INVALID_DATA) result = json_fail_(r, LNV_ERR_OUT_OF_MEMORY, 0u, "out of memory");
    }
    return result;
}

/* The innermost open array or object is complete. */
static LnvResult json_close_(JsonReader_ *r)
{
    LnvJsonValue *const v = &r->values[r->open];
    const uint32_t count = r->used - r->open - 1u;
    const uint32_t parent = (uint32_t)v->u.parent;
    ++r->pos;
    v->len = count;
    if (v->type == LNV_JSON_OBJECT) {
        uint32_t i;
        v->len = count / 2u;
        if ((r->flags & LNV_JSON_REJECT_DUPLICATE_KEYS) != 0u) {
            LnvResult result = json_check_keys_(r, v + 1, v->len);
            if (result != LNV_OK) return result;
        }
        for (i = 1; i < count; i += 2u) v[i].type = LNV_JSON_STRING;
    }
    r->done -= count;
    r->used -= count;
    memmove(&r->values[r->done], v + 1, (size_t)count * sizeof(LnvJsonValue));
    v->u.items = &r->values[r->done];
    r->open = parent;
    return LNV_OK;
}

/* Second pass. */
static LnvResult json_read_text_(JsonReader_ *r)
{
    json_skip_(r);
    for (;;) {
        bool opened = false;   /* the value was the start of an array or object, which has nothing in it yet */
        LnvResult result = json_read_value_(r, &opened);
        if (result != LNV_OK) return result;
        /* Go on to the next value: close what ends here, pass the comma and the key. */
        for (;;) {
            bool object;
            char c;
            json_skip_(r);
            if (r->open == JSON_NO_PARENT_) {
                return r->pos < r->len ? json_fail_(r, LNV_ERR_PARSE, r->pos, "text after the end of the value") : LNV_OK;
            }
            object = r->values[r->open].type == LNV_JSON_OBJECT;
            c = json_peek_(r);
            if (!opened && c == ',') {
                ++r->pos;
                json_skip_(r);
                c = (r->flags & LNV_JSON_ALLOW_TRAILING_COMMAS) != 0u ? json_peek_(r) : '\0';
                opened = true;   /* here the same is allowed as after the opening bracket */
            }
            if (c == (object ? '}' : ']')) {
                result = json_close_(r);
                if (result != LNV_OK) return result;
                opened = false;
                continue;
            }
            if (!opened) {
                return json_fail_(r, LNV_ERR_PARSE, r->pos, r->pos >= r->len ? "the text ends too early" : object ? "expected ',' or '}'" : "expected ',' or ']'");
            }
            if (object) {
                result = json_read_key_(r);
                if (result != LNV_OK) return result;
            }
            break;
        }
    }
}

/* Line and column are only counted when there is an error. */
static void json_describe_error_(const JsonReader_ *r, LnvJsonError *e)
{
    size_t i, line_start = r->first < r->error_offset ? r->first : r->error_offset;
    e->line = 1u;
    for (i = line_start; i < r->error_offset; ++i) {
        const char c = r->text[i];
        if (c == '\n' || (c == '\r' && !(i + 1u < r->len && r->text[i + 1u] == '\n'))) {
            ++e->line;
            line_start = i + 1u;
        }
    }
    e->column = 1u + (uint32_t)lnv_utf8_count(r->text + line_start, r->error_offset - line_start);
    e->offset = r->error_offset;
}

static LnvResult json_parse_(JsonReader_ *r, LnvJsonDoc **out_doc)
{
    uint32_t count = 0;
    size_t string_bytes = 0, bytes = 0, bad = 0;
    LnvJsonDoc *doc;
    LnvResult result;
    if (r->len >= 3u && memcmp(r->text, "\xEF\xBB\xBF", 3u) == 0) r->first = 3u;
    if (!lnv_utf8_validate(r->text, r->len, &bad)) return json_fail_(r, LNV_ERR_PARSE, bad, "invalid UTF-8");
    result = json_measure_(r, &count, &string_bytes);
    if (result != LNV_OK) return result;
    if (lnv_mul_overflow_size(count, sizeof(LnvJsonValue), &bytes) || lnv_add_overflow_size(bytes, string_bytes, &bytes) ||
        lnv_add_overflow_size(bytes, JSON_DOC_BYTES_, &bytes)) {
        return LNV_ERR_OUT_OF_MEMORY;
    }
    doc = (LnvJsonDoc *)lnv_alloc(r->allocator, bytes, LNV_ALIGNOF(LnvJsonValue));
    if (doc == NULL) return LNV_ERR_OUT_OF_MEMORY;
    doc->allocator = r->allocator;
    doc->bytes = bytes;
    r->values = (LnvJsonValue *)(void *)((char *)doc + JSON_DOC_BYTES_);
    r->strings = (char *)(r->values + count);
    r->pos = r->first;
    r->done = count;
    r->open = JSON_NO_PARENT_;
    doc->root = r->values;
    result = json_read_text_(r);
    if (result != LNV_OK) {
        lnv_json_doc_destroy(doc);
        return result;
    }
    LNV_ASSERT(r->used == 1u && r->done == 1u && r->strings <= (char *)doc + bytes);
    *out_doc = doc;
    return LNV_OK;
}

LnvResult lnv_json_parse(const LnvAllocator *allocator, const char *text, size_t len,
                         const LnvJsonParseDesc *desc, LnvJsonDoc **out_doc, LnvJsonError *out_error)
{
    JsonReader_ r;
    size_t max_bytes = LNV_JSON_DEFAULT_MAX_BYTES;
    LnvResult result;
    memset(&r, 0, sizeof(r));
    r.message = "";
    if (out_doc != NULL) *out_doc = NULL;
    if (out_error != NULL) {
        memset(out_error, 0, sizeof(*out_error));
        out_error->message = "invalid argument";
    }
    LNV_VERIFY_ARG(out_doc != NULL && (text != NULL || len == 0u));
    r.text = text != NULL ? text : "";
    r.len = len;
    r.allocator = allocator != NULL ? allocator : lnv_default_allocator();
    r.max_depth = LNV_JSON_DEFAULT_MAX_DEPTH;
    r.max_values = LNV_JSON_DEFAULT_MAX_VALUES;
    if (desc != NULL) {
        LNV_VERIFY_ARG(LNV_DESC_HAS(desc, LnvJsonParseDesc, max_values));
        LNV_VERIFY_ARG((desc->flags & ~(LNV_JSON_ALLOW_COMMENTS | LNV_JSON_ALLOW_TRAILING_COMMAS | LNV_JSON_REJECT_DUPLICATE_KEYS)) == 0u);
        LNV_VERIFY_ARG(desc->max_bytes <= LNV_JSON_LIMIT_BYTES && desc->max_depth <= LNV_JSON_LIMIT_DEPTH &&
                       desc->max_values <= LNV_JSON_LIMIT_VALUES);
        r.flags = desc->flags;
        if (desc->max_bytes != 0u) max_bytes = desc->max_bytes;
        if (desc->max_depth != 0u) r.max_depth = desc->max_depth;
        if (desc->max_values != 0u) r.max_values = desc->max_values;
    }
    if (len > max_bytes) {
        r.message = "text too long";
        result = LNV_ERR_LIMIT_EXCEEDED;
    } else {
        result = json_parse_(&r, out_doc);
        if (result == LNV_ERR_OUT_OF_MEMORY) r.message = "out of memory";
        else if (result != LNV_OK && out_error != NULL) json_describe_error_(&r, out_error);
    }
    if (out_error != NULL) out_error->message = r.message;
    return result;
}

void lnv_json_doc_destroy(LnvJsonDoc *doc)
{
    if (doc != NULL) lnv_free(doc->allocator, doc, doc->bytes, LNV_ALIGNOF(LnvJsonValue));
}

/* ==== Using a document ============================================================= */

const LnvJsonValue *lnv_json_root(const LnvJsonDoc *doc)
{
    return doc != NULL ? doc->root : NULL;
}

LnvJsonType lnv_json_type(const LnvJsonValue *value)
{
    return value != NULL ? value->type : LNV_JSON_NONE;
}

uint32_t lnv_json_count(const LnvJsonValue *value)
{
    const LnvJsonType type = lnv_json_type(value);
    return type == LNV_JSON_ARRAY || type == LNV_JSON_OBJECT ? value->len : 0u;
}

const LnvJsonValue *lnv_json_at(const LnvJsonValue *value, uint32_t index)
{
    if (index >= lnv_json_count(value)) return NULL;
    return value->type == LNV_JSON_OBJECT ? &value->u.items[2u * index + 1u] : &value->u.items[index];
}

LnvStr lnv_json_key_at(const LnvJsonValue *object, uint32_t index)
{
    if (lnv_json_type(object) != LNV_JSON_OBJECT || index >= object->len) return lnv_str_make("", 0u);
    return lnv_str_make(object->u.items[2u * index].u.text, object->u.items[2u * index].len);
}

const LnvJsonValue *lnv_json_find(const LnvJsonValue *object, const char *key)
{
    size_t len;
    uint32_t i;
    if (lnv_json_type(object) != LNV_JSON_OBJECT || key == NULL) return NULL;
    len = strlen(key);
    for (i = object->len; i > 0u; --i) {
        const LnvJsonValue *k = &object->u.items[2u * (i - 1u)];
        if (k->len == len && memcmp(k->u.text, key, len) == 0) return k + 1;
    }
    return NULL;
}

/* LNV_OK if there is a value of this type. */
static LnvResult json_expect_(const LnvJsonValue *value, LnvJsonType type)
{
    if (value == NULL) return LNV_ERR_NOT_FOUND;
    return value->type == type ? LNV_OK : LNV_ERR_INVALID_DATA;
}

LnvResult lnv_json_get_bool(const LnvJsonValue *value, bool *out)
{
    LnvResult r;
    LNV_VERIFY_ARG(out != NULL);
    r = json_expect_(value, LNV_JSON_BOOL);
    *out = r == LNV_OK && value->u.b;
    return r;
}

/* Of a number written with a fraction or exponent. */
static LnvResult json_whole_(const LnvJsonValue *value, int64_t *out)
{
    LnvResult r = json_expect_(value, LNV_JSON_DOUBLE);
    if (r != LNV_OK) return r;
    if (!(fabs(value->u.d) <= JSON_MAX_EXACT_)) return LNV_ERR_OVERFLOW;   /* all doubles above it are whole */
    if (value->u.d != floor(value->u.d)) return LNV_ERR_INVALID_DATA;
    *out = (int64_t)value->u.d;
    return LNV_OK;
}

LnvResult lnv_json_get_i64(const LnvJsonValue *value, int64_t *out)
{
    LNV_VERIFY_ARG(out != NULL);
    *out = 0;
    if (lnv_json_type(value) != LNV_JSON_INTEGER) return json_whole_(value, out);
    if (value->len != 0u) return LNV_ERR_OVERFLOW;
    *out = value->u.i;
    return LNV_OK;
}

LnvResult lnv_json_get_u64(const LnvJsonValue *value, uint64_t *out)
{
    LNV_VERIFY_ARG(out != NULL);
    *out = 0;
    if (lnv_json_type(value) != LNV_JSON_INTEGER) {
        int64_t whole = 0;
        LnvResult r = json_whole_(value, &whole);
        if (r != LNV_OK) return r;
        if (whole < 0) return LNV_ERR_OVERFLOW;
        *out = (uint64_t)whole;
        return LNV_OK;
    }
    if (value->len == 0u && value->u.i < 0) return LNV_ERR_OVERFLOW;
    *out = value->u.u;
    return LNV_OK;
}

LnvResult lnv_json_get_f64(const LnvJsonValue *value, double *out)
{
    LnvResult r;
    LNV_VERIFY_ARG(out != NULL);
    *out = 0.0;
    if (lnv_json_type(value) == LNV_JSON_INTEGER) {
        *out = value->len != 0u ? (double)value->u.u : (double)value->u.i;
        return LNV_OK;
    }
    r = json_expect_(value, LNV_JSON_DOUBLE);
    if (r == LNV_OK) *out = value->u.d;
    return r;
}

LnvResult lnv_json_get_string(const LnvJsonValue *value, LnvStr *out)
{
    LnvResult r;
    LNV_VERIFY_ARG(out != NULL);
    r = json_expect_(value, LNV_JSON_STRING);
    *out = r == LNV_OK ? lnv_str_make(value->u.text, value->len) : lnv_str_make("", 0u);
    return r;
}

LnvResult lnv_json_get_cstr(const LnvJsonValue *value, const char **out)
{
    LnvResult r;
    LNV_VERIFY_ARG(out != NULL);
    r = json_expect_(value, LNV_JSON_STRING);
    if (r == LNV_OK && strlen(value->u.text) != value->len) r = LNV_ERR_INVALID_DATA;
    *out = r == LNV_OK ? value->u.text : "";
    return r;
}
