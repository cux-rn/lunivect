/*
 * What the backends of Android and iOS have in common (T7-IOS-01, RFC-0025 §3.2, §4): the one window of a phone or tablet, whose size,
 * surface, focus and life are the system's. A backend says what the system told it, in the system's words; this makes the events of
 * platform.h from it. Plain C, without anything of either system, so the tests run it on a desktop.
 * One thread: the platform's.
 * SPDX-License-Identifier: MIT
 */
#ifndef LUNIVECT_PLATFORM_MOBILE_WINDOW_H
#define LUNIVECT_PLATFORM_MOBILE_WINDOW_H

#include "platform_internal.h"

LNV_EXTERN_C_BEGIN

typedef struct LnvMobileShell_ {
    LnvPlatformWindow *window;         /* the application's; NULL before it is created and after it is destroyed */
    const char *os;                    /* "Android" or "iOS", for the log */
    int32_t pixel_w, pixel_h;
    float scale;                       /* pixels per DIP; 0: not known yet, counts as 1 */
    bool focused;                      /* as the system says */
    bool told_focused;                 /* as the window has been told */
    bool backgrounded;
    bool insets_sent;                  /* since the window was created */
    LnvSystemTheme theme;              /* as the system says */
    LnvSystemTheme told_theme;         /* as the application knows it */
    bool theme_known;
    /* Events there was no memory for, that the application must not miss: the system waits until it has them. */
    bool owes_surface_destroyed, owes_will_background, owes_did_background;
    bool told_surface, told_background;   /* the log has it already */
    uint32_t owed_surface_window;
    int64_t owed_surface_ns, owed_background_ns;
} LnvMobileShell_;

/* The size in pixels and the scale, without an event. A value that is no size or no scale keeps the one before. */
void lnv_mobile_set_metrics_(LnvMobileShell_ *s, int32_t pixel_w, int32_t pixel_h, float scale);
/* LNV_OK, or what lnv_platform_window_create returns: there is one window, and it covers the screen. */
LnvResult lnv_mobile_can_open_(const LnvPlatform *p, const LnvMobileShell_ *s, const LnvPlatformWindowDesc *desc);
/* The application has created its window, or destroys it. A window made while the application has the focus is told so. */
void lnv_mobile_attach_(LnvPlatform *p, LnvMobileShell_ *s, LnvPlatformWindow *window, int64_t ns);
void lnv_mobile_detach_(LnvMobileShell_ *s);

/* There is a surface: SURFACE_CREATED, WINDOW_RESIZED. `surface` NULL: the window keeps the one it has. The insets come after it, from
 * the caller. */
void lnv_mobile_surface_created_(LnvPlatform *p, LnvMobileShell_ *s, const LnvNativeSurface *surface, int64_t ns);
/* WINDOW_RESIZED with what lnv_mobile_set_metrics_ was told, whether it changed or not. */
void lnv_mobile_resized_(LnvPlatform *p, LnvMobileShell_ *s, int64_t ns);
/* The same for a system that says something may have changed: WINDOW_SCALE_CHANGED, WINDOW_RESIZED, or neither. */
void lnv_mobile_configured_(LnvPlatform *p, LnvMobileShell_ *s, int32_t pixel_w, int32_t pixel_h, float scale, int64_t ns);
void lnv_mobile_exposed_(LnvPlatform *p, LnvMobileShell_ *s, int64_t ns);
/* The surface goes away. False: there is no window, so nobody has to be waited for. */
bool lnv_mobile_surface_destroyed_(LnvPlatform *p, LnvMobileShell_ *s, int64_t ns);

