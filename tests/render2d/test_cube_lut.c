/*
 * Unit tests: standalone .cube LUT parser (RFC-0029 §3.2.3, T6-FX-03b).
 * SPDX-License-Identifier: MIT
 *
 * Pure CPU tests: zero GPU device required. All test inputs are generated in memory.
 */
#include "lnv_test.h"
#include "lunivect/render2d.h"

#include <locale.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static float f16_to_f32_(uint16_t h)
{
    uint32_t sign = ((uint32_t)h & 0x8000u) << 16u;
    uint32_t exp = (h >> 10u) & 0x1Fu;
    uint32_t mant = h & 0x03FFu;
    uint32_t bits = 0u;
    float out = 0.0f;
    if (exp == 0u) {
        if (mant == 0u) {
            bits = sign;
        } else {
            int e = -14;
            while ((mant & 0x0400u) == 0u) {
                mant <<= 1u;
                e--;
            }
            mant &= 0x03FFu;
            bits = sign | ((uint32_t)(e + 127) << 23u) | (mant << 13u);
        }
    } else if (exp == 0x1Fu) {
        bits = sign | 0x7F800000u | (mant << 13u);
    } else {
        bits = sign | ((exp - 15u + 127u) << 23u) | (mant << 13u);
    }
    memcpy(&out, &bits, sizeof(out));
    return out;
}

static void check_near_(float got, float exp, float tol)
{
    LNV_CHECK(isfinite(got) && fabsf(got - exp) <= tol);
}

static void check_parse_fail_(LnvContext *ctx, const char *text, size_t len,
                              LnvResult expected_res, const char *expected_line)
{
    LnvCubeLut lut = lnv_cube_lut_default();
    LnvResult r = lnv_cube_lut_parse(ctx, NULL, text, len, &lut);
    LNV_CHECK_EQ_INT(r, expected_res);
    LNV_CHECK(lut.pixels == NULL);
    LNV_CHECK_EQ_U64(lut.width, 0u);
    LNV_CHECK_EQ_U64(lut.height, 0u);
    if (expected_line != NULL) {
        const char *err = lnv_context_last_error(ctx);
        LNV_CHECK(err != NULL && strstr(err, expected_line) != NULL);
    }
}

static void test_cube_lut_1d_and_bom_crlf(void)
{
    static const char k_lut[] =
        "\xEF\xBB\xBF"
        "# comment line\r\n"
        "\r\n"
        "TITLE \"Warm 1D\"\r\n"
        "LUT_1D_SIZE 4\r\n"
        "0.0 0.1 0.2\r\n"
        "0.3 0.4 0.5\r\n"
        "0.6 0.7 0.8\r\n"
        "1.2 -0.1 1.0\r\n";
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvCubeLut lut = lnv_cube_lut_default();
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    LNV_CHECK_OK(lnv_cube_lut_parse(ctx, NULL, k_lut, sizeof(k_lut) - 1u, &lut));
    LNV_CHECK_EQ_U64(lut.width, 4u);
    LNV_CHECK_EQ_U64(lut.height, 1u);
    LNV_CHECK_EQ_INT(lut.mode, LNV_FILTER_LUT_CURVES);
    LNV_CHECK_EQ_INT(lut.format, LNV_GPU_FORMAT_RGBA16_FLOAT);
    LNV_CHECK_EQ_U64(lut.byte_size, 4u * 8u);
    LNV_CHECK(strcmp(lut.title, "Warm 1D") == 0);
    /* Verify HDR > 1.0 and negative values preserved, and alpha is identity ramp. */
    check_near_(f16_to_f32_(lut.pixels[0]), 0.0f, 1e-3f);
    check_near_(f16_to_f32_(lut.pixels[1]), 0.1f, 1e-3f);
    check_near_(f16_to_f32_(lut.pixels[2]), 0.2f, 1e-3f);
    check_near_(f16_to_f32_(lut.pixels[3]), 0.0f, 1e-3f);
    check_near_(f16_to_f32_(lut.pixels[4 + 3]), 1.0f / 3.0f, 1e-3f);
    check_near_(f16_to_f32_(lut.pixels[8 + 3]), 2.0f / 3.0f, 1e-3f);
    check_near_(f16_to_f32_(lut.pixels[12 + 0]), 1.2f, 2e-3f);
    check_near_(f16_to_f32_(lut.pixels[12 + 1]), -0.1f, 1e-3f);
    check_near_(f16_to_f32_(lut.pixels[12 + 2]), 1.0f, 1e-3f);
    check_near_(f16_to_f32_(lut.pixels[12 + 3]), 1.0f, 1e-3f);
    lnv_cube_lut_free(&lut);
    lnv_cube_lut_free(&lut);
    lnv_cube_lut_free(NULL);
    lnv_context_destroy(ctx);
}

