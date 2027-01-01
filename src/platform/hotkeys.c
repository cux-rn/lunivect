/*
 * Lunivect Platform - global hotkeys, the part that is the same everywhere (RFC-0042 section 5).
 * SPDX-License-Identifier: MIT
 */
#include "platform_internal.h"
#include "hotkeys_internal.h"

#include "lunivect/core/text.h"

#include <stdlib.h>
#include <string.h>

#if (defined(LNV_PLATFORM_LINUX) || defined(LNV_PLATFORM_MACOS)) && defined(LNV_PLATFORM_HAS_SDL3)
#  include <SDL3/SDL.h>
#endif

typedef struct LnvHotkeyEntry_ {
    uint32_t id;
    LnvKey key;
    LnvKeyMods mods;
    uint32_t serial;                 /* what the system knows it by; 0: it is not registered */
    uint32_t code;                   /* what the key was when it was tried last; 0: the system has none */
    LnvResult result;
    char name[LNV_HOTKEY_MAX_NAME_BYTES + 1u];
} LnvHotkeyEntry_;

/* The list has its full size from the beginning, so that nothing can fail any more once the system is told about a change. */
struct LnvHotkeys_ {
    const LnvHotkeySystem_ *system;
    void *state;
    uint32_t last_serial;
    uint32_t count;
    LnvHotkeyEntry_ list[LNV_HOTKEYS_MAX];
};

static const LnvHotkeySystem_ *lnv_hotkeys_test_system_ = NULL;
static void *lnv_hotkeys_test_state_ = NULL;

/* ==== The list ========================================================================== */

/* One spelling for keys that have two. */
static LnvKey lnv_hotkeys_key_(LnvKey key)
{
    if (key >= (LnvKey)'A' && key <= (LnvKey)'Z') return key + ((LnvKey)'a' - (LnvKey)'A');
    switch (key) {
    case LNV_KEY_FROM_SCANCODE(LNV_SCANCODE_RETURN): return LNV_KEY_RETURN;
    case LNV_KEY_FROM_SCANCODE(LNV_SCANCODE_ESCAPE): return LNV_KEY_ESCAPE;
    case LNV_KEY_FROM_SCANCODE(LNV_SCANCODE_BACKSPACE): return LNV_KEY_BACKSPACE;
    case LNV_KEY_FROM_SCANCODE(LNV_SCANCODE_TAB): return LNV_KEY_TAB;
    case LNV_KEY_FROM_SCANCODE(LNV_SCANCODE_SPACE): return LNV_KEY_SPACE;
    case LNV_KEY_FROM_SCANCODE(LNV_SCANCODE_DELETE): return LNV_KEY_DELETE;
    default: return key;
    }
}

/* NULL, or what is wrong with it. `key` is in its one spelling. */
static const char *lnv_hotkeys_key_error_(LnvKey key, LnvKeyMods mods)
{
    if ((mods & ~(LnvKeyMods)(LNV_MOD_SHIFT | LNV_MOD_CTRL | LNV_MOD_ALT | LNV_MOD_SUPER)) != 0u) return "only SHIFT, CTRL, ALT and SUPER can be modifiers";
    if ((key & LNV_KEY_SCANCODE_MASK) != 0u) {
        const uint32_t scancode = key & ~LNV_KEY_SCANCODE_MASK;
        if (scancode >= LNV_SCANCODE_LCTRL && scancode <= LNV_SCANCODE_RSUPER) return "the key is a modifier key";
        if (scancode == 0u || scancode >= 512u) return "that is not a key";
        if (((scancode >= LNV_SCANCODE_A && scancode <= 56u) || scancode == 100u) && (mods & (LNV_MOD_CTRL | LNV_MOD_ALT | LNV_MOD_SUPER)) == 0u) {
            return "a key that one types with needs CTRL, ALT or SUPER";   /* A to /, and the one next to the left Shift */
        }
        return NULL;
    }
    if (key == LNV_KEY_UNKNOWN || key > 0x10FFFFu || (key >= 0xD800u && key <= 0xDFFFu) || (key >= 0x80u && key < 0xA0u) ||
        (key < 0x20u && key != LNV_KEY_RETURN && key != LNV_KEY_ESCAPE && key != LNV_KEY_BACKSPACE && key != LNV_KEY_TAB)) {
        return "that is not a key";
    }
    return (mods & (LNV_MOD_CTRL | LNV_MOD_ALT | LNV_MOD_SUPER)) != 0u ? NULL : "a key that one types with needs CTRL, ALT or SUPER";
}

