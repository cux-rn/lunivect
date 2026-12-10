/*
 * lnvl-ls - Restricted C17 RFC 8259 JSON DOM parser & serializer (T4-LSP-01, ADR-0017 §2.3).
 * SPDX-License-Identifier: MIT
 */
#include "lnvl_json.h"

#include <errno.h>
#include <inttypes.h>
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct JsonParser_ {
    const char         *src;
    size_t              len;
    size_t              pos;
    uint32_t            depth;
    LnvlJsonDoc        *doc;
    LnvStrBuf           scratch;
    LnvResult           err;
} JsonParser_;

typedef struct ArrNode_ {
    LnvlJsonVal    *val;
    struct ArrNode_ *next;
} ArrNode_;

typedef struct ObjNode_ {
    LnvlJsonMember   member;
    struct ObjNode_ *next;
} ObjNode_;

static void jp_skip_ws_(JsonParser_ *p)
{
    while (p->pos < p->len) {
        char c = p->src[p->pos];
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
            p->pos++;
        } else {
            break;
        }
    }
}

static LnvlJsonVal *jp_new_val_(JsonParser_ *p, LnvlJsonKind kind)
{
    LnvlJsonVal *v;
    if (p->doc->node_count >= LNVL_JSON_MAX_NODES) {
        p->err = LNV_ERR_LIMIT_EXCEEDED;
        return NULL;
    }
    v = (LnvlJsonVal *)lnv_arena_alloc_zero(&p->doc->arena, sizeof(LnvlJsonVal), LNV_ALIGNOF(LnvlJsonVal));
    if (v == NULL) {
        p->err = LNV_ERR_OUT_OF_MEMORY;
        return NULL;
    }
    p->doc->node_count++;
    v->kind = kind;
    return v;
}

static bool jp_hex_digit_(char c, uint32_t *out)
{
    if (c >= '0' && c <= '9') { *out = (uint32_t)(c - '0'); return true; }
    if (c >= 'a' && c <= 'f') { *out = 10u + (uint32_t)(c - 'a'); return true; }
    if (c >= 'A' && c <= 'F') { *out = 10u + (uint32_t)(c - 'A'); return true; }
    return false;
}

static bool jp_parse_hex4_(JsonParser_ *p, uint32_t *out)
{
    uint32_t v = 0u;
    uint32_t i;
    if (p->pos + 4u > p->len) {
        p->err = LNV_ERR_PARSE;
        return false;
    }
    for (i = 0u; i < 4u; i++) {
        uint32_t d = 0u;
        if (!jp_hex_digit_(p->src[p->pos + i], &d)) {
            p->err = LNV_ERR_PARSE;
            return false;
        }
        v = (v << 4u) | d;
    }
    p->pos += 4u;
    *out = v;
    return true;
}