static void test_cube_lut_3d_order_and_domain(void)
{
    /* .cube 3D order: R varies fastest, then G, then B.
     * Render2D atlas layout: width=N*N, height=N, texel (col = b*N + r, row = g). */
    static const char k_cube[] =
        "TITLE 3D_Identity_Perm\n"
        "LUT_3D_SIZE 2\n"
        "0.0 0.0 0.0\n" /* (r=0,g=0,b=0) -> col=0, row=0 */
        "1.0 0.0 0.0\n" /* (r=1,g=0,b=0) -> col=1, row=0 */
        "0.0 1.0 0.0\n" /* (r=0,g=1,b=0) -> col=0, row=1 */
        "1.0 1.0 0.0\n" /* (r=1,g=1,b=0) -> col=1, row=1 */
        "0.0 0.0 1.0\n" /* (r=0,g=0,b=1) -> col=2, row=0 */
        "1.0 0.0 1.0\n" /* (r=1,g=0,b=1) -> col=3, row=0 */
        "0.0 1.0 1.0\n" /* (r=0,g=1,b=1) -> col=2, row=1 */
        "1.0 1.0 1.0\n";/* (r=1,g=1,b=1) -> col=3, row=1 */
    static const char k_dom1d[] =
        "LUT_1D_SIZE 2\n"
        "DOMAIN_MIN 0.25 0.0 0.0\n"
        "DOMAIN_MAX 0.75 1.0 1.0\n"
        "0.0 0.0 0.0\n"
        "1.0 1.0 1.0\n";
    static const char k_rng1d[] =
        "LUT_1D_SIZE 3\n"
        "LUT_1D_INPUT_RANGE 0.25 0.75\n"
        "0.0 0.0 0.0\n"
        "0.5 0.5 0.5\n"
        "1.0 1.0 1.0\n";
    static const char k_dom3d[] =
        "LUT_3D_SIZE 3\n"
        "LUT_3D_INPUT_RANGE 0.0 0.5\n"
        "0 0 0\n0.5 0 0\n1 0 0\n"
        "0 0.5 0\n0.5 0.5 0\n1 0.5 0\n"
        "0 1 0\n0.5 1 0\n1 1 0\n"
        "0 0 0.5\n0.5 0 0.5\n1 0 0.5\n"
        "0 0.5 0.5\n0.5 0.5 0.5\n1 0.5 0.5\n"
        "0 1 0.5\n0.5 1 0.5\n1 1 0.5\n"
        "0 0 1\n0.5 0 1\n1 0 1\n"
        "0 0.5 1\n0.5 0.5 1\n1 0.5 1\n"
        "0 1 1\n0.5 1 1\n1 1 1\n";
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvCubeLut lut = lnv_cube_lut_default();
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);

    LNV_CHECK_OK(lnv_cube_lut_parse(ctx, NULL, k_cube, sizeof(k_cube) - 1u, &lut));
    LNV_CHECK_EQ_U64(lut.width, 4u);
    LNV_CHECK_EQ_U64(lut.height, 2u);
    LNV_CHECK_EQ_INT(lut.mode, LNV_FILTER_LUT_CUBE);
    LNV_CHECK(strcmp(lut.title, "3D_Identity_Perm") == 0);
    /* Texel (col=2, row=0) is b=1, g=0, r=0 => (0, 0, 1, 1). */
    check_near_(f16_to_f32_(lut.pixels[(0u * 4u + 2u) * 4u + 0u]), 0.0f, 1e-3f);
    check_near_(f16_to_f32_(lut.pixels[(0u * 4u + 2u) * 4u + 2u]), 1.0f, 1e-3f);
    check_near_(f16_to_f32_(lut.pixels[(0u * 4u + 2u) * 4u + 3u]), 1.0f, 1e-3f);
    /* Texel (col=1, row=1) is b=0, g=1, r=1 => (1, 1, 0, 1). */
    check_near_(f16_to_f32_(lut.pixels[(1u * 4u + 1u) * 4u + 0u]), 1.0f, 1e-3f);
    check_near_(f16_to_f32_(lut.pixels[(1u * 4u + 1u) * 4u + 1u]), 1.0f, 1e-3f);
    check_near_(f16_to_f32_(lut.pixels[(1u * 4u + 1u) * 4u + 2u]), 0.0f, 1e-3f);
    lnv_cube_lut_free(&lut);

    /* DOMAIN_MIN/MAX on 1D: R domain [0.25, 0.75] resampled onto [0, 1] => still [0, 1] clamped. */
    LNV_CHECK_OK(lnv_cube_lut_parse(ctx, NULL, k_dom1d, sizeof(k_dom1d) - 1u, &lut));
    check_near_(f16_to_f32_(lut.pixels[0]), 0.0f, 1e-3f);
    check_near_(f16_to_f32_(lut.pixels[4]), 1.0f, 1e-3f);
    lnv_cube_lut_free(&lut);

    /* LUT_1D_INPUT_RANGE [0.25, 0.75] with 3 entries: u=0.0->0.0, u=0.5->0.5, u=1.0->1.0. */
    LNV_CHECK_OK(lnv_cube_lut_parse(ctx, NULL, k_rng1d, sizeof(k_rng1d) - 1u, &lut));
    check_near_(f16_to_f32_(lut.pixels[0]), 0.0f, 1e-3f);
    check_near_(f16_to_f32_(lut.pixels[4]), 0.5f, 1e-3f);
    check_near_(f16_to_f32_(lut.pixels[8]), 1.0f, 1e-3f);
    lnv_cube_lut_free(&lut);

    /* 3D LUT_3D_INPUT_RANGE [0, 0.5]: u=0.5 maps to g=1.0 (table value 1.0), u=1.0 clamps to 1.0. */
    LNV_CHECK_OK(lnv_cube_lut_parse(ctx, NULL, k_dom3d, sizeof(k_dom3d) - 1u, &lut));
    check_near_(f16_to_f32_(lut.pixels[(0u * 9u + 0u) * 4u + 0u]), 0.0f, 1e-3f);
    check_near_(f16_to_f32_(lut.pixels[(0u * 9u + 1u) * 4u + 0u]), 1.0f, 1e-3f);
    check_near_(f16_to_f32_(lut.pixels[(0u * 9u + 2u) * 4u + 0u]), 1.0f, 1e-3f);
    lnv_cube_lut_free(&lut);

    lnv_context_destroy(ctx);
}