/* WINDOW_FOCUS_GAINED or _LOST; nothing if it is so already. Losing the focus is not the background: the window may still be seen. */
void lnv_mobile_focus_(LnvPlatform *p, LnvMobileShell_ *s, bool focused, int64_t ns);
/* WILL_ENTER_BACKGROUND, DID_ENTER_BACKGROUND. */
void lnv_mobile_background_(LnvPlatform *p, LnvMobileShell_ *s, int64_t ns);
/* WILL_ENTER_FOREGROUND, and DID_ENTER_FOREGROUND when it is there; nothing for an application that has not been away. */
void lnv_mobile_foreground_soon_(LnvPlatform *p, LnvMobileShell_ *s, int64_t ns);
void lnv_mobile_foreground_(LnvPlatform *p, LnvMobileShell_ *s, int64_t ns);
/* The colors of the system are light or dark: THEME_CHANGED if the application does not know that yet, except for the first time, when
 * it asks itself. In the background nothing; on the way back what has become of it. */
void lnv_mobile_theme_(LnvPlatform *p, LnvMobileShell_ *s, LnvSystemTheme theme, int64_t ns);
void lnv_mobile_low_memory_(LnvPlatform *p, LnvMemoryPressureLevel level, int64_t ns);
void lnv_mobile_terminating_(LnvPlatform *p, int64_t ns);

/* Queue what there was no memory for. Called before anything newer is queued, and again while lnv_mobile_owes_. */
void lnv_mobile_retry_(LnvPlatform *p, LnvMobileShell_ *s);
bool lnv_mobile_owes_(const LnvMobileShell_ *s);

/* Left, top, right, bottom, each in the units of the system. */
typedef struct LnvMobileEdges_ {
    float bars[4];                     /* status and navigation bar; on iOS all of the safe area */
    float cutout[4];
    float keyboard[4];
    float gestures[4];                 /* where a swipe is the system's */
    bool keyboard_visible;
} LnvMobileEdges_;
/* In DIP: the safe area is the larger one of bars and cutout. `units_per_dip`: pixels per DIP on Android, 1 on iOS. */
LnvWindowInsets lnv_mobile_insets_of_(const LnvMobileEdges_ *e, float units_per_dip);
/* Keep them, and INSETS_CHANGED if they are others; with `first` also when they are not, once per window. */
void lnv_mobile_insets_(LnvPlatform *p, LnvMobileShell_ *s, const LnvWindowInsets *insets, bool first, int64_t ns);

/* The one display. What can be used of it is what the safe area of the window leaves (RFC-0025 §9); without a window all of it. */
void lnv_mobile_display_(const LnvMobileShell_ *s, const char *name, float refresh_rate, LnvDisplayInfo *out);
void lnv_mobile_display_ex_(const LnvMobileShell_ *s, float refresh_rate, LnvDisplayInfoEx *out);

/* ---- Fingers ---------------------------------------------------------------------------------- */
typedef struct LnvMobilePointer_ {
    LnvEventType type;                 /* LNV_EVENT_POINTER_DOWN, _MOVE, _UP, _CANCEL */
    LnvPointerType pointer_type;
    uint64_t id;                       /* as in the event: 0 is the mouse */
    LnvPointerButton button;           /* 0: the left one */
    uint32_t clicks;                   /* 0: one */
    bool in_air;                       /* MOVE: no button is down, a mouse or a pen above the glass */
    float x, y;                        /* DIP */
    float pressure;                    /* taken into 0 to 1; not a number: 1 */
    LnvKeyMods mods;
    int64_t ns;
} LnvMobilePointer_;
void lnv_mobile_pointer_(LnvPlatform *p, LnvMobileShell_ *s, const LnvMobilePointer_ *at);

/* A number for each finger, for a system that has only an object: the lowest free one from 1, kept while it is down. */
#define LNV_MOBILE_TOUCHES_ 16u
typedef struct LnvMobileTouches_ {
    const void *key[LNV_MOBILE_TOUCHES_];
} LnvMobileTouches_;
/* 0: no room, or no key. A key that is down already has its number again. */
uint64_t lnv_mobile_touch_down_(LnvMobileTouches_ *t, const void *key);
uint64_t lnv_mobile_touch_id_(const LnvMobileTouches_ *t, const void *key);   /* 0: not down */
void lnv_mobile_touch_up_(LnvMobileTouches_ *t, const void *key);

