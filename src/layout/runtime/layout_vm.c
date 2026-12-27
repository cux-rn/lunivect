/*
 * Lunivect Layout Runtime - bounded stack-machine binding VM & 14 whitelisted pure functions
 * (T3-LAY-03, RFC-0015 §3.2–§3.3).
 * SPDX-License-Identifier: MIT
 *
 * Steady-state numeric / bool / enum evaluation performs ZERO heap allocations using pre-allocated
 * 64-slot stack and reusable LnvStrBuf scratch.
 */
#include "layout_internal.h"

#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

LnvResult lnv_layout_vm_init_(LnvLayoutVmScratch_ *vm, const LnvAllocator *alloc)
{
    LnvResult r;
    memset(vm, 0, sizeof(*vm));
    vm->alloc = alloc;
    lnv_strbuf_init(&vm->str_scratch, alloc);
    lnv_strbuf_init(&vm->out_str, alloc);
    /* Pre-reserve modest scratch so typical string formatting stays allocation-free too. */
    r = lnv_strbuf_reserve(&vm->str_scratch, 256u);
    if (r != LNV_OK) return r;
    r = lnv_strbuf_reserve(&vm->out_str, 256u);
    return r;
}

void lnv_layout_vm_destroy_(LnvLayoutVmScratch_ *vm)
{
    if (vm == NULL) return;
    lnv_strbuf_destroy(&vm->str_scratch);
    lnv_strbuf_destroy(&vm->out_str);
}

