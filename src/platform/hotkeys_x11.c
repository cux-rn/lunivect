/*
 * Lunivect Platform - global hotkeys on X11: XGrabKey on the root window of every screen (RFC-0042 section 5.4).
 * SPDX-License-Identifier: MIT
 *
 * On the connection of SDL, whose events come here first through x11_hook.c. SDL asks the server not to report a release
 * for each repetition of a key that is held (XkbSetDetectableAutoRepeat), so a press without a release before it is one.
 */
#include "platform_internal.h"
#include "hotkeys_internal.h"
#include "x11_internal.h"

#include "lunivect/core/atomic.h"

#if defined(__linux__) && !defined(__ANDROID__) && defined(LNV_PLATFORM_HAS_SDL3)

#include <SDL3/SDL.h>

#include <dlfcn.h>
#include <string.h>

#define LNV_X11_SHIFT_MASK_   0x01u
#define LNV_X11_LOCK_MASK_    0x02u
#define LNV_X11_CONTROL_MASK_ 0x04u
#define LNV_X11_MOD1_MASK_    0x08u
#define LNV_X11_MOD2_MASK_    0x10u
#define LNV_X11_MOD4_MASK_    0x40u
#define LNV_X11_BAD_ACCESS_       10
#define LNV_X11_FOCUS_IN_         9
#define LNV_X11_FOCUS_OUT_        10
#define LNV_X11_GENERIC_EVENT_    35
#define LNV_XI_ALL_DEVICES_       0
#define LNV_XI_ALL_MASTER_DEVS_   1
#define LNV_XI_RAW_KEY_RELEASE_   14

typedef struct LnvX11ModifierKeymap_ {
    int max_keypermod;
    unsigned char *modifiermap;      /* 8 rows of max_keypermod keycodes: Shift, Lock, Control, Mod1 to Mod5 */
} LnvX11ModifierKeymap_;

typedef struct LnvX11HkXIEventMask_ {
    int deviceid;
    int mask_len;
    unsigned char *mask;
} LnvX11HkXIEventMask_;

typedef struct LnvX11HkGenericCookie_ {
    int type;
    unsigned long serial;
    int send_event;
    void *display;
    int extension;
    int evtype;
    unsigned int cookie;
    void *data;
} LnvX11HkGenericCookie_;

typedef struct LnvX11HkXIRawEvent_ {
    int type;
    unsigned long serial;
    int send_event;
    void *display;
    int extension;
    int evtype;
    unsigned long time;
    int deviceid;
    int sourceid;
    int detail;
    int flags;
} LnvX11HkXIRawEvent_;

typedef struct LnvX11HotkeyApi_ {
    int (*screen_count)(void *dpy);
    LnvX11Xid_ (*root_window)(void *dpy, int screen);
    int (*grab_key)(void *dpy, int keycode, unsigned int mods, LnvX11Xid_ window, int owner_events, int pointer_mode, int keyboard_mode);
    int (*ungrab_key)(void *dpy, int keycode, unsigned int mods, LnvX11Xid_ window);
    int (*sync)(void *dpy, int discard);
    unsigned char (*keysym_to_keycode)(void *dpy, unsigned long keysym);
    LnvX11ErrorHandlerFn_ (*set_error_handler)(LnvX11ErrorHandlerFn_ handler);
    LnvX11ModifierKeymap_ *(*get_modifier_mapping)(void *dpy);
    int (*free_modifier_map)(LnvX11ModifierKeymap_ *map);
    int (*repeat_rate)(void *dpy, unsigned int device, unsigned int *out_delay_ms, unsigned int *out_interval_ms);
    int (*query_extension)(void *dpy, const char *name, int *major_opcode, int *first_event, int *first_error);
    int (*query_keymap)(void *dpy, char keys_return[32]);
    int (*xfree)(void *data);
} LnvX11HotkeyApi_;

typedef struct LnvX11HotkeyXiApi_ {
    int (*query_version)(void *dpy, int *major, int *minor);
    int (*select_events)(void *dpy, LnvX11Xid_ win, LnvX11HkXIEventMask_ *masks, int num_masks);
    LnvX11HkXIEventMask_ *(*get_selected_events)(void *dpy, LnvX11Xid_ win, int *num_masks_return);
} LnvX11HotkeyXiApi_;

typedef struct LnvX11FocusEvent_ {
    int type;
    unsigned long serial;
    int send_event;
    void *display;
    LnvX11Xid_ window;
    int mode;                        /* 1 and 2: only because of a grab. SDL does nothing then */
    int detail;
} LnvX11FocusEvent_;