static bool jp_parse_string_raw_(JsonParser_ *p, const char **out_data, uint32_t *out_len)
{
    char *copy;
    if (p->pos >= p->len || p->src[p->pos] != '"') {
        p->err = LNV_ERR_PARSE;
        return false;
    }
    p->pos++; /* consume opening '"' */
    lnv_strbuf_clear(&p->scratch);

    while (p->pos < p->len) {
        unsigned char c = (unsigned char)p->src[p->pos];
        if (c == '"') {
            p->pos++;
            if (p->scratch.len > UINT32_MAX) {
                p->err = LNV_ERR_LIMIT_EXCEEDED;
                return false;
            }
            copy = (char *)lnv_arena_alloc(&p->doc->arena, p->scratch.len + 1u, 1u);
            if (copy == NULL) {
                p->err = LNV_ERR_OUT_OF_MEMORY;
                return false;
            }
            if (p->scratch.len > 0u) {
                memcpy(copy, p->scratch.data, p->scratch.len);
            }
            copy[p->scratch.len] = '\0';
            *out_data = copy;
            *out_len = (uint32_t)p->scratch.len;
            return true;
        }
        if (c < 0x20u) {
            /* Unescaped control character is forbidden by RFC 8259 §7. */
            p->err = LNV_ERR_PARSE;
            return false;
        }
        if (c == '\\') {
            char esc;
            p->pos++;
            if (p->pos >= p->len) {
                p->err = LNV_ERR_PARSE;
                return false;
            }
            esc = p->src[p->pos++];
            switch (esc) {
                case '"':  if (lnv_strbuf_append_char(&p->scratch, '"')  != LNV_OK) { p->err = LNV_ERR_OUT_OF_MEMORY; return false; } break;
                case '\\': if (lnv_strbuf_append_char(&p->scratch, '\\') != LNV_OK) { p->err = LNV_ERR_OUT_OF_MEMORY; return false; } break;
                case '/':  if (lnv_strbuf_append_char(&p->scratch, '/')  != LNV_OK) { p->err = LNV_ERR_OUT_OF_MEMORY; return false; } break;
                case 'b':  if (lnv_strbuf_append_char(&p->scratch, '\b') != LNV_OK) { p->err = LNV_ERR_OUT_OF_MEMORY; return false; } break;
                case 'f':  if (lnv_strbuf_append_char(&p->scratch, '\f') != LNV_OK) { p->err = LNV_ERR_OUT_OF_MEMORY; return false; } break;
                case 'n':  if (lnv_strbuf_append_char(&p->scratch, '\n') != LNV_OK) { p->err = LNV_ERR_OUT_OF_MEMORY; return false; } break;
                case 'r':  if (lnv_strbuf_append_char(&p->scratch, '\r') != LNV_OK) { p->err = LNV_ERR_OUT_OF_MEMORY; return false; } break;
                case 't':  if (lnv_strbuf_append_char(&p->scratch, '\t') != LNV_OK) { p->err = LNV_ERR_OUT_OF_MEMORY; return false; } break;
                case 'u': {
                    uint32_t u1 = 0u, cp = 0u;
                    char enc[4];
                    size_t n;
                    if (!jp_parse_hex4_(p, &u1)) return false;
                    if (u1 >= 0xDC00u && u1 <= 0xDFFFu) {
                        /* Unpaired low surrogate: reject strictly (ADR-0017 §2.3). */
                        p->err = LNV_ERR_PARSE;
                        return false;
                    }
                    if (u1 >= 0xD800u && u1 <= 0xDBFFu) {
                        uint32_t u2 = 0u;
                        if (p->pos + 2u > p->len || p->src[p->pos] != '\\' || p->src[p->pos + 1u] != 'u') {
                            p->err = LNV_ERR_PARSE;
                            return false;
                        }
                        p->pos += 2u;
                        if (!jp_parse_hex4_(p, &u2)) return false;
                        if (u2 < 0xDC00u || u2 > 0xDFFFu) {
                            p->err = LNV_ERR_PARSE;
                            return false;
                        }
                        cp = 0x10000u + (((u1 - 0xD800u) << 10u) | (u2 - 0xDC00u));
                    } else {
                        cp = u1;
                    }
                    n = lnv_utf8_encode(cp, enc);
                    if (lnv_strbuf_append(&p->scratch, lnv_str_make(enc, n)) != LNV_OK) {
                        p->err = LNV_ERR_OUT_OF_MEMORY;
                        return false;
                    }
                    break;
                }
                default:
                    p->err = LNV_ERR_PARSE;
                    return false;
            }
        } else {
            /* Fast-scan plain run (UTF-8 already validated across the entire buffer). */
            size_t start = p->pos;
            while (p->pos < p->len) {
                unsigned char b = (unsigned char)p->src[p->pos];
                if (b == '"' || b == '\\' || b < 0x20u) break;
                p->pos++;
            }
            if (lnv_strbuf_append(&p->scratch, lnv_str_make(p->src + start, p->pos - start)) != LNV_OK) {
                p->err = LNV_ERR_OUT_OF_MEMORY;
                return false;
            }
        }
    }
    p->err = LNV_ERR_PARSE;
    return false;
}

