/*
 * Lunivect Layout Syntax tests entry point (T3-LAY-01, RFC-0015).
 * Supports `--dump-positive <dir>` to export all >= 320 valid .lnvl positive corpus documents
 * for external Lua 5.4/5.5 load() compatibility checking in CI (zero Lua runtime dependency).
 * SPDX-License-Identifier: MIT
 */
#include "lnv_test.h"

#include <stdio.h>
#include <string.h>

LNV_DECLARE_SUITE(layout_syntax)
extern int lnvl_test_dump_positive_corpus(const char *out_dir);

static const LnvTestSuiteRef g_suites[] = {
    LNV_SUITE_REF(layout_syntax),
};

int main(int argc, char **argv)
{
    if (argc == 3 && strcmp(argv[1], "--dump-positive") == 0) {
        return lnvl_test_dump_positive_corpus(argv[2]);
    }
    return lnv_test_run(g_suites, sizeof(g_suites) / sizeof(g_suites[0]), argc, argv);
}