typedef struct LnvX11Hotkeys_ {
    LnvPlatform *p;
    LnvX11HotkeyApi_ api;
    LnvX11HotkeyXiApi_ xi;
    void *dpy;
    int xi_opcode;
    bool xi2_avail;                  /* XI2 >= 2.0 loaded and ready for on-demand raw-release listening */
    bool xi2_listening;              /* XI_RawKeyRelease currently selected while at least one hotkey is held */
    uint64_t xi_screens_added;       /* bit s = we added XI_RawKeyRelease on screen s root */
    unsigned int num_mask, alt_mask, super_mask;   /* which of Mod1 to Mod5 they are; `num_mask` is 0 if there is no such key */
    uint32_t count;
    struct {
        uint32_t serial, code;
        unsigned int mods, num_mask; /* `num_mask` as it was then: the keyboard can get another one */
        unsigned int pressed_ms;     /* when it came last, by the clock of the server */
        bool down;                   /* physically pressed and no release seen yet */
        bool swallow_release;        /* next core KeyRelease for this key belongs to our swallowed press */
        bool repeats;                /* it came more than once since */
        bool unsure;                 /* fallback only (no XI2): core KeyRelease may have gone to another program */
    } grabs[LNV_HOTKEYS_MAX];
} LnvX11Hotkeys_;

static bool lnv_x11_hotkeys_disable_xi2_;
void lnv_x11_hotkeys_disable_xi2_for_test_(bool disable) { lnv_x11_hotkeys_disable_xi2_ = disable; }

static LnvAtomicU32 lnv_x11_hotkeys_error_;     /* the first error code since it was set to 0 */
static LnvAtomicPtr lnv_x11_hotkeys_trap_dpy_;
static LnvAtomicU64 lnv_x11_hotkeys_before_;    /* LnvX11ErrorHandlerFn_ encoded via memcpy for strict ISO C */

static LnvX11ErrorHandlerFn_ lnv_x11_hotkeys_load_before_(void)
{
    uint64_t raw = lnv_atomic_load_u64(&lnv_x11_hotkeys_before_, LNV_ORDER_ACQUIRE);
    LnvX11ErrorHandlerFn_ fn = NULL;
    LNV_STATIC_ASSERT(sizeof(fn) <= sizeof(raw), "X11 error handler pointer fits in uint64_t");
    memcpy(&fn, &raw, sizeof(fn));
    return fn;
}

static void lnv_x11_hotkeys_store_before_(LnvX11ErrorHandlerFn_ fn)
{
    uint64_t raw = 0u;
    memcpy(&raw, &fn, sizeof(fn));
    lnv_atomic_store_u64(&lnv_x11_hotkeys_before_, raw, LNV_ORDER_RELEASE);
}

static int lnv_x11_hotkeys_trap_(void *dpy, LnvX11ErrorEvent_ *ev)
{
    /* There is one handler in a process: this can be the error of another library on its own connection, in another thread. */
    const LnvX11ErrorHandlerFn_ before = lnv_x11_hotkeys_load_before_();
    if (dpy == NULL || dpy != lnv_atomic_load_ptr(&lnv_x11_hotkeys_trap_dpy_, LNV_ORDER_ACQUIRE)) {
        return before != NULL ? before(dpy, ev) : 0;
    }
    {
        uint32_t zero = 0u;
        (void)lnv_atomic_cas_u32(&lnv_x11_hotkeys_error_, &zero, (uint32_t)(unsigned char)ev->error_code, LNV_ORDER_ACQ_REL);
    }
    return 0;
}

static unsigned long lnv_x11_hotkeys_keysym_(LnvKey key)
{
    /* From Print Screen (scancode 70) to the menu key (101), as in hotkeys_win32.c; X11 can tell the Enter of the keypad. */
    static const uint16_t others[32] = {
        0xFF61, 0xFF14, 0xFF13, 0xFF63, 0xFF50, 0xFF55, 0xFFFF, 0xFF57, 0xFF56, 0xFF53, 0xFF51, 0xFF54, 0xFF52, 0xFF7F, 0xFFAF, 0xFFAA,
        0xFFAD, 0xFFAB, 0xFF8D, 0xFFB1, 0xFFB2, 0xFFB3, 0xFFB4, 0xFFB5, 0xFFB6, 0xFFB7, 0xFFB8, 0xFFB9, 0xFFB0, 0xFFAE, 0, 0xFF67,
    };
    if ((key & LNV_KEY_SCANCODE_MASK) != 0u) {
        const uint32_t scancode = key & ~LNV_KEY_SCANCODE_MASK;
        if (scancode >= LNV_SCANCODE_F1 && scancode <= LNV_SCANCODE_F12) return 0xFFBEul + (scancode - LNV_SCANCODE_F1);
        if (scancode >= 104u && scancode <= 115u) return 0xFFCAul + (scancode - 104u);      /* F13 to F24 */
        return scancode >= 70u && scancode < 70u + LNV_ARRAY_COUNT(others) ? others[scancode - 70u] : 0ul;
    }
    if (key == LNV_KEY_DELETE) return 0xFFFFul;
    if (key < 0x20u) return 0xFF00ul + key;                /* Backspace, Tab, Return, Escape: XK_BackSpace is 0xFF08, and so on */
    return key <= 0xFFu ? key : 0x01000000ul + key;        /* Latin-1, else Unicode */
}

