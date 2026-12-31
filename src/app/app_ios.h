/*
 * What lnv_ios_main gives the iOS backend (T7-IOS-01): see app_ios.c and src/platform/ios_internal.h.
 * SPDX-License-Identifier: MIT
 */
#ifndef LUNIVECT_SRC_APP_IOS_H
#define LUNIVECT_SRC_APP_IOS_H

#include "lunivect/platform_ios.h"
#include "../platform/ios_internal.h"

LNV_EXTERN_C_BEGIN

typedef struct LnvAppIos_ {
    LnvIosInitFn init_fn;
    LnvIosShutdownFn shutdown_fn;
    void *user;
    LnvApp *app;
} LnvAppIos_;

/* The functions of LnvIosLoop_; `user` is an LnvAppIos_. */
bool lnv_app_ios_start_(void *user);
bool lnv_app_ios_turn_(void *user, int64_t *out_next_ns, float *out_limit);
void lnv_app_ios_stop_(void *user);

LNV_EXTERN_C_END

#endif /* LUNIVECT_SRC_APP_IOS_H */
