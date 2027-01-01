/*
 * Lunivect - Core unit tests entry point.
 * Usage: lnv_unit_tests [--list] [prefix ...]   (runs tests whose name starts with any prefix)
 * SPDX-License-Identifier: MIT
 */
#include "lnv_test.h"

LNV_DECLARE_SUITE(base)
LNV_DECLARE_SUITE(alloc)
LNV_DECLARE_SUITE(memory)
LNV_DECLARE_SUITE(containers)
LNV_DECLARE_SUITE(text)
LNV_DECLARE_SUITE(math)
LNV_DECLARE_SUITE(thread)
LNV_DECLARE_SUITE(order)
LNV_DECLARE_SUITE(time)
LNV_DECLARE_SUITE(date)
LNV_DECLARE_SUITE(fs)
LNV_DECLARE_SUITE(pak)
LNV_DECLARE_SUITE(context)
LNV_DECLARE_SUITE(job)
LNV_DECLARE_SUITE(logring)
LNV_DECLARE_SUITE(diag)
LNV_DECLARE_SUITE(undo)
LNV_DECLARE_SUITE(settings)
LNV_DECLARE_SUITE(fx01)
LNV_DECLARE_SUITE(path_ops)
LNV_DECLARE_SUITE(json)
LNV_DECLARE_SUITE(file_path)
LNV_DECLARE_SUITE(files)
LNV_DECLARE_SUITE(files_ops)
LNV_DECLARE_SUITE(files_copy)
LNV_DECLARE_SUITE(files_tree)
LNV_DECLARE_SUITE(transfer)
LNV_DECLARE_SUITE(url)
LNV_DECLARE_SUITE(mime)

static const LnvTestSuiteRef g_suites[] = {
    LNV_SUITE_REF(base),    LNV_SUITE_REF(alloc), LNV_SUITE_REF(memory), LNV_SUITE_REF(containers),
    LNV_SUITE_REF(text),    LNV_SUITE_REF(math),  LNV_SUITE_REF(thread), LNV_SUITE_REF(order), LNV_SUITE_REF(time), LNV_SUITE_REF(date),
    LNV_SUITE_REF(fs),      LNV_SUITE_REF(pak),   LNV_SUITE_REF(context), LNV_SUITE_REF(job),
    LNV_SUITE_REF(logring), LNV_SUITE_REF(diag), LNV_SUITE_REF(undo), LNV_SUITE_REF(settings), LNV_SUITE_REF(fx01), LNV_SUITE_REF(path_ops),
    LNV_SUITE_REF(json),
    LNV_SUITE_REF(file_path), LNV_SUITE_REF(files), LNV_SUITE_REF(files_ops), LNV_SUITE_REF(files_copy), LNV_SUITE_REF(files_tree),
    LNV_SUITE_REF(transfer),
    LNV_SUITE_REF(url),
    LNV_SUITE_REF(mime),
};

int main(int argc, char **argv)
{
    return lnv_test_run(g_suites, sizeof(g_suites) / sizeof(g_suites[0]), argc, argv);
}
