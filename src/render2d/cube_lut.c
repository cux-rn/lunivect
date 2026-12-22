/*
 * Lunivect Render2D - standalone Adobe/Resolve .cube LUT parser (RFC-0029 §3.2.3, T6-FX-03b).
 * SPDX-License-Identifier: MIT
 *
 * Pure CPU parser with zero GPU references so static linking omits this object file unless
 * lnv_cube_lut_parse / lnv_cube_lut_free are called.
 */
#include "lunivect/render2d.h"

#include <math.h>
#include <stdint.h>
#include <string.h>

#define LNV_CUBE_MAX_RAW_1D_SIZE_ 65536u
#define LNV_CUBE_F16_MAX_FINITE_  65504.0f
#define LNV_CUBE_F16_ONE_         0x3C00u

static uint16_t cube_f32_to_f16_(float f)
{
    uint32_t bits = 0u;
    uint32_t sign, exp, mant;
    if (f > LNV_CUBE_F16_MAX_FINITE_) f = LNV_CUBE_F16_MAX_FINITE_;
    else if (f < -LNV_CUBE_F16_MAX_FINITE_) f = -LNV_CUBE_F16_MAX_FINITE_;
    memcpy(&bits, &f, sizeof(bits));
    sign = (bits >> 16u) & 0x8000u;
    exp = (bits >> 23u) & 0xFFu;
    mant = bits & 0x007FFFFFu;
    if (exp == 0xFFu) {
        return (uint16_t)(sign | 0x7C00u | (mant != 0u ? (0x0200u | (mant >> 13u)) : 0u));
    }
    if (exp > 142u) {
        return (uint16_t)(sign | 0x7BFFu);
    }
    if (exp < 113u) {
        if (exp < 103u) return (uint16_t)sign;
        mant |= 0x00800000u;
        {
            uint32_t shift = 113u - exp;
            uint32_t sub = mant >> (shift + 13u);
            uint32_t rem = mant & ((1u << (shift + 13u)) - 1u);
            uint32_t half = 1u << (shift + 12u);
            if (rem > half || (rem == half && (sub & 1u) != 0u)) sub++;
            return (uint16_t)(sign | sub);
        }
    }
    {
        uint32_t h_exp = (exp - 112u) << 10u;
        uint32_t h_mant = mant >> 13u;
        uint32_t rem = mant & 0x1FFFu;
        if (rem > 0x1000u || (rem == 0x1000u && (h_mant & 1u) != 0u)) {
            h_mant++;
            if (h_mant == 0x400u) {
                h_mant = 0u;
                h_exp += 0x400u;
            }
        }
        return (uint16_t)(sign | h_exp | h_mant);
    }
}

static bool cube_is_ws_(char c)
{
    return c == ' ' || c == '\t';
}

static char cube_ascii_lower_(char c)
{
    return (c >= 'A' && c <= 'Z') ? (char)(c - 'A' + 'a') : c;
}

static bool cube_is_alpha_(char c)
{
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_';
}

static bool cube_tok_eq_ci_(const char *s, size_t n, const char *lit)
{
    size_t i;
    for (i = 0u; i < n && lit[i] != '\0'; ++i) {
        if (cube_ascii_lower_(s[i]) != lit[i]) return false;
    }
    return i == n && lit[i] == '\0';
}

static bool cube_tok_eq_(const char *s, size_t n, const char *lit)
{
    return strlen(lit) == n && memcmp(s, lit, n) == 0;
}

static void cube_skip_ws_(const char **p, const char *end)
{
    while (*p < end && cube_is_ws_(**p)) (*p)++;
}

static bool cube_next_tok_(const char **p, const char *end, const char **out_tok, size_t *out_len)
{
    const char *s;
    cube_skip_ws_(p, end);
    if (*p >= end) return false;
    s = *p;
    while (*p < end && !cube_is_ws_(**p)) (*p)++;
    *out_tok = s;
    *out_len = (size_t)(*p - s);
    return true;
}

static bool cube_parse_u32_(const char *s, size_t n, uint32_t *out, bool *out_overflow)
{
    uint64_t v = 0u;
    size_t i;
    *out_overflow = false;
    if (n == 0u) return false;
    for (i = 0u; i < n; ++i) {
        unsigned d;
        if (s[i] < '0' || s[i] > '9') return false;
        d = (unsigned)(s[i] - '0');
        v = v * 10u + d;
        if (v > (uint64_t)UINT32_MAX) {
            *out_overflow = true;
            return false;
        }
    }
    *out = (uint32_t)v;
    return true;
}

