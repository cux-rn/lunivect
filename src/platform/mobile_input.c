/*
 * Keyboards, trackpads and mice of a phone or tablet: see mobile_input.h (T7-IOS-01, RFC-0025 §5, §8.5).
 * SPDX-License-Identifier: MIT
 */
#include "mobile_input.h"

#include <math.h>
#include <string.h>

/* ==== Keys =================================================================================== */

/* USB HID usage tables, the page of the keyboard. */
#define MI_CAPS_LOCK 57u
#define MI_PRINT_SCREEN 70u
#define MI_PAUSE 72u
#define MI_NUM_LOCK 83u
#define MI_PAD_FIRST 84u               /* / * - + Enter 1 to 9 0 . */
#define MI_PAD_ENTER 88u
#define MI_PAD_LAST 99u
#define MI_LANG_FIRST 135u             /* kana, convert, Hangul, Hanja and the like */
#define MI_LANG_LAST 152u

/* What a US keyboard has on the keys from `-` to `/`. */
static const char k_mi_us_[] = "-=[]\\\\;'`,./";

static bool mi_modifier_(uint32_t usage)
{
    return usage == MI_CAPS_LOCK || (usage >= LNV_SCANCODE_LCTRL && usage <= LNV_SCANCODE_RSUPER);
}

/* The first character of `s`; 0: none, or one that is no character of a key. */
static uint32_t mi_first_(const char *s)
{
    const unsigned char *u = (const unsigned char *)s;
    if (s == NULL || u[0] < 0x20u || u[0] == 0x7Fu) return 0u;
    if (u[0] < 0x80u) return u[0];
    if (u[0] >= 0xC2u && u[0] < 0xE0u && (u[1] & 0xC0u) == 0x80u) return (uint32_t)(u[0] & 0x1Fu) << 6 | (u[1] & 0x3Fu);
    if (u[0] >= 0xE0u && u[0] < 0xF0u && (u[1] & 0xC0u) == 0x80u && (u[2] & 0xC0u) == 0x80u) {
        return (uint32_t)(u[0] & 0x0Fu) << 12 | (uint32_t)(u[1] & 0x3Fu) << 6 | (u[2] & 0x3Fu);
    }
    return 0u;
}

static bool mi_types_(uint32_t usage)
{
    return (usage >= LNV_SCANCODE_A && usage <= 39u) || usage == LNV_SCANCODE_SPACE || (usage >= 45u && usage <= 56u) || usage == 100u ||
           (usage >= MI_PAD_FIRST && usage <= MI_PAD_LAST && usage != MI_PAD_ENTER);
}

LnvKey lnv_mobile_key_of_(uint32_t usage, const char *plain)
{
    uint32_t c;
    switch (usage) {
    case 0u: return LNV_KEY_UNKNOWN;
    case LNV_SCANCODE_RETURN:
    case MI_PAD_ENTER: return LNV_KEY_RETURN;
    case LNV_SCANCODE_ESCAPE: return LNV_KEY_ESCAPE;
    case LNV_SCANCODE_BACKSPACE: return LNV_KEY_BACKSPACE;
    case LNV_SCANCODE_TAB: return LNV_KEY_TAB;
    case LNV_SCANCODE_SPACE: return LNV_KEY_SPACE;
    case LNV_SCANCODE_DELETE: return LNV_KEY_DELETE;
    default: break;
    }
    if (!mi_types_(usage)) return LNV_KEY_FROM_SCANCODE(usage);
    c = mi_first_(plain);
    if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
    if (usage >= LNV_SCANCODE_A && usage <= LNV_SCANCODE_Z && (c == 0u || c > 0x24Fu)) c = 'a' + (usage - LNV_SCANCODE_A);
    /* The capital letters behind ASCII that a key can have without Shift: with Caps Lock. */
    if (c >= 0xC0u && c <= 0xDEu && c != 0xD7u) c += 0x20u;
    if (c != 0u) return c;
    if (usage >= 30u && usage <= 38u) return '1' + (usage - 30u);
    if (usage == 39u) return '0';
    if (usage >= 45u && usage <= 56u) return (LnvKey)(unsigned char)k_mi_us_[usage - 45u];
    return LNV_KEY_FROM_SCANCODE(usage);
}

