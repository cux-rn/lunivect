/*
 * Lunivect Platform - default Android GameActivity entry point (RFC-0025 §3.1.1).
 * SPDX-License-Identifier: MIT
 *
 * Kept in its own static library (`Lunivect::AndroidEntry`) so `liblunivect.so` exports strictly
 * LNV_API symbols while standalone Android apps export `GameActivity_onCreate`.
 */
#include "platform_internal.h"
#include "lunivect/platform_android.h"

#if defined(LNV_PLATFORM_HAS_ANDROID)

#include <game-activity/GameActivity.h>

LNV_EXTERN_C_BEGIN
__attribute__((visibility("default")))
void GameActivity_onCreate(GameActivity *activity, void *savedState, size_t savedStateSize)
{
    lnv_android_entry_on_create_(activity, savedState, savedStateSize, lnv_android_main);
}
LNV_EXTERN_C_END

#endif /* LNV_PLATFORM_HAS_ANDROID */
