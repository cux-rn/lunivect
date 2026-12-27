/*
 * Lunivect - a program with nothing but the runner of the tests, for test_runner_options.py.
 * SPDX-License-Identifier: MIT
 */
#include "lnv_test.h"

static void nothing(void) {}

static const LnvTestCase cases[] = {{"a.one", nothing}, {"a.two", nothing}, {"b.one", nothing}};
static const size_t count = sizeof(cases) / sizeof(cases[0]);
static const LnvTestSuiteRef suites[] = {{cases, &count}};

int main(int argc, char **argv) { return lnv_test_run(suites, 1u, argc, argv); }
