/*
 * lnv_ios_main (T7-IOS-01, RFC-0025 §3.1.2): the application behind the three functions that the iOS backend calls. Plain C: what they do
 * does not need UIKit, so the tests call them on a desktop.
 * SPDX-License-Identifier: MIT
 */
#include "lunivect/platform_ios.h"
#include "app_internal.h"
#include "app_ios.h"

bool lnv_app_ios_start_(void *user)
{
    LnvAppIos_ *m = (LnvAppIos_ *)user;
    const LnvResult r = m->init_fn(m->user, &m->app);
    if (r == LNV_OK && m->app != NULL) return true;
    LNV_LOG_ERRORF(NULL, "app", "lnv_ios_main: the init function has failed (%s): there is no application to run",
                   r != LNV_OK ? lnv_result_name(r) : "LNV_OK, but no application");
    return false;
}

bool lnv_app_ios_turn_(void *user, int64_t *out_next_ns, float *out_limit)
{
    LnvAppIos_ *m = (LnvAppIos_ *)user;
    bool quit = false;
    const LnvResult r = lnv_app_poll(m->app, &quit);
    *out_next_ns = INT64_MAX;
    *out_limit = 0.0f;
    if (r != LNV_OK) {
        LNV_LOG_ERRORF(NULL, "app", "lnv_ios_main: the application cannot go on (%s)", lnv_result_name(r));
        return false;
    }
    if (quit || !lnv_app_has_windows_(m->app)) return false;
    *out_next_ns = lnv_app_next_look_(m->app, lnv_time_now_ns());
    *out_limit = lnv_app_frame_limit_(m->app);
    return true;
}

void lnv_app_ios_stop_(void *user)
{
    LnvAppIos_ *m = (LnvAppIos_ *)user;
    if (m->shutdown_fn != NULL) m->shutdown_fn(m->user, m->app);
    else lnv_app_destroy(m->app);
    m->app = NULL;
}

LnvResult lnv_ios_main(int argc, char **argv, LnvIosInitFn init_fn, LnvIosShutdownFn shutdown_fn, void *user)
{
#if defined(LNV_PLATFORM_IOS)
    static LnvAppIos_ m;               /* there is one UIApplication, and it outlives this call */
    static LnvIosLoop_ loop;
    LNV_VERIFY_ARG(init_fn != NULL);
    if (loop.start != NULL) return LNV_ERR_BUSY;
    m.init_fn = init_fn;
    m.shutdown_fn = shutdown_fn;
    m.user = user;
    loop.user = &m;
    loop.start = lnv_app_ios_start_;
    loop.turn = lnv_app_ios_turn_;
    loop.stop = lnv_app_ios_stop_;
    return lnv_ios_run_(argc, argv, &loop);
#else
    LNV_UNUSED(argc);
    LNV_UNUSED(argv);
    LNV_UNUSED(shutdown_fn);
    LNV_UNUSED(user);
    LNV_VERIFY_ARG(init_fn != NULL);
    return LNV_ERR_UNSUPPORTED;
#endif
}
