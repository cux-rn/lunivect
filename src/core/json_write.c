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

/* Keep the first error. */
static LnvResult json_stop_(LnvJsonWriter *w, LnvResult result)
{
    if (w->result_ == LNV_OK) w->result_ = result;
    return w->result_;
}

static void json_pass_on_(LnvJsonWriter *w, const char *data, size_t len)
{
    if (len == 0u || w->result_ != LNV_OK) return;
    (void)json_stop_(w, w->buffer_ != NULL ? lnv_strbuf_append(w->buffer_, lnv_str_make(data, len)) : w->write_(w->user_, data, len));
}

static void json_flush_(LnvJsonWriter *w)
{
    const uint32_t used = w->used_;
    w->used_ = 0;
    json_pass_on_(w, w->chunk_, used);
}

static void json_put_(LnvJsonWriter *w, const char *data, size_t len)
{
    if (len > sizeof(w->chunk_) - w->used_) json_flush_(w);
    if (len > sizeof(w->chunk_)) {
        json_pass_on_(w, data, len);
    } else {
        memcpy(w->chunk_ + w->used_, data, len);
        w->used_ += (uint32_t)len;
    }
}

static void json_put_line_(LnvJsonWriter *w)
{
    static const char spaces[] = "        ";
    uint32_t i;
    if (w->indent_ == 0u) return;
    json_put_(w, "\n", 1u);
    for (i = 0; i < w->depth_; ++i) json_put_(w, spaces, w->indent_);
}

static LnvResult json_init_(LnvJsonWriter *w, uint32_t indent)
{
    LNV_VERIFY_ARG(w != NULL);
    memset(w, 0, sizeof(*w));
    LNV_VERIFY_ARG(indent <= 8u);
    w->indent_ = indent;
    return LNV_OK;
}

LnvResult lnv_json_writer_init(LnvJsonWriter *w, LnvStrBuf *out, uint32_t indent)
{
    LnvResult r = json_init_(w, indent);
    if (r != LNV_OK) return r;
    LNV_VERIFY_ARG(out != NULL);
    w->buffer_ = out;
    w->start_ = out->len;
    w->state_ = JSON_READY_;
    return LNV_OK;
}

LnvResult lnv_json_writer_init_callback(LnvJsonWriter *w, LnvJsonWriteFn write, void *user, uint32_t indent)
{
    LnvResult r = json_init_(w, indent);
    if (r != LNV_OK) return r;
    LNV_VERIFY_ARG(write != NULL);
    w->write_ = write;
    w->user_ = user;
    w->state_ = JSON_READY_;
    return LNV_OK;
}

LnvResult lnv_json_writer_finish(LnvJsonWriter *w)
{
    LnvResult r;
    LNV_VERIFY_ARG(w != NULL);
    if ((w->state_ & JSON_READY_) == 0u) return LNV_ERR_PRECONDITION;
    if (w->depth_ != 0u || (w->state_ & JSON_DONE_) == 0u) (void)json_stop_(w, LNV_ERR_PRECONDITION);
    json_flush_(w);
    r = w->result_;
    if (r != LNV_OK && w->buffer_ != NULL && w->buffer_->len > w->start_) {
        w->buffer_->len = w->start_;
        w->buffer_->data[w->start_] = '\0';
    }
    memset(w, 0, sizeof(*w));
    return r;
}