/* 0 is AnyKey for XGrabKey: a key that is not there must never get to it. */
static uint32_t lnv_x11_hotkeys_code_(void *state, LnvKey key, LnvKeyMods mods)
{
    /* The keycodes of the main block, by scancode from A (4) to / (56). They are the same on all PC keyboards. */
    static const uint8_t main_block[53] = {
        38, 56, 54, 40, 26, 41, 42, 43, 31, 44, 45, 46, 58, 57, 32, 33, 24, 27, 39, 28, 30, 55, 25, 53, 29, 52, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19,
        36, 9, 22, 23, 65, 20, 21, 34, 35, 51, 51, 47, 48, 49, 59, 60, 61,
    };
    const LnvX11Hotkeys_ *const h = (const LnvX11Hotkeys_ *)state;
    const unsigned long keysym = lnv_x11_hotkeys_keysym_(key);
    LNV_UNUSED(mods);
    /* A character: SDL knows on which key the layout of now has it. XKeysymToKeycode takes the first layout that the user has set
     * up, also while another one is in use, and knows many letters only by older numbers than Unicode. */
    if ((key & LNV_KEY_SCANCODE_MASK) == 0u && h->api.keysym_to_keycode(h->dpy, 0xFF0Dul) == 36 && h->api.keysym_to_keycode(h->dpy, ' ') == 65) {
        const uint32_t scancode = lnv_hotkeys_sdl_scancode_(key);
        if (scancode >= LNV_SCANCODE_A && scancode < LNV_SCANCODE_A + LNV_ARRAY_COUNT(main_block)) return main_block[scancode - LNV_SCANCODE_A];
        if (scancode == 100u) return 94u;                  /* next to the left Shift */
        if (scancode == 0u) return 0u;                     /* absent from the active layout; do not fall back to other XKB groups */
    }
    return keysym != 0ul ? h->api.keysym_to_keycode(h->dpy, keysym) : 0u;
}

/* The bit of the modifier that this key is, or `otherwise`. */
static unsigned int lnv_x11_hotkeys_mask_(const LnvX11Hotkeys_ *h, const LnvX11ModifierKeymap_ *map, unsigned long keysym, unsigned int otherwise)
{
    const unsigned char code = h->api.keysym_to_keycode(h->dpy, keysym);
    int i;
    for (i = 3 * map->max_keypermod; code != 0 && i < 8 * map->max_keypermod; ++i) {
        if (map->modifiermap[i] == code) return 1u << (i / map->max_keypermod);
    }
    return otherwise;
}

/* True if they are other ones than before. */
static bool lnv_x11_hotkeys_find_modifiers_(LnvX11Hotkeys_ *h)
{
    const unsigned int num = h->num_mask, alt = h->alt_mask, super = h->super_mask;
    LnvX11ModifierKeymap_ *const map = h->api.get_modifier_mapping(h->dpy);
    h->num_mask = LNV_X11_MOD2_MASK_;
    h->alt_mask = LNV_X11_MOD1_MASK_;
    h->super_mask = LNV_X11_MOD4_MASK_;
    if (map != NULL) {
        h->num_mask = lnv_x11_hotkeys_mask_(h, map, 0xFF7Ful, 0u);                                /* XK_Num_Lock */
        h->alt_mask = lnv_x11_hotkeys_mask_(h, map, 0xFFE9ul, LNV_X11_MOD1_MASK_);                /* XK_Alt_L */
        h->super_mask = lnv_x11_hotkeys_mask_(h, map, 0xFFEBul, LNV_X11_MOD4_MASK_);              /* XK_Super_L */
        (void)h->api.free_modifier_map(map);
    }
    return num != h->num_mask || alt != h->alt_mask || super != h->super_mask;
}