/* The length, or `max` + 1 if it is more than `max`. */
static size_t lnv_hotkeys_length_(const char *s, size_t max)
{
    size_t n = 0u;
    while (n <= max && s[n] != '\0') ++n;
    return n;
}

static bool lnv_hotkeys_name_ok_(const char *s)
{
    if (s[0] == '\0') return false;
    for (; *s != '\0'; ++s) {
        if (!((*s >= 'a' && *s <= 'z') || (*s >= 'A' && *s <= 'Z') || (*s >= '0' && *s <= '9') || *s == '-' || *s == '_')) return false;
    }
    return true;
}

/* Fills in `out` without what the system says. */
static LnvResult lnv_hotkeys_check_(const LnvPlatform *p, const char *fn, const LnvHotkey *hotkeys, uint32_t count, LnvHotkeyEntry_ *out)
{
    uint32_t i, k;
    for (i = 0u; i < count; ++i) {
        const LnvHotkey *const h = &hotkeys[i];
        const char *what;
        size_t name, text, c;
        if (h->id == 0u) return lnv_platform_fail_(p, LNV_ERR_INVALID_ARGUMENT, "%s: hotkey %u: id is 0", fn, (unsigned)i);
        out[i].id = h->id;
        out[i].key = lnv_hotkeys_key_(h->key);
        out[i].mods = h->mods;
        out[i].serial = out[i].code = 0u;
        out[i].result = LNV_ERR_UNSUPPORTED;
        what = lnv_hotkeys_key_error_(out[i].key, h->mods);
        if (what != NULL) return lnv_platform_fail_(p, LNV_ERR_INVALID_ARGUMENT, "%s: hotkey %u: %s", fn, (unsigned)h->id, what);
        if (h->name == NULL || h->description == NULL) {
            return lnv_platform_fail_(p, LNV_ERR_INVALID_ARGUMENT, "%s: hotkey %u needs a name and a description", fn, (unsigned)h->id);
        }
        name = lnv_hotkeys_length_(h->name, LNV_HOTKEY_MAX_NAME_BYTES);
        text = lnv_hotkeys_length_(h->description, LNV_HOTKEY_MAX_DESCRIPTION_BYTES);
        if (name > LNV_HOTKEY_MAX_NAME_BYTES || text > LNV_HOTKEY_MAX_DESCRIPTION_BYTES) {
            return lnv_platform_fail_(p, LNV_ERR_LIMIT_EXCEEDED, "%s: hotkey %u: name or description is too long", fn, (unsigned)h->id);
        }
        for (c = 0u; c < text && (unsigned char)h->description[c] >= 0x20u && h->description[c] != 0x7F; ++c) {}
        if (!lnv_hotkeys_name_ok_(h->name) || c == 0u || c < text || !lnv_utf8_validate(h->description, text, NULL)) {
            return lnv_platform_fail_(p, LNV_ERR_INVALID_ARGUMENT, "%s: hotkey %u: name must be A-Z a-z 0-9 - _ and description UTF-8 without control characters", fn, (unsigned)h->id);
        }
        memcpy(out[i].name, h->name, name + 1u);
        for (k = 0u; k < i; ++k) {
            what = out[k].id == out[i].id ? "id" : strcmp(out[k].name, out[i].name) == 0 ? "name" : out[k].key == out[i].key && out[k].mods == out[i].mods ? "key" : NULL;
            if (what != NULL) return lnv_platform_fail_(p, LNV_ERR_INVALID_ARGUMENT, "%s: hotkey %u has the same %s as another one", fn, (unsigned)h->id, what);
        }
    }
    return LNV_OK;
}

/* ==== The system ======================================================================== */

/* A number that no hotkey has now. An old message with it could still be on its way, so it is not used again soon. */
static uint32_t lnv_hotkeys_serial_(LnvHotkeys_ *h)
{
    uint32_t i;
    do {
        h->last_serial = h->last_serial >= LNV_HOTKEY_SERIAL_MAX_ ? 1u : h->last_serial + 1u;
        for (i = 0u; i < h->count && h->list[i].serial != h->last_serial; ++i) {}
    } while (i < h->count);
    return h->last_serial;
}

