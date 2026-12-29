/*
 * Test runner entry for Lunivect Layout v1 sema/bytecode/binary tests (T3-LAY-02).
 * SPDX-License-Identifier: MIT
 */
#include "lnv_test.h"

LNV_DECLARE_SUITE(layout_sema)
LNV_DECLARE_SUITE(layout_machine_sema)
#if defined(LNV_TEST_WIDGETS_JSON)
LNV_DECLARE_SUITE(layout_widgets_json)
#endif

static const LnvTestSuiteRef g_suites[] = {
    LNV_SUITE_REF(layout_sema),
    LNV_SUITE_REF(layout_machine_sema),
#if defined(LNV_TEST_WIDGETS_JSON)
    LNV_SUITE_REF(layout_widgets_json),
#endif
};

int main(int argc, char **argv)
{
    return lnv_test_run(g_suites, sizeof(g_suites) / sizeof(g_suites[0]), argc, argv);
}