/* A grab is for exactly these modifiers, so there is one for each state of Caps Lock and Num Lock, on every screen. */
static void lnv_x11_hotkeys_each_(const LnvX11Hotkeys_ *h, uint32_t code, unsigned int mods, unsigned int num_mask, bool grab)
{
    const int screens = h->api.screen_count(h->dpy);
    int s;
    unsigned int locks;
    for (s = 0; s < screens; ++s) {
        for (locks = 0u; locks < (num_mask != 0u ? 4u : 2u); ++locks) {
            const unsigned int m = mods | ((locks & 1u) != 0u ? LNV_X11_LOCK_MASK_ : 0u) | ((locks & 2u) != 0u ? num_mask : 0u);
            if (grab) (void)h->api.grab_key(h->dpy, (int)code, m, h->api.root_window(h->dpy, s), 0, 1, 1);   /* GrabModeAsync */
            else (void)h->api.ungrab_key(h->dpy, (int)code, m, h->api.root_window(h->dpy, s));
        }
    }
}

static LnvX11ErrorHandlerFn_ lnv_x11_hotkeys_trap_begin_(const LnvX11Hotkeys_ *h)
{
    LnvX11ErrorHandlerFn_ before;
    (void)h->api.sync(h->dpy, 0);                          /* errors of others are not ours */
    lnv_atomic_store_u32(&lnv_x11_hotkeys_error_, 0u, LNV_ORDER_RELAXED);
    before = h->api.set_error_handler(lnv_x11_hotkeys_trap_);
    /* It is there already if another thread has put back what it found while we were here: never call ourselves. */
    if (before != lnv_x11_hotkeys_trap_) lnv_x11_hotkeys_store_before_(before);
    lnv_atomic_store_ptr(&lnv_x11_hotkeys_trap_dpy_, h->dpy, LNV_ORDER_RELEASE);
    return before;
}

static int lnv_x11_hotkeys_trap_take_(const LnvX11Hotkeys_ *h)
{
    (void)h->api.sync(h->dpy, 0);
    return (int)lnv_atomic_exchange_u32(&lnv_x11_hotkeys_error_, 0u, LNV_ORDER_ACQ_REL);
}

static void lnv_x11_hotkeys_trap_end_(const LnvX11Hotkeys_ *h, LnvX11ErrorHandlerFn_ before)
{
    const LnvX11ErrorHandlerFn_ prev = lnv_x11_hotkeys_load_before_();
    /* Clear trap_dpy before restoring so that if our trap stays chained, every future error forwards to `before`. */
    lnv_atomic_store_ptr(&lnv_x11_hotkeys_trap_dpy_, NULL, LNV_ORDER_RELEASE);
    (void)h->api.set_error_handler(prev != NULL ? prev : before);
}

static LnvResult lnv_x11_hotkeys_add_(void *state, uint32_t serial, uint32_t code, LnvKeyMods mods)
{
    LnvX11Hotkeys_ *const h = (LnvX11Hotkeys_ *)state;
    const unsigned int m = ((mods & LNV_MOD_SHIFT) != 0u ? LNV_X11_SHIFT_MASK_ : 0u) | ((mods & LNV_MOD_CTRL) != 0u ? LNV_X11_CONTROL_MASK_ : 0u) |
                           ((mods & LNV_MOD_ALT) != 0u ? h->alt_mask : 0u) | ((mods & LNV_MOD_SUPER) != 0u ? h->super_mask : 0u);
    const LnvX11ErrorHandlerFn_ before = lnv_x11_hotkeys_trap_begin_(h);
    int error;
    lnv_x11_hotkeys_each_(h, code, m, h->num_mask, true);
    error = lnv_x11_hotkeys_trap_take_(h);
    if (error != 0) lnv_x11_hotkeys_each_(h, code, m, h->num_mask, false);   /* all or nothing: with Caps Lock it would work, without it not */
    (void)h->api.sync(h->dpy, 0);
    lnv_x11_hotkeys_trap_end_(h, before);
    if (error == LNV_X11_BAD_ACCESS_) return LNV_ERR_ALREADY_EXISTS;
    if (error != 0) {
        LNV_LOG_WARNF(h->p->ctx, "platform", "XGrabKey failed with X11 error %d", error);
        return LNV_ERR_IO;
    }
    memset(&h->grabs[h->count], 0, sizeof(h->grabs[0]));
    h->grabs[h->count].serial = serial;
    h->grabs[h->count].code = code;
    h->grabs[h->count].mods = m;
    h->grabs[h->count].num_mask = h->num_mask;
    ++h->count;
    return LNV_OK;
}

static void lnv_x11_hotkeys_xi2_sync_(LnvX11Hotkeys_ *h);

static void lnv_x11_hotkeys_remove_(void *state, uint32_t serial, uint32_t code, LnvKeyMods mods)
{
    LnvX11Hotkeys_ *const h = (LnvX11Hotkeys_ *)state;
    uint32_t i;
    LNV_UNUSED(code);
    LNV_UNUSED(mods);
    for (i = 0u; i < h->count && h->grabs[i].serial != serial; ++i) {}
    if (i == h->count) return;
    lnv_x11_hotkeys_each_(h, h->grabs[i].code, h->grabs[i].mods, h->grabs[i].num_mask, false);
    (void)h->api.sync(h->dpy, 0);
    h->grabs[i] = h->grabs[--h->count];
    lnv_x11_hotkeys_xi2_sync_(h);
}