static void lnv_hotkeys_remove_(LnvHotkeys_ *h, LnvHotkeyEntry_ *e)
{
    if (e->serial == 0u) return;
    h->system->remove(h->state, e->serial, e->code, e->mods);
    e->serial = 0u;
}

static void lnv_hotkeys_add_(LnvPlatform *p, LnvHotkeyEntry_ *e)
{
    LnvHotkeys_ *const h = p->hotkeys;
    const uint32_t serial = lnv_hotkeys_serial_(h);
    const char *why = "another program has this key";
    uint32_t i;
    e->code = h->system->code != NULL ? h->system->code(h->state, e->key, e->mods) : 0u;
    /* Two characters can be on one key, such as 1 and !. Not every system would mind. */
    for (i = 0u; i < h->count && (h->list[i].serial == 0u || h->list[i].code != e->code || h->list[i].mods != e->mods); ++i) {}
    if (e->code == 0u) {
        e->result = LNV_ERR_UNSUPPORTED;
        why = "the system or the keyboard does not have this key";
    } else if (i < h->count) {
        e->result = LNV_ERR_ALREADY_EXISTS;
        why = "another hotkey is on the same key of this keyboard";
    } else {
        e->result = h->system->add(h->state, serial, e->code, e->mods);
        if (e->result != LNV_ERR_ALREADY_EXISTS) why = lnv_result_name(e->result);
    }
    e->serial = e->result == LNV_OK ? serial : 0u;
    if (e->result != LNV_OK && h->system->code != NULL) LNV_LOG_WARNF(p->ctx, "platform", "hotkey \"%s\" does not work: %s", e->name, why);
}

/* Presses that the application has not seen yet. */
static void lnv_hotkeys_drop_events_(LnvPlatform *p, uint32_t id)
{
    size_t i;
    for (i = p->head; i < p->queue.count; ++i) {
        LnvEvent *const e = &LNV_VEC_AT(&p->queue, LnvQueuedEvent_, i)->event;
        if (e->type == LNV_EVENT_HOTKEY && e->u.hotkey.id == id) e->type = LNV_EVENT_NONE;
    }
}

static void lnv_hotkeys_replace_(LnvPlatform *p, LnvHotkeyEntry_ *next, uint32_t count)
{
    LnvHotkeys_ *const h = p->hotkeys;
    uint32_t i, k;
    for (i = 0u; i < h->count; ++i) {
        LnvHotkeyEntry_ *const old = &h->list[i];
        bool same_id = false;
        for (k = 0u; k < count; ++k) {
            if (next[k].key != old->key || next[k].mods != old->mods) continue;
            same_id = next[k].id == old->id;
            if (same_id && old->serial != 0u) {          /* goes on without a gap; a changed id gets a fresh serial */
                next[k].serial = old->serial;
                next[k].code = old->code;
                next[k].result = LNV_OK;
                old->serial = 0u;
            }
        }
        if (!same_id) lnv_hotkeys_drop_events_(p, old->id);
        lnv_hotkeys_remove_(h, old);
    }
    if (count > 0u) memcpy(h->list, next, count * sizeof(*next));
    h->count = count;
    for (i = 0u; i < count; ++i) {
        if (h->list[i].serial == 0u) lnv_hotkeys_add_(p, &h->list[i]);
    }
}

/* Another keyboard layout: the same characters are on other keys. */
static void lnv_hotkeys_layout_changed_(LnvPlatform *p)
{
    LnvHotkeys_ *const h = p->hotkeys;
    const bool all = h->system->layout_changed != NULL && h->system->layout_changed(h->state);
    bool moved = false, changed = false;
    uint32_t i;
    if (h->system->code == NULL) return;
    /* Two of them can have changed places, so all go before the first comes back. */
    for (i = 0u; i < h->count; ++i) {
        if (!all && h->system->code(h->state, h->list[i].key, h->list[i].mods) == h->list[i].code) continue;
        lnv_hotkeys_remove_(h, &h->list[i]);
        moved = true;
    }
    for (i = 0u; moved && i < h->count; ++i) {
        const LnvResult before = h->list[i].result;
        if (h->list[i].serial != 0u) continue;
        lnv_hotkeys_add_(p, &h->list[i]);                  /* also those that failed: one that has moved may have made room */
        changed = changed || h->list[i].result != before;
    }
    if (changed) {
        LnvEvent ev;
        memset(&ev, 0, sizeof(ev));
        ev.type = LNV_EVENT_HOTKEYS_CHANGED;
        (void)lnv_platform_queue_event_(p, &ev, NULL, 0u);
    }
}

