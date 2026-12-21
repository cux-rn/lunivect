/*
 * Lunivect Ext - unit tests for T5-EXT-01 umbrella registration skeleton (RFC-0023 §12.1).
 * SPDX-License-Identifier: MIT
 */
#include "lnv_test.h"
#include "lunivect/ext/ext.h"

typedef struct ExtWorkerArgs_ {
    LnvUi *ui;
    LnvResult res;
} ExtWorkerArgs_;

static void ext_worker_fn_(void *arg)
{
    ExtWorkerArgs_ *a = (ExtWorkerArgs_ *)arg;
    a->res = lnv_ext_register_all(a->ui);
}

static void test_ext_register_all(void)
{
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    ExtWorkerArgs_ wa;
    LnvThread *th = NULL;

    LNV_CHECK_EQ_INT(lnv_ext_register_all(NULL), LNV_ERR_INVALID_ARGUMENT);

    cd.flags |= LNV_CONTEXT_CHECK_THREAD;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);

    /* Idempotent registration on owner thread. */
    LNV_CHECK_EQ_INT(lnv_ext_register_all(ui), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_ext_register_all(ui), LNV_OK);

    /* Wrong thread must fail with LNV_ERR_WRONG_THREAD. */
    wa.ui = ui;
    wa.res = LNV_OK;
    LNV_REQUIRE(lnv_thread_create(NULL, ext_worker_fn_, &wa, "ext_worker", &th) == LNV_OK);
    lnv_thread_join(th);
    LNV_CHECK_EQ_INT(wa.res, LNV_ERR_WRONG_THREAD);

    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

LNV_DECLARE_SUITE(code_buf)

LNV_TEST_SUITE(ext_skeleton) = {
    {"ext.skeleton.register_all", test_ext_register_all},
};
LNV_TEST_SUITE_COUNT(ext_skeleton);

static const LnvTestSuiteRef g_suites[] = {
    LNV_SUITE_REF(ext_skeleton),
    LNV_SUITE_REF(code_buf),
};

int main(int argc, char **argv)
{
    return lnv_test_run(g_suites, sizeof(g_suites) / sizeof(g_suites[0]), argc, argv);
}
