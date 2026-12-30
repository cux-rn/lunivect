/*
 * Layout v1 runtime test runner (T3-LAY-03, RFC-0015 §6).
 * SPDX-License-Identifier: MIT
 */
#include "lnv_test.h"

LNV_DECLARE_SUITE(layout_runtime)
LNV_DECLARE_SUITE(layout_param_binding)
LNV_DECLARE_SUITE(layout_text)
LNV_DECLARE_SUITE(layout_machine)
LNV_DECLARE_SUITE(layout_widgets)

int main(int argc, char **argv)
{
    const LnvTestSuiteRef suites[] = {
        LNV_SUITE_REF(layout_runtime),
        LNV_SUITE_REF(layout_param_binding),
        LNV_SUITE_REF(layout_text),
        LNV_SUITE_REF(layout_machine),
        LNV_SUITE_REF(layout_widgets),
    };
    return lnv_test_run(suites, sizeof(suites) / sizeof(suites[0]), argc, argv);
}