/* Locale-independent ASCII floating-point parser (rejects NaN, Inf, overflow, comma decimals). */
static LnvResult cube_parse_double_(LnvContext *ctx, uint32_t line_no, const char *s, size_t n, double *out)
{
    size_t i = 0u;
    bool neg = false;
    bool saw_digit = false;
    uint64_t mant = 0u;
    int mant_digits = 0;
    int32_t dec_exp = 0;
    int32_t exp_val = 0;
    bool exp_neg = false;
    bool exp_overflow = false;
    double val;
    static const double k_pow10[] = {
        1.0, 1e1, 1e2, 1e3, 1e4, 1e5, 1e6, 1e7, 1e8, 1e9, 1e10, 1e11, 1e12, 1e13, 1e14, 1e15,
        1e16, 1e32, 1e64, 1e128, 1e256
    };

    if (n == 0u) {
        return lnv_context_fail(ctx, LNV_ERR_INVALID_DATA, "lnv_cube_lut_parse: line %u: empty number", line_no);
    }
    if (s[i] == '+' || s[i] == '-') {
        neg = (s[i] == '-');
        i++;
    }
    if (i == n) {
        return lnv_context_fail(ctx, LNV_ERR_INVALID_DATA, "lnv_cube_lut_parse: line %u: invalid number", line_no);
    }
    if (cube_tok_eq_ci_(s + i, n - i, "nan")) {
        return lnv_context_fail(ctx, LNV_ERR_INVALID_DATA, "lnv_cube_lut_parse: line %u: NaN is not allowed", line_no);
    }
    if (cube_tok_eq_ci_(s + i, n - i, "inf") || cube_tok_eq_ci_(s + i, n - i, "infinity")) {
        return lnv_context_fail(ctx, LNV_ERR_INVALID_DATA, "lnv_cube_lut_parse: line %u: Inf is not allowed", line_no);
    }

    while (i < n && s[i] >= '0' && s[i] <= '9') {
        unsigned d = (unsigned)(s[i] - '0');
        saw_digit = true;
        if (mant_digits == 0 && d == 0u) {
            i++;
            continue;
        }
        if (mant_digits < 18) {
            mant = mant * 10u + d;
            mant_digits++;
        } else if (dec_exp < 1000000) {
            dec_exp++;
        }
        i++;
    }
    if (i < n && s[i] == '.') {
        i++;
        while (i < n && s[i] >= '0' && s[i] <= '9') {
            unsigned d = (unsigned)(s[i] - '0');
            saw_digit = true;
            if (mant_digits == 0 && d == 0u) {
                if (dec_exp > -1000000) dec_exp--;
            } else if (mant_digits < 18) {
                mant = mant * 10u + d;
                mant_digits++;
                if (dec_exp > -1000000) dec_exp--;
            }
            i++;
        }
    }
    if (!saw_digit) {
        return lnv_context_fail(ctx, LNV_ERR_INVALID_DATA, "lnv_cube_lut_parse: line %u: invalid number", line_no);
    }
    if (i < n && (s[i] == 'e' || s[i] == 'E')) {
        bool saw_exp_digit = false;
        i++;
        if (i < n && (s[i] == '+' || s[i] == '-')) {
            exp_neg = (s[i] == '-');
            i++;
        }
        while (i < n && s[i] >= '0' && s[i] <= '9') {
            saw_exp_digit = true;
            if (exp_val < 100000) {
                exp_val = exp_val * 10 + (int32_t)(s[i] - '0');
            } else {
                exp_overflow = true;
            }
            i++;
        }
        if (!saw_exp_digit) {
            return lnv_context_fail(ctx, LNV_ERR_INVALID_DATA,
                                    "lnv_cube_lut_parse: line %u: malformed exponent", line_no);
        }
    }
    if (i != n) {
        return lnv_context_fail(ctx, LNV_ERR_INVALID_DATA,
                                "lnv_cube_lut_parse: line %u: trailing character in number", line_no);
    }
    if (mant == 0u) {
        *out = neg ? -0.0 : 0.0;
        return LNV_OK;
    }
    if (exp_overflow) {
        if (exp_neg) {
            *out = 0.0;
            return LNV_OK;
        }
        return lnv_context_fail(ctx, LNV_ERR_INVALID_DATA,
                                "lnv_cube_lut_parse: line %u: number overflows to Inf", line_no);
    }
    {
        int32_t e = dec_exp + (exp_neg ? -exp_val : exp_val);
        val = (double)mant;
        if (e > 308) {
            /* Check if mantissa digits bring it into finite range before rejecting. */
            if (e + mant_digits - 1 > 308) {
                return lnv_context_fail(ctx, LNV_ERR_INVALID_DATA,
                                        "lnv_cube_lut_parse: line %u: number overflows to Inf", line_no);
            }
        }
        if (e < -342) {
            *out = 0.0;
            return LNV_OK;
        }
        if (e > 0) {
            int32_t rem = e;
            int bit;
            for (bit = 4; bit >= 0; --bit) {
                int32_t step = 16 << bit;
                while (rem >= step) {
                    val *= k_pow10[16 + bit];
                    rem -= step;
                    if (!isfinite(val)) {
                        return lnv_context_fail(ctx, LNV_ERR_INVALID_DATA,
                                                "lnv_cube_lut_parse: line %u: number overflows to Inf", line_no);
                    }
                }
            }
            if (rem > 0) val *= k_pow10[rem];
        } else if (e < 0) {
            int32_t rem = -e;
            int bit;
            for (bit = 4; bit >= 0; --bit) {
                int32_t step = 16 << bit;
                while (rem >= step) {
                    val /= k_pow10[16 + bit];
                    rem -= step;
                }
            }
            if (rem > 0) val /= k_pow10[rem];
        }
    }
    if (!isfinite(val)) {
        return lnv_context_fail(ctx, LNV_ERR_INVALID_DATA,
                                "lnv_cube_lut_parse: line %u: number overflows to Inf", line_no);
    }
    *out = neg ? -val : val;
    return LNV_OK;
}

