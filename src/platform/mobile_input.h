/*
 * What comes from the keyboards, trackpads and mice of a phone or tablet, as far as it needs neither system (T7-IOS-01, RFC-0025 §5, §8.5):
 * which keys the application gets and which the input method, keys that repeat, a scroll that runs on, how much of the window the soft
 * keyboard covers, moving the caret with the space bar, and how often the display has to call. Plain C, so the tests run it on a desktop.
 * One thread: the platform's. The coordinates are DIP of the window where nothing else is said.
 * SPDX-License-Identifier: MIT
 */
#ifndef LUNIVECT_PLATFORM_MOBILE_INPUT_H
#define LUNIVECT_PLATFORM_MOBILE_INPUT_H

#include "mobile_text.h"

LNV_EXTERN_C_BEGIN

/* ---- Keys ------------------------------------------------------------------------------------- */

/* The key code of a USB HID usage. `plain`: the character the layout gives it without modifiers, in UTF-8; NULL or empty: it has none.
 * The letter keys of a layout without Latin letters have their Latin ones, or no shortcut with a letter could be typed. */
LnvKey lnv_mobile_key_of_(uint32_t usage, const char *plain);

/* KEY_DOWN and KEY_UP at once: a key that is on no keyboard, or that a soft keyboard has as a button. */
void lnv_mobile_press_(LnvPlatform *p, uint32_t window_id, LnvKey key, uint32_t usage, LnvKeyMods mods, int64_t ns);

#define LNV_MOBILE_KEYS_ 16u
#define LNV_MOBILE_KEY_WAIT_NS_ (400 * LNV_NS_PER_MS)      /* until a key that is held repeats */
#define LNV_MOBILE_KEY_EVERY_NS_ (40 * LNV_NS_PER_MS)
typedef struct LnvMobileKeys_ {
    uint32_t count;
    struct {
        uint32_t usage;
        LnvKey key;
        bool told;                     /* the application has its KEY_DOWN, so it gets the KEY_UP */
        bool passed;                   /* the system has got it */
    } down[LNV_MOBILE_KEYS_];
    uint32_t repeats;                  /* the usage of the last one that went down and is still held; 0: none */
    int64_t repeat_ns;
    LnvKeyMods mods;
} LnvMobileKeys_;

typedef struct LnvMobileKey_ {
    uint32_t usage;
    const char *plain;                 /* as for lnv_mobile_key_of_ */
    LnvKeyMods mods;
    bool typing;                       /* a text is being edited */
    bool composing;                    /* and the input method has something in it that is not final */
    int64_t ns;
} LnvMobileKey_;
/* True: the system gets the key, and makes text of it. While something is composed every key is the input method's alone; so is Backspace
 * while a text is edited, as Korean takes a syllable apart with it. Return, Tab, Escape, the arrows, function keys and shortcuts are the
 * application's alone. */
bool lnv_mobile_key_down_(LnvPlatform *p, uint32_t window_id, LnvMobileKeys_ *k, const LnvMobileKey_ *key);
/* The same answer as when it went down; false for a key that is not. */
bool lnv_mobile_key_up_(LnvPlatform *p, uint32_t window_id, LnvMobileKeys_ *k, uint32_t usage, LnvKeyMods mods, int64_t ns);
/* The window loses the focus: nobody will say when they go up. */
void lnv_mobile_keys_release_(LnvPlatform *p, uint32_t window_id, LnvMobileKeys_ *k, int64_t ns);
/* The system does not repeat a key for the application. When to call this again; INT64_MAX: nothing is held. */
int64_t lnv_mobile_keys_repeat_(LnvPlatform *p, uint32_t window_id, LnvMobileKeys_ *k, bool composing, int64_t now);

/* AGDK reports the button of a soft keyboard once, but Return on a hardware keyboard twice, down and up, without saying which. True: this
 * is the second one. `last_ns` is the caller's, 0 at first and again after each edit. */
bool lnv_mobile_action_again_(int64_t *last_ns, int64_t ns);

/* ---- Scrolling with a trackpad or a wheel ------------------------------------------------------- */

