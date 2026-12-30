/*
 * Lunivect - Image tests entry point (T1-IMG-01).
 * Usage: lnv_image_tests [--list] [prefix ...]
 * SPDX-License-Identifier: MIT
 */
#include "lnv_test.h"

LNV_DECLARE_SUITE(image)
LNV_DECLARE_SUITE(image_codecs)
LNV_DECLARE_SUITE(image_anim)
LNV_DECLARE_SUITE(image_colors)
LNV_DECLARE_SUITE(image_color)
LNV_DECLARE_SUITE(image_provider)

static const LnvTestSuiteRef g_suites[] = {
    LNV_SUITE_REF(image),
    LNV_SUITE_REF(image_codecs),
    LNV_SUITE_REF(image_anim),
    LNV_SUITE_REF(image_colors),
    LNV_SUITE_REF(image_color),
    LNV_SUITE_REF(image_provider),
};

int main(int argc, char **argv)
{
    return lnv_test_run(g_suites, sizeof(g_suites) / sizeof(g_suites[0]), argc, argv);
}