static void mi_key_(LnvPlatform *p, uint32_t window_id, bool down, LnvKey key, uint32_t usage, LnvKeyMods mods, bool repeat, int64_t ns)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = down ? LNV_EVENT_KEY_DOWN : LNV_EVENT_KEY_UP;
    ev.window_id = window_id;
    ev.timestamp_ns = ns;
    ev.u.key.key = key;
    ev.u.key.scancode = usage;
    ev.u.key.mods = mods;
    ev.u.key.repeat = repeat;
    (void)lnv_platform_queue_event_(p, &ev, NULL, 0u);
}

void lnv_mobile_press_(LnvPlatform *p, uint32_t window_id, LnvKey key, uint32_t usage, LnvKeyMods mods, int64_t ns)
{
    mi_key_(p, window_id, true, key, usage, mods, false, ns);
    mi_key_(p, window_id, false, key, usage, mods, false, ns);
}

/* Who gets it. */
static void mi_share_(const LnvMobileKey_ *key, bool *app, bool *system)
{
    const bool command = (key->mods & (LNV_MOD_CTRL | LNV_MOD_SUPER)) != 0u;
    *app = true;
    *system = false;
    if (!key->typing) return;
    *system = true;
    if (key->composing || (key->usage >= MI_LANG_FIRST && key->usage <= MI_LANG_LAST)) *app = false;
    else if (mi_modifier_(key->usage)) return;
    else if (key->usage == LNV_SCANCODE_BACKSPACE && !command && (key->mods & LNV_MOD_ALT) == 0u) *app = false;
    else if (command || !mi_types_(key->usage)) *system = false;
}

bool lnv_mobile_key_down_(LnvPlatform *p, uint32_t window_id, LnvMobileKeys_ *k, const LnvMobileKey_ *key)
{
    bool app, system;
    uint32_t i;
    k->mods = key->mods;
    for (i = 0u; i < k->count; ++i) {
        if (k->down[i].usage == key->usage) return k->down[i].passed;      /* we make the repeats ourselves */
    }
    mi_share_(key, &app, &system);
    if (k->count < LNV_MOBILE_KEYS_) {
        k->down[k->count].usage = key->usage;
        k->down[k->count].key = lnv_mobile_key_of_(key->usage, key->plain);
        k->down[k->count].told = app;
        k->down[k->count].passed = system;
        k->count += 1u;
    } else {
        app = false;                                    /* it would never be said to go up */
    }
    if (!mi_modifier_(key->usage)) {
        k->repeats = app ? key->usage : 0u;             /* the last one repeats, and the one before does not begin again */
        k->repeat_ns = key->ns + LNV_MOBILE_KEY_WAIT_NS_;
    }
    if (app) mi_key_(p, window_id, true, lnv_mobile_key_of_(key->usage, key->plain), key->usage, key->mods, false, key->ns);
    return system;
}

bool lnv_mobile_key_up_(LnvPlatform *p, uint32_t window_id, LnvMobileKeys_ *k, uint32_t usage, LnvKeyMods mods, int64_t ns)
{
    uint32_t i;
    k->mods = mods;
    if (k->repeats == usage) k->repeats = 0u;
    for (i = 0u; i < k->count; ++i) {
        const LnvKey key = k->down[i].key;
        const bool told = k->down[i].told, passed = k->down[i].passed;
        if (k->down[i].usage != usage) continue;
        k->count -= 1u;
        k->down[i] = k->down[k->count];
        if (told) mi_key_(p, window_id, false, key, usage, mods, false, ns);
        return passed;
    }
    return false;
}

void lnv_mobile_keys_release_(LnvPlatform *p, uint32_t window_id, LnvMobileKeys_ *k, int64_t ns)
{
    while (k->count != 0u) (void)lnv_mobile_key_up_(p, window_id, k, k->down[k->count - 1u].usage, 0u, ns);
    k->repeats = 0u;
    k->mods = 0u;
}