static bool lnv_x11_hotkeys_layout_(void *state) { return lnv_x11_hotkeys_find_modifiers_((LnvX11Hotkeys_ *)state); }

/* A press of a key whose release has not come. Usually the server repeats a key that is held. But SDL ends every grab of the
 * keyboard when a window gets or loses the focus, and then the release goes to the program that has it: that happens each time
 * a hotkey hides the window. The server repeats at fixed times, so another time is another press. */
static bool lnv_x11_hotkeys_repeated_(const LnvX11Hotkeys_ *h, uint32_t i, unsigned int now_ms)
{
    const unsigned int gap = now_ms - h->grabs[i].pressed_ms;
    unsigned int delay = 660u, interval = 40u;
    if (!h->grabs[i].unsure) return true;
    (void)h->api.repeat_rate(h->dpy, 0x100u, &delay, &interval);   /* XkbUseCoreKbd */
    return h->grabs[i].repeats ? gap <= interval + 60u : gap + 20u >= delay && gap <= delay + 60u;
}

/* The key comes to the root window, or to ours if SDL has grabbed the keyboard for it: the hotkey works then as well, as on
 * Windows. What is a hotkey is not for SDL, which would tell the window about it. */
static bool lnv_x11_hotkeys_event_(void *user, const void *xevent)
{
    LnvX11Hotkeys_ *const h = (LnvX11Hotkeys_ *)user;
    const LnvX11KeyEvent_ *const ev = (const LnvX11KeyEvent_ *)xevent;
    unsigned int mods;
    uint32_t i;
    bool ours = false;
    if (h->xi2_listening && ev->type == LNV_X11_GENERIC_EVENT_) {
        /* SDL3 calls XGetEventData before the event hook and XFreeEventData after, so cookie->data is already populated.
         * Raw releases are unaffected by grabs or focus changes and never fire for XKB auto-repeat. */
        const LnvX11HkGenericCookie_ *const ck = (const LnvX11HkGenericCookie_ *)xevent;
        if (ck->extension == h->xi_opcode && ck->evtype == LNV_XI_RAW_KEY_RELEASE_ && ck->data != NULL) {
            const LnvX11HkXIRawEvent_ *const raw = (const LnvX11HkXIRawEvent_ *)ck->data;
            bool cleared = false;
            for (i = 0u; i < h->count; ++i) {
                if (h->grabs[i].code == (uint32_t)raw->detail) {
                    /* Keep swallow_release intact: when our window owns the grab, XI_RawKeyRelease precedes core KeyRelease. */
                    if (h->grabs[i].down) cleared = true;
                    h->grabs[i].down = false;
                    h->grabs[i].unsure = false;
                }
            }
            if (cleared) lnv_x11_hotkeys_xi2_sync_(h);
        }
        return true;
    }
    if (ev->type == LNV_X11_FOCUS_IN_ || ev->type == LNV_X11_FOCUS_OUT_) {
        const int mode = ((const LnvX11FocusEvent_ *)xevent)->mode;
        for (i = 0u; i < h->count && mode != 1 && mode != 2; ++i) {
            /* FocusOut sends any pending release to the other window; FocusIn keeps swallowing only while the key is still held. */
            h->grabs[i].swallow_release = (ev->type == LNV_X11_FOCUS_IN_) && h->grabs[i].down;
            if (!h->xi2_listening) h->grabs[i].unsure = h->grabs[i].down;
        }
        return true;
    }
    if (ev->type != LNV_X11_KEY_PRESS_ && ev->type != LNV_X11_KEY_RELEASE_) return true;
    mods = ev->state & 0xFFu & ~(LNV_X11_LOCK_MASK_ | h->num_mask);
    for (i = 0u; i < h->count; ++i) {
        if (h->grabs[i].code != ev->keycode) continue;
        if (ev->type == LNV_X11_KEY_RELEASE_) {            /* the user may have let go of Ctrl before */
            ours = ours || h->grabs[i].swallow_release;
            h->grabs[i].swallow_release = false;
            h->grabs[i].down = false;
            h->grabs[i].unsure = false;
        } else if (h->grabs[i].mods == mods) {
            const unsigned int now_ms = (unsigned int)ev->time;
            ours = true;
            h->grabs[i].repeats = h->grabs[i].down && lnv_x11_hotkeys_repeated_(h, i, now_ms);
            if (!h->grabs[i].repeats) {
                h->grabs[i].unsure = false;
                (void)lnv_hotkeys_pressed_(h->p, h->grabs[i].serial);
            }
            h->grabs[i].down = true;
            h->grabs[i].swallow_release = true;
            h->grabs[i].pressed_ms = now_ms;
        } else {
            /* A new press of this key with non-matching modifiers proves any earlier hotkey release was lost. */
            h->grabs[i].down = false;
            h->grabs[i].swallow_release = false;
            h->grabs[i].unsure = false;
        }
    }
    lnv_x11_hotkeys_xi2_sync_(h);
    return !ours;
}

