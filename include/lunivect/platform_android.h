/*
 * Lunivect Platform - Android GameActivity entry and activity binding (RFC-0025 §3.1.1, §10.1).
 * SPDX-License-Identifier: MIT
 *
 * Intentionally avoids including <jni.h> or <game-activity/GameActivity.h> so public C/C++
 * consumers remain insulated from Android NDK / AGDK headers.
 * @stability experimental
 */
#ifndef LUNIVECT_PLATFORM_ANDROID_H
#define LUNIVECT_PLATFORM_ANDROID_H

#include "lunivect/platform.h"

LNV_EXTERN_C_BEGIN

/**
 * Application entry point implemented by standalone Android apps; invoked on the dedicated
 * native Lunivect thread (which becomes the owner thread for LnvContext / LnvPlatform / LnvApp).
 *
 * Activity recreation rule: if Android destroys and recreates the Activity within the same OS
 * process, `GameActivity_onCreate` spawns a fresh Lunivect thread and invokes `lnv_android_main`
 * again. Applications MUST clean up all resources before returning on `LNV_EVENT_TERMINATING`
 * and MUST NOT rely on dirty static/global state across calls.
 *
 * @thread native-lunivect-thread
 * @ownership Borrows `game_activity` and `saved_state` (NULL if none) for the Activity lifetime.
 * @stability experimental
 */
void lnv_android_main(void *game_activity, const void *saved_state, size_t saved_state_size);

/**
 * Bind `game_activity` (a `GameActivity *`) to the calling native thread so
 * `lnv_platform_create(..., LNV_PLATFORM_BACKEND_ANDROID, ...)` attaches to its lifecycle bridge.
 *
 * Standalone apps using the default `Lunivect::AndroidEntry` (`LNV_ANDROID_DEFAULT_ENTRY=ON`)
 * do not need to call this directly; custom hosts supplying their own `GameActivity_onCreate`
 * call it on their native owner thread before `lnv_platform_create`.
 * Passing NULL clears the current thread's binding.
 *
 * @thread native-lunivect-thread
 * @ownership Borrows `game_activity` (caller guarantees lifetime exceeds `LnvPlatform`).
 * @return LNV_OK, or LNV_ERR_UNSUPPORTED on non-Android platforms.
 * @stability experimental
 */
LNV_API LnvResult lnv_platform_android_attach_activity(void *game_activity);

/**
 * Copy the Android application's private internal data directory (`internalDataPath`, UTF-8)
 * for settings and caches (distinct from user documents opened via SAF).
 *
 * If `buf` is NULL or `cap` is too small for the NUL-terminated path, writes the required byte
 * count (including NUL) to `*out_len` (when non-NULL) and returns `LNV_ERR_LIMIT_EXCEEDED`.
 *
 * @thread platform-thread
 * @ownership Borrows `platform`; writes into caller-owned `buf`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD, LNV_ERR_PRECONDITION,
 *         LNV_ERR_LIMIT_EXCEEDED, or LNV_ERR_UNSUPPORTED on non-Android platforms.
 * @stability experimental
 */
LNV_API LnvResult lnv_platform_android_app_data_dir(LnvPlatform *platform, char *buf, size_t cap,
                                                    size_t *out_len);

LNV_EXTERN_C_END

#endif /* LUNIVECT_PLATFORM_ANDROID_H */