int64_t lnv_mobile_keys_repeat_(LnvPlatform *p, uint32_t window_id, LnvMobileKeys_ *k, bool composing, int64_t now)
{
    uint32_t i;
    if (composing) k->repeats = 0u;                     /* its first letter was the application's, the rest is the input method's */
    if (k->repeats == 0u) return INT64_MAX;
    if (now < k->repeat_ns) return k->repeat_ns;
    for (i = 0u; i < k->count; ++i) {
        if (k->down[i].usage == k->repeats) mi_key_(p, window_id, true, k->down[i].key, k->repeats, k->mods, true, now);
    }
    /* Once, however late it is: nobody wants the caret to jump after a frame that took long. */
    k->repeat_ns = now - k->repeat_ns < LNV_MOBILE_KEY_EVERY_NS_ ? k->repeat_ns + LNV_MOBILE_KEY_EVERY_NS_ : now + LNV_MOBILE_KEY_EVERY_NS_;
    return k->repeat_ns;
}

bool lnv_mobile_action_again_(int64_t *last_ns, int64_t ns)
{
    const bool again = *last_ns != 0 && ns >= *last_ns && ns - *last_ns < 500 * LNV_NS_PER_MS;
    *last_ns = ns;                                      /* also of the second: a key that is held says it over and over */
    return again;
}

/* ==== Scrolling ============================================================================== */

/* One unit is a line of a document for a trackpad, and a notch for a wheel: with wheel_unit_dip both come to the same distance. */
void lnv_mobile_scroll_(LnvPlatform *p, uint32_t window_id, const LnvMobileScroll_ *by)
{
    const float unit = by->notches ? 48.0f : LNV_WHEEL_LINE_DIP;
    LnvEvent ev;
    if (!isfinite(by->dx) || !isfinite(by->dy) || (by->dx == 0.0f && by->dy == 0.0f)) return;
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_POINTER_WHEEL;
    ev.window_id = window_id;
    ev.timestamp_ns = by->ns;
    ev.u.pointer.pointer_type = LNV_POINTER_MOUSE;
    ev.u.pointer.x = by->x;
    ev.u.pointer.y = by->y;
    ev.u.pointer.wheel_x = by->dx != 0.0f ? -by->dx / unit : 0.0f;      /* to the right: the content goes to the left */
    ev.u.pointer.wheel_y = by->dy / unit;
    ev.u.pointer.wheel_unit_dip = unit;
    ev.u.pointer.wheel_flags = by->notches ? 0u : LNV_WHEEL_PRECISE;
    ev.u.pointer.mods = by->mods;
    (void)lnv_platform_queue_event_(p, &ev, NULL, 0u);
}

#define MI_GLIDE_RATE 2.002f            /* a second: UIScrollViewDecelerationRateNormal is 0.998 a millisecond */
#define MI_GLIDE_SLOW 12.0f             /* DIP a second: nobody sees it move any more */
#define MI_GLIDE_FAST 12000.0f

void lnv_mobile_glide_begin_(LnvMobileGlide_ *g, const LnvMobileScroll_ *at, float vx, float vy)
{
    memset(g, 0, sizeof(*g));
    if (at->notches || !isfinite(vx) || !isfinite(vy)) return;
    g->at = *at;
    g->vx = fmaxf(-MI_GLIDE_FAST, fminf(vx, MI_GLIDE_FAST));
    g->vy = fmaxf(-MI_GLIDE_FAST, fminf(vy, MI_GLIDE_FAST));
    g->on = hypotf(g->vx, g->vy) > 50.0f;               /* they had stopped before they left */
}

bool lnv_mobile_glide_step_(LnvPlatform *p, uint32_t window_id, LnvMobileGlide_ *g, int64_t now)
{
    float secs, left;
    if (!g->on) return false;
    if (now <= g->at.ns) return true;
    secs = (float)((double)(now - g->at.ns) * 1e-9);
    left = expf(-MI_GLIDE_RATE * secs);
    g->at.dx = g->vx * (1.0f - left) / MI_GLIDE_RATE;
    g->at.dy = g->vy * (1.0f - left) / MI_GLIDE_RATE;
    g->at.ns = now;
    g->vx *= left;
    g->vy *= left;
    lnv_mobile_scroll_(p, window_id, &g->at);
    if (hypotf(g->vx, g->vy) < MI_GLIDE_SLOW) g->on = false;
    return g->on;
}

/* ==== The soft keyboard ====================================================================== */

