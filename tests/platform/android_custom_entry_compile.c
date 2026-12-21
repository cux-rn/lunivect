/*
 * Compile-and-link check for Android custom GameActivity_onCreate hosts
 * (LNV_ANDROID_DEFAULT_ENTRY=OFF; RFC-0025 §3.1.1, §10.1).
 * SPDX-License-Identifier: MIT
 */
#include "lunivect/platform_android.h"

#if defined(__ANDROID__)
#include <game-activity/GameActivity.h>

LNV_EXTERN_C_BEGIN
__attribute__((visibility("default")))
void GameActivity_onCreate(GameActivity *activity, void *savedState, size_t savedStateSize)
{
    (void)savedState;
    (void)savedStateSize;
    (void)lnv_platform_android_attach_activity_ex(activity, lnv_android_entry_default_agdk_ops());
}
LNV_EXTERN_C_END
#endif