static LnvlJsonVal *jp_parse_number_(JsonParser_ *p)
{
    size_t start = p->pos;
    bool neg = false;
    bool has_frac = false;
    bool has_exp = false;
    uint64_t acc = 0u;
    bool int_overflow = false;
    uint64_t limit;

    if (p->pos < p->len && p->src[p->pos] == '-') {
        neg = true;
        p->pos++;
    }
    if (p->pos >= p->len) {
        p->err = LNV_ERR_PARSE;
        return NULL;
    }
    limit = neg ? ((uint64_t)INT64_MAX + 1u) : (uint64_t)INT64_MAX;
    if (p->src[p->pos] == '0') {
        p->pos++;
        /* Leading zero followed by digit is invalid in RFC 8259. */
        if (p->pos < p->len && p->src[p->pos] >= '0' && p->src[p->pos] <= '9') {
            p->err = LNV_ERR_PARSE;
            return NULL;
        }
    } else if (p->src[p->pos] >= '1' && p->src[p->pos] <= '9') {
        while (p->pos < p->len && p->src[p->pos] >= '0' && p->src[p->pos] <= '9') {
            uint64_t d = (uint64_t)(p->src[p->pos] - '0');
            if (!int_overflow) {
                if (acc > (limit - d) / 10u) {
                    int_overflow = true;
                } else {
                    acc = acc * 10u + d;
                }
            }
            p->pos++;
        }
    } else {
        p->err = LNV_ERR_PARSE;
        return NULL;
    }

    if (p->pos < p->len && p->src[p->pos] == '.') {
        has_frac = true;
        p->pos++;
        if (p->pos >= p->len || p->src[p->pos] < '0' || p->src[p->pos] > '9') {
            p->err = LNV_ERR_PARSE;
            return NULL;
        }
        while (p->pos < p->len && p->src[p->pos] >= '0' && p->src[p->pos] <= '9') {
            p->pos++;
        }
    }

    if (p->pos < p->len && (p->src[p->pos] == 'e' || p->src[p->pos] == 'E')) {
        has_exp = true;
        p->pos++;
        if (p->pos < p->len && (p->src[p->pos] == '+' || p->src[p->pos] == '-')) {
            p->pos++;
        }
        if (p->pos >= p->len || p->src[p->pos] < '0' || p->src[p->pos] > '9') {
            p->err = LNV_ERR_PARSE;
            return NULL;
        }
        while (p->pos < p->len && p->src[p->pos] >= '0' && p->src[p->pos] <= '9') {
            p->pos++;
        }
    }

    if (!has_frac && !has_exp && !int_overflow) {
        LnvlJsonVal *v = jp_new_val_(p, LNVL_JSON_INT64);
        if (v == NULL) return NULL;
        if (neg) {
            if (acc == (uint64_t)INT64_MAX + 1u) {
                v->u.i64 = INT64_MIN;
            } else {
                v->u.i64 = -(int64_t)acc;
            }
        } else {
            v->u.i64 = (int64_t)acc;
        }
        return v;
    }

    {
        size_t num_len = p->pos - start;
        char tmp[128];
        const char *num_cstr;
        char *endp = NULL;
        double dval;
        LnvlJsonVal *v;

        if (num_len < sizeof(tmp)) {
            memcpy(tmp, p->src + start, num_len);
            tmp[num_len] = '\0';
            num_cstr = tmp;
        } else {
            lnv_strbuf_clear(&p->scratch);
            if (lnv_strbuf_append(&p->scratch, lnv_str_make(p->src + start, num_len)) != LNV_OK) {
                p->err = LNV_ERR_OUT_OF_MEMORY;
                return NULL;
            }
            num_cstr = lnv_strbuf_cstr(&p->scratch);
        }
        errno = 0;
        dval = strtod(num_cstr, &endp);
        if (endp == num_cstr || (size_t)(endp - num_cstr) != num_len || !isfinite(dval)) {
            p->err = LNV_ERR_PARSE;
            return NULL;
        }
        v = jp_new_val_(p, LNVL_JSON_DOUBLE);
        if (v == NULL) return NULL;
        v->u.f64 = dval;
        return v;
    }
}

static LnvlJsonVal *jp_parse_value_(JsonParser_ *p);

