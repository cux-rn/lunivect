/*
 * Lunivect Inspect test suite runner (T5-DEV-01, RFC-0026 §8.0).
 * SPDX-License-Identifier: MIT
 */
#include "lnv_test.h"

LNV_DECLARE_SUITE(inspect)

int main(int argc, char **argv)
{
    const LnvTestSuiteRef suites[] = {LNV_SUITE_REF(inspect)};
    return lnv_test_run(suites, sizeof(suites) / sizeof(suites[0]), argc, argv);
}
