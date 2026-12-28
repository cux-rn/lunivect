/*
 * Lunivect Image tests - dominant colour extraction and accent contrast (RFC-0049 §5, §8).
 * SPDX-License-Identifier: MIT
 */
#include "lnv_test.h"
#include "lunivect/core.h"
#include "lunivect/image.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

static double mc_srgb_lin_(uint8_t c)
{
    double u = (double)c / 255.0;
    return u <= 0.04045 ? (u / 12.92) : pow((u + 0.055) / 1.055, 2.4);
}

static double mc_contrast_(LnvColor8 a, LnvColor8 b)
{
    double ya = 0.2126 * mc_srgb_lin_(a.r) + 0.7152 * mc_srgb_lin_(a.g) + 0.0722 * mc_srgb_lin_(a.b);
    double yb = 0.2126 * mc_srgb_lin_(b.r) + 0.7152 * mc_srgb_lin_(b.g) + 0.0722 * mc_srgb_lin_(b.b);
    double hi = ya > yb ? ya : yb;
    double lo = ya < yb ? ya : yb;
    return (hi + 0.05) / (lo + 0.05);
}

static int mc_abs_i_(int v) { return v < 0 ? -v : v; }

static void test_solid_transparent_and_args(void)
{
    uint8_t img[16 * 16 * 4];
    LnvImageColor cols[16];
    uint32_t cnt = 99u;
    size_t i;

    memset(img, 0, sizeof(img));

    /* Invalid arguments. */
    LNV_CHECK_EQ_INT(lnv_image_main_colors(img, 16u, 16u, 64u, cols, 0u, &cnt), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_image_main_colors(img, 16u, 16u, 64u, cols, 17u, &cnt), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_image_main_colors(img, 16u, 16u, 60u, cols, 4u, &cnt), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_image_main_colors(NULL, 16u, 16u, 64u, cols, 4u, &cnt), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_image_main_colors(img, 16u, 16u, 64u, NULL, 4u, &cnt), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_image_main_colors(img, 16u, 16u, 64u, cols, 4u, NULL), LNV_ERR_INVALID_ARGUMENT);

    /* Empty dimensions -> count = 0. */
    LNV_CHECK_OK(lnv_image_main_colors(img, 0u, 16u, 0u, cols, 4u, &cnt));
    LNV_CHECK_EQ_U64(cnt, 0u);

    /* All pixels with alpha < 128 are ignored -> count = 0. */
    for (i = 0u; i < 16u * 16u; ++i) {
        img[i * 4u + 0u] = 220u;
        img[i * 4u + 1u] = 40u;
        img[i * 4u + 2u] = 40u;
        img[i * 4u + 3u] = 127u;
    }
    LNV_CHECK_OK(lnv_image_main_colors(img, 16u, 16u, 64u, cols, 5u, &cnt));
    LNV_CHECK_EQ_U64(cnt, 0u);

    /* Solid red -> exactly 1 colour with exact RGB and share 1.0. */
    for (i = 0u; i < 16u * 16u; ++i) img[i * 4u + 3u] = 255u;
    LNV_CHECK_OK(lnv_image_main_colors(img, 16u, 16u, 64u, cols, 5u, &cnt));
    LNV_CHECK_EQ_U64(cnt, 1u);
    LNV_CHECK(cols[0].color.r == 220u && cols[0].color.g == 40u && cols[0].color.b == 40u && cols[0].color.a == 255u);
    LNV_CHECK(fabsf(cols[0].share - 1.0f) < 1e-4f);

    /* Half transparent (alpha = 50), half opaque blue (alpha = 200): only opaque half counts. */
    for (i = 0u; i < 16u * 16u; ++i) {
        if (i < 128u) {
            img[i * 4u + 0u] = 255u; img[i * 4u + 1u] = 0u; img[i * 4u + 2u] = 0u; img[i * 4u + 3u] = 50u;
        } else {
            img[i * 4u + 0u] = 25u; img[i * 4u + 1u] = 90u; img[i * 4u + 2u] = 210u; img[i * 4u + 3u] = 200u;
        }
    }
    LNV_CHECK_OK(lnv_image_main_colors(img, 16u, 16u, 64u, cols, 5u, &cnt));
    LNV_CHECK_EQ_U64(cnt, 1u);
    LNV_CHECK(cols[0].color.r == 25u && cols[0].color.g == 90u && cols[0].color.b == 210u && cols[0].color.a == 255u);
    LNV_CHECK(fabsf(cols[0].share - 1.0f) < 1e-4f);
}

