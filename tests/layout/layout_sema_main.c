/*
 * Test runner entry for Lunivect Layout v1 sema/bytecode/binary tests (T3-LAY-02).
 * SPDX-License-Identifier: MIT
 */
#include "lnv_test.h"

LNV_DECLARE_SUITE(layout_sema)

static const LnvTestSuiteRef g_suites[] = {
    LNV_SUITE_REF(layout_sema),
};

int main(int argc, char **argv)
{
    return lnv_test_run(g_suites, sizeof(g_suites) / sizeof(g_suites[0]), argc, argv);
}