/* Where the fingers have been between two frames: a system hands over all of one finger and then all of the next. They are queued in
 * the order they happened in, so that time never runs backwards for whoever measures a pinch. */
#define LNV_MOBILE_MOVES_ 64u
typedef struct LnvMobileMoves_ {
    uint32_t count;
    LnvMobilePointer_ at[LNV_MOBILE_MOVES_];
} LnvMobileMoves_;
void lnv_mobile_move_(LnvPlatform *p, LnvMobileShell_ *s, LnvMobileMoves_ *m, const LnvMobilePointer_ *at);   /* full: sends them */
void lnv_mobile_moves_send_(LnvPlatform *p, LnvMobileShell_ *s, LnvMobileMoves_ *m);

/* ---- When to look ------------------------------------------------------------------------------ */
/* The callback of the display runs while something is to be drawn, and stops when nothing is: it wakes the processor for every frame,
 * and a display that nobody draws on can go slower. It goes on for a moment, as starting it again costs a frame. */
#define LNV_MOBILE_LINGER_NS_ (100 * LNV_NS_PER_MS)
#define LNV_MOBILE_SOON_NS_ (20 * LNV_NS_PER_MS)       /* not worth stopping for */
typedef struct LnvMobileLink_ {
    int64_t idle_since_ns;             /* 0: it is not idle */
    int64_t period_ns;                 /* between two calls; 0: not known. A slow display is not stopped between two frames. */
} LnvMobileLink_;
typedef struct LnvMobilePlan_ {
    bool run;                          /* the callback of the display */
    int64_t wake_ns;                   /* when it is stopped: start it then; INT64_MAX: when somebody wakes the platform */
} LnvMobilePlan_;
/* After each look of the application, which wants the next one at `next_ns`: 0 for the next frame, INT64_MAX for none. */
LnvMobilePlan_ lnv_mobile_plan_(LnvMobileLink_ *l, int64_t now_ns, int64_t next_ns);

/* ---- How fast the display is -------------------------------------------------------------------- */
/* Where the application draws when it likes and the display has several speeds (Android): the system picks a slow one for whoever does not
 * say what it needs. It is asked for the fastest while something moves, and for nothing once that has ended (RFC-0025 section 8.4). */
#define LNV_MOBILE_PACE_REST_NS_ LNV_NS_PER_SEC          /* a display that changes its speed between two swipes is seen to do it */
typedef struct LnvMobilePace_ {
    float now_hz;                      /* what the display does; 0: not known */
    float best_hz;                     /* the fastest that it can do with as many pixels; 0: not known */
    float asked_hz;                    /* what the system has been asked for; 0: nothing */
    int64_t frame_ns;                  /* when the last frame was drawn; 0: none, or long ago */
} LnvMobilePace_;
/* The system says how fast it is: DISPLAYS_CHANGED, except for the first time, when the application asks itself. Something that is no
 * speed changes nothing. */
void lnv_mobile_refresh_(LnvPlatform *p, LnvMobilePace_ *pace, float hz, int64_t ns);
/* A frame was drawn. `limit`: as many in a second as the application wants, 0: as many as there are. True: ask for asked_hz now. */
bool lnv_mobile_pace_frame_(LnvMobilePace_ *pace, float limit, int64_t now_ns);
/* The application waits. True: ask for asked_hz now, which is nothing. `*look_ns`: when to come back; INT64_MAX: there is no need to. */
bool lnv_mobile_pace_rest_(LnvMobilePace_ *pace, int64_t now_ns, int64_t *look_ns);

LNV_EXTERN_C_END

#endif /* LUNIVECT_PLATFORM_MOBILE_WINDOW_H */