static void test_synthetic_palette_merge_and_determinism(void)
{
    uint8_t img[100 * 100 * 4];
    LnvImageColor cols[16], cols2[16];
    uint32_t cnt = 0u, cnt2 = 0u;
    uint32_t y, x;

    /* 60% crimson (210,30,50), 30% teal (20,170,160), 10% gold (235,195,30). */
    for (y = 0u; y < 100u; ++y) {
        uint8_t r = y < 60u ? 210u : (y < 90u ? 20u : 235u);
        uint8_t g = y < 60u ? 30u  : (y < 90u ? 170u : 195u);
        uint8_t b = y < 60u ? 50u  : (y < 90u ? 160u : 30u);
        for (x = 0u; x < 100u; ++x) {
            size_t o = ((size_t)y * 100u + x) * 4u;
            img[o] = r; img[o + 1u] = g; img[o + 2u] = b; img[o + 3u] = 255u;
        }
    }
    LNV_REQUIRE(lnv_image_main_colors(img, 100u, 100u, 400u, cols, 6u, &cnt) == LNV_OK);
    LNV_CHECK_EQ_U64(cnt, 3u);
    LNV_CHECK(mc_abs_i_((int)cols[0].color.r - 210) <= 1 && mc_abs_i_((int)cols[0].color.g - 30) <= 1 && mc_abs_i_((int)cols[0].color.b - 50) <= 1);
    LNV_CHECK(fabsf(cols[0].share - 0.60f) < 0.02f);
    LNV_CHECK(mc_abs_i_((int)cols[1].color.r - 20) <= 1 && mc_abs_i_((int)cols[1].color.g - 170) <= 1 && mc_abs_i_((int)cols[1].color.b - 160) <= 1);
    LNV_CHECK(fabsf(cols[1].share - 0.30f) < 0.02f);
    LNV_CHECK(mc_abs_i_((int)cols[2].color.r - 235) <= 1 && mc_abs_i_((int)cols[2].color.g - 195) <= 1 && mc_abs_i_((int)cols[2].color.b - 30) <= 1);
    LNV_CHECK(fabsf(cols[2].share - 0.10f) < 0.02f);

    /* Two very close blues (< 0.08 apart in Oklab) must merge into 1 cluster. */
    for (y = 0u; y < 100u; ++y) {
        uint8_t r = y < 50u ? 30u : 32u;
        uint8_t g = y < 50u ? 80u : 83u;
        uint8_t b = y < 50u ? 200u : 204u;
        for (x = 0u; x < 100u; ++x) {
            size_t o = ((size_t)y * 100u + x) * 4u;
            img[o] = r; img[o + 1u] = g; img[o + 2u] = b; img[o + 3u] = 255u;
        }
    }
    LNV_REQUIRE(lnv_image_main_colors(img, 100u, 100u, 400u, cols, 6u, &cnt) == LNV_OK);
    LNV_CHECK_EQ_U64(cnt, 1u);

    /* Large 512x512 multi-colour image exercises subsampling and deterministic repeatability. */
    {
        uint8_t *big = (uint8_t *)malloc(512u * 512u * 4u);
        LNV_REQUIRE(big != NULL);
        for (y = 0u; y < 512u; ++y) {
            for (x = 0u; x < 512u; ++x) {
                size_t o = ((size_t)y * 512u + x) * 4u;
                if (x < 256u && y < 256u) { big[o] = 25u; big[o + 1u] = 40u; big[o + 2u] = 75u; }
                else if (x >= 256u && y < 256u) { big[o] = 230u; big[o + 1u] = 85u; big[o + 2u] = 45u; }
                else if (x < 256u) { big[o] = 40u; big[o + 1u] = 175u; big[o + 2u] = 110u; }
                else { big[o] = 240u; big[o + 1u] = 220u; big[o + 2u] = 70u; }
                big[o + 3u] = 255u;
            }
        }
        LNV_REQUIRE(lnv_image_main_colors(big, 512u, 512u, 512u * 4u, cols, 5u, &cnt) == LNV_OK);
        LNV_REQUIRE(lnv_image_main_colors(big, 512u, 512u, 512u * 4u, cols2, 5u, &cnt2) == LNV_OK);
        LNV_CHECK_EQ_U64(cnt, 4u);
        LNV_CHECK_EQ_U64(cnt, cnt2);
        LNV_CHECK(memcmp(cols, cols2, (size_t)cnt * sizeof(LnvImageColor)) == 0);
        free(big);
    }
}