static bool lnv_x11_hotkeys_xi2_bit_(const LnvX11HkXIEventMask_ *m, int ev)
{
    const int byte = ev >> 3;
    return m->mask != NULL && m->mask_len > byte && (m->mask[byte] & (unsigned char)(1u << (ev & 7))) != 0u;
}

/* Merge or remove only our XI_RawKeyRelease bit on `root` without clobbering SDL3's own root-window XI2 masks. */
static bool lnv_x11_hotkeys_xi2_set_mask_(const LnvX11Hotkeys_ *h, LnvX11Xid_ root, bool add, bool *out_changed)
{
    int nmasks = 0, i, len = 0;
    LnvX11HkXIEventMask_ *const masks = h->xi.get_selected_events(h->dpy, root, &nmasks);
    const LnvX11HkXIEventMask_ *master = NULL;
    unsigned char buf[64];
    LnvX11HkXIEventMask_ em;
    *out_changed = false;
    if (masks != NULL) {
        for (i = 0; i < nmasks; ++i) {
            if (add && (masks[i].deviceid == LNV_XI_ALL_MASTER_DEVS_ || masks[i].deviceid == LNV_XI_ALL_DEVICES_) &&
                lnv_x11_hotkeys_xi2_bit_(&masks[i], LNV_XI_RAW_KEY_RELEASE_)) {
                (void)h->api.xfree(masks);
                return true;
            }
            if (masks[i].deviceid == LNV_XI_ALL_MASTER_DEVS_) master = &masks[i];
        }
    }
    memset(buf, 0, sizeof(buf));
    if (master != NULL && master->mask != NULL && master->mask_len > 0) {
        if (master->mask_len > (int)sizeof(buf)) {
            (void)h->api.xfree(masks);
            return false;
        }
        memcpy(buf, master->mask, (size_t)master->mask_len);
        len = master->mask_len;
    }
    if (masks != NULL) (void)h->api.xfree(masks);
    if (add) {
        if (len < 4) len = 4;
        buf[LNV_XI_RAW_KEY_RELEASE_ >> 3] |= (unsigned char)(1u << (LNV_XI_RAW_KEY_RELEASE_ & 7));
    } else {
        if (len <= (LNV_XI_RAW_KEY_RELEASE_ >> 3)) return true;
        buf[LNV_XI_RAW_KEY_RELEASE_ >> 3] &= (unsigned char)~(1u << (LNV_XI_RAW_KEY_RELEASE_ & 7));
    }
    em.deviceid = LNV_XI_ALL_MASTER_DEVS_;
    em.mask_len = len;
    em.mask = buf;
    (void)h->xi.select_events(h->dpy, root, &em, 1);
    *out_changed = true;
    return true;
}

static void lnv_x11_hotkeys_xi2_unselect_(LnvX11Hotkeys_ *h)
{
    const int screens = h->api.screen_count(h->dpy);
    int s;
    for (s = 0; s < screens && s < 64; ++s) {
        if ((h->xi_screens_added & (1ull << (unsigned)s)) != 0ull) {
            bool ignored = false;
            (void)lnv_x11_hotkeys_xi2_set_mask_(h, h->api.root_window(h->dpy, s), false, &ignored);
        }
    }
    h->xi_screens_added = 0ull;
}

/* Select XI_RawKeyRelease on root windows ONLY while at least one registered hotkey is physically
 * held down; unselect as soon as all hotkeys are released so idle apps never wake on unrelated typing. */
