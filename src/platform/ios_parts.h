/*
 * What the files of the iOS backend have of each other (T7-IOS-01): backend_ios.m has the application, the window and the frames,
 * ios_keyboard.m everything that is typed, ios_pointer.m what a trackpad and a mouse do besides touching. Objective-C, on the main thread.
 * SPDX-License-Identifier: MIT
 */
#ifndef LUNIVECT_PLATFORM_IOS_PARTS_H
#define LUNIVECT_PLATFORM_IOS_PARTS_H

#include "mobile_input.h"
#include "mobile_system.h"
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

/* A text is edited now, another one, or none any more: whoever stands for the field for a screen reader is another object. */
void lnv_ios_editing_changed_(void);

/* The one that shows the window's view; nil before there is a window. */
UIViewController *lnv_ios_controller_(void);

/* ---- ios_system.m ----------------------------------------------------------------------------- */

/* While there is a platform. */
void lnv_ios_system_begin_(LnvPlatform *p);
void lnv_ios_system_end_(void);
/* The user may have changed settings: events for what is different. */
void lnv_ios_settings_(void);
/* What the controller answers UIKit. */
UIInterfaceOrientationMask lnv_ios_orientations_(void);
bool lnv_ios_fullscreen_(void);
UIStatusBarStyle lnv_ios_bar_style_(void);
bool lnv_ios_can_haptics_(void);
LnvResult lnv_ios_window_set_preferred_orientation(LnvPlatform *p, LnvPlatformWindow *w, LnvScreenOrientation orientation);
LnvResult lnv_ios_window_set_fullscreen(LnvPlatform *p, LnvPlatformWindow *w, bool fullscreen);
LnvResult lnv_ios_window_set_background(LnvPlatform *p, LnvPlatformWindow *w, LnvColor8 color);
LnvResult lnv_ios_window_trigger_haptic(LnvPlatform *p, LnvPlatformWindow *w, LnvHapticKind kind);
LnvResult lnv_ios_set_keep_awake(LnvPlatform *p, LnvKeepAwake kind);
LnvResult lnv_ios_open_url(LnvPlatform *p, const char *url);
LnvResult lnv_ios_system_prefs(LnvPlatform *p, LnvSystemPrefs *out);
LnvResult lnv_ios_preferred_locales(LnvPlatform *p, LnvStrBuf *out_nul_separated, uint32_t *out_count);

/* ---- ios_audio.m ------------------------------------------------------------------------------ */

LnvResult lnv_ios_set_audio_session(LnvPlatform *p, LnvAudioSessionCategory kind);
/* PLAYBACK, unless the application has said something else. */
void lnv_ios_audio_playback_(LnvPlatform *p);
void lnv_ios_audio_begin_(void);
void lnv_ios_audio_end_(void);

/* ---- ios_clipboard.m -------------------------------------------------------------------------- */

LnvResult lnv_ios_clipboard_set_text(LnvPlatform *p, const char *utf8);
LnvResult lnv_ios_clipboard_get_text(LnvPlatform *p, LnvStrBuf *out);
LnvResult lnv_ios_clipboard_set_data(LnvPlatform *p, const LnvClipboardItem *items, uint32_t count);
LnvResult lnv_ios_clipboard_get_data(LnvPlatform *p, const char *mime_type, uint8_t **out_data, size_t *out_size);
bool lnv_ios_clipboard_has_format(LnvPlatform *p, const char *mime_type);
LnvResult lnv_ios_clipboard_list_formats(LnvPlatform *p, LnvStrBuf *out_nul_separated, uint32_t *out_count);
LnvResult lnv_ios_clipboard_clear(LnvPlatform *p);
/* Somebody may have copied something: the event, if it is so. */
void lnv_ios_clipboard_look_(bool first);

/* ---- ios_files.m ------------------------------------------------------------------------------ */

LnvResult lnv_ios_show_file_dialog(LnvPlatform *p, const LnvFileDialogDesc *desc);
LnvResult lnv_ios_file_open(LnvPlatform *p, const char *uri, uint32_t flags, LnvFilePart_ *out);
LnvResult lnv_ios_file_name(LnvPlatform *p, const char *uri, LnvStrBuf *out);
LnvResult lnv_ios_file_token(LnvPlatform *p, const char *uri, uint32_t flags, LnvStrBuf *out);
/* All that the descriptor holds becomes the text of the user's file, or that stays as it was. `steps` is for tests: what is in it instead
 * of our own `replace` and `write`; NULL. */
LnvResult lnv_ios_files_save_(NSURL *url, int from, const LnvMobileSave_ *steps);
/* Another program has opened these with this one: LNV_EVENT_OPEN_FILES. `p` NULL: there is no platform yet, and lnv_ios_files_begin_ says it. */
void lnv_ios_files_opened_(LnvPlatform *p, NSArray<NSURL *> *urls, int64_t ns);
void lnv_ios_files_begin_(LnvPlatform *p);
/* The platform ends: a browser that is still open goes, and with the second what the user has chosen. */
void lnv_ios_files_close_(void);
void lnv_ios_files_end_(void);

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