static void test_cube_lut_1d_resample_4096_and_large_domain(void)
{
    /* Procedural 5000-entry 1D LUT must resample to 4096 texels. */
    char *buf = NULL;
    size_t cap = 5000u * 40u + 128u;
    size_t off = 0u;
    uint32_t i;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvCubeLut lut = lnv_cube_lut_default();

    buf = (char *)malloc(cap);
    LNV_REQUIRE(buf != NULL);
    off += (size_t)snprintf(buf + off, cap - off, "LUT_1D_SIZE 5000\nDOMAIN_MIN 0.25 0.0 0.0\nDOMAIN_MAX 0.75 1.0 1.0\n");
    for (i = 0u; i < 5000u; ++i) {
        double v = (double)i / 4999.0;
        off += (size_t)snprintf(buf + off, cap - off, "%.6f %.6f %.6f\n", v, v, v);
    }
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    LNV_CHECK_OK(lnv_cube_lut_parse(ctx, NULL, buf, off, &lut));
    LNV_CHECK_EQ_U64(lut.width, 4096u);
    LNV_CHECK_EQ_U64(lut.height, 1u);
    /* For R with domain [0.25, 0.75]: u=0.0->0, u=0.5->0.5, u=1.0->1.0; for G with [0,1]: u=0.25->0.25. */
    check_near_(f16_to_f32_(lut.pixels[0u]), 0.0f, 1e-3f);
    check_near_(f16_to_f32_(lut.pixels[1024u * 4u + 0u]), 0.0f, 2e-3f);
    check_near_(f16_to_f32_(lut.pixels[1024u * 4u + 1u]), 0.25f, 2e-3f);
    check_near_(f16_to_f32_(lut.pixels[2048u * 4u + 0u]), 0.5f, 2e-3f);
    check_near_(f16_to_f32_(lut.pixels[4095u * 4u + 0u]), 1.0f, 1e-3f);
    lnv_cube_lut_free(&lut);
    lnv_context_destroy(ctx);
    free(buf);
}