static void cube_copy_title_(const char *s, size_t n, char dst[LNV_CUBE_LUT_TITLE_MAX])
{
    size_t max_bytes = LNV_CUBE_LUT_TITLE_MAX - 1u;
    size_t len;
    if (n >= 2u && s[0] == '"' && s[n - 1u] == '"') {
        s++;
        n -= 2u;
    }
    len = (n < max_bytes) ? n : max_bytes;
    /* Avoid splitting a multi-byte UTF-8 sequence when truncating. */
    if (len < n) {
        while (len > 0u && (((unsigned char)s[len]) & 0xC0u) == 0x80u) {
            len--;
        }
    }
    if (len > 0u) memcpy(dst, s, len);
    dst[len] = '\0';
}

static double cube_clamp01_(double x)
{
    if (x <= 0.0) return 0.0;
    if (x >= 1.0) return 1.0;
    return x;
}

static bool cube_is_unit_domain_(const double dmin[3], const double dmax[3])
{
    return dmin[0] == 0.0 && dmin[1] == 0.0 && dmin[2] == 0.0 &&
           dmax[0] == 1.0 && dmax[1] == 1.0 && dmax[2] == 1.0;
}

LnvResult lnv_cube_lut_parse(LnvContext *ctx,
                             const LnvAllocator *alloc,
                             const void *data,
                             size_t data_size,
                             LnvCubeLut *out_lut)
{
    const LnvAllocator *a;
    const char *cur;
    const char *end;
    uint32_t line_no = 0u;
    uint32_t lut_dim = 0u; /* 0 = unset, 1 = 1D, 3 = 3D */
    uint32_t raw_n = 0u;
    size_t expected = 0u;
    size_t count = 0u;
    bool saw_title = false;
    bool saw_dmin = false;
    bool saw_dmax = false;
    bool saw_range1d = false;
    bool saw_range3d = false;
    bool data_started = false;
    uint32_t dmin_line = 0u;
    uint32_t dmax_line = 0u;
    uint32_t range_line = 0u;
    double dmin[3] = {0.0, 0.0, 0.0};
    double dmax[3] = {1.0, 1.0, 1.0};
    char title[LNV_CUBE_LUT_TITLE_MAX];
    float *raw = NULL;
    size_t raw_bytes = 0u;
    uint16_t *pixels = NULL;
    size_t px_bytes = 0u;
    uint32_t out_w = 0u;
    uint32_t out_h = 0u;
    LnvFilterLutMode mode = LNV_FILTER_LUT_CURVES;
    LnvResult r = LNV_OK;

    if (out_lut != NULL) *out_lut = lnv_cube_lut_default();
    if (ctx == NULL || out_lut == NULL || (data == NULL && data_size > 0u)) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    if (data_size == 0u) {
        return lnv_context_fail(ctx, LNV_ERR_INVALID_DATA, "lnv_cube_lut_parse: line 1: empty input");
    }
    if (data_size > LNV_CUBE_LUT_MAX_FILE_BYTES) {
        return lnv_context_fail(ctx, LNV_ERR_LIMIT_EXCEEDED,
                                "lnv_cube_lut_parse: line 0: file exceeds %u byte limit",
                                (unsigned)LNV_CUBE_LUT_MAX_FILE_BYTES);
    }
    a = (alloc != NULL) ? alloc : lnv_context_allocator(ctx);
    memset(title, 0, sizeof(title));
    cur = (const char *)data;
    end = cur + data_size;

    /* Skip optional UTF-8 BOM. */
    if (data_size >= 3u &&
        (unsigned char)cur[0] == 0xEFu &&
        (unsigned char)cur[1] == 0xBBu &&
        (unsigned char)cur[2] == 0xBFu) {
        cur += 3;
    }

    while (cur < end) {
        const char *ls = cur;
        const char *le;
        const char *p;
        const char *tok = NULL;
        size_t tlen = 0u;

        line_no++;
        while (cur < end && *cur != '\n' && *cur != '\r') {
            if (*cur == '\0') {
                r = lnv_context_fail(ctx, LNV_ERR_INVALID_DATA,
                                     "lnv_cube_lut_parse: line %u: embedded NUL byte", line_no);
                goto fail;
            }
            cur++;
        }
        le = cur;
        if (cur < end) {
            if (*cur == '\r' && (cur + 1 < end) && cur[1] == '\n') cur += 2;
            else cur += 1;
        }

        /* Trim leading/trailing ASCII spaces and tabs. */
        while (ls < le && cube_is_ws_(*ls)) ls++;
        while (le > ls && cube_is_ws_(le[-1])) le--;
        if (ls == le || *ls == '#') continue;

        p = ls;
        if (cube_is_alpha_(*p)) {
            if (data_started) {
                r = lnv_context_fail(ctx, LNV_ERR_INVALID_DATA,
                                     "lnv_cube_lut_parse: line %u: header keyword after LUT data", line_no);
                goto fail;
            }
            (void)cube_next_tok_(&p, le, &tok, &tlen);
            if (cube_tok_eq_(tok, tlen, "TITLE")) {
                if (saw_title) {
                    r = lnv_context_fail(ctx, LNV_ERR_INVALID_DATA,
                                         "lnv_cube_lut_parse: line %u: duplicate TITLE", line_no);
                    goto fail;
                }
                saw_title = true;
                cube_skip_ws_(&p, le);
                cube_copy_title_(p, (size_t)(le - p), title);
            } else if (cube_tok_eq_(tok, tlen, "LUT_1D_SIZE")) {
                uint32_t sz = 0u;
                bool ov = false;
                if (lut_dim == 3u) {
                    r = lnv_context_fail(ctx, LNV_ERR_UNSUPPORTED,
                                         "lnv_cube_lut_parse: line %u: mixed 1D and 3D LUT sizes are unsupported",
                                         line_no);
                    goto fail;
                }
                if (lut_dim == 1u) {
                    r = lnv_context_fail(ctx, LNV_ERR_INVALID_DATA,
                                         "lnv_cube_lut_parse: line %u: duplicate LUT_1D_SIZE", line_no);
                    goto fail;
                }
                if (!cube_next_tok_(&p, le, &tok, &tlen) || !cube_parse_u32_(tok, tlen, &sz, &ov)) {
                    r = lnv_context_fail(ctx, ov ? LNV_ERR_LIMIT_EXCEEDED : LNV_ERR_INVALID_DATA,
                                         "lnv_cube_lut_parse: line %u: invalid LUT_1D_SIZE", line_no);
                    goto fail;
                }
                cube_skip_ws_(&p, le);
                if (p != le) {
                    r = lnv_context_fail(ctx, LNV_ERR_INVALID_DATA,
                                         "lnv_cube_lut_parse: line %u: extra token after LUT_1D_SIZE", line_no);
                    goto fail;
                }
                if (sz < 2u) {
                    r = lnv_context_fail(ctx, LNV_ERR_INVALID_DATA,
                                         "lnv_cube_lut_parse: line %u: LUT_1D_SIZE must be >= 2", line_no);
                    goto fail;
                }
                if (sz > LNV_CUBE_MAX_RAW_1D_SIZE_) {
                    r = lnv_context_fail(ctx, LNV_ERR_LIMIT_EXCEEDED,
                                         "lnv_cube_lut_parse: line %u: LUT_1D_SIZE %u exceeds raw limit %u",
                                         line_no, (unsigned)sz, (unsigned)LNV_CUBE_MAX_RAW_1D_SIZE_);
                    goto fail;
                }
                lut_dim = 1u;
                raw_n = sz;
                expected = (size_t)sz;
            } else if (cube_tok_eq_(tok, tlen, "LUT_3D_SIZE")) {
                uint32_t sz = 0u;
                bool ov = false;
                if (lut_dim == 1u) {
                    r = lnv_context_fail(ctx, LNV_ERR_UNSUPPORTED,
                                         "lnv_cube_lut_parse: line %u: mixed 1D and 3D LUT sizes are unsupported",
                                         line_no);
                    goto fail;
                }
                if (lut_dim == 3u) {
                    r = lnv_context_fail(ctx, LNV_ERR_INVALID_DATA,
                                         "lnv_cube_lut_parse: line %u: duplicate LUT_3D_SIZE", line_no);
                    goto fail;
                }
                if (!cube_next_tok_(&p, le, &tok, &tlen) || !cube_parse_u32_(tok, tlen, &sz, &ov)) {
                    r = lnv_context_fail(ctx, ov ? LNV_ERR_LIMIT_EXCEEDED : LNV_ERR_INVALID_DATA,
                                         "lnv_cube_lut_parse: line %u: invalid LUT_3D_SIZE", line_no);
                    goto fail;
                }
                cube_skip_ws_(&p, le);
                if (p != le) {
                    r = lnv_context_fail(ctx, LNV_ERR_INVALID_DATA,
                                         "lnv_cube_lut_parse: line %u: extra token after LUT_3D_SIZE", line_no);
                    goto fail;
                }
                if (sz < LNV_CUBE_LUT_MIN_3D_SIZE || sz > LNV_CUBE_LUT_MAX_3D_SIZE) {
                    r = lnv_context_fail(ctx, LNV_ERR_LIMIT_EXCEEDED,
                                         "lnv_cube_lut_parse: line %u: LUT_3D_SIZE %u outside [%u, %u]",
                                         line_no, (unsigned)sz, (unsigned)LNV_CUBE_LUT_MIN_3D_SIZE,
                                         (unsigned)LNV_CUBE_LUT_MAX_3D_SIZE);
                    goto fail;
                }
                lut_dim = 3u;
                raw_n = sz;
                expected = (size_t)sz * (size_t)sz * (size_t)sz;
            } else if (cube_tok_eq_(tok, tlen, "DOMAIN_MIN") || cube_tok_eq_(tok, tlen, "DOMAIN_MAX")) {
                bool is_min = (tok[8] == 'I');
                double *dst = is_min ? dmin : dmax;
                int c;
                if (saw_range1d || saw_range3d) {
                    r = lnv_context_fail(ctx, LNV_ERR_INVALID_DATA,
                                         "lnv_cube_lut_parse: line %u: DOMAIN_MIN/MAX conflicts with LUT_*_INPUT_RANGE",
                                         line_no);
                    goto fail;
                }
                if ((is_min && saw_dmin) || (!is_min && saw_dmax)) {
                    r = lnv_context_fail(ctx, LNV_ERR_INVALID_DATA,
                                         "lnv_cube_lut_parse: line %u: duplicate %s",
                                         line_no, is_min ? "DOMAIN_MIN" : "DOMAIN_MAX");
                    goto fail;
                }
                for (c = 0; c < 3; ++c) {
                    if (!cube_next_tok_(&p, le, &tok, &tlen)) {
                        r = lnv_context_fail(ctx, LNV_ERR_INVALID_DATA,
                                             "lnv_cube_lut_parse: line %u: expected 3 values for %s",
                                             line_no, is_min ? "DOMAIN_MIN" : "DOMAIN_MAX");
                        goto fail;
                    }
                    r = cube_parse_double_(ctx, line_no, tok, tlen, &dst[c]);
                    if (r != LNV_OK) goto fail;
                }
                cube_skip_ws_(&p, le);
                if (p != le) {
                    r = lnv_context_fail(ctx, LNV_ERR_INVALID_DATA,
                                         "lnv_cube_lut_parse: line %u: extra token after %s",
                                         line_no, is_min ? "DOMAIN_MIN" : "DOMAIN_MAX");
                    goto fail;
                }
                if (is_min) {
                    saw_dmin = true;
                    dmin_line = line_no;
                } else {
                    saw_dmax = true;
                    dmax_line = line_no;
                }
            } else if (cube_tok_eq_(tok, tlen, "LUT_1D_INPUT_RANGE") ||
                       cube_tok_eq_(tok, tlen, "LUT_3D_INPUT_RANGE")) {
                bool is_1d = (tok[4] == '1');
                double lo = 0.0, hi = 1.0;
                if (saw_dmin || saw_dmax || saw_range1d || saw_range3d) {
                    r = lnv_context_fail(ctx, LNV_ERR_INVALID_DATA,
                                         "lnv_cube_lut_parse: line %u: conflicting or duplicate input range",
                                         line_no);
                    goto fail;
                }
                if (!cube_next_tok_(&p, le, &tok, &tlen)) {
                    r = lnv_context_fail(ctx, LNV_ERR_INVALID_DATA,
                                         "lnv_cube_lut_parse: line %u: expected 2 values for input range",
                                         line_no);
                    goto fail;
                }
                r = cube_parse_double_(ctx, line_no, tok, tlen, &lo);
                if (r != LNV_OK) goto fail;
                if (!cube_next_tok_(&p, le, &tok, &tlen)) {
                    r = lnv_context_fail(ctx, LNV_ERR_INVALID_DATA,
                                         "lnv_cube_lut_parse: line %u: expected 2 values for input range",
                                         line_no);
                    goto fail;
                }
                r = cube_parse_double_(ctx, line_no, tok, tlen, &hi);
                if (r != LNV_OK) goto fail;
                cube_skip_ws_(&p, le);
                if (p != le) {
                    r = lnv_context_fail(ctx, LNV_ERR_INVALID_DATA,
                                         "lnv_cube_lut_parse: line %u: extra token after input range",
                                         line_no);
                    goto fail;
                }
                dmin[0] = dmin[1] = dmin[2] = lo;
                dmax[0] = dmax[1] = dmax[2] = hi;
                range_line = line_no;
                if (is_1d) saw_range1d = true;
                else saw_range3d = true;
            } else {
                r = lnv_context_fail(ctx, LNV_ERR_INVALID_DATA,
                                     "lnv_cube_lut_parse: line %u: unknown keyword", line_no);
                goto fail;
            }
            continue;
        }

        /* Data line. */
        if (!data_started) {
            int c;
            size_t floats = 0u;
            if (lut_dim == 0u) {
                r = lnv_context_fail(ctx, LNV_ERR_INVALID_DATA,
                                     "lnv_cube_lut_parse: line %u: LUT data before LUT_1D_SIZE/LUT_3D_SIZE",
                                     line_no);
                goto fail;
            }
            if ((saw_range1d && lut_dim != 1u) || (saw_range3d && lut_dim != 3u)) {
                r = lnv_context_fail(ctx, LNV_ERR_INVALID_DATA,
                                     "lnv_cube_lut_parse: line %u: input range does not match LUT dimension",
                                     range_line);
                goto fail;
            }
            for (c = 0; c < 3; ++c) {
                if (!(dmin[c] < dmax[c])) {
                    uint32_t bad_line = range_line != 0u ? range_line : (dmax_line != 0u ? dmax_line : dmin_line);
                    r = lnv_context_fail(ctx, LNV_ERR_INVALID_DATA,
                                         "lnv_cube_lut_parse: line %u: domain min must be strictly less than max",
                                         bad_line);
                    goto fail;
                }
            }
            if (lnv_mul_overflow_size(expected, 3u, &floats) ||
                lnv_mul_overflow_size(floats, sizeof(float), &raw_bytes)) {
                r = lnv_context_fail(ctx, LNV_ERR_LIMIT_EXCEEDED,
                                     "lnv_cube_lut_parse: line %u: LUT buffer size overflow", line_no);
                goto fail;
            }
            raw = (float *)lnv_alloc(a, raw_bytes, LNV_ALIGNOF(float));
            if (raw == NULL) {
                r = lnv_context_fail(ctx, LNV_ERR_OUT_OF_MEMORY,
                                     "lnv_cube_lut_parse: line %u: out of memory", line_no);
                goto fail;
            }
            data_started = true;
        }
        if (count >= expected) {
            r = lnv_context_fail(ctx, LNV_ERR_INVALID_DATA,
                                 "lnv_cube_lut_parse: line %u: too many LUT entries (expected %u)",
                                 line_no, (unsigned)expected);
            goto fail;
        }
        {
            double rgb[3];
            int c;
            for (c = 0; c < 3; ++c) {
                if (!cube_next_tok_(&p, le, &tok, &tlen)) {
                    r = lnv_context_fail(ctx, LNV_ERR_INVALID_DATA,
                                         "lnv_cube_lut_parse: line %u: expected 3 RGB values", line_no);
                    goto fail;
                }
                r = cube_parse_double_(ctx, line_no, tok, tlen, &rgb[c]);
                if (r != LNV_OK) goto fail;
                raw[count * 3u + (size_t)c] = (float)rgb[c];
            }
            cube_skip_ws_(&p, le);
            if (p != le) {
                r = lnv_context_fail(ctx, LNV_ERR_INVALID_DATA,
                                     "lnv_cube_lut_parse: line %u: extra token after RGB values", line_no);
                goto fail;
            }
        }
        count++;
    }

    if (lut_dim == 0u) {
        r = lnv_context_fail(ctx, LNV_ERR_INVALID_DATA,
                             "lnv_cube_lut_parse: line %u: missing LUT_1D_SIZE/LUT_3D_SIZE",
                             line_no > 0u ? line_no : 1u);
        goto fail;
    }
    if (count != expected) {
        r = lnv_context_fail(ctx, LNV_ERR_INVALID_DATA,
                             "lnv_cube_lut_parse: line %u: wrong LUT entry count (got %u, expected %u)",
                             line_no, (unsigned)count, (unsigned)expected);
        goto fail;
    }

    if (lut_dim == 1u) {
        out_w = (raw_n > LNV_CUBE_LUT_MAX_1D_SIZE) ? LNV_CUBE_LUT_MAX_1D_SIZE : raw_n;
        out_h = 1u;
        mode = LNV_FILTER_LUT_CURVES;
    } else {
        out_w = raw_n * raw_n;
        out_h = raw_n;
        mode = LNV_FILTER_LUT_CUBE;
    }

    {
        size_t texels = 0u;
        if (lnv_mul_overflow_size((size_t)out_w, (size_t)out_h, &texels) ||
            lnv_mul_overflow_size(texels, 4u * sizeof(uint16_t), &px_bytes)) {
            r = lnv_context_fail(ctx, LNV_ERR_LIMIT_EXCEEDED,
                                 "lnv_cube_lut_parse: line %u: output texture size overflow", line_no);
            goto fail;
        }
    }
    pixels = (uint16_t *)lnv_alloc(a, px_bytes, LNV_ALIGNOF(uint16_t));
    if (pixels == NULL) {
        r = lnv_context_fail(ctx, LNV_ERR_OUT_OF_MEMORY,
                             "lnv_cube_lut_parse: line %u: out of memory", line_no);
        goto fail;
    }

    if (lut_dim == 1u) {
        bool unit = cube_is_unit_domain_(dmin, dmax);
        bool direct = unit && (out_w == raw_n);
        uint32_t i;
        for (i = 0u; i < out_w; ++i) {
            float out_r, out_g, out_b;
            float out_a = (float)((double)i / (double)(out_w - 1u));
            uint16_t *dst = pixels + (size_t)i * 4u;
            if (direct) {
                out_r = raw[(size_t)i * 3u + 0u];
                out_g = raw[(size_t)i * 3u + 1u];
                out_b = raw[(size_t)i * 3u + 2u];
            } else {
                double u = (double)i / (double)(out_w - 1u);
                float vals[3];
                int c;
                for (c = 0; c < 3; ++c) {
                    double g = unit ? u : cube_clamp01_((u - dmin[c]) / (dmax[c] - dmin[c]));
                    double pos = g * (double)(raw_n - 1u);
                    uint32_t i0 = (uint32_t)floor(pos);
                    uint32_t i1 = (i0 + 1u < raw_n) ? (i0 + 1u) : i0;
                    double t = pos - (double)i0;
                    float v0 = raw[(size_t)i0 * 3u + (size_t)c];
                    float v1 = raw[(size_t)i1 * 3u + (size_t)c];
                    vals[c] = (float)((double)v0 + ((double)v1 - (double)v0) * t);
                }
                out_r = vals[0];
                out_g = vals[1];
                out_b = vals[2];
            }
            dst[0] = cube_f32_to_f16_(out_r);
            dst[1] = cube_f32_to_f16_(out_g);
            dst[2] = cube_f32_to_f16_(out_b);
            dst[3] = cube_f32_to_f16_(out_a);
        }
    } else {
        bool unit = cube_is_unit_domain_(dmin, dmax);
        uint32_t n = raw_n;
        double span_r = dmax[0] - dmin[0];
        double span_g = dmax[1] - dmin[1];
        double span_b = dmax[2] - dmin[2];
        uint32_t b, g, ri;
        for (b = 0u; b < n; ++b) {
            double tb = 0.0;
            uint32_t b0 = b, b1 = b;
            double fb = 0.0;
            if (!unit) {
                double u = (double)b / (double)(n - 1u);
                tb = cube_clamp01_((u - dmin[2]) / span_b) * (double)(n - 1u);
                b0 = (uint32_t)floor(tb);
                b1 = (b0 + 1u < n) ? (b0 + 1u) : b0;
                fb = tb - (double)b0;
            }
            for (g = 0u; g < n; ++g) {
                double tg = 0.0;
                uint32_t g0 = g, g1 = g;
                double fg = 0.0;
                if (!unit) {
                    double u = (double)g / (double)(n - 1u);
                    tg = cube_clamp01_((u - dmin[1]) / span_g) * (double)(n - 1u);
                    g0 = (uint32_t)floor(tg);
                    g1 = (g0 + 1u < n) ? (g0 + 1u) : g0;
                    fg = tg - (double)g0;
                }
                for (ri = 0u; ri < n; ++ri) {
                    size_t dst_idx = ((size_t)g * (size_t)out_w + (size_t)b * (size_t)n + (size_t)ri) * 4u;
                    uint16_t *dst = pixels + dst_idx;
                    if (unit) {
                        size_t src_idx = (((size_t)b * (size_t)n + (size_t)g) * (size_t)n + (size_t)ri) * 3u;
                        dst[0] = cube_f32_to_f16_(raw[src_idx + 0u]);
                        dst[1] = cube_f32_to_f16_(raw[src_idx + 1u]);
                        dst[2] = cube_f32_to_f16_(raw[src_idx + 2u]);
                        dst[3] = LNV_CUBE_F16_ONE_;
                    } else {
                        double u = (double)ri / (double)(n - 1u);
                        double tr = cube_clamp01_((u - dmin[0]) / span_r) * (double)(n - 1u);
                        uint32_t r0 = (uint32_t)floor(tr);
                        uint32_t r1 = (r0 + 1u < n) ? (r0 + 1u) : r0;
                        double fr = tr - (double)r0;
                        size_t i000 = (((size_t)b0 * n + g0) * n + r0) * 3u;
                        size_t i100 = (((size_t)b0 * n + g0) * n + r1) * 3u;
                        size_t i010 = (((size_t)b0 * n + g1) * n + r0) * 3u;
                        size_t i110 = (((size_t)b0 * n + g1) * n + r1) * 3u;
                        size_t i001 = (((size_t)b1 * n + g0) * n + r0) * 3u;
                        size_t i101 = (((size_t)b1 * n + g0) * n + r1) * 3u;
                        size_t i011 = (((size_t)b1 * n + g1) * n + r0) * 3u;
                        size_t i111 = (((size_t)b1 * n + g1) * n + r1) * 3u;
                        int c;
                        for (c = 0; c < 3; ++c) {
                            double c00 = (double)raw[i000 + c] + ((double)raw[i100 + c] - (double)raw[i000 + c]) * fr;
                            double c10 = (double)raw[i010 + c] + ((double)raw[i110 + c] - (double)raw[i010 + c]) * fr;
                            double c01 = (double)raw[i001 + c] + ((double)raw[i101 + c] - (double)raw[i001 + c]) * fr;
                            double c11 = (double)raw[i011 + c] + ((double)raw[i111 + c] - (double)raw[i011 + c]) * fr;
                            double c0 = c00 + (c10 - c00) * fg;
                            double c1 = c01 + (c11 - c01) * fg;
                            dst[c] = cube_f32_to_f16_((float)(c0 + (c1 - c0) * fb));
                        }
                        dst[3] = LNV_CUBE_F16_ONE_;
                    }
                }
            }
        }
    }

    lnv_free(a, raw, raw_bytes, LNV_ALIGNOF(float));
    out_lut->size = (uint32_t)sizeof(LnvCubeLut);
    out_lut->alloc = a;
    out_lut->pixels = pixels;
    out_lut->byte_size = px_bytes;
    out_lut->width = out_w;
    out_lut->height = out_h;
    out_lut->mode = mode;
    out_lut->format = LNV_GPU_FORMAT_RGBA16_FLOAT;
    memcpy(out_lut->title, title, sizeof(title));
    return LNV_OK;

fail:
    if (raw != NULL) lnv_free(a, raw, raw_bytes, LNV_ALIGNOF(float));
    if (pixels != NULL) lnv_free(a, pixels, px_bytes, LNV_ALIGNOF(uint16_t));
    *out_lut = lnv_cube_lut_default();
    return r;
}

void lnv_cube_lut_free(LnvCubeLut *lut)
{
    if (lut == NULL) return;
    if (lut->pixels != NULL && lut->alloc != NULL) {
        lnv_free(lut->alloc, lut->pixels, lut->byte_size, LNV_ALIGNOF(uint16_t));
    }
    *lut = lnv_cube_lut_default();
}
