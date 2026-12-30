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
 * Equivalent to `lnv_platform_android_attach_activity_ex(game_activity, NULL)`: no AGDK callback
 * table is supplied, so soft keyboard, window insets, and IME mirror sync are unavailable and
 * those calls return `LNV_ERR_UNSUPPORTED` (unless the bridge already received a table via
 * `lnv_platform_android_entry_start`). Custom hosts supplying their own `GameActivity_onCreate`
 * should prefer `lnv_platform_android_attach_activity_ex` with
 * `lnv_android_entry_default_agdk_ops()`. Passing NULL clears the current thread's binding.
 *
 * @thread native-lunivect-thread
 * @ownership Borrows `game_activity` (caller guarantees lifetime exceeds `LnvPlatform`).
 * @return LNV_OK, or LNV_ERR_UNSUPPORTED on non-Android platforms.
 * @stability experimental
 */
LNV_API LnvResult lnv_platform_android_attach_activity(void *game_activity);

/**
 * AGDK callback table supplied by `Lunivect::AndroidEntry` (`lunivect_android_entry`) so
 * `liblunivect.so` can invoke `GameActivity_*` helpers linked into the application's native
 * library without pulling `GameActivity.cpp` into `liblunivect.so`.
 *
 * `size` must be at least `sizeof(LnvAndroidAgdkOps)` (v1) and every v1 callback must be non-NULL;
 * future trailing fields are gated by `size`. Applications using the default
 * `lunivect_android_entry` module do not populate this directly.
 * @stability experimental
 */
typedef struct LnvAndroidAgdkOps {
    uint32_t size; /* = sizeof(LnvAndroidAgdkOps) */
    int32_t (*get_density_dpi)(void *activity);
    void (*get_window_insets)(void *activity, int32_t insets_type, int32_t out_ltrb[4]);
    bool (*is_soft_keyboard_visible)(void *activity);
    void (*show_soft_input)(void *activity, uint32_t flags);
    void (*hide_soft_input)(void *activity, uint32_t flags);
    void (*set_ime_editor_info)(void *activity, uint32_t input_type,
                                uint32_t action_id, uint32_t ime_options);
    /** Called on Java's main thread; the keyboard has the text when it returns. */
    void (*set_text_input_state)(void *activity, const char *mutf8, int32_t mutf8_len,
                                 int32_t sel_start, int32_t sel_end,
                                 int32_t comp_start, int32_t comp_end);
} LnvAndroidAgdkOps;

/**
 * Bind `game_activity` (a `GameActivity *`) and an optional validated AGDK callback table `ops`
 * to the calling native thread before `lnv_platform_create(..., LNV_PLATFORM_BACKEND_ANDROID, ...)`.
 *
 * Passing `ops == NULL` is equivalent to `lnv_platform_android_attach_activity(game_activity)`
 * (soft keyboard, insets, and IME mirror calls return `LNV_ERR_UNSUPPORTED` if the bridge has no
 * table). When `ops != NULL`, `ops->size` must be at least the v1 struct size and every required
 * callback must be non-NULL or `LNV_ERR_INVALID_ARGUMENT` is returned. Passing
 * `game_activity == NULL` clears the current thread's binding.
 *
 * @thread native-lunivect-thread
 * @ownership Borrows `game_activity`; copies `ops` internally when non-NULL.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, or LNV_ERR_UNSUPPORTED on non-Android platforms.
 * @stability experimental
 */
LNV_API LnvResult lnv_platform_android_attach_activity_ex(void *game_activity,
                                                          const LnvAndroidAgdkOps *ops);

/**
 * Return the built-in AGDK callback table provided by the static library
 * `lunivect_android_entry` (`Lunivect::AndroidEntry`).
 *
 * NOTE: This symbol is NOT exported from `liblunivect.so` (intentionally without `LNV_API`); it
 * is linked from `lunivect_android_entry` (available even when `LNV_ANDROID_DEFAULT_ENTRY=OFF`,
 * which only suppresses `GameActivity_onCreate`).
 *
 * @thread any-thread
 * @ownership Returns a pointer to static read-only storage with process lifetime.
 * @return Pointer to the default `LnvAndroidAgdkOps` table (never NULL on Android).
 * @stability experimental
 */
const LnvAndroidAgdkOps *lnv_android_entry_default_agdk_ops(void);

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

/**
 * Default Android entry bridge invoked by `GameActivity_onCreate` in `lunivect_android_entry`.
 * Validates and copies the required `ops` table, installs lifecycle/input callbacks on
 * `game_activity`, copies `saved_state`, and spawns the native Lunivect thread running `main_fn`.
 * @thread android-ui-thread (inside `GameActivity_onCreate`)
 * @ownership Borrows `game_activity` and `ops` (table copied internally); copies `saved_state`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_OUT_OF_MEMORY, LNV_ERR_IO,
 *         or LNV_ERR_UNSUPPORTED on non-Android platforms.
 * @stability experimental
 */
LNV_API LnvResult lnv_platform_android_entry_start(void *game_activity,
                                                   const void *saved_state,
                                                   size_t saved_state_size,
                                                   const LnvAndroidAgdkOps *ops,
                                                   void (*main_fn)(void *game_activity,
                                                                   const void *saved_state,
                                                                   size_t saved_state_size));

LNV_EXTERN_C_END

#endif /* LUNIVECT_PLATFORM_ANDROID_H */