/* What comes before every key and value: checks whether it can stand here, then the comma and the line. */
static LnvResult json_next_(LnvJsonWriter *w, bool key)
{
    uint64_t bit;
    bool in_object;
    if (w == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if ((w->state_ & JSON_READY_) == 0u) return LNV_ERR_PRECONDITION;
    if (w->result_ != LNV_OK) return w->result_;
    if (w->depth_ == 0u) {
        if (key || (w->state_ & JSON_DONE_) != 0u) return json_stop_(w, LNV_ERR_PRECONDITION);
        w->state_ |= JSON_DONE_;
        return LNV_OK;
    }
    bit = 1ull << (w->depth_ - 1u);
    in_object = (w->objects_ & bit) != 0u;
    if (in_object ? key == ((w->state_ & JSON_KEY_) != 0u) : key) return json_stop_(w, LNV_ERR_PRECONDITION);
    if ((w->state_ & JSON_KEY_) != 0u) {   /* the key has done the rest */
        w->state_ &= ~JSON_KEY_;
        return LNV_OK;
    }
    if (key) w->state_ |= JSON_KEY_;
    if ((w->filled_ & bit) != 0u) json_put_(w, ",", 1u);
    w->filled_ |= bit;
    json_put_line_(w);
    return w->result_;
}

static LnvResult json_begin_(LnvJsonWriter *w, bool object)
{
    uint64_t bit;
    LnvResult r = json_next_(w, false);
    if (r != LNV_OK) return r;
    if (w->depth_ >= LNV_JSON_WRITER_MAX_DEPTH) return json_stop_(w, LNV_ERR_LIMIT_EXCEEDED);
    bit = 1ull << w->depth_++;
    w->filled_ &= ~bit;
    if (object) w->objects_ |= bit;
    else w->objects_ &= ~bit;
    json_put_(w, object ? "{" : "[", 1u);
    return w->result_;
}

static LnvResult json_end_(LnvJsonWriter *w, bool object)
{
    uint64_t bit;
    if (w == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if ((w->state_ & JSON_READY_) == 0u) return LNV_ERR_PRECONDITION;
    if (w->result_ != LNV_OK) return w->result_;
    if (w->depth_ == 0u || (w->state_ & JSON_KEY_) != 0u) return json_stop_(w, LNV_ERR_PRECONDITION);
    bit = 1ull << (w->depth_ - 1u);
    if (((w->objects_ & bit) != 0u) != object) return json_stop_(w, LNV_ERR_PRECONDITION);
    --w->depth_;
    if ((w->filled_ & bit) != 0u) json_put_line_(w);
    json_put_(w, object ? "}" : "]", 1u);
    return w->result_;
}

LnvResult lnv_json_begin_object(LnvJsonWriter *w) { return json_begin_(w, true); }
LnvResult lnv_json_end_object(LnvJsonWriter *w) { return json_end_(w, true); }
LnvResult lnv_json_begin_array(LnvJsonWriter *w) { return json_begin_(w, false); }
LnvResult lnv_json_end_array(LnvJsonWriter *w) { return json_end_(w, false); }

static void json_put_string_(LnvJsonWriter *w, LnvStr s)
{
    static const char names[] = "btn?fr", hex[] = "0123456789abcdef";   /* 8 to 13 */
    size_t run = 0, i;
    json_put_(w, "\"", 1u);
    for (i = 0; i < s.len; ++i) {
        const unsigned char c = (unsigned char)s.ptr[i];
        char esc[6];
        size_t n = 2u;
        if (c >= 0x20u && c != '"' && c != '\\') continue;
        esc[0] = '\\';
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
        if (i > run) json_put_(w, s.ptr + run, i - run);
        json_put_(w, esc, n);
        run = i + 1u;
    }
    if (i > run) json_put_(w, s.ptr + run, i - run);
    json_put_(w, "\"", 1u);
}

static LnvResult json_text_(LnvJsonWriter *w, LnvStr s, bool key)
{
    LnvResult r = json_next_(w, key);
    if (r != LNV_OK) return r;
    if ((s.ptr == NULL && s.len > 0u) || !lnv_utf8_validate(s.ptr, s.len, NULL)) return json_stop_(w, LNV_ERR_INVALID_ARGUMENT);
    json_put_string_(w, s);
    if (key) json_put_(w, ": ", w->indent_ != 0u ? 2u : 1u);
    return w->result_;
}

/* NULL is not the empty text. */
static LnvStr json_view_(const char *s)
{
    return lnv_str_make(s, s != NULL ? strlen(s) : 1u);
}

LnvResult lnv_json_write_key(LnvJsonWriter *w, const char *key) { return json_text_(w, json_view_(key), true); }
LnvResult lnv_json_write_key_n(LnvJsonWriter *w, LnvStr key) { return json_text_(w, key, true); }
LnvResult lnv_json_write_string(LnvJsonWriter *w, const char *utf8) { return json_text_(w, json_view_(utf8), false); }
LnvResult lnv_json_write_string_n(LnvJsonWriter *w, LnvStr utf8) { return json_text_(w, utf8, false); }

static LnvResult json_word_(LnvJsonWriter *w, const char *word, size_t len)
{
    LnvResult r = json_next_(w, false);
    if (r != LNV_OK) return r;
    json_put_(w, word, len);
    return w->result_;
}

LnvResult lnv_json_write_null(LnvJsonWriter *w) { return json_word_(w, "null", 4u); }
LnvResult lnv_json_write_bool(LnvJsonWriter *w, bool v) { return v ? json_word_(w, "true", 4u) : json_word_(w, "false", 5u); }

static LnvResult json_digits_(LnvJsonWriter *w, uint64_t v, bool negative)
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

LnvResult lnv_json_write_f64(LnvJsonWriter *w, double v)
{
    char text[40];
    size_t len = 0, i;
    int digits;
    LnvResult r = json_next_(w, false);
    if (r != LNV_OK) return r;
    if (!isfinite(v)) return json_stop_(w, LNV_ERR_INVALID_ARGUMENT);
    for (digits = 15; digits <= 17; ++digits) {
        double back = 0.0;
        r = lnv_format_f64(v, digits, text, sizeof(text) - 2u, &len);
        if (r != LNV_OK) return json_stop_(w, r);
        if (lnv_parse_f64(text, len, &back, NULL) == LNV_OK && back == v) break;
    }
    for (i = 0; i < len && text[i] != '.' && text[i] != 'e'; ++i) { }
    if (i == len) {
        text[len++] = '.';
        text[len++] = '0';
    }
    json_put_(w, text, len);
    return w->result_;
}

/* Recursion ends at the depth the writer allows. */
LnvResult lnv_json_write_value(LnvJsonWriter *w, const LnvJsonValue *value)
{
    const LnvJsonType type = lnv_json_type(value);
    const uint32_t count = lnv_json_count(value);
    LnvResult r = LNV_OK;
    uint32_t i;
    switch (type) {
    case LNV_JSON_NULL: return lnv_json_write_null(w);
    case LNV_JSON_BOOL: {
        bool b = false;
        (void)lnv_json_get_bool(value, &b);
        return lnv_json_write_bool(w, b);
    }
    case LNV_JSON_INTEGER: {
        int64_t n = 0;
        uint64_t u = 0;
        if (lnv_json_get_i64(value, &n) == LNV_OK) return lnv_json_write_i64(w, n);
        (void)lnv_json_get_u64(value, &u);
        return lnv_json_write_u64(w, u);
    }
    case LNV_JSON_DOUBLE: {
        double d = 0.0;
        (void)lnv_json_get_f64(value, &d);
        return lnv_json_write_f64(w, d);
    }
    case LNV_JSON_STRING: {
        LnvStr s;
        (void)lnv_json_get_string(value, &s);
        return lnv_json_write_string_n(w, s);
    }
    case LNV_JSON_ARRAY:
    case LNV_JSON_OBJECT:
        r = json_begin_(w, type == LNV_JSON_OBJECT);
        for (i = 0; i < count && r == LNV_OK; ++i) {
            if (type == LNV_JSON_OBJECT) r = lnv_json_write_key_n(w, lnv_json_key_at(value, i));
            if (r == LNV_OK) r = lnv_json_write_value(w, lnv_json_at(value, i));
        }
        return r == LNV_OK ? json_end_(w, type == LNV_JSON_OBJECT) : r;
    default:
        return lnv_json_write_string(w, NULL);   /* no value: an invalid argument */
    }
}