/* A picture with many colours and one with only greys: the numbers are those of every machine. */
static void test_same_on_every_machine(void)
{
    static const LnvColor8 many[6] = {{74u, 138u, 60u, 255u}, {175u, 73u, 69u, 255u}, {61u, 88u, 29u, 255u},
                                       {167u, 137u, 148u, 255u}, {123u, 51u, 31u, 255u}, {48u, 37u, 5u, 255u}};
    static uint8_t img[200 * 150 * 4];
    LnvImageColor cols[16];
    uint32_t x, y, i, cnt = 0u, seed = 1u;
    LnvColor8 accent;

    for (y = 0u; y < 150u; ++y) {
        for (x = 0u; x < 200u; ++x) {
            uint8_t *p = img + (y * 200u + x) * 4u;
            seed = seed * 1103515245u + 12345u;
            p[0] = (uint8_t)(x + (seed >> 28));
            p[1] = (uint8_t)(y + ((seed >> 24) & 31u));
            p[2] = (uint8_t)((x * y) >> 7);
            p[3] = 255u;
        }
    }
    LNV_REQUIRE(lnv_image_main_colors(img, 200u, 150u, 800u, cols, 6u, &cnt) == LNV_OK);
    LNV_CHECK_EQ_U64(cnt, 6u);
    for (i = 0u; i < cnt && i < 6u; ++i) {
        if (memcmp(&cols[i].color, &many[i], sizeof(LnvColor8)) == 0) continue;
        lnv_test_failf(__FILE__, __LINE__, "colour %u is {%uu, %uu, %uu, 255u}, share %f", (unsigned)i, cols[i].color.r, cols[i].color.g,
                       cols[i].color.b, (double)cols[i].share);
    }
    LNV_CHECK(lnv_image_accent_color(cols, cnt, lnv_color8(255u, 255u, 255u, 255u), &accent));
    LNV_CHECK_EQ_U64((uint32_t)accent.r << 16 | (uint32_t)accent.g << 8 | accent.b, 0x4A8A3Cu);
    LNV_CHECK(lnv_image_accent_color(cols, cnt, lnv_color8(200u, 200u, 200u, 255u), &accent));
    LNV_CHECK_EQ_U64((uint32_t)accent.r << 16 | (uint32_t)accent.g << 8 | accent.b, 0x3E7D2Fu);

    /* All greys lie in the middle of a cell of a and b; between two, the last bit of a number would decide which. */
    for (y = 0u; y < 150u; ++y) {
        for (x = 0u; x < 200u; ++x) {
            uint8_t *p = img + (y * 200u + x) * 4u;
            p[0] = p[1] = p[2] = (uint8_t)(x + y / 3u);
        }
    }
    LNV_REQUIRE(lnv_image_main_colors(img, 200u, 150u, 800u, cols, 16u, &cnt) == LNV_OK);
    LNV_CHECK(cnt >= 6u && cnt <= 9u);
    for (i = 0u; i < cnt; ++i) LNV_CHECK(cols[i].color.r == cols[i].color.g && cols[i].color.g == cols[i].color.b);
    LNV_CHECK(!lnv_image_accent_color(cols, cnt, lnv_color8(0u, 0u, 0u, 255u), &accent));
}