typedef struct LnvMobileScroll_ {
    float x, y;                        /* where the pointer is */
    float dx, dy;                      /* where the content goes: positive is right, down */
    bool notches;                      /* a wheel that clicks: the control animates it */
    LnvKeyMods mods;
    int64_t ns;
} LnvMobileScroll_;
void lnv_mobile_scroll_(LnvPlatform *p, uint32_t window_id, const LnvMobileScroll_ *by);

/* UIKit says how fast the fingers were when they left the trackpad, and nothing after that. macOS and Windows go on sending; so does this,
 * for as long as UIScrollView would. */
typedef struct LnvMobileGlide_ {
    bool on;
    float vx, vy;                      /* DIP a second */
    LnvMobileScroll_ at;
} LnvMobileGlide_;
void lnv_mobile_glide_begin_(LnvMobileGlide_ *g, const LnvMobileScroll_ *at, float vx, float vy);
bool lnv_mobile_glide_step_(LnvPlatform *p, uint32_t window_id, LnvMobileGlide_ *g, int64_t now);      /* false: it stands */

/* ---- The soft keyboard ------------------------------------------------------------------------ */

/* How much of the window it covers, from below. All three on the screen as it is turned now. Only a keyboard that stands at the bottom and
 * is as wide as the screen covers something, which the bar with shortcuts of a hardware keyboard does too; one that floats or is split
 * is over the window, and the user can move it. */
float lnv_mobile_keyboard_cover_(LnvRect window, LnvRect screen, LnvRect keyboard);

/* ---- Moving the caret with the space bar ------------------------------------------------------- */

/* The keyboard says where the finger is. Only the control knows where its lines are, so the caret follows with arrow keys, and where it has
 * got to decides on the next ones. Up and down only where there are lines: in other controls they do something else. */
typedef struct LnvMobileDrag_ {
    bool on;
    bool lines;
    bool asked;                        /* arrows are on their way */
    float finger_x, finger_y;          /* where it began */
    float want_x, want_y;              /* where the middle of the caret is to be */
    float char_w, line_h;              /* how far an arrow has gone lately */
    float char_w_was, line_h_was;      /* and before the last one, which may have come to an end */
    float line_y;                      /* the middle of the line the finger is on */
    LnvRect caret;                     /* before the arrows; and the length and the place in the text */
    uint32_t len, at;
    uint64_t revision;
    int64_t asked_ns, not_before_ns;
    int32_t way_x, way_y;              /* of the arrows: -1, 0, 1 */
    uint32_t many;
    int32_t shut_x, shut_y;            /* there is nothing more this way until the finger has turned back */
    int32_t edge_x, edge_y;            /* the caret stands at the edge of the field, and the text goes by under it */
    /* How far out the finger has been since the arrows went that way. The caret could not follow it, so on its way back it does not wait
     * for the finger to come by again: it goes with it from where it stands. */
    int32_t out_way_x, out_way_y;
    float out_x, out_y, out_x_line;    /* out_x_line: how high the finger was at out_x */
    bool between;                      /* the finger is inside a character: no arrow to the side until it moves */
    float between_x;
} LnvMobileDrag_;
void lnv_mobile_drag_begin_(LnvMobileDrag_ *d, const LnvMobileText_ *t, bool lines, float x, float y);
void lnv_mobile_drag_move_(LnvMobileDrag_ *d, float x, float y);
void lnv_mobile_drag_end_(LnvMobileDrag_ *d);
/* Before each look of the application. True: it is not there yet, look again with the next frame. */
bool lnv_mobile_drag_step_(LnvPlatform *p, uint32_t window_id, LnvMobileDrag_ *d, const LnvMobileText_ *t, int64_t now);

/* ---- How often the display calls ---------------------------------------------------------------- */

typedef struct LnvMobileRate_ {
    float least, most, best;           /* times a second */
} LnvMobileRate_;
/* `limit`: more frames than that are not wanted, 0 for no limit; `screen`: what the display can do. Never slower than the limit, as the
 * application leaves out what is too early; and 20 times at least, or a finger would have to wait for the next picture. */
LnvMobileRate_ lnv_mobile_rate_(float limit, float screen);

LNV_EXTERN_C_END

#endif /* LUNIVECT_PLATFORM_MOBILE_INPUT_H */