static void test_cube_lut_errors_locale_and_oom(void)
{
    static const char k_nan[] = "LUT_1D_SIZE 2\n0.0 0.0 0.0\n0.5 NaN 1.0\n";
    static const char k_inf[] = "LUT_1D_SIZE 2\n0.0 Inf 0.0\n1.0 1.0 1.0\n";
    static const char k_ninf[] = "LUT_1D_SIZE 2\n0.0 0.0 -inf\n1.0 1.0 1.0\n";
    static const char k_big_exp[] = "LUT_1D_SIZE 2\n0.0 0.0 1e500\n1.0 1.0 1.0\n";
    static const char k_zero_exp[] = "LUT_1D_SIZE 2\n0.0 0.0 0e9999\n1e20 1.0 1.0\n";
    static const char k_few[] = "LUT_1D_SIZE 3\n0 0 0\n1 1 1\n";
    static const char k_many[] = "LUT_1D_SIZE 2\n0 0 0\n1 1 1\n0.5 0.5 0.5\n";
    static const char k_mixed1[] = "LUT_1D_SIZE 2\nLUT_3D_SIZE 2\n0 0 0\n1 1 1\n";
    static const char k_mixed2[] = "LUT_3D_SIZE 2\nLUT_1D_SIZE 2\n0 0 0\n1 1 1\n";
    static const char k_3d_1[] = "LUT_3D_SIZE 1\n0 0 0\n";
    static const char k_3d_66[] = "LUT_3D_SIZE 66\n";
    static const char k_3d_65_short[] = "LUT_3D_SIZE 65\n0 0 0\n";
    static const char k_bad_dom[] = "LUT_1D_SIZE 2\nDOMAIN_MIN 0.5 0 0\nDOMAIN_MAX 0.5 1 1\n0 0 0\n1 1 1\n";
    static const char k_conflict[] = "LUT_1D_SIZE 2\nDOMAIN_MIN 0 0 0\nLUT_1D_INPUT_RANGE 0 1\n0 0 0\n1 1 1\n";
    static const char k_bad_rng_dim[] = "LUT_3D_SIZE 2\nLUT_1D_INPUT_RANGE 0 1\n0 0 0\n";
    static const char k_comma[] = "LUT_1D_SIZE 2\n0,5 0,5 0,5\n1,0 1,0 1,0\n";
    static const char k_kw_after[] = "LUT_1D_SIZE 2\n0 0 0\nTITLE late\n1 1 1\n";
    static const char k_unknown[] = "FOO 123\n";
    static const char k_nul[] = "LUT_1D_SIZE 2\n0\0 0 0\n1 1 1\n";
    static const char k_valid_dot[] = "LUT_1D_SIZE 2\n0.25 0.5 0.75\n1.0 1.0 1.0\n";
    static const char *const k_locales[] = {"de_DE.UTF-8", "de_DE", "fr_FR.UTF-8", "German", "French_France.1252"};
    char prev_loc[128] = "";
    const char *cur_loc;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvCubeLut lut = lnv_cube_lut_default();
    LnvTrackingAllocator tr;
    int fail_at;
    size_t i;

    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);

    check_parse_fail_(ctx, "", 0u, LNV_ERR_INVALID_DATA, "line 1");
    check_parse_fail_(ctx, "x", (size_t)LNV_CUBE_LUT_MAX_FILE_BYTES + 1u, LNV_ERR_LIMIT_EXCEEDED, "line 0");
    check_parse_fail_(ctx, k_nan, sizeof(k_nan) - 1u, LNV_ERR_INVALID_DATA, "line 3");
    check_parse_fail_(ctx, k_inf, sizeof(k_inf) - 1u, LNV_ERR_INVALID_DATA, "line 2");
    check_parse_fail_(ctx, k_ninf, sizeof(k_ninf) - 1u, LNV_ERR_INVALID_DATA, "line 2");
    check_parse_fail_(ctx, k_big_exp, sizeof(k_big_exp) - 1u, LNV_ERR_INVALID_DATA, "line 2");
    check_parse_fail_(ctx, k_few, sizeof(k_few) - 1u, LNV_ERR_INVALID_DATA, "line 3");
    check_parse_fail_(ctx, k_many, sizeof(k_many) - 1u, LNV_ERR_INVALID_DATA, "line 4");
    check_parse_fail_(ctx, k_mixed1, sizeof(k_mixed1) - 1u, LNV_ERR_UNSUPPORTED, "line 2");
    check_parse_fail_(ctx, k_mixed2, sizeof(k_mixed2) - 1u, LNV_ERR_UNSUPPORTED, "line 2");
    check_parse_fail_(ctx, k_3d_1, sizeof(k_3d_1) - 1u, LNV_ERR_LIMIT_EXCEEDED, "line 1");
    check_parse_fail_(ctx, k_3d_66, sizeof(k_3d_66) - 1u, LNV_ERR_LIMIT_EXCEEDED, "line 1");
    check_parse_fail_(ctx, k_3d_65_short, sizeof(k_3d_65_short) - 1u, LNV_ERR_INVALID_DATA, "line 2");
    check_parse_fail_(ctx, k_bad_dom, sizeof(k_bad_dom) - 1u, LNV_ERR_INVALID_DATA, "line 3");
    check_parse_fail_(ctx, k_conflict, sizeof(k_conflict) - 1u, LNV_ERR_INVALID_DATA, "line 3");
    check_parse_fail_(ctx, k_bad_rng_dim, sizeof(k_bad_rng_dim) - 1u, LNV_ERR_INVALID_DATA, "line 2");
    check_parse_fail_(ctx, k_comma, sizeof(k_comma) - 1u, LNV_ERR_INVALID_DATA, "line 2");
    check_parse_fail_(ctx, k_kw_after, sizeof(k_kw_after) - 1u, LNV_ERR_INVALID_DATA, "line 3");
    check_parse_fail_(ctx, k_unknown, sizeof(k_unknown) - 1u, LNV_ERR_INVALID_DATA, "line 1");
    check_parse_fail_(ctx, k_nul, sizeof(k_nul) - 1u, LNV_ERR_INVALID_DATA, "line 2");

    /* 0e9999 is finite 0; huge finite 1e20 clamps to binary16 max 65504 (not Inf). */
    LNV_CHECK_OK(lnv_cube_lut_parse(ctx, NULL, k_zero_exp, sizeof(k_zero_exp) - 1u, &lut));
    check_near_(f16_to_f32_(lut.pixels[2]), 0.0f, 1e-6f);
    LNV_CHECK_EQ_U64(lut.pixels[4], 0x7BFFu);
    lnv_cube_lut_free(&lut);

    /* Locale independence: decimal point parsing must work even under comma-decimal locales. */
    cur_loc = setlocale(LC_NUMERIC, NULL);
    if (cur_loc != NULL) (void)snprintf(prev_loc, sizeof(prev_loc), "%s", cur_loc);
    for (i = 0u; i < sizeof(k_locales) / sizeof(k_locales[0]); ++i) {
        if (setlocale(LC_NUMERIC, k_locales[i]) != NULL) {
            LNV_CHECK_OK(lnv_cube_lut_parse(ctx, NULL, k_valid_dot, sizeof(k_valid_dot) - 1u, &lut));
            check_near_(f16_to_f32_(lut.pixels[0]), 0.25f, 1e-3f);
            check_near_(f16_to_f32_(lut.pixels[1]), 0.50f, 1e-3f);
            check_near_(f16_to_f32_(lut.pixels[2]), 0.75f, 1e-3f);
            lnv_cube_lut_free(&lut);
            break;
        }
    }
    if (prev_loc[0] != '\0') (void)setlocale(LC_NUMERIC, prev_loc);

    /* Custom allocator accounting + OOM injection at every allocation point. */
    {
        LnvAllocStats st;
        LNV_REQUIRE(lnv_tracking_allocator_init(&tr, NULL) == LNV_OK);
        for (fail_at = 0; fail_at < 3; ++fail_at) {
            LnvResult r;
            lnv_tracking_allocator_fail_after(&tr, fail_at);
            r = lnv_cube_lut_parse(ctx, &tr.iface, k_valid_dot, sizeof(k_valid_dot) - 1u, &lut);
            if (fail_at < 2) {
                LNV_CHECK_EQ_INT(r, LNV_ERR_OUT_OF_MEMORY);
                LNV_CHECK(lut.pixels == NULL);
            } else {
                LNV_CHECK_OK(r);
                lnv_cube_lut_free(&lut);
            }
        }
        lnv_tracking_allocator_stats(&tr, &st);
        LNV_CHECK_EQ_U64(st.live_count, 0u);
        LNV_CHECK_EQ_U64(st.live_bytes, 0u);
        lnv_tracking_allocator_destroy(&tr);
    }

    lnv_context_destroy(ctx);
}

LNV_TEST_SUITE(cube_lut) = {
    {"render2d.cube_lut.1d_bom_crlf", test_cube_lut_1d_and_bom_crlf},
    {"render2d.cube_lut.3d_order_and_domain", test_cube_lut_3d_order_and_domain},
    {"render2d.cube_lut.1d_resample_4096", test_cube_lut_1d_resample_4096_and_large_domain},
    {"render2d.cube_lut.errors_locale_oom", test_cube_lut_errors_locale_and_oom},
};
LNV_TEST_SUITE_COUNT(cube_lut);