float lnv_mobile_keyboard_cover_(LnvRect window, LnvRect screen, LnvRect keyboard)
{
    const float bottom = screen.y + screen.h, low = window.y + window.h;
    if (!isfinite(keyboard.x) || !isfinite(keyboard.y) || !isfinite(keyboard.w) || !isfinite(keyboard.h)) return 0.0f;
    if (!(keyboard.w > 0.0f) || !(keyboard.h > 0.0f)) return 0.0f;     /* some versions say so of one that floats */
    if (keyboard.w < screen.w - 1.0f || keyboard.y + keyboard.h < bottom - 1.0f) return 0.0f;
    if (keyboard.y >= bottom || keyboard.y >= low) return 0.0f;
    return fminf(low - keyboard.y, window.h);
}

/* ==== Moving the caret ======================================================================= */

#define MI_ANSWER_NS (100 * LNV_NS_PER_MS)     /* an arrow that changes nothing gets none */
#define MI_EDGE_NS (45 * LNV_NS_PER_MS)        /* the text goes under a caret that stands at the edge: not with every frame */
#define MI_STEP 0.6f                           /* of a character or a line: as far as that the finger goes before the caret does */

static float mi_mid_x_(const LnvRect *r)
{
    return r->x + r->w * 0.5f;
}

static float mi_mid_y_(const LnvRect *r)
{
    return r->y + r->h * 0.5f;
}

void lnv_mobile_drag_begin_(LnvMobileDrag_ *d, const LnvMobileText_ *t, bool lines, float x, float y)
{
    memset(d, 0, sizeof(*d));
    if (!t->open || !isfinite(x) || !isfinite(y)) return;
    d->on = true;
    d->lines = lines;
    d->finger_x = x;
    d->finger_y = y;
    d->caret = t->caret;
    d->want_x = mi_mid_x_(&t->caret);
    d->want_y = d->line_y = mi_mid_y_(&t->caret);
    d->line_h = d->line_h_was = fmaxf(t->caret.h * 1.2f, 8.0f);
    d->char_w = d->char_w_was = fmaxf(t->caret.h * 0.5f, 4.0f);
    d->revision = t->revision;
}

/* The finger has gone on, or is on its way back from the farthest place. */
static void mi_out_(LnvMobileDrag_ *d)
{
    const float back = (d->out_x - d->want_x) * (float)d->out_way_x, most = d->line_h * 0.5f;
    if (back <= 0.0f) d->out_x = d->want_x;
    /* Whether it goes back to the side or down over a short line with a little to the side shows in the last bit of the way. */
    d->out_x_line = back <= 2.0f ? d->want_y : fmaxf(d->want_y - most, fminf(d->out_x_line, d->want_y + most));
    if ((d->out_y - d->want_y) * (float)d->out_way_y <= 0.0f) d->out_y = d->want_y;
}

void lnv_mobile_drag_move_(LnvMobileDrag_ *d, float x, float y)
{
    if (!d->on || !isfinite(x) || !isfinite(y)) return;
    d->want_x += x - d->finger_x;
    d->want_y += y - d->finger_y;
    d->finger_x = x;
    d->finger_y = y;
    if (d->between && fabsf(d->want_x - d->between_x) > 2.0f) d->between = false;
    mi_out_(d);
}

void lnv_mobile_drag_end_(LnvMobileDrag_ *d)
{
    d->on = false;
}

/* On its way back the finger has gone as far as the caret goes with one arrow: from here on the two go together again. */
static void mi_turn_(LnvMobileDrag_ *d, const LnvMobileText_ *t)
{
    const float back_x = (d->out_x - d->want_x) * (float)d->out_way_x, back_y = (d->out_y - d->want_y) * (float)d->out_way_y;
    if ((d->shut_x != 0 || d->edge_x != 0) && back_x > d->char_w * MI_STEP && (!d->lines || back_x > fabsf(d->want_y - d->out_x_line))) {
        d->want_x = mi_mid_x_(&t->caret) - back_x * (float)d->out_way_x;
        d->shut_x = d->edge_x = 0;
        d->between = false;
    }
    if ((d->shut_y != 0 || d->edge_y != 0) && back_y > d->line_h * MI_STEP) {
        d->want_y = mi_mid_y_(&t->caret) - back_y * (float)d->out_way_y;
        d->shut_y = d->edge_y = 0;
    }
}