static void lnv_x11_hotkeys_xi2_sync_(LnvX11Hotkeys_ *h)
{
    bool want = false;
    uint32_t i;
    if (!h->xi2_avail) return;
    for (i = 0u; i < h->count; ++i) {
        if (h->grabs[i].down) {
            want = true;
            break;
        }
    }
    if (want == h->xi2_listening) return;
    {
        const LnvX11ErrorHandlerFn_ before = lnv_x11_hotkeys_trap_begin_(h);
        if (want) {
            const int screens = h->api.screen_count(h->dpy);
            int s;
            bool ok = true;
            for (s = 0; s < screens && s < 64; ++s) {
                bool changed = false;
                if (!lnv_x11_hotkeys_xi2_set_mask_(h, h->api.root_window(h->dpy, s), true, &changed)) {
                    ok = false;
                    break;
                }
                if (changed) h->xi_screens_added |= (1ull << (unsigned)s);
            }
            if (!ok || lnv_x11_hotkeys_trap_take_(h) != 0) {
                lnv_x11_hotkeys_xi2_unselect_(h);
                (void)lnv_x11_hotkeys_trap_take_(h);
                h->xi2_avail = false;
                h->xi2_listening = false;
            } else {
                char keymap[32];
                bool still_down = false;
                h->xi2_listening = true;
                /* Close the gap between KeyPress and XISelectEvents+XSync: if the key was already
                 * released while focus moved away (so core KeyRelease went elsewhere), XQueryKeymap
                 * catches it so we neither stay subscribed to XI_RawKeyRelease nor drop the next press. */
                memset(keymap, 0, sizeof(keymap));
                (void)h->api.query_keymap(h->dpy, keymap);
                for (i = 0u; i < h->count; ++i) {
                    if (!h->grabs[i].down) continue;
                    if (h->grabs[i].code < 256u &&
                        (((unsigned char)keymap[h->grabs[i].code >> 3]) &
                         (unsigned char)(1u << (h->grabs[i].code & 7))) == 0u) {
                        h->grabs[i].down = false;
                        h->grabs[i].unsure = false;
                    } else {
                        still_down = true;
                    }
                }
                if (!still_down) {
                    lnv_x11_hotkeys_xi2_unselect_(h);
                    (void)lnv_x11_hotkeys_trap_take_(h);
                    h->xi2_listening = false;
                }
            }
        } else {
            lnv_x11_hotkeys_xi2_unselect_(h);
            (void)lnv_x11_hotkeys_trap_take_(h);
            h->xi2_listening = false;
        }
        lnv_x11_hotkeys_trap_end_(h, before);
    }
}

static bool lnv_x11_hotkeys_symbol_(void *lib, const char *name, void *out);

static void lnv_x11_hotkeys_xi2_init_(LnvX11Hotkeys_ *h)
{
    int opcode = 0, xi_ev = 0, xi_err = 0, nmasks = 0;
    void *lib_xi;
    LnvX11ErrorHandlerFn_ before;
    LnvX11HkXIEventMask_ *probe;
    if (lnv_x11_hotkeys_disable_xi2_) return;
    if (h->api.query_extension(h->dpy, "XInputExtension", &opcode, &xi_ev, &xi_err) == 0 || opcode <= 0) return;
    lib_xi = dlopen("libXi.so.6", RTLD_LAZY | RTLD_LOCAL);
    if (lib_xi == NULL || !lnv_x11_hotkeys_symbol_(lib_xi, "XIQueryVersion", &h->xi.query_version) ||
        !lnv_x11_hotkeys_symbol_(lib_xi, "XISelectEvents", &h->xi.select_events) ||
        !lnv_x11_hotkeys_symbol_(lib_xi, "XIGetSelectedEvents", &h->xi.get_selected_events)) {
        return;
    }
    before = lnv_x11_hotkeys_trap_begin_(h);
    /* Probe via XIGetSelectedEvents first so we never send XIQueryVersion with a lower minor than SDL3 already negotiated. */
    probe = h->xi.get_selected_events(h->dpy, h->api.root_window(h->dpy, 0), &nmasks);
    if (probe != NULL) (void)h->api.xfree(probe);
    if (lnv_x11_hotkeys_trap_take_(h) != 0) {
        int maj = 2, min = 0;
        const int rc = h->xi.query_version(h->dpy, &maj, &min);
        if (rc != 0 || lnv_x11_hotkeys_trap_take_(h) != 0 || maj < 2) {
            lnv_x11_hotkeys_trap_end_(h, before);
            return;
        }
    }
    lnv_x11_hotkeys_trap_end_(h, before);
    h->xi_opcode = opcode;
    h->xi2_avail = true;
}

static void lnv_x11_hotkeys_close_(void *state)
{
    LnvX11Hotkeys_ *const h = (LnvX11Hotkeys_ *)state;
    lnv_x11_hook_set_(LNV_X11_HOOK_HOTKEYS_, NULL, NULL);
    if (h->xi_screens_added != 0ull) {
        const LnvX11ErrorHandlerFn_ before = lnv_x11_hotkeys_trap_begin_(h);
        lnv_x11_hotkeys_xi2_unselect_(h);
        (void)lnv_x11_hotkeys_trap_take_(h);
        lnv_x11_hotkeys_trap_end_(h, before);
    }
    lnv_free(h->p->allocator, h, sizeof(*h), sizeof(void *));
}

