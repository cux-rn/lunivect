/*
 * Lunivect Platform - default Android GameActivity entry point (RFC-0025 §3.1.1).
 * SPDX-License-Identifier: MIT
 *
 * Kept in its own static library (`Lunivect::AndroidEntry`) so `liblunivect.so` exports strictly
 * LNV_API symbols while standalone Android apps export `GameActivity_onCreate`, and so
 * `liblunivect_platform.a` does not pull `GameActivity.cpp` (which requires `GameActivity_onCreate`)
 * into non-GameActivity executables.
 */
#include "lunivect/platform_android.h"

#if defined(__ANDROID__)

#include <game-activity/GameActivity.h>
#include <string.h>

static int32_t lnv_agdk_get_density_dpi_(void *activity)
{
    return (int32_t)GameActivity_getDensityDpi((GameActivity *)activity);
}

static void lnv_agdk_get_window_insets_(void *activity, int32_t insets_type, int32_t out_ltrb[4])
{
    ARect r;
    memset(&r, 0, sizeof(r));
    GameActivity_getWindowInsets((GameActivity *)activity, (GameCommonInsetsType)insets_type, &r);
    out_ltrb[0] = r.left;
    out_ltrb[1] = r.top;
    out_ltrb[2] = r.right;
    out_ltrb[3] = r.bottom;
}

static bool lnv_agdk_is_soft_keyboard_visible_(void *activity)
{
    return GameActivity_isSoftwareKeyboardVisible((GameActivity *)activity);
}

static void lnv_agdk_show_soft_input_(void *activity, uint32_t flags)
{
    GameActivity_showSoftInput((GameActivity *)activity, flags);
}

static void lnv_agdk_hide_soft_input_(void *activity, uint32_t flags)
{
    GameActivity_hideSoftInput((GameActivity *)activity, flags);
}

static void lnv_agdk_set_ime_editor_info_(void *activity, uint32_t input_type,
                                          uint32_t action_id, uint32_t ime_options)
{
    GameActivity_setImeEditorInfo((GameActivity *)activity,
                                  (enum GameTextInputType)input_type,
                                  (enum GameTextInputActionType)action_id,
                                  (enum GameTextInputImeOptions)ime_options);
    GameActivity_restartInput((GameActivity *)activity);
}

/* On Java's main thread. Not GameActivity_setTextInputState, which only leaves a note for that thread: nobody could tell what the keyboard
 * says before it from what it says afterwards. */
static void lnv_agdk_set_text_input_state_(void *activity, const char *mutf8, int32_t mutf8_len,
                                           int32_t sel_start, int32_t sel_end,
                                           int32_t comp_start, int32_t comp_end)
{
    GameActivity *const a = (GameActivity *)activity;
    GameTextInput *const input = GameActivity_getTextInput(a);
    GameTextInputState gs;
    if (input == NULL) return;
    memset(&gs, 0, sizeof(gs));
    gs.text_UTF8 = mutf8;
    gs.text_length = mutf8_len;
    gs.selection.start = sel_start;
    gs.selection.end = sel_end;
    gs.composingRegion.start = comp_start;
    gs.composingRegion.end = comp_end;
    GameTextInput_setState(input, &gs);
    if ((*a->env)->ExceptionCheck(a->env)) {
        (*a->env)->ExceptionDescribe(a->env);
        (*a->env)->ExceptionClear(a->env);
    }
}

static const LnvAndroidAgdkOps k_lnv_and_agdk_ops_ = {
    (uint32_t)sizeof(LnvAndroidAgdkOps),
    lnv_agdk_get_density_dpi_,
    lnv_agdk_get_window_insets_,
    lnv_agdk_is_soft_keyboard_visible_,
    lnv_agdk_show_soft_input_,
    lnv_agdk_hide_soft_input_,
    lnv_agdk_set_ime_editor_info_,
    lnv_agdk_set_text_input_state_
};

const LnvAndroidAgdkOps *lnv_android_entry_default_agdk_ops(void)
{
    GameActivityPointerAxes_enableAxis(AMOTION_EVENT_AXIS_PRESSURE);      /* only x and y are, else */
    return &k_lnv_and_agdk_ops_;
}

#if !defined(LNV_ANDROID_DEFAULT_ENTRY) || LNV_ANDROID_DEFAULT_ENTRY
LNV_EXTERN_C_BEGIN
__attribute__((visibility("default")))
void GameActivity_onCreate(GameActivity *activity, void *savedState, size_t savedStateSize)
{
    (void)lnv_platform_android_entry_start(activity, savedState, savedStateSize,
                                           lnv_android_entry_default_agdk_ops(), lnv_android_main);
}
LNV_EXTERN_C_END
#endif

#endif /* __ANDROID__ */
