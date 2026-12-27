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

#include <string.h>

#define JSON_SMALL_OBJECT_ 32u        /* members; finding duplicate keys in a larger object needs memory. A power of two */
#define JSON_NO_PARENT_ UINT32_MAX
#define JSON_MAX_EXACT_U64_ UINT64_C(9007199254740992)   /* 2^53 */

/* Stored in LnvJsonValue.len for LNV_JSON_DOUBLE: exact-integer check done on the decimal text. */
#define JSON_DBL_NOT_WHOLE_ 0u
#define JSON_DBL_WHOLE_OK_  1u
#define JSON_DBL_OVERFLOW_  2u

/* Larger functions that are called from several places; copies of them would only make the program larger. */
#if defined(_MSC_VER) && !defined(__clang__)
#  define JSON_ONCE_ __declspec(noinline)
#else
#  define JSON_ONCE_
#endif

struct LnvJsonValue {
    uint32_t type;                    /* LnvJsonType; a key: its place in the text, for duplicate keys */
    uint32_t len;                     /* string bytes, items, members; integer: 1 if uint64-only; double: JSON_DBL_* */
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
    uint64_t seed;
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
static JSON_ONCE_ void json_skip_(JsonReader_ *r)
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
static JSON_ONCE_ LnvResult json_read_string_(JsonReader_ *r)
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

/* Pass the digits at `r->pos`; there has to be one. */
static JSON_ONCE_ bool json_pass_digits_(JsonReader_ *r)
{
    const size_t start = r->pos;
    while (json_is_digit_(json_peek_(r))) ++r->pos;
    return r->pos > start;
}

/* Classify a valid JSON number directly from its decimal text (without rounding through double). */
static uint32_t json_classify_double_(const char *s, size_t len)
{
    size_t i = 0u, int_len = 0u, dig = 0u, first = SIZE_MAX, last = 0u;
    int64_t exp_val = 0, low_pow, total_digits, z;
    uint64_t mag = 0u;
    bool exp_neg = false;
    if (i < len && s[i] == '-') ++i;
    while (i < len && json_is_digit_(s[i])) {
        if (s[i] != '0') {
            if (first == SIZE_MAX) first = dig;
            last = dig;
        }
        ++int_len;
        ++dig;
        ++i;
    }
    if (i < len && s[i] == '.') {
        ++i;
        while (i < len && json_is_digit_(s[i])) {
            if (s[i] != '0') {
                if (first == SIZE_MAX) first = dig;
                last = dig;
            }
            ++dig;
            ++i;
        }
    }
    if (first == SIZE_MAX) return JSON_DBL_WHOLE_OK_;
    if (i < len && (s[i] == 'e' || s[i] == 'E')) {
        /* Any exponent larger than len + 64 guarantees overflow (if positive) or fractional (if negative). */
        const int64_t cap = (int64_t)len + 64;
        ++i;
        if (i < len && (s[i] == '+' || s[i] == '-')) {
            exp_neg = s[i] == '-';
            ++i;
        }
        while (i < len && json_is_digit_(s[i])) {
            if (exp_val < cap) exp_val = exp_val * 10 + (int64_t)(s[i] - '0');
            ++i;
        }
        if (exp_neg) exp_val = -exp_val;
    }
    low_pow = (int64_t)int_len - 1 - (int64_t)last + exp_val;
    if (low_pow < 0) return JSON_DBL_NOT_WHOLE_;
    total_digits = (int64_t)int_len - (int64_t)first + exp_val;
    if (total_digits > 16) return JSON_DBL_OVERFLOW_;
    if (total_digits < 16) return JSON_DBL_WHOLE_OK_;
    /* Exactly 16 decimal digits: build the integer and compare against 2^53. */
    i = (s[0] == '-') ? 1u : 0u;
    dig = 0u;
    while (i < len && s[i] != 'e' && s[i] != 'E') {
        if (s[i] != '.') {
            if (dig >= first && dig <= last) mag = mag * 10u + (uint64_t)(s[i] - '0');
            ++dig;
        }
        ++i;
    }
    for (z = 0; z < low_pow; ++z) mag *= 10u;
    return mag <= JSON_MAX_EXACT_U64_ ? JSON_DBL_WHOLE_OK_ : JSON_DBL_OVERFLOW_;
}

static LnvResult json_read_number_(JsonReader_ *r)
{
    const size_t start = r->pos;
    const bool negative = r->text[start] == '-';
    const uint64_t limit = negative ? (uint64_t)INT64_MAX + 1u : UINT64_MAX;
    const char *digit;
    uint64_t n = 0;
    bool integer = true, ok;
    double d = 0.0;
    LnvJsonValue *v;

    if (negative) ++r->pos;
    digit = r->text + r->pos;
    ok = json_pass_digits_(r);
    if (ok && *digit == '0' && digit + 1 < r->text + r->pos) {
        return json_fail_(r, LNV_ERR_PARSE, (size_t)(digit - r->text) + 1u, "a number must not start with 0");
    }
    for (; digit < r->text + r->pos && integer; ++digit) {
        const uint64_t add = (uint64_t)(*digit - '0');
        integer = n <= (limit - add) / 10u;
        n = n * 10u + add;
    }
    if (ok && json_peek_(r) == '.') {
        integer = false;
        ++r->pos;
        ok = json_pass_digits_(r);
    }
    if (ok && (json_peek_(r) == 'e' || json_peek_(r) == 'E')) {
        integer = false;
        ++r->pos;
        if (json_peek_(r) == '+' || json_peek_(r) == '-') ++r->pos;
        ok = json_pass_digits_(r);
    }
    if (!ok) return json_fail_(r, LNV_ERR_PARSE, r->pos, "expected a digit");
    integer = integer && !(negative && n == 0u);
    if (!integer && lnv_parse_f64(r->text + start, r->pos - start, &d, NULL) != LNV_OK) {
        return json_fail_(r, LNV_ERR_LIMIT_EXCEEDED, start, "number too large or too long");
    }
    v = json_push_(r, integer ? LNV_JSON_INTEGER : LNV_JSON_DOUBLE);
    if (integer) {
        v->len = !negative && n > (uint64_t)INT64_MAX ? 1u : 0u;
        v->u.u = negative ? 0u - n : n;
    } else {
        v->len = json_classify_double_(r->text + start, r->pos - start);
        v->u.d = d;
    }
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

/* Fails at the first key that was there before. `members` are keys and values in turn. */
static LnvResult json_check_keys_(JsonReader_ *r, const LnvJsonValue *members, uint32_t count)
{
    uint32_t small[2u * JSON_SMALL_OBJECT_];
    uint32_t *table = small;   /* at most half full; the number of a member plus one, or 0 */
    uint32_t size = 2u * JSON_SMALL_OBJECT_, i;
    LnvResult result = LNV_OK;
    while (size / 2u < count) size *= 2u;
    if (count > JSON_SMALL_OBJECT_) {
        table = (uint32_t *)lnv_alloc(r->allocator, (size_t)size * sizeof(uint32_t), LNV_ALIGNOF(uint32_t));
        if (table == NULL) return LNV_ERR_OUT_OF_MEMORY;
    }
    memset(table, 0, (size_t)size * sizeof(uint32_t));
    for (i = 0; i < count && result == LNV_OK; ++i) {
        const LnvJsonValue *key = &members[2u * i];
        /* Nobody who writes the text knows the seed, which makes it hard to choose keys that all end up in one place. */
        uint32_t at = (uint32_t)lnv_hash_bytes(key->u.text, key->len, r->seed) & (size - 1u);
        for (; table[at] != 0u; at = (at + 1u) & (size - 1u)) {
            const LnvJsonValue *other = &members[2u * (table[at] - 1u)];
            if (other->len == key->len && memcmp(other->u.text, key->u.text, key->len) == 0) {
                result = json_fail_(r, LNV_ERR_INVALID_DATA, key->type, "duplicate key");
                break;
            }
        }
        table[at] = i + 1u;
    }
    if (table != small) lnv_free(r->allocator, table, (size_t)size * sizeof(uint32_t), LNV_ALIGNOF(uint32_t));
    return result;
}

/* The innermost open array or object is complete. */
static LnvResult json_close_(JsonReader_ *r)
{
    LnvJsonValue *const v = &r->values[r->open];
    const uint32_t count = r->used - r->open - 1u;
    const uint32_t parent = (uint32_t)v->u.parent;
    ++r->pos;
    v->len = v->type == LNV_JSON_OBJECT ? count / 2u : count;
    if (v->type == LNV_JSON_OBJECT && (r->flags & LNV_JSON_REJECT_DUPLICATE_KEYS) != 0u) {
        LnvResult result = json_check_keys_(r, v + 1, v->len);
        if (result != LNV_OK) return result;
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

/* Line and column are only counted when there is an error. The text before it is valid UTF-8. */
static void json_describe_error_(const JsonReader_ *r, LnvJsonError *e)
{
    size_t i;
    e->line = 1u;
    e->column = 1u;
    e->offset = r->error_offset;
    for (i = r->first; i < r->error_offset; ++i) {
        const char c = r->text[i];
        if (c == '\n' || (c == '\r' && !(i + 1u < r->len && r->text[i + 1u] == '\n'))) {
            ++e->line;
            e->column = 1u;
        } else if (((unsigned char)c & 0xC0u) != 0x80u) {   /* not the rest of a character */
            ++e->column;
        }
    }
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
    r->seed = (uint64_t)lnv_time_now_ns() ^ (uint64_t)(uintptr_t)doc;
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

static bool json_desc_ok_(const LnvJsonParseDesc *d)
{
    return (d->flags & ~(LNV_JSON_ALLOW_COMMENTS | LNV_JSON_ALLOW_TRAILING_COMMAS | LNV_JSON_REJECT_DUPLICATE_KEYS)) == 0u &&
           d->max_bytes <= LNV_JSON_LIMIT_BYTES && d->max_depth <= LNV_JSON_LIMIT_DEPTH && d->max_values <= LNV_JSON_LIMIT_VALUES;
}

LnvResult lnv_json_parse(const LnvAllocator *allocator, const char *text, size_t len,
                         const LnvJsonParseDesc *desc, LnvJsonDoc **out_doc, LnvJsonError *out_error)
{
    JsonReader_ r;
    size_t max_bytes = 0;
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
    if (desc != NULL) {
        LNV_VERIFY_ARG(LNV_DESC_HAS(desc, LnvJsonParseDesc, max_values) && json_desc_ok_(desc));
        r.flags = desc->flags;
        max_bytes = desc->max_bytes;
        r.max_depth = desc->max_depth;
        r.max_values = desc->max_values;
    }
    if (max_bytes == 0u) max_bytes = LNV_JSON_DEFAULT_MAX_BYTES;
    if (r.max_depth == 0u) r.max_depth = LNV_JSON_DEFAULT_MAX_DEPTH;
    if (r.max_values == 0u) r.max_values = LNV_JSON_DEFAULT_MAX_VALUES;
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

/* A whole number in two's complement. */
static JSON_ONCE_ LnvResult json_whole_(const LnvJsonValue *value, uint64_t *out, bool *out_negative)
{
    int64_t n;
    LnvResult r;
    if (lnv_json_type(value) == LNV_JSON_INTEGER) {
        *out = value->u.u;
        *out_negative = value->len == 0u && value->u.i < 0;
        return LNV_OK;
    }
    r = json_expect_(value, LNV_JSON_DOUBLE);
    if (r != LNV_OK) return r;
    if (value->len == JSON_DBL_NOT_WHOLE_) return LNV_ERR_INVALID_DATA;
    if (value->len != JSON_DBL_WHOLE_OK_) return LNV_ERR_OVERFLOW;
    n = (int64_t)value->u.d;
    *out = (uint64_t)n;
    *out_negative = n < 0;
    return LNV_OK;
}

LnvResult lnv_json_get_i64(const LnvJsonValue *value, int64_t *out)
{
    uint64_t v = 0;
    bool negative = false;
    LnvResult r;
    LNV_VERIFY_ARG(out != NULL);
    r = json_whole_(value, &v, &negative);
    if (r == LNV_OK && !negative && v > (uint64_t)INT64_MAX) r = LNV_ERR_OVERFLOW;
    *out = r == LNV_OK ? (int64_t)v : 0;
    return r;
}

LnvResult lnv_json_get_u64(const LnvJsonValue *value, uint64_t *out)
{
    bool negative = false;
    LnvResult r;
    LNV_VERIFY_ARG(out != NULL);
    *out = 0;
    r = json_whole_(value, out, &negative);
    if (r != LNV_OK || !negative) return r;
    *out = 0;
    return LNV_ERR_OVERFLOW;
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
    LnvStr s;
    LnvResult r;
    LNV_VERIFY_ARG(out != NULL);
    r = lnv_json_get_string(value, &s);
    if (r == LNV_OK && strlen(s.ptr) != s.len) r = LNV_ERR_INVALID_DATA;
    *out = r == LNV_OK ? s.ptr : "";
    return r;
}
