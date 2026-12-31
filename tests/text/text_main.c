/*
 * Lunivect Text tests entry point (T2-TEXT-01, RFC-0008).
 * SPDX-License-Identifier: MIT
 */
#include "lnv_test.h"

LNV_DECLARE_SUITE(text_core)
LNV_DECLARE_SUITE(text_font_list)
LNV_DECLARE_SUITE(text_pieces)
LNV_DECLARE_SUITE(text_system_glyphs)

static const LnvTestSuiteRef g_suites[] = {
    LNV_SUITE_REF(text_core),
    LNV_SUITE_REF(text_font_list),
    LNV_SUITE_REF(text_pieces),
    LNV_SUITE_REF(text_system_glyphs),
};

int main(int argc, char **argv)
{
    return lnv_test_run(g_suites, sizeof(g_suites) / sizeof(g_suites[0]), argc, argv);
}
