/*
 * Lunivect Core - writing JSON (design: RFC-0039 section 3.2).
 * SPDX-License-Identifier: MIT
 *
 * The text is collected in a small block inside the writer and passed on when that is full; long pieces go past it.
 */
#include "lunivect/core/json.h"

#include <math.h>
#include <string.h>

#define JSON_READY_ 1u   /* init was called */
#define JSON_KEY_   2u   /* a key was written, its value comes next */
#define JSON_DONE_  4u   /* the outermost value was started */

/* All functions here end in the same few steps. Copied into each of them these would be most of the code. */
#if defined(_MSC_VER) && !defined(__clang__)
#  define JSON_SHARED_ __declspec(noinline)
#elif defined(__GNUC__)
#  define JSON_SHARED_ __attribute__((noinline))
#else
#  define JSON_SHARED_
#endif

/* Keep the first error. */
static LnvResult json_stop_(LnvJsonWriter *w, LnvResult result)
{
    if (w->result_ == LNV_OK) w->result_ = result;
    return w->result_;
}

static void json_pass_on_(LnvJsonWriter *w, const char *data, size_t len)
{
    if (len == 0u || w->result_ != LNV_OK) return;
    w->result_ = w->buffer_ != NULL ? lnv_strbuf_append(w->buffer_, lnv_str_make(data, len)) : w->write_(w->user_, data, len);
}

static JSON_SHARED_ void json_put_(LnvJsonWriter *w, const char *data, size_t len)
{
    if (len == 0u) return;
    if (len > sizeof(w->chunk_) - w->used_) {
        json_pass_on_(w, w->chunk_, w->used_);
        w->used_ = 0;
        if (len > sizeof(w->chunk_)) {
            json_pass_on_(w, data, len);
            return;
        }
    }
    memcpy(w->chunk_ + w->used_, data, len);
    w->used_ += (uint32_t)len;
}

static JSON_SHARED_ LnvResult json_init_(LnvJsonWriter *w, LnvStrBuf *out, LnvJsonWriteFn write, void *user, uint32_t indent)
{
    LNV_VERIFY_ARG(w != NULL);
    memset(w, 0, sizeof(*w));
    LNV_VERIFY_ARG((out != NULL || write != NULL) && indent <= 8u);
    w->buffer_ = out;
    w->start_ = out != NULL ? out->len : 0u;
    w->write_ = write;
    w->user_ = user;
    w->indent_ = indent;
    w->state_ = JSON_READY_;
    return LNV_OK;
}

LnvResult lnv_json_writer_init(LnvJsonWriter *w, LnvStrBuf *out, uint32_t indent)
{
    return json_init_(w, out, NULL, NULL, indent);
}

LnvResult lnv_json_writer_init_callback(LnvJsonWriter *w, LnvJsonWriteFn write, void *user, uint32_t indent)
{
    return json_init_(w, NULL, write, user, indent);
}

LnvResult lnv_json_writer_finish(LnvJsonWriter *w)
{
    LnvResult r;
    LNV_VERIFY_ARG(w != NULL);
    if ((w->state_ & JSON_READY_) == 0u) return LNV_ERR_PRECONDITION;
    if (w->depth_ != 0u || (w->state_ & JSON_DONE_) == 0u) (void)json_stop_(w, LNV_ERR_PRECONDITION);
    json_pass_on_(w, w->chunk_, w->used_);
    r = w->result_;
    if (r != LNV_OK && w->buffer_ != NULL && w->buffer_->len > w->start_) {
        w->buffer_->len = w->start_;
        w->buffer_->data[w->start_] = '\0';
    }
    w->state_ = 0;   /* nothing but init works now */
    return r;
}

/*
 * Every call comes through here first: can the next part stand here? Then the comma and the new line before it.
 * `part`: ':' a key, ',' a value, '[' or '{' the start of one, ']' or '}' its end.
 */