/* Nothing more goes that way: there is nothing, or the text went by under a caret at the edge and the finger has begun to turn back. */
static bool mi_shut_(int32_t way, int32_t shut, int32_t edge, int32_t out_way, float out, float want)
{
    return shut == way || (edge == way && (out - want) * (float)out_way > 2.0f);
}

static void mi_arrows_(LnvPlatform *p, uint32_t window_id, LnvMobileDrag_ *d, const LnvMobileText_ *t, int64_t now, int32_t way_x,
                       int32_t way_y, uint32_t many)
{
    const uint32_t usage = way_x > 0 ? LNV_SCANCODE_RIGHT : way_x < 0 ? LNV_SCANCODE_LEFT : way_y > 0 ? LNV_SCANCODE_DOWN : LNV_SCANCODE_UP;
    uint32_t i;
    for (i = 0u; i < many; ++i) lnv_mobile_press_(p, window_id, LNV_KEY_FROM_SCANCODE(usage), usage, 0u, now);
    d->asked = true;
    d->asked_ns = now;
    d->revision = t->revision;
    d->caret = t->caret;
    d->len = t->len;
    d->at = t->sel_start;
    d->way_x = way_x;
    d->way_y = way_y;
    d->many = many;
}

/* How many characters the caret has gone by. At an end that is less than there were arrows, which only the text can tell. */
static uint32_t mi_went_(const LnvMobileDrag_ *d, const LnvMobileText_ *t)
{
    const uint32_t from = d->at < t->sel_start ? d->at : t->sel_start, to = d->at < t->sel_start ? t->sel_start : d->at;
    uint32_t i, n = 0u;
    if (!t->mirrored || t->len != d->len || to > t->len) return d->many;
    for (i = from; i < to && n < d->many; ++i) n += ((unsigned char)t->text[i] & 0xC0u) != 0x80u ? 1u : 0u;
    return n > 0u ? n : d->many;
}

/* The text says that the line ends here, where it is known. An arrow would go around the end into the next line and have to come back. */
static bool mi_line_ends_(const LnvMobileText_ *t, int32_t way)
{
    const uint32_t at = t->sel_start;
    if (!t->mirrored || t->sel_end != at || at > t->len) return false;
    if (way > 0) return at < t->len && (t->text[at] == '\n' || t->text[at] == '\r');
    return at > 0u && t->text[at - 1u] == '\n';
}

/* The caret has gone somewhere, or not. */
static void mi_learn_(LnvMobileDrag_ *d, const LnvMobileText_ *t, int64_t now, bool answered)
{
    const float gone_x = mi_mid_x_(&t->caret) - mi_mid_x_(&d->caret), gone_y = mi_mid_y_(&t->caret) - mi_mid_y_(&d->caret);
    const bool other_line = fabsf(gone_y) > d->line_h * 0.5f;
    d->asked = false;
    if (!answered) {                                    /* the beginning or the end of the text */
        if (d->way_x != 0) {
            d->shut_x = d->way_x;
            d->char_w = d->char_w_was;                  /* the arrows before these may not all have gone anywhere */
        }
        if (d->way_y != 0) {
            d->shut_y = d->way_y;
            d->line_h = d->line_h_was;
        }
        return;
    }
    if (d->way_y != 0) {
        const float pitch = fabsf(gone_y) / (float)d->many;
        d->line_y = mi_mid_y_(&t->caret);
        d->edge_y = fabsf(gone_y) < 0.5f ? d->way_y : 0;
        if (d->edge_y != 0) {
            d->line_h = d->line_h_was;
            d->not_before_ns = now + MI_EDGE_NS;
        } else if (pitch > d->line_h * 0.5f && pitch < d->line_h * 3.0f) {
            d->line_h_was = d->line_h;
            d->line_h = pitch;
        }
        return;
    }
    if (other_line || (d->lines && fabsf(mi_mid_y_(&t->caret) - d->line_y) > d->line_h * 0.5f)) return;      /* of another line: other characters */
    d->edge_x = fabsf(gone_x) < 0.5f ? d->way_x : 0;
    if (d->edge_x != 0) {
        d->char_w = d->char_w_was;                      /* it had come to the edge with the arrows before these */
        d->not_before_ns = now + MI_EDGE_NS;
        return;
    }
    d->char_w_was = d->char_w;
    d->char_w = fmaxf(2.0f, fminf(fabsf(gone_x) / (float)mi_went_(d, t), d->line_h * 2.0f));
    /* One arrow has gone past the finger: it is between two characters, and the other way would go past it again. */
    if (d->many == 1u && (d->want_x - mi_mid_x_(&t->caret)) * (float)d->way_x <= 0.0f) {
        d->between = true;
        d->between_x = d->want_x;
    }
}