static LnvlJsonVal *jp_parse_array_(JsonParser_ *p)
{
    LnvlJsonVal *v;
    ArrNode_ *head = NULL;
    ArrNode_ *tail = NULL;
    uint32_t count = 0u;

    if (p->depth >= LNVL_JSON_MAX_DEPTH) {
        p->err = LNV_ERR_LIMIT_EXCEEDED;
        return NULL;
    }
    p->depth++;
    p->pos++; /* consume '[' */
    v = jp_new_val_(p, LNVL_JSON_ARRAY);
    if (v == NULL) {
        p->depth--;
        return NULL;
    }

    jp_skip_ws_(p);
    if (p->pos < p->len && p->src[p->pos] == ']') {
        p->pos++;
        p->depth--;
        return v;
    }

    for (;;) {
        LnvlJsonVal *elem;
        ArrNode_ *n;
        jp_skip_ws_(p);
        elem = jp_parse_value_(p);
        if (elem == NULL) {
            p->depth--;
            return NULL;
        }
        n = (ArrNode_ *)lnv_arena_alloc(&p->doc->arena, sizeof(ArrNode_), LNV_ALIGNOF(ArrNode_));
        if (n == NULL) {
            p->err = LNV_ERR_OUT_OF_MEMORY;
            p->depth--;
            return NULL;
        }
        n->val = elem;
        n->next = NULL;
        if (tail == NULL) {
            head = tail = n;
        } else {
            tail->next = n;
            tail = n;
        }
        count++;

        jp_skip_ws_(p);
        if (p->pos >= p->len) {
            p->err = LNV_ERR_PARSE;
            p->depth--;
            return NULL;
        }
        if (p->src[p->pos] == ']') {
            p->pos++;
            break;
        }
        if (p->src[p->pos] != ',') {
            p->err = LNV_ERR_PARSE;
            p->depth--;
            return NULL;
        }
        p->pos++;
    }

    {
        size_t bytes = 0u;
        uint32_t idx = 0u;
        ArrNode_ *cur;
        if (lnv_mul_overflow_size((size_t)count, sizeof(LnvlJsonVal *), &bytes)) {
            p->err = LNV_ERR_LIMIT_EXCEEDED;
            p->depth--;
            return NULL;
        }
        v->u.arr.items = (LnvlJsonVal **)lnv_arena_alloc(&p->doc->arena, bytes, LNV_ALIGNOF(LnvlJsonVal *));
        if (v->u.arr.items == NULL) {
            p->err = LNV_ERR_OUT_OF_MEMORY;
            p->depth--;
            return NULL;
        }
        for (cur = head; cur != NULL; cur = cur->next) {
            v->u.arr.items[idx++] = cur->val;
        }
        v->u.arr.count = count;
    }
    p->depth--;
    return v;
}

static LnvlJsonVal *jp_parse_object_(JsonParser_ *p)
{
    LnvlJsonVal *v;
    ObjNode_ *head = NULL;
    ObjNode_ *tail = NULL;
    uint32_t count = 0u;

    if (p->depth >= LNVL_JSON_MAX_DEPTH) {
        p->err = LNV_ERR_LIMIT_EXCEEDED;
        return NULL;
    }
    p->depth++;
    p->pos++; /* consume '{' */
    v = jp_new_val_(p, LNVL_JSON_OBJECT);
    if (v == NULL) {
        p->depth--;
        return NULL;
    }

    jp_skip_ws_(p);
    if (p->pos < p->len && p->src[p->pos] == '}') {
        p->pos++;
        p->depth--;
        return v;
    }

    for (;;) {
        const char *k = NULL;
        uint32_t klen = 0u;
        LnvlJsonVal *mval;
        ObjNode_ *n;

        jp_skip_ws_(p);
        if (p->doc->node_count >= LNVL_JSON_MAX_NODES) {
            p->err = LNV_ERR_LIMIT_EXCEEDED;
            p->depth--;
            return NULL;
        }
        p->doc->node_count++; /* count key toward node limit */
        if (!jp_parse_string_raw_(p, &k, &klen)) {
            p->depth--;
            return NULL;
        }
        jp_skip_ws_(p);
        if (p->pos >= p->len || p->src[p->pos] != ':') {
            p->err = LNV_ERR_PARSE;
            p->depth--;
            return NULL;
        }
        p->pos++;
        jp_skip_ws_(p);
        mval = jp_parse_value_(p);
        if (mval == NULL) {
            p->depth--;
            return NULL;
        }

        n = (ObjNode_ *)lnv_arena_alloc(&p->doc->arena, sizeof(ObjNode_), LNV_ALIGNOF(ObjNode_));
        if (n == NULL) {
            p->err = LNV_ERR_OUT_OF_MEMORY;
            p->depth--;
            return NULL;
        }
        n->member.key = k;
        n->member.key_len = klen;
        n->member.val = mval;
        n->next = NULL;
        if (tail == NULL) {
            head = tail = n;
        } else {
            tail->next = n;
            tail = n;
        }
        count++;

        jp_skip_ws_(p);
        if (p->pos >= p->len) {
            p->err = LNV_ERR_PARSE;
            p->depth--;
            return NULL;
        }
        if (p->src[p->pos] == '}') {
            p->pos++;
            break;
        }
        if (p->src[p->pos] != ',') {
            p->err = LNV_ERR_PARSE;
            p->depth--;
            return NULL;
        }
        p->pos++;
    }

    {
        size_t bytes = 0u;
        uint32_t idx = 0u;
        ObjNode_ *cur;
        if (lnv_mul_overflow_size((size_t)count, sizeof(LnvlJsonMember), &bytes)) {
            p->err = LNV_ERR_LIMIT_EXCEEDED;
            p->depth--;
            return NULL;
        }
        v->u.obj.members = (LnvlJsonMember *)lnv_arena_alloc(&p->doc->arena, bytes, LNV_ALIGNOF(LnvlJsonMember));
        if (v->u.obj.members == NULL) {
            p->err = LNV_ERR_OUT_OF_MEMORY;
            p->depth--;
            return NULL;
        }
        for (cur = head; cur != NULL; cur = cur->next) {
            v->u.obj.members[idx++] = cur->member;
        }
        v->u.obj.count = count;
    }
    p->depth--;
    return v;
}