static JSON_SHARED_ LnvResult json_next_(LnvJsonWriter *w, char part)
{
    const bool end = part == ']' || part == '}', start = part == '[' || part == '{';
    bool in_object, after_key, allowed;
    uint64_t bit;
    uint32_t i;
    if (w == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if ((w->state_ & JSON_READY_) == 0u) return LNV_ERR_PRECONDITION;
    if (w->result_ != LNV_OK) return w->result_;
    bit = w->depth_ > 0u ? 1ull << (w->depth_ - 1u) : 0u;
    in_object = (w->objects_ & bit) != 0u;
    after_key = (w->state_ & JSON_KEY_) != 0u;
    if (end) allowed = bit != 0u && !after_key && in_object == (part == '}');
    else if (in_object) allowed = after_key == (part != ':');
    else allowed = part != ':' && (bit != 0u || (w->state_ & JSON_DONE_) == 0u);
    if (!allowed) return json_stop_(w, LNV_ERR_PRECONDITION);
    if (start && w->depth_ >= LNV_JSON_WRITER_MAX_DEPTH) return json_stop_(w, LNV_ERR_LIMIT_EXCEEDED);

    if (end) --w->depth_;
    else if (!after_key && (w->filled_ & bit) != 0u) json_put_(w, ",", 1u);
    if (w->indent_ != 0u && bit != 0u && !after_key && (!end || (w->filled_ & bit) != 0u)) {
        for (i = 0; i <= w->depth_; ++i) json_put_(w, i == 0u ? "\n" : "        ", i == 0u ? 1u : w->indent_);
    }
    w->filled_ |= bit;
    w->state_ = JSON_READY_ | JSON_DONE_ | (part == ':' ? JSON_KEY_ : 0u);
    if (start) {
        bit = 1ull << w->depth_++;
        w->filled_ &= ~bit;
        w->objects_ = part == '{' ? w->objects_ | bit : w->objects_ & ~bit;
    }
    if (start || end) json_put_(w, &part, 1u);
    return w->result_;
}

LnvResult lnv_json_begin_object(LnvJsonWriter *w) { return json_next_(w, '{'); }
LnvResult lnv_json_end_object(LnvJsonWriter *w) { return json_next_(w, '}'); }
LnvResult lnv_json_begin_array(LnvJsonWriter *w) { return json_next_(w, '['); }
LnvResult lnv_json_end_array(LnvJsonWriter *w) { return json_next_(w, ']'); }

/* A key or a string, with quotes and escapes. */
static JSON_SHARED_ LnvResult json_text_(LnvJsonWriter *w, LnvStr s, char part)
{
    static const char names[] = "btn?fr", hex[] = "0123456789abcdef";   /* 8 to 13 */
    char esc[6] = {'"'};
    size_t n = 1u, i = 0;
    LnvResult r = json_next_(w, part);
    if (r != LNV_OK) return r;
    if ((s.ptr == NULL && s.len > 0u) || !lnv_utf8_validate(s.ptr, s.len, NULL)) return json_stop_(w, LNV_ERR_INVALID_ARGUMENT);
    if (s.ptr == NULL) s.ptr = "";
    for (;;) {
        const size_t run = i;
        unsigned char c = 0;
        json_put_(w, esc, n);   /* the first quote, or what was escaped */
        while (i < s.len && (c = (unsigned char)s.ptr[i]) >= 0x20u && c != '"' && c != '\\') ++i;
        json_put_(w, s.ptr + run, i - run);
        if (i == s.len) break;
        ++i;
        esc[0] = '\\';
        n = 2u;
        if (c >= 0x20u) {
            esc[1] = (char)c;
        } else if (c >= 8u && c <= 13u && c != 11u) {
            esc[1] = names[c - 8u];
        } else {
            memcpy(esc + 1, "u00", 3u);
            esc[4] = hex[c >> 4];
            esc[5] = hex[c & 15u];
            n = 6u;
        }
    }
    json_put_(w, "\": ", part == ':' ? (w->indent_ != 0u ? 3u : 2u) : 1u);
    return w->result_;
}

/* NULL is not the empty text. */
static LnvStr json_view_(const char *s)
{
    return lnv_str_make(s, s != NULL ? strlen(s) : 1u);
}

LnvResult lnv_json_write_key(LnvJsonWriter *w, const char *key) { return json_text_(w, json_view_(key), ':'); }
LnvResult lnv_json_write_key_n(LnvJsonWriter *w, LnvStr key) { return json_text_(w, key, ':'); }
LnvResult lnv_json_write_string(LnvJsonWriter *w, const char *utf8) { return json_text_(w, json_view_(utf8), ','); }
LnvResult lnv_json_write_string_n(LnvJsonWriter *w, LnvStr utf8) { return json_text_(w, utf8, ','); }

/* A value that is written as it is; without a text it was an invalid argument. */
static JSON_SHARED_ LnvResult json_word_(LnvJsonWriter *w, const char *word, size_t len)
{
    LnvResult r = json_next_(w, ',');
    if (r != LNV_OK) return r;
    if (len == 0u) return json_stop_(w, LNV_ERR_INVALID_ARGUMENT);
    json_put_(w, word, len);
    return w->result_;
}

LnvResult lnv_json_write_null(LnvJsonWriter *w) { return json_word_(w, "null", 4u); }
LnvResult lnv_json_write_bool(LnvJsonWriter *w, bool v) { return json_word_(w, v ? "true" : "false", v ? 4u : 5u); }

static JSON_SHARED_ LnvResult json_digits_(LnvJsonWriter *w, uint64_t v, bool negative)
{
    char text[24];
    size_t i = sizeof(text);
    do {
        text[--i] = (char)('0' + (char)(v % 10u));
        v /= 10u;
    } while (v != 0u);
    if (negative) text[--i] = '-';
    return json_word_(w, text + i, sizeof(text) - i);
}

LnvResult lnv_json_write_i64(LnvJsonWriter *w, int64_t v) { return json_digits_(w, v < 0 ? 0u - (uint64_t)v : (uint64_t)v, v < 0); }
LnvResult lnv_json_write_u64(LnvJsonWriter *w, uint64_t v) { return json_digits_(w, v, false); }

static JSON_SHARED_ LnvResult json_fraction_(LnvJsonWriter *w, double v)
{
    char text[40];
    size_t len = 0;
    int digits;
    for (digits = 15; digits <= 17 && isfinite(v); ++digits) {
        double back = 0.0;
        if (lnv_format_f64(v, digits, text, sizeof(text) - 2u, &len) != LNV_OK) len = 0;
        if (lnv_parse_f64(text, len, &back, NULL) == LNV_OK && back == v) break;
    }
    if (len > 0u && memchr(text, '.', len) == NULL && memchr(text, 'e', len) == NULL) {
        text[len++] = '.';
        text[len++] = '0';
    }
    return json_word_(w, text, len);
}

LnvResult lnv_json_write_f64(LnvJsonWriter *w, double v) { return json_fraction_(w, v); }

/* Recursion ends at the depth the writer allows. */
LnvResult lnv_json_write_value(LnvJsonWriter *w, const LnvJsonValue *value)
{
    const LnvJsonType type = lnv_json_type(value);
    const bool object = type == LNV_JSON_OBJECT;
    if (object || type == LNV_JSON_ARRAY) {
        uint32_t i;
        LnvResult r = json_next_(w, object ? '{' : '[');
        for (i = 0; i < lnv_json_count(value) && r == LNV_OK; ++i) {
            if (object) (void)lnv_json_write_key_n(w, lnv_json_key_at(value, i));
            r = lnv_json_write_value(w, lnv_json_at(value, i));
        }
        return r == LNV_OK ? json_next_(w, object ? '}' : ']') : r;
    }
    if (type == LNV_JSON_STRING) {
        LnvStr s;
        (void)lnv_json_get_string(value, &s);
        return lnv_json_write_string_n(w, s);
    }
    if (type == LNV_JSON_DOUBLE) {
        double d = 0.0;
        (void)lnv_json_get_f64(value, &d);
        return json_fraction_(w, d);
    }
    if (type == LNV_JSON_INTEGER) {
        int64_t n = 0;
        uint64_t u = 0;
        if (lnv_json_get_i64(value, &n) != LNV_OK) (void)lnv_json_get_u64(value, &u);
        else u = n < 0 ? 0u - (uint64_t)n : (uint64_t)n;
        return json_digits_(w, u, n < 0);
    }
    if (type == LNV_JSON_BOOL) {
        bool b = false;
        (void)lnv_json_get_bool(value, &b);
        return lnv_json_write_bool(w, b);
    }
    return json_word_(w, "null", type == LNV_JSON_NULL ? 4u : 0u);   /* no value at all: an invalid argument */
}
