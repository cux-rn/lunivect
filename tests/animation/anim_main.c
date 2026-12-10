/*
 * Lunivect Animation tests entry point (T2-ANIM-01, RFC-0010).
 * SPDX-License-Identifier: MIT
 */
#include "lnv_test.h"

LNV_DECLARE_SUITE(anim_core)
LNV_DECLARE_SUITE(anim_timeline)

static const LnvTestSuiteRef g_suites[] = {
    LNV_SUITE_REF(anim_core),
    LNV_SUITE_REF(anim_timeline),
};

int main(int argc, char **argv)
{
    return lnv_test_run(g_suites, sizeof(g_suites) / sizeof(g_suites[0]), argc, argv);
}