bool lnv_hotkeys_pressed_(LnvPlatform *p, uint32_t serial)
{
    const LnvHotkeys_ *const h = p->hotkeys;
    uint32_t i;
    for (i = 0u; serial != 0u && h != NULL && i < h->count; ++i) {
        LnvEvent ev;
        if (h->list[i].serial != serial) continue;
        memset(&ev, 0, sizeof(ev));
        ev.type = LNV_EVENT_HOTKEY;
        ev.u.hotkey.id = h->list[i].id;
        (void)lnv_platform_queue_event_(p, &ev, NULL, 0u);   /* no memory: this press is lost; it is in the log */
        lnv_platform_wake(p);                            /* the system sent no event that SDL knows, so it would wait on */
        return true;
    }
    return false;
}

static void lnv_hotkeys_close_(LnvPlatform *p)
{
    LnvHotkeys_ *const h = p->hotkeys;
    uint32_t i;
    for (i = 0u; i < h->count; ++i) lnv_hotkeys_remove_(h, &h->list[i]);
    h->system->close(h->state);
    lnv_free(p->allocator, h, sizeof(*h), sizeof(void *));
    p->hotkeys = NULL;
}

#if (defined(LNV_PLATFORM_LINUX) || defined(LNV_PLATFORM_MACOS)) && defined(LNV_PLATFORM_HAS_SDL3)
/* The scancode of the key that LnvKeyEventData calls `key` with the layout of now, else of one that types it with Shift; 0: none. */
uint32_t lnv_hotkeys_sdl_scancode_(LnvKey key)
{
    SDL_Keymod mods = SDL_KMOD_NONE;
    uint32_t sc;
    for (sc = LNV_SCANCODE_A; sc <= 100u; ++sc) {
        if (SDL_GetKeyFromScancode((SDL_Scancode)sc, SDL_KMOD_NONE, true) == (SDL_Keycode)key) return sc;
    }
    sc = (uint32_t)SDL_GetScancodeFromKey((SDL_Keycode)key, &mods);   /* for a character that is not there, its place on a US keyboard */
    return SDL_GetKeyFromScancode((SDL_Scancode)sc, mods, false) == (SDL_Keycode)key ? sc : 0u;
}
#endif

/* In a Wayland session the desktop would have to be asked, through its portal. SDL may run on XWayland there, but keys that
 * are grabbed there never come while a Wayland window has the focus, so that is no way out. */
#if defined(LNV_PLATFORM_LINUX) && defined(LNV_PLATFORM_HAS_SDL3)
static void lnv_hotkeys_none_close_(void *state) { LNV_UNUSED(state); }

static bool lnv_hotkeys_wayland_session_(void)
{
    const char *const display = getenv("WAYLAND_DISPLAY"), *const type = getenv("XDG_SESSION_TYPE");
    return (display != NULL && display[0] != '\0') || (type != NULL && strcmp(type, "wayland") == 0);
}
#endif

static LnvResult lnv_hotkeys_open_system_(LnvPlatform *p, const char *fn, const LnvHotkeySystem_ **out_system, void **out_state)
{
    if (lnv_hotkeys_test_system_ != NULL) {
        *out_system = lnv_hotkeys_test_system_;
        *out_state = lnv_hotkeys_test_state_;
        return LNV_OK;
    }
#if defined(LNV_PLATFORM_HAS_SDL3)
    if (p->kind == LNV_PLATFORM_BACKEND_SDL3) {
#  if defined(_WIN32)
        return lnv_win32_hotkeys_open_(p, out_system, out_state);
#  elif defined(LNV_PLATFORM_MACOS)
        return lnv_macos_hotkeys_open_(p, out_system, out_state);
#  elif defined(LNV_PLATFORM_LINUX)
        {
            const char *const driver = SDL_GetCurrentVideoDriver();
            if (driver == NULL || (strcmp(driver, "x11") != 0 && strcmp(driver, "wayland") != 0)) {
                return lnv_platform_fail_(p, LNV_ERR_UNSUPPORTED, "%s: SDL has no desktop display (driver \"%s\")", fn, driver != NULL ? driver : "");
            }
        }
        if (lnv_hotkeys_wayland_session_()) {
            static const LnvHotkeySystem_ none = {NULL, NULL, NULL, NULL, lnv_hotkeys_none_close_};
            LNV_LOG_WARNF(p->ctx, "platform", "%s: global hotkeys are not supported in a Wayland session yet", fn);
            *out_system = &none;
            return LNV_OK;
        }
        return lnv_x11_hotkeys_open_(p, out_system, out_state);
#  endif
    }
#endif
    LNV_UNUSED(out_system);
    LNV_UNUSED(out_state);
    return lnv_platform_fail_(p, LNV_ERR_UNSUPPORTED, "%s: there are no global hotkeys with the %s backend on this system", fn, p->be->name);
}