static uint16_t rd_u16_(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static const char *bval_str_ptr_(const LnvLayoutVmScratch_ *vm, const LnvLayoutBVal_ *v, size_t *out_len)
{
    if (v->kind != LNV_BVAL_STRING_) {
        if (out_len != NULL) *out_len = 0u;
        return "";
    }
    if (out_len != NULL) *out_len = (size_t)v->u.str.len;
    if (v->u.str.is_scratch) {
        const char *base = lnv_strbuf_cstr(&vm->str_scratch);
        if ((size_t)v->u.str.off + (size_t)v->u.str.len <= vm->str_scratch.len) {
            return base + v->u.str.off;
        }
        return "";
    }
    return v->u.str.ptr != NULL ? v->u.str.ptr : "";
}

static LnvResult sb_append_n_(LnvStrBuf *b, const char *s, size_t len)
{
    return lnv_strbuf_append(b, lnv_str_make(s != NULL ? s : "", len));
}

#define LNV_LAYOUT_MAX_VM_SCRATCH_BYTES (1024u * 1024u)

static LnvResult vm_scratch_check_add_(LnvLayoutVmScratch_ *vm, size_t add)
{
    if (add > LNV_LAYOUT_MAX_VM_SCRATCH_BYTES ||
        vm->str_scratch.len > LNV_LAYOUT_MAX_VM_SCRATCH_BYTES - add) {
        snprintf(vm->err_msg, sizeof(vm->err_msg),
                 "binding VM string scratch exceeded %u bytes",
                 (unsigned)LNV_LAYOUT_MAX_VM_SCRATCH_BYTES);
        return LNV_ERR_LIMIT_EXCEEDED;
    }
    return LNV_OK;
}

static LnvResult vm_push_scratch_str_(LnvLayoutVmScratch_ *vm, const char *s, size_t len, LnvLayoutBVal_ *out)
{
    uint32_t off;
    LnvResult r;
    if (len > LNV_LAYOUT_MAX_STRING_BYTES) {
        snprintf(vm->err_msg, sizeof(vm->err_msg), "binding string exceeds 64 KiB limit");
        return LNV_ERR_LIMIT_EXCEEDED;
    }
    r = vm_scratch_check_add_(vm, len);
    if (r != LNV_OK) return r;
    off = (uint32_t)vm->str_scratch.len;
    r = sb_append_n_(&vm->str_scratch, s, len);
    if (r != LNV_OK) return r;
    out->kind = LNV_BVAL_STRING_;
    out->u.str.ptr = NULL;
    out->u.str.off = off;
    out->u.str.len = (uint32_t)len;
    out->u.str.is_scratch = 1u;
    return LNV_OK;
}

bool lnv_layout_bval_truthy_(const LnvLayoutBVal_ *bv)
{
    if (bv == NULL) return false;
    if (bv->kind == LNV_BVAL_NULL_) return false;
    if (bv->kind == LNV_BVAL_BOOL_) return bv->u.b;
    return true;
}

static bool bval_as_num_(const LnvLayoutBVal_ *v, double *out_d, bool *is_i64)
{
    if (v->kind == LNV_BVAL_INT64_) {
        *out_d = (double)v->u.i64;
        if (is_i64 != NULL) *is_i64 = true;
        return true;
    }
    if (v->kind == LNV_BVAL_DOUBLE_) {
        *out_d = v->u.f64;
        if (is_i64 != NULL) *is_i64 = false;
        return true;
    }
    return false;
}

/* Overflow-checked signed 64-bit arithmetic (ZERO C signed-overflow UB, RFC-0015 §3.2). */
static bool i64_add_checked_(int64_t a, int64_t b, int64_t *out)
{
    if ((b > 0 && a > INT64_MAX - b) || (b < 0 && a < INT64_MIN - b)) return false;
    *out = a + b;
    return true;
}

static bool i64_sub_checked_(int64_t a, int64_t b, int64_t *out)
{
    if ((b < 0 && a > INT64_MAX + b) || (b > 0 && a < INT64_MIN + b)) return false;
    *out = a - b;
    return true;
}

static bool i64_mul_checked_(int64_t a, int64_t b, int64_t *out)
{
    if (a == 0 || b == 0) {
        *out = 0;
        return true;
    }
    if (a == INT64_MIN && b == -1) return false;
    if (b == INT64_MIN && a == -1) return false;
    if (a > 0) {
        if (b > 0) {
            if (a > INT64_MAX / b) return false;
        } else {
            if (b < INT64_MIN / a) return false;
        }
    } else {
        if (b > 0) {
            if (a < INT64_MIN / b) return false;
        } else {
            if (a < INT64_MAX / b) return false;
        }
    }
    *out = a * b;
    return true;
}

LnvResult lnv_layout_vm_ui_to_bval_(LnvLayoutVmScratch_ *vm, const LnvValue *v, LnvLayoutBVal_ *out)
{
    memset(out, 0, sizeof(*out));
    switch (v->type) {
    case LNV_VALUE_NONE:
        out->kind = LNV_BVAL_NULL_;
        return LNV_OK;
    case LNV_VALUE_BOOL:
        out->kind = LNV_BVAL_BOOL_;
        out->u.b = v->u.b;
        return LNV_OK;
    case LNV_VALUE_INT32:
        out->kind = LNV_BVAL_INT64_;
        out->u.i64 = (int64_t)v->u.i;
        return LNV_OK;
    case LNV_VALUE_FLOAT:
        if (!isfinite((double)v->u.f)) {
            snprintf(vm->err_msg, sizeof(vm->err_msg), "model float value is NaN/Inf");
            return LNV_ERR_INVALID_ARGUMENT;
        }
        out->kind = LNV_BVAL_DOUBLE_;
        out->u.f64 = (double)v->u.f;
        return LNV_OK;
    case LNV_VALUE_STRING:
        return vm_push_scratch_str_(vm, v->u.str.ptr, v->u.str.len, out);
    case LNV_VALUE_COLOR: {
        char hex[10];
        (void)snprintf(hex, sizeof(hex), "#%02x%02x%02x%02x",
                       (unsigned)v->u.color.r, (unsigned)v->u.color.g,
                       (unsigned)v->u.color.b, (unsigned)v->u.color.a);
        return vm_push_scratch_str_(vm, hex, 9u, out);
    }
    case LNV_VALUE_BRUSH:
        if (v->u.brush.kind == LNV_PAINT_SOLID) {
            char hex[10];
            (void)snprintf(hex, sizeof(hex), "#%02x%02x%02x%02x",
                           (unsigned)v->u.brush.color.r, (unsigned)v->u.brush.color.g,
                           (unsigned)v->u.brush.color.b, (unsigned)v->u.brush.color.a);
            return vm_push_scratch_str_(vm, hex, 9u, out);
        }
        out->kind = LNV_BVAL_NULL_;
        return LNV_OK;
    case LNV_VALUE_ENUM:
    case LNV_VALUE_FLAGS:
        out->kind = LNV_BVAL_INT64_;
        out->u.i64 = (int64_t)(uint64_t)v->u.bits;
        return LNV_OK;
    case LNV_VALUE_DURATION:
        out->kind = LNV_BVAL_INT64_;
        out->u.i64 = v->u.duration_ns;
        return LNV_OK;
    case LNV_VALUE_LENGTH:
        if (!isfinite((double)v->u.length.value)) {
            snprintf(vm->err_msg, sizeof(vm->err_msg), "model length value is NaN/Inf");
            return LNV_ERR_INVALID_ARGUMENT;
        }
        out->kind = LNV_BVAL_DOUBLE_;
        out->u.f64 = (double)v->u.length.value;
        return LNV_OK;
    default:
        out->kind = LNV_BVAL_NULL_;
        return LNV_OK;
    }
}

/* Resolve `item` or `item.<rest>` prefix inside Repeat using env->repeat_prefix. */
static const char *resolve_runtime_path_(LnvLayoutVmScratch_ *vm, const LnvLayoutVmEvalEnv_ *env,
                                         const char *raw_path, size_t *out_len)
{
    size_t rlen = strlen(raw_path);
    if (env->repeat_prefix != NULL) {
        if (strcmp(raw_path, "item") == 0) {
            size_t plen = strlen(env->repeat_prefix);
            if (plen > LNVL_BIND_MAX_PATH_BYTES) {
                snprintf(vm->err_msg, sizeof(vm->err_msg), "resolved repeat item path exceeds 256 bytes");
                return NULL;
            }
            memcpy(vm->path_buf, env->repeat_prefix, plen + 1u);
            if (out_len != NULL) *out_len = plen;
            return vm->path_buf;
        } else if (rlen > 5u && (memcmp(raw_path, "item.", 5u) == 0 || memcmp(raw_path, "item[", 5u) == 0)) {
            size_t plen = strlen(env->repeat_prefix);
            size_t tail = rlen - 4u; /* includes '.' or '[' */
            if (plen > LNVL_BIND_MAX_PATH_BYTES || tail > LNVL_BIND_MAX_PATH_BYTES - plen) {
                snprintf(vm->err_msg, sizeof(vm->err_msg), "resolved repeat item path exceeds 256 bytes");
                return NULL;
            }
            memcpy(vm->path_buf, env->repeat_prefix, plen);
            memcpy(vm->path_buf + plen, raw_path + 4u, tail + 1u);
            if (out_len != NULL) *out_len = plen + tail;
            return vm->path_buf;
        }
    }
    if (out_len != NULL) *out_len = rlen;
    return raw_path;
}

static bool dyn_path_chars_valid_(const char *s, size_t len)
{
    size_t i;
    if (s == NULL || len == 0u) return false;
    for (i = 0u; i < len; ++i) {
        unsigned char c = (unsigned char)s[i];
        bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                  (c >= '0' && c <= '9') || c == '_' || c == '.' ||
                  c == '[' || c == ']' || c == '-';
        if (!ok) return false;
    }
    return true;
}

/* Format a single BVal to a stack buffer or scratch for fmt / concat (RFC-0015 §3.2). */
static LnvResult bval_append_fmt_(LnvLayoutVmScratch_ *vm, const LnvLayoutBVal_ *v, size_t *out_added)
{
    char tmp[64];
    size_t n = 0u;
    LnvResult r;
    switch (v->kind) {
    case LNV_BVAL_NULL_:
        *out_added = 0u;
        return LNV_OK;
    case LNV_BVAL_BOOL_:
        if (v->u.b) {
            r = vm_scratch_check_add_(vm, 4u);
            if (r != LNV_OK) return r;
            r = sb_append_n_(&vm->str_scratch, "true", 4u);
            *out_added = 4u;
        } else {
            r = vm_scratch_check_add_(vm, 5u);
            if (r != LNV_OK) return r;
            r = sb_append_n_(&vm->str_scratch, "false", 5u);
            *out_added = 5u;
        }
        return r;
    case LNV_BVAL_INT64_: {
        int sn = snprintf(tmp, sizeof(tmp), "%lld", (long long)v->u.i64);
        if (sn < 0) return LNV_ERR_INVALID_ARGUMENT;
        n = (size_t)sn;
        r = vm_scratch_check_add_(vm, n);
        if (r != LNV_OK) return r;
        r = sb_append_n_(&vm->str_scratch, tmp, n);
        *out_added = n;
        return r;
    }
    case LNV_BVAL_DOUBLE_:
        if (!lnvl_bind_format_double(v->u.f64, tmp, sizeof(tmp), &n)) {
            snprintf(vm->err_msg, sizeof(vm->err_msg), "cannot format non-finite double (NaN/Inf)");
            return LNV_ERR_INVALID_ARGUMENT;
        }
        r = vm_scratch_check_add_(vm, n);
        if (r != LNV_OK) return r;
        r = sb_append_n_(&vm->str_scratch, tmp, n);
        *out_added = n;
        return r;
    case LNV_BVAL_STRING_: {
        size_t slen = 0u;
        (void)bval_str_ptr_(vm, v, &slen);
        r = vm_scratch_check_add_(vm, slen);
        if (r != LNV_OK) return r;
        if (v->u.str.is_scratch) {
            /* Reserve before reading pointer into str_scratch so realloc cannot invalidate it! */
            r = lnv_strbuf_reserve(&vm->str_scratch, vm->str_scratch.len + (size_t)v->u.str.len + 1u);
            if (r != LNV_OK) return r;
        }
        {
            const char *s = bval_str_ptr_(vm, v, &slen);
            r = sb_append_n_(&vm->str_scratch, s, slen);
            *out_added = slen;
            return r;
        }
    }
    default:
        *out_added = 0u;
        return LNV_OK;
    }
}

/* Builtin pure function dispatch (RFC-0015 §3.2, 14 whitelisted functions). */
static LnvResult vm_call_builtin_(LnvLayoutVmScratch_ *vm, uint8_t fn_id,
                                  const LnvLayoutBVal_ *args, uint8_t argc, LnvLayoutBVal_ *out)
{
    memset(out, 0, sizeof(*out));
    switch (fn_id) {
    case LNVL_BFN_FMT: {
        size_t plen = 0u, i = 0u, total = 0u;
        uint32_t out_off;
        if (argc < 1u || args[0].kind != LNV_BVAL_STRING_) {
            snprintf(vm->err_msg, sizeof(vm->err_msg), "fmt() requires a string pattern as arg 0");
            return LNV_ERR_INVALID_ARGUMENT;
        }
        out_off = (uint32_t)vm->str_scratch.len;
        (void)bval_str_ptr_(vm, &args[0], &plen);
        while (i < plen) {
            const char *pat = bval_str_ptr_(vm, &args[0], &plen);
            char c = pat[i];
            if (c == '{') {
                if (i + 1u < plen && pat[i + 1u] == '{') {
                    LnvResult rr;
                    if (total + 1u > LNV_LAYOUT_MAX_STRING_BYTES) return LNV_ERR_LIMIT_EXCEEDED;
                    rr = vm_scratch_check_add_(vm, 1u);
                    if (rr != LNV_OK) return rr;
                    if (lnv_strbuf_append_char(&vm->str_scratch, '{') != LNV_OK) return LNV_ERR_OUT_OF_MEMORY;
                    total++;
                    i += 2u;
                    continue;
                }
                /* Parse placeholder {0}..{15}. */
                {
                    size_t j = i + 1u;
                    uint32_t idx = 0u;
                    bool ok = false;
                    while (j < plen && pat[j] >= '0' && pat[j] <= '9') {
                        idx = idx * 10u + (uint32_t)(pat[j] - '0');
                        if (idx > 15u) break;
                        ok = true;
                        j++;
                    }
                    if (ok && j < plen && pat[j] == '}' && idx + 1u < (uint32_t)argc) {
                        size_t added = 0u;
                        LnvResult rr = bval_append_fmt_(vm, &args[idx + 1u], &added);
                        if (rr != LNV_OK) return rr;
                        total += added;
                        if (total > LNV_LAYOUT_MAX_STRING_BYTES) {
                            snprintf(vm->err_msg, sizeof(vm->err_msg), "fmt() output exceeds 64 KiB limit");
                            return LNV_ERR_LIMIT_EXCEEDED;
                        }
                        i = j + 1u;
                        continue;
                    }
                    snprintf(vm->err_msg, sizeof(vm->err_msg), "fmt() invalid or out-of-range placeholder");
                    return LNV_ERR_INVALID_ARGUMENT;
                }
            } else if (c == '}') {
                if (i + 1u < plen && pat[i + 1u] == '}') {
                    LnvResult rr;
                    if (total + 1u > LNV_LAYOUT_MAX_STRING_BYTES) return LNV_ERR_LIMIT_EXCEEDED;
                    rr = vm_scratch_check_add_(vm, 1u);
                    if (rr != LNV_OK) return rr;
                    if (lnv_strbuf_append_char(&vm->str_scratch, '}') != LNV_OK) return LNV_ERR_OUT_OF_MEMORY;
                    total++;
                    i += 2u;
                    continue;
                }
                snprintf(vm->err_msg, sizeof(vm->err_msg), "fmt() unmatched '}'");
                return LNV_ERR_INVALID_ARGUMENT;
            } else {
                LnvResult rr;
                if (total + 1u > LNV_LAYOUT_MAX_STRING_BYTES) {
                    snprintf(vm->err_msg, sizeof(vm->err_msg), "fmt() output exceeds 64 KiB limit");
                    return LNV_ERR_LIMIT_EXCEEDED;
                }
                rr = vm_scratch_check_add_(vm, 1u);
                if (rr != LNV_OK) return rr;
                if (lnv_strbuf_append_char(&vm->str_scratch, c) != LNV_OK) return LNV_ERR_OUT_OF_MEMORY;
                total++;
                i++;
            }
        }
        out->kind = LNV_BVAL_STRING_;
        out->u.str.off = out_off;
        out->u.str.len = (uint32_t)total;
        out->u.str.is_scratch = 1u;
        return LNV_OK;
    }

    case LNVL_BFN_LEN: {
        size_t slen = 0u, i = 0u;
        int64_t cps = 0;
        const char *s;
        if (argc != 1u || args[0].kind != LNV_BVAL_STRING_) {
            snprintf(vm->err_msg, sizeof(vm->err_msg), "len() requires a STRING argument");
            return LNV_ERR_INVALID_ARGUMENT;
        }
        s = bval_str_ptr_(vm, &args[0], &slen);
        while (i < slen) {
            unsigned char b = (unsigned char)s[i];
            if ((b & 0xC0u) != 0x80u) cps++;
            i++;
        }
        out->kind = LNV_BVAL_INT64_;
        out->u.i64 = cps;
        return LNV_OK;
    }

    case LNVL_BFN_UPPER:
    case LNVL_BFN_LOWER: {
        size_t slen = 0u, i;
        uint32_t out_off;
        LnvResult r;
        if (argc != 1u || args[0].kind != LNV_BVAL_STRING_) {
            snprintf(vm->err_msg, sizeof(vm->err_msg), "upper/lower() requires a STRING argument");
            return LNV_ERR_INVALID_ARGUMENT;
        }
        (void)bval_str_ptr_(vm, &args[0], &slen);
        if (slen > LNV_LAYOUT_MAX_STRING_BYTES) return LNV_ERR_LIMIT_EXCEEDED;
        r = vm_scratch_check_add_(vm, slen);
        if (r != LNV_OK) return r;
        r = lnv_strbuf_reserve(&vm->str_scratch, vm->str_scratch.len + slen + 1u);
        if (r != LNV_OK) return r;
        out_off = (uint32_t)vm->str_scratch.len;
        {
            const char *s = bval_str_ptr_(vm, &args[0], &slen);
            for (i = 0u; i < slen; ++i) {
                char c = s[i];
                if (fn_id == LNVL_BFN_UPPER && c >= 'a' && c <= 'z') c = (char)(c - 'a' + 'A');
                if (fn_id == LNVL_BFN_LOWER && c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
                r = lnv_strbuf_append_char(&vm->str_scratch, c);
                if (r != LNV_OK) return r;
            }
        }
        out->kind = LNV_BVAL_STRING_;
        out->u.str.off = out_off;
        out->u.str.len = (uint32_t)slen;
        out->u.str.is_scratch = 1u;
        return LNV_OK;
    }

    case LNVL_BFN_TRIM: {
        size_t slen = 0u, start = 0u, end;
        const char *s;
        if (argc != 1u || args[0].kind != LNV_BVAL_STRING_) {
            snprintf(vm->err_msg, sizeof(vm->err_msg), "trim() requires a STRING argument");
            return LNV_ERR_INVALID_ARGUMENT;
        }
        s = bval_str_ptr_(vm, &args[0], &slen);
        while (start < slen && (s[start] == ' ' || s[start] == '\t' || s[start] == '\r' || s[start] == '\n')) {
            start++;
        }
        end = slen;
        while (end > start && (s[end - 1u] == ' ' || s[end - 1u] == '\t' || s[end - 1u] == '\r' || s[end - 1u] == '\n')) {
            end--;
        }
        out->kind = LNV_BVAL_STRING_;
        if (args[0].u.str.is_scratch) {
            out->u.str.is_scratch = 1u;
            out->u.str.off = args[0].u.str.off + (uint32_t)start;
            out->u.str.len = (uint32_t)(end - start);
        } else {
            out->u.str.is_scratch = 0u;
            out->u.str.ptr = s + start;
            out->u.str.len = (uint32_t)(end - start);
        }
        return LNV_OK;
    }

    case LNVL_BFN_CLAMP: {
        double x, lo, hi;
        bool xi, loi, hii;
        if (argc != 3u || !bval_as_num_(&args[0], &x, &xi) ||
            !bval_as_num_(&args[1], &lo, &loi) || !bval_as_num_(&args[2], &hi, &hii)) {
            snprintf(vm->err_msg, sizeof(vm->err_msg), "clamp() requires 3 numeric arguments");
            return LNV_ERR_INVALID_ARGUMENT;
        }
        if (xi && loi && hii) {
            int64_t vx = args[0].u.i64, vlo = args[1].u.i64, vhi = args[2].u.i64;
            if (vlo > vhi) {
                snprintf(vm->err_msg, sizeof(vm->err_msg), "clamp() lo > hi");
                return LNV_ERR_INVALID_ARGUMENT;
            }
            out->kind = LNV_BVAL_INT64_;
            out->u.i64 = (vx < vlo) ? vlo : ((vx > vhi) ? vhi : vx);
        } else {
            if (!isfinite(x) || !isfinite(lo) || !isfinite(hi) || lo > hi) {
                snprintf(vm->err_msg, sizeof(vm->err_msg), "clamp() invalid bounds or non-finite value");
                return LNV_ERR_INVALID_ARGUMENT;
            }
            out->kind = LNV_BVAL_DOUBLE_;
            out->u.f64 = (x < lo) ? lo : ((x > hi) ? hi : x);
        }
        return LNV_OK;
    }

    case LNVL_BFN_MIN:
    case LNVL_BFN_MAX: {
        double a, b;
        bool ai, bi;
        if (argc != 2u || !bval_as_num_(&args[0], &a, &ai) || !bval_as_num_(&args[1], &b, &bi)) {
            snprintf(vm->err_msg, sizeof(vm->err_msg), "min/max() requires 2 numeric arguments");
            return LNV_ERR_INVALID_ARGUMENT;
        }
        if (ai && bi) {
            out->kind = LNV_BVAL_INT64_;
            out->u.i64 = (fn_id == LNVL_BFN_MIN)
                ? (args[0].u.i64 < args[1].u.i64 ? args[0].u.i64 : args[1].u.i64)
                : (args[0].u.i64 > args[1].u.i64 ? args[0].u.i64 : args[1].u.i64);
        } else {
            if (!isfinite(a) || !isfinite(b)) {
                snprintf(vm->err_msg, sizeof(vm->err_msg), "min/max() non-finite argument");
                return LNV_ERR_INVALID_ARGUMENT;
            }
            out->kind = LNV_BVAL_DOUBLE_;
            out->u.f64 = (fn_id == LNVL_BFN_MIN) ? (a < b ? a : b) : (a > b ? a : b);
        }
        return LNV_OK;
    }

    case LNVL_BFN_ROUND:
    case LNVL_BFN_FLOOR:
    case LNVL_BFN_CEIL: {
        double x, res_d;
        bool xi;
        if (argc != 1u || !bval_as_num_(&args[0], &x, &xi)) {
            snprintf(vm->err_msg, sizeof(vm->err_msg), "round/floor/ceil() requires 1 numeric argument");
            return LNV_ERR_INVALID_ARGUMENT;
        }
        if (xi) {
            out->kind = LNV_BVAL_INT64_;
            out->u.i64 = args[0].u.i64;
            return LNV_OK;
        }
        if (!isfinite(x)) {
            snprintf(vm->err_msg, sizeof(vm->err_msg), "round/floor/ceil() non-finite argument");
            return LNV_ERR_INVALID_ARGUMENT;
        }
        if (fn_id == LNVL_BFN_ROUND) {
            /* C99 round(): half away from zero without x+0.5 rounding drift (RFC-0015 §3.2). */
            res_d = round(x);
        } else if (fn_id == LNVL_BFN_FLOOR) {
            res_d = floor(x);
        } else {
            res_d = ceil(x);
        }
        /* Strict range check: double(INT64_MAX) rounds up to 2^63, so require res_d < 9223372036854775808.0. */
        if (res_d < -9223372036854775808.0 || res_d >= 9223372036854775808.0) {
            snprintf(vm->err_msg, sizeof(vm->err_msg), "round/floor/ceil() result overflows int64");
            return LNV_ERR_OVERFLOW;
        }
        out->kind = LNV_BVAL_INT64_;
        out->u.i64 = (int64_t)res_d;
        return LNV_OK;
    }

    case LNVL_BFN_TIME: {
        double secs;
        bool si;
        uint64_t total_s;
        uint64_t h, m, s;
        char buf[48];
        int sn;
        if (argc != 1u || !bval_as_num_(&args[0], &secs, &si)) {
            snprintf(vm->err_msg, sizeof(vm->err_msg), "time() requires 1 numeric argument");
            return LNV_ERR_INVALID_ARGUMENT;
        }
        if (si) {
            total_s = (args[0].u.i64 <= 0) ? 0u : (uint64_t)args[0].u.i64;
        } else {
            if (!isfinite(secs)) {
                snprintf(vm->err_msg, sizeof(vm->err_msg), "time() non-finite argument");
                return LNV_ERR_INVALID_ARGUMENT;
            }
            if (secs <= 0.0) total_s = 0u;
            else if (secs >= 1e15) total_s = 1000000000000000ULL;
            else total_s = (uint64_t)secs;
        }
        h = total_s / 3600u;
        m = (total_s % 3600u) / 60u;
        s = total_s % 60u;
        if (h > 0u) {
            sn = snprintf(buf, sizeof(buf), "%llu:%02llu:%02llu",
                          (unsigned long long)h, (unsigned long long)m, (unsigned long long)s);
        } else {
            sn = snprintf(buf, sizeof(buf), "%llu:%02llu",
                          (unsigned long long)m, (unsigned long long)s);
        }
        if (sn < 0) return LNV_ERR_INVALID_ARGUMENT;
        return vm_push_scratch_str_(vm, buf, (size_t)sn, out);
    }

    case LNVL_BFN_BYTES: {
        static const char *const k_units[5] = { "B", "KiB", "MiB", "GiB", "TiB" };
        double val;
        bool vi;
        int unit = 0;
        char buf[64];
        int sn;
        if (argc != 1u || !bval_as_num_(&args[0], &val, &vi)) {
            snprintf(vm->err_msg, sizeof(vm->err_msg), "bytes() requires 1 numeric argument");
            return LNV_ERR_INVALID_ARGUMENT;
        }
        if (!isfinite(val)) {
            snprintf(vm->err_msg, sizeof(vm->err_msg), "bytes() non-finite argument");
            return LNV_ERR_INVALID_ARGUMENT;
        }
        if (val < 0.0) val = 0.0;
        if (vi && args[0].u.i64 >= 0 && args[0].u.i64 < 1024) {
            sn = snprintf(buf, sizeof(buf), "%lld B", (long long)args[0].u.i64);
        } else if (val < 1024.0) {
            sn = snprintf(buf, sizeof(buf), "%llu B", (unsigned long long)val);
        } else {
            double scaled;
            unsigned long long tenths;
            while (val >= 1024.0 && unit < 4) {
                val /= 1024.0;
                unit++;
            }
            /* Locale-independent 1-decimal formatting: round to tenths first, carry if >= 1024.0. */
            scaled = round(val * 10.0);
            if (scaled >= 10240.0 && unit < 4) {
                val /= 1024.0;
                unit++;
                scaled = round(val * 10.0);
            }
            if (scaled >= 1e18) {
                char nbuf[48];
                size_t nlen = 0u;
                if (!lnvl_bind_format_double(val, nbuf, sizeof(nbuf), &nlen)) {
                    snprintf(vm->err_msg, sizeof(vm->err_msg), "bytes() cannot format value");
                    return LNV_ERR_INVALID_ARGUMENT;
                }
                sn = snprintf(buf, sizeof(buf), "%.*s %s", (int)nlen, nbuf, k_units[unit]);
            } else {
                tenths = (scaled >= 0.0) ? (unsigned long long)scaled : 0ULL;
                sn = snprintf(buf, sizeof(buf), "%llu.%llu %s",
                              tenths / 10ULL, tenths % 10ULL, k_units[unit]);
            }
        }
        if (sn < 0) return LNV_ERR_INVALID_ARGUMENT;
        return vm_push_scratch_str_(vm, buf, (size_t)sn, out);
    }

    default:
        snprintf(vm->err_msg, sizeof(vm->err_msg), "unknown binding builtin %u", (unsigned)fn_id);
        return LNV_ERR_INVALID_ARGUMENT;
    }
}

/* ==== Bytecode Interpreter (RFC-0015 §3.3) =================================================== */

LnvResult lnv_layout_vm_eval_ex_(LnvLayoutVmScratch_ *vm,
                                 const LnvLayoutVmEvalEnv_ *env,
                                 const LnvlSemaBcod *bcod,
                                 LnvLayoutVmExecState_ *exec,
                                 LnvLayoutBVal_ *out_bval)
{
    const LnvlSemaDoc *doc;
    const uint8_t *code;
    uint32_t code_len;
    uint32_t pc = 0u;
    uint32_t sp_base;
    uint32_t sp;
    LnvResult r;

    if (vm == NULL || env == NULL || env->doc == NULL || bcod == NULL || exec == NULL || out_bval == NULL) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    doc = env->doc;
    if (bcod->code_start + bcod->code_len > doc->bcod_byte_count) {
        return LNV_ERR_INVALID_DATA;
    }
    code = doc->bcod_bytes + bcod->code_start;
    code_len = bcod->code_len;
    sp_base = exec->sp;
    sp = sp_base;
    if (sp_base == 0u && exec->steps == 0u) {
        lnv_strbuf_clear(&vm->str_scratch);
        vm->err_msg[0] = '\0';
    }

    while (pc < code_len) {
        uint8_t op;
        if (++exec->steps > LNV_LAYOUT_MAX_VM_STEPS) {
            snprintf(vm->err_msg, sizeof(vm->err_msg), "binding VM exceeded max steps (%u)",
                     (unsigned)LNV_LAYOUT_MAX_VM_STEPS);
            return LNV_ERR_LIMIT_EXCEEDED;
        }
        op = code[pc++];

        switch (op) {
        case LNVL_OP_PUSH_NULL:
            if (sp >= LNV_LAYOUT_MAX_VM_STACK) return LNV_ERR_LIMIT_EXCEEDED;
            vm->stack[sp].kind = LNV_BVAL_NULL_;
            sp++;
            break;

        case LNVL_OP_PUSH_BOOL:
            if (pc >= code_len || sp >= LNV_LAYOUT_MAX_VM_STACK) return LNV_ERR_LIMIT_EXCEEDED;
            vm->stack[sp].kind = LNV_BVAL_BOOL_;
            vm->stack[sp].u.b = (code[pc++] != 0u);
            sp++;
            break;

        case LNVL_OP_PUSH_I64: {
            uint16_t idx;
            if (pc + 2u > code_len || sp >= LNV_LAYOUT_MAX_VM_STACK) return LNV_ERR_LIMIT_EXCEEDED;
            idx = rd_u16_(code + pc);
            pc += 2u;
            if (idx >= bcod->i64_count) return LNV_ERR_INVALID_DATA;
            vm->stack[sp].kind = LNV_BVAL_INT64_;
            vm->stack[sp].u.i64 = doc->bcod_i64s[bcod->i64_start + idx];
            sp++;
            break;
        }

        case LNVL_OP_PUSH_F64: {
            uint16_t idx;
            if (pc + 2u > code_len || sp >= LNV_LAYOUT_MAX_VM_STACK) return LNV_ERR_LIMIT_EXCEEDED;
            idx = rd_u16_(code + pc);
            pc += 2u;
            if (idx >= bcod->f64_count) return LNV_ERR_INVALID_DATA;
            vm->stack[sp].kind = LNV_BVAL_DOUBLE_;
            vm->stack[sp].u.f64 = doc->bcod_f64s[bcod->f64_start + idx];
            sp++;
            break;
        }

        case LNVL_OP_PUSH_STR: {
            uint16_t idx;
            uint32_t sidx;
            if (pc + 2u > code_len || sp >= LNV_LAYOUT_MAX_VM_STACK) return LNV_ERR_LIMIT_EXCEEDED;
            idx = rd_u16_(code + pc);
            pc += 2u;
            if (idx >= bcod->str_count) return LNV_ERR_INVALID_DATA;
            sidx = doc->u32_pool[bcod->str_start + idx];
            vm->stack[sp].kind = LNV_BVAL_STRING_;
            vm->stack[sp].u.str.ptr = doc->strings[sidx];
            vm->stack[sp].u.str.len = doc->string_lens[sidx];
            vm->stack[sp].u.str.off = 0u;
            vm->stack[sp].u.str.is_scratch = 0u;
            sp++;
            break;
        }

        case LNVL_OP_DUP:
            if (sp <= sp_base || sp >= LNV_LAYOUT_MAX_VM_STACK) return LNV_ERR_LIMIT_EXCEEDED;
            vm->stack[sp] = vm->stack[sp - 1u];
            sp++;
            break;

        case LNVL_OP_POP:
            if (sp <= sp_base) return LNV_ERR_INVALID_DATA;
            sp--;
            break;

        case LNVL_OP_LOAD_PATH: {
            uint16_t idx;
            uint32_t sidx;
            const char *raw_path;
            const char *rpath;
            LnvValue mv;
            if (pc + 2u > code_len || sp >= LNV_LAYOUT_MAX_VM_STACK) return LNV_ERR_LIMIT_EXCEEDED;
            idx = rd_u16_(code + pc);
            pc += 2u;
            if (idx >= bcod->dep_count) return LNV_ERR_INVALID_DATA;
            sidx = doc->u32_pool[bcod->dep_start + idx];
            raw_path = doc->strings[sidx];
            rpath = resolve_runtime_path_(vm, env, raw_path, NULL);
            if (rpath == NULL) return LNV_ERR_LIMIT_EXCEEDED;
            if (env->model == NULL || env->model->vtbl == NULL || env->model->vtbl->get == NULL) {
                vm->stack[sp].kind = LNV_BVAL_NULL_;
                sp++;
                break;
            }
            memset(&mv, 0, sizeof(mv));
            r = env->model->vtbl->get(env->model, rpath, &mv);
            if (r == LNV_ERR_NOT_FOUND) {
                vm->stack[sp].kind = LNV_BVAL_NULL_;
                sp++;
                break;
            }
            if (r != LNV_OK) {
                snprintf(vm->err_msg, sizeof(vm->err_msg), "model get('%.80s') failed (%d)", rpath, (int)r);
                return r;
            }
            r = lnv_layout_vm_ui_to_bval_(vm, &mv, &vm->stack[sp]);
            if (r != LNV_OK) return r;
            sp++;
            break;
        }

        case LNVL_OP_LOAD_INDEX:
            if (sp >= LNV_LAYOUT_MAX_VM_STACK) return LNV_ERR_LIMIT_EXCEEDED;
            if (env->repeat_index < 0) {
                vm->stack[sp].kind = LNV_BVAL_NULL_;
            } else {
                vm->stack[sp].kind = LNV_BVAL_INT64_;
                vm->stack[sp].u.i64 = (int64_t)env->repeat_index;
            }
            sp++;
            break;

        case LNVL_OP_LOAD_PARAM: {
            uint16_t slot;
            if (pc + 2u > code_len || sp >= LNV_LAYOUT_MAX_VM_STACK) return LNV_ERR_LIMIT_EXCEEDED;
            slot = rd_u16_(code + pc);
            pc += 2u;
            if (env->resolve_param != NULL) {
                exec->sp = sp;
                r = env->resolve_param(env->resolve_param_user, vm, slot, exec, &vm->stack[sp]);
                exec->sp = sp_base;
                if (r != LNV_OK) return r;
            } else if (env->param_vals != NULL && slot < env->param_count) {
                r = lnv_layout_vm_ui_to_bval_(vm, &env->param_vals[slot], &vm->stack[sp]);
                if (r != LNV_OK) return r;
            } else {
                vm->stack[sp].kind = LNV_BVAL_NULL_;
            }
            sp++;
            break;
        }

        case LNVL_OP_INDEX_GET: {
            uint16_t suf_idx;
            uint32_t suf_sidx;
            const char *suf_s;
            size_t suf_len;
            const LnvLayoutBVal_ *base_v;
            const LnvLayoutBVal_ *idx_v;
            size_t blen = 0u;
            const char *base_s;
            char base_tmp[LNVL_BIND_MAX_PATH_BYTES + 1u];
            int64_t idx_i = 0;
            char dyn_path[LNVL_BIND_MAX_PATH_BYTES + 32u];
            int sn;
            LnvValue mv;
            if (pc + 2u > code_len) return LNV_ERR_INVALID_DATA;
            suf_idx = rd_u16_(code + pc);
            pc += 2u;
            if (suf_idx >= bcod->str_count) return LNV_ERR_INVALID_DATA;
            if (sp - sp_base < 2u) return LNV_ERR_INVALID_DATA;
            suf_sidx = doc->u32_pool[bcod->str_start + suf_idx];
            suf_s = doc->strings[suf_sidx];
            suf_len = doc->string_lens[suf_sidx];
            idx_v = &vm->stack[sp - 1u];
            base_v = &vm->stack[sp - 2u];
            if (base_v->kind != LNV_BVAL_STRING_) {
                snprintf(vm->err_msg, sizeof(vm->err_msg), "dynamic index base must be a path string");
                return LNV_ERR_INVALID_ARGUMENT;
            }
            if (idx_v->kind == LNV_BVAL_INT64_) {
                idx_i = idx_v->u.i64;
                if (idx_i < 0 || idx_i > (int64_t)INT32_MAX) {
                    snprintf(vm->err_msg, sizeof(vm->err_msg), "dynamic index out of range [0..INT32_MAX]");
                    return LNV_ERR_INVALID_ARGUMENT;
                }
            } else if (idx_v->kind == LNV_BVAL_DOUBLE_) {
                double d = idx_v->u.f64;
                if (!isfinite(d) || d < 0.0 || d > (double)INT32_MAX || d != floor(d)) {
                    snprintf(vm->err_msg, sizeof(vm->err_msg),
                             "dynamic index must be an integer in [0..INT32_MAX]");
                    return LNV_ERR_INVALID_ARGUMENT;
                }
                idx_i = (int64_t)d;
            } else {
                snprintf(vm->err_msg, sizeof(vm->err_msg), "dynamic index must be a non-negative integer");
                return LNV_ERR_INVALID_ARGUMENT;
            }
            base_s = bval_str_ptr_(vm, base_v, &blen);
            if (blen > LNVL_BIND_MAX_PATH_BYTES || suf_len > LNVL_BIND_MAX_PATH_BYTES) {
                snprintf(vm->err_msg, sizeof(vm->err_msg), "dynamic path exceeds 256 bytes");
                return LNV_ERR_LIMIT_EXCEEDED;
            }
            if (!dyn_path_chars_valid_(base_s, blen) || (suf_len > 0u && !dyn_path_chars_valid_(suf_s, suf_len))) {
                snprintf(vm->err_msg, sizeof(vm->err_msg), "dynamic path contains invalid characters");
                return LNV_ERR_INVALID_ARGUMENT;
            }
            if (base_v->u.str.is_scratch) {
                memcpy(base_tmp, base_s, blen);
                base_tmp[blen] = '\0';
                base_s = resolve_runtime_path_(vm, env, base_tmp, &blen);
            } else {
                base_s = resolve_runtime_path_(vm, env, base_s, &blen);
            }
            if (base_s == NULL) return LNV_ERR_LIMIT_EXCEEDED;
            sn = snprintf(dyn_path, sizeof(dyn_path), "%.*s[%lld]%.*s",
                          (int)blen, base_s, (long long)idx_i, (int)suf_len, suf_s);
            if (sn < 0 || (size_t)sn > LNVL_BIND_MAX_PATH_BYTES || (size_t)sn >= sizeof(dyn_path)) {
                snprintf(vm->err_msg, sizeof(vm->err_msg), "dynamic path exceeds 256 bytes");
                return LNV_ERR_LIMIT_EXCEEDED;
            }
            sp -= 2u;
            if (env->model == NULL || env->model->vtbl == NULL || env->model->vtbl->get == NULL) {
                vm->stack[sp].kind = LNV_BVAL_NULL_;
                sp++;
                break;
            }
            memset(&mv, 0, sizeof(mv));
            r = env->model->vtbl->get(env->model, dyn_path, &mv);
            if (r == LNV_ERR_NOT_FOUND) {
                vm->stack[sp].kind = LNV_BVAL_NULL_;
                sp++;
                break;
            }
            if (r != LNV_OK) return r;
            r = lnv_layout_vm_ui_to_bval_(vm, &mv, &vm->stack[sp]);
            if (r != LNV_OK) return r;
            sp++;
            break;
        }

        case LNVL_OP_ADD:
        case LNVL_OP_SUB:
        case LNVL_OP_MUL:
        case LNVL_OP_DIV:
        case LNVL_OP_MOD: {
            double a, b;
            bool ai, bi;
            if (sp - sp_base < 2u) return LNV_ERR_INVALID_DATA;
            if (!bval_as_num_(&vm->stack[sp - 2u], &a, &ai) || !bval_as_num_(&vm->stack[sp - 1u], &b, &bi)) {
                snprintf(vm->err_msg, sizeof(vm->err_msg), "arithmetic operand is not numeric");
                return LNV_ERR_INVALID_ARGUMENT;
            }
            if (op == LNVL_OP_DIV) {
                double q;
                if (b == 0.0 || !isfinite(a) || !isfinite(b)) {
                    snprintf(vm->err_msg, sizeof(vm->err_msg), "division by zero or non-finite operand");
                    return LNV_ERR_INVALID_ARGUMENT;
                }
                q = a / b;
                if (!isfinite(q)) {
                    snprintf(vm->err_msg, sizeof(vm->err_msg), "division produced NaN/Inf");
                    return LNV_ERR_OVERFLOW;
                }
                vm->stack[sp - 2u].kind = LNV_BVAL_DOUBLE_;
                vm->stack[sp - 2u].u.f64 = q;
                sp--;
                break;
            }
            if (ai && bi) {
                int64_t ia = vm->stack[sp - 2u].u.i64;
                int64_t ib = vm->stack[sp - 1u].u.i64;
                int64_t res = 0;
                bool ok = true;
                if (op == LNVL_OP_ADD) ok = i64_add_checked_(ia, ib, &res);
                else if (op == LNVL_OP_SUB) ok = i64_sub_checked_(ia, ib, &res);
                else if (op == LNVL_OP_MUL) ok = i64_mul_checked_(ia, ib, &res);
                else { /* MOD */
                    if (ib == 0) {
                        snprintf(vm->err_msg, sizeof(vm->err_msg), "modulo by zero");
                        return LNV_ERR_INVALID_ARGUMENT;
                    }
                    if (ia == INT64_MIN && ib == -1) ok = false;
                    else res = ia % ib;
                }
                if (!ok) {
                    snprintf(vm->err_msg, sizeof(vm->err_msg), "int64 arithmetic overflow");
                    return LNV_ERR_OVERFLOW;
                }
                vm->stack[sp - 2u].kind = LNV_BVAL_INT64_;
                vm->stack[sp - 2u].u.i64 = res;
            } else {
                double res = 0.0;
                if (!isfinite(a) || !isfinite(b)) return LNV_ERR_INVALID_ARGUMENT;
                if (op == LNVL_OP_ADD) res = a + b;
                else if (op == LNVL_OP_SUB) res = a - b;
                else if (op == LNVL_OP_MUL) res = a * b;
                else {
                    if (b == 0.0) {
                        snprintf(vm->err_msg, sizeof(vm->err_msg), "floating modulo by zero");
                        return LNV_ERR_INVALID_ARGUMENT;
                    }
                    res = fmod(a, b);
                }
                if (!isfinite(res)) {
                    snprintf(vm->err_msg, sizeof(vm->err_msg), "floating arithmetic produced NaN/Inf");
                    return LNV_ERR_OVERFLOW;
                }
                vm->stack[sp - 2u].kind = LNV_BVAL_DOUBLE_;
                vm->stack[sp - 2u].u.f64 = res;
            }
            sp--;
            break;
        }

        case LNVL_OP_NEG: {
            if (sp <= sp_base) return LNV_ERR_INVALID_DATA;
            if (vm->stack[sp - 1u].kind == LNV_BVAL_INT64_) {
                if (vm->stack[sp - 1u].u.i64 == INT64_MIN) {
                    snprintf(vm->err_msg, sizeof(vm->err_msg), "int64 unary negation overflow");
                    return LNV_ERR_OVERFLOW;
                }
                vm->stack[sp - 1u].u.i64 = -vm->stack[sp - 1u].u.i64;
            } else if (vm->stack[sp - 1u].kind == LNV_BVAL_DOUBLE_) {
                vm->stack[sp - 1u].u.f64 = -vm->stack[sp - 1u].u.f64;
            } else {
                snprintf(vm->err_msg, sizeof(vm->err_msg), "unary '-' operand is not numeric");
                return LNV_ERR_INVALID_ARGUMENT;
            }
            break;
        }

        case LNVL_OP_CONCAT: {
            uint32_t out_off;
            size_t a_add = 0u, b_add = 0u;
            LnvLayoutBVal_ lhs, rhs;
            if (sp - sp_base < 2u) return LNV_ERR_INVALID_DATA;
            lhs = vm->stack[sp - 2u];
            rhs = vm->stack[sp - 1u];
            /* KI-1104: reuse tail-resident operands in vm->str_scratch so chained concats
             * stay O(result) instead of O(N^2) scratch copies. */
            if (lhs.kind == LNV_BVAL_STRING_ && lhs.u.str.is_scratch &&
                rhs.kind == LNV_BVAL_STRING_ && rhs.u.str.is_scratch &&
                (size_t)lhs.u.str.off + (size_t)lhs.u.str.len == (size_t)rhs.u.str.off &&
                (size_t)rhs.u.str.off + (size_t)rhs.u.str.len == vm->str_scratch.len) {
                out_off = lhs.u.str.off;
                a_add = lhs.u.str.len;
                b_add = rhs.u.str.len;
            } else if (lhs.kind == LNV_BVAL_STRING_ && lhs.u.str.is_scratch &&
                       (size_t)lhs.u.str.off + (size_t)lhs.u.str.len == vm->str_scratch.len) {
                out_off = lhs.u.str.off;
                a_add = lhs.u.str.len;
                r = bval_append_fmt_(vm, &rhs, &b_add);
                if (r != LNV_OK) return r;
            } else {
                out_off = (uint32_t)vm->str_scratch.len;
                r = bval_append_fmt_(vm, &lhs, &a_add);
                if (r != LNV_OK) return r;
                r = bval_append_fmt_(vm, &rhs, &b_add);
                if (r != LNV_OK) return r;
            }
            if (a_add > LNV_LAYOUT_MAX_STRING_BYTES || b_add > LNV_LAYOUT_MAX_STRING_BYTES - a_add) {
                snprintf(vm->err_msg, sizeof(vm->err_msg), "string concatenation exceeds 64 KiB limit");
                return LNV_ERR_LIMIT_EXCEEDED;
            }
            vm->stack[sp - 2u].kind = LNV_BVAL_STRING_;
            vm->stack[sp - 2u].u.str.ptr = NULL;
            vm->stack[sp - 2u].u.str.off = out_off;
            vm->stack[sp - 2u].u.str.len = (uint32_t)(a_add + b_add);
            vm->stack[sp - 2u].u.str.is_scratch = 1u;
            sp--;
            break;
        }

        case LNVL_OP_EQ:
        case LNVL_OP_NE: {
            const LnvLayoutBVal_ *lv;
            const LnvLayoutBVal_ *rv;
            bool eq = false;
            double da, db;
            bool ia, ib;
            if (sp - sp_base < 2u) return LNV_ERR_INVALID_DATA;
            lv = &vm->stack[sp - 2u];
            rv = &vm->stack[sp - 1u];
            if (lv->kind == LNV_BVAL_NULL_ && rv->kind == LNV_BVAL_NULL_) {
                eq = true;
            } else if (lv->kind == LNV_BVAL_BOOL_ && rv->kind == LNV_BVAL_BOOL_) {
                eq = (lv->u.b == rv->u.b);
            } else if (bval_as_num_(lv, &da, &ia) && bval_as_num_(rv, &db, &ib)) {
                eq = (ia && ib) ? (lv->u.i64 == rv->u.i64) : (da == db);
            } else if (lv->kind == LNV_BVAL_STRING_ && rv->kind == LNV_BVAL_STRING_) {
                size_t ll = 0u, rl = 0u;
                const char *ls = bval_str_ptr_(vm, lv, &ll);
                const char *rs = bval_str_ptr_(vm, rv, &rl);
                eq = (ll == rl && (ll == 0u || memcmp(ls, rs, ll) == 0));
            }
            vm->stack[sp - 2u].kind = LNV_BVAL_BOOL_;
            vm->stack[sp - 2u].u.b = (op == LNVL_OP_EQ) ? eq : !eq;
            sp--;
            break;
        }

        case LNVL_OP_LT:
        case LNVL_OP_LE:
        case LNVL_OP_GT:
        case LNVL_OP_GE: {
            const LnvLayoutBVal_ *lv;
            const LnvLayoutBVal_ *rv;
            int cmp = 0;
            double da, db;
            bool ia, ib;
            if (sp - sp_base < 2u) return LNV_ERR_INVALID_DATA;
            lv = &vm->stack[sp - 2u];
            rv = &vm->stack[sp - 1u];
            if (bval_as_num_(lv, &da, &ia) && bval_as_num_(rv, &db, &ib)) {
                if (ia && ib) {
                    cmp = (lv->u.i64 < rv->u.i64) ? -1 : ((lv->u.i64 > rv->u.i64) ? 1 : 0);
                } else {
                    if (!isfinite(da) || !isfinite(db)) return LNV_ERR_INVALID_ARGUMENT;
                    cmp = (da < db) ? -1 : ((da > db) ? 1 : 0);
                }
            } else if (lv->kind == LNV_BVAL_STRING_ && rv->kind == LNV_BVAL_STRING_) {
                size_t ll = 0u, rl = 0u, ml;
                const char *ls = bval_str_ptr_(vm, lv, &ll);
                const char *rs = bval_str_ptr_(vm, rv, &rl);
                ml = ll < rl ? ll : rl;
                cmp = ml > 0u ? memcmp(ls, rs, ml) : 0;
                if (cmp == 0) cmp = (ll < rl) ? -1 : ((ll > rl) ? 1 : 0);
            } else {
                snprintf(vm->err_msg, sizeof(vm->err_msg), "ordered comparison requires matching numeric or string operands");
                return LNV_ERR_INVALID_ARGUMENT;
            }
            vm->stack[sp - 2u].kind = LNV_BVAL_BOOL_;
            if (op == LNVL_OP_LT) vm->stack[sp - 2u].u.b = (cmp < 0);
            else if (op == LNVL_OP_LE) vm->stack[sp - 2u].u.b = (cmp <= 0);
            else if (op == LNVL_OP_GT) vm->stack[sp - 2u].u.b = (cmp > 0);
            else vm->stack[sp - 2u].u.b = (cmp >= 0);
            sp--;
            break;
        }

        case LNVL_OP_NOT:
            if (sp <= sp_base) return LNV_ERR_INVALID_DATA;
            vm->stack[sp - 1u].u.b = !lnv_layout_bval_truthy_(&vm->stack[sp - 1u]);
            vm->stack[sp - 1u].kind = LNV_BVAL_BOOL_;
            break;

        case LNVL_OP_JMP: {
            uint16_t tgt;
            if (pc + 2u > code_len) return LNV_ERR_INVALID_DATA;
            tgt = rd_u16_(code + pc);
            pc = tgt;
            break;
        }

        case LNVL_OP_JMP_IF_FALSE:
        case LNVL_OP_JMP_IF_TRUE: {
            uint16_t tgt;
            bool truthy;
            if (pc + 2u > code_len || sp <= sp_base) return LNV_ERR_INVALID_DATA;
            tgt = rd_u16_(code + pc);
            pc += 2u;
            truthy = lnv_layout_bval_truthy_(&vm->stack[--sp]);
            if ((op == LNVL_OP_JMP_IF_FALSE && !truthy) || (op == LNVL_OP_JMP_IF_TRUE && truthy)) {
                pc = tgt;
            }
            break;
        }

        case LNVL_OP_CALL: {
            uint8_t fn_id, argc;
            LnvLayoutBVal_ res;
            if (pc + 2u > code_len) return LNV_ERR_INVALID_DATA;
            fn_id = code[pc++];
            argc = code[pc++];
            if (sp - sp_base < argc) return LNV_ERR_INVALID_DATA;
            r = vm_call_builtin_(vm, fn_id, &vm->stack[sp - argc], argc, &res);
            if (r != LNV_OK) return r;
            sp -= argc;
            if (sp >= LNV_LAYOUT_MAX_VM_STACK) return LNV_ERR_LIMIT_EXCEEDED;
            vm->stack[sp++] = res;
            break;
        }

        case LNVL_OP_RET:
            if (sp != sp_base + 1u) return LNV_ERR_INVALID_DATA;
            *out_bval = vm->stack[sp_base];
            exec->sp = sp_base;
            return LNV_OK;

        default:
            snprintf(vm->err_msg, sizeof(vm->err_msg), "illegal bytecode opcode 0x%02X", (unsigned)op);
            return LNV_ERR_INVALID_DATA;
        }
    }

    snprintf(vm->err_msg, sizeof(vm->err_msg), "bytecode terminated without OP_RET");
    return LNV_ERR_INVALID_DATA;
}

LnvResult lnv_layout_vm_eval_(LnvLayoutVmScratch_ *vm,
                              const LnvLayoutVmEvalEnv_ *env,
                              const LnvlSemaBcod *bcod,
                              LnvLayoutBVal_ *out_bval)
{
    LnvLayoutVmExecState_ exec;
    exec.sp = 0u;
    exec.steps = 0u;
    return lnv_layout_vm_eval_ex_(vm, env, bcod, &exec, out_bval);
}

static int vm_hex_nibble_(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static bool vm_parse_hex_color_(const char *s, size_t len, LnvColor8 *out)
{
    uint8_t c[4] = { 0u, 0u, 0u, 255u };
    size_t i;
    if (s == NULL || len < 4u || s[0] != '#') return false;
    if (len == 4u || len == 5u) {
        for (i = 0u; i < len - 1u; ++i) {
            int n = vm_hex_nibble_(s[1u + i]);
            if (n < 0) return false;
            c[i] = (uint8_t)((n << 4) | n);
        }
    } else if (len == 7u || len == 9u) {
        for (i = 0u; i < (len - 1u) / 2u; ++i) {
            int hi = vm_hex_nibble_(s[1u + i * 2u]);
            int lo = vm_hex_nibble_(s[2u + i * 2u]);
            if (hi < 0 || lo < 0) return false;
            c[i] = (uint8_t)((hi << 4) | lo);
        }
    } else {
        return false;
    }
    *out = lnv_color8(c[0], c[1], c[2], c[3]);
    return true;
}

LnvResult lnv_layout_bval_to_ui_(LnvLayoutVmScratch_ *vm,
                                 const LnvLayoutBVal_ *bv,
                                 LnvValueType target_type,
                                 const LnvPropertyInfo *prop_info,
                                 LnvValue *out_val)
{
    LnvValue v;
    memset(&v, 0, sizeof(v));
    if (bv->kind == LNV_BVAL_NULL_) {
        return LNV_ERR_NOT_FOUND; /* caller falls back to fallback or keeps old value */
    }

    switch (target_type) {
    case LNV_VALUE_BOOL:
        v.type = LNV_VALUE_BOOL;
        v.u.b = lnv_layout_bval_truthy_(bv);
        break;
    case LNV_VALUE_INT32:
        if (bv->kind == LNV_BVAL_INT64_) {
            if (bv->u.i64 < INT32_MIN || bv->u.i64 > INT32_MAX) return LNV_ERR_OVERFLOW;
            v.type = LNV_VALUE_INT32;
            v.u.i = (int32_t)bv->u.i64;
        } else if (bv->kind == LNV_BVAL_DOUBLE_ && isfinite(bv->u.f64)) {
            if (bv->u.f64 < (double)INT32_MIN || bv->u.f64 > (double)INT32_MAX) return LNV_ERR_OVERFLOW;
            v.type = LNV_VALUE_INT32;
            v.u.i = (int32_t)bv->u.f64;
        } else {
            return LNV_ERR_INVALID_ARGUMENT;
        }
        break;
    case LNV_VALUE_FLOAT:
        if (bv->kind == LNV_BVAL_DOUBLE_ && isfinite(bv->u.f64)) {
            v.type = LNV_VALUE_FLOAT;
            v.u.f = (float)bv->u.f64;
        } else if (bv->kind == LNV_BVAL_INT64_) {
            v.type = LNV_VALUE_FLOAT;
            v.u.f = (float)bv->u.i64;
        } else {
            return LNV_ERR_INVALID_ARGUMENT;
        }
        break;
    case LNV_VALUE_LENGTH:
        if (bv->kind == LNV_BVAL_DOUBLE_ && isfinite(bv->u.f64)) {
            v.type = LNV_VALUE_LENGTH;
            v.u.length = lnv_length_dp((float)bv->u.f64);
        } else if (bv->kind == LNV_BVAL_INT64_) {
            v.type = LNV_VALUE_LENGTH;
            v.u.length = lnv_length_dp((float)bv->u.i64);
        } else {
            return LNV_ERR_INVALID_ARGUMENT;
        }
        break;
    case LNV_VALUE_STRING: {
        size_t slen = 0u;
        const char *s;
        if (bv->kind == LNV_BVAL_STRING_) {
            s = bval_str_ptr_(vm, bv, &slen);
            lnv_strbuf_clear(&vm->out_str);
            if (sb_append_n_(&vm->out_str, s, slen) != LNV_OK) return LNV_ERR_OUT_OF_MEMORY;
            v.type = LNV_VALUE_STRING;
            v.u.str.ptr = lnv_strbuf_cstr(&vm->out_str);
            v.u.str.len = vm->out_str.len;
        } else {
            /* Format scalar into out_str. */
            uint32_t start = (uint32_t)vm->str_scratch.len;
            size_t added = 0u;
            LnvResult rr = bval_append_fmt_(vm, bv, &added);
            if (rr != LNV_OK) return rr;
            lnv_strbuf_clear(&vm->out_str);
            if (sb_append_n_(&vm->out_str, lnv_strbuf_cstr(&vm->str_scratch) + start, added) != LNV_OK) {
                return LNV_ERR_OUT_OF_MEMORY;
            }
            v.type = LNV_VALUE_STRING;
            v.u.str.ptr = lnv_strbuf_cstr(&vm->out_str);
            v.u.str.len = vm->out_str.len;
        }
        break;
    }
    case LNV_VALUE_ENUM:
        if (bv->kind == LNV_BVAL_INT64_ && bv->u.i64 >= 0) {
            if (prop_info != NULL && (uint64_t)bv->u.i64 >= (uint64_t)prop_info->value_name_count) {
                return LNV_ERR_INVALID_ARGUMENT;
            }
            v.type = LNV_VALUE_ENUM;
            v.u.bits = (uint32_t)bv->u.i64;
        } else if (bv->kind == LNV_BVAL_STRING_ && prop_info != NULL && prop_info->value_names != NULL) {
            size_t slen = 0u;
            const char *s = bval_str_ptr_(vm, bv, &slen);
            uint32_t i;
            bool found = false;
            for (i = 0u; i < prop_info->value_name_count; ++i) {
                if (prop_info->value_names[i] != NULL &&
                    strlen(prop_info->value_names[i]) == slen &&
                    memcmp(prop_info->value_names[i], s, slen) == 0) {
                    v.type = LNV_VALUE_ENUM;
                    v.u.bits = i;
                    found = true;
                    break;
                }
            }
            if (!found) return LNV_ERR_INVALID_ARGUMENT;
        } else {
            return LNV_ERR_INVALID_ARGUMENT;
        }
        break;
    case LNV_VALUE_FLAGS:
        if (bv->kind == LNV_BVAL_INT64_ && bv->u.i64 >= 0 && bv->u.i64 <= (int64_t)UINT32_MAX) {
            v.type = LNV_VALUE_FLAGS;
            v.u.bits = (uint32_t)bv->u.i64;
        } else {
            return LNV_ERR_INVALID_ARGUMENT;
        }
        break;
    case LNV_VALUE_COLOR:
    case LNV_VALUE_BRUSH: {
        size_t slen = 0u;
        const char *s;
        LnvColor8 col;
        if (bv->kind != LNV_BVAL_STRING_) return LNV_ERR_INVALID_ARGUMENT;
        s = bval_str_ptr_(vm, bv, &slen);
        if (!vm_parse_hex_color_(s, slen, &col)) return LNV_ERR_INVALID_ARGUMENT;
        if (target_type == LNV_VALUE_BRUSH) {
            v.type = LNV_VALUE_BRUSH;
            v.u.brush = lnv_paint_solid(col);
        } else {
            v.type = LNV_VALUE_COLOR;
            v.u.color = col;
        }
        break;
    }
    case LNV_VALUE_DURATION:
        if (bv->kind == LNV_BVAL_INT64_ && bv->u.i64 >= 0) {
            v.type = LNV_VALUE_DURATION;
            v.u.duration_ns = bv->u.i64;
        } else {
            return LNV_ERR_INVALID_ARGUMENT;
        }
        break;
    default:
        return LNV_ERR_INVALID_ARGUMENT;
    }

    *out_val = v;
    return LNV_OK;
}
