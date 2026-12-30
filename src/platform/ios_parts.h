/*
 * What the files of the iOS backend have of each other (T7-IOS-01): backend_ios.m has the application, the window and the frames,
 * ios_keyboard.m everything that is typed, ios_pointer.m what a trackpad and a mouse do besides touching. Objective-C, on the main thread.
 * SPDX-License-Identifier: MIT
 */
#ifndef LUNIVECT_PLATFORM_IOS_PARTS_H
#define LUNIVECT_PLATFORM_IOS_PARTS_H

#include "mobile_input.h"
#include "mobile_window.h"

#import <UIKit/UIKit.h>

/* ---- backend_ios.m ---------------------------------------------------------------------------- */

/* NULL: there is no platform, or no window. */
LnvPlatformWindow *lnv_ios_window_(LnvPlatform **out_platform);
/* Something is queued: the application looks with the next frame. */
void lnv_ios_kick_(void);
/* The application looks now; nothing if that is what is going on. */
void lnv_ios_turn_(void);
/* The keyboard has gone up or down. */
void lnv_ios_insets_changed_(void);
/* The time of the last touch, on the clock of lnv_time_now_ns; 0: none. */
int64_t lnv_ios_last_touch_(void);
LnvKeyMods lnv_ios_mods_(UIKeyModifierFlags flags);

/* ---- ios_keyboard.m --------------------------------------------------------------------------- */

/* `idle` gets the keys while no text is edited. */
void lnv_ios_text_attach_(UIView *view, UIResponder *idle);
LnvResult lnv_ios_window_set_text_input_ex(LnvPlatform *p, LnvPlatformWindow *w, const LnvTextInputConfig *cfg);
LnvResult lnv_ios_window_set_text_input(LnvPlatform *p, LnvPlatformWindow *w, bool enabled, LnvRect caret);
/* Before each look of the application: keys that are held, a caret on its way. When to look again for them; INT64_MAX: never. */
int64_t lnv_ios_text_before_(int64_t now);
/* After it: the keyboard comes or goes. Not in between, as the application closes it for one field and opens it for the next. */
void lnv_ios_text_after_(void);
/* The window has lost the focus, or is gone. */
void lnv_ios_text_let_go_(void);
/* The presses UIKit is to have, too. */
NSSet<UIPress *> *lnv_ios_presses_(NSSet<UIPress *> *presses, bool down);
/* How much of the view the keyboard covers now, from below; it goes up and down with the keyboard. */
float lnv_ios_keyboard_cover_(void);
/* The view has another size, or stands somewhere else. */
void lnv_ios_keyboard_measure_(void);

/* ---- ios_pointer.m ---------------------------------------------------------------------------- */

void lnv_ios_pointer_attach_(UIView *view);
/* As for the text: a scroll that runs on. */
int64_t lnv_ios_pointer_before_(int64_t now);
void lnv_ios_pointer_let_go_(void);

#endif /* LUNIVECT_PLATFORM_IOS_PARTS_H */