static LnvResult lnv_hotkeys_open_(LnvPlatform *p, const char *fn)
{
    LnvHotkeys_ *h = (LnvHotkeys_ *)lnv_alloc(p->allocator, sizeof(*h), sizeof(void *));
    LnvResult r;
    if (h == NULL) return lnv_platform_fail_(p, LNV_ERR_OUT_OF_MEMORY, "%s: out of memory", fn);
    memset(h, 0, sizeof(*h));
    r = lnv_hotkeys_open_system_(p, fn, &h->system, &h->state);
    if (r != LNV_OK) {
        lnv_free(p->allocator, h, sizeof(*h), sizeof(void *));
        return r;
    }
    p->hotkeys = h;
    p->hotkeys_close = lnv_hotkeys_close_;
    p->hotkeys_layout_changed = lnv_hotkeys_layout_changed_;
    return LNV_OK;
}

/* ==== API =============================================================================== */

LnvResult lnv_platform_hotkeys_set(LnvPlatform *platform, const LnvHotkey *hotkeys, uint32_t count)
{
    static const char fn[] = "lnv_platform_hotkeys_set";
    LnvHotkeyEntry_ next[LNV_HOTKEYS_MAX];
    LnvResult r;
    LNV_VERIFY_ARG(platform != NULL && (hotkeys != NULL || count == 0u));
    r = lnv_platform_enter_pub_(platform, fn);
    if (r != LNV_OK) return r;
    if (count > LNV_HOTKEYS_MAX) return lnv_platform_fail_(platform, LNV_ERR_LIMIT_EXCEEDED, "%s: %u hotkeys, the most are %u", fn, (unsigned)count, (unsigned)LNV_HOTKEYS_MAX);
    if (count == 0u && platform->hotkeys == NULL) return LNV_OK;
    r = lnv_hotkeys_check_(platform, fn, hotkeys, count, next);
    if (r == LNV_OK && platform->hotkeys == NULL) r = lnv_hotkeys_open_(platform, fn);
    if (r == LNV_OK) lnv_hotkeys_replace_(platform, next, count);
    return r;
}

LnvResult lnv_platform_hotkey_state(const LnvPlatform *platform, uint32_t id, LnvHotkeyState *out_state)
{
    static const char fn[] = "lnv_platform_hotkey_state";
    LnvHotkeyState s = lnv_hotkey_state_default();
    uint32_t i;
    LnvResult r;
    LNV_VERIFY_ARG(platform != NULL && out_state != NULL);
    r = lnv_platform_enter_pub_(platform, fn);
    if (r != LNV_OK) return r;
    if (!LNV_DESC_HAS(out_state, LnvHotkeyState, result)) return lnv_platform_fail_(platform, LNV_ERR_INVALID_ARGUMENT, "%s: out_state->size is not set", fn);
    for (i = 0u; platform->hotkeys != NULL && i < platform->hotkeys->count; ++i) {
        if (platform->hotkeys->list[i].id != id) continue;
        s.size = out_state->size;
        s.result = platform->hotkeys->list[i].result;
        memcpy(out_state, &s, s.size < sizeof(s) ? s.size : sizeof(s));
        return LNV_OK;
    }
    return lnv_platform_fail_(platform, LNV_ERR_NOT_FOUND, "%s: there is no hotkey %u", fn, (unsigned)id);
}

void lnv_hotkeys_use_for_test_(const LnvHotkeySystem_ *system, void *state)
{
    lnv_hotkeys_test_system_ = system;
    lnv_hotkeys_test_state_ = state;
}

void *lnv_hotkeys_state_for_test_(const LnvPlatform *p) { return p->hotkeys != NULL ? p->hotkeys->state : NULL; }