static void test_accent_contrast_and_grey(void)
{
    LnvImageColor greys[3] = {
        {{20u, 20u, 20u, 255u}, 0.5f},
        {{128u, 128u, 128u, 255u}, 0.3f},
        {{240u, 240u, 240u, 255u}, 0.2f},
    };
    LnvImageColor cover[3] = {
        {{30u, 32u, 35u, 255u}, 0.70f},    /* dominant dark neutral */
        {{250u, 225u, 60u, 255u}, 0.20f},  /* bright yellow: low contrast on white, needs darkening */
        {{35u, 55u, 160u, 255u}, 0.10f},   /* dark blue */
    };
    LnvImageColor dark_blue[1] = {
        {{20u, 35u, 110u, 255u}, 1.0f},    /* dark blue: low contrast on dark bg, needs lightening */
    };
    LnvColor8 bg_light = lnv_color8(255u, 255u, 255u, 255u);
    LnvColor8 bg_dark = lnv_color8(18u, 20u, 24u, 255u);
    LnvColor8 bg_mid = lnv_color8(118u, 118u, 118u, 255u);
    LnvColor8 acc;

    /* Greyscale image -> false. */
    LNV_CHECK(!lnv_image_accent_color(greys, 3u, bg_light, &acc));
    LNV_CHECK(!lnv_image_accent_color(greys, 3u, bg_dark, &acc));
    LNV_CHECK(!lnv_image_accent_color(NULL, 0u, bg_light, &acc));
    LNV_CHECK(!lnv_image_accent_color(cover, 3u, bg_light, NULL));

    /* Cover with bright yellow + dominant grey: picks yellow and achieves >= 3:1 on light, dark, and mid bg. */
    LNV_CHECK(lnv_image_accent_color(cover, 3u, bg_light, &acc));
    LNV_CHECK(acc.a == 255u);
    LNV_CHECK(mc_contrast_(acc, bg_light) >= 3.0);
    LNV_CHECK(acc.r > acc.b && acc.g > acc.b); /* keeps yellow hue */

    LNV_CHECK(lnv_image_accent_color(cover, 3u, bg_dark, &acc));
    LNV_CHECK(acc.a == 255u);
    LNV_CHECK(mc_contrast_(acc, bg_dark) >= 3.0);

    LNV_CHECK(lnv_image_accent_color(cover, 3u, bg_mid, &acc));
    LNV_CHECK(acc.a == 255u);
    LNV_CHECK(mc_contrast_(acc, bg_mid) >= 3.0);

    /* Dark blue on dark background -> lightened while keeping blue hue and >= 3:1 contrast. */
    LNV_CHECK(lnv_image_accent_color(dark_blue, 1u, bg_dark, &acc));
    LNV_CHECK(mc_contrast_(acc, bg_dark) >= 3.0);
    LNV_CHECK(acc.b > acc.r && acc.b > acc.g);

    /* Dark blue on light background -> already >= 3:1, stays dark blue. */
    LNV_CHECK(lnv_image_accent_color(dark_blue, 1u, bg_light, &acc));
    LNV_CHECK(mc_contrast_(acc, bg_light) >= 3.0);
    LNV_CHECK(acc.r == 20u && acc.g == 35u && acc.b == 110u);
}

LNV_TEST_SUITE(image_colors) = {
    {"image_colors.solid_transparent_and_args", test_solid_transparent_and_args},
    {"image_colors.synthetic_palette_merge_and_determinism", test_synthetic_palette_merge_and_determinism},
    {"image_colors.same_on_every_machine", test_same_on_every_machine},
    {"image_colors.accent_contrast_and_grey", test_accent_contrast_and_grey},
};
LNV_TEST_SUITE_COUNT(image_colors);