static LnvlJsonVal *jp_parse_value_(JsonParser_ *p)
{
    char c;
    jp_skip_ws_(p);
    if (p->pos >= p->len) {
        p->err = LNV_ERR_PARSE;
        return NULL;
    }
    c = p->src[p->pos];
    if (c == '{') return jp_parse_object_(p);
    if (c == '[') return jp_parse_array_(p);
    if (c == '"') {
        const char *s = NULL;
        uint32_t slen = 0u;
        LnvlJsonVal *v;
        if (!jp_parse_string_raw_(p, &s, &slen)) return NULL;
        v = jp_new_val_(p, LNVL_JSON_STRING);
        if (v == NULL) return NULL;
        v->u.str.data = s;
        v->u.str.len = slen;
        return v;
    }
    if (c == '-' || (c >= '0' && c <= '9')) {
        return jp_parse_number_(p);
    }
    if (c == 't' && p->pos + 4u <= p->len && memcmp(p->src + p->pos, "true", 4u) == 0) {
        LnvlJsonVal *v = jp_new_val_(p, LNVL_JSON_BOOL);
        if (v == NULL) return NULL;
        v->u.b = true;
        p->pos += 4u;
        return v;
    }
    if (c == 'f' && p->pos + 5u <= p->len && memcmp(p->src + p->pos, "false", 5u) == 0) {
        LnvlJsonVal *v = jp_new_val_(p, LNVL_JSON_BOOL);
        if (v == NULL) return NULL;
        v->u.b = false;
        p->pos += 5u;
        return v;
    }
    if (c == 'n' && p->pos + 4u <= p->len && memcmp(p->src + p->pos, "null", 4u) == 0) {
        LnvlJsonVal *v = jp_new_val_(p, LNVL_JSON_NULL);
        if (v == NULL) return NULL;
        p->pos += 4u;
        return v;
    }
    p->err = LNV_ERR_PARSE;
    return NULL;
}

LnvResult lnvl_json_parse(const LnvAllocator *alloc, const char *data, size_t len,
                          LnvlJsonDoc *out_doc)
{
    JsonParser_ p;
    if (out_doc == NULL || (len > 0u && data == NULL)) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    if (alloc == NULL) alloc = lnv_default_allocator();
    memset(out_doc, 0, sizeof(*out_doc));
    if (len == 0u) return LNV_ERR_PARSE;
    if (len > LNVL_JSON_MAX_BYTES) return LNV_ERR_LIMIT_EXCEEDED;
    if (!lnv_utf8_validate(data, len, NULL)) return LNV_ERR_PARSE;

    lnv_arena_init(&out_doc->arena, alloc, 16u * 1024u, LNVL_JSON_MAX_ARENA);
    memset(&p, 0, sizeof(p));
    p.src = data;
    p.len = len;
    p.doc = out_doc;
    p.err = LNV_OK;
    lnv_strbuf_init(&p.scratch, alloc);

    out_doc->root = jp_parse_value_(&p);
    if (out_doc->root != NULL) {
        jp_skip_ws_(&p);
        if (p.pos != p.len) {
            p.err = LNV_ERR_PARSE;
            out_doc->root = NULL;
        }
    }

    lnv_strbuf_destroy(&p.scratch);
    if (out_doc->root == NULL) {
        LnvResult err = p.err != LNV_OK ? p.err : LNV_ERR_PARSE;
        lnvl_json_doc_destroy(out_doc);
        return err;
    }
    return LNV_OK;
}

void lnvl_json_doc_destroy(LnvlJsonDoc *doc)
{
    if (doc == NULL) return;
    lnv_arena_destroy(&doc->arena);
    memset(doc, 0, sizeof(*doc));
}

