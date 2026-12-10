/*
 * Test runner entry for Lunivect Layout v1 LSP core tests (T4-LSP-01, ADR-0017).
 * SPDX-License-Identifier: MIT
 */
#include "lnv_test.h"

LNV_DECLARE_SUITE(layout_lsp)

static const LnvTestSuiteRef g_suites[] = {
    LNV_SUITE_REF(layout_lsp),
};

int main(int argc, char **argv)
{
    return lnv_test_run(g_suites, sizeof(g_suites) / sizeof(g_suites[0]), argc, argv);
}