/* SDL tells its connection only through a window. A program with nothing but a tray icon has none, so one is made for the question. */
static void *lnv_x11_hotkeys_display_(void)
{
    int count = 0;
    SDL_Window **const list = SDL_GetWindows(&count), *extra = NULL, *window = list != NULL && count > 0 ? list[0] : NULL;
    void *dpy = NULL;
    SDL_free(list);
    if (window == NULL) window = extra = SDL_CreateWindow("", 1, 1, SDL_WINDOW_HIDDEN);
    if (window != NULL) dpy = SDL_GetPointerProperty(SDL_GetWindowProperties(window), SDL_PROP_WINDOW_X11_DISPLAY_POINTER, NULL);
    if (extra != NULL) SDL_DestroyWindow(extra);
    return dpy;
}

static bool lnv_x11_hotkeys_symbol_(void *lib, const char *name, void *out)
{
    void *const found = dlsym(lib, name);
    memcpy(out, &found, sizeof(found));
    return found != NULL;
}

static bool lnv_x11_hotkeys_load_(LnvX11HotkeyApi_ *a)
{
    /* Loaded by SDL already, and never closed, as in drag_out_x11.c. */
    void *const lib = dlopen("libX11.so.6", RTLD_LAZY | RTLD_LOCAL);
    return lib != NULL && lnv_x11_hotkeys_symbol_(lib, "XScreenCount", &a->screen_count) && lnv_x11_hotkeys_symbol_(lib, "XRootWindow", &a->root_window) &&
           lnv_x11_hotkeys_symbol_(lib, "XGrabKey", &a->grab_key) && lnv_x11_hotkeys_symbol_(lib, "XUngrabKey", &a->ungrab_key) &&
           lnv_x11_hotkeys_symbol_(lib, "XSync", &a->sync) && lnv_x11_hotkeys_symbol_(lib, "XKeysymToKeycode", &a->keysym_to_keycode) &&
           lnv_x11_hotkeys_symbol_(lib, "XSetErrorHandler", &a->set_error_handler) && lnv_x11_hotkeys_symbol_(lib, "XGetModifierMapping", &a->get_modifier_mapping) &&
           lnv_x11_hotkeys_symbol_(lib, "XFreeModifiermap", &a->free_modifier_map) && lnv_x11_hotkeys_symbol_(lib, "XkbGetAutoRepeatRate", &a->repeat_rate) &&
           lnv_x11_hotkeys_symbol_(lib, "XQueryExtension", &a->query_extension) && lnv_x11_hotkeys_symbol_(lib, "XQueryKeymap", &a->query_keymap) &&
           lnv_x11_hotkeys_symbol_(lib, "XFree", &a->xfree);
}

LnvResult lnv_x11_hotkeys_open_(LnvPlatform *p, const LnvHotkeySystem_ **out_system, void **out_state)
{
    static const LnvHotkeySystem_ system = {lnv_x11_hotkeys_code_, lnv_x11_hotkeys_add_, lnv_x11_hotkeys_remove_, lnv_x11_hotkeys_layout_, lnv_x11_hotkeys_close_};
    const char *const driver = SDL_GetCurrentVideoDriver();
    LnvX11Hotkeys_ *h;
    if (driver == NULL || strcmp(driver, "x11") != 0) {
        return lnv_platform_fail_(p, LNV_ERR_UNSUPPORTED, "lnv_platform_hotkeys_set: SDL has no X11 display (driver \"%s\")", driver != NULL ? driver : "");
    }
    h = (LnvX11Hotkeys_ *)lnv_alloc(p->allocator, sizeof(*h), sizeof(void *));
    if (h == NULL) return lnv_platform_fail_(p, LNV_ERR_OUT_OF_MEMORY, "lnv_platform_hotkeys_set: out of memory");
    memset(h, 0, sizeof(*h));
    h->p = p;
    h->dpy = lnv_x11_hotkeys_load_(&h->api) ? lnv_x11_hotkeys_display_() : NULL;
    if (h->dpy == NULL) {
        lnv_free(p->allocator, h, sizeof(*h), sizeof(void *));
        return lnv_platform_fail_(p, LNV_ERR_IO, "lnv_platform_hotkeys_set: no access to the X11 display of SDL");
    }
    (void)lnv_x11_hotkeys_find_modifiers_(h);
    lnv_x11_hotkeys_xi2_init_(h);
    lnv_x11_hook_set_(LNV_X11_HOOK_HOTKEYS_, lnv_x11_hotkeys_event_, h);
    *out_system = &system;
    *out_state = h;
    return LNV_OK;
}

#endif