const LnvlJsonVal *lnvl_json_obj_get(const LnvlJsonVal *obj, const char *key)
{
    size_t klen;
    uint32_t i;
    if (obj == NULL || obj->kind != LNVL_JSON_OBJECT || key == NULL) return NULL;
    klen = strlen(key);
    /* Last matching key wins (consistent with typical JSON-RPC / ECMAScript objects). */
    for (i = obj->u.obj.count; i > 0u; i--) {
        const LnvlJsonMember *m = &obj->u.obj.members[i - 1u];
        if ((size_t)m->key_len == klen && memcmp(m->key, key, klen) == 0) {
            return m->val;
        }
    }
    return NULL;
}

bool lnvl_json_get_str(const LnvlJsonVal *v, const char **out_s, uint32_t *out_len)
{
    if (v == NULL || v->kind != LNVL_JSON_STRING) return false;
    if (out_s != NULL) *out_s = v->u.str.data;
    if (out_len != NULL) *out_len = v->u.str.len;
    return true;
}

bool lnvl_json_get_i64(const LnvlJsonVal *v, int64_t *out_i)
{
    if (v == NULL || v->kind != LNVL_JSON_INT64) return false;
    if (out_i != NULL) *out_i = v->u.i64;
    return true;
}

bool lnvl_json_get_u32(const LnvlJsonVal *v, uint32_t *out_u)
{
    if (v == NULL || v->kind != LNVL_JSON_INT64) return false;
    if (v->u.i64 < 0 || v->u.i64 > (int64_t)UINT32_MAX) return false;
    if (out_u != NULL) *out_u = (uint32_t)v->u.i64;
    return true;
}

bool lnvl_json_get_bool(const LnvlJsonVal *v, bool *out_b)
{
    if (v == NULL || v->kind != LNVL_JSON_BOOL) return false;
    if (out_b != NULL) *out_b = v->u.b;
    return true;
}

LnvResult lnvl_json_write_str(LnvStrBuf *buf, const char *s, size_t len)
{
    size_t i;
    LnvResult r;
    if (buf == NULL || (len > 0u && s == NULL)) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_strbuf_append_char(buf, '"');
    if (r != LNV_OK) return r;
    for (i = 0u; i < len; i++) {
        unsigned char c = (unsigned char)s[i];
        switch (c) {
            case '"':  r = lnv_strbuf_append_cstr(buf, "\\\""); break;
            case '\\': r = lnv_strbuf_append_cstr(buf, "\\\\"); break;
            case '\b': r = lnv_strbuf_append_cstr(buf, "\\b");  break;
            case '\f': r = lnv_strbuf_append_cstr(buf, "\\f");  break;
            case '\n': r = lnv_strbuf_append_cstr(buf, "\\n");  break;
            case '\r': r = lnv_strbuf_append_cstr(buf, "\\r");  break;
            case '\t': r = lnv_strbuf_append_cstr(buf, "\\t");  break;
            default:
                if (c < 0x20u) {
                    char ubuf[8];
                    int n = snprintf(ubuf, sizeof(ubuf), "\\u%04x", (unsigned)c);
                    if (n != 6) return LNV_ERR_IO;
                    r = lnv_strbuf_append(buf, lnv_str_make(ubuf, 6u));
                } else {
                    r = lnv_strbuf_append_char(buf, (char)c);
                }
                break;
        }
        if (r != LNV_OK) return r;
    }
    return lnv_strbuf_append_char(buf, '"');
}

LnvResult lnvl_json_write_cstr(LnvStrBuf *buf, const char *s)
{
    if (s == NULL) s = "";
    return lnvl_json_write_str(buf, s, strlen(s));
}

LnvResult lnvl_json_write_i64(LnvStrBuf *buf, int64_t v)
{
    char tmp[32];
    int n = snprintf(tmp, sizeof(tmp), "%" PRId64, v);
    if (n <= 0 || (size_t)n >= sizeof(tmp)) return LNV_ERR_IO;
    return lnv_strbuf_append(buf, lnv_str_make(tmp, (size_t)n));
}

LnvResult lnvl_json_write_u64(LnvStrBuf *buf, uint64_t v)
{
    char tmp[32];
    int n = snprintf(tmp, sizeof(tmp), "%" PRIu64, v);
    if (n <= 0 || (size_t)n >= sizeof(tmp)) return LNV_ERR_IO;
    return lnv_strbuf_append(buf, lnv_str_make(tmp, (size_t)n));
}