bool lnv_mobile_drag_step_(LnvPlatform *p, uint32_t window_id, LnvMobileDrag_ *d, const LnvMobileText_ *t, int64_t now)
{
    float far_x, far_y;
    int32_t way;
    if (!d->on) return false;
    if (!t->open) {
        d->on = false;
        return false;
    }
    if (d->asked) {
        const bool answered = t->revision != d->revision || t->caret.x != d->caret.x || t->caret.y != d->caret.y;
        if (!answered && now - d->asked_ns < MI_ANSWER_NS) return true;
        mi_learn_(d, t, now, answered);
    }
    mi_turn_(d, t);
    if (now < d->not_before_ns && (d->edge_x != 0 || d->edge_y != 0)) return true;
    if (d->lines) {
        const float off_line = mi_mid_y_(&t->caret) - d->line_y;
        if (fabsf(off_line) > d->line_h * 0.5f) {
            /* An arrow to the side has gone around the end of the line: back, and no further this way. */
            way = off_line > 0.0f ? 1 : -1;
            d->shut_x = way;
            mi_arrows_(p, window_id, d, t, now, -way, 0, 1u);
            return true;
        }
        far_y = d->want_y - mi_mid_y_(&t->caret);
        way = far_y > 0.0f ? 1 : -1;
        if (fabsf(far_y) > d->line_h * MI_STEP && !mi_shut_(way, d->shut_y, d->edge_y, d->out_way_y, d->out_y, d->want_y)) {
            const uint32_t many = (uint32_t)fminf(fabsf(far_y) / d->line_h + 0.4f, 4.0f);
            d->shut_x = d->edge_x = 0;                  /* another line, other characters */
            d->between = false;
            if (d->edge_y != way) {
                d->out_way_y = way;
                d->out_y = d->want_y;
            }
            mi_arrows_(p, window_id, d, t, now, 0, way, many > 0u ? many : 1u);
            return true;
        }
    }
    far_x = d->want_x - mi_mid_x_(&t->caret);
    way = far_x > 0.0f ? 1 : -1;
    if (!d->between && fabsf(far_x) > d->char_w * MI_STEP && !mi_shut_(way, d->shut_x, d->edge_x, d->out_way_x, d->out_x, d->want_x)) {
        const uint32_t many = (uint32_t)fminf(fabsf(far_x) / d->char_w * 0.75f, 8.0f);
        if (d->edge_x != way) {
            d->out_way_x = way;
            d->out_x = d->want_x;
            d->out_x_line = d->want_y;
        }
        if (d->lines && mi_line_ends_(t, way)) {
            d->shut_x = way;
            d->edge_x = 0;
            return false;
        }
        mi_arrows_(p, window_id, d, t, now, way, 0, many > 0u ? many : 1u);
        return true;
    }
    return false;
}

/* ==== How often the display calls ============================================================ */

LnvMobileRate_ lnv_mobile_rate_(float limit, float screen)
{
    LnvMobileRate_ r;
    if (!isfinite(screen) || screen < 1.0f) screen = 60.0f;
    r.least = fminf(60.0f, screen);
    r.most = r.best = screen;
    if (isfinite(limit) && limit >= 1.0f && limit < screen * 0.99f) {
        /* A display can only leave out whole frames. A little more than the limit counts as the limit: 59.94 is 60. */
        const float every = floorf(screen / fmaxf(limit, 20.0f) + 0.01f);
        r.least = r.most = r.best = screen / (every >= 1.0f ? every : 1.0f);
    }
    return r;
}
