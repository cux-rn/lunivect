/*
 * A test host for widgets: a Lunivect UI without a window. It sends input, runs frames, and looks at the result.
 * SPDX-License-Identifier: MIT
 *
 * Copy host.h and host.c into your project; they use only the public API and need Lunivect::UI. host_test.c shows how a test
 * looks. Everything is on one thread, and the time goes on only in host_frame, so a test gives the same result each time.
 *
 * What cannot go wrong in a correct test ends the program: with exit code 2, and a message with what Lunivect says about it.
 */
#ifndef HOST_H
#define HOST_H

#include "lunivect/ui.h"

#include <stdio.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct Host Host;

/* All sizes and positions are DIP. A picture is `width * scale` pixels wide. All built-in widgets of LNV_WIDGETS_* are registered.
 * Drawn by the software device where there is one (not on macOS and iOS), so no graphics card is needed. */
Host *host_open(uint32_t width, uint32_t height, float scale, LnvBuiltinTheme theme);
/* The same with the graphics card, for measuring how long something takes; where there is none it ends the program. The pictures
 * are not the same as those of the software device, and not the same on every machine. */
Host *host_open_gpu(uint32_t width, uint32_t height, float scale, LnvBuiltinTheme theme);
/* No widget is registered: finds out whether a page registers all that it uses, as it has to in a window. */
Host *host_open_bare(uint32_t width, uint32_t height, float scale, LnvBuiltinTheme theme);
/* Ends the program if objects of Lunivect or memory of its allocator have leaked: what a widget takes with lnv_alloc and
 * lnv_context_allocator is counted, too. */
void host_close(Host *h);
LnvUi *host_ui(Host *h);
void host_check(Host *h, LnvResult r, const char *what);    /* ends the program unless `r` is LNV_OK; `h` may be NULL */
void host_set_theme(Host *h, LnvBuiltinTheme theme);

/* ---- time and frames ---- */
void host_frame(Host *h, uint32_t ms);                      /* `ms` later: one frame, update and draw */
uint32_t host_settle(Host *h);                              /* frames of 16 ms until none is wanted; ends the program after 10 s */
bool host_wants_frame(const Host *h);                       /* the UI asks for another frame now: something moves */
int64_t host_next_timer_ms(const Host *h);                  /* when it wants one by itself, as a blinking caret does; -1: never */
int64_t host_now(const Host *h);                            /* nanoseconds, as in LnvUiEvent.timestamp_ns */
double host_last_frame_ms(const Host *h);                   /* what update and draw of the last frame took on the CPU */

/* ---- input. It waits for the next host_frame, which handles it in this order. In `mods` LNV_MOD_PRIMARY stands for Ctrl, or
 * Command on Apple systems ---- */
void host_mouse_move(Host *h, float x, float y);
void host_mouse_down(Host *h, float x, float y, uint32_t clicks, LnvKeyMods mods);  /* left button; `clicks` 2 = double click */
void host_mouse_up(Host *h, float x, float y);
void host_click(Host *h, float x, float y, LnvKeyMods mods);                        /* move, down, up */
void host_right_click(Host *h, float x, float y, LnvKeyMods mods);                  /* the same with the right button */
void host_mouse_move_with(Host *h, float x, float y, LnvKeyMods mods);              /* while Shift or something else is held */
/* Any button, LNV_BUTTON_MIDDLE for example, down or up; several can be down at the same time. `clicks` counts when it goes down. */
void host_button(Host *h, LnvPointerButton button, bool down, float x, float y, uint32_t clicks, LnvKeyMods mods);
void host_wheel(Host *h, float x, float y, float notches, LnvKeyMods mods);         /* negative: down */
void host_set_wheel_unit(Host *h, float dip);               /* how far one notch goes: the user can set that; 48 at first */
void host_touchpad(Host *h, float x, float y, float dx, float dy);                  /* two fingers move the content by dx, dy */
/* Two fingers apart (`scale` above 1) or together on a touchpad, around where the pointer is: one LNV_GESTURE_BEGIN, whose
 * `scale` does not count, some LNV_GESTURE_UPDATE, each with how much since the last one, and LNV_GESTURE_END or _CANCEL. That
 * is how it comes on macOS and Linux; Windows sends host_wheel with LNV_MOD_CTRL instead. */
void host_pinch(Host *h, LnvGesturePhase phase, float x, float y, float scale);
void host_touch_down(Host *h, uint32_t finger, float x, float y);                   /* fingers have numbers from 0 */
void host_touch_move(Host *h, uint32_t finger, float x, float y);
void host_touch_up(Host *h, uint32_t finger, float x, float y);
void host_touch_cancel(Host *h, uint32_t finger, float x, float y);                 /* the system takes it away */
void host_key(Host *h, LnvKey key, LnvKeyMods mods);        /* down and up. Letters are (LnvKey)'c'; the character is host_type */
/* The same with the place of the key on the keyboard, a USB HID usage: 30 is the key of the 1, and in France it gives '&'. For
 * widgets that look at LnvKeyEventData.scancode, which host_key leaves 0. */
void host_key_at(Host *h, LnvKey key, uint32_t scancode, LnvKeyMods mods);
/* A key that is held, such as Space while the mouse drags. Down again without up: the keyboard repeats it. */
void host_key_down(Host *h, LnvKey key, LnvKeyMods mods);
void host_key_up(Host *h, LnvKey key, LnvKeyMods mods);
void host_type(Host *h, const char *utf8);                  /* text as the keyboard or an input method gives it */
/* The user goes to another window (false), and comes back. What the pointer holds is cancelled; the node keeps the focus. */
void host_window_focus(Host *h, bool has_focus);

/* ---- what the UI wants from its window ---- */
const char *host_clipboard(const Host *h);                  /* "" if there is nothing. Not the clipboard of the system */
void host_set_clipboard(Host *h, const char *utf8);
LnvSystemCursor host_cursor(const Host *h);
bool host_text_input(const Host *h, LnvRect *out_caret);    /* is an input method allowed to write, and where is the caret */

/* ---- pictures ---- */
typedef struct HostPicture {
    uint32_t width, height;                                 /* pixels */
    uint8_t *pixels;                                        /* RGBA, 4 * width bytes in a row */
} HostPicture;

HostPicture host_picture(Host *h);                          /* the last frame */
void host_picture_free(HostPicture *p);
LnvColor8 host_picture_at(const HostPicture *p, uint32_t x, uint32_t y);            /* pixels, not DIP */
/* How many pixels differ by more than `tolerance` in one of the four components; `out_box` (may be NULL) is around them.
 * UINT32_MAX: the pictures have different sizes. Fonts and the system make a difference, so compare with a picture that the same
 * program has taken, not with a file from another machine. Between two backends 2 is a good tolerance, else 0. */
uint32_t host_picture_diff(const HostPicture *a, const HostPicture *b, uint32_t tolerance, LnvRect *out_box);
void host_picture_save(Host *h, const HostPicture *p, const char *path);            /* a PNG file; replaces an old one */

/* ---- screen readers ---- */
/* What a screen reader finds in `node`, one line for each thing. "<- focus": where it reads now (lnv_ui_semantic_focused). */
void host_print_semantics(Host *h, LnvNode node, FILE *out);

#ifdef __cplusplus
}
#endif
#endif
